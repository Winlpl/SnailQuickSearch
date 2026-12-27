/*
 * main.cpp — 进程入口（M0）
 *
 * 【M0 只做一件事】把"1216×836 无边框空窗能拖能缩"跑起来，同时证明引擎与皮肤可加载。
 * 打印的三行日志（皮肤/字体/引擎版本）就是 M0 的验收证据。
 */
#include <QApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QThread>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QToolButton>
#include <QAction>
#include <QMenu>
#include <QMenuBar>
#include <QKeySequence>
#include <QList>
#include <QSessionManager>
#include <QSysInfo>
#include <QTextStream>
#include <QTimer>
#include <QUrl>
#include <QtDebug>

#ifdef Q_OS_WIN
#include <windows.h>
#include <QAbstractNativeEventFilter>
#endif

#ifdef Q_OS_MACOS
#include <QFileOpenEvent>
#include "mac/xjs_mac_reopen.h"
#endif

#ifndef Q_OS_WIN
#include <QSocketNotifier>
#include <csignal>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "xjs_app.h"
#include "xjs_build_version.h"
#include "xjs_path.h"
#include "xjs_skin.h"
#include "xjs_crash.h"
#include "xjs_columns.h"
#include "xjs_dims.h"
#include "xjs_menu.h"
#include "xjs_nl_host.h"
#include "xjs_host_window.h"
#include "xjs_host_window_registry.h"
#include "xjs_url_protocol.h"
#include <QKeyEvent>
#include "xjs_i18n.h"
#include "xjs_settings_window.h"
#include "xjs_shell.h"
#include "xjs_plugin_host.h"
#include "xjs_virtual_mouse.h"
#include "xjs_market_service.h"
#include "xjs_plugin_category_icon_source.h"
#include "xjs_plugin_market_source.h"
#include "xjs_plugin_statusbar_source.h"
#include "xjs_plugin_tags_source.h"
#include "xjs_qt_file_ops_source.h"
#include "xjs_settings_system_source.h"
#include "xjs_qt_plugin_dialog_port.h"
#include "xjs_qt_plugin_window_port.h"
#include "xjs_tray_service.h"

namespace {

const char* kSingleInstanceName = "xjs_snailqt_v1";

#ifdef Q_OS_WIN
/* Windows 单实例/唤起通道：QLocalServer 走命名管道，管理员实例与普通权限实例之间
   会被完整性级别/UIPI 挡住（Access denied），这正是 snailsearch://focus 从资源管理器
   投递不到已运行管理员实例的原因。这里按 既有实现补一条 WM_COPYDATA 通道：
   主实例建一个隐藏顶层窗，低完整性进程也能找到并投递；收到的 payload 与
   QLocalServer 完全同形（"show" / "url:<url>"），应用层只认一份解析。 */
constexpr wchar_t kInstanceChannelClass[] = L"SnailQtInstanceChannel";
constexpr ULONG_PTR kInstanceUrlMagic = 0x534E4C55u;   /* 'SNLU'，与 既有实现同值 */
HWND g_instanceChannel = nullptr;
QString g_pendingInstanceUrl;
bool g_pendingInstanceShow = false;
xjs::XjsHostWindow* g_instanceWindow = nullptr;

void InstanceDeliverUrl(const QString& url) {
    if (g_instanceWindow)
        g_instanceWindow->ApplyExternalUrl(url);
    else
        g_pendingInstanceUrl = url;
}

void InstanceDeliverShow() {
    if (g_instanceWindow)
        g_instanceWindow->ActivateFromExternal();
    else
        g_pendingInstanceShow = true;
}

LRESULT CALLBACK InstanceChannelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    (void)wp;
    switch (msg) {
    case WM_CREATE:
        /* 窗口创建时就放开：否则低完整性进程 FindWindow 命中后，
           SendMessage(WM_COPYDATA) 仍会被 UIPI 拒绝。 */
        ChangeWindowMessageFilterEx(hwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
        return 0;
    case WM_COPYDATA: {
        const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (!cds || cds->dwData != kInstanceUrlMagic || !cds->lpData ||
            cds->cbData == 0 || cds->cbData > 32 * 1024)
            return DefWindowProcW(hwnd, msg, wp, lp);
        QByteArray payload(static_cast<const char*>(cds->lpData), int(cds->cbData));
        while (payload.endsWith('\0')) payload.chop(1);
        const QString text = QString::fromUtf8(payload);
        if (text.startsWith(QLatin1String("url:")))
            InstanceDeliverUrl(text.mid(4));
        else
            InstanceDeliverShow();
        return TRUE;
    }
    case WM_NCDESTROY:
        if (hwnd == g_instanceChannel) g_instanceChannel = nullptr;
        return DefWindowProcW(hwnd, msg, wp, lp);
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

bool InstallInstanceChannel() {
    if (g_instanceChannel) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = InstanceChannelProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kInstanceChannelClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    g_instanceChannel = CreateWindowExW(WS_EX_TOOLWINDOW, kInstanceChannelClass, L"",
                                        WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                        wc.hInstance, nullptr);
    return g_instanceChannel != nullptr;
}

bool SendToInstanceChannel(const QString& url) {
    /* 跨完整性级别不能用 FindWindowW 按类名找（UIPI 会挡住高权限实例的窗口，
       与 既有实现 2026-09-16 实锤同坑）；EnumWindows 只枚举、不读对方内存，可跨 IL。 */
    struct Ctx { HWND found; } ctx{nullptr};
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        wchar_t cls[64] = {};
        if (GetClassNameW(hwnd, cls, 64) && wcscmp(cls, kInstanceChannelClass) == 0) {
            reinterpret_cast<Ctx*>(lp)->found = hwnd;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    HWND hwnd = ctx.found;
    if (!hwnd) return false;
    const QByteArray payload =
        url.isEmpty() ? QByteArrayLiteral("show") : QByteArray("url:" + url.toUtf8());
    if (payload.size() > 32 * 1024) return false;
    /* Explorer 启协议时前台权在协议进程手里，先授权对端把自己提到前台。 */
    AllowSetForegroundWindow(ASFW_ANY);
    COPYDATASTRUCT cds{};
    cds.dwData = kInstanceUrlMagic;
    cds.cbData = DWORD(payload.size());
    cds.lpData = const_cast<char*>(payload.constData());
    DWORD_PTR result = 0;
    const LRESULT ok = SendMessageTimeoutW(
        hwnd, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds),
        SMTO_ABORTIFHUNG | SMTO_NOTIMEOUTIFNOTHUNG, 3000, &result);
    return ok != 0 && result != 0;
}

/* 与 既有实现同口径的命名互斥：主实例启动中（原生通道还没建好）也不能被双开。
   提权发生在拿互斥之前，所以 --elevated 子进程能顺利接手。 */
HANDLE g_singleInstanceMutex = nullptr;
bool AcquireSingleInstanceMutex() {
    if (g_singleInstanceMutex) return true;
    HANDLE m = CreateMutexW(nullptr, TRUE, L"Local\\SnailQt_SingleInstance_v1");
    /* 打不开高权限实例的互斥量（跨 IL 的 no-write-up）时，不能当成“没有实例”
       继续启动——那会双开。交给调用方重试原生通道，失败就退出。 */
    if (!m) return false;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        /* 已有同名对象：能立刻拿到所有权（正常释放 / 上次崩溃遗留）就接管；
           拿不到 = 还有实例在跑。 */
        const DWORD wait = WaitForSingleObject(m, 0);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
            g_singleInstanceMutex = m;
            return true;
        }
        CloseHandle(m);
        return false;
    }
    g_singleInstanceMutex = m;
    return true;
}

/* 启动闸：从“决定提权”到“原生通道建好”之间父进程还没拿互斥，
   用这个命名事件占位，避免用户在 UAC 框前再双击一次又弹一个 UAC/双开。
   --elevated 子进程不参与（父进程正持有它）。 */
HANDLE g_startingGuard = nullptr;
bool ClaimStartingGuard() {
    HANDLE e = CreateEventW(nullptr, TRUE, FALSE, L"Local\\SnailQt_Starting_v1");
    /* 同互斥量：打不开 = 无法确认“我是不是第一个”，按已有实例处理，不冒双开风险。 */
    if (!e) return false;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(e);
        return false;
    }
    g_startingGuard = e;
    return true;
}
#endif

#ifdef Q_OS_MACOS
/* LaunchServices 在 .app 已被注册为 snailsearch:// 处理器后，通过
   QFileOpenEvent 把 URL 送到现有进程；窗口还没建好时先暂存。 */
xjs::XjsHostWindow* g_mainWindow = nullptr;
QString g_pendingOpenUrl;

/* 原生菜单动作 → 语言键；切语言时 RefreshNativeMenuBar() 逐条重设文案。 */
struct MacMenuText { QAction* action; const char* key; };
QMenu* g_macEditMenu = nullptr;
QMenu* g_macWindowMenu = nullptr;
QList<MacMenuText> g_macMenuTexts;

class XjsApplication final : public QApplication {
public:
    using QApplication::QApplication;
    bool event(QEvent* e) override {
        if (e->type() == QEvent::FileOpen) {
            auto* fe = static_cast<QFileOpenEvent*>(e);
            const QString url = fe->url().toString();
            if (url.startsWith(QLatin1String("snailsearch://"), Qt::CaseInsensitive)) {
                if (g_mainWindow) g_mainWindow->ApplyExternalUrl(url);
                else g_pendingOpenUrl = url;
                return true;
            }
        }
        /* macOS 关闭到托盘后没有任务栏可点，Dock 图标是唯一稳定入口。
           AppKit 激活应用时若一个窗口都没露出来（托盘菜单刚关也算），还原主窗；
           已有设置窗/商城窗等可见窗时不抢焦点。 */
        if (e->type() == QEvent::ApplicationActivate && g_mainWindow
            && !g_mainWindow->isVisible() && !g_mainWindow->isMinimized()) {
            bool otherVisible = false;
            for (QWidget* w : QApplication::topLevelWidgets()) {
                if (w == g_mainWindow || !w->isVisible()) continue;
                if (w->inherits("QMenuBar") || w->inherits("QMenu")) continue;
                if (w->windowFlags() & (Qt::Popup | Qt::ToolTip)) continue;
                otherVisible = true;
                break;
            }
            if (!otherVisible) {
                QTimer::singleShot(0, g_mainWindow, [w = g_mainWindow] { w->ActivateFromExternal(); });
            }
        }
        return QApplication::event(e);
    }
};

/* macOS 原生应用菜单：没有 QMainWindow 时 Qt 不会自动生成，Cmd+, / Cmd+Q
   与“关于/设置”入口都缺；这里补一条全局菜单栏，动作仍走宿主现有入口。 */
void InstallMacMenuBar(QApplication& app, xjs::XjsHostWindow& w) {
    auto* bar = new QMenuBar(nullptr);
    /* macOS 的菜单栏自带一个以应用名为标题的应用菜单（里面已有“关于/退出”的
       默认条目）。再 addMenu("蜗牛快搜") 会出现两个同名菜单；正确做法是给
       QAction 打上 About/Preferences/Quit 角色，让 Qt 把它们收进那个系统菜单。 */
    QAction* about = new QAction(xjs::Tr(QStringLiteral("设置分类.关于")), bar);
    about->setMenuRole(QAction::AboutRole);
    QObject::connect(about, &QAction::triggered, &w,
                     [&w] { w.OpenSettingsPage(14); });
    QAction* prefs = new QAction(xjs::Tr(QStringLiteral("菜单.设置")), bar);
    prefs->setMenuRole(QAction::PreferencesRole);
    prefs->setShortcut(QKeySequence::Preferences);
    QObject::connect(prefs, &QAction::triggered, &w,
                     [&w] { w.OpenSettingsPage(0); });
    QAction* quit = new QAction(xjs::Tr(QStringLiteral("菜单.退出")), bar);
    quit->setMenuRole(QAction::QuitRole);
    quit->setShortcut(QKeySequence::Quit);
    QObject::connect(quit, &QAction::triggered, &app, &QCoreApplication::quit);
    g_macMenuTexts.append({about, "设置分类.关于"});
    g_macMenuTexts.append({prefs, "菜单.设置"});
    g_macMenuTexts.append({quit, "菜单.退出"});

    /* 无 QMainWindow 时 Qt 不会自动生成编辑菜单；补上后 Cmd+C/V/X/A/Z
       才在搜索框、重命名框等输入控件里走标准快捷键。 */
    QMenu* editMenu = bar->addMenu(xjs::Tr(QStringLiteral("mac菜单.编辑")));
    g_macEditMenu = editMenu;
    editMenu->addAction(about);
    editMenu->addAction(prefs);
    editMenu->addAction(quit);
    editMenu->addSeparator();
    auto addEdit = [&](const QString& text, const char* key, QKeySequence::StandardKey stdKey, const char* slot) {
        QAction* a = editMenu->addAction(text);
        a->setShortcuts(stdKey);
        g_macMenuTexts.append({a, key});
        QObject::connect(a, &QAction::triggered, &w, [slot] {
            if (QWidget* f = QApplication::focusWidget())
                QMetaObject::invokeMethod(f, slot, Qt::DirectConnection);
        });
    };
    addEdit(xjs::Tr(QStringLiteral("编辑菜单.撤销")), "编辑菜单.撤销", QKeySequence::Undo, "undo");
    addEdit(xjs::Tr(QStringLiteral("编辑菜单.重做")), "编辑菜单.重做", QKeySequence::Redo, "redo");
    editMenu->addSeparator();
    addEdit(xjs::Tr(QStringLiteral("编辑菜单.剪切")), "编辑菜单.剪切", QKeySequence::Cut, "cut");
    addEdit(xjs::Tr(QStringLiteral("编辑菜单.复制")), "编辑菜单.复制", QKeySequence::Copy, "copy");
    addEdit(xjs::Tr(QStringLiteral("编辑菜单.粘贴")), "编辑菜单.粘贴", QKeySequence::Paste, "paste");
    addEdit(xjs::Tr(QStringLiteral("编辑菜单.全选")), "编辑菜单.全选", QKeySequence::SelectAll, "selectAll");

    /* macOS 的标准“窗口”菜单：Cmd+M 最小化、Cmd+W 关闭。Qt 无 QMainWindow 时
       不会自动生成，缺了这两个快捷键用户只能去点标题栏按钮。 */
    QMenu* windowMenu = bar->addMenu(xjs::Tr(QStringLiteral("mac菜单.窗口")));
    g_macWindowMenu = windowMenu;
    QAction* minimize = windowMenu->addAction(xjs::Tr(QStringLiteral("通用词.最小化")));
    minimize->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_M));
    QObject::connect(minimize, &QAction::triggered, &w, [&w] { w.showMinimized(); });
    g_macMenuTexts.append({minimize, "通用词.最小化"});
    QAction* close = windowMenu->addAction(xjs::Tr(QStringLiteral("通用词.关闭窗口")));
    close->setShortcut(QKeySequence::Close);
    QObject::connect(close, &QAction::triggered, &w, &QWidget::close);
    g_macMenuTexts.append({close, "通用词.关闭窗口"});
    windowMenu->addSeparator();
    QAction* bringAll = windowMenu->addAction(xjs::Tr(QStringLiteral("mac菜单.前置全部窗口")));
    g_macMenuTexts.append({bringAll, "mac菜单.前置全部窗口"});
    QObject::connect(bringAll, &QAction::triggered, &app, [] {
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            if (widget->isVisible()) { widget->raise(); widget->activateWindow(); }
        }
    });
}
#endif

/* 已有实例则把唤起请求递过去并退出；返回 true = 本进程应退出（单实例口径） */
bool TryRaiseRunningInstance(const QString& url) {
#ifdef Q_OS_WIN
    /* 原生通道优先：可跨管理员/普通权限；QLocalSocket 只作旧版实例兜底。 */
    if (SendToInstanceChannel(url)) return true;
#endif
    QLocalSocket s;
    s.connectToServer(QLatin1String(kSingleInstanceName));
    if (!s.waitForConnected(250)) return false;
    const QByteArray payload = url.isEmpty() ? QByteArray("show") : QByteArray("url:" + url.toUtf8());
    s.write(payload);
    s.waitForBytesWritten(250);
    s.disconnectFromServer();
    return true;
}

#ifndef Q_OS_WIN
/* 系统注销/关机在 POSIX 上常先发 SIGTERM。信号处理里只写一字节，
   真正的保存/退出交给 QSocketNotifier 回 UI 线程做（handler 内不能碰 Qt）。 */
int g_termSignalWriteFd = -1;
void XjsTermSignalHandler(int) {
    if (g_termSignalWriteFd >= 0) {
        const char c = 1;
        const ssize_t ignored = ::write(g_termSignalWriteFd, &c, 1);
        (void)ignored;
    }
}
#endif

/* 日志落盘（GUI 子系统下 stderr 不可见）：snailqt.log，开发期排查用 */
QFile* g_logFile = nullptr;
void LogToFile(QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
    (void)type;
    (void)ctx;
    if (g_logFile) {
        QTextStream ts(g_logFile);
        ts << msg << '\n';
        ts.flush();
    }
}

/* 几何回归设施（任务书第 5 节）：把布局矩形打印出来，和现有版逐条对表。
 * 用法：snailqt --dump-layout */
void DumpLayout(xjs::XjsHostWindow& w) {
    const xjs::Layout& L = w.Window().CurrentLayout();
    auto R = [](const QRectF& r) {
        return QStringLiteral("[%1,%2 %3×%4]").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
    };
    qInfo().noquote() << "sort" << w.Window().SortField() << w.Window().SortAsc()
                      << "view" << w.Window().ViewMode() << "preview" << w.Window().PreviewVisible()
                      << w.Window().PreviewWidth();
    qInfo().noquote() << "sizes  titlebar" << R(L.titlebar) << "search" << R(L.searchBox)
                      << "menu" << R(L.menuBtn) << "filter" << R(L.filterBtn);
    qInfo().noquote() << "sizes  listHead" << R(L.listHead) << "list" << R(L.list)
                      << "status" << R(L.statusbar);
    for (int b = 1; b <= 4; ++b) qInfo().noquote() << "sizes  btn" << b << R(L.btnRects[b]);
    const xjs::ColumnGeom g = xjs::ColumnsGeometry(L, w.Window().Columns(), false);
    for (int i = 0; i < g.n; ++i)
        qInfo().noquote() << "col" << i << g.cols[i]->labelKey << "x" << g.xs[i] << "w" << g.ws[i]
                          << "textw" << xjs::MeasureText(xjs::Tr(g.cols[i]->labelKey), xjs::dims::kFontHead);
}

/* 基准帧抓取（开发设施，任务书第 5 节第 4 条）：把一帧渲染到 PNG，
 * 不依赖窗口管理器是否把窗口真的合成到桌面，因此可以在无交互会话里做回归。
 * 用法：snailqt --grab <png 路径> */
int GrabOneFrame(xjs::XjsHostWindow& w, const QString& path, bool forceCaret = false) {
    w.show();
    QCoreApplication::processEvents();
    if (forceCaret) {
        /* 抓帧是无交互会话：窗口不一定拿到激活，光标会被失活闸挡掉。
           只在需要核对光标的回归档里显式置亮相位，不改产品侧的激活判定。 */
        w.Window().SetCaretActive(true);
        w.Window().SetCaretOn(true);
    }
    /* 预览已改成工作线程读盘：抓帧前把当前预览装载落地，避免抓到占位/旧帧。 */
    if (w.Window().PreviewVisible()) {
        QElapsedTimer wait;
        wait.start();
        w.Window().PreviewPrepare();
        while (w.Window().PreviewPending() && wait.elapsed() < 5000) {
            QCoreApplication::processEvents();
            w.Window().PreviewPrepare();
        }
    }
    const QPixmap shot = w.grab();
    if (shot.isNull()) {
        qCritical().noquote() << "抓帧失败：grab 返回空";
        return 3;
    }
    if (!shot.save(path, "PNG")) {
        qCritical().noquote() << "抓帧失败：无法写入" << path;
        return 4;
    }
    qInfo().noquote() << "基准帧已写入:" << path << shot.width() << "x" << shot.height();
    return 0;
}

/* 数据库保存失败：GUI 子系统没有 stderr，qWarning 不可见。
   始终写可写数据目录下的 save-error.log；正常退出时再弹一次可见提示。
   注销/关机路径（commitData）不弹窗，只落日志，避免挡住系统会话。 */
void ReportDbSaveFailure(const QString& detail, bool interactive) {
    qCritical().noquote() << "数据库保存失败:" << detail;

    const QString logPath = xjs::XjsPathJoin(xjs::DataDir(), QStringLiteral("save-error.log"));
    QFile log(logPath);
    if (log.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        log.write(QDateTime::currentDateTime().toString(Qt::ISODate).toUtf8());
        log.write("  ");
        log.write(detail.toUtf8());
        log.write("\n");
    }

    if (!interactive || !qApp) return;
    if (xjs::IsAutomationLaunch(QCoreApplication::arguments())) return;
    QMessageBox::critical(nullptr, xjs::Tr(QStringLiteral("通用词.错误")),
                          xjs::Tr(QStringLiteral("状态栏.数据库保存失败")) +
                              QStringLiteral("\n\n") + detail);
}

/* 插件启动闸门：必须同时满足首帧已揭幕 + 数据库加载已收口。
   加载收口走引擎 XJS_EVENT_LOAD_COMPLETE/LOAD_FAILED（异步加载线程）再排队回 UI 线程，
   不用定时器轮询；无库（Open 已视为收口）、空库、损坏库失败都会走到这里，不会卡死插件启动。 */
struct PluginStartGate {
    xjs::XjsHostWindow* window = nullptr;
    bool revealed = false;
    bool databaseReady = false;
    bool started = false;
    QString loadError;

    void OnReveal() {
        revealed = true;
        TryStart();
    }

    void OnDatabaseLoaded(bool ok, const QString& err) {
        databaseReady = true;
        if (!ok) loadError = err;
        TryStart();
    }

    void TryStart() {
        if (started || !revealed || !databaseReady) return;
        started = true;
        if (!loadError.isEmpty()) {
            qCritical().noquote() << "数据库加载失败，已按空索引启动:" << loadError;
            const QString logPath = xjs::XjsPathJoin(xjs::DataDir(), QStringLiteral("load-error.log"));
            QFile log(logPath);
            if (log.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
                log.write(QDateTime::currentDateTime().toString(Qt::ISODate).toUtf8());
                log.write("  ");
                log.write(loadError.toUtf8());
                log.write("\n");
            }
            if (!xjs::IsAutoStartLaunch(QCoreApplication::arguments()))
                window->PluginToast(xjs::Tr(QStringLiteral("状态栏.数据库加载失败")) +
                                        QStringLiteral(": ") + loadError,
                                    3);
        }
        xjs::PluginHost::Instance().Startup(window->PluginToken());
    }
};

} // namespace

void xjs::RefreshNativeMenuBar() {
#ifdef Q_OS_MACOS
    if (g_macEditMenu) {
        g_macEditMenu->setTitle(xjs::Tr(QStringLiteral("mac菜单.编辑")));
        if (g_macWindowMenu)
            g_macWindowMenu->setTitle(xjs::Tr(QStringLiteral("mac菜单.窗口")));
        for (const MacMenuText& entry : g_macMenuTexts)
            entry.action->setText(xjs::Tr(QString::fromUtf8(entry.key)));
    }
#endif
    /* 动态侧栏（type-stats 等）缓存的是插件推来的原文标题，切语言后要按新表重建；
       与原生菜单同属“不经过 QWidget 重绘”的语言相关面，统一收在这一个入口。 */
    PluginHost::Instance().PushSidebar();
}

#ifdef Q_OS_WIN
/* Windows 没有 Qt 会话管理：WM_QUERYENDSESSION 是关机/重启前唯一可靠的落盘时机。
   只暂停同步不停止，关机被取消时文件监听还能继续（与 Linux/macOS 的 commitDataRequest 同义）。 */
class XjsWinSessionFilter : public QAbstractNativeEventFilter {
public:
    bool nativeEventFilter(const QByteArray&, void* message, qintptr* result) override {
        MSG* msg = static_cast<MSG*>(message);
        if (!msg || msg->message != WM_QUERYENDSESSION) return false;
        QString saveErr;
        if (!xjs::App::Get().engine.SaveOnExit(&saveErr, false, true) && !saveErr.isEmpty())
            qWarning().noquote() << "关机保存数据库失败:" << saveErr;
        if (result) *result = TRUE;
        return true;
    }
};
#endif

int main(int argc, char** argv) {
#ifdef Q_OS_WIN
    /* Windows 默认 DirectWrite 字体数据库首次遇到缺字回退时会遍历系统全部字体，
       本机 500+ 字体下首帧排版会卡约 2 秒；GDI 引擎字宽/渲染与默认一致且初始化快约四倍。 */
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "windows:fontengine=gdi");
#endif
    /* 崩溃取证必须早于 QApplication：Qt 初始化/插件加载阶段的致命异常也要有栈。 */
    xjs::CrashInstall();
    xjs::CrashSetPhase("main.enter");
#ifdef Q_OS_MACOS
    XjsApplication app(argc, argv);
#else
    QApplication app(argc, argv);
#endif
#ifdef Q_OS_WIN
    static XjsWinSessionFilter sessionFilter;
    app.installNativeEventFilter(&sessionFilter);
#endif

    xjs::CrashSetPhase("main.qt");
    QApplication::setApplicationName(QStringLiteral("蜗牛快搜"));
    QApplication::setOrganizationName(QStringLiteral("SnailQuickSearch"));
    QApplication::setApplicationVersion(QStringLiteral(XJS_APP_VERSION));
    {
        const QString sysText = QSysInfo::prettyProductName() + QStringLiteral(" · ")
                              + QSysInfo::kernelVersion() + QStringLiteral(" · ")
                              + QSysInfo::currentCpuArchitecture();
        xjs::CrashSetMeta(XJS_APP_VERSION,
                          xjs::AppBuildTimeText().toUtf8().constData(),
                          sysText.toUtf8().constData(),
                          xjs::EffectiveLanguageCode(QString()).toUtf8().constData());
    }
    const QString exeDir = QCoreApplication::applicationDirPath();
    /* Linux 桌面环境的 .desktop/任务栏按 PNG/SVG 取图标，ICO 不是标准格式；
       Windows 仍优先多尺寸 ICO，POSIX 优先 PNG。 */
#ifdef Q_OS_WIN
    QString appIconPath = xjs::XjsPathJoin(exeDir, QStringLiteral("snailsearch.ico"));
    if (!QFile::exists(appIconPath)) appIconPath = xjs::XjsPathJoin(exeDir, QStringLiteral("snailsearch.png"));
#else
    QString appIconPath = xjs::XjsPathJoin(exeDir, QStringLiteral("snailsearch.png"));
    if (!QFile::exists(appIconPath)) appIconPath = xjs::XjsPathJoin(exeDir, QStringLiteral("snailsearch.ico"));
#endif
    if (QFile::exists(appIconPath)) QApplication::setWindowIcon(QIcon(appIconPath));

    /* 单实例：抓帧/几何回归等开发设施不参与（否则会被已运行实例吸走）。
       --autostart 是计划任务登录启动，按正常交互进程参与单实例，只是不主动显示主窗。 */
    const QStringList launchArgs = QCoreApplication::arguments();
    const bool autostart = xjs::IsAutoStartLaunch(launchArgs);
    const bool automation = xjs::IsAutomationLaunch(launchArgs);
    const bool elevatedLaunch = launchArgs.contains(QStringLiteral("--elevated"));
    QString startupUrl;
    bool startupFromDir = false;
    xjs::UrlProtocol::ExtractFromArguments(launchArgs, &startupUrl, &startupFromDir);
#ifdef Q_OS_MACOS
    /* LaunchServices 的 FileOpen 可能早于窗口创建到达；先并入本次启动 URL，
       这样“已有实例”分支也能把 URL 递过去。 */
    if (startupUrl.isEmpty() && !g_pendingOpenUrl.isEmpty()) startupUrl = g_pendingOpenUrl;
#endif
    if (!automation && !elevatedLaunch && TryRaiseRunningInstance(startupUrl)) return 0;

    /* “关闭 = 收进托盘”不能靠 Qt 默认的 quitOnLastWindowClosed：它把“最后一扇可见窗关闭”
       当成退出信号，而主窗收托盘只是 hide（不算可见窗）——只剩快速搜索子窗时，子窗一关
       （或它自己“失焦即关”），整进程就退、托盘一起没，下次 URL 变冷启动（主窗重新读整库）。
       改成手动兜底：托盘还在 = 常驻；托盘不可用 = 没有唤起入口，按正常退出（aboutToQuit 落盘）。
       抓帧/回归等 automation 进程照旧保留 Qt 默认（它们不建托盘，关窗即退出）。
       macOS 有 Dock 图标作入口，不挂“无托盘就退出”的兜底。 */
    if (!automation) {
        app.setQuitOnLastWindowClosed(false);
#ifndef Q_OS_MACOS
        QObject::connect(&app, &QApplication::lastWindowClosed, &app, [] {
            if (!xjs::TrayService::Instance().IsVisible()) QApplication::quit();
        });
#endif
    }

    /* 日志落盘只在排查时开（XJS_QT_LOG=1），平时不留文件 */
    if (qEnvironmentVariableIsSet("XJS_QT_LOG")) {
        g_logFile = new QFile(xjs::XjsPathJoin(QCoreApplication::applicationDirPath(), QStringLiteral("snailqt.log")));
        if (g_logFile->open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
            qInstallMessageHandler(LogToFile);
    }

#ifdef Q_OS_WIN
    /* Windows 启动自提权（参照 既有实现）：已有实例已在上面交棒；只有冷启动才提权。
       提权失败/用户取消时 TryRelaunchAsAdmin 返回 false，当前进程继续普通权限运行。 */
    if (!automation && !elevatedLaunch) {
        if (!ClaimStartingGuard()) {
            for (int i = 0; i < 15; ++i) {
                if (SendToInstanceChannel(startupUrl)) break;
                QThread::msleep(200);
            }
            return 0;
        }
    }
    if (!automation && !elevatedLaunch && xjs::TryRelaunchAsAdmin()) return 0;

    if (!automation) {
        if (!AcquireSingleInstanceMutex()) {
            /* 主实例正在启动、原生通道尚未就绪：重试投递，绝不再开第二个进程 */
            for (int i = 0; i < 15; ++i) {
                if (SendToInstanceChannel(startupUrl)) break;
                QThread::msleep(200);
            }
            return 0;
        }
        InstallInstanceChannel();
        if (g_startingGuard) {
            CloseHandle(g_startingGuard);
            g_startingGuard = nullptr;
        }
    }
#endif

    QString err;
    if (!xjs::App::Get().Load(&err)) {
        /* 启动失败一律报出来，不静默回退 */
        qCritical().noquote() << "启动失败:" << err;
        QMessageBox::critical(nullptr, QStringLiteral("启动失败"), err);
        return 2;
    }
    xjs::CrashSetPhase("main.load");
    {
        const QJsonObject bootCfg = xjs::App::Get().config.ReadAll();
        xjs::CrashSetEnabled(!bootCfg.contains(QStringLiteral("崩溃诊断"))
                             || bootCfg.value(QStringLiteral("崩溃诊断")).toBool());
        const QString sysText = QSysInfo::prettyProductName() + QStringLiteral(" · ")
                              + QSysInfo::kernelVersion() + QStringLiteral(" · ")
                              + QSysInfo::currentCpuArchitecture();
        xjs::CrashSetMeta(XJS_APP_VERSION,
                          xjs::AppBuildTimeText().toUtf8().constData(),
                          sysText.toUtf8().constData(),
                          xjs::EffectiveLanguageCode(xjs::App::Get().winCfg.language)
                              .toUtf8().constData());
    }
    /* 一句话拆句器要问引擎三件事：字段开没开 / 路径在不在索引里 / 系统文件夹在哪 */
    ::XjsNlInstallEngineProbes();
    xjs::CrashSetPhase("main.nl");

    xjs::XjsHostWindow w;
#ifdef Q_OS_WIN
    /* 原生通道在 App::Load 前就建好了；窗口一存在就把排队请求接到它身上。 */
    g_instanceWindow = &w;
#endif
#ifdef Q_OS_MACOS
    g_mainWindow = &w;
    InstallMacReopenHandler([] {
        if (!g_mainWindow) return;
        QTimer::singleShot(0, g_mainWindow, [] { g_mainWindow->ActivateFromExternal(); });
    });
    if (startupUrl.isEmpty() && !g_pendingOpenUrl.isEmpty()) startupUrl = g_pendingOpenUrl;
    g_pendingOpenUrl.clear();
#endif
    xjs::QtPluginDialogPort pluginDialogPort;
    xjs::QtPluginWindowPort pluginWindowPort;
    xjs::PluginCategoryIconSource pluginCategoryIconSource;
    xjs::PluginMarketSource pluginMarketSource;
    xjs::PluginStatusBarSource pluginStatusBarSource;
    xjs::PluginTagsSource pluginTagsSource;
    xjs::QtFileOpsSource qtFileOpsSource;
    xjs::SettingsSystemSource settingsSystemSource;
    xjs::PluginHost::Instance().SetDialogPort(&pluginDialogPort);
    xjs::PluginHost::Instance().SetWindowPort(&pluginWindowPort);
    xjs::SetCategoryIconPluginSource(&pluginCategoryIconSource);
    xjs::SetMarketPluginSource(&pluginMarketSource);
    xjs::PluginMarketService::Instance().SetInstaller(
        [](const QString& id, const QString& zipPath, bool replace,
           xjs::PluginMarketService::InstallProgressFn onProgress,
           xjs::PluginMarketService::InstallDoneFn onDone, QString* err) {
            return xjs::PluginHost::Instance().InstallFromZip(
                id, zipPath, replace, onProgress, onDone, err);
        });
    xjs::SetStatusBarPluginSource(&pluginStatusBarSource);
    xjs::SetFileOpsPort(&qtFileOpsSource);
    xjs::SetSettingsSystemPort(&settingsSystemSource);
    xjs::SetTagsPluginSource(&pluginTagsSource);

    if (argc >= 2 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--dump-layout")) {
        DumpLayout(w);
        xjs::App::Get().engine.Close();
        return 0;
    }

    if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab")) {
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[2]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-guide")) {
        w.show();
        QCoreApplication::processEvents();
        w.DevGuide();
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[2]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 2 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--guide-open")) {
        /* 交互回归：正常事件循环 + 引导直接打开（供真实键鼠走完最后一步/不再提示） */
        w.show();
        QCoreApplication::processEvents();
        w.DevGuide();
        const int rc = app.exec();
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-delete")) {
        /* 删除确认回归：只摆确认卡，不执行删除 */
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.DevSetQuery(QStringLiteral("xunjieso"));
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.Window().DevSelectRow(0);
        w.DevAskDelete();
        if (argc >= 4) {
            const QString extra = QString::fromLocal8Bit(argv[3]);
            if (extra == QLatin1String("tab") || extra == QLatin1String("tab2"))
                w.DevDeleteAskKey(Qt::Key_Tab, false);
            if (extra == QLatin1String("tab2"))
                w.DevDeleteAskKey(Qt::Key_Tab, false);
        }
        QCoreApplication::processEvents();
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[2]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-alias")) {
        /* 别名输入卡回归：只摆卡与输入文本，不提交、不写库；arg4 = 预置文本（可空） */
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.DevSetQuery(QStringLiteral("xunjieso"));
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.Window().DevSelectRow(0);
        w.DevAliasAsk(argc >= 4 ? QString::fromLocal8Bit(argv[3]) : QString());
        QCoreApplication::processEvents();
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[2]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-newwin")) {
        /* 多窗回归：第二窗用独立结果对象，查询/抓帧都不碰首窗；
           arg4=fill 时不覆盖查询词，验证“新窗口初始搜索词”预填后首搜 */
        const bool fillMode = (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("fill"));
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        xjs::XjsHostWindow* w2 = w.DevNewWindow();
        while (w2->Window().Eng().Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        if (fillMode) w2->DevRunSearch();
        else w2->DevSetQuery(QStringLiteral("xunjieso"));
        while (w2->DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QCoreApplication::processEvents();
        QImage img = w2->grab().toImage();
        const int rc = img.save(QString::fromLocal8Bit(argv[2])) ? 0 : 1;
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 4 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-query")) {
        /* 回归设施：跑完一轮真实查询再抓帧（验证行渲染/图标/徽章） */
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        /* 先等数据库加载完（143MB 库约数秒），再置词 */
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.DevSetQuery(QString::fromLocal8Bit(argv[2]));
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[3]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-ai")) {
        /* 回归设施：打开 AI 助手面板并载入最近会话后抓帧（argv[3] = 面板宽 DIP，可选）。 */
        w.show();
        w.DevSetDimMode(-1);   /* 抓帧先关掉失焦暗化（mode=dim 时再单独打开） */
        QCoreApplication::processEvents();
        bool dbDone = false;
        xjs::App::Get().engine.SetLoadCompleteNotify([&w, &dbDone](bool, const QString&) {
            QMetaObject::invokeMethod(&w, [&dbDone]() { dbDone = true; }, Qt::QueuedConnection);
        });
        QElapsedTimer t;
        t.start();
        while (!dbDone && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        /* 抓帧分支早于常规路径的 PluginStartGate 返回：数据库收口后手动启动插件。 */
        if (!xjs::PluginHost::Instance().Started())
            xjs::PluginHost::Instance().Startup(w.PluginToken());
        for (int i = 0; i < 10; ++i)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        if (argc >= 4) {
            bool ok = false;
            const int pw = QString::fromLocal8Bit(argv[3]).toInt(&ok);
            if (ok && pw > 0) w.Window().SetPreviewWidth(pw);
        }
        /* argv[4] 支持 "skin-<名>[:模式]"（如 skin-default:hist）：仅在本次抓帧进程内换皮肤，
           不落盘，用来回归 AI 面板在浅色/其它皮肤下的配色。 */
        const QString rawMode = argc >= 5 ? QString::fromLocal8Bit(argv[4]) : QString();
        QString mode = rawMode;
        const int skinSep = rawMode.indexOf(QLatin1Char(':'));
        if (rawMode.startsWith(QLatin1String("skin-"))) {
            const QString skName = rawMode.mid(5, skinSep < 0 ? -1 : skinSep - 5);
            const QString sp = xjs::FindSkinFile(skName);
            QString skErr;
            xjs::Skin devSkin;
            if (!sp.isEmpty() && xjs::LoadSkin(sp, &devSkin, &skErr)) {
                /* 每窗皮肤独立：抓帧回归临时换本窗色板，不落盘。 */
                w.Window().SetSkin(devSkin);
                xjs::App::Get().skin = devSkin;
                xjs::App::Get().skinName = skName;
                w.update();
            }
            mode = skinSep < 0 ? QString() : rawMode.mid(skinSep + 1);
        }
        xjs::PluginHost::Instance().Command(QStringLiteral("ai-assistant"),
                                            QStringLiteral("open-panel"), w.PluginToken());
        for (int i = 0; i < 20; ++i)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        xjs::PluginHost::Instance().Command(QStringLiteral("ai-assistant"),
                                            QStringLiteral("dev-load-conv"), w.PluginToken());
        /* 等宿主右下角的插件 Toast (4s) 退场，再让面板 100ms 合帧节流器跑完。 */
        {
            QElapsedTimer settle;
            settle.start();
            while (settle.elapsed() < 4600)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        /* argv[4]：top = 滚回顶部（默认停在底部，对齐用户最新一条）；
           tools / tools@N = 展开全部过程/工具卡与明细并定位到顶部或第 N 像素；
           hist = 展开历史侧栏；settings = 展开设置面板（都是只读回归态，不改用户数据）。 */
        auto clickByTip = [&w](const QString& tip) {
            for (QToolButton* b : w.findChildren<QToolButton*>()) {
                if (b->toolTip() == tip) {
                    b->click();
                    return;
                }
            }
        };
        if (mode == QLatin1String("top")) {
            if (auto* sa = w.findChild<QScrollArea*>(QStringLiteral("aiThreadScroll"))) {
                if (sa->verticalScrollBar()) sa->verticalScrollBar()->setValue(0);
            }
        } else if (mode == QLatin1String("tools") || mode.startsWith(QLatin1String("tools@"))) {
            /* 展开全部过程/工具卡与明细（tools 或 tools@滚动像素），回归明细换行排版。 */
            xjs::PluginHost::Instance().Command(QStringLiteral("ai-assistant"),
                                                QStringLiteral("dev-expand-tools"), w.PluginToken());
            QElapsedTimer st;
            st.start();
            while (st.elapsed() < 500)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (auto* sa = w.findChild<QScrollArea*>(QStringLiteral("aiThreadScroll"))) {
                if (sa->verticalScrollBar()) {
                    int sv = 0;
                    if (mode.startsWith(QLatin1String("tools@")))
                        sv = mode.mid(6).toInt();
                    sa->verticalScrollBar()->setValue(qMax(0, sv));
                }
            }
        } else if (mode == QLatin1String("hist")) {
            clickByTip(QStringLiteral("历史对话"));
        } else if (mode.startsWith(QLatin1String("histload"))) {
            /* 展开历史栏后点一条「非当前」会话（histloadN 的 N = 第几条非当前，默认 0）：
               验证选会话后侧栏自动收起 + 内容即时刷新。 */
            clickByTip(QStringLiteral("历史对话"));
            QElapsedTimer s1;
            s1.start();
            while (s1.elapsed() < 400)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            const int want = mode.mid(8).toInt();
            int seen = 0;
            const QList<QWidget*> items = w.findChildren<QWidget*>(QStringLiteral("aiHistItem"));
            for (QWidget* it : items) {
                if (it->property("current").toBool()) continue;
                if (seen++ != want) continue;
                QMouseEvent me(QEvent::MouseButtonRelease, QPointF(8, 8),
                               it->mapToGlobal(QPointF(8, 8)), Qt::LeftButton, Qt::LeftButton,
                               Qt::NoModifier);
                QCoreApplication::sendEvent(it, &me);
                break;
            }
        } else if (mode == QLatin1String("empty")) {
            /* 新对话：回首页空态（历史里原会话仍保留） */
            clickByTip(QStringLiteral("新对话"));
        } else if (mode == QLatin1String("settings")) {
            clickByTip(QStringLiteral("设置"));
        } else if (mode.startsWith(QLatin1String("mm-"))) {
            /* 回归：把示例 mermaid 图表插到当前对话顶部（不改会话数据）。 */
            xjs::PluginHost::Instance().Command(QStringLiteral("ai-assistant"),
                                                QStringLiteral("dev-mermaid-") + mode.mid(3),
                                                w.PluginToken());
            QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
            if (auto* sa = w.findChild<QScrollArea*>(QStringLiteral("aiThreadScroll"))) {
                if (sa->verticalScrollBar()) sa->verticalScrollBar()->setValue(0);
            }
        } else if (mode == QLatin1String("dim")) {
            /* 回归：强制按“失焦”态渲染整窗（验证插件面板暗化叠层），不改配置。 */
            w.DevSetDimMode(1);
        }
        if (!mode.isEmpty()) {
            QElapsedTimer settle2;
            settle2.start();
            while (settle2.elapsed() < 700)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[2]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-tags")) {
        /* 回归设施：摆一条胶囊链（一句话拆出的条件 + 文件名 + 尾词）再抓帧 */
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.DevSetQuery(QStringLiteral("xjs"));
        if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("simple")) {
            /* 单条链回归：同名胶囊 + 尾词，验证多重搜索真的被执行 */
            w.Window().DevAddTag(xjs::TD_NAME, QStringLiteral("xjs"));
            w.RequeryNow();
            w.Window().Tags().hoverIndex = 0;   /* 抓帧：模拟悬停，核对这颗的查询提示 */
        } else if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("edit")) {
            /* 就地编辑外观：值区搬进胶囊，光标/选区/IME 仍走输入框那一套 */
            w.Window().DevAddTag(xjs::TD_NAME, QStringLiteral("xjs"));
            w.Window().DevAddTag(xjs::TD_SIZE, QStringLiteral(">10M"));
            w.Window().OpenTagEdit(0);
        } else if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("sel")) {
            /* 胶囊块选外观：Shift+←/→ 选中的几颗铺强调色 */
            w.Window().DevAddTag(xjs::TD_NAME, QStringLiteral("xjs"));
            w.Window().DevAddTag(xjs::TD_MTIME, QStringLiteral("最近7天"));
            w.Window().DevAddTag(xjs::TD_TYPE, QStringLiteral("图片"));
            w.Window().Tags().SelApply(0, 2);
            w.RequeryNow();
        } else if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("live")) {
            /* 实时拆句回归：`@一句话:` 保持编辑态（不回车收口），半句也要边打边生成条件并出结果 */
            const QString phrase = argc >= 5 ? QString::fromLocal8Bit(argv[4])
                                             : QStringLiteral("昨天晚上修改的文件");
            w.Window().SetText(QStringLiteral("@一句话:"));
            w.Window().TakeOpenTagAtEnd();
            w.Window().SetSearchFocused(true);
            /* 逐字走真实键盘通道（keyPressEvent → InsertText → ScheduleSearch），
               不直接 InsertText + RequeryNow；证明“每键就搜”，不依赖测试钩子。
               空句档先打一个空格再退格：必须真的触发一次 ScheduleSearch，
               否则会沿用启动时的旧查询（曾抓到 2,891 项的假“空句”帧）。 */
            if (phrase.isEmpty()) {
                QKeyEvent sp(QEvent::KeyPress, 0, Qt::NoModifier, QStringLiteral(" "));
                QCoreApplication::sendEvent(&w, &sp);
                QKeyEvent bs(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
                QCoreApplication::sendEvent(&w, &bs);
                QCoreApplication::processEvents();
            } else {
                for (const QChar ch : phrase) {
                    QKeyEvent key(QEvent::KeyPress, 0, Qt::NoModifier, QString(ch));
                    QCoreApplication::sendEvent(&w, &key);
                    QCoreApplication::processEvents();
                }
            }
            while (w.DevQueryPending() && t.elapsed() < 30000)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            w.Window().SetCaretOn(true);   /* 抓帧前压回亮相位（500ms 闪烁可能刚好熄灯） */
            const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[2]), true);
            xjs::App::Get().engine.Close();
            return rc;
        } else if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("aibad")) {
            /* 一句话没读懂回归：收口后弹一次底部提示，列表仍按能认出的条件查 */
            const QString phrase = argc >= 5 ? QString::fromLocal8Bit(argv[4])
                                             : QStringLiteral("这句话完全不懂");
            w.Window().SetText(QStringLiteral("@一句话:"));
            w.Window().TakeOpenTagAtEnd();
            w.Window().InsertText(phrase);
            w.Window().CloseTagEdit(false);
            w.RequeryNow();
            w.Window().Tags().hoverIndex = 0;   /* 抓帧：模拟悬停这颗，核对状态栏错误提示 */
            QCoreApplication::processEvents();
            const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[2]));
            xjs::App::Get().engine.Close();
            return rc;
        } else if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("typed")) {
            /* 真打字路径回归：@别名: 自动开颗 → 值进编辑区 → 回车收口 → 一句话拆句 */
            const QString phrase = argc >= 5 ? QString::fromLocal8Bit(argv[4]) : QStringLiteral("最近3天修改的图片");
            w.Window().SetText(QStringLiteral("@一句话:"));
            w.Window().TakeOpenTagAtEnd();
            w.Window().InsertText(phrase);
            w.Window().CloseTagEdit(false);
            w.RequeryNow();
        } else if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("options")) {
            /* ∨ 值候选浮层：绑到最后一颗胶囊，整窗核对锚点与行表 */
            w.Window().DevAddTag(xjs::TD_MTIME, QStringLiteral("最近7天"));
            w.DevOpenMenu(5);
        } else if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("chart")) {
            /* 分组图表：预览面板打开、不选文件，按分组 SQL 抓一帧 */
            const QString spec = argc >= 5 ? QString::fromLocal8Bit(argv[4]) : QStringLiteral("时间");
            w.Window().SetTailText(QString());
            w.Window().SetPreviewVisible(true);
            w.Window().DevAddTag(xjs::TD_GROUP, spec);
            w.DevRunSearch();
            while (w.DevQueryPending() && t.elapsed() < 30000)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            w.Window().DevSelectRow(-1);
            if (argc >= 6) {
                bool ok = false;
                const int m = QString::fromLocal8Bit(argv[5]).toInt(&ok);
                if (ok && m >= 0) w.Window().SetAggChartMetric(m);
            }
            if (argc >= 7 && QString::fromLocal8Bit(argv[6]) == QLatin1String("other"))
                w.Window().ToggleAggChartIncludeOther();
            w.Window().PreviewPrepare();
            const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[2]));
            xjs::App::Get().engine.Close();
            return rc;
        } else if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("group")) {
            /* 分组聚合：链上只留一颗分组条件（argv[4] 可覆盖维度说法） */
            const QString spec = argc >= 5 ? QString::fromLocal8Bit(argv[4]) : QStringLiteral("时间");
            w.Window().SetTailText(QString());
            w.Window().DevAddTag(xjs::TD_GROUP, spec);
            w.DevRunSearch();
            /* argv[5] = 抓帧前展开第 N 行（默认 0；-1 = 不展开） */
            if (argc >= 6) {
                bool ok = false;
                const int row = QString::fromLocal8Bit(argv[5]).toInt(&ok);
                if (ok && row >= 0) {
                    while (w.DevQueryPending() && t.elapsed() < 30000)
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    w.DevToggleGroupRow(row);
                }
            }
        } else if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("content")) {
            /* 搜索对象 = 文件内容：尾词走 FileContent LIKE */
            const QString term = argc >= 5 ? QString::fromLocal8Bit(argv[4]) : QStringLiteral("xunjieso");
            /* 可选取范围（第 6 参 = 目录）：内容搜索是慢查询，回归帧只扫一小片 */
            if (argc >= 6) {
                const QJsonArray scope{QJsonObject{{QStringLiteral("路径"), QString::fromLocal8Bit(argv[5])},
                                                   {QStringLiteral("递归子目录"), true}}};
                const QJsonObject cfg{{QStringLiteral("搜索范围"), scope}};
                xjs::App::Get().engine.SetScopeFilter(
                    QString::fromUtf8(QJsonDocument(cfg).toJson(QJsonDocument::Compact)));
            }
            w.Window().SetContentSearch(true);
            w.Window().SetText(term);
            w.RequeryNow();
            /* 内容搜索是慢查询（全盘读正文）。progress = 扫到第一批就抓帧；否则等跑完 */
            const bool progress = argc >= 7 && QString::fromLocal8Bit(argv[6]) == QLatin1String("progress");
            if (argc >= 8 && QString::fromLocal8Bit(argv[7]) == QLatin1String("bar")) {
                xjs::App::Get().winCfg.showStatus = false;
                w.Window().SetShowStatusbar(false);
            }
            if (progress) {
                while (w.DevQueryPending() && t.elapsed() < 60000 &&
                       !(xjs::App::Get().engine.PartialScanned() > 0 && w.Window().RowCount() > 0))
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            } else {
                while (w.DevQueryPending() && t.elapsed() < 180000)
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            }
        } else if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("paste")) {
            /* 整串粘贴（含 `@别名[通配]:值`）→ CommitInline 一次收链 */
            const QString phrase = argc >= 5 ? QString::fromLocal8Bit(argv[4]) : QString();
            w.Window().SetText(phrase);
            w.Window().CommitInlineTags();
            w.RequeryNow();
        } else if (argc >= 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("ai")) {
            /* 一句话拆句回归：清掉尾词，只留拆出来的条件（argv[4] 可覆盖例句） */
            const QString sentence = (argc >= 5)
                ? QString::fromLocal8Bit(argv[4])
                : QStringLiteral("最近3天修改的图片");
            w.Window().SetTailText(QString());
            w.Window().DevAddTag(xjs::TD_AI, sentence);
            w.Window().DevExpandAiLast();
            w.DevRunSearch();
        } else {
            w.Window().DevAddTag(xjs::TD_AI, QStringLiteral("最近3天修改的图片"));
            w.Window().DevExpandAiLast();
            w.Window().DevAddTag(xjs::TD_NAME, QStringLiteral("报告"));
            w.Window().DevAddTag(xjs::TD_SIZE, QStringLiteral(">10M"));
            w.RequeryNow();
        }
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[2]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 4 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-sql")) {
        /* 回归设施：单条 SQL 胶囊直跑（验证 SQL 阶段/列名/语法） */
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.Window().SetTailText(QString());
        w.Window().DevAddTag(xjs::TD_SQL, QString::fromLocal8Bit(argv[2]));
        w.DevRunSearch();
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[3]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 4 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-url")) {
        /* 回归设施：URL 协议参数落到窗口后抓帧 */
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.ApplyExternalUrl(QString::fromLocal8Bit(argv[2]));
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[3]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 4 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-lightbox")) {
        /* 回归设施：真查询 + 选中首行 + 预览 + 灯箱 */
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.Window().SetPreviewVisible(true);
        w.DevSetQuery(QString::fromLocal8Bit(argv[2]));
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.Window().DevSelectRow(0);
        w.Window().PreviewPrepare();
        w.DevOpenLightbox();
        if (argc >= 6) {
            const QString cmd = QString::fromLocal8Bit(argv[5]);
            if (cmd == QLatin1String("left")) w.DevLightboxCmd(10);
            else if (cmd == QLatin1String("right")) w.DevLightboxCmd(11);
            else if (cmd == QLatin1String("fit")) w.DevLightboxCmd(12);
            else if (cmd == QLatin1String("one")) w.DevLightboxCmd(13);
            else if (cmd == QLatin1String("rightclose")) {
                w.DevLightboxCmd(11);
                w.DevCloseLightbox();
            }
        }
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[3]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 4 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-preview")) {
        /* 回归设施：真查询 + 选中首行 + 预览面板（验证分隔条/头部/信息卡/图片） */
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.DevSetQuery(QString::fromLocal8Bit(argv[2]));
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.Window().DevSelectRow(0);
        w.Window().PreviewPrepare();
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[3]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 5 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-preview-at")) {
        /* 回归设施：真查询 + 按名称选中指定行 + 预览面板（驱动器卡/目录卡实测） */
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.DevSetQuery(QString::fromLocal8Bit(argv[2]));
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.Window().DevSelectRowNamed(QString::fromLocal8Bit(argv[3]));
        w.Window().PreviewPrepare();
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[4]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 5 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-ctx")) {
        /* 回归设施：真查询 + 选中首行 + 执行一条右键命令（验证“搜索此文件夹”这类动作） */
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.DevSetQuery(QString::fromLocal8Bit(argv[2]));
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.Window().DevSelectRow(0);
        QCoreApplication::processEvents();
        w.DevCtxAction(QString::fromLocal8Bit(argv[4]).toInt());
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[3]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 5 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-fav")) {
        /* 回归设施：真查询 + 选中首行 + 执行第 i 条一句话收藏（验证占位符替换与回填） */
        w.show();
        QCoreApplication::processEvents();
        QElapsedTimer t;
        t.start();
        while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.DevSetQuery(QString::fromLocal8Bit(argv[2]));
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        w.Window().DevSelectRow(0);
        QCoreApplication::processEvents();
        w.DevExecFav(QString::fromLocal8Bit(argv[4]).toInt());
        while (w.DevQueryPending() && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[3]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-atwin")) {
        /* 回归设施：整窗抓 @ 浮层（核对锚点、是否压住列表、输入框与浮层同屏）
           可选第三参 = 继续往搜索框打字（验证键盘没有被浮层抢走、候选随片段过滤）。 */
        w.show();
        QCoreApplication::processEvents();
        w.Window().SetTailText(QStringLiteral("@"));
        w.DevOpenMenu(4);
        QCoreApplication::processEvents();
        if (argc >= 4) {
            const QString f = QString::fromLocal8Bit(argv[3]);
            for (const QChar c : f) {
                QKeyEvent ke(QEvent::KeyPress, 0, Qt::NoModifier, QString(c));
                QCoreApplication::sendEvent(&w, &ke);
            }
            QCoreApplication::processEvents();
        }
        const int rc = GrabOneFrame(w, QString::fromLocal8Bit(argv[2]));
        xjs::App::Get().engine.Close();
        return rc;
    }

    if (argc >= 4 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-menu")) {
        /* 回归设施：打开指定菜单后抓它自己的位图（验证行高/字体/勾选/子面板） */
        w.show();
        QCoreApplication::processEvents();
        if (qEnvironmentVariableIsSet("XJS_DEV_PLUGIN_MENU")) {
            xjs::PluginHost::Instance().Startup(w.PluginToken());
            for (int i = 0; i < 30; ++i)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        }
        int which = 0;
        const QString k = QString::fromLocal8Bit(argv[2]);
        if (k == QLatin1String("mode")) which = 1;
        else if (k == QLatin1String("history")) which = 2;
        else if (k == QLatin1String("filter")) which = 3;
        else if (k == QLatin1String("at")) which = 4;
        else if (k == QLatin1String("atfilter")) which = 4;
        else if (k == QLatin1String("attype")) which = 4;
        else if (k == QLatin1String("tag")) which = 5;
        else if (k == QLatin1String("tagmenu")) which = 6;
        else if (k == QLatin1String("ctx")) which = 7;
        else if (k == QLatin1String("ctxsub")) which = 7;
        if ((k == QLatin1String("ctx") || k == QLatin1String("ctxsub")) && argc >= 5) {
            QElapsedTimer t;
            t.start();
            while (xjs::App::Get().engine.Loading() && t.elapsed() < 30000)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            w.DevSetQuery(QString::fromLocal8Bit(argv[4]));
            while (w.DevQueryPending() && t.elapsed() < 30000)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            w.Window().DevSelectRow(0);
            QCoreApplication::processEvents();
        }
        QWidget* menu = w.DevOpenMenu(which);
        if (!menu) {
            qCritical().noquote() << "菜单打开失败";
            xjs::PluginHost::Instance().Shutdown();
            return 5;
        }
        if (k == QLatin1String("atfilter") && argc >= 5) {
            w.DevAtFilter(QString::fromLocal8Bit(argv[4]));
        }
        if (k == QLatin1String("attype")) {
            const QString f = argc >= 5 ? QString::fromLocal8Bit(argv[4]) : QStringLiteral("sj");
            w.DevAtFilter(f);
            QCoreApplication::processEvents();
        }
        if (k == QLatin1String("ctxsub")) {
            const QPointF p(menu->width() / 2.0, menu->height() - 19.0);
            QMouseEvent me(QEvent::MouseMove, p, menu->mapToGlobal(p.toPoint()),
                           Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(menu, &me);
        }
        QCoreApplication::processEvents();
        const QPixmap shot = menu->grab();
        const QString path = QString::fromLocal8Bit(argv[3]);
        if (!shot.save(path, "PNG")) {
            qCritical().noquote() << "抓帧失败：无法写入" << path;
            xjs::PluginHost::Instance().Shutdown();
            return 4;
        }
        qInfo().noquote() << "菜单帧已写入:" << path << shot.width() << "x" << shot.height();
        xjs::PluginHost::Instance().Shutdown();
        xjs::App::Get().engine.Close();
        return 0;
    }

    if (argc >= 4 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-settings")) {
        /* 回归设施：打开设置窗指定分类后抓客户区；arg4=owner2 时用第二窗做 owner */
        const int cat = QString::fromLocal8Bit(argv[2]).toInt();
        const QString arg4 = (argc >= 5) ? QString::fromLocal8Bit(argv[4]) : QString();
        xjs::XjsHostWindow* swOwner = &w;
        if (arg4 == QLatin1String("owner2")) {
            w.show();
            QCoreApplication::processEvents();
            xjs::XjsHostWindow* w2 = w.DevNewWindow();
            QCoreApplication::processEvents();
            if (w2) swOwner = w2;
        }
        xjs::XjsSettingsWindow sw(swOwner);
        bool ruleDlg = false;
        int renameIdx = -1;
        int delProfileIdx = -1;
        bool selTag = false, tipTag = false, askDlg = false, kwDlg = false;
        qreal scrollTo = -1;
        int clickAct = -1;
        if (arg4.startsWith(QLatin1String("click:"))) clickAct = arg4.mid(6).toInt();
        if (arg4.startsWith(QLatin1String("rename:"))) {
            sw.OpenAt(cat);
            renameIdx = arg4.mid(7).toInt();
        }
        if (arg4.startsWith(QLatin1String("delprof:"))) {
            sw.OpenAt(cat);
            delProfileIdx = arg4.mid(8).toInt();
        }
        if (arg4.startsWith(QLatin1String("scroll:"))) scrollTo = arg4.mid(7).toDouble();
        if (arg4 == QLatin1String("rule")) {
            sw.OpenAt(cat);
            ruleDlg = true;
        } else if (arg4 == QLatin1String("sel")) {
            sw.OpenAt(cat);
            selTag = true;
        } else if (arg4 == QLatin1String("tip")) {
            sw.OpenAt(cat);
            tipTag = true;
        } else if (arg4 == QLatin1String("ask")) {
            sw.OpenAt(cat);
            askDlg = true;
        } else if (arg4 == QLatin1String("kw")) {
            sw.OpenAt(cat);
            kwDlg = true;
        } else if (arg4 == QLatin1String("owner2")) {
            sw.OpenAt(cat);
        } else if (arg4.startsWith(QLatin1String("click:"))) {
            sw.OpenAt(cat);
        } else if (argc >= 5 && scrollTo < 0 && !arg4.startsWith(QLatin1String("rename:"))
                   && !arg4.startsWith(QLatin1String("delprof:"))) {
            sw.OpenGuideAt(arg4.toInt());
        } else {
            sw.OpenAt(cat);
        }
        /* 性能页内存占用/统计明细来自加载完成后的引擎；抓帧等数据库就绪（只影响回归设施） */
        if (cat == 12 && (xjs::App::Get().engine.Loading() || xjs::App::Get().engine.MemorySize() <= 0)) {
            QElapsedTimer wait;
            wait.start();
            while ((xjs::App::Get().engine.Loading() || xjs::App::Get().engine.MemorySize() <= 0)
                   && wait.elapsed() < 30000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                QThread::msleep(10);
            }
            /* 页内容在 OpenAt 时已按“未加载”建好，数据到齐后必须重建一次 */
            sw.OpenAt(cat);
        }
        QCoreApplication::processEvents();
        if (scrollTo >= 0) { sw.DevScrollTo(scrollTo); QCoreApplication::processEvents(); }
        if (selTag) sw.DevSelectTag(6, 0, 5);
        if (tipTag) sw.DevTip(6, 0);
        if (askDlg) sw.DevAsk();
        if (ruleDlg) sw.DevOpenRule(6);
        if (renameIdx >= 0) sw.DevOpenWindowRename(renameIdx);
        if (delProfileIdx >= 0) {
            sw.DevAskProfile(delProfileIdx);
            if (argc >= 6) {
                const QString extra = QString::fromLocal8Bit(argv[5]);
                if (extra == QLatin1String("tab") || extra == QLatin1String("stab"))
                    sw.DevAskKey(extra == QLatin1String("stab") ? Qt::Key_Backtab : Qt::Key_Tab,
                                 extra == QLatin1String("stab"));
            }
        }
        if (kwDlg) sw.DevOpenWindowKeyword();
        if (clickAct >= 0) sw.DevClick(clickAct);
        QCoreApplication::processEvents();
        const QPixmap shot = sw.grab();
        const QString path = QString::fromLocal8Bit(argv[3]);
        if (!shot.save(path, "PNG")) {
            qCritical().noquote() << "抓帧失败：无法写入" << path;
            return 4;
        }
        qInfo().noquote() << "设置帧已写入:" << path << shot.width() << "x" << shot.height();
        xjs::App::Get().engine.Close();
        return 0;
    }
    if (argc >= 5 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--grab-settings-choice")) {
        /* 回归设施：设置页指定行展开下拉（整屏抓帧，包含弹出菜单） */
        const int cat = QString::fromLocal8Bit(argv[2]).toInt();
        const int action = QString::fromLocal8Bit(argv[3]).toInt();
        xjs::XjsSettingsWindow sw(&w);
        sw.OpenAt(cat);
        if (argc >= 6) {
            sw.DevScrollTo(QString::fromLocal8Bit(argv[5]).toDouble());
            QCoreApplication::processEvents();
        }
        sw.show();
        sw.raise();
        QCoreApplication::processEvents();
        sw.repaint();
        QCoreApplication::processEvents();
        if (!sw.DevOpenChoice(action)) {
            qCritical().noquote() << "抓帧失败：找不到可下拉行" << action;
            return 5;
        }
        QCoreApplication::processEvents();
        QWidget* popup = QApplication::activePopupWidget();
        if (!popup) {
            qCritical().noquote() << "抓帧失败：下拉菜单未弹出";
            return 6;
        }
        const QPixmap shot = sw.grab();
        const QPixmap pop = popup->grab();
        QPixmap out(shot.size());
        out.fill(Qt::transparent);
        QPainter p(&out);
        p.drawPixmap(0, 0, shot);
        const QPoint at = popup->mapToGlobal(QPoint(0, 0)) - sw.mapToGlobal(QPoint(0, 0));
        p.drawPixmap(at, pop);
        p.end();
        const QString path = QString::fromLocal8Bit(argv[4]);
        if (!out.save(path, "PNG")) {
            qCritical().noquote() << "抓帧失败：无法写入" << path;
            return 4;
        }
        qInfo().noquote() << "设置下拉帧已写入:" << path << shot.width() << "x" << shot.height();
        xjs::App::Get().engine.Close();
        return 0;
    }

    /* 单实例主进程：监听唤起请求（第二次启动的进程连上来后退出）。
       automation 进程（--grab / --dump-layout / 裸 --）刻意绕开单实例检查，
       也不能碰这个服务器名：Unix 上 removeServer 会把正在运行的主实例 socket
       摘掉并重建，之后普通双击会连到自动化进程而不是主实例。
       --autostart 不是 automation：它要参与单实例，只是不弹主窗。 */
    QLocalServer single;
    if (!automation) {
        QLocalServer::removeServer(QLatin1String(kSingleInstanceName));
        single.listen(QLatin1String(kSingleInstanceName));
        QObject::connect(&single, &QLocalServer::newConnection, &single, [&] {
            QByteArray payload;
            while (QLocalSocket* c = single.nextPendingConnection()) {
                c->waitForReadyRead(200);
                payload += c->readAll();
                c->disconnectFromServer();
                c->deleteLater();
            }
            if (payload.startsWith("url:"))
                w.ApplyExternalUrl(QString::fromUtf8(payload.mid(4)));
            else
                w.ActivateFromExternal();
        });
    }

    /* 计划任务登录启动：不显示主窗，只建托盘/热键；首次手动启动或托盘唤起才显示。
       Qt 的窗口矩形在“从未 show 过”时不会落到原生窗（会退成 640×480），
       先 show 再立即 hide 让 showEvent/几何生效；同一轮消息内 hide，不产生可见闪窗。 */
    xjs::CrashSetPhase(autostart ? "ui.autostart" : "ui.show");
#ifdef Q_OS_MACOS
    InstallMacMenuBar(app, w);
#endif
    /* 参照插件运行时：首窗已就绪且数据库加载结束后再启动插件（xjs_db_Load 为异步加载，
       加载期间数据库接口不可用），MCP 的 Init 才能拿到 xjs_GetDefaultEngine。
       首帧上屏不等待数据库/插件，避免窗口延迟出现；加载收口由引擎回调通知并排队回主线程，
       无库/损坏库失败同样会触发，不依赖定时器轮询。 */
    PluginStartGate 插件启动;
    插件启动.window = &w;
    xjs::App::Get().engine.SetLoadCompleteNotify(
        [&w, &插件启动](bool ok, const QString& err) {
            QMetaObject::invokeMethod(
                &w, [&插件启动, ok, err]() { 插件启动.OnDatabaseLoaded(ok, err); },
                Qt::QueuedConnection);
        });
    if (autostart) {
        w.setAttribute(Qt::WA_ShowWithoutActivating, true);
        w.show();
        w.hide();
        w.setAttribute(Qt::WA_ShowWithoutActivating, false);   /* 托盘唤起仍要正常激活 */
        插件启动.OnReveal();
    } else {
        /* 先把首帧画进背缓冲再映射窗口：窗口出现即完整界面，不经过未绘制的白底/空窗。
           插件在首帧揭幕且数据库加载完成后加载，窗口出现不被插件扫描/初始化阻塞。 */
        w.SetAfterRevealCallback([&插件启动] { 插件启动.OnReveal(); });
        w.ShowPrewarmed();
    }
    if (!automation && !autostart) {
        w.StartGuideAutoTimer();   /* 参照主窗创建 +800ms 自动播；抓帧/回归/自启不播 */
        /* 上次崩溃留下的未发送报告：启动后非阻塞询问（确认卡占着模态层时新手引导自动让位）。 */
        QTimer::singleShot(600, &w, [&w] { w.CheckPendingCrashReports(); });
    }
#ifdef Q_OS_WIN
    if (!automation) {
        /* 提权子进程走到这里才算“窗口就绪”：父进程收到回执后才退出。
           回执放在 URL/待处理请求之前——启动参数里带 run= 之类会弹确认框，
           不能把等待中的父进程拖到超时。普通启动没有 --elevate-ready=，此处无副作用。 */
        xjs::SignalElevateReady();
    }
#endif
    /* 冷启动的 URL 落到本次主窗（不再多开一扇空主窗）；已有实例收到 new 才新建窗 */
    if (!startupUrl.isEmpty()) {
        /* 冷启动 /dir：首次建库扫描期引擎拒绝新建窗，右键“用蜗牛快搜搜索”
           在首启时会直接失效。这里只对这一条启动 URL 等扫描结束再套，
           运行期其它 URL 仍走 UrlProtocol 的 Scanning() 闸门。 */
        if (startupFromDir) {
            auto* timer = new QTimer(&w);
            QObject::connect(timer, &QTimer::timeout, &w, [&w, timer, startupUrl]() {
                if (xjs::App::Get().engine.Loading() || xjs::App::Get().engine.Scanning())
                    return;
                timer->stop();
                timer->deleteLater();
                w.ApplyExternalUrl(startupUrl, false);
            });
            timer->start(400);
        } else {
            w.ApplyExternalUrl(startupUrl, false);
        }
    }

#ifdef Q_OS_WIN
    if (!automation) {
        /* 加载期间别的进程投递来的请求晚于启动参数生效（后到者赢）。 */
        if (!g_pendingInstanceUrl.isEmpty()) {
            const QString pending = g_pendingInstanceUrl;
            g_pendingInstanceUrl.clear();
            w.ApplyExternalUrl(pending);
        } else if (g_pendingInstanceShow) {
            g_pendingInstanceShow = false;
            w.ActivateFromExternal();
        }
    }
#endif

    /* URL 协议：设置里开着、或系统里已经注册过，就在每次启动补注册一次
       （安装目录可能变过；旧版配置键名不同时也靠系统状态自愈）。 */
    {
        const QJsonObject o = xjs::App::Get().config.ReadAll();
        if (o.value(QStringLiteral("URL协议")).toBool() || xjs::IsUrlProtocolRegistered())
            xjs::SetUrlProtocol(true);
        /* 右键菜单同理自愈：每次启动按当前语言重写文案，安装目录变过也跟上 */
        if (o.value(QStringLiteral("右键菜单")).toBool() || xjs::IsExplorerMenuRegistered())
            xjs::SetExplorerMenu(true, xjs::Tr(QStringLiteral("设置.通用.右键菜单项")));
    }

    xjs::CrashSetPhase("main.exec");
    /* 系统注销/关机：Linux/macOS 走 commitDataRequest；Windows 由 Qt 的会话管理发出同一信号。
       这里只暂停同步不停止，注销被取消时文件监听还能继续。 */
    QObject::connect(&app, &QGuiApplication::commitDataRequest, &app, [](QSessionManager&) {
        QString saveErr;
        if (!xjs::App::Get().engine.SaveOnExit(&saveErr, false, true) && !saveErr.isEmpty())
            ReportDbSaveFailure(saveErr, false);
    }, Qt::DirectConnection);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, [&app] {
        QString saveErr;
        /* 正常退出强制再存一次（上一次 commitData 可能因注销取消而留下旧标志）；
           真正的注销/关机在 isSavingSession 时已由 commitData 存过，不重复写整库。 */
        const bool force = !app.isSavingSession();
        if (!xjs::App::Get().engine.SaveOnExit(&saveErr, true, force) && !saveErr.isEmpty())
            ReportDbSaveFailure(saveErr, !app.isSavingSession());
    });
#ifndef Q_OS_WIN
    /* SIGTERM/SIGINT → 自管道 → UI 线程 quit，让 aboutToQuit 走同一套落盘。 */
    {
        int fds[2] = {-1, -1};
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0) {
            g_termSignalWriteFd = fds[1];
            const int readFd = fds[0];
            auto* notifier = new QSocketNotifier(readFd, QSocketNotifier::Read, &app);
            QObject::connect(notifier, &QSocketNotifier::activated, &app,
                             [&app, readFd](QSocketDescriptor, QSocketNotifier::Type) {
                                 char c = 0;
                                 const ssize_t ignored = ::read(readFd, &c, 1);
                                 (void)ignored;
                                 app.quit();
                             });
            std::signal(SIGTERM, XjsTermSignalHandler);
            std::signal(SIGINT, XjsTermSignalHandler);
        }
    }
#endif
    /* 虚拟鼠标单例必须在 UI 线程构造：避免首次调用来自 GIF 录制线程时 QTimer 落错线程。 */
    xjs::VirtualMouse::Instance();
    const int rc = app.exec();
    xjs::PluginHost::Instance().Shutdown();
    xjs::VirtualMouse::Instance().Shutdown();
    /* 共享数据库的插件窗/子窗必须先销毁结果对象，再关 App 引擎；
       QApplication 析构晚于这里的 engine.Close，不能靠它回收窗口。 */
    xjs::HostWindowRegistry::Instance().CloseSecondary(&w);
    QString saveErr;
    if (!xjs::App::Get().engine.ExitSaved() &&
        !xjs::App::Get().engine.SaveOnExit(&saveErr, true, true) && !saveErr.isEmpty())
        ReportDbSaveFailure(saveErr, false);
    xjs::App::Get().engine.Close();
#ifdef Q_OS_WIN
    if (g_instanceChannel) {
        DestroyWindow(g_instanceChannel);
        g_instanceChannel = nullptr;
    }
    if (g_startingGuard) {
        CloseHandle(g_startingGuard);
        g_startingGuard = nullptr;
    }
    if (g_singleInstanceMutex) {
        ReleaseMutex(g_singleInstanceMutex);
        CloseHandle(g_singleInstanceMutex);
        g_singleInstanceMutex = nullptr;
    }
#endif
    return rc;
}

