#pragma once
/*
 * xjs_plugin_category_icon_source.h — 分类图标插件端口（平台适配器）
 *
 * 界面层只认 CategoryIconPluginSource 的窄口；本适配器把 PluginHost 的清单
 * 查询翻译成界面投影类型，避免界面库直接 include 插件宿主头。
 */
#include "xjs_category_icons.h"

namespace xjs {

class PluginCategoryIconSource final : public CategoryIconPluginSource {
public:
    QString IconPath(const QString& pluginId, const QString& iconId) const override;
    QVector<CategoryPluginIcon> Icons() const override;
};

} // namespace xjs
