#include "xjs_hotkey_service.h"

#include <QDateTime>
#include <QTimer>
#include <QWidget>

#include <utility>

#include "xjs_app.h"
#include "xjs_hotkey.h"

namespace xjs {

HotkeyService& HotkeyService::Instance() {
    static HotkeyService service;
    return service;
}

HotkeyService::HotkeyService(QObject* parent) : QObject(parent) {}

HotkeyService::~HotkeyService() {
    Clear();
}

void HotkeyService::SetHost(QWidget* host,
                            std::function<void(const QString&)> openById,
                            std::function<void(const QString&)> openByName) {
    Clear();
    m_host = host;
    m_openById = std::move(openById);
    m_openByName = std::move(openByName);
    if (!m_host) return;

    /* 双击 Ctrl 唤起：40ms 轮询 Ctrl 上升沿（不用低级键盘钩子，避免被杀软误报/掉键）。
       口径：两次 Ctrl 按下的间隔 ≤ 450ms 且中间没有其它按键即唤起；
       目标 = 设置-通用 下拉选中的档案名（空 = 禁用），未打开档案按档案重建。 */
    m_ctrlPoll = new QTimer(this);
    m_ctrlPoll->setInterval(40);
    connect(m_ctrlPoll, &QTimer::timeout, this, [this] { TickDoubleCtrl(); });
    /* 只有确实配置了「双击 Ctrl 目标」才轮询：空配置时空跑 25 次/秒，每次都唤醒
       UI 线程（实测是空闲上下文切换的固定项）。配置改了由 SetDoubleCtrlTarget 现启停。 */
    if (!DoubleCtrlTarget().isEmpty()) m_ctrlPoll->start();
}

void HotkeyService::Clear() {
    ClearBindings();
    if (m_ctrlPoll) {
        m_ctrlPoll->stop();
        delete m_ctrlPoll;
        m_ctrlPoll = nullptr;
    }
    m_host = nullptr;
    m_openById = {};
    m_openByName = {};
    m_ctrlDown = false;
    m_ctrlDirty = false;
    m_ctrlFired = false;
    m_lastCtrlUp = 0;
}

void HotkeyService::ClearBindings() {
    for (Binding& b : m_bindings) delete b.key;
    m_bindings.clear();
}

void HotkeyService::RemoveBinding(const QString& profileId) {
    for (int i = 0; i < m_bindings.size(); ++i) {
        if (m_bindings[i].profileId != profileId) continue;
        delete m_bindings[i].key;
        m_bindings.removeAt(i);
        return;
    }
}

int HotkeyService::NextId() const {
    for (int id = 1;; ++id) {
        bool used = false;
        for (const Binding& b : m_bindings)
            if (b.key && b.key->Id() == id) { used = true; break; }
        if (!used) return id;
    }
}

void HotkeyService::Sync(const QVector<HotkeyProfileSpec>& specs) {
    ClearBindings();
    if (!m_host) return;
    for (const HotkeyProfileSpec& spec : specs) {
        if (spec.vk) Apply(spec.profileId, spec.mod, spec.vk);
    }
}

void HotkeyService::SyncProfiles() {
    App::Get().profiles.EnsureLoaded();
    QVector<HotkeyProfileSpec> specs;
    for (const WindowProfile& p : App::Get().profiles.Items()) {
        if (p.cfgValid && p.cfg.hotkeyVk)
            specs.push_back({p.id, p.cfg.hotkeyMod, p.cfg.hotkeyVk});
    }
    Sync(specs);
}

bool HotkeyService::Apply(const QString& profileId, int mod, int vk) {
    if (!vk) {
        RemoveBinding(profileId);
        return true;
    }
    if (!m_host) return false;

    Binding* binding = nullptr;
    for (Binding& b : m_bindings) {
        if (b.profileId == profileId) { binding = &b; break; }
    }
    if (!binding) {
        Binding fresh;
        fresh.profileId = profileId;
        const QString id = profileId;
        fresh.key = new GlobalHotkey(m_host, NextId(), [this, id] {
            if (m_openById) m_openById(id);
        });
        m_bindings.push_back(fresh);
        binding = &m_bindings.last();
    }

    const int oldMod = binding->key->Mod();
    const int oldVk = binding->key->Vk();
    binding->key->Unregister();
    if (binding->key->Register(mod, vk)) return true;
    if (oldVk) binding->key->Register(oldMod, oldVk);   /* 新组合被占用：恢复旧键 */
    return false;
}

bool HotkeyService::Active(const QString& profileId) const {
    for (const Binding& b : m_bindings)
        if (b.profileId == profileId) return b.key && b.key->Registered();
    return false;
}

QString HotkeyService::DoubleCtrlTarget() {
    if (!m_doubleCtrlLoaded) {
        m_doubleCtrlLoaded = true;
        m_doubleCtrlTarget = App::Get().config.Value(QStringLiteral("双击Ctrl目标")).toString();
    }
    return m_doubleCtrlTarget;
}

void HotkeyService::SetDoubleCtrlTarget(const QString& name) {
    m_doubleCtrlLoaded = true;
    m_doubleCtrlTarget = name;
    /* 配置为空 = 双击 Ctrl 禁用：停掉 40ms 轮询；配了目标而拍子没起（运行期新启用）则现起。 */
    if (!m_ctrlPoll) return;
    if (name.isEmpty()) {
        m_ctrlPoll->stop();
    } else if (!m_ctrlPoll->isActive()) {
        m_ctrlPoll->start();
    }
}

void HotkeyService::TickDoubleCtrl() {
    const QString target = DoubleCtrlTarget();
    if (target.isEmpty()) {
        m_ctrlDown = false;
        m_ctrlDirty = false;
        m_ctrlFired = false;
        m_lastCtrlUp = 0;
        return;
    }
    const bool down = CtrlKeyDown();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    /* 只有 Ctrl 按住（查组合键）或刚有一次干净抬起、还在 450ms 窗口内（查点击/其它键）
       才需要扫全键盘；平时空闲不扫，避免 25Hz×254 个 GetAsyncKeyState。 */
    if (!down && m_lastCtrlUp > 0 && now - m_lastCtrlUp > 450) m_lastCtrlUp = 0;
    const bool other = (down || m_lastCtrlUp > 0) ? OtherInputDown() : false;
    /* 组合信号：Ctrl 之外还有键/鼠标键按住 → 本次按住不干净；若正处于两次按下之间，
       直接撤销武装（Ctrl+V、Ctrl+点击、Ctrl+拖选都不算双击 Ctrl）。 */
    if (other) {
        m_ctrlDirty = true;
        if (!down) m_lastCtrlUp = 0;
    }
    if (down && !m_ctrlDown) {
        m_ctrlDirty = other;   /* 按下瞬间已带组合键：这次按下本身就不干净 */
        if (!m_ctrlDirty && m_lastCtrlUp > 0 && now - m_lastCtrlUp <= 450) {
            m_lastCtrlUp = 0;
            m_ctrlFired = true;
            if (m_openByName) m_openByName(target);
        }
    } else if (!down && m_ctrlDown) {
        if (m_ctrlFired) {
            m_ctrlFired = false;   /* 触发那一下的抬起被消耗，不再武装下一轮 */
        } else if (!m_ctrlDirty && !other) {
            m_lastCtrlUp = QDateTime::currentMSecsSinceEpoch();
        }
        if (m_ctrlDirty || other) m_lastCtrlUp = 0;
    }
    m_ctrlDown = down;
}

} // namespace xjs
