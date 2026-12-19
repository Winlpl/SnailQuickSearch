#pragma once
/*
 * xjs_window_session.h — 搜索窗的档案身份与每窗配置
 *
 * 只承载「窗口档案 id/名称、AppWindowConfig 快照、是否新档、新档是否从全局配置
 * 初始化、快速启动标记」这些随窗口走的状态；不创建窗口、不碰 Qt 控件、不弹 UI。
 * 平台宿主通过 Initialize 注入已解析的档案 id，读写仍落在 App::Get().profiles。
 */
#include <QString>

#include "xjs_app.h"

namespace xjs {

class WindowSession {
public:
    WindowSession() = default;

    /* 档案 id 已由宿主解析（含新档分配）；newProfile = 本次是否新建档案。 */
    void Initialize(const QString& profileId, bool newProfile);

    const QString& ProfileId() const { return m_profileId; }
    const QString& Name() const { return m_name; }
    AppWindowConfig& Cfg() { return m_cfg; }
    const AppWindowConfig& Cfg() const { return m_cfg; }

    bool NewProfile() const { return m_newProfile; }
    bool HadProfileConfig() const { return m_hadProfileConfig; }
    bool QuickLaunch() const { return m_quickLaunch; }
    void SetQuickLaunch(bool on) { m_quickLaunch = on; }
    /* URL 临时窗（new=… / win=… 且 save≠1）：关闭时连档案一起删，不留在窗口管理里。 */
    bool UrlTransient() const { return m_urlTransient; }
    void SetUrlTransient(bool on) { m_urlTransient = on; }
    void SetName(const QString& name) { m_name = name; }

    /* 把当前配置（含最后搜索词）回写档案并整份保存；档案已被删除时静默不写。 */
    void PersistConfig(const QString& lastSearch);

private:
    QString m_profileId;
    QString m_name;
    AppWindowConfig m_cfg;
    bool m_newProfile = false;
    bool m_hadProfileConfig = false;
    bool m_quickLaunch = false;
    bool m_urlTransient = false;
};

} // namespace xjs
