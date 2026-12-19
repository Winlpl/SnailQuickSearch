#pragma once
/*
 * xjs_plugin_portable.h — 插件侧最小 Win32 兼容层
 *
 * 目的：本目录下的 library 插件源码原本以 `#include <windows.h>` 取得
 * UTF-8/UTF-16 转换、_wcsicmp、__declspec(dllexport)。这些能力与平台无关，
 * Linux/macOS 不应为了三行转换去依赖 Wine/Win32。Windows 构建立即转回
 * 真 windows.h，行为零变化；非 Windows 只补插件实际用到的最小子集。
 */
#include <string>

#if defined(_WIN32)
#include <windows.h>
#else

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>
#include <algorithm>

#ifndef __declspec
#define __declspec(x)
#endif
#ifndef WINAPI
#define WINAPI
#endif
#ifndef CALLBACK
#define CALLBACK
#endif

typedef int BOOL;
typedef unsigned int DWORD;
typedef unsigned int UINT;
typedef unsigned long ULONG;
typedef int INT;
typedef void* HANDLE;
typedef void* HWND;
typedef void* HINSTANCE;
typedef const wchar_t* LPCWSTR;
typedef wchar_t* LPWSTR;
typedef const char* LPCSTR;
typedef char* LPSTR;
typedef unsigned char BYTE;
typedef unsigned short WORD;

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif
#ifndef NULL
#define NULL nullptr
#endif
#define CP_UTF8 65001
#define CP_ACP 0
#define MAX_PATH 260
#define WAIT_OBJECT_0 0
#define INFINITE 0xFFFFFFFFu

/* UTF-16 与 UTF-8 互转。Linux 的 wchar_t 是 32 位，不能把 wchar_t 当 UTF-16
   直接 memcpy；这里按码点走，代理对成对处理。 */
inline int WideCharToMultiByte(int, DWORD, const wchar_t* w, int wlen,
                               char* out, int outlen, const char*, int*) {
    if (!w) return 0;
    std::string s;
    const int n = wlen < 0 ? int(wcslen(w)) : wlen;
    for (int i = 0; i < n; ++i) {
        unsigned int cp = static_cast<unsigned int>(w[i]);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n) {
            const unsigned int lo = static_cast<unsigned int>(w[i + 1]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                ++i;
            }
        }
        if (cp < 0x80) s.push_back(char(cp));
        else if (cp < 0x800) {
            s.push_back(char(0xC0 | (cp >> 6)));
            s.push_back(char(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            s.push_back(char(0xE0 | (cp >> 12)));
            s.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            s.push_back(char(0x80 | (cp & 0x3F)));
        } else {
            s.push_back(char(0xF0 | (cp >> 18)));
            s.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
            s.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            s.push_back(char(0x80 | (cp & 0x3F)));
        }
    }
    if (!out || outlen <= 0) return int(s.size()) + (wlen < 0 ? 1 : 0);
    /* Windows 语义：显式长度调用不预留结尾 NUL，可写满 outlen；只有 wlen<0
       的 c_str() 风格调用才额外补 '\0'。旧实现统一按 outlen-1 截断，导致
       插件把 std::wstring 转 std::string 时最后一个字节被吃掉/留下 NUL。 */
    const int copy = std::min<int>(int(s.size()), wlen < 0 ? outlen - 1 : outlen);
    if (copy > 0) memcpy(out, s.data(), size_t(copy));
    if (wlen < 0 && copy < outlen) out[copy] = '\0';
    return int(s.size()) + (wlen < 0 ? 1 : 0);
}

inline int MultiByteToWideChar(int, DWORD, const char* s, int slen,
                               wchar_t* out, int outlen) {
    if (!s) return 0;
    std::wstring w;
    const int n = slen < 0 ? int(strlen(s)) : slen;
    for (int i = 0; i < n;) {
        unsigned int cp = 0;
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { cp = c; i += 1; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < n) { cp = (c & 0x1F) << 6 | (s[i+1] & 0x3F); i += 2; }
        else if ((c & 0xF0) == 0xE0 && i + 2 < n) { cp = (c & 0x0F) << 12 | (s[i+1] & 0x3F) << 6 | (s[i+2] & 0x3F); i += 3; }
        else if ((c & 0xF8) == 0xF0 && i + 3 < n) { cp = (c & 0x07) << 18 | (s[i+1] & 0x3F) << 12 | (s[i+2] & 0x3F) << 6 | (s[i+3] & 0x3F); i += 4; }
        else { cp = c; i += 1; }
        w.push_back(static_cast<wchar_t>(cp));
    }
    if (!out || outlen <= 0) return int(w.size()) + (slen < 0 ? 1 : 0);
    const int copy = std::min<int>(int(w.size()), slen < 0 ? outlen - 1 : outlen);
    for (int i = 0; i < copy; ++i) out[i] = w[size_t(i)];
    if (slen < 0 && copy < outlen) out[copy] = L'\0';
    return int(w.size()) + (slen < 0 ? 1 : 0);
}

inline int _wcsicmp(const wchar_t* a, const wchar_t* b) {
    if (!a) return b ? -1 : 0;
    if (!b) return 1;
    while (*a && *b) {
        const wchar_t ca = static_cast<wchar_t>(towlower(*a));
        const wchar_t cb = static_cast<wchar_t>(towlower(*b));
        if (ca != cb) return ca < cb ? -1 : 1;
        ++a; ++b;
    }
    return *a ? 1 : (*b ? -1 : 0);
}

#endif

/* 插件侧路径分隔符口径：POSIX 下 '\' 是合法文件名字符，不能当分隔符。
   与宿主核心 xjs_path.h 的 XjsPathSeparator 同语义；插件不能依赖宿主内部头，
   故在这里放一份 header-only 的最小入口。 */
#if defined(_WIN32)
inline bool XjsPluginPathIsSep(wchar_t c) { return c == L'\\' || c == L'/'; }
inline wchar_t XjsPluginPathSep() { return L'\\'; }
#else
inline bool XjsPluginPathIsSep(wchar_t c) { return c == L'/'; }
inline wchar_t XjsPluginPathSep() { return L'/'; }
#endif

/* 去掉尾部路径分隔符；根路径（"/" / "\\"）保留。Windows 的 "C:\" 会收敛成 "C:"，
   与引擎存路径同形。 */
inline std::wstring XjsPluginTrimTrailingSep(std::wstring p) {
    while (p.size() > 1 && XjsPluginPathIsSep(p.back())) p.pop_back();
    return p;
}

/* 取末段名称；POSIX 文件名里的 '\' 不参与拆分。 */
inline std::wstring XjsPluginPathName(const std::wstring& path) {
    const std::wstring p = XjsPluginTrimTrailingSep(path);
    size_t i = p.size();
    while (i > 0 && !XjsPluginPathIsSep(p[i - 1])) --i;
    return p.substr(i);
}

/* 取父目录；根目录的父目录仍是根，根下第一层文件的父目录是根。
   无分隔符的相对名返回空。 */
inline std::wstring XjsPluginParentDir(const std::wstring& path) {
    const std::wstring p = XjsPluginTrimTrailingSep(path);
    if (p.empty()) return p;
    size_t i = p.size();
    while (i > 0 && !XjsPluginPathIsSep(p[i - 1])) --i;
    if (i == 0) return std::wstring();
    if (i == 1) return p.substr(0, 1);   /* "/file" -> "/"；Windows "\\file" -> "\\" */
    std::wstring d = p.substr(0, i - 1);
    if (d.size() == 2 && d[1] == L':') d += XjsPluginPathSep();
    return d;
}
