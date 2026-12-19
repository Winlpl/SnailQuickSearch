#include "xjs_maximized_drag.h"

#include <QtMath>

namespace xjs {

void MaximizedTitleDrag::Arm(const QPointF& globalStart, qreal ratio, qreal top) {
    m_pending = true;
    m_dragging = false;
    m_start = globalStart;
    m_ratio = ratio;
    m_top = top;
}

bool MaximizedTitleDrag::Exceeded(const QPointF& globalPos) const {
    const QPointF d = globalPos - m_start;
    return qAbs(d.x()) + qAbs(d.y()) > 4;
}

QPointF MaximizedTitleDrag::Grab(const QSizeF& normalSize) {
    /* 抓取点取“原最大化窗”的横向比例，换算成还原窗同比例位置，拖动时指针不跳。 */
    m_grabX = m_ratio * normalSize.width();
    m_grabY = qMin(m_top, normalSize.height() * 0.5);
    return QPointF(m_grabX, m_grabY);
}

QPointF MaximizedTitleDrag::TopLeftFor(const QPointF& globalPos) const {
    return QPointF(globalPos.x() - m_grabX, globalPos.y() - m_grabY);
}

}   // namespace xjs
