#include "xjs_plugin_category_icon_source.h"

#include "xjs_plugin_host.h"

namespace xjs {

QString PluginCategoryIconSource::IconPath(const QString& pluginId,
                                           const QString& iconId) const {
    return PluginHost::Instance().CategoryIconPath(pluginId, iconId);
}

QVector<CategoryPluginIcon> PluginCategoryIconSource::Icons() const {
    QVector<CategoryPluginIcon> out;
    for (const PluginIconInfo& info : PluginHost::Instance().CategoryIcons()) {
        CategoryPluginIcon icon;
        icon.pluginId = info.pluginId;
        icon.pluginName = info.pluginName;
        icon.iconId = info.iconId;
        icon.name = info.name;
        out.push_back(icon);
    }
    return out;
}

} // namespace xjs
