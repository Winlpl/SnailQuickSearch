#pragma once
/*
 * xjs_settings_page.h — 设置页接口（试点）
 *
 * SettingsWindow 只保留侧栏/滚动/表单壳/弹层栈；页面通过 SettingsForm 建行，
 * 通过 SettingsDraft 持该页最小草稿，系统集成动作经 SettingsPageContext 回调注入，
 * 页面本身不 include 平台服务。当前只迁「通用」一页；其余页仍走既有 BuildBasicPages/OnAction，后续批次再迁。
 */
#include <QString>
#include <QStringList>
#include <functional>

namespace xjs {

/* 页面建表用的最小表单接口：只暴露本页需要的开关/胶囊两种行，避免页面直接碰 Card/Row。 */
class SettingsForm {
public:
    virtual ~SettingsForm() = default;
    virtual void BeginCard(const QString& title) = 0;
    virtual void AddSwitch(const QString& title, const QString& desc, int action,
                           bool checked, bool disabled = false) = 0;
    virtual void AddChoice(const QString& title, const QString& desc, const QString& value,
                           const QStringList& options, int action, bool disabled = false) = 0;
    /* 单按钮动作行：value = 按钮文案（kind 2）。 */
    virtual void AddButton(const QString& title, const QString& desc, const QString& value,
                           int action, bool disabled = false) = 0;
    virtual void EndCard() = 0;
};

/* 页面草稿基类：各页只定义自己需要的字段，不复制整份设置窗成员。 */
struct SettingsDraft {
    virtual ~SettingsDraft() = default;
};

/* 页面构建/动作需要的只读上下文；当前只有窗口档案名，后续按需增字段。 */
struct SettingsPageContext {
    QStringList profileNames;
    /* 系统集成动作由设置窗注入；页面只表达“用户改成了什么”，不直接碰平台注册表/热键服务。
       返回 false = 系统动作没有落实（权限/注册表写入失败），页面不得把开关翻成新态。 */
    std::function<bool(bool)> applyStartWithWindows;
    std::function<bool(bool)> applyUrlProtocol;
    std::function<bool(bool, const QString&)> applyExplorerMenu;
    std::function<void(const QString&)> applyDoubleCtrlTarget;
    std::function<void(bool)> applyCrashDiag;
    std::function<void()> openCrashDir;
    /* 成功/失败回执（false = 普通提示，true = 错误色） */
    std::function<void(const QString&, bool)> showNotice;
};

class SettingsPage {
public:
    virtual ~SettingsPage() = default;
    virtual QString Id() const = 0;
    virtual QString Title() const = 0;
    virtual void Build(SettingsForm& form, const SettingsDraft& draft,
                       const SettingsPageContext& context) = 0;
    virtual void Collect(SettingsForm& form, SettingsDraft& draft) = 0;
    virtual bool OnAction(int action, int choice, SettingsDraft& draft,
                          const SettingsPageContext& context) {
        (void)action;
        (void)choice;
        (void)draft;
        (void)context;
        return false;
    }
};

} // namespace xjs
