#pragma once
/*
 * xjs_market_plugin_source.h — 插件商城窗的插件注册表端口
 *
 * 商城窗只负责呈现与开关交互；清单、详情状态和启停都由平台侧适配器落到
 * PluginHost 的窄口，避免界面层直接 include 插件宿主。
 */
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace xjs {

class MarketPluginSource {
public:
    virtual ~MarketPluginSource() = default;
    virtual QJsonArray ListJson() const = 0;
    virtual QJsonObject StateJson(const QString& id) const = 0;
    /* 详情页声明式配置：schema 来自清单「配置」，values 为当前生效值（键=清单「键」）。 */
    virtual QJsonArray ConfigSchema(const QString& id) const = 0;
    virtual QJsonObject ConfigValues(const QString& id) const = 0;
    virtual bool SetConfigValues(const QString& id, const QJsonObject& values,
                                 QString* err = nullptr) = 0;
    virtual bool ConfigCommand(const QString& id, const QString& key, QString* err = nullptr) = 0;
    virtual bool SetEnabled(const QString& id, bool enabled, QString* err = nullptr) = 0;
    virtual bool Uninstall(const QString& id, QString* err = nullptr) = 0;
};

void SetMarketPluginSource(MarketPluginSource* source);

} // namespace xjs
