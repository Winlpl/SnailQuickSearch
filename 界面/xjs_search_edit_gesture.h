#pragma once
#include <QtGlobal>

namespace xjs {

/* 搜索框编辑视口与拖选手势。
   只存值：横向滚动、按下锚点、是否处于拖选；
   几何夹取、选区落成、零长选区收拢仍归 XjsSearchWindow。 */
class SearchEditGestureState {
public:
    qreal Scroll() const { return m_scroll; }
    void SetScroll(qreal v) { m_scroll = v; }

    int DragAnchor() const { return m_dragAnchor; }
    void SetDragAnchor(int anchor) { m_dragAnchor = anchor; }

    bool Dragging() const { return m_dragging; }
    void SetDragging(bool on) { m_dragging = on; }

private:
    qreal m_scroll = 0.0;
    int   m_dragAnchor = -1;
    bool  m_dragging = false;
};

} // namespace xjs
