/*
 * ev_translate.cpp — 该协议 查询语法 → 迅捷搜 alltable SQL
 *
 * 为什么要有这一层: 第三方文件管理器 那类第三方程序发来的是 该协议的搜索语法
 * (`*.txt`、`path:"<目录>" report`、`ext:jpg;png | ext:gif`、`size:>10mb`、
 * `!folder:`、`dm:>2026-01-01` …), 而本程序索引只认自己的查询语言。服务要"无缝",
 * 就得把对方的话翻成自己能执行的一句话, 而不是把对方的话原样塞给引擎。
 *
 * 口径 (写死在代码里, 别靠记忆猜):
 *   1. 翻译目标 = 引擎的 SQL 模式 (`SELECT * FROM alltable WHERE ...`)。表结构与
 *      运算符只使用引擎自带《SQL 文件搜索指南》列出的那些: FName / Path / ParentPath /
 *      Ext / Size / ModTime / CreateTime / AccessTime / IsDir / FAttr / FileType /
 *      RootDir / FileContent, LIKE / ILIKE / ~ / ~*, 尺寸简写 '10M', 日期串与
 *      CURRENT_DATE / DATE_TRUNC。
 *   2. 读不懂的函数/值 = 记进 skipped 后**跳过**, 不用近义词硬凑一个条件
 *      (与宿主"读不懂就红字, 绝不替用户做选择"同一条原则)。宁可少一个条件,
 *      也不要把用户的搜索悄悄改成别的语义。
 *   3. LIKE 模式里所有 `\` 写双 `\\`; 字面 `%`/`_` 转义; 单引号翻倍。
 *   4. 协议默认不区分大小写 → ILIKE / ~*; `case:` 或 IPC MATCHCASE → LIKE / ~。
 *   5. 空格 = AND, `|` = OR (AND 优先), `!` = NOT, `(...)` / `<...>` 分组。
 *      `<` `>` 只在词首生效 (词中的 < > 是字面字符, `size:>10mb` 不受影响);
 *      没有未闭合 `<` 时词首的 `>` 仍是字面字符, 散落的 `>` 不把整条查询打成语法错。
 */
#include "ev_common.h"

#include <cctype>
#include <algorithm>

namespace {

enum TokKind { TK_WORD, TK_SEP, TK_OR, TK_NOT, TK_LP, TK_RP };

struct Token {
    TokKind      kind = TK_WORD;
    std::wstring text;
    bool         quoted = false;   /* 引号内 = 字面词, * / ? 不作通配符 */
    bool         valueQuoted = false;
    std::vector<unsigned char> quotes;
};

struct State {
    bool matchCase  = false;
    bool matchPath  = false;
    bool regexMode  = false;
    bool wholeWord  = false;   /* EVERYTHING_IPC_MATCHWHOLEWORD */
    bool prefix     = false;   /* 1.5 MATCHPREFIX  (顺手支持, 1.4 不会带) */
    bool suffix     = false;   /* 1.5 MATCHSUFFIX */
    EvFields fields;           /* 没注册的列不能进 SQL */
    std::vector<std::wstring> terms;     /* 高亮要用的字面片段 */
    std::vector<std::wstring> skipped;
    bool trivial = false;      /* 翻出了恒真名称条件 (裸 `*`) —— 与"一个条件都没翻出来"区分开 */
    /* ---- 原生匹配段 (文本条件不走 SQL, 见 ev_common.h 的 EvNativeStage) ---- */
    std::vector<EvNativeStage> native;
    bool nativeOk = true;      /* 整条查询能不能用原生段: 带 `|` 就不能 (链是逐段 AND) */
    int  sqlOnly  = 0;         /* >0 = 这一支必须留在 SQL: 取反的 operand、child: 的子查询
                                  (它们描述的行 ≠ 链上已经收窄的那批行) */
};

/* ==================== 预筛片段代数 (保超集) ====================
   一个条件集 S 的含义: **凡命中这个节点的行, 文件名里一定含 S 里的某一段**。
   S 空 = 说不出这样的段 (纯大小/时间/属性条件、路径型、取反…) —— 空集是安全的下界:
   它表示"不设筛", 预筛段干脆不挂, 整条走单段 SQL。

     叶子(正向名称条件) → {它自己的字面段}
     AND(a,b)           → 取一边即可 (合取的每一边都被满足), 选"最长单段"的那边 = 筛得更窄
     OR(a,b)            → 两边都有段才敢并; 少一边就整体不设筛 (少走的那边能命中不含任何段的行)
     NOT(x)             → 空 (不含 x 的行可以是任何名字)

   口径: 段只能来自"名称列的正向包含"。路径型 (Path/ParentName/RootDir/FileContent)、
   正则模式本身、字符类、取反一律给空集 —— 宁可少收窄, 绝不少给候选。 */

using Frags = std::vector<std::wstring>;

inline size_t LongestAlt(const Frags& f) {
    size_t n = 0;
    for (const std::wstring& s : f) if (s.size() > n) n = s.size();
    return n;
}

/* AND: 两边任取一边都成立; 取最长段的那边。 */
inline Frags AndFrags(const Frags& a, const Frags& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return LongestAlt(a) >= LongestAlt(b) ? a : b;
}

/* OR: 两边都必须给出段, 否则整体不设筛。合并后去重。 */
inline Frags OrFrags(const Frags& a, const Frags& b) {
    if (a.empty() || b.empty()) return Frags();
    Frags r = a;
    for (const std::wstring& s : b) {
        bool dup = false;
        for (const std::wstring& t : r) if (t == s) { dup = true; break; }
        if (!dup) r.push_back(s);
    }
    return r;
}

/* 一个值里"必然整段出现"的最长字面串: 按 * / ? 切开取最长的一段。
   同一个词被通配符切开的各段是**合取** (命中行同时含 a 和 c), 所以只取最长那一段
   既安全又最窄 —— 段数多时不把整串拼回去, 免得预筛正则越长越慢。 */
inline std::wstring LongestSeg(const std::wstring& v) {
    std::wstring best, lit;
    auto keep = [&]() { if (lit.size() > best.size()) best = lit; lit.clear(); };
    for (wchar_t c : v) {
        if (c == L'*' || c == L'?') keep();
        else lit += c;
    }
    keep();
    return best;
}

/* 名称类条件共用: 命中行必含该值的最长字面段, 只报那一段。 */
inline void PushLongest(Frags* frags, const std::wstring& v) {
    if (!frags) return;
    const std::wstring s = LongestSeg(v);
    if (!s.empty()) frags->push_back(s);
}

/* ==================== 词法 ==================== */

bool IsSep(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; }

/* ==================== 官方字符实体 (1.4/1.5 同一套) ====================
   &sp: 空格 · &vert: 竖线 · &excl: 感叹号 · &lt: < · &gt: > · &quot: 引号 ·
   &#<十进制>: 与 &#x<十六进制>: 按码位。只在**词内**替换 (Lex 的词扫描里调用):
   换出来的 `!` 不能被当成取反前缀、空格不能拆词 —— 这正是实体存在的意义。
   引号内不替换 (官方口径"引号内一律字面", 想搜字面 &sp: 就给它加引号)。 */
bool EvDecodeEntity(const std::wstring& q, size_t i, std::wstring* out, size_t* used) {
    static const struct { const wchar_t* name; wchar_t ch; } kNamed[] = {
        { L"&sp:", L' ' }, { L"&vert:", L'|' }, { L"&excl:", L'!' },
        { L"&lt:", L'<' }, { L"&gt:", L'>' }, { L"&quot:", L'"' },
    };
    const size_t n = q.size();
    for (const auto& e : kNamed) {
        const size_t len = wcslen(e.name);
        if (i + len > n) continue;
        bool eq = true;
        for (size_t k = 0; k < len; ++k) {
            wchar_t a = q[i + k], b = e.name[k];
            if (a >= L'A' && a <= L'Z') a = (wchar_t)(a - L'A' + L'a');
            if (b >= L'A' && b <= L'Z') b = (wchar_t)(b - L'A' + L'a');
            if (a != b) { eq = false; break; }
        }
        if (eq) { out->assign(1, e.ch); *used = len; return true; }
    }
    if (i + 1 < n && q[i + 1] == L'#') {
        size_t j = i + 2;
        int base = 10;
        if (j < n && (q[j] == L'x' || q[j] == L'X')) { base = 16; ++j; }
        const size_t digits = j;
        unsigned long long cp = 0;
        while (j < n && q[j] != L':') {
            const wchar_t ch = q[j];
            const int d = (ch >= L'0' && ch <= L'9') ? ch - L'0'
                        : (base == 16 && ch >= L'a' && ch <= L'f') ? ch - L'a' + 10
                        : (base == 16 && ch >= L'A' && ch <= L'F') ? ch - L'A' + 10 : -1;
            if (d < 0) break;
            cp = cp * (unsigned long long)base + (unsigned long long)d;
            if (cp > 0x10FFFFu) return false;
            ++j;
        }
        if (j > digits && j < n && q[j] == L':' && cp >= 0x20u) {
            if (cp >= 0x10000u) {
                out->assign(1, (wchar_t)(0xD800u + ((cp - 0x10000u) >> 10)));
                out->push_back((wchar_t)(0xDC00u + ((cp - 0x10000u) & 0x3FFu)));
            } else {
                out->assign(1, (wchar_t)cp);
            }
            *used = j + 1 - i;
            return true;
        }
    }
    return false;
}

std::vector<Token> Lex(const std::wstring& q) {
    std::vector<Token> t;
    size_t i = 0;
    const size_t n = q.size();
    bool lastSep = true;   /* 连续空白只出一个 SEP */
    int groupDepth = 0;    /* `<...>` 组嵌套深度: `>` 只在还有未闭合组时才当收括号 */
    while (i < n) {
        const wchar_t c = q[i];
        if (IsSep(c)) {
            if (!lastSep) { t.push_back({ TK_SEP, L"", false }); lastSep = true; }
            ++i;
            continue;
        }
        if (c == L'(') { t.push_back({ TK_LP, L"", false }); ++i; lastSep = false; continue; }
        if (c == L')') { t.push_back({ TK_RP, L"", false }); ++i; lastSep = false; continue; }
        /* 该协议的 `<...>` 分组 (第三方文件管理器 的「该协议 查找」对目录搜索发的就是
           `<"D:\目录"> 词`): 词首的 `<` 开组、`>` 收组, 与 `(` `)` 同待遇。两条约束缺一不可:
           · 只在词首 —— 词中的 < > 是字面字符 (`size:>10mb`、`a<b` 不受影响);
           · `>` 只在还有未闭合组时才当收括号 —— 散落的 `>` (如误写成 `size: >10mb`)
             保持原来的字面词行为, 不把整条查询打成语法错。 */
        if (c == L'<' || (c == L'>' && groupDepth > 0)) {
            t.push_back({ c == L'<' ? TK_LP : TK_RP, L"", false });
            groupDepth += (c == L'<') ? 1 : -1;
            ++i; lastSep = false; continue;
        }
        if (c == L'|') { t.push_back({ TK_OR, L"", false }); ++i; lastSep = false; continue; }
        /* `!` 只在后面紧跟操作数时才是取反前缀; 孤立的 `!` (结尾 / 空白 / 右括号 / 竖线)
           直接丢掉 —— 否则它会落进裸词, 变成 `FName ILIKE '%!%'` 这种字面条件,
           把本来能搜到的结果全过滤掉。 */
        if (c == L'!') {
            const bool operand = (i + 1 < n) && !IsSep(q[i + 1]) && q[i + 1] != L')' && q[i + 1] != L'|';
            if (operand) t.push_back({ TK_NOT, L"", false });
            ++i; lastSep = false; continue;
        }
        Token word;
        word.quoted = true;
        /* `>` 在组内还要终结当前词 —— 否则 `<"目录">` 的引号闭合并吃完路径后, 词尾的
           `>` 会被当普通字符继续吃进去 (`D:\目录\>`), 收括号永远等不到。
           组外不动: `size:>10mb` 的 `>` 是值的一部分, 拆开就把 size 条件拆没了。 */
        while (i < n && !IsSep(q[i]) && q[i] != L'(' && q[i] != L')' && q[i] != L'|' &&
               !(q[i] == L'>' && groupDepth > 0)) {
            if (q[i] == L'"') {
                word.valueQuoted = true;
                ++i;
                while (i < n && q[i] != L'"') {
                    word.text += q[i++];
                    word.quotes.push_back(1);
                }
                if (i < n) ++i;
            } else {
                word.quoted = false;
                std::wstring ent;
                size_t used = 0;
                if (q[i] == L'&' && EvDecodeEntity(q, i, &ent, &used)) {
                    /* 实体换出的字符逐个记为非引号位, quotes 与词保持逐字符对齐 */
                    for (wchar_t ec : ent) { word.text += ec; word.quotes.push_back(0); }
                    i += used;
                } else {
                    word.text += q[i++];
                    word.quotes.push_back(0);
                }
            }
        }
        if (!word.text.empty() || word.valueQuoted) {
            t.push_back(std::move(word));
            lastSep = false;
        }
    }
    return t;
}

/* ==================== 小工具 ==================== */

bool HasWild(const std::wstring& w) {
    return w.find(L'*') != std::wstring::npos || w.find(L'?') != std::wstring::npos;
}

/* 引号覆盖的字符里有没有通配符: 通配符档把 * / ? 一律当元字符, 引号的"字面通配"
   语义会被静默放宽 —— 带了就不能进原生档。quotes 与词逐字符对齐。 */
bool QuotedHasWild(const std::wstring& v, const std::vector<unsigned char>& quotes) {
    for (size_t i = 0; i < v.size() && i < quotes.size(); ++i)
        if (quotes[i] && (v[i] == L'*' || v[i] == L'?')) return true;
    return false;
}

bool LooksLikePath(const std::wstring& w) {
    if (w.find(L'\\') != std::wstring::npos || w.find(L'/') != std::wstring::npos) return true;
    return w.size() >= 2 && w[1] == L':' &&
           ((w[0] >= L'A' && w[0] <= L'Z') || (w[0] >= L'a' && w[0] <= L'z'));
}

std::string U8(const std::wstring& w) { return EvUtf16ToUtf8(w); }

std::string ColMatch(const char* col, const std::string& pattern, bool cs) {
    return std::string(col) + (cs ? " LIKE '" : " ILIKE '") + pattern + "'";
}

std::string RegexMatch(const char* col, const std::string& pattern, bool cs) {
    return std::string(col) + (cs ? " ~ '" : " ~* '") + EvSqlRegex(pattern) + "'";
}

void Skip(State* st, const std::wstring& what) {
    if (st->skipped.size() < 12) st->skipped.push_back(what);
}

/* 拆 `a;b,c|d` 这种多值表 */
std::vector<std::wstring> SplitValues(const std::wstring& v) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : v) {
        if (c == L';' || c == L',' || c == L'|' || IsSep(c)) {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

/* 尺寸: "10mb">"'10M'" ; "1024">"'1024'" ; 认不出回空串 */
/* 只折 ASCII 大写: 语法词 (large / 2days / exe) 全是大写敏感的英文 */
std::string LowerAscii(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

std::string SizeLiteral(const std::wstring& v) {
    std::string s = U8(v);
    size_t i = 0;
    while (i < s.size() && (isspace((unsigned char)s[i]) || s[i] == '+')) ++i;
    const size_t start = i;
    while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
    if (i == start) return "";
    const std::string num = s.substr(start, i - start);
    while (i < s.size() && isspace((unsigned char)s[i])) ++i;
    std::string unit = s.substr(i);
    for (char& c : unit) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (!unit.empty() && unit.back() == 's') unit.pop_back();      /* bytes */
    if (unit == "b" || unit == "byte" || unit == "") return num;
    char u = 0;
    if (unit == "k" || unit == "kb" || unit == "kib" || unit == "千") u = 'K';
    else if (unit == "m" || unit == "mb" || unit == "mib" || unit == "兆") u = 'M';
    else if (unit == "g" || unit == "gb" || unit == "gib" || unit == "吉") u = 'G';
    else if (unit == "t" || unit == "tb" || unit == "tib" || unit == "太") u = 'T';
    else return "";
    return num + u;
}

/* 日期值: 只认 ISO 日期/日期时间与几个常用相对词 */
bool IsIsoDate(const std::string& s) {
    if (s.size() != 10 && s.size() != 19) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (i == 4 || i == 7) { if (c != '-') return false; }
        else if (i == 10)     { if (c != ' ' && c != 'T') return false; }
        else if (i == 13 || i == 16) { if (c != ':') return false; }
        else if (!isdigit((unsigned char)c)) return false;
    }
    return true;
}

std::string Join(const std::vector<std::string>& parts, const char* op) {
    std::string r;
    for (const std::string& p : parts) {
        if (p.empty()) continue;
        if (!r.empty()) r += std::string(" ") + op + " ";
        r += p;
    }
    return r;
}

/* ==================== 内置过滤器 / 排序 ====================
   该协议的 7 个内置过滤器本质就是一组扩展名 (用户可改); 这里给一份等价默认表,
   故意不映射到本程序可自定义的分类 (FileType) —— 用户改了分类词典就会对不上。
   数据串, 不进 i18n。 */
const char* const FILTER_EXTS[] = {
    /* EVERYTHING */ "",
    /* AUDIO      */ "mp3 flac wav aac ogg wma m4a ape opus aiff mid midi amr dsf dff",
    /* COMPRESSED */ "zip rar 7z gz bz2 xz tar cab iso zst lz4 tgz",
    /* DOCUMENT   */ "txt doc docx pdf md rtf odt xls xlsx ppt pptx csv epub mobi html htm xml json log",
    /* EXECUTABLE */ "exe dll msi bat cmd com scr ps1 vbs js jar appx bin",
    /* FOLDER     */ "",   /* 单独用 IsDir = 1 */
    /* PICTURE    */ "jpg jpeg png gif bmp webp tif tiff ico svg psd heic avif raw cr2 nef",
    /* VIDEO      */ "mp4 mkv avi mov wmv flv webm m4v mpg mpeg ts rmvb vob 3gp",
    /* CUSTOM     */ ""
};

/* 一组扩展名 → 一个 OR 条件。内置过滤器与 1.5 的 audio:/video:/image: 这类宏共用它,
   免得同一张扩展名表在两处各拼一遍。 */
std::string ExtSetClause(const char* exts) {
    if (!exts || !*exts) return "";
    std::vector<std::string> parts;
    size_t i = 0;
    const std::string s = exts;
    while (i < s.size()) {
        size_t j = s.find(' ', i);
        if (j == std::string::npos) j = s.size();
        if (j > i) parts.push_back(ColMatch("Ext", s.substr(i, j - i), false));
        i = j + 1;
    }
    if (parts.empty()) return "";
    return "(" + Join(parts, "OR") + ")";
}

std::string FilterClause(DWORD filter, State* st) {
    if (filter == EVERYTHING_IPC_FILTER_EVERYTHING || filter == EVERYTHING_IPC_FILTER_CUSTOM) return "";
    if (filter == EVERYTHING_IPC_FILTER_FOLDER) return "IsDir = 1";
    if (filter > EVERYTHING_IPC_FILTER_VIDEO) { Skip(st, L"未知过滤器"); return ""; }
    return ExtSetClause(FILTER_EXTS[filter]);
}

/* ==================== 各类条件 ==================== */

/* 正则元字符转义 (全词匹配要把用户词当字面串塞进正则) */
std::string RegexEscape(const std::string& s) {
    std::string r;
    for (char c : s) {
        if (strchr(".^$*+?()[]{}|\\", c) != NULL) r += '\\';
        r += c;
    }
    return r;
}

/* 名称/路径的文本条件 → 引擎**通配符档**的一段。词按原样传: 裸词 = 包含匹配, 带 `*` / `?`
   = 整名通配 (实测 `*.dll` 156377 条 == SQL `FName LIKE '%.dll'`, `d?l` 也对)。
   两条实测纪律:
     · **不要自己加星号包住** —— `report` 裸词 4672 条与 ILIKE 逐条一致, 而 `*report*` 只有
       4435 条, 加了星反而少 (78/78 语料核过: 裸词形态只多不少, 多的那些是拼音与首拼)。
     · `case:` (区分大小写) 不走这一档: 通配符档里没有大小写开关可用, 硬套会静默放宽。
   引号词逐条口径 (quotes 与词逐字符对齐):
     · **路径型**引号词进这一档: 引号是对方程序机械加的 (防空格), 第三方文件管理器的 everything 兼容服务
       发的就是 `<"D:\目录\"> 词`, 不放进来只能在 SQL 慢路上走 —— 与裸路径词 (本来就走
       这档) 行为对齐。
     · **名称型**引号词仍留 SQL: 引号是"严格逐字符等价"的最后一条路 (通配符档认拼音与
       首拼, 见说明.md 限制 29), 放进来连 `"pcb"` 都会被放宽。
     · 引号里带了 `*` / `?` 的一律留 SQL: 通配符档把它们当元字符, 字面星号被静默放宽。
   词里带空格的 (引号路径词 / &sp: 实体) 交给引擎前**用引号包住**: 引擎的通配符档按
   空格切词, `D:\Microsoft Visual Studio\` 不包会被拆成三个词 (误解析)。两处没法安全
   表达的照旧留 SQL, 不硬凑:
     · 词里已带通配符 —— 引号内通配符按字面处理, 包住等于把通配符改掉语义;
     · 词里已带引号 (字符实体 &quot:) —— 再包一层会把引号提前闭合。 */
bool PushNativeWord(State* st, const std::wstring& word, const std::vector<unsigned char>& quotes,
                    bool asPath) {
    if (!st->nativeOk || st->sqlOnly > 0 || st->matchCase) return false;
    const bool anyQuoted = std::find(quotes.begin(), quotes.end(), 1) != quotes.end();
    if (anyQuoted && (!asPath || QuotedHasWild(word, quotes))) return false;
    const bool hasSpace = word.find(L' ') != std::wstring::npos;
    if (hasSpace && (HasWild(word) || word.find(L'"') != std::wstring::npos)) return false;
    EvNativeStage s;
    s.mode   = "通配符";
    s.word   = U8(hasSpace ? L"\"" + word + L"\"" : word);
    s.target = asPath ? "路径" : "";
    st->native.push_back(s);
    return true;
}

/* `regex:` 与全局 regex 档 → 引擎**正则档**的一段。模式原样交给 PCRE2, 只有区分大小写时
   才补 `(?-i)` (原生档默认就不区分大小写, 实测 `README` 与 `(?i)README` 同为 12247 条)。 */
bool PushNativeRegex(State* st, const std::string& pattern, bool asPath) {
    if (!st->nativeOk || st->sqlOnly > 0) return false;
    EvNativeStage s;
    s.mode   = "正则";
    s.word   = st->matchCase ? "(?-i)" + pattern : pattern;
    s.target = asPath ? "路径" : "";
    st->native.push_back(s);
    return true;
}

/* 名称词: 无通配符 = 子串; 带 * / ? = 整名通配; 含路径分隔符 = 对完整路径。
   wholeword / prefix / suffix 由 IPC 搜索标志或搜索窗开关带进来。
   frags = 这一条给出的"必含名称片段" (见上面的片段代数); 路径型/正则型一律留空。 */
std::string NameTerm(const std::wstring& val, const std::vector<unsigned char>& quotes,
                     State* st, Frags* frags) {
    bool wild = false;
    for (size_t i = 0; i < val.size(); ++i) {
        if (quotes[i]) continue;
        if (val[i] == L'*' || val[i] == L'?') wild = true;
        if (!st->regexMode && (val[i] == L'[' || val[i] == L']')) {
            Skip(st, L"字符类[abc](LIKE 不支持, 请用 regex:)");
            return "";
        }
    }
    /* 路径判定在正则模式下必须关掉: 正则里的 `\` 是转义符, 不是路径分隔符,
       否则 `regex:^a.*\.exe$` 会被当成"以 a 开头的路径"挂到 Path 列上, 一条都不中。
       正则模式只认显式的 matchpath 开关。 */
    const bool path = st->matchPath || (!st->regexMode && LooksLikePath(val));
    const char* col = path ? "Path" : "FName";
    /* 路径型词把 `/` 归一成 `\` (该协议 两种写法等价; 索引里只有 `\`) */
    const std::wstring v = path ? EvNormalizeSeps(val) : val;
    const std::string u = U8(v);

    /* 高亮标记用的字面片段: 剥掉 * / ? 后每一段非空文本都记下来。
       只对名称词记 (路径词拿去高亮文件名没意义)。
       预筛用的段不在这儿攒: 一个词的各段是合取, 只报最长那一段 (见 PushLongest)。 */
    if (!path && !val.empty()) {
        std::wstring lit;
        auto flush = [&]() {
            if (!lit.empty() && st->terms.size() < 16) st->terms.push_back(lit);
            lit.clear();
        };
        for (wchar_t c : val) {
            if (c == L'*' || c == L'?') flush();
            else lit += c;
        }
        flush();
    }

    /* 全词模式与正则模式互斥 (该协议 里 regex 打开时"全词"没有意义): 正则优先,
       否则会把用户的正则当成字面串再套一层词边界, 两边都不对。全词边界只对**名称词**
       做: 路径词不做 —— "整词"对路径没有干净语义 (目录前缀词 `D:\目录\` 的右边界必撞
       上子项名的首字符, 一定 0 条), 而且旧版把含反斜杠的词整条丢掉, 第三方文件管理器勾了「全词
       匹配」后目录限定整个失效, 结果变成全库乱搜。路径词落到下面按普通路径条件处理。 */
    if (st->wholeWord && !st->regexMode && !path) {
        if (HasWild(v) || u.find('\\') != std::string::npos || u.find('\'') != std::string::npos) {
            Skip(st, L"wholeword:" + val);
            return "";
        }
        const std::string p = "(^|[^A-Za-z0-9_])" + RegexEscape(u) + "([^A-Za-z0-9_]|$)";
        PushLongest(frags, v);
        return std::string(col) + (st->matchCase ? " ~ '" : " ~* '") + EvSqlRegex(p) + "'";
    }
    if (st->regexMode) {
        /* `regex:` 的词本身就是 PCRE2, 原样交给正则档 (不再翻成 SQL 的 ~*) */
        if (PushNativeRegex(st, u, path)) return "";
        return RegexMatch(col, u, st->matchCase);
    }

    std::string pat;
    for (size_t i = 0; i < v.size();) {
        size_t end = i + 1;
        while (end < v.size() && quotes[end] == quotes[i]) ++end;
        pat += EvSqlLike(U8(v.substr(i, end - i)), quotes[i] == 0);
        i = end;
    }
    /* prefix / suffix 是两个独立开关, 同时为真 = **整名等值** (whole-filename 修饰符
       走的就是这个组合; 旧写法两头各拼一个 % 变成了 %word% 包含匹配, 整名等值被
       悄悄放开了)。都没开且不是通配 = 子串匹配。 */
    if (st->prefix && st->suffix) {
        /* 两头同时锚定, 不拼 % */
    } else if (st->prefix) {
        pat += "%";
    } else if (st->suffix) {
        pat = "%" + pat;
    }
    if (!st->prefix && !st->suffix && !wild) pat = "%" + pat + "%";
    if (pat == "%") {
        if (st->sqlOnly > 0 || !st->nativeOk) return ColMatch(col, pat, st->matchCase);
        /* 裸 `*` 这类恒真名称条件 (`%` 对任何值都成立): 不写进 SQL, 空查询走
           "不带 WHERE"那条快路 (实测 462 万行 50ms→25ms); 也不给预筛段 (它不约束任何名字)。 */
        st->trivial = true;
        return "";
    }
    /* 文本条件优先交给通配符档 (14-22ms / SQL 档 85-104ms)。要锚定的写法 (prefix / suffix)
       留在 SQL —— 原生档的 `^` `$` 与 LIKE 不等价 (实测 前缀 38 条 vs `^notepad` 308 条)。 */
    if (!st->prefix && !st->suffix && PushNativeWord(st, v, quotes, path)) return "";
    /* 路径型词 (matchpath / 带分隔符) 约束的是 Path, 文件名里未必有这段字 → 不给预筛段 */
    if (!path) PushLongest(frags, v);
    return ColMatch(col, pat, st->matchCase);
}

/* 路径条件两种口径:
   · subtree = 真 (infolder:/inpath:/folderpath:): 值 + 一个反斜杠 + 任意 = 整棵子树
     ("searches below this folder"), 前缀锚定。
   · subtree = 假 (path:): 官方口径是**包含** —— "path:abc = matches full paths
     containing abc", 不是前缀锚定; 旧实现锚成 'abc\%' 后, `path:示例` 这类子串写法
     一条都搜不到 (路径恒以盘符开头)。 */
std::string PathTerm(const std::wstring& val, const State& st, bool subtree) {
    std::wstring v = val;
    while (!v.empty() && (v.back() == L'\\' || v.back() == L'/')) v.pop_back();
    if (v.empty()) return "";
    v = EvNormalizeSeps(v);          /* `D:/x` 与 `D:\x` 等价, 索引里只有后者 */
    const std::string u = U8(v);
    if (!subtree || HasWild(v)) {
        const std::string pat = "%" + EvSqlLike(u, true) + "%";
        return ColMatch("Path", pat, st.matchCase);
    }
    const std::string pat = EvSqlLike(u, false) + "\\\\%";
    return ColMatch("Path", pat, st.matchCase);
}

std::string ExtTerm(const std::wstring& val, const State& st, Frags* frags) {
    std::vector<std::string> parts;
    Frags alts;
    bool coverable = true;
    for (const std::wstring& v : SplitValues(val)) {
        std::wstring e = v;
        while (!e.empty() && (e[0] == L'.' || e[0] == L'*')) e.erase(e.begin());
        if (e.empty()) continue;
        parts.push_back(ColMatch("Ext", EvSqlLike(U8(e), true), st.matchCase));
        /* 这一列是"或"的一支: 少报一支就丢掉整支的候选, 所以要么全报要么整条不报;
           带通配符的值给不出"名字里必含的字面段", 同样整条不报。 */
        if (HasWild(e) || alts.size() >= 16) coverable = false;
        else alts.push_back(e);
    }
    if (frags && coverable) *frags = alts;
    if (parts.empty()) return "";
    if (parts.size() == 1) return parts[0];
    return "(" + Join(parts, "OR") + ")";
}

/* parent: = **只要直接子项**, 不是整棵子树。官方原文: "Matches files and folders with
   the specified parent. The parent folder must be specified by its absolute full path.
   A trailing path separator is ignored." 引擎有现成的 ParentPath 列 (直接父目录完整路径,
   结尾不带反斜杠), 所以这是等值匹配, 不用 LIKE 前缀去近似。
   与 infolder:/path: 的整棵子树语义分开 —— 旧实现把两者混成一条, `parent:C:\Windows`
   会把 Windows 底下所有层级的文件都算进来。 */
std::string ParentTerm(const std::wstring& val, const State& st) {
    std::wstring v = val;
    while (!v.empty() && (v.back() == L'\\' || v.back() == L'/')) v.pop_back();
    if (v.empty()) return "";
    v = EvNormalizeSeps(v);
    /* 盘符根在索引里 ParentPath 是空串、Path 是 'C:'，所以 parent:C: 要落到 RootDir 上 */
    if (v.size() == 2 && v[1] == L':')
        return ColMatch("RootDir", EvSqlLike(U8(v), false), st.matchCase) + " AND Depth = 1";
    return ColMatch("ParentPath", EvSqlLike(U8(v), false), st.matchCase);
}

/* child: = "含匹配子项的文件夹" (官方: Matches folders that contain a file or folder
   whose name contains the specified text)。引擎吃 IN (SELECT ...), 所以一条 SQL 能表达:
   外层收到目录上 (IsDir=1 先把 462 万行缩到 73 万), 内层按名字挑出子项再取它们的父路径。
   child-file: / child-folder: 是官方给的两个收窄变体。
   代价如实说: 这是全表子查询, 实测 1.5 秒级, 比普通过滤慢一个量级 —— 写进诊断。 */
std::string ChildTerm(const std::wstring& val, const std::vector<unsigned char>& quotes,
                      int kind, State* st) {
    if (val.empty()) { Skip(st, L"child:(空值)"); return ""; }
    /* `child:*` 这类恒真值不能塌成"无条件": 这一条要的是"有任意子项"的目录,
       子查询必须逐行成立。外层是目录、命中行不带走子项的名字, 所以不报预筛段。 */
    /* 子查询里的名称条件**不能**进原生段: 原生段收窄的是"返回的那些行", 而这里要的是
       "孩子叫这个名字的目录" —— 目录自己的名字未必含这个词。所以这一段强制留在 SQL。 */
    st->sqlOnly++;
    const std::string inner = NameTerm(val, quotes, st, NULL);
    st->sqlOnly--;
    if (inner.empty()) return "";
    std::string sub = "SELECT ParentPath FROM alltable WHERE " + inner;
    if (kind == 0) sub += " AND IsDir = 0";        /* child-file: */
    if (kind == 1) sub += " AND IsDir = 1";        /* child-folder: */
    return "(IsDir = 1 AND Path IN (" + sub + "))";
}

std::string SizeTerm(const std::wstring& val, State* st) {
    /* 可选索引字段没注册时, 引擎的 SQL 里这一列可能根本不存在 —— 宁可跳过条件,
       也不要让整条查询编译失败 (一条都搜不出来比少一个条件糟得多)。 */
    if (!st->fields.size) { Skip(st, L"size(文件大小字段未开启):" + val); return ""; }
    std::string s = U8(val);
    /* 区间: 官方 1.5 写 `20mb..30mb`, 1.4 写 `1mb-10mb`, 两种都认。
       先找 `..` 再找 `-`: `1mb-10mb` 里没有点, `20mb..30mb` 里没有连字符, 不会互相吃掉。 */
    size_t sep = s.find("..");
    size_t sepLen = 2;
    if (sep == std::string::npos) { sep = s.find('-', 1); sepLen = 1; }
    if (sep != std::string::npos) {
        const std::string a = SizeLiteral(EvUtf8ToUtf16(s.substr(0, sep).c_str()));
        const std::string b = SizeLiteral(EvUtf8ToUtf16(s.substr(sep + sepLen).c_str()));
        if (!a.empty() && !b.empty()) return "Size BETWEEN '" + a + "' AND '" + b + "'";
        Skip(st, L"size:区间两端读不懂:" + val);
        return "";
    }
    std::string op = "=";
    size_t p = 0;
    if (s.size() >= 2 && (s[0] == '>' || s[0] == '<') && s[1] == '=') { op = s.substr(0, 2); p = 2; }
    else if (!s.empty() && (s[0] == '>' || s[0] == '<' || s[0] == '=')) { op = s.substr(0, 1); p = 1; }
    const std::string body = LowerAscii(s.substr(p));

    /* 官方按名字分档: tiny / small / medium / large / huge。**左开右闭**
       (作者本人在论坛给的口径: `1 MB < size <= 16 MB`)。
       本机拿真 1.5.0.1423b 一条条核过, 五档全对得上 (参考侧 / 本索引同口径):
         tiny 2847763 vs 2842877 | small 995981 vs 994678 | medium 367840
         large 131896 vs 131706 | huge 28857 vs 28807
       **没有 enormous 这一档** —— 真服务端对 `size:enormous` 回 4633102 ≈ 整库,
       也就是它把这个读不懂的名字**整条条件丢掉**了。我们原先自己补了一档 ">128MB"
       (回 10823 条), 那是自己发明语义; 现在删掉, 落到"读不懂 → 跳过并记诊断",
       与参考服务端的实际行为一致。 */
    if (p == 0) {
        struct Named { const char* name; const char* lo; const char* hi; };
        const Named kTab[] = {
            { "tiny",   "0",    "10kb"  }, { "small",  "10kb",  "100kb" },
            { "medium", "100kb","1mb"   }, { "large",  "1mb",   "16mb"  },
            { "huge",   "16mb", "128mb" },
        };
        for (const Named& n : kTab) {
            if (body != n.name) continue;
            const std::string lo = SizeLiteral(EvUtf8ToUtf16(n.lo));
            const std::string hi = SizeLiteral(EvUtf8ToUtf16(n.hi));
            return "Size > '" + lo + "' AND Size <= '" + hi + "'";
        }
    }

    const std::string lit = SizeLiteral(EvUtf8ToUtf16(body.c_str()));
    if (lit.empty()) { Skip(st, L"size:" + val); return ""; }
    return "Size " + op + " '" + lit + "'";
}

/* ==================== 本地日历 (时间条件的右值) ====================
   引擎的时间列只认日期时间字符串 `'YYYY-MM-DD HH:MM:SS'`（宿主那套时间胶囊就是自己算好
   再拼死的字符串）；`CURRENT_DATE - N` / `DATE_TRUNC('week', NOW())` 这类函数在"时间列 >=
   函数表达式"上没有实测保证，一旦编译不过就是整条 SQL 失败、整个查询回空。所以相对词一律
   在这里按本地日历算成固定字符串 —— 不依赖引擎的日期函数，也不算近似窗口（月/年按真实月长）。

   口径: 一切按**本地时间**; 周一为一周始（与引擎 DATE_TRUNC('week') 同口径）。 */
struct EvDate { int y, m, d; };

inline bool EvLeapYear(int y) { return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0); }

inline int EvMonthDays(int y, int m) {
    static const int kDays[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m < 1 || m > 12) return 30;
    if (m == 2 && EvLeapYear(y)) return 29;
    return kDays[m - 1];
}

inline void EvAddDays(EvDate* t, int n) {
    while (n > 0) {
        if (++t->d > EvMonthDays(t->y, t->m)) { t->d = 1; if (++t->m > 12) { t->m = 1; ++t->y; } }
        --n;
    }
    while (n < 0) {
        if (--t->d < 1) { if (--t->m < 1) { t->m = 12; --t->y; } t->d = EvMonthDays(t->y, t->m); }
        ++n;
    }
}

/* 0 = 周日 (Sakamoto 算法; 只为算"本周周一", 不涉及时区/夏令时) */
inline int EvWeekday(const EvDate& t) {
    static const int kT[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    const int y = t.y - (t.m < 3 ? 1 : 0);
    const int w = (y + y / 4 - y / 100 + y / 400 + kT[t.m - 1] + t.d) % 7;
    return (w < 0) ? (w + 7) : w;
}

inline EvDate EvToday() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    EvDate t;
    t.y = (int)st.wYear; t.m = (int)st.wMonth; t.d = (int)st.wDay;
    return t;
}

inline EvDate EvDayStart(EvDate t) { t.d = 1; return t; }   /* 该月 1 日 */

/* 本地日期 → 'YYYY-MM-DD HH:MM:SS' (引擎时间列直接收这个形状) */
inline std::string EvDateLit(const EvDate& t, int hh, int mm, int ss) {
    char b[40];
    snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d", t.y, t.m, t.d, hh, mm, ss);
    return std::string(b);
}

inline EvDate EvWeekStart() {
    EvDate t = EvToday();
    EvAddDays(&t, -((EvWeekday(t) + 6) % 7));   /* 回退到本周周一 */
    return t;
}

/* 一个日期常量 → 半开区间 [起, 止) 的两个引擎字面量。
   粒度: YYYY = 整年, YYYY-MM = 整月, YYYY-MM-DD = 整天。带时间的完整串不在这里处理
   (那是"某一秒"的比较, 直接交给操作符)。读不懂回 false, 由调用方跳过, 不猜。 */
inline bool EvAllDigits(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) if (!isdigit((unsigned char)c)) return false;
    return true;
}

bool EvDateRange(const std::string& s, std::string* lo, std::string* hi) {
    int y = 0, m = 1, d = 1;
    if (s.size() == 4 && EvAllDigits(s)) {
        y = atoi(s.c_str());
    } else if (s.size() == 7 && s[4] == '-' && EvAllDigits(s.substr(0, 4)) && EvAllDigits(s.substr(5))) {
        y = atoi(s.substr(0, 4).c_str()); m = atoi(s.substr(5).c_str());
    } else if (s.size() == 10 && IsIsoDate(s)) {
        y = atoi(s.substr(0, 4).c_str()); m = atoi(s.substr(5, 2).c_str()); d = atoi(s.substr(8, 2).c_str());
    } else {
        return false;
    }
    if (y < 1601 || y > 9998 || m < 1 || m > 12 || d < 1 || d > EvMonthDays(y, m)) return false;
    EvDate a; a.y = y; a.m = m; a.d = d;
    EvDate b = a;
    if (s.size() == 4)      { b.y += 1; }                 /* 整年 → 次年元旦 */
    else if (s.size() == 7) { if (++b.m > 12) { b.m = 1; b.y += 1; } }   /* 整月 → 次月一日 */
    else                    { EvAddDays(&b, 1); }        /* 整天 → 次日零点 */
    *lo = EvDateLit(a, 0, 0, 0);
    *hi = EvDateLit(b, 0, 0, 0);
    return true;
}

/* "now 往回 N 个单位" 的官方相对时长 (dm:2days / dm:10mins / dm:3months)。
   定长单位 (秒/分/时/天/周) 按滚动时刻算, 月/年按日历算 —— 与官方 "Matches values
   from now back by the specified duration" 一致。注意它与 last<N>days 的口径不同:
   后者是日粒度 (从 N 天前那天的零点起), 这里是精确滚动。 */
bool EvAgoLiteral(const std::string& lv, std::string* out) {
    size_t i = 0;
    int num = 0;
    while (i < lv.size() && isdigit((unsigned char)lv[i])) { num = num * 10 + (lv[i] - '0'); ++i; }
    if (num <= 0 || num > 100000 || i == 0 || i >= lv.size()) return false;
    const std::string unit = lv.substr(i);
    long long secs = 0;
    if      (unit == "sec" || unit == "secs" || unit == "second" || unit == "seconds") secs = num;
    else if (unit == "min" || unit == "mins" || unit == "minute" || unit == "minutes") secs = 60LL * num;
    else if (unit == "hour" || unit == "hours")                                        secs = 3600LL * num;
    else if (unit == "day" || unit == "days")                                          secs = 86400LL * num;
    else if (unit == "week" || unit == "weeks")                                        secs = 7LL * 86400LL * num;
    else if (unit == "month" || unit == "months" || unit == "year" || unit == "years") {
        EvDate t = EvToday();
        int months = num * ((unit == "year" || unit == "years") ? 12 : 1);
        int total = t.y * 12 + (t.m - 1) - months;
        if (total < 1601 * 12) return false;
        t.y = total / 12; t.m = total % 12 + 1;
        if (t.d > EvMonthDays(t.y, t.m)) t.d = EvMonthDays(t.y, t.m);
        *out = EvDateLit(t, 0, 0, 0);
        return true;
    } else {
        return false;
    }
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    unsigned long long t = ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    const unsigned long long delta = (unsigned long long)secs * 10000000ULL;
    if (t <= delta) return false;
    t -= delta;
    ft.dwLowDateTime  = (DWORD)(t & 0xFFFFFFFFULL);
    ft.dwHighDateTime = (DWORD)(t >> 32);
    SYSTEMTIME utc;
    if (!FileTimeToSystemTime(&ft, &utc)) return false;
    SYSTEMTIME loc;
    if (!SystemTimeToTzSpecificLocalTime(NULL, &utc, &loc)) return false;
    char b[40];
    snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d",
             (int)loc.wYear, (int)loc.wMonth, (int)loc.wDay,
             (int)loc.wHour, (int)loc.wMinute, (int)loc.wSecond);
    *out = b;
    return true;
}

/* 日期条件: 右值恒为算好的日期串, 区间用 >= / < 两端写全 */
std::string DateTerm(const char* col, const std::wstring& val, State* st) {
    const bool fieldOk = (strcmp(col, "ModTime") == 0)    ? st->fields.modify
                       : (strcmp(col, "CreateTime") == 0) ? st->fields.create
                                                          : st->fields.access;
    if (!fieldOk) { Skip(st, L"date(时间字段未开启):" + val); return ""; }
    std::string s = U8(val);
    std::string lv = s;
    for (char& c : lv) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    const std::string C(col);
    const EvDate today = EvToday();

    if (lv == "today")     return C + " >= '" + EvDateLit(today, 0, 0, 0) + "'";
    if (lv == "yesterday") {
        EvDate a = today; EvAddDays(&a, -1);
        return C + " >= '" + EvDateLit(a, 0, 0, 0) + "' AND " + C + " < '" + EvDateLit(today, 0, 0, 0) + "'";
    }
    if (lv == "thisweek")  return C + " >= '" + EvDateLit(EvWeekStart(), 0, 0, 0) + "'";
    /* mtd / ytd / qtd = 官方常量 month/quarter/year to date: 月初 / 季初 / 年初以来 */
    if (lv == "thismonth" || lv == "mtd") return C + " >= '" + EvDateLit(EvDayStart(today), 0, 0, 0) + "'";
    if (lv == "qtd") {
        EvDate a = today;
        a.m = ((a.m - 1) / 3) * 3 + 1;
        a.d = 1;
        return C + " >= '" + EvDateLit(a, 0, 0, 0) + "'";
    }
    if (lv == "thisyear" || lv == "ytd") {
        EvDate a = today; a.m = 1; a.d = 1;
        return C + " >= '" + EvDateLit(a, 0, 0, 0) + "'";
    }
    if (lv == "lastweek") {
        EvDate a = EvWeekStart(); EvDate b = a; EvAddDays(&a, -7);
        return C + " >= '" + EvDateLit(a, 0, 0, 0) + "' AND " + C + " < '" + EvDateLit(b, 0, 0, 0) + "'";
    }
    if (lv == "lastmonth") {
        EvDate a = EvDayStart(today); EvDate b = a; EvAddDays(&a, -1); a.d = 1;
        return C + " >= '" + EvDateLit(a, 0, 0, 0) + "' AND " + C + " < '" + EvDateLit(b, 0, 0, 0) + "'";
    }
    if (lv == "lastyear") {
        EvDate a = EvDayStart(today); EvDate b = a;
        a.y -= 1; a.m = 1; a.d = 1;
        b.y = today.y; b.m = 1; b.d = 1;
        return C + " >= '" + EvDateLit(a, 0, 0, 0) + "' AND " + C + " < '" + EvDateLit(b, 0, 0, 0) + "'";
    }

    /* last<N>days / past<N>days: 近 N 天 (含今天, 从 N 天前那一刻的零点起) */
    if (lv.compare(0, 4, "last") == 0 || lv.compare(0, 4, "past") == 0) {
        size_t i = 4;
        int num = 0;
        while (i < lv.size() && isdigit((unsigned char)lv[i])) { num = num * 10 + (lv[i] - '0'); ++i; }
        if (num > 0 && num <= 3650) {
            EvDate a = today; EvAddDays(&a, -num);
            return C + " >= '" + EvDateLit(a, 0, 0, 0) + "'";
        }
    }

    /* 区间 a..b (官方 1.5 写法): 两端各按自己的粒度取整, 合成 [左端起点, 右端终点)。
       右端是**含**的 (官方: from start to end inclusive), 所以取它的终点而不是起点。 */
    const size_t dd = s.find("..");
    if (dd != std::string::npos) {
        std::string lo, hi, unused;
        const bool okA = EvDateRange(s.substr(0, dd), &lo, &unused);
        const bool okB = EvDateRange(s.substr(dd + 2), &unused, &hi);
        if (okA && okB) return C + " >= '" + lo + "' AND " + C + " < '" + hi + "'";
        Skip(st, L"date:区间两端读不懂:" + val);
        return "";
    }

    /* 操作符要先剥再试相对时长: 上一版先拿整串 (带 '>' ) 去试, 于是 `dm:>2days` 落到
       "读不懂"分支 —— 真 1.5 回 4550058 条而我们回 0 条, 带比较符的相对时长整个废掉。
       裸写法 dm:2days 与 `dm:<2days` 都是"往回这么久的窗口内" (>= 那一刻)。 */
    std::string op = "=";
    size_t p = 0;
    if (s.size() >= 2 && (s[0] == '>' || s[0] == '<') && s[1] == '=') { op = s.substr(0, 2); p = 2; }
    else if (!s.empty() && (s[0] == '>' || s[0] == '<' || s[0] == '=')) { op = s.substr(0, 1); p = 1; }
    const std::string date = s.substr(p);

    std::string ago;
    if (EvAgoLiteral(LowerAscii(date), &ago)) {
        /* 裸写与 `<` = "往回这么久的窗口内" (>= 那一刻);
           `>` / `>=` = "比那更早" —— 方向是反的, 官方 dm:>2days 就是"两天以前"。 */
        const bool older = (op == ">" || op == ">=");
        return C + (older ? " < '" : " >= '") + ago + "'";
    }

    /* 年 / 年-月 / 年-月-日 都是"一个周期", 不是"一个时刻"。操作符作用在周期边界上:
       dm:2022 = 整年; dm:>2022 = 晚于整个 2022 (即 2023 元旦起); dm:<=2022 = 到 2022 末尾。
       这与单日的半开区间口径一脉相承, 不会把 `>2022` 答成">=2022-01-01 00:00:00"。 */
    std::string lo, hi;
    if (EvDateRange(date, &lo, &hi)) {
        if (op == "=")  return C + " >= '" + lo + "' AND " + C + " < '" + hi + "'";
        if (op == ">")  return C + " >= '" + hi + "'";
        if (op == ">=") return C + " >= '" + lo + "'";
        if (op == "<")  return C + " < '" + lo + "'";
        return C + " < '" + hi + "'";   /* <= */
    }
    /* 带时间的完整串 = 某一秒的时刻比较, 直接交给操作符 */
    if (IsIsoDate(date)) return C + " " + op + " '" + EvSqlLiteral(date) + "'";
    Skip(st, L"date:" + val);
    return "";
}

std::string AttrTerm(const std::wstring& val, State* st) {
    std::string s = U8(val);
    for (char& c : s) if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    /* '!' 取反的是**紧跟它的那一个字母** (官方: attrib:!h = 不是隐藏文件)。
       旧实现只挑 A-Z、把 '!' 直接丢掉, 于是 attrib:!h 翻成 attrib:h —— 结果正好相反。 */
    std::vector<std::string> parts;
    bool negate = false;
    for (char c : s) {
        if (c == '!') { negate = true; continue; }
        if (c < 'A' || c > 'Z') { negate = false; continue; }
        parts.push_back(std::string("FAttr ") + (negate ? "!~ '" : "~ '") + c + "'");
        negate = false;
    }
    if (parts.empty()) { Skip(st, L"attrib:" + val); return ""; }
    return "(" + Join(parts, "AND") + ")";
}

/* 数值条件共用口径 (name-length: / depth: / child-count:): = > >= < <= 与官方两点区间
   a..b (等价 BETWEEN)。读不懂一律跳过并记日志, 不猜。 */
std::string EvNumCmpTerm(const char* expr, const std::wstring& val, State* st, const wchar_t* skipName) {
    const std::string s = U8(val);
    const size_t dd = s.find("..");
    if (dd != std::string::npos) {
        const std::string a = s.substr(0, dd), b = s.substr(dd + 2);
        if (EvAllDigits(a) && EvAllDigits(b))
            return std::string(expr) + " BETWEEN " + a + " AND " + b;
        Skip(st, std::wstring(skipName) + L"区间两端读不懂:" + val);
        return "";
    }
    std::string op = "=";
    size_t p = 0;
    if (s.size() >= 2 && (s[0] == '>' || s[0] == '<') && s[1] == '=') { op = s.substr(0, 2); p = 2; }
    else if (!s.empty() && (s[0] == '>' || s[0] == '<' || s[0] == '=')) { op = s.substr(0, 1); p = 1; }
    if (!EvAllDigits(s.substr(p))) { Skip(st, std::wstring(skipName) + val); return ""; }
    return std::string(expr) + " " + op + " " + s.substr(p);
}

std::string LengthTerm(const std::wstring& val, State* st) {
    /* 官方 name-length:20..30 是区间; 与 size: 用同一套两点写法 */
    return EvNumCmpTerm("LENGTH(FName)", val, st, L"name-length:");
}

/* depth: (官方 = parent-count: 的别名) = "沿父链的父目录个数"。引擎 Depth 列同口径
   (盘符根自身=0, 直接子项=1), 直接等值/比较。 */
std::string DepthTerm(const std::wstring& val, State* st) {
    return EvNumCmpTerm("Depth", val, st, L"depth:");
}

/* child-count: 官方 = "Matches folders that contain the specified number of files and
   folders" —— **直接**子项数, 0 与 empty: 同义。引擎按直接子文件+直接子目录两列相加
   (TreeItemCount 是整棵子树, 不能用在这里; 非目录行两列恒 0, 先用 IsDir 收窄)。 */
std::string ChildCountTerm(const std::wstring& val, State* st) {
    const std::string n = EvNumCmpTerm("ChildFileCount + ChildDirCount", val, st, L"child-count:");
    return n.empty() ? "" : "(IsDir = 1 AND " + n + ")";
}

/* 一个词 → 一个 SQL 条件。返回空串且 Skip 过 = 读不懂, 由调用方决定怎么处理。
   frags: 这一条能承诺的"必含名称片段" (留空 = 不预筛, 见文件头的片段代数)。 */
std::string Term(const Token& tok, State* st, Frags* frags) {
    const std::wstring& w = tok.text;
    if (w.empty()) return "";

    /* 只有盘符 `<盘符>:\...` / `<盘符>:/...` 的冒号不是函数前缀。
       之前写成"冒号后跟反斜杠就算路径", 把 `regex:\[0-9]` 这种正则整条误判成
       字面路径词 —— 正则完全没执行, 还搜出一堆不相干的东西。判据收紧到冒号在
       第 1 位且首字符是盘符字母。 */
    const size_t colon = w.find(L':');
    const bool driveLike = colon == 1 && w.size() > 2 &&
        ((w[0] >= L'A' && w[0] <= L'Z') || (w[0] >= L'a' && w[0] <= L'z')) &&
        (w[2] == L'\\' || w[2] == L'/');
    bool hasFn = !tok.quoted && colon != std::wstring::npos && colon > 0 && !driveLike;
    if (hasFn) {
        /* 函数名 = ASCII 字母开头, 后面允许字母/数字/连字符。官方 1.5 的主拼写大量带
           连字符 (date-modified: / name-length: / child-file: / full-path:), 旧判据
           "冒号前必须全是字母" 把它们整条当成裸词去搜文件名, 于是官方主拼写一条都不中,
           只有 dm: 这类无连字符别名能用。中文词里带冒号的仍按裸词处理 (首字符非 ASCII 字母)。 */
        const wchar_t c0 = w[0];
        if (!((c0 >= L'a' && c0 <= L'z') || (c0 >= L'A' && c0 <= L'Z'))) hasFn = false;
        for (size_t i = 1; hasFn && i < colon; ++i) {
            const wchar_t c = w[i];
            const bool ok = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                            (c >= L'0' && c <= L'9') || c == L'-' || c == L'_';
            if (!ok) hasFn = false;
        }
    }
    std::wstring fn, val;
    std::vector<unsigned char> valQuotes;
    if (hasFn) {
        /* 连字符与下划线不是语义的一部分: 官方 date-modified: 与别名 datemodified: 同义,
           归一掉免得每个函数都要写两种拼法。 */
        const std::wstring raw = EvLower(w.substr(0, colon));
        for (wchar_t c : raw) if (c != L'-' && c != L'_') fn += c;
        val = w.substr(colon + 1);
        valQuotes.assign(tok.quotes.begin() + (ptrdiff_t)(colon + 1), tok.quotes.end());
    }

    /* 全局开关 (`case:` / `matchpath:` / `regex:` …) 已在 EvTranslate 的预处理里
       统一摘掉并写进 State, 这里不再有第二套口径。 */

    /* ---- 类型过滤 ----
       官方 1.4 语法里 `file:` / `folder:` 是「只列文件 / 只列文件夹」修饰符, 不是名称函数:
       `file:` 空值 = IsDir = 0 (查询末尾常挂一个只想看文件), 带值 = 只对该类型匹配名称。
       之前把 `file:` 当名称函数、空值还生成 `FName ILIKE '%%'` 恒真式, 语义完全不对。 */
    if (hasFn && (fn == L"folders" || fn == L"folderonly" || fn == L"dirs")) return "IsDir = 1";
    if (hasFn && (fn == L"files" || fn == L"fileonly")) return "IsDir = 0";
    /* empty: 官方 = "Matches folders that contain no files or subfolders"，**只指文件夹**。
       引擎里文件行的 TreeItemCount 也恒 0，所以光写 TreeItemCount=0 会把全部 389 万个
       文件一起算进来（实测 404 万条 vs 正确的 15.8 万条）。必须先收到 IsDir=1 上，
       这也符合引擎对子项计数列的口径：先用 IsDir 收窄再拿计数做条件。 */
    if (hasFn && fn == L"empty") return "(IsDir = 1 AND TreeItemCount = 0)";
    /* `file:词` / `folder:词` = IsDir 收窄 + 名称条件。名称条件可能已经进了原生段
       (NameTerm 回空串 = 它不负责写 SQL 了), 这时这里只留 IsDir, 不能拼出 `AND )`。 */
    if (hasFn && fn == L"file") {
        if (val.empty()) return "IsDir = 0";
        const std::string inner = NameTerm(val, valQuotes, st, frags);
        return inner.empty() ? std::string("IsDir = 0") : "(IsDir = 0 AND " + inner + ")";
    }
    if (hasFn && fn == L"folder") {
        if (val.empty()) return "IsDir = 1";
        const std::string inner = NameTerm(val, valQuotes, st, frags);
        return inner.empty() ? std::string("IsDir = 1") : "(IsDir = 1 AND " + inner + ")";
    }

    /* ---- 1.5 的类型宏 (audio: / video: / image: / doc: / exe: / zip:) ----
       展开成预设扩展名集合, 与 7 个内置过滤器**共用同一张 FILTER_EXTS 表**。
       它们是"只要这一类"的修饰符, 不带值; 带了值就是读不懂, 明确跳过而不是猜成名称匹配。 */
    if (hasFn && val.empty()) {
        const char* exts = NULL;
        if      (fn == L"audio" || fn == L"sound")        exts = FILTER_EXTS[EVERYTHING_IPC_FILTER_AUDIO];
        else if (fn == L"video")                          exts = FILTER_EXTS[EVERYTHING_IPC_FILTER_VIDEO];
        else if (fn == L"image" || fn == L"picture" || fn == L"pic") exts = FILTER_EXTS[EVERYTHING_IPC_FILTER_PICTURE];
        else if (fn == L"doc" || fn == L"document")       exts = FILTER_EXTS[EVERYTHING_IPC_FILTER_DOCUMENT];
        else if (fn == L"exe" || fn == L"executable" || fn == L"program") exts = FILTER_EXTS[EVERYTHING_IPC_FILTER_EXECUTABLE];
        else if (fn == L"zip" || fn == L"compressed" || fn == L"archive") exts = FILTER_EXTS[EVERYTHING_IPC_FILTER_COMPRESSED];
        if (exts) return ExtSetClause(exts);
    }

    /* `ext:` 空值有官方语义: "ext: = matches files with no extension" (官方原文;
       目录的 Ext 列也是空串, 与说明.md 限制 24 三边一致)。不能落进通用空值跳过 ——
       那会把条件整个丢掉, 等于没筛。 */
    if (hasFn && val.empty() && (fn == L"ext" || fn == L"extension")) return "Ext = ''";
    /* 其余空值函数不带条件: 明确跳过并记日志, 别生成恒真式, 更别在 wholeword
       模式下退化成「只匹配空名」把结果全过滤掉。 */
    if (hasFn && val.empty()) { Skip(st, w + L"(空值)"); return ""; }

    /* ---- 条件函数 ---- */
    if (hasFn) {
        if (fn == L"fn" || fn == L"name" || fn == L"wfn" || fn == L"wildcards" || fn == L"wildcard")
            return NameTerm(val, valQuotes, st, frags);
        if (fn == L"path")
            return PathTerm(val, *st, false);             /* 官方 = 路径包含 (不是前缀锚定) */
        if (fn == L"folderpath" || fn == L"infolder" || fn == L"inpath")
            return PathTerm(val, *st, true);              /* 整棵子树: 名称里没有这个词, 不预筛 */
        if (fn == L"parent" || fn == L"parentpath")
            return ParentTerm(val, *st);
        if (fn == L"depth" || fn == L"parentcount") return DepthTerm(val, st);
        if (fn == L"childcount") return ChildCountTerm(val, st);
        if (fn == L"child")        return ChildTerm(val, valQuotes, -1, st);
        if (fn == L"childfile")    return ChildTerm(val, valQuotes, 0, st);
        if (fn == L"childfolder")  return ChildTerm(val, valQuotes, 1, st);
        if (fn == L"ext" || fn == L"exts" || fn == L"extension") return ExtTerm(val, *st, frags);
        if (fn == L"size") return SizeTerm(val, st);
        if (fn == L"dm" || fn == L"datemodified" || fn == L"modified" || fn == L"mtime" || fn == L"datemodify")
            return DateTerm("ModTime", val, st);
        if (fn == L"dc" || fn == L"datecreated" || fn == L"created" || fn == L"ctime")
            return DateTerm("CreateTime", val, st);
        if (fn == L"da" || fn == L"dateaccessed" || fn == L"accessed" || fn == L"atime")
            return DateTerm("AccessTime", val, st);
        if (fn == L"regex" || fn == L"re") {
            if (PushNativeRegex(st, U8(val), st->matchPath)) return "";
            return RegexMatch(st->matchPath ? "Path" : "FName", U8(val), st->matchCase);
        }
        if (fn == L"content" || fn == L"ansicontent" || fn == L"utf8content" || fn == L"utf16content")
            return ColMatch("FileContent", "%" + EvSqlLike(U8(val), false) + "%", st->matchCase);
        if (fn == L"attrib" || fn == L"attributes" || fn == L"attr") return AttrTerm(val, st);
        /* FileType 是中文分类名, 用子串匹配 (`type:视频` / `type:办公` 都认; 通配符照旧);
           原来是无通配的等值 ILIKE, 实际只有"分类名一字不差"才命中。 */
        if (fn == L"type") {
            const std::string tv = EvSqlLike(U8(val), true);
            return ColMatch("FileType", "%" + tv + "%", st->matchCase);
        }
        /* RootDir 的取值形如 'C:' (大写、不带反斜杠)。原先是等值匹配, `root:c` 永远不命中;
           这里剥掉尾部斜杠后按前缀匹配, `root:c` / `root:C:` 都能命中 C: 盘。 */
        if (fn == L"root" || fn == L"drive" || fn == L"rootname") {
            /* 官方 root: 裸写 = "Matches files and folders that are roots / Root files
               and folders have no parent folder" —— 只要盘符根自身。引擎 Depth 列同口径
               (盘符根自身=0), 直接等值; 带值才落到 RootDir 前缀 (盘符过滤)。 */
            std::wstring rv = val;
            while (!rv.empty() && (rv.back() == L'\\' || rv.back() == L'/')) rv.pop_back();
            if (rv.empty()) {
                if (fn == L"root") return "Depth = 0";
                Skip(st, w + L"(空根)");
                return "";
            }
            const std::string ru = EvSqlLike(U8(rv), true);
            return ColMatch("RootDir", HasWild(rv) ? ("%" + ru + "%") : (ru + "%"), st->matchCase);
        }
        /* length: 官方 (别名 duration:) = **媒体时长**, 不是名字长度。索引没有时长列,
           所以明确跳过 + 进诊断, 绝不用 LENGTH(FName) 顶替 —— 那会把 `length:>1hour`
           答成"名字超过 5 个字符", 用户看到的是一堆不相干的文件。
           名字长度的官方拼写是 name-length: (别名 namelen:); len: 是本插件一直提供的
           本地简写, 保留并归到同一档。 */
        if (fn == L"length" || fn == L"duration") {
            Skip(st, L"length:媒体时长(索引无时长列)");
            return "";
        }
        if (fn == L"len" || fn == L"namelength" || fn == L"namelen") return LengthTerm(val, st);
        /* 官方 1.5 的整路径/父名/主文件名: 都是"包含指定文本", 引擎有现成列。
           主文件名是完整文件名的前缀, 所以 stem 能报预筛段; fullpath / parentname 约束的
           是路径与父目录名, 完整文件名里未必出现 → 不报。 */
        if (fn == L"fullpath")     return ColMatch("Path", "%" + EvSqlLike(U8(EvNormalizeSeps(val)), true) + "%", st->matchCase);
        if (fn == L"parentname")   return ColMatch("ParentName", "%" + EvSqlLike(U8(val), true) + "%", st->matchCase);
        if (fn == L"stem") {
            PushLongest(frags, val);
            return ColMatch("FNameNoExt", "%" + EvSqlLike(U8(val), true) + "%", st->matchCase);
        }
        if (fn == L"startwith" || fn == L"startswith") {
            PushLongest(frags, val);
            return ColMatch("FName", EvSqlLike(U8(val), false) + "%", st->matchCase);
        }
        if (fn == L"endwith" || fn == L"endswith") {
            PushLongest(frags, val);
            return ColMatch("FName", "%" + EvSqlLike(U8(val), false), st->matchCase);
        }
        /* 不认得的函数 = 明确跳过的条件, 绝不用别的写法硬凑 (见文件头口径 2) */
        Skip(st, w);
        return "";
    }

    /* ---- 裸词 ---- */
    return NameTerm(w, tok.quotes, st, frags);
}

/* ==================== 语法 (递归下降) ==================== */

struct Parser {
    const std::vector<Token>* toks = nullptr;
    size_t                    pos  = 0;
    State*                    st   = nullptr;
    bool                      bad  = false;

    /* 每个子表达式一边攒 SQL, 一边攒它的预筛片段集 (合取/析取的合成规则见 AndFrags/OrFrags) */
    struct Node { std::string sql; Frags frags; };

    const Token* Peek() const { return pos < toks->size() ? &(*toks)[pos] : nullptr; }
    bool OperandStart(const Token* t) const {
        return t && (t->kind == TK_WORD || t->kind == TK_NOT || t->kind == TK_LP);
    }

    Node ParseUnary() {
        const Token* t = Peek();
        while (t && t->kind == TK_SEP) { ++pos; t = Peek(); }
        if (!t) { bad = true; return Node(); }
        if (t->kind == TK_NOT) {
            ++pos;
            /* 取反的 operand 强制留在 SQL: 原生段只会"多给", 表达不了"排除"。
               取反也不承诺任何名字段: "不含 foo 的行" 可以是任意文件名。 */
            st->sqlOnly++;
            const Node inner = ParseUnary();
            st->sqlOnly--;
            return inner.sql.empty() ? Node() : Node{ "NOT (" + inner.sql + ")", Frags() };
        }
        if (t->kind == TK_LP) {
            ++pos;
            Node inner = ParseExpr();
            const Token* close = Peek();
            if (close && close->kind == TK_RP) ++pos;
            else bad = true;
            if (inner.sql.empty()) inner.frags.clear();
            return inner.sql.empty() ? inner : Node{ "(" + inner.sql + ")", inner.frags };
        }
        if (t->kind == TK_WORD) {
            ++pos;
            Node n;
            n.sql = Term(*t, st, &n.frags);
            if (n.sql.empty()) n.frags.clear();
            return n;
        }
        bad = true;
        return Node();
    }

    Node ParseAnd() {
        Node a = ParseUnary();
        for (;;) {
            const Token* t = Peek();
            while (t && t->kind == TK_SEP) { ++pos; t = Peek(); }
            if (!OperandStart(t)) break;
            const Node b = ParseUnary();
            if (b.sql.empty()) continue;
            a.sql = a.sql.empty() ? b.sql : "(" + a.sql + " AND " + b.sql + ")";
            a.frags = AndFrags(a.frags, b.frags);
        }
        return a;
    }

    Node ParseOr() {
        Node a = ParseAnd();
        for (;;) {
            const Token* t = Peek();
            if (!t || t->kind != TK_OR) break;
            ++pos;
            while ((t = Peek()) && t->kind == TK_SEP) ++pos;
            const Node b = ParseAnd();
            if (b.sql.empty()) continue;
            a.sql = a.sql.empty() ? b.sql : "(" + a.sql + " OR " + b.sql + ")";
            a.frags = OrFrags(a.frags, b.frags);
        }
        return a;
    }

    Node ParseExpr() { return ParseOr(); }
};

}  /* namespace */

/* ==================== 对外入口 ==================== */

EvSql EvTranslate(const std::wstring& query, const EvTranslateCtx& ctx) {
    EvSql out;
    State st;
    const DWORD flags = ctx.ipcFlags;
    st.matchCase = (flags & EVERYTHING_IPC_MATCHCASE) != 0;
    st.matchPath = (flags & EVERYTHING_IPC_MATCHPATH) != 0;
    st.regexMode = (flags & EVERYTHING_IPC_REGEX) != 0;
    st.wholeWord = (flags & EVERYTHING_IPC_MATCHWHOLEWORD) != 0;
    st.prefix    = (flags & EVERYTHING_IPC_MATCHPREFIX) != 0;
    st.suffix    = (flags & EVERYTHING_IPC_MATCHSUFFIX) != 0;
    st.fields    = ctx.fields;
    /* 变音符号/忽略标点/忽略空白需要文本归一化函数, 引擎 SQL 没有 —— 明确记下,
       不用近似写法假装支持 (1.4 客户端本来也不会带这些标志)。 */
    if (flags & (EVERYTHING_IPC_MATCHDIACRITICS | EVERYTHING_IPC_IGNOREPUNCTUATION | EVERYTHING_IPC_IGNOREWHITESPACE))
        Skip(&st, L"1.5 文本归一化标志(引擎不支持)");

    std::vector<Token> toks = Lex(query);

    /* 开关可能在串中任意位置, 先摘出来统一应用 (该协议 里它们也是全局的)。
       摘掉后 token 流里不留下它们, 免得被当成 AND 的一个空条件。 */
    std::vector<Token> kept;
    for (const Token& t : toks) {
        bool isSwitch = false;
        if (t.kind == TK_WORD && !t.quoted && !t.valueQuoted) {
            const size_t c = t.text.find(L':');
            if (c != std::wstring::npos && c > 0) {
                /* 连字符/下划线不参与开关名 (与 Term 的函数名归一同一套): 官方 1.5 主拼写
                   大量带连字符 (no-case: / whole-words: / match-path:), 1.4 只有紧凑拼写,
                   两套都得认 —— 旧版 1.5 拼写整条落进"读不懂的函数"。 */
                std::wstring fn;
                for (wchar_t ch : EvLower(t.text.substr(0, c)))
                    if (ch != L'-' && ch != L'_') fn += ch;
                const std::wstring v  = t.text.substr(c + 1);
                isSwitch = (v.empty() || v == L"1" || v == L"0") &&
                    (fn == L"case" || fn == L"nocase" || fn == L"matchpath" || fn == L"nomatchpath" ||
                     fn == L"path" ||                                /* 1.5 的 path: 修饰符 = 匹配路径开关 */
                     fn == L"regex" || fn == L"noregex" ||
                     fn == L"wholeword" || fn == L"nowholeword" || fn == L"ww" ||
                     fn == L"prefix" || fn == L"noprefix" || fn == L"suffix" || fn == L"nosuffix" ||
                     fn == L"wholefilename" || fn == L"wfn" || fn == L"whole" || fn == L"entire" ||
                     fn == L"diacritics" || fn == L"matchdiacritics");
                if (isSwitch) {
                    const bool on = v != L"0";
                    if (fn == L"case")                                        st.matchCase = on;
                    else if (fn == L"nocase")                                 st.matchCase = !on;
                    else if (fn == L"matchpath" || fn == L"path")             st.matchPath = on;
                    else if (fn == L"nomatchpath")                            st.matchPath = !on;
                    else if (fn == L"regex")                                  st.regexMode = on;
                    else if (fn == L"noregex")                                st.regexMode = !on;
                    else if (fn == L"wholeword" || fn == L"ww")               st.wholeWord = on;
                    else if (fn == L"nowholeword")                            st.wholeWord = !on;
                    else if (fn == L"prefix")                                 st.prefix    = on;
                    else if (fn == L"noprefix")                               st.prefix    = !on;
                    else if (fn == L"suffix")                                 st.suffix    = on;
                    else if (fn == L"nosuffix")                               st.suffix    = !on;
                    /* whole-filename (官方别名 whole:/wfn:/entire:) = 整名等值 → 两头锚定;
                       关掉时两头同时放开 */
                    else if (fn == L"wholefilename" || fn == L"wfn" ||
                             fn == L"whole" || fn == L"entire")               st.prefix = st.suffix = on;
                    else if (fn == L"diacritics" || fn == L"matchdiacritics") Skip(&st, t.text);
                }
            }
        }
        if (!isSwitch) kept.push_back(t);
    }

    /* 开关是被"挖"走的: `regex:1 ^a.*\.exe$` 挖掉 `regex:1` 之后, 原来的位置上
       留下一个孤立 SEP -> [SEP][词]。ParseUnary 见到 SEP 会直接判"语法读不懂",
       于是整条查询回空 (表现为 `regex: 正则` / `prefix: 前缀` 一条都搜不到)。
       先把两端的分隔符剪掉; 中间的分隔语义不动。 */
    while (!kept.empty() && kept.front().kind == TK_SEP) kept.erase(kept.begin());
    while (!kept.empty() && kept.back().kind  == TK_SEP) kept.pop_back();

    /* 多重搜索链是**逐段 AND**, 表达不了析取: 带 `|` 的查询整条留在 SQL (那条路上还有
       preFilter 可以收窄, 见下面)。判据看摘掉开关之后的 token 流, 引号内的 `|` 不会
       被 Lex 切成 TK_OR, 所以不会误伤 `"a|b"` 这种字面词。 */
    for (const Token& t : kept) {
        if (t.kind == TK_OR) { st.nativeOk = false; break; }
    }

    std::string where;
    Frags frags;
    if (!kept.empty()) {
        Parser p;
        p.toks = &kept;
        p.st = &st;
        const Parser::Node n = p.ParseExpr();
        where = n.sql;
        frags = n.frags;
        if (p.Peek() != nullptr) p.bad = true;   /* 有多余的 ) / | */
        if (p.bad) return out;                   /* ok 保持 false */
    }

    const std::string filter = FilterClause(ctx.filter, &st);
    if (!filter.empty()) where = where.empty() ? filter : "(" + where + ") AND " + filter;

    /* where 为空的两种情形要分开:
       ① 整串没词, 或只有 `*` 这种恒真词 = 该协议的"全部索引" → **不带 WHERE**
          (实测 462 万行: 带 `WHERE FName LIKE '%'` 要 50ms, 不带 25ms —— 恒真式让引擎
           白做一遍逐行比较)
       ② 有词却一个条件都没翻出来 (全是不认得的语法) → ok=false, 服务回空结果, 不猜

       `kept` 为空时**绝不能进解析器**: ParseUnary 对空 token 流会置 bad, 于是
       整条查询被判成"语法读不懂", 对方看到的就是"清空搜索框后一条都不剩"。 */
    if (where.empty() && !kept.empty() && !st.trivial && st.native.empty()) return out;
    if (ctx.cfg.excludeHidden)
        where = where.empty() ? "Fattr !~ '[SH]'" : "(" + where + ") AND Fattr !~ '[SH]'";

    out.sql = where.empty() ? std::string("SELECT * FROM alltable")
                           : std::string("SELECT * FROM alltable WHERE ") + where;
    out.onlyAll = where.empty();
    out.native = st.native;

    /* 两条路互斥: 文本条件已经由原生段负责了, 就不要再叠一层"预筛 + 整条 SQL 精筛"
       (那等于把同一个条件跑两遍)。带 `|` 的查询走不到原生段这一路, 用 preFilter 收窄。 */
    if (out.native.empty() && !frags.empty() && frags.size() <= 16) {
        std::string pat = "(?i)(?:";
        bool tooLong = false;
        for (size_t i = 0; i < frags.size(); ++i) {
            const std::string e = RegexEscape(U8(frags[i]));
            if (pat.size() + e.size() > 512) { tooLong = true; break; }
            if (i) pat += "|";
            pat += e;
        }
        pat += ")";
        if (!tooLong) out.preFilter = pat;
    }

    /* 本插件不改结果顺序: 不生成 ORDER BY、不改引擎排序字段、不做"文件夹优先"前置。
       对方请求的排序号/排序数组只进诊断与回包占位值, 不参与查询。 */

    out.terms = st.terms;
    out.ok = true;
    for (const std::wstring& s : st.skipped) {
        if (!out.skipped.empty()) out.skipped += "; ";
        out.skipped += U8(s);
        if (out.skipped.size() > 400) break;
    }
    return out;
}
