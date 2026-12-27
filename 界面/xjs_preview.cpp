#include "xjs_chrome.h"

#include <QDateTime>
#include <QFontMetricsF>
#include <QPainter>
#include <cmath>

#include "xjs_app.h"
#include "xjs_dims.h"
#include "xjs_i18n.h"
#include "xjs_path.h"
#include "xjs_preview_panel.h"
#include "xjs_search_window.h"

namespace xjs {
namespace {

using namespace dims;

QString TimeText(qlonglong ms) {
    if (ms <= 0) return QStringLiteral("-");
    return QDateTime::fromMSecsSinceEpoch(ms).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

QString DurationText(double seconds) {
    if (seconds <= 0) return {};
    const int total = qRound(seconds);
    const int h = total / 3600;
    const int m = (total % 3600) / 60;
    const int s = total % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QLatin1Char('0'))
                                        .arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m).arg(s, 2, 10, QLatin1Char('0'));
}

/* 驱动器占用色：三档语义色（正常=蓝 / ≥80% 琥珀 / ≥90% 红），与列表行同口径 */
QColor DriveColor(int percent) {
    const int pc = qBound(0, percent, 100);
    if (pc >= 90) return QColor(239, 68, 68);
    if (pc >= 80) return QColor(245, 158, 11);
    return QColor(96, 165, 250);
}

/* 面板标题按钮的三种字形（锁 / 宽窄 / ✕；现有版 XjsPanelHeaderBtn） */
void HeaderGlyph(QPainter& p, const QRectF& r, int kind, const QColor& col, bool active,
                 bool hover, const Skin& s) {
    if (active || hover) {
        p.setPen(Qt::NoPen);
        p.setBrush(s.rowHover);
        p.drawRoundedRect(r, 6, 6);
    }
    const qreal cx = (r.left() + r.right()) / 2, cy = (r.top() + r.bottom()) / 2;
    p.setPen(QPen(col, 1.2));
    p.setBrush(Qt::NoBrush);
    if (kind == 0) {            /* 锁：矩形锁体 + 弧顶 */
        p.drawRect(QRectF(cx - 4, cy - 1, 8, 6));
        p.drawArc(QRectF(cx - 2.8, cy - 4.5, 5.6, 5.6), 0 * 16, 180 * 16);
    } else if (kind == 1) {     /* 宽窄：方框（现有版为矩形；激活 = 已到上限） */
        p.drawRect(QRectF(cx - 4.5, cy - 4.5, 9, 9));
    } else {                    /* ✕ */
        p.drawLine(QPointF(cx - 4, cy - 4), QPointF(cx + 4, cy + 4));
        p.drawLine(QPointF(cx + 4, cy - 4), QPointF(cx - 4, cy + 4));
    }
}

/* 描边药丸按钮（现有版 XjsPanelButton：panel2 底 + border 描边 + 居中文字 + 可选图标） */
void PanelButton(QPainter& p, const QRectF& r, const QString& text, int iconKind, bool hover,
                 const Skin& s) {
    p.setPen(QPen(hover ? s.accent : s.border, 1.0));
    p.setBrush(hover ? s.rowHover : s.panel2);
    p.drawRoundedRect(r, 8, 8);
    const QFont f = App::Get().UiFont(kFontMenu, QFont::Normal);
    const qreal tw = MeasureText(text, kFontMenu);
    const qreal cx = (r.left() + r.right()) / 2, cy = (r.top() + r.bottom()) / 2;
    const qreal tx = cx - tw / 2 - 10;
    p.setPen(hover ? s.text : s.textDim);
    p.setBrush(Qt::NoBrush);
    if (iconKind == 0) {        /* 定位：十字准星 */
        const qreal ix = tx + 6;
        p.drawEllipse(QPointF(ix, cy), 4.5, 4.5);
        p.drawLine(QPointF(ix, cy - 6.5), QPointF(ix, cy - 3.5));
        p.drawLine(QPointF(ix, cy + 3.5), QPointF(ix, cy + 6.5));
        p.drawLine(QPointF(ix - 6.5, cy), QPointF(ix - 3.5, cy));
        p.drawLine(QPointF(ix + 3.5, cy), QPointF(ix + 6.5, cy));
    } else if (iconKind == 1) { /* 打开：→ */
        const qreal ix = tx + 6;
        p.drawLine(QPointF(ix - 4.5, cy), QPointF(ix + 4, cy));
        p.drawLine(QPointF(ix + 1, cy - 3), QPointF(ix + 4.5, cy));
        p.drawLine(QPointF(ix + 1, cy + 3), QPointF(ix + 4.5, cy));
    }
    DrawEllText(p, text, QRectF(tx + 14, r.top(), r.right() - (tx + 14), r.height()), f,
                hover ? s.text : s.text, Qt::AlignLeft | Qt::AlignVCenter);
}

void InfoRow(QPainter& p, qreal y, const QString& label, const QString& value,
             qreal px, qreal bodyRight, const Skin& s) {
    const qreal h = 24;
    DrawEllText(p, label, QRectF(px, y, 70, h), App::Get().UiFont(kFontTiny, QFont::Normal), s.textFaint);
    DrawEllText(p, value, QRectF(px + 76, y, bodyRight - 16 - (px + 76), h),
                App::Get().UiFont(kFontDim, QFont::Normal), s.textDim);
}

/* 图片工具条文本小按钮（灯箱用；面板内仅画图片本身） */
void PvTextBtn(QPainter& p, const QRectF& r, const QString& text, bool hover, const Skin& s) {
    p.setPen(QPen(hover ? s.accent : s.border, 1.0));
    p.setBrush(hover ? s.rowHover : s.panel2);
    p.drawRoundedRect(r, 5, 5);
    DrawEllText(p, text, r, App::Get().UiFont(kFontTiny, QFont::Normal),
                hover ? s.text : s.textDim, Qt::AlignHCenter);
}

} // namespace

/* 预览面板的装载/插件接管已迁到 xjs_preview_panel.cpp + 应用/xjs_preview_service.cpp；
   本文件只保留绘制与分组图表。 */

/* ==================== 分组图表（现有版 XjsPreviewAggChartRender 同义） ==================== */
const QColor kAggColor[12] = {
    QColor(79,115,237), QColor(33,176,219), QColor(33,184,140), QColor(245,158,26),
    QColor(230,71,71), QColor(140,148,163), QColor(158,89,222), QColor(219,89,184),
    QColor(140,166,71), QColor(140,97,61), QColor(56,140,199), QColor(51,115,89)
};

struct AggSlice { int group = -1; qlonglong val = 0; QString name; };
struct AggSlices { QVector<AggSlice> s; qlonglong total = 0; bool rest = false; int metric = -1; };

int AggMetricCurrent(const XjsSearchWindow& w, const Engine& eng) {
    const int want = w.AggChartMetric();
    if (want >= 0 && want < eng.AggChartMetricCount() && eng.AggChartAt(want).ok) return want;
    for (int i = 0; i < eng.AggChartMetricCount(); ++i)
        if (eng.AggChartAt(i).ok) return i;
    return -1;
}

AggSlices BuildAggSlices(const XjsSearchWindow& w, const Engine& eng, int metric, int maxSlices) {
    AggSlices out;
    out.metric = metric;
    if (metric < 0 || metric >= eng.AggChartMetricCount()) return out;
    const Engine::AggChartMetric& cm = eng.AggChartAt(metric);
    if (!cm.ok || cm.total <= 0 || cm.top.isEmpty()) return out;
    if (maxSlices > 12) maxSlices = 12;
    if (maxSlices < 2) return out;
    const int topN = cm.top.size();
    const bool withOther = w.AggChartIncludeOther() && eng.SqlGroupCount() > topN;
    int head = qMin(topN, maxSlices - (withOther ? 1 : 0));
    if (head < 1) head = 1;
    qlonglong headSum = 0;
    for (int i = 0; i < head; ++i) {
        const Engine::AggChartItem& it = cm.top[i];
        out.s.push_back({it.group, it.value, it.name});
        headSum += it.value;
    }
    out.total = cm.total;
    out.rest = eng.SqlGroupCount() > head;
    if (withOther && out.rest) out.s.push_back({-1, cm.total - headSum, QString()});
    else if (!withOther) out.total = headSum;   /* 未列出的组不参与这张图 */
    return out;
}

/* 图表口径小钮：选中 = accent 软底 + accent 字 */
void AggTabDraw(QPainter& p, const QRectF& r, const QString& text, bool active, const Skin& s) {
    p.setPen(Qt::NoPen);
    p.setBrush(active ? s.accentSoft : s.panel2);
    p.drawRoundedRect(r, r.height() / 2.0, r.height() / 2.0);
    p.setPen(active ? s.accent : s.textDim);
    p.setFont(App::Get().UiFont(kFontTiny, QFont::Normal));
    p.drawText(r, Qt::AlignHCenter | Qt::AlignVCenter, text);
}

/* 饼图 + 图例：不跟皮肤色的十二色固定表，靠色相区分组 */
void AggPieDraw(QPainter& p, const AggSlices& sl, qreal cx, qreal cy, qreal rr,
                const Skin& s, const XjsSearchWindow& w) {
    if (sl.total <= 0 || rr <= 0) return;
    const double pi = 3.14159265358979323846;
    double acc = 0.0;   /* 自 12 点顺时针转过的弧度（绘制/命中/标签共用这一套） */
    for (int i = 0; i < sl.s.size() && i < 12; ++i) {
        const double span = double(sl.s[i].val) / double(sl.total) * 2 * pi;
        if (span <= 0.0001) { acc += span; continue; }
        const int g = sl.s[i].group;
        const bool opened = w.AggGroupExpanded(g);
        const bool hover = (g >= 0 && g == w.AggChartHoverGroup());
        const double mid = acc + span / 2 - pi / 2;   /* 屏幕坐标（+x 向右、+y 向下） */
        const qreal pop = rr * 0.085 * (hover ? 1.0 : 0.0);
        const qreal ox = std::cos(mid) * pop, oy = std::sin(mid) * pop;
        const qreal r = rr * (hover ? 1.015 : 1.0);
        const QRectF pie(cx + ox - r, cy + oy - r, r * 2, r * 2);
        const int qa = int(std::round((90.0 - acc * 180.0 / pi) * 16));
        const int qs = int(std::round(-(span * 180.0 / pi) * 16));
        /* 展开/悬停：先铺一层外扩白扇形，再让彩色片盖上去，外缘留一圈 */
        if (opened || hover) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(255, 255, 255, opened ? 235 : 204));
            p.drawPie(pie.adjusted(-2, -2, 2, 2), qa, qs);
        }
        p.setPen(Qt::NoPen);
        p.setBrush(kAggColor[i % 12]);
        p.drawPie(pie, qa, qs);
        if (hover) {
            p.setBrush(QColor(255, 255, 255, 51));
            p.drawPie(pie, qa, qs);
        }
        if (span / (2 * pi) >= 0.06) {
            const double tm = acc + span / 2 - pi / 2;
            const qreal tx = cx + ox + std::cos(tm) * r * 0.62;
            const qreal ty = cy + oy + std::sin(tm) * r * 0.62;
            p.setPen(Qt::white);
            p.setFont(App::Get().UiFont(kFontTiny, QFont::Normal));
            const QString pc = QString::number(int(span / (2 * pi) * 100 + 0.5)) + QLatin1Char('%');
            p.drawText(QRectF(tx - 24, ty - 7, 48, 14), Qt::AlignHCenter | Qt::AlignVCenter, pc);
        }
        acc += span;
    }
    /* 分隔线：从圆心到每片起点（跟随该片弹出） */
    p.setPen(QPen(s.panel, 1));
    acc = 0.0;
    for (int i = 0; i < sl.s.size() && i < 12; ++i) {
        const double span = double(sl.s[i].val) / double(sl.total) * 2 * pi;
        const double mid = acc + span / 2 - pi / 2;
        const bool hover = (sl.s[i].group >= 0 && sl.s[i].group == w.AggChartHoverGroup());
        const qreal pop = rr * 0.085 * (hover ? 1.0 : 0.0);
        const qreal ox = std::cos(mid) * pop, oy = std::sin(mid) * pop;
        const qreal r = rr * (hover ? 1.015 : 1.0);
        const double a = acc - pi / 2;
        p.drawLine(QPointF(cx + ox, cy + oy),
                   QPointF(cx + ox + std::cos(a) * r, cy + oy + std::sin(a) * r));
        acc += span;
    }
}

/* 命中：饼图按角度拾取（与绘制同一份切片清单）；图例行命中组号 */
int AggPieGroupAt(const AggSlices& sl, qreal cx, qreal cy, qreal rr, const QPointF& pt) {
    if (sl.total <= 0 || rr <= 0 || sl.s.isEmpty()) return -1;
    const double dx = pt.x() - cx, dy = pt.y() - cy;
    if (dx * dx + dy * dy > rr * rr) return -1;
    const double pi = 3.14159265358979323846;
    double ang = std::atan2(-dy, dx) * 180.0 / pi;
    if (ang < 0) ang += 360.0;
    /* 起点 90°，顺时针；跨 0° 的片把角度折回 [0,360) 再判 */
    double acc = 0.0;   /* 自 12 点顺时针 */
    for (int i = 0; i < sl.s.size() && i < 12; ++i) {
        const double span = double(sl.s[i].val) / double(sl.total) * 360.0;
        const double startQt = std::fmod(90.0 - acc + 360.0, 360.0);
        const double delta = std::fmod(startQt - ang + 360.0, 360.0);
        if (delta <= span + 1e-9) return sl.s[i].group;
        acc += span;
    }
    return -1;
}

int XjsSearchWindow::AggChartLegendGroupAt(const QPointF& pt) const {
    return m_aggPreview.LegendGroupAt(pt);
}

int XjsSearchWindow::AggChartTabAt(const QPointF& pt) const {
    return m_aggPreview.TabAt(pt);
}

int XjsSearchWindow::AggChartPieGroupAt(const QPointF& pt) const {
    const QRectF pie = m_aggPreview.Pie();
    if (pie.isEmpty()) return -1;
    const Engine& eng = Eng();
    const int metric = AggMetricCurrent(*this, eng);
    if (metric < 0) return -1;
    const AggSlices sl = BuildAggSlices(*this, eng, metric, m_aggPreview.RowsCap());
    const QRectF r = pie;
    return AggPieGroupAt(sl, r.center().x(), r.center().y(), r.width() / 2.0, pt);
}

void PreviewPanelView::Render(QPainter& p, const Layout& L, const Skin& s, XjsSearchWindow& w) {
    w.SetPluginPreviewPainted(false);
    if (!L.previewVisible) return;
    const QRectF pv = L.preview;
    const QRectF body(pv.left() + kPreviewResizerW, pv.top(), pv.width() - kPreviewResizerW, pv.height());

    /* 预览面板紧贴列表右缘：常态只画 1px 分隔线（与左侧栏/列表的 1px 竖线一致，不再露出 3px 粗带空槽）；
       悬停/拖动分隔条时整条 3px 热区亮 accent，保留“这里能拖”的反馈。 */
    p.fillRect(pv, s.panel);
    const bool rsActive = w.PreviewDragging() || w.PreviewResizerHover();
    p.fillRect(QRectF(pv.left(), pv.top(), rsActive ? kPreviewResizerW : 1, pv.height()),
               rsActive ? s.accent : s.border);

    /* SDK v4：插件接管面板时整块 body（含头部带）由插件位图决定，宿主不画内置
       标题/关闭钮/宽窄/锁定；位图未到的那一帧保持面板底色。 */
    if (w.PluginPanelActive()) {
        const QImage& img = w.PluginPanelImage();
        if (!img.isNull()) p.drawImage(body, img);
        return;
    }

    /* 内容左右统一 16px 安全边：头/轨道/信息行/卡片/底部按钮共用同一条右缘，
       否则三张容量卡与按钮会顶到窗口右边被裁圆角（左 14 / 右 0 的视觉错位）。 */
    const qreal px = body.left() + 16;
    const qreal pw = body.right() - 16 - px;

    const PreviewData& d = m_data;
    const bool multi = (w.SelCount() > 1);
    Engine& eng = w.Eng();
    const bool aggChart = eng.SqlAggregate() && eng.SqlGroupCount() > 0 && !d.hasFile && !multi;
    /* 头部标题：多选时不跟选中集合走（参照 g_previewFileId 已复位 → 仍是「预览」）；
       多选汇总卡自己的标题画在面板体里，避免同一句在头部和卡头各出现一遍 */
    const QString title = (d.hasFile && !multi)
                              ? d.rd.name
                              : (aggChart ? Tr(QStringLiteral("预览.分组统计"))
                                          : Tr(QStringLiteral("通用词.预览")));

    /* ---- 头部：小图标 + 标题 + 锁/宽窄/关闭 ---- */
    const qreal ty = pv.top() + 8;
    if (d.hasFile && !multi) {
        const QPixmap ic = CachedIcon(w.Eng(), qMax(0, w.SelectedIndex()), d.rd.fileId, 44, "preview", IconRequestScale(p));
        if (!ic.isNull())
            p.drawPixmap(QRectF(px, ty, kPreviewIconHead, kPreviewIconHead), ic, QRectF(0, 0, ic.width(), ic.height()));
    }
    DrawEllText(p, title, QRectF(px + (d.hasFile && !multi ? 28 : 0), ty, body.right() - 100 - px, 24),
                App::Get().UiFont(kFontCardVal, QFont::DemiBold), s.text);
    HeaderGlyph(p, QRectF(body.right() - 96, ty, 24, 24), 0, w.PreviewLocked() ? s.accent : s.textDim,
                w.PreviewLocked(), w.PreviewHover() == 3, s);
    HeaderGlyph(p, QRectF(body.right() - 68, ty, 24, 24), 1,
                w.PreviewWidth() >= PreviewWidthMaxDip(int(L.w)) ? s.accent : s.textDim,
                w.PreviewWidth() >= PreviewWidthMaxDip(int(L.w)), w.PreviewHover() == 2, s);
    HeaderGlyph(p, QRectF(body.right() - 40, ty, 24, 24), 2, s.textDim, false, w.PreviewHover() == 1, s);
    p.fillRect(QRectF(body.left(), pv.top() + kPreviewHeadH, body.width(), 1), s.border);

    /* list.paint scope=3 (XJS_PAINT_SCOPE_PREVIEW): 预览面板内容区 = 标题栏下方 body。
       有插件画了内容 (返回非 0) 即整块接管 body, 不再画内置预览; 全返回 0 保持原生预览。
       标题栏/关闭钮/宽窄钮仍由宿主绘制, 面板头始终可见。 */
    const bool previewPainted =
        w.PaintPluginScope(p, 3, QRectF(body.left(), pv.top() + kPreviewHeadH, body.width(),
                                        pv.height() - kPreviewHeadH)) > 0;
    w.SetPluginPreviewPainted(previewPainted);
    if (previewPainted) return;

    /* ---- 分组图表（无单文件可预览时；现有版 XjsPreviewAggChartRender） ---- */
    if (aggChart) {
        w.AggChartBeginHits();
        w.AggChartSetArea(QRectF(body.left(), pv.top() + kPreviewHeadH, body.width(),
                                 L.statusbar.top() - pv.top() - kPreviewHeadH));
        const int metric = AggMetricCurrent(w, eng);
        const qreal ax = body.left() + 16;
        const qreal ar = body.right() - 16;
        qreal cy = pv.top() + kPreviewHeadH + 10;
        if (ar - ax < 80) return;

        QString head = Fmt(Tr(QStringLiteral("预览.共N组")), {QString::number(eng.SqlGroupCount())});
        if (w.AggExpandedCount() > 0) {
            head += QStringLiteral(" · ");
            head += Fmt(Tr(QStringLiteral("预览.已展开N组")), {QString::number(w.AggExpandedCount())});
        }
        DrawEllText(p, head, QRectF(ax, cy, ar - ax, 18),
                    App::Get().UiFont(kFontTiny, QFont::Normal), s.textFaint);
        cy += 24;

        /* 口径小钮（只摆这一轮算得出的；放不下换行） */
        const qreal tabH = 20;
        const QString tabKeys[4] = {QStringLiteral("预览.按文件数"), QStringLiteral("预览.按目录数"),
                                    QStringLiteral("预览.按空间"), QStringLiteral("预览.按空文件")};
        qreal tx = ax;
        for (int i = 0; i < eng.AggChartMetricCount(); ++i) {
            if (!eng.AggChartAt(i).ok) continue;
            const QString text = Tr(tabKeys[qBound(0, eng.AggChartAt(i).id, 3)]);
            const qreal tw = QFontMetricsF(App::Get().UiFont(kFontTiny, QFont::Normal)).horizontalAdvance(text) + 16;
            if (tx + tw > ar && tx > ax) { tx = ax; cy += tabH + 6; }
            const QRectF rc(tx, cy, tw, tabH);
            AggTabDraw(p, rc, text, i == metric, s);
            w.AggChartAddTab(rc, i);
            tx += tw + 6;
        }
        /* 「包含其他」勾选框（默认不勾；与口径钮同一行流式排） */
        if (metric >= 0) {
            const qreal boxS = 12;
            const QString tOther = Tr(QStringLiteral("预览.包含其他"));
            const qreal wOther = boxS + 5 +
                QFontMetricsF(App::Get().UiFont(kFontTiny, QFont::Normal)).horizontalAdvance(tOther) + 4;
            if (tx + wOther > ar && tx > ax) { tx = ax; cy += tabH + 6; }
            const QRectF cb(tx, cy + (tabH - boxS) / 2, boxS, boxS);
            p.setPen(Qt::NoPen);
            p.setBrush(s.border);
            p.drawRoundedRect(cb, 2, 2);
            p.setBrush(w.AggChartIncludeOther() ? s.accent : s.panel2);
            p.drawRoundedRect(cb.adjusted(1.2, 1.2, -1.2, -1.2), 2, 2);
            p.setPen(s.textDim);
            p.setFont(App::Get().UiFont(kFontTiny, QFont::Normal));
            p.drawText(QRectF(tx + boxS + 5, cy, wOther, tabH), Qt::AlignLeft | Qt::AlignVCenter, tOther);
            w.AggChartSetOtherBox(QRectF(tx, cy, wOther, tabH));
        }
        cy += tabH + 12;
        if (metric < 0) {
            DrawEllText(p, Tr(QStringLiteral("预览.分组统计无数据")),
                        QRectF(ax, cy, ar - ax, 40), App::Get().UiFont(kFontChip, QFont::Normal), s.textFaint);
            return;
        }

        const qreal innerW = ar - ax;
        const qreal bottom = L.statusbar.top() - 14;
        /* 底部固定信息条预留（悬停信息只画在带里，不压饼/图例） */
        const qreal tipH = 26;
        const bool tipRoom = (bottom - tipH - 8 - cy >= 96);
        const qreal contentBottom = tipRoom ? bottom - tipH - 8 : bottom;
        const qreal rowH = 20;
        const bool side = innerW >= 360;
        qreal pieCx, pieCy, pieR, legX, legY, legW;
        int rowsCap;
        if (side) {
            const qreal pieW = innerW * 0.5;
            const qreal availH = contentBottom - cy;
            pieR = qMin(pieW, availH) * 0.44;
            pieCx = ax + pieW * 0.5;
            pieCy = cy + qMin(availH, pieW) * 0.5;
            legX = ax + pieW + 6;
            legW = ar - legX;
            legY = cy;
            rowsCap = int(availH / rowH);
        } else {
            const qreal pieBoxH = qMin((contentBottom - cy) * 0.56, innerW * 0.86);
            pieR = pieBoxH * 0.46;
            pieCx = (ax + ar) * 0.5;
            pieCy = cy + pieBoxH * 0.5;
            legX = ax;
            legW = innerW;
            legY = cy + pieBoxH + 2;
            rowsCap = int((contentBottom - legY) / rowH);
        }
        rowsCap = qBound(2, rowsCap, 11);
        const AggSlices sl = BuildAggSlices(w, eng, metric, rowsCap);
        w.AggChartSetPie(QRectF(pieCx - pieR, pieCy - pieR, pieR * 2, pieR * 2), rowsCap);
        if (sl.s.isEmpty() || sl.total <= 0) {
            DrawEllText(p, Tr(QStringLiteral("预览.分组统计无数据")),
                        QRectF(ax, cy, ar - ax, 40), App::Get().UiFont(kFontChip, QFont::Normal), s.textFaint);
            return;
        }
        AggPieDraw(p, sl, pieCx, pieCy, pieR, s, w);

        const qreal swatch = 9;
        qreal y = legY;
        int drawnRows = 0;
        for (int i = 0; i < sl.s.size(); ++i, y += rowH) {
            if (y + rowH > contentBottom + 2) break;
            ++drawnRows;
            const int g = sl.s[i].group;
            const bool opened = w.AggGroupExpanded(g);
            const bool hover = (g >= 0 && g == w.AggChartHoverGroup());
            if (hover || opened) {
                p.setPen(Qt::NoPen);
                QColor hc = s.rowHover;
                hc.setAlpha(hover ? 216 : 56);
                p.setBrush(hc);
                p.drawRoundedRect(QRectF(legX - 10, y, legW + 10, rowH), 4, 4);
            }
            if (opened) {
                p.setPen(Qt::NoPen);
                p.setBrush(s.accent);
                p.drawRoundedRect(QRectF(legX - 8, y + 4, 3, rowH - 8), 1.5, 1.5);
            }
            p.setPen(Qt::NoPen);
            p.setBrush(kAggColor[i % 12]);
            p.drawRoundedRect(QRectF(legX, y + (rowH - swatch) / 2, swatch, swatch), 2, 2);
            const QString name = g >= 0 ? sl.s[i].name : Tr(QStringLiteral("预览.其他"));
            const QString vt = (metric == 2) ? eng.FormatSize(sl.s[i].val) : QString::number(sl.s[i].val);
            p.setFont(App::Get().UiFont(kFontTiny, QFont::Normal));
            const qreal vw = QFontMetricsF(p.font()).horizontalAdvance(vt);
            p.setPen(s.textDim);
            p.drawText(QRectF(legX + legW - vw, y, vw, rowH), Qt::AlignRight | Qt::AlignVCenter, vt);
            const qreal nameL = legX + swatch + 6;
            const qreal nameR = qMax<qreal>(nameL + 8, legX + legW - vw - 8);
            p.setPen(g >= 0 ? s.text : s.textFaint);
            p.drawText(QRectF(nameL, y, nameR - nameL, rowH), Qt::AlignLeft | Qt::AlignVCenter,
                       QFontMetricsF(p.font()).elidedText(name, Qt::ElideRight, nameR - nameL));
            w.AggChartAddLegend(QRectF(legX - 10, y, legW + 10, rowH), g);
        }
        (void)drawnRows;
        /* 悬停信息条：鼠标落在图例/饼上时只在这条带里写「组名 · 值 · 占比」 */
        if (tipRoom) {
            const int hg = w.AggChartHoverGroup();
            if (hg >= 0) {
                for (const AggSlice& a : sl.s) {
                    if (a.group != hg) continue;
                    const QString nm = a.name;
                    const QString vt = (metric == 2) ? eng.FormatSize(a.val) : QString::number(a.val);
                    const QString pct = QString::number(sl.total > 0 ? double(a.val) / double(sl.total) * 100 : 0.0, 'f', 1) + QLatin1Char('%');
                    p.setPen(s.textDim);
                    p.setFont(App::Get().UiFont(kFontTiny, QFont::Normal));
                    p.drawText(QRectF(ax, bottom - tipH, ar - ax, tipH),
                               Qt::AlignLeft | Qt::AlignVCenter,
                               QStringLiteral("%1  ·  %2  ·  %3").arg(nm, vt, pct));
                    break;
                }
            }
        }
        return;
    }

    /* ---- 多选汇总卡（选中 >1 一律只画汇总；数字走 SelStatsNow，>10,000 不逐项扫） ---- */
    if (multi) {
        const qreal cy = pv.top() + kPreviewHeadH + 34;
        int n = 0, nDir = 0, nFile = 0;
        qint64 bytes = 0;
        w.SelStatsNow(&n, &bytes, &nFile, &nDir);
        const bool sizeOn = w.Eng().SizeFieldEnabled();
        const QString head = Fmt(Tr(QStringLiteral("预览.已选中N个项目")), {NumText(n)});
        /* 参照 XjsPreviewMultiSelCard: 标题 13px DemiBold 居中，下面三行 g_tfChip 12px 居中 */
        DrawEllText(p, head, QRectF(body.left(), cy, body.width(), 26),
                    App::Get().UiFont(kFontCardVal, QFont::DemiBold), s.text, Qt::AlignHCenter);
        qreal y = cy + 36;
        if (n <= 10000) {
            DrawEllText(p, Fmt(Tr(QStringLiteral("预览.分类计数")), {NumText(nDir), NumText(nFile)}),
                        QRectF(body.left() + 12, y, body.width() - 24, 22),
                        App::Get().UiFont(kFontChip, QFont::Normal), s.textFaint, Qt::AlignHCenter);
            y += 30;
        }
        if (n <= 10000 && nFile > 0 && sizeOn) {
            DrawEllText(p, w.Eng().FormatSize(bytes), QRectF(body.left() + 12, y, body.width() - 24, 22),
                        App::Get().UiFont(kFontChip, QFont::Normal), s.text, Qt::AlignHCenter);
            y += 30;
        } else if (!sizeOn) {
            DrawEllText(p, Tr(QStringLiteral("预览.未索引文件大小")),
                        QRectF(body.left() + 12, y, body.width() - 24, 40),
                        App::Get().UiFont(kFontChip, QFont::Normal), s.textFaint, Qt::AlignHCenter);
            y += 48;
        }
        y += 10;
        DrawEllText(p, Tr(QStringLiteral("预览.选择单个文件")),
                    QRectF(body.left() + 12, y, body.width() - 24, 22),
                    App::Get().UiFont(kFontChip, QFont::Normal), s.textFaint, Qt::AlignHCenter);
        return;
    }

    const qreal cy = pv.top() + kPreviewHeadH + 14;
    const qreal contentBottom = L.statusbar.top() - 52;

    if (!d.hasFile) {
        DrawEllText(p, Tr(QStringLiteral("预览.单击预览")),
                    QRectF(body.left(), pv.top() + kPreviewHeadH, body.width(), 120),
                    App::Get().UiFont(kFontChip, QFont::Normal), s.textFaint, Qt::AlignHCenter);
        return;
    }

    qreal nextY = cy;
    bool contentDrawn = false;

    if (d.rd.isDrive) {
        /* ===== 驱动器信息卡 ===== */
        const RowInfo& rd = d.rd;
        const QPixmap ic = CachedIcon(w.Eng(), qMax(0, w.SelectedIndex()), rd.fileId, 112, "preview", IconRequestScale(p));
        const qreal isz = 56;
        if (!ic.isNull()) p.drawPixmap(QRectF(px, cy, isz, isz), ic, QRectF(0, 0, ic.width(), ic.height()));
        const QString pctText = QString::number(rd.drivePercent) + QLatin1Char('%');
        const QFont pctFont = App::Get().UiFont(kFontBig, QFont::DemiBold);
        const qreal pctW = QFontMetricsF(pctFont).horizontalAdvance(pctText) + 2;
        DrawEllText(p, pctText, QRectF(body.right() - 16 - pctW, cy, pctW, 34), pctFont,
                    DriveColor(rd.drivePercent), Qt::AlignRight);
        const QRectF tr(px + isz + 12, cy + 4, body.right() - 16 - pctW - 8 - (px + isz + 12), 28);
        DrawEllText(p, rd.driveLabel, tr, App::Get().UiFont(kFontCardVal, QFont::DemiBold), s.text);
        const QString sub = Tr(QStringLiteral("预览.本地磁盘")) +
                            (rd.driveFs.isEmpty() ? QString() : (QStringLiteral(" · ") + rd.driveFs));
        DrawEllText(p, sub, QRectF(tr.left(), cy + 28, tr.width(), 18),
                    App::Get().UiFont(kFontTiny, QFont::Normal), s.textFaint);
        qreal y = cy + qMax(isz, qreal(48)) + 10;
        /* 容量条：轨道 + 蓝→占用色渐变 + 外扩光晕（现有版 .drive-bar-fill） */
        const QRectF track(px, y, body.right() - 16 - px, 6);
        p.setPen(Qt::NoPen);
        p.setBrush(s.driveTrack);
        p.drawRoundedRect(track, 3, 3);
        const qreal fillW = track.width() * rd.drivePercent / 100.0;
        if (fillW > 3) {
            const QColor endC = DriveColor(rd.drivePercent);
            for (int i = 3; i >= 1; --i) {
                QColor gc = endC;
                gc.setAlphaF(0.12 - 0.04 * (i - 1));
                p.setBrush(gc);
                p.drawRoundedRect(QRectF(track.left() - i, track.top() - i,
                                         fillW + i * 2, track.height() + i * 2), 3 + i, 3 + i);
            }
            QLinearGradient grad(track.left(), 0, track.left() + fillW, 0);
            grad.setColorAt(0.0, QColor(0x60a5fa));
            grad.setColorAt(1.0, endC);
            p.setBrush(grad);
            p.drawRoundedRect(QRectF(track.left(), track.top(), fillW, track.height()), 3, 3);
        }
        y += 16;
        /* 三卡片：已用 / 剩余 / 总容量 */
        {
            const qreal gap = 8;
            const qreal cw = (pw - gap * 2) / 3;
            const QString labels[3] = {Tr(QStringLiteral("预览.已用")), Tr(QStringLiteral("预览.剩余")),
                                       Tr(QStringLiteral("预览.总容量"))};
            const QString vals[3] = {w.Eng().FormatSize(rd.driveUsed),
                                     w.Eng().FormatSize(rd.driveFree),
                                     w.Eng().FormatSize(rd.driveTotal)};
            for (int i = 0; i < 3; ++i) {
                const QRectF cr(px + i * (cw + gap), y, cw, 52);
                p.setPen(Qt::NoPen);
                p.setBrush(s.panel2);
                p.drawRoundedRect(cr, 8, 8);
                DrawEllText(p, labels[i], QRectF(cr.left() + 10, cr.top() + 6, cr.width() - 12, 16),
                            App::Get().UiFont(kFontTiny, QFont::Normal), s.textFaint);
                DrawEllText(p, vals[i], QRectF(cr.left() + 10, cr.top() + 24, cr.width() - 14, 24),
                            App::Get().UiFont(kFontCardVal, QFont::DemiBold), s.text);
            }
            y += 64;
        }
        InfoRow(p, y, Tr(QStringLiteral("预览.文件系统")), rd.driveFs.isEmpty() ? QStringLiteral("-") : rd.driveFs, px, body.right(), s);
        y += 24;
        const QString serial = QStringLiteral("%1-%2")
                                   .arg(rd.driveSerial >> 16, 4, 16, QLatin1Char('0'))
                                   .arg(rd.driveSerial & 0xffff, 4, 16, QLatin1Char('0'))
                                   .toUpper();
        InfoRow(p, y, Tr(QStringLiteral("预览.序列号")), serial, px, body.right(), s);
        /* 复制序列号小钮（现有版命中命令 4） */
        const QRectF cp(body.right() - 60, y + 2, 44, 20);
        p.setPen(Qt::NoPen);
        p.setBrush(s.panel2);
        p.drawRoundedRect(cp, 5, 5);
        DrawEllText(p, Tr(QStringLiteral("通用词.复制")), cp, App::Get().UiFont(kFontTiny, QFont::Normal),
                    s.textDim, Qt::AlignHCenter);
        y += 24;
        InfoRow(p, y, Tr(QStringLiteral("预览.可用空间")), w.Eng().FormatSize(rd.driveFree), px, body.right(), s);
        y += 24;
        InfoRow(p, y, Tr(QStringLiteral("预览.盘符")), XjsPathDirPrefix(rd.name), px, body.right(), s);
        y += 24 + 8;
        const qreal bw2 = (pw - 8) / 2;
        PanelButton(p, QRectF(px, y, bw2, 32), Tr(QStringLiteral("预览.查找大目录")), -1, w.PreviewHover() == 5, s);
        PanelButton(p, QRectF(px + bw2 + 8, y, pw - bw2 - 8, 32), Tr(QStringLiteral("预览.查找大文件")), -1, w.PreviewHover() == 6, s);
        contentDrawn = true;
    } else if (d.isAudio && !d.image.isNull()) {
        /* 音频封面：只展示嵌入式封面，不进入图片灯箱/滚轮缩放；
           无封面时走下面的普通文件图标，标签仍照常显示。 */
        const QImage& img = d.image;
        const qreal maxW = pw - 14;
        const qreal maxH = qMax<qreal>(120, qMin<qreal>(220, (contentBottom - cy) * 0.55));
        qreal k = qMin(maxW / qMax(1, img.width()), maxH / qMax(1, img.height()));
        if (k > 1.0) k = 1.0;    /* 小封面不放大成模糊块 */
        const qreal dw = img.width() * k;
        const qreal dh = img.height() * k;
        const QRectF dst(px + (maxW - dw) / 2, cy, dw, dh);
        p.save();
        p.setClipRect(body);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 90));
        p.drawRect(dst);
        p.drawImage(dst, img);
        p.restore();
        nextY = cy + dh + 12;
        contentDrawn = true;
    } else if (d.isImage && !d.image.isNull()) {
        /* ===== 图片（显示向由灯箱工具条统一改，面板同步跟随） ===== */
        const QImage img = (w.PreviewRot() % 360)
                               ? d.image.transformed(QTransform().rotate(w.PreviewRot()))
                               : d.image;
        const qreal areaW = pw - 14;
        const qreal availH = qMax<qreal>(120, contentBottom - cy - (24 * 5 + 12));
        /* 适应比例上限 4×（参照 xjs_preview.cpp:1614 `if (base > 4) base = 4`）：
           16px 图标不再被拉成整屏模糊块；适应比例同源存进面板，滚轮从它起步 */
        qreal base = qMin(areaW / qMax(1, img.width()), availH / qMax(1, img.height()));
        if (base > 4.0) base = 4.0;
        w.PreviewSetFitBase(base);
        /* 缩放 = 相对原图的绝对比例（参照 s_imgZoom 0.05~4，0 为适应哨兵），换文件复位 */
        const qreal k = w.PreviewZoom() > 0 ? w.PreviewZoom() : base;
        const qreal dw = img.width() * k, dh = img.height() * k;
        const qreal dx = px + (areaW - dw) / 2;
        const QRectF dst(dx, cy, dw, dh);
        p.save();
        p.setClipRect(body);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 90));
        p.drawRect(dst);
        p.drawImage(dst, img);
        p.restore();
        nextY = cy + qMax(dh, availH) + 12;
        contentDrawn = true;
    } else if (d.tooBig) {
        const QPixmap ic = CachedIcon(w.Eng(), qMax(0, w.SelectedIndex()), d.rd.fileId, 128, "preview", IconRequestScale(p));
        if (!ic.isNull()) p.drawPixmap(QRectF(px, cy, kPreviewIconBig, kPreviewIconBig), ic, QRectF(0, 0, ic.width(), ic.height()));
        DrawEllText(p, Tr(QStringLiteral("预览.文件过大")),
                    QRectF(px, cy + kPreviewIconBig + 8, pw, 20),
                    App::Get().UiFont(kFontTiny, QFont::Normal), s.textFaint);
        nextY = cy + kPreviewIconBig + 10;
        contentDrawn = true;
    } else if (d.isMd) {
        /* ===== Markdown 渲染视图（现有版 xjs_md 的 Qt 排版） ===== */
        const qreal viewH = qMax<qreal>(40, contentBottom - cy);
        const int scroll = qBound(0, w.PreviewScroll(), qMax(0, int(d.mdHeight - viewH)));
        p.save();
        p.setClipRect(QRectF(body.left(), cy - 2, body.width(), viewH + 4));
        for (const MdBlockBg& bg : d.mdBgs) {
            if (bg.code) {
                p.setPen(QPen(s.border, 1.0));
                p.setBrush(s.panel2);
                p.drawRoundedRect(QRectF(px, cy - scroll + bg.y, body.right() - 16 - px, bg.h), 5, 5);
            } else if (bg.table) {
                /* 现有版对表格线做 floor 取整（1px 实线）；Qt 这里也落整数像素，
                   否则 colX 的小数位会把 1px 线摊成两列半透明灰，肉眼近乎消失。 */
                const qreal tblY = qFloor(cy - scroll + bg.y), tw = bg.w;
                if (bg.rowY.size() > 1) {
                    p.setPen(Qt::NoPen);
                    p.setBrush(s.panel2);
                    p.fillRect(QRectF(qFloor(px), tblY, qFloor(tw), qFloor(bg.rowY[1])), s.panel2);
                }
                p.setPen(Qt::NoPen);
                p.setBrush(s.border);
                /* 列线：左外框 + 第 2..n 列起点 + 右外框。原循环从 c=0 起画时
                   左缘与 colX[0]=0 重合；@241 只补中缝漏掉了左外框，这里一并恢复。 */
                for (int c = 0; c < bg.colX.size(); ++c)
                    p.fillRect(QRectF(qFloor(px + bg.colX[c]), tblY, 1, qFloor(bg.h)), s.border);
                p.fillRect(QRectF(qFloor(px + tw - 1), tblY, 1, qFloor(bg.h)), s.border);
                for (int r = 0; r <= bg.rowY.size(); ++r) {
                    const qreal hy = (r == bg.rowY.size()) ? qFloor(tblY + bg.h)
                                                           : qFloor(tblY + bg.rowY[r]);
                    p.fillRect(QRectF(qFloor(px), hy, qFloor(tw), 1),
                               r == 1 ? s.borderStrong : s.border);
                }
            } else {
                p.setPen(Qt::NoPen);
                p.setBrush(s.border);
                p.drawRect(QRectF(px, cy - scroll + bg.y, body.right() - 16 - px, 1));
            }
        }
        for (const MdLine& l : d.mdLines) {
            const qreal ly = cy - scroll + l.y;
            if (ly + l.h < cy - 2 || ly > cy + viewH + 2) continue;
            p.setFont(l.font);
            if (l.codeBg && l.w > 0) {
                p.setPen(Qt::NoPen);
                p.setBrush(s.panel2);
                p.drawRoundedRect(QRectF(px + l.x - 3, ly, l.w + 6, l.h), 3, 3);
            }
            if (!l.marker.isEmpty()) {
                p.setPen(s.accent);
                p.drawText(QRectF(px + l.markerX, ly, 24, l.h), Qt::AlignLeft | Qt::AlignVCenter, l.marker);
            }
            p.setPen(l.color);
            if (l.w > 0) {
                /* 富文本分段：x/宽由排版给出，单行直画；不交给 Qt 再折/省略。 */
                p.drawText(QRectF(px + l.x, ly, l.w + 1, l.h),
                           Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, l.text);
            } else {
                const qreal lw = l.clipW > 0 ? l.clipW : body.right() - 16 - (px + l.x);
                const int flags = l.clipW > 0 ? (Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine)
                                              : (Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap);
                p.drawText(QRectF(px + l.x, ly, lw, l.h), flags, l.text);
            }
        }
        p.restore();
        contentDrawn = true;
    } else if (d.isText) {
        /* ===== 纯文本 ===== */
        ScrollGeom textSb;
        ScrollbarGeom(w, &textSb);
        /* 文本右缘与卡片/信息行统一走批95 的 16px 安全边；不再按滚动条有无
           分别用 18/10，避免同一预览里文本比卡片右缘短一截。滚动条浮在右侧，
           16px 处已留出与滚动条不重叠的空隙。 */
        const qreal textRight = body.right() - 16;
        const qreal lineH = kPreviewTextLineH;
        const qreal listBottom = contentBottom - ((d.hasMore || d.capReached) ? 18 : 0);
        const int vis = qMax(1, int((listBottom - cy) / lineH));
        const int maxScroll = qMax(0, d.lines.size() - vis);
        const int first = qBound(0, w.PreviewScroll(), maxScroll);
        p.save();
        p.setClipRect(QRectF(body.left(), cy - 2, body.width(), listBottom - cy + 4));
        qreal y = cy;
        const QFont f = App::Get().UiFont(kFontTiny, QFont::Normal);
        for (int i = first; i < d.lines.size() && i < first + vis; ++i, y += lineH) {
            QString line = d.lines[i];
            line.remove(QLatin1Char('\r'));
            if (line.isEmpty()) continue;
            DrawEllText(p, line, QRectF(px, y, textRight - px, lineH), f, s.textDim);
        }
        p.restore();
        if (d.hasMore)
            DrawEllText(p, Tr(QStringLiteral("预览.继续滚动")),
                        QRectF(px, listBottom + 2, textRight - px, 16),
                        App::Get().UiFont(kFontTiny, QFont::Normal), s.textFaint);
        else if (d.capReached)
            DrawEllText(p, Tr(QStringLiteral("预览.已达上限")),
                        QRectF(px, listBottom + 2, textRight - px, 16),
                        App::Get().UiFont(kFontTiny, QFont::Normal), s.textFaint);
        contentDrawn = true;
    } else {
        /* ===== 普通文件 / 目录 / 未识别：64px 大图标 ===== */
        const QPixmap ic = CachedIcon(w.Eng(), qMax(0, w.SelectedIndex()), d.rd.fileId, 128, "preview", IconRequestScale(p));
        if (!ic.isNull()) p.drawPixmap(QRectF(px, cy, kPreviewIconBig, kPreviewIconBig), ic, QRectF(0, 0, ic.width(), ic.height()));
        nextY = cy + kPreviewIconBig + 10;
        contentDrawn = true;
    }

    /* ---- 音频标签：标题 / 艺术家·专辑 / 时长；无标签不占行 ---- */
    if (d.isAudio) {
        const qreal textW = body.right() - 16 - px;
        qreal y = nextY;
        if (!d.mediaTitle.isEmpty()) {
            DrawEllText(p, d.mediaTitle, QRectF(px, y, textW, 22),
                        App::Get().UiFont(kFontCardVal, QFont::DemiBold), s.text);
            y += 22;
        }
        QString sub = d.mediaArtist;
        if (!d.mediaAlbum.isEmpty())
            sub += (sub.isEmpty() ? QString() : QStringLiteral(" · ")) + d.mediaAlbum;
        if (!sub.isEmpty()) {
            DrawEllText(p, sub, QRectF(px, y, textW, 18),
                        App::Get().UiFont(kFontTiny, QFont::Normal), s.textDim);
            y += 18;
        }
        const QString dur = DurationText(d.mediaDurationSec);
        if (!dur.isEmpty()) {
            DrawEllText(p, dur, QRectF(px, y, textW, 18),
                        App::Get().UiFont(kFontTiny, QFont::Normal), s.textFaint);
            y += 18;
        }
        if (y > nextY) nextY = y + 4;
    }

    /* ---- 信息行（图片/普通文件；md/文本/媒体自带内容，不再叠加） ---- */
    if (contentDrawn && !d.isMd && !d.isText) {
        const RowInfo& rd = d.rd;
        if (!rd.isDrive) {
            InfoRow(p, nextY, Tr(QStringLiteral("列.大小")), w.Eng().FormatSize(rd.size), px, body.right(), s);
            nextY += 24;
            InfoRow(p, nextY, Tr(QStringLiteral("列.修改时间")), TimeText(rd.mtime), px, body.right(), s);
            nextY += 24;
            InfoRow(p, nextY, Tr(QStringLiteral("列.评分")),
                    IsUnratedScore(rd.rating) ? QStringLiteral("-") : QString::number(rd.rating),
                    px, body.right(), s);
            nextY += 24;
            InfoRow(p, nextY, Tr(QStringLiteral("列.别名")), rd.hasAlias ? rd.alias : QStringLiteral("-"), px, body.right(), s);
            nextY += 24;
            if (rd.isDir)
                InfoRow(p, nextY, Tr(QStringLiteral("预览.子项数量")),
                        rd.childCount >= 0 ? QString::number(rd.childCount) : QStringLiteral("-"), px, body.right(), s);
        }
    }

    /* ---- 文本 / Markdown 右缘滚动条（几何与命中、拖动同源） ---- */
    {
        ScrollGeom sg;
        if (ScrollbarGeom(w, &sg)) {
            /* 参照无轨带：只画 thumb，避免正文右侧常驻一条灰带 */
            p.setPen(Qt::NoPen);
            p.setBrush((ScrollbarDragging() || ScrollbarHover()) ? s.textFaint : s.borderStrong);
            p.drawRoundedRect(sg.thumb, 4, 4);
        }
    }

    /* ---- 底部：定位文件 / 打开（fbY = statusbar.top-44） ---- */
    const qreal fbY = L.statusbar.top() - 44;
    const qreal bw3 = (pw - 8) / 2;
    PanelButton(p, QRectF(px, fbY, bw3, 34), Tr(QStringLiteral("预览.定位文件")), 0, w.PreviewHover() == 7, s);
    PanelButton(p, QRectF(px + bw3 + 8, fbY, pw - (bw3 + 8), 34), Tr(QStringLiteral("通用词.打开")), 1, w.PreviewHover() == 8, s);
}

} // namespace xjs
