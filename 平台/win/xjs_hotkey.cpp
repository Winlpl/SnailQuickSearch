#include "xjs_hotkey.h"

#include <QApplication>
#include <QWidget>

#include <utility>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace xjs {

GlobalHotkey::GlobalHotkey(QWidget* mainHost, int id, std::function<void()> onHit)
    : m_host(mainHost), m_id(id), m_onHit(std::move(onHit)) {
    if (qApp) qApp->installNativeEventFilter(this);
}

GlobalHotkey::~GlobalHotkey() {
    Unregister();
    if (qApp) qApp->removeNativeEventFilter(this);
}

bool GlobalHotkey::Register(int mod, int vk) {
#ifdef Q_OS_WIN
    Unregister();
    if (!m_host || !vk || !mod) return false;   /* 裸键不注册（等于系统级拦键） */
    HWND hwnd = reinterpret_cast<HWND>(m_host->winId());
    if (!hwnd) return false;
    if (!::RegisterHotKey(hwnd, m_id, UINT(mod), UINT(vk))) return false;
    m_on = true;
    m_mod = mod;
    m_vk = vk;
    return true;
#else
    (void)mod; (void)vk;
    return false;
#endif
}

void GlobalHotkey::Unregister() {
#ifdef Q_OS_WIN
    if (m_on && m_host) ::UnregisterHotKey(reinterpret_cast<HWND>(m_host->winId()), m_id);
#endif
    m_on = false;
    m_mod = 0;
    m_vk = 0;
}

bool GlobalHotkey::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) {
    (void)result;
#ifdef Q_OS_WIN
    if (eventType == QLatin1String("windows_generic_MSG") && message && m_host) {
        MSG* msg = static_cast<MSG*>(message);
        /* 每个档案绑定使用唯一 id，所有过滤器都会看到同一条 WM_HOTKEY；
           只让 id 对应的那条返回 true。不能校验 msg->hwnd：Qt 在 show() 前后可能重建原生句柄。 */
        if (msg->message == WM_HOTKEY && int(msg->wParam) == m_id) {
            if (m_onHit) m_onHit();
            return true;
        }
    }
#else
    (void)eventType; (void)message;
#endif
    return false;
}

bool CtrlKeyDown() {
#ifdef Q_OS_WIN
    return (::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
#else
    return false;
#endif
}

bool OtherInputDown() {
#ifdef Q_OS_WIN
    /* Ctrl 自身不算污染；其余键（含左/右 Ctrl 的同义键码）与鼠标键都算。
       轮询只能看见“此刻仍按住”的组合，快速敲一下又松开的键仍可能漏判 ——
       这是不用全局钩子换来的边界，矩阵 W26 已注明。 */
    for (int vk = 1; vk < 0xFE; ++vk) {
        if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL) continue;
        if (::GetAsyncKeyState(vk) & 0x8000) return true;
    }
    return false;
#else
    return false;
#endif
}

} // namespace xjs
