#pragma once
/*
 * xjs_tags_plugin_source.h — 托管标签/搜索模式的插件端口
 *
 * 界面层只认三件事：按别名找托管标签、列搜索模式、发 OnTagRequest。
 * 插件宿主、清单扫描与 DLL 生命周期都由平台侧适配器承担。
 */
#include <QString>
#include <QVector>

#include "xjs_plugin_ui_types.h"

namespace xjs {

class TagsPluginSource {
public:
    virtual ~TagsPluginSource() = default;
    virtual bool HostedTagByAlias(const QString& alias, HostedTagInfo* out) const = 0;
    virtual bool HostedTagById(const QString& pluginId, const QString& tagId,
                               HostedTagInfo* out) const = 0;
    virtual QVector<PluginModeInfo> SearchModes() const = 0;
    virtual bool TagRequest(const QString& pluginId, const QString& reqJson,
                            QString* out) const = 0;
};

/* 宿主启动期注入；未注入时托管标签与插件搜索模式为空，内置标签不受影响。 */
void SetTagsPluginSource(TagsPluginSource* source);

} // namespace xjs
