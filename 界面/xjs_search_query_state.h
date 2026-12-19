#pragma once
/*
 * xjs_search_query_state.h — 搜索模式 / 内容搜索开关 / 每模式历史桶
 *
 * 只持有查询语义与历史存储；内容胶囊参与的 ContentSearch() 仍由窗口判断。
 * 历史为每模式 MRU：空词不入、同词去重置顶、上限 1000。
 */
#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace xjs {

class SearchQueryState {
public:
    static constexpr int kModeCount = 5;
    static constexpr int kHistoryMax = 1000;

    int  Mode() const { return m_mode; }
    void SetMode(int mode) {
        if (mode >= 0 && mode < kModeCount) m_mode = mode;
    }

    bool ContentSearchSetting() const { return m_contentSearch; }
    void SetContentSearch(bool on) { m_contentSearch = on; }

    const QStringList& History() const { return m_history[m_mode]; }
    const QStringList& HistoryBucket(int mode) const {
        return m_history[qBound(0, mode, kModeCount - 1)];
    }

    void AddHistory(const QString& text) { AddHistoryAt(m_mode, text); }

    void AddHistoryAt(int mode, const QString& text) {
        const QString t = text.trimmed();
        if (t.isEmpty()) return;
        QStringList& h = m_history[qBound(0, mode, kModeCount - 1)];
        h.removeAll(t);
        h.prepend(t);
        while (h.size() > kHistoryMax) h.removeLast();
    }

    void SetHistoryAll(const QStringList* buckets) {
        for (int m = 0; m < kModeCount; ++m) m_history[m] = buckets[m];
    }

    void ClearHistory() { m_history[m_mode].clear(); }
    void ClearHistoryAt(int mode) { m_history[qBound(0, mode, kModeCount - 1)].clear(); }
    void ClearAllHistory() {
        for (QStringList& h : m_history) h.clear();
    }

private:
    int     m_mode = 0;             /* XMODE_WILDCARD */
    bool    m_contentSearch = false;
    QStringList m_history[kModeCount];
};

} // namespace xjs
