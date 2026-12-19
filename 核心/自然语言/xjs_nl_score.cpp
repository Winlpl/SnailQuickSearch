#include "xjs_nl_crt.h"
/* xjs_nl_score.cpp — "@评分" 档的自然语言解析 (定性词 + 数值/范围 + 负数 + 约数)
 * 契约见 xjs_nl.h, 入口 XjsNlScoreSql。空串 = 读不懂。
 *
 * 评分口径 (引擎 xjs_db: 2 字节**有符号**整数, -32768..32767; 每打开一次加分、可扣分、命中别名 +5;
 * 未开"文件评分"索引字段时该列恒 0)。所以本解析器:
 *   ① 认**负数** (`-5` `负3` `>=-10` `小于0`);
 *   ② 认**中文数字** (`十五分` `二十级`);
 *   ③ 认**定性词** (没评过/有评分/负分/正分/高分/低分/满分/中等…) —— 阈值集中在 XjsNlScoreQual;
 *   ④ 认**范围/约数** (`5到10分` `5-10分` `5分左右` `5分以下都行` `低于5高于3`);
 *   ⑤ 认**列标签 + 系词** (`评分在5分以上` `分数在80以上`), 句首客套与句尾语气一并剥掉;
 *   ⑥ 裸 `0` = 零分 (`=0`), 其余裸数值仍是"至少这么多分" (`>=`), 与旧口径一致;
 *      纯数字连写 `两三` / `三五分` = 取外沿 (不是 23 / 35 分); `未评过分`/`没有评过分` 同"没评过";
 *      两边夹 `5分以上10分以下` = `>=5 AND <=10` (后置语只在"整段剩余"时才算本值的谓词)。
 *
 * 注: 评分不是五星制 (是累计分), 所以"中等/一般"按现有阈值带 [5,10) 解释, 不假装五档星级。
 */
#include "xjs_nl.h"
#include <cstring>      /* strcmp (libstdc++ 不隐式带入) */
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

/* ================= 定性词 ================= */
/* 末尾的"的/文件/评分"是语气缀, 不是词的一部分 (`高分的` `低分文件` `极高评分`) */
struct XjsScorePred { const char* op; long long v; };

static void XjsScoreTailStrip(std::wstring* t) {
    for (;;) {
        if (!t->empty() && t->back() == L'的') { t->pop_back(); continue; }
        if (t->size() >= 2 && t->compare(t->size() - 2, 2, L"文件") == 0) { t->resize(t->size() - 2); continue; }
        break;
    }
}

/* 定性词 → 一到两条谓词 (中等 = [5,10) 需要两条)。空 = 不是定性词 */
static bool XjsNlScoreQual(const std::wstring& raw, std::vector<XjsScorePred>* out) {
    static const wchar_t* const ZERO[] = {
        L"零分", L"0分", L"零评分", L"零", L"没评过", L"未评过", L"未评", L"未评分", L"没评分",
        L"无评分", L"没有评分", L"没分", L"没有分", L"无分", L"没打分", L"未打分", L"未打过分",
        L"没有打过", L"没有打过分", L"没有评过", L"未评过分", L"没有评过分", L"没评过分",
        L"未评过分数", L"没评过分数", L"评分为零", L"分数为零",
        /* `评分为空的文档` 与 评分为零 同义 (2026-10-29 补)。**裸 `空` 也要收**:
           标签后的系词 `为/是` 在 XjsNlStripLabel 就剥掉了, 到这里值只剩 `空` */
        L"评分为空", L"分数为空", L"为空", L"空", NULL
    };
    static const wchar_t* const RATED[] = {
        L"有评分", L"评过分", L"已有评分", L"有分", L"打过分", L"评了分", L"打了分", L"有评价", NULL
    };
    static const wchar_t* const NEG[] = {
        L"负分", L"负数", L"负评分", L"扣分", L"扣过分", L"减分", L"评分为负", L"分数为负",
        L"负分文件", L"扣分文件", L"负", NULL
    };
    static const wchar_t* const POS[] = {
        L"正分", L"正数", L"正评分", L"加过分", L"加分", L"正评", L"正分文件", L"加分文件", L"正", NULL
    };
    static const wchar_t* const HIGH[] = {
        L"高分", L"高评分", L"评分高", L"分数高", L"高分文件", L"受欢迎", L"好评", L"热门",
        L"评分很高", L"分数很高", L"五星", L"五颗星", L"5星", L"五星级", L"极高评分", L"极高",
        L"极高分数", L"极高分", L"很高", L"较高", L"比较高", L"评分较高", L"评分比较高",
        L"分数较高", L"偏高", L"高分档",
        /* 裸"高": `评分` 标签先被剥掉, 剩下 `高的文件` → 尾缀剥完只剩 `高`
           (2026-10-19 用户报告 P0) */
        L"高", NULL
    };
    static const wchar_t* const LOW[] = {
        L"低分", L"低评分", L"评分低", L"分数低", L"低分文件", L"差评", L"冷门",
        L"评分很低", L"分数很低", L"一星", L"二星", L"1星", L"2星", L"一星级", L"二星级",
        L"极低评分", L"极低", L"极低分数", L"极低分", L"很低", L"较低", L"比较低",
        L"评分较低", L"评分比较低", L"分数较低", L"偏低", L"低分档",
        L"低", NULL   /* 裸"低": 同 `评分高的文件` 那一族 */
    };
    static const wchar_t* const FULL[] = {
        L"满分", L"满分文件", L"最高分", L"顶格分", L"最高评分", NULL
    };
    static const wchar_t* const MID[] = {
        L"中等评分", L"中等分数", L"中等", L"一般评分", L"一般", L"普通评分", L"普通",
        L"正常评分", L"正常", L"中评", L"一般般", L"中档", L"中评分", L"评分中等",
        L"评分一般", L"评分普通",
        /* `三星/四星` 落中档: 星级族此前只收 五星(高)/一二星(低), 三四星漏到裸数值
           `>=3` —— 同族三样语义 (2026-10-29 对账补齐成 低/中/高 三档) */
        L"三星", L"四星", L"3星", L"4星", L"三星级", L"四星级", NULL
    };
    std::wstring t = XjsNlTrim(raw);
    XjsScoreTailStrip(&t);
    if (t.empty()) return false;
    auto hit = [&](const wchar_t* const* tab) -> bool {
        for (const wchar_t* const* p = tab; *p; p++) if (_wcsicmp(t.c_str(), *p) == 0) return true;
        return false;
    };
    if (hit(ZERO))  { out->push_back({ "=", 0 });  return true; }
    if (hit(RATED)) { out->push_back({ "!=", 0 }); return true; }
    if (hit(NEG))   { out->push_back({ "<", 0 });  return true; }
    if (hit(POS))   { out->push_back({ ">", 0 });  return true; }
    if (hit(HIGH))  { out->push_back({ ">=", 10 }); return true; }
    if (hit(LOW))   { out->push_back({ "<", 5 });   return true; }
    if (hit(FULL))  { out->push_back({ ">=", 32767 }); return true; }
    if (hit(MID))   { out->push_back({ ">=", 5 }); out->push_back({ "<", 10 }); return true; }
    return false;
}

/* ================= 数值 ================= */
static bool XjsScoreSpace(wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'　';
}
static void XjsScoreSkipSpace(const std::wstring& s, size_t* i) {
    while (*i < s.size() && XjsScoreSpace(s[*i])) (*i)++;
}
/* 数字 → 有符号值 (整数部分; 小数只用来判断"是否落在两个整数之间")
   评分列是整数：`>4.5` 等价于 `>=5`，`<4.5` 等价于 `<=4`。
   不把 4.5 直接塞进 SQL —— 列是 2 字节整数，比较会静默筛空或按浮点误判。 */
static bool XjsScoreNum(const std::wstring& s, size_t* i, long long* val, bool* hasFrac) {
    size_t p = *i;
    XjsScoreSkipSpace(s, &p);
    bool neg = false;
    if (p < s.size() && (s[p] == L'-' || s[p] == L'－' || s[p] == L'−' || s[p] == L'负')) { neg = true; p++; }
    const size_t d0 = p;
    while (p < s.size() && iswdigit(s[p])) p++;
    if (hasFrac) *hasFrac = false;
    if (p > d0) {
        const std::wstring num = s.substr(d0, p - d0);
        *val = _wtoi64(num.c_str());
        /* 小数部分只认 `.` + 数字；`.0` 仍算整数（`5.0分` = 5 分），`.5` 才算夹在中间。
           负数的整数部分按向零截断，floor/ceil 的换算放在 XjsScoreClause 里。 */
        if (p + 1 < s.size() && (s[p] == L'.' || s[p] == L'．') && iswdigit(s[p + 1])) {
            const size_t f0 = ++p;
            while (p < s.size() && iswdigit(s[p])) p++;
            for (size_t k = f0; k < p; k++) if (s[k] != L'0') { if (hasFrac) *hasFrac = true; break; }
        }
    } else {
        const size_t c0 = p;
        while (p < s.size() && XjsNlIsCnNum(s[p])) p++;
        if (p == c0) return false;
        const std::wstring numStr = s.substr(c0, p - c0);
        long long n = 0;
        if (!XjsNlCnNumRun(numStr, &n)) return false;   /* 连写取大者口径 (`两三`/`三五分` = 3/5, 不是 23/35) */
        *val = n;
    }
    if (neg) *val = -*val;
    /* 本列是 2 字节有符号 (引擎 SDK `xjs_file_AddScore` 明写"评分上限 32767"; 内置说明第 2 节同口径)。
       越界的比较条件编得出来却永远筛不出东西 = 静默空结果, 按"读不懂"处理 (红字), 与时间档
       "算出的年/月越界 = 读不懂"同一条出口闸。阿拉伯长串在 `_wtoi64` 处饱和成 LLONG_MAX,
       中文数字走 XjsNlCnNumRun 也能上到亿级 —— 两道都收在这一个入口 (本函数是全档唯一的取数点) */
    if (*val < -32768 || *val > 32767) return false;
    *i = p;
    return true;
}
static bool XjsScoreTailWord(const std::wstring& s, size_t i, const wchar_t* w) {
    const size_t n = wcslen(w);
    return s.size() >= i + n && _wcsnicmp(s.c_str() + i, w, n) == 0;
}
static size_t XjsScoreEatAny(const std::wstring& s, size_t i, const wchar_t* const* list) {
    for (const wchar_t* const* p = list; *p; p++)
        if (XjsScoreTailWord(s, i, *p)) return wcslen(*p);
    return 0;
}
/* 一个比较子句: [且] [扣/减/加/得] [算子] [符号] 数字 [单位] [后置算子] [左右]
   返回吃过后的位置; 失败 = false。`*pos` 停在下一个子句的算子前 (供 "低于5高于3" 链式)。 */
static bool XjsScoreClause(const std::wstring& s, size_t* pos, XjsScorePred* pred, bool* approx) {
    size_t i = *pos;
    *approx = false;
    /* 子句之间的连接词 */
    static const wchar_t* const CONN[] = { L"并且", L"而且", L"同时", L"以及", L"且", L"和", L"及", L"、", L",", L"，", NULL };
    for (;;) {
        XjsScoreSkipSpace(s, &i);
        const size_t n = XjsScoreEatAny(s, i, CONN);
        if (!n) break;
        i += n;
    }
    XjsScoreSkipSpace(s, &i);
    if (i >= s.size()) { *pos = i; return false; }
    /* 扣/减 = 负向; 加/得 = 正向 (只影响缺省算子, 显式算子优先) */
    bool deduct = false, add = false;
    if (i + 1 <= s.size() && (_wcsnicmp(s.c_str() + i, L"扣", 1) == 0 || _wcsnicmp(s.c_str() + i, L"减", 1) == 0)) {
        deduct = true; i++;
    } else if (i + 1 <= s.size() && (_wcsnicmp(s.c_str() + i, L"加", 1) == 0 || _wcsnicmp(s.c_str() + i, L"得", 1) == 0)) {
        add = true; i++;
    }
    XjsScoreSkipSpace(s, &i);
    const char* op = NULL;
    size_t used = 0;
    bool hasOp = false;
    if (const char* o = XjsNlOpAt(s, i, &used)) { op = o; hasOp = true; i += used; }
    XjsScoreSkipSpace(s, &i);
    long long v = 0;
    bool scoreFrac = false;
    if (!XjsScoreNum(s, &i, &v, &scoreFrac)) return false;
    XjsScoreSkipSpace(s, &i);
    /* 单位性尾缀 (分/星/级/点/颗星/个星/%/％) */
    static const wchar_t* const UNIT[] = { L"颗星", L"个星", L"分钟", L"分", L"星", L"级", L"点", L"%", L"％", NULL };
    bool starUnit = false;
    {
        const size_t u0 = i;
        i += XjsScoreEatAny(s, i, UNIT);
        for (size_t k = u0; k < i; k++) if (s[k] == L'星') starUnit = true;
    }
    XjsScoreSkipSpace(s, &i);
    /* 后置比较语 (4分以上 → >=) */
    const std::wstring rest = s.substr(i);
    size_t tl = 0;
    const char* top = XjsNlOpTail(rest, &tl);
    /* 后置语必须是**整段剩余**才是本值的谓词 (`5分以上`); 若后面还有第二个值
       (`5分以上10分以下`), 不能在这里吃掉整段, 否则 10分以下 被静默丢掉、方向还反了。 */
    if (top && tl == rest.size()) { op = top; hasOp = true; i = s.size(); }
    XjsScoreSkipSpace(s, &i);
    /* 约数 */
    static const wchar_t* const APX[] = { L"差不多", L"左右", L"上下", L"前后", L"将近", L"约", NULL };
    const size_t ap = XjsScoreEatAny(s, i, APX);
    if (ap) { *approx = true; i += ap; }
    /* 缺省算子: 裸 0 = 零分; 其余裸数 = 至少这么多分 */
    if (!op) op = (v == 0 && !deduct) ? "=" : ">=";
    /* 小数阈值落回整数列：`>4.5` / `>=4.5` → `>=5`；`<4.5` / `<=4.5` → `<=4`。
       负数按 floor/ceil 取：`>-4.5` → `>=-4`、`<-4.5` → `<=-5`。
       恰好等于小数没有整数解，交给红字（比编一个会静默筛空的条件诚实）。 */
    if (scoreFrac) {
        const long long floorV = (v >= 0) ? v : v - 1;
        const long long ceilV = (v >= 0) ? v + 1 : v;
        if (strcmp(op, ">") == 0 || strcmp(op, ">=") == 0) { v = ceilV; op = ">="; }
        else if (strcmp(op, "<") == 0 || strcmp(op, "<=") == 0) { v = floorV; op = "<="; }
        else return false;
        if (v < -32768 || v > 32767) return false;
    }
    if (deduct) {
        if (hasOp) {
            /* 显式算子描述的是**扣掉的量**, 落到评分上要镜像翻转: 扣大于5 ⟺ 评分<-5 ·
               扣5分以下 ⟺ 评分>=-5 (曾把显式算子一律覆盖成 <=, `扣5分以下` 变 评分<=-5,
               方向整个反了 —— 与 164 行"显式算子优先"的自述口径也矛盾) */
            v = -v;
            if (strcmp(op, ">") == 0) op = "<";
            else if (strcmp(op, ">=") == 0) op = "<=";
            else if (strcmp(op, "<") == 0) op = ">";
            else if (strcmp(op, "<=") == 0) op = ">=";
            /* "=" 原样: 扣5分 = 评分恰好 -5 */
        } else { op = "<="; v = -v; }
    }
    /* `得0分` / `加0分`: 199 行已经把裸 0 定成 "=" (零分), 这一行的"没写算子就按至少"
       不能把它盖掉 —— 盖掉就出 `Score >= 0` = 全表命中, 且不红字 (2026-11-05 审计) */
    else if (add && !hasOp && v != 0) op = ">=";
    /* `N星以上` 与星词三档带对齐: 裸 `三星` = [5,10)、`五星` = >=10 (定性词表), 而
       `三星以上` 按裸数 >=3 会把一二星低档 (<5) 也圈进来 —— 两种读法相冲 (2026-11-03 审计)。
       N∈{3,4,5} + 以上/至少 一族 → 阈值抬到该星档的下沿 (3/4星→5, 5星→10; 一二星照旧裸数) */
    if (starUnit && !deduct && v >= 3 && v <= 5 && op &&
        (strcmp(op, ">=") == 0 || strcmp(op, ">") == 0)) {
        v = (v >= 5) ? 10 : 5;
        op = ">=";
    }
    pred->op = op;
    pred->v = v;
    *pos = i;
    return true;
}

/* 人话评分 → 完整 SQL。空串 = 读不懂 */
static std::string XjsNlScoreSqlMake(const char* col, const std::wstring& raw) {
    if (!col) return std::string();
    /* `评分高或评分低` / `>=5或<=0` = 两个评分谓词的 OR (2026-10-19 用户报告 P1).
       宿主链只做 AND, 拆成两颗会变成"又高又低"; 在档内拼成一条 OR 才成立。
       两侧递归走既有解析 (不含"或"就回原路径), 连接词每次切短, 不会成环。 */
    {
        const std::string HEAD = XJS_SQL_ALLTABLE " WHERE ";
        static const wchar_t* const JOIN[] = { L"或者", L"或是", L"还是", L"或", NULL };
        const std::wstring s0 = XjsNlTrim(raw);
        for (const wchar_t* const* p = JOIN; *p; p++) {
            const size_t n = wcslen(*p);
            for (size_t at = s0.find(*p); at != std::wstring::npos && at > 0; at = s0.find(*p, at + 1)) {
                const std::wstring l = XjsNlTrim(s0.substr(0, at));
                const std::wstring r = XjsNlTrim(s0.substr(at + n));
                if (l.empty() || r.empty()) continue;
                std::string L = XjsNlScoreSql(col, l), R = XjsNlScoreSql(col, r);
                if (L.compare(0, HEAD.size(), HEAD) != 0 || R.compare(0, HEAD.size(), HEAD) != 0) continue;
                L.erase(0, HEAD.size()); R.erase(0, HEAD.size());
                return HEAD + "((" + L + ") OR (" + R + "))";
            }
        }
    }
    static const wchar_t* const LABELS[] = { L"评分", L"分数", L"得分", L"星级", L"评星", NULL };
    std::wstring s = XjsNlScopeStrip(raw);
    s = XjsNlStripLeadPhrase(s);
    s = XjsNlStripLabel(s, LABELS);
    s = XjsNlStripTailPleasure(s);
    if (s.empty()) return std::string();
    /* 范围后面的"之间/范围内"是连接词不是值 */
    static const wchar_t* const RANGE_TAIL[] = { L"之间", L"范围内", L"区间", L"范围", NULL };
    for (const wchar_t* const* p = RANGE_TAIL; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > n && _wcsicmp(s.c_str() + s.size() - n, *p) == 0) { s.resize(s.size() - n); break; }
    }
    s = XjsNlTrim(s);
    if (s.empty()) return std::string();

    std::vector<XjsScorePred> preds;
    /* 先试定性词 (整串) */
    if (XjsNlScoreQual(s, &preds)) {
        std::string w;
        for (const auto& p : preds) {
            if (!w.empty()) w += " AND ";
            w += std::string(col) + " " + p.op + " " + std::to_string(p.v);
        }
        return std::string(XJS_SQL_ALLTABLE " WHERE ") + w;
    }

    /* 范围 (`5到10分` / `5-10分` / `5~10分`)：两端各解析成一个值, 出闭区间 */
    size_t sepLen = 0;
    size_t sep = XjsNlRangeSep(s, &sepLen);
    if (sep != std::wstring::npos) {
        /* `>=-10` 里的 '-' 是负号不是区间: 左半边必须真含数字才算区间 */
        bool leftNum = false;
        for (size_t k = 0; k < sep; k++) if (iswdigit(s[k]) || XjsNlIsCnNum(s[k])) { leftNum = true; break; }
        if (!leftNum) sep = std::wstring::npos;
    }
    if (sep != std::wstring::npos) {
        auto one = [&](const std::wstring& part, long long* v) -> bool {
            size_t i = 0;
            XjsScorePred p{};
            bool ap = false;
            if (!XjsScoreClause(part, &i, &p, &ap)) return false;
            XjsScoreSkipSpace(part, &i);
            if (i < part.size()) return false;
            *v = p.v;
            return true;
        };
        long long a = 0, b = 0;
        if (!one(XjsNlTrim(s.substr(0, sep)), &a) || !one(XjsNlTrim(s.substr(sep + sepLen)), &b)) return std::string();
        if (a > b) { const long long t = a; a = b; b = t; }
        return std::string(XJS_SQL_ALLTABLE " WHERE ") + col + " >= " + std::to_string(a) +
               " AND " + col + " <= " + std::to_string(b);
    }

    /* 两边夹 (`5分以上10分以下` / `扣5分以上10分以下`): 两个值各自带后置语, 都要保留。
       没有这块时 `5分以上10分以下` 会被后置语吃掉整段, 只出 `<=5` (方向反了)。
       `扣/减` 打头时管的是**整个两边夹** —— 只写在左半截时, 右半截按普通解析会变成
       对评分本身的谓词 (`10分以下` → Score<=10), 合取退成单边 `Score<=-5`, 扣 5~10 分的
       窗口少一半 (2026-11-07 修: 本分支注释本来点名的形状)。探到的 扣/减 不剥串 ——
       落空还要走下面的单值链, 剥了会改它的输入; 镜像只作用在**自己没带极性字**的那一侧 */
    bool leadDeduct = false;
    {
        size_t h = 0;
        XjsScoreSkipSpace(s, &h);
        if (h < s.size() && (s[h] == L'扣' || s[h] == L'减')) leadDeduct = true;
    }
    {
        static const wchar_t* const MIDW[] = {
            L"及以上", L"及以下", L"或以上", L"或以下", L"以上", L"以下", L"之上", L"之下",
            L"往上", L"往下", L"以内", L"以里", L"不到", L"开外", NULL };
        /* 扣分镜像: 显式算子描述的是扣掉的量 (与 XjsScoreClause 的 deduct 同一套翻转) */
        auto mirrorDeduct = [](XjsScorePred* p) {
            p->v = -p->v;
            if (strcmp(p->op, ">") == 0) p->op = "<";
            else if (strcmp(p->op, ">=") == 0) p->op = "<=";
            else if (strcmp(p->op, "<") == 0) p->op = ">";
            else if (strcmp(p->op, "<=") == 0) p->op = ">=";
            /* "=" 原样: 扣5分 = 评分恰好 -5 */
        };
        for (const wchar_t* const* mw = MIDW; *mw; mw++) {
            const size_t n = wcslen(*mw);
            const size_t at = s.find(*mw);
            if (at == std::wstring::npos || at == 0 || at + n >= s.size()) continue;
            auto oneSide = [&](const std::wstring& part, std::string* out) -> bool {
                size_t i = 0;
                XjsScorePred p{};
                bool ap = false;
                if (!XjsScoreClause(part, &i, &p, &ap)) return false;
                XjsScoreSkipSpace(part, &i);
                if (i < part.size()) return false;
                size_t ph = 0;
                XjsScoreSkipSpace(part, &ph);
                const bool partHasPol = ph < part.size() &&
                    (part[ph] == L'扣' || part[ph] == L'减' || part[ph] == L'加' || part[ph] == L'得');
                const bool mirror = leadDeduct && !partHasPol;
                if (ap) {
                    /* 约数区间镜像: [v-1, v+1] → [-(v+1), -(v-1)] */
                    if (mirror) {
                        *out = std::string(col) + " >= " + std::to_string(-(p.v + 1)) +
                               " AND " + col + " <= " + std::to_string(-(p.v - 1));
                    } else {
                        *out = std::string(col) + " >= " + std::to_string(p.v - 1) +
                               " AND " + col + " <= " + std::to_string(p.v + 1);
                    }
                } else {
                    if (mirror) mirrorDeduct(&p);
                    *out = std::string(col) + " " + p.op + " " + std::to_string(p.v);
                }
                return true;
            };
            std::string a, b;
            if (!oneSide(XjsNlTrim(s.substr(0, at + n)), &a)) continue;
            if (!oneSide(XjsNlTrim(s.substr(at + n)), &b)) continue;
            return std::string(XJS_SQL_ALLTABLE " WHERE ") + a + " AND " + b;
        }
    }

    /* 单值/多条件 (`低于5分高于3分`): 循环吃子句, 只允许"后面紧跟算子"的续句 */
    size_t pos = 0;
    std::string w;
    for (int guard = 0; guard < 8 && pos < s.size(); guard++) {
        XjsScorePred p{};
        bool approx = false;
        if (!XjsScoreClause(s, &pos, &p, &approx)) return std::string();
        if (!w.empty()) w += " AND ";
        if (approx) {
            w += std::string(col) + " >= " + std::to_string(p.v - 1) + " AND " +
                 col + " <= " + std::to_string(p.v + 1);
        } else {
            w += std::string(col) + " " + p.op + " " + std::to_string(p.v);
        }
        XjsScoreSkipSpace(s, &pos);
        if (pos >= s.size()) break;
        /* 续句必须从算子/扣减词开始, 否则是没吃掉的杂物 = 读不懂 */
        size_t used = 0;
        const bool nextOp = XjsNlOpAt(s, pos, &used) != NULL;
        const bool nextAdj = XjsScoreTailWord(s, pos, L"扣") || XjsScoreTailWord(s, pos, L"减") ||
                             XjsScoreTailWord(s, pos, L"加") || XjsScoreTailWord(s, pos, L"得");
        if (!nextOp && !nextAdj) return std::string();
    }
    if (w.empty()) return std::string();
    return std::string(XJS_SQL_ALLTABLE " WHERE ") + w;
}
std::string XjsNlScoreSql(const char* col, const std::wstring& raw) {
    /* 纯函数 (memo 机制见 xjs_nl.h) */
    std::string memo;
    if (XjsNlMemoGet("score", col, raw, &memo)) return memo;
    memo = XjsNlScoreSqlMake(col, raw);
    XjsNlMemoPut("score", col, raw, memo);
    return memo;
}
