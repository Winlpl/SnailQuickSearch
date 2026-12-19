#include "xjs_text_edit_state.h"

#include "xjs_text_edit.h"

namespace xjs {

void TextEditOps::ClearSelection(TextEditState& s) {
    s.selStart = s.selEnd = -1;
    s.anchor = -1;
}

void TextEditOps::DeleteSelection(TextEditState& s) {
    if (s.selStart < 0 || s.selEnd <= s.selStart) return;
    s.text.remove(s.selStart, s.selEnd - s.selStart);
    s.caret = s.selStart;
    s.selStart = s.selEnd = -1;
    s.anchor = -1;
}

bool TextEditOps::DeleteBackward(TextEditState& s) {
    if (s.selEnd > s.selStart) {
        DeleteSelection(s);
        return true;
    }
    if (s.caret <= 0) return false;
    const int from = text::Step(s.text, s.caret, -1);   /* 代理对整颗删 */
    s.text.remove(from, s.caret - from);
    s.caret = from;
    return true;
}

bool TextEditOps::DeleteForward(TextEditState& s) {
    if (s.selEnd > s.selStart) {
        DeleteSelection(s);
        return true;
    }
    if (s.caret >= s.text.size()) return false;
    const int to = text::Step(s.text, s.caret, 1);
    s.text.remove(s.caret, to - s.caret);
    return true;
}

void TextEditOps::Insert(TextEditState& s, const QString& text, bool allowNewline) {
    QString clean;
    clean.reserve(text.size());
    for (const QChar c : text) {
        if (c == QLatin1Char('\n')) {
            if (allowNewline) clean += c;
            continue;
        }
        if (c.unicode() < 0x20) continue;   /* 控制字符不入名（\r 也在这里丢弃） */
        clean += c;
    }
    if (clean.isEmpty()) return;
    s.text.insert(s.caret, clean);
    s.caret += clean.size();
}

void TextEditOps::SetPreedit(TextEditState& s, const QString& text) {
    s.preedit = text;
}

void TextEditOps::SelectAll(TextEditState& s) {
    s.selStart = 0;
    s.selEnd = s.text.size();
    s.caret = s.selEnd;
}

void TextEditOps::CaretTo(TextEditState& s, int index, bool extend) {
    index = qBound(0, index, s.text.size());
    if (extend) {
        if (s.anchor < 0) s.anchor = s.HasSelection() ? s.selEnd : s.caret;
        s.caret = index;
        s.selStart = qMin(s.anchor, index);
        s.selEnd = qMax(s.anchor, index);
    } else {
        s.caret = index;
        s.selStart = s.selEnd = -1;
        s.anchor = -1;
    }
}

int TextEditOps::AnchorOf(const TextEditState& s) {
    if (s.selStart >= 0 && s.selEnd > s.selStart)
        return (s.caret == s.selEnd) ? s.selStart : s.selEnd;
    return s.caret;
}

void TextEditOps::ExtendTo(TextEditState& s, int index, int anchor) {
    index = qBound(0, index, s.text.size());
    s.anchor = anchor;
    s.caret = index;
    s.selStart = qMin(anchor, index);
    s.selEnd = qMax(anchor, index);
}

} // namespace xjs
