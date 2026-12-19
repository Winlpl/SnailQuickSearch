#pragma once
/*
 * xjs_memlock_status.h — 内存页锁定状态（跨平台数据契约）
 *
 * 只放状态常量与用户可读文案；系统策略查询/授权动作仍在平台层。
 */
#include <QString>

namespace xjs {

enum {
    MemLockEnabled    = 1,    /* 策略已授予 + 令牌已持有且启用 = 当前进程可用大页 */
    MemLockGranted    = 2,    /* 策略已授予 + 令牌还没有（需注销重新登录） */
    MemLockGrantedOff = 0,    /* 策略已授予 + 令牌已持有但未启用 */
    MemLockRemoved    = 3,    /* 策略已移除 + 令牌仍持权（随注销失效） */
    MemLockNever      = -1,   /* 未配置 */
    MemLockFailed     = -2    /* 系统调用失败 */
};

inline QString MemLockStateText(int st) {
    switch (st) {
    case MemLockEnabled:    return QStringLiteral("已启用, 当前进程可用大页");
    case MemLockGranted:    return QStringLiteral("已授予, 注销重新登录后生效");
    case MemLockGrantedOff: return QStringLiteral("已授予, 当前进程未启用");
    case MemLockRemoved:    return QStringLiteral("授权已被移除 (本会话仍持有权限, 注销/重启后失效), 重新开启可恢复授权");
    case MemLockNever:      return QStringLiteral("未配置 (默认关闭)");
    default:                return QStringLiteral("系统调用失败, 状态未知");
    }
}

} // namespace xjs
