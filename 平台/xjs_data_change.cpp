#include "xjs_data_change.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QMetaObject>
#include <QMutexLocker>
#include <QThread>
#include <QTimer>
#include <QVector>

#include "xjs_plugin_host.h"
#include "xunjieso.h"

namespace xjs {
namespace {

constexpr int kLogCapacity = 8192;      // 变更日志上限；插件一次可合并拉取的批量上限与之对齐，覆盖不到的旧游标降级 full
constexpr qint64 kQuietMs = 300;        // 最后一次命中变化后的静默窗口（用户操作仍能快速刷新）
constexpr qint64 kMaxDelayMs = 1500;    // 持续同步风暴下最长延迟（合并批量，不逐条推送）
constexpr qint64 kMinDispatchGapMs = 1200;  // 两次派发最小间隔；避免风暴期高频唤醒插件
constexpr int kDefaultChangeLimit = 256;
constexpr int kMaxChangeLimit = 1000;

qint64 IntField(const QJsonObject& o, const QString& key, qint64 def = -1) {
    const auto it = o.constFind(key);
    if (it == o.constEnd() || !it->isDouble()) return def;
    return static_cast<qint64>(it->toDouble());
}

bool BoolField(const QJsonObject& o, const QString& key, bool def = false) {
    const auto it = o.constFind(key);
    if (it == o.constEnd() || !it->isBool()) return def;
    return it->toBool();
}

QString StringField(const QJsonObject& o, const QString& key) {
    const auto it = o.constFind(key);
    if (it == o.constEnd() || !it->isString()) return QString();
    return it->toString();
}

QString TypeName(int kind) {
    switch (kind) {
    case XJS_SYNC_CHANGE_CREATE: return QStringLiteral("create");
    case XJS_SYNC_CHANGE_DELETE: return QStringLiteral("delete");
    case XJS_SYNC_CHANGE_MODIFY: return QStringLiteral("modify");
    case XJS_SYNC_CHANGE_RENAME: return QStringLiteral("rename");
    default: return QString();
    }
}

QJsonObject ChangeJson(const DataChangeRecord& r) {
    QJsonObject o;
    o.insert(QStringLiteral("rev"), static_cast<double>(r.revision));
    o.insert(QStringLiteral("type"), r.type);
    o.insert(QStringLiteral("reason"), r.reason);
    if (!r.path.isEmpty()) o.insert(QStringLiteral("path"), r.path);
    if (!r.oldPath.isEmpty()) o.insert(QStringLiteral("oldPath"), r.oldPath);
    o.insert(QStringLiteral("isDir"), r.isDir);
    if (r.subtree) o.insert(QStringLiteral("subtree"), true);
    if (r.id >= 0) o.insert(QStringLiteral("id"), static_cast<double>(r.id));
    if (r.type == QLatin1String("delete")) {
        o.insert(QStringLiteral("deletedCount"), static_cast<double>(r.deletedCount));
        if (!r.deletedIds.isEmpty()) {
            QJsonArray a;
            for (qint64 id : r.deletedIds) a.append(static_cast<double>(id));
            o.insert(QStringLiteral("deletedIds"), a);
        }
        if (r.deletedIdsTruncated) o.insert(QStringLiteral("deletedIdsTruncated"), true);
    }
    if (r.sizeBefore >= 0) o.insert(QStringLiteral("sizeBefore"), static_cast<double>(r.sizeBefore));
    if (r.sizeAfter >= 0) o.insert(QStringLiteral("sizeAfter"), static_cast<double>(r.sizeAfter));
    return o;
}

/* 订阅域路径归一：小写、正斜杠、去尾斜杠（保留 POSIX 根 "/"）。 */
QString NormalizeWatchPath(QString s) {
    s = s.trimmed();
    if (s.isEmpty()) return QString();
    s.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (s.size() > 1 && s.endsWith(QLatin1Char('/'))) s.chop(1);
    return s.toLower();
}

/* 双向前缀匹配：p 在 root 下，或 root 在 p 下（父目录整棵删除/重命名）。
   边界必须落在 '/' 上，避免 D:\abc 误命中 D:\abcdef。 */
bool PathInRoot(const QString& p, const QString& root) {
    if (p.isEmpty() || root.isEmpty()) return false;
    if (p == root) return true;
    if (root == QLatin1String("/")) return p.startsWith(QLatin1Char('/'));
    if (p.size() > root.size() && p.startsWith(root) && p.at(root.size()) == QLatin1Char('/'))
        return true;
    if (root.size() > p.size() && root.startsWith(p) && root.at(p.size()) == QLatin1Char('/'))
        return true;
    return false;
}

} // namespace

DataChangeHub& DataChangeHub::Instance() {
    static DataChangeHub hub;
    return hub;
}

void DataChangeHub::AppendRecordLocked(const DataChangeRecord& recIn) {
    DataChangeRecord rec = recIn;
    rec.revision = ++m_revision;
    m_log.push_back(std::move(rec));
    while (static_cast<int>(m_log.size()) > kLogCapacity) m_log.pop_front();
}

qint64 DataChangeHub::AppendResetLocked(const QString& reason) {
    const qint64 newRev = ++m_revision;
    m_log.clear();
    DataChangeRecord rec;
    rec.revision = newRev;
    rec.type = QStringLiteral("reset");
    rec.reason = reason;
    rec.subtree = true;
    m_log.push_back(std::move(rec));
    return newRev;
}

bool DataChangeHub::RecordMatchesScope(const DataChangeRecord& rec, const WatchScope& scope) const {
    if (scope.all) return true;
    if (rec.type == QLatin1String("reset")) return true;
    if (scope.roots.isEmpty()) return false;
    for (const QString& root : scope.roots) {
        if (PathInRoot(rec.normPath, root) || PathInRoot(rec.normOldPath, root)) return true;
    }
    return false;
}

bool DataChangeHub::AnyWatcherMatchesRecordLocked(const DataChangeRecord& rec) const {
    if (m_watchers.isEmpty()) return false;
    for (auto it = m_watchers.constBegin(); it != m_watchers.constEnd(); ++it) {
        if (RecordMatchesScope(rec, it.value())) return true;
    }
    return false;
}

/* 收集当前仍对 dirty 批次感兴趣且仍有活动订阅的插件 id。
   只给这些插件派发 SYNC：未注册订阅或已撤掉订阅（没有脚本在跑）的插件一条都不收。 */
bool DataChangeHub::CollectWatchersForPendingLocked(QStringList* subscriberIds) const {
    if (!subscriberIds) return false;
    subscriberIds->clear();
    if (m_watchers.isEmpty()) return false;
    const bool logTrimmed =
        m_pendingFromRev > 0 && !m_log.empty() && m_log.front().revision > m_pendingFromRev;
    for (auto it = m_watchers.constBegin(); it != m_watchers.constEnd(); ++it) {
        const WatchScope& scope = it.value();
        bool matched = logTrimmed;   // 日志被裁剪：无法逐条判断，按命中处理（插件会拿 full 重建）
        if (!matched) {
            for (const DataChangeRecord& r : m_log) {
                if (r.revision < m_pendingFromRev) continue;
                if (RecordMatchesScope(r, scope)) {
                    matched = true;
                    break;
                }
            }
        }
        if (matched) subscriberIds->append(it.key());
    }
    return !subscriberIds->isEmpty();
}

void DataChangeHub::MarkDirtyLocked(qint64 firstRev, qint64 now) {
    if (!m_dirtySinceDispatch) {
        m_dirtySinceDispatch = true;
        m_firstDirtyMs = now;
        m_pendingFromRev = firstRev > 0 ? firstRev : m_revision;
    } else if (firstRev > 0 && (m_pendingFromRev <= 0 || firstRev < m_pendingFromRev)) {
        m_pendingFromRev = firstRev;
    }
    m_lastDirtyMs = now;
}

/* 在任意线程发起一次 UI 唤醒；同一批 dirty 只会在 m_settleScheduled 从 false → true 时调用一次。
   真正的 settle 定时器在 UI 线程里继续跑，避免引擎异步线程逐条事件投递主线程。 */
void DataChangeHub::ScheduleSettleTimer() {
    QCoreApplication* app = QCoreApplication::instance();
    if (!app) {
        QMutexLocker lk(&m_mu);
        m_settleScheduled = false;
        return;
    }
    bool posted = true;
    if (QThread::currentThread() == app->thread()) {
        QTimer::singleShot(60, app, [this] { OnSettleTimer(); });
    } else {
        posted = QMetaObject::invokeMethod(
            app,
            [this] {
                if (QCoreApplication* uiApp = QCoreApplication::instance())
                    QTimer::singleShot(60, uiApp, [this] { OnSettleTimer(); });
            },
            Qt::QueuedConnection);
    }
    if (!posted) {
        QMutexLocker lk(&m_mu);
        m_settleScheduled = false;
    }
}

void DataChangeHub::IngestEngineSyncJson(const QString& json) {
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) return;
    IngestEngineSyncObject(doc.object());
}

void DataChangeHub::IngestEngineSyncObject(const QJsonObject& o) {
    const int kind = static_cast<int>(IntField(o, QStringLiteral("变化类型"), 0));
    const QString type = TypeName(kind);
    if (type.isEmpty()) return;

    DataChangeRecord rec;
    rec.engineRevision = IntField(o, QStringLiteral("修订号"), 0);
    rec.type = type;
    rec.reason = QStringLiteral("sync");
    rec.path = StringField(o, QStringLiteral("路径"));
    rec.oldPath = StringField(o, QStringLiteral("旧路径"));
    rec.normPath = NormalizeWatchPath(rec.path);
    rec.normOldPath = NormalizeWatchPath(rec.oldPath);
    rec.isDir = BoolField(o, QStringLiteral("是否目录"));
    rec.subtree = BoolField(o, QStringLiteral("子树"));
    rec.id = IntField(o, QStringLiteral("ID"), -1);
    rec.deletedCount = IntField(o, QStringLiteral("被删除子ID数量"), 0);
    rec.deletedIdsTruncated = BoolField(o, QStringLiteral("被删除ID已截断"));
    rec.sizeBefore = IntField(o, QStringLiteral("大小前"), -1);
    rec.sizeAfter = IntField(o, QStringLiteral("大小后"), -1);
    const auto idsIt = o.constFind(QStringLiteral("被删除ID"));
    if (idsIt != o.constEnd() && idsIt->isArray()) {
        const QJsonArray a = idsIt->toArray();
        rec.deletedIds.reserve(a.size());
        for (const QJsonValue& v : a) {
            if (v.isDouble()) rec.deletedIds.push_back(static_cast<qint64>(v.toDouble()));
        }
    }

    bool needTimer = false;
    {
        QMutexLocker lk(&m_mu);
        bool gap = false;
        const qint64 engineRev = rec.engineRevision;
        if (engineRev > 0) {
            if (m_lastEngineRevision > 0 && engineRev > m_lastEngineRevision + 1) gap = true;
            if (m_lastEngineRevision == 0 && engineRev > 1) gap = true;
            if (engineRev > m_lastEngineRevision) m_lastEngineRevision = engineRev;
        }
        qint64 resetRev = 0;
        if (gap) resetRev = AppendResetLocked(QStringLiteral("gap"));
        const qint64 recRev = m_revision + 1;
        AppendRecordLocked(rec);
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        /* 只在“有订阅且命中”时进入 dirty 调度；没有插件看数据、或变化与订阅域无关，
           只记日志不设定时器、不派发——同步风暴期零 UI 唤醒。 */
        if ((gap && !m_watchers.isEmpty()) || AnyWatcherMatchesRecordLocked(rec)) {
            MarkDirtyLocked(resetRev > 0 ? resetRev : recRev, now);
            if (!m_settleScheduled) {
                m_settleScheduled = true;
                needTimer = true;
            }
        }
    }
    if (needTimer) ScheduleSettleTimer();
}

void DataChangeHub::PublishHostChange(const QString& type, const QString& path,
                                      const QString& oldPath, bool isDir,
                                      const QString& reason) {
    if (type.isEmpty()) return;
    DataChangeRecord rec;
    rec.type = type;
    rec.reason = reason.isEmpty() ? QStringLiteral("host") : reason;
    rec.path = path;
    rec.oldPath = oldPath;
    rec.normPath = NormalizeWatchPath(rec.path);
    rec.normOldPath = NormalizeWatchPath(rec.oldPath);
    rec.isDir = isDir;

    bool needTimer = false;
    {
        QMutexLocker lk(&m_mu);
        const qint64 recRev = m_revision + 1;
        AppendRecordLocked(rec);
        if (AnyWatcherMatchesRecordLocked(rec)) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            MarkDirtyLocked(recRev, now);
            if (!m_settleScheduled) {
                m_settleScheduled = true;
                needTimer = true;
            }
        }
    }
    if (needTimer) ScheduleSettleTimer();
}

void DataChangeHub::ResetEpoch(const QString& reason) {
    bool needTimer = false;
    {
        QMutexLocker lk(&m_mu);
        ++m_epoch;
        const qint64 resetRev = AppendResetLocked(reason.isEmpty() ? QStringLiteral("reset") : reason);
        if (!m_watchers.isEmpty()) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            MarkDirtyLocked(resetRev, now);
            if (!m_settleScheduled) {
                m_settleScheduled = true;
                needTimer = true;
            }
        }
    }
    if (needTimer) ScheduleSettleTimer();
}

void DataChangeHub::SetWatch(const QString& subscriber, bool enabled, bool all,
                             const QStringList& roots, qint64 sinceEpoch, qint64 sinceRevision) {
    if (subscriber.trimmed().isEmpty()) return;
    WatchScope scope;
    if (enabled) {
        scope.all = all;
        if (!scope.all) {
            for (const QString& raw : roots) {
                const QString trimmed = raw.trimmed();
                if (trimmed == QLatin1String("*")) {
                    scope.all = true;
                    break;
                }
                const QString n = NormalizeWatchPath(trimmed);
                if (!n.isEmpty() && !scope.roots.contains(n)) scope.roots.append(n);
            }
            if (!scope.all && scope.roots.isEmpty()) scope.all = true;   // 未给根 = 关注全部
        }
    }

    bool needTimer = false;
    {
        QMutexLocker lk(&m_mu);
        if (!enabled) {
            m_watchers.remove(subscriber);
            if (m_watchers.isEmpty()) {
                m_dirtySinceDispatch = false;
                m_pendingFromRev = 0;
            }
        } else {
            m_watchers.insert(subscriber, scope);

            /* 订阅者带了已处理游标：若游标之后已有命中变化（例如长搜索期间发生的），
               补一次 settle 派发；无命中则不唤醒。 */
            if (sinceRevision >= 0) {
                bool backlog = false;
                qint64 firstRev = 0;
                if (sinceEpoch > 0 && sinceEpoch != m_epoch) {
                    backlog = true;
                    /* 整代已变化：从日志开头起判命中，保证 reset 记录（或日志已裁剪）能让
                       带路径域的订阅者也被判定命中；不能从 m_revision 起，否则 reset 被跳过，
                       之后若只有无关路径变化就会漏派发。 */
                    firstRev = 1;
                } else if (sinceRevision < m_revision) {
                    if (m_log.empty() || m_log.front().revision > sinceRevision + 1) backlog = true;
                    for (const DataChangeRecord& r : m_log) {
                        if (r.revision <= sinceRevision) continue;
                        if (RecordMatchesScope(r, scope)) {
                            backlog = true;
                            if (firstRev <= 0 || r.revision < firstRev) firstRev = r.revision;
                            break;
                        }
                    }
                    if (backlog && firstRev <= 0) firstRev = sinceRevision + 1;
                }
                if (backlog) {
                    const qint64 now = QDateTime::currentMSecsSinceEpoch();
                    MarkDirtyLocked(firstRev, now);
                    if (!m_settleScheduled) {
                        m_settleScheduled = true;
                        needTimer = true;
                    }
                }
            }
        }
    }
    if (needTimer) ScheduleSettleTimer();
}

void DataChangeHub::RemoveSubscriber(const QString& subscriber) {
    if (subscriber.trimmed().isEmpty()) return;
    QMutexLocker lk(&m_mu);
    m_watchers.remove(subscriber);
    if (m_watchers.isEmpty()) {
        m_dirtySinceDispatch = false;
        m_pendingFromRev = 0;
    }
}

void DataChangeHub::OnSettleTimer() {
    qint64 wait = 0;
    QStringList targets;
    {
        QMutexLocker lk(&m_mu);
        if (!m_dirtySinceDispatch) {
            m_settleScheduled = false;
            return;
        }
        if (m_watchers.isEmpty()) {
            m_dirtySinceDispatch = false;
            m_pendingFromRev = 0;
            m_settleScheduled = false;
            return;
        }
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const qint64 quietFor = now - m_lastDirtyMs;
        const qint64 age = now - m_firstDirtyMs;
        if (quietFor < kQuietMs && age < kMaxDelayMs) {
            wait = qMin(kQuietMs - quietFor, kMaxDelayMs - age);
            if (wait < 20) wait = 20;
        } else if (!CollectWatchersForPendingLocked(&targets)) {
            /* 订阅域在合并窗口内变化（例如图表页换了脚本/退出）：这批变化已无人关心，直接丢弃。 */
            m_dirtySinceDispatch = false;
            m_settleScheduled = false;
            m_pendingFromRev = 0;
            return;
        } else if (m_lastDispatchMs > 0 && now - m_lastDispatchMs < kMinDispatchGapMs) {
            wait = kMinDispatchGapMs - (now - m_lastDispatchMs);
            targets.clear();
        } else {
            m_dirtySinceDispatch = false;
            m_settleScheduled = false;
            m_pendingFromRev = 0;
            m_lastDispatchMs = now;
        }
    }
    if (wait > 0) {
        QCoreApplication* app = QCoreApplication::instance();
        if (app) QTimer::singleShot(static_cast<int>(wait), app, [this] { OnSettleTimer(); });
        return;
    }
    if (!targets.isEmpty()) DispatchNow(targets);
}

void DataChangeHub::DispatchNow(const QStringList& subscriberIds) {
    if (subscriberIds.isEmpty()) return;
    if (!PluginHost::Instance().Started()) return;
    PluginHost::Instance().DispatchEventToSubscribers(subscriberIds, XJS_PLUGIN_EVT_SYNC, 0, nullptr);
}

QJsonObject DataChangeHub::VersionJson() const {
    qint64 epoch = 0;
    qint64 revision = 0;
    {
        QMutexLocker lk(&m_mu);
        epoch = m_epoch;
        revision = m_revision;
    }
    QJsonObject o;
    o.insert(QStringLiteral("epoch"), static_cast<double>(epoch));
    o.insert(QStringLiteral("revision"), static_cast<double>(revision));
    return o;
}

QJsonObject DataChangeHub::ChangesSinceJson(qint64 epoch, qint64 revision, int limit) const {
    qint64 outEpoch = 0;
    qint64 cur = 0;
    bool full = false;
    bool hasMore = false;
    qint64 resultRevision = revision;
    QVector<DataChangeRecord> slice;
    {
        QMutexLocker lk(&m_mu);
        outEpoch = m_epoch;
        cur = m_revision;
        if (epoch != m_epoch || revision < 0 || revision > cur) {
            full = true;
        } else if (revision < cur) {
            if (m_log.empty() || revision < m_log.front().revision - 1) full = true;
        }
        if (!full) {
            const int cap = qBound(1, limit <= 0 ? kDefaultChangeLimit : limit, kMaxChangeLimit);
            for (const DataChangeRecord& r : m_log) {
                if (r.revision <= revision) continue;
                if (slice.size() >= cap) {
                    hasMore = true;
                    break;
                }
                slice.push_back(r);
            }
            const qint64 lastRev = slice.isEmpty() ? revision : slice.back().revision;
            resultRevision = hasMore ? lastRev : cur;
        }
    }

    QJsonObject out;
    out.insert(QStringLiteral("epoch"), static_cast<double>(outEpoch));
    out.insert(QStringLiteral("from"), static_cast<double>(revision));
    if (full) {
        out.insert(QStringLiteral("revision"), static_cast<double>(cur));
        out.insert(QStringLiteral("full"), true);
        out.insert(QStringLiteral("hasMore"), false);
        out.insert(QStringLiteral("changes"), QJsonArray());
        return out;
    }
    QJsonArray arr;
    for (const DataChangeRecord& r : slice) arr.append(ChangeJson(r));
    out.insert(QStringLiteral("revision"), static_cast<double>(resultRevision));
    out.insert(QStringLiteral("full"), false);
    out.insert(QStringLiteral("hasMore"), hasMore);
    out.insert(QStringLiteral("changes"), arr);
    return out;
}

} // namespace xjs