/*
 * lua_chart.cpp — 「Lua 图表」插件：统计脚本 + 列表绘制 (list.paint)
 *
 * 分工（与宿主的 list.paint 契约一致）：
 *   宿主  = 提供绘制原语 (XjsPaintOps) + 两个回调时机 (整块图表视图 / 每个可见行)
 *   插件  = 脚本管理 / 单线程单状态机 Lua / 统计与指令缓存 / 通过宿主的绘制函数回放
 *
 * 状态模型：
 *   每窗口一份常驻 lua_State（只归本插件唯一 worker 线程所有）：脚本顶层只在加载时执行一次，
 *   全局变量（统计表、计数器）原样跨搜索保留；每轮搜索完成调用 on_search(files, view, draw)。
 *   窗口关闭后由 windows.enum 对账清理（worker 内按 alive 列表丢弃 VM）。
 *
 * 线程模型（严格单线程 Lua）：
 *   UI 线程 OnEvent(SEARCH_COMPLETE) 记录几何与结果指针 -> 投递唯一 worker 队列；
 *   worker 串行执行（同一时刻只有一个脚本在跑），产出不可变 ChartData 快照发布；
 *   完成后经 ui.post 回 UI 线程调 list.paint Repaint；绘制回调只读快照、只调 ops。
 */
#define NOMINMAX
#include "lua_chart.h"

#include "../公共/xjs_plugin_portable.h"
#include "xjs_progress_card.h"
#include "../公共/picojson.h"
#include "../../核心/xjs_plugin_sdk.h"
#include "xunjieso.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#if !defined(_WIN32)
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

namespace {

XjsPluginCtx* g_ctx = nullptr;
const XjsPluginHost* g_host = nullptr;
XjsApiConfigGet g_cfgGet = nullptr;
XjsApiUiPost g_uiPost = nullptr;
XjsApiWindowsEnum g_winEnum = nullptr;
XjsApiWindowLayout g_winLayout = nullptr;
XjsApiListPaint* g_listPaint = nullptr;
XjsApiListPaintInput* g_listInput = nullptr;
XjsApiListPaintView* g_listView = nullptr;
XjsApiSearchChainSet g_chainSet = nullptr;
XjsApiHostedFolders g_hostedFolders = nullptr;
XjsApiUrlRun g_urlRun = nullptr;
XjsApiWindowState g_stateApi = nullptr;
XjsApiWindowSelect g_windowSelect = nullptr;
XjsApiWindowSelection g_windowSelection = nullptr;
XjsApiWindowFileMenu g_windowFileMenu = nullptr;
XjsApiWindowResult g_winResultApi = nullptr;
XjsApiResultDirTree g_resultDirTree = nullptr;
XjsApiResultDirChildren g_resultDirChildren = nullptr;
XjsApiDataVersion g_dataVersion = nullptr;
XjsApiDataChangesSince g_dataChangesSince = nullptr;
XjsApiDataWatch g_dataWatch = nullptr;
std::string g_dataDir;
std::string g_scriptsDir;

bool ParseEpochRevisionJson(const std::string& j, long long* epoch, long long* revision) {
    picojson::value v;
    if (!picojson::parse(v, j).empty() || !v.is<picojson::object>()) return false;
    const auto& o = v.get<picojson::object>();
    auto eit = o.find("epoch");
    auto rit = o.find("revision");
    if (eit == o.end() || !eit->second.is<double>() ||
        rit == o.end() || !rit->second.is<double>()) return false;
    if (epoch) *epoch = static_cast<long long>(eit->second.get<double>());
    if (revision) *revision = static_cast<long long>(rit->second.get<double>());
    return true;
}

bool QueryDataVersion(long long* epoch, long long* revision) {
    if (epoch) *epoch = 0;
    if (revision) *revision = 0;
    if (!g_dataVersion) return false;
    char buf[256] = {};
    const int got = g_dataVersion(g_ctx, buf, int(sizeof(buf)));
    if (got < 0) return false;
    const std::string j(buf, got > int(sizeof(buf)) ? sizeof(buf) : size_t(got));
    return ParseEpochRevisionJson(j, epoch, revision);
}

bool QueryDataChanges(long long epoch, long long revision, int limit, std::string* out) {
    if (!g_dataChangesSince || !out) return false;
    XjsDataChangesReq req{};
    req.structSize = sizeof(XjsDataChangesReq);
    req.epoch = epoch;
    req.revision = revision;
    req.limit = limit;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const int need = g_dataChangesSince(g_ctx, &req, nullptr, 0);
        if (need < 0) return false;
        if (need == 0) {
            out->clear();
            return true;
        }
        std::vector<char> buf(size_t(need) + 1, '\0');
        const int got = g_dataChangesSince(g_ctx, &req, buf.data(), need);
        if (got == XJS_PLUGIN_ERR_OVERFLOW) continue;   // 快照在两次调用间变长：重新探测长度
        if (got < 0) return false;
        out->assign(buf.data(), size_t(got));
        return true;
    }
    return false;
}

bool DataPayloadHasMore(const std::string& j) {
    picojson::value v;
    if (picojson::parse(v, j).empty() && v.is<picojson::object>()) {
        const auto& o = v.get<picojson::object>();
        auto it = o.find("hasMore");
        if (it != o.end() && it->second.is<bool>()) return it->second.get<bool>();
    }
    return false;
}

constexpr int kDataEventPageLimit = 1000;      /* data.changesSince 单页上限 */
constexpr int kDataEventChangeBudget = 8192;   /* 与 DataChangeHub 日志容量对齐：一次事件尽量带全增量，别再被 200 条截成 full */

/* 把游标以来的变化按页合并成一份 data 事件载荷。
   - 单页就能取完：原样返回宿主 JSON；
   - 跨多页且总条数 <= 预算：合并 changes 后返回 full=false / hasMore=false，脚本可逐条增量应用；
   - 超预算（或宿主日志已溢出）：返回 full=true（revision 对齐到当前最新），脚本只需挂起并延迟对账，
     不要立刻全量重算——同步风暴期间这条路径会被反复命中，立即 files.tree() 就是之前一直卡在聚合进度里的原因。 */
bool QueryDataChangesBatch(long long epoch, long long revision, int maxChanges, std::string* out) {
    if (!out) return false;
    std::string page;
    if (!QueryDataChanges(epoch, revision, kDataEventPageLimit, &page)) return false;
    picojson::value first;
    if (!picojson::parse(first, page).empty() || !first.is<picojson::object>()) {
        *out = std::move(page);
        return true;
    }
    const picojson::object& fo = first.get<picojson::object>();
    bool hasMore = false, full = false;
    auto hm = fo.find("hasMore");
    if (hm != fo.end() && hm->second.is<bool>()) hasMore = hm->second.get<bool>();
    auto fm = fo.find("full");
    if (fm != fo.end() && fm->second.is<bool>()) full = fm->second.get<bool>();
    if (full || !hasMore) {
        *out = std::move(page);
        return true;
    }

    picojson::array merged;
    auto cit = fo.find("changes");
    if (cit != fo.end() && cit->second.is<picojson::array>())
        merged = cit->second.get<picojson::array>();
    long long curEpoch = epoch, curRev = revision;
    auto eit = fo.find("epoch");
    if (eit != fo.end() && eit->second.is<double>())
        curEpoch = static_cast<long long>(eit->second.get<double>());
    auto rit = fo.find("revision");
    if (rit != fo.end() && rit->second.is<double>())
        curRev = static_cast<long long>(rit->second.get<double>());

    bool truncated = false;
    while (hasMore) {
        if (static_cast<int>(merged.size()) >= maxChanges) { truncated = true; break; }
        std::string next;
        if (!QueryDataChanges(epoch, curRev, kDataEventPageLimit, &next)) return false;
        picojson::value nv;
        if (!picojson::parse(nv, next).empty() || !nv.is<picojson::object>()) return false;
        const picojson::object& no = nv.get<picojson::object>();
        auto nf = no.find("full");
        if (nf != no.end() && nf->second.is<bool>() && nf->second.get<bool>()) {
            *out = std::move(next);
            return true;
        }
        auto nr = no.find("revision");
        if (nr != no.end() && nr->second.is<double>())
            curRev = static_cast<long long>(nr->second.get<double>());
        auto ne = no.find("epoch");
        if (ne != no.end() && ne->second.is<double>())
            curEpoch = static_cast<long long>(ne->second.get<double>());
        bool nextMore = false;
        auto nh = no.find("hasMore");
        if (nh != no.end() && nh->second.is<bool>()) nextMore = nh->second.get<bool>();
        auto nc = no.find("changes");
        if (nc != no.end() && nc->second.is<picojson::array>()) {
            for (const picojson::value& ch : nc->second.get<picojson::array>()) {
                if (static_cast<int>(merged.size()) >= maxChanges) { truncated = true; break; }
                merged.push_back(ch);
            }
        } else {
            nextMore = false;
        }
        if (truncated) break;
        hasMore = nextMore;
    }

    picojson::object res;
    if (truncated) {
        long long latestE = curEpoch, latestR = curRev;
        if (QueryDataVersion(&latestE, &latestR)) { curEpoch = latestE; curRev = latestR; }
        picojson::array empty;
        res["epoch"] = picojson::value(static_cast<double>(curEpoch));
        res["from"] = picojson::value(static_cast<double>(revision));
        res["revision"] = picojson::value(static_cast<double>(curRev));
        res["full"] = picojson::value(true);
        res["hasMore"] = picojson::value(false);
        res["changes"] = picojson::value(empty);
    } else {
        res["epoch"] = picojson::value(static_cast<double>(curEpoch));
        res["from"] = picojson::value(static_cast<double>(revision));
        res["revision"] = picojson::value(static_cast<double>(curRev));
        res["full"] = picojson::value(false);
        res["hasMore"] = picojson::value(false);
        res["changes"] = picojson::value(merged);
    }
    *out = picojson::value(res).serialize();
    return true;
}

/* @图表:<脚本> 自绘页状态: 窗口令牌 → 页脚本名 (g_pageMu 保护; 由宿主状态里的「图表脚本」胶囊值驱动) */
std::mutex g_pageMu;
std::unordered_map<XjsWindowToken, std::string> g_pageScript;

#include "lua_chart_seeds_gen.h"   /* 内置种子脚本: scripts/*.lua 由 CMake 嵌入生成 */

/* 图表页是否仍在此窗激活（「图表脚本」胶囊非空即登记，胶囊摘掉时 OnEvent 立即擦除）。
   页已退出后宿主仍会旁路通知原生列表行事件与列表区 RESIZE；这些不属于自绘页，
   不能喂给残留 VM（旧脚本会按旧几何判原生行内坐标，命中错误索引并 files.select）。 */
bool ChartPageActive(XjsWindowToken window) {
    if (!window) return false;
    std::lock_guard<std::mutex> lk(g_pageMu);
    auto it = g_pageScript.find(window);
    return it != g_pageScript.end() && !it->second.empty();
}


/* ---------------- 路径 / 文件小工具 ---------------- */

std::string ModuleDir() {
#if defined(_WIN32)
    HMODULE hm = nullptr;
    if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(&ModuleDir), &hm) ||
        !hm)
        return {};
    wchar_t buf[MAX_PATH] = {};
    const DWORD n = ::GetModuleFileNameW(hm, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    std::string u8;
    const int need = WideCharToMultiByte(CP_UTF8, 0, buf, int(n), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    u8.resize(size_t(need));
    WideCharToMultiByte(CP_UTF8, 0, buf, int(n), &u8[0], need, nullptr, nullptr);
    const size_t pos = u8.find_last_of("\\/");
    return pos == std::string::npos ? std::string() : u8.substr(0, pos);
#else
    Dl_info info;
    if (!::dladdr(reinterpret_cast<void*>(&ModuleDir), &info) || !info.dli_fname) return {};
    std::string s(info.dli_fname);
    const size_t pos = s.find_last_of('/');
    return pos == std::string::npos ? std::string() : s.substr(0, pos);
#endif
}

/* 全插件路径一律 UTF-8 存字符串；进 std::filesystem / fstream 前转宽/原生编码
   （Windows 的 fs::path(std::string) 按 ANSI 代码页解释，含中文的安装路径会变乱码）。 */
fs::path FsPath(const std::string& utf8) {
#if defined(_WIN32)
    if (utf8.empty()) return fs::path();
    const int need = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), int(utf8.size()), nullptr, 0);
    if (need <= 0) return fs::path();
    std::wstring w(size_t(need), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), int(utf8.size()), &w[0], need);
    return fs::path(w);
#else
    return fs::path(utf8);
#endif
}

std::string PathToUtf8(const fs::path& p) {
#if defined(_WIN32)
    const std::wstring w = p.wstring();
    if (w.empty()) return {};
    const int need = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0,
                                         nullptr, nullptr);
    if (need <= 0) return {};
    std::string s(size_t(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), &s[0], need, nullptr, nullptr);
    return s;
#else
    return p.string();
#endif
}

bool WriteTextFile(const std::string& path, const std::string& data) {
    std::ofstream f(FsPath(path), std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(data.data(), std::streamsize(data.size()));
    return f.good();
}

bool ReadTextFile(const std::string& path, std::string* out) {
    std::ifstream f(FsPath(path), std::ios::binary);
    if (!f) return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool FileExists(const std::string& path) {
    std::error_code ec;
    return fs::is_regular_file(FsPath(path), ec);
}

bool IsBadScriptName(const std::string& name) {
    if (name.empty() || name.size() > 120) return true;
    if (name == "." || name == "..") return true;
    for (char c : name) {
        if (c == '/' || c == '\\' || c == ':' || c == '\0') return true;
        if (c == '?' || c == '*' || c == '"' || c == '<' || c == '>' || c == '|') return true;
    }
    return false;
}

uint64_t FileStamp(const std::string& path) {
    std::error_code ec;
    const fs::path p = FsPath(path);
    const auto t = fs::last_write_time(p, ec).time_since_epoch().count();
    const auto sz = fs::file_size(p, ec);
    return uint64_t(t) * 1000003ull ^ uint64_t(sz);
}

/* ---------------- 配置 / 窗口几何 ---------------- */

std::string CfgValue(const char* key, const std::string& def) {
    if (!g_cfgGet) return def;
    const int need = g_cfgGet(g_ctx, nullptr, 0);
    if (need <= 0) return def;
    std::string j(size_t(need) + 1, '\0');
    const int got = g_cfgGet(g_ctx, &j[0], need);
    if (got < 0) return def;
    j.resize(size_t(got));
    picojson::value v;
    if (!picojson::parse(v, j).empty() || !v.is<picojson::object>()) return def;
    const auto& o = v.get<picojson::object>();
    auto it = o.find(key);
    if (it == o.end()) return def;
    if (it->second.is<std::string>()) return it->second.get<std::string>();
    if (it->second.is<double>()) {
        char b[32];
        std::snprintf(b, sizeof(b), "%lld", static_cast<long long>(it->second.get<double>()));
        return b;
    }
    return def;
}

std::string TwoStepJson(int (*fn)(XjsPluginCtx*, char*, int)) {
    if (!fn) return {};
    const int need = fn(g_ctx, nullptr, 0);
    if (need <= 0) return {};
    std::string s(size_t(need) + 1, '\0');
    const int got = fn(g_ctx, &s[0], need);
    if (got < 0) return {};
    s.resize(size_t(got));
    return s;
}

std::vector<XjsWindowToken> EnumerateWindows() {
    std::vector<XjsWindowToken> out;
    if (!g_winEnum) return out;
    const int need = g_winEnum(g_ctx, nullptr, 0);
    if (need <= 0) return out;
    std::string s(size_t(need) + 1, '\0');
    const int got = g_winEnum(g_ctx, &s[0], need);
    if (got < 0) return out;
    s.resize(size_t(got));
    picojson::value v;
    if (!picojson::parse(v, s).empty() || !v.is<picojson::array>()) return out;
    for (const auto& el : v.get<picojson::array>()) {
        if (!el.is<picojson::object>()) continue;
        const auto& o = el.get<picojson::object>();
        auto it = o.find("令牌");
        if (it != o.end() && it->second.is<double>())
            out.push_back(static_cast<XjsWindowToken>(
                static_cast<unsigned long long>(it->second.get<double>())));
    }
    return out;
}

/* ---------------- 皮肤色板（供 Lua 全局 theme 表） ---------------- */

std::string JsonObjStr(const picojson::object& o, const char* key) {
    auto it = o.find(key);
    if (it == o.end() || !it->second.is<std::string>()) return {};
    return it->second.get<std::string>();
}

/* 解析 #RRGGBB 或 #AARRGGBB 取 RGB 分量 */
bool ParseHexRgb(const std::string& s, int* r, int* g, int* b) {
    if ((s.size() != 7 && s.size() != 9) || s[0] != '#') return false;
    const size_t off = (s.size() == 7) ? 1 : 3;
    auto hx = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    const int h[6] = {hx(s[off]), hx(s[off + 1]), hx(s[off + 2]),
                      hx(s[off + 3]), hx(s[off + 4]), hx(s[off + 5])};
    for (int v : h) if (v < 0) return false;
    *r = h[0] * 16 + h[1];
    *g = h[2] * 16 + h[3];
    *b = h[4] * 16 + h[5];
    return true;
}

/* 保留 RGB 替换 alpha，返回 Lua 颜色字面量 #AARRGGBB */
std::string HexWithAlpha(const std::string& s, int alpha) {
    int r = 0, g = 0, b = 0;
    if (!ParseHexRgb(s, &r, &g, &b)) return s;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02x%02x%02x%02x", alpha & 0xFF, r, g, b);
    return std::string(buf);
}

bool IsDarkHex(const std::string& s) {
    int r = 0, g = 0, b = 0;
    if (!ParseHexRgb(s, &r, &g, &b)) return false;
    return (0.2126 * r + 0.7152 * g + 0.0722 * b) < 127.5;
}

/* 读该窗的界面几何并换算成 DIP：window.layout 是物理像素，除以 dpi/96×zoom。 */
lc::Geometry QueryGeometry(XjsWindowToken window) {
    lc::Geometry g;
    if (!g_winLayout) return g;
    const int need = g_winLayout(g_ctx, window, nullptr, 0);
    if (need <= 0) return g;
    std::string j(size_t(need) + 1, '\0');
    const int got = g_winLayout(g_ctx, window, &j[0], need);
    if (got < 0) return g;
    j.resize(size_t(got));
    double scale = 1.0;
    if (g_host && g_host->GetSkinJsonOf) {
        const int sn = g_host->GetSkinJsonOf(g_ctx, window, nullptr, 0);
        if (sn > 0) {
            std::string sj(size_t(sn) + 1, '\0');
            const int sg = g_host->GetSkinJsonOf(g_ctx, window, &sj[0], sn);
            if (sg > 0) {
                sj.resize(size_t(sg));
                picojson::value sv;
                if (picojson::parse(sv, sj).empty() && sv.is<picojson::object>()) {
                    const auto& so = sv.get<picojson::object>();
                    auto dit = so.find("dpi");
                    auto zit = so.find("zoom");
                    const double dpi = (dit != so.end() && dit->second.is<double>())
                                           ? dit->second.get<double>() : 96.0;
                    const double zoom = (zit != so.end() && zit->second.is<double>())
                                            ? zit->second.get<double>() : 1.0;
                    if (dpi > 0 && zoom > 0) scale = (dpi / 96.0) * zoom;

                    /* 完整皮肤色板；旧宿主缺的字段用同族/旧七色兜底，避免脚本读到 nil */
                    auto pick = [&](const char* key, const std::string& fb) {
                        const std::string v = JsonObjStr(so, key);
                        return v.empty() ? fb : v;
                    };
                    const std::string bg1 = pick("bg1", "#000000");
                    const std::string bg2 = pick("bg2", bg1);
                    const std::string panel = pick("panel", bg2);
                    const std::string panel2 = pick("panel2", panel);
                    const std::string line = pick("line", panel2);
                    const std::string border = pick("border", line);
                    const std::string borderStrong = pick("borderStrong", border);
                    const std::string text = pick("text", "#ffffff");
                    const std::string dim = pick("dim", text);
                    const std::string textDim = pick("textDim", dim);
                    const std::string textFaint = pick("textFaint", textDim);
                    const std::string snippet = pick("snippet", textDim);
                    const std::string accent = pick("accent", text);
                    const std::string accent2 = pick("accent2", accent);
                    const std::string accentSoft = pick("accentSoft", HexWithAlpha(accent, 0x26));
                    const std::string ok = pick("ok", accent);
                    const std::string okSoft = pick("okSoft", accentSoft);
                    const std::string err = pick("err", accent);
                    const std::string errSoft = pick("errSoft", accentSoft);
                    const std::string warn = pick("warn", accent);
                    const std::string rowHover = pick("rowHover", panel2);
                    const std::string hl = pick("hl", accent);
                    const std::string hlBg = pick("hlBg", accentSoft);
                    const std::string timeBadge = pick("timeBadge", accentSoft);
                    const std::string menuBg = pick("menuBg", panel);
                    const std::string driveTrack = pick("driveTrack", border);
                    const std::string zebra = pick("zebra", panel2);
                    g.themeColors.clear();
                    auto put = [&](const char* key, const std::string& val) {
                        g.themeColors.emplace_back(key, val);
                    };
                    put("bg1", bg1); put("bg2", bg2); put("panel", panel); put("panel2", panel2);
                    put("border", border); put("borderStrong", borderStrong);
                    put("text", text); put("textDim", textDim); put("textFaint", textFaint);
                    put("snippet", snippet); put("accent", accent); put("accent2", accent2);
                    put("accentSoft", accentSoft); put("ok", ok); put("okSoft", okSoft);
                    put("err", err); put("errSoft", errSoft); put("warn", warn);
                    put("hl", hl); put("hlBg", hlBg); put("rowHover", rowHover);
                    put("timeBadge", timeBadge); put("menuBg", menuBg);
                    put("driveTrack", driveTrack); put("zebra", zebra);
                    g.skinDark = IsDarkHex(bg1);
                }
            }
        }
    }
    picojson::value v;
    if (!picojson::parse(v, j).empty() || !v.is<picojson::object>()) return g;
    const auto& o = v.get<picojson::object>();
    auto lit = o.find("列表");
    if (lit == o.end() || !lit->second.is<picojson::object>()) return g;
    const auto& L = lit->second.get<picojson::object>();
    double w = 0, h = 0, rh = 0, hw = 0, hh = 0;
    /* 整块自绘页画布 = 列表整块区域（含右侧/底部滚动条带）：与 PaintList 传入的
       m_L.list bounds 同尺寸，脚本铺底可盖满整个面板；行内容仍按视口虚拟绘制。 */
    auto rit = L.find("区域");
    if (rit != L.end() && rit->second.is<picojson::array>()) {
        const auto& a = rit->second.get<picojson::array>();
        if (a.size() >= 4 && a[0].is<double>() && a[1].is<double>() &&
            a[2].is<double>() && a[3].is<double>()) {
            w = a[2].get<double>() - a[0].get<double>();
            h = a[3].get<double>() - a[1].get<double>();
        }
    }
    auto hit = L.find("行高");
    if (hit != L.end() && hit->second.is<double>()) rh = hit->second.get<double>();
    auto hdr = L.find("表头");
    if (hdr != L.end() && hdr->second.is<picojson::array>()) {
        const auto& a = hdr->second.get<picojson::array>();
        if (a.size() >= 4 && a[0].is<double>() && a[1].is<double>() &&
            a[2].is<double>() && a[3].is<double>()) {
            hw = a[2].get<double>() - a[0].get<double>();
            hh = a[3].get<double>() - a[1].get<double>();
        }
    }
    /* 读布局 JSON 顶层的四元矩形 [l,t,r,b] 尺寸; 缺失/空返回 0 */
auto RectSizeOf = [&o](const char* key, double& ow, double& oh) {
        auto it = o.find(key);
        if (it == o.end() || !it->second.is<picojson::array>()) return;
        const auto& a = it->second.get<picojson::array>();
        if (a.size() >= 4 && a[0].is<double>() && a[1].is<double>() &&
            a[2].is<double>() && a[3].is<double>())
            ow = a[2].get<double>() - a[0].get<double>(),
            oh = a[3].get<double>() - a[1].get<double>();
    };
    if (scale <= 0) scale = 1.0;
    g.viewW = float(w / scale);
    g.viewH = float(h / scale);
    g.rowW = g.viewW;
    g.rowH = float(rh / scale);
    g.headW = float(hw / scale);
    g.headH = float(hh / scale);
    /* 预览面板内容区 (标题栏下方 body; 面板未开/被接管时为零) 与侧栏 (收起时为零)：
       供 view.previewOpen/previewWidth/previewHeight 与 view.sidebarOpen/sidebarWidth/sidebarHeight，
       也决定 draw.preview / draw.sidebar 是否处于有效尺寸。 */
    double pw = 0, ph = 0, sw = 0, sh = 0;
    RectSizeOf("预览内容", pw, ph);
    RectSizeOf("侧栏", sw, sh);
    g.previewOpen = pw > 0.5 && ph > 0.5;
    g.previewW = g.previewOpen ? float(pw / scale) : 0.0f;
    g.previewH = g.previewOpen ? float(ph / scale) : 0.0f;
    g.sidebarOpen = sw > 0.5 && sh > 0.5;
    g.sidebarW = g.sidebarOpen ? float(sw / scale) : 0.0f;
    g.sidebarH = g.sidebarOpen ? float(sh / scale) : 0.0f;
    return g;
}

/* ---------------- worker 队列与发布缓存 ---------------- */

enum class JobKind { Run, Event, Reset };
struct Job {
    JobKind kind = JobKind::Run;
    XjsWindowToken token = 0;
    xjs_result* result = nullptr;
    lc::Geometry geom;
    std::shared_ptr<std::atomic<bool>> cancel;
    std::vector<XjsWindowToken> alive;
    std::string scriptName;   /* Run: 本轮脚本 (@图表: 胶囊选中的页脚本; 空 = 不跑脚本) */
    unsigned long long watchGen = 0;   /* Run: 本轮图表页代际（订阅上报防旧 job 迟到） */
    lc::EventInput ev;        /* Event */
};

/* worker 线程独占的每窗口状态（常驻 VM + 最近几何/结果，事件重绘时复用） */
struct WinState {
    lc::WinVm vm;
    lc::Geometry geom;
    xjs_result* result = nullptr;
};

/* 定时事件 (ui.after)：只在 worker 线程访问，按到期时间最早优先派发；结果失效/页退出自动丢弃 */
struct TimerJob {
    std::chrono::steady_clock::time_point due;
    XjsWindowToken token = 0;
    xjs_result* result = nullptr;
    std::string id;
};

std::mutex g_mu;
std::condition_variable g_cv;
std::deque<Job> g_jobs;
std::vector<TimerJob> g_timers;
std::unordered_map<XjsWindowToken, std::shared_ptr<std::atomic<bool>>> g_activeCancel;
bool g_stop = false;
std::thread g_worker;

/* 把本轮脚本 ui.after 请求转成定时事件；ok=false 时只清空不排队 (脚本出错/取消) */
void ScheduleAfterReqs(XjsWindowToken token, xjs_result* res, lc::WinVm& vm, bool ok) {
    std::vector<lc::AfterRequest> reqs = std::move(vm.afterReqs);
    vm.afterReqs.clear();
    if (!ok || !res || reqs.empty()) return;
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(g_mu);
    for (const lc::AfterRequest& r : reqs) {
        if (g_timers.size() >= 512) break;   /* 全局上限：防脚本失控堆积 */
        TimerJob tj;
        tj.due = now + std::chrono::milliseconds(r.ms);
        tj.token = token;
        tj.result = res;
        tj.id = r.id;
        g_timers.push_back(std::move(tj));
    }
}

/* 新搜索/窗口退出时清掉该窗待触发定时器，避免旧结果/旧脚本的延时帧回来 */
void CancelTokenTimersLocked(XjsWindowToken token) {
    for (auto it = g_timers.begin(); it != g_timers.end();) {
        if (it->token == token) it = g_timers.erase(it);
        else ++it;
    }
}

std::mutex g_pubMu;
std::unordered_map<XjsWindowToken, std::shared_ptr<const lc::ChartData>> g_pub;
/* 各窗当前自绘页滚动偏移 (UI 线程在 InputCb/OnEvent 更新, PaintCb 读; 同 g_pubMu 保护) */
std::unordered_map<XjsWindowToken, double> g_curScrollY;
/* 各窗有滚动事件等待 worker 回新帧 (同 g_pubMu 保护): 只在这段等待期把旧快照冻结在原屏幕位置；
   不处理 scroll 的脚本不会产出新帧，worker 结束后清掉标记并重绘，旧快照立即按宿主平移正常滚动。 */
std::unordered_map<XjsWindowToken, bool> g_scrollPending;

/* 数据订阅域与“必要时才刷新”状态：
   - g_winWatch: 每窗脚本通过 files.watch 声明并已上报的订阅域 + 数据游标（worker 写、UI 读，g_watchMu 保护）
   - g_dataPending: 窗口隐藏/最小化期间收到 SYNC 只记 pending，恢复绘制时补刷（UI 线程，g_watchMu 保护）
   - g_watchCallMu: 串行化上报顺序（worker / UI 两线程都会调 RefreshHostWatchState） */
struct WindowWatch {
    bool active = false;
    bool all = true;
    std::vector<std::string> roots;
    long long epoch = 0;
    long long revision = 0;
    bool cursorValid = false;
};
std::mutex g_watchCallMu;
std::mutex g_watchMu;
std::unordered_map<XjsWindowToken, WindowWatch> g_winWatch;
std::unordered_map<XjsWindowToken, bool> g_dataPending;
/* 每窗当前图表页代际（UI 线程 roll；g_watchMu 保护）。同窗新一轮搜索/退出时递增，
   worker 里旧 job 的迟到 PublishWindowWatch（vm.watchGen 不匹配）直接丢弃，不能把
   旧脚本的订阅域/游标重新覆盖回去。 */
std::atomic<unsigned long long> g_watchGenSeq{0};
std::unordered_map<XjsWindowToken, unsigned long long> g_winWatchGen;
unsigned long long BumpWindowWatchGen(XjsWindowToken token) {
    if (!token) return 0;
    const unsigned long long gen = g_watchGenSeq.fetch_add(1) + 1;
    std::lock_guard<std::mutex> lk(g_watchMu);
    g_winWatchGen[token] = gen;
    return gen;
}
void RefreshHostWatchState(long long sinceEpoch = -1, long long sinceRevision = -1,
                           bool hasCursor = false);
void ClearAllWindowWatch();
void ForgetWindowWatch(XjsWindowToken token);
void PublishWindowWatch(XjsWindowToken token, lc::WinVm& vm);
void PruneWindowWatches(XjsWindowToken current, const std::vector<XjsWindowToken>& alive);
bool TriggerDataEvent(XjsWindowToken token);

struct RepaintReq { XjsWindowToken token = 0; };

int UiRepaint(void* p) {
    std::unique_ptr<RepaintReq> req(static_cast<RepaintReq*>(p));
    if (g_listPaint && req->token) g_listPaint->Repaint(g_ctx, req->token);
    return 1;
}

void PostRepaint(XjsWindowToken token) {
    if (!g_uiPost || !token) return;
    RepaintReq* req = new RepaintReq{token};
    const int rc = g_uiPost(g_ctx, &UiRepaint, req, 3000);
    if (rc <= 0) delete req;   /* 没送达/超时：自释放；送达则 UiRepaint 里释放 */
}

void Publish(XjsWindowToken token, std::shared_ptr<const lc::ChartData> data) {
    {
        std::lock_guard<std::mutex> lk(g_pubMu);
        g_pub[token] = std::move(data);
    }
    PostRepaint(token);
}

/* worker 处理完一条事件后调用: 若该窗队列里已无更新的滚动事件，解除“等待滚动新帧”冻结并重绘。
   检查队列与清标记在同一把 g_mu 下完成，避免刚入队的滚动事件被误清标记。 */
void ClearScrollPendingIfIdle(XjsWindowToken token) {
    if (!token) return;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        bool queued = false;
        for (const Job& j : g_jobs) {
            if (j.kind == JobKind::Event && j.token == token &&
                j.ev.kind == XJS_LIST_INPUT_SCROLL) {
                queued = true;
                break;
            }
        }
        if (!queued) {
            std::lock_guard<std::mutex> plk(g_pubMu);
            auto it = g_scrollPending.find(token);
            if (it != g_scrollPending.end()) {
                g_scrollPending.erase(it);
                changed = true;
            }
        }
    }
    if (changed) PostRepaint(token);
}

/* ---------------- 长扫描进度占位 (worker 写, UI 绘制读) ---------------- */

struct ProgressState {
    std::string label;
    long long done = 0;
    long long total = 0;
    long long elapsedMs = 0;
};
std::mutex g_progMu;
std::unordered_map<XjsWindowToken, ProgressState> g_progress;

bool GetProgress(XjsWindowToken token, ProgressState* out) {
    std::lock_guard<std::mutex> lk(g_progMu);
    auto it = g_progress.find(token);
    if (it == g_progress.end()) return false;
    if (out) *out = it->second;
    return true;
}

void ClearProgress(XjsWindowToken token) {
    std::lock_guard<std::mutex> lk(g_progMu);
    g_progress.erase(token);
}

/* 通用脚本运行进度回调 (worker): 任意脚本超 ~120ms 都会回调；更新进度快照 + 请 UI 线程重绘 */
void ProgressFromWorker(void*, uint64_t token, const std::string& label, long long done,
                        long long total, long long elapsedMs) {
    if (!token) return;
    {
        std::lock_guard<std::mutex> lk(g_progMu);
        g_progress[static_cast<XjsWindowToken>(token)] =
            ProgressState{label, done, total, elapsedMs};
    }
    if (!g_uiPost) return;
    RepaintReq* req = new RepaintReq{static_cast<XjsWindowToken>(token)};
    const int rc = g_uiPost(g_ctx, &UiRepaint, req, 3000);
    if (rc <= 0) delete req;   /* 没送达/超时：自释放；送达则 UiRepaint 里释放 */
}

/* ---------------- 内置种子同步：升级自动跟进未改动的脚本，用户自改的不覆盖 ---------------- */

uint64_t FnHash(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

std::string HashHex(const std::string& s) {
    char b[24];
    std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(FnHash(s)));
    return b;
}

bool IsSeedScriptName(const std::string& name) {
    for (const auto& e : lcseeds::kEntries)
        if (name == e.name) return true;
    return false;
}

std::string SeedsDisabledPath() { return PathToUtf8(FsPath(g_dataDir) / ".seeds.disabled"); }

std::set<std::string> LoadDisabledSeeds() {
    std::set<std::string> out;
    std::string st;
    if (!ReadTextFile(SeedsDisabledPath(), &st)) return out;
    size_t pos = 0;
    while (pos < st.size()) {
        const size_t nl = st.find('\n', pos);
        std::string line = st.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = (nl == std::string::npos) ? st.size() : nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) out.insert(line);
    }
    return out;
}

void SaveDisabledSeeds(const std::set<std::string>& names) {
    std::string out;
    for (const std::string& n : names) out += n + "\n";
    if (out.empty()) {
        std::error_code ec;
        fs::remove(FsPath(SeedsDisabledPath()), ec);
    } else {
        WriteTextFile(SeedsDisabledPath(), out);
    }
}

void DisableSeedScript(const std::string& name) {
    if (!IsSeedScriptName(name)) return;
    std::set<std::string> d = LoadDisabledSeeds();
    d.insert(name);
    SaveDisabledSeeds(d);
}

void RemoveSeedStateEntry(const std::string& name) {
    const std::string statePath = PathToUtf8(FsPath(g_dataDir) / ".seeds.state");
    std::string st;
    if (!ReadTextFile(statePath, &st)) return;
    std::string out;
    size_t pos = 0;
    while (pos < st.size()) {
        const size_t nl = st.find('\n', pos);
        const std::string line = st.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = (nl == std::string::npos) ? st.size() : nl + 1;
        if (line.rfind(name + "\t", 0) != 0 && !line.empty()) out += line + "\n";
    }
    WriteTextFile(statePath, out);
}

/* 规则：
   - force = true：用最新内置种子强制覆盖所有内置脚本（用户自建 .lua 不动），并清空"用户删除过"标记。
   - 用户删除过内置脚本（.seeds.disabled）：文件仍不存在就保持不释放；用户自己又放回来则按存在处理。
   - 文件不存在：释放并记录哈希。
   - 文件存在且磁盘内容哈希 == 上次插件写入哈希（用户未改）：自动升级为最新内置脚本。
   - 文件存在但哈希与记录不符（用户改过）：保留用户版本，不动。
   - 状态文件无记录但文件已存在（旧版首次升级上来）：不覆盖，把当前磁盘哈希记为基线，
     这样后续插件再升级时只要用户没改过即可自动跟进。
   - 内置种子被移除（新版本不再内置）：若上次记录的哈希与磁盘一致（用户未改过）就删除，
     用户改过的版本保留；用户自建脚本从未进过状态文件，不受影响。 */
void SyncSeeds(bool force) {
    std::set<std::string> disabled = LoadDisabledSeeds();
    if (force) disabled.clear();
    std::unordered_map<std::string, std::string> oldHash;
    const std::string statePath = PathToUtf8(FsPath(g_dataDir) / ".seeds.state");
    std::string st;
    if (ReadTextFile(statePath, &st)) {
        size_t pos = 0;
        while (pos < st.size()) {
            const size_t nl = st.find('\n', pos);
            const std::string line = st.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            pos = (nl == std::string::npos) ? st.size() : nl + 1;
            const size_t tab = line.find('\t');
            if (tab != std::string::npos && tab > 0)
                oldHash[line.substr(0, tab)] = line.substr(tab + 1);
        }
    }
    std::string newState;
    std::unordered_map<std::string, char> present;
    for (const auto& e : lcseeds::kEntries) {
        const std::string name = e.name;
        const std::string body = e.body;
        const std::string p = PathToUtf8(FsPath(g_scriptsDir) / FsPath(name));
        const std::string newH = HashHex(body);
        present[name] = 1;
        if (disabled.count(name)) {
            if (!FileExists(p)) continue;   /* 用户删过的内置脚本：不自动恢复 */
            disabled.erase(name);           /* 用户自己放回来了：当普通文件接管 */
        }
        if (force || !FileExists(p)) {
            if (WriteTextFile(p, body))
                newState += name + "\t" + newH + "\n";
            continue;
        }
        std::string cur;
        ReadTextFile(p, &cur);
        const std::string curH = HashHex(cur);
        auto it = oldHash.find(name);
        if (it != oldHash.end()) {
            if (curH == it->second) {
                if (cur != body) WriteTextFile(p, body);
                newState += name + "\t" + newH + "\n";
            } else {
                newState += name + "\t" + it->second + "\n";
            }
        } else {
            newState += name + "\t" + curH + "\n";
        }
    }
    for (const auto& kv : oldHash) {
        if (present.count(kv.first)) continue;
        const std::string p = PathToUtf8(FsPath(g_scriptsDir) / FsPath(kv.first));
        std::string cur;
        if (!FileExists(p) || !ReadTextFile(p, &cur)) continue;
        if (HashHex(cur) == kv.second) {
            std::error_code ec;
            fs::remove(FsPath(p), ec);
        }
    }
    WriteTextFile(statePath, newState);
    SaveDisabledSeeds(disabled);
}

void ResetAll() {
    ClearAllWindowWatch();
    {
        std::lock_guard<std::mutex> lk(g_pageMu);
        g_pageScript.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_progMu);
        g_progress.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_pubMu);
        g_pub.clear();
        g_curScrollY.clear();
        g_scrollPending.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (auto& kv : g_activeCancel)
            if (kv.second) kv.second->store(true);
        Job job;
        job.kind = JobKind::Reset;
        g_jobs.push_back(std::move(job));
    }
    g_cv.notify_one();
    for (XjsWindowToken t : EnumerateWindows())
        if (g_listPaint) g_listPaint->Repaint(g_ctx, t);
}

int ConfigTimeoutMs() {
    const std::string ts = CfgValue("超时毫秒", "5000");
    const int v = std::atoi(ts.c_str());
    return (v >= 100 && v <= 60000) ? v : 5000;
}

/* ---------------- 脚本用户设置 / 脚本管理（详情页动态配置行 + 执行前全局注入） ---------------- */

struct ScriptFieldInfo {
    std::string type;      /* 文本 / 多行 / 整数 / 开关 / 下拉 / 分段 / 滑条 */
    std::string key;
    std::string label;
    std::string desc;
    std::string def;       /* 存储形字符串：开关 "1"/"0"，数字十进制，其余原文 */
    int minV = 0;
    int maxV = 999999;
    int step = 1;
    int lines = 4;
    std::vector<std::pair<std::string, std::string>> options;   /* {标签, 值} */
};

std::mutex g_schemaMu;
struct SchemaCacheEntry {
    uint64_t stamp = 0;
    std::string path;
    std::string json = "[]";
};
std::unordered_map<std::string, SchemaCacheEntry> g_schemaCache;
std::mutex g_settingsMu;

std::string ScriptFilePath(const std::string& name) {
    return PathToUtf8(FsPath(g_scriptsDir) / FsPath(name));
}

bool EndsWithLuaName(const std::string& name) {
    if (name.size() < 5) return false;   /* 至少 "a.lua" */
    std::string tail = name.substr(name.size() - 4);
    for (char& c : tail) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return tail == ".lua";
}

std::string ScriptSchemaFor(const std::string& name, const std::string& path) {
    const uint64_t stamp = FileStamp(path);
    {
        std::lock_guard<std::mutex> lk(g_schemaMu);
        auto it = g_schemaCache.find(name);
        if (it != g_schemaCache.end() && it->second.stamp == stamp && it->second.path == path)
            return it->second.json;
    }
    std::string src;
    std::string json = "[]";
    if (ReadTextFile(path, &src) && src.find("settings") != std::string::npos)
        json = lc::ProbeSettingsSchema(src);
    {
        std::lock_guard<std::mutex> lk(g_schemaMu);
        g_schemaCache[name] = SchemaCacheEntry{stamp, path, json};
    }
    return json;
}

std::string PicoFieldString(const picojson::object& o, const char* key) {
    auto it = o.find(key);
    if (it == o.end()) return {};
    if (it->second.is<std::string>()) return it->second.get<std::string>();
    return {};
}

std::vector<ScriptFieldInfo> ParseScriptSchema(const std::string& schemaJson) {
    std::vector<ScriptFieldInfo> out;
    picojson::value v;
    if (!schemaJson.empty() && !picojson::parse(v, schemaJson).empty()) return out;
    if (!v.is<picojson::array>()) return out;
    for (const picojson::value& rv : v.get<picojson::array>()) {
        if (!rv.is<picojson::object>()) continue;
        const auto& ro = rv.get<picojson::object>();
        ScriptFieldInfo f;
        f.type = PicoFieldString(ro, "类型");
        f.key = PicoFieldString(ro, "键");
        f.label = PicoFieldString(ro, "名称");
        f.desc = PicoFieldString(ro, "说明");
        f.def = PicoFieldString(ro, "默认");
        if (f.key.empty() || f.type.empty()) continue;
        if (f.label.empty()) f.label = f.key;
        auto nit = ro.find("最小");
        if (nit != ro.end() && nit->second.is<double>()) f.minV = int(nit->second.get<double>());
        nit = ro.find("最大");
        if (nit != ro.end() && nit->second.is<double>()) f.maxV = int(nit->second.get<double>());
        nit = ro.find("步进");
        if (nit != ro.end() && nit->second.is<double>()) f.step = int(nit->second.get<double>());
        nit = ro.find("行数");
        if (nit != ro.end() && nit->second.is<double>()) f.lines = int(nit->second.get<double>());
        if (f.step < 1) f.step = 1;
        if (f.lines < 2) f.lines = 2;
        if (f.lines > 12) f.lines = 12;
        auto oit = ro.find("选项");
        if (oit != ro.end() && oit->second.is<picojson::array>()) {
            for (const picojson::value& ov : oit->second.get<picojson::array>()) {
                if (!ov.is<picojson::object>()) continue;
                const auto& oo = ov.get<picojson::object>();
                std::string label = PicoFieldString(oo, "标签");
                std::string val = PicoFieldString(oo, "值");
                if (val.empty()) val = label;
                if (label.empty()) label = val;
                if (!val.empty()) f.options.emplace_back(label, val);
            }
        }
        out.push_back(std::move(f));
    }
    return out;
}

bool ParseFieldInt(const std::string& raw, long long* out) {
    std::string s;
    for (char c : raw) if (c != ' ' && c != '\t' && c != '\r' && c != '\n') s.push_back(c);
    if (s.empty()) return false;
    char* end = nullptr;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    if (!end || *end != '\0') return false;
    *out = v;
    return true;
}

bool SwitchStringTrue(const std::string& raw) {
    std::string v;
    for (char c : raw) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        v.push_back(char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
    }
    return v == "1" || v == "true" || v == "on" || v == "yes" || v == "开" || v == "是" ||
           v == "enabled";
}

bool ValidateFieldString(const ScriptFieldInfo& f, const std::string& raw, picojson::value* nativeOut,
                         std::string* canonicalOut, std::string* err) {
    if (f.type == "开关") {
        std::string v;
        for (char c : raw) {
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
            v.push_back(char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
        }
        bool on = false;
        if (v == "1" || v == "true" || v == "on" || v == "yes" || v == "开" || v == "是" || v == "enabled")
            on = true;
        else if (v == "0" || v == "false" || v == "off" || v == "no" || v == "关" || v == "否" ||
                 v == "disabled" || v.empty())
            on = false;
        else {
            if (err) *err = "开关只能填 0 或 1";
            return false;
        }
        if (nativeOut) *nativeOut = picojson::value(on);
        if (canonicalOut) *canonicalOut = on ? "1" : "0";
        return true;
    }
    if (f.type == "整数" || f.type == "滑条") {
        long long v = 0;
        if (!ParseFieldInt(raw, &v)) {
            if (err) *err = "请输入整数";
            return false;
        }
        if (v < f.minV || v > f.maxV) {
            if (err) *err = "取值需在 " + std::to_string(f.minV) + " ~ " + std::to_string(f.maxV) + " 之间";
            return false;
        }
        if (nativeOut) *nativeOut = picojson::value(static_cast<double>(v));
        if (canonicalOut) *canonicalOut = std::to_string(v);
        return true;
    }
    if (f.type == "下拉" || f.type == "分段") {
        for (const auto& op : f.options) {
            if (op.second == raw) {
                if (nativeOut) *nativeOut = picojson::value(op.second);
                if (canonicalOut) *canonicalOut = op.second;
                return true;
            }
        }
        if (err) *err = "不在可选范围内";
        return false;
    }
    if (raw.size() > 4096) {
        if (err) *err = "文本过长 (最多 4096 字节)";
        return false;
    }
    if (nativeOut) *nativeOut = picojson::value(raw);
    if (canonicalOut) *canonicalOut = raw;
    return true;
}

bool StoredValueToField(const ScriptFieldInfo& f, const picojson::value& stored, picojson::value* nativeOut,
                        std::string* canonicalOut) {
    if (stored.is<bool>()) return ValidateFieldString(f, stored.get<bool>() ? "1" : "0", nativeOut, canonicalOut, nullptr);
    if (stored.is<double>()) {
        char b[64];
        const double d = stored.get<double>();
        if (std::floor(d) == d) std::snprintf(b, sizeof(b), "%lld", static_cast<long long>(d));
        else std::snprintf(b, sizeof(b), "%.15g", d);
        return ValidateFieldString(f, b, nativeOut, canonicalOut, nullptr);
    }
    if (stored.is<std::string>())
        return ValidateFieldString(f, stored.get<std::string>(), nativeOut, canonicalOut, nullptr);
    return false;
}

std::string ScriptSettingsPath() { return PathToUtf8(FsPath(g_dataDir) / "script_settings.json"); }

picojson::object LoadScriptSettingsLocked() {
    picojson::object out;
    std::string s;
    if (!ReadTextFile(ScriptSettingsPath(), &s)) return out;
    picojson::value v;
    if (!picojson::parse(v, s).empty() || !v.is<picojson::object>()) return out;
    return v.get<picojson::object>();
}

bool SaveScriptSettingsLocked(const picojson::object& all) {
    return WriteTextFile(ScriptSettingsPath(), picojson::value(all).serialize());
}

picojson::object LoadScriptSettings() {
    std::lock_guard<std::mutex> lk(g_settingsMu);
    return LoadScriptSettingsLocked();
}

std::string BuildRuntimeConfigJson(const std::string& scriptName) {
    if (scriptName.empty() || IsBadScriptName(scriptName)) return "{}";
    const std::string path = ScriptFilePath(scriptName);
    if (!FileExists(path)) return "{}";
    const std::vector<ScriptFieldInfo> fields = ParseScriptSchema(ScriptSchemaFor(scriptName, path));
    if (fields.empty()) return "{}";
    const picojson::object all = LoadScriptSettings();
    const picojson::object* saved = nullptr;
    auto sit = all.find(scriptName);
    if (sit != all.end() && sit->second.is<picojson::object>()) saved = &sit->second.get<picojson::object>();
    picojson::object out;
    for (const ScriptFieldInfo& f : fields) {
        picojson::value native;
        std::string canonical;
        bool ok = false;
        if (saved) {
            auto vit = saved->find(f.key);
            if (vit != saved->end()) ok = StoredValueToField(f, vit->second, &native, &canonical);
        }
        if (!ok) ok = ValidateFieldString(f, f.def, &native, &canonical, nullptr);
        if (ok) out[f.key] = native;
    }
    return picojson::value(out).serialize();
}

std::vector<std::string> ListScriptNames() {
    std::vector<std::string> names;
    std::error_code ec;
    const fs::path dir = FsPath(g_scriptsDir);
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ec2;
        if (!it->is_regular_file(ec2)) continue;
        const std::string name = PathToUtf8(it->path().filename());
        if (IsBadScriptName(name) || !EndsWithLuaName(name)) continue;
        names.push_back(name);
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::string DynamicConfigReadJson() {
    picojson::object resp;
    picojson::array rows;
    picojson::object values;
    const std::vector<std::string> names = ListScriptNames();
    if (names.empty()) {
        picojson::object row;
        row["类型"] = picojson::value("信息");
        row["名称"] = picojson::value("暂无脚本");
        row["说明"] = picojson::value("脚本目录是空的。可以点上方「恢复内置脚本」找回官方示例，或把 .lua 文件放进脚本目录。");
        rows.push_back(picojson::value(row));
    } else {
        {
            picojson::object grp;
            grp["类型"] = picojson::value("分组");
            grp["名称"] = picojson::value("脚本管理（" + std::to_string(names.size()) + " 个）");
            rows.push_back(picojson::value(grp));
        }
        for (const std::string& name : names) {
            const bool seed = IsSeedScriptName(name);
            picojson::object row;
            row["类型"] = picojson::value("按钮");
            row["名称"] = picojson::value(name);
            row["按钮文字"] = picojson::value("删除");
            row["标识"] = picojson::value("script_delete:" + name);
            row["说明"] = picojson::value(seed ? "官方内置脚本 · 删除后可用上方「恢复内置脚本」找回"
                                               : "你添加的脚本 · 删除后无法恢复，需要请先备份");
            row["确认标题"] = picojson::value("删除脚本");
            row["确认文字"] = picojson::value("确定删除脚本「" + name + "」吗？");
            row["确认说明"] = picojson::value(seed ? "删除后不会自动恢复；需要时可在上方点「恢复内置脚本」找回。"
                                                   : "这是你自己放置的脚本，删除后无法撤销。");
            rows.push_back(picojson::value(row));
        }
        const picojson::object allSettings = LoadScriptSettings();
        for (const std::string& name : names) {
            const std::string path = ScriptFilePath(name);
            const std::vector<ScriptFieldInfo> fields = ParseScriptSchema(ScriptSchemaFor(name, path));
            if (fields.empty()) continue;
            const picojson::object* saved = nullptr;
            auto sit = allSettings.find(name);
            if (sit != allSettings.end() && sit->second.is<picojson::object>())
                saved = &sit->second.get<picojson::object>();
            picojson::object grp;
            grp["类型"] = picojson::value("分组");
            grp["名称"] = picojson::value("脚本设置 · " + name);
            rows.push_back(picojson::value(grp));
            for (const ScriptFieldInfo& f : fields) {
                std::string canonical = f.def;
                if (saved) {
                    auto vit = saved->find(f.key);
                    if (vit != saved->end()) {
                        picojson::value native;
                        std::string c;
                        if (StoredValueToField(f, vit->second, &native, &c)) canonical = c;
                    }
                }
                const std::string dynKey = "lua:" + name + ":" + f.key;
                picojson::object row;
                row["类型"] = picojson::value(f.type);
                row["键"] = picojson::value(dynKey);
                row["名称"] = picojson::value(f.label);
                if (!f.desc.empty()) row["说明"] = picojson::value(f.desc);
                row["默认"] = picojson::value(canonical);
                if (f.type == "整数" || f.type == "滑条") {
                    row["最小"] = picojson::value(static_cast<double>(f.minV));
                    row["最大"] = picojson::value(static_cast<double>(f.maxV));
                    row["步进"] = picojson::value(static_cast<double>(f.step));
                }
                if (f.type == "多行") row["行数"] = picojson::value(static_cast<double>(f.lines));
                if (!f.options.empty()) {
                    picojson::array oa;
                    for (const auto& op : f.options) {
                        picojson::object oo;
                        oo["标签"] = picojson::value(op.first);
                        oo["值"] = picojson::value(op.second);
                        oa.push_back(picojson::value(oo));
                    }
                    row["选项"] = picojson::value(oa);
                }
                rows.push_back(picojson::value(row));
                values[dynKey] = picojson::value(canonical);
            }
        }
    }
    resp["配置"] = picojson::value(rows);
    resp["值"] = picojson::value(values);
    return picojson::value(resp).serialize();
}

std::string DynamicConfigSetJson(const std::string& dynKey, const std::string& rawValue) {
    picojson::object resp;
    auto fail = [&](const std::string& msg) {
        resp["成功"] = picojson::value(false);
        resp["错误"] = picojson::value(msg);
        return picojson::value(resp).serialize();
    };
    if (dynKey.rfind("lua:", 0) != 0) return fail("未知配置项");
    const std::string rest = dynKey.substr(4);
    const size_t sep = rest.find(':');
    if (sep == std::string::npos) return fail("未知配置项");
    const std::string name = rest.substr(0, sep);
    const std::string key = rest.substr(sep + 1);
    if (IsBadScriptName(name) || !EndsWithLuaName(name)) return fail("脚本名非法");
    const std::string path = ScriptFilePath(name);
    if (!FileExists(path)) return fail("脚本不存在或已被删除");
    const std::vector<ScriptFieldInfo> fields = ParseScriptSchema(ScriptSchemaFor(name, path));
    const ScriptFieldInfo* field = nullptr;
    for (const ScriptFieldInfo& f : fields)
        if (f.key == key) { field = &f; break; }
    if (!field) return fail("设置项不存在（脚本可能已修改或删除）");
    picojson::value native;
    std::string canonical;
    std::string err;
    if (!ValidateFieldString(*field, rawValue, &native, &canonical, &err))
        return fail(err.empty() ? "设置值非法" : err);
    std::lock_guard<std::mutex> lk(g_settingsMu);
    picojson::object all = LoadScriptSettingsLocked();
    picojson::object scriptObj;
    auto sit = all.find(name);
    if (sit != all.end() && sit->second.is<picojson::object>()) scriptObj = sit->second.get<picojson::object>();
    scriptObj[key] = native;
    all[name] = picojson::value(scriptObj);
    if (!SaveScriptSettingsLocked(all)) return fail("保存设置失败：无法写入数据目录");
    resp["成功"] = picojson::value(true);
    return picojson::value(resp).serialize();
}

std::string HandleDynamicConfigRequest(const char* reqJsonUtf8) {
    if (!reqJsonUtf8) return R"({"成功":false,"错误":"请求为空"})";
    picojson::value req;
    if (!picojson::parse(req, reqJsonUtf8).empty() || !req.is<picojson::object>())
        return R"({"成功":false,"错误":"请求格式错误"})";
    const auto& o = req.get<picojson::object>();
    const std::string action = PicoFieldString(o, "动作");
    if (action == "设值") {
        std::string val;
        auto vit = o.find("值");
        if (vit != o.end()) {
            if (vit->second.is<std::string>()) val = vit->second.get<std::string>();
            else if (vit->second.is<double>()) { picojson::value tmp = vit->second; val = tmp.serialize(); }
        }
        return DynamicConfigSetJson(PicoFieldString(o, "键"), val);
    }
    return DynamicConfigReadJson();
}

/* 宿主状态里的自绘页信息: 图表脚本 = 搜索框 @图表 胶囊值 (空 = 没有胶囊);
   图表滚动/图表内容高 = 整块自绘页当前滚动偏移与内容总高 (DIP)。 */
struct ChartWinInfo {
    std::string script;
    double scrollY = 0;
    double contentH = 0;
    bool visible = true;
    bool minimized = false;
};

ChartWinInfo QueryChartWindow(XjsWindowToken w) {
    ChartWinInfo out;
    if (!g_stateApi) return out;
    const int need = g_stateApi(g_ctx, w, nullptr, 0);
    if (need <= 0) return out;
    std::string s(size_t(need) + 1, '\0');
    const int got = g_stateApi(g_ctx, w, &s[0], need);
    if (got < 0) return out;
    s.resize(size_t(got));
    picojson::value v;
    if (!picojson::parse(v, s).empty() || !v.is<picojson::object>()) return out;
    const auto& o = v.get<picojson::object>();
    auto sit = o.find("图表脚本");
    if (sit != o.end() && sit->second.is<std::string>()) out.script = sit->second.get<std::string>();
    auto yit = o.find("图表滚动");
    if (yit != o.end() && yit->second.is<double>()) out.scrollY = yit->second.get<double>();
    auto hit = o.find("图表内容高");
    if (hit != o.end() && hit->second.is<double>()) out.contentH = hit->second.get<double>();
    auto vit = o.find("可见");
    if (vit != o.end() && vit->second.is<bool>()) out.visible = vit->second.get<bool>();
    auto mit = o.find("最小化");
    if (mit != o.end() && mit->second.is<bool>()) out.minimized = mit->second.get<bool>();
    return out;
}

/* ---------------- 数据订阅域上报（按需推送）；纯 UI 线程事件投递 ---------------- */

/* 把所有仍在图表页窗口的订阅域合并上报给宿主：任一窗关注全部 → all；否则路径根并集。
   没有活动订阅域时上报 enabled=false，宿主连 settle 定时器都不再起。 */
void RefreshHostWatchState(long long sinceEpoch, long long sinceRevision, bool hasCursor) {
    if (!g_dataWatch || !g_ctx) return;
    std::lock_guard<std::mutex> callLk(g_watchCallMu);
    bool any = false;
    bool all = false;
    std::vector<std::string> roots;
    {
        std::lock_guard<std::mutex> lk(g_watchMu);
        for (const auto& kv : g_winWatch) {
            const WindowWatch& w = kv.second;
            if (!w.active) continue;
            any = true;
            if (w.all) {
                all = true;
                break;
            }
            for (const std::string& r : w.roots) {
                bool dup = false;
                for (const std::string& have : roots) {
                    if (have == r) { dup = true; break; }
                }
                if (!dup) roots.push_back(r);
            }
        }
        if (any && !all && roots.empty()) all = true;
    }
    if (!any) {
        g_dataWatch(g_ctx, "{\"enabled\":false}");
        return;
    }
    picojson::object o;
    if (all) {
        o["all"] = picojson::value(true);
    } else {
        picojson::array arr;
        for (const std::string& r : roots) arr.push_back(picojson::value(r));
        o["paths"] = picojson::value(arr);
    }
    if (hasCursor) {
        o["epoch"] = picojson::value(static_cast<double>(sinceEpoch));
        o["revision"] = picojson::value(static_cast<double>(sinceRevision));
    }
    const std::string j = picojson::value(o).serialize();
    g_dataWatch(g_ctx, j.c_str());
}

/* worker 在 on_search / 事件跑完后上报本窗订阅域与已处理游标；
   游标用于兜底“搜索/事件执行期间又发生变化”——命中则宿主补一次派发，否则不唤醒。 */
void PublishWindowWatch(XjsWindowToken token, lc::WinVm& vm) {
    if (!token) return;
    const bool active = vm.hasOnEvent && ChartPageActive(token);
    long long epoch = vm.dataEpoch;
    long long revision = vm.dataRevision;
    const bool cursorValid = vm.dataCursorValid;
    {
        std::lock_guard<std::mutex> lk(g_watchMu);
        auto git = g_winWatchGen.find(token);
        const unsigned long long curGen = git == g_winWatchGen.end() ? 0 : git->second;
        if (vm.watchGen != curGen) {
            vm.watchDirty = false;   /* 旧搜索/旧页面的迟到上报：不覆盖当前页订阅 */
            return;
        }
        if (!active) {
            g_winWatch.erase(token);
        } else {
            WindowWatch w;
            w.active = true;
            w.all = vm.watchAll;
            w.roots = vm.watchRoots;
            w.epoch = epoch;
            w.revision = revision;
            w.cursorValid = cursorValid;
            g_winWatch[token] = std::move(w);
        }
    }
    vm.watchDirty = false;
    if (active)
        RefreshHostWatchState(epoch, revision, cursorValid);
    else
        RefreshHostWatchState();
}

void ForgetWindowWatch(XjsWindowToken token) {
    if (!token) return;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(g_watchMu);
        changed = g_winWatch.erase(token) > 0;
        changed = (g_dataPending.erase(token) > 0) || changed;
    }
    if (changed) RefreshHostWatchState();
}

void ClearAllWindowWatch() {
    {
        std::lock_guard<std::mutex> lk(g_watchMu);
        g_winWatch.clear();
        g_dataPending.clear();
        g_winWatchGen.clear();
    }
    if (g_dataWatch && g_ctx) {
        std::lock_guard<std::mutex> callLk(g_watchCallMu);
        g_dataWatch(g_ctx, "{\"enabled\":false}");
    }
}

void PruneWindowWatches(XjsWindowToken current, const std::vector<XjsWindowToken>& alive) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(g_watchMu);
        g_dataPending.erase(current);
        if (current && g_winWatch.erase(current) > 0) changed = true;
        for (auto it = g_winWatch.begin(); it != g_winWatch.end();) {
            if (std::find(alive.begin(), alive.end(), it->first) == alive.end()) {
                it = g_winWatch.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        for (auto it = g_dataPending.begin(); it != g_dataPending.end();) {
            if (std::find(alive.begin(), alive.end(), it->first) == alive.end())
                it = g_dataPending.erase(it);
            else
                ++it;
        }
    }
    if (changed) RefreshHostWatchState();
}

/* 把一条“数据变化”事件排给 worker（同窗未处理的旧 data 事件合并掉）；
   调用前已确认窗口可见，不会为隐藏窗口跑脚本。 */
bool PushDataEventJob(XjsWindowToken token, const ChartWinInfo& winInfo) {
    if (!g_winResultApi || !ChartPageActive(token)) return false;
    xjs_result* res = g_winResultApi(g_ctx, token);
    if (!res || !xjs_result_IsEffective(res)) return false;
    lc::Geometry geom = QueryGeometry(token);
    geom.scrollY = winInfo.scrollY;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (auto eit = g_jobs.begin(); eit != g_jobs.end();) {
            if (eit->kind == JobKind::Event && eit->token == token && eit->ev.dataEvent)
                eit = g_jobs.erase(eit);
            else
                ++eit;
        }
        Job job;
        job.kind = JobKind::Event;
        job.token = token;
        job.result = res;
        job.geom = geom;
        job.cancel = cancel;
        job.ev.dataEvent = true;
        job.ev.scope = XJS_PAINT_SCOPE_BLOCK;
        job.ev.scrollY = geom.scrollY;
        g_jobs.push_back(std::move(job));
    }
    {
        std::lock_guard<std::mutex> plk(g_pubMu);
        g_curScrollY[token] = geom.scrollY;
    }
    return true;
}

/* 收到宿主 SYNC（或窗口恢复可见补刷）时调用：隐藏/最小化窗只记 pending，不跑 Lua；
   可见窗投递一条 data 事件（若同窗已有待处理 data 事件则合并，不会堆积）。 */
bool TriggerDataEvent(XjsWindowToken token) {
    if (!token || !ChartPageActive(token)) return false;
    const ChartWinInfo winInfo = QueryChartWindow(token);
    if (!winInfo.visible || winInfo.minimized) {
        std::lock_guard<std::mutex> lk(g_watchMu);
        g_dataPending[token] = true;
        return false;
    }
    if (!PushDataEventJob(token, winInfo)) return false;
    {
        std::lock_guard<std::mutex> lk(g_watchMu);
        g_dataPending.erase(token);
    }
    g_cv.notify_one();
    return true;
}

/* 脚本 search.run / search.set 的 UI 线程中转: 调宿主 search.chainSet (整链替换 + 执行) */
struct SearchReq {
    XjsWindowToken token = 0;
    std::string chain;
    bool execute = true;
    int rc = -2;
};

int UiRunSearch(void* p) {
    SearchReq* r = static_cast<SearchReq*>(p);
    if (!r || !ChartPageActive(r->token)) { if (r) r->rc = 0; return 1; }   /* 页已退出：丢弃在途搜索结果切换 */
    if (g_chainSet && r->token)
        r->rc = g_chainSet(g_ctx, r->token, r->chain.c_str(), "", r->execute ? 1 : 0);
    return 1;
}

bool RunSearchFromLua(void*, uint64_t token, const std::string& chain, bool execute,
                      std::string* err) {
    if (!g_chainSet || !g_uiPost) {
        if (err) *err = "宿主未提供搜索接口";
        return false;
    }
    /* 整链替换会先摘光旧胶囊：自绘页发起的搜索必须把当前 @图表:<脚本> 胶囊带上，
       否则胶囊一没宿主就退出整块视图 (脚本名含空格时按胶囊语法加引号)。 */
    std::string full = chain;
    {
        std::string page;
        {
            std::lock_guard<std::mutex> lk(g_pageMu);
            auto it = g_pageScript.find(static_cast<XjsWindowToken>(token));
            if (it != g_pageScript.end()) page = it->second;
        }
        if (!page.empty()) {
            std::string script = page;
            if (script.find_first_of(" \t") != std::string::npos)
                script = "\"" + script + "\"";
            const std::string head = "@图表:" + script;
            const std::string tagPrefix = "@图表:";
            const size_t lead = full.find_first_not_of(" \t\r\n");
            /* 调用方自带 @图表 胶囊（例如 search.run("@图表:别的.lua") 换页）时原样走宿主，
               不再拼旧胶囊，否则两颗 @图表 胶囊且宿主取第一颗导致永远切不走 */
            const bool hasChartTag = (lead != std::string::npos &&
                                      full.compare(lead, tagPrefix.size(), tagPrefix) == 0);
            if (!hasChartTag && full.compare(0, head.size(), head) != 0)
                full = full.empty() ? head : (head + " " + full);
        }
    }
    SearchReq req;
    req.token = static_cast<XjsWindowToken>(token);
    req.chain = full;
    req.execute = execute;
    const int posted = g_uiPost(g_ctx, &UiRunSearch, &req, 3000);
    if (posted <= 0) {
        if (err) *err = "切回 UI 线程超时";
        return false;
    }
    if (req.rc != 0) {
        if (err) *err = "搜索链置入失败 (" + std::to_string(req.rc) + ")";
        return false;
    }
    return true;
}

/* 脚本 files.select(id) 的 UI 线程中转: 调宿主 window.select (与鼠标点选列表行同一落点:
   写引擎选中集 + 刷新预览面板 + 整窗重绘; 自绘页点击文件条目即触发预览) */
struct SelectReq {
    XjsWindowToken token = 0;
    std::string idsJson;
    std::string op;
    int rc = -2;
};

int UiSelectFile(void* p) {
    SelectReq* r = static_cast<SelectReq*>(p);
    if (!r || !ChartPageActive(r->token)) { if (r) r->rc = 0; return 1; }   /* 页已退出：丢弃在途选中回写（不能改掉原生列表选中） */
    if (g_windowSelect && r->token) {
        XjsSelectReq sreq{};
        sreq.structSize = sizeof(XjsSelectReq);
        sreq.op = r->op.empty() ? "替换" : r->op.c_str();
        sreq.idsJson = r->idsJson.c_str();
        sreq.row = -1;
        sreq.rowTo = -1;
        sreq.step = 0;
        sreq.jump = 0;
        sreq.flags = 0;
        sreq.idCap = 1;
        r->rc = g_windowSelect(g_ctx, r->token, &sreq, nullptr, 0);
    }
    return 1;
}

bool SelectFileFromLua(void*, uint64_t token, const std::string& idsJson, const std::string& op,
                       std::string* err) {
    if (!g_windowSelect || !g_uiPost) {
        if (err) *err = "宿主未提供 window.select 接口";
        return false;
    }
    SelectReq req;
    req.token = static_cast<XjsWindowToken>(token);
    req.op = op;
    req.idsJson = idsJson;
    const int posted = g_uiPost(g_ctx, &UiSelectFile, &req, 3000);
    if (posted <= 0) {
        if (err) *err = "切回 UI 线程超时";
        return false;
    }
    /* buf=NULL/cap=0 的返回 = 回包 JSON 所需字节数 (正数也算成功); 只有负值才是错误码 */
    if (req.rc < 0) {
        if (err) *err = "窗口选中失败 (" + std::to_string(req.rc) + ")";
        return false;
    }
    return true;
}

/* 脚本 files.open(fileId[, reveal])：与原生双击/回车、底部「打开 / 定位文件」同一宿主入口。 */
struct OpenReq {
    XjsWindowToken token = 0;
    int fileId = -1;
    bool reveal = false;
    int rc = -2;
};

int UiOpenFile(void* p) {
    OpenReq* r = static_cast<OpenReq*>(p);
    if (!r || !ChartPageActive(r->token)) { if (r) r->rc = 0; return 1; }
    if (g_host && g_host->OpenFile && r->token)
        r->rc = g_host->OpenFile(g_ctx, r->token, r->fileId, r->reveal ? 1 : 0);
    return 1;
}

bool OpenFileFromLua(void*, uint64_t token, int fileId, bool reveal, std::string* err) {
    if (!g_host || !g_host->OpenFile || !g_uiPost) {
        if (err) *err = "宿主未提供打开文件接口";
        return false;
    }
    OpenReq req;
    req.token = static_cast<XjsWindowToken>(token);
    req.fileId = fileId;
    req.reveal = reveal;
    const int posted = g_uiPost(g_ctx, &UiOpenFile, &req, 3000);
    if (posted <= 0) {
        if (err) *err = "切回 UI 线程超时";
        return false;
    }
    if (req.rc < 0) {
        if (err) *err = "打开文件失败 (" + std::to_string(req.rc) + ")";
        return false;
    }
    return true;
}

/* 脚本 search.folders(pathsJson)：走宿主 hosted.folders 公共入口（与原生“搜索此文件夹”同一条路：
   目录并进链上的 @路径: 胶囊，保留其它条件，随即整链重搜）。 */
struct FoldersReq {
    XjsWindowToken token = 0;
    std::string pathsJson;
    int rc = -2;
};

int UiRunFolders(void* p) {
    FoldersReq* r = static_cast<FoldersReq*>(p);
    if (!r || !ChartPageActive(r->token)) { if (r) r->rc = 0; return 1; }
    if (g_hostedFolders && r->token)
        r->rc = g_hostedFolders(g_ctx, r->token, r->pathsJson.c_str());
    return 1;
}

bool RunFoldersFromLua(void*, uint64_t token, const std::string& pathsJson, std::string* err) {
    if (!g_hostedFolders || !g_uiPost) {
        if (err) *err = "宿主未提供目录搜索范围接口";
        return false;
    }
    FoldersReq req;
    req.token = static_cast<XjsWindowToken>(token);
    req.pathsJson = pathsJson;
    const int posted = g_uiPost(g_ctx, &UiRunFolders, &req, 3000);
    if (posted <= 0) {
        if (err) *err = "切回 UI 线程超时";
        return false;
    }
    if (req.rc < 0) {
        if (err) *err = (req.rc == XJS_PLUGIN_ERR_NOTFOUND) ? "目录不存在" :
                        ("设置目录搜索范围失败 (" + std::to_string(req.rc) + ")");
        return false;
    }
    return true;
}

/* 脚本 ui.copyText(text)：宿主 ClipboardSetText（文本剪贴板公共接口）。 */
struct CopyTextReq {
    std::string text;
    int rc = -2;
};

int UiCopyText(void* p) {
    CopyTextReq* r = static_cast<CopyTextReq*>(p);
    if (!r) return 1;
    if (g_host && g_host->ClipboardSetText)
        r->rc = g_host->ClipboardSetText(g_ctx, r->text.c_str());
    return 1;
}

bool CopyTextFromLua(void*, const std::string& text, std::string* err) {
    if (!g_host || !g_host->ClipboardSetText || !g_uiPost) {
        if (err) *err = "宿主未提供剪贴板接口";
        return false;
    }
    CopyTextReq req;
    req.text = text;
    const int posted = g_uiPost(g_ctx, &UiCopyText, &req, 3000);
    if (posted <= 0) {
        if (err) *err = "切回 UI 线程超时";
        return false;
    }
    if (req.rc != XJS_PLUGIN_OK) {
        if (err) *err = "写剪贴板失败 (" + std::to_string(req.rc) + ")";
        return false;
    }
    return true;
}

/* 脚本 ui.revealPath(path)：走宿主 url.run 公共入口的 reveal= 参数（与 URL 协议同一实现，
   定位任意文件夹/文件路径；不依赖索引里的 fileId）。 */
std::string UrlPercentEncode(const std::string& s) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() + s.size() / 3);
    for (unsigned char c : s) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

struct RevealPathReq {
    XjsWindowToken token = 0;
    std::string path;
    int rc = -2;
    std::string msg;
};

int UiRevealPath(void* p) {
    RevealPathReq* r = static_cast<RevealPathReq*>(p);
    if (!r || !ChartPageActive(r->token)) { if (r) r->rc = 0; return 1; }
    if (!g_urlRun || !r->token) return 1;
    const std::string url = "snailsearch://focus?reveal=" + UrlPercentEncode(r->path);
    char eb[512] = {};
    r->rc = g_urlRun(g_ctx, r->token, url.c_str(), eb, static_cast<int>(sizeof(eb)));
    if (r->rc != XJS_PLUGIN_OK) r->msg.assign(eb);
    return 1;
}

bool RevealPathFromLua(void*, uint64_t token, const std::string& path, std::string* err) {
    if (!g_urlRun || !g_uiPost) {
        if (err) *err = "宿主未提供定位接口";
        return false;
    }
    RevealPathReq req;
    req.token = static_cast<XjsWindowToken>(token);
    req.path = path;
    const int posted = g_uiPost(g_ctx, &UiRevealPath, &req, 3000);
    if (posted <= 0) {
        if (err) *err = "切回 UI 线程超时";
        return false;
    }
    if (req.rc != 0) {
        if (err) *err = req.msg.empty() ? ("定位失败 (" + std::to_string(req.rc) + ")") : req.msg;
        return false;
    }
    return true;
}

/* 脚本 files.menu(fileId[, x, y])：宿主 window.fileMenu（同一套原生右键菜单 + 右键先选目标行）。 */
struct MenuReq {
    XjsWindowToken token = 0;
    int fileId = -1;
    float x = 0, y = 0;
    int rc = -2;
};

int UiFileMenu(void* p) {
    MenuReq* r = static_cast<MenuReq*>(p);
    if (!r || !ChartPageActive(r->token)) { if (r) r->rc = 0; return 1; }   /* 页已退出：丢弃在途菜单请求 */
    if (g_windowFileMenu && r->token) {
        XjsFileMenuReq freq{};
        freq.structSize = sizeof(XjsFileMenuReq);
        freq.fileId = r->fileId;
        freq.x = r->x;
        freq.y = r->y;
        freq.flags = 0;
        r->rc = g_windowFileMenu(g_ctx, r->token, &freq, nullptr, 0);
    }
    return 1;
}

bool FileMenuFromLua(void*, uint64_t token, int fileId, float x, float y, std::string* err) {
    if (!g_windowFileMenu || !g_uiPost) {
        if (err) *err = "宿主未提供窗口右键菜单接口";
        return false;
    }
    MenuReq req;
    req.token = static_cast<XjsWindowToken>(token);
    req.fileId = fileId;
    req.x = x;
    req.y = y;
    /* 自绘菜单立即返回；系统原生 IContextMenu 会在嵌套循环里直到用户关闭菜单才返回，
       ui.post 对"已开跑"的作业会等完，不会释放这里的栈对象。 */
    const int posted = g_uiPost(g_ctx, &UiFileMenu, &req, 3000);
    if (posted <= 0) {
        if (err) *err = "切回 UI 线程超时";
        return false;
    }
    if (req.rc < 0) {
        if (err) *err = "弹出文件菜单失败 (" + std::to_string(req.rc) + ")";
        return false;
    }
    return true;
}

/* 脚本 files.tree()：转调宿主 public API result.dirTree（宿主与原生插件同一入口，不再只在
   lua-chart 里私算）。不切 UI 线程：该 API 只读引擎结果集，工作线程可直接同步调用。
   先给 8MB 缓冲一次成；只有极端长路径超限才按 overflow 再给 64MB 重试，避免空缓冲探测把
   全量扫描跑两遍。 */
bool DirTreeFromLua(void*, const XjsDirTreeReq* in, std::string* jsonOut, std::string* err) {
    if (!g_resultDirTree) {
        if (err) *err = "当前宿主未提供 result.dirTree 接口";
        return false;
    }
    if (!in || !jsonOut) {
        if (err) *err = "目录树请求参数无效";
        return false;
    }
    XjsDirTreeReq req = *in;
    req.structSize = sizeof(XjsDirTreeReq);
    int cap = 8 * 1024 * 1024;
    std::vector<char> buf(size_t(cap) + 1, '\0');
    int got = g_resultDirTree(g_ctx, &req, buf.data(), cap);
    if (got == XJS_PLUGIN_ERR_OVERFLOW) {
        cap = 64 * 1024 * 1024;
        buf.assign(size_t(cap) + 1, '\0');
        got = g_resultDirTree(g_ctx, &req, buf.data(), cap);
    }
    if (got < 0) {
        if (err) *err = "目录层级聚合失败 (" + std::to_string(got) + ")";
        return false;
    }
    jsonOut->assign(buf.data(), size_t(got));
    return true;
}

/* 脚本 files.dirChildren()：转调宿主 public API result.dirChildren（与所有原生插件同一入口），
   用于把目录树折叠的 "其余" 展开成真实可点击条目。缓冲策略同 DirTreeFromLua。 */
bool DirChildrenFromLua(void*, const XjsDirChildrenReq* in, std::string* jsonOut, std::string* err) {
    if (!g_resultDirChildren) {
        if (err) *err = "当前宿主未提供 result.dirChildren 接口";
        return false;
    }
    if (!in || !jsonOut) {
        if (err) *err = "目录子项请求参数无效";
        return false;
    }
    XjsDirChildrenReq req = *in;
    req.structSize = sizeof(XjsDirChildrenReq);
    int cap = 8 * 1024 * 1024;
    std::vector<char> buf(size_t(cap) + 1, '\0');
    int got = g_resultDirChildren(g_ctx, &req, buf.data(), cap);
    if (got == XJS_PLUGIN_ERR_OVERFLOW) {
        cap = 64 * 1024 * 1024;
        buf.assign(size_t(cap) + 1, '\0');
        got = g_resultDirChildren(g_ctx, &req, buf.data(), cap);
    }
    if (got < 0) {
        if (err) *err = "目录子项展开失败 (" + std::to_string(got) + ")";
        return false;
    }
    jsonOut->assign(buf.data(), size_t(got));
    return true;
}

bool DataVersionFromLua(void*, long long* epoch, long long* revision, std::string* err) {
    if (!g_dataVersion) {
        if (err) *err = "当前宿主未提供 data.version 接口";
        return false;
    }
    if (!QueryDataVersion(epoch, revision)) {
        if (err) *err = "读取数据版本失败";
        return false;
    }
    return true;
}

bool DataChangesFromLua(void*, long long epoch, long long revision, int limit,
                        std::string* jsonOut, std::string* err) {
    if (!g_dataChangesSince) {
        if (err) *err = "当前宿主未提供 data.changesSince 接口";
        return false;
    }
    if (!QueryDataChanges(epoch, revision, limit, jsonOut)) {
        if (err) *err = "拉取数据变化失败";
        return false;
    }
    return true;
}

/* 脚本 files.selected([maxIds]) / files.selectedSet([maxIds])：读宿主当前选中集（行号/文件 ID 事实源）。 */
struct SelectedReq {
    XjsWindowToken token = 0;
    int maxIds = 4096;
    std::vector<int> ids;
    int rc = -2;
};

int UiSelected(void* p) {
    SelectedReq* r = static_cast<SelectedReq*>(p);
    if (!r) return 1;
    if (!ChartPageActive(r->token)) { r->rc = 0; return 1; }   /* 页已退出：不读原生列表选中，避免高亮串页 */
    if (!g_windowSelection) { r->rc = -1; return 1; }
    const int need = g_windowSelection(g_ctx, r->token, r->maxIds, nullptr, 0);
    if (need <= 0) { r->rc = need < 0 ? need : 0; return 1; }
    std::string s(size_t(need) + 1, '\0');
    const int got = g_windowSelection(g_ctx, r->token, r->maxIds, &s[0], need);
    if (got < 0) { r->rc = got; return 1; }
    s.resize(size_t(got));
    picojson::value v;
    if (!picojson::parse(v, s).empty() || !v.is<picojson::object>()) { r->rc = 0; return 1; }
    const auto& o = v.get<picojson::object>();
    auto it = o.find("文件ID");
    if (it != o.end() && it->second.is<picojson::array>()) {
        for (const auto& e : it->second.get<picojson::array>()) {
            if (e.is<double>()) {
                const int id = static_cast<int>(e.get<double>());
                if (id >= 0) r->ids.push_back(id);
            }
        }
    }
    r->rc = 0;
    return 1;
}

bool SelectedFromLua(void*, uint64_t token, int maxIds, std::vector<int>* ids, std::string* err) {
    if (!g_windowSelection || !g_uiPost) {
        if (err) *err = "宿主未提供 window.selection 接口";
        return false;
    }
    SelectedReq req;
    req.token = static_cast<XjsWindowToken>(token);
    req.maxIds = std::max(1, std::min(maxIds, 4096));
    const int posted = g_uiPost(g_ctx, &UiSelected, &req, 3000);
    if (posted <= 0) {
        if (err) *err = "切回 UI 线程超时";
        return false;
    }
    if (req.rc < 0) {
        if (err) *err = "读取选中集失败 (" + std::to_string(req.rc) + ")";
        return false;
    }
    if (ids) *ids = std::move(req.ids);
    return true;
}

/* list.paint.input 事件回调 (UI 线程): 只投递/合并到 worker 队列, 立刻返回 */
int InputCb(void*, XjsWindowToken window, const XjsListInputEvent* ev) {
    if (!ev || !window || !g_listPaint) return 0;
    /* 普通原生列表的行旁路 / 列表区 RESIZE 与整块图表页无关：页未激活直接丢弃，
       避免残留脚本 VM 处理原生行事件（旧几何命中错行 -> files.select 改掉宿主选中） */
    if (!ChartPageActive(window)) return 0;
    lc::EventInput ei;
    ei.kind = ev->kind;
    ei.scope = ev->scope;
    ei.rowIndex = ev->rowIndex;
    ei.rowFileId = ev->rowFileId;
    ei.x = ev->x;
    ei.y = ev->y;
    ei.button = ev->button;
    ei.wheelDelta = ev->wheelDelta;
    ei.mods = ev->mods;
    ei.scrollY = ev->scrollY;
    ei.contentH = ev->contentH;
    /* 宿主事件里的 scrollY 是 float，百万行内容高 (数亿 DIP) 会丢精度。滚轮/拖动/翻页/resize
       发生时直接向宿主窗口状态取 double 精确值并更新每窗缓存；其余指针事件用缓存值。 */
    bool needQuery = (ev->scope == XJS_PAINT_SCOPE_BLOCK) &&
                     (ev->kind == XJS_LIST_INPUT_SCROLL || ev->kind == XJS_LIST_INPUT_RESIZE);
    if (ev->scope == XJS_PAINT_SCOPE_BLOCK && !needQuery) {
        std::lock_guard<std::mutex> plk(g_pubMu);
        auto sit = g_curScrollY.find(window);
        if (sit != g_curScrollY.end()) ei.scrollY = sit->second;
        else needQuery = true;
    }
    if (needQuery) {
        const ChartWinInfo wi = QueryChartWindow(window);
        ei.scrollY = wi.scrollY;
        if (wi.contentH > 0.0) ei.contentH = wi.contentH;
    }
    ei.index = ev->index;
    ei.checked = ev->checked;
    if (ev->inputIdUtf8) ei.inputId = ev->inputIdUtf8;
    if (ev->valueUtf8) ei.value = ev->valueUtf8;
    lc::Geometry resizeGeom;
    if (ei.kind == XJS_LIST_INPUT_RESIZE) {
        resizeGeom = QueryGeometry(window);
        resizeGeom.scrollY = ei.scrollY;
    }
    /* window.result 仅 UI 线程可调：事件入队时取当前结果句柄；窗口已关/结果不存在直接丢弃，
       不再让 worker 复用上一次 Run 缓存的裸 xjs_result*（窗口销毁后可能悬垂）。 */
    xjs_result* res = g_winResultApi ? g_winResultApi(g_ctx, window) : nullptr;
    if (!res) return 0;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (ei.scope == XJS_PAINT_SCOPE_BLOCK) {
            std::lock_guard<std::mutex> plk(g_pubMu);
            g_curScrollY[window] = ei.scrollY;
            if (ei.kind == XJS_LIST_INPUT_SCROLL) g_scrollPending[window] = true;
        }
        /* 高频事件合并: MOVE / EDIT / CHANGE(控件改值) / SCROLL 只与同窗队尾最近一条同类(同 id)合并；
           不跨 CLICK/SUBMIT/Run 回头改写更早事件（否则 EDIT(a)→SUBMIT(a)→EDIT(ab) 会排成 EDIT(ab)→SUBMIT(a)）。 */
        const bool coalesce = (ei.kind == XJS_LIST_INPUT_MOVE || ei.kind == XJS_LIST_INPUT_EDIT ||
                               ei.kind == XJS_LIST_INPUT_SCROLL || ei.kind == XJS_LIST_INPUT_RESIZE ||
                               (ei.kind == XJS_LIST_INPUT_CHANGE && !ei.inputId.empty()));
        for (auto rit = g_jobs.rbegin(); rit != g_jobs.rend(); ++rit) {
            if (rit->token != window) continue;
            if (coalesce && rit->kind == JobKind::Event && rit->ev.kind == ei.kind &&
                rit->ev.scope == ei.scope &&
                (!(ei.kind == XJS_LIST_INPUT_EDIT || ei.kind == XJS_LIST_INPUT_CHANGE) ||
                 rit->ev.inputId == ei.inputId)) {
                if (ei.kind == XJS_LIST_INPUT_RESIZE) rit->geom = resizeGeom;
                rit->ev = std::move(ei);
                rit->result = res;
                return 0;
            }
            break;
        }
        Job job;
        job.kind = JobKind::Event;
        job.token = window;
        job.result = res;
        job.cancel = cancel;
        if (ei.kind == XJS_LIST_INPUT_RESIZE) job.geom = resizeGeom;
        job.ev = std::move(ei);
        g_jobs.push_back(std::move(job));
    }
    g_cv.notify_one();
    return 0;
}

void WorkerLoop() {
    std::unordered_map<XjsWindowToken, WinState> wins;
    for (;;) {
        Job job;
        TimerJob timer;
        bool timerDue = false;
        bool quit = false;
        {
            std::unique_lock<std::mutex> lk(g_mu);
            for (;;) {
                if (!g_jobs.empty()) {
                    job = std::move(g_jobs.front());
                    g_jobs.pop_front();
                    break;
                }
                if (g_stop) { quit = true; break; }
                if (g_timers.empty()) {
                    g_cv.wait(lk, [] { return g_stop || !g_jobs.empty() || !g_timers.empty(); });
                    continue;
                }
                auto it = std::min_element(g_timers.begin(), g_timers.end(),
                    [](const TimerJob& a, const TimerJob& b) { return a.due < b.due; });
                const auto now = std::chrono::steady_clock::now();
                if (it->due <= now) {
                    timer = std::move(*it);
                    g_timers.erase(it);
                    timerDue = true;
                    break;
                }
                /* 定时事件晚于最近到期点：等到点或新事件/退出唤醒 (新事件优先处理) */
                g_cv.wait_until(lk, it->due, [] { return g_stop || !g_jobs.empty(); });
            }
        }
        if (quit) break;
        if (timerDue) {
            if (!ChartPageActive(timer.token)) continue;
            if (!timer.result || !xjs_result_IsEffective(timer.result)) continue;
            auto wit = wins.find(timer.token);
            if (wit == wins.end() || !wit->second.vm.L || !wit->second.vm.hasOnEvent) continue;
            WinState& ws = wit->second;
            ws.vm.token = timer.token;
            lc::EventInput ev{};
            ev.kind = 0;
            ev.scope = XJS_PAINT_SCOPE_BLOCK;
            ev.timerEvent = true;
            ev.inputId = timer.id;
            auto data = std::make_shared<lc::ChartData>();
            ws.vm.configJson = BuildRuntimeConfigJson(ws.vm.scriptName);
            lc::VmRunEvent(&ws.vm, timer.result, ws.geom, ConfigTimeoutMs(), nullptr, ev, data.get());
            ScheduleAfterReqs(timer.token, timer.result, ws.vm, data->error.empty());
            if (!data->error.empty()) {
                if (g_host && g_host->Log) {
                    const std::string msg = "lua-chart: " + data->error;
                    g_host->Log(g_ctx, 2, msg.c_str());
                }
                continue;
            }
            if (ws.vm.watchDirty) PublishWindowWatch(timer.token, ws.vm);
            if (!data->block.empty() || !data->overlay.empty() || !data->rows.empty() ||
                !data->header.empty() || !data->preview.empty() || !data->sidebar.empty())
                Publish(timer.token, data);
            continue;
        }
        if (job.kind == JobKind::Reset) {
            for (auto& kv : wins) lc::VmClose(&kv.second.vm);
            wins.clear();
            {
                std::lock_guard<std::mutex> lk(g_mu);
                g_timers.clear();
            }
            continue;
        }
        if (g_stop) break;
        if (job.kind == JobKind::Event) {
            if (job.cancel && job.cancel->load()) { ClearScrollPendingIfIdle(job.token); continue; }
            /* 入队后页已退出（胶囊摘掉）：收掉残留 VM，不把原生列表事件喂给离场脚本 */
            if (!ChartPageActive(job.token)) {
                auto wit = wins.find(job.token);
                if (wit != wins.end()) {
                    ClearProgress(job.token);
                    lc::VmClose(&wit->second.vm);
                    wins.erase(wit);
                    std::lock_guard<std::mutex> lk(g_mu);
                    CancelTokenTimersLocked(job.token);
                }
                ForgetWindowWatch(job.token);
                ClearScrollPendingIfIdle(job.token);
                continue;
            }
            auto wit = wins.find(job.token);
            if (wit == wins.end() || !wit->second.vm.L) { ClearScrollPendingIfIdle(job.token); continue; }
            if (!job.result || !xjs_result_IsEffective(job.result)) {
                ClearScrollPendingIfIdle(job.token);
                continue;   /* 结果已随新搜索/关窗失效 */
            }
            WinState& ws = wit->second;
            if (job.ev.kind == XJS_LIST_INPUT_RESIZE) {
                /* 尺寸变化优先派发 type="resize" 事件：脚本用已有缓存数据按新几何重绘，
                   不重新调用 on_search，更不能重跑耗时统计/扫描（如 files.tree/summary）。
                   未处理 resize（没有任何绘制输出）的脚本才回退 on_search 重排。 */
                auto data = std::make_shared<lc::ChartData>();
                const int timeoutMs = ConfigTimeoutMs();
                ws.result = job.result;
                ws.vm.token = job.token;
                ws.geom = job.geom;
                if (ws.vm.hasOnEvent) {
                    ws.vm.configJson = BuildRuntimeConfigJson(ws.vm.scriptName);
                    lc::VmRunEvent(&ws.vm, job.result, ws.geom, timeoutMs, job.cancel.get(),
                                   job.ev, data.get());
                    ScheduleAfterReqs(job.token, job.result, ws.vm, data->error.empty());
                    ClearProgress(job.token);
                    if (job.cancel && job.cancel->load()) { ClearScrollPendingIfIdle(job.token); continue; }
                    if (ws.vm.watchDirty && data->error.empty()) PublishWindowWatch(job.token, ws.vm);
                    if (data->error.empty() &&
                        (!data->block.empty() || !data->overlay.empty() ||
                         !data->rows.empty() || !data->header.empty() ||
                         !data->preview.empty() || !data->sidebar.empty())) {
                        Publish(job.token, data);
                        ClearScrollPendingIfIdle(job.token);
                        continue;
                    }
                    if (!data->error.empty() && g_host && g_host->Log) {
                        const std::string msg = "lua-chart: resize 事件重排失败: " + data->error;
                        g_host->Log(g_ctx, 2, msg.c_str());
                    }
                    /* 事件未画任何东西（脚本未处理 resize）：回退到 on_search 重排 */
                    data = std::make_shared<lc::ChartData>();
                }
                if (ws.vm.hasOnSearch) {
                    long long preE = 0, preR = 0;
                    const bool havePre = QueryDataVersion(&preE, &preR);
                    ws.vm.configJson = BuildRuntimeConfigJson(ws.vm.scriptName);
                    lc::VmRun(&ws.vm, job.result, ws.geom, timeoutMs, job.cancel.get(), data.get());
                    ScheduleAfterReqs(job.token, job.result, ws.vm, false);   /* on_search 不排定时事件 */
                    ClearProgress(job.token);
                    if (job.cancel && job.cancel->load()) { ClearScrollPendingIfIdle(job.token); continue; }
                    if (!data->error.empty()) {
                        if (g_host && g_host->Log) {
                            const std::string msg = "lua-chart: resize 重排失败: " + data->error;
                            g_host->Log(g_ctx, 2, msg.c_str());
                        }
                        ForgetWindowWatch(job.token);
                        ClearScrollPendingIfIdle(job.token);
                        continue;
                    }
                    if (havePre) {
                        ws.vm.dataEpoch = preE;
                        ws.vm.dataRevision = preR;
                        ws.vm.dataCursorValid = true;
                    } else {
                        ws.vm.dataCursorValid = false;
                    }
                    PublishWindowWatch(job.token, ws.vm);
                    Publish(job.token, data);
                    ClearScrollPendingIfIdle(job.token);
                    continue;
                }
                ClearScrollPendingIfIdle(job.token);
                continue;
            }
            if (!ws.vm.hasOnEvent) { ClearScrollPendingIfIdle(job.token); continue; }
            ws.result = job.result;
            ws.vm.token = job.token;
            auto data = std::make_shared<lc::ChartData>();
            const int timeoutMs = ConfigTimeoutMs();
            const bool dataEvent = job.ev.dataEvent;
            long long nextDataEpoch = ws.vm.dataEpoch;
            long long nextDataRevision = ws.vm.dataRevision;
            bool gotDataCursor = false;
            bool dataHasMore = false;
            if (dataEvent) {
                /* 数据变化事件：按本窗游标拉取增量；一页装不下就连续翻页合并（上限对齐 DataChangeHub 日志容量），
                   避免同步风暴时因为 hasMore 把正常增量误判成 full 而反复全量重建。
                   真正溢出/超预算才返回 full=true，由脚本延迟到同步静默后再对账。 */
                std::string payload;
                if (!QueryDataChangesBatch(ws.vm.dataEpoch, ws.vm.dataRevision,
                                           kDataEventChangeBudget, &payload)) {
                    ClearScrollPendingIfIdle(job.token);
                    continue;
                }
                gotDataCursor = ParseEpochRevisionJson(payload, &nextDataEpoch, &nextDataRevision);
                dataHasMore = DataPayloadHasMore(payload);
                job.ev.dataJson = std::move(payload);
                ws.geom = job.geom;
            }
            /* 事件带当前滚动偏移 (SCROLL = 滚动后新偏移): 更新几何, 使 on_event 里的 view.scrollY 与宿主一致 */
            if (job.ev.skinEvent || dataEvent) ws.geom = job.geom;   /* 换肤/数据事件：整份几何换成当前值 */
            ws.geom.scrollY = job.ev.scrollY;
            ws.vm.configJson = BuildRuntimeConfigJson(ws.vm.scriptName);
            lc::VmRunEvent(&ws.vm, job.result, ws.geom, timeoutMs, job.cancel.get(), job.ev, data.get());
            if (dataEvent) {
                if (dataHasMore && data->error.empty()) {
                    /* 事件已按 full 重建当前数据：游标直接对齐到最新版本，避免下一轮重复补拉旧变化 */
                    long long curEpoch = nextDataEpoch, curRevision = nextDataRevision;
                    if (QueryDataVersion(&curEpoch, &curRevision)) {
                        nextDataEpoch = curEpoch;
                        nextDataRevision = curRevision;
                        gotDataCursor = true;
                    }
                }
                if (data->error.empty()) {
                    ws.vm.dataEpoch = nextDataEpoch;
                    ws.vm.dataRevision = nextDataRevision;
                    if (gotDataCursor) ws.vm.dataCursorValid = true;
                }
            }
            ScheduleAfterReqs(job.token, job.result, ws.vm, data->error.empty());
            ClearProgress(job.token);   /* 长扫描/事件结束: 撤掉进度占位 */
            if (job.cancel && job.cancel->load()) { ClearScrollPendingIfIdle(job.token); continue; }
            if (!data->error.empty()) {
                if (g_host && g_host->Log) {
                    const std::string msg = "lua-chart: " + data->error;
                    g_host->Log(g_ctx, 2, msg.c_str());
                }
                /* 事件出错不再静默冻屏：保留上一帧画面，叠加底部错误横幅提示具体原因 */
                std::shared_ptr<const lc::ChartData> prev;
                {
                    std::lock_guard<std::mutex> lk(g_pubMu);
                    auto pit = g_pub.find(job.token);
                    if (pit != g_pub.end()) prev = pit->second;
                }
                if (prev) {
                    data->block = prev->block;
                    data->overlay = prev->overlay;
                    data->header = prev->header;
                    data->preview = prev->preview;
                    data->sidebar = prev->sidebar;
                    data->rows = prev->rows;
                    data->blockW = prev->blockW;
                    data->blockH = prev->blockH;
                    data->rowW = prev->rowW;
                    data->rowH = prev->rowH;
                    data->contentH = prev->contentH;
                    data->genScrollY = prev->genScrollY;
                    data->viewport = prev->viewport;
                    Publish(job.token, data);
                }
                ClearScrollPendingIfIdle(job.token);
                continue;
            }
            /* 事件处理完把最新订阅域/游标回报宿主：之后只有命中订阅域的新变化才会再唤醒本插件。 */
            if (dataEvent || ws.vm.watchDirty) PublishWindowWatch(job.token, ws.vm);
            /* 只画 draw.preview.* / draw.sidebar.*（块与行都空）同样有效，必须发布 */
            if (!data->block.empty() || !data->overlay.empty() || !data->rows.empty() ||
                !data->header.empty() || !data->preview.empty() || !data->sidebar.empty())
                Publish(job.token, data);
            /* 脚本不处理 scroll 时本轮没有新块帧: 解除等待冻结并重绘，旧快照交给宿主按当前 scrollY 平移 */
            ClearScrollPendingIfIdle(job.token);
            continue;
        }
        /* Run: 已关闭窗口的常驻 VM 释放（由 UI 线程的 windows.enum 对账列表驱动） */
        for (auto it = wins.begin(); it != wins.end();) {
            if (std::find(job.alive.begin(), job.alive.end(), it->first) == job.alive.end()) {
                ClearProgress(it->first);
                lc::VmClose(&it->second.vm);
                {
                    std::lock_guard<std::mutex> lk(g_mu);
                    CancelTokenTimersLocked(it->first);
                }
                ForgetWindowWatch(it->first);
                it = wins.erase(it);
            } else {
                ++it;
            }
        }
        if (job.cancel && job.cancel->load()) continue;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            CancelTokenTimersLocked(job.token);   /* 新一轮搜索开始：旧结果上的延时帧全部作废 */
        }

        auto data = std::make_shared<lc::ChartData>();
        if (job.scriptName.empty()) {
            /* 没选图表脚本（搜索框没有 @图表 胶囊）：不回落任何默认文件名，清掉进度与本窗旧图快照；
               同时释放该窗常驻 VM，页退出后不再保留旧脚本状态 */
            auto wit = wins.find(job.token);
            if (wit != wins.end()) {
                lc::VmClose(&wit->second.vm);
                wins.erase(wit);
            }
            ForgetWindowWatch(job.token);
            ClearProgress(job.token);
            Publish(job.token, data);
            continue;
        }
        const std::string scriptName = job.scriptName;
        const int timeoutMs = ConfigTimeoutMs();
        if (IsBadScriptName(scriptName)) {
            data->error = "脚本文件名非法: " + scriptName;
            Publish(job.token, data);
            continue;
        }
        const std::string scriptPath = PathToUtf8(FsPath(g_scriptsDir) / FsPath(scriptName));
        if (!FileExists(scriptPath)) {
            std::vector<std::string> avail;
            std::error_code dirEc;
            const fs::path dirPath = FsPath(g_scriptsDir);
            for (fs::directory_iterator it(dirPath, dirEc), end; !dirEc && it != end;
                 it.increment(dirEc)) {
                std::error_code ec2;
                if (!it->is_regular_file(ec2)) continue;
                std::string ext = PathToUtf8(it->path().extension());
                for (char& ch : ext) if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
                if (ext != ".lua") continue;
                avail.push_back(PathToUtf8(it->path().filename()));
            }
            std::sort(avail.begin(), avail.end());
            std::string msg = "图表脚本不存在: " + scriptName + "\n（应放在 data/scripts 目录下）";
            if (!avail.empty()) {
                msg += "\n当前可用脚本（☰ 菜单「图表视图」点选，或输入 @图表:文件名 回车）：";
                const size_t maxShow = 24;
                for (size_t i = 0; i < avail.size() && i < maxShow; ++i)
                    msg += "\n  · " + avail[i];
                if (avail.size() > maxShow)
                    msg += "\n  … 共 " + std::to_string(avail.size()) + " 个脚本";
            } else {
                msg += "\n当前脚本目录为空：可在插件设置里点「恢复内置脚本」一键释放官方示例。";
            }
            data->error = msg;
            Publish(job.token, data);
            continue;
        }
        WinState& ws = wins[job.token];
        ws.geom = job.geom;
        ws.result = job.result;
        lc::WinVm& vm = ws.vm;
        vm.token = job.token;
        vm.watchGen = job.watchGen;
        const uint64_t stamp = FileStamp(scriptPath);
        vm.configJson = BuildRuntimeConfigJson(scriptName);
        if (!vm.L || vm.scriptName != scriptName || vm.scriptStamp != stamp) {
            if (vm.L) lc::VmClose(&vm);
            std::string err;
            std::string src;
            if (!ReadTextFile(scriptPath, &src)) err = "无法读取脚本文件";
            if (err.empty() && lc::VmCreate(&vm, ws.geom, src, scriptName, &err, timeoutMs, job.cancel.get())) {
                vm.scriptName = scriptName;
                vm.scriptStamp = stamp;
                vm.token = job.token;
                vm.configJson = BuildRuntimeConfigJson(scriptName);
            } else {
                ClearProgress(job.token);
                if (job.cancel && job.cancel->load()) continue;   /* 顶层加载被取消/顶掉，不当错误页发布 */
                data->error = "脚本加载失败: " + err;
                if (g_host && g_host->Log) {
                    const std::string msg = "lua-chart: " + data->error;
                    g_host->Log(g_ctx, 2, msg.c_str());
                }
                Publish(job.token, data);
                continue;
            }
        }
        long long preDataEpoch = 0, preDataRevision = 0;
        const bool havePreDataVersion = QueryDataVersion(&preDataEpoch, &preDataRevision);
        lc::VmRun(&vm, job.result, job.geom, timeoutMs, job.cancel.get(), data.get());
        if (data->error.empty()) {
            /* 游标记到 on_search 运行前的版本：本轮耗时扫描期间若又有命中订阅域的变化，
               宿主根据这个游标补发一次 SYNC；本轮结束之后才发生的变化自然由 SYNC 驱动。 */
            if (havePreDataVersion) {
                vm.dataEpoch = preDataEpoch;
                vm.dataRevision = preDataRevision;
                vm.dataCursorValid = true;
            } else {
                vm.dataCursorValid = false;
            }
        }
        ScheduleAfterReqs(job.token, job.result, vm, false);   /* on_search 不排定时事件 */
        ClearProgress(job.token);   /* 本轮统计结束 (成功/出错/取消): 撤掉进度占位再发布结果 */
        if (job.cancel && job.cancel->load()) continue;   /* 被新一轮搜索顶掉：静默丢弃 */
        if (!data->error.empty()) {
            ForgetWindowWatch(job.token);
            if (g_host && g_host->Log) {
                const std::string msg = "lua-chart: " + data->error;
                g_host->Log(g_ctx, 2, msg.c_str());
            }
        } else {
            /* 订阅域按本轮脚本声明的范围上报；游标记录“运行前”版本，搜索期间发生的变化
               命中订阅域时宿主会补发 SYNC，避免被吞掉。 */
            PublishWindowWatch(job.token, vm);
        }
        Publish(job.token, data);
    }
    for (auto& kv : wins) lc::VmClose(&kv.second.vm);
    wins.clear();
}

/* ---------------- 绘制回放（UI 线程；只读快照，只调 ops） ---------------- */

void Replay(const std::vector<lc::Cmd>& cmds, const XjsPaintOps* ops, void* paint,
            float curW, float curH, float baseW, float baseH, bool fixedScale = false,
            float offsetY = 0.0f) {
    /* 整页模式 (draw.content 声明了内容高): 坐标 1:1 (宿主按滚动量平移+裁剪), 不再按视口缩放 */
    const float sx = (!fixedScale && baseW > 0 && curW > 0) ? curW / baseW : 1.0f;
    const float sy = (!fixedScale && baseH > 0 && curH > 0) ? curH / baseH : 1.0f;
    const float sr = fixedScale ? 1.0f : (sx < sy ? sx : sy);
    auto colorOf = [&](const lc::CmdColor& c, float alpha) -> unsigned int {
        unsigned int base = c.semantic
            ? (ops->ThemeColor ? ops->ThemeColor(paint, c.slot) : 0xFF000000u)
            : c.argb;
        const unsigned int a = (base >> 24) & 0xFFu;
        float af = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);
        const unsigned int na = static_cast<unsigned int>(af * static_cast<float>(a) + 0.5f);
        return (base & 0x00FFFFFFu) | (na << 24);
    };
    for (const lc::Cmd& c : cmds) {
        const unsigned int col = colorOf(c.style.color, c.style.alpha);
        switch (c.kind) {
        case lc::CmdKind::Rect:
            if (ops->Rect)
                ops->Rect(paint, c.a * sx, c.b * sy + offsetY, c.c * sx, c.d * sy, col,
                          c.style.radius * sr, c.style.fill ? 0.0f : c.style.width);
            break;
        case lc::CmdKind::Line:
            if (ops->Line)
                ops->Line(paint, c.a * sx, c.b * sy + offsetY, c.c * sx, c.d * sy + offsetY, col, c.style.width);
            break;
        case lc::CmdKind::Polyline: {
            if (!ops->Polyline || c.pts.size() < 4) break;
            std::vector<float> xy;
            xy.reserve(c.pts.size());
            for (size_t i = 0; i + 1 < c.pts.size(); i += 2) {
                xy.push_back(c.pts[i] * sx);
                xy.push_back(c.pts[i + 1] * sy + offsetY);
            }
            ops->Polyline(paint, xy.data(), int(xy.size() / 2), col, c.style.width,
                          c.style.closed ? 1 : 0);
            break;
        }
        case lc::CmdKind::Circle:
            if (ops->Circle)
                ops->Circle(paint, c.a * sx, c.b * sy + offsetY, c.c * sr, col,
                            c.style.fill ? 0.0f : c.style.width);
            break;
        case lc::CmdKind::Pie:
            if (ops->Pie)
                ops->Pie(paint, c.a * sx, c.b * sy + offsetY, c.c * sr, c.d, c.e, col);
            break;
        case lc::CmdKind::Text:
            if (!c.style.highlight.empty() && ops->TextHl &&
                ops->structSize >= offsetof(XjsPaintOps, TextHl) + sizeof(ops->TextHl)) {
                std::vector<const char*> marks;
                marks.reserve(c.style.highlight.size());
                for (const std::string& m : c.style.highlight) marks.push_back(m.c_str());
                const unsigned int hlCol = ops->ThemeColor
                    ? ops->ThemeColor(paint, XJS_PAINT_COLOR_HL) : 0xFFFFD54Fu;
                ops->TextHl(paint, c.a * sx, c.b * sy + offsetY, c.text.c_str(), c.style.fontSlot,
                            col, c.style.align, marks.data(), int(marks.size()), hlCol);
            } else if (ops->Text) {
                ops->Text(paint, c.a * sx, c.b * sy + offsetY, c.text.c_str(), c.style.fontSlot,
                          col, c.style.align);
            }
            break;
        case lc::CmdKind::Input:
            if (ops->Input)
                ops->Input(paint, c.text.c_str(), c.a * sx, c.b * sy + offsetY, c.c * sx, c.d * sy,
                           c.valueSet ? c.value.c_str() : nullptr,
                           c.placeholder.empty() ? nullptr : c.placeholder.c_str(), c.flags);
            break;
        case lc::CmdKind::Control:
            if (ops->Control && ops->structSize >= sizeof(XjsPaintOps))
                ops->Control(paint, c.ctrl, c.text.c_str(), c.a * sx, c.b * sy + offsetY, c.c * sx, c.d * sy,
                             c.valueSet ? c.value.c_str() : nullptr,
                             c.label.empty() ? nullptr : c.label.c_str(),
                             c.options.empty() ? nullptr : c.options.c_str(), c.flags);
            break;
        case lc::CmdKind::ClipPush:
            if (ops->ClipPush)
                ops->ClipPush(paint, c.a * sx, c.b * sy + offsetY, c.c * sx, c.d * sy);
            break;
        case lc::CmdKind::ClipPop:
            if (ops->ClipPop) ops->ClipPop(paint);
            break;
        case lc::CmdKind::Icon:
            if (ops->Icon && ops->structSize >= offsetof(XjsPaintOps, Icon) + sizeof(ops->Icon))
                ops->Icon(paint, c.iconFileId, c.a * sx, c.b * sy + offsetY, c.c * sr);
            break;
        }
    }
}

/* 长任务等待卡：统一走 插件/公共/xjs_progress_card.h，任何插件/脚本共用同一实现与中性文案 */
void DrawProgressScreen(const XjsPaintOps* ops, void* paint, const ProgressState& ps) {
    xjs_plugin::DrawProgressCard(ops, paint, ps.label, ps.done, ps.total, ps.elapsedMs);
}

/* UTF-8 按估算像素宽折行（ASCII 7 / 非 ASCII 13，与 fmt.width 一致；显式 \n 强制换行） */
std::vector<std::string> WrapUtf8Lines(const std::string& s, float maxPx, size_t maxLines) {
    std::vector<std::string> lines;
    std::string cur;
    size_t used = 0;
    for (size_t i = 0; i < s.size() && lines.size() < maxLines;) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '\r') { ++i; continue; }
        if (c == '\n') {
            lines.push_back(cur);
            cur.clear();
            used = 0;
            ++i;
            continue;
        }
        size_t len = 1;
        if (c < 0x80) len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (i + len > s.size()) len = 1;
        const size_t cw = (len == 1) ? 7 : 13;
        if (!cur.empty() && float(used + cw) > maxPx) {
            lines.push_back(cur);
            if (lines.size() >= maxLines) break;
            cur.clear();
            used = 0;
        }
        cur.append(s.data() + i, len);
        used += cw;
        i += len;
    }
    if (lines.size() < maxLines && !cur.empty()) lines.push_back(cur);
    else if (!cur.empty() && !lines.empty()) lines.back() += "…";
    return lines;
}

/* 统计/加载失败详情页：卡片 + 标题 + 折行错误正文（含可用脚本列表）+ 底部排查提示 */
void DrawErrorCard(const XjsPaintOps* ops, void* paint, const std::string& error) {
    float w = 0, h = 0;
    if (ops->Bounds) ops->Bounds(paint, &w, &h);
    if (w <= 0 || h <= 0 || !ops->Text || !ops->Rect) return;
    auto col = [&](int slot, unsigned int fallback) -> unsigned int {
        return ops->ThemeColor ? ops->ThemeColor(paint, slot) : fallback;
    };
    const unsigned int cPanel = col(XJS_PAINT_COLOR_PANEL, 0xFFFFFFFFu);
    const unsigned int cBorder = col(XJS_PAINT_COLOR_ERR, 0xFFEF4444u);
    const unsigned int cText = col(XJS_PAINT_COLOR_TEXT, 0xFF111827u);
    const unsigned int cDim = col(XJS_PAINT_COLOR_TEXT_DIM, 0xFF6B7280u);
    const unsigned int cErr = col(XJS_PAINT_COLOR_ERR, 0xFFEF4444u);
    if (ops->ThemeColor) {
        ops->Rect(paint, 0, 0, w, h, col(XJS_PAINT_COLOR_BG1, 0xFFFFFFFFu), 0, 0);
    }
    const float cw = (w < 680.0f ? w - 32.0f : 648.0f);
    const float cx = (w - cw) / 2.0f;
    const float maxTextW = cw - 36.0f;
    if (cw < 80.0f || cx < 0.0f) return;
    std::vector<std::string> lines = WrapUtf8Lines(error, maxTextW, 18);
    const float lineH = 22.0f;
    float ch = 104.0f + lineH * float(lines.size());
    float maxCh = h - 32.0f;
    if (maxCh < 140.0f) maxCh = 140.0f;
    if (ch > maxCh) ch = maxCh;
    float cy = (h - ch) * 0.35f;
    if (cy < 16.0f) cy = 16.0f;
    ops->Rect(paint, cx, cy, cw, ch, cPanel, 12.0f, 0.0f);
    ops->Rect(paint, cx + 0.5f, cy + 0.5f, cw - 1.0f, ch - 1.0f, cBorder, 12.0f, 1.0f);
    ops->Text(paint, cx + 18.0f, cy + 16.0f, "脚本运行出错", XJS_PAINT_FONT_ROW, cErr, XJS_PAINT_ALIGN_LEFT);
    float ty = cy + 52.0f;
    const float tyEnd = cy + ch - 40.0f;
    for (const std::string& ln : lines) {
        if (ty > tyEnd) break;
        ops->Text(paint, cx + 18.0f, ty, ln.c_str(), XJS_PAINT_FONT_DIM,
                  ln.find("可用脚本") != std::string::npos ? cErr : cText, XJS_PAINT_ALIGN_LEFT);
        ty += lineH;
    }
    ops->Text(paint, cx + 18.0f, cy + ch - 30.0f,
              "排查建议：检查脚本语法/参数；数据量大时可调大插件设置中的「脚本超时」，或改用 files.batch 批量取数。",
              XJS_PAINT_FONT_TINY, cDim, XJS_PAINT_ALIGN_LEFT);
}

/* on_event 运行出错但已保留上一帧：视口底部画一条醒目的错误提示横幅 */
void DrawErrorBanner(const XjsPaintOps* ops, void* paint, const std::string& error) {
    float w = 0, h = 0;
    if (ops->Bounds) ops->Bounds(paint, &w, &h);
    if (w <= 0 || h <= 0 || !ops->Rect || !ops->Text) return;
    auto col = [&](int slot, unsigned int fallback) -> unsigned int {
        return ops->ThemeColor ? ops->ThemeColor(paint, slot) : fallback;
    };
    std::string first = error;
    const size_t nl = first.find('\n');
    if (nl != std::string::npos) first.resize(nl);
    if (first.size() > 180) first = first.substr(0, 180);
    const std::string text = "交互脚本出错：" + first + "（画面已保留上一次正常结果）";
    const float bh = 28.0f;
    const float by = h - bh - 10.0f;
    if (by < 4.0f) return;
    ops->Rect(paint, 10.0f, by, w - 20.0f, bh, col(XJS_PAINT_COLOR_PANEL, 0xFFFFFFFFu), 6.0f, 0.0f);
    ops->Rect(paint, 10.5f, by + 0.5f, w - 21.0f, bh - 1.0f, col(XJS_PAINT_COLOR_ERR, 0xFFEF4444u), 6.0f, 1.0f);
    ops->Text(paint, 20.0f, by + 6.0f, text.c_str(), XJS_PAINT_FONT_TINY,
              col(XJS_PAINT_COLOR_ERR, 0xFFEF4444u), XJS_PAINT_ALIGN_LEFT);
}

int PaintCb(void* user, XjsWindowToken window, void* paint, const XjsPaintOps* ops) {
    (void)user;
    if (!paint || !ops) return 0;
    const int scope = ops->Scope ? ops->Scope(paint) : XJS_PAINT_SCOPE_BLOCK;
    /* 窗口隐藏/最小化期间收到过数据变化：恢复可见绘制时补发一次 data 事件（只补一次，
       同窗合并；若仍不可见则保持 pending，不跑 Lua）。 */
    if (scope == XJS_PAINT_SCOPE_BLOCK) {
        bool pending = false;
        {
            std::lock_guard<std::mutex> lk(g_watchMu);
            auto pit = g_dataPending.find(window);
            pending = pit != g_dataPending.end() && pit->second;
        }
        if (pending) TriggerDataEvent(window);
    }
    /* 长扫描进行中: 整块画进度占位 (不显示上一页旧画面), 表头带保持空白; 完成后才回放新结果 */
    {
        ProgressState ps;
        if (GetProgress(window, &ps)) {
            if (scope == XJS_PAINT_SCOPE_BLOCK) {
                DrawProgressScreen(ops, paint, ps);
                return 1;
            }
            return 0;
        }
    }
    std::shared_ptr<const lc::ChartData> data;
    double curScrollY = 0.0;
    bool scrollPending = false;
    {
        std::lock_guard<std::mutex> lk(g_pubMu);
        auto it = g_pub.find(window);
        if (it == g_pub.end()) return 0;
        data = it->second;
        auto sit = g_curScrollY.find(window);
        if (sit != g_curScrollY.end()) curScrollY = sit->second;
        auto pit = g_scrollPending.find(window);
        scrollPending = pit != g_scrollPending.end();
    }
    if (!data) return 0;
    float bw = 0, bh = 0;
    if (ops->Bounds) ops->Bounds(paint, &bw, &bh);
    if (scope == XJS_PAINT_SCOPE_BLOCK) {
        const bool viewportMode = data->viewport && data->contentH > 0.0;
        if (viewportMode && ops->SetViewportHeight &&
            ops->structSize >= offsetof(XjsPaintOps, SetViewportHeight) + sizeof(ops->SetViewportHeight)) {
            /* 视口虚拟长页: 内容高 double 交给宿主滚动条, 画布坐标保持视口本地, 不预平移 */
            ops->SetViewportHeight(paint, data->contentH);
        } else {
            /* 声明本窗口内容总高 (0 = 旧缩放模式无滚动条): 宿主据此出滚动条并夹紧滚动偏移 */
            if (ops->SetContentHeight && ops->structSize >= sizeof(XjsPaintOps))
                ops->SetContentHeight(paint, float(data->contentH));
        }
        if (data->block.empty() && data->overlay.empty()) {
            if (!data->error.empty()) {
                DrawErrorCard(ops, paint, data->error);
                return 1;
            }
            /* 只画了 draw.header.*（未画块指令）也算有效整块帧，否则宿主回落普通列头导致表头指令不显示 */
            if (data->header.empty()) return 0;
        }
        /* 等待 worker 产出新帧期间临时平移旧快照防露白:
           - 传统整页 (宿主会按 scrollY 平移内容坐标): 补 curScrollY - genScrollY 抵消；
           - 视口虚拟长页 (宿主不平移, 帧已按生成时 scrollY 画成视口坐标): 滚轮小步直接平移差值模拟滚动；
             拖动滚动条/翻页造成大跨度跳转时，旧帧只覆盖一屏，平移会把它整屏推出视口变空白，
             所以超过半屏就冻结旧帧原位等待新帧。
             固定层 (draw.fixed) 不平移，旧帧等待期顶部页签/吸顶列头/工具条保持不动，不闪烁。 */
        double offsetY = 0.0;
        if (scrollPending && data->contentH > 0.0 && std::fabs(data->genScrollY - curScrollY) > 0.5) {
            const double delta = data->genScrollY - curScrollY;
            if (viewportMode) {
                if (std::fabs(delta) <= double(bh) * 0.5) offsetY = delta;
            } else {
                offsetY = -delta;
            }
        }
        Replay(data->block, ops, paint, bw, bh, data->blockW, data->blockH,
               data->contentH > 0.0, float(offsetY));
        if (!data->overlay.empty())
            Replay(data->overlay, ops, paint, bw, bh, data->blockW, data->blockH,
                   data->contentH > 0.0, 0.0f);
        if (!data->error.empty()) DrawErrorBanner(ops, paint, data->error);
        return 1;
    }
    if (scope == XJS_PAINT_SCOPE_HEADER) {
        /* 顶部表头带 (原列头位置): 只回放 draw.header.* 指令, 1:1 DIP 不缩放 */
        if (data->header.empty()) return 0;
        Replay(data->header, ops, paint, bw, bh, 0, 0, true);
        return 1;
    }
    if (scope == XJS_PAINT_SCOPE_PREVIEW) {
        /* 预览面板内容区 (标题栏下方 body): 回放 draw.preview.* 指令, 1:1 DIP; 空 = 不接管, 保持原生预览 */
        if (data->preview.empty()) return 0;
        Replay(data->preview, ops, paint, bw, bh, 0, 0, true);
        return 1;
    }
    if (scope == XJS_PAINT_SCOPE_SIDEBAR) {
        /* 侧栏内容区: 回放 draw.sidebar.* 指令, 1:1 DIP; 空 = 不接管, 保持原生侧栏 */
        if (data->sidebar.empty()) return 0;
        Replay(data->sidebar, ops, paint, bw, bh, 0, 0, true);
        return 1;
    }
    if (scope == XJS_PAINT_SCOPE_ROW) {
        const int fid = ops->RowFileId ? ops->RowFileId(paint) : -1;
        if (fid < 0) return 0;
        auto it = data->rows.find(fid);
        if (it == data->rows.end() || it->second.empty()) return 0;
        Replay(it->second, ops, paint, bw, bh, data->rowW, data->rowH);
        return 1;
    }
    return 0;
}

} // namespace

/* ==================== 导出面 ==================== */

static const XjsPluginInfo s_info = {
    XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo), "lua-chart", "1.6.4"
};

extern "C" XJS_PLUGIN_EXPORT const XjsPluginInfo* XJS_PLUGIN_CALL XjsPlugin_GetInfo(void) {
    return &s_info;
}

extern "C" XJS_PLUGIN_EXPORT int XJS_PLUGIN_CALL XjsPlugin_Init(XjsPluginCtx* ctx,
                                                                const XjsPluginHost* host) {
    if (!ctx || !host) return XJS_PLUGIN_ERR_ARG;
    g_ctx = ctx;
    g_host = host;
    if (host->size < offsetof(XjsPluginHost, QueryApi) + sizeof(void*))
        return XJS_PLUGIN_ERR_FAIL;
    g_cfgGet = reinterpret_cast<XjsApiConfigGet>(host->QueryApi(ctx, XJS_API_CONFIG_GET));
    g_uiPost = reinterpret_cast<XjsApiUiPost>(host->QueryApi(ctx, XJS_API_UI_POST));
    g_winEnum = reinterpret_cast<XjsApiWindowsEnum>(host->QueryApi(ctx, XJS_API_WINDOWS_ENUM));
    g_winLayout = reinterpret_cast<XjsApiWindowLayout>(host->QueryApi(ctx, XJS_API_WINDOW_LAYOUT));
    g_listPaint = reinterpret_cast<XjsApiListPaint*>(host->QueryApi(ctx, XJS_API_LIST_PAINT));
    if (!g_listPaint || g_listPaint->structSize < sizeof(XjsApiListPaint)) {
        if (host->Log) host->Log(ctx, 3, "lua-chart: list.paint API 不可用");
        return XJS_PLUGIN_ERR_FAIL;
    }
    g_listInput = reinterpret_cast<XjsApiListPaintInput*>(host->QueryApi(ctx, XJS_API_LIST_PAINT_INPUT));
    if (g_listInput && g_listInput->structSize < sizeof(XjsApiListPaintInput)) g_listInput = nullptr;
    g_listView = reinterpret_cast<XjsApiListPaintView*>(host->QueryApi(ctx, XJS_API_LIST_PAINT_VIEW));
    if (g_listView && g_listView->structSize < sizeof(XjsApiListPaintView)) g_listView = nullptr;
    g_chainSet = reinterpret_cast<XjsApiSearchChainSet>(host->QueryApi(ctx, XJS_API_SEARCH_CHAIN_SET));
    g_hostedFolders = reinterpret_cast<XjsApiHostedFolders>(host->QueryApi(ctx, XJS_API_HOSTED_FOLDERS));
    g_urlRun = reinterpret_cast<XjsApiUrlRun>(host->QueryApi(ctx, XJS_API_URL_RUN));
    g_stateApi = reinterpret_cast<XjsApiWindowState>(host->QueryApi(ctx, XJS_API_WINDOW_STATE));
    g_windowSelect = reinterpret_cast<XjsApiWindowSelect>(host->QueryApi(ctx, XJS_API_WINDOW_SELECT));
    g_windowSelection = reinterpret_cast<XjsApiWindowSelection>(host->QueryApi(ctx, XJS_API_WINDOW_SELECTION));
    g_windowFileMenu = reinterpret_cast<XjsApiWindowFileMenu>(host->QueryApi(ctx, XJS_API_WINDOW_FILE_MENU));
    g_winResultApi = reinterpret_cast<XjsApiWindowResult>(host->QueryApi(ctx, XJS_API_WINDOW_RESULT));
    g_resultDirTree = reinterpret_cast<XjsApiResultDirTree>(host->QueryApi(ctx, XJS_API_RESULT_DIR_TREE));
    g_resultDirChildren =
        reinterpret_cast<XjsApiResultDirChildren>(host->QueryApi(ctx, XJS_API_RESULT_DIR_CHILDREN));
    g_dataVersion = reinterpret_cast<XjsApiDataVersion>(host->QueryApi(ctx, XJS_API_DATA_VERSION));
    g_dataChangesSince =
        reinterpret_cast<XjsApiDataChangesSince>(host->QueryApi(ctx, XJS_API_DATA_CHANGES_SINCE));
    g_dataWatch = reinterpret_cast<XjsApiDataWatch>(host->QueryApi(ctx, XJS_API_DATA_WATCH));
    {
        std::lock_guard<std::mutex> lk(g_watchMu);
        g_winWatch.clear();
        g_dataPending.clear();
        g_winWatchGen.clear();
    }

    /* 数据目录：<插件目录>/data/scripts，示例脚本首启释放（已存在不覆盖） */
    const std::string moduleDir = ModuleDir();
    g_dataDir = PathToUtf8(FsPath(moduleDir) / "data");
    g_scriptsDir = PathToUtf8(FsPath(g_dataDir) / "scripts");
    std::error_code ec;
    fs::create_directories(FsPath(g_scriptsDir), ec);
    SyncSeeds(false);
    if (ec && host->Log) {
        const std::string msg = "lua-chart: 无法创建脚本目录 (" + ec.message() + ")";
        host->Log(ctx, 3, msg.c_str());
    }

    if (host->Subscribe(ctx, XJS_PLUGIN_EVT_SEARCH_COMPLETE | XJS_PLUGIN_EVT_SKIN |
                                 XJS_PLUGIN_EVT_SYNC) != XJS_PLUGIN_OK) {
        if (host->Log) host->Log(ctx, 3, "lua-chart: Subscribe 失败");
        return XJS_PLUGIN_ERR_FAIL;
    }

    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_stop = false;
        g_jobs.clear();
        g_activeCancel.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_pubMu);
        g_pub.clear();
        g_curScrollY.clear();
        g_scrollPending.clear();
    }
    lc::SetSearchRunner(&RunSearchFromLua, nullptr);
    lc::SetFoldersRunner(&RunFoldersFromLua, nullptr);
    lc::SetCopyTextRunner(&CopyTextFromLua, nullptr);
    lc::SetRevealPathRunner(&RevealPathFromLua, nullptr);
    lc::SetSelectRunner(&SelectFileFromLua, nullptr);
    lc::SetOpenRunner(&OpenFileFromLua, nullptr);
    lc::SetFileMenuRunner(&FileMenuFromLua, nullptr);
    lc::SetDirTreeRunner(&DirTreeFromLua, nullptr);
    lc::SetDirChildrenRunner(&DirChildrenFromLua, nullptr);
    lc::SetSelectedRunner(&SelectedFromLua, nullptr);
    lc::SetProgressRunner(&ProgressFromWorker, nullptr);
    lc::SetDataVersionRunner(&DataVersionFromLua, nullptr);
    lc::SetDataChangesRunner(&DataChangesFromLua, nullptr);
    /* 所有 Lua 回调入口先装好再起工作线程，避免 worker 抢先运行读到未初始化的函数指针。 */
    g_worker = std::thread(&WorkerLoop);
    const int cbRc = g_listPaint->SetCallback(ctx, &PaintCb, nullptr);
    if (cbRc != XJS_PLUGIN_OK && host->Log) {
        const std::string msg = "lua-chart: 注册列表绘制回调失败 (" + std::to_string(cbRc) + ")";
        host->Log(ctx, 3, msg.c_str());
    }
    if (g_listInput) {
        const int inRc = g_listInput->SetCallback(ctx, &InputCb, nullptr);
        if (inRc != XJS_PLUGIN_OK && host->Log)
            host->Log(ctx, 2, "lua-chart: 注册列表交互回调失败 (宿主版本过旧?)");
    }
    return XJS_PLUGIN_OK;
}

extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx*) {
    if (g_listInput && g_ctx) g_listInput->SetCallback(g_ctx, nullptr, nullptr);
    if (g_listPaint && g_ctx) g_listPaint->SetCallback(g_ctx, nullptr, nullptr);
    {
        std::lock_guard<std::mutex> lk(g_progMu);
        g_progress.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_stop = true;
        for (auto& kv : g_activeCancel)
            if (kv.second) kv.second->store(true);
        g_jobs.clear();
    }
    g_cv.notify_all();
    if (g_worker.joinable()) g_worker.join();
    /* worker 停稳后才能清 Lua 宿主回调入口：先清指针再 join 会让在途 VM 调空指针/数据竞争。 */
    lc::SetSearchRunner(nullptr, nullptr);
    lc::SetFoldersRunner(nullptr, nullptr);
    lc::SetCopyTextRunner(nullptr, nullptr);
    lc::SetRevealPathRunner(nullptr, nullptr);
    lc::SetSelectRunner(nullptr, nullptr);
    lc::SetOpenRunner(nullptr, nullptr);
    lc::SetFileMenuRunner(nullptr, nullptr);
    lc::SetDirTreeRunner(nullptr, nullptr);
    lc::SetDirChildrenRunner(nullptr, nullptr);
    lc::SetSelectedRunner(nullptr, nullptr);
    lc::SetProgressRunner(nullptr, nullptr);
    lc::SetDataVersionRunner(nullptr, nullptr);
    lc::SetDataChangesRunner(nullptr, nullptr);
    ClearAllWindowWatch();
    {
        std::lock_guard<std::mutex> lk(g_pubMu);
        g_pub.clear();
        g_curScrollY.clear();
        g_scrollPending.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_activeCancel.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_pageMu);
        g_pageScript.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_schemaMu);
        g_schemaCache.clear();
    }
    g_cfgGet = nullptr;
    g_uiPost = nullptr;
    g_winEnum = nullptr;
    g_winLayout = nullptr;
    g_listPaint = nullptr;
    g_listInput = nullptr;
    g_listView = nullptr;
    g_chainSet = nullptr;
    g_hostedFolders = nullptr;
    g_urlRun = nullptr;
    g_stateApi = nullptr;
    g_windowSelect = nullptr;
    g_windowSelection = nullptr;
    g_windowFileMenu = nullptr;
    g_winResultApi = nullptr;
    g_resultDirTree = nullptr;
    g_resultDirChildren = nullptr;
    g_dataVersion = nullptr;
    g_dataChangesSince = nullptr;
    g_dataWatch = nullptr;
    g_host = nullptr;
    g_ctx = nullptr;
}

extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnEvent(
    XjsPluginCtx*, int eventType, XjsWindowToken window, void* result) {
    /* 数据变化（宿主 DataChangeHub 在引擎同步 settle/宿主重建/盘移除后派发）：
       不重跑 on_search、不抢在用户当前交互之前；给每个还开着图表页的窗口投递一条
       ev.type="data"（同窗未处理的旧 data 事件合并掉），由脚本按 ev.changes/full 自行刷新。 */
    if (eventType == XJS_PLUGIN_EVT_SYNC) {
        if (!g_listPaint || !g_winResultApi) return;
        std::vector<XjsWindowToken> tokens;
        {
            std::lock_guard<std::mutex> lk(g_pageMu);
            for (const auto& kv : g_pageScript) {
                if (!kv.second.empty()) tokens.push_back(kv.first);
            }
        }
        if (tokens.empty()) return;
        /* 宿主已按订阅域过滤并合并节流；这里再对隐藏/最小化窗做一次“必要刷新”判断：
           不可见只记 pending，恢复绘制时补发，不为看不见的界面跑 Lua。 */
        for (XjsWindowToken token : tokens) TriggerDataEvent(token);
        return;
    }
    /* 皮肤变化：不重跑 on_search（避免重新全量扫描），投递 ev.type="skin" 让脚本用缓存重绘；
       即使脚本不处理 skin 事件，已有指令里的语义色名也会由宿主按新皮肤重解析自动变色。 */
    if (eventType == XJS_PLUGIN_EVT_SKIN) {
        if (!g_listPaint || !window || !ChartPageActive(window)) return;
        xjs_result* res = g_winResultApi ? g_winResultApi(g_ctx, window) : nullptr;
        if (!res || !xjs_result_IsEffective(res)) return;
        {
            std::lock_guard<std::mutex> lk(g_pageMu);
            auto pit = g_pageScript.find(window);
            if (pit == g_pageScript.end() || pit->second.empty()) return;
        }
        lc::Geometry geom = QueryGeometry(window);
        const ChartWinInfo winInfo = QueryChartWindow(window);
        geom.scrollY = winInfo.scrollY;
        auto cancel = std::make_shared<std::atomic<bool>>(false);
        {
            std::lock_guard<std::mutex> lk(g_mu);
            /* 合并同窗待处理的皮肤事件，避免快速换肤堆积多轮重绘 */
            for (auto eit = g_jobs.begin(); eit != g_jobs.end();) {
                if (eit->kind == JobKind::Event && eit->token == window && eit->ev.skinEvent)
                    eit = g_jobs.erase(eit);
                else
                    ++eit;
            }
            Job job;
            job.kind = JobKind::Event;
            job.token = window;
            job.result = res;
            job.geom = geom;
            job.cancel = cancel;
            job.ev.skinEvent = true;
            job.ev.scope = XJS_PAINT_SCOPE_BLOCK;
            job.ev.scrollY = geom.scrollY;
            g_jobs.push_back(std::move(job));
            std::lock_guard<std::mutex> plk(g_pubMu);
            g_curScrollY[window] = geom.scrollY;
        }
        g_cv.notify_one();
        return;
    }
    if (eventType != XJS_PLUGIN_EVT_SEARCH_COMPLETE || !result || !window) return;
    if (!g_listPaint) return;
    lc::Geometry geom = QueryGeometry(window);
    const ChartWinInfo winInfo = QueryChartWindow(window);
    geom.scrollY = winInfo.scrollY;   /* 新搜索结果回来时宿主已把自绘页滚回顶部(0); 链接/原地刷新也能拿到当前偏移 */
    std::vector<XjsWindowToken> alive = EnumerateWindows();
    if (alive.empty()) alive.push_back(window);
    /* `@图表:<脚本>` 胶囊: 宿主负责把胶囊与整块图表视图同步 (摘掉胶囊即退出视图);
       这里按状态里的「图表脚本」选页脚本 —— 没有胶囊就不跑任何脚本 (不回落默认文件名)。 */
    const std::string chartScript = winInfo.script;
    std::string scriptName;
    {
        std::lock_guard<std::mutex> lk(g_pageMu);
        if (!chartScript.empty()) {
            g_pageScript[window] = chartScript;
            scriptName = chartScript;   /* 非法名/不存在由 worker 按现有错误页回报 */
            if (g_listView) g_listView->SetBlockMode(g_ctx, window, 1);
        } else {
            g_pageScript.erase(window);
        }
        for (auto it = g_pageScript.begin(); it != g_pageScript.end();) {
            if (std::find(alive.begin(), alive.end(), it->first) == alive.end())
                it = g_pageScript.erase(it);
            else
                ++it;
        }
    }
    /* 新一轮搜索：先递增本窗订阅代际并撤掉旧订阅域，worker 跑完 on_search 后按脚本新声明的
       files.watch 重新上报；旧 job 的迟到上报因代际不匹配会被丢弃。 */
    const unsigned long long watchGen = BumpWindowWatchGen(window);
    PruneWindowWatches(window, alive);
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_activeCancel.find(window);
        if (it != g_activeCancel.end() && it->second) it->second->store(true);
        g_activeCancel[window] = cancel;
        /* 本轮搜索之前的交互事件针对旧结果/旧状态，清掉不再投递给新结果（worker 正在跑的那条自然先结束） */
        for (auto eit = g_jobs.begin(); eit != g_jobs.end();) {
            if (eit->kind == JobKind::Event && eit->token == window)
                eit = g_jobs.erase(eit);
            else
                ++eit;
        }
        for (auto sit = g_activeCancel.begin(); sit != g_activeCancel.end();) {
            if (std::find(alive.begin(), alive.end(), sit->first) == alive.end())
                sit = g_activeCancel.erase(sit);
            else
                ++sit;
        }
        Job job;
        job.kind = JobKind::Run;
        job.token = window;
        job.result = static_cast<xjs_result*>(result);
        job.geom = geom;
        job.cancel = cancel;
        job.alive = alive;
        job.scriptName = scriptName;
        job.watchGen = watchGen;
        g_jobs.push_back(std::move(job));
    }
    g_cv.notify_one();
    /* 已关闭窗口的已发布快照一并清掉（避免内存留着死窗口的指令） */
    {
        std::lock_guard<std::mutex> lk(g_pubMu);
        g_curScrollY[window] = geom.scrollY;
        g_scrollPending.erase(window);
        for (auto it = g_pub.begin(); it != g_pub.end();) {
            if (std::find(alive.begin(), alive.end(), it->first) == alive.end())
                it = g_pub.erase(it);
            else
                ++it;
        }
        for (auto sit = g_curScrollY.begin(); sit != g_curScrollY.end();) {
            if (std::find(alive.begin(), alive.end(), sit->first) == alive.end())
                sit = g_curScrollY.erase(sit);
            else
                ++sit;
        }
        for (auto pit = g_scrollPending.begin(); pit != g_scrollPending.end();) {
            if (std::find(alive.begin(), alive.end(), pit->first) == alive.end())
                pit = g_scrollPending.erase(pit);
            else
                ++pit;
        }
    }
}

extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnConfigChanged(
    XjsPluginCtx*, const char*) {
    /* 配置（超时）变了：丢常驻 VM + 清图，下次搜索按新配置重载脚本 */
    ResetAll();
}

extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnCommand(
    XjsPluginCtx*, const char* cmdIdUtf8, XjsWindowToken, const int*, int, int) {
    if (!cmdIdUtf8) return;
    if (std::strcmp(cmdIdUtf8, "reset") == 0) ResetAll();
    else if (std::strcmp(cmdIdUtf8, "restore_seeds") == 0) {
        /* 先强制覆盖内置种子文件（并清掉删除标记），再清常驻 VM；下一次执行搜索即加载新脚本 */
        SyncSeeds(true);
        {
            std::lock_guard<std::mutex> lk(g_schemaMu);
            g_schemaCache.clear();
        }
        ResetAll();
    } else if (std::strncmp(cmdIdUtf8, "script_delete:", 14) == 0) {
        const std::string name = cmdIdUtf8 + 14;
        if (IsBadScriptName(name) || !EndsWithLuaName(name)) return;
        const std::string path = ScriptFilePath(name);
        std::error_code ec;
        if (!fs::is_regular_file(FsPath(path), ec)) return;
        fs::remove(FsPath(path), ec);
        if (ec) return;
        {
            std::lock_guard<std::mutex> lk(g_schemaMu);
            g_schemaCache.erase(name);
        }
        if (IsSeedScriptName(name)) {
            DisableSeedScript(name);
            RemoveSeedStateEntry(name);
        }
        {
            std::lock_guard<std::mutex> lk(g_settingsMu);
            picojson::object all = LoadScriptSettingsLocked();
            auto it = all.find(name);
            if (it != all.end()) {
                all.erase(it);
                SaveScriptSettingsLocked(all);
            }
        }
    }
}

extern "C" XJS_PLUGIN_EXPORT int XJS_PLUGIN_CALL XjsPlugin_DynamicConfig(
    XjsPluginCtx*, const char* reqJsonUtf8, char* buf, int cap) {
    const std::string out = HandleDynamicConfigRequest(reqJsonUtf8);
    if (!buf || cap <= 0) return static_cast<int>(out.size());
    if (cap < static_cast<int>(out.size())) return static_cast<int>(out.size());
    if (!out.empty()) std::memcpy(buf, out.data(), out.size());
    return static_cast<int>(out.size());
}
