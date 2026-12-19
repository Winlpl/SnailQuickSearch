#include "xjs_canvas.h"

#include <QtMath>

namespace xjs {

void Canvas::Begin(int widthDip, int heightDip, qreal dpr, qreal zoom) {
    if (widthDip <= 0 || heightDip <= 0) return;
    if (dpr <= 0) dpr = 1.0;
    if (zoom <= 0) zoom = 1.0;
    m_dpr = dpr;
    /* 上一帧异常路径没 End 时先收口，避免 QPainter 重入 */
    if (m_p.isActive()) m_p.end();

    const int devW = qRound(widthDip * dpr);
    const int devH = qRound(heightDip * dpr);

    if (m_img.isNull() || m_wDip != widthDip || m_hDip != heightDip ||
        m_img.width() != devW || m_img.height() != devH) {
        m_img = QImage(devW, devH, QImage::Format_ARGB32_Premultiplied);
        m_wDip = widthDip;
        m_hDip = heightDip;
    }

    /* QPainter 对 QImage 永远按图像像素工作，DPR 只影响 QImage 被 drawImage 时的缩放。
       若这里先给 m_img 设 dpr、下面又 scale(dpr)，坐标会被放大两次（125% 屏上 UI
       实际按 156% 画，右侧控件被裁出画面、命中还停在 DIP 坐标）。先按 1.0 起画，
       End() 再挂回 dpr 供 drawImage 还原到 DIP。 */
    m_img.setDevicePixelRatio(1.0);
    m_p.begin(&m_img);
    /* 自绘几何必须开 AA；文字 AA 在这条路径下是灰度（D6 口径），别去追 ClearType。 */
    m_p.setRenderHint(QPainter::Antialiasing, true);
    m_p.setRenderHint(QPainter::TextAntialiasing, true);
    m_p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    /* 背缓冲里坐标用 DIP：一次性把变换设好，后续所有绘制不碰缩放。
       页面缩放作用于内容坐标空间，窗口客户区尺寸不变（与 DPR 同构）。 */
    m_p.scale(dpr * zoom, dpr * zoom);
}

void Canvas::End() {
    if (m_p.isActive()) m_p.end();
    /* 画完再挂 dpr：QPainter 已按 DIP 画进物理像素位图，Image() 交给
       QPainter::drawImage 时按 dpr 缩回 DIP，不能和 Begin 的 scale 叠加。 */
    m_img.setDevicePixelRatio(m_dpr);
}

void Canvas::Release() {
    if (m_p.isActive()) m_p.end();
    m_img = QImage();
    m_wDip = 0;
    m_hDip = 0;
}

} // namespace xjs
