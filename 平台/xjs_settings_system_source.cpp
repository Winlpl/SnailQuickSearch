#include "xjs_settings_system_source.h"

#include "xjs_host_window.h"
#include "xjs_memlock.h"
#include "xjs_shell.h"

namespace xjs {

bool SettingsSystemSource::StartWithWindows() const {
    return ::xjs::IsStartWithWindows();
}

bool SettingsSystemSource::SetStartWithWindows(bool on) {
    return ::xjs::SetStartWithWindows(on);
}

bool SettingsSystemSource::UrlProtocolRegistered() const {
    return ::xjs::IsUrlProtocolRegistered();
}

bool SettingsSystemSource::SetUrlProtocol(bool on) {
    return ::xjs::SetUrlProtocol(on);
}

bool SettingsSystemSource::SetExplorerMenu(bool on, const QString& text) {
    return ::xjs::SetExplorerMenu(on, text);
}

void SettingsSystemSource::SetDoubleCtrlTarget(const QString& name) {
    ::xjs::SetDoubleCtrlTarget(name);
}

bool SettingsSystemSource::MemLockSupported() const {
    return ::xjs::MemLockSupported();
}

int SettingsSystemSource::MemLockQuery() const {
    return ::xjs::MemLockQuery();
}

bool SettingsSystemSource::MemLockApply(bool enable) {
    return ::xjs::MemLockApply(enable);
}

} // namespace xjs
