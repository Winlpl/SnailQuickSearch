#pragma once
/*
 * xjs_splitter_drag.h — 预览分隔条 / 侧栏右缘拖宽二选一
 *
 * 【为什么单独成类】两条分隔条共用鼠标捕获，但同一时刻只可能有一条在拖；
 *   原来两个 bool 允许出现“两条都真”的非法态，收成一个枚举后只有一条路径。
 *
 * 【边界】不碰窗口、不调 SetSidebarWidth/SetPreviewWidth、不落配置。
 */
namespace xjs {

class SplitterDrag {
public:
    void BeginPreview() { m_axis = Axis::Preview; }
    void BeginSidebar() { m_axis = Axis::Sidebar; }
    void End() { m_axis = Axis::None; }

    bool Preview() const { return m_axis == Axis::Preview; }
    bool Sidebar() const { return m_axis == Axis::Sidebar; }
    bool Active() const { return m_axis != Axis::None; }

private:
    enum class Axis { None, Preview, Sidebar };
    Axis m_axis = Axis::None;
};

}   // namespace xjs
