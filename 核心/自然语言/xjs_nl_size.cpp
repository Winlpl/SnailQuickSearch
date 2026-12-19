#include "xjs_nl_crt.h"
/* xjs_nl_size.cpp — "@大小" 档的自然语言解析 (模糊档位 + 口语量词 + 中文数字 + 约数区间)
 * 契约见 xjs_nl.h, 入口 XjsNlSizeSql。空串 = 读不懂 (用户还在打字 / 这句没读懂)。
 *
 * 由具体到含糊, 全部确定性映射 (无任何"猜"):
 *   规范   >=100MB  >1G  <=1.5G  =0  10M..100M  100M到1G   (前置/后置算子 + 单位)
 *   单位   KB MB GB TB / K M G T / 千 兆 吉 太 / 字节 B ; 也认 千字节/兆字节/兆B/KiB/byte(s)
 *   中文数 三十五兆 / 一百二十KB / 两千字节 / 一点五G (中文小数点)
 *   后置语 500兆以上 / 1G以下 / 2G以内 / 50M开外 / 50M不到 / 50M及以下
 *   量词   几十M / 几百兆 / 几千G / 几个G / 十几M / 二十几M / 好几个G / 数G …
 *   约数   约500兆 / 大约1G / 500兆左右 / 上下 / 50M出头 → ±10% 区间
 *   数字多 50多M / 100多兆 / 20几G → [N, N的下一位阶) 区间
 *   模糊档 空文件 | 很小 | 小文件 | 中等 | 大文件 | 超大 (阈值集中在 XjsNlSizeTier 一张表)
 *   类型   文件 → IsDir=0; 文件夹/目录 → IsDir=1;
 *          文件/文件夹、文件或文件夹、任一、两者… → 不限类型 (不加 IsDir)
 *          只写 `文件` / `文件或文件夹` = 只按类型筛 (无尺寸谓词)
 *          文件大小 / 大小 / 体积 / 尺寸 是"尺寸"标签, 不是文件类型 — 先剥掉再认类型
 *   2026-10-19 补齐: PB/EB/bit · 个G · 之上/之下/往上/往下/未满/不满 · 两边夹
 *          (`10M以上100M以下`) · 或集 (`10M或100M`) · 和…之间 · 几十万/几百万/50多个M ·
 *          一百二/两千三/一万二/俩 (共享 XjsNlCnNum) · 两三M/一两M/三五G = 取外沿 ·
 *          50万/50百万/50千万/50百亿/50千亿 (中文量级连写) ·
 *          不限大小 (只留类型条件) · 裸 0 = 空文件 · 半个字节/半B
 * 阈值是**口径不是定律**, 全聚在下面那张表, 想调配一行即可。 */
#include "xjs_nl.h"
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <string>

static const char* XJS_NL_SIZE_HEAD = XJS_SQL_ALLTABLE " WHERE ";

/* ================= 归一 ================= */
/* 全角 ASCII → 半角; 全角空格 → 空格; 破折号/波浪线统一成区间/约数符号 */
static wchar_t XjsNlSizeFold(wchar_t c) {
    if (c >= 0xFF01 && c <= 0xFF5E) return (wchar_t)(c - 0xFF01 + 0x21);
    if (c == 0x3000) return L' ';
    if (c == 0x2014 || c == 0x2013) return L'-';
    if (c == 0x301C) return L'~';
    return c;
}
static void XjsNlSizeEraseAll(std::wstring& s, const wchar_t* w) {
    const size_t n = wcslen(w);
    if (!n) return;
    for (size_t p = 0; (p = s.find(w, p)) != std::wstring::npos; ) s.erase(p, n);
}
/* 归一 + 折小写 + 去值内空白 (尺寸值里空白无语义: `大于 50 M` = `大于50M`) */
static std::wstring XjsNlSizeNorm(const std::wstring& in) {
    std::wstring t;
    t.reserve(in.size());
    for (wchar_t c : in) {
        c = XjsNlSizeFold(c);
        if (c >= L'A' && c <= L'Z') c += 32;
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') continue;
        t.push_back(c);
    }
    while (!t.empty() && (t.back() == 0x3002 || t.back() == L'!' || t.back() == L'?' ||
                          t.back() == L';' || t.back() == L',')) t.pop_back();
    /* 句末句点: 50M. 剥掉; 1. 这种不完整小数留给数字解析去拒绝 */
    while (t.size() > 1 && t.back() == L'.' && !iswdigit(t[t.size() - 2])) t.pop_back();
    return t;
}
static bool XjsNlSizeEraseAny(std::wstring& s, const wchar_t* const* list) {
    bool any = false;
    for (; *list; list++) {
        if (s.find(*list) != std::wstring::npos) {
            XjsNlSizeEraseAll(s, *list);
            any = true;
        }
    }
    return any;
}

/* ================= 单位 ================= */
/* 单位 → 字节倍率; 0 = 认不出; 空 = 裸数字按字节 */
static double XjsNlSizeUnit(const std::wstring& u) {
    if (u.empty()) return 1;
    std::wstring s = u;
    for (auto& c : s) if (c >= L'A' && c <= L'Z') c += 32;
    static const struct { const wchar_t* w; double m; } U[] = {
        { L"pb", 1125899906842624.0 }, { L"p", 1125899906842624.0 }, { L"拍", 1125899906842624.0 },
        { L"拍字节", 1125899906842624.0 }, { L"pb字节", 1125899906842624.0 }, { L"p字节", 1125899906842624.0 },
        { L"pib", 1125899906842624.0 }, { L"petabyte", 1125899906842624.0 }, { L"petabytes", 1125899906842624.0 },
        { L"eb", 1152921504606846976.0 }, { L"e", 1152921504606846976.0 }, { L"艾", 1152921504606846976.0 },
        { L"艾字节", 1152921504606846976.0 }, { L"eb字节", 1152921504606846976.0 }, { L"e字节", 1152921504606846976.0 },
        { L"eib", 1152921504606846976.0 }, { L"exabyte", 1152921504606846976.0 }, { L"exabytes", 1152921504606846976.0 },
        { L"tb", 1099511627776.0 }, { L"t", 1099511627776.0 }, { L"太", 1099511627776.0 },
        { L"太字节", 1099511627776.0 }, { L"tb字节", 1099511627776.0 }, { L"t字节", 1099511627776.0 },
        { L"太b", 1099511627776.0 }, { L"拍b", 1125899906842624.0 }, { L"艾b", 1152921504606846976.0 },
        { L"tib", 1099511627776.0 }, { L"terabyte", 1099511627776.0 }, { L"terabytes", 1099511627776.0 },
        { L"tbyte", 1099511627776.0 }, { L"tbytes", 1099511627776.0 },
        { L"gb", 1073741824.0 }, { L"g", 1073741824.0 }, { L"吉", 1073741824.0 },
        { L"吉字节", 1073741824.0 }, { L"gb字节", 1073741824.0 }, { L"g字节", 1073741824.0 },
        { L"吉b", 1073741824.0 },
        { L"gib", 1073741824.0 }, { L"gigabyte", 1073741824.0 }, { L"gigabytes", 1073741824.0 },
        { L"gbyte", 1073741824.0 }, { L"gbytes", 1073741824.0 },
        { L"mb", 1048576.0 }, { L"m", 1048576.0 }, { L"兆", 1048576.0 },
        { L"兆字节", 1048576.0 }, { L"mb字节", 1048576.0 }, { L"m字节", 1048576.0 },
        { L"兆b", 1048576.0 },
        { L"mib", 1048576.0 }, { L"megabyte", 1048576.0 }, { L"megabytes", 1048576.0 },
        { L"mbyte", 1048576.0 }, { L"mbytes", 1048576.0 },
        { L"kb", 1024.0 }, { L"k", 1024.0 }, { L"千", 1024.0 },
        { L"千字节", 1024.0 }, { L"kb字节", 1024.0 }, { L"k字节", 1024.0 },
        { L"kib", 1024.0 }, { L"kilobyte", 1024.0 }, { L"kilobytes", 1024.0 },
        { L"kbyte", 1024.0 }, { L"kbytes", 1024.0 },
        { L"字节", 1 }, { L"b", 1 }, { L"byte", 1 }, { L"bytes", 1 },
        { L"bit", 0.125 }, { L"bits", 0.125 }, { L"位", 0.125 }, { L"比特", 0.125 },
        { NULL, 0 }
    };
    for (int i = 0; U[i].w; i++) if (s == U[i].w) return U[i].m;
    return 0;
}

/* PB 的中文单位字 `拍` 仅认 **ASCII 数字** 前缀 (`5拍` / `1.5拍`)。中文数字 + `拍` 在现实
   口语不存在 (没人说 "五拍" = 5PB), 而连写取大会把**节日打头的时间短语**静默读成 PB 尺寸
   (`五一拍` = 5120TB, 2026-10-24 语料 `五一拍的带GPS的照片`); `拍` 同时还是拍照动词,
   中文数字+拍 的组合一律让位给时间档。numHead = 数字段原文 (含算子前缀无妨, 只查有无 ASCII 数字) */
static bool XjsNlSizePbCnNum(const std::wstring& unit, const std::wstring& numHead) {
    if (unit.find(L'拍') == std::wstring::npos) return false;
    for (wchar_t c : numHead) if (c >= L'0' && c <= L'9') return false;
    return true;
}

/* ================= 数字 ================= */
static int XjsNlSizeCnFrac(wchar_t c) {
    switch (c) {
        case L'0': case L'〇': case L'零': return 0;
        case L'1': case L'一': return 1;
        case L'2': case L'二': case L'两': return 2;
        case L'3': case L'三': return 3;
        case L'4': case L'四': return 4;
        case L'5': case L'五': return 5;
        case L'6': case L'六': return 6;
        case L'7': case L'七': return 7;
        case L'8': case L'八': return 8;
        case L'9': case L'九': return 9;
    }
    return -1;
}
/* 取开头那个数 (阿拉伯小数/千分位 或 中文数字/中文小数点), 推进 *i, 值进 *v */
static bool XjsNlSizeNum(const std::wstring& s, size_t* i, double* v) {
    size_t p = *i;
    while (p < s.size() && iswspace(s[p])) p++;
    const size_t start = p;
    std::wstring num;
    while (p < s.size()) {
        const wchar_t c = s[p];
        if (iswdigit(c)) { num.push_back((wchar_t)c); p++; }
        else if ((c == L',' || c == L'，') && !num.empty() &&
                 p + 3 < s.size() && iswdigit(s[p + 1]) && iswdigit(s[p + 2]) && iswdigit(s[p + 3]) &&
                 (p + 4 >= s.size() || !iswdigit(s[p + 4]))) {
            /* 1,000 → 1000。千分位必须**三位一组**且后面不再跟数字 —— 不设这道闸时
               `1,5G` 的逗号也被当千分位吞掉, num 拼成 "15" → 静默放大 10 倍成 15GB
               (2026-11-13 审计)。不合组的逗号在此断开, 残尾让上层读不懂红字 */
            p++;
        } else if (c == L'.' || c == L'。') {
            if (num.find(L'.') != std::wstring::npos) break;
            num.push_back(L'.');
            p++;
        } else break;
    }
    if (!num.empty()) {
        if (num.back() == L'.') return false;
        *v = _wtof(num.c_str());
        /* 数字后面的中文量级: 50万M / 50百万M / 50千万M / 50百亿M / 50千亿M
           (长的先判; `百万` 不能被 `万` 抢) */
        static const struct { const wchar_t* w; double m; } BIG[] = {
            { L"百万", 1e6 }, { L"千万", 1e7 }, { L"百亿", 1e10 }, { L"千亿", 1e11 },
            { L"万亿", 1e12 }, { L"万", 1e4 }, { L"亿", 1e8 }, { NULL, 0 }
        };
        for (const auto* b = BIG; b->w; b++) {
            const size_t n = wcslen(b->w);
            if (p + n <= s.size() && s.compare(p, n, b->w) == 0) { *v *= b->m; p += n; break; }
        }
        /* `3千M` / `2百G` / `三十来M` 的 ASCII 数字 + 千/百/十: BIG 没这三个字时
           `3千M` 红 而 `三千M` 绿 (同义两写)。**先看 remainder 是不是整一个单位** ——
           `3千字节` 的 `千字节` 是 KB 单位 (1024 口径, 有断言), 让给单位匹配不动;
           不是单位才按位权折算 (2026-10-29 补) */
        if (p < s.size() && (s[p] == L'千' || s[p] == L'百' || s[p] == L'十') &&
            XjsNlSizeUnit(s.substr(p)) <= 0) {
            *v *= (s[p] == L'千') ? 1e3 : (s[p] == L'百') ? 1e2 : 10.0;
            p += 1;
        }
        *i = p;
        return true;
    }
    const size_t cs = p;
    while (p < s.size() && XjsNlIsCnNum(s[p])) p++;
    if (p > cs) {
        const std::wstring numStr = s.substr(cs, p - cs);
        long long n = 0;
        if (!XjsNlCnNumRun(numStr, &n)) return false;   /* 连写取大者口径 = 共享入口 */
        double val = (double)n;
        if (p < s.size() && (s[p] == L'点' || s[p] == L'點')) {
            size_t q = p + 1;
            double frac = 0, scale = 1;
            bool any = false;
            while (q < s.size()) {
                const int d = XjsNlSizeCnFrac(s[q]);
                if (d < 0) break;
                frac = frac * 10 + d;
                scale *= 10;
                any = true;
                q++;
            }
            if (any) { val += frac / scale; p = q; }
        }
        *v = val;
        *i = p;
        return true;
    }
    (void)start;
    return false;
}

/* ================= 单值/谓词 ================= */
/* 约数词 (前缀/后缀/中缀都剥; 区间端点里也要剥: `10M-100M左右`) */
static const wchar_t* const XJS_NL_SIZE_APXW[] = {
    L"大约", L"大概", L"约莫", L"约摸", L"左右", L"上下", L"前后", L"约",
    L"差不多", L"将近", L"接近", L"近乎", L"估摸", L"估计", L"大致",
    L"出头", L"快", L"近", NULL
};
static bool XjsNlSizeStripApx(std::wstring& s) { return XjsNlSizeEraseAny(s, XJS_NL_SIZE_APXW); }

/* 一个尺寸值: [算约数] [前置算子] 数字 [小数|中文] [个] [单位] [后置比较语] → 字节 (op 进出参) */
static bool XjsNlSizeOne(const std::wstring& in, long long* bytes, const char** op, bool* hadOp = NULL) {
    std::wstring s = in;
    XjsNlSizeStripApx(s);
    static const wchar_t* const HEAD[] = { L"为", L"是", L"有", NULL };
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = HEAD; *p; p++) {
            const size_t n = wcslen(*p);
            if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) { s.erase(0, n); cut = true; break; }
        }
        if (!cut) break;
    }
    size_t i = 0, used = 0;
    bool hasOp = false;
    const char* o = XjsNlOpAt(s, 0, &used);
    if (o) { *op = o; hasOp = true; i = used; } else *op = ">=";   /* 没写算子 = "至少这么大" */
    double v = 0;
    if (!XjsNlSizeNum(s, &i, &v)) return false;
    std::wstring rest = XjsNlTrimWs(s.substr(i));
    size_t tailLen = 0;                                /* 后置比较语 (500兆以上) 先剥掉, 剩下的才是单位 */
    if (const char* top = XjsNlOpTail(rest, &tailLen)) {
        *op = top; hasOp = true;
        rest = XjsNlTrimWs(rest.substr(0, rest.size() - tailLen));
    }
    if (rest.size() > 1 && rest[0] == L'个') rest.erase(0, 1);   /* 1个G / 1.5个G / 2个GB */
    const double mult = XjsNlSizeUnit(rest);
    if (mult <= 0) return false;                       /* 认不出的单位 = 读不懂, 别猜 */
    if (XjsNlSizePbCnNum(rest, s.substr(0, i))) return false;   /* 中文数字+拍 → 让位时间档 */
    const double raw = v * mult;
    if (raw > 9.0e18) return false;             /* 超出 long long (10000000TB 一类): 转换是 UB,
                                                   MSVC 实际饱和成负数再被兜成 0 = 恒真 Size>=0 —— 宁红字 */
    *bytes = (long long)raw;
    if (v > 0 && raw > 0 && *bytes == 0) *bytes = 1;   /* 1bit 这类不足 1 字节的值向上取整 */
    if (!hasOp && v == 0) *op = "=";                   /* 裸 0 = 空文件 (不是 >=0) */
    if (hadOp) *hadOp = hasOp;
    return true;
}

/* double 字节量 → long long, 超过 9e18 钳到 9e18 (与本档 576/589 行同一条纪律: 钳上界,
   因为 ">=" / 约数窗的语义不受影响, 红字反而是降级)。回假只留给"根本不是正数"。
   为什么要有它: `(long long)` 越界转换在 MSVC 下饱和成**负数**, 再被 XjsNlSizeText 的
   `if (b<0) b=0` 兜成 0 → 条件静默成 `Size > 0` = 全命中, 比红字坏得多
   (2026-11-05 审计: 约数与 半-unit 两支各自手写折算, 只有 577 那一支带上了闸) */
static bool XjsNlSizeClamp(double raw, long long* out) {
    if (!(raw > 0)) return false;
    *out = (long long)(raw > 9.0e18 ? 9.0e18 : raw);
    return true;
}

/* 尺寸字面量 → 字节数: 认 `'100MB'` / `100M` / `500兆` / 裸字节数。
   生成端 (XjsNlSizeText) 把值写成 `'NMB'` 形给人看, 宿主把 SQL 原子翻成 -3 过滤脚本时
   (xjs_hosted.cpp XjsContainAtomToLua) 要把这一形读回数值 —— 单位表只此一份, 别在宿主抄第二张 */
bool XjsNlSizeBytesLit(const std::wstring& tok, long long* out) {
    if (!out) return false;
    std::wstring t = XjsNlTrim(tok);
    if (t.size() >= 2 && t.front() == L'\'' && t.back() == L'\'') t = XjsNlTrim(t.substr(1, t.size() - 2));
    if (t.empty()) return false;
    long long v = 0;
    if (XjsNlCnNum(t, &v)) { *out = v; return true; }          /* 纯数字 = 字节数 */
    const char* op = NULL;
    return XjsNlSizeOne(t, out, &op);                          /* 带单位: 走本档同一张单位表 */
}

/* 类型过滤: dir -1 = 文件和文件夹都算, 0 = 只要文件, 1 = 只要文件夹 */
static std::string XjsNlSizeWhere(const std::string& w, int dir) {
    std::string x = w;
    if (dir == 0) { if (!x.empty()) x += " AND "; x += "IsDir = 0"; }
    else if (dir == 1) { if (!x.empty()) x += " AND "; x += "IsDir = 1"; }
    if (x.empty()) return std::string();
    return std::string(XJS_NL_SIZE_HEAD) + x;
}
/* Size 值的**可读形** (2026-10-21 用户口径: 这条文本会进链、被复制出去、也直接投给引擎,
   `Size >= 2147483648` 人读不动, 要写成 `Size >= '2GB'`)。
   引擎的 SQL 大小字面量按 **1024 进制** 解析 = 与本档单位表同底, 所以**只在恰好整除时**才换成
   单位串, 两种写法取到的字节数一模一样; 整不出的 (1000 进制的那些模糊档下界、约数 ±10% 的边界、
   `半B`) 原样写字节数, 绝不四舍五入 (写出去的值一旦不等价, 筛选边界就被悄悄挪了)。
   取**最大可整除单位** = 数字最短。唯一出口 = 本函数 (Pred/Single 与两处区间拼装都过它),
   别在调用点各拼一份 */
static std::string XjsNlSizeText(long long b) {
    static const struct { long long u; const char* s; } U[] = {
        { 1LL << 40, "TB" }, { 1LL << 30, "GB" }, { 1LL << 20, "MB" }, { 1LL << 10, "KB" },
        { 0, NULL }
    };
    if (b < 0) b = 0;
    for (const auto* e = U; e->s; e++)
        if (b >= e->u && b % e->u == 0) return "'" + std::to_string(b / e->u) + e->s + "'";
    return std::to_string(b);
}

/* [lo, hi) → WHERE 片段 (lo=-1 无下界, hi=-1 无上界)。
   **文件夹自身在索引里 Size 恒 0**: 带尺寸区间的"只要文件夹"要么恒空 (下界 >0),
   要么恒真 (上界) —— 两种都是静默错结果, 宁红字 (2026-11-13 审计:
   `大于100M的文件夹` 恒空 / `小文件夹` `100M以内的文件夹` 恒真返回全部文件夹)。
   唯一放行 = 空档 [0,1): `空文件夹` 的既有直连口径 (一句话层另有子项计数版, 见
   XjsAiTryEmptyFolder), 翻案要连胶囊直连一起改, 口径见主题篇待裁决条目 */
static std::string XjsNlSizePred(const std::string& col, long long lo, long long hi, int dir) {
    if (dir == 1 && !(lo == 0 && hi == 1)) return std::string();
    std::string w;
    if (lo >= 0) w += col + " >= " + XjsNlSizeText(lo);
    if (hi >= 0) { if (!w.empty()) w += " AND "; w += col + " < " + XjsNlSizeText(hi); }
    return XjsNlSizeWhere(w, dir);
}
static std::string XjsNlSizeSingle(const std::string& col, const char* op, long long b, int dir) {
    if (dir == 1) return std::string();
    const std::string w = col + " " + op + " " + XjsNlSizeText(b < 0 ? 0 : b);
    return XjsNlSizeWhere(w, dir);
}

/* ================= 类型选择词 ================= */
/* 先长后短: "文件/文件夹" 必须先于 "文件夹"/"文件" 被整段吃掉 */
static const wchar_t* const XJS_SIZE_BOTH[] = {
    L"无论文件还是文件夹", L"不管文件还是文件夹", L"无论文件夹还是文件", L"不管文件夹还是文件",
    L"不分文件文件夹", L"不分文件夹文件",
    L"文件或者文件夹", L"文件夹或者文件", L"文件还是文件夹", L"文件夹还是文件",
    L"文件或者目录", L"目录或者文件", L"文件还是目录", L"目录还是文件",
    L"文件或文件夹", L"文件夹或文件", L"文件和文件夹", L"文件夹和文件",
    L"文件与文件夹", L"文件夹与文件", L"文件及文件夹", L"文件夹及文件",
    L"文件跟文件夹", L"文件夹跟文件", L"文件、文件夹", L"文件夹、文件",
    L"文件,文件夹", L"文件夹,文件", L"文件/文件夹", L"文件夹/文件",
    L"文件\\文件夹", L"文件夹\\文件", L"文件|文件夹", L"文件夹|文件",
    L"文件及/或文件夹", L"文件夹及/或文件",
    L"文件或目录", L"目录或文件", L"文件和目录", L"目录和文件",
    L"文件与目录", L"目录与文件", L"文件及目录", L"目录及文件",
    L"文件跟目录", L"目录跟文件", L"文件、目录", L"目录、文件",
    L"文件,目录", L"目录,文件", L"文件/目录", L"目录/文件",
    L"文件\\目录", L"目录\\文件", L"文件|目录", L"目录|文件",
    L"文件目录", L"目录文件", L"文件文件夹", L"文件夹文件",
    NULL };
static const wchar_t* const XJS_SIZE_DIR[] = {
    L"仅限文件夹", L"只算文件夹", L"只看文件夹", L"只要文件夹", L"仅文件夹", L"只文件夹",
    L"文件夹类", L"文件夹", L"资料夹",
    L"仅限目录", L"只要目录", L"只算目录", L"只看目录", L"仅目录", L"只目录",
    L"目录类", L"目录",
    NULL };
static const wchar_t* const XJS_SIZE_FILE[] = {
    L"仅限文件", L"只算文件", L"只看文件", L"只要文件", L"仅要文件", L"仅文件", L"只文件",
    L"普通文件", L"文件类", L"文件",
    NULL };
static const wchar_t* const XJS_SIZE_TYPE_MARK[] = {
    L"任意一个", L"任意一种", L"任何一个", L"随便一个", L"随便哪个", L"随便哪一个",
    L"哪种都行", L"哪个都行", L"哪样都行", L"哪样都可以", L"哪种都可以",
    L"两者都", L"二者都", L"两者", L"二者", L"任意", L"随便",
    L"文件类型不限", L"不限文件类型", L"类型不限", L"不限类型",
    /* **长词在前**: XjsNlSizeEraseAny 按表序逐个整词删, `都包括` 写在前面会把 `全都包括` 啃成
       残串 `全` (后面那条再也找不到) —— 标记虽然算认到了, 残字让整条读不懂 (2026-10-21 审计) */
    L"全都包括", L"都包括", L"都算", L"都要", L"都行", L"不分", L"无论", L"不管",
    L"任一", L"都", L"均", L"皆", NULL };
/* 尺寸标签: 先剥"文件大小"等整词, 避免把"文件大小"误认成"只文件" */
static const wchar_t* const XJS_SIZE_LABEL[] = {
    L"文件大小", L"文件体积", L"文件尺寸", L"文件占用", L"占用空间", L"占用大小",
    /* `占地大于1G` / `占地方超过100M` 的占地系 = 占用空间 的口语 (排序档那边同一族短名;
       不收则 `占地大` 被排序的 LOOSE_ADJ 吃掉、剩 `于1G` 整句红字, 2026-10-25 语料)。
       裸 `占用` 同批补: 排序标记闸收紧后它不能再靠"被抢成排序"兜着 (原先是
       SORT(假) + SIZE 两颗, 用户没让排) */
    /* 表序 = 剥除优先级 (XjsNlSizeEraseAny 按表序删子串): `占地` 是 `占地面积` 的前缀、
       `占用/空间` 分别是 `磁盘占用/磁盘空间` 的后缀 —— 短词在前会把长标签啃残
       (`磁盘占用大于1G` 曾剥成 `磁盘大于1G` 整句红, 2026-10-29 对账重排) */
    L"占地方", L"占地面积", L"占地", L"磁盘占用", L"磁盘空间", L"占用",
    L"空间", L"体积", L"尺寸", L"大小", NULL };

static bool XjsNlSizeCleanTypes(std::wstring& s, int* dir) {
    const bool both = XjsNlSizeEraseAny(s, XJS_SIZE_BOTH);
    const bool folders = XjsNlSizeEraseAny(s, XJS_SIZE_DIR);
    const bool files = XjsNlSizeEraseAny(s, XJS_SIZE_FILE);
    XjsNlSizeEraseAny(s, XJS_SIZE_TYPE_MARK);
    XjsNlSizeEraseAll(s, L"的");
    const bool hadType = both || folders || files;
    if (both || (files && folders) || (!files && !folders)) *dir = -1;
    else if (folders) *dir = 1;
    else *dir = 0;
    return hadType;
}
/* 范围/句首填充词: 从10M到100M / 介于10M到100M之间 / 大小为50M */
static void XjsNlSizeStripFiller(std::wstring& s) {
    /* 标签后的语气/系词 (`文件大小应该在50M左右` / `大小大概是1G` / `体积需要有500兆`):
       剥掉"应该/应当/需要/大概…"再交给数值解析 —— 只剥句首, 长词在前 */
    static const wchar_t* const HEAD[] = {
        L"应该是在", L"应该是", L"应该为", L"应当是在", L"应当是", L"应该", L"应当", L"应是",
        L"需要是", L"需要有", L"需要", L"大概是", L"大约在", L"大概在", L"约在",
        L"总共", L"一共", L"合计", L"整体", L"从", L"介于", L"在", L"是", L"为", L"有", L"共", NULL };
    static const wchar_t* const TAIL[] = {
        L"范围内", L"之间", L"区间", L"范围", NULL };
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = HEAD; *p; p++) {
            const size_t n = wcslen(*p);
            if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) { s.erase(0, n); cut = true; break; }
        }
        if (cut) continue;
        for (const wchar_t* const* p = TAIL; *p; p++) {
            const size_t n = wcslen(*p);
            if (s.size() > n && _wcsicmp(s.c_str() + s.size() - n, *p) == 0) {
                s.resize(s.size() - n);
                cut = true;
                break;
            }
        }
        if (!cut) break;
    }
}

/* ================= 模糊档位 ================= */
static bool XjsNlSizeTier(const std::wstring& s, long long* lo, long long* hi) {
    static const wchar_t* const EMPTY[] = { L"空文件", L"零字节", L"空", L"0字节", L"零", L"零大小",
        L"没内容", L"没有内容", L"空的", NULL };
    static const wchar_t* const TINY[] = { L"微型", L"微文件", L"极小", L"很小", L"超小", L"微不足道",
        L"微", L"微小", L"迷你", L"袖珍", L"极小文件", L"特别小", L"非常小", NULL };
    static const wchar_t* const SMALL[] = { L"小文件", L"较小", L"小型", L"小", L"小号", L"偏小",
        L"较小文件", L"比较小", L"小的", L"小不点", L"小一点", L"小一些", L"小些", L"小点儿",
        L"小点", L"稍小", L"稍微小", NULL };
    static const wchar_t* const MID[] = { L"中等文件", L"中等", L"中型", L"不大不小", L"不大", L"适中",
        L"中等大小", L"中等体积", L"中等的", L"一般大小", L"一般", L"正常大小", L"普通大小",
        L"常规大小", L"一般大", L"普通", L"正常", L"常规", NULL };
    static const wchar_t* const BIG[] = { L"大文件", L"较大", L"大型", L"大", L"大号", L"偏大",
        L"不小", L"较大文件", L"很大", L"比较大", L"大的", L"挺大", L"大一点", L"大一些",
        L"大些", L"大点儿", L"大点", L"稍大", L"稍微大", L"中大", L"中等偏大", NULL };
    static const wchar_t* const MIDLOW[] = { L"中等偏小", L"中小", NULL };
    static const wchar_t* const VAST[] = { L"超大文件", L"超大", L"巨大", L"巨型", L"硕大",
        L"非常大", L"海量", L"极大", L"巨大文件", L"特别大", L"特大文件", L"特大号", L"特大", NULL };
    struct T { const wchar_t* const* w; long long lo, hi; };
    static const T TAB[] = {
        { EMPTY, 0, 1 },
        { TINY,  -1, 10LL * 1024 },
        { SMALL, -1, 1024LL * 1024 },
        { MIDLOW, 100LL * 1024, 10LL * 1024 * 1024 },
        { MID,   1024LL * 1024, 100LL * 1024 * 1024 },
        { BIG,   100LL * 1024 * 1024, -1 },
        { VAST,  1024LL * 1024 * 1024, -1 },
    };
    std::wstring t = s;
    while (!t.empty() && (t.back() == L'的' || t.back() == L'啊' || t.back() == L'呀' ||
                          t.back() == L'吧' || t.back() == L'呢' || t.back() == L'嘛')) t.pop_back();
    auto hit = [&](const std::wstring& x) -> bool {
        for (const auto& r : TAB)
            for (const wchar_t* const* p = r.w; *p; p++)
                if (x == *p) { *lo = r.lo; *hi = r.hi; return true; }
        return false;
    };
    if (hit(t)) return true;
    if (t.size() > 2 && _wcsicmp(t.c_str() + t.size() - 2, L"文件") == 0) {
        if (hit(t.substr(0, t.size() - 2))) return true;
    }
    return false;
}

/* ================= 口语量词 ================= */
static bool XjsNlSizeQuant(const std::wstring& s0, long long* lo, long long* hi) {
    /* 约数语气词先剥 (`大概几十M` / `大约几百兆` / `差不多十几G`): 单值档 (XjsNlSizeOne)、
       数字多档 (XjsNlSizeDigitRange)、约数档 (XjsNlSizeApprox) 三路都在入口剥了, 唯独
       量词档漏 —— `大概50M` 绿、`大概十来个G` 绿, 唯独这一路整句红 (2026-11-13 审计)。
       表里没有任何条目含约数词, 剥除对既有命中无影响 */
    std::wstring s = s0;
    XjsNlSizeStripApx(s);
    if (s.empty()) return false;
    static const struct { const wchar_t* pre; double loF, hiF; } Q[] = {
        { L"几十", 10, 100 }, { L"数百", 100, 1000 }, { L"几百", 100, 1000 },
        { L"数千", 1000, 10000 }, { L"几千", 1000, 10000 }, { L"几万", 10000, 100000 },
        { L"十几", 10, 20 }, { L"二十几", 20, 30 }, { L"三十几", 30, 40 }, { L"四十几", 40, 50 },
        { L"五十几", 50, 60 }, { L"六十几", 60, 70 }, { L"七十几", 70, 80 }, { L"八十几", 80, 90 },
        { L"九十几", 90, 100 },
        { L"十余", 10, 20 }, { L"好几个", 5, 10 },
        { L"几个", 2, 10 }, { L"数个", 3, 10 },
        { L"上百", 100, 200 }, { L"上千", 1000, 2000 }, { L"上万", 10000, 20000 },
        /* 试在这里补 `百来/千来/万来` **无效且有害**（2026-11-04 探针：`不少于百来K`、`大于十来个G`
           照旧红）—— 这张表服务 包含/统计 的子项计数模糊量，带单位的尺寸走
           `XjsNlSizeQuant` 那一档。补在这里会把"百来"变成**计数**模糊量，改的是包含档语义。
           尺寸这一族的正确落点是 XjsNlSizeQuant，另开一刀 */
        { L"成百", 200, 1000 }, { L"成千", 2000, 10000 }, { L"成万", 20000, 100000 },
        { L"十来", 10, 20 }, { L"数十", 20, 100 }, { L"数万", 10000, 100000 },
        /* `千把兆` / `百把M`: 把 系约数与包含档 VAGUE 的 千把/百把 同族 (那边 2026-10-25 补的
           时候尺寸档漏带, 同一句话 `千把个文件` 绿 `千把M的日志` 红, 2026-10-29 对账补) */
        { L"千把", 1000, 2000 }, { L"百把", 100, 200 }, { L"万把", 10000, 20000 },
        { L"好几", 5, 10 }, { L"几", 2, 10 }, { L"数", 3, 10 },
        { NULL, 0, 0 }
    };
    for (const auto* q = Q; q->pre; q++) {
        const size_t n = wcslen(q->pre);
        if (s.size() > n && _wcsnicmp(s.c_str(), q->pre, n) == 0) {
            std::wstring rest = XjsNlTrimWs(s.substr(n));
            /* 尾上的约数语气 (`几十兆上下` / `几十兆左右`): 模糊根自己已是区间, 语气词剥掉
               (2026-10-24 语料, 缺它整句红字) */
            for (;;) {
                bool cutSuf = false;
                static const wchar_t* const SUF[] = { L"左右", L"上下", L"前后", NULL };
                for (const wchar_t* const* p2 = SUF; *p2; p2++) {
                    const size_t sn = wcslen(*p2);
                    if (rest.size() > sn && rest.compare(rest.size() - sn, sn, *p2) == 0) {
                        rest = XjsNlTrimWs(rest.substr(0, rest.size() - sn));
                        cutSuf = true;
                        break;
                    }
                }
                if (!cutSuf) break;
            }
            if (!rest.empty() && rest[0] == L'个') rest = XjsNlTrimWs(rest.substr(1));
            double scale = 1;
            bool big = false;      /* 万/亿 被吃掉 = 量级自己已经说了多大, 后面不必再带 B/M 单位 */
            if (!rest.empty() && rest[0] == L'万') { scale = 10000.0; rest = XjsNlTrimWs(rest.substr(1)); big = true; }
            else if (!rest.empty() && rest[0] == L'亿') { scale = 100000000.0; rest = XjsNlTrimWs(rest.substr(1)); big = true; }
            /* 口语量词必须带单位: `几个`/`几十` 单独出现没有尺寸语义 (曾按裸数字读成
               2~10 字节, 于是 `找几个大文件` 的前缀被当成一颗尺寸条件) —— 但 `几百万` `几亿`
               `几十亿` 是例外: 那一层的 万/亿 已经给了绝对大小, 按**字节**落 (2026-10-21 对账) */
            if (rest.empty()) {
                if (!big) return false;
                *lo = (long long)(q->loF * scale);
                *hi = (long long)(q->hiF * scale);
                return true;
            }
            const double mult = XjsNlSizeUnit(rest);
            if (mult <= 0) return false;
            if (XjsNlSizePbCnNum(rest, std::wstring(q->pre))) return false;   /* 几十拍 一类不存在 */
            const double loV = q->loF * scale * mult, hiV = q->hiF * scale * mult;
            if (loV > 9.0e18 || hiV > 9.0e18) return false;   /* 同 XjsNlSizeOne: 超 long long 的量宁红字
                                            (几十eb 一类, 转换 UB 饱和成负值 → 整条条件静默消失, 2026-10-27 审计) */
            *lo = (long long)loV;
            *hi = (long long)hiV;
            return true;
        }
    }
    return false;
}

/* 数字+多/几/余/来: 50多M → [50M+1, 60M); 100多兆 → [100M+1, 200M);
   50来M → ±10% 区间 */
static bool XjsNlSizeDigitRange(const std::wstring& in, long long* lo, long long* hi) {
    /* 前导比较算子先剥 (`大于百来K` / `不少于百来K`): 单值档 XjsNlSizeOne 自己吃算子, 约数档
       原先没吃 —— `百来K的歌` 绿、`大于百来K的文件` 红, 差的就是这两个字
       (2026-11-04 一亿行普查 `来K的/来G的` 817 行)。区间口径不变, 算子只决定"上下界取哪一侧"
       (XjsNlSizePred 走区间, 与 `几十M` 同一条既有口径) */
    std::wstring s = in;
    {
        size_t u = 0;
        if (XjsNlOpAt(s, 0, &u)) s.erase(0, u);
        /* 语气副词 (`大概百来K` / `大约十来个G`) 与算子同一层剥 —— 单值档在 XjsNlSizeStripApx
           里已经剥过, 约数档没有, 于是"大概"两个字把整句顶红 (2026-11-04 普查 `来K的`) */
        XjsNlSizeStripApx(s);
    }
    size_t i = 0;
    double v = 0;
    if (!XjsNlSizeNum(s, &i, &v)) return false;
    if (i >= s.size()) return false;
    const wchar_t c = s[i];
    bool tailLai = false;                        /* `2G来` 的尾置 来 = 约 (±10%), 不是"多于" */
    /* `十来个G` = `十来G`: 量词 `个` 夹在数字与 `来` 之间 (2026-11-04 普查 `来G的` 420 行)。
       与 `50多个M` 那族的 `个` 同一层, 只是位置在 `来` **之前** —— 旧写法只认"数字+来"与
       "数字+单位+来", 中间夹一个 `个` 就整句红字 */
    const bool laiAfterGe = (c == L'个' && i + 1 < s.size() && s[i + 1] == L'来');
    std::wstring rest;
    if (c == L'多' || c == L'几' || c == L'余' || c == L'来' || laiAfterGe) {
        rest = s.substr(i + (laiAfterGe ? 2 : 1));
    } else {
        /* `2G多` / `2兆多` 的后置写法: 数字 + 单位 + 多/几/余/来 —— 单位夹在中间
           (中文数字版 `四个多G` 有认法, ASCII/单位字版没有, 2026-10-24 语料整句红字;
           `来` 与 `50来M` 的约数同族, 2026-10-29 补) */
        size_t j = i;
        while (j < s.size() && ((s[j] >= L'a' && s[j] <= L'z') || (s[j] >= L'A' && s[j] <= L'Z') ||
                                s[j] == L'兆' || s[j] == L'吉' || s[j] == L'太' || s[j] == L'拍' ||
                                s[j] == L'艾' || s[j] == L'字' || s[j] == L'节'))
            j++;
        if (j == i || j >= s.size() ||
            (s[j] != L'多' && s[j] != L'几' && s[j] != L'余' && s[j] != L'来')) return false;
        tailLai = (s[j] == L'来');
        rest = s.substr(i, j - i) + s.substr(j + 1);
    }
    if (!rest.empty() && rest[0] == L'个') rest.erase(0, 1);          /* 50多个M / 20几个G */
    double scale = 1;
    if (!rest.empty() && rest[0] == L'万') { scale = 10000.0; rest.erase(0, 1); }
    else if (!rest.empty() && rest[0] == L'亿') { scale = 100000000.0; rest.erase(0, 1); }
    const double mult = XjsNlSizeUnit(rest) * scale;
    if (mult <= 0) return false;
    if (XjsNlSizePbCnNum(rest, s.substr(0, i))) return false;   /* 中文数字+拍多 一类不存在 */
    const double raw = v * mult;
    if (raw > 9.0e18) return false;             /* 同 XjsNlSizeSingle: 超 long long 的量宁红字不猜 */
    const long long base = (long long)raw;
    if (c == L'来' || tailLai || laiAfterGe) {
        *lo = (long long)(base * 0.9);
        *hi = (long long)(base * 1.1);
    } else {
        long long ip = (long long)v;
        long long step = 1;
        while (ip >= 10) { ip /= 10; step *= 10; }
        const long long upper = ((long long)v / step + 1) * step;
        *lo = base + 1;
        double hiV = upper * mult;   /* upper ≈ 下一数量级 ≤ 10×raw: base 过了 9e18 闸, hi 仍可越
                                        long long → 钳上界即可 (">= base+1" 语义不受影响) */
        if (hiV > 9.0e18) hiV = 9.0e18;
        *hi = (long long)hiV;
    }
    if (*hi <= *lo) *hi = *lo + 1;
    return true;
}

/* 两个相邻中文数字 + 量级: `三四百兆` / `两三百兆` / `五六十万` / `两三千万`。
   这一族说的是**一段区间** (300~400 兆), 不是"取后一个数": 走单值解析会把 `三四百兆` 落成
   `Size >= 400MB` (2026-10-23 实锤的静默错档 —— 用户要的那一段被换成了"至少这么大")。
   只收"两个数字 + 一个量级"这一种形状; `三百兆` (一个数字) 仍按单值走, `两三百` 后面挂的
   单位先按尺寸单位换算, 没挂就当字节数 */
static bool XjsNlSizeCnPairBand(const std::wstring& s, long long* lo, long long* hi) {
    static const struct { const wchar_t* w; double m; } UNIT[] = {
        { L"百万", 1e6 }, { L"千万", 1e7 }, { L"百亿", 1e10 }, { L"千亿", 1e11 },
        { L"万亿", 1e12 }, { L"亿", 1e8 }, { L"万", 1e4 }, { L"千", 1e3 }, { L"百", 1e2 },
        { L"十", 1e1 },
        { NULL, 0 }
    };
    if (s.size() < 3) return false;
    const int d1 = XjsNlCnDigitValue(s[0]);
    const int d2 = XjsNlCnDigitValue(s[1]);
    if (d1 < 1 || d2 < 1 || d1 >= d2) return false;
    double mag = 0;
    size_t at = 2;
    for (const auto* u = UNIT; u->w; u++) {
        const size_t n = wcslen(u->w);
        if (s.compare(at, n, u->w) == 0) { mag = u->m; at += n; break; }
    }
    if (mag <= 0 && s.size() > 3 && s[2] == L'个') {
        /* `两三个G` / `三五个G`: 量词 `个` 夹在两个数字与单位之间 = **个位上的区间**
           (2..3 个 G)。早前量级表不收 `个`, 走约数单值落成 `Size >= 3GB` 单侧界 (2026-10-23
           真实语料实锤 `两三个G的`)。rest 必须真是尺寸单位 —— 裸 `两三个` 是个数说法
           (包含档的连写区间), 不归尺寸档 */
        if (XjsNlSizeUnit(XjsNlTrimWs(s.substr(3))) > 0) { mag = 1; at = 3; }
    }
    if (mag <= 0) return false;
    std::wstring rest = s.substr(at);
    if (!rest.empty() && rest[0] == L'个') rest.erase(0, 1);
    double mult = XjsNlSizeUnit(rest);
    if (mult <= 0) {
        /* `五六十万` = 十 × 万 (两个数字与量级之间还夹着一个 十) */
        static const struct { const wchar_t* w; double m; } CN[] = {
            { L"百万", 1e6 }, { L"千万", 1e7 }, { L"亿", 1e8 }, { L"万", 1e4 }, { NULL, 0 }
        };
        for (const auto* c = CN; c->w; c++) {
            const size_t n = wcslen(c->w);
            if (rest.compare(0, n, c->w) != 0) continue;
            const std::wstring tail = rest.substr(n);
            const double extra = XjsNlSizeUnit(tail);
            if (!tail.empty() && extra <= 0) return false;   /* 量级后面写的不是尺寸单位 */
            mult = c->m * (extra > 0 ? extra : 1.0);
            break;
        }
        if (mult <= 0) {
            if (!rest.empty()) return false;                /* 量级后面还挂着别的字 = 不是这一族 */
            mult = 1;
        }
    }
    const double u = mag * mult;
    *lo = (long long)(d1 * u);
    *hi = (long long)(d2 * u) + 1;                      /* 上界含端点 (Pred 按 [lo,hi) 出片段) */
    if (*hi <= *lo) *hi = *lo + 1;
    return true;
}

/* ================= 约数 ================= */
static bool XjsNlSizeApprox(const std::wstring& s, long long* lo, long long* hi) {
    /* 前后/中缀都剥 (大约50M左右 / 差不多500兆 / 近500兆) */
    std::wstring t = s;
    if (!XjsNlSizeStripApx(t)) return false;
    if (t.empty()) return false;
    long long b = 0;
    const char* op = NULL;
    if (!XjsNlSizeOne(t, &b, &op)) return false;
    /* ±10% 的窗必须两侧都折得下: 缺这道闸时 `大约8.5e18字节` 的 hi 溢出成负数,
       下一行 `hi<=lo` 又把它补成 lo+1 → 一个 1 字节宽的窗冒充"约数" (2026-11-05 审计) */
    if (!XjsNlSizeClamp(b * 0.9, lo) || !XjsNlSizeClamp(b * 1.1, hi)) return false;
    if (*hi <= *lo) *hi = *lo + 1;
    return true;
}

/* ================= 入口 ================= */
/* 只留类型条件 (无尺寸谓词): `文件` / `文件或文件夹` / `大小不限` */
static std::string XjsNlSizeOnlyType(int dir, bool hadType) {
    if (!hadType || dir == -1) return std::string(XJS_NL_SIZE_HEAD) + "1=1";
    return XjsNlSizeWhere("", dir);
}
/* 区间端点: 剥约数后再解析 (10M-100M左右 / 从10M至100M) */
static bool XjsNlSizeEndPoint(const std::wstring& in, long long* v, const char** op, bool* hadOp) {
    std::wstring t = in;
    XjsNlSizeStripApx(t);
    XjsNlSizeEraseAll(t, L"的");
    return XjsNlSizeOne(t, v, op, hadOp);
}
static bool XjsNlSizeIsLowerOp(const char* op) { return op && (op[0] == '>' ); }
static bool XjsNlSizeIsUpperOp(const char* op) { return op && (op[0] == '<'); }

/* 整串是不是纯 "数字 + 尺寸单位" (`1.5拍` / `2G` / `500兆`)。给 @一句话 时间档让位:
   `1.5拍` 的 `1.5` 会被日期段读成 1 月 5 日, 再被 `拍`(创建动词) 认成一天窗口 ——
   一条假时间条件。**必须带单位**, 裸 `3.15` 仍按日期走 (`3.15` = 3 月 15 日的既有口径)。 */
bool XjsNlSizeNumberUnitOnly(const std::wstring& raw) {
    std::wstring s = XjsNlSizeNorm(XjsNlStripTailPleasure(XjsNlScopeStrip(XjsNlStripLeadPhrase(raw))));
    if (s.empty()) return false;
    size_t i = 0;
    double v = 0;
    if (!XjsNlSizeNum(s, &i, &v)) return false;
    std::wstring rest = XjsNlTrimWs(s.substr(i));
    if (!rest.empty() && rest[0] == L'个') rest = XjsNlTrimWs(rest.substr(1));
    if (rest.empty()) return false;
    /* 中文数字 + 拍 一族必须与 XjsNlSizeOne 里那道否决**同进同退** (见该函数 246 行):
       本函数的职责是"让 @一句话 的时间档别读这一截", 而 `五一拍` 恰恰是要**留给时间档**的
       (5月1日 + 拍=创建)。这里缺闸时 SizeOne 认不出、时间档又被自己拦掉 → 两侧全死、整句红字,
       与"让位"两个字完全相反 (2026-11-05 审计: `五一拍的带GPS的照片`) */
    if (XjsNlSizePbCnNum(rest, s.substr(0, i))) return false;
    return XjsNlSizeUnit(rest) > 0;
}

static std::string XjsNlSizeSqlMake(const char* col, const std::wstring& raw) {
    if (!col) return std::string();
    const std::string c = col;
    /* 句首客套先剥, 再归一; 句尾语气 (都行/随便) 要**在"不限大小"判定之后**才剥,
       否则 `大小都行` 会被先剥成 `大小`, 丢掉"不限"的意思 */
    std::wstring s0 = XjsNlStripLeadPhrase(XjsNlScopeStrip(raw));
    /* `略大于100M` / `远超过1G` / `略微低于50M`: 程度副词 + 比较算子 —— 副词剥掉照算子读
       ("略"本身拍不出确定量, 与 `比X大一点` 不接数量同一条口径; 2026-10-24 语料) */
    {
        size_t u0 = 0;
        if (!XjsNlOpAt(s0, 0, &u0)) {
            static const wchar_t* const MOD[] = { L"稍稍", L"稍微", L"略略", L"略微", L"略", L"远远", L"远", NULL };
            for (const wchar_t* const* p = MOD; *p; p++) {
                const size_t n = wcslen(*p);
                if (s0.size() <= n || s0.compare(0, n, *p) != 0) continue;
                std::wstring rest = s0.substr(n);
                size_t u2 = 0;
                if (XjsNlOpAt(rest, 0, &u2)) { s0 = rest; break; }
            }
        }
    }
    /* `大小比1G还大` / `体积比500M小`: 标签 + `比` 两头原先都不认 (标签档不吃 `比`, `比` 那支
       只认句首) —— 标签 + `比` 连写时把标签剥掉 (2026-10-24 语料) */
    {
        static const wchar_t* const LBL[] = {
            L"文件大小", L"占用空间", L"所占空间", L"大小", L"体积", L"尺寸", L"占用", L"空间", NULL };
        for (const wchar_t* const* p = LBL; *p; p++) {
            const size_t n = wcslen(*p);
            if (s0.size() > n && s0.compare(0, n, *p) == 0 && s0.compare(n, 1, L"比") == 0) { s0 = s0.substr(n); break; }
        }
    }
    /* `四个多G` / `一个多M`: 数字与"多"之间的量词 `个` 剥掉, 与 `三千多兆` 同一族
       ([4G,5G) 那档)。只在剥完后面真站着尺寸单位时剥 —— `三千多个文件` 的主体是文件, 不动 */
    {
        const size_t at = s0.find(L"个多");
        if (at != std::wstring::npos && at > 0) {
            bool numBefore = true;
            for (size_t k = 0; k < at && numBefore; k++)
                if (!(iswdigit(s0[k]) || XjsNlIsCnNum(s0[k]))) numBefore = false;
            if (numBefore && XjsNlSizeUnit(s0.substr(at + 2)) > 0) s0.erase(at, 1);
        }
    }
    const std::wstring sn = XjsNlSizeNorm(s0);
    if (sn.empty()) return std::string();

    /* `不限大小/大小都行/任意大小` = 去掉尺寸条件 (仍保留 文件/文件夹 类型) */
    {
        static const wchar_t* const ANYW[] = {
            L"不限大小", L"大小不限", L"任意大小", L"大小任意", L"大小都行", L"大小都可以",
            L"大小都成", L"大小也行", L"大小也可以", L"大小就行", L"大小即可", L"大小都好",
            L"大小随便", L"大小随意", L"大小无所谓", L"无论大小",
            L"不限尺寸", L"尺寸不限", L"尺寸都行", L"尺寸都可以", L"尺寸都成",
            L"体积都行", L"体积都可以", L"体积都成", L"占用都行", L"占用都可以",
            L"空间都行", L"空间都可以",
            /* 否定式同族: `无大小限制/没有大小限制` 说的也是"不限" —— 表里原先只有
               "不限/任意/都行"系, 否定系整句红 (2026-11-13 审计; AI 层 XjsAiTrySizeAny
               的 ANYW 与本表同批同步) */
            L"无大小限制", L"大小无限制", L"大小没有限制", L"没有大小限制", L"不限制大小",
            L"无尺寸限制", L"尺寸无限制", L"尺寸没有限制", L"没有尺寸限制", L"不限制尺寸",
            L"无体积限制", L"体积无限制", L"体积没有限制", L"没有体积限制", L"不限制体积",
            NULL };
        bool any = false;
        for (const wchar_t* const* p = ANYW; *p; p++) if (sn.find(*p) != std::wstring::npos) { any = true; break; }
        if (any) {
            std::wstring tmp = sn;
            int adir = -1;
            const bool hadType = XjsNlSizeCleanTypes(tmp, &adir);
            return XjsNlSizeOnlyType(adir, hadType);
        }
    }
    s0 = XjsNlStripTailPleasure(s0);
    std::wstring s = XjsNlSizeNorm(s0);
    if (s.empty()) return std::string();

    /* 尺寸标签先剥: "文件大小"不是"只要文件", 而是这一档的名字 */
    XjsNlSizeEraseAny(s, XJS_SIZE_LABEL);
    XjsNlSizeEraseAll(s, L"的");
    if (s.empty()) return std::string();
    /* `大小正好100M` / `体积恰好1G`: 标签剥掉后剩 `正好100M`。若不先归一成 `等于100M`,
       前面的档位字 `大` 会把整句抢成 `大`(>=100MB) + 尾巴 `小正好100M`，整句红字
       (2026-12-03 批量语料实锤)。只在后面真是数字时才转，`只有视频` 不受影响。 */
    {
        static const wchar_t* const EXACT[] = { L"正好", L"恰好", L"刚好", NULL };
        bool negExact = false;
        std::wstring exactBody = s;
        if (exactBody.size() > 2 && exactBody.compare(0, 2, L"不是") == 0) {
            negExact = true;
            exactBody = XjsNlTrim(exactBody.substr(2));
        }
        for (const wchar_t* const* p = EXACT; *p; p++) {
            const size_t n = wcslen(*p);
            if (exactBody.size() <= n || exactBody.compare(0, n, *p) != 0) continue;
            std::wstring rest = XjsNlTrim(exactBody.substr(n));
            if (rest.empty()) break;
            if (!iswdigit(rest[0]) && rest[0] != L'.' && XjsNlCnDigitValue(rest[0]) <= 0) break;
            s = (negExact ? L"不等于" : L"等于") + rest;
            break;
        }
    }
    /* `好几十G` / `好几百兆` 的 `好` 是程度前缀 (2026-10-23 真实语料: `好几十G的视频` 红字
       而 `几十G` 正常)。只在后面真是数字/几 字时剥, 裸 `好` 属于取值不动。
       **量词表自己的 `好几个` 条目 ([5,10)) 不剥**: 剥了会按 `几个` 的 [2,10) 命中,
       下界被静默从 5G 放宽到 2G —— 先按原词试量词档, 命中就整串留给量词档
       (2026-11-13 审计) */
    if (s.size() > 1 && s[0] == L'好') {
        const wchar_t nc = s[1];
        long long qlo = 0, qhi = 0;
        if ((iswdigit(nc) || nc == L'几' || nc == L'成' || XjsNlCnDigitValue(nc) > 0) &&
            !XjsNlSizeQuant(s, &qlo, &qhi))
            s = XjsNlTrimWs(s.substr(1));
    }

    long long lo = 0, hi = 0;
    /* ① 先按原词试模糊档: 大文件/小文件…保持原有"文件和文件夹都算"的口径 */
    if (XjsNlSizeTier(s, &lo, &hi)) return XjsNlSizePred(c, lo, hi, -1);

    /* ② 文件/文件夹类型; 没写类型 = 两者都算 */
    int dir = -1;
    const bool hadType = XjsNlSizeCleanTypes(s, &dir);
    XjsNlSizeStripFiller(s);
    if (s.empty()) return XjsNlSizeOnlyType(dir, hadType);

    /* ③ 类型剥掉后再试模糊档: 大文件夹 → 大 + 文件夹; 空文件夹 → 空 + 文件夹 */
    if (XjsNlSizeTier(s, &lo, &hi)) return XjsNlSizePred(c, lo, hi, dir);

    /* 程度字 + 数量段 (`小两百兆` / `大三百兆`) = "略小于/略大于那个数"的一段: 不接的话
       `小两百兆` 会被上游拆成 `小`(<1MB) + `两百兆`(>=200MB) 两颗矛盾条件 (恒空),
       2026-10-23 真实语料实锤。区间口径: 小 = [0.75v, v) · 大 = [v, 1.25v)。
       One 带不带比较算子都收 (`两百兆` 裸值自带 >=, 值本身才是要的那一点) */
    if (s.size() > 1 && (s[0] == L'小' || s[0] == L'大')) {
        long long v = 0;
        const char* vop = NULL;
        std::wstring body = XjsNlSizeNorm(s.substr(1));
        if (XjsNlSizeOne(body, &v, &vop) && v > 0) {
            const bool isSmall = (s[0] == L'小');   /* 变量名避 small: rpcndr.h 把它 #define 成 char */
            const long long alo = isSmall ? (long long)(v * 0.75) : v;
            double ahiV = isSmall ? (double)v : (v * 1.25);   /* v 已过 One 的 9e18 闸, ×1.25 仍可越
                                                                 long long → 钳上界 (">= v" 语义不受影响) */
            if (ahiV > 9.0e18) ahiV = 9.0e18;
            const long long ahi = (long long)ahiV;
            return XjsNlSizePred(c, alo, ahi, dir);
        }
        /* 量级词前的 大/小 (`大几十兆` / `小几百K`) 是语气程度 ("几十兆偏多/偏少"拆不出窗),
           按量级原窗走 —— 不剥会被档位词抢先拆成 `大`(>=100MB) + `几十兆`([10,100)MB)
           两颗矛盾条件恒空 (2026-10-24 语料 `大几十兆的日志`) */
        {
            long long qlo = 0, qhi = 0;
            if (XjsNlSizeQuant(body, &qlo, &qhi)) return XjsNlSizePred(c, qlo, qhi, dir);
        }
    }
    /* (N + 0.5) × 单位两分支共用的**方向词表**: `以上/不到` 这类尾巴把约数变成单侧界 */
    static const struct { const wchar_t* w; const char* op; } HALF_QUAL[] = {
        { L"及以上", ">=" }, { L"或以上", ">=" }, { L"以上", ">=" }, { L"及以下", "<=" },
        { L"或以下", "<=" }, { L"以下", "<=" },
        { L"以内", "<=" }, { L"之内", "<=" }, { L"以里", "<=" },
        /* 往上/往下 与 XjsNlOpTail 同一口径 = 不含本数 (test_nl_parse 锁着 `50M往上` = `>`),
           两种说法一个 >= 一个 > 曾是静默换义 (2026-10-29 统一) */
        { L"往上", ">" }, { L"往下", "<" }, { L"之上", ">" }, { L"之下", "<" },
        { L"未满", "<" }, { L"不满", "<" }, { L"开外", ">" },
        /* `半个G不到` 的后置 `不到` = `<` (与 `50M不到` 的后置语同一口径, 2026-10-24 语料:
           缺它时半个G那族的后置整句红字) */
        { L"不到的", "<" }, { L"不到", "<" }, { NULL, NULL }
    };
    /* `一个半G` / `两个半兆` = (N + 0.5) × 单位的约数段 (±10%)。早前量词被剥只剩 `半G`
       (0.5G), 整数部分静默丢失 (`一个半G的视频` 实测只有半G那一截, 2026-10-23 语料)。
       **算子在前在后都接** (`超过一个半G` / `一个半G以上`): 不接的话 `一个` 会被上游
       当冠词剥掉, `一个半G以上` 曾静默读成 `半G以上` = ≥512MB, 整数部分没了 (2026-10-25 实锤);
       写了方向就按方向出**单侧界**, 与下面 `半个G以上` 分支同一口径 */
    {
        size_t opUsed = 0;
        const char* hop = XjsNlOpAt(s, 0, &opUsed);
        std::wstring core = hop ? XjsNlTrim(s.substr(opUsed)) : s;
        const char* qop = NULL;
        for (const auto* q = HALF_QUAL; q->w; q++) {
            const size_t n = wcslen(q->w);
            if (core.size() >= n && _wcsicmp(core.c_str() + core.size() - n, q->w) == 0) {
                qop = q->op;
                core.resize(core.size() - n);
                core = XjsNlTrim(core);
                break;
            }
        }
        const size_t ge = core.find(L"个半");
        if (ge != std::wstring::npos && ge > 0 && ge < core.size()) {
            const std::wstring numPart = core.substr(0, ge);
            const std::wstring unitPart = core.substr(ge + 2);
            size_t ni = 0;
            double nv = 0;
            if (numPart.size() == 1 && XjsNlCnDigitValue(numPart[0]) > 0)
                nv = XjsNlCnDigitValue(numPart[0]);
            else if (!XjsNlSizeNum(numPart, &ni, &nv) || ni != numPart.size()) nv = -1;
            const double um = (unitPart.empty()) ? 0 : XjsNlSizeUnit(unitPart);
            if (nv > 0 && um > 0) {
                const double mid = (nv + 0.5) * um;
                const char* useOp = hop ? hop : qop;
                long long mv = 0;
                if (!XjsNlSizeClamp(mid, &mv)) return std::string();
                if (useOp) return XjsNlSizeSingle(c, useOp, mv, dir);
                if (!XjsNlSizeClamp(mid * 0.9, &lo) || !XjsNlSizeClamp(mid * 1.1, &hi))
                    return std::string();
                if (hi <= lo) hi = lo + 1;
                return XjsNlSizePred(c, lo, hi, dir);
            }
        }
        /* `1G半` / `两兆半` = N.5 × 单位 —— `一个半G` 的换序形 (单位插在数字与 半 之间),
           同一个 (N+0.5)×单位 窗, 别让两种说法一个绿一个红 (2026-10-25 语料:
           `1G半的视频` 曾整句红字) */
        if (core.size() >= 3 && core.back() == L'半') {
            const std::wstring base = XjsNlTrim(core.substr(0, core.size() - 1));
            size_t ni = 0;
            double nv = 0;
            double um = 0;
            if (!base.empty() && XjsNlSizeNum(base, &ni, &nv) && ni > 0 && ni < base.size())
                um = XjsNlSizeUnit(base.substr(ni));
            if (nv > 0 && um > 0) {
                const double mid = (nv + 0.5) * um;
                const char* useOp = hop ? hop : qop;
                long long mv = 0;
                if (!XjsNlSizeClamp(mid, &mv)) return std::string();
                if (useOp) return XjsNlSizeSingle(c, useOp, mv, dir);
                if (!XjsNlSizeClamp(mid * 0.9, &lo) || !XjsNlSizeClamp(mid * 1.1, &hi))
                    return std::string();
                if (hi <= lo) hi = lo + 1;
                return XjsNlSizePred(c, lo, hi, dir);
            }
        }
    }
    /* `半个多G` = 0.5..0.75 个单位 ("半个多" = 过半但不到四分之三, 2026-10-23 语料红字项)。
       `半G多` 是同一句话的换序写法 (单位插在中间) —— 同一个窗, 别让两种说法一个绿一个红
       (2026-10-25 语料: `半G多的视频` 曾整句红字) */
    if (s.size() > 3 && s.compare(0, 3, L"半个多") == 0) {
        const double hm = XjsNlSizeUnit(s.substr(3));
        if (hm > 0) {
            lo = (long long)(hm * 0.5);
            hi = (long long)(hm * 0.75);
            if (hi <= lo) hi = lo + 1;
            return XjsNlSizePred(c, lo, hi, dir);
        }
    }
    if (s.size() > 2 && s[0] == L'半' && s.back() == L'多') {
        const double hm = XjsNlSizeUnit(s.substr(1, s.size() - 2));
        if (hm > 0) {
            lo = (long long)(hm * 0.5);
            hi = (long long)(hm * 0.75);
            if (hi <= lo) hi = lo + 1;
            return XjsNlSizePred(c, lo, hi, dir);
        }
    }
    /* `大半G` / `大半个G` 的 `大半` = 过半 (程度字, 与时间档 `大半个月` 同一条: 按半拍窗口)
       —— 归一成 半X 再走下面的半段 (2026-10-25 语料: `大半G的文档` 曾整句红字)。
       `小半G`/`小半个G` 同一处理 (`小半` 也是"约半"的程度字, 拍半那个窗) */
    if (s.size() > 2 && (s.compare(0, 2, L"大半") == 0 || s.compare(0, 2, L"小半") == 0))
        s = XjsNlTrim(s.substr(1));

    /* 半X / 一半X (含 半B / 半个字节 = [0,1))。
       `差不多半个G` / `大概半个G`: 约数前缀先剥再走半段 (与 `差不多500M` 同一条口径) ——
       只在剥完真以 半/一半 收头时采纳, 别的形状不动 (2026-10-24 语料) */
    {
        std::wstring apx = s;
        XjsNlSizeStripApx(apx);
        if (apx != s && apx.size() > 1 && (apx[0] == L'半' || apx.compare(0, 2, L"一半") == 0)) s = apx;
    }
    auto halfTry = [&](std::wstring u) -> bool {
        XjsNlSizeStripApx(u);
        if (!u.empty() && u[0] == L'个') u.erase(0, 1);
        const double mult = XjsNlSizeUnit(u);
        if (mult <= 0) return false;
        lo = (long long)(mult * 0.4);
        hi = (long long)(mult * 0.6);
        if (hi <= lo) hi = lo + 1;
        return true;
    };
    if (s.size() > 1 && s[0] == L'半' && halfTry(s.substr(1))) return XjsNlSizePred(c, lo, hi, dir);
    if (s.size() > 2 && s.compare(0, 2, L"一半") == 0 && halfTry(s.substr(2))) return XjsNlSizePred(c, lo, hi, dir);
    /* 半 + 算子/方向词 (`超过半G` / `半个G以上`): 写了方向就按方向出**单侧界** ——
       裸 `半个G` 是 ±20% 的约数区间 [0.4×单位, 0.6×单位) (test_nl_parse 钉着的既有行为),
       而 `以上/超过` 明确说的是那一点 (2026-10-23 语料; 注释原写 ±10% 与代码不符, 2026-11-07 对齐) */
    {
        size_t opUsed = 0;
        const char* hop = XjsNlOpAt(s, 0, &opUsed);
        std::wstring hrest = hop ? XjsNlTrim(s.substr(opUsed)) : s;
        bool half = false;
        if (hrest.size() > 1 && hrest[0] == L'半') { half = true; hrest = hrest.substr(1); }
        else if (hrest.size() > 2 && hrest.compare(0, 2, L"一半") == 0) { half = true; hrest = hrest.substr(2); }
        if (half) {
            if (!hrest.empty() && hrest[0] == L'个') hrest = hrest.substr(1);
            XjsNlSizeStripApx(hrest);
            const char* qop = NULL;
            for (const auto* q = HALF_QUAL; q->w; q++) {
                const size_t n = wcslen(q->w);
                if (hrest.size() >= n && _wcsicmp(hrest.c_str() + hrest.size() - n, q->w) == 0) {
                    qop = q->op;
                    hrest.resize(hrest.size() - n);
                    hrest = XjsNlTrim(hrest);
                    break;
                }
            }
            const double mult = XjsNlSizeUnit(hrest);
            const char* useOp = hop ? hop : qop;
            if (mult > 0 && useOp) return XjsNlSizeSingle(c, useOp, (long long)(mult * 0.5), dir);
        }
    }
    /* `比100M大一点` / `比1G小一些`: 严格大于/小于那个值。`一点/一些/点儿/点/些/多/少` 只是语气 ——
       没有确定量可加, 方向照你写的; 要精确区间请写 `100M到200M` (2026-10-23 语料)。
       `比1G还大` / `比1G要大` / `比1G大不少` 同一形 (2026-10-24 语料): `还/要` 是"值与方向字"
       之间的语气副词, `不少` 是"多"一档的语气词 —— 都剥 */
    if (s.size() > 3 && s.compare(0, 1, L"比") == 0) {
        const std::wstring body = s.substr(1);
        static const wchar_t* const HEDGE[] = { L"得多", L"一点", L"一些", L"点儿", L"点", L"些", L"不少", L"多", L"少", NULL };
        size_t mk = std::wstring::npos;
        const char* sop = NULL;
        for (size_t at = body.size(); at-- > 1 && mk == std::wstring::npos;) {
            const wchar_t ch = body[at];
            if (ch != L'大' && ch != L'小') continue;
            std::wstring rest = body.substr(at + 1);
            bool ok = rest.empty();
            for (const wchar_t* const* hp = HEDGE; !ok && *hp; hp++) {
                const size_t n = wcslen(*hp);
                if (rest.size() >= n && _wcsnicmp(rest.c_str(), *hp, n) == 0) { rest = rest.substr(n); ok = true; break; }
            }
            if (!ok && !rest.empty() && rest[0] == L'的') { ok = true; rest.clear(); }
            if (!ok) continue;
            if (!rest.empty() && rest[0] != L'的') continue;     /* 语气词后面只许跟 `的…` */
            mk = at;
            sop = (ch == L'大') ? ">" : "<";
        }
        if (mk != std::wstring::npos) {
            std::wstring left = XjsNlTrim(body.substr(0, mk));
            while (!left.empty() && (left.back() == L'还' || left.back() == L'要')) {   /* `比1G还大` */
                left.pop_back();
                left = XjsNlTrim(left);
            }
            long long v = 0;
            const char* op2 = NULL;
            bool had2 = false;
            if (!left.empty() && XjsNlSizeOne(left, &v, &op2, &had2) && v > 0)
                return XjsNlSizeSingle(c, sop, v, dir);
        }
    }
    /* `上G` / `上兆` = 至少一个 G (口语"上 G")。后面必须**正好是单位**, `上传/上周` 那些不会命中 */
    if (s.size() >= 2 && s[0] == L'上') {
        const std::wstring upRest = XjsNlTrim(s.substr(1));
        /* `上百M` / `上千G` 里的 `上` 是模糊量词 (XjsNlSizeQuant 那档的事), 不是"上 G" ——
           少了这道让位, `上百M` 会被读成 ≥100MB, 丢掉原来的 [100MB,200MB) */
        const wchar_t c0 = upRest.empty() ? 0 : upRest[0];
        const bool quant = c0 == L'百' || c0 == L'千' || c0 == L'万' || c0 == L'亿' ||
                           c0 == L'几' || c0 == L'数' || c0 == L'十';
        if (!quant) {
            const double mult = XjsNlSizeUnit(upRest);
            if (mult > 0) return XjsNlSizeSingle(c, ">=", (long long)mult, dir);
            long long v = 0;
            const char* op2 = NULL;
            bool had2 = false;
            if (XjsNlSizeOne(upRest, &v, &op2, &had2) && !had2 && v > 0)   /* `上1G` */
                return XjsNlSizeSingle(c, ">=", v, dir);
        }
    }

    /* ④ 区间: 先剥"之间/范围内"和约数, 再找分隔 (`大约10M到100M` `10M-100M左右` `10M和100M之间`) */
    {
        std::wstring rs = s;
        static const wchar_t* const RTAIL[] = { L"之间", L"范围内", L"区间", L"范围", NULL };
        for (const wchar_t* const* p = RTAIL; *p; p++) {
            const size_t n = wcslen(*p);
            if (rs.size() > n && _wcsicmp(rs.c_str() + rs.size() - n, *p) == 0) { rs.resize(rs.size() - n); break; }
        }
        XjsNlSizeStripApx(rs);
        size_t sepLen = 0;
        size_t sep = XjsNlRangeSep(rs, &sepLen);
        if (sep == std::wstring::npos) {
            const size_t at = rs.find(L"和");
            if (at != std::wstring::npos && at > 0) { sep = at; sepLen = 1; }
        }
        if (sep == std::wstring::npos) {
            const size_t at = rs.find(L"与");
            if (at != std::wstring::npos && at > 0) { sep = at; sepLen = 1; }
        }
        if (sep != std::wstring::npos) {
            /* 端点单位继承: `1-2G` 的左端 `1` 不是 1 字节, 是 1G —— 右端已经说了单位。
               一侧是纯数字、另一侧尾部真站着单位时, 把单位补给裸数一侧; 两侧都有单位或
               都没有则不动 (时间档的"区间右端承左端"同一条口径, 2026-11-13 审计) */
            std::wstring sL = XjsNlTrimWs(rs.substr(0, sep));
            std::wstring sR = XjsNlTrimWs(rs.substr(sep + sepLen));
            const auto bareSide = [](const std::wstring& x) -> bool {
                bool any = false;
                for (wchar_t ch : x) {
                    if (iswdigit(ch) || ch == L'.') { any = true; continue; }
                    if (iswspace(ch)) continue;
                    return false;                       /* 带算子/单位/别的字 → 不算裸数 */
                }
                return any && iswdigit(x.back());       /* `10.` 这类残尾小数不接管 */
            };
            if (bareSide(sL) != bareSide(sR)) {
                const std::wstring& withU = bareSide(sL) ? sR : sL;
                std::wstring u;
                if (withU.size() >= 2) {   /* 至少 数字+单位 两字才有得继承; 空侧 (分隔符贴边) 不碰 */
                    for (size_t len = withU.size() - 1; len >= 1 && u.empty(); len--) {
                        const std::wstring suf = withU.substr(withU.size() - len);
                        if (XjsNlSizeUnit(suf) > 0) u = suf;
                    }
                }
                if (!u.empty() && bareSide(withU.substr(0, withU.size() - u.size())))
                    (bareSide(sL) ? sL : sR) += u;
            }
            long long a = 0, b = 0;
            /* 一端的端点也可以是"一段" (`几百兆到1G` / `十来个G到二十个G`): 取下界的下缘、
               上界的上缘 —— 与裸 `几百兆` = [100MB,1000MB) 那条口径一致, 不另给数
               (2026-10-23 语料: 原先只有单值端点, 这一族整句红字) */
            const auto edgeOf = [&](const std::wstring& side, bool upper, long long* v,
                                    const char** opOut, bool* hadOut) -> bool {
                *opOut = NULL; *hadOut = false;
                if (XjsNlSizeEndPoint(side, v, opOut, hadOut)) return true;
                /* 端点写成一"段"才取它的缘 (`几百兆` / `十来个G`)。**裸方向词/裸档位词不取**
                   (`从小到大` 的 `大` 不是尺寸段 —— 2026-10-23 实锤: 不加这道闸它变成一条尺寸区间) */
                bool mag = false;
                for (const wchar_t ch : side)
                    if ((ch >= L'0' && ch <= L'9') || ch == L'几' || ch == L'百' || ch == L'千' ||
                        ch == L'万' || ch == L'兆' || ch == L'字' || ch == L'节') { mag = true; break; }
                if (!mag) {
                    std::wstring low = side;
                    for (auto& ch : low) ch = towlower(ch);
                    static const wchar_t* const U[] = { L"kb", L"mb", L"gb", L"tb", L"k", L"m", L"g", L"t", NULL };
                    for (const wchar_t* const* p = U; !mag && *p; p++)
                        if (low.find(*p) != std::wstring::npos) mag = true;
                }
                if (!mag) return false;
                long long lo = 0, hi = 0;
                if (XjsNlSizeTier(side, &lo, &hi) || XjsNlSizeQuant(side, &lo, &hi) ||
                    XjsNlSizeDigitRange(side, &lo, &hi) || XjsNlSizeCnPairBand(side, &lo, &hi)) {
                    *v = upper ? hi - 1 : lo;
                    return true;
                }
                return false;
            };
            const char* opA = NULL;
            const char* opB = NULL;
            bool ha = false, hb = false;
            if (edgeOf(sL, false, &a, &opA, &ha) &&
                edgeOf(sR, true, &b, &opB, &hb)) {
                /* 写反了按区间理解, 算子跟着端点一起换 (与下面 ⑤ 同一条口径) */
                if (a > b) {
                    const long long t = a; a = b; b = t;
                    const char* to = opA; opA = opB; opB = to;
                    const bool th = ha; ha = hb; hb = th;
                }
                /* 端点算子必须消费 (此前算完即丢折成闭区间, 2026-11-05 审计: `大于10M到100M`
                    写明的 `>` 静默变成 `>=`; 同族 ⑤ 在 11-05 已修, 这一支漏了) */
                const bool aS = ha && opA && opA[0] == '>' && !opA[1];
                const bool bS = hb && opB && opB[0] == '<' && !opB[1];
                const std::string w = c + (aS ? " > " : " >= ") + XjsNlSizeText(a) +
                                      " AND " + c + (bS ? " < " : " <= ") + XjsNlSizeText(b);
                if (dir == 1) return std::string();   /* 文件夹 Size 恒 0, 区间恒空 → 红字 (同 Pred 闸) */
                return XjsNlSizeWhere(w, dir);
            }
        }
    }

    /* ⑤ 两边夹: `10M以上100M以下` (也认反向的 以下…以上 / 以内…以上) */
    {
        static const struct { const wchar_t* w; } TAILW[] = {
            { L"及以上" }, { L"及以下" }, { L"以上" }, { L"以下" }, { L"之上" }, { L"之下" },
            { L"往上" }, { L"往下" }, { L"开外" },
            /* 反序那半边的切点词 (`2G以内1G以上`): HALF_QUAL/XjsNlOpTail 早就收 以内/之内/以里,
               这张切点表漏了 —— 注释自称"也认反向", 实际只认 以下…以上 一种 (2026-11-13 审计) */
            { L"以内" }, { L"之内" }, { L"以里" }, { NULL } };
        for (const auto* tw = TAILW; tw->w; tw++) {
            const size_t n = wcslen(tw->w);
            const size_t at = s.find(tw->w);
            if (at == std::wstring::npos || at == 0 || at + n >= s.size()) continue;
            long long a = 0, b = 0;
            const char* opA = NULL;
            const char* opB = NULL;
            bool ha = false, hb = false;
            if (!XjsNlSizeEndPoint(s.substr(0, at + n), &a, &opA, &ha)) continue;
            if (!XjsNlSizeEndPoint(s.substr(at + n), &b, &opB, &hb)) continue;
            /* 左半是上界、右半是下界时对调 (`10M以下100M以上`) —— 算子跟端点走 */
            if (XjsNlSizeIsUpperOp(opA) && XjsNlSizeIsLowerOp(opB)) {
                const long long t = a; a = b; b = t;
                const char* to = opA; opA = opB; opB = to;
            }
            if (a > b) {   /* 写反了按区间理解 (方向算子随数值作废) */
                const long long t = a; a = b; b = t;
                opA = opB = NULL;
            }
            /* 端点算子必须消费 (此前算完即丢折成闭区间, 2026-11-05 自查): `10M以上100M未满`
               的 未满 = 严格 <, 折成 <= 会圈进恰好 100M 的文件; 无算子 (TAILW 切分的
               以上/及以下 本就是 >=/<=) = 含边界, 往上/往下/未满/开外 = 严格 */
            {
                const bool aS = opA && opA[0] == '>' && !opA[1];
                const bool bS = opB && opB[0] == '<' && !opB[1];
                const std::string w = c + (aS ? " > " : " >= ") + XjsNlSizeText(a) +
                                      " AND " + c + (bS ? " < " : " <= ") + XjsNlSizeText(b);
                if (dir == 1) return std::string();   /* 同 ④: 文件夹带尺寸区间恒空 → 红字 */
                return XjsNlSizeWhere(w, dir);
            }
        }
    }

    /* ⑥ 或集: `10M或100M` = 两个精确值 (写了算子就按算子)。
       按同一个连接词**全切** (`500M或1G或2G` = 三项): 原先只切第一刀, 右半还挂着 `或` 就整条
       读不懂 —— 同族的评分档早就按 或 递归拼 (A) OR (B), 尺寸这一支漏了 (2026-11-05 审计) */
    {
        static const wchar_t* const ORW[] = { L"或者", L"或", NULL };
        for (const wchar_t* const* p = ORW; *p; p++) {
            const size_t n = wcslen(*p);
            std::vector<std::wstring> sides;
            for (size_t pos = 0; ; ) {
                const size_t at = s.find(*p, pos);
                if (at == std::wstring::npos) { sides.push_back(XjsNlTrimWs(s.substr(pos))); break; }
                sides.push_back(XjsNlTrimWs(s.substr(pos, at - pos)));
                pos = at + n;
            }
            if (sides.size() < 2) continue;
            std::string w;
            bool ok = true;
            for (const auto& side : sides) {
                long long v = 0;
                const char* op = NULL;
                bool had = false;
                if (side.empty() || !XjsNlSizeEndPoint(side, &v, &op, &had)) { ok = false; break; }
                if (!had) op = "=";
                if (!w.empty()) w += " OR ";
                w += c + " " + op + " " + XjsNlSizeText(v);
            }
            if (!ok) continue;
            if (dir == 1) return std::string();   /* 同 ④: 文件夹带尺寸或集恒空 → 红字 */
            return XjsNlSizeWhere("(" + w + ")", dir);
        }
    }

    if (XjsNlSizeApprox(s, &lo, &hi)) return XjsNlSizePred(c, lo, hi, dir);
    if (XjsNlSizeQuant(s, &lo, &hi)) return XjsNlSizePred(c, lo, hi, dir);
    if (XjsNlSizeDigitRange(s, &lo, &hi)) return XjsNlSizePred(c, lo, hi, dir);
    if (XjsNlSizeCnPairBand(s, &lo, &hi)) return XjsNlSizePred(c, lo, hi, dir);

    long long b = 0;
    const char* op = NULL;
    bool hadOp = false;
    if (!XjsNlSizeOne(s, &b, &op, &hadOp)) return std::string();
    return XjsNlSizeSingle(c, op, b, dir);
}
std::string XjsNlSizeSql(const char* col, const std::wstring& raw) {
    /* 纯函数 (memo 机制见 xjs_nl.h): 尺寸档的切点扫描反复喂同一对 (列, 值) */
    std::string memo;
    if (XjsNlMemoGet("size", col, raw, &memo)) return memo;
    memo = XjsNlSizeSqlMake(col, raw);
    XjsNlMemoPut("size", col, raw, memo);
    return memo;
}

/* ================= 整数列 (层数 / 目录计数) =================
 * 引擎这几列都是**现算的纯整数**, 没有单位、不是字节: Depth / ChildFileCount / ChildDirCount /
 * TreeFileCount / TreeDirCount / TreeItemCount。与 Size 共用"算子 / 中文数字 / 区间"三套基建,
 * 但**不吃尺寸单位** (`3G` 在这一族是读不懂, 不是 3 个)。
 * 两个入口 (契约见 xjs_nl.h):
 *   XjsNlDepthSql    —— 层号 (`Depth`)。裸数字 = **第几层本身** (`第三层` = Depth = 3),
 *                      不是"至少三层" —— `层数` 这个词本身就点明了那一层;
 *   XjsNlDocCountSql —— 目录计数。值首**必须点名哪一列** (`子文件数` / `子目录数` / `子树文件数` /
 *                      `子树目录数` / `条目数`), 说得出列才编; 裸数字 = 至少 (与大小/包含同口径)。
 *                      这五列在文件行恒 0, 谓词恒带 `IsDir = 1` —— 否则 `子文件数=0` 会把全库
 *                      每个文件都算成"空目录"。
 * 注意与 `@包含:` 的分工: `子文件夹超过10个` 走包含 (它按直接子项逐个点, 能挑类型);
 * 这里只接**点了列名**的写法 (`子文件夹数超过10`), 两者互不抢话。 */
static const wchar_t* const XJS_NL_COUNT_UNIT = L"个条项层级位";

/* 归一: 全角折半角 (与尺寸档同一份折叠) + ASCII 折小写 + 去空白 + 剥句尾 */
static std::wstring XjsNlCountNorm(const std::wstring& in) {
    std::wstring t;
    t.reserve(in.size());
    for (wchar_t c : in) {
        c = XjsNlSizeFold(c);
        if (c >= L'A' && c <= L'Z') c += 32;
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') continue;
        t.push_back(c);
    }
    while (!t.empty() && (t.back() == 0x3002 || t.back() == L'!' || t.back() == L',' ||
                          t.back() == L';' || t.back() == L'了')) t.pop_back();
    while (!t.empty() && t.back() == L'的') t.pop_back();
    return t;
}
/* 纯数字段 (阿拉伯 / 中文, 混写也认)。
   **口径分两条**: 带 ASCII 数字的串按十进制 (`10层` = 10、`2到3层`); 纯中文数字连写走
   共享的"连写取大者"入口 (与 大小/评分 同一份口径: `两三层` = 3, 不是 23 —— 2026-11-05 审计
   实锤原先直调 XjsNlCnNum 把 `两三` 折成 23, `子文件数两三个` 跟着变成 23 个)。
   CnNumRun 的两位取大者那一支**不能**吃 ASCII (`10` 会折成 1), 所以先按有无 ASCII 数字分岔 */
static bool XjsNlCountNum(const std::wstring& s, long long* v) {
    if (s.empty()) return false;
    bool ascii = false;
    for (const wchar_t c : s) {
        if (c >= L'0' && c <= L'9') { ascii = true; continue; }
        if (!(iswdigit(c) || XjsNlIsCnNum(c))) return false;
    }
    return ascii ? XjsNlCnNum(s, v) : XjsNlCnNumRun(s, v);
}
/* 一个端点: [尾置算子] [第] [恰好] [前置算子] 数字。回假 = 这段不是数量 */
static bool XjsNlCountOne(std::wstring s, long long* v, const char** op) {
    *op = NULL;
    size_t n = 0;
    if (const char* o = XjsNlOpTail(s, &n)) { s.resize(s.size() - n); *op = o; }
    while (!s.empty() && wcschr(XJS_NL_COUNT_UNIT, s.back())) s.pop_back();
    while (!s.empty() && (s[0] == L'第' || s[0] == L'共')) s.erase(0, 1);
    static const wchar_t* const EXACT[] = { L"恰好", L"正好", L"刚好", L"只有", L"仅有", NULL };
    for (const wchar_t* const* p = EXACT; *p; p++) {
        const size_t len = wcslen(*p);
        if (s.compare(0, len, *p) == 0) { s.erase(0, len); if (!*op) *op = "="; break; }
    }
    /* `子文件数为0` / `子目录数是0`：计数档的系词和大小档的 `为` 同义。
       XjsNlOpAt 只认比较算子，不认系词；不在这里剥，`为0` 会被当成非数字整段失败。 */
    static const wchar_t* const COPS[] = { L"等于", L"为", L"是", L"叫", NULL };
    for (const wchar_t* const* p = COPS; *p; p++) {
        const size_t len = wcslen(*p);
        if (s.size() > len && s.compare(0, len, *p) == 0) {
            s.erase(0, len);
            if (!*op) *op = "=";
            break;
        }
    }
    size_t u = 0;
    if (const char* o = XjsNlOpAt(s, 0, &u)) { s.erase(0, u); *op = o; }
    return XjsNlCountNum(s, v);
}
/* 一段"数量说法" → WHERE 片段。bareExact = 裸数字按"就是这一层"解 (层数), 否则按"至少"解 */
static std::string XjsNlCountWhere(const std::string& col, const std::wstring& body,
                                   bool bareExact, bool onlyDir) {
    std::string w;
    size_t sepLen = 0;
    const size_t sep = XjsNlRangeSep(body, &sepLen);
    if (sep != std::wstring::npos) {
        const char* oa = NULL;
        const char* ob = NULL;
        long long lo = 0, hi = 0;
        if (XjsNlCountOne(XjsNlTrim(body.substr(0, sep)), &lo, &oa) &&
            XjsNlCountOne(XjsNlTrim(body.substr(sep + sepLen)), &hi, &ob)) {
            /* 端点算子必须消费 (此前算完即丢, 静默按闭区间编): `大于5到10层` = 6..10,
               `5到小于10层` = 5..9 */
            if (oa && oa[0] == '>' && !oa[1]) lo++;
            if (ob && ob[0] == '<' && !ob[1]) hi--;
            /* 反序/夹空 = 不成立 → 空串让上层红字 (同包含档/时间档"反序=红字"口径),
               不静默编出 `>=5 AND <=2` 这种恒空条件 */
            if (lo > hi) return std::string();
            w = col + " >= " + std::to_string(lo) + " AND " + col + " <= " + std::to_string(hi);
        }
    }
    if (w.empty()) {
        const char* op = NULL;
        long long a = 0;
        if (!XjsNlCountOne(body, &a, &op)) return std::string();
        if (op) w = col + " " + op + " " + std::to_string(a);
        else w = col + (bareExact ? " = " : " >= ") + std::to_string(a);
    }
    if (onlyDir) w += " AND IsDir = 1";
    return std::string(XJS_NL_SIZE_HEAD) + w;
}
/* 层数档的标签词 (长词在前; `层数` 必须吃在 `层` 之前, 否则剩个 `数` 读不懂) */
static const wchar_t* const XJS_NL_DEPTH_LABELS[] = {
    L"子目录层级", L"子目录深度", L"子目录层数",
    L"目录层级", L"目录深度", L"目录层数",
    L"层数", L"深度", L"层级", NULL
};
static std::string XjsNlDepthMake(const std::wstring& raw) {
    std::wstring v = XjsNlCountNorm(raw);
    for (const wchar_t* const* p = XJS_NL_DEPTH_LABELS; *p; p++) {
        const size_t len = wcslen(*p);
        if (v.size() > len && v.compare(0, len, *p) == 0) { v.erase(0, len); break; }
    }
    if (v.empty()) return std::string();
    return XjsNlCountWhere("Depth", v, true, false);
}
std::string XjsNlDepthSql(const std::wstring& raw) {
    std::string memo;
    if (XjsNlMemoGet("depth", "Depth", raw, &memo)) return memo;
    memo = XjsNlDepthMake(raw);
    XjsNlMemoPut("depth", "Depth", raw, memo);
    return memo;
}
/* 目录计数: 列名 → 引擎列。**长词在前** (`子文件夹数` 必须先于 `文件夹数` 命中) */
static const struct { const wchar_t* w; const char* col; } XJS_NL_COUNT_COLS[] = {
    { L"子树文件夹数", "TreeDirCount" }, { L"子树目录数", "TreeDirCount" },
    { L"子树文件数",   "TreeFileCount" }, { L"子树条目数", "TreeItemCount" },
    { L"递归文件夹数", "TreeDirCount" }, { L"递归目录数", "TreeDirCount" },
    { L"递归文件数",   "TreeFileCount" },
    { L"直接子文件夹数", "ChildDirCount" }, { L"直接子目录数", "ChildDirCount" },
    { L"直接子文件数",   "ChildFileCount" }, { L"直接文件数", "ChildFileCount" },
    { L"子文件夹数", "ChildDirCount" }, { L"子目录数", "ChildDirCount" },
    { L"子文件数",   "ChildFileCount" },
    { L"文件夹数",   "ChildDirCount" }, { L"目录数", "ChildDirCount" }, { L"文件数", "ChildFileCount" },
    /* 条目那一族只认带 `子树/总` 的写法: 引擎只有**整棵子树**的条目数, 没有"这一层有几项"那一列,
       裸 `条目数` 会静默换成整棵子树的口径 (2026-11-04 自查) */
    { L"总条目数",   "TreeItemCount" },
    { NULL, NULL }
};
static std::string XjsNlDocCountMake(const std::wstring& raw) {
    const std::wstring v = XjsNlCountNorm(raw);
    for (const auto* e = XJS_NL_COUNT_COLS; e->w; e++) {
        const size_t len = wcslen(e->w);
        if (len >= v.size() || v.compare(0, len, e->w) != 0) continue;
        std::wstring rest = v.substr(len);
        if (!rest.empty() && rest[0] == L'量') rest.erase(0, 1);   /* `子文件数量大于100` */
        if (rest.empty()) continue;
        std::string w = XjsNlCountWhere(e->col, rest, false, true);
        if (!w.empty()) return w;
    }
    return std::string();
}
std::string XjsNlDocCountSql(const std::wstring& raw) {
    std::string memo;
    if (XjsNlMemoGet("doccnt", "DocCount", raw, &memo)) return memo;
    memo = XjsNlDocCountMake(raw);
    XjsNlMemoPut("doccnt", "DocCount", raw, memo);
    return memo;
}

