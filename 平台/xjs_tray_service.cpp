#include "xjs_tray_service.h"

#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QSystemTrayIcon>
#include <QWidget>

#include "xjs_i18n.h"
#include "xjs_menu.h"
#include "xjs_shell.h"

namespace xjs {

TrayService& TrayService::Instance() {
    static TrayService service;
    return service;
}

TrayService::TrayService(QObject* parent) : QObject(parent) {}

TrayService::~TrayService() {
    if (qApp) Stop();
}

void TrayService::EnsureStarted(QWidget* owner, const Actions& actions) {
    EnsureStartedImpl(owner, &actions);
}

void TrayService::EnsureStarted(QWidget* owner) {
    EnsureStartedImpl(owner, nullptr);
}

void TrayService::EnsureStartedImpl(QWidget* owner, const Actions* actions) {
    /* 抓帧/自动化进程不建托盘，避免测试残留图标；--autostart 要建托盘。 */
    if (IsAutomationLaunch(qApp->arguments())) return;
    /* macOS 的 isSystemTrayAvailable() 在窗口尚未 show 时可能短暂返回 false，
       但菜单栏状态项本身是系统常驻能力；这里不据此放弃，交给 show() 实际建项。 */
#ifndef Q_OS_MACOS
    if (!QSystemTrayIcon::isSystemTrayAvailable()) return;
#endif
    if (!owner) return;
    if (actions) {
        m_actions = *actions;
        m_owner = owner;
    } else if (m_owner != owner) {
        m_owner = owner;
    }
    if (!m_icon) {
        m_icon = new QSystemTrayIcon(QApplication::windowIcon(), this);
        m_icon->setToolTip(QStringLiteral("蜗牛快搜"));
        connect(m_icon, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
            if (r == QSystemTrayIcon::Context) {
                ShowMenu();
            } else if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick) {
                if (m_actions.restore) m_actions.restore();
            }
        });
    }
    if (!m_quitHook) {
        m_quitHook = true;
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { Stop(); });
    }
    m_icon->show();
}

bool TrayService::IsVisible() const {
    return m_icon && m_icon->isVisible();
}

void TrayService::ShowMessage(const QString& text, int level, int ms) {
    if (!IsVisible()) return;
    const QSystemTrayIcon::MessageIcon icon =
        level >= 2 ? QSystemTrayIcon::Critical
                   : (level == 1 ? QSystemTrayIcon::Warning : QSystemTrayIcon::Information);
    m_icon->showMessage(QStringLiteral("蜗牛快搜"), text, icon, ms);
}

/* 托盘右键菜单：项序与参照 Tray.Restore/Settings/Update/Exit 一致，仍走同一套自绘弹层。 */
void TrayService::ShowMenu() {
    /* 主窗已销毁（关闭即销毁口径）时没有可用的菜单父窗：先把主窗弄回来，
       下一拍再弹菜单 —— 不能拿已释放的 owner 去建菜单。 */
    if (!m_owner) {
        if (m_actions.restore) m_actions.restore();
        return;
    }
    if (m_menu) m_menu->close();
    QVector<MenuItem> items;
    items.push_back({mid::TrayRestore, Tr(QStringLiteral("托盘.恢复窗口")), QString(), false, false, false, false, MenuIcon::Restore});
    items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
    items.push_back({mid::Settings, Tr(QStringLiteral("通用词.设置")), QString(), false, false, false, false, MenuIcon::Gear});
    items.push_back({mid::UpdateCheck, Tr(QStringLiteral("菜单.检查更新")), QString(), false, false, false, false, MenuIcon::Update});
    items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
    items.push_back({mid::TrayExit, Tr(QStringLiteral("托盘.退出程序")), QString(), false, false, false, false, MenuIcon::Exit});
    auto* menu = XjsMenu::Show(m_owner, QCursor::pos(), items, 180);
    m_menu = menu;
    menu->onActivate = [this](int id) {
        switch (id) {
        case mid::TrayRestore:
            if (m_actions.restore) m_actions.restore();
            break;
        case mid::Settings:
            if (m_actions.settings) m_actions.settings();
            break;
        case mid::UpdateCheck:
            if (m_actions.update) m_actions.update();
            break;
        case mid::TrayExit:
            if (m_actions.exitApp) m_actions.exitApp();
            break;
        default:
            break;
        }
    };
}

void TrayService::Stop() {
    if (m_menu) {
        m_menu->close();
        m_menu = nullptr;
    }
    if (m_icon) {
        m_icon->hide();
        delete m_icon;
        m_icon = nullptr;
    }
    m_owner = nullptr;
    m_actions = {};
}

} // namespace xjs
