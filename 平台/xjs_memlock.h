#pragma once
/*
 * xjs_memlock.h — 内存页锁定（现有版 核心/xjs_memlock.cpp 的跨平台入口）
 *
 * 状态 = 系统策略是否给本账户授予“锁定内存页”权限 × 进程令牌是否已持有该特权。
 * Windows 走 LSA 账户权限；Linux/macOS 没有同款系统级账户权限，开关置灰。
 * 不落配置：系统策略本身就是事实源，开关勾选态每次按查询结果现画。
 */
#include <QString>

#include "xjs_memlock_status.h"

namespace xjs {

int  MemLockQuery();                 /* 策略侧 × 令牌侧 → 状态常量 */
bool MemLockApply(bool enable);      /* 授予/移除本账户权限（Windows 需管理员） */
bool MemLockSupported();             /* 当前平台是否有同款系统级账户权限 */

} // namespace xjs
