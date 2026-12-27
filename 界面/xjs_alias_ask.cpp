#include "xjs_alias_ask.h"

#include <QFont>
#include <QFontMetricsF>
#include <QPainter>
#include <QPen>

#include "xjs_app.h"
#include "xjs_chrome.h"
#include "xjs_i18n.h"

namespace xjs {

namespace {

struct AliasAskLay {
    QRectF card, title, desc, input, ok, cancel;
    QFont fTitle, fDesc, fInput, fBtn;
};

/* 参照自绘输入对话框（xjs_dialogs.cpp XjsShowInputDialog）：宽 380、左右 16、
   标题 12 起、说明 36 起（11px / 16.5 行距）、输入框 30 高、按钮 80×30 右下。
   这里是窗内模态卡，不另建顶层窗；几何与参照同一套数值。 */
AliasAskLay AliasAskLayoutFor(const QString& desc, qreal W, qreal H) {
    AliasAskLay a;
    a.fTitle = App::Get().UiFont(16, QFont::DemiBold);
    a.fDesc = App::Get().UiFont(11, QFont::Normal);
    a.fInput = App::Get().UiFont(13, QFont::Normal);
    a.fBtn = App::Get().UiFont(12, QFont::Medium);
    const qreal cw = qMin<qreal>(380, W - 40);
    const qreal textW = cw - 32;
    const int descLines = XjsWrapTextLines(desc, a.fDesc, textW);
    const qreal descH = qMax<qreal>(18, 16.5 * descLines);   /* 空/短说明保底一行带（参照） */
    const qreal inputTop = 36 + descH + 6;
    const qreal by = inputTop + 30 + 26;
    const qreal ch = by + 30 + 12;
    a.card = QRectF((W - cw) / 2, (H - ch) / 2, cw, ch);
    a.title = QRectF(a.card.left() + 16, a.card.top() + 12, textW, 22);
    a.desc = QRectF(a.card.left() + 16, a.card.top() + 36, textW, descH);
    a.input = QRectF(a.card.left() + 16, a.card.top() + inputTop, textW, 30);
    a.ok = QRectF(a.card.left() + cw - 112, a.card.top() + by, 80, 30);
    a.cancel = QRectF(a.card.left() + cw - 200, a.card.top() + by, 80, 30);
    return a;
}

}   // namespace

void AliasAskCard::Open(int purpose, const QString& title, const QString& desc,
                        const QVector<int>& ids, const QString& text,
                        const QPixmap& backdrop, qreal W, qreal H) {
    m_open = true;
    m_purpose = purpose;
    m_title = title;
    m_desc = desc;
    m_descIsError = false;
    m_ids = ids;
    /* 与旧实现一致：每次打开都从干净文本态起步，只带初始文本与末尾光标。 */
    m_edit = TextEditState();
    m_edit.text = text;
    m_edit.preedit.clear();
    m_edit.caret = text.size();
    m_edit.selStart = m_edit.selEnd = -1;
    m_edit.anchor = -1;
    m_edit.caretOn = true;
    m_edit.scroll = 0;
    m_backdrop = backdrop;
    m_hover = 0;
    m_press = 0;
    m_blinkTimer = 0;
    Layout(W, H);
}

void AliasAskCard::Close() {
    /* 旧实现的 m_alias = AliasAskState()：整卡会话一次归零。 */
    *this = AliasAskCard();
}

void AliasAskCard::SetError(const QString& error, qreal W, qreal H) {
    if (!m_open) return;
    m_desc = error;
    m_descIsError = true;
    Layout(W, H);
}

void AliasAskCard::ClearError(qreal W, qreal H) {
    if (!m_open || !m_descIsError) return;
    m_desc.clear();
    m_descIsError = false;
    Layout(W, H);
}

void AliasAskCard::Layout(qreal W, qreal H) {
    const AliasAskLay a = AliasAskLayoutFor(m_desc, W, H);
    m_card = a.card;
    m_input = a.input;
    m_ok = a.ok;
    m_cancel = a.cancel;
}

bool AliasAskCard::HoverAt(const QPointF& pt) {
    if (!m_open) return false;
    int hv = 0;
    if (m_ok.contains(pt)) hv = 1;
    else if (m_cancel.contains(pt)) hv = 2;
    if (hv == m_hover) return false;
    m_hover = hv;
    return true;
}

void AliasAskCard::Paint(QPainter& p, qreal W, qreal H, const Skin& skin) {
    if (!m_open) return;
    const Skin& s = skin;
    if (!m_backdrop.isNull())
        p.drawPixmap(QRectF(0, 0, W, H), m_backdrop, m_backdrop.rect());
    p.fillRect(QRectF(0, 0, W, H), QColor(15, 18, 26, 115));
    Layout(W, H);
    const AliasAskLay a = AliasAskLayoutFor(m_desc, W, H);
    p.setPen(QPen(s.borderStrong, 1));
    p.setBrush(s.panel);
    p.drawRoundedRect(a.card, 10, 10);
    DrawAskLabel(p, m_title.isEmpty() ? Tr(QStringLiteral("右键菜单.设置别名")) : m_title,
                 a.title, a.fTitle, s.text);
    XjsDrawWrapText(p, m_desc, a.desc, a.fDesc, m_descIsError ? s.err : s.textDim, 16.5);

    p.setPen(QPen(m_descIsError ? s.err : s.accent, 1.2));
    p.setBrush(s.panel2);
    p.drawRoundedRect(a.input, 6, 6);
    /* 内容区左右内缩 9/6、上下 2（参照输入对话框 s.editText）：
       文本、选区、光标、点选命中共用这个矩形，否则文字会贴左框。 */
    const QRectF tr = a.input.adjusted(9, 2, -6, -2);
    QFontMetricsF fm(a.fInput);
    p.setFont(a.fInput);
    p.save();
    p.setClipRect(tr);
    const qreal off = m_edit.scroll;
    if (m_edit.text.isEmpty() && m_edit.preedit.isEmpty()) {
        p.setPen(s.textFaint);
        /* 占位文字右让 2px：空内容时插入光标贴在 tr.left()，避免被占位首字盖住 */
        const QString placeholder = m_purpose == 1 ? QStringLiteral("收藏.添加占位")
                                  : m_purpose == 2 ? QStringLiteral("对话框.重命名占位符")
                                                   : QStringLiteral("对话框.别名留空提示");
        p.drawText(tr.adjusted(2, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, Tr(placeholder));
    } else {
        if (m_edit.selEnd > m_edit.selStart) {
            const qreal x1 = tr.left() - off + fm.horizontalAdvance(m_edit.text.left(m_edit.selStart));
            const qreal x2 = tr.left() - off + fm.horizontalAdvance(m_edit.text.left(m_edit.selEnd));
            const qreal l = qMax(x1, tr.left());
            const qreal r = qMin(x2, tr.right());
            if (r > l) p.fillRect(QRectF(l, tr.top() + 1, r - l, tr.height() - 2), s.accentSoft);
        }
        p.setPen(s.text);
        p.drawText(QRectF(tr.left() - off, tr.top(), fm.horizontalAdvance(m_edit.text) + 4, tr.height()),
                   Qt::AlignVCenter | Qt::AlignLeft, m_edit.text);
        if (!m_edit.preedit.isEmpty()) {
            const qreal x = tr.left() - off + fm.horizontalAdvance(m_edit.text.left(m_edit.caret));
            QFont pf = a.fInput;
            pf.setUnderline(true);
            p.setFont(pf);
            p.setPen(s.text);
            p.drawText(QRectF(x, tr.top(), qMax<qreal>(0, tr.right() - x), tr.height()),
                       Qt::AlignVCenter | Qt::AlignLeft, m_edit.preedit);
            p.setFont(a.fInput);
        }
    }
    p.restore();

    /* 光标始终绘制：空内容时贴在输入框左缘并闪烁；中文预编辑期落在预编辑末尾。
       必须画在裁剪区恢复之后：空内容光标 x == tr.left()，留在裁剪内会被整条裁掉。 */
    if (m_edit.caretOn) {
        qreal x = tr.left() - off + fm.horizontalAdvance(m_edit.text.left(m_edit.caret));
        if (!m_edit.preedit.isEmpty()) x += fm.horizontalAdvance(m_edit.preedit);
        x = qBound(tr.left(), x, qMax<qreal>(tr.left(), tr.right() - 1));
        p.setPen(QPen(s.text, 1));
        p.drawLine(QPointF(x, tr.top() + 5), QPointF(x, tr.bottom() - 5));
    }

    /* 按钮：参照输入对话框 = 描边式（确定 accent 描边/文字，取消 border 描边/text-dim 文字），
       悬停只换填充为 border，不改成实心强调色。 */
    const bool okHot = (m_hover == 1);
    p.setPen(QPen(s.accent, 1));
    p.setBrush(okHot ? s.border : s.panel2);
    p.drawRoundedRect(a.ok, 6, 6);
    DrawAskLabel(p, Tr(QStringLiteral("通用词.确定")), a.ok, a.fBtn, s.accent, Qt::AlignHCenter);
    const bool cancelHot = (m_hover == 2);
    p.setPen(QPen(s.border, 1));
    p.setBrush(cancelHot ? s.border : s.panel2);
    p.drawRoundedRect(a.cancel, 6, 6);
    DrawAskLabel(p, Tr(QStringLiteral("通用词.取消")), a.cancel, a.fBtn, s.textDim, Qt::AlignHCenter);
}

}   // namespace xjs
