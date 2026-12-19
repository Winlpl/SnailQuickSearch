/*
 * volumes.cpp — 蜗牛快搜 Qt 版插件「磁盘卷」（跨平台）
 * 形态 = manifest.json + library：侧栏分组推送。
 *
 * 盘表来自引擎 xjs_db_GetDrivesJson：Windows 为 A:..Z:，POSIX 为文件系统根 "/"。
 * 容量/卷标：QStorageInfo（QtCore 跨平台，Windows/Linux 同一套代码）；
 * 打开：QDesktopServices（QtGui 跨平台）。
 * 点击 = 经 hosted.folders 限定到该盘/根（链上其它条件全保留）；右键 = 打开 / 刷新。
 * 刷新时机：Init、搜索完成、右键「刷新容量」；变化才推，避免定时整窗重绘。
 * 线程：全程 UI 线程。
 */
#include "../公共/xjs_plugin_portable.h"
#include "../../核心/xjs_plugin_sdk.h"
#include "xunjieso.h"

#include <QFileInfo>
#include <QDesktopServices>
#include <QStorageInfo>
#include <QUrl>

#include <string>
#include <vector>
#include <cstring>
#include <cstdlib>

static XjsPluginCtx* g_ctx = nullptr;
static const XjsPluginHost* g_host = nullptr;
static XjsApiSidebarSet g_sideSet = nullptr;
static XjsApiHostedFolders g_folders = nullptr;

static std::string VolJsonEsc(const std::string& utf8) {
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

struct VolDrive {
    std::string path;          /* "C:\\" 或 "/" */
    std::string title;         /* "C: 系统" / "/ 根文件系统" */
    int type = 3;              /* 2 可移动 3 固定 4 网络 5 光驱 6 RAM */
    int usedPercent = -1;
    bool sameAs(const VolDrive& o) const {
        return path == o.path && title == o.title && type == o.type && usedPercent == o.usedPercent;
    }
};

static std::string VolTypeName(int type) {
    switch (type) {
        case 2: return "可移动磁盘";
        case 3: return "本地磁盘";
        case 4: return "网络驱动器";
        case 5: return "光驱";
        case 6: return "RAM 磁盘";
        default: return "驱动器";
    }
}

static const char* VolBarColor(int pct) {
    if (pct >= 90) return "#e5484d";
    if (pct >= 75) return "#e8a33d";
    return "#3b82f6";
}

/* 引擎盘表：只取「盘符」与「盘类型」，不依赖 picojson。 */
#ifndef Q_OS_WIN
/* POSIX：QStorageInfo 会把伪文件系统与“单文件绑定挂载”也列出来；
   只收目录型挂载点，且非根必须有 /dev/* 设备或常见真实文件系统类型。 */
static bool VolLooksReal(const QStorageInfo& si) {
    const QString root = si.rootPath();
    if (root == QLatin1String("/")) return true;
    const QFileInfo fi(root);
    if (!fi.exists() || !fi.isDir()) return false;
    /* 容器/桌面的 bind、overlay、sandbox 挂载不是用户心里的“磁盘卷”：
       /tmp、/run、/proc、/sys、/dev 以及测试环境的 /sandboxdata、/runtime。 */
    static const char* const kPseudo[] = {
        "/tmp/", "/run/", "/var/run/", "/proc", "/sys", "/dev/",
        "/sandboxdata/", "/runtime/", nullptr
    };
    for (const char* const* p = kPseudo; *p; ++p)
        if (root.startsWith(QLatin1String(*p))) return false;
    if (si.device().startsWith(QLatin1String("/dev/"))) return true;
    static const char* const kFs[] = {
        "ext2", "ext3", "ext4", "xfs", "btrfs", "f2fs", "vfat", "exfat", "ntfs",
        "ntfs3", "iso9660", "udf", "cifs", "smb3", "nfs", "nfs4", "sshfs",
        "davfs", "apfs", "hfs", "hfsplus", "msdos", "smbfs", nullptr
    };
    const QByteArray fs = si.fileSystemType().toLower();
    for (const char* const* p = kFs; *p; ++p) if (fs == *p) return true;
    return false;
}
#endif
static void VolListDrives(std::vector<std::pair<std::string, int>>* out) {
    out->clear();
    xjs_engine* eng = xjs_GetDefaultEngine();
    const char* j = eng ? xjs_db_GetDrivesJson(eng, 0) : nullptr;
    if (j && *j) {
        const std::string s(j);
        const std::string keyDrive = "\"盘符\":\"";
        const std::string keyType = "\"盘类型\":";
        size_t pos = 0;
        while ((pos = s.find(keyDrive, pos)) != std::string::npos) {
            const size_t begin = pos + keyDrive.size();
            const size_t end = s.find('"', begin);
            if (end == std::string::npos) break;
            const std::string drive = s.substr(begin, end - begin);
            int type = 3;
            const size_t tp = s.find(keyType, end);
            if (tp != std::string::npos) type = std::atoi(s.c_str() + tp + keyType.size());
            if (!drive.empty()) out->push_back({drive, type});
            pos = end + 1;
        }
    }
    if (out->empty()) {
        /* 引擎未就绪：QStorageInfo 在 Windows/Linux 都能给出已挂载卷。 */
        for (const QStorageInfo& si : QStorageInfo::mountedVolumes()) {
            if (!si.isValid() || !si.isReady()) continue;
#ifndef Q_OS_WIN
            if (!VolLooksReal(si)) continue;
#endif
            const QString root = si.rootPath();
            if (!root.isEmpty()) out->push_back({root.toUtf8().constData(), 3});
        }
    }
#ifndef Q_OS_WIN
    /* macOS APFS 根卷在部分系统上不在 mountedVolumes() 里；引擎盘表早于默认引擎就绪时也为空。 */
    if (out->empty()) out->push_back({"/", 3});
#endif
}

/* 盘符统一成带尾分隔符的根路径：引擎给 "C:"，QDir/链条件都要 "C:\"（POSIX 为 "/"）；
   标题另取去尾的盘符，避免 "C:" 再拼冒号变成 "C:: 系统"。 */
static QString VolRootQ(const std::string& path) {
    QString root = QString::fromUtf8(path.c_str());
    if (root == QLatin1String("/")) return root;
#ifdef Q_OS_WIN
    while (root.endsWith(QLatin1Char('/')) || root.endsWith(QLatin1Char('\\')))
        root.chop(1);
#else
    /* POSIX 下 '\' 是合法文件名字符（目录名可能以它结尾），只有 '/' 是分隔符。 */
    while (root.endsWith(QLatin1Char('/')))
        root.chop(1);
#endif
    if (root.isEmpty()) return QStringLiteral("/");
    root += QLatin1Char(static_cast<char>(XjsPluginPathSep()));   /* "C:" → "C:\"；盘符冒号是根的一部分，不能砍 */
    return root;
}

static QString VolDriveStem(const std::string& path) {
    QString stem = QString::fromUtf8(path.c_str());
#ifdef Q_OS_WIN
    while (stem.size() > 1 && (stem.endsWith(QLatin1Char(':')) ||
                               XjsPluginPathIsSep(stem.back().unicode())))
        stem.chop(1);
#else
    /* POSIX 文件名里 ':' 与 '\' 都合法，只剥本机路径分隔符。 */
    while (stem.size() > 1 && XjsPluginPathIsSep(stem.back().unicode()))
        stem.chop(1);
#endif
    return stem;
}

static void VolCollect(std::vector<VolDrive>* out) {
    out->clear();
    std::vector<std::pair<std::string, int>> list;
    VolListDrives(&list);
    for (const auto& p : list) {
#ifndef Q_OS_WIN
        /* 引擎盘表在 Linux 上也会带出 /tmp、/runtime 这类 bind/overlay 挂载；
           侧栏“磁盘卷”只保留根卷和真实文件系统卷。 */
        {
            const QString filteredRoot = VolRootQ(p.first);
            if (filteredRoot != QLatin1String("/") && !VolLooksReal(QStorageInfo(filteredRoot)))
                continue;
        }
#endif
        VolDrive d;
        const QString root = VolRootQ(p.first);
        d.path = root.toStdString();
        d.type = p.second;
        QStorageInfo si(root);
        if (root == QLatin1String("/")) {
            d.title = "/ 根文件系统";
        } else {
            QString label = si.isValid() ? si.name() : QString();
            if (label.isEmpty() && si.isValid()) label = si.displayName();
            if (root.startsWith(QLatin1Char('/'))) {
                /* Linux/macOS 的挂载点不是盘符：标成“卷名 (/挂载点)”，不拼盘符冒号。 */
                d.title = (label.isEmpty() ? root : label + QStringLiteral(" (") + root + QLatin1Char(')')).toStdString();
            } else {
                const QString stem = VolDriveStem(p.first);
                d.title = (stem + QStringLiteral(": ") +
                           (label.isEmpty() ? QString::fromUtf8(VolTypeName(d.type).c_str()) : label)).toStdString();
            }
        }
        const qint64 total = si.isValid() ? si.bytesTotal() : 0;
        const qint64 avail = si.isValid() ? si.bytesAvailable() : 0;
        if (total > 0) {
            const qint64 used = qMax<qint64>(0, total - avail);
            d.usedPercent = static_cast<int>((used * 100 + total / 2) / total);
            if (d.usedPercent > 100) d.usedPercent = 100;
        }
        out->push_back(d);
    }
}

static std::vector<VolDrive> g_drives;

static void VolPush(bool force) {
    if (!g_sideSet) return;
    std::vector<VolDrive> now;
    VolCollect(&now);
    bool changed = force || now.size() != g_drives.size();
    if (!changed) {
        for (size_t i = 0; i < now.size(); ++i) {
            if (!now[i].sameAs(g_drives[i])) { changed = true; break; }
        }
    }
    if (!changed) return;
    g_drives.swap(now);

    std::string j = "[{\"标识\":\"volumes\",\"分组\":\"磁盘卷\",\"项\":[";
    for (size_t i = 0; i < g_drives.size(); ++i) {
        const VolDrive& d = g_drives[i];
        if (i) j += ",";
        j += "{\"标识\":\"vol:go:" + VolJsonEsc(d.path) + "\"";
        j += ",\"标题\":\"" + VolJsonEsc(d.title) + "\"";
        j += ",\"图标\":\"💿\"";
        j += ",\"图标色\":\"" + std::string(VolBarColor(d.usedPercent < 0 ? 0 : d.usedPercent)) + "\"";
        if (d.usedPercent >= 0) {
            j += ",\"容量\":" + std::to_string(d.usedPercent);
            j += ",\"容量色\":\"" + std::string(VolBarColor(d.usedPercent)) + "\"";
        } else {
            j += ",\"徽标\":\"无介质\"";
        }
        j += "}";
    }
    j += "]}]";
    g_sideSet(g_ctx, j.c_str());
}

static void VolToast(XjsWindowToken window, const std::string& text, int type) {
    if (g_host && g_host->Toast) g_host->Toast(g_ctx, window, text.c_str(), type);
}

static void VolOpen(const std::string& path) {
    const QString target = VolRootQ(path);
    QDesktopServices::openUrl(QUrl::fromLocalFile(target));
}

static bool VolGo(const std::string& path, XjsWindowToken window) {
    if (!g_folders) {
        VolToast(window, "当前版本不支持从侧栏限定搜索范围", XJS_PLUGIN_TOAST_WARN);
        return false;
    }
    const std::string j = "[\"" + VolJsonEsc(path) + "\"]";
    const int r = g_folders(g_ctx, window, j.c_str());
    if (r == XJS_PLUGIN_ERR_NOTFOUND) {
        VolToast(window, "这个盘现在不在了, 右键可以刷新列表", XJS_PLUGIN_TOAST_WARN);
        return false;
    }
    return r == XJS_PLUGIN_OK;
}

static const XjsPluginInfo s_info = {
    XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo), "volumes", "1.0.0"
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
    if (host->Subscribe) host->Subscribe(g_ctx, XJS_PLUGIN_EVT_SEARCH_COMPLETE);
    VolPush(true);
    return XJS_PLUGIN_OK;
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx*) {
    g_sideSet = nullptr;
    g_folders = nullptr;
    g_host = nullptr;
    g_ctx = nullptr;
    g_drives.clear();
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnEvent(
    XjsPluginCtx*, int eventType, XjsWindowToken, void*) {
    if (eventType == XJS_PLUGIN_EVT_SEARCH_COMPLETE) VolPush(false);
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnCommand(
    XjsPluginCtx*, const char* cmdIdUtf8, XjsWindowToken window,
    const int*, int, int) {
    if (!cmdIdUtf8) return;
    const std::string cmd(cmdIdUtf8);
    if (cmd == "vol:refresh") { VolPush(true); return; }
    if (cmd.compare(0, 7, "vol:go:") == 0) {
        const std::string path = cmd.substr(7);
        if (!path.empty()) VolGo(path, window);
    } else if (cmd.compare(0, 9, "vol:open:") == 0) {
        const std::string path = cmd.substr(9);
        if (!path.empty()) VolOpen(path);
    }
}

extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_BuildMenu(
    XjsPluginCtx*, const char* kindUtf8, XjsWindowToken, const int*, int,
    const char* inputUtf8, char* buf, int cap) {
    const std::string kind = kindUtf8 ? kindUtf8 : "";
    const std::string input = inputUtf8 ? inputUtf8 : "";
    if (kind != "sidebar" || input.compare(0, 7, "vol:go:") != 0) return 0;
    const std::string path = input.substr(7);
    const std::string json =
        "[{\"标识\":\"vol:open:" + VolJsonEsc(path) + "\",\"文字\":\"在文件管理器中打开\",\"顺序\":10},"
        "{\"标识\":\"vol:refresh\",\"文字\":\"刷新容量\",\"顺序\":20}]";
    if (!buf || cap <= 0) return static_cast<int>(json.size());
    if (static_cast<int>(json.size()) >= cap) return XJS_PLUGIN_ERR_OVERFLOW;
    memcpy(buf, json.data(), json.size());
    buf[json.size()] = 0;
    return static_cast<int>(json.size());
}
