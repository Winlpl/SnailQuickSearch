#pragma once
/*
 * xjs_search_guide_state.h — 新手引导的每窗状态（步骤过滤结果 / 当前步 / 按下与悬停）
 *
 * 只持有状态与步进边界；步骤表、可见性过滤、布局与绘制仍留 xjs_guide.cpp。
 * 步进成功才刷新 stepStart；末步/首步的收尾由窗口决定（完成或“不再提示”）。
 */
#include <QVector>

namespace xjs {

class SearchGuideState {
public:
    static constexpr int kMaxSteps = 10;

    bool   Active() const { return m_open; }
    int    Count() const { return m_count; }
    int    Index() const { return m_index; }
    int    RawStep() const { return m_count > 0 ? m_map[m_index] : 0; }
    qint64 StepStart() const { return m_stepStart; }
    int    Press() const { return m_press; }
    int    Hover() const { return m_hover; }

    /* 过滤后的原始步骤下标表；空表不进入引导。 */
    bool Start(const QVector<int>& rawSteps, qint64 now) {
        int n = rawSteps.size();
        if (n > kMaxSteps) n = kMaxSteps;
        if (n <= 0) return false;
        m_open = true;
        m_index = 0;
        m_count = n;
        for (int i = 0; i < n; ++i) m_map[i] = rawSteps[i];
        m_stepStart = now;
        m_press = 0;
        m_hover = 0;
        return true;
    }

    void Stop() {
        if (!m_open) return;
        m_open = false;
        m_press = 0;
        m_hover = 0;
    }

    bool Prev(qint64 now) {
        if (!m_open || m_index <= 0) return false;
        --m_index;
        m_stepStart = now;
        return true;
    }

    bool Next(qint64 now) {
        if (!m_open || m_index >= m_count - 1) return false;
        ++m_index;
        m_stepStart = now;
        return true;
    }

    void SetPress(int cmd) { m_press = cmd; }
    void SetHover(int cmd) { m_hover = cmd; }

private:
    bool    m_open = false;
    int     m_index = 0;
    int     m_count = 0;
    int     m_map[kMaxSteps] = {};
    qint64  m_stepStart = 0;
    int     m_press = 0;
    int     m_hover = 0;
};

} // namespace xjs
