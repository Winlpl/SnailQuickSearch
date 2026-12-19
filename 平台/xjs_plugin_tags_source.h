#pragma once
/*
 * xjs_plugin_tags_source.h — 托管标签/搜索模式端口（平台适配器）
 *
 * 将 PluginHost 的托管标签、搜索模式与 OnTagRequest 查询落到界面窄口。
 */
#include "xjs_tags_plugin_source.h"

namespace xjs {

class PluginTagsSource final : public TagsPluginSource {
public:
    bool HostedTagByAlias(const QString& alias, HostedTagInfo* out) const override;
    bool HostedTagById(const QString& pluginId, const QString& tagId,
                       HostedTagInfo* out) const override;
    QVector<PluginModeInfo> SearchModes() const override;
    bool TagRequest(const QString& pluginId, const QString& reqJson,
                    QString* out) const override;
};

} // namespace xjs
