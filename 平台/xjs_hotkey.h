#pragma once
/*
 * xjs_hotkey.h — 全局快捷键（Windows RegisterHotKey / Linux X11 XGrabKey / macOS Carbon）
 *
 * 现有版每窗一个 hotkey：配置里存「修饰键 / 虚拟键」，启动/改动后统一重注册。
 * 本类只做注册与平台按键捕获，窗口唤起动作回 host。
 */
#include <QAbstractNativeEventFilter>
#include <QString>
#include <QVector>

#include <functional>

class QWidget;

namespace xjs {

/* 一条全局快捷键：登记在 mainHost 上，id 由宿主按档案槽分配（同现有版 id=1+槽）。
   命中后只回调 onHit，不替调用方决定唤起哪个窗口。 */
class GlobalHotkey final : public QAbstractNativeEventFilter {
public:
    GlobalHotkey(QWidget* mainHost, int id, std::function<void()> onHit);
    ~GlobalHotkey() override;

    /* mod = Win32 MOD_*；vk = 虚拟键码；vk=0 表示未设置（只卸载） */
    bool Register(int mod, int vk);
    void Unregister();
    bool Registered() const { return m_on; }
    int  Id() const { return m_id; }
    int  Mod() const { return m_mod; }
    int  Vk() const { return m_vk; }

    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;

#if defined(Q_OS_MACOS)
    /* Carbon 的 C 事件回调不能直接摸私有成员；由它转进这张 id→实例表。 */
    static void CarbonDispatch(unsigned int hotkeyId);
#endif

private:
    void Fire();

    QWidget* m_host = nullptr;
    int  m_id = 0;
    bool m_on = false;
    int  m_mod = 0, m_vk = 0;
#if defined(Q_OS_LINUX)
    /* X11 被动抓取：一个组合键要按 CapsLock/NumLock 四种状态各抓一次；
       keycode 是 X11 的键码，不是 Windows VK。 */
    int  m_xKeycode = 0;
    QVector<unsigned int> m_xGrabMods;
    quint64 m_xCombo = 0;
#endif
#if defined(Q_OS_MACOS)
    void* m_hotkeyRef = nullptr;   /* EventHotKeyRef；不把 Carbon 类型带进公共头 */
#endif
    std::function<void()> m_onHit;
};

/* 双击 Ctrl 轮询用：平台层只回答“Ctrl 当前是否按下”，不暴露窗口句柄 */
bool CtrlKeyDown();
/* 双击 Ctrl 污染判定：除 Ctrl 外，当前是否有任意键盘键或鼠标键按下。
   仅 Windows 轮询路径使用；非 Windows 恒 false。 */
bool OtherInputDown();

} // namespace xjs
