#pragma once
/*
 * xjs_aggregation_view.h — 聚合树的行源、组号顺序与展开态
 *
 * 【为什么单独成类】平铺聚合与目录树共用一份行源；组号顺序、展开集、排序键
 *   又必须一起回滚/清空。原来六份字段散在宿主，建立、折叠、排序、清空四处
 *   各清一部分，容易漏。收进来后宿主只执行引擎/窗口动作。
 *
 * 【边界】不碰引擎、窗口、选中集、滚动与重绘；Rows() 只读，目录树节点行由
 *   SetNodeRows 单独替换，groupIds/order/expanded/sort 原样保留。
 */
#include <QSet>
#include <QString>
#include <QVector>
#include <functional>
#include <memory>

#include "xjs_row.h"

namespace xjs {

class AggregationView {
public:
    /* 平铺聚合：rows/groupIds 赋值；order 填 0..n-1；expanded/sort 清空。
       rows 是引擎持有的同一份共享行源，视图只引用，不再拷贝整表。 */
    void SetGroups(std::shared_ptr<const QVector<RowInfo>> rows, const QVector<int>& groupIds);

    /* 平铺分组按需视图：只存组号与两条统计取值，不持有 RowInfo 整表；
       行名/大小/时间由引擎组行工厂按需生成。 */
    void SetGroupSource(const QVector<int>& groupIds,
                        std::function<int(int)> countOf,
                        std::function<qlonglong(int)> sizeOf);

    /* 目录树：只替换 rows，其他状态原样保留。 */
    void SetNodeRows(std::shared_ptr<const QVector<RowInfo>> rows);
    /* 目录树节点行改由引擎按节点号现生成：聚合视图只保留组号/顺序/展开态，不再持节点行表。 */
    void ClearRows();

    /* 离开分组视图：清 rows/groupIds/expanded，保留 order/sort。 */
    void ClearForFlat();

    /* 重建索引：清 rows/order/expanded，保留 groupIds/sort。 */
    void ClearForRebuild();

    bool HasGroups() const { return !m_groupIds.isEmpty(); }
    int GroupCount() const { return m_groupIds.size(); }

    const QVector<RowInfo>& Rows() const {
        static const QVector<RowInfo> kEmpty;
        return m_rows ? *m_rows : kEmpty;
    }
    const QVector<int>& Order() const { return m_order; }
    const QSet<int>& Expanded() const { return m_expanded; }
    int ExpandedCount() const { return m_expanded.size(); }
    bool IsExpanded(int gi) const { return m_expanded.contains(gi); }
    void ToggleExpanded(int gi);

    QString SortField() const { return m_sortField; }
    bool SortAsc() const { return m_sortAsc; }
    void SetSortState(const QString& field, bool asc);

    /* 只重排 order；比较键与稳定排序口径由这两条入口统一。 */
    void SortByCount(bool asc);
    void SortBySize(bool asc);

private:
    std::shared_ptr<const QVector<RowInfo>> m_rows;
    std::function<int(int)>     m_countOf;
    std::function<qlonglong(int)> m_sizeOf;
    QVector<int>     m_groupIds;
    QVector<int>     m_order;
    QSet<int>        m_expanded;
    QString          m_sortField;
    bool             m_sortAsc = false;
};

}   // namespace xjs
