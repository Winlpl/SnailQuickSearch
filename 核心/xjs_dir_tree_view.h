#pragma once
/*
 * xjs_dir_tree_view.h — 目录树这一档的完整状态（树 + 展开集 + 可见成员 + 排序 + 计数）
 *
 * 【为什么单独成类】目录树不是只有 `DirTree` 一张节点表：展开键、可见成员映射、
 *   是否处于目录树档、树内排序键/方向、状态栏两个计数必须一起归零/保留。
 *   原来八份字段散在宿主，三种清场路径各清一部分，最容易漏的是成员映射与展开集。
 *
 * 【边界】仍是数据与状态：不碰引擎、窗口、选中、滚动、重绘；Build/SortChildren
 *   由宿主调 Tree() 执行，可见行由宿主 Collect 后写 Members()。
 */
#include <QHash>
#include <QSet>
#include <QString>

#include "xjs_dir_tree.h"

namespace xjs {

class DirTreeView {
public:
    /* 每轮搜索先归零：树容量归还、展开清空、排序未定、计数归零；成员映射刻意不动
       （没建树时不会被读到，保持原宿主行为）。 */
    void ResetForSearch();

    /* 离开分组视图：树容量归还 + 成员映射清空；其余状态由下一轮 ResetForSearch 收。 */
    void ClearForFlat();

    /* 重建索引：树只 Clear（不归还容量）+ 展开/成员清空；排序与计数保持原值。 */
    void ClearForRebuild();

    bool Active() const { return m_active; }
    void SetActive(bool on) { m_active = on; }

    DirTree& Tree() { return m_tree; }
    const DirTree& Tree() const { return m_tree; }

    QSet<QString>& Expanded() { return m_expanded; }
    const QSet<QString>& Expanded() const { return m_expanded; }
    int ExpandedCount() const { return m_expanded.size(); }
    bool IsExpanded(const QString& key) const { return m_expanded.contains(key); }
    void ToggleExpanded(const QString& key);
    void Expand(const QString& key) { m_expanded.insert(key); }

    QHash<int, int>& Members() { return m_members; }
    const QHash<int, int>& Members() const { return m_members; }

    int SortKey() const { return m_sortKey; }
    void SetSortKey(int key) { m_sortKey = key; }
    bool SortAsc() const { return m_sortAsc; }
    void SetSortAsc(bool asc) { m_sortAsc = asc; }

    int GroupsTotal() const { return m_groupsTotal; }
    void SetGroupsTotal(int n) { m_groupsTotal = n; }
    qlonglong MembersTotal() const { return m_membersTotal; }
    void SetMembersTotal(qlonglong n) { m_membersTotal = n; }

private:
    DirTree         m_tree;
    QSet<QString>   m_expanded;
    QHash<int, int> m_members;
    bool            m_active = false;
    int             m_sortKey = -1;
    bool            m_sortAsc = true;
    int             m_groupsTotal = 0;
    qlonglong       m_membersTotal = 0;
};

}   // namespace xjs
