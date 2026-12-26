#include "xjs_lightbox.h"

#include <QFontMetricsF>
#include <QPainter>

#include "xjs_app.h"
#include "xjs_chrome.h"
#include "xjs_i18n.h"

namespace xjs {

bool XjsLightbox::Open(const QImage& image, int rotation) {
    if (image.isNull()) return false;
    m_lbImg = image;
    /* 预缩前统一成可缩放格式；无 alpha 的图落 RGB32（GIF/索引色缩放会整张空） */
    if (m_lbImg.hasAlphaChannel()) {
        if (m_lbImg.format() != QImage::Format_ARGB32_Premultiplied)
            m_lbImg = m_lbImg.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    } else if (m_lbImg.format() != QImage::Format_RGB32) {
        m_lbImg = m_lbImg.convertToFormat(QImage::Format_RGB32);
    }
    m_lbScale = 1;
    m_lbFit = true;
    m_lbRot = rotation;
    m_lbPan = QPointF();
    m_lbPannable = false;
    m_lbHover = 0;
    m_lbPress = 0;
    m_lbScaled = QImage();
    m_lbScaledRot = -1;
    m_lbRotL = m_lbRotR = m_lbOne = m_lbFitR = m_lbImgRect = QRectF();
    m_lightbox = true;
    return true;
}

bool XjsLightbox::ReplaceImage(const QImage& image) {
    if (!m_lightbox || image.isNull()) return false;
    m_lbImg = image;
    if (m_lbImg.hasAlphaChannel()) {
        if (m_lbImg.format() != QImage::Format_ARGB32_Premultiplied)
            m_lbImg = m_lbImg.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    } else if (m_lbImg.format() != QImage::Format_RGB32) {
        m_lbImg = m_lbImg.convertToFormat(QImage::Format_RGB32);
    }
    /* 只作废预缩缓存；m_lbScale/m_lbFit/m_lbRot/m_lbPan 保留，Paint 会按新尺寸重算并夹取。 */
    m_lbScaled = QImage();
    m_lbScaledRot = -1;
    m_lbScaledW = 0;
    m_lbScaledH = 0;
    m_lbScaledScale = 0;
    return true;
}

void XjsLightbox::Close() {
    if (!m_lightbox) return;
    m_lightbox = false;
    m_lbDragging = false;
    m_lbHover = 0;
    m_lbPress = 0;
}

int XjsLightbox::Hit(const QPointF& pt) const {
    if (m_lbRotL.contains(pt)) return 10;   /* 左旋 */
    if (m_lbRotR.contains(pt)) return 11;   /* 右旋 */
    if (m_lbFitR.contains(pt)) return 12;   /* 适应窗口 */
    if (m_lbOne.contains(pt)) return 13;    /* 1:1 原始像素 */
    return 0;
}

int XjsLightbox::Run(int cmd) {
    if (cmd == 10 || cmd == 11) {
        m_lbPan = QPointF();
        return cmd == 10 ? -1 : 1;
    }
    if (cmd == 12) {
        m_lbFit = true;
        m_lbPan = QPointF();
    } else if (cmd == 13) {
        m_lbFit = false;
        m_lbScale = 1;
        m_lbPan = QPointF();
    }
    return 0;
}

void XjsLightbox::Paint(QPainter& p, qreal uiZoom, qreal widthDip, qreal heightDip, const Skin& skin) {
    if (!m_lightbox || m_lbImg.isNull()) return;
    const Skin& s = skin;
    QColor mask = s.bg1;
    mask.setAlphaF(0.6f);                   /* 同款模态钟罩：底色 60%，不是纯黑 */
    p.save();
    p.scale(uiZoom, uiZoom);
    const qreal W = widthDip, H = heightDip;
    p.fillRect(QRectF(0, 0, W, H), mask);

    const qreal tbH = 30;                   /* 底部工具条带高 */
    const qreal margin = 24;
    const qreal ty = H - tbH;
    const QImage rotated = m_lbImg.transformed(QTransform().rotate(m_lbRot));
    const qreal availH = qMax<qreal>(H - margin * 2 - tbH, 60);
    qreal base = qMin((W - margin * 2) / qMax(1, rotated.width()),
                      availH / qMax(1, rotated.height()));
    base = qMin<qreal>(base, 4.0);          /* 适应态上限 4×（同现有版） */
    if (m_lbFit) m_lbScale = base;
    else m_lbScale = qBound<qreal>(0.05, m_lbScale, 4.0);

    const qreal dw = rotated.width() * m_lbScale;
    const qreal dh = rotated.height() * m_lbScale;
    const qreal maxPanX = qMax<qreal>((dw - W) / 2, 0);
    const qreal maxPanY = qMax<qreal>((dh - ty) / 2, 0);
    m_lbPan.setX(qBound(-maxPanX, m_lbPan.x(), maxPanX));
    m_lbPan.setY(qBound(-maxPanY, m_lbPan.y(), maxPanY));
    m_lbPannable = maxPanX > 0 || maxPanY > 0;

    const qreal bx = qFloor((W - dw) / 2 + m_lbPan.x() + 0.5);
    const qreal by = qFloor((ty - dh) / 2 + m_lbPan.y() + 0.5);
    m_lbImgRect = QRectF(bx, by, dw, dh);

    /* 图像：裁到工具条带上缘，放大图不盖工具条 */
    p.save();
    p.setClipRect(QRectF(0, 0, W, ty));
    p.fillRect(m_lbImgRect, QColor(0, 0, 0, 90));
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const int tw = qMax(1, int(dw)), th = qMax(1, int(dh));
    if (m_lbScaled.isNull() || m_lbScaledRot != m_lbRot || m_lbScaledW != tw ||
        m_lbScaledH != th || !qFuzzyCompare(m_lbScaledScale, m_lbScale)) {
        qreal cap = 1;                 /* 单张上限 4096（同现有版位图上限） */
        if (tw > 4096 || th > 4096) cap = qMin(4096.0 / tw, 4096.0 / th);
        m_lbScaled = (m_lbRot ? rotated : m_lbImg)
                         .scaled(qMax(1, int(tw * cap)), qMax(1, int(th * cap)),
                                 Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        m_lbScaledRot = m_lbRot;
        m_lbScaledW = tw;
        m_lbScaledH = th;
        m_lbScaledScale = m_lbScale;
    }
    p.drawImage(m_lbImgRect, m_lbScaled);
    p.setPen(QPen(s.border, 1));
    p.setBrush(Qt::NoBrush);
    p.drawRect(m_lbImgRect.adjusted(0.5, 0.5, -0.5, -0.5));
    p.restore();

    /* 工具条上缘分隔线 */
    p.setPen(QPen(s.border, 1));
    p.drawLine(QPointF(0, ty), QPointF(W, ty));

    /* 居中一组：左旋 / 右旋 / 1:1 / 适应 / 原始尺寸·当前比例 */
    const QFont fTiny = App::Get().UiFont(11, QFont::Normal);
    const QString fitLabel = Tr(QStringLiteral("预览.适应"));
    const qreal fitW = QFontMetricsF(fTiny).horizontalAdvance(fitLabel) + 16;
    const QString fullInfo = QStringLiteral("%1×%2 · %3%")
                                 .arg(m_lbImg.width())
                                 .arg(m_lbImg.height())
                                 .arg(int(m_lbScale * 100 + 0.5));
    const QString shortInfo = QStringLiteral("%1%").arg(int(m_lbScale * 100 + 0.5));
    qreal infoW = QFontMetricsF(fTiny).horizontalAdvance(fullInfo);
    qreal total = 24 + 6 + 24 + 8 + 34 + 6 + fitW + 16 + infoW;
    QString info = fullInfo;
    if (total > W - 16) {
        info = shortInfo;
        infoW = QFontMetricsF(fTiny).horizontalAdvance(info);
        total = 24 + 6 + 24 + 8 + 34 + 6 + fitW + 16 + infoW;
    }
    qreal x0 = qFloor((W - total) / 2 + 0.5);
    const qreal ty2 = ty + 3;

    m_lbRotL = QRectF(x0, ty2, 24, 24);
    x0 += 30;
    m_lbRotR = QRectF(x0, ty2, 24, 24);
    x0 += 32;
    m_lbOne = QRectF(x0, ty2, 34, 24);
    x0 += 40;
    m_lbFitR = QRectF(x0, ty2, fitW, 24);
    x0 += fitW + 16;
    const QRectF infoR(x0, ty2 + 3, infoW + 4, 18);

    auto iconBtn = [&](const QRectF& r, int kind, bool hover) {
        if (hover) p.fillRect(r, s.rowHover);
        const QPointF c = r.center();
        const QColor bc = hover ? s.text : s.textDim;
        p.setPen(QPen(bc, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const qreal rr = 4.2;
        p.drawEllipse(c, rr, rr);
        const qreal dir = (kind == 4) ? 1.0 : -1.0;   /* 右旋箭头朝右，左旋镜像 */
        const QPointF a(c.x() + dir * 2.5, c.y() - rr);
        p.drawLine(QPointF(a.x() - dir * 2.2, a.y() - 1.8), a);
        p.drawLine(a, QPointF(a.x() - dir * 2.2, a.y() + 1.8));
    };
    auto textBtn = [&](const QRectF& r, const QString& text, bool hover) {
        p.setPen(QPen(hover ? s.accent : s.border, 1));
        p.setBrush(hover ? s.rowHover : s.panel2);
        p.drawRoundedRect(r, 5, 5);
        DrawEllText(p, text, r, fTiny, hover ? s.text : s.textDim, Qt::AlignHCenter);
    };

    iconBtn(m_lbRotL, 3, m_lbHover == 10);
    iconBtn(m_lbRotR, 4, m_lbHover == 11);
    textBtn(m_lbOne, QStringLiteral("1:1"), m_lbHover == 13);
    textBtn(m_lbFitR, fitLabel, m_lbHover == 12);
    p.setFont(fTiny);
    p.setPen(s.textFaint);
    p.drawText(infoR, Qt::AlignLeft | Qt::AlignVCenter, info);
    p.restore();
}

void XjsLightbox::Zoom(bool in) {
    if (!m_lightbox) return;
    m_lbFit = false;
    const qreal z = in ? m_lbScale * 1.25 : m_lbScale / 1.25;
    m_lbScale = qBound<qreal>(0.05, z, 4.0);   /* 同现有版：5%~400%，每格 ×1.25 */
}

int XjsLightbox::HoverAt(const QPointF& pt, bool* changed) {    if (!m_lightbox) {
        if (changed) *changed = false;
        return 0;
    }
    const int hover = Hit(pt);
    const bool diff = hover != m_lbHover;
    m_lbHover = hover;
    if (changed) *changed = diff;
    return hover;
}

bool XjsLightbox::Press(const QPointF& pt, bool* closeRequested) {
    if (!m_lightbox) return false;
    const int cmd = Hit(pt);
    if (cmd) {
        m_lbPress = cmd;                   /* 松开仍命中才执行（同现有版） */
        return true;
    }
    if (m_lbPannable && m_lbImgRect.contains(pt)) {
        m_lbDragging = true;
        m_lbDragFrom = pt;
    } else {
        if (closeRequested) *closeRequested = true;   /* 点工具条外任意处/图面外 = 关闭 */
    }
    return true;
}

bool XjsLightbox::Release(const QPointF& pt, int* cmd, bool* closeRequested) {
    if (!m_lightbox) return false;
    if (m_lbDragging) {
        m_lbDragging = false;
        if (qAbs(pt.x() - m_lbDragFrom.x()) + qAbs(pt.y() - m_lbDragFrom.y()) <= 5) {
            if (closeRequested) *closeRequested = true;   /* 拖动没成 = 点击关闭 */
        }
        return true;
    }
    if (m_lbPress) {
        if (Hit(pt) == m_lbPress && cmd) *cmd = m_lbPress;
        m_lbPress = 0;
        return true;
    }
    return false;
}

void XjsLightbox::Drag(const QPointF& pt) {
    if (!m_lbDragging) return;
    m_lbPan += pt - m_lbDragFrom;
    m_lbDragFrom = pt;
}

} // namespace xjs
