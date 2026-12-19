#pragma once
/*
 * xjs_search_window_frame_state.h — 搜索窗外框状态
 *
 * 标题 / 内容坐标尺寸 / 实际客户区尺寸 / 置顶 / 最大化 / 搜索框焦点。
 * 尺寸换算只在这里做：内容坐标 = qRound(实际客户区 / 页面缩放)。
 */
#include <QString>
#include <QtGlobal>

namespace xjs {

class SearchWindowFrameState {
public:
    explicit SearchWindowFrameState(const QString& title = QString()) : m_title(title) {}

    const QString& Title() const { return m_title; }
    void SetTitle(const QString& title) { m_title = title; }

    int WidthDip() const { return m_wDip; }
    int HeightDip() const { return m_hDip; }

    /* 实参 = 客户区实际 DIP；返回 false = 实际尺寸与换算后的内容尺寸都没变。 */
    bool SetSizeDip(int actualW, int actualH, qreal zoom) {
        const int wDip = qRound(actualW / zoom);
        const int hDip = qRound(actualH / zoom);
        if (actualW == m_actualW && actualH == m_actualH &&
            wDip == m_wDip && hDip == m_hDip) return false;
        m_actualW = actualW;
        m_actualH = actualH;
        m_wDip = wDip;
        m_hDip = hDip;
        return true;
    }

    /* 页面缩放变化：只按保存的实际尺寸重算内容尺寸；返回 false = 同档无变化。 */
    bool RelayoutForZoom(qreal zoom) {
        const int wDip = qRound(m_actualW / zoom);
        const int hDip = qRound(m_actualH / zoom);
        if (wDip == m_wDip && hDip == m_hDip) return false;
        m_wDip = wDip;
        m_hDip = hDip;
        return true;
    }

    bool Topmost() const { return m_topmost; }
    void SetTopmost(bool on) { m_topmost = on; }
    bool Maximized() const { return m_maximized; }
    void SetMaximized(bool on) { m_maximized = on; }

    bool SearchFocused() const { return m_searchFocused; }
    bool SetSearchFocused(bool on) {
        if (m_searchFocused == on) return false;
        m_searchFocused = on;
        return true;
    }

private:
    QString m_title;
    int     m_wDip = 0;             /* 内容坐标空间宽（= 实际客户区 / 页面缩放） */
    int     m_hDip = 0;
    int     m_actualW = 0;          /* 客户区实际 DIP：缩放变化时重新换算内容空间 */
    int     m_actualH = 0;
    bool    m_topmost = false;
    bool    m_maximized = false;
    bool    m_searchFocused = false;   /* 启动不聚焦（现有版启动帧的搜索框是普通底） */
};

} // namespace xjs
