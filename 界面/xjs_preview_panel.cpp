#include "xjs_preview_panel.h"

#include <QImage>
#include <QSet>
#include <QtGlobal>

#include <atomic>
#include <utility>

#include "xjs_dims.h"
#include "xjs_app.h"
#include "xjs_crash.h"
#include "xjs_markdown.h"
#include "xjs_preview_service.h"
#include "xjs_search_window.h"

namespace xjs {
namespace {
std::atomic<quint64> s_nextOwner{1};
}

PreviewPanelView::PreviewPanelView() : m_serviceOwner(s_nextOwner.fetch_add(1)) {}

PreviewPanelView::~PreviewPanelView() {
    PreviewService::Instance().Cancel(m_serviceOwner);
}

void PreviewPanelView::ResetScrollState() {
    m_textScroll = 0;
    m_mdScroll = 0;
    m_scrollGrabDy = 0;
    m_scrollDrag = false;
    m_scrollHover = false;   /* 内容换代后不能把上一份的悬停色带进新内容 */
}

void PreviewPanelView::SetScrollValue(int v) {
    if (m_data.isMd) m_mdScroll = v;
    else m_textScroll = v;
}

void PreviewPanelView::SetVisible(bool on) {
    if (m_visible == on) return;
    m_visible = on;
    m_textScroll = 0;
    m_scrollHover = false;
    m_scrollDrag = false;
    m_resizerHover = false;
    if (!on) Invalidate();
}

void PreviewPanelView::Invalidate() {
    m_key = 0;
    m_moreKey = 0;
    m_moreWant = false;
    m_scrollDrag = false;
    m_scrollHover = false;
    PreviewService::Instance().Cancel(m_serviceOwner);
}

int PreviewPanelView::FileId(const XjsSearchWindow& w) const {
    if (!m_visible) return -1;
    if (m_locked && m_lockFile >= 0) return m_lockFile;
    if (w.SelCount() > 1) return -1;
    const int row = w.SelectedRows().isEmpty() ? -1 : *w.SelectedRows().constBegin();
    return w.FileIdOfRow(row);
}

void PreviewPanelView::Prepare(XjsSearchWindow& w) {
    if (!m_visible) return;

    const int fid = w.PreviewFileId();
    if (m_plugin && fid == m_pluginFile) return;
    if (m_plugin) {
        m_plugin = false;
        m_pluginReq = 0;
        m_pluginFile = -1;
        m_pluginImage = QImage();
        m_pluginText.clear();
    }

    /* 文本续载块：结果按专属 key 取，接进当前内容后换回原 key。
       换代（换文件/清空）期间到达的旧块直接丢。 */
    if (m_moreKey) {
        PreviewLoadResult more;
        if (PreviewService::Instance().TakeResult(m_serviceOwner, m_moreKey, &more)) {
            const quint64 moreKey = m_moreKey;
            m_moreKey = 0;
            if (m_fid >= 0 && more.data.rd.valid && more.data.rd.fileId == m_fid) {
                const quint64 base = m_key;
                m_key = moreKey;
                ApplyResult(w, std::move(more), true);
                m_key = base;
            }
        }
    }

    if (m_moreKey && !PreviewService::Instance().Pending(m_serviceOwner, m_moreKey)) m_moreKey = 0;

    /* 滚到底触发的下一块：文本/日志/Markdown 同理，5MB 一块续到文件尾。
       先清 m_moreWant 再判条件：内容已经到底（hasMore 为假）时不能把待发标志留成永真，
       否则 Pending() 恒真，宿主预览轮询会一直以最高频重绘。 */
    if (m_moreWant && !m_moreKey) {
        m_moreWant = false;
        if (m_data.hasMore && m_data.isText && !m_data.lines.isEmpty()) {
            PreviewLoadRequest more;
            more.rd = m_data.rd;
            more.offset = m_data.nextOffset;
            more.append = true;
            more.key = m_key ^ (quint64(m_data.nextOffset) * 2 + 1) ^ 0x9E3779B97F4A7C15ull;
            if (more.key == m_key) more.key ^= 0x5bd1e995;
            m_moreKey = more.key;
            m_data.loadingMore = true;
            PreviewService::Instance().Request(m_serviceOwner, std::move(more));
        }
    }

    const int prevFid = m_fid;
    if (fid != m_fid) {
        m_fid = fid;
        m_rot = 0;
        m_zoom = 0;
        m_moreKey = 0;
        m_moreWant = false;
    }
    if (fid < 0 || w.SelCount() > 1) {
        const bool 原有内容 = m_data.hasFile || m_key != 0 || m_moreKey != 0 || m_moreWant;
        m_data = PreviewData();
        m_key = 0;
        m_moreKey = 0;
        m_moreWant = false;
        if (原有内容) ++m_ver;
        ResetScrollState();
        PreviewService::Instance().Cancel(m_serviceOwner);
        return;
    }
    RowInfo rd = w.Eng().Row(fid);
    if (!rd.valid) {
        const bool 原有内容 = m_data.hasFile || m_key != 0 || m_moreKey != 0 || m_moreWant;
        m_data = PreviewData();
        m_key = 0;
        m_moreKey = 0;
        m_moreWant = false;
        if (原有内容) ++m_ver;
        ResetScrollState();
        PreviewService::Instance().Cancel(m_serviceOwner);
        return;
    }
    /* 目录子项数量 = O(子树行数) 的整棵子树遍历；只在预览换文件时查一次。
       列表行不再预取该值（见 Engine::Row），同一文件 Prepare 重入时沿用已查结果。
       盘符不是普通目录，整盘子树遍历代价极高（且旧行为本来就不显示子项数量），跳过。 */
    if (rd.isDir && !rd.isDrive) {
        if (m_data.rd.fileId == fid && m_data.rd.childCount >= 0)
            rd.childCount = m_data.rd.childCount;
        else
            rd.childCount = w.Eng().ChildrenCount(fid);
    }

    const Layout& L = w.CurrentLayout();
    const qreal bodyW = L.preview.width() - dims::kPreviewResizerW;
    const qreal contentH = L.statusbar.top() - (L.preview.top() + dims::kPreviewHeadH);
    const quint64 key = (quint64(fid) << 32) ^ quint64(int(bodyW)) ^ (quint64(int(contentH)) << 16);

    PreviewLoadResult res;
    if (PreviewService::Instance().TakeResult(m_serviceOwner, key, &res)) {
        m_key = key;
        ApplyResult(w, std::move(res));
        return;
    }
    if (key == m_key) return;

    m_key = key;
    ++m_ver;   /* 换目标：先让宿主刷一帧“加载中”，不等结果落地 */
    ResetScrollState();
    /* 缩放是相对原图的绝对比例，不因面板宽高变化复位（参照 s_imgZoom "绝对比例不随布局漂移"）；
       只有换文件（fid 变）才回适应 */

    PreviewData d;
    if (fid == prevFid) d = m_data;
    d.rd = rd;
    d.hasFile = true;
    m_data = std::move(d);

    PreviewLoadRequest req;
    req.rd = rd;
    req.bodyW = int(bodyW);
    req.contentH = int(contentH);
    req.key = key;
    CrashSetPhase("preview.request");
    PreviewService::Instance().Request(m_serviceOwner, std::move(req));
}

bool PreviewPanelView::Pending() const {
    if (m_moreWant) return true;   /* 等主循环进来把下一块请求发出去 */
    if (m_moreKey) return PreviewService::Instance().Pending(m_serviceOwner, m_moreKey);
    return PreviewService::Instance().Pending(m_serviceOwner, m_key);
}

void PreviewPanelView::ApplyResult(XjsSearchWindow& w, PreviewLoadResult&& res, bool append) {
    if (res.key != m_key) return;
    PreviewData d = std::move(res.data);
    if (append) {
        /* 续载只回传本块；上一块末行是半行时先与首段合并，再整块追加。 */
        if (!m_data.hasFile || !m_data.isText || !d.isText ||
            d.rd.fileId != m_data.rd.fileId) return;
        QStringList add = d.lines;
        if (m_data.tailOpen && !add.isEmpty()) {
            if (add.first().isEmpty()) add.removeFirst();
            else m_data.lines.last() += add.takeFirst();
        }
        m_data.lines += add;
        m_data.tailOpen = d.tailOpen;
        m_data.nextOffset = d.nextOffset;
        m_data.hasMore = d.hasMore;
        m_data.capReached = d.capReached;
        m_data.loadingMore = false;
        ++m_ver;
        return;
    }
    if (d.isMd) {
        const Layout& L = w.CurrentLayout();
        const qreal bodyW = L.preview.width() - dims::kPreviewResizerW;
        const qreal contentW = qMax<qreal>(40, bodyW - 30);
        d.mdHeight = BuildMarkdown(d.lines, contentW, d.mdLines, d.mdBgs, w.SkinColors());
    }
    m_data = std::move(d);
    ++m_ver;
}

void PreviewPanelView::RebuildMarkdown(XjsSearchWindow& w) {
    if (!m_data.isMd || m_data.lines.isEmpty()) return;
    const Layout& L = w.CurrentLayout();
    const qreal bodyW = L.preview.width() - dims::kPreviewResizerW;
    const qreal contentW = qMax<qreal>(40, bodyW - 30);
    m_data.mdHeight = BuildMarkdown(m_data.lines, contentW, m_data.mdLines, m_data.mdBgs, w.SkinColors());
    ++m_ver;
}

int PreviewPanelView::CommandAt(const QPointF& pt, const XjsSearchWindow& w) const {
    const Layout& L = w.CurrentLayout();
    if (!m_visible || !L.preview.contains(pt)) return 0;
    const QRectF body(L.preview.left() + dims::kPreviewResizerW, L.preview.top(),
                      L.preview.width() - dims::kPreviewResizerW, L.preview.height());
    const qreal top = L.preview.top() + 8;
    const QRectF lockB(body.right() - 96, top, 24, 24);
    const QRectF maxB(body.right() - 68, top, 24, 24);
    const QRectF closeB(body.right() - 40, top, 24, 24);
    if (closeB.contains(pt)) return 1;
    if (maxB.contains(pt)) return 2;
    if (lockB.contains(pt)) return 3;

    w.SetAggChartPick(-1);
    const Engine& eng = w.Eng();
    if (eng.SqlAggregate() && eng.SqlGroupCount() > 0 && !m_data.hasFile && w.SelCount() <= 1) {
        if (w.AggChartOtherBoxAt(pt)) return 25;
        const int tab = w.AggChartTabAt(pt);
        if (tab >= 0) return 21 + tab;
        const int lg = w.AggChartLegendGroupAt(pt);
        if (lg >= 0) { w.SetAggChartPick(lg); return 13; }
        const int pg = w.AggChartPieGroupAt(pt);
        if (pg >= 0) { w.SetAggChartPick(pg); return 13; }
        if (w.AggChartAreaAt(pt)) return 26;
    }

    /* 与 Render 同一套 16px 安全边：命中矩形必须和实际画出的按钮逐像素对齐
       （曾用 left+14/右缘到 body.right 的旧口径：命中区比绘制宽 18px，点右留白误触「打开」、
       点按钮左缘 7px 没反应）。 */
    const qreal px = body.left() + 16;
    const qreal pw = body.right() - 16 - px;
    const qreal fbY = L.statusbar.top() - 44;
    const qreal bw3 = (pw - 8) / 2;
    const QRectF locate(px, fbY, bw3, 34);
    const QRectF open(px + bw3 + 8, fbY, pw - (bw3 + 8), 34);
    if (locate.contains(pt)) return 7;
    if (open.contains(pt)) return 8;

    const PreviewData& d = m_data;
    if (d.hasFile && d.rd.isDrive) {
        const qreal cy = L.preview.top() + dims::kPreviewHeadH + 14;
        const qreal y = cy + qMax<qreal>(56, 48) + 10 + 16 + 64;
        if (QRectF(body.right() - 60, y + 24 + 2, 44, 20).contains(pt)) return 4;
        const qreal by = y + 96 + 8;
        const qreal bw2 = (pw - 8) / 2;
        if (QRectF(px, by, bw2, 32).contains(pt)) return 5;
        if (QRectF(px + bw2 + 8, by, pw - bw2 - 8, 32).contains(pt)) return 6;
    }
    if (d.hasFile && d.isImage && !d.isAudio && !d.isVideo && !d.image.isNull()) {
        const QRectF imgArea(body.left(), L.preview.top() + dims::kPreviewHeadH, body.width(),
                             fbY - (L.preview.top() + dims::kPreviewHeadH));
        if (imgArea.contains(pt)) return 9;
    }
    return 0;
}

bool PreviewPanelView::ResizerHit(const QPointF& pt, const XjsSearchWindow& w) const {
    if (!m_visible) return false;
    const Layout& L = w.CurrentLayout();
    const qreal lineL = L.preview.left();
    const qreal lineR = lineL + dims::kPreviewResizerW;
    return pt.x() >= lineL - dims::kPreviewResizerHitPad &&
           pt.x() <= lineR + dims::kPreviewResizerHitPad &&
           pt.y() >= L.preview.top() && pt.y() <= L.preview.bottom();
}

bool PreviewPanelView::ScrollbarGeom(const XjsSearchWindow& w, ScrollGeom* g) const {
    if (!g || !m_visible || !m_data.hasFile || (!m_data.isText && !m_data.isMd)) return false;
    const Layout& L = w.CurrentLayout();
    const QRectF body(L.preview.left() + dims::kPreviewResizerW, L.preview.top(),
                      L.preview.width() - dims::kPreviewResizerW, L.preview.height());
    const qreal cy = L.preview.top() + dims::kPreviewHeadH + 14;
    qreal contentBottom = L.statusbar.top() - 52;
    qreal viewH = contentBottom - cy;
    int maxScroll = 0;
    qreal contentH = 0;

    if (m_data.isMd) {
        contentH = m_data.mdHeight;
        if (contentH <= viewH) return false;
        maxScroll = qMax(0, int(contentH - viewH));
    } else {
        contentBottom -= (m_data.hasMore || m_data.capReached) ? 18 : 0;
        viewH = contentBottom - cy;
        const int vis = qMax(1, int(viewH / dims::kPreviewTextLineH));
        maxScroll = qMax(0, m_data.lines.size() - vis);
        contentH = qreal(m_data.lines.size()) * dims::kPreviewTextLineH;
    }
    if (viewH <= 0 || maxScroll <= 0 || contentH <= viewH) return false;

    const int scroll = qBound(0, Scroll(), maxScroll);
    /* 轨带 = 内容右缘到面板右缘的 16px 保险带，thumb 在其中居中（参照无轨带，只画 thumb） */
    const QRectF track(body.right() - 16, cy, 16, viewH);
    const qreal thumbH = qMin<qreal>(viewH, qMax<qreal>(dims::kScrollThumbMin,
                                                        viewH * viewH / contentH));
    const qreal thumbY = track.top() + (track.height() - thumbH) *
                                          (qreal(scroll) / qMax(1, maxScroll));
    g->track = track;
    g->thumb = QRectF(track.left() + (track.width() - dims::kScrollThumbW) / 2.0,
                      thumbY, dims::kScrollThumbW, thumbH);
    g->maxScroll = maxScroll;
    g->viewH = viewH;
    return true;
}

bool PreviewPanelView::ScrollbarHoverAt(const QPointF& pt, const XjsSearchWindow& w) const {
    ScrollGeom g;
    if (!ScrollbarGeom(w, &g)) return false;
    return g.track.adjusted(-4, 0, 4, 0).contains(pt);
}

int PreviewPanelView::ScrollbarTrackDir(const QPointF& pt, const XjsSearchWindow& w) const {
    ScrollGeom g;
    if (!ScrollbarGeom(w, &g) || !g.track.adjusted(-4, 0, 4, 0).contains(pt)) return 0;
    if (g.thumb.adjusted(0, -2, 0, 2).contains(pt)) return 0;
    return pt.y() < g.thumb.center().y() ? -1 : 1;
}

bool PreviewPanelView::ScrollbarPageFromTrack(int dir, const QPointF& pt, const XjsSearchWindow& w) {
    if (!dir) return false;
    ScrollGeom g;
    if (!ScrollbarGeom(w, &g) || !g.track.adjusted(-4, 0, 4, 0).contains(pt)) return false;
    /* thumb 已行进到指针下方 = 不能再按“轨道空白”继续翻页 */
    if (g.thumb.adjusted(0, -2, 0, 2).contains(pt)) return false;
    return PageBy(dir, w);
}

bool PreviewPanelView::PageBy(int dir, const XjsSearchWindow& w) {
    if (!dir) return false;
    ScrollGeom g;
    if (!ScrollbarGeom(w, &g)) return false;
    const int page = m_data.isMd ? qMax(1, int(g.viewH))
                                 : qMax(1, int(g.viewH / dims::kPreviewTextLineH));
    const int before = Scroll();
    const int next = qBound(0, before + dir * page, g.maxScroll);
    if (next == before) {   /* 已在尽头：让轨道连发自行停掉，不空转重绘 */
        if (m_data.hasMore) m_moreWant = true;
        return false;
    }
    SetScrollValue(next);
    if (next >= g.maxScroll && m_data.hasMore) m_moreWant = true;
    return true;
}

bool PreviewPanelView::ScrollbarPress(const QPointF& pt, const XjsSearchWindow& w) {
    ScrollGeom g;
    if (!ScrollbarGeom(w, &g) || !g.track.adjusted(-4, 0, 4, 0).contains(pt)) return false;
    m_scrollHover = true;
    if (g.thumb.adjusted(0, -2, 0, 2).contains(pt)) {
        m_scrollDrag = true;
        m_scrollGrabDy = pt.y() - g.thumb.top();
        return true;
    }
    ScrollbarPageFromTrack(pt.y() < g.thumb.center().y() ? -1 : 1, pt, w);
    return true;
}

void PreviewPanelView::ScrollbarDragTo(const QPointF& pt, const XjsSearchWindow& w) {
    if (!m_scrollDrag) return;
    ScrollGeom g;
    if (!ScrollbarGeom(w, &g)) {
        m_scrollDrag = false;
        return;
    }
    const qreal span = g.track.height() - g.thumb.height();
    if (span <= 0) return;
    const qreal top = qBound(g.track.top(), pt.y() - m_scrollGrabDy, g.track.top() + span);
    const int next = int((top - g.track.top()) / span * g.maxScroll + 0.5);
    SetScrollValue(qBound(0, next, g.maxScroll));
    if (Scroll() >= g.maxScroll && m_data.hasMore) m_moreWant = true;
}

void PreviewPanelView::ScrollbarRelease() {
    m_scrollDrag = false;
    m_scrollGrabDy = 0;
}

void PreviewPanelView::ScrollBy(int lines, const XjsSearchWindow& w) {
    const Layout& L = w.CurrentLayout();
    const qreal contentBottom = L.statusbar.top() - 52;
    const qreal top = L.preview.top() + dims::kPreviewHeadH + 14;
    if (m_data.isMd) {
        const qreal viewH = qMax<qreal>(40, contentBottom - top);
        const int maxScroll = qMax(0, int(m_data.mdHeight - viewH));
        SetScrollValue(qBound(0, m_mdScroll + int(lines * 60), maxScroll));
        if (m_mdScroll >= maxScroll && m_data.hasMore) m_moreWant = true;
        return;
    }
    const int vis = qMax(1, int((contentBottom - ((m_data.hasMore || m_data.capReached) ? 18 : 0) - top) /
                                dims::kPreviewTextLineH));
    const int maxScroll = qMax(0, m_data.lines.size() - vis);
    SetScrollValue(qBound(0, m_textScroll + lines, maxScroll));
    if (m_textScroll >= maxScroll && m_data.hasMore) m_moreWant = true;
}

void PreviewPanelView::Rotate(int quarterDelta) {
    m_rot = ((m_rot + quarterDelta * 90) % 360 + 360) % 360;
    m_key = 0;
}

void PreviewPanelView::ZoomBy(int dir) {
    if (!ImageActive()) return;
    /* 同参照 XjsPreviewWheel：适应态（0 哨兵）从当前适配比例起步，每格 ×1.25，
       范围 5%~400%（绝对比例，不随布局漂移；换文件复位适应） */
    qreal z = m_zoom > 0 ? m_zoom : (m_fitBase > 0 ? m_fitBase : 1.0);
    z = dir > 0 ? z * 1.25 : z / 1.25;
    if (z > 4.0) z = 4.0;
    if (z < 0.05) z = 0.05;
    m_zoom = z;
}

void PreviewPanelView::ReleaseBuffers() {
    if (m_plugin) return;   /* 插件接管中：内容归插件，别替它清 */
    m_data = PreviewData();
    m_key = 0;
    m_moreKey = 0;
    m_moreWant = false;
    ResetScrollState();
}

void PreviewPanelView::PluginBegin(XjsSearchWindow& w, int requestId, int fileId) {
    m_plugin = true;
    m_pluginReq = requestId;
    m_pluginFile = fileId;
    m_pluginImage = QImage();
    m_pluginText.clear();
    m_key = 0;
    m_moreKey = 0;
    m_moreWant = false;
    ResetScrollState();
    PreviewService::Instance().Cancel(m_serviceOwner);
    PreviewData d;
    d.rd = w.Eng().Row(fileId);
    d.hasFile = d.rd.valid;
    m_data = std::move(d);
}

void PreviewPanelView::PluginEnd() {
    if (!m_plugin) return;
    m_plugin = false;
    m_pluginReq = 0;
    m_pluginFile = -1;
    m_pluginImage = QImage();
    m_pluginText.clear();
    m_data = PreviewData();
    m_key = 0;
    m_moreKey = 0;
    m_moreWant = false;
    ResetScrollState();
    PreviewService::Instance().Cancel(m_serviceOwner);
}

void PreviewPanelView::PluginSetImage(XjsSearchWindow& w, int requestId, const QImage& img) {
    if (!m_plugin || requestId != m_pluginReq || img.isNull()) return;
    m_pluginImage = img;
    PreviewData d = m_data;
    if (!d.hasFile) {
        d.rd = w.Eng().Row(m_pluginFile);
        d.hasFile = d.rd.valid;
    }
    d.image = img;
    d.isImage = true;
    d.isText = false;
    d.isMd = false;
    d.tooBig = false;
    d.hasMore = false;
    d.capReached = false;
    m_data = std::move(d);
    m_key = 0;
    m_zoom = 0;
    ResetScrollState();
}

void PreviewPanelView::PluginSetText(XjsSearchWindow& w, int requestId, const QString& text) {
    if (!m_plugin || requestId != m_pluginReq) return;
    m_pluginText = text;
    PreviewData d = m_data;
    if (!d.hasFile) {
        d.rd = w.Eng().Row(m_pluginFile);
        d.hasFile = d.rd.valid;
    }
    d.image = QImage();
    d.isImage = false;
    d.isMd = false;
    d.tooBig = false;
    d.hasMore = false;
    d.capReached = false;
    d.isText = true;
    d.lines = text.split(QLatin1Char('\n'));
    m_data = std::move(d);
    ResetScrollState();
    m_key = 0;
}

} // namespace xjs
