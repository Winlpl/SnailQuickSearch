/* batch-rename 一句话本地解析引擎（词表唯一事实源 = §8）。
 * 纯解析：不碰 Windows、不联网；带独立 main 连编即可跑穷举对账。
 * 输出 = 宽字符契约 JSON（与 AI 回包同形，过同一个映射器）。 */
#include "nl_rename.h"
#include <algorithm>
#include <cstdio>

namespace {

/* ============================ 基础 ============================ */

static bool IsSpaceW(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; }

static std::wstring TrimWs(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && IsSpaceW(s[a])) a++;
    while (b > a && IsSpaceW(s[b - 1])) b--;
    return s.substr(a, b - a);
}

static bool StartsW(const std::wstring& s, const std::wstring& p) {
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}
static bool EndsW(const std::wstring& s, const std::wstring& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}
static bool HasW(const std::wstring& s, const std::wstring& p) {
    return s.find(p) != std::wstring::npos;
}
static bool IsAsciiAlnum(wchar_t c) {
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9');
}
static bool IsCjk(wchar_t c) {
    return (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF);
}
static bool IsSepChar(wchar_t c) { return !IsAsciiAlnum(c) && !IsCjk(c); }

struct TokHit { size_t pos = 0; size_t len = 0; bool ok = false; };

/* 最早出现；同位置取最长 */
static bool FindFirstTok(const std::wstring& s, const std::vector<const wchar_t*>& toks,
                         size_t from, TokHit* hit) {
    hit->ok = false;
    for (const wchar_t* t : toks) {
        std::wstring tok(t);
        size_t p = s.find(tok, from);
        if (p == std::wstring::npos) continue;
        if (!hit->ok || p < hit->pos || (p == hit->pos && tok.size() > hit->len)) {
            hit->pos = p; hit->len = tok.size(); hit->ok = true;
        }
    }
    return hit->ok;
}

static std::wstring StripTailParticles(const std::wstring& in) {
    std::wstring s = TrimWs(in);
    bool ch = true;
    while (ch && !s.empty()) {
        ch = false;
        for (const wchar_t* t : { L"就好了", L"就行了", L"就行", L"好了", L"吧", L"了", L"一下", L"谢谢" }) {
            if (EndsW(s, t)) { s = TrimWs(s.substr(0, s.size() - std::wstring(t).size())); ch = true; break; }
        }
    }
    while (!s.empty() && (s.back() == L'。' || s.back() == L'.' || s.back() == L'！' ||
                          s.back() == L'!' || s.back() == L'？' || s.back() == L'?')) {
        s.pop_back();
        s = TrimWs(s);
    }
    return s;
}

static std::wstring ErrFor(const std::wstring& piece, const std::wstring& sample) {
    std::wstring p = TrimWs(piece);
    if (p.empty()) p = L"这句话";
    return L"『" + p + L"』没读懂（可以试试：" + sample + L"）";
}

/* ============================ 归一 ============================ */

static std::wstring Normalize(const std::wstring& in) {
    std::wstring s;
    s.reserve(in.size());
    for (wchar_t c : in) {
        if (c >= 0xFF01 && c <= 0xFF5E) c = (wchar_t)(c - 0xFEE0);
        else if (c == 0x3000) c = L' ';
        s += c;
    }
    return TrimWs(s);
}

/* 句首 请|帮我|麻烦|帮忙（循环剥）；句尾 吧|就行|好了|一下 */
static std::wstring StripPolite(std::wstring s) {
    bool ch = true;
    while (ch && !s.empty()) {
        ch = false;
        for (const wchar_t* t : { L"请帮我", L"帮我", L"请", L"麻烦", L"帮忙" }) {
            std::wstring tok(t);
            if (StartsW(s, tok)) { s = TrimWs(s.substr(tok.size())); ch = true; break; }
        }
    }
    ch = true;
    while (ch && !s.empty()) {
        ch = false;
        for (const wchar_t* t : { L"就好了", L"就行了", L"就行", L"好了", L"吧", L"一下", L"谢谢" }) {
            std::wstring tok(t);
            if (EndsW(s, tok)) { s = TrimWs(s.substr(0, s.size() - tok.size())); ch = true; break; }
        }
    }
    return s;
}

/* ============================ 引号 ============================ */

static bool IsQuoteOpen(wchar_t c, wchar_t* close) {
    switch (c) {
    case L'「': *close = L'」'; return true;
    case L'『': *close = L'』'; return true;
    case L'“': *close = L'”'; return true;
    case L'‘': *close = L'’'; return true;
    case L'"': *close = L'"'; return true;
    case L'\'': *close = L'\''; return true;
    default: return false;
    }
}

/* 所有非嵌套引号对（第一对起，逐个向后）；未闭合时不收录该对 */
static void ExtractQuotes(const std::wstring& s, std::vector<std::pair<size_t, size_t>>* out) {
    out->clear();
    size_t i = 0;
    while (i < s.size()) {
        wchar_t close;
        if (IsQuoteOpen(s[i], &close)) {
            size_t j = i + 1;
            while (j < s.size() && s[j] != close) j++;
            if (j >= s.size()) return;
            out->push_back(std::make_pair(i, j));
            i = j + 1;
        } else {
            i++;
        }
    }
}

static bool HasUnclosedQuote(const std::wstring& s) {
    size_t i = 0;
    while (i < s.size()) {
        wchar_t close;
        if (IsQuoteOpen(s[i], &close)) {
            size_t j = i + 1;
            while (j < s.size() && s[j] != close) j++;
            if (j >= s.size()) return true;
            i = j + 1;
        } else {
            i++;
        }
    }
    return false;
}

/* ============================ 切段 ============================ */

static void SplitSegments(const std::wstring& s, std::vector<std::wstring>* out) {
    out->clear();
    std::wstring cur;
    size_t i = 0;
    while (i < s.size()) {
        wchar_t close;
        if (IsQuoteOpen(s[i], &close)) {
            size_t j = i + 1;
            while (j < s.size() && s[j] != close) j++;
            if (j < s.size()) { cur.append(s, i, j - i + 1); i = j + 1; continue; }
        }
        bool split = false; size_t take = 1;
        if (s.size() >= i + 2) {
            std::wstring two = s.substr(i, 2);
            if (two == L"然后" || two == L"接着" || two == L"并且") { split = true; take = 2; }
        }
        if (!split && (s[i] == L'，' || s[i] == L',' || s[i] == L'；' || s[i] == L';')) split = true;
        if (!split && (s[i] == L'再' || s[i] == L'且')) split = true;
        if (split) { out->push_back(cur); cur.clear(); i += take; }
        else { cur += s[i]; i++; }
    }
    out->push_back(cur);

    std::vector<std::wstring> fin;
    for (auto& seg0 : *out) {
        std::wstring seg = TrimWs(seg0);
        if (seg.empty()) continue;
        if (StartsW(seg, L"先")) seg = TrimWs(seg.substr(1));   /* 段首「先」只作顺序标记 */
        seg = StripTailParticles(seg);
        if (seg.empty()) continue;
        /* 「格式 …」小段并回上一段：它是日期那一格的修饰，不是独立动作 */
        if (StartsW(seg, L"格式") && !fin.empty()) { fin.back() += L"，" + seg; continue; }
        fin.push_back(seg);
    }
    *out = fin;
}

/* ============================ 中文数字 ============================ */

static bool IsCnDigit(wchar_t c) {
    return c == L'零' || c == L'〇' || c == L'一' || c == L'二' || c == L'两' || c == L'三' ||
           c == L'四' || c == L'五' || c == L'六' || c == L'七' || c == L'八' || c == L'九';
}
static int CnVal(wchar_t c) {
    switch (c) {
    case L'一': return 1;
    case L'二': case L'两': return 2;
    case L'三': return 3;
    case L'四': return 4;
    case L'五': return 5;
    case L'六': return 6;
    case L'七': return 7;
    case L'八': return 8;
    case L'九': return 9;
    default: return 0;
    }
}

struct NumTok { bool ok = false; size_t start = 0; size_t end = 0; int val = 0; int padLen = 0; bool leadingZero = false; };

static NumTok ParseNumAt(const std::wstring& s, size_t i) {
    NumTok t;
    if (i >= s.size()) return t;
    if (s[i] >= L'0' && s[i] <= L'9') {
        size_t j = i;
        while (j < s.size() && s[j] >= L'0' && s[j] <= L'9') j++;
        int v = 0;
        for (size_t k = i; k < j; k++) v = v * 10 + (s[k] - L'0');
        t.ok = true; t.start = i; t.end = j; t.val = v; t.padLen = (int)(j - i);
        t.leadingZero = (j - i) > 1 && s[i] == L'0';
        return t;
    }
    if (s[i] == L'十') {
        t.ok = true; t.start = i; t.val = 10;
        size_t j = i + 1;
        if (j < s.size() && IsCnDigit(s[j]) && CnVal(s[j]) > 0) { t.val += CnVal(s[j]); j++; }
        t.end = j;
        return t;
    }
    if (IsCnDigit(s[i])) {
        int v = CnVal(s[i]);
        size_t j = i + 1;
        if (j < s.size() && s[j] == L'十') {
            v = (v == 0 ? 1 : v) * 10;
            j++;
            if (j < s.size() && IsCnDigit(s[j]) && CnVal(s[j]) > 0) { v += CnVal(s[j]); j++; }
        }
        while (j < s.size() && (s[j] == L'零' || s[j] == L'〇')) j++;
        t.ok = true; t.start = i; t.end = j; t.val = v;
        return t;
    }
    return t;
}

static void CollectNums(const std::wstring& s, std::vector<NumTok>* out) {
    out->clear();
    size_t i = 0;
    while (i < s.size()) {
        if ((s[i] >= L'0' && s[i] <= L'9') || s[i] == L'十' || IsCnDigit(s[i])) {
            NumTok t = ParseNumAt(s, i);
            if (t.ok) { out->push_back(t); i = t.end; continue; }
        }
        i++;
    }
}

static bool NumNearBefore(const std::vector<NumTok>& nums, size_t pos, size_t gapMax, NumTok* out) {
    bool found = false;
    for (auto& t : nums) {
        if (t.end <= pos && pos - t.end <= gapMax) {
            if (!found || t.end > out->end) { *out = t; found = true; }
        }
    }
    return found;
}
static bool NumNearAfter(const std::vector<NumTok>& nums, size_t pos, size_t gapMax, NumTok* out) {
    bool found = false;
    for (auto& t : nums) {
        if (t.start >= pos && t.start - pos <= gapMax) {
            if (!found || t.start < out->start) { *out = t; found = true; }
        }
    }
    return found;
}

/* ============================ 规则模型 ============================ */

static const wchar_t* kVerbsDel[] = { L"删掉", L"去掉", L"移除", L"清除", L"删除", L"去除", L"过滤掉" };

struct NlRule {
    std::wstring type;
    std::wstring find, repl, scope = L"文件名";
    bool regex = false, cs = false;
    std::wstring pos; int start = 1, step = 1, pad = 1; std::wstring sep = L"_"; bool perDir = false;
    std::wstring dateSrc, dateFmt, datePos; std::wstring dateSep = L"_";
    std::wstring style;
    std::wstring mode; int n = 0, m = 0;
    std::wstring prefix, suffix;
    std::wstring newExt;
    std::wstring swapSep, swapMid;
};

/* ---- JSON（宽字符；转义按 UTF-8 语义在消费端解码前保持原字节形态） ---- */

static std::wstring JEscW(const std::wstring& s) {
    std::wstring o;
    o.reserve(s.size() + 8);
    for (wchar_t c : s) {
        if (c == L'"' || c == L'\\') { o += L'\\'; o += c; }
        else if (c < 0x20) {
            wchar_t b[8];
            swprintf(b, 8, L"\\u%04x", (unsigned int)c);
            o += b;
        } else o += c;
    }
    return o;
}

static std::wstring JW(const wchar_t* k, const std::wstring& v) {
    return L"\"" + std::wstring(k) + L"\":\"" + JEscW(v) + L"\"";
}
static std::wstring JWN(const wchar_t* k, int v) {
    return L"\"" + std::wstring(k) + L"\":" + std::to_wstring(v);
}

static std::wstring RuleJson(const NlRule& r) {
    std::wstring j = L"{\"类型\":\"" + JEscW(r.type) + L"\"";
    if (r.type == L"查找替换") {
        j += L"," + JW(L"查找", r.find);
        j += L"," + JW(L"替换为", r.repl);
        if (r.regex) j += L",\"正则\":true";
        if (r.cs) j += L",\"敏感\":true";
        if (r.scope != L"文件名") j += L"," + JW(L"范围", r.scope);
    } else if (r.type == L"加序号") {
        j += L"," + JW(L"位置", r.pos);
        j += L"," + JWN(L"起始", r.start);
        if (r.step != 1) j += L"," + JWN(L"步长", r.step);
        j += L"," + JWN(L"补零", r.pad);
        if (r.sep != L"_") j += L"," + JW(L"分隔符", r.sep);
        if (r.perDir) j += L",\"每目录\":true";
    } else if (r.type == L"插入日期") {
        j += L"," + JW(L"来源", r.dateSrc);
        j += L"," + JW(L"格式", r.dateFmt);
        j += L"," + JW(L"位置", r.datePos);
        j += L"," + JW(L"分隔符", r.dateSep);
    } else if (r.type == L"大小写") {
        j += L"," + JW(L"风格", r.style);
    } else if (r.type == L"删除字符") {
        j += L"," + JW(L"方式", r.mode);
        j += L"," + JWN(L"N", r.n);
        if (r.mode == L"从第N起删M") j += L"," + JWN(L"M", r.m);
    } else if (r.type == L"前后缀") {
        if (!r.prefix.empty()) j += L"," + JW(L"前缀", r.prefix);
        if (!r.suffix.empty()) j += L"," + JW(L"后缀", r.suffix);
    } else if (r.type == L"替换扩展名") {
        j += L"," + JW(L"新扩展名", r.newExt);
    } else if (r.type == L"交换两侧") {
        j += L"," + JW(L"分隔符", r.swapSep);
        j += L"," + JW(L"中间文字", r.swapMid);
    } else if (r.type == L"截取保留") {
        j += L"," + JW(L"方式", r.mode);
        j += L"," + JWN(L"N", r.n);
        if (r.mode == L"从第N起M个") j += L"," + JWN(L"M", r.m);
    } else if (r.type == L"插入文件夹名") {
        j += L"," + JW(L"位置", r.pos);
        j += L"," + JW(L"分隔符", r.sep);
    }
    j += L"}";
    return j;
}

/* ============================ 样本依据 ============================ */

static bool SampleDelim(const std::wstring& x, const std::vector<std::wstring>& samples, wchar_t* delim) {
    if (x.empty() || samples.empty()) return false;
    std::vector<std::pair<wchar_t, int>> votes;
    for (auto& sm : samples) {
        size_t p = sm.find(x);
        if (p == std::wstring::npos || p == 0) continue;
        wchar_t c = sm[p - 1];
        if (!IsSepChar(c)) continue;
        bool merged = false;
        for (auto& v : votes) if (v.first == c) { v.second++; merged = true; break; }
        if (!merged) votes.push_back(std::make_pair(c, 1));
    }
    for (auto& v : votes) {
        if (v.second * 2 >= (int)samples.size() && v.second >= 1) { *delim = v.first; return true; }
    }
    return false;
}

static bool SampleExt(const std::wstring& a, const std::vector<std::wstring>& samples) {
    if (a.empty() || samples.empty()) return false;
    if (a.find(L' ') != std::wstring::npos) return false;
    int hit = 0;
    for (auto& sm : samples) if (EndsW(sm, L"." + a)) hit++;
    return hit * 2 >= (int)samples.size() && hit >= 1;
}

static bool FindSepIn(const std::wstring& q, std::wstring* sep, std::wstring* a, std::wstring* b) {
    for (size_t i = 0; i < q.size(); i++) {
        if (!IsSepChar(q[i])) continue;
        size_t j = i;
        while (j < q.size() && IsSepChar(q[j])) j++;
        std::wstring run = q.substr(i, j - i);
        bool hasVisible = false;
        for (wchar_t c : run) if (!IsSpaceW(c)) hasVisible = true;
        if (hasVisible && i > 0 && j < q.size()) {
            *sep = run; *a = q.substr(0, i); *b = q.substr(j);
            return true;
        }
        i = j;
    }
    return false;
}

/* ============================ 日期格式猜法 ============================ */

static std::wstring GuessFmt(const std::wstring& f) {
    std::wstring out;
    int seq = 0;   /* 无单位时按 月/日/时/分/秒 顺序套 */
    size_t i = 0;
    while (i < f.size()) {
        if (f[i] >= L'0' && f[i] <= L'9') {
            size_t j = i;
            while (j < f.size() && f[j] >= L'0' && f[j] <= L'9') j++;
            int len = (int)(j - i);
            if (len == 4 || len == 8) {
                out += (len == 4 ? L"yyyy" : L"yyyyMMdd");
            } else if (len == 2 || len == 1) {
                wchar_t nx = (j < f.size() ? f[j] : 0);
                std::wstring tok;
                bool unit = false;
                if (nx == L'月') { tok = (len == 2 ? L"MM" : L"M"); unit = true; }
                else if (nx == L'日' || nx == L'号') { tok = (len == 2 ? L"dd" : L"d"); unit = true; }
                else if (nx == L'时' || nx == L'点') { tok = (len == 2 ? L"HH" : L"H"); unit = true; }
                else if (nx == L'分') { tok = (len == 2 ? L"mm" : L"m"); unit = true; }
                else if (nx == L'秒') { tok = (len == 2 ? L"ss" : L"s"); unit = true; }
                if (!unit) {
                    static const wchar_t* kSeq2[] = { L"MM", L"dd", L"HH", L"mm", L"ss" };
                    static const wchar_t* kSeq1[] = { L"M", L"d", L"H", L"m", L"s" };
                    int k = (seq > 4 ? 4 : seq);
                    tok = (len == 2 ? kSeq2[k] : kSeq1[k]);
                    seq = k + 1;
                }
                out += tok;
            } else {
                out.append(f, i, len);
            }
            i = j;
            continue;
        }
        out += f[i];
        i++;
    }
    return out;
}

/* ============================ 匹配工具 ============================ */

struct Ctx { const std::vector<std::wstring>* samples; };

static bool AnyVerb(const std::wstring& s, const wchar_t* const* verbs, size_t n, size_t* pos, size_t* len) {
    bool found = false;
    for (size_t i = 0; i < n; i++) {
        std::wstring v(verbs[i]);
        size_t p = s.find(v);
        if (p == std::wstring::npos) continue;
        if (!found || p < *pos) { *pos = p; *len = v.size(); found = true; }
    }
    return found;
}

static bool LastVerb(const std::wstring& s, const wchar_t* const* verbs, size_t n, size_t* pos, size_t* len) {
    bool found = false;
    for (size_t i = 0; i < n; i++) {
        std::wstring v(verbs[i]);
        size_t p = s.rfind(v);
        if (p == std::wstring::npos) continue;
        if (!found || p > *pos) { *pos = p; *len = v.size(); found = true; }
    }
    return found;
}

static std::wstring CleanValue(std::wstring v) {
    v = TrimWs(v);
    bool ch = true;
    while (ch && !v.empty()) {
        ch = false;
        for (const wchar_t* t : { L"所有的", L"全部的", L"所有", L"全部", L"都", L"文件名里的", L"名字里的",
                                  L"文件名中的", L"名字中的", L"里的", L"中的", L"的" }) {
            std::wstring tok(t);
            if (StartsW(v, tok)) { v = TrimWs(v.substr(tok.size())); ch = true; break; }
        }
    }
    ch = true;
    while (ch && !v.empty()) {
        ch = false;
        for (const wchar_t* t : { L"都", L"全部", L"所有" }) {
            std::wstring tok(t);
            if (EndsW(v, tok)) { v = TrimWs(v.substr(0, v.size() - tok.size())); ch = true; break; }
        }
    }
    return StripTailParticles(v);
}

static std::wstring TakeValue(const std::wstring& s) {
    if (!s.empty()) {
        std::vector<std::pair<size_t, size_t>> qs;
        ExtractQuotes(s, &qs);
        if (!qs.empty()) return s.substr(qs[0].first + 1, qs[0].second - qs[0].first - 1);
    }
    return CleanValue(s);
}

/* ============================ T1 各族 ============================ */

enum TR { TR_NO, TR_YES, TR_FAIL };

/* 6 删除字符（"第 N 个起"未给 M → 截取保留 前 N−1 + 假设） */
static TR TryDelChars(const std::wstring& seg, std::vector<NlRule>* rules,
                      std::vector<std::wstring>* as, std::wstring* err) {
    size_t vp, vl;
    bool hasVerb = AnyVerb(seg, kVerbsDel, sizeof(kVerbsDel) / sizeof(kVerbsDel[0]), &vp, &vl);
    std::wstring rest;
    if (hasVerb && vp > 3) {
        /* 动词后置的包裹形「把/将 + X + 删除动词」: X 以「第 N 个起」开头才解包 (= 删除字符句),
           其余 (把 -副本 删掉) 原样交还字面量族。剥头部把/将 + 尾部动词后**走下面与动词前置形
           同一套解析与红字文案** —— 不解包就会产出"删『第2个起的3个』"这种合法但意思错的规则 */
        if (!(StartsW(seg, L"把") || StartsW(seg, L"将"))) return TR_NO;
        if (vp + vl != seg.size()) return TR_NO;                  /* 动词必须真在尾部 */
        const std::wstring body = TrimWs(seg.substr(1, vp - 1));
        if (!StartsW(body, L"第")) return TR_NO;
        rest = body;
    } else {
        rest = hasVerb ? seg.substr(vp + vl) : seg;
    }
    if (!hasVerb) {
        /* 无动词也认「[从]第 N 个起删」 */
        std::wstring head = TrimWs(rest);
        if (StartsW(head, L"从")) head = TrimWs(head.substr(1));
        if (!StartsW(head, L"第")) return TR_NO;
        rest = head;
    }
    {
        size_t p = rest.find(L"第");
        if (p != std::wstring::npos && p <= 2) {
            std::vector<NumTok> nums; CollectNums(rest, &nums);
            NumTok ntk;
            if (!NumNearAfter(nums, p + 1, 2, &ntk)) return TR_NO;
            size_t after = ntk.end;
            while (after < rest.size() && IsSpaceW(rest[after])) after++;
            if (after >= rest.size() || rest[after] != L'个') return TR_NO;
            after++;
            while (after < rest.size() && IsSpaceW(rest[after])) after++;
            bool hasQi = (after < rest.size() &&
                          (rest.compare(after, 1, L"起") == 0 || rest.compare(after, 2, L"开始") == 0));
            if (!hasQi) return TR_NO;
            after += (rest.compare(after, 2, L"开始") == 0 ? 2 : 1);
            while (after < rest.size() && IsSpaceW(rest[after])) after++;
            /* "起删 M 个" 与 "起的 M 个" 同义 (ErrFor 例句就是后者): 起与数字之间的"的/删"一并吃掉 */
            if (after < rest.size() && (rest[after] == L'删' || rest[after] == L'的')) after++;
            while (after < rest.size() && IsSpaceW(rest[after])) after++;
            NumTok mtk;
            bool hasM = (after < rest.size()) && ((mtk = ParseNumAt(rest, after)).ok);
            if (hasM) {
                if (ntk.val < 1 || mtk.val < 1) { *err = ErrFor(seg, L"从第 2 个起删 3 个"); return TR_FAIL; }
                NlRule r; r.type = L"删除字符"; r.mode = L"从第N起删M"; r.n = ntk.val; r.m = mtk.val;
                rules->push_back(r); return TR_YES;
            }
            if (ntk.val < 2) { *err = ErrFor(seg, L"从第 2 个起的 3 个"); return TR_FAIL; }
            NlRule r; r.type = L"截取保留"; r.mode = L"前N"; r.n = ntk.val - 1;
            rules->push_back(r);
            as->push_back(L"从第 " + std::to_wstring(ntk.val) + L" 个起删到尾，改按只保留前 " +
                          std::to_wstring(ntk.val - 1) + L" 个");
            return TR_YES;
        }
    }
    TokHit h;
    if (!FindFirstTok(rest, { L"最前面", L"开头", L"前面", L"前", L"最后面", L"末尾", L"后面", L"结尾", L"后" }, 0, &h))
        return TR_NO;   /* 没有位置词：交给字面量族 */
    std::wstring tok = rest.substr(h.pos, h.len);
    bool head = (tok == L"前" || tok == L"前面" || tok == L"最前面" || tok == L"开头");
    size_t q = h.pos + h.len;
    while (q < rest.size() && IsSpaceW(rest[q])) q++;
    if (q < rest.size() && rest[q] == L'的') q++;
    while (q < rest.size() && IsSpaceW(rest[q])) q++;
    NumTok ntk = ParseNumAt(rest, q);
    if (!ntk.ok) return TR_NO;
    if (ntk.val < 1) { *err = ErrFor(seg, L"删掉前 3 个字符"); return TR_FAIL; }
    NlRule r; r.type = L"删除字符"; r.mode = head ? L"前N" : L"后N"; r.n = ntk.val;
    rules->push_back(r);
    return TR_YES;
}

/* 7 截取保留 */
static TR TryKeepChars(const std::wstring& seg, std::vector<NlRule>* rules, std::wstring* err) {
    TokHit lead;
    if (!FindFirstTok(seg, { L"只保留", L"只留" }, 0, &lead)) return TR_NO;
    std::wstring rest = seg.substr(lead.pos + lead.len);
    size_t p = rest.find(L"第");
    if (p != std::wstring::npos && p <= 2) {
        std::vector<NumTok> nums; CollectNums(rest, &nums);
        NumTok ntk;
        if (!NumNearAfter(nums, p + 1, 2, &ntk)) return TR_NO;
        size_t after = ntk.end;
        while (after < rest.size() && IsSpaceW(rest[after])) after++;
        if (after >= rest.size() || rest[after] != L'个') return TR_NO;
        after++;
        while (after < rest.size() && IsSpaceW(rest[after])) after++;
        if (after < rest.size() && rest[after] == L'的') after++;
        while (after < rest.size() && IsSpaceW(rest[after])) after++;
        NumTok mtk = ParseNumAt(rest, after);
        if (!mtk.ok) {
            after = ntk.end;
            while (after < rest.size() && IsSpaceW(rest[after])) after++;
            if (after < rest.size() && rest[after] == L'个') after++;
            while (after < rest.size() && IsSpaceW(rest[after])) after++;
            after += (rest.compare(after, 2, L"开始") == 0 ? 2 : 1);   /* 第 N 个 起 */
            while (after < rest.size() && IsSpaceW(rest[after])) after++;
            if (after < rest.size() && rest[after] == L'的') after++;
            while (after < rest.size() && IsSpaceW(rest[after])) after++;
            mtk = ParseNumAt(rest, after);
        }
        if (!mtk.ok) return TR_NO;
        if (ntk.val < 1 || mtk.val < 1) { *err = ErrFor(seg, L"只保留第 2 个起的 3 个"); return TR_FAIL; }
        NlRule r; r.type = L"截取保留"; r.mode = L"从第N起M个"; r.n = ntk.val; r.m = mtk.val;
        rules->push_back(r); return TR_YES;
    }
    TokHit h;
    if (!FindFirstTok(rest, { L"最前面", L"开头", L"前面", L"前", L"最后面", L"末尾", L"后面", L"结尾", L"后" }, 0, &h)) {
        *err = ErrFor(seg, L"只保留前 10 个字符"); return TR_FAIL;
    }
    std::wstring tok = rest.substr(h.pos, h.len);
    bool head = (tok == L"前" || tok == L"前面" || tok == L"最前面" || tok == L"开头");
    size_t q = h.pos + h.len;
    while (q < rest.size() && IsSpaceW(rest[q])) q++;
    if (q < rest.size() && rest[q] == L'的') q++;
    while (q < rest.size() && IsSpaceW(rest[q])) q++;
    NumTok ntk = ParseNumAt(rest, q);
    if (!ntk.ok) { *err = ErrFor(seg, L"只保留前 10 个字符"); return TR_FAIL; }
    if (ntk.val < 1) { *err = ErrFor(seg, L"只保留前 10 个字符"); return TR_FAIL; }
    NlRule r; r.type = L"截取保留"; r.mode = head ? L"前N" : L"后N"; r.n = ntk.val;
    rules->push_back(r);
    return TR_YES;
}

/* 8 交换两侧 */
static TR TrySwap(const std::wstring& seg, std::vector<NlRule>* rules, std::wstring* err) {
    std::vector<std::pair<size_t, size_t>> qs;
    ExtractQuotes(seg, &qs);
    if (qs.size() >= 2) {
        std::wstring mid = seg.substr(qs[0].second + 1, qs[1].first - qs[0].second - 1);
        bool verb = HasW(mid, L"换成") || HasW(mid, L"替换为") || HasW(mid, L"替换成") ||
                    HasW(mid, L"改成") || HasW(mid, L"改为") || HasW(mid, L"换作");
        if (verb) {
            std::wstring q1 = seg.substr(qs[0].first + 1, qs[0].second - qs[0].first - 1);
            std::wstring q2 = seg.substr(qs[1].first + 1, qs[1].second - qs[1].first - 1);
            std::wstring sep, a, b;
            if (FindSepIn(q1, &sep, &a, &b) && q2 == b + sep + a) {
                NlRule r; r.type = L"交换两侧"; r.swapSep = sep; r.swapMid = sep;
                rules->push_back(r); return TR_YES;
            }
            return TR_NO;   /* 不是"把 A x B 换成 B x A" → 交给替换族 */
        }
    }
    TokHit h;
    if (!FindFirstTok(seg, { L"两侧", L"两边" }, 0, &h)) return TR_NO;
    bool act = HasW(seg, L"交换") || HasW(seg, L"对调") || HasW(seg, L"换过来") || HasW(seg, L"换位置");
    if (!act) return TR_NO;
    std::wstring pre = TrimWs(seg.substr(0, h.pos));
    if (StartsW(pre, L"把")) pre = TrimWs(pre.substr(1));
    else if (StartsW(pre, L"将")) pre = TrimWs(pre.substr(1));
    for (const wchar_t* t : { L"分隔符是", L"分隔符", L"用" }) {
        std::wstring tok(t);
        if (StartsW(pre, tok)) { pre = TrimWs(pre.substr(tok.size())); break; }
    }
    std::wstring sep = TakeValue(pre);
    if (sep.empty()) { *err = ErrFor(seg, L"把「-」两边交换"); return TR_FAIL; }
    NlRule r; r.type = L"交换两侧"; r.swapSep = sep; r.swapMid = sep;
    rules->push_back(r); return TR_YES;
}

/* 5 替换扩展名 */
static TR TryExt(const std::wstring& seg, std::vector<NlRule>* rules, std::wstring* err) {
    size_t p = seg.find(L"扩展名");
    if (p == std::wstring::npos) return TR_NO;
    if (HasW(seg, L"小写") || HasW(seg, L"大写")) return TR_NO;
    std::wstring rest = seg.substr(p + 3);
    TokHit vh;
    if (!FindFirstTok(rest, { L"替换为", L"替换成", L"改成", L"换成", L"改为" }, 0, &vh)) return TR_NO;
    std::wstring val = TakeValue(rest.substr(vh.pos + vh.len));
    while (!val.empty() && val[0] == L'.') val = val.substr(1);
    if (val.empty()) { *err = ErrFor(seg, L"扩展名改成 jpg"); return TR_FAIL; }
    NlRule r; r.type = L"替换扩展名"; r.newExt = val;
    rules->push_back(r); return TR_YES;
}

/* 2 替换 */
static TR TryReplace(const std::wstring& seg, const Ctx& ctx, std::vector<NlRule>* rules,
                     std::vector<std::wstring>* as, std::wstring* err) {
    TokHit vh;
    if (!FindFirstTok(seg, { L"替换为", L"替换成", L"换成", L"改成", L"改为", L"换作" }, 0, &vh)) return TR_NO;
    std::wstring a = seg.substr(0, vh.pos);
    std::wstring b = seg.substr(vh.pos + vh.len);
    bool hadBa = false;
    if (StartsW(a, L"把")) { a = a.substr(1); hadBa = true; }
    else if (StartsW(a, L"将")) { a = a.substr(1); hadBa = true; }
    a = TrimWs(a);
    for (const wchar_t* t : { L"文件名里的", L"文件名中的", L"名字里的", L"名字中的" }) {
        std::wstring tok(t);
        if (StartsW(a, tok)) { a = TrimWs(a.substr(tok.size())); break; }
    }
    bool aQuoted = false;
    {
        std::vector<std::pair<size_t, size_t>> qs;
        ExtractQuotes(a, &qs);
        if (!qs.empty() && qs[0].first == 0) { a = a.substr(1, qs[0].second - qs[0].first - 1); aQuoted = true; }
    }
    if (!aQuoted) a = CleanValue(a);
    std::wstring bb = TakeValue(b);
    if (a.empty()) {
        if (hadBa) { *err = ErrFor(seg, L"把 副本 换成 备份"); return TR_FAIL; }
        return TR_NO;   /* "改成小写" 没有 A，属于大小写族 */
    }
    if (a == L"统一" || a == L"全部" || a == L"都" || a == L"文件名" || a == L"名字" || a == L"文件" ||
        a == L"大小写" || a == L"扩展名") return TR_NO;
    if (bb == L"大写" || bb == L"小写" || bb == L"词首大写" || bb == L"首字母大写") return TR_NO;
    if (!bb.empty() && SampleExt(a, *ctx.samples)) {
        while (!bb.empty() && bb[0] == L'.') bb = bb.substr(1);
        if (!bb.empty()) {
            NlRule r; r.type = L"替换扩展名"; r.newExt = bb;
            rules->push_back(r);
            as->push_back(L"把 " + a + L" 当作扩展名处理");
            return TR_YES;
        }
    }
    NlRule r; r.type = L"查找替换"; r.find = a; r.repl = bb;
    rules->push_back(r); return TR_YES;
}

/* 1 删除字面量（样本定界条） */
static TR TryDeleteLiteral(const std::wstring& seg, const Ctx& ctx, std::vector<NlRule>* rules,
                           std::vector<std::wstring>* as, std::wstring* err) {
    size_t vp, vl;
    if (!LastVerb(seg, kVerbsDel, sizeof(kVerbsDel) / sizeof(kVerbsDel[0]), &vp, &vl)) return TR_NO;
    std::wstring value = (vp <= 3) ? seg.substr(vp + vl) : seg.substr(0, vp);
    std::wstring val = TrimWs(value);
    if (StartsW(val, L"把")) val = val.substr(1);
    else if (StartsW(val, L"将")) val = val.substr(1);
    bool quoted = false;
    {
        std::vector<std::pair<size_t, size_t>> qs;
        ExtractQuotes(val, &qs);
        if (!qs.empty()) { val = val.substr(qs[0].first + 1, qs[0].second - qs[0].first - 1); quoted = true; }
    }
    if (!quoted) {
        val = CleanValue(val);
        for (const wchar_t* t : { L"文件名里的", L"文件名中的", L"名字里的", L"名字中的" }) {
            std::wstring tok(t);
            if (StartsW(val, tok)) { val = TrimWs(val.substr(tok.size())); break; }
        }
    }
    if (val.empty()) { *err = ErrFor(seg, L"把 -副本 删掉"); return TR_FAIL; }
    std::wstring find = val;
    if (!quoted) {
        wchar_t d = 0;
        if (SampleDelim(val, *ctx.samples, &d)) {
            find = std::wstring(1, d) + val;
            as->push_back(L"已把『" + find + L"』连同定界符一起删");
        }
    }
    NlRule r; r.type = L"查找替换"; r.find = find; r.repl = L"";
    rules->push_back(r);
    return TR_YES;
}

/* 3 前后缀 */
static TR TryAffix(const std::wstring& seg, std::vector<NlRule>* rules, std::wstring* err) {
    TokHit vh;
    if (!FindFirstTok(seg, { L"加上", L"加" }, 0, &vh)) return TR_NO;
    std::wstring rest = seg.substr(vh.pos + vh.len);
    std::wstring pre = seg.substr(0, vh.pos);
    TokHit ph;
    bool hasPos = FindFirstTok(pre, { L"最前面", L"开头", L"前面", L"文件名前面", L"文件名前",
                                      L"最后面", L"末尾", L"后面", L"结尾", L"文件名后面" }, 0, &ph);
    std::wstring val = TakeValue(rest);
    if (val.empty()) return TR_NO;
    if (HasW(val, L"文件夹名") || HasW(val, L"目录名") || HasW(val, L"文件夹的名字")) return TR_NO;   /* 交给插入文件夹名族 */
    if (hasPos) {
        std::wstring tok = pre.substr(ph.pos, ph.len);
        bool head = (tok == L"开头" || tok == L"最前面" || tok == L"前面" || tok == L"文件名前面" || tok == L"文件名前");
        NlRule r; r.type = L"前后缀";
        if (head) r.prefix = val; else r.suffix = val;
        rules->push_back(r); return TR_YES;
    }
    /* 加前缀 / 加后缀 X */
    size_t q = seg.find(L"前缀");
    bool isPre = true;
    if (q == std::wstring::npos) { q = seg.find(L"后缀"); isPre = false; }
    if (q == std::wstring::npos) return TR_NO;
    std::wstring v = TakeValue(seg.substr(q + 2));
    if (v.empty()) { *err = ErrFor(seg, L"加后缀 -备份"); return TR_FAIL; }
    NlRule r; r.type = L"前后缀";
    if (isPre) r.prefix = v; else r.suffix = v;
    rules->push_back(r); return TR_YES;
}

/* 10 插入日期 */
static TR TryDate(const std::wstring& seg, std::vector<NlRule>* rules,
                  std::vector<std::wstring>* as, std::wstring* err) {
    (void)err;   /* 日期族只做成功路径；不认的形态返回 NO 交给后续 */
    TokHit sh;
    if (!FindFirstTok(seg, { L"今天的日期", L"修改日期", L"修改时间", L"创建日期", L"创建时间",
                             L"拍摄日期", L"照片日期", L"今天", L"日期" }, 0, &sh)) return TR_NO;
    if (!HasW(seg, L"加")) return TR_NO;
    std::wstring srcTok = seg.substr(sh.pos, sh.len);
    std::wstring src = L"修改时间";
    if (srcTok == L"今天的日期" || srcTok == L"今天") src = L"今天";
    else if (srcTok == L"创建日期" || srcTok == L"创建时间") src = L"创建时间";

    TokHit ph;
    bool hasPos = FindFirstTok(seg.substr(0, sh.pos), { L"最前面", L"开头", L"前面", L"文件名前面", L"文件名前",
                                                        L"最后面", L"末尾", L"后面", L"结尾", L"文件名末尾" }, 0, &ph);
    std::wstring pos = L"开头";
    if (hasPos) {
        std::wstring tok = seg.substr(ph.pos, ph.len);
        pos = (tok == L"开头" || tok == L"最前面" || tok == L"前面" || tok == L"文件名前面" || tok == L"文件名前")
                  ? L"开头" : L"末尾";
    }

    std::wstring fmt = L"yyyyMMdd";
    bool hasFmt = false;
    size_t fp = seg.find(L"格式", sh.pos);
    if (fp != std::wstring::npos) {
        std::wstring f = TrimWs(seg.substr(fp + 2));
        for (const wchar_t* t : { L"像", L"为", L"是" }) {
            std::wstring tok(t);
            if (StartsW(f, tok)) { f = TrimWs(f.substr(tok.size())); break; }
        }
        std::wstring raw = TakeValue(f);
        if (!raw.empty()) { fmt = GuessFmt(raw); hasFmt = true; }
    }
    NlRule r; r.type = L"插入日期"; r.dateSrc = src; r.dateFmt = fmt; r.datePos = pos; r.dateSep = L"_";
    rules->push_back(r);
    if (srcTok == L"拍摄日期" || srcTok == L"照片日期") as->push_back(L"「拍摄日期」按文件修改时间处理");
    else if (srcTok == L"日期") as->push_back(L"日期按文件修改时间处理");
    if (!hasFmt) as->push_back(L"日期格式用了 yyyyMMdd");
    if (!hasPos) as->push_back(L"位置取了开头");
    as->push_back(L"日期与原名之间用下划线分隔");
    return TR_YES;
}

/* 4 大小写 */
static TR TryCase(const std::wstring& seg, std::vector<NlRule>* rules, std::wstring* err) {
    bool ext = HasW(seg, L"扩展名");
    if (HasW(seg, L"大小写") && !ext) { *err = ErrFor(seg, L"统一改成小写"); return TR_FAIL; }
    std::wstring style;
    if (ext && HasW(seg, L"小写")) style = L"扩展名小写";
    else if (HasW(seg, L"首字母大写") || HasW(seg, L"词首大写")) style = L"词首大写";
    else if (HasW(seg, L"小写")) style = L"小写";
    else if (HasW(seg, L"大写")) style = L"大写";
    if (style.empty()) return TR_NO;
    NlRule r; r.type = L"大小写"; r.style = style;
    rules->push_back(r); return TR_YES;
}

/* 9 插入文件夹名 */
static TR TryFolder(const std::wstring& seg, std::vector<NlRule>* rules,
                    std::vector<std::wstring>* as, std::wstring* err) {
    (void)err;
    if (!HasW(seg, L"文件夹名") && !HasW(seg, L"目录名") && !HasW(seg, L"文件夹的名字")) return TR_NO;
    if (!HasW(seg, L"加")) return TR_NO;
    TokHit ph;
    bool hasPos = FindFirstTok(seg, { L"末尾", L"后面", L"结尾", L"开头", L"前面", L"最前面" }, 0, &ph);
    std::wstring pos = L"开头";
    if (hasPos) {
        std::wstring tok = seg.substr(ph.pos, ph.len);
        pos = (tok == L"开头" || tok == L"前面" || tok == L"最前面") ? L"开头" : L"末尾";
    }
    NlRule r; r.type = L"插入文件夹名"; r.pos = pos; r.sep = L"_";
    rules->push_back(r);
    if (!hasPos) as->push_back(L"位置取了开头");
    as->push_back(L"文件夹名与原名之间用下划线分隔");
    return TR_YES;
}

/* 11 加序号 */
static TR TryNumber(const std::wstring& seg, std::vector<NlRule>* rules,
                    std::vector<std::wstring>* as, std::wstring* err) {
    if (!HasW(seg, L"序号") && !HasW(seg, L"编号")) return TR_NO;
    if (HasW(seg, L"排序") || HasW(seg, L"按时间") || HasW(seg, L"按大小")) {
        *err = ErrFor(seg, L"从 1 开始编号放在开头"); return TR_FAIL;   /* T3 红字 */
    }
    std::vector<NumTok> nums; CollectNums(seg, &nums);
    bool haveStart = false, havePad = false, haveStep = false, havePos = false, perDir = false;
    int start = 1, pad = 1, step = 1;
    std::wstring pos = L"开头";

    size_t bp = seg.find(L"开始");
    if (bp == std::wstring::npos) bp = seg.find(L"起");
    if (bp != std::wstring::npos) {
        NumTok t;
        if (NumNearBefore(nums, bp, 6, &t)) {
            start = t.val; haveStart = true;
            if (t.leadingZero) { pad = t.padLen; havePad = true; }
        }
    }
    size_t dp = seg.find(L"位数");
    if (dp == std::wstring::npos) {
        /* 裸「位」只在「三位/3位」这类组合里才算补零位数: 「位置/位移/位于/位子」的「位」
           不成位数义 (曾把「位置在末尾」的「位」读成补零 2 位 = 合法但意思错)。逐处找,
           碰到的后随字不成义就跳过它看下一处;「位数」两字仍最优先 (上面先找) */
        size_t from = 0;
        while ((dp = seg.find(L"位", from)) != std::wstring::npos) {
            const wchar_t nxt = (dp + 1 < seg.size()) ? seg[dp + 1] : 0;
            if (nxt != L'置' && nxt != L'移' && nxt != L'于' && nxt != L'子') break;
            from = dp + 1;
        }
    }
    if (dp != std::wstring::npos) {
        NumTok t;
        if (NumNearBefore(nums, dp, 6, &t)) { pad = t.val; havePad = true; }
    }
    size_t sp = seg.find(L"步长");
    if (sp == std::wstring::npos) sp = seg.find(L"每隔");
    if (sp != std::wstring::npos) {
        NumTok t;
        if (NumNearAfter(nums, sp + 2, 6, &t)) { step = t.val; haveStep = true; }
    }
    TokHit ph;
    if (FindFirstTok(seg, { L"开头", L"前面", L"末尾", L"后面" }, 0, &ph)) {
        std::wstring tok = seg.substr(ph.pos, ph.len);
        pos = (tok == L"末尾" || tok == L"后面") ? L"末尾" : L"开头";
        havePos = true;
    }
    perDir = HasW(seg, L"每个文件夹");
    if (pad < 1 || pad > 6) { *err = ErrFor(seg, L"补零到三位"); return TR_FAIL; }
    if (step < 1) { *err = ErrFor(seg, L"步长 2"); return TR_FAIL; }
    if (start < 1) { *err = ErrFor(seg, L"从 1 开始编号"); return TR_FAIL; }

    NlRule r; r.type = L"加序号"; r.pos = pos; r.start = start; r.step = step; r.pad = pad;
    r.perDir = perDir; r.sep = L"_";
    rules->push_back(r);
    if (!havePos) as->push_back(L"位置取了开头");
    if (!haveStart) as->push_back(L"编号从 1 开始");
    if (!havePad) as->push_back(L"补零按 1 位");
    if (!haveStep) as->push_back(L"步长按 1 逐项递增");
    if (!perDir) as->push_back(L"所有文件统一编号，不按文件夹分开");
    return TR_YES;
}

/* ============================ T2 特判层（§8.4） ============================ */

static std::wstring EscRe(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) {
        if (c == L'\\' || c == L'.' || c == L'+' || c == L'*' || c == L'?' || c == L'(' || c == L')' ||
            c == L'[' || c == L']' || c == L'{' || c == L'}' || c == L'|' || c == L'^' || c == L'$' || c == L'/')
            o += L'\\';
        o += c;
    }
    return o;
}

/* 中英标点一张表：全篇只此一处，标点/符号两个对象词共用 */
static constexpr const wchar_t* kPunctClass =
    L"[，。、；：？！“”‘’（）《》【】「」『』…—～·,.;:!?()\\[\\]{}<>\"'/\\\\|`~@#$%^&*_+=—-]";

static bool HasPosBefore(const std::wstring& s, size_t upto) {
    for (const wchar_t* t : { L"开头", L"前面", L"末尾", L"后面", L"中间", L"最前", L"最后" }) {
        if (s.find(t) != std::wstring::npos && s.find(t) < upto) return true;
    }
    return false;
}

/* ① 特判对象词：空格/空白/数字/字母/汉字/中文/标点/符号。
 * 引号 = 字面量强制（含引号的小段整体跳过本族）；「位置词 + 对象词」v1 = 卡点。 */
static TR TrySpecial(const std::wstring& seg, std::vector<NlRule>* rules,
                     std::vector<std::wstring>* as, std::wstring* err) {
    std::vector<std::pair<size_t, size_t>> qs;
    ExtractQuotes(seg, &qs);
    if (!qs.empty()) return TR_NO;

    size_t vp = 0, vl = 0;
    if (!AnyVerb(seg, kVerbsDel, sizeof(kVerbsDel) / sizeof(kVerbsDel[0]), &vp, &vl)) return TR_NO;
    std::wstring body = seg.substr(0, vp) + seg.substr(vp + vl);

    bool ch = true;
    while (ch) {
        ch = false;
        std::wstring t = TrimWs(body);
        if (!t.empty() && (t[0] == L'把' || t[0] == L'将')) { body = TrimWs(t.substr(1)); ch = true; continue; }
        for (const wchar_t* f : { L"所有", L"全部", L"都", L"里面", L"中的", L"文件名里的", L"文件名中的",
                                  L"名字里的", L"名字中的", L"文件名的", L"名字的", L"其中" }) {
            std::wstring ft(f);
            if (StartsW(t, ft)) { body = TrimWs(t.substr(ft.size())); ch = true; break; }
        }
        /* 尾部"都/全部/所有"与 CleanValue 的尾剥表对齐: 「把空格都删掉」清完剩下「空格都」,
           不剥就 body ≠ 对象词 → 整段落到字面量族, 变成删"空格"两个汉字 (语义合法但意思错 = 铁律禁)。
           引号段在上方整段跳过 → 真字面量"空格"的用法仍走字面量族, 不受影响 */
        for (const wchar_t* f : { L"都", L"全部", L"所有" }) {
            std::wstring ft(f);
            if (EndsW(t, ft)) { body = TrimWs(t.substr(0, t.size() - ft.size())); ch = true; break; }
        }
    }
    body = TrimWs(body);
    if (body.empty()) return TR_NO;

    struct ObjEnt { const wchar_t* w; const wchar_t* find; bool re; const wchar_t* assume; };
    static const ObjEnt kObj[] = {
        { L"空格", L" ", false, nullptr },
        { L"空白", L"\\s", true, L"「空白」按所有空白字符（含 tab）处理" },
        { L"数字", L"[0-9]", true, nullptr },
        { L"字母", L"[A-Za-z]", true, nullptr },
        { L"汉字", L"[\\u4e00-\\u9fa5]", true, nullptr },
        { L"中文", L"[\\u4e00-\\u9fa5]", true, nullptr },
        { L"标点", kPunctClass, true, L"标点按中英标点一并处理" },
        { L"符号", kPunctClass, true, L"标点按中英标点一并处理" },
    };
    for (const auto& o : kObj) {
        std::wstring w(o.w);
        size_t at = body.find(w);
        if (at == std::wstring::npos) continue;
        if (body != w) {
            if (HasPosBefore(body, at)) {
                *err = ErrFor(seg, L"删掉空格");
                return TR_FAIL;   /* 位置词 + 对象词：分不清，卡点 */
            }
            return TR_NO;
        }
        NlRule r; r.type = L"查找替换"; r.find = o.find; r.repl = L""; r.regex = o.re;
        rules->push_back(r);
        if (o.assume) as->push_back(o.assume);
        return TR_YES;
    }
    return TR_NO;
}

/* ② T2 边缘与尾部正则（X 逐字转义；惰性组 = 第一处） */
static TR TryEdge(const std::wstring& seg, std::vector<NlRule>* rules,
                  std::vector<std::wstring>* as, std::wstring* err) {
    (void)as; (void)err;

    /* 只保留 X 前面/之前 的（部分|内容）→ ^(.*?)X.*$ 替换 $1 */
    {
        TokHit lead;
        if (FindFirstTok(seg, { L"只保留", L"只留" }, 0, &lead) && lead.pos == 0) {
            std::wstring rest = TrimWs(seg.substr(lead.len));
            TokHit mk;
            if (FindFirstTok(rest, { L"前面", L"之前", L"以前" }, 0, &mk) && mk.pos > 0) {
                std::wstring x = TakeValue(rest.substr(0, mk.pos));
                std::wstring after = TrimWs(rest.substr(mk.pos + mk.len));
                if (!after.empty() && after[0] == L'的') after = TrimWs(after.substr(1));
                for (const wchar_t* t : { L"部分", L"内容", L"全部" }) {
                    std::wstring tt(t);
                    if (StartsW(after, tt)) { after = TrimWs(after.substr(tt.size())); break; }
                }
                if (!x.empty() && after.empty()) {
                    NlRule r; r.type = L"查找替换";
                    r.find = L"^(.*?)" + EscRe(x) + L".*$"; r.repl = L"$1"; r.regex = true;
                    rules->push_back(r); return TR_YES;
                }
            }
        }
    }

    /* 从 X 起（包括 X）全删 → X.*$ 替换空 */
    {
        if (StartsW(seg, L"从")) {
            TokHit mk;
            if (FindFirstTok(seg, { L"开始", L"起" }, 2, &mk)) {
                std::wstring x = TakeValue(seg.substr(1, mk.pos - 1));
                std::wstring after = seg.substr(mk.pos + mk.len);
                if (!x.empty() && !HasW(x, L"第") && (HasW(after, L"删") || HasW(after, L"去掉"))) {
                    NlRule r; r.type = L"查找替换";
                    r.find = EscRe(x) + L".*$"; r.repl = L""; r.regex = true;
                    rules->push_back(r); return TR_YES;
                }
            }
        }
    }

    /* X 后面/之后 的（所有内容|都删掉）→ (X).*$ 替换 $1 */
    {
        TokHit mk;
        if (FindFirstTok(seg, { L"后面", L"之后" }, 0, &mk) && mk.pos > 0) {
            std::wstring pre = TrimWs(seg.substr(0, mk.pos));
            for (const wchar_t* t : { L"删掉", L"删除", L"去掉", L"移除", L"把", L"将" }) {
                std::wstring tt(t);
                if (StartsW(pre, tt)) pre = TrimWs(pre.substr(tt.size()));
            }
            std::wstring x = TakeValue(pre);
            std::wstring after = seg.substr(mk.pos + mk.len);
            if (!x.empty() && (HasW(after, L"删") || HasW(after, L"内容"))) {
                NlRule r; r.type = L"查找替换";
                r.find = L"(" + EscRe(x) + L").*$"; r.repl = L"$1"; r.regex = true;
                rules->push_back(r); return TR_YES;
            }
        }
    }

    /* 去掉 开头/最前面 的 X → ^X；去掉 结尾/末尾 的 X → X$ */
    {
        size_t vp = 0, vl = 0;
        if (AnyVerb(seg, kVerbsDel, sizeof(kVerbsDel) / sizeof(kVerbsDel[0]), &vp, &vl) && vp <= 2) {
            std::wstring rest = TrimWs(seg.substr(vp + vl));
            TokHit ph;
            bool ok = FindFirstTok(rest, { L"最前面", L"开头", L"前面", L"最末尾", L"最后面", L"末尾", L"结尾", L"后面" }, 0, &ph);
            if (ok && ph.pos <= 3) {
                std::wstring after = TrimWs(rest.substr(ph.pos + ph.len));
                bool hadDe = (!after.empty() && after[0] == L'的');
                if (hadDe) after = TrimWs(after.substr(1));
                /* "去掉后面的 2 个" 是删除字符，不是边字面量 */
                std::wstring x = (hadDe && !ParseNumAt(after, 0).ok) ? TakeValue(after) : L"";
                std::wstring tok = rest.substr(ph.pos, ph.len);
                bool head = (tok == L"最前面" || tok == L"开头" || tok == L"前面");
                if (!x.empty()) {
                    NlRule r; r.type = L"查找替换";
                    r.find = head ? (L"^" + EscRe(x)) : (EscRe(x) + L"$");
                    r.repl = L""; r.regex = true;
                    rules->push_back(r); return TR_YES;
                }
            }
        }
    }
    return TR_NO;
}

/* ③ T3 红字：条件整条 / 逐行指派 / 无操作句 */
static TR TryT3(const std::wstring& seg, std::wstring* err) {
    if (HasW(seg, L"只有") && HasW(seg, L"才")) {
        *err = L"『" + TrimWs(seg) + L"』是条件规则（只有…才…），一句话改名做不了；一句话只能对整批文件做同一种改法";
        return TR_FAIL;
    }
    if (HasW(seg, L"名单") || HasW(seg, L"逐行") || HasW(seg, L"逐个文件") ||
        HasW(seg, L"一个个改") || HasW(seg, L"分别改")) {
        *err = L"『" + TrimWs(seg) + L"』要逐个文件指派名字，一句话做不了；一句话只能描述对整批都一样的改法";
        return TR_FAIL;
    }
    return TR_NO;
}

/* ============================ 段内派发 ============================ */

static bool MatchSegment(const std::wstring& seg, const Ctx& ctx,
                         std::vector<NlRule>* rules, std::vector<std::wstring>* as, std::wstring* err) {
    if (HasUnclosedQuote(seg)) { *err = ErrFor(seg, L"把 -副本 删掉"); return false; }
    std::vector<std::pair<size_t, size_t>> qs;
    ExtractQuotes(seg, &qs);
    bool quoted = !qs.empty();

    if (!quoted) {
        if (HasW(seg, L"括号") || HasW(seg, L"括弧")) {
            size_t vp, vl;
            if (AnyVerb(seg, kVerbsDel, sizeof(kVerbsDel) / sizeof(kVerbsDel[0]), &vp, &vl) && vp <= 6) {
                NlRule r; r.type = L"查找替换"; r.find = L"[（(][^（）)]*[）)]"; r.repl = L""; r.regex = true;
                rules->push_back(r);
                as->push_back(L"括号按全半角一并处理");
                return true;
            }
        }
    }

    TR tr;
    tr = TryT3(seg, err);                            if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TrySpecial(seg, rules, as, err);            if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TryEdge(seg, rules, as, err);               if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TryDelChars(seg, rules, as, err);           if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TryKeepChars(seg, rules, err);              if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TrySwap(seg, rules, err);                   if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TryExt(seg, rules, err);                    if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TryReplace(seg, ctx, rules, as, err);       if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TryDeleteLiteral(seg, ctx, rules, as, err);  if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TryDate(seg, rules, as, err);               if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TryFolder(seg, rules, as, err);             if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TryAffix(seg, rules, err);                  if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TryCase(seg, rules, err);                   if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;
    tr = TryNumber(seg, rules, as, err);             if (tr == TR_YES) return true; if (tr == TR_FAIL) return false;

    *err = ErrFor(seg, L"把 -副本 删掉");
    return false;
}

/* ============================ 管线 ============================ */

static std::wstring ErrJson(const std::wstring& msg) {
    return L"{\"版本\":1,\"规则\":[],\"假设\":[],\"错误\":\"" + JEscW(msg) + L"\"}";
}

static std::wstring DoParse(const std::wstring& sentIn, const std::vector<std::wstring>& samples,
                            int fileCount, int dirCount) {
    (void)fileCount; (void)dirCount;
    std::wstring sent = StripPolite(Normalize(sentIn));
    if (sent.empty()) return ErrJson(L"请求不完整：缺少原句");

    Ctx ctx; ctx.samples = &samples;
    std::vector<std::wstring> segs;
    SplitSegments(sent, &segs);
    std::vector<NlRule> rules;
    std::vector<std::wstring> as;

    for (auto& seg : segs) {
        std::wstring err;
        if (!MatchSegment(seg, ctx, &rules, &as, &err)) return ErrJson(err);
    }
    if (rules.empty()) return ErrJson(ErrFor(sent, L"把 -副本 删掉"));

    std::wstring j = L"{\"版本\":1,\"规则\":[";
    for (size_t i = 0; i < rules.size(); i++) {
        if (i) j += L",";
        j += RuleJson(rules[i]);
    }
    j += L"],\"假设\":[";
    for (size_t i = 0; i < as.size(); i++) {
        if (i) j += L",";
        j += L"\"" + JEscW(as[i]) + L"\"";
    }
    j += L"],\"错误\":null}";
    return j;
}

} // namespace

std::wstring BrNlParse(const std::wstring& 原句, const std::vector<std::wstring>& 样本,
                       int 文件数, int 文件夹数) {
    return DoParse(原句, 样本, 文件数, 文件夹数);
}
