#pragma once
/*
 * xjs_hotkey_service.h — 进程级全局快捷键服务
 *
 * 负责：按档案槽登记/换绑 RegisterHotKey、双击 Ctrl 轮询。
 * 不持有窗口类：唤起动作由组装点注入；目标档案的解析仍留在宿主。
 */
#include <QObject>
#include <QString>
#include <QVector>
#include <QtGlobal>

#include <functional>

class QTimer;
class QWidget;

namespace xjs {

class GlobalHotkey;

struct HotkeyProfileSpec {
    QString profileId;
    int mod = 0;
    int vk = 0;
};

class HotkeyService final : public QObject {
public:
    static HotkeyService& Instance();

    /* openById = WM_HOTKEY 命中的档案 id；openByName = 双击 Ctrl 选中的档案名。 */
    void SetHost(QWidget* host,
                 std::function<void(const QString&)> openById,
                 std::function<void(const QString&)> openByName);
    void Clear();
    bool Managed() const { return m_host != nullptr; }

    /* 启动/关档后按档案表整体重建；vk=0 的档案不登记。 */
    void Sync(const QVector<HotkeyProfileSpec>& specs);
    /* 从进程档案表读取有效热键并整体重建，调用方不必再拼 spec。 */
    void SyncProfiles();
    bool Apply(const QString& profileId, int mod, int vk);
    bool Active(const QString& profileId) const;

    /* 双击 Ctrl 目标（原 s_doubleCtrlTarget）：空 = 禁用；按档案名匹配。 */
    QString DoubleCtrlTarget();
    void SetDoubleCtrlTarget(const QString& name);

private:
    explicit HotkeyService(QObject* parent = nullptr);
    ~HotkeyService() override;

    struct Binding {
        QString profileId;
        GlobalHotkey* key = nullptr;
    };

    void ClearBindings();
    void RemoveBinding(const QString& profileId);
    int NextId() const;
    void TickDoubleCtrl();

    QWidget* m_host = nullptr;
    QVector<Binding> m_bindings;
    std::function<void(const QString&)> m_openById;
    std::function<void(const QString&)> m_openByName;
    QTimer* m_ctrlPoll = nullptr;
    bool m_ctrlDown = false;
    bool m_ctrlDirty = false;   /* 本次按住期间混入过其它键/鼠标键：本次抬起不武装 */
    bool m_ctrlFired = false;   /* 触发键的抬起被消耗，不再武装下一轮 */
    qint64 m_lastCtrlUp = 0;
    QString m_doubleCtrlTarget;
    bool m_doubleCtrlLoaded = false;
};

} // namespace xjs
