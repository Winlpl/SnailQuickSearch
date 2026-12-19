#include "xjs_plugin_market_source.h"

#include "xjs_plugin_host.h"

namespace xjs {

QJsonArray PluginMarketSource::ListJson() const {
    return PluginHost::Instance().ListJson();
}

QJsonObject PluginMarketSource::StateJson(const QString& id) const {
    return PluginHost::Instance().StateJson(id);
}

QJsonArray PluginMarketSource::ConfigSchema(const QString& id) const {
    return PluginHost::Instance().ConfigSchema(id);
}

QJsonObject PluginMarketSource::ConfigValues(const QString& id) const {
    return PluginHost::Instance().ConfigValues(id);
}

bool PluginMarketSource::SetConfigValues(const QString& id, const QJsonObject& values,
                                         QString* err) {
    return PluginHost::Instance().SetConfigValues(id, values, err);
}

bool PluginMarketSource::ConfigCommand(const QString& id, const QString& key, QString* err) {
    return PluginHost::Instance().ConfigCommand(id, key, err);
}

bool PluginMarketSource::SetEnabled(const QString& id, bool enabled, QString* err) {
    return PluginHost::Instance().SetEnabled(id, enabled, err);
}

bool PluginMarketSource::Uninstall(const QString& id, QString* err) {
    return PluginHost::Instance().Uninstall(id, err);
}

} // namespace xjs
