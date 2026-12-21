#include "xjs_list_gesture_controller.h"

namespace xjs {

ListGestureController::PressAction ListGestureController::Press(const PressInput& in) {
    /* 与旧按下分支同序：组行只武装框选；Ctrl/Shift 立即接管；已选行留给拖出；
       未选行等松开再选中；空白才立即清选。 */
    PressAction act = PressAction::None;
    if (in.groupRow) {
        /* 不设 rowPend/drag：组行折叠由 ListClickController 记账、宿主收尾 */
    } else if (in.row >= 0 && in.ctrl) {
        act = PressAction::ToggleRow;
    } else if (in.row >= 0 && in.shift) {
        act = PressAction::RangeToRow;
    } else if (in.row >= 0 && in.selected) {
        m_dragFiles = true;
        m_rowPendIdx = in.row;
        m_rowPendId = in.fileId;
        m_dragFilesStart = in.pt;
        act = PressAction::ArmDrag;
    } else if (in.row >= 0) {
        m_rowPendIdx = in.row;
        m_rowPendId = in.fileId;
        act = PressAction::PendRow;
    } else {
        act = PressAction::ClearSelection;
    }
    m_marqueeOn = !m_dragFiles && !in.ctrl && !in.shift;
    m_marqueeMoved = false;
    m_marqueeStartPt = in.pt;
    m_marqueeStartY = in.startContentY;
    return act;
}

ListGestureController::MoveResult ListGestureController::Move(
    const QPointF& pt, bool leftDown, double listTop, double scrollTop) {
    MoveResult out;
    if (m_dragFiles) {
        if (!leftDown) {   /* 兜底：左键已不在按下状态 = 解除手势 */
            m_dragFiles = false;
            m_rowPendIdx = -1;
        } else if (qAbs(pt.x() - m_dragFilesStart.x()) > 5 ||
                   qAbs(pt.y() - m_dragFilesStart.y()) > 5) {
            m_dragFiles = false;
            m_rowPendIdx = -1;
            out.action = MoveResult::Action::DragOut;
            return out;
        }
        out.action = MoveResult::Action::Consume;
        return out;
    }
    if (m_marqueeOn) {
        if (!leftDown) {   /* 手势被外部打断 = 解除武装，宿主补刷预览 */
            m_marqueeOn = false;
            out.action = MoveResult::Action::MarqueeCancel;
            return out;
        }
        const double yInList = pt.y() - listTop + scrollTop;
        if (!m_marqueeMoved &&
            (qAbs(yInList - m_marqueeStartY) > 4 ||
             qAbs(pt.x() - m_marqueeStartPt.x()) > 4))
            m_marqueeMoved = true;
        out.action = m_marqueeMoved ? MoveResult::Action::MarqueeTrack
                                    : MoveResult::Action::Consume;
        return out;
    }
    return out;
}

ListGestureController::RowRelease ListGestureController::TakeRowGesture() {
    RowRelease out;
    if (!m_dragFiles && m_rowPendIdx < 0) return out;
    out.hadGesture = true;
    out.pendingRow = m_rowPendIdx;
    out.pendingId = m_rowPendId;
    out.marqueeMoved = m_marqueeMoved;
    m_dragFiles = false;
    m_rowPendIdx = -1;
    m_marqueeOn = false;
    return out;
}

void ListGestureController::EndMarquee() {
    m_marqueeOn = false;
}

void ListGestureController::Cancel() {
    m_dragFiles = false;
    m_rowPendIdx = -1;
    m_rowPendId = -1;
    m_marqueeOn = false;
}

} // namespace xjs
