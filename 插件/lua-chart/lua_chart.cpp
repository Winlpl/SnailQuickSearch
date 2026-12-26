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
XjsApiWindowState g_stateApi = nullptr;
XjsApiWindowSelect g_windowSelect = nullptr;
XjsApiWindowResult g_winResultApi = nullptr;
std::string g_dataDir;
std::string g_scriptsDir;

/* @图表:<脚本> 自绘页状态: 窗口令牌 → 页脚本名 (g_pageMu 保护; 由宿主状态里的「图表脚本」胶囊值驱动) */
std::mutex g_pageMu;
std::unordered_map<XjsWindowToken, std::string> g_pageScript;

#include "lua_chart_seeds_gen.h"   /* 内置种子脚本: scripts/*.lua 由 CMake 嵌入生成 */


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
    if (scale <= 0) scale = 1.0;
    g.viewW = float(w / scale);
    g.viewH = float(h / scale);
    g.rowW = g.viewW;
    g.rowH = float(rh / scale);
    g.headW = float(hw / scale);
    g.headH = float(hh / scale);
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
    lc::EventInput ev;        /* Event */
};

/* worker 线程独占的每窗口状态（常驻 VM + 最近几何/结果，事件重绘时复用） */
struct WinState {
    lc::WinVm vm;
    lc::Geometry geom;
    xjs_result* result = nullptr;
};

std::mutex g_mu;
std::condition_variable g_cv;
std::deque<Job> g_jobs;
std::unordered_map<XjsWindowToken, std::shared_ptr<std::atomic<bool>>> g_activeCancel;
bool g_stop = false;
std::thread g_worker;

std::mutex g_pubMu;
std::unordered_map<XjsWindowToken, std::shared_ptr<const lc::ChartData>> g_pub;
/* 各窗当前自绘页滚动偏移 (UI 线程在 InputCb/OnEvent 更新, PaintCb 读; 同 g_pubMu 保护) */
std::unordered_map<XjsWindowToken, double> g_curScrollY;
/* 各窗有滚动事件等待 worker 回新帧 (同 g_pubMu 保护): 只在这段等待期把旧快照冻结在原屏幕位置；
   不处理 scroll 的脚本不会产出新帧，worker 结束后清掉标记并重绘，旧快照立即按宿主平移正常滚动。 */
std::unordered_map<XjsWindowToken, bool> g_scrollPending;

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

/* files.batch 长扫描进度回调 (worker): 更新进度快照 + 请 UI 线程重绘 (PaintCb 画进度占位) */
void ProgressFromWorker(void*, uint64_t token, const std::string& label, long long done,
                        long long total) {
    if (!token) return;
    {
        std::lock_guard<std::mutex> lk(g_progMu);
        g_progress[static_cast<XjsWindowToken>(token)] = ProgressState{label, done, total};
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

/* 规则：
   - force = true：用最新内置种子强制覆盖所有内置脚本（用户自建 .lua 不动）。
   - 文件不存在：释放并记录哈希。
   - 文件存在且磁盘内容哈希 == 上次插件写入哈希（用户未改）：自动升级为最新内置脚本。
   - 文件存在但哈希与记录不符（用户改过）：保留用户版本，不动。
   - 状态文件无记录但文件已存在（旧版首次升级上来）：不覆盖，把当前磁盘哈希记为基线，
     这样后续插件再升级时只要用户没改过即可自动跟进。
   - 内置种子被移除（新版本不再内置）：若上次记录的哈希与磁盘一致（用户未改过）就删除，
     用户改过的版本保留；用户自建脚本从未进过状态文件，不受影响。 */
void SyncSeeds(bool force) {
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
}

void ResetAll() {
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

/* 宿主状态里的自绘页信息: 图表脚本 = 搜索框 @图表 胶囊值 (空 = 没有胶囊);
   图表滚动/图表内容高 = 整块自绘页当前滚动偏移与内容总高 (DIP)。 */
struct ChartWinInfo {
    std::string script;
    double scrollY = 0;
    double contentH = 0;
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
    return out;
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

/* list.paint.input 事件回调 (UI 线程): 只投递/合并到 worker 队列, 立刻返回 */
int InputCb(void*, XjsWindowToken window, const XjsListInputEvent* ev) {
    if (!ev || !window || !g_listPaint) return 0;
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
        {
            std::unique_lock<std::mutex> lk(g_mu);
            g_cv.wait(lk, [] { return g_stop || !g_jobs.empty(); });
            if (g_stop && g_jobs.empty()) break;
            job = std::move(g_jobs.front());
            g_jobs.pop_front();
        }
        if (job.kind == JobKind::Reset) {
            for (auto& kv : wins) lc::VmClose(&kv.second.vm);
            wins.clear();
            continue;
        }
        if (g_stop) break;
        if (job.kind == JobKind::Event) {
            if (job.cancel && job.cancel->load()) { ClearScrollPendingIfIdle(job.token); continue; }
            auto wit = wins.find(job.token);
            if (wit == wins.end() || !wit->second.vm.L) { ClearScrollPendingIfIdle(job.token); continue; }
            if (!job.result || !xjs_result_IsEffective(job.result)) {
                ClearScrollPendingIfIdle(job.token);
                continue;   /* 结果已随新搜索/关窗失效 */
            }
            WinState& ws = wit->second;
            if (job.ev.kind == XJS_LIST_INPUT_RESIZE) {
                /* 行区尺寸变化自动重排: 复用常驻 VM (不重载脚本、保留全局状态); 有 on_search 重跑统计布局,
                   纯 on_event 脚本则派发 type="resize" 事件自行重绘。失败保留上一帧。 */
                auto data = std::make_shared<lc::ChartData>();
                const int timeoutMs = ConfigTimeoutMs();
                ws.result = job.result;
                ws.vm.token = job.token;
                ws.geom = job.geom;
                if (ws.vm.hasOnSearch || !ws.vm.hasOnEvent) {
                    lc::VmRun(&ws.vm, job.result, ws.geom, timeoutMs, job.cancel.get(), data.get());
                } else {
                    lc::VmRunEvent(&ws.vm, job.result, ws.geom, timeoutMs, job.cancel.get(), job.ev, data.get());
                }
                ClearProgress(job.token);
                if (job.cancel && job.cancel->load()) { ClearScrollPendingIfIdle(job.token); continue; }
                if (!data->error.empty()) {
                    if (g_host && g_host->Log) {
                        const std::string msg = "lua-chart: resize 重排失败: " + data->error;
                        g_host->Log(g_ctx, 2, msg.c_str());
                    }
                    ClearScrollPendingIfIdle(job.token);
                    continue;
                }
                Publish(job.token, data);
                ClearScrollPendingIfIdle(job.token);
                continue;
            }
            if (!ws.vm.hasOnEvent) { ClearScrollPendingIfIdle(job.token); continue; }
            ws.result = job.result;
            ws.vm.token = job.token;
            auto data = std::make_shared<lc::ChartData>();
            const int timeoutMs = ConfigTimeoutMs();
            /* 事件带当前滚动偏移 (SCROLL = 滚动后新偏移): 更新几何, 使 on_event 里的 view.scrollY 与宿主一致 */
            ws.geom.scrollY = job.ev.scrollY;
            lc::VmRunEvent(&ws.vm, job.result, ws.geom, timeoutMs, job.cancel.get(), job.ev, data.get());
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
                    data->header = prev->header;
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
            /* 只画 draw.header.*（块与行都空）同样是有效整块更新，必须发布 */
            if (!data->block.empty() || !data->rows.empty() || !data->header.empty())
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
                it = wins.erase(it);
            } else {
                ++it;
            }
        }
        if (job.cancel && job.cancel->load()) continue;

        auto data = std::make_shared<lc::ChartData>();
        if (job.scriptName.empty()) {
            /* 没选图表脚本（搜索框没有 @图表 胶囊）：不回落任何默认文件名，清掉进度与本窗旧图快照 */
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
        const uint64_t stamp = FileStamp(scriptPath);
        if (!vm.L || vm.scriptName != scriptName || vm.scriptStamp != stamp) {
            if (vm.L) lc::VmClose(&vm);
            std::string err;
            std::string src;
            if (!ReadTextFile(scriptPath, &src)) err = "无法读取脚本文件";
            if (err.empty() && lc::VmCreate(&vm, src, scriptName, &err, timeoutMs, job.cancel.get())) {
                vm.scriptName = scriptName;
                vm.scriptStamp = stamp;
                vm.token = job.token;
            } else {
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
        lc::VmRun(&vm, job.result, job.geom, timeoutMs, job.cancel.get(), data.get());
        ClearProgress(job.token);   /* 本轮统计结束 (成功/出错/取消): 撤掉进度占位再发布结果 */
        if (job.cancel && job.cancel->load()) continue;   /* 被新一轮搜索顶掉：静默丢弃 */
        if (!data->error.empty() && g_host && g_host->Log) {
            const std::string msg = "lua-chart: " + data->error;
            g_host->Log(g_ctx, 2, msg.c_str());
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
            if (ops->Text)
                ops->Text(paint, c.a * sx, c.b * sy + offsetY, c.text.c_str(), c.style.fontSlot,
                          col, c.style.align);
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

std::string FmtCount(long long v) {
    const std::string s = std::to_string(v < 0 ? -v : v);
    std::string out;
    if (v < 0) out.push_back('-');
    const int n = int(s.size());
    for (int i = 0; i < n; ++i) {
        if (i > 0 && (n - i) % 3 == 0) out.push_back(',');
        out.push_back(s[size_t(i)]);
    }
    return out;
}

/* 长扫描进度占位: 在自绘画布上画居中进度卡 (标题 + 已扫行数/总行数 + 进度条) */
void DrawProgressScreen(const XjsPaintOps* ops, void* paint, const ProgressState& ps) {
    float w = 0, h = 0;
    if (ops->Bounds) ops->Bounds(paint, &w, &h);
    if (w <= 0 || h <= 0) return;
    auto col = [&](int slot, unsigned int fallback) -> unsigned int {
        return ops->ThemeColor ? ops->ThemeColor(paint, slot) : fallback;
    };
    const unsigned int cBg = col(XJS_PAINT_COLOR_BG1, 0xFF111827u);
    const unsigned int cPanel = col(XJS_PAINT_COLOR_PANEL, 0xFF1F2937u);
    const unsigned int cPanel2 = col(XJS_PAINT_COLOR_PANEL2, 0xFF374151u);
    const unsigned int cText = col(XJS_PAINT_COLOR_TEXT, 0xFFF3F4F6u);
    const unsigned int cDim = col(XJS_PAINT_COLOR_TEXT_DIM, 0xFF9CA3AFu);
    const unsigned int cAccent = col(XJS_PAINT_COLOR_ACCENT, 0xFF3B82F6u);
    const unsigned int cBorder = col(XJS_PAINT_COLOR_BORDER_STRONG, 0xFF4B5563u);
    if (ops->Rect) ops->Rect(paint, 0, 0, w, h, cBg, 0, 0);
    const float cw = w < 440.0f ? w - 32.0f : 420.0f;
    const float ch = 118.0f;
    const float cx = (w - cw) / 2.0f;
    float cy = (h - ch) / 2.0f - 12.0f;
    if (cy < 12.0f) cy = 12.0f;
    if (cx < 8.0f) return;
    if (ops->Rect) {
        ops->Rect(paint, cx, cy, cw, ch, cPanel, 10.0f, 0.0f);
        ops->Rect(paint, cx + 0.5f, cy + 0.5f, cw - 1.0f, ch - 1.0f, cBorder, 10.0f, 1.0f);
    }
    const std::string title = ps.label.empty() ? std::string("正在统计结果…") : ps.label;
    const long long total = ps.total > 0 ? ps.total : 0;
    long long done = ps.done < 0 ? 0 : ps.done;
    if (done > total) done = total;
    const int pct = total > 0 ? int(done * 100 / total) : 0;
    const std::string line = "已扫描 " + FmtCount(done) + " / " + FmtCount(total) + " 项 · " +
                             std::to_string(pct) + "%";
    if (ops->Text) {
        ops->Text(paint, cx + 18.0f, cy + 16.0f, title.c_str(), XJS_PAINT_FONT_ROW, cText, XJS_PAINT_ALIGN_LEFT);
        ops->Text(paint, cx + 18.0f, cy + 46.0f, line.c_str(), XJS_PAINT_FONT_DIM, cDim, XJS_PAINT_ALIGN_LEFT);
    }
    const float barX = cx + 18.0f, barW = cw - 36.0f, barY = cy + 78.0f, barH = 10.0f;
    if (ops->Rect) {
        ops->Rect(paint, barX, barY, barW, barH, cPanel2, 5.0f, 0.0f);
        const float frac = total > 0 ? float(double(done) / double(total)) : 0.0f;
        const float fillW = barW * (frac < 0.0f ? 0.0f : (frac > 1.0f ? 1.0f : frac));
        if (fillW > 1.0f) ops->Rect(paint, barX, barY, fillW, barH, cAccent, 5.0f, 0.0f);
    }
    if (ops->Text)
        ops->Text(paint, cx + 18.0f, cy + 96.0f, "扫描在后台线程进行，界面可继续操作", XJS_PAINT_FONT_TINY, cDim, XJS_PAINT_ALIGN_LEFT);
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
        if (data->block.empty()) {
            if (!data->error.empty()) {
                DrawErrorCard(ops, paint, data->error);
                return 1;
            }
            /* 只画了 draw.header.*（未画块指令）也算有效整块帧，否则宿主回落普通列头导致表头指令不显示 */
            if (data->header.empty()) return 0;
        }
        /* 等待 worker 产出新帧期间临时平移旧快照防露白:
           - 传统整页 (宿主会按 scrollY 平移内容坐标): 补 curScrollY - genScrollY 抵消；
           - 视口虚拟长页 (宿主不平移, 帧已按生成时 scrollY 画成视口坐标): 直接平移差值模拟滚动。 */
        double offsetY = 0.0;
        if (scrollPending && data->contentH > 0.0 && std::fabs(data->genScrollY - curScrollY) > 0.5)
            offsetY = viewportMode ? (data->genScrollY - curScrollY) : (curScrollY - data->genScrollY);
        Replay(data->block, ops, paint, bw, bh, data->blockW, data->blockH,
               data->contentH > 0.0, float(offsetY));
        if (!data->error.empty()) DrawErrorBanner(ops, paint, data->error);
        return 1;
    }
    if (scope == XJS_PAINT_SCOPE_HEADER) {
        /* 顶部表头带 (原列头位置): 只回放 draw.header.* 指令, 1:1 DIP 不缩放 */
        if (data->header.empty()) return 0;
        Replay(data->header, ops, paint, bw, bh, 0, 0, true);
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
    XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo), "lua-chart", "1.3.0"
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
    g_stateApi = reinterpret_cast<XjsApiWindowState>(host->QueryApi(ctx, XJS_API_WINDOW_STATE));
    g_windowSelect = reinterpret_cast<XjsApiWindowSelect>(host->QueryApi(ctx, XJS_API_WINDOW_SELECT));
    g_winResultApi = reinterpret_cast<XjsApiWindowResult>(host->QueryApi(ctx, XJS_API_WINDOW_RESULT));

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

    if (host->Subscribe(ctx, XJS_PLUGIN_EVT_SEARCH_COMPLETE) != XJS_PLUGIN_OK) {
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
    g_worker = std::thread(&WorkerLoop);
    lc::SetSearchRunner(&RunSearchFromLua, nullptr);
    lc::SetSelectRunner(&SelectFileFromLua, nullptr);
    lc::SetProgressRunner(&ProgressFromWorker, nullptr);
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
    lc::SetSearchRunner(nullptr, nullptr);
    lc::SetSelectRunner(nullptr, nullptr);
    lc::SetProgressRunner(nullptr, nullptr);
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
    g_cfgGet = nullptr;
    g_uiPost = nullptr;
    g_winEnum = nullptr;
    g_winLayout = nullptr;
    g_listPaint = nullptr;
    g_listInput = nullptr;
    g_listView = nullptr;
    g_chainSet = nullptr;
    g_stateApi = nullptr;
    g_windowSelect = nullptr;
    g_winResultApi = nullptr;
    g_host = nullptr;
    g_ctx = nullptr;
}

extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnEvent(
    XjsPluginCtx*, int eventType, XjsWindowToken window, void* result) {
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
        /* 先强制覆盖内置种子文件，再清常驻 VM；下一次执行搜索即加载新脚本 */
        SyncSeeds(true);
        ResetAll();
    }
}
