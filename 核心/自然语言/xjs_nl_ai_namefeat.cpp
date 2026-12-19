#include "xjs_nl_crt.h"
/* xjs_nl_ai_namefeat.cpp — @一句话拆句器的文件名特征解析·行业品类词认领（自 xjs_nl_ai.cpp 拆分，契约见 xjs_nl.h） */
#include "xjs_nl_ai_int.h"

static bool XjsAiOnlyFillers(const std::wstring& raw) {
    static const wchar_t* const F[] = {
        L"的东西", L"这类", L"那种", L"这种", L"之类", L"这些", L"那些", L"文件", L"东西",
        L"开头", L"结尾", L"包含", L"含有", L"带有", L"具有", L"需要", L"只有", L"仅含",
        L"以及", L"同时", L"并且", L"而且", L"还有",
        /* `时间戳命名的` / `字母数字组成的` 尾巴上的"命名/组成"语气 (2026-12-03 语料:
           前者此前红字)。"组成"留给 XjsAiComposeSpecRe 当语义词, 这里只收纯命名后缀 */
        L"命名的", L"命名法", L"命名", L"起名的", L"起名", L"取名的", L"取名",
        /* `手机号格式` / `邮箱格式` 的 `格式`: 手机号/邮箱/日期 是特征词, 客户在说
           "这种格式的名字" (2026-12-03 语料: 残一个 `格式` 就整句红字)。
           混合类是同一个道理 (`中文和英文混合的`): 残 `混合` 落红, 其实是两条 AND */
        L"格式", L"混合的", L"混合", L"混排", L"夹杂",
        L"的", L"是", L"为", L"在", L"以", L"含", L"带", L"有", L"纯", L"全", L"都",
        L"只", L"仅", L"和", L"与", L"及", L"也", L"又", L"并", L"还", L"且", L"跟",
        /* 方位/范围修饰 (`名字中间有数字` / `名字里有数字`): 不改变"包含"语义 */
        L"中间", L"里面", L"里边", L"里头", L"其中", L"里", L"中",
        /* `字母加数字` 的 `加`: 特征之间的"加" = 和 (同族: 和/与/及/也/又/并/还/且 都在)。
           加 单字在取值里另有用法 (加分/加点), 但 OnlyFillers 只吃**残段**,
           带标签的取值不经过这里 (2026-11-03 审计) */
        L"加",
        L"、", L",", L"，", L";", L"；", L" ", L"\t", L"\r", L"\n", NULL
    };
    std::wstring s = XjsNlTrim(raw);
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = F; *p; p++) {
            const size_t n = wcslen(*p);
            const size_t at = s.find(*p);
            if (at == std::wstring::npos) continue;
            s.erase(at, n);
            cut = true;
        }
        if (!cut) break;
    }
    return XjsNlTrim(s).empty();
}
/* 逻辑词 = 这套规则表达不了的关系 (或/不是/不/但/非…): 整段不成立、回红字,
   **绝不退化成一条字面量正则** (`文件名不是数字` 不能变成正则 `不是数字`)。*/
bool XjsAiHasLogicWord(const std::wstring& s) {
    static const wchar_t* const L[] = {
        L"或者", L"或", L"没有", L"不是", L"不包含", L"不含有", L"不带", L"不含", L"不要",
        L"排除", L"非", L"但", L"却", L"除了", L"不", NULL
    };
    for (const wchar_t* const* p = L; *p; p++) if (s.find(*p) != std::wstring::npos) return true;
    return false;
}
/* 结构词残留 = 关系没剥干净 (`以pdf结尾` 里的"结尾"): 兜底成字面量只会得到一条错正则,
   宁可回红字让用户改写法 */
bool XjsAiHasStructureWord(const std::wstring& s) {
    static const wchar_t* const W[] = { L"结尾", L"开头", NULL };
    for (const wchar_t* const* p = W; *p; p++) if (s.find(*p) != std::wstring::npos) return true;
    return false;
}
/* 方位 + **字面量** (`文件名以abc开头` / `开头是报告` / `主文件名以readme开头` / `名字报告结尾`):
   规则表里只有**枚举过的特征词** (`数字开头` 一族), 用户打的具体字此前整族红字 (2026-10-22 穷举)。
   只在规则层一条都没命中之后调用, 所以现有那些手写的方位 key 行为一字不变。
   字面量里的 PCRE 元字符不转义 = 与既有字面量档同一口径 (胶囊上看得见、改得动) */
static bool XjsAiAnchorLiteralRe(const std::wstring& bodyIn, std::wstring* re, bool* headPos = NULL) {
    std::wstring b = XjsNlTrim(bodyIn);
    if (b.empty() || b.size() > 120) return false;
    auto stripCop = [](std::wstring x) {
        x = XjsNlTrim(x);
        static const wchar_t* const W[] = { L"叫做", L"叫", L"是", L"为", L"等于", L"就是", NULL };
        for (const wchar_t* const* p = W; *p; p++) {
            const size_t n = wcslen(*p);
            if (x.size() > n && _wcsnicmp(x.c_str(), *p, n) == 0) { x = XjsNlTrim(x.substr(n)); break; }
        }
        while (!x.empty() && x.back() == L'的') { x.pop_back(); x = XjsNlTrim(x); }
        return x;
    };
    auto stripPrep = [](std::wstring x) {
        x = XjsNlTrim(x);
        static const wchar_t* const W[] = { L"按照", L"是用", L"按", L"以", L"跟", L"同", L"和", L"用", NULL };
        for (const wchar_t* const* p = W; *p; p++) {
            const size_t n = wcslen(*p);
            if (x.size() > n && _wcsnicmp(x.c_str(), *p, n) == 0) { x = XjsNlTrim(x.substr(n)); break; }
        }
        return x;
    };
    auto hasPos = [](const std::wstring& x) {
        for (const wchar_t* const* p = XJS_AI_NAME_HEAD_FORMS; *p; p++)
            if (x.find(*p) != std::wstring::npos) return true;
        for (const wchar_t* const* p = XJS_AI_NAME_TAIL_FORMS; *p; p++)
            if (x.find(*p) != std::wstring::npos) return true;
        return false;
    };
    auto take = [&](const wchar_t* const* forms, bool head, bool prefix) -> bool {
        for (const wchar_t* const* p = forms; *p; p++) {
            const size_t n = wcslen(*p);
            if (b.size() <= n) continue;
            const bool hit = prefix ? (_wcsnicmp(b.c_str(), *p, n) == 0)
                                    : (_wcsicmp(b.c_str() + b.size() - n, *p) == 0);
            if (!hit) continue;
            const std::wstring before = XjsNlTrim(b.substr(0, b.size() - n));
            std::wstring lit = prefix ? stripCop(b.substr(n)) : stripCop(stripPrep(before));
            if (lit.empty() || hasPos(lit)) continue;
            /* `开头是X` 的 X 是用户写的**字面量**, 不是正则片段 —— 先转义再贴锚 (见 XjsAiLitEsc) */
            const std::wstring litRe = XjsAiLitEsc(lit);
            *re = head ? XjsAiReAtHead(litRe) : XjsAiReAtTail(litRe);
            /* `开头是X` (方位在前) 与 `以X开头` (写了引导介词) 都是**明说的方位锚** = 不必再有档位标签;
               裸 `X开头` 那一形后面可能站着档位词 (`扩展名以a开头` 剥了 `以` 才算), 交给调用方判 */
            if (headPos) *headPos = prefix || before != stripPrep(before);
            return true;
        }
        return false;
    };
    return take(XJS_AI_NAME_HEAD_FORMS, true, true) || take(XJS_AI_NAME_TAIL_FORMS, false, true) ||
           take(XJS_AI_NAME_HEAD_FORMS, true, false) || take(XJS_AI_NAME_TAIL_FORMS, false, false);
}
/* 正文的方位锚碰上"取值本身就是方位词" (`正文以结束结尾` / `正文结尾是结束`):
   普通锚点函数把 `结束` 当成方位词跳过，整句落红；这两形在正文档是明确的
   "结尾是『结束』这两个字"，按字面量锚定。只认单字面量 = 方位词本身，别扩宽。 */
static bool XjsAiContentStructAnchor(const std::wstring& bodyIn, std::wstring* re) {
    const std::wstring b = XjsNlTrim(bodyIn);
    if (b.empty() || b.size() > 40) return false;
    auto isStruct = [](const std::wstring& v) {
        return v == L"开头" || v == L"打头" || v == L"开始" || v == L"起始" ||
               v == L"结尾" || v == L"末尾" || v == L"收尾" || v == L"结束";
    };
    static const wchar_t* const TAILPOS[] = { L"结尾", L"末尾", L"收尾", L"结束", NULL };
    static const wchar_t* const HEADPOS[] = { L"开头", L"打头", L"开始", L"起始", NULL };
    for (const wchar_t* const* p = TAILPOS; *p; p++) {
        const std::wstring pre = std::wstring(*p) + L"是";
        if (b.rfind(pre, 0) == 0) {
            const std::wstring v = XjsNlTrim(b.substr(pre.size()));
            if (isStruct(v)) { *re = XjsAiReAtTail(XjsAiLitEsc(v)); return true; }
        }
    }
    for (const wchar_t* const* p = HEADPOS; *p; p++) {
        const std::wstring pre = std::wstring(*p) + L"是";
        if (b.rfind(pre, 0) == 0) {
            const std::wstring v = XjsNlTrim(b.substr(pre.size()));
            if (isStruct(v)) { *re = XjsAiReAtHead(XjsAiLitEsc(v)); return true; }
        }
    }
    for (const wchar_t* const* p = TAILPOS; *p; p++) {
        const size_t n = wcslen(*p);
        if (b.size() <= n || b.compare(b.size() - n, n, *p) != 0) continue;
        const std::wstring v = XjsNlTrim(b.substr(0, b.size() - n));
        if (isStruct(v)) { *re = XjsAiReAtTail(XjsAiLitEsc(v)); return true; }
    }
    for (const wchar_t* const* p = HEADPOS; *p; p++) {
        const size_t n = wcslen(*p);
        if (b.size() <= n || b.compare(b.size() - n, n, *p) != 0) continue;
        const std::wstring v = XjsNlTrim(b.substr(0, b.size() - n));
        if (isStruct(v)) { *re = XjsAiReAtHead(XjsAiLitEsc(v)); return true; }
    }
    return false;
}
/* 位置序数 (`文件名第3个字符是A` / `第三个字是B` / `第5位是x`): `^..A` 那一族。
   首字母族 (`XjsAiFirstLetterSpan`) 只认第 1 位, 第 N 位此前没有出口 —— 规则层
   无命中后落成 NAME[第3个字符是A] 的恒空字面量且不红字 (2026-11-13 审计)。
   只收 正面 + 单字值 + "第N个字符/字/位 是" 这一窄形; `不是`/`第N位开始是` 等
   变体不猜 (含逻辑词的早在逻辑闸红字)。数字可 ASCII 可中文 (第3/第三)。 */
static bool XjsAiPositionCharRe(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    if (b.empty() || b.size() > 40 || b[0] != L'第') return false;
    while (!b.empty() && b.back() == L'的') { b.pop_back(); b = XjsNlTrim(b); }   /* 尾助词 */
    if (b.empty()) return false;
    size_t i = 1;
    long long n = -1;
    {
        size_t j = i;
        while (j < b.size() && b[j] >= L'0' && b[j] <= L'9') j++;
        if (j > i) { n = _wtol(b.substr(i, j - i).c_str()); i = j; }
        else {
            size_t j2 = i;
            while (j2 < b.size() && XjsNlIsCnNum(b[j2])) j2++;
            long long cn = 0;
            if (j2 == i || !XjsNlCnNumRun(b.substr(i, j2 - i), &cn)) return false;
            n = cn;
            i = j2;
        }
    }
    if (n < 1 || n > 20) return false;
    static const wchar_t* const UNIT[] = { L"个字符", L"个字", L"位", NULL };
    bool hitU = false;
    for (const wchar_t* const* p = UNIT; *p; p++) {
        const size_t un = wcslen(*p);
        if (b.compare(i, un, *p) == 0) { i += un; hitU = true; break; }
    }
    if (!hitU) return false;
    /* 系词 (`是/为/叫/等于`) 任意一个, 只剥一层 */
    static const wchar_t* const COPS[] = { L"等于", L"是", L"为", L"叫", NULL };
    for (const wchar_t* const* p = COPS; *p; p++) {
        const size_t cn2 = wcslen(*p);
        if (b.compare(i, cn2, *p) == 0) { i += cn2; break; }
    }
    if (i >= b.size()) return false;
    const std::wstring v = b.substr(i);
    if (v.size() != 1 || v[0] == L'的') return false;    /* 只收单字值 */
    *re = L"^" + std::wstring((size_t)(n - 1), L'.') + XjsAiLitEsc(v);
    return true;
}
/* ==================== 文件名特征的"字符词"事实源 ==================== */
/* 一条描述里说"数字/字母/中文/下划线…"时, 位置档 (`第3位是字母`)、数量档 (`只有一个点`)、
   组成档 (`由字母和数字组成`) 三处都要把同一个词换成同一段字符类。三处各抄一张表 = 迟早
   你说"短横线"我只认"横杠" (2026-12-03 用户语料实测: `以短横线开头` 曾被锚成字面量
   `^短横线`)。所以字符词只在这里登记一份; 正则里的字符类同时供三类拼装使用。 */
struct XjsAiCharWord { const wchar_t* key; const wchar_t* re; const wchar_t* cls; };
static const XjsAiCharWord XJS_AI_CHAR_WORDS[] = {
    { L"特殊字符", L"[^0-9A-Za-z\\p{sc:Han}]", L"" },   /* 取反类, 只做单字/包含, 不参与并集 */
    { L"特殊符号", L"[^0-9A-Za-z\\p{sc:Han}]", L"" },
    { L"英文字母", L"[A-Za-z]", L"A-Za-z" },
    { L"大写字母", L"[A-Z]", L"A-Z" },
    { L"小写字母", L"[a-z]", L"a-z" },
    { L"省略号", L"[…⋯]", L"…⋯" },
    { L"…", L"[…]", L"…" }, { L"⋯", L"[⋯]", L"⋯" },
    { L"中文数字", L"[零〇一二三四五六七八九十百千万亿两]", L"零〇一二三四五六七八九十百千万亿两" },
    { L"数字", L"[0-9]", L"0-9" },
    { L"字母", L"[A-Za-z]", L"A-Za-z" },
    { L"英文", L"[A-Za-z]", L"A-Za-z" },
    { L"中文", L"\\p{sc:Han}", L"\\p{sc:Han}" },
    { L"汉字", L"\\p{sc:Han}", L"\\p{sc:Han}" },
    { L"汉文", L"\\p{sc:Han}", L"\\p{sc:Han}" },
    { L"大写", L"[A-Z]", L"A-Z" },
    { L"小写", L"[a-z]", L"a-z" },
    { L"空格", L"[ ]", L" " },
    { L"下划线", L"[_]", L"_" },
    { L"底线", L"[_]", L"_" },
    { L"短横线", L"[-]", L"\\-" },
    { L"破折号", L"[-]", L"\\-" },
    { L"连字符", L"[-]", L"\\-" },
    { L"横杠", L"[-]", L"\\-" },
    { L"减号", L"[-]", L"\\-" },
    { L"井字号", L"[#＃]", L"#＃" },
    { L"井号", L"[#＃]", L"#＃" },
    { L"#符号", L"[#＃]", L"#＃" },
    { L"井号符号", L"[#＃]", L"#＃" },
    /* 裸符号: `文件名结尾有@` 曾把 `有@` 整串当字面量 (`有@$`), 因为此处没有 `@` 这一项;
       `含and符号` 同病 (搜 "and符号" 四个字, 恒空)。`符号` 后缀形最长优先, 裸符号作兜底 */
    { L"#", L"[#＃]", L"#＃" },
    { L"＃", L"[#＃]", L"#＃" },
    { L"艾特号", L"[@＠]", L"@＠" },
    { L"at号", L"[@＠]", L"@＠" },
    { L"@符号", L"[@＠]", L"@＠" },
    { L"at符号", L"[@＠]", L"@＠" },
    { L"@", L"[@＠]", L"@＠" },
    { L"＠", L"[@＠]", L"@＠" },
    { L"and符号", L"[&＆]", L"&＆" },
    { L"AND符号", L"[&＆]", L"&＆" },
    { L"&符号", L"[&＆]", L"&＆" },
    { L"＆符号", L"[&＆]", L"&＆" },
    { L"&", L"[&＆]", L"&＆" },
    { L"句点", L"[.]", L"." },
    { L"圆点", L"[.]", L"." },
    { L"点号", L"[.]", L"." },
    { L"点", L"[.]", L"." },
    { L"符号", L"[^0-9A-Za-z\\p{sc:Han}]", L"" },
    { NULL, NULL, NULL }
};
/* 在 s 的 pos 处认最长的字符词; 回词长与两套正则 (re 单字 / cls 并集用) */
static bool XjsAiCharWordAt(const std::wstring& s, size_t pos, size_t* len,
                            std::wstring* re, std::wstring* cls) {
    const XjsAiCharWord* best = NULL;
    size_t bestLen = 0;
    for (const auto* w = XJS_AI_CHAR_WORDS; w->key; w++) {
        const size_t n = wcslen(w->key);
        if (pos + n > s.size() || s.compare(pos, n, w->key) != 0) continue;
        if (n > bestLen) { best = w; bestLen = n; }
    }
    if (!best) return false;
    *len = bestLen;
    *re = best->re;
    *cls = best->cls;
    return true;
}
static std::wstring XjsAiDots(size_t n) { return std::wstring(n, L'.'); }
static std::wstring XjsAiClassRe(const std::wstring& re, const std::wstring& cls, bool neg) {
    if (!neg) return re;
    if (cls.empty()) return std::wstring();
    return L"[^" + cls + L"]";
}
/* 取 1..99 的序数 (`3` / `三` / `十二`), 可带 `第` 与 `个/位` 单位 */
static bool XjsAiTakeOrdinal(const std::wstring& s, size_t* pos, long long* n) {
    size_t p = *pos;
    if (p < s.size() && s[p] == L'第') p++;
    const size_t st = p;
    while (p < s.size() && (iswdigit(s[p]) || XjsNlIsCnNum(s[p]))) p++;
    if (p == st) return false;
    long long v = 0;
    if (!XjsNlCnNum(s.substr(st, p - st), &v) || v < 1 || v > 99) return false;
    *pos = p;
    *n = v;
    return true;
}
static void XjsAiSkipOrdinalUnit(const std::wstring& s, size_t* pos) {
    static const wchar_t* const UNIT[] = { L"个字符", L"个字", L"个位", L"字符", L"位", L"字", L"个", NULL };
    for (const wchar_t* const* u = UNIT; *u; u++) {
        const size_t n = wcslen(*u);
        if (s.compare(*pos, n, *u) == 0) { *pos += n; return; }
    }
}
static void XjsAiSkipCop(const std::wstring& s, size_t* pos) {
    static const wchar_t* const COP[] = { L"等于", L"是", L"为", L"叫", NULL };
    for (const wchar_t* const* c = COP; *c; c++) {
        const size_t n = wcslen(*c);
        if (s.compare(*pos, n, *c) == 0) { *pos += n; return; }
    }
}
/* 位置档 (**整句只描述"第几位是什么"**): `第3个字符是数字` / `第二个字不是字母` /
   `第4位开始都是数字` / `最后一个字符是数字` / `倒数第二位是字母` / `最后三位是数字`
   / `数字在第三位`。2026-12-03 语料: 这些此前整族红字或落成字面量 (`第二个字符`)。
   **必须排在否定词剥离之前** (`第二个字符不是数字` 的 不是 是位置档的一部分, 先被
   XjsAiNegHead 吃掉就退化成"整名不含数字" —— 语义从"这一位"扩到"整个名字")。
   只认整句吃完的形状; 带逻辑连词/其它特征的句子交回上层, 不在这里猜。 */
static bool XjsAiPositionSpecRe(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 80) return false;
    auto tailOk = [&](size_t p) {
        std::wstring t = XjsNlTrim(b.substr(p));
        if (!t.empty() && t[0] == L'上') t = XjsNlTrim(t.substr(1));
        return t.empty() || t == L"的";
    };
    /* ⓪-a 开头和/或结尾是X: `开头和结尾都是数字` = 首尾各一颗 (不是整名都是数字);
       `开头或结尾是数字` = 任一端即可, 用一条正则的或分支表达 (条件之间是 AND, 不能拆两颗)。
       此前前者被整名档读成 `^[0-9]+$`, 后者整句红字 (2026-12-03 语料)。 */
    if (b.compare(0, 2, L"开头") == 0) {
        size_t p = 2;
        int joiner = 0;                       /* 1=和(两端都要) 2=或(任一端) */
        if (b.compare(p, 1, L"和") == 0 || b.compare(p, 1, L"与") == 0 || b.compare(p, 1, L"跟") == 0) {
            joiner = 1; p += 1;
        } else if (b.compare(p, 2, L"或者") == 0) {
            joiner = 2; p += 2;
        } else if (b.compare(p, 2, L"还是") == 0) {
            joiner = 2; p += 2;
        } else if (b.compare(p, 1, L"或") == 0) {
            joiner = 2; p += 1;
        }
        if (joiner && b.compare(p, 2, L"结尾") == 0) {
            p += 2;
            static const wchar_t* const COP3[] = { L"都是", L"全是", L"均为", L"是", L"为", NULL };
            for (const wchar_t* const* c = COP3; *c; c++) {
                const size_t cn = wcslen(*c);
                if (b.compare(p, cn, *c) == 0) { p += cn; break; }
            }
            size_t l = 0;
            std::wstring cre, cls;
            if (XjsAiCharWordAt(b, p, &l, &cre, &cls) && tailOk(p + l)) {
                if (joiner == 1) *re = L"^" + cre + L".*" + cre + L"$";
                else *re = L"(?:^" + cre + L")|(?:" + cre + L"$)";
                return true;
            }
        }
    }
    /* ⓪ 开头有/是/为/带 X、结尾有/是/为/带 X: `文件名开头有空格` / `结尾是一个点`。
       这些此前被规则层读成"包含空格/点" (` `), 方位词整个丢掉 —— 数量/位置都变了。
       一句话里**两头都点** (`开头有数字结尾有字母`) 时合成一条 `^A.*B$` —— 拆成两条
       是同一语义 (AND), 但单条正则不依赖链上顺序, 读数更稳 (2026-12-03 语料)。 */
    {
        static const struct { const wchar_t* w; bool head; } SIDE[] = {
            { L"开头", true }, { L"开始", true }, { L"打头", true },
            { L"结尾", false }, { L"末尾", false }, { L"收尾", false }, { L"结束", false }, { NULL, false }
        };
        static const wchar_t* const HAS[] = {
            L"带有", L"包含有", L"包含", L"含有", L"有", L"是", L"为", L"带", NULL };
        /* 在 at 处认 `<方位><关系词><字符词>`, 回方位/单字正则/吃完位置 */
        auto parseSide = [&](size_t at, bool* head, std::wstring* cre, size_t* end) {
            for (const auto* s = SIDE; s->w; s++) {
                const size_t sn = wcslen(s->w);
                if (b.compare(at, sn, s->w) != 0) continue;
                size_t p = at + sn;
                for (const wchar_t* const* h = HAS; *h; h++) {
                    const size_t n = wcslen(*h);
                    if (b.compare(p, n, *h) == 0) { p += n; break; }
                }
                size_t l = 0;
                std::wstring cls;
                if (!XjsAiCharWordAt(b, p, &l, cre, &cls)) continue;
                *head = s->head;
                *end = p + l;
                return true;
            }
            return false;
        };
        bool h1 = false, h2 = false;
        std::wstring c1, c2;
        size_t e1 = 0, e2 = 0;
        if (parseSide(0, &h1, &c1, &e1)) {
            if (tailOk(e1)) {
                *re = h1 ? (L"^" + c1) : (c1 + L"$");
                return true;
            }
            if (parseSide(e1, &h2, &c2, &e2) && e2 == b.size() && h1 != h2) {
                *re = h1 ? (L"^" + c1 + L".*" + c2 + L"$") : (L"^" + c2 + L".*" + c1 + L"$");
                return true;
            }
        }
    }
    /* ⓪-b 中间有/是/包含 X (`文件名中间有横杠` / `中间是数字` / `中间有两个点`):
       "中间" = 两侧都至少有一个字符, 即不在首位也不在末位 → `^.+X{q}.+$`。
       此前整族退化成"包含" (`-` / `[0-9]`), 首尾也放行 —— 方位词丢失 (2026-12-03 语料)。 */
    if (b.compare(0, 2, L"中间") == 0) {
        size_t p = 2;
        static const wchar_t* const HAS2[] = {
            L"包含有", L"包含", L"含有", L"有", L"是", L"为", L"带有", L"带", NULL };
        for (const wchar_t* const* h = HAS2; *h; h++) {
            const size_t n = wcslen(*h);
            if (b.compare(p, n, *h) == 0) { p += n; break; }
        }
        long long q = 1;
        size_t save = p;
        if (XjsAiTakeOrdinal(b, &p, &q)) {
            XjsAiSkipOrdinalUnit(b, &p);
            if (p < b.size() && b[p] == L'个') p++;
        } else { p = save; }
        size_t l = 0;
        std::wstring cre, cls;
        if (q >= 1 && q <= 20 && XjsAiCharWordAt(b, p, &l, &cre, &cls) && tailOk(p + l)) {
            *re = L"^.+" + cre + (q == 1 ? std::wstring() : L"{" + std::to_wstring(q) + L"}") + L".+$";
            return true;
        }
    }
    /* ①-b 第A到/至/~/－B位 [都是] X: `第2到第4位是数字` → `^.[0-9]{3}`。
       区间此前整族红字或落字面量 (2026-12-03 语料)。只认 A<B<=99, 单位可省。 */
    {
        size_t p = 0;
        long long a = 0, z = 0;
        if (XjsAiTakeOrdinal(b, &p, &a)) {
            XjsAiSkipOrdinalUnit(b, &p);
            size_t q = p;
            static const wchar_t* const RANGE[] = { L"到", L"至", L"~", L"～", L"－", L"-", NULL };
            bool hit = false;
            for (const wchar_t* const* r = RANGE; *r; r++) {
                const size_t rn = wcslen(*r);
                if (b.compare(q, rn, *r) == 0) { q += rn; hit = true; break; }
            }
            if (hit && XjsAiTakeOrdinal(b, &q, &z)) {
                XjsAiSkipOrdinalUnit(b, &q);
                bool neg = false;
                if (b.compare(q, 2, L"不是") == 0 || b.compare(q, 2, L"不为") == 0) { neg = true; q += 2; }
                else {
                    static const wchar_t* const COP2[] = { L"都是", L"全是", L"均为", L"都为", L"是", L"为", NULL };
                    for (const wchar_t* const* c = COP2; *c; c++) {
                        const size_t cn = wcslen(*c);
                        if (b.compare(q, cn, *c) == 0) { q += cn; break; }
                    }
                }
                size_t l = 0;
                std::wstring cre, cls;
                if (a >= 1 && z >= a && XjsAiCharWordAt(b, q, &l, &cre, &cls) && tailOk(q + l)) {
                    std::wstring one = XjsAiClassRe(cre, cls, neg);
                    if (!one.empty()) {
                        *re = L"^" + XjsAiDots((size_t)(a - 1)) + one + L"{" + std::to_wstring(z - a + 1) + L"}";
                        return true;
                    }
                }
            }
        }
    }
    /* ①-c 前N位/前N个字符 [都是] X → `^Class{N}`;  后N位/后N个字符 → `Class{N}$`。
       `前三位是字母` / `后三位是数字` 此前整句红字 (2026-12-03 语料)。
       一句话两头各点一段 (`前两位是数字后两位是字母`) 时合成 `^A{N}.*B{M}$` —— 只认
       一头一类且两侧朝向相反; 同头的两截互相矛盾 (长度都说不清), 不猜。 */
    {
        static const struct { const wchar_t* w; bool head; } SIDE2[] = {
            { L"前面", true }, { L"前", true }, { L"后面", false }, { L"后", false }, { NULL, false }
        };
        auto parseSide = [&](size_t at, bool* head, std::wstring* one, size_t* end) {
            for (const auto* sd = SIDE2; sd->w; sd++) {
                const size_t sn = wcslen(sd->w);
                if (b.compare(at, sn, sd->w) != 0) continue;
                size_t p = at + sn;
                long long n = 0;
                if (!XjsAiTakeOrdinal(b, &p, &n)) continue;
                XjsAiSkipOrdinalUnit(b, &p);
                bool neg = false;
                if (b.compare(p, 2, L"不是") == 0 || b.compare(p, 2, L"不为") == 0) { neg = true; p += 2; }
                else {
                    static const wchar_t* const COP2[] = { L"都是", L"全是", L"均为", L"都为", L"是", L"为", NULL };
                    for (const wchar_t* const* c = COP2; *c; c++) {
                        const size_t cn = wcslen(*c);
                        if (b.compare(p, cn, *c) == 0) { p += cn; break; }
                    }
                }
                size_t l = 0;
                std::wstring cre, cls;
                if (!XjsAiCharWordAt(b, p, &l, &cre, &cls)) continue;
                std::wstring q = XjsAiClassRe(cre, cls, neg);
                if (q.empty()) continue;
                *head = sd->head;
                *one = q + L"{" + std::to_wstring(n) + L"}";
                *end = p + l;
                return true;
            }
            return false;
        };
        bool h1 = false, h2 = false;
        std::wstring o1, o2;
        size_t e1 = 0, e2 = 0;
        if (parseSide(0, &h1, &o1, &e1)) {
            if (tailOk(e1)) {
                *re = h1 ? (L"^" + o1) : (o1 + L"$");
                return true;
            }
            if (parseSide(e1, &h2, &o2, &e2) && e2 == b.size() && h1 != h2) {
                *re = h1 ? (L"^" + o1 + L".*" + o2 + L"$") : (L"^" + o2 + L".*" + o1 + L"$");
                return true;
            }
        }
    }
    /* ① 最后 / 最后一个 / 最后三位 / 最后一位不是X */
    if (b.compare(0, 2, L"最后") == 0) {
        size_t p = 2;
        long long n = 1;
        if (b.compare(p, 2, L"一个") == 0) p += 2;
        else if (p < b.size() && (iswdigit(b[p]) || XjsNlIsCnNum(b[p]))) {
            if (!XjsAiTakeOrdinal(b, &p, &n)) return false;
        }
        if (!XjsAiTakeOrdinal(b, &p, &n)) { /* 上面已取过; 这里允许 最后第3位 */ }
        XjsAiSkipOrdinalUnit(b, &p);
        bool neg = false;
        if (b.compare(p, 2, L"不是") == 0 || b.compare(p, 2, L"不为") == 0) { neg = true; p += 2; }
        else XjsAiSkipCop(b, &p);
        std::wstring cre;
        size_t l = 0;
        std::wstring cls;
        if (XjsAiCharWordAt(b, p, &l, &cre, &cls) && tailOk(p + l)) {
            std::wstring one = XjsAiClassRe(cre, cls, neg);
            if (one.empty()) return false;
            *re = (n == 1 ? one : one + L"{" + std::to_wstring(n) + L"}") + L"$";
            return true;
        }
        return false;
    }
    /* ② 倒数第N位 / 倒数N位 */
    if (b.compare(0, 2, L"倒数") == 0) {
        size_t p = 2;
        long long n = 0;
        if (!XjsAiTakeOrdinal(b, &p, &n)) return false;
        XjsAiSkipOrdinalUnit(b, &p);
        bool neg = false;
        if (b.compare(p, 2, L"不是") == 0 || b.compare(p, 2, L"不为") == 0) { neg = true; p += 2; }
        else XjsAiSkipCop(b, &p);
        size_t l = 0;
        std::wstring cre, cls;
        if (!XjsAiCharWordAt(b, p, &l, &cre, &cls) || !tailOk(p + l)) return false;
        std::wstring one = XjsAiClassRe(cre, cls, neg);
        if (one.empty()) return false;
        *re = one + XjsAiDots((size_t)(n - 1)) + L"$";
        return true;
    }
    /* ③ 第N(位|个字符) [开始[都是]|不是|是] X;  也收 `从第N位开始是X`。
       **必须带 `第`**: 裸序数 (`两个汉字`) 是数量档, 不是"第2位" (2026-12-03 语料:
       放宽成可选 第 后, `两个汉字` 被读成 `^.\p{sc:Han}` —— 位置档抢了数量档)。 */
    {
        size_t p = 0;
        if (b.compare(0, 1, L"从") == 0) p = 1;
        long long n = 0;
        if (p < b.size() && b[p] == L'第' && XjsAiTakeOrdinal(b, &p, &n)) {
            XjsAiSkipOrdinalUnit(b, &p);
            if (p < b.size() && b[p] == L'上') p++;
            bool neg = false, fromHere = false;
            static const wchar_t* const START[] = {
                L"开始都是", L"开始全是", L"开始是", L"开始为", L"起都是", L"起全是", L"起是", L"起为",
                L"开始", L"起", NULL };
            for (const wchar_t* const* w = START; *w; w++) {
                const size_t wn = wcslen(*w);
                if (b.compare(p, wn, *w) != 0) continue;
                fromHere = true;
                p += wn;
                if (wcschr(*w, L'是') == NULL && wcschr(*w, L'为') == NULL)
                    XjsAiSkipCop(b, &p);
                break;
            }
            if (!fromHere) {
                if (b.compare(p, 2, L"不是") == 0 || b.compare(p, 2, L"不为") == 0) { neg = true; p += 2; }
                else XjsAiSkipCop(b, &p);
            }
            size_t l = 0;
            std::wstring cre, cls;
            if (!XjsAiCharWordAt(b, p, &l, &cre, &cls) || !tailOk(p + l)) return false;
            std::wstring one = XjsAiClassRe(cre, cls, neg);
            if (one.empty()) return false;
            std::wstring head = XjsAiDots((size_t)(n - 1));
            if (fromHere) *re = L"^" + head + one + L"+$";
            else *re = L"^" + head + one;
            return true;
        }
    }
    /* ④ 开头第N位是X / 开头N位是X (前者是"第N位", 后者是"前N位都是") */
    if (b.compare(0, 2, L"开头") == 0) {
        size_t p = 2;
        const bool hadDi = b.compare(p, 1, L"第") == 0;
        long long n = 0;
        if (!XjsAiTakeOrdinal(b, &p, &n)) return false;
        XjsAiSkipOrdinalUnit(b, &p);
        static const wchar_t* const COP2[] = { L"都是", L"全是", L"均为", L"都为", L"是", L"为", L"等于", L"叫", NULL };
        for (const wchar_t* const* c = COP2; *c; c++) {
            const size_t cn = wcslen(*c);
            if (b.compare(p, cn, *c) == 0) { p += cn; break; }
        }        size_t l = 0;
        std::wstring cre, cls;
        if (!XjsAiCharWordAt(b, p, &l, &cre, &cls) || !tailOk(p + l)) return false;
        if (hadDi) *re = L"^" + XjsAiDots((size_t)(n - 1)) + cre;
        else *re = L"^" + cre + L"{" + std::to_wstring(n) + L"}";
        return true;
    }
    /* ⑤ `数字在第三位` / `字母必须排在第2位` */
    {
        size_t l = 0;
        std::wstring cre, cls;
        if (XjsAiCharWordAt(b, 0, &l, &cre, &cls)) {
            size_t p = l;
            static const wchar_t* const PRE[] = {
                L"必须排在", L"必须排", L"必须", L"应该排", L"应该", L"要排", L"要",
                L"位于", L"出现", L"排", L"放", L"在", NULL };
            for (const wchar_t* const* w = PRE; *w; w++) {
                const size_t n = wcslen(*w);
                if (b.compare(p, n, *w) == 0) { p += n; break; }
            }
            long long n = 0;
            if (XjsAiTakeOrdinal(b, &p, &n)) {
                XjsAiSkipOrdinalUnit(b, &p);
                if (tailOk(p)) { *re = L"^" + XjsAiDots((size_t)(n - 1)) + cre; return true; }
            }
        }
    }
    /* ⑥ 第N位是<b>字面单字</b> (第5位是A): 字符词没认出来才轮到它。
       **必须带 `第`**: 裸序数 (`两个a` = 含两个 a) 是数量档, 不是"第2位是a"。 */
    {
        size_t p = 0;
        if (b.compare(0, 1, L"从") == 0) p = 1;
        long long n = 0;
        if (p < b.size() && b[p] == L'第' && XjsAiTakeOrdinal(b, &p, &n)) {
            XjsAiSkipOrdinalUnit(b, &p);
            XjsAiSkipCop(b, &p);
            if (p < b.size()) {
                std::wstring t = XjsNlTrim(b.substr(p));
                if (t.size() == 1) {
                    *re = L"^" + XjsAiDots((size_t)(n - 1)) + XjsAiLitEsc(t);
                    return true;
                }
            }
        }
    }
    return false;
}
/* 数量档 (**整句只描述"有几个某符号"**): `只有一个点` / `没有点` / `有两个空格` /
   `至少三个下划线` / `最多两个横杠` / `一个点都没有`。2026-12-03 语料: 这些此前全落成
   字面量 (胶囊里就是"只有一个点"六个字, 恒空)。按符号的真实字符集生成"正好 N 个"的
   正则; `至少/最多/多个` 出量词。点/空格/下划线/横杠/井号/at 号都走同一张符号表。 */
struct XjsAiSymWord { const wchar_t* key; const wchar_t* cls; bool classWord; };
static const XjsAiSymWord XJS_AI_SYM_WORDS[] = {
    { L"井字号", L"#＃", false }, { L"井号", L"#＃", false },
    { L"艾特号", L"@＠", false }, { L"at号", L"@＠", false }, { L"@", L"@＠", false },
    { L"句点", L".", false }, { L"圆点", L".", false }, { L"点号", L".", false }, { L"点", L".", false },
    { L"空格", L" ", false }, { L"下划线", L"_", false }, { L"底线", L"_", false },
    { L"短横线", L"\\-", false }, { L"破折号", L"\\-", false }, { L"连字符", L"\\-", false }, { L"横杠", L"\\-", false },
    { L"省略号", L"…⋯", false }, { L"…", L"…", false }, { L"⋯", L"⋯", false },
    /* 字符类计数 (`两个汉字` / `至少两个数字` / `最多三个字母`): 与符号同一套拼装,
       整名口径。恰好 1 个的整名语义归 OneCharSpecRe (`只有一个数字` = 名字就一个数字),
       这里只收 >=2 / 至少 / 最多 / 零 形, 不改旧口径。 */
    { L"大写字母", L"A-Z", true }, { L"小写字母", L"a-z", true },
    { L"英文字母", L"A-Za-z", true }, { L"字母", L"A-Za-z", true }, { L"英文", L"A-Za-z", true },
    { L"汉字", L"\\p{sc:Han}", true }, { L"中文", L"\\p{sc:Han}", true }, { L"汉文", L"\\p{sc:Han}", true },
    { L"数字", L"0-9", true },
    { NULL, NULL, false }
};
static bool XjsAiSymWordAt(const std::wstring& s, size_t pos, size_t* len, std::wstring* cls,
                           bool* classWord = NULL) {
    const XjsAiSymWord* best = NULL;
    size_t bestLen = 0;
    for (const auto* w = XJS_AI_SYM_WORDS; w->key; w++) {
        const size_t n = wcslen(w->key);
        if (pos + n > s.size() || s.compare(pos, n, w->key) != 0) continue;
        if (n > bestLen) { best = w; bestLen = n; }
    }
    if (!best) return false;
    *len = bestLen;
    *cls = best->cls;
    if (classWord) *classWord = best->classWord;
    return true;
}
static bool XjsAiSymbolCountSpecRe(const std::wstring& bodyIn, std::wstring* re,
                                   bool pairCtx = false) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 60) return false;
    size_t p = 0;
    bool softOnly = false;      /* 只有/仅有/正好 = 精确 N, 不是"包含 N 个" */
    static const wchar_t* const LEAD[] = {
        L"只有", L"仅有", L"只剩下", L"只剩", L"只留下", L"只留", L"正好", L"恰好", L"刚好", NULL };
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* w = LEAD; *w; w++) {
            const size_t n = wcslen(*w);
            if (b.compare(p, n, *w) == 0) { p += n; softOnly = true; cut = true; break; }
        }
        if (!cut) break;
    }
    /* 关系词: 有/包含/含有/带有/带/是/为 都只是语气 */
    static const wchar_t* const REL[] = {
        L"包含有", L"包含", L"含有", L"带有", L"带", L"有", L"是", L"为", NULL };
    bool cutRel = true;
    while (cutRel) {
        cutRel = false;
        for (const wchar_t* const* w = REL; *w; w++) {
            const size_t n = wcslen(*w);
            if (b.compare(p, n, *w) == 0) { p += n; cutRel = true; break; }
        }
    }
    /* 零个: `没有点` / `不含下划线` / `不带横杠` */
    {
        static const wchar_t* const ZERO[] = {
            L"没有任何", L"没有", L"不含", L"不包含", L"不带", L"无", L"零个", L"0个", NULL };
        for (const wchar_t* const* w = ZERO; *w; w++) {
            const size_t n = wcslen(*w);
            if (b.compare(p, n, *w) != 0) continue;
            size_t sl = 0;
            std::wstring sc;
            if (!XjsAiSymWordAt(b, p + n, &sl, &sc)) return false;
            const std::wstring rest = XjsNlTrim(b.substr(p + n + sl));
            if (!rest.empty() && rest != L"都没有" && rest != L"没有") return false;
            *re = L"^[^" + sc + L"]*$";
            return true;
        }
    }
    /* 后置形: `一个点都没有` / `点都没有` / `一个数字都没有` */
    {
        size_t q = 0;
        long long dummy = 0;
        bool hadOne = XjsAiTakeOrdinal(b, &q, &dummy) && dummy == 1;
        if (!hadOne) q = 0;
        else {
            XjsAiSkipOrdinalUnit(b, &q);
            if (q < b.size() && b[q] == L'个') q++;
        }
        size_t sl = 0;
        std::wstring sc;
        if (XjsAiSymWordAt(b, q, &sl, &sc)) {
            const std::wstring tail = XjsNlTrim(b.substr(q + sl));
            if (tail == L"都没有" || tail == L"没有" || tail == L"都没") {
                *re = L"^[^" + sc + L"]*$";
                return true;
            }
        }
    }
    int mode = 0;               /* 0 正好 N; 1 至少 N; 2 最多 N; 3 多个 (>=2) */
    long long n = 0;
    static const struct { const wchar_t* w; int mode; } QOP[] = {
        { L"不少于", 1 }, { L"不低于", 1 }, { L"至少", 1 }, { L"最少", 1 },
        { L"不超过", 2 }, { L"不多于", 2 }, { L"至多", 2 }, { L"最多", 2 },
        { L"很多个", 3 }, { L"好几个", 3 }, { L"好多个", 3 }, { L"多个", 3 }, { L"若干", 3 }, { L"数个", 3 },
        { NULL, 0 }
    };
    for (const auto* q = QOP; q->w; q++) {
        const size_t n2 = wcslen(q->w);
        if (b.compare(p, n2, q->w) == 0) { mode = q->mode; p += n2; break; }
    }
    /* `至少包含两个数字` / `最多带有三个下划线`: 量词与数量之间还能夹关系词 */
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* w = REL; *w; w++) {
            const size_t n2 = wcslen(*w);
            if (b.compare(p, n2, *w) == 0) { p += n2; cut = true; break; }
        }
        if (!cut) break;
    }
    if (mode == 3) {
        n = 2;
    } else {
        if (p < b.size() && b[p] >= L'0' && b[p] <= L'9') {
            size_t k = p;
            while (k < b.size() && iswdigit(b[k])) k++;
            n = _wtol(b.substr(p, k - p).c_str());
            p = k;
        } else if (p < b.size() && XjsNlIsCnNum(b[p])) {
            size_t k = p;
            while (k < b.size() && XjsNlIsCnNum(b[k])) k++;
            if (!XjsNlCnNum(b.substr(p, k - p), &n)) return false;
            p = k;
        } else if (mode != 0) {
            return false;
        } else {
            return false;
        }
        /* `两个字母` 的 个 / `两位字母` 的 位 都是量词单位, 不是字符词本身。
           此前只跳 `个`, `两位字母` 落到 SymWordAt("位字母") 失败 → 否定形退成
           "不含『两位字母』" 字面量 (2026-12-03 实测)。 */
        if (p < b.size() && (b[p] == L'个' || b[p] == L'位')) p++;
    }
    /* `至少包含两个数字` / `最多带有三个下划线`: 量词与字符词之间还能夹一个关系词 */
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* w = REL; *w; w++) {
            const size_t n2 = wcslen(*w);
            if (b.compare(p, n2, *w) == 0) { p += n2; cut = true; break; }
        }
        if (!cut) break;
    }
    size_t sl = 0;
    std::wstring sc;
    bool cw = false;
    if (!XjsAiSymWordAt(b, p, &sl, &sc, &cw)) {
        /* `包含两个a` / `有两个x`: 单个字母也可当字符类 */
        if (p < b.size() && b[p] < 128 && (iswalnum(b[p]) || b[p] == L'_') && XjsNlTrim(b.substr(p + 1)).empty()) {
            sc.assign(1, b[p]);
            sl = 1;
            cw = true;
        } else {
            return false;
        }
    }
    p += sl;
    /* `两个字母a` / `两个数字1`: 类词后面还跟一个**单字面值** = 数的是那个字本身
       (`两个字母a` 此前留下残段 `a`, 被扩展名档接成 EXT[a] —— 一颗假条件)。 */
    if (cw && p < b.size() && b[p] < 128 && (iswalnum(b[p]) || b[p] == L'_') &&
        XjsNlTrim(b.substr(p + 1)).empty()) {
        sc.assign(1, b[p]);
        p += 1;
    }
    /* 恰好 1 个字符类 = "名字就一个数字/字母/汉字", 旧口径归 OneCharSpecRe
       (`^[0-9]$`), 不从"整名恰好一个"扩成"含且仅含一个", 免改钉住的语义 */
    if (cw && mode == 0 && n == 1) return false;
    /* 尾巴: 以上/以内/都没有… */
    std::wstring tail = XjsNlTrim(b.substr(p));
    if (tail == L"以上" || tail == L"及以上") mode = 1;
    else if (tail == L"以内" || tail == L"以下") mode = 2;
    else if (tail == L"都没有" || tail == L"没有" || tail == L"都没") { mode = 0; n = 0; }
    else if (!tail.empty()) return false;
    if (n < 0 || n > 20) return false;
    /* `两个点` 表里已有同名条目 (>=2), 保持旧口径; 只有 只有/正好 才收精确 2。
       两数量连说 (`一个下划线和两个点`) 里两侧都是定量描述，pairCtx 放行精确 2。 */
    if (n == 2 && mode == 0 && !softOnly && sc == L"." && !pairCtx) return false;
    const std::wstring C = L"[" + sc + L"]";
    const std::wstring N = L"[^" + sc + L"]";
    if (mode == 3) { *re = L"^" + N + L"*(" + C + N + L"*){2,}$"; return true; }
    if (mode == 1) { *re = L"^" + N + L"*(" + C + N + L"*){" + std::to_wstring(n) + L",}$"; return true; }
    if (mode == 2) {
        if (n == 0) { *re = L"^" + N + L"*$"; return true; }
        *re = L"^" + N + L"*(" + C + N + L"*){0," + std::to_wstring(n) + L"}$";
        return true;
    }
    if (n == 0) { *re = L"^" + N + L"*$"; return true; }
    /* 正好 N 个 = N 个符号, 每个后面跟一段不含该符号的字符 */
    *re = L"^" + N + L"*(?:" + C + N + L"*){" + std::to_wstring(n) + L"}$";
    return true;
}
/* 两个数量连说 (`有一个下划线和一个点` / `有两个空格和三个横杠`): 每侧各一颗整名计数正则,
   两截同时成立 = AND, 由上层落两条条件 —— 一条正则写不出两个独立精确计数的交集
   (2026-12-03 语料: 此前整句红字在 `个点`)。只在**两侧都**是完整计数时认。 */
static bool XjsAiCountPairRe(const std::wstring& bodyIn, std::wstring* r1, std::wstring* r2) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 60) return false;
    static const wchar_t* const JOIN[] = { L"并且", L"以及", L"还有", L"和", L"与", L"、", L"，", L",", NULL };
    for (const wchar_t* const* j = JOIN; *j; j++) {
        const size_t jn = wcslen(*j);
        for (size_t at = b.find(*j, 1); at != std::wstring::npos; at = b.find(*j, at + 1)) {
            const std::wstring l = XjsNlTrim(b.substr(0, at));
            const std::wstring r = XjsNlTrim(b.substr(at + jn));
            if (l.empty() || r.empty()) continue;
            std::wstring x, y;
            if (!XjsAiSymbolCountSpecRe(l, &x, true) ||
                !XjsAiSymbolCountSpecRe(r, &y, true)) continue;
            *r1 = x;
            *r2 = y;
            return true;
        }
    }
    return false;
}
/* 重复档: `重复字符` / `重复的字母` / `重复的下划线` / `连续两个a` / `有两个连续的横杠`
   / `叠字`。`重复字符` 用反向引用 (PCRE2 支持; 与名称表"不用反向引用"的纪律不同 ——
   这条语义没有等价的无引用写法, 已在台账登记需实测)。 */
static bool XjsAiRepeatSpecRe(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 60) return false;
    size_t p = 0;
    /* `文件名里有重复的字符` / `名字中有两个连续的a`: 位置词只是语气, 剥掉再走下面 */
    for (;;) {
        static const wchar_t* const LOC[] = { L"里面", L"里边", L"里头", L"中间", L"其中", NULL };
        bool cut = false;
        for (const wchar_t* const* w = LOC; *w; w++) {
            const size_t n = wcslen(*w);
            if (b.compare(p, n, *w) == 0) { p += n; cut = true; break; }
        }
        if (!cut && p + 1 <= b.size() && (b[p] == L'里' || b[p] == L'中')) {
            const wchar_t nx = (p + 1 < b.size()) ? b[p + 1] : 0;
            if (nx == L'有' || nx == L'包' || nx == L'含' || nx == L'带' ||
                nx == L'重' || nx == L'连' || nx == L'两' || nx == L'三') { p += 1; cut = true; }
        }
        if (!cut) break;
    }
    static const wchar_t* const LEAD[] = { L"有", L"包含", L"含有", L"带有", L"带", NULL };
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* w = LEAD; *w; w++) {
            const size_t n = wcslen(*w);
            if (b.compare(p, n, *w) == 0) { p += n; cut = true; break; }
        }
        if (!cut) break;
    }
    /* 通用重复字符 */
    static const wchar_t* const ANY[] = {
        L"重复字符", L"重复的字符", L"字符重复", L"字符有重复", L"叠字", L"叠词", NULL };
    for (const wchar_t* const* w = ANY; *w; w++)
        if (XjsNlTrim(b.substr(p)) == *w) { *re = L"(.)\\1"; return true; }
    static const wchar_t* const LET[] = { L"重复字母", L"重复的字母", L"字母重复", L"字母有重复", NULL };
    for (const wchar_t* const* w = LET; *w; w++)
        if (XjsNlTrim(b.substr(p)) == *w) { *re = L"([A-Za-z])\\1"; return true; }
    static const wchar_t* const DIG[] = { L"重复数字", L"重复的数字", L"数字重复", L"数字有重复", NULL };
    for (const wchar_t* const* w = DIG; *w; w++)
        if (XjsNlTrim(b.substr(p)) == *w) { *re = L"([0-9])\\1"; return true; }
    /* 连续两个/三个 + 字符或符号 */
    long long n = 0;
    size_t q = p;
    static const wchar_t* const CNT[] = { L"连续两个", L"连续三个", L"两个连续的", L"三个连续的", L"连续2个", L"连续3个", NULL };
    size_t cntLen = 0;
    for (const wchar_t* const* w = CNT; *w; w++) {
        const size_t wn = wcslen(*w);
        if (b.compare(p, wn, *w) == 0) {
            n = (wcschr(*w, L'三') || wcschr(*w, L'3')) ? 3 : 2;
            cntLen = wn;
            break;
        }
    }
    if (cntLen > 0) {
        q = p + cntLen;
        if (q < b.size()) {
            size_t l = 0;
            std::wstring sc;
            if (XjsAiSymWordAt(b, q, &l, &sc) && XjsNlTrim(b.substr(q + l)).empty()) {
                *re = L"[" + sc + L"]{" + std::to_wstring(n) + L"}";
                return true;
            }
            /* `两个连续的字符` / `两个连续的字母`: 尾上是**类词**不是具体符号, SymWordAt 认不出
               —— "同一个字符连着出现 n 次" 只能用反向引用表达 (2026-12-03 语料曾落字面量) */
            {
                const std::wstring cls = XjsNlTrim(b.substr(q));
                const wchar_t* unit = cls == L"字符" ? L"([\\s\\S])" :
                                      cls == L"字母" ? L"([A-Za-z])" :
                                      cls == L"数字" ? L"([0-9])" :
                                      cls == L"汉字" ? L"(\\p{sc:Han})" : NULL;
                if (unit != NULL) {
                    std::wstring r = unit;
                    for (long long k2 = 1; k2 < n; k2++) r += L"\\1";
                    *re = r;
                    return true;
                }
            }
            const wchar_t c = b[q];
            if (XjsNlTrim(b.substr(q + 1)).empty() &&
                ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                 (c >= L'0' && c <= L'9') || c == L'_' || c == L'-' || c == L'.')) {
                *re = std::wstring((size_t)n, c);
                return true;
            }
        }
        return false;
    }
    /* 重复的X / X重复 / 连续重复的X */
    static const wchar_t* const REP[] = { L"连续重复的", L"连续重复", L"反复重复的", L"反复重复",
                                          L"循环重复的", L"循环重复", L"不断重复的", L"不断重复",
                                          L"重复的", L"重复", NULL };
    for (const wchar_t* const* w = REP; *w; w++) {
        const size_t wn = wcslen(*w);
        if (b.compare(p, wn, *w) != 0) continue;
        size_t l = 0;
        std::wstring sc;
        if (XjsAiSymWordAt(b, p + wn, &l, &sc) && XjsNlTrim(b.substr(p + wn + l)).empty()) {
            *re = L"[" + sc + L"]{2,}";
            return true;
        }
        *re = L"([\\s\\S])\\1";
        return true;
    }
    /* X重复 (下划线重复 / 横杠重复) */
    {
        size_t l = 0;
        std::wstring sc;
        if (XjsAiSymWordAt(b, p, &l, &sc)) {
            const std::wstring tail = XjsNlTrim(b.substr(p + l));
            if (tail == L"重复" || tail == L"有重复" || tail == L"连续重复") {
                *re = L"[" + sc + L"]{2,}";
                return true;
            }
        }
    }
    return false;
}
/* 单个字符: `单个字符` / `只有一个字母` / `单字符` / `一个汉字` */
static bool XjsAiOneCharSpecRe(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 30) return false;
    size_t p = 0;
    static const wchar_t* const LEAD[] = {
        L"只有一个", L"仅有一个", L"只有一个", L"正好一个", L"恰好一个", L"刚好一个",
        L"一个个", L"一个", L"单个", L"单", NULL };
    for (const wchar_t* const* w = LEAD; *w; w++) {
        const size_t n = wcslen(*w);
        if (b.compare(p, n, *w) == 0) { p += n; break; }
    }
    if (p == 0) return false;
    static const struct { const wchar_t* k; const wchar_t* re; } ONE[] = {
        { L"字符", L"^.$" }, { L"字母", L"^[A-Za-z]$" }, { L"汉字", L"^\\p{sc:Han}$" },
        { L"中文", L"^\\p{sc:Han}$" }, { L"数字", L"^[0-9]$" }, { L"符号", L"^[^0-9A-Za-z\\p{sc:Han}]$" },
        { NULL, NULL }
    };
    for (const auto* o = ONE; o->k; o++) {
        const size_t n = wcslen(o->k);
        if (b.compare(p, n, o->k) == 0 && XjsNlTrim(b.substr(p + n)).empty()) {
            *re = o->re;
            return true;
        }
    }
    return false;
}
/* 整名逐字: `所有字符都是数字` / `每个字符都是字母` / `全部字符都是字母和数字` /
   `任何字符都是汉字`。2026-12-03 语料: 此前整句落字面量 (`所有字符都是数字` 六个字,
   恒空)。与组成档共用字符词事实源; 系词 都是/全是/均为 必须显式出现, 不裸猜。 */
static bool XjsAiAllCharSpecRe(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 60) return false;
    static const wchar_t* const LEADALL[] = {
        L"所有字符", L"所有字", L"每个字符", L"每个字", L"每一个字符", L"每一个字",
        L"全部字符", L"全部字", L"整串字符", L"整串字", L"任何字符", L"任何字", NULL };
    size_t p = 0;
    for (const wchar_t* const* w = LEADALL; *w; w++) {
        const size_t n = wcslen(*w);
        if (b.compare(0, n, *w) == 0) { p = n; break; }
    }
    if (p == 0) return false;
    static const wchar_t* const COPALL[] = {
        L"全部都是", L"通通都是", L"统统都是", L"都是", L"全是", L"均为", L"都为",
        L"全为", L"必须都是", L"必须全是", L"是", L"为", NULL };
    for (const wchar_t* const* c = COPALL; *c; c++) {
        const size_t n = wcslen(*c);
        if (b.compare(p, n, *c) == 0) { p += n; break; }
    }
    if (p >= b.size()) return false;
    std::wstring cls;
    for (;;) {
        size_t l = 0;
        std::wstring cre, c2;
        if (!XjsAiCharWordAt(b, p, &l, &cre, &c2) || c2.empty()) return false;
        if (cls.find(c2) == std::wstring::npos) cls += c2;
        p += l;
        if (p >= b.size()) break;
        /* 逐字并列里 或 也是同一个并集 (每字符属于 A 或 B = 并集) */
        static const wchar_t* const SEP[] = {
            L"以及", L"或者", L"还是", L"和", L"与", L"及", L"、", L"或", L"加", L",", L"，", L" ", NULL };
        bool cut = false;
        for (const wchar_t* const* s = SEP; *s; s++) {
            const size_t n = wcslen(*s);
            if (b.compare(p, n, *s) == 0) { p += n; cut = true; break; }
        }
        if (!cut) return false;
        b = XjsNlTrim(b);
        if (p >= b.size()) return false;
    }
    *re = L"^[" + cls + L"]+$";
    return true;
}
/* 组成档: `由字母和数字组成` / `字母、数字构成的` / `只由数字组成` -> 整名并集。
   `组成的` 是语义的一部分 (每个字符都得落在这些类里), 不能当虚词剥 —— 2026-12-03
   语料里 `字母和数字组成的` 此前红字、`字母和数字构成` 若剥尾会退化成"含字母且含数字"。 */
static bool XjsAiComposeSpecRe(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 60) return false;
    bool composed = false;
    static const wchar_t* const TAIL[] = {
        L"组合而成", L"组合成的", L"组合成", L"拼成的", L"拼成", L"构成的", L"构成",
        L"组成的", L"组成", L"做成的", L"做成", NULL };
    for (const wchar_t* const* w = TAIL; *w; w++) {
        const size_t n = wcslen(*w);
        if (b.size() > n && b.compare(b.size() - n, n, *w) == 0 &&
            (b.size() - n == 0 || b[b.size() - n - 1] != L'不')) {
            b = XjsNlTrim(b.substr(0, b.size() - n));
            composed = true;
            break;
        }
    }
    static const wchar_t* const HEAD[] = {
        L"全部由", L"完全由", L"整个由", L"只由", L"仅由", L"全由", L"是由", L"由", NULL };
    for (const wchar_t* const* w = HEAD; *w; w++) {
        const size_t n = wcslen(*w);
        if (b.compare(0, n, *w) == 0) {
            b = XjsNlTrim(b.substr(n));
            composed = true;
            break;
        }
    }
    if (!composed || b.empty()) return false;
    std::wstring cls;
    size_t p = 0;
    for (;;) {
        size_t l = 0;
        std::wstring cre, c2;
        if (!XjsAiCharWordAt(b, p, &l, &cre, &c2) || c2.empty()) return false;
        if (cls.find(c2) == std::wstring::npos) cls += c2;
        p += l;
        if (p >= b.size()) break;
        /* 连接词: 和/与/及/、/加/,/空格 */
        static const wchar_t* const SEP[] = { L"以及", L"和", L"与", L"及", L"、", L"加", L",", L"，", L" ", NULL };
        bool cut = false;
        for (const wchar_t* const* s = SEP; *s; s++) {
            const size_t n = wcslen(*s);
            if (b.compare(p, n, *s) == 0) { p += n; cut = true; break; }
        }
        if (!cut) return false;
        b = XjsNlTrim(b);
        if (p >= b.size()) return false;
    }
    *re = L"^[" + cls + L"]+$";
    return true;
}
/* 先后位次 (`数字在字母前面` / `字母在数字后面` / `汉字在数字前`):
   说的是两族字符的先后, 不是"第一个字符" —— 编译成 `A.*B` (A 在前) / `B.*A` (A 在后),
   不锚头尾。A/B 必须都是字符词表里的词且两句吃完才算 (2026-12-03 语料: 此前红在 `前面`)。 */
static bool XjsAiOrderSpecRe(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 24) return false;
    size_t l1 = 0, l2 = 0;
    std::wstring r1, c1, r2, c2;
    if (!XjsAiCharWordAt(b, 0, &l1, &r1, &c1)) return false;
    size_t p = l1;
    while (p < b.size() && (b[p] == L' ' || b[p] == L'　')) p++;
    if (b.compare(p, 1, L"在") != 0) return false;
    p += 1;
    if (!XjsAiCharWordAt(b, p, &l2, &r2, &c2)) return false;
    p += l2;
    static const wchar_t* const BEFORE[] = { L"前面", L"之前", L"前头", L"前", NULL };
    static const wchar_t* const AFTER[] = { L"后面", L"之后", L"后头", L"后", NULL };
    bool before = false, after = false;
    for (const wchar_t* const* w = BEFORE; *w; w++) {
        const size_t n = wcslen(*w);
        if (p + n == b.size() && b.compare(p, n, *w) == 0) { before = true; break; }
    }
    if (!before) {
        for (const wchar_t* const* w = AFTER; *w; w++) {
            const size_t n = wcslen(*w);
            if (p + n == b.size() && b.compare(p, n, *w) == 0) { after = true; break; }
        }
    }
    if (!before && !after) return false;
    if (r1 == r2) return false;
    *re = before ? (r1 + L".*" + r2) : (r2 + L".*" + r1);
    return true;
}
/* 英文单词 (`文件名是英文单词` / `两个英文单词`): 一个 = 整名纯字母; N 个 = 空格/下划线/
   连字符/点隔开的 N 段纯字母。裸 `单词` 原先规则层没键, 整句红在尾段 (2026-12-03 语料)。
   只认**整句**: `包含英文单词` 走规则表的 `[A-Za-z]+` (包含, 不整名)。 */
static bool XjsAiEnglishWordSpecRe(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 24) return false;
    static const wchar_t* const ONE[] = {
        L"英文单词", L"英语单词", L"英文词", L"一个英文单词", L"一个英语单词",
        L"单个英文单词", L"纯英文单词", NULL };
    static const wchar_t* const TWO[] = {
        L"两个英文单词", L"两个英语单词", L"二个英文单词", L"2个英文单词", L"两个英文词", NULL };
    static const wchar_t* const THREE[] = {
        L"三个英文单词", L"三个英语单词", L"三个英文词", L"3个英文单词", NULL };
    auto eqAny = [&](const wchar_t* const* list) {
        for (const wchar_t* const* w = list; *w; w++) if (b == *w) return true;
        return false;
    };
    if (eqAny(ONE)) { *re = L"^[A-Za-z]+$"; return true; }
    if (eqAny(TWO)) { *re = L"^[A-Za-z]+[ _.-][A-Za-z]+$"; return true; }
    if (eqAny(THREE)) { *re = L"^[A-Za-z]+(?:[ _.-][A-Za-z]+){2}$"; return true; }
    return false;
}
/* 端点字符**集合**: `以数字和字母结尾` / `以字母或数字开头` —— 末位/首位落在两族字符的并集里。
   与"字面量双锚"分开: 两侧都是字符类词时编译成 `[并集]$` / `^[并集]`
   (2026-12-03 语料: `文件名以数字和字母结尾` 曾红在 `结尾`)。 */
static bool XjsAiEdgeSetRe(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 40) return false;
    if (b.find(L"不") != std::wstring::npos || b.find(L"没") != std::wstring::npos) return false;
    static const wchar_t* const PRE[] = { L"以", L"用", NULL };
    for (const wchar_t* const* w = PRE; *w; w++) {
        const size_t n = wcslen(*w);
        if (b.compare(0, n, *w) == 0) { b = XjsNlTrim(b.substr(n)); break; }
    }
    bool head = false;
    size_t cut = 0;
    static const wchar_t* const TAILH[] = { L"开头", L"打头", L"起始", L"为首", NULL };
    static const wchar_t* const TAILT[] = { L"结尾", L"收尾", L"结束", NULL };
    for (const wchar_t* const* w = TAILH; *w; w++) {
        const size_t n = wcslen(*w);
        if (b.size() > n && b.compare(b.size() - n, n, *w) == 0) { head = true; cut = n; break; }
    }
    if (!cut) {
        for (const wchar_t* const* w = TAILT; *w; w++) {
            const size_t n = wcslen(*w);
            if (b.size() > n && b.compare(b.size() - n, n, *w) == 0) { cut = n; break; }
        }
    }
    if (!cut) return false;
    b = XjsNlTrim(b.substr(0, b.size() - cut));
    if (b.empty()) return false;
    std::wstring cls;
    size_t p = 0;
    bool multi = false;
    for (;;) {
        size_t l = 0;
        std::wstring cre, c2;
        /* 类词是**整段** (`数字`/`字母`/`汉字`/`下划线`…): 允许 `两个字母` 这类数量前缀由
           CharWordAt 自己认不下时退回, 这一档只收纯类词, 不收"两个" - 数量说法归别档 */
        if (!XjsAiCharWordAt(b, p, &l, &cre, &c2) || c2.empty()) return false;
        if (cls.find(c2) == std::wstring::npos) cls += c2;
        p += l;
        if (p >= b.size()) break;
        while (p < b.size() && (b[p] == L' ' || b[p] == L'　')) p++;
        if (p >= b.size()) break;
        static const wchar_t* const SEP[] = { L"以及", L"或者", L"和", L"或", L"与", L"及", L"、",
                                              L"加", L",", L"，", NULL };
        bool sep = false;
        for (const wchar_t* const* s = SEP; *s; s++) {
            const size_t n = wcslen(*s);
            if (b.compare(p, n, *s) == 0) { p += n; sep = true; break; }
        }
        if (!sep) return false;
        while (p < b.size() && (b[p] == L' ' || b[p] == L'　')) p++;
        if (p >= b.size()) return false;
        multi = true;
    }
    if (!multi || cls.empty()) return false;
    *re = head ? (L"^[" + cls + L"]") : (L"[" + cls + L"]$");
    return true;
}
/* 扩展名**长度** (`文件名扩展名长度是4` / `后缀正好3位` / `扩展名长度大于3`):
   扩展名档是 SQL 等值/集合, 表达不了"长度" —— 编成整名长度正则再钉 `匹配目标=扩展名`
   (XJT_EXT), 比的是扩展名那一段 (2026-12-03 语料: 这族此前红在 `长度`)。
   支持 正好 N / N到M / 大于(等于) / 小于(等于) / 至少 / 不超过, 以及
   `两位字母` 这类"位数 + 字符类"; 只认**明确写了扩展名/后缀**的句子, 裸 `长度4` 仍归名字长度档。 */
bool XjsAiRegexGen::ExtLength(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 40) return false;
    static const wchar_t* const LAB[] = { L"文件扩展名", L"扩展名", L"后缀名", L"后缀", L"扩展", NULL };
    bool labeled = false;
    for (const wchar_t* const* p = LAB; *p; p++) {
        const size_t k = wcslen(*p);
        if (b.compare(0, k, *p) == 0) { b = XjsNlTrim(b.substr(k)); labeled = true; break; }
    }
    if (!labeled) return false;
    while (!b.empty() && b[0] == L'的') b = XjsNlTrim(b.substr(1));
    static const wchar_t* const LENLAB[] = { L"字符数", L"字数", L"位数", L"长度", NULL };
    for (const wchar_t* const* p = LENLAB; *p; p++) {
        const size_t k = wcslen(*p);
        if (b.compare(0, k, *p) == 0) { b = XjsNlTrim(b.substr(k)); break; }
    }
    static const wchar_t* const COP[] = { L"等于", L"是", L"为", L"有", L"=", NULL };
    /* `扩展名长度不为4` / `不是4个字符`: 长度**不等于** N (`^(?!.{N}$).*$`),
       此前落到名称档被拆成 `符数` + `不为4` 两颗 (2026-12-03 语料) */
    bool negEq = false;
    {
        static const wchar_t* const NEGCMP[] = { L"不等于", L"不为", L"不是", L"≠", NULL };
        for (const wchar_t* const* p = NEGCMP; *p; p++) {
            const size_t k = wcslen(*p);
            if (b.compare(0, k, *p) == 0) { b = XjsNlTrim(b.substr(k)); negEq = true; break; }
        }
    }
    for (const wchar_t* const* p = COP; *p; p++) {
        const size_t k = wcslen(*p);
        if (b.compare(0, k, *p) == 0) { b = XjsNlTrim(b.substr(k)); break; }
    }
    enum ExtLenKind { XEL_EQ, XEL_GE, XEL_GT, XEL_LE, XEL_LT };
    ExtLenKind kind = XEL_EQ;
    {
        struct Cmp { const wchar_t* w; ExtLenKind k; };
        static const Cmp CMP[] = {
            { L"大于等于", XEL_GE }, { L"不小于", XEL_GE }, { L"不少于", XEL_GE }, { L"至少", XEL_GE },
            { L">=", XEL_GE }, { L"≥", XEL_GE },
            { L"大于", XEL_GT }, { L"超过", XEL_GT }, { L"多于", XEL_GT }, { L"高于", XEL_GT }, { L">", XEL_GT },
            { L"小于等于", XEL_LE }, { L"不超过", XEL_LE }, { L"至多", XEL_LE }, { L"最多", XEL_LE },
            { L"不高于", XEL_LE }, { L"<=", XEL_LE }, { L"≤", XEL_LE },
            { L"小于", XEL_LT }, { L"少于", XEL_LT }, { L"低于", XEL_LT }, { L"不到", XEL_LT },
            { L"不足", XEL_LT }, { L"<", XEL_LT },
            { NULL, XEL_EQ }
        };
        for (const Cmp* p = CMP; p->w; p++) {
            const size_t k = wcslen(p->w);
            if (b.compare(0, k, p->w) == 0) { b = XjsNlTrim(b.substr(k)); kind = p->k; break; }
        }
    }
    static const wchar_t* const EXACT[] = { L"正好", L"刚好", L"恰好", L"整整", NULL };
    for (const wchar_t* const* p = EXACT; *p; p++) {
        const size_t k = wcslen(*p);
        if (b.compare(0, k, *p) == 0) { b = XjsNlTrim(b.substr(k)); break; }
    }
    auto takeNum = [](const std::wstring& s, size_t pos, long long* v) -> size_t {
        size_t k = pos;
        while (k < s.size() && (iswdigit(s[k]) || XjsNlIsCnNum(s[k]))) k++;
        if (k == pos) return 0;
        long long x = 0;
        if (!XjsNlCnNum(s.substr(pos, k - pos), &x) || x <= 0 || x > 4096) return 0;
        *v = x;
        return k - pos;
    };
    long long n = 0;
    size_t used = takeNum(b, 0, &n);
    if (!used) return false;
    b = XjsNlTrim(b.substr(used));
    /* 区间 `3到5位` / `3-5位` / `3至5个字符` */
    long long m = 0;
    bool isRange = false;
    static const wchar_t* const RANGE[] = { L"到", L"至", L"-", L"~", L"—", L"－", NULL };
    for (const wchar_t* const* p = RANGE; *p; p++) {
        const size_t k = wcslen(*p);
        if (b.compare(0, k, *p) != 0) continue;
        std::wstring rest = XjsNlTrim(b.substr(k));
        const size_t u2 = takeNum(rest, 0, &m);
        if (!u2) return false;
        if (m < n) return false;
        b = XjsNlTrim(rest.substr(u2));
        isRange = true;
        break;
    }
    if (isRange && kind != XEL_EQ) return false;
    /* 单位 `位/个/字符…` 与字符类 `字母/数字/字符/汉字` */
    static const wchar_t* const UNIT[] = { L"个字符", L"字符", L"个字", L"字", L"位", L"个", NULL };
    for (const wchar_t* const* p = UNIT; *p; p++) {
        const size_t k = wcslen(*p);
        if (b.compare(0, k, *p) == 0) { b = XjsNlTrim(b.substr(k)); break; }
    }
    std::wstring cls = L".";
    if (!b.empty()) {
        if (b == L"字母" || b == L"英文字母" || b == L"英文") cls = L"[A-Za-z]";
        else if (b == L"数字" || b == L"阿拉伯数字") cls = L"[0-9]";
        else if (b == L"字符") cls = L".";
        else if (b == L"汉字" || b == L"中文") cls = L"[\\p{sc:Han}]";
        else return false;
    }
    std::wstring core;
    if (negEq) {
        if (isRange || kind != XEL_EQ || cls != L".") return false;
        *re = L"^(?!.{" + std::to_wstring(n) + L"}$).*$";
        return true;
    }
    if (isRange) core = L"{" + std::to_wstring(n) + L"," + std::to_wstring(m) + L"}";
    else if (kind == XEL_EQ) core = L"{" + std::to_wstring(n) + L"}";
    else if (kind == XEL_GE) core = L"{" + std::to_wstring(n) + L",}";
    else if (kind == XEL_GT) core = L"{" + std::to_wstring(n + 1) + L",}";
    else if (kind == XEL_LE) core = L"{1," + std::to_wstring(n) + L"}";
    else {
        if (n <= 1) return false;                 /* 扩展名至少 1 个字符: `<1` 没法用 EXT 目标表达 */
        core = L"{1," + std::to_wstring(n - 1) + L"}";
    }
    *re = L"^" + cls + core + L"$";
    return true;
}
/* 扩展名说法 (`文件名后缀是txt` / `文件名扩展名包含doc` / `文件名是txt格式` /
   `文件名以.pdf结尾`): 说的是**扩展名那一段**, 不是名字正则 —— 已由名称标签认领的句子
   在这里改判给 `@扩展名` 颗, 别落成 `后缀是txt` 这种恒空字面量
   (2026-12-03 用户口径"要做好区分, 扩展名和主文件名")。
   取值原样交给宿主 XjsNlExtSql (它自己认 包含/点号扩展/格式分组), 本函数只做切形 + 校验;
   校验不过 = 不是扩展名说法 (`以报告结尾` 的 报告 不是格式), 交回名称档。 */
bool XjsAiRegexGen::ExtPhrase(const std::wstring& bodyIn, bool containsRel, std::wstring* value) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 40) return false;
    auto realExt = [](const std::wstring& v) {
        if (v.empty()) return false;
        std::string es = XjsNlExtSql("Ext", v);
        if (es.empty() || XjsAiExtNoop(v, es)) {
            /* 点号写法 `.pdf`: ExtSql 的已知格式表按**不带点**的词收录, 点号形再试一次 */
            if (v.size() > 1 && v[0] == L'.') {
                const std::wstring bare = v.substr(1);
                es = XjsNlExtSql("Ext", bare);
                return !es.empty() && !XjsAiExtNoop(bare, es);
            }
            return false;
        }
        return true;
    };
    /* ① 标签打头: `后缀/扩展名/格式/类型` + 可选系词。`类型` 归扩展名是引擎既有口径
       (`XjsNlExtSql` 的 LABELS 同表), 不在这里另立一份词表 */
    static const wchar_t* const LAB[] = {
        L"文件扩展名", L"扩展名", L"后缀名", L"后缀", L"扩展", L"文件格式", L"文件类型", L"格式",
        L"类型", NULL };
    for (const wchar_t* const* p = LAB; *p; p++) {
        const size_t n = wcslen(*p);
        if (b.compare(0, n, *p) != 0) continue;
        std::wstring rest = XjsNlTrim(b.substr(n));
        static const wchar_t* const COP[] = { L"是", L"为", L"叫", L"等于", L"=", L"：", L":", NULL };
        for (const wchar_t* const* q = COP; *q; q++) {
            const size_t m = wcslen(*q);
            if (rest.compare(0, m, *q) == 0) { rest = XjsNlTrim(rest.substr(m)); break; }
        }
        if (!realExt(rest)) return false;
        *value = rest;
        return true;
    }
    /* ② 尾巴是标签: `txt格式` / `pdf 格式` (标签在值后, 与 ① 的语序不同) */
    static const wchar_t* const TAIL[] = { L"格式", NULL };
    for (const wchar_t* const* p = TAIL; *p; p++) {
        const size_t n = wcslen(*p);
        if (b.size() <= n || b.compare(b.size() - n, n, *p) != 0) continue;
        const std::wstring head = XjsNlTrim(b.substr(0, b.size() - n));
        if (!realExt(head) || head.find(L' ') != std::wstring::npos) return false;
        *value = head;
        return true;
    }
    /* ④ 裸格式词: `文件名是txt` / `文件名是pdf` / `文件名是视频` = 说的是**格式**那一栏。
       只认已知格式/分组词 (`XjsNlExtKnownFormat`), 裸小写串 `abc` 与中文名 `报告` 都不算 ——
       那是名字字面量 (2026-12-03 用户口径"做好区分, 扩展名和主文件名")。
       **关系词是 包含/含有 时不改判** (`主文件名包含mp4`): TextBody 已把 `包含` 剥掉,
       剩下的 `mp4` 只是用户要在名字里搜的字, 不是"扩展名是 mp4" (2026-12-03 实测:
       该句曾落 `@扩展名:mp4`, 主文件名条件整颗丢失)。带 后缀/扩展名 标签的说法走 ①,
       不受这条影响 */
    if (!containsRel) {
        std::wstring t = b;
        if (!t.empty() && t[0] == L'.') t = t.substr(1);
        if (!t.empty() && t.find(L' ') == std::wstring::npos && XjsNlExtKnownFormat(t) && realExt(b))
            { *value = b; return true; }
    }
    /* ③ `X结尾/结束` (可带 以/用): X 必须像扩展名 —— 点号打头, 或短 ASCII 串 (txt/png/mp4)。
       中文取值 (`报告结尾` / `视频结尾`) 说的是名字里那几个字, 不抢。注意 XjsAiTextBody 的
       COP 表会把句首裸 `以` 剥掉 (`文件名以pdf结尾` 到这里是 `pdf结尾`), 所以 以 只能可选 */
    {
        if (containsRel) return false;   /* `包含pdf结尾` 是要搜这串字, 不是问扩展名 */
        std::wstring t = b;
        /* 否定的结尾说法 (`文件名不以txt结尾` / `后缀不是doc结尾`): 扩展名**不是**那个格式,
           交给 ExtSql 的 `不是X` 形 (与 `文件名不是txt格式` 同一读法) */
        bool neg = false;
        static const wchar_t* const NEGPRE[] = { L"不是", L"不为", L"不以", L"不用", L"非", L"不", NULL };
        for (const wchar_t* const* p = NEGPRE; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.compare(0, n, *p) == 0) { t = XjsNlTrim(t.substr(n)); neg = true; break; }
        }
        static const wchar_t* const PRE[] = { L"以", L"用", NULL };
        for (const wchar_t* const* p = PRE; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.compare(0, n, *p) == 0) { t = XjsNlTrim(t.substr(n)); break; }
        }
        static const wchar_t* const SUF[] = { L"结尾", L"收尾", L"结束", NULL };
        bool suf = false;
        for (const wchar_t* const* p = SUF; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() > n && t.compare(t.size() - n, n, *p) == 0) {
                t = XjsNlTrim(t.substr(0, t.size() - n));
                suf = true;
                break;
            }
        }
        if (!suf || t.empty()) return false;
        bool asciiToken = !t.empty();
        for (wchar_t ch : t)
            if (!((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') ||
                  (ch >= L'0' && ch <= L'9') || ch == L'_' || ch == L'-' || ch == L'.')) {
                asciiToken = false;
                break;
            }
        if (!asciiToken && t[0] != L'.') return false;
        if (t.size() > 10) return false;
        /* 不带点的短串必须是**已知格式** (txt/png/doc…): 裸小写串 `abc` 也是合法文件名尾巴,
           拿它当扩展名就把"以abc结尾"读成 EXT=abc 恒空 (ExtSql 的 BarePart 什么串都收) */
        if (t[0] != L'.' && !XjsNlExtKnownFormat(t)) return false;
        if (!realExt(t)) return false;
        *value = neg ? (L"不是" + t) : t;
        return true;
    }
    return false;
}
/* 字面量**双锚**: `文件名以a开头b结尾` / `名字以报告开头以2024结尾`。
   规则表一次只认一个方位 (`a开头` 认完剩 `b结尾` 判红)。两侧都必须是**字面量**:
   任一侧是已知特征词 (`以数字开头字母结尾`) 就放行给规则层, 不把"数字"两字锚成正则
   (2026-12-03 语料: `以a开头b结尾` 此前红字)。 */
static bool XjsAiBothAnchorLiteralRe(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 80) return false;
    if (b.find(L"不") != std::wstring::npos || b.find(L"没") != std::wstring::npos) return false;
    const size_t h = b.find(L"开头");
    const size_t t = b.find(L"结尾");
    if (h == std::wstring::npos || t == std::wstring::npos) return false;
    std::wstring a, z;                     /* a=开头那截; z=结尾那截 */
    if (h < t) {
        a = b.substr(0, h);
        z = b.substr(h + 2, t - h - 2);
    } else {
        z = b.substr(0, t);
        a = b.substr(t + 2, h - t - 2);
    }
    auto trimEdges = [](std::wstring x) {
        x = XjsNlTrim(x);
        static const wchar_t* const PRE[] = { L"以", L"用", L"是", L"为", L"按", L"跟", NULL };
        for (const wchar_t* const* p = PRE; *p; p++) {
            const size_t n = wcslen(*p);
            if (x.size() > n && x.compare(0, n, *p) == 0) { x = XjsNlTrim(x.substr(n)); break; }
        }
        static const wchar_t* const JOIN[] = {
            L"并且", L"而且", L"同时", L"以及", L"和", L"与", L"及", L"且", L"并", L"、", L"，", L",", NULL };
        bool cut = true;
        while (cut) {
            cut = false;
            for (const wchar_t* const* p = JOIN; *p; p++) {
                const size_t n = wcslen(*p);
                if (x.size() > n && x.compare(0, n, *p) == 0) { x = XjsNlTrim(x.substr(n)); cut = true; break; }
            }
        }
        return x;
    };
    a = trimEdges(a);
    z = trimEdges(z);
    if (a.empty() || z.empty() || a.size() > 40 || z.size() > 40) return false;
    /* 两侧都必须是纯字面量: 任一截整段是特征词/规则词就让位 (交给规则层或红字) */
    auto isFeature = [](const std::wstring& x) {
        size_t l = 0;
        std::wstring cre, cls;
        if (XjsAiCharWordAt(x, 0, &l, &cre, &cls) && l == x.size()) return true;
        for (const auto& r : XjsAiNameRules())
            if (r.key.size() == x.size() && x.compare(0, r.key.size(), r.key) == 0) return true;
        return false;
    };
    if (isFeature(a) || isFeature(z)) return false;
    *re = L"^" + a + L".*" + z + L"$";
    return true;
}
/* 一截**只描述一个名称特征**的短语 (`数字开头` / `字母结尾` / `第二个字符是字母` /
   `报告`): 给 `A 并且 B` 那种双锚句用。顺序 = 位置档 → 规则表 → 字面量锚 ——
   规则表必须排在字面量前, 否则 `数字开头` 会被锚成 `^数字` 三个汉字 (2026-12-03 实测)。 */
bool XjsAiRegexGen::NamePhrase(const std::wstring& in, std::wstring* re) {
    if (XjsAiPositionSpecRe(in, re)) return true;
    std::wstring b = XjsNlTrim(in);
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty()) return false;
    const XjsAiRule* best = NULL;
    size_t bestAt = 0, bestLen = 0;
    for (const auto& r : XjsAiNameRules()) {
        const size_t at = b.find(r.key);
        if (at == std::wstring::npos) continue;
        if (!best || r.key.size() > bestLen ||
            (r.key.size() == bestLen && at < bestAt)) {
            best = &r; bestAt = at; bestLen = r.key.size();
        }
    }
    if (best) {
        std::wstring rest = b;
        rest.erase(bestAt, bestLen);
        if (XjsAiOnlyFillers(rest)) { *re = best->re; return true; }
    }
    return XjsAiAnchorLiteralRe(b, re);
}
/* 名称**长度** (`名字是三个字的` / `长度超过50` / `在10到20个字符` / `不超过8个字` / `扩展名大于4个字符`):
   长度是一条能写进正则的整名事实 (`^.{3}$` 一族), 用户打这些以前全红字 (2026-10-22 穷举)。
   数量可写 ASCII 或中文数字; 没写单位也没写"长度"标签的一律不当长度 (`报告` 不是长度) */
bool XjsAiRegexGen::NameLength(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(bodyIn);
    if (b.empty() || b.size() > 40) return false;
    /* `文件名的长度是8`: 标签剥走后残段以 `的` 打头, 长度标签在后面 —— 先剥掉这层所属助词
       (此前整串落字面量 `的长度是8`, 恒空; 2026-12-03 语料) */
    while (!b.empty() && b[0] == L'的') b = XjsNlTrim(b.substr(1));
    if (b.empty()) return false;
    static const wchar_t* const LAB[] = {
        L"完整路径长度", L"路径长度", L"文件名长度", L"文件名字数", L"名字长度", L"名称长度",
        L"长度", L"字符数", L"字数", L"位数", NULL };
    bool labeledLen = false;
    for (const wchar_t* const* p = LAB; *p; p++) {
        const size_t n = wcslen(*p);
        if (b.size() > n && _wcsnicmp(b.c_str(), *p, n) == 0) { b = XjsNlTrim(b.substr(n)); labeledLen = true; break; }
    }
    /* `长度在10到20之间` / `在30个字以内`: 引导词 `在` 与尾巴 `之间/以内/范围内` 都是虚词。
       `10个字符以上` / `5个字以下` 的尾巴顺带定比较号 (以上=≥N, 以下=≤N) —— 原先这两个
       尾巴在表外, 整串落到字面量 `10个字符以上` (2026-12-03 语料) */
    int sufCmp = 0;
    {
        static const wchar_t* const PRE[] = { L"在", L"为", L"是", L"有", NULL };
        for (const wchar_t* const* p = PRE; *p; p++) {
            const size_t n = wcslen(*p);
            if (b.size() > n && _wcsnicmp(b.c_str(), *p, n) == 0) { b = XjsNlTrim(b.substr(n)); break; }
        }
        for (;;) {
            bool cut = false;
            static const struct { const wchar_t* w; int cmp; } SUF[] = {
                { L"及以上", 2 }, { L"以上", 2 }, { L"及以下", 4 }, { L"以下", 4 },
                { L"之间", 0 }, { L"以内", 4 }, { L"之内", 4 }, { L"范围内", 0 }, { L"范围", 0 }, { NULL, 0 }
            };
            for (const auto* s = SUF; s->w; s++) {
                const size_t n = wcslen(s->w);
                if (b.size() > n && _wcsicmp(b.c_str() + b.size() - n, s->w) == 0) {
                    b = XjsNlTrim(b.substr(0, b.size() - n));
                    if (s->cmp) sufCmp = s->cmp;
                    cut = true;
                    break;
                }
            }
            if (!cut) break;
        }
    }
    static const struct { const wchar_t* w; int cmp; } OP[] = {
        /* 复合比较词必须先于单字词 (`大于等于4` 曾先吃 `大于` 再吃 `等于` → 变成"正好4",
           2026-12-03 语料) */
        { L"大于等于", 2 }, { L"小于等于", 4 }, { L"大于或等于", 2 }, { L"小于或等于", 4 },
        { L">=", 2 }, { L"≥", 2 }, { L"<=", 4 }, { L"≤", 4 },
        { L"不少于", 2 }, { L"不低于", 2 }, { L"不小于", 2 }, { L"至少", 2 }, { L"不止", 1 },   /* 不止=多于 (>N, 不是"恰好N") */
        { L"不超过", 4 }, { L"不多于", 4 }, { L"不大于", 4 }, { L"至多", 4 }, { L"最多", 4 },
        { L"超过", 1 }, { L"大于", 1 }, { L"多于", 1 }, { L"长过", 1 },
        { L"不到", 3 }, { L"不足", 3 }, { L"少于", 3 }, { L"小于", 3 }, { L"短于", 3 },
        { L"正好", 0 }, { L"恰好", 0 }, { L"刚好", 0 }, { L"等于", 0 }, { L"是", 0 }, { L"为", 0 },
        { L"不等于", 5 }, { L"不为", 5 }, { L"不是", 5 },
        { NULL, 0 }
    };
    int cmp = 0;
    for (;;) {
        bool cut = false;
        while (!b.empty() && (b[0] == L'的' || b[0] == L'有' || b[0] == L'是')) { b = XjsNlTrim(b.substr(1)); }
        for (const auto* o = OP; o->w; o++) {
            const size_t n = wcslen(o->w);
            if (b.size() > n && _wcsnicmp(b.c_str(), o->w, n) == 0) { cmp = o->cmp; b = XjsNlTrim(b.substr(n)); cut = true; break; }
        }
        if (!cut) break;
    }
    if (cmp == 0 && sufCmp) cmp = sufCmp;   /* 尾巴定的比较号只在前面没写比较词时生效 */
    auto takeNum = [](std::wstring& x, long long* v) -> bool {
        std::wstring t = XjsNlTrim(x);
        size_t k = 0;
        while (k < t.size() && (iswdigit(t[k]) || XjsNlIsCnNum(t[k]))) k++;
        if (k == 0) return false;
        long long n = 0;
        if (!XjsNlCnNum(t.substr(0, k), &n) || n < 0) return false;
        *v = n; x = XjsNlTrim(t.substr(k)); return true;
    };
    long long lo = 0, hi = -1;
    if (!takeNum(b, &lo)) return false;
    static const wchar_t* const SEP[] = { L"到", L"至", L"-", L"—", L"~", L"～", NULL };
    for (const wchar_t* const* p = SEP; *p; p++) {
        const size_t n = wcslen(*p);
        if (b.size() <= n || _wcsnicmp(b.c_str(), *p, n) != 0) continue;
        b = XjsNlTrim(b.substr(n));
        if (!takeNum(b, &hi)) return false;
        break;
    }
    static const wchar_t* const UNIT[] = {
        L"个字符", L"字符", L"个字", L"字", L"个", L"位", NULL };
    bool hasUnit = false;
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    for (const wchar_t* const* p = UNIT; *p; p++) {
        const size_t n = wcslen(*p);
        if (b.size() == n && _wcsicmp(b.c_str(), *p) == 0) { hasUnit = true; break; }
    }
    if (!hasUnit && !b.empty()) return false;
    if (!hasUnit && !labeledLen) return false;
    if (lo > 4096 || (hi >= 0 && (hi > 4096 || hi < lo))) return false;
    std::wstring r;
    if (hi >= 0) r = L"^.{" + std::to_wstring(lo) + L"," + std::to_wstring(hi) + L"}$";
    else if (cmp == 1) r = L"^.{" + std::to_wstring(lo + 1) + L",}$";
    else if (cmp == 2) r = L"^.{" + std::to_wstring(lo) + L",}$";
    else if (cmp == 3) r = L"^.{0," + std::to_wstring(lo > 0 ? lo - 1 : 0) + L"}$";
    else if (cmp == 4) r = L"^.{0," + std::to_wstring(lo) + L"}$";
    else if (cmp == 5) {
        /* `长度不等于5` = 0~4 或 6+；不用前瞻，SQLite 正则与两种后端都不赌 */
        r = L"^.{0," + std::to_wstring(lo > 0 ? lo - 1 : 0) + L"}$|^." +
            L"{" + std::to_wstring(lo + 1) + L",}$";
    }
    else r = L"^.{" + std::to_wstring(lo) + L"}$";
    *re = r;
    return true;
}
/* 名称/路径长度的 OR (`文件名长度大于10或者小于5`): 两侧各编一条整名正则，
   右半段含更多 `或者` 时递归合成子 alternation（三段及以上路径 OR 共用）；
   只在每一侧都能独立读成长度时成立，不让 `报告或者预算` 这类值内部 OR 误入。 */
bool XjsAiRegexGen::NameLengthAny(const std::wstring& bodyIn, std::wstring* re) {
    const std::wstring s = XjsNlTrim(bodyIn);
    /* OR 的右半边常省掉维度标签 (`文件名长度大于10或者小于5`): 从左半边借标签；
       名字档在进本函数前可能已剥了标签，按上下文回落到 `文件名长度`。 */
    std::wstring label;
    static const wchar_t* const LAB[] = {
        L"完整路径长度", L"路径长度", L"文件名长度", L"文件名字数", L"名字长度", L"名称长度", NULL
    };
    for (const wchar_t* const* p = LAB; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) { label = *p; break; }
    }
    if (label.empty()) label = s.find(L"路径") != std::wstring::npos ? L"路径长度" : L"文件名长度";
    auto one = [](const std::wstring& t, std::wstring* out) -> bool {
        return XjsAiRegexGen::NameLength(t, out);
    };
    static const wchar_t* const JOIN[] = { L"或者", L"还是", L"或", NULL };
    for (const wchar_t* const* p = JOIN; *p; p++) {
        const size_t n = wcslen(*p);
        for (size_t at = s.find(*p); at != std::wstring::npos && at > 0; at = s.find(*p, at + 1)) {
            const std::wstring l = XjsNlTrim(s.substr(0, at));
            const std::wstring r = XjsNlTrim(s.substr(at + n));
            std::wstring lr, rr;
            if (l.empty() || r.empty()) continue;
            if (!one(l, &lr)) continue;
            if (!one(r, &rr) && !one(label + r, &rr) &&
                !XjsAiRegexGen::NameLengthAny(label + r, &rr) && !XjsAiRegexGen::NameLengthAny(r, &rr)) continue;
            *re = L"(?:" + lr + L")|(?:" + rr + L")";
            return true;
        }
    }
    return XjsAiRegexGen::NameLength(s, re);
}
/* `路径长度大于100的文件` / `路径长度在50到100之间` / `前10个路径长度大于100的文件`:
   路径长度不是名字档，但引擎能对 ParentPath 做 LENGTH() 正则；这里把长度短语编成
   一条 `XQD_NAME + target=PATH` 的正则条件，类型尾巴另挂 `XQD_TYPE`。 */
bool XjsAiTryPathLength(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx&) {
    std::wstring s = XjsNlTrim(raw);
    if (s.rfind(L"完整路径长度", 0) != 0 && s.rfind(L"路径长度", 0) != 0) return false;
    int typeDir = -1;                                            /* 0=文件 1=文件夹/目录 */
    static const struct { const wchar_t* suf; int dir; } TAIL[] = {
        { L"的文件", 0 }, { L"的文件夹", 1 }, { L"的目录", 1 },
        { L"文件", 0 }, { L"文件夹", 1 }, { L"目录", 1 }, { NULL, -1 }
    };
    for (const auto* t = TAIL; t->suf; t++) {
        const size_t n = wcslen(t->suf);
        if (s.size() > n && _wcsicmp(s.c_str() + s.size() - n, t->suf) == 0) {
            s = XjsNlTrim(s.substr(0, s.size() - n));
            typeDir = t->dir;
            break;
        }
    }
    /* `路径长度大于100的PDF` / `路径长度至少50的图片`: 长度短语后面挂的是格式词，
       不是 `文件/文件夹`。这里把最后一个 `的` 后的纯类型词摘成扩展名条件；
       类型词本身不合格（`的文件夹` 已在上面处理）时不猜。 */
    XjsNlAiCond extCond;
    bool hasExt = false;
    const size_t lastDe = s.rfind(L"的");
    if (lastDe != std::wstring::npos) {
        const std::wstring tail = XjsNlTrim(s.substr(lastDe + 1));
        XjsNlAiCond e;
        if (!tail.empty() && XjsAiTryTypeWord(tail, &e)) {
            extCond = e;
            hasExt = true;
            s = XjsNlTrim(s.substr(0, lastDe));
        }
    }
    std::wstring re;
    const bool ok = XjsAiRegexGen::NameLengthAny(s, &re);
    if (!ok) return false;
    XjsNlAiCond c;
    c.dim = XQD_NAME;
    c.value = re;
    c.pin = XMODE_REGEX;
    c.target = XJT_PATH;
    out->push_back(c);
    if (hasExt) out->push_back(extCond);
    if (typeDir >= 0) {
        XjsNlAiCond t;
        if (XjsAiTypeCondOf(typeDir == 0 ? L"文件" : L"文件夹", &t)) out->push_back(t);
    }
    return true;
}
/* top-N 尾巴里的路径长度条件（`前10个路径长度大于100的文件`）：TopN 直接编 SQL，
   不能走 XjsAiTryPathLength 的胶囊正则那一路。正则由同一个 XjsAiRegexGen::NameLength 生成，
   这里只把 `^.{lo,hi}$` 还原成 LENGTH(ParentPath) 区间，语义与胶囊链一致。 */
/* `^.{lo,hi}$` 路径长度正则 → LENGTH(ParentPath) 区间。胶囊链与 top-N 共用；
   `re` 由 XjsAiRegexGen::NameLength 生成，形状不匹配就拒绝，不在这里重读自然语言。 */
bool XjsAiPathLengthRegexSql(const std::wstring& re, std::wstring* sql) {
    if (!sql) return false;
    if (re.size() < 8 || re.compare(0, 3, L"^.{") != 0 ||
        re.compare(re.size() - 2, 2, L"}$") != 0) return false;
    const std::wstring body = re.substr(3, re.size() - 5);
    const size_t cm = body.find(L',');
    const std::wstring ls = cm == std::wstring::npos ? body : body.substr(0, cm);
    wchar_t* end = nullptr;
    const long long lo = wcstoll(ls.c_str(), &end, 10);
    if (!end || *end) return false;
    long long hi = lo;
    if (cm != std::wstring::npos) {
        const std::wstring hs = body.substr(cm + 1);
        if (hs.empty()) hi = -1;
        else {
            hi = wcstoll(hs.c_str(), &end, 10);
            if (!end || *end) return false;
        }
    }
    if (lo < 0 || (hi >= 0 && hi < lo)) return false;
    if (hi < 0) *sql = L"LENGTH(ParentPath) >= " + std::to_wstring(lo);
    else if (lo == hi) *sql = L"LENGTH(ParentPath) = " + std::to_wstring(lo);
    else if (lo == 0) *sql = L"LENGTH(ParentPath) <= " + std::to_wstring(hi);
    else *sql = L"LENGTH(ParentPath) BETWEEN " + std::to_wstring(lo) + L" AND " + std::to_wstring(hi);
    return true;
}
bool XjsAiPathLengthSql(const std::wstring& raw, std::wstring* sql) {
    if (!sql) return false;
    std::wstring s = XjsNlTrim(raw);
    if (s.rfind(L"完整路径长度", 0) != 0 && s.rfind(L"路径长度", 0) != 0) return false;
    static const wchar_t* const TAIL[] = { L"的文件", L"的文件夹", L"的目录",
                                           L"文件", L"文件夹", L"目录", NULL };
    for (const wchar_t* const* t = TAIL; *t; t++) {
        const size_t n = wcslen(*t);
        if (s.size() > n && _wcsicmp(s.c_str() + s.size() - n, *t) == 0) {
            s = XjsNlTrim(s.substr(0, s.size() - n));
            break;
        }
    }
    std::string extSql;
    const size_t lastDe = s.rfind(L"的");
    if (lastDe != std::wstring::npos) {
        const std::wstring tail = XjsNlTrim(s.substr(lastDe + 1));
        if (!tail.empty()) {
            const std::string es = XjsNlExtSql("Ext", tail);
            if (!es.empty()) { extSql = es; s = XjsNlTrim(s.substr(0, lastDe)); }
        }
    }
    std::wstring re;
    if (!XjsAiRegexGen::NameLength(s, &re)) return false;
    if (!XjsAiPathLengthRegexSql(re, sql)) return false;
    if (!extSql.empty()) *sql += L" AND " + XjsNlUtf8To16(extSql);
    return true;
}
/* 名称**位数** (`六位数字` / `8位数` / `至少八位数字` / `6到8位数字`): 与上面长度同一族。
   表里原先只钉了 8 与 13 两个长度 (`八位数字`/`13位数字`)，用户说"四位数字"时裸 `数字` 先命中
   规则、残下 `四位` 不是虚词 → 整串落成字面量，去文件名里找"四位数字"这四个字 (恒空且不红字)。
   做成参数 = 一条覆盖所有长度。数量可写 ASCII 或中文数字 (共用 XjsNlCnNum)；`位` 后面必须收在
   数字/数 上 (`第三位` 不算)。
   **`existential` = 这句话用了存在性关系词** (`文件名有六位数字` 的 `有` / `包含` / `带` / `出现`,
   即 COP 剥完留下的 containsRel)：那是"名字里**有一段** N 位数字", 与 `文件名是六位数字` 的
   "整个名字就是 N 位数字" 是两种语言, 必须两种形状 (2026-11-01 用户实锤: 一律锚定 = 把"有"读成"是")。
   边界用 `(?:^|[^0-9])` + `(?![0-9])` 而不是后顾 —— 表内纪律: 后顾未验, 前瞻已确认。
   `最多/不到` 天然是整名说法, 两种读法同形。 */
static bool XjsAiDigitCountRe(const std::wstring& bodyIn, std::wstring* re, bool existential = false) {
    std::wstring b = XjsNlTrim(bodyIn);
    if (b.empty() || b.size() > 24) return false;
    static const struct { const wchar_t* w; int cmp; } OP[] = {
        { L"不少于", 2 }, { L"不低于", 2 }, { L"至少", 2 }, { L"不止", 1 },
        { L"超过", 1 }, { L"大于", 1 }, { L"多于", 1 },
        { L"不超过", 4 }, { L"不多于", 4 }, { L"至多", 4 }, { L"最多", 4 },
        { L"不到", 3 }, { L"不足", 3 }, { L"少于", 3 }, { L"小于", 3 },
        { L"正好", 0 }, { L"恰好", 0 }, { L"刚好", 0 }, { L"只有", 0 }, { L"仅有", 0 }, { NULL, 0 }
    };
    int cmp = 0;
    for (;;) {
        while (!b.empty() && (b[0] == L'的' || b[0] == L'有' || b[0] == L'是')) b = XjsNlTrim(b.substr(1));
        bool cut = false;
        for (const auto* o = OP; o->w; o++) {
            const size_t n = wcslen(o->w);
            if (b.size() > n && _wcsnicmp(b.c_str(), o->w, n) == 0) { cmp = o->cmp; b = XjsNlTrim(b.substr(n)); cut = true; break; }
        }
        if (!cut) break;
    }
    auto takeNum = [](std::wstring& x, long long* v) -> bool {
        const std::wstring t = XjsNlTrim(x);
        size_t k = 0;
        while (k < t.size() && (iswdigit(t[k]) || XjsNlIsCnNum(t[k]))) k++;
        if (k == 0) return false;
        long long n = 0;
        if (!XjsNlCnNum(t.substr(0, k), &n) || n < 0) return false;
        *v = n; x = XjsNlTrim(t.substr(k)); return true;
    };
    long long lo = 0, hi = -1;
    if (!takeNum(b, &lo)) return false;
    static const wchar_t* const SEP[] = { L"到", L"至", L"-", L"—", L"~", L"～", NULL };
    for (const wchar_t* const* p = SEP; *p; p++) {
        const size_t n = wcslen(*p);
        if (b.size() <= n || _wcsnicmp(b.c_str(), p[0], n) != 0) continue;
        b = XjsNlTrim(b.substr(n));
        if (!takeNum(b, &hi)) return false;
        break;
    }
    static const wchar_t* const TAIL[] = { L"位数字", L"位数", NULL };
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    bool hasTail = false;
    for (const wchar_t* const* p = TAIL; *p; p++)
        if (b.size() == wcslen(*p) && _wcsicmp(b.c_str(), *p) == 0) { hasTail = true; break; }
    if (!hasTail) return false;
    /* 位数上限 64 = 文件名没这么长的数字段；0 位与写反的区间不成立 */
    if (lo < 1 || lo > 64 || (hi >= 0 && (hi > 64 || hi < lo))) return false;
    /* 存在性说法用 `(?:^|[^0-9])` + `(?![0-9])` 卡出"一段正好 N 位"的边界 (后顾未验, 前瞻已确认);
       {n,m} 需实测 —— 表内既有 `八位数字`/`时间戳` 已在用同构造 */
    const std::wstring P = existential ? L"(?:^|[^0-9])" : L"^";
    const std::wstring Q = existential ? L"(?![0-9])" : L"$";
    std::wstring r;
    if (hi >= 0) r = P + L"[0-9]{" + std::to_wstring(lo) + L"," + std::to_wstring(hi) + L"}" + Q;
    else if (cmp == 1) r = P + L"[0-9]{" + std::to_wstring(lo + 1) + L",}" + Q;
    else if (cmp == 2) r = P + L"[0-9]{" + std::to_wstring(lo) + L",}" + Q;
    else if (cmp == 3) {
        if (lo <= 1) return false;   /* 不到 1 位 = 空名 (无此文件), 且 {1,0} 是 PCRE2 编译错的非法正则 */
        r = L"^[0-9]{1," + std::to_wstring(lo - 1) + L"}$";   /* 不到/少于: 整名语义 */
    }
    else if (cmp == 4) r = L"^[0-9]{1," + std::to_wstring(lo) + L"}$";
    else r = P + L"[0-9]{" + std::to_wstring(lo) + L"}" + Q;
    *re = r;
    return true;
}
/* 在一段正文里找**第一个** `<数字>位[数/数字]` 的跨度 (给规则层的动态候选用)。
   数字段可 ASCII 可中文 (`六位` / `6位`)；`位` 后面必须收在 `数字`/`数` 上 —— `第三位出场的`
   那种序数不当位数。命中回 at/len (含 `位数字` 本身)，调用方拿这一截再喂 XjsAiDigitCountRe */
static bool XjsAiDigitCountSpan(const std::wstring& s, size_t* at, size_t* len) {
    for (size_t i = 0; i < s.size();) {
        if (!iswdigit(s[i]) && !XjsNlIsCnNum(s[i])) { i++; continue; }
        size_t k = i;
        while (k < s.size() && (iswdigit(s[k]) || XjsNlIsCnNum(s[k]))) k++;
        if (k >= s.size() || s[k] != L'位') { i = k; continue; }
        size_t e = k + 1;
        if (e + 1 < s.size() && s[e] == L'数' && s[e + 1] == L'字') e += 2;
        else if (e < s.size() && s[e] == L'数') e += 1;
        else { i = k; continue; }
        *at = i; *len = e - i;
        return true;
    }
    return false;
}
/* `首字母是a` / `首字母为B` (2026-11-03 审计缺形): 名字以某个字母打头 —— 参数化生成
   `^[Xx]`。表里只有 首字母大写 那条固定规则, 点名具体字母的写法进不来 */
static bool XjsAiFirstLetterSpan(const std::wstring& s, size_t* at, size_t* len, std::wstring* re) {
    static const wchar_t* const HEAD[] = { L"首字母是", L"首字母为", L"首字母", NULL };
    for (const wchar_t* const* h = HEAD; *h; h++) {
        const size_t hn = wcslen(*h);
        for (size_t p = s.find(*h); p != std::wstring::npos; p = s.find(*h, p + 1)) {
            size_t k = p + hn;
            if (k < s.size() && (s[k] == L'是' || s[k] == L'为')) k++;
            if (k >= s.size()) continue;
            const wchar_t ch = s[k];
            const bool letter = (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z');
            if (!letter) continue;
            *at = p;
            *len = k + 1 - p;
            *re = std::wstring(L"^[") + ch + (wchar_t)towlower(ch) + L"]";
            return true;
        }
    }
    return false;
}
/* 指定"第几集" (`第5集` / `第五集` / `EP12` / `S02E05` / `2x05`) → 按用户给的集数**动态生成**
   一条覆盖几种写法的名称正则 (2026-11-01 用户给的参考形状)。用户报的是编号, 而那一集在文件名里
   可能写成 第5集 / E5 / 05 / S02E05 / 2x05 好几种, 只按字面量搜 `第5集` 会漏掉其余写法。
   前后各钉一道字符类取反闸: 5 不许在 E55 / 15 里被当成"第 5 集"。
   **后顾 `(?<!…)` 在这一族第一次进本表** (口径原先只用前瞻): 引擎是 PCRE2 JIT、定长后顾是
   基本能力, 但按纪律标"需实测" —— 上真机搜一次带集数的文件名才算验过。
   季没明说时 `[Ss][0-9]{1,2}…E<集>` 让季自由; 明说了 (`S02E05` / `2x05`) 就把季也钉死 */
bool XjsAiEpisodeRe(const std::wstring& bodyIn, std::wstring* re) {
    std::wstring b = XjsNlTrim(XjsNlStripTailPleasure(XjsNlTrim(bodyIn)));
    while (!b.empty() && b.back() == L'的') b.pop_back();
    b = XjsNlTrim(b);
    if (b.empty() || b.size() > 20) return false;
    /* 读一个数字: ASCII 或中文数字都收, 回数值与原串 (中文原串要留 —— 生成的正则两种写法都盖) */
    auto num = [](const std::wstring& s, size_t at, long long* v, size_t* len, std::wstring* raw) -> bool {
        size_t k = at;
        while (k < s.size() && iswdigit(s[k])) k++;
        if (k > at) {
            long long x = 0;
            for (size_t i = at; i < k; i++) x = x * 10 + (s[i] - L'0');
            if (x < 1 || x > 9999) return false;
            *v = x; *len = k - at; *raw = s.substr(at, k - at); return true;
        }
        k = at;
        while (k < s.size() && XjsNlIsCnNum(s[k])) k++;
        if (k <= at) return false;
        long long x = 0;
        if (!XjsNlCnNum(s.substr(at, k - at), &x) || x < 1 || x > 9999) return false;
        *v = x; *len = k - at; *raw = s.substr(at, k - at); return true;
    };
    auto skipSp = [](const std::wstring& s, size_t i) { while (i < s.size() && s[i] == L' ') i++; return i; };
    const std::wstring EP = L"集话話回期夜";        /* 一集的计量字 (用户给的那一族) */
    long long ep = 0, season = -1;
    std::wstring epRaw;
    bool hitForm = false;
    do {
        size_t i = 0;
        /* 第5集 / 第五集 */
        if (!b.empty() && b[0] == L'第') {
            i = skipSp(b, 1);
            long long v = 0; size_t ln = 0; std::wstring rw;
            if (num(b, i, &v, &ln, &rw) && i + ln < b.size() && wcschr(EP.c_str(), b[i + ln])) {
                ep = v; epRaw = rw; hitForm = true; break;
            }
        }
        /* 5集 / 12话 (数字直接跟计量字) */
        {
            long long v = 0; size_t ln = 0; std::wstring rw;
            if (num(b, 0, &v, &ln, &rw) && ln < b.size() && wcschr(EP.c_str(), b[ln])) {
                ep = v; epRaw = rw; hitForm = true; break;
            }
        }
        /* S02E05 / s2e5 (季 + 集) */
        if ((b[0] == L'S' || b[0] == L's') && b.size() > 1) {
            long long sv = 0, ev = 0; size_t sl = 0, el = 0; std::wstring srw, erw;
            i = skipSp(b, 1);
            if (num(b, i, &sv, &sl, &srw)) {
                size_t j = skipSp(b, i + sl);
                if (j < b.size() && (b[j] == L' ' || b[j] == L'-' || b[j] == L'_' || b[j] == L'.')) j = skipSp(b, j + 1);
                if (j < b.size() && (b[j] == L'E' || b[j] == L'e') && num(b, skipSp(b, j + 1), &ev, &el, &erw)) {
                    season = sv; ep = ev; epRaw = erw; hitForm = true; break;
                }
            }
        }
        /* E05 / EP12 / ep 12 (集, 季自由) */
        if ((b[0] == L'E' || b[0] == L'e') && b.size() > 1) {
            i = skipSp(b, 1);
            if (i < b.size() && (b[i] == L'P' || b[i] == L'p')) i = skipSp(b, i + 1);
            if (i < b.size() && b[i] == L'.') i = skipSp(b, i + 1);
            long long v = 0; size_t ln = 0; std::wstring rw;
            if (num(b, i, &v, &ln, &rw)) { ep = v; epRaw = rw; hitForm = true; break; }
        }
        /* 2x05 / 2 X 5 (季 x 集) */
        {
            long long sv = 0, ev = 0; size_t sl = 0, el = 0; std::wstring srw, erw;
            if (num(b, 0, &sv, &sl, &srw)) {
                size_t j = skipSp(b, sl);
                if (j < b.size() && (b[j] == L'x' || b[j] == L'X' || b[j] == L'×') &&
                    num(b, skipSp(b, j + 1), &ev, &el, &erw)) {
                    season = sv; ep = ev; epRaw = erw; hitForm = true; break;
                }
            }
        }
    } while (false);
    if (!hitForm) return false;
    const std::wstring epRe = L"0*" + std::to_wstring(ep);            /* E5 与 E05 都算 */
    std::wstring epCn = std::to_wstring(ep);
    if (epRaw != epCn) epCn += L"|" + epRaw;                           /* 第五集 与 第5集 都算 */
    std::wstring r = L"(?<![A-Za-z0-9])(?:[Ss]";
    r += (season > 0) ? (L"0*" + std::to_wstring(season)) : std::wstring(L"[0-9]{1,2}");
    r += L"[ ._-]*[Ee]" + epRe;
    r += L"|[Ee][Pp]?[ ._-]*" + epRe;
    r += L"|";
    r += (season > 0) ? (L"0*" + std::to_wstring(season)) : std::wstring(L"[0-9]{1,2}");
    r += L"[ ._-]*[xX×][ ._-]*" + epRe;
    /* `第/裸数` 两支同样补 `0*` 前导零 (`第5集` 也要中 `第05集`): E/EP/x 三支的 epRe 自带
       `0*`, 这两支漏了 → 搜短形漏长形文件 (2026-11-06 对账; 尾闸 (?![A-Za-z0-9]) 保证
       不会把 15 读成 5) */
    r += L"|第[ ]*0*(?:" + epCn + L")[ ]*[" + EP + L"]";
    r += L"|0*(?:" + epCn + L")[ ]*[" + EP + L"])";
    r += L"(?![A-Za-z0-9])";
    *re = r;
    return true;
}
/* 上面那条生成器的逆 (收口态短显示用): 只认它自己的固定前缀/后缀, 然后按 `0*<数字>` 的位次取数
   —— 出现两次时第一个是季、最后一个是集 (`第2季第5集`), 只出现一次就是集 (`第5集`)。
   不是通用正则解析: 换生成器写法必须同步这里 */
bool XjsAiEpisodeName(const std::wstring& v, std::wstring* name) {
    static const std::wstring HEAD = L"(?<![A-Za-z0-9])(?:[Ss]", TAIL = L"(?![A-Za-z0-9])";
    if (v.size() <= HEAD.size() + TAIL.size()) return false;
    if (v.compare(0, HEAD.size(), HEAD) != 0 || v.compare(v.size() - TAIL.size(), TAIL.size(), TAIL) != 0) return false;
    std::vector<std::wstring> nums;
    for (size_t i = 0; i + 1 < v.size(); i++) {
        if (v[i] != L'0' || v[i + 1] != L'*') continue;
        size_t k = i + 2, x = 0;
        while (k < v.size() && v[k] >= L'0' && v[k] <= L'9') { x = x * 10 + (v[k] - L'0'); k++; }
        if (k == i + 2) continue;
        const std::wstring s = std::to_wstring(x);
        bool seen = false;
        for (const auto& e : nums) if (e == s) { seen = true; break; }
        if (!seen) nums.push_back(s);      /* 同一个数在多条并集里重复出现, 只记一次 */
        i = k - 1;
    }
    if (nums.empty() || nums.size() > 2) return false;
    *name = (nums.size() == 2) ? (L"第" + nums[0] + L"季第" + nums[1] + L"集") : (L"第" + nums.back() + L"集");
    return true;
}
/* 通配符写法 (`文件名符合*.pdf` / `名字是a?c`): `*` = 任意一串, `?` = 一个字, 整名匹配。
   文件名里不能出现 `*`/`?` (Windows 非法字符), 所以这两个符号在这里必是用户当通配写的 */
static bool XjsAiWildcardLiteralRe(const std::wstring& bodyIn, std::wstring* re) {
    const std::wstring b = XjsNlTrim(bodyIn);
    if (b.empty() || b.size() > 200) return false;
    if (b.find(L'*') == std::wstring::npos && b.find(L'?') == std::wstring::npos) return false;
    std::wstring r = L"^";
    for (wchar_t c : b) {
        if (c == L'*') r += L".*";
        else if (c == L'?') r += L".";
        else if (c == L'.' || c == L'(' || c == L')' || c == L'[' || c == L']' ||
                 c == L'{' || c == L'}' || c == L'+' || c == L'^' || c == L'$' ||
                 c == L'|' || c == L'\\') { r += L'\\'; r += c; }
        else r += c;
    }
    r += L"$";
    *re = r;
    return true;
}

/* 文本特征层 (2026-10-19 用户口径 "文件名的类要可扩展(复用)…后续还会支持 @文件内容"):
   同一套规则表 + 同一套解析, 档位差异只有 labels(句首标签) 与 dim。
   多条特征用 和/且/也/又/并/还/同时/以及 连接 = 同档多条条件 (AND);
   `或`/`不是`/`不`/`但` = 逻辑闸, 不猜。只写标签+字面量 (`文件名是报告`) = 一条字面量正则。 */
extern const wchar_t* const XJS_AI_NAME_LABELS[] = {
    L"文件名称", L"文件名字", L"文件的名字", L"文件档名", L"文件名", L"档名", L"名字", L"名称",
    /* `文件夹名包含报告` / `目录名包含项目`: 结果里有一半是文件夹, 用户张口就说"文件夹名"。
       只认"文件夹/目录 + 名字标签"这几种连写, 不收裸 `文件夹` (那是类型词) */
    L"文件夹名称", L"文件夹名字", L"文件夹名", L"目录名称", L"目录名字", L"目录名",
    /* `子` 前缀同族 (2026-11-01): 少了这几条, `子文件夹名字是X` 头上没有标签可用 → 整句读不懂 */
    L"子文件夹名称", L"子文件夹名字", L"子文件夹名", L"子目录名称", L"子目录名字", L"子目录名",
    /* `文件名格式有日期` 的 `文件名格式` = "名字这一栏的格式" 的连写叫法 (2026-10-31 语料);
       后面的 系词(有/是/包含) 由 COP 表照常剥。只收 名字标签+格式 连写, 不收裸 `格式` */
    L"文件名格式", L"名字格式", L"名称格式", L"档名格式",
    /* `字样是ERROR的日志` 的 `字样` = 名字那一段的口语叫法 (2026-10-25 语料) */
    L"字样", NULL
};
extern const wchar_t* const XJS_AI_CONTENT_LABELS[] = {
    /* `文件里面的内容` / `文件中的正文` 这一族是口语最常写的形 (2026-10-21 审计:
       原先只认 `文件内容`, 加了 `里面的` 就整句红字) */
    L"文件里面的内容", L"文件内的内容", L"文件中的内容", L"文件里的内容",
    L"文件里面的正文", L"文件内的正文", L"文件中的正文", L"文件里的正文",
    L"文件内容", L"正文", L"内容", NULL
};
/* 规则表里**自带否定字**的特征 (`没有扩展名` / `不带后缀` = 名字里一个点都没有): 这一族打头时
   取反闸会先把 `没有` 剥掉, 剩下 `扩展名的文件` 被扩展名档读成排除式 → 整句红字
   (2026-10-22 实测 `没有扩展名的文件`)。判据 = 剥掉尾部 `的类型词` 后**整串恰好是表里的一个 key**,
   且这个 key 以否定字打头 (其余特征仍走"标签 + 特征"的正常链路, 不许没标签就凭空生成正则)。
   2026-10-24: 句首的**名称标签**也先剥 —— `文件名没有扩展名` 曾走不进这里, 被取反闸剥掉
   `没有` 后落成 `^(?!.*扩展名)` ("名字不含『扩展名』三个字") = 恒真假条件 (剩余缺口②的 P0);
   只在剥完**仍以否定字打头**时才剥, `文件名无数字` 这类 key 表里没有的照旧红字 */
bool XjsAiTryNegWordRule(const std::wstring& s, XjsNlAiCond* out, std::wstring* typeTail) {
    std::wstring t = XjsNlTrim(s);
    std::wstring tail;
    size_t ts = 0;
    int dir = 0;
    if (XjsNlTypeTail(t, &ts, &dir) && ts > 0 && t[ts - 1] == L'的') {
        tail = XjsNlTrim(t.substr(ts));
        t = XjsNlTrim(t.substr(0, ts - 1));
    }
    static const wchar_t* const NEGHEAD[] = { L"没有", L"不带", L"无", L"不含有", L"不包含", L"不含",
                                              L"不要", L"不需要", L"无需", L"没", L"非",
                                              L"去掉", L"去除", NULL };
    auto startsNeg = [](const std::wstring& x) {
        for (const wchar_t* const* p = NEGHEAD; *p; p++) {
            const size_t n = wcslen(*p);
            if (x.size() >= n && _wcsnicmp(x.c_str(), *p, n) == 0) return true;
        }
        return false;
    };
    if (!startsNeg(t)) {
        bool cutLabel = false;
        for (const wchar_t* const* p = XJS_AI_NAME_LABELS; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0) {
                const std::wstring rest = XjsNlTrim(t.substr(n));
                if (startsNeg(rest)) { t = rest; cutLabel = true; break; }
            }
        }
        (void)cutLabel;
        if (!cutLabel) return false;
    }
    for (const auto& r : XjsAiNameRules()) {
        if (_wcsicmp(t.c_str(), r.key.c_str()) != 0) continue;
        out->dim = XQD_NAME;
        out->value = r.re;
        out->pin = XMODE_REGEX;
        *typeTail = tail;
        return true;
    }
    return false;
}
/* 值外层的引号 (`文件名包含"报价"` / `名字是“报告”`) 只是强调, 不是名字的一部分 ——
   带进正则就成了"名字里含引号"的恒空条件 (2026-10-23 实测)。`「」『』` 一并收。
   引号与尾 `的` 交替剥: `文件名叫"新建文件夹"的` 的尾引号裹在 `的` 前面 —— 只跑一轮
   引号剥离会把 `"` 留在值尾 (恒空正则), 剥完 `的` 必须回头再剥一轮 (2026-10-23
   真实语料实锤 `名字是“报价单”的pdf` → 值=`报价单”`)。
   **尾巴剥离 (类型词/格式词) 发生在本函数之后**, 切走尾巴才暴露出来的闭引号由调用方
   再跑一遍本函数收尾 (2026-10-24 实锤 `文件名包含"报价"的表格` → 值=`报价"`)。 */
void XjsAiStripQuoteDe(std::wstring& t) {
    static const wchar_t* const QUOTE[] = {
        L"\"", L"'", L"“", L"”", L"‘", L"’", L"「", L"」", L"『", L"』", NULL
    };
    for (bool again = true; again && !t.empty();) {
        again = false;
        for (bool cut = true; cut && !t.empty();) {
            cut = false;
            for (const wchar_t* const* q = QUOTE; *q; q++) {
                const size_t n = wcslen(*q);
                if (t.size() > n && t.compare(0, n, *q) == 0) {
                    t = XjsNlTrim(t.substr(n)); cut = true; break;
                }
                if (t.size() > n && t.compare(t.size() - n, n, *q) == 0) {
                    t = XjsNlTrim(t.substr(0, t.size() - n)); cut = true; break;
                }
            }
            if (cut) again = true;
        }
        /* 尾部的 `的` 是句式助词, 不是取值: `文件名叫报告的` / `名字是abc的` 曾把 `报告的`
           整体当字面量 (搜不到任何东西)。**只剥一个且剥完非空** —— `文件名是报告.docx` 的
           `的` 不在尾部, 不受影响 */
        if (t.size() > 1 && t.back() == L'的') {
            t = XjsNlTrim(t.substr(0, t.size() - 1));
            again = true;
        }
    }
}
/* 取值的"计量尾壳"剥除 (`包含合同两个字` / `文件名包含合同这两个字`): `两个字` 是说明
   "要搜的就是『合同』这个词", 不是要搜的字 —— 剥掉留词本体, 否则搜五个字恒空
   (2026-11-06 用户实锤)。**剥完不足 2 字不剥** (`文件名是两个字` 是长度档自己的
   说法, `这两个字` 整串同保)。TextBody 出口 / HaveNameTail 的 X / 包含档值 三处共用 */
void XjsAiStripCountTailSpec(std::wstring& t) {
    if (t.size() > 3 && t.compare(t.size() - 2, 2, L"个字") == 0) {
        static const wchar_t D[] = L"二两三四五六七八九几";
        size_t cutAt = t.size() - 2;                       /* `个字` 起点 */
        if (t[cutAt - 1] != 0 && wcschr(D, t[cutAt - 1])) {
            cutAt -= 1;                                    /* 计量位 (数字/几) 也属于说明 */
            if (cutAt >= 1 && (t[cutAt - 1] == L'这' || t[cutAt - 1] == L'那')) cutAt -= 1;
            if (cutAt >= 2) {
                const std::wstring cut = XjsNlTrim(t.substr(0, cutAt));
                if (!cut.empty()) t = cut;
            }
        }
    }
}
static std::wstring XjsAiTextBody(const std::wstring& raw, const wchar_t* const* labels, bool* labeled,
                                  bool* containsRel, const wchar_t** matchedLabel = NULL,
                                  const wchar_t** matchedCop = NULL, bool nameDim = false) {
    static const wchar_t* const COP[] = {
        /* 正文的"写着/提到/讲的是"一族 (2026-10-23 实测: `里面写着TODO` / `提到预算的文件` /
           `讲的是合同` 整句红字, 而 `正文写着作废` 把 `写着` 一起当成了正文 = 搜"写着作废"四个字)。
           全部按"包含"读 —— `写着X` 说的是正文里有 X */
        L"文件里写着", L"文件里提到", L"文件里讲的是", L"文件里说的是",
        L"里面写着", L"里写着", L"中写着", L"内写着",
        L"里面提到", L"里提到", L"中提到", L"里面讲的是", L"讲的是", L"说的是",
        /* 完成体 `提到了/提到过` (`提到了发票号的pdf` 曾剥 `提到` 后把 `了` 留在值首 =
           搜"了发票号" 恒空, 2026-10-23 真实语料)。整词收, 不在 COP 剥除后裸吃 `了/过` ——
           `文件名是过年报` 的 `过` 是真取值首字 */
        L"提到了", L"提到过", L"讲到了", L"讲到过", L"写到了", L"写到过",
        /* `写了注意事项的txt` / `记录了会议时间` / `谈到涨工资` —— 只收完成体/双字引导,
           裸 `记录/写` 会吃掉以它们开头的真取值 (`文件名是记录.txt`)。
           `讲了/里面写了` 一族与 写着/讲到了 同步 (2026-10-24 语料: `讲了部署流程的文档`/
           `里面写了验收标准的文档` 红, 而 `写了前言的文档`/`里面写着X` 绿 —— 三张表只补了一处) */
        L"里面写了", L"里写了", L"中写了", L"内写了",
        L"里面讲了", L"里讲了", L"中讲了", L"内讲了",
        L"写了", L"记录了", L"谈到", L"说到", L"讲了",
        L"印着", L"印有", L"印的是",
        /* `正文出现机密二字` 的 `出现` 与 提到/讲到 同族 (= 正文里有它)。不补就把 `出现` 留在
           取值里 → 搜"出现机密二字"六个字 = 恒空 (2026-10-29 真实语料) */
        L"里面出现", L"里出现", L"中出现", L"内出现", L"出现过", L"出现",
        L"写着", L"写有", L"写的是", L"提到", L"讲到", L"说的",
        L"里面包含", L"里包含", L"里面含有", L"里含有", L"里面含", L"里含",
        L"中包含", L"中含有", L"中带有", L"中具有", L"中有", L"内包含", L"内含有", L"内有",
        L"里含有", L"里带有", L"里头有", L"里有", L"中间有",
        L"既包含", L"既含有", L"既含", L"既有",
        /* `必须包含` / `务必包含` / `一定要有`: 只表"必须有", 关系仍是包含 (2026-10-21 用户实锤
           `文件名必须包含中文` 读不懂)。**必须放在裸 `要` 之前** —— 长词先剥 */
        L"必须包含", L"必须含有", L"必须带有", L"必须有", L"必须含", L"必须带", L"必须",
        L"务必包含", L"务必含有", L"务必有", L"务必含", L"务必",
        L"一定要包含", L"一定要有", L"一定要",
        L"必需包含", L"必需有", L"必需", L"必含",
        /* 方位 + 带/含 (`名字里带2024` / `文件名中带横杠`): 不补这几条, 整串会被当字面量
           → 生成一条谁也筛不出的正则 (2026-10-22 实测 `名字里带2024的` 搜"里带2024的"这几个字) */
        L"里面带", L"里面含有", L"里头带", L"里带有", L"里带", L"中带", L"内带", L"中带有", L"内带有",
        /* `名字里既有中文又有数字`: `里既有` 是 `既有` 的方位写法 (2026-10-23 语料) */
        L"里既有", L"中既有", L"内既有",
        L"符合", L"匹配", L"满足", L"名叫", L"名为", L"称作",
        /* `内含密码的文档` 的 `内含` = 里面含有 的连写 (2026-10-25 语料; 三张表同轮同步) */
        L"内含",
        L"叫做", L"叫", L"完全等于", L"等于", L"就是", L"包含", L"含有", L"带有", L"具有", L"需要", L"是", L"为", L"在",
        /* `涉及数据安全的资料`: 涉及 = "内容里有它" 的正式书面形 (2026-11-06 行业语料) */
        L"涉及",
        /* 记忆/不确定口气 (`文件名我记得有括号` / `名字大概是纯数字` / `文件名印象中带年份`):
           用户回忆一段文件名时的前缀, 不改变取值。2026-11-01 实锤: 不剥就整句红字, 而且残料里
           那个 `得` 撞上"回退成字面量"的排他闸 → 报错指到 `号` 这种莫名其妙的字。
           只收**带主语或带动宾的整词** —— 裸 `记得`/`印象` 会吃掉真取值 (`文件名有印象`)。
           长词写前面 (本表按表序取第一个命中, 与 CONTAINS_COP 不同) */
        L"我印象中有", L"我印象里", L"我印象中", L"我记得有", L"我记得是", L"具体忘了",
        L"记不太清", L"好像记得", L"似乎记得", L"印象中", L"印象里", L"我记得",
        L"好像有", L"好像是", L"似乎有", L"似乎是", L"应该是", L"应当是", L"估计是",
        L"大概是", L"可能是", L"记不清", L"好像", L"似乎", L"应该", L"应当", L"估计",
        L"大概", L"可能", L"忘了", L"含", L"带", L"有", L"要", L"以",
        /* `名字像日期的文件` 的 `像` 与 是/为 同类系词 (主 COP 表 6435 行那张早有 `像`,
           这一张缺 → 残段 `像日期` 规则认不出、字面量又要搜这三个字 = 红字, 2026-10-29 语料) */
        L"像", NULL
    };
    /* 关系词决定字面量正文能不能用 `和` 拆成多条: `内容包含A和B` = 同时含 A、B;
       `文件名是A和B` 是整名字面量, 不拆。**必须与上面的 COP 表同步** (主表有而这里没有
       = 同义异构: `正文里出现A和B` 曾整串当一个字面量搜, 恒空 —— 2026-10-29 对账补齐) */
    static const wchar_t* const CONTAINS_COP[] = {
        L"文件里写着", L"文件里提到", L"文件里讲的是", L"文件里说的是",
        L"里面写着", L"里写着", L"中写着", L"内写着",
        L"里面提到", L"里提到", L"中提到", L"写着", L"写有", L"印着", L"印有", L"印的是", L"提到", L"讲到", L"讲的是", L"说的是", L"说的",
        L"里写有", L"里写着", L"里写到", L"里讲到", L"里提到过",
        L"提到了", L"提到过", L"讲到了", L"讲到过", L"写到了", L"写到过", L"写了", L"记录了", L"谈到", L"说到",
        L"内含",
        /* `带有关键词X` / `关键词是X` = 正文里搜那几个字 (2026-11-07 行业级普查 族31:
           这一族原先被元数据表抢走, 谎报"没有关键词这一列")。裸 `关键词` 不进表 ——
           `关键词提取` 这类名字里的词会被切走 */
        L"带有关键词", L"含有关键词", L"包含关键词", L"有关键词", L"关键词是", L"关键词为",
        L"里面写了", L"里写了", L"中写了", L"内写了",
        L"里面讲了", L"里讲了", L"中讲了", L"内讲了", L"讲了",
        /* 出现/讲到 的方位形与完成体 (`正文里出现TODO和FIXME` / `内容出现过X和Y` / `正文讲到A和B`) */
        L"里面出现", L"里出现", L"中出现", L"内出现", L"出现过",
        L"里面包含", L"里包含", L"里面含有", L"里含有", L"里面含", L"里含",
        L"中包含", L"中含有", L"中带有", L"中具有", L"中有", L"内包含", L"内含有", L"内有",
        /* `既有…又有…` 是存在性关系 (COP 表有而这里漏, 2026-11-06 对账补): `文件名既有六位
           数字又有中文` 漏置包含关系 → 位数档出 `^[0-9]{6}$` 整名锚定 ∧ 含中文 = 恒空假条件 */
        L"既包含", L"既含有", L"既含", L"既有", L"里既有", L"中既有", L"内既有",
        L"必须包含", L"必须含有", L"必须带有", L"必须有", L"必须含", L"必须带", L"必须",
        L"务必包含", L"务必含有", L"务必有", L"务必含", L"务必",
        L"一定要包含", L"一定要有", L"一定要", L"必需包含", L"必需含有", L"必需有", L"必需含", L"必需",
        L"里面带", L"里头带", L"里带有", L"里带", L"中带", L"内带", L"符合", L"匹配", L"满足",
        L"里有", L"中有", L"内有", L"里头有", L"中间有", L"中带有", L"内带有",
        /* 记忆口气以 `有` 收尾 = 存在性 (`文件名我记得有六位数字`): 漏它同样漏置包含关系,
           整名锚定把"名字里有一段 6 位"读成"整个名字正好 6 位" (2026-11-06 对账补) */
        L"我印象中有", L"我记得有", L"好像有", L"似乎有", L"需要",
        L"涉及", L"包含", L"含有", L"带有", L"具有", L"含", L"带", L"有", L"出现", NULL
    };
    static const wchar_t* const LEADJOIN[] = {
        L"并且", L"而且", L"同时", L"以及", L"还有", L"也", L"又", L"并", L"还", L"且", L"和", NULL
    };
    /* 句首客套/祈使 (`搜索文件内容:123`) 与范围词先剥, 档位标签才认得出。
       量词也剥 (`找一个文件名是数字开头的视频` 的 `一个`): 本档只认标签与规则表,
       句首量词必是噪声 —— 不必等 XjsAiNormHead 的"剥完还得是合法条件头"那道闸。 */
    /* 整串本身就是一条规则 (`全部大写` / `仅含数字` / `和号开头`): 任何句首剥离都不做 ——
       ① 剥量词会把 `全部大写` 放宽成"含大写";
       ② ScopeStrip 会剥掉 `仅含数字` 的 `仅` → 只剩 `含数字` (整名锚定静默变"包含");
       ③ LEADJOIN 会剥掉 `和号…` 的 `和` → `号` 再也认不出 (2026-10-21 审计)。
       判据必须先打在**原文**上: 等剥完再判就已经把字吃掉了。 */
    auto isWholeRule = [](const std::wstring& x) {
        for (const auto& r : XjsAiNameRules())
            if (_wcsicmp(x.c_str(), r.key.c_str()) == 0) return true;
        return false;
    };
    std::wstring t = XjsNlTrim(raw);
    bool wholeRule = isWholeRule(t);
    if (!wholeRule) {
        t = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(t)));
        wholeRule = isWholeRule(t);      /* `找纯数字` 剥掉祈使后正好是规则名 */
    }
    for (; !wholeRule;) {
        size_t qn = 0;
        if (!XjsNlQuantHead(t, &qn) || qn < 2) break;   /* 裸量词 `只` 与副词同形, 不剥 */
        t = XjsNlTrim(t.substr(qn));
    }
    *labeled = false;
    if (containsRel) *containsRel = false;
    if (matchedCop) *matchedCop = NULL;
    /* 句首连接词 (`也包含中文` / `并且包含英文`): 子句切开后第二段常带。
       整串本身是规则时不剥 (`和号开头` 的 `和` 是取值首字)。 */
    for (; !wholeRule;) {
        bool cut = false;
        for (const wchar_t* const* p = LEADJOIN; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0) {
                t.erase(0, n); t = XjsNlTrim(t); cut = true; break;
            }
        }
        if (!cut) break;
    }
    /* 档位标签 (`文件名` / `文件内容`) —— **最长命中优先**，表序只决定同长先后。
       原先按表序取第一个命中的，于是 `文件名字是X` 被 3 字的 `文件名` 抢先剥掉、
       剩下 `字是X` 当成取值 (2026-11-01 用户实锤)。与规则层同一判据，别再依赖"长词写前面" */
    {
        const wchar_t* best = NULL;
        for (const wchar_t* const* p = labels; p && *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0 && (!best || n > wcslen(best))) {
                /* `文件名字母开头` 的 `字` 属于 `字母` (是 `文件名` + `字母开头`), 不是
                   `文件名字` 标签: 标签以 `字` 收尾、正文又以 `母` 打头时跳过 (2026-12-03 语料:
                   剥成 `母开头` → `^母` 的假锚定) */
                if (t[n - 1] == L'字' && t[n] == L'母') continue;
                best = *p;
            }
        }
        if (best) {
            t.erase(0, wcslen(best)); t = XjsNlTrim(t); *labeled = true;
            if (matchedLabel) *matchedLabel = best;
            /* `文件名的扩展名是txt` / `文件名的后缀是文档`: 标签后的 `的` 是所属助词,
               后面紧跟扩展名标签时剥掉, 好让扩展名改判接住 (2026-12-03 语料此前落
               NAME[的扩展名是txt] 恒空)。只在**名称档**做, 内容档的 `的` 可能真是正文 */
            if (nameDim && !t.empty() && t[0] == L'的') {
                static const wchar_t* const EXT_LAB_AFTER[] = {
                    L"扩展名", L"后缀名", L"后缀", L"扩展", L"格式", L"类型", NULL };
                for (const wchar_t* const* p = EXT_LAB_AFTER; *p; p++) {
                    const size_t n = wcslen(*p);
                    if (t.size() > 1 + n && t.compare(1, n, *p) == 0) {
                        t = XjsNlTrim(t.substr(1));
                        break;
                    }
                }
            }
        }
    }
    /* 系词/关系词 (`是把` / `包含` / `叫` / `里包含`…); 允许剥到空 */
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = COP; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() >= n && _wcsnicmp(t.c_str(), *p, n) == 0) {
                /* 名称档的 `中间有X` **不剥**: 它是位置修饰 (`中间有横杠` = 横杠不在首尾),
                   剥掉就退化成"包含横杠" (2026-12-03 语料)。内容档照旧按包含读 */
                if (nameDim && wcscmp(*p, L"中间有") == 0) continue;
                if (matchedCop) *matchedCop = *p;   /* 记下贴着正文的那颗关系词 (是=整名判据用) */
                if (containsRel)
                    for (const wchar_t* const* q = CONTAINS_COP; *q; q++)
                        if (n == wcslen(*q) && _wcsnicmp(*p, *q, n) == 0) { *containsRel = true; break; }
                /* `里面写着X` / `提到X` / `讲的是X`: 这几个词自己就点明了"说的是正文",
                   没写 `内容/正文` 标签也该算内容档 —— 否则 `labeled=false` 在字面量分支被
                   一律拒收, 整族红字 (2026-10-23 实测)。**只对内容档生效**: 名字档若也认,
                   `写着TODO的文件` 会被读成"名字含TODO"(错档, 用户说的是正文) */
                if (labeled && labels && labels == XJS_AI_CONTENT_LABELS) {
                    static const wchar_t* const CONTENT_COP[] = {
                        L"文件里写着", L"里面写着", L"里写着", L"中写着", L"内写着",
                        L"里面提到", L"里提到", L"中提到", L"写着", L"写有", L"写的是",
                        L"印着", L"印有", L"印的是",
                        L"提到了", L"提到过", L"讲到了", L"讲到过", L"写到了", L"写到过",
                        L"写了", L"记录了", L"谈到", L"说到", L"内含",
                        L"里面写了", L"里写了", L"中写了", L"内写了",
                        L"里面讲了", L"里讲了", L"中讲了", L"内讲了", L"讲了",
                        L"提到", L"讲到", L"讲的是", L"说的是", L"说的", NULL
                    };
                    for (const wchar_t* const* q = CONTENT_COP; *q; q++)
                        if (n == wcslen(*q) && _wcsnicmp(*p, *q, n) == 0) { *labeled = true; break; }
                }
                t.erase(0, n); t = XjsNlTrim(t); cut = true; break;
            }
        }
        if (!cut) break;
    }
    /* 标签后的冒号 (`文件内容:123` / `文件名：123`) 是分隔符, 不属于值 */
    while (!t.empty() && (t[0] == L':' || t[0] == L'：')) { t.erase(0, 1); t = XjsNlTrim(t); }
    XjsAiStripQuoteDe(t);
    /* `文件名带ERROR字样` 的尾 `字样` = 计量尾壳 (说的就是那几个字), 不是要搜的字;
       剥完为空 = 整串就是这两个字 = 保留 (可能是真取值, 2026-10-25 语料: 值=`ERROR字样` 恒空) */
    if (t.size() > 2 && t.compare(t.size() - 2, 2, L"字样") == 0) {
        const std::wstring cut = XjsNlTrim(t.substr(0, t.size() - 2));
        if (!cut.empty()) t = cut;
    }
    /* `包含合同两个字` 的 `两个字` = 计量说明, 剥掉留词本体 (函数头有完整口径) */
    XjsAiStripCountTailSpec(t);
    return t;
}
/* 字面量正文的 AND 连接 (`内容包含TODO和洗澡`): 关系词是"包含"时, 两侧是两条独立条件。
   返回假 = 没有可用连接 (或切开后有空段), 调用方按整条字面量处理。 */
static bool XjsAiSplitLiteralAnd(const std::wstring& body, std::vector<std::wstring>* parts) {
    static const wchar_t* const AND[] = {
        L"又有", L"也有", L"同时", L"以及", L"并且", L"而且", L"还有", L"和", L"与", L"及", L"且", L"也", L"又", L"并", L"还", L"跟", NULL
    };
    parts->clear();
    std::wstring cur;
    for (size_t i = 0; i < body.size();) {
        const wchar_t* hit = NULL;
        size_t hn = 0;
        for (const wchar_t* const* p = AND; *p; p++) {
            const size_t n = wcslen(*p);
            if (body.compare(i, n, *p) == 0) { hit = *p; hn = n; break; }
        }
        /* `跟` 的复合词闸 (`客户跟进` / `跟踪记录` 不是并列): 跟 后面站着这些字时它是
           那个词的一半。同 不收 —— 相同/同时/同步/同一 撞得太宽 (2026-11-13 审计;
           扩展名/路径/时间三档的连接词表都早收了 跟, 唯独包含/特征层漏) */
        if (hit && wcscmp(hit, L"跟") == 0 && i + 1 < body.size() &&
            wcschr(L"进踪随前上头", body[i + 1])) { cur += body[i++]; continue; }
        if (hit) {
            const std::wstring t = XjsNlTrim(cur);
            if (t.empty()) return false;
            parts->push_back(t);
            cur.clear();
            i += hn;
            continue;
        }
        cur += body[i++];
    }
    const std::wstring t = XjsNlTrim(cur);
    if (t.empty()) return false;
    parts->push_back(t);
    return parts->size() > 1;
}
/* 取反一条名称/内容正则 (2026-10-21 用户确认引擎是 PCRE2 JIT, 前瞻直接可用):
   `^[0-9]` (数字开头) → `^(?![0-9])` · `^[0-9]{8}$` (纯8位) → `^(?![0-9]{8}$)` ·
   `\p{sc:Han}` (含中文) → `^(?!.*\p{sc:Han})`。锚点已经有的 `^` 不重复, 未锚定的补 `.*` 走到尾 */
std::wstring XjsAiNegateRe(const std::wstring& re) {
    return XjsAiRegexGen::Negate(re);
}
/* 否定前缀词表 (长词在前; 表序 = 语义 —— 同一位置先吃长词, 否则 `不能包含` 会被 `不`
   拆成 `能包含`)。两处共用这一份: ① XjsAiNegHead 的前导否定; ② XjsAiNegSplitAt 的
   "段中否定分界"扫描 (正反混写 `包含中文和不包含数字`, 2026-11-14 工单池第1族)。
   各档的否定词语义都在这里调, 别在调用方抄第二张 */
static const wchar_t* const XJS_AI_NEG_HEADS[] = {
    /* `不可带有/不可有` 与 不可包含/不可含有 对称 (缺它时裸 `不` 兜底命中, word 不含"带"
       → containsRel 不置位, `文件名不可带有空格` 曾出 "不含『可带有空格』" 的假条件);
       `不能有` 曾重复登记两次, 后一条不可达 (2026-10-29 对账去重) */
    L"不可以包含", L"不可以含有", L"不可以带有", L"不可以", L"不能包含", L"不能含有",
    L"不能带有", L"不能带", L"不能有", L"不能含", L"不能", L"不可包含", L"不可含有", L"不可带有", L"不可有", L"不要包含",
    L"不要含有", L"不要带有", L"不要有", L"不要含", L"不许包含", L"不许有", L"不许", L"禁止包含",
    L"禁止含有", L"禁止有", L"禁止", L"不包括有", L"不包括", L"不包含", L"不含有", L"不带有", L"不带", L"不含", L"没有",
    L"不有", L"不是", L"不要", L"排除", L"剔除", L"去掉", L"去除", L"非",
    /* `内容不提到价格` / `正文没写金额` 的否定动词 (`提到/写到/讲到` 是 COP 的否定形):
       不收的话 `不` 先剥、剩 `提到价格` 整段当取值, 取反的是动词而不是宾语
       (2026-10-24 语料: 出 `^(?!.*(?:提到价格))` —— 用户说的是"不提价格")。
       必须排在裸 `不` 之前 (表按数组序扫第一个命中) */
    L"不提到", L"不写到", L"不讲到", L"不谈到", L"没提到", L"没写到", L"不", NULL
};
/* 特征层的**前导**否定词 (`文件名不是数字开头` / `文件名不包含数字` / `内容不含TODO`)。
   剥完剩下的正文照常走规则层, 出来的每条正则一起取反 (`不包含中文和数字`
   = 既不含中文也不含数字 ✓ 两个条件各自取反再 AND 正好)。段中的否定词不再一律红字:
   逻辑闸红字之前先按 XjsAiNegSplitAt 分界试一次正反混写 (见 XjsAiTextFeatures 那一支) */
bool XjsAiNegHead(std::wstring& body, std::wstring* word) {
    /* 方位词后接否定 (`文件名里没有大写` / `内容里没有TODO` / `名字中不含数字`): 方位只是
       "在哪一段"的修饰, 否定仍是主角 —— 不先跨过方位词, 这句会被字面量路径吃成 `里没有TODO`
       (2026-10-22 实测: `内容里没有TODO的文件` 出成 正文含`里` + Ext!='todo' 两颗假的) */
    static const wchar_t* const LOC[] = {
        L"里面", L"里头", L"中间", L"内部", L"里", L"中", L"内", NULL };
    for (const wchar_t* const* p = LOC; *p; p++) {
        const size_t n = wcslen(*p);
        if (body.size() <= n || _wcsnicmp(body.c_str(), *p, n) != 0) continue;
        std::wstring rest = XjsNlTrim(body.substr(n));
        if (!XjsAiNegHead(rest, word)) continue;   /* 跨过方位词必须真认得出否定词, 否则不动原串 */
        body = rest;
        return true;
    }
    /* **长词在前** (先匹配整词组, 否则 `不能包含` 会被 `不` 拆成 `能包含`) —— 表在文件头 */
    for (const wchar_t* const* p = XJS_AI_NEG_HEADS; *p; p++) {
        const size_t n = wcslen(*p);
        /* `>=` 而不是 `>`: 整句就是这个词 (`文件名不能包含`) 也得整词命中 ——
           少了等号, 短词 `不能` 先吃掉, 剩下的 `包含` 当正文, 出成 `^(?!.*包含)` 这种假条件 */
        if (body.size() >= n && _wcsnicmp(body.c_str(), *p, n) == 0) {
            body = XjsNlTrim(body.substr(n));
            if (word) *word = *p;               /* 交给调用方判"这条否定词里有没有包含/带有" */
            return !body.empty();
        }
    }
    return false;
}
/* 这个否定词是不是**删除动词** (只在值首闸用, 见 XjsAiTextFeatures 里那道特征证明) */
static bool XjsAiNegDeletionHead(const std::wstring& w) {
    static const wchar_t* const DEL[] = { L"排除", L"剔除", L"去掉", L"去除", L"非", NULL };
    for (const wchar_t* const* p = DEL; *p; p++) if (w == *p) return true;
    return false;
}
/* 正反混写的**分界扫描**: 正文里第一个"段中否定词"的位置 (从下标 1 起; 0 = 前导否定,
   由 XjsAiNegHead 管)。只收 ≥2 字且非删除动词的否定词 —— 裸 `不`/`非` 单字在取值里
   同形太多 (`不同`/`南非`), 拿它们切必误伤; 删除动词 (排除/剔除/去掉/去除) 在值首有
   "特征证明"那道兜底闸, 段中切了反而把"删除动词 + 非特征词"读成否定 (静默换义)。
   回 npos = 没有可分界处。与 XjsAiNegHead 共用 XJS_AI_NEG_HEADS 一张表 */
static size_t XjsAiNegSplitAt(const std::wstring& body) {
    size_t best = std::wstring::npos;
    for (const wchar_t* const* p = XJS_AI_NEG_HEADS; *p; p++) {
        if (wcslen(*p) < 2 || XjsAiNegDeletionHead(*p)) continue;
        const size_t at = body.find(*p, 1);
        if (at != std::wstring::npos && (best == std::wstring::npos || at < best)) best = at;
    }
    return best;
}
/* 左截的**方位/结构字闸**: 左截里带着这些字, 那截多半是"朝哪头"的修饰残渣
   (`文件名前面不是数字` 的左截=`前面`), 该交回 ⑭ 方位归一那条旧路, 不许在分界支
   把它收成字面量 (静默出一条搜"前面"两个字的假条件)。只收两字以上的方位/结构词 ——
   单字 (上/下/中/里) 会误杀 `中文`/`内容` 这类真取值 */
static bool XjsAiNegSplitLeftDirty(const std::wstring& left) {
    static const wchar_t* const POS[] = {
        L"开头", L"结尾", L"开始", L"结束", L"打头", L"收尾", L"起始",
        L"末尾", L"尾部", L"尾巴", L"最后", L"前面", L"前边", L"前头", L"前部", L"前端",
        L"后面", L"后边", L"后头", L"中间", L"其中", L"里面", L"里边", L"里头", NULL };
    for (const wchar_t* const* p = POS; *p; p++)
        if (left.find(*p) != std::wstring::npos) return true;
    return false;
}
/* 否定词**紧后面**站着连接词 = 那截是残句 (`没有和数字` —— 段限定摘走裸标签后剩下的
   形状), 把它读成"¬数字"是猜: 否定和取值之间隔着一个连接词, 极性管到谁说不清 → 拒分。
   在副本上剥否定词, 不动调用方的串 */
/* 特征层的"多项 AND"连接词 (值一级: `中文和数字` / `TODO以及FIXME`)。
   三处共用: ① 正面特征并集支判"句里有没有 AND" (有则 `、` 不当任一);
   ② 正反混写分界切出的左截, 尾上挂着的连接词是切点残渣、按这里剥;
   ③ 否定词紧后跟着连接词的残句闸 (XjsAiNegFollowedByJoin) */
static const wchar_t* const XJS_AI_FEAT_AND[] = {
    L"以及", L"并且", L"而且", L"同时", L"还有", L"和", L"与", L"及", L"且", L"并", L"也", L"又", L"跟", NULL
};
static bool XjsAiNegFollowedByJoin(const std::wstring& side) {
    std::wstring probe = side;
    std::wstring nw;
    if (!XjsAiNegHead(probe, &nw)) return false;
    probe = XjsNlTrim(probe);
    for (const wchar_t* const* p = XJS_AI_FEAT_AND; *p; p++)
        if (probe.compare(0, wcslen(*p), *p) == 0) return true;
    return false;
}
/* 这一截的**开头**站不站着一个已知特征词 (`数字` `大写` `日期` `数字开头` `中文和`…)。
   特征层的规则表按 key 命中整句/整段, 这里只问"前缀是不是某条 key", 不产正则 */
static bool XjsAiFeatureAtHead(const std::wstring& s) {
    if (s.empty()) return false;
    for (const auto& r : XjsAiNameRules())
        if (r.key.size() <= s.size() && s.compare(0, r.key.size(), r.key) == 0) return true;
    return false;
}
/* 这一条正则是不是"**单个字符类**"形状 (`[0-9]` / `[()（）]` / `\p{sc:Han}` / 裸一个字符)。
   是的话回它禁止的字符集内容 (给 XjsAiMergeForbidden 合并用), 否则回假。
   **不收**的三种: `[^…]` 取反类 (`符号` = 非数字非字母非汉字 —— 它禁的是"一整个补集",
   合并成一个类表达不了, 走前瞻)、带 `^`/`$`/量词的整名类 (`纯数字` `八位数字`)、多字符模式
   (`邮箱` `日期格式` `手机号`) —— 后两类前瞻正好是它们该有的反形 */
bool XjsAiClassBody(const std::wstring& re, std::wstring* body) {
    if (re.empty()) return false;
    if (re == L"\\p{sc:Han}") { *body = re; return true; }                 /* 中文 = 表里已验证的写法 */
    if (re.size() == 1) {                                                   /* 空格 / 下划线 / 横杠 */
        const wchar_t c = re[0];
        if (wcschr(L"\\^$.|?*+()[]{}", c)) return false;
        *body = (c == L'-') ? L"\\-" : std::wstring(1, c);
        return true;
    }
    if (re.front() != L'[' || re.back() != L']' || re.size() < 3) return false;
    const std::wstring inner = re.substr(1, re.size() - 2);
    if (inner.empty() || inner[0] == L'^') return false;                   /* 取反类 / 空类 */
    if (inner.find(L'[') != std::wstring::npos || inner.find(L']') != std::wstring::npos ||
        inner.find(L'{') != std::wstring::npos) return false;              /* 嵌套 / 量词: 不是"一个类" */
    *body = inner;
    return true;
}
/* 多条"不含 X" 合成**一颗**取反类 (`文件名不能包含数字和英文` → `^[^0-9A-Za-z]*$`)。
   与逐条前瞻是同一件事, 但一条正则更短、胶囊只占一颗、复制出去也更好读
   (2026-10-21 用户给的形状就是这个)。去重按字符集字面整段拼, 顺序按用户写的先后 */
std::wstring XjsAiMergeForbidden(const std::vector<std::wstring>& bodies) {
    return XjsAiRegexGen::MergeForbidden(bodies);
}

/* ==================== 形状族单一入口（第 2 批） ====================
   这一层的职责只有“按固定优先级试形状 + 把结果装进 XjsAiPattern”：
   位置 / 双锚字面量 / 边缘集合 / 符号数量 / 重复 / 单字符 / 全字符 / 组成 / 顺序 / 英文词。
   具体正则仍由各 XjsAi*SpecRe 编译器产出；等下一批搬实现时，这里就是唯一改排序的地方。 */
bool XjsAiRegexGen::TryShape(const std::wstring& body, bool containsRel, XjsAiPattern* pattern) {
    if (!pattern) return false;
    std::wstring re;
    if (!(XjsAiPositionSpecRe(body, &re) || XjsAiBothAnchorLiteralRe(body, &re) ||
          XjsAiEdgeSetRe(body, &re) ||
          XjsAiSymbolCountSpecRe(body, &re) || XjsAiRepeatSpecRe(body, &re) ||
          XjsAiOneCharSpecRe(body, &re) || XjsAiAllCharSpecRe(body, &re) ||
          XjsAiComposeSpecRe(body, &re) || XjsAiOrderSpecRe(body, &re) ||
          (!containsRel && XjsAiEnglishWordSpecRe(body, &re))))
        return false;
    pattern->value = re;
    pattern->pin = XMODE_REGEX;
    pattern->target = XJT_UNSET;
    return true;
}

bool XjsAiRegexGen::TryNegatedShape(const std::wstring& body, XjsAiPattern* pattern) {
    if (!pattern) return false;
    std::wstring re;
    if (!(XjsAiSymbolCountSpecRe(body, &re) || XjsAiAllCharSpecRe(body, &re) ||
          XjsAiComposeSpecRe(body, &re) || XjsAiOneCharSpecRe(body, &re)))
        return false;
    pattern->value = Negate(re);
    pattern->pin = XMODE_REGEX;
    pattern->target = XJT_UNSET;
    return true;
}

bool XjsAiRegexGen::TryCountPair(const std::wstring& body, XjsAiPattern* first, XjsAiPattern* second) {
    if (!first || !second) return false;
    std::wstring r1, r2;
    if (!XjsAiCountPairRe(body, &r1, &r2)) return false;
    first->value = r1;
    first->pin = XMODE_REGEX;
    first->target = XJT_UNSET;
    second->value = r2;
    second->pin = XMODE_REGEX;
    second->target = XJT_UNSET;
    return true;
}

bool XjsAiRegexGen::TryBuild(const std::wstring& body, bool containsRel, XjsAiBuildResult* result) {
    if (!result) return false;
    *result = XjsAiBuildResult{};
    std::wstring re;
    if (ExtLength(body, &re)) {
        result->kind = XAB_EXT_LENGTH;
        result->first.value = re;
        result->first.pin = XMODE_REGEX;
        result->first.target = XJT_EXT;
        return true;
    }
    std::wstring ext;
    if (ExtPhrase(body, containsRel, &ext)) {
        result->kind = XAB_EXT_PHRASE;
        result->extValue = ext;
        return true;
    }
    XjsAiPattern p1, p2;
    if (TryCountPair(body, &p1, &p2)) {
        result->kind = XAB_PAIR;
        result->first = p1;
        result->second = p2;
        return true;
    }
    if (TryShape(body, containsRel, &p1)) {
        result->kind = XAB_SHAPE;
        result->first = p1;
        return true;
    }
    return false;
}

/* `bareLiteral` = 这一截是**并集里的一侧** (`文件名包含报告或总结` 的 `报告`): 标签已经在外层
   剥掉了, 侧里没有标签也不许当成"没写标签的字面量"退回红字。
   `outerExistential` = 同理, 外层那句的关系词是存在性的 (`名字有4位数字或中文` 的 `有` 管两侧):
   每一侧是从头重解析的, 看不见外层那个已被 COP 剥掉的 `有` —— 不传下去, 位数侧会退回**锚定形**
   (整个名字就是 4 位), 与另一侧的"光身"字符类混在一句里 → 撞上"两侧锚向说不清就红字"那道闸 */
bool XjsAiTextFeatures(const std::wstring& raw, const wchar_t* const* labels, int dim,
                              std::vector<XjsNlAiCond>* out, bool bareLiteral,
                              bool outerExistential) {
    /* `文件夹的名字是数字开头的` = 外层对象(文件夹) + 名字条件. `文件夹的` 是所属短语,
       不是文件名标签 (文件名的标签已在 XJS_AI_NAME_LABELS 里); 剥掉它并补一颗类型条件.
       名字档与内容档都有这一族 (`文档的内容包含数字` = 外层对象(文档) + 正文条件); 只有
       `文件夹的/目录的` 那张字面表是名字档专属 —— 目录没有正文。 */
    std::wstring bodyRaw = raw;
    std::wstring outerExt;
    /* 正文/名字的"但-双条件" (`内容包含TODO但不包含FIXME`): 第二颗否定取值这一档表达不了,
       残段会被扩展名档当成"排除某个格式"接走 (`EXT != fixme`) —— 拼出来是两条互不相干的
       条件, 静默丢掉用户的本意。整句红字 (2026-11-11 探针锁红)。单条件否定
       (`内容不包含FIXME`) 不受影响 —— 那是取反档自己的合法形状 */
    if (dim == XQD_CONTENT) {
        static const wchar_t* const BUTNEG[] = {
            L"但是不包含", L"但不包含", L"但是不含", L"但不含",
            L"但是不包括", L"但不包括", L"但是没有", L"但没有", NULL };
        for (const wchar_t* const* p = BUTNEG; *p; p++)
            if (raw.find(*p) != std::wstring::npos) return false;
    }
    if (dim == XQD_NAME || dim == XQD_CONTENT) {
        std::wstring t = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(raw)));
        for (;;) {
            size_t qn = 0;
            if (!XjsNlQuantHead(t, &qn) || qn < 2) break;   /* 裸量词 `只` 与副词同形, 不剥 */
            t = XjsNlTrim(t.substr(qn));
        }
        if (dim == XQD_NAME) {
            static const struct { const wchar_t* pre; const wchar_t* ext; } OUTER[] = {
                { L"子文件夹的", L"子文件夹" }, { L"子目录的", L"子目录" },
                { L"文件夹的", L"文件夹" }, { L"目录的", L"目录" }, { NULL, NULL }
            };
            for (const auto* o = OUTER; o->pre; o++) {
                const size_t n = wcslen(o->pre);
                if (t.size() > n && _wcsnicmp(t.c_str(), o->pre, n) == 0) {
                    outerExt = o->ext;
                    bodyRaw = XjsNlTrim(t.substr(n));
                    break;
                }
            }
        }
        /* 格式词也能当所属主语 (2026-10-22 用户实锤 `视频的文件名包含中文` = 说的是**这些视频**的名字,
           不是文件夹的名字): 上面那张表只列了 文件夹/目录 一族, 而"某某的名字"里的某某可以是任何格式词。
           判据收紧三处, 免得抢走别的形状: ① `的` 后面必须真站着本档标签 (文件名/名字/名称…、内容/正文…);
           ② 前面那截得是扩展名档编得出的格式词; ③ 纯类型词不走这里 (名字档由上面那张表管
           `子文件夹`→`文件夹` 那种换算)。`视频的文件夹` 那类尾带类型词的早在 ②c3 被目录内容档接走, 到不了这里 */
        if (outerExt.empty()) {
            auto labelHead = [&](const std::wstring& r) {
                for (const wchar_t* const* p = labels; *p; p++) {
                    const size_t n = wcslen(*p);
                    if (r.size() > n && _wcsnicmp(r.c_str(), *p, n) == 0) return true;
                }
                return false;
            };
            /* 主语与标签之间还能夹方位词与 `的` (`文档里的内容包含数字` / `文档的里面的正文…`):
               它们只交代"说的是这一档", 不属于取值。**每剥一层先看标签认不认** —— `内容` 这类
               标签自己就以方位字打头, 先贪剥会把 `内容` 啃成 `容` (2026-10-27 探针实锤) */
            auto throughLoc = [&](std::wstring r) {
                for (;;) {
                    if (labelHead(r)) return r;
                    bool cut = false;
                    if (!r.empty() && r[0] == L'的') { r = XjsNlTrim(r.substr(1)); cut = true; }
                    else {
                        static const wchar_t* const LOC[] = {
                            L"里面", L"里边", L"里头", L"中间", L"内部", L"里", L"中", L"内", NULL };
                        for (const wchar_t* const* p = LOC; *p; p++) {
                            const size_t n = wcslen(*p);
                            if (r.size() > n && _wcsnicmp(r.c_str(), *p, n) == 0) {
                                r = XjsNlTrim(r.substr(n));
                                cut = true;
                                break;
                            }
                        }
                    }
                    if (!cut) return r;
                }
            };
            /* 内容档的裸 `文件` 主语 (`文件的内容包含数字` / `文件里的正文…`): 正文本来就只可能在
               文件里, 这一截**只剥不补**条件 —— 补一颗 EXT[文件] 会把今天 `文件内容包含数字` 的
               生成物改成两颗, 那是无谓的口径漂移。`文件夹的内容` / `目录的内容` 仍不认 (目录没有正文) */
            auto fileTypeOwner = [&](const std::wstring& o) {
                int td = -1;
                return dim == XQD_CONTENT && XjsNlTypeExpr(o, &td) && td == 0;
            };
            auto ownerOk = [&](const std::wstring& o) {
                if (o.empty()) return false;
                int td = -1;
                if (XjsNlTypeExpr(o, &td)) return fileTypeOwner(o);
                const std::string es = XjsNlExtSql("Ext", o);
                return !es.empty() && !XjsAiExtNoop(o, es);      /* 全量词那种 1=1 不是格式 */
            };
            const size_t de = t.find(L'的');
            std::wstring owner = de != std::wstring::npos && de > 0 && de + 1 < t.size()
                               ? XjsNlTrim(t.substr(0, de)) : std::wstring();
            std::wstring rest = de != std::wstring::npos && de > 0 ? throughLoc(t.substr(de + 1)) : std::wstring();
            if (!ownerOk(owner) || !labelHead(rest)) {
                /* 不带 `的` 的连写 (`视频文件名包含中文` / `文档内容包含数字`): 与 `视频体积大于5G`
                   同一族说法, 取第一个"前截是格式词 && 后截以本档标签打头"的切点 */
                owner.clear(); rest.clear();
                for (size_t k = 1; k + 1 < t.size(); k++) {
                    std::wstring o = XjsNlTrim(t.substr(0, k)), r = throughLoc(t.substr(k));
                    if (!ownerOk(o) || !labelHead(r)) continue;
                    owner = o; rest = r; break;
                }
            }
            if (!owner.empty()) {
                if (!fileTypeOwner(owner)) outerExt = owner;
                bodyRaw = rest;
                /* 主语剥走之后, 尾上仍挂着目录类型词 (`文档内容包含数字的文件夹`) 就是"正文条件套目录"
                   —— 与链路入口那道闸同一口径, 不许因为主语先被剥掉就绕过去。退回不剥, 让整句按原样
                   走到失败定位 (红字), 也别把 文件夹 换成 文档 静默改了对象 */
                if (dim == XQD_CONTENT) {
                    size_t ts2 = 0;
                    int d2 = 0;
                    if (XjsNlTypeTail(bodyRaw, &ts2, &d2) && ts2 > 0 && d2 != 0) {
                        bodyRaw = raw;
                        outerExt.clear();
                    }
                }
            }
        }
    }
    bool labeled = false;
    bool containsRel = false;
    const wchar_t* matchedLabel = NULL;
    const wchar_t* matchedCop = NULL;
    /* `文件名有后缀` / `有扩展名` / `带后缀`: XjsAiTextBody 的 COP 表会把句首 有/带/含
       当系词剥掉 (`有后缀` → `后缀` = 字面量), 所以要在剥之前按整 phrase 认。
       语义 = "完整名里有扩展名", 值里带 `\.` → 宿主自动钉完整文件名 (与 report.docx 同一条) */
    if (dim == XQD_NAME) {
        std::wstring hb = XjsNlTrim(bodyRaw);
        while (!hb.empty() && hb.back() == L'的') hb.pop_back();
        static const wchar_t* const HASExt[] = { L"有后缀", L"有扩展名", L"带后缀", L"带扩展名",
                                                 L"含有后缀", L"含有扩展名", L"包含后缀", L"包含扩展名", NULL };
        for (const wchar_t* const* p = HASExt; *p; p++) {
            if (hb != *p) continue;
            XjsAiPattern ptn;
            ptn.value = L"\\.[^.]+$";
            ptn.pin = XMODE_REGEX;
            ptn.target = XJT_FULLNAME;
            XjsAiPush(out, ptn.ToCond(XQD_NAME));
            return true;
        }
    }
    std::wstring body = XjsAiTextBody(bodyRaw, labels, &labeled, &containsRel, &matchedLabel, &matchedCop,
                                      dim == XQD_NAME);
    if (outerExistential) containsRel = true;      /* 外层的关系词管到这一侧 (见函数头注) */
    /* 名字标签自己就交代了对象 (`文件夹名字是X` / `目录名称包含报告` / `文档名是报告`)：
       这一族是**连写**，上面那张 OUTER 表要求带 `的` 所以接不到，而 ownerOk 对名字档故意不收
       类型词主语 (尾缀格式优先) —— 两头都不接的结果是只生成一颗 文件名 条件、把对象整个丢了
       (2026-11-01 用户实锤)。标签表里 `文件夹名/目录名/文档名` 那一族本来就是"这类东西的名字"
       的意思，所以按命中标签的前缀补一颗 EXT。判据 = 标签以这些对象词打头，`文件名是X` 那种
       不含对象的说法不受影响。**只给名字档做**：目录没有正文，`文件夹的内容包含X` 既有口径就是不认的 */
    if (dim == XQD_NAME && outerExt.empty() && matchedLabel) {
        static const struct { const wchar_t* pre; const wchar_t* ext; } OBJECT_LABEL[] = {
            { L"子文件夹", L"子文件夹" }, { L"子目录", L"子目录" },
            { L"文件夹", L"文件夹" }, { L"目录", L"目录" },
            { L"文档", L"文档" }, { NULL, NULL }
        };
        const size_t ln = wcslen(matchedLabel);
        for (const auto* o = OBJECT_LABEL; o->pre; o++) {
            const size_t n = wcslen(o->pre);
            if (ln >= n && _wcsnicmp(matchedLabel, o->pre, n) == 0) { outerExt = o->ext; break; }
        }
    }
    /* `<类型词>名 / 名称 / 名字` (`文档名是报告` / `表格名有编号` / `视频名是正片`): 类型词说对象、
       `名` 说比哪一栏 —— 一次覆盖整族, 不逐个抄进标签表 (抄表 = 每加一种格式词要回来补三行,
       还会踩 first-hit 那条: 只写 `文档名` 就会把 `文档名称是X` 切成 `称是X`)。
       **只在静态标签没命中时才试** —— `文件名` 那族本来就有标签, 不许被拆成 `文件`+`名` 两颗 */
    if (!labeled && dim == XQD_NAME && outerExt.empty()) {
        static const wchar_t* const NAME_SUFFIX[] = { L"名字", L"名称", L"名", NULL };
        const std::wstring t2 = XjsNlTrim(bodyRaw);
        for (size_t k = 1; k <= t2.size() && outerExt.empty(); k++) {
            int d = -1;
            const std::wstring word = XjsNlTrim(t2.substr(0, k));
            if (word.empty() || (!XjsNlTypeExpr(word, &d) && XjsNlExtSql("Ext", word).empty())) continue;
            /* `后缀名` / `扩展名` 是**扩展名标签**, 不是"后缀"/"扩展" + 名:
               拆开会让 `后缀名正好3位` 变成 NAME 长度 + EXT[后缀] 两颗 (2026-12-03 语料) */
            static const wchar_t* const EXT_LABEL_WORDS[] = {
                L"后缀名", L"扩展名", L"后缀", L"扩展", L"格式", L"类型", NULL };
            bool extLabelWord = false;
            for (const wchar_t* const* q = EXT_LABEL_WORDS; *q; q++)
                if (word == *q) { extLabelWord = true; break; }
            if (extLabelWord) continue;
            for (const wchar_t* const* p = NAME_SUFFIX; *p; p++) {
                const size_t n = wcslen(*p);
                if (t2.size() <= k + n || _wcsnicmp(t2.c_str() + k, *p, n) != 0) continue;
                outerExt = word;
                body = XjsAiTextBody(XjsNlTrim(t2.substr(k + n)), labels, &labeled, &containsRel, &matchedLabel, &matchedCop,
                                     dim == XQD_NAME);
                labeled = true;                    /* 这一族自己就说了"比名字这一栏", 与标签等价 */
                break;
            }
        }
        if (body.empty()) return false;
    }
    if (body.empty()) return false;
    /* 句尾语气 (`名字中间有数字哦`) 不是取值 */
    body = XjsNlStripTailPleasure(body);
    if (body.empty()) return false;
    /* `纯数字文件名`: 尾上的档位标签只是说明, 不是取值。
       **整串本身就是一条规则** (`短文件名` / `长文件名`) 时不许剥 —— 剥了就把规则名拆坏。
       剥下来的原文留在 bodyTailLabel 里: 若正文一条规则都没命中, 那两个字本来就是**字面量**
       的一部分 (`文件名是旧文件名` 搜的是这五个字, 不是"含旧"; `文件名包含我的文件名` 同理),
       走到字面量分支时按原文还原 (2026-10-21 审计) */
    std::wstring bodyTailLabel;
    if (dim == XQD_NAME) {
        bool wholeRule = false;
        for (const auto& r : XjsAiNameRules())
            if (_wcsicmp(body.c_str(), r.key.c_str()) == 0) { wholeRule = true; break; }
        if (!wholeRule) {
            for (const wchar_t* const* p = labels; p && *p; p++) {
                const size_t n = wcslen(*p);
                if (body.size() > n && _wcsicmp(body.c_str() + body.size() - n, *p) == 0) {
                    bodyTailLabel = body;
                    body = XjsNlTrim(body.substr(0, body.size() - n));
                    break;
                }
            }
            if (body.empty()) return false;
        }
    }
    /* 内容档的**尾标签** (`包含ChatGPT内容` / `内容含机密正文`): `X内容` / `X正文` 是
       "X 的正文"的后置标签写法, 尾上那两个字是标签说明不是要搜的字 —— 剥掉留词本体
       (2026-11-06 行业语料 `找包含ChatGPT内容的视频`: 值=`ChatGPT内容` 去搜正文八个
       字恒空)。**只对内容档**: 名称档 `文件名是旧文件名` 那族的尾标签另有 bodyTailLabel
       机制 (剥了还要按原文还原), 这一支是单向的 "标签在值尾" */
    if (dim == XQD_CONTENT && !body.empty()) {
        static const wchar_t* const TAILLBL[] = { L"文件内容", L"正文", L"内容", NULL };
        for (const wchar_t* const* p = TAILLBL; *p; p++) {
            const size_t n = wcslen(*p);
            if (body.size() > n && _wcsicmp(body.c_str() + body.size() - n, *p) == 0) {
                const std::wstring rest = XjsNlTrim(body.substr(0, body.size() - n));
                if (!rest.empty()) { body = rest; break; }
            }
        }
    }
    /* 文件名档尾部的 `的<类型词>` 是外层对象, 不是特征正文: `文件名是数字开头的文件夹`
       的正文是 `数字开头`, `的文件夹` 要落扩展名。先切出来, 特征解析只跑前半截, 成功时补扩展名。
       **只对文件名档做**: 目录本身没有正文, `内容包含TODO的文件夹` 不能靠"目录正文"去筛;
       包含档也不支持正文条件 (那是逐个子项读内容), 这一段留给上层报读不懂。 */
    std::wstring extTail;
    {
        size_t ts = 0;
        int dir = 0;
        /* 文件名档可挂任何类型词; 内容档只接 `的文件` (正文条件本来就只能筛文件,
           `内容包含TODO的文件夹` 不支持 —— 目录没有正文) */
        if (XjsNlTypeTail(body, &ts, &dir) && ts > 0 && body[ts - 1] == L'的' &&
            (dim == XQD_NAME || (dim == XQD_CONTENT && dir == 0))) {
            extTail = XjsNlTrim(body.substr(ts));
            body = XjsNlTrim(body.substr(0, ts - 1));
        }
    }
    /* 格式词尾缀 (`内容包含TODO的视频` / `文件名是报告的视频`): 与类型词同一层,
       切成正文/名称 + 扩展名; 目录 (IsDir=1) 不给内容档切 */
    if (extTail.empty() && (dim == XQD_NAME || dim == XQD_CONTENT)) {
        const size_t pos = body.rfind(L'的');
        if (pos != std::wstring::npos && pos > 0 && pos + 1 < body.size()) {
            /* 形状族尾上的 `的X` 不是扩展名: `文件名里有重复的字符` 的 `字符`、
               `两个连续的a` 的 `a` 曾被当格式词切走, 剩下的 `重复/两个连续` 落字面量
               (2026-12-03 语料实测)。整句已经是完整形状时不切尾。 */
            std::wstring shapeTmp;
            const bool shapeTail = XjsAiRepeatSpecRe(body, &shapeTmp) ||
                                   XjsAiPositionSpecRe(body, &shapeTmp) ||
                                   XjsAiSymbolCountSpecRe(body, &shapeTmp) ||
                                   XjsAiOneCharSpecRe(body, &shapeTmp) ||
                                   XjsAiComposeSpecRe(body, &shapeTmp);
            const std::wstring tail = XjsNlTrim(body.substr(pos + 1));
            int d = -1;
            if (!shapeTail && !tail.empty() && !XjsNlTypeExpr(tail, &d) &&
                !XjsNlExtSql("Ext", tail).empty()) {
                extTail = tail;
                body = XjsNlTrim(body.substr(0, pos));
            }
        }
    }
    if (extTail.empty()) {
        extTail = outerExt;
    } else if (!outerExt.empty() && outerExt != extTail) {
        if (dim == XQD_CONTENT) {
            /* 内容档的所属主语与尾缀各点名一种格式 (`文档内容包含数字的文件`): 丢一半就是静默换义,
               两份都挂。后缀清单不相交 (`文档内容包含数字的表格`) = 恒空集, 红字 (与 ⑫ 尾段扩展名
               那道闸同一判据) */
            if (XjsAiExtImpossiblePair(extTail, outerExt)) return false;
        } else {
            outerExt.clear();          /* 名称档保持今天的口径: 尾缀格式优先 */
        }
    }
    if (body.empty()) return false;
    /* 用途名词尾壳, 只在内容档 (`写着成交金额的报表` / `讲了部署流程的说明书`):
       这些词不是格式分组 (剥走不补 EXT), 用户只是用它们指"那种文件" —— 值里留着就是
       恒空正则 (正文要含『成交金额的报表』整串字)。真想搜这串字请带引号,
       body 里出现引号时这一层不剥 (2026-10-24 真实语料三句同病)。
       **名称档不剥**: 文件名里『草稿的报告』这串字本身就能搜到 (不是恒空),
       剥了反而把 `文件名包含我的报告` 静默换成 NAME[我] —— 字面量换义正是红线
       (2026-10-24 审计, 曾短暂扩到名称档后收回) */
    static const wchar_t* const PAPER[] = {
        L"的内容", L"的报表", L"的说明书", L"的合同", L"的账单", L"的发票", L"的清单",
        L"的方案", L"的计划", L"的总结", L"的纪要", L"的材料", L"的资料", L"的手册",
        L"的指南", L"的记录", L"的笔记", L"的稿子", L"的课件", L"的教案", L"的报告",
        L"的报价单", L"的采访", L"的访谈", L"的报道", L"的脚本",
        NULL };   /* 的报价单: 2026-10-24 语料 `正文不含价格的报价单` —— 缺它否定正则
                                  把 `价格的报价单` 整串包进去, "不含价格"被偷换成"不含那五个字" */
    /* 引号**包到句尾** (`内容包含"成交金额的报表"`) = 要搜的就是那串字, 不剥;
       引号只裹住取值 (`内容有"注意事项"的说明书`) 时照剥。判据打在 **raw 尾字符**上:
       TextBody 出口已把尾部闭引号剥掉, 到这里的 body 看不出"原本包着引号"
       (2026-10-24 语料, 按"body 里出现引号"判会漏掉前者) */
    auto isQ = [](wchar_t c) {
        /* 弯单引号 ’ 与下面名称档那张清单 (及 StripQuoteDe) 对齐, 漏它时
           `内容包含'成交金额的报表'` 的引号证据丢失, `的报表` 被当尾壳剥掉 (2026-11-06 审计) */
        return c == L'"' || c == L'\'' || c == L'”' || c == L'’' || c == L'』' || c == L'」';
    };
    const std::wstring rawTrim = XjsNlTrim(raw);
    const bool wrapQuoted = !rawTrim.empty() && isQ(rawTrim.back());
    if (dim == XQD_CONTENT) {
        if (!wrapQuoted) {
            /* 值尾的祈使/语气收口 (百万句验真): `内容含通知给我调出来` 的值曾是
               "通知给我调出来" —— 尾巴是句子的把字句, 不是要搜的正文 */
            body = XjsAiNormTailImp(XjsNlStripTailPleasure(body));
            for (const wchar_t* const* p = PAPER; *p; p++) {
                const size_t n = wcslen(*p);
                if (body.size() > n && body.compare(body.size() - n, n, *p) == 0) {
                    body = XjsNlTrim(body.substr(0, body.size() - n));
                    break;
                }
            }
        }
    } else if (dim == XQD_NAME) {
        /* 名称档只在**闭引号后紧跟尾壳**时剥 (`名字是"终稿"的报告` → 终稿): 引号已明示
           取值边界, 尾壳不可能是值的一部分 —— 残着闭引号的值 (`终稿"的报告`) 是带引号
           字符的窄正则, 基本恒空。无引号形 (`名字带草稿的报告` / `文件名包含我的报告`)
           **不裸剥**: 文件名里『草稿的报告』这串字本身搜得到, 裸剥会把 NAME[我的报告]
           静默换成 NAME[我] —— 字面量换义正是红线 (2026-10-24 审计收回口径) */
        for (const wchar_t* const* p = PAPER; *p; p++) {
            const size_t n = wcslen(*p);
            if (body.size() > n + 1 && body.compare(body.size() - n, n, *p) == 0) {
                const wchar_t c = body[body.size() - n - 1];
                if (c == L'"' || c == L'\'' || c == L'”' || c == L'’' || c == L'』' || c == L'」') {
                    body = XjsNlTrim(body.substr(0, body.size() - n));
                    break;
                }
            }
        }
    }
    if (body.empty()) return false;
    /* 尾巴切走后暴露的闭引号/助词在这里收尾 (与 TextBody 出口同一份逻辑):
       `文件名包含"报价"的表格` 剥掉 `的表格` 后值尾挂着 `"` —— 不回头剥就是恒空正则 (2026-10-24) */
    const std::wstring bodyPreQuote = body;   /* 计量尾判据要用: 剥引号前有没有引号 (弯引号
                                                 的开引号可能已被 TextBody 出口剥掉) */
    XjsAiStripQuoteDe(body);
    /* `名字有"备份"两个字` 的 `两个字` 是计量语气 (= 名字含『备份』), 不是要搜的字。
       只在 body 出现过引号时剥 —— 没有引号的 `文件名是两个字` 可能真想搜这三个字,
       不猜 (2026-10-24 语料: 不剥时值=`备份"两个字` 恒空)。
       `两个字 / 2个字` 与 `"终稿"二字` 的直连形都算 (2026-10-25 语料: `二字` 不剥时
       值=`终稿"二字` 恒空)。判据打在**剥引号前**的串上: 弯引号 `“备份”` 的开引号先被
       剥掉, 只看当前 body 会误判成"没引号" → 值=`备份”两个字` (2026-10-24 语料) */
    if (body.size() > 2 && body.back() == L'字') {
        const size_t k = body.size() - 1;              /* `字` 的下标 */
        const wchar_t c1 = body[k - 1];
        const bool geForm = (c1 == L'个' && k >= 2);   /* `N个字` vs `N字` 直连 */
        const wchar_t c = geForm ? body[k - 2] : c1;
        const bool numeral = (c >= L'0' && c <= L'9') || wcschr(L"一二两三四五六七八九十", c);
        static const wchar_t* const QCHARS[] = { L"\"", L"'", L"“", L"”", L"‘", L"’",
                                                 L"「", L"」", L"『", L"』", NULL };
        bool quoted = false;
        for (const wchar_t* const* q = QCHARS; *q && !quoted; q++)
            if (bodyPreQuote.find(**q) != std::wstring::npos) quoted = true;
        /* `名字里带"的"字的文件`: `字` 前面直接是**闭引号** = 引号里那个字数了一遍
           (`的`字), 与 N字/两个字 同一条 —— 不剥则开引号已被吃、闭引号留在值中间
           (`的"字` 恒空正则, 2026-10-25 语料) */
        const bool closQuote = !geForm && wcschr(L"\"”』」'", c1) != NULL;
        /* 没有引号但**计量尾前面还站着实字** (`正文出现机密二字` → `机密` + `二字`) = 计量语气;
           整串就是 `两个字`/`二字` 时光杆计量尾可能是用户要搜的那几个字 (`文件名是两个字`) → 不剥
           (2026-10-29 语料: 只认引号时值=`机密二字` 恒空) */
        const bool bareCount = !quoted && (geForm ? k > 2 : k > 1);
        if ((numeral || closQuote) && (quoted || bareCount)) {
            body.resize(geForm ? k - 2 : k - 1);
            XjsAiStripQuoteDe(body);      /* 剥掉计量尾才暴露的闭引号, 与尾壳剥离同一条路 */
        }
    }
    if (body.empty()) return false;
    auto pushExt = [&]() {
        if (!extTail.empty()) {
            XjsNlAiCond e;
            /* 尾段是纯类型词 → `@分类:` 颗 (2026-11-13 用户口径越界收口) */
            if (!XjsAiTypeCondOf(extTail, &e)) { e.dim = XQD_EXT; e.value = extTail; e.pin = -1; }
            XjsAiPush(out, e);
        }
        /* 所属主语与尾缀是两种格式且能共存时, 两颗都落条件 (见上面 extTail 归并那一闸) */
        if (!outerExt.empty() && outerExt != extTail) {
            XjsNlAiCond e;
            if (!XjsAiTypeCondOf(outerExt, &e)) { e.dim = XQD_EXT; e.value = outerExt; e.pin = -1; }
            XjsAiPush(out, e);
        }
    };
    /* `主文件名不是空的` / `文件名不为空` = 名字非空 (至少一个字符)。主名/全名本来就
       不可能为空, 等价于不额外筛。TextBody 出口是 `不是空` (尾 的 已剥), 若放它进
       否定词剥离, 只剩 `空` 再整体取反 → "名字里不含『空』字" (2026-12-03 残余实测)。
       扩展名的非空由 XjsAiRegexGen::ExtPhrase 落 `[.]`, 到不了这里。 */
    if (dim == XQD_NAME && bodyRaw.find(L"扩展名") == std::wstring::npos &&
        bodyRaw.find(L"后缀") == std::wstring::npos) {
        std::wstring nb = XjsNlTrim(body);
        while (!nb.empty() && nb.back() == L'的') nb.pop_back();
        nb = XjsNlTrim(nb);
        if (nb == L"不是空" || nb == L"不为空" || nb == L"非空") {
            XjsNlAiCond c;
            c.dim = XQD_NAME;
            c.value = L"^.+$";
            c.pin = XMODE_REGEX;
            XjsAiPush(out, c);
            pushExt();
            return true;
        }
    }
    /* 主生成链：扩展名长度 → 扩展名说法 → 两数量 → 形状。
       扩展名长度不挂尾缀；扩展名说法挂 EXT 颗；形状族必须在否定词剥离之前认
       (`第二个字符不是数字` 的 不是 属于位置档，先剥就退化成整名不含数字)。 */
    if (dim == XQD_NAME) {
        XjsAiBuildResult build;
        if (XjsAiRegexGen::TryBuild(body, containsRel, &build)) {
            if (build.kind == XAB_EXT_LENGTH) {
                XjsAiPush(out, build.first.ToCond(XQD_NAME));
                return true;                 /* 扩展名长度不挂尾缀 */
            }
            if (build.kind == XAB_EXT_PHRASE) {
                XjsNlAiCond e;
                e.dim = XQD_EXT;
                e.value = build.extValue;
                e.pin = -1;
                XjsAiPush(out, e);
            } else {
                XjsAiPush(out, build.first.ToCond(dim));
                if (build.kind == XAB_PAIR) XjsAiPush(out, build.second.ToCond(dim));
            }
            pushExt();
            return true;
        }
    }
    std::wstring negWord;
    std::wstring bodyBefore = body;
    bool neg = XjsAiNegHead(body, &negWord);   /* 前导否定: 后面每条正则整体取反 */
    /* 删除动词打头要**特征证明**: 走到这里取值已被 包含/是 系词认领, `文件名包含去除剂` 的
       `去除` 是词的一部分, 剥掉就出"名字不含『剂』"—— 用户要的三个字静默消失还被反义
       (2026-11-05 审计)。包含族否定词 (`不含` `不要` `没有`…) 不过这道闸: 它们只可能是否定读法。 */
    if (neg && XjsAiNegDeletionHead(negWord) && !XjsAiFeatureAtHead(body)) {
        neg = false;
        body = bodyBefore;
    }
    /* 否定词里带 `包含/含有/带有` 时,`和` 仍是"多条各自不含" ( = 两条字面量
       各取反), 与正面档 `内容包含A和B` 同一个判据 —— 不然整串会被当一个字面量 (2026-10-21 实锤) */
    if (neg && (negWord.find(L"包含") != std::wstring::npos || negWord.find(L"含有") != std::wstring::npos ||
                negWord.find(L"带有") != std::wstring::npos || negWord.find(L"含") != std::wstring::npos ||
                negWord.find(L"带") != std::wstring::npos)) containsRel = true;
    if (body.empty()) return false;
    /* 否定 + 数量/整名形状 (`扩展名不是两位字母` / `主文件名不是两个汉字`): 规则表没有
       `两位字母` 这种 key, 走到字面量出口就变成"不含『两位字母』四个字"的恒真假条件。
       这里先用数量/整名形状编译器出正面正则, 再整体取反 (`^(?!(?:…$))`)。
       只收形状族里明确的整句形; 裸类词 (`不是数字`) 仍走下面的规则表取反，语义是
       "不含数字"而不是"不是纯数字" (既有口径, 不在这里翻) */
    if (neg && dim == XQD_NAME) {
        XjsAiPattern shape;
        if (XjsAiRegexGen::TryNegatedShape(body, &shape)) {
            XjsAiPush(out, shape.ToCond(dim));
            pushExt();
            return true;
        }
    }
    /* 否定之下 `或` 与 `和` 是同一件事 (德摩根: 不含 A 或 B = 既不含 A 也不含 B) —— 归一成 `和`
       走现成的多特征 AND 通道, 不另开一套切段。段中再冒出的否定词在下面逻辑闸的
       正反混写分界支处理 (2026-11-14), 不在这一层归一 */
    if (neg) {
        static const wchar_t* const ORW[] = { L"或者", L"还是", L"或", NULL };
        for (const wchar_t* const* p = ORW; *p; p++) {
            const size_t n = wcslen(*p);
            for (size_t at = 0; (at = body.find(*p, at)) != std::wstring::npos; at += 1)
                body.replace(at, n, L"和");
        }
    }
    /* 整名限定 (`文件名只能有数字和英文` / `只能有中文`): = 每个字符都落在这些类里 →
       `^[<并集>]+$`。与"不能包含"是同一套字符集合成, 只是取反与否、整名与否的区别。
       用词只收**表里没有现成 key** 的 (只含/只有/纯X 已有各自的 key, 由规则层原样命中, 别抢) */
    bool onlyHead = false;
    {
        static const wchar_t* const ONLY[] = {
            L"只能包含", L"只能含有", L"只能带有", L"只能带", L"只能有", L"只能", L"只允许有", L"只允许",
            L"只能是", L"只可以是", L"只包括", L"只包含", L"仅包含", L"只含有", L"仅含有", L"仅包括",
            /* `只含字母和数字` / `仅含中文`: 只*含* 这一族原先在表外, 落成"含字母 ∧ 含数字"
               两条 (只含英文的纯字母名反而被排除) —— 2026-12-03 语料 */
            L"只含", L"仅含", NULL
        };
        for (const wchar_t* const* p = ONLY; *p; p++) {
            const size_t n = wcslen(*p);
            if (body.size() < n || _wcsnicmp(body.c_str(), *p, n) != 0) continue;   /* `>=`: 整句就这个词也命中 */
            body = XjsNlTrim(body.substr(n));
            if (body.empty()) return false;                                         /* `文件名只能有` = 半句, 红字 */
            onlyHead = true;
            break;
        }
        if (onlyHead) {
            /* 整名限制下 `或` 与 `和` 是同一个字符集合 (`只能有中文或数字` = 只由中文/数字组成) */
            static const wchar_t* const ORW[] = { L"或者", L"还是", L"或", NULL };
            for (const wchar_t* const* p = ORW; *p; p++) {
                const size_t n = wcslen(*p);
                for (size_t at = 0; (at = body.find(*p, at)) != std::wstring::npos; at += 1)
                    body.replace(at, n, L"和");
            }
        }
    }
    /* 两个名字锚点用 `并且/而且` 连写 (`名字以报告开头并且以2024结尾`): 规则表一次只认
       一个方位锚，硬塞给单条正则会漏掉第二截。这里在拆字面量 AND 之前先认这一窄形，
       两截各自走既有的方位+字面量编译器，输出两条 AND 条件。 */
    if (dim == XQD_NAME) {
        static const wchar_t* const ANDW[] = { L"并且", L"而且", NULL };
        size_t cut = std::wstring::npos, cutLen = 0;
        for (const wchar_t* const* p = ANDW; *p; p++) {
            const size_t at = body.find(*p);
            if (at != std::wstring::npos && (cut == std::wstring::npos || at < cut)) {
                cut = at; cutLen = wcslen(*p);
            }
        }
        if (cut != std::wstring::npos) {
            std::wstring left = XjsNlTrim(body.substr(0, cut));
            std::wstring right = XjsNlTrim(body.substr(cut + cutLen));
            while (!left.empty() && left.back() == L'的') left.pop_back();
            while (!right.empty() && right.back() == L'的') right.pop_back();
            std::wstring re1, re2;
            if (XjsAiRegexGen::NamePhrase(left, &re1) && XjsAiRegexGen::NamePhrase(right, &re2)) {
                XjsNlAiCond c1, c2;
                c1.dim = dim; c1.value = neg ? XjsAiNegateRe(re1) : re1; c1.pin = XMODE_REGEX;
                c2.dim = dim; c2.value = neg ? XjsAiNegateRe(re2) : re2; c2.pin = XMODE_REGEX;
                XjsAiPush(out, c1);
                XjsAiPush(out, c2);
                pushExt();
                return true;
            }
        }
    }
    /* `文件名同时包含报告和2024`：同时命中两个关键词 = 两条 AND 正则；普通 `包含A和B`
       仍按单个文件名处理，避免把值里真的带 `和` 的名字拆开。 */
    if ((dim == XQD_NAME || dim == XQD_CONTENT) && body.rfind(L"同时包含", 0) == 0) {
        std::wstring rest = XjsNlTrim(body.substr(4));
        std::vector<std::wstring> vals;
        size_t start = 0;
        for (;;) {
            size_t at = std::wstring::npos, atLen = 0;
            static const wchar_t* const SEPS[] = { L"以及", L"和", L"与", L"、", NULL };
            for (const wchar_t* const* p = SEPS; *p; p++) {
                const size_t q = rest.find(*p, start);
                if (q != std::wstring::npos && (at == std::wstring::npos || q < at)) {
                    at = q; atLen = wcslen(*p);
                }
            }
            const std::wstring one = XjsNlTrim(rest.substr(start, at == std::wstring::npos ? std::wstring::npos : at - start));
            if (one.empty()) break;
            vals.push_back(one);
            if (at == std::wstring::npos) break;
            start = at + atLen;
        }
        if (vals.size() >= 2) {
            for (const auto& v : vals) {
                XjsNlAiCond c;
                c.dim = dim; c.value = XjsAiLitEsc(v); c.pin = XMODE_REGEX;
                XjsAiPush(out, c);
            }
            pushExt();
            return true;
        }
    }
    /* 引号 = 字面量逃生舱 (2026-11-13 审计): 成对引号裹住的内容里站着 逻辑词/句读/竖线 时,
       那是用户要搜的字, 不是语法 —— 整段按字面量出 (转义), 不再走 或并集/逻辑闸/字面量AND
       拆分 (那些拆分不感知引号: `包含"AB或CD"` 曾被静默拆成 (?:AB)|(?:CD)、`包含"报告,总结"`
       曾在切句层就碎掉)。只认"整串 = 标签/关系词 + 引号段"的形状, 引号段要一直包到串尾;
       引号嵌在更长正文里说不清哪段是字面量, 交回原路 (带逻辑词的会红, 不静默)。
       无逻辑词/句读的引号 (`包含"上和下"`) 不触发 —— 字面量正文的 AND 拆分是文档写明的
       有意口径, 这里不翻案。判据打在 **raw** 上: body 到这一步已被 TextBody 剥掉尾闭引号,
       看不出原本包着引号 (2026-10-24 同一条教训) */
    {
        static const wchar_t QO[] = { L'"', L'\'', L'“', L'‘', L'《', 0 };
        static const wchar_t QC[] = { L'"', L'\'', L'”', L'’', L'》', 0 };
        const std::wstring rt = XjsNlTrim(raw);
        int qi = -1;
        if (rt.size() >= 2) {
            for (int k = 0; QO[k]; k++) if (rt[0] == QO[k]) { qi = k; break; }
            if (qi < 0) {
                const size_t q1 = rt.find_first_of(QO);
                if (q1 != std::wstring::npos) {
                    for (int k = 0; QO[k]; k++) if (rt[q1] == QO[k]) { qi = k; break; }
                    /* 引号前的头必须自己剥得干干净净 (`文件名包含"…"`); 头上有实词不认 */
                    bool hl = false, hc = false;
                    const wchar_t* ml = NULL;
                    const wchar_t* mc = NULL;
                    const std::wstring hb = XjsAiTextBody(rt.substr(0, q1), labels, &hl, &hc, &ml, &mc,
                                                           dim == XQD_NAME);
                    if (!XjsNlTrim(hb).empty() || !(hl || hc)) qi = -1;
                }
            }
            if (qi >= 0 && (labeled || containsRel)) {
                const size_t q2 = rt.find(QC[qi], 1);
                if (q2 != std::wstring::npos && q2 + 1 == rt.size()) {
                    const std::wstring inner = rt.substr(1, q2 - 1);
                    if (!inner.empty() && (XjsAiHasLogicWord(inner) ||
                        inner.find_first_of(L",，;；。!！?？|") != std::wstring::npos)) {
                        const std::wstring litRe = XjsAiLitEsc(inner);
                        XjsNlAiCond c;
                        c.dim = dim;
                        c.value = neg ? XjsAiNegateRe(litRe) : litRe;
                        c.pin = XMODE_REGEX;
                        XjsAiPush(out, c);
                        pushExt();
                        return true;
                    }
                }
            }
        }
    }
    /* 正面的特征并集 (`文件名包含中文或者数字` = 含中文 或 含数字): 一句话的链只有 AND,
       所以要合成**一条**正则 (`(?:\p{sc:Han})|(?:[0-9])`; 全是字符类时直接并成 `[\p{sc:Han}0-9]`)。
       每一侧必须各自只拆出一颗, 否则不猜 (混了 AND 的一侧要展开成嵌套前瞻, 不值得) */
    if (!neg && !onlyHead) {
        static const wchar_t* const ORW[] = { L"或者", L"还是", L"或", NULL };
        /* `、` 是**并列**还是**任一**取决于同句有没有别的连词 (2026-10-21 审计):
           没有 和/与/及/且/并 一族时它就是"任一" (`包含中文、英文` = 含中文或含英文, 与 `或`
           同解); 混着写 (`包含中文、英文和数字`) 时是"逐个并列", 仍走下面按特征逐条 AND 的老路
           —— 那种句子一侧拆出两条, 并集支本来就接不住, 结论保持不变 */
        bool hasAndWord = false;
        for (const wchar_t* const* p = XJS_AI_FEAT_AND; *p && !hasAndWord; p++)
            if (body.find(*p) != std::wstring::npos) hasAndWord = true;
        std::vector<std::wstring> ors;
        for (const wchar_t* const* p = ORW; *p; p++) ors.push_back(*p);
        if (!hasAndWord) ors.push_back(L"、");
        std::vector<std::wstring> sides;
        {
            std::wstring rest = body;
            for (;;) {
                size_t cutAt = std::wstring::npos, cutLen = 0;
                for (const auto& w : ors) {
                    const size_t at = rest.find(w);
                    if (at != std::wstring::npos && (cutAt == std::wstring::npos || at < cutAt)) { cutAt = at; cutLen = w.size(); }
                }
                if (cutAt == std::wstring::npos) { sides.push_back(XjsNlTrim(rest)); break; }
                sides.push_back(XjsNlTrim(rest.substr(0, cutAt)));
                rest = rest.substr(cutAt + cutLen);
            }
        }
        if (sides.size() > 1) {
            std::vector<std::wstring> vals;
            std::vector<std::wstring> cls;
            bool allClass = true, ok = true;
            for (const auto& side : sides) {
                std::vector<XjsNlAiCond> sub;
                /* 侧里允许光杆字面量的**前提**: 外层这句话自己写了档位标签 (`文件名包含报告或总结`)。
                   没标签时 (`图片、pdf` / `空的文件夹或者只看C盘`) 一侧的字面量会把跨条件的 OR 拼成
                   一条名字正则 —— 那是 2026-10-21 明确"宁可红字也不猜"的边界, 不许从这条路漏出来 */
                if (side.empty() || !XjsAiTextFeatures(side, labels, dim, &sub, labeled, containsRel) || sub.size() != 1) { ok = false; break; }
                vals.push_back(sub[0].value);
                std::wstring b;
                if (XjsAiClassBody(sub[0].value, &b)) cls.push_back(b); else allClass = false;
            }
            /* `、` 并列的两侧一开头一结尾 (`数字开头、字母结尾`) 是"And", 不是任选:
               两侧各自带相反锚, 并成一条就是 `(?:^数字)|(?:字母$)`, 语义被静默放宽。
               只有明写 或/或者/还是 时才按 OR 合成; 顿号这种形交给下面的逐特征 AND 老路
               (2026-12-03 语料)。同向锚 (`数字、字母开头`) 仍走并集, 那是真的任一。
               判据必须在进 `if (ok)` **之前** 置 ok=false —— 进去再置只是白改一个局部量。 */
            {
                const bool explicitOr = body.find(L'或') != std::wstring::npos ||
                                        body.find(L"还是") != std::wstring::npos;
                bool sideHead = false, sideTail = false;
                for (const auto& v : vals) {
                    if (v.empty()) continue;
                    if (v[0] == L'^' && v.back() != L'$') sideHead = true;
                    if (v[0] != L'^' && v.back() == L'$') sideTail = true;
                }
                if (ok && !explicitOr && sideHead && sideTail) ok = false;
            }
            if (ok) {
                /* 并集两侧的**方位锚定要一致**: 中文把方位词写在整串末尾 (`数字或字母结尾`),
                   那一头作用于每一侧。原样拼会得出 `(?:[0-9])|(?:[A-Za-z]+$)` —— 第一侧退化成
                   "名字里含数字" = 静默扩大集合 (2026-10-29 真实语料)。
                   规则: 自己带锚的侧尊重它; 光身侧 + 别的侧带锚 = 复制同一个锚;
                   有的朝头 (`^`) 有的朝尾 (`$`) 时, 光身那一侧到底朝哪头说不清 → 红字, 不猜 */
                bool anyTail = false, anyHead = false;
                for (const auto& v : vals) {
                    if (v.empty()) continue;
                    const bool h = v[0] == L'^', t = v.back() == L'$';
                    /* **两端都锚的那一侧是"整名"陈述, 不向别的侧要求方向** —— 它自己已经说完
                       (`名字纯数字或中文` 的 `^[0-9]+$` 与光身的 `\p{sc:Han}` 并存, 不是"一侧朝头
                       一侧朝尾"那种说不清的形, 不该触发下面的红字闸) */
                    if (h && t) continue;
                    if (t) anyTail = true;
                    if (h) anyHead = true;
                }
                for (auto& v : vals) {
                    const bool a = (!v.empty() && (v[0] == L'^' || v.back() == L'$'));
                    if (a || (!anyTail && !anyHead)) continue;
                    if (anyTail && anyHead) return false;
                    if (anyTail) v += L'$';
                    else v = L'^' + v;
                }
                bool allTail = !vals.empty(), allHead = !vals.empty();
                for (const auto& v : vals) {
                    if (v.empty() || v.back() != L'$') allTail = false;
                    if (v.empty() || v[0] != L'^') allHead = false;
                }
                XjsNlAiCond m;
                m.dim = dim; m.pin = XMODE_REGEX;
                if (allClass && !(anyTail && anyHead)) {
                    std::wstring u;
                    for (const auto& b : cls) if (u.find(b) == std::wstring::npos) u += b;
                    m.value = L"[" + u + L"]";                       /* `[\p{sc:Han}0-9]` = 任一字符命中 */
                    /* 每一侧都朝同一头, 并集才照那一头收 (`空格或下划线结尾` → `[ _]$`) */
                    if (allHead) m.value = L"^" + m.value;
                    if (allTail) m.value += L'$';
                } else {
                    m.value.clear();
                    for (size_t i = 0; i < vals.size(); i++) {
                        if (i) m.value += L"|";
                        m.value += L"(?:" + vals[i] + L")";      /* 每一侧带着自己的锚, 不再整串加 */
                    }
                }
                XjsAiPush(out, m);
                pushExt();
                return true;
            }
        }
    }
    /* 逻辑闸放在并集加工之后: 并集那一支自己有"每侧只拆一颗"的闸, 或/不是 在那里已处理完;
       走到这里的  都是拼不成单条的 (混了 AND 的一侧) → 红字。
       红字之前先试**正反混写分界** (2026-11-14 工单池第1族): `包含中文和不包含数字`
       = 含中文 ∧ 不含数字。按正文里第一个段中否定词 (XjsAiNegSplitAt) 切两截,
       两截各自递归走本函数 —— 左截恢复外层极性 (前导否定已剥掉的把否定词接回去,
       外层关系词/标签随参传递), 右截从否定词起自带极性 (先试"否定字打头的现成特征"
       `没有扩展名` 那族整串 key —— 剥掉否定反而认不出, 见 XjsAiTryNegWordRule)。
       分界纪律:
       · 左截出现 或/还是 = 和/或 谁管谁说不清 (链上只有 AND, 特征层也不实现 和紧或松)
         → 红字不猜; 或 在**否定截**里是德摩根 (递归里归一成 和), 不受此限;
       · 只收一处分界, 更深的混写由递归自己再分 (`不包含A和不包含B` 两截各自带极性,
         所以句首否定 + 段中否定也吃得下);
       · 正文里还挂着引号 = 引号逃逸舱没接住的残句, 哪段是字面量说不清 → 照旧红字;
       · 左截尾上的连接词是切点残渣, 剥一次再递归 (`报告和不包含数字` 的左截=`报告和`);
         值本身以连接字收尾的 (`附和` 后面跟否定) 按"连接字"读, 与字面量 AND 切段同病, 已知边界;
       · 左截带方位/结构字 (`前面`/`开头`…) = "朝哪头"的修饰残渣, 交回 ⑭ 方位归一那条旧路,
         不在分界支收成字面量; 否定词紧后面站着连接词 (`没有和数字`, 段限定摘走裸标签的残形)
         = 极性管到谁说不清 → 拒分;
       · 任一截递归读不懂 = 照旧红字 —— 分界是承诺, 不是猜测, 不许落成字面量。 */
    /* `名字长度不超过4` / `名字长度不等于5` 是长度档能表达的正则，但含 `不`，
       会被下面的逻辑词闸整段拦掉。先让长度档自己认这一窄形，再进逻辑闸。 */
    if (body.find(L"不") != std::wstring::npos) {
        std::wstring neRe;
        if (XjsAiRegexGen::NameLengthAny(body, &neRe)) {
            XjsNlAiCond c;
            c.dim = dim; c.value = neRe; c.pin = XMODE_REGEX;
            XjsAiPush(out, c);
            pushExt();
            return true;
        }
    }
    if (XjsAiHasLogicWord(body)) {
        if (!onlyHead) {
            const size_t splitAt = XjsAiNegSplitAt(body);
            std::wstring mixLeft = splitAt == std::wstring::npos ? std::wstring()
                                   : XjsNlTrim(body.substr(0, splitAt));
            const std::wstring mixRight = splitAt == std::wstring::npos ? std::wstring()
                                          : XjsNlTrim(body.substr(splitAt));
            /* 左截尾上的连接词 = 切点残渣, 只剥一次 (剥多瓣会把 `附和` 这类以连接字收尾的
               真取值啃坏); 剥完空 = 否定词贴着句首另一截没有内容, 不分 */
            if (!mixLeft.empty() && !mixRight.empty()) {
                for (const wchar_t* const* p = XJS_AI_FEAT_AND; *p; p++) {
                    const size_t n = wcslen(*p);
                    if (mixLeft.size() > n && mixLeft.compare(mixLeft.size() - n, n, *p) == 0) {
                        mixLeft = XjsNlTrim(mixLeft.substr(0, mixLeft.size() - n));
                        break;
                    }
                }
            }
            if (!mixLeft.empty() && !mixRight.empty() &&
                mixLeft.find(L"或") == std::wstring::npos &&
                mixLeft.find(L"还是") == std::wstring::npos &&
                !XjsAiNegSplitLeftDirty(mixLeft) &&
                !XjsAiNegFollowedByJoin(mixRight) &&
                !(neg && XjsAiNegFollowedByJoin(negWord + mixLeft)) &&
                body.find_first_of(L"\"'“”‘’「」『』") == std::wstring::npos) {
                std::vector<XjsNlAiCond> mixL, mixR;
                /* 前导否定已被剥掉的 (neg=true), 左截把否定词接回去再递归 —— 极性跟否定走;
                   右截自带否定词, 外层关系词不越界 (它自己的极性由它自己的否定词决定) */
                const std::wstring mixLeftFull = neg ? (negWord + mixLeft) : mixLeft;
                bool mixOk = !mixLeftFull.empty() &&
                             XjsAiTextFeatures(mixLeftFull, labels, dim, &mixL, labeled, containsRel) &&
                             !mixL.empty();
                if (mixOk) {
                    XjsNlAiCond negRule;
                    std::wstring negRuleTail;
                    if (XjsAiTryNegWordRule(mixRight, &negRule, &negRuleTail)) {
                        mixR.push_back(negRule);
                    } else {
                        mixOk = XjsAiTextFeatures(mixRight, labels, dim, &mixR, labeled, false) &&
                                !mixR.empty();
                    }
                }
                if (mixOk) {
                    for (const auto& e : mixL) XjsAiPush(out, e);
                    for (const auto& e : mixR) XjsAiPush(out, e);
                    pushExt();
                    return true;
                }
            }
        }
        return false;
    }
    std::vector<XjsNlAiCond> conds;
    std::vector<size_t> condAt;          /* 每条在正文里的位置: 输出顺序按**用户书写顺序**, 不按命中顺序 */
    std::vector<std::wstring> negCls;    /* 否定/整名档: 逐条记下每条规则的字符类 */
    std::vector<size_t> negAt;
    bool negAllClass = true;
    /* `文件名拼音` (裸句): 规则表 `拼音` 是基类 `[A-Za-z]` (给 `拼音开头`/`拼音结尾` 等方位形用),
       裸句说的是"名字就是拼音", 整名 `^[A-Za-z]+$`; `包含拼音` 仍走包含。 */
    if (dim == XQD_NAME && !containsRel && (body == L"拼音" || body == L"纯拼音")) {
        const std::wstring r = L"^[A-Za-z]+$";
        XjsNlAiCond c;
        c.dim = dim;
        c.value = neg ? XjsAiNegateRe(r) : r;
        c.pin = XMODE_REGEX;
        XjsAiPush(out, c);
        pushExt();
        return true;
    }
    /* `版本号v2` 家族: `文件名有版本号v2` / `文件名版本号是v2` / `文件名是版本号v2` /
       `版本号v2.1`。`版本号` 规则只认带点号的 (`[vV]?1.2`), 短 v2 会被规则先吃掉,
       残段 `是v2` 落字面量或红字 (`版本号v2` 五个字, 文件名里根本没有 → 恒空)。
       这里把整段认下来, 编译 `[vV]N(?![0-9])` (版本号本是 v/V 串, 不区分大小写;
       尾部 lookahead 挡 v20)。只有 `文件名是版本号v2` 这种"名字就是…"才双锚,
       其余 (`有/包含/版本号是`) 都按包含。带逻辑词/结构词的更长串仍交给规则表。 */
    if (dim == XQD_NAME && body.compare(0, 3, L"版本号") == 0 &&
        body.find_first_of(L"或和与及不没非！!？?，,、;；") == std::wstring::npos) {
        bool eqName = matchedCop && matchedCop[0] &&
                      (matchedCop[wcslen(matchedCop) - 1] == L'是' ||
                       matchedCop[wcslen(matchedCop) - 1] == L'为');
        size_t p = 3;
        bool hadCop = false;
        static const wchar_t* const VCOP[] = { L"就是", L"等于", L"是", L"为", NULL };
        for (const wchar_t* const* c = VCOP; *c; c++) {
            const size_t n = wcslen(*c);
            if (body.compare(p, n, *c) == 0) { p += n; hadCop = true; break; }
        }
        const bool vLead = p < body.size() && (body[p] == L'v' || body[p] == L'V');
        /* `版本号是2.1` (纯数字版): 有系词才当真值收, 没系词交给规则表的 `版本号` */
        const bool nLead = hadCop && p < body.size() && iswdigit(body[p]);
        if (vLead || nLead) {
            std::wstring ver = vLead ? L"[vV]" : L"[vV]?";
            size_t q = vLead ? p + 1 : p;
            bool hasDigit = false;
            while (q < body.size() && (iswdigit(body[q]) || body[q] == L'.')) {
                if (iswdigit(body[q])) hasDigit = true;
                if (body[q] == L'.') ver += L"\\.";
                else ver += std::wstring(1, body[q]);
                q++;
            }
            while (q < body.size() && body[q] == L'的') q++;
            if (hasDigit && q == body.size()) {
                ver += L"(?![0-9])";
                if (eqName) ver = L"^" + ver + L"$";
                XjsNlAiCond c;
                c.dim = dim;
                c.value = neg ? XjsAiNegateRe(ver) : ver;
                c.pin = XMODE_REGEX;
                XjsAiPush(out, c);
                pushExt();
                return true;
            }
        }
    }
    /* `v数字` / `V数字` (`文件名带v数字`): 版本号前缀 + 数字 = `[vV][0-9]`。
       规则表只有 `版本号` 一条, `v` 与 `数字` 之间没有词根 → 整串落字面量 `v数字`, 恒空
       (2026-12-03 语料)。只在**整段就这四个字**时认, 带别的特征仍交回规则层。 */
    if (dim == XQD_NAME &&
        (body == L"v数字" || body == L"V数字" || body == L"v数" || body == L"V数")) {
        XjsNlAiCond c;
        c.dim = dim;
        c.value = neg ? XjsAiNegateRe(L"[vV][0-9]") : L"[vV][0-9]";
        c.pin = XMODE_REGEX;
        XjsAiPush(out, c);
        pushExt();
        return true;
    }
    /* 多特征: 每轮吃掉一条规则关键词。**按"最长命中优先"选键** (同长取更靠前) ——
       只靠表序挡不住短词吃长词: `百分号开头` 里的 `分号开头`、`以数字结尾` 里的
       `数字结尾` 都曾先命中, 剩个 `百/以` 变红字 (2026-10-21 源码对账实锤)。
       表序仍决定同长键的先后, 但不再依赖"长词必须写在前面"这种易踩约定。 */
    const std::wstring bodyKeep = body;    /* 规则词混进更长词时的回退底稿 (见下方 filler 闸) */
    size_t loneAt = std::wstring::npos, loneLen = 0;   /* 唯一一条规则的位置与长度 (回退判据) */
    for (;;) {
        const XjsAiRule* best = NULL;
        size_t bestAt = 0, bestLen = 0;
        bool bestIsDigit = false;                  /* 动态候选是 `<数>位数字` */
        std::wstring bestRe;                      /* 动态候选 (参数化形状) 命中时的正则 */
        const auto& rules = XjsAiNameRules();
        for (const auto& r : rules) {
            const size_t n = r.key.size();
            const size_t at = body.find(r.key);
            if (at == std::wstring::npos) continue;
            if (!best || n > bestLen || (n == bestLen && at < bestAt)) {
                best = &r; bestAt = at; bestLen = n;
                bestIsDigit = false;
            }
        }
        /* 动态候选: `<数>位数字` 是参数化生成的、不在表里 (XjsAiDigitCountRe)。
           与表里的键**一起比长度**，而不是另开一道前置短路 —— 它比裸 `数字` 长, 同一位置
           自然先吃它, 于是 `有六位数字和中文` 也能拆成两颗 (短路只能救整串恰好是一族的)。
           关系词 (`有`/`包含`) 只有这一层看得见 → 由它决定"名字里有一段"还是"整个名字就是" */
        if (dim == XQD_NAME || dim == XQD_CONTENT) {
            size_t dAt = 0, dLen = 0;
            std::wstring dRe;
            if (XjsAiDigitCountSpan(body, &dAt, &dLen) &&
                XjsAiDigitCountRe(body.substr(dAt, dLen), &dRe, containsRel) &&
                /* 同长同位置时**动态候选赢**: 表里 `八位数字` 那条只有一种锚定形, 而动态候选知道
                   这句话有没有 `有/包含` —— 让表赢就退回"把有读成是"那个错。
                   "已有候选"不能只看 `best`: 动态候选胜出时 best 被置 NULL, 只判 `!best`
                   会让下一个动态候选无条件覆盖前一个 (两颗本应各自成一条 AND) */
                (!(best || bestLen > 0) || dLen > bestLen || (dLen == bestLen && dAt <= bestAt))) {
                best = NULL; bestAt = dAt; bestLen = dLen; bestRe = std::move(dRe);
                bestIsDigit = true;
            }
        }
        /* `首字母是a` 一族与位数同待遇 (参数化形状, 表里没有) */
        if (dim == XQD_NAME) {
            size_t fAt = 0, fLen = 0;
            std::wstring fRe;
            if (XjsAiFirstLetterSpan(body, &fAt, &fLen, &fRe) &&
                (!(best || bestLen > 0) || fLen > bestLen || (fLen == bestLen && fAt <= bestAt))) {
                best = NULL; bestAt = fAt; bestLen = fLen; bestRe = std::move(fRe);
                bestIsDigit = false;
            }
        }
        if (!best && bestLen == 0) break;
        /* `<数>位数字` 后面跟 开头/结尾 (`三位数字结尾的`): 动态生成器默认"整名正好三位
           数字" (`^[0-9]{3}$`), 把尾上的方位词当虚词吃掉 = 语义从"以三位数字收尾"变成
           "整个名字就三位数字" (2026-12-03 语料实锤)。这里把紧邻的方位词并进吞掉的切片,
           并把正则改锚到对应一端。 */
        if (!best && bestIsDigit) {
            static const wchar_t* const TAILW[] = { L"结尾", L"末尾", L"收尾", L"结束", NULL };
            static const wchar_t* const HEADW[] = { L"开头", L"打头", L"起始", L"开始", NULL };
            std::wstring suf = XjsNlTrim(body.substr(bestAt + bestLen));
            std::wstring pre = XjsNlTrim(body.substr(0, bestAt));
            size_t addEnd = 0, addBeg = 0;
            bool tailPos = false, headPos = false;
            auto restIsGlue = [](const std::wstring& t) {
                return t.empty() || t == L"的" || t == L"是" || t == L"为";
            };
            for (const wchar_t* const* w = TAILW; *w; w++) {
                const size_t n = wcslen(*w);
                if (suf.compare(0, n, *w) != 0) continue;
                const std::wstring rest = XjsNlTrim(suf.substr(n));
                if (!restIsGlue(rest)) continue;
                tailPos = true;
                addEnd = n + (suf.size() - n);
                break;
            }
            for (const wchar_t* const* w = HEADW; *w; w++) {
                const size_t n = wcslen(*w);
                if (suf.compare(0, n, *w) != 0) continue;
                const std::wstring rest = XjsNlTrim(suf.substr(n));
                if (!restIsGlue(rest)) continue;
                headPos = true;
                addEnd = n + (suf.size() - n);
                break;
            }
            /* `结尾是三位数字`: 方位词在切片前面, 末尾可带 是/为/的 */
            for (const wchar_t* const* w = TAILW; *w && !tailPos && !headPos; w++) {
                std::wstring p2 = pre;
                size_t glue = 0;
                if (!p2.empty() && (p2.back() == L'是' || p2.back() == L'为' || p2.back() == L'的')) {
                    p2.pop_back();
                    glue = 1;
                }
                const size_t n = wcslen(*w);
                if (p2.size() >= n && p2.compare(p2.size() - n, n, *w) == 0) {
                    tailPos = true;
                    addBeg = n + glue;
                    break;
                }
            }
            for (const wchar_t* const* w = HEADW; *w && !tailPos && !headPos; w++) {
                std::wstring p2 = pre;
                size_t glue = 0;
                if (!p2.empty() && (p2.back() == L'是' || p2.back() == L'为' || p2.back() == L'的')) {
                    p2.pop_back();
                    glue = 1;
                }
                const size_t n = wcslen(*w);
                if (p2.size() >= n && p2.compare(p2.size() - n, n, *w) == 0) {
                    headPos = true;
                    addBeg = n + glue;
                    break;
                }
            }
            if (tailPos || headPos) {
                std::wstring r = bestRe;
                if (!r.empty() && r.front() == L'^') r.erase(0, 1);
                if (!r.empty() && r.back() == L'$') r.pop_back();
                if (tailPos) r += L"$";
                if (headPos) r = L"^" + r;
                bestRe = r;
                bestAt -= addBeg;
                bestLen += addBeg + addEnd;
            }
        }
        const std::wstring hitRe = best ? best->re : bestRe;
        /* `集数是5` / `集数为12` / `集数5`: 集数标签点名了编号、后面跟着裸数 = 要第 N 集
           —— 按集数生成器出正则 (与 `第5集` 同一族), 别把 `是5` 落成"评分/大小 ≥5"
           (2026-11-03 审计: 曾出 NAME[任意集数] + SIZE[>=5字节] 双假条件) */
        if (best && (best->key == L"集数" || best->key == L"话数")) {
            std::wstring rest = body.substr(bestAt + bestLen);
            size_t k = 0;
            for (;;) {
                if (k < rest.size() && (rest[k] == L'是' || rest[k] == L'为')) { k++; continue; }
                if (k + 1 < rest.size() && rest.compare(k, 2, L"正好") == 0) { k += 2; continue; }
                break;
            }
            size_t n0 = k;
            while (n0 < rest.size() && (iswdigit(rest[n0]) || XjsNlIsCnNum(rest[n0]))) n0++;
            if (n0 > k) {
                std::wstring epRe;
                if (XjsAiEpisodeRe(rest.substr(k, n0 - k) + L"集", &epRe)) {
                    body.erase(bestAt, bestLen + n0);
                    XjsNlAiCond c;
                    c.dim = dim;
                    c.value = epRe;
                    c.pin = XMODE_REGEX;
                    bool dup = false;
                    for (const auto& e : conds) if (e.value == c.value) { dup = true; break; }
                    if (!dup) {
                        conds.push_back(c);
                        condAt.push_back(bestAt);
                        if (conds.size() == 1) { loneAt = bestAt; loneLen = bestLen + n0; }
                        else { loneAt = std::wstring::npos; loneLen = 0; }
                    }
                    continue;
                }
            }
        }
        body.erase(bestAt, bestLen);
        std::wstring clsBody;
        if (neg || onlyHead) {
            if (XjsAiClassBody(hitRe, &clsBody)) { negCls.push_back(clsBody); negAt.push_back(bestAt); }
            else negAllClass = false;
        }
        XjsNlAiCond c;
        c.dim = dim; c.value = neg ? XjsAiNegateRe(hitRe) : hitRe; c.pin = XMODE_REGEX;
        bool dup = false;
        for (const auto& e : conds) if (e.value == c.value) { dup = true; break; }
        if (!dup) {
            conds.push_back(c); condAt.push_back(bestAt);
            if (conds.size() == 1) { loneAt = bestAt; loneLen = bestLen; }
            else { loneAt = std::wstring::npos; loneLen = 0; }
        }
    }
    body = XjsNlTrim(body);
    /* `名字是数字` / `文件名是中文`: 关系词是**显式 是/为**时整个名字就是这一类 ——
       与位数档"是=整名"的口径同一条 (2026-11-01 用户实锤), 与 纯数字/全是中文 同形。
       **裸类词不算** (`下划线` / `字母` 单独出现 = "名字里有X", 测试钉的既有口径);
       关系词是 有/包含 (containsRel) 时也仍是"名字里有一段", 不动。
       判据 = 唯一一条规则且恰好占满正文, 且那条规则是单个字符类 (锚定形/组合形不在此列)。
       关系词用 TextBody 真剥掉的那颗 (matchedCop), 不按原文邻接猜 —— 尾上的 `的<类型词>`
       切走后正文不再贴着句尾, `文件名是数字的文件夹` 曾因此把整名降成"含数字" (2026-11-07 修)。
       记忆口气整词以 是 收尾的 (`好像是/大概是/可能是/我记得是`) 尾上那个 就是关系词,
       照旧算数 —— 与既有行为一致 (`文件名好像是数字` 一直是整名, 测试钉着) */
    const size_t copN = matchedCop ? wcslen(matchedCop) : 0;
    const bool copWhole = matchedCop && copN > 0 && !containsRel &&
                          (copN == 1
                               ? (matchedCop[0] == L'是' || matchedCop[0] == L'为')
                               : matchedCop[copN - 1] == L'是');
    if (!neg && !onlyHead && !containsRel && copWhole && conds.size() == 1 &&
        loneAt == 0 && loneLen == bodyKeep.size()) {
        std::wstring clsBody;
        if (XjsAiClassBody(conds[0].value, &clsBody))
            conds[0].value = L"^[" + clsBody + L"]+$";
    }
    if (!conds.empty() && !XjsAiOnlyFillers(body)) {
        /* 残段不是方位/虚词时**有条件回退**成整条字面量: 规则词只是更长词的组成部分
           (`写了截止日期` 的 `日期` / `文件名包含版本号说明` 的 `版本号`)。三条窄判据
           (2026-10-25 矩阵七挂逼出来的): ① 唯一一条规则; ② 它贴着正文**末尾** (前缀形的
           `字母混合` 走或集并/双前瞻更准); ③ 残料是干净词缀 —— 没有 方位/系词/连接词
           (`文件名前面是中文` 那族要交给归一化重试)。三条有一条不满足 = 照旧红字 */
        static const wchar_t* const DIRTY[] = {
            L"、", L"，", L",", L"；", L";", L"或", L"和", L"与", L"及", L"也", L"又", L"还",
            L"前", L"后", L"末", L"开头", L"结尾", L"中间", L"里", L"中", L"内", L"上", L"下",
            L"是", L"为", L"叫", L"只能", L"必须", L"得", NULL };
        bool clean = conds.size() == 1 && loneAt != std::wstring::npos &&
                     loneAt + loneLen == bodyKeep.size() && !body.empty();
        for (const wchar_t* const* p = DIRTY; *p && clean; p++)
            if (body.find(*p) != std::wstring::npos) clean = false;
        if (clean) {
            conds.clear();
            negCls.clear();
            negAt.clear();
            body = bodyKeep;
        } else return false;
    }
    if (!conds.empty()) {
        if (!XjsAiOnlyFillers(body)) return false;
        /* 多特征 AND + 尾上只挂一个方位词 (`数字和字母结尾`): 每一侧都得带自己的锚定。
           有一侧是**裸字符类** (`[0-9]` 不带 ^/$) = 那个方位只作用在另一侧, 这颗实际是"名字里含数字"
           —— 静默把"结尾"扩大成" anywhere " (2026-10-29 真实语料)。把锚定复制到两侧又是恒空
           (一个文件只有一个结尾字符), 意思说不清 → 整句红字, 请写 `以数字结尾` / `以字母结尾` 分开 */
        {
            const std::wstring orig = XjsAiStripTailDe(bodyKeep);
            static const wchar_t* const TAILPOS[] = { L"结尾", L"末尾", L"收尾", L"结束", L"最后", NULL };
            static const wchar_t* const HEADPOS[] = { L"开头", L"打头", L"开始", L"起始", L"最先", NULL };
            bool tailPos = false, headPos = false;
            for (const wchar_t* const* p = TAILPOS; *p && !tailPos; p++) {
                const size_t n = wcslen(*p);
                if (orig.size() >= n && orig.compare(orig.size() - n, n, *p) == 0) tailPos = true;
            }
            for (const wchar_t* const* p = HEADPOS; *p && !headPos; p++) {
                const size_t n = wcslen(*p);
                if (orig.size() >= n && orig.compare(orig.size() - n, n, *p) == 0) headPos = true;
            }
            if (conds.size() > 1 && (tailPos || headPos)) {
                for (const auto& c : conds) {
                    const std::wstring& re = c.value;
                    if (re.empty()) continue;
                    /* 已显式锚在**另一端**的侧不算"没跟上方位词": `字母开头数字结尾`
                       两颗各自带 ^ 与 $, 尾上的 结尾 只属于第二颗 (2026-12-03 语料:
                       这条曾把整句判红) */
                    if (tailPos && re.back() != L'$' && re[0] != L'^') return false;
                    if (headPos && re[0] != L'^' && re.back() != L'$') return false;
                }
            }
        }
        /* 输出顺序 = **用户书写顺序** (规则层按"最长命中"扫描, 命中顺序和书写顺序无关；
           合并出来的字符类要能照着你打的字读回去, 例如 `空格和下划线` → `^[ _]*$`) */
        auto orderOf = [](const std::vector<size_t>& at) {
            std::vector<size_t> o(at.size());
            for (size_t i = 0; i < o.size(); i++) o[i] = i;
            std::sort(o.begin(), o.end(), [&](size_t a, size_t b) { return at[a] < at[b]; });
            return o;
        };
        if (onlyHead) {
            /* 整名限制 = 每个字符都落在这些类里: `^[<并集>]+$`。混进并不成字符集的规则
               (邮箱/符号) 表达不了"整名就是它" → 红字, 不猜 */
            if (!negAllClass || negCls.empty()) return false;
            std::wstring u;
            for (size_t k : orderOf(negAt)) if (u.find(negCls[k]) == std::wstring::npos) u += negCls[k];
            XjsNlAiCond mo;
            mo.dim = dim; mo.value = L"^[" + u + L"]+$"; mo.pin = XMODE_REGEX;
            XjsAiPush(out, mo);
            pushExt();
            return true;
        }
        if (neg && negAllClass && !negCls.empty()) {
            std::vector<std::wstring> bodies;
            for (size_t k : orderOf(negAt)) bodies.push_back(negCls[k]);
            XjsNlAiCond m;
            m.dim = dim; m.value = XjsAiMergeForbidden(bodies); m.pin = XMODE_REGEX;
            XjsAiPush(out, m);
            pushExt();
            return true;
        }
        /* 跨子句去重也走 XjsAiPush (与其余档一致): 同一句里说两遍不叠两颗 */
        for (size_t k : orderOf(condAt)) XjsAiPush(out, conds[k]);
        pushExt();
        return true;
    }
    /* 一条规则都没命中 = 字面量; 只认明确写了本档标签的, 且不许残留结构词。
       **尾标签那次剥离在这里撤回** (见上方 bodyTailLabel): 剥离只是为了让 `纯数字文件名` 这类
       "规则 + 标签"的写法能命中规则; 一个字面量句子里它是用户要搜的字, 撤回来才不丢内容
       (2026-10-24 起, **句首关系词 + 尾标签**的组合不撤回 —— `包含『绝密』的文件名` 的
       `文件名` 是档位说明不是内容; 头上有标签的 (`文件名包含我的文件名`) 照旧撤回) */
    if (!bodyTailLabel.empty() && !(containsRel && !labeled)) body = bodyTailLabel;
    /* 值**结尾**挂着"朝哪头排"的说法 = 排序档没接成的残段, 不是要搜的字 (`名字短的排前面` 曾落
       NAME[短的排前面]、`偏大的搁垫底` 曾落 NAME[搁垫底]、⑭ 归一改写后又落 `^短的排` 这类
       恒空锚定正则 = 假条件, 2026-11-03 十万句精度侧)。
       这一刀必须排在**方位锚定/长度/位数那几条之前** —— 排在字面量出口会被 ⑭ 的归一抢先
       (第十七轮同一坑)。只拦**没写关系词**的那一支: `文件名包含排前面` 那五个字是用户明写
       要搜的字, 照旧字面量。标记词只有 XJS_AI_SORT_MARK 一份 (与段限定那条同表) */
    if (!containsRel && XjsAiEndsSortMark(body)) return false;
    /* 四条"能写成正则、但不是表里特征"的说法: 方位+字面量 / 名称长度 / 名称位数 / 集数 / 通配符。
       除位数与集数外与字面量档同一道标签闸 (没写 `文件名/内容` 这类标签的句子不许凭空变成正则) */
    {
        std::wstring re;
        bool headPos = false;
    /* 正文方位锚 + 方位词字面量 (`正文以结束结尾` / `正文结尾是结束`): 普通
       XjsAiAnchorLiteralRe 的 hasPos 会把 `结束` 当方位词跳过，这里先接住。 */
    if (dim == XQD_CONTENT) {
        std::wstring sre;
        if (XjsAiContentStructAnchor(body, &sre)) {
            XjsNlAiCond sc;
            sc.dim = XQD_CONTENT;
            sc.value = sre;
            sc.pin = XMODE_REGEX;
            XjsAiPush(out, sc);
            pushExt();
            return true;
        }
    }
    const bool anchored = XjsAiAnchorLiteralRe(body, &re, &headPos);
        const bool length = !anchored && XjsAiRegexGen::NameLengthAny(body, &re);
        const bool digits = !anchored && !length && XjsAiDigitCountRe(body, &re, containsRel);
        const bool episode = !anchored && !length && !digits && XjsAiEpisodeRe(body, &re);
        const bool posCh = !anchored && !length && !digits && !episode && XjsAiPositionCharRe(body, &re);
        const bool wildcard = !anchored && !length && !digits && !episode && !posCh &&
                              XjsAiWildcardLiteralRe(body, &re);
        const bool hit = anchored || length || digits || episode || posCh || wildcard;
        /* 方位在前的写法 (`开头是报告的文档`) **不要标签**: 那两个字已经说了"比的是名字那一段"。
           方位在后的 (`扩展名以a开头`) 必须认标签或先经段限定换段 —— 否则 `扩展名` 这种档位词
           会被当成字面量吞进正则 (2026-10-22 断言实锤)。
           位数同样不要标签: `六位数字` 自己就是形状词, 与表里 `八位数字` 同一待遇 ——
           要标签才会让 `六位数字的文件` 落回字面量 (与表内条目行为不一致 = 同形两种读法)。
           集数同理: `第5集` 三个字自己就是"比名字里的编号", 逗号后面光秃秃一句也要能认 */
        if (hit && (labeled || bareLiteral || (anchored && headPos) || digits || episode || posCh)) {
            XjsNlAiCond c;
            c.dim = dim; c.value = neg ? XjsAiNegateRe(re) : re; c.pin = XMODE_REGEX;
            XjsAiPush(out, c);
            pushExt();
            return true;
        }
    }
    if (!labeled && !bareLiteral && !(containsRel && !bodyTailLabel.empty())) return false;
    /* `文件名等于report` / `名字就是report` / `文件名完全等于报告`: 关系词是等号，
       不是"含 report"。只对名字档生效；正文档的等号没有全文相等语义，仍按包含。 */
    if (dim == XQD_NAME && !containsRel && matchedCop &&
        (!wcscmp(matchedCop, L"等于") || !wcscmp(matchedCop, L"完全等于") ||
         !wcscmp(matchedCop, L"就是"))) {
        XjsNlAiCond c;
        c.dim = dim;
        c.value = L"^" + XjsAiLitEsc(body) + L"$";
        c.pin = XMODE_REGEX;
        XjsAiPush(out, c);
        pushExt();
        return true;
    }
    if (XjsAiHasStructureWord(body) || body.size() > 200) return false;
    /* 关系词是"包含"那一族时, 尾上的 `的` 是修饰助词不是要搜的字 (`文件名里有报告的` = 含 报告);
       没写关系词的 (`文件名是真的`) 那个 `的` 是用户要搜的字, 不动 (与"字面量按原文"口径一致) */
    if (containsRel) {
        std::wstring t = body;
        while (!t.empty() && t.back() == L'的') t.pop_back();
        t = XjsNlTrim(t);
        /* 取值尾上挂着的"把结果给我弄出来"那一族不是要搜的字 (`名字里带（备份）的文件夹都翻出来`
           曾落 NAME[（备份）的文件夹都翻出来] = 恒空假条件, 2026-11-03 十万句精度侧) ——
           用**同一张**句尾祈使表 (XjsAiNormTailImp 内部循环剥客套尾, `rest 非空` 守卫保住
           `文件名包含看看` 这类整段就是那个词的取值)。带引号的取值不碰: 引号本身就剥不动 */
        if (!t.empty() && t.find(L'“') == std::wstring::npos && t.find(L'"') == std::wstring::npos &&
            t.find(L'「') == std::wstring::npos && t.find(L'【') == std::wstring::npos)
            t = XjsAiNormTailImp(t);
        if (!t.empty()) body = t;
    }
    /* `内容包含A和B` 的"和"是两条独立条件 (文档写明的多特征 AND);
       `文件名是A和B` 的"是"是整名字面量, 不拆。判据 = 关系词, 不是按词表猜。 */
    if (containsRel) {
        std::vector<std::wstring> parts;
        if (XjsAiSplitLiteralAnd(body, &parts)) {
            for (const auto& part : parts)
                if (XjsAiHasLogicWord(part) || XjsAiHasStructureWord(part)) return false;
            for (const auto& part : parts) {
                /* 每段自己剥引号: 整段剥会把 `报价"和"合同" 剥成不对称 (尾引号只落在最后一段) */
                std::wstring pv = part;
                XjsAiStripQuoteDe(pv);
                if (pv.empty()) pv = part;
                XjsNlAiCond c;
                const std::wstring pvRe = XjsAiLitEsc(pv);      /* 每段都是字面量 (元字符不许当正则) */
                c.dim = dim; c.value = neg ? XjsAiNegateRe(pvRe) : pvRe; c.pin = XMODE_REGEX;
                XjsAiPush(out, c);
            }
            pushExt();
            return true;
        }
    }
    /* 字面量正文里还夹着一段**时间短语** (`文件名包含报告的昨天修改的docx` 切走 `的docx` 后
       body=`报告的昨天修改`): 名称档先于 ⑪ 时间+格式 层跑到, 不补这一刀就把 `昨天修改`
       吞进恒空正则 (2026-10-25 语料)。判据与 TimeExtTail 第二层同款 —— 的 后面那截
       TryTime 真认得 (带时间窗) 才切, `文件名包含昨天的报告` 的 `报告` 认不出, 照旧字面量 */
    if (!neg) {
        const size_t p = body.rfind(L'的');
        if (p != std::wstring::npos && p > 0 && p + 1 < body.size()) {
            XjsNlAiCond tc;
            if (XjsAiTryTime(body.substr(p + 1) + L"的", &tc)) {
                std::wstring head = body.substr(0, p);
                while (!head.empty() && head.back() == L'的') head.pop_back();
                head = XjsNlTrim(head);
                if (!head.empty()) {
                    XjsNlAiCond c2;
                    c2.dim = dim; c2.value = XjsAiLitEsc(head); c2.pin = XMODE_REGEX;
                    XjsAiPush(out, c2);
                    XjsAiPush(out, tc);
                    pushExt();
                    return true;
                }
            }
        }
    }
    /* 正文取值尾上挂着"那一类文件"的称呼 (2026-11-07 十亿行行业级普查 族31: 内容域只有
       10.5% 通，最大的形状就是 `找正文提到信创改造的利润分析对账单`)：用户要搜的正文是
       `信创改造`，后面那截是**要找的文件名**。整串当正文取值 = 去每个文件正文里找
       "信创改造的利润分析对账单"这九个字 = 恒空假条件。判据三条，缺一不切：
       ① 这一档是正文 (名字档不切——`文件名包含A的B` 整串就是要搜的那串字)；
       ② `的` 后面那一截自己过品类词闸 (XjsAiTradeNounValue 认得)，且不含第二个 `的`；
       ③ `的` 前面还剩字。切出来 = 正文一颗 + 名字一颗，与 `讲的X的文档` 那族同一形状。 */
    if (!neg && dim == XQD_CONTENT) {
        const size_t p = body.rfind(L'的');
        if (p != std::wstring::npos && p > 0 && p + 1 < body.size()) {
            std::wstring tail = XjsNlTrim(body.substr(p + 1));
            while (!tail.empty() && tail.back() == L'的') { tail.pop_back(); tail = XjsNlTrim(tail); }
            std::wstring head = XjsNlTrim(body.substr(0, p));
            while (!head.empty() && head.back() == L'的') { head.pop_back(); head = XjsNlTrim(head); }
            std::wstring nm;
            /* 引号/书名号里说的是"这串字整体" (`内容包含"成交金额的报表"`) —— 不许在中间切。
               判据看 **raw**: 到这一步的 body 已经被引号剥净, 只看 body 就漏掉这一族 */
            const bool quoted = raw.find_first_of(L"\"'“‘「『【《") != std::wstring::npos;
            if (!quoted && tail.size() >= 2 && head.size() >= 2 &&
                tail.find(L'的') == std::wstring::npos && XjsAiTradeNounValue(tail, &nm)) {
                XjsNlAiCond c1;
                c1.dim = XQD_CONTENT; c1.value = XjsAiLitEsc(head); c1.pin = XMODE_REGEX;
                XjsAiPush(out, c1);
                XjsNlAiCond c2;
                c2.dim = XQD_NAME; c2.value = XjsAiLitEsc(tail); c2.pin = XMODE_REGEX;
                XjsAiPush(out, c2);
                pushExt();
                return true;
            }
        }
    }
    XjsNlAiCond c;
    /* 字面量兜底的总出口 (名字与正文共用这一条, 差别只在 dim): 用户写的这几个字**按字面比**,
       要正则请直接用 `@文件名[正则]:` 那颗 —— 这里把原文当正则交出去过, `C++` / `报告(终稿)` /
       `1.5` 都会被 PCRE 重新解释 (转义口径见 XjsAiLitEsc)。
       `的X` 同词连排的嵌套 (`视频的文件夹的文件夹的文件夹…`) 不收 = 恒空假条件 (见助手函数头) */
    if (XjsAiNestedDupName(body)) return false;
    /* 复指词挂在字面量里 (`过完年那阵子写的计划` 的 那阵子写): 复指说的是**上一段时间**,
       不是要搜的字 —— 时间档没把它接进时间条件 = 双层后缀表达不了, 红字不猜 (2026-11-11 探针) */
    {
        static const wchar_t* const REIDX[] = { L"那阵子", L"那会儿", L"的时候", L"那时候", NULL };
        for (const wchar_t* const* p = REIDX; *p; p++)
            if (body.find(*p) != std::wstring::npos) return false;
    }
    const std::wstring litRe = XjsAiLitEsc(body);
    c.dim = dim; c.value = neg ? XjsAiNegateRe(litRe) : litRe; c.pin = XMODE_REGEX;
    XjsAiPush(out, c);
    pushExt();
    return true;
}

/* 子句 → 条件 (递归入口, 定义在本文件末尾): 包含/尾段尺寸/尾段排序 都要拿"剩下那截"再走一遍链路 */

/* ==================== 行业品类词 (单裸名词兜底的白名单) ====================
 * `找合同` / `病历` / `图纸` 这类"一句就是一个品类词"的输入: 正链各档与触发词典都认不
 * 走不到兜底, 这里落 **NAME 字面量** (名字含这个词 —— 与 `和X有关` 的主题词同一条通行
 * 退路, 文件名带品类词是这类请求的通行形态)。**表外词照旧红字**: 2026-10-23 语料定下的
 * "整串没有条件遮挡的裸名词不当字面量"口径不破 (`找啊啊啊` 那种还是红), 只有这张表里
 * 的真品类词放行 —— 宁可漏加不许错加, 每个词必须: ① 语义就是一类文件的称呼;
 * ② 不与既有档冲突 (类型词 文件/视频、引擎分组词 pdf/歌曲、时间词 都不在本表);
 * ③ 词典认领优先级更高 (兜底挂在词典之后, 用户教过的词先走词典正则)。
 * 加词只改表, 判据是整串等值匹配 (复合短语 `会议纪要` 与单词 `合同` 同形)。 */
static const wchar_t* const XJS_AI_TRADE_NOUNS[] = {
    /* 通用文书 */
    L"合同", L"协议", L"协议书", L"补充协议", L"契约", L"方案", L"计划", L"规划", L"计划书",
    L"策划案", L"总结", L"工作总结", L"年度总结", L"汇报", L"报告", L"申请表", L"登记表",
    L"审批表", L"通知", L"公告", L"通报", L"公文", L"红头文件", L"证明", L"介绍信", L"承诺书",
    L"清单", L"名单", L"花名册", L"通讯录", L"模板", L"范本", L"样表", L"台账", L"档案", L"卷宗",
    /* 法务 */
    L"起诉状", L"判决书", L"公函", L"律师函", L"授权书", L"委托书", L"公证书", L"法律意见书",
    L"劳动合同", L"租赁合同", L"购房合同", L"装修合同", L"聘用协议", L"保密协议", L"竞业协议",
    L"股权转让协议", L"房屋租赁合同", L"仲裁材料", L"调解书",
    /* 财务 */
    L"发票", L"收据", L"凭证", L"记账凭证", L"账单", L"对账单", L"流水", L"报表", L"预算表",
    L"决算表", L"报销单", L"报价单", L"询价单", L"采购单", L"出入库单", L"领料单", L"明细表", L"汇总表",
    /* 行政/会议 */
    L"会议纪要", L"会议记录", L"纪要", L"工单", L"值班日志", L"工作日志", L"日志", L"巡检记录",
    L"巡检表", L"会议材料", L"汇报材料",
    /* 人力 */
    L"简历", L"离职证明", L"考勤表", L"工资条", L"工资表", L"绩效表", L"入职登记表",
    /* 教育/科研 */
    L"教案", L"课件", L"讲义", L"试卷", L"习题", L"真题", L"题库", L"课程表", L"成绩单",
    L"教材", L"统计表", L"成绩统计表", L"论文", L"毕业论文", L"开题报告", L"文献综述",
    L"实验报告", L"实习报告", L"调研报告", L"作业",
    /* 医疗 */
    L"病历", L"处方", L"化验单", L"诊断书", L"出院小结", L"体检报告", L"检查报告", L"医嘱单",
    /* 工程/制造 */
    L"图纸", L"施工图", L"户型图", L"效果图", L"竣工图", L"标书", L"招标文件", L"投标文件",
    L"验收单", L"竣工报告", L"竣工验收报告", L"质检报告", L"检测报告", L"检验报告", L"说明书",
    L"操作手册", L"用户手册", L"指南", L"操作规程", L"工艺文件", L"维修手册",
    /* 设计/创意 */
    L"素材", L"源文件", L"样稿", L"原稿", L"初稿", L"定稿", L"稿件", L"海报", L"插画", L"图标",
    L"画册", L"宣传册", L"简介", L"样机图",
    /* 媒体/出版 */
    L"剧本", L"脚本", L"台本", L"字幕", L"歌词", L"曲谱", L"乐谱", L"歌谱", L"菜谱", L"食谱",
    /* 电商/运营 */
    L"订单", L"运单", L"快递单", L"商品清单", L"营销方案", L"可行性报告", L"攻略", L"笔记",
    /* 保险/摄影 */
    L"保单", L"投保单", L"理赔单", L"相册", L"原片", L"样片", L"成片", L"粗剪", L"花絮",
    /* 开放组合名词的收尾通名 (2026-11-06 百条行业语料): `客户报价单` / `高血压随访记录` /
     `支付接口实现` / `调用Redis缓存的地方` 这类"修饰语+品类通名"的开放组合整词表追不上,
     兜底档按**尾缀匹配**认它们 (修饰部分过 BareNounShape 闸) —— 这些通名不与类型词/
     时间词冲突 (`文件` 这类类型词不在此列, 那族走⑬b 名词类型尾档) */
    L"实现", L"模块", L"地方", L"案例", L"流程", L"接口", L"配置", L"记录", L"日志", L"文档",
    L"资料", L"材料", L"模板", L"规范", L"标准", L"规程", L"条款", L"汇总", L"教程", L"脚本",
    L"结果", L"报表", L"代码", L"情况", L"文本", L"文案", L"日报", L"周报", L"月报", L"年报",
    L"病例", L"设计稿", L"方案书", L"组织架构图", L"架构图", L"物料清单",
    /* 行业级 v1 普查补齐的载体词 (2026-11-07，十亿行→23.8 万形状): 语料 79 个"主题×载体"
       通名里 38 个原先整句红字 (`找登录模块排期表` / `肺结节指导单` / `新能源车评测复盘` /
       `大客户合同书`)。同一张表两处都用: 整词形 = `找提案`，收尾通名 = `数字化转型提案`
       (修饰部分照旧过 XjsAiTradeModOk 闸)。
       **不收** 单字 `函` (`公函/律师函` 已在表里，裸 `函` 会把 `函件号码` 这类切开);
       思维导图/扫描件/安装包/字体/备份/录音/截图/PPT/日志文件/字幕文件/设计源文件 有扩展名
       分组，走 ⑬b 类型尾表 (那里不收 软件/程序/网页/代码: 它们会抢 64位/触发词典的档)。 */
    L"草稿", L"甘特图", L"简报", L"打印件", L"录屏", L"手稿", L"终稿",
    L"提案", L"提纲", L"大纲", L"小结", L"明细", L"说明", L"话术", L"存根", L"手册",
    L"档案", L"案例汇编", L"数据导出", L"素材包", L"流程卡", L"处方笺", L"指导单",
    L"同意书", L"意见书", L"投标书", L"合同书", L"复盘", L"转写", L"排期表", L"分析表",
    L"对比表", L"计划表", L"核算表", L"考核表", L"签到表", L"申报表", L"点检表", NULL };
static bool XjsAiIsTradeNoun(const std::wstring& t) {
    for (const wchar_t* const* p = XJS_AI_TRADE_NOUNS; *p; p++)
        if (t == *p) return true;
    return false;
}
/* 兜底/时间尾档共用的"修饰短语"闸 (与 BareNounShape 同源, 三处放宽 — 2026-11-06 百条语料实锤):
   ① BAD 方位字 上/下/前/后/里/中/内 用 find 会误杀 `上季度财务报表` 的修饰 —— 去掉;
   ② 不查引擎格式词表 —— `Transformer论文` 的修饰 `Transformer` 长得像扩展名但是真关键词
      (格式词闸留给整词形那一支);
   ③ 打头时间词拒 —— `上季度财务报表` 的 `上季度` 是条件不是名字的一部分, 该走时间尾档
      (TIME+NAME), 收成 NAME[上季度财务报表] 就是恒空假条件 */
static bool XjsAiTradeModOk(const std::wstring& m) {
    if (m.size() < 2 || m.size() > 16) return false;
    static const wchar_t* const BAD[] = {
        L"的", L"了", L"吗", L"吧", L"呢", L"啊", L"和", L"或", L"与", L"及",
        /* 文件/资料/东西 **不进** BAD: `文件上传功能实现` 的 `文件` 是短语组成部分
           (2026-11-06 行业语料), find 误杀整族; `文件夹/目录` 保留 —— 它们打头说明
           是容器形状 (`文件夹里的X`), 兜底收了就是 NAME[文件夹里] 假条件 */
        L"文件夹", L"目录", L"内容", L"正文",
        L"几", L"些", L"大于", L"小于", L"高于", L"低于", L"超过", L"不到", L"等于",
        L"以上", L"以下", L"以内", L"之内", L"评分", L"分数", L"大小", L"尺寸", L"长度",
        L"数量", L"个数", L"排序", L"升序", L"降序", L"优先", L"左右", L"上下",
        NULL };
    for (const wchar_t* const* p = BAD; *p; p++)
        if (m.find(*p) != std::wstring::npos) return false;
    static const wchar_t* const HEAD[] = {
        L"上个月", L"上季度", L"上半年", L"上一年", L"上周", L"上月",
        L"去年", L"今年", L"最近", L"昨天", L"前天", L"今天", L"这周", L"本月", L"上次",
        /* 未来时间词与过去同档: `明天下载的文档` 的修饰是时间短语, 时间档 (含"还没到"红字)
           才是它的归宿 —— 放进品类词的修饰里会落 NAME[明天下载] 恒空字面量
           (2026-11-11 探针实锤, 与 修改/下载 的既有多档红字口径同源) */
        L"明天", L"明儿", L"明个", L"后天", L"大后天", L"后一日", L"次日", L"翌日",
        L"明年", L"来年", L"明早", L"明晚", L"下周", L"下星期", L"下礼拜", L"下个月",
        L"下月", L"下季度", L"下半年", L"未来", L"接下来", L"今后", L"往后", L"将来", NULL };
    for (const wchar_t* const* p = HEAD; *p; p++)
        if (m.compare(0, wcslen(*p), *p) == 0) return false;
    if (XjsAiQuestionResidue(m)) return false;
    static const wchar_t* const DEMON[] = { L"那些个", L"这些个", L"些许", L"某个", L"某些", NULL };
    for (const wchar_t* const* p = DEMON; *p; p++)
        if (m.find(*p) != std::wstring::npos) return false;
    {
        static const wchar_t* const TAILP = L"吧呢吗啊哈呗啦哦噢哟嘛咯呀";
        if (m.find_last_of(TAILP) == m.size() - 1) return false;
        if (m.find(L"出来") != std::wstring::npos) return false;
    }
    for (const wchar_t ch : m) {
        if (ch >= 0x80) continue;
        if (iswalnum(ch) || ch == L' ' || ch == L'-' || ch == L'_' || ch == L'+' || ch == L'.') continue;
        return false;
    }
    return true;
}
    /* 品类名词短语的三层判定 → NAME 值。2026-11-06 百条行业语料:
   ① 整串是白名单品类词 (`找合同` 的 `合同`) → NAME[整串] (整词形过引擎格式词闸);
   ② `<短语>的<品类词>` (`用户登录模块的代码`) → 剥掉 `的品类词`, NAME[短语] ——
      品类词只是"这类文件的称呼", 短语才是要搜的关键词;
   ③ `<短语><品类词>` 连写 (`客户报价单` / `高血压随访记录` / `Transformer论文`) ——
      开放组合整词表追不上; 通名收尾只用来判定"这是个名词短语", 值落整串。
   ④ `白名单词 + 大写ASCII缩写` (`保密协议NDA` / `物料清单BOM`): 缩写是行业惯用叫法的
      一部分, 不是扩展名 (BOM 大写, 与小写编码说法 bom 分道)。
   修饰部分过 XjsAiTradeModOk 闸; 表外词回假照旧红字 (2026-10-23 口径对表外词不破) */
bool XjsAiTradeNounValue(const std::wstring& t, std::wstring* name) {
    if (t.empty()) return false;
    /* 句首挂着指代/记忆壳 (`那份报告` / `好像有个登录模块配置`) → 拿剥完的本体重走一遍:
       那几个字永远不可能是文件名的一部分, 收进 NAME = 恒空假条件。
       剥完本体仍读不成名词短语就退回整串原判 (剥壳不制造新放行, 只在原形状上洗干净) */
    {
        std::wstring bare;
        if (XjsAiStripMemoShell(t, &bare) && !bare.empty() && bare != t) {
            std::wstring sub;
            if (XjsAiTradeNounValue(bare, &sub)) { *name = sub; return true; }
        }
    }
    if (XjsAiIsTradeNoun(t)) {
        if (!XjsNlExtSql("Ext", t).empty()) return false;    /* 引擎格式词归扩展名档, 不收名字 */
        *name = t;
        return true;
    }
    {
        /* ④ 白名单词 + 大写缩写尾 (`保密协议NDA` / `物料清单BOM`): 从**尾**数大写 ASCII
           (1..6 个), 剩下的头是白名单品类词 → 缩写是叫法的一部分, NAME 落整串 */
        size_t k = t.size();
        while (k > 0 && t[k - 1] >= L'A' && t[k - 1] <= L'Z') k--;
        const size_t acr = t.size() - k;
        if (k > 0 && acr > 0 && acr <= 6) {
            const std::wstring head = t.substr(0, k);
            if (XjsAiIsTradeNoun(head)) { *name = t; return true; }
        }
    }
    const wchar_t* best = NULL;
    bool deForm = false;
    for (const wchar_t* const* p = XJS_AI_TRADE_NOUNS; *p; p++) {
        const size_t n = wcslen(*p);
        const bool deTail = t.size() > n + 1 &&
                            t.compare(t.size() - n, n, *p) == 0 &&
                            t[t.size() - n - 1] == L'的';
        if (deTail && (!best || n > wcslen(best))) { best = *p; deForm = true; continue; }
        if (!deForm && (!best || n > wcslen(best)) &&
            t.size() > n && t.compare(t.size() - n, n, *p) == 0) { best = *p; }
    }
    if (!best) return false;
    const size_t n = wcslen(best);
    std::wstring mod = deForm ? t.substr(0, t.size() - n - 1) : t.substr(0, t.size() - n);
    mod = XjsNlTrim(mod);
    /* 连写形剥掉尾 `的` (`客户投诉支付失败的处理记录` → 修饰=`客户投诉支付失败的`):
       那个 `的` + 品类词是"这类文件"的称呼, 名字要落剥完的本体 —— 与 `的形` 同一语义 */
    bool hadDe = false;
    while (!mod.empty() && mod.back() == L'的') { mod.pop_back(); hadDe = true; }
    mod = XjsNlTrim(mod);
    if (!XjsAiTradeModOk(mod)) return false;
    *name = (deForm || hadDe) ? mod : t;                     /* 有 `的` 分隔 = 品类词是称呼 */
    return true;
}
/* 单裸名词兜底: `找合同` / `病历` / `找审计报告` / `查客户报价单` —— 正链各档与触发词典
   都认不走不到这里 (三层形状判定见 XjsAiTradeNounValue)。归一剥完为空也回假 */
bool XjsAiTryBareTradeNoun(const std::wstring& raw, std::vector<XjsNlAiCond>* out) {
    std::wstring t = XjsAiNormHead(XjsAiNormTailImp(XjsNlStripTailPleasure(XjsNlTrim(raw))));
    t = XjsNlTrim(t);
    std::wstring name;
    if (!XjsAiTradeNounValue(t, &name)) {
        /* 归一头 LEAD **最长命中**会误剥: `查出院小结` 的 `查出` 是祈使而 `出院` 是关键词,
           剥成 `院小结` 谁也不认 —— 用单字祈使变体重试原串 (2026-11-06 语料实锤) */
        static const wchar_t* const V[] = { L"查", L"找", L"搜", L"看", L"翻", L"捞", NULL };
        const std::wstring orig = XjsAiNormTailImp(XjsNlStripTailPleasure(XjsNlTrim(raw)));
        for (const wchar_t* const* v = V; *v; v++) {
            if (orig.compare(0, 1, *v) != 0) continue;
            const std::wstring rest = XjsNlTrim(orig.substr(1));
            if (rest.empty() || !XjsAiTradeNounValue(rest, &name)) continue;
            t = rest;
            goto got;
        }
        return false;
    }
got:
    XjsNlAiCond c;
    c.dim = XQD_NAME;
    c.value = XjsAiLitEsc(name);       /* 品类词落"名字含这几个字" = 字面量, 不许当正则解释 */
    c.pin = XMODE_REGEX;
    XjsAiPush(out, c);
    return true;
}


