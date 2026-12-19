#pragma once
/*
 * xjs_canvas.h — 一帧的绘制现场（离屏背缓冲 + DPI 缩放）
 *
 * 【为什么离屏】决策 D6：三平台统一走 QImage 背缓冲，文字一律灰度 AA，
 *  保证"同一份代码、同一套光栅化、同一套文字观感"。直画原生窗口会让 Windows
 *  单独拿到 ClearType，三平台从此不一致。
 *
 * 【坐标口径】调用方一律用 **DIP 坐标**（左上原点，y 向下）。Begin 里已按 DPR
 *  设置好 painter 缩放，画的时候不要自己再乘缩放。
 */
#include <QImage>
#include <QPainter>
#include <QRectF>

#include <cmath>

namespace xjs {

class Canvas {
public:
    /* widthDip/heightDip = 窗口客户区实际 DIP；zoom = 页面缩放（内容坐标 = 实际 / zoom）。 */
    void Begin(int widthDip, int heightDip, qreal dpr, qreal zoom = 1.0);
    void End();
    /* 释放背缓冲（隐藏到托盘/最小化时调用，省一块整窗 ARGB；下次 Begin 重建）。 */
    void Release();

    QPainter& P() { return m_p; }
    const QImage& Image() const { return m_img; }

    int WidthDip() const { return m_wDip; }
    int HeightDip() const { return m_hDip; }

private:
    QImage   m_img;
    QPainter m_p;
    int      m_wDip = 0;
    int      m_hDip = 0;
    qreal    m_dpr = 1.0;
};

/* 1px 直线：中心线落半像素，否则摊成两列各半亮 = 视觉发虚（现有版同款红线）。 */
inline QRectF HLine1px(qreal x0, qreal x1, qreal yDip) {
    return QRectF(x0, yDip - 0.5, x1 - x0, 1.0);
}
inline QRectF VLine1px(qreal xDip, qreal y0, qreal y1) {
    return QRectF(xDip - 0.5, y0, 1.0, y1 - y0);
}

/* 取整矩形：底与描边必须共用同一份，错半像素就会在外缘多一圈灰边。 */
inline QRectF SnapRect(const QRectF& r) {
    return QRectF(std::floor(r.left()), std::floor(r.top()),
                  std::ceil(r.right()) - std::floor(r.left()),
                  std::ceil(r.bottom()) - std::floor(r.top()));
}

/* 1px 描边矩形：以取整矩形 ±0.5 内缩。 */
inline QRectF StrokeRect1px(const QRectF& snapped) {
    return snapped.adjusted(0.5, 0.5, -0.5, -0.5);
}

} // namespace xjs
