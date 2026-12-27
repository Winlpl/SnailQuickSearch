#include "xjs_columns.h"

#include <QJsonArray>
#include <QLinearGradient>
#include <QPainter>
#include <QRadialGradient>

#include "xjs_app.h"
#include "xjs_chrome.h"
#include "xjs_dims.h"
#include "xjs_i18n.h"
#include "xjs_layout.h"
#include "xjs_skin.h"

namespace xjs {
namespace {

using namespace dims;

/* 列分隔线 = rgba(127,127,127,.14)（现有版 XjsCol(0x7f7f7f, 0.14f)，皮肤无关） */
QColor ColSep() { return QColor(127, 127, 127, 36); }

/* 溢出时允许压缩的弹性列下限；未列出的列（评分/大小/时间等）不参与压缩 */
qreal ColumnMinWidth(const ColSpec* col) {
    const QString f = col->sortField ? QString::fromUtf8(col->sortField) : QString();
    if (f == QStringLiteral("文件名")) return 160;
    if (f == QStringLiteral("文件夹")) return 110;
    if (f == QStringLiteral("别名")) return 96;
    return col->width;
}

} // namespace

ColumnGeom ColumnsGeometry(const Layout& L, const ColumnSet& set, bool vscrollVisible,
                           bool previewVisible, qreal hscroll) {
    ColumnGeom g;
    for (int i = 0; i < set.n; ++i) {
        if (set.arr[i].visible) g.cols[g.n++] = &set.arr[i];
    }

    const qreal pad = kListPad;
    qreal rightPad = pad;
    if (vscrollVisible) rightPad += (previewVisible ? kScrollPadPreview : kScrollPadNoPreview);
    const qreal avail = (L.list.right() - L.list.left()) - pad - rightPad;

    qreal fixedSum = 0, frSum = 0, flexNeed = 0;
    for (int i = 0; i < g.n; ++i) {
        const qreal w = g.cols[i]->width;
        if (g.cols[i]->flex) { frSum += g.cols[i]->fr; flexNeed += w; }
        else fixedSum += w;
    }
    const qreal free = avail - fixedSum;

    qreal w[ColumnSet::MAX] = {};
    qreal total = 0;
    for (int i = 0; i < g.n; ++i) {
        const ColSpec* col = g.cols[i];
        w[i] = col->flex
                   ? ((free >= flexNeed && frSum > 0) ? free * col->fr / frSum : qreal(col->width))
                   : qreal(col->width);
        total += w[i];
    }
    /* 溢出：先压弹性列（各自压到下限，按可让出的余量比例分摊），压完仍放不下才保留横向滚动；
       否则末列会被窗口右缘裁掉。固定列（用户拖宽/双击接管 = 永久像素宽）不参与压缩 ——
       压缩一旦吃掉固定列，拖宽时边界就被重新分配拽走、手柄追不上光标。 */
    if (total > avail) {
        qreal slack[ColumnSet::MAX] = {};
        qreal slackSum = 0;
        for (int i = 0; i < g.n; ++i) {
            if (!g.cols[i]->flex) continue;
            slack[i] = qMax<qreal>(0, w[i] - ColumnMinWidth(g.cols[i]));
            slackSum += slack[i];
        }
        if (slackSum > 0) {
            const qreal take = qMin(total - avail, slackSum);
            for (int i = 0; i < g.n; ++i)
                if (slack[i] > 0) w[i] -= take * slack[i] / slackSum;
            total -= take;
        }
    }
    /* 内容宽按实际布局宽（压缩后）算，含左右 padding；列起点含横向滚动偏移 */
    g.contentWidth = pad * 2 + total;

    qreal x = L.list.left() + pad - hscroll;
    for (int i = 0; i < g.n; ++i) {
        g.xs[i] = x;
        g.ws[i] = w[i];
        x += w[i];
    }
    return g;
}

void ColumnsRenderHeader(QPainter& p, const Layout& L, const Skin& s, const ColumnGeom& g,
                         const QString& sortField, bool sortAsc, const ColumnVisual* visual) {
    if (L.listHead.height() <= 0) return;

    /* 表头底线（现有版在 listHead.bottom-1 画 1px） */
    p.fillRect(QRectF(L.list.left(), L.listHead.bottom() - 1, L.list.right() - L.list.left(), 1), s.border);

    const int hoverHandle = visual ? visual->hoverHandle : -1;
    const int resizeIdx = visual ? visual->resizeIdx : -1;
    const bool moving = visual && visual->moveDragging;
    const int moveFrom = visual ? visual->moveFrom : -1;
    const int dropTo = visual ? visual->dropTo : -1;

    p.save();
    p.setClipRect(L.listHead);
    const QFont font = App::Get().UiFont(kFontHead, QFont::Medium);
    for (int i = 0; i < g.n; ++i) {
        const ColSpec* col = g.cols[i];
        const QRectF cr(g.xs[i], L.listHead.top(), g.ws[i], L.listHead.height());

        /* 列分隔细线：通栏全高（含最后一列右缘 = 它的调宽手柄位置） */
        p.fillRect(QRectF(cr.right(), cr.top(), 1, cr.height()), ColSep());
        /* 悬停/拖宽中的调整手柄高亮条（源样式 col-resize:hover 7px 背景） */
        if (!moving && (i == hoverHandle || i == resizeIdx)) {
            p.fillRect(QRectF(cr.right() - 3.5, cr.top(), 7, cr.height()), QColor(127, 127, 127, 64));
        }

        const bool sorted = !sortField.isEmpty() && col->sortField &&
                            sortField == QString::fromUtf8(col->sortField);
        QColor tc = sorted ? s.accent : s.textFaint;
        if (moving && i == moveFrom) tc.setAlphaF(tc.alphaF() * 0.45f);   /* 拖动源列淡化 */
        const qreal tx1 = cr.right() - kCellPadX - (sorted ? kHeadSortReserve : 0);
        const QRectF tr(cr.left() + kCellPadX, cr.top(), qMax(tx1 - (cr.left() + kCellPadX), qreal(0)), cr.height());
        DrawEllText(p, Tr(col->labelKey), tr, font, tc,
                    col->right ? Qt::AlignRight : Qt::AlignLeft);
        if (sorted) {
            /* 8×5 两段折线（现有版 ax=right-14，ay 居中，向上=升序） */
            const QColor c = s.accent;
            const qreal ax = cr.right() - 14, ay = (cr.top() + cr.bottom()) / 2;
            p.setPen(QPen(c, 1.6));
            if (sortAsc) {
                p.drawLine(QPointF(ax, ay + 2.5), QPointF(ax + 4, ay - 2.5));
                p.drawLine(QPointF(ax + 4, ay - 2.5), QPointF(ax + 8, ay + 2.5));
            } else {
                p.drawLine(QPointF(ax, ay - 2.5), QPointF(ax + 4, ay + 2.5));
                p.drawLine(QPointF(ax + 4, ay + 2.5), QPointF(ax + 8, ay - 2.5));
            }
        }
    }
    /* 换位拖动中：目标列前 accent 插入条 + ghost 列跟手（源样式 .drop-before / .col-ghost） */
    if (moving && moveFrom >= 0 && moveFrom < g.n) {
        if (dropTo != moveFrom && dropTo >= 0 && dropTo < g.n) {
            const qreal bx = g.xs[dropTo] - 4;
            p.setPen(Qt::NoPen);
            p.setBrush(s.accent);
            p.drawRoundedRect(QRectF(bx, L.listHead.top() + 4, 3, L.listHead.height() - 8), 1.5, 1.5);
            p.setBrush(Qt::NoBrush);
        }
        const qreal gx = g.xs[moveFrom] + (visual->moveCurX - visual->moveStartX);
        const QRectF gr(gx, L.listHead.top(), g.ws[moveFrom], L.listHead.height());
        QColor bg = s.panel2;
        bg.setAlphaF(bg.alphaF() * 0.7f);
        QColor bd = s.borderStrong;
        bd.setAlphaF(bd.alphaF() * 0.7f);
        p.setPen(QPen(bd, 1));
        p.setBrush(bg);
        p.drawRoundedRect(gr, 6, 6);
        QColor tx = s.textFaint;
        tx.setAlphaF(tx.alphaF() * 0.7f);
        const QRectF tr(gr.left() + kCellPadX, gr.top(),
                        qMax(gr.width() - kCellPadX * 2, qreal(0)), gr.height());
        DrawEllText(p, Tr(g.cols[moveFrom]->labelKey), tr, font, tx,
                    g.cols[moveFrom]->right ? Qt::AlignRight : Qt::AlignLeft);
    }
    p.restore();
}

void ColumnsRenderEmpty(QPainter& p, Layout& L, const Skin& s,
                        const QString& tipKey, const QString& subKey,
                        const QString& hintKey, const QVector<EmptySeg>* subSegs,
                        bool showScopeCta, bool scopeHover, bool scopePress,
                        bool searchProgress, qreal progressFrac, bool suppressWelcome,
                        const QString& ctaTextOverride) {
    L.emptyScopeBtn = QRectF();
    const qreal cy = L.list.top() + (L.list.bottom() - L.list.top()) * (kEmptyCenterRatioPct / 100.0);
    const qreal cx = L.list.left() + (L.list.right() - L.list.left()) / 2.0;

    /* 中心柔光 */
    QRadialGradient rad(QPointF(cx, cy), kEmptyGlowR);
    rad.setColorAt(0.0, s.accentSoft);
    QColor none = s.accentSoft;
    none.setAlpha(0);
    rad.setColorAt(1.0, none);
    p.setPen(Qt::NoPen);
    p.setBrush(rad);
    p.drawEllipse(QPointF(cx, cy), kEmptyGlowR, kEmptyGlowR);

    /* 磁盘 + 放大镜线稿（现有版逐点：文件夹轮廓 + 磁头折线 + 镜圈 + 45° 手柄） */
    {
        QColor art = s.accent;
        art.setAlphaF(art.alphaF() * 0.55f);
        const qreal s9 = kEmptyArtStroke;
        const qreal w9 = kEmptyArtW, h9 = kEmptyArtH;
        const qreal fx = cx - w9 / 2.0, fy = cy - h9 / 2.0;
        p.setPen(QPen(art, s9));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(fx, fy + 8, w9, h9 - 8), kEmptyArtRound, kEmptyArtRound);
        p.drawLine(QPointF(fx + 2, fy + 8), QPointF(fx + 12, fy + 8));
        p.drawLine(QPointF(fx + 12, fy + 8), QPointF(fx + 16, fy + 2));
        p.drawLine(QPointF(fx + 16, fy + 2), QPointF(fx + 28, fy + 2));
        const qreal mcx = fx + w9 * 0.62f, mcy = fy + h9 * 0.56f, mr = 11;
        p.drawEllipse(QPointF(mcx, mcy), mr, mr);
        const qreal k = 0.7071f;
        p.drawLine(QPointF(mcx + mr * k, mcy + mr * k),
                   QPointF(mcx + mr * k + 9, mcy + mr * k + 9));
    }

    /* 文案：tip 14px 中字重居中 textDim；sub 12px 居中 textFaint（现有版 g_tfTip / g_tfChip） */
    p.setFont(App::Get().UiFont(kFontTip, QFont::Medium));
    p.setPen(s.textDim);
    p.drawText(QRectF(cx - kEmptyTextHalfW, cy + kEmptyTipTop, kEmptyTextHalfW * 2, kEmptyTipH),
               Qt::AlignHCenter | Qt::AlignVCenter,
               Tr(tipKey.isEmpty() ? QStringLiteral("列表.空态输入关键词") : tipKey));

    p.setFont(App::Get().UiFont(kFontChip, QFont::Normal));
    if (subSegs && !subSegs->isEmpty()) {
        /* 现有版 XjsDrawEmptyMixed：模式名/分类名 accent，其余 textFaint，整行实测宽后居中 */
        const QFontMetricsF fm(App::Get().UiFont(kFontChip, QFont::Normal));
        qreal total = 0;
        for (const EmptySeg& seg : *subSegs) total += fm.horizontalAdvance(seg.text);
        qreal x = cx - total / 2.0;
        for (const EmptySeg& seg : *subSegs) {
            const qreal w = fm.horizontalAdvance(seg.text);
            p.setPen(seg.accent ? s.accent : s.textFaint);
            p.drawText(QRectF(x, cy + kEmptySubTop, w + 1, kEmptySubH),
                       Qt::AlignLeft | Qt::AlignVCenter, seg.text);
            x += w;
        }
    } else if (!subKey.isEmpty() || !suppressWelcome) {
        p.setPen(s.textFaint);
        p.drawText(QRectF(cx - kEmptySubHalfW, cy + kEmptySubTop, kEmptySubHalfW * 2, kEmptySubH),
                   Qt::AlignHCenter | Qt::AlignVCenter,
                   Tr(subKey.isEmpty() ? QStringLiteral("列表.空态欢迎语") : subKey));
    }
    if (!hintKey.isEmpty()) {
        p.setPen(s.textFaint);
        p.drawText(QRectF(cx - kEmptySubHalfW, cy + kEmptyHintTop, kEmptySubHalfW * 2, kEmptyHintH),
                   Qt::AlignHCenter | Qt::AlignVCenter, Tr(hintKey));
    }
    if (searchProgress) {
        /* 现有版空态搜索进度条：cy+108..112，260 宽，轨道 border、填充 accent；
           没有部分扫描数据时先给 18% 起步段，不画假满格 */
        qreal f = progressFrac;
        if (f < 0.0) f = 0.0;
        if (f > 1.0) f = 1.0;
        const QRectF track(cx - 130, cy + 108, 260, 4);
        p.setPen(Qt::NoPen);
        p.setBrush(s.border);
        p.drawRoundedRect(track, 2, 2);
        if (f > 0.0) {
            p.setBrush(s.accent);
            p.drawRoundedRect(QRectF(track.left(), track.top(), track.width() * f, track.height()), 2, 2);
        }
    }
    if (showScopeCta) {
        /* 现有版 XjsRenderEmptyState：面板底 + 描边 + 文字，宽=实测+28、高 26、圆角 7 */
        const QString cta = ctaTextOverride.isEmpty()
            ? Tr(QStringLiteral("列表.空态去搜索范围设置")) : ctaTextOverride;
        const qreal bw = MeasureText(cta, kFontChip) + 28, bh = 26;
        const QRectF b(cx - bw / 2, cy + 126, bw, bh);
        if (b.bottom() <= L.list.bottom()) {
            L.emptyScopeBtn = b;
            const bool hot = scopeHover || scopePress;   /* 参照 XjsRenderEmptyState: hot 兜住按下 */
            p.setPen(QPen(hot ? s.borderStrong : s.border, 1));
            p.setBrush(s.panel2);
            p.drawRoundedRect(b, 7, 7);
            p.setPen(hot ? s.text : s.textDim);
            p.setBrush(Qt::NoBrush);
            p.setFont(App::Get().UiFont(kFontChip, QFont::Normal));
            p.drawText(b, Qt::AlignHCenter | Qt::AlignVCenter, cta);
        }
    }
}

} // namespace xjs
