#include "xjs_hotkey.h"

#include <QApplication>
#include <QSet>
#include <QWidget>
#include <QtGui/qguiapplication_platform.h>

#include <utility>

#if defined(Q_OS_LINUX)
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <xcb/xcb.h>
#endif

namespace xjs {

#if defined(Q_OS_LINUX)
namespace {

/* Windows VK → X11 KeySym：只覆盖设置页能录到的键。X11 的键码随布局变化，
   必须现查 XKeysymToKeycode，不能把 VK 当 keycode 用。 */
KeySym VkToKeysym(int vk) {
    if (vk >= 'A' && vk <= 'Z') return XK_a + (vk - 'A');
    if (vk >= '0' && vk <= '9') return XK_0 + (vk - '0');
    if (vk >= 0x70 && vk <= 0x87) return XK_F1 + (vk - 0x70);
    switch (vk) {
    case 0x08: return XK_BackSpace;
    case 0x09: return XK_Tab;
    case 0x0D: return XK_Return;
    case 0x1B: return XK_Escape;
    case 0x20: return XK_space;
    case 0x21: return XK_Prior;
    case 0x22: return XK_Next;
    case 0x23: return XK_End;
    case 0x24: return XK_Home;
    case 0x25: return XK_Left;
    case 0x26: return XK_Up;
    case 0x27: return XK_Right;
    case 0x28: return XK_Down;
    case 0x2D: return XK_Insert;
    case 0x2E: return XK_Delete;
    case 0x6A: return XK_KP_Multiply;
    case 0x6B: return XK_KP_Add;
    case 0x6D: return XK_KP_Subtract;
    case 0x6E: return XK_KP_Decimal;
    case 0x6F: return XK_KP_Divide;
    case 0xBA: return XK_semicolon;
    case 0xBB: return XK_equal;
    case 0xBC: return XK_comma;
    case 0xBD: return XK_minus;
    case 0xBE: return XK_period;
    case 0xBF: return XK_slash;
    case 0xC0: return XK_grave;
    case 0xDB: return XK_bracketleft;
    case 0xDC: return XK_backslash;
    case 0xDD: return XK_bracketright;
    case 0xDE: return XK_apostrophe;
    default: return NoSymbol;
    }
}

unsigned int VkModsToX11(int mod) {
    unsigned int m = 0;
    if (mod & 0x0001) m |= Mod1Mask;      /* MOD_ALT */
    if (mod & 0x0002) m |= ControlMask;   /* MOD_CONTROL */
    if (mod & 0x0004) m |= ShiftMask;     /* MOD_SHIFT */
    if (mod & 0x0008) m |= Mod4Mask;      /* MOD_WIN → Super */
    return m;
}

Display* XDisplay() {
    auto* x11 = qApp ? qApp->nativeInterface<QNativeInterface::QX11Application>() : nullptr;
    return x11 ? x11->display() : nullptr;
}

bool g_xGrabFailed = false;
int XGrabErrorHandler(Display*, XErrorEvent*) {
    g_xGrabFailed = true;
    return 0;
}

/* 同一进程里的多个档案不能抢同一个组合键；同组合的第二条在 XGrabKey 阶段
   会报 BadAccess，若不拦会误把第一条的 grab 一起撤掉。 */
QSet<quint64> g_activeCombos;

} // namespace
#endif

GlobalHotkey::GlobalHotkey(QWidget* mainHost, int id, std::function<void()> onHit)
    : m_host(mainHost), m_id(id), m_onHit(std::move(onHit)) {
    if (qApp) qApp->installNativeEventFilter(this);
}

GlobalHotkey::~GlobalHotkey() {
    Unregister();
    if (qApp) qApp->removeNativeEventFilter(this);
}

bool GlobalHotkey::Register(int mod, int vk) {
    Unregister();
    if (!m_host || !vk || !mod) return false;   /* 裸键不注册（等于系统级拦键） */

#if defined(Q_OS_LINUX)
    Display* dpy = XDisplay();
    if (!dpy) return false;
    const KeySym sym = VkToKeysym(vk);
    if (sym == NoSymbol) return false;
    const KeyCode code = XKeysymToKeycode(dpy, sym);
    if (!code) return false;
    const unsigned int base = VkModsToX11(mod);
    if (!base) return false;
    const quint64 combo = (quint64(code) << 32) | base;
    if (g_activeCombos.contains(combo)) return false;

    const Window root = DefaultRootWindow(dpy);
    /* 被动抓取只拦组合键本身；root 的 KeyPressMask 只是为了焦点不在本程序时
       也能收到 owner_events=True 转发到 root 的那一份。必须保留 Qt 已选的掩码，
       直接 XSelectInput(root, KeyPressMask) 会把 Qt 的 root 事件订阅整个换掉。 */
    XWindowAttributes rootAttr{};
    if (XGetWindowAttributes(dpy, root, &rootAttr)) {
        XSelectInput(dpy, root, rootAttr.your_event_mask | KeyPressMask);
    }

    /* CapsLock/NumLock 会改变 state；同一组合键四个 lock 组合都要抓。 */
    const unsigned int lockVariants[] = { 0u, LockMask, Mod2Mask, LockMask | Mod2Mask };
    g_xGrabFailed = false;
    XErrorHandler oldHandler = XSetErrorHandler(XGrabErrorHandler);
    for (unsigned int extra : lockVariants) {
        XGrabKey(dpy, code, base | extra, root, True, GrabModeAsync, GrabModeAsync);
    }
    XSync(dpy, False);
    XSetErrorHandler(oldHandler);
    if (g_xGrabFailed) {
        for (unsigned int extra : lockVariants) XUngrabKey(dpy, code, base | extra, root);
        XSync(dpy, False);
        return false;
    }

    m_xKeycode = int(code);
    m_xGrabMods = { base, base | LockMask, base | Mod2Mask, base | LockMask | Mod2Mask };
    m_xCombo = combo;
    g_activeCombos.insert(combo);
#elif defined(Q_OS_MACOS)
    (void)mod;
    (void)vk;
    return false;
#else
    (void)mod;
    (void)vk;
    return false;
#endif

    m_mod = mod;
    m_vk = vk;
    m_on = true;
    return true;
}

void GlobalHotkey::Unregister() {
#if defined(Q_OS_LINUX)
    if (m_on || m_xKeycode) {
        if (Display* dpy = XDisplay()) {
            const Window root = DefaultRootWindow(dpy);
            for (unsigned int m : m_xGrabMods) XUngrabKey(dpy, m_xKeycode, m, root);
            XSync(dpy, False);
        }
    }
    m_xKeycode = 0;
    m_xGrabMods.clear();
    if (m_xCombo) {
        g_activeCombos.remove(m_xCombo);
        m_xCombo = 0;
    }
#endif
#if defined(Q_OS_MACOS)
    if (m_hotkeyRef) {
        /* Carbon 类型的注销在 mac 专属实现里做；这里只清空句柄。 */
        m_hotkeyRef = nullptr;
    }
#endif
    m_on = false;
    m_mod = 0;
    m_vk = 0;
}

void GlobalHotkey::Fire() {
    if (m_on && m_onHit) m_onHit();
}

bool GlobalHotkey::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) {
    (void)result;
#if defined(Q_OS_LINUX)
    if (m_on && eventType == QByteArrayLiteral("xcb_generic_event_t") && message) {
        auto* ev = static_cast<xcb_generic_event_t*>(message);
        if ((ev->response_type & ~0x80) == XCB_KEY_PRESS) {
            auto* key = reinterpret_cast<xcb_key_press_event_t*>(ev);
            const unsigned int mods =
                key->state & (ShiftMask | ControlMask | Mod1Mask | Mod4Mask);
            if (int(key->detail) == m_xKeycode && mods == VkModsToX11(m_mod)) {
                Fire();
                return true;
            }
        }
    }
#else
    (void)eventType;
    (void)message;
#endif
    return false;
}

bool CtrlKeyDown() {
    /* 双击 Ctrl 不依赖键盘钩子：Qt 直接查询当前键盘修饰键；X11 下即使本程序
       没有焦点也能拿到全局修饰键状态。 */
    return QGuiApplication::queryKeyboardModifiers().testFlag(Qt::ControlModifier);
}

bool OtherInputDown() {
#if defined(Q_OS_LINUX)
    /* 只在双击 Ctrl 的判定窗口内被调用（见 HotkeyService::TickDoubleCtrl）：
       Ctrl 自身不算污染；其余键（含左右 Ctrl 的同义键码）与鼠标键都算。
       XQueryKeymap 读的是全局键位，不要求本程序有焦点；快速敲一下又松开的键
       在 40ms 采样间仍可能漏判，这是不用全局钩子换来的边界。 */
    Display* dpy = XDisplay();
    if (!dpy) return false;
    char keys[32] = {};
    XQueryKeymap(dpy, keys);
    const KeyCode ctrlL = XKeysymToKeycode(dpy, XK_Control_L);
    const KeyCode ctrlR = XKeysymToKeycode(dpy, XK_Control_R);
    for (int code = 8; code < 256; ++code) {
        if (code == ctrlL || code == ctrlR) continue;
        if (keys[code >> 3] & (1 << (code & 7))) return true;
    }
    Window root = DefaultRootWindow(dpy);
    Window rootRet = 0, childRet = 0;
    int rootX = 0, rootY = 0, winX = 0, winY = 0;
    unsigned int mask = 0;
    if (XQueryPointer(dpy, root, &rootRet, &childRet, &rootX, &rootY,
                      &winX, &winY, &mask)
        && (mask & (Button1Mask | Button2Mask | Button3Mask | Button4Mask | Button5Mask))) {
        return true;
    }
    return false;
#else
    return false;
#endif
}

} // namespace xjs
