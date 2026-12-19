#pragma once
/*
 * xjs_plugin_statusbar_source.h — 状态栏插件项端口（平台适配器）
 *
 * 只把 PluginHost 的 StatusBarItems 转成界面层的核心数据结构。
 */
#include "xjs_statusbar_plugin_source.h"

namespace xjs {

class PluginStatusBarSource final : public StatusBarPluginSource {
public:
    QVector<PluginStatusBarItem> Items() const override;
};

} // namespace xjs
