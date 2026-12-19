#pragma once
/*
 * xjs_crash.h — Qt 宿主崩溃取证常驻设施：阶段标记 + 致命异常文本栈。
 *
 * 【职责】只做致命异常捕获与文本落盘；不碰 Qt、不碰窗口、不做恢复。
 * 【线程】CrashSetPhase 可在任意线程调用；阶段字符串必须是静态生命周期字面量
 *         （实现只保存指针，不复制内容）。
 * 【平台】Windows 走 VEH；Linux/macOS 走致命信号。调用点不需要条件编译。
 */
namespace xjs {

/* 安装异常/信号处理器并准备落盘目录（默认 Windows %LOCALAPPDATA%\蜗牛快搜\crash；
   Linux $XDG_STATE_HOME 或 ~/.local/state/蜗牛快搜/crash；macOS ~/Library/Logs/蜗牛快搜/crash；
   XJS_QT_CRASH_DIR 可覆盖，供回归探针使用）。进程内只需调用一次。 */
void CrashInstall();

/* 记录当前阶段（如 "search.start" / "preview.request"），崩溃报告会带上它。 */
void CrashSetPhase(const char* phase);

} // namespace xjs
