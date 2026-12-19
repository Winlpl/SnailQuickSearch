#include "xjs_hotkey.h"

#include <QGuiApplication>
#include <QWidget>

#include <Carbon/Carbon.h>
#include <ApplicationServices/ApplicationServices.h>

#include <map>
#include <utility>

/*
 * macOS 全局快捷键：Carbon RegisterEventHotKey。
 * 不依赖辅助功能权限（RegisterEventHotKey 走系统热键表），但组合键已被别的
 * 程序占用时注册失败；失败如实返回 false，不伪造“已注册”。
 */
namespace xjs {
namespace {

std::map<UInt32, GlobalHotkey*>& HotkeyMap() {
    static std::map<UInt32, GlobalHotkey*> map;
    return map;
}

OSStatus HotkeyHandler(EventHandlerCallRef, EventRef event, void*) {
    EventHotKeyID hotkeyId{};
    if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID,
                          nullptr, sizeof(hotkeyId), nullptr, &hotkeyId) == noErr) {
        GlobalHotkey::CarbonDispatch(hotkeyId.id);
    }
    return noErr;
}

bool EnsureHandler() {
    static EventHandlerRef handler = nullptr;
    if (handler) return true;
    const EventTypeSpec type = { kEventClassKeyboard, kEventHotKeyPressed };
    return InstallEventHandler(GetApplicationEventTarget(), NewEventHandlerUPP(HotkeyHandler),
                               1, &type, nullptr, &handler) == noErr;
}

int VkToMacKeyCode(int vk) {
    static const int letters[] = {
        kVK_ANSI_A, kVK_ANSI_B, kVK_ANSI_C, kVK_ANSI_D, kVK_ANSI_E, kVK_ANSI_F,
        kVK_ANSI_G, kVK_ANSI_H, kVK_ANSI_I, kVK_ANSI_J, kVK_ANSI_K, kVK_ANSI_L,
        kVK_ANSI_M, kVK_ANSI_N, kVK_ANSI_O, kVK_ANSI_P, kVK_ANSI_Q, kVK_ANSI_R,
        kVK_ANSI_S, kVK_ANSI_T, kVK_ANSI_U, kVK_ANSI_V, kVK_ANSI_W, kVK_ANSI_X,
        kVK_ANSI_Y, kVK_ANSI_Z
    };
    static const int digits[] = {
        kVK_ANSI_0, kVK_ANSI_1, kVK_ANSI_2, kVK_ANSI_3, kVK_ANSI_4,
        kVK_ANSI_5, kVK_ANSI_6, kVK_ANSI_7, kVK_ANSI_8, kVK_ANSI_9
    };
    static const int functionKeys[] = {
        kVK_F1, kVK_F2, kVK_F3, kVK_F4, kVK_F5, kVK_F6,
        kVK_F7, kVK_F8, kVK_F9, kVK_F10, kVK_F11, kVK_F12,
        kVK_F13, kVK_F14, kVK_F15, kVK_F16, kVK_F17, kVK_F18,
        kVK_F19, kVK_F20
    };
    if (vk >= 'A' && vk <= 'Z') return letters[vk - 'A'];
    if (vk >= '0' && vk <= '9') return digits[vk - '0'];
    if (vk >= 0x70 && vk <= 0x83) return functionKeys[vk - 0x70];
    switch (vk) {
    case 0x08: return kVK_Delete;
    case 0x09: return kVK_Tab;
    case 0x0D: return kVK_Return;
    case 0x1B: return kVK_Escape;
    case 0x20: return kVK_Space;
    case 0x21: return kVK_PageUp;
    case 0x22: return kVK_PageDown;
    case 0x23: return kVK_End;
    case 0x24: return kVK_Home;
    case 0x25: return kVK_LeftArrow;
    case 0x26: return kVK_UpArrow;
    case 0x27: return kVK_RightArrow;
    case 0x28: return kVK_DownArrow;
    case 0x2D: return kVK_Help;
    case 0x2E: return kVK_ForwardDelete;
    case 0x6A: return kVK_ANSI_KeypadMultiply;
    case 0x6B: return kVK_ANSI_KeypadPlus;
    case 0x6D: return kVK_ANSI_KeypadMinus;
    case 0x6E: return kVK_ANSI_KeypadDecimal;
    case 0x6F: return kVK_ANSI_KeypadDivide;
    case 0xBA: return kVK_ANSI_Semicolon;
    case 0xBB: return kVK_ANSI_Equal;
    case 0xBC: return kVK_ANSI_Comma;
    case 0xBD: return kVK_ANSI_Minus;
    case 0xBE: return kVK_ANSI_Period;
    case 0xBF: return kVK_ANSI_Slash;
    case 0xC0: return kVK_ANSI_Grave;
    case 0xDB: return kVK_ANSI_LeftBracket;
    case 0xDC: return kVK_ANSI_Backslash;
    case 0xDD: return kVK_ANSI_RightBracket;
    case 0xDE: return kVK_ANSI_Quote;
    default: return -1;
    }
}

UInt32 VkModsToCarbon(int mod) {
    UInt32 m = 0;
    if (mod & 0x0001) m |= optionKey;    /* MOD_ALT */
    if (mod & 0x0002) m |= controlKey;   /* MOD_CONTROL */
    if (mod & 0x0004) m |= shiftKey;     /* MOD_SHIFT */
    if (mod & 0x0008) m |= cmdKey;       /* MOD_WIN → Command */
    return m;
}

} // namespace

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
    if (!m_host || !vk || !mod) return false;
    const int keyCode = VkToMacKeyCode(vk);
    if (keyCode < 0 || !EnsureHandler()) return false;

    EventHotKeyID hotkeyId{};
    hotkeyId.signature = 'XJSQ';
    hotkeyId.id = static_cast<UInt32>(m_id);
    EventHotKeyRef ref = nullptr;
    if (RegisterEventHotKey(static_cast<UInt32>(keyCode), VkModsToCarbon(mod), hotkeyId,
                            GetApplicationEventTarget(), 0, &ref) != noErr) {
        return false;
    }

    m_hotkeyRef = ref;
    HotkeyMap()[hotkeyId.id] = this;
    m_mod = mod;
    m_vk = vk;
    m_on = true;
    return true;
}

void GlobalHotkey::Unregister() {
    if (m_hotkeyRef) {
        UnregisterEventHotKey(static_cast<EventHotKeyRef>(m_hotkeyRef));
        m_hotkeyRef = nullptr;
    }
    HotkeyMap().erase(static_cast<UInt32>(m_id));
    m_on = false;
    m_mod = 0;
    m_vk = 0;
}

void GlobalHotkey::CarbonDispatch(unsigned int hotkeyId) {
    auto it = HotkeyMap().find(static_cast<UInt32>(hotkeyId));
    if (it != HotkeyMap().end() && it->second) it->second->Fire();
}

void GlobalHotkey::Fire() {
    if (m_on && m_onHit) m_onHit();
}

bool GlobalHotkey::nativeEventFilter(const QByteArray&, void*, qintptr*) { return false; }

bool CtrlKeyDown() {
    /* macOS 的 Qt::ControlModifier 对应 Command 键；与 Windows 的 Ctrl 语义对齐。 */
    return QGuiApplication::queryKeyboardModifiers().testFlag(Qt::ControlModifier);
}

bool OtherInputDown() {
#if defined(Q_OS_MACOS)
    /* 只在双击 Ctrl 的判定窗口内被调用（见 HotkeyService::TickDoubleCtrl）：
       Ctrl 自身不算污染；其余键盘键与鼠标键都算。CGEventSource*State 查的是
       会话级全局状态，不依赖辅助功能权限；快速敲一下又松开的键仍可能漏判。 */
    for (int code = 0; code < 128; ++code) {
        /* CtrlKeyDown() 在 macOS 用 Qt::ControlModifier（Command）；污染扫描必须跳过
           同一组触发键，否则按住 Command 本身就判脏，双击永远无法成立。物理 Control
           仍然算“其它键”，与 Windows 的 Ctrl 语义不混。 */
        if (code == kVK_Command || code == kVK_RightCommand) continue;
        if (CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState,
                                  static_cast<CGKeyCode>(code))) {
            return true;
        }
    }
    for (int button = 0; button < 5; ++button) {
        if (CGEventSourceButtonState(kCGEventSourceStateCombinedSessionState,
                                     static_cast<CGMouseButton>(button))) {
            return true;
        }
    }
    return false;
#else
    return false;
#endif
}

} // namespace xjs
