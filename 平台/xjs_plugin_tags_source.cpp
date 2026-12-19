#include "xjs_plugin_tags_source.h"

#include "xjs_plugin_host.h"

namespace xjs {

bool PluginTagsSource::HostedTagByAlias(const QString& alias, HostedTagInfo* out) const {
    return PluginHost::Instance().HostedTagByAlias(alias, out);
}

bool PluginTagsSource::HostedTagById(const QString& pluginId, const QString& tagId,
                                     HostedTagInfo* out) const {
    return PluginHost::Instance().HostedTagById(pluginId, tagId, out);
}

QVector<PluginModeInfo> PluginTagsSource::SearchModes() const {
    return PluginHost::Instance().SearchModes();
}

bool PluginTagsSource::TagRequest(const QString& pluginId, const QString& reqJson,
                                  QString* out) const {
    return PluginHost::Instance().TagRequest(pluginId, reqJson, out);
}

} // namespace xjs
