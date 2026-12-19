#include "xjs_aggregation_preview.h"

namespace xjs {

void AggregationPreviewState::BeginHits() {
    m_tabs.clear();
    m_tabMetrics.clear();
    m_legend.clear();
    m_pie = QRectF();
    m_otherBox = QRectF();
    m_area = QRectF();
}

void AggregationPreviewState::AddTab(const QRectF& rect, int metric) {
    m_tabs.push_back(rect);
    m_tabMetrics.push_back(metric);
}

void AggregationPreviewState::AddLegend(const QRectF& rect, int group) {
    m_legend.push_back({rect, group});
}

void AggregationPreviewState::SetPie(const QRectF& rect, int rowsCap) {
    m_pie = rect;
    m_rowsCap = rowsCap;
}

void AggregationPreviewState::SetOtherBox(const QRectF& rect) {
    m_otherBox = rect;
}

void AggregationPreviewState::SetArea(const QRectF& rect) {
    m_area = rect;
}

int AggregationPreviewState::LegendGroupAt(const QPointF& pt) const {
    for (const LegendRow& row : m_legend)
        if (row.rect.contains(pt)) return row.group;
    return -1;
}

int AggregationPreviewState::TabAt(const QPointF& pt) const {
    for (int i = 0; i < m_tabs.size() && i < m_tabMetrics.size(); ++i)
        if (m_tabs[i].contains(pt)) return m_tabMetrics[i];
    return -1;
}

}   // namespace xjs
