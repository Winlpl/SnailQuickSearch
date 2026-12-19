#include "xjs_search_history.h"

namespace xjs {

void SearchHistoryRecorder::Arm(const QString& text, int mode)
{
    m_text = text;
    m_mode = mode;
}

void SearchHistoryRecorder::Clear()
{
    m_text.clear();
    m_mode = 0;
}

SearchHistoryRecorder::Decision SearchHistoryRecorder::Decide(
    const QString& current, bool searching, bool hasError) const
{
    if (m_text.isEmpty()) return Decision::Drop;
    if (searching) return Decision::Wait;
    if (current == m_text && !hasError) return Decision::Write;
    return Decision::Drop;
}

}   // namespace xjs
