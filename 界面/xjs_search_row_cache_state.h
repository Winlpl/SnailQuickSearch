#pragma once
/*
 * xjs_search_row_cache_state.h — 列表行数据缓存
 *
 * 键 = 显示行号，值带 fileId 校验：行号指向另一文件即视为换血作废。
 * 只存引擎原始行；命中片段由窗口在返回副本上 FillSnippet，缓存不挡“稍后才到”的片段。
 */
#include <QHash>
#include <QSet>

#include "xjs_row.h"

namespace xjs {

class SearchRowCacheState {
public:
    static constexpr int kMaxEntries = 4096;

    /* 命中且 fileId 一致 = 返回 true 并带回缓存行；
       fileId 失配 = 擦掉该行并返回 false；不存在也返回 false。 */
    bool Get(int row, int fileId, RowInfo* out) const {
        auto it = m_entries.find(row);
        if (it == m_entries.end()) return false;
        if (it->fileId != fileId) {
            m_entries.erase(it);
            return false;
        }
        if (out) *out = it->row;
        return true;
    }

    /* 只接受有效行；插入前若已达上限，先整体清空。 */
    void Put(int row, int fileId, const RowInfo& info) {
        if (!info.valid) return;
        if (m_entries.size() >= kMaxEntries) m_entries.clear();
        m_entries.insert(row, Entry{fileId, info});
    }

    void Clear() { m_entries.clear(); }
    int  Size() const { return m_entries.size(); }

    /* D-450：按文件ID作废（同步改名/修改的通知只涉及几条文件）。整表清空会让下一帧
       重取视口里全部行（实测整窗 Paint 8~11ms），这里只丢掉命中行的缓存，
       其余行的文字/尺寸继续复用。 */
    void InvalidateFileIds(const QSet<int>& ids) {
        if (ids.isEmpty()) return;
        for (auto it = m_entries.begin(); it != m_entries.end();) {
            if (ids.contains(it->fileId))
                it = m_entries.erase(it);
            else
                ++it;
        }
    }

private:
    struct Entry {
        int     fileId = -1;
        RowInfo row;
    };
    mutable QHash<int, Entry> m_entries;
};

} // namespace xjs
