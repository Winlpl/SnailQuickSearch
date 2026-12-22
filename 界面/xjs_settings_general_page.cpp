#include "xjs_settings_general_page.h"

#include "xjs_i18n.h"

namespace xjs {

QString GeneralSettingsPage::Title() const {
    return Tr(QStringLiteral("设置分类.通用"));
}

void GeneralSettingsPage::Build(SettingsForm& form, const SettingsDraft& draft,
                                const SettingsPageContext& context) {
    const GeneralSettingsDraft& g = static_cast<const GeneralSettingsDraft&>(draft);
    form.BeginCard(Tr(QStringLiteral("设置.通用.启动与集成")));
#ifdef Q_OS_MACOS
    const QString startTitle = Tr(QStringLiteral("设置.通用.开机自启动Mac"));
    const QString startDesc = Tr(QStringLiteral("设置.通用.开机自启动.说明Mac"));
#elif defined(Q_OS_LINUX)
    const QString startTitle = Tr(QStringLiteral("设置.通用.开机自启动Linux"));
    const QString startDesc = Tr(QStringLiteral("设置.通用.开机自启动.说明Linux"));
#else
    const QString startTitle = Tr(QStringLiteral("设置.通用.开机自启动"));
    const QString startDesc = Tr(QStringLiteral("设置.通用.开机自启动.说明"));
#endif
    form.AddSwitch(startTitle, startDesc, 22, g.startWithWindows);
    form.AddSwitch(Tr(QStringLiteral("设置.通用.单实例")),
                   Tr(QStringLiteral("设置.通用.单实例.说明")),
                   23, g.singleInstance);
#ifdef Q_OS_MACOS
    form.AddSwitch(Tr(QStringLiteral("设置.通用.URL协议Mac")),
                   Tr(QStringLiteral("设置.通用.URL协议.说明Mac")),
                   24, g.urlProtocol, g.urlProtocol);
#elif defined(Q_OS_LINUX)
    form.AddSwitch(Tr(QStringLiteral("设置.通用.URL协议Linux")),
                   Tr(QStringLiteral("设置.通用.URL协议.说明Linux")),
                   24, g.urlProtocol);
#else
    form.AddSwitch(Tr(QStringLiteral("设置.通用.URL协议")),
                   Tr(QStringLiteral("设置.通用.URL协议.说明")),
                   24, g.urlProtocol);
#endif
#if defined(Q_OS_WIN)
    form.AddSwitch(Tr(QStringLiteral("设置.通用.右键菜单")),
                   Tr(QStringLiteral("设置.通用.右键菜单.说明")),
                   25, g.contextMenu);
#endif
    QStringList targets{Tr(QStringLiteral("通用词.禁用"))};
    for (const QString& name : context.profileNames)
        targets += name == QStringLiteral("默认窗口") ? Tr(QStringLiteral("通用词.默认窗口")) : name;
#ifdef Q_OS_MACOS
    const QString doubleKey = Tr(QStringLiteral("设置.通用.双击Command"));
    const QString doubleDesc = Tr(QStringLiteral("设置.通用.双击Command.说明"));
#else
    const QString doubleKey = Tr(QStringLiteral("设置.通用.双击Ctrl"));
    const QString doubleDesc = Tr(QStringLiteral("设置.通用.双击Ctrl.说明"));
#endif
    QString doubleValue = Tr(QStringLiteral("通用词.禁用"));
    if (!g.doubleCtrlTarget.isEmpty())
        doubleValue = g.doubleCtrlTarget == QStringLiteral("默认窗口")
                          ? Tr(QStringLiteral("通用词.默认窗口"))
                          : g.doubleCtrlTarget;
    form.AddChoice(doubleKey, doubleDesc, doubleValue, targets, 27, false);
    form.EndCard();
    form.BeginCard(Tr(QStringLiteral("设置.通用.崩溃诊断")));
    form.AddSwitch(Tr(QStringLiteral("设置.通用.崩溃诊断开关")),
                   Tr(QStringLiteral("设置.通用.崩溃诊断开关.说明")),
                   9410, g.crashDiag);
    form.AddButton(Tr(QStringLiteral("设置.通用.打开崩溃目录")),
                   Tr(QStringLiteral("设置.通用.打开崩溃目录.说明")),
                   Tr(QStringLiteral("设置.通用.打开目录")), 9411);
    form.EndCard();
}

void GeneralSettingsPage::Collect(SettingsForm&, SettingsDraft&) {
    /* 通用页五行都是即时动作，草稿在 OnAction 里更新，不存在“表单里暂存待收集”的值。 */
}

bool GeneralSettingsPage::OnAction(int action, int choice, SettingsDraft& draft,
                                   const SettingsPageContext& context) {
    GeneralSettingsDraft& g = static_cast<GeneralSettingsDraft&>(draft);
    switch (action) {
    case 22: {
        const bool want = !g.startWithWindows;
        if (context.applyStartWithWindows && !context.applyStartWithWindows(want)) {
            if (context.showNotice)
                context.showNotice(Tr(QStringLiteral("错误.开机自启动失败")), true);
            return true;   /* 开关保持原态 */
        }
        g.startWithWindows = want;
        if (context.showNotice)
            context.showNotice(want ? Tr(QStringLiteral("设置.通用.开机自启动已开启"))
                                    : Tr(QStringLiteral("设置.通用.开机自启动已关闭")), false);
        return true;
    }
    case 23:
        g.singleInstance = !g.singleInstance;
        return true;
    case 24: {
        const bool want = !g.urlProtocol;
#ifdef Q_OS_MACOS
        /* LaunchServices 没有公开的“注销 URL 协议”API：SetUrlProtocol(false) 传 NULL
           在 macOS 14 返回 paramErr 且处理器仍是本程序。开启后锁定开关，避免反复失败。 */
        if (!want) {
            if (context.showNotice)
                context.showNotice(Tr(QStringLiteral("设置.通用.URL协议无法关闭Mac")), false);
            return true;
        }
#endif
        if (context.applyUrlProtocol && !context.applyUrlProtocol(want)) {
            if (context.showNotice)
#ifdef Q_OS_MACOS
                context.showNotice(Tr(QStringLiteral("设置.通用.URL协议注册失败Mac")), true);
#else
                context.showNotice(Tr(QStringLiteral("设置.通用.URL协议注册失败权限")), true);
#endif
            return true;
        }
        g.urlProtocol = want;
        if (context.showNotice)
            context.showNotice(want ? Tr(QStringLiteral("设置.通用.URL协议已注册"))
                                    : Tr(QStringLiteral("设置.通用.URL协议已注销")), false);
        return true;
    }
    case 25: {
        const bool want = !g.contextMenu;
        /* 真实注册/注销 HKCU 三处动词；文案按当前语言写。 */
        if (context.applyExplorerMenu &&
            !context.applyExplorerMenu(want, Tr(QStringLiteral("设置.通用.右键菜单项")))) {
            if (context.showNotice)
                context.showNotice(Tr(QStringLiteral("设置.通用.右键菜单失败")), true);
            return true;
        }
        g.contextMenu = want;
        if (context.showNotice)
            context.showNotice(want ? Tr(QStringLiteral("设置.通用.右键菜单已启用"))
                                    : Tr(QStringLiteral("设置.通用.右键菜单已关闭")), false);
        return true;
    }
    case 27:
        /* 禁用 / 默认窗口 / 第 2..N 个档案：值 = 档案名，空 = 禁用。 */
        if (choice == 0) g.doubleCtrlTarget.clear();
        else if (choice > 0) g.doubleCtrlTarget = context.profileNames.value(choice - 1);
        if (context.applyDoubleCtrlTarget)
            context.applyDoubleCtrlTarget(g.doubleCtrlTarget);
        return true;
    case 9410:
        g.crashDiag = !g.crashDiag;
        if (context.applyCrashDiag) context.applyCrashDiag(g.crashDiag);
        if (context.showNotice)
            context.showNotice(g.crashDiag ? Tr(QStringLiteral("设置.通用.崩溃诊断已开启"))
                                           : Tr(QStringLiteral("设置.通用.崩溃诊断已关闭")), false);
        return true;
    case 9411:
        if (context.openCrashDir) context.openCrashDir();
        return true;
    default:
        return false;
    }
}

void GeneralSettingsPage::Load(const QJsonObject& persisted, bool startWithWindows,
                               bool urlProtocol, const QStringList& profileNames) {
    m_draft = GeneralSettingsDraft{};
    m_draft.startWithWindows = startWithWindows;
    m_draft.urlProtocol = urlProtocol;
    auto b = [&](const char* key, bool& value) {
        const QString k = QString::fromUtf8(key);
        if (persisted.contains(k))
            value = persisted.value(k).toBool();
    };
    b("开机自启", m_draft.startWithWindows);
    b("单实例", m_draft.singleInstance);
    b("URL协议", m_draft.urlProtocol);
    b("右键菜单", m_draft.contextMenu);
    b("崩溃诊断", m_draft.crashDiag);
    m_draft.doubleCtrlTarget = persisted.value(QStringLiteral("双击Ctrl目标")).toString();
    if (!m_draft.doubleCtrlTarget.isEmpty() &&
        !profileNames.contains(m_draft.doubleCtrlTarget))
        m_draft.doubleCtrlTarget.clear();   /* 档案已不在 = 目标失效 */
}

void GeneralSettingsPage::Save(QJsonObject& persisted) const {
    persisted.insert(QStringLiteral("开机自启"), m_draft.startWithWindows);
    persisted.insert(QStringLiteral("单实例"), m_draft.singleInstance);
    persisted.insert(QStringLiteral("URL协议"), m_draft.urlProtocol);
    persisted.insert(QStringLiteral("右键菜单"), m_draft.contextMenu);
    persisted.insert(QStringLiteral("崩溃诊断"), m_draft.crashDiag);
    persisted.insert(QStringLiteral("双击Ctrl目标"), m_draft.doubleCtrlTarget);
}

} // namespace xjs
