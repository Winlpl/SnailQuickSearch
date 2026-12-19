#pragma once
/*
 * xjs_maximized_drag.h — 最大化窗标题栏拖动：先还原再交系统移动
 *
 * 【为什么单独成类】按下时记起点/横向比例/标题内纵坐标；移动超过 4px 才算开始，
 *   开始前先算还原窗的抓取点；还原/resize/move 仍由宿主执行，状态在 move 之后才切。
 *   原来七个字段与阈值判断散在鼠标事件里，收进来后宿主只做窗口动作。
 *
 * 【边界】不碰窗口、不调 move/resize、不重绘；只存状态与算抓取点。
 */
#include <QPointF>
#include <QSizeF>
#include <QtGlobal>

namespace xjs {

class MaximizedTitleDrag {
public:
    void Arm(const QPointF& globalStart, qreal ratio, qreal top);

    bool Pending() const { return m_pending; }
    bool Dragging() const { return m_dragging; }
    bool Active() const { return m_pending || m_dragging; }

    /* 曼哈顿距离 > 4 才算拖动开始；不改变状态。 */
    bool Exceeded(const QPointF& globalPos) const;
    /* 按还原窗尺寸与按下时的比例/纵坐标算抓取点；调用方先过 Exceeded。 */
    QPointF Grab(const QSizeF& normalSize);

    /* 还原/resize/move 完成后再切到拖动态（保持原实现的时序）。 */
    void BeginDragging() { m_pending = false; m_dragging = true; }
    /* 拖动中的窗口左上角 = 全局指针 - 抓取点。 */
    QPointF TopLeftFor(const QPointF& globalPos) const;

    void StopDragging() { m_dragging = false; }
    void Cancel() { m_pending = false; m_dragging = false; }

private:
    bool    m_pending = false;
    bool    m_dragging = false;
    QPointF m_start;
    qreal   m_ratio = 0;
    qreal   m_top = 0;
    qreal   m_grabX = 0;
    qreal   m_grabY = 0;
};

}   // namespace xjs
