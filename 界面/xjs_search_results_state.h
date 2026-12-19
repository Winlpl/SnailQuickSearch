#pragma once
#include <QString>
#include <QVector>
#include <QtGlobal>
#include <functional>
#include <utility>

namespace xjs {

/* 结果行 ID 的来源。普通搜索结果由引擎持有，宿主只按行号问；
   聚合树/目录树/慢查询增量才有本地 ID 表。 */
struct ResultIdLookup {
    int count = 0;
    std::function<int(int)> at;

    int Value(int row) const {
        return (row >= 0 && row < count && at) ? at(row) : -1;
    }
    int Size() const { return count; }
};

/* 搜索窗当前结果集：
   文件ID来源（引擎按行取 / 本地拼装行表）/ 结果总数 / 最近一帧可见行区间 / 当前排序列与方向。
   只存值；换血、追加、按文件ID反查行号和排序请求仍归 XjsSearchWindow。 */
class SearchResultsState {
public:
    int Count() const { return m_engine ? m_count : m_ids.size(); }
    int IdAt(int row) const {
        /* 新查询提交后引擎结果集已换血：只保留搜索前可见行的 ID 快照防闪烁，
           区间外不拿旧行号去读新结果（会错位到别的文件）。 */
        if (m_frozenActive) {
            if (row >= m_frozenFirst && row <= m_frozenLast)
                return m_frozen.at(row - m_frozenFirst);
            return -1;
        }
        if (m_engine) return (row >= 0 && row < m_count) ? m_engine(row) : -1;
        return m_ids.value(row, -1);
    }
    bool EngineBacked() const { return static_cast<bool>(m_engine); }
    ResultIdLookup Lookup() const {
        ResultIdLookup out;
        out.count = Count();
        out.at = [this](int row) { return IdAt(row); };
        return out;
    }

    const QVector<int>& Ids() const { return m_ids; }   /* 仅本地行源；引擎结果为空 */

    void SetLocalIds(const QVector<int>& ids) {
        m_ids = ids;
        m_engine = nullptr;
        m_count = m_ids.size();
        ClearFrozen();
    }

    /* 查询提交前把当前可见行 ID 拷一小段：新结果到达前列表仍按旧内容画，防闪。 */
    void FreezeVisible(int first, int last) {
        if (!m_engine || m_count <= 0) return;
        first = qMax(0, first);
        last = qMin(last, m_count - 1);
        if (last < first) { ClearFrozen(); return; }
        QVector<int> frozen;
        frozen.reserve(last - first + 1);
        /* 连续输入时上一段快照仍在：从当前 IdAt 取，别绕过它读已被新查询换血的引擎结果。 */
        for (int row = first; row <= last; ++row) frozen.push_back(IdAt(row));
        m_frozen = frozen;
        m_frozenFirst = first;
        m_frozenLast = last;
        m_frozenActive = true;
    }
    void ClearFrozen() {
        m_frozen.clear();
        m_frozenFirst = 0;
        m_frozenLast = -1;
        m_frozenActive = false;
    }

    void SetEngineIds(int count, std::function<int(int)> at) {
        m_ids.clear();
        m_count = qMax(0, count);
        m_engine = std::move(at);
        ClearFrozen();
    }

    /* 慢查询增量：引擎结果集原地长大，行号→ID 的来源不变；不重排选中/滚动。 */
    void GrowEngineCount(int count) {
        if (!m_engine) return;
        m_count = qMax(0, count);
        ClearFrozen();
    }

    int TotalCount() const { return m_totalCount; }
    void SetTotalCount(int n) { m_totalCount = n; }

    /* 渲染帧回写：窗口的 SetVisRange 是 const 方法，沿用现有 mutable 语义 */
    void SetVisRange(int first, int last) const {
        m_visFirst = first;
        m_visLast = last;
    }
    int VisFirst() const { return m_visFirst; }
    int VisLast() const { return m_visLast; }

    const QString& SortField() const { return m_sortField; }
    void SetSortField(const QString& field) { m_sortField = field; }
    bool SortAsc() const { return m_sortAsc; }
    void SetSortAsc(bool asc) { m_sortAsc = asc; }

private:
    QVector<int> m_ids;             /* 仅本地拼装行（组行/目录树/增量） */
    std::function<int(int)> m_engine; /* 普通结果：行号→引擎结果集文件 ID */
    QVector<int> m_frozen;          /* 查询提交前的可见行 ID 快照（防闪烁） */
    int m_frozenFirst = 0;
    int m_frozenLast = -1;
    bool m_frozenActive = false;
    int m_count = 0;
    int m_totalCount = 0;
    mutable int m_visFirst = -1;
    mutable int m_visLast = -1;
    QString m_sortField;
    bool m_sortAsc = false;
};

} // namespace xjs
