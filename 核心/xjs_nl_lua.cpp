/*
 * xjs_nl_lua.cpp — 包含/统计档的 Lua 过滤器编译器。
 *
 * 移植自参照 `核心/xjs_lua_cond.cpp`，只替换宿主接缝：
 *   XjsHostedDimTagMake → XjsNlTagMake、XjsHostedQueryShown → 本地剥样板头、
 *   XjsDimAvailable → XjsNlDimAvailable、XjsTypeNameList → XjsNlHostTypeNames。
 * 内层条件仍由自然语言模块的叶子解析器编译（不执行用户任意脚本）。
 */
#include "xjs_nl_host.h"

#include <algorithm>
#include <cwctype>
#include <string>
#include <vector>

#include "自然语言/xjs_nl.h"
#include "自然语言/xjs_nl_crt.h"
#include "自然语言/xjs_nl_timeport.h"

namespace {

std::wstring XjsLuaStr(const std::wstring& v) {
    std::wstring o = L"'";
    for (const wchar_t c : v) {
        if (c == L'\'' || c == L'\\') o += L'\\';
        o += c;
    }
    return o + L'\'';
}

std::wstring XjsLuaKey(const std::wstring& v) {
    static const wchar_t* const KW[] = {
        L"and", L"break", L"do", L"else", L"elseif", L"end", L"false", L"for", L"function", L"goto",
        L"if", L"in", L"local", L"nil", L"not", L"or", L"repeat", L"return", L"then", L"true",
        L"until", L"while", nullptr
    };
    bool ident = !v.empty() && !iswdigit(v[0]);
    for (const wchar_t c : v)
        if (!iswalnum(c) && c != L'_') { ident = false; break; }
    for (const wchar_t* const* p = KW; ident && *p; p++)
        if (v == *p) ident = false;
    return ident ? v : (L"[" + XjsLuaStr(v) + L"]");
}

bool XjsSqlQuotedList(const std::wstring& raw, std::vector<std::wstring>* out) {
    std::wstring t = XjsNlTrim(raw);
    if (t.size() >= 2 && t.front() == L'(' && t.back() == L')') t = XjsNlTrim(t.substr(1, t.size() - 2));
    for (size_t i = 0; i < t.size();) {
        while (i < t.size() && (t[i] == L' ' || t[i] == L',')) i++;
        if (i >= t.size()) break;
        if (t[i] != L'\'') return false;
        std::wstring v;
        for (i++; i < t.size() && t[i] != L'\''; i++) v += t[i];
        if (i >= t.size()) return false;
        i++;
        out->push_back(v);
    }
    return !out->empty();
}

bool XjsSqlNumCmp(const std::wstring& raw, std::wstring* op, std::wstring* num) {
    const std::wstring t = XjsNlTrim(raw);
    static const wchar_t* const OPS[] = { L">=", L"<=", L"!=", L">", L"<", L"=", nullptr };
    for (const wchar_t* const* p = OPS; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() <= n || _wcsnicmp(t.c_str(), *p, n) != 0) continue;
        const std::wstring r = XjsNlTrim(t.substr(n));
        if (r.empty()) return false;
        for (const wchar_t c : r) if (!iswdigit(c) && c != L'-') return false;
        *op = *p;
        *num = r;
        return true;
    }
    return false;
}

struct XjsContainLuaParts {
    std::vector<std::wstring> extYes, extNo;
    std::vector<std::wstring> sets;
    std::vector<std::wstring> decls;
    std::vector<std::wstring> tests;
    int cmp = 0;
    long long n = 1;
    int target = 0;
    int alt = 0;
    int kind = XJS_NLSTAT_COUNT;
    std::wstring col;
};

const wchar_t* XjsContainMatchTarget(int tgt) {
    switch (tgt) {
        case XJT_STEM:     return L"name";
        case XJT_FULLNAME: return L"fullname";
        case XJT_EXT:      return L"ext";
        case XJT_PATH:     return L"path";
        default:           return nullptr;
    }
}

bool XjsContainTimeLitToMs(const std::wstring& lit, long long* ms) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    size_t i = 0;
    auto num = [&](int* out) -> bool {
        size_t b = i;
        while (i < lit.size() && iswdigit(lit[i])) i++;
        if (i == b) return false;
        *out = (int)_wtoll(lit.substr(b, i - b).c_str());
        return true;
    };
    if (!num(&y) || i >= lit.size() || lit[i] != L'-') return false;
    i++;
    if (!num(&mo)) return false;
    if (i < lit.size() && lit[i] == L'-') {
        i++;
        if (!num(&d)) return false;
    } else d = 1;
    if (i < lit.size()) {
        wchar_t c = lit[i];
        if (c == L' ') i++;
        else if (c == L'T') i++;
        if (i < lit.size() && iswdigit(lit[i])) {
            if (!num(&h)) return false;
            if (i < lit.size() && lit[i] == L':') { i++; if (!num(&mi)) return false; }
            if (i < lit.size() && lit[i] == L':') { i++; if (!num(&se)) return false; }
        }
    }
    while (i < lit.size() && (lit[i] == L' ' || lit[i] == L'.')) i++;
    if (i != lit.size()) return false;
    if (y < 1601 || y > 9999 || mo < 1 || mo > 12 || d < 1 || d > 31 ||
        h > 23 || mi > 59 || se > 60) return false;
    SYSTEMTIME lt{}, utc{};
    lt.wYear = (WORD)y; lt.wMonth = (WORD)mo; lt.wDay = (WORD)d;
    lt.wHour = (WORD)h; lt.wMinute = (WORD)mi; lt.wSecond = (WORD)se;
    if (!TzSpecificLocalTimeToSystemTime(nullptr, &lt, &utc)) return false;
    FILETIME ft{};
    if (!SystemTimeToFileTime(&utc, &ft)) return false;
    const unsigned long long raw = ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    const unsigned long long epoch100ns = 116444736000000000ULL;
    if (raw < epoch100ns) return false;
    *ms = (long long)((raw - epoch100ns) / 10000ULL);
    return true;
}

bool XjsAttrLetterBit(wchar_t c, long long* bit) {
    /* db.attr(c) 返回 Win32 原始属性位（引擎 Lua 绑定经 还原文件属性 还原），
       位值必须与 xunjieso 存储/文件属性压缩.cpp 的原始位一致（不是压缩 16 位） */
    static const struct { wchar_t w; long long b; } T[] = {
        { L'A', 0x00000020 }, { L'S', 0x00000004 }, { L'H', 0x00000002 }, { L'R', 0x00000001 },
        { L'D', 0x00000010 }, { L'I', 0x00002000 }, { L'O', 0x00001000 }, { L'T', 0x00000100 },
        { L'P', 0x00000200 }, { L'C', 0x00000800 }, { L'E', 0x00004000 }, { L'V', 0x00008000 },
        { L'N', 0x00000080 }, { L'U', 0x00000400 }, { L'L', 0x00020000 }, { L'G', 0x00010000 },
        { L'\0', 0 }
    };
    for (const auto* t = T; t->w; t++) if (towupper(c) == t->w) { *bit = t->b; return true; }
    return false;
}

bool XjsContainAtomToLua(const std::wstring& atom, XjsContainLuaParts* p, int idx) {
    std::wstring a = XjsNlTrim(atom);
    while (a.size() >= 2 && a.front() == L'(' && a.back() == L')') a = XjsNlTrim(a.substr(1, a.size() - 2));
    if (a.empty()) return false;
    const std::wstring suf = std::to_wstring(idx);
    auto starts = [&a](const wchar_t* k) {
        const size_t n = wcslen(k);
        return a.size() > n && _wcsnicmp(a.c_str(), k, n) == 0;
    };
    if (starts(L"Ext IN ")) return XjsSqlQuotedList(a.substr(7), &p->extYes);
    if (starts(L"Ext NOT IN ")) return XjsSqlQuotedList(a.substr(11), &p->extNo);
    if (starts(L"Ext !=")) return XjsSqlQuotedList(a.substr(6), &p->extNo);
    if (starts(L"Ext =")) return XjsSqlQuotedList(a.substr(5), &p->extYes);
    if (starts(L"IsDir")) {
        /* `大文件` / `隐藏文件` 的内层拆句会带一颗 `IsDir != 1`（排除文件夹）；
           以前只认 `IsDir =`，导致所有带「文件」后缀的预设词编不出脚本。 */
        std::wstring op, num;
        if (!XjsSqlNumCmp(a.substr(5), &op, &num)) return false;
        if (num != L"0" && num != L"1") return false;
        if (op == L"=") { p->target = (num == L"1") ? 1 : 0; return true; }
        if (op == L"!=") { p->target = (num == L"1") ? 0 : 1; return true; }
        return false;
    }
    if (starts(L"FileType")) {
        const bool inList = starts(L"FileType IN ");
        std::vector<std::wstring> v;
        if (!XjsSqlQuotedList(a.substr(inList ? 12 : 10), &v)) return false;
        p->decls.push_back(L"local ty" + suf + L" = db.filetype(c)");
        if (v.size() == 1) {
            p->tests.push_back(L"ty" + suf + L" == " + XjsLuaStr(v[0]));
        } else {
            std::wstring set = L"local tySet" + suf + L" = {";
            for (const auto& x : v) set += XjsLuaKey(x) + L" = true, ";
            p->sets.push_back(set + L"}");
            p->tests.push_back(L"ty" + suf + L" and tySet" + suf + L"[ty" + suf + L"]");
        }
        return true;
    }
    if (starts(L"Size ") || starts(L"Score ")) {
        const bool size = starts(L"Size ");
        std::wstring op, num;
        if (!XjsSqlNumCmp(a.substr(size ? 5 : 6), &op, &num)) {
            if (!size) return false;
            static const wchar_t* const SOP[] = { L">=", L"<=", L"=", L">", L"<", nullptr };
            const std::wstring r = XjsNlTrim(a.substr(5));
            const wchar_t* hit = nullptr;
            std::wstring val;
            for (const wchar_t* const* q = SOP; *q; q++) {
                const size_t n = wcslen(*q);
                if (r.size() > n && _wcsnicmp(r.c_str(), *q, n) == 0) { hit = *q; val = r.substr(n); break; }
            }
            long long b = 0;
            if (!hit || val.empty() || !XjsNlSizeBytesLit(val, &b)) return false;
            op = hit;
            num = std::to_wstring(b);
        }
        const std::wstring var = (size ? L"sz" : L"rt") + suf;
        p->decls.push_back(L"local " + var + L" = db." + (size ? L"size" : L"rating") + L"(c)");
        p->tests.push_back(var + L" and " + var + L" " + op + L" " + num);
        return true;
    }
    {
        static const struct { const wchar_t* col; const wchar_t* acc; } TC[] = {
            { L"CreateTime", L"ctime" }, { L"ModTime", L"mtime" }, { L"AccessTime", L"atime" },
            { nullptr, nullptr }
        };
        for (const auto* t = TC; t->col; t++) {
            const size_t cn = wcslen(t->col);
            if (a.size() <= cn + 4 || _wcsnicmp(a.c_str(), t->col, cn) != 0) continue;
            std::wstring rest = XjsNlTrim(a.substr(cn));
            static const wchar_t* const OPS[] = { L">=", L"<=", L"!=", L"=", L">", L"<", nullptr };
            const wchar_t* op = nullptr;
            for (const wchar_t* const* q = OPS; *q; q++) {
                const size_t n = wcslen(*q);
                if (rest.size() > n && _wcsnicmp(rest.c_str(), *q, n) == 0) { op = *q; rest = XjsNlTrim(rest.substr(n)); break; }
            }
            if (!op || rest.size() < 3 || rest.front() != L'\'' || rest.back() != L'\'') return false;
            long long v = 0;
            if (!XjsContainTimeLitToMs(rest.substr(1, rest.size() - 2), &v)) return false;
            const std::wstring var = L"tm" + std::wstring(t->acc) + suf;
            const std::wstring decl = L"local " + var + L" = db." + std::wstring(t->acc) + L"(c)";
            if (std::find(p->decls.begin(), p->decls.end(), decl) == p->decls.end()) p->decls.push_back(decl);
            p->tests.push_back(var + L" and " + var + L" " + std::wstring(op) + L" " + std::to_wstring(v));
            return true;
        }
    }
    if (starts(L"FAttr ~") || starts(L"FAttr !~")) {
        const bool want = !starts(L"FAttr !~");
        std::wstring rest = XjsNlTrim(a.substr(want ? 7 : 8));
        if (rest.size() != 3 || rest.front() != L'\'' || rest.back() != L'\'') return false;
        long long bit = 0;
        if (!XjsAttrLetterBit(rest[1], &bit)) return false;
        const std::wstring var = L"at" + suf;
        p->decls.push_back(L"local " + var + L" = db.attr(c)");
        const std::wstring hit = var + L" and " + var + L" & " + std::to_wstring(bit) + L" ~= 0";
        p->tests.push_back(want ? hit : L"not (" + hit + L")");
        return true;
    }
    return false;
}

std::wstring XjsContainCmpExpr(const std::wstring& var, int cmp, long long n) {
    const std::wstring num = std::to_wstring(n);
    switch (cmp) {
        case 2: return var + L" > " + num;
        case 3: return var + L" == " + num;
        case 4: return var + L" < " + num;
        case 5: return var + L" <= " + num;
        case 1: return var + L" >= " + num;
        default: return var + L" >= 1";
    }
}

/* 参照 XjsHostedQueryShown：剥 SQL 样板头，留纯谓词 */
std::wstring PredOf(const std::wstring& sql) {
    static const std::wstring kHead = L"SELECT * FROM alltable WHERE ";
    if (sql.size() >= kHead.size() && _wcsnicmp(sql.c_str(), kHead.c_str(), kHead.size()) == 0)
        return XjsNlTrim(sql.substr(kHead.size()));
    return std::wstring();
}

std::wstring XjsContainLuaBuild(const std::wstring& raw, bool statCols) {
    if (XjsNlContainVagueOnly(raw)) return std::wstring();
    std::vector<XjsNlContainPart> parts;
    if (!XjsNlContainParts(raw, &parts) || parts.empty()) return std::wstring();
    const std::vector<std::wstring> innerTypes = XjsNlHostTypeNames();
    std::vector<XjsContainLuaParts> groups;
    for (size_t pi = 0; pi < parts.size(); pi++) {
        if (statCols && parts[pi].cmp != 0) return std::wstring();
        if (!statCols && parts[pi].ask) return std::wstring();
        if (!statCols && parts[pi].statKind != XJS_NLSTAT_COUNT) return std::wstring();
        size_t gi;
        if (parts[pi].merge && !groups.empty()) {
            gi = groups.size() - 1;
        } else {
            groups.push_back(XjsContainLuaParts{});
            gi = groups.size() - 1;
            groups[gi].cmp = parts[pi].cmp;
            groups[gi].n = parts[pi].n;
            groups[gi].alt = parts[pi].alt;
            if (statCols) {
                if (parts[pi].statKind == XJS_NLSTAT_SUMSIZE && !XjsNlDimAvailable(XQD_SIZE)) return std::wstring();
                groups[gi].kind = parts[pi].statKind;
                groups[gi].col = XjsNlStatColumnName(parts[pi].subject, parts[pi].statKind);
                if (groups[gi].col.empty()) return std::wstring();
            }
        }
        std::vector<XjsNlAiCond> conds;
        /* `统计文件总大小` / `总大小最大的文件夹`：主体是光杆「文件/文件夹」= 不附加过滤，
           数全部文件（或全部目录）。`XjsNlContainInnerConds` 会把「文件」翻成 `!文件夹`
           的 TYPE 条件，而 TYPE 的 SQL 不是这里能拆的原子；直接按 isdir 收口，
           否则 STAT 的 Lua 为空，界面上胶囊在、查询却被静默丢掉。 */
        const std::wstring subj = XjsNlTrim(parts[pi].subject);
        const bool plainFiles = (subj == L"文件" || subj == L"所有文件" || subj == L"全部文件");
        const bool plainDirs = (subj == L"文件夹" || subj == L"所有文件夹" || subj == L"全部文件夹" ||
                                subj == L"目录" || subj == L"所有目录" || subj == L"全部目录");
        if (plainDirs) groups[gi].target = 1;
        if (!plainFiles && !plainDirs) {
            if (!XjsNlContainInnerConds(parts[pi].subject, &conds, 0, &innerTypes)) return std::wstring();
            for (auto c : conds) {
                if (c.dim == XQD_CONTAIN || c.dim == XQD_STAT || c.dim == XQD_SORT || c.dim == XQD_GROUP) return std::wstring();
                if ((c.dim == XQD_CTIME || c.dim == XQD_MTIME || c.dim == XQD_ATIME) && !XjsNlDimAvailable(c.dim)) {
                    const int sib[3] = { XQD_MTIME, XQD_CTIME, XQD_ATIME };
                    int pick = -1;
                    for (int d : sib) if (d != c.dim && XjsNlDimAvailable(d)) { pick = d; break; }
                    if (pick < 0) return std::wstring();
                    c.dim = pick;
                }
                if (c.dim == XQD_NAME && c.pin == XMODE_REGEX) {
                    std::wstring one = L"db.match(c, " + XjsLuaStr(c.value);
                    const wchar_t* tw = XjsContainMatchTarget(c.target);
                    if (tw) one += L", " + XjsLuaStr(tw);
                    groups[gi].tests.push_back(one + L")");
                    continue;
                }
                XjsNlTagSpec nt;
                nt.match = c.pin;
                nt.target = c.target;
                XjsNlTagMake(nt, c.dim, c.value);
                if (nt.litMode != XMODE_SQL || nt.litWord.empty()) return std::wstring();
                const std::wstring pred = PredOf(nt.litWord);
                if (pred.empty()) return std::wstring();
                for (size_t at = 0;;) {
                    const size_t sep = pred.find(L" AND ", at);
                    const std::wstring atom = pred.substr(at, sep == std::wstring::npos ? std::wstring::npos : sep - at);
                    if (!XjsContainAtomToLua(atom, &groups[gi], (int)gi + 1)) return std::wstring();
                    if (sep == std::wstring::npos) break;
                    at = sep + 5;
                }
            }
        }
    }
    bool anyExt = false;
    std::wstring s;
    for (size_t gi = 0; gi < groups.size(); gi++)
        if (!groups[gi].col.empty())
            s += L"local k" + std::to_wstring(gi + 1) + L" = output.GetKeyIndex("
               + XjsLuaStr(groups[gi].col) + L")\n";
    for (size_t gi = 0; gi < groups.size(); gi++) {
        const std::wstring suf = std::to_wstring(gi + 1);
        const XjsContainLuaParts& g = groups[gi];
        if (!g.extYes.empty()) {
            s += L"local pos" + suf + L" = {\n";
            for (const auto& e : g.extYes) s += L"    " + XjsLuaKey(e) + L" = true,\n";
            s += L"}\n";
        }
        if (!g.extNo.empty()) {
            s += L"local neg" + suf + L" = {\n";
            for (const auto& e : g.extNo) s += L"    " + XjsLuaKey(e) + L" = true,\n";
            s += L"}\n";
        }
        for (const auto& one : g.sets) s += one + L"\n";
        anyExt = anyExt || !g.extYes.empty() || !g.extNo.empty();
    }
    s += L"\nreturn function(f)\n";
    s += L"    if not f.isdir() then return false end\n";
    s += L"    local ";
    for (size_t gi = 0; gi < groups.size(); gi++)
        s += (gi ? L", cnt" : L"cnt") + std::to_wstring(gi + 1);
    s += L" = ";
    for (size_t gi = 0; gi < groups.size(); gi++) s += (gi ? L", 0" : L"0");
    s += L"\n";
    for (size_t gi = 0; gi < groups.size(); gi++)
        if (groups[gi].kind == XJS_NLSTAT_SUMSIZE)
            s += L"    local sz" + std::to_wstring(gi + 1) + L" = 0\n";
    s += L"    for _, c in ipairs(f.children() or {}) do\n";   /* 空目录在部分引擎版本回 nil, ipairs(nil) 抛错会让整颗恒真 */
    if (anyExt) s += L"        local e = db.ext(c, 1)\n";
    for (size_t gi = 0; gi < groups.size(); gi++) {
        const std::wstring suf = std::to_wstring(gi + 1);
        const XjsContainLuaParts& g = groups[gi];
        for (const auto& one : g.decls) s += L"        " + one + L"\n";
        std::wstring ok = g.target ? L"db.isdir(c)" : L"not db.isdir(c)";
        if (!g.extYes.empty()) ok += L" and e and pos" + suf + L"[e]";
        if (!g.extNo.empty()) ok += L" and not neg" + suf + L"[e]";
        for (const auto& one : g.tests) ok += L" and (" + one + L")";
        std::wstring body = L"cnt" + suf + L" = cnt" + suf + L" + 1";
        if (g.kind == XJS_NLSTAT_SUMSIZE)
            body += L"; sz" + suf + L" = sz" + suf + L" + (db.size(c) or 0)";
        s += L"        if " + ok + L" then " + body + L" end\n";
    }
    s += L"    end\n";
    for (size_t gi = 0; gi < groups.size(); gi++)
        if (!groups[gi].col.empty())
            s += L"    output.SetValue(k" + std::to_wstring(gi + 1) + L", f.id(), "
               + (groups[gi].kind == XJS_NLSTAT_SUMSIZE
                      ? L"sz" + std::to_wstring(gi + 1)
                      : L"cnt" + std::to_wstring(gi + 1)) + L")\n";
    std::wstring expr;
    for (size_t gi = 0; gi < groups.size();) {
        const int alt = groups[gi].alt;
        std::wstring one;
        for (; gi < groups.size() && groups[gi].alt == alt; gi++) {
            if (!one.empty()) one += L" and ";
            one += L"(" + XjsContainCmpExpr(L"cnt" + std::to_wstring(gi + 1), groups[gi].cmp, groups[gi].n) + L")";
        }
        if (!expr.empty()) expr += L" or ";
        expr += L"(" + one + L")";
    }
    s += L"    return " + expr + L"\nend\n";
    return s;
}

} // namespace

std::wstring XjsNlContainLua(const std::wstring& raw) { return XjsContainLuaBuild(raw, false); }
std::wstring XjsNlStatLua(const std::wstring& raw) { return XjsContainLuaBuild(raw, true); }
