#pragma once
#include <QVector>
#include <QtGlobal>
#include "xjs_sidebar_model.h"

namespace xjs {

/* 搜索窗插件侧栏的一整块视图态：
   模型 / 纵向滚动 / thumb 拖拽 / 右缘拖宽 / 拖入落点 / 六种悬停。
   只存值，不取布局、不算几何；内容高、thumb 矩形、命中仍归 XjsSearchWindow。 */
class SearchSidebarState {
public:
    using GroupList = QVector<PluginSidebarGroup>;

    void SetGroups(const GroupList& groups) { m_groups = groups; }
    const GroupList& Groups() const { return m_groups; }

    qreal Scroll() const { return m_scroll; }
    void SetScroll(qreal v) { m_scroll = v; }
    void ClampScroll(qreal max) {
        if (m_scroll > max) m_scroll = max;
        if (m_scroll < 0) m_scroll = 0;
    }

    bool ThumbDragging() const { return m_thumbDrag; }
    qreal ThumbGrab() const { return m_thumbGrab; }
    void BeginThumbDrag(qreal grab) {
        m_thumbDrag = true;
        m_thumbGrab = grab;
    }
    bool EndThumbDrag() {
        const bool was = m_thumbDrag;
        m_thumbDrag = false;
        return was;
    }

    bool ResizerHover() const { return m_resizerHover; }
    void SetResizerHover(bool on) { m_resizerHover = on; }
    bool Resizing() const { return m_resizing; }
    void SetResizing(bool on) { m_resizing = on; }

    void SetDropState(bool armed, int group, int item) {
        if (m_dropArmed == armed && m_dropGroup == group && m_dropItem == item) return;
        m_dropArmed = armed;
        m_dropGroup = group;
        m_dropItem = item;
    }
    bool DropArmed() const { return m_dropArmed; }
    int DropGroup() const { return m_dropGroup; }
    int DropItem() const { return m_dropItem; }

    void SetHover(int group, int item, int head,
                  bool close, bool cta, bool thumb) {
        m_hoverGroup = group;
        m_hoverItem = item;
        m_hoverHead = head;
        m_hoverClose = close;
        m_hoverCta = cta;
        m_hoverThumb = thumb;
    }
    void ClearHover() {
        m_resizerHover = false;
        m_hoverGroup = m_hoverItem = m_hoverHead = -1;
        m_hoverClose = m_hoverCta = m_hoverThumb = false;
    }
    int HoverGroup() const { return m_hoverGroup; }
    int HoverItem() const { return m_hoverItem; }
    int HoverHead() const { return m_hoverHead; }
    bool HoverClose() const { return m_hoverClose; }
    bool HoverCta() const { return m_hoverCta; }
    bool HoverThumb() const { return m_hoverThumb; }

private:
    GroupList m_groups;
    qreal  m_scroll = 0;
    bool   m_thumbDrag = false;
    qreal  m_thumbGrab = 0;
    bool   m_resizerHover = false;
    bool   m_resizing = false;
    bool   m_dropArmed = false;
    int    m_dropGroup = -1;
    int    m_dropItem = -1;
    int    m_hoverGroup = -1;
    int    m_hoverItem = -1;
    int    m_hoverHead = -1;
    bool   m_hoverClose = false;
    bool   m_hoverCta = false;
    bool   m_hoverThumb = false;
};

} // namespace xjs
