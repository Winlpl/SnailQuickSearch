#pragma once
/*
 * xjs_search_plugin_panel_state.h — 插件接管预览面板
 *
 * SDK v4 Panel* 会话态：插件接管期间宿主不再画内置预览内容，只贴插件交付的位图。
 * 纯状态容器：预览面板可见性与重绘仍由窗口在 Begin/End 处处理。
 */
#include <QImage>

namespace xjs {

class SearchPluginPanelState {
public:
    bool Active() const { return m_active; }
    const QImage& Image() const { return m_image; }

    /* 接管开始：置活动并丢弃上一会话的旧位图（防止新会话首帧前闪旧图）。 */
    void Begin() {
        m_active = true;
        m_image = QImage();
    }

    /* 接管结束：退出活动态并释放位图。 */
    void End() {
        m_active = false;
        m_image = QImage();
    }

    /* 插件交付新位图；不判断活动态（与宿主原实现一致，由调用方保证时序）。 */
    void SetImage(const QImage& img) { m_image = img; }

private:
    bool   m_active = false;
    QImage m_image;
};

} // namespace xjs
