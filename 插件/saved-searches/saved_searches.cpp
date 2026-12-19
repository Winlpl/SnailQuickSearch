/*
 * saved_searches.cpp — SnailQuickSearch 插件「保存的搜索」
 * 形态 = manifest.json + 本 DLL (type "library", 无自建界面): 侧栏分组推送 + 自绘输入框。
 *
 * 做什么:
 *   在侧栏维护一份"查询书签": 每条 = 名字 + 一条完整查询文本 (`@分类:文件夹 @路径:D:\x 报告`),
 *   点一下 = 把那条查询原样塞回搜索框并执行 (胶囊链会自动重建 —— 宿主切段判定认得 `@前缀:`)。
 *   三处入口:
 *     ① 侧栏最下面「保存当前搜索…」 = 把当前窗口**整条查询链**存成一条 (hosted.chain 取文本,
 *        比 window.state 的"搜索词"完整 —— 那个只有框内文字, 不含胶囊);
 *     ② 右键条目 = 应用 / 覆盖为当前 / 重命名 / 上移 / 下移 / 删除;
 *     ③ 侧栏条目左键 = 应用。
 *
 * 持久化: 宿主 StorageGet/StorageSet (plugins\saved-searches\data\保存的搜索), 一份 JSON 数组。
 * 线程: 全程 UI 线程。改名走宿主 ui.input (同步输入对话框), 不借搜索框。
 */
#include "../公共/xjs_plugin_portable.h"
#include <string>
#include <vector>
#include <cstring>

#include "../../核心/xjs_plugin_sdk.h"
#include "xunjieso.h"
#include "../公共/picojson.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "xunjieso.lib")

/* ==================== 基础工具 ==================== */

static XjsPluginCtx*  g_ctx  = NULL;
static const XjsPluginHost* g_host = NULL;
static XjsApiSidebarSet  g_sideSet = NULL;
static XjsApiHostedChain g_chain = NULL;
static XjsApiUiInput     g_input = NULL;   /* 缺 = 旧宿主, 改名为"按查询重算" */

static std::string SsUtf8(const std::wstring& w) {
    std::string s;
    if (w.empty()) return s;
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    if (n > 0) { s.resize((size_t)n); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL); }
    return s;
}

static std::wstring SsUtf16(const char* s) {
    std::wstring w;
    if (!s || !*s) return w;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n > 1) { w.resize((size_t)n - 1); MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n); }
    return w;
}

static std::string SsJsonEsc(const std::string& utf8) {
    static const char* const HEX = "0123456789abcdef";
    std::string out;
    out.reserve(utf8.size() + 8);
    for (size_t i = 0; i < utf8.size(); i++) {
        unsigned char c = (unsigned char)utf8[i];
        if (c == '"') { out += "\\\""; continue; }
        if (c == '\\') { out += "\\\\"; continue; }
        if (c == '\n') { out += "\\n"; continue; }
        if (c == '\r') { out += "\\r"; continue; }
        if (c == '\t') { out += "\\t"; continue; }
        if (c < 0x20) { out += "\\u00"; out += HEX[(c >> 4) & 0xF]; out += HEX[c & 0xF]; continue; }
        out += (char)c;
    }
    return out;
}

static std::wstring SsTrim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) a++;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) b--;
    return s.substr(a, b - a);
}

/* ==================== 数据模型 ==================== */

struct SsItem {
    long long uid = 0;         /* 稳定 id (菜单/命令按它寻址, 增删换序不漂) */
    std::wstring name;         /* 侧栏显示名 */
    std::wstring query;        /* 完整查询文本 (塞回 SearchSetText 即重建整链) */
};

static std::vector<SsItem> g_items;
static long long g_nextUid = 1;

static const int SS_MAX_ITEMS = 60;
static const wchar_t* const SS_STORE_KEY = L"保存的搜索";

static std::wstring SsMakeName(const std::wstring& query) {
    /* 默认名 = 查询文本前 24 个字符 (去首尾空白); 太短就补一句"未命名" */
    std::wstring t = SsTrim(query);
    if (t.empty()) return L"未命名";
    std::wstring one;
    for (wchar_t c : t) {
        if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
        one += c;
        if (one.size() >= 24) { one += L"…"; break; }
    }
    return one;
}

/* 两条查询是不是同一条 (去空白后比; 用来去重) */
static bool SsSameQuery(const std::wstring& a, const std::wstring& b) {
    return SsTrim(a) == SsTrim(b);
}

static int SsIndexOfUid(long long uid) {
    for (int i = 0; i < (int)g_items.size(); i++)
        if (g_items[i].uid == uid) return i;
    return -1;
}

/* ==================== 持久化 ==================== */

static bool SsStorageRead(const wchar_t* key, std::string* out) {
    if (!g_host || !g_host->StorageGet) return false;
    const std::string k = SsUtf8(key);
    int n = g_host->StorageGet(g_ctx, k.c_str(), NULL, 0);
    if (n <= 0) return false;
    out->assign((size_t)n, '\0');
    int w = g_host->StorageGet(g_ctx, k.c_str(), &(*out)[0], n);
    if (w < 0) { out->clear(); return false; }
    out->resize((size_t)w);
    return true;
}

static void SsStorageWrite(const wchar_t* key, const std::string& data) {
    if (!g_host || !g_host->StorageSet) return;
    const std::string k = SsUtf8(key);
    g_host->StorageSet(g_ctx, k.c_str(), data.data(), (int)data.size());
}

static std::string SsItemsJson() {
    std::string j = "[";
    for (size_t i = 0; i < g_items.size(); i++) {
        if (i) j += ",";
        j += "{\"ID\":" + std::to_string(g_items[i].uid);
        j += ",\"名字\":\"" + SsJsonEsc(SsUtf8(g_items[i].name)) + "\"";
        j += ",\"查询\":\"" + SsJsonEsc(SsUtf8(g_items[i].query)) + "\"}";
    }
    j += "]";
    return j;
}

static void SsSave() { SsStorageWrite(SS_STORE_KEY, SsItemsJson()); }

static std::wstring SsStr(const picojson::object& o, const char* key) {
    auto it = o.find(key);
    if (it == o.end() || !it->second.is<std::string>()) return std::wstring();
    return SsUtf16(it->second.get<std::string>().c_str());
}

/* 合法 JSON 数组 = 真 (空数组 = 用户存的全删了, 保留空清单) */
static bool SsParse(const std::string& json) {
    g_items.clear();
    g_nextUid = 1;
    picojson::value v;
    if (picojson::parse(v, json).empty() && v.is<picojson::array>()) {
        for (auto& e : v.get<picojson::array>()) {
            if (!e.is<picojson::object>() || (int)g_items.size() >= SS_MAX_ITEMS) continue;
            const picojson::object& o = e.get<picojson::object>();
            SsItem it;
            it.query = SsStr(o, "查询");
            if (it.query.empty()) continue;
            it.name = SsStr(o, "名字");
            if (it.name.empty()) it.name = SsMakeName(it.query);
            auto idit = o.find("ID");
            if (idit != o.end() && idit->second.is<double>()) it.uid = (long long)idit->second.get<double>();
            if (it.uid <= 0 || SsIndexOfUid(it.uid) >= 0) it.uid = g_nextUid++;
            else if (it.uid >= g_nextUid) g_nextUid = it.uid + 1;
            g_items.push_back(it);
        }
        return true;
    }
    if (json.empty()) return true;
    return false;
}

/* ==================== 侧栏推送 ==================== */

static void SsPush() {
    if (!g_sideSet) return;
    std::string j = "[{\"标识\":\"saved\",\"分组\":\"保存的搜索\",\"项\":[";
    for (int i = 0; i < (int)g_items.size(); i++) {
        if (i) j += ",";
        j += "{\"标识\":\"ss:go:" + std::to_string(g_items[i].uid) + "\"";
        j += ",\"标题\":\"" + SsJsonEsc(SsUtf8(g_items[i].name)) + "\"";
        j += ",\"图标\":\"🔖\",\"图标色\":\"#5aa2ff\"";
        j += "}";
    }
    if (!g_items.empty()) j += ",";
    j += "{\"标识\":\"ss:save\",\"标题\":\"保存当前搜索…\",\"图标\":\"＋\",\"图标色\":\"#66bb6a\"}";
    j += "]}]";
    g_sideSet(g_ctx, j.c_str());
}

static void SsToast(XjsWindowToken window, const std::wstring& text, int type) {
    if (g_host && g_host->Toast) g_host->Toast(g_ctx, window, SsUtf8(text).c_str(), type);
}

/* 取当前窗口整条查询链 (含胶囊); 拿不到 = 空 */
static std::wstring SsQueryOf(XjsWindowToken window) {
    if (!g_chain) return std::wstring();
    int n = g_chain(g_ctx, window, NULL, 0);
    if (n <= 0) return std::wstring();
    std::string j((size_t)n + 1, '\0');
    n = g_chain(g_ctx, window, &j[0], n);
    if (n < 0) return std::wstring();
    j[(size_t)n] = '\0';
    picojson::value v;
    if (!picojson::parse(v, j).empty() || !v.is<picojson::object>()) return std::wstring();
    const picojson::object& o = v.get<picojson::object>();
    auto it = o.find("文本");
    if (it == o.end() || !it->second.is<std::string>()) return std::wstring();
    return SsUtf16(it->second.get<std::string>().c_str());
}

/* ==================== 增删改 ==================== */

static void SsAddOrRefresh(const std::wstring& query, XjsWindowToken window) {
    const std::wstring q = SsTrim(query);
    if (q.empty()) { SsToast(window, L"搜索框是空的, 没什么可保存", XJS_PLUGIN_TOAST_INFO); return; }
    for (int i = 0; i < (int)g_items.size(); i++) {
        if (!SsSameQuery(g_items[i].query, q)) continue;
        /* 同一条查询已存过 = 把它挪到最前面 (最近用的在前面), 不重复存 */
        const std::wstring nm = g_items[i].name;
        SsItem one = g_items[i];
        g_items.erase(g_items.begin() + i);
        g_items.insert(g_items.begin(), one);
        SsSave();
        SsPush();
        SsToast(window, L"「" + nm + L"」已经在保存的搜索里了", XJS_PLUGIN_TOAST_INFO);
        return;
    }
    if ((int)g_items.size() >= SS_MAX_ITEMS) {
        SsToast(window, L"保存的搜索最多 " + std::to_wstring(SS_MAX_ITEMS) + L" 条, 先删几条",
                XJS_PLUGIN_TOAST_WARN);
        return;
    }
    SsItem it;
    it.uid = g_nextUid++;
    it.query = q;
    it.name = SsMakeName(q);
    g_items.push_back(it);
    SsSave();
    SsPush();
    SsToast(window, L"已保存「" + it.name + L"」", XJS_PLUGIN_TOAST_SUCCESS);
}

static void SsApply(int idx, XjsWindowToken window) {
    if (idx < 0 || idx >= (int)g_items.size() || !g_host) return;
    g_host->SearchSetText(g_ctx, window, SsUtf8(g_items[idx].query).c_str(), NULL, 1);
}

static void SsRemove(int idx, XjsWindowToken window) {
    if (idx < 0 || idx >= (int)g_items.size()) return;
    const std::wstring nm = g_items[idx].name;
    g_items.erase(g_items.begin() + idx);
    SsSave();
    SsPush();
    SsToast(window, L"已删除「" + nm + L"」", XJS_PLUGIN_TOAST_INFO);
}

static void SsMove(int idx, int delta, XjsWindowToken window) {
    const int to = idx + delta;
    if (idx < 0 || idx >= (int)g_items.size() || to < 0 || to >= (int)g_items.size()) return;
    std::swap(g_items[idx], g_items[to]);
    SsSave();
    SsPush();
    SsToast(window, L"「" + g_items[to].name + L"」已" + (delta < 0 ? L"上移" : L"下移"),
            XJS_PLUGIN_TOAST_INFO);
}

/* 覆盖为当前搜索 */
static void SsOverwrite(int idx, XjsWindowToken window) {
    if (idx < 0 || idx >= (int)g_items.size()) return;
    const std::wstring q = SsTrim(SsQueryOf(window));
    if (q.empty()) { SsToast(window, L"搜索框是空的, 没什么可覆盖", XJS_PLUGIN_TOAST_INFO); return; }
    g_items[idx].query = q;
    SsSave();
    SsPush();
    SsToast(window, L"已用当前搜索更新「" + g_items[idx].name + L"」", XJS_PLUGIN_TOAST_SUCCESS);
}

/* 重命名: 走宿主 ui.input 同步输入框; 旧宿主 (没有该 API) 回落"名字按查询前 24 字重算" */
static void SsRename(int idx, XjsWindowToken window) {
    if (idx < 0 || idx >= (int)g_items.size()) return;
    if (!g_input) {
        g_items[idx].name = SsMakeName(g_items[idx].query);
        SsSave();
        SsPush();
        SsToast(window, L"名字已按查询重算: 「" + g_items[idx].name + L"」", XJS_PLUGIN_TOAST_INFO);
        return;
    }
    const long long uid = g_items[idx].uid;   /* 同步输入框期间消息泵在跑, 列表可能被增删/换序:
                                                  返回后按 uid 重新定位 (口径同命令寻址, 旧下标会改到别一条) */
    char buf[2048];
    /* 同步对话框: 返回时用户已经点完了 (取消 = 0, 不动原名字) */
    int r = g_input(g_ctx, window, SsUtf8(L"重命名保存的搜索").c_str(),
                    SsUtf8(g_items[idx].query).c_str(),
                    SsUtf8(g_items[idx].name).c_str(), SsUtf8(L"给这条搜索起个名字").c_str(),
                    buf, (int)sizeof(buf));
    if (r != 1) return;
    idx = SsIndexOfUid(uid);
    if (idx < 0) { SsToast(window, L"这条在改名期间被删掉了", XJS_PLUGIN_TOAST_WARN); return; }
    const std::wstring nm = SsTrim(SsUtf16(buf));
    if (nm.empty()) { SsToast(window, L"名字不能为空", XJS_PLUGIN_TOAST_WARN); return; }
    g_items[idx].name = nm;
    SsSave();
    SsPush();
    SsToast(window, L"已改名为「" + nm + L"」", XJS_PLUGIN_TOAST_SUCCESS);
}

/* "ss:<动词>:<uid>" */
static bool SsParseCmd(const char* cmd, const char* verb, long long* out) {
    if (!cmd) return false;
    const std::string pre = std::string("ss:") + verb + ":";
    if (strncmp(cmd, pre.c_str(), pre.size()) != 0) return false;
    const char* n = cmd + pre.size();
    if (!*n) return false;
    long long v = 0;
    for (const char* p = n; *p; p++) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10 + (*p - '0');
        if (v > 1000000000LL) return false;
    }
    *out = v;
    return true;
}

/* ==================== 导出面 ==================== */

static const XjsPluginInfo s_info = {
    XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo), "saved-searches", "1.0.0"
};

extern "C" __declspec(dllexport) const XjsPluginInfo* XJS_PLUGIN_CALL XjsPlugin_GetInfo(void) {
    return &s_info;
}

extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_Init(XjsPluginCtx* ctx, const XjsPluginHost* host) {
    if (!ctx || !host) return XJS_PLUGIN_ERR_ARG;
    g_ctx = ctx;
    g_host = host;
    if (host->size < offsetof(XjsPluginHost, QueryApi) + sizeof(void*)) return XJS_PLUGIN_ERR_FAIL;
    g_sideSet = (XjsApiSidebarSet)host->QueryApi(ctx, XJS_API_SIDEBAR_SET);
    if (!g_sideSet) return XJS_PLUGIN_ERR_FAIL;
    g_chain = (XjsApiHostedChain)host->QueryApi(ctx, XJS_API_HOSTED_CHAIN);
    if (!g_chain) return XJS_PLUGIN_ERR_FAIL;        /* 取不到整条链 = 保存下来的会缺胶囊, 宁可不做 */
    g_input = (XjsApiUiInput)host->QueryApi(ctx, XJS_API_UI_INPUT);   /* 可缺: 改名回落自动名 */

    std::string stored;
    if (SsStorageRead(SS_STORE_KEY, &stored)) SsParse(stored);
    SsPush();
    return XJS_PLUGIN_OK;
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx* ctx) {
    (void)ctx;
    g_sideSet = NULL;
    g_chain = NULL;
    g_input = NULL;
    g_host = NULL;
    g_ctx = NULL;
}

/* 侧栏项右键: 应用 / 覆盖为当前 / 重算名字 / 上移 / 下移 / 删除 */
extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_BuildMenu(XjsPluginCtx*, const char* kindUtf8,
                                                                        XjsWindowToken, const int*, int,
                                                                        const char* inputUtf8,
                                                                        char* buf, int cap) {
    if (!kindUtf8 || strcmp(kindUtf8, "sidebar") != 0 || !inputUtf8) return 0;
    long long uid = 0;
    if (!SsParseCmd(inputUtf8, "go", &uid)) return 0;
    const int idx = SsIndexOfUid(uid);
    if (idx < 0) return 0;
    const std::string id = std::to_string(uid);
    std::string j = "[";
    j += "{\"标识\":\"ss:go:" + id + "\",\"文字\":\"应用这条搜索\",\"顺序\":10}";
    j += ",{\"标识\":\"ss:over:" + id + "\",\"文字\":\"用当前搜索覆盖\",\"顺序\":20}";
    j += ",{\"标识\":\"ss:ren:" + id + "\",\"文字\":\"重命名…\",\"顺序\":30}";
    if (idx > 0) j += ",{\"标识\":\"ss:up:" + id + "\",\"文字\":\"上移\",\"顺序\":40}";
    if (idx + 1 < (int)g_items.size()) j += ",{\"标识\":\"ss:down:" + id + "\",\"文字\":\"下移\",\"顺序\":50}";
    j += ",{\"标识\":\"ss:del:" + id + "\",\"文字\":\"删除\",\"顺序\":60}";
    j += "]";
    if (!buf || cap <= 0) return (int)j.size();
    if ((int)j.size() + 1 > cap) return XJS_PLUGIN_ERR_OVERFLOW;
    memcpy(buf, j.data(), j.size());
    buf[j.size()] = 0;
    return (int)j.size();
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnCommand(XjsPluginCtx*, const char* cmdIdUtf8,
                                                                          XjsWindowToken window,
                                                                          const int* fileIds, int count, int kind) {
    (void)fileIds; (void)count; (void)kind;
    if (!cmdIdUtf8) return;
    if (strcmp(cmdIdUtf8, "ss:save") == 0) {
        SsAddOrRefresh(SsQueryOf(window), window);
        return;
    }
    long long uid = 0;
    if (SsParseCmd(cmdIdUtf8, "go", &uid))   { SsApply(SsIndexOfUid(uid), window); return; }
    if (SsParseCmd(cmdIdUtf8, "over", &uid)) { SsOverwrite(SsIndexOfUid(uid), window); return; }
    if (SsParseCmd(cmdIdUtf8, "ren", &uid))  { SsRename(SsIndexOfUid(uid), window); return; }
    if (SsParseCmd(cmdIdUtf8, "up", &uid))   { SsMove(SsIndexOfUid(uid), -1, window); return; }
    if (SsParseCmd(cmdIdUtf8, "down", &uid)) { SsMove(SsIndexOfUid(uid), 1, window); return; }
    if (SsParseCmd(cmdIdUtf8, "del", &uid))  { SsRemove(SsIndexOfUid(uid), window); return; }
}
