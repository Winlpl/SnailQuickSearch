#pragma once
/*
 * xjs_settings_system_port.h — 设置页的系统集成端口
 *
 * 开机自启、URL 协议、资源管理器右键、双击 Ctrl 目标与内存页锁定都由平台侧
 * 适配器落到 shell/热键/系统调用；设置窗本身不再 include 平台实现头。
 */
#include <QString>

#include "xjs_memlock_status.h"

namespace xjs {

class SettingsSystemPort {
public:
    virtual ~SettingsSystemPort() = default;

    virtual bool StartWithWindows() const = 0;
    virtual bool SetStartWithWindows(bool on) = 0;
    virtual bool UrlProtocolRegistered() const = 0;
    virtual bool SetUrlProtocol(bool on) = 0;
    virtual bool SetExplorerMenu(bool on, const QString& text) = 0;
    virtual void SetDoubleCtrlTarget(const QString& name) = 0;

    virtual bool MemLockSupported() const = 0;
    virtual int  MemLockQuery() const = 0;
    virtual bool MemLockApply(bool enable) = 0;
};

/* 宿主启动期注入；未注入时所有系统动作按“不可用/失败”处理。 */
void SetSettingsSystemPort(SettingsSystemPort* port);

} // namespace xjs
