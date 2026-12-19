#pragma once
/*
 * xjs_tag_press_drag.h — 搜索框胶囊按下待定 / 块选拖动阈值
 *
 * 【为什么单独成类】胶囊卡体/∨/× 按下后：卡体有原地松开=编辑、横向拖动=块选、
 *   拖出搜索框=系统拖放三种去向；∨/× 只认原地松开同一子目标。判定依赖“按了哪颗、
 *   哪个子目标、按在哪、是否已过 4px”，收进来后阈值与松手校验只有一个入口。
 *
 * 【边界】不碰胶囊条、不调选中/拖放/重绘；只记按下与拖动阈值。
 */
#include <QPointF>

namespace xjs {

class TagPressDrag {
public:
    /* part: 0 卡体 / 2 ∨ / 3 ×（与 TagStrip::PartAt 同口径）。 */
    void Begin(int tag, int part, const QPointF& pt);
    /* 只清按下颗号/子目标与拖动标志；按下点保留（原实现如此）。 */
    void Clear();

    int Tag() const { return m_tag; }
    int Part() const { return m_part; }
    const QPointF& Point() const { return m_point; }
    bool DragOn() const { return m_dragOn; }

    /* 横向或纵向任一项超过 4px 才落成拖动；已拖动则保持 true。 */
    bool UpdateDrag(const QPointF& pt);

private:
    int     m_tag = -1;
    int     m_part = 0;
    QPointF m_point;
    bool    m_dragOn = false;
};

}   // namespace xjs
