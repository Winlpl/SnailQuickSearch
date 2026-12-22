#include "xjs_shell.h"
#include "xjs_path.h"

/*
 * Linux 系统集成：
 *   - snailsearch:// → 用户级 .desktop（x-scheme-handler）+ ~/.config/mimeapps.list 默认项；
 *   - 开机自启 → ~/.config/autostart/snailqt.desktop；
 *   - 打开文件/文件夹走 xdg-open；后台打开用 QProcess 分离启动，不阻塞 UI；
 *   - 定位优先走 org.freedesktop.FileManager1.ShowItems（Nautilus/Nemo/Dolphin 等
 *     支持的桌面会选中文件），没有该服务时回退打开父目录；
 *   - 属性对话框仍不实现（返回 false，不向调用方谎报成功）。
 * 只用 QtCore 写文件，不依赖 xdg-mime 可执行文件；桌面环境按 mimeapps.list 生效。
 */
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTextStream>
#include <QUrl>

#include <sys/stat.h>
#include <unistd.h>

namespace xjs {
namespace {

QString ConfigDir() {
    QString d = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    if (d.isEmpty()) d = XjsPathJoin(QDir::homePath(), QStringLiteral(".config"));
    return d;
}

QString AppsDir() {
    QString d = QStandardPaths::writableLocation(QStandardPaths::ApplicationsLocation);
    if (d.isEmpty()) d = XjsPathJoin(QDir::homePath(), QStringLiteral(".local/share/applications"));
    return d;
}

QString UrlDesktopPath() {
    return XjsPathJoin(AppsDir(), QStringLiteral("snailsearch-handler.desktop"));
}

QString MimeAppsPath() { return XjsPathJoin(ConfigDir(), QStringLiteral("mimeapps.list")); }

QString AutoStartPath() { return XjsPathJoin(ConfigDir(), QStringLiteral("autostart/snailqt.desktop")); }

QString HandlerId() { return QStringLiteral("snailsearch-handler.desktop"); }

QString AppExec() {
    /* 只写当前可执行文件，路径可能带空格；desktop 规范用双引号包住。 */
    return QCoreApplication::applicationFilePath();
}

QString AppIcon() {
    /* .desktop 的 Icon 推荐 PNG/SVG；输出目录随包带 snailsearch.png。 */
    const QString dir = QCoreApplication::applicationDirPath();
    const QString png = XjsPathJoin(dir, QStringLiteral("snailsearch.png"));
    if (QFile::exists(png)) return png;
    return XjsPathJoin(dir, QStringLiteral("snailsearch.ico"));
}

bool WriteText(const QString& path, const QString& text) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return false;
    QTextStream out(&f);
    out << text;
    return f.flush() && f.error() == QFileDevice::NoError;
}

QString DesktopHeader(const QString& name) {
    return QStringLiteral("[Desktop Entry]\nType=Application\nName=%1\nExec=\"%2\"").arg(name, AppExec());
}

QStringList ReadLines(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    return QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::KeepEmptyParts);
}

QString SectionOf(const QString& line) {
    const QString t = line.trimmed();
    if (t.size() >= 2 && t.startsWith(QLatin1Char('[')) && t.endsWith(QLatin1Char(']')))
        return t.mid(1, t.size() - 2);
    return {};
}

QStringList SplitMimeList(const QString& value) {
    QStringList out;
    for (const QString& raw : value.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const QString s = raw.trimmed();
        if (!s.isEmpty()) out << s;
    }
    return out;
}

void InsertInSection(QStringList& lines, const QString& section, const QString& line) {
    int header = -1;
    for (int i = 0; i < lines.size(); ++i) {
        if (SectionOf(lines.at(i)) == section) {
            header = i;
            break;
        }
    }
    if (header < 0) {
        if (!lines.isEmpty() && !lines.last().isEmpty()) lines << QString();
        lines << QStringLiteral("[%1]").arg(section) << line;
        return;
    }
    int at = lines.size();
    for (int i = header + 1; i < lines.size(); ++i) {
        if (!SectionOf(lines.at(i)).isEmpty()) {
            at = i;
            break;
        }
    }
    while (at > header + 1 && lines.at(at - 1).trimmed().isEmpty()) --at;
    lines.insert(at, line);
}

bool SetMimeEntry(bool on) {
    const QString path = MimeAppsPath();
    const QString defSection = QStringLiteral("Default Applications");
    const QString addSection = QStringLiteral("Added Associations");
    const QString key = QStringLiteral("x-scheme-handler/snailsearch");
    QStringList lines = ReadLines(path);
    QStringList out;
    QString section;
    bool defSeen = false;
    bool addSeen = false;
    for (const QString& line : lines) {
        const QString sec = SectionOf(line);
        if (!sec.isEmpty()) {
            section = sec;
            out << line;
            continue;
        }
        const QString t = line.trimmed();
        if (t.startsWith(key + QLatin1Char('='))) {
            const QString value = t.mid(key.size() + 1).trimmed();
            if (section == defSection) {
                defSeen = true;
                QStringList list = SplitMimeList(value);
                if (on) {
                    list = {HandlerId()};
                } else {
                    list.removeAll(HandlerId());
                }
                if (!list.isEmpty())
                    out << key + QLatin1Char('=') + list.join(QLatin1Char(';')) + QLatin1Char(';');
                continue;
            }
            if (section == addSection) {
                addSeen = true;
                QStringList list = SplitMimeList(value);
                if (on) {
                    if (!list.contains(HandlerId())) list << HandlerId();
                    out << key + QLatin1Char('=') + list.join(QLatin1Char(';')) + QLatin1Char(';');
                } else {
                    list.removeAll(HandlerId());
                    if (!list.isEmpty())
                        out << key + QLatin1Char('=') + list.join(QLatin1Char(';')) + QLatin1Char(';');
                }
                continue;
            }
        }
        out << line;
    }
    if (on && !defSeen) InsertInSection(out, defSection, key + QLatin1Char('=') + HandlerId());
    if (on && !addSeen) InsertInSection(out, addSection, key + QLatin1Char('=') + HandlerId() + QLatin1Char(';'));
    if (!on) {
        bool hasEntry = false;
        for (const QString& line : out) {
            if (SectionOf(line).isEmpty() && !line.trimmed().isEmpty()) {
                hasEntry = true;
                break;
            }
        }
        if (!hasEntry) {
            QFile::remove(path);
            return true;
        }
    }
    return WriteText(path, out.join(QLatin1Char('\n')));
}

bool MimeDefaultIsHandler() {
    QString section;
    for (const QString& line : ReadLines(MimeAppsPath())) {
        const QString sec = SectionOf(line);
        if (!sec.isEmpty()) {
            section = sec;
            continue;
        }
        const QString t = line.trimmed();
        if (section == QLatin1String("Default Applications") &&
            t.startsWith(QLatin1String("x-scheme-handler/snailsearch="))) {
            const QString value = t.mid(QStringLiteral("x-scheme-handler/snailsearch=").size()).trimmed();
            return SplitMimeList(value).contains(HandlerId());
        }
    }
    return false;
}

/* freedesktop FileManager1 是 Nautilus/Nemo/Dolphin 等共同实现的可选接口；
   服务不在就返回 false，由调用方回退到打开父目录。 */
bool RevealViaFileManager1(const QString& path) {
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return false;
    QDBusConnectionInterface* iface = bus.interface();
    if (!iface) return false;
    const QDBusReply<bool> registered =
        iface->isServiceRegistered(QStringLiteral("org.freedesktop.FileManager1"));
    if (!registered.isValid() || !registered.value()) return false;

    QDBusMessage call = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.FileManager1"),
        QStringLiteral("/org/freedesktop/FileManager1"),
        QStringLiteral("org.freedesktop.FileManager1"),
        QStringLiteral("ShowItems"));
    call << QStringList{ QUrl::fromLocalFile(QFileInfo(path).absoluteFilePath()).toString() }
         << QString();
    /* send() 只表示消息已排队，不代表文件管理器真的处理了；
       等服务回包/超时才决定是否回退打开父目录。 */
    const QDBusMessage reply = bus.call(call, QDBus::Block, 1500);
    return reply.type() == QDBusMessage::ReplyMessage;
}

} // namespace

bool SetUrlProtocol(bool on) {
    const QString desktop = UrlDesktopPath();
    if (!on) {
        QFile::remove(desktop);
        return SetMimeEntry(false);
    }
    const QString body = DesktopHeader(QStringLiteral("蜗牛快搜")) + QStringLiteral(" ") +
                         QString::fromLatin1("%u") + QStringLiteral("\nIcon=") + AppIcon() +
                         QStringLiteral("\nNoDisplay=true\nTerminal=false\n"
                                        "MimeType=x-scheme-handler/snailsearch;\n");
    if (!WriteText(desktop, body)) return false;
    return SetMimeEntry(true);
}

bool IsUrlProtocolRegistered() {
    return QFileInfo::exists(UrlDesktopPath()) && MimeDefaultIsHandler();
}

bool SetStartWithWindows(bool on) {
    const QString path = AutoStartPath();
    if (!on) {
        QFile::remove(path);
        return true;
    }
    /* --autostart 让宿主登录启动后隐藏到托盘，而不是弹主窗；与 Windows 计划任务、
       macOS LaunchAgent 的参数口径一致。 */
    const QString body = DesktopHeader(QStringLiteral("蜗牛快搜")) +
                         QStringLiteral(" --autostart\nIcon=") + AppIcon() +
                         QStringLiteral("\nX-GNOME-Autostart-enabled=true\nTerminal=false\n");
    return WriteText(path, body);
}

bool IsStartWithWindows() { return QFileInfo::exists(AutoStartPath()); }

bool ReadDiskAttributes(const QString& path, quint32* out) {
    if (!out || path.isEmpty()) return false;
    /* lstat 看链接本身：符号链接要保留“重解析点”标记，不能跟到目标去。 */
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0) return false;
    quint32 a = 0;
    if (S_ISDIR(st.st_mode)) a |= 0x10;
    if (S_ISLNK(st.st_mode)) a |= 0x400;
    if (!(st.st_mode & S_IWUSR)) a |= 0x1;
    const QString base = QFileInfo(path).fileName();
    if (base.startsWith(QLatin1Char('.'))) a |= 0x2;
    *out = a;
    return true;
}

bool ShowProperties(const QString& path) {
    (void)path;
    return false;
}
bool ShowProperties(const QStringList& paths) {
    return paths.isEmpty() ? false : ShowProperties(paths.first());
}

bool SetExplorerMenu(bool, const QString&) { return false; }
bool IsExplorerMenuRegistered() { return false; }
/* 系统原生 Shell 上下文菜单只有 Windows 有（IContextMenu）；Linux 调用方回退自绘菜单。 */
bool ShowShellContextMenu(void*, int, int, const QStringList&) { return false; }

bool OpenPath(const QString& path, bool inheritElevation, bool async) {
    (void)inheritElevation;   /* Linux 没有 Windows 那种“继承本进程提权令牌”的 Shell 语义 */
    if (path.isEmpty()) return false;
    if (async) {
        /* 关联程序启动慢时不能卡住 UI：xdg-open 自己会立刻退出，这里再分离，
           父进程不用等它。找不到 xdg-open 时退回 QDesktopServices，保证仍能打开。 */
        if (QProcess::startDetached(QStringLiteral("xdg-open"), { path })) return true;
    }
    /* xdg-open 的默认关联/文件管理器由桌面环境决定；QDesktopServices 在 Linux
       走同一通道，返回 false 才说明系统没有可用关联。 */
    return QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

/* Linux 没有“打开方式”枚举（xdg-open 只走默认关联），菜单项只在 Windows 出现。 */
QVector<OpenWithEntry> OpenWithApps(const QString&) { return {}; }
bool OpenWithApp(const QString&, int) { return false; }
bool OpenWithChooseOther(const QString&) { return false; }

bool RevealInFolder(const QString& path) {
    if (path.isEmpty()) return false;
    /* 有 FileManager1 的桌面会直接选中目标；没有统一选中接口时至少打开父目录。 */
    if (QFileInfo::exists(path) && RevealViaFileManager1(path)) return true;
    return QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
}

} // namespace xjs
