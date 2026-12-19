#pragma once
/*
 * xjs_aggregation_preview.h — 预览区分组统计的状态与命中区
 *
 * 【为什么单独成类】分组图表的指标、包含其他、树展开快照、悬停组、饼/图例/口径钮
 *   命中矩形原来全部散在 XjsSearchWindow 里，渲染帧边画边写、悬停与点击各读一份。
 *   收进来后窗口只负责“画到哪里”，命中循环与状态保存只有这一份。
 *
 * 【边界】不读引擎、不构建聚合切片、不绘制、不重绘；饼图分组判定仍留窗口
 *   （需要 Eng() 与 BuildAggSlices），本类只提供饼矩形与行数上限。
 */
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QVector>

namespace xjs {

class AggregationPreviewState {
public:
    struct LegendRow {
        QRectF rect;
        int group = -1;
    };

    int  Metric() const { return m_metric; }
    void SetMetric(int metric) { m_metric = metric; }

    bool IncludeOther() const { return m_includeOther; }
    void ToggleIncludeOther() { m_includeOther = !m_includeOther; }

    int  ExpandedCount() const { return m_expandedCount; }
    void SetExpandedCount(int count) { m_expandedCount = count; }
    void SetExpandedGroups(const QSet<int>& groups) { m_expandedGroups = groups; }
    bool GroupExpanded(int group) const { return group >= 0 && m_expandedGroups.contains(group); }

    int  HoverGroup() const { return m_hoverGroup; }
    void SetHoverGroup(int group) { m_hoverGroup = group; }

    QRectF Pie() const { return m_pie; }
    int    RowsCap() const { return m_rowsCap; }

    /* 渲染帧开始记账：只清命中区，不动口径/展开/悬停。 */
    void BeginHits();
    void AddTab(const QRectF& rect, int metric);
    void AddLegend(const QRectF& rect, int group);
    void SetPie(const QRectF& rect, int rowsCap);
    void SetOtherBox(const QRectF& rect);
    void SetArea(const QRectF& rect);

    int  LegendGroupAt(const QPointF& pt) const;
    int  TabAt(const QPointF& pt) const;
    bool OtherBoxAt(const QPointF& pt) const { return m_otherBox.contains(pt); }
    bool AreaAt(const QPointF& pt) const { return m_area.contains(pt); }

    int  Pick() const { return m_pick; }
    void SetPick(int group) const { m_pick = group; }

private:
    int      m_metric = -1;
    bool     m_includeOther = false;
    int      m_expandedCount = 0;
    QSet<int> m_expandedGroups;
    int      m_hoverGroup = -1;
    QRectF   m_pie;
    QVector<LegendRow> m_legend;
    QVector<QRectF>    m_tabs;
    QVector<int>       m_tabMetrics;
    QRectF   m_otherBox;
    QRectF   m_area;
    int      m_rowsCap = 2;
    mutable int m_pick = -1;
};

}   // namespace xjs
