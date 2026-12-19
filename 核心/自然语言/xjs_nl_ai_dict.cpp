#include "xjs_nl_crt.h"
/* xjs_nl_ai_dict.cpp — @一句话拆句器的触发词典认领（自 xjs_nl_ai.cpp 拆分，契约见 xjs_nl.h） */
#include "xjs_nl_ai_int.h"

/* ---- 触发词典 (XjsNlAiSplit 的 dict 参数) 的两个消费点 ----
 * 词典条目由宿主装载时换算/组合好 (xjs_nl.h XjsNlAiDictItem), 这里只搬运不解释。
 * 消费点①= 子句解析成立后, 把本段里"值能被触发词通配完整匹配"的名词字面量条件换成词典正则
 * (时间等其它条件不动); ②= 整段读不懂的最后一道, **以触发词(可带通配)收尾**才整段由词典
 * 条件代表 (长在句腰的动词不认 —— `找一下我录制的视频` 的 `录制`, 2026-10-30 误触发实锤)。
 * 两处比较都过 `XjsAiDictWordEq` (原形 + 剥掉类名尾那一形) —— 见下面那张表的注释。
 * 这是"不替用户猜"铁律唯一的例外: 词典是用户自己配的, 认领的就是他教过的词 */
bool XjsAiDictCondOf(const XjsNlAiDictItem& it, XjsNlAiCond* c) {
    if (it.regex.empty()) return false;
    c->dim = it.dim;
    c->value = it.regex;
    c->pin = it.pin;
    c->target = it.target;
    return true;
}
/* 值 → 词典条目名 (对外只有 XjsNlAiRegexNameOf 一个门, 这一层是它的①): 收口态胶囊值段的短显示用。
   认领/替换两条路把词条的正则**原样**搬进条件 (XjsAiDictCondOf), 所以胶囊上的值与 it.regex
   是同一个串, 精确比对即可 —— 不做正则解释、不剥包装: 值差一个字就不是那条 (用户改过一半的
   照原样显示)。同值多条取先装载的那条 (与拆句器认领的先后一致); 词典没这条 = 回假。
   dict 由调用方注入 (宿主传装载好的那一份) —— 模块独立口径: 不回头调主程序的 XjsAiDictGet */
static bool XjsAiDictNameOf(int dim, const std::wstring& value, std::wstring* name,
                            const std::vector<XjsNlAiDictItem>* dict) {
    if (name) name->clear();
    if (value.empty() || !dict) return false;
    for (const auto& it : *dict) {
        if (it.dim == dim && it.regex == value) {
            if (name) *name = it.name;
            return true;
        }
    }
    return false;
}
/* 同一个正则的十几个同义 key 里, 以方位词**打头**的那一形 (`开头方括号`) 读起来像半截话,
   词根在前的那一形 (`方括号开头`) 才是日常写法 —— 只在等长平手时用这条偏向, 长度优先不变 */
static bool XjsAiKeyLeadsForm(const std::wstring& k) {
    for (const wchar_t* const* p = XJS_AI_NAME_HEAD_FORMS; *p; p++)
        if (k.size() > wcslen(*p) && k.compare(0, wcslen(*p), *p) == 0) return true;
    for (const wchar_t* const* p = XJS_AI_NAME_TAIL_FORMS; *p; p++)
        if (k.size() > wcslen(*p) && k.compare(0, wcslen(*p), *p) == 0) return true;
    return false;
}
/* 值 → 内置口语外形说法名 (本文件内私有, 对外走下面的 XjsNlAiRegexNameOf): 与词典条目名同一条
   纪律 —— 规则命中时条件值就是把 best->re 原样搬过去 (XjsAiTextFeatures), 所以按正则串精确反查
   XjsAiNameRules() 那张合成表即可, 不做正则解释。一个正则对应十几个方位/整名同义 key
   (`^[0-9]+$` = 纯数字 / 全是数字 / 只有数字 / …), 取**最短**那一形 = 最一般的词根,
   同长按上面那条偏向、再按表序取先出现的 (表序固定 → 同一颗每次跑出同一个名字)。
   反查表按 re 建一次 (合成表本身也是进程一次): 收口态胶囊每帧都要问, 逐条扫不划算。
   规则表只喂 文件名/文件内容 两档 (XjsAiTextFeatures 的 labels+dim), 别档不认 */
static bool XjsAiShapeNameOf(int dim, const std::wstring& value, std::wstring* name) {
    if (dim != XQD_NAME && dim != XQD_CONTENT) return false;
    static const std::map<std::wstring, std::wstring> T = [] {
        std::map<std::wstring, std::wstring> m;
        for (const auto& r : XjsAiNameRules()) {
            const auto it = m.find(r.re);
            if (it == m.end() || r.key.size() < it->second.size() ||
                (r.key.size() == it->second.size() && !XjsAiKeyLeadsForm(r.key) && XjsAiKeyLeadsForm(it->second)))
                m[r.re] = r.key;
        }
        return m;
    }();
    const auto it = T.find(value);
    if (it == T.end()) return false;
    *name = it->second;
    return true;
}
/* ---- 复合形的两条"剥壳" (收口态短显示用, 见 XjsNlAiRegexNameOf) ----
   只认本模块自己拼出来的那两种包装形状, 认不出就整颗不命名 —— 不是通用正则解析 */
/* XjsAiNegateRe 的全部输出 = 本函数认的全部输入 (改那边必须改这里):
   form=1 未锚定的 X → `^(?!(?:.*(?:X)))` · form=2 已锚定的 ^X → `^(?!(?:X))` (剥壳把 ^ 补回去)。
   同一条串可能两种形都过前缀/尾闸 (X 自己以 ) 收尾时尾数撞车), 所以按形逐一试, 认不出换下一种 */
static bool XjsAiNegatePeel(const std::wstring& v, int form, std::wstring* inner) {
    static const std::wstring H1 = L"^(?!(?:.*(?:";   /* form=1 */
    static const std::wstring T1 = L")))";
    static const std::wstring H2 = L"^(?!(?:";        /* form=2 */
    static const std::wstring T2 = L"))";
    const std::wstring& h = (form == 1) ? H1 : H2;
    const std::wstring& t = (form == 1) ? T1 : T2;
    if (v.size() <= h.size() + t.size()) return false;
    if (v.compare(0, h.size(), h) != 0 || v.compare(v.size() - t.size(), t.size(), t) != 0) return false;
    *inner = v.substr(h.size(), v.size() - h.size() - t.size());
    if (form == 2) inner->insert(0, 1, L'^');
    return true;
}
/* 并集支 (`XjsAiTextFeatures` 的 `or` 那一支) 拼的是 `(?:A)|(?:B)|…` = 顶层 | 分侧、每侧各包一层
   (?:…)。括号深度只算 ASCII 括号、`\` 连吃下一字 (正则里的 `\)` 不是括号)。回假 = 不是这个形状
   (含括号不配对、只有一侧、某一侧不是整条被 (?:…) 包住) */
static bool XjsAiAltPeel(const std::wstring& v, std::vector<std::wstring>* sides) {
    int depth = 0;
    std::wstring cur;
    for (size_t i = 0; i < v.size(); i++) {
        const wchar_t c = v[i];
        if (c == L'\\') { cur += c; if (i + 1 < v.size()) cur += v[++i]; continue; }
        if (c == L'|' && depth == 0) { sides->push_back(cur); cur.clear(); continue; }
        if (c == L'(') depth++;
        else if (c == L')' && --depth < 0) return false;
        cur += c;
    }
    if (depth != 0 || cur.empty() || sides->empty()) return false;
    sides->push_back(cur);
    /* 每一侧必须正好是"一个 (?:…) 组" = 开头的 (?: 的闭合括号落在末尾 (中间不先归零) */
    for (std::wstring& s : *sides) {
        if (s.size() < 5 || s.compare(0, 3, L"(?:") != 0 || s.back() != L')') return false;
        int d = 0;
        for (size_t i = 0; i < s.size(); i++) {
            const wchar_t c = s[i];
            if (c == L'\\') { i++; continue; }
            if (c == L'(') d++;
            else if (c == L')' && --d == 0 && i + 1 != s.size()) return false;
        }
        s = s.substr(3, s.size() - 4);
    }
    return true;
}
/* 复合形拼名字用的连接字/壳词 = 拆句器自己认的那族说法里的词 (非/不含 ∈ XjsAiTryNegWordRule 的
   NEGHEAD、开头是/结尾是/全是 ∈ 规则表 key 的方位与整名前缀、或/和 = 并集与多特征的分隔字),
   不另造术语。换措辞只改这几行 */
static const wchar_t XJS_AI_NAME_NEG = L'非';
static const wchar_t* const XJS_AI_NAME_NOT = L"不含";   /* 内层名字以 `有` 开头时用这个 (`不含6位数字`) */
static const wchar_t XJS_AI_NAME_HAVE = L'有';
static const wchar_t XJS_AI_NAME_ALT[] = L"或";
static const wchar_t XJS_AI_NAME_AND[] = L"和";
static const wchar_t* const XJS_AI_NAME_HEAD_IS = L"开头是";
static const wchar_t* const XJS_AI_NAME_TAIL_IS = L"结尾是";
/* 合并字符类的五种包装 (与 XjsAiTextFeatures 并集支 / onlyHead 整名支 / XjsAiMergeForbidden
   的全部输出形状一一对应, 改那边必须改这里): head = 加在成员名单前的壳词, AND = 成员之间的连接字
   取"和"还是"或"按那一支的语义 (包含/开头/结尾 = 任一命中; 全是/不含 = 整族都不许出现) */
static const wchar_t* const XJS_AI_NAME_CLASS_HEAD[] = { L"", XJS_AI_NAME_HEAD_IS, XJS_AI_NAME_TAIL_IS, L"全是", L"不含", NULL };
static const int XJS_AI_NAME_CLASS_AND[] = { 0, 0, 0, 1, 1 };   /* 1 = 和 (整名/取反那一族) */
static const wchar_t* const XJS_AI_CLASS_PRE[] = { L"[", L"^[", L"[", L"^[", L"^[^", NULL };
static const wchar_t* const XJS_AI_CLASS_SUF[] = { L"]", L"]", L"]$", L"]+$", L"]*$", NULL };
/* 成员 = 一条规则的"单个字符类"内容 (XjsAiClassBody 抠出来的那一截) → 说法名。
   并集支把多条规则拼成 `[A1A2…]` 时只留得下字符集, 规则名已经没了 —— 反查这张表把它问回来
   (`[\p{sc:Han}0-9]` → 中文 + 数字)。同一段字符集挂着多条同义 key → 同样取最短那一形 */
static const std::map<std::wstring, std::wstring>& XjsAiClassBodyNames() {
    static const std::map<std::wstring, std::wstring> T = [] {
        std::map<std::wstring, std::wstring> m;
        for (const auto& r : XjsAiNameRules()) {
            std::wstring b;
            if (!XjsAiClassBody(r.re, &b)) continue;
            auto it = m.find(b);
            if (it == m.end() || r.key.size() < it->second.size()) m[b] = r.key;
        }
        return m;
    }();
    return T;
}
/* 认一条"合并字符类"并拆成成员名单。XjsAiClassBody 不收 `[` `]` `{` `^` 与正则元字符单字,
   所以成员里绝不含 `]` → 壳剥完那截里再出现括号 = 不是本表产物, 不命名。
   逐段"最长前缀是成员"吃 (只认表里有的), 吃不完同样回假 —— 不做正则解释, 只是查表切串 */
static bool XjsAiClassPeel(const std::wstring& v, std::vector<std::wstring>* names, int* form) {
    for (int k = 0; XJS_AI_CLASS_PRE[k]; k++) {
        const std::wstring pre = XJS_AI_CLASS_PRE[k], suf = XJS_AI_CLASS_SUF[k];
        if (v.size() <= pre.size() + suf.size()) continue;
        if (v.compare(0, pre.size(), pre) != 0 || v.compare(v.size() - suf.size(), suf.size(), suf) != 0) continue;
        std::wstring body = v.substr(pre.size(), v.size() - pre.size() - suf.size());
        if (body.empty() || body.find(L'[') != std::wstring::npos ||
            body.find(L']') != std::wstring::npos) continue;
        const auto& M = XjsAiClassBodyNames();
        std::vector<std::wstring> nm;
        bool whole = true;
        while (!body.empty()) {
            std::wstring best;
            for (const auto& kv : M) {
                if (kv.first.size() > body.size() || kv.first.size() <= best.size()) continue;
                if (body.compare(0, kv.first.size(), kv.first) == 0) best = kv.first;
            }
            if (best.empty()) { whole = false; break; }
            nm.push_back(M.at(best));
            body.erase(0, best.size());
        }
        if (!whole || nm.empty()) continue;
        *form = k;
        names->swap(nm);
        return true;
    }
    return false;
}
/* 这一串是不是"某个字面量转义后的样子" (= XjsAiLitEsc 的值域)? 是的话解回那个字面量。
   判据两条: 每个 `\` 后面必须站着元字符 (`\d` 这种字符类立刻拒收 —— 反斜杠的读法不唯一
   就不是解转义而是猜正则), 且元字符**只许**以转义形出现 (`(` `[` 裸着出现 = 它是真的组/类)。
   成立时这一串"按正则解释"与"按字面解释"是同一件事 → 字面量自己就是自己的名字。
   与 XjsAiLitEsc 共用同一个元字符集 (改那边必须改这里) */
static bool XjsAiAsLiteral(const std::wstring& v, std::wstring* lit) {
    static const wchar_t META[] = L"\\.^$|?*+()[]{}";
    if (v.empty()) return false;
    std::wstring r;
    for (size_t i = 0; i < v.size(); i++) {
        if (v[i] == L'\\') {
            if (i + 1 >= v.size() || wcschr(META, v[i + 1]) == NULL) return false;
            r += v[++i];
            continue;
        }
        if (wcschr(META, v[i])) return false;
        r += v[i];
    }
    *lit = std::move(r);
    return true;
}
/* 位数那一族的反查 (XjsAiDigitCountRe 生成的 `^[0-9]{n}$` / `{n,}` / `{1,m}` / `{a,b}`):
   表里只钉过 8 与 13 两个长度, 其余长度是参数化现生成的、不在任何表里 → 按**同一构造**的
   固定前后缀 + 纯数字认回来 (只认这一条形状, 不是通用正则解析)。
   表里钉过的那两个由上一层精确命中先走, 所以 `^[0-9]{8}$` 仍显示 `八位数字` */
static bool XjsAiDigitCountName(const std::wstring& v, std::wstring* name) {
    /* 两种包装 = 生成器的两种读法 (整名 `^[0-9]{n}$` / 存在性 `(?:^|[^0-9])[0-9]{n}(?![0-9])`) */
    static const std::wstring PRE[] = { L"^[0-9]{", L"(?:^|[^0-9])[0-9]{" };
    static const std::wstring SUF[] = { L"}$", L"}(?![0-9])" };
    for (int k = 0; k < 2; k++) {
        const std::wstring& PREk = PRE[k];
        const std::wstring& SUFk = SUF[k];
        if (v.size() <= PREk.size() + SUFk.size()) continue;
        if (v.compare(0, PREk.size(), PREk) != 0 ||
            v.compare(v.size() - SUFk.size(), SUFk.size(), SUFk) != 0) continue;
        const std::wstring mid = v.substr(PREk.size(), v.size() - PREk.size() - SUFk.size());
        size_t i = 0;
        long long lo = 0, hi = -1;
        auto take = [&](long long* n) {
            long long x = 0;
            size_t c = 0;
            while (c < 5 && i + c < mid.size() && mid[i + c] >= L'0' && mid[i + c] <= L'9') { x = x * 10 + (mid[i + c] - L'0'); c++; }
            if (c == 0 || x > 9999) return false;
            i += c; *n = x; return true;
        };
        if (!take(&lo)) continue;
        bool comma = false;
        if (i < mid.size()) {
            if (mid[i] != L',') continue;
            comma = true; i++;
            if (i < mid.size() && !take(&hi)) continue;
        }
        if (i != mid.size() || lo < 1 || (hi >= 0 && hi < lo)) continue;
        const std::wstring a = std::to_wstring(lo), b = std::to_wstring(hi);
        std::wstring n;
        if (!comma) n = a + L"位数字";
        else if (hi < 0) n = L"至少" + a + L"位数字";
        else if (lo == 1) n = L"最多" + b + L"位数字";
        else n = a + L"到" + b + L"位数字";
        /* 存在性那一形与整名同词不同义, 名字上把"有"说出来 */
        if (k == 1 && n.compare(0, wcslen(L"至少"), L"至少") != 0) n = std::wstring(L"有") + n;
        *name = std::move(n);
        return true;
    }
    return false;
}
/* 一条"按正则解释"的胶囊值 → 短显示名。层序按"用户自己教的名字优先"排:
   ① 触发词典条目名 (XjsAiDictNameOf) ② 内置口语外形说法名 (含参数化的 `6位数字` 一族)
   ③ 字面量 = 它自己 (`C\+\+源码` →
   `C++源码`, 判据见 XjsAiAsLiteral) ④ 方位 + 字面量 (`^报告` → 开头是报告) ⑤ 取反包装 `非X`
   与并集 `(?:A)|(?:B)` → `A或B` ⑥ 合并字符类 `[A1A2…]` 一族 → `中文或数字`
   (`开头是/结尾是/全是/不含` 四种壳按包装形状现推)。
   ②~⑥ 只服务 文件名/文件内容 两档。每一层拆出来的内侧/每一侧再走同一个入口,
   **任一处认不出就整颗不命名** (半截人话半截正则比全原样更看不懂)。
   atomic = 这一颗整体恰好是**一个**名字 (①②③): 取反只给原子形加 `非`、并集只收原子侧 ——
   `非` + `日期或版本号` 说不清极性管到哪一侧、`开头是报告` 拼进并集会读成两截。
   depth 夹 3 层 (取反套并集套字面量 = 实际最深 3 层), 防手写正则里的自相似 */
static bool XjsAiRegexName(int dim, const std::wstring& value, std::wstring* name,
                           const std::vector<XjsNlAiDictItem>* dict, int depth, bool* atomic) {
    if (value.empty()) return false;
    if (XjsAiDictNameOf(dim, value, name, dict)) { *atomic = true; return true; }
    if (dim != XQD_NAME && dim != XQD_CONTENT) return false;
    if (XjsAiShapeNameOf(dim, value, name)) { *atomic = true; return true; }
    if (XjsAiDigitCountName(value, name)) { *atomic = true; return true; }
    if (XjsAiEpisodeName(value, name)) { *atomic = true; return true; }
    if (depth >= 3) return false;
    std::wstring lit;
    if (XjsAiAsLiteral(value, &lit)) { *name = std::move(lit); *atomic = true; return true; }
    /* 方位 + 字面量 (XjsAiAnchorLiteralRe 的两种输出): 只认"整串就是 一个锚 + 一串字面量" */
    if (value[0] == L'^' && XjsAiAsLiteral(value.substr(1), &lit)) {
        *name = std::wstring(XJS_AI_NAME_HEAD_IS) + lit;
        *atomic = false;
        return true;
    }
    if (value.back() == L'$' && XjsAiAsLiteral(value.substr(0, value.size() - 1), &lit)) {
        *name = std::wstring(XJS_AI_NAME_TAIL_IS) + lit;
        *atomic = false;
        return true;
    }
    for (int form = 1; form <= 2; form++) {           /* 取反包装: 两种形逐一试 */
        std::wstring inner;
        if (!XjsAiNegatePeel(value, form, &inner)) continue;
        bool inAtomic = false;
        std::wstring nm;
        if (!XjsAiRegexName(dim, inner, &nm, dict, depth + 1, &inAtomic)) continue;
        if (!inAtomic) continue;                      /* 说不清极性落在哪一侧 → 不命名 */
        /* `非` + `有6位数字` 读着别扭 —— 内层名字自己带了"有", 合成 `不含6位数字` */
        *name = (!nm.empty() && nm[0] == XJS_AI_NAME_HAVE)
              ? std::wstring(XJS_AI_NAME_NOT) + nm.substr(1)
              : std::wstring(1, XJS_AI_NAME_NEG) + nm;
        *atomic = false;
        return true;
    }
    std::vector<std::wstring> sides;
    if (XjsAiAltPeel(value, &sides)) {
        std::wstring nm;
        for (const std::wstring& s : sides) {
            bool sideAtomic = false;
            std::wstring one;
            if (!XjsAiRegexName(dim, s, &one, dict, depth + 1, &sideAtomic) || !sideAtomic) return false;
            if (!nm.empty()) nm += XJS_AI_NAME_ALT;
            nm += one;
        }
        *name = std::move(nm);
        *atomic = false;
        return true;
    }
    std::vector<std::wstring> members;
    int clsForm = 0;
    if (XjsAiClassPeel(value, &members, &clsForm)) {
        const wchar_t* const conj = XJS_AI_NAME_CLASS_AND[clsForm] ? XJS_AI_NAME_AND : XJS_AI_NAME_ALT;
        std::wstring nm = XJS_AI_NAME_CLASS_HEAD[clsForm];
        for (size_t i = 0; i < members.size(); i++) {
            if (i) nm += conj;
            nm += members[i];
        }
        *name = std::move(nm);
        *atomic = false;
        return true;
    }
    return false;
}
bool XjsNlAiRegexNameOf(int dim, const std::wstring& value, std::wstring* name,
                        const std::vector<XjsNlAiDictItem>* dict) {
    if (name) name->clear();
    bool atomic = false;
    std::wstring nm;
    if (!XjsAiRegexName(dim, value, &nm, dict, 0, &atomic) || nm.empty()) return false;
    if (name) *name = std::move(nm);
    return true;
}
/* 类名尾词 (剥到尾上这几个字的串就是"同一个类名")。这张表也回答"这一颗扩展名
   条件其实只是个类名" (`视频录制` + `软件`)，见 XjsAiDictApply 的拼回匹配 */
static const wchar_t* const XJS_AI_CLASS_TAIL[] = { L"软件", L"工具", L"程序", L"应用", L"客户端", NULL };
static bool XjsAiIsClassWord(const std::wstring& s) {
    for (const wchar_t* const* p = XJS_AI_CLASS_TAIL; *p; p++)
        if (_wcsicmp(s.c_str(), *p) == 0) return true;
    return false;
}
/* 尾上是不是挂着一个类名 (内置五类 + 本条自己的 `类别词`)，是则给出它的长度。
   **留一个字**: 整串就是一个类名 (`软件`) 不算"挂着类名"，否则它自己会被剥成空壳 */
static bool XjsAiTailClassLen(const std::wstring& t, const std::vector<std::wstring>* extra, size_t* len) {
    for (const wchar_t* const* p = XJS_AI_CLASS_TAIL; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() > n && _wcsicmp(t.c_str() + t.size() - n, *p) == 0) { *len = n; return true; }
    }
    if (extra) for (const auto& w : *extra) {
        if (w.empty() || t.size() <= w.size()) continue;
        if (_wcsicmp(t.c_str() + t.size() - w.size(), w.c_str()) == 0) { *len = w.size(); return true; }
    }
    return false;
}
/* 剥掉串尾的类名词与紧随的 `的` / `用` / `那个` (`录屏的那个软件` → `录屏`)，回真 = 真剥到过。
   `hit` 之前一个字节都不动 —— 尾上不挂类名的串 (`简历` / `下载目录`) 原样留着。 */
static bool XjsAiStripClassTail(const std::wstring& s, const std::vector<std::wstring>* extra, std::wstring* out) {
    static const wchar_t* const LINK[] = { L"那个", L"的", L"用", NULL };
    std::wstring t = s;
    bool hit = false;
    for (;;) {                                          /* 每轮至少吃掉一个字，不会空转 */
        size_t n = 0;
        if (XjsAiTailClassLen(t, extra, &n)) { t.resize(t.size() - n); hit = true; continue; }
        if (!hit) break;                                /* 连接字只在剥到类名词之后才吃 */
        bool cut = false;
        for (const wchar_t* const* p = LINK; *p; p++) {
            const size_t m = wcslen(*p);
            if (t.size() > m && _wcsicmp(t.c_str() + t.size() - m, *p) == 0) {
                t.resize(t.size() - m);
                cut = true;
                break;
            }
        }
        if (!cut) break;
    }
    *out = t;
    return hit;
}
/* 触发词通配匹配 (* = 任意一串, ? = 任意一个字, 其余逐字比, ASCII 大小写不拘 —— 中文原样):
   迭代版经典回溯, 子句与触发词都是短串, 不必上 memo */
static wchar_t XjsAiLowWch(wchar_t c) {
    return (c >= L'A' && c <= L'Z') ? wchar_t(c - L'A' + L'a') : c;
}
static bool XjsAiWildEq(const wchar_t* s, size_t sn, const wchar_t* p, size_t pn) {
    size_t si = 0, pi = 0, starS = std::wstring::npos, starP = 0;
    while (si < sn) {
        if (pi < pn && p[pi] == L'*') { starS = si; starP = pi++; }
        else if (pi < pn && (p[pi] == L'?' || XjsAiLowWch(s[si]) == XjsAiLowWch(p[pi]))) { ++si; ++pi; }
        else if (starS != std::wstring::npos) { si = ++starS; pi = starP + 1; }
        else return false;
    }
    while (pi < pn && p[pi] == L'*') ++pi;
    return pi == pn;
}
/* 触发词里的字面数 (通配符不算): 多个类都能认领时, 字面更长的算想得更具体 */
static size_t XjsAiWildLit(const std::wstring& t) {
    size_t n = 0;
    for (const wchar_t c : t) if (c != L'*' && c != L'?') n++;
    return n;
}
/* 词典里的"同一个词": ① 原样通配比 (`录屏工具` vs `录屏软件` 不比) ② **句子那侧多挂了类名**时
   剥掉类名尾再比 —— 教 `录屏软件` 认 `录屏用的工具`/`屏幕录制应用软件`, 教 `简历`(类别词
   文件/资料) 认 `简历文件`/`我的简历资料`。
   **只放这一向**: 反向 (教 `录屏软件`、说 `文件名包含录制`) 会把 `录制` 换成那几个 exe 名 ——
   名字里含"录制"的不一定是录屏软件, 那是猜 (2026-10-30 单测实锤 `文件名包含录制` 曾被换掉)。
   剥完任何一边成空壳就不比 (免得 `*软件` 通吃); 尾上不挂类名的串 (`简历`/`下载目录`) 走 ①。
   2026-10-30 用户实锤: 目录里教的是 `个人简历`/`简历表`, 说的是 `我的简历在哪里` —— 收尾那一形
   永远配不上就整句红字; 类名等价 + 这一向剥离让"教一次"覆盖整族说法 */
bool XjsAiDictWordEq(const std::wstring& cand, const std::wstring& trig,
                            const std::vector<std::wstring>* extra) {
    if (XjsAiWildEq(cand.c_str(), cand.size(), trig.c_str(), trig.size())) return true;
    std::wstring ca, tg;
    if (!XjsAiStripClassTail(cand, extra, &ca)) return false;   /* 句子没多挂类名 = 只走 ① */
    XjsAiStripClassTail(trig, extra, &tg);
    if (ca.empty() || tg.empty()) return false;
    return XjsAiWildEq(ca.c_str(), ca.size(), tg.c_str(), tg.size());
}
/* ①: [mark, 尾) 里值能被触发词(通配)完整匹配的 NAME 正则条件 → 原地换成词典条件。
   **只认同档的替换**：`文件名包含下载目录` 那句用户已经明说"比的是文件名"，词典那条写的是
   @路径: —— 换过去等于偷偷改了"比哪一列"，不做 (路径概念由 ② 整段认领或用户自己写 @路径: 决定)。
   **名称那颗 + 紧跟的类名扩展名那颗要拼回去比**：`电脑上的视频录制软件` 链路把它拆成
   NAME[视频录制] + EXT[软件] 两颗，教过的词却是 `*录制软件` 那一整串 —— 各比各的谁都不命中，
   用户教的词就被"可执行文件"这个类型词顶掉了 (2026-10-30 实锤)。拼回去只多比一次，
   命中了换名称那颗、类型词那颗留着 (词典给的本来就是 exe 名，两者 AND 不放宽结果) */
void XjsAiDictApply(std::vector<XjsNlAiCond>* out, size_t mark,
                           const std::vector<XjsNlAiDictItem>* dict) {
    if (!dict || mark >= out->size()) return;
    for (size_t i = mark; i < out->size(); i++) {
        XjsNlAiCond& c = (*out)[i];
        if (c.dim != XQD_NAME || c.pin != XMODE_REGEX) continue;
        std::wstring key = c.value;
        if (i + 1 < out->size() && (*out)[i + 1].dim == XQD_EXT &&
            XjsAiIsClassWord((*out)[i + 1].value)) key += (*out)[i + 1].value;
        for (const auto& it : *dict) {
            if (it.dim != XQD_NAME) continue;
            bool hit = false;
            for (const auto& t : it.triggers) {
                if (t.empty()) continue;
                if (XjsAiDictWordEq(key, t, &it.classTails)) { hit = true; break; }
            }
            if (hit && XjsAiDictCondOf(it, &c)) break;
        }
    }
}
/* ②: 整段读不懂的子句, **以触发词收尾**才认 (`电脑上的录像软件` ✓; `找一下我录制的视频`
   的 `录制` 是动词、长在句腰, 不认 —— 2026-10-30 误触发实锤后从"子串命中"收紧成"收尾")。
   触发词支持通配 (* 任意一串 / ? 任意一个字): `*录制软件` 认领 `电脑上的视频录制软件`
   这类 X+录制软件 复合词, 句腰动词照旧不认 —— 泛化由配词典的人给, 不在这里猜。
   收尾比较过 `XjsAiDictWordEq` (类名尾等价, 见那一段) 并另试一次"剥掉句尾客套"的形
   (`把录屏工具找出来` / `录屏软件在哪里` / `我的简历放哪了`)。
   **句子的排除写法由句子决定, 认领跟着翻** (`排除录屏工具` = 前瞻反形, 不是"找它") ——
   见 XjsAiStripExclude; 反形只有名称档表达得了, @路径: 那条不猜、照实红字。
   多个类都能认领时取**字面更长的** (通配符不算字面), 同长 = 先装的类。
   认领不是无脑吞整段: 触发词收尾之前的前缀按 XjsAiDictPrefix 处置 —— 链路读得出的
   **纯时间**剥出来、词典教过的段递归认领各自成颗; 词典没教的照旧整段认领,
   通配复合词的 X 段本来就归 `X+录制软件` 这一整串 */
bool XjsAiDictClaimIn(const std::wstring& cand, const std::vector<XjsNlAiDictItem>* dict,
                             const XjsNlAiDictItem** best) {
    size_t bestLit = 0;
    for (const auto& it : *dict) {
        for (const auto& t : it.triggers) {
            if (t.empty() || t.size() > cand.size() + 4) continue;   /* +4 = 留出要被剥掉的类名尾 */
            bool hit = false;
            for (size_t k = 0; k <= cand.size(); k++) {          /* 模式能匹配 cand 的某个后缀 = 以它收尾 */
                if (XjsAiDictWordEq(cand.substr(k), t, &it.classTails)) { hit = true; break; }
            }
            if (!hit) continue;
            const size_t lit = XjsAiWildLit(t);
            if (!*best || lit > bestLit) {
                *best = &it;
                bestLit = lit;
            }
        }
    }
    return *best != NULL;
}
/* 这一截能不能被词典认领 (原句与"剥掉句尾客套"的形各试一次，后者只在前者收不了尾时才用)。
   *claimed = 认领命中的那一形 (原句或剥完客套的) —— 时间前缀要从同一形里切出来 */
static const XjsNlAiDictItem* XjsAiDictClaimAny(const std::wstring& s,
                                                const std::vector<XjsNlAiDictItem>* dict,
                                                std::wstring* claimed) {
    const XjsNlAiDictItem* best = NULL;
    if (XjsAiDictClaimIn(s, dict, &best)) { *claimed = s; return best; }
    const std::wstring imp = XjsAiNormTailImp(s);
    XjsAiDictClaimIn(imp, dict, &best);
    if (best) *claimed = imp;
    return best;
}
/* 认领这一道的"这句是排除式"剥离 (2026-10-30 用户实锤: `排除电脑上的录制工具` 被当正面条件认领,
   意思整个反了)。整段读不懂才走到认领，各档自己的排除分支 (EXT 的 `除了pdf`、PATH 的 `除了C盘`)
   都轮不到，所以排除写法必须由认领自己认：句首一个、句尾一个，各剥一处翻一次
   (两处 = 双重否定，塌回肯定 —— 与属性档 `没有离线的都不要` 同一条口径)。
   前缀判据复用取反闸那份 (XjsAiNegHeadAt，含 `隐藏的X` 里 隐藏 是属性不是动词那条闸)，
   尾置复用尾置排除那份 (XjsAiTailExcludeLen)；只补各档排除表里的 `除了/除/不在/没有/不是/非/不`。
   回翻转次数，*body 被剥成"要什么"那一截 (剥空 = 不动)。 */
static int XjsAiStripExclude(std::wstring* body) {
    static const wchar_t* const EXTRA[] = {
        L"除了", L"不在", L"没有", L"不是", L"除", L"非", L"不", NULL };
    std::wstring t = XjsNlTrim(*body);
    int flips = 0;
    for (;;) {
        bool cut = false;
        size_t hl = 0;
        XjsAiNegHeadAt(t, &hl);                                   /* 取反闸那张表 */
        for (const wchar_t* const* p = EXTRA; *p; p++) {          /* 各档排除表里、那张表没有的 */
            const size_t n = wcslen(*p);
            if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0 && n > hl) { hl = n; break; }
        }
        if (hl > 0) {
            const std::wstring rest = XjsNlTrim(t.substr(hl));
            if (!rest.empty()) { t = rest; ++flips; cut = true; }
        }
        const size_t tl = XjsAiTailExcludeLen(t);
        if (tl > 0) {
            const std::wstring rest = XjsNlTrim(t.substr(0, t.size() - tl));
            if (!rest.empty()) { t = rest; ++flips; cut = true; }
        }
        if (!cut) break;
    }
    *body = t;
    return flips;
}
/* ② 认领串里、触发词收尾之前的前缀怎么处置。整段认领会把前缀一起吞进词典条件 ——
   2026-10-30 两轮实锤: `我昨天微信收到的文件` 吞掉 昨天 (第二十九轮); `昨天微信收到的简历`
   的前缀是 时间+词典短语 的复合, 纯时间闸剥不动, 昨天 和 微信收到的 一起被吞 (第三十轮)。
   处置按**从右往左**的收尾起点逐形试 (通配触发词可能在好几个起点收尾, 先试剥得最少的):
   ① 前缀剥掉尾巴的 `的` 后交给链路重走 (cx.Next() 抬一层, 与尾段时间档同形) —— 解析出
      **纯时间**条件才收。只松时间一向: 链路读出来的 类型/路径 前缀不剥 (通配复合词的
      X 段本来就归 `X+录制软件` 整串, 剥出去 AND 出来恒空; `电脑上的下载目录` 的整段
      认领口径也不许翻案);
   ② 链路读不通 = 前缀**原样**走一遍 ②认领 (递归; 原样是因为教的触发词自己可以带 `的`,
      像 `微信收到的` 那一条) —— 词典教过的几段各自代表自己: `昨天微信收到的简历` =
      时间 + 微信路径 + 名字 三颗各归各位。
   ③ 两条都不通 = 回 0, 照旧整段认领 (前缀陪葬) —— 这是②的既有口径: 词典没教的那截
      系统本来就不认识, 想让它也被代表就把它教进词典 (曾试过"前缀站着时间字样就宁红
      不吞", 时间字表是字符级超集, `有`/`上` 这类普通字全在表里, `有微信收到的文件吗`
      被推成红字、`我电脑上有录屏工具吗` 的探针跟着翻假 —— 撤了)。
   回 0 = 整段认领 (前缀陪葬) / 1 = *pre 是前缀条件, 放词典条件前面。 */
static int XjsAiDictPrefix(const std::wstring& claimed, const XjsNlAiDictItem& it,
                           const std::vector<XjsNlAiDictItem>* dict, const XjsAiCtx& cx,
                           std::vector<XjsNlAiCond>* pre) {
    for (size_t k = claimed.size(); k-- > 1; ) {          /* k=0 = 前缀是空的, 没得剥 */
        bool hit = false;
        for (const auto& t : it.triggers)
            if (!t.empty() && XjsAiDictWordEq(claimed.substr(k), t, &it.classTails)) { hit = true; break; }
        if (!hit) continue;
        const std::wstring raw = XjsNlTrim(claimed.substr(0, k));
        std::wstring p = raw;
        while (!p.empty() && p.back() == L'的') { p.pop_back(); p = XjsNlTrim(p); }
        if (p.empty()) continue;
        std::vector<XjsNlAiCond> pc;
        if (XjsAiParseClause(p, &pc, cx.Next()) && !pc.empty()) {
            bool allTime = true;
            for (const auto& e : pc)
                if (e.dim != XQD_CTIME && e.dim != XQD_MTIME && e.dim != XQD_ATIME) { allTime = false; break; }
            if (allTime) { *pre = std::move(pc); return 1; }
            continue;                                     /* 链路读出来的是别的维度 = 这一形不剥, 试更长的收尾 */
        }
        std::vector<XjsNlAiCond> dc;
        if (XjsAiTryDictClause(raw, &dc, dict, cx) && !dc.empty()) { *pre = std::move(dc); return 1; }
        return 0;                                         /* 这一形前缀陪葬 = 既有整段认领口径 */
    }
    return 0;
}
/* 定语壳形 (2026-10-31 实锤: `昨天微信收到的图片` 整句红 —— 图片 是内置类名词, 不在触发词
   表里, "以触发词收尾"的后缀认领够不着; 链路又被 微信收到的 卡住)。教过的 `…的` 短形
   (相对克莱形状) 允许站在句中: [左截][触发词][右截] 三段各自解析得通才认 ——
   `微信收到的图片` = 微信路径 + 图片扩展名, `昨天微信收到的图片` = 时间 + 微信路径 + 扩展名。
   三道闸: ① 触发词必须以 `的` 收尾且不带通配 (名词形不参与 —— `简历模板` 的 简历 是主体
   不是定语, 照旧红字, "收尾口径"不翻案; 通配的匹配长度不定, 切点不稳); ② 左截空 = 句首
   定语壳, 非空时链路读不通再走一遍认领递归 (时间在更前面那句); ③ 右截必须解析出条件
   (链路优先, 读不通再认领递归 —— 右截是句子主体, 认不出就不认)。左截链路读出来的
   维度不挑 (时间/路径都行 —— 它是修饰语境, 与前缀处置的"纯时间"闸不同轴)。 */
static const XjsNlAiDictItem* XjsAiDictMiddleForm(const std::wstring& claimed,
                                                  const std::vector<XjsNlAiDictItem>* dict,
                                                  const XjsAiCtx& cx,
                                                  std::vector<XjsNlAiCond>* pre, XjsNlAiCond* mid,
                                                  std::vector<XjsNlAiCond>* post) {
    if (!dict) return NULL;
    for (const auto& it : *dict) {
        for (const auto& t : it.triggers) {
            if (t.size() < 2) continue;
            const bool trigEndsDe = (t.back() == L'的');
            /* 原有 `…的` 定语壳；`微信文件里今年的图片` 这一类是**路径触发词 + 方位壳**，
               只在条目本身就是路径档时接（名字档的 `简历里的内容` 不是“简历路径”） */
            if (!trigEndsDe && it.dim != XQD_PATH) continue;
            if (t.find(L'*') != std::wstring::npos || t.find(L'?') != std::wstring::npos) continue;
            for (size_t k = 0; k + t.size() < claimed.size(); k++) {   /* 右截非空, 后缀形归消费点①那一步 */
                if (_wcsnicmp(claimed.c_str() + k, t.c_str(), t.size()) != 0) continue;
                std::wstring rt;
                if (trigEndsDe) {
                    rt = XjsNlTrim(claimed.substr(k + t.size()));
                } else {
                    size_t after = k + t.size();
                    const size_t sh = XjsNlLocShellAt(claimed.c_str(), claimed.size(), after, true, false);
                    if (sh > 0) after += sh;
                    if (after < claimed.size() && claimed[after] == L'的') after++;
                    if (after >= claimed.size()) continue;
                    rt = XjsNlTrim(claimed.substr(after));
                }
                std::vector<XjsNlAiCond> l, r;
                if (k > 0) {
                    const std::wstring lf = XjsNlTrim(claimed.substr(0, k));
                    if (!XjsAiParseClause(lf, &l, cx.Next()) || l.empty()) {
                        /* 纯祈使壳/主语壳 (`找一下`/`帮我把`): StripLeadPhrase 有"剥完必须
                           还有剩"的闸, 拿哨兵垫底试剥 —— 剥完只剩哨兵 = 左截没话, 不算失败
                           (XJS_NL_LEAD/主语表是 xjs_nl.cpp 的私有表, 不为这一判据开导出口;
                           哨兵用控制字, 表里的词撞不上它) */
                        const std::wstring lead = XjsNlTrim(XjsNlStripLeadPhrase(lf + L'\x01'));
                        if (lead != L"\x01" &&
                            (!XjsAiTryDictClause(lf, &l, dict, cx) || l.empty())) continue;
                    }
                }
                bool rOk = false;
                if (XjsAiParseClause(rt, &r, cx.Next()) && !r.empty()) {
                    bool allName = true;                    /* 全是名字字面量 = 链路不认识这个词 */
                    for (const auto& e : r)
                        if (e.dim != XQD_NAME) { allName = false; break; }
                    rOk = !allName;
                }
                if (!rOk && XjsAiTryDictClause(rt, &r, dict, cx) && !r.empty()) rOk = true;
                if (!rOk) continue;
                if (!XjsAiDictCondOf(it, mid)) continue;
                *pre = std::move(l);
                *post = std::move(r);
                return &it;
            }
        }
    }
    return NULL;
}
/* 词典教的触发词挂了**教外的尾巴** (`简历模板`: 简历 是教的词, 模板 不在类名尾表):
   触发词收不了尾 = 词典认不下, 字面量读法等于替用户猜一个相近分类 —— 红字 (2026-11-11
   chkDictFail 口径)。只认"剥壳后整句 = 触发词 + 短尾(无 的/连接词)"这一形:
   带时间/其他条件的句子 (`昨天写的简历模板`) 归各档自己管, 不在这里拦。 */
bool XjsAiDictHeadPoison(const std::wstring& s0, const std::vector<XjsNlAiDictItem>* dict) {
    if (!dict || dict->empty()) return false;
    std::wstring s = XjsNlTrim(XjsNlStripTailPleasure(XjsNlTrim(s0)));
    {
        const std::wstring imp = XjsAiNormTailImp(s);   /* 疑问尾 (`简历哪去了` → `简历`): 剥完再看 */
        if (!imp.empty() && imp != s && imp.size() >= 2) s = imp;
    }
    if (s.size() < 3 || s.size() > 12) return false;
    for (const auto& it : *dict) {
        if (it.dim != XQD_NAME) continue;
        for (const auto& t : it.triggers) {
            if (t.size() < 2 || t.find(L'*') != std::wstring::npos || t.find(L'?') != std::wstring::npos)
                continue;
            if (s.size() <= t.size() || _wcsnicmp(s.c_str(), t.c_str(), t.size()) != 0) continue;
            if (s[t.size()] == L'的') continue;                     /* `简历的文件` = 类名尾形状 */
            if (XjsAiDictWordEq(s, t, &it.classTails)) continue;    /* 类名尾认得出 = 该认领, 不毒 */
            const std::wstring rest = s.substr(t.size());
            if (rest.find_first_of(L"的，,、；;是") != std::wstring::npos) continue;
            return true;
        }
    }
    return false;
}
/* 整句恰好是用户教的触发词 (`录像软件` / `简历`) 或 `触发词.扩展名` (`简历.docx`) 的**早认领**。
   只服务 @文件名 那一类的词典条目 —— @路径: 那一类的整段认领带前缀处置 (纯时间才剥),
   仍走"整句读不懂"那一道, 而且 `下载目录 大于100M` 的系统文件夹读法有断言钉着。
   为什么必须提前: 认领原本只在整句读不懂后兜底, 而 `录像软件` 会被扩展名档的
   "录像+软件"分组短语"成功地"读成 搜视频文件 (假条件), 轮不到词典 (2026-11-03 审计)。
   带排除头 (排除/不要…) 的照旧走 ② 那一道 —— 那里才有正/反极性的剥离 */
bool XjsAiDictEarlyClaim(const std::wstring& s0, const std::vector<XjsNlAiDictItem>* dict,
                                std::vector<XjsNlAiCond>* out) {
    if (!dict || dict->empty()) return false;
    if (XjsAiStartsWithNegHead(s0) || XjsAiTailExcludeLen(s0) > 0) return false;
    /* 句尾疑问壳先剥 (`简历在哪个文件夹` → `简历`): 早认领跑在链路入口**之前**,
       Ex 那层的同名剥离帮不到它 —— 不剥的话词典教的整词永远轮不到 (2026-11-11 探针) */
    std::wstring s = s0;
    if (XjsAiStripTailAsk(&s)) {
        if (s.empty()) return false;
        s = XjsNlTrim(s);
    }
    for (const auto& it : *dict) {
        if (it.dim != XQD_NAME) continue;
        for (const auto& t : it.triggers) {
            if (t.empty()) continue;
            /* 通配触发词 (`*录制软件`) 不进早认领: 它按设计匹配"任何以它收尾的复合词",
               前缀归 ② 的处置逻辑管 —— 在这里整句匹配会把 `上周的视频录制软件` 的
               时间前缀一起吞掉 (2026-11-03 实锤)。早认领只收**字面整词** */
            if (t.find(L'*') != std::wstring::npos || t.find(L'?') != std::wstring::npos) continue;
            if (!XjsAiDictWordEq(s, t, &it.classTails)) continue;
            XjsNlAiCond c;
            if (!XjsAiDictCondOf(it, &c)) return false;
            XjsAiPush(out, c);
            return true;
        }
    }
    /* `简历.docx` 连写: 点后面是一截认得出的扩展名、点前面恰好是触发词 */
    const size_t dot = s.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0 || dot + 1 >= s.size()) return false;
    const std::wstring ext = s.substr(dot + 1), head = s.substr(0, dot);
    if (XjsNlExtSql("Ext", ext).empty()) return false;
    for (const auto& it : *dict) {
        if (it.dim != XQD_NAME) continue;
        for (const auto& t : it.triggers) {
            if (t.empty()) continue;
            if (t.find(L'*') != std::wstring::npos || t.find(L'?') != std::wstring::npos) continue;
            if (!XjsAiDictWordEq(head, t, &it.classTails)) continue;
            XjsNlAiCond c, e;
            if (!XjsAiDictCondOf(it, &c)) return false;
            e.dim = XQD_EXT;
            e.value = ext;
            e.pin = -1;
            XjsAiPush(out, c);
            XjsAiPush(out, e);
            return true;
        }
    }
    return false;
}
bool XjsAiTryDictClause(const std::wstring& s, std::vector<XjsNlAiCond>* out,
                               const std::vector<XjsNlAiDictItem>* dict, const XjsAiCtx& cx) {
    if (!dict || dict->empty()) return false;
    /* 先按"剥掉排除词"的那截认，认到了才谈排除；剥完认不出 (那句教的词本来就写着 `排除故障工具`
       这种形状) 退回原句按正面认 —— 不许把用户教过的词的头当成命令 */
    std::wstring body = s;
    const int flips = XjsAiStripExclude(&body);
    std::wstring claimed;
    const XjsNlAiDictItem* best = NULL;
    bool exclude = false;
    XjsNlAiCond c;
    std::vector<XjsNlAiCond> pre, post;
    /* 定语壳形**先于**后缀认领 (2026-10-31 实锤: `昨天微信收到的文件` 该落 `扩展名:文件`
       那颗 IsDir=0, 长形后缀认领却把 文件 一起吞进路径条件): 教过的 `…的` 短形站在句中
       且右截解析得出**真维度**条件才认 —— 右截全是名字字面量 = 链路不认识那个词,
       让位给教过的长形 (`微信收到的安装包` 若照长形教了专用正则, 不被 名字含安装包 抢走) */
    if (flips > 0) {
        best = XjsAiDictMiddleForm(body, dict, cx, &pre, &c, &post);
        if (best) exclude = (flips % 2) != 0;
    }
    if (!best) best = XjsAiDictMiddleForm(s, dict, cx, &pre, &c, &post);
    if (!best) {
        if (flips > 0) {
            best = XjsAiDictClaimAny(body, dict, &claimed);
            if (best) exclude = (flips % 2) != 0;
        }
        if (!best) best = XjsAiDictClaimAny(s, dict, &claimed);
        if (!best) return false;
        if (!XjsAiDictCondOf(*best, &c)) return false;
        /* 前缀处置 (2026-10-30 两轮实锤: 整段认领把 `昨天`/`微信收到的` 一起吞进词典条件):
           时间与词典教过的段剥出来放在词典条件前面; 拼不出的前缀照旧整段认领 (② 既有口径) */
        XjsAiDictPrefix(claimed, *best, dict, cx, &pre);
    }
    if (exclude) {
        /* 排除式只有"名字不匹配这条正则"这一形表达得了 (前瞻反形，与 `文件名不是数字` 同一口径);
           @路径: 那颗没有反形 —— 与取反闸一样不猜，整句照实红字 */
        if (c.dim != XQD_NAME) return false;
        c.value = XjsAiNegateRe(c.value);
    }
    for (const auto& e : pre) XjsAiPush(out, e);
    XjsAiPush(out, c);
    for (const auto& e : post) XjsAiPush(out, e);
    return true;
}

