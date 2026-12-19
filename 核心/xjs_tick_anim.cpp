#include "xjs_tick_anim.h"

#include <QtMath>
#include <cmath>

namespace xjs {

void HoverFadeModel::RecordLeft(int row, qint64 nowMs) {
    m_traces.push_back({row, nowMs});
    if (m_traces.size() > kMaxTraces) m_traces.removeFirst();
}

qreal HoverFadeModel::AlphaOf(int row, qint64 nowMs) const {
    qreal best = 0;
    for (const Trace& t : m_traces) {
        if (t.row != row) continue;
        best = qMax<qreal>(best, 1.0 - (nowMs - t.startMs) / qreal(kFadeMs));
    }
    if (best <= 0.03) return 0;
    return qCeil(best * 12.0) / 12.0;
}

bool HoverFadeModel::Tick(qint64 nowMs) {
    for (int i = m_traces.size() - 1; i >= 0; --i)
        if (nowMs - m_traces[i].startMs >= kFadeMs) m_traces.removeAt(i);
    return !m_traces.isEmpty();
}

bool SmoothScrollAnimator::SetDir(int dir) {
    if (m_dir && m_dir != dir) m_rowRem = 0.0;   /* 突然反向：旧方向余量不带过去 */
    m_dir = dir;
    if (!m_dir) {
        Stop();
        return false;
    }
    return true;
}

void SmoothScrollAnimator::Stop() {
    m_dir = 0;
    m_rowRem = 0.0;
    m_lastFireMs = 0;
}

int SmoothScrollAnimator::Advance(qint64 nowMs, double dtSeconds, double rate) {
    if (dtSeconds <= 0 || rate <= 0) return 0;
    m_rowRem += rate * dtSeconds;
    /* 多条 mousemove 攒到 ~60fps 再按累积行数一次性步进 */
    if (m_rowRem < 1.0 || nowMs - m_lastFireMs < 16) return 0;
    int rows = int(std::floor(m_rowRem));
    m_rowRem -= rows;
    if (rows > 16) {
        rows = 16;
        m_rowRem = 0.0;
    }
    m_lastFireMs = nowMs;
    return rows;
}

} // namespace xjs
