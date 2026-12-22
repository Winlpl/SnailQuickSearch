#include "xjs_shell.h"
#include "xjs_path.h"

/*
 * macOS 系统集成：
 *   - 打开文件/文件夹走 LaunchServices（QDesktopServices）；
 *   - 定位走 `open -R`（Finder 选中目标）；
 *   - 开机自启写 ~/Library/LaunchAgents 的 LaunchAgent；
 *   - URL 协议走 LaunchServices 的 LSSetDefaultHandlerForURLScheme；
 *   - 属性走 Finder「显示简介」；资源管理器右键菜单没有跨版本稳定接口，保持 false。
 */
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <ApplicationServices/ApplicationServices.h>
#include <CoreServices/CoreServices.h>

#include <sys/stat.h>
#include <unistd.h>

namespace xjs {
namespace {

constexpr const char* kBundleId = "com.snailquicksearch.snailqt";
constexpr const char* kUrlScheme = "snailsearch";

QString LaunchAgentPath() {
    return XjsPathJoin(QDir::homePath(),
           QStringLiteral("Library/LaunchAgents/com.snailquicksearch.snailqt.plist"));
}

QString XmlEscape(QString s) {
    s.replace(QLatin1Char('&'), QStringLiteral("&amp;"));
    s.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
    s.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
    s.replace(QLatin1Char('"'), QStringLiteral("&quot;"));
    return s;
}

/* AppleScript 字符串字面量：只转义反斜杠和双引号。 */
QString AppleScriptQuote(QString s) {
    s.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    s.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return s;
}

} // namespace

bool SetUrlProtocol(bool on) {
    /* LaunchServices 只认已注册的 .app bundle；构建产物不是 bundle 时这里会失败，
       如实返回 false（设置页不会假装已生效）。 */
    const CFStringRef scheme = CFStringCreateWithCString(
        kCFAllocatorDefault, kUrlScheme, kCFStringEncodingUTF8);
    if (!scheme) return false;
    OSStatus status = noErr;
    if (on) {
        const CFStringRef bundle = CFStringCreateWithCString(
            kCFAllocatorDefault, kBundleId, kCFStringEncodingUTF8);
        if (!bundle) {
            CFRelease(scheme);
            return false;
        }
        /* 先把当前 .app 注册进 LaunchServices；刚构建/移动过目录也能立即生效。 */
        if (CFBundleRef appBundle = CFBundleGetMainBundle()) {
            if (CFURLRef appUrl = CFBundleCopyBundleURL(appBundle)) {
                LSRegisterURL(appUrl, true);
                CFRelease(appUrl);
            }
        }
        status = LSSetDefaultHandlerForURLScheme(scheme, bundle);
        CFRelease(bundle);
    } else {
        /* 传 NULL 让 LaunchServices 清掉本 handler；系统仍可能回落到其它注册项。 */
        status = LSSetDefaultHandlerForURLScheme(scheme, nullptr);
    }
    CFRelease(scheme);
    return status == noErr;
}

bool IsUrlProtocolRegistered() {
    const CFStringRef scheme = CFStringCreateWithCString(
        kCFAllocatorDefault, kUrlScheme, kCFStringEncodingUTF8);
    if (!scheme) return false;
    CFStringRef handler = LSCopyDefaultHandlerForURLScheme(scheme);
    CFRelease(scheme);
    if (!handler) return false;
    const bool match = CFStringCompare(handler, CFSTR("com.snailquicksearch.snailqt"),
                                       kCFCompareCaseInsensitive) == kCFCompareEqualTo;
    CFRelease(handler);
    return match;
}

bool SetStartWithWindows(bool on) {
    const QString path = LaunchAgentPath();
    if (!on) {
        QFile::remove(path);
        return !QFileInfo::exists(path);
    }

    QDir().mkpath(QFileInfo(path).absolutePath());
    const QString exe = QCoreApplication::applicationFilePath();
    const QString plist =
        QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                       "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                       "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                       "<plist version=\"1.0\">\n"
                       "<dict>\n"
                       "  <key>Label</key><string>com.snailquicksearch.snailqt</string>\n"
                       "  <key>ProgramArguments</key>\n"
                       "  <array>\n"
                       "    <string>%1</string>\n"
                       "    <string>--autostart</string>\n"
                       "  </array>\n"
                       "  <key>RunAtLoad</key><true/>\n"
                       "  <key>KeepAlive</key><false/>\n"
                       "</dict>\n"
                       "</plist>\n")
            .arg(XmlEscape(exe));

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (f.write(plist.toUtf8()) < 0) return false;
    f.close();
    return f.error() == QFileDevice::NoError;
}

bool IsStartWithWindows() { return QFileInfo::exists(LaunchAgentPath()); }

bool ReadDiskAttributes(const QString& path, quint32* out) {
    if (!out || path.isEmpty()) return false;
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0) return false;
    quint32 a = 0;
    if (S_ISDIR(st.st_mode)) a |= 0x10;
    if (S_ISLNK(st.st_mode)) a |= 0x400;
    if (!(st.st_mode & S_IWUSR)) a |= 0x1;
    const QString base = QFileInfo(path).fileName();
    if (base.startsWith(QLatin1Char('.'))) a |= 0x2;
#ifdef UF_HIDDEN
    if (st.st_flags & UF_HIDDEN) a |= 0x2;
#endif
    *out = a;
    return true;
}

bool ShowProperties(const QString& path) {
    if (path.isEmpty()) return false;
    const QString script = QStringLiteral(
        "tell application \"Finder\" to open information window of (POSIX file \"%1\" as alias)")
        .arg(AppleScriptQuote(path));
    return QProcess::startDetached(QStringLiteral("/usr/bin/osascript"),
                                   { QStringLiteral("-e"), script });
}

bool ShowProperties(const QStringList& paths) {
    return paths.isEmpty() ? false : ShowProperties(paths.first());
}

bool SetExplorerMenu(bool, const QString&) { return false; }
bool IsExplorerMenuRegistered() { return false; }
/* 系统原生 Shell 上下文菜单只有 Windows 有（IContextMenu）；macOS 调用方回退自绘菜单。 */
bool ShowShellContextMenu(void*, int, int, const QStringList&) { return false; }

bool OpenPath(const QString& path, bool inheritElevation, bool async) {
    (void)inheritElevation;   /* macOS 没有 Windows 那种“继承本进程提权令牌”的 Shell 语义 */
    if (path.isEmpty()) return false;
    if (async) {
        /* `open` 启动关联程序后立刻退出；分离启动后宿主 UI 不再等慢程序。 */
        if (QProcess::startDetached(QStringLiteral("/usr/bin/open"), { path })) return true;
    }
    return QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

/* macOS 没有“打开方式”枚举（Finder 的打开方式菜单走它自己的 UI），菜单项只在 Windows 出现。 */
QVector<OpenWithEntry> OpenWithApps(const QString&) { return {}; }
bool OpenWithApp(const QString&, int) { return false; }
bool OpenWithChooseOther(const QString&) { return false; }

bool RevealInFolder(const QString& path) {
    if (path.isEmpty()) return false;
    /* open -R 让 Finder 打开父目录并选中目标；目标已消失时退回打开父目录。 */
    if (QFileInfo::exists(path)
        && QProcess::startDetached(QStringLiteral("/usr/bin/open"),
                                   { QStringLiteral("-R"), path })) {
        return true;
    }
    return QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
}

} // namespace xjs
