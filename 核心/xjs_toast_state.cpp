#include "xjs_toast_state.h"

namespace xjs {

namespace {
constexpr int kToastMax = 4;
constexpr int kToastLeaveMs = 190;   /* 离场动画 180ms + 一帧余量 */
}   // namespace

int ToastState::Show(const QString& text, int type, qint64 nowMs) {
    ToastItem t;
    t.text = text;
    t.type = qBound(0, type, 3);
    t.startMs = nowMs;
    t.durationMs = (t.type == 1) ? 6000 : 4000;
    m_items.push_back(t);
    while (m_items.size() > kToastMax) {
        m_items.removeFirst();
        if (m_hoverIdx == 0) m_hoverIdx = -1;
        else if (m_hoverIdx > 0) --m_hoverIdx;
    }
    return m_items.size() - 1;
}

bool ToastState::Tick(qint64 nowMs) {
    for (ToastItem& t : m_items) {
        if (!t.leaving && nowMs - t.startMs >= t.durationMs) {
            t.leaving = true;
            t.leaveStartMs = nowMs;
        }
    }
    for (int i = m_items.size() - 1; i >= 0; --i) {
        const ToastItem& t = m_items[i];
        if (t.leaving && nowMs - t.leaveStartMs >= kToastLeaveMs) {
            if (m_hoverIdx == i) m_hoverIdx = -1;
            else if (m_hoverIdx > i) --m_hoverIdx;
            m_items.removeAt(i);
        }
    }
    if (m_items.isEmpty()) m_hoverIdx = -1;
    return !m_items.isEmpty();
}

void ToastState::Dismiss(int idx, qint64 nowMs) {
    if (idx < 0 || idx >= m_items.size()) return;
    ToastItem& t = m_items[idx];
    if (t.leaving) return;
    t.leaving = true;
    t.leaveStartMs = nowMs;
}

bool ToastState::MarkCopied(int idx, qint64 nowMs) {
    if (idx < 0 || idx >= m_items.size()) return false;
    ToastItem& t = m_items[idx];
    if (t.copied) return false;
    t.copied = true;
    t.copiedAtMs = nowMs;
    return true;
}

bool ToastState::SetHover(int idx, int btn) {
    if (idx < 0 || idx >= m_items.size()) { idx = -1; btn = 0; }
    if (idx == m_hoverIdx && btn == m_hoverBtn) return false;
    m_hoverIdx = idx;
    m_hoverBtn = btn;
    return true;
}

bool ToastState::ClearHover() {
    if (m_hoverIdx < 0 && m_hoverBtn == 0) return false;
    m_hoverIdx = -1;
    m_hoverBtn = 0;
    return true;
}

}   // namespace xjs