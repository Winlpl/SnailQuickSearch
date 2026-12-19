#include "xjs_sync_refresh_state.h"

#include "xjs_path_rule.h"

namespace xjs {

void SyncRefreshState::MarkDirty(const QString& path) {
    m_dirty = true;
    if (!path.isEmpty() && m_paths.size() < 64 && !XjsPathListContains(m_paths, path))
        m_paths << path;
}

QStringList SyncRefreshState::TakeDirty() {
    const QStringList paths = m_paths;
    m_paths.clear();
    m_dirty = false;
    return paths;
}

void SyncRefreshState::RestoreDirty(const QStringList& paths) {
    m_paths = paths;
    m_dirty = true;
}

void SyncRefreshState::ScheduleSoft(qint64 dueMs) {
    m_softPending = true;
    m_softDueMs = dueMs;
}

void SyncRefreshState::SaveSnapshot(const QVector<int>& ids, int focusId, int scroll) {
    m_snapIds = ids;
    m_snapFocusId = focusId;
    m_snapScroll = scroll;
    m_hasSnap = true;
}

bool SyncRefreshState::TakeSnapshot(QVector<int>* ids, int* focusId, int* scroll) {
    if (!m_hasSnap) return false;
    *ids = m_snapIds;
    *focusId = m_snapFocusId;
    *scroll = m_snapScroll;
    m_hasSnap = false;
    return true;
}

}   // namespace xjs
