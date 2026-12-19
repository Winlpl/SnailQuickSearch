#include "xjs_tag_press_drag.h"

#include <QtGlobal>

namespace xjs {

void TagPressDrag::Begin(int tag, int part, const QPointF& pt) {
    m_tag = tag;
    m_part = part;
    m_point = pt;
    m_dragOn = false;
}

void TagPressDrag::Clear() {
    m_tag = -1;
    m_part = 0;
    m_dragOn = false;
}

bool TagPressDrag::UpdateDrag(const QPointF& pt) {
    if (m_dragOn) return true;
    const QPointF d = pt - m_point;
    if (qAbs(d.x()) > 4 || qAbs(d.y()) > 4) m_dragOn = true;
    return m_dragOn;
}

}   // namespace xjs
