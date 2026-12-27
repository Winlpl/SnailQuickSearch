#include "xjs_host_window_registry.h"

#include <QCoreApplication>
#include <QEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>

#include "xjs_host_window.h"
#include "xjs_data_change.h"
#include "xjs_path_rule.h"
#include "xunjieso.h"

namespace xjs {

/* 同步线程（引擎读锁内）：解析 JSON 后直接在线程内完成 Hub 记账/订阅过滤（锁内只做
   有界日志与路径前缀匹配，不碰 Qt 窗口/不等待 UI）；仅当宿主窗口需要知道这条
   新建/修改/重命名路径时，塞进线程安全待刷队列，UI 线程按批排空，避免逐条投递。 */
static int SyncAfterTrampoline(void*, ::xjs_engine*, const char* json) {
    if (!json || !*json) return 0;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(json));
    if (!doc.isObject()) return 0;
    const QJsonObject o = doc.object();
    DataChangeHub::Instance().IngestEngineSyncObject(o);

    const int kind = o.value(QStringLiteral("变化类型")).toInt(0);
    if (kind != XJS_SYNC_CHANGE_CREATE && kind != XJS_SYNC_CHANGE_MODIFY &&
        kind != XJS_SYNC_CHANGE_RENAME) {
        return 0;   /* 删除类不在这里处理：结果集收缩走 CHANGE / RefreshAfterSync */
    }
    QString p = o.value(QStringLiteral("路径")).toString();
    if (p.isEmpty()) p = o.value(QStringLiteral("旧路径")).toString();
    if (!p.isEmpty()) HostWindowRegistry::Instance().QueueSyncDirtyPath(p);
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
    /* 盘移除：索引可能整盘清掉，按整代失效通知插件/脚本（epoch 递增，下次拉取 full=true）。 */
    if (kind == XJS_EVENT_SYNC_PARTITION_REMOVED)
        DataChangeHub::Instance().ResetEpoch(QStringLiteral("partition"));
    /* 只交给主窗：它持有 App 全局引擎；共享窗各有自己的结果对象，重复执行会把
       同一块盘扫多次。删索引/扫盘的结果变化仍由引擎的结果事件广播到各窗。 */
    if (XjsHostWindow* w = Main()) w->OnDriveChange(kind, drive);
}

void HostWindowRegistry::QueueSyncDirtyPath(const QString& path) {
    if (path.isEmpty()) return;
    QCoreApplication* app = QCoreApplication::instance();
    if (!app) return;
    bool post = false;
    {
        QMutexLocker lk(&m_syncMu);
        /* 不再按 64 条截断：超过上限时静默丢弃的修改/重命名路径不会进任何窗口的
           脏集合，数量不变的同步风暴里那些行会一直显示旧大小/旧名。去重改用 QSet
           保持 O(1)，UI 排空队列后一起清空。 */
        if (!m_syncPendingSet.contains(path)) {
            m_syncPendingSet.insert(path);
            m_syncPendingPaths.append(path);
        }
        if (!m_syncDrainPosted) {
            m_syncDrainPosted = true;
            post = true;
        }
    }
    if (!post) return;
    const bool ok = QMetaObject::invokeMethod(
        app, [this] { DrainPendingSyncPaths(); }, Qt::QueuedConnection);
    if (!ok) {
        QMutexLocker lk(&m_syncMu);
        m_syncDrainPosted = false;
    }
}

void HostWindowRegistry::DrainPendingSyncPaths() {
    QStringList paths;
    {
        QMutexLocker lk(&m_syncMu);
        paths.swap(m_syncPendingPaths);
        m_syncPendingSet.clear();
        m_syncDrainPosted = false;
    }
    if (paths.isEmpty()) return;
    for (const QString& p : paths) BroadcastSyncPath(p);
}

void HostWindowRegistry::BroadcastSyncPath(const QString& path) {
    if (path.isEmpty()) return;
    for (XjsHostWindow* w : All()) {
        if (w) w->OnSyncPath(path);
    }
}

void HostWindowRegistry::BroadcastSyncAfter(const QString& json) {
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isObject()) return;
    const QJsonObject o = doc.object();
    DataChangeHub::Instance().IngestEngineSyncObject(o);
    const int kind = o.value(QStringLiteral("变化类型")).toInt(0);
    if (kind != XJS_SYNC_CHANGE_CREATE && kind != XJS_SYNC_CHANGE_MODIFY &&
        kind != XJS_SYNC_CHANGE_RENAME) {
        return;
    }
    QString p = o.value(QStringLiteral("路径")).toString();
    if (p.isEmpty()) p = o.value(QStringLiteral("旧路径")).toString();
    BroadcastSyncPath(p);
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
    DataChangeHub::Instance().ResetEpoch(QStringLiteral("rebuild"));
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
