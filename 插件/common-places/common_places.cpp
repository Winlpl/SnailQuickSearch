/*
 * common_places.cpp — 蜗牛快搜 Qt 版插件「常用位置」（跨平台）
 *
 * 与原 Windows 插件同一份语义和存储格式（Storage 键「常用位置」，JSON 数组，中文键）：
 *   左键目录 = hosted.folders 限定搜索；左键文件 = 用系统关联程序打开；
 *   列表右键文件 = 把父目录加进来；侧栏右键 = 打开/上移/下移/移除；拖入文件 = 记一条引用。
 * 跨平台差异只在“打开路径 / 默认位置 / 路径大小写”三处，数据与命令 ID 完全不变。
 */
#include "../公共/xjs_plugin_portable.h"
#include "../公共/picojson.h"
#include "../../核心/xjs_plugin_sdk.h"
#include "xunjieso.h"

#include <QDesktopServices>
#include <QStandardPaths>
#include <QUrl>

#include <string>
#include <vector>
#include <filesystem>
#include <algorithm>
#include <cstring>

namespace fs = std::filesystem;

static XjsPluginCtx* g_ctx = nullptr;
static const XjsPluginHost* g_host = nullptr;
static XjsApiSidebarSet g_sideSet = nullptr;
static XjsApiHostedFolders g_folders = nullptr;

static const int CP_MAX_PLACES = 60;
static const char* const CP_STORE_KEY = "常用位置";

/* ==================== 字符串 / 路径 ==================== */

static std::string CpJsonEsc(const std::string& utf8) {
    static const char* const HEX = "0123456789abcdef";
    std::string out;
    out.reserve(utf8.size() + 8);
    for (size_t i = 0; i < utf8.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        if (c == '"') { out += "\\\""; continue; }
        if (c == '\\') { out += "\\\\"; continue; }
        if (c == '\n') { out += "\\n"; continue; }
        if (c == '\r') { out += "\\r"; continue; }
        if (c == '\t') { out += "\\t"; continue; }
        if (c < 0x20) { out += "\\u00"; out += HEX[(c >> 4) & 0xF]; out += HEX[c & 0xF]; continue; }
        out += static_cast<char>(c);
    }
    return out;
}

#ifdef _WIN32
static std::string CpLowerAscii(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
#endif

static bool CpSamePath(const std::string& a, const std::string& b) {
#ifdef _WIN32
    return CpLowerAscii(a) == CpLowerAscii(b);
#else
    return a == b;
#endif
}

/* 绝对路径去尾分隔符；盘根/根目录保留。Windows 统一反斜杠，POSIX 统一斜杠。 */
static std::string CpNormDir(const std::string& raw) {
    if (raw.empty()) return {};
    std::string p = raw;
#ifdef _WIN32
    for (char& c : p) if (c == '/') c = '\\';
    while (p.size() > 1 && (p.back() == '\\' || p.back() == '/')) {
        if (p.size() == 3 && p[1] == ':') break;
        p.pop_back();
    }
#else
    /* POSIX：反斜杠是合法文件名字符，不能折成 '/'；只裁本机路径分隔符。 */
    while (p.size() > 1 && p.back() == '/') p.pop_back();
#endif
    return p;
}

static bool CpIsDriveRoot(const std::string& p) {
#ifdef _WIN32
    return p.size() == 3 && p[1] == ':' && p[2] == '\\';
#else
    return p == "/";
#endif
}

static std::string CpUtf8Path(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

/* std::filesystem::u8path 在 C++20 已弃用；用 u8string 构造 path，保持 UTF-8 语义。 */
static fs::path CpPath(const std::string& utf8) {
    const std::u8string u(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
    return fs::path(u);
}

static std::string CpParentDir(const std::string& path) {
    const std::string p = CpNormDir(path);
    if (CpIsDriveRoot(p)) return p;
    std::error_code ec;
    fs::path parent = CpPath(p).parent_path();
    if (parent.empty()) return p;
    return CpNormDir(CpUtf8Path(parent));
}

static std::string CpLeafName(const std::string& path) {
    std::error_code ec;
    const fs::path p = CpPath(path);
    std::string leaf = CpUtf8Path(p.filename());
    if (leaf.empty()) {
#ifdef _WIN32
        if (path.size() >= 2 && path[1] == ':') return path.substr(0, 2);
#endif
        return path;
    }
    return leaf;
}

static bool CpExists(const std::string& path) {
    std::error_code ec;
    return fs::exists(CpPath(path), ec);
}

static bool CpIsDir(const std::string& path) {
    std::error_code ec;
    return fs::is_directory(CpPath(path), ec);
}

/* ==================== 数据模型 ==================== */

struct CpPlace {
    long long uid = 0;
    std::string path;
    std::string title;
    std::string icon;
    std::string iconColor;
};

static std::vector<CpPlace> g_places;
static long long g_nextUid = 1;

static const char* const CP_PALETTE[] = {
    "#5aa2ff", "#66bb6a", "#f5c542", "#a855f7",
    "#e8a33d", "#42a5f5", "#e5484d", "#26a69a"
};

static std::string CpFolderColor(const std::string& path) {
    unsigned h = 2166136261u;
    for (unsigned char c : path) h = (h ^ c) * 16777619u;
    return CP_PALETTE[h % (sizeof(CP_PALETTE) / sizeof(CP_PALETTE[0]))];
}

static int CpIndexOfPath(const std::string& path) {
    const std::string p = CpNormDir(path);
    for (size_t i = 0; i < g_places.size(); ++i)
        if (CpSamePath(g_places[i].path, p)) return static_cast<int>(i);
    return -1;
}

static int CpIndexOfUid(long long uid) {
    for (size_t i = 0; i < g_places.size(); ++i)
        if (g_places[i].uid == uid) return static_cast<int>(i);
    return -1;
}

/* ==================== 持久化 ==================== */

static std::string CpPlacesJson() {
    std::string j = "[";
    for (size_t i = 0; i < g_places.size(); ++i) {
        if (i) j += ",";
        j += "{\"ID\":" + std::to_string(g_places[i].uid);
        j += ",\"路径\":\"" + CpJsonEsc(g_places[i].path) + "\"";
        j += ",\"标题\":\"" + CpJsonEsc(g_places[i].title) + "\"";
        j += ",\"图标\":\"" + CpJsonEsc(g_places[i].icon) + "\"";
        j += ",\"图标色\":\"" + CpJsonEsc(g_places[i].iconColor) + "\"}";
    }
    j += "]";
    return j;
}

static std::string CpStr(const picojson::object& o, const char* key) {
    auto it = o.find(key);
    if (it == o.end() || !it->second.is<std::string>()) return {};
    return it->second.get<std::string>();
}

static bool CpParsePlaces(const std::string& json) {
    g_places.clear();
    g_nextUid = 1;
    picojson::value v;
    if (picojson::parse(v, json).empty() && v.is<picojson::array>()) {
        for (const auto& e : v.get<picojson::array>()) {
            if (!e.is<picojson::object>() || static_cast<int>(g_places.size()) >= CP_MAX_PLACES) continue;
            const picojson::object& o = e.get<picojson::object>();
            CpPlace p;
            p.path = CpNormDir(CpStr(o, "路径"));
            if (p.path.empty()) continue;
            auto idit = o.find("ID");
            if (idit != o.end() && idit->second.is<double>())
                p.uid = static_cast<long long>(idit->second.get<double>());
            if (p.uid <= 0 || CpIndexOfUid(p.uid) >= 0) p.uid = g_nextUid++;
            else if (p.uid >= g_nextUid) g_nextUid = p.uid + 1;
            p.title = CpStr(o, "标题");
            if (p.title.empty()) p.title = CpLeafName(p.path);
            p.icon = CpStr(o, "图标");
            if (p.icon.empty()) p.icon = CpIsDir(p.path) ? "📁" : "📄";
            p.iconColor = CpStr(o, "图标色");
            if (p.iconColor.empty()) p.iconColor = CpFolderColor(p.path);
            g_places.push_back(p);
        }
        return true;
    }
    return json.empty();       /* 空文件 = 用户清空 */
}

static bool CpStorageRead(std::string* out) {
    if (!g_host || !g_host->StorageGet) return false;
    const int n = g_host->StorageGet(g_ctx, CP_STORE_KEY, nullptr, 0);
    if (n <= 0) return false;
    out->assign(static_cast<size_t>(n), '\0');
    const int w = g_host->StorageGet(g_ctx, CP_STORE_KEY, &(*out)[0], n);
    if (w < 0) { out->clear(); return false; }
    out->resize(static_cast<size_t>(w));
    return true;
}

static void CpStorageWrite(const std::string& data) {
    if (!g_host || !g_host->StorageSet) return;
    g_host->StorageSet(g_ctx, CP_STORE_KEY, data.data(), static_cast<int>(data.size()));
}

static void CpSavePlaces() { CpStorageWrite(CpPlacesJson()); }

/* 首次运行：桌面 / 下载 / 收藏夹；找不到的跳过。QStandardPaths 在 Windows/Linux
   都按各自平台的标准位置解析（含 Windows 已重定向的桌面/下载），不再读 HOME 猜路径。 */
static void CpSeedDefaults() {
    auto loc = [](QStandardPaths::StandardLocation kind) {
        return QStandardPaths::writableLocation(kind).toUtf8().toStdString();
    };
    struct Seed { std::string path; const char* title; const char* icon; const char* color; };
    std::vector<Seed> seeds;
    const std::string home = loc(QStandardPaths::HomeLocation);
    seeds.push_back({loc(QStandardPaths::DesktopLocation), "桌面", "🖥", "#42a5f5"});
    seeds.push_back({loc(QStandardPaths::DownloadLocation), "下载", "⬇", "#66bb6a"});
    /* QStandardPaths 没有 FavoritesLocation；按跨平台家目录拼 Favorites，
       Windows 的收藏夹在 %USERPROFILE%\Favorites，Linux 不存在时自动跳过。 */
    seeds.push_back({home + "/Favorites", "收藏夹", "★", "#f5c542"});
    for (const Seed& s : seeds) {
        const std::string p = CpNormDir(s.path);
        if (!CpExists(p) || !CpIsDir(p) || CpIndexOfPath(p) >= 0) continue;
        CpPlace e;
        e.uid = g_nextUid++;
        e.path = p;
        e.title = s.title;
        e.icon = s.icon;
        e.iconColor = s.color;
        g_places.push_back(e);
    }
}

/* ==================== 侧栏 ==================== */

static void CpPushSidebar() {
    if (!g_sideSet) return;
    std::string j = "[{\"标识\":\"places\",\"分组\":\"常用位置\",\"项\":[";
    for (size_t i = 0; i < g_places.size(); ++i) {
        if (i) j += ",";
        j += "{\"标识\":\"cp:go:" + std::to_string(g_places[i].uid) + "\"";
        j += ",\"标题\":\"" + CpJsonEsc(g_places[i].title) + "\"";
        j += ",\"图标\":\"" + CpJsonEsc(g_places[i].icon) + "\"";
        j += ",\"图标色\":\"" + CpJsonEsc(g_places[i].iconColor) + "\"";
        j += ",\"图标路径\":\"" + CpJsonEsc(g_places[i].path) + "\"";
        j += "}";
    }
    if (!g_places.empty()) j += ",";
    j += "{\"标识\":\"cp:add\",\"标题\":\"添加常用位置…\",\"图标\":\"＋\",\"图标色\":\"#5aa2ff\"}";
    j += "]}]";
    g_sideSet(g_ctx, j.c_str());
}

static void CpToast(XjsWindowToken window, const std::string& text, int type) {
    if (g_host && g_host->Toast) g_host->Toast(g_ctx, window, text.c_str(), type);
}

/* ==================== 打开 / 增删 ==================== */

static void CpShellOpen(const std::string& path) {
    QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromUtf8(path.c_str())));
}

static void CpOpenPlace(int idx) {
    if (idx < 0 || idx >= static_cast<int>(g_places.size())) return;
    const std::string& p = g_places[idx].path;
    if (!CpExists(p)) return;
    if (CpIsDir(p)) { CpShellOpen(p); return; }
    CpShellOpen(CpParentDir(p));
}

enum CpReject { CP_OK = 0, CP_DUP, CP_GONE, CP_FULL };

static CpReject CpTake(const std::string& raw) {
    const std::string p = CpNormDir(raw);
    if (p.empty() || !CpExists(p)) return CP_GONE;
    if (CpIndexOfPath(p) >= 0) return CP_DUP;
    if (static_cast<int>(g_places.size()) >= CP_MAX_PLACES) return CP_FULL;
    const bool dir = CpIsDir(p);
    CpPlace e;
    e.uid = g_nextUid++;
    e.path = p;
    e.title = CpLeafName(p);
    if (e.title.empty()) e.title = p;
    if (CpIsDriveRoot(p)) {
        e.title = p;
        e.icon = "💿";
    } else {
        e.icon = dir ? "📁" : "📄";
    }
    e.iconColor = CpIsDriveRoot(p) ? "#1565c0" : CpFolderColor(p);
    g_places.push_back(e);
    return CP_OK;
}

static void CpAddPaths(const std::vector<std::string>& paths, XjsWindowToken window) {
    int added = 0, dup = 0, gone = 0;
    bool full = false;
    std::string lastName;
    for (const auto& p : paths) {
        const CpReject r = CpTake(p);
        if (r == CP_OK) { ++added; lastName = g_places.back().title; continue; }
        if (r == CP_DUP) ++dup;
        else if (r == CP_GONE) ++gone;
        else { full = true; break; }
    }
    if (added) { CpSavePlaces(); CpPushSidebar(); }
    std::vector<std::string> parts;
    if (added == 1) parts.push_back("已添加「" + lastName + "」");
    else if (added > 1) parts.push_back("已添加 " + std::to_string(added) + " 项");
    if (dup) parts.push_back(std::to_string(dup) + " 项已经在清单里");
    if (gone) parts.push_back(std::to_string(gone) + " 项已经不存在了");
    if (full) parts.push_back("清单最多 " + std::to_string(CP_MAX_PLACES) + " 项, 先移除几项再加");
    if (parts.empty()) parts.push_back("没有可添加的项");
    std::string msg;
    for (size_t i = 0; i < parts.size(); ++i) { if (i) msg += "，"; msg += parts[i]; }
    CpToast(window, msg, added ? XJS_PLUGIN_TOAST_SUCCESS : XJS_PLUGIN_TOAST_INFO);
}

static void CpAddFromFileIds(const int* fileIds, int count, XjsWindowToken window) {
    if (!fileIds || count <= 0) return;
    xjs_engine* eng = xjs_GetDefaultEngine();
    if (!eng) return;
    std::vector<std::string> dirs;
    for (int i = 0; i < count; ++i) {
        if (fileIds[i] < 0) continue;
        const char* p8 = xjs_db_GetPath(eng, fileIds[i]);
        if (!p8 || !*p8) continue;
        const std::string p = CpNormDir(p8);
        const std::string dir = xjs_db_IsDir(eng, fileIds[i]) ? p : CpParentDir(p);
        if (!dir.empty()) dirs.push_back(dir);
    }
    if (!dirs.empty()) CpAddPaths(dirs, window);
}

static void CpPickFolder(XjsWindowToken window) {
    if (!g_host || !g_host->DialogJson) return;
    char buf[4096] = {};
    const char* opts = "{\"title\":\"选择要加进常用位置的文件夹\"}";
    const int n = g_host->DialogJson(g_ctx, "folder", opts, buf, static_cast<int>(sizeof(buf)));
    if (n <= 0) return;
    picojson::value v;
    if (!picojson::parse(v, std::string(buf, static_cast<size_t>(n))).empty() ||
        !v.is<picojson::object>()) return;
    const picojson::object& o = v.get<picojson::object>();
    const std::string path = CpStr(o, "path");
    if (path.empty()) return;
    CpAddPaths({CpNormDir(path)}, window);
}

static void CpGoPlace(int idx, XjsWindowToken window) {
    if (idx < 0 || idx >= static_cast<int>(g_places.size())) return;
    const std::string& p = g_places[idx].path;
    if (!CpExists(p)) {
        CpToast(window, "「" + g_places[idx].title + "」已经不在了, 右键可以移除它",
                XJS_PLUGIN_TOAST_WARN);
        return;
    }
    if (!CpIsDir(p)) { CpShellOpen(p); return; }
    if (!g_folders) {
        CpToast(window, "当前版本不支持从侧栏限定搜索范围", XJS_PLUGIN_TOAST_WARN);
        return;
    }
    const std::string j = "[\"" + CpJsonEsc(p) + "\"]";
    const int r = g_folders(g_ctx, window, j.c_str());
    if (r == XJS_PLUGIN_ERR_NOTFOUND)
        CpToast(window, "「" + g_places[idx].title + "」已经不在了, 右键可以移除它",
                XJS_PLUGIN_TOAST_WARN);
}

static void CpMovePlace(int idx, int delta, XjsWindowToken window) {
    const int to = idx + delta;
    if (idx < 0 || idx >= static_cast<int>(g_places.size()) || to < 0 ||
        to >= static_cast<int>(g_places.size())) return;
    std::swap(g_places[idx], g_places[to]);
    CpSavePlaces();
    CpPushSidebar();
    CpToast(window, "「" + g_places[to].title + "」已" + (delta < 0 ? "上移" : "下移"),
            XJS_PLUGIN_TOAST_INFO);
}

static void CpRemovePlace(int idx, XjsWindowToken window) {
    if (idx < 0 || idx >= static_cast<int>(g_places.size())) return;
    const std::string title = g_places[idx].title;
    g_places.erase(g_places.begin() + idx);
    CpSavePlaces();
    CpPushSidebar();
    CpToast(window, "已从常用位置移除「" + title + "」", XJS_PLUGIN_TOAST_INFO);
}

/* ==================== 命令解析 ==================== */

static bool CpParseCommand(const char* cmd, const char* verb, long long* out) {
    if (!cmd) return false;
    const std::string pre = std::string("cp:") + verb + ":";
    if (strncmp(cmd, pre.c_str(), pre.size()) != 0) return false;
    const char* n = cmd + pre.size();
    if (!*n) return false;
    long long v = 0;
    for (const char* p = n; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10 + (*p - '0');
        if (v > 1000000000LL) return false;
    }
    *out = v;
    return true;
}

/* ==================== 导出面 ==================== */

static const XjsPluginInfo s_info = {
    XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo), "common-places", "1.1.1"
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
    g_folders = reinterpret_cast<XjsApiHostedFolders>(host->QueryApi(ctx, XJS_API_HOSTED_FOLDERS));

    std::string stored;
    const bool have = CpStorageRead(&stored);
    if (!have || !CpParsePlaces(stored)) {
        CpSeedDefaults();
        CpSavePlaces();
    }
    CpPushSidebar();
    return XJS_PLUGIN_OK;
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx*) {
    g_sideSet = nullptr;
    g_folders = nullptr;
    g_host = nullptr;
    g_ctx = nullptr;
    g_places.clear();
}

extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_BuildMenu(
    XjsPluginCtx*, const char* kindUtf8, XjsWindowToken, const int*, int,
    const char* inputUtf8, char* buf, int cap) {
    if (!kindUtf8 || strcmp(kindUtf8, "sidebar") != 0 || !inputUtf8) return 0;
    long long uid = 0;
    if (!CpParseCommand(inputUtf8, "go", &uid)) return 0;
    const int idx = CpIndexOfUid(uid);
    if (idx < 0) return 0;
    const bool isDir = CpExists(g_places[idx].path) && CpIsDir(g_places[idx].path);
    const std::string id = std::to_string(uid);
    std::string j = "[";
    j += "{\"标识\":\"cp:open:" + id + "\",\"文字\":\"" +
         std::string(isDir ? "在文件管理器中打开" : "打开所在文件夹") + "\",\"顺序\":10}";
    if (idx > 0) j += ",{\"标识\":\"cp:up:" + id + "\",\"文字\":\"上移\",\"顺序\":20}";
    if (idx + 1 < static_cast<int>(g_places.size()))
        j += ",{\"标识\":\"cp:down:" + id + "\",\"文字\":\"下移\",\"顺序\":30}";
    j += ",{\"标识\":\"cp:del:" + id + "\",\"文字\":\"从常用位置移除\",\"顺序\":40}]";
    if (!buf || cap <= 0) return static_cast<int>(j.size());
    if (static_cast<int>(j.size()) + 1 > cap) return XJS_PLUGIN_ERR_OVERFLOW;
    memcpy(buf, j.data(), j.size());
    buf[j.size()] = 0;
    return static_cast<int>(j.size());
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnCommand(
    XjsPluginCtx*, const char* cmdIdUtf8, XjsWindowToken window,
    const int* fileIds, int count, int) {
    if (!cmdIdUtf8) return;
    if (g_host && g_host->Log) g_host->Log(g_ctx, 0, (std::string("common-places: cmd=") + cmdIdUtf8).c_str());
    if (strcmp(cmdIdUtf8, "cp:add") == 0) { CpPickFolder(window); return; }
    if (strcmp(cmdIdUtf8, "cp:add-here") == 0) { CpAddFromFileIds(fileIds, count, window); return; }
    long long uid = 0;
    if (CpParseCommand(cmdIdUtf8, "go", &uid))   { CpGoPlace(CpIndexOfUid(uid), window); return; }
    if (CpParseCommand(cmdIdUtf8, "open", &uid)) { CpOpenPlace(CpIndexOfUid(uid)); return; }
    if (CpParseCommand(cmdIdUtf8, "up", &uid))   { CpMovePlace(CpIndexOfUid(uid), -1, window); return; }
    if (CpParseCommand(cmdIdUtf8, "down", &uid)) { CpMovePlace(CpIndexOfUid(uid), 1, window); return; }
    if (CpParseCommand(cmdIdUtf8, "del", &uid))  { CpRemovePlace(CpIndexOfUid(uid), window); return; }
}

/* payload = {"文件":["..."],"文本":"...","标签":{...}}；只吃「文件」，其余给一句去处。 */
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnDrop(
    XjsPluginCtx*, const char* kindUtf8, XjsWindowToken window,
    const char*, const char* payloadJsonUtf8) {
    if (!kindUtf8 || strcmp(kindUtf8, "sidebar") != 0 || !payloadJsonUtf8) return;
    picojson::value v;
    if (!picojson::parse(v, std::string(payloadJsonUtf8)).empty() || !v.is<picojson::object>()) return;
    const picojson::object& o = v.get<picojson::object>();
    std::vector<std::string> paths;
    auto it = o.find("文件");
    if (it != o.end() && it->second.is<picojson::array>()) {
        for (const auto& e : it->second.get<picojson::array>())
            if (e.is<std::string>()) paths.push_back(e.get<std::string>());
    }
    if (!paths.empty()) { CpAddPaths(paths, window); return; }
    if (!CpStr(o, "文本").empty())
        CpToast(window, "常用位置收的是文件与文件夹, 不收文字", XJS_PLUGIN_TOAST_INFO);
}
