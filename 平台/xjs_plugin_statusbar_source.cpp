#include "xjs_plugin_statusbar_source.h"

#include "xjs_plugin_host.h"

namespace xjs {

QVector<PluginStatusBarItem> PluginStatusBarSource::Items() const {
    return PluginHost::Instance().StatusBarItems();
}

} // namespace xjs
