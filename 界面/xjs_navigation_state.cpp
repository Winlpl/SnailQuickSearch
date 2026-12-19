#include "xjs_navigation_state.h"

#include <QtGlobal>

namespace xjs {

void NavigationState::Commit(const QString& word) {
    const QString w = word.trimmed();
    if (w.isEmpty()) return;
    if (m_jumping) return;
    if (m_pos >= 0 && m_pos + 1 < m_stack.size()) m_stack.resize(m_pos + 1);
    if (m_stack.isEmpty() || m_stack.back() != w) m_stack.push_back(w);
    while (m_stack.size() > 200) m_stack.removeFirst();
    m_pos = m_stack.size() - 1;
}

QString NavigationState::Peek(int dir) const {
    const int np = m_pos + dir;
    if (np < 0 || np >= m_stack.size()) return QString();
    return m_stack.at(np);
}

void NavigationState::Step(int dir) {
    m_pos = qBound(-1, m_pos + dir, m_stack.size() - 1);
}

} // namespace xjs
