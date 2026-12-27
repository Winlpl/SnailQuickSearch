#include "xjs_confirm_dialog.h"

#include <QFontMetricsF>
#include <QPainter>

#include "xjs_app.h"
#include "xjs_chrome.h"
#include "xjs_i18n.h"

namespace xjs {

namespace {

struct ConfirmDialogLay {
    QRectF card, title, desc, ok, cancel;
    QFont fTitle, fDesc, fBtn;
};

/* 绘制与命中共用一份布局，避免两边漂移。两套视觉的差异全在 style 里：
   卡宽 / 标题是否换行 / 标题顶距 / 按钮行基准 / 底部留白 / 长译文夹钮方式。 */
ConfirmDialogLay ConfirmDialogLayout(const QString& title, const QString& desc,
                                     const QString& okText, const QString& cancelText,
                                     bool hasCancel, qreal W, qreal H,
                                     const ConfirmDialogStyle& st) {
    ConfirmDialogLay a;
    a.fTitle = App::Get().UiFont(16, QFont::DemiBold);
    a.fDesc = App::Get().UiFont(12.5, QFont::Normal);
    a.fBtn = App::Get().UiFont(12, QFont::Medium);
    const qreal cw = qMin<qreal>(st.cardWidth, W - 40);
    const qreal textW = cw - 48;
    const QFontMetricsF fmBtn(a.fBtn);
    qreal titleH = 22;
    if (st.wrapTitle && !title.isEmpty())
        titleH = 22 * XjsWrapTextLines(title, a.fTitle, textW);
    /* 长正文（例如崩溃报告全文）不能把卡片撑出窗口或把按钮推出卡外：
       卡片高度封顶在窗口内（H - 40），正文高度让位给按钮行，绘制侧再按 desc 矩形裁剪。 */
    const qreal maxCh = qMax<qreal>(150.0, H - 40);
    const qreal descWantedH = desc.isEmpty() ? 0 : 18.8 * XjsWrapTextLines(desc, a.fDesc, textW);
    qreal by = st.buttonBase + titleH + 8 + descWantedH + 18;
    qreal ch = qMin(by + 30 + st.bottomPad, maxCh);
    by = qMin(by, ch - 30 - st.bottomPad);
    by = qMax(st.titleTop + titleH + 8, by);
    ch = qMax(ch, by + 30 + st.bottomPad);
    const qreal okW = fmBtn.horizontalAdvance(okText) + 36;
    const qreal cancelW = hasCancel ? fmBtn.horizontalAdvance(cancelText) + 36 : 0;
    a.card = QRectF((W - cw) / 2, qMax<qreal>(20.0, (H - ch) / 2), cw, ch);
    a.title = QRectF(a.card.left() + 24, a.card.top() + st.titleTop, textW, titleH);
    const qreal descH = qMin(descWantedH, qMax<qreal>(0.0, (a.card.top() + by - 8) - (a.title.bottom() + 8)));
    a.desc = QRectF(a.card.left() + 24, a.title.bottom() + 8, textW, descH);
    const qreal right = a.card.right() - 24;
    if (!hasCancel) {
        a.ok = QRectF(right - okW, a.card.top() + by, okW, 30);
    } else {
        a.cancel = QRectF(right - cancelW, a.card.top() + by, cancelW, 30);
        a.ok = QRectF(a.cancel.left() - 8 - okW, a.card.top() + by, okW, 30);
        /* 长译文把最左钮推出卡片 = 画到卡外：夹回内容左界（参照 bx 下限 24）。
           主窗只夹主动作并把取消右移；设置窗两钮各自左夹。 */
        if (st.clampEachButton) {
            if (a.ok.left() < a.card.left() + 24) a.ok.moveLeft(a.card.left() + 24);
            if (a.cancel.left() < a.card.left() + 24) a.cancel.moveLeft(a.card.left() + 24);
        } else if (a.ok.left() < a.card.left() + 24) {
            a.ok.moveLeft(a.card.left() + 24);
            a.cancel.moveRight(a.card.right() - 24);
        }
    }
    return a;
}

} // namespace

ConfirmDialogStyle XjsConfirmDialog::WideAccentStyle() {
    ConfirmDialogStyle s;
    s.cardWidth = 460;
    s.titleTop = 16;
    s.buttonBase = 20;
    s.bottomPad = 20;
    s.wrapTitle = false;
    s.dangerOk = false;
    s.clampEachButton = false;
    return s;
}

ConfirmDialogStyle XjsConfirmDialog::NarrowDangerStyle() {
    ConfirmDialogStyle s;
    s.cardWidth = 380;
    s.titleTop = 20;
    s.buttonBase = 24;
    s.bottomPad = 24;
    s.wrapTitle = true;
    s.dangerOk = true;
    s.clampEachButton = true;
    return s;
}

void XjsConfirmDialog::Open(const QString& title, const QString& desc,
                            const QString& okText, const QString& cancelText,
                            bool hasCancel, const ConfirmDialogStyle& style,
                            const QPixmap& backdrop) {
    m_title = title;
    m_desc = desc;
    m_okText = okText;
    m_cancelText = cancelText;
    m_hasCancel = hasCancel;
    m_style = style;
    m_backdrop = backdrop;
    m_open = true;
    m_hover = 0;
    m_focus = 0;
    m_press = 0;
}

void XjsConfirmDialog::Close() {
    m_open = false;
    m_title.clear();
    m_desc.clear();
    m_okText.clear();
    m_cancelText.clear();
    m_hasCancel = false;
    m_backdrop = QPixmap();
    m_hover = 0;
    m_focus = 0;
    m_press = 0;
}

int XjsConfirmDialog::Hit(const QPointF& pt) const {
    if (m_ok.contains(pt)) return 1;
    if (m_hasCancel && m_cancel.contains(pt)) return 2;
    return 0;
}

void XjsConfirmDialog::Paint(QPainter& p, qreal widthDip, qreal heightDip, const Skin& skin) {
    if (!m_open) return;
    const Skin& s = skin;
    const qreal W = widthDip, H = heightDip;
    if (!m_backdrop.isNull())
        p.drawPixmap(QRectF(0, 0, W, H), m_backdrop, m_backdrop.rect());
    p.fillRect(QRectF(0, 0, W, H), QColor(15, 18, 26, 115));

    const QString cancelText = m_hasCancel ? m_cancelText : QString();
    const ConfirmDialogLay a =
        ConfirmDialogLayout(m_title, m_desc, m_okText, cancelText, m_hasCancel, W, H, m_style);
    m_card = a.card;
    m_ok = a.ok;
    m_cancel = a.cancel;
    p.setPen(QPen(s.border, 1));
    p.setBrush(s.panel);
    p.drawRoundedRect(a.card, 10, 10);
    if (m_style.wrapTitle)
        XjsDrawWrapText(p, m_title, a.title, a.fTitle, s.text, 22);
    else
        DrawAskLabel(p, m_title, a.title, a.fTitle, s.text);
    p.save();
    p.setClipRect(a.desc, Qt::IntersectClip);
    XjsDrawWrapText(p, m_desc, a.desc, a.fDesc, s.textDim, 18.8);
    p.restore();

    const bool okHot = (m_hover == 1) || (m_focus == 0);
    if (m_style.dangerOk) {
        p.setPen(QPen(okHot ? s.err : s.errSoft, 1));
        p.setBrush(okHot ? s.err : s.errSoft);
        p.drawRoundedRect(a.ok, 8, 8);
        DrawAskLabel(p, m_okText, a.ok, a.fBtn,
                     okHot ? QColor(255, 255, 255) : s.err, Qt::AlignHCenter);
        if (m_focus == 0) {
            p.setPen(QPen(s.err, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(a.ok.adjusted(-3, -3, 3, 3), 11, 11);
        }
    } else {
        p.setPen(QPen(s.accent, 1));
        p.setBrush(okHot ? s.accent.lighter(112) : s.accent);
        p.drawRoundedRect(a.ok, 8, 8);
        DrawAskLabel(p, m_okText, a.ok, a.fBtn, QColor(255, 255, 255), Qt::AlignHCenter);
        if (m_focus == 0) {
            p.setPen(QPen(s.accent, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(a.ok.adjusted(-3, -3, 3, 3), 11, 11);
        }
    }
    if (m_hasCancel) {
        const bool cancelHot = (m_hover == 2) || (m_focus == 1);
        p.setPen(QPen(cancelHot ? s.textDim : s.border, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(a.cancel, 8, 8);
        DrawAskLabel(p, m_cancelText, a.cancel, a.fBtn, s.text, Qt::AlignHCenter);
        if (m_focus == 1) {
            p.setPen(QPen(s.accent, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(a.cancel.adjusted(-3, -3, 3, 3), 11, 11);
        }
    }
}

void XjsConfirmDialog::Layout(qreal widthDip, qreal heightDip) {
    if (!m_open) return;
    const QString cancelText = m_hasCancel ? m_cancelText : QString();
    const ConfirmDialogLay a = ConfirmDialogLayout(
        m_title, m_desc, m_okText, cancelText, m_hasCancel, widthDip, heightDip, m_style);
    m_card = a.card;
    m_ok = a.ok;
    m_cancel = a.cancel;
}

int XjsConfirmDialog::HoverAt(const QPointF& pt, bool* changed) {
    if (!m_open) {
        if (changed) *changed = false;
        return 0;
    }
    const int hv = Hit(pt);
    const bool diff = hv != m_hover;
    m_hover = hv;
    if (changed) *changed = diff;
    return hv;
}

bool XjsConfirmDialog::Press(const QPointF& pt) {
    if (!m_open) return false;
    m_press = Hit(pt);
    return true;
}

int XjsConfirmDialog::Release(const QPointF& pt) {
    if (!m_open) return 0;
    const int press = m_press;
    m_press = 0;
    if (press == 1 && m_ok.contains(pt)) return 1;
    if (press == 2 && m_hasCancel && m_cancel.contains(pt)) {
        Close();
        return 2;
    }
    if (press == 0 && !m_card.contains(pt)) {
        Close();
        return 2;
    }
    return 0;
}

} // namespace xjs
