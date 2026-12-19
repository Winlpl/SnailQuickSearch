/*
 * type_stats.cpp — 蜗牛快搜 Qt 版插件「文件类型统计」（跨平台）
 *
 * 每次搜索完成，按引擎文件筛选器分类统计这批结果，侧栏完整列出分类表顺序：
 * 每行 = 分类 + 数量；「其他」恒在末尾。点一行 = 经 hosted.toggle 增/减一颗 @分类 胶囊
 * （多值 = 或），再点同一行 = 取消。侧栏收起时不起统计。
 * 后台线程只碰引擎结果对象；sidebar.set 经 ui.post 回 UI 线程。
 */
#include "../公共/xjs_plugin_portable.h"
#include "../公共/picojson.h"
#include "../../核心/xjs_plugin_sdk.h"
#include "xunjieso.h"

#include <string>
#include <vector>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static XjsPluginCtx* g_ctx = nullptr;
static const XjsPluginHost* g_host = nullptr;
static XjsApiSidebarSet g_sideSet = nullptr;
static XjsApiConfigGet g_cfgGet = nullptr;
static XjsApiWindowState g_winState = nullptr;
static XjsApiHostedToggle g_toggle = nullptr;
static XjsApiUiPost g_uiPost = nullptr;

static std::mutex g_mu;
static std::condition_variable g_cv;
static xjs_result* g_reqResult = nullptr;
static unsigned long g_gen = 0;
static bool g_stop = false;
static std::thread g_worker;
static std::vector<std::string> g_selTypes;   /* 链上 @分类 胶囊值集（UI 线程更新，后台读） */

static std::string TsJsonEsc(const std::string& utf8) {
    static const char* const HEX = "0123456789abcdef";
    std::string out;
    out.reserve(utf8.size() + 8);
    for (size_t i = 0; i < utf8.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        if (c == '"') { out += "\\\""; continue; }
        if (c == '\\') { out += "\\\\"; continue; }
        if (c < 0x20) { out += "\\u00"; out += HEX[(c >> 4) & 0xF]; out += HEX[c & 0xF]; continue; }
        out += static_cast<char>(c);
    }
    return out;
}

static std::string TsFmtCount(long long n) {
    char b[32];
    if (n >= 10000) {
        const long long w = n / 10000, r = (n % 10000) / 1000;
        if (r == 0) std::snprintf(b, sizeof(b), "%lldw", w);
        else std::snprintf(b, sizeof(b), "%lld.%lldw", w, r);
    } else {
        std::snprintf(b, sizeof(b), "%lld", n);
    }
    return b;
}

/* ==================== 配置（只读） ==================== */

static std::string TsCfgJson() {
    if (!g_cfgGet) return {};
    int n = g_cfgGet(g_ctx, nullptr, 0);
    if (n <= 0) return {};
    std::string j(static_cast<size_t>(n) + 1, '\0');
    n = g_cfgGet(g_ctx, &j[0], n);
    if (n < 0) return {};
    j[static_cast<size_t>(n)] = '\0';
    return j;
}

static std::string TsCfgField(const std::string& json, const char* key) {
    const std::string pat = std::string("\"") + key + "\"";
    const size_t k = json.find(pat);
    if (k == std::string::npos) return {};
    const size_t colon = json.find(':', k + pat.size());
    if (colon == std::string::npos) return {};
    const size_t q1 = json.find('"', colon + 1);
    if (q1 == std::string::npos) return {};
    const size_t q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return {};
    return json.substr(q1 + 1, q2 - q1 - 1);
}

/* ==================== 解析引擎 JSON ==================== */

static void TsParseNameArray(const std::string& json, std::vector<std::string>* out) {
    out->clear();
    if (json.empty()) return;
    picojson::value v;
    if (!picojson::parse(v, json).empty()) return;
    if (v.is<std::string>()) {
        if (v.get<std::string>() != "全部") out->push_back(v.get<std::string>());
        return;
    }
    if (!v.is<picojson::array>()) return;
    for (const auto& e : v.get<picojson::array>())
        if (e.is<std::string>() && e.get<std::string>() != "全部") out->push_back(e.get<std::string>());
}

struct TsTypeRow { int order = 0; std::string name; int type = -1; long long count = 0; };

static int TsParseFileTypeStats(const std::string& json, std::vector<TsTypeRow>* rows,
                                long long* unclassified) {
    rows->clear();
    *unclassified = 0;
    if (json.empty()) return 0;
    picojson::value v;
    if (!picojson::parse(v, json).empty() || !v.is<picojson::array>()) return 0;
    int order = 0, entries = 0;
    for (const auto& el : v.get<picojson::array>()) {
        if (!el.is<picojson::object>()) continue;
        const picojson::object& o = el.get<picojson::object>();
        auto nit = o.find("名称"), cit = o.find("数量");
        if (nit == o.end() || !nit->second.is<std::string>() ||
            cit == o.end() || !cit->second.is<double>()) { ++order; ++entries; continue; }
        const std::string name = nit->second.get<std::string>();
        const double cd = cit->second.get<double>();
        int type = -1;
        auto tit = o.find("类型");
        if (tit != o.end() && tit->second.is<double>()) {
            const double td = tit->second.get<double>();
            if (td >= 0 && td <= 255) type = static_cast<int>(td);
        }
        ++entries;
        if (name.empty() || cd < 0) { ++order; continue; }
        const long long count = static_cast<long long>(cd);
        /* 引擎的“全部”项按结果总数回（P3-3/B），不是未归类数量；跳过它，
           “其他”由 total - 各分类数量之和 得出。 */
        if (type == 0) { ++order; continue; }
        rows->push_back({order, name, type, count});
        ++order;
    }
    return entries;
}

static void TsZeroRowsFromAllFilter(const std::string& json, std::vector<TsTypeRow>* rows) {
    rows->clear();
    if (json.empty()) return;
    picojson::value v;
    if (!picojson::parse(v, json).empty() || !v.is<picojson::array>()) return;
    int order = 0;
    for (const auto& el : v.get<picojson::array>()) {
        if (!el.is<picojson::object>()) continue;
        const picojson::object& o = el.get<picojson::object>();
        auto nit = o.find("名称");
        if (nit == o.end() || !nit->second.is<std::string>()) { ++order; continue; }
        const std::string name = nit->second.get<std::string>();
        int type = -1;
        auto tit = o.find("类型");
        if (tit != o.end() && tit->second.is<double>()) {
            const double td = tit->second.get<double>();
            if (td >= 0 && td <= 255) type = static_cast<int>(td);
        }
        if (name.empty() || type == 0) { ++order; continue; }
        rows->push_back({order, name, type, 0});
        ++order;
    }
}

/* ==================== 统计（后台线程） ==================== */

static bool TsBuildStatsJson(xjs_result* r, unsigned long gen, std::string* out) {
    *out = "";
    if (!r || !xjs_result_IsEffective(r)) { *out = "[]"; return true; }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_stop || gen != g_gen) return false;
    }
    const long long total = static_cast<long long>(xjs_result_GetCount(r));
    const char* st = xjs_result_GetFileTypeStats(r);
    /* 引擎这两个接口共用同一块 TLS 文本缓冲：必须先拷走统计 JSON，再取选中分类，
       否则第二次调用会把第一份结果覆盖成 ["全部"]（统计全 0 的根因）。 */
    const std::string statJson = st ? std::string(st) : "";
    const char* sf = xjs_result_GetSelectedFilter(r);
    const std::string selJson = sf ? std::string(sf) : "";
    if (!xjs_result_IsEffective(r)) return false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_stop || gen != g_gen) return false;
    }

    std::vector<TsTypeRow> rows;
    long long unclassified = 0;
    const int entries = TsParseFileTypeStats(statJson, &rows, &unclassified);
    /* 引擎的“全部”项按结果总数回，不能当未归类；未归类 = 总数 - 各命名分类之和。 */
    long long namedTotal = 0;
    for (const auto& row : rows) namedTotal += row.count;
    unclassified = total > namedTotal ? total - namedTotal : 0;
    bool anyNamedCount = false;
    for (const auto& row : rows) {
        if (row.count > 0) { anyNamedCount = true; break; }
    }
    /* 引擎统计可能只回“全部”而各分类都是 0（目录类型尤其常见）。这时不能把整批
       都算进“其他”；退回逐条读类型码，按配置里的类型字节重新归类。 */
    if (entries <= 0 || !anyNamedCount) {
        const char* all = xjs_result_GetAllFilter(r);
        if (!all || !*all) return true;
        TsZeroRowsFromAllFilter(all, &rows);
        if (rows.empty()) return true;
        unclassified = 0;
        if (total > 0) {
            /* 引擎没给现成统计（部分平台/筛选配置尚未回填数量）：退回逐条读类型码。
               只在后台线程做；每 1024 行检查一次停止位与世代。
               注意按类型字节匹配，不能拿 GetFileTypeStr 的名称：255 的显示名是“目录”，
               配置里的分类名却可能叫“文件夹”。 */
            xjs_engine* eng = xjs_result_GetXjsEngine(r);
            if (!eng) return true;
            for (long long i = 0; i < total; ++i) {
                if ((i & 0x3FF) == 0) {
                    std::lock_guard<std::mutex> lk(g_mu);
                    if (g_stop || gen != g_gen) return false;
                }
                const int fid = xjs_result_GetFileId(r, static_cast<int>(i));
                if (fid < 0) continue;
                const auto code = static_cast<int>(xjs_db_GetFileType(eng, fid));
                if (code <= 0) { ++unclassified; continue; }
                bool hit = false;
                for (auto& row : rows)
                    if (row.type == code) { ++row.count; hit = true; break; }
                if (!hit) ++unclassified;
            }
        } else {
            unclassified = 0;
        }
    }

    std::vector<std::string> selNames;
    TsParseNameArray(selJson, &selNames);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (const auto& v : g_selTypes) {
            bool has = false;
            for (const auto& s : selNames) if (s == v) { has = true; break; }
            if (!has) selNames.push_back(v);
        }
    }

    std::sort(rows.begin(), rows.end(), [](const TsTypeRow& a, const TsTypeRow& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.name < b.name;
    });

    int topN = 30;
    {
        const std::string v = TsCfgField(TsCfgJson(), "类型数上限");
        const int n = v.empty() ? 0 : std::atoi(v.c_str());
        if (n >= 5 && n <= 64) topN = n;
    }
    int show = topN < static_cast<int>(rows.size()) ? topN : static_cast<int>(rows.size());
    if (show >= 64) show = 63;
    long long rest = unclassified;
    for (int i = show; i < static_cast<int>(rows.size()); ++i) rest += rows[i].count;

    auto selected = [&selNames](const std::string& name) {
        for (const auto& s : selNames) if (s == name) return true;
        return false;
    };
    std::string otherTitle = "其他";
    for (const auto& row : rows)
        if (row.name == otherTitle) { otherTitle = "其余"; break; }

    std::string j = "[{\"分组\":\"文件类型\",\"项\":[";
    bool first = true;
    auto item = [&](const std::string& title, long long n, const std::string& key, bool sel,
                    const std::string& category) {
        if (!first) j += ",";
        first = false;
        j += "{\"标识\":\"" + TsJsonEsc(key) + "\"";
        j += ",\"标题\":\"" + TsJsonEsc(title) + "\"";
        j += ",\"徽标\":\"" + TsJsonEsc(TsFmtCount(n)) + "\"";
        /* 分类名交给宿主：用户在 设置-分类与别名 里选的图标由宿主按这个名字解析并画，
           插件不碰图标文件/路径，换图标不用改插件。 */
        if (!category.empty()) j += ",\"图标分类\":\"" + TsJsonEsc(category) + "\"";
        if (sel) j += ",\"选中\":true";
        j += "}";
    };
    for (int i = 0; i < static_cast<int>(rows.size()) && i < show; ++i) {
        const TsTypeRow& row = rows[i];
        item(row.name, row.count, "ts:c:" + row.name, selected(row.name), row.name);
    }
    item(otherTitle, rest, "ts:other", false, std::string());
    j += "]}]";
    *out = j;
    return true;
}

struct TsApplyData { std::string json; };

static int TsApply(void* p) {
    std::unique_ptr<TsApplyData> data(static_cast<TsApplyData*>(p));
    if (g_sideSet && !data->json.empty()) g_sideSet(g_ctx, data->json.c_str());
    return 1;
}

static void TsWorkerLoop() {
    for (;;) {
        xjs_result* r = nullptr;
        unsigned long gen = 0;
        {
            std::unique_lock<std::mutex> lk(g_mu);
            g_cv.wait(lk, [] { return g_stop || g_reqResult != nullptr; });
            if (g_stop) return;
            r = g_reqResult;
            g_reqResult = nullptr;
            gen = g_gen;
        }
        if (!r) continue;
        std::string json;
        const bool built = TsBuildStatsJson(r, gen, &json);
        if (!built) continue;
        if (json.empty()) continue;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            if (g_stop || gen != g_gen) continue;
        }
        auto* data = new TsApplyData;
        data->json.swap(json);
        if (g_uiPost) {
            if (!g_uiPost(g_ctx, TsApply, data, 5000)) delete data;
        } else {
            TsApply(data);
        }
    }
}

/* ==================== 窗口运行态 ==================== */

static std::string TsWindowStateJson(XjsWindowToken window) {
    if (!g_winState) return {};
    int n = g_winState(g_ctx, window, nullptr, 0);
    if (n <= 0) return {};
    std::string j(static_cast<size_t>(n) + 1, '\0');
    n = g_winState(g_ctx, window, &j[0], n);
    if (n < 0) return {};
    j[static_cast<size_t>(n)] = '\0';
    return j;
}

static bool TsJsonBool(const std::string& json, const char* key, bool def) {
    if (json.empty()) return def;
    picojson::value v;
    if (!picojson::parse(v, json).empty() || !v.is<picojson::object>()) return def;
    const picojson::object& o = v.get<picojson::object>();
    auto it = o.find(key);
    if (it == o.end() || !it->second.is<bool>()) return def;
    return it->second.get<bool>();
}

static bool TsSidebarVisible(XjsWindowToken window) {
    return TsJsonBool(TsWindowStateJson(window), "显示侧栏", true);
}

static std::string TsWindowSearchText(XjsWindowToken window) {
    const std::string j = TsWindowStateJson(window);
    if (j.empty()) return {};
    picojson::value v;
    if (!picojson::parse(v, j).empty() || !v.is<picojson::object>()) return {};
    const picojson::object& o = v.get<picojson::object>();
    auto it = o.find("搜索词");
    if (it == o.end() || !it->second.is<std::string>()) return {};
    return it->second.get<std::string>();
}

/* 分类名能否直接拼进 @分类 胶囊：含分隔符/引号/@ = 不响应。 */
static bool TsTypeNameSearchable(const std::string& name) {
    if (name.empty() || name.size() > 200) return false;
    for (unsigned char c : name)
        if (c < 0x21 || c == 0x7f || c == '"' || c == '@' || c == ',' || c == ';' || c == '|')
            return false;
    static const char* const BAD[] = {
        "\xE2\x80\x9C", "\xE2\x80\x9D", "\xEF\xBC\x8C", "\xE3\x80\x81",
        "\xEF\xBC\x9B", "\xE3\x80\x80", nullptr
    };
    for (const char* const* p = BAD; *p; ++p)
        if (name.find(*p) != std::string::npos) return false;
    return true;
}

/* ==================== 导出面 ==================== */

static const XjsPluginInfo s_info = {
    XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo), "type-stats", "1.4.0"
};

extern "C" __declspec(dllexport) const XjsPluginInfo* XJS_PLUGIN_CALL XjsPlugin_GetInfo(void) {
    return &s_info;
}

extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_Init(XjsPluginCtx* ctx,
                                                                    const XjsPluginHost* host) {
    if (!ctx || !host) return XJS_PLUGIN_ERR_ARG;
    g_ctx = ctx;
    g_host = host;
    if (host->size < offsetof(XjsPluginHost, QueryApi) + sizeof(void*)) return XJS_PLUGIN_ERR_FAIL;
    g_sideSet = reinterpret_cast<XjsApiSidebarSet>(host->QueryApi(ctx, XJS_API_SIDEBAR_SET));
    if (!g_sideSet) return XJS_PLUGIN_ERR_FAIL;
    g_cfgGet = reinterpret_cast<XjsApiConfigGet>(host->QueryApi(ctx, XJS_API_CONFIG_GET));
    g_winState = reinterpret_cast<XjsApiWindowState>(host->QueryApi(ctx, XJS_API_WINDOW_STATE));
    g_toggle = reinterpret_cast<XjsApiHostedToggle>(host->QueryApi(ctx, XJS_API_HOSTED_TOGGLE));
    g_uiPost = reinterpret_cast<XjsApiUiPost>(host->QueryApi(ctx, XJS_API_UI_POST));
    if (host->Subscribe(g_ctx, XJS_PLUGIN_EVT_SEARCH_COMPLETE) != XJS_PLUGIN_OK)
        return XJS_PLUGIN_ERR_FAIL;

    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_stop = false;
        g_reqResult = nullptr;
        g_gen = 0;
        g_selTypes.clear();
    }
    g_worker = std::thread(TsWorkerLoop);
    return XJS_PLUGIN_OK;
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx*) {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_stop = true;
        g_reqResult = nullptr;
        ++g_gen;
    }
    g_cv.notify_all();
    if (g_worker.joinable()) g_worker.join();
    g_sideSet = nullptr;
    g_cfgGet = nullptr;
    g_winState = nullptr;
    g_toggle = nullptr;
    g_uiPost = nullptr;
    g_host = nullptr;
    g_ctx = nullptr;
    g_selTypes.clear();
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnEvent(
    XjsPluginCtx*, int eventType, XjsWindowToken window, void* result) {
    if (eventType != XJS_PLUGIN_EVT_SEARCH_COMPLETE || !result) return;
    if (g_host && g_host->Log) g_host->Log(g_ctx, 0, "type-stats: OnEvent");
    if (!TsSidebarVisible(window)) { if (g_host && g_host->Log) g_host->Log(g_ctx, 0, "type-stats: sidebar hidden"); return; }
    if (g_toggle) {
        char buf[4096] = {};
        const int n = g_toggle(g_ctx, window, "分类", nullptr, 4, buf, static_cast<int>(sizeof(buf)));
        if (n >= 0) {
            std::vector<std::string> vals;
            TsParseNameArray(std::string(buf, static_cast<size_t>(n)), &vals);
            std::lock_guard<std::mutex> lk(g_mu);
            g_selTypes = vals;
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_reqResult = static_cast<xjs_result*>(result);
        ++g_gen;
    }
    g_cv.notify_one();
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnCommand(
    XjsPluginCtx*, const char* cmdIdUtf8, XjsWindowToken window,
    const int*, int, int) {
    if (!cmdIdUtf8 || strncmp(cmdIdUtf8, "ts:c:", 5) != 0 || !g_host) return;
    const std::string name = cmdIdUtf8 + 5;
    if (!TsTypeNameSearchable(name)) return;
    if (g_toggle) {
        char buf[4096] = {};
        const int n = g_toggle(g_ctx, window, "分类", name.c_str(), 0, buf, static_cast<int>(sizeof(buf)));
        if (n >= 0) {
            std::vector<std::string> vals;
            TsParseNameArray(std::string(buf, static_cast<size_t>(n)), &vals);
            std::lock_guard<std::mutex> lk(g_mu);
            g_selTypes = vals;
            return;
        }
        return;     /* 认不出的分类名：不挂红字，直接放弃 */
    }
    const std::string cur = TsWindowSearchText(window);
    std::string kw = "@分类:" + name;
    if (!cur.empty()) kw += " " + cur;
    g_host->SearchSetText(g_ctx, window, kw.c_str(), nullptr, 1);
}
