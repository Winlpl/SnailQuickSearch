#pragma once
/*
 * xjs_settings_general_page.h — 「通用」设置页
 *
 * 本页字段（开机自启/单实例/URL 协议/资源管理器右键/双击 Ctrl 目标）只在这里
 * 留一份草稿；XjsSettingsWindow 不再保存同名影子字段。
 */
#include <QJsonObject>

#include "xjs_settings_page.h"

namespace xjs {

struct GeneralSettingsDraft : SettingsDraft {
    bool startWithWindows = false;
    bool singleInstance = true;
    bool urlProtocol = true;
    bool contextMenu = true;
    bool crashDiag = true;
    QString doubleCtrlTarget;   /* 空 = 禁用 */
};

class GeneralSettingsPage : public SettingsPage {
public:
    QString Id() const override { return QStringLiteral("general"); }
    QString Title() const override;   /* 「设置分类.通用」 */
    void Build(SettingsForm& form, const SettingsDraft& draft,
               const SettingsPageContext& context) override;
    void Collect(SettingsForm& form, SettingsDraft& draft) override;
    bool OnAction(int action, int choice, SettingsDraft& draft,
                  const SettingsPageContext& context) override;

    /* 通用页是进程级设置：从 shell/config 读入，落盘只写本页 5 个键。 */
    void Load(const QJsonObject& persisted, bool startWithWindows, bool urlProtocol,
              const QStringList& profileNames);
    void Save(QJsonObject& persisted) const;

    GeneralSettingsDraft& Draft() { return m_draft; }
    const GeneralSettingsDraft& Draft() const { return m_draft; }

private:
    GeneralSettingsDraft m_draft;
};

} // namespace xjs
