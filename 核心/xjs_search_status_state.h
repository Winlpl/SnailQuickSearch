#pragma once
/*
 * xjs_search_status_state.h — 搜索状态栏与慢查询进度状态
 *
 * 【为什么单独成类】状态文字、错误文字、搜索中标志、慢查询三个计数与防闪标志
 *   原来散在 XjsSearchWindow 里，搜索开始、失败、完成、重建索引与各种操作提示
 *   各自改其中几项。收进一个纯状态模型后，窗口只保留“什么时候改”的业务判断，
 *   不再重复持有这组字段。
 *
 * 【边界】不格式文案、不判断引擎扫描态、不绘制、不碰定时器、不落配置；
 *   Tr/Fmt/WanText、错误颜色优先级与状态栏兜底文案仍由窗口/宿主执行。
 */
#include <QString>

namespace xjs {

class SearchStatusState {
public:
    void SetStatusText(const QString& text) { m_statusText = text; }
    const QString& StatusText() const { return m_statusText; }

    void SetErrText(const QString& text) { m_errText = text; }
    void ClearErrText() { m_errText.clear(); }
    const QString& ErrText() const { return m_errText; }

    void SetSearching(bool on) { m_searching = on; }
    bool Searching() const { return m_searching; }

    /* 慢查询进度：只保证三个计数不为负，上限与显示口径由调用方决定。 */
    void SetSearchProgress(int scanned, int total, int found);
    int ProgressScanned() const { return m_progressScanned; }
    int ProgressTotal() const { return m_progressTotal; }
    int ProgressFound() const { return m_progressFound; }

    void SetSearchMark(bool on) { m_searchMark = on; }
    bool SearchMark() const { return m_searchMark; }

private:
    QString m_statusText;
    QString m_errText;
    bool    m_searching = false;
    int     m_progressScanned = 0;
    int     m_progressTotal = 0;
    int     m_progressFound = 0;
    bool    m_searchMark = false;
};

}   // namespace xjs
