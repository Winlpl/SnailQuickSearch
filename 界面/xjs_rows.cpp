#include "xjs_chrome.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <cstdio>
#include <QFontMetricsF>
#include <QHash>
#include <QLinearGradient>
#include <QPainter>
#include <QTextLayout>
#include <QTextOption>
#include <cmath>

#include "xjs_app.h"
#include "xjs_columns.h"
#include "xjs_dims.h"
#include "xjs_i18n.h"
#include "xjs_row.h"
#include "xjs_search_window.h"
#include "xunjieso.h"

namespace xjs {
namespace {
/* 驱动器占用色：三档语义色（正常=蓝 / ≥80% 琥珀 / ≥90% 红），
   不再沿蓝→红线性插值出中段的粉紫。 */
QColor DriveColor(int percent) {
    const int pc = qBound(0, percent, 100);
    if (pc >= 90) return QColor(239, 68, 68);
    if (pc >= 80) return QColor(245, 158, 11);
    return QColor(96, 165, 250);
}

/* 剪切待移动行罩灰（参照 XjsFillCutDim：bg1 × 0.55 圆角层，压在行内容之上） */
void DrawCutDim(QPainter& p, const Skin& s, const QRectF& rect, qreal radius) {
    QColor dim = s.bg1;
    dim.setAlphaF(dim.alphaF() * 0.55f);
    p.setPen(Qt::NoPen);
    p.setBrush(dim);
    p.drawRoundedRect(rect, radius, radius);
    p.setBrush(Qt::NoBrush);
}

/* 选中行横向渐变底：透明度只有几十个色阶，8 位直出会按整列跳色形成竖向色带；
   预生成带交错噪声抖动的窄条纹理并缓存，按每行实际 y 取相位错开，色彩平均不变。 */
const QImage& SelectionFillTile(int pw, qreal dpr, const QColor& color) {
    struct Cache {
        QImage img;
        int pw = 0;
        qreal dpr = 0;
        QRgb rgba = 0;
    };
    /* 线程局部 + QImage：避免多线程/退出阶段析构静态 QPixmap 访问已销毁的 QGuiApplication。 */
    thread_local Cache cache;
    const QRgb rgba = color.rgba();
    if (cache.pw == pw && cache.dpr == dpr && cache.rgba == rgba) return cache.img;
    const int th = qMax(1, qRound(64.0 * dpr));
    QImage img(pw, th, QImage::Format_ARGB32_Premultiplied);
    const float baseAlpha = color.alphaF() * 255.0f;
    const int r = color.red(), g = color.green(), b = color.blue();
    for (int y = 0; y < th; ++y) {
        QRgb* line = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < pw; ++x) {
            const float t = pw > 1 ? (float(x) + 0.5f) / float(pw) : 0.f;
            const float k = t < 0.88f ? (1.0f - t / 0.88f) : 0.f;
            float n = 0.06711056f * float(x) + 0.00583715f * float(y);
            n -= std::floor(n);
            n *= 52.9829189f;
            n -= std::floor(n);
            const int a = qBound(0, int(baseAlpha * k + n), 255);
            line[x] = qPremultiply(qRgba(r, g, b, a));
        }
    }
    img.setDevicePixelRatio(dpr);
    cache.img = std::move(img);
    cache.pw = pw;
    cache.dpr = dpr;
    cache.rgba = rgba;
    return cache.img;
}

void DrawSelectionFill(QPainter& p, const QRectF& row, qreal radius, const QColor& color) {
    const qreal dpr = qMax<qreal>(1.0, p.device() ? p.device()->devicePixelRatioF() : 1.0);
    const int pw = qMax(1, qRound(row.width() * dpr));
    p.save();
    p.setPen(Qt::NoPen);
    p.setBrushOrigin(row.topLeft());
    p.setBrush(QBrush(SelectionFillTile(pw, dpr, color)));
    p.drawRoundedRect(row, radius, radius);
    p.restore();
}

using namespace dims;

/* 名称列在可见列中的下标：列可换位，名称列不一定在第 0 列；标签有 "名称"/"列.名称" 两种写法。
   片段带起点、驱动器容量条都按它取名称列左缘（参照 XjsDrawSnippetRow 的 textX 入参）。 */
int NameVisibleIndex(const ColumnGeom& g) {
    for (int i = 0; i < g.n; ++i) {
        const QString key = g.cols[i]->labelKey;
        if (key == QStringLiteral("名称") || key == QStringLiteral("列.名称")) return i;
    }
    return 0;
}

/* 行图标缓存：可见行才取，进程级共享；超过上限整体作废（与现有版图标缓存同义） */
QHash<qint64, QPixmap>& IconCache() {
    static QHash<qint64, QPixmap> cache;
    return cache;
}

/* 图标缓存近似字节数（宽×高×4）：条目数上限之外再按内存封顶 ——
   预览卡 112/128px 图标单个就 64KB，512 条最坏可到 32MB */
qint64& IconCacheBytes() {
    static qint64 bytes = 0;
    return bytes;
}

/* 名称最多两行：按字符贪心折行，第二行超出省略 */
/* 网格名称两行折行（参照 XjsDrawGridName）：第一行按字符宽度切，第二行放整段剩余
   （绘制时由矩形裁剪，不补省略号）；切点落在代理对中间时回退一位，避免 emoji 被拆半。 */
QStringList WrapTwo(const QString& text, const QFontMetricsF& fm, qreal width) {
    QStringList out;
    if (text.isEmpty()) return out;
    if (fm.horizontalAdvance(text) <= width) {
        out << text;
        return out;
    }
    int take = 0;
    while (take < text.size() && fm.horizontalAdvance(text.left(take + 1)) <= width) ++take;
    if (take <= 0) take = text.size();   /* 首字符就超宽：整串放第一行（参照 cut<=0 → cut=n） */
    if (take > 0 && take < text.size()
        && text.at(take).isLowSurrogate() && text.at(take - 1).isHighSurrogate())
        --take;
    if (take <= 0) take = 1;
    out << text.left(take);
    const QString rest = text.mid(take);
    if (!rest.isEmpty()) out << rest;
    return out;
}

/* 本轮命中关键词（高亮用）：按结果集变化会失效，故不缓存（引擎侧已是内存读，每帧几十次可忽略） */

/* 按关键词切段（大小写不敏感、取最长不重叠），返回 [起, 止) 列表 */
QVector<QPair<int, int>> KeywordRanges(const QString& text, const QStringList& kws) {
    QVector<QPair<int, int>> out;
    if (text.isEmpty() || kws.isEmpty()) return out;
    int i = 0;
    while (i < text.size()) {
        int bestLen = 0;
        for (const QString& kw : kws) {
            if (kw.isEmpty() || i + kw.size() > text.size()) continue;
            if (text.mid(i, kw.size()).compare(kw, Qt::CaseInsensitive) == 0)
                bestLen = qMax(bestLen, int(kw.size()));
        }
        if (bestLen > 0) {
            out.append({i, i + bestLen});
            i += bestLen;
        } else {
            ++i;
        }
    }
    return out;
}

/* 带高亮的单行文本：整串一个布局、命中区间一次性上色（一行一趟成图，拆段各画会错基线；
   现有版 XjsDrawHlSegs 同口径）。超宽时按同一个省略结果截取可见前缀，命中段跟着前缀裁剪 ——
   可见的命中词必须仍是高亮色，不能因为整串放不下就退回普通色（旧版布局级省略号即此语义）。 */
void DrawHlText(QPainter& p, const QString& text, const QStringList& kws, const QRectF& rect,
                const QFont& font, const QColor& base, const QColor& hl) {
    if (kws.isEmpty() || text.isEmpty()) {
        DrawEllText(p, text, rect, font, base);
        return;
    }
    const QFontMetricsF fm(font);
    QString shown = text;
    int visible = text.size();
    if (fm.horizontalAdvance(text) > rect.width()) {
        shown = fm.elidedText(text, Qt::ElideRight, rect.width());
        if (shown.isEmpty()) return;
        visible = 0;
        while (visible < shown.size() && visible < text.size()
               && shown.at(visible) == text.at(visible))
            ++visible;
    }
    const QVector<QPair<int, int>> ranges = KeywordRanges(text, kws);
    QVector<QTextLayout::FormatRange> formats;
    for (const auto& r : ranges) {
        const int b = qMin(r.second, visible);
        if (b <= r.first) continue;
        QTextLayout::FormatRange fr;
        fr.start = r.first;
        fr.length = b - r.first;
        fr.format.setForeground(hl);
        formats.append(fr);
    }
    if (formats.isEmpty()) {
        DrawEllText(p, text, rect, font, base);
        return;
    }
    QTextLayout layout(shown, font);
    QTextOption opt;
    opt.setWrapMode(QTextOption::NoWrap);
    layout.setTextOption(opt);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    if (!line.isValid()) {
        layout.endLayout();
        DrawEllText(p, text, rect, font, base);
        return;
    }
    line.setLineWidth(qMax<qreal>(1, rect.width()));
    layout.endLayout();
    p.setFont(font);
    p.setPen(base);
    const qreal baseY = rect.top() + (rect.height() + fm.ascent() - fm.descent()) / 2.0;
    layout.draw(&p, QPointF(rect.left(), baseY - line.ascent()), formats);
}

/* 相对时间文本（现有版 XjsTimeBadge 同义：刚刚/N分钟/N小时/N天/N个月/N年） */
QString TimeBadgeText(qlonglong ms) {
    if (ms <= 0) return QStringLiteral("-");
    const qlonglong now = QDateTime::currentMSecsSinceEpoch();
    const qlonglong diffSec = qMax<qlonglong>(0, (now - ms) / 1000);
    if (diffSec < 0) return QStringLiteral("-");
    if (ms > now + 60000) {
        /* 未来时间：回落完整时间（现有版同口径） */
        return QDateTime::fromMSecsSinceEpoch(ms).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
    }
    if (diffSec < 60) return Tr(QStringLiteral("时间.刚刚"));
    if (diffSec < 3600)
        return Fmt(Tr(QStringLiteral("时间.N分钟")), {QString::number(diffSec / 60)});
    if (diffSec < 86400)
        return Fmt(Tr(QStringLiteral("时间.N小时")), {QString::number(diffSec / 3600)});
    const qlonglong days = diffSec / 86400;
    if (days < 30) return Fmt(Tr(QStringLiteral("时间.N天")), {QString::number(days)});
    const qlonglong months = days / 30;
    if (months < 12) return Fmt(Tr(QStringLiteral("时间.N个月")), {QString::number(months)});
    return Fmt(Tr(QStringLiteral("时间.N年")), {QString::number(months / 12)});
}

/* 时间列：0=相对徽章，1=日期，2=日期和时间（现有版 g_timeStyle 同口径） */
void DrawTimeBadge(QPainter& p, const Skin& s, const QString& text, const QRectF& cell, qlonglong mtime,
                   int timeStyle) {
    const QFont f = App::Get().UiFont(kFontTiny, QFont::Normal);
    const QFontMetricsF fm(f);
    const int style = timeStyle;
    const bool absolute = (style == 1 || style == 2) && mtime > 0;
    if (absolute) {
        const QString shown = QDateTime::fromMSecsSinceEpoch(mtime)
                                  .toString(style == 1 ? QStringLiteral("yyyy-MM-dd")
                                                       : QStringLiteral("yyyy-MM-dd HH:mm"));
        p.setFont(f);
        p.setPen(s.textDim);
        p.drawText(cell.adjusted(0, 0, -4, 0), Qt::AlignLeft | Qt::AlignVCenter,
                   fm.elidedText(shown, Qt::ElideRight, qMax<qreal>(0, cell.width() - 4)));
        return;
    }
    qreal bw = fm.horizontalAdvance(text) + 12;
    const qreal bh = 15;
    const qreal cellW = cell.width();
    if (bw > cellW) bw = cellW;
    const qreal x = cell.left();
    const qreal y = (cell.top() + cell.bottom() + 2) / 2.0 - bh / 2.0;

    qlonglong ageDays = 0;
    if (mtime > 0) {
        ageDays = (QDateTime::currentMSecsSinceEpoch() - mtime) / 1000 / 86400;
        if (ageDays < 0) ageDays = 90;
    }
    qreal alpha = 1.0 - qreal(ageDays) / 90.0;
    if (alpha < 0.4) alpha = 0.4;   /* 下限 0.4：旧文件"9个月/1年"仍要读得清 */
    if (alpha > 1) alpha = 1;
    QColor badge = s.timeBadge;
    badge.setAlphaF(badge.alphaF() * alpha);

    p.setPen(Qt::NoPen);
    p.setBrush(badge);
    p.drawRoundedRect(QRectF(x, y, bw, bh), 8, 8);

    qreal tx = x + (bw - fm.horizontalAdvance(text)) / 2.0;
    if (tx < x + 3) tx = x + 3;
    p.setFont(f);
    p.setPen(s.textDim);
    p.drawText(QRectF(tx, y, x + bw - 4 - tx, bh), Qt::AlignLeft | Qt::AlignVCenter,
               fm.elidedText(text, Qt::ElideRight, qMax<qreal>(0, x + bw - 4 - tx)));
}

/* 列单元格文本（绘制/双击自适应共用一个事实源；参照 XjsColTextOf）。
   RowInfo 只带文件评分/大小/修改时间三类可显示值，未进 RowInfo 的时间/属性列量 "-"。 */
QString ColumnTextForInternal(const ColSpec& col, const RowInfo& rd, Engine& eng) {
    const QString f = col.sortField ? QString::fromUtf8(col.sortField) : QString();
    if (f == QStringLiteral("文件名")) return rd.name;
    if (f == QStringLiteral("统计结果")) return rd.luaStats.isEmpty() ? QStringLiteral("-") : rd.luaStats;
    if (f == QStringLiteral("别名")) return rd.hasAlias ? rd.alias : QStringLiteral("-");
    if (f == QStringLiteral("文件夹")) return rd.folder;
    if (f == QStringLiteral("文件评分"))
        return IsUnratedScore(rd.rating) ? QStringLiteral("-") : QString::number(rd.rating);
    if (f == QStringLiteral("文件大小")) {
        if (rd.isDrive)
            return Fmt(Tr(QStringLiteral("列表.已用百分比")), {QString::number(rd.drivePercent)});
        return eng.FormatSize(rd.size);
    }
    if (f == QStringLiteral("修改时间")) return rd.mtime > 0 ? TimeBadgeText(rd.mtime) : QStringLiteral("-");
    return QStringLiteral("-");
}

/* 聚合树展开标记（现有版 XjsColDrawName 的两笔矢量箭头，不用 ▸/▾ 字形） */
void DrawTreeChevron(QPainter& p, const QColor& color, qreal cx, qreal cy, qreal iconSize, bool open) {
    const qreal hw = iconSize * 0.30;
    const qreal hh = iconSize * 0.22;
    p.save();
    p.setPen(QPen(color, 1.6));
    p.setBrush(Qt::NoBrush);
    if (open) {
        p.drawLine(QPointF(cx - hw, cy - hh * 0.4), QPointF(cx, cy + hh * 0.6));
        p.drawLine(QPointF(cx, cy + hh * 0.6), QPointF(cx + hw, cy - hh * 0.4));
    } else {
        p.drawLine(QPointF(cx - hw * 0.4, cy - hh), QPointF(cx + hw * 0.6, cy));
        p.drawLine(QPointF(cx + hw * 0.6, cy), QPointF(cx - hw * 0.4, cy + hh));
    }
    p.restore();
}

/* 一行（列表/详情/严密档共用）：名称/别名/文件夹/评分/大小/修改时间 六列。
   详情档（54px）名称行在上、第二行 dim 元信息（大小 · 修改时间 · 文件夹）；严密档（28px）字号与列表档一致，
   只收窄行高、圆角与选中条内缩。 */
void DrawRow(QPainter& p, const Layout& L, const Skin& s, const ColumnGeom& g, const RowInfo& rd,
             const QRectF& row, int viewMode, bool listView, int idx, const XjsSearchWindow& w) {
    const qreal iconSize = kIconPx[viewMode];
    const qreal cyMid = (row.top() + row.bottom()) / 2.0;
    const bool dense = viewMode == 0;
    const bool details = viewMode == 2;
    /* 一行只向引擎取一次命中词，名称/别名/文件夹三列共用同一份，避免每列重复解析 JSON。 */
    Engine::MatchSeg 命中;
    bool 命中已取 = false;
    const auto 取命中 = [&]() -> const Engine::MatchSeg& {
        if (!命中已取) {
            if (rd.fileId >= 0) 命中 = w.Eng().MatchKeywords(rd.fileId);
            命中已取 = true;
        }
        return 命中;
    };

    for (int i = 0; i < g.n; ++i) {
        const ColSpec* col = g.cols[i];
        const QRectF cell(g.xs[i], row.top(), g.ws[i], row.height());
        const QString key = col->labelKey;
        const QRectF cr(cell.left() + kCellPadX, cell.top(), cell.width() - kCellPadX * 2, cell.height());

        if (key == QStringLiteral("名称") || key == QStringLiteral("列.名称")) {
            /* 图标贴列左缘；列表档间距 8（现有版 XjsColDrawName）。
               聚合树：组行图标位画 ▸/▾，成员行整块右移一档（12px）。
               目录树：节点行按节点深度缩进、成员行挂在父目录里面一档；平铺聚合树
               depth 恒 0（组行 0 档、成员 12px），与加树前完全一致。 */
            const bool groupRow = rd.treeKind == 1;
            const bool memberRow = rd.treeKind == 2;
            const qreal indentStep = 12.0;
            const qreal rawIndent = memberRow ? indentStep * (rd.treeDepth + 1)
                                 : groupRow ? indentStep * rd.treeDepth
                                            : 0;
            /* 深层目录树的绝对缩进会吃掉整列宽度，名称只剩空白。
               缩进按列宽封顶，至少给名称留 56px，再深也仍能看清文件名。 */
            const qreal nameGap = listView ? kIconGapList : kIconGapDetails;
            const qreal maxIndent = qMax(0.0, cell.width() - kCellPadX * 2
                                           - iconSize - nameGap - 56.0);
            const qreal indent = qMin(rawIndent, maxIndent);
            qreal iconL = cell.left() + indent;
            qreal iconY = details ? cell.top() + 6 : cyMid - iconSize / 2.0;
            if (groupRow) {
                DrawTreeChevron(p, s.textDim, iconL + iconSize / 2.0, cyMid, iconSize, rd.treeOpen);
            } else {
                /* 异步取图：itemIndex = 结果表项号（= 行号），请求档 = 当前视图档像素
                   （现有版 XjsGetRowIcon 的 iconPx 口径，排队期临时图照画不缓存） */
                const QPixmap& ic = CachedIcon(w.Eng(), idx, rd.fileId, kIconPx[viewMode], "row", IconRequestScale(p));
                if (!ic.isNull()) {
                    p.drawPixmap(QRectF(iconL, iconY, iconSize, iconSize), ic,
                                 QRectF(0, 0, ic.width(), ic.height()));
                }
            }
            const qreal nameX = iconL + iconSize + nameGap;
            const qreal nameTop = details ? cell.top() + 6 : cell.top();
            const qreal nameH = details ? 22 : cell.height();
            const QRectF nr(nameX, nameTop, cell.right() - 8 - nameX, nameH);
            const QFont f = App::Get().UiFont(kFontRow, (rd.isDrive || groupRow) ? QFont::DemiBold : QFont::Normal);
            /* 重命名中：输入框替换名称文本，行内旧名不再绘制（否则旧名露出框外成重影，参照 renHide） */
            if (w.RenameTargetIdx() != idx)
                DrawHlText(p, rd.name, 取命中().name, nr, f, s.text, s.hl);
            /* 组行的日期桶：组键后贴一枚"多久之前"徽章（现有版 XjsColDrawName 同口径），
               时间列在最右边，横向不滚动对不上号。放不下就不画，不把组键挤成省略号。 */
            if (rd.fileId < 0 && rd.aggBucket > 0 &&
                rd.aggBucket <= QDateTime::currentMSecsSinceEpoch() + 60000) {
                const QString bt = TimeBadgeText(rd.aggBucket);
                const QFontMetricsF bfm(f);
                const qreal bx = nameX + bfm.horizontalAdvance(rd.name) + 8;
                const qreal bw = bfm.horizontalAdvance(bt) + 12;
                if (bx + bw <= cell.right() - 8) {
                    DrawTimeBadge(p, s, bt,
                                  QRectF(bx, details ? cell.top() + 6 : cell.top(),
                                         cell.right() - 8 - bx, details ? 22 : cell.height()),
                                  rd.aggBucket, w.Cfg().timeStyle);
                }
            }
            if (details) {
                /* 第二行只画文件夹（参照详情档名称列：大小/时间已有独立列）；驱动器行
                   底部留 8px 给容量条，副行抬高让位，避免文字贴条。 */
                const QString meta = rd.folder.isEmpty() ? QStringLiteral("-") : rd.folder;
                const qreal metaTop = cell.top() + 24;
                const qreal metaBottom = cell.bottom() - (rd.isDrive ? 8.0 : 0.0);
                DrawEllText(p, meta, QRectF(nameX, metaTop, cell.right() - 8 - nameX,
                                            qMax<qreal>(10, metaBottom - metaTop)),
                            App::Get().UiFont(kFontTiny, QFont::Normal), s.textFaint);
            }
        } else if (key == QStringLiteral("列.别名")) {
            const int fs = kFontDim;
            if (rd.hasAlias)
                DrawHlText(p, rd.alias, 取命中().alias, cr,
                           App::Get().UiFont(fs, QFont::Normal), s.textDim, s.hl);
            else
                DrawEllText(p, QStringLiteral("-"), cr, App::Get().UiFont(fs, QFont::Normal), s.textFaint);
        } else if (key == QStringLiteral("列.统计结果")) {
            /* Lua 统计/聚合组信息组合串整格显出；无值行与别名/时间缺值同画 "-" */
            DrawEllText(p, rd.luaStats.isEmpty() ? QStringLiteral("-") : rd.luaStats, cr,
                        App::Get().UiFont(kFontDim, QFont::Normal), s.textDim);
        } else if (key == QStringLiteral("列.文件夹")) {
            DrawHlText(p, rd.folder, 取命中().folder, cr,
                       App::Get().UiFont(dense ? kFontDim : kFontTiny, QFont::Normal), s.textFaint, s.hl);
        } else if (key == QStringLiteral("列.评分")) {
            if (IsUnratedScore(rd.rating))
                DrawEllText(p, QStringLiteral("-"), cr,
                            App::Get().UiFont(kFontRow, QFont::Normal), s.textFaint);
            else
                DrawEllText(p, QString::number(rd.rating), cr,
                            App::Get().UiFont(kFontRow, QFont::Normal), s.textDim);
        } else if (key == QStringLiteral("列.大小")) {
            if (rd.isDrive) {
                const QString pct = Fmt(Tr(QStringLiteral("列表.已用百分比")), {QString::number(rd.drivePercent)});
                DrawEllText(p, pct, cr, App::Get().UiFont(kFontRow, QFont::Normal),
                            DriveColor(rd.drivePercent));
            } else {
                /* 聚合组行：格底画占比条（本组合计 / 全组合计，驱动器容量条同款细条，文字画在其上） */
                if (rd.treeKind == 1 && rd.aggShare > 0) {
                    const qreal barH = listView ? 2.0 : 3.0;
                    const qreal barB = cell.bottom() - 4.0;
                    const qreal barT = barB - barH;
                    const qreal barL = cell.left() + 1;
                    const qreal barR = cell.right() - 1;
                    const qreal cap = barH / 2.0;
                    p.setPen(Qt::NoPen);
                    p.setBrush(s.driveTrack);
                    p.drawRoundedRect(QRectF(barL, barT, barR - barL, barH), cap, cap);
                    const qreal fillW = qMax<qreal>((barR - barL) * qMin<qreal>(rd.aggShare, 1.0), barH * 2);
                    p.setBrush(s.accent);
                    p.drawRoundedRect(QRectF(barL, barT, fillW, barH), cap, cap);
                    p.setBrush(Qt::NoBrush);
                }
                /* 大小文本与评分列同档字号/颜色（kFontRow 与 kFontDim 在 96dpi 下相差近 1px，
                   同行为何唯独大小显得小一号）；与其它列一致走整数像素矩形居中，避免基线错位。 */
                const QRectF szr(std::floor(cr.left()), std::floor(cr.top()),
                                 std::floor(cr.width()), std::floor(cr.height()));
                DrawEllText(p, w.Eng().FormatSize(rd.size), szr,
                            App::Get().UiFont(kFontDim, QFont::Normal), s.textDim);
            }
        } else if (key == QStringLiteral("列.修改时间")) {
            if (rd.mtime <= 0)
                DrawEllText(p, QStringLiteral("-"), cr,
                            App::Get().UiFont(dense ? kFontDim : kFontTiny, QFont::Normal), s.textFaint);
            else
                DrawTimeBadge(p, s, TimeBadgeText(rd.mtime), cr, rd.mtime, w.Cfg().timeStyle);
        }
    }
    (void)L;
}

/* 驱动器容量条（参照 XjsDrawDriveBar）：行底细条，左起名称文字、名称列右缘或整行；
   3 层外发光 + 轨道 + 蓝→占用色渐变填充。列表/严密档 2px、详情档 3px，条底统一离行底 4px，
   避免贴近选中行边框被盖住；详情档第二行已让出 8px。 */
void DrawDriveBar(QPainter& p, const Skin& s, const RowInfo& rd, const QRectF& row,
                  qreal barL, qreal barR, int viewMode, bool listView) {
    (void)viewMode;
    if (!rd.isDrive || rd.driveTotal <= 0 || barR - barL <= 4) return;
    const qreal barH = listView ? 2.0 : 3.0;
    const qreal barB = row.bottom() - 4.0;
    const qreal barT = barB - barH;
    const qreal cap = barH / 2.0;
    const QColor fill = DriveColor(rd.drivePercent);
    p.setPen(Qt::NoPen);
    for (int i = 3; i >= 1; --i) {
        QColor glow = fill;
        glow.setAlphaF(0.09f - 0.03f * (i - 1));
        p.setBrush(glow);
        p.drawRoundedRect(QRectF(barL - i, barT - i, (barR - barL) + i * 2, barH + i * 2),
                          cap + i, cap + i);
    }
    p.setBrush(s.driveTrack);
    p.drawRoundedRect(QRectF(barL, barT, barR - barL, barH), cap, cap);
    const qreal pct = qBound<qreal>(0, rd.drivePercent, 100);
    const qreal fillW = qMax<qreal>((barR - barL) * pct / 100.0, barH * 2.0);
    QLinearGradient grad(barL, 0, barL + fillW, 0);
    grad.setColorAt(0.0, QColor(96, 165, 250));
    grad.setColorAt(1.0, fill);
    p.setBrush(grad);
    p.drawRoundedRect(QRectF(barL, barT, fillW, barH), cap, cap);
}

/* 内容搜索：行底通栏命中片段（现有版 XjsDrawSnippetRow 同义）
   - 行号贴带左缘内缩 8，文字左缘与名称列文字对齐；放不下时以关键词为轴心截取并补 …。 */
void DrawSnippetBand(QPainter& p, const Skin& s, const ColumnGeom& g, const RowInfo& rd,
                     const QRectF& row, qreal bandH, int viewMode, bool listView) {
    if (rd.snippetSegs.isEmpty() || bandH <= 0) return;
    const qreal iconSize = kIconPx[viewMode];
    const qreal textX = g.xs[NameVisibleIndex(g)] + iconSize
                        + (listView ? kIconGapList : kIconGapDetails);
    const QRectF band(row.left(), row.bottom() - bandH, row.width(), bandH);
    if (textX >= band.right() - 20) return;

    const QFont f = App::Get().UiFont(kFontTiny, QFont::Normal);
    const QFontMetricsF fm(f);
    const QString lineTxt = rd.snippetLine > 0
                                ? Fmt(Tr(QStringLiteral("片段.行号")), {QString::number(rd.snippetLine)})
                                : QString();
    const qreal lineW = lineTxt.isEmpty() ? 0 : fm.horizontalAdvance(lineTxt) + 10;
    const qreal lineL = band.left() + 8;
    qreal textL = textX;
    bool drawLine = !lineTxt.isEmpty();
    if (drawLine) {
        textL = qMax(textX, lineL + lineW);
        if (band.right() - textL < 40) { drawLine = false; textL = textX; }
    }
    qreal avail = band.right() - textL;

    QString plain;
    int keyA = -1, pos = 0;
    for (const RowInfo::SnippetSeg& seg : rd.snippetSegs) {
        if (seg.key && keyA < 0) keyA = pos;
        pos += seg.text.size();
        plain += seg.text;
    }
    if (plain.isEmpty() || avail <= 0) return;

    QVector<RowInfo::SnippetSeg> segs;
    if (fm.horizontalAdvance(plain) <= avail) {
        segs = rd.snippetSegs;
    } else {
        const int len = plain.size();
        const int keyLen = [&] {
            for (const RowInfo::SnippetSeg& seg : rd.snippetSegs)
                if (seg.key) return int(seg.text.size());
            return 0;
        }();
        const int c = (keyA >= 0) ? keyA + keyLen / 2 : len / 2;
        int lo = 1, hi = qMax(c, len - c), w = 1;
        while (lo <= hi) {
            const int mid = (lo + hi) / 2;
            const int a = qMax(0, c - mid), b = qMin(len, c + mid);
            if (fm.horizontalAdvance(plain.mid(a, b - a)) <= avail) { w = mid; lo = mid + 1; }
            else hi = mid - 1;
        }
        const int a = qMax(0, c - w), b = qMin(len, c + w);
        if (a > 0) segs.push_back({QStringLiteral("…"), false});
        int segStart = 0;
        for (const RowInfo::SnippetSeg& seg : rd.snippetSegs) {
            const int segEnd = segStart + seg.text.size();
            const int ia = qMax(a, segStart), ib = qMin(b, segEnd);
            if (ia < ib) segs.push_back({seg.text.mid(ia - segStart, ib - ia), seg.key});
            segStart = segEnd;
        }
        if (b < len) segs.push_back({QStringLiteral("…"), false});
    }

    p.save();
    p.setClipRect(band);
    p.setFont(f);
    if (drawLine) {
        p.setPen(s.textFaint);
        p.drawText(QRectF(lineL, band.top(), lineW, band.height()),
                   Qt::AlignLeft | Qt::AlignVCenter, lineTxt);
    }
    const qreal baseY = band.top() + (band.height() + fm.ascent() - fm.descent()) / 2.0;
    qreal x = textL;
    for (const RowInfo::SnippetSeg& seg : segs) {
        p.setPen(seg.key ? s.hl : s.snippet);
        p.drawText(QPointF(x, baseY), seg.text);
        x += fm.horizontalAdvance(seg.text);
    }
    p.restore();
}

} // namespace

QString ColumnTextFor(const ColSpec& col, const RowInfo& rd, Engine& eng) {
    return ColumnTextForInternal(col, rd, eng);
}

qreal IconRequestScale(const QPainter& p) {
    const qreal s = p.worldTransform().m11();
    return s > 0.01 ? s : 1.0;
}

/* 滚动中未命中缓存时的通用占位图（按物理像素档缓存）：不再向引擎现取图标 */
QPixmap GenericIconPlaceholder(int reqPx) {
    static QHash<int, QPixmap> cache;
    auto it = cache.constFind(reqPx);
    if (it != cache.constEnd()) return it.value();
    QPixmap pm(reqPx, reqPx);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(140, 152, 172, 44));
    const qreal inset = reqPx * 0.14;
    const qreal rad = reqPx * 0.18;
    p.drawRoundedRect(QRectF(inset, inset, reqPx - inset * 2.0, reqPx - inset * 2.0), rad, rad);
    p.end();
    cache.insert(reqPx, pm);
    return pm;
}

/* 取图（参照 XjsGetRowIcon 同款异步管线）：键 = (fileId, 请求像素)，进程级共享，超限全清。
   排队期（IsIconPending 真）照画但**不进缓存**，真图标就绪后 DRAW_ICON→广播重绘的下一帧
   才落缓存；返回按值（Qt COW 浅拷贝），调用点 const 引用绑定临时量的生命周期延长覆盖
   同语句绘制。tag = "row:<px>"/"grid:<px>"/"preview:<px>"，供异步闸门区分请求来源。
   allowFetch=false（列表滚动中）= 只读缓存，未命中给通用占位图，挡掉滚屏时每帧几十个新行
   同时向引擎要图标（引擎图标线程会被灌爆，UI 侧取图调用随之阻塞成卡顿）。 */
QPixmap CachedIcon(const Engine& eng, int itemIndex, int fileId, int px, const char* tag, qreal scale,
                   bool allowFetch) {
    auto& cache = IconCache();
    /* 请求像素跟随实际绘制倍率（DPR × 页面缩放；Canvas::Begin 已把二者合成到 QPainter）。
       画到被缩放过的逻辑矩形时按物理像素 1:1 铺开，高 DPI / 高页面缩放不再把小图拉糊。 */
    const qreal safeScale = scale > 0.01 ? scale : 1.0;
    const int reqPx = qMax(1, int(px * safeScale + 0.5));
    /* 倍率上限：预览 128px × 页面 2× × DPR 2× = 512px；用 1024 留一档余量，避免 fileId 串键。 */
    const qint64 key = qint64(fileId) * 1024 + reqPx;
    auto it = cache.constFind(key);
    if (it != cache.constEnd()) return it.value();
    if (!allowFetch) return GenericIconPlaceholder(reqPx);
    if (cache.size() > 512 || IconCacheBytes() > qint64(12) * 1024 * 1024) {
        cache.clear();
        IconCacheBytes() = 0;
    }
    bool pending = false;
    const QPixmap pm = QPixmap::fromImage(eng.Icon(itemIndex, fileId, reqPx, tag, &pending));
    if (pending) return pm;
    const qint64 bytes = qint64(pm.width()) * pm.height() * 4;
    auto old = cache.find(key);
    if (old != cache.end()) {
        IconCacheBytes() -= qint64(old->width()) * old->height() * 4;
        old.value() = pm;
    } else {
        cache.insert(key, pm);
    }
    IconCacheBytes() += bytes;
    return pm;
}

QPixmap CachedIconRaw(::xjs_result* result, int itemIndex, int fileId, int reqPx, const char* tag) {
    if (!result || fileId < 0 || reqPx <= 0) return QPixmap();
    auto& cache = IconCache();
    const qint64 key = qint64(fileId) * 1024 + reqPx;
    auto it = cache.constFind(key);
    if (it != cache.constEnd()) return it.value();
    if (cache.size() > 512 || IconCacheBytes() > qint64(12) * 1024 * 1024) {
        cache.clear();
        IconCacheBytes() = 0;
    }
    int len = 0;
    const void* data = ::xjs_result_GetFileIco(result, fileId, itemIndex, reqPx, &len, tag);
    if (!data || len <= 0) return QPixmap();
    const QImage img = QImage::fromData(static_cast<const uchar*>(data), len, "PNG");
    if (img.isNull()) return QPixmap();
    const QPixmap pm = QPixmap::fromImage(img);
    /* 引擎结果缓存是"取一次就移出"的一次性暂存：若不在这里落进程级缓存，下一帧又会拿回默认图。
       但扫描中 (IsIconPending 因正在遍历直接返回假) 与图标仍排队时不能缓存，否则默认图被永久固化；
       真图就绪后引擎广播 DRAW_ICON 重绘，下一帧命中引擎暂存且不再 pending，再写入缓存。 */
    const int fp = ::xjs_result_GetFingerprint(result);
    const bool pending = ::xjs_result_IsIconPending(result, fp, fileId) != FALSE;
    const bool completed = ::xjs_result_IsCompleted(result, fp) != FALSE;
    if (pending || !completed) return pm;
    const qint64 bytes = qint64(pm.width()) * pm.height() * 4;
    auto old = cache.find(key);
    if (old != cache.end()) {
        IconCacheBytes() -= qint64(old->width()) * old->height() * 4;
        old.value() = pm;
    } else {
        cache.insert(key, pm);
    }
    IconCacheBytes() += bytes;
    return pm;
}

/* 释放图标缓存（隐藏到托盘/最小化时调用；下次显示重新按需取图）。 */
void ClearIconCache() {
    IconCache().clear();
    IconCacheBytes() = 0;
}

void RowsRender(QPainter& p, const Layout& L, const Skin& s, const ColumnGeom& g, const RowViewState& st) {
    if (st.count <= 0 || g.n <= 0) return;
    const int viewMode = qBound(0, st.viewMode, 4);
    const qreal bandH = (st.contentSearch && viewMode <= 2) ? kSnippetBandH : 0;
    const qreal rowH = kRowH[viewMode] + bandH;
    const bool listView = L.listView;
    const bool dense = viewMode == 0;
    const qreal rowRad = dense ? kRowRadiusDense : kRowRadius;
    const qreal barIns = dense ? kRowBarInsetDense : kRowBarInset;

    /* 行裁剪区：列表矩形扣除可见纵条/横条带（现有版 XjsRowsClipRect 同源） */
    const QRectF clip = st.win ? st.win->RowClipRect()
                               : QRectF(L.list.left(), L.list.top(), L.list.width(), L.list.height());

    const qreal rowL = qMax(clip.left(), g.xs[0] - kCellPadX);
    const qreal rowR = qMin(clip.right(), g.xs[g.n - 1] + g.ws[g.n - 1] + kCellPadX);

    /* 容量条横向几何每帧算一次（参照 XjsDrawDriveBar 的 driveBarL/R）：跟随名称列 =
       名称文字左缘→名称列右缘；铺满 = 列表左缘→行裁剪右缘（不画进纵条带）。 */
    const int nameVi = NameVisibleIndex(g);
    qreal driveBarL = 0, driveBarR = 0;
    if (st.driveBar == 2) {
        driveBarL = L.list.left();
        driveBarR = clip.right();
    } else if (st.driveBar == 1) {
        driveBarL = g.xs[nameVi] + kIconPx[viewMode] + (listView ? kIconGapList : kIconGapDetails);
        driveBarR = g.xs[nameVi] + g.ws[nameVi];
    }

    /* 选中态查询统一入口：多选走 selected 集，单选回落旧 selIndex。 */
    auto rowSelected = [&](int i) -> bool {
        if (i < 0 || i >= st.count) return false;
        return st.selected ? st.selected->contains(i) : i == st.selIndex;
    };

    p.save();
    p.setClipRect(clip);
    const int first = qMax(0, int(st.scrollTop / rowH));
    const int last = qMin(st.count - 1, int((st.scrollTop + clip.height()) / rowH) + 1);
    if (st.win) st.win->SetVisRange(first, last);   // 最近一帧可见区间（异步图标闸门读）

    /* ① 背景层：选中渐变 / 悬停亮底（底 → 行内容 → 选中描边 → 左侧竖条 → 罩灰）。 */
    for (int idx = first; idx <= last; ++idx) {
        const qreal y = L.list.top() + idx * rowH - st.scrollTop;
        const QRectF row(rowL, y, rowR - rowL, rowH - kRowGap);
        if (rowSelected(idx)) {
            DrawSelectionFill(p, row, rowRad, s.accentSoft);
        } else {
            /* 悬停亮度（停留行满亮，拖尾行按剩余时长衰减 — 现有版 XjsListHoverAlpha 同口径） */
            const qreal ha = st.win->HoverAlpha(idx);
            if (ha > 0) {
                QColor hc = s.rowHover;
                hc.setAlphaF(hc.alphaF() * ha);
                p.setPen(Qt::NoPen);
                p.setBrush(hc);
                p.drawRoundedRect(row, rowRad, rowRad);
            }
        }
    }

    /* ② 行内容：先把图标/文字/时间胶囊/容量条/片段带画完；
       选中描边放到内容之后画，否则窄窗口列被裁时时间胶囊会盖住右侧框线。 */
    for (int idx = first; idx <= last; ++idx) {
        const qreal y = L.list.top() + idx * rowH - st.scrollTop;
        const QRectF row(rowL, y, rowR - rowL, rowH - kRowGap);
        /* 聚合组行用 -(组号+1) 合成 ID：第一组就是 -1，不能当空行跳过
           （参照 XjsRowFileId 的组行 fileId 恒 -1；空行由 RowData 的 valid 判定）。 */
        const RowInfo rd = st.win->RowData(idx);
        if (!rd.valid) continue;
        QRectF cellRow = row;
        cellRow.setBottom(row.bottom() - bandH);
        DrawRow(p, L, s, g, rd, cellRow, viewMode, listView, idx, *st.win);
        DrawSnippetBand(p, s, g, rd, row, bandH, viewMode, listView);
        if (rd.isDrive && st.driveBar > 0)
            DrawDriveBar(p, s, rd, cellRow, driveBarL, driveBarR, viewMode, listView);
        if (st.onRowPaint) st.onRowPaint(p, idx, rd.fileId, row);
    }
    /* ③ 选中描边按连续段合并：相邻选中行各自画圆角描边时，行间 2px 缝里两条 1px 描边
       抗锯齿后叠成 4px 粗线（看起来发粗/重叠）。这里每段连续选中行只画一个外框，
       段内不再画横边；跨视口上下边界的段把框伸出裁剪区，避免在视口首尾冒出假边。
       描边矩形四边各内缩半像素：1px 笔的中线落整像素边界时 AA 会把线摊成两像素各半；
       且末列右缘 = rowR = 裁剪区右缘，右半笔宽被 setClipRect 裁掉，竖线只剩横向一半
       （观感上横线两像素、竖线一像素细很多）。内缩 0.5 后四边各占满 1 像素实色，
       右边也收在裁剪区内，横竖粗细一致。 */
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(s.accent, 1.0));
    for (int idx = first; idx <= last;) {
        if (!rowSelected(idx)) { ++idx; continue; }
        int runEnd = idx;
        while (runEnd + 1 <= last && rowSelected(runEnd + 1)) ++runEnd;
        const bool aboveSel = rowSelected(idx - 1);
        const bool belowSel = rowSelected(runEnd + 1);
        qreal top = L.list.top() + idx * rowH - st.scrollTop;
        qreal bottom = L.list.top() + runEnd * rowH - st.scrollTop + rowH - kRowGap;
        if (aboveSel) top = clip.top() - rowH;
        if (belowSel) bottom = clip.bottom() + rowH;
        const QRectF frame = QRectF(rowL, top, rowR - rowL, bottom - top)
                                 .adjusted(0.5, 0.5, -0.5, -0.5);
        p.drawRoundedRect(frame, rowRad, rowRad);
        idx = runEnd + 1;
    }

    /* ④ 左侧竖条 + 剪切罩灰（画在描边之上：竖条盖住左侧框线，罩灰压暗整个选中行）。 */
    for (int idx = first; idx <= last; ++idx) {
        const qreal y = L.list.top() + idx * rowH - st.scrollTop;
        const QRectF row(rowL, y, rowR - rowL, rowH - kRowGap);
        if (rowSelected(idx)) {
            QLinearGradient bar(row.left(), y + barIns, row.left(), y + rowH - kRowGap - barIns);
            bar.setColorAt(0.0, s.accent);
            bar.setColorAt(1.0, s.accent2);
            p.setPen(Qt::NoPen);
            p.setBrush(bar);
            p.drawRoundedRect(QRectF(row.left(), y + barIns, kRowBarW,
                                     rowH - kRowGap - barIns * 2),
                              kRowBarRadius, kRowBarRadius);
        }
        const RowInfo rd = st.win->RowData(idx);
        if (rd.valid && st.cutRows && st.cutRows->contains(idx))
            DrawCutDim(p, s, row, rowRad);
    }
    p.restore();
}

/* 网格视图（中等 100 / 大图标 140 格宽；无表头；图标居上、名称两行居中） */
void GridRender(QPainter& p, const Layout& L, const Skin& s, const RowViewState& st) {
    const int vm = qBound(3, st.viewMode, 4);
    const qreal itemW = kGridItemW[vm];
    const qreal rowH = kRowH[vm];
    /* 列数唯一事实源 = 窗口类 GridCols（渲染/命中/滚动内容高共用，参照 XjsGridCols） */
    const int cols = st.win->GridCols();
    const int rows = cols > 0 ? (st.count + cols - 1) / cols : 0;
    const QFont fName = App::Get().UiFont(12, QFont::Normal);
    const QFontMetricsF fm(fName);
    const qreal boxH = vm == 4 ? 80 : 56;
    const qreal iconPx = kIconPx[vm];

    p.save();
    QRectF clip = st.win ? st.win->RowClipRect() : L.list;
    if (!st.bandClip.isEmpty()) clip = clip.intersected(st.bandClip);
    if (clip.width() <= 0 || clip.height() <= 0) {
        p.restore();
        return;
    }
    p.setClipRect(clip);
    const qreal top0 = L.list.top() - st.scrollTop;
    /* 可见区间（网格）：首末可见格行 × 列数 → 表项号范围，供异步图标闸门（与列表档同口径） */
    if (st.win && rows > 0) {
        const int firstRow = qMax(0, int(st.scrollTop / rowH) - 1);
        const int lastRow = qMin(rows - 1, int((st.scrollTop + L.list.height()) / rowH) + 1);
        st.win->SetVisRange(qMin(firstRow * cols, st.count - 1),
                            qMin(lastRow * cols + cols - 1, st.count - 1));
    }
    for (int row = 0; row < rows; ++row) {
        const qreal y = top0 + row * rowH;
        if (y + rowH < clip.top()) continue;
        if (y > clip.bottom()) break;
        for (int col = 0; col < cols; ++col) {
            const int idx = row * cols + col;
            if (idx >= st.count) break;
            const qreal x = L.list.left() + 12 + col * itemW;
            const QRectF item(x, y, itemW, rowH);
            if (!L.list.contains(item.center())) {
                if (item.right() < L.list.left() || item.left() > L.list.right()) continue;
            }
            const bool sel = st.selected && st.selected->contains(idx);
            if (sel) {
                p.setPen(QPen(s.accent, 1));
                p.setBrush(s.accentSoft);
                p.drawRoundedRect(item.adjusted(2, 1, -2, -1), 10, 10);
            } else {
                const qreal ha = st.win->HoverAlpha(idx);
                if (ha > 0) {
                    QColor hc = s.rowHover;
                    hc.setAlphaF(hc.alphaF() * ha);
                    p.setPen(Qt::NoPen);
                    p.setBrush(hc);
                    p.drawRoundedRect(item.adjusted(2, 1, -2, -1), 10, 10);
                }
            }
            const RowInfo rd = st.win->RowData(idx);
            if (!rd.valid) continue;
            /* 图标盒 */
            const qreal bx = x + (itemW - boxH) / 2, by = y + 10;
            const QPixmap& ic = CachedIcon(st.win->Eng(), idx, rd.fileId, iconPx, "grid", IconRequestScale(p));
            if (!ic.isNull())
                p.drawPixmap(QRectF(bx + (boxH - iconPx) / 2, by + (boxH - iconPx) / 2, iconPx, iconPx), ic,
                             QRectF(0, 0, ic.width(), ic.height()));
            /* 名称两行（重命名中：跳绘旧名，编辑框替换这一段名称区，参照 GRID 分支 renHide 同口径） */
            const QRectF nameR(x + 6, by + boxH + 6, itemW - 12, rowH - (by + boxH + 6 - y) - 4);
            QStringList lines;
            if (!st.win || st.win->RenameTargetIdx() != idx)
                lines = WrapTwo(rd.name, fm, nameR.width());
            p.setFont(fName);
            /* 参照 XjsDrawGridName：名称恒 text-dim，不随选中/悬停换 text 色 */
            p.setPen(s.textDim);
            if (lines.size() == 1) {
                p.drawText(nameR, Qt::AlignHCenter | Qt::AlignVCenter, lines.first());
            } else if (lines.size() >= 2) {
                const qreal half = nameR.height() / 2;
                p.drawText(QRectF(nameR.left(), nameR.top(), nameR.width(), half),
                           Qt::AlignHCenter | Qt::AlignVCenter, lines.at(0));
                p.drawText(QRectF(nameR.left(), nameR.top() + half, nameR.width(), half),
                           Qt::AlignHCenter | Qt::AlignVCenter, lines.at(1));
            }
            if (st.cutRows && st.cutRows->contains(idx))
                DrawCutDim(p, s, item.adjusted(2, 1, -2, -1), 10);
        }
    }
    p.restore();
}

/* 滚动条尾段：纵/横 thumb 均由窗口类几何产出（渲染/命中/拖拽同源）。
   颜色口径同现有版 XjsRenderListTail：拖拽或悬停 → textFaint，否则 borderStrong。
   参照只画 thumb、不画轨带（XjsRenderListTail 亦无轨道填充）——常驻灰带会让
   8px thumb 在 11px 带里看着偏心，并在右下角与横条叠成双层灰块。 */
void ScrollbarsRender(QPainter& p, const XjsSearchWindow& w) {
    const Skin& s = w.SkinColors();
    p.setPen(Qt::NoPen);

    XjsSearchWindow::ScrollGeom vg;
    if (w.VScrollGeom(&vg)) {
        p.setBrush((w.VScrollDragging() || w.ScrollbarHover() == 1) ? s.textFaint : s.borderStrong);
        p.drawRoundedRect(vg.thumb, 4, 4);
    }

    XjsSearchWindow::ScrollGeom hg;
    if (w.HScrollGeom(&hg)) {
        p.setBrush((w.HScrollDragging() || w.ScrollbarHover() == 2) ? s.textFaint : s.borderStrong);
        p.drawRoundedRect(hg.thumb, 4, 4);
    }

    /* 框选橡皮筋（正式版 .marquee：1px accent 描边 + 淡底 + 2px 圆角；填充比 accent-soft
       加深一档）。显示矩形夹回行裁剪区（内容坐标未裁剪，向上拖出会侵入表头/滚动条带） */
    if (w.MarqueeMoved()) {
        QRectF mr = w.MarqueeRect();
        const QRectF rowsClip = w.RowClipRect();
        mr = mr.intersected(rowsClip);
        if (mr.width() > 0 && mr.height() > 0) {
            QColor fill = s.accentSoft;
            fill.setAlphaF(qBound<qreal>(0.30, fill.alphaF() * 2.0, 0.55));
            p.setPen(Qt::NoPen);
            p.setBrush(fill);
            p.drawRoundedRect(mr, 2, 2);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(s.accent, 1.0));
            p.drawRoundedRect(mr, 2, 2);
        }
    }
}

} // namespace xjs

