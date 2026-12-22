#include "xjs_crash.h"

#include <string>

#ifdef _WIN32

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <string>

namespace xjs {
namespace {

std::atomic<const char*> g_phase{"init"};
volatile LONG g_busy = 0;
volatile LONG g_enabled = 1;
wchar_t g_dumpDir[MAX_PATH] = {};
bool g_installed = false;
char g_metaVersion[64] = "?";
char g_metaBuild[64] = "?";
char g_metaSystem[256] = "?";
char g_metaLanguage[64] = "?";

void WriteLine(HANDLE f, const wchar_t* fmt, ...);

void CopyMeta(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    if (!src) src = "";
    size_t i = 0;
    for (; src[i] && i + 1 < cap; ++i)
        dst[i] = (src[i] == '\r' || src[i] == '\n' || src[i] == '\t') ? ' ' : src[i];
    dst[i] = 0;
}

void WriteUtf8Line(HANDLE f, const wchar_t* label, const char* utf8) {
    wchar_t w[512] = {};
    if (utf8 && *utf8) {
        const int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, _countof(w));
        if (n <= 0) w[0] = 0;
    }
    WriteLine(f, L"%s%s\r\n", label, w);
}

/* 只记录明确致命的异常码；良性探测（线程命名、断点、调试输出）不落盘、不拦截。 */
bool IsFatalCode(DWORD code) {
    switch (code) {
    case 0xC0000005: // ACCESS_VIOLATION
    case 0xC000001D: // ILLEGAL_INSTRUCTION
    case 0xC0000094: // INTEGER_DIVIDE_BY_ZERO
    case 0xC00000FD: // STACK_OVERFLOW
    case 0xC0000374: // HEAP_CORRUPTION
    case 0xC0000409: // STACK_BUFFER_OVERRUN / FAST_FAIL
    case 0xC0000602: // FAIL_FAST
        return true;
    default:
        return false;
    }
}

void EnsureDir(const wchar_t* path) {
    if (!path || !*path) return;
    wchar_t tmp[MAX_PATH] = {};
    wcsncpy_s(tmp, path, _TRUNCATE);
    /* 跳过盘符/UNC 前缀，逐级建目录；已存在时 CreateDirectoryW 返回 ERROR_ALREADY_EXISTS，忽略。 */
    for (wchar_t* p = tmp + 3; *p; ++p) {
        if (*p != L'\\') continue;
        *p = 0;
        CreateDirectoryW(tmp, nullptr);
        *p = L'\\';
    }
    CreateDirectoryW(tmp, nullptr);
}

void WriteLine(HANDLE f, const wchar_t* fmt, ...) {
    wchar_t buf[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    DWORD wrote = 0;
    WriteFile(f, buf, DWORD(wcslen(buf) * sizeof(wchar_t)), &wrote, nullptr);
}

void WriteReport(DWORD code, void* addr, DWORD tid) {
    if (!g_dumpDir[0]) return;
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    wchar_t path[MAX_PATH] = {};
    swprintf_s(path, L"%s\\snailqt_crash_%04u%02u%02u_%02u%02u%02u_pid%lu.txt",
               g_dumpDir, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
               GetCurrentProcessId());
    HANDLE f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;

    const wchar_t bom = 0xFEFF;
    DWORD wrote = 0;
    WriteFile(f, &bom, sizeof(bom), &wrote, nullptr);

    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const wchar_t* exeBase = wcsrchr(exe, L'\\');
    exeBase = exeBase ? exeBase + 1 : exe;
    WriteLine(f, L"蜗牛快搜 Qt 宿主崩溃取证\r\n");
    WriteLine(f, L"时间: %04u-%02u-%02u %02u:%02u:%02u\r\n",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    WriteUtf8Line(f, L"软件版本: ", g_metaVersion);
    WriteUtf8Line(f, L"编译时间: ", g_metaBuild);
    WriteUtf8Line(f, L"系统: ", g_metaSystem);
    WriteUtf8Line(f, L"界面语言: ", g_metaLanguage);
    WriteUtf8Line(f, L"阶段: ", g_phase.load(std::memory_order_relaxed));
    WriteLine(f, L"异常: 0x%08X\r\n", code);
    WriteLine(f, L"地址: 0x%p\r\n", addr);
    WriteLine(f, L"线程: %lu  进程: %lu\r\n", tid, GetCurrentProcessId());
    WriteLine(f, L"模块: %s\r\n", exeBase);
    WriteLine(f, L"栈:\r\n");

    void* frames[64] = {};
    const USHORT n = CaptureStackBackTrace(0, _countof(frames), frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        HMODULE mod = nullptr;
        wchar_t mn[MAX_PATH] = L"?";
        const wchar_t* base = mn;
        if (frames[i] &&
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(frames[i]), &mod) &&
            mod) {
            GetModuleFileNameW(mod, mn, MAX_PATH);
            for (const wchar_t* q = mn; *q; ++q)
                if (*q == L'\\') base = q + 1;
            const auto off = static_cast<unsigned long long>(
                reinterpret_cast<const BYTE*>(frames[i]) - reinterpret_cast<const BYTE*>(mod));
            WriteLine(f, L"  #%02u %s+0x%llx\r\n", i, base, off);
        } else {
            WriteLine(f, L"  #%02u 0x%p\r\n", i, frames[i]);
        }
    }
    FlushFileBuffers(f);
    CloseHandle(f);
}

LONG CALLBACK CrashFilter(PEXCEPTION_POINTERS ei) {
    if (!ei || !ei->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    if (g_enabled == 0) return EXCEPTION_CONTINUE_SEARCH;
    const DWORD code = ei->ExceptionRecord->ExceptionCode;
    if (!IsFatalCode(code)) return EXCEPTION_CONTINUE_SEARCH;
    /* VEH 可在任意线程并发进入（UI/引擎/插件线程同时崩），只让第一个写报告。 */
    if (InterlockedCompareExchange(&g_busy, 1, 0) != 0) return EXCEPTION_CONTINUE_SEARCH;
    WriteReport(code, ei->ExceptionRecord->ExceptionAddress, GetCurrentThreadId());
    InterlockedExchange(&g_busy, 0);
    return EXCEPTION_CONTINUE_SEARCH; // 只取证不吞异常，后续处理器/WER 照常工作
}

} // namespace

void CrashInstall() {
    if (g_installed) return;
    g_installed = true;

    wchar_t dir[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"XJS_QT_CRASH_DIR", dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            wcscat_s(dir, L"\\蜗牛快搜\\crash");
        } else {
            GetModuleFileNameW(nullptr, dir, MAX_PATH);
            wchar_t* cut = wcsrchr(dir, L'\\');
            if (cut) *cut = 0;
        }
    }
    wcsncpy_s(g_dumpDir, dir, _TRUNCATE);
    EnsureDir(g_dumpDir);

    AddVectoredExceptionHandler(1, CrashFilter);
}

void CrashSetPhase(const char* phase) {
    g_phase.store(phase ? phase : "?", std::memory_order_relaxed);
}

void CrashSetMeta(const char* version, const char* buildTime,
                  const char* systemText, const char* languageCode) {
    CopyMeta(g_metaVersion, sizeof(g_metaVersion), version);
    CopyMeta(g_metaBuild, sizeof(g_metaBuild), buildTime);
    CopyMeta(g_metaSystem, sizeof(g_metaSystem), systemText);
    CopyMeta(g_metaLanguage, sizeof(g_metaLanguage), languageCode);
}

void CrashSetEnabled(bool enabled) {
    InterlockedExchange(&g_enabled, enabled ? 1 : 0);
}

std::string CrashDirectoryUtf8() {
    if (!g_dumpDir[0]) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, g_dumpDir, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, g_dumpDir, -1, out.data(), n, nullptr, nullptr);
    return out;
}

} // namespace xjs

#else

/* Linux/macOS 崩溃取证：与 Windows 分支同口径——只记录真正致命的信号，
   写一份带阶段标记和栈地址的文本报告，然后恢复默认处理让系统继续 core/终止。
   信号处理函数里不碰 Qt、不分配大对象，只用 open/write/backtrace。 */
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <execinfo.h>

namespace xjs {
namespace {

std::atomic<const char*> g_phase{"init"};
volatile sig_atomic_t g_busy = 0;
volatile sig_atomic_t g_enabled = 1;
char g_dumpDir[4096] = {};
bool g_installed = false;
char g_metaVersion[64] = "?";
char g_metaBuild[64] = "?";
char g_metaSystem[256] = "?";
char g_metaLanguage[64] = "?";

void CopyMeta(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    if (!src) src = "";
    size_t i = 0;
    for (; src[i] && i + 1 < cap; ++i)
        dst[i] = (src[i] == '\r' || src[i] == '\n' || src[i] == '\t') ? ' ' : src[i];
    dst[i] = 0;
}

void EnsureDir(const char* path) {
    if (!path || !*path) return;
    char tmp[4096] = {};
    std::snprintf(tmp, sizeof(tmp), "%s", path);
    for (char* p = tmp + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = 0;
        ::mkdir(tmp, 0700);
        *p = '/';
    }
    ::mkdir(tmp, 0700);
}

void WriteAll(int fd, const char* data, size_t size) {
    while (size > 0) {
        const ssize_t n = ::write(fd, data, size);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return;
        }
        data += n;
        size -= static_cast<size_t>(n);
    }
}

void WriteLine(int fd, const char* fmt, ...) {
    char buf[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0)
        WriteAll(fd, buf, static_cast<size_t>(n < static_cast<int>(sizeof(buf))
                                                  ? n
                                                  : static_cast<int>(sizeof(buf)) - 1));
}

const char* SignalName(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGABRT: return "SIGABRT";
    case SIGBUS:  return "SIGBUS";
    case SIGILL:  return "SIGILL";
    case SIGFPE:  return "SIGFPE";
    default:      return "SIG?";
    }
}

void WriteReport(int sig, void* addr) {
    if (!g_dumpDir[0]) return;
    std::time_t now = std::time(nullptr);
    struct tm tmv = {};
    localtime_r(&now, &tmv);
    char path[8192] = {};
    std::snprintf(path, sizeof(path),
                  "%s/snailqt_crash_%04d%02d%02d_%02d%02d%02d_pid%ld.txt",
                  g_dumpDir, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                  tmv.tm_hour, tmv.tm_min, tmv.tm_sec,
                  static_cast<long>(::getpid()));
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;

    const char* phase = g_phase.load(std::memory_order_relaxed);
    if (!phase) phase = "?";
    WriteLine(fd, "蜗牛快搜 Qt 宿主崩溃取证\n");
    WriteLine(fd, "时间: %04d-%02d-%02d %02d:%02d:%02d\n",
              tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
              tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    WriteLine(fd, "软件版本: %s\n", g_metaVersion);
    WriteLine(fd, "编译时间: %s\n", g_metaBuild);
    WriteLine(fd, "系统: %s\n", g_metaSystem);
    WriteLine(fd, "界面语言: %s\n", g_metaLanguage);
    WriteLine(fd, "阶段: %s\n", phase);
    WriteLine(fd, "信号: %d (%s)\n", sig, SignalName(sig));
    WriteLine(fd, "地址: %p\n", addr);
    WriteLine(fd, "进程: %ld\n", static_cast<long>(::getpid()));
    WriteLine(fd, "栈:\n");

    void* frames[64] = {};
    const int n = ::backtrace(frames, 64);
    for (int i = 0; i < n; ++i) WriteLine(fd, "  #%02d %p\n", i, frames[i]);

    ::close(fd);
}

void CrashHandler(int sig, siginfo_t* info, void*) {
    /* 关闭崩溃诊断时只交回系统默认动作，不落盘报告。 */
    if (!g_enabled) {
        ::signal(sig, SIG_DFL);
        ::raise(sig);
        ::_exit(128 + sig);
    }
    /* 多个线程同时崩时只让第一个写报告；其余线程直接交回默认处理。 */
    if (__atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQ_REL) != 0) {
        ::signal(sig, SIG_DFL);
        ::raise(sig);
        return;
    }
    WriteReport(sig, info ? info->si_addr : nullptr);

    /* 只取证不吞：恢复默认动作并解除本信号阻塞，让系统继续 core/终止。 */
    struct sigaction sa = {};
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    ::sigaction(sig, &sa, nullptr);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, sig);
    ::sigprocmask(SIG_UNBLOCK, &set, nullptr);
    ::raise(sig);
    ::_exit(128 + sig);
}

} // namespace

void CrashInstall() {
    if (g_installed) return;
    g_installed = true;

    const char* env = std::getenv("XJS_QT_CRASH_DIR");
    if (env && *env) {
        std::snprintf(g_dumpDir, sizeof(g_dumpDir), "%s", env);
    } else {
        const char* home = std::getenv("HOME");
        if (!home || !*home) home = ".";
#if defined(__APPLE__)
        std::snprintf(g_dumpDir, sizeof(g_dumpDir), "%s/Library/Logs/蜗牛快搜/crash", home);
#else
        const char* state = std::getenv("XDG_STATE_HOME");
        if (state && *state)
            std::snprintf(g_dumpDir, sizeof(g_dumpDir), "%s/蜗牛快搜/crash", state);
        else
            std::snprintf(g_dumpDir, sizeof(g_dumpDir), "%s/.local/state/蜗牛快搜/crash", home);
#endif
    }
    EnsureDir(g_dumpDir);

    struct sigaction sa = {};
    sa.sa_sigaction = CrashHandler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    const int signals[] = {SIGSEGV, SIGABRT, SIGBUS, SIGILL, SIGFPE};
    for (int sig : signals) ::sigaction(sig, &sa, nullptr);
}

void CrashSetPhase(const char* phase) {
    g_phase.store(phase ? phase : "?", std::memory_order_relaxed);
}

void CrashSetMeta(const char* version, const char* buildTime,
                  const char* systemText, const char* languageCode) {
    CopyMeta(g_metaVersion, sizeof(g_metaVersion), version);
    CopyMeta(g_metaBuild, sizeof(g_metaBuild), buildTime);
    CopyMeta(g_metaSystem, sizeof(g_metaSystem), systemText);
    CopyMeta(g_metaLanguage, sizeof(g_metaLanguage), languageCode);
}

void CrashSetEnabled(bool enabled) {
    __atomic_store_n(&g_enabled, enabled ? 1 : 0, __ATOMIC_RELEASE);
}

std::string CrashDirectoryUtf8() {
    return g_dumpDir[0] ? std::string(g_dumpDir) : std::string();
}

} // namespace xjs

#endif
