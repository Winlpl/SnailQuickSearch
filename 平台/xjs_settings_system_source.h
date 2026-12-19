#pragma once
/*
 * xjs_settings_system_port.h — 设置系统集成端口（平台适配器）
 *
 * 把 shell/热键/内存页锁定函数翻译成设置窗的 SettingsSystemPort。
 */
#include "xjs_settings_system_port.h"

namespace xjs {

class SettingsSystemSource final : public SettingsSystemPort {
public:
    bool StartWithWindows() const override;
    bool SetStartWithWindows(bool on) override;
    bool UrlProtocolRegistered() const override;
    bool SetUrlProtocol(bool on) override;
    bool SetExplorerMenu(bool on, const QString& text) override;
    void SetDoubleCtrlTarget(const QString& name) override;
    bool MemLockSupported() const override;
    int  MemLockQuery() const override;
    bool MemLockApply(bool enable) override;
};

} // namespace xjs
