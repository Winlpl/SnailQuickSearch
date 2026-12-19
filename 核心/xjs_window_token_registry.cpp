#include "xjs_window_token_registry.h"

#include <QMutexLocker>

namespace xjs {

WindowTokenRegistry& WindowTokenRegistry::Instance() {
    static WindowTokenRegistry registry;
    return registry;
}

XjsWindowToken WindowTokenRegistry::Add(void* window) {
    if (!window) return 0;
    QMutexLocker lock(&m_mutex);
    const XjsWindowToken token = m_next++;
    if (m_next == 0) m_next = 1;
    m_windows.insert(token, window);
    return token;
}

void WindowTokenRegistry::Remove(XjsWindowToken token) {
    if (!token) return;
    QMutexLocker lock(&m_mutex);
    m_windows.remove(token);
}

void* WindowTokenRegistry::Find(XjsWindowToken token) const {
    if (!token) return nullptr;
    QMutexLocker lock(&m_mutex);
    return m_windows.value(token, nullptr);
}

} // namespace xjs
