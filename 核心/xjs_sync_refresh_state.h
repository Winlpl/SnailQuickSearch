#pragma once
/*
 * xjs_sync_refresh_state.h — 同步监视的待处理状态与“保留选中重跑”快照
 *
 * 【为什么单独成类】SYNC_AFTER 只负责把脏标记/路径塞进来，150ms 轮询拍再消费；
 *   大结果限速、队列未排空时顺延、重跑前快照、完成时按 FileId 还原，是同一条
 *   状态链。原来九份字段散在宿主，时序分支各读各的，抽出来后宿主只做引擎判定。
 *
 * 【边界】不碰引擎、窗口、选中集、定时器、重绘；时间一律由调用方传入。
 */
#include <QString>
#include <QStringList>
#include <QVector>

namespace xjs {

class SyncRefreshState {
public:
    /* SYNC_AFTER：无论路径是否为空都置脏；路径去重且最多记 64 条。 */
    void MarkDirty(const QString& path);
    bool Dirty() const { return m_dirty; }

    /* 轮询拍取走本拍变化并清脏；队列没排空时用 RestoreDirty 原样放回。 */
    QStringList TakeDirty();
    void RestoreDirty(const QStringList& paths);

    void ScheduleSoft(qint64 dueMs);
    bool SoftPending() const { return m_softPending; }
    qint64 SoftDueMs() const { return m_softDueMs; }
    void DeferSoft(qint64 nowMs, int delayMs) { ScheduleSoft(nowMs + delayMs); }
    void ConsumeSoft() { m_softPending = false; }

    /* 大结果整份换血的限速时间点。 */
    void NoteApply(qint64 nowMs) { m_lastApplyMs = nowMs; }
    qint64 LastApplyMs() const { return m_lastApplyMs; }

    void SaveSnapshot(const QVector<int>& ids, int focusId, int scroll);
    bool HasSnapshot() const { return m_hasSnap; }
    void DiscardSnapshot() { m_hasSnap = false; }
    /* 一次性取走快照；没有快照返回 false，不清任何字段。 */
    bool TakeSnapshot(QVector<int>* ids, int* focusId, int* scroll);

private:
    bool        m_dirty = false;
    QStringList m_paths;
    bool        m_softPending = false;
    qint64      m_softDueMs = 0;
    qint64      m_lastApplyMs = 0;
    bool        m_hasSnap = false;
    QVector<int> m_snapIds;
    int         m_snapFocusId = -1;
    int         m_snapScroll = 0;
};

}   // namespace xjs
