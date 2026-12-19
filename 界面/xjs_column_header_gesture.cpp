#include "xjs_column_header_gesture.h"

#include <QtMath>

namespace xjs {

void ColumnHeaderGesture::Reset() {
    m_hover = -1;
    m_resizing = false;
    m_resizeIdx = -1;
    m_resizeX = 0;
    m_resizeRem = 0;
    m_pressFrom = -1;
    m_moveDragging = false;
    m_dropTo = -1;
    m_moveStartX = 0;
    m_moveStartY = 0;
    m_moveCurX = 0;
}

void ColumnHeaderGesture::BeginResize(int col, qreal x) {
    m_resizing = true;
    m_resizeIdx = col;
    m_resizeX = x;
    m_resizeRem = 0;
    m_hover = col;   /* 起拖即让手柄保持高亮（旧实现同口径） */
}

bool ColumnHeaderGesture::ResizeStep(qreal x, int* addPixels) {
    if (!m_resizing || m_resizeIdx < 0) return false;
    if (addPixels) *addPixels = 0;
    const qreal dx = x - m_resizeX;
    m_resizeX = x;
    m_resizeRem += dx;
    const int add = qFloor(m_resizeRem);
    m_resizeRem -= add;
    if (addPixels) *addPixels = add;
    return true;
}

void ColumnHeaderGesture::EndResize() {
    m_resizing = false;
    m_resizeIdx = -1;
    m_resizeRem = 0;
}

void ColumnHeaderGesture::BeginPress(int col, qreal x, qreal y) {
    m_pressFrom = col;
    m_moveDragging = false;
    m_dropTo = col;
    m_moveStartX = x;
    m_moveStartY = y;
    m_moveCurX = x;
}

ColumnHeaderGesture::Move ColumnHeaderGesture::MovePress(qreal x, qreal y) {
    if (m_pressFrom < 0) return Move::None;
    m_moveCurX = x;
    if (!m_moveDragging &&
        (qAbs(x - m_moveStartX) > 6 || qAbs(y - m_moveStartY) > 6))
        m_moveDragging = true;
    return m_moveDragging ? Move::Dragging : Move::Pending;
}

ColumnHeaderGesture::PressEnd ColumnHeaderGesture::TakePress() {
    PressEnd end;
    end.from = m_pressFrom;
    end.moved = m_moveDragging;
    end.dropTo = m_dropTo;
    m_pressFrom = -1;
    m_moveDragging = false;
    m_dropTo = -1;
    return end;
}

void ColumnHeaderGesture::Cancel() {
    EndResize();
    m_pressFrom = -1;
    m_moveDragging = false;
    m_dropTo = -1;
    m_moveStartX = m_moveStartY = m_moveCurX = 0;
}

ColumnHeaderGesture::Visual ColumnHeaderGesture::PaintState() const {
    Visual v;
    v.hover = m_hover;
    v.resizeIdx = ResizeIndex();
    v.moveFrom = m_pressFrom;
    v.moveDragging = m_moveDragging;
    v.dropTo = m_dropTo;
    v.moveCurX = m_moveCurX;
    v.moveStartX = m_moveStartX;
    return v;
}

}   // namespace xjs
