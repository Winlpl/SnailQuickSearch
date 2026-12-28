/*
 * ai_platform.h — AI 助手跨平台兼容层
 *
 * Windows 直接使用 Win32 原语；Linux / macOS 用 C++ 标准库 / POSIX / Qt 提供
 * 插件业务层需要的最小兼容集合，避免公共业务代码被平台分支淹没。
 * 与插件公共头 xjs_plugin_portable.h 配合：基础类型与路径分隔符口径来自它。
 */
#ifndef AI_PLATFORM_H
#define AI_PLATFORM_H

#include "../公共/xjs_plugin_portable.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <new>
#include <string>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <strings.h>
#include <unistd.h>

#ifndef WM_APP
#define WM_APP 0x8000
#endif
#ifndef ERROR_SUCCESS
#define ERROR_SUCCESS 0L
#endif
#ifndef ERROR_FILE_NOT_FOUND
#define ERROR_FILE_NOT_FOUND 2L
#endif
#ifndef WAIT_TIMEOUT
#define WAIT_TIMEOUT 258L
#endif
#ifndef INVALID_HANDLE_VALUE
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#endif

typedef long LONG;
typedef unsigned long long ULONGLONG;
typedef uintptr_t WPARAM;
typedef intptr_t LPARAM;
typedef intptr_t LRESULT;
typedef uintptr_t ULONG_PTR;
typedef intptr_t INT_PTR;
typedef intptr_t LONG_PTR;
typedef void* PVOID;
typedef void* LPVOID;
typedef const void* LPCVOID;
typedef int64_t LONGLONG;

/* ---- 临界区 ---- */
struct CRITICAL_SECTION {
    std::recursive_mutex* m;
    CRITICAL_SECTION() : m(new std::recursive_mutex()) {}
    ~CRITICAL_SECTION() { delete m; }
    CRITICAL_SECTION(const CRITICAL_SECTION&) = delete;
    CRITICAL_SECTION& operator=(const CRITICAL_SECTION&) = delete;
};
inline void InitializeCriticalSectionAndSpinCount(CRITICAL_SECTION*, DWORD) {}
inline void DeleteCriticalSection(CRITICAL_SECTION*) {}
inline void EnterCriticalSection(CRITICAL_SECTION* c) { c->m->lock(); }
inline void LeaveCriticalSection(CRITICAL_SECTION* c) { c->m->unlock(); }
inline BOOL TryEnterCriticalSection(CRITICAL_SECTION* c) { return c->m->try_lock() ? TRUE : FALSE; }

/* ---- SRW 读写锁 (POSIX rwlock 可静态初始化，保持与 SRWLOCK_INIT 同形) ---- */
#define SRWLOCK pthread_rwlock_t
#define SRWLOCK_INIT PTHREAD_RWLOCK_INITIALIZER
inline void InitializeSRWLock(pthread_rwlock_t* l) { pthread_rwlock_init(l, nullptr); }
inline void AcquireSRWLockExclusive(pthread_rwlock_t* l) { pthread_rwlock_wrlock(l); }
inline void ReleaseSRWLockExclusive(pthread_rwlock_t* l) { pthread_rwlock_unlock(l); }
inline void AcquireSRWLockShared(pthread_rwlock_t* l) { pthread_rwlock_rdlock(l); }
inline void ReleaseSRWLockShared(pthread_rwlock_t* l) { pthread_rwlock_unlock(l); }

/* ---- 一次性事件 ---- */
struct AiCompatEvent {
    std::mutex m;
    std::condition_variable cv;
    bool signaled = false;
};
inline HANDLE CreateEventW(void*, BOOL, BOOL initial, const wchar_t*) {
    auto* e = new AiCompatEvent();
    e->signaled = initial != 0;
    return (HANDLE)e;
}
inline BOOL SetEvent(HANDLE h) {
    auto* e = (AiCompatEvent*)h;
    if (!e) return FALSE;
    {
        std::lock_guard<std::mutex> lk(e->m);
        e->signaled = true;
    }
    e->cv.notify_all();
    return TRUE;
}
inline BOOL ResetEvent(HANDLE h) {
    auto* e = (AiCompatEvent*)h;
    if (!e) return FALSE;
    std::lock_guard<std::mutex> lk(e->m);
    e->signaled = false;
    return TRUE;
}
inline DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
    auto* e = (AiCompatEvent*)h;
    if (!e) return WAIT_TIMEOUT;
    std::unique_lock<std::mutex> lk(e->m);
    if (ms == INFINITE) {
        e->cv.wait(lk, [e] { return e->signaled; });
        return WAIT_OBJECT_0;
    }
    if (!e->cv.wait_for(lk, std::chrono::milliseconds(ms), [e] { return e->signaled; }))
        return WAIT_TIMEOUT;
    return WAIT_OBJECT_0;
}
inline BOOL CloseHandle(HANDLE h) {
    auto* e = (AiCompatEvent*)h;
    delete e;
    return TRUE;
}

/* ---- 原子操作 (GCC/Clang __sync 内建，兼容 volatile 旧写法) ---- */
inline LONG InterlockedIncrement(volatile LONG* p) { return __sync_add_and_fetch(p, 1); }
inline LONG InterlockedDecrement(volatile LONG* p) { return __sync_sub_and_fetch(p, 1); }
inline LONG InterlockedExchange(volatile LONG* p, LONG v) { return __sync_lock_test_and_set(p, v); }
inline LONG InterlockedCompareExchange(volatile LONG* p, LONG ex, LONG co) {
    return __sync_val_compare_and_swap(p, co, ex);
}
template <class T, class U>
inline T InterlockedExchange64(volatile T* p, U v) { return __sync_lock_test_and_set(p, (T)v); }
template <class T, class U>
inline T InterlockedCompareExchange64(volatile T* p, U ex, U co) {
    return __sync_val_compare_and_swap(p, (T)co, (T)ex);
}
inline PVOID InterlockedExchangePointer(volatile PVOID* p, PVOID v) {
    return __sync_lock_test_and_set(p, v);
}
inline PVOID InterlockedCompareExchangePointer(volatile PVOID* p, PVOID ex, PVOID co) {
    return __sync_val_compare_and_swap(p, co, ex);
}

/* ---- 时间 / 线程 ---- */
inline ULONGLONG GetTickCount64() {
    using namespace std::chrono;
    return (ULONGLONG)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
inline DWORD GetTickCount() { return (DWORD)(GetTickCount64() & 0xFFFFFFFFu); }
inline void Sleep(DWORD ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
inline DWORD GetCurrentThreadId() {
    return (DWORD)std::hash<std::thread::id>{}(std::this_thread::get_id());
}

/* ---- 字符串小工具 ---- */
inline int _wtoi(const wchar_t* s) { return s ? (int)wcstol(s, nullptr, 10) : 0; }

/* ---- 消息窗口兼容：非 Windows 由 Qt 事件队列投递到 UI 线程 ---- */
BOOL AiUiPostMessage(UINT msg, WPARAM wParam, LPARAM lParam);
inline BOOL PostMessageW(HWND, UINT msg, WPARAM wParam, LPARAM lParam) {
    return AiUiPostMessage(msg, wParam, lParam);
}
inline HANDLE GetCurrentProcess() { return (HANDLE)(intptr_t)-1; }
inline DWORD GetCurrentProcessId() { return (DWORD)getpid(); }
#endif /* !_WIN32 */

/* ---- 统一定义：跨平台路径 / 文件 / 外壳辅助 (实现 ai_platform.cpp) ---- */
std::wstring AiPathJoin(const std::wstring& dir, const std::wstring& name);
std::wstring AiPathParent(const std::wstring& path);
std::wstring AiPathBase(const std::wstring& path);
bool AiPathExists(const std::wstring& path);
bool AiPathIsDir(const std::wstring& path);
bool AiPathIsFile(const std::wstring& path);
bool AiReadWholeFile(const std::wstring& path, std::string* out, unsigned long long cap,
                     std::wstring* err);
bool AiWriteWholeFile(const std::wstring& path, const std::string& data, std::wstring* err);
bool AiOpenPath(const std::wstring& path);
bool AiOpenUrl(const std::wstring& url);
bool AiRevealInFolder(const std::wstring& path);
std::wstring AiLocalNowText();
bool AiConfirmYesNo(const std::wstring& text, const std::wstring& title);
std::string AiBuildResponsesUrl(const std::wstring& baseUrl);

#endif /* AI_PLATFORM_H */