#include "xjs_text_edit.h"

#include <QFontMetricsF>
#include <QtMath>

namespace xjs::text {

int Step(const QString& text, int index, int direction) {
    if (index < 0) index = 0;
    if (index > text.size()) index = text.size();
    if (direction < 0) {
        if (index <= 0) return 0;
        if (index >= 2 && text.at(index - 1).isLowSurrogate()
            && text.at(index - 2).isHighSurrogate())
            return index - 2;
        return index - 1;
    }
    if (index >= text.size()) return text.size();
    if (index + 1 < text.size() && text.at(index).isHighSurrogate()
        && text.at(index + 1).isLowSurrogate())
        return index + 2;
    return index + 1;
}

bool IsWordChar(QChar c) {
    return c.isLetterOrNumber() || c == QLatin1Char('_') || c.unicode() >= 0x80;
}

int NearestBoundary(const QString& text, const QFontMetricsF& fm, qreal x) {
    int best = 0;
    qreal bestD = -1;
    for (int i = 0;;) {
        const qreal d = qAbs(x - fm.horizontalAdvance(text.left(i)));
        if (bestD < 0 || d < bestD) {
            bestD = d;
            best = i;
        }
        if (i >= text.size()) break;
        i = Step(text, i, 1);   /* 只比较 UTF-16 边界，不落进代理对中间。 */
    }
    return best;
}

QString TruncateUtf16(const QString& text, int maxUnits) {
    if (maxUnits < 0) maxUnits = 0;
    QString out = text;
    if (out.size() > maxUnits) out.truncate(maxUnits);
    if (!out.isEmpty() && out.at(out.size() - 1).isHighSurrogate()) out.chop(1);
    return out;
}

} // namespace xjs::text
