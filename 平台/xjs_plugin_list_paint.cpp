/*
 * xjs_plugin_list_paint.cpp — 插件列表绘制扩展 (list.paint) 的宿主实现
 *
 * 宿主只提供绘制原语 (XjsPaintOps) 与两个回调时机 (整块图表视图 / 每个可见行),
 * 不解释任何"统计/图表"语义; 数据与脚本归插件。
 *
 * 【契约】回调只在 UI 线程的宿主绘制帧内触发 (这是"宿主→插件回调禁在绘制帧内"的
 *   唯一例外)。绘制期间插件只准调 ops; 其它宿主 API 入口不在此层拦截, 由 SDK 契约
 *   + 重入闸 (SetCallback/Repaint/PaintList) 兜住最危险的路径。
 */
#include "xjs_plugin_runtime.h"
#include "xunjieso.h"
#include "xjs_plugin_window_port.h"
#include "xjs_plugin_host.h"

#include "xjs_app.h"
#include "xjs_chrome.h"
#include "xjs_dims.h"
#include "xjs_host_window.h"
#include "xjs_skin.h"
#include "xjs_window_token_registry.h"

#include <QColor>
#include <QFont>
#include <QFontMetricsF>
#include <QPainter>
#include <QPolygonF>
#include <QTextLayout>
#include <QTextOption>
#include <QStringList>

#include <cmath>
#include <string>
#include <unordered_map>
#include <vector>

namespace xjs {
namespace {

/* 每窗一帧内插件声明的输入框暂存 (BeginListPaintFrame 清空 / EndListPaintFrame 消费并交给宿主窗口)。 */
thread_local std::unordered_map<XjsWindowToken, std::vector<PluginListInputSpec>> t_frames;
inline constexpr int kMaxInputsPerFrame = 128;

/* 一帧内单个绘制作用域的上下文（栈上对象，只在回调期间有效）。 */
struct PaintCtx {
    QPainter* p = nullptr;
    QRectF bounds;
    int scope = XJS_PAINT_SCOPE_BLOCK;
    int rowIndex = -1;
    int rowFileId = -1;
    XjsWindowToken window = 0;
    const XjsPaintOps* ops = nullptr;   /* 供 Input 校验；当前帧输入框暂存表由 window 查 */
    qreal scrollY = 0;                  /* BLOCK 自绘页当前滚动偏移 (DIP; 绘制已由 PaintList 平移，Input 要自己扣) */
    qreal* contentH = nullptr;          /* BLOCK 自绘页内容总高输出 (SetContentHeight 写入; 行模式 nullptr) */
    bool* viewportLocalOut = nullptr;   /* SetViewportHeight 命中后写 true (供宿主输入坐标保留视口坐标) */
    bool viewportLocal = false;         /* 本帧脚本声明了视口虚拟长页: 绘点撤回预平移, 坐标恒为视口坐标 */
    int clipDepth = 0;                  /* 脚本 ClipPush/ClipPop 配平计数；残留/多弹由宿主补收 */
};

thread_local int t_paintDepth = 0;

inline PaintCtx* Ctx(void* paint) { return static_cast<PaintCtx*>(paint); }

inline QColor ColorOf(unsigned int argb) {
    return QColor::fromRgba(static_cast<QRgb>(argb));
}

void OpRect(void* paint, float x, float y, float w, float h, unsigned int argb,
            float radius, float borderWidth) {
    PaintCtx* c = Ctx(paint);
    if (!c || !c->p || w <= 0 || h <= 0) return;
    QPainter& p = *c->p;
    const QRectF r(x, y, w, h);
    const qreal rad = qMax<qreal>(0, radius);
    if (borderWidth <= 0) {
        p.setPen(Qt::NoPen);
        p.setBrush(ColorOf(argb));
        if (rad > 0) p.drawRoundedRect(r, rad, rad); else p.fillRect(r, ColorOf(argb));
    } else {
        QPen pen(ColorOf(argb));
        pen.setWidthF(qMax<qreal>(0.5, borderWidth));
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        if (rad > 0) p.drawRoundedRect(r, rad, rad); else p.drawRect(r);
    }
}

void OpLine(void* paint, float x1, float y1, float x2, float y2,
            unsigned int argb, float width) {
    PaintCtx* c = Ctx(paint);
    if (!c || !c->p) return;
    QPen pen(ColorOf(argb));
    pen.setWidthF(qMax<qreal>(0.5, width));
    pen.setCapStyle(Qt::RoundCap);
    c->p->setPen(pen);
    c->p->drawLine(QPointF(x1, y1), QPointF(x2, y2));
}

void OpPolyline(void* paint, const float* xy, int count, unsigned int argb,
                float width, int closed) {
    PaintCtx* c = Ctx(paint);
    if (!c || !c->p || !xy || count < 2) return;
    QPolygonF poly;
    poly.reserve(count);
    for (int i = 0; i < count; ++i) poly << QPointF(xy[i * 2], xy[i * 2 + 1]);
    QPen pen(ColorOf(argb));
    pen.setWidthF(qMax<qreal>(0.5, width));
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    QPainter& p = *c->p;
    p.setPen(pen);
    if (closed) {
        if (width <= 0) p.setBrush(ColorOf(argb)); else p.setBrush(Qt::NoBrush);
        p.drawPolygon(poly);
    } else {
        p.setBrush(Qt::NoBrush);
        p.drawPolyline(poly);
    }
}

void OpCircle(void* paint, float cx, float cy, float r, unsigned int argb, float borderWidth) {
    PaintCtx* c = Ctx(paint);
    if (!c || !c->p || r <= 0) return;
    QPainter& p = *c->p;
    const QRectF rc(cx - r, cy - r, r * 2.0, r * 2.0);
    if (borderWidth <= 0) {
        p.setPen(Qt::NoPen);
        p.setBrush(ColorOf(argb));
        p.drawEllipse(rc);
    } else {
        QPen pen(ColorOf(argb));
        pen.setWidthF(qMax<qreal>(0.5, borderWidth));
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(rc);
    }
}

void OpPie(void* paint, float cx, float cy, float r, float startDeg, float sweepDeg,
           unsigned int argb) {
    PaintCtx* c = Ctx(paint);
    if (!c || !c->p || r <= 0) return;
    QPainter& p = *c->p;
    p.setPen(Qt::NoPen);
    p.setBrush(ColorOf(argb));
    p.drawPie(QRectF(cx - r, cy - r, r * 2.0, r * 2.0),
              int(std::lround(startDeg * 16.0)), int(std::lround(sweepDeg * 16.0)));
}

void OpText(void* paint, float x, float y, const char* utf8, int fontSlot,
            unsigned int argb, int align) {
    PaintCtx* c = Ctx(paint);
    if (!c || !c->p || !utf8) return;
    const QString text = QString::fromUtf8(utf8);
    if (text.isEmpty()) return;
    int slot = dims::kFontDim;
    if (fontSlot == XJS_PAINT_FONT_TINY) slot = dims::kFontTiny;
    else if (fontSlot == XJS_PAINT_FONT_ROW) slot = dims::kFontRow;
    const QFont f = App::Get().UiFont(slot, QFont::Normal);
    const QFontMetricsF fm(f);
    const qreal w = fm.horizontalAdvance(text);
    qreal dx = x;
    if (align == XJS_PAINT_ALIGN_CENTER) dx -= w / 2.0;
    else if (align == XJS_PAINT_ALIGN_RIGHT) dx -= w;
    c->p->setFont(f);
    c->p->setPen(ColorOf(argb));
    c->p->drawText(QPointF(dx, y + fm.ascent()), text);
}

/* 带命中高亮的文本：与原生列表 DrawHlText 同口径（大小写不敏感、取最长不重叠、整串一个
   QTextLayout 一趟成图；命中区间用高亮前景色，不拆段画避免基线错位）。 */
void OpTextHl(void* paint, float x, float y, const char* utf8, int fontSlot,
              unsigned int argb, int align, const char* const* marksUtf8, int markCount,
              unsigned int hlArgb) {
    PaintCtx* c = Ctx(paint);
    if (!c || !c->p || !utf8) return;
    const QString text = QString::fromUtf8(utf8);
    if (text.isEmpty()) return;
    QStringList kws;
    if (marksUtf8 && markCount > 0) {
        for (int i = 0; i < markCount; ++i) {
            if (!marksUtf8[i] || !marksUtf8[i][0]) continue;
            const QString kw = QString::fromUtf8(marksUtf8[i]);
            if (!kw.isEmpty()) kws.append(kw);
            if (kws.size() >= 32) break;
        }
    }
    int slot = dims::kFontDim;
    if (fontSlot == XJS_PAINT_FONT_TINY) slot = dims::kFontTiny;
    else if (fontSlot == XJS_PAINT_FONT_ROW) slot = dims::kFontRow;
    const QFont f = App::Get().UiFont(slot, QFont::Normal);
    const QFontMetricsF fm(f);
    const qreal w = fm.horizontalAdvance(text);
    qreal dx = x;
    if (align == XJS_PAINT_ALIGN_CENTER) dx -= w / 2.0;
    else if (align == XJS_PAINT_ALIGN_RIGHT) dx -= w;
    QVector<QPair<int, int>> ranges;
    if (!kws.isEmpty()) {
        int i = 0;
        while (i < text.size()) {
            int bestLen = 0;
            for (const QString& kw : kws) {
                if (kw.isEmpty() || i + kw.size() > text.size()) continue;
                if (text.mid(i, kw.size()).compare(kw, Qt::CaseInsensitive) == 0)
                    bestLen = qMax(bestLen, int(kw.size()));
            }
            if (bestLen > 0) {
                ranges.append({i, i + bestLen});
                i += bestLen;
            } else {
                ++i;
            }
        }
    }
    if (ranges.isEmpty()) {
        c->p->setFont(f);
        c->p->setPen(ColorOf(argb));
        c->p->drawText(QPointF(dx, y + fm.ascent()), text);
        return;
    }
    QVector<QTextLayout::FormatRange> formats;
    formats.reserve(ranges.size());
    for (const auto& r : ranges) {
        QTextLayout::FormatRange fr;
        fr.start = r.first;
        fr.length = r.second - r.first;
        fr.format.setForeground(ColorOf(hlArgb));
        formats.append(fr);
    }
    QTextLayout layout(text, f);
    QTextOption opt;
    opt.setWrapMode(QTextOption::NoWrap);
    layout.setTextOption(opt);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    if (!line.isValid()) {
        layout.endLayout();
        c->p->setFont(f);
        c->p->setPen(ColorOf(argb));
        c->p->drawText(QPointF(dx, y + fm.ascent()), text);
        return;
    }
    line.setLineWidth(1e9);
    layout.endLayout();
    c->p->setFont(f);
    c->p->setPen(ColorOf(argb));
    layout.draw(c->p, QPointF(dx, y + fm.ascent() - line.ascent()), formats);
}

void OpClipPush(void* paint, float x, float y, float w, float h) {
    PaintCtx* c = Ctx(paint);
    if (!c || !c->p) return;
    c->p->save();
    c->p->setClipRect(QRectF(x, y, w, h), Qt::IntersectClip);
    ++c->clipDepth;
}

void OpClipPop(void* paint) {
    PaintCtx* c = Ctx(paint);
    if (!c || !c->p || c->clipDepth <= 0) return;
    c->p->restore();
    --c->clipDepth;
}

unsigned int OpThemeColor(void* paint, int slot) {
    PaintCtx* c = Ctx(paint);
    /* 主题色按本帧所属窗口的皮肤取，不读全局镜像（多窗各自皮肤）。 */
    XjsHostWindow* host = c && c->window
        ? static_cast<XjsHostWindow*>(WindowTokenRegistry::Instance().Find(c->window))
        : nullptr;
    const Skin& s = host ? host->SkinColors() : App::Get().skin;
    QColor col = s.text;
    switch (slot) {
    case XJS_PAINT_COLOR_ACCENT: col = s.accent; break;
    case XJS_PAINT_COLOR_ACCENT2: col = s.accent2; break;
    case XJS_PAINT_COLOR_TEXT: col = s.text; break;
    case XJS_PAINT_COLOR_TEXT_DIM: col = s.textDim; break;
    case XJS_PAINT_COLOR_TEXT_FAINT: col = s.textFaint; break;
    case XJS_PAINT_COLOR_PANEL: col = s.panel; break;
    case XJS_PAINT_COLOR_PANEL2: col = s.panel2; break;
    case XJS_PAINT_COLOR_BORDER: col = s.border; break;
    case XJS_PAINT_COLOR_BORDER_STRONG: col = s.borderStrong; break;
    case XJS_PAINT_COLOR_OK: col = s.ok; break;
    case XJS_PAINT_COLOR_ERR: col = s.err; break;
    case XJS_PAINT_COLOR_WARN: col = s.warn; break;
    case XJS_PAINT_COLOR_HL: col = s.hl; break;
    case XJS_PAINT_COLOR_DRIVE_TRACK: col = s.driveTrack; break;
    case XJS_PAINT_COLOR_BG1: col = s.bg1; break;
    case XJS_PAINT_COLOR_BG2: col = s.bg2; break;
    case XJS_PAINT_COLOR_ACCENT_SOFT: col = s.accentSoft; break;
    case XJS_PAINT_COLOR_ZEBRA: col = s.zebraBg; break;
    default: col = s.text; break;
    }
    return static_cast<unsigned int>(col.rgba());
}

int OpScope(void* paint) {
    PaintCtx* c = Ctx(paint);
    return c ? c->scope : XJS_PAINT_SCOPE_BLOCK;
}

void OpBounds(void* paint, float* w, float* h) {
    PaintCtx* c = Ctx(paint);
    if (!c) return;
    if (w) *w = float(c->bounds.width());
    if (h) *h = float(c->bounds.height());
}

int OpRowIndex(void* paint) {
    PaintCtx* c = Ctx(paint);
    return c ? c->rowIndex : -1;
}

int OpRowFileId(void* paint) {
    PaintCtx* c = Ctx(paint);
    return c ? c->rowFileId : -1;
}

void OpInput(void* paint, const char* idUtf8, float x, float y, float w, float h,
             const char* valueUtf8, const char* placeholderUtf8, int flags) {
    PaintCtx* c = Ctx(paint);
    if (!c || !idUtf8 || !idUtf8[0] || w <= 0 || h <= 0 || !c->window) return;
    auto fit = t_frames.find(c->window);
    if (fit == t_frames.end()) return;
    std::vector<PluginListInputSpec>& v = fit->second;
    if (int(v.size()) >= kMaxInputsPerFrame) return;
    const QString id = QString::fromUtf8(idUtf8);
    if (id.isEmpty() || id.size() > 64) return;
    PluginListInputSpec s;
    s.scope = c->scope;
    s.rowIndex = c->rowIndex;
    s.rowFileId = c->rowFileId;
    s.id = id;
    /* 脚本给的是内容坐标 (自绘页滚动后 y 为内容 y)：换成窗口坐标要减当前滚动量；
       滚出列表视口 (整框不完全可见) 的输入框不叠加，避免浮在表头/侧栏上。 */
    s.rect = QRectF(c->bounds.topLeft() + QPointF(x, c->viewportLocal ? y : y - c->scrollY),
                    QSizeF(w, h));
    const QRectF& vb = c->bounds;
    if (s.rect.left() < vb.left() - 0.5 || s.rect.top() < vb.top() - 0.5 ||
        s.rect.right() > vb.right() + 0.5 || s.rect.bottom() > vb.bottom() + 0.5)
        return;
    s.hasValue = (valueUtf8 != nullptr);
    if (valueUtf8) s.value = QString::fromUtf8(valueUtf8).left(512);
    if (placeholderUtf8) s.placeholder = QString::fromUtf8(placeholderUtf8).left(512);
    s.flags = flags;
    v.push_back(std::move(s));
}

/* 整块自绘页声明内容总高 (DIP; 0 = 旧行为-按视口缩放无滚动条) */
void OpSetContentHeight(void* paint, float h) {
    PaintCtx* c = Ctx(paint);
    if (c && c->contentH) *c->contentH = h > 0.0f ? double(h) : 0.0;
}

/* 视口虚拟长页: 声明 double 内容总高, 滚动条由宿主管理, 但绘制改回视口坐标
   (抵消 PaintList 预平移的 -scrollY); 供百万行实时虚表避免 float 大坐标精度丢失。 */
void OpSetViewportHeight(void* paint, double h) {
    PaintCtx* c = Ctx(paint);
    if (!c || !c->p || !c->contentH) return;
    *c->contentH = h > 0.0 ? h : 0.0;
    if (c->viewportLocalOut) *c->viewportLocalOut = true;
    if (!c->viewportLocal) {
        c->viewportLocal = true;
        if (c->scrollY != 0.0) c->p->translate(0, c->scrollY);
    }
}

/* 系统文件图标: 走引擎异步图标管线 + 宿主进程级图标缓存（与默认列表共用 CachedIconRaw）。
   引擎的图标结果缓存取一次即消费，这里不缓存就会每帧回默认图造成闪烁；
   未就绪时返回默认占位图且不落缓存，DRAW_ICON 广播重绘后下一帧换成真图并缓存。 */
void OpIcon(void* paint, int fileId, float x, float y, float size) {
    PaintCtx* c = Ctx(paint);
    if (!c || !c->p || fileId < 0 || !(size > 0.0f) || !c->window) return;
    if (!Port() || !Port()->HasWindow(c->window)) return;
    xjs_result* result = static_cast<xjs_result*>(Port()->ResultHandle(c->window));
    if (!result) return;
    const int itemIndex = ::xjs_result_GetFileIdIndex(result, fileId);
    if (itemIndex < 0) return;
    QPainter& p = *c->p;
    const qreal scale = p.worldTransform().m11() > 0.01 ? p.worldTransform().m11() : 1.0;
    const int wantPx = qMax(1, int(size * scale + 0.5));
    /* 统一到少量缓存档位，避免各脚本 DIP 不同把引擎图标缓存打散 */
    const int reqPx = wantPx <= 16 ? 16 : (wantPx <= 32 ? 32 : (wantPx <= 48 ? 48 : 64));
    const QPixmap pm = CachedIconRaw(result, itemIndex, fileId, reqPx, "lua-chart");
    if (pm.isNull()) return;
    p.save();
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.drawPixmap(QRectF(x, y, size, size), pm, QRectF(pm.rect()));
    p.restore();
}

/* 表单控件声明 (select/checkbox/radio/toggle/slider/spin): 与 Input 同一套坐标/收集/视口裁剪 */
void OpControl(void* paint, int kind, const char* idUtf8, float x, float y, float w, float h,
               const char* valueUtf8, const char* labelUtf8, const char* optionsJsonUtf8, int flags) {
    PaintCtx* c = Ctx(paint);
    if (!c || kind <= 0 || !idUtf8 || !idUtf8[0] || w <= 0 || h <= 0 || !c->window) return;
    auto fit = t_frames.find(c->window);
    if (fit == t_frames.end()) return;
    std::vector<PluginListInputSpec>& v = fit->second;
    if (int(v.size()) >= kMaxInputsPerFrame) return;
    const QString id = QString::fromUtf8(idUtf8);
    if (id.isEmpty() || id.size() > 64) return;
    PluginListInputSpec s;
    s.scope = c->scope;
    s.rowIndex = c->rowIndex;
    s.rowFileId = c->rowFileId;
    s.kind = kind;
    s.id = id;
    s.rect = QRectF(c->bounds.topLeft() + QPointF(x, c->viewportLocal ? y : y - c->scrollY),
                    QSizeF(w, h));
    const QRectF& vb = c->bounds;
    if (s.rect.left() < vb.left() - 0.5 || s.rect.top() < vb.top() - 0.5 ||
        s.rect.right() > vb.right() + 0.5 || s.rect.bottom() > vb.bottom() + 0.5)
        return;
    s.hasValue = (valueUtf8 != nullptr);
    if (valueUtf8) s.value = QString::fromUtf8(valueUtf8).left(512);
    if (labelUtf8) s.label = QString::fromUtf8(labelUtf8).left(512);
    if (optionsJsonUtf8) s.optionsJson = QString::fromUtf8(optionsJsonUtf8).left(8192);
    s.flags = flags;
    v.push_back(std::move(s));
}

const XjsPaintOps kOps = {
    sizeof(XjsPaintOps),
    &OpRect, &OpLine, &OpPolyline, &OpCircle, &OpPie, &OpText,
    &OpClipPush, &OpClipPop, &OpThemeColor,
    &OpScope, &OpBounds, &OpRowIndex, &OpRowFileId,
    &OpInput,
    &OpSetContentHeight,
    &OpControl,
    &OpSetViewportHeight,
    &OpIcon, &OpTextHl
};

/* ---------------- list.paint QueryApi ---------------- */

int ApiListPaintSetCallback(XjsPluginCtx* ctx, XjsListPaintCb cb, void* user) {
    if (!IsUiThread()) return kUiThreadError;
    if (t_paintDepth > 0) return XJS_PLUGIN_ERR_STATE;
    QSharedPointer<PluginEntry> e = EntryOfCtx(ctx);
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (cb && !PluginHasCap(*e, "listPaint")) return XJS_PLUGIN_ERR_PERM;
    e->fnListPaint = cb;
    e->listPaintUser = cb ? user : nullptr;
    return XJS_PLUGIN_OK;
}

void ApiListPaintRepaint(XjsPluginCtx* ctx, XjsWindowToken window) {
    (void)ctx;
    if (!IsUiThread() || t_paintDepth > 0) return;
    if (!Port() || !Port()->HasWindow(window)) return;
    Port()->UpdateWindow(window);
}

/* ---------------- list.paint.input / list.paint.view ---------------- */

int ApiListInputSetCallback(XjsPluginCtx* ctx, XjsListInputCb cb, void* user) {
    if (!IsUiThread()) return kUiThreadError;
    if (t_paintDepth > 0) return XJS_PLUGIN_ERR_STATE;
    QSharedPointer<PluginEntry> e = EntryOfCtx(ctx);
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (cb && !PluginHasCap(*e, "listPaint")) return XJS_PLUGIN_ERR_PERM;
    e->fnListInput = cb;
    e->listInputUser = cb ? user : nullptr;
    if (!cb && Port()) {
        /* 注销时清掉全部窗口上残留的输入框浮层 */
        const QVector<PluginWindowInfo> ws = Port()->Windows();
        for (const PluginWindowInfo& w : ws) Port()->SyncListInputs(w.token, {});
    }
    return XJS_PLUGIN_OK;
}

int ApiListViewSetBlockMode(XjsPluginCtx* ctx, XjsWindowToken window, int on) {
    if (!IsUiThread()) return kUiThreadError;
    QSharedPointer<PluginEntry> e = EntryOfCtx(ctx);
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (!PluginHasCap(*e, "listPaint")) return XJS_PLUGIN_ERR_PERM;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    return Port()->SetListBlockMode(window, on != 0) ? XJS_PLUGIN_OK : XJS_PLUGIN_ERR_STATE;
}

int ApiListViewGetBlockMode(XjsPluginCtx* ctx, XjsWindowToken window) {
    if (!IsUiThread()) return kUiThreadError;
    QSharedPointer<PluginEntry> e = EntryOfCtx(ctx);
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    return Port()->GetListBlockMode(window);
}

XjsApiListPaint kListPaintApi = {
    sizeof(XjsApiListPaint), &ApiListPaintSetCallback, &ApiListPaintRepaint
};
XjsApiListPaintInput kListInputApi = {
    sizeof(XjsApiListPaintInput), &ApiListInputSetCallback
};
XjsApiListPaintView kListViewApi = {
    sizeof(XjsApiListPaintView), &ApiListViewSetBlockMode, &ApiListViewGetBlockMode
};

const pluginapi::QueryBinding kPaintQueries[] = {
    {XJS_API_LIST_PAINT, reinterpret_cast<void*>(&kListPaintApi)},
    {XJS_API_LIST_PAINT_INPUT, reinterpret_cast<void*>(&kListInputApi)},
    {XJS_API_LIST_PAINT_VIEW, reinterpret_cast<void*>(&kListViewApi)},
};

} // namespace

bool PluginHost::HasListPaint() const {
    for (const auto& e : Runtime().Entries()) {
        if (!e || !e->enabled || !e->loaded || !e->manifestOk) continue;
        if (!e->fnListPaint || !e->capabilities.contains(QJsonValue(QStringLiteral("listPaint"))))
            continue;
        return true;
    }
    return false;
}

bool PluginHost::HasListInput() const {
    for (const auto& e : Runtime().Entries()) {
        if (!e || !e->enabled || !e->loaded || !e->manifestOk) continue;
        if (!e->fnListInput || !e->capabilities.contains(QJsonValue(QStringLiteral("listPaint"))))
            continue;
        return true;
    }
    return false;
}

int PluginHost::DispatchListInput(XjsWindowToken window, const XjsListInputEvent& ev) {
    if (!IsUiThread() || t_paintDepth > 0) return 0;
    int consumed = 0;
    for (const auto& e : Runtime().Entries()) {
        if (!e || !e->enabled || !e->loaded || !e->manifestOk) continue;
        if (!e->fnListInput || !e->capabilities.contains(QJsonValue(QStringLiteral("listPaint"))))
            continue;
        if (e->fnListInput(e->listInputUser, window, &ev) != 0) ++consumed;
    }
    return consumed;
}

void PluginHost::BeginListPaintFrame(XjsWindowToken window) {
    if (!window) return;
    t_frames[window].clear();
}

void PluginHost::EndListPaintFrame(XjsWindowToken window) {
    if (!window) return;
    QVector<PluginListInputSpec> specs;
    auto it = t_frames.find(window);
    if (it != t_frames.end()) {
        specs.reserve(int(it->second.size()));
        for (PluginListInputSpec& s : it->second) specs.push_back(std::move(s));
        t_frames.erase(it);
    }
    if (Port() && Port()->HasWindow(window)) Port()->SyncListInputs(window, specs);
}

int PluginHost::PaintList(XjsWindowToken window, int scope, int rowIndex, int rowFileId,
                          QPainter& p, const QRectF& bounds, qreal scrollY, qreal* contentH,
                          bool* viewportLocal) {
    if (!IsUiThread() || t_paintDepth > 0 || bounds.width() <= 0 || bounds.height() <= 0)
        return 0;
    PaintCtx ctx;
    ctx.p = &p;
    ctx.bounds = bounds;
    ctx.scope = scope;
    ctx.rowIndex = rowIndex;
    ctx.rowFileId = rowFileId;
    ctx.window = window;
    ctx.scrollY = scrollY;
    ctx.contentH = contentH;
    ctx.viewportLocalOut = viewportLocal;
    if (viewportLocal) *viewportLocal = false;
    int hit = 0;
    ++t_paintDepth;
    p.save();
    /* 插件坐标系 = 画布左上角原点 (DIP)；画布 = bounds（整块/行矩形），超出部分裁掉。
       这里平移到 bounds 原点并把裁剪限制在画布内 —— 插件 ops 的 x/y 无需知道窗口绝对位置。
       自绘页滚动：裁剪定在视口，再把绘制原点上移 scrollY —— 脚本始终按内容坐标画。 */
    p.translate(bounds.topLeft());
    p.setClipRect(QRectF(0, 0, bounds.width(), bounds.height()), Qt::IntersectClip);
    if (scrollY != 0.0) p.translate(0, -scrollY);
    for (const auto& e : Runtime().Entries()) {
        if (!e || !e->enabled || !e->loaded || !e->manifestOk) continue;
        if (!e->fnListPaint || !e->capabilities.contains(QJsonValue(QStringLiteral("listPaint"))))
            continue;
        /* 每个插件独立 save/restore：脚本未配平的 ClipPush（或漏 ClipPop）不能泄漏到
           下一个插件的绘制状态，也不能吃掉宿主外层的 save 栈。 */
        const int depthBefore = ctx.clipDepth;
        ctx.clipDepth = 0;
        p.save();
        const int r = e->fnListPaint(e->listPaintUser, window, &ctx, &kOps);
        p.restore();
        ctx.clipDepth = depthBefore;
        if (r != 0) ++hit;
    }
    p.restore();
    --t_paintDepth;
    return hit;
}

namespace pluginapi {
const QueryBinding* PaintQueries(int* count) {
    *count = int(sizeof(kPaintQueries) / sizeof(kPaintQueries[0]));
    return kPaintQueries;
}
} // namespace pluginapi

} // namespace xjs
