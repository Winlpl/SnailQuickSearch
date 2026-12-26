/*
 * xjs_plugin_api_ui.cpp — 宿主 API 表：界面动作 / 对话框 / 线程编组
 *
 * 只接“让宿主窗口做事”的回调与 ui.* 名字 API；不碰插件清单、面板会话、
 * 文件读写与分发状态。所有原生控件仍只经 IPluginDialogPort。
 */
#include "xjs_plugin_runtime.h"
#include "xjs_path.h"
#include "xjs_plugin_dialog_port.h"
#include "xjs_plugin_window_port.h"
#include "xjs_host_window.h"
#include "xjs_host_window_registry.h"
#include "xjs_app.h"
#include "xunjieso.h"   /* xjs_db_GetEngineState 的状态枚举（本文件只读，不碰引擎句柄） */

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QString>
#include <QStringList>

#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#pragma comment(lib, "psapi.lib")
#elif defined(Q_OS_LINUX)
#include <unistd.h>
#elif defined(Q_OS_MACOS) || defined(Q_OS_MAC)
#include <libproc.h>
#include <mach/mach.h>
#include <mach/task_info.h>
#include <mach/thread_act.h>
#include <sys/proc_info.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#endif

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace xjs {
namespace {

int HostDialog(XjsPluginCtx*, const char* kind, const char* optsJson, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Runtime().DialogPort()) return XJS_PLUGIN_ERR_STATE;
    const QString k = Utf8(kind);
    const QJsonObject opts = QJsonDocument::fromJson(Utf8(optsJson).toUtf8()).object();
    const QString title = opts.value(QStringLiteral("title")).toString(QStringLiteral("选择"));
    const QString initialDir = opts.value(QStringLiteral("initialDir")).toString();
    const QString initialName = opts.value(QStringLiteral("initialName")).toString();
    QString filter;
    const QJsonArray fs = opts.value(QStringLiteral("filter")).toArray();
    for (const QJsonValue& v : fs) {
        const QJsonArray one = v.toArray();
        if (one.size() >= 2)
            filter += one.at(0).toString() + QStringLiteral(" (") + one.at(1).toString() +
                      QStringLiteral(");;");
    }
    if (filter.endsWith(QStringLiteral(";;"))) filter.chop(2);
    QJsonObject out;
    if (k == QLatin1String("save")) {
        const QString p = Runtime().DialogPort()->SaveFile(
            0, title, XjsPathJoin(initialDir, initialName), filter);
        if (!p.isEmpty()) out.insert(QStringLiteral("path"), p);
    } else if (k == QLatin1String("folder")) {
        const QString p = Runtime().DialogPort()->SelectFolder(0, title, initialDir);
        if (!p.isEmpty()) out.insert(QStringLiteral("path"), p);
    } else if (k == QLatin1String("files")) {
        const QStringList ps = Runtime().DialogPort()->OpenFiles(0, title, initialDir, filter);
        if (!ps.isEmpty()) {
            QJsonArray a;
            for (const QString& p : ps) a.append(p);
            out.insert(QStringLiteral("paths"), a);
        }
    } else {
        const QString p = Runtime().DialogPort()->OpenFile(0, title, initialDir, filter);
        if (!p.isEmpty()) out.insert(QStringLiteral("path"), p);
    }
    return BufOut(buf, cap, JsonBytes(out));
}

/* ---------------- 宿主表：界面 ---------------- */
int HostSearchSetText(XjsPluginCtx*, XjsWindowToken window, const char* kwUtf8,
                      const char* modeUtf8, int execute) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    if (modeUtf8 && *modeUtf8) {
        const int m = ModeIndex(Utf8(modeUtf8));
        if (m < 0) return XJS_PLUGIN_ERR_ARG;
        Port()->SetMode(window, m);
    }
    if (kwUtf8) {
        Port()->SetText(window, Utf8(kwUtf8));
        /* 与用户敲完回车同口径：`@档:值` 文本要先落成胶囊再搜。插件回落的
           SearchSetText("@一句话:昨天 …") 原来只留在框里，链上一颗胶囊都没有
           （quick-filters 点侧栏快捷条件实测，2026-11-30）。 */
        if (execute) Port()->CommitInlineTags(window);
    }
    if (execute) Port()->RefreshSearch(window); else Port()->UpdateWindow(window);
    return XJS_PLUGIN_OK;
}

int HostOpenFile(XjsPluginCtx*, XjsWindowToken window, int fileId, int reveal) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    return Port()->OpenFile(window, fileId, reveal != 0) ? XJS_PLUGIN_OK : XJS_PLUGIN_ERR_NOTFOUND;
}

int HostShowMainWindow(XjsPluginCtx*) {
    if (!IsUiThread()) return kUiThreadError;
    if (!HasMainWindow()) return XJS_PLUGIN_ERR_NOTFOUND;
    Port()->Activate(Runtime().MainToken());
    return XJS_PLUGIN_OK;
}

int HostToast(XjsPluginCtx*, XjsWindowToken window, const char* utf8, int type) {
    if (!IsUiThread()) return kUiThreadError;
    if (!window) window = Runtime().MainToken();
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    Port()->Toast(window, Utf8(utf8), type);
    return XJS_PLUGIN_OK;
}

int HostUiPost(XjsPluginCtx*, int (*fn)(void*), void* user, unsigned timeoutMs) {
    if (!fn) return XJS_PLUGIN_ERR_ARG;
    if (IsUiThread()) return fn(user);
    /* 不能再用 BlockingQueuedConnection：它没有超时，界面线程一旦在自绘菜单/
       原生弹层的嵌套事件循环里不处理投递，HTTP 工作线程会永久挂着，后续
       MCP 请求全部排队。这里改成“排队 + 条件变量定时等”，超时只在作业尚未
       开跑时取消；已进 fn 就等它返回，避免调用方释放 user 后回调悬垂。 */
    struct UiJob {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        bool cancelled = false;
        bool running = false;
        int rc = XJS_PLUGIN_ERR_STATE;
    };
    auto job = std::make_shared<UiJob>();
    const bool posted = QMetaObject::invokeMethod(
        qApp,
        [job, fn, user]() {
            {
                std::lock_guard<std::mutex> lk(job->mu);
                if (job->cancelled) return;
                job->running = true;
            }
            const int rc = fn(user);
            {
                std::lock_guard<std::mutex> lk(job->mu);
                job->rc = rc;
                job->done = true;
                job->running = false;
            }
            job->cv.notify_all();
        },
        Qt::QueuedConnection);
    if (!posted) return XJS_PLUGIN_ERR_STATE;
    std::unique_lock<std::mutex> lk(job->mu);
    if (timeoutMs == 0) {
        job->cv.wait(lk, [&job]() { return job->done; });
    } else if (!job->cv.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                                 [&job]() { return job->done; })) {
        /* 只在作业尚未开跑时取消；已经进了 fn 就必须等它返回，
           否则调用方的 user 数据可能已经被释放，回调再写就是悬垂。 */
        if (job->running) {
            job->cv.wait(lk, [&job]() { return job->done; });
        } else {
            job->cancelled = true;
            return XJS_PLUGIN_ERR_STATE;
        }
    }
    return job->rc;
}

int HostSummon(XjsPluginCtx*, void* hwnd) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port()) return XJS_PLUGIN_ERR_NOTFOUND;
    const XjsWindowToken token = Port()->FindByNative(reinterpret_cast<quintptr>(hwnd));
    if (!token) return XJS_PLUGIN_ERR_NOTFOUND;
    Port()->Activate(token);
    return XJS_PLUGIN_OK;
}

int HostGetSkinJson(XjsPluginCtx*, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port()) return XJS_PLUGIN_ERR_STATE;
    return BufOut(buf, cap, JsonBytes(Port()->SkinJson(Runtime().MainToken())));
}

/* 指定窗口的皮肤：v4 表尾项，与 Panel* 同口径（取用前插件先校验 host->size）。 */
int HostGetSkinJsonOf(XjsPluginCtx*, XjsWindowToken window, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port()) return XJS_PLUGIN_ERR_STATE;
    if (!window) window = Runtime().MainToken();
    return BufOut(buf, cap, JsonBytes(Port()->SkinJson(window)));
}

int ApiUiInput(XjsPluginCtx*, XjsWindowToken window, const char* title, const char* desc,
               const char* initial, const char* placeholder, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Runtime().DialogPort()) return XJS_PLUGIN_ERR_STATE;
    Q_UNUSED(placeholder);
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    bool ok = false;
    const QString text = Runtime().DialogPort()->InputText(window, Utf8(title), Utf8(desc),
                                                Utf8(initial), &ok);
    if (!ok) return 0;
    return BufOut(buf, cap, text);
}
int ApiUiConfirm(XjsPluginCtx*, XjsWindowToken window, const char* title, const char* desc,
                 const char* buttonsJson, int* pickOut) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Runtime().DialogPort()) return XJS_PLUGIN_ERR_STATE;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    QJsonArray buttons = QJsonDocument::fromJson(Utf8(buttonsJson).toUtf8()).array();
    if (buttons.isEmpty()) buttons.append(QJsonObject{{QStringLiteral("text"), QStringLiteral("确定")}});
    int pick = -1;
    const int ok = Runtime().DialogPort()->Confirm(window, Utf8(title), Utf8(desc), buttons, &pick);
    if (pickOut) *pickOut = ok ? pick : -1;
    return ok;
}

void* XJS_PLUGIN_CALL ApiPanelWidgetGet(XjsPluginCtx*, XjsWindowToken window) {
    if (!IsUiThread()) return nullptr;
    if (!Port() || !Port()->HasWindow(window)) return nullptr;
    return Port()->PanelWidget(window);
}

XjsApiPanelWidget kPanelWidgetApi = {sizeof(XjsApiPanelWidget), &ApiPanelWidgetGet};

/* ---------------- app.* 扩展: 保存 / 重建 / 体检 ---------------- */

int HostSaveDatabase(XjsPluginCtx*, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    QJsonObject o;
    Engine& eng = App::Get().engine;
    if (!eng.Ready()) {
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"), QStringLiteral("引擎未就绪"));
        return BufOut(buf, cap, JsonBytes(o));
    }
    const int st = eng.DatabaseState();
    if (st == XJS_DB_STATE_LOADING || st == XJS_DB_STATE_SCANNING) {
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("state"), st);
        o.insert(QStringLiteral("error"),
                 QStringLiteral("正在加载/扫描, 不保存半成品索引 (等空闲再存)"));
        return BufOut(buf, cap, JsonBytes(o));
    }
    QElapsedTimer timer;
    timer.start();
    QString err;
    const bool ok = eng.SaveSnapshot(&err);
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("duration_ms"), double(timer.elapsed()));
    const QString path = eng.DatabasePath();
    o.insert(QStringLiteral("path"), path);
    const QFileInfo fi(path);
    if (fi.exists()) {
        o.insert(QStringLiteral("size"), double(fi.size()));
        o.insert(QStringLiteral("mtime"), fi.lastModified().toString(Qt::ISODate));
    }
    if (!ok && !err.isEmpty()) o.insert(QStringLiteral("error"), err);
    return BufOut(buf, cap, JsonBytes(o));
}

int HostRebuildIndex(XjsPluginCtx*, const char* optsJson, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    QJsonObject in;
    if (optsJson && *optsJson) {
        const QJsonDocument doc = QJsonDocument::fromJson(Utf8(optsJson).toUtf8());
        if (doc.isObject()) in = doc.object();
    }
    QJsonObject o;
    if (!in.value(QStringLiteral("确认")).toBool(false)) {
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"), QStringLiteral("重建索引会清空现有索引: 必须显式传 确认=true"));
        return BufOut(buf, cap, JsonBytes(o));
    }
    Engine& eng = App::Get().engine;
    if (!eng.Ready()) {
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"), QStringLiteral("引擎未就绪"));
        return BufOut(buf, cap, JsonBytes(o));
    }
    /* 字段缺省同重建确认卡: 评分/大小/修改/别名开, 创建/访问/属性关 */
    static const char* const kNames[7] = { "文件评分", "文件大小", "修改时间",
                                           "创建时间", "访问时间", "文件属性", "别名" };
    bool fields[7] = { true, true, true, false, false, false, true };
    const QJsonObject fIn = in.value(QStringLiteral("字段")).toObject();
    for (int i = 0; i < 7; ++i) {
        const QString k = QString::fromUtf8(kNames[i]);
        if (fIn.contains(k)) fields[i] = fIn.value(k).toBool(fields[i]);
    }
    /* 盘符缺省 = 当前可索引盘 (显式卷根, 标准权限也能走目录递归; NULL 全盘会要求提权) */
    QStringList drives;
    const QJsonArray aIn = in.value(QStringLiteral("盘符")).toArray();
    for (const QJsonValue& v : aIn) {
        const QString s = v.toString().trimmed();
        if (s.isEmpty()) continue;
        drives << s;
    }
    if (drives.isEmpty()) {
        for (const Engine::IndexDrive& d : eng.IndexableDrives()) {
            QString p = d.path;
#ifdef Q_OS_WIN
            if (p.size() == 2 && p.at(1) == QLatin1Char(':')) p += QLatin1Char('\\');
#endif
            drives << p;
        }
    }
    if (drives.isEmpty()) {
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"), QStringLiteral("没有任何可重建的盘/路径"));
        return BufOut(buf, cap, JsonBytes(o));
    }
    /* 先验路径再清库: Clear 之后才发现路径不存在就只剩空库了 */
    QStringList normalized;
    for (const QString& p : drives) {
        QDir d(p);
        if (!d.exists()) {
            o.insert(QStringLiteral("ok"), false);
            o.insert(QStringLiteral("error"), QStringLiteral("路径不存在, 未清库: ") + p);
            return BufOut(buf, cap, JsonBytes(o));
        }
        normalized << QDir::toNativeSeparators(d.absolutePath());
    }
    QString err;
    const bool ok = eng.RebuildIndex(fields, normalized, &err);
    o.insert(QStringLiteral("ok"), ok);
    QJsonArray done;
    for (const QString& p : normalized) done.append(p);
    o.insert(QStringLiteral("drives"), done);
    QJsonObject fs;
    for (int i = 0; i < 7; ++i) fs.insert(QString::fromUtf8(kNames[i]), fields[i]);
    o.insert(QStringLiteral("fields"), fs);
    o.insert(QStringLiteral("scan_started"), ok);
    if (!ok) o.insert(QStringLiteral("error"), err);
    return BufOut(buf, cap, JsonBytes(o));
}

#ifdef Q_OS_WIN
namespace {

bool ProcessElevated() {
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION te = {};
    DWORD cb = 0;
    const bool on = ::GetTokenInformation(token, TokenElevation, &te, sizeof(te), &cb) != FALSE &&
                    te.TokenIsElevated != 0;
    ::CloseHandle(token);
    return on;
}

int ProcessThreadCount() {
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    THREADENTRY32 te = {};
    te.dwSize = sizeof(te);
    int n = 0;
    const DWORD pid = ::GetCurrentProcessId();
    if (::Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid) ++n;
        } while (::Thread32Next(snap, &te));
    }
    ::CloseHandle(snap);
    return n;
}

QString CrashDirPath() {
    wchar_t d[MAX_PATH] = {};
    DWORD n = ::GetEnvironmentVariableW(L"XJS_QT_CRASH_DIR", d, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        n = ::GetEnvironmentVariableW(L"LOCALAPPDATA", d, MAX_PATH);
        if (n > 0 && n < MAX_PATH)
            return QString::fromWCharArray(d) + QStringLiteral("\\蜗牛快搜\\crash");
        return QString();
    }
    return QString::fromWCharArray(d);
}

} // namespace
#elif defined(Q_OS_LINUX) || defined(Q_OS_MACOS) || defined(Q_OS_MAC)
namespace {

bool ProcessElevated() { return ::geteuid() == 0; }

QString CrashDirPath() {
    const QString env = qEnvironmentVariable("XJS_QT_CRASH_DIR");
    if (!env.isEmpty()) return env;
#if defined(Q_OS_MACOS) || defined(Q_OS_MAC)
    return QDir::homePath() + QStringLiteral("/Library/Logs/蜗牛快搜/crash");
#else
    const QString state = qEnvironmentVariable("XDG_STATE_HOME");
    if (!state.isEmpty()) return state + QStringLiteral("/蜗牛快搜/crash");
    return QDir::homePath() + QStringLiteral("/.local/state/蜗牛快搜/crash");
#endif
}

#ifdef Q_OS_LINUX
QString ReadProcText(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.readAll());
}

/* /proc/<pid>/status 里以 kB 计的数字字段；找不到返回 -1。 */
qint64 StatusKb(const QString& status, const char* key) {
    const QString k = QString::fromLatin1(key);
    for (const QString& line : status.split(QLatin1Char('\n'))) {
        if (!line.startsWith(k)) continue;
        const QString v = line.section(QLatin1Char(':'), 1).trimmed();
        bool ok = false;
        const qint64 n = v.split(QLatin1Char(' '), Qt::SkipEmptyParts).value(0).toLongLong(&ok);
        return ok ? n : -1;
    }
    return -1;
}

/* /proc/self/stat 第 22 字段是进程启动时的 boot ticks；用 /proc/uptime 反推运行秒数。
   已核对 /proc/self/stat 字段序号：comm 右括号之后的 tokens[0] = state(3)，starttime 是 22。 */
double LinuxUptimeSeconds() {
    QFile stat(QStringLiteral("/proc/self/stat"));
    if (!stat.open(QIODevice::ReadOnly)) return -1;
    const QString s = QString::fromUtf8(stat.readAll());
    const int close = s.lastIndexOf(QLatin1Char(')'));
    if (close < 0) return -1;
    const QStringList f = s.mid(close + 1).trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (f.size() <= 19) return -1;
    bool ok = false;
    const qint64 startTicks = f.at(19).toLongLong(&ok);
    if (!ok) return -1;

    QFile uptime(QStringLiteral("/proc/uptime"));
    if (!uptime.open(QIODevice::ReadOnly)) return -1;
    const QString up = QString::fromUtf8(uptime.readAll()).trimmed()
                           .section(QLatin1Char(' '), 0, 0);
    bool ok2 = false;
    const double boot = up.toDouble(&ok2);
    if (!ok2) return -1;
    const long hz = ::sysconf(_SC_CLK_TCK);
    if (hz <= 0) return -1;
    const double sec = boot - double(startTicks) / double(hz);
    return sec >= 0 ? sec : -1;
}

QString LinuxCommandLine() {
    QFile f(QStringLiteral("/proc/self/cmdline"));
    if (!f.open(QIODevice::ReadOnly)) return QString();
    QByteArray b = f.readAll();
    b.replace('\0', ' ');
    return QString::fromUtf8(b).trimmed();
}

/* smaps_rollup 的 Private_Clean + Private_Dirty 才是真正私有页；
   旧内核没有这个文件时退回 VmData（近似值）。 */
qint64 LinuxPrivateBytes() {
    QFile f(QStringLiteral("/proc/self/smaps_rollup"));
    if (f.open(QIODevice::ReadOnly)) {
        const QString text = QString::fromUtf8(f.readAll());
        qint64 sum = 0;
        bool any = false;
        for (const QString& line : text.split(QLatin1Char('\n'))) {
            if (!line.startsWith(QStringLiteral("Private_Clean:")) &&
                !line.startsWith(QStringLiteral("Private_Dirty:")))
                continue;
            const QString v = line.section(QLatin1Char(':'), 1).trimmed();
            bool ok = false;
            const qint64 kb = v.split(QLatin1Char(' '), Qt::SkipEmptyParts).value(0).toLongLong(&ok);
            if (ok) {
                sum += kb * 1024;
                any = true;
            }
        }
        if (any) return sum;
    }
    const qint64 dataKb = StatusKb(ReadProcText(QStringLiteral("/proc/self/status")), "VmData:");
    return dataKb > 0 ? dataKb * 1024 : 0;
}
#endif // Q_OS_LINUX

#if defined(Q_OS_MACOS) || defined(Q_OS_MAC)
QString MacCommandLine() {
    return QCoreApplication::arguments().join(QLatin1Char(' '));
}

double MacUptimeSeconds() {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, int(::getpid())};
    struct kinfo_proc info = {};
    size_t len = sizeof(info);
    if (::sysctl(mib, 4, &info, &len, nullptr, 0) != 0 || len == 0) return -1;
    const time_t start = info.kp_proc.p_starttime.tv_sec;
    const time_t now = ::time(nullptr);
    return start > 0 && now >= start ? double(now - start) : -1;
}

void MacMemory(quint64* working, quint64* privateBytes) {
    mach_task_basic_info_data_t basic = {};
    mach_msg_type_number_t bc = MACH_TASK_BASIC_INFO_COUNT;
    if (::task_info(::mach_task_self(), MACH_TASK_BASIC_INFO,
                    reinterpret_cast<task_info_t>(&basic), &bc) == KERN_SUCCESS)
        *working = basic.resident_size;

    task_vm_info_data_t vm = {};
    mach_msg_type_number_t vc = TASK_VM_INFO_COUNT;
    if (::task_info(::mach_task_self(), TASK_VM_INFO,
                    reinterpret_cast<task_info_t>(&vm), &vc) == KERN_SUCCESS) {
        if (*working == 0) *working = vm.resident_size;
        *privateBytes = vm.phys_footprint;
    }
}

int MacThreadCount() {
    struct proc_taskinfo ti = {};
    if (::proc_pidinfo(::getpid(), PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) ==
            static_cast<int>(sizeof(ti)) &&
        ti.pti_threadnum > 0)
        return int(ti.pti_threadnum);

    mach_port_t task = ::mach_task_self();
    thread_act_array_t list = nullptr;
    mach_msg_type_number_t n = 0;
    if (::task_threads(task, &list, &n) == KERN_SUCCESS) {
        const int count = int(n);
        ::vm_deallocate(task, reinterpret_cast<vm_address_t>(list),
                        n * sizeof(thread_act_t));
        return count;
    }
    return 0;
}

int MacHandleCount() {
    const int bytes = ::proc_pidinfo(::getpid(), PROC_PIDLISTFDS, 0, nullptr, 0);
    if (bytes <= 0) return 0;
    return bytes / int(sizeof(struct proc_fdinfo));
}
#endif // Q_OS_MACOS

} // namespace
#endif

int HostProcessInfo(XjsPluginCtx*, char* buf, int cap) {
    QJsonObject o;
    Engine& eng = App::Get().engine;
    o.insert(QStringLiteral("pid"), double(QCoreApplication::applicationPid()));
    o.insert(QStringLiteral("app_version"), QCoreApplication::applicationVersion());
    o.insert(QStringLiteral("engine_version"), eng.Version());
    o.insert(QStringLiteral("engine_state"), eng.DatabaseState());
    o.insert(QStringLiteral("file_count"), double(eng.FileCount()));
    o.insert(QStringLiteral("exe"), QCoreApplication::applicationFilePath());
    o.insert(QStringLiteral("cwd"), QDir::currentPath());
    o.insert(QStringLiteral("db_path"), eng.DatabasePath());
    const QFileInfo dbfi(eng.DatabasePath());
    if (dbfi.exists()) {
        o.insert(QStringLiteral("db_size"), double(dbfi.size()));
        o.insert(QStringLiteral("db_mtime"), dbfi.lastModified().toString(Qt::ISODate));
    } else {
        o.insert(QStringLiteral("db_size"), 0.0);
    }
#ifdef Q_OS_WIN
    o.insert(QStringLiteral("platform"), QStringLiteral("windows"));
    o.insert(QStringLiteral("elevated"), ProcessElevated());
    o.insert(QStringLiteral("command_line"), QString::fromWCharArray(::GetCommandLineW()));
    {
        FILETIME created = {}, exited = {}, kernel = {}, user = {};
        if (::GetProcessTimes(::GetCurrentProcess(), &created, &exited, &kernel, &user)) {
            FILETIME now = {};
            ::GetSystemTimeAsFileTime(&now);
            ULARGE_INTEGER a = {}, b = {};
            a.LowPart = created.dwLowDateTime;
            a.HighPart = created.dwHighDateTime;
            b.LowPart = now.dwLowDateTime;
            b.HighPart = now.dwHighDateTime;
            o.insert(QStringLiteral("uptime_s"),
                     b.QuadPart > a.QuadPart ? double(b.QuadPart - a.QuadPart) / 10000000.0 : 0.0);
        }
    }
    {
        PROCESS_MEMORY_COUNTERS_EX pmc = {};
        if (::GetProcessMemoryInfo(::GetCurrentProcess(),
                                   reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
            o.insert(QStringLiteral("memory_working_set"), double(pmc.WorkingSetSize));
            o.insert(QStringLiteral("memory_private"), double(pmc.PrivateUsage));
        }
    }
    {
        DWORD handles = 0;
        if (::GetProcessHandleCount(::GetCurrentProcess(), &handles))
            o.insert(QStringLiteral("handles"), double(handles));
    }
    o.insert(QStringLiteral("threads"), double(ProcessThreadCount()));
    o.insert(QStringLiteral("gdi_objects"), double(::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS)));
    o.insert(QStringLiteral("user_objects"), double(::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS)));
    o.insert(QStringLiteral("crash_dir"), CrashDirPath());
#elif defined(Q_OS_LINUX)
    o.insert(QStringLiteral("platform"), QStringLiteral("linux"));
    o.insert(QStringLiteral("elevated"), ProcessElevated());
    {
        const QString cl = LinuxCommandLine();
        if (!cl.isEmpty()) o.insert(QStringLiteral("command_line"), cl);
    }
    {
        const double up = LinuxUptimeSeconds();
        if (up >= 0) o.insert(QStringLiteral("uptime_s"), up);
    }
    {
        const QString status = ReadProcText(QStringLiteral("/proc/self/status"));
        const qint64 rssKb = StatusKb(status, "VmRSS:");
        if (rssKb > 0) o.insert(QStringLiteral("memory_working_set"), double(rssKb * 1024));
        const qint64 priv = LinuxPrivateBytes();
        if (priv > 0) o.insert(QStringLiteral("memory_private"), double(priv));
        const qint64 threads = StatusKb(status, "Threads:");
        if (threads > 0) o.insert(QStringLiteral("threads"), double(threads));
    }
    {
        const int handles = QDir(QStringLiteral("/proc/self/fd"))
                                .entryList(QDir::NoDotAndDotDot | QDir::AllEntries)
                                .size();
        if (handles > 0) o.insert(QStringLiteral("handles"), double(handles));
    }
    o.insert(QStringLiteral("crash_dir"), CrashDirPath());
#elif defined(Q_OS_MACOS) || defined(Q_OS_MAC)
    o.insert(QStringLiteral("platform"), QStringLiteral("macos"));
    o.insert(QStringLiteral("elevated"), ProcessElevated());
    {
        const QString cl = MacCommandLine();
        if (!cl.isEmpty()) o.insert(QStringLiteral("command_line"), cl);
    }
    {
        const double up = MacUptimeSeconds();
        if (up >= 0) o.insert(QStringLiteral("uptime_s"), up);
    }
    {
        quint64 working = 0, priv = 0;
        MacMemory(&working, &priv);
        if (working > 0) o.insert(QStringLiteral("memory_working_set"), double(working));
        if (priv > 0) o.insert(QStringLiteral("memory_private"), double(priv));
    }
    {
        const int threads = MacThreadCount();
        if (threads > 0) o.insert(QStringLiteral("threads"), double(threads));
    }
    {
        const int handles = MacHandleCount();
        if (handles > 0) o.insert(QStringLiteral("handles"), double(handles));
    }
    o.insert(QStringLiteral("crash_dir"), CrashDirPath());
#else
    o.insert(QStringLiteral("platform"), QStringLiteral("unknown"));
    o.insert(QStringLiteral("elevated"), false);
#endif
    return BufOut(buf, cap, JsonBytes(o));
}

/* app.quit: 正常退出 (置退出标志 + 停事件循环); 主窗不在 (极早期/已销毁) 就直接退事件循环。
   aboutToQuit 与 main 清理照旧保存数据库, 与托盘「退出程序」完全同一条路。 */
int HostAppQuit(XjsPluginCtx*) {
    if (!IsUiThread()) return kUiThreadError;
    if (XjsHostWindow* w = HostWindowRegistry::Instance().Main()) {
        w->RequestQuit();
    } else {
        QApplication::quit();
    }
    return XJS_PLUGIN_OK;
}

const pluginapi::QueryBinding kUiQueries[] = {
    {XJS_API_UI_INPUT, reinterpret_cast<void*>(&ApiUiInput)},
    {XJS_API_UI_CONFIRM, reinterpret_cast<void*>(&ApiUiConfirm)},
    {XJS_API_UI_POST, reinterpret_cast<void*>(&HostUiPost)},
    {XJS_API_PANEL_WIDGET, reinterpret_cast<void*>(&kPanelWidgetApi)},
    {XJS_API_APP_QUIT, reinterpret_cast<void*>(&HostAppQuit)},
    {XJS_API_APP_SAVE_DATABASE, reinterpret_cast<void*>(&HostSaveDatabase)},
    {XJS_API_APP_REBUILD_INDEX, reinterpret_cast<void*>(&HostRebuildIndex)},
    {XJS_API_APP_PROCESS_INFO, reinterpret_cast<void*>(&HostProcessInfo)},
};

} // namespace

namespace pluginapi {

void FillUiApi(XjsPluginHost* h) {
    h->DialogJson = &HostDialog;
    h->SearchSetText = &HostSearchSetText;
    h->OpenFile = &HostOpenFile;
    h->ShowMainWindow = &HostShowMainWindow;
    h->Toast = &HostToast;
    h->Summon = &HostSummon;
    h->GetSkinJson = &HostGetSkinJson;
    h->GetSkinJsonOf = &HostGetSkinJsonOf;
}

const QueryBinding* UiQueries(int* count) {
    *count = int(sizeof(kUiQueries) / sizeof(kUiQueries[0]));
    return kUiQueries;
}

} // namespace pluginapi
} // namespace xjs
