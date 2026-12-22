#pragma once
/*
 * xjs_crash.h — 致命崩溃取证（只落盘文本报告，不碰 Qt/窗口/恢复流程）
 *
 * Windows 默认目录 `%LOCALAPPDATA%\蜗牛快搜\crash`；Linux `$XDG_STATE_HOME` 或
 * `~/.local/state/蜗牛快搜/crash`；macOS `~/Library/Logs/蜗牛快搜/crash`；
 * `XJS_QT_CRASH_DIR` 可覆盖（供回归探针/单独隔离）。
 * 报告只含版本、系统环境、阶段、异常码、模块文件名与调用栈偏移，不采集
 * 搜索词、历史、文件路径等用户数据；`模块:` 只保留 exe 文件名。
 */
#include <string>

namespace xjs {

/* 安装崩溃处理器并创建报告目录；进程入口最早调用一次。 */
void CrashInstall();

/* 记录当前阶段标记；字符串必须是静态生命周期（init / settings.open …）。 */
void CrashSetPhase(const char* phase);

/* 补齐报告头（启动期调用；实现复制进定长缓冲，不保留入参指针）。 */
void CrashSetMeta(const char* version, const char* buildTime,
                  const char* systemText, const char* languageCode);

/* 崩溃诊断总开关（默认开）。关 = 致命异常只交回系统，不写本地报告。 */
void CrashSetEnabled(bool enabled);

/* 崩溃报告目录（UTF-8）；CrashInstall 之前返回空串。供启动扫描/设置页打开目录共用。 */
std::string CrashDirectoryUtf8();

} // namespace xjs