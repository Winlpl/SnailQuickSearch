#pragma once

#include <QJsonObject>
#include <QPointer>
#include <QStringList>

#include <functional>

class QWidget;

namespace xjs {

class XjsSettingsWindow;
class SettingsHostPort;

/* 设置窗进程单例的唯一 owner。
   打开/换绑/关闭/按 owner 过滤，以及插件/MCP 的设置窗查询与事件注入
   都收在这里，宿主不再序列化设置窗 UI 状态。 */
class SettingsWindowService {
public:
    static SettingsWindowService& Instance();

    /* 复用或新建单例；返回当前窗口。首次创建才定位，后续只重绑 owner 并原位显示。 */
    XjsSettingsWindow* Open(SettingsHostPort* owner, int cat, bool scrollScope, bool topmost);

    bool IsOpen() const;
    void Close();
    bool RebindIfOwner(SettingsHostPort* oldOwner, SettingsHostPort* newOwner);

    /* 宿主对已开设置窗的窄操作：标题、缩放、重绘、提层、可见性、隐藏。
       宿主不再拿 XjsSettingsWindow*，也不再关心 UI 类细节。 */
    void SyncOwnerTitle(SettingsHostPort* owner);
    void SetPageZoom(SettingsHostPort* owner, int tenths);
    void RefreshIfOwner(SettingsHostPort* owner);
    void RaiseIfOwner(SettingsHostPort* owner);
    bool IsVisibleForOwner(SettingsHostPort* owner) const;
    void HideForOwner(SettingsHostPort* owner);

    /* 子窗置顶跟随：平台置顶原语由宿主注入；服务只负责在开窗/主窗置顶变化时
       把当前设置窗同步到同一 z-order 档。 */
    using TopmostApplier = std::function<void(QWidget*, bool)>;
    void SetTopmostApplier(TopmostApplier applier);
    void SyncTopmost(SettingsHostPort* owner, bool on);

    /* 插件/MCP 桥接：状态、布局、页名、可见控件、输入注入。 */
    QWidget* VisibleWidget() const;
    QStringList PageNames() const;
    QString StateJson() const;
    QJsonObject LayoutJson() const;
    bool Input(const QString& payload, QString* err);

    /* close/state = 关闭或只读现状；其余按页名打开。open 由宿主注入，
       负责首次定位与子窗置顶同步。 */
    bool Op(SettingsHostPort* owner, const QString& op, const QString& page, bool topmost);

private:
    QPointer<XjsSettingsWindow> m_window;
    TopmostApplier m_topmost;
};

} // namespace xjs
