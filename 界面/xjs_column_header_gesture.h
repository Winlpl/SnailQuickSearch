#pragma once
/*
 * xjs_column_header_gesture.h — 表头列手势状态（悬停 / 拖宽 / 换位待定）
 *
 * 【为什么单独成类】表头拖宽与换位待定共用“按下点、当前点、6px 阈值、落点列”
 *   这一组状态；原来 11 个字段直接躺在 XjsSearchWindow 里，按下、移动、松开、
 *   取消四处各自清一部分，新增列交互时很容易漏清。收进来后窗口只做几何命中、
 *   列集修改与落盘。
 *
 * 【边界】不取几何、不改 ColumnSet、不调 ClampHScroll、不落配置、不重绘、不碰
 *   定时器；列宽夹取、换位执行与“拖宽后清 flex”仍由窗口执行。
 */
#include <QtGlobal>

namespace xjs {

class ColumnHeaderGesture {
public:
    enum class Move { None, Pending, Dragging };

    struct PressEnd {
        int  from = -1;
        bool moved = false;
        int  dropTo = -1;
    };

    struct Visual {
        int   hover = -1;
        int   resizeIdx = -1;
        int   moveFrom = -1;
        bool  moveDragging = false;
        int   dropTo = -1;
        qreal moveCurX = 0;
        qreal moveStartX = 0;
    };

    void Reset();
    int  Hover() const { return m_hover; }
    void SetHover(int idx) { m_hover = idx; }

    /* 命中手柄后起拖：记列、按下 x，余量从 0 开始。 */
    void BeginResize(int col, qreal x);
    /* 返回 true = 确在拖宽；addPixels = 本次应加给列宽的整数像素，
       小数余量留在类内。窗口即使拿到 0 也要按旧口径清 flex。 */
    bool ResizeStep(qreal x, int* addPixels);
    void EndResize();
    bool Resizing() const { return m_resizing; }
    int  ResizeIndex() const { return m_resizing ? m_resizeIdx : -1; }

    /* 命中表头普通区域后起待定：落点先记按下列。 */
    void BeginPress(int col, qreal x, qreal y);
    /* 横或纵任一超过 6px 才转 Dragging；Pending 也要吃掉移动。 */
    Move MovePress(qreal x, qreal y);
    void SetDropTo(int visIdx) { m_dropTo = visIdx; }
    /* 取出松手快照；清待定/拖动/落点，按下点与当前点按旧实现保留。 */
    PressEnd TakePress();

    void Cancel();
    bool Active() const { return m_resizing || m_pressFrom >= 0; }

    Visual PaintState() const;

private:
    int   m_hover = -1;
    bool  m_resizing = false;
    int   m_resizeIdx = -1;
    qreal m_resizeX = 0;
    qreal m_resizeRem = 0;
    int   m_pressFrom = -1;
    bool  m_moveDragging = false;
    int   m_dropTo = -1;
    qreal m_moveStartX = 0;
    qreal m_moveStartY = 0;
    qreal m_moveCurX = 0;
};

}   // namespace xjs
