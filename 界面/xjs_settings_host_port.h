#pragma once
/*
 * xjs_settings_host_port.h — 设置窗使用的宿主窄口
 *
 * 设置窗只通过这个端口读写所属搜索窗的配置/动作和窗口档案；不再 include
 * 平台宿主头。平台宿主实现本端口，构造/换绑设置窗时显式传入。
 */
#include <QString>
#include <QStringList>
#include <QtGlobal>

class QWidget;

namespace xjs {

struct AppWindowConfig;
struct Skin;
class Engine;
class XjsSearchWindow;

class SettingsHostPort {
public:
    virtual ~SettingsHostPort() = default;

    virtual QWidget* Widget() = 0;
    virtual XjsSearchWindow& Window() = 0;
    virtual Engine& Eng() = 0;
    virtual AppWindowConfig& Cfg() = 0;
    virtual qreal UiZoom() const = 0;
    virtual bool Topmost() const = 0;
    virtual const QString& ProfileId() const = 0;
    virtual const QString& ProfileName() const = 0;
    virtual void PersistConfig() = 0;
    virtual void ReloadFilterCategories() = 0;
    virtual void RequeryNow() = 0;
    virtual bool ApplyHotkey(int mod, int vk) = 0;
    virtual bool HotkeyActive() const = 0;
    virtual bool HotkeyManaged() const = 0;
    virtual void ApplyTaskbarIcon(bool on) = 0;
    virtual void ApplyTopmost(bool on) = 0;
    virtual void ApplyUiZoom(int tenths) = 0;
    /* 所属窗口当前皮肤色板（设置窗按 owner 取色，不读全局镜像） */
    virtual const Skin& SkinColors() const = 0;
    /* 换肤唯一入口（设置窗 / 插件 / URL 共用）：只换 owner 窗口皮肤并即时落本窗档案 */
    virtual bool ApplySkinByName(const QString& name) = 0;
    /* 换语言唯一入口：只换 owner 窗口语言并即时落本窗档案；主窗额外认领进程默认表 */
    virtual bool ApplyLanguageByName(const QString& lang) = 0;
    virtual void ApplyDefaultSort(const QString& field, bool asc) = 0;
    /* 语言切换后状态栏文字是缓存值（共 N 项/就绪索引等），必须按新语言重算；
       只重绘不会改已缓存的字符串。 */
    virtual void RefreshStatusText() = 0;
    virtual void RepaintOwner() = 0;
    /* 设置窗换肤后通知插件自建窗（端口只传动作，不把平台插件宿主头带进 xjs_ui）。 */
    virtual void NotifyPluginSkinChanged() = 0;
    /* 单盘重扫已启动：宿主接上扫描进度轮询；数据库仍只在退出时保存。 */
    virtual void NotifyDriveScanStarted() = 0;
    /* 以管理员身份重启当前进程；用户取消 UAC / 无权限返回 false。 */
    virtual bool RelaunchAsAdmin() = 0;

    virtual QStringList ProfileNamesList() const = 0;
    virtual int PendingSearchIconsValue() const = 0;
    virtual void IndexRebuilt() = 0;
    virtual int ProfileIndexOfIdValue(const QString& id) const = 0;
    virtual bool ProfileOpened(int idx) const = 0;
    virtual int PrivateModeCountOf(const QString& name) const = 0;
    virtual bool RenameProfileAtValue(int idx, const QString& rawName, QString* err) = 0;
    virtual bool DeleteProfileAtValue(int idx) = 0;
    virtual int ProfileHotkeyVkValue(int idx) const = 0;
    virtual int ProfileHotkeyModValue(int idx) const = 0;
};

} // namespace xjs
