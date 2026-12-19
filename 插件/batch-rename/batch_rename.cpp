/*
 * batch_rename.cpp — SnailQuickSearch 插件「批量重命名」(Qt 绘制窗口, 参照 space-map 先例)
 * 形态 = manifest.json + 本 DLL (type "app"): 自建窗口 + 纯 GDI+ 绘制, 宿主不参与窗口生命周期。
 *
 * 入口 (三个, 同一扇窗):
 *   ① F2 多选      → 宿主路由 OnCommand("batchRename", ids) (能力 "batchRename", 见 xjs_list.cpp F2 分支)
 *   ② 右键菜单     → manifest "菜单" (br:open, 时机 any = 文件/文件夹)
 *   ③ 拖入         → 自建 IDropTarget 收 CF_HDROP (文件夹收本身, 不展开)
 *
 * 改名走宿主表 RenameTo (MoveFileExW, 目标已存在 = 拒绝不覆盖) — 任意线程 API, 工作线程直接调。
 * 执行/撤销都在工作线程, 结果经 WM_APP 投回 UI; 撤销账本 = 本次批量的 (旧,新) 全路径对, 逆序回退。
 * 执行分两趟: 同目录链式改名 (A→B 而 B 也在本批改走 C) 第一趟撞名失败的, 第二趟补跑。
 *
 * 规则链 (顺序即生效顺序, 每条可单独停用):
 *   查找替换(正则可选 $1..$9) / 加序号(补零/步长/每目录独立) / 插入日期(修改|创建|今天, token 格式)
 *   / 大小写(大写|小写|词首大写|扩展名小写) / 删除字符(前N|后N|第N起删M) / 前后缀 / 替换扩展名
 * 预览逐行「原名 → 新名」+ 状态 (会改/无变化/冲突/非法/不存在/已改/失败),
 * 冲突检测 = 批内同名 + 与同目录"不在本批启用行的现存文件"撞名 (ListDirJson 现查, 本轮缓存)。
 * 规则链持久化 = Storage("规则链") 自有 JSON; 窗口矩形 = Storage("窗口位置")。
 *
 * 智能生成 (规则栏「＋ 添加规则」旁的一颗钮): 按当前排队文件名的公共结构自动推断一条
 * 查找替换规则 —— 最长/最短叶子名当锚点做字符级 Myers diff, 公共结构写成字面量、彼此
 * 不同的部分收进 (.*?) 捕获组, 「替换为」预填 $1$2… (只保留差异)。生成后仍走既有规则
 * 编辑区、既有预览与既有执行/撤销, 不新增规则类型也不新增存储键。
 */
#define NOMINMAX
#include "../公共/xjs_plugin_portable.h"
#include "../公共/xjs_plugin_window.h"
#include "../公共/xjs_plugin_gdiplus.h"
#include "../../核心/xjs_plugin_sdk.h"
#include "xunjieso.h"
#include "nl_rename.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QGuiApplication>
#include <QScreen>
#include <QStringList>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <memory>
#include <algorithm>
#include <atomic>
#include <thread>
#include <regex>
#include <cwctype>
#include <cstdio>

using namespace Gdiplus;
using xjsp::W;
using xjsp::ToHWND;

/* ==================== 宿主接口 (Init 时存下, 指针终身有效) ==================== */
static const XjsPluginHost* g_host = NULL;
static XjsPluginCtx*        g_ctx  = NULL;
static ULONG_PTR            g_gdipToken = 0;
static std::atomic<bool>    g_shutdown { false };
static std::atomic<bool>    g_running { false };
static bool                 g_armConfirm = false;  /* 执行前确认; 工作线程收尾也要复位, 故与运行闸放一起 */
static HWND                 g_hwnd = NULL;

/* ==================== 基础工具 ==================== */

static std::wstring W8(const char* s) {
    if (!s || !*s) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);   /* n 含终止 NUL */
    std::wstring w(n > 0 ? n : 1, 0);
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    while (!w.empty() && w.back() == 0) w.pop_back();
    return w;
}
static std::string U8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    std::string s(n > 0 ? n : 0, 0);
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}
/* JSON 的 \uXXXX 解出来的是 Unicode 码点, 而 out/out8 是 UTF-8 字节串:
   直接 += (char)wc 会把 >0x7f 的码元截成一个字节 (中文变乱码)。宿主的
   PluginJsonEscape 目前只把 <0x20 控制字符写成 \u00XX, 但解析器不该依赖这个事实。 */
static void AppendUtf8(std::string& s, unsigned int cp) {
    if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;   /* 孤立代理 = 替换字符, 不产出非法 UTF-8 */
    if (cp <= 0x7F) s += (char)cp;
    else if (cp <= 0x7FF) {
        s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F));
    } else if (cp <= 0xFFFF) {
        s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F));
    } else {
        s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 0x3F));
        s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F));
    }
}
/* 读 4 位十六进制 (p 指向 'u', 取 p+1..p+4; 调用方已保证这四位都在串内) */
static unsigned int JsonHex4(const std::string& j, size_t p) {
    unsigned int v = 0;
    for (int i = 1; i <= 4 && p + (size_t)i < j.size(); i++) {
        char h = j[p + i]; v <<= 4;
        if (h >= '0' && h <= '9') v |= h - '0';
        else if (h >= 'a' && h <= 'f') v |= h - 'a' + 10;
        else if (h >= 'A' && h <= 'F') v |= h - 'A' + 10;
    }
    return v;
}
/* 极小 JSON 字段读取 (清单/回包都是宿主生成的规范 JSON, 够用; space-map 同款) */
static std::wstring JsonFieldW(const std::string& j, const char* key) {
    std::string k = std::string("\"") + key + "\":";
    size_t p = j.find(k);
    if (p == std::string::npos) return L"";
    p += k.size();
    while (p < j.size() && (j[p] == ' ' || j[p] == '\t')) p++;
    if (p >= j.size()) return L"";
    std::string out;
    if (j[p] == '"') {
        p++;
        while (p < j.size() && j[p] != '"') {
            char c = j[p];
            if (c == '\\' && p + 1 < j.size()) {
                char e = j[++p];
                switch (e) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u': {
                        if (p + 4 < j.size()) {
                            unsigned int cp = JsonHex4(j, p);
                            p += 4;
                            /* \u高代理\u低代理 合成一个码点 (p 现指向本转义最后一个 hex) */
                            if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 < j.size()
                                && j[p + 1] == '\\' && j[p + 2] == 'u') {
                                unsigned int lo = JsonHex4(j, p + 2);
                                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                    p += 6;
                                }
                            }
                            AppendUtf8(out, cp);
                        }
                        break;
                    }
                    default: out += e;
                }
                p++;
            } else { out += c; p++; }
        }
    } else {   /* 数字/字面量: 读到逗号或右花括号 */
        while (p < j.size() && j[p] != ',' && j[p] != '}') { out += j[p]; p++; }
    }
    return W8(out.c_str());
}
/* JSON 字符串数组 → wstring 列表 (ListDirJson 的 "name" 同款) */
static void JsonArrayStr(const std::string& j, const char* key, std::vector<std::wstring>& out) {
    std::string k = std::string("\"") + key + "\":";
    size_t p = j.find(k);
    if (p == std::string::npos) return;
    p = j.find('[', p);
    if (p == std::string::npos) return;
    p++;
    while (p < j.size()) {
        while (p < j.size() && j[p] != '"' && j[p] != ']') p++;
        if (p >= j.size() || j[p] == ']') break;
        p++;
        std::string out8;
        while (p < j.size() && j[p] != '"') {
            char c = j[p];
            if (c == '\\' && p + 1 < j.size()) {
                char e = j[++p];
                switch (e) {
                    case '"': out8 += '"'; break;
                    case '\\': out8 += '\\'; break;
                    case '/': out8 += '/'; break;
                    case 'n': out8 += '\n'; break;
                    case 'r': out8 += '\r'; break;
                    case 't': out8 += '\t'; break;
                    case 'u': {
                        if (p + 4 < j.size()) {
                            unsigned int cp = JsonHex4(j, p);
                            p += 4;
                            if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 < j.size()
                                && j[p + 1] == '\\' && j[p + 2] == 'u') {
                                unsigned int lo = JsonHex4(j, p + 2);
                                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                    p += 6;
                                }
                            }
                            AppendUtf8(out8, cp);
                        }
                        break;
                    }
                    default: out8 += e;
                }
                p++;
            } else { out8 += c; p++; }
        }
        p++;   /* 跳过收尾引号 */
        out.push_back(W8(out8.c_str()));
    }
}
/* JSON 数组拆对象串 (规则链持久化用) */
static void SplitJsonObjects(const std::wstring& arr, std::vector<std::wstring>& objs) {
    int depth = 0; size_t start = 0;
    for (size_t i = 0; i < arr.size(); i++) {
        wchar_t c = arr[i];
        if (c == L'{') { if (depth == 0) start = i; depth++; }
        else if (c == L'}') { depth--; if (depth == 0 && i > start) objs.push_back(arr.substr(start, i - start + 1)); }
        else if (c == L'"') { i++; while (i < arr.size() && arr[i] != L'"') { if (arr[i] == L'\\') i++; i++; } }
    }
}

static std::wstring Lower(std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; }
static std::wstring TrimWs(std::wstring s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

/* 存取插件存储: 两步读 (先 NULL 问长度再按量请求) — 死缓冲截断是既知坑 (space-map 同口径) */
static std::string StorageGetRaw(const char* key) {
    if (!g_host || !g_host->StorageGet) return std::string();
    int n = g_host->StorageGet(g_ctx, key, NULL, 0);
    if (n <= 0) return std::string();
    std::string u8((size_t)n, '\0');
    int w = g_host->StorageGet(g_ctx, key, &u8[0], n);
    if (w <= 0) return std::string();
    u8.resize((size_t)w);
    return u8;
}
static void StorageSetRaw(const char* key, const std::string& u8) {
    if (g_host && g_host->StorageSet) g_host->StorageSet(g_ctx, key, u8.c_str(), (int)u8.size());
}
static std::wstring StorageGet(const char* key) { return W8(StorageGetRaw(key).c_str()); }
static void StorageSet(const char* key, const std::wstring& v) { StorageSetRaw(key, U8(v)); }

/* ---- 声明式配置 (manifest "配置"; 值与商城详情页同一份存储) ---- */
static XjsApiConfigGet g_fnCfgGet = NULL;
static XjsApiConfigSet g_fnCfgSet = NULL;
static std::wstring CfgGet(const char* key) {
    if (!g_fnCfgGet) return L"";
    char buf[2048];
    int n = g_fnCfgGet(g_ctx, buf, sizeof(buf));
    if (n <= 0) return L"";
    std::string j(buf, (size_t)(n <= (int)sizeof(buf) ? n : (int)sizeof(buf)));
    return JsonFieldW(j, key);
}

/* ==================== 皮肤 (GetSkinJsonOf, 跟随默认窗口) ==================== */
struct Skin {
    COLORREF bg1 = RGB(10, 8, 36), bg2 = RGB(3, 2, 8), panel = RGB(20, 16, 40);
    COLORREF text = RGB(232, 230, 255), dim = RGB(138, 134, 184), accent = RGB(124, 92, 255);
    COLORREF border = RGB(124, 92, 255);
};
static Skin g_sk;
static Gdiplus::Color GC(COLORREF c, int a = 255) { return Gdiplus::Color((BYTE)a, GetRValue(c), GetGValue(c), GetBValue(c)); }
static constexpr COLORREF CSS(unsigned css) { return RGB((css >> 16) & 0xff, (css >> 8) & 0xff, css & 0xff); }
static COLORREF Mix(COLORREF a, COLORREF b, double t) {
    return RGB((int)(GetRValue(a) * (1 - t) + GetRValue(b) * t + 0.5),
               (int)(GetGValue(a) * (1 - t) + GetGValue(b) * t + 0.5),
               (int)(GetBValue(a) * (1 - t) + GetBValue(b) * t + 0.5));
}
/* 状态色 (不随皮肤; 与宿主 XJS_DANGER_RGB 分工同款思路) */
static const COLORREF C_DANGER = CSS(0xe74c3c), C_WARN = CSS(0xe8a33d), C_OK = CSS(0x53b987);

static bool HostHasSkinJsonOf() {
    return g_host && g_host->size >= offsetof(XjsPluginHost, GetSkinJsonOf) + sizeof(g_host->GetSkinJsonOf);
}
static void ApplySkin() {
    char buf[512] = {};
    int n = HostHasSkinJsonOf() ? g_host->GetSkinJsonOf(g_ctx, 0, buf, sizeof(buf))
                                : (g_host ? g_host->GetSkinJson(g_ctx, buf, sizeof(buf)) : XJS_PLUGIN_ERR_FAIL);
    if (n > 0) {
        std::string j(buf, (size_t)(n <= (int)sizeof(buf) ? n : (int)sizeof(buf)));
        auto cv = [&](const char* k, COLORREF def) {
            std::wstring s = JsonFieldW(j, k);
            if (s.size() == 7 && s[0] == L'#') {
                auto hb = [&](wchar_t c) -> int {
                    if (c >= L'0' && c <= L'9') return c - L'0';
                    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
                    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
                    return -1; };
                int r = hb(s[1]) * 16 + hb(s[2]), g = hb(s[3]) * 16 + hb(s[4]), b = hb(s[5]) * 16 + hb(s[6]);
                if (r >= 0 && g >= 0 && b >= 0) return RGB(r, g, b);
            }
            return def;
        };
        g_sk.bg1 = cv("bg1", g_sk.bg1);
        g_sk.bg2 = cv("bg2", g_sk.bg2);
        g_sk.panel = cv("panel", g_sk.panel);
        g_sk.text = cv("text", g_sk.text);
        g_sk.dim = cv("dim", g_sk.dim);
        g_sk.accent = cv("accent", g_sk.accent);
        g_sk.border = cv("line", g_sk.border);
    }
}

/* ==================== 规则链 (纯逻辑) ==================== */

enum { RT_REPLACE = 0, RT_NUMBER = 1, RT_DATE = 2, RT_CASE = 3, RT_REMOVE = 4, RT_AFFIX = 5, RT_EXT = 6,
       RT_SWAP = 7, RT_KEEP = 8, RT_PARENT = 9, RT_COUNT = 10 };
static const wchar_t* RT_NAME[RT_COUNT] = {
    L"查找替换", L"加序号", L"插入日期", L"大小写转换", L"删除字符", L"添加前后缀", L"替换扩展名",
    L"交换两侧", L"截取保留", L"插入文件夹名"
};
static const wchar_t* RT_DESC[RT_COUNT] = {
    L"把「查找内容」换成「替换为」; 开正则后可用 $1..$9 引用捕获组。",
    L"在名字开头或末尾拼一个自增序号, 可补零对齐; 勾选后每个文件夹各自从起始数起。",
    L"把文件的修改时间 / 创建时间 (或今天) 按格式拼进名字。",
    L"统一整批文件名的大小写风格。",
    L"按位置删掉一段字符。",
    L"在名字开头 / 末尾追加固定文字。",
    L"把扩展名统一改成新值 (留空 = 不改)。",
    L"按分隔符把左右两段交换位置: 「作者 - 标题」一键换成「标题 - 作者」。",
    L"只保留名字里的一段, 其余丢掉 (删除字符的另一半)。",
    L"把文件所在的文件夹名字拼进文件名 (适合照片 / 下载归档)。"
};

struct Rule {
    int  type = RT_REPLACE;
    bool enabled = true;
    /* 查找替换 */
    std::wstring find, repl;
    bool regex = false, cs = false;
    int  scope = 0;             /* 0=仅文件名 1=仅扩展名 2=整名 */
    /* 加序号 */
    int  numStart = 1, numStep = 1, numDigits = 2, numPos = 0;
    std::wstring numSep = L"_";
    bool perDir = false;
    /* 插入日期 */
    int  dateSrc = 0;           /* 0=修改 1=创建 2=今天 */
    std::wstring dateFmt = L"yyyyMMdd_HHmm";
    int  datePos = 1;
    std::wstring dateSep = L"_";
    /* 大小写 */
    int  caseMode = 0;          /* 0=大写 1=小写 2=词首大写 3=扩展名小写 */
    /* 删除字符 */
    int  delMode = 0;           /* 0=删前N 1=删后N 2=第N起删M */
    int  delA = 3, delB = 2;
    /* 前后缀 / 扩展名 */
    std::wstring pre, suf, newExt;
    /* 交换两侧 */
    std::wstring swapSep, swapNew;
    /* 截取保留 */
    int  keepMode = 0;          /* 0=保留前N 1=保留后N 2=保留第N起M个 */
    int  keepA = 3, keepB = 2;
    /* 插入文件夹名 */
    int  parPos = 1;
    std::wstring parSep = L"_";
};
static std::vector<Rule> g_rules;

/* 持久化: 自有形状的紧凑 JSON (键短 ASCII, 值 UTF-8) */
static std::wstring RulesToJson() {
    auto esc = [](const std::wstring& s) {
        std::wstring r;
        for (wchar_t c : s) {
            if (c == L'"') r += L"\\\"";
            else if (c == L'\\') r += L"\\\\";
            else r += c;
        }
        return r;
    };
    std::wstring j = L"[";
    wchar_t tmp[96];
    for (size_t i = 0; i < g_rules.size(); i++) {
        const Rule& r = g_rules[i];
        if (i) j += L",";
        j += L"{\"t\":" + std::to_wstring(r.type);
        j += L",\"e\":" + std::wstring(r.enabled ? L"1" : L"0");
        j += L",\"f\":\"" + esc(r.find) + L"\",\"r\":\"" + esc(r.repl) + L"\"";
        swprintf_s(tmp, L",\"x\":%d,\"c\":%d,\"s\":%d", r.regex ? 1 : 0, r.cs ? 1 : 0, r.scope);
        j += tmp;
        swprintf_s(tmp, L",\"ns\":%d,\"nt\":%d,\"nd\":%d,\"np\":%d,\"pd\":%d", r.numStart, r.numStep, r.numDigits, r.numPos, r.perDir ? 1 : 0);
        j += tmp;
        j += L",\"sp\":\"" + esc(r.numSep) + L"\"";
        swprintf_s(tmp, L",\"ds\":%d,\"dp\":%d", r.dateSrc, r.datePos);
        j += tmp;
        j += L",\"df\":\"" + esc(r.dateFmt) + L"\",\"dse\":\"" + esc(r.dateSep) + L"\"";
        swprintf_s(tmp, L",\"cm\":%d,\"dm\":%d,\"da\":%d,\"db\":%d", r.caseMode, r.delMode, r.delA, r.delB);
        j += tmp;
        j += L",\"pre\":\"" + esc(r.pre) + L"\",\"suf\":\"" + esc(r.suf) + L"\",\"ne\":\"" + esc(r.newExt) + L"\"";
        j += L",\"ws\":\"" + esc(r.swapSep) + L"\",\"wn\":\"" + esc(r.swapNew) + L"\"";
        swprintf_s(tmp, L",\"km\":%d,\"ka\":%d,\"kb\":%d,\"pp\":%d", r.keepMode, r.keepA, r.keepB, r.parPos);
        j += tmp;
        j += L",\"ps\":\"" + esc(r.parSep) + L"\"";
        j += L"}";
    }
    j += L"]";
    return j;
}
static void RulesFromJson(const std::wstring& j) {
    g_rules.clear();
    std::vector<std::wstring> objs;
    SplitJsonObjects(j, objs);
    for (auto& o : objs) {
        std::string os = U8(o);
        Rule r;
        int t = _wtoi(JsonFieldW(os, "t").c_str());
        if (t < 0 || t >= RT_COUNT) continue;
        r.type = t;
        r.enabled = JsonFieldW(os, "e") != L"0";
        r.find = JsonFieldW(os, "f");
        r.repl = JsonFieldW(os, "r");
        r.regex = JsonFieldW(os, "x") == L"1";
        r.cs = JsonFieldW(os, "c") == L"1";
        r.scope = _wtoi(JsonFieldW(os, "s").c_str());
        if (r.scope < 0 || r.scope > 2) r.scope = 0;
        r.numStart = _wtoi(JsonFieldW(os, "ns").c_str());
        r.numStep = _wtoi(JsonFieldW(os, "nt").c_str());
        r.numDigits = _wtoi(JsonFieldW(os, "nd").c_str());
        r.numPos = _wtoi(JsonFieldW(os, "np").c_str());
        r.perDir = JsonFieldW(os, "pd") == L"1";
        if (r.numStart < 0) r.numStart = 0;
        if (r.numStep < 1) r.numStep = 1;
        if (r.numDigits < 1) r.numDigits = 1; if (r.numDigits > 6) r.numDigits = 6;
        if (r.numPos != 0 && r.numPos != 1) r.numPos = 0;
        r.numSep = JsonFieldW(os, "sp");
        r.dateSrc = _wtoi(JsonFieldW(os, "ds").c_str());
        r.datePos = _wtoi(JsonFieldW(os, "dp").c_str());
        if (r.dateSrc < 0 || r.dateSrc > 2) r.dateSrc = 0;
        if (r.datePos != 0 && r.datePos != 1) r.datePos = 1;
        r.dateFmt = JsonFieldW(os, "df"); if (r.dateFmt.empty()) r.dateFmt = L"yyyyMMdd_HHmm";
        r.dateSep = JsonFieldW(os, "dse");
        r.caseMode = _wtoi(JsonFieldW(os, "cm").c_str());
        r.delMode = _wtoi(JsonFieldW(os, "dm").c_str());
        r.delA = _wtoi(JsonFieldW(os, "da").c_str());
        r.delB = _wtoi(JsonFieldW(os, "db").c_str());
        if (r.caseMode < 0 || r.caseMode > 3) r.caseMode = 0;
        if (r.delMode < 0 || r.delMode > 2) r.delMode = 0;
        if (r.delA < 0) r.delA = 0; if (r.delB < 0) r.delB = 0;
        r.pre = JsonFieldW(os, "pre");
        r.suf = JsonFieldW(os, "suf");
        r.newExt = JsonFieldW(os, "ne");
        r.swapSep = JsonFieldW(os, "ws");
        r.swapNew = JsonFieldW(os, "wn");
        r.keepMode = _wtoi(JsonFieldW(os, "km").c_str());
        r.keepA = _wtoi(JsonFieldW(os, "ka").c_str());
        r.keepB = _wtoi(JsonFieldW(os, "kb").c_str());
        if (r.keepMode < 0 || r.keepMode > 2) r.keepMode = 0;
        if (r.keepA < 0) r.keepA = 0; if (r.keepB < 0) r.keepB = 0;
        r.parPos = _wtoi(JsonFieldW(os, "pp").c_str());
        if (r.parPos != 0 && r.parPos != 1) r.parPos = 1;
        r.parSep = JsonFieldW(os, "ps");
        g_rules.push_back(r);
    }
}
static void RulesSave() { StorageSet("规则链", RulesToJson()); }
static void RulesLoad() {
    std::wstring j = StorageGet("规则链");
    if (!j.empty()) RulesFromJson(j);
}

/* ---- 文本变换 ---- */
static void ReplacePlain(std::wstring& s, const std::wstring& f, const std::wstring& r, bool cs) {
    if (f.empty()) return;
    /* 「替换为」留空 = 删除查找内容, 必须把所有匹配都删掉 (与正则 regex_replace 同义)。
       删掉一处后从同一位置继续找是安全的: s 变短, 下一次 find 命中的是后面的匹配,
       不会重复命中刚删掉的位置; 早先在这里 break 会导致只处理第一处。 */
    if (cs) {
        size_t p = 0;
        while ((p = s.find(f, p)) != std::wstring::npos) {
            s.replace(p, f.size(), r);
            p += r.size();
        }
    } else {
        size_t p = 0;
        while ((p = Lower(s).find(Lower(f), p)) != std::wstring::npos) {
            s.replace(p, f.size(), r);
            p += r.size();
        }
    }
}
static std::wstring TitleCase(const std::wstring& s) {
    bool up = true;
    std::wstring r;
    for (wchar_t c : s) {
        bool sep = !iswalnum(c);
        if (up && iswalpha(c)) { r += (wchar_t)towupper(c); up = false; }
        else { r += c; if (sep) up = true; }
    }
    return r;
}
/* 日期 token 格式: yyyy yy MM dd HH mm ss M d H m s, 其余字面量原样 (SimpleDateFormat 风格) */
static std::wstring FmtDate(long long ms1601, const std::wstring& fmt) {
    /* ms1601 单位 = FILETIME/10000 (毫秒); FILETIME 起点 1601-01-01 UTC。
       Qt 版统一转本地时间 (与「今天」同口径)。 */
    QDateTime dt = ms1601 > 0
        ? QDateTime::fromMSecsSinceEpoch(ms1601 - 11644473600000LL)
        : QDateTime::currentDateTime();
    struct Tm { int wYear, wMonth, wDay, wHour, wMinute, wSecond; } st{};
    st.wYear = dt.date().year(); st.wMonth = dt.date().month(); st.wDay = dt.date().day();
    st.wHour = dt.time().hour(); st.wMinute = dt.time().minute(); st.wSecond = dt.time().second();
    auto num = [](int v, int w) {
        wchar_t b[16];
        swprintf_s(b, L"%0*d", w, v);
        return std::wstring(b);
    };
    std::wstring r;
    for (size_t i = 0; i < fmt.size();) {
        auto tok = [&](const wchar_t* t, int v, int w) -> bool {
            size_t n = wcslen(t);
            if (fmt.compare(i, n, t) == 0) { r += num(v, w); i += n; return true; }
            return false;
        };
        if (tok(L"yyyy", st.wYear, 4)) continue;
        if (tok(L"yy", st.wYear % 100, 2)) continue;
        if (tok(L"MM", st.wMonth, 2)) continue;
        if (tok(L"dd", st.wDay, 2)) continue;
        if (tok(L"HH", st.wHour, 2)) continue;
        if (tok(L"mm", st.wMinute, 2)) continue;
        if (tok(L"ss", st.wSecond, 2)) continue;
        if (tok(L"M", st.wMonth, 1)) continue;
        if (tok(L"d", st.wDay, 1)) continue;
        if (tok(L"H", st.wHour, 1)) continue;
        if (tok(L"m", st.wMinute, 1)) continue;
        if (tok(L"s", st.wSecond, 1)) continue;
        r += fmt[i]; i++;
    }
    return r;
}

/* ---- 非法名校验 (返回空 = 合法, 否则 = 原因) ---- */
static std::wstring ValidateLeaf(const std::wstring& leaf) {
    if (leaf.empty() || leaf == L"." || leaf == L"..") return L"名称不能为空";
    for (wchar_t c : leaf) {
        if (c < 0x20) return L"含控制字符";   /* Windows 文件名不允许 0x00..0x1F */
        if (wcschr(L"\\/:*?\"<>|", c)) return L"含非法字符 \\ / : * ? \" < > |";
    }
    if (leaf.back() == L'.' || leaf.back() == L' ') return L"结尾不能是点或空格";
    if (leaf.size() > 240) return L"名称过长 (≤240 字)";
    std::wstring base = leaf;
    size_t d = base.find(L'.');
    if (d != std::wstring::npos) base = base.substr(0, d);
    static const wchar_t* kRes[] = { L"CON",L"PRN",L"AUX",L"NUL",
        L"COM1",L"COM2",L"COM3",L"COM4",L"COM5",L"COM6",L"COM7",L"COM8",L"COM9",
        L"LPT1",L"LPT2",L"LPT3",L"LPT4",L"LPT5",L"LPT6",L"LPT7",L"LPT8",L"LPT9" };
    std::wstring up = base;
    for (auto& c : up) c = (wchar_t)towupper(c);
    for (const wchar_t* r : kRes) if (up == r) return L"系统保留名";
    return L"";
}

/* ---- 路径拆分 ---- */
static std::wstring LeafOf(const std::wstring& p) {
    return XjsPluginPathName(p);
}
static std::wstring ParentOf(const std::wstring& p) {
    return XjsPluginParentDir(p);
}
static std::wstring JoinPath(const std::wstring& dir, const std::wstring& leaf) {
    if (dir.empty()) return leaf;
    if (!XjsPluginPathIsSep(dir.back())) return dir + XjsPluginPathSep() + leaf;
    return dir + leaf;
}
static void SplitNameExt(const std::wstring& leaf, std::wstring& name, std::wstring& ext) {
    size_t d = leaf.find_last_of(L'.');
    if (d == std::wstring::npos || d == 0 || d + 1 >= leaf.size()) { name = leaf; ext.clear(); }
    else { name = leaf.substr(0, d); ext = leaf.substr(d + 1); }
}

/* ---- 规则链应用 ----
 * 计数器: 非每目录 = 全批一条流 (按规则各自记, 哨兵 0 = 未启动, 起始 0 首用即发 0);
 * 每目录 = 目录 → 下一号。序号/日期/前后缀/删除/大小写都作用在文件名段; 替换按 scope 选段。 */
struct Counters {
    std::map<int, std::map<std::wstring, long long>> perDir;   /* 规则idx → 目录 → 下一号 */
    std::map<int, long long> glb;                              /* 规则idx → 下一号 (0 = 未启动) */
};
struct ApplyCtx {
    const std::wstring* dir;
    long long mtimeMs = 0, ctimeMs = 0;
    Counters* cnt;
};
static long long NextNum(const Rule& r, int ri, ApplyCtx& cx) {
    if (r.perDir) {
        auto& m = cx.cnt->perDir[ri];
        auto it = m.find(*cx.dir);
        long long v;
        if (it == m.end()) { v = r.numStart; m[*cx.dir] = (long long)r.numStart + r.numStep; }
        else { v = it->second; it->second += r.numStep; }
        return v;
    }
    long long& slot = cx.cnt->glb[ri];
    if (slot == 0 && r.numStart != 0) { slot = (long long)r.numStart + r.numStep; return r.numStart; }
    if (slot == 0) { slot = r.numStep; return 0; }   /* 起始 0 的首用 */
    long long v = slot;
    slot += r.numStep;
    return v;
}
static void ApplyOne(const Rule& r, int ri, std::wstring& name, std::wstring& ext, ApplyCtx& cx) {
    switch (r.type) {
        case RT_REPLACE: {
            if (r.find.empty() && !r.regex) break;   /* 空 = 参数未填, 预览层已标红, 这里不动 */
            if (r.scope == 0) ReplacePlain(name, r.find, r.repl, r.cs);
            else if (r.scope == 1) ReplacePlain(ext, r.find, r.repl, r.cs);
            else {
                std::wstring whole = ext.empty() ? name : name + L"." + ext;
                ReplacePlain(whole, r.find, r.repl, r.cs);
                size_t d = whole.find_last_of(L'.');
                if (d != std::wstring::npos && d > 0 && d + 1 < whole.size()) { name = whole.substr(0, d); ext = whole.substr(d + 1); }
                else { name = whole; ext.clear(); }
            }
            break;
        }
        case RT_NUMBER: {
            long long v = NextNum(r, ri, cx);
            long long av = v < 0 ? -v : v;
            std::wstring num = std::to_wstring(av);
            while ((int)num.size() < r.numDigits) num.insert(num.begin(), L'0');
            if (v < 0) num.insert(num.begin(), L'-');
            if (r.numPos == 0) name = num + r.numSep + name;
            else name = name + r.numSep + num;
            break;
        }
        case RT_DATE: {
            long long ms = 0;
            if (r.dateSrc == 0) ms = cx.mtimeMs;
            else if (r.dateSrc == 1) ms = cx.ctimeMs;
            std::wstring d = FmtDate(ms, r.dateFmt);
            if (d.empty()) break;
            if (r.datePos == 0) name = d + r.dateSep + name;
            else name = name + r.dateSep + d;
            break;
        }
        case RT_CASE: {
            if (r.caseMode == 0) { for (auto& c : name) c = (wchar_t)towupper(c); }
            else if (r.caseMode == 1) { for (auto& c : name) c = (wchar_t)towlower(c); }
            else if (r.caseMode == 2) name = TitleCase(name);
            else if (r.caseMode == 3) { for (auto& c : ext) c = (wchar_t)towlower(c); }
            break;
        }
        case RT_REMOVE: {
            /* 参数面板的两个框恒为 N / M: 模式 0 用 N, 模式 1 也用 N (下拉文案写的是
               「删除末尾 N 个字符」), 模式 2 才用 N 起删 M 个。早先模式 1 误取 delB(M),
               用户填 N 不生效却按默认 M=2 删了两个字符。 */
            int n = (int)name.size();
            if (r.delMode == 0) name = name.substr((size_t)std::min(r.delA, n));
            else if (r.delMode == 1) name = name.substr(0, (size_t)(n - std::min(r.delA, n)));
            else {
                int from = std::max(1, r.delA);
                if (from <= n) name.erase(from - 1, (size_t)std::max(0, r.delB));
            }
            break;
        }
        case RT_AFFIX:
            name = r.pre + name + r.suf;
            break;
        case RT_EXT: {
            std::wstring e = r.newExt;
            while (!e.empty() && (e[0] == L'.' || e[0] == L'*')) e.erase(e.begin());
            if (!e.empty()) ext = e;   /* 留空 = 不改 (清单口径); 曾无条件赋空 = 扩展名被整段抹掉 */
            break;
        }
        case RT_SWAP: {
            /* 只换第一处分隔符; 找不到 = 这行不归它管, 原样放行 (不算错) */
            if (!r.swapSep.empty()) {
                size_t p = name.find(r.swapSep);
                if (p != std::wstring::npos) {
                    std::wstring left = name.substr(0, p), right = name.substr(p + r.swapSep.size());
                    name = right + r.swapNew + left;
                }
            }
            break;
        }
        case RT_KEEP: {
            int n2 = (int)name.size();
            if (r.keepMode == 0) { name = name.substr(0, (size_t)std::min(r.keepA, n2)); }
            else if (r.keepMode == 1) { int k = std::min(r.keepA, n2); name = name.substr((size_t)(n2 - k)); }   /* 「保留后 N 个」用 N, 不是 M */
            else {
                int from = std::max(1, r.keepA);
                if (from <= n2) name = name.substr((size_t)(from - 1), (size_t)std::max(0, std::min(r.keepB, n2 - from + 1)));
                else name.clear();
            }
            break;
        }
        case RT_PARENT: {
            std::wstring dn = LeafOf(*cx.dir);
            if (dn.empty() && cx.dir->size() >= 2 && (*cx.dir)[1] == L':') dn = cx.dir->substr(0, 1);   /* 盘根 → 盘符 */
            if (!dn.empty()) {
                if (r.parPos == 0) name = dn + r.parSep + name;
                else name = name + r.parSep + dn;
            }
            break;
        }
    }
}

/* ==================== 条目模型与预览 ==================== */

enum { ST_WILL = 0, ST_SAME, ST_CONFLICT, ST_INVALID, ST_MISSING, ST_DONE, ST_FAIL };
struct Item {
    std::wstring path;
    bool isDir = false;
    bool exists = true;
    long long mtime = 0, ctime = 0;   /* ms(1601), PathInfoJson 单位 = FILETIME/10000 */
    bool include = true;
    std::wstring target;              /* 预览出的新叶子名 */
    int status = ST_WILL;
    std::wstring note;
};
static std::vector<Item> g_items;

static void ItemQueryInfo(Item& it) {
    if (!g_host || !g_host->PathInfoJson) return;
    char buf[512];
    int n = g_host->PathInfoJson(g_ctx, U8(it.path).c_str(), buf, sizeof(buf));
    if (n <= 0) { it.exists = false; return; }
    std::string j(buf, (size_t)(n <= (int)sizeof(buf) ? n : (int)sizeof(buf)));
    it.exists = true;
    it.isDir = JsonFieldW(j, "dir") == L"1";
    it.mtime = _wtoi64(JsonFieldW(j, "mtime").c_str());
    it.ctime = _wtoi64(JsonFieldW(j, "ctime").c_str());
}

static void AddPaths(const std::vector<std::wstring>& paths) {
    std::set<std::wstring> have;
    for (auto& it : g_items) have.insert(Lower(it.path));
    for (auto& p : paths) {
        std::wstring q = TrimWs(p);
        if (q.empty()) continue;
        while (q.size() > 1 && XjsPluginPathIsSep(q.back())) {
            if (q.size() == 3 && q[1] == L':') break;   /* 盘根 "C:\" 保留 */
            q.pop_back();
        }
        if (have.count(Lower(q))) continue;
        have.insert(Lower(q));
        Item it;
        it.path = q;
        ItemQueryInfo(it);
        g_items.push_back(it);
    }
}

/* 一次预览: 逐行算目标名 → 非法校验 → 冲突检测 (批内 + 同目录不在批内的现存名) */
static bool g_chainErr = false;
static std::wstring g_chainErrText;
static std::vector<char> g_ruleBad;      /* 正则规则编译失败/参数空 → 界面标红 + 跳过 */
static void RefreshPreview() {
    if (g_running.load()) return;   /* 执行中状态是实时结果, 预览重算等跑完 (WM_APP+2 收尾时再做) */
    g_chainErr = false;
    g_chainErrText.clear();
    g_ruleBad.assign(g_rules.size(), 0);
    /* 正则缓存: 每条正则规则编译一次 */
    std::vector<std::shared_ptr<std::wregex>> rxc(g_rules.size());
    for (size_t i = 0; i < g_rules.size(); i++) {
        const Rule& r = g_rules[i];
        if (!r.enabled || r.type != RT_REPLACE || !r.regex) continue;
        if (r.find.empty()) { g_ruleBad[i] = 1; g_chainErr = true; g_chainErrText = L"正则规则的「查找内容」为空, 已跳过"; continue; }
        auto flags = std::regex_constants::ECMAScript;
        if (!r.cs) flags |= std::regex_constants::icase;
        try { rxc[i] = std::make_shared<std::wregex>(r.find, flags); }
        catch (const std::regex_error&) {
            g_ruleBad[i] = 1; g_chainErr = true;
            g_chainErrText = L"第 " + std::to_wstring(i + 1) + L" 条规则的正则无效, 已跳过";
        }
    }
    /* 目录清单 (冲突检测用), 本轮缓存 */
    std::map<std::wstring, std::set<std::wstring>> dirList;      /* 小写目录 → 现存叶子名(小写) */
    std::map<std::wstring, std::set<std::wstring>> dirBatch;     /* 小写目录 → 本批会腾出的原名(小写); pass2 之后填 */
    auto DirNames = [&](const std::wstring& dl) -> std::set<std::wstring>* {
        auto f = dirList.find(dl);
        if (f != dirList.end()) return &f->second;
        if (!g_host || !g_host->ListDirJson) return NULL;
        int n = g_host->ListDirJson(g_ctx, U8(dl).c_str(), NULL, 0);
        if (n <= 0) return NULL;
        std::string j((size_t)n, '\0');
        int w = g_host->ListDirJson(g_ctx, U8(dl).c_str(), &j[0], n);
        if (w <= 0) return NULL;
        j.resize((size_t)w);
        std::vector<std::wstring> names;
        JsonArrayStr(j, "name", names);
        std::set<std::wstring> s;
        for (auto& x : names) s.insert(Lower(x));
        return &(dirList[dl] = s);
    };

    /* pass1: 应用链算目标 */
    Counters cnt;
    for (size_t i = 0; i < g_items.size(); i++) {
        Item& it = g_items[i];
        it.note.clear();
        if (!it.exists) { it.status = ST_MISSING; it.target = LeafOf(it.path); it.note = L"文件不存在"; continue; }
        std::wstring leaf = LeafOf(it.path);
        std::wstring name, ext;
        SplitNameExt(leaf, name, ext);
        std::wstring dir = ParentOf(it.path);
        ApplyCtx cx { &dir, it.mtime, it.ctime, &cnt };
        for (size_t ri = 0; ri < g_rules.size(); ri++) {
            const Rule& r = g_rules[ri];
            if (!r.enabled) continue;
            if (r.type == RT_REPLACE && r.regex) {
                if (!rxc[ri]) continue;   /* 编译失败/空 = 已记全局跳过 */
                std::wstring t;
                if (r.scope == 0) t = name;
                else if (r.scope == 1) t = ext;
                else t = ext.empty() ? name : name + L"." + ext;
                std::wstring after;
                try { after = std::regex_replace(t, *rxc[ri], r.repl); }
                catch (const std::regex_error&) { continue; }
                if (r.scope == 0) name = after;
                else if (r.scope == 1) ext = after;
                else {
                    size_t d = after.find_last_of(L'.');
                    if (d != std::wstring::npos && d > 0 && d + 1 < after.size()) { name = after.substr(0, d); ext = after.substr(d + 1); }
                    else { name = after; ext.clear(); }
                }
                continue;
            }
            ApplyOne(r, (int)ri, name, ext, cx);
        }
        it.target = ext.empty() ? name : name + L"." + ext;
    }
    /* pass2: 状态 (无变化/非法/批内同名)。
       无变化判定 = 逐字节相等: 仅大小写不同也是真改名 (大小写转换规则存在的意义), 曾按
       大小写不敏感比较 → 全部误标「无变化」且执行时被跳过 */
    std::map<std::wstring, int> tgt;   /* 小写目录+名 → 首个占用行 */
    for (size_t i = 0; i < g_items.size(); i++) {
        Item& it = g_items[i];
        if (!it.exists) continue;
        std::wstring leaf = LeafOf(it.path);
        if (it.target == leaf) { it.status = ST_SAME; continue; }
        std::wstring v = ValidateLeaf(it.target);
        if (!v.empty()) { it.status = ST_INVALID; it.note = v; continue; }
        it.status = ST_WILL;
        if (!it.include) continue;   /* 排除行不会被改, 不占目标名 (占位会把别的行误判冲突) */
        std::wstring key = Lower(ParentOf(it.path)) + L"|" + Lower(it.target);
        auto f = tgt.find(key);
        if (f != tgt.end()) { it.status = ST_CONFLICT; it.note = L"与本批第 " + std::to_wstring(f->second + 1) + L" 行同名"; }
        else tgt[key] = (int)i;
    }
    /* pass3: 与"不在本批的现存文件"撞名。
       可腾出的名字 = 本批「会真正执行改名」的行 (ST_WILL && include) 的原名: 链式 A→B / B→C
       两行都是 ST_WILL, 照常互相放行; 但 ST_SAME(无变化) / ST_CONFLICT(批内撞名) / 被排除的
       行都不会腾出名字, 不能再算进豁免 —— 否则预览显示「将改名」而执行必然撞名失败。
       必须在 pass2 算完 status 之后、pass3 改动 status 之前一次性快照。 */
    for (auto& it : g_items) {
        if (!it.include || it.status != ST_WILL) continue;
        dirBatch[Lower(ParentOf(it.path))].insert(Lower(LeafOf(it.path)));
    }
    for (size_t i = 0; i < g_items.size(); i++) {
        Item& it = g_items[i];
        if (it.status != ST_WILL) continue;
        std::wstring dl = Lower(ParentOf(it.path));
        std::set<std::wstring>* names = DirNames(dl);
        if (!names) continue;
        if (Lower(LeafOf(it.path)) == Lower(it.target)) continue;
        auto b = dirBatch.find(dl);
        bool held = b != dirBatch.end() && b->second.count(Lower(it.target));   /* 本批启用行会腾出的名字不算障碍 */
        if (names->count(Lower(it.target)) && !held) {
            it.status = ST_CONFLICT;
            it.note = L"同目录已有同名文件";
        }
    }
}

/* ==================== 智能生成 (按排队文件名推断一条查找替换规则) ====================
 * 目标: 不会写正则也能一步得到"只保留各文件名之间变化的部分"的规则 —— 整批的公共结构
 * 收进正则当字面量, 彼此不同的部分收进捕获组, 「替换为」预填 $1$2… (不含字面量)。
 * 流程: 最长/最短两个叶子名当锚点 → 每个名字与锚点做字符级 Myers diff (O(ND); 文件名
 *       高度相似时 D 极小) → 相等 = 字面量 / 插入 = (.*?) 一组 / 删除 = 透明 →
 *       剥扩展名尾巴换成 (\.[0-9a-z]+) 一组 → ^…$ 全锚定 → 候选池文本去重 (≤128,
 *       K=0 整条剔除) → 先找"匹配全部名字"的候选立刻停, 否则 匹配数多 > 组数少 >
 *       先生成 的计数排序 (计数循环带追不上就退的剪枝)。
 * 全锚定: 规则走 std::regex_replace (全部出现都替换), ^…$ 让"要么整名匹配、要么保持
 *       原名"语义干净, 顺带消掉多段替换的歧义。
 * 上限有界 (去重 diff + ≤128 候选 × ≤N 个名字), UI 线程同步算完, 不开线程。
 */

static std::wstring g_genInfo;   /* 智能生成的结果提示 (信息级; 与规则链错误分开存, 不弹窗) */
static void ClearGenInfo() { g_genInfo.clear(); }
static bool GenBtnEnabled() { return !g_items.empty() && !g_running.load(); }

/* ==================== 一句话解析 (契约唯一事实源 = 工程口径\batch-rename一句话提示词.md) ====================
 * 两段式: 发起 (UI 线程 msg.send) → ai-assistant 立刻回任务号 → 它工作线程跑 45s 预算 →
 * 反向 msg.send 回推结果 (仍落在 UI 线程)。本插件只发叶子名, 完整路径不出机器。 */
static const int PE_SENTENCE = 900;              /* 输入条 bind (独立段, 不与参数/复选/下拉三段撞号) */
static const int ID_PARSE = 950;                 /* 「解析」钮命中 id (ID_RULE_BASE=1000 之下) */
static const int ID_FALLBACK = 951;              /* 「让 AI 试试」兜底钮 (本地失败后才可见) */
static const UINT BR_TMR_WATCHDOG = 10;          /* 看门狗定时器 (既有 6/5/7/8/9 之后的空号) */
static const ULONGLONG BR_PARSE_WATCHDOG_MS = 60000;   /* > 45s 总预算, 余量给反向 marshal */

static XjsApiMsgSend g_fnMsgSend = NULL;         /* 宿主 msg.send (Init 解析; 恒 UI 线程调用) */
static std::wstring g_sentText;                  /* 输入条内容: 跨 EdLoad 保留 (切规则不丢句子) */
static int  g_taskId = 0;                        /* 在途任务号 (0 = 无; 由 ai-assistant 发号) */
static bool g_parseBusy = false;                 /* 发起后到回推/看门狗之间 */
static bool g_netAskOpen = false;                /* 联网确认层 (载荷可见) */
static bool g_netAskRemember = false;            /* 「不再询问」勾选 (瞬态; 落盘走 config.set) */
static int  g_netAskScroll = 0;
static bool g_applyOpen = false;                 /* 落链确认层 (四选) */
static std::vector<Rule> g_applyRules;           /* 已通过映射器校验的规则 (尚未落链) */
static std::vector<std::wstring> g_applyAssume;
static int  g_applyHover = -1;
static bool g_localFail = false;                 /* 本地解析失败过 → 兜底钮才有理由出现 */
static std::wstring g_failSent;                  /* 失败时的句子快照 (句子一变即收起) */
static std::wstring g_failSig;                   /* 失败时的队列快照 (队列一变即收起) */

/* 前置声明 (定义在 SmartGenerate 之后; DrawParams/消息泵先用) */
static bool ParseBtnEnabled();
static bool FallbackVisible();
static void TryParseSentence();
static void AiFallbackTry();
static bool NetAskHit(float x, float y, int* pick);   /* 联网确认层命中 (pick 见实现) */
static void DrawOverlay(Graphics& g);                  /* 确认层 (联网 / 落链四选) */

/* 字符级 Myers diff: a = 锚点, b = 名字; 大小写不敏感比较 (相等段的字面量取锚点原样大小写)。
   产出只有 相等/插入/删除 三种操作, 顺序与 a→b 的扫描方向一致。 */
enum { DOP_EQ = 0, DOP_INS, DOP_DEL };
struct DOp { int op; wchar_t ch; };

static bool MyersDiff(const std::wstring& a, const std::wstring& b, std::vector<DOp>& ops) {
    int n = (int)a.size(), m = (int)b.size();
    int maxD = n + m;
    ops.clear();
    if (maxD == 0) return true;
    int off = maxD + 1;
    std::vector<int> v((size_t)(2 * maxD + 3), 0);
    std::vector<std::vector<int>> trace;   /* trace[d] = 走完第 d 步后的 V 快照 (回溯用) */
    trace.reserve((size_t)maxD + 1);
    int foundD = -1;
    for (int d = 0; d <= maxD && foundD < 0; d++) {
        for (int k = -d; k <= d; k += 2) {
            int x;
            if (k == -d || (k != d && v[off + k - 1] < v[off + k + 1])) x = v[off + k + 1];
            else x = v[off + k - 1] + 1;
            int y = x - k;
            while (x < n && y < m && (wchar_t)towlower(a[(size_t)x]) == (wchar_t)towlower(b[(size_t)y])) { x++; y++; }
            v[off + k] = x;
            if (x >= n && y >= m) { foundD = d; break; }
        }
        trace.push_back(v);
    }
    if (foundD < 0) return false;
    /* 回溯: 从 (n,m) 走回 (0,0); 操作逆序收再翻正 */
    int x = n, y = m;
    std::vector<DOp> rev;
    for (int d = foundD; d > 0; d--) {
        const std::vector<int>& pv = trace[(size_t)(d - 1)];
        int k = x - y;
        int pk = (k == -d || (k != d && pv[off + k - 1] < pv[off + k + 1])) ? k + 1 : k - 1;
        int px = pv[off + pk], py = px - pk;
        while (x > px && y > py) { rev.push_back({ DOP_EQ, a[(size_t)(x - 1)] }); x--; y--; }
        if (x == px) { rev.push_back({ DOP_INS, b[(size_t)(y - 1)] }); y--; }   /* 向下 = b 多一个字符 */
        else { rev.push_back({ DOP_DEL, a[(size_t)(x - 1)] }); x--; }           /* 向右 = a 多一个字符 */
    }
    while (x > 0 && y > 0) { rev.push_back({ DOP_EQ, a[(size_t)(x - 1)] }); x--; y--; }
    while (x > 0) { rev.push_back({ DOP_DEL, a[(size_t)(x - 1)] }); x--; }       /* 防御: 正确回溯下不会剩下 */
    while (y > 0) { rev.push_back({ DOP_INS, b[(size_t)(y - 1)] }); y--; }
    std::reverse(rev.begin(), rev.end());
    ops.swap(rev);
    return true;
}

/* ECMAScript 元字符逐字符转义 (\.+*?[]{}()|^$; - 只在字符类里有意义, 这里不产字符类) */
static std::wstring RegexEscape(wchar_t c) {
    static const wchar_t* kMeta = L"\\.+*?[]{}()|^$";
    if (wcschr(kMeta, c)) return std::wstring(1, L'\\') + c;
    return std::wstring(1, c);
}

/* 由 diff 生成候选正文: 相等 = 字面量 (锚点原样大小写), 插入 = (.*?) 一段一组,
   删除 = 不输出也不改通配状态 (被字面量隔开的新增段各成一组, 只被删除段隔开的不拆)。 */
static std::wstring BodyFromOps(const std::vector<DOp>& ops, int& groups) {
    std::wstring body;
    bool inWild = false;
    groups = 0;
    for (const DOp& o : ops) {
        if (o.op == DOP_EQ) { body += RegexEscape(o.ch); inWild = false; }
        else if (o.op == DOP_INS) {
            if (!inWild) { body += L"(.*?)"; groups++; inWild = true; }
        }   /* DOP_DEL: 透明穿过 */
    }
    return body;
}

/* 候选末尾若恰好是转义字面量扩展名 (\. + 1..9 个 [0-9a-zA-Z]), 剥掉尾巴换成一组
   (\.[0-9a-z]+): 规则不区分大小写, 字符类不必写大写; 尾巴 ≥10 字符 = 当数据不当扩展名。
   返回 true = 剥掉了 (调用方的组数 +1)。 */
static bool StripExtTail(std::wstring& body) {
    size_t end = body.size(), cnt = 0;
    while (cnt < 9 && end > 0) {
        wchar_t c = body[end - 1];
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'))) break;
        end--; cnt++;
    }
    if (cnt == 0 || end < 2) return false;
    if (body[end - 1] != L'.' || body[end - 2] != L'\\') return false;
    body.resize(end - 2);
    body += L"(\\.[0-9a-z]+)";
    return true;
}

static std::shared_ptr<std::wregex> CompileCi(const std::wstring& rx) {
    try {
        return std::make_shared<std::wregex>(rx, std::regex_constants::ECMAScript | std::regex_constants::icase);
    } catch (const std::regex_error&) { return NULL; }
}
/* 单次整名匹配: 回溯溢出/复杂度过高按"不匹配"处理, 异常不许越过 UI 消息 */
static bool RxMatch(const std::wstring& s, const std::wregex& re) {
    try { return std::regex_match(s, re); }
    catch (const std::regex_error&) { return false; }
}

struct Cand {
    std::wstring rx;                   /* ^…$ 定型后的查找内容 */
    std::wstring repl;                 /* $1$2…$K */
    int groups = 0;
    std::shared_ptr<std::wregex> re;   /* 同一条正则只编译一次; 空 = 编译失败 (评分时跳过) */
};

/* 从当前排队条目推断一条规则。成功 = true (out 已填, matched = 叶子名匹配上的条目数);
   失败 = false 且 why = 人话原因 (走信息级内联提示)。 */
static bool SmartBuildRule(Rule& out, int& matched, std::wstring& why) {
    out = Rule();
    matched = 0;
    std::vector<std::wstring> names;   /* 去重后的叶子名 (精确去重: 只差大小写的仍是两条) */
    std::set<std::wstring> seen;
    for (const Item& it : g_items) {
        std::wstring leaf = LeafOf(it.path);
        if (leaf.empty()) continue;
        if (seen.insert(leaf).second) names.push_back(leaf);
    }
    if (names.size() < 2) { why = L"文件太少或名字全一样, 推断不出差异"; return false; }
    /* 锚点 = 最长 / 最短 (wchar 计数; 同长取先出现的) */
    size_t li = 0, si = 0;
    for (size_t i = 1; i < names.size(); i++) {
        if (names[i].size() > names[li].size()) li = i;
        if (names[i].size() < names[si].size()) si = i;
    }
    std::vector<Cand> pool;
    std::set<std::wstring> have;
    auto addCand = [&](const std::vector<DOp>& ops) {
        int groups = 0;
        std::wstring body = BodyFromOps(ops, groups);
        /* 纯字面量 = 这批名字在这一锚点下提不出任何差异, 整条剔除 (旧实现会选中这种 = 模板为空什么都改不了)。
           注意 K=0 判定必须看在剥扩展名之前: 只含删除差异的候选若靠扩展名那组"续命", 就会退化成
           "只留扩展名"的破坏性规则 (如 abcdef.txt → .txt), 不该让评分有机会选中它。 */
        if (groups <= 0) return;
        if (StripExtTail(body)) groups++;              /* 扩展名收尾: 尾巴也算一组 */
        std::wstring rx = L"^" + body + L"$";
        if (have.count(rx) || pool.size() >= 128) return;
        have.insert(rx);
        Cand c;
        c.rx = rx;
        c.groups = groups;
        for (int g = 1; g <= groups; g++) c.repl += L"$" + std::to_wstring(g);
        c.re = CompileCi(rx);
        pool.push_back(c);
    };
    const std::wstring* anchors[2] = { &names[li], &names[si] };
    for (int ai = 0; ai < 2; ai++) {
        if (ai && anchors[1] == anchors[0]) break;     /* 全批等长: 最长/最短是同一个, 不重复生成 */
        for (const std::wstring& nm : names) {
            std::vector<DOp> ops;
            if (!MyersDiff(*anchors[ai], nm, ops)) continue;
            addCand(ops);
        }
    }
    /* 选优 ①: 有候选能匹配全部去重名字 → 直接选它, 立刻停 */
    size_t best = (size_t)-1;
    for (size_t i = 0; i < pool.size(); i++) {
        if (!pool[i].re) continue;
        bool all = true;
        for (const auto& nm : names) if (!RxMatch(nm, *pool[i].re)) { all = false; break; }
        if (all) { best = i; break; }
    }
    /* 选优 ②: 计数排序 (匹配多 > 组数少 > 先生成); 剩余名字全算上也追不上当前最优就提前退 */
    if (best == (size_t)-1) {
        int bestCnt = -1, bestGroups = 0;
        for (size_t i = 0; i < pool.size(); i++) {
            if (!pool[i].re) continue;
            int cnt = 0;
            for (size_t j = 0; j < names.size(); j++) {
                if (RxMatch(names[j], *pool[i].re)) cnt++;
                if (best != (size_t)-1) {
                    int cap = cnt + (int)(names.size() - j - 1);
                    if (cap < bestCnt || (cap == bestCnt && pool[i].groups >= bestGroups)) break;
                }
            }
            if (cnt > bestCnt || (cnt == bestCnt && best != (size_t)-1 && pool[i].groups < bestGroups)) {
                best = i; bestCnt = cnt; bestGroups = pool[i].groups;
            }
        }
    }
    if (pool.empty()) { why = L"提不出捕获组, 没生成规则"; return false; }
    if (best == (size_t)-1) { why = L"没有候选能编成可用规则, 没生成"; return false; }
    Rule nr;
    nr.type = RT_REPLACE;
    nr.enabled = true;
    nr.regex = true;
    nr.cs = false;
    nr.scope = 2;                     /* 整名: 正则自带 ^…$, 扩展名已在其中 */
    nr.find = pool[best].rx;
    nr.repl = pool[best].repl;
    if (!CompileCi(nr.find)) { why = L"生成的规则正则编译失败, 没生成规则"; return false; }
    for (const Item& it : g_items) if (RxMatch(LeafOf(it.path), *pool[best].re)) matched++;
    out = nr;
    return true;
}

/* ==================== 执行与撤销 (工作线程) ==================== */

static std::vector<std::pair<std::wstring, std::wstring>> g_journal;   /* (旧全路径, 新全路径) */
static int  g_undoMark = 0;    /* 最近一批的账本起点: 「撤销上次」只退 g_undoMark 之后的条目 (曾一退退光全部历史) */
static std::thread g_runThread;

struct RunResult { int idx; int status; std::wstring note; std::wstring pathFrom, pathTo; };
static CRITICAL_SECTION g_resCs;
static std::vector<RunResult> g_resQueue;

/* 撤销账本同时被工作线程写 (push/assign) 和 UI 线程读 (按钮态 / 批次起点),
   所有读取都从这里过同一把 g_resCs —— 裸读 std::vector 是数据竞争 (重绘恰好撞上
   push_back 扩容 = 读到已释放内存)。 */
static bool JournalUndoable() {
    bool has = false;
    EnterCriticalSection(&g_resCs);
    has = !g_journal.empty();
    LeaveCriticalSection(&g_resCs);
    return has;
}
static int JournalMark() {
    int n = 0;
    EnterCriticalSection(&g_resCs);
    n = (int)g_journal.size();
    LeaveCriticalSection(&g_resCs);
    return n;
}

static void PushResult(const RunResult& r) {
    bool notify = false;
    EnterCriticalSection(&g_resCs);
    g_resQueue.push_back(r);
    notify = (g_resQueue.size() % 8 == 1);   /* 合并投递: 首条 + 每第 8 条 (UI 侧整队清算) */
    LeaveCriticalSection(&g_resCs);
    if (notify && g_hwnd) PostMessageW(g_hwnd, WM_APP + 1, 0, 0);
}

/* 错误码 → 人话 (缓冲类 API 约定: 非负 = 成功字节数, 负值 = 错误码 — 不许拿 0 判成败) */
static std::wstring RenameErrText(int e) {
    switch (e) {
        case XJS_PLUGIN_ERR_NOTFOUND: return L"目标已存在, 不覆盖";
        case XJS_PLUGIN_ERR_IO: return L"系统拒绝改名 (文件被占用?)";
        case XJS_PLUGIN_ERR_PERM: return L"插件已被停用";
        case XJS_PLUGIN_ERR_ARG: return L"路径无效";
        default: return L"改名失败";
    }
}

/* 单次改名 (执行/撤销共用一个入口):
 * 宿主 RenameTo 的"目标已存在"检查用 GetFileAttributesW — 大小写不敏感 — "仅大小写不同"的
 * 改名 (大小写转换规则的全部产出) 目标探到的就是文件自己 → 单跳恒被拒。两跳绕过:
 * 先改到同目录唯一临时名, 再改到目标; 第二跳失败尽力退回原名, 绝不把文件留在临时名上。 */
static int RenameOne(const std::wstring& from, const std::wstring& to) {
    if (!g_host || !g_host->RenameTo) return XJS_PLUGIN_ERR_FAIL;
    if (from == to) return XJS_PLUGIN_OK;   /* 同形 (只可能来自状态漂移): 无事可做 */
    int e = g_host->RenameTo(g_ctx, U8(from).c_str(), U8(to).c_str(), NULL, 0);
    /* 只有"目标已存在"且两者仅大小写不同才值得两跳 (宿主的大小写不敏感探测撞到文件自己);
       权限/路径类错误原样返回, 别去做两次无谓的改名。 */
    if (e >= 0 || e != XJS_PLUGIN_ERR_NOTFOUND || Lower(from) != Lower(to)) return e;
    static std::atomic<int> s_seq { 0 };
    /* 临时名仍要落在 255 字符的叶子名上限内: 目标名允许到 240 字, 直接往全路径尾部
       再接 30 来字符的后缀会超长, 第一跳改名必然失败 (仅大小写改名全军覆没)。
       只截临时名的叶子段 (临时名不必保留扩展名), 真目标名一字不动。 */
    std::wstring suffix = L".brtmp-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++s_seq);
    std::wstring leaf = LeafOf(to);
    const size_t kMaxLeaf = 240;
    if (leaf.size() + suffix.size() > kMaxLeaf)
        leaf.resize(kMaxLeaf > suffix.size() ? kMaxLeaf - suffix.size() : 0);
    std::wstring tmp = JoinPath(ParentOf(to), leaf + suffix);
    e = g_host->RenameTo(g_ctx, U8(from).c_str(), U8(tmp).c_str(), NULL, 0);
    if (e < 0) return e;
    e = g_host->RenameTo(g_ctx, U8(tmp).c_str(), U8(to).c_str(), NULL, 0);
    if (e >= 0) return e;
    g_host->RenameTo(g_ctx, U8(tmp).c_str(), U8(from).c_str(), NULL, 0);   /* 回退失败也原样报错 */
    return e;
}

static void RunExecThread() {
    try {
    /* 作业快照 (from, to, idx): 执行期 UI 不再改动向量 (添加/清空/移除在运行中都被闸住) */
    struct Job { int idx; std::wstring from, to; };
    std::vector<Job> jobs;
    for (size_t i = 0; i < g_items.size(); i++) {
        const Item& it = g_items[i];
        if (it.include && it.status == ST_WILL)
            jobs.push_back({ (int)i, it.path, JoinPath(ParentOf(it.path), it.target) });
    }
    std::vector<Job> retry;
    auto run1 = [&](const std::vector<Job>& list, bool collectRetry) {
        for (auto& j : list) {
            if (g_shutdown.load()) return;
            RunResult rr;
            rr.idx = j.idx;
            rr.pathFrom = j.from;
            rr.pathTo = j.to;
            int e = RenameOne(j.from, j.to);
            if (e >= 0) {
                rr.status = ST_DONE;
                EnterCriticalSection(&g_resCs);
                g_journal.push_back({ j.from, j.to });
                LeaveCriticalSection(&g_resCs);
            } else if (e == XJS_PLUGIN_ERR_NOTFOUND && collectRetry) {
                retry.push_back(j);   /* 同目录链式改名: 等 B 改走 C 再回来补跑 A→B */
                continue;
            } else {
                rr.status = ST_FAIL;
                rr.note = RenameErrText(e);
            }
            PushResult(rr);
        }
    };
    run1(jobs, true);
    if (!retry.empty() && !g_shutdown.load()) run1(retry, false);
    } catch (...) { }   /* 异常禁止越过线程边界 (SDK 契约 5): 吃掉防 std::terminate 带走宿主 */
    /* 运行闸由线程自己落地, 不能只靠 WM_APP+2 在 UI 侧复位: 执行中禁用插件会 DestroyWindow,
       收尾消息随窗一起丢掉, g_running 就永远为 true → 重新启用后窗口再也开不出来。 */
    g_running.store(false);
    g_armConfirm = false;
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP + 2, 0, 0);
}
static void RunUndoThread() {
    try {
    EnterCriticalSection(&g_resCs);
    std::vector<std::pair<std::wstring, std::wstring>> jrn = g_journal;
    int mark = std::max(0, std::min(g_undoMark, (int)jrn.size()));
    LeaveCriticalSection(&g_resCs);
    /* 只退最近一批 [mark, end): 失败的留在账本里可重试, 之前批次的条目原样保留 */
    std::vector<std::pair<std::wstring, std::wstring>> keep;
    for (size_t i = jrn.size(); i-- > (size_t)mark && !g_shutdown.load();) {
        auto& pr = jrn[i];
        RunResult rr;
        rr.idx = -1;
        rr.pathFrom = pr.second;   /* item.path 现在是新名 */
        rr.pathTo = pr.first;
        int e = RenameOne(pr.second, pr.first);
        if (e >= 0) rr.status = ST_WILL;
        else {
            rr.status = ST_FAIL;
            rr.note = RenameErrText(e);
            keep.push_back(pr);
        }
        PushResult(rr);
    }
    EnterCriticalSection(&g_resCs);
    if (mark > 0) g_journal.assign(jrn.begin(), jrn.begin() + mark);
    else g_journal.clear();
    /* 遍历是逆序的, keep 也成了逆序; 放回账本前翻回来, 否则下次撤销会按
       "完成顺序"而非"完成顺序的逆序"重试, 链式改名退不干净。 */
    std::reverse(keep.begin(), keep.end());
    if (!keep.empty()) g_journal.insert(g_journal.end(), keep.begin(), keep.end());
    if (g_journal.empty()) g_undoMark = 0;
    LeaveCriticalSection(&g_resCs);
    } catch (...) { }   /* 同上: 线程边界不吃异常 */
    g_running.store(false);
    g_armConfirm = false;
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP + 2, 0, 0);
}
static void StartRun(bool undo) {
    if (g_running.load()) return;
    if (g_runThread.joinable()) g_runThread.join();
    g_running.store(true);
    g_runThread = std::thread(undo ? RunUndoThread : RunExecThread);
}

/* ==================== UI: 常量与状态 ==================== */

static float g_dpi = 1.0f;
static float S(float v) { return v * g_dpi; }
static int SI(float v) { return (int)(v * g_dpi + 0.5f); }

enum {
    ID_NONE = 0,
    ID_MIN = 2, ID_MAX, ID_CLOSE,
    ID_ADDRULE, ID_GENRULE,
    ID_UP, ID_DOWN, ID_DELRULE,
    ID_UNDO, ID_CLEAR, ID_EXEC, ID_CANCELEXEC,
    ID_QUICK_BASE = 2000,      /* 空态卡快捷添加片: +0..2 = 常用规则, +3 = 更多类型 */
    ID_RULEDEL_BASE = 3000,    /* 规则行尾 ✕ (删除需二次确认) */
};
enum { ID_HDRCHK = 100, ID_SB = 101, ID_ROWCHK = 102 };   /* 表格区命中 (行号另算) */
enum { ID_RULE_BASE = 1000 };                              /* 规则行悬停: ID_RULE_BASE+下标 */
enum { PE_FIND = 0, PE_REPL, PE_NUMSTART, PE_NUMSTEP, PE_NUMDIGITS, PE_NUMSEP,
       PE_DATEFMT, PE_DATESEP, PE_DELA, PE_DELB, PE_PRE, PE_SUF, PE_NEWEXT,
       PE_SWAPSEP, PE_SWAPNEW, PE_KEEPA, PE_KEEB, PE_PARSEP, PE_MAX };
enum { CB_REGEX = PE_MAX + 1, CB_CASE, CB_PERDIR };
enum { DD_SCOPE = PE_MAX + 21, DD_NUMPOS, DD_DATESRC, DD_DATEPOS, DD_CASEMODE, DD_DELMODE,
       DD_KEEPMODE, DD_PARPOS, DD_ADDRULE, DD_PRESET, DD_EDITMENU = PE_MAX + 40 };

/* 自绘单行输入 (space-map 配方泛化成多实例) */
struct EField {
    std::wstring text;
    int caret = 0, sel = -1;
    float scroll = 0;
    bool numbers = false;
    RectF rc {};
};
static std::vector<EField> g_ed;
static std::vector<int>    g_edBind;
static int g_focusEd = -1;
static int g_selRule = -1;
static bool g_caretOn = true;
static bool g_previewDirty = false;

/* 弹出菜单 (窗口内浮层); 编辑右键菜单复用同一浮层 (分隔行/置灰/快捷键提示三件套) */
struct Popup {
    bool open = false;
    RectF rc {};
    std::vector<std::wstring> items;
    std::vector<std::wstring> hints;   /* 右对齐快捷键提示 (可空) */
    std::vector<char> dis;             /* 1 = 置灰不可选 */
    std::vector<char> sep;             /* 1 = 分隔行 */
    int hover = -1;
    int bind = 0;                      /* DD_* / DD_EDITMENU */
    int edSlot = -1;                   /* 编辑菜单作用字段 */
};
static Popup g_popup;

/* 悬停/按下 */
static int g_hot = ID_NONE;
static int g_press = ID_NONE;
static int g_hotRow = -1;
static int g_hotRowX = 0;          /* 1 = 悬停在行 ✕ */
static int g_pressRow = -1;
static int g_pressRowX = 0;        /* 按下时是否也落在行 ✕ 热区: 防"从行中间拖到 ✕ 松开"的隐形删除 */
static bool g_sbDrag = false;
static float g_sbGrabDy = 0;
static int g_editDrag = -1;        /* 拖拽选择中的 edit 槽 */
static int  g_delArmRow = -1;      /* 规则删除二次确认: 已武装的行 (2.5s 超时/点别处撤销) */
static std::wstring g_toast;

/* 布局 (每帧现算进 g_lo; 命中读 g_lo) */
struct Layout {
    RectF tb, minB, maxB, closeB;
    RectF rules, addBtn, genBtn, ruleHdr, ruleList;
    RectF sentEd, sentBtn, sentFall;   /* 一句话输入条 + 「解析」/「让 AI 试试」(规则栏底部第二行) */
    std::vector<RectF> ruleRows, ruleChks;
    RectF params, upB, downB, delB;
    RectF table, tblHdr, colChk, colOld, colNew, colSt, body;
    RectF sbTrack, sbThumb;
    RectF footer, undoB, clearB, execB, cancelB;
    RectF heroCard, heroChips[4];
    bool heroOn = false;
    float paramH = 0;
};
static Layout g_lo;
static float g_scroll = 0;
static float g_ruleScroll = 0;   /* 规则列表滚动 (规则多于可视高度) */

static RectF RF(float x, float y, float w, float h) { RectF r; r.X = x; r.Y = y; r.Width = w; r.Height = h; return r; }
static bool InR(const RectF& r, float x, float y) { return x >= r.X && x < r.X + r.Width && y >= r.Y && y < r.Y + r.Height; }

/* 字体 (0..7 普通, 8..15 同排加粗) */
static Font* g_ft[16] = {};
enum { FT_13 = 0, FT_12, FT_12S, FT_11, FT_15, FT_13B = 8, FT_12B, FT_11B };
static Font* F(int idx) {
    if (g_ft[idx]) return g_ft[idx];
    static const float kSize[8] = { 13, 12, 12, 11, 15, 13, 12, 11 };
    static const bool kB[8] = { false, false, false, false, false, true, true, true };
    g_ft[idx] = new Font(L"Microsoft YaHei UI", S(kSize[idx & 7]), (idx & 8) ? FontStyleBold : FontStyleRegular, UnitPixel);
    return g_ft[idx];
}
static void ClearFonts() { for (auto& f : g_ft) { delete f; f = NULL; } }

/* 文本助手 (GDI+ StringFormat 拷贝构造是 protected → 返回引用, 静态两枚各配一次) */
static const StringFormat& SF(bool center = false) {
    static StringFormat fn(StringFormat::GenericTypographic());
    static StringFormat ce(StringFormat::GenericTypographic());
    static bool ready = false;
    if (!ready) {
        for (StringFormat* f : { &fn, &ce }) {
            f->SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsNoFitBlackBox | StringFormatFlagsMeasureTrailingSpaces);
            f->SetTrimming(StringTrimmingEllipsisCharacter);
        }
        ce.SetAlignment(StringAlignmentCenter);
        ready = true;
    }
    return center ? ce : fn;
}
static float TextW(Graphics& g, Font* f, const std::wstring& s) {
    RectF m;
    g.MeasureString(s.c_str(), (INT)s.size(), f, PointF(0, 0), &SF(), &m);
    return m.Width;
}
static void DrawText1(Graphics& g, const std::wstring& s, const RectF& r, const Color& c, Font* f, bool center = false) {
    SolidBrush br(c);
    g.DrawString(s.c_str(), (INT)s.size(), f, r, &SF(center), &br);
}
static void FillRR(Graphics& g, const RectF& r, const Color& c, float rad) {
    rad = std::min(rad, std::min(r.Width, r.Height) / 2);
    if (rad < 0.5f) { SolidBrush br(c); g.FillRectangle(&br, r); return; }
    SolidBrush br(c);
    GraphicsPath p;
    p.AddArc(r.X, r.Y, rad * 2, rad * 2, 180, 90);
    p.AddArc(r.X + r.Width - rad * 2, r.Y, rad * 2, rad * 2, 270, 90);
    p.AddArc(r.X + r.Width - rad * 2, r.Y + r.Height - rad * 2, rad * 2, rad * 2, 0, 90);
    p.AddArc(r.X, r.Y + r.Height - rad * 2, rad * 2, rad * 2, 90, 90);
    p.CloseFigure();
    g.FillPath(&br, &p);
}
static void StrokeRR(Graphics& g, const RectF& r, const Color& c, float rad, float w = 1.0f) {
    rad = std::min(rad, std::min(r.Width, r.Height) / 2);
    if (rad < 0.5f) { Pen p(c, w); g.DrawRectangle(&p, r); return; }
    Pen p(c, w);
    GraphicsPath pp;
    pp.AddArc(r.X, r.Y, rad * 2, rad * 2, 180, 90);
    pp.AddArc(r.X + r.Width - rad * 2, r.Y, rad * 2, rad * 2, 270, 90);
    pp.AddArc(r.X + r.Width - rad * 2, r.Y + r.Height - rad * 2, rad * 2, rad * 2, 0, 90);
    pp.AddArc(r.X, r.Y + r.Height - rad * 2, rad * 2, rad * 2, 90, 90);
    pp.CloseFigure();
    g.DrawPath(&p, &pp);
}
/* 复选框: 勾选 = 高亮色实心填充 + 白勾 (白勾必须落在实心底上, 落在浅底上 = 隐形);
   未勾 = 中性实色描边, 悬停 = 描边转高亮色; 悬停不拿底色表达 (宿主 XjsDrawCheckbox 同条纪律) */
static void DrawCheckbox(Graphics& g, const RectF& box, bool checked, bool hot) {
    float rad = S(3.5f);
    if (checked) {
        FillRR(g, box, GC(g_sk.accent), rad);
        StrokeRR(g, box, GC(g_sk.accent), rad, S(1.0f));
    } else {
        FillRR(g, box, GC(g_sk.bg2), rad);
        StrokeRR(g, box, GC(hot ? g_sk.accent : Mix(g_sk.text, g_sk.bg2, 0.42)), rad, S(1.3f));
    }
    if (checked) {
        Pen pen(GC(RGB(245, 246, 250)), S(1.8f));
        pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
        float cx = box.X + box.Width / 2, cy = box.Y + box.Height / 2;
        g.DrawLine(&pen, cx - S(3.2f), cy + S(0.4f), cx - S(0.8f), cy + S(2.8f));
        g.DrawLine(&pen, cx - S(0.8f), cy + S(2.8f), cx + S(3.4f), cy - S(2.6f));
    }
}

/* ==================== 布局 ==================== */

static const float TB_H = 44, RP_W = 240, RULE_H = 46, ADD_H = 44;
static const float PH_HDR = 62, PARAM_ROW = 34, LBL_W = 96, PAD = 16, FIELD_H = 26;
static const float THDR_H = 36, ROW_H = 30, CHK_W = 42, ST_W = 104, ARW_W = 26;
static const float FT_H = 56, BTN_H = 34;

static float ParamsRowsH() {
    if (g_selRule < 0 || g_selRule >= (int)g_rules.size()) return S(300);   /* 空态卡: 居中引导 + 快捷添加 */
    int n = 0;
    switch (g_rules[g_selRule].type) {
        case RT_REPLACE: n = 5; break;   /* 查找/替换/正则/大小写/范围 */
        case RT_NUMBER: n = 6; break;    /* 位置/起始/步长/位数/分隔/每目录 */
        case RT_DATE: n = 4; break;      /* 来源/格式/位置/分隔 */
        case RT_CASE: n = 1; break;
        case RT_REMOVE: n = 3; break;    /* 方式/N/M */
        case RT_AFFIX: n = 2; break;
        case RT_EXT: n = 1; break;
        case RT_SWAP: n = 2; break;      /* 分隔符/换成 */
        case RT_KEEP: n = 3; break;      /* 方式/N/M */
        case RT_PARENT: n = 2; break;    /* 位置/分隔 */
    }
    return PH_HDR + n * PARAM_ROW + PAD;
}

static void ComputeLayout() {
    RECT crc; GetClientRect(g_hwnd, &crc);
    float W = (float)(crc.right - crc.left), H = (float)(crc.bottom - crc.top);
    g_lo = Layout();
    g_lo.tb = RF(0, 0, W, S(TB_H));
    {   /* 窗控: 宿主同规格 32×28u、缝 2u、右缘 8u、悬停圆角 6u (xjs_chrome.cpp 标题栏同参数) */
        float bw = S(32), bh = S(28);
        float btnY = (S(TB_H) - bh) / 2;
        float bx2 = W - S(8);
        g_lo.closeB = RF(bx2 - bw, btnY, bw, bh); bx2 -= bw + S(2);
        g_lo.maxB   = RF(bx2 - bw, btnY, bw, bh); bx2 -= bw + S(2);
        g_lo.minB   = RF(bx2 - bw, btnY, bw, bh);
    }
    float by = S(TB_H);
    float bodyH = H - by - S(FT_H);   /* 底栏之上才是内容区 (左栏/表格都不许压进底栏) */
    g_lo.rules = RF(0, by, S(RP_W), bodyH);
    float pw = W - S(RP_W);
    g_lo.paramH = std::min(ParamsRowsH(), std::max(S(120), bodyH - S(140)));
    g_lo.params = RF(S(RP_W), by, pw, g_lo.paramH);
    float ax = g_lo.params.X + g_lo.params.Width - S(PAD);
    g_lo.delB = RF(ax - S(52), by + S(14), S(52), S(26)); ax -= S(60);
    g_lo.downB = RF(ax - S(52), by + S(14), S(52), S(26)); ax -= S(60);
    g_lo.upB = RF(ax - S(52), by + S(14), S(52), S(26));
    /* 空态卡 (没选中规则时): 居中引导 + 快捷添加片 */
    g_lo.heroOn = (g_selRule < 0 || g_selRule >= (int)g_rules.size());
    if (g_lo.heroOn) {
        float cw = std::min(S(560), g_lo.params.Width - S(32));
        float chh = g_rules.empty() ? S(212) : S(148);
        g_lo.heroCard = RF(g_lo.params.X + (g_lo.params.Width - cw) / 2, g_lo.params.Y + (g_lo.paramH - chh) / 2, cw, chh);
        if (g_rules.empty()) {
            const float ws[4] = { 96, 88, 96, 110 };
            float total = S(96 + 88 + 96 + 110) + S(10) * 3;
            float cx = g_lo.heroCard.X + (cw - total) / 2;
            float cy2 = g_lo.heroCard.Y + chh - S(48);
            for (int i = 0; i < 4; i++) { g_lo.heroChips[i] = RF(cx, cy2, S(ws[i]), S(30)); cx += S(ws[i]) + S(10); }
        } else {
            for (auto& c : g_lo.heroChips) c = RectF();
        }
    }
    /* 表格 */
    float ty = by + g_lo.paramH;
    g_lo.table = RF(S(RP_W), ty, pw, H - ty - S(FT_H));
    g_lo.tblHdr = RF(g_lo.table.X, g_lo.table.Y, g_lo.table.Width, S(THDR_H));
    g_lo.body = RF(g_lo.table.X, g_lo.tblHdr.Y + g_lo.tblHdr.Height, g_lo.table.Width, std::max(S(20), g_lo.table.Height - g_lo.tblHdr.Height));
    g_lo.colChk = RF(g_lo.body.X + S(10), 0, S(CHK_W), 0);
    g_lo.colSt = RF(g_lo.body.X + g_lo.body.Width - S(ST_W) - S(20), 0, S(ST_W), 0);
    float colw = std::max(S(120), (g_lo.colSt.X - g_lo.colChk.X - g_lo.colChk.Width) / 2 - S(ARW_W) / 2);
    g_lo.colOld = RF(g_lo.colChk.X + g_lo.colChk.Width, 0, colw, 0);
    g_lo.colNew = RF(g_lo.colOld.X + g_lo.colOld.Width + S(ARW_W), 0, colw, 0);
    float content = (float)g_items.size() * S(ROW_H);
    g_lo.sbTrack = RF(g_lo.body.X + g_lo.body.Width - S(7), g_lo.body.Y + S(2), S(4), std::max(S(8), g_lo.body.Height - S(4)));
    if (content > g_lo.body.Height && g_lo.body.Height > 0) {
        float th = std::max(S(28), g_lo.sbTrack.Height * g_lo.body.Height / content);
        float tmax = g_lo.sbTrack.Height - th;
        float smax = content - g_lo.body.Height;
        float ty2 = (smax > 0) ? (g_scroll / smax) * tmax : 0;
        g_lo.sbThumb = RF(g_lo.sbTrack.X, g_lo.sbTrack.Y + ty2, S(4), th);
    } else g_lo.sbThumb = RectF();
    /* 规则行 (头之下、添加钮之上为视口; 规则多于可视高度 = 滚轮滚, 曾直接溢出压到添加钮) */
    g_lo.ruleHdr = RF(S(10), g_lo.rules.Y + S(10), S(RP_W) - S(20), S(24));
    {
        /* 底两行: 下排「一句话」输入条 + 「解析」(常驻可见), 上排「＋ 添加规则 / 智能生成」。
           输入条独立一行 = 不抢既有两颗钮的位置; 规则列表视口按上排 addBtn 的 Y 自减。 */
        float sentY = g_lo.rules.Y + g_lo.rules.Height - S(ADD_H) + S(8);
        float parseW = S(56);
        bool fallOn = FallbackVisible();
        float fallW = fallOn ? S(96) : 0.0f;
        float fallGap = fallOn ? S(6) : 0.0f;
        g_lo.sentEd  = RF(S(10), sentY, S(RP_W) - S(20) - parseW - S(6) - fallW - fallGap, S(ADD_H) - S(16));
        g_lo.sentBtn = RF(g_lo.sentEd.X + g_lo.sentEd.Width + S(6), sentY, parseW, S(ADD_H) - S(16));
        g_lo.sentFall = fallOn
                      ? RF(g_lo.sentBtn.X + g_lo.sentBtn.Width + fallGap, sentY, fallW, S(ADD_H) - S(16))
                      : RectF();
        float rowY = sentY - S(ADD_H);
        float genW = S(88);
        g_lo.addBtn = RF(S(10), rowY, S(RP_W) - S(20) - genW - S(8), S(ADD_H) - S(16));
        g_lo.genBtn = RF(g_lo.addBtn.X + g_lo.addBtn.Width + S(8), rowY, genW, S(ADD_H) - S(16));
    }
    {
        float listTop = g_lo.rules.Y + S(46);
        float listH = std::max(S(0.0f), g_lo.addBtn.Y - S(8) - listTop);
        g_lo.ruleList = RF(g_lo.rules.X, listTop, g_lo.rules.Width, listH);
        float content = (float)g_rules.size() * S(RULE_H);
        float maxS = std::max(0.0f, content - listH);
        if (g_ruleScroll > maxS) g_ruleScroll = maxS;
        if (g_ruleScroll < 0) g_ruleScroll = 0;
        float ry = listTop - g_ruleScroll;
        for (size_t i = 0; i < g_rules.size(); i++) {
            g_lo.ruleRows.push_back(RF(S(10), ry, S(RP_W) - S(20), S(RULE_H) - 6));
            g_lo.ruleChks.push_back(RF(S(10) + S(12), ry + (S(RULE_H) - 6 - S(15)) / 2, S(15), S(15)));
            ry += S(RULE_H);
        }
    }
    /* 底栏 */
    g_lo.footer = RF(0, H - S(FT_H), W, S(FT_H));
    float bx = W - S(PAD);
    g_lo.execB = RF(bx - S(132), H - S(FT_H) + (S(FT_H) - S(BTN_H)) / 2, S(132), S(BTN_H)); bx -= S(132) + S(10);
    if (g_armConfirm) { g_lo.cancelB = RF(bx - S(88), g_lo.execB.Y, S(88), S(BTN_H)); bx -= S(88) + S(10); }
    g_lo.undoB = RF(bx - S(112), g_lo.execB.Y, S(112), S(BTN_H)); bx -= S(112) + S(10);
    g_lo.clearB = RF(bx - S(88), g_lo.execB.Y, S(88), S(BTN_H));
    /* 滚动钳制 */
    float maxScroll = std::max(0.0f, content - g_lo.body.Height);
    if (g_scroll > maxScroll) g_scroll = maxScroll;
    if (g_scroll < 0) g_scroll = 0;
}

/* ==================== 参数区控件 ==================== */

static Rule* SelRule() { return (g_selRule >= 0 && g_selRule < (int)g_rules.size()) ? &g_rules[g_selRule] : NULL; }

static void EdStore() {
    Rule* r = SelRule();
    for (size_t i = 0; i < g_ed.size() && i < g_edBind.size(); i++) {
        const EField& f = g_ed[i];
        if (g_edBind[i] == PE_SENTENCE) {
            if (TrimWs(f.text) != TrimWs(g_sentText)) g_localFail = false;   /* 句子一变，兜底钮收起 */
            g_sentText = f.text;
            continue;
        }   /* 输入条与选中规则无关 */
        if (!r) continue;
        switch (g_edBind[i]) {
            case PE_FIND: r->find = f.text; break;
            case PE_REPL: r->repl = f.text; break;
            case PE_NUMSTART: r->numStart = _wtoi(f.text.c_str()); break;
            case PE_NUMSTEP: r->numStep = std::max(1, _wtoi(f.text.c_str())); break;
            case PE_NUMDIGITS: r->numDigits = std::min(6, std::max(1, _wtoi(f.text.c_str()))); break;
            case PE_NUMSEP: r->numSep = f.text; break;
            case PE_DATEFMT: r->dateFmt = f.text.empty() ? L"yyyyMMdd_HHmm" : f.text; break;
            case PE_DATESEP: r->dateSep = f.text; break;
            case PE_DELA: r->delA = std::max(0, _wtoi(f.text.c_str())); break;
            case PE_DELB: r->delB = std::max(0, _wtoi(f.text.c_str())); break;
            case PE_PRE: r->pre = f.text; break;
            case PE_SUF: r->suf = f.text; break;
            case PE_NEWEXT: r->newExt = f.text; break;
            case PE_SWAPSEP: r->swapSep = f.text; break;
            case PE_SWAPNEW: r->swapNew = f.text; break;
            case PE_KEEPA: r->keepA = std::max(0, _wtoi(f.text.c_str())); break;
            case PE_KEEB: r->keepB = std::max(0, _wtoi(f.text.c_str())); break;
            case PE_PARSEP: r->parSep = f.text; break;
        }
    }
}
static void EdLoad() {
    g_ed.clear(); g_edBind.clear(); g_focusEd = -1;
    Rule* r = SelRule();
    auto add = [&](const std::wstring& t, bool numbers, int bind) {
        EField f;
        f.text = t; f.numbers = numbers;
        f.caret = (int)t.size();
        g_ed.push_back(f);
        g_edBind.push_back(bind);
    };
    switch (r ? r->type : -1) {
        case RT_REPLACE: add(r->find, false, PE_FIND); add(r->repl, false, PE_REPL); break;
        case RT_NUMBER:
            add(std::to_wstring(r->numStart), true, PE_NUMSTART);
            add(std::to_wstring(r->numStep), true, PE_NUMSTEP);
            add(std::to_wstring(r->numDigits), true, PE_NUMDIGITS);
            add(r->numSep, false, PE_NUMSEP);
            break;
        case RT_DATE: add(r->dateFmt, false, PE_DATEFMT); add(r->dateSep, false, PE_DATESEP); break;
        case RT_REMOVE: add(std::to_wstring(r->delA), true, PE_DELA); add(std::to_wstring(r->delB), true, PE_DELB); break;
        case RT_AFFIX: add(r->pre, false, PE_PRE); add(r->suf, false, PE_SUF); break;
        case RT_EXT: add(r->newExt, false, PE_NEWEXT); break;
        case RT_SWAP: add(r->swapSep, false, PE_SWAPSEP); add(r->swapNew, false, PE_SWAPNEW); break;
        case RT_KEEP: add(std::to_wstring(r->keepA), true, PE_KEEPA); add(std::to_wstring(r->keepB), true, PE_KEEB); break;
        case RT_PARENT: add(r->parSep, false, PE_PARSEP); break;
        default: break;   /* 没选中规则: 只剩输入条 */
    }
    /* 一句话输入条恒为最后一个编辑槽 (bind = PE_SENTENCE): 常驻可见, 切规则不丢句子 */
    EField sf;
    sf.text = g_sentText;
    sf.caret = (int)sf.text.size();
    g_ed.push_back(sf);
    g_edBind.push_back(PE_SENTENCE);
}

static std::wstring DDText(const Rule& r, int dd) {
    switch (dd) {
        case DD_SCOPE: return r.scope == 0 ? L"仅文件名" : r.scope == 1 ? L"仅扩展名" : L"文件名 + 扩展名";
        case DD_NUMPOS: return r.numPos == 0 ? L"加在名字开头" : L"加在名字末尾";
        case DD_DATESRC: return r.dateSrc == 0 ? L"文件的修改时间" : r.dateSrc == 1 ? L"文件的创建时间" : L"今天";
        case DD_DATEPOS: return r.datePos == 0 ? L"加在名字开头" : L"加在名字末尾";
        case DD_CASEMODE: return r.caseMode == 0 ? L"全部大写" : r.caseMode == 1 ? L"全部小写"
                          : r.caseMode == 2 ? L"词首字母大写" : L"扩展名小写";
        case DD_DELMODE: return r.delMode == 0 ? L"删除开头 N 个字符" : r.delMode == 1 ? L"删除末尾 N 个字符" : L"从第 N 个起删 M 个";
        case DD_KEEPMODE: return r.keepMode == 0 ? L"保留前 N 个" : r.keepMode == 1 ? L"保留后 N 个" : L"保留第 N 起 M 个";
        case DD_PARPOS: return r.parPos == 0 ? L"加在名字开头" : L"加在名字末尾";
    }
    return L"";
}
static void DDPopupItems(int dd, std::vector<std::wstring>& items) {
    switch (dd) {
        case DD_SCOPE: items = { L"仅文件名", L"仅扩展名", L"文件名 + 扩展名" }; break;
        case DD_NUMPOS: items = { L"加在名字开头", L"加在名字末尾" }; break;
        case DD_DATESRC: items = { L"文件的修改时间", L"文件的创建时间", L"今天" }; break;
        case DD_DATEPOS: items = { L"加在名字开头", L"加在名字末尾" }; break;
        case DD_CASEMODE: items = { L"全部大写", L"全部小写", L"词首字母大写", L"扩展名小写" }; break;
        case DD_DELMODE: items = { L"删除开头 N 个字符", L"删除末尾 N 个字符", L"从第 N 个起删 M 个" }; break;
        case DD_KEEPMODE: items = { L"保留前 N 个", L"保留后 N 个", L"保留第 N 起 M 个" }; break;
        case DD_PARPOS: items = { L"加在名字开头", L"加在名字末尾" }; break;
        case DD_ADDRULE: items.assign(RT_NAME, RT_NAME + RT_COUNT); break;
        case DD_PRESET: items = { L"yyyyMMdd", L"yyyy-MM-dd", L"yyyyMMdd_HHmm", L"yyyy-MM-dd_HH-mm-ss", L"yyyy年M月d日" }; break;
    }
}
/* 弹出菜单行几何 (分隔行更矮): 命中/绘制/开窗三处同源 */
static float PopupRowH(int i) { return (i < (int)g_popup.sep.size() && g_popup.sep[i]) ? S(9) : S(30); }
static float PopupTotalH() {
    float h = S(12);
    for (int i = 0; i < (int)g_popup.items.size(); i++) h += PopupRowH(i);
    return h;
}

/* ==================== 输入框行为 ==================== */

static void MarkPreviewDeferred();
static void FocusNextEdit();
static void EdInsert(HWND hwnd, EField& f, const std::wstring& t);

static int EdXOf(Graphics& g, const EField& f, int index) {
    if (index <= 0) return 0;
    if (index > (int)f.text.size()) index = (int)f.text.size();
    RectF m;
    g.MeasureString(f.text.c_str(), index, F(FT_12), PointF(0, 0), &SF(), &m);
    return (int)m.Width;
}
static int EdCaretFromX(Graphics& g, const EField& f, float x) {
    int lo = 0, hi = (int)f.text.size();
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (EdXOf(g, f, mid) <= x) lo = mid; else hi = mid - 1;
    }
    return lo;
}
static void EdScrollTo(EField& f, float caretX) {
    float view = f.rc.Width - S(16);
    if (view <= 0) return;
    if (caretX - f.scroll > view - S(4)) f.scroll = caretX - view + S(4);
    if (caretX - f.scroll < S(4)) f.scroll = caretX - S(4);
    if (f.scroll < 0) f.scroll = 0;
}

/* ---- IME 组字/候选窗锚定 (宿主 XjsLineEdit 同款三件套, xjs_edit.cpp) ----
 * ① 隐藏 1px 系统 caret 作 TSF 位置源: 微软拼音等 TSF 输入法按系统 caret 定位,
 *    没有 caret = 候选窗落到屏幕默认位 (实测 = 右下角任务栏旁);
 * ② COMPOSITIONFORM/CANDIDATEFORM 坐标 = 焦点窗客户区, 直传不转屏幕 (转了 = 锚到窗外);
 * ③ 组字字体随界面字体。 */
static HWND g_sysCaretWnd = NULL;
static bool SysCaretEnsure(HWND) { return true; }   /* Qt 平台接管 IME 定位，无需隐藏系统 caret */
static void ImeAnchor(HWND) { /* Qt 平台接管 IME 组字窗 */ }

/* ---- 选区/剪贴板/词边界 (EdKey 与右键编辑菜单共用一份; 语义 = 宿主 XjsLineEdit) ---- */
static bool EdHasSel(const EField& f) { return f.sel >= 0 && f.sel != f.caret; }
static void EdCopySel(HWND hwnd, EField& f) {
    if (!EdHasSel(f)) return;
    int a = std::min(f.sel, f.caret), b = std::max(f.sel, f.caret);
    QApplication::clipboard()->setText(QString::fromStdWString(f.text.substr(a, b - a)));
}
static void EdDeleteSel(HWND hwnd, EField& f) {
    if (!EdHasSel(f)) return;
    int a = std::min(f.sel, f.caret), b = std::max(f.sel, f.caret);
    f.text = f.text.substr(0, a) + f.text.substr(b);
    f.caret = a; f.sel = -1;
    EdStore(); MarkPreviewDeferred(); ImeAnchor(hwnd); InvalidateRect(hwnd, NULL, FALSE);
}
static void EdCutSel(HWND hwnd, EField& f) { if (!EdHasSel(f)) return; EdCopySel(hwnd, f); EdDeleteSel(hwnd, f); }
static void EdPasteClip(HWND hwnd, EField& f) {
    const std::wstring t = QApplication::clipboard()->text().toStdWString();
    if (!t.empty()) EdInsert(hwnd, f, t);
}
/* 词字符 = 字母数字/下划线/≥0x80 (含中文, 宿主 XjsEdWordChar 同款) */
static bool EdWordChar(wchar_t c) { return iswalnum(c) || c == L'_' || c >= 0x80; }
static int EdWordLeft(const std::wstring& s, int i) {
    while (i > 0 && !EdWordChar(s[i - 1])) i--;
    while (i > 0 && EdWordChar(s[i - 1])) i--;
    return i;
}
static int EdWordRight(const std::wstring& s, int i) {
    int n = (int)s.size();
    while (i < n && !EdWordChar(s[i])) i++;
    while (i < n && EdWordChar(s[i])) i++;
    return i;
}
static void EdSelectAll(EField& f) { if (!f.text.empty()) { f.sel = 0; f.caret = (int)f.text.size(); } }
static void EdDoubleClick(HWND hwnd, EField& f, float x) {
    if (f.text.empty()) return;
    HDC dc = GetDC(hwnd); Graphics g(dc);
    float lx = x - (f.rc.X + S(8) - f.scroll);
    int i = EdCaretFromX(g, f, std::max(0.0f, lx));
    ReleaseDC(hwnd, dc);
    int a = EdWordLeft(f.text, i), b = EdWordRight(f.text, i);
    if (b > a) { f.sel = a; f.caret = b; ImeAnchor(hwnd); }
}
static void EdInsert(HWND hwnd, EField& f, const std::wstring& t) {
    int a = f.sel >= 0 ? std::min(f.sel, f.caret) : f.caret;
    int b = f.sel >= 0 ? std::max(f.sel, f.caret) : f.caret;
    std::wstring ins = t;
    if (f.numbers) {
        ins.clear();
        for (wchar_t c : t) if (c >= L'0' && c <= L'9') ins += c;
    } else {
        std::wstring clean;
        for (wchar_t c : ins) if (c >= 0x20) clean += c;   /* 控制字符 (换行/制表, 多来自粘贴) 不进规则参数 */
        ins = clean;
    }
    if (ins.empty()) return;
    if (f.text.size() + ins.size() > 1024) return;
    f.text = f.text.substr(0, a) + ins + f.text.substr(b);
    f.caret = a + (int)ins.size();
    f.sel = -1;
    {
        HDC dc = GetDC(hwnd);
        Graphics g(dc);
        EdScrollTo(f, (float)EdXOf(g, f, f.caret));
        ReleaseDC(hwnd, dc);
    }
    EdStore();
    MarkPreviewDeferred();
    ImeAnchor(hwnd);   /* 光标动了: 组字/候选窗锚点跟着走 */
    InvalidateRect(hwnd, NULL, FALSE);
}
static void EdKey(HWND hwnd, EField& f, WPARAM vk, bool ctrl, bool shift) {
    int n = (int)f.text.size();
    if (ctrl && vk == 'A') { EdSelectAll(f); InvalidateRect(hwnd, NULL, FALSE); return; }
    if (ctrl && vk == 'C') { EdCopySel(hwnd, f); return; }
    if (ctrl && vk == 'X') { EdCutSel(hwnd, f); return; }
    if (ctrl && vk == 'V') { EdPasteClip(hwnd, f); return; }
    if (vk == VK_LEFT || vk == VK_RIGHT) {
        int base = (f.sel >= 0 && !shift) ? ((vk == VK_LEFT) ? std::min(f.sel, f.caret) : std::max(f.sel, f.caret)) : f.caret;
        int np = (vk == VK_LEFT) ? std::max(0, base - 1) : std::min(n, base + 1);
        f.caret = np;
        if (!shift) f.sel = -1; else if (f.sel < 0) f.sel = base;
        HDC dc = GetDC(hwnd); Graphics g(dc);
        EdScrollTo(f, (float)EdXOf(g, f, f.caret));
        ReleaseDC(hwnd, dc);
        ImeAnchor(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return;
    }
    if (vk == VK_HOME) { f.caret = 0; if (!shift) f.sel = -1; else if (f.sel < 0) f.sel = n; ImeAnchor(hwnd); InvalidateRect(hwnd, NULL, FALSE); return; }
    if (vk == VK_END)  { f.caret = n; if (!shift) f.sel = -1; else if (f.sel < 0) f.sel = 0; ImeAnchor(hwnd); InvalidateRect(hwnd, NULL, FALSE); return; }
    if (vk == VK_DELETE || vk == VK_BACK) {
        if (f.sel >= 0 && f.sel != f.caret) {
            int a = std::min(f.sel, f.caret), b = std::max(f.sel, f.caret);
            f.text = f.text.substr(0, a) + f.text.substr(b);
            f.caret = a; f.sel = -1;
        } else if (vk == VK_DELETE && f.caret < n) f.text.erase(f.caret, 1);
        else if (vk == VK_BACK && f.caret > 0) { f.text.erase(f.caret - 1, 1); f.caret--; }
        EdStore(); MarkPreviewDeferred(); ImeAnchor(hwnd); InvalidateRect(hwnd, NULL, FALSE);
        return;
    }
    if (vk == VK_TAB) { FocusNextEdit(); return; }
}
static void FocusNextEdit() {
    if (g_ed.empty()) return;
    if (g_focusEd >= 0) EdStore();
    g_focusEd = (g_focusEd + 1) % (int)g_ed.size();
    g_ed[g_focusEd].sel = -1;
    if (g_hwnd) { ImeAnchor(g_hwnd); InvalidateRect(g_hwnd, NULL, FALSE); }
}
/* 预览节流: 打字路径上 250ms 合并一次; 顺带 1.2s 防抖落盘规则链 (打字改动也持久, 崩溃不丢配方) */
static void MarkPreviewDeferred() {
    g_previewDirty = true;
    if (g_hwnd) {
        KillTimer(g_hwnd, 7); SetTimer(g_hwnd, 7, 250, NULL);
        KillTimer(g_hwnd, 8); SetTimer(g_hwnd, 8, 1200, NULL);
    }
}

/* ==================== 参数行模型 ==================== */

struct PRow {
    int kind = 0;             /* 0=edit 1=checkbox 2=dropdown */
    const wchar_t* label = L"";
    int bind = 0;             /* checkbox → CB_*; dropdown → DD_* */
    bool numbers = false;
    const wchar_t* placeholder = L"";
};
static std::vector<PRow> g_prows;

static std::vector<PRow> BuildParamRows(const Rule& r) {
    std::vector<PRow> rows;
    auto ed = [&](const wchar_t* l, bool numbers, const wchar_t* ph) {
        PRow p; p.kind = 0; p.label = l; p.numbers = numbers; p.placeholder = ph;
        rows.push_back(p);
    };
    auto cb = [&](const wchar_t* l, int bind) { PRow p; p.kind = 1; p.label = l; p.bind = bind; rows.push_back(p); };
    auto dd = [&](const wchar_t* l, int bind) { PRow p; p.kind = 2; p.label = l; p.bind = bind; rows.push_back(p); };
    switch (r.type) {
        case RT_REPLACE:
            ed(L"查找内容", false, L"要被替换的文字");
            ed(L"替换为", false, L"留空 = 删除查找内容");
            cb(L"正则模式 ($1..$9)", CB_REGEX);
            cb(L"区分大小写", CB_CASE);
            dd(L"作用范围", DD_SCOPE);
            break;
        case RT_NUMBER:
            dd(L"序号位置", DD_NUMPOS);
            ed(L"起始", true, L"1");
            ed(L"步长", true, L"1");
            ed(L"位数 (补零)", true, L"2");
            ed(L"分隔符", false, L"_");
            cb(L"每个文件夹单独编号", CB_PERDIR);
            break;
        case RT_DATE:
            dd(L"时间来源", DD_DATESRC);
            ed(L"格式", false, L"yyyyMMdd_HHmm");
            dd(L"日期位置", DD_DATEPOS);
            ed(L"分隔符", false, L"_");
            break;
        case RT_CASE: dd(L"转换方式", DD_CASEMODE); break;
        case RT_REMOVE:
            dd(L"删除方式", DD_DELMODE);
            ed(L"N", true, L"3");
            ed(L"M", true, L"2");
            break;
        case RT_AFFIX:
            ed(L"前缀", false, L"加在名字开头");
            ed(L"后缀", false, L"加在名字末尾");
            break;
        case RT_EXT: ed(L"新扩展名", false, L"如 jpg (留空 = 不改)"); break;
        case RT_SWAP:
            ed(L"分隔符", false, L"如 -");
            ed(L"换成", false, L"留空 = 直接去掉分隔符");
            break;
        case RT_KEEP:
            dd(L"保留方式", DD_KEEPMODE);
            ed(L"N", true, L"3");
            ed(L"M", true, L"2");
            break;
        case RT_PARENT:
            dd(L"位置", DD_PARPOS);
            ed(L"分隔符", false, L"_");
            break;
    }
    return rows;
}

/* ==================== 绘制 ==================== */

static RectF RuleXRect(int i);        /* 规则行尾删除钮/确认 pill (定义在命中段) */
static RectF RuleConfirmRect(int i);

static void DrawEditField(Graphics& g, EField& f, int slot, const wchar_t* placeholder) {
    bool focus = slot == g_focusEd;
    FillRR(g, f.rc, GC(g_sk.bg2), S(6));
    StrokeRR(g, f.rc, GC(focus ? g_sk.accent : Mix(g_sk.border, g_sk.bg2, 0.4)), S(6), S(focus ? 1.4f : 1.0f));
    RectF clip(f.rc.X + S(2), f.rc.Y + S(2), f.rc.Width - S(4), f.rc.Height - S(4));
    Gdiplus::Region oldClip;
    g.GetClip(&oldClip);
    g.SetClip(clip, CombineModeIntersect);
    float tx = f.rc.X + S(8) - f.scroll, ty = f.rc.Y + (f.rc.Height - S(17)) / 2;
    if (f.text.empty() && !focus && placeholder && *placeholder) {
        DrawText1(g, placeholder, RF(f.rc.X + S(8), ty, f.rc.Width - S(16), S(18)), GC(Mix(g_sk.dim, g_sk.bg2, 0.35)), F(FT_12));
    } else {
        if (f.sel >= 0 && f.sel != f.caret) {
            int a = std::min(f.sel, f.caret), b = std::max(f.sel, f.caret);
            float x1 = (float)EdXOf(g, f, a), x2 = (float)EdXOf(g, f, b);
            SolidBrush sb(GC(g_sk.accent, 90));
            g.FillRectangle(&sb, tx + x1, ty, std::max(S(2), x2 - x1), S(17));
        }
        SolidBrush tb(GC(g_sk.text));
        g.DrawString(f.text.c_str(), (INT)f.text.size(), F(FT_12), PointF(tx, ty - S(1)), &SF(), &tb);
        if (focus && g_caretOn) {
            float cx = tx + EdXOf(g, f, f.caret);
            SolidBrush cb(GC(g_sk.text));
            g.FillRectangle(&cb, cx, ty + S(1), std::max(1.0f, S(1.2f)), S(15));
        }
    }
    g.SetClip(&oldClip, CombineModeReplace);
}

static void DrawParams(Graphics& g) {
    SolidBrush pl(GC(Mix(g_sk.bg1, g_sk.panel, 0.55)));
    g.FillRectangle(&pl, g_lo.rules);
    /* 规则栏头 */
    DrawText1(g, L"规则链", g_lo.ruleHdr, GC(g_sk.text), F(FT_12B));
    DrawText1(g, L"按从上到下的顺序生效", RF(g_lo.ruleHdr.X, g_lo.ruleHdr.Y + S(20), g_lo.ruleHdr.Width, S(16)), GC(Mix(g_sk.dim, g_sk.bg1, 0.2)), F(FT_11));
    /* 规则行 (裁到列表视口: 滚出的行不画也不残留) */
    {
        Gdiplus::Region oldClip;
        g.GetClip(&oldClip);
        g.SetClip(g_lo.ruleList, CombineModeIntersect);
        for (size_t i = 0; i < g_rules.size() && i < g_lo.ruleRows.size(); i++) {
        const Rule& r = g_rules[i];
        const RectF& rr = g_lo.ruleRows[i];
        bool sel = (int)i == g_selRule;
        bool hot = g_hot == ID_RULE_BASE + (int)i;
        COLORREF bgc = sel ? Mix(g_sk.accent, g_sk.bg1, 0.86) : Mix(g_sk.panel, g_sk.bg1, 0.45);
        if (hot && !sel) bgc = Mix(g_sk.panel, g_sk.bg1, 0.7);
        FillRR(g, rr, GC(bgc), S(7));
        if (sel) { SolidBrush ab(GC(g_sk.accent)); g.FillRectangle(&ab, rr.X, rr.Y + S(7), S(3), rr.Height - S(14)); }
        DrawCheckbox(g, g_lo.ruleChks[i], r.enabled, hot);
        RectF tr = rr; tr.X = g_lo.ruleChks[i].X + S(24); tr.Width = rr.X + rr.Width - tr.X - S(32); tr.Height = S(16);
        Color tc = r.enabled ? GC(g_sk.text) : GC(Mix(g_sk.dim, g_sk.bg1, 0.3));
        DrawText1(g, RT_NAME[r.type], RF(tr.X, rr.Y + S(7), tr.Width, S(16)), tc, F(FT_12));
        RectF sr = rr; sr.X = tr.X; sr.Y = rr.Y + S(24); sr.Height = S(14); sr.Width = tr.Width;
        std::wstring hint;
        switch (r.type) {
            case RT_REPLACE: hint = L"\"" + r.find + L"\" → \"" + r.repl + L"\"" + (r.regex ? L"  ·正则" : L""); break;
            case RT_NUMBER: { wchar_t b[96]; swprintf_s(b, L"起始 %d · 步长 %d · %d 位", r.numStart, r.numStep, r.numDigits); hint = b; break; }
            case RT_DATE: hint = r.dateFmt; break;
            case RT_CASE: hint = DDText(r, DD_CASEMODE); break;
            case RT_REMOVE: hint = DDText(r, DD_DELMODE); break;
            case RT_AFFIX: hint = r.pre + L"…" + r.suf; break;
            case RT_EXT: hint = r.newExt.empty() ? L"(不改)" : L"." + r.newExt; break;
            case RT_SWAP: hint = L"以「" + r.swapSep + L"」交换" + (r.swapNew.empty() ? L"" : L" →「" + r.swapNew + L"」"); break;
            case RT_KEEP: {
                wchar_t b[96];
                if (r.keepMode == 0) swprintf_s(b, L"保留前 %d 个", r.keepA);
                else if (r.keepMode == 1) swprintf_s(b, L"保留后 %d 个", r.keepA);
                else swprintf_s(b, L"保留第 %d 起 %d 个", r.keepA, r.keepB);
                hint = b;
                break;
            }
            case RT_PARENT: hint = (r.parPos == 0 ? L"文件夹名加在开头" : L"文件夹名加在末尾") + (r.parSep.empty() ? L"" : L" · 分隔「" + r.parSep + L"」"); break;
        }
        DrawText1(g, hint, sr, GC(Mix(g_sk.dim, g_sk.bg1, 0.15)), F(FT_11));
        /* 行尾 ✕ (删除入口, 淡红常驻/悬停全红); 二次确认态 = 整颗「确认删除」红 pill */
        if (g_delArmRow == (int)i) {
            RectF pr2 = RuleConfirmRect((int)i);
            FillRR(g, pr2, GC(C_DANGER), S(6));
            DrawText1(g, L"确认删除", RF(pr2.X, pr2.Y + (pr2.Height - S(15)) / 2, pr2.Width, S(15)), GC(RGB(255, 255, 255)), F(FT_11), true);
        } else {
            RectF xr = RuleXRect((int)i);
            bool hotX = g_hot == ID_RULEDEL_BASE + (int)i;
            Pen xp(GC(C_DANGER, hotX ? 255 : 120), S(1.3f));
            g.DrawLine(&xp, xr.X + S(4.5f), xr.Y + S(4.5f), xr.X + xr.Width - S(4.5f), xr.Y + xr.Height - S(4.5f));
            g.DrawLine(&xp, xr.X + xr.Width - S(4.5f), xr.Y + S(4.5f), xr.X + S(4.5f), xr.Y + xr.Height - S(4.5f));
        }
    }
        g.SetClip(&oldClip, CombineModeReplace);
    }
    /* 添加规则 / 智能生成 (同一底行两颗钮, 样式同族; 智能生成 = 按文件名自动推断查找替换) */
    bool addHot = g_hot == ID_ADDRULE;
    FillRR(g, g_lo.addBtn, GC(addHot ? Mix(g_sk.accent, g_sk.bg1, 0.7) : Mix(g_sk.panel, g_sk.bg1, 0.6)), S(7));
    StrokeRR(g, g_lo.addBtn, GC(Mix(g_sk.border, g_sk.bg1, 0.5)), S(7));
    DrawText1(g, L"＋ 添加规则", RF(g_lo.addBtn.X, g_lo.addBtn.Y + (g_lo.addBtn.Height - S(17)) / 2, g_lo.addBtn.Width, S(17)), GC(g_sk.text), F(FT_12), true);
    bool genOn = GenBtnEnabled();
    bool genHot = genOn && g_hot == ID_GENRULE;
    FillRR(g, g_lo.genBtn, GC(genHot ? Mix(g_sk.accent, g_sk.bg1, 0.7) : Mix(g_sk.panel, g_sk.bg1, 0.6)), S(7));
    StrokeRR(g, g_lo.genBtn, GC(Mix(g_sk.border, g_sk.bg1, genOn ? 0.5f : 0.72f)), S(7));
    DrawText1(g, L"智能生成", RF(g_lo.genBtn.X, g_lo.genBtn.Y + (g_lo.genBtn.Height - S(17)) / 2, g_lo.genBtn.Width, S(17)),
              GC(genOn ? g_sk.text : Mix(g_sk.dim, g_sk.bg1, 0.45f)), F(FT_12), true);
    /* 一句话输入条 (常驻): 同 EField 画法 (焦点/选区/光标/占位一条路); 「解析」钮灰态 = ParseBtnEnabled */
    if (!g_ed.empty() && !g_edBind.empty() && g_edBind.back() == PE_SENTENCE) {
        g_ed.back().rc = g_lo.sentEd;
        DrawEditField(g, g_ed.back(), (int)g_ed.size() - 1, L"用一句话描述怎么改，回车解析");
    }
    {
        bool on = ParseBtnEnabled();
        bool hot = on && g_hot == ID_PARSE;
        FillRR(g, g_lo.sentBtn, GC(hot ? Mix(g_sk.accent, g_sk.bg1, 0.35) : Mix(g_sk.panel, g_sk.bg1, on ? 0.6f : 0.72f)), S(7));
        StrokeRR(g, g_lo.sentBtn, GC(Mix(g_sk.border, g_sk.bg1, on ? 0.5f : 0.72f)), S(7));
        DrawText1(g, g_parseBusy ? L"解析中…" : L"解析",
                  RF(g_lo.sentBtn.X, g_lo.sentBtn.Y + (g_lo.sentBtn.Height - S(17)) / 2, g_lo.sentBtn.Width, S(17)),
                  GC(on ? g_sk.text : Mix(g_sk.dim, g_sk.bg1, 0.45f)), F(FT_12), true);
    }
    /* 「让 AI 试试」: 仅在本地解析失败后可见（一个函数判可见性） */
    if (FallbackVisible()) {
        bool hotF = g_hot == ID_FALLBACK;
        FillRR(g, g_lo.sentFall, GC(hotF ? Mix(g_sk.accent, g_sk.bg1, 0.7) : Mix(g_sk.panel, g_sk.bg1, 0.66)), S(7));
        StrokeRR(g, g_lo.sentFall, GC(Mix(g_sk.border, g_sk.bg1, 0.55)), S(7));
        DrawText1(g, L"让 AI 试试",
                  RF(g_lo.sentFall.X, g_lo.sentFall.Y + (g_lo.sentFall.Height - S(17)) / 2, g_lo.sentFall.Width, S(17)),
                  GC(g_sk.dim), F(FT_12), true);
    }
    /* 参数区标题 */
    Rule* r = SelRule();
    if (!r) {
        /* 空态卡: 居中引导, 没有任何规则时带快捷添加片 */
        const RectF& c = g_lo.heroCard;
        FillRR(g, c, GC(g_sk.bg2, 150), S(12));
        StrokeRR(g, c, GC(Mix(g_sk.border, g_sk.bg1, 0.6f)), S(12));
        RectF circ = RF(c.X + c.Width / 2 - S(26), c.Y + S(20), S(52), S(52));
        FillRR(g, circ, GC(g_sk.accent, 30), S(26));
        {
            float mx = circ.X + circ.Width / 2, my = circ.Y + circ.Height / 2;
            Pen pp(GC(g_sk.accent, 210), S(2.6f));
            pp.SetStartCap(LineCapRound); pp.SetEndCap(LineCapRound);
            g.DrawLine(&pp, mx - S(9), my, mx + S(9), my);
            g.DrawLine(&pp, mx, my - S(9), mx, my + S(9));
        }
        bool noRules = g_rules.empty();
        DrawText1(g, noRules ? L"还没添加规则" : L"从左侧选择一条规则",
                  RF(c.X, c.Y + S(82), c.Width, S(22)), GC(g_sk.text), F(FT_13B), true);
        DrawText1(g, noRules ? L"加一条规则, 下面的预览会立刻显示每个文件会变成什么" : L"选中后这里显示它的参数",
                  RF(c.X, c.Y + S(108), c.Width, S(18)), GC(g_sk.dim), F(FT_12), true);
        if (noRules) {
            const wchar_t* labs[4] = { L"查找替换", L"加序号", L"插入日期", L"更多类型…" };
            for (int i = 0; i < 4; i++) {
                const RectF& cr = g_lo.heroChips[i];
                if (cr.Width <= 0) continue;
                bool hot = g_hot == ID_QUICK_BASE + i;
                FillRR(g, cr, hot ? GC(Mix(g_sk.accent, g_sk.bg1, 0.35f)) : GC(g_sk.accent, 36), S(15));
                DrawText1(g, labs[i], RF(cr.X, cr.Y + (cr.Height - S(17)) / 2, cr.Width, S(17)),
                          GC(hot ? RGB(245, 246, 250) : g_sk.accent), F(FT_12), true);
            }
        }
        if (!g_genInfo.empty())   /* 没有参数行可依附时, 智能生成的提示落在参数区底部 */
            DrawText1(g, g_genInfo, RF(g_lo.params.X + S(PAD), g_lo.params.Y + g_lo.params.Height - S(24),
                                       g_lo.params.Width - S(PAD) * 2, S(17)),
                      GC(Mix(C_OK, g_sk.dim, 0.25)), F(FT_11));
        return;
    }
    float tx = g_lo.params.X + S(PAD);
    DrawText1(g, RT_NAME[r->type], RF(tx, g_lo.params.Y + S(14), 300, S(20)), GC(g_sk.text), F(FT_13B));
    DrawText1(g, RT_DESC[r->type], RF(tx, g_lo.params.Y + S(36), g_lo.params.Width - S(PAD) * 2 - S(180), S(17)), GC(g_sk.dim), F(FT_11));
    /* 上移/下移/删除 */
    struct Bt { RectF rc; int id; const wchar_t* t; };
    Bt bs[3] = { { g_lo.upB, ID_UP, L"上移" }, { g_lo.downB, ID_DOWN, L"下移" }, { g_lo.delB, ID_DELRULE, L"删除" } };
    for (auto& b : bs) {
        bool hot = g_hot == b.id;
        bool danger = b.id == ID_DELRULE;
        if (hot) FillRR(g, b.rc, GC(danger ? Mix(C_DANGER, g_sk.bg1, 0.85) : Mix(g_sk.panel, g_sk.bg1, 0.4)), S(6));
        StrokeRR(g, b.rc, GC(Mix(danger ? C_DANGER : g_sk.border, g_sk.bg1, hot ? 0.2f : 0.5f)), S(6));
        DrawText1(g, b.t, RF(b.rc.X, b.rc.Y + (b.rc.Height - S(16)) / 2, b.rc.Width, S(16)), danger ? GC(C_DANGER) : GC(g_sk.dim), F(FT_11), true);
    }
    /* 参数行 */
    g_prows = BuildParamRows(*r);
    float y = g_lo.params.Y + S(PH_HDR);
    int slot = 0;
    float ctlX = tx + S(LBL_W);
    float ctlW = g_lo.params.X + g_lo.params.Width - S(PAD) - ctlX;
    for (auto& row : g_prows) {
        if (row.kind != 1)
            DrawText1(g, row.label, RF(tx, y + (S(PARAM_ROW) - S(17)) / 2, S(LBL_W) - S(10), S(17)), GC(Mix(g_sk.text, g_sk.dim, 0.35)), F(FT_12));
        RectF cr = RF(ctlX, y + (S(PARAM_ROW) - S(FIELD_H)) / 2, ctlW, S(FIELD_H));
        if (row.kind == 0) {
            if (slot < (int)g_ed.size()) {
                g_ed[slot].rc = cr;
                DrawEditField(g, g_ed[slot], slot, row.placeholder);
                if (g_edBind.size() > (size_t)slot && g_edBind[slot] == PE_DATEFMT) {
                    RectF pb = RF(cr.X + cr.Width - S(30), cr.Y + S(3), S(26), cr.Height - S(6));
                    bool hot = g_hot == DD_PRESET;
                    FillRR(g, pb, GC(hot ? Mix(g_sk.panel, g_sk.bg2, 0.4) : g_sk.bg2), S(4));
                    SolidBrush ab(GC(g_sk.dim));
                    PointF pts[3] = { PointF(pb.X + S(8), pb.Y + pb.Height / 2 - S(2)), PointF(pb.X + S(18), pb.Y + pb.Height / 2 - S(2)), PointF(pb.X + S(13), pb.Y + pb.Height / 2 + S(3)) };
                    g.FillPolygon(&ab, pts, 3);
                }
            }
            slot++;
        } else if (row.kind == 1) {
            bool v = row.bind == CB_REGEX ? r->regex : row.bind == CB_CASE ? r->cs : r->perDir;
            RectF box = RF(cr.X, cr.Y + (cr.Height - S(15)) / 2, S(15), S(15));
            bool hot = g_hot == row.bind;
            DrawCheckbox(g, box, v, hot);
            DrawText1(g, row.label, RF(box.X + S(24), box.Y - S(1), ctlW - S(24), S(17)), GC(g_sk.text), F(FT_12));
        } else if (row.kind == 2) {
            bool hot = g_hot == row.bind;
            FillRR(g, cr, GC(g_sk.bg2), S(6));
            StrokeRR(g, cr, GC(Mix(g_sk.border, g_sk.bg2, hot ? 0.15f : 0.4f)), S(6));
            DrawText1(g, DDText(*r, row.bind), RF(cr.X + S(10), cr.Y + (cr.Height - S(17)) / 2, cr.Width - S(38), S(17)), GC(g_sk.text), F(FT_12));
            SolidBrush ab(GC(g_sk.dim));
            float cx = cr.X + cr.Width - S(20), cy = cr.Y + cr.Height / 2;
            PointF pts[3] = { PointF(cx - S(5), cy - S(2)), PointF(cx + S(5), cy - S(2)), PointF(cx, cy + S(3)) };
            g.FillPolygon(&ab, pts, 3);
        }
        y += S(PARAM_ROW);
    }
    /* 正则错误提示 (编译结果缓存在 g_ruleBad, 不逐帧重编); 无误时让位给智能生成的信息级提示 */
    if (g_selRule < (int)g_ruleBad.size() && g_ruleBad[g_selRule]) {
        DrawText1(g, L"正则表达式无效, 这条规则会被跳过", RF(tx, y, ctlW, S(17)), GC(C_DANGER), F(FT_11));
    } else if (!g_genInfo.empty()) {
        DrawText1(g, g_genInfo, RF(tx, y, ctlW, S(17)), GC(Mix(C_OK, g_sk.dim, 0.25)), F(FT_11));
    }
}

static Color StatusColor(int st) {
    switch (st) {
        case ST_WILL: return GC(g_sk.accent);
        case ST_SAME: return GC(Mix(g_sk.dim, g_sk.bg2, 0.2));
        case ST_CONFLICT: return GC(C_WARN);
        case ST_INVALID: case ST_FAIL: return GC(C_DANGER);
        case ST_MISSING: return GC(Mix(g_sk.dim, g_sk.bg2, 0.1));
        case ST_DONE: return GC(C_OK);
    }
    return GC(g_sk.dim);
}
static const wchar_t* StatusText(int st) {
    switch (st) {
        case ST_WILL: return L"将改名";
        case ST_SAME: return L"无变化";
        case ST_CONFLICT: return L"冲突";
        case ST_INVALID: return L"非法";
        case ST_MISSING: return L"不存在";
        case ST_DONE: return L"已改名";
        case ST_FAIL: return L"失败";
    }
    return L"";
}

static void DrawTable(Graphics& g) {
    {   /* 行区铺一层面板底色: 空余部分是"面"不是裸白 */
        SolidBrush bt(GC(g_sk.panel, 44));
        g.FillRectangle(&bt, g_lo.body);
    }
    FillRR(g, g_lo.tblHdr, GC(Mix(g_sk.bg1, g_sk.panel, 0.35)), 0);
    bool all = !g_items.empty();
    for (auto& it : g_items) if (!it.include) { all = false; break; }
    RectF cb = RF(g_lo.colChk.X, g_lo.tblHdr.Y + (S(THDR_H) - S(15)) / 2, S(15), S(15));
    DrawCheckbox(g, cb, all, g_hot == ID_HDRCHK);
    float hy = g_lo.tblHdr.Y + (S(THDR_H) - S(17)) / 2;
    DrawText1(g, L"原名", RF(g_lo.colOld.X, hy, g_lo.colOld.Width, S(17)), GC(g_sk.dim), F(FT_12));
    DrawText1(g, L"新名", RF(g_lo.colNew.X, hy, g_lo.colNew.Width, S(17)), GC(g_sk.dim), F(FT_12));
    DrawText1(g, L"状态", RF(g_lo.colSt.X, hy, g_lo.colSt.Width, S(17)), GC(g_sk.dim), F(FT_12));
    Pen ln(GC(Mix(g_sk.border, g_sk.bg1, 0.75)), 1);
    g.DrawLine(&ln, g_lo.body.X, g_lo.tblHdr.Y + g_lo.tblHdr.Height, g_lo.body.X + g_lo.body.Width, g_lo.tblHdr.Y + g_lo.tblHdr.Height);
    if (g_items.empty()) {
        DrawText1(g, L"还没有文件 — 多选按 F2、右键「批量重命名…」, 或把文件拖进这个窗口",
                  RF(g_lo.body.X, g_lo.body.Y + g_lo.body.Height / 2 - S(10), g_lo.body.Width, S(20)), GC(Mix(g_sk.dim, g_sk.bg2, 0.25)), F(FT_12), true);
    }
    int first = (int)(g_scroll / S(ROW_H));
    float y0 = g_lo.body.Y + first * S(ROW_H) - g_scroll;
    {   /* 行区整体裁剪: 半行滚出的部分不许压进表头带/底栏 (曾无裁剪, 首行叠画进表头) */
        Gdiplus::Region oldClip;
        g.GetClip(&oldClip);
        g.SetClip(g_lo.body, CombineModeIntersect);
        for (int i = first; i < (int)g_items.size(); i++) {
            RectF rr = RF(g_lo.body.X, y0 + (i - first) * S(ROW_H), g_lo.body.Width, S(ROW_H));
            if (rr.Y + rr.Height < g_lo.body.Y) continue;
            if (rr.Y > g_lo.body.Y + g_lo.body.Height) break;
            Item& it = g_items[i];
            bool hotRow = g_hotRow == i;
            if (hotRow) { SolidBrush hb(GC(Mix(g_sk.panel, g_sk.bg1, 0.7))); g.FillRectangle(&hb, rr); }
            RectF rb = RF(g_lo.colChk.X, rr.Y + (S(ROW_H) - S(15)) / 2, S(15), S(15));
            DrawCheckbox(g, rb, it.include, hotRow);
            std::wstring leaf = LeafOf(it.path);
            float ty = rr.Y + (S(ROW_H) - S(17)) / 2;
            Color oldC = (it.status == ST_DONE || it.status == ST_SAME) ? GC(Mix(g_sk.dim, g_sk.bg2, 0.15)) : GC(g_sk.text);
            DrawText1(g, leaf, RF(g_lo.colOld.X, ty, g_lo.colOld.Width - S(8), S(17)), oldC, F(FT_12));
            DrawText1(g, L"→", RF(g_lo.colOld.X + g_lo.colOld.Width, ty, S(ARW_W), S(17)), GC(g_sk.dim, 150), F(FT_12), true);
            Color newC = StatusColor(it.status);
            if (it.status == ST_WILL) newC = GC(Mix(g_sk.accent, g_sk.text, 0.35));
            DrawText1(g, it.target, RF(g_lo.colNew.X, ty, g_lo.colNew.Width - S(8), S(17)), newC, F(FT_12));
            RectF chip = RF(g_lo.colSt.X, rr.Y + (S(ROW_H) - S(18)) / 2, S(52), S(18));
            Color cc = StatusColor(it.status);
            FillRR(g, chip, Color(38, cc.GetR(), cc.GetG(), cc.GetB()), S(9));
            DrawText1(g, StatusText(it.status), chip, Color(255, cc.GetR(), cc.GetG(), cc.GetB()), F(FT_11), true);
            if (!it.note.empty()) {
                float nx = chip.X + S(56);
                DrawText1(g, it.note, RF(nx, ty, g_lo.colSt.X + g_lo.colSt.Width - nx - S(6), S(17)), Color(210, cc.GetR(), cc.GetG(), cc.GetB()), F(FT_11));
            }
            if (hotRow && !g_running.load()) {
                RectF xb = RF(g_lo.body.X + g_lo.body.Width - S(26), rr.Y + (S(ROW_H) - S(16)) / 2, S(16), S(16));
                Color xc = (g_hotRowX == 1) ? GC(C_DANGER) : GC(g_sk.dim);
                Pen xp(xc, S(1.4f));
                g.DrawLine(&xp, xb.X + S(4), xb.Y + S(4), xb.X + S(12), xb.Y + S(12));
                g.DrawLine(&xp, xb.X + S(12), xb.Y + S(4), xb.X + S(4), xb.Y + S(12));
            }
        }
        g.SetClip(&oldClip, CombineModeReplace);
    }
    if (g_lo.sbThumb.Width > 0) {
        FillRR(g, g_lo.sbTrack, GC(g_sk.bg2, 120), S(2));
        bool hotSb = g_hot == ID_SB || g_sbDrag;
        FillRR(g, g_lo.sbThumb, GC(hotSb ? g_sk.border : Mix(g_sk.border, g_sk.bg1, 0.25)), S(2));
    }
}

static void DrawButton(Graphics& g, const RectF& r, int id, const std::wstring& text, int style, bool enabled) {
    /* style: 0=次要 1=主要(accent) 2=危险 */
    bool hot = g_hot == id && enabled;
    if (style == 1) {
        FillRR(g, r, GC(enabled ? (hot ? Mix(g_sk.accent, g_sk.bg1, 0.2f) : g_sk.accent) : Mix(g_sk.panel, g_sk.bg1, 0.6)), S(7));
        StrokeRR(g, r, GC(Mix(g_sk.border, g_sk.bg1, enabled ? 0.85f : 0.55f)), S(7));   /* 浅色皮肤下禁用态也有轮廓可循 */
        DrawText1(g, text, RF(r.X, r.Y + (r.Height - S(17)) / 2, r.Width, S(17)), GC(enabled ? RGB(245, 246, 250) : Mix(g_sk.dim, g_sk.bg1, 0.35)), F(FT_12B), true);
    } else if (style == 2) {
        StrokeRR(g, r, GC(enabled ? C_DANGER : Mix(C_DANGER, g_sk.bg1, 0.6)), S(7));
        if (hot) FillRR(g, r, GC(C_DANGER), S(7));
        DrawText1(g, text, RF(r.X, r.Y + (r.Height - S(17)) / 2, r.Width, S(17)),
                  GC(hot && enabled ? RGB(255, 255, 255) : (enabled ? C_DANGER : Mix(C_DANGER, g_sk.bg1, 0.6))), F(FT_12B), true);
    } else {
        if (hot) FillRR(g, r, GC(Mix(g_sk.panel, g_sk.bg1, 0.5)), S(7));
        StrokeRR(g, r, GC(Mix(g_sk.border, g_sk.bg1, hot ? 0.3f : 0.55f)), S(7));
        DrawText1(g, text, RF(r.X, r.Y + (r.Height - S(17)) / 2, r.Width, S(17)), GC(enabled ? g_sk.text : Mix(g_sk.dim, g_sk.bg1, 0.4)), F(FT_12), true);
    }
}

static void DrawFooter(Graphics& g) {
    Pen ln(GC(Mix(g_sk.border, g_sk.bg1, 0.75)), 1);
    g.DrawLine(&ln, 0.0f, g_lo.footer.Y, g_lo.footer.X + g_lo.footer.Width, g_lo.footer.Y);
    int nWill = 0, nBad = 0, nSame = 0, nDone = 0, nFail = 0, nAll = (int)g_items.size();
    for (auto& it : g_items) {
        if (it.status == ST_WILL) nWill++;
        else if (it.status == ST_CONFLICT || it.status == ST_INVALID) nBad++;
        else if (it.status == ST_SAME) nSame++;
        else if (it.status == ST_DONE) nDone++;
        else if (it.status == ST_FAIL) nFail++;
    }
    wchar_t st[256];
    if (g_running.load()) {
        swprintf_s(st, L"正在执行… %d / %d", nDone + nFail, nWill + nDone + nFail);
    } else if (nDone + nFail > 0 && nWill == 0) {
        swprintf_s(st, L"完成: 成功 %d · 失败 %d", nDone, nFail);
    } else {
        swprintf_s(st, L"%d 个文件 · %d 将改名 · %d 冲突/非法 · %d 无变化", nAll, nWill, nBad, nSame);
    }
    std::wstring sts = st;
    if (g_chainErr && !g_chainErrText.empty()) sts += L"   ·   " + g_chainErrText;
    float sw = std::max(S(200), g_lo.footer.Width - S(520));
    DrawText1(g, sts, RF(S(PAD), g_lo.footer.Y + (S(FT_H) - S(17)) / 2, sw, S(17)), g_chainErr ? GC(C_WARN) : GC(g_sk.dim), F(FT_12));
    bool running = g_running.load();
    DrawButton(g, g_lo.undoB, ID_UNDO, L"撤销上次", 0, JournalUndoable() && !running);
    DrawButton(g, g_lo.clearB, ID_CLEAR, L"清空列表", 0, !g_items.empty() && !running);
    if (g_armConfirm) {
        DrawButton(g, g_lo.execB, ID_EXEC, L"确认执行", 2, nWill > 0 && !running);
        DrawButton(g, g_lo.cancelB, ID_CANCELEXEC, L"取消", 0, true);
    } else {
        std::wstring t = running ? L"执行中…" : L"执行";
        if (!running && nWill > 0) t += L" (" + std::to_wstring(nWill) + L")";
        DrawButton(g, g_lo.execB, ID_EXEC, t, 1, nWill > 0 && !running);
    }
}

static void DrawTitlebar(Graphics& g) {
    Pen ln(GC(Mix(g_sk.border, g_sk.bg1, 0.78f)), 1);
    g.DrawLine(&ln, 0.0f, g_lo.tb.Height, g_lo.tb.Width, g_lo.tb.Height);
    /* 图标由 DrawFrame 画在屏幕 DC 上 (GDI 写 PARGB 内存位图不带 alpha, 会被 DrawImage 当透明吞掉) */
    DrawText1(g, L"批量重命名", RF(S(40), S(12), 200, S(20)), GC(g_sk.text), F(FT_13B));
    int n = (int)g_items.size();
    if (n > 0) DrawText1(g, L"· " + std::to_wstring(n) + L" 个文件", RF(S(150), S(14), 160, S(18)), GC(g_sk.dim), F(FT_12));
    /* 窗控图标 = 宿主 12×12 viewBox SVG 逐点还原 (描边 1.5u; 关闭悬停 = 红底白图标, 其余悬停 = 行悬停底) */
    struct TB { RectF rc; int id; };
    TB tbs[3] = { { g_lo.minB, ID_MIN }, { g_lo.maxB, ID_MAX }, { g_lo.closeB, ID_CLOSE } };
    for (auto& b : tbs) {
        bool hov = g_hot == b.id;
        if (hov) FillRR(g, b.rc, GC(b.id == ID_CLOSE ? C_DANGER : Mix(g_sk.panel, g_sk.bg1, 0.4)), S(6));
        Color ic = (b.id == ID_CLOSE && hov) ? GC(RGB(255, 255, 255)) : GC(g_sk.dim);
        Pen pen(ic, S(1.5f));
        float cx = b.rc.X + b.rc.Width / 2, cy = b.rc.Y + b.rc.Height / 2;
        auto PX = [&](float v) { return cx + (v - 6.0f) * S(1.0f); };
        auto PY = [&](float v) { return cy + (v - 6.0f) * S(1.0f); };
        auto Ln = [&](float x1, float y1, float x2, float y2) { g.DrawLine(&pen, PX(x1), PY(y1), PX(x2), PY(y2)); };
        if (b.id == ID_MIN) {
            Ln(2.5f, 6.0f, 9.5f, 6.0f);                       /* M2.5 6h7 */
        } else if (b.id == ID_MAX) {
            if (IsZoomed(g_hwnd)) {
                /* 还原: 前框完整 + 后框只留上/右两条边 (宿主 maximized 态同款) */
                StrokeRR(g, RF(PX(2.5f), PY(4.0f), PX(8.0f) - PX(2.5f), PY(9.5f) - PY(4.0f)), ic, S(1.0f), S(1.5f));
                Ln(4.5f, 4.0f, 4.5f, 2.5f);
                Ln(4.5f, 2.5f, 10.0f, 2.5f);
                Ln(10.0f, 2.5f, 10.0f, 8.0f);
                Ln(10.0f, 8.0f, 8.0f, 8.0f);
            } else {
                StrokeRR(g, RF(PX(2.5f), PY(2.5f), PX(9.5f) - PX(2.5f), PY(9.5f) - PY(2.5f)), ic, S(1.0f), S(1.5f));
            }
        } else {
            Ln(3.0f, 3.0f, 9.0f, 9.0f);                       /* M3 3l6 6 */
            Ln(9.0f, 3.0f, 3.0f, 9.0f);                       /* M9 3 3 9 */
        }
    }
}

static void DrawPopup(Graphics& g) {
    if (!g_popup.open) return;
    SolidBrush sh(Color(70, 0, 0, 0));
    g.FillRectangle(&sh, RectF(g_popup.rc.X + S(3), g_popup.rc.Y + S(4), g_popup.rc.Width, g_popup.rc.Height));
    FillRR(g, g_popup.rc, GC(Mix(g_sk.panel, g_sk.bg1, 0.3)), S(8));
    StrokeRR(g, g_popup.rc, GC(Mix(g_sk.border, g_sk.bg1, 0.35)), S(8));
    float iy = g_popup.rc.Y + S(6);
    for (int i = 0; i < (int)g_popup.items.size(); i++) {
        float rh = PopupRowH(i);
        if (i < (int)g_popup.sep.size() && g_popup.sep[i]) {
            Pen pl(GC(Mix(g_sk.border, g_sk.bg1, 0.6f)), 1);
            g.DrawLine(&pl, g_popup.rc.X + S(10), iy + rh / 2, g_popup.rc.X + g_popup.rc.Width - S(10), iy + rh / 2);
        } else {
            bool dis = i < (int)g_popup.dis.size() && g_popup.dis[i] != 0;
            RectF ir = RF(g_popup.rc.X + S(6), iy, g_popup.rc.Width - S(12), rh - S(2));
            if (i == g_popup.hover && !dis) FillRR(g, ir, GC(Mix(g_sk.accent, g_sk.bg1, 0.86)), S(5));
            Color tc = dis ? GC(Mix(g_sk.dim, g_sk.bg1, 0.45)) : GC(g_sk.text);
            DrawText1(g, g_popup.items[i], RF(ir.X + S(10), ir.Y + (ir.Height - S(17)) / 2, ir.Width - S(20) - S(52), S(17)), tc, F(FT_12));
            if (i < (int)g_popup.hints.size() && !g_popup.hints[i].empty())
                DrawText1(g, g_popup.hints[i], RF(ir.X, ir.Y + (ir.Height - S(15)) / 2, ir.Width - S(10), S(15)),
                          GC(Mix(g_sk.dim, g_sk.bg1, dis ? 0.5 : 0.1)), F(FT_11), true);
        }
        iy += rh;
    }
}

static void DrawToast(Graphics& g) {
    if (g_toast.empty()) return;
    float w = std::max(S(200), TextW(g, F(FT_12), g_toast) + S(40));
    RectF r = RF((g_lo.tb.Width - w) / 2, g_lo.footer.Y - S(46), w, S(34));
    FillRR(g, r, GC(Mix(g_sk.panel, RGB(0, 0, 0), 0.35)), S(8));
    StrokeRR(g, r, GC(Mix(g_sk.border, RGB(0, 0, 0), 0.5)), S(8));
    DrawText1(g, g_toast, RF(r.X, r.Y + (r.Height - S(17)) / 2, r.Width, S(17)), GC(g_sk.text), F(FT_12), true);
}

static void DrawFrame(QPainter& painter) {
    RECT crc; GetClientRect(g_hwnd, &crc);
    int w = crc.right - crc.left, h = crc.bottom - crc.top;
    if (w < 1 || h < 1) return;
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    Graphics gp(painter);
    gp.SetSmoothingMode(SmoothingModeAntiAlias);
    gp.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    gp.SetPixelOffsetMode(PixelOffsetModeHalf);
    {
        LinearGradientBrush lg(RectF(0, 0, (REAL)w, (REAL)h), GC(g_sk.bg1), GC(g_sk.bg2), 165.0f);
        gp.FillRectangle(&lg, 0, 0, w, h);
    }
    ComputeLayout();
    DrawParams(gp);
    DrawTable(gp);
    DrawFooter(gp);
    DrawTitlebar(gp);
    DrawPopup(gp);
    DrawToast(gp);
    DrawOverlay(gp);   /* 确认层盖在最上层 (模态钟罩; 见 §4.0/§4.5) */
    const QIcon ic = QApplication::windowIcon();
    if (!ic.isNull())
        ic.paint(&painter, QRect(int(S(14)), int((S(TB_H) - S(16)) / 2), int(S(16)), int(S(16))));
}

/* ==================== 命中 ==================== */

static int HitTitlebarBtn(float x, float y) {
    if (InR(g_lo.minB, x, y)) return ID_MIN;
    if (InR(g_lo.maxB, x, y)) return ID_MAX;
    if (InR(g_lo.closeB, x, y)) return ID_CLOSE;
    return ID_NONE;
}
static int HitFooterBtn(float x, float y) {
    if (InR(g_lo.undoB, x, y)) return ID_UNDO;
    if (InR(g_lo.clearB, x, y)) return ID_CLEAR;
    if (InR(g_lo.execB, x, y)) return ID_EXEC;
    if (g_armConfirm && InR(g_lo.cancelB, x, y)) return ID_CANCELEXEC;
    return ID_NONE;
}
static int HitRuleRow(float x, float y) {
    /* 规则行矩形按 listTop - g_ruleScroll 现算, 滚出视口的行矩形依然存在 (甚至压到
       规则头/添加钮上)。绘制裁了视口而命中没裁 = 滚出去的行还能被点中, 先裁视口。 */
    if (!InR(g_lo.ruleList, x, y)) return -1;
    for (size_t i = 0; i < g_lo.ruleRows.size(); i++) if (InR(g_lo.ruleRows[i], x, y)) return (int)i;
    return -1;
}
/* 规则行尾删除钮 / 二次确认 pill 矩形 (绘制/命中同源) */
static RectF RuleXRect(int i) {
    if (i < 0 || i >= (int)g_lo.ruleRows.size()) return RectF();
    const RectF& rr = g_lo.ruleRows[i];
    return RF(rr.X + rr.Width - S(22), rr.Y + (rr.Height - S(16)) / 2, S(16), S(16));
}
static RectF RuleConfirmRect(int i) {
    if (i < 0 || i >= (int)g_lo.ruleRows.size()) return RectF();
    const RectF& rr = g_lo.ruleRows[i];
    return RF(rr.X + rr.Width - S(78), rr.Y + (rr.Height - S(22)) / 2, S(72), S(22));
}
/* 返回 CB_* / DD_* / -(edit槽+1) / ID_NONE */
static int HitParamCtl(float x, float y) {
    Rule* r = SelRule();
    if (!r) return ID_NONE;
    float tx = g_lo.params.X + S(PAD);
    float ctlX = tx + S(LBL_W);
    float ctlW = g_lo.params.X + g_lo.params.Width - S(PAD) - ctlX;
    float yy = g_lo.params.Y + S(PH_HDR);
    int slot = 0;
    for (auto& row : g_prows) {
        RectF cr = RF(ctlX, yy + (S(PARAM_ROW) - S(FIELD_H)) / 2, ctlW, S(FIELD_H));
        if (row.kind == 0) {
            if (InR(cr, x, y)) {   /* 判定用鼠标 y, 不是行自身坐标 yy (曾传 yy = 下拉/输入框永远命不中) */
                if (g_edBind.size() > (size_t)slot && g_edBind[slot] == PE_DATEFMT) {
                    RectF pb = RF(cr.X + cr.Width - S(30), cr.Y + S(3), S(26), cr.Height - S(6));
                    if (InR(pb, x, y)) return DD_PRESET;
                }
                return -(slot + 1);
            }
            slot++;
        } else if (row.kind == 1) {
            RectF box = RF(cr.X, cr.Y - S(4), cr.Width, cr.Height + S(8));   /* 整行热区 */
            if (InR(box, x, y)) return row.bind;
        } else if (row.kind == 2) {
            if (InR(cr, x, y)) return row.bind;
        }
        yy += S(PARAM_ROW);
    }
    return ID_NONE;
}
/* 行内命中: 行号 + 是否 ✕ + 是否复选框 */
static void HitTableRow(float x, float y, int* rowOut, int* xOut, int* kindOut) {
    *rowOut = -1; *xOut = 0; *kindOut = ID_NONE;
    if (InR(g_lo.tblHdr, x, y)) {
        RectF cb = RF(g_lo.colChk.X, g_lo.tblHdr.Y + (S(THDR_H) - S(15)) / 2 - S(4), S(30), S(15) + S(8));
        if (InR(cb, x, y)) *kindOut = ID_HDRCHK;
        return;
    }
    if (!InR(g_lo.body, x, y)) return;
    if (InR(g_lo.sbTrack, x, y) || (g_lo.sbThumb.Width > 0 && InR(g_lo.sbThumb, x, y))) { *kindOut = ID_SB; return; }
    int i = (int)((y - g_lo.body.Y + g_scroll) / S(ROW_H));
    if (i < 0 || i >= (int)g_items.size()) return;
    *rowOut = i;
    RectF rr = RF(g_lo.body.X, g_lo.body.Y + i * S(ROW_H) - g_scroll, g_lo.body.Width, S(ROW_H));
    RectF xb = RF(g_lo.body.X + g_lo.body.Width - S(26), rr.Y + (S(ROW_H) - S(16)) / 2 - S(2), S(20), S(20));
    if (InR(xb, x, y)) { *xOut = 1; *kindOut = ID_NONE; return; }
    RectF cb = RF(g_lo.colChk.X, rr.Y + (S(ROW_H) - S(15)) / 2 - S(4), S(CHK_W), S(15) + S(8));
    if (InR(cb, x, y)) *kindOut = ID_ROWCHK;
}

/* ==================== 交互动作 ==================== */

static void OpenPopup(int bind, const RectF& anchor) {
    g_popup.open = true;
    g_popup.bind = bind;
    DDPopupItems(bind, g_popup.items);
    g_popup.hints.clear();
    g_popup.dis.assign(g_popup.items.size(), 0);
    g_popup.sep.assign(g_popup.items.size(), 0);
    g_popup.edSlot = -1;
    float w = S(180);
    {
        HDC dc = GetDC(g_hwnd);
        Graphics gp(dc);
        for (auto& s : g_popup.items) w = std::max(w, TextW(gp, F(FT_12), s) + S(36));
        ReleaseDC(g_hwnd, dc);
    }
    float h = PopupTotalH();
    float x = anchor.X, y = anchor.Y + anchor.Height + S(4);
    RECT crc; GetClientRect(g_hwnd, &crc);
    if (x + w > crc.right - S(8)) x = crc.right - S(8) - w;
    if (y + h > crc.bottom - S(8)) y = anchor.Y - h - S(4);
    g_popup.rc = RF(x, y, w, h);
    g_popup.hover = -1;
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void Toast(const std::wstring& t) {
    g_toast = t;
    if (g_hwnd) { KillTimer(g_hwnd, 5); SetTimer(g_hwnd, 5, 3200, NULL); InvalidateRect(g_hwnd, NULL, FALSE); }
}

/* 智能生成钮: 推断 → 插到规则链头部 → 选中 → 落盘 → 刷预览 (全程 UI 线程, 有界)。
   失败不弹窗: 原因落到信息级内联提示 (与规则链错误同一位置, 颜色区分)。 */
static void SmartGenerate() {
    if (!GenBtnEnabled()) return;
    Rule nr;
    int hit = 0;
    std::wstring why;
    if (!SmartBuildRule(nr, hit, why)) {
        g_genInfo = why;
        if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    if (g_focusEd >= 0) EdStore();   /* 当前编辑框先写回, 免得被选中切换吞掉 */
    g_rules.insert(g_rules.begin(), nr);
    g_selRule = 0;
    g_ruleScroll = 0;                /* 新规则在最上面: 滚回顶部让它可见 */
    g_delArmRow = -1;                /* 行号全变了, 删除武装态作废 */
    if (g_hwnd) KillTimer(g_hwnd, 9);
    EdLoad();
    RulesSave();
    g_previewDirty = false;          /* 下面同步重算, 挂起的节流刷新不再需要 */
    if (g_hwnd) KillTimer(g_hwnd, 7);
    RefreshPreview();
    wchar_t b[128];
    swprintf_s(b, L"已生成查找替换规则: 匹配 %d/%d 个文件, 未匹配的保持原名", hit, (int)g_items.size());
    g_genInfo = b;
    if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
}

static void ApplyDD(int dd, int idx) {
    Rule* r = SelRule();
    switch (dd) {
        case DD_SCOPE: if (r) r->scope = idx; break;
        case DD_NUMPOS: if (r) r->numPos = idx; break;
        case DD_DATESRC: if (r) r->dateSrc = idx; break;
        case DD_DATEPOS: if (r) r->datePos = idx; break;
        case DD_CASEMODE: if (r) r->caseMode = idx; break;
        case DD_DELMODE: if (r) r->delMode = idx; break;
        case DD_KEEPMODE: if (r) r->keepMode = idx; break;
        case DD_PARPOS: if (r) r->parPos = idx; break;
        case DD_ADDRULE: {
            Rule nr;
            nr.type = idx;
            g_rules.push_back(nr);
            g_selRule = (int)g_rules.size() - 1;
            EdLoad();
            ClearGenInfo();   /* 规则链增删了, 智能生成的旧提示作废 */
            break;
        }
        case DD_PRESET: {
            if (r && idx >= 0) {
                r->dateFmt = idx == 0 ? L"yyyyMMdd" : idx == 1 ? L"yyyy-MM-dd" : idx == 2 ? L"yyyyMMdd_HHmm"
                           : idx == 3 ? L"yyyy-MM-dd_HH-mm-ss" : L"yyyy年M月d日";
                EdLoad();
            }
            break;
        }
    }
    /* 每一种下拉改动都统一 落盘 + 重算预览 (曾只给 加规则/日期预设 两条分支做 →
       换转换方式/作用范围/时间来源后预览停在旧值, 直到下一次别的操作才更新) */
    RulesSave();
    RefreshPreview();
    if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
}

/* 编辑右键菜单 (宿主 XjsEditMenuAppendItems 同款六项与置灰态; 右键同时聚焦该字段) */
static void EditMenuApply(HWND hwnd, int cmd) {
    int slot = (g_popup.edSlot >= 0 && g_popup.edSlot < (int)g_ed.size()) ? g_popup.edSlot : g_focusEd;
    if (slot < 0 || slot >= (int)g_ed.size()) return;
    EField& f = g_ed[slot];
    switch (cmd) {
        case 0: EdCutSel(hwnd, f); break;
        case 1: EdCopySel(hwnd, f); break;
        case 2: EdPasteClip(hwnd, f); break;
        case 3: EdSelectAll(f); break;
        case 4: EdDeleteSel(hwnd, f); break;
    }
    if (g_focusEd == slot) ImeAnchor(hwnd);
}
static void OpenEditMenu(HWND hwnd, int slot, float cx, float cy) {
    if (slot < 0 || slot >= (int)g_ed.size()) return;
    g_popup.open = true;
    g_popup.bind = DD_EDITMENU;
    g_popup.edSlot = slot;
    g_popup.items = { L"剪切", L"复制", L"粘贴", L"", L"全选", L"删除" };
    g_popup.hints = { L"Ctrl+X", L"Ctrl+C", L"Ctrl+V", L"", L"Ctrl+A", L"Del" };
    g_popup.sep.assign(6, 0); g_popup.sep[3] = 1;
    EField& f = g_ed[slot];
    bool hasSel = EdHasSel(f);
    bool canPaste = !QApplication::clipboard()->text().isEmpty();
    g_popup.dis = { (char)(hasSel ? 0 : 1), (char)(hasSel ? 0 : 1), (char)(canPaste ? 0 : 1), 0,
                    (char)(f.text.empty() ? 1 : 0), (char)(hasSel ? 0 : 1) };
    g_popup.hover = -1;
    float w = S(176), h = PopupTotalH();
    RECT crc; GetClientRect(hwnd, &crc);
    float x = cx, y = cy + S(2);
    if (x + w > crc.right - S(8)) x = crc.right - S(8) - w;
    if (y + h > crc.bottom - S(8)) y = cy - h - S(2);
    if (x < S(8)) x = S(8);
    if (y < S(8)) y = S(8);
    g_popup.rc = RF(x, y, w, h);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void RemoveRows(const std::vector<int>& rows) {
    std::set<int> s(rows.begin(), rows.end());
    std::vector<Item> keep;
    for (size_t i = 0; i < g_items.size(); i++) if (!s.count((int)i)) keep.push_back(g_items[i]);
    g_items = keep;
    g_hotRow = g_pressRow = -1;
    g_pressRowX = 0;
}

static void ApplyResults();   /* 定义在窗口过程段: 开新批次前先把滞留的收尾结果清算干净 */

static void DoExec() {
    if (g_running.load() || g_items.empty()) return;
    /* 工作线程已把 g_running 落地但 WM_APP+2 还在队列里时, 行状态可能是旧快照;
       先清算再决定这一批改谁, 免得拿旧路径/旧状态重复改名。 */
    ApplyResults();
    int nWill = 0;
    for (auto& it : g_items) if (it.include && it.status == ST_WILL) nWill++;
    if (nWill == 0) { Toast(L"没有可改名的行 (冲突/非法/无变化都跳过)"); return; }
    if (!g_armConfirm) {
        g_armConfirm = (CfgGet("执行前弹确认") == L"1");
        if (g_armConfirm) { InvalidateRect(g_hwnd, NULL, FALSE); return; }   /* 第一击: 变成「确认执行」 */
    }
    g_undoMark = JournalMark();   /* 本批账本起点: 「撤销上次」只退这一批 */
    StartRun(false);
    InvalidateRect(g_hwnd, NULL, FALSE);
}

/* ==================== 窗口过程 ==================== */

static void ApplyResults() {
    std::vector<RunResult> q;
    EnterCriticalSection(&g_resCs);
    q.swap(g_resQueue);
    LeaveCriticalSection(&g_resCs);
    for (auto& r : q) {
        if (r.idx < 0) {   /* 撤销: pathFrom=现名 → pathTo=旧名 */
            for (auto& it : g_items) if (Lower(it.path) == Lower(r.pathFrom)) { it.path = r.pathTo; break; }
        } else if (r.idx < (int)g_items.size()) {
            Item& it = g_items[r.idx];
            it.status = r.status;
            it.note = r.note;
            if (r.status == ST_DONE) it.path = r.pathTo;
        }
    }
}

/* ==================== 一句话解析: 闸 / 请求 / 映射器 / 确认层 ==================== */

/* 当前句子 (输入条在场取输入条, 否则取暂存) */
static std::wstring CurrentSentence() {
    if (!g_ed.empty() && !g_edBind.empty() && g_edBind.back() == PE_SENTENCE) return TrimWs(g_ed.back().text);
    return TrimWs(g_sentText);
}
/* 使能条件三合一 (§4.1): 队列非空 && 不在执行 && 句子 trim 非空 && 不在解析中 */
static bool ParseBtnEnabled() {
    if (g_items.empty()) return false;
    if (g_running.load()) return false;
    if (g_parseBusy) return false;
    return !CurrentSentence().empty();
}
static bool NetConfirmOn() { std::wstring v = CfgGet("解析前联网确认"); return v != L"0"; }   /* 缺省 = 开 */

/* 队列签名（条数 + 启用条数 + 首末路径）：任何增删/勾选变化都让它变 */
static std::wstring QueueSig() {
    int n = 0, inc = 0;
    std::wstring first, last;
    for (auto& it : g_items) {
        n++;
        if (it.include) { if (inc == 0) first = it.path; last = it.path; inc++; }
    }
    return std::to_wstring(n) + L"|" + std::to_wstring(inc) + L"|" + first + L"|" + last;
}

/* 兜底钮可见条件（一个函数收口，§4.1）：本地失败 && 句子非空 && 队列非空 && 不在执行 */
static bool FallbackVisible() {
    if (!g_localFail || g_parseBusy || g_running.load()) return false;
    if (g_applyOpen || g_netAskOpen) return false;
    if (g_items.empty()) return false;
    std::wstring s = CurrentSentence();
    if (s.empty() || s != g_failSent) return false;
    return QueueSig() == g_failSig;
}

/* UTF-8 + JSON 转义 (载荷只有双方自定的中文键, 控制字符按 \u00XX) */
static std::string JEsc(const std::wstring& s) {
    std::string u = U8(s), o;
    for (char c : u) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if ((unsigned char)c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", (unsigned int)(unsigned char)c); o += b; }
        else o += c;
    }
    return o;
}

/* 降级文案五分类 (§4.4): 全部落 g_genInfo (信息级内联, 不弹窗) */
static void ShowParseError(int cls, const std::wstring& detail) {
    g_parseBusy = false;
    g_taskId = 0;
    if (g_hwnd) KillTimer(g_hwnd, BR_TMR_WATCHDOG);
    switch (cls) {
        case 1: g_genInfo = L"AI 助手插件没启用或没加载，先到插件商城把它打开"; break;
        case 2: g_genInfo = detail.empty() ? L"AI 助手还没配置模型接口，先去它里面配一个" : detail; break;
        case 3: g_genInfo = detail; break;
        case 4: g_genInfo = L"解析结果不合约定，这次没动你的规则链"; break;
        case 5: g_genInfo = detail; break;
        default: g_genInfo = detail; break;
    }
    if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
}

/* 落链确认层 (本窗自绘, 非宿主模态) */
static void ApplyRulesTo(int mode) {
    if (g_applyRules.empty()) { g_applyOpen = false; return; }
    if (mode == 0) {
        g_rules = g_applyRules;
        g_selRule = 0;
    } else if (mode == 1) {
        g_rules.insert(g_rules.begin(), g_applyRules.begin(), g_applyRules.end());
        g_selRule = 0;
    } else {
        size_t at = g_rules.size();
        g_rules.insert(g_rules.end(), g_applyRules.begin(), g_applyRules.end());
        g_selRule = (int)at;
    }
    g_applyOpen = false;
    g_applyRules.clear();
    g_applyAssume.clear();
    EdLoad();
    RulesSave();
    RefreshPreview();
    ClearGenInfo();
    g_genInfo = L"已落链 " + std::to_wstring(g_rules.size()) + L" 条规则";
    if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
}

/* 确认层几何 (绘制与命中共用一份; 每帧现算) */
static RectF g_ovPanel, g_ovList, g_ovBtns[4], g_ovChk;
static int   g_ovBtnN = 0;
static void OverlayGeom() {
    RECT crc; GetClientRect(g_hwnd, &crc);
    float W = (float)crc.right, H = (float)crc.bottom;
    float pw = std::min(S(620), W - S(48));
    float ph = g_netAskOpen ? S(340) : S(270);
    g_ovPanel = RF((W - pw) / 2, (H - ph) / 2, pw, ph);
    float bh = S(32), bw = S(96);
    float by = g_ovPanel.Y + g_ovPanel.Height - S(16) - bh;
    g_ovChk = RectF();
    for (int i = 0; i < 4; i++) g_ovBtns[i] = RectF();
    if (g_netAskOpen) {
        g_ovBtns[0] = RF(g_ovPanel.X + g_ovPanel.Width - S(16) - bw, by, bw, bh);   /* 开始发送 */
        g_ovBtns[1] = RF(g_ovBtns[0].X - S(10) - bw, by, bw, bh);                  /* 取消 */
        g_ovChk = RF(g_ovPanel.X + S(18), by + (bh - S(16)) / 2, S(16), S(16));    /* 不再询问 */
        g_ovList = RF(g_ovPanel.X + S(18), g_ovPanel.Y + S(140), g_ovPanel.Width - S(36), S(104));
        g_ovBtnN = 2;
    } else {
        float total = bw * 4 + S(8) * 3;
        float x = g_ovPanel.X + g_ovPanel.Width - S(16) - total;
        for (int i = 0; i < 4; i++) { g_ovBtns[i] = RF(x, by, bw, bh); x += bw + S(8); }   /* 替换整条/加在前/加在后/取消 */
        g_ovList = RF(g_ovPanel.X + S(18), g_ovPanel.Y + S(76), g_ovPanel.Width - S(36), S(150));
        g_ovBtnN = 4;
    }
}
/* 命中: -1 = 层外, 0 = 面板空白, 1..4 = 按钮, 9 = 「不再询问」 */
static int OverlayPick(float x, float y) {
    if (!g_netAskOpen && !g_applyOpen) return -1;
    OverlayGeom();
    for (int i = 0; i < g_ovBtnN; i++) if (InR(g_ovBtns[i], x, y)) return 1 + i;
    if (g_netAskOpen && InR(RF(g_ovChk.X, g_ovChk.Y, S(120), g_ovChk.Height), x, y)) return 9;
    return InR(g_ovPanel, x, y) ? 0 : -1;
}

static void DoSendParse();   /* 确认层「开始发送」后调用 */
static void OverlayAct(int pick) {
    if (g_netAskOpen) {
        if (pick == 9) { g_netAskRemember = !g_netAskRemember; }
        else if (pick == 1) {
            if (g_netAskRemember && g_fnCfgSet) g_fnCfgSet(g_ctx, "{\"解析前联网确认\":\"0\"}");
            DoSendParse();
        } else if (pick == 2) {
            g_netAskOpen = false;
            g_genInfo = L"已取消发送";
        }
        if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    if (g_applyOpen) {
        if (pick >= 1 && pick <= 3) ApplyRulesTo(pick - 1);
        else if (pick == 4) {   /* 取消 = 一个字不动, 句子留在输入条 */
            g_applyOpen = false;
            g_applyRules.clear();
            g_applyAssume.clear();
            if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
        }
    }
}

/* ---- 映射器 (§4.3): 任何一步失败 = 整包拒绝, 一个字都不落链 ---- */
static bool BadLiteral(const std::wstring& s) {
    for (wchar_t c : s)
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'"'
            || c == L'<' || c == L'>' || c == L'|') return true;
    if (s.empty()) return false;
    /* 纯空白字面量合法（「删掉空格」= 查找 " "）；含非空白却以点/空格结尾仍拒绝 */
    bool allWs = true;
    for (wchar_t c : s) if (c != L' ' && c != L'\t' && c != L'\r' && c != L'\n') { allWs = false; break; }
    if (allWs) return false;
    return s.back() == L'.' || s.back() == L' ';
}
static bool PosTok(const std::wstring& s, int* v) {
    if (s == L"开头") { *v = 0; return true; }
    if (s == L"末尾") { *v = 1; return true; }
    return false;
}
static int parseIntOr(const std::wstring& s, int def) { return s.empty() ? def : _wtoi(s.c_str()); }

static bool MapOne(const std::string& o, Rule* r, std::wstring* err) {
    std::wstring t = JsonFieldW(o, "类型");
    auto num = [&](const char* k, int def) { return parseIntOr(JsonFieldW(o, k), def); };
    if (t == L"查找替换") {
        r->type = RT_REPLACE;
        r->find = JsonFieldW(o, "查找");
        r->repl = JsonFieldW(o, "替换为");
        r->regex = JsonFieldW(o, "正则") == L"true";
        r->cs = JsonFieldW(o, "敏感") == L"true";
        std::wstring sc = JsonFieldW(o, "范围");
        r->scope = sc == L"扩展名" ? 1 : (sc == L"整名" ? 2 : 0);
        if (!r->regex && BadLiteral(r->find)) { *err = L"「查找」里有不允许的字符"; return false; }
        if (BadLiteral(r->repl)) { *err = L"「替换为」里有不允许的字符"; return false; }
        return true;
    }
    if (t == L"加序号") {
        r->type = RT_NUMBER;
        if (!PosTok(JsonFieldW(o, "位置"), &r->numPos)) { *err = L"加序号的位置不认"; return false; }
        r->numStart = num("起始", 1);
        r->numStep = std::max(1, num("步长", 1));
        r->numDigits = num("补零", 1);
        if (r->numDigits < 1 || r->numDigits > 6) { *err = L"补零位数超出 1..6"; return false; }
        r->numSep = JsonFieldW(o, "分隔符");
        r->perDir = JsonFieldW(o, "每目录") == L"true";
        if (BadLiteral(r->numSep)) { *err = L"分隔符里有不允许的字符"; return false; }
        return true;
    }
    if (t == L"插入日期") {
        r->type = RT_DATE;
        std::wstring src = JsonFieldW(o, "来源");
        r->dateSrc = src == L"创建时间" ? 1 : (src == L"今天" ? 2 : 0);
        r->dateFmt = JsonFieldW(o, "格式");
        if (r->dateFmt.empty()) { *err = L"插入日期缺格式"; return false; }
        if (!PosTok(JsonFieldW(o, "位置"), &r->datePos)) { *err = L"插入日期的位置不认"; return false; }
        r->dateSep = JsonFieldW(o, "分隔符");
        if (BadLiteral(r->dateFmt)) { *err = L"日期格式里有不允许的字符"; return false; }
        if (BadLiteral(r->dateSep)) { *err = L"分隔符里有不允许的字符"; return false; }
        return true;
    }
    if (t == L"大小写") {
        r->type = RT_CASE;
        std::wstring st = JsonFieldW(o, "风格");
        r->caseMode = st == L"小写" ? 1 : (st == L"词首大写" ? 2 : (st == L"扩展名小写" ? 3 : 0));
        if (st != L"大写" && st != L"小写" && st != L"词首大写" && st != L"扩展名小写") { *err = L"大小写风格不认"; return false; }
        return true;
    }
    if (t == L"删除字符") {
        r->type = RT_REMOVE;
        std::wstring m = JsonFieldW(o, "方式");
        r->delMode = m == L"后N" ? 1 : (m == L"从第N起删M" ? 2 : 0);
        if (m != L"前N" && m != L"后N" && m != L"从第N起删M") { *err = L"删除方式不认"; return false; }
        r->delA = num("N", 0);
        r->delB = num("M", 0);
        if (r->delA < 0 || r->delB < 0) { *err = L"删除长度必须是正整数"; return false; }
        return true;
    }
    if (t == L"前后缀") {
        r->type = RT_AFFIX;
        r->pre = JsonFieldW(o, "前缀");
        r->suf = JsonFieldW(o, "后缀");
        if (BadLiteral(r->pre)) { *err = L"前缀里有不允许的字符"; return false; }
        if (BadLiteral(r->suf)) { *err = L"后缀里有不允许的字符"; return false; }
        return true;
    }
    if (t == L"替换扩展名") {
        r->type = RT_EXT;
        r->newExt = JsonFieldW(o, "新扩展名");
        if (!r->newExt.empty() && r->newExt[0] == L'.') r->newExt.erase(0, 1);
        if (BadLiteral(r->newExt)) { *err = L"新扩展名里有不允许的字符"; return false; }
        return true;
    }
    if (t == L"交换两侧") {
        r->type = RT_SWAP;
        r->swapSep = JsonFieldW(o, "分隔符");
        r->swapNew = JsonFieldW(o, "中间文字");
        if (r->swapNew.empty()) r->swapNew = r->swapSep;
        if (r->swapSep.empty()) { *err = L"交换两侧缺分隔符"; return false; }
        if (BadLiteral(r->swapSep) || BadLiteral(r->swapNew)) { *err = L"分隔符/中间文字里有不允许的字符"; return false; }
        return true;
    }
    if (t == L"截取保留") {
        r->type = RT_KEEP;
        std::wstring m = JsonFieldW(o, "方式");
        r->keepMode = m == L"后N" ? 1 : (m == L"从第N起M个" ? 2 : 0);
        if (m != L"前N" && m != L"后N" && m != L"从第N起M个") { *err = L"截取方式不认"; return false; }
        r->keepA = num("N", 0);
        r->keepB = num("M", 0);
        if (r->keepA < 0 || r->keepB < 0) { *err = L"截取长度必须是正整数"; return false; }
        return true;
    }
    if (t == L"插入文件夹名") {
        r->type = RT_PARENT;
        if (!PosTok(JsonFieldW(o, "位置"), &r->parPos)) { *err = L"插入文件夹名的位置不认"; return false; }
        r->parSep = JsonFieldW(o, "分隔符");
        if (BadLiteral(r->parSep)) { *err = L"分隔符里有不允许的字符"; return false; }
        return true;
    }
    *err = L"出现了十种类型之外的规则";
    return false;
}

/* 取 JSON 数组的中段 (含嵌套对象/字符串转义; 只认第一处 key) */
static std::wstring JsonArrayBlock(const std::wstring& t, const wchar_t* key) {
    std::wstring k = std::wstring(L"\"") + key + L"\":";
    size_t p = t.find(k);
    if (p == std::wstring::npos) return L"";
    p = t.find(L'[', p);
    if (p == std::wstring::npos) return L"";
    int depth = 0;
    bool inStr = false;
    for (size_t i = p; i < t.size(); i++) {
        wchar_t c = t[i];
        if (inStr) {
            if (c == L'\\') { i++; continue; }
            if (c == L'"') inStr = false;
            continue;
        }
        if (c == L'"') { inStr = true; continue; }
        if (c == L'[') depth++;
        else if (c == L']') { depth--; if (depth == 0) return t.substr(p + 1, i - p - 1); }
    }
    return L"";
}

/* 压掉字符串外的空白 (模型常写 "键": 值 这种带空格 JSON; 严格读取器按 "键": 逐字节找键) */
static std::wstring JsonCompact(const std::wstring& t) {
    std::wstring o;
    bool inStr = false;
    for (size_t i = 0; i < t.size(); i++) {
        wchar_t c = t[i];
        if (inStr) {
            o += c;
            if (c == L'\\') { if (i + 1 < t.size()) o += t[++i]; }
            else if (c == L'"') inStr = false;
            continue;
        }
        if (c == L'"') { inStr = true; o += c; continue; }
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') continue;
        o += c;
    }
    return o;
}

/* 模型文本 → 规则 (成功则开落链四选层; 失败按五分类报因)。返回是否成功开层。 */
static bool MapReply(const std::wstring& text) {
    std::wstring t = JsonCompact(TrimWs(text));
    if (t.empty() || t.front() != L'{' || t.back() != L'}') { ShowParseError(4, L""); return false; }
    std::string t8 = U8(t);
    if (JsonFieldW(t8, "版本") != L"1") { ShowParseError(4, L""); return false; }
    std::wstring errField = JsonFieldW(t8, "错误");
    std::vector<std::wstring> assume;
    JsonArrayStr(t8, "假设", assume);
    for (auto& a : assume) if (TrimWs(a).empty()) { ShowParseError(4, L""); return false; }
    std::wstring arr = JsonArrayBlock(t, L"规则");
    std::vector<std::wstring> objs;
    SplitJsonObjects(arr, objs);
    if (objs.empty()) {
        if (!errField.empty() && errField != L"null") { ShowParseError(5, errField); return false; }
        ShowParseError(4, L"");   /* 规则空且错误也空 = 回包什么都没说 */
        return false;
    }
    std::vector<Rule> rules;
    for (auto& o : objs) {
        Rule r;
        std::wstring why;
        if (!MapOne(U8(o), &r, &why)) { ShowParseError(4, why.empty() ? L"" : why); return false; }
        rules.push_back(r);
    }
    g_applyRules = rules;
    g_applyAssume = assume;
    g_applyOpen = true;
    g_applyHover = -1;
    g_parseBusy = false;
    g_taskId = 0;
    if (g_hwnd) { KillTimer(g_hwnd, BR_TMR_WATCHDOG); InvalidateRect(g_hwnd, NULL, FALSE); }
    return true;
}

/* 发起 (§2.2): 采样 → 组包 → msg.send 立即回任务号 */
static void DoSendParse() {
    g_netAskOpen = false;
    if (!g_fnMsgSend || !g_hwnd) { ShowParseError(1, L"宿主不支持插件互发消息 (msg.send)"); return; }
    int nFiles = 0, nDirs = 0;
    std::vector<std::wstring> leaves;
    for (auto& it : g_items) {
        if (!it.include) continue;
        if (it.isDir) nDirs++; else nFiles++;
        if ((int)leaves.size() < 20) leaves.push_back(LeafOf(it.path));
    }
    std::string j = "{\"契约\":1,\"动作\":\"解析\",\"原句\":\"" + JEsc(CurrentSentence()) + "\"";
    j += ",\"排队\":{\"文件\":" + std::to_string(nFiles) + ",\"文件夹\":" + std::to_string(nDirs) + "}";
    j += ",\"样本\":[";
    for (size_t i = 0; i < leaves.size(); i++) { if (i) j += ","; j += "\"" + JEsc(leaves[i]) + "\""; }
    j += "]}";
    char buf[512] = {};
    int rc = g_fnMsgSend(g_ctx, "ai-assistant", j.c_str(), buf, sizeof(buf) - 1);
    if (rc < 0) { ShowParseError(1, L""); return; }
    std::string rj;
    if (rc > 0) rj.assign(buf, (size_t)std::min(rc, (int)sizeof(buf) - 1));
    std::wstring code = JsonFieldW(rj, "错误");
    if (!code.empty()) {
        std::wstring why = JsonFieldW(rj, "说明");
        if (code == L"未配置") ShowParseError(2, why);
        else if (code == L"忙") ShowParseError(3, why.empty() ? L"上一次解析还在跑，等它回话" : why);
        else ShowParseError(4, why);
        return;
    }
    int got = _wtoi(JsonFieldW(rj, "任务").c_str());
    if (got <= 0) { ShowParseError(4, L""); return; }
    g_taskId = got;
    g_parseBusy = true;
    SetTimer(g_hwnd, BR_TMR_WATCHDOG, (UINT)BR_PARSE_WATCHDOG_MS, NULL);
    ClearGenInfo();
    g_genInfo = L"正在解析…（最多等 45 秒）";
    InvalidateRect(g_hwnd, NULL, FALSE);
}

/* 发起唯一入口: 回车 / 「解析」钮 都走它 (§4.1)。本地先行，失败才亮兜底钮。 */
static void TryParseSentence() {
    if (g_parseBusy) { g_genInfo = L"正在解析，等这次回话（不做取消）"; if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE); return; }
    if (!ParseBtnEnabled()) {
        g_genInfo = g_items.empty() ? L"窗口里没有文件，先拖一批进来" : L"先在上面输入一句话";
        if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    ClearGenInfo();
    g_localFail = false;

    /* 本地引擎 (§8): 只读叶子名，不联网、不弹确认、不写存储 */
    std::vector<std::wstring> leaves;
    int nFiles = 0, nDirs = 0;
    for (auto& it : g_items) {
        if (!it.include) continue;
        if (it.isDir) nDirs++; else nFiles++;
        if ((int)leaves.size() < 20) leaves.push_back(LeafOf(it.path));
    }
    std::wstring local = BrNlParse(CurrentSentence(), leaves, nFiles, nDirs);
    if (MapReply(local)) {   /* 本地结果也过同一个映射器、同一个四选 */
        if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    g_localFail = true;      /* 本地失败 → 「让 AI 试试」可见（句子/队列一变即收起） */
    g_failSent = CurrentSentence();
    g_failSig = QueueSig();
    if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
}

/* 「让 AI 试试」兜底 (§4.1): 只有本地失败后、用户主动点才进 AI 两段链路 */
static void AiFallbackTry() {
    if (!FallbackVisible()) return;
    if (g_parseBusy) { g_genInfo = L"正在解析，等这次回话（不做取消）"; if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE); return; }
    if (!g_fnMsgSend || !g_hwnd) { ShowParseError(1, L""); return; }
    /* 探测恒先走 (本地、不联网): 不可用直接报因, 不弹确认 (§4.0) */
    char buf[512] = {};
    int rc = g_fnMsgSend(g_ctx, "ai-assistant", "{\"契约\":1,\"动作\":\"探测\"}", buf, sizeof(buf) - 1);
    if (rc < 0) { ShowParseError(1, L""); return; }
    std::string pj;
    if (rc > 0) pj.assign(buf, (size_t)std::min(rc, (int)sizeof(buf) - 1));
    if (JsonFieldW(pj, "可用") != L"true") {
        std::wstring why = JsonFieldW(pj, "说明");
        ShowParseError(2, why.empty() ? L"AI 助手还没配置模型接口，先去它里面配一个" : why);
        return;
    }
    if (NetConfirmOn()) {
        g_netAskOpen = true;
        g_netAskRemember = false;
        g_netAskScroll = 0;
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    DoSendParse();
}

/* 看门狗 (60s > 45s 预算): 回推迟到 = 任务槽已作废, 丢弃由收信口判 */
static void ParseWatchdog() {
    if (!g_parseBusy) return;
    g_parseBusy = false;
    g_taskId = 0;
    ShowParseError(3, L"等待模型超时（60 秒内没有回话），可稍后重试");
}

/* 确认层按钮 (2 或 4 颗; 末颗为取消, 首颗为主) */
static void OverlayButtons(Graphics& g, const wchar_t* a, const wchar_t* b,
                           const wchar_t* c = NULL, const wchar_t* d = NULL);

/* 确认层绘制 (联网 / 落链四选) */
static void DrawOverlay(Graphics& g) {
    if (!g_netAskOpen && !g_applyOpen) return;
    OverlayGeom();
    RECT crc; GetClientRect(g_hwnd, &crc);
    SolidBrush dim(Color(150, 0, 0, 0));
    g.FillRectangle(&dim, (REAL)0, (REAL)0, (REAL)crc.right, (REAL)crc.bottom);
    FillRR(g, g_ovPanel, GC(g_sk.panel), S(10));
    StrokeRR(g, g_ovPanel, GC(Mix(g_sk.border, g_sk.bg1, 0.4f)), S(10), S(1.2f));
    float tx = g_ovPanel.X + S(18);
    if (g_netAskOpen) {
        DrawText1(g, L"「一句话解析」要把内容发给 AI 助手", RF(tx, g_ovPanel.Y + S(16), g_ovPanel.Width - S(36), S(22)),
                  GC(g_sk.text), F(FT_13B));
        DrawText1(g, L"会发送你的句子和最多 20 个文件名样本；完整路径和文件夹结构不发送。",
                  RF(tx, g_ovPanel.Y + S(46), g_ovPanel.Width - S(36), S(18)), GC(g_sk.dim), F(FT_11));
        DrawText1(g, L"原句：" + CurrentSentence(),
                  RF(tx, g_ovPanel.Y + S(86), g_ovPanel.Width - S(36), S(18)), GC(g_sk.text), F(FT_12));
        DrawText1(g, L"将发送的文件名：", RF(tx, g_ovPanel.Y + S(116), g_ovPanel.Width - S(36), S(18)), GC(g_sk.dim), F(FT_11));
        /* 样本滚动区: 6 行视口 */
        Gdiplus::Region oldClip;
        g.GetClip(&oldClip);
        g.SetClip(g_ovList, CombineModeIntersect);
        int shown = 0;
        for (size_t i = (size_t)g_netAskScroll; i < g_items.size() && shown < 6; i++, shown++) {
            if (!g_items[i].include) { shown--; continue; }
            DrawText1(g, LeafOf(g_items[i].path),
                      RF(g_ovList.X, g_ovList.Y + S(17) * (float)shown, g_ovList.Width, S(17)), GC(g_sk.text), F(FT_11));
        }
        g.SetClip(&oldClip, CombineModeReplace);
        /* 「不再询问」勾选 */
        FillRR(g, g_ovChk, GC(g_netAskRemember ? g_sk.accent : g_sk.bg2), S(4));
        StrokeRR(g, g_ovChk, GC(Mix(g_sk.border, g_sk.bg2, 0.3f)), S(4));
        if (g_netAskRemember)
            DrawText1(g, L"✓", RF(g_ovChk.X, g_ovChk.Y - S(1), g_ovChk.Width, S(16)), GC(RGB(255, 255, 255)), F(FT_11), true);
        DrawText1(g, L"不再询问（可在插件商城详情页改回）",
                  RF(g_ovChk.X + S(24), g_ovChk.Y - S(1), g_ovPanel.Width - S(200), S(18)), GC(g_sk.dim), F(FT_11));
        OverlayButtons(g, L"开始发送", L"取消");
        return;
    }
    DrawText1(g, L"将按 " + std::to_wstring(g_applyRules.size()) + L" 条规则改写",
              RF(tx, g_ovPanel.Y + S(16), g_ovPanel.Width - S(36), S(22)), GC(g_sk.text), F(FT_13B));
    if (g_applyAssume.empty()) {
        DrawText1(g, L"（模型没有补充假设）", RF(tx, g_ovPanel.Y + S(46), g_ovPanel.Width - S(36), S(18)), GC(g_sk.dim), F(FT_11));
    } else {
        DrawText1(g, L"模型自己拿的主意（假设）：", RF(tx, g_ovPanel.Y + S(46), g_ovPanel.Width - S(36), S(18)), GC(g_sk.dim), F(FT_11));
        for (size_t i = 0; i < g_applyAssume.size() && i < 8; i++)
            DrawText1(g, L"· " + g_applyAssume[i],
                      RF(g_ovList.X, g_ovList.Y + S(17) * (float)i, g_ovList.Width, S(17)), GC(g_sk.text), F(FT_11));
        if (g_applyAssume.size() > 8)
            DrawText1(g, L"…还有 " + std::to_wstring(g_applyAssume.size() - 8) + L" 条",
                      RF(g_ovList.X, g_ovList.Y + S(17) * 8, g_ovList.Width, S(17)), GC(g_sk.dim), F(FT_11));
    }
    OverlayButtons(g, L"替换整条", L"加在前面", L"加在后面", L"取消");
}

/* 确认层按钮 (2 或 4 颗; 末颗为取消, 首颗为主) */
static void OverlayButtons(Graphics& g, const wchar_t* a, const wchar_t* b, const wchar_t* c, const wchar_t* d) {
    const wchar_t* labs[4] = { a, b, c, d };
    for (int i = 0; i < g_ovBtnN; i++) {
        const RectF& r = g_ovBtns[i];
        bool primary = (i == 0);
        bool cancel = (i == g_ovBtnN - 1);
        bool hot = (g_applyHover == i + 1);
        FillRR(g, r, GC(Mix(primary ? Mix(g_sk.accent, g_sk.bg1, 0.18f) : Mix(g_sk.panel, g_sk.bg1, 0.55f),
                            g_sk.accent, hot ? 0.22 : 0)), S(7));
        StrokeRR(g, r, GC(Mix(g_sk.border, g_sk.bg1, primary ? 0.25f : 0.5f)), S(7));
        DrawText1(g, labs[i], RF(r.X, r.Y + (r.Height - S(17)) / 2, r.Width, S(17)),
                  GC(primary ? RGB(245, 246, 250) : (cancel ? g_sk.dim : g_sk.text)), F(FT_12), true);
    }
}

static LRESULT CALLBACK BrWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            UINT dpi = GetDpiForWindow(hwnd);
            g_dpi = dpi / 96.0f;
            SetTimer(hwnd, 6, 500, NULL);   /* 光标闪烁 */
            if (g_ed.empty()) EdLoad();     /* 首开: 建立参数槽 + 末尾的一句话输入条 */
            return 0;
        }
        case WM_PAINT: {
            QPainter* painter = xjsp::W(hwnd) ? xjsp::W(hwnd)->CurrentPainter() : nullptr;
            if (painter) DrawFrame(*painter);
            return 0;
        }
        case WM_SIZE: InvalidateRect(hwnd, NULL, FALSE); return 0;
        case WM_GETMINMAXINFO: {
            DefWindowProcW(hwnd, msg, wp, lp);
            MINMAXINFO* mmi = (MINMAXINFO*)lp;
            UINT dpi = GetDpiForWindow(hwnd);
            float d = dpi / 96.0f;
            mmi->ptMinTrackSize.x = (int)(780 * d);
            mmi->ptMinTrackSize.y = (int)(540 * d);
            /* WS_POPUP 最大化默认铺满整屏盖住任务栏: 钳到最近显示器的工作区 (space-map/宿主主窗同款) */
            MONITORINFO mi = { sizeof(mi) };
            if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
                mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
                mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
                mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
                mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
            }
            return 0;
        }
        case WM_DPICHANGED: {
            g_dpi = HIWORD(wp) / 96.0f;
            ClearFonts();
            RECT* sug = (RECT*)lp;
            SetWindowPos(hwnd, NULL, sug->left, sug->top, sug->right - sug->left, sug->bottom - sug->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        case WM_TIMER: {
            if (wp == 6) {   /* 光标闪烁: 只失效聚焦框 */
                g_caretOn = !g_caretOn;
                if (g_focusEd >= 0 && g_focusEd < (int)g_ed.size()) {
                    RECT r = { (int)g_ed[g_focusEd].rc.X, (int)g_ed[g_focusEd].rc.Y,
                               (int)(g_ed[g_focusEd].rc.X + g_ed[g_focusEd].rc.Width), (int)(g_ed[g_focusEd].rc.Y + g_ed[g_focusEd].rc.Height) };
                    InvalidateRect(hwnd, &r, FALSE);
                }
                return 0;
            }
            if (wp == 5) { KillTimer(hwnd, 5); g_toast.clear(); InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (wp == 7) {
                KillTimer(hwnd, 7);
                if (g_previewDirty) { g_previewDirty = false; RefreshPreview(); InvalidateRect(hwnd, NULL, FALSE); }
                return 0;
            }
            if (wp == 8) { KillTimer(hwnd, 8); RulesSave(); return 0; }
            if (wp == 9) { KillTimer(hwnd, 9); g_delArmRow = -1; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (wp == BR_TMR_WATCHDOG) { KillTimer(hwnd, BR_TMR_WATCHDOG); ParseWatchdog(); return 0; }
            break;
        }
        case WM_MOUSEMOVE: {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            float x = (float)pt.x, y = (float)pt.y;
            if (g_netAskOpen || g_applyOpen) {   /* 模态确认层: 只追弹层内按钮悬停 */
                g_applyHover = OverlayPick(x, y);
                g_hot = ID_NONE; g_hotRow = -1;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (g_sbDrag) {
                float content = (float)g_items.size() * S(ROW_H);
                float th = g_lo.sbThumb.Height;
                float tmax = g_lo.sbTrack.Height - th;
                float smax = content - g_lo.body.Height;
                if (tmax > 0 && smax > 0) {
                    g_scroll = (y - g_lo.sbTrack.Y - g_sbGrabDy) / tmax * smax;
                    if (g_scroll > smax) g_scroll = smax;
                    if (g_scroll < 0) g_scroll = 0;
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (g_editDrag >= 0 && g_editDrag < (int)g_ed.size()) {
                EField& f = g_ed[g_editDrag];
                HDC dc = GetDC(hwnd); Graphics g2(dc);
                float cx = x - (f.rc.X + S(8) - f.scroll);
                f.caret = EdCaretFromX(g2, f, std::max(0.0f, cx));
                ReleaseDC(hwnd, dc);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (g_popup.open) {
                g_popup.hover = -1;
                if (InR(g_popup.rc, x, y)) {
                    float iy = g_popup.rc.Y + S(6);
                    for (int i = 0; i < (int)g_popup.items.size(); i++) {
                        float rh = PopupRowH(i);
                        bool dis = i < (int)g_popup.dis.size() && g_popup.dis[i] != 0;
                        if (y >= iy && y < iy + rh && !dis) { g_popup.hover = i; break; }
                        iy += rh;
                    }
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            int newHot = ID_NONE, newHotRow = -1, newHotRowX = 0;
            /* 空态卡的快捷添加片只占参数区中间一小块: 命中它才走快捷 id, 其余区域
               (表格 / 参数区 / 规则栏) 仍要走完整命中。早先 hero 分支把整片 MOUSEMOVE
               都吞掉 → 表格行悬停 ✕ 不显示, 而 WM_LBUTTONUP 却仍按 ✕ 热区删行 = 隐形删除。 */
            int quick = -1;
            if (g_lo.heroOn && g_rules.empty()) {
                for (int i = 0; i < 4; i++) if (InR(g_lo.heroChips[i], x, y)) { quick = ID_QUICK_BASE + i; break; }
            }
            int r = HitTitlebarBtn(x, y);
            if (r) newHot = r;
            else if (InR(g_lo.addBtn, x, y)) newHot = ID_ADDRULE;
            else if (InR(g_lo.genBtn, x, y)) { if (GenBtnEnabled()) newHot = ID_GENRULE; }
            else if (InR(g_lo.sentBtn, x, y)) { if (ParseBtnEnabled()) newHot = ID_PARSE; }
            else if (FallbackVisible() && InR(g_lo.sentFall, x, y)) newHot = ID_FALLBACK;
            else if (InR(g_lo.upB, x, y)) newHot = ID_UP;
            else if (InR(g_lo.downB, x, y)) newHot = ID_DOWN;
            else if (InR(g_lo.delB, x, y)) newHot = ID_DELRULE;
            else if (quick >= 0) newHot = quick;
            else {
                int rr = HitRuleRow(x, y);
                if (rr >= 0) {
                    newHot = (InR(RuleXRect(rr), x, y) || (g_delArmRow == rr && InR(RuleConfirmRect(rr), x, y)))
                           ? ID_RULEDEL_BASE + rr : ID_RULE_BASE + rr;
                }
                else {
                    int pc = HitParamCtl(x, y);
                    if (pc > 0) newHot = pc;
                    else {
                        int row = -1, xo = 0, kind = ID_NONE;
                        HitTableRow(x, y, &row, &xo, &kind);
                        if (kind == ID_HDRCHK) newHot = ID_HDRCHK;
                        else if (kind == ID_SB) newHot = ID_SB;
                        else if (row >= 0) { newHotRow = row; newHotRowX = xo; }
                    }
                }
            }
            if (newHot != g_hot || newHotRow != g_hotRow || newHotRowX != g_hotRowX) {
                g_hot = newHot; g_hotRow = newHotRow; g_hotRowX = newHotRowX;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            float x = (float)pt.x, y = (float)pt.y;
            SetFocus(hwnd);
            /* 模态确认层: 只有层内按钮生效, 其余点击吞掉 (§4.0/§4.5) */
            if (g_netAskOpen || g_applyOpen) {
                int pick = OverlayPick(x, y);
                if (pick > 0) OverlayAct(pick);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            /* 弹出菜单: 点内 = 选项 (置灰行不响应), 点外 = 吞掉 */
            if (g_popup.open) {
                int pick = -1;
                if (InR(g_popup.rc, x, y)) {
                    float iy = g_popup.rc.Y + S(6);
                    for (int i = 0; i < (int)g_popup.items.size(); i++) {
                        float rh = PopupRowH(i);
                        if (y >= iy && y < iy + rh) { pick = i; break; }
                        iy += rh;
                    }
                }
                bool dis = pick >= 0 && pick < (int)g_popup.dis.size() && g_popup.dis[pick] != 0;
                g_popup.open = false;
                if (pick >= 0 && !dis) {
                    if (g_popup.bind == DD_EDITMENU) EditMenuApply(hwnd, pick);
                    else ApplyDD(g_popup.bind, pick);
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            int tb = HitTitlebarBtn(x, y);
            if (tb) { g_press = tb; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            {
                int row = -1, xo = 0, kind = ID_NONE;
                HitTableRow(x, y, &row, &xo, &kind);
                if (kind == ID_HDRCHK) { g_press = ID_HDRCHK; InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (kind == ID_SB) {   /* 滚动条: 按下即捕获跟手 (自绘滚动条例外口径) */
                    g_sbDrag = true;
                    g_sbGrabDy = (g_lo.sbThumb.Width > 0 && InR(g_lo.sbThumb, x, y)) ? (y - g_lo.sbThumb.Y) : g_lo.sbThumb.Height / 2;
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                if (kind == ID_ROWCHK && row >= 0) { g_press = ID_ROWCHK; g_pressRow = row; InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (row >= 0) { g_pressRow = row; g_pressRowX = xo; g_press = ID_NONE; }
            }
            /* 一句话输入条 + 「解析」钮: 输入条与参数区 edit 同一套聚焦/拖选口径 */
            if (!g_ed.empty() && !g_edBind.empty() && g_edBind.back() == PE_SENTENCE && InR(g_lo.sentEd, x, y)) {
                if (g_parseBusy) return 0;   /* 解析中: 输入条禁用 (§4.1) */
                if (g_focusEd >= 0) EdStore();
                int slot = (int)g_ed.size() - 1;
                g_focusEd = slot;
                EField& f = g_ed[slot];
                HDC dc = GetDC(hwnd); Graphics g2(dc);
                float cx = x - (f.rc.X + S(8) - f.scroll);
                f.caret = EdCaretFromX(g2, f, std::max(0.0f, cx));
                ReleaseDC(hwnd, dc);
                f.sel = f.caret;
                g_editDrag = slot;
                ImeAnchor(hwnd);
                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (InR(g_lo.sentBtn, x, y)) { if (ParseBtnEnabled()) g_press = ID_PARSE; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (FallbackVisible() && InR(g_lo.sentFall, x, y)) { g_press = ID_FALLBACK; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (InR(g_lo.addBtn, x, y)) { g_press = ID_ADDRULE; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (InR(g_lo.genBtn, x, y)) { if (GenBtnEnabled()) g_press = ID_GENRULE; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (InR(g_lo.upB, x, y)) { g_press = ID_UP; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (InR(g_lo.downB, x, y)) { g_press = ID_DOWN; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (InR(g_lo.delB, x, y)) { g_press = ID_DELRULE; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (g_lo.heroOn && g_rules.empty()) {
                for (int i = 0; i < 4; i++) if (InR(g_lo.heroChips[i], x, y)) { g_press = ID_QUICK_BASE + i; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            }
            /* 参数控件 */
            int pc = HitParamCtl(x, y);
            if (pc == DD_PRESET) {
                /* 日期格式行的 ▾ 预设钮: 锚在 ▾ 上 */
                float tx2 = g_lo.params.X + S(PAD), ctlX = tx2 + S(LBL_W);
                float ctlW = g_lo.params.X + g_lo.params.Width - S(PAD) - ctlX;
                float yy = g_lo.params.Y + S(PH_HDR);
                int slot = 0;
                for (auto& row : g_prows) {
                    RectF cr = RF(ctlX, yy + (S(PARAM_ROW) - S(FIELD_H)) / 2, ctlW, S(FIELD_H));
                    if (row.kind == 0) {
                        if (g_edBind.size() > (size_t)slot && g_edBind[slot] == PE_DATEFMT) {
                            RectF pb = RF(cr.X + cr.Width - S(30), cr.Y + S(3), S(26), cr.Height - S(6));
                            OpenPopup(DD_PRESET, pb);
                            return 0;
                        }
                        slot++;
                    }
                    yy += S(PARAM_ROW);
                }
                return 0;
            }
            if (pc > 0) {
                if (pc == CB_REGEX || pc == CB_CASE || pc == CB_PERDIR) {
                    g_press = pc;   /* 复选框 = 按下待定/松开触发 (与宿主命令同语义口径) */
                    InvalidateRect(hwnd, NULL, FALSE);
                } else {
                    /* 下拉: 按行找锚点矩形 */
                    float tx2 = g_lo.params.X + S(PAD), ctlX = tx2 + S(LBL_W);
                    float ctlW = g_lo.params.X + g_lo.params.Width - S(PAD) - ctlX;
                    float yy = g_lo.params.Y + S(PH_HDR);
                    for (auto& row : g_prows) {
                        RectF cr = RF(ctlX, yy + (S(PARAM_ROW) - S(FIELD_H)) / 2, ctlW, S(FIELD_H));
                        if (row.kind == 2 && row.bind == pc) { OpenPopup(pc, cr); return 0; }
                        yy += S(PARAM_ROW);
                    }
                }
                return 0;
            }
            if (pc < 0) {   /* edit 聚焦 + 光标定位 + 起始拖选 */
                int slot = -pc - 1;
                if (slot < (int)g_ed.size()) {
                    g_focusEd = slot;
                    EField& f = g_ed[slot];
                    HDC dc = GetDC(hwnd); Graphics g2(dc);
                    float cx = x - (f.rc.X + S(8) - f.scroll);
                    f.caret = EdCaretFromX(g2, f, std::max(0.0f, cx));
                    ReleaseDC(hwnd, dc);
                    f.sel = f.caret;   /* 拖选锚点 = 点击处; 原地松开 (没拖动) 时收成无选区 */
                    g_editDrag = slot;
                    ImeAnchor(hwnd);
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            /* 底栏 */
            int fb = HitFooterBtn(x, y);
            if (fb) { g_press = fb; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            /* 删除确认武装中: 点在 pill/X 之外 → 撤销武装 */
            if (g_delArmRow >= 0 && !(g_delArmRow < (int)g_rules.size()
                    && (InR(RuleXRect(g_delArmRow), x, y) || InR(RuleConfirmRect(g_delArmRow), x, y)))) {
                g_delArmRow = -1;
                KillTimer(hwnd, 9);
            }
            /* 规则行: 按下待定, 松开才定 (✕ = 删除二次确认, 复选框区 = 启停, 其余 = 选中) */
            int rr = HitRuleRow(x, y);
            if (rr >= 0) {
                if (InR(RuleXRect(rr), x, y) || (g_delArmRow == rr && InR(RuleConfirmRect(rr), x, y)))
                    g_press = ID_RULEDEL_BASE + rr;
                else
                    g_press = ID_RULE_BASE + rr;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            /* 点击空白: 失焦 */
            if (g_focusEd >= 0) { EdStore(); g_focusEd = -1; InvalidateRect(hwnd, NULL, FALSE); }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (g_netAskOpen || g_applyOpen) return 0;   /* 弹层按钮按下即触发, 松开不再派发 */
            if (g_editDrag >= 0) {
                if (g_editDrag < (int)g_ed.size() && g_ed[g_editDrag].sel == g_ed[g_editDrag].caret)
                    g_ed[g_editDrag].sel = -1;   /* 原地点击 = 收成无选区 */
                g_editDrag = -1; ReleaseCapture(); return 0;
            }
            if (g_sbDrag) { g_sbDrag = false; ReleaseCapture(); return 0; }
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            float x = (float)pt.x, y = (float)pt.y;
            int pr = g_press;
            g_press = ID_NONE;
            int tb = HitTitlebarBtn(x, y);
            if (pr && tb == pr) {
                if (pr == ID_MIN) ShowWindow(hwnd, SW_MINIMIZE);
                else if (pr == ID_MAX) ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
                else if (pr == ID_CLOSE) {
                    if (g_running.load()) Toast(L"正在执行, 等它跑完再关");
                    else DestroyWindow(hwnd);
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            {
                int row = -1, xo = 0, kind = ID_NONE;
                HitTableRow(x, y, &row, &xo, &kind);
                if (pr == ID_HDRCHK && kind == ID_HDRCHK) {   /* 表头全选/全不选 */
                    if (g_running.load()) { Toast(L"正在执行, 先等这批跑完"); return 0; }
                    bool all = !g_items.empty();
                    for (auto& it : g_items) if (!it.include) { all = false; break; }
                    for (auto& it : g_items) it.include = !all;
                    RefreshPreview();
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                if (pr == ID_ROWCHK && kind == ID_ROWCHK && row >= 0 && row == g_pressRow) {
                    if (g_running.load()) { Toast(L"正在执行, 先等这批跑完"); return 0; }
                    g_items[row].include = !g_items[row].include;
                    RefreshPreview();
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                /* 行悬停 ✕ (松开才触发; 按下必须起始于同一行的 ✕ 热区, 从别处按下拖过来松开不误删) */
                if (row >= 0 && xo == 1 && g_pressRowX == 1 && row == g_pressRow && !g_running.load()) {
                    RemoveRows({ row });
                    ClearGenInfo();   /* 条目变了, 提示里的 X/Y 不再作数 */
                    RefreshPreview();
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }
            g_pressRow = -1;
            g_pressRowX = 0;
            if (pr == ID_ADDRULE && InR(g_lo.addBtn, x, y)) { OpenPopup(DD_ADDRULE, g_lo.addBtn); return 0; }
            if (pr == ID_GENRULE && InR(g_lo.genBtn, x, y)) { SmartGenerate(); return 0; }
            if (pr == ID_PARSE && InR(g_lo.sentBtn, x, y)) { TryParseSentence(); InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (pr == ID_FALLBACK && FallbackVisible() && InR(g_lo.sentFall, x, y)) { AiFallbackTry(); InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (pr == ID_UP || pr == ID_DOWN || pr == ID_DELRULE) {
                bool still = (pr == ID_UP && InR(g_lo.upB, x, y)) || (pr == ID_DOWN && InR(g_lo.downB, x, y)) || (pr == ID_DELRULE && InR(g_lo.delB, x, y));
                if (still && g_selRule >= 0 && g_selRule < (int)g_rules.size()) {
                    if (pr == ID_UP && g_selRule > 0) { std::swap(g_rules[g_selRule - 1], g_rules[g_selRule]); g_selRule--; EdLoad(); ClearGenInfo(); }
                    else if (pr == ID_DOWN && g_selRule < (int)g_rules.size() - 1) { std::swap(g_rules[g_selRule + 1], g_rules[g_selRule]); g_selRule++; EdLoad(); ClearGenInfo(); }
                    else if (pr == ID_DELRULE) {
                        g_rules.erase(g_rules.begin() + g_selRule);
                        g_selRule = std::min(g_selRule, (int)g_rules.size() - 1);
                        EdLoad();
                        ClearGenInfo();               /* 规则链结构变了, 智能生成的旧提示作废 */
                        g_delArmRow = -1; KillTimer(hwnd, 9);   /* 行号变了, 武装态作废 */
                    }
                    RulesSave(); RefreshPreview();
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (pr >= ID_QUICK_BASE && pr < ID_QUICK_BASE + 4) {   /* 空态卡快捷添加 (松开触发) */
                int i = pr - ID_QUICK_BASE;
                if (InR(g_lo.heroChips[i], x, y) && g_rules.empty()) {
                    if (i < 3) ApplyDD(DD_ADDRULE, i);   /* 0=查找替换 1=加序号 2=插入日期 (与 RT 序一致) */
                    else OpenPopup(DD_ADDRULE, g_lo.heroChips[3]);
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (pr == CB_REGEX || pr == CB_CASE || pr == CB_PERDIR) {   /* 参数复选框: 松开仍命中才翻转 */
                if (HitParamCtl(x, y) == pr) {
                    Rule* r = SelRule();
                    if (r) {
                        if (pr == CB_REGEX) r->regex = !r->regex;
                        else if (pr == CB_CASE) r->cs = !r->cs;
                        else r->perDir = !r->perDir;
                        RulesSave(); RefreshPreview();
                    }
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (pr >= ID_RULEDEL_BASE && pr < ID_RULEDEL_BASE + 1000) {   /* 行尾 ✕: 一击武装, 再击确认删除 */
                int rr = pr - ID_RULEDEL_BASE;
                bool still = rr < (int)g_rules.size()
                          && (InR(RuleXRect(rr), x, y) || (g_delArmRow == rr && InR(RuleConfirmRect(rr), x, y)));
                if (still) {
                    if (g_delArmRow == rr) {
                        g_rules.erase(g_rules.begin() + rr);
                        g_selRule = g_rules.empty() ? -1 : std::min(g_selRule, (int)g_rules.size() - 1);
                        EdLoad();
                        ClearGenInfo();               /* 规则链结构变了, 智能生成的旧提示作废 */
                        RulesSave(); RefreshPreview();
                        g_delArmRow = -1;
                        KillTimer(hwnd, 9);
                    } else {
                        g_delArmRow = rr;
                        KillTimer(hwnd, 9); SetTimer(hwnd, 9, 2500, NULL);
                    }
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (pr >= ID_RULE_BASE && pr < ID_QUICK_BASE) {   /* 规则行: 松开仍命中同一行才执行 */
                int rr = HitRuleRow(x, y);
                if (rr == pr - ID_RULE_BASE) {
                    if (InR(g_lo.ruleChks[rr], x, y)) {
                        g_rules[rr].enabled = !g_rules[rr].enabled;
                        RulesSave(); RefreshPreview();
                    } else if (g_selRule != rr) {
                        if (g_focusEd >= 0) EdStore();
                        g_selRule = rr;
                        EdLoad();
                    }
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            int fb = HitFooterBtn(x, y);
            if (pr && fb == pr) {
                if (pr == ID_UNDO) {
                    if (JournalUndoable() && !g_running.load()) StartRun(true);
                } else if (pr == ID_CLEAR) {
                    if (!g_running.load()) { g_items.clear(); g_hotRow = -1; ClearGenInfo(); RefreshPreview(); }
                } else if (pr == ID_EXEC) {
                    DoExec();
                } else if (pr == ID_CANCELEXEC) {
                    g_armConfirm = false;
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd, &pt);
            float fx = (float)pt.x, fy = (float)pt.y;
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (g_netAskOpen) {   /* 样本滚动区 (只滚列表, 不滚名单外框) */
                if (InR(g_ovList, fx, fy)) {
                    int rows = 0;
                    for (auto& it : g_items) if (it.include) rows++;
                    int maxTop = std::max(0, rows - 6);
                    g_netAskScroll += delta > 0 ? -1 : 1;
                    if (g_netAskScroll < 0) g_netAskScroll = 0;
                    if (g_netAskScroll > maxTop) g_netAskScroll = maxTop;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            if (g_applyOpen) return 0;
            if (InR(g_lo.rules, fx, fy) && (float)g_rules.size() * S(RULE_H) > g_lo.ruleList.Height) {
                g_ruleScroll -= delta / 120.0f * S(RULE_H);
                float maxS = std::max(0.0f, (float)g_rules.size() * S(RULE_H) - g_lo.ruleList.Height);
                if (g_ruleScroll > maxS) g_ruleScroll = maxS;
                if (g_ruleScroll < 0) g_ruleScroll = 0;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (!InR(g_lo.body, fx, fy)) return 0;
            g_scroll -= delta / 120.0f * S(ROW_H) * 3;
            float content = (float)g_items.size() * S(ROW_H);
            float maxScroll = std::max(0.0f, content - g_lo.body.Height);
            if (g_scroll > maxScroll) g_scroll = maxScroll;
            if (g_scroll < 0) g_scroll = 0;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        case WM_KEYDOWN: {
            bool ctrl = GetKeyState(VK_CONTROL) & 0x8000;
            bool shift = GetKeyState(VK_SHIFT) & 0x8000;
            if (g_netAskOpen || g_applyOpen) {   /* 模态确认层: Esc 取消, Enter 走主按钮 */
                if (wp == VK_ESCAPE) OverlayAct(g_netAskOpen ? 2 : 4);
                else if (wp == VK_RETURN) OverlayAct(1);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (g_popup.open) {
                if (wp == VK_ESCAPE) { g_popup.open = false; InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (wp == VK_UP || wp == VK_DOWN) {
                    int dir = (wp == VK_UP) ? -1 : 1;
                    int n = (int)g_popup.items.size();
                    int c = g_popup.hover;
                    for (int k = 0; k < n; k++) {
                        c = (c < 0) ? (dir > 0 ? 0 : n - 1) : c + dir;
                        if (c < 0) c = n - 1;
                        if (c >= n) c = 0;
                        if (c < (int)g_popup.dis.size() && g_popup.dis[c]) continue;
                        g_popup.hover = c;
                        break;
                    }
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                if (wp == VK_RETURN) {
                    int pick = g_popup.hover;
                    bool dis = pick >= 0 && pick < (int)g_popup.dis.size() && g_popup.dis[pick] != 0;
                    g_popup.open = false;
                    if (pick >= 0 && !dis) {
                        if (g_popup.bind == DD_EDITMENU) EditMenuApply(hwnd, pick);
                        else ApplyDD(g_popup.bind, pick);
                    }
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                return 0;
            }
            if (g_focusEd >= 0 && g_focusEd < (int)g_ed.size()) {
                if (g_parseBusy && g_edBind[g_focusEd] == PE_SENTENCE) return 0;   /* 解析中输入条禁用 */
                if (wp == VK_ESCAPE) { EdStore(); g_focusEd = -1; InvalidateRect(hwnd, NULL, FALSE); return 0; }
                /* 输入条回车 = 解析 (唯一入口); 组字未收尾时回车不触发 (§4.1 组字闸) */
                if (wp == VK_RETURN && g_edBind[g_focusEd] == PE_SENTENCE) {
                    /* Qt 平台自行管理组字，键事件只在收尾后到达 */
                    { EdStore(); TryParseSentence(); }
                    return 0;
                }
                EdKey(hwnd, g_ed[g_focusEd], wp, ctrl, shift);
                return 0;
            }
            if (wp == 'A' && ctrl) {   /* 全选/全不选 */
                if (g_running.load()) { Toast(L"正在执行, 先等这批跑完"); return 0; }
                bool all = !g_items.empty();
                for (auto& it : g_items) if (!it.include) { all = false; break; }
                for (auto& it : g_items) it.include = !all;
                RefreshPreview();
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            return 0;
        }
        case WM_CHAR: {
            if (g_netAskOpen || g_applyOpen) return 0;
            if (g_parseBusy && !g_ed.empty() && g_edBind.back() == PE_SENTENCE
                && g_focusEd == (int)g_ed.size() - 1) return 0;   /* 解析中输入条禁用 */
            if (g_focusEd >= 0 && g_focusEd < (int)g_ed.size() && wp >= 32 && wp != 127) {
                EdInsert(hwnd, g_ed[g_focusEd], std::wstring(1, (wchar_t)wp));
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            /* 双击编辑框 = 选词 (宿主 XjsLineEdit::MouseDoubleClick 同款词边界) */
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            float x = (float)pt.x, y = (float)pt.y;
            for (int i = 0; i < (int)g_ed.size(); i++) {
                if (InR(g_ed[i].rc, x, y)) {
                    if (g_focusEd != i) g_focusEd = i;
                    EdDoubleClick(hwnd, g_ed[i], x);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }
            return 0;
        }
        case WM_CONTEXTMENU: {
            /* 编辑框右键 = 剪切/复制/粘贴/全选/删除 (宿主 XjsEditFieldContextMenu 同款, 右键同时聚焦);
               其余区域吞掉不给系统菜单 */
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (pt.x == -1 && pt.y == -1) return 0;   /* 键盘唤出: 无锚点, 不弹 */
            POINT c = pt; ScreenToClient(hwnd, &c);
            float x = (float)c.x, y = (float)c.y;
            if (g_popup.open) { g_popup.open = false; }
            for (int i = 0; i < (int)g_ed.size(); i++) {
                if (InR(g_ed[i].rc, x, y)) {
                    if (g_focusEd != i) {
                        if (g_focusEd >= 0) EdStore();
                        g_focusEd = i;
                    }
                    OpenEditMenu(hwnd, i, x, y);
                    return 0;
                }
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        case WM_ACTIVATE: {
            if (LOWORD(wp) == WA_INACTIVE) {
                if (g_popup.open) { g_popup.open = false; InvalidateRect(hwnd, NULL, FALSE); }
                if (g_focusEd >= 0) { EdStore(); g_focusEd = -1; g_caretOn = false; InvalidateRect(hwnd, NULL, FALSE); }
            }
            break;
        }
        case WM_CAPTURECHANGED: {
            g_editDrag = -1;
            g_sbDrag = false;
            return 0;
        }
        case WM_CLOSE: {
            if (g_running.load()) { Toast(L"正在执行, 等它跑完再关"); return 0; }
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_APP + 1: ApplyResults(); InvalidateRect(hwnd, NULL, FALSE); return 0;
        case WM_APP + 2: {
            ApplyResults();   /* g_running / g_armConfirm 由工作线程收尾时复位, 这里只清算 + 提示 */
            int done = 0, fail = 0;
            for (auto& it : g_items) { if (it.status == ST_DONE) done++; else if (it.status == ST_FAIL) fail++; }
            Toast(fail ? (L"完成: 成功 " + std::to_wstring(done) + L" · 失败 " + std::to_wstring(fail))
                       : (L"完成: 成功 " + std::to_wstring(done) + L" 个"));
            bool anyDone = false;   /* 撤销完成 = 没有已改行 → 回到「将改名」预览态 */
            for (auto& it : g_items) if (it.status == ST_DONE) anyDone = true;
            if (!anyDone) RefreshPreview();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        case WM_APP + 3: {   /* 拖入文件 (IDropTarget 经堆指针投递) */
            std::vector<std::wstring>* paths = (std::vector<std::wstring>*)lp;
            if (paths) {
                if (!g_running.load()) {
                    AddPaths(*paths);
                    ClearGenInfo();   /* 换了一批条目, 智能生成的旧提示不再作数 */
                    RefreshPreview();
                } else Toast(L"正在执行, 先等这批跑完");
                delete paths;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_SYSCOMMAND:
            if ((wp & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_NCCALCSIZE: {
            if (wp) {
                if (IsZoomed(hwnd)) return 0;
                RECT* r = (RECT*)lp;
                r->left += 1; r->top += 1; r->right -= 1; r->bottom -= 1;
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        case WM_NCACTIVATE: return DefWindowProcW(hwnd, msg, wp, -1);
        case WM_NCPAINT: return 0;
        case WM_NCHITTEST: {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            RECT wr; GetWindowRect(hwnd, &wr);
            float b = S(8);
            bool l = pt.x < wr.left + b, r = pt.x >= wr.right - b, t = pt.y < wr.top + b, bm = pt.y >= wr.bottom - b;
            if (!IsZoomed(hwnd)) {
                if (l && t) return HTTOPLEFT;
                if (r && t) return HTTOPRIGHT;
                if (l && bm) return HTBOTTOMLEFT;
                if (r && bm) return HTBOTTOMRIGHT;
                if (l) return HTLEFT;
                if (r) return HTRIGHT;
                if (t) return HTTOP;
                if (bm) return HTBOTTOM;
            }
            POINT c = pt; ScreenToClient(hwnd, &c);
            if (c.y < S(TB_H) && !HitTitlebarBtn((float)c.x, (float)c.y)) return HTCAPTION;
            return HTCLIENT;
        }
        case WM_DESTROY: {
            KillTimer(hwnd, 6); KillTimer(hwnd, 5); KillTimer(hwnd, 7);
            KillTimer(hwnd, BR_TMR_WATCHDOG);
            /* 窗口中途被关: 任务槽作废, 迟到的回推由收信口按 "pending 对不上" 丢弃 (§4.7) */
            g_parseBusy = false;
            g_taskId = 0;
            g_netAskOpen = false;
            g_applyOpen = false;
            g_applyRules.clear();
            g_applyAssume.clear();
            if (g_sysCaretWnd == hwnd) { DestroyCaret(); g_sysCaretWnd = NULL; }
            if (!IsZoomed(hwnd) && !IsIconic(hwnd)) {
                RECT wr; GetWindowRect(hwnd, &wr);
                wchar_t b[96];
                swprintf_s(b, L"%d,%d,%d,%d", wr.left, wr.top, wr.right - wr.left, wr.bottom - wr.top);
                StorageSet("窗口位置", b);
            }
            EdStore();
            RulesSave();
            g_hwnd = NULL;
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ==================== 开窗 ==================== */

static void OpenWindow(const std::vector<std::wstring>& paths, unsigned long long token) {
    ApplySkin();
    if (g_running.load()) { Toast(L"正在执行, 先等这批跑完"); return; }
    if (g_hwnd) {
        xjsp::Window* w = W(g_hwnd);
        if (!w) { g_hwnd = NULL; return; }
        if (w->isMinimized()) w->showNormal();
        w->show();
        w->raise();
        w->activateWindow();
        if (g_host) g_host->Summon(g_ctx, g_hwnd);
        /* 再次唤起 = 换一批文件 (规则链保留); 旧浮层/悬停/确认态全部作废 (命中矩形已过期) */
        g_popup.open = false;
        g_armConfirm = false;
        g_delArmRow = -1;
        g_scroll = 0; g_ruleScroll = 0;
        g_hotRow = -1; g_pressRow = -1; g_pressRowX = 0;
        g_hot = ID_NONE;
        g_items.clear();
        ClearGenInfo();
        AddPaths(paths);
        RefreshPreview();
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    int px = CW_USEDEFAULT, py = CW_USEDEFAULT, ww = 1000, hh = 700;
    std::wstring pos = StorageGet("窗口位置");
    if (!pos.empty()) {
        int x = 0, y = 0, w0 = 0, h0 = 0;
        if (swscanf(pos.c_str(), L"%d,%d,%d,%d", &x, &y, &w0, &h0) == 4 && w0 >= 780 && h0 >= 540) {
            px = x; py = y; ww = w0; hh = h0;
        }
    }
    xjsp::Window* w = new xjsp::Window(QStringLiteral("batch-rename"),
                                       QStringLiteral("蜗牛快搜 · 批量重命名"));
    g_hwnd = xjsp::ToHWND(w);
    w->SetMessageProc(BrWndProc);
    w->SetChromeHeight((int)TB_H);   /* 自绘标题栏高；窗口已用系统原生标题栏，这条只用于坐标对齐 */
    /* 拖入：Qt MIME → 原 WndProc 的 WM_APP+3（堆上的路径列表，窗口过程负责 delete） */
    w->SetFileDropHandler([](const QStringList& files) {
        std::vector<std::wstring>* paths = new std::vector<std::wstring>();
        for (const QString& f : files) paths->push_back(f.toStdWString());
        BrWndProc(g_hwnd, WM_APP + 3, 0, (LPARAM)paths);
    });
    BrWndProc(g_hwnd, WM_CREATE, 0, 0);
    w->ShowCentered(1000, 700);
    w->setMinimumSize(780, 540 + (int)TB_H);   /* 540 是客户区下限，系统标题栏另算 */
    if (px != CW_USEDEFAULT) w->RestoreFrame(px, py, ww, hh);
    g_items.clear();
    ClearGenInfo();
    AddPaths(paths);
    RefreshPreview();
    if (g_host) g_host->Summon(g_ctx, g_hwnd);
    InvalidateRect(g_hwnd, NULL, FALSE);
}

/* 从引擎 FileId 取路径 (v3 口径: 引擎数据是事实源, 读锁内直取) */
static std::vector<std::wstring> PathsOfIds(const int* fileIds, int count) {
    std::vector<std::wstring> out;
    if (!fileIds || count <= 0) return out;
    xjs_engine* eng = xjs_GetDefaultEngine();
    if (!eng) return out;
    xjs_Lock(eng, TRUE);
    for (int i = 0; i < count; i++) {
        const char* p = xjs_db_GetPath(eng, fileIds[i]);
        if (p && *p) out.push_back(W8(p));
    }
    xjs_Unlock(eng, TRUE);
    return out;
}

/* ==================== 插件导出面 ==================== */

extern "C" __declspec(dllexport) const XjsPluginInfo* XJS_PLUGIN_CALL XjsPlugin_GetInfo(void) {
    static XjsPluginInfo info { XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo), "batch-rename", "1.0.0" };
    return &info;
}
extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_Init(XjsPluginCtx* ctx, const XjsPluginHost* host) {
    g_ctx = ctx;
    g_host = host;
    /* Shutdown 会把这两枚闸置位, 而宿主停用插件并不重跑 Init (DLL 常驻);
       万一改为可重新 Init, 不复位的话执行线程一启动就看见 shutdown=true 立刻退出。 */
    g_shutdown.store(false);
    g_running.store(false);
    if (host && host->size >= offsetof(XjsPluginHost, QueryApi) + sizeof(void*)) {
        g_fnCfgGet = (XjsApiConfigGet)host->QueryApi(ctx, XJS_API_CONFIG_GET);
        g_fnCfgSet = (XjsApiConfigSet)host->QueryApi(ctx, XJS_API_CONFIG_SET);
        g_fnMsgSend = (XjsApiMsgSend)host->QueryApi(ctx, XJS_API_MSG_SEND);   /* 一句话解析 (两段式) */
    }
    InitializeCriticalSection(&g_resCs);
    ApplySkin();
    RulesLoad();
    if (host && host->Subscribe) host->Subscribe(ctx, XJS_PLUGIN_EVT_SKIN);
    return XJS_PLUGIN_OK;
}
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx* ctx) {
    (void)ctx;
    g_shutdown.store(true);
    if (g_runThread.joinable()) g_runThread.join();
    if (g_hwnd) {
        xjsp::Window* w = W(g_hwnd);
        if (w) { w->close(); delete w; }
        g_hwnd = NULL;
    }
    ClearFonts();
    DeleteCriticalSection(&g_resCs);
    g_host = NULL;
    g_ctx = NULL;
}

/* 菜单点击 + 宿主 F2 多选路由的约定命令 id ("batchRename", 见 xjs_list.cpp), 路径直连引擎取 (v3 口径) */
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnCommand(
    XjsPluginCtx* ctx, const char* cmdId, XjsWindowToken window, const int* fileIds, int count, int kind) {
    (void)ctx; (void)kind;
    if (!cmdId) return;
    bool open = strcmp(cmdId, "br:open") == 0 || strcmp(cmdId, "batchRename") == 0 ||
                strcmp(cmdId, "open-app") == 0;
    if (!open) return;
    /* Qt 版允许空批打开：MCP/窗口入口先起窗口，用户再拖文件进来 */
    std::vector<std::wstring> paths = PathsOfIds(fileIds, count);
    OpenWindow(paths, window);
}

/* 皮肤变化 (纯信号): 重取默认窗口皮肤并整帧重绘 */
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnEvent(
    XjsPluginCtx* ctx, int eventType, XjsWindowToken window, void* result) {
    (void)ctx; (void)window; (void)result;
    if (eventType != XJS_PLUGIN_EVT_SKIN) return;
    ApplySkin();
    ClearFonts();
    if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
}

/* 本插件被禁用: 自建顶层窗口在此收窗 (SDK 口径); 执行线程可继续 (宿主 API 会 ERR_PERM, 行标记失败) */
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnDisabled(XjsPluginCtx* ctx) {
    (void)ctx;
    if (g_hwnd) {
        xjsp::Window* w = W(g_hwnd);
        if (w) { w->close(); delete w; }
        g_hwnd = NULL;
    }
}

/* 反向回推收信口 (§4.6): 只认 ai-assistant 的「解析结果」+ 契约 1 + 当前任务号, 其余静默丢弃 */
extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_OnPluginMessage(
    XjsPluginCtx* ctx, const char* fromIdUtf8, const char* jsonUtf8, char* buf, int cap) {
    if (xjsp::IsWindowControlMessage(jsonUtf8))
        return xjsp::HandleWindowControlMessage("batch-rename", jsonUtf8, buf, cap);
    (void)ctx; (void)buf; (void)cap;
    if (!fromIdUtf8 || strcmp(fromIdUtf8, "ai-assistant") != 0) return 0;
    if (!jsonUtf8) return 0;
    std::string j(jsonUtf8);
    if (JsonFieldW(j, "动作") != L"解析结果") return 0;
    if (_wtoi(JsonFieldW(j, "契约").c_str()) != 1) return 0;
    int task = _wtoi(JsonFieldW(j, "任务").c_str());
    if (!g_parseBusy || task <= 0 || task != g_taskId) return 0;
    /* 合法回推: 先杀看门狗、清「解析中」态, 再分流 */
    g_parseBusy = false;
    g_taskId = 0;
    if (g_hwnd) KillTimer(g_hwnd, BR_TMR_WATCHDOG);
    if (!g_hwnd) return 0;   /* 窗口已关: 结果丢弃, 槽已由 WM_DESTROY 释放 (§4.7) */
    std::wstring code = JsonFieldW(j, "错误");
    if (!code.empty()) {
        std::wstring why = JsonFieldW(j, "说明");
        if (code == L"超时") ShowParseError(3, why.empty() ? L"等待模型超时（45 秒），可稍后重试" : why);
        else if (code == L"未配置") ShowParseError(2, why);
        else ShowParseError(3, why.empty() ? L"模型报错" : why);
        return 0;
    }
    std::wstring text = JsonFieldW(j, "文本");
    if (text.empty()) { ShowParseError(4, L""); return 0; }
    MapReply(text);
    return 0;
}
