#pragma once
/*
 * xjs_plugin_market_source.h — 插件商城窗注册表端口（平台适配器）
 *
 * 清单、详情状态与启停仍在 PluginHost；商城窗只经 Narrow 接口读取和操作。
 */
#include "xjs_market_plugin_source.h"

namespace xjs {

class PluginMarketSource final : public MarketPluginSource {
public:
    QJsonArray ListJson() const override;
    QJsonObject StateJson(const QString& id) const override;
    QJsonArray ConfigSchema(const QString& id) const override;
    QJsonObject ConfigValues(const QString& id) const override;
    bool SetConfigValues(const QString& id, const QJsonObject& values,
                         QString* err = nullptr) override;
    bool ConfigCommand(const QString& id, const QString& key, QString* err = nullptr) override;
    bool SetEnabled(const QString& id, bool enabled, QString* err = nullptr) override;
    bool Uninstall(const QString& id, QString* err = nullptr) override;
};

} // namespace xjs
