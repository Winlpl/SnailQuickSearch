#include "xjs_dir_tree_view.h"

namespace xjs {

void DirTreeView::ResetForSearch() {
    m_active = false;
    m_tree.Release();
    m_expanded.clear();
    m_sortKey = -1;
    m_sortAsc = true;
    m_groupsTotal = 0;
    m_membersTotal = 0;
}

void DirTreeView::ClearForFlat() {
    m_tree.Release();
    m_members.clear();
}

void DirTreeView::ClearForRebuild() {
    m_active = false;
    m_tree.Clear();
    m_expanded.clear();
    m_members.clear();
}

void DirTreeView::ToggleExpanded(const QString& key) {
    if (!m_expanded.remove(key)) m_expanded.insert(key);
}

}   // namespace xjs
