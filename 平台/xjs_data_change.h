#pragma once
/*
 * xjs_data_change.h — 宿主统一数据变更中心
 *
 * 引擎 SYNC_AFTER、盘变化、重建/清库等数据变化统一在这里归一：
 *   - 单调 revision + epoch（整代标识）
 *   - 有界变更日志（插件/脚本按游标拉取，溢出或跳号自动降级 full=true）
 *   - 插件级订阅域（data.watch）：无订阅或新变化不命中任何订阅域时，只记日志不调度、不派发
 *   - 命中订阅域的变化按 quiet 窗口合并；持续同步风暴受 max-delay 与最小派发间隔约束，
 *     不会每来一条文件同步事件就推一次
 *   - settle 后只向仍命中订阅域的插件派发一次 XJS_PLUGIN_EVT_SYNC（未注册/无脚本订阅不推送）；插件按游标拉变化
 *
 * 线程约定：
 *   - IngestEngineSyncJson / IngestEngineSyncObject / PublishHostChange / ResetEpoch /
 *     SetWatch 可在任意线程直接调用：解析、日志和订阅匹配都在调用线程内加锁完成，
 *     不逐条投递 UI；只有“首次命中订阅域”才合并投递一次 UI 唤醒（用于定时 settle）。
 *   - 插件禁用/卸载时宿主调用 RemoveSubscriber 集中清理订阅域；插件回调仍在 UI 线程派发。
 *   - VersionJson / ChangesSinceJson 任意线程可调（锁内拷贝快照，锁外拼 JSON）。
 */
#include <QHash>
#include <QJsonObject>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <deque>

namespace xjs {

struct DataChangeRecord {
    qint64 revision = 0;        // 宿主统一修订号（从 1 递增）
    qint64 engineRevision = 0;  // 引擎 SYNC_AFTER 修订号（宿主自身变化为 0）
    QString type;               // create / modify / delete / rename / reset
    QString reason;             // sync / host / gap / rebuild / partition / clear / rescan
    QString path;
    QString oldPath;            // rename 旧路径
    bool isDir = false;
    bool subtree = false;       // 目录删除/重命名：整棵子树语义
    qint64 id = -1;
    qint64 deletedCount = 0;
    QVector<qint64> deletedIds; // 仅删除事件，引擎最多回传 256 条
    bool deletedIdsTruncated = false;
    qint64 sizeBefore = -1;
    qint64 sizeAfter = -1;
    QString normPath;           // 归一化路径（小写、正斜杠），供订阅匹配复用
    QString normOldPath;
};

class DataChangeHub {
public:
    static DataChangeHub& Instance();

    // 引擎 SYNC_AFTER JSON 入口（任意线程；直接在调用线程完成解析与记账）。
    void IngestEngineSyncJson(const QString& json);
    // 已解析的引擎 SYNC_AFTER 对象入口（任意线程；调用方复用解析结果时使用）。
    void IngestEngineSyncObject(const QJsonObject& o);
    // 宿主自身发起的变更（任意线程）：例如别名/评分/删除/改名等未经过磁盘同步的变化。
    void PublishHostChange(const QString& type, const QString& path, const QString& oldPath,
                           bool isDir, const QString& reason = QStringLiteral("host"));
    // 整代失效（重建/清库/盘移除/加载等）：epoch++、清日志、settle 后通知全量刷新。
    void ResetEpoch(const QString& reason);

    // 插件级订阅域（覆盖式；任意线程可调，直接加锁更新）：
    //   enabled=false 取消订阅；all=true 订阅全部；roots 是关心的目录/文件路径根
    //   （大小写不敏感、斜杠归一；变化路径或旧路径在根下、或根在变化的目录子树下都算命中）。
    //   sinceEpoch/sinceRevision >= 0 表示订阅者已处理到的游标；若该游标之后已有命中变化，
    //   会补一次 settle 派发（防止搜索与订阅注册之间的变化被漏掉）。
    void SetWatch(const QString& subscriber, bool enabled, bool all, const QStringList& roots,
                  qint64 sinceEpoch = -1, qint64 sinceRevision = -1);
    // 插件禁用/卸载时集中移除该插件的订阅域，防止已卸载插件残留 watcher 或再收到 SYNC。
    void RemoveSubscriber(const QString& subscriber);

    // 任意线程可调：{"epoch":N,"revision":N}
    QJsonObject VersionJson() const;
    // 任意线程可调：从 (epoch, revision) 拉取后续变化；溢出/跳号/旧代返回 full=true。
    QJsonObject ChangesSinceJson(qint64 epoch, qint64 revision, int limit) const;

private:
    struct WatchScope {
        bool all = false;
        QStringList roots;   // 已归一化（小写、正斜杠、去尾斜杠）
    };

    DataChangeHub() = default;
    void AppendRecordLocked(const DataChangeRecord& rec);
    qint64 AppendResetLocked(const QString& reason);
    bool RecordMatchesScope(const DataChangeRecord& rec, const WatchScope& scope) const;
    bool AnyWatcherMatchesRecordLocked(const DataChangeRecord& rec) const;
    bool CollectWatchersForPendingLocked(QStringList* subscriberIds) const;
    void MarkDirtyLocked(qint64 firstRev, qint64 now);
    void ScheduleSettleTimer();
    void OnSettleTimer();
    void DispatchNow(const QStringList& subscriberIds);

    mutable QMutex m_mu;
    qint64 m_epoch = 1;
    qint64 m_revision = 0;
    qint64 m_lastEngineRevision = 0;
    std::deque<DataChangeRecord> m_log;   // 有界，按 revision 升序；O(1) 首尾裁剪
    QHash<QString, WatchScope> m_watchers;   // pluginId → 订阅域

    bool m_dirtySinceDispatch = false;
    bool m_settleScheduled = false;
    qint64 m_firstDirtyMs = 0;
    qint64 m_lastDirtyMs = 0;
    qint64 m_pendingFromRev = 0;   // 当前 dirty 批次最早记录的修订号（含）
    qint64 m_lastDispatchMs = 0;   // 上次派发时刻（最小派发间隔节流）
};

} // namespace xjs