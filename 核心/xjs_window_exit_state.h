#pragma once
/*
 * xjs_window_exit_state.h — 窗口退出/失焦消失的互斥标记
 *
 * 【职责】只记“正在退出”与“失焦消失进行中”两个瞬时态。
 * 【边界】不调 QApplication::quit / hide / close，不碰配置；真正退出与收托盘仍由宿主执行。
 */
namespace xjs {

class WindowExitState {
public:
    bool QuitRequested() const { return m_quitRequested; }
    void SetQuitRequested(bool on) { m_quitRequested = on; }

    bool BlurClosing() const { return m_blurClosing; }
    void SetBlurClosing(bool on) { m_blurClosing = on; }

private:
    bool m_quitRequested = false;
    bool m_blurClosing = false;   /* 失焦消失进行中，防 hide/close 重入 */
};

}   // namespace xjs
