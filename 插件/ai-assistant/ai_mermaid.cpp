/*
 * ai_mermaid.cpp — 原生 mermaid 图表渲染（QPainter，无 JS/WebView 依赖）
 *
 * 每个 BuildXxx 自己解析源码 → 算布局 → 返回一个固定宽高、paintEvent 里直接绘制的 QWidget。
 * 不追求 mermaid.js 的像素级一致，目标是：常见语法能出图、配色跟随宿主皮肤、解析失败回落源码卡。
 */
#include "ai_mermaid.h"

#include <QDate>
#include <QFontMetricsF>
#include <QHash>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>

namespace {

/* ==================== 主题与小工具 ==================== */

struct MmTheme {
    QColor bg, card, text, secondary, tertiary, accent, cyan, emerald, amber, pink, line;
    bool light = false;
    QVector<QColor> pie;
    QFont base;

    QFont fontAt(qreal px, int weight = QFont::Normal) const {
        QFont f = base;
        if (f.families().isEmpty()) f.setFamily(QStringLiteral("Microsoft YaHei UI"));
        f.setPointSizeF(px * 0.75);
        f.setWeight(static_cast<QFont::Weight>(weight));
        return f;
    }
};

QColor Mix(const QColor& a, const QColor& b, double t) {
    t = std::clamp(t, 0.0, 1.0);
    return QColor(static_cast<int>(std::lround(a.red() * t + b.red() * (1.0 - t))),
                  static_cast<int>(std::lround(a.green() * t + b.green() * (1.0 - t))),
                  static_cast<int>(std::lround(a.blue() * t + b.blue() * (1.0 - t))));
}

QColor Ac(const QColor& c, int alpha) {
    return QColor(c.red(), c.green(), c.blue(), std::clamp(alpha, 0, 255));
}

double Luma(const QColor& c) {
    return (c.red() * 0.2126 + c.green() * 0.7152 + c.blue() * 0.0722) / 255.0;
}

QString elideText(const QString& s, const QFont& f, qreal maxW) {
    return QFontMetricsF(f).elidedText(s, Qt::ElideRight, std::max<qreal>(8, maxW));
}

QStringList wrapText(const QString& text, const QFont& font, qreal maxW) {
    QFontMetricsF fm(font);
    QStringList out;
    const QStringList paras = text.split(QLatin1Char('\n'));
    for (const QString& para : paras) {
        if (para.isEmpty()) {
            out << QString();
            continue;
        }
        QString cur;
        for (const QChar ch : para) {
            const QString next = cur + ch;
            if (!cur.isEmpty() && fm.horizontalAdvance(next) > maxW) {
                out << cur;
                cur = QString(ch);
            } else {
                cur = next;
            }
        }
        if (!cur.isEmpty()) out << cur;
    }
    if (out.isEmpty()) out << QString();
    return out;
}

QString stripQuotes(QString s) {
    s = s.trimmed();
    auto strip = [&s](QChar a, QChar b) {
        if (s.size() >= 2 && s.front() == a && s.back() == b) s = s.mid(1, s.size() - 2);
    };
    strip(QChar('"'), QChar('"'));
    strip(QChar('\''), QChar('\''));
    strip(QChar(0x201C), QChar(0x201D));
    return s.trimmed();
}

QString cleanLabel(QString s) {
    s = stripQuotes(s);
    s.replace(QStringLiteral("#quot;"), QStringLiteral("\""));
    s.replace(QStringLiteral("#amp;"), QStringLiteral("&"));
    s.replace(QStringLiteral("#lt;"), QStringLiteral("<"));
    s.replace(QStringLiteral("#gt;"), QStringLiteral(">"));
    s.replace(QStringLiteral("<br/>"), QStringLiteral("\n"));
    s.replace(QStringLiteral("<br>"), QStringLiteral("\n"));
    s.replace(QStringLiteral("<br />"), QStringLiteral("\n"));
    return s.trimmed();
}

QStringList bracketItems(const QString& line) {
    const int l = line.indexOf(QLatin1Char('['));
    const int r = line.lastIndexOf(QLatin1Char(']'));
    if (l < 0 || r <= l) return {};
    const QString inner = line.mid(l + 1, r - l - 1);
    QStringList out;
    QString cur;
    bool inQ = false;
    QChar q;
    for (const QChar c : inner) {
        if (inQ) {
            cur += c;
            if (c == q) inQ = false;
            continue;
        }
        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            inQ = true;
            q = c;
            cur += c;
            continue;
        }
        if (c == QLatin1Char(',')) {
            out << stripQuotes(cur);
            cur.clear();
            continue;
        }
        cur += c;
    }
    if (!cur.trimmed().isEmpty()) out << stripQuotes(cur);
    return out;
}

QVector<double> parseNumberList(const QString& line) {
    QVector<double> v;
    for (const QString& s : bracketItems(line)) {
        bool ok = false;
        const double d = s.trimmed().toDouble(&ok);
        if (ok) v << d;
    }
    return v;
}

QVector<QString> codeLines(const QString& code) {
    QVector<QString> out;
    for (QString s : code.split(QLatin1Char('\n'))) {
        if (s.endsWith(QLatin1Char('\r'))) s.chop(1);
        out << s;
    }
    return out;
}

void drawArrowHead(QPainter& p, const QPointF& tip, const QPointF& dir, qreal size, const QColor& col) {
    const qreal len = std::hypot(dir.x(), dir.y());
    if (len < 1e-6) return;
    const QPointF d(dir.x() / len, dir.y() / len);
    const QPointF n(-d.y(), d.x());
    QPainterPath path;
    path.moveTo(tip);
    path.lineTo(tip - d * size + n * size * 0.55);
    path.lineTo(tip - d * size - n * size * 0.55);
    path.closeSubpath();
    p.save();
    p.setPen(Qt::NoPen);
    p.setBrush(col);
    p.drawPath(path);
    p.restore();
}

QPointF cubicAt(const QPointF& a, const QPointF& c1, const QPointF& c2, const QPointF& b, qreal t) {
    const qreal u = 1.0 - t;
    return a * (u * u * u) + c1 * (3 * u * u * t) + c2 * (3 * u * t * t) + b * (t * t * t);
}

class MmWidget : public QWidget {
public:
    MmWidget(int w, int h, QWidget* parent, std::function<void(QPainter&, const QRectF&)> draw)
        : QWidget(parent), m_draw(std::move(draw)) {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setFixedSize(std::max(60, w), std::max(40, h));
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);
        if (m_draw) m_draw(p, QRectF(rect()));
    }

private:
    std::function<void(QPainter&, const QRectF&)> m_draw;
};

QString fmtNum(double v) {
    if (std::fabs(v) < 1e-9) return QStringLiteral("0");
    const double a = std::fabs(v);
    if (a >= 1000000) return QString::number(v / 1000000.0, 'g', 3) + QStringLiteral("M");
    if (a >= 10000) return QString::number(v / 1000.0, 'g', 3) + QStringLiteral("k");
    if (a >= 100) return QString::number(v, 'f', 0);
    if (a >= 1) return QString::number(v, 'g', 4);
    return QString::number(v, 'g', 2);
}

/* ==================== xychart-beta ==================== */

struct XYModel {
    QString title, xLabel, yLabel, barName = QStringLiteral("数值"), lineName = QStringLiteral("趋势");
    QStringList cats;
    QVector<double> bars, line;
    bool hasBar = false, hasLine = false;
    bool hasY = false;
    double yMin = 0, yMax = 0;
};

QWidget* BuildXychart(const QVector<QString>& lines, int W, const MmTheme& th, QWidget* parent) {
    XYModel m;
    const QRegularExpression arrowRe(QStringLiteral(R"re((-?\d+(?:\.\d+)?)\s*-->\s*(-?\d+(?:\.\d+)?))re"));
    auto seriesName = [](const QString& rest) {
        const int b = rest.indexOf(QLatin1Char('['));
        if (b <= 0) return QString();
        return stripQuotes(rest.left(b).trimmed());
    };
    for (int i = 1; i < lines.size(); ++i) {
        const QString s = lines[i].trimmed();
        if (s.isEmpty() || s.startsWith(QStringLiteral("%%"))) continue;
        if (s.startsWith(QStringLiteral("title"), Qt::CaseInsensitive)) {
            m.title = stripQuotes(s.mid(5).trimmed());
        } else if (s.startsWith(QStringLiteral("x-axis"), Qt::CaseInsensitive)) {
            const QString rest = s.mid(6).trimmed();
            if (rest.contains(QLatin1Char('['))) m.cats = bracketItems(rest);
            else m.xLabel = stripQuotes(rest);
        } else if (s.startsWith(QStringLiteral("y-axis"), Qt::CaseInsensitive)) {
            const QString rest = s.mid(6).trimmed();
            const auto mm = arrowRe.match(rest);
            if (mm.hasMatch()) {
                m.hasY = true;
                m.yMin = mm.captured(1).toDouble();
                m.yMax = mm.captured(2).toDouble();
                const QString lab = rest.left(static_cast<int>(mm.capturedStart())).trimmed();
                if (!lab.isEmpty()) m.yLabel = stripQuotes(lab);
            }
        } else if (s.startsWith(QStringLiteral("bar"), Qt::CaseInsensitive)) {
            const QString rest = s.mid(3).trimmed();
            m.bars = parseNumberList(rest);
            if (!m.bars.isEmpty()) {
                m.hasBar = true;
                const QString nm = seriesName(rest);
                if (!nm.isEmpty()) m.barName = nm;
            }
        } else if (s.startsWith(QStringLiteral("line"), Qt::CaseInsensitive)) {
            const QString rest = s.mid(4).trimmed();
            m.line = parseNumberList(rest);
            if (!m.line.isEmpty()) {
                m.hasLine = true;
                const QString nm = seriesName(rest);
                if (!nm.isEmpty()) m.lineName = nm;
            }
        }
    }
    if (!m.hasBar && !m.hasLine) return nullptr;

    int n = std::max({static_cast<int>(m.cats.size()), static_cast<int>(m.bars.size()), static_cast<int>(m.line.size()), 1});
    while (m.cats.size() < n) m.cats << QString::number(m.cats.size() + 1);

    double dataMin = 0.0, dataMax = 1.0;
    bool first = true;
    auto take = [&](const QVector<double>& v) {
        for (double d : v) {
            if (first) {
                dataMin = dataMax = d;
                first = false;
            } else {
                dataMin = std::min(dataMin, d);
                dataMax = std::max(dataMax, d);
            }
        }
    };
    take(m.bars);
    take(m.line);
    QVector<double> ticks;
    double lo = 0.0, hi = 1.0;
    if (m.hasY) {
        lo = m.yMin;
        hi = m.yMax;
        for (int i = 0; i <= 4; ++i) ticks << lo + (hi - lo) * i / 4.0;
    } else {
        if (dataMin >= 0) dataMin = 0;
        if (dataMax <= dataMin) dataMax = dataMin + 1;
        const double span = (dataMax - dataMin) * 1.06;
        const double raw = span / 4.0;
        const double mag = std::pow(10.0, std::floor(std::log10(std::max(raw, 1e-9))));
        const double norm = raw / mag;
        const double step = (norm <= 1 ? 1 : norm <= 2 ? 2 : norm <= 2.5 ? 2.5 : norm <= 5 ? 5 : 10) * mag;
        lo = std::floor(dataMin / step) * step;
        hi = std::ceil((dataMin + span) / step) * step;
        if (hi <= lo) hi = lo + step;
        for (double v = lo; v <= hi + step * 1e-6; v += step) ticks << v;
    }

    const bool rot = n > 6;
    const bool legend = m.hasBar && m.hasLine;
    const int top = 10;
    const int titleH = m.title.isEmpty() ? 0 : 24;
    const int legendH = legend ? 20 : 0;
    const int plotH = 150;
    const int bottom = rot ? 46 : 26;
    const int H = top + titleH + legendH + plotH + bottom + 10;

    auto draw = [m, ticks, lo, hi, n, rot, legend, top, titleH, legendH, plotH, bottom, W, th](QPainter& p,
                                                                                                 const QRectF&) {
        const qreal L = 48, R = W - 14;
        const qreal T = top + titleH + legendH;
        const qreal B = T + plotH;
        const qreal plotW = R - L;
        const qreal plotHt = B - T;
        const QFont titleF = th.fontAt(13, QFont::DemiBold);
        const QFont labF = th.fontAt(10.5);
        const QFont smallF = th.fontAt(10);

        if (!m.title.isEmpty()) {
            p.setFont(titleF);
            p.setPen(th.text);
            p.drawText(QRectF(12, top, W - 24, 20), Qt::AlignLeft | Qt::AlignVCenter, m.title);
        }
        if (legend) {
            qreal x = W - 14;
            p.setFont(smallF);
            const QFontMetricsF fm(smallF);
            if (m.hasLine) {
                const qreal tw = fm.horizontalAdvance(m.lineName);
                x -= tw;
                p.setPen(th.secondary);
                p.drawText(QPointF(x, top + titleH + 13), m.lineName);
                x -= 18;
                p.setPen(QPen(th.cyan, 2.0));
                p.drawLine(QPointF(x, top + titleH + 9), QPointF(x + 13, top + titleH + 9));
                x -= 12;
            }
            if (m.hasBar) {
                const qreal tw = fm.horizontalAdvance(m.barName);
                x -= tw;
                p.setPen(th.secondary);
                p.drawText(QPointF(x, top + titleH + 13), m.barName);
                x -= 14;
                p.setPen(Qt::NoPen);
                p.setBrush(th.accent);
                p.drawRoundedRect(QRectF(x, top + titleH + 4, 9, 9), 2, 2);
            }
        }

        auto yPos = [&](double v) {
            const double t = (hi > lo) ? (v - lo) / (hi - lo) : 0.0;
            return B - plotHt * std::clamp(t, 0.0, 1.0);
        };
        /* 网格 + 刻度 */
        p.setFont(labF);
        for (double tv : ticks) {
            const qreal y = yPos(tv);
            p.setPen(QPen(Ac(th.text, 24), 1));
            p.drawLine(QPointF(L, y), QPointF(R, y));
            p.setPen(th.tertiary);
            p.drawText(QRectF(0, y - 8, L - 7, 16), Qt::AlignRight | Qt::AlignVCenter, fmtNum(tv));
        }
        p.setPen(QPen(Ac(th.text, 90), 1.2));
        p.drawLine(QPointF(L, T), QPointF(L, B));
        p.drawLine(QPointF(L, B), QPointF(R, B));

        if (!m.yLabel.isEmpty()) {
            p.save();
            const QFont ylf = th.fontAt(10.5);
            p.setFont(ylf);
            p.setPen(th.tertiary);
            p.translate(12, (T + B) / 2.0);
            p.rotate(-90);
            p.drawText(QRectF(-plotHt / 2.0, -9, plotHt, 18), Qt::AlignCenter, m.yLabel);
            p.restore();
        }

        const qreal slot = plotW / n;
        const qreal barW = std::clamp(slot * 0.56, 3.0, 42.0);
        const qreal y0 = yPos(std::clamp(0.0, lo, hi));
        if (m.hasBar) {
            for (int i = 0; i < n; ++i) {
                const double v = i < m.bars.size() ? m.bars[i] : 0.0;
                const qreal cx = L + slot * (i + 0.5);
                const qreal vy = yPos(v);
                const qreal topY = std::min(vy, y0);
                const qreal botY = std::max(vy, y0);
                QRectF br(cx - barW / 2.0, topY, barW, std::max<qreal>(1.0, botY - topY));
                QPainterPath path;
                const qreal rad = std::min<qreal>(4.0, barW / 2.0);
                path.addRoundedRect(br, rad, rad);
                p.setPen(Qt::NoPen);
                p.setBrush(th.accent);
                p.drawPath(path);
            }
        }
        if (m.hasLine) {
            QPainterPath path;
            QVector<QPointF> pts;
            for (int i = 0; i < n; ++i) {
                const double v = i < m.line.size() ? m.line[i] : 0.0;
                const QPointF pt(L + slot * (i + 0.5), yPos(v));
                pts << pt;
                if (i == 0) path.moveTo(pt);
                else path.lineTo(pt);
            }
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(th.cyan, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPath(path);
            for (const QPointF& pt : pts) {
                p.setPen(QPen(th.cyan, 1.6));
                p.setBrush(th.bg);
                p.drawEllipse(pt, 3.0, 3.0);
            }
        }
        /* x 轴分类标签 */
        p.setFont(labF);
        p.setPen(th.tertiary);
        const QFontMetricsF lfm(labF);
        int skip = 1;
        if (n > 1) {
            const int maxLabels = std::max(1, static_cast<int>(plotW / (rot ? 30.0 : 44.0)));
            skip = (n + maxLabels - 1) / maxLabels;
        }
        for (int i = 0; i < n; i += skip) {
            const qreal cx = L + slot * (i + 0.5);
            const QString lab = elideText(m.cats.value(i), labF, rot ? 74 : std::max<qreal>(30, slot * 1.4));
            if (!rot) {
                p.drawText(QRectF(cx - slot, B + 5, slot, 18), Qt::AlignHCenter | Qt::AlignTop, lab);
            } else {
                p.save();
                p.translate(cx + 3, B + 10);
                p.rotate(-35);
                p.drawText(QPointF(0, lfm.ascent()), lab);
                p.restore();
            }
        }
    };
    auto* w = new MmWidget(W, H, parent, draw);
    w->setProperty("mmKind", QStringLiteral("XYCHART-BETA"));
    return w;
}

/* ==================== pie ==================== */

struct PieModel {
    QString title;
    bool showData = false;
    struct Slice {
        QString label;
        double value = 0;
    };
    QVector<Slice> slices;
};

QWidget* BuildPie(const QVector<QString>& lines, int W, const MmTheme& th, QWidget* parent) {
    PieModel m;
    for (int i = 0; i < lines.size(); ++i) {
        QString s = lines[i].trimmed();
        if (s.isEmpty() || s.startsWith(QStringLiteral("%%"))) continue;
        if (i == 0) {
            if (s.contains(QStringLiteral("showData"), Qt::CaseInsensitive)) m.showData = true;
            continue;
        }
        if (s.startsWith(QStringLiteral("title"), Qt::CaseInsensitive)) {
            m.title = stripQuotes(s.mid(5).trimmed());
            continue;
        }
        if (s.contains(QStringLiteral("showData"), Qt::CaseInsensitive) && !s.contains(QLatin1Char(':'))) {
            m.showData = true;
            continue;
        }
        const int c = s.lastIndexOf(QLatin1Char(':'));
        if (c <= 0) continue;
        const QString lab = stripQuotes(s.left(c));
        bool ok = false;
        const double val = s.mid(c + 1).trimmed().toDouble(&ok);
        if (ok && val > 0) m.slices.append({lab, val});
    }
    if (m.slices.isEmpty()) return nullptr;
    double total = 0;
    for (const auto& s : m.slices) total += s.value;
    if (total <= 0) return nullptr;

    const int top = 10;
    const int titleH = m.title.isEmpty() ? 0 : 24;
    const int D = std::clamp(W - 190, 96, 128);
    const int rowH = 20;
    const int bodyH = std::max(D + 6, static_cast<int>(m.slices.size()) * rowH + 6);
    const int H = top + titleH + bodyH + 12;

    /* bodyH 在 lambda 外算好 */
    const int bodyTop = top + titleH;
    auto painter = [m, D, rowH, bodyTop, W, th](QPainter& p, const QRectF&) {
        double total = 0;
        for (const auto& s : m.slices) total += s.value;
        if (!m.title.isEmpty()) {
            p.setFont(th.fontAt(13, QFont::DemiBold));
            p.setPen(th.text);
            p.drawText(QRectF(12, 10, W - 24, 20), Qt::AlignLeft | Qt::AlignVCenter, m.title);
        }
        const qreal cx = 14 + D / 2.0;
        const qreal cy = bodyTop + (std::max(D + 6, static_cast<int>(m.slices.size()) * rowH + 6)) / 2.0;
        const QRectF pieRect(cx - D / 2.0, cy - D / 2.0, D, D);
        qreal start = 90.0;
        for (int i = 0; i < m.slices.size(); ++i) {
            const auto& s = m.slices[i];
            const qreal span = -360.0 * (s.value / total);
            const QColor col = th.pie[i % th.pie.size()];
            p.setPen(QPen(th.bg, 2));
            p.setBrush(col);
            p.drawPie(pieRect, static_cast<int>(std::lround(start * 16.0)),
                      static_cast<int>(std::lround(span * 16.0)));
            if (s.value / total >= 0.08) {
                const qreal mid = (start + span / 2.0) * 3.14159265358979323846 / 180.0;
                const QPointF pt(cx + std::cos(mid) * D * 0.30, cy - std::sin(mid) * D * 0.30);
                p.setFont(th.fontAt(10.5, QFont::DemiBold));
                p.setPen(Luma(col) > 0.62 ? QColor(20, 22, 28) : QColor(255, 255, 255));
                p.drawText(QRectF(pt.x() - 24, pt.y() - 9, 48, 18), Qt::AlignCenter,
                           QString::number(std::lround(s.value / total * 100)) + QStringLiteral("%"));
            }
            start += span;
        }
        const qreal lx = 14 + D + 18;
        const qreal avail = W - lx - 10;
        const QFont lf = th.fontAt(11.5);
        const QFont pf = th.fontAt(10.5);
        const QFontMetricsF lfm(lf);
        const QFontMetricsF pfm(pf);
        /* 百分比紧跟在标签列之后（旧版贴最右边缘，窄面板下标签与数字之间空出一大片，
           用户反馈「太靠右」）；先按最长标签 + 最长尾注算列宽，再统一对齐。 */
        QVector<QString> tails;
        qreal maxTailW = 0;
        for (const auto& s : m.slices) {
            const QString pct = QString::number(std::lround(s.value / total * 100)) + QStringLiteral("%");
            const QString tail = m.showData ? QStringLiteral("%1 · %2").arg(pct, fmtNum(s.value)) : pct;
            tails << tail;
            maxTailW = std::max(maxTailW, pfm.horizontalAdvance(tail));
        }
        const qreal labelBudget = std::max<qreal>(24, avail - maxTailW - 14);
        QVector<QString> labels;
        qreal maxLabW = 0;
        for (const auto& s : m.slices) {
            const QString lab = elideText(s.label, lf, labelBudget);
            labels << lab;
            maxLabW = std::max(maxLabW, lfm.horizontalAdvance(lab));
        }
        qreal tailX = lx + 15 + maxLabW + 8;
        tailX = std::min(tailX, W - 10 - maxTailW);
        qreal y = bodyTop + 2;
        for (int i = 0; i < m.slices.size(); ++i) {
            const QColor col = th.pie[i % th.pie.size()];
            p.setPen(Qt::NoPen);
            p.setBrush(col);
            p.drawRoundedRect(QRectF(lx, y + 5, 9, 9), 2.5, 2.5);
            p.setFont(lf);
            p.setPen(th.text);
            p.drawText(QRectF(lx + 15, y, std::max<qreal>(8, tailX - lx - 15 - 6), rowH),
                       Qt::AlignVCenter | Qt::AlignLeft, labels[i]);
            p.setFont(pf);
            p.setPen(th.secondary);
            p.drawText(QRectF(tailX, y, maxTailW + 2, rowH), Qt::AlignVCenter | Qt::AlignLeft, tails[i]);
            y += rowH;
        }
    };
    auto* w = new MmWidget(W, H, parent, painter);
    w->setProperty("mmKind", QStringLiteral("PIE"));
    return w;
}

/* ==================== treemap-beta ==================== */

struct TreeGroup {
    QString name;
    struct Leaf {
        QString name;
        double value = 0;
    };
    QVector<Leaf> leaves;
    double total = 0;
    QRectF rc;
};

QWidget* BuildTreemap(const QVector<QString>& lines, int W, const MmTheme& th, QWidget* parent) {
    QVector<TreeGroup> groups;
    for (int i = 1; i < lines.size(); ++i) {
        const QString raw = lines[i];
        if (raw.trimmed().isEmpty() || raw.trimmed().startsWith(QStringLiteral("%%"))) continue;
        int indent = 0;
        while (indent < raw.size() && raw[indent] == QLatin1Char(' ')) ++indent;
        QString s = raw.trimmed();
        const int c = s.lastIndexOf(QLatin1Char(':'));
        if (c > 0) {
            const QString name = stripQuotes(s.left(c));
            bool ok = false;
            const double val = s.mid(c + 1).trimmed().toDouble(&ok);
            if (ok && val > 0) {
                if (groups.isEmpty()) groups.append(TreeGroup{});
                groups.last().leaves.append({name, val});
                groups.last().total += val;
                continue;
            }
        }
        const QString gname = stripQuotes(s);
        if (!gname.isEmpty()) groups.append(TreeGroup{gname, {}, 0.0, QRectF()});
    }
    double total = 0;
    for (const auto& g : groups) total += g.total;
    if (total <= 0) return nullptr;
    if (groups.size() == 1 && groups[0].name.isEmpty()) groups[0].name = QStringLiteral("占比");

    const int H = std::clamp(static_cast<int>(W * 0.58), 170, 300);

    auto layoutLeaves = [](const QVector<TreeGroup::Leaf>& leaves, const QRectF& r, QVector<QRectF>& out,
                           bool vertical) {
        struct Range {
            int lo, hi;
            double total;
        };
        std::function<void(int, int, QRectF, bool)> rec = [&](int lo, int hi, QRectF box, bool vert) {
            if (lo > hi) return;
            if (lo == hi) {
                if (leaves[lo].value > 0 && box.width() > 0 && box.height() > 0) {
                    while (out.size() <= lo) out.append(QRectF());
                    out[lo] = box;
                }
                return;
            }
            double sum = 0;
            for (int k = lo; k <= hi; ++k) sum += leaves[k].value;
            double acc = 0;
            int split = lo;
            for (int k = lo; k < hi; ++k) {
                acc += leaves[k].value;
                split = k;
                if (acc >= sum / 2.0) break;
            }
            const double frac = sum > 0 ? acc / sum : 0.5;
            QRectF a = box, b = box;
            if (vert) {
                a.setWidth(box.width() * frac);
                b.setLeft(a.right());
            } else {
                a.setHeight(box.height() * frac);
                b.setTop(a.bottom());
            }
            rec(lo, split, a, !vert);
            rec(split + 1, hi, b, !vert);
        };
        rec(0, leaves.size() - 1, r, vertical);
    };

    QVector<QRectF> rects(groups.size());
    {
        std::function<void(int, int, QRectF, bool)> recG = [&](int lo, int hi, QRectF box, bool vert) {
            if (lo > hi) return;
            if (lo == hi) {
                rects[lo] = box;
                return;
            }
            double sum = 0;
            for (int k = lo; k <= hi; ++k) sum += groups[k].total;
            double acc = 0;
            int split = lo;
            for (int k = lo; k < hi; ++k) {
                acc += groups[k].total;
                split = k;
                if (acc >= sum / 2.0) break;
            }
            const double frac = sum > 0 ? acc / sum : 0.5;
            QRectF a = box, b = box;
            if (vert) {
                a.setWidth(box.width() * frac);
                b.setLeft(a.right());
            } else {
                a.setHeight(box.height() * frac);
                b.setTop(a.bottom());
            }
            recG(lo, split, a, !vert);
            recG(split + 1, hi, b, !vert);
        };
        recG(0, groups.size() - 1, QRectF(10, 10, W - 20, H - 20), (W >= H));
    }
    QVector<QVector<QRectF>> leafRects(groups.size());
    for (int gi = 0; gi < groups.size(); ++gi) {
        QRectF g = rects[gi].adjusted(2, 2, -2, -2);
        if (g.width() < 8 || g.height() < 8) continue;
        const bool hasHead = !groups[gi].name.isEmpty() && g.height() > 34;
        QRectF body = g;
        if (hasHead) {
            body.setTop(g.top() + 18);
        }
        leafRects[gi].resize(groups[gi].leaves.size());
        layoutLeaves(groups[gi].leaves, body, leafRects[gi], body.width() >= body.height());
    }

    auto painter = [groups, rects, leafRects, H, W, th](QPainter& p, const QRectF&) {
        const QFont headF = th.fontAt(11.5, QFont::DemiBold);
        const QFont leafF = th.fontAt(11);
        const QFont valF = th.fontAt(10);
        for (int gi = 0; gi < groups.size(); ++gi) {
            const QRectF g = rects[gi].adjusted(2, 2, -2, -2);
            if (g.width() < 8 || g.height() < 8) continue;
            const bool hasHead = !groups[gi].name.isEmpty() && g.height() > 34;
            if (hasHead) {
                p.setFont(headF);
                p.setPen(th.secondary);
                p.drawText(QRectF(g.left() + 4, g.top() + 1, g.width() - 8, 16),
                           Qt::AlignLeft | Qt::AlignVCenter,
                           elideText(groups[gi].name, headF, g.width() - 8));
            }
            for (int li = 0; li < groups[gi].leaves.size(); ++li) {
                if (li >= leafRects[gi].size()) break;
                const QRectF r = leafRects[gi][li];
                if (r.width() < 3 || r.height() < 3) continue;
                const QColor base = th.pie[(gi + li) % th.pie.size()];
                const QRectF box = r.adjusted(1.5, 1.5, -1.5, -1.5);
                p.setPen(QPen(Ac(th.bg, 200), 1));
                p.setBrush(Mix(base, th.card, 0.30));
                p.drawRoundedRect(box, 4, 4);
                if (box.width() < 26 || box.height() < 16) continue;
                p.save();
                p.setClipRect(box.adjusted(4, 2, -4, -2));
                p.setFont(leafF);
                p.setPen(th.text);
                const auto lines = wrapText(groups[gi].leaves[li].name, leafF, box.width() - 8);
                const qreal lh = QFontMetricsF(leafF).height();
                qreal y = box.top() + 4;
                int maxLines = std::max(1, static_cast<int>((box.height() - 16) / lh));
                for (int k = 0; k < lines.size() && k < maxLines; ++k) {
                    p.drawText(QPointF(box.left() + 4, y + QFontMetricsF(leafF).ascent()), lines[k]);
                    y += lh;
                }
                const double pct = groups[gi].total > 0 ? groups[gi].leaves[li].value / groups[gi].total : 0;
                if (box.height() >= y - box.top() + 16) {
                    p.setFont(valF);
                    p.setPen(th.secondary);
                    p.drawText(QRectF(box.left() + 4, y + 1, box.width() - 8, 14), Qt::AlignLeft | Qt::AlignVCenter,
                               fmtNum(groups[gi].leaves[li].value) + QStringLiteral(" · ") +
                                   QString::number(std::lround(pct * 100)) + QStringLiteral("%"));
                }
                p.restore();
            }
        }
    };
    auto* w = new MmWidget(W, H, parent, painter);
    w->setProperty("mmKind", QStringLiteral("TREEMAP-BETA"));
    return w;
}

/* ==================== timeline ==================== */

struct TimelineRow {
    QString section;
    QString period;
    QStringList events;
};

QWidget* BuildTimeline(const QVector<QString>& lines, int W, const MmTheme& th, QWidget* parent) {
    QString title;
    QVector<TimelineRow> rows;
    for (int i = 1; i < lines.size(); ++i) {
        const QString s = lines[i].trimmed();
        if (s.isEmpty() || s.startsWith(QStringLiteral("%%"))) continue;
        if (s.startsWith(QStringLiteral("title"), Qt::CaseInsensitive)) {
            title = stripQuotes(s.mid(5).trimmed());
            continue;
        }
        if (s.startsWith(QStringLiteral("section"), Qt::CaseInsensitive)) {
            const QString sec = stripQuotes(s.mid(7).trimmed());
            rows.append({sec, QString(), {}});
            continue;
        }
        const QStringList parts = s.split(QLatin1Char(':'));
        TimelineRow row;
        row.period = stripQuotes(parts.value(0));
        for (int k = 1; k < parts.size(); ++k) {
            const QString ev = stripQuotes(parts[k]);
            if (!ev.isEmpty()) row.events << ev;
        }
        rows.append(row);
    }
    if (rows.isEmpty()) return nullptr;

    const QFont periodF = th.fontAt(12, QFont::DemiBold);
    const QFont eventF = th.fontAt(11.5);
    const QFont secF = th.fontAt(11.5, QFont::DemiBold);
    const qreal textW = std::max<qreal>(60, W - 52);
    struct Lay {
        qreal y = 0;
        QStringList periodLines;
        QVector<QStringList> eventLines;
    };
    QVector<Lay> lays(rows.size());
    qreal y = 14;
    if (!title.isEmpty()) y += 24;
    const qreal periodLH = QFontMetricsF(periodF).height();
    const qreal eventLH = QFontMetricsF(eventF).height();
    QString lastSec;
    for (int i = 0; i < rows.size(); ++i) {
        Lay& L = lays[i];
        if (!rows[i].section.isEmpty() && rows[i].section != lastSec) {
            lastSec = rows[i].section;
            y += 22;
        }
        if (!rows[i].period.isEmpty()) {
            L.periodLines = wrapText(rows[i].period, periodF, textW);
            y += L.periodLines.size() * periodLH + 2;
        }
        for (const QString& ev : rows[i].events) {
            const QStringList ls = wrapText(ev, eventF, textW - 8);
            L.eventLines.append(ls);
            y += ls.size() * eventLH + 3;
        }
        L.y = y;
        y += 12;
    }
    const int H = static_cast<int>(std::ceil(y + 10));

    auto painter = [rows, lays, title, textW, periodF, eventF, secF, W, th](QPainter& p, const QRectF&) {
        qreal y = 14;
        if (!title.isEmpty()) {
            p.setFont(th.fontAt(13, QFont::DemiBold));
            p.setPen(th.text);
            p.drawText(QRectF(12, 10, W - 24, 20), Qt::AlignLeft | Qt::AlignVCenter, title);
            y += 24;
        }
        const qreal lineX = 22;
        qreal endY = 0;
        for (const Lay& L : lays) endY = std::max(endY, L.y);
        p.setPen(QPen(Ac(th.text, 44), 1.6));
        p.drawLine(QPointF(lineX, y + 6), QPointF(lineX, std::max(y + 10, endY - 4)));
        QString lastSec;
        const QFontMetricsF pfm(periodF);
        const QFontMetricsF efm(eventF);
        qreal cur = y;
        for (int i = 0; i < rows.size(); ++i) {
            if (!rows[i].section.isEmpty() && rows[i].section != lastSec) {
                lastSec = rows[i].section;
                cur += 22;
                p.setFont(secF);
                p.setPen(th.accent);
                p.drawText(QRectF(38, cur - 20, W - 50, 18), Qt::AlignLeft | Qt::AlignVCenter, rows[i].section);
            }
            const Lay& L = lays[i];
            qreal py = cur;
            if (!rows[i].period.isEmpty() || !rows[i].events.isEmpty()) {
                p.setPen(Qt::NoPen);
                p.setBrush(th.accent);
                p.drawEllipse(QPointF(lineX, py + 7), 4.2, 4.2);
            }
            p.setFont(periodF);
            for (const QString& ln : L.periodLines) {
                p.setPen(th.text);
                p.drawText(QPointF(38, py + pfm.ascent()), ln);
                py += pfm.height();
            }
            py += 2;
            p.setFont(eventF);
            for (int k = 0; k < L.eventLines.size(); ++k) {
                p.setPen(Qt::NoPen);
                p.setBrush(Ac(th.secondary, 150));
                p.drawEllipse(QPointF(44, py + efm.height() / 2.0), 1.8, 1.8);
                p.setPen(th.secondary);
                for (const QString& ln : L.eventLines[k]) {
                    p.drawText(QPointF(52, py + efm.ascent()), ln);
                    py += efm.height();
                }
                py += 3;
            }
            cur = L.y + 12;
            Q_UNUSED(textW);
        }
    };
    auto* w = new MmWidget(W, H, parent, painter);
    w->setProperty("mmKind", QStringLiteral("TIMELINE"));
    return w;
}

/* ==================== flowchart / graph / state ==================== */

struct FNode {
    QString id;
    QString label;
    int shape = 0;   /* 0 rect 1 round 2 stadium 3 circle 4 diamond 5 db */
    QRectF rc;
    QStringList lines;
};

struct FEdge {
    int a = -1;
    int b = -1;
    QString label;
    bool arrow = true;
    bool dashed = false;
    bool thick = false;
};

struct FGraph {
    QVector<FNode> nodes;
    QVector<FEdge> edges;
    QHash<QString, int> idx;
    bool lr = false;
};

bool readNodeToken(const QString& s, int& pos, FGraph& g, int& outIdx) {
    const int n = s.size();
    auto skipWs = [&] {
        while (pos < n && s[pos].isSpace()) ++pos;
    };
    skipWs();
    const int st = pos;
    while (pos < n) {
        const QChar c = s[pos];
        if (c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('.') || c == QLatin1Char('-') ||
            c.unicode() > 0x7f) {
            ++pos;
        } else {
            break;
        }
    }
    const QString id = s.mid(st, pos - st);
    if (id.isEmpty()) return false;
    QString label;
    int shape = -1;
    auto readUntil = [&](const QString& close, QString* out) -> bool {
        int p = pos;
        bool inQ = false;
        QChar q;
        for (; p < n; ++p) {
            const QChar c = s[p];
            if (inQ) {
                if (c == q) inQ = false;
                continue;
            }
            if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
                inQ = true;
                q = c;
                continue;
            }
            if (s.mid(p, close.size()) == close) {
                if (out) *out = s.mid(pos, p - pos);
                pos = p + close.size();
                return true;
            }
        }
        return false;
    };
    if (pos + 1 < n && s[pos] == QLatin1Char('(') && s[pos + 1] == QLatin1Char('[')) {
        pos += 2;
        if (readUntil(QStringLiteral("])"), &label)) shape = 2;
        else return false;
    } else if (pos + 1 < n && s[pos] == QLatin1Char('(') && s[pos + 1] == QLatin1Char('(')) {
        pos += 2;
        if (readUntil(QStringLiteral("))"), &label)) shape = 3;
        else return false;
    } else if (pos + 1 < n && s[pos] == QLatin1Char('[') && s[pos + 1] == QLatin1Char('(')) {
        pos += 2;
        if (readUntil(QStringLiteral(")]"), &label)) shape = 5;
        else return false;
    } else if (pos + 1 < n && s[pos] == QLatin1Char('[') && s[pos + 1] == QLatin1Char('[')) {
        pos += 2;
        if (readUntil(QStringLiteral("]]"), &label)) shape = 0;
        else return false;
    } else if (pos < n && s[pos] == QLatin1Char('[')) {
        ++pos;
        if (readUntil(QStringLiteral("]"), &label)) shape = 0;
        else return false;
    } else if (pos < n && s[pos] == QLatin1Char('(')) {
        ++pos;
        if (readUntil(QStringLiteral(")"), &label)) shape = 1;
        else return false;
    } else if (pos < n && s[pos] == QLatin1Char('{')) {
        ++pos;
        if (readUntil(QStringLiteral("}"), &label)) shape = 4;
        else return false;
    } else if (pos < n && s[pos] == QLatin1Char('>')) {
        ++pos;
        if (readUntil(QStringLiteral("]"), &label)) shape = 0;
        else return false;
    }
    const QString clean = label.isEmpty() ? QString() : cleanLabel(label);
    if (!g.idx.contains(id)) {
        FNode nd;
        nd.id = id;
        nd.label = clean.isEmpty() ? id : clean;
        nd.shape = shape < 0 ? 0 : shape;
        g.idx.insert(id, g.nodes.size());
        g.nodes.append(nd);
        outIdx = g.nodes.size() - 1;
    } else {
        outIdx = g.idx.value(id);
        if (!clean.isEmpty()) {
            g.nodes[outIdx].label = clean;
            if (shape >= 0) g.nodes[outIdx].shape = shape;
        }
    }
    /* 跳过 :::class 简写 */
    if (s.mid(pos, 3) == QStringLiteral(":::")) {
        pos += 3;
        while (pos < n && (s[pos].isLetterOrNumber() || s[pos] == QLatin1Char('_') || s[pos] == QLatin1Char('-')))
            ++pos;
    }
    return true;
}

bool readLinkToken(const QString& s, int& pos, FEdge& e) {
    const int n = s.size();
    while (pos < n && s[pos].isSpace()) ++pos;
    if (pos >= n) return false;
    const QChar c = s[pos];
    if (!(c == QLatin1Char('-') || c == QLatin1Char('=') || c == QLatin1Char('.'))) return false;
    QString op;
    while (pos < n && (s[pos] == QLatin1Char('-') || s[pos] == QLatin1Char('.') || s[pos] == QLatin1Char('='))) {
        op += s[pos];
        ++pos;
    }
    if (op.size() == 1 && op != QStringLiteral("=")) return false;
    e.dashed = op.contains(QLatin1Char('.'));
    e.thick = op.contains(QLatin1Char('='));
    e.arrow = false;
    if (pos < n && s[pos] == QLatin1Char('>')) {
        e.arrow = true;
        ++pos;
    } else if (pos < n && (s[pos] == QLatin1Char('o') || s[pos] == QLatin1Char('x')) &&
               (pos + 1 >= n || !s[pos + 1].isLetterOrNumber())) {
        e.arrow = true;
        ++pos;
    }
    if (pos < n && s[pos] == QLatin1Char('|')) {
        const int end = s.indexOf(QLatin1Char('|'), pos + 1);
        if (end > pos) {
            e.label = cleanLabel(s.mid(pos + 1, end - pos - 1));
            pos = end + 1;
        }
    } else if (!e.arrow && pos < n) {
        /* `-- 文本 -->` 旧式带标签边 */
        const int gt = s.indexOf(QLatin1Char('>'), pos);
        const int bar = s.indexOf(QLatin1Char('|'), pos);
        if (gt > pos && (bar < 0 || gt < bar)) {
            QString mid = s.mid(pos, gt - pos);
            while (mid.endsWith(QLatin1Char('-'))) mid.chop(1);
            mid = mid.trimmed();
            if (!mid.isEmpty() && s[gt - 1] == QLatin1Char('-')) {
                e.label = cleanLabel(mid);
                e.arrow = true;
                pos = gt + 1;
            }
        }
    }
    return true;
}

void parseFlowLine(const QString& lineIn, FGraph& g) {
    QString line = lineIn;
    while (line.endsWith(QLatin1Char(';'))) line.chop(1);
    const QStringList stmts = line.split(QLatin1Char(';'));
    for (QString s : stmts) {
        s = s.trimmed();
        if (s.isEmpty()) continue;
        const QString lower = s.toLower();
        if (lower.startsWith(QStringLiteral("subgraph")) || lower == QStringLiteral("end") ||
            lower.startsWith(QStringLiteral("classdef")) || lower.startsWith(QStringLiteral("class ")) ||
            lower.startsWith(QStringLiteral("style ")) || lower.startsWith(QStringLiteral("linkstyle")) ||
            lower.startsWith(QStringLiteral("click ")) || lower.startsWith(QStringLiteral("direction")) ||
            lower.startsWith(QStringLiteral("flowchart")) || lower.startsWith(QStringLiteral("graph ")) ||
            lower == QStringLiteral("graph")) {
            continue;
        }
        int pos = 0;
        QVector<int> sources;
        int idx = -1;
        if (!readNodeToken(s, pos, g, idx)) continue;
        sources << idx;
        while (pos < s.size()) {
            while (pos < s.size() && s[pos].isSpace()) ++pos;
            if (pos >= s.size()) break;
            if (s[pos] == QLatin1Char('&')) {
                ++pos;
                int nid = -1;
                if (readNodeToken(s, pos, g, nid)) sources << nid;
                continue;
            }
            FEdge base;
            const int beforeLink = pos;
            if (!readLinkToken(s, pos, base)) {
                pos = beforeLink;
                break;
            }
            QVector<int> targets;
            while (true) {
                int tid = -1;
                if (!readNodeToken(s, pos, g, tid)) break;
                targets << tid;
                const int save = pos;
                while (pos < s.size() && s[pos].isSpace()) ++pos;
                if (pos < s.size() && s[pos] == QLatin1Char('&')) {
                    ++pos;
                    continue;
                }
                pos = save;
                break;
            }
            if (targets.isEmpty()) break;
            for (int a : sources) {
                for (int b : targets) {
                    FEdge e = base;
                    e.a = a;
                    e.b = b;
                    g.edges.append(e);
                }
            }
            sources = targets;
        }
    }
}

QPainterPath nodeShapePath(int shape, const QRectF& r) {
    QPainterPath path;
    if (shape == 3) {
        QRectF sq = r;
        const qreal d = std::min(sq.width(), sq.height());
        sq = QRectF(sq.center().x() - d / 2.0, sq.center().y() - d / 2.0, d, d);
        path.addEllipse(sq);
    } else if (shape == 4) {
        path.moveTo(r.center().x(), r.top());
        path.lineTo(r.right(), r.center().y());
        path.lineTo(r.center().x(), r.bottom());
        path.lineTo(r.left(), r.center().y());
        path.closeSubpath();
    } else if (shape == 2) {
        path.addRoundedRect(r, r.height() / 2.0, r.height() / 2.0);
    } else if (shape == 1) {
        path.addRoundedRect(r, std::min<qreal>(12, r.height() / 2.0), std::min<qreal>(12, r.height() / 2.0));
    } else if (shape == 5) {
        path.addRoundedRect(r, 8, 8);
    } else {
        path.addRoundedRect(r, 6, 6);
    }
    return path;
}

QWidget* BuildFlow(const FGraph& g0, int W, const MmTheme& th, QWidget* parent, const QString& kindLabel) {
    if (g0.nodes.isEmpty()) return nullptr;
    FGraph g = g0;
    const int N = g.nodes.size();
    /* 排名（Kahn，环上剩余节点顺序补 rank） */
    QVector<int> indeg(N, 0);
    QVector<QVector<int>> adj(N);
    for (const FEdge& e : g.edges) {
        if (e.a >= 0 && e.b >= 0 && e.a != e.b) {
            adj[e.a].append(e.b);
            indeg[e.b]++;
        }
    }
    QVector<int> rank(N, 0);
    QVector<int> queue;
    for (int i = 0; i < N; ++i)
        if (indeg[i] == 0) queue.append(i);
    QVector<bool> done(N, false);
    for (int qi = 0; qi < queue.size(); ++qi) {
        const int u = queue[qi];
        done[u] = true;
        for (int v : adj[u]) {
            rank[v] = std::max(rank[v], rank[u] + 1);
            if (--indeg[v] == 0) queue.append(v);
        }
    }
    for (int i = 0; i < N; ++i) {
        if (done[i]) continue;
        int r = 0;
        for (const FEdge& e : g.edges)
            if (e.b == i && done[e.a]) r = std::max(r, rank[e.a] + 1);
        rank[i] = r;
        done[i] = true;
    }
    int maxRank = 0;
    for (int r : rank) maxRank = std::max(maxRank, r);

    const qreal maxLabelW = std::clamp(W * 0.30, 86.0, 150.0);
    const QFont nodeF = th.fontAt(12);
    const QFontMetricsF nfm(nodeF);
    const qreal lineH = nfm.height();
    for (int i = 0; i < N; ++i) {
        FNode& nd = g.nodes[i];
        nd.lines = wrapText(nd.label, nodeF, maxLabelW);
        qreal tw = 0;
        for (const QString& l : nd.lines) tw = std::max(tw, nfm.horizontalAdvance(l));
        const qreal tht = nd.lines.size() * lineH;
        qreal w = 0, h = 0;
        if (nd.label.isEmpty()) {
            w = h = 16;
            nd.shape = 3;
        } else if (nd.shape == 3) {
            const qreal d = std::max<qreal>(34, std::max(tw, tht) + 26);
            w = h = d;
        } else if (nd.shape == 4) {
            w = tw + 44;
            h = tht + 28;
        } else {
            w = tw + 28;
            h = tht + 16;
        }
        nd.rc.setSize(QSizeF(w, h));
    }

    QVector<QVector<int>> byRank(maxRank + 1);
    for (int i = 0; i < N; ++i) byRank[rank[i]].append(i);

    const qreal pad = 12;
    const qreal gapX = g.lr ? 46 : 16;
    const qreal gapY = g.lr ? 16 : 44;
    qreal H = 0;
    if (!g.lr) {
        qreal y = pad;
        for (int r = 0; r <= maxRank; ++r) {
            const auto& row = byRank[r];
            qreal totalW = 0, rowH = 0;
            for (int id : row) {
                totalW += g.nodes[id].rc.width();
                rowH = std::max(rowH, g.nodes[id].rc.height());
            }
            totalW += gapX * std::max(0, static_cast<int>(row.size()) - 1);
            qreal x = (W - totalW) / 2.0;
            for (int id : row) {
                g.nodes[id].rc.moveTopLeft(QPointF(x, y + (rowH - g.nodes[id].rc.height()) / 2.0));
                x += g.nodes[id].rc.width() + gapX;
            }
            y += rowH + gapY;
        }
        H = std::max<qreal>(60, y - gapY + pad);
    } else {
        qreal maxColH = 0;
        for (int r = 0; r <= maxRank; ++r) {
            qreal colH = 0;
            for (int id : byRank[r]) colH += g.nodes[id].rc.height();
            colH += gapY * std::max(0, static_cast<int>(byRank[r].size()) - 1);
            maxColH = std::max(maxColH, colH);
        }
        H = maxColH + pad * 2;
        qreal x = pad;
        for (int r = 0; r <= maxRank; ++r) {
            const auto& col = byRank[r];
            qreal colH = 0, colW = 0;
            for (int id : col) {
                colH += g.nodes[id].rc.height();
                colW = std::max(colW, g.nodes[id].rc.width());
            }
            colH += gapY * std::max(0, static_cast<int>(col.size()) - 1);
            qreal y = (H - colH) / 2.0;
            for (int id : col) {
                g.nodes[id].rc.moveTopLeft(QPointF(x + (colW - g.nodes[id].rc.width()) / 2.0, y));
                y += g.nodes[id].rc.height() + gapY;
            }
            x += colW + gapX;
        }
        H = std::max<qreal>(H, 46);
    }
    H = std::min(H, 4200.0);

    auto draw = [g, W, th, nodeF, lineH, kindLabel](QPainter& p, const QRectF&) {
        Q_UNUSED(kindLabel);
        const QFont edgeF = th.fontAt(10.5);
        const QFontMetricsF efm(edgeF);
        for (int ei = 0; ei < g.edges.size(); ++ei) {
            const FEdge& e = g.edges[ei];
            if (e.a < 0 || e.b < 0) continue;
            /* 双向边（状态机来回转换）走两条平行车道，避免箭头与标签叠在一起。 */
            qreal lane = 0;
            for (int j = 0; j < g.edges.size(); ++j) {
                if (j != ei && g.edges[j].a == e.b && g.edges[j].b == e.a) {
                    lane = (e.a < e.b) ? 9.0 : -9.0;
                    break;
                }
            }
            const QRectF sa = g.nodes[e.a].rc;
            const QRectF sb = g.nodes[e.b].rc;
            QPointF s, t, c1, c2;
            const bool vert = std::fabs(sb.center().y() - sa.center().y()) >= std::fabs(sb.center().x() - sa.center().x());
            if (vert) {
                if (sb.top() >= sa.bottom() - 4) {
                    s = QPointF(sa.center().x(), sa.bottom());
                    t = QPointF(sb.center().x(), sb.top());
                } else if (sa.top() >= sb.bottom() - 4) {
                    s = QPointF(sa.center().x(), sa.top());
                    t = QPointF(sb.center().x(), sb.bottom());
                } else {
                    s = QPointF(sa.center().x(), sa.bottom());
                    t = QPointF(sb.center().x(), sb.top());
                }
                const qreal dy = std::max<qreal>(24, std::fabs(t.y() - s.y()) * 0.45);
                c1 = s + QPointF(0, (t.y() >= s.y() ? dy : -dy));
                c2 = t - QPointF(0, (t.y() >= s.y() ? dy : -dy));
            } else {
                if (sb.left() >= sa.right() - 4) {
                    s = QPointF(sa.right(), sa.center().y());
                    t = QPointF(sb.left(), sb.center().y());
                } else if (sa.left() >= sb.right() - 4) {
                    s = QPointF(sa.left(), sa.center().y());
                    t = QPointF(sb.right(), sb.center().y());
                } else {
                    s = QPointF(sa.right(), sa.center().y());
                    t = QPointF(sb.left(), sb.center().y());
                }
                const qreal dx = std::max<qreal>(24, std::fabs(t.x() - s.x()) * 0.45);
                c1 = s + QPointF((t.x() >= s.x() ? dx : -dx), 0);
                c2 = t - QPointF((t.x() >= s.x() ? dx : -dx), 0);
            }
            if (lane != 0) {
                if (vert) {
                    s.rx() += lane;
                    t.rx() += lane;
                    c1.rx() += lane;
                    c2.rx() += lane;
                } else {
                    s.ry() += lane;
                    t.ry() += lane;
                    c1.ry() += lane;
                    c2.ry() += lane;
                }
            }
            QPainterPath path;
            path.moveTo(s);
            path.cubicTo(c1, c2, t);
            QPen ep(Ac(th.secondary, 190), e.thick ? 2.0 : 1.4);
            if (e.dashed) ep.setStyle(Qt::DashLine);
            ep.setCapStyle(Qt::RoundCap);
            p.setPen(ep);
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
            if (e.arrow) {
                const QPointF dir = t - c2;
                drawArrowHead(p, t, dir, e.thick ? 8.5 : 7.0, Ac(th.secondary, 220));
            }
            if (!e.label.isEmpty()) {
                const QPointF mid = cubicAt(s, c1, c2, t, 0.5);
                const qreal tw = efm.horizontalAdvance(e.label);
                const QRectF lr(mid.x() - tw / 2.0 - 4, mid.y() - efm.height() / 2.0 - 1, tw + 8, efm.height() + 2);
                p.setPen(Qt::NoPen);
                p.setBrush(th.bg);
                p.drawRoundedRect(lr, 3, 3);
                p.setFont(edgeF);
                p.setPen(th.secondary);
                p.drawText(lr, Qt::AlignCenter, e.label);
            }
        }
        p.setFont(nodeF);
        for (const FNode& nd : g.nodes) {
            const QPainterPath path = nodeShapePath(nd.shape, nd.rc);
            QColor fill = th.card;
            QColor border = Ac(th.accent, nd.shape == 0 ? 150 : 190);
            if (nd.label.isEmpty()) {
                fill = th.accent;
                border = th.accent;
            }
            p.setPen(QPen(border, 1.5));
            p.setBrush(fill);
            p.drawPath(path);
            if (nd.label.isEmpty() || nd.lines.isEmpty()) continue;
            p.setPen(th.text);
            qreal y = nd.rc.center().y() - nd.lines.size() * lineH / 2.0;
            for (const QString& ln : nd.lines) {
                p.drawText(QRectF(nd.rc.left() + 4, y, nd.rc.width() - 8, lineH), Qt::AlignCenter, ln);
                y += lineH;
            }
        }
    };
    auto* w = new MmWidget(W, static_cast<int>(std::ceil(H)), parent, draw);
    w->setProperty("mmKind", kindLabel);
    return w;
}

QWidget* BuildFlowchart(const QVector<QString>& lines, int W, const MmTheme& th, QWidget* parent) {
    FGraph g;
    if (lines.isEmpty()) return nullptr;
    {
        const QString head = lines.first().trimmed();
        const QStringList parts = head.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
        if (parts.size() >= 2) {
            const QString dir = parts[1].toUpper();
            g.lr = (dir == QStringLiteral("LR") || dir == QStringLiteral("RL"));
        }
    }
    for (int i = 1; i < lines.size(); ++i) {
        const QString s = lines[i];
        if (s.trimmed().startsWith(QStringLiteral("%%"))) continue;
        parseFlowLine(s, g);
    }
    if (g.nodes.isEmpty()) return nullptr;
    return BuildFlow(g, W, th, parent, QStringLiteral("FLOWCHART"));
}

QWidget* BuildStateDiagram(const QVector<QString>& lines, int W, const MmTheme& th, QWidget* parent) {
    FGraph g;
    g.lr = true;   /* 状态图多为环/回退边，横向排布比竖向堆叠清楚 */
    QHash<QString, QString> desc;
    const QRegularExpression stateRe(QStringLiteral(R"re(^\s*state\s+"([^"]+)"\s+as\s+([A-Za-z0-9_]+))re"));
    for (int i = 1; i < lines.size(); ++i) {
        QString s = lines[i].trimmed();
        if (s.isEmpty() || s.startsWith(QStringLiteral("%%"))) continue;
        if (s.startsWith(QStringLiteral("stateDiagram")) || s.startsWith(QStringLiteral("direction"))) continue;
        if (s.startsWith(QStringLiteral("note"), Qt::CaseInsensitive)) continue;
        if (s.endsWith(QLatin1Char('{')) || s == QStringLiteral("}")) continue;
        const auto sm = stateRe.match(s);
        if (sm.hasMatch()) {
            desc.insert(sm.captured(2), sm.captured(1));
            continue;
        }
        if (!s.contains(QStringLiteral("-->"))) continue;
        const QStringList trans = s.split(QStringLiteral("-->"));
        if (trans.size() < 2) continue;
        QString left = trans[0].trimmed();
        QString right = trans[1].trimmed();
        QString label;
        const int colon = right.indexOf(QLatin1Char(':'));
        if (colon >= 0) {
            label = cleanLabel(right.mid(colon + 1));
            right = right.left(colon).trimmed();
        }
        if (left.isEmpty() || right.isEmpty()) continue;
        auto ensure = [&](const QString& id) {
            QString key = id;
            QString lab = id;
            int shape = 1;
            if (id == QStringLiteral("[*]")) {
                /* 左侧是起点、右侧是终点：由调用位置区分后改写 key */
                key = QStringLiteral("__state_star");
                lab = QString();
                shape = 3;
            }
            if (!g.idx.contains(key)) {
                FNode nd;
                nd.id = key;
                nd.label = lab;
                nd.shape = shape;
                g.idx.insert(key, g.nodes.size());
                g.nodes.append(nd);
            }
            return g.idx.value(key);
        };
        int a = 0, b = 0;
        if (left == QStringLiteral("[*]")) {
            a = ensure(left);
        } else {
            a = ensure(left);
            if (desc.contains(left)) g.nodes[a].label = desc.value(left);
        }
        if (right == QStringLiteral("[*]")) {
            const QString key = QStringLiteral("__state_end");
            if (!g.idx.contains(key)) {
                FNode nd;
                nd.id = key;
                nd.label = QString();
                nd.shape = 3;
                g.idx.insert(key, g.nodes.size());
                g.nodes.append(nd);
            }
            b = g.idx.value(key);
        } else {
            b = ensure(right);
            if (desc.contains(right)) g.nodes[b].label = desc.value(right);
        }
        FEdge e;
        e.a = a;
        e.b = b;
        e.label = label;
        g.edges.append(e);
    }
    if (g.edges.isEmpty()) return nullptr;
    return BuildFlow(g, W, th, parent, QStringLiteral("STATE"));
}

/* ==================== sequenceDiagram ==================== */

struct SeqModel {
    struct Actor {
        QString id;
        QString name;
    };
    struct Event {
        int type = 0; /* 0 msg, 1 note */
        int a = 0;
        int b = 0;
        QString text;
        bool dashed = false;
        int notePos = 0; /* 0 over, 1 left, 2 right */
    };
    QVector<Actor> actors;
    QVector<Event> events;
};

QWidget* BuildSequence(const QVector<QString>& lines, int W, const MmTheme& th, QWidget* parent) {
    SeqModel m;
    auto actorIndex = [&](const QString& id, const QString& name) {
        for (int i = 0; i < m.actors.size(); ++i)
            if (m.actors[i].id == id) {
                if (!name.isEmpty()) m.actors[i].name = name;
                return i;
            }
        m.actors.append({id, name.isEmpty() ? id : name});
        return static_cast<int>(m.actors.size()) - 1;
    };
    const QRegularExpression partRe(QStringLiteral(R"re(^\s*(?:participant|actor)\s+([^\s]+)(?:\s+as\s+(.+))?$)re"));
    const QRegularExpression msgRe(
        QStringLiteral(R"re(^\s*([^\s:]+?)\s*(-->>|->>|-->|->|--x|-x|--\)|-\))\s*([^\s:]+?)\s*:\s*(.*)$)re"));
    const QRegularExpression noteRe(
        QStringLiteral(R"re(^\s*Note\s+(over|left of|right of)\s+([^:]+?)\s*:\s*(.*)$)re"),
        QRegularExpression::CaseInsensitiveOption);
    for (int i = 1; i < lines.size(); ++i) {
        const QString s = lines[i].trimmed();
        if (s.isEmpty() || s.startsWith(QStringLiteral("%%"))) continue;
        if (s.startsWith(QStringLiteral("sequenceDiagram"))) continue;
        if (s.startsWith(QStringLiteral("autonumber")) || s == QStringLiteral("loop") ||
            s.startsWith(QStringLiteral("loop ")) || s == QStringLiteral("alt") ||
            s.startsWith(QStringLiteral("alt ")) || s == QStringLiteral("else") || s == QStringLiteral("opt") ||
            s.startsWith(QStringLiteral("opt ")) || s == QStringLiteral("end") ||
            s == QStringLiteral("par") || s.startsWith(QStringLiteral("par ")) ||
            s == QStringLiteral("and") || s.startsWith(QStringLiteral("and ")) ||
            s.startsWith(QStringLiteral("activate")) || s.startsWith(QStringLiteral("deactivate")) ||
            s.startsWith(QStringLiteral("rect")))
            continue;
        /* 参与者声明手工拆 "participant ID as 名称"（不依赖可选分组，避免别名丢成 ID）。 */
        {
            const QString low = s.toLower();
            QString rest;
            if (low.startsWith(QStringLiteral("participant "))) rest = s.mid(12).trimmed();
            else if (low.startsWith(QStringLiteral("actor "))) rest = s.mid(6).trimmed();
            if (!rest.isEmpty()) {
                static const QRegularExpression asRe(QStringLiteral("\\s+as\\s+"));
                const auto am = asRe.match(rest);
                if (am.hasMatch()) {
                    actorIndex(rest.left(static_cast<int>(am.capturedStart())).trimmed(),
                               cleanLabel(rest.mid(static_cast<int>(am.capturedEnd())).trimmed()));
                } else {
                    actorIndex(rest.trimmed(), QString());
                }
                continue;
            }
        }
        const auto nm = noteRe.match(s);
        if (nm.hasMatch()) {
            const QString where = nm.captured(1).toLower();
            const QStringList ids = nm.captured(2).split(QLatin1Char(','), Qt::SkipEmptyParts);
            SeqModel::Event ev;
            ev.type = 1;
            ev.text = cleanLabel(nm.captured(3));
            ev.a = actorIndex(ids.value(0).trimmed(), QString());
            ev.b = ids.size() > 1 ? actorIndex(ids.value(1).trimmed(), QString()) : ev.a;
            ev.notePos = where == QStringLiteral("over") ? 0 : (where.startsWith(QStringLiteral("left")) ? 1 : 2);
            m.events.append(ev);
            continue;
        }
        const auto mm = msgRe.match(s);
        if (mm.hasMatch()) {
            const QString aId = mm.captured(1).trimmed();
            const QString op = mm.captured(2);
            const QString bId = mm.captured(3).trimmed();
            SeqModel::Event ev;
            ev.type = 0;
            ev.a = actorIndex(aId, QString());
            ev.b = actorIndex(bId, QString());
            ev.dashed = op.startsWith(QStringLiteral("--"));
            ev.text = cleanLabel(mm.captured(4));
            m.events.append(ev);
        }
    }
    if (m.actors.isEmpty()) return nullptr;
    const int n = m.actors.size();
    const qreal step = (W - 16.0) / std::max(1, n);
    const qreal boxW = std::clamp(step - 14.0, 56.0, 140.0);
    const QFont actorF = th.fontAt(11.5, QFont::DemiBold);
    const QFont msgF = th.fontAt(11);
    const QFont noteF = th.fontAt(10.5);
    const QFontMetricsF msgFm(msgF);
    const QFontMetricsF noteFm(noteF);
    const qreal msgH = msgFm.height() + 10;
    const qreal topBoxY = 10;
    const qreal topBoxH = 28;
    struct EvLay {
        qreal y = 0;
        qreal h = 0;
        QStringList noteLines;
    };
    QVector<EvLay> lays(m.events.size());
    qreal y = topBoxY + topBoxH + 16;
    for (int i = 0; i < m.events.size(); ++i) {
        const auto& ev = m.events[i];
        lays[i].y = y;
        if (ev.type == 0) {
            lays[i].h = msgH + 12;
        } else {
            const qreal boxWNote = std::min<qreal>(W - 30, 220);
            lays[i].noteLines = wrapText(ev.text, noteF, boxWNote - 14);
            lays[i].h = lays[i].noteLines.size() * noteFm.height() + 12 + 8;
        }
        y += lays[i].h;
    }
    const int H = static_cast<int>(std::ceil(y + 14));
    const qreal memoStep = step;
    const qreal memoBoxW = boxW;
    auto painter = [m, lays, n, W, memoStep, memoBoxW, topBoxY, topBoxH, actorF, msgF, noteF, msgFm, noteFm, th](
                       QPainter& p, const QRectF&) {
        auto cx = [&](int i) { return 8.0 + memoStep * (i + 0.5); };
        const qreal bottom = 99999;
        for (int i = 0; i < n; ++i) {
            const qreal x = cx(i);
            p.setPen(QPen(Ac(th.text, 56), 1.2, Qt::DashLine));
            p.drawLine(QPointF(x, topBoxY + topBoxH), QPointF(x, bottom));
            const QRectF br(x - memoBoxW / 2.0, topBoxY, memoBoxW, topBoxH);
            p.setPen(QPen(Ac(th.text, 80), 1));
            p.setBrush(th.card);
            p.drawRoundedRect(br, 6, 6);
            p.setFont(actorF);
            p.setPen(th.text);
            p.drawText(br.adjusted(4, 0, -4, 0), Qt::AlignCenter, elideText(m.actors[i].name, actorF, br.width() - 8));
        }
        for (int i = 0; i < m.events.size(); ++i) {
            const auto& ev = m.events[i];
            const EvLay& L = lays[i];
            if (ev.type == 0) {
                const qreal xa = cx(ev.a);
                const qreal xb = cx(ev.b);
                const qreal ly = L.y + 12 + msgFm.height() / 2.0;
                QPen ap(Ac(th.text, 170), 1.4);
                if (ev.dashed) ap.setStyle(Qt::DashLine);
                p.setPen(ap);
                p.setBrush(Qt::NoBrush);
                if (ev.a == ev.b) {
                    p.drawLine(QPointF(xa, ly - 4), QPointF(xa + 26, ly - 4));
                    p.drawLine(QPointF(xa + 26, ly - 4), QPointF(xa + 26, ly + 6));
                    p.drawLine(QPointF(xa + 26, ly + 6), QPointF(xa + 2, ly + 6));
                    drawArrowHead(p, QPointF(xa, ly + 6), QPointF(-1, 0), 6.5, Ac(th.text, 200));
                } else {
                    p.drawLine(QPointF(xa, ly), QPointF(xb, ly));
                    const qreal dir = xb >= xa ? 1.0 : -1.0;
                    drawArrowHead(p, QPointF(xb, ly), QPointF(dir, 0), 6.5, Ac(th.text, 200));
                }
                p.setFont(msgF);
                p.setPen(th.text);
                QString lab = ev.text;
                if (ev.a == ev.b) {
                    const qreal lx = xa + 32;
                    p.drawText(QRectF(lx, ly - msgFm.height() - 4, std::max<qreal>(40, W - lx - 6), msgFm.height()),
                               Qt::AlignLeft | Qt::AlignVCenter, elideText(lab, msgF, W - lx - 6));
                } else {
                    const qreal mid = (xa + xb) / 2.0;
                    const qreal half = std::min<qreal>(std::fabs(xb - xa) / 2.0 - 8, W / 2.0 - 10);
                    const QRectF lr(mid - std::max<qreal>(30, half), ly - msgFm.height() - 5, 2 * std::max<qreal>(30, half),
                                    msgFm.height());
                    p.drawText(lr, Qt::AlignCenter, elideText(lab, msgF, lr.width()));
                }
            } else {
                const qreal xa = cx(ev.a);
                const qreal xb = cx(ev.b);
                const qreal boxWNote = std::min<qreal>(W - 30, 220);
                qreal bx = (xa + xb) / 2.0 - boxWNote / 2.0;
                if (ev.notePos == 1) bx = xa - boxWNote - 12;
                else if (ev.notePos == 2) bx = xa + 12;
                bx = std::clamp(bx, 8.0, std::max(8.0, W - boxWNote - 8.0));
                const qreal bh = L.noteLines.size() * noteFm.height() + 12;
                const QRectF nr(bx, L.y + 2, boxWNote, bh);
                p.setPen(QPen(Ac(th.amber, 150), 1));
                p.setBrush(Ac(th.amber, 34));
                p.drawRoundedRect(nr, 5, 5);
                p.setFont(noteF);
                p.setPen(th.text);
                qreal ty = nr.top() + 6 + noteFm.ascent();
                for (const QString& ln : L.noteLines) {
                    p.drawText(QPointF(nr.left() + 7, ty), ln);
                    ty += noteFm.height();
                }
            }
        }
    };
    auto* w = new MmWidget(W, H, parent, painter);
    w->setProperty("mmKind", QStringLiteral("SEQUENCE"));
    return w;
}

/* ==================== gantt ==================== */

struct GanttTask {
    QString name;
    QString id;
    QDate start, end;
    bool done = false, active = false, milestone = false;
    bool hasStart = false;
    QString startAfter;
    bool startAfterHas = false;
    bool endByDuration = false;
    int durationDays = 0;
};

struct GanttSection {
    QString name;
    QVector<GanttTask> tasks;
};

QDate parseGanttDate(const QString& in) {
    QString s = stripQuotes(in);
    for (const char* fmt : {"yyyy-MM-dd", "yyyy/MM/dd", "yyyyMMdd"}) {
        const QDate d = QDate::fromString(s, QString::fromLatin1(fmt));
        if (d.isValid()) return d;
    }
    return QDate();
}

int parseGanttDuration(const QString& in) {
    QString s = in.trimmed().toLower();
    if (s.size() < 2) return 0;
    const QChar u = s.back();
    s.chop(1);
    bool ok = false;
    const int n = s.toInt(&ok);
    if (!ok) return 0;
    if (u == QLatin1Char('d')) return n;
    if (u == QLatin1Char('w')) return n * 7;
    if (u == QLatin1Char('h')) return std::max(1, (n + 23) / 24);
    return 0;
}

QWidget* BuildGantt(const QVector<QString>& lines, int W, const MmTheme& th, QWidget* parent) {
    QString title;
    QVector<GanttSection> sections;
    bool hasAnyTask = false;
    for (int i = 1; i < lines.size(); ++i) {
        const QString s = lines[i].trimmed();
        if (s.isEmpty() || s.startsWith(QStringLiteral("%%"))) continue;
        if (s.startsWith(QStringLiteral("title"), Qt::CaseInsensitive)) {
            title = stripQuotes(s.mid(5).trimmed());
            continue;
        }
        if (s.startsWith(QStringLiteral("section"), Qt::CaseInsensitive)) {
            sections.append({stripQuotes(s.mid(7).trimmed()), {}});
            continue;
        }
        if (!s.contains(QLatin1Char(':'))) continue;
        const int c = s.indexOf(QLatin1Char(':'));
        const QString name = cleanLabel(s.left(c));
        const QString rest = s.mid(c + 1);
        QStringList parts = rest.split(QLatin1Char(','), Qt::KeepEmptyParts);
        for (QString& p : parts) p = p.trimmed();
        GanttTask t;
        t.name = name;
        QStringList tokens;
        for (const QString& p : parts) {
            const QString low = p.toLower();
            if (low == QStringLiteral("done")) {
                t.done = true;
                continue;
            }
            if (low == QStringLiteral("active")) {
                t.active = true;
                continue;
            }
            if (low == QStringLiteral("crit")) continue;
            if (low == QStringLiteral("milestone")) {
                t.milestone = true;
                continue;
            }
            if (p.isEmpty()) continue;
            tokens << p;
        }
        if (tokens.size() >= 3) {
            t.id = tokens.takeFirst();
        }
        if (tokens.size() >= 2) {
            const QString a = tokens[0];
            const QString b = tokens[1];
            if (a.toLower().startsWith(QStringLiteral("after "))) {
                t.startAfter = a.mid(6).trimmed();
                t.startAfterHas = true;
            } else {
                const QDate d = parseGanttDate(a);
                if (d.isValid()) {
                    t.start = d;
                    t.hasStart = true;
                }
            }
            const QDate ed = parseGanttDate(b);
            if (ed.isValid()) {
                t.end = ed;
            } else {
                const int dur = parseGanttDuration(b);
                if (dur > 0) {
                    t.endByDuration = true;
                    t.durationDays = dur;
                }
            }
        } else if (tokens.size() == 1) {
            const QString a = tokens[0];
            if (a.toLower().startsWith(QStringLiteral("after "))) {
                t.startAfter = a.mid(6).trimmed();
                t.startAfterHas = true;
            } else {
                const QDate d = parseGanttDate(a);
                if (d.isValid()) {
                    t.start = d;
                    t.hasStart = true;
                }
            }
        }
        if (sections.isEmpty()) sections.append({QString(), {}});
        sections.last().tasks.append(t);
        hasAnyTask = true;
    }
    if (!hasAnyTask) return nullptr;

    /* 解析依赖与默认时间 */
    QHash<QString, QDate> endById;
    QDate cursor;
    bool anyDate = false;
    for (GanttSection& sec : sections) {
        for (GanttTask& t : sec.tasks) {
            if (t.startAfterHas && endById.contains(t.startAfter)) {
                t.start = endById.value(t.startAfter).addDays(1);
                t.hasStart = true;
            }
            if (!t.hasStart) {
                t.start = anyDate ? cursor.addDays(1) : QDate::currentDate();
            }
            if (t.end.isValid()) {
                if (t.end < t.start) t.end = t.start;
            } else if (t.endByDuration) {
                t.end = t.start.addDays(std::max(1, t.durationDays) - 1);
            } else {
                t.end = t.start.addDays(4);
            }
            if (t.milestone) t.end = t.start;
            cursor = t.end;
            anyDate = true;
            if (!t.id.isEmpty()) endById.insert(t.id, t.end);
        }
    }
    QDate minD, maxD;
    bool first = true;
    for (const auto& sec : sections)
        for (const auto& t : sec.tasks) {
            if (first) {
                minD = t.start;
                maxD = t.end;
                first = false;
            } else {
                if (t.start < minD) minD = t.start;
                if (t.end > maxD) maxD = t.end;
            }
        }
    if (first || !minD.isValid()) return nullptr;
    const int totalDays = std::max(1, static_cast<int>(minD.daysTo(maxD)) + 1);

    const qreal labelW = std::clamp(W * 0.34, 84.0, 150.0);
    const qreal chartX = 12 + labelW;
    const qreal chartW = std::max<qreal>(60, W - chartX - 14);
    const qreal top = title.isEmpty() ? 12 : 34;
    const qreal secH = 22, taskH = 26, axisH = 20;
    qreal bodyH = 0;
    for (const auto& sec : sections) {
        if (!sec.name.isEmpty()) bodyH += secH;
        bodyH += sec.tasks.size() * taskH;
    }
    const int H = static_cast<int>(std::ceil(top + bodyH + axisH + 10));

    auto painter2 = [sections, title, minD, maxD, totalDays, labelW, chartX, chartW, top, secH, taskH, axisH, W, H, th](
                        QPainter& p, const QRectF&) {
        const QFont titleF = th.fontAt(13, QFont::DemiBold);
        const QFont secF = th.fontAt(11.5, QFont::DemiBold);
        const QFont taskF = th.fontAt(11);
        const QFont axisF = th.fontAt(10);
        if (!title.isEmpty()) {
            p.setFont(titleF);
            p.setPen(th.text);
            p.drawText(QRectF(12, 10, W - 24, 20), Qt::AlignLeft | Qt::AlignVCenter, title);
        }
        const qreal chartBottom = H - axisH - 10;
        p.setFont(axisF);
        const int ticks = 5;
        for (int i = 0; i < ticks; ++i) {
            const qreal x = chartX + chartW * i / (ticks - 1.0);
            p.setPen(QPen(Ac(th.text, 20), 1));
            p.drawLine(QPointF(x, top), QPointF(x, chartBottom));
            const QDate d = minD.addDays(static_cast<qint64>(std::lround(totalDays * (double(i) / (ticks - 1.0)))));
            QString lab = d.toString(QStringLiteral("MM-dd"));
            if (totalDays > 365) lab = d.toString(QStringLiteral("yyyy-MM"));
            p.setPen(th.tertiary);
            if (i == 0) p.drawText(QRectF(x, chartBottom + 4, 60, 16), Qt::AlignLeft | Qt::AlignVCenter, lab);
            else if (i == ticks - 1) p.drawText(QRectF(x - 60, chartBottom + 4, 60, 16), Qt::AlignRight | Qt::AlignVCenter, lab);
            else p.drawText(QRectF(x - 30, chartBottom + 4, 60, 16), Qt::AlignCenter, lab);
        }
        p.setPen(QPen(Ac(th.text, 60), 1));
        p.drawLine(QPointF(12, chartBottom), QPointF(W - 12, chartBottom));
        qreal y = top;
        for (const auto& sec : sections) {
            if (!sec.name.isEmpty()) {
                p.setFont(secF);
                p.setPen(th.accent);
                p.drawText(QRectF(12, y + 8, W - 24, 18), Qt::AlignLeft | Qt::AlignVCenter, sec.name);
                y += secH;
            }
            for (const auto& t : sec.tasks) {
                const qreal rowCY = y + taskH / 2.0;
                p.setFont(taskF);
                p.setPen(t.done ? th.tertiary : th.text);
                p.drawText(QRectF(12, y + 2, labelW - 8, taskH - 4), Qt::AlignVCenter | Qt::AlignLeft,
                           elideText(t.name, taskF, labelW - 8));
                const double sOff = static_cast<double>(minD.daysTo(t.start)) / totalDays;
                const double eOff = static_cast<double>(minD.daysTo(t.end) + 1) / totalDays;
                const qreal x0 = chartX + chartW * std::clamp(sOff, 0.0, 1.0);
                const qreal x1 = chartX + chartW * std::clamp(eOff, 0.0, 1.0);
                const qreal bw = std::max<qreal>(t.milestone ? 0 : 4, x1 - x0);
                const QColor col = t.done ? th.emerald : (t.active ? th.amber : th.accent);
                if (t.milestone) {
                    QPainterPath mp;
                    const qreal m = 5;
                    mp.moveTo(x0, rowCY - m);
                    mp.lineTo(x0 + m, rowCY);
                    mp.lineTo(x0, rowCY + m);
                    mp.lineTo(x0 - m, rowCY);
                    mp.closeSubpath();
                    p.setPen(Qt::NoPen);
                    p.setBrush(col);
                    p.drawPath(mp);
                } else {
                    p.setPen(Qt::NoPen);
                    p.setBrush(col);
                    p.drawRoundedRect(QRectF(x0, rowCY - 6, bw, 12), 4, 4);
                }
                y += taskH;
            }
        }
        Q_UNUSED(maxD);
    };
    auto* w = new MmWidget(W, H, parent, painter2);
    w->setProperty("mmKind", QStringLiteral("GANTT"));
    return w;
}

/* ==================== mindmap ==================== */

QWidget* BuildMindmap(const QVector<QString>& lines, int W, const MmTheme& th, QWidget* parent) {
    struct MNode {
        QString label;
        int depth = 0;
        QVector<int> children;
        QSizeF size;
        QPointF center;
    };
    QVector<MNode> nodes;
    QVector<int> stack;   /* (node idx) paired with indent below */
    QVector<int> stackIndent;
    auto extractLabel = [](QString s) {
        s = s.trimmed();
        /* root((text)) / A[text] / A(text) / id{text} */
        static const QRegularExpression re(QStringLiteral(R"re((?:^|[^\w])(?:[A-Za-z0-9_]+)?\s*(\(\((.*?)\)\)|\(\[(.*?)\]\)|\[(.*?)\]|\((.*?)\)|\{(.*?)\}))re"));
        const auto m = re.match(s);
        if (m.hasMatch()) {
            for (int g = 2; g <= 6; ++g)
                if (!m.captured(g).isNull() && !m.captured(g).isEmpty()) return cleanLabel(m.captured(g));
        }
        if (s.contains(QStringLiteral("(( ")) || (s.contains(QStringLiteral("((")) && s.endsWith(QStringLiteral("))")))) {
            const int a = s.indexOf(QStringLiteral("(("));
            return cleanLabel(s.mid(a + 2, s.size() - a - 4));
        }
        const int sp = s.indexOf(QLatin1Char(' '));
        if (s.contains(QLatin1Char('(')) && s.endsWith(QLatin1Char(')'))) {
            const int a = s.indexOf(QLatin1Char('('));
            return cleanLabel(s.mid(a + 1, s.size() - a - 2));
        }
        Q_UNUSED(sp);
        return cleanLabel(s);
    };
    for (int i = 1; i < lines.size(); ++i) {
        const QString raw = lines[i];
        if (raw.trimmed().isEmpty() || raw.trimmed().startsWith(QStringLiteral("%%"))) continue;
        int indent = 0;
        while (indent < raw.size() && raw[indent] == QLatin1Char(' ')) ++indent;
        const QString lab = extractLabel(raw.trimmed());
        if (lab.isEmpty()) continue;
        while (!stackIndent.isEmpty() && indent <= stackIndent.last()) {
            stackIndent.removeLast();
            stack.removeLast();
        }
        MNode nd;
        nd.label = lab;
        nd.depth = stack.size();
        const int idx = nodes.size();
        nodes.append(nd);
        if (!stack.isEmpty()) {
            nodes[stack.last()].children.append(idx);
        }
        stack.append(idx);
        stackIndent.append(indent);
    }
    if (nodes.isEmpty()) return nullptr;
    /* 只认第一棵树的根（多棵树时依次挂在虚拟根上不可见，这里取第一个节点集合） */
    const int root = 0;

    int maxDepth = 0;
    std::function<void(int)> calcDepth = [&](int i) {
        maxDepth = std::max(maxDepth, nodes[i].depth);
        for (int c : nodes[i].children) calcDepth(c);
    };
    calcDepth(root);

    const QFont nodeF = th.fontAt(11.5);
    const QFontMetricsF nfm(nodeF);
    const qreal lh = nfm.height();
    const qreal maxLabelW = std::clamp(W / std::max(2, maxDepth + 2) * 0.72, 56.0, 118.0);
    QVector<qreal> levelW(maxDepth + 1, 0.0);
    for (MNode& nd : nodes) {
        const QStringList ls = wrapText(nd.label, nodeF, maxLabelW);
        nd.label = ls.join(QLatin1Char('\n'));
        qreal tw = 0;
        for (const QString& l : ls) tw = std::max(tw, nfm.horizontalAdvance(l));
        nd.size = QSizeF(tw + 20, ls.size() * lh + 10);
        levelW[nd.depth] = std::max(levelW[nd.depth], nd.size.width());
    }
    qreal sumW = 0;
    for (qreal w : levelW) sumW += w;
    const qreal margin = 10;
    const qreal avail = W - 2 * margin;
    qreal hgap = 28;
    if (maxDepth > 0) hgap = std::clamp((avail - sumW) / maxDepth, 10.0, 38.0);
    QVector<qreal> levelX(maxDepth + 1, margin);
    for (int d = 1; d <= maxDepth; ++d) levelX[d] = levelX[d - 1] + levelW[d - 1] + hgap;

    qreal cursor = 0;
    const qreal rowGap = 8;
    std::function<void(int)> place = [&](int i) {
        MNode& nd = nodes[i];
        if (nd.children.isEmpty()) {
            nd.center = QPointF(levelX[nd.depth] + nd.size.width() / 2.0, cursor + nd.size.height() / 2.0);
            cursor += nd.size.height() + rowGap;
            return;
        }
        for (int c : nd.children) place(c);
        const qreal firstY = nodes[nd.children.first()].center.y();
        const qreal lastY = nodes[nd.children.last()].center.y();
        nd.center = QPointF(levelX[nd.depth] + nd.size.width() / 2.0, (firstY + lastY) / 2.0);
    };
    /* 缩进：把每层节点 x 以“节点中心”对齐（size 宽不同） */
    place(root);
    qreal minY = 1e9, maxY = -1e9;
    for (const MNode& nd : nodes) {
        if (nd.size.isEmpty()) continue;
        minY = std::min(minY, nd.center.y() - nd.size.height() / 2.0);
        maxY = std::max(maxY, nd.center.y() + nd.size.height() / 2.0);
    }
    const qreal shiftY = 10 - minY;
    const int H = static_cast<int>(std::ceil(maxY - minY + 20));

    auto painter = [nodes, levelX, levelW, shiftY, lh, nodeF, th, root](QPainter& p, const QRectF&) {
        const QFontMetricsF fm(nodeF);
        for (int i = 0; i < nodes.size(); ++i) {
            const auto& nd = nodes[i];
            for (int c : nd.children) {
                const auto& ch = nodes[c];
                const QPointF s(levelX[nd.depth] + levelW[nd.depth], nd.center.y() + shiftY);
                const QPointF t(levelX[ch.depth] - 4, ch.center.y() + shiftY);
                QPainterPath path;
                path.moveTo(s);
                const qreal mx = (s.x() + t.x()) / 2.0;
                path.cubicTo(QPointF(mx, s.y()), QPointF(mx, t.y()), t);
                p.setPen(QPen(Ac(th.accent, nd.depth == 0 ? 150 : 80), 1.5, Qt::SolidLine, Qt::RoundCap));
                p.setBrush(Qt::NoBrush);
                p.drawPath(path);
            }
        }
        p.setFont(nodeF);
        for (int i = 0; i < nodes.size(); ++i) {
            const auto& nd = nodes[i];
            const QRectF r(levelX[nd.depth], nd.center.y() + shiftY - nd.size.height() / 2.0, nd.size.width(),
                           nd.size.height());
            p.setPen(QPen(nd.depth == 0 ? th.accent : Ac(th.text, 60), 1.3));
            p.setBrush(nd.depth == 0 ? Ac(th.accent, 34) : (nd.depth == 1 ? th.card : QColor(Qt::transparent)));
            p.drawRoundedRect(r, 10, 10);
            p.setPen(th.text);
            qreal ty = r.top() + 5;
            for (const QString& ln : nd.label.split(QLatin1Char('\n'))) {
                p.drawText(QRectF(r.left() + 4, ty, r.width() - 8, lh), Qt::AlignCenter, ln);
                ty += lh;
            }
        }
        Q_UNUSED(root);
    };
    auto* w = new MmWidget(W, H, parent, painter);
    w->setProperty("mmKind", QStringLiteral("MINDMAP"));
    return w;
}

/* ==================== quadrantChart ==================== */

QWidget* BuildQuadrant(const QVector<QString>& lines, int W, const MmTheme& th, QWidget* parent) {
    QString title, xL, xR, yB, yT;
    QString qName[4];
    struct Pt {
        qreal x = 0, y = 0;
        QString label;
    };
    QVector<Pt> pts;
    const QRegularExpression axisRe(QStringLiteral(R"re((.+?)\s*-->\s*(.+))re"));
    const QRegularExpression ptRe(QStringLiteral(R"re(\[\s*(-?[0-9.]+)\s*,\s*(-?[0-9.]+)\s*\])re"));
    for (int i = 1; i < lines.size(); ++i) {
        const QString s = lines[i].trimmed();
        if (s.isEmpty() || s.startsWith(QStringLiteral("%%"))) continue;
        if (s.startsWith(QStringLiteral("title"), Qt::CaseInsensitive)) {
            title = stripQuotes(s.mid(5).trimmed());
        } else if (s.startsWith(QStringLiteral("x-axis"), Qt::CaseInsensitive)) {
            const auto m = axisRe.match(s.mid(6).trimmed());
            if (m.hasMatch()) {
                xL = stripQuotes(m.captured(1));
                xR = stripQuotes(m.captured(2));
            }
        } else if (s.startsWith(QStringLiteral("y-axis"), Qt::CaseInsensitive)) {
            const auto m = axisRe.match(s.mid(6).trimmed());
            if (m.hasMatch()) {
                yB = stripQuotes(m.captured(1));
                yT = stripQuotes(m.captured(2));
            }
        } else if (s.startsWith(QStringLiteral("quadrant-"), Qt::CaseInsensitive)) {
            const int idx = s.mid(9, 1).toInt() - 1;
            if (idx >= 0 && idx < 4) qName[idx] = stripQuotes(s.mid(10).trimmed());
        } else if (s.contains(QLatin1Char('['))) {
            const auto m = ptRe.match(s);
            if (m.hasMatch()) {
                Pt pt;
                pt.x = m.captured(1).toDouble();
                pt.y = m.captured(2).toDouble();
                QString rest = s.left(static_cast<int>(m.capturedStart())).trimmed();
                if (rest.endsWith(QLatin1Char(':'))) rest.chop(1);
                if (rest.isEmpty()) rest = s.mid(static_cast<int>(m.capturedEnd())).trimmed();
                pt.label = stripQuotes(rest);
                pts.append(pt);
            }
        }
    }
    if (pts.isEmpty()) return nullptr;
    const int top = 10;
    const int titleH = title.isEmpty() ? 0 : 24;
    const qreal plotW = W - 32.0;
    const qreal plotH = std::clamp(plotW * 0.72, 150.0, 220.0);
    const qreal axisLabH = 22;
    const int H = static_cast<int>(std::ceil(top + titleH + axisLabH + plotH + 22));

    auto painter = [title, xL, xR, yB, yT, qName, pts, top, titleH, plotW, plotH, axisLabH, W, th](QPainter& p,
                                                                                                    const QRectF&) {
        const qreal L = 16, T = top + titleH + axisLabH;
        const QRectF plot(L, T, plotW, plotH);
        if (!title.isEmpty()) {
            p.setFont(th.fontAt(13, QFont::DemiBold));
            p.setPen(th.text);
            p.drawText(QRectF(12, top, W - 24, 20), Qt::AlignLeft | Qt::AlignVCenter, title);
        }
        /* 四象限淡底 */
        const QRectF q1(plot.left() + plot.width() / 2, plot.top(), plot.width() / 2, plot.height() / 2);
        const QRectF q3(plot.left(), plot.top() + plot.height() / 2, plot.width() / 2, plot.height() / 2);
        p.setPen(Qt::NoPen);
        p.setBrush(Ac(th.accent, 16));
        p.drawRect(q1);
        p.setBrush(Ac(th.accent, 10));
        p.drawRect(q3);
        p.setPen(QPen(Ac(th.text, 70), 1));
        p.setBrush(Qt::NoBrush);
        p.drawRect(plot);
        p.setPen(QPen(Ac(th.text, 56), 1));
        p.drawLine(QPointF(plot.center().x(), plot.top()), QPointF(plot.center().x(), plot.bottom()));
        p.drawLine(QPointF(plot.left(), plot.center().y()), QPointF(plot.right(), plot.center().y()));
        /* 轴名 */
        const QFont axF = th.fontAt(10.5);
        p.setFont(axF);
        p.setPen(th.secondary);
        if (!xL.isEmpty()) p.drawText(QRectF(plot.left(), plot.bottom() + 4, plot.width() / 2, 16),
                                      Qt::AlignLeft | Qt::AlignVCenter, xL);
        if (!xR.isEmpty()) p.drawText(QRectF(plot.center().x(), plot.bottom() + 4, plot.width() / 2, 16),
                                      Qt::AlignRight | Qt::AlignVCenter, xR);
        if (!yT.isEmpty()) p.drawText(QRectF(plot.left(), top + titleH, plot.width(), axisLabH - 2),
                                      Qt::AlignLeft | Qt::AlignVCenter, yT);
        if (!yB.isEmpty()) p.drawText(QRectF(plot.left(), plot.bottom() + 4, plot.width(), 16), Qt::AlignLeft | Qt::AlignBottom, yB);
        /* 象限名 */
        const QFont qF = th.fontAt(10);
        p.setFont(qF);
        p.setPen(th.tertiary);
        auto drawQ = [&](int qi, Qt::Alignment al) {
            if (qi < 0 || qi > 3 || qName[qi].isEmpty()) return;
            p.drawText(plot.adjusted(6, 4, -6, -4), al, qName[qi]);
        };
        drawQ(0, Qt::AlignRight | Qt::AlignTop);
        drawQ(1, Qt::AlignLeft | Qt::AlignTop);
        drawQ(2, Qt::AlignLeft | Qt::AlignBottom);
        drawQ(3, Qt::AlignRight | Qt::AlignBottom);
        /* 点 */
        const QFont ptF = th.fontAt(10.5);
        const QFontMetricsF pfm(ptF);
        for (const Pt& pt : pts) {
            const qreal x = plot.left() + plot.width() * (0.08 + 0.84 * std::clamp(pt.x, 0.0, 1.0));
            const qreal y = plot.bottom() - plot.height() * (0.08 + 0.84 * std::clamp(pt.y, 0.0, 1.0));
            p.setPen(QPen(th.accent, 1.5));
            p.setBrush(Ac(th.accent, 180));
            p.drawEllipse(QPointF(x, y), 4.0, 4.0);
            if (!pt.label.isEmpty()) {
                p.setFont(ptF);
                p.setPen(th.text);
                const qreal tw = pfm.horizontalAdvance(pt.label);
                const qreal lx = (x - tw - 8 < plot.left()) ? x + 7 : x - tw - 7;
                const qreal ly = std::clamp(y - 6, plot.top() + 12, plot.bottom() - 4);
                p.drawText(QPointF(lx, ly), pt.label);
            }
        }
    };
    auto* w = new MmWidget(W, H, parent, painter);
    w->setProperty("mmKind", QStringLiteral("QUADRANT"));
    return w;
}

MmTheme makeTheme(const QColor& bg, const QColor& text, const QColor& secondary, const QColor& tertiary,
                  const QColor& accent, const QColor& cyan, const QColor& emerald, const QColor& amber,
                  const QColor& pink, const QColor& line, const QFont& font) {
    MmTheme th;
    th.bg = bg;
    th.text = text;
    th.secondary = secondary;
    th.tertiary = tertiary;
    th.accent = accent;
    th.cyan = cyan;
    th.emerald = emerald;
    th.amber = amber;
    th.pink = pink;
    th.line = line;
    th.light = Luma(bg) > 0.55;
    th.card = Mix(text, bg, 0.045);
    th.base = font;
    th.pie = {accent, cyan, emerald, amber, pink, QColor(0x8b, 0x5c, 0xf6), Mix(tertiary, secondary, 0.5)};
    return th;
}

enum class Kind {
    Unknown,
    Xychart,
    Pie,
    Treemap,
    Timeline,
    Flowchart,
    State,
    Sequence,
    Gantt,
    Mindmap,
    Quadrant
};

Kind detectKind(const QVector<QString>& lines) {
    for (const QString& raw : lines) {
        const QString s = raw.trimmed();
        if (s.isEmpty() || s.startsWith(QStringLiteral("%%"))) continue;
        const QString l = s.toLower();
        if (l.startsWith(QStringLiteral("xychart"))) return Kind::Xychart;
        if (l.startsWith(QStringLiteral("pie"))) return Kind::Pie;
        if (l.startsWith(QStringLiteral("treemap"))) return Kind::Treemap;
        if (l.startsWith(QStringLiteral("timeline"))) return Kind::Timeline;
        if (l.startsWith(QStringLiteral("flowchart")) || l.startsWith(QStringLiteral("graph"))) return Kind::Flowchart;
        if (l.startsWith(QStringLiteral("statediagram"))) return Kind::State;
        if (l.startsWith(QStringLiteral("sequencediagram"))) return Kind::Sequence;
        if (l.startsWith(QStringLiteral("gantt"))) return Kind::Gantt;
        if (l.startsWith(QStringLiteral("mindmap"))) return Kind::Mindmap;
        if (l.startsWith(QStringLiteral("quadrantchart"))) return Kind::Quadrant;
        return Kind::Unknown;
    }
    return Kind::Unknown;
}

}  // namespace

QString MermaidKindName(const QString& code) {
    const QVector<QString> lines = codeLines(code);
    switch (detectKind(lines)) {
        case Kind::Xychart: return QStringLiteral("XYCHART-BETA");
        case Kind::Pie: return QStringLiteral("PIE");
        case Kind::Treemap: return QStringLiteral("TREEMAP-BETA");
        case Kind::Timeline: return QStringLiteral("TIMELINE");
        case Kind::Flowchart: return QStringLiteral("FLOWCHART");
        case Kind::State: return QStringLiteral("STATE");
        case Kind::Sequence: return QStringLiteral("SEQUENCE");
        case Kind::Gantt: return QStringLiteral("GANTT");
        case Kind::Mindmap: return QStringLiteral("MINDMAP");
        case Kind::Quadrant: return QStringLiteral("QUADRANT");
        default: return QString();
    }
}

QWidget* BuildMermaidChart(const QString& code, int width, const QColor& bg, const QColor& text,
                           const QColor& secondary, const QColor& tertiary, const QColor& accent,
                           const QColor& cyan, const QColor& emerald, const QColor& amber,
                           const QColor& pink, const QColor& line, const QFont& font,
                           QWidget* parent) {
    const int W = std::max(80, width);
    const QVector<QString> lines = codeLines(code);
    const Kind kind = detectKind(lines);
    if (kind == Kind::Unknown) return nullptr;
    const MmTheme th = makeTheme(bg, text, secondary, tertiary, accent, cyan, emerald, amber, pink, line, font);
    switch (kind) {
        case Kind::Xychart: return BuildXychart(lines, W, th, parent);
        case Kind::Pie: return BuildPie(lines, W, th, parent);
        case Kind::Treemap: return BuildTreemap(lines, W, th, parent);
        case Kind::Timeline: return BuildTimeline(lines, W, th, parent);
        case Kind::Flowchart: return BuildFlowchart(lines, W, th, parent);
        case Kind::State: return BuildStateDiagram(lines, W, th, parent);
        case Kind::Sequence: return BuildSequence(lines, W, th, parent);
        case Kind::Gantt: return BuildGantt(lines, W, th, parent);
        case Kind::Mindmap: return BuildMindmap(lines, W, th, parent);
        case Kind::Quadrant: return BuildQuadrant(lines, W, th, parent);
        default: return nullptr;
    }
}
