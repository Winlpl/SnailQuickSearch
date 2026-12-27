#include "xjs_markdown.h"

#include <QFontDatabase>
#include <QFontMetricsF>

#include "xjs_app.h"

namespace xjs {
namespace {

constexpr qreal kBodyPt = 13.0;
constexpr qreal kH1Pt = 20.0;
constexpr qreal kH2Pt = 16.0;
constexpr qreal kH3Pt = 14.0;
constexpr qreal kCodePt = 12.0;

/* 行内富文本 run：对应现有版 MdMakeInline 的 strong / em / code / link 四类样式。
   解析后仍保留原始文字（标记已剥离），布局时再按每段字体量宽、折行。 */
struct MdRun {
    QString text;
    bool strong = false;
    bool em = false;
    bool code = false;
    bool link = false;
};

void AppendRun(QVector<MdRun>& runs, const QString& text, bool strong, bool em, bool code, bool link) {
    if (text.isEmpty()) return;
    if (!runs.isEmpty()) {
        MdRun& last = runs.back();
        if (last.strong == strong && last.em == em && last.code == code && last.link == link) {
            last.text += text;
            return;
        }
    }
    MdRun r;
    r.text = text;
    r.strong = strong;
    r.em = em;
    r.code = code;
    r.link = link;
    runs.push_back(r);
}

/* 行内代码两侧补空格：现有版 MdMakeInline 会给代码 run 相邻的正文 run 各补一个空格，
   否则 "在`x`；" 会渲染成 "在x；" 与正文/标点粘连。 */
void ApplyCodeSpaces(QVector<MdRun>& runs) {
    for (int i = 0; i < runs.size(); ++i) {
        if (!runs[i].code) continue;
        if (i > 0 && !runs[i - 1].text.isEmpty() && !runs[i - 1].text.endsWith(QLatin1Char(' ')))
            runs[i - 1].text += QLatin1Char(' ');
        if (i + 1 < runs.size() && !runs[i + 1].text.isEmpty() &&
            !runs[i + 1].text.startsWith(QLatin1Char(' ')))
            runs[i + 1].text.prepend(QLatin1Char(' '));
    }
}

bool IsFlankWord(QChar c) {
    return c.isLetterOrNumber();
}

/* 单星号/单下划线当成强调的左右边界判据；双星号/双下划线放宽（允许引号紧贴）。 */
bool CanOpenEmphasis(const QString& s, int pos, int len) {
    if (pos + len >= s.size()) return false;
    const QChar next = s.at(pos + len);
    if (next.isSpace()) return false;
    if (len == 1) {
        if (next.isPunct()) return false;
        const QChar prev = pos > 0 ? s.at(pos - 1) : QChar();
        if (!prev.isNull() && IsFlankWord(prev)) return false;
    }
    return true;
}

int FindCloseEmphasis(const QString& s, int from, QChar ch, int len) {
    for (int i = from; i + len <= s.size(); ++i) {
        if (s.at(i) == QLatin1Char('\\')) { ++i; continue; }
        if (s.at(i) == QLatin1Char('`')) {
            const int b = s.indexOf(QLatin1Char('`'), i + 1);
            if (b > i) { i = b; continue; }
        }
        if (s.mid(i, len) != QString(len, ch)) continue;
        if (i == from) continue;   /* 空强调不成立 */
        const QChar prev = s.at(i - 1);
        if (prev.isSpace()) continue;
        return i;
    }
    return -1;
}

/* 成对定界符：允许链接文字里再嵌一层 []，URL 里再有 ()（badge 图链就是这种写法）。 */
int FindClosingBracket(const QString& s, int open) {
    int depth = 0;
    for (int i = open; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c == QLatin1Char('\\')) { ++i; continue; }
        if (c == QLatin1Char('[')) ++depth;
        else if (c == QLatin1Char(']') && --depth == 0) return i;
    }
    return -1;
}

int FindClosingParen(const QString& s, int open) {
    int depth = 0;
    for (int i = open; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c == QLatin1Char('\\')) { ++i; continue; }
        if (c == QLatin1Char('(')) ++depth;
        else if (c == QLatin1Char(')') && --depth == 0) return i;
    }
    return -1;
}

void ParseInlineInto(const QString& s, bool strong, bool em, bool link, QVector<MdRun>& out) {
    int i = 0;
    while (i < s.size()) {
        const QChar c = s.at(i);
        /* 反斜杠只转义 Markdown 标记字符；Windows 路径的 \D、\f 等原样保留。 */
        if (c == QLatin1Char('\\') && i + 1 < s.size() &&
            QStringLiteral("\\`*_{}[]()#+-.!>|").contains(s.at(i + 1))) {
            AppendRun(out, s.mid(i + 1, 1), strong, em, false, link);
            i += 2;
            continue;
        }
        if (c == QLatin1Char('`')) {
            const int b = s.indexOf(QLatin1Char('`'), i + 1);
            if (b > i + 1) {
                AppendRun(out, s.mid(i + 1, b - i - 1), strong, em, true, link);
                i = b + 1;
                continue;
            }
        }
        if (c == QLatin1Char('!') && i + 1 < s.size() && s.at(i + 1) == QLatin1Char('[')) {
            const int rb = FindClosingBracket(s, i + 1);
            if (rb > i + 1 && rb + 1 < s.size() && s.at(rb + 1) == QLatin1Char('(')) {
                const int rp = FindClosingParen(s, rb + 1);
                if (rp > rb) {
                    ParseInlineInto(s.mid(i + 2, rb - i - 2), strong, em, link, out);
                    i = rp + 1;
                    continue;
                }
            }
        }
        if (c == QLatin1Char('[')) {
            const int rb = FindClosingBracket(s, i);
            if (rb > i && rb + 1 < s.size() && s.at(rb + 1) == QLatin1Char('(')) {
                const int rp = FindClosingParen(s, rb + 1);
                if (rp > rb) {
                    ParseInlineInto(s.mid(i + 1, rb - i - 1), strong, em, true, out);
                    i = rp + 1;
                    continue;
                }
            }
        }
        if (c == QLatin1Char('*') || c == QLatin1Char('_')) {
            const int len = (i + 1 < s.size() && s.at(i + 1) == c) ? 2 : 1;
            if (CanOpenEmphasis(s, i, len)) {
                const int close = FindCloseEmphasis(s, i + len, c, len);
                if (close > i + len) {
                    const bool isStrong = (len == 2);
                    ParseInlineInto(s.mid(i + len, close - (i + len)), strong || isStrong,
                                    em || !isStrong, link, out);
                    i = close + len;
                    continue;
                }
            }
        }
        int adv = 1;
        if (c.isHighSurrogate() && i + 1 < s.size() && s.at(i + 1).isLowSurrogate()) adv = 2;
        AppendRun(out, s.mid(i, adv), strong, em, false, link);
        i += adv;
    }
}

QVector<MdRun> ParseInline(const QString& in) {
    QVector<MdRun> runs;
    ParseInlineInto(in, false, false, false, runs);
    ApplyCodeSpaces(runs);
    return runs;
}

QString MonoFamily() {
    static QString family;
    if (family.isEmpty()) {
        family = QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
        if (QFontDatabase::families().contains(QStringLiteral("Consolas")))
            family = QStringLiteral("Consolas");
    }
    return family;
}

QFont RunFont(const QFont& base, bool strong, bool em, bool code) {
    QFont f = base;
    if (strong) f.setWeight(QFont::DemiBold);
    if (em) f.setItalic(true);
    if (code) {
        f.setFamily(MonoFamily());
        f.setPointSizeF(base.pointSizeF() * 0.92);   /* 现有版 tfCode 相对正文 0.92 倍 */
    }
    return f;
}

qreal RunsWidth(const QVector<MdRun>& runs, const QFont& base, const QColor& accent) {
    qreal w = 0;
    for (const MdRun& r : runs) {
        QFont f = RunFont(base, r.strong, r.em, r.code);
        if (r.link) f.setUnderline(true);
        w += QFontMetricsF(f).horizontalAdvance(r.text);
    }
    (void)accent;
    return w;
}

/* 中文禁则：这些字符不允许出现在行首（收尾标点、后括号、后引号）。 */
bool IsNoLineStart(QChar c) {
    static const QString kNoStart = QStringLiteral("，。、；：？！）》」』】〕〉”’…·％‰℃");
    return kNoStart.contains(c);
}

/* 中文禁则：这些字符不允许留在行尾（起首括号、前引号）。 */
bool IsNoLineEnd(QChar c) {
    static const QString kNoEnd = QStringLiteral("（《「『【〔〈“‘");
    return kNoEnd.contains(c);
}

/* 引用行去掉全部 ">" 前缀与一个可选空格。参照实现不建模 MD_BLOCK_QUOTE:
   引用内段落按普通段落绘制(同色/不额外缩进), 这里只负责还原段落文本。 */
QString UnquoteLine(const QString& raw) {
    QString s = raw;
    while (s.startsWith(QLatin1Char('>'))) {
        s = s.mid(1);
        if (s.startsWith(QLatin1Char(' '))) s = s.mid(1);
    }
    return s;
}

/* 有序列表标记 "1." / "1)" (正文已去前导空格)。命中回标记长度+1, 否则 0。 */
int OrderedMarkerLen(const QString& body) {
    int d = 0;
    while (d < body.size() && body[d].isDigit()) ++d;
    if (d > 0 && d < body.size() && (body[d] == QLatin1Char('.') || body[d] == QLatin1Char(')')) &&
        d + 1 < body.size() && body[d + 1] == QLatin1Char(' '))
        return d + 2;
    return 0;
}

struct InlinePiece {
    QString text;
    QFont font;
    QColor color;
    bool code = false;
    bool space = false;
};

/* 富文本折行：西文按词、CJK/超长词按字符；行内代码跨行时逐段产出，渲染端按 codeBg 垫底。 */
QVector<QVector<MdLine>> LayoutInline(const QVector<MdRun>& runs, const QFont& base, const QColor& color,
                                      const QColor& accent, qreal maxW, bool allowCodeBg) {
    QVector<QVector<MdLine>> lines;
    if (maxW <= 10) maxW = 10;
    QVector<InlinePiece> pieces;
    for (const MdRun& r : runs) {
        QFont f = RunFont(base, r.strong, r.em, r.code);
        QColor c = r.link ? accent : color;
        if (r.link) f.setUnderline(true);
        int p = 0;
        while (p < r.text.size()) {
            if (r.text.at(p) == QLatin1Char(' ')) {
                int q = p;
                while (q < r.text.size() && r.text.at(q) == QLatin1Char(' ')) ++q;
                InlinePiece pc;
                pc.text = r.text.mid(p, q - p);
                pc.font = f;
                pc.color = c;
                pc.code = r.code;
                pc.space = true;
                pieces.push_back(pc);
                p = q;
            } else {
                int q = p;
                while (q < r.text.size() && r.text.at(q) != QLatin1Char(' ')) ++q;
                InlinePiece pc;
                pc.text = r.text.mid(p, q - p);
                pc.font = f;
                pc.color = c;
                pc.code = r.code;
                pieces.push_back(pc);
                p = q;
            }
        }
    }

    QVector<InlinePiece> line;
    qreal lineW = 0;
    auto measure = [](const InlinePiece& p) {
        return QFontMetricsF(p.font).horizontalAdvance(p.text);
    };
    auto flush = [&]() {
        while (!line.isEmpty() && line.back().space) {
            lineW -= measure(line.back());
            line.pop_back();
        }
        if (line.isEmpty()) return;
        QVector<MdLine> vis;
        qreal x = 0;
        for (const InlinePiece& p : line) {
            if (p.text.isEmpty()) continue;
            const qreal pw = measure(p);
            if (!vis.isEmpty() && vis.back().codeBg && p.code && vis.back().font == p.font &&
                vis.back().color == p.color) {
                vis.back().text += p.text;
                vis.back().w += pw;
            } else {
                MdLine l;
                l.text = p.text;
                l.font = p.font;
                l.color = p.color;
                l.x = x;
                l.w = pw;
                l.codeBg = allowCodeBg && p.code;
                vis.push_back(l);
            }
            x += pw;
        }
        lines.push_back(vis);
        line.clear();
        lineW = 0;
    };

    for (const InlinePiece& raw : pieces) {
        InlinePiece p = raw;
        if (p.space) {
            if (!line.isEmpty()) {
                line.push_back(p);
                lineW += measure(p);
            }
            continue;
        }
        qreal pw = measure(p);
        if (!line.isEmpty() && lineW + pw > maxW) {
            /* 行首禁则：收尾标点不另起一行，允许它挂在上一行末尾（最多溢出到块右内边距），
               剩余文字（如 "。引擎重建后…" 的后半段）再另起一行。 */
            int carry = 0;
            while (carry < p.text.size() && IsNoLineStart(p.text.at(carry))) ++carry;
            if (carry > 0) {
                InlinePiece q = p;
                q.text = p.text.left(carry);
                line.push_back(q);
                lineW += measure(q);
                flush();
                p.text = p.text.mid(carry);
                if (p.text.isEmpty()) continue;
                pw = measure(p);
            } else {
                flush();
            }
        }
        if (line.isEmpty() && p.text.size() > 1 && IsNoLineStart(p.text.at(0)) && !lines.isEmpty()) {
            /* 兜底：硬断/空格正好落在标点前时，把禁则标点补回上一可视行尾。 */
            QVector<MdLine>& prev = lines.back();
            InlinePiece q = p;
            q.text = p.text.left(1);
            MdLine l;
            l.text = q.text;
            l.font = q.font;
            l.color = q.color;
            l.codeBg = allowCodeBg && q.code;
            l.x = prev.isEmpty() ? 0 : prev.back().x + prev.back().w;
            l.w = measure(q);
            prev.push_back(l);
            p.text = p.text.mid(1);
            if (p.text.isEmpty()) continue;
            pw = measure(p);
        }
        if (line.isEmpty() && pw > maxW) {
            /* 超长单词/CJK 串：按字符硬断（不拆代理对） */
            QString rest = p.text;
            while (!rest.isEmpty()) {
                int fit = 0;
                qreal w = 0;
                while (fit < rest.size()) {
                    int adv = 1;
                    if (rest.at(fit).isHighSurrogate() && fit + 1 < rest.size() &&
                        rest.at(fit + 1).isLowSurrogate()) adv = 2;
                    const qreal cw = QFontMetricsF(p.font).horizontalAdvance(rest.mid(fit, adv));
                    if (fit > 0 && w + cw > maxW) break;
                    w += cw;
                    fit += adv;
                    if (w > maxW) break;
                }
                if (fit <= 0) fit = 1;
                /* 行首禁则：硬断点正好落在收尾标点前时，把标点拉回本行（允许 1 字溢出），
                   否则下一行会以 "，/。" 起头。 */
                while (fit < rest.size() && IsNoLineStart(rest.at(fit))) ++fit;
                InlinePiece q = p;
                q.text = rest.left(fit);
                q.space = false;
                line.push_back(q);
                lineW = QFontMetricsF(q.font).horizontalAdvance(q.text);
                rest = rest.mid(fit);
                if (!rest.isEmpty()) flush();
            }
        } else {
            line.push_back(p);
            lineW += pw;
        }
    }
    flush();
    /* 行首禁则兜底：任何可视行以收尾标点开头，都把标点补回上一条可视行尾。
       覆盖三种来源：富文本 run 边界、空格断点后的硬断、以及代码 run 相邻的标点。 */
    for (int li = 1; li < lines.size();) {
        QVector<MdLine>& cur = lines[li];
        while (!cur.isEmpty() && !cur.front().text.isEmpty() &&
               IsNoLineStart(cur.front().text.at(0))) {
            MdLine& first = cur.front();
            const QChar ch = first.text.at(0);
            const QFont f = first.font;
            const QColor c = first.color;
            const bool bg = first.codeBg;
            const qreal cw = QFontMetricsF(f).horizontalAdvance(ch);
            QVector<MdLine>& prev = lines[li - 1];
            const qreal px = prev.isEmpty() ? 0 : prev.back().x + prev.back().w;
            if (!prev.isEmpty() && prev.back().font == f && prev.back().color == c &&
                prev.back().codeBg == bg) {
                prev.back().text += ch;
                prev.back().w += cw;
            } else {
                MdLine nl;
                nl.text = QString(ch);
                nl.font = f;
                nl.color = c;
                nl.codeBg = bg;
                nl.x = px;
                nl.w = cw;
                prev.push_back(nl);
            }
            first.text.remove(0, 1);
            first.w = QFontMetricsF(f).horizontalAdvance(first.text);
            for (int si = 1; si < cur.size(); ++si) cur[si].x -= cw;
            if (first.text.isEmpty()) cur.removeFirst();
        }
        if (cur.isEmpty()) {
            lines.removeAt(li);
            continue;   /* li 已指向下一条，不递增 */
        }
        ++li;
    }
    /* 行尾禁则收尾：起首括号/前引号若正好落在行尾，挪到下一条可视行行首。 */
    for (int li = 0; li + 1 < lines.size(); ++li) {
        if (lines[li].isEmpty()) continue;
        MdLine& last = lines[li].back();
        if (last.text.isEmpty() || !IsNoLineEnd(last.text.at(last.text.size() - 1))) continue;
        const QChar ch = last.text.at(last.text.size() - 1);
        const QFont f = last.font;
        const QColor c = last.color;
        const qreal lh = last.h;
        last.text.chop(1);
        last.w = QFontMetricsF(f).horizontalAdvance(last.text);
        if (last.text.isEmpty()) lines[li].pop_back();
        const qreal shift = QFontMetricsF(f).horizontalAdvance(ch);
        MdLine nl;
        nl.text = QString(ch);
        nl.font = f;
        nl.color = c;
        nl.x = 0;
        nl.w = shift;
        nl.h = lh;
        for (MdLine& l : lines[li + 1]) l.x += shift;
        lines[li + 1].prepend(nl);
    }
    if (lines.isEmpty()) {
        QVector<MdLine> empty;
        MdLine l;
        l.font = base;
        l.color = color;
        empty.push_back(l);
        lines.push_back(empty);
    }
    return lines;
}

/* 代码块折行：保留全部字符（缩进/多空格/制表符都不吞），优先在空格处断，
   空格后无更长可断点时按字符硬断。与现有版 DWrite 自动折行同义：一条源码行
   折成几条可视行，后续行不再参与纵向排布计算，避免文字叠到下一行。 */
QStringList WrapCode(const QString& text, const QFont& f, qreal maxW) {
    QStringList out;
    if (text.isEmpty()) { out << QString(); return out; }
    if (maxW <= 10) { out << text; return out; }
    const QFontMetricsF fm(f);
    int pos = 0;
    while (pos < text.size()) {
        qreal w = 0;
        int fit = 0;
        int lastSpace = -1;
        while (pos + fit < text.size()) {
            qreal cw = fm.horizontalAdvance(text.mid(pos + fit, 1));
            if (fit > 0 && w + cw > maxW) break;
            w += cw;
            if (text.at(pos + fit) == QLatin1Char(' ') || text.at(pos + fit) == QLatin1Char('\t'))
                lastSpace = pos + fit;
            ++fit;
            if (w > maxW) break;
        }
        if (pos + fit >= text.size()) { out << text.mid(pos); break; }
        int cut = 0;
        if (lastSpace > pos) cut = lastSpace + 1;
        else cut = pos + qMax(1, fit);
        /* 不把代理对拆成两半 */
        if (cut > pos + 1 && cut < text.size() && text.at(cut - 1).isHighSurrogate() &&
            text.at(cut).isLowSurrogate())
            --cut;
        if (cut <= pos) cut = pos + 1;
        out << text.mid(pos, cut - pos);
        pos = cut;
        /* 断点后的空格只用于视觉缩进，续行不再保留（同 DWrite 折行后吞尾随空格） */
        while (pos < text.size() && text.at(pos) == QLatin1Char(' ')) ++pos;
    }
    return out;
}

bool IsFence(const QString& t) {
    return t.startsWith(QStringLiteral("```")) || t.startsWith(QStringLiteral("~~~"));
}

bool IsRule(const QString& t) {
    if (t.size() < 3) return false;
    const QChar c = t[0];
    if (c != QLatin1Char('-') && c != QLatin1Char('*') && c != QLatin1Char('_')) return false;
    for (const QChar ch : t) if (ch != c && ch != QLatin1Char(' ')) return false;
    return true;
}

/* Setext 标题下划线 = 仅由同一字符（= 或 -）组成，允许行尾空格；`- - -` 是 HR 不是下划线。
   注意它与 `---` 分隔线同形：只有紧跟在段落文字后面时才按标题下划线读（md4c 同口径）。 */
int SetextLevel(const QString& t) {
    QString s = t;
    while (!s.isEmpty() && s.back() == QLatin1Char(' ')) s.chop(1);
    if (s.isEmpty()) return 0;
    const QChar c = s[0];
    if (c != QLatin1Char('=') && c != QLatin1Char('-')) return 0;
    for (const QChar ch : s) if (ch != c) return 0;
    return c == QLatin1Char('=') ? 1 : 2;
}

int HeadingLevel(const QString& t) {
    int n = 0;
    while (n < t.size() && t[n] == QLatin1Char('#')) ++n;
    if (n == 0 || n > 6) return 0;
    if (n == t.size()) return n;   /* 单独一组 # = 空标题 */
    if (t[n] == QLatin1Char(' ') || t[n] == QLatin1Char('\t')) return n;
    return 0;
}

/* ATX 尾井号：`## 标题 ##` 的收尾 # 序列不算内容（md4c 同口径）；`## 标题#` 没有空格分隔，
   那个 # 是正文。返回去掉尾序列后的标题文字。 */
QString HeadingText(const QString& t, int level) {
    QString s = t.mid(level).trimmed();
    int end = s.size();
    while (end > 0 && s.at(end - 1) == QLatin1Char('#')) --end;
    if (end < s.size() && (end == 0 || s.at(end - 1) == QLatin1Char(' ')))
        s = s.left(end).trimmed();
    return s;
}

/* 表格：拆单元格（去首尾竖线、保留 \| 转义） */
QStringList SplitCells(const QString& raw) {
    QString s = raw.trimmed();
    s.replace(QStringLiteral("\\|"), QString(QChar(0x1)));
    if (s.startsWith(QLatin1Char('|'))) s = s.mid(1);
    if (s.endsWith(QLatin1Char('|'))) s.chop(1);
    QStringList cells = s.split(QLatin1Char('|'));
    for (QString& c : cells) {
        c.replace(QString(QChar(0x1)), QStringLiteral("|"));
        c = c.trimmed();
    }
    return cells;
}

/* 表格分隔行：| --- | :---: | ---: | */
bool IsTableSep(const QString& raw) {
    if (!raw.contains(QLatin1Char('|')) || !raw.contains(QLatin1Char('-'))) return false;
    const QStringList cells = SplitCells(raw);
    if (cells.isEmpty()) return false;
    for (const QString& c : cells) {
        QString d = c;
        d.remove(QLatin1Char(' '));
        if (d.startsWith(QLatin1Char(':'))) d = d.mid(1);
        if (d.endsWith(QLatin1Char(':'))) d.chop(1);
        if (d.size() < 1) return false;
        for (const QChar ch : d) if (ch != QLatin1Char('-')) return false;
    }
    return true;
}

} // namespace

qreal BuildMarkdown(const QStringList& src, qreal contentW, QVector<MdLine>& out,
                    QVector<MdBlockBg>& bgs, const Skin& skin) {
    App& app = App::Get();
    const Skin& sk = skin;
    out.clear();
    bgs.clear();
    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    qreal y = 10;   /* 文档顶部留白 10（现有版 MdRelayout 同口径） */
    bool first = true;
    bool inCode = false;
    QStringList code;
    qreal codeStart = 0;

    /* 列表正文左缘：参照按“同深度最宽有序标记”统一抬高，不能逐项各算，
       否则同级 1. 与 10. 的正文会参差。圆点列表用基础缩进即可。 */
    qreal liIndent[5] = {18, 32, 46, 60, 74};
    {
        QFont lf = app.UiFont(kBodyPt, QFont::Normal);
        QFontMetricsF lfm(lf);
        bool fence = false;
        for (const QString& raw : src) {
            const QString t = raw.trimmed();
            if (IsFence(t)) { fence = !fence; continue; }
            if (fence) continue;
            int lead = 0;
            while (lead < raw.size() && raw[lead] == QLatin1Char(' ')) ++lead;
            const QString body = raw.mid(lead);
            const int m = OrderedMarkerLen(body);
            if (m <= 0) continue;
            const int depth = qMin(4, lead / 2);
            const qreal need = 7 + lfm.horizontalAdvance(body.left(m - 1)) + 1;
            if (need > liIndent[depth]) liIndent[depth] = need;
        }
    }

    auto flushCode = [&]() {
        if (code.isEmpty() && codeStart == 0) return;
        const qreal pad = 12;
        const qreal startY = codeStart == 0 ? y : codeStart;
        qreal ly = startY + pad;
        QFont f = mono;
        if (QFontDatabase::families().contains(QStringLiteral("Consolas")))
            f.setFamily(QStringLiteral("Consolas"));
        /* 现有版 tfCode = 12px（DIP）；Qt 字号按 px 走 pointSizeF(px*0.75)，
           行高 = 字号×1.5 = 18，与 DWrite uniform 行距同口径。 */
        f.setPointSizeF(kCodePt * 0.75);
        f.setStyleStrategy(QFont::PreferAntialias);
        const qreal lh = kCodePt * 1.5;
        const qreal maxW = qMax<qreal>(10, contentW - 2 * pad);
        for (const QString& ln : code) {
            /* 一条源码行 = 若干可视行：先折行再逐行产出，行数计入块高，
               不会再把折出来的第二行压到下一行文字上。 */
            for (const QString& seg : WrapCode(ln, f, maxW)) {
                MdLine l;
                l.text = seg;
                l.font = f;
                l.color = sk.text;
                l.x = 12;
                l.y = ly;
                l.h = lh;
                l.clipW = maxW;
                out.push_back(l);
                ly += lh;
            }
        }
        MdBlockBg bg;
        bg.y = startY;
        bg.h = ly - startY + pad;
        bg.code = true;
        bgs.push_back(bg);
        y = startY + bg.h + 12;
        code.clear();
        codeStart = 0;
    };

    auto addRuns = [&](const QVector<MdRun>& runs, qreal pt, QFont::Weight weight, const QColor& col,
                       qreal xOff, qreal bottomGap, bool bullet, const QString& marker, bool codeBg) {
        QFont f = app.UiFont(pt, weight);
        const QFontMetricsF fm(f);
        /* 行高 = 字号×行距系数（现有版 MdMakeFormat 的 uniform 行距）：
           H1 20/1.45、H2/H3 16/14/1.5、正文 13/1.6。按 QFontMetrics 实高乘系数
           会把行距拉得比参照大一圈（13px 字号实测 24~25px，参照 20.8px）。 */
        const qreal lineEm = pt >= kH1Pt ? 1.45 : (pt >= kH3Pt ? 1.50 : 1.60);
        const qreal lh = pt * lineEm;
        const qreal maxW = qMax<qreal>(10, contentW - xOff);
        const QVector<QVector<MdLine>> lines = LayoutInline(runs, f, col, sk.accent, maxW, codeBg);
        if (bullet && !marker.isEmpty()) {
            /* 标记单独占一条空文本行：字体/行高与正文同源，列表项首段是行内代码时
               也不会把 "•" 画成等宽小字。 */
            MdLine mk;
            mk.marker = marker;
            mk.markerX = xOff - 7 - fm.horizontalAdvance(marker);
            mk.font = f;
            mk.color = col;
            mk.x = xOff;
            mk.y = y;
            mk.h = lh;
            out.push_back(mk);
        }
        for (const QVector<MdLine>& vis : lines) {
            for (MdLine l : vis) {
                l.x += xOff;
                l.y = y;
                l.h = lh;
                out.push_back(l);
            }
            y += lh;
        }
        y += bottomGap;
    };

    for (int i = 0; i < src.size(); ++i) {
        const QString raw = src[i];
        const QString t = raw.trimmed();
        if (inCode) {
            if (IsFence(t)) {
                inCode = false;
                flushCode();
            } else {
                code << raw;
            }
            continue;
        }
        if (IsFence(t)) {
            inCode = true;
            /* 与现有版同口径：围栏后先垫 6px，块背景/首行从这 6px 之下起算 */
            codeStart = y + 6;
            y += 6;
            continue;
        }
        /* 空行只分隔块，不额外加高：现有版 md4c 不产出空行项，块间距由各块的
           mb 负责（正文 9 / 列表 4 / H2 9 / H3 6）。再叠 4px 会让段落间距大一圈。 */
        if (t.isEmpty()) continue;
        if (IsRule(t)) {
            MdBlockBg bg;
            bg.y = y + 12;
            bg.h = 1;
            bg.code = false;
            bgs.push_back(bg);
            y += 25;
            continue;
        }
        const int hl = HeadingLevel(t);
        if (hl > 0) {
            qreal pt = kH2Pt;
            qreal mt = 18, mb = 9;
            if (hl == 1) { pt = kH1Pt; mt = first ? 0 : 16; mb = 10; }
            else if (hl >= 3) { pt = kH3Pt; mt = 14; mb = 6; }
            y += mt;
            addRuns(ParseInline(HeadingText(t, hl)), pt, QFont::DemiBold, sk.text, 0, mb, false, QString(), false);
            first = false;
            continue;
        }
        if (t.startsWith(QLatin1Char('>'))) {
            /* 参照不建模引用容器：连续 ">" 行合并成一个普通段落，文本同色且不缩进；
               空引用行仅作段落分隔，不再单独占一行。 */
            QString q = UnquoteLine(t);
            while (i + 1 < src.size()) {
                const QString nx = src[i + 1].trimmed();
                if (!nx.startsWith(QLatin1Char('>'))) break;
                const QString nq = UnquoteLine(nx);
                if (nq.isEmpty()) break;
                q += QLatin1Char(' ') + nq;
                ++i;
            }
            if (!q.isEmpty())
                addRuns(ParseInline(q), kBodyPt, QFont::Normal, sk.textDim, 0, 9, false, QString(), true);
            first = false;
            continue;
        }
        /* 列表：- * + 或 "1." "1)"；缩进按前导空格每 2 格一级 */
        int lead = 0;
        while (lead < t.size() && t[lead] == QLatin1Char(' ')) ++lead;
        const QString body = t.mid(lead);
        bool bullet = false, ord = false;
        QString marker;
        int rest = 0;
        if (body.size() >= 2 && (body[0] == QLatin1Char('-') || body[0] == QLatin1Char('*') ||
                                 body[0] == QLatin1Char('+')) && body[1] == QLatin1Char(' ')) {
            bullet = true;
            marker = QStringLiteral("•");
            rest = 2;
        } else {
            const int m = OrderedMarkerLen(body);
            if (m > 0) {
                ord = true;
                marker = body.left(m - 1);   /* "1." / "1)" */
                rest = m;
            }
        }
        if (bullet || ord) {
            int depth = qMin(4, lead / 2);
            /* 正文左缘取该深度统一值；有序标记宽度已由顶部预扫计入 liIndent。 */
            addRuns(ParseInline(body.mid(rest)), kBodyPt, QFont::Normal, sk.textDim,
                    liIndent[depth], 4, true, marker, true);
            first = false;
            continue;
        }
        if (t.contains(QLatin1Char('|')) && i + 1 < src.size() && IsTableSep(src[i + 1])) {
            /* ===== 表格：表头 panel2 底 + 完整网格（现有版 XjsMd 同口径） ===== */
            QVector<QStringList> rows;
            rows.push_back(SplitCells(t));
            int n = rows[0].size();
            int k = i + 2;
            for (; k < src.size(); ++k) {
                const QString rowRaw = src[k].trimmed();
                if (rowRaw.isEmpty() || !rowRaw.contains(QLatin1Char('|'))) break;
                QStringList cells = SplitCells(rowRaw);
                if (cells.size() > n) n = cells.size();
                rows.push_back(cells);
            }
            if (n <= 0) { y += 4; continue; }
            const qreal hpad = 9, vpad = 7;
            const QFont fCell = app.UiFont(12.5, QFont::Normal);
            const QFont fHead = app.UiFont(12.5, QFont::DemiBold);
            QVector<qreal> nat(n, 0);
            for (int ri = 0; ri < rows.size(); ++ri) {
                const QFont f = (ri == 0) ? fHead : fCell;
                for (int c = 0; c < rows[ri].size() && c < n; ++c) {
                    const QVector<MdRun> rr = ParseInline(rows[ri][c]);
                    nat[c] = qMax(nat[c], RunsWidth(rr, f, sk.accent) + 2 * hpad);
                }
            }
            qreal sum = 0;
            for (int c = 0; c < n; ++c) {
                nat[c] = qMin(nat[c], contentW * 0.55);
                nat[c] = qMax(nat[c], contentW * 0.14);
                sum += nat[c];
            }
            if (sum <= 0) { y += 4; continue; }
            QVector<qreal> colX(n, 0), colW(n, 0);
            qreal cx = 0;
            for (int c = 0; c < n; ++c) {
                colX[c] = cx;
                colW[c] = nat[c] * (contentW / sum);
                cx += colW[c];
            }
            colW[n - 1] = contentW - colX[n - 1];   /* 右缘对齐，消累计误差 */
            const qreal blockY = y + 6;
            MdBlockBg bg;
            bg.y = blockY;
            bg.code = false;
            bg.table = true;
            bg.w = contentW;
            bg.colX = colX;
            qreal ry = 0;
            for (int ri = 0; ri < rows.size(); ++ri) {
                const QFont f = (ri == 0) ? fHead : fCell;
                /* 现有版 tfCell = 12.5px / 1.55 行距（19.375px），不用 QFontMetrics 实高×系数 */
                const qreal lh = 12.5 * 1.55;
                QVector<QVector<QVector<MdLine>>> cellLayouts(n);
                int maxLines = 1;
                for (int c = 0; c < n; ++c) {
                    const QString txt = c < rows[ri].size() ? rows[ri][c] : QString();
                    const QVector<MdRun> rr = ParseInline(txt);
                    cellLayouts[c] = LayoutInline(rr, f, sk.text, sk.accent,
                                                 qMax<qreal>(20, colW[c] - 2 * hpad), false);
                    maxLines = qMax(maxLines, cellLayouts[c].size());
                }
                for (int c = 0; c < n; ++c) {
                    for (int li = 0; li < cellLayouts[c].size(); ++li) {
                        for (MdLine l : cellLayouts[c][li]) {
                            l.x += colX[c] + hpad;
                            l.y = blockY + ry + vpad + li * lh;
                            l.h = lh;
                            l.clipW = colW[c] - 2 * hpad;
                            out.push_back(l);
                        }
                    }
                }
                bg.rowY.push_back(ry);
                ry += maxLines * lh + 2 * vpad;
            }
            bg.h = ry;
            bgs.push_back(bg);
            y = blockY + ry + 14;
            i = k - 1;
            first = false;
            continue;
        }
        if (t.contains(QLatin1Char('|'))) {
            /* 非表格的孤立竖线行按正文处理 */
            addRuns(ParseInline(t), kBodyPt, QFont::Normal, sk.textDim, 0, 4, false, QString(), true);
            first = false;
            continue;
        }
        /* 段落：连续非空行合并；收束行若是 `===`/`---` 下划线，整段改按 Setext 标题排版
           （md4c：段落文字紧贴 `---` 时是二级标题，不是“段落 + 分隔线”）。 */
        QString para = t;
        int setext = 0;
        while (i + 1 < src.size()) {
            const QString nx = src[i + 1].trimmed();
            if (nx.isEmpty()) break;
            const int sx = SetextLevel(nx);
            if (sx > 0) { setext = sx; ++i; break; }
            if (HeadingLevel(nx) > 0 || nx.startsWith(QLatin1Char('>')) ||
                IsFence(nx) || IsRule(nx)) break;
            if (OrderedMarkerLen(nx) > 0) break;                 /* 段落后的有序列表不能并进正文 */
            if (nx.contains(QLatin1Char('|')) && i + 2 < src.size() &&
                IsTableSep(src[i + 2].trimmed())) break;         /* 段落后的表格表头不能并进正文 */
            if (nx.size() > 2 && (nx[0] == QLatin1Char('-') || nx[0] == QLatin1Char('*') ||
                                  nx[0] == QLatin1Char('+')) && nx[1] == QLatin1Char(' ')) break;
            para += QLatin1Char(' ') + nx;
            ++i;
        }
        if (setext > 0) {
            qreal pt = setext == 1 ? kH1Pt : kH2Pt;
            qreal mt = setext == 1 ? (first ? 0 : 16) : 18;
            qreal mb = setext == 1 ? 10 : 9;
            y += mt;
            addRuns(ParseInline(para), pt, QFont::DemiBold, sk.text, 0, mb, false, QString(), false);
        } else {
            addRuns(ParseInline(para), kBodyPt, QFont::Normal, sk.textDim, 0, 9, false, QString(), true);
        }
        first = false;
    }
    if (inCode) flushCode();
    return y + 8;
}

} // namespace xjs
