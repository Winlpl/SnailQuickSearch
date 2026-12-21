#pragma once
/*
 * xjs_list_selection_state.h — 列表的 Shift 锚点与“完成选首项”时序
 *
 * 【为什么单独成类】锚点是一个行号，但结果换血时必须先按文件ID记住旧锚点、
 *   SetResults 之后再找回新行号；这段“行号→FileId→新行号”的恢复在完成搜索、
 *   同步刷新、聚合树重建、目录树重建里各写了一遍，任何一处漏掉焦点校验就会
 *   拿旧行号扩选到别的文件。另一个字段“回车落在在途搜索，完成后选首项”与
 *   锚点同属列表选中时序，放一起由宿主按动作调用。
 *
 * 【边界】不碰 XjsSearchWindow、不查文件ID、不调 update()；行号查找仍由宿主
 *   传入，类只保证锚点状态本身的一致性。
 */
#include <QVector>

namespace xjs {

class ListSelectionState {
public:
    void ClearAnchor() { m_anchor = -1; m_anchorId = -1; }
    /* 锚点行号与那一刻的文件ID一起记：引擎结果重排后旧行号可能已是别的文件，
       恢复锚点必须按文件ID找回（锚点!=焦点行时没有别的快照可依）。 */
    void SetAnchor(int row, int fileId) { m_anchor = row; m_anchorId = row >= 0 ? fileId : -1; }
    /* 只在没有锚点时才落，语义同 SetAnchor。 */
    void EnsureAnchor(int row, int fileId) { if (m_anchor < 0) SetAnchor(row, fileId); }
    int Anchor() const { return m_anchor; }
    int AnchorId() const { return m_anchorId; }
    bool HasAnchor() const { return m_anchor >= 0; }

    /* SetResults 之前：按文件ID恢复锚点时的首选来源（锚点不是文件行时回 -1）。 */
    int AnchorFileId(const QVector<int>& oldIds) const {
        return m_anchorId >= 0 ? m_anchorId : oldIds.value(m_anchor, -1);
    }

    /* SetResults 之后：按旧文件ID落到新行号。focusValid=false 时清锚点
       （结果换血后不拿旧锚点扩选）；树重建在没有焦点行时仍允许按文件ID恢复。 */
    void RemapAnchor(int fileId, int newRow, bool focusValid) {
        m_anchor = (focusValid && fileId >= 0) ? newRow : -1;
        m_anchorId = m_anchor >= 0 ? fileId : -1;
    }

    void MarkFirstPending() { m_firstPending = true; }
    void ClearFirstPending() { m_firstPending = false; }
    bool FirstPending() const { return m_firstPending; }
    /* 取走一次性标记：完成搜索只许消费一次。 */
    bool TakeFirstPending() {
        if (!m_firstPending) return false;
        m_firstPending = false;
        return true;
    }

private:
    int  m_anchor = -1;          /* Shift 连选锚点行；-1 = 无 */
    int  m_anchorId = -1;        /* 锚点那一刻的文件ID（组行/空锚点 = -1） */
    bool m_firstPending = false; /* 回车落在在途搜索：完成后再选首项 */
};

}   // namespace xjs
