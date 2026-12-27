#include "xjs_delete_ask.h"

#include <QFontMetricsF>
#include <QPainter>

#include "xjs_app.h"
#include "xjs_chrome.h"
#include "xjs_i18n.h"

namespace xjs {

/* 删除确认卡几何：460 宽（左给复选框+永久删除文案留位）、内距 24、标题 16 半粗、
   正文 12.5、复选框 11.5、按钮 12 中等；按钮宽 = 文字+36、高 30、右对齐、删除左/取消右。
   Render/命中共用这一份，别在两边各算一遍。 */
struct DelAskLay {
    QRectF card, title, desc, check, box, checkText, ok, cancel;
    QFont fTitle, fDesc, fBtn, fCheck;
};

static DelAskLay DelAskLayout(const QString& descOff, const QString& descChecked, qreal W, qreal H) {
    DelAskLay a;
    a.fTitle = App::Get().UiFont(16, QFont::DemiBold);
    a.fDesc = App::Get().UiFont(12.5, QFont::Normal);
    a.fBtn = App::Get().UiFont(12, QFont::Medium);
    a.fCheck = App::Get().UiFont(11.5, QFont::Normal);
    const qreal cw = qMin<qreal>(460, W - 40);
    const qreal textW = cw - 48;
    const QFontMetricsF fmBtn(a.fBtn);
    const qreal titleH = 22;
    /* 勾选态切换不重排：两版正文先各量一次，取行数多者（参照 descH 取 max 口径） */
    const int descLines = qMax(XjsWrapTextLines(descOff, a.fDesc, textW),
                               XjsWrapTextLines(descChecked, a.fDesc, textW));
    const qreal descH = 18.8 * descLines;
    const qreal by = 24 + titleH + 8 + descH + 18;
    const qreal cancelW = fmBtn.horizontalAdvance(Tr(QStringLiteral("通用词.取消"))) + 36;
    const qreal okW = fmBtn.horizontalAdvance(Tr(QStringLiteral("通用词.删除"))) + 36;
    const qreal checkX = 24 + 15 + 8;
    const qreal leftBtn = cw - 24 - cancelW - 8 - okW;
    const qreal checkW = qMax<qreal>(60, leftBtn - 14 - checkX);
    const QString checkLabel = Tr(QStringLiteral("对话框.永久删除勾选"));
    const qreal checkH = qMax<qreal>(30, 17 * XjsWrapTextLines(checkLabel, a.fCheck, checkW) + 6);
    const qreal ch = by + checkH + 24;
    a.card = QRectF((W - cw) / 2, (H - ch) / 2, cw, ch);
    a.title = QRectF(a.card.left() + 24, a.card.top() + 20, textW, titleH);
    a.desc = QRectF(a.card.left() + 24, a.title.bottom() + 8, textW, descH);
    a.box = QRectF(a.card.left() + 24, a.card.top() + by + (checkH - 15) / 2, 15, 15);
    a.checkText = QRectF(a.box.right() + 8, a.card.top() + by, checkW, checkH);
    a.check = QRectF(a.box.left() - 4, a.card.top() + by,
                     a.checkText.right() - (a.box.left() - 4), checkH);
    const qreal btnY = a.card.top() + by + (checkH - 30) / 2;
    a.cancel = QRectF(a.card.right() - 24 - cancelW, btnY, cancelW, 30);
    a.ok = QRectF(a.cancel.left() - 8 - okW, btnY, okW, 30);
    /* 长译文把最左钮推出卡片 = 画到卡外：夹回内容左界（参照 bx 下限 24） */
    if (a.ok.left() < a.card.left() + 24) a.ok.moveLeft(a.card.left() + 24);
    if (a.cancel.left() < a.card.left() + 24) a.cancel.moveLeft(a.card.left() + 24);
    return a;
}

void XjsDeleteAsk::Open(const QVector<int>& ids, bool permanentDefault, const QPixmap& backdrop) {
    m_ids = ids;
    m_permanent = permanentDefault;
    m_focus = 0;
    m_backdrop = backdrop;
    m_open = true;
    m_hover = 0;
    m_press = 0;
}

void XjsDeleteAsk::Close() {
    m_open = false;
    m_backdrop = QPixmap();
    m_ids.clear();
    m_focus = 0;
    m_press = 0;
}

int XjsDeleteAsk::Hit(const QPointF& pt) const {
    if (m_ok.contains(pt)) return 1;
    if (m_cancel.contains(pt)) return 2;
    if (m_check.contains(pt)) return 3;
    return 0;
}

void XjsDeleteAsk::Paint(QPainter& p, qreal widthDip, qreal heightDip, const Skin& skin) {
    if (!m_open) return;
    const Skin& s = skin;
    const qreal W = widthDip, H = heightDip;
    if (!m_backdrop.isNull()) p.drawPixmap(QRectF(0, 0, W, H), m_backdrop, m_backdrop.rect());
    p.fillRect(QRectF(0, 0, W, H), QColor(15, 18, 26, 115));
    const QString descOff = Fmt(Tr(QStringLiteral("对话框.删除确认")),
                                {QString::number(m_ids.size())});
    const QString descPerm = Fmt(Tr(QStringLiteral("对话框.删除确认永久")),
                                 {QString::number(m_ids.size())});
    const QString desc = m_permanent ? descPerm : descOff;
    const DelAskLay a = DelAskLayout(descOff, descPerm, W, H);
    m_card = a.card;
    m_ok = a.ok;
    m_cancel = a.cancel;
    m_check = a.check;
    p.setPen(QPen(s.border, 1));
    p.setBrush(s.panel);
    p.drawRoundedRect(a.card, 10, 10);
    DrawAskLabel(p, Tr(QStringLiteral("通用词.删除")), a.title, a.fTitle, s.text);
    /* 正文按源样式始终 text-dim（永久态不换红字；红只属于危险按钮） */
    XjsDrawWrapText(p, desc, a.desc, a.fDesc, s.textDim, 18.8);
    /* 复选框：15px、accent 勾选；整行（盒左-4 → 文案右）可点 */
    p.setPen(QPen(m_hover == 3 ? s.accent : s.border, 1));
    p.setBrush(m_permanent ? s.accent : s.panel2);
    p.drawRoundedRect(a.box, 3, 3);
    if (m_permanent) {
        p.setPen(QPen(Qt::white, 1.4));
        p.drawLine(a.box.left() + 3.4, a.box.center().y(), a.box.center().x() - 0.4, a.box.bottom() - 3.6);
        p.drawLine(a.box.center().x() - 0.4, a.box.bottom() - 3.6, a.box.right() - 3.4, a.box.top() + 3.4);
    }
    DrawAskLabel(p, Tr(QStringLiteral("对话框.永久删除勾选")), a.checkText, a.fCheck, s.text);
    if (m_focus == 2) {
        p.setPen(QPen(s.accent, 1));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(a.check.adjusted(-2, -2, 3, 2), 6, 6);
    }
    /* 按钮行：取消在右、删除在左；焦点链 0=删除 / 1=取消 / 2=复选框。
       焦点与悬停同款着色，焦点另画 3px 环（危险红 / 普通 accent）。 */
    auto plain = [&](const QRectF& r, const QString& t, bool hot, bool foc) {
        p.setPen(QPen(hot ? s.textDim : s.border, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(r, 8, 8);
        DrawAskLabel(p, t, r, a.fBtn, s.text, Qt::AlignHCenter);
        if (foc) {
            p.setPen(QPen(s.accent, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(r.adjusted(-3, -3, 3, 3), 11, 11);
        }
    };
    const bool dangerHot = (m_focus == 0) || (m_hover == 1);
    const bool cancelHot = (m_focus == 1) || (m_hover == 2);
    p.setPen(QPen(dangerHot ? s.err : s.errSoft, 1));
    p.setBrush(dangerHot ? s.err : s.errSoft);
    p.drawRoundedRect(a.ok, 8, 8);
    DrawAskLabel(p, Tr(QStringLiteral("通用词.删除")), a.ok, a.fBtn,
                 dangerHot ? QColor(255, 255, 255) : s.err, Qt::AlignHCenter);
    if (m_focus == 0) {
        p.setPen(QPen(s.err, 1));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(a.ok.adjusted(-3, -3, 3, 3), 11, 11);
    }
    plain(a.cancel, Tr(QStringLiteral("通用词.取消")), cancelHot, m_focus == 1);
}

int XjsDeleteAsk::HoverAt(const QPointF& pt, bool* changed) {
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

bool XjsDeleteAsk::Press(const QPointF& pt) {
    if (!m_open) return false;
    m_press = Hit(pt);
    return true;
}

bool XjsDeleteAsk::Release(const QPointF& pt, int* action) {
    if (!m_open) return false;
    if (action) *action = 0;
    const int press = m_press;
    m_press = 0;
    if (press == 3 && m_check.contains(pt)) {
        m_permanent = !m_permanent;
        if (action) *action = 3;
        return true;
    }
    if (press == 1 && m_ok.contains(pt)) {
        if (action) *action = 1;
        return true;
    }
    if (press == 2 && m_cancel.contains(pt)) {
        Close();
        if (action) *action = 2;
        return true;
    }
    return true;   /* 模态期间任何点击都吞掉 */
}

} // namespace xjs
