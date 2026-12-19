#pragma once
/*
 * xjs_statusbar_plugin_source.h — 状态栏插件项端口
 *
 * 界面层只拿 PluginStatusBarItem 这一份核心数据；插件宿主由平台侧适配器查询。
 * 未注入时状态栏只显示内置状态文字，不显示任何插件徽标。
 */
#include <QVector>

#include "xjs_sidebar_model.h"

namespace xjs {

class StatusBarPluginSource {
public:
    virtual ~StatusBarPluginSource() = default;
    virtual QVector<PluginStatusBarItem> Items() const = 0;
};

void SetStatusBarPluginSource(StatusBarPluginSource* source);

} // namespace xjs
