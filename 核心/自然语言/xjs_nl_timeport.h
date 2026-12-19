#pragma once
/*
 * xjs_nl_timeport.h — 参照自然语言模块的时间基建（SYSTEMTIME / FILETIME / 三个换算函数）。
 *
 * Windows：直接用系统头，行为与参照完全一致。
 * 非 Windows：按 Win32 文档语义自带一份（FILETIME = 1601-01-01 起的 100ns 计数；SystemTimeToFileTime
 * 做同样的合法域校验，FileTimeToSystemTime 回填 wDayOfWeek）。自然语言时间档只用 1900..2100 的
 * 墙上时钟，这份实现覆盖 1601..30827，越界按失败处理（与 Win32 同一条出口）。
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

#else  /* !_WIN32 */

#include <cstdint>
#include <ctime>

typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef int BOOL;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;

typedef struct _SYSTEMTIME {
    WORD wYear;
    WORD wMonth;
    WORD wDayOfWeek;
    WORD wDay;
    WORD wHour;
    WORD wMinute;
    WORD wSecond;
    WORD wMilliseconds;
} SYSTEMTIME, *PSYSTEMTIME, *LPSYSTEMTIME;

typedef struct _FILETIME {
    DWORD dwLowDateTime;
    DWORD dwHighDateTime;
} FILETIME, *PFILETIME, *LPFILETIME;

typedef union _ULARGE_INTEGER {
    struct {
        DWORD LowPart;
        DWORD HighPart;
    };
    ULONGLONG QuadPart;
} ULARGE_INTEGER, *PULARGE_INTEGER;

static inline long long XjsNlDaysFromCivil(int y, int m, int d) {   /* days since 1970-01-01 */
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (long long)era * 146097 + (long long)doe - 719468;
}
static inline void XjsNlCivilFromDays(long long z, int* y, int* m, int* d) {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int yy = (int)yoe + (int)era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned dd = doy - (153 * mp + 2) / 5 + 1;
    const unsigned mm = mp + (mp < 10 ? 3 : -9);
    *y = yy + (mm <= 2);
    *m = (int)mm;
    *d = (int)dd;
}
static inline int XjsNlDaysInMonthPort(int y, int mo) {
    static const int T[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (mo < 1 || mo > 12) return 0;
    if (mo == 2 && (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))) return 29;
    return T[mo - 1];
}
static inline BOOL SystemTimeToFileTime(const SYSTEMTIME* st, FILETIME* ft) {
    if (!st || !ft) return FALSE;
    if (st->wYear < 1601 || st->wYear > 30827 || st->wMonth < 1 || st->wMonth > 12 ||
        st->wDay < 1 || st->wDay > (WORD)XjsNlDaysInMonthPort(st->wYear, st->wMonth) ||
        st->wHour > 23 || st->wMinute > 59 || st->wSecond > 59 || st->wMilliseconds > 999)
        return FALSE;
    const long long days = XjsNlDaysFromCivil(st->wYear, st->wMonth, st->wDay) + 134774LL;  /* 1601→1970 */
    const unsigned long long ticks =
        (unsigned long long)(((days * 24 + st->wHour) * 60 + st->wMinute) * 60 + st->wSecond) * 10000000ULL +
        (unsigned long long)st->wMilliseconds * 10000ULL;
    ft->dwLowDateTime = (DWORD)(ticks & 0xFFFFFFFFULL);
    ft->dwHighDateTime = (DWORD)(ticks >> 32);
    return TRUE;
}
static inline BOOL FileTimeToSystemTime(const FILETIME* ft, SYSTEMTIME* st) {
    if (!ft || !st) return FALSE;
    const unsigned long long ticks = ((unsigned long long)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    if ((ticks >> 63) != 0) return FALSE;                 /* Win32: 高位置位 = 无效 */
    const unsigned long long perDay = 864000000000ULL;
    const unsigned long long days = ticks / perDay;
    unsigned long long rem = ticks % perDay;
    const long long z = (long long)days - 134774LL;        /* 1601 → 1970 */
    int y = 0, mo = 0, d = 0;
    XjsNlCivilFromDays(z, &y, &mo, &d);
    if (y < 1601 || y > 30827) return FALSE;
    st->wYear = (WORD)y;
    st->wMonth = (WORD)mo;
    st->wDay = (WORD)d;
    st->wDayOfWeek = (WORD)((days + 1) % 7);               /* 1601-01-01 = 周一 */
    st->wHour = (WORD)(rem / 36000000000ULL); rem %= 36000000000ULL;
    st->wMinute = (WORD)(rem / 600000000ULL); rem %= 600000000ULL;
    st->wSecond = (WORD)(rem / 10000000ULL);
    st->wMilliseconds = (WORD)((rem % 10000000ULL) / 10000ULL);
    return TRUE;
}
static inline void GetLocalTime(SYSTEMTIME* st) {
    if (!st) return;
    const time_t now = time(nullptr);
    struct tm lt {};
#if defined(_WIN32)
    localtime_s(&lt, &now);
#else
    localtime_r(&now, &lt);
#endif
    st->wYear = (WORD)(lt.tm_year + 1900);
    st->wMonth = (WORD)(lt.tm_mon + 1);
    st->wDayOfWeek = (WORD)lt.tm_wday;
    st->wDay = (WORD)lt.tm_mday;
    st->wHour = (WORD)lt.tm_hour;
    st->wMinute = (WORD)lt.tm_min;
    st->wSecond = (WORD)lt.tm_sec;
    st->wMilliseconds = 0;
}
/* 本地墙上时钟 → UTC（含夏令时判定）。Windows 走系统 API；POSIX 用 mktime 的本地解释再取 UTC。 */
static inline BOOL TzSpecificLocalTimeToSystemTime(const void* /*tz*/, const SYSTEMTIME* lt, SYSTEMTIME* utc) {
    if (!lt || !utc) return FALSE;
    if (lt->wYear < 1900 || lt->wYear > 3000) return FALSE;
    struct tm t {};
    t.tm_year = (int)lt->wYear - 1900;
    t.tm_mon = (int)lt->wMonth - 1;
    t.tm_mday = (int)lt->wDay;
    t.tm_hour = (int)lt->wHour;
    t.tm_min = (int)lt->wMinute;
    t.tm_sec = (int)lt->wSecond;
    t.tm_isdst = -1;
    const time_t local = mktime(&t);
    if (local == (time_t)-1) return FALSE;
    struct tm g {};
#if defined(_WIN32)
    gmtime_s(&g, &local);
#else
    gmtime_r(&local, &g);
#endif
    utc->wYear = (WORD)(g.tm_year + 1900);
    utc->wMonth = (WORD)(g.tm_mon + 1);
    utc->wDayOfWeek = (WORD)g.tm_wday;
    utc->wDay = (WORD)g.tm_mday;
    utc->wHour = (WORD)g.tm_hour;
    utc->wMinute = (WORD)g.tm_min;
    utc->wSecond = (WORD)g.tm_sec;
    utc->wMilliseconds = lt->wMilliseconds;
    return TRUE;
}

#endif  /* _WIN32 */
