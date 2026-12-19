/*
 * xjs_mcp_platform.h — MCP 服务在 Linux/macOS 上的最小平台垫片
 *
 * 只补插件源码真正用到的类型/路径/时间原语；不假装实现 Win32 的截图与窗口编组。
 * Windows 仍走原来的 windows.h / GDI+ 路径，这里全部不参与。
 */
#ifndef XJS_MCP_PLATFORM_H
#define XJS_MCP_PLATFORM_H

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>

using DWORD = std::uint32_t;
using BOOL = int;
using HANDLE = void*;
using HWND = void*;

constexpr DWORD INVALID_FILE_ATTRIBUTES = 0xFFFFFFFFu;
constexpr DWORD FILE_ATTRIBUTE_READONLY = 0x01u;
constexpr DWORD FILE_ATTRIBUTE_HIDDEN = 0x02u;
constexpr DWORD FILE_ATTRIBUTE_SYSTEM = 0x04u;
constexpr DWORD FILE_ATTRIBUTE_DIRECTORY = 0x10u;
constexpr DWORD FILE_ATTRIBUTE_ARCHIVE = 0x20u;
constexpr DWORD FILE_ATTRIBUTE_NORMAL = 0x80u;
constexpr DWORD GENERIC_WRITE = 0x40000000u;
constexpr DWORD CREATE_NEW = 1u;
constexpr DWORD ERROR_FILE_EXISTS = 80u;
constexpr DWORD ERROR_ALREADY_EXISTS = 183u;
#define INVALID_HANDLE_VALUE ((HANDLE)(std::intptr_t)-1)

using CRITICAL_SECTION = std::recursive_mutex;

inline void InitializeCriticalSection(CRITICAL_SECTION*) {}
inline void EnterCriticalSection(CRITICAL_SECTION* cs) { if (cs) cs->lock(); }
inline void LeaveCriticalSection(CRITICAL_SECTION* cs) { if (cs) cs->unlock(); }

inline DWORD& XjsMcpLastError()
{
    static thread_local DWORD e = 0;
    return e;
}
inline DWORD GetLastError() { return XjsMcpLastError(); }

inline DWORD GetTickCount()
{
    using namespace std::chrono;
    return static_cast<DWORD>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

inline void Sleep(DWORD ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

inline int _wcsicmp(const wchar_t* a, const wchar_t* b)
{
    if (!a || !b) return (a == b) ? 0 : (a ? 1 : -1);
    while (*a && *b) {
        const std::wint_t ca = std::towlower(static_cast<std::wint_t>(*a));
        const std::wint_t cb = std::towlower(static_cast<std::wint_t>(*b));
        if (ca != cb) return ca < cb ? -1 : 1;
        ++a; ++b;
    }
    return *a ? 1 : (*b ? -1 : 0);
}

inline int _wcsnicmp(const wchar_t* a, const wchar_t* b, std::size_t n)
{
    if (!a || !b) return (a == b) ? 0 : (a ? 1 : -1);
    for (std::size_t i = 0; i < n; ++i) {
        const std::wint_t ca = std::towlower(static_cast<std::wint_t>(a[i]));
        const std::wint_t cb = std::towlower(static_cast<std::wint_t>(b[i]));
        if (ca != cb) return ca < cb ? -1 : 1;
        if (!a[i] || !b[i]) return 0;
    }
    return 0;
}

inline std::string XjsMcpWideToUtf8(const std::wstring& w);

inline DWORD GetFileAttributesW(const wchar_t* p)
{
    if (!p || !*p) return INVALID_FILE_ATTRIBUTES;
    std::error_code ec;
    /* 不能把 wchar_t* 直接塞给 std::filesystem::path: POSIX 上它走 locale codecvt,
       中文路径可能抛出 filesystem_error, 整个 MCP 请求会变成 HTTP 500 空体。 */
    const std::filesystem::path fp(XjsMcpWideToUtf8(std::wstring(p)));
    if (!std::filesystem::exists(fp, ec)) return INVALID_FILE_ATTRIBUTES;
    DWORD at = 0;
    if (std::filesystem::is_directory(fp, ec)) at |= FILE_ATTRIBUTE_DIRECTORY;
    return at ? at : FILE_ATTRIBUTE_NORMAL;
}

inline std::string XjsMcpWideToUtf8(const std::wstring& w)
{
    std::string o;
    o.reserve(w.size());
    for (size_t i = 0; i < w.size(); ++i) {
        unsigned cp = (unsigned)w[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < w.size()) {
            const unsigned lo = (unsigned)w[i + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); ++i; }
        }
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            o += (char)(0xE0 | (cp >> 12));
            o += (char)(0x80 | ((cp >> 6) & 0x3F));
            o += (char)(0x80 | (cp & 0x3F));
        } else {
            o += (char)(0xF0 | (cp >> 18));
            o += (char)(0x80 | ((cp >> 12) & 0x3F));
            o += (char)(0x80 | ((cp >> 6) & 0x3F));
            o += (char)(0x80 | (cp & 0x3F));
        }
    }
    return o;
}

inline std::wstring XjsMcpUtf8ToWide(const std::string& s)
{
    std::wstring w;
    w.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        unsigned cp = 0;
        int len = 0;
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
        else { ++i; continue; }
        if (i + (size_t)len > s.size()) break;
        for (int k = 1; k < len; ++k) cp = (cp << 6) | ((unsigned char)s[i + (size_t)k] & 0x3F);
        i += (size_t)len;
        if (cp <= 0xFFFF) w += (wchar_t)cp;
        else {
            cp -= 0x10000;
            w += (wchar_t)(0xD800 + (cp >> 10));
            w += (wchar_t)(0xDC00 + (cp & 0x3FF));
        }
    }
    return w;
}

inline std::wstring XjsMcpAbsoluteW(const wchar_t* p)
{
    if (!p || !*p) return {};
    std::error_code ec;
    const std::filesystem::path fp = std::filesystem::absolute(
        std::filesystem::path(XjsMcpWideToUtf8(std::wstring(p))), ec);
    return ec ? std::wstring() : XjsMcpUtf8ToWide(fp.string());
}

inline DWORD GetFullPathNameW(const wchar_t* p, DWORD n, wchar_t* out, wchar_t**)
{
    const std::wstring abs = XjsMcpAbsoluteW(p);
    if (abs.empty()) return 0;
    if (n == 0 || !out) return static_cast<DWORD>(abs.size() + 1);
    if (n < abs.size() + 1) return static_cast<DWORD>(abs.size() + 1);
    std::copy(abs.begin(), abs.end(), out);
    out[abs.size()] = L'\0';
    return static_cast<DWORD>(abs.size());
}

inline HANDLE CreateFileW(const wchar_t* p, DWORD, DWORD, void*, DWORD, DWORD, void*)
{
    const std::string u8 = XjsMcpWideToUtf8(std::wstring(p ? p : L""));
    /* O_EXCL 原子独占创建: 不依赖 C11 fopen("wbx") 的 x 扩展 (macOS libc 支持情况随版本),
       也避免 exists() 与 fopen() 之间的 TOCTOU。 */
    const int fd = ::open(u8.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (fd < 0) {
        XjsMcpLastError() = (errno == EEXIST) ? ERROR_FILE_EXISTS : 0;
        return INVALID_HANDLE_VALUE;
    }
    FILE* f = ::fdopen(fd, "wb");
    if (!f) {
        ::close(fd);
        XjsMcpLastError() = 0;
        return INVALID_HANDLE_VALUE;
    }
    XjsMcpLastError() = 0;
    return reinterpret_cast<HANDLE>(f);
}

inline BOOL WriteFile(HANDLE h, const void* data, DWORD n, DWORD* put, void*)
{
    FILE* f = reinterpret_cast<FILE*>(h);
    if (!f) return 0;
    const size_t wrote = std::fwrite(data, 1, n, f);
    if (put) *put = static_cast<DWORD>(wrote);
    return wrote == n ? 1 : 0;
}

inline BOOL CloseHandle(HANDLE h)
{
    FILE* f = reinterpret_cast<FILE*>(h);
    return f ? (std::fclose(f) == 0 ? 1 : 0) : 0;
}

inline BOOL CreateDirectoryW(const wchar_t* p, void*)
{
    std::error_code ec;
    const std::filesystem::path fp(XjsMcpWideToUtf8(std::wstring(p ? p : L"")));
    const bool ok = std::filesystem::create_directory(fp, ec);
    if (!ok && ec) XjsMcpLastError() = 183;
    return ok ? 1 : (ec ? 0 : 1);
}

inline BOOL DeleteFileW(const wchar_t* p)
{
    std::error_code ec;
    const std::filesystem::path fp(XjsMcpWideToUtf8(std::wstring(p ? p : L"")));
    return std::filesystem::remove(fp, ec) ? 1 : 0;
}

#endif /* _WIN32 */

/* 本机路径分隔符。POSIX 下 '\' 是合法文件名字符，不能当分隔符；
   Windows 下 '/' 与 '\' 都接受（跨端粘贴/旧配置两种写法都可能出现）。 */
#ifdef _WIN32
inline constexpr wchar_t XjsMcpPathSep = L'\\';
inline bool XjsMcpIsPathSep(wchar_t 字符) { return 字符 == L'\\' || 字符 == L'/'; }
#else
inline constexpr wchar_t XjsMcpPathSep = L'/';
inline bool XjsMcpIsPathSep(wchar_t 字符) { return 字符 == L'/'; }
#endif

inline std::size_t XjsMcpLastPathSep(const std::wstring& 路径)
{
    for (std::size_t i = 路径.size(); i > 0; --i) {
        if (XjsMcpIsPathSep(路径[i - 1])) return i - 1;
    }
    return std::wstring::npos;
}

#endif /* XJS_MCP_PLATFORM_H */
