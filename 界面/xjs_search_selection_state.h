#pragma once
#include <QElapsedTimer>
#include <QSet>
#include <QVector>
#include <utility>

namespace xjs {

/* 搜索窗列表的选中集与合计大小缓存：
   主选中行 / 键盘焦点行 / 选中行集合 / 剪切行集合 /
   合计大小缓存（10,000 条上限 + 脏标志 + 80ms 节流）。
   只存值；结果集换血后的行号重映射与逐行取 size 仍归 XjsSearchWindow。 */
class SearchSelectionState {
public:
    int SelIndex() const { return m_selIndex; }
    void SetSelIndex(int row) { m_selIndex = row; }

    int FocusRow() const { return m_focusRow; }
    void SetFocusRow(int row) { m_focusRow = row; }

    QSet<int>& Rows() { return m_rows; }
    const QSet<int>& Rows() const { return m_rows; }
    QSet<int>& CutRows() { return m_cutRows; }
    const QSet<int>& CutRows() const { return m_cutRows; }

    /* 选中文件ID快照：行号只是当前结果里的显示位置。引擎结果在同步/重跑时会先于宿主
       换血，事后再拿旧行号问 IdAt 已经是新一行的人；所以必须在“选中那一刻”把 ID 记下，
       换血时按这份快照找回，行号整体位移才不会把选中甩到相邻文件上。
       组行（IdAt<0）不进快照；超过 50 万行走 Ctrl+A 的 allHuge 分支，不复制第二份大表。 */
    bool IdsValid() const { return m_idsValid; }
    const QVector<int>& FileIds() const { return m_fileIds; }
    void SetFileIds(QVector<int> ids) { m_fileIds = std::move(ids); m_idsValid = true; }
    void ClearFileIds() { m_fileIds.clear(); m_idsValid = false; }
    int  SelId() const { return m_selId; }
    void SetSelId(int id) { m_selId = id; }
    int  FocusId() const { return m_focusId; }
    void SetFocusId(int id) { m_focusId = id; }

    qint64 StatsBytes() const { return m_statsBytes; }
    void SetStatsBytes(qint64 v) { m_statsBytes = v; }
    int StatsFiles() const { return m_statsFiles; }
    void SetStatsFiles(int v) { m_statsFiles = v; }
    int StatsDirs() const { return m_statsDirs; }
    void SetStatsDirs(int v) { m_statsDirs = v; }
    int StatsCount() const { return m_statsCount; }
    void SetStatsCount(int v) { m_statsCount = v; }

    bool StatsDirty() const { return m_statsDirty; }
    void SetStatsDirty(bool on) { m_statsDirty = on; }
    void MarkStatsDirty() { m_statsDirty = true; }

    QElapsedTimer& StatsClock() { return m_statsClock; }
    const QElapsedTimer& StatsClock() const { return m_statsClock; }

private:
    int m_selIndex = -1;
    int m_focusRow = -1;
    QSet<int> m_rows;
    QSet<int> m_cutRows;
    QVector<int> m_fileIds;      /* 与 m_rows 对应的文件ID快照（组行除外） */
    int m_selId = -1;            /* 主选中行的文件ID（快照） */
    int m_focusId = -1;          /* 焦点行的文件ID（快照） */
    bool m_idsValid = false;     /* false = 没快照（超大选中集），换血退回旧的按行折叠 */
    qint64 m_statsBytes = 0;
    int m_statsFiles = 0;
    int m_statsDirs = 0;
    int m_statsCount = -1;
    bool m_statsDirty = true;
    QElapsedTimer m_statsClock;
};

} // namespace xjs
