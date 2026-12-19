#include "xjs_nl_crt.h"
/* xjs_nl_sort.cpp — "人话排序" → 引擎可排序字段 + 升降序
 * 契约见 xjs_nl.h。与其余各档同一条铁律: **读不懂 = 回假**, 绝不替用户猜一个字段。
 *
 * 为什么单独一个文件: 这套词表有两个消费者 —— `@排序:` 胶囊 (宿主) 与 `@一句话:` 拆句器
 * (按大小排序 / 最新的排前面 一类句子)。收在这里 = 两边同一张表, 不用像时间动词那样
 * 在两个文件里各抄一份再靠注释约定同步。
 *
 * 可排序字段是**引擎给的** (宿主取 xjs_result_GetAllSortFieldArray 递进来): 字段没开索引时
 * 那张表里就没有它, 于是 `@排序:创建时间` 自然读不懂 —— 本文件不查引擎状态, 只做词表匹配。
 * names 传空 = 跳过可排序性校验, 只用内置规范字段表认词 (@一句话 拆句器就这么调; 生成的那颗胶囊
 * 上链时宿主会带着真表再判一次, 那时开没开由胶囊的红字与状态栏交代)。 */
#include "xjs_nl.h"
#include <cwchar>
#include <cwctype>

/* 内置规范字段表 = 引擎排序字段名的全集 (数据串, 不译; 与 xjs_result_SetSortField 的取值对得上)。
   只在 names 为空时用于"认得出", 真上链仍以引擎那张表为准。
   唯一例外是 `扩展名`: 结果对象的按列排序不认它 (SetSortField 只有那 10 个数据库字段),
   但链尾那段 SQL 的 ORDER BY 认 Ext 列 (2026-11-06 用户实锤
   `SELECT * FROM alltable ORDER BY Ext DESC`), 宿主的认值闸与 SQL 列名映射都给它留了位 */
static const wchar_t* const XJS_NL_SORT_ALL[] = {
    L"文件评分", L"文件名", L"文件夹", L"创建时间", L"修改时间", L"访问时间",
    L"文件大小", L"文件属性", L"文件类型", L"别名", L"扩展名", L"层数", NULL
};

/* 方向词 (长词在前, 句首句尾都收)。缺省 = 降序, 与引擎默认排序方向一致 */
static const struct { const wchar_t* w; bool asc; } XJS_NL_SORT_DIR[] = {
    { L"从小到大", true }, { L"从少到多", true }, { L"由少到多", true }, { L"从旧到新", true }, { L"从老到新", true }, { L"从早到晚", true },
    { L"从低到高", true },
    /* `往` 字族与 `到` 字族同义 (`评分从高往低`, 2026-10-24 语料) */
    { L"从小往大", true }, { L"从旧往新", true }, { L"从老往新", true }, { L"从早往晚", true },
    { L"从低往高", true },
    { L"升序", true }, { L"正序", true }, { L"asc", true },
    { L"升", true }, { L"↑", true },
    { L"从大到小", false }, { L"从多到少", false }, { L"由多到少", false }, { L"从新到旧", false }, { L"从新到老", false }, { L"从晚到早", false },
    { L"从高到低", false },
    { L"从大往小", false }, { L"从新往旧", false }, { L"从新往老", false }, { L"从晚往早", false },
    { L"从高往低", false },
    { L"降序", false }, { L"倒序", false }, { L"desc", false },
    { L"降", false }, { L"↓", false }, { NULL, false }
};
/* 前后缀虚词: `按大小降序排列` / `以修改时间排序` / `sort by size`。
   只收**绝不可能出现在字段名里**的词 (裸"文件""时间"不许进来 —— 会啃掉真取值) */
static const wchar_t* const XJS_NL_SORT_LEAD[] = {
    L"sort by", L"order by", L"orderby", L"sortby", L"按照", L"依照", L"根据", L"请按", L"帮我按",
    L"按", L"以", L"用", L"拿", L"对", L"把", L"by", L"sort", L"order",
    /* 单字 `排` = `倒序排修改时间` 的中置动词 (方向词剥掉后它站在字段前面)。没有字段名
       含 `排`, 收它只补形状不抢取值 (2026-10-25 语料) */
    L"排", NULL
};
static const wchar_t* const XJS_NL_SORT_TAIL[] = {
    L"进行排序", L"排列顺序", L"排个顺序", L"排一下序", L"来排序", L"排一遍", L"排一下", L"排个序",
    /* `优先` = "X 排前面"的口语写法, 与 `排序` 同族。缺它时 `名称优先` 被名称档读成"文件名包含
       『优先』"这条字面量正则 (恒假且无红字, 2026-10-23 穷举实锤 P0), `大小优先` 一族则整句红字。
       同族基准: `按大小排序`/`按名称排序`/`按类型排序`/`按路径排序`/`按评分排序` 五条 */
    /* 单字 `来` 收 `按大小从大到小来` 这类"方向词后面跟个语气字"的收尾 (2026-10-24 实测:
       缺它整句红字, 尾巴=[来]); 值就是光杆 `来` 时剥完为空 → 回假, 不会误吞。
       `给` 同族 (`倒着给`, 2026-10-24 语料)。`给我` = `按体积从大到小给我排` 的中置语气
       (2026-10-24 语料: 缺它时尾巴=[排]); `多少` = `按文件数量多少排` (统计列点名的口语尾巴);
       `来一遍/一遍` = `按文件名倒着来一遍` */
    L"排序", L"排列", L"顺序", L"进行", L"排下序", L"排下", L"排", L"优先", L"来", L"给", L"给我",
    L"来一遍", L"一遍", L"多少", L"来一份", L"来个", L"的样子", L"sort", L"order", NULL
};
/* 短名 → 表里的规范字段 (表里叫 文件大小, 用户打 大小/体积)。
   英文一族照 `@排序:desc` 的既有口径收 (方向词早就收 asc/desc, 字段名却只认中文会别扭)。
   扩展名一族照分组维度表同一批同义词收 (后缀/格式→扩展名): 结果对象的按列排序不认这一列,
   但链尾 SQL 的 ORDER BY 认 Ext (2026-11-06 用户实锤), `@排序:扩展名` 产的就是那段 SQL */
static const struct { const wchar_t* from; const wchar_t* to; } XJS_NL_SORT_SYN[] = {
    { L"名称", L"文件名" }, { L"名字", L"文件名" }, { L"目录", L"文件夹" }, { L"路径", L"文件夹" },
    { L"体积", L"文件大小" }, { L"容量", L"文件大小" }, { L"大小", L"文件大小" }, { L"时间", L"修改时间" },
    /* `占用空间` / `所占空间` / `占用` 是"这一列有多大"的另一种说法 (尺寸档那边同一族标签词,
       排序这边原本缺 → `按占用空间排序` 整句读不懂, 2026-10-23 穷举) */
    { L"占用空间", L"文件大小" }, { L"所占空间", L"文件大小" }, { L"占用", L"文件大小" },
    { L"日期", L"修改时间" }, { L"最后修改时间", L"修改时间" }, { L"最近修改时间", L"修改时间" },
    /* `创建得早的放前面` 的 `创建` (助词 `得` 剥掉后剩它): `按创建排序` 也走这条 */
    { L"创建", L"创建时间" },
    /* `占地方大的排前面`: "这一列有多大"的口语 (与 `占用空间` 同族) */
    { L"占地方", L"文件大小" }, { L"占地", L"文件大小" },
    /* `创建日期` / `修改日期` / `访问日期` = "X列+日期"的连写: 短名换算不收它们时
       `按创建日期排序` 整词找不到字段 → 被拆句器当"前缀+尾段排序"切两次, 出
       创建+修改 两颗排序 (2026-10-23 真实语料实锤)。整词换算一步到位 */
    { L"创建日期", L"创建时间" }, { L"修改日期", L"修改时间" }, { L"访问日期", L"访问时间" },
    /* `改动时间晚的在前` 的 `改动时间` = 修改时间的口语 (2026-10-24 语料);
       裸 `改动` 与 裸 `创建` 对称 (`按改动排序` 曾红而 `按创建排序` 绿, 2026-10-29 补) */
    { L"改动时间", L"修改时间" }, { L"改动日期", L"修改时间" }, { L"改动", L"修改时间" },
    { L"最后访问时间", L"访问时间" }, { L"最近访问时间", L"访问时间" },
    /* 口语"最近的X"带 的 尾 (`最近打开的在前` / `修改晚的在前面` / `占空间大的在前`):
       尾上的 朝哪头 由 POS_TAIL 剥, 这里把带 的 的主语整词换算成字段 (2026-11-03 审计) */
    { L"最近打开的", L"访问时间" }, { L"最近看的", L"访问时间" }, { L"最近访问的", L"访问时间" },
    { L"最近修改的", L"修改时间" }, { L"最近改的", L"修改时间" }, { L"修改晚的", L"修改时间" },
    { L"占空间大的", L"文件大小" }, { L"占空间小的", L"文件大小" },
    { L"类型", L"文件类型" }, { L"分类", L"文件类型" }, { L"评分", L"文件评分" }, { L"分数", L"文件评分" },
    { L"字母", L"文件名" }, { L"属性", L"文件属性" },
    /* 扩展名 = 链尾 SQL 认 Ext 列 (见 XJS_NL_SORT_ALL 那条注释); 同义词与分组维度表同一批 */
    { L"后缀名", L"扩展名" }, { L"后缀", L"扩展名" }, { L"文件扩展名", L"扩展名" },
    { L"文件格式", L"扩展名" }, { L"格式", L"扩展名" },
    { L"extension", L"扩展名" }, { L"ext", L"扩展名" },
    { L"name", L"文件名" }, { L"file", L"文件名" }, { L"filename", L"文件名" },
    { L"folder", L"文件夹" }, { L"path", L"文件夹" },
    { L"size", L"文件大小" }, { L"date", L"修改时间" }, { L"modified", L"修改时间" },
    { L"created", L"创建时间" }, { L"ctime", L"创建时间" }, { L"mtime", L"修改时间" },
    { L"atime", L"访问时间" }, { L"accessed", L"访问时间" }, { L"type", L"文件类型" },
    { L"score", L"文件评分" }, { L"rating", L"文件评分" }, { L"alias", L"别名" },
    /* 目录深度 = 引擎现算列 Depth；`按深度排序` 是文件行按层数排，不是分组 */
    { L"深度", L"层数" }, { L"层级", L"层数" }, { L"目录深度", L"层数" },
    { L"目录层级", L"层数" }, { L"depth", L"层数" },
    { NULL, NULL }
};
/* 语义列 (引擎没有这一列): `下载时间` / `下载日期`。下载落地那一刻创建列与修改列同刻
   (与 xjs_time.cpp 的 XJS_W_VERB 口径同源), 所以候选 = 创建时间 → 修改时间, 由宿主带着
   引擎可排序字段表挑第一个**排得了**的 (创建列没开索引就用修改列, 与时间胶囊自动换列同一条路)。
   names 为空 (@一句话 拆句器) 时**原样回这个词**: 本模块不查引擎状态, 宿主编胶囊那次才落成真字段 ——
   胶囊上仍显示用户说的"下载时间", 同一句话在不同索引配置下都能排到真能排的那一列。 */
static const struct { const wchar_t* from; const wchar_t* to[3]; } XJS_NL_SORT_SEM[] = {
    { L"下载时间", { L"创建时间", L"修改时间", NULL } },
    { L"下载日期", { L"创建时间", L"修改时间", NULL } },
    /* `照片按拍摄时间排` 的 `拍摄时间` = 那张照片生成的一刻 (创建列, 与 `下载时间` 同源) */
    { L"拍摄时间", { L"创建时间", L"修改时间", NULL } },
    { L"拍摄日期", { L"创建时间", L"修改时间", NULL } },
    /* 裸动词形 (`按下载排序` / `按拍摄排序`): 与 下载时间/拍摄时间 同源, 缺它时整句红
       (2026-10-29 对账补) */
    { L"下载", { L"创建时间", L"修改时间", NULL } },
    { L"拍摄", { L"创建时间", L"修改时间", NULL } },
    { NULL, { NULL, NULL, NULL } }
};

static bool XjsNlSortAtHead(std::wstring& s, const wchar_t* w) {
    const size_t n = wcslen(w);
    if (s.size() < n || _wcsnicmp(s.c_str(), w, n) != 0) return false;
    s.erase(0, n); s = XjsNlTrim(s); return true;
}
static bool XjsNlSortAtTail(std::wstring& s, const wchar_t* w) {
    const size_t n = wcslen(w);
    if (s.size() <= n || _wcsicmp(s.c_str() + s.size() - n, w) != 0) return false;
    s.erase(s.size() - n); s = XjsNlTrim(s); return true;   /* 整词就是虚词时不许吃光 (回假由调用方判) */
}

/* XjsNlSortField 的"剥虚词→方向→字段名"三步, 单独成函数: LooseDir 的"<字段>+方向字"兜底
   也要用它认字段 (LooseDir 在 XjsNlSortField 最前调用, 直接互调会无限递归) */
static bool XjsNlSortFieldPlain(const std::vector<std::wstring>& names, const std::wstring& raw,
                                std::wstring* field, bool* asc) {
    std::wstring s = XjsNlTrim(raw);
    if (s.empty()) return false;
    /* ①+② 交替剥 (虚词 ↔ 方向词): `倒序排修改时间` 剥掉方向 `倒序` 后, 中间还站着
       LEAD `排` —— 单遍"先虚词后方向"到不了字段名 (2026-10-25 语料)。方向只认一次,
       后剥的覆盖先剥的 (`按大小降序升序` 这种矛盾写法按后说的算) */
    bool wantAsc = false;
    bool sawDir = false;
    for (;;) {
        bool cut = false;
        for (;;) {
            bool cut2 = false;
            for (const wchar_t* const* p = XJS_NL_SORT_LEAD; *p; p++)
                if (XjsNlSortAtHead(s, *p)) { cut2 = true; break; }
            for (const wchar_t* const* p = XJS_NL_SORT_TAIL; *p; p++)
                if (XjsNlSortAtTail(s, *p)) { cut2 = true; break; }
            if (!cut2) break;
            cut = true;
            if (s.empty()) return false;
        }
        for (const auto* d = XJS_NL_SORT_DIR; d->w; d++) {
            if (XjsNlSortAtHead(s, d->w) || XjsNlSortAtTail(s, d->w)) {
                wantAsc = d->asc; sawDir = true; cut = true; break;
            }
        }
        if (!cut) break;
        if (s.empty()) return false;
    }
    /* 名字默认升序在**字段认出之后**套用: `*asc = (!sawDir && 字段==文件名) ? true : wantAsc` */
    /* ③ 语义列 (`下载时间`): 引擎字段表在就挑第一个排得了的候选; 表不在 (@一句话) 就原样带给宿主
       —— 必须在短名换算与"唯一包含"之前, 否则 `下载时间` 含"时间"却没命中任何字段 */
    for (const auto* m = XJS_NL_SORT_SEM; m->from; m++) {
        if (_wcsicmp(s.c_str(), m->from) != 0) continue;
        if (names.empty()) { *field = s; *asc = wantAsc; return true; }
        for (const wchar_t* const* c = m->to; *c; c++)
            for (const auto& n : names)
                if (_wcsicmp(n.c_str(), *c) == 0) { *field = n; *asc = wantAsc; return true; }
        return false;
    }
    /* ④ 字段名三步找: 整词相等 → 短名换算 → "唯一包含"
       (`评分` 只命中 文件评分 ✓; `时间` 同时命中创建/修改/访问 = 有歧义 → 读不懂, 不替用户猜) */
    std::wstring want = s;
    for (const auto* y = XJS_NL_SORT_SYN; y->from; y++)
        if (_wcsicmp(s.c_str(), y->from) == 0) { want = y->to; break; }
    const wchar_t* const* canon = XJS_NL_SORT_ALL;
    std::vector<std::wstring> fallback;
    const std::vector<std::wstring>* pool = &names;
    if (names.empty()) { for (const wchar_t* const* p = canon; *p; p++) fallback.push_back(*p); pool = &fallback; }
    for (const auto& n : *pool)
        if (_wcsicmp(n.c_str(), s.c_str()) == 0 || _wcsicmp(n.c_str(), want.c_str()) == 0) {
            *field = n; *asc = (!sawDir && n == L"文件名") ? true : wantAsc; return true;
        }
    int only = -1, hits = 0;
    for (int i = 0; i < (int)pool->size(); i++)
        if ((*pool)[i].find(s) != std::wstring::npos) { only = i; hits++; }
    if (hits != 1) return false;
    *field = (*pool)[only]; *asc = (!sawDir && (*pool)[only] == L"文件名") ? true : wantAsc;
    return true;
}

/* 纯口语方向句 (`从大到小` / `大的排前面` / `最新的排前面` / `新的在前`):
   整句只有"大/小/新/旧 + 朝哪头", 一个字段名都没有。早前口径是"只写方向词 = 回假"
   (没有字段可排) —— 但这类句子的方向本身已经把字段说死了 (大/小 = 大小, 新/旧 = 时间),
   而且回假之后会落到尺寸档被读成"大文件"(`从大到小` 的尾巴曾剩 `到小`, 2026-10-23 实测)。
   **只在整串就是这个形状时认领**: 有任何别的字 (字段名/时间/条件) 就走原来的三步。
   2026-10-24: 补"朝后头"一族 (`排后面/在后/放最后`) —— 原口径"只收排前面一头"在实测中
   被 `小的排后面` 出两条假条件 (SIZE[小]+NAME[排结尾] 恒空) 推翻; X 在后头 = 方向翻转,
   语义无歧义, 两头都认比"一头绿一头假条件"强 */
static bool XjsNlSortLooseDir(const std::wstring& raw, std::wstring* field, bool* asc) {
    std::wstring t = XjsNlTrim(raw);
    /* `从A排到Z` 的 `排` 夹在中间 (`从…排到…`): 归一成 `从…到…` 再进 MAP (2026-10-24 实测
       缺它时整段被名称档吃成"名字含『从A排到Z』"恒空正则) */
    for (size_t at; (at = t.find(L"排到")) != std::wstring::npos; )
        t.replace(at, 2, L"到");
    /* `谁最大谁排前面` / `谁大谁排后面`: `谁X谁` = "X 的" 的口语倒装, X 是极性词 ——
       归一成 `X排前面` 走既有表。中间不是极性词的不动 (不猜) */
    for (size_t a = t.find(L'谁'); a != std::wstring::npos; a = t.find(L'谁', a + 1)) {
        const size_t b = t.find(L'谁', a + 1);
        if (b == std::wstring::npos) break;
        const std::wstring mid = t.substr(a + 1, b - a - 1);
        static const wchar_t* const POL[] = { L"最大", L"最小", L"最新", L"最旧",
                                              L"最高", L"最低", L"最晚", L"最早", L"最近",
                                              L"大", L"小", L"新", L"旧",
                                              L"高", L"低", L"早", L"晚", NULL };
        /* 刻意不收 多/少/最多/最少: 它们没有可映射的字段 (数什么说不清), 归一了只会
           出一颗读不懂的排序 —— 留给上层红字 */
        bool pol = false;
        for (const wchar_t* const* p = POL; *p; p++) if (mid == *p) { pol = true; break; }
        if (!pol) break;
        t.replace(a, b - a + 1, mid);       /* 谁X谁 → X */
    }
    /* `大的排前小的排后` / `大的在前小的在后` 一族: 前后两截说的是**同一列的同一个方向**
       (大前小后 = 大的在前), 后半截是前半截的复述 —— 从"朝后头"那截起整段截掉, 前半截
       照常剥方位。只在前半截真带"朝前头"说法时才截 (后半截单独出现时 `小的排后` 由
       BACK_TAIL 原路翻转; `从大到小` 这种整体方向词不含"朝前头"词, 不会被误截) */
    {
        static const wchar_t* const BK[] = { L"排在后面", L"放在后面", L"排后面", L"放后面",
                                             L"排在后", L"在后头", L"在后面", L"排后", L"放后",
                                             /* `新的在上旧的在下` 的 在上/在下 = 在前/在后 的
                                                竖版说法 (2026-10-25 语料) */
                                             L"在最下面", L"在最下头", L"在下面", L"在下头", L"在下",
                                             L"在后", L"靠后", NULL };
        for (const wchar_t* const* p = BK; *p; p++) {
            const size_t at = t.find(*p);
            if (at == std::wstring::npos || at == 0) continue;
            const std::wstring front = t.substr(0, at);
            static const wchar_t* const FR[] = { L"排前面", L"放前面", L"排前", L"放前",
                                                 L"在前头", L"在前面", L"在前", L"靠前",
                                                 L"在最上面", L"在最上头", L"在上面", L"在上头", L"在上",
                                                 NULL };
            for (const wchar_t* const* q = FR; *q; q++) {
                const size_t fn = wcslen(*q);
                const size_t pf = front.find(*q);
                if (pf == std::wstring::npos) continue;
                t = XjsNlTrim(front.substr(0, pf + fn));
                break;
            }
            break;
        }
    }
    /* `按文件名倒着来一遍` 的 `按`: LooseDir 的 MAP 是**整词**匹配, 引导介词不剥永远不中
       (2026-10-24 语料)。剥完不剩字 = 回假, 与"整串就是虚词"同一条口径 */
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = XJS_NL_SORT_LEAD; *p; p++)
            if (XjsNlSortAtHead(t, *p)) { cut = true; break; }
        if (!cut || t.empty()) break;
    }
    /* 尾部的"朝哪头"说法 (排前面/放在前面/在前/优先…) 先剥, 剥完才看剩下的是不是纯方向。
       表尾裸 `排` 收的是 `从新到旧排` 这类"方向词+单字排" (整词不带"序" —— 带它时整段被
       吞进名字字面量成恒空正则, 2026-10-23 真实语料 `昨天的视频从新到旧排`); 长词在前,
       `排列/排序` 不会被单字 `排` 抢先吃掉 */
    static const wchar_t* const POS_TAIL[] = {
        L"进行排序", L"排个顺序", L"排一下序", L"来排序", L"排一遍", L"排一下", L"排个序",
        L"排在最前面", L"排在最前头", L"排在前面", L"排在前头", L"排到前面", L"排在最前",
        L"放在最前面", L"放在前面", L"放到前面", L"在最前面", L"在前面", L"在前头",
        L"排在最上面", L"排在最上头", L"排在最上边", L"放在最上面", L"放在最上头", L"放在最上边",
        L"搁在最上面", L"搁在最上头", L"搁在最上边",
        L"排最上面", L"排最上头", L"排最上边", L"放最上面", L"放最上头", L"放最上边",
        L"搁最上面", L"搁最上头", L"搁最上边", L"搁最前", L"搁前面", L"搁前头",
        L"排最前头", L"放最前头", L"排前头", L"放前头", L"排到最前",
        /* `体积最大的在最上面` / `按文件名倒着来一遍` (2026-10-24 语料) */
        L"来一遍", L"一遍", L"在最上面", L"在最上头", L"在最上边",
        L"排最前面", L"放最前面", L"排在首位",
        /* `评分高的优先显示` 的 优先/最先 显示: **必须排在 `先显示` 之前** —— POS_TAIL 按表序
           取第一个命中, `先显示` 先中会把 优先显示 吃成 `…的优` (2026-10-25 语料) */
        L"优先显示", L"最先显示", L"优先排", L"最先",
        L"先给我", L"给我看看", L"先显示",
        /* `新的先看` / `新的先翻` / `看过的先过`: 先看 = 先显示同族 (2026-10-24 语料) */
        L"先看", L"先翻", L"先过",
        /* 裸位置词 (`最近的最上面` 不带动词, 2026-10-25 语料): 最上面/最前头 与 在最上面 同族;
           `越新的越靠前` 的第二个 `越` 与位置词连写, 整词收 (剥完剩 `越新的` 走 的-strip) */
        L"最上面", L"最上头", L"最上边", L"最前头", L"越靠前", L"越往前", L"越排前",
        /* `新的在上` 的竖版位置词 (与 在前 同族, 2026-10-25 语料) */
        L"在上面", L"在上头", L"在上",
        /* `时间新的往前挪` 的 `挪` = 放/搁 同族动词 (2026-10-25 语料); 往前/往后 与
           `往后放` 那族对称 */
        L"往前挪", L"往前放", L"往前靠", L"往前排", L"往前",
        L"排前面", L"排最前", L"排在前", L"放前面", L"放最前", L"靠前", L"优先",
        /* `大的排前(小的排后)` 截断后的前半截落点 (2026-10-24 语料; 截断在
           LooseDir 开头做, 截完的 `大的排前` 靠这条剥) */
        L"排前", L"放前",
        L"排列", L"排序", L"顺序", L"进行",
        /* 裸 `来` = `按时间近的来` / `文件名倒着来` 的收尾语气 (XJS_NL_SORT_TAIL 有它而
           这里没有 → 前者整句红字、后者落成 NAME[倒着来] 恒空假条件, 2026-10-25 语料) */
        L"来",
        L"在最前", L"在前", L"排", NULL
    };
    /* "朝后头"的同一族: 剥到就把方向**翻转** (`小的排后面` = 大的在前 = 降序)。
       `搁` 与 `下头/下面/底下` 族 = `小的搁最后` / `小的搁最下头` (2026-10-24 语料:
       缺它们时 `小的搁最后` 出 SIZE[小]+NAME[搁结尾] 两条假条件) */
    static const wchar_t* const BACK_TAIL[] = {
        L"排在最后面", L"排在最后头", L"放在最后面", L"放在最后头", L"放到最后面",
        L"排在最下面", L"排在最下头", L"排在最底下", L"放在最下面", L"放在最下头", L"放在最底下",
        L"搁在最后面", L"搁在最后头", L"搁在最下面", L"搁在最下头", L"搁在最底下",
        L"排在后面", L"排在后头", L"放在后面", L"放到后面", L"在最后面", L"在最后头",
        L"排最后面", L"放最后面", L"排后面", L"排最后", L"放后面", L"放最后", L"排在后",
        L"排最下面", L"排最下头", L"排最底下", L"放最下面", L"放最下头", L"放最底下",
        L"搁最后面", L"搁最后头", L"搁最后", L"搁下面", L"搁下头", L"搁后面", L"搁后头",
        /* `旧的往后放` / `往后靠` / `往后排` (2026-10-24 语料: `旧的放后面` 绿,
           `往后放` 那个语序整句红字); 裸 `排后/放后` = `大的排前小的排后` 的后半截
           单独成句时也要认 (与 POS 侧 排前/放前 对称)。
           **`越排后` 必须排在 `排后` 前面** —— 本表按表序取第一个尾命中, `越排后`
           以 `排后` 结尾, 排在后面就永远轮不到 (`评分低的越排后` 剥剩 `…越` 整段死,
           2026-11-07 对账修; POS 侧 `越排前` 本来就在 `排前` 前面) */
        L"越排后", L"往后头放", L"往后放", L"往后靠", L"往后排", L"排后", L"放后",
        /* `大文件垫底` 的 `垫底/垫后` 与 `搁最后` 同族; `往后挪` 与 POS 侧 往前挪 对称;
           `越靠后`/`越往后` 与 越靠前/越往前 对称 (2026-10-25 语料); 在下 = 在后 的竖版 */
        L"垫底", L"垫后", L"往后挪", L"越靠后", L"越往后",
        L"在下面", L"在下头", L"在下",
        L"在后头", L"在后面", L"在最后", L"靠后", L"在后",
        /* 与 POS 侧逐条对账补的镜像 (此前 `评分低的排后头`/`排到后面`/`在最下面`/
           `最下边` 族/`排在末位` 全红而 POS 侧兄弟全绿, 2026-10-29): 往后 = 往前 的镜像 */
        L"排到后面", L"排到最后", L"排在末位",
        L"排后头", L"放后头",
        L"在最下面", L"在最下头", L"在最下边",
        L"最下面", L"最下头", L"最下边",
        L"往后", NULL
    };
    bool sawTail = false;                  /* 剥到过"朝哪头"的词 = 这句真在说排序 */
    bool flip = false;                     /* 剥到的是"朝后头" = 方向翻转 */
    /* 裸 `来` 的词边界: 前一字是 过/回/出/起… 时它是复合词的一部分 (`名字倒过来` 的 MAP
       键带 `来`), 剥了就接不上 (2026-10-25 矩阵实锤); `倒着来`/`…的来` 的 来 才是语气壳 */
    const auto laiGlued = [](const std::wstring& x) {
        return x.size() >= 2 && x.back() == L'来' &&
               wcschr(L"过回出起进向来将历", x[x.size() - 2]) != NULL;
    };
    for (bool cut = true; cut;) {
        cut = false;
        for (const wchar_t* const* p = POS_TAIL; *p; p++) {
            const size_t n = wcslen(*p);
            if (n == 1 && (*p)[0] == L'来' && laiGlued(t)) continue;
            if (t.size() <= n || _wcsicmp(t.c_str() + t.size() - n, *p) != 0) continue;
            t = XjsNlTrim(t.substr(0, t.size() - n)); cut = true; sawTail = true; break;
        }
        if (!cut)
            for (const wchar_t* const* p = BACK_TAIL; *p; p++) {
                const size_t n = wcslen(*p);
                if (t.size() <= n || _wcsicmp(t.c_str() + t.size() - n, *p) != 0) continue;
                t = XjsNlTrim(t.substr(0, t.size() - n)); cut = true; sawTail = true; flip = !flip; break;
            }
        /* `的` 是句式助词 (`大的` / `最新的`): 剥完方位壳再剥它, 顺序反了 `最大的` 会被当成
           以 `的` 结尾而剥不掉 `最` */
        while (!t.empty() && (t.back() == L'的' || t.back() == L'地')) t.pop_back();
        t = XjsNlTrim(t);
    }
    while (!t.empty() && (t.back() == L'的' || t.back() == L'地')) t.pop_back();
    t = XjsNlTrim(t);
    if (t.empty()) return false;
    /* 单字方向 (`大`/`小`/`新`/`旧`) 只在**这句话真在说排序**时成立 —— 否则尾段切分会把
       `一个大文件` 的 `大` 当排序 (`XjsAiTrySortTail` 拿 `大` + `文件` 两截) → 尺寸条件
       变成排序条件。判据 = 剥到过方位/排序词 (`大的排前面` ✓ / `一个大的文件` ✗) */
    if (t.size() < 2 && !sawTail) return false;
    static const struct { const wchar_t* w; const wchar_t* f; bool asc; } MAP[] = {
        { L"从大到小", L"文件大小", false }, { L"从大到小排", L"文件大小", false },
        { L"大到小", L"文件大小", false }, { L"从大到小顺序", L"文件大小", false },
        { L"从小到大", L"文件大小", true }, { L"小到大", L"文件大小", true },
        { L"从新到旧", L"修改时间", false }, { L"从新到老", L"修改时间", false },
        /* `从早到晚` = 按时间正序 (早的在前): 方向词表里有它, LooseDir 的 MAP 没有 →
           `从早到晚排一下` 整句红字 (2026-10-25 语料) */
        { L"从早到晚", L"修改时间", true }, { L"从早往晚", L"修改时间", true },
        { L"从晚到早", L"修改时间", false }, { L"从晚往早", L"修改时间", false },
        { L"早到晚", L"修改时间", true },
        { L"新到旧", L"修改时间", false }, { L"新到老", L"修改时间", false },
        { L"从旧到新", L"修改时间", true }, { L"从老到新", L"修改时间", true },
        { L"旧到新", L"修改时间", true }, { L"老到新", L"修改时间", true },
        { L"最大", L"文件大小", false }, { L"最小", L"文件大小", true },
        /* `越` 字渐进族 (`创建时间越新的排前面` / `越新越靠前`): 渐进比较的方向唯一确定 ——
           越新/越大/越高 = 那头的值排前面 (降), 越旧/越小/越低 反之 (升)。多/少刻意不收
           (数什么说不清, 与 `谁X谁` POL 同一条口径) (2026-10-25 语料) */
        { L"越新", L"修改时间", false }, { L"越旧", L"修改时间", true },
        { L"越晚", L"修改时间", false }, { L"越早", L"修改时间", true },
        { L"时间越新", L"修改时间", false }, { L"时间越旧", L"修改时间", true },
        { L"日期越新", L"修改时间", false }, { L"日期越旧", L"修改时间", true },
        { L"创建时间越新", L"创建时间", false }, { L"创建时间越旧", L"创建时间", true },
        { L"修改时间越新", L"修改时间", false }, { L"修改时间越旧", L"修改时间", true },
        { L"越大", L"文件大小", false }, { L"越小", L"文件大小", true },
        { L"体积越大", L"文件大小", false }, { L"体积越小", L"文件大小", true },
        { L"评分越高", L"文件评分", false }, { L"评分越低", L"文件评分", true },
        { L"体积最大", L"文件大小", false }, { L"体积最小", L"文件大小", true },
        { L"占用最大", L"文件大小", false }, { L"占用最小", L"文件大小", true },
        { L"大", L"文件大小", false }, { L"小", L"文件大小", true },
        /* `时间新的在前` / `日期旧的在前`: 前缀是字段短名, 后半个才是方向 */
        { L"时间最新", L"修改时间", false }, { L"时间最旧", L"修改时间", true },
        { L"时间新", L"修改时间", false }, { L"时间旧", L"修改时间", true },
        { L"时间早", L"修改时间", true }, { L"时间晚", L"修改时间", false },
        /* `谁早谁排前面` 归一后落到 `早排前面` / `晚的排后面` (2026-10-30 十万句语料 d04)。
           这族**剥完"朝哪头"只剩裸 早/晚** —— POS_TAIL/BACK_TAIL 在 MAP 之前先跑,
           `早排前面` 的 `排前面` 到这一步早就剥掉了, 带尾巴的键整排是死条目; 能接住它的是
           光杆键 (裸 早 = 早的在前 = 升序, 裸 晚 = 降序, 与 时间早/时间晚 同极性)。
           光杆键前面有 `t.size() < 2 && !sawTail` 那道闸 —— 没说"朝哪头"的孤立 `早的`
           照旧不认 (2026-11-07 对账修: 8 个带尾键从未生效过, `谁早谁排前面` 一直红) */
        { L"早", L"修改时间", true }, { L"晚", L"修改时间", false },
        /* `最近打开的在前` / `修改晚的排前面` / `占空间小的在后` 一族: 带 的 主语 + 朝哪头。
           朝哪头由 POS_TAIL/BACK_TAIL 剥掉 (剥后翻转), 主语按**剥掉 的 的形**整词命中 ——
           极性烤在词里 (最近X的/修改晚的/占空间大的 = 那头的值排前面 = 降, 占空间小 = 升)。
           无条件剥 的 曾把主语啃成 `最近打开`, SYN (要带 的 的整词) 与 MAP 两头都查不到,
           整族红字 (2026-11-07 对账修)。裸主语 `最近打开的` (不带朝向) 由 FieldPlain 的
           SYN 整词换算接 (缺省降序), 两头不打架 */
        { L"最近打开", L"访问时间", false }, { L"最近看", L"访问时间", false },
        { L"最近访问", L"访问时间", false }, { L"最近修改", L"修改时间", false },
        { L"最近改", L"修改时间", false }, { L"修改晚", L"修改时间", false },
        { L"占空间大", L"文件大小", false }, { L"占空间小", L"文件大小", true },
        { L"日期最新", L"修改时间", false }, { L"日期最旧", L"修改时间", true },
        { L"日期新", L"修改时间", false }, { L"日期旧", L"修改时间", true },
        { L"日期早", L"修改时间", true }, { L"日期晚", L"修改时间", false },
        /* `名称从A到Z` = 按文件名升序: 不收时整段被名称档吃成"名字含『从A到Z』"的恒空
           正则 (2026-10-23 真实语料, 带"排序"二字的 `名称从A到Z排序` 也一样); _wcsicmp
           整词比较顺带覆盖 `从a到z` */
        { L"从A到Z", L"文件名", true }, { L"从Z到A", L"文件名", false },
        { L"名称从A到Z", L"文件名", true }, { L"名称从Z到A", L"文件名", false },
        { L"名字从A到Z", L"文件名", true }, { L"名字从Z到A", L"文件名", false },
        { L"文件名从A到Z", L"文件名", true }, { L"文件名从Z到A", L"文件名", false },
        { L"字母从A到Z", L"文件名", true }, { L"字母从Z到A", L"文件名", false },
        /* `类型从A到Z` = 按文件类型列 (引擎有 FileType 且可排); `扩展名从A到Z` 同族 ——
           Ext 走链尾 SQL 的 ORDER BY (2026-11-06 用户实锤), 与 `按扩展名排序` 同一出口 */
        { L"类型从A到Z", L"文件类型", true }, { L"类型从Z到A", L"文件类型", false },
        { L"扩展名从A到Z", L"扩展名", true }, { L"扩展名从Z到A", L"扩展名", false },
        { L"后缀从A到Z", L"扩展名", true }, { L"后缀从Z到A", L"扩展名", false },
        /* 无 `从` 形 (`按名称A到Z` / `扩展名A到Z`): 同一句话的换序写法, 缺它时整句红
           (2026-11-13 审计)。裸 `A到Z` 也收 —— A到Z 三个字自己就说完了朝向 */
        { L"名称A到Z", L"文件名", true }, { L"名称Z到A", L"文件名", false },
        { L"名字A到Z", L"文件名", true }, { L"名字Z到A", L"文件名", false },
        { L"文件名A到Z", L"文件名", true }, { L"文件名Z到A", L"文件名", false },
        { L"字母A到Z", L"文件名", true }, { L"字母Z到A", L"文件名", false },
        { L"类型A到Z", L"文件类型", true }, { L"类型Z到A", L"文件类型", false },
        { L"扩展名A到Z", L"扩展名", true }, { L"扩展名Z到A", L"扩展名", false },
        { L"后缀A到Z", L"扩展名", true }, { L"后缀Z到A", L"扩展名", false },
        { L"A到Z", L"文件名", true }, { L"Z到A", L"文件名", false },
        { L"字母序", L"文件名", true },
        /* `文件名倒着排` 的 `倒着`: 文件名的自然序 = A..Z, 倒着 = 降序。剥掉尾 `排` 后剩
           这几形 (2026-10-24 实测缺它时整段被名称档吃成"名字含『倒着排』"恒空正则) */
        { L"文件名倒着", L"文件名", false }, { L"名字倒着", L"文件名", false },
        { L"名称倒着", L"文件名", false }, { L"文件名倒序", L"文件名", false },
        /* `名字倒过来排` 一族 (2026-10-24 语料): 与 `倒着` 同义, 剥掉尾 `排` 后整词命中 */
        { L"文件名倒过来", L"文件名", false }, { L"名字倒过来", L"文件名", false },
        { L"名称倒过来", L"文件名", false }, { L"倒过来", L"文件名", false },
        /* `名字反过来排` 同族 + `名字按字母顺序反过来排` 的字母序 (2026-10-24 语料:
           缺它们时整段被名称档吃成"名字含『反过来排』"恒空正则) */
        { L"文件名反过来", L"文件名", false }, { L"名字反过来", L"文件名", false },
        { L"名称反过来", L"文件名", false }, { L"反过来", L"文件名", false },
        { L"字母顺序", L"文件名", true }, { L"按字母顺序", L"文件名", true },
        /* `名字首字母排序` / `按名字拼音排` (2026-10-24 语料): 首字母/拼音 = 文件名的
           自然顺序 (引擎名字列就是按它排的)。缺它们时 `首` 被名称档收成"名字含『首』"
           恒空假条件、`拼音排` 整句红字 */
        { L"名字首字母", L"文件名", true }, { L"名称首字母", L"文件名", true },
        { L"首字母", L"文件名", true },
        { L"名字拼音", L"文件名", true }, { L"名称拼音", L"文件名", true },
        { L"拼音顺序", L"文件名", true }, { L"拼音序", L"文件名", true }, { L"拼音", L"文件名", true },
        /* `按照修改先后排` / `按时间先后排`: 先后 = 早的在前 = 升序 (2026-10-24 语料) */
        { L"修改先后", L"修改时间", true }, { L"创建先后", L"创建时间", true },
        { L"时间先后", L"修改时间", true },
        /* `最早创建的放最上边` / `最新创建的排前面` (2026-10-24 语料): 方向与字段连写 */
        { L"最早创建", L"创建时间", true }, { L"最新创建", L"创建时间", false },
        { L"最早修改", L"修改时间", true }, { L"最新修改", L"修改时间", false },
        /* `最近下载的搁最上头` = 按下载时间 (创建列, 与语义列 `下载时间` 同源) 降序 */
        { L"最近下载", L"创建时间", false }, { L"最新下载", L"创建时间", false },
        { L"最新", L"修改时间", false }, { L"最旧", L"修改时间", true }, { L"最老", L"修改时间", true },
        { L"最早", L"修改时间", true },
        /* `最近的排最前` / `创建日期最晚的在后` 的极性词 (2026-10-24 语料): `最近` 与 `最新`
           同义, `最晚/最迟` 与 `最旧` 反向 (晚的在前 = 降序) */
        { L"最近", L"修改时间", false }, { L"最晚", L"修改时间", false }, { L"最迟", L"修改时间", false },
        { L"新", L"修改时间", false }, { L"旧", L"修改时间", true }, { L"老", L"修改时间", true },
        { NULL, NULL, false }
    };
    for (const auto& m : MAP) {
        if (!m.w) break;                       /* 表尾哨兵: range-for 会走到它, `_wcsicmp(_, NULL)` 直接 fast-fail */
        if (_wcsicmp(t.c_str(), m.w) != 0) continue;
        *field = m.f; *asc = flip ? !m.asc : m.asc;
        return true;
    }
    /* `<字段名>+方向字` (`评分高的在前` / `体积小的排前面` / `修改时间最新的优先`): 方向字与
       字段名的组合无穷多, 枚举必漏。剥掉尾上的方向字, 剩下的串**整词**等于规范字段或短名换算
       表命中才按那个方向读 —— **不走"唯一包含"** (那条宽路会把 `按大小排序` 剥掉 `排序` 后
       剩 `按大小`, 尾字 `小` 再剥掉 `按大` 又命中"文件大小", 整句被抢成升序, 2026-10-24
       矩阵 8 条实锤)。字段认不出 = 不猜 */
    static const struct { const wchar_t* w; bool asc; } LOOSE_ADJ[] = {
        { L"最大", false }, { L"最新", false }, { L"最高", false }, { L"最晚", false }, { L"最迟", false },
        { L"最小", true }, { L"最旧", true }, { L"最老", true }, { L"最低", true }, { L"最早", true },
        { L"大", false }, { L"新", false }, { L"高", false }, { L"晚", false },
        { L"小", true }, { L"旧", true }, { L"老", true }, { L"低", true }, { L"早", true },
        /* `时间近的排最前面` / `时间远的排后面`: 近 = 新 (晚的在前), 远 = 旧 (2026-10-24 语料) */
        { L"近", false }, { L"远", true },
        { NULL, false }
    };
    for (const auto& a : LOOSE_ADJ) {
        if (!a.w) break;
        const size_t n = wcslen(a.w);
        if (t.size() <= n || _wcsicmp(t.c_str() + t.size() - n, a.w) != 0) continue;
        std::wstring rest = XjsNlTrim(t.substr(0, t.size() - n));
        /* `创建得早的放前面` 的助词 `得` (字段与方向之间): 剥掉再认字段 —— 没有字段名
           以 `得` 结尾, 不误伤 */
        if (rest.size() > 1 && rest.back() == L'得') rest = XjsNlTrim(rest.substr(0, rest.size() - 1));
        if (rest.empty() || rest.size() < 2) continue;
        /* 窄解析: 整词 == 规范字段, 或短名换算命中 (评分→文件评分 / 体积→文件大小 …) */
        std::wstring want = rest, f;
        for (const auto* y = XJS_NL_SORT_SYN; y->from; y++)
            if (_wcsicmp(rest.c_str(), y->from) == 0) { want = y->to; break; }
        bool hitField = false;
        for (const wchar_t* const* p = XJS_NL_SORT_ALL; *p; p++)
            if (_wcsicmp(*p, rest.c_str()) == 0 || _wcsicmp(*p, want.c_str()) == 0) { f = *p; hitField = true; break; }
        if (!hitField) continue;
        *field = f;
        *asc = flip ? !a.asc : a.asc;
        return true;
    }
    return false;
}

bool XjsNlSortField(const std::vector<std::wstring>& names, const std::wstring& raw,
                    std::wstring* field, bool* asc) {
    if (!field || !asc) return false;
    std::wstring s = XjsNlTrim(raw);
    if (s.empty()) return false;
    /* `由高到低` = `从高到低` 的另一种介词; `<从X到Y>排<字段>` (`由高到低排评分`) 字段挂在
       "排"后面 —— 归一成 `字段+从X到Y` 那个已验证的形状 (FieldPlain 的方向词句尾认法)。
       **字段部分必须是真字段短名** (`从大到小排一下` 的"一下"不是, 不许乱搬) */
    {
        static const wchar_t* const PAIR[] = { L"高到低", L"低到高", L"大到小", L"小到大",
                                               L"新到旧", L"旧到新", L"多到少", L"少到多",
                                               L"早到晚", L"晚到早", NULL };
        for (const wchar_t* const* p = PAIR; *p; p++) {
            std::wstring pat = std::wstring(L"由") + *p;
            for (size_t at2; (at2 = s.find(pat)) != std::wstring::npos; )
                s.replace(at2, 1, L"从");
        }
        for (const wchar_t* const* p = PAIR; *p; p++) {
            const std::wstring dirp = std::wstring(L"从") + *p;
            if (s.compare(0, dirp.size(), dirp) != 0) continue;
            const size_t at2 = s.find(L'排', dirp.size());
            if (at2 == std::wstring::npos || at2 + 1 >= s.size()) break;
            const std::wstring fw = XjsNlTrim(s.substr(at2 + 1));
            bool okField = false;
            for (const auto* y = XJS_NL_SORT_SYN; y->from; y++)
                if (_wcsicmp(fw.c_str(), y->from) == 0) { okField = true; break; }
            if (!okField)
                for (const wchar_t* const* c = XJS_NL_SORT_ALL; *c; c++)
                    if (_wcsicmp(fw.c_str(), *c) == 0) { okField = true; break; }
            if (okField) s = fw + dirp;
            break;
        }
    }
    if (XjsNlSortLooseDir(s, field, asc)) return true;
    return XjsNlSortFieldPlain(names, s, field, asc);
}

/* 只认**带排序标记**的片段 —— 给 @一句话 拆句器用 (胶囊那侧走 XjsNlSortField, 不要求标记)。
   为什么必须加这道闸: 三步找里的"唯一包含"是为整颗取值设计的 (`@排序:大` 想说的是 文件大小,
   合理), 但拆句器会拿任意**尾段**来试, 于是 `大`→文件大小、`修改`→修改时间、`文件夹`→文件夹
   全是假阳性 (2026-10-20 实测: `找一个文件夹` 被拆成 扩展名:文件 + 排序:文件夹)。
   要求句子里真出现"按/排序/顺序/升/降…"才允许按排序读 —— 这些词没有一个出现在字段名里。 */
bool XjsNlSortPhrase(const std::wstring& raw, std::wstring* field, bool* asc) {
    static const std::vector<std::wstring> kNoGate;   /* 空表 = 不做可排序性校验 (见 xjs_nl.h) */
    if (raw.empty()) return false;
    /* `由旧到新` / `评分由低到高`: `由X到Y` 先归一成 `从X到Y` —— 标记闸按词表找
       "排序标记", `由` 形不在任何表里, 不归一就过不了闸 (2026-10-24 语料; 归一与
       XjsNlSortField 顶部那一份同一段词表) */
    std::wstring norm = raw;
    {
        static const wchar_t* const PAIR[] = { L"高到低", L"低到高", L"大到小", L"小到大",
                                               L"新到旧", L"旧到新", L"多到少", L"少到多",
                                               L"早到晚", L"晚到早", NULL };
        for (const wchar_t* const* p = PAIR; *p; p++) {
            std::wstring pat = std::wstring(L"由") + *p;
            for (size_t at2; (at2 = norm.find(pat)) != std::wstring::npos; )
                norm.replace(at2, 1, L"从");
        }
    }
    /* 纯口语方向句 (`从大到小` / `新的在前` / `最新的排前面`) 先认领: 下面两道闸
       (标记词 must-have + "剥完不足两字就回假") 都是为**取字段名**设计的,
       而这族句子里一个字段名都没有 —— 走到闸前就被判死 (2026-10-23 实测) */
    {
        std::wstring f;
        bool a = false;
        if (XjsNlSortLooseDir(norm, &f, &a)) {
            if (field) *field = f;
            if (asc) *asc = a;
            return true;
        }
    }
    /* 标记词表里英文是小写, 判定前先折一次大小写 (`Sort by Size` 也算标记)。
       **单字 LEAD 词只在打头才算标记**: LEAD 子串命中会把 `占用大于100M` 的 `用` 当成
       排序标记, 整句被抢成 SORT(文件大小)+SIZE 两颗 (2026-10-25 语料)。TAIL 侧的单字
       (排/来/给) 不限位置 —— `名字倒过来排` 的 `排` 在句尾当标记是正路 (矩阵锁) */
    std::wstring low = norm;
    for (auto& ch : low) ch = towlower(ch);
    auto has = [&low](const wchar_t* const* tab, bool leadSide) {
        for (const wchar_t* const* p = tab; *p; p++) {
            const size_t at = low.find(*p);
            if (at == std::wstring::npos) continue;
            if (leadSide && wcslen(*p) == 1 && at != 0) continue;
            return true;
        }
        return false;
    };
    bool marked = has(XJS_NL_SORT_LEAD, true) || has(XJS_NL_SORT_TAIL, false);
    for (const auto* d = XJS_NL_SORT_DIR; !marked && d->w; d++)
        if (low.find(d->w) != std::wstring::npos) marked = true;
    if (!marked) return false;
    /* 拆句器拿的是任意**尾段**, 单字残段走"唯一包含"会命中字段名里的一个字:
       `按分类排序` 曾被切成 `按分` + `类排序` 两截, 各命中 文件评分 / 文件类型 → 两颗排序
       (2026-10-22 实测)。剥完虚词与方向词后不足两个字 = 这一截不是一个字段名 → 回假。
       胶囊整颗值 (`@排序:大`) 仍允许单字, 那道口径在 XjsNlSortField 里没动 */
    {
        std::wstring t = raw;
        for (;;) {
            bool cut = false;
            for (const wchar_t* const* p = XJS_NL_SORT_LEAD; *p; p++)
                if (XjsNlSortAtHead(t, *p)) { cut = true; break; }
            for (const wchar_t* const* p = XJS_NL_SORT_TAIL; *p; p++)
                if (XjsNlSortAtTail(t, *p)) { cut = true; break; }
            for (const auto* d = XJS_NL_SORT_DIR; !cut && d->w; d++)
                if (XjsNlSortAtHead(t, d->w) || XjsNlSortAtTail(t, d->w)) cut = true;
            if (!cut) break;
            if (t.empty()) break;
        }
        if (XjsNlTrim(t).size() < 2) return false;
    }
    return XjsNlSortField(kNoGate, norm, field, asc);
}
