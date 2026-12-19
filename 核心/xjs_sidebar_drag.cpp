#include "xjs_sidebar_drag.h"

#include <QtGlobal>

namespace xjs {

void SidebarDrag::Begin(const QString& key, const QPointF& pt) {
    m_key = key;
    m_pt = pt;
    m_dragOn = false;
}

void SidebarDrag::Clear() {
    m_key.clear();
    m_dragOn = false;
}

bool SidebarDrag::UpdateDrag(const QPointF& pt) {
    if (!m_dragOn &&
        (qAbs(pt.x() - m_pt.x()) + qAbs(pt.y() - m_pt.y()) > 4))
        m_dragOn = true;
    if (!m_dragOn) return false;
    m_pt = pt;   /* 幽灵跟手：起点只用于 4px 阈值，越过后改记当前点 */
    return true;
}

}   // namespace xjs
