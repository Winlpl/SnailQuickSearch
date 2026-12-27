#include "xjs_mode_dlg.h"

#include <QApplication>
#include <QClipboard>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QPainter>
#include <QPen>
#include <QVector>

#include "xjs_app.h"
#include "xjs_chrome.h"
#include "xjs_i18n.h"
#include "xjs_text_edit.h"

namespace xjs {

namespace {

struct ModeDlgRects {
    QRectF card, name, desc, tpl, type[5], scope[2], ok, cancel, del;
};

constexpr qreal kModeTplLineH = 12.5 * 1.5;   /* 模板多行行高 = 字号 × 1.5（参照 XjsEdLineH） */

/* 窗内模态卡几何：标准 470×532 DIP，标题 14 起，字段行 label 18 + 4 + 30 + 12，
   类型/范围段 28 高，模板区按剩余高度伸缩（40..96），按钮 30 高贴底。
   窗口比卡片小时卡宽/高同步收紧——640×480 下按钮必须仍在窗内（旧固定 532 把
   保存/取消/删除整排推到窗外，用户只能靠 Ctrl+Enter 保存）。 */
ModeDlgRects ModeDlgLayout(qreal W, qreal H) {
    ModeDlgRects R;
    const qreal cw = qMin<qreal>(470, qMax<qreal>(300, W - 16));
    const qreal chh = qMin<qreal>(532, qMax<qreal>(360, H - 16));
    qreal x0 = (W - cw) / 2, y0 = (H - chh) / 2;
    if (x0 < 8) x0 = 8;
    if (y0 < 8) y0 = 8;
    R.card = QRectF(x0, y0, cw, chh);
    const qreal pad = 20, lx = x0 + pad, rx = x0 + cw - pad;
    qreal y = y0 + 14 + 30 + 10;
    const qreal labelH = 18, fieldH = 30, gap = 12;
    auto fieldRow = [&](QRectF& f) {
        y += labelH + 4;
        f = QRectF(lx, y, rx - lx, fieldH);
        y = f.bottom() + gap;
    };
    fieldRow(R.name);
    fieldRow(R.desc);
    y += labelH + 4;
    {
        const qreal segW = (rx - lx - 4 * 6) / 5;
        for (int i = 0; i < 5; ++i)
            R.type[i] = QRectF(lx + i * (segW + 6), y, segW, 28);
    }
    y = R.type[0].bottom() + gap;
    y += labelH + 4;
    {
        const qreal segW = (rx - lx - 6) / 2;
        for (int i = 0; i < 2; ++i)
            R.scope[i] = QRectF(lx + i * (segW + 6), y, segW, 28);
    }
    y = R.scope[0].bottom() + gap;
    y += labelH + 4;
    const qreal btnH = 30, by = y0 + chh - pad - btnH;
    const qreal tplH = qBound<qreal>(40, by - 8 - 32 - y, 96);   /* 底部留提示两行 + 按钮 */
    R.tpl = QRectF(lx, y, rx - lx, tplH);
    R.ok = QRectF(rx - 76, by, 76, btnH);
    R.cancel = QRectF(R.ok.left() - 10 - 64, by, 64, btnH);
    R.del = QRectF(lx, by, 96, btnH);
    return R;
}

QString ModeTypeName(int type) {
    switch (type) {
    case 0: return Tr(QStringLiteral("搜索模式.通配符"));
    case 1: return Tr(QStringLiteral("搜索模式.正则"));
    case 2: return QStringLiteral("SQL");
    case 3: return QStringLiteral("Lua");
    default: return Tr(QStringLiteral("搜索模式.Lua执行"));
    }
}

QString ModeTipKey(int type) {
    switch (type) {
    case 0: return QStringLiteral("搜索框.提示通配符");
    case 1: return QStringLiteral("搜索框.提示正则");
    case 3: return QStringLiteral("搜索框.提示Lua");
    case 4: return QStringLiteral("搜索框.提示LuaExec");
    default: return QStringLiteral("搜索框.提示SQL");
    }
}

struct ModeLine { int start; int len; };

QVector<ModeLine> ModeSplitLines(const QString& s) {
    QVector<ModeLine> v;
    int start = 0;
    for (int i = 0; i <= s.size(); ++i)
        if (i == s.size() || s.at(i) == QLatin1Char('\n')) {
            v.push_back({start, i - start});
            start = i + 1;
        }
    if (v.isEmpty()) v.push_back({0, 0});
    return v;
}

void ModeLineCol(const QVector<ModeLine>& lines, int caret, int* li, int* col) {
    int l = lines.size() - 1;
    for (int i = 0; i < lines.size(); ++i)
        if (caret <= lines[i].start + lines[i].len) { l = i; break; }
    *li = l;
    *col = caret - lines[l].start;
}

qreal ModeXOf(const QFontMetricsF& fm, const QString& line, int col) {
    return fm.horizontalAdvance(line.left(qBound(0, col, line.size())));
}

int ModeColAtX(const QFontMetricsF& fm, const QString& line, qreal x) {
    return xjs::text::NearestBoundary(line, fm, x);
}

/* 词边界（参照 XjsEdWordLeft/Right：先跳空白，再跳词字符） */
int ModeWordStep(const QString& t, int i, int d) {
    if (d > 0) {
        while (i < t.size() && xjs::text::IsWordChar(t.at(i))) ++i;
        while (i < t.size() && !xjs::text::IsWordChar(t.at(i))) ++i;
        return i;
    }
    while (i > 0 && !xjs::text::IsWordChar(t.at(i - 1))) --i;
    while (i > 0 && xjs::text::IsWordChar(t.at(i - 1))) --i;
    return i;
}

QFont ModeFieldFont() { return App::Get().UiFont(12.5, QFont::Normal); }

}   // namespace

void ModeDlgCard::Open(bool edit, const QString& id, const QString& ownerName,
                       const QString& name, const QString& desc, const QString& tpl,
                       int type, int scope, const QPixmap& backdrop, qreal W, qreal H) {
    *this = ModeDlgCard();
    m_open = true;
    m_edit = edit;
    m_editId = id;
    m_ownerName = ownerName;
    m_type = qBound(0, type, 4);
    m_scope = scope == 1 ? 1 : 0;
    const QString texts[3] = {name, desc, tpl};
    for (int i = 0; i < 3; ++i) {
        m_f[i].edit.text = texts[i];
        m_f[i].edit.caret = texts[i].size();
        m_f[i].edit.caretOn = true;
    }
    m_active = 0;
    m_backdrop = backdrop;
    Layout(W, H);
}

void ModeDlgCard::Close() {
    /* 与旧实现 m_modeDlg = ModeDlgState() 同义：整卡会话一次归零。 */
    *this = ModeDlgCard();
}

void ModeDlgCard::Layout(qreal W, qreal H) {
    const ModeDlgRects R = ModeDlgLayout(W, H);
    m_card = R.card;
    m_nameR = R.name;
    m_descR = R.desc;
    m_tplR = R.tpl;
    for (int i = 0; i < 5; ++i) m_typeR[i] = R.type[i];
    for (int i = 0; i < 2; ++i) m_scopeR[i] = R.scope[i];
    m_ok = R.ok;
    m_cancel = R.cancel;
    m_del = R.del;
}

int ModeDlgCard::FieldAt(const QPointF& pt) const {
    if (m_nameR.contains(pt)) return 0;
    if (m_descR.contains(pt)) return 1;
    if (m_tplR.contains(pt)) return 2;
    return -1;
}

QRectF ModeDlgCard::TextArea(int field) const {
    const QRectF r = field == 0 ? m_nameR : field == 1 ? m_descR : m_tplR;
    return r.adjusted(10, 0, -10, 0);
}

void ModeDlgCard::SbGeom(bool horizontal, QRectF* track, QRectF* thumb) const {
    *track = QRectF();
    *thumb = QRectF();
    if (!m_open) return;
    const QRectF area = TextArea(2);
    if (area.width() <= 1 || area.height() <= 1) return;
    const Field& f = m_f[2];
    const QFontMetricsF fm(ModeFieldFont());
    const QVector<ModeLine> lines = ModeSplitLines(f.edit.text);
    if (horizontal) {
        qreal contentW = 0;
        for (const ModeLine& l : lines) contentW = qMax(contentW, fm.horizontalAdvance(f.edit.text.mid(l.start, l.len)));
        contentW += 4;
        const qreal viewW = area.width();
        const qreal maxS = qMax<qreal>(0, contentW - viewW);
        if (maxS <= 0) return;
        *track = QRectF(area.left() + 1, area.bottom() - 9, area.width() - 2, 8);
        const qreal tw = qMax<qreal>(24, viewW / contentW * track->width());
        const qreal tx = track->left() + (track->width() - tw) * (qBound<qreal>(0, f.edit.scroll, maxS) / maxS);
        *thumb = QRectF(tx, track->top(), tw, 8);
    } else {
        const qreal contentH = lines.size() * kModeTplLineH;
        const qreal viewH = area.height();
        const qreal maxS = qMax<qreal>(0, contentH - viewH);
        if (maxS <= 0) return;
        *track = QRectF(area.right() - 9, area.top() + 1, 8, area.height() - 2);
        const qreal th = qMax<qreal>(24, viewH / contentH * track->height());
        const qreal ty = track->top() + (track->height() - th) * (qBound<qreal>(0, f.scrollY, maxS) / maxS);
        *thumb = QRectF(track->left(), ty, 8, th);
    }
}

void ModeDlgCard::DropField(int k) {
    if (k < 0 || k >= 3) return;
    Field& o = m_f[k];
    TextEditOps::ClearSelection(o.edit);
    o.dragAnchor = -1;
    o.edit.preedit.clear();
}

bool ModeDlgCard::PressAt(const QPointF& pt, bool* closeRequested, bool* fieldFocused) {
    if (closeRequested) *closeRequested = false;
    if (fieldFocused) *fieldFocused = false;
    if (!m_open) return false;
    m_press = 0;
    if (!m_card.contains(pt)) {   /* 点遮罩空白关闭（参照 XjsMdlgMouseDown） */
        if (closeRequested) *closeRequested = true;
        return true;
    }
    const int fi = FieldAt(pt);
    if (fi == 2) {
        /* 模板多行滚动条：命中即进入条拖拽（优先于光标落点） */
        QRectF tr, th;
        SbGeom(false, &tr, &th);
        if (!th.isEmpty() && th.contains(pt)) {
            m_sbDragV = true;
            m_sbGrab = pt.y() - th.top();
            return true;
        }
        SbGeom(true, &tr, &th);
        if (!th.isEmpty() && th.contains(pt)) {
            m_sbDragH = true;
            m_sbGrab = pt.x() - th.left();
            return true;
        }
    }
    if (fi >= 0) {
        if (m_active != fi) {
            for (int k = 0; k < 3; ++k)
                if (k != fi) DropField(k);
        }
        m_active = fi;
        Field& f = m_f[fi];
        f.vx = -1;
        const QRectF area = TextArea(fi);
        const QFontMetricsF fm(ModeFieldFont());
        int idx = 0;
        if (fi == 2) {
            const QVector<ModeLine> lines = ModeSplitLines(f.edit.text);
            int li = int((pt.y() - area.top() + f.scrollY) / kModeTplLineH);
            li = qBound(0, li, lines.size() - 1);
            const QString line = f.edit.text.mid(lines[li].start, lines[li].len);
            idx = lines[li].start + ModeColAtX(fm, line, pt.x() - area.left() + f.edit.scroll);
        } else {
            idx = ModeColAtX(fm, f.edit.text, pt.x() - area.left() + f.edit.scroll);
        }
        if ((QGuiApplication::keyboardModifiers() & Qt::ShiftModifier)) {
            TextEditOps::ExtendTo(f.edit, idx, f.edit.anchor < 0 ? f.edit.caret : f.edit.anchor);
        } else {
            TextEditOps::CaretTo(f.edit, idx, false);
            f.dragAnchor = idx;   /* 按下不成选区：真拖才成 */
        }
        f.edit.caretOn = true;
        EnsureCaretVisible();
        if (fieldFocused) *fieldFocused = true;
        return true;
    }
    /* 点字段外 = 失焦（参照 XjsEditFieldMouseDown），并复位删除确认 */
    DropField(m_active);
    m_active = -1;
    for (int i = 0; i < 5; ++i)
        if (m_typeR[i].contains(pt)) { m_press = 1 + i; return true; }
    for (int i = 0; i < 2; ++i)
        if (m_scopeR[i].contains(pt)) { m_press = 6 + i; return true; }
    if (m_cancel.contains(pt)) m_press = 8;
    else if (m_ok.contains(pt)) m_press = 9;
    else if (m_edit && m_del.contains(pt)) m_press = 10;
    else m_delConfirm = false;
    return true;
}

bool ModeDlgCard::ReleaseAt(const QPointF& pt, Action* action) {
    if (!m_open) return false;
    if (action) *action = Action::None;
    if (m_sbDragV || m_sbDragH) {
        m_sbDragV = m_sbDragH = false;
        return true;
    }
    if (Field* f = Focused()) {
        f->dragAnchor = -1;
        if (f->edit.selStart >= 0 && f->edit.selStart == f->edit.selEnd) f->edit.selStart = f->edit.selEnd = -1;
    }
    const int press = m_press;
    m_press = 0;
    if (!press) return true;
    bool hit = false;
    if (press >= 1 && press < 6) hit = m_typeR[press - 1].contains(pt);
    else if (press >= 6 && press < 8) hit = m_scopeR[press - 6].contains(pt);
    else if (press == 8) hit = m_cancel.contains(pt);
    else if (press == 9) hit = m_ok.contains(pt);
    else if (press == 10 && m_edit) hit = m_del.contains(pt);
    if (hit) {
        if (press >= 1 && press < 6) {
            m_type = press - 1;
            m_delConfirm = false;
        } else if (press >= 6 && press < 8) {
            m_scope = press - 6;
            m_delConfirm = false;
        } else if (press == 8) {
            if (action) *action = Action::Close;
        } else if (press == 9) {
            if (action) *action = Action::Save;
        } else if (press == 10) {
            if (!m_delConfirm) {
                m_delConfirm = true;   /* 首击：变红"确定删除"（源样式 toggleModeDel） */
            } else if (action) {
                *action = Action::Delete;
            }
        }
    }
    return true;
}

bool ModeDlgCard::MoveTo(const QPointF& pt) {
    if (!m_open) return false;
    /* 模板滚动条拖拽：抓点跟随 */
    if (m_sbDragV || m_sbDragH) {
        QRectF tr, th;
        SbGeom(m_sbDragH, &tr, &th);
        if (tr.isEmpty() || th.bottom() <= th.top()) return false;
        const Field& f = m_f[2];
        const QFontMetricsF fm(ModeFieldFont());
        const QVector<ModeLine> lines = ModeSplitLines(f.edit.text);
        if (m_sbDragV) {
            const qreal maxS = qMax<qreal>(0, lines.size() * kModeTplLineH - TextArea(2).height());
            const qreal travel = qMax<qreal>(1, tr.height() - th.height());
            const qreal r = (pt.y() - m_sbGrab - tr.top()) / travel;
            m_f[2].scrollY = qBound<qreal>(0, r * maxS, maxS);
        } else {
            qreal contentW = 0;
            for (const ModeLine& l : lines) contentW = qMax(contentW, fm.horizontalAdvance(f.edit.text.mid(l.start, l.len)));
            contentW += 4;
            const qreal maxS = qMax<qreal>(0, contentW - TextArea(2).width());
            const qreal travel = qMax<qreal>(1, tr.width() - th.width());
            const qreal r = (pt.x() - m_sbGrab - tr.left()) / travel;
            m_f[2].edit.scroll = qBound<qreal>(0, r * maxS, maxS);
        }
        return true;
    }
    /* 字段拖选：按下记的锚点在第一次真移动时落成选区 */
    if (m_active >= 0 && (QApplication::mouseButtons() & Qt::LeftButton)) {
        Field& f = m_f[m_active];
        const QRectF area = TextArea(m_active);
        const QFontMetricsF fm(ModeFieldFont());
        int idx = 0;
        if (m_active == 2) {
            const QVector<ModeLine> lines = ModeSplitLines(f.edit.text);
            int li = int((pt.y() - area.top() + f.scrollY) / kModeTplLineH);
            li = qBound(0, li, lines.size() - 1);
            const QString line = f.edit.text.mid(lines[li].start, lines[li].len);
            idx = lines[li].start + ModeColAtX(fm, line, pt.x() - area.left() + f.edit.scroll);
        } else {
            idx = ModeColAtX(fm, f.edit.text, pt.x() - area.left() + f.edit.scroll);
        }
        if (idx == f.edit.caret) return false;
        if (f.edit.anchor < 0 && f.dragAnchor >= 0) f.edit.anchor = f.dragAnchor;
        f.edit.caret = idx;
        if (f.edit.anchor >= 0) {
            f.edit.selStart = qMin(f.edit.anchor, idx);
            f.edit.selEnd = qMax(f.edit.anchor, idx);
        }
        f.edit.caretOn = true;
        EnsureCaretVisible();
        return true;
    }
    /* 模板滚动条悬停提亮 */
    int hov = 0;
    if (FieldAt(pt) == 2) {
        QRectF tr, th;
        SbGeom(false, &tr, &th);
        if (!th.isEmpty() && th.contains(pt)) hov = 1;
        else {
            SbGeom(true, &tr, &th);
            if (!th.isEmpty() && th.contains(pt)) hov = 2;
        }
    }
    if (hov == m_sbHover) return false;
    m_sbHover = hov;
    return true;
}

bool ModeDlgCard::DoubleClickAt(const QPointF& pt) {
    if (!m_open) return false;
    const int fi = FieldAt(pt);
    if (fi < 0) return false;
    m_active = fi;
    Field& f = m_f[fi];
    f.vx = -1;
    const QFontMetricsF fm(ModeFieldFont());
    const QRectF area = TextArea(fi);
    int idx = 0;
    QString line = f.edit.text;
    int lineStart = 0;
    if (fi == 2) {
        const QVector<ModeLine> lines = ModeSplitLines(f.edit.text);
        int li = int((pt.y() - area.top() + f.scrollY) / kModeTplLineH);
        li = qBound(0, li, lines.size() - 1);
        line = f.edit.text.mid(lines[li].start, lines[li].len);
        lineStart = lines[li].start;
        idx = lineStart + ModeColAtX(fm, line, pt.x() - area.left() + f.edit.scroll);
    } else {
        idx = ModeColAtX(fm, f.edit.text, pt.x() - area.left() + f.edit.scroll);
    }
    int a = idx, b = idx;
    const int lo = lineStart, hi = lineStart + line.size();
    if (idx < hi && xjs::text::IsWordChar(f.edit.text.at(idx))) {
        while (a > lo && xjs::text::IsWordChar(f.edit.text.at(a - 1))) --a;
        while (b < hi && xjs::text::IsWordChar(f.edit.text.at(b))) ++b;
    } else if (idx > lo && xjs::text::IsWordChar(f.edit.text.at(idx - 1))) {
        while (a > lo && xjs::text::IsWordChar(f.edit.text.at(a - 1))) --a;
        while (b < hi && xjs::text::IsWordChar(f.edit.text.at(b))) ++b;
    }
    if (b > a) {
        TextEditOps::ExtendTo(f.edit, b, a);
    } else {
        TextEditOps::CaretTo(f.edit, idx, false);
    }
    f.edit.caretOn = true;
    EnsureCaretVisible();
    return true;
}

bool ModeDlgCard::WheelAt(const QPointF& pt, qreal angleDeltaY, bool horizontal) {
    if (!m_open) return false;
    /* 模板多行字段：滚轮滚内容（纵向 3 行/格，Shift 横向）；单行字段/其余区域吞掉 */
    if (!(m_active == 2 || FieldAt(pt) == 2)) return false;
    const qreal lh = 12.5 * 1.5;
    Field& f = m_f[2];
    const QRectF area = TextArea(2);
    const qreal step = angleDeltaY / 120.0 * lh * 3.0;
    if (horizontal) {
        const QVector<ModeLine> lines = ModeSplitLines(f.edit.text);
        const QFontMetricsF fm(ModeFieldFont());
        qreal contentW = 0;
        for (const ModeLine& l : lines) contentW = qMax(contentW, fm.horizontalAdvance(f.edit.text.mid(l.start, l.len)));
        const qreal maxS = qMax<qreal>(0, contentW + 4 - area.width());
        f.edit.scroll = qBound<qreal>(0, f.edit.scroll + step, maxS);
    } else {
        const qreal maxS = qMax<qreal>(0, ModeSplitLines(f.edit.text).size() * lh - area.height());
        f.scrollY = qBound<qreal>(0, f.scrollY - step, maxS);
    }
    return true;
}

ModeDlgCard::KeyResult ModeDlgCard::Key(QKeyEvent* ev) {
    KeyResult r;
    if (!m_open) return r;
    r.handled = true;
    const int key = ev->key();
    const bool ctrl = (ev->modifiers() & Qt::ControlModifier) != 0;
    const bool shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
    if (key == Qt::Key_Escape) { r.action = Action::Close; return r; }
    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        if (ctrl) { r.action = Action::Save; return r; }
        if (m_active == 2) {   /* 模板多行：Enter 换行 */
            InputText(QStringLiteral("\n"));
            return r;
        }
        r.action = Action::Save;
        return r;
    }
    Field* f = Focused();
    if (!f) return r;   /* 无字段聚焦：模态期吞掉其余按键 */
    f->vx = (key == Qt::Key_Up || key == Qt::Key_Down) ? f->vx : -1;
    if (ctrl && key == Qt::Key_A) { SelectAll(); return r; }
    if (ctrl && key == Qt::Key_C) {
        if (f->edit.selEnd > f->edit.selStart)
            QGuiApplication::clipboard()->setText(f->edit.text.mid(f->edit.selStart, f->edit.selEnd - f->edit.selStart));
        return r;
    }
    if (ctrl && key == Qt::Key_X) {
        if (f->edit.selEnd > f->edit.selStart) {
            QGuiApplication::clipboard()->setText(f->edit.text.mid(f->edit.selStart, f->edit.selEnd - f->edit.selStart));
            DeleteSelection();
        }
        return r;
    }
    if (ctrl && key == Qt::Key_V) {
        InputText(QGuiApplication::clipboard()->text());
        return r;
    }
    if (key == Qt::Key_Left || key == Qt::Key_Right) {
        const int d = (key == Qt::Key_Right) ? 1 : -1;
        if (shift && f->edit.anchor < 0) f->edit.anchor = f->edit.caret;
        int to = f->edit.caret;
        if (ctrl) to = ModeWordStep(f->edit.text, f->edit.caret, d);
        else if (shift) to = xjs::text::Step(f->edit.text, f->edit.caret + d, d);
        else if (f->edit.anchor >= 0) to = d > 0 ? qMax(f->edit.selStart, f->edit.selEnd) : qMin(f->edit.selStart, f->edit.selEnd);
        else to = xjs::text::Step(f->edit.text, f->edit.caret + d, d);
        CaretTo(to, shift);
        return r;
    }
    if (key == Qt::Key_Home || key == Qt::Key_End) {
        if (shift && f->edit.anchor < 0) f->edit.anchor = f->edit.caret;
        int to = 0;
        if (m_active == 2) {
            const QVector<ModeLine> lines = ModeSplitLines(f->edit.text);
            int li = 0, col = 0;
            ModeLineCol(lines, f->edit.caret, &li, &col);
            to = (key == Qt::Key_Home) ? lines[li].start : lines[li].start + lines[li].len;
        } else {
            to = (key == Qt::Key_Home) ? 0 : f->edit.text.size();
        }
        CaretTo(to, shift);
        return r;
    }
    if ((key == Qt::Key_Up || key == Qt::Key_Down) && m_active == 2) {
        const QVector<ModeLine> lines = ModeSplitLines(f->edit.text);
        int li = 0, col = 0;
        ModeLineCol(lines, f->edit.caret, &li, &col);
        const QFontMetricsF fm(ModeFieldFont());
        if (f->vx < 0) f->vx = ModeXOf(fm, f->edit.text.mid(lines[li].start, lines[li].len), col);
        if (shift && f->edit.anchor < 0) f->edit.anchor = f->edit.caret;
        int tj = (key == Qt::Key_Down) ? li + 1 : li - 1;
        int to = f->edit.caret;
        if (tj < 0) to = lines.first().start;
        else if (tj >= lines.size()) to = f->edit.text.size();
        else {
            const QString line = f->edit.text.mid(lines[tj].start, lines[tj].len);
            to = lines[tj].start + ModeColAtX(fm, line, f->vx);
        }
        CaretTo(to, shift);
        return r;
    }
    if (key == Qt::Key_Backspace) {
        TextEditOps::DeleteBackward(f->edit);
        f->edit.preedit.clear();
        f->edit.caretOn = true;
        EnsureCaretVisible();
        return r;
    }
    if (key == Qt::Key_Delete) {
        TextEditOps::DeleteForward(f->edit);
        f->edit.preedit.clear();
        f->edit.caretOn = true;
        EnsureCaretVisible();
        return r;
    }
    const QString t = ev->text();
    if (!t.isEmpty() && t.at(0).isPrint()) InputText(t);
    return r;   /* 模态期吞掉其余按键 */
}

bool ModeDlgCard::InputText(const QString& t) {
    Field* f = Focused();
    if (!f) return false;
    DeleteSelection();
    const bool multiline = (m_active == 2);
    QString add = t;
    if (multiline) {
        add.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        add.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    } else {
        add.replace(QLatin1Char('\r'), QLatin1Char(' '));
        add.replace(QLatin1Char('\n'), QLatin1Char(' '));
    }
    TextEditOps::Insert(f->edit, add, multiline);
    f->edit.preedit.clear();
    f->vx = -1;
    f->edit.caretOn = true;
    EnsureCaretVisible();
    return true;
}

bool ModeDlgCard::SetPreedit(const QString& t) {
    Field* f = Focused();
    if (!f) return false;
    TextEditOps::SetPreedit(f->edit, t);
    f->edit.caretOn = true;
    EnsureCaretVisible();
    return true;
}

bool ModeDlgCard::CaretTo(int idx, bool keepSel) {
    Field* f = Focused();
    if (!f) return false;
    TextEditOps::CaretTo(f->edit, idx, keepSel);
    f->edit.caretOn = true;
    EnsureCaretVisible();
    return true;
}

bool ModeDlgCard::SelectAll() {
    Field* f = Focused();
    if (!f) return false;
    TextEditOps::SelectAll(f->edit);
    f->edit.anchor = 0;
    f->edit.caretOn = true;
    EnsureCaretVisible();
    return true;
}

bool ModeDlgCard::DeleteSelection() {
    Field* f = Focused();
    if (!f) return false;
    if (f->edit.selEnd <= f->edit.selStart) { f->edit.selStart = f->edit.selEnd = -1; return false; }
    TextEditOps::DeleteSelection(f->edit);
    EnsureCaretVisible();
    return true;
}

/* 光标留可视区：单行管横向；模板多行另管纵向（当前行整行滚进来，纵向滚动上限 = 内容高 - 视口高） */
void ModeDlgCard::EnsureCaretVisible() {
    if (!m_open || m_active < 0) return;
    Field& f = m_f[m_active];
    const QRectF area = TextArea(m_active);
    const QFontMetricsF fm(ModeFieldFont());
    const qreal preeditW = f.edit.preedit.isEmpty() ? 0 : fm.horizontalAdvance(f.edit.preedit);
    const qreal viewW = qMax<qreal>(0, area.width() - 15);
    if (m_active != 2) {
        const qreal caretX = fm.horizontalAdvance(f.edit.text.left(f.edit.caret)) + preeditW;
        const qreal totalW = fm.horizontalAdvance(f.edit.text) + preeditW;
        if (caretX < f.edit.scroll) f.edit.scroll = caretX;
        else if (caretX > f.edit.scroll + viewW) f.edit.scroll = caretX - viewW;
        f.edit.scroll = qBound<qreal>(0, f.edit.scroll, qMax<qreal>(0, totalW + 2 - viewW));
        f.scrollY = 0;
        return;
    }
    const QVector<ModeLine> lines = ModeSplitLines(f.edit.text);
    int li = 0, col = 0;
    ModeLineCol(lines, f.edit.caret, &li, &col);
    const QString line = f.edit.text.mid(lines[li].start, lines[li].len);
    const qreal caretX = ModeXOf(fm, line, col) + preeditW;
    qreal totalW = fm.horizontalAdvance(line) + preeditW;
    for (const ModeLine& l : lines)   /* 横向滚动上限按整段最长行，切到短行不把滚动量弹回 */
        totalW = qMax(totalW, fm.horizontalAdvance(f.edit.text.mid(l.start, l.len)));
    if (caretX < f.edit.scroll) f.edit.scroll = caretX;
    else if (caretX > f.edit.scroll + viewW) f.edit.scroll = caretX - viewW;
    f.edit.scroll = qBound<qreal>(0, f.edit.scroll, qMax<qreal>(0, totalW + 2 - viewW));
    const qreal lineTop = li * kModeTplLineH;
    if (lineTop < f.scrollY) f.scrollY = lineTop;
    else if (lineTop + kModeTplLineH > f.scrollY + area.height())
        f.scrollY = lineTop + kModeTplLineH - area.height();
    const qreal maxSY = qMax<qreal>(0, lines.size() * kModeTplLineH - area.height());
    f.scrollY = qBound<qreal>(0, f.scrollY, maxSY);
}

bool ModeDlgCard::EditCmd(int id) {
    Field* f = Focused();
    if (!m_open || !f) return false;
    switch (id) {
    case 1:
        if (f->edit.selEnd > f->edit.selStart) {
            QGuiApplication::clipboard()->setText(f->edit.text.mid(f->edit.selStart, f->edit.selEnd - f->edit.selStart));
            DeleteSelection();
        }
        break;
    case 2:
        if (f->edit.selEnd > f->edit.selStart)
            QGuiApplication::clipboard()->setText(f->edit.text.mid(f->edit.selStart, f->edit.selEnd - f->edit.selStart));
        break;
    case 3:
        InputText(QGuiApplication::clipboard()->text());
        return true;
    case 4:
        SelectAll();
        return true;
    case 5:
        DeleteSelection();
        break;
    default:
        return false;
    }
    return true;
}

bool ModeDlgCard::BlinkTick() {
    if (!m_open) return false;
    Field* f = Focused();
    if (!f) return false;
    f->edit.caretOn = !f->edit.caretOn;
    return true;
}

void ModeDlgCard::SetCaretOnAll(bool on) {
    for (Field& f : m_f) f.edit.caretOn = on;
}

void ModeDlgCard::Paint(QPainter& p, qreal W, qreal H, const Skin& skin) {
    if (!m_open) return;
    const Skin& s = skin;
    if (!m_backdrop.isNull())
        p.drawPixmap(QRectF(0, 0, W, H), m_backdrop, m_backdrop.rect());
    p.fillRect(QRectF(0, 0, W, H), QColor(15, 18, 26, 115));
    Layout(W, H);

    p.setPen(QPen(s.border, 1));
    p.setBrush(s.panel);
    p.drawRoundedRect(m_card, 12, 12);
    const qreal pad = 20;
    const QFont fTitle = App::Get().UiFont(12, QFont::Medium);
    const QFont fTiny = App::Get().UiFont(11, QFont::Normal);
    const QFont fField = ModeFieldFont();
    const QFont fSeg = App::Get().UiFont(14, QFont::Medium);
    const QFontMetricsF fmField(fField);
    DrawEllText(p, Tr(m_edit ? QStringLiteral("模式对话框.编辑标题")
                             : QStringLiteral("模式对话框.添加标题")),
                QRectF(m_card.left() + pad, m_card.top() + 14, m_card.width() - pad * 2, 30),
                fTitle, s.textDim, Qt::AlignLeft);
    auto label = [&](const QString& text, const QRectF& f) {
        DrawEllText(p, text, QRectF(m_card.left() + pad, f.top() - 22, m_card.width() - pad * 2, 16),
                    fTiny, s.textDim, Qt::AlignLeft);
    };
    auto drawFieldText = [&](int idx, const QRectF& fieldRect) {
        Field& f = m_f[idx];
        const QRectF area = fieldRect.adjusted(10, 0, -10, 0);
        qreal caretX = -1, caretY0 = 0, caretY1 = 0;   /* 光标画在裁剪区恢复之后，空字段贴左缘才不会被裁掉 */
        p.save();
        p.setClipRect(area);
        p.setFont(fField);
        if (idx != 2) {
            const qreal off = f.edit.scroll;
            if (f.edit.selEnd > f.edit.selStart) {
                const qreal x1 = area.left() - off + fmField.horizontalAdvance(f.edit.text.left(f.edit.selStart));
                const qreal x2 = area.left() - off + fmField.horizontalAdvance(f.edit.text.left(f.edit.selEnd));
                const qreal l = qMax(x1, area.left());
                const qreal r = qMin(x2, area.right());
                if (r > l) p.fillRect(QRectF(l, area.top() + 6, r - l, area.height() - 12), s.accentSoft);
            }
            p.setPen(s.text);
            p.drawText(QRectF(area.left() - off, area.top(),
                              qMax(fmField.horizontalAdvance(f.edit.text) + 4, area.width()), area.height()),
                       Qt::AlignVCenter | Qt::AlignLeft, f.edit.text);
            if (!f.edit.preedit.isEmpty()) {
                const qreal x = area.left() - off + fmField.horizontalAdvance(f.edit.text.left(f.edit.caret));
                QFont pf = fField;
                pf.setUnderline(true);
                p.setFont(pf);
                p.drawText(QRectF(x, area.top(), qMax<qreal>(0, area.right() - x), area.height()),
                           Qt::AlignVCenter | Qt::AlignLeft, f.edit.preedit);
                p.setFont(fField);
            }
            if (idx == m_active && f.edit.caretOn) {
                qreal x = area.left() - off + fmField.horizontalAdvance(f.edit.text.left(f.edit.caret));
                if (!f.edit.preedit.isEmpty()) x += fmField.horizontalAdvance(f.edit.preedit);
                caretX = qBound(area.left(), x, qMax(area.left(), area.right() - 1));
                caretY0 = area.top() + 6;
                caretY1 = area.bottom() - 6;
            }
        } else {
            const QVector<ModeLine> lines = ModeSplitLines(f.edit.text);
            const qreal off = f.edit.scroll;
            for (int i = 0; i < lines.size(); ++i) {
                const qreal ly = area.top() + i * kModeTplLineH - f.scrollY;
                if (ly + kModeTplLineH < area.top() || ly > area.bottom()) continue;
                const QString line = f.edit.text.mid(lines[i].start, lines[i].len);
                if (f.edit.selEnd > f.edit.selStart) {
                    const int s1 = qMax(f.edit.selStart, lines[i].start);
                    const int s2 = qMin(f.edit.selEnd, lines[i].start + lines[i].len);
                    if (s2 > s1) {
                        const qreal x1 = area.left() - off + fmField.horizontalAdvance(f.edit.text.mid(lines[i].start, s1 - lines[i].start));
                        const qreal x2 = area.left() - off + fmField.horizontalAdvance(f.edit.text.mid(lines[i].start, s2 - lines[i].start));
                        const qreal l = qMax(x1, area.left());
                        const qreal r = qMin(x2, area.right());
                        if (r > l) p.fillRect(QRectF(l, ly + 2, r - l, kModeTplLineH - 4), s.accentSoft);
                    }
                }
                p.setPen(s.text);
                p.drawText(QRectF(area.left() - off, ly,
                                  qMax<qreal>(fmField.horizontalAdvance(line) + 4, area.width()), kModeTplLineH),
                           Qt::AlignVCenter | Qt::AlignLeft, line);
            }
            int li = 0, col = 0;
            ModeLineCol(lines, f.edit.caret, &li, &col);
            const qreal cy = area.top() + li * kModeTplLineH - f.scrollY;
            if (cy + kModeTplLineH >= area.top() && cy <= area.bottom()) {
                const QString line = f.edit.text.mid(lines[li].start, lines[li].len);
                qreal x = area.left() - off + fmField.horizontalAdvance(line.left(col));
                if (!f.edit.preedit.isEmpty()) {
                    QFont pf = fField;
                    pf.setUnderline(true);
                    p.setFont(pf);
                    p.setPen(s.text);
                    p.drawText(QRectF(x, cy, qMax<qreal>(0, area.right() - x), kModeTplLineH),
                               Qt::AlignVCenter | Qt::AlignLeft, f.edit.preedit);
                    p.setFont(fField);
                    x += fmField.horizontalAdvance(f.edit.preedit);
                }
                if (idx == m_active && f.edit.caretOn) {
                    caretX = qBound(area.left(), x, qMax(area.left(), area.right() - 1));
                    caretY0 = cy + 4;
                    caretY1 = cy + kModeTplLineH - 4;
                }
            }
        }
        p.restore();
        if (caretX >= 0) {
            p.setPen(QPen(s.text, 1));
            p.drawLine(QPointF(caretX, caretY0), QPointF(caretX, caretY1));
        }
    };
    auto fieldFrame = [&](int idx, const QRectF& fieldRect, const QString& labelText) {
        label(labelText, fieldRect);
        p.setPen(Qt::NoPen);
        p.setBrush(s.panel2);
        p.drawRoundedRect(fieldRect, 8, 8);
        p.setPen(QPen(m_active == idx ? s.accent : s.border, 1));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(fieldRect.adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
        drawFieldText(idx, fieldRect);
    };
    fieldFrame(0, m_nameR, Tr(QStringLiteral("模式对话框.模式名称")));
    fieldFrame(1, m_descR, Tr(QStringLiteral("模式对话框.简介")));
    /* 类型段 */
    label(Tr(QStringLiteral("模式对话框.类型")), m_typeR[0]);
    for (int i = 0; i < 5; ++i) {
        const bool act = m_type == i;
        p.setPen(QPen(act ? s.accent : s.border, 1));
        p.setBrush(act ? s.accentSoft : s.panel2);
        p.drawRoundedRect(m_typeR[i], 8, 8);
        p.setFont(fSeg);
        p.setPen(act ? s.accent : s.textDim);
        p.drawText(m_typeR[i], Qt::AlignCenter | Qt::TextSingleLine, ModeTypeName(i));
    }
    /* 作用范围段 */
    label(Tr(QStringLiteral("模式对话框.作用范围")), m_scopeR[0]);
    const QString scopeText[2] = {Tr(QStringLiteral("模式对话框.全局共享")), Tr(QStringLiteral("菜单.仅本窗口"))};
    for (int i = 0; i < 2; ++i) {
        const bool act = m_scope == i;
        p.setPen(QPen(act ? s.accent : s.border, 1));
        p.setBrush(act ? s.accentSoft : s.panel2);
        p.drawRoundedRect(m_scopeR[i], 8, 8);
        p.setFont(fSeg);
        p.setPen(act ? s.accent : s.textDim);
        p.drawText(m_scopeR[i], Qt::AlignCenter | Qt::TextSingleLine, scopeText[i]);
    }
    /* 模板多行 + 溢出滚动条 */
    fieldFrame(2, m_tplR, Tr(QStringLiteral("模式对话框.模板内容")));
    for (int horizontal = 0; horizontal <= 1; ++horizontal) {
        QRectF tr, th;
        SbGeom(horizontal != 0, &tr, &th);
        if (th.isEmpty()) continue;
        p.setBrush((m_sbHover == horizontal + 1) ? s.textDim : s.borderStrong);
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(th, 4, 4);
    }
    /* 提示两行：类型语法 + 作用范围说明 */
    const qreal tipY = m_tplR.bottom() + 6;
    DrawEllText(p, Tr(ModeTipKey(m_type)),
                QRectF(m_card.left() + pad, tipY, m_card.width() - pad * 2, 16),
                fTiny, s.textFaint, Qt::AlignLeft);
    const QString scopeTip = m_scope == 1
        ? Fmt(Tr(QStringLiteral("模式对话框.仅本窗口说明")), {m_ownerName})
        : Tr(QStringLiteral("模式对话框.全局共享说明"));
    DrawEllText(p, scopeTip,
                QRectF(m_card.left() + pad, tipY + 16, m_card.width() - pad * 2, 16),
                fTiny, s.textFaint, Qt::AlignLeft);
    /* 按钮行：删除（编辑态）左；取消/确定 右 */
    auto btnText = [&](const QRectF& b, const QString& text, const QColor& color) {
        p.setFont(fSeg);
        p.setPen(color);
        p.drawText(b, Qt::AlignCenter | Qt::TextSingleLine, text);
    };
    if (m_edit) {
        p.setPen(QPen(s.err, 1));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(m_del, 8, 8);
        btnText(m_del, Tr(m_delConfirm ? QStringLiteral("模式对话框.确定删除")
                                       : QStringLiteral("模式对话框.删除此模式")), s.err);
    }
    p.setPen(Qt::NoPen);
    p.setBrush(s.accent);
    p.drawRoundedRect(m_ok, 8, 8);
    btnText(m_ok, Tr(m_edit ? QStringLiteral("通用词.保存") : QStringLiteral("通用词.添加")),
            QColor(255, 255, 255));
    p.setPen(QPen(s.border, 1));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(m_cancel, 8, 8);
    btnText(m_cancel, Tr(QStringLiteral("通用词.取消")), s.textDim);
}

}   // namespace xjs
