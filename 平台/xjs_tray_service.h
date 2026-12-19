#pragma once
/*
 * xjs_tray_service.h — 进程级托盘服务
 *
 * 托盘不属于某一扇搜索窗：主窗关闭/隐藏到托盘后图标还得在，插件自建窗也不能各自
 * 抢一份托盘。这里只保留一个 QSystemTrayIcon 与一份自绘菜单，动作由组装点注入。
 */
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>

class QWidget;
class QSystemTrayIcon;

namespace xjs {

class TrayService final : public QObject {
public:
    /* 托盘菜单的四条动作；由主窗在组装时注入，服务本身不认识窗口类。 */
    struct Actions {
        std::function<void()> restore;
        std::function<void()> settings;
        std::function<void()> update;
        std::function<void()> exitApp;
    };

    static TrayService& Instance();

    /* owner 只作为自绘菜单的父窗口；同一进程只建一份图标。 */
    void EnsureStarted(QWidget* owner, const Actions& actions);
    void EnsureStarted(QWidget* owner);      /* 已建过：补一次 show，不换动作 */
    bool IsVisible() const;
    /* level：0 信息 / 1 警告 / 2 错误 */
    void ShowMessage(const QString& text, int level, int ms);
    void Stop();

private:
    explicit TrayService(QObject* parent = nullptr);
    ~TrayService() override;

    void EnsureStartedImpl(QWidget* owner, const Actions* actions);
    void ShowMenu();

    /* 关闭即销毁口径：主窗随时可能被销毁，owner 用 QPointer 自动置空，
       下游 ShowMenu 必须先判空再取（悬垂指针会直接崩在托盘右键上）。 */
    QPointer<QWidget> m_owner;
    QSystemTrayIcon* m_icon = nullptr;
    QPointer<QWidget> m_menu;
    Actions m_actions;
    bool m_quitHook = false;
};

} // namespace xjs
