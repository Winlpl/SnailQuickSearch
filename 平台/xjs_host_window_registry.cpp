#include "xjs_host_window_registry.h"

#include <QCoreApplication>
#include <QEvent>

#include "xjs_host_window.h"
#include "xunjieso.h"

namespace xjs {

/* 同步线程（引擎读锁内）唯一动作：把这一条变化 JSON 拷出来排队。
   回调内禁止写库/等待引擎锁，也不能碰注册表（QVector 只在 UI 线程动）。 */
static int SyncAfterTrampoline(void*, ::xjs_engine*, const char* json) {
    const QByteArray copy(json ? json : "");
    if (copy.isEmpty()) return 0;
    QCoreApplication* app = QCoreApplication::instance();
    if (!app) return 0;
    QMetaObject::invokeMethod(
        app, [copy] {
            HostWindowRegistry::Instance().BroadcastSyncAfter(QString::fromUtf8(copy));
        },
        Qt::QueuedConnection);
    return 0;
}

void HostWindowRegistry::InstallSyncAfter(::xjs_engine* engine) {
    if (!engine) return;
    ::xjs_SetCallback(engine, XJS_EVENT_SYNC_AFTER,
                      reinterpret_cast<const void*>(&SyncAfterTrampoline), nullptr);
}

/* 盘变化回调同样只做一次 JSON/文本拷贝 + 排队：回调在引擎同步线程、引擎读锁内，
   禁止写库/等待锁/碰注册表。事件本身只带盘符文本（"E:"）。 */
static int PostDriveChange(int kind, const char* drive) {
    const QString d = QString::fromUtf8(drive ? drive : "");
    if (d.isEmpty()) return 0;
    QCoreApplication* app = QCoreApplication::instance();
    if (!app) return 0;
    QMetaObject::invokeMethod(
        app, [kind, d] {
            HostWindowRegistry::Instance().BroadcastDriveChange(kind, d);
        },
        Qt::QueuedConnection);
    return 0;
}

static int DriveAddedTrampoline(void*, ::xjs_engine*, const char* drive) {
    return PostDriveChange(XJS_EVENT_SYNC_PARTITION_ADDED, drive);
}

static int DriveRemovedTrampoline(void*, ::xjs_engine*, const char* drive) {
    return PostDriveChange(XJS_EVENT_SYNC_PARTITION_REMOVED, drive);
}

void HostWindowRegistry::InstallDriveWatch(::xjs_engine* engine) {
    if (!engine) return;
    ::xjs_SetCallback(engine, XJS_EVENT_SYNC_PARTITION_ADDED,
                      reinterpret_cast<const void*>(&DriveAddedTrampoline), nullptr);
    ::xjs_SetCallback(engine, XJS_EVENT_SYNC_PARTITION_REMOVED,
                      reinterpret_cast<const void*>(&DriveRemovedTrampoline), nullptr);
}

void HostWindowRegistry::BroadcastDriveChange(int kind, const QString& drive) {
    /* 只交给主窗：它持有 App 全局引擎；共享窗各有自己的结果对象，重复执行会把
       同一块盘扫多次。删索引/扫盘的结果变化仍由引擎的结果事件广播到各窗。 */
    if (XjsHostWindow* w = Main()) w->OnDriveChange(kind, drive);
}

void HostWindowRegistry::BroadcastSyncAfter(const QString& json) {
    for (XjsHostWindow* w : All()) {
        if (w) w->OnSyncAfter(json);
    }
}

HostWindowRegistry& HostWindowRegistry::Instance() {
    static HostWindowRegistry registry;
    return registry;
}

void HostWindowRegistry::Add(XjsHostWindow* window) {
    if (window && !m_windows.contains(window)) m_windows.push_back(window);
}

void HostWindowRegistry::Remove(XjsHostWindow* window) {
    m_windows.removeOne(window);
}

QVector<XjsHostWindow*> HostWindowRegistry::All() const {
    return m_windows;
}

int HostWindowRegistry::PendingSearchIcons() const {
    int sum = 0;
    for (XjsHostWindow* w : m_windows) sum += w->PendingSearchIconCount();
    return sum;
}

QString HostWindowRegistry::MainSearchText() const {
    if (XjsHostWindow* w = Main()) return w->Window().Text();
    return QString();
}

void HostWindowRegistry::ResetAfterIndexRebuild() {
    for (XjsHostWindow* w : All()) w->ResetAfterIndexRebuild();
}

XjsHostWindow* HostWindowRegistry::Main() const {
    for (XjsHostWindow* w : m_windows)
        if (w && w->ProfileId() == QLatin1String("main")) return w;
    return nullptr;
}

XjsHostWindow* HostWindowRegistry::ByProfileId(const QString& id) const {
    for (XjsHostWindow* w : m_windows)
        if (w && w->ProfileId() == id) return w;
    return nullptr;
}

void HostWindowRegistry::UpdateAll() {
    for (XjsHostWindow* w : m_windows) {
        if (w) w->update();
    }
}

void HostWindowRegistry::BroadcastWritesLanded() {
    for (XjsHostWindow* w : m_windows) {
        if (!w) continue;
        w->Window().ClearRowCache();
        /* 评分落库会让引擎结果对象原地重排（默认按文件评分降序）：宿主选中/焦点是行号制，
           不按文件ID归位就会停在旧行号上显示成另一个文件。RefreshAfterSync 在数量不变
           时靠 SelectionDrifted 识别错行并按文件ID重映射选中/焦点/滚动。 */
        w->RefreshAfterSync();
        w->update();
    }
}

void HostWindowRegistry::CloseSecondary(XjsHostWindow* keep) {
    for (XjsHostWindow* w : All()) {
        if (w && w != keep) w->close();
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

} // namespace xjs
