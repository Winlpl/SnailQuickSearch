#pragma once
/*
 * xjs_list_scroll_state.h — 列表纵向/横向与分类栏滚动的持久状态
 *
 * 【为什么单独成类】滚动偏移与滚动条悬停/拖动态原来散在 XjsSearchWindow 的 8 个字段里，
 *   渲染、命中、滚轮、拖拽、换结果集各读一份；收进来后“值”只有一个持有者，
 *   滚动范围/行高量化/布局重算这些依赖窗口几何的职责仍留在窗口。
 *
 * 【边界】不取几何、不算 MaxScroll、不做行高量化、不重绘、不碰定时器。
 *   Clamp 与 SetFilterScroll 后的 RecomputeLayout 由窗口执行。
 */
#include <QtGlobal>

namespace xjs {

class ListScrollState {
public:
    int   ScrollTop() const { return m_scrollTop; }
    void  SetScrollTop(int px) { m_scrollTop = px; }

    qreal HScroll() const { return m_hScroll; }
    void  SetHScroll(qreal px) { m_hScroll = px; }

    qreal FilterScroll() const { return m_filterScroll; }
    void  SetFilterScroll(qreal px) { m_filterScroll = px; }

    bool  FilterScrollHover() const { return m_filterScrollHover; }
    void  SetFilterScrollHover(bool on) { m_filterScrollHover = on; }

    bool  FilterScrollDragging() const { return m_filterScrollDrag; }
    void  SetFilterScrollDragging(bool on) { m_filterScrollDrag = on; }

    int   ScrollbarHover() const { return m_sbHover; }   /* 0=无 1=纵 thumb 2=横 thumb */
    void  SetScrollbarHover(int v) { m_sbHover = v; }

    bool  VScrollDragging() const { return m_sbVDrag; }
    bool  HScrollDragging() const { return m_sbHDrag; }
    void  SetScrollbarDragging(bool v, bool h) { m_sbVDrag = v; m_sbHDrag = h; }

    /* 换结果集前缀：纵/横回到起点；分类栏偏移不在这里重置（沿用原实现）。 */
    void ResetOffsets() { m_scrollTop = 0; m_hScroll = 0; }
    /* 指针离开列表/标题栏：只清悬停，不清拖动与偏移。 */
    void ClearHover() { m_filterScrollHover = false; m_sbHover = 0; }

private:
    int   m_scrollTop = 0;
    qreal m_hScroll = 0;
    qreal m_filterScroll = 0;
    bool  m_filterScrollHover = false;
    bool  m_filterScrollDrag = false;
    int   m_sbHover = 0;
    bool  m_sbVDrag = false;
    bool  m_sbHDrag = false;
};

} // namespace xjs
