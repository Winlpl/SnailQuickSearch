/*
 * mcp_service.cpp — SnailQuickSearch 插件「MCP 服务」: 本机 HTTP JSON + 标准 MCP 服务端
 * ============================================================================
 * 一张操作表 (api_ops.cpp 的 kOps) 三种消费方式, 实现只有一份:
 *   GET  /api                自描述目录 (JSON; ?format=md 出 Markdown) —— AI/人先看这页
 *   GET  /doc?篇=…           说明正文: api / syntax / sql / lua (后两篇引擎内嵌, 现取)
 *   GET|POST /<端点>         REST: 脚本 curl 一行一条 (写操作必须 POST + `-H "X-Action: 1"`)
 *   GET|POST /call?op=名称   同一批操作 RPC 式调用 (端点名记不准时用这条)
 *   POST /mcp                Model Context Protocol (JSON-RPC 2.0) —— AI 客户端直接接
 *   GET  /ping               存活探针 (不校验令牌, 供"插件开没开"自检)
 *
 * 五道闸 (插件设置, 商城详情页可改):
 *   「允许界面操作」默认开 —— 选中/滚动/打开/预览/搜索框/设置/窗口管理/Toast
 *   「允许改磁盘」默认关 —— 删除到回收站、改名、移动、把文件写进剪贴板、写别名
 *   「允许截图落盘」默认关 —— 单帧 PNG 落盘 (截的是画面, 不归改磁盘那道闸管)
 *   「允许 GIF 录屏落盘」默认关 —— 连续录像写 .gif (比单帧截图敏感, 独立一道闸)
 *   「危险动作要确认」默认开 —— 改文件/打开可执行文件前弹宿主询问框
 * 前两道由 RunOp 统一查, 后三道在各自 handler 里点名查; 拒绝要说出缺哪一条开关、去哪开,
 * 不许静默不做。查当前值走 get_settings / get_stats 的 gates (五道闸一次给齐)。
 *
 * 安全: 只监听 127.0.0.1; 可选访问令牌 (X-Token 头或 ?token=); 带 Origin 的请求必须是本机来源
 *       (挡 DNS 重绑定与恶意网页); 自定义头 X-Action 才是写操作的通行证 —— 浏览器跨站发不出它。
 *       MCP 走 Content-Type: application/json 的 POST, 跨站过不了 CORS 预检, 同一层保护。
 * 线程: httplib 线程池跑 handler; 界面动作一律 UiPost 编组到宿主 UI 线程 (见下方作业队列),
 *       查询走插件私有结果对象 (引擎直连, 不碰任何窗口)。
 * 生命周期: Init 起监听 + 建 message-only 通知窗; Shutdown/OnDisabled/OnHostGone 停。
 *       重新启用后监听不会自动重启 (没有 OnEnabled 回调) —— 重启程序生效 (清单已注明)。
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
/* httplib 是第三方单头库: /W4 下它自己有一处常量条件 (C4127) 与本项目无关, 只在这个 include 周围静音
   (口径: 自己的代码靠写法消警告, 第三方靠"贴在那一行上"的局部闸, 不开全局 /wd) */
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4127)
#endif
#include "httplib.h"          /* 必须先于 windows.h (内部含 winsock2.h, 防 winsock.h 冲突) */
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include "xjs_mcp_platform.h"
#ifdef _WIN32
#include <objbase.h>          /* CreateStreamOnHGlobal / IStream (LEAN_AND_MEAN 不自带) */
#include <gdiplus.h>          /* 降级直抓的 PNG 编码 */
#endif
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "xunjieso.h"
#include "api_common.h"
#include "api_gif.h"
#include "api_mask.h"

#ifdef _MSC_VER
#pragma comment(lib, "xunjieso.lib")
#pragma comment(lib, "gdiplus.lib")
#endif

/* ==================== 共享状态 (api_common.h 里 extern) ==================== */
XjsPluginCtx*        g_ctx    = nullptr;
const XjsPluginHost* g_host   = nullptr;
xjs_engine*          g_engine = nullptr;
std::string          g_token;
int                  g_port    = 17624;
bool                 g_opsAllow = true;
bool                 g_diskAllow = false;
bool                 g_shotSaveAllow = false;
bool                 g_gifSaveAllow = false;
int                  g_gifMaxSec = 30;
bool                 g_confirmWrites = true;
std::vector<std::wstring> g_opDirs;
int                  g_limitMax = 500;

XjsApiWindowSelect   g_fnSelect = nullptr;
XjsApiClipboardFiles g_fnClipFiles = nullptr;
XjsApiSettingsGet    g_fnSetGet = nullptr;
XjsApiSettingsSet    g_fnSetSet = nullptr;
XjsApiGlobalGet      g_fnGlobGet = nullptr;
XjsApiGlobalSet      g_fnGlobSet = nullptr;
XjsApiWindowsEnum    g_fnWinEnum = nullptr;
XjsApiWindowState    g_fnWinState = nullptr;
XjsApiWindowCmd      g_fnWinCmd = nullptr;
XjsApiWindowCreate   g_fnWinCreate = nullptr;
XjsApiWindowEnsure   g_fnWinEnsure = nullptr;
XjsApiWindowMove     g_fnWinMove = nullptr;
XjsApiModesList      g_fnModesList = nullptr;
XjsApiModesAdd       g_fnModesAdd = nullptr;
XjsApiModesRemove    g_fnModesRemove = nullptr;
XjsApiModesApply     g_fnModesApply = nullptr;
XjsApiPluginsList    g_fnPluginsList = nullptr;
XjsApiPluginsState   g_fnPluginsState = nullptr;
XjsApiMsgSend        g_fnMsgSend = nullptr;
XjsApiMsgBroadcast   g_fnMsgBroadcast = nullptr;
XjsApiSkinsList      g_fnSkinsList = nullptr;
XjsApiLangsList      g_fnLangsList = nullptr;
XjsApiWindowResult   g_fnWinResult = nullptr;
XjsApiWindowSelection g_fnWinSel = nullptr;
XjsApiHostedFolders  g_fnHostedFolders = nullptr;
XjsApiHostedToggle   g_fnHostedToggle = nullptr;
XjsApiHostedChain    g_fnHostedChain = nullptr;
XjsApiUrlRun         g_fnUrlRun = nullptr;
XjsApiWindowCapture  g_fnCapture = nullptr;
XjsApiSidebarSet     g_fnSidebarSet = nullptr;
XjsApiSearchChainSet g_fnChainSet = nullptr;
XjsApiSettingsWindow g_fnSetWin = nullptr;
XjsApiSettingsCapture g_fnSetCap = nullptr;
XjsApiWindowSnippet  g_fnWinSnippet = nullptr;
XjsApiConfigGet      g_fnCfgGet = nullptr;
XjsApiConfigSet      g_fnCfgSet = nullptr;
XjsApiUiConfirm      g_fnConfirm = nullptr;
XjsApiPluginsSetEnable g_fnPluginsSetEnable = nullptr;   /* 2026-11-11: 插件启停/配置/商城窗 */
XjsApiPluginsConfig    g_fnPluginsCfg = nullptr;
XjsApiPluginsConfigSet g_fnPluginsCfgSet = nullptr;
XjsApiMarketWindow     g_fnMkWin = nullptr;
XjsApiMarketCapture    g_fnMkCap = nullptr;
XjsApiWindowLayout     g_fnWinLayout = nullptr;   /* 2026-11-12: 界面几何 (截图/录像打码) */
XjsApiAppQuit          g_fnAppQuit = nullptr;     /* 2026-12-10: 正常退出 (插件 app.quit) */
XjsApiAppSaveDatabase  g_fnSaveDb = nullptr;      /* 2026-12-10: 立即落盘 */
XjsApiAppRebuildIndex  g_fnRebuild = nullptr;     /* 2026-12-10: 重建索引 */
XjsApiAppProcessInfo   g_fnProcInfo = nullptr;    /* 2026-12-10: 进程体检 */
XjsApiWindowInput      g_fnWinInput = nullptr;    /* 2026-11-30: 搜索窗内部事件注入 (测试) */
XjsApiUiMenu           g_fnUiMenu = nullptr;      /* 2026-12-27: 活动菜单结构化读取/操作 */
XjsApiUiVirtualMouse   g_fnVirtMouse = nullptr;   /* 2026-12-27: 宿主通用虚拟鼠标 */
XjsApiPluginWindows    g_fnPluginWins = nullptr;  /* 2026-11-30: 插件自建窗口清单/截帧/注入 */
XjsApiPluginWindowCapture g_fnPluginWinCap = nullptr;
XjsApiPluginWindowInput   g_fnPluginWinInput = nullptr;
XjsApiPluginWindowOpen    g_fnPluginWinOpen = nullptr;
XjsApiPluginWindowClose   g_fnPluginWinClose = nullptr;

static httplib::Server* g_srv = nullptr;
static std::thread*     g_thr = nullptr;
static std::atomic<bool> g_stopping{false};

/* ==================== 小工具 ==================== */
void DlLog(int level, const std::string& utf8)
{
    if (g_host && g_host->size >= offsetof(XjsPluginHost, Log) + sizeof(void*))
        g_host->Log(g_ctx, level, utf8.c_str());
}

std::string EngineLastMsg()
{
    if (!g_engine) return "";
    const char* m = xjs_GetLastErrorMsg(g_engine);
    return m ? std::string(m) : std::string();   /* 引擎内部缓冲, 立即拷贝 */
}

std::string JEsc(const std::string& utf8)
{
    static const char* const HEX = "0123456789abcdef";
    std::string out;
    out.reserve(utf8.size() + 8);
    for (size_t i = 0; i < utf8.size(); i++) {
        unsigned char c = (unsigned char)utf8[i];
        if (c == '"') { out += "\\\""; continue; }
        if (c == '\\') { out += "\\\\"; continue; }
        if (c < 0x20) {
            out += "\\u00";
            out += HEX[(c >> 4) & 0xF];
            out += HEX[c & 0xF];
            continue;
        }
        out += (char)c;
    }
    return out;
}

std::string JStr(const std::string& utf8) { return "\"" + JEsc(utf8) + "\""; }

std::string B64Encode(const char* d, size_t n)
{
    static const char* const T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    o.reserve((n + 2) / 3 * 4 + 4);
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned)(unsigned char)d[i] << 16;
        if (i + 1 < n) v |= (unsigned)(unsigned char)d[i + 1] << 8;
        if (i + 2 < n) v |= (unsigned)(unsigned char)d[i + 2];
        o += T[(v >> 18) & 63];
        o += T[(v >> 12) & 63];
        o += (i + 1 < n) ? T[(v >> 6) & 63] : '=';
        o += (i + 2 < n) ? T[v & 63] : '=';
    }
    return o;
}

std::string W2Utf8(const std::wstring& w)
{
#ifdef _WIN32
    if (w.empty()) return "";
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string o((size_t)(n > 0 ? n : 0), 0);
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), o.data(), n, nullptr, nullptr);
    return o;
#else
    std::string o;
    o.reserve(w.size());
    for (size_t i = 0; i < w.size(); ++i) {
        unsigned cp = (unsigned)w[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < w.size()) {
            const unsigned lo = (unsigned)w[i + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                ++i;
            }
        }
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) {
            o += (char)(0xC0 | (cp >> 6));
            o += (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            o += (char)(0xE0 | (cp >> 12));
            o += (char)(0x80 | ((cp >> 6) & 0x3F));
            o += (char)(0x80 | (cp & 0x3F));
        } else {
            o += (char)(0xF0 | (cp >> 18));
            o += (char)(0x80 | ((cp >> 12) & 0x3F));
            o += (char)(0x80 | ((cp >> 6) & 0x3F));
            o += (char)(0x80 | (cp & 0x3F));
        }
    }
    return o;
#endif
}

std::wstring Utf8ToW(const std::string& s)
{
#ifdef _WIN32
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
#else
    std::wstring w;
    w.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        unsigned cp = 0;
        int len = 0;
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
        else { ++i; continue; }
        if (i + (size_t)len > s.size()) break;
        for (int k = 1; k < len; ++k) cp = (cp << 6) | ((unsigned char)s[i + (size_t)k] & 0x3F);
        i += (size_t)len;
        if (cp <= 0xFFFF) w += (wchar_t)cp;
        else {
            cp -= 0x10000;
            w += (wchar_t)(0xD800 + (cp >> 10));
            w += (wchar_t)(0xDC00 + (cp & 0x3FF));
        }
    }
    return w;
#endif
}

std::wstring NormalizePath(const std::wstring& p)
{
    if (p.empty()) return std::wstring();
#ifdef _WIN32
    const DWORD n = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (n == 0) return std::wstring();
    std::wstring out(n, L'\0');
    const DWORD r = GetFullPathNameW(p.c_str(), n, out.data(), nullptr);
    if (r == 0 || r >= n) return std::wstring();
    out.resize(r);
    return out;
#else
    std::error_code ec;
    const std::filesystem::path fp = std::filesystem::absolute(std::filesystem::path(p), ec);
    if (ec) return std::wstring();
    /* absolute() 不折叠 ".."；不折叠会让 /allowed/../outside 通过允许目录的前缀比对。
       lexically_normal 只做词法归一，不解析符号链接，和 Windows GetFullPathNameW 的
       ".." 口径对齐；符号链接越界仍由宿主询问框兜底。 */
    return fp.lexically_normal().wstring();
#endif
}

/* 引擎时间 API (xjs_db_GetModifyTime/GetCreateTime/GetAccessTime) 回的是 13 位 Unix 毫秒,
   不是 FILETIME —— 旧版按 1601 起的 100ns 解析, 全体文件都落成 1601-01-03 (2026-11-09 实测实锤)。 */
std::string MsToTimeText(long long ms)
{
    if (ms <= 0) return "";
    const time_t sec = (time_t)(ms / 1000);
    tm lt;
#ifdef _WIN32
    if (localtime_s(&lt, &sec) != 0) return "";
#else
    if (!localtime_r(&sec, &lt)) return "";
#endif
    char b[40];
#ifdef _MSC_VER
    sprintf_s(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d",
#else
    std::snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d",
#endif
              lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec);
    return b;
}

long long MsToEpochSec(long long ms)
{
    if (ms <= 0) return 0;
    return ms / 1000;
}

std::string UrlDecode(const std::string& s)
{
    std::string o;
    o.reserve(s.size());
    auto hv = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int h = hv(s[i + 1]), l = hv(s[i + 2]);
            if (h >= 0 && l >= 0) { o += (char)(h * 16 + l); i += 2; continue; }
        }
        o += s[i];
    }
    return o;
}

const char* HostErrText(int code)
{
    switch (code) {
        case XJS_PLUGIN_OK:           return "OK";
        case XJS_PLUGIN_ERR_ARG:      return "参数非法";
        case XJS_PLUGIN_ERR_PERM:     return "插件已被禁用";
        case XJS_PLUGIN_ERR_THREAD:   return "线程不对 (该 API 仅 UI 线程)";
        case XJS_PLUGIN_ERR_STATE:    return "当前状态不允许 (索引忙/窗口状态不对)";
        case XJS_PLUGIN_ERR_NOTFOUND: return "目标不存在 (窗口已关/名字没找到)";
        case XJS_PLUGIN_ERR_IO:       return "文件读写失败";
        case XJS_PLUGIN_ERR_OVERFLOW: return "内容超出缓冲上限";
        default:                      return "宿主返回失败";
    }
}

int HostBufCall(const std::function<int(char* buf, int cap)>& call, std::string* out)
{
    const int need = call(nullptr, 0);
    if (need < 0) return need;
    if (need == 0) { out->clear(); return 0; }
    std::vector<char> b((size_t)need + 2, 0);
    const int got = call(b.data(), (int)b.size());
    if (got < 0) return got;
    out->assign(b.data(), (size_t)(got > need ? need : got));
    return got;
}

/* ==================== 参数读取 (REST 的字符串 与 MCP 的 JSON 值 同一套) ==================== */
static bool LooksJsonContainer(const std::string& s)
{
    const size_t i = s.find_first_not_of(" \t\r\n");
    return i != std::string::npos && (s[i] == '[' || s[i] == '{');
}

bool Args::Has(const char* key) const { return o.find(key) != o.end(); }

bool Args::Need(const char* key, std::string* err) const
{
    if (Has(key)) return true;
    /* 英文优先 + 中文主键括注: MCP 客户端按 inputSchema 的英文主键做自动重试时不必再绕一层映射;
       中文主键留着给 REST 老脚本读 (它才是 handler 认的那个名字)。 */
    if (err) *err = "missing required argument: " + CanonEnKey(key) + " (" + key + ")";
    return false;
}

static const picojson::value* ArgVal(const picojson::object& o, const char* key)
{
    auto it = o.find(key);
    return it == o.end() ? nullptr : &it->second;
}

std::string Args::Str(const char* key, const char* def) const
{
    const picojson::value* v = ArgVal(o, key);
    if (!v || v->is<picojson::null>()) return def;
    if (v->is<std::string>()) return v->get<std::string>();
    if (v->is<bool>()) return v->get<bool>() ? "true" : "false";
    return v->serialize();      /* 数字/数组/对象: 给文本形态, 调用方自己解释 */
}

long long Args::Num(const char* key, long long def) const
{
    const picojson::value* v = ArgVal(o, key);
    if (!v || v->is<picojson::null>()) return def;
    if (v->is<double>()) return (long long)v->get<double>();
    if (v->is<bool>()) return v->get<bool>() ? 1 : 0;
    if (v->is<std::string>()) {
        const std::string& s = v->get<std::string>();
        if (s.empty()) return def;
        char* end = nullptr;
        const long long n = strtoll(s.c_str(), &end, 10);
        if (end && end != s.c_str() && *end == '\0') return n;
        if (s == "true" || s == "on" || s == "yes") return 1;
        if (s == "false" || s == "off" || s == "no") return 0;
    }
    return def;
}

int Args::Int(const char* key, int def) const
{
    const long long n = Num(key, def);
    if (n > 2147483647LL) return 2147483647;
    if (n < -2147483647LL) return -2147483647;
    return (int)n;
}

bool Args::Flag(const char* key, bool def) const { return Num(key, def ? 1 : 0) != 0; }

std::string Args::Json(const char* key, const std::string& def) const
{
    const picojson::value* v = ArgVal(o, key);
    if (!v || v->is<picojson::null>()) return def;
    if (v->is<std::string>()) {
        const std::string& s = v->get<std::string>();
        return s.empty() ? def : s;          /* REST: 参数值本身就是 JSON 文本 */
    }
    return v->serialize();                    /* MCP: 直接给的数组/对象 */
}

std::vector<std::string> Args::Ids(const char* key) const
{
    std::vector<std::string> out;
    auto eat = [&out](const std::string& raw) { if (!raw.empty()) out.push_back(raw); };
    auto fromArray = [&eat](const picojson::array& arr) {
        for (auto& e : arr) {
            if (e.is<std::string>()) eat(UrlDecode(e.get<std::string>()));
            else if (e.is<double>()) eat(std::to_string((long long)e.get<double>()));
        }
    };
    const picojson::value* v = ArgVal(o, key);
    if (!v) return out;
    if (v->is<picojson::array>()) { fromArray(v->get<picojson::array>()); return out; }
    if (v->is<double>()) { eat(std::to_string((long long)v->get<double>())); return out; }
    if (!v->is<std::string>()) return out;
    const std::string s = v->get<std::string>();
    if (LooksJsonContainer(s)) {                       /* curl 里整段 JSON 数组当文本传 */
        picojson::value pv;
        if (picojson::parse(pv, s).empty() && pv.is<picojson::array>()) { fromArray(pv.get<picojson::array>()); return out; }
    }
    size_t i = 0;                                      /* 否则按逗号/分号/换行拆; 条内空格保留 (文件名里本来就有) */
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ',' || s[i] == ';' || s[i] == '\n' || s[i] == '\r' || s[i] == ' ' || s[i] == '\t')) i++;
        size_t j = i;
        while (j < s.size() && s[j] != ',' && s[j] != ';' && s[j] != '\n' && s[j] != '\r') j++;
        std::string item = s.substr(i, j - i);
        while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.pop_back();
        eat(UrlDecode(item));
        i = j;
    }
    return out;
}

bool Args::OnlyKnown(const std::vector<std::string>& known, std::string* err) const
{
    std::string bad;
    for (auto& kv : o) {
        const std::string& k = kv.first;
        if (k == "token" || k == "op" || k == "shot" || k == "shot_path" || k == "mask" || k == "打码") continue;   /* 路由层控制参数 */
        bool hit = false;
        for (auto& want : known) if (want == k) { hit = true; break; }
        if (hit) continue;
        if (!bad.empty()) bad += ", ";
        bad += k;
    }
    if (bad.empty()) return true;
    if (err) *err = "unknown argument(s): " + bad + " (see GET /api or this tool's inputSchema)";
    return false;
}

/* 中文主键 → 英文别名 (空格分隔, **第一个词 = 对外主键**, MCP 的 inputSchema 只列它)。
   表里同一个英文词在不同操作指向不同中文键 (op = 操作|增删, action = 操作|动作, id = 文件ID|标识,
   text = 文字|文本, mode = 模式|标识), 所以反查必须**按这条操作自己的 schema** 做 (NormalizeKeys),
   不能建一张全局反查表 —— 那必然串档。 */
static const struct { const char* cn; const char* en; } kAliasTable[] = {
    { "令牌", "token" },                 /* 插件窗 capture/input/close 的窗口句柄令牌 */
    { "插件标识", "plugin_id" },         /* 插件窗 open 的插件 id */
    { "仅可见", "visible" },             /* 插件窗列表过滤 */
    { "文件", "files" },                 /* 插件窗 drop 的文件数组 */
    { "键", "key" },                     /* 插件窗 key 注入 */
    { "键鼠", "button" },                /* 插件窗 click/down/up/drag 按键 */
    { "按钮", "button" },                /* ui_menu 行内按钮选择 */
    { "双击", "double" },                /* 插件窗 click 双击 */
    { "按住", "held" },                  /* 插件窗 move 按住 */
    { "步数", "steps" },                 /* 插件窗 drag 步数 */
    { "到x", "x2" },
    { "到y", "y2" },
    { "增量", "delta" },                 /* 插件窗 wheel 增量 */
    { "修饰", "mods" },                  /* 插件窗组合键修饰 */
    { "窗口", "window" }, { "条件", "q query" }, { "查询", "query" }, { "类型", "type" },
    { "链", "ms chain" }, { "范围", "scope" }, { "分类", "filter" }, { "条数", "limit" },
    { "偏移", "offset" }, { "字段", "fields" }, { "片段", "snippet" }, { "统计", "stats" },
    { "表格", "table" }, { "超时毫秒", "timeout" }, { "统计列", "lua_columns" },
    { "详细", "detail" }, { "图标", "icon" }, { "篇", "doc" }, { "文件ID", "id ids fileid" },
    { "路径", "path paths" }, { "递归", "recursive" }, { "操作", "action op" },
    { "打开", "open" }, { "宽度", "width" }, { "设置", "settings" }, { "全局", "global" },
    { "名称", "name" }, { "宽", "w width2" }, { "高", "h height2" }, { "行", "row" },
    { "行到", "row_to" }, { "步长", "step" }, { "跳到", "jump" }, { "扩选", "extend" },
    { "滚动", "scroll" }, { "聚焦列表", "focus_list" }, { "ID上限", "id_cap" },
    { "文字", "text" }, { "模式", "mode" }, { "执行", "execute" }, { "静默", "quiet" },
    { "追加", "append" }, { "页", "page" },
    { "档", "dim" }, { "值", "value" }, { "增删", "op" }, { "目录", "folders" },
    { "动作", "action" }, { "方向", "order" }, { "视图", "view" }, { "文本", "text" },
    { "目标", "target to dest" }, { "载荷", "payload" }, { "别名", "alias" }, { "输入", "input" },
    { "标识", "id mode" }, { "模板", "template" }, { "定义", "definition" },
    { "命令", "url" }, { "分组", "groups" }, { "剪切", "cut" }, { "排序", "sort" },
    { "启用", "enable" },
    { "画质", "quality" }, { "帧率", "fps" },
    { "最大秒数", "max_seconds" }, { "保存路径", "save_path" },
    { "打码", "mask" },                    /* 2026-11-12: 截图/录像隐私打码 */
    { "插件", "plugin" },                  /* 2026-12-22: 数据集工具 */
    { "数据集", "dataset datasets" },
    { "筛选", "filter" },
    { "进程", "process" },
    { "范围秒", "range" },
    { "进程号", "pid" },
    { "种类", "kind" },
    { "起始时间", "since" },
    { "结束时间", "until" },
    /* virtual_mouse (2026-12-27) */
    { "坐标", "space" },
    { "从x", "from_x" },
    { "从y", "from_y" },
    { "时长", "duration_ms" },
    { "等待", "wait" },
};

static void AddAliases(const std::string& cn, std::vector<std::string>& into)
{
    for (const auto& e : kAliasTable) {
        if (cn != e.cn) continue;
        const std::string s = e.en;
        size_t i = 0;
        while (i < s.size()) {
            while (i < s.size() && s[i] == ' ') i++;
            size_t j = s.find(' ', i);
            if (j == std::string::npos) j = s.size();
            if (j > i) into.push_back(s.substr(i, j - i));
            i = j;
        }
    }
}

std::string CanonEnKey(const char* cn)
{
    if (!cn) return std::string();
    for (const auto& e : kAliasTable) {
        if (strcmp(cn, e.cn) != 0) continue;
        const std::string s = e.en;
        const size_t sp = s.find(' ');
        return s.substr(0, sp == std::string::npos ? s.size() : sp);
    }
    return std::string(cn);                      /* 没别名 (x/y/shot/shot_path) = 本来就是英文主键 */
}

/* 这条操作的 schema 里有哪些中文主键 (归一与 inputSchema 英文化共用一份解析) */
static std::vector<std::string> SchemaCnKeys(const OpDef* op)
{
    std::vector<std::string> v;
    if (!op || !op->schema) return v;
    picojson::value sv;
    if (!picojson::parse(sv, op->schema).empty() || !sv.is<picojson::object>()) return v;
    const picojson::object& so = sv.get<picojson::object>();
    auto props = so.find("properties");
    if (props == so.end() || !props->second.is<picojson::object>()) return v;
    for (auto& kv : props->second.get<picojson::object>()) v.push_back(kv.first);
    return v;
}

picojson::object NormalizeKeys(const OpDef* op, const picojson::object& in, bool skipRouting)
{
    /* 别名 → 本操作的中文主键 (只按本操作的 schema 建表) */
    std::map<std::string, std::string> rev;
    const std::vector<std::string> cn = SchemaCnKeys(op);
    for (const auto& k : cn) {
        std::vector<std::string> al;
        AddAliases(k, al);
        for (const auto& a : al) rev[a] = k;
    }
    picojson::object out;
    for (const auto& kv : in) {
        const std::string& k = kv.first;
        if (skipRouting && (k == "token" || k == "op" || k == "shot" || k == "shot_path")) {
            out[k] = kv.second;                /* 不rename: handler 的 ArgAny* 照样读得到 op=增删 */
            continue;
        }
        auto it = rev.find(k);
        out[it == rev.end() ? k : it->second] = kv.second;
    }
    /* 中英两套都给了同一个参数: 中文主键赢 —— 与 ArgAnyStr/Num/Flag 的既有优先级一字不差 */
    for (const auto& k : cn) {
        auto keep = in.find(k);
        if (keep != in.end()) out[k] = keep->second;
    }
    return out;
}

std::vector<std::string> OpKeys(const OpDef* op)
{
    /* 白名单 = schema.properties 的键 + 它们的英文别名 —— 与目录/工具清单同一份事实源 */
    std::vector<std::string> v;
    for (const auto& k : SchemaCnKeys(op)) {
        v.push_back(k);
        AddAliases(k, v);
    }
    return v;
}

std::string ArgAnyStr(const Args& a, const char* cn, const char* en, const char* def)
{
    if (a.Has(cn)) return a.Str(cn, def);
    if (en && a.Has(en)) return a.Str(en, def);
    return def;
}

long long ArgAnyNum(const Args& a, const char* cn, const char* en, long long def)
{
    if (a.Has(cn)) return a.Num(cn, def);
    if (en && a.Has(en)) return a.Num(en, def);
    return def;
}

bool ArgAnyFlag(const Args& a, const char* cn, const char* en, bool def)
{
    if (a.Has(cn)) return a.Flag(cn, def);
    if (en && a.Has(en)) return a.Flag(en, def);
    return def;
}

std::vector<std::string> ArgAnyIds(const Args& a, const char* cn, const char* en)
{
    if (a.Has(cn)) return a.Ids(cn);
    if (en && a.Has(en)) return a.Ids(en);
    return {};
}

std::string ArgAnyJson(const Args& a, const char* cn, const char* en, const std::string& def)
{
    if (a.Has(cn)) return a.Json(cn, def);
    if (en && a.Has(en)) return a.Json(en, def);
    return def;
}

/* ==================== UI 线程编组通道 ====================
 * HTTP 工作线程不能直调 UI-only 宿主 API (ERR_THREAD)。
 *   Windows: 自建 message-only 通知窗把作业投给宿主 UI 线程执行, 结果留在作业里 + SetEvent,
 *            HTTP 线程同步等。队列而非单槽: 多个 HTTP 工作线程可并发投递; 一条消息只排干一条
 *            作业, 排完若还有则自己补一发 PostMessage。
 *   Linux/macOS: 宿主暴露 ui.post, 由 Qt 的 BlockingQueuedConnection 把回调搬到 Init 线程。 */
DWORD UiTimeoutFor(int opFlags)
{
    if (opFlags & OP_MODAL) return 300000;   /* 弹框等用户点: 5 分钟 */
    if (opFlags & OP_UI) return 20000;
    return 8000;
}

/* ui.post: 非 Win32 平台编组用; Windows 保留消息窗通道，此指针只用于解析，不参与调度。 */
XjsApiUiPost g_fnUiPost = nullptr;

#ifdef _WIN32
#define DA_UI_MSG (WM_APP + 21)

struct UiJob {
    std::string what;
    std::function<int(std::string*, std::string*)> run;
    std::string out, err;
    HANDLE evt = NULL;
    std::atomic<bool> done{ false };
    std::atomic<bool> cancelled{ false };
    ~UiJob() { if (evt) CloseHandle(evt); }   /* 事件句柄随最后持有者释放，超时路径不再抢关 */
};

static HWND g_msgHwnd = NULL;
static CRITICAL_SECTION g_qcs;
static std::vector<std::shared_ptr<UiJob>> g_queue;
static bool g_uiBusy = false;
static bool g_channelOk = false;

static LRESULT CALLBACK DaMsgProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == DA_UI_MSG) {
        std::shared_ptr<UiJob> job;
        EnterCriticalSection(&g_qcs);
        if (!g_uiBusy) {
            for (size_t i = 0; i < g_queue.size(); i++) {
                if (!g_queue[i]->cancelled) { job = g_queue[i]; g_queue.erase(g_queue.begin() + (long)i); break; }
            }
            if (!job) g_queue.clear();      /* 只剩超时撤销的: 等它们的人早就不在了, 丢掉 */
            else g_uiBusy = true;
        }
        LeaveCriticalSection(&g_qcs);
        if (job) {
            const int code = job->cancelled ? -99 : job->run(&job->out, &job->err);
            if (code != 0 && code != -99 && job->err.empty()) job->err = HostErrText(code);
            job->done = true;
            EnterCriticalSection(&g_qcs);
            g_uiBusy = false;
            const bool more = !g_queue.empty();
            LeaveCriticalSection(&g_qcs);
            if (job->evt) SetEvent(job->evt);
            if (more) PostMessageW(h, DA_UI_MSG, 0, 0);   /* 排干剩下的, 不等下一次外部消息 */
        }
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

bool UiPost(const char* what, std::function<int(std::string*, std::string*)> fn,
            DWORD timeoutMs, std::string* out, std::string* err)
{
    if (!g_channelOk || !g_msgHwnd) {
        if (err) *err = "界面通道不可用 (通知窗没建起来)";
        return false;
    }
    auto job = std::make_shared<UiJob>();
    job->what = what;
    job->run = std::move(fn);
    job->evt = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!job->evt) { if (err) *err = "CreateEvent 失败"; return false; }
    {
        EnterCriticalSection(&g_qcs);
        g_queue.push_back(job);
        LeaveCriticalSection(&g_qcs);
    }
    if (!PostMessageW(g_msgHwnd, DA_UI_MSG, 0, 0)) {
        EnterCriticalSection(&g_qcs);
        for (size_t i = 0; i < g_queue.size(); i++)
            if (g_queue[i] == job) { g_queue.erase(g_queue.begin() + (long)i); break; }
        LeaveCriticalSection(&g_qcs);
        if (err) *err = "投递到 UI 线程失败";
        return false;
    }
    const DWORD r = WaitForSingleObject(job->evt, timeoutMs);
    if (r != WAIT_OBJECT_0) {
        job->cancelled = true;                       /* UI 线程走到时会跳过它 (可能正卡在弹框里) */
        if (r == WAIT_TIMEOUT) {
            /* 还在队列里就摘掉；已被 UI 线程取走则让 UI 持有到执行完再释放句柄 */
            EnterCriticalSection(&g_qcs);
            for (size_t i = 0; i < g_queue.size(); i++)
                if (g_queue[i] == job) { g_queue.erase(g_queue.begin() + (long)i); break; }
            LeaveCriticalSection(&g_qcs);
        }
        if (err) *err = "等宿主 UI 线程执行超时 (" + std::string(what) + ")";
        return false;
    }
    if (!job->err.empty()) { if (err) *err = job->err; return false; }
    if (out) *out = job->out;
    return true;
}
#else
static bool g_channelOk = false;

struct UiJob {
    std::string what;
    std::function<int(std::string*, std::string*)> run;
    std::string out, err;
};

static int UiTrampoline(void* p)
{
    UiJob* job = static_cast<UiJob*>(p);
    if (!job) return XJS_PLUGIN_ERR_ARG;
    const int code = job->run(&job->out, &job->err);
    if (code != 0 && job->err.empty()) job->err = HostErrText(code);
    return code;
}

bool UiPost(const char* what, std::function<int(std::string*, std::string*)> fn,
            DWORD timeoutMs, std::string* out, std::string* err)
{
    if (!g_fnUiPost || !g_ctx) {
        if (err) *err = "界面通道不可用 (宿主没有 ui.post)";
        return false;
    }
    UiJob job;
    job.what = what;
    job.run = std::move(fn);
    const int rc = g_fnUiPost(g_ctx, &UiTrampoline, &job, (unsigned)timeoutMs);
    if (rc != 0) {
        if (err) *err = job.err.empty() ? ("界面作业失败: " + std::string(what)) : job.err;
        return false;
    }
    if (!job.err.empty()) { if (err) *err = job.err; return false; }
    if (out) *out = job.out;
    return true;
}
#endif

/* ==================== 截图 ==================== */
#ifdef _WIN32
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002   /* Win 8.1+; 旧 SDK 头缺此宏 */
#endif

/* GDI+ 生命周期: 首次用到时起一次, 与进程同寿 (httplib 线程池并发触发由 magic static 串行化) */
bool GdiplusEnsure()
{
    static bool ok = []() {
        Gdiplus::GdiplusStartupInput in;
        ULONG_PTR tok = 0;
        return Gdiplus::GdiplusStartup(&tok, &in, NULL) == Gdiplus::Ok && tok != 0;
    }();
    return ok;
}

static bool BitmapHasInk(HBITMAP bmp, int w, int h)
{
    int nonblack = 0;
    HDC chk = CreateCompatibleDC(NULL);
    if (!chk) return true;                     /* 检不了就当有内容, 别把好帧判死 */
    HGDIOBJ o2 = SelectObject(chk, bmp);
    for (int yy = 0; yy < h && nonblack == 0; yy += 48)
        for (int xx = 0; xx < w && nonblack == 0; xx += 48) {
            COLORREF c = GetPixel(chk, xx, yy);
            if (GetRValue(c) + GetGValue(c) + GetBValue(c) > 15) nonblack++;
        }
    SelectObject(chk, o2);
    DeleteDC(chk);
    return nonblack > 0;
}

/* 旧宿主降级: 本进程可见搜索窗里面积最大者 (类名全部搜索窗共用)。
   纯枚举/只读, 绝不 ShowWindow/SetForegroundWindow —— 窗口状态不从 HTTP 线程碰 */
static HWND FindVisibleSearchWindow()
{
    struct Pick { HWND hw; long long area; } pick = { NULL, 0 };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Pick* p = (Pick*)lp;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != GetCurrentProcessId()) return TRUE;
        if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
        wchar_t cls[64];
        if (GetClassNameW(h, cls, 64) == 0 || wcscmp(cls, L"SnailQuickSearchWnd") != 0) return TRUE;
        RECT r;
        if (!GetWindowRect(h, &r)) return TRUE;
        const long long a = (long long)(r.right - r.left) * (r.bottom - r.top);
        if (a > p->area) { p->hw = h; p->area = a; }
        return TRUE;
    }, (LPARAM)&pick);
    return pick.hw;
}

/* 后台抓帧的**唯一本体**: PrintWindow(PW_RENDERFULLCONTENT) → 32bpp top-down DIB。
   截图降级直抓 与 GIF 录制都走这一条 (api_gif.cpp 的录制线程自己按帧率调
   GrabWindowBgra, 不编组到 UI 线程)。PW_RENDERFULLCONTENT 由 DWM 出帧, 不向窗口
   线程发 WM_PRINT, 跨线程安全; **不激活窗口、不抢前台焦点、不临时亮窗**。
   outBmp 出参 = 含该帧的兼容位图 (调用方 DeleteObject); bgra 非空时同时给出
   32bpp BGRA 像素 (调用方可直接逐像素比对/量化, 不必再从 PNG 解回来)。 */
static bool GrabWindowDib(HWND hw, HBITMAP* outBmp, std::vector<uint8_t>* bgra,
                          int* w, int* h, std::string* err)
{
    *outBmp = NULL;
    if (!IsWindow(hw)) { *err = "窗口句柄失效"; return false; }
    RECT rc;
    if (!GetWindowRect(hw, &rc) || rc.right <= rc.left || rc.bottom <= rc.top) {
        *err = "窗口尺寸异常"; return false;
    }
    *w = rc.right - rc.left;
    *h = rc.bottom - rc.top;
    HDC wdc = GetDC(hw);
    if (!wdc) { *err = "GetDC 失败"; return false; }
    HDC mdc = CreateCompatibleDC(wdc);
    HBITMAP bmp = CreateCompatibleBitmap(wdc, *w, *h);
    ReleaseDC(hw, wdc);
    if (!mdc || !bmp) {
        if (mdc) DeleteDC(mdc);
        if (bmp) DeleteObject(bmp);
        *err = "离屏 DC/位图创建失败";
        return false;
    }
    HGDIOBJ old = SelectObject(mdc, bmp);
    BOOL got = PrintWindow(hw, mdc, PW_RENDERFULLCONTENT);
    SelectObject(mdc, old);      /* GetDIBits 前先把位图摘出来 (选入 DC 时取 DIB 不可靠) */
    if (got && bgra) {
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = *w;
        bi.bmiHeader.biHeight = -(*h);      /* top-down */
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        bgra->assign((size_t)(*w) * (size_t)(*h) * 4, 0);
        got = GetDIBits(mdc, bmp, 0, (UINT)(*h), bgra->data(), &bi, DIB_RGB_COLORS) != 0;
    }
    DeleteDC(mdc);
    if (!got) { DeleteObject(bmp); *err = "PrintWindow 取帧失败 (窗口可能被隐藏/已关闭)"; return false; }
    *outBmp = bmp;
    return true;
}

/* 给 GIF 录制的抓帧口: 同一条 PrintWindow 路径, 只要 BGRA 像素。
   PrintWindow 的 A 通道无保证, 窗口全帧不透明 → 强制 255。 */
bool GrabWindowBgra(HWND hw, std::vector<uint8_t>* bgra, int* w, int* h, std::string* err)
{
    bgra->clear();
    HBITMAP bmp = NULL;
    if (!GrabWindowDib(hw, &bmp, bgra, w, h, err)) return false;
    DeleteObject(bmp);
    for (size_t i = 3; i < bgra->size(); i += 4) (*bgra)[i] = 255;
    return true;
}

/* PW_RENDERFULLCONTENT 由 DWM 出帧, 不向窗口线程发 WM_PRINT, 跨线程安全;
   全黑检测兜底: 隐藏/虚拟化的窗可能拿到空帧, 如实报错不交黑图 */
static bool CaptureDirectPng(std::string* png, int* w, int* h, std::string* err)
{
    HWND hw = FindVisibleSearchWindow();
    if (!hw) { *err = "主窗口不可见 (可能在托盘或已关闭); 升级宿主后可走 window.capture 抓隐藏窗"; return false; }
    HBITMAP bmp = NULL;
    if (!GrabWindowDib(hw, &bmp, NULL, w, h, err)) return false;
    if (!BitmapHasInk(bmp, *w, *h)) { DeleteObject(bmp); *err = "截到全黑画面 (窗口被虚拟化), 已拒绝返回"; return false; }
    bool ok = false;
    if (GdiplusEnsure()) {
        IStream* st = nullptr;
        if (CreateStreamOnHGlobal(NULL, TRUE, &st) == S_OK && st) {
            Gdiplus::Bitmap gb(bmp, NULL);
            /* PNG encoder CLSID = 系统组件 GUID 恒定, 不走 GetEncoderClsid 枚举 */
            static const CLSID kPng = { 0x557CF406, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };
            if (gb.Save(st, &kPng, NULL) == Gdiplus::Ok) {
                STATSTG sg = {};
                if (st->Stat(&sg, STATFLAG_NONAME) == S_OK && sg.cbSize.QuadPart > 0) {
                    LARGE_INTEGER zero = {};
                    if (st->Seek(zero, STREAM_SEEK_SET, NULL) == S_OK) {
                        const size_t n = (size_t)sg.cbSize.QuadPart;
                        std::vector<char> buf(n);
                        ULONG rd = 0;
                        if (st->Read(buf.data(), (ULONG)n, &rd) == S_OK && rd > 0) {
                            png->assign(buf.data(), rd);
                            ok = true;
                        }
                    }
                }
            }
            st->Release();
        }
    }
    DeleteObject(bmp);
    if (!ok && err->empty()) *err = "PNG 编码失败";
    return ok;
}
#else
/* Linux/macOS: 不走 GDI+ 直抓；有宿主 window.capture 时由 GrabWindowPng 走编组，
   没有宿主 API 就明确报错，不返回假图。 */
bool GrabWindowBgra(HWND, std::vector<uint8_t>*, int*, int*, std::string* err)
{
    if (err) *err = "当前平台没有直抓帧（需宿主 window.capture）";
    return false;
}

static bool CaptureDirectPng(std::string*, int*, int*, std::string* err)
{
    if (err) *err = "当前平台没有直抓帧（需宿主 window.capture）";
    return false;
}
#endif

/* 截图目标: 0 = 搜索窗 (按令牌), 1 = 设置窗单例, 2 = 商城窗单例 (2026-11-11) */
bool GrabWindowPng(XjsWindowToken windowToken, int targetKind, std::string* png, int* w, int* h, std::string* err)
{
    /* 目标 = 设置窗/商城窗时走对应 capture (单例自寻窗, 不收令牌); 降级直抓只认搜索窗, 不适用 */
    const bool auxWin = targetKind != 0;
    const bool hostApi = auxWin ? true : (g_fnCapture != nullptr);
    if (targetKind == 1 && !g_fnSetCap) {
        *err = "设置窗截图要宿主的 settings.capture 扩展 API, 当前宿主太旧没有它";
        return false;
    }
    if (targetKind == 2 && !g_fnMkCap) {
        *err = "商城窗截图要宿主的 market.capture 扩展 API, 当前宿主太旧没有它";
        return false;
    }
    if (hostApi) {
        /* 宿主 API 仅 UI 线程 → 编组过去 (可见窗含被遮挡/后台直接 PrintWindow 取帧, 窗口一动不动;
           托盘/最小化时宿主 SW_SHOWNOACTIVATE 临时亮一下——不激活、不抢前台焦点——抓完原样还原)。
           尺寸与 PNG 拼成 "宽\n高\n<二进制>" 一条串带回 (JSON 字符串装不下裸字节) */
        auto capCall = [&](int* ww, int* hh, char* b, int need) -> int {
            if (targetKind == 1) return g_fnSetCap(g_ctx, ww, hh, b, need);
            if (targetKind == 2) return g_fnMkCap(g_ctx, ww, hh, b, need);
            return g_fnCapture(g_ctx, (XjsWindowToken)windowToken, ww, hh, b, need);
        };
        std::string out, e;
        const bool ok = UiPost("capture", [&](std::string* o, std::string* er) -> int {
            /* 两段式探测与回取之间画面可能再动 (悬停衰减/图标加载/设置页活定时器):
               宿主对超限回 ERR_OVERFLOW (2026-11-11 起, 此前静默截半张 PNG) → 重探;
               回取比探测**小** = 两次编码间画面变了但这一帧完整 → 直接收下。 */
            for (int attempt = 0; attempt < 3; attempt++) {
                int ww = 0, hh = 0;
                const int need = capCall(&ww, &hh, nullptr, 0);
                if (need <= 0) { if (er) *er = std::string("截图失败: ") + HostErrText(need); return -1; }
                std::vector<char> b((size_t)need + 262144, 0);
                const int got = capCall(&ww, &hh, b.data(), need + 262144);
                if (got == XJS_PLUGIN_ERR_OVERFLOW) continue;
                if (got < 0) { if (er) *er = std::string("截图失败: ") + HostErrText(got); return -1; }
                /* 两段式探测与回取之间画面可能再动；多留 256KB 余量，
                   避免 PNG 在两次编码之间变大时被 cap 截断。 */
                o->reserve((size_t)got + 32);
                *o = std::to_string(ww) + "\n" + std::to_string(hh) + "\n";
                o->append(b.data(), (size_t)got);
                return 0;
            }
            if (er) *er = "截图画面持续在变 (动画中?), 稍后重试";
            return -1;
        }, 20000, &out, &e);
        if (ok) {
            const size_t p1 = out.find('\n');
            const size_t p2 = p1 == std::string::npos ? std::string::npos : out.find('\n', p1 + 1);
            if (p1 != std::string::npos && p2 != std::string::npos) {
                if (w) *w = atoi(out.substr(0, p1).c_str());
                if (h) *h = atoi(out.substr(p1 + 1, p2 - p1 - 1).c_str());
                png->assign(out, p2 + 1, std::string::npos);
                return true;
            }
            if (err) *err = "截图回包格式异常";
            return false;
        }
        if (err && !e.empty()) *err = e;
        return false;   /* 宿主通道在 = 不走降级 (降级只能抓可见窗, 会给出与真实原因不符的失败) */
    }
    return CaptureDirectPng(png, w, h, err);
}

/* 任意端点都能带 shot=1 / shot=file, 把窗口当前帧附进响应 (数据 + 证据一次拿齐)。
   file 模式要 请求头 X-File-Save + 「允许截图落盘」(独立开关, 默认关) —— 截的是画面不是用户文件,
   跟「允许改磁盘」「允许 GIF 录屏落盘」是三道各管各的闸; 网页跨站既发不出自定义头也读不回内容。
   连续录像不走这里, 走 record_gif_start (自己的闸 + 恒回文件路径)。
   落盘只写 .png 且**不覆盖已存在的文件** (CREATE_NEW 原子判定, 不是"先看再写"那种会被抢的缝)。 */
void AppendShotJson(const Args& a, std::string* objJson, std::string* err, bool allowFileSaveHeader)
{
    std::string low = a.Str("shot");
    for (auto& c : low) c = (char)tolower((unsigned char)c);
    const bool b64 = (low == "1" || low == "true" || low == "on");
    const bool toFile = (low == "file");
    if (!b64 && !toFile) return;
    if (objJson->empty() || objJson->back() != '}') { if (err) *err = "shot 只能附在 JSON 对象响应后面"; return; }
    std::string png, e;
    int w = 0, h = 0;
    const std::string tgt = ArgAnyStr(a, "目标", "target", "");
    const int targetKind = (tgt == "设置窗" || tgt == "settings") ? 1
                         : (tgt == "商城窗" || tgt == "market") ? 2 : 0;
    const XjsWindowToken windowToken = (XjsWindowToken)ArgAnyNum(a, "窗口", "window", 0);
    /* 打码 (2026-11-12): 先解析规格、先取几何, 再截图 —— 参数写错时**宁可不出图**, 也不出
       "以为遮了其实没遮"的图。几何与截图两次编组之间只隔毫秒, 用户可以接受;
       反过来先截后取几何, 中途滚一下列就整体错位 (遮在空白上, 文件名照样清楚)。 */
    MaskSpec mask;
    MaskLayout lay;
    bool ok = false;
    std::string maskErr;
    if (!MaskParse(a, &mask, &maskErr)) {
        e = maskErr;
    } else if (mask.any && !MaskBuild(mask, windowToken, targetKind, &lay, &e)) {
        /* e = 人话原因 (宿主太旧 / 界面线程忙) */
    } else {
        ok = GrabWindowPng(windowToken, targetKind, &png, &w, &h, &e);
        if (ok && mask.any && !lay.rects.empty()) {
            std::string me;
            if (!MaskPngBytes(&png, lay, &me)) { ok = false; e = me; }
        }
    }
    if (!ok && e.empty()) e = "截图失败";
    const std::string maskNote = mask.any ? MaskDescribe(mask, lay) : std::string();
    const std::string maskJson = mask.any
        ? ",\"mask\":" + JStr(maskNote)
        : std::string();
    std::string add;
    if (ok && toFile) {
        const std::string rel = a.Str("shot_path");
        if (rel.empty())
            e = "shot=file 需要 shot_path 参数 (保存路径)";
        else if (!g_shotSaveAllow)
            e = "截图落盘要在 设置-插件-MCP 服务 打开「允许截图落盘」(默认关; 与「允许改磁盘」"
                "「允许 GIF 录屏落盘」是三道各管各的闸)";
        else if (!allowFileSaveHeader)
            e = "shot=file 需要请求头 X-File-Save: 1 (防网页跨站驱动写入; curl 加 -H \"X-File-Save: 1\")";
        else {
            const std::wstring want = Utf8ToW(rel);
            std::wstring full;
            const DWORD n = GetFullPathNameW(want.c_str(), 0, nullptr, nullptr);
            if (n > 0) {
                std::wstring fx(n, L'\0');
                const DWORD r = GetFullPathNameW(want.c_str(), n, fx.data(), nullptr);
                if (r > 0 && r < n) {
                    fx.resize(r);
                    /* 只许 .png: 给了别的扩展名就换掉, 没给就补上 (调用方拿到的永远是 PNG 字节) */
                    const size_t slash = XjsMcpLastPathSep(fx);
                    const size_t dot = fx.find_last_of(L'.');
                    if (XjsMcpIsPathSep(fx.back()))
                        e = "shot_path 要给文件名, 不是目录: " + W2Utf8(fx);
                    else if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash))
                        fx += L".png";
                    else if (_wcsicmp(fx.c_str() + dot + 1, L"png") != 0)
                        fx = fx.substr(0, dot + 1) + L"png";
                    const size_t start = (fx.size() >= 3 && fx[1] == L':' && fx[2] == L'\\') ? 3 : 1;
                    for (size_t i = start; e.empty() && i + 1 < fx.size(); i++)
                        if (XjsMcpIsPathSep(fx[i]))
                            CreateDirectoryW(fx.substr(0, i).c_str(), nullptr);   /* 已存在 = 忽略 */
                    const HANDLE f = e.empty()
                        ? CreateFileW(fx.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)
                        : INVALID_HANDLE_VALUE;
                    if (f == INVALID_HANDLE_VALUE) {
                        if (e.empty()) {
                            const DWORD le = GetLastError();
                            e = (le == ERROR_FILE_EXISTS || le == ERROR_ALREADY_EXISTS)
                                ? "shot_path 已存在, 不覆盖别人的文件: " + W2Utf8(fx) + " (换个文件名)"
                                : "shot_path 无法写入 (路径/权限?): " + W2Utf8(fx);
                        }
                    } else {
                        DWORD put = 0;
                        const BOOL wrote = WriteFile(f, png.data(), (DWORD)png.size(), &put, nullptr);
                        CloseHandle(f);
                        if (wrote && put == png.size())
                            add = ",\"shot\":{\"mode\":\"file\",\"mime\":\"image/png\",\"w\":" + std::to_string(w) +
                                  ",\"h\":" + std::to_string(h) + ",\"bytes\":" + std::to_string(png.size()) +
                                  ",\"path\":" + JStr(W2Utf8(fx)) + maskJson + "}";
                        else {
                            DeleteFileW(fx.c_str());      /* 自己刚建的半截文件, 别留在盘上 */
                            e = "截图写文件失败";
                        }
                    }
                }
            } else
                e = "shot_path 不是合法路径";
        }
    } else if (ok) {
        add = ",\"shot\":{\"mime\":\"image/png\",\"w\":" + std::to_string(w) + ",\"h\":" + std::to_string(h) +
              ",\"bytes\":" + std::to_string(png.size()) + maskJson +
              ",\"base64\":\"" + B64Encode(png.data(), png.size()) + "\"}";
    }
    const size_t at = objJson->rfind('}');
    /* 宿主是 "{}" (OpShot 空对象起底) 时没有前键, 逗号前缀会拼出 "{,"shot":…}" 坏 JSON */
    const bool bareObj = (at == 1 && objJson->size() == 2);
    if (add.empty()) {
        objJson->insert(at, std::string(bareObj ? "" : ",") + "\"shot\":null,\"shot_error\":" + JStr(e));
        if (err) *err = e;
    } else {
        objJson->insert(at, bareObj ? add.substr(1) : add);
    }
}

/* ==================== 宿主 API 解析 ==================== */
static void* Q(const char* name)
{
    if (!g_host || g_host->size < offsetof(XjsPluginHost, QueryApi) + sizeof(void*)) return nullptr;
    return g_host->QueryApi(g_ctx, name);
}

#define RESOLVE(field, macro) field = (decltype(field))Q(macro)
void ResolveHostApis()
{
    RESOLVE(g_fnSelect, XJS_API_WINDOW_SELECT);
    RESOLVE(g_fnClipFiles, XJS_API_CLIPBOARD_FILES);
    RESOLVE(g_fnSetGet, XJS_API_SETTINGS_GET);
    RESOLVE(g_fnSetSet, XJS_API_SETTINGS_SET);
    RESOLVE(g_fnGlobGet, XJS_API_GLOBAL_GET);
    RESOLVE(g_fnGlobSet, XJS_API_GLOBAL_SET);
    RESOLVE(g_fnWinEnum, XJS_API_WINDOWS_ENUM);
    RESOLVE(g_fnWinState, XJS_API_WINDOW_STATE);
    RESOLVE(g_fnWinCmd, XJS_API_WINDOW_CMD);
    RESOLVE(g_fnWinCreate, XJS_API_WINDOW_CREATE);
    RESOLVE(g_fnWinEnsure, XJS_API_WINDOW_ENSURE);
    RESOLVE(g_fnWinMove, XJS_API_WINDOW_MOVE);
    RESOLVE(g_fnModesList, XJS_API_MODES_LIST);
    RESOLVE(g_fnModesAdd, XJS_API_MODES_ADD);
    RESOLVE(g_fnModesRemove, XJS_API_MODES_REMOVE);
    RESOLVE(g_fnModesApply, XJS_API_MODES_APPLY);
    RESOLVE(g_fnPluginsList, XJS_API_PLUGINS_LIST);
    RESOLVE(g_fnPluginsState, XJS_API_PLUGINS_STATE);
    RESOLVE(g_fnMsgSend, XJS_API_MSG_SEND);
    RESOLVE(g_fnMsgBroadcast, XJS_API_MSG_BROADCAST);
    RESOLVE(g_fnSkinsList, XJS_API_SKINS_LIST);
    RESOLVE(g_fnLangsList, XJS_API_LANGS_LIST);
    RESOLVE(g_fnWinResult, XJS_API_WINDOW_RESULT);
    RESOLVE(g_fnWinSel, XJS_API_WINDOW_SELECTION);
    RESOLVE(g_fnHostedFolders, XJS_API_HOSTED_FOLDERS);
    RESOLVE(g_fnHostedToggle, XJS_API_HOSTED_TOGGLE);
    RESOLVE(g_fnHostedChain, XJS_API_HOSTED_CHAIN);
    RESOLVE(g_fnUrlRun, XJS_API_URL_RUN);
    RESOLVE(g_fnCapture, XJS_API_WINDOW_CAPTURE);
    RESOLVE(g_fnSidebarSet, XJS_API_SIDEBAR_SET);
    RESOLVE(g_fnChainSet, XJS_API_SEARCH_CHAIN_SET);
    RESOLVE(g_fnSetWin, XJS_API_SETTINGS_WINDOW);
    RESOLVE(g_fnSetCap, XJS_API_SETTINGS_CAPTURE);
    RESOLVE(g_fnWinSnippet, XJS_API_WINDOW_SNIPPET);
    RESOLVE(g_fnCfgGet, XJS_API_CONFIG_GET);
    RESOLVE(g_fnCfgSet, XJS_API_CONFIG_SET);
    RESOLVE(g_fnConfirm, XJS_API_UI_CONFIRM);
    RESOLVE(g_fnAppQuit, XJS_API_APP_QUIT);   /* 2026-12-10: 正常退出 */
    RESOLVE(g_fnSaveDb, XJS_API_APP_SAVE_DATABASE);
    RESOLVE(g_fnRebuild, XJS_API_APP_REBUILD_INDEX);
    RESOLVE(g_fnProcInfo, XJS_API_APP_PROCESS_INFO);
    RESOLVE(g_fnPluginsSetEnable, XJS_API_PLUGINS_SETENABLE);   /* 2026-11-11 四批: 插件启停/配置/商城窗 */
    RESOLVE(g_fnPluginsCfg, XJS_API_PLUGINS_CONFIG);
    RESOLVE(g_fnPluginsCfgSet, XJS_API_PLUGINS_CONFIG_SET);
    RESOLVE(g_fnMkWin, XJS_API_MARKET_WINDOW);
    RESOLVE(g_fnMkCap, XJS_API_MARKET_CAPTURE);
    RESOLVE(g_fnWinLayout, XJS_API_WINDOW_LAYOUT);
    RESOLVE(g_fnWinInput, XJS_API_WINDOW_INPUT);
    RESOLVE(g_fnUiMenu, XJS_API_UI_MENU);
    RESOLVE(g_fnVirtMouse, XJS_API_UI_VIRTUAL_MOUSE);
    RESOLVE(g_fnPluginWins, XJS_API_PLUGIN_WINDOWS);
    RESOLVE(g_fnPluginWinCap, XJS_API_PLUGIN_CAPTURE);
    RESOLVE(g_fnPluginWinInput, XJS_API_PLUGIN_INPUT);
    RESOLVE(g_fnPluginWinOpen, XJS_API_PLUGIN_OPEN);
    RESOLVE(g_fnPluginWinClose, XJS_API_PLUGIN_CLOSE);
    RESOLVE(g_fnUiPost, XJS_API_UI_POST);
}
#undef RESOLVE

/* 需要的宿主 API 缺了要当场点名 (旧宿主降级 = 说清缺哪一条), 不许静默做成半套 */
std::string MissingApiText(const OpDef* op, const Args& a)
{
    if (!op) return {};
    const std::string n = op->name;
    auto need = [&](const void* fn, const char* api) -> std::string {
        return fn ? std::string()
                  : (n + ": 这条要宿主的 " + api + " 扩展 API, 当前宿主太旧没有它");
    };
    if (n == "select_items")      return need((const void*)g_fnSelect, "window.select");
    if (n == "get_selection")     return need((const void*)g_fnWinSel, "window.selection");
    if (n == "get_window_result") {
        const std::string m = need((const void*)g_fnWinResult, "window.result");
        if (!m.empty()) return m;
        return ArgAnyFlag(a, "片段", "snippet", false)
                   ? need((const void*)g_fnWinSnippet, "window.snippet") : std::string();
    }
    if (n == "get_window_state")  return need((const void*)g_fnWinState, "window.state");
    if (n == "clipboard_files")   return need((const void*)g_fnClipFiles, "clipboard.files");
    if (n == "run_url")           return need((const void*)g_fnUrlRun, "url.run");
    if (n == "set_settings")      return need((const void*)g_fnSetSet, "settings.set");
    if (n == "get_settings")      return need((const void*)g_fnSetGet, "settings.get");
    if (n == "set_sidebar")       return need((const void*)g_fnSidebarSet, "sidebar.set");
    if (n == "toggle_chip")       return need((const void*)g_fnHostedToggle, "hosted.toggle");
    if (n == "set_scope")         return need((const void*)g_fnHostedFolders, "hosted.folders");
    if (n == "get_chain")         return need((const void*)g_fnHostedChain, "hosted.chain");
    if (n == "set_search") {
        if (ArgAnyFlag(a, "追加", "append", false)) return {};   /* 追加模式 = 老的 SearchSetText, 固定成员 */
        return need((const void*)g_fnChainSet, "search.chainSet");   /* 缺省整链替换 */
    }
    if (n == "settings_window") return need((const void*)g_fnSetWin, "settings.window");
    if (n == "plugin_enable")     return need((const void*)g_fnPluginsSetEnable, "plugins.setEnable");
    if (n == "get_plugin_config") return need((const void*)g_fnPluginsCfg, "plugins.config");
    if (n == "set_plugin_config") return need((const void*)g_fnPluginsCfgSet, "plugins.configSet");
    if (n == "market_window") return need((const void*)g_fnMkWin, "market.window");
    if (n == "window_input") return need((const void*)g_fnWinInput, "window.input");
    if (n == "ui_menu") return need((const void*)g_fnUiMenu, "ui.menu");
    if (n == "virtual_mouse") return need((const void*)g_fnVirtMouse, "ui.virtualMouse");
    if (n == "plugin_windows") return need((const void*)g_fnPluginWins, "pluginwindow.list");
    if (n == "plugin_window_capture") return need((const void*)g_fnPluginWinCap, "pluginwindow.capture");
    if (n == "plugin_window_input") return need((const void*)g_fnPluginWinInput, "pluginwindow.input");
    if (n == "plugin_window_open") return need((const void*)g_fnPluginWinOpen, "pluginwindow.open");
    if (n == "plugin_window_close") return need((const void*)g_fnPluginWinClose, "pluginwindow.close");
    /* 打了码就一定要 window.layout (列矩形): 缺它只有两条路 —— 不打码 (泄漏) 或瞎猜 (打歪),
       两条都不能忍, 所以当场点名, 让调用方决定"升级宿主"还是"明确接受不打码" */
    const bool wantMask = a.Has("打码") || a.Has("mask");
    if (n == "take_screenshot") {
        const std::string t = ArgAnyStr(a, "目标", "target", "");
        if (t == "设置窗" || t == "settings") return need((const void*)g_fnSetCap, "settings.capture");
        if (t == "商城窗" || t == "market") return need((const void*)g_fnMkCap, "market.capture");
        if (wantMask) return need((const void*)g_fnWinLayout, "window.layout (打码要它报列表列矩形)");
        return {};   /* 搜索窗缺 window.capture 有降级直抓路径 */
    }
    if (n == "record_gif_start" && wantMask)
        return need((const void*)g_fnWinLayout, "window.layout (打码要它报列表列矩形)");
    /* record_gif_start / record_gif_stop 自己 PrintWindow 抓帧, 不借宿主 capture
       编码, 也不新增宿主 API: 按令牌定位搜索窗有 window.state 更准、没有则降级认窗,
       设置窗/商城窗直接按注册类名找, 所以这里不需要点名任何扩展 API。 */
    if (n == "list_modes")        return need((const void*)g_fnModesList, "modes.list");
    if (n == "list_plugins")      return need((const void*)g_fnPluginsList, "plugins.list");
    if (n == "plugin_message") {
        const bool to = !ArgAnyStr(a, "目标", "target", "").empty();
        return need(to ? (const void*)g_fnMsgSend : (const void*)g_fnMsgBroadcast,
                    to ? "msg.send" : "msg.broadcast");
    }
    if (n == "list_datasets" || n == "query_dataset")
        return need((const void*)g_fnMsgSend, "msg.send");
    if (n == "list_windows") {
        const std::string m = need((const void*)g_fnWinEnum, "windows.enum");
        return !m.empty() ? m : (ArgAnyFlag(a, "详细", "detail", true)
                                     ? need((const void*)g_fnWinState, "window.state") : std::string());
    }
    if (n == "sort_view") {
        if (!ArgAnyStr(a, "视图", "view", "").empty()) {
            const std::string m = need((const void*)g_fnSetSet, "settings.set");
            if (!m.empty()) return m;
        }
        if (!ArgAnyStr(a, "排序", "sort", "").empty()) return need((const void*)g_fnUrlRun, "url.run");
        return std::string();
    }
    if (n == "set_preview") {
        if (!ArgAnyStr(a, "打开", "open", "").empty() || !ArgAnyStr(a, "宽度", "width", "").empty()) {
            const std::string m = need((const void*)g_fnSetSet, "settings.set");
            if (!m.empty()) return m;
        }
        return need((const void*)g_fnSelect, "window.select");   /* 换预览目标 = 选中它 */
    }
    if (n == "window_command") {
        std::string w = ArgAnyStr(a, "操作", "action", "");
        if (w == "唤起") w = "show";
        else if (w == "取窗") w = "ensure";
        else if (w == "摆放") w = "move";
        if (w == "create" || w == "新建") return need((const void*)g_fnWinCreate, "window.create");
        if (w == "ensure") return need((const void*)g_fnWinEnsure, "window.ensure");
        if (w == "move")   return need((const void*)g_fnWinMove, "window.move");
        return need((const void*)g_fnWinCmd, "window.cmd");
    }
    if (n == "modes_manage") {
        const std::string w = ArgAnyStr(a, "操作", "action", "");
        if (w == "add")    return need((const void*)g_fnModesAdd, "modes.add");
        if (w == "remove") return need((const void*)g_fnModesRemove, "modes.remove");
        return need((const void*)g_fnModesApply, "modes.apply");
    }
    return std::string();
}

/* ==================== 配置 ==================== */
static void LoadConfig()
{
    g_token.clear();
    g_opsAllow = true;
    g_diskAllow = false;
    g_shotSaveAllow = false;
    g_gifSaveAllow = false;
    g_gifMaxSec = 30;
    g_confirmWrites = true;
    g_opDirs.clear();
    g_limitMax = 500;
    std::string port, raw;
    if (g_fnCfgGet) {
        const int n = g_fnCfgGet(g_ctx, nullptr, 0);
        if (n > 0) {
            std::vector<char> b((size_t)n + 1, 0);
            g_fnCfgGet(g_ctx, b.data(), n + 1);
            raw.assign(b.data(), (size_t)n);
        }
    }
    picojson::value v;
    if (!raw.empty() && picojson::parse(v, raw).empty() && v.is<picojson::object>()) {
        const picojson::object& o = v.get<picojson::object>();
        auto at = [&o](const char* k) -> std::string {
            auto it = o.find(k);
            if (it == o.end()) return "";
            if (it->second.is<std::string>()) return it->second.get<std::string>();
            return it->second.serialize();
        };
        g_token = at("令牌");
        port = at("端口");
        const std::string ops = at("允许界面操作");
        g_opsAllow = ops.empty() ? true : (ops != "0" && ops != "false");
        const std::string disk = at("允许改磁盘");
        g_diskAllow = (disk == "1" || disk == "true");
        const std::string shotSave = at("允许截图落盘");
        g_shotSaveAllow = (shotSave == "1" || shotSave == "true");
        const std::string gifSave = at("允许 GIF 录屏落盘");
        g_gifSaveAllow = (gifSave == "1" || gifSave == "true");
        const std::string gifMax = at("最大录制秒数");
        if (!gifMax.empty()) {
            const int n = atoi(gifMax.c_str());
            if (n >= 5 && n <= 120) g_gifMaxSec = n;   /* manifest 的 5~120, 与写入校验同一口径 */
        }
        const std::string cfm = at("危险动作要确认");
        g_confirmWrites = cfm.empty() ? true : (cfm != "0" && cfm != "false");
        /* 允许操作的目录: 一行一条, 空行忽略; 归一成绝对路径 + 尾路径分隔符 (前缀比对用, 大小写不敏感) */
        const std::wstring dirs = Utf8ToW(at("允许操作的目录"));
        size_t i = 0;
        while (i <= dirs.size()) {
            size_t j = dirs.find(L'\n', i);
            if (j == std::wstring::npos) j = dirs.size();
            std::wstring one = dirs.substr(i, j - i);
            while (!one.empty() && (one.back() == L'\r' || one.back() == L' ' || one.back() == L'\t')) one.pop_back();
            size_t b = 0;
            while (b < one.size() && (one[b] == L' ' || one[b] == L'\t')) b++;
            one = one.substr(b);
            if (!one.empty()) {
                std::wstring full = NormalizePath(one);
                if (!full.empty()) {
#ifdef _WIN32
                    if (full.back() != L'\\') full += L'\\';
#else
                    if (full.back() != L'/') full += L'/';
#endif
                    g_opDirs.push_back(full);
                }
            }
            i = j + 1;
        }
        const std::string lim = at("单次返回条数上限");
        if (!lim.empty()) { const int n = atoi(lim.c_str()); if (n >= 1 && n <= 100000) g_limitMax = n; }
    }
    if (!port.empty()) {
        const int p = atoi(port.c_str());
        if (p >= 1024 && p <= 65535) g_port = p;
    }
}

/* 用户在商城详情页改过配置 → 立刻重读 (端口要重启插件才生效, 话术里说清) */
extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnConfigChanged(XjsPluginCtx*, const char* keysJsonUtf8)
{
    LoadConfig();
    DlLog(1, "mcp-service: 配置已改动并重新读取 (" + std::string(keysJsonUtf8 ? keysJsonUtf8 : "") +
              "; 端口/令牌改动要禁用再启用本插件或重启程序才生效)");
}

/* ==================== 路由 ==================== */
static void JsonRes(httplib::Response& res, int status, const std::string& body)
{
    res.status = status;
    res.set_content(body, "application/json; charset=utf-8");
}

static std::string ErrBody(const std::string& msg) { return "{\"ok\":false,\"error\":" + JStr(msg) + "}"; }

/* /mcp 上的闸门拒绝也要说 JSON-RPC: 裸 {ok:false} 会被标准客户端当"解析失败"而不是"被拒"
   (2026-11-09 复测)。pre-routing 阶段 body 还没读, 拿不到请求 id —— 按规范回 id=null。 */
static void McpGateReject(httplib::Response& res, int httpStatus, const std::string& msg)
{
    res.status = httpStatus;
    res.set_content("{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,\"message\":" + JStr(msg) + "}}",
                    "application/json; charset=utf-8");
}

/* 带 Origin 的请求只认本机来源: 同机脚本不发 Origin, 网页跨站必须被挡住 */
static bool OriginAllowed(const httplib::Request& req)
{
    auto it = req.headers.find("Origin");
    if (it == req.headers.end() || it->second.empty()) return true;
    const std::string& o = it->second;
    static const char* const kLocal[] = { "http://127.0.0.1:", "https://127.0.0.1:",
                                          "http://localhost:", "https://localhost:" };
    for (const char* p : kLocal) {
        const size_t len = strlen(p);
        if (o.compare(0, len, p) != 0) continue;
        const std::string portPart = o.substr(len);
        const std::string port = portPart.substr(0, portPart.find('/'));
        if (port.empty() || atoi(port.c_str()) == g_port) return true;
    }
    return false;
}

static bool CheckToken(const httplib::Request& req, httplib::Response& res)
{
    if (g_token.empty()) return true;
    auto it = req.headers.find("X-Token");
    if (it != req.headers.end() && it->second == g_token) return true;
    if (req.has_param("token") && req.get_param_value("token") == g_token) return true;
    const std::string msg = "令牌不正确或缺失 (X-Token 头或 ?token=)";
    if (req.path == "/mcp") McpGateReject(res, 401, msg);
    else JsonRes(res, 401, ErrBody(msg));
    return false;
}

static void BuildArgs(const httplib::Request& req, const OpDef* op, Args* a)
{
    picojson::object raw;
    for (auto& p : req.params) raw[p.first] = picojson::value(p.second);
    if (!req.body.empty()) {
        const std::string ct = req.get_header_value("Content-Type");
        if (ct.find("json") != std::string::npos || LooksJsonContainer(req.body)) {
            picojson::value v;
            if (picojson::parse(v, req.body).empty() && v.is<picojson::object>())
                for (auto& kv : v.get<picojson::object>()) raw[kv.first] = kv.second;
        }
    }
    /* 英文别名归一成中文主键 (handler 只读中文); 路由参数 op/token/shot/shot_path 不动 ——
       /call?op=file_op 的 op 是端点名, 归一了会变成 操作="file_op" 打进 handler */
    a->o = NormalizeKeys(op, raw, true);
}

static void HandleOp(const httplib::Request& req, httplib::Response& res, const OpDef* op)
{
    if (op->flags & OP_WRITE) {
        if (req.method != "POST") {
            JsonRes(res, 405, ErrBody(std::string(op->name) + " 是写操作: 请用 POST 并带请求头 X-Action: 1"
                                      " (GET 能被网页跨站触发, 写动作不吃)"));
            return;
        }
        if (req.headers.find("X-Action") == req.headers.end()) {
            JsonRes(res, 403, ErrBody(std::string(op->name) + " 需要请求头 X-Action: 1 (curl 加 -H \"X-Action: 1\")"));
            return;
        }
    } else if (req.method != "GET" && req.method != "POST") {
        JsonRes(res, 405, ErrBody("只读操作, 用 GET"));
        return;
    }
    Args a;
    BuildArgs(req, op, &a);
    std::string out, err;
    const int st = RunOp(op, a, &out, &err);
    if (st >= 400) { JsonRes(res, st, ErrBody(err.empty() ? "失败" : err)); return; }
    /* take_screenshot 自己已经出图了, 别再附第二份 (重复的 "shot" 键最难查);
       GIF 录屏恒回文件路径, 禁止把几 MB 的录像 base64 塞回上下文 */
    if (a.Has("shot") && strcmp(op->name, "take_screenshot") != 0 &&
        strcmp(op->name, "record_gif_start") != 0 && strcmp(op->name, "record_gif_stop") != 0) {
        std::string shotErr;
        AppendShotJson(a, &out, &shotErr, req.headers.find("X-File-Save") != req.headers.end());
    }
    JsonRes(res, 200, out.empty() ? "{}" : out);
}

/* GET /api: 机器可读目录 —— 表里有什么这里就有什么 (MCP 的 tools/list 同源) */
static void HandleCatalog(const httplib::Request& req, httplib::Response& res)
{
    if (req.get_param_value("format") == "md") {
        res.status = 200;
        res.set_content(McpApiDocMarkdown(), "text/markdown; charset=utf-8");
        return;
    }
    std::string j = "{\"名称\":\"蜗牛快搜 MCP 服务\",\"版本\":" + JStr(XJS_MCP_VERSION) +
                    ",\"协议\":{\"REST\":\"GET|POST /<端点>\",\"RPC\":\"POST /call?op=名称\","
                    "\"MCP\":\"POST /mcp (JSON-RPC 2.0; 只支持 stdio 的客户端跑 mcp-stdio.exe)\","
                    "\"自描述\":\"GET /api\",\"说明\":\"GET /doc?篇=api|syntax|sql|lua|filter\"}";
    std::string dirsJ = "[";
    for (size_t i = 0; i < g_opDirs.size(); i++) { if (i) dirsJ += ","; dirsJ += JStr(W2Utf8(g_opDirs[i])); }
    dirsJ += "]";
    j += ",\"闸门\":{\"写操作\":\"POST + 请求头 X-Action: 1 (MCP 侧 = POST /mcp + Content-Type: application/json)\","
         "\"界面操作类\":\"插件设置「允许界面操作」(当前" +
         std::string(g_opsAllow ? "已开" : "已关") + ")\",\"改磁盘类\":\"插件设置「允许改磁盘」(当前" +
         std::string(g_diskAllow ? "已开" : "关, 去 设置-插件-MCP 服务 打开") + ")\","
         "\"截图落盘\":\"插件设置「允许截图落盘」(当前" + std::string(g_shotSaveAllow ? "已开" : "已关") +
         "; 只写 .png 且不覆盖已存在的文件)\","
         "\"GIF录屏落盘\":\"插件设置「允许 GIF 录屏落盘」(当前" + std::string(g_gifSaveAllow ? "已开" : "已关") +
         "; record_gif_start 专用, 只写 .gif 且不覆盖已存在的文件, 到「最大录制秒数」自动收尾)\","
         "\"最大录制秒数\":\"" + std::to_string(g_gifMaxSec) + " 秒 (AI 忘了喊停时的自动天花板)\","
         "\"危险动作确认\":\"插件设置「危险动作要确认」(当前" + std::string(g_confirmWrites ? "已开" : "已关") +
         "; 开 = 删/改名/移动/打开可执行文件前弹宿主询问框)\","
         "\"允许操作的目录\":" + dirsJ + "}";
    j += ",\"单次返回条数上限\":" + std::to_string(g_limitMax);
    j += ",\"参数键名\":\"对外主键英文 (q/type/limit/window/text…), 中文键原样也收; 归一按每条操作自己的参数表做\"";
    j += ",\"操作\":[";
    for (int i = 0; i < kOpsCount; i++) {
        const OpDef& op = kOps[i];
        if (i) j += ",";
        j += "{\"名称\":" + JStr(op.name) + ",\"端点\":" + JStr(op.path) + ",\"标题\":" + JStr(op.title) +
             ",\"分组\":" + JStr(op.group) +
             ",\"说明\":" + JStr(op.desc) + ",\"写操作\":" + ((op.flags & OP_WRITE) ? "true" : "false") +
             ",\"要界面操作开关\":" + ((op.flags & OP_OPS) ? "true" : "false") +
             ",\"要改磁盘开关\":" + ((op.flags & OP_DANGER) ? "true" : "false") +
             ",\"示例\":" + JStr(std::string((op.flags & OP_WRITE) ? "POST " : "GET ") + op.path + op.example) +
             ",\"参数\":" + op.schema + "}";
    }
    j += "]}";
    JsonRes(res, 200, j);
}

static void HandleDoc(const httplib::Request& req, httplib::Response& res)
{
    const std::string which0 = req.get_param_value("篇");
    const std::string which = which0.empty() ? req.get_param_value("doc") : which0;
    const std::string section = req.get_param_value("section");
    std::string text;
    bool isJson = false;
    if (which == "sql" || which == "lua") {
        const char* t = xjs_Query_GetPrompt(which == "sql" ? 3 : 2);
        text = t ? t : "";
    } else if (which == "syntax") text = McpSyntaxDoc();
    else if (which == "filter") { const char* t = xjs_filter_GetFilterJSON(g_engine); text = t ? t : ""; isJson = true; }
    else if (which == "api" || which.empty()) text = McpApiDocMarkdown();
    else { JsonRes(res, 400, ErrBody("篇 只认 api|syntax|sql|lua|filter")); return; }
    /* 与 MCP resources/read 的 ?section= 同一份切片: 长说明不必一次全吐给模型 */
    if (!section.empty()) {
        std::string e;
        text = McpDocSection(text, section, &e);
        if (text.empty()) { JsonRes(res, 400, ErrBody(e)); return; }
    }
    res.set_content(text, isJson ? "application/json; charset=utf-8" : "text/markdown; charset=utf-8");
}

static void HandleMcp(const httplib::Request& req, httplib::Response& res)
{
    if (req.method == "GET") {          /* 不推服务端发起的消息: 规范允许直接 405 */
        res.status = 405;
        res.set_header("Allow", "POST");
        res.set_content("", "text/plain");
        return;
    }
    if (req.method == "DELETE") {       /* 无会话可终止 (本服务无状态, 不发 Mcp-Session-Id) */
        res.status = 405;
        res.set_header("Allow", "POST");
        res.set_content("", "text/plain");
        return;
    }
    if (req.method == "OPTIONS") {      /* 不给 CORS 头 = 跨站读写进不来 */
        res.status = 405;
        res.set_content("", "text/plain");
        return;
    }
    /* 与 REST 的 X-Action 等价的那道闸: 规范要求 JSON 体, 而浏览器跨站**发不出** application/json
       的 POST (简单请求只许三种 Content-Type, 换成 json 就触发预检, 上面 OPTIONS 已 405)。
       少了这一条, MCP 的写工具就成了网页能直接驱动的后门。 */
    const std::string ct = req.get_header_value("Content-Type");
    if (ct.find("application/json") == std::string::npos) {
        /* 这道闸也回 JSON-RPC 形状; 这里 body 已读到, 能取到请求 id 就原样带回 */
        std::string idJson = "null";
        picojson::value v;
        if (picojson::parse(v, req.body).empty() && v.is<picojson::object>()) {
            auto it = v.get<picojson::object>().find("id");
            if (it != v.get<picojson::object>().end() && !it->second.is<picojson::null>()) idJson = it->second.serialize();
        }
        const std::string msg = "POST /mcp 要 Content-Type: application/json (当前: " +
                                (ct.empty() ? std::string("没给") : ct) + ")";
        res.status = 415;
        res.set_content("{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"error\":{\"code\":-32600,\"message\":" + JStr(msg) + "}}",
                        "application/json; charset=utf-8");
        return;
    }
    std::string resp, ctOut;
    int http = 200;
    McpHandle(req.body, req.get_header_value("MCP-Protocol-Version"), &resp, &http, &ctOut);
    res.status = http;
    if (resp.empty()) { res.set_content("", "text/plain"); return; }
    res.set_content(resp, ctOut.empty() ? "application/json" : ctOut.c_str());
}

/* POST /call?op=名称 —— RPC 形态的统一入口 (端点名在 query 上, body 是 JSON 参数) */
static void HandleCallByQuery(const httplib::Request& req, httplib::Response& res)
{
    const std::string want = req.get_param_value("op");
    const OpDef* op = FindOp(want.c_str());
    if (!op) {
        JsonRes(res, 404, ErrBody("没有这个操作: " + want + " —— 全清单见 GET /api"));
        return;
    }
    HandleOp(req, res, op);
}

/* 其余端点 (GET/POST 共用): 按路径在 op 表里找 —— 写端点用 POST 找、读端点用 GET 找,
 * 找不到写作 fallback, 让 HandleOp 报"请用 POST"而不是 404 (尾部 / 与 .json 也在这里吃掉) */
static void HandleAnyOpPath(const httplib::Request& req, httplib::Response& res)
{
    const OpDef* op = FindOpByPath(req.path.c_str(), req.method == "POST");
    if (!op) {
        JsonRes(res, 404, ErrBody("没有这个端点: " + req.path + " —— 全清单见 GET /api"));
        return;
    }
    HandleOp(req, res, op);
}

/* ==================== 起停 ==================== */
static void StopChannel()
{
#ifdef _WIN32
    if (!g_channelOk) return;
    g_channelOk = false;
    if (g_msgHwnd) { DestroyWindow(g_msgHwnd); g_msgHwnd = NULL; }
    g_queue.clear();
    DeleteCriticalSection(&g_qcs);
#else
    g_channelOk = false;
#endif
}

static void StopServer()
{
    g_stopping = true;
    if (g_srv) g_srv->stop();
    if (g_thr) {
        if (g_thr->joinable()) g_thr->join();
        delete g_thr;
        g_thr = nullptr;
    }
    if (g_srv) { delete g_srv; g_srv = nullptr; }
    StopChannel();   /* 服务器已停 (HTTP 线程全部 join, 无在途请求) 再拆通道 */
}

static void StartServer()
{
    LoadConfig();

    /* UI 通道: Windows = message-only 通知窗 (归 UI 线程); 其它平台 = 宿主 ui.post。 */
#ifdef _WIN32
    InitializeCriticalSection(&g_qcs);
    WNDCLASSW wc = {};
    if (!GetClassInfoW(GetModuleHandleW(NULL), L"XjsDataApiMsg", &wc)) {
        wc.lpfnWndProc = DaMsgProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"XjsDataApiMsg";
        RegisterClassW(&wc);
    }
    g_msgHwnd = CreateWindowExW(0, L"XjsDataApiMsg", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL,
                                GetModuleHandleW(NULL), NULL);
    g_channelOk = (g_msgHwnd != NULL);
#else
    g_channelOk = (g_fnUiPost != nullptr);
#endif

    g_srv = new httplib::Server();
    g_srv->set_payload_max_length(8u << 20);
    /* pre-routing 只放闸门与无需 body 的端点: 这一阶段 req.body 还没读 (httplib 在 normal 路由
     * 匹配后才 read_content), 在这里 Handled 掉 POST 端点 = body 恒为空 —— /mcp 的 JSON-RPC
     * 曾经全灭在这条坑上 (REST 的 POST JSON 体同样受害, 只是报错形状相同没暴露)。 */
    g_srv->set_pre_routing_handler([](const httplib::Request& req, httplib::Response& res) {
        const std::string path = req.path;
        if (path == "/ping") {
            JsonRes(res, 200, "{\"ok\":true,\"plugin\":\"mcp-service\",\"version\":" + JStr(XJS_MCP_VERSION) +
                              ",\"端口\":" + std::to_string(g_port) + ",\"MCP\":\"POST /mcp\",\"目录\":\"GET /api\"}");
            return httplib::Server::HandlerResponse::Handled;
        }
        if (path == "/") {
            JsonRes(res, 200, "{\"服务\":\"蜗牛快搜 MCP 服务\",\"看这里\":\"GET /api\",\"MCP\":\"POST /mcp\","
                              "\"说明\":\"GET /doc?篇=api|syntax|sql|lua|filter\",\"操作数\":" + std::to_string(kOpsCount) + "}");
            return httplib::Server::HandlerResponse::Handled;
        }
        if (!CheckToken(req, res)) return httplib::Server::HandlerResponse::Handled;
        if (!OriginAllowed(req)) {
            const std::string msg = "Origin 不是本机来源 (只服务 127.0.0.1/localhost:" + std::to_string(g_port) + ")";
            if (path == "/mcp") McpGateReject(res, 403, msg);
            else JsonRes(res, 403, ErrBody(msg));
            return httplib::Server::HandlerResponse::Handled;
        }
        if (req.method == "OPTIONS") { res.status = 405; res.set_content("", "text/plain"); return httplib::Server::HandlerResponse::Handled; }
        return httplib::Server::HandlerResponse::Unhandled;   /* 业务路由在下面正常注册, 那里才读得到 body */
    });
    /* 正常路由: dispatch_request 匹配到 handler 后先读 body 再调用 —— /mcp (JSON-RPC 正文)、
     * /call、各 op 端点的 POST JSON 体都靠这条进来; 顺序 = 先具体后通配, /.+ 兜其余 op 端点。 */
    g_srv->Get("/mcp", HandleMcp);
    g_srv->Post("/mcp", HandleMcp);
    g_srv->Delete("/mcp", HandleMcp);   /* 无会话可终止: 明确 405, 别让客户端以为断开了什么 */
    g_srv->Get("/api", HandleCatalog);
    g_srv->Post("/api", HandleCatalog);
    g_srv->Get("/doc", HandleDoc);
    g_srv->Post("/doc", HandleDoc);
    g_srv->Get("/call", HandleCallByQuery);
    g_srv->Post("/call", HandleCallByQuery);
    g_srv->Get("/.+", HandleAnyOpPath);   /* 路径后缀兼容 (尾部 / 与 .json) 仍由 FindOpByPath 认 */
    g_srv->Post("/.+", HandleAnyOpPath);
    g_srv->set_error_handler([](const httplib::Request& req, httplib::Response& res) {
        if (res.body.empty()) JsonRes(res, res.status ? res.status : 404, ErrBody("没有这个端点: " + req.path));
    });

    const int port = g_port;
    char m[256];
#ifdef _MSC_VER
    sprintf_s(m, sizeof(m), "mcp-service: 127.0.0.1:%d listening (%d 个操作 · MCP /mcp · 令牌 %s · 界面操作 %s · 改磁盘 %s · 截图落盘 %s · GIF录屏 %s · 危险确认 %s)",
#else
    std::snprintf(m, sizeof(m), "mcp-service: 127.0.0.1:%d listening (%d 个操作 · MCP /mcp · 令牌 %s · 界面操作 %s · 改磁盘 %s · 截图落盘 %s · GIF录屏 %s · 危险确认 %s)",
#endif
              g_port, kOpsCount, g_token.empty() ? "关" : "开", g_opsAllow ? "开" : "关", g_diskAllow ? "开" : "关",
              g_shotSaveAllow ? "开" : "关", g_gifSaveAllow ? "开" : "关", g_confirmWrites ? "开" : "关");
    const std::string okMsg = m;
    g_stopping = false;
    g_thr = new std::thread([srv = g_srv, port, okMsg]() {
        if (!srv->listen("127.0.0.1", port)) {
            if (g_stopping.load()) return;
            char bad[256];
#ifdef _MSC_VER
            sprintf_s(bad, sizeof(bad), "mcp-service: 127.0.0.1:%d 绑定失败——端口已被占用（可能另一个蜗牛快搜实例正在运行）；本进程 MCP 不监听", port);
#else
            std::snprintf(bad, sizeof(bad), "mcp-service: 127.0.0.1:%d 绑定失败——端口已被占用（可能另一个蜗牛快搜实例正在运行）；本进程 MCP 不监听", port);
#endif
            DlLog(3, bad);
            return;
        }
        if (!g_stopping.load()) DlLog(1, okMsg);
    });
#ifdef _WIN32
    if (!g_msgHwnd) DlLog(3, "mcp-service: 通知窗没建起来, 界面类操作会全部失败 (只读端点仍可用)");
#else
    if (!g_channelOk) DlLog(3, "mcp-service: 宿主没有 ui.post, 界面类操作会全部失败 (只读端点仍可用)");
#endif
}

/* ==================== 生命周期导出 ==================== */
static XjsPluginInfo g_info = { XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo), "mcp-service", XJS_MCP_VERSION };

extern "C" XJS_PLUGIN_EXPORT const XjsPluginInfo* XJS_PLUGIN_CALL XjsPlugin_GetInfo(void) { return &g_info; }

extern "C" XJS_PLUGIN_EXPORT int XJS_PLUGIN_CALL XjsPlugin_Init(XjsPluginCtx* ctx, const XjsPluginHost* host)
{
    g_ctx = ctx;
    g_host = host;
    if (!host || host->size < offsetof(XjsPluginHost, QueryApi) + sizeof(void*)) return XJS_PLUGIN_ERR_FAIL;
    g_engine = xjs_GetDefaultEngine();
    if (!g_engine) return XJS_PLUGIN_ERR_FAIL;
    ResolveHostApis();
    GifAllowStart();
    StartServer();
    return XJS_PLUGIN_OK;
}

/* 三条生命周期路径 (宿主退出 / 插件禁用 / 宿主失联) 都必须先把正在录的 GIF
   强制收尾: 停采集 + 写最后一帧 + 补 trailer + 关文件。录制线程不碰 g_mu、
   也不编组回 UI 线程, 所以这里 join 不会与界面线程互相等。 */
extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx* ctx)
{
    (void)ctx;
    StopServer();       /* 先停服务并 join 完所有 HTTP 线程, 不会再有在途 start */
    GifForceFinish();
    OpsCleanup();
}

extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnDisabled(XjsPluginCtx* ctx)
{
    (void)ctx;
    StopServer();   /* 重新启用后监听不会自动重启 (无 OnEnabled 回调), 重启程序生效 */
    GifForceFinish();
    OpsCleanup();
}

extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnHostGone(XjsPluginCtx*)
{
    StopServer();
    GifForceFinish();
    OpsCleanup();
}

