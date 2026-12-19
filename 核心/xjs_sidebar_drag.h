#pragma once
/*
 * xjs_sidebar_drag.h — 插件侧栏标题按拖换序
 *
 * 【为什么单独成类】标题按下待定、越过 4px 才落成拖动、拖动后按下点要跟手，
 *   松开时又要先取“拖没拖/拖的哪个键”快照再清态。三份状态原来散在宿主，
 *   收进来后阈值与跟手点只有一个入口。
 *
 * 【边界】不碰侧栏、不调换序/重绘；只记键、点与 4px 状态。
 */
#include <QPointF>
#include <QString>

namespace xjs {

class SidebarDrag {
public:
    void Begin(const QString& key, const QPointF& pt);
    /* 清键与拖动标志；按下点保留（原实现如此）。 */
    void Clear();

    bool Active() const { return !m_key.isEmpty(); }
    bool Dragging() const { return m_dragOn; }
    const QString& Key() const { return m_key; }
    const QPointF& Point() const { return m_pt; }

    /* 未拖动时按曼哈顿距离 > 4px 起拖；起拖后每次把点更新到当前指针。 */
    bool UpdateDrag(const QPointF& pt);

private:
    QString m_key;
    QPointF m_pt;
    bool    m_dragOn = false;
};

}   // namespace xjs
