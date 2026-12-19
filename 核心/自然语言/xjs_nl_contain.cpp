#include "xjs_nl_crt.h"
/* xjs_nl_contain.cpp — `@包含:` 的"内层说法"解析: 切"或"分支、"和"段 + 每段的个数
 *
 * 契约见 xjs_nl.h。两个消费者共用这一份:
 *   ① `@一句话:` 拆句器 (XjsAiTryContain): 剥掉主语前缀与标记词之后, 得知道剩下的这截能不能成立;
 *   ② 宿主 (XjsContainLua): 把每段的"主体 + 个数"编成 Lua 计数判定。
 * 分开各写一份就会像时间动词那样漂 (那边靠注释约定同步, 这里不重蹈)。
 *
 * 组合语义 (2026-10-20 用户口径"各种姿势的问法都要考虑到"):
 *   先按 `或者/或是/还是/或` 切**分支**, 每个分支里再按 `以及/并且/和/与/及/，` 切**段**;
 *   优先级按常规 = 和紧、或松: `图片和文档或视频` = (图片 ∧ 文档) ∨ 视频。
 *   分支之间 OR、段之间 AND —— `三个视频或者4个快捷方式` = 视频≥3 或 快捷方式≥4。
 *
 * 个数语义:
 *   裸个数 (`3个视频` / `视频3个` / `三个视频`) = **至少** n 个 (搜索里"有3个视频"通常是"不少于")；
 *   要精确写 `正好/恰好/刚好/只有`; 上界写 `不超过/最多/至多/少于/不到/小于/…以下/…以内`;
 *   下界写 `至少/最少/不少于/超过/多于/大于/…以上` (`以上/及以上` 含本数, `超过/多于/大于` 不含)。
 *   中文数字走 XjsNlCnNum (`三个` / `二十个` 都认)。单位收 个/份/张/部/首/集/篇/本/条/款 这几个
 *   —— 再宽就会把"3小时"这类时间说法抢进来。
 *   量词可省: `500文件` / `500文件以上` = 500 个文件 (后面的类型词本身就是计数对象);
 *   区间 (`2到5个视频` / `2个视频以上5个视频以下`) = **两段同主体** (下界 >= lo、上界 <= hi) ——
 *   宿主一段一个计数器、段间 AND, 所以两段就是区间本身 (见 XjsNlContainTakeRange);
 *   反序 (`5到2个`) 与两侧主体不同 = 回假, 不折成外包络也不给空集;
 *   模糊量 `很多/许多/大量/好多/一大堆` = **至少 10 个**; `几个/一些/有些/若干` = **至少 2 个**
 *   (固定阈值, 计数没有相对基准)。
 *
 * 否定式 (2026-10-20 用户实锤 `只要没有视频和文档的文件夹`):
 *   句首 `没有` / `不含` = 后面每一类都必须是 **0 个**。口语里 `没有A和B` 与 `没有A或B`
 *   都指"两样都没有", 所以 `或` 的分支在否定下塌成同一组 AND (不读成"不同时具备")。
 *   **每段也能各带 `有/没有` 标记**, 用 `但是/但` 连接时否定只到那一半:
 *   `没有文件夹但是有视频` = 子目录 0 个 **且** 视频至少 1 个 (2026-10-20 用户实锤)。
 *   `没有5个视频` 这类**带个数的否定**暂不支持 (该说"少于5个"), 整段回假报红字。 */
#include "xjs_nl.h"
#include <cwchar>
#include <cwctype>
#include <map>         /* 候选集统计 (模块独立: 不经主程序的头间接获得) */

/* "每个…" = 对**上一段**的附加说明 (`5个文件,每个文件体积大于5M`): 条件并到上一组同一个子项上,
   计数仍算上一组的。出现在段首时也当分隔词吃掉 —— 于是逗号写与不写都成立 */
static const wchar_t* const XJS_NL_CONTAIN_EACH[] = {
    L"每一个", L"每个文件", L"每个子项", L"每一项", L"每一份", L"每份", L"每张", L"每项", L"每个", NULL
};
bool XjsNlContainIsEach(const std::wstring& raw) {
    const std::wstring t = XjsNlTrim(raw);
    for (const wchar_t* const* p = XJS_NL_CONTAIN_EACH; *p; p++) {
        const size_t n = wcslen(*p);
        /* 整句就是这个附加说明词 (`每个`) 也算 —— 它是半句话, 不该被别的档收走 */
        if (t.size() >= n && _wcsnicmp(t.c_str(), *p, n) == 0) return true;
    }
    return false;
}
/* 整串/每段的否定词。**只此一份** —— wholeNeg、段首否定、段中否定分隔
   三处共用, 别再各抄一张 (`不包含/不带` 曾因只存在于其中一处而整族读不懂, 2026-10-21 审计)。
   表序不再承担正确性 (下面的 NegAt 取最长命中) */
static const wchar_t* const XJS_NL_CONTAIN_NEG[] = {
    L"既不含", L"也不含", L"不包含", L"不含有", L"不带", L"既没有", L"也没有", L"没有", L"不含",
    /* `缺视频的文件夹` 的 `缺` = 没有 (2026-10-25 语料: `没有视频的文件夹` 绿而这个同义词红)。
       `缺少/缺失/缺乏` 是同义的成词写法, 2026-11-05 审计补 —— 此前 `缺少视频的文件` 只剥掉
       一个 `缺`, 剩 `少视频` 当主体 (cmp=正好0个), 另一半落 NAME[缺少] 恒空假条件。
       同轮加的 `没有一` 删掉: 它想认的 `没有一个视频` 早由 flush 里的取数闸认掉了
       (见 `pc==1 && pn==1` 那条), 留着反而把主体劈成 `个视频` */
    L"缺少", L"缺失", L"缺乏", L"缺", NULL
};
/* 在 text[i] 处量一个否定词 = 回它占几个字 (0 = 这里不是否定词)。
   **取最长命中** (2026-11-05 口径"表驱动词组一律取最长命中", 与 `XjsNlStripTailPleasure`
   同一条路): 原来是按数组序第一个命中, 于是加在 `没有` 后面的 `没有一` 成了永远轮不到的死条目
   —— 写词的人按那条口径以为不必记表序, 实际还在踩。长词在前不再靠手写。
   裸单字 `缺` 要过词首闸: 缺陷/缺点/缺席/缺漏 里的 `缺` 是名词首字, 吃掉就把主体砍头
   (`包含视频和缺陷图片的文件夹` 曾从中间劈成 `视频和` + 否定段`陷图片`) —— 与 `有` 的
   XJS_AI_HAVE_WORD 同一类坑, 同一类解法 */
static size_t XjsNlContainNegAt(const std::wstring& text, size_t i) {
    size_t best = 0;
    for (const wchar_t* const* p = XJS_NL_CONTAIN_NEG; *p; p++) {
        const size_t n = wcslen(*p);
        if (n <= best) continue;                      /* 已经有更长的命中, 短的不算 */
        if (text.compare(i, n, *p) != 0) continue;
        if (n == 1 && i + 1 < text.size()) {
            const wchar_t nx = text[i + 1];
            if (nx == L'陷' || nx == L'点' || nx == L'席' || nx == L'漏' || nx == L'少' ||
                nx == L'乏' || nx == L'失' || nx == L'口') continue;
        }
        best = n;
    }
    return best;
}
/* "或"分支的分隔 (长词在前)。**先切或、再切和** = 常规优先级 (和紧、或松):
   `图片和文档或视频` = (图片 ∧ 文档) ∨ 视频 */
static const wchar_t* const XJS_NL_CONTAIN_OR[] = {
    L"或者", L"或是", L"还是", L"或", NULL
};
/* "和"分隔 (长词在前: `以及` 先于 `及`)。段内不再收 `或` —— 它已经在上面按分支切掉了；
   扩展名档自己的并集写法 (`图片、pdf` 的顿号) 仍留在段内, 由它自己解析。
   `也有/又有/也/又/还` 同属 AND (2026-10-20 用户实锤 `有视频也有图片的文件夹`) */
static const wchar_t* const XJS_NL_CONTAIN_AND[] = {
    L"以及", L"并且", L"而且", L"还有", L"同时", L"但是", L"也有", L"又有",
    L"和", L"与", L"及", L"但", L"也", L"又", L"还", L"跟",
    L"+", L"＋",                    /* `有文件+目录` = 两样都得有 (2026-10-20 用户实锤) */
    /* 顿号 = 并列: `没有视频、没有文档` 每段各带否定, 不切开就把两样粘成一个主体
       (主体解析必失败 → 整句读不懂)。与扩展名档的"任一"不冲突: 那边是同一颗里的并集,
       这里是包含档分段 (2026-10-20 审计) */
    L"、",
    L"，", L",", L"；", L";", NULL
};
/* 个数单位 (只收容器/计数单位; 不收 小时/天/年 这类时间单位) */
static const wchar_t* const XJS_NL_CONTAIN_UNIT[] = {
    L"个", L"份", L"张", L"部", L"首", L"集", L"篇", L"本", L"条", L"款", NULL
};
/* 句尾否定 (`一个文件都没有` / `连一个文件都没有`): 与 `没有X` 同义。
   整句扫描层与 @一句话 形状闸共用这一份, 别再各抄一张 */
static const wchar_t* const XJS_NL_CONTAIN_TNEG[] = {
    L"都没有了", L"都没有", L"都没", L"也不含有", L"也不含", NULL
};
/* 模糊量 (`很多文件` / `有些视频`): 计数没有相对基准 (不像大小有字节数), 只能是固定阈值
   —— `很多` 一族 = 至少 10 个; `几个/一些/有些/若干` = 至少 2 个。改口径只动这张表。
   提到文件作用域 = 段首剥 `有` 前要先认它 (`有些` 不能被 `有` 吃掉), 见 flush。 */
static const struct { const wchar_t* w; long long n; } XJS_NL_CONTAIN_VAGUE[] = {
    { L"好几十", 20 }, { L"好几百", 100 },
    /* `大几十个文件` 的大 = 程度加强 (不收则 `大` 被尺寸档读成 ≥100MB 又多一颗假条件,
       2026-10-25 语料); 阈值取 30 —— 比 `好几十`(20) 更强一档 */
    { L"大几十", 30 },
    /* `几百个文件` / `几十个文档`: `好几百/好几十` 在表里而裸写法不在 —— 裸写走不到模糊量那条路,
       整句被扩展名档当"所有文件"接走 (与 `三个视频` 落 CONTAIN 不同口径, 2026-10-23 实测) */
    { L"几百", 100 }, { L"三四十", 30 }, { L"五六十", 50 }, { L"七八十", 70 },
    { L"一大堆", 10 }, { L"很多", 10 }, { L"许多", 10 }, { L"大量", 10 }, { L"好多", 10 },
    { L"大批量", 10 }, { L"大批", 10 }, { L"成堆", 10 }, { L"不少", 10 },
    /* `一堆图片的文件夹`: `一大堆` 在表里而裸 `一堆` 不在, 于是 `一` 被当个数 (n=1)、`堆` 留在
       主体里 → `{堆图片;cmp=1;n=1}` 恒空且无红字 (2026-10-23 实测)。同族的 `一叠/一摞/一批/一帮`
       一起收 —— 它们都是"很多"的口语集合量, 不是"1 个"。 */
    { L"一堆", 10 }, { L"一叠", 10 }, { L"一摞", 10 }, { L"一批", 10 }, { L"一帮", 10 }, { L"一串", 10 },
    { L"塞满了", 10 }, { L"堆满了", 10 }, { L"满是", 10 }, { L"塞满", 10 }, { L"堆满", 10 },
    /* `装满了图片的文件夹` 与 塞满了/堆满了 同族 (缺它时整句红字, 2026-10-24 语料) */
    { L"装满了", 10 }, { L"装满", 10 },
    { L"上千", 1000 }, { L"数千", 1000 }, { L"成千上万", 1000 }, { L"成千", 1000 },
    /* `几千个文件` 曾被量词剥除整体吃掉 → EXT(文件) = 静默丢条件; `好几千/几万/好几万/万把/
       千把/百把` 同族 (2026-10-25 语料: 上千/几百 都绿而这几条红/丢条件, 与 XJS_AI_COUNT_MAGN 同轮) */
    { L"好几千", 1000 }, { L"几千", 1000 }, { L"好几万", 10000 }, { L"几万", 10000 },
    { L"万把", 10000 }, { L"千把", 1000 }, { L"百把", 100 },
    { L"上百", 100 }, { L"数百", 100 }, { L"成百", 100 },
    { L"千来个", 1000 }, { L"百来个", 100 }, { L"十来个", 10 },
    { L"十几", 10 }, { L"几十", 10 },
    /* `十好几个文件夹` 的 `十好几` = 十几 的强调形 (不收则 `十` 被尺寸档读成 10 字节, 2026-10-25) */
    { L"十好几", 10 },
    { L"好些个", 2 }, { L"好些", 2 }, { L"好几个", 2 },
    { L"几个", 2 }, { L"一些", 2 }, { L"有些", 2 }, { L"若干", 2 }, { L"数个", 2 }, { L"多个", 2 },
    { NULL, 0 }
};
/* 疑问量词 (`有多少视频` / `里面多少个文件`): 与上面那张表同族但**没有阈值** —— 它问的就是那个数,
   猜一个数当阈值就是改条件。所以它不进 VAGUE (那里每条都得给 n), 单独一张表:
   `@一句话` 把它认成 `@统计:` (数出来、建一列), `@包含:` 直接红字 (那颗只有阈值可落)。
   长词在前: `多少个` 先于 `多少`, 否则剥剩 `个视频` (主体成了"个视频"的子项)。
   带 `有` 的两条是给 `@一句话` 句首用的 (那句还没人剥标记词); 包含档切段里 `有` 早被标记词表剥掉,
   到这儿只剩 `多少X` —— 两种写法都得认, 否则 `有多少视频` 与 `多少视频` 一个落统计一个成垃圾 */
static const wchar_t* const XJS_NL_CONTAIN_ASK[] = {
    L"有多少个", L"有多少", L"多少个", L"多少",
    /* `一共几首伴奏` / `总共有多少视频`: "一共/总共/共" 打头的 几/多少 = 明确在问总数
       (没有这个前缀的 `有几个` = "至少 2 个"的既有口径, 不动 —— 2026-10-30 十万句语料
       数量统计方向整族问句红字) */
    L"一共有几个", L"一共有多少个", L"一共有多少", L"总共几个", L"总共有多少个",
    L"总共有多少", L"共有几个", L"共有多少个", L"共有多少", L"一共几个", L"一共几",
    L"总共几", NULL
};
/* 串尾的**数法标签** = 计数那一族 + 求和那一族，**一张表两个消费点**：包含/统计切段按它决定
   这一段是"数几个"还是"加起来多大"，拆句器认 `按视频数量排序` / `按视频总大小排序` 点名的那一列
   也按它剥标签。各抄一张迟早一个认得、另一个不认（列就排不上）。
   **长词在前**（`的总大小` 先于 `总大小`，`的数量` 先于 `数量`）—— 这是尾缀匹配，短的先中会把
   `的` 留在主体里。求和的说法来自 2026-10-22 用户口径"再加一种列（求和）"；刻意**不收**
   `大小之和` / `体积之和` 那一族 —— `和` 是本文件的 AND 分段词，切段先把它劈开，轮到后缀时串已经是
   `视频大小` + `之` 两段（实测 `统计视频大小之和` 就是这么散的），要写就说"总大小"。 */
static const struct { const wchar_t* w; int kind; } XJS_NL_CONTAIN_LABELS[] = {
    { L"的总大小", XJS_NLSTAT_SUMSIZE }, { L"的总体积", XJS_NLSTAT_SUMSIZE }, { L"的总尺寸", XJS_NLSTAT_SUMSIZE },
    { L"总大小", XJS_NLSTAT_SUMSIZE }, { L"总体积", XJS_NLSTAT_SUMSIZE }, { L"总尺寸", XJS_NLSTAT_SUMSIZE },
    /* 问"一共有多大"的口语谓语 (2026-11-03 十万句语料: `视频总共多大` / `工资表加起来多大` 整族
       红字，而 `视频的总大小` 一直是绿的 —— 同一意思两种写法必须同结果)。
       **长词在前**同上条口径 (`的总共多大` 先于 `总共多大`) */
    { L"的总共多大", XJS_NLSTAT_SUMSIZE }, { L"总共多大", XJS_NLSTAT_SUMSIZE },
    { L"加起来多大", XJS_NLSTAT_SUMSIZE }, { L"合起来多大", XJS_NLSTAT_SUMSIZE },
    { L"一共多大", XJS_NLSTAT_SUMSIZE }, { L"占多大地方", XJS_NLSTAT_SUMSIZE },
    { L"占了多大", XJS_NLSTAT_SUMSIZE }, { L"总共占多大", XJS_NLSTAT_SUMSIZE },
    { L"的数量", XJS_NLSTAT_COUNT }, { L"的个数", XJS_NLSTAT_COUNT }, { L"的数目", XJS_NLSTAT_COUNT },
    { L"的条数", XJS_NLSTAT_COUNT }, { L"的项数", XJS_NLSTAT_COUNT }, { L"的总数", XJS_NLSTAT_COUNT },
    { L"数量", XJS_NLSTAT_COUNT }, { L"个数", XJS_NLSTAT_COUNT }, { L"数目", XJS_NLSTAT_COUNT },
    { L"条数", XJS_NLSTAT_COUNT }, { L"项数", XJS_NLSTAT_COUNT }, { L"总数", XJS_NLSTAT_COUNT },
    { NULL, 0 }
};
bool XjsNlContainTakeLabelTail(std::wstring* s, int* kind, bool allowEmpty) {
    for (const auto* l = XJS_NL_CONTAIN_LABELS; l->w; l++) {
        const size_t ln = wcslen(l->w);
        if (s->size() < ln || _wcsicmp(s->c_str() + s->size() - ln, l->w) != 0) continue;
        const std::wstring head = XjsNlTrim(s->substr(0, s->size() - ln));
        if (head.empty() && !allowEmpty) return false;   /* 整串就是标签 = 那是主体本身，不剥 */
        *s = head;
        if (kind) *kind = l->kind;
        return true;
    }
    return false;
}
/* 从串首取疑问量词 (+ 可选单位, `多少个` 的单位在 TakeCount 那条循环之外这里也要吃):
   成功 = 串被吃掉这一截, 后面剩下的才是主体 */
bool XjsNlContainTakeAsk(std::wstring* s) {
    bool hit = false;
    for (const wchar_t* const* p = XJS_NL_CONTAIN_ASK; *p; p++) {
        const size_t n = wcslen(*p);
        if (s->size() <= n || _wcsnicmp(s->c_str(), *p, n) != 0) continue;
        *s = XjsNlTrim(s->substr(n));
        hit = true;
        break;
    }
    if (!hit) return false;
    for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++) {
        const size_t un = wcslen(*u);
        /* `>=` 而不是 `>`: 裸 `有多少个` 剥到量词本身时 (`有多少` 剥完剩 `个`) 要放它剥空,
           否则回真且主体=`个` —— 编成"数名字含『个』的子项"假条件 (2026-11-06 审计;
           与 XjsNlContainVagueOnly 的 >= 闸同一口径) */
        if (s->size() >= un && _wcsnicmp(s->c_str(), *u, un) == 0) { *s = XjsNlTrim(s->substr(un)); break; }
    }
    return !s->empty();                                 /* 剥完没主体 (`有多少个`) = 这句没说数什么 */
}
/* 尾置的问总数控法 (`视频总共有几个` / `一共几首伴奏` 的倒装): 串**尾**站着 问总数控法 一族
   → 剥掉并回真, *s = 剩下的主体。`X有几个` 不收 —— 那是"至少 2 个"的既有口径 (文档第 7 节),
   收了会把包含档的约数问成统计。与句首 TakeAsk 一张口径两个方向。 */
bool XjsNlContainTakeAskTail(std::wstring* s) {
    static const wchar_t* const TAIL[] = {
        L"总共有几个", L"总共有多少个", L"总共有多少", L"一共有几个", L"一共有多少个",
        L"一共有多少", L"共有几个", L"共有多少个", L"共有多少", L"总共几个", L"总共多少",
        L"有多少个", L"有多少", NULL };
    for (const wchar_t* const* p = TAIL; *p; p++) {
        const size_t n = wcslen(*p);
        if (s->size() > n && _wcsicmp(s->c_str() + s->size() - n, *p) == 0) {
            const std::wstring rest0 = XjsNlTrim(s->substr(0, s->size() - n));
            /* `一共有几个` / `一共有多少` 的 `一共` 是**问总数的副词**不是主体 —— 剥掉;
               剥完空了 = 没说数什么, 回假整句红 (与 `统计总量` 的 StatNoSubject 同一条口径。
               此前 `一共` 的 `一` 被当主体建出"一数量"这一列, 2026-11-03 审计) */
            std::wstring rest = rest0;
            static const wchar_t* const TOT[] = { L"一共", L"总共", L"合计", L"总计", L"共", NULL };
            for (const wchar_t* const* q = TOT; *q; q++) {
                const size_t m = wcslen(*q);
                if (rest.size() >= m && _wcsnicmp(rest.c_str(), *q, m) == 0) { rest = XjsNlTrim(rest.substr(m)); break; }
            }
            /* `一共有几个` 被 `共有几个` 这一形匹配时 rest 只剩 `一` —— 问总数的副词被
               吃掉前半截的残渣, 不是主体 (裸 STAT[一] = 假列, 2026-11-03 审计) */
            if (rest.empty() || rest == L"一" || rest == L"总" || rest == L"合") return false;
            *s = rest;
            return true;
        }
    }
    return false;
}
/* 前缀算子 (长词在前) */
static const struct { const wchar_t* w; int cmp; } XJS_NL_CONTAIN_PRE[] = {
    { L"不少于", 1 }, { L"不低于", 1 }, { L"至少", 1 }, { L"最少", 1 }, { L"起码", 1 }, { L"不下", 1 },
    { L"不超过", 5 }, { L"不多于", 5 }, { L"至多", 5 }, { L"最多", 5 },
    /* `顶多五个视频` 的 `顶多` = 至多 的口语 (不收则整句红而 `至多三份文档` 绿, 2026-10-25) */
    { L"顶多", 5 },
    /* `整整五张报表的工作目录`: 整整 = "不多不少正好" 的强调形 (2026-10-30 十万句语料 d05) */
    { L"整整", 3 },
    { L"少于", 4 }, { L"不到", 4 },
    /* `大于等于/不小于` 一族必须排在 `大于` 之前 (表按先后首次命中): 漏了这几个词时整段算子被
       当成主体的一部分 —— `大于等于3个视频的文件夹` 曾出 CONTAIN{主体="大于等于3个视频";cmp=0;n=1},
       即"里面有 1 个叫『大于等于3个视频』的东西", 恒空且无红字 (2026-10-23 穷举实锤 P0)。
       同族基准: `大于3个视频`/`3个及以上视频`/`至少3个视频` 都是 {主体=视频;cmp=2/1;n=3} */
    { L"大于等于", 1 }, { L"大于或等于", 1 }, { L"不小于", 1 },
    { L"小于等于", 5 }, { L"小于或等于", 5 }, { L"不大于", 5 },
    /* `超出/不足/低于` 与 超过/不到/少于 同义 (2026-10-24 语料: `超出一百个文档`/
       `不足十个文件的文件夹` 整句红字而 `超过100个文件`/`不到十个文件` 正常) */
    { L"小于", 4 }, { L"低于", 4 }, { L"不足", 4 }, { L"超过", 2 }, { L"超出", 2 },
    { L"多于", 2 }, { L"大于", 2 }, { L"不止", 2 },
    /* `一共九个视频` / `总共才三个文档` 的 `一共/总共/共计` = 全部加起来正好是那个数 (2026-10-24
       语料); `足足五百个` = 强调"多达" → 至少。`总共才` 靠 `总共` 剥掉后 `才`(=3) 接力 */
    { L"一共", 3 }, { L"总共", 3 }, { L"共计", 3 }, { L"足足", 1 },
    { L"正好", 3 }, { L"恰好", 3 }, { L"刚好", 3 }, { L"只有", 3 }, { L"仅有", 3 },
    /* `有且仅有一个`: `且仅有` 是同一句话的另一种写法 (2026-10-23 语料) */
    { L"且仅有", 3 }, { L"且只有", 3 }, { L"且仅", 3 },
    /* `就一个文件的文件夹` / `才3个视频` = 正好 N 个 (2026-10-22 穷举: 这两个口语前置算子缺失,
       `就一个文件的文件夹` 整句红字而 `只有一个文件的文件夹` 正常 —— 同一句话两种写法必须同结果) */
    { L"就有", 3 }, { L"就", 3 }, { L"才", 3 },
    /* `仅一份文件` = 正好 1 份 (2026-10-20 审计): 不收 `仅` 时它落成 "至少 1 份" —— 语义被放宽。
       只收 `仅`/`仅仅` 这种后面紧跟数量的写法, 不收裸 `只` (`只读` 一类是属性档取值) */
    { L"仅仅", 3 }, { L"仅", 3 },
    { NULL, 0 }
};

static bool XjsNlContainHead(std::wstring* s, const wchar_t* w) {
    const size_t n = wcslen(w);
    if (s->size() <= n || _wcsnicmp(s->c_str(), w, n) != 0) return false;
    s->erase(0, n);
    *s = XjsNlTrim(*s);
    return true;
}
static bool XjsNlContainTail(std::wstring* s, const wchar_t* w) {
    const size_t n = wcslen(w);
    if (s->size() <= n || _wcsicmp(s->c_str() + s->size() - n, w) != 0) return false;
    s->resize(s->size() - n);
    *s = XjsNlTrim(*s);
    return true;
}
/* 数字段 s[0..n) 里有没有"相邻两个中文数字连写"(`两三` / `七八` = 口语约数区间, 不是十进制)。
   段首与段尾两条取数路**共用这一判据** (2026-10-24/25 在段首立的闸; 段尾 `视频两三个`
   漏了同一道 → 折成 23 个, 静默把计数放大十倍, 2026-11-05 审计) */
static bool XjsNlContainDigitPair(const std::wstring& s, size_t n) {
    for (size_t j = 0; j + 1 < n; j++) {
        const wchar_t a = s[j], b = s[j + 1];
        const int d1 = (a >= L'0' && a <= L'9') ? -1 : XjsNlCnDigitValue(a);
        const int d2 = (b >= L'0' && b <= L'9') ? -1 : XjsNlCnDigitValue(b);
        if (d1 >= 1 && d2 >= 1 && d1 != d2) return true;
    }
    return false;
}
/* 从串首取 `<数字><单位>`; 成功时 *n = 个数, 串被吃掉这一截。
   量词可省 (`500文件` / `500视频` / `500大文件`): 后面的主体由调用方验证 (一句话外层 / 宿主
   包含档都会再解析一次), 这里只要求还剩主体; 主体不消费, 后面的 `以上/以内` 由 TakeCount 再剥 */
static bool XjsNlContainCountAtHead(std::wstring* s, long long* n) {
    /* 约数前缀 (`快一百个` / `差不多五十张` / `将近二十个`): "约是那个数"的语气,
       不剥就整段进不了计数 (与大小档的约数词同族, 阈值取那个数本身) */
    for (;;) {
        bool cut = false;
        static const wchar_t* const APX[] = { L"差不多", L"将近", L"大概", L"大约", L"接近", L"近乎",
                                              L"估摸", L"估计", L"大致", L"约莫", L"约摸", L"快", L"约",
                                              /* `小二百张照片` 的 `小` = "不到二百"的约数语气, 与 `快` 同族
                                                 (不剥就出 SIZE[小] + 包含[二百张照片] 两颗, 2026-10-24 语料) */
                                              L"小", NULL };
        for (const wchar_t* const* p = APX; *p; p++) {
            const size_t n2 = wcslen(*p);
            if (s->size() > n2 && _wcsnicmp(s->c_str(), *p, n2) == 0) { s->erase(0, n2); cut = true; break; }
        }
        if (!cut) break;
    }
    size_t i = 0;
    for (; i < s->size() && (iswdigit((*s)[i]) || XjsNlIsCnNum((*s)[i]) || XjsNlIsCnUnitChar((*s)[i])); i++) {}
    if (i == 0) return false;
    /* 相邻两个**中文**数字直接连写 (`两三` / `七八`, 升序降序都算) = 口语约数区间, 不是十进制数。
       单段路径在这里拒收, 让区间认法 (XjsNlContainTakeRange ①a) 接手 —— 不然
       `只有两三个文件` 被读成"正好 23 个" (2026-10-24 语料实锤); 只拒升序时,
       `三两首歌` 的降序对漏到 XjsNlCnNum 被拼成 32 (2026-10-25 语料实锤)。阿拉伯数字
       不在此列 (`12个视频` = 至少 12 个, 文档第 7 节); `三十五` 中间隔着 `十` (十不是
       数字表成员, CnDigitValue 回 -1), 也不触发 */
    if (XjsNlContainDigitPair(*s, i)) return false;
    long long v = 0;
    if (!XjsNlCnNum(s->substr(0, i), &v) || v < 0) return false;
    std::wstring rest = *s;
    rest.erase(0, i);
    rest = XjsNlTrim(rest);
    /* 数后的"来/把"是**约数语气** (`一百来个文档` = 约100 / `百把个` 同): 不剥会卡死单位匹配,
       主体被啃成 `来个文档` (2026-10-24 语料: `一百来个文档` 曾出 SIZE[一]+CONTAIN[百来个文档]) */
    while (!rest.empty() && (rest[0] == L'来' || (v >= 10 && rest[0] == L'把'))) {
        rest.erase(0, 1);
        rest = XjsNlTrim(rest);
    }
    bool unit = false;
    for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++)
        if (rest.size() >= wcslen(*u) && _wcsnicmp(rest.c_str(), *u, wcslen(*u)) == 0) {
            /* >= (不是 >): `三个`/`至少3个` 剥完恰好只剩单位本身 —— 用 > 会把 `个` 留给主体,
               落成"名字含『个』的东西 ≥3"这条静默错条件, 还让 XjsNlContainCountOnly 对自己
               契约样例 (`5个以上/至少3个/三个`) 全回假。空主体由调用方判 (flush 那里空主体=红字) */
            rest.erase(0, wcslen(*u));
            rest = XjsNlTrim(rest);
            unit = true;
            break;
        }
    if (!unit && rest.empty()) return false;
    if (!unit) {
        /* 中文尺寸单位紧跟数字 (`三四百兆的视频`) = 这一串说的是**大小**, 不是"数字 + 主体";
           少了这道否决, `有三四百兆的视频` 会编成"里面有 400 个名叫 `兆的视频` 的东西"
           (2026-10-23 实测的假包含)。ASCII 那一族由下面那条裸字母闸一起挡掉 */
        static const wchar_t* const SIZEU[] = { L"兆字节", L"吉字节", L"太字节", L"字节", L"兆",
                                                /* 裸中文单位字与 ASCII 同拦 (`三百吉的电影` 曾编成
                                                   "3 个名叫『吉的电影』的子项" 假包含, 2026-10-29 补) */
                                                L"吉", L"太", L"拍", L"艾",
                                                L"kb", L"mb", L"gb", L"tb", NULL };
        for (const wchar_t* const* p = SIZEU; *p; p++) {
            const size_t un = wcslen(*p);
            if (rest.size() >= un && _wcsnicmp(rest.c_str(), *p, un) == 0) return false;
        }
        /* 数字后面**直接挂 `的`/`半`** = 不是在数个数: `2024的数据库文件` 说的是"哪一年的",
           `安装了一半的驱动` 说的是"装到一半"。省略量词的计数只认 数字+主体名词 (`500文件`)。
           少了这一道否决就编成"目录里有 2024 个名叫『数据库文件』的子项"= 恒空假包含
           (2026-11-03 十万句精度侧) */
        if (!rest.empty() && (rest[0] == L'的' || rest[0] == L'半')) return false;
        /* `100M` / `4K` / `3D` / `500mp4` 是尺寸或格式串, 不是"数字 + 主体";
           裸 ASCII 开头一律不当省略量词的计数 (CJK 主体才算) */
        const wchar_t c0 = rest[0];
        if (c0 < 0x80 && ((c0 >= L'a' && c0 <= L'z') || (c0 >= L'A' && c0 <= L'Z') ||
                          (c0 >= L'0' && c0 <= L'9') || c0 == L'.' || c0 == L'_')) return false;
    }
    *s = rest;
    *n = v;
    return true;
}
/* 从串尾取 `<数字><单位>` (`视频3个` / `视频三个`); 成功时 *n = 个数, 串被截掉这一截 */
static bool XjsNlContainCountAtTail(std::wstring* s, long long* n) {
    std::wstring t = *s;
    bool unit = false;
    for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++)
        if (XjsNlContainTail(&t, *u)) { unit = true; break; }
    if (!unit || t.empty()) return false;
    size_t b = t.size();
    while (b > 0 && (iswdigit(t[b - 1]) || XjsNlIsCnNum(t[b - 1]) || XjsNlIsCnUnitChar(t[b - 1]))) b--;
    if (b == t.size()) return false;
    if (XjsNlContainDigitPair(t.substr(b), t.size() - b)) return false;   /* 与段首同一道连写闸 */
    long long v = 0;
    if (!XjsNlCnNum(t.substr(b), &v) || v < 0) return false;
    const std::wstring pre = XjsNlTrim(t.substr(0, b));
    if (pre.empty()) return false;                    /* 整句就是个数字 = 没有主体 */
    *s = pre;
    *n = v;
    return true;
}
/* 个数后面的限定词 (`3个以上` / `3个以内`): 位置两种都要试 —— 个数在句首时紧跟其后
   (`3个以上视频`), 个数在句尾时在它后面 (`视频3个以内`) */
/* **长词在前**: `及以内/及以下` 必须排在 `以内/以下` 之前 —— 这是**尾缀剥除**,
   短词先剥会把 `及` 留在主体里 (`3个视频及以内` → 主体 `视频及`, 2026-10-21 审计) */
static const struct { const wchar_t* w; int cmp; } XJS_NL_CONTAIN_QUAL[] = {
    { L"及以上", 1 }, { L"及以内", 5 }, { L"及以下", 5 },
    { L"以上", 1 }, { L"以内", 5 }, { L"以下", 5 }, { L"之内", 5 },
    { L"多", 2 }, { NULL, 0 }
};
/* 这串是不是**纯数量说法** (`5个以上` / `至少3个` / `三个`)?
   用途: `5个以上的文件夹` 里的类型词属于内层 (数子目录), 而 `视频的文件夹` 的属于外层 ——
   @一句话 的"类型词让位"判据靠它区分 (见 XjsAiTryContain) */
bool XjsNlContainCountOnly(const std::wstring& raw) {
    std::wstring t = XjsNlTrim(raw);
    if (t.empty()) return false;
    for (const auto* p = XJS_NL_CONTAIN_PRE; p->w; p++) (void)XjsNlContainHead(&t, p->w);
    long long v = 0;
    if (!XjsNlContainCountAtHead(&t, &v) && !XjsNlContainCountAtTail(&t, &v)) return false;
    for (const auto* q = XJS_NL_CONTAIN_QUAL; q->w; q++) {
        if (t == q->w) { t.clear(); break; }          /* 整串就是这个限定词: `5个以上` */
        if (XjsNlContainHead(&t, q->w) || XjsNlContainTail(&t, q->w)) break;
    }
    if (!t.empty() && t[0] == L'的') t = XjsNlTrim(t.substr(1));
    return t.empty();
}
/* `文件超过100个` / `视频不少于3个` / `文件数大于100`: **主体在前、算子居中、个数在后**。
   与 `超过100个文件` 同义; 只认"算子后面整段就是 数字+单位+限定词"这一种形状,
   主体侧去掉 `数/数量/个数/数目` 这类计数标签后再交回调用方 */
static bool XjsNlContainTakeOpTail(std::wstring* work, int* cmp, long long* n, std::wstring* subj) {
    /* `图标有20个以上` / `音乐有10首` (2026-10-31 百万句语料): 主体 + 有 + 个数 (+ 以上/左右?)
       —— `有` 当比较算子读 (裸个数 = 至少, 与"有3个视频"同一条口径)。闸: 有 后面必须
       紧跟数字/中文数字; 拥有/具有/含有 这类复合动词的有 还给主体 (图标拥有20个 → 主体=图标)。 */
    {
        const size_t at = work->find(L'有');
        if (at != std::wstring::npos && at > 0 && at + 1 < work->size()) {
            const wchar_t nx = (*work)[at + 1];
            if (iswdigit(nx) || XjsNlIsCnNum(nx)) {
                std::wstring tail = XjsNlTrim(work->substr(at + 1));
                size_t k = 0;
                while (k < tail.size() && (iswdigit(tail[k]) || XjsNlIsCnNum(tail[k]) || XjsNlIsCnUnitChar(tail[k]))) k++;
                long long v = 0;
                if (k > 0 && XjsNlCnNum(tail.substr(0, k), &v) && v > 0) {
                    std::wstring rest = XjsNlTrim(tail.substr(k));
                    for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++) {
                        const size_t un = wcslen(*u);
                        if (rest.size() >= un && _wcsnicmp(rest.c_str(), *u, un) == 0) { rest = XjsNlTrim(rest.substr(un)); break; }
                    }
                    int c2 = 1;                       /* 裸"有N个" = 至少 N (搜索语义) */
                    for (const auto* q = XJS_NL_CONTAIN_QUAL; q->w; q++) {
                        /* `有20个以上` 的 以上 是尾置限定词, QUAL 表带 cmp (2026-10-31) */
                        if (_wcsicmp(rest.c_str(), q->w) == 0) { c2 = q->cmp; rest.clear(); break; }
                    }
                    for (const auto* q = XJS_NL_CONTAIN_PRE; q->w; q++) {
                        if (_wcsicmp(rest.c_str(), q->w) == 0) { c2 = q->cmp; rest.clear(); break; }
                    }
                    if (rest.empty()) {
                        std::wstring sub = XjsNlTrim(work->substr(0, at));
                        static const wchar_t C[] = L"拥具占含带留存备设兼";
                        if (!sub.empty()) {
                            const wchar_t lc = sub.back();
                            for (const wchar_t* p2 = C; *p2; p2++)
                                if (lc == *p2) { sub.pop_back(); break; }
                        }
                        if (sub.size() >= 2) {        /* 单字主体不收 (与下面 PRE 路同一道闸) */
                            *subj = sub;
                            *cmp = c2;
                            *n = v;
                            return true;
                        }
                    }
                }
            }
        }
    }
    for (const auto* p = XJS_NL_CONTAIN_PRE; p->w; p++) {
        const size_t pn = wcslen(p->w);
        const size_t at = work->find(p->w);
        if (at == std::wstring::npos || at == 0) continue;
        std::wstring tail = XjsNlTrim(work->substr(at + pn));
        if (tail.empty()) continue;
        size_t k = 0;
        while (k < tail.size() && (iswdigit(tail[k]) || XjsNlIsCnNum(tail[k]) || XjsNlIsCnUnitChar(tail[k]))) k++;
        if (k == 0) continue;
        long long v = 0;
        if (!XjsNlCnNum(tail.substr(0, k), &v) || v <= 0) continue;
        std::wstring rest = XjsNlTrim(tail.substr(k));
        for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++) {
            const size_t un = wcslen(*u);
            if (rest.size() >= un && _wcsnicmp(rest.c_str(), *u, un) == 0) { rest = XjsNlTrim(rest.substr(un)); break; }
        }
        for (const auto* q = XJS_NL_CONTAIN_QUAL; q->w; q++)
            if (_wcsicmp(rest.c_str(), q->w) == 0) { rest.clear(); break; }
        if (rest == L"的") rest.clear();             /* `歌少于12个的` 的尾 的 = 修饰助词 (2026-10-31 百万句语料) */
        if (!rest.empty()) continue;                 /* 算子后面还有别的 = 不是这种形状 */
        std::wstring sub = XjsNlTrim(work->substr(0, at));
        static const wchar_t* const COUNTLAB[] = {
            /* `总数`/`总条数` 要排在 `数` 前面 (长词先剥, 否则剩 `视频总`) —— `视频总数大于10`
               的主体是 `视频` 不是 `视频总` (2026-10-24 语料) */
            L"总条数", L"总数", L"数量", L"个数", L"数目", L"条数", L"项数", L"数", NULL
        };
        for (;;) {                                           /* 循环剥: `视频总条数` 一层只剥得掉 `条数` */
            bool cut = false;
            for (const wchar_t* const* l = COUNTLAB; *l; l++) {
                const size_t ln = wcslen(*l);
                if (sub.size() >= ln && _wcsicmp(sub.c_str() + sub.size() - ln, *l) == 0) {
                    sub = XjsNlTrim(sub.substr(0, sub.size() - ln));
                    cut = true;
                    break;
                }
            }
            if (!cut) break;
        }
        /* 剥完只剩一个字 (`函数超过100` 的 函 / `参数大于5` 的 参): 单字 `数` 多半是这个词的
           一部分, 静默拿单字当主体是放宽错义 —— 宁可整句红字让用户换个说法 (2026-10-24 审计) */
        if (sub.size() == 1 && !XjsNlExtIsGroupPhrase(sub)) continue;   /* 单字放行分组词 (歌少于12个的) */
        /* 主体**整串就是个计数标签** (`数量超过100的文件夹` / `个数大于10的目录`):
           数的是子项文件数, 与 `文件数超过100` (有主体词) 同一语义 —— 剥完空了就按
           数文件落, 不然这一路永远 continue 整句红字 (2026-10-24 语料, `文件数` 绿
           `数量` 红同族不同命) */
        if (sub.empty()) sub = L"文件";
        *subj = sub;
        *cmp = p->cmp;
        *n = v;
        return true;
    }
    return false;
}
/* 一段里解析"个数": 前缀算子 + 位置 (头/尾) + 末尾限定词 (`以上`/`以内`…) */
/* `文件数量为0` / `文件夹个数是0` / `数目等于零`: 计数标签 + 系词 + 0 = 正好 0 个。
   主体侧去掉 `数量/个数/数目/数` 标签 (文件夹 → 数子目录, 其余数文件) */
static bool XjsNlContainTakeZero(std::wstring* s, int* cmp, long long* n) {
    static const wchar_t* const COP[] = { L"等于", L"为", L"是", NULL };
    for (const wchar_t* const* c = COP; *c; c++) {
        const size_t cn = wcslen(*c);
        const size_t at = s->find(*c);
        if (at == std::wstring::npos || at == 0) continue;
        const std::wstring tail = XjsNlTrim(s->substr(at + cn));
        if (_wcsicmp(tail.c_str(), L"0") != 0 && _wcsicmp(tail.c_str(), L"零") != 0) continue;
        std::wstring sub = XjsNlTrim(s->substr(0, at));
        /* 与 TakeOpTail 的 COUNTLAB 同一张口径 (那张有 总数/总条数 这张没有 → `视频总数为0`
           主体剥成 `视频总` 出"没有叫『视频总』的子项"假条件, 2026-10-29 对账补齐并循环剥) */
        static const wchar_t* const LABEL[] = { L"总条数", L"总数", L"数量", L"个数", L"数目", L"条数", L"项数", L"数", NULL };
        for (;;) {
            bool cut = false;
            for (const wchar_t* const* l = LABEL; *l; l++) {
                const size_t ln = wcslen(*l);
                if (sub.size() >= ln && _wcsicmp(sub.c_str() + sub.size() - ln, *l) == 0) {
                    sub = XjsNlTrim(sub.substr(0, sub.size() - ln));
                    cut = true;
                    break;
                }
            }
            if (!cut) break;
        }
        /* 主体整串就是计数标签 (`数量为0`): 数的是子项文件数 (与 TakeOpTail 同一条口径) */
        if (sub.empty()) sub = L"文件";
        *s = sub;
        *cmp = 3;
        *n = 0;
        return true;
    }
    return false;
}
static bool XjsNlContainTakeCount(std::wstring* s, int* cmp, long long* n) {
    if (!s || s->empty()) return false;
    if (XjsNlContainTakeZero(s, cmp, n)) return true;
    /* 先在工作串上剥/试,**失败时调用方的串一个字不动** —— `大于100M` 这种没有个数的比较式
       曾把开头的 `大于` 剥掉后失败, 主体变成 `100M` (宿主按"正好 100MB"计数);
       现在失败就原样保留, 交给包含档当普通条件编。 */
    std::wstring work = *s;
    int c = 1;                                        /* 缺省 = 至少 */
    bool headOp = false;
    /* 剥到没有前置算子为止: `总共不到十个文件` 是**两层**算子 (`总共`=正好 + `不到`=上界),
       表里 `不到` 排在 `总共` 前面, 单遍剥掉 `总共` 后就轮不到它了 (2026-10-24 语料)。
       后剥的覆盖先剥的 (`只有不到3个` 按上界读), 与"后写的算子生效"同一条口径 */
    for (;;) {
        bool cut = false;
        for (const auto* p = XJS_NL_CONTAIN_PRE; p->w; p++)
            if (XjsNlContainHead(&work, p->w)) { c = p->cmp; headOp = true; cut = true; break; }
        if (!cut) break;
    }
    /* 主体在前、算子居中 (`文件超过100个`): 与前置算子同义, 只是位置不同 */
    if (!headOp) {
        std::wstring sub;
        long long v = 0;
        int opcmp = 0;
        if (XjsNlContainTakeOpTail(&work, &opcmp, &v, &sub)) {
            *s = sub;
            *cmp = opcmp;
            *n = v;
            return true;
        }
    }
    /* 尾置限定词 (`视频5个以上` / `视频3个以内`): 限定词在"数字+单位"之后, 先剥掉,
       再按 `视频5个` 取数 —— CountAtTail 只认以单位结尾的串。
       **只在前缀没给算子时才让它改方向** (`不超过视频5个以上` 的上界不许被 `以上` 翻成下界,
       2026-11-07 对账补闸; 剥字照旧 —— 不剥 CountAtTail 认不出取数) */
    for (const auto* q = XJS_NL_CONTAIN_QUAL; q->w; q++)
        if (XjsNlContainTail(&work, q->w)) { if (!headOp) c = q->cmp; break; }
    long long v = 0;
    bool got = false;
    for (const auto* g = XJS_NL_CONTAIN_VAGUE; g->w; g++) {
        const size_t gn = wcslen(g->w);
        if (work.size() < gn || _wcsnicmp(work.c_str(), g->w, gn) != 0) continue;
        /* 整串就是模糊量 (`文件夹里面有一大堆` 的 `一大堆`)：没有可数的主体 → 本段不成立。
           原先只认"模糊量后面还挂着主体"，于是 `一大堆` 掉进 CountAtHead 被读成
           "一 个 大堆" (2026-10-22 矩阵实锤) */
        work = XjsNlTrim(work.substr(gn));
        for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++) {   /* `很多个文件` */
            const size_t un = wcslen(*u);
            if (work.size() > un && _wcsnicmp(work.c_str(), *u, un) == 0) {
                work = XjsNlTrim(work.substr(un));
                break;
            }
        }
        if (work.empty()) return false;
        v = g->n;
        got = true;
        break;
    }
    if (!got) {
        std::wstring t = work;
        if (XjsNlContainCountAtHead(&t, &v)) work = t;
        else if (XjsNlContainCountAtTail(&t, &v)) work = t;
        else return false;
    }
    /* 末尾/开头限定词 (`3个以上` / `3个以内` / `以上3个`): 只在前缀没给算子时生效。
       位置两种都要试 —— 个数在句首时限定词紧跟其后 (`3个以上视频`), 个数在句尾时在它后面 (`视频3个以内`)。
       剥字照旧 (不剥主体会带上限定词), 但**方向只在没有前置算子时才让限定词说了算** ——
       `不超过10个以上` 的上界曾被尾词 `以上` 翻成下界 (2026-11-07 补闸, 与 601 行那道同一口径) */
    for (const auto* q = XJS_NL_CONTAIN_QUAL; q->w; q++)
        if (XjsNlContainHead(&work, q->w) || XjsNlContainTail(&work, q->w)) {
            if (!headOp) c = q->cmp;
            break;
        }
    /* `N多` 后面紧跟的量词 `个` (`两千多个文件` 的 `两千多` 只吃数字、`个` 留在主体里
       → 假主体 `个文件`, 2026-10-24 实测)。**只在 cmp==2 (`多`) 时吃** —— 无条件吃会把
       `3份个人简历` 的 `个人` 啃成 `人简历` */
    if (c == 2) {
        for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++) {
            const size_t un = wcslen(*u);
            if (work.size() > un && _wcsnicmp(work.c_str(), *u, un) == 0) {
                work = XjsNlTrim(work.substr(un));
                break;
            }
        }
    }
    if (!work.empty() && work[0] == L'的') work = XjsNlTrim(work.substr(1));   /* `5个以上的文件夹` → 主体是"文件夹" */
    if (work.empty()) return false;
    /* `0个文件` / `零个文件` = **正好 0 个** (不是"至少 0 个"这条恒真条件)。
       **只翻裸个数** —— 带着前置算子的 (`大于0个` = 多于 0 = 非空) 曾被这一刀翻成
       "正好 0 个", 意思整个反过来 (2026-11-07 补闸); 显式算子 + 0 的边界各自照字面生效 */
    if (v == 0 && !headOp) c = 3;
    *s = work;
    *cmp = c;
    *n = v;
    return true;
}

/* ==================== 区间计数 (`2到5个视频` / `2个视频以上5个视频以下`) ====================
 * 单段 (`XjsNlContainTakeCount`) 只管"一个边界"; 区间是**同一主体两个边界**。
 * 宿主 (XjsContainLua) 一段一个计数器、段间 AND —— 于是把区间拆成两段同主体
 * (cmp 1 与 cmp 5) 就是区间本身, **Lua 侧零改动**。这里只负责切与验。
 * 反序 (`5到2个` / `5个以上2个以下`) = 回假: 恒空集不是用户写的那个意思, 与时间档反序区间
 * 同一条口径 (不替用户折成外包络, 也不静默给空集)。
 * 用户实锤 (2026-10-20): `2个视频以上5个视频以下的文件夹` 曾整句红字 —— 两个限定词落在
 * 同一段里, TakeCount 先取尾 `以下`、再被头 `以上` 覆盖, 主体剩下 `视频以上5个视频`。
 */
/* 区间能认的限定词 = 只有"两侧界" (以上/以下/以内/之内)。**刻意不收 `多`** (XJS_NL_CONTAIN_QUAL
   里那条 cmp=2): 单字 `多` 在主体里到处都是 (`很多文件` / `多功能`), 当边界会切坏主体 */
static const struct { const wchar_t* w; int cmp; } XJS_NL_CONTAIN_RQUAL[] = {
    { L"及以上", 1 }, { L"及以内", 5 }, { L"及以下", 5 },
    { L"以上", 1 }, { L"以内", 5 }, { L"以下", 5 }, { L"之内", 5 },
    { NULL, 0 }
};
/* 串里**最靠前**的限定词 (区间的一侧到此为止); 同一起点上长词优先 (`及以上` 先于 `以上`) */
static bool XjsNlContainRQualAt(const std::wstring& s, size_t* at, size_t* len, int* cmp) {
    size_t ba = std::wstring::npos, bl = 0;
    int bc = 0;
    for (const auto* q = XJS_NL_CONTAIN_RQUAL; q->w; q++) {
        const size_t n = wcslen(q->w);
        const size_t p = s.find(q->w);
        if (p == std::wstring::npos) continue;
        if (ba == std::wstring::npos || p < ba || (p == ba && n > bl)) { ba = p; bl = n; bc = q->cmp; }
    }
    if (ba == std::wstring::npos) return false;
    *at = ba; *len = bl; *cmp = bc;
    return true;
}
/* `[前置算子] <数字><单位> [主体] <限定词>` —— 区间的**一侧** (双限定式用)。
   成功时 s 改成限定词之后的那一截 (给第二侧继续解析) */
static bool XjsNlContainRangeBound(std::wstring* s, long long* n, int* cmp, std::wstring* subj) {
    std::wstring work = XjsNlTrim(*s);
    int c = 0;                                        /* 0 = 这一侧还没定方向 */
    for (const auto* p = XJS_NL_CONTAIN_PRE; p->w; p++)
        if (XjsNlContainHead(&work, p->w)) { c = p->cmp; break; }
    long long v = 0;
    if (!XjsNlContainCountAtHead(&work, &v)) return false;
    size_t at = 0, len = 0;
    int qc = 0;
    if (!XjsNlContainRQualAt(work, &at, &len, &qc)) return false;   /* 没有两侧界 = 不是区间的一侧 */
    if (!c) c = qc;                                   /* 前置算子优先 (`至少2个以上` 仍算下界) */
    *subj = XjsNlTrim(work.substr(0, at));
    *s = XjsNlTrim(work.substr(at + len));
    *n = v;
    *cmp = c;
    return true;
}
/* 连写区间的一侧 (`2` / `3个` / `视频2`): 数字在**尾部**, 前面那段当主体 */
static bool XjsNlContainRangeNumTail(std::wstring* s, long long* n, std::wstring* subj) {
    std::wstring w = XjsNlTrim(*s);
    size_t k = w.size();
    for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++) {   /* 尾部单位 (`3个到…`) */
        const size_t un = wcslen(*u);
        if (k > un && _wcsicmp(w.c_str() + k - un, *u) == 0) { k -= un; break; }
    }
    size_t kb = k;
    while (kb > 0 && (iswdigit(w[kb - 1]) || XjsNlIsCnNum(w[kb - 1]) || XjsNlIsCnUnitChar(w[kb - 1]))) kb--;
    if (kb == k) return false;                        /* 尾部没有数字 */
    long long v = 0;
    if (!XjsNlCnNum(w.substr(kb, k - kb), &v) || v <= 0) return false;
    *subj = XjsNlTrim(w.substr(0, kb));
    *n = v;
    return true;
}
/* 另一侧 (`5个视频` / `5部`): 数字在**头部**, 可带单位, 剩下的全当主体 */
static bool XjsNlContainRangeNumHead(std::wstring* s, long long* n, std::wstring* subj) {
    const std::wstring w = XjsNlTrim(*s);
    size_t i = 0;
    while (i < w.size() && (iswdigit(w[i]) || XjsNlIsCnNum(w[i]) || XjsNlIsCnUnitChar(w[i]))) i++;
    if (i == 0) return false;
    long long v = 0;
    if (!XjsNlCnNum(w.substr(0, i), &v) || v <= 0) return false;
    std::wstring r = XjsNlTrim(w.substr(i));
    for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++) {   /* 数字后的单位 (`5个视频`) */
        const size_t un = wcslen(*u);
        if (r.size() >= un && _wcsnicmp(r.c_str(), *u, un) == 0) { r = XjsNlTrim(r.substr(un)); break; }
    }
    *subj = r;
    *n = v;
    return true;
}
/* 整串 → (主体, lo, hi)。认两种说法:
     ① 连写区间 `2到5个视频` / `两至五部电影` / `2~5个视频` / `视频2到5个` (两侧都含)
     ② 双限定 `2个视频以上5个视频以下` / `2个以上5个以下的视频` / `2个视频以上5个以内`
   主体可以只写一次 (缺的那侧从另一侧或句尾 `的视频` 补) */
static bool XjsNlContainTakeRange(std::wstring* s, std::wstring* subject, long long* lo, long long* hi,
                                  int* kind = NULL) {
    std::wstring t = XjsNlTrim(*s);
    /* `只有两三个文件` / `仅有三五个视频`: `只有` 一族前置算子挡在数字前面, 区间认法
       (①a 中文数字×2) 就看不见了 —— 单段 TakeCount 会把 `两三` 当十进制数读成 23。
       先剥"正好"类算子再试区间 (剥了认不出区间就回退原路, `只有3个文件` 照旧 cmp=3)。
       只剥 cmp==3 的: `超过/至少` 与区间结合的语义两头都不确定, 不猜 (2026-10-24 语料)。
       循环剥: `只有仅有的两三个` 这种叠词形不常见, 但剥到没有更稳 */
    for (;;) {
        bool cut = false;
        for (const auto* p = XJS_NL_CONTAIN_PRE; p->w; p++)
            if (p->cmp == 3 && XjsNlContainHead(&t, p->w)) { cut = true; break; }
        if (!cut) break;
    }
    t = XjsNlTrim(t);
    /* `在10到20个视频之间` / `文件数在10到20之间`: `在…之间` 是区间的另一种写法, 不是主体的一部分
       (2026-10-22 穷举: 双限定与 `N到M个` 都有认法, 唯独这一族整句红字) */
    {
        static const wchar_t* const SUF[] = { L"之间", L"的范围", L"范围", NULL };
        for (const wchar_t* const* p = SUF; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() > n && _wcsicmp(t.c_str() + t.size() - n, *p) == 0) {
                t.resize(t.size() - n); t = XjsNlTrim(t); break;
            }
        }
        for (size_t at = t.find(L'在'); at != std::wstring::npos; at = t.find(L'在', at + 1)) {
            if (at + 1 >= t.size() || !iswdigit(t[at + 1])) continue;
            t.erase(at, 1);
            t = XjsNlTrim(t);
            break;
        }
    }
    if (t.empty()) return false;
    /* 两路收口: 验方向 + 合主体 + 吃掉句尾 `的[主体]`, 通过才写回 */
    auto finish = [&](const std::wstring& s1, const std::wstring& s2, const std::wstring& tail,
                      long long l, long long h) -> bool {
        if (l <= 0 || h <= 0 || l > h) return false;  /* 反序/空区间 = 读不懂 */
        std::wstring sub = XjsNlTrim(s1);
        const std::wstring s2t = XjsNlTrim(s2);
        if (sub.empty()) sub = s2t;
        else if (!s2t.empty() && _wcsicmp(sub.c_str(), s2t.c_str()) != 0) return false;
        std::wstring r = XjsNlTrim(tail);
        if (!r.empty()) {
            if (r[0] == L'的') {
                r = XjsNlTrim(r.substr(1));
                if (r.empty()) return false;
                if (!sub.empty() && _wcsicmp(sub.c_str(), r.c_str()) != 0) return false;
                sub = r;
            } else if (sub.empty()) {
                sub = r;                              /* `2个以上5个以下视频`: 主体在后且没写"的" */
            } else {
                return false;                         /* 条件已经完整, 后面还挂一串 = 半句话, 不猜 */
            }
        }
        /* `文件数在10到20之间` 的 `数` / `视频数量在3到5个` 的 `数量` 是**计数标签**, 不是主体的一部分 */
        {
            int lblKind = -1;
            /* 数法标签 (`总大小` / `数量` 那一族) 也在这里: 区间那两段的 statKind **必须跟着传出去** ——
               早先取完就丢, 于是 `2到5个视频的总大小` 建出 `视频数量` 列 (求和被折成计数)。
               单段路径由调用方过 XjsNlContainTakeLabelTail 自己取, 区间路径提前返回, 拿不到那一步 */
            if (XjsNlContainTakeLabelTail(&sub, &lblKind, false) && kind) *kind = lblKind;
            sub = XjsNlTrim(sub);
            /* 裸 `数` 尾缀 (`文件数在10到20之间`): TakeLabelTail 的 LABELS 表没有裸 `数`
               (裸 `数` 加进那张共享表会误伤 `函数/参数` 主体), TakeOpTail 的 COUNTLAB /
               TakeZero 的 LABEL 都单收了它 —— 区间路漏了, 主体原样留着 `文件数`,
               宿主回落成"名字含『文件数』的子项"恒空假条件 (2026-11-06 审计对齐)。
               剥完单字残留 (`函数` → `函`) 宁红不猜, 与 TakeOpTail 2026-10-24 审计口径同 */
            if (!sub.empty() && sub.back() == L'数') {
                const std::wstring t2 = XjsNlTrim(sub.substr(0, sub.size() - 1));
                if (t2.empty() || (t2.size() == 1 && !XjsNlExtIsGroupPhrase(t2))) return false;
                sub = t2;
            }
        }
        if (sub.empty()) return false;
        *subject = sub;
        *lo = l;
        *hi = h;
        return true;
    };
    /* ①a' `一二十个` / `三五十张` / `八九十份`: 数+数+十 = "十几到二十几"的约数区间
       (lo=d1*10, hi=d2*10)。①a 只认相邻裸数字对 (两三/七八), 这一形里 `十` 会被下面的
       数量级闸当单位字拒掉 → 单段递增对判据在 `一|二` 处拒收 → 整句红字 (2026-10-24 语料
       `一二十个文件`)。十后面再挂数量级字 (`一二十万`) 不在这一支猜, 照旧红字 */
    {
        if (t.size() >= 4 && XjsNlCnDigitValue(t[0]) >= 1 && XjsNlCnDigitValue(t[1]) >= 1 &&
            t[2] == L'十' && !XjsNlIsCnUnitChar(t[3])) {
            const int d1 = XjsNlCnDigitValue(t[0]);
            const int d2 = XjsNlCnDigitValue(t[1]);
            if (d1 < d2) {
                size_t k = 3;
                for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++) {
                    const size_t un = wcslen(*u);
                    if (t.size() >= k + un && _wcsnicmp(t.c_str() + k, *u, un) == 0) { k += un; break; }
                }
                const std::wstring sub = XjsNlTrim(t.substr(k));
                if (!sub.empty()) return finish(sub, sub, std::wstring(), d1 * 10, d2 * 10);
            }
        }
    }
    /* ①a 口语连写 `三五个` / `两三个` / `七八份`: 两个相邻**中文**数字 = 区间 (3..5),
       **不是**连写数字 35 / 23 (2026-10-21 矩阵: `有三五个视频的文件夹` 曾被读成"至少 35 个")。
       阿拉伯数字连写就是十进制数 (`12个视频` = 至少 12 个, 文档第 7 节), 绝不走这一支:
       XjsNlCnDigitValue 对 '0'-'9' 同样回 0..9, 少了这道闸 `12个视频` 会静默落成"1 到 2 个" */
    {
        const auto cnDigit = [](wchar_t c) { return (c >= L'0' && c <= L'9') ? -1 : XjsNlCnDigitValue(c); };
        const int d1 = t.size() >= 2 ? cnDigit(t[0]) : -1;
        const int d2 = t.size() >= 2 ? cnDigit(t[1]) : -1;
        /* 升降序都收 (`两三个` = [2,3] / `三两个` 同义倒说, 2026-10-25 语料: 只收升序时
           `三两首歌` 漏到单段被拼成 32) */
        if (d1 >= 1 && d2 >= 1 && d1 != d2) {
            const int dlo = d1 < d2 ? d1 : d2, dhi = d1 < d2 ? d2 : d1;   /* 不与出参 lo/hi 同名 (曾触发 C4457) */
            /* 后面紧跟量级字 (`三四百兆` / `五六十万` / `两三千万`) = 这两个数字说的是**数量级**
               (300~400 兆), 不是"三到四个" —— 让它过这一支会把 `百兆的文件` 当主体,
               编出一条谁也筛不出的假包含 (2026-10-23 实测) */
            if (t.size() >= 3 && XjsNlIsCnUnitChar(t[2])) return false;
            size_t k = 2;
            for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++) {
                const size_t un = wcslen(*u);
                if (t.size() >= k + un && _wcsnicmp(t.c_str() + k, *u, un) == 0) { k += un; break; }
            }
            const std::wstring sub = XjsNlTrim(t.substr(k));
            if (!sub.empty()) return finish(sub, sub, std::wstring(), dlo, dhi);
        }
    }
    /* ① 连写区间: 分隔符两侧各一个数 (左边可带主体/单位, 右边可带单位/主体) */
    {
        size_t sepLen = 0;
        const size_t at = XjsNlRangeSep(t, &sepLen);
        if (at != std::wstring::npos && at > 0 && sepLen > 0) {
            std::wstring lhs = XjsNlTrim(t.substr(0, at));
            std::wstring rhs = XjsNlTrim(t.substr(at + sepLen));
            long long a = 0, b = 0;
            std::wstring sa, sb;
            if (XjsNlContainRangeNumTail(&lhs, &a, &sa) && XjsNlContainRangeNumHead(&rhs, &b, &sb))
                return finish(sa, sb, std::wstring(), a, b);
        }
    }
    /* ② 双限定: 两个"数字+单位+主体+限定词"挨着写 */
    {
        std::wstring w = t;
        long long a = 0, b = 0;
        int ca = 0, cb = 0;
        std::wstring sa, sb;
        if (XjsNlContainRangeBound(&w, &a, &ca, &sa) && XjsNlContainRangeBound(&w, &b, &cb, &sb)) {
            /* 方向必须"上界在后" (以上 → 以下); 写反了不回读成外包络 */
            if (ca != 1 || cb != 5) return false;
            return finish(sa, sb, w, a, b);
        }
    }
    return false;
}

/* 对外: 这串是不是区间计数 (契约见 xjs_nl.h)。@一句话 拿它挡"量词剥除"——
   `2个视频以上5个以内的文件夹` 的 `2个` 是下界, 剥了就静默丢一侧 */
bool XjsNlContainIsRange(const std::wstring& raw) {
    std::wstring t = XjsNlTrim(raw);
    std::wstring subj;
    long long lo = 0, hi = 0;
    return XjsNlContainTakeRange(&t, &subj, &lo, &hi);
}

bool XjsNlContainStartsVague(const std::wstring& raw) {
    const std::wstring t = XjsNlTrim(raw);
    for (const auto* g = XJS_NL_CONTAIN_VAGUE; g->w; g++) {
        const size_t n = wcslen(g->w);
        if (t.size() > n && _wcsnicmp(t.c_str(), g->w, n) == 0) return true;
    }
    return false;
}

/* 整串**只**是一个量词 (`很多` / `一大堆` / `上百个` / 疑问的 `多少` / `多少个`)：它说了"有个数"
   但没说是什么 —— 既不是能被数的主体，也不是子项名字。@一句话 的字面量兜底靠它挡掉
   (`文件夹里面有很多` 曾把 `很多` 读成"名字含很多的子项"，2026-10-22 矩阵实锤；
    `有多少` 同族，挡之前就落在"名字含『多少』的子项"上) */
bool XjsNlContainVagueOnly(const std::wstring& raw) {
    std::wstring t = XjsNlTrim(raw);
    for (const auto* g = XJS_NL_CONTAIN_VAGUE; g->w; g++) {
        const size_t n = wcslen(g->w);
        if (t.size() < n || _wcsnicmp(t.c_str(), g->w, n) != 0) continue;
        t = XjsNlTrim(t.substr(n));
        for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++) {      /* `很多个` */
            const size_t un = wcslen(*u);
            if (t.size() >= un && _wcsnicmp(t.c_str(), *u, un) == 0) { t = XjsNlTrim(t.substr(un)); break; }
        }
        return t.empty();
    }
    for (const wchar_t* const* p = XJS_NL_CONTAIN_ASK; *p; p++) {           /* `有多少` / `多少个` */
        const size_t n = wcslen(*p);
        if (t.size() < n || _wcsnicmp(t.c_str(), *p, n) != 0) continue;
        t = XjsNlTrim(t.substr(n));
        for (const wchar_t* const* u = XJS_NL_CONTAIN_UNIT; *u; u++) {
            const size_t un = wcslen(*u);
            if (t.size() >= un && _wcsnicmp(t.c_str(), *u, un) == 0) { t = XjsNlTrim(t.substr(un)); break; }
        }
        return t.empty();
    }
    return false;
}
/* 剥**句尾挂着的模糊量词** (`C盘里上周新建的几个` → `C盘里上周新建的`): 前缀条件的尾巴上
   挂着"几个/一些/好几十…"这类语气量词时, 后面的格式词走了尾段扩展名、量词残在前缀里
   —— 与"口语量词照旧剥"同一条口径 (裸 `几个视频` = 全部视频)。只有尾段扩展名前缀解析
   失败时的重试才用 (见 XjsNlAiSplit ⑫ 循环), 剥完空了不认。表即 XJS_NL_CONTAIN_VAGUE 一份 */
bool XjsNlContainVagueTailPeel(std::wstring* s) {
    if (!s) return false;
    std::wstring t = XjsNlTrim(*s);
    if (t.empty()) return false;
    for (const auto* g = XJS_NL_CONTAIN_VAGUE; g->w; g++) {
        const size_t n = wcslen(g->w);
        if (t.size() <= n || _wcsicmp(t.c_str() + t.size() - n, g->w) != 0) continue;
        std::wstring head = XjsNlTrim(t.substr(0, t.size() - n));
        if (head.empty()) return false;
        *s = head;
        return true;
    }
    return false;
}

bool XjsNlContainStartsPreOp(const std::wstring& raw) {
    for (const auto* p = XJS_NL_CONTAIN_PRE; p->w; p++) {
        if (p->cmp == 3 || wcslen(p->w) < 2) continue;   /* `就/才/只有` 那族是"正好", 与冠词语气同形, 不算 */
        if (raw.compare(0, wcslen(p->w), p->w) == 0) return true;
    }
    return false;
}
bool XjsNlContainOpMiddle(const std::wstring& raw, std::wstring* subject) {
    if (!subject) return false;
    std::wstring work = XjsNlTrim(raw);
    int cmp = 0;
    long long n = 0;
    std::wstring sub;
    if (!XjsNlContainTakeOpTail(&work, &cmp, &n, &sub)) return false;
    *subject = sub;
    return true;
}
/* 这串主体是不是**纯时长说法** (`半年` / `三个月` / `俩小时`)? 计数单位表刻意不收
   时间单位 (文件头注释), 所以时间档吃不下的时长 (`存了半年的文件` —— 正好还是至少
   说不清) 会落到包含档被当子项名收成恒空假条件; 整段就是时长 = 本段不成立 (红字)。
   `三分` 不在此列 (`分` 不是时长单位字, 评分三分是评分档的取值) */
static bool XjsNlContainIsDurationSpan(const std::wstring& s) {
    std::wstring t = XjsNlTrim(s);
    if (!t.empty() && t[0] == L'半') t = t.substr(1);
    else {
        size_t k = 0;
        while (k < t.size() && (iswdigit(t[k]) || XjsNlIsCnNum(t[k]))) k++;
        t = t.substr(k);
    }
    if (!t.empty() && t[0] == L'个') t = t.substr(1);
    static const wchar_t* const U[] = {
        L"小时", L"钟头", L"分钟", L"年", L"月", L"周", L"星期", L"礼拜", L"天", L"日", L"秒", NULL };
    for (const wchar_t* const* u = U; *u; u++)
        if (t == *u) return true;
    return false;
}

bool XjsNlContainTrailingNeg(const std::wstring& raw) {
    const std::wstring t = XjsNlTrim(raw);
    for (const wchar_t* const* p = XJS_NL_CONTAIN_TNEG; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() > n && _wcsicmp(t.c_str() + t.size() - n, *p) == 0) return true;
    }
    return false;
}

static bool XjsNlContainPartsMake(const std::wstring& raw, std::vector<XjsNlContainPart>* out) {
    if (!out) return false;
    out->clear();
    /* 否定式 (`没有视频和文档` / `没有视频或文档` / `不含视频`): 整串 = **每一类都必须是 0 个**。
       标记词在句首且后面还有内容才认; 值原样留给宿主编 Lua (Lua 侧同样过本函数)。
       语义取"都没有": 口语里 `没有A和B` 与 `没有A或B` 都指两样都没有, 不替用户把"和"
       读成"不是同时具备"; 所以 `或` 的分支在这里塌成同一组 AND (alt=0)。
       **出现 `但是/但` 时否定的辖域只到那一半** (`没有文件夹但是有视频` = 空目录 且 有视频),
       句首标记不整串剥, 交给每段自己的 `有/没有` 标记处理。
       `没有5个视频` 这类带个数的否定暂不支持 (计数语义会拧), 整段回假让上层报红字。 */
    std::wstring text = XjsNlTrim(raw);
    /* `有没有X` 是**疑问** ("到底有没有"), 不是"0 个": 这句曾被读成 正好 0 个, 语义整个反过来
       (2026-10-22 实测 `有没有昨天下载的视频`) —— 回假, 让上层报读不懂, 不替用户反推 */
    if (text.find(L"有没有") != std::wstring::npos) return false;
    bool wholeNeg = false;
    const bool hasContrast = text.find(L"但是") != std::wstring::npos ||
                             text.find(L"但") != std::wstring::npos;
    /* 句尾否定 (`一个文件都没有` / `连一个文件都没有`): 主语在前、否定在后, 与 `没有X` 同义。
       剥掉句尾的 都没有/都没/也不含, 可选的前导 `连/甚至` 一并剥掉 (2026-10-21 审计) */
    if (!hasContrast) {
        for (const wchar_t* const* p = XJS_NL_CONTAIN_TNEG; *p; p++) {
            const size_t n = wcslen(*p);
            if (text.size() > n && _wcsicmp(text.c_str() + text.size() - n, *p) == 0) {
                text = XjsNlTrim(text.substr(0, text.size() - n));
                if (text.compare(0, 1, L"连") == 0) text = XjsNlTrim(text.substr(1));
                else if (text.compare(0, 2, L"甚至") == 0) text = XjsNlTrim(text.substr(2));
                if (!text.empty()) wholeNeg = true;
                break;
            }
        }
    }
    if (!hasContrast && !wholeNeg) {
        /* `既没有A也没有B` / `也不含A` 同属整串否定 (2026-10-20 审计): 长词在前,
           剥掉一个就把后面的段交给 NEGSEP 切 */
        const size_t n = XjsNlContainNegAt(text, 0);
        if (n && text.size() > n) {
            text = XjsNlTrim(text.substr(n));
            wholeNeg = true;
        }
    }
    int alt = 0;                                      /* 第几个"或"分支 */
    bool nextMerge = false;                            /* 下一段是"每个…"附加说明 */
    bool nextNeg = false;                              /* 上一段已被 `没有/不含` 分隔, 本段是否定 */
    std::wstring cur;
    auto flush = [&]() -> bool {
        std::wstring t = XjsNlTrim(cur);
        cur.clear();
        if (t.empty()) return true;                  /* 空段 (连写两个分隔词) = 跳过, 不算错 */
        XjsNlContainPart p;
        p.alt = alt;
        p.merge = nextMerge;
        nextMerge = false;
        /* 每段自己的 `有/没有` (`没有文件夹但是有视频` / `有视频但是没有文件夹`):
           否定词先认, 免得 `有` 把 `没有` 的头啃掉; 剥完剩下的才是主体 */
        bool partNeg = nextNeg;
        nextNeg = false;
        {
            const size_t n = XjsNlContainNegAt(t, 0);
            if (n && t.size() > n) {
                t = XjsNlTrim(t.substr(n));
                partNeg = true;
            }
        }
        if (!partNeg) {
            static const wchar_t* const POS[] = {
                L"里面包含", L"里包含", L"包含", L"含有", L"带有", L"具有",
                L"里面有", L"里有", L"有", NULL
            };
            /* `有些视频` 的 `有些` 是模糊量词, 不是"有 + 些视频": 段首是模糊量时
               不剥 `有` (剥了就丢"至少 2 个", 2026-10-21 审计) */
            const bool vagueHead = XjsNlContainStartsVague(t);
            for (const wchar_t* const* q = POS; !vagueHead && *q; q++) {
                const size_t n = wcslen(*q);
                if (t.size() > n && _wcsnicmp(t.c_str(), *q, n) == 0) {
                    t = XjsNlTrim(t.substr(n));
                    break;
                }
            }
        }
        if (partNeg || wholeNeg) {
            std::wstring probe = t;
            int pc = 0; long long pn = 0;
            if (XjsNlContainTakeCount(&probe, &pc, &pn)) {
                /* `没有一个视频` = 一个都没有, 与 `没有视频` 同义 (口语的 `一个` 不是计数);
                   其余带个数的否定 (`没有5个视频`) 仍无口径, 回假让上层红字 */
                if (!(pc == 1 && pn == 1)) return false;
                t = probe;
            }
            p.cmp = 3;                               /* 正好 0 个 */
            p.n = 0;
            if (wholeNeg) p.alt = 0;                 /* 全串否定: `和`/`或` 都并成同一组 AND */
        } else if (XjsNlContainTakeAsk(&t)) {
            /* 疑问量词 (`有多少视频` 剥掉 `有` = `多少视频`): 这颗没有阈值, 段标 ask 让
               `@一句话` 落 `@统计:`、`@包含:` 红字; 剩下的那截才是被数的主体 */
            p.ask = true;
        } else {
            /* 区间计数 (`2到5个视频` / `2个视频以上5个视频以下`) = **两段同主体**:
               宿主一段一个计数器、段间 AND, 于是"≥2 且 ≤5"就是区间本身 (见 XjsNlContainTakeRange)。
               必须排在单段取数之前 —— 单段那边会把尾 `以下` 取走、再被头 `以上` 覆盖, 主体剩下
               `视频以上5个视频` (2026-10-20 用户实锤 `…的文件夹` 整句红字)。 */
            long long rlo = 0, rhi = 0;
            std::wstring rsubj;
            int rkind = -1;
            if (XjsNlContainTakeRange(&t, &rsubj, &rlo, &rhi, &rkind)) {
                XjsNlContainPart p2 = p;
                p.cmp = 1;  p.n = rlo;  p.subject = rsubj;   /* 下界: >= lo */
                p2.cmp = 5; p2.n = rhi; p2.subject = rsubj;  /* 上界: <= hi (不再 merge 进上一段) */
                p2.merge = false;
                if (rkind >= 0) { p.statKind = rkind; p2.statKind = rkind; }   /* 写了 `的总大小` 就是求和列 */
                out->push_back(p);
                out->push_back(p2);
                return true;
            }
            (void)XjsNlContainTakeCount(&t, &p.cmp, &p.n);   /* 带个数的: 主体已剥出来 */
        }
        p.subject = XjsNlTrim(t);
        /* 主体**尾上**挂着的数法标签不是子项名字的一部分: 留着既会被拿去 `db.match` 找
           "名字含程序的数量的子项", 又会让统计那颗拼出 `程序的数量数量` 这种列名; 求和那一族
           还决定这一段的数法 (列名与宿主累加器都换成 `总大小`)。
           带算子的写法 (`文件数量大于100`) 早在 TakeOpTail 里剥过了，两处不冲突 */
        (void)XjsNlContainTakeLabelTail(&p.subject, &p.statKind, false);
        if (p.subject.empty()) return false;
        /* 主体**头上**的 `左右/上下` 是约数语气 (`一百个左右文档` / `三十个上下视频` /
           `文件夹里3个左右视频`), 不是子项名 —— 原先留在主体里出
           {主体=左右视频;cmp=1;n=3} 恒空假条件 (2026-10-23 语料实锤的 P0)。剥掉并翻成
           同主体的两段区间 (±10%, 与尺寸档 `500兆左右` 同一条口径); 只有"至少 N"这一种
           底数翻得动, 正好/超过 与约数叠说的语义两头不确定 = 红字不猜 */
        if (p.subject.compare(0, 2, L"左右") == 0 || p.subject.compare(0, 2, L"上下") == 0) {
            p.subject = XjsNlTrim(p.subject.substr(2));
            if (!p.subject.empty() && p.subject[0] == L'的')   /* `一百个左右的文档` 的 `的` */
                p.subject = XjsNlTrim(p.subject.substr(1));
            if (p.subject.empty() || p.cmp != 1 || p.n <= 0) return false;
            const long long slack = p.n <= 10 ? 1 : p.n / 10;
            const long long lo = p.n - slack < 1 ? 1 : p.n - slack;
            XjsNlContainPart p2 = p;
            p.cmp = 1;
            p.n = lo;                    /* 下界: >= N±10% */
            p2.cmp = 5;
            p2.n = p.n + slack * 2;      /* 上界: lo 的对称侧 = 原数 + slack */
            p2.merge = false;
            out->push_back(p);
            out->push_back(p2);
            return true;
        }
        /* 整段主体是**纯时长说法** (`存了半年的文件` / `放了三个月的目录`): "放/存了多久"
           是时间档的话, 正好还是至少说不清时落到这里会被收成 {半年;cmp=0;n=1} =
           "有 1 个叫『半年』的子项" 恒空假条件 (2026-10-24 语料) —— 红字比假条件强 */
        if (XjsNlContainIsDurationSpan(p.subject)) return false;
        out->push_back(p);
        return true;
    };
    for (size_t i = 0; i < text.size();) {
        /* `及以上` / `及以内` / `及以下` 里的 `及` 是限定词的一部分, 不是 AND 分隔符:
           先在扫描层整词跳过, 否则 `5个及以上视频` 被切成 `5个` + `以上视频` 两段
           (2026-10-21 第六轮实锤)。限定词本身由 TakeCount 收 */
        {
            static const wchar_t* const QUALIFY[] = { L"及以上", L"及以内", L"及以下", NULL };
            const wchar_t* qh = NULL;
            size_t qn = 0;
            for (const wchar_t* const* p = QUALIFY; *p; p++) {
                const size_t n = wcslen(*p);
                if (text.compare(i, n, *p) == 0) { qh = *p; qn = n; break; }
            }
            if (qh) { cur += qh; i += qn; continue; }
        }
        /* ① "每个…" — 只结束当前段, 下一段标成附加说明 (不换分支) */
        {
            const wchar_t* hit = NULL;
            size_t hn = 0;
            for (const wchar_t* const* p = XJS_NL_CONTAIN_EACH; *p; p++) {
                const size_t n = wcslen(*p);
                if (text.compare(i, n, *p) == 0) { hit = *p; hn = n; break; }
            }
            if (hit) {
                if (!flush()) return false;
                nextMerge = true;
                i += hn;
                continue;
            }
        }
        /* ② "或"分支 (优先级低, 长词在前): 结束当前段, 换下一个分支 */
        {
            const wchar_t* hit = NULL;
            size_t hn = 0;
            for (const wchar_t* const* p = XJS_NL_CONTAIN_OR; *p; p++) {
                const size_t n = wcslen(*p);
                if (text.compare(i, n, *p) == 0) { hit = *p; hn = n; break; }
            }
            if (hit) {
                if (!flush()) return false;
                alt++;
                i += hn;
                continue;
            }
        }
        /* ②b 段中间的 `没有/不含` 也是 AND 分隔 (`没有图片没有视频` / `有视频没有文档`):
           只在 i>0 才当分隔, 句首那个已经由 wholeNeg / 每段否定处理。
           后面的段按否定计, 不再剥成肯定式 */
        if (i > 0) {
            const size_t nhn = XjsNlContainNegAt(text, i);
            if (nhn) {
                if (!flush()) return false;
                nextNeg = true;
                i += nhn;
                continue;
            }
        }
        /* ② "和" (优先级高): 只结束当前段, 分支不变 */
        const wchar_t* hit = NULL;
        size_t hn = 0;
        for (const wchar_t* const* p = XJS_NL_CONTAIN_AND; *p; p++) {
            const size_t n = wcslen(*p);
            if (text.compare(i, n, *p) == 0) { hit = *p; hn = n; break; }
        }
        if (hit) {
            /* `跟` 的复合词闸 (`客户跟进` / `跟踪记录` 不是并列): 跟 后面站着这些字时它是
               那个词的一半。同 不收 —— 相同/同时/同步 撞得太宽。这档原先漏收 跟 时
               `没有视频跟文档的文件夹` 整串成一个主体 → "名字不含『视频跟文档』的子项 = 0"
               恒真放行全部文件夹 (2026-11-13 审计; 扩展名/路径/时间三档的连接词表早收了 跟) */
            if (wcscmp(hit, L"跟") == 0 && i + 1 < text.size() &&
                wcschr(L"进踪随前上头", text[i + 1])) { cur += text[i++]; continue; }
            if (!flush()) return false;
            i += hn;
            continue;
        }
        cur += text[i++];
    }
    if (!flush() || out->empty()) return false;
    /* 尾段的**数法标签管整串**: `视频和文档的总大小` 说的是两列都求和 (口语里标签只写一次)；
       自己写了标签的那段照自己 (`视频的总大小和文档的数量` = 一列求和、一列计数)；
       整串都没写 = 计数 (与 `@统计:视频和文档` 一致)。归一放在这里 = 建列方与点名列方同一个结果 */
    int tail = out->back().statKind;
    if (tail < 0) tail = XJS_NLSTAT_COUNT;
    for (auto& p : *out) if (p.statKind < 0) p.statKind = tail;
    return true;
}
bool XjsNlContainParts(const std::wstring& raw, std::vector<XjsNlContainPart>* out) {
    /* 纯函数 (memo 机制同 xjs_nl.h 那张, 这里值是结构体就地图存一份):
       包含/统计档的切点扫描反复喂同一段说法, 每次都全表切段 (2026-10-30 语料实测热点) */
    struct Entry { bool ok; std::vector<XjsNlContainPart> parts; };
    static thread_local std::map<std::wstring, Entry> memo;
    if (memo.size() > 8192) memo.clear();
    {
        const auto it = memo.find(raw);
        if (it != memo.end()) {
            *out = it->second.parts;
            return it->second.ok;
        }
    }
    const bool ok = XjsNlContainPartsMake(raw, out);
    memo[raw] = Entry{ ok, ok ? *out : std::vector<XjsNlContainPart>() };
    return ok;
}
