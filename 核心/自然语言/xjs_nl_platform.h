#pragma once
/*
 * xjs_nl_platform.h — 参照自然语言模块唯一用到的平台原语（盘符枚举 + 毫秒时钟）。
 *
 * 模块口径：自然语言层不引 Qt / 不引主程序头。Windows 直接走系统 API（与参照一致）；
 * 非 Windows 没有盘符概念 —— 枚举恒为空，句子里的 `D盘` 会按"本机没有这个盘"报读不懂，
 * 这是诚实失败，不伪造一个不存在的根目录。
 */
#include "xjs_nl_crt.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

static inline unsigned long long XjsTickMs() { return (unsigned long long)GetTickCount64(); }

#else  /* !_WIN32 */

#include <chrono>
#include <cstdint>

typedef unsigned int UINT;
typedef uint32_t DWORD;

#ifndef MAX_PATH
#define MAX_PATH 260
#endif
#define DRIVE_UNKNOWN 0
#define DRIVE_NO_ROOT_DIR 1
#define DRIVE_REMOVABLE 2
#define DRIVE_FIXED 3
#define DRIVE_REMOTE 4
#define DRIVE_CDROM 5
#define DRIVE_RAMDISK 6

static inline DWORD GetLogicalDrives() { return 0; }
static inline UINT GetDriveTypeW(const wchar_t*) { return DRIVE_NO_ROOT_DIR; }
static inline UINT GetSystemDirectoryW(wchar_t*, UINT) { return 0; }
static inline unsigned long long XjsTickMs() {
    using namespace std::chrono;
    return (unsigned long long)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

#endif  /* _WIN32 */
