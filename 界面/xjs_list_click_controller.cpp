#include "xjs_list_click_controller.h"

namespace xjs {

void ListClickController::Press(const PressInput& in) {
    /* 每次列表按下都清候选：Ctrl/Shift/空白/组行按下不能沿用上一轮待定。 */
    m_openPendIdx = -1;
    m_openPendId = -1;
    if (in.mouseOpen && in.row >= 0 && !in.ctrl && !in.shift) {
        const int openId = in.ids.Value(in.row);
        if (openId >= 0) {
            m_openPendIdx = in.row;
            m_openPendId = openId;
            m_openPendPt = in.pt;
        }
    }

    /* 慢速二击必须“按下时已是唯一选中 + 距上次行点击不超过 2×双击间隔”；
       第一次点击只负责把时间戳种下。 */
    m_slowRenPendIdx = -1;
    if (in.row >= 0 && !in.ctrl && !in.shift
        && in.selected.contains(in.row) && in.selected.size() == 1
        && m_lastRowClickTick != 0
        && in.nowMs - m_lastRowClickTick <= 2 * static_cast<qint64>(in.dblMs)) {
        m_slowRenPendIdx = in.row;
        m_slowRenPt = in.pt;
    }
    /* 组行也刷新；原口径只排除 Ctrl/Shift，不排除组行。 */
    if (in.row >= 0 && !in.ctrl && !in.shift) m_lastRowClickTick = in.nowMs;

    /* 只记待定，不动折叠；非组行按下不清理上一轮的待定，与旧状态一致。 */
    if (in.groupRow) m_aggTogglePend = in.row;
}

ListClickController::RenameRelease ListClickController::ResolveRename(const ReleaseInput& in) {
    RenameRelease out;
    /* 单击打开后的快速第二击：不落成重命名，交给打开去重闸拦下。 */
    const bool fastTail = in.mouseOpen && m_slowRenPendIdx >= 0
        && m_slowRenPendIdx == m_lastOpenIdx
        && in.ids.Value(m_slowRenPendIdx) == m_lastOpenId
        && m_lastOpenId >= 0
        && in.nowMs - m_lastOpenTick <= in.dblMs;

    if (!fastTail && m_slowRenPendIdx >= 0
        && !in.ctrl && !in.shift
        && qAbs(in.pt.x() - m_slowRenPt.x()) + qAbs(in.pt.y() - m_slowRenPt.y()) <= 5
        && in.rowAtPt == m_slowRenPendIdx
        && in.selected.contains(m_slowRenPendIdx) && in.selected.size() == 1
        && in.ids.Value(m_slowRenPendIdx) >= 0) {
        out.active = true;
        out.row = m_slowRenPendIdx;
        m_slowRenPendIdx = -1;
        m_openPendIdx = -1;
        m_openPendId = -1;
        return out;
    }

    /* 未命中也要清候选；打开候选留到 ResolveOpen，等选中落定后再结算。 */
    m_slowRenPendIdx = -1;
    return out;
}

ListClickController::OpenRelease ListClickController::ResolveOpen(const ReleaseInput& in) {
    OpenRelease out;
    const int openIdx = m_openPendIdx;
    const int openId = m_openPendId;
    m_openPendIdx = -1;
    m_openPendId = -1;

    if (openIdx >= 0 && !in.marqueeMoved && openIdx < in.ids.Size()
        && in.ids.Value(openIdx) == openId
        && qAbs(in.pt.x() - m_openPendPt.x()) + qAbs(in.pt.y() - m_openPendPt.y()) <= 5) {
        const bool repeat = openIdx == m_lastOpenIdx && openId == m_lastOpenId
            && in.nowMs - m_lastOpenTick <= in.dblMs;
        if (!repeat) {
            /* 先记时间戳再交给宿主打开：OpenFileId 里若再触发点击，去重闸已生效。 */
            m_lastOpenIdx = openIdx;
            m_lastOpenId = openId;
            m_lastOpenTick = in.nowMs;
            out.active = true;
            out.id = openId;
        }
    }
    return out;
}

ListClickController::AggRelease ListClickController::ResolveAgg(const AggReleaseInput& in) {
    AggRelease out;
    if (m_aggTogglePend < 0) return out;

    const int pend = m_aggTogglePend;
    m_aggTogglePend = -1;
    out.hadPending = true;
    out.row = pend;

    if (in.marqueeMoved || in.rowAtPt != pend) return out;
    if (pend == m_aggToggleRow && in.nowMs - m_aggToggleTick <= in.dblMs) {
        /* 双击的第二下：展开完立刻折叠回去 = 吞掉。 */
        m_aggToggleRow = -1;
        m_aggToggleTick = 0;
        return out;
    }

    m_aggToggleRow = pend;
    m_aggToggleTick = in.nowMs;
    out.toggle = true;
    return out;
}

void ListClickController::Cancel() {
    m_slowRenPendIdx = -1;
    m_openPendIdx = -1;
    m_openPendId = -1;
    m_aggTogglePend = -1;
}

}   // namespace xjs
