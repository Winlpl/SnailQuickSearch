#pragma once
/*
 * xjs_preview_panel.h — 搜索窗预览面板的视图状态（M5 试点边界）
 *
 * 【职责】预览面板自己的可见/宽度/锁定/滚动/旋转/缩放/悬停/命中/装载世代；
 *        图片、文本、Markdown、驱动器卡的绘制仍在 xjs_preview.cpp，由本类入口。
 * 【不读盘】文件读取、图片解码、文本截断全部在 应用/PreviewService。
 * 【不反向依赖】XjsSearchWindow 只作为布局/选择/引擎的只读上下文传入。
 */
#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QString>

#include "xjs_preview_types.h"

class QPainter;

namespace xjs {

class XjsSearchWindow;
struct Layout;
struct Skin;
struct PreviewLoadResult;

class PreviewPanelView {
public:
    PreviewPanelView();
    ~PreviewPanelView();

    PreviewPanelView(const PreviewPanelView&) = delete;
    PreviewPanelView& operator=(const PreviewPanelView&) = delete;

    void SetVisible(bool on);
    bool Visible() const { return m_visible; }
    void SetWidth(int w) { m_width = w; }
    int  Width() const { return m_width; }
    bool Locked() const { return m_locked; }
    void ToggleLock() { m_locked = !m_locked; }
    int  LockFile() const { return m_lockFile; }
    bool Dragging() const { return m_dragging; }
    void SetDragging(bool on) { m_dragging = on; }
    int  Hover() const { return m_hoverCmd; }
    void SetHover(int cmd) { m_hoverCmd = cmd; }
    /* 分隔条悬停：只负责画线亮起，与面板内按钮的 Hover 命令号分开 */
    bool ResizerHover() const { return m_resizerHover; }
    void SetResizerHover(bool on) { m_resizerHover = on; }

    int  FileId(const XjsSearchWindow& w) const;
    bool ImageActive() const { return m_data.isImage && !m_data.image.isNull(); }
    const PreviewData& Data() const { return m_data; }
    int  Scroll() const { return m_data.isMd ? m_mdScroll : m_textScroll; }
    int  Rot() const { return m_rot; }
    qreal Zoom() const { return m_zoom; }
    /* 适应比例（渲染帧现算，滚轮起步用）与缩放同参照 xjs_preview.cpp:1615-1616：
       m_zoom 0=适应哨兵，>0=相对原图的绝对比例 0.05~4；绝对比例不随面板布局漂移 */
    qreal FitBase() const { return m_fitBase; }
    void SetFitBase(qreal b) { m_fitBase = b; }

    /* 文本/Markdown 内容超视口时的右缘滚动条：几何、渲染、命中、拖动同源 */
    struct ScrollGeom {
        QRectF track;
        QRectF thumb;
        int    maxScroll = 0;
        qreal  viewH = 0;
    };
    bool ScrollbarGeom(const XjsSearchWindow& w, ScrollGeom* g) const;
    bool ScrollbarHoverAt(const QPointF& pt, const XjsSearchWindow& w) const;
    int  ScrollbarTrackDir(const QPointF& pt, const XjsSearchWindow& w) const;
    bool ScrollbarPageFromTrack(int dir, const QPointF& pt, const XjsSearchWindow& w);
    bool ScrollbarPress(const QPointF& pt, const XjsSearchWindow& w);
    void ScrollbarDragTo(const QPointF& pt, const XjsSearchWindow& w);
    void ScrollbarRelease();
    bool ScrollbarDragging() const { return m_scrollDrag; }
    bool ScrollbarHover() const { return m_scrollHover; }
    void SetScrollbarHover(bool on) { m_scrollHover = on; }

    void Prepare(XjsSearchWindow& w);
    bool Pending() const;
    void Invalidate();
    void ApplyResult(XjsSearchWindow& w, PreviewLoadResult&& res, bool append = false);
    /* 本窗换肤后按当前皮肤重排内存中已有的 Markdown 行（不重读磁盘），清除旧皮肤烘焙色 */
    void RebuildMarkdown(XjsSearchWindow& w);
    /* 释放预览内容（隐藏到托盘/最小化时调用；保留选中与缩放，显示后按需重载）。 */
    void ReleaseBuffers();

    void Render(QPainter& p, const Layout& L, const Skin& s, XjsSearchWindow& w);
    int  CommandAt(const QPointF& pt, const XjsSearchWindow& w) const;
    bool ResizerHit(const QPointF& pt, const XjsSearchWindow& w) const;
    void ScrollBy(int lines, const XjsSearchWindow& w);
    bool PageBy(int dir, const XjsSearchWindow& w);   /* 键盘翻页：Markdown 按视口像素、文本按可显行数 */
    void Rotate(int quarterDelta);
    void ZoomBy(int dir);

    void PluginBegin(XjsSearchWindow& w, int requestId, int fileId);
    void PluginEnd();
    void PluginSetImage(XjsSearchWindow& w, int requestId, const QImage& img);
    void PluginSetText(XjsSearchWindow& w, int requestId, const QString& text);
    bool PluginActive() const { return m_plugin; }
    int  PluginRequest() const { return m_pluginReq; }
    int  PluginFile() const { return m_pluginFile; }
    const QImage& PluginImage() const { return m_pluginImage; }

    quint64 ServiceOwner() const { return m_serviceOwner; }
    quint64 Key() const { return m_key; }   /* 预览目标身份：轨道连发跨内容换代时用它自停 */
    /* 内容版本号：真正落地新内容（含续载/换文件/清空）递增；宿主轮询据此判断是否有变化 */
    quint64 Version() const { return m_ver; }

private:
    void ResetData();
    void ResetScrollState();
    void SetScrollValue(int v);

    bool     m_visible = false;
    bool     m_locked = false;
    int      m_lockFile = -1;
    int      m_width = 400;
    int      m_textScroll = 0;
    int      m_mdScroll = 0;
    bool     m_scrollHover = false;
    bool     m_scrollDrag = false;
    qreal    m_scrollGrabDy = 0;
    int      m_rot = 0;
    int      m_fid = -1;
    qreal    m_zoom = 0;
    qreal    m_fitBase = 0;   /* 渲染帧现算的适应比例（同类同源 s_imgBase） */
    bool     m_dragging = false;
    int      m_hoverCmd = 0;
    bool     m_resizerHover = false;
    quint64  m_key = 0;
    quint64  m_ver = 0;   /* 内容版本号（宿主轮询判断「有没有变化」，避免无进展时空转重绘） */
    /* 文本续载：m_moreWant=已滚到底、等发起下一块；m_moreKey=在途块的结果键 */
    quint64  m_moreKey = 0;
    bool     m_moreWant = false;
    PreviewData m_data;

    bool     m_plugin = false;
    int      m_pluginReq = 0;
    int      m_pluginFile = -1;
    QImage   m_pluginImage;
    QString  m_pluginText;

    quint64  m_serviceOwner = 0;
};

} // namespace xjs
