#include "xjs_aggregation_view.h"

#include <algorithm>

namespace xjs {

void AggregationView::SetGroups(std::shared_ptr<const QVector<RowInfo>> rows,
                               const QVector<int>& groupIds) {
    m_rows = std::move(rows);
    m_groupIds = groupIds;
    m_countOf = nullptr;
    m_sizeOf = nullptr;
    m_order.clear();
    m_order.reserve(m_groupIds.size());
    for (int gi = 0; gi < m_groupIds.size(); ++gi) m_order << gi;
    m_expanded.clear();
    m_sortField.clear();
    m_sortAsc = false;
}

void AggregationView::SetGroupSource(const QVector<int>& groupIds,
                                     std::function<int(int)> countOf,
                                     std::function<qlonglong(int)> sizeOf) {
    m_rows.reset();
    m_groupIds = groupIds;
    m_countOf = std::move(countOf);
    m_sizeOf = std::move(sizeOf);
    m_order.clear();
    m_order.reserve(m_groupIds.size());
    for (int gi = 0; gi < m_groupIds.size(); ++gi) m_order << gi;
    m_expanded.clear();
    m_sortField.clear();
    m_sortAsc = false;
}

void AggregationView::SetNodeRows(std::shared_ptr<const QVector<RowInfo>> rows) {
    m_rows = std::move(rows);
    m_countOf = nullptr;
    m_sizeOf = nullptr;
}

void AggregationView::ClearRows() {
    m_rows.reset();
    m_countOf = nullptr;
    m_sizeOf = nullptr;
}

void AggregationView::ClearForFlat() {
    m_rows.reset();
    m_groupIds.clear();
    m_countOf = nullptr;
    m_sizeOf = nullptr;
    m_expanded.clear();
}

void AggregationView::ClearForRebuild() {
    m_rows.reset();
    m_countOf = nullptr;
    m_sizeOf = nullptr;
    m_order.clear();
    m_expanded.clear();
}

void AggregationView::ToggleExpanded(int gi) {
    if (!m_expanded.remove(gi)) m_expanded.insert(gi);
}

void AggregationView::SetSortState(const QString& field, bool asc) {
    m_sortField = field;
    m_sortAsc = asc;
}

void AggregationView::SortByCount(bool asc) {
    std::stable_sort(m_order.begin(), m_order.end(), [&](int a, int b) {
        if (a < 0 || b < 0 || a >= m_groupIds.size() || b >= m_groupIds.size()) return false;
        const int ca = m_countOf ? m_countOf(a) : Rows()[a].childCount;
        const int cb = m_countOf ? m_countOf(b) : Rows()[b].childCount;
        const int cmp = (ca < cb) ? -1 : (ca > cb) ? 1 : 0;
        /* 等值不造逆序：同值组保持引擎给的先后。 */
        return asc ? cmp < 0 : cmp > 0;
    });
}

void AggregationView::SortBySize(bool asc) {
    std::stable_sort(m_order.begin(), m_order.end(), [&](int a, int b) {
        if (a < 0 || b < 0 || a >= m_groupIds.size() || b >= m_groupIds.size()) return false;
        const qlonglong sa = m_sizeOf ? m_sizeOf(a) : Rows()[a].size;
        const qlonglong sb = m_sizeOf ? m_sizeOf(b) : Rows()[b].size;
        const int cmp = (sa < sb) ? -1 : (sa > sb) ? 1 : 0;
        return asc ? cmp < 0 : cmp > 0;
    });
}

}   // namespace xjs
