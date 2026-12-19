#include "xjs_list_scrollbar_gesture.h"

namespace xjs {

ListScrollbarGesture::PressAction ListScrollbarGesture::Press(const PressInput& in) {
    /* 新按下先丢上一轮轨道态；宿主的 StopScrollbarTrack 已停表，这里只收状态。 */
    StopTrack();

    if (in.hTrackHit) {
        if (in.hThumbHit) {
            m_dragH = true;
            m_grabX = in.hGrabX;
            return PressAction::DragH;
        }
        m_trackDir = in.hDir;
        m_trackAxis = Axis::Horizontal;
        m_trackPt = in.pt;
        return PressAction::TrackH;
    }
    if (in.vTrackHit) {
        if (in.vThumbHit) {
            m_dragV = true;
            m_grabY = in.vGrabY;
            return PressAction::DragV;
        }
        m_trackDir = in.vDir;
        m_trackAxis = Axis::Vertical;
        m_trackPt = in.pt;
        return PressAction::TrackV;
    }
    return PressAction::None;
}

ListScrollbarGesture::Axis ListScrollbarGesture::DragAxis() const {
    /* 与旧 Move 同序：两轴同时为真时横向先接管。 */
    if (m_dragH) return Axis::Horizontal;
    if (m_dragV) return Axis::Vertical;
    return Axis::None;
}

void ListScrollbarGesture::StopTrack() {
    m_trackDir = 0;
    m_trackAxis = Axis::None;
}

bool ListScrollbarGesture::Release() {
    const bool hadDrag = m_dragH || m_dragV;
    m_dragH = false;
    m_dragV = false;
    StopTrack();
    return hadDrag;
}

void FilterScrollDrag::Begin(qreal grabX) {
    m_active = true;
    m_grabX = grabX;
}

bool FilterScrollDrag::End() {
    if (!m_active) return false;
    m_active = false;
    return true;
}

}   // namespace xjs
