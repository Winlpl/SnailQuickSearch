#pragma once
/*
 * xjs_nl_crt.h — 参照自然语言模块用到的 MSVC 宽字符 CRT 在非 Windows 平台的兼容层。
 *
 * 模块口径不变：自然语言层不引 Qt / 不引主程序头；这里只补 CRT 名字，语义与 MSVC 同名函数一致
 * （大小写不敏感比较按 towlower 逐字；中文/符号 towlower 原样返回，不影响比较结果）。
 */
#include <ctype.h>
#include <stdlib.h>
#include <wchar.h>

#if !defined(_WIN32)
#include <cwctype>

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

static inline int _wcsicmp(const wchar_t* a, const wchar_t* b) {
    if (!a || !b) return a ? 1 : (b ? -1 : 0);
    while (*a && *b) {
        const wint_t ca = towlower((wint_t)*a), cb = towlower((wint_t)*b);
        if (ca != cb) return ca < cb ? -1 : 1;
        ++a;
        ++b;
    }
    const wint_t ca = towlower((wint_t)*a), cb = towlower((wint_t)*b);
    return ca == cb ? 0 : (ca < cb ? -1 : 1);
}
static inline int _wcsnicmp(const wchar_t* a, const wchar_t* b, size_t n) {
    if (!a || !b) return a ? 1 : (b ? -1 : 0);
    for (size_t i = 0; i < n; ++i) {
        const wint_t ca = towlower((wint_t)a[i]), cb = towlower((wint_t)b[i]);
        if (ca != cb) return ca < cb ? -1 : 1;
        if (!a[i]) return 0;
    }
    return 0;
}
static inline long _wtol(const wchar_t* s) { return s ? wcstol(s, nullptr, 10) : 0; }
static inline int _wtoi(const wchar_t* s) { return s ? static_cast<int>(wcstol(s, nullptr, 10)) : 0; }
static inline double _wtof(const wchar_t* s) { return s ? wcstod(s, nullptr) : 0.0; }
static inline int _stricmp(const char* a, const char* b) {
    if (!a || !b) return a ? 1 : (b ? -1 : 0);
    while (*a && *b) {
        const int ca = tolower(static_cast<unsigned char>(*a));
        const int cb = tolower(static_cast<unsigned char>(*b));
        if (ca != cb) return ca < cb ? -1 : 1;
        ++a; ++b;
    }
    const int ca = tolower(static_cast<unsigned char>(*a));
    const int cb = tolower(static_cast<unsigned char>(*b));
    return ca == cb ? 0 : (ca < cb ? -1 : 1);
}
static inline long long _wtoll(const wchar_t* s) { return s ? wcstoll(s, nullptr, 10) : 0; }
static inline long long _wtoi64(const wchar_t* s) { return s ? wcstoll(s, nullptr, 10) : 0; }
#endif
