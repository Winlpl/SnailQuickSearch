#include "xjs_nl_crt.h"
/* xjs_nl_ai_group.cpp — @一句话拆句器的分组查询族认领（自 xjs_nl_ai.cpp 拆分，契约见 xjs_nl.h） */
#include "xjs_nl_ai_int.h"

/* ==================== 分组查询族与 `@分组:` 档 ====================
 * 引擎没有"重复"这一列, 但 SQL 能按列分组 —— 这一族把这些说法编成**一颗 `@分组:` 胶囊**,
 * 屏幕上就是一棵列表树 (每组一行, 点开看成员)。四条纪律:
 *  ① 范围/类型/时间这些修饰**不折进分组语句**: 摘掉分组用语后剩下的半句交回原链路, 路径/格式/
 *     大小/时间/名字各成一颗普通胶囊 —— 多重搜索逐段收窄, 而带 ORDER BY 的一段自动排链尾
 *     (宿主 XjsStagePrio), 所以分组阶段扫的就是前面各段筛完的候选 (早先"聚合拿不到当前链、
 *     必须折进 WHERE"的口径已推翻);
 *  ② `重复` **默认按内容** —— `GROUP BY MD5(FileContent)`。用户说"重复的文件"问的就是"是不是同一份
 *     东西" (2026-11-02 用户口径"重复的文件 正常是文件内容哦 你可以用md5 正常的话除非用户指明的说是文件名")。
 *     代价如实承担: 逐个打开文件算哈希, 全库一趟几十秒起步, 还受"正文读取上限"那条规则限制;
 *     只有用户**点名名字** (`重名` / `同名` / `名字相同` / `文件名重复`) 才走元数据快筛 (秒出, 但同名 ≠ 内容相同);
 *  ③ 剩下的半句交给原链路, 原链路读不懂 = 整条回假, 让句子照旧跑普通搜索并响亮报错,
 *     不许悄悄丢掉用户说过的条件;
 *  ④ **胶囊上是说法, 不是整条 SQL** (2026-11-02 用户口径"增加一个 @分组:标签, 不要直接用 @SQL:"):
 *     `@分组:扩展名` / `@分组:重复,至少3份` / `@分组:修改日期=月,前10组` —— 用户看得见这一维,
 *     改一个词就换一维。维度表 XJS_GROUP_DIMS 与本模块的 `XjsNlGroupSql` 是**唯一一份事实源**:
 *     拆句器 (说法→维度) 与宿主建段 (维度→SQL) 都从这里取, 不会漂。
 * 触发词必须**不带名称标签**才认: `文件名叫重复` 说的是这个文件叫什么, 不是要找重复 —— 留给名称档 */

/* 分组维度表: 一行 = 一维。**"说法→查询"的唯一事实源** —— `@分组:` 的值、拆句器的两张说法表
 * (触发词表 / 维度词表) 都按序号指到这里, 加一维 = 这里加一行 + 说法表里加一个词。
 * 日期维例外: cols/key 留空, 由 SQL 编译端按单位现拼 `DATE_TRUNC('month', ModTime)`
 * (引擎的 时间函数 表里有 DATE_TRUNC, 单位 day/week/month/year/hour) */
struct XjsGroupDim {
    const wchar_t* word;        /* 规范维度词 = 胶囊值里那一段 */
    const wchar_t* cols;        /* SELECT 的分组列 + 聚合列 */
    const wchar_t* key;         /* GROUP BY 的表达式 */
    const wchar_t* order;       /* ORDER BY 片段 (恒非空: 这一段要靠它排到链尾) */
    const wchar_t* having;      /* 非空 = 这一维的默认阈值 ("只留有成份的"那一类) */
    const wchar_t* timeCol;     /* 非空 = 日期维, 按这一列现拼表达式 */
    /* 日期维依赖的**索引可选字段**档号 (XQD_MTIME/CTIME/ATIME; 0 = 不依赖)。
       字段闸门在宿主 (模块不查引擎状态), 但它得知道"这一维要哪一列开了才查得动" ——
       与时间三档同一条口径: 没开就红字交代, 不摆一条恒空的查询 */
    int timeDim;
    /* 没有档号、但同样吃**可选索引字段**的那一维: 这里直接给引擎字段名 (宿主拿去问
       xjs_db_IsFieldEnabled)。日期维走上面那条档号 (字段名在宿主的 XJS_DIMS 那张表里, 不抄第二份);
       `别名` 没有对应档位, 只能给名字 —— 没勾这一列时 `GROUP BY Alias` 恒空, 与日期维同一条闸 */
    const wchar_t* fieldKey;
};
enum { XJGD_DUP = 0, XJGD_NAME_DUP, XJGD_SIZE_DUP, XJGD_MD5, XJGD_EXT, XJGD_TYPE, XJGD_NAME,
       XJGD_SIZE, XJGD_SCORE, XJGD_ALIAS, XJGD_FOLDER, XJGD_PATH, XJGD_DRIVE, XJGD_LETTER,
       XJGD_BAND, XJGD_MTIME, XJGD_CTIME, XJGD_ATIME, XJGD_NAME_LEN, XJGD_PATH_LEN,
       XJGD_DEPTH, XJGD_N };
static const XjsGroupDim XJS_GROUP_DIMS[XJGD_N] = {
    /* 找重复 = **按内容** (MD5)。`内容相同` `一模一样` 这些说法是同义词, 都折到这一行
       (见 XJS_AI_GROUPS / XJS_AI_GROUP_DIMS) —— 一维一份 SQL, 不摆两行同形的 */
    { L"重复",     L"MD5(FileContent), COUNT(*)", L"MD5(FileContent)", L"COUNT(*) DESC", L"COUNT(*) > 1", NULL },
    /* 名字级快筛 (元数据, 几十万文件秒出; 同名 ≠ 内容相同) —— 用户点名"名字"才走这一行 */
    { L"重名",     L"FName, COUNT(*), SUM(Size)", L"FName",            L"COUNT(*) DESC", L"COUNT(*) > 1", NULL },
    /* 大小级快筛 (同样不读文件): `大小相同的文件` 问的是"哪几个文件撞上同一个大小" */
    { L"同大小",   L"Size, COUNT(*), SUM(Size)",  L"Size",             L"COUNT(*) DESC", L"COUNT(*) > 1", NULL },
    /* 汇总 (每类都出一行, 不筛"有没有成份的") */
    { L"内容",     L"MD5(FileContent), COUNT(*)", L"MD5(FileContent)", L"COUNT(*) DESC", NULL, NULL },
    { L"扩展名",   L"Ext, COUNT(*), SUM(Size)",   L"Ext",              L"COUNT(*) DESC", NULL, NULL },
    { L"类型",     L"FileType, COUNT(*), SUM(Size)", L"FileType",      L"COUNT(*) DESC", NULL, NULL },
    { L"文件名",   L"FName, COUNT(*), SUM(Size)", L"FName",            L"COUNT(*) DESC", NULL, NULL },
    { L"大小",     L"Size, COUNT(*)",             L"Size",             L"COUNT(*) DESC", NULL, NULL },
    { L"评分",     L"Score, COUNT(*)",            L"Score",            L"Score DESC",    NULL, NULL },
    /* 别名 = 引擎的 Alias 列 (没起别名的文件全落进一个空键组, 那就是"没起名的有多少")。
       Alias 是**可选索引字段**, 没勾时这一维恒空 → 走字段闸门 (fieldKey 给引擎字段名) */
    { L"别名",     L"Alias, COUNT(*), SUM(Size)", L"Alias",            L"COUNT(*) DESC", NULL, NULL,
      0, L"别名" },
    { L"父文件夹", L"ParentName, COUNT(*), SUM(Size)", L"ParentName",  L"SUM(Size) DESC",NULL, NULL },
    { L"路径",     L"ParentPath, COUNT(*), SUM(Size)", L"ParentPath",  L"SUM(Size) DESC",NULL, NULL },
    /* 盘符 = 引擎的 RootDir 列 (`C:`, 现算列、入库恒大写、无需开字段开关)。**不再用
       SUBSTRING(Path,1,2) 现切** (2026-11-04 用户口径): 盘符本来就是一列, 自己切字符串
       等于把引擎算好的东西再算一遍 —— 大小写混着写时会切出 `D:` 与 `d:` 两组,
       而且 UNC 路径切出来只是 `\\`。RootDir 与 Path 同源现算, 组键直接就是显示文本 */
    { L"盘符",     L"RootDir, COUNT(*), SUM(Size)", L"RootDir",
      L"SUM(Size) DESC", NULL, NULL },
    /* 首字母 = 名字第一个字符 (A-Z / 汉字)。默认按组键排 = 字母表顺序, 不是份数 —— "按首字母分组"
       要的是 A-Z 那张表 */
    { L"首字母",   L"UPPER(SUBSTRING(FName,1,1)), COUNT(*)", L"UPPER(SUBSTRING(FName,1,1))",
      L"UPPER(SUBSTRING(FName,1,1)) ASC", NULL, NULL },
    /* 大小区间 = 档位 (引擎没有"区间"这一列, 用 CASE 现切)。标签写 ASCII 宽度单位, 不占文案。
       默认按最小的档在前 (MIN(Size) 升序) —— "各档占多少"看的是从小到大那一排 */
    { L"大小区间", L"CASE WHEN Size < '1K' THEN '<1K' WHEN Size < '1M' THEN '1K-1M' "
                     L"WHEN Size < '100M' THEN '1M-100M' WHEN Size < '1G' THEN '100M-1G' "
                     L"ELSE '>1G' END, COUNT(*), SUM(Size)",
      L"CASE WHEN Size < '1K' THEN '<1K' WHEN Size < '1M' THEN '1K-1M' "
       L"WHEN Size < '100M' THEN '1M-100M' WHEN Size < '1G' THEN '100M-1G' ELSE '>1G' END",
      L"MIN(Size) ASC", NULL, NULL },
    /* 日期维: 按单位分桶 (默认按天), 排序仍按份数 —— 引擎对表达式排序没进过文档, 不赌。
       末列 = 这一维要哪个索引字段开了才查得动 (宿主据此走字段闸门, 与时间三档同口径) */
    { L"修改日期", NULL, NULL, L"COUNT(*) DESC", NULL, L"ModTime", XQD_MTIME },
    { L"创建日期", NULL, NULL, L"COUNT(*) DESC", NULL, L"CreateTime", XQD_CTIME },
    { L"访问日期", NULL, NULL, L"COUNT(*) DESC", NULL, L"AccessTime", XQD_ATIME },
    /* 文件名/路径长度：引擎的 LENGTH() 已实测可 GROUP BY（`LENGTH(FName)` 回 10 组）。
       组键按长度升序，用户问的是"各长度有多少"，不是"哪个长度文件最多"。 */
    { L"文件名长度", L"LENGTH(FName), COUNT(*)", L"LENGTH(FName)",
      L"LENGTH(FName) ASC", NULL, NULL },
    { L"路径长度", L"LENGTH(ParentPath), COUNT(*)", L"LENGTH(ParentPath)",
      L"LENGTH(ParentPath) ASC", NULL, NULL },
    /* 层数 = 引擎现算的 Depth 列（排序/条件档已用，实测可 GROUP BY）。
       组键按层数升序：用户问的是"各层有多少"，不是"哪一层文件最多"。 */
    { L"层数", L"Depth, COUNT(*), SUM(Size)", L"Depth",
      L"Depth ASC", NULL, NULL },
};
/* 日期单位的说法 → DATE_TRUNC 的单位串 (`日`/`天` 同义; 引擎口径 week 以周一为一周始) */
static const struct { const wchar_t* word; const wchar_t* unit; } XJS_GROUP_TIME_UNITS[] = {
    /* `年份/年度` 与 `年` 同义、`星期` 与 `周` 同义: 用户写 `按年份` 时单位词是三字,
       表里只有 `年` 就整句红字 (`…分组,按年份哦` 2026-11-04 用户实锤) */
    { L"年", L"year" }, { L"年份", L"year" }, { L"年度", L"year" },
    { L"月份", L"month" }, { L"月", L"month" },
    { L"周", L"week" }, { L"星期", L"week" },
    { L"周几", L"weekday" }, { L"星期几", L"weekday" }, { L"礼拜几", L"weekday" },
    { L"天", L"day" }, { L"天数", L"day" }, { L"日", L"day" },
    { L"小时", L"hour" },
    { L"季度", L"quarter" }, { L"季", L"quarter" },
    { L"半年", L"half" }, { L"半年度", L"half" },
    { NULL, NULL }
};
static const wchar_t* XjsGroupUnitOf(const std::wstring& word) {   /* 空串 = 默认按天 */
    for (const auto* u = XJS_GROUP_TIME_UNITS; u->word; u++)
        if (word == u->word) return u->unit;
    return word.empty() ? L"day" : NULL;
}

/* ==================== 分组段的排序说法 (2026-11-02 用户口径) ====================
 * "默认是 COUNT(*) 除非用户说按时间排序,总大小/平均排序等" —— 组行不是文件, 按"那一列"排它没有
 * 意义 (一份 MD5 组没有"大小"这一格, 只有合计与份数), 所以能排序的只有聚合算得出的这几样:
 * 份数 / 总大小 / 平均大小 / 时间 (这一组最近动过 = MAX(ModTime)) / 组键本身。
 * 每维的**默认**朝向仍由维度表那一行给 (`父文件夹` = SUM(Size) DESC, 因为"最占地方"四个字就是
 * 按总大小), 用户说了别的才换; 说了但换不到上面这几样 (评分/属性/别名/创建·访问时间) 的排序说法
 * **不吸收**, 那颗 `@排序:` 照旧摆在链上 —— 不悄悄改义, 也不悄悄丢掉。 */
static const struct { const wchar_t* word; int target; } XJS_GROUP_SORTS[] = {
    /* 长词排前面 (`按平均大小` 必须先于 `按平均`; 表序 = 匹配序) */
    { L"按平均评分", XJGS_SCORE }, { L"按平均星级", XJGS_SCORE },
    { L"按最大评分", XJGS_SCORE_MAX }, { L"按最高评分", XJGS_SCORE_MAX },
    { L"按最小评分", XJGS_SCORE_MIN }, { L"按最低评分", XJGS_SCORE_MIN },
    { L"按评分", XJGS_SCORE }, { L"按星级", XJGS_SCORE },
    { L"按平均大小", XJGS_AVG }, { L"按均值", XJGS_AVG }, { L"按平均", XJGS_AVG },
    { L"按总大小", XJGS_SUM }, { L"按大小", XJGS_SUM }, { L"按体积", XJGS_SUM }, { L"按占用", XJGS_SUM },
    { L"按份数", XJGS_COUNT }, { L"按数量", XJGS_COUNT }, { L"按个数", XJGS_COUNT }, { L"按组数", XJGS_COUNT },
    { L"按修改时间", XJGS_MTIME }, { L"按时间", XJGS_MTIME }, { L"按日期", XJGS_MTIME },
    { L"按名称", XJGS_KEY }, { L"按名字", XJGS_KEY }, { L"按组名", XJGS_KEY },
    /* b180：组内文件名长度；`按文件名长度` 默认最长在前（长度降序）。 */
    { L"按文件名长度", XJGS_NAMELEN }, { L"按名称长度", XJGS_NAMELEN },
    { L"按名字长度", XJGS_NAMELEN },
    /* 扩展名那一维的组键就是扩展名本身: 与 按名称 同一目标 (组键), 只是用户按这维自己的名字
       称呼它 (`按扩展名分组按扩展名排`) —— 不收的话 SortIn/SortOut 都接不住, 那截排序被
       STOP 当连接壳啃掉 = 用户明说的顺序静默丢掉 (2026-11-06) */
    { L"按扩展名", XJGS_KEY }, { L"按后缀", XJGS_KEY }, { L"按格式", XJGS_KEY },
    { NULL, -1 }
};
const wchar_t* XjsGroupSortWordOf(int t) {   /* 规范词 = 胶囊上写出来的那一个 (同义词折进来) */
    switch (t) {
        case XJGS_COUNT: return L"按份数";
        case XJGS_SUM:   return L"按总大小";
        case XJGS_AVG:   return L"按平均大小";
        case XJGS_MTIME: return L"按时间";
        case XJGS_SCORE: return L"按平均评分";
        case XJGS_SCORE_MAX: return L"按最大评分";
        case XJGS_SCORE_MIN: return L"按最小评分";
        case XJGS_NAMELEN: return L"按文件名长度";
        default:         return L"按名称";
    }
}
bool XjsGroupSortAsc(int t) { return t == XJGS_KEY; }   /* 不说方向时的朝向: 名称 = A→Z, 其余 = 大的·新的在前 */
static const wchar_t* const XJS_GROUP_ASC_WORDS[] = { L"升序", L"正序", L"从小到大", L"从旧到新", L"从少到多",
                                                      /* 评分/份数列的自然说法 (`按评分分组,从高到低` 曾红,
                                                         方向词表只有 从大到小 那一族, 2026-11-03 审计) */
                                                      L"从低到高", L"由低到高", L"由少到多", L"升", NULL };
static const wchar_t* const XJS_GROUP_DESC_WORDS[] = { L"降序", L"倒序", L"逆序", L"从大到小", L"从新到旧",
                                                       L"从多到少", L"由多到少",
                                                       L"从高到低", L"由高到低", L"降", NULL };

/* 一整句子句 = 组行的排序说法 (`按平均大小排序` / `按总大小从大到小排` / `按份数`)。与胶囊里那一段
   (XjsAiGroupSortOf) 吃同一张词表, 这里多剥一层 `按` 前缀与尾巴上的 排序 动词。
   **尾巴上还挂着别的话就回假** (`按平均大小的文件` 不是排序说法) —— 让它落到原来的档位去报错,
   别在这一族里吞掉一个说不清的条件 */
bool XjsAiGroupSortRef(const std::wstring& raw, int* target, bool* asc) {
    static const wchar_t* const HEADS[] = { L"按照", L"按", L"依照", L"根据", L"以", NULL };
    static const wchar_t* const VERBS[] = { L"进行排序", L"排个序", L"排序", L"排列", L"排一下", L"排下", L"排", NULL };
    std::wstring t = XjsNlTrim(XjsNlStripTailPleasure(XjsNlTrim(raw)));
    if (t.empty()) return false;
    for (const wchar_t* const* h = HEADS; *h; h++) {
        const size_t n = wcslen(*h);
        if (t.size() >= n && _wcsnicmp(t.c_str(), *h, n) == 0) { t = XjsNlTrim(t.substr(n)); break; }
    }
    int tgt = -1;
    for (const auto* w = XJS_GROUP_SORTS; w->word; w++) {
        const wchar_t* core = w->word + 1;            /* 表里的词都带 `按`, 这里比剥掉那一个字的一截 */
        const size_t n = wcslen(core);
        if (t.size() < n || _wcsnicmp(t.c_str(), core, n) != 0) continue;
        tgt = w->target; t = XjsNlTrim(t.substr(n)); break;
    }
    if (tgt < 0) {
        /* 裸方向词 (`按评分分组,从高到低` 的后半句): 没点列 = 这一维**默认列** (份数)
           只给朝向 —— 方向词本来就只在"与默认不同"时才写 (2026-11-03 审计) */
        for (const wchar_t* const* p = XJS_GROUP_ASC_WORDS; *p; p++)
            if (t == *p) { *target = XJGS_COUNT; *asc = true; return true; }
        for (const wchar_t* const* p = XJS_GROUP_DESC_WORDS; *p; p++)
            if (t == *p) { *target = XJGS_COUNT; *asc = false; return true; }
        return false;
    }
    /* 尾巴上可以挂 的 / 方向词 / 排序动词, 顺序随意 (`按大小升序` = `按总大小的降序排序` =
       `按份数从少到多排` 这一族写法) —— 一轮一轮吃到吃不动为止, 还剩字就不是这句 */
    *asc = XjsGroupSortAsc(tgt);
    for (;;) {
        if (!t.empty() && t[0] == L'的') { t = XjsNlTrim(t.substr(1)); continue; }
        const wchar_t* hit = NULL; bool hitAsc = false;
        for (const wchar_t* const* p = XJS_GROUP_ASC_WORDS; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() >= n && _wcsnicmp(t.c_str(), *p, n) == 0 && (hit == NULL || n > wcslen(hit))) { hit = *p; hitAsc = true; }
        }
        for (const wchar_t* const* p = XJS_GROUP_DESC_WORDS; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() >= n && _wcsnicmp(t.c_str(), *p, n) == 0 && (hit == NULL || n > wcslen(hit))) { hit = *p; hitAsc = false; }
        }
        if (hit != NULL) { t = XjsNlTrim(t.substr(wcslen(hit))); *asc = hitAsc; continue; }
        const wchar_t* vh = NULL; size_t vn = 0;
        for (const wchar_t* const* v = VERBS; *v; v++) {
            const size_t n = wcslen(*v);
            if (t.size() >= n && _wcsnicmp(t.c_str(), *v, n) == 0 && n > vn) { vh = *v; vn = n; }
        }
        if (vh != NULL) { t = XjsNlTrim(XjsNlStripTailPleasure(t.substr(vn))); continue; }
        break;
    }
    if (!t.empty()) return false;
    *target = tgt;
    return true;
}

/* 整句里揪出那一截组行排序说法 (`重复文件按总大小` / `按月份分组,按份数升序排`)。
   做法 = 从每个 `按/按照/依照/根据/以` 起头拿"这一截到句尾"回问 XjsAiGroupSortRef (它只认整段就是
   排序说法, 尾巴挂别的话就回假), 认下来就摘走这一截。
   **必须排在 STOP 摘词与路径 C 的数字扫描之前** (2026-11-03 语料对账):
   ① STOP 表把 `按`/`大小` 都当连接壳啃掉 → `重复文件按大小` 落出一颗光秃秃的 `@分组:重复`,
      用户明说的排序被静默丢掉;
   ② 路径 C 的阈值扫描会把 `前三组` 的 `三` 当成份数 → `按扩展名分组,取前三组` 数出个 `至少3份` */
static bool XjsAiGroupSortIn(std::wstring& work, int* target, bool* asc) {
    static const wchar_t* const HEADS[] = { L"按照", L"依照", L"根据", L"以", L"按", NULL };
    /* 一截排序说法**收在**这些地方才算说完: 排序动词或方向词。收在裸列名上不算 ——
       `按大小分组` 里 大小 是分组那一维, 不是排序列 (认下来 = 悄悄给句子加一条用户没说的排序) */
    static const wchar_t* const ENDS[] = { L"进行排序", L"排个序", L"排一下", L"排下", L"排列",
                                           L"排序", L"排", L"从小到大", L"从大到小", L"从旧到新",
                                           L"从新到旧", L"从少到多", L"从多到少", L"升序", L"降序",
                                           L"正序", L"倒序", L"逆序", L"升", L"降", NULL };
    for (const wchar_t* const* h = HEADS; *h; h++) {
        for (size_t p = work.find(*h); p != std::wstring::npos; p = work.find(*h, p + 1)) {
            const std::wstring tail = work.substr(p);
            int t = -1; bool a = false;
            if (XjsAiGroupSortRef(tail, &t, &a)) {          /* 这一截一直到句尾都是排序说法 */
                work.erase(p);
                *target = t; *asc = a;
                return true;
            }
            size_t bestEnd = std::wstring::npos;            /* **最长**的那一截合法收尾: 每个候选都已过
                                                               SortRef = 都是完整的排序说法, 取短的会把
                                                               `排序` 剥成 `排`、把 `序` 留在句里 —— 残字
                                                               谁也读不出, 整条分组桥跟着报废
                                                               (`按总大小排序的重复文件` 曾整句红, 2026-11-07 修) */
            for (const wchar_t* const* v = ENDS; *v; v++) {
                const size_t vn = wcslen(*v);
                for (size_t at = tail.find(*v); at != std::wstring::npos; at = tail.find(*v, at + 1)) {
                    const size_t e = at + vn;
                    if (bestEnd != std::wstring::npos && e <= bestEnd) continue;
                    int t2 = -1; bool a2 = false;
                    if (!XjsAiGroupSortRef(tail.substr(0, e), &t2, &a2)) continue;
                    bestEnd = e; t = t2; a = a2;
                }
            }
            if (bestEnd == std::wstring::npos) continue;
            work.erase(p, bestEnd);
            *target = t; *asc = a;
            return true;
        }
    }
    return false;
}

/* 剩下半句尾巴上挂的 `按X` 如果是**排序档**吃得下的列 (`按扩展名分组按评分` 的 按评分), 整截摘出来
   交给排序档 —— 组行算不出这一列 (见 XjsAiGroupSortIn), 但那颗 `@排序:` 本来就该摆在链上,
   与逗号写法 `按扩展名分组,按评分排序` 同一读法 (2026-11-03 语料: 不带逗号的这一族整族红)。
   尾巴上还挂着别的话 (有个 的) 不摘 —— 那种半句是修饰不是排序说法, 摘了会啃残真值 */
static bool XjsAiGroupSortOut(std::wstring& work, XjsNlAiCond* sc) {
    static const wchar_t* const HEADS[] = { L"按照", L"依照", L"根据", L"以", L"按", NULL };
    for (const wchar_t* const* h = HEADS; *h; h++) {
        const size_t n = wcslen(*h);
        for (size_t p = work.find(*h); p != std::wstring::npos; p = work.find(*h, p + 1)) {
            const std::wstring tail = XjsNlTrim(work.substr(p));
            /* 只递"短到像一句排序说法"的那一截: 尾巴上还挂着 的/主语/另一句分组话就不是
               (`按评分的文件` / `按扩展名分组按评分` 整串) —— 排序档自己也不吃这些形, 两道都过才摘 */
            if (tail.size() <= n + 1 || tail.size() > 8) continue;
            if (tail.find(L'的') != std::wstring::npos) continue;
            if (tail.find(L"分组") != std::wstring::npos || tail.find(L"归类") != std::wstring::npos) continue;
            if (!XjsAiTrySort(tail, sc)) continue;
            work.erase(p);
            return true;
        }
    }
    return false;
}

/* 把组行的排序说法挂到链上那颗 `@分组:` 的值的尾巴上 (胶囊上看得见也改得动, 与阈值/前几组同一挂法) */
bool XjsAiApplyGroupSort(std::vector<XjsNlAiCond>* out, int target, bool asc) {
    for (auto& c : *out) {
        if (c.dim != XQD_GROUP) continue;
        std::wstring spec = XjsGroupSortWordOf(target);
        if (asc != XjsGroupSortAsc(target)) spec += asc ? L"升序" : L"降序";   /* 与默认朝向不同才写出来 */
        c.value += L"," + spec;
        return true;
    }
    return false;
}


/* 一段说法 → 排序目标 + 方向 (`按总大小` / `按时间升序` / `按平均大小的降序`)。回假 = 这段不是排序说法 */
static bool XjsAiGroupSortOf(const std::wstring& seg, int* target, bool* asc) {
    /* 裸方向词 (`按评分分组,从高到低`): 没点列 = 按这一维**默认列** (份数) 只给朝向 ——
       方向词本来就只在"与默认不同"时才写 (口径见 XjsGroupSortAsc), 此前只认 按X+方向
       的整形, 裸方向整族红 (2026-11-03 审计) */
    for (const wchar_t* const* p = XJS_GROUP_ASC_WORDS; *p; p++)
        if (seg == *p) { *target = XJGS_COUNT; *asc = true; return true; }
    for (const wchar_t* const* p = XJS_GROUP_DESC_WORDS; *p; p++)
        if (seg == *p) { *target = XJGS_COUNT; *asc = false; return true; }
    for (const auto* w = XJS_GROUP_SORTS; w->word; w++) {
        const size_t n = wcslen(w->word);
        if (seg.size() < n || _wcsnicmp(seg.c_str(), w->word, n) != 0) continue;
        std::wstring rest = XjsNlTrim(seg.substr(n));
        if (!rest.empty() && rest[0] == L'的') rest = XjsNlTrim(rest.substr(1));
        if (rest.empty()) { *target = w->target; *asc = XjsGroupSortAsc(w->target); return true; }
        for (const wchar_t* const* p = XJS_GROUP_ASC_WORDS; *p; p++)
            if (rest == *p) { *target = w->target; *asc = true; return true; }
        for (const wchar_t* const* p = XJS_GROUP_DESC_WORDS; *p; p++)
            if (rest == *p) { *target = w->target; *asc = false; return true; }
        return false;                       /* `按大小取前5` 这种挂别的话的段 = 读不懂, 不猜 */
    }
    return false;
}

/* 一段说法 = "取几组" (`前10` / `头5个` / `最10个` / `取前5` / `只要前10组`) → 组数。   胶囊值编译 (`XjsNlGroupSql`) 与子句挂参数 (`XjsAiApplyGroupTune`) 都吃这里, 别再抄第二份。
   **整段就是这个形才算** —— 尾巴还挂着别的话 (`前10个目录`) 一律回假, 那种句子交给别的档 */
bool XjsAiGroupThrOf(const std::wstring& seg, std::wstring* op, std::wstring* num);
/* 组行的“每组最小/最大文件（大小）”投影参数：`最小文件` / `最大文件大小` 等。
   与排序/阈值同一挂法，作为 `@分组:` 逗号尾巴的第二段。 */
bool XjsAiGroupMinMaxOf(const std::wstring& seg, std::wstring* arg) {
    static const wchar_t* const WORDS[] = {
        L"最小文件大小", L"最大文件大小", L"最小大小", L"最大大小",
        L"最小文件", L"最大文件",
        /* b178：`最新文件` 只切排序（组 SQL 本就带 MAX(ModTime)）。 */
        L"最新文件",
        /* b180：组内文件名长度极值；SQL 用 MAXLEN/MINLEN + MAXLENFILE/MINLENFILE。 */
        L"最长文件名", L"最短文件名", L"文件名最长", L"文件名最短",
        NULL
    };
    for (const wchar_t* const* w = WORDS; *w; w++) {
        if (seg == *w) { *arg = *w; return true; }
    }
    return false;
}
static bool XjsAiGroupFindNumAt(const std::wstring& s, size_t i, size_t* len, long long* val);
bool XjsAiGroupLimitOf(const std::wstring& raw, std::wstring* num) {
    /* 前面可以挂"只要/取/给"这类索取壳, 也可以挂一个最高级或 排 (`最大的前10个` / `排前5`) */
    static const wchar_t* const SHELLS[] = { L"只要", L"只取", L"只需", L"只要取", L"最大的", L"最多的",
                                             L"最小的", L"最少的", L"取", L"拿", L"给", L"排", NULL };
    static const wchar_t* const HEADS[] = { L"前", L"头", L"最", NULL };
    static const wchar_t* const TAILS[] = { L"组", L"个", L"名", L"条", L"行", L"位", NULL };
    std::wstring t = XjsNlTrim(XjsNlStripTailPleasure(XjsNlTrim(raw)));
    for (const wchar_t* const* l = SHELLS; *l; l++) {
        const size_t n = wcslen(*l);
        if (t.size() > n && _wcsnicmp(t.c_str(), *l, n) == 0) { t = XjsNlTrim(t.substr(n)); break; }
    }
    for (const wchar_t* const* h = HEADS; *h; h++) {
        const size_t n = wcslen(*h);
        /* 允许前面挂一个最高级 (`最大的前10个` / `排前5`), 但 前/头/最 必须还在句首那一小截里 ——
           `文件名包含前10` 的 前 是取值的一部分, 不许当"取几组" */
        const size_t at = t.find(*h);
        if (at == std::wstring::npos || at > 3) continue;
        size_t len = 0; long long v = 0;
        if (!XjsAiGroupFindNumAt(t, at + n, &len, &v)) continue;
        const std::wstring rest = XjsNlTrim(t.substr(at + n + len));
        if (rest.empty()) { *num = std::to_wstring(v); return true; }
        for (const wchar_t* const* x = TAILS; *x; x++)
            if (rest == *x) { *num = std::to_wstring(v); return true; }
        return false;
    }
    return false;
}

/* 把"份数阈值 / 取几组"这两段挂到链上那颗 `@分组:` 的值的尾巴上 (与排序那段同一挂法)。
   **同一种参数挂两条 = 冲突** (换个语序结果就变, 不按"最后一句生效"静默裁决);
   完全相同的一条 = 同一句话说了两遍, 幂等让路。链上没有那颗 = 回假, 由调用方按"先记着"处理 */
bool XjsAiApplyGroupTune(std::vector<XjsNlAiCond>* out, const std::wstring& spec) {
    std::wstring o, nn, lim, mm;
    const bool specThr = XjsAiGroupThrOf(spec, &o, &nn);
    const bool specLim = !specThr && XjsAiGroupLimitOf(spec, &lim);
    const bool specMM = !specThr && !specLim && XjsAiGroupMinMaxOf(spec, &mm);
    if (!specThr && !specLim && !specMM) return false;       /* 不是这三类参数 = 插手不了 */
    for (auto& c : *out) {
        if (c.dim != XQD_GROUP) continue;
        size_t pos = 0;
        bool first = true;
        while (pos <= c.value.size()) {
            const size_t cm = c.value.find(L',', pos);
            const std::wstring seg = XjsNlTrim(cm == std::wstring::npos ? c.value.substr(pos)
                                                                        : c.value.substr(pos, cm - pos));
            pos = (cm == std::wstring::npos) ? c.value.size() + 1 : cm + 1;
            if (first) { first = false; continue; }          /* 第一段是维度, 不是参数 */
            std::wstring so, sn, sl, sm;
            const bool sThr = XjsAiGroupThrOf(seg, &so, &sn);
            const bool sLim = !sThr && XjsAiGroupLimitOf(seg, &sl);
            const bool sMM = !sThr && !sLim && XjsAiGroupMinMaxOf(seg, &sm);
            if ((sThr && specThr) || (sLim && specLim) || (sMM && specMM)) return seg == spec;
        }
        c.value += L"," + spec;
        return true;
    }
    return false;
}

/* 路径 A 的触发词表 (自带语义的说法: 重复 / 最占地方 / 哪种格式最多…) → 哪一维 */
struct XjsAiGroupKind { const wchar_t* word; int dim; };
static const XjsAiGroupKind XJS_AI_GROUPS[] = {
    /* 内容级 (`重复` 这一族默认走这里: 要读文件算哈希) */
    { L"内容完全相同", XJGD_DUP }, { L"内容完全一致", XJGD_DUP }, { L"内容相同", XJGD_DUP },
    { L"内容一样", XJGD_DUP }, { L"内容一致", XJGD_DUP },
    { L"完全一样", XJGD_DUP }, { L"完全相同", XJGD_DUP }, { L"完全一致", XJGD_DUP },
    { L"一模一样", XJGD_DUP },
    { L"内容重复", XJGD_DUP }, { L"重复内容", XJGD_DUP },
    { L"重复项", XJGD_DUP }, { L"多个副本", XJGD_DUP }, { L"多份相同", XJGD_DUP }, { L"有几份相同", XJGD_DUP },
    { L"重复", XJGD_DUP }, { L"相同", XJGD_DUP }, { L"同样", XJGD_DUP }, { L"一样", XJGD_DUP },
    { L"一致", XJGD_DUP }, { L"雷同", XJGD_DUP }, { L"副本", XJGD_DUP },
    /* 查重/去重 = 同一句"把重复的挑出来"的行话说法 (`帮我查重` / `这些照片去重` / `去除重复的文件`) */
    { L"查重", XJGD_DUP }, { L"去重", XJGD_DUP }, { L"去除重复", XJGD_DUP }, { L"去重复", XJGD_DUP },
    /* 名字级 (元数据快筛): 只有用户**点名名字/文件名**这一维才按名字分 —— 2026-11-02 口径
       "正常的话除非用户指明的说是文件名"。`文件名重复` 这类"标签+重复"的说法就归这里,
       而 `文件名叫重复` 那种"标签把 重复 当取值"的写法由 XjsAiGroupTriggerAt 的闸让给名称档 */
    { L"名字相同", XJGD_NAME_DUP }, { L"名称相同", XJGD_NAME_DUP },
    { L"名字一样", XJGD_NAME_DUP }, { L"名称一样", XJGD_NAME_DUP },
    { L"名字重复", XJGD_NAME_DUP }, { L"名称重复", XJGD_NAME_DUP }, { L"文件名重复", XJGD_NAME_DUP },
    { L"重名", XJGD_NAME_DUP }, { L"同名", XJGD_NAME_DUP }, { L"撞名", XJGD_NAME_DUP },
    /* `文件名一样` / `名称冲突` 同族: "一样/相同/一致/冲突" 是**谓语**不是取值 ——
       `文件名叫重复` 那种"标签把词当取值"的写法有系词 (叫/是/有) 站在中间, 由
       XjsAiGroupTriggerAt 的标签闸拦; 这些**没有系词**的谓语形是用户在说重名, 不收
       就掉进名字字面量兜底 (名字含"一样"二字, 恒空, 2026-11-03 审计实锤) */
    { L"文件名一样", XJGD_NAME_DUP }, { L"文件名相同", XJGD_NAME_DUP },
    { L"文件名一致", XJGD_NAME_DUP }, { L"文件名冲突", XJGD_NAME_DUP },
    { L"名称冲突", XJGD_NAME_DUP }, { L"名字冲突", XJGD_NAME_DUP },
    { L"撞车", XJGD_DUP }, { L"撞一块", XJGD_DUP },
    /* 大小级 (元数据快筛, 不读文件): `大小相同的文件` 问的是"哪几个文件大小撞上了" */
    { L"同大小", XJGD_SIZE_DUP }, { L"大小相同", XJGD_SIZE_DUP }, { L"大小一样", XJGD_SIZE_DUP },
    { L"体积相同", XJGD_SIZE_DUP }, { L"体积一样", XJGD_SIZE_DUP }, { L"一样大", XJGD_SIZE_DUP },
    { L"同样大", XJGD_SIZE_DUP }, { L"一般大", XJGD_SIZE_DUP },
    /* 汇总级 (不筛重复, 每组都出一行) */
    { L"最占地方", XJGD_FOLDER }, { L"占用最多", XJGD_FOLDER },
    /* 同义说法补齐 (2026-11-04 复查: `哪些目录最占地方` 绿而 `哪些文件夹最占空间` 整句红 ——
       只差一个说法, 用户换个词就搜不了)。触发词要**整段说法**, 不能收裸 `空间/占用空间`
       (那是大小档的标签: `占用空间大于1G`) */
    { L"最占空间", XJGD_FOLDER }, { L"占空间最多", XJGD_FOLDER }, { L"占用空间最多", XJGD_FOLDER },
    { L"每个文件夹多大", XJGD_FOLDER },
    /* `统计` 打头的汇总问法 (`统计每个文件夹的总大小` / `统计每个盘符的文件总数`):
       触发词在句中, 前面的 `统计` 由分组壳剥离那一刀吃掉 (2026-11-03 审计) */
    { L"每个文件夹的总大小", XJGD_FOLDER }, { L"每个文件夹总大小", XJGD_FOLDER },
    { L"每个文件夹的占用空间", XJGD_FOLDER }, { L"每个目录的占用空间", XJGD_FOLDER },
    /* 入口会把 `每个/各个/所有` 剥掉 (见下面那条注释), 所以不带范围词的形也要各配一份 */
    { L"文件夹的占用空间", XJGD_FOLDER }, { L"目录的占用空间", XJGD_FOLDER },
    { L"每个文件夹的大小", XJGD_FOLDER }, { L"每个目录的总大小", XJGD_FOLDER },
    { L"每个目录的大小", XJGD_FOLDER }, { L"每个文件夹的总容量", XJGD_FOLDER },
    { L"每个盘符的文件总数", XJGD_DRIVE }, { L"每个盘符的文件数", XJGD_DRIVE },
    { L"每个盘符多少个文件", XJGD_DRIVE }, { L"每个盘的文件总数", XJGD_DRIVE },
    /* `每个/各个/所有` 这类范围词在链路入口就被剥掉了 (XjsNlStripLeadPhrase), 到这里的句子只剩
       `文件夹多大` —— 上面那条带"每个"的永远等不到, 得再配不带前缀的形 (`哪个文件夹多大` 同理)。
       `有多大` 不收的话会被包含档读成"文件夹里有 多大 个" (2026-11-02 实测) */
    { L"文件夹多大", XJGD_FOLDER }, { L"文件夹有多大", XJGD_FOLDER },
    { L"目录多大", XJGD_FOLDER },   { L"目录有多大", XJGD_FOLDER },
    { L"哪个文件夹最大", XJGD_FOLDER },
    /* 剩下这些说法不用在这里逐条抄: `按X统计` / `哪种X最多` / `哪个X最大` 全交下面的路径 B
       (维度表 〔疑问词/按〕+ 维度词 + 〔统计/最多/最大〕 那一形), 加一维只加一张表里的词
       (2026-11-03 用户口径"你要的是能力盘点不是词汇"—— 静态表留着会让新维度只通一半) */
    { L"哪种文件最多", XJGD_TYPE }, { L"什么文件最多", XJGD_TYPE }, { L"哪类文件最多", XJGD_TYPE },
};

bool XjsAiParseClauseGate(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);

/* 跳过 的/地/了/之/进行/来/一下 这类只起连接作用的壳, 回到实词 */
static std::wstring XjsAiGroupStripParts(std::wstring t) {
    /* 怎么/怎样/如何 = "要怎么分组"那一族的疑问连接词, 与 进行/来 同一地位
       (`格式怎么分组` 摘掉这一截才是"格式"那一维); 名称标签那道闸看的是 叫/是/带 那批系词,
       这里加它们不会让 `文件名叫重复` 那类读法变残 */
    static const wchar_t* const PARTS[] = { L"的", L"地", L"了", L"之", L"进行", L"来", L"一下",
                                            L"怎么", L"怎样", L"如何", L"咋", NULL };
    for (;;) {
        t = XjsNlTrim(t);
        bool cut = false;
        for (const wchar_t* const* p = PARTS; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() >= n && _wcsnicmp(t.c_str(), *p, n) == 0) { t.erase(0, n); cut = true; break; }
        }
        if (!cut) return t;
    }
}

/* 路径 A 的触发词表 (自带语义: 重复 / 最占地方 / 哪种格式最多…) */
static int XjsAiGroupTriggerAt(const std::wstring& s) {
    int best = -1;
    size_t bestLen = 0, bestEnd = 0, bestAt = 0;
    for (size_t i = 0; i < sizeof(XJS_AI_GROUPS) / sizeof(XJS_AI_GROUPS[0]); i++) {
        const size_t n = wcslen(XJS_AI_GROUPS[i].word);
        if (n <= bestLen) continue;
        const size_t at = s.find(XJS_AI_GROUPS[i].word);
        if (at == std::wstring::npos) continue;
        best = (int)i; bestLen = n; bestEnd = at + n; bestAt = at;
    }
    if (best < 0) return -1;
    /* 触发词**自己紧贴**在 带/含 这类"名字里有那几个字"的动词后面 = 这句在说字面量, 不是要找重复
       (`带副本的文档` / `含相同字段的表格`) —— 与上面那条"标签+系词"同一意思, 只是省掉了标签。
       `有重复的文件` 不动: 光一个 有 字既是字面量说法也是存在说法, 按最自然的口语落到找重复 */
    static const wchar_t* const LIT[] = { L"带有", L"含有", L"装有", L"包含", L"带", L"含", NULL };
    for (const wchar_t* const* q = LIT; *q; q++) {
        const size_t n = wcslen(*q);
        if (bestAt >= n && _wcsnicmp(s.c_str() + bestAt - n, *q, n) == 0) return -1;
    }
    /* 触发词前紧贴 `连续/反复/循环/不断` = 在说"连续重复的字符" (`文件名有连续重复`), 不是找重复
       文件 (2026-12-03 语料: 曾拆成名字字面量 `连续` + 分组 `重复`, 整条 0 条)。只拦紧贴形:
       `连续的重复文件` 中间隔着 `的`, 照旧归分组 */
    static const wchar_t* const LOOPPRE[] = { L"连续", L"反复", L"循环", L"不断", NULL };
    for (const wchar_t* const* q = LOOPPRE; *q; q++) {
        const size_t n = wcslen(*q);
        if (bestAt >= n && _wcsnicmp(s.c_str() + bestAt - n, *q, n) == 0) return -1;
    }
    /* 名称标签**把这个触发词当取值**时不认 —— `文件名叫重复` / `名字里有重复` 是在说名字里那几个字,
       不是要找重复文件。判据打在"标签后面紧跟系词再紧跟触发词"这一形上, 光"句里有名称标签"就整族
       不认会把 `名字带报价的重复文件` 这类"标签条件 + 分组"一起否掉 (2026-11-02 实测) */
    for (const wchar_t* const* p = XJS_AI_NAME_LABELS; *p; p++) {
        const size_t n = wcslen(*p);
        for (size_t at = s.find(*p); at != std::wstring::npos; at = s.find(*p, at + 1)) {
            std::wstring t = XjsAiGroupStripParts(s.substr(at + n));
            /* `带/含/包含/有` 这类"名字里有什么"的系词不是 XjsAiGroupStripParts 的辖区, 在这里补剥 */
            static const wchar_t* const COP2[] = { L"包含", L"含有", L"带有", L"装有", L"是", L"叫",
                                                   L"为", L"有", L"带", L"含", L"跟", L"和", NULL };
            bool cop = false;                     /* 标签和触发词之间站着系词 = "拿触发词当取值" */
            for (;;) {
                bool cut = false;
                for (const wchar_t* const* q = COP2; *q; q++) {
                    const size_t m = wcslen(*q);
                    if (t.size() >= m && _wcsnicmp(t.c_str(), *q, m) == 0) { t.erase(0, m); cop = true; cut = true; break; }
                }
                if (!cut) break;
                t = XjsNlTrim(t);
            }
            const size_t wn = wcslen(XJS_AI_GROUPS[best].word);
            if (t.size() >= wn && _wcsnicmp(t.c_str(), XJS_AI_GROUPS[best].word, wn) == 0) {
                /* 没有系词、触发词**直接跟在标签后** = 谓语句 (`文件名一样` = 名字重复) ——
                   那是触发词表 NAME_DUP 族的正经说法, 不是"拿词当取值"。只豁免谓语族
                   (一样/相同/一致/冲突); `文件名叫重复` 有 叫 站中间, 照旧拦 (2026-11-03 审计) */
                static const wchar_t* const PRED[] = { L"一样", L"相同", L"一致", L"冲突", NULL };
                bool pred = false;
                for (const wchar_t* const* q = PRED; *q; q++)
                    if (wcsstr(XJS_AI_GROUPS[best].word, *q)) { pred = true; break; }
                if (!(pred && !cop)) return -1;
            }
        }
    }
    /* 触发词后面紧跟**名称特征词**不认 —— `重复的横杠` / `同名后缀` 说的是"名字里重复出现的那个符号",
       不是"把重复的文件列出来"。判据吃现成的名称规则表, 不另抄词表 (2026-11-02 语料 d10 复核) */
    const std::wstring tail = XjsAiGroupStripParts(s.substr(bestEnd));
    for (const auto& r : XjsAiNameRules())
        if (!tail.empty() && r.key.size() <= tail.size() &&
            _wcsnicmp(tail.c_str(), r.key.c_str(), r.key.size()) == 0) return -1;
    return best;
}

/* 路径 B = "按 X 分组"这一族 (2026-11-02 用户实锤 `按扩展名进行分组` 曾被读成
   `@文件名[正则,扩展名]:进行分组` —— 静态表只收了 `按扩展名统计`, 换个动词就整条漏)。
 * 做成机制而不是继续堆词: 句里必须有 分组/归类 这一动词, 再找被点名的那一维 ——
 * 它要么挂在 `按/按照/以/根据/依照/用` 后面, 要么自己紧贴着 分组/归类 (`扩展名分组`)。
 * 没点到维度就回假, 不替他猜一个 (猜错的分组比红字更坏)。
 * **一张表 = 说法→维度** (同日用户口径"你就只按照扩展名 不会泛化吗 文件名/日期/时间/父文件夹呢"):
 * 每一维的说法都在这儿收齐 —— 同义词 (后缀/格式)、日期维 (时间/修改时间/修改日期/按天/按月份…),
 * 都折成 `XJS_GROUP_DIMS` 那一行, 于是 `@一句话:` 与手写 `@分组:` 认的是同一套词。
 * unit = 日期维的单位说法 (`按月份分组` → `修改日期=月`), 非日期维留 NULL */
struct XjsAiGroupDim { const wchar_t* word; int dim; const wchar_t* unit; };
/* 表序 = 匹配序 (`s.find` 逐行扫, 第一行命中就定维) —— **包含关系必须长词在前**:
   `大小区间` 排在 `大小` 前、`所在目录` 排在 `目录` 前、`文件类型` 排在 `类型` 前, 否则切出半截词定错维 */
static const XjsAiGroupDim XJS_AI_GROUP_DIMS[] = {
    /* 长度维必须排在 `文件名` / `路径` 前: 表序 = 匹配序, 否则 `文件名长度` 被
       `文件名` 先截走, 剩下的 `长度` 报"无此维"（2026-12-03 b154 实测）。 */
    { L"文件名长度", XJGD_NAME_LEN, NULL }, { L"名称长度", XJGD_NAME_LEN, NULL },
    { L"名字长度", XJGD_NAME_LEN, NULL },
    { L"完整路径长度", XJGD_PATH_LEN, NULL }, { L"路径长度", XJGD_PATH_LEN, NULL },
    /* 层数维必须排在 `目录`（父文件夹）前：`按目录层数分组` 不能被 `目录` 先截走。 */
    { L"目录层数", XJGD_DEPTH, NULL }, { L"目录深度", XJGD_DEPTH, NULL },
    { L"文件夹层数", XJGD_DEPTH, NULL }, { L"文件夹深度", XJGD_DEPTH, NULL },
    { L"层数", XJGD_DEPTH, NULL }, { L"深度", XJGD_DEPTH, NULL },
    { L"文件格式", XJGD_EXT, NULL }, { L"文件扩展名", XJGD_EXT, NULL }, { L"扩展名", XJGD_EXT, NULL },
    { L"后缀名", XJGD_EXT, NULL }, { L"后缀", XJGD_EXT, NULL }, { L"格式", XJGD_EXT, NULL },
    { L"文件类型", XJGD_TYPE, NULL }, { L"类型名称", XJGD_TYPE, NULL }, { L"内容类型", XJGD_TYPE, NULL },
    { L"大类", XJGD_TYPE, NULL }, { L"类型", XJGD_TYPE, NULL }, { L"分类", XJGD_TYPE, NULL },
    { L"类别", XJGD_TYPE, NULL }, { L"种类", XJGD_TYPE, NULL },
    { L"主文件名", XJGD_NAME, NULL }, { L"文件名", XJGD_NAME, NULL }, { L"名称", XJGD_NAME, NULL },
    { L"名字", XJGD_NAME, NULL },
    { L"上一级目录", XJGD_FOLDER, NULL }, { L"上级目录", XJGD_FOLDER, NULL },
    { L"父级目录", XJGD_FOLDER, NULL }, { L"上层目录", XJGD_FOLDER, NULL },
    { L"上级文件夹", XJGD_FOLDER, NULL }, { L"父级文件夹", XJGD_FOLDER, NULL },
    { L"所在目录", XJGD_FOLDER, NULL }, { L"所在文件夹", XJGD_FOLDER, NULL },
    { L"父文件夹", XJGD_FOLDER, NULL }, { L"父目录", XJGD_FOLDER, NULL },
    { L"文件夹", XJGD_FOLDER, NULL }, { L"目录", XJGD_FOLDER, NULL },
    /* `按路径分组` = 按**完整父路径**分 (`ParentName` 只有末段, 两个同名目录会被并成一组) */
    { L"完整路径", XJGD_PATH, NULL }, { L"绝对路径", XJGD_PATH, NULL }, { L"全路径", XJGD_PATH, NULL },
    { L"所在路径", XJGD_PATH, NULL }, { L"路径", XJGD_PATH, NULL },
    /* 档位维排在大小组前面: `按大小区间分组` 不能被 `大小` 先截走 */
    { L"大小区间", XJGD_BAND, NULL }, { L"大小范围", XJGD_BAND, NULL }, { L"大小档", XJGD_BAND, NULL },
    { L"大小分类", XJGD_BAND, NULL }, { L"区间", XJGD_BAND, NULL }, { L"档位", XJGD_BAND, NULL },
    { L"占用空间", XJGD_SIZE, NULL }, { L"磁盘占用", XJGD_SIZE, NULL }, { L"文件大小", XJGD_SIZE, NULL },
    { L"容量", XJGD_SIZE, NULL }, { L"大小", XJGD_SIZE, NULL }, { L"体积", XJGD_SIZE, NULL },
    { L"占用", XJGD_SIZE, NULL },
    { L"打分", XJGD_SCORE, NULL }, { L"星级", XJGD_SCORE, NULL }, { L"评价", XJGD_SCORE, NULL },
    { L"评分", XJGD_SCORE, NULL },
    { L"备注名", XJGD_ALIAS, NULL }, { L"别名", XJGD_ALIAS, NULL },
    { L"盘符", XJGD_DRIVE, NULL }, { L"磁盘", XJGD_DRIVE, NULL }, { L"驱动器", XJGD_DRIVE, NULL },
    { L"分区", XJGD_DRIVE, NULL },
    { L"首字母", XJGD_LETTER, NULL }, { L"字母", XJGD_LETTER, NULL },
    { L"内容相同", XJGD_DUP, NULL }, { L"内容", XJGD_MD5, NULL },
    /* MD5/哈希 = 按内容哈希分组 (与 内容 同一行); ASCII 词大小写混写 (`按md5分组`) 由
       路径 B 的**小写折算**兜住 —— 此前大写 MD5 被扩展名档抢走、小写报"无此维" (2026-11-03 审计) */
    { L"哈希值", XJGD_MD5, NULL }, { L"哈希", XJGD_MD5, NULL }, { L"MD5", XJGD_MD5, NULL },
    { L"md5", XJGD_MD5, NULL },
    /* 日期维: 光说"时间" = 按天分桶 (`GROUP BY ModTime` 是一秒一组, 摆出来没有意义) */
    { L"修改时间", XJGD_MTIME, NULL }, { L"修改日期", XJGD_MTIME, NULL }, { L"保存时间", XJGD_MTIME, NULL },
    { L"保存日期", XJGD_MTIME, NULL }, { L"改动时间", XJGD_MTIME, NULL },
    { L"创建时间", XJGD_CTIME, NULL }, { L"创建日期", XJGD_CTIME, NULL },
    /* 下载/添加 = 入库那一刻 = 创建时间 (与时间三档同一口径) */
    { L"下载时间", XJGD_CTIME, NULL }, { L"下载日期", XJGD_CTIME, NULL }, { L"添加时间", XJGD_CTIME, NULL },
    { L"访问时间", XJGD_ATIME, NULL }, { L"访问日期", XJGD_ATIME, NULL }, { L"使用时间", XJGD_ATIME, NULL },
    { L"使用日期", XJGD_ATIME, NULL },
    { L"时间", XJGD_MTIME, NULL }, { L"日期", XJGD_MTIME, NULL },
    { L"年份和月份", XJGD_MTIME, L"月" }, { L"年月", XJGD_MTIME, L"月" },
    { L"月份", XJGD_MTIME, L"月" }, { L"年份", XJGD_MTIME, L"年" }, { L"小时", XJGD_MTIME, L"小时" },
    { L"星期几", XJGD_MTIME, L"周几" }, { L"礼拜几", XJGD_MTIME, L"周几" },
    { L"周几", XJGD_MTIME, L"周几" },
    { L"周", XJGD_MTIME, L"周" }, { L"星期", XJGD_MTIME, L"周" }, { L"礼拜", XJGD_MTIME, L"周" },
    { L"天", XJGD_MTIME, L"天" }, { L"日", XJGD_MTIME, L"天" },
    { L"月", XJGD_MTIME, L"月" }, { L"年", XJGD_MTIME, L"年" },
};
static const wchar_t* const XJS_AI_GROUP_HEADS[] = { L"按照", L"依照", L"基于", L"围绕", L"对于",
    L"根据", L"哪种", L"哪类", L"什么样", L"什么", L"哪个", L"哪些", L"啥样", L"啥",
    L"将", L"把", L"给", L"对", L"拿", L"用", L"以", L"按", NULL };
static const wchar_t* const XJS_AI_GROUP_VERBS[] = {
    /* 表序 = 匹配序: 组合词 (进行分组/分类汇总) 必须排在各自的短词前面。
       **排行/占比/分布这些不进这一族** —— `文件大小排行` 要的是文件级 `@排序:`, 不是按大小分组;
       统计那一维另有 `@统计:` 档管 (每类各数一个数), 抢过来会把那句的读法换掉 */
    L"进行分组", L"分组统计", L"分组汇总", L"分类汇总", L"进行归类", L"进行分类", L"进行汇总",
    L"来分组", L"来归类", L"来统计", L"来汇总", L"来分", L"分成组", L"分开统计", L"为单位",
    L"归并统计", L"分门别类", L"分别统计", L"各自统计", L"归并",
    /* `按后缀归拢归拢` / `按类型归堆` (2026-11-03 十万句语料: 这一族整族红字，而
       `按后缀分组` 一直是绿的 —— 同一意思两种写法必须同结果) */
    L"归拢", L"归堆",
    L"分组", L"归类", L"归组", L"分类", L"划分", L"汇总", L"聚合", L"统计",
    /* 问分布/问极值那一族 (`按扩展名分布` / `按类型占比` / `哪种格式最多` / `哪个文件夹最大`):
       **只在 按/根据/以/哪种/什么/哪个 后面**才算分组说法 —— 裸一截 `大小分布` / `视频最多`
       说的是文件那一列怎么排、要筛哪一类 (排序/统计/包含档的活), 在这一族里抢过来会把读法换掉
       (2026-11-03 口径) */
    L"分布", L"占比", L"种类", L"看",
    /* 极值那一族必须介词打头 (见 XjsAiGroupVerbNeedsHead) */
    L"最多", L"最少", L"最大", L"最小",
    /* 裸 `分` 放最后: `分组/分类/分成组` 等长词先命中。只认"分到头"的形状
       (`按类型分` / `按扩展名分一下`), 守卫在 hitVerb 那一支 (2026-11-13 审计:
       动词表缺裸 分 时 `按类型分` 整族红字) */
    L"分", NULL
};
/* 只有 `最多/最少/最大/最小` 这一族要求介词打头: 裸一截 `视频最多` `数量最少` 问的是"哪一类占多数",
   归统计/包含那一族 (`视频最少的目录` 是统计档的现成断言)。而 分布/占比 说的是"按这一维摊开看",
   没有别的档认领 (`类型分布` 以前整族红字), 所以光挂在维度词尾巴上也算 (2026-11-03 语料) */
static bool XjsAiGroupVerbNeedsHead(const wchar_t* verb) {
    if (!verb) return false;
    static const wchar_t* const NEED[] = { L"最多", L"最少", L"最大", L"最小", L"看", NULL };
    for (const wchar_t* const* p = NEED; *p; p++)
        if (wcscmp(verb, *p) == 0) return true;
    return false;
}
/* "摊开看"那一族软动词: 它们自己不构成"要分组"的明说 (`后缀种类` / `按类型分布` 才说得通),
   所以撞上排序说法就让路 (见下面 XjsAiSortAskIn 与路径 B 的候选打分) */
static bool XjsAiGroupVerbSoft(const wchar_t* verb) {
    if (!verb) return false;
    static const wchar_t* const SOFT[] = { L"种类", L"分布", L"占比", L"看", NULL };
    for (const wchar_t* const* p = SOFT; *p; p++)
        if (wcscmp(verb, *p) == 0) return true;
    return false;
}
/* 这句在说"怎么排": 排/序 任一字, 或 `从A到Z` `从新到旧` 那种两端写法。
   分组族里"明说的分组动词" (分组/归类/汇总/统计…) 不受这条影响 —— 那两支排在 SortIn/SortOut 之后,
   真正属于组行的排序说法 (`按总大小` `按份数`) 已经被摘走了, 剩在这里的 排 是文件级的 */
static bool XjsAiSortAskIn(const std::wstring& s) {
    if (s.find(L'排') != std::wstring::npos || s.find(L'序') != std::wstring::npos) return true;
    return s.find(L'从') != std::wstring::npos && s.find(L'到') != std::wstring::npos;
}

/* 这一截尾巴算不算"挂在维度词后面的分组说法"。
   **原样先比** (`按扩展名来分`: StripParts 会把 来 当连接词啃掉, 剩下一个 `分` 谁的动词都不是),
   再剥一层连接词与主语壳比 (`哪种格式的文件最多` / `格式的进行分组`) ——
   主语壳 (文件/东西/类型…) 只在这一族里剥, 不动 XjsAiGroupStripParts
   (那张表还服务"名字里把 重复 当取值"那道闸, 往里加 文件 会把 `文件名字叫重复` 那类读法啃残) */
static const wchar_t* const XJS_AI_GROUP_TAILSHELL[] = { L"文件", L"东西", L"类型", L"项目", L"条目", NULL };
static bool XjsAiGroupTailHitOne(std::wstring t, const std::wstring& verb) {
    if (verb.empty()) return false;
    const size_t n = verb.size();
    for (int round = 0; round < 4; round++) {
        t = XjsNlTrim(t);
        if (t.size() >= n && _wcsnicmp(t.c_str(), verb.c_str(), n) == 0) return true;
        bool cut = false;
        for (const wchar_t* const* p = XJS_AI_GROUP_TAILSHELL; *p; p++) {
            const size_t m = wcslen(*p);
            if (t.size() >= m && _wcsnicmp(t.c_str(), *p, m) == 0) {
                t = XjsAiGroupStripParts(t.substr(m));
                cut = true;
                break;
            }
        }
        if (!cut) return false;
    }
    return false;
}
static bool XjsAiGroupTailHit(const std::wstring& after, const std::wstring& verb) {
    return XjsAiGroupTailHitOne(after, verb) || XjsAiGroupTailHitOne(XjsAiGroupStripParts(after), verb);
}

/* 分组方案的产出 (三条路径共用): 只记"哪一维 + 用户明说的参数", **不记 SQL** ——
   胶囊值是规范说法 (`XjsAiGroupSpecOf`), 真 SQL 由 `XjsNlGroupSql` 从同一张维度表编出来。
   表里的 `const wchar_t*` 可能为 NULL —— 一律经这里转, 不给 wstring 赋空指针 */
std::wstring XjsAiGroupW(const wchar_t* w) { return w ? std::wstring(w) : std::wstring(); }
static bool XjsAiGroupFindNumAt(const std::wstring& s, size_t i, size_t* len, long long* val);   /* 定义在下面那节 */

struct XjsAiGroupPlan {
    int dim = -1;                            /* XJS_GROUP_DIMS 下标 */
    std::wstring unit;                       /* 日期维的单位说法 (`月`/`天`…); 空 = 按天 */
    std::wstring op, num;                    /* 用户明说的份数阈值 (空 = 用这一维的默认阈值) */
    std::wstring having;                     /* 组行的聚合条件 (`总大小>1G` / `平均大小>10M`) */
    std::wstring eraseWord;                  /* 要从原句摘掉的触发词 / 维度词 */
    std::wstring limit;                      /* 非空 = 只取前 N 组 (`最占地方的前10个目录`) */
    /* 阈值那句是"同一东西有好几份" (`超过3份的`): 单位是 `份` 且比较词是明说的 (超过/至少/不到…)。
       路径 C 拿它当份数语境, 免得 `前三份合同` 这种"序数+份"被读成找重复 */
    bool copiesThreshold = false;
    /* 组行的排序说法 (`重复文件按总大小`): 必须在摘脚手架词**之前**从整句里认出来
       (见 XjsAiGroupSortIn) —— STOP 表把 `大小`/`按` 这些字当连接壳啃掉, 事后就再也拼不回那句 */
    int sortTarget = -1;
    bool sortAsc = false;
};

/* 算子 + 数 → 胶囊值里那一段规范说法 (`>=` `3` → `至少3份`; `<=` 用后置形 `3份以内`) */
std::wstring XjsAiGroupThrWord(const std::wstring& op, const std::wstring& num) {
    if (op == L">=") return L"至少" + num + L"份";
    if (op == L">")  return L"超过" + num + L"份";
    if (op == L"<")  return L"不到" + num + L"份";
    if (op == L"<=") return num + L"份以内";
    if (op == L"=" && num == L"1") return L"只有一份";
    if (op == L"=")  return L"正好" + num + L"份";
    return std::wstring();
}
/* 反过来: 规范说法 → 算子 + 数。`XjsNlGroupSql` 与上面这个生成端同一张表, 改一处两处都变 */
struct XjsGroupThr { const wchar_t* lead; const wchar_t* op; bool suffix; };static const XjsGroupThr XJS_GROUP_THRS[] = {
    { L"至少", L">=", false }, { L"不少于", L">=", false }, { L"不低于", L">=", false },
    { L"超过", L">",  false }, { L"多于", L">", false }, { L"大于", L">", false },
    { L"不到", L"<",  false }, { L"不足", L"<", false }, { L"少于", L"<", false },
    { L"正好", L"=",  false }, { L"恰好", L"=", false }, { L"只有", L"=", false }, { L"仅有", L"=", false },
    { L"以内", L"<=", true },  { L"以下", L"<=", true },  { L"之内", L"<=", true },
    /* 以上/之上 = **排他** (>), 与生成端 XJS_AI_GROUP_CMPS 同词同值 —— 那张表里 及以上=>=
       与 以上=>> 是有意区分的 (及字明说含边界); 这里曾写成 >=, 同一句 `3次以上` 走
       `重复3次以上的文件` 出 超过3份(>)、走 `重复的文件,3次以上` 出 至少3份(>=),
       阈值边界随语序漂 (2026-11-07 对账修) */
    { L"以上", L">",  true },  { L"及以上", L">=", true }, { L"之上", L">",  true },
};
bool XjsAiGroupThrOf(const std::wstring& seg, std::wstring* op, std::wstring* num) {
    /* `唯一` / `只有一份` / `孤本` = 就一份, 没有数字可读 */
    static const wchar_t* const ONE[] = { L"唯一", L"只有一份", L"孤本", L"独一份", NULL };
    for (const wchar_t* const* w = ONE; *w; w++)
        if (seg == *w) { *op = L"="; *num = L"1"; return true; }
    for (const auto& t : XJS_GROUP_THRS) {
        const size_t n = wcslen(t.lead);
        /* 前置形 `至少3份` = 比较词 + 数字 + 量词; 后置形 `3份以内` = 数字 + 量词 + 比较词。
           两种都要求**整段就是这个形**, 尾巴多一个字就不认 (不猜) */
        std::wstring body;
        if (t.suffix) {
            if (seg.size() <= n || seg.compare(seg.size() - n, n, t.lead) != 0) continue;
            body = seg.substr(0, seg.size() - n);
        } else {
            if (seg.size() <= n || seg.rfind(t.lead, 0) != 0) continue;
            body = seg.substr(n);
        }
        if (body.size() >= 2) {
            const wchar_t last = body.back();
            if (last == L'份' || last == L'个' || last == L'次') body.pop_back();
            else continue;                             /* 没有量词 = 这不是份数说法 */
        }
        size_t len = 0; long long v = 0;
        if (body.empty() || !XjsAiGroupFindNumAt(body, 0, &len, &v) || len != body.size()) continue;
        *op = t.op; *num = std::to_wstring(v);
        return true;
    }
    /* 裸 `3份` / `三份的` = "有 3 份" → 正好3份。**只有 `份` 这个量词敢这么读**:
       `3个` 归包含档数子项 (那一族"裸个数=至少"的口径不动, 2026-10-22 定) */
    {
        std::wstring b = seg;
        if (!b.empty() && b.back() == L'的') b.pop_back();
        if (!b.empty() && b.back() == L'份') {
            b.pop_back();
            size_t len = 0; long long v = 0;
            if (!b.empty() && XjsAiGroupFindNumAt(b, 0, &len, &v) && len == b.size() && v > 0) {
                *op = L"="; *num = std::to_wstring(v);
                return true;
            }
        }
    }
    return false;
}

/* ==================== 分组族的两条口语参数 ====================
 * ① 份数阈值 → HAVING: `只出现一次的图片`(=1) · `重复超过3次的`(>3) · `至少5份相同的`(>=5) ·
 *    `不到3份的`(<3) · `没有重复的文件` / `唯一的照片`(=1)
 * ② 取前几组 → LIMIT: `最占地方的前10个目录` · `按扩展名分组取前5`
 * 数字支持阿拉伯与中文 (复用 xjs_nl.cpp 那一份解析, 不再造)。吃掉的字一律从原句摘走, 免得落成一个
 * 字面量条件。引擎口径: HAVING 只支持"聚合函数 op 整数字面量"这一条单条件 —— 所以阈值只认 `COUNT(*)`,
 * 不去猜 SUM/MAX 的阈值 (猜错就是静默换义)。
 * 命中阈值/唯一说法时**覆盖静态表那份 having**: `没有重复的文件` 说的是"只有一份", 若让表里的
 * `COUNT(*) > 1` 说话就把意思整个反过来 (2026-11-02 自查) */
static bool XjsAiGroupFindNumAt(const std::wstring& s, size_t i, size_t* len, long long* val) {
    if (i >= s.size()) return false;
    const wchar_t c = s[i];
    const bool arab = (c >= L'0' && c <= L'9');
    if (!arab && !XjsNlIsCnNum(c)) return false;
    size_t j = i;
    while (j < s.size() && ((s[j] >= L'0' && s[j] <= L'9') || XjsNlIsCnNum(s[j]))) j++;
    const std::wstring run = s.substr(i, j - i);
    long long v = 0;
    if (arab) { for (wchar_t d : run) v = v * 10 + (d - L'0'); }
    else if (!XjsNlCnNumRun(run, &v)) return false;
    if (v <= 0) return false;
    *len = j - i; *val = v;
    return true;
}
static const wchar_t* const XJS_AI_GROUP_UNITS[] = { L"次", L"份", L"遍", L"回", NULL };
struct XjsAiGroupCmp { const wchar_t* word; const wchar_t* op; };
static const XjsAiGroupCmp XJS_AI_GROUP_CMPS[] = {
    { L"不少于", L">=" }, { L"不低于", L">=" }, { L"至少", L">=" }, { L"及以上", L">=" },
    { L"超过", L">" }, { L"多于", L">" }, { L"大于", L">" }, { L"高于", L">" }, { L"以上", L">" }, { L"之上", L">" },
    { L"不足", L"<" }, { L"不到", L"<" }, { L"少于", L"<" }, { L"低于", L"<" },
    { L"以下", L"<=" }, { L"以内", L"<=" }, { L"之内", L"<=" },
    { L"只有", L"=" }, { L"仅有", L"=" }, { L"正好", L"=" }, { L"恰好", L"=" }, { L"等于", L"=" },
};
/* 紧贴数字前面的比较词 (`超过3次` 的 超过) */
static bool XjsAiGroupCmpBefore(const std::wstring& s, size_t pos, size_t* start, const wchar_t** op) {
    for (const auto& c : XJS_AI_GROUP_CMPS) {
        const size_t n = wcslen(c.word);
        if (pos >= n && _wcsnicmp(s.c_str() + pos - n, c.word, n) == 0) { *start = pos - n; *op = c.op; return true; }
    }
    return false;
}
/* 紧跟单位后面的比较词 (`3次以上` 的 以上) */
static bool XjsAiGroupCmpAfter(const std::wstring& s, size_t pos, size_t* end, const wchar_t** op) {
    for (const auto& c : XJS_AI_GROUP_CMPS) {
        const size_t n = wcslen(c.word);
        if (s.size() - pos >= n && _wcsnicmp(s.c_str() + pos, c.word, n) == 0) { *end = pos + n; *op = c.op; return true; }
    }
    return false;
}

/* 就地摘掉这两段话并写进 plan; 找不到就什么都不动 (都不是必填项) */
static void XjsAiGroupTune(std::wstring& work, XjsAiGroupPlan* plan) {
    bool tuned = false;   /* ① 命中过阈值 = ② 不再插手 (两者都**覆盖**这一维的默认阈值:
                             `没有重复的文件` 走的是 `重复` 那一维 (默认 `> 1`), 不覆盖就把意思说反) */
    /* 组行聚合条件：`总大小>1G` / `平均大小>10M`。只认尺寸字面量；排序段已由
       XjsAiGroupSortIn 先摘，这里不会把 `按总大小排序` 误当条件。 */
    for (;;) {
        bool cut = false;
        for (const wchar_t* prefix : { L"总大小", L"平均大小" }) {
            const size_t at = work.find(prefix);
            if (at == std::wstring::npos) continue;
            const size_t prefixLen = wcslen(prefix);
            size_t end = at + prefixLen;
            while (end < work.size() && work[end] != L',' && work[end] != L'，' &&
                   work[end] != L';' && work[end] != L'；') end++;
            const std::wstring body = XjsNlTrim(work.substr(at + prefixLen, end - at - prefixLen));
            /* 收在句尾的裸 `总大小` / `平均大小`（`图片按扩展名统计总大小`）：这是组行的
               排序列，不是 HAVING 条件。前面若还带着 `图片` 之类的主语，不摘就会把
               `图片按总大小` 留给普通链路，分组整条丢掉（2026-12-07 macOS 实测）。 */
            if (body.empty()) {
                plan->sortTarget = (std::wstring(prefix) == L"总大小") ? XJGS_SUM : XJGS_AVG;
                work.erase(at, prefixLen);
                cut = true;
                break;
            }
            /* `平均大小在100K到1M之间的文件夹`：组维摘词后可能还挂着尾上的 `的`，区间判断前先剥掉。 */
            std::wstring rangeBody = body;
            while (!rangeBody.empty() && (rangeBody.back() == L'的' || rangeBody.back() == L' '))
                rangeBody.pop_back();
            rangeBody = XjsNlTrim(rangeBody);
            /* `平均大小在100K到1M之间`：组行区间，原样挂回胶囊值（编译在 XjsNlGroupSql）。 */
            if (rangeBody.rfind(L"在", 0) == 0) {
                const size_t to = rangeBody.find(L"到", 1);
                const size_t to2 = to == std::wstring::npos ? rangeBody.find(L"至", 1) : to;
                const size_t tailAt = to2 == std::wstring::npos ? std::wstring::npos : rangeBody.find(L"之间", to2 + 1);
                if (tailAt != std::wstring::npos && tailAt + 2 == rangeBody.size()) {
                    const std::wstring lo = XjsNlTrim(rangeBody.substr(1, to2 - 1));
                    const std::wstring hi = XjsNlTrim(rangeBody.substr(to2 + 1, tailAt - to2 - 1));
                    long long loBytes = 0, hiBytes = 0;
                    if (!lo.empty() && !hi.empty() && XjsNlSizeBytesLit(lo, &loBytes) && loBytes > 0 &&
                        XjsNlSizeBytesLit(hi, &hiBytes) && hiBytes >= loBytes) {
                        plan->having = std::wstring(prefix) + rangeBody;
                        work.erase(at, prefixLen + body.size());
                        cut = true;
                        break;
                    }
                }
            }
            static const struct { const wchar_t* word; const wchar_t* op; } OPS[] = {
                { L"不少于", L">=" }, { L"不低于", L">=" }, { L"不小于", L">=" }, { L"至少", L">=" }, { L"超过", L">" },
                { L"大于", L">" }, { L"高于", L">" }, { L"不超过", L"<=" }, { L"不高于", L"<=" }, { L"不大于", L"<=" },
                { L"不到", L"<" }, { L"小于", L"<" }, { L"少于", L"<" }, { L"低于", L"<" },
                { L"等于", L"=" }, { L"是", L"=" }, { L"为", L"=" }, { L"=", L"=" }, { L">=", L">=" }, { L"<=", L"<=" },
                { L">", L">" }, { L"<", L"<" }, { NULL, NULL }
            };
            const wchar_t* opFound = NULL;
            size_t valAt = 0;
            for (const auto* opIt = OPS; opIt->word; opIt++) {
                const size_t n = wcslen(opIt->word);
                if (body.size() > n && body.compare(0, n, opIt->word) == 0) {
                    opFound = opIt->op; valAt = n; break;
                }
            }
            if (!opFound) continue;
            const std::wstring sizeTok = XjsNlTrim(body.substr(valAt));
            long long bytes = 0;
            if (sizeTok.empty() || !XjsNlSizeBytesLit(sizeTok, &bytes) || bytes < 0) continue;
            plan->having = std::wstring(prefix) + opFound + sizeTok;
            work.erase(at, prefixLen + valAt + sizeTok.size());
            cut = true;
            break;
        }
        if (!cut) break;
    }
    /* 收在句尾的裸 `数量` / `文件数量`（`图片按扩展名统计数量`）：同一条主语残留问题。
       有比较词/数字的 `文件数量>10` 不在这里动，留给组行 HAVING 段。 */
    if (plan->sortTarget < 0) {
        static const wchar_t* const CNTHEAD[] = { L"文件总数", L"文件数量", L"文件数", L"总数量", L"数量", NULL };
        for (const wchar_t* const* hp = CNTHEAD; *hp; hp++) {
            const std::wstring word = *hp;
            const std::wstring t = XjsNlTrim(work);
            if (t.size() < word.size() || t.compare(t.size() - word.size(), word.size(), word) != 0) continue;
            plan->sortTarget = XJGS_COUNT;
            const size_t at = work.rfind(word);
            work.erase(at, word.size());
            break;
        }
    }
    /* ⓪ 是非问的外壳 (`有没有重复的文件` / `有无重复的照片`): 问"有没有", 查询照旧按这一维的默认走。
       它自己含 `没有重复` 四个字, 不先摘就会被下面那一步读成"只有一份" = 意思整个说反 */
    {
        static const wchar_t* const ASKQ[] = { L"有没有重复", L"有没重复", L"有无重复", L"是否重复", NULL };
        for (const wchar_t* const* w = ASKQ; *w; w++) {
            const size_t at = work.find(*w);
            if (at == std::wstring::npos) continue;
            work.erase(at, wcslen(*w));
            break;
        }
    }
    /* ① `<数字>[的个]?(次|份|遍|回)` —— 数字前或单位后挂的比较词决定算子, 都没挂按"正好"读 */
    for (size_t i = 0; i < work.size(); i++) {
        size_t numLen = 0; long long n = 0;
        if (!XjsAiGroupFindNumAt(work, i, &numLen, &n)) continue;
        /* `独一份` 的 一 不是"1 份": 那是"唯一"的说法, 交给下面 ② 那一轮整词摘走。
           在这里啃掉 `一份` 会留下孤零零一个 `独`, 半句读不懂 → 整条分组回假 (2026-11-03 实测) */
        if (i > 0 && work[i - 1] == L'独') continue;
        size_t p = i + numLen;
        while (p < work.size() && (work[p] == L'的' || work[p] == L'个')) p++;
        bool unit = false;
        wchar_t unitCh = 0;
        for (const wchar_t* const* u = XJS_AI_GROUP_UNITS; *u; u++)
            if (p < work.size() && work[p] == (*u)[0]) { unit = true; unitCh = (*u)[0]; break; }
        if (!unit) continue;
        const wchar_t* op = L"=";
        size_t lo = i, hi = p + 1;
        const wchar_t* opFound = NULL; size_t edge = 0;
        bool explicitCmp = false;
        if (XjsAiGroupCmpAfter(work, hi, &edge, &opFound)) { hi = edge; op = opFound; explicitCmp = true; }
        else if (XjsAiGroupCmpBefore(work, i, &edge, &opFound)) { lo = edge; op = opFound; explicitCmp = true; }
        plan->op = op;
        plan->num = std::to_wstring(n);
        /* `份` 是"几份 copies"的量词, `次/回/遍` 是使用次数 —— 只有前者能当份数语境, 且必须
           带明说的比较词 (`前三份合同` 的 三份 是序数, 不是"同一文件有三份") */
        plan->copiesThreshold = explicitCmp && unitCh == L'份';
        work.erase(lo, hi - lo);
        tuned = true;
        break;
    }
    /* ①b 通用量词 (`少于3个` / `至少5条` / `重复3个的`): 只带**明说的比较词**才算份数阈值 ——
       裸 `3个` 仍归包含档数子项 (那一族"裸个数=至少"的口径不动, 2026-10-22 定) */
    if (!tuned) {
        static const wchar_t* const Q[] = { L"个", L"条", L"样", L"种", L"份", L"次", NULL };
        for (size_t i = 0; i < work.size(); i++) {
            size_t numLen = 0; long long n = 0;
            if (!XjsAiGroupFindNumAt(work, i, &numLen, &n)) continue;
            if (i > 0 && work[i - 1] == L'独') continue;          /* 同 ①: `独一份` 交给 ② */
            const size_t q = i + numLen;
            bool quant = false;
            for (const wchar_t* const* p = Q; *p; p++)
                if (q < work.size() && work[q] == (*p)[0]) { quant = true; break; }
            if (!quant) continue;
            const wchar_t* opFound = NULL;
            size_t lo = i, hi = q + 1, e = 0;
            if (XjsAiGroupCmpAfter(work, hi, &e, &opFound)) hi = e;
            else if (XjsAiGroupCmpBefore(work, i, &e, &opFound)) lo = e;
            else continue;
            plan->op = opFound;
            plan->num = std::to_wstring(n);
            plan->copiesThreshold = work[q] == L'份';
            work.erase(lo, hi - lo);
            tuned = true;
            break;
        }
    }
    /* ② 无数字的"唯一"说法: 只有一份 = COUNT(*) = 1。必须排在摘触发词**之前**跑 ——
       `没有重复的文件` 里先摘掉 `重复` 就只剩 `没有的文件`, 这条说法再也认不出来。
       先剥**是非问**那一形 (`有没有重复的文件` 问的是"有没有", 查询照旧按 重复 的默认 `> 1` 走):
       它自己含 `没有重复` 四个字, 让它进下面那一轮就把意思整个说反了 (2026-11-03 自查) */
    {
        static const wchar_t* const ASK[] = { L"有没有重复", L"有没重复", L"有无重复", L"是否重复", NULL };
        for (const wchar_t* const* w = ASK; *w; w++) {
            const size_t at = work.find(*w);
            if (at == std::wstring::npos) continue;
            work.erase(at, wcslen(*w));
            break;
        }
    }
    if (!tuned) {
        static const wchar_t* const SOLE[] = { L"没有重复", L"无重复", L"不重复", L"唯一的", L"唯一",
                                               L"孤本", L"独一份", L"只有一份", NULL };
        for (const wchar_t* const* w = SOLE; *w; w++) {
            const size_t at = work.find(*w);
            if (at == std::wstring::npos) continue;
            plan->op = L"=";
            plan->num = L"1";
            work.erase(at, wcslen(*w));
            break;
        }
    }
    /* ③ 前几组: `前N` / `头N` / `最N` (+ 个/条/名/组/行/位) */
    static const wchar_t* const LEADS[] = { L"前", L"头", L"最", NULL };
    static const wchar_t* const TAILS[] = { L"个", L"条", L"名", L"组", L"行", L"位", NULL };
    for (const wchar_t* const* h = LEADS; *h && plan->limit.empty(); h++) {
        for (size_t at = work.find(*h); at != std::wstring::npos; at = work.find(*h, at + 1)) {
            size_t len = 0; long long n = 0;
            if (!XjsAiGroupFindNumAt(work, at + 1, &len, &n)) continue;
            size_t hi = at + 1 + len;
            for (const wchar_t* const* t = TAILS; *t; t++)
                if (hi < work.size() && work[hi] == (*t)[0]) { hi++; break; }
            plan->limit = std::to_wstring(n);
            work.erase(at, hi - at);
            break;
        }
    }
}
/* `按修改日期=两周分组`：`=` 后面是“数量+时间单位”的时长，不是分桶单位。
   这种句子没有合法组维，必须整条交回普通链路（时间档会报“修改时间读不懂”），
   不能落到默认父文件夹分组上——那会查出一个看似成功、其实毫不相干的结果。 */
static bool XjsAiGroupBadTimeQty(const std::wstring& s) {
    for (size_t eq = s.find(L'='); eq != std::wstring::npos; eq = s.find(L'=', eq + 1)) {
        size_t p = eq + 1;
        while (p < s.size() && iswspace(s[p])) p++;
        if (p >= s.size() || (!iswdigit(s[p]) && !XjsNlIsCnNum(s[p]))) continue;
        while (p < s.size() && (iswdigit(s[p]) || XjsNlIsCnNum(s[p]))) p++;
        if (s.compare(p, 1, L"周") == 0 || s.compare(p, 2, L"星期") == 0 ||
            s.compare(p, 1, L"天") == 0 || s.compare(p, 1, L"月") == 0 ||
            s.compare(p, 1, L"年") == 0 || s.compare(p, 2, L"小时") == 0)
            return true;
    }
    return false;
}

static bool XjsAiGroupPlanOf(const std::wstring& s, XjsAiGroupPlan* plan) {
    const int k = XjsAiGroupTriggerAt(s);
    if (k >= 0) {
        plan->dim = XJS_AI_GROUPS[k].dim;
        plan->eraseWord = XJS_AI_GROUPS[k].word;
        return true;
    }
    const wchar_t* verb = NULL;
    for (const wchar_t* const* v = XJS_AI_GROUP_VERBS; *v; v++)
        if (s.find(*v) != std::wstring::npos) { verb = *v; break; }
    /* 没有分组动词不代表这句不是分组请求 —— 循环整支跳过, 继续往下试路径 C (`只出现一次的图片`) */
    /* **不是"第一行命中就定维"**: 候选要打分挑。`按文件名分类汇总` 里 分类 (它自己也是维度词)
       排在 文件名 之前, 先到先得会把这一维定成 类型、还把 文件 从半句里啃掉 (2026-11-03 语料)。
       分数 = 紧贴动词(2) + 介词打头(1), 同分取**句里更靠前**的那一截, 再同取更长的词 */
    struct XjsAiGroupCand { int score; size_t at; int len; int dim; const wchar_t* verb;
                            std::wstring tail, unit, eq; };
    std::vector<XjsAiGroupCand> cands;
    /* 维度词匹配用**小写折算**的副本: ASCII 维度词 (`MD5`) 大小写混写要认, 而 find 是
       大小写敏感的; towlower 不改中文也不改长度, 位置在原串上同样成立 (2026-11-03 审计) */
    std::wstring lowS = s;
    for (wchar_t& ch : lowS) ch = (wchar_t)towlower(ch);
    for (size_t i = 0; verb != NULL && i < sizeof(XJS_AI_GROUP_DIMS) / sizeof(XJS_AI_GROUP_DIMS[0]); i++) {
        const wchar_t* w = XJS_AI_GROUP_DIMS[i].word;
        std::wstring lw = w;
        for (wchar_t& ch : lw) ch = (wchar_t)towlower(ch);
        const size_t at = lowS.find(lw);
        if (at == std::wstring::npos) continue;
        /* 量词里的时间字不是维度：`按修改日期=两周分组` 的 `周` 紧跟在中文数字后面，
           它是“两周”这个时长，不是“按周几/周”分桶。不挡就会被定成 `修改日期=周`，
           剩下的 `两` 再被大小档读成 2 字节（2026-12-07 macOS 实测）。 */
        if (lw.size() == 1 && at > 0 &&
            (iswdigit(s[at - 1]) || XjsNlIsCnNum(s[at - 1])) &&
            (lw == L"周" || lw == L"天" || lw == L"日" || lw == L"月" || lw == L"年"))
            continue;
        bool headed = false;
        for (const wchar_t* const* h = XJS_AI_GROUP_HEADS; *h; h++) {
            const size_t n = wcslen(*h);
            if (at >= n && _wcsnicmp(s.c_str() + at - n, *h, n) == 0) { headed = true; break; }
        }
        /* 尾巴**原样**交给 XjsAiGroupTailHit (它内部先按原样比, 再剥连接词):
           在这里先剥一遍会把 `按类型来分` 的 来 吃掉、剩一个 `分` 谁的动词都不是 (2026-11-03 实锤) */
        const std::wstring afterRaw = s.substr(at + wcslen(w));
        /* `按修改日期=月分组` / `按创建日期=周分组`: 日期维后面写 `=单位` 是 `@分组:` 的既有语法,
           说法表里只有 `月份` 这种"维度词自带单位"的写法, 不认这一形就会整句红字
           (2026-12-02 Qt 移植实测: `按修改日期=月分组，前12组` 曾是 0 颗)。单位词仍走
           XJS_GROUP_TIME_UNITS 这一张表, 不在这里抄第二份。 */
        std::wstring after = afterRaw;
        std::wstring dimUnit = XjsAiGroupW(XJS_AI_GROUP_DIMS[i].unit);
        std::wstring dimEq;
        if (!after.empty() && (after[0] == L'=' || after[0] == 0xFF1D)) {
            const std::wstring rest = after.substr(1);
            for (const auto* u = XJS_GROUP_TIME_UNITS; u->word; u++) {
                const size_t un = wcslen(u->word);
                if (rest.size() >= un && rest.compare(0, un, u->word) == 0) {
                    dimUnit = u->word;   /* 胶囊值里写说法 (`月`), 引擎单位由 GroupSql 再折 */
                    dimEq = after.substr(0, 1 + un);
                    after = rest.substr(un);
                    break;
                }
            }
        }
        /* 尾巴上挂的是**哪一条**说法必须逐条比, 不能只拿动词表第一个命中的字串去比
           (`分类汇总` 先扫到 分类, 拿它比尾巴 `汇总` 永远对不上);
           分布/极值那一族 (`按类型分布` / `哪种格式最多`) 还必须真有介词打头 ——
           裸一截 `格式最多` 问的是"哪一类文件最多", 归包含/统计那一族, 别在这里抢 */
        const wchar_t* hitVerb = NULL;
        for (const wchar_t* const* v = XJS_AI_GROUP_VERBS; *v; v++) {
            if (!XjsAiGroupTailHit(after, XjsAiGroupW(*v))) continue;
            if (XjsAiGroupVerbNeedsHead(*v) && !headed) continue;
            /* 软动词 (种类/分布/占比/看) 撞上"排/序/从…到…" = 让给排序档 ——
               `按后缀种类排一下` 要的是把文件按后缀排, 不是把后缀列成组
               (2026-11-03 语料对账: 方向04 有二十余句这样被抢走) */
            if (XjsAiGroupVerbSoft(*v) && XjsAiSortAskIn(s)) continue;
            /* 裸 `分` 的"分到头"守卫: 剥掉句尾语气后尾巴必须以 分 收 —— `按类型分析一下`
               (剥完 = 分析, 收在 析) / `分页显示` 不认, `按类型分` / `分一下` 认 */
            if (wcscmp(*v, L"分") == 0) {
                std::wstring t2 = after;
                static const wchar_t* const FT[] = { L"一下", L"下", L"哦", L"吧", L"呀", L"啦", L"哈",
                                                     L"咯", L"呗", L"喽", L"哟", L"了", L"的", NULL };
                for (;;) {
                    bool cutF = false;
                    for (const wchar_t* const* p = FT; *p; p++) {
                        const size_t fn = wcslen(*p);
                        if (t2.size() > fn && t2.compare(t2.size() - fn, fn, *p) == 0) {
                            t2.resize(t2.size() - fn);
                            cutF = true;
                            break;
                        }
                    }
                    if (!cutF) break;
                }
                if (t2.empty() || t2.back() != L'分') continue;
            }
            hitVerb = *v;
            break;
        }
        /* **必须有分组动词**: 光有介词打头 (`按扩展名` / `按种类`) 是排序请求的说法形状,
           在这一族里认下来就是把用户那一排换成一棵树 (同一条实锤的另一半) */
        if (!hitVerb) continue;
        XjsAiGroupCand c;
        c.score = 2 + (headed ? 1 : 0);
        c.at = at; c.len = static_cast<int>(wcslen(w));
        c.dim = XJS_AI_GROUP_DIMS[i].dim; c.verb = hitVerb;
        c.tail = after; c.unit = dimUnit; c.eq = dimEq;
        cands.push_back(c);
    }
    /* 被**另一个候选整段包住**的那一条丢掉: `绝对路径分组` 里 路径 前面的 `对` 恰好在介词表里,
       于是短的那条冒充 "把/将/对…分组" 那一形拿到更高分 —— 摘走 `路径分组` 只剩一个 `绝对`,
       半句读不懂, 整条分组跟着回假 (2026-11-03 语料 dimtail)。长的才是用户说的那一维 */
    for (size_t i = 0; i < cands.size(); i++) {
        for (size_t j = 0; j < cands.size(); j++) {
            if (i == j) continue;
            const size_t a = cands[i].at, b = cands[j].at;
            if (b <= a && b + cands[j].len >= a + cands[i].len &&
                (cands[j].len > cands[i].len || b < a)) { cands[i].score = -1; break; }
        }
    }
    int bestDim = -1, bestScore = 0, bestLen = 0;
    size_t bestAt = std::wstring::npos;
    const wchar_t* bestVerb = NULL;
    std::wstring bestTail;
    std::wstring bestUnit;
    std::wstring bestEq;
    for (const auto& c : cands) {
        if (c.score < 0 || c.score < bestScore) continue;
        if (c.score == bestScore && (c.at > bestAt || (c.at == bestAt && c.len <= bestLen))) continue;
        bestScore = c.score; bestAt = c.at; bestLen = c.len;
        bestDim = c.dim; bestVerb = c.verb; bestTail = c.tail; bestUnit = c.unit; bestEq = c.eq;
    }
    if (bestDim >= 0) {
        plan->dim = bestDim;
        /* `大小分布` / `按体积占比` 问的是"各档占多少": 按**精确字节值**分组出来的直方图没有可读性
           (几万个各不重复的大小 = 几万行), 那一形落到 `大小区间` 那一维 (CASE 五档) 才是用户要看的东西 */
        const std::wstring hv = XjsAiGroupW(bestVerb);
        if (bestDim == XJGD_SIZE && (hv == L"分布" || hv == L"占比")) plan->dim = XJGD_BAND;
        /* "按X分组"是汇总口径, 不筛"有成份的"那一类 (阈值可由 tune 覆盖);
           `按月份分组` 这类把单位也带出来 —— 日期维不写单位就是按天 */
        plan->unit = bestUnit;
        /* 摘词用的是**候选那一行的说法原文** (bestAt/bestLen 就是它的位置与长度) */
        plan->eraseWord = s.substr(bestAt, bestLen);
        /* `修改日期=月分组`: 维度词与动词之间还夹着 `=月`, 只摘维度词会把 `=月` 留给时间档
           (实测多出一颗 `修改时间==月`); 单位写法是我们刚认下来的那一截, 一并摘掉 */
        if (!bestEq.empty()) plan->eraseWord += bestEq;
        /* 动词**紧贴**维度词时一起摘 (`按类型来分` 只摘 `类型` 就剩 `来分`，里面那个 `分` 谁的档位
           都不是 → 半句判读不懂，整条分组回假；2026-11-03 语料 dimverb 133 句全在这一形上)。
           不紧贴就不并 —— `按类型,分一下组` 中间隔着范围词，硬并会把别人的字吞进摘词串 */
        {
            const std::wstring t = XjsNlTrim(bestTail);
            if (t.size() >= hv.size() && _wcsnicmp(t.c_str(), hv.c_str(), hv.size()) == 0) {
                const std::wstring both = plan->eraseWord + hv;
                if (s.find(both) != std::wstring::npos) plan->eraseWord = both;
            }
        }
        /* 靠 最少 走进来的 (`哪种扩展名最少`): 维度表默认"多的在前", 用户问最少 = 明的朝向 */
        if (plan->sortTarget < 0 && XjsAiGroupW(bestVerb) == L"最少") { plan->sortTarget = XJGS_COUNT; plan->sortAsc = true; }
        return true;
    }
    /* 路径 G = 枚举形 (2026-11-06 用户口径 "`@一句话:所有扩展名/全部扩展名/统计全部扩展名`
       只有用分组比较合适"): 整句剥掉 统计/范围/疑问/祈使 壳之后**恰好剩一个枚举维词**,
       问的是"这一维都有哪些组" —— 与路径 E (`有多少种格式` 问组数) 同族, 答案就是分组树
       (组键 + 共 N 项), 不需要别的读法。
       只认**枚举维** = 扩展名/类型两族 (组键空间小, "列出来"就是答案): 文件夹/盘符**不进**
       —— `所有文件夹` = 只要目录的既有读法、`所有盘符` = 路径档的"所有盘", 抢过来就是换义;
       文件名/大小/日期的组键没有"列全部"的意义, 也不进。
       整句必须恰好是这个形状: 后面还挂着筛选的 (`所有扩展名的文件`) 不认, 那是普通筛选句;
       光杆一个维度词 (`扩展名`) 也不认 —— 没有任何"要一份清单"的标记, 不替他猜。 */
    {
        std::wstring t = XjsNlTrim(s);
        bool marked = false;                    /* 剥到过任何壳 = 这句真在要一份枚举 */
        static const wchar_t* const HEAD[] = {  /* 前壳: 动作/范围/疑问, 任意组合叠着剥 (长词在前) */
            L"统计一下", L"统计下", L"统计", L"汇总一下", L"汇总",
            L"所有的", L"全部的", L"所有", L"全部", L"各种", L"各个", L"每种",
            L"都有哪些", L"有哪些", L"都有什么", L"有什么", L"都有啥", L"有啥",
            L"哪些", L"哪种", L"什么", L"哪个", L"啥", NULL };
        static const wchar_t* const TAIL[] = {  /* 尾壳: `扩展名有哪些` / `所有格式都有什么` */
            L"都有哪些", L"有哪些", L"都有什么", L"有什么", L"都有啥", L"有啥",
            L"清单", L"列表", L"一览", NULL };
        for (int round = 0; round < 6; round++) {
            bool cut = false;
            for (const wchar_t* const* w = HEAD; *w; w++) {
                const size_t n = wcslen(*w);
                /* 剥完必须还剩字 (整段就是一个壳词的句子不在这族的形状里) */
                if (t.size() > n && _wcsnicmp(t.c_str(), *w, n) == 0) {
                    t = XjsNlTrim(t.substr(n)); marked = true; cut = true; break;
                }
            }
            if (!cut) for (const wchar_t* const* w = TAIL; *w; w++) {
                const size_t n = wcslen(*w);
                if (t.size() > n && _wcsnicmp(t.c_str() + t.size() - n, *w, n) == 0) {
                    t = XjsNlTrim(t.substr(0, t.size() - n)); marked = true; cut = true; break;
                }
            }
            if (!cut) {
                /* 句首祈使/客套 (`帮我统计所有扩展名`) 与句尾语气 (`所有扩展名哦`) 走链路那两张
                   共享表, 垫一个字再剥、剥完撤掉 —— 与 XjsAiStripShellOne 同一道手法 */
                const std::wstring l = XjsNlStripLeadPhrase(t + L"1");
                std::wstring u = l.empty() ? std::wstring() : XjsNlTrim(l.substr(0, l.size() - 1));
                const std::wstring p = XjsNlTrim(XjsNlStripTailPleasure(L"1" + u));
                u = p.size() <= 1 ? std::wstring() : XjsNlTrim(p.substr(1));
                if (!u.empty() && u != t) { t = u; marked = true; cut = true; }
            }
            if (!cut) break;
        }
        if (marked && !t.empty()) {
            /* 剩下的整截必须**恰好**是枚举维表里的一个词 (整词相等, 取最长命中:
               文件类型 先于 类型) —— 残着别的字就不是这族 */
            int dim = -1; size_t len = 0;
            for (size_t i = 0; i < sizeof(XJS_AI_GROUP_DIMS) / sizeof(XJS_AI_GROUP_DIMS[0]); i++) {
                const int d = XJS_AI_GROUP_DIMS[i].dim;
                if (d != XJGD_EXT && d != XJGD_TYPE) continue;
                const size_t n = wcslen(XJS_AI_GROUP_DIMS[i].word);
                if (t.size() != n || _wcsicmp(t.c_str(), XJS_AI_GROUP_DIMS[i].word) != 0) continue;
                if (n > len) { dim = d; len = n; }
            }
            if (dim >= 0) {
                plan->dim = dim;
                plan->eraseWord = s;            /* 整句就是这一条请求: 摘完剩下的半句为空 (与路径 E 同形) */
                return true;
            }
        }
    }
    /* 路径 E = 问"有几种/多少种"格式或类型 (`有多少种格式` / `扩展名有几种` / `图片有几种格式`):
       数的是**组数** —— 归 `@分组:` (组行数就是答案)。不接会掉进字面量兜底
       (名字含"多少种格式", 恒空假条件, 2026-11-03 审计)。对象词贴在问法前后都接 */
    {
        static const wchar_t* const KIND[] = { L"有多少种", L"有哪几种", L"有多少个", L"有多少",
                                               L"多少种", L"有几种", L"哪几种", L"几种", NULL };
        static const struct { const wchar_t* w; int dim; } FMT[] = {
            { L"文件类型", XJGD_TYPE }, { L"扩展名", XJGD_EXT }, { L"后缀", XJGD_EXT },
            { L"格式", XJGD_EXT }, { L"类型", XJGD_TYPE }, { NULL, 0 } };
        for (int fi = 0; FMT[fi].w; fi++) {
            const size_t fn = wcslen(FMT[fi].w);
            for (size_t at = s.find(FMT[fi].w); at != std::wstring::npos; at = s.find(FMT[fi].w, at + 1)) {
                for (const wchar_t* const* kd = KIND; *kd; kd++) {
                    const size_t kn = wcslen(*kd);
                    size_t a = std::wstring::npos, b = std::wstring::npos;
                    if (at >= kn && s.compare(at - kn, kn, *kd) == 0) { a = at - kn; b = at + fn; }
                    else if (s.size() >= at + fn + kn && s.compare(at + fn, kn, *kd) == 0) { a = at; b = at + fn + kn; }
                    if (a == std::wstring::npos) continue;
                    if (b + 3 <= s.size() && s.compare(b, 3, L"的文件") == 0) b += 3;   /* `有几种类型的文件` */
                    else if (b + 3 <= s.size() && s.compare(b, 3, L"的文档") == 0) b += 3;
                    plan->dim = FMT[fi].dim;
                    plan->eraseWord = s.substr(a, b - a);
                    return true;
                }
            }
        }
    }
    /* 路径 F = 问"对象都在哪些目录" (`图片都在哪些目录` / `视频分散在几个文件夹` /
       `同一个文件在几个目录里`): 答案是按父文件夹分的组树 / 重复分组。落字面量是
       恒空假条件 (2026-11-03 审计)。摘掉疑问段, 剩下的对象交回链路当筛选 */
    {
        static const struct { const wchar_t* w; bool dup; } ASK[] = {
            { L"分散在几个", false }, { L"分布在几个", false }, { L"都在哪几个", false },
            { L"都在哪些", false }, { L"在哪些", false },
            { L"同一个文件在几个", true }, { L"同一份文件在几个", true }, { NULL, false } };
        static const wchar_t* const BOX[] = { L"目录", L"文件夹", L"位置", L"地方", NULL };
        for (int ai = 0; ASK[ai].w; ai++) {
            const size_t an = wcslen(ASK[ai].w);
            for (size_t at = s.find(ASK[ai].w); at != std::wstring::npos; at = s.find(ASK[ai].w, at + 1)) {
                const size_t after = at + an;
                size_t bn = 0;
                for (const wchar_t* const* bx = BOX; *bx; bx++) {
                    const size_t m = wcslen(*bx);
                    if (s.size() >= after + m && s.compare(after, m, *bx) == 0) { bn = m; break; }
                }
                if (bn == 0) continue;
                size_t b = after + bn;
                if (b + 2 <= s.size() && (s.compare(b, 2, L"里面") == 0 || s.compare(b, 2, L"里头") == 0)) b += 2;
                else if (b < s.size() && (s[b] == L'里' || s[b] == L'中' || s[b] == L'内')) b += 1;
                plan->dim = ASK[ai].dup ? XJGD_DUP : XJGD_FOLDER;
                plan->eraseWord = s.substr(at, b - at);
                return true;
            }
        }
    }
    /* 路径 C = 只说了份数阈值或"唯一", 连"分组"两字都没提 —— 这本身就是找重复的说法
       (`只出现一次的图片` / `3份以上的合同`)。三道保守闸, 认错了就是静默换义:
       ① 句里出现 打开/播放/运行/访问 这类"用了几次"的动词不认 —— 那是使用次数, 引擎没有这一列;
       ② 阈值必须站在份数语境上 (句里自己说 出现/重复/唯一/相同, 或那半句是带比较词的 `N份`);
       ③ 主语是容器 (文件夹/目录/里面/包含…) 不认 —— 数子项是包含/统计的活。
       路径 A/B 不受这三道闸影响: 那两支是用户自己说了 重复/分组 的 */
    static const wchar_t* const USAGE[] = { L"打开", L"播放", L"运行", L"访问", L"点击", L"看过", NULL };
    for (const wchar_t* const* u = USAGE; *u; u++)
        if (s.find(*u) != std::wstring::npos) return false;
    {
        XjsAiGroupPlan probe;
        std::wstring copy = s;
        /* 排序那段先摘走 (`按扩展名分组,取前三组` 的 `前三组` 是取几组, 不是"三份子项" —
           排序说法挂不挂得上由调用方看整句, 这里只负责别把数吃掉) */
        int st = -1; bool sa = false;
        XjsAiGroupSortIn(copy, &st, &sa);
        XjsAiGroupTune(copy, &probe);
        if (probe.op.empty()) return false;
        /* 阈值必须站在"份数"的语境上才算重复请求: `第三次修改的文件` 里 `三次` 是次数不是份数,
           `有个七八份合同的文件夹` 数的是子项 —— 认下来都是静默换义。所以要么这句自己说出
           出现/重复/唯一/相同 这一类"同一份东西有好份"的词, 要么阈值那半句用的就是带比较词的
           `N份` (`超过3份的合同` / `至少5份的简历`) */
        static const wchar_t* const COPIES[] = { L"出现", L"重复", L"唯一", L"相同", L"一样", L"同样",
                                                 /* 唯一说法本身 (`孤本的图片` / `独一份的文件`):
                                                    tune 的唯一表收了这些词, 这道闸也要认,
                                                    否则它们成了永远够不着的死条目 (2026-11-03 审计) */
                                                 L"孤本", L"独一份", L"只有一份", L"仅有一份", L"孤品", NULL };
        bool copies = probe.copiesThreshold;
        for (const wchar_t* const* c = COPIES; *c; c++)
            if (s.find(*c) != std::wstring::npos) { copies = true; break; }
        if (!copies) return false;
        /* 主语是容器 = 包含档的活 (`仅一份文件的文件夹` / `有个七八份合同的文件夹` 数的是**子项**,
           不是"全库找重复文件")。路径 A/B 不受这条影响: 那两支是用户自己说了 重复/分组 的 */
        static const wchar_t* const BOX[] = { L"文件夹", L"目录", L"里面", L"包含", L"装有", L"存有", L"子项", NULL };
        for (const wchar_t* const* b = BOX; *b; b++)
            if (s.find(*b) != std::wstring::npos) return false;
        plan->dim = XJGD_DUP;                      /* 这一支说的就是"同一份东西有好几份" */
        plan->op = probe.op; plan->num = probe.num;/* 用户给的阈值说话, 覆盖这一维默认的 `> 1` */
        plan->limit = probe.limit;
        plan->eraseWord.clear();                   /* 阈值那段 tune 已经摘过, 这里没有触发词要摘 */
        return true;
    }
    return false;
}

/* 路径 D = 用户说了"分组"这个动作但**没点维度** (`分组一下哦` / `帮我分组` / `这些文件归类一下`)。
   2026-11-03 用户口径: "如果不知如何分组默认就按时间进行分组,如果没有时间字段,就按父目录分组..
   除非用户指定了说用啥分组" —— 点名了维度的句子由上面三条路径先接走, 到这里的只剩没点维度的。
   动词表**不含 统计/汇总/分布/占比/极值**: 那些没有维度时要么归统计档、要么本来就该红字,
   在这里补一个默认等于替用户编一条他没要的查询。
   **动词必须站在谓语位** (`…分组` 句尾 / `分组一下` 带动作补语): 把 分组/归类 当**名词**用的写法
   (`分组的文件` / `有个分组的文件夹` / `搜索分组`) 一句里根本没有"要分组"这个动作, 认下来就是凭空
   编查询 —— 比红字更糟 (2026-11-03 语料实锤: 这三支全被啃成 `@分组:修改日期=天`) */
static bool XjsAiGroupDefaultPlan(const std::wstring& s, const XjsAiCtx& cx, XjsAiGroupPlan* plan) {
    /* 长词排在把自己当子串的短词前面 (口径同全表): `分分组` 必须先于 `分组` 试, 否则摘掉 分组 只剩
       一个 `分` 字, 那一截谁也不认 */
    static const wchar_t* const VERBS[] = { L"进行分组", L"来分组", L"分成组", L"怎么分组", L"分组统计",
                                            L"分分组", L"分个组", L"分下组", L"分一下组", L"分次组",
                                            L"归归类", L"归个类", L"分分类", L"分一下类", L"分个类",
                                            L"归类", L"归组", L"分门别类", L"划分", L"聚合", L"归并",
                                            L"分类", L"分组", NULL };
    /* 紧贴动词前面的"把它当字面量"的词 —— 与路径 A 那道闸同一批 (`包含分组` / `叫分组`),
       再加量词与存在动词 (`有个分组` / `两个分组` / `名字里有分组` 的 个/两/有) */
    static const wchar_t* const LIT[] = { L"带有", L"含有", L"装有", L"包含", L"包括", L"叫做", L"叫",
                                          L"是", L"为", L"带", L"含", L"有", L"没", L"无",
                                          L"个", L"些", L"次", L"两", NULL };
    /* 动词前**紧挨着**出现"取一份结果/找一个东西"的动词 = 分组 落在这颗动词的宾语位 (`找一下分组`)。
       只看动词前 2 个字以内: `看看这些文件怎么分组` 的 看 离得远, 那是真要分组 (2026-11-03 语料) */
    static const wchar_t* const TAKE[] = { L"搜索", L"搜", L"查找", L"查查", L"查", L"找找", L"找",
                                           L"看看", L"看", L"打开", NULL };
    /* 真在问"怎么分组"的信号: 有这些字在前, 后面那半句里再出现 找/看 也不算宾语 */
    static const wchar_t* const HOW[] = { L"怎么", L"怎样", L"咋", L"如何", L"该", NULL };
    /* 动作补语/语气词: 动词后面只跟这些, 才说明它是这一句的谓语而不是定语 */
    static const wchar_t* const COM[] = { L"一下儿", L"一下", L"一把", L"一番", L"一遍", L"一轮",
                                          L"起来", L"开来", L"看看", L"统计", L"整理", L"归置",
                                          L"吧", L"呗", L"吗", L"呢", L"哦", L"呀", L"啊", L"嘛",
                                          L"哈", L"噢", L"了", NULL };
    /* 只当**整截尾巴**才认的: `分组后按大小排` 的 后 (排序段先被摘走, 这里只剩 `分组后`),
       而 `分组后的文件` 那种定语句不许认 (2026-11-03 语料实锤)。
       `行不行/支持不` 是"能不能这么干"的疑问外壳 —— 与 `能不能分组` `可以分组吗` 同一口径:
       答一句"能, 这就是分组结果"比红字更贴用户意思 */
    static const wchar_t* const EXACT[] = { L"后", L"之后", L"以后", L"不", L"行不行", L"支持不",
                                            L"可不可以", L"好不好", L"可以吗", NULL };
    /* 尾巴开头是这些"顺带一说"的壳时跳过再接着比 (`分门别类地整理一下` / `分组后按大小排`) */
    static const wchar_t* const SKIP[] = { L"地", L"后", L"之后", L"以后", NULL };
    /* 动词前那半句**整段**是这些字 = 不是"找一个东西"的动词, 别拿宾语位闸挡它 (`看着分组`) */
    static const wchar_t* const SHELLHEAD[] = { L"看着", L"随便", L"胡乱", L"统一", L"一并", L"一起",
                                                L"先", L"都", L"想", L"要", L"默认", NULL };
    for (const wchar_t* const* v = VERBS; *v; v++) {
        const size_t n = wcslen(*v);
        for (size_t at = s.find(*v); at != std::wstring::npos; at = s.find(*v, at + 1)) {
            bool literal = false;
            for (const wchar_t* const* q = LIT; *q; q++) {
                const size_t qn = wcslen(*q);
                if (at >= qn && _wcsnicmp(s.c_str() + at - qn, *q, qn) == 0) { literal = true; break; }
            }
            if (!literal) {
                for (const wchar_t* const* p = XJS_AI_NAME_LABELS; *p; p++) {
                    const size_t pn = wcslen(*p);
                    if (at >= pn && _wcsnicmp(s.c_str() + at - pn, *p, pn) == 0) { literal = true; break; }
                }
            }
            if (literal) continue;
            const std::wstring head = XjsNlTrim(s.substr(0, at));
            bool how = false;
            for (const wchar_t* const* h = HOW; *h; h++)
                if (head.find(*h) != std::wstring::npos) { how = true; break; }
            bool shellHead = head.empty();
            for (const wchar_t* const* h = SHELLHEAD; !shellHead && *h; h++)
                if (head == *h) shellHead = true;
            if (!how && !shellHead) {
                const size_t near = at >= 2 ? at - 2 : 0;      /* 宾语位: 取动词词必须收在动词前 2 字内 */
                for (const wchar_t* const* t = TAKE; *t; t++) {
                    const size_t tn = wcslen(*t);
                    const size_t p = head.find(*t);
                    if (p != std::wstring::npos && p + tn >= near) { literal = true; break; }
                }
            }
            if (literal) continue;
            std::wstring tail = XjsNlTrim(s.substr(at + n));
            bool predicate = false;
            for (int round = 0; round < 3; round++) {
                if (tail.empty()) { predicate = true; break; }
                for (const wchar_t* const* c = COM; *c; c++) {
                    const size_t cn = wcslen(*c);
                    if (tail.size() >= cn && _wcsnicmp(tail.c_str(), *c, cn) == 0) predicate = true;
                }
                /* 跳过一个壳字之后 (`分组后…`) 才允许 按 打头: 光裸一句 `分组按大小排` 里的 按
                   分不清是"再按大小排"还是"分组按钮"那种名词, 但 `分组后按…排` 的次序是明的 */
                if (round >= 1 && !predicate && _wcsnicmp(tail.c_str(), L"按", 1) == 0) predicate = true;
                for (const wchar_t* const* e = EXACT; !predicate && *e; e++)
                    if (tail == *e) predicate = true;
                if (predicate) break;
                const wchar_t* cut = NULL;
                for (const wchar_t* const* k = SKIP; *k; k++) {
                    const size_t kn = wcslen(*k);
                    if (tail.size() > kn && _wcsnicmp(tail.c_str(), *k, kn) == 0) { cut = *k; break; }
                }
                if (!cut) break;
                tail = XjsNlTrim(tail.substr(wcslen(cut)));
            }
            if (!predicate) continue;
            /* 默认维 = 时间那一族按天分桶, 顺着**开着的那一列**挑: 修改 → 创建 → 访问;
               三列都没开 (索引重建时一个没勾) 才退到父文件夹 —— 核心列, 恒查得动。
               2026-11-03 用户口径"如果没有时间字段,就按父目录分组" */
            plan->dim = XJGD_FOLDER;
            if (!cx.fields || cx.fields->mtime) plan->dim = XJGD_MTIME;
            else if (cx.fields->ctime) plan->dim = XJGD_CTIME;
            else if (cx.fields->atime) plan->dim = XJGD_ATIME;
            plan->unit = XjsAiGroupW(XJS_GROUP_DIMS[plan->dim].timeCol ? L"天" : NULL);
            plan->eraseWord = *v;
            return true;
        }
    }
    return false;
}

/* 分组说法的脚手架词: 这些字只服务于"怎么分组"这一句, 不是筛选条件 —— 摘掉触发词后再剥一遍,
   剩下的才是筛选条件 (照片 / 视频 / 大于100M / 上周 / 那个目录 那一类), 各成一颗普通胶囊。长词排前面。
   **单字方位词 (里/中/面) 不在这里**: 它们只在**尾巴上**才确定是方位后缀, 句中/词中的会把真值啃残
   (`桌面` 啃成 `桌`、`中文` 啃成 `文`) —— 交给 XjsAiGroupTrimTailPos 那一层按后缀处理 */
static const wchar_t* const XJS_AI_GROUP_STOP[] = {
    /* 长词一律排在把自己当子串的短词前面 (与全表口径一致: 先命中长词, 否则截出半个词) */
    L"每个文件夹", L"哪个文件夹", L"每个目录", L"哪个目录", L"哪些", L"每个", L"每一",
    /* `所有/全部` 与 每个 同族 (范围词, `桌面的所有文件分组一下` 的 所有 是对象不是筛选):
       不摘会被"有X"尾档啃成 NAME[所] 假条件 (2026-11-03 用户实锤)。**后面紧跟 盘 不摘**
       (所有盘/全部盘 是盘符短语, 摘了整条断 —— 守卫在 GroupMods 的摘词循环里) */
    L"所有", L"全部",
    L"最占地方", L"占用最多", L"占地方", L"占空间", L"多大", L"多少", L"大小", L"地方", L"空间",
    L"进行分组", L"来分组", L"分类汇总", L"分组", L"归类", L"汇总", L"进行",
    /* 与上面动词表同一批说法: 摘掉维度词后这些字只剩"怎么分组"的意思, 不摘就落成一堆读不懂的半句
       (2026-11-03 语料: `按扩展名聚合` / `按类型划分` 定得住维、摘不干净词, 整句仍红) */
    L"分组统计", L"分组汇总", L"进行分类", L"进行归类", L"进行汇总", L"来归类", L"来统计", L"来汇总",
    L"分开统计", L"分成组", L"归并统计", L"分门别类", L"分别统计", L"各自统计", L"为单位",
    L"归组", L"归并", L"划分", L"聚合", L"分布", L"占比", L"种类", L"看",
    /* `可以` 必须排在裸 `以` 前面: STOP 按数组序逐个摘词, 先摘 以 会把 `可以吗` 啃成 `可吗` —
       那一截谁也不认, 整条分组跟着回假 (2026-11-03 实测 `重复的文件可以吗`) */
    L"可以", L"必须", L"需要",
    L"按照", L"根据", L"依照", L"用", L"以", L"来",
    L"这个", L"那个", L"这些", L"那些", L"这样", L"那样", L"这台", L"那台",
    L"哪几个", L"哪一个", L"哪个", L"哪里", L"哪儿",
    /* 问句那一族的疑问词与极值词 (`哪种格式最多` / `哪个文件夹最大`): 摘掉维度词后它们不成为条件,
       留着反而让"剩下的半句"判成读不懂 → 整条分组回假 (2026-11-03 语料: 问句形态全红) */
    L"哪种", L"哪类", L"什么样", L"什么", L"啥", L"最大", L"最小",
    /* 是非问的外壳 (`有没有重复的文件` / `有无重复的照片`): 问的是"有没有", 查询仍是那一条 ——
       这几个字留在半句里谁也不认, 整条分组就回假了。**不是** 没有/不带 那类否定条件 (那两形归各自档) */
    L"有没有", L"有没", L"有无", L"是否", L"是不是",
    /* 疑问连接词 (`格式怎么分组` / `类型怎样归类`): 维度表那边已经剥过它们, 摘完触发词后
       这一截还留在半句里, 谁也不认 → 整条分组回假 (2026-11-03 语料) */
    L"怎么", L"怎样", L"如何", L"咋",
    /* `统计重复文件的份数` 摘完只剩 `份数`: 那一列本来就是组行自己带的 (共 N 项), 不是一句筛选条件 */
    L"份数", L"组数",
    /* 问句那一族的疑问词 (`哪种格式最多` / `什么类型占地方`): 摘掉维度词后这些字不成为条件,
       留着反而让"剩下的半句"判成读不懂 → 整条分组回假 */
    L"哪种", L"哪类", L"什么样", L"什么", L"啥",
    L"单单", L"光是", L"只", L"仅",
    /* `最多/最少` 是这一族默认的排序口径 (ORDER BY COUNT DESC), 不是筛选条件;
       `清单/列表/取` 是"要一份结果清单"的说法壳 (`重复文件清单` / `按大小分组取前5`) */
    L"最多", L"最少", L"最大", L"最小", L"清单", L"列表", L"取",
    /* `重复文件只要前10` 摘完 前10 只剩 `只要`: 只 在表里、要 不在 → 半句读不懂, 整条分组跟着回假。
       这几个字都是"要一份结果"的说法壳, 不是筛选条件 */
    L"要", L"给我", L"列出来", L"找出来", L"排出来", L"出来", L"可以吗", L"行不行", L"好不好",
    L"能不能", L"可不可以",
    L"每种", L"各个", L"各样", L"每样", L"各自", L"分别",
    L"\"", L"“", L"”", L"'", L"‘", L"’", L"「", L"」", L"『", L"』",
    L"文件夹", L"目录", L"里面", L"的", L"是", L"为", L"有", L"个",
    /* `找到/找出` 必须排在裸 `找` 前面: 只收 `找` 的话 `帮我找到重复文件` 摘完剩孤字 `到`
       (`找出` 剩 `出`), 半句读不懂 → 路径切分档把整条分组让位后的残句也读不成条件
       (2026-11-05 用户实锤 `D:\视频\软件帮我找到重复文件` 整句红) */
    L"统计", L"按", L"帮我", L"找一下", L"找找", L"找出", L"找到", L"看看", L"列出成表", L"列出", L"一下", L"找",
    L"排出", L"排", L"给我",
    L"出现", L"存在", L"剩下",
    L"扩展名", L"后缀", L"格式", L"类型", L"分类", L"内容", L"完全", L"相同", L"一样",
    L"重复", L"重名", L"同名", L"文件", L"东西", NULL
};

/* 摘掉脚手架词后把剩下的半句交给原链路。两档摘词:
   词中的方位字不动 —— `上周` 的 上 在词头、`中文` 的 中 在词中、`桌面` 的 面 根本不是后缀 */
static void XjsAiGroupTrimTailPos(std::wstring& s) {
    static const wchar_t POS[] = { L'上', L'下', L'里', L'中', L'内', L'外', L'的', L'地', L'了' };
    const wchar_t* const end = POS + sizeof(POS) / sizeof(POS[0]);
    for (;;) {
        s = XjsNlTrim(s);
        if (s.empty()) return;
        /* 整段就剩一个方位字 (`文件重复了` 摘完 重复/文件 只剩 `了`) = 它不可能是值, 剥到空 */
        if (std::find(POS, end, s.back()) == end) return;
        s.pop_back();
    }
}

/* 摘掉脚手架词后把剩下的半句交给原链路。两档摘词:
 *  keepBox=false = 连 `文件夹/目录` 一起摘 (`哪些目录最占地方` 摘完只剩聚合, 不该再多一颗"只要目录")
 *  keepBox=true  = 留着容器词 (`下载文件夹里的重复文件` 摘掉 文件夹 只剩 `下载` —— 路径档认不出裸的
 *                   `下载`, 那两个字要带 `文件夹` 才是系统文件夹, 于是整句红字; 留着才切得出 PATH)
 * 先试第一档, 读不懂才试第二档; 两档都不通 = 整条回假 (响亮报错, 不悄悄放宽范围) */
bool XjsAiStripTailAsk(std::wstring* s);   /* 定义在下面那张句尾疑问表旁 (这一族先用到它) */
/* 剥一层"只起客气作用"的壳: 句首祈使/客套 → 句尾客套 → 句尾疑问 → 句尾祈使 → 尾巴方位字。
   这四张表都带 `size > n` 的守卫 (不许把取值吃成空 —— `网吧` 不能被啃成 `网`), 所以这里
   **垫一个不参与匹配的字**再剥、剥完把垫的撤掉 = 复用同一张表, 不在这一族里抄第五份。
   回真 = 这一层剥动了 (调用方循环到剥不动为止); 回假 = 一个字没动 */
static bool XjsAiStripShellOne(std::wstring* s) {
    /* 只在这一刀里认的额外客套词: 催命式副词 (`快查重哦`) 与"要一份结果"的名词壳 (`给我清单`)。
       不敢并进链路那四张表 —— 那几张在"原样"那一轮就会剥, `快速开始的文档` 的 快、`清单.xlsx` 的
       清单会被啃残; 这里只在整句读不懂之后动刀, 剥不空就原样交回链路 */
    static const wchar_t* const HEADX[] = { L"赶快", L"赶紧", L"尽快", L"抓紧", L"立即", L"立刻",
                                            L"马上", L"帮忙", L"能否", L"可否", L"可以", L"快",
                                            /* `清理重复` / `统计每个文件夹的总大小`: 动作词不改变
                                               "要哪一维"这件事, 只在这里剥 (进共享 LEAD 会啃
                                               `清理临时文件` 那类搜索句, 2026-11-03 审计) */
                                            L"清理一下", L"清理", L"清除", L"统计一下", L"统计",
                                            L"数一下", L"数一数", NULL };
    static const wchar_t* const TAILX[] = { L"一览表", L"一份清单", L"给我清单", L"给我列表", L"清单",
                                            L"列表", L"明细", L"一览", L"出来", L"来", NULL };
    const std::wstring before = *s;
    std::wstring t = XjsNlTrim(*s);
    for (const wchar_t* const* p = HEADX; *p; p++) {
        const size_t n = wcslen(*p);
        /* 这张表只在这一刀里用 (整句原样已经读不懂之后), 所以允许**整段就是那一个词** ——
           裸 `快查重` 的 快 就一个字, 沿用链路那 `size > n` 的守卫会永远剥不掉它 */
        if (t.size() >= n && _wcsnicmp(t.c_str(), *p, n) == 0) { t = XjsNlTrim(t.substr(n)); break; }
    }
    const std::wstring l = XjsNlStripLeadPhrase(t + L"1");                 /* 句首: `请` / `帮我` */
    t = l.empty() ? std::wstring() : XjsNlTrim(l.substr(0, l.size() - 1));
    const std::wstring p = XjsNlTrim(XjsNlStripTailPleasure(L"1" + t));    /* 句尾: `哦` / `谢谢` */
    t = p.size() <= 1 ? std::wstring() : XjsNlTrim(p.substr(1));
    std::wstring q = L"1" + t;                                            /* 句尾疑问: `吗` / `在哪里` */
    if (XjsAiStripTailAsk(&q)) t = q.size() <= 1 ? std::wstring() : XjsNlTrim(q.substr(1));
    const std::wstring imp = XjsAiNormTailImp(t);                         /* 句尾祈使: `列出来` / `给我看看` */
    if (imp != t) t = XjsNlTrim(imp);
    for (const wchar_t* const* p2 = TAILX; *p2; p2++) {
        const size_t n = wcslen(*p2);
        if (t.size() >= n && _wcsnicmp(t.c_str() + t.size() - n, *p2, n) == 0) { t = XjsNlTrim(t.substr(0, t.size() - n)); break; }
    }
    XjsAiGroupTrimTailPos(t);                                             /* 方位后缀: `桌面上的` */
    if (t == before) return false;
    *s = t;
    return true;
}
/* 整句就是一句客套/祈使/疑问 (`帮我查重，谢谢` 的后半截 / `…可以吗` / `…，列出来`):
   它不携带任何条件。以前判"读不懂"会把整条分组一起拖红, 现在按**无操作子句**接走
   (与 `不用排序` 那一类同一去处); 带取值的句子剥不动 —— 原样优先, 这一刀只在链路吃不进时才落 */
bool XjsAiClauseAllShell(const std::wstring& raw) {
    std::wstring t = XjsNlTrim(raw);
    if (t.empty()) return true;
    for (int loop = 0; loop < 6 && XjsAiStripShellOne(&t);) {}
    return t.empty();
}
static bool XjsAiGroupMods(const std::wstring& work, bool keepBox, const XjsAiCtx& cx,
                           std::vector<XjsNlAiCond>* mods, int mode = 2, size_t* restLen = NULL) {
    std::wstring rest = work;
    /* mode: 2 = 摘全部脚手架词; 0 = 不摘。档位② 用 keepBox 把容器词盖住再摘,
       免得 `文件` 把 `文件夹` 啃成 `夹` */
    if (mode >= 2) {
        static const struct { const wchar_t* word; wchar_t mark; } BOXMARK[] = {
            { L"文件夹", L'\x01' }, { L"目录", L'\x02' }, { NULL, 0 }
        };
        if (keepBox) {
            for (const auto* b = BOXMARK; b->word; b++) {
                const size_t n = wcslen(b->word);
                std::wstring one(1, b->mark);
                for (size_t at; (at = rest.find(b->word)) != std::wstring::npos; ) rest.replace(at, n, one);
            }
        }
        for (const wchar_t* const* p = XJS_AI_GROUP_STOP; *p; p++) {
            if (keepBox && (wcscmp(*p, L"文件夹") == 0 || wcscmp(*p, L"目录") == 0)) continue;
            for (size_t from = 0, at; (at = rest.find(*p, from)) != std::wstring::npos; ) {
                /* `所有盘` / `全部盘` 是**盘符短语**的一部分: 范围词后面紧跟 盘 时不摘,
                   否则 `所有盘的重复文件` 被啃成 `盘的重复文件` 整条断 (2026-11-03 用户实锤轮)。
                   只跳过**这一处** —— 原先 break 跳出整轮, 后面同词的实例一个都不摘:
                   `所有盘的所有文件` 的第二个 `所有` 留在校内, 再被同表的 `有` 啃剩 `所`
                   残渣 (2026-11-05 审计) */
                const size_t n = wcslen(*p);
                if ((wcscmp(*p, L"所有") == 0 || wcscmp(*p, L"全部") == 0) &&
                    at + n < rest.size() && rest[at + n] == L'盘') { from = at + n; continue; }
                rest.erase(at, n);
                from = at;
            }
        }
        /* 介词自己也是脚手架 (`将扩展名分组` 摘掉维度词只剩 `将分组`, 链路上没人认):
           与 STOP 一起摘, 复用同一张表, 不在这里抄第二份 "怎么分组" 的说法清单 */
        for (const wchar_t* const* h = XJS_AI_GROUP_HEADS; *h; h++)
            for (size_t at; (at = rest.find(*h)) != std::wstring::npos; ) rest.erase(at, wcslen(*h));
        if (keepBox) {
            for (const auto* b = BOXMARK; b->word; b++) {
                std::wstring one(1, b->mark);
                for (size_t at; (at = rest.find(one)) != std::wstring::npos; ) rest.replace(at, 1, std::wstring(b->word));
            }
        }
    }
    /* 动词补语 (`分组一下` / `归类一把` 的尾巴): 三条路 (触发词/按X/默认维) 的摘词都只吃动词
       本身, 补语留在半句里 —— `桌面的所有文件分组一下` 摘完剩 `一下`, 尾段尺寸档把 `一`
       读成 1 字节 (SIZE[一] 假条件, 用户实锤)。**只摘尾巴上的**; 摘空 = 这句没有筛选条件,
       与 WHOLE 那一支同口语 */
    {
        static const wchar_t* const COMTAIL[] = { L"一下儿", L"一下子", L"一下", L"一把",
                                                  L"一遍", L"一轮", L"一番", NULL };
        for (bool cut = true; cut;) {
            cut = false;
            rest = XjsNlTrim(rest);
            for (const wchar_t* const* q = COMTAIL; *q; q++) {
                const size_t n = wcslen(*q);
                if (rest.size() >= n && rest.compare(rest.size() - n, n, *q) == 0) {
                    rest = XjsNlTrim(rest.substr(0, rest.size() - n));
                    cut = true;
                    break;
                }
            }
        }
    }
    XjsAiGroupTrimTailPos(rest);                        /* 尾巴上的方位后缀 (`桌面上的` → `桌面`) */
    /* 开头剩下的分隔符不算条件 (`按扩展名分组，pdf` 的链路把那截留给了本族, 摘完分组用语只剩 `，pdf`):
       带个逗号开头的半句谁也不认, 于是整条分组静默丢掉、只剩一颗 `@文件名:按分组` 的假条件
       (2026-11-03 实测: 逗号后面是 ASCII 类型词时才这样, 中文类型词走的是另一条切点) */
    while (!rest.empty() && (rest[0] == L'，' || rest[0] == L',' || rest[0] == L'、' ||
                             rest[0] == L'。' || rest[0] == L'；' || rest[0] == L';'))
        rest = XjsNlTrim(rest.substr(1));
    /* 打头的连接词同理 (`分门别类地整理一下` 摘掉触发词只剩 `地整理`): 它挂不到任何条件上,
       留着就判读不懂 → 整条分组回假。**只剥打头那一个**, 词中的 地 不动 (`外地`/`本地`) */
    for (;;) {
        rest = XjsNlTrim(rest);
        if (!rest.empty() && (rest[0] == L'地' || rest[0] == L'而')) rest = XjsNlTrim(rest.substr(1));
        else break;
    }
    mods->clear();
    if (restLen) *restLen = 0;
    /* 摘完剩下的**整截**就是一句说法壳 (`先分组看看` 只剩 `先`、`不知道咋分组` 只剩 `不知道`、
       `默认分组` 只剩 `默认`): 这一句没有筛选条件, 交回链路只会判"读不懂"→ 整条分组跟着红。
       只比**整段等值**, 不进 STOP 那张子串表 —— 子串摘词会把 `分组，先锋` 的 先 啃成 `锋` (假字面量) */
    static const wchar_t* const WHOLE[] = { L"先", L"该", L"应该", L"默认", L"看着", L"随便",
                                            L"胡乱", L"统一", L"一并", L"一起", L"归置", L"整理",
                                            L"不知道", L"不懂", L"不会", L"怎么办", L"怎么弄", L"支持",
                                            L"支持不", L"支持吗", L"支持一下",
                                            L"后", L"之后", L"以后",
                                            L"你", L"您", L"大家", L"地", L"了", NULL };
    for (const wchar_t* const* w = WHOLE; *w; w++)
        if (rest == *w) return true;
    if (rest.empty()) return true;
    if (restLen) *restLen = rest.size();
    /* 交回**链路入口** `XjsAiParseClause` 而不是 Gate: 系统文件夹/盘符前缀那几档切点住在 Ex 里,
       只用 Gate 的话 `下载文件夹` 这种范围切不出来 (2026-11-02 实测)。句首祈使由 Ex 自己剥;
       递归不会自旋 —— 触发词与 `分组/归类` 已在摘词阶段吃掉, 里面那三处钩子只会回假 */
    if (XjsAiParseClause(rest, mods, cx.Next())) return true;
    /* 原样读不懂才剥壳 (与链路 ⑭ 的"原样优先, 归一化殿后"同一口径): 摘完脚手架词, 尾巴上常常
       只剩客套/疑问那几句 (`帮我查重哦` 的 `哦` / `请查重一下` 的 `请`), 它们在任何一档里都不成
       条件, 却让这半句判成读不懂 → 整条分组回假 (2026-11-03 语料: 带语气词的分组句全红) */
    std::wstring shell = rest;
    for (int loop = 0; loop < 4 && XjsAiStripShellOne(&shell);) {}
    mods->clear();
    if (shell == rest) return false;
    if (restLen) *restLen = shell.size();
    if (shell.empty()) return true;
    return XjsAiParseClause(shell, mods, cx.Next());
}

/* 方案 → **胶囊值** (规范说法)。这一串就是用户在搜索框里看见、能就地改的东西:
 * `扩展名` · `重复,至少3份` · `父文件夹,前10组` · `修改日期=月`。
 * 日期维恒把单位写出来 (不写就是按天) —— 看得见的才是执行的 (用户口径"折进长串的条件 = 没实现") */
static std::wstring XjsAiGroupSpecOf(const XjsAiGroupPlan& p) {
    const XjsGroupDim& d = XJS_GROUP_DIMS[p.dim];
    std::wstring spec = d.word;
    if (d.timeCol) spec += L"=" + (p.unit.empty() ? std::wstring(L"天") : p.unit);
    const std::wstring thr = XjsAiGroupThrWord(p.op, p.num);
    if (!thr.empty()) spec += L"," + thr;
    if (!p.limit.empty()) spec += L",前" + p.limit + L"组";
    if (!p.having.empty()) spec += L"," + p.having;
    if (p.sortTarget >= 0) {   /* 组行排序与阈值/前几组同一挂法: 胶囊上看得见才改得动 */
        spec += L"," + std::wstring(XjsGroupSortWordOf(p.sortTarget));
        if (p.sortAsc != XjsGroupSortAsc(p.sortTarget)) spec += p.sortAsc ? L"升序" : L"降序";
    }
    return spec;
}

/* 说法词 → 维度下标 (-1 = 不认识)。规范词优先, 再认拆句器那张说法表 (同义词 + 日期单位),
   于是 `@分组:后缀` / `@分组:文件夹` / `@分组:月份` 与 `@一句话:` 认的是同一套词 */
static int XjsGroupDimOfHead(const std::wstring& head, std::wstring* unit) {
    for (int i = 0; i < XJGD_N; i++)
        if (head == XJS_GROUP_DIMS[i].word) return i;
    for (const auto& w : XJS_AI_GROUP_DIMS) {
        if (head != w.word) continue;
        if (w.unit && unit) *unit = w.unit;
        return w.dim;
    }
    return -1;
}

/* 这一句分组说法要哪个**索引可选字段**开了才查得动 (0 = 不依赖, 核心列恒可用)。
 * 字段闸门在宿主 (本模块不查引擎状态), 但"哪一维要哪一列"只有这张表知道 —— 导出给宿主问,
 * 不在宿主再抄一份日期词表 (与时间三档的 fieldKey 同一条口径: 没开就红字, 不摆恒空查询) */
int XjsNlGroupTimeDim(const std::wstring& spec) {
    const std::wstring s = XjsNlTrim(spec);
    const size_t comma = s.find(L',');
    const std::wstring first = XjsNlTrim(comma == std::wstring::npos ? s : s.substr(0, comma));
    const size_t eq = first.find(L'=');
    const std::wstring head = XjsNlTrim(eq == std::wstring::npos ? first : first.substr(0, eq));
    std::wstring unit;
    const int dim = XjsGroupDimOfHead(head, &unit);
    return dim < 0 ? 0 : XJS_GROUP_DIMS[dim].timeDim;
}

/* 同上, 但给的是**引擎字段名** (那一维没有对应档位时只能这样问, 如 `别名`)。NULL = 不吃可选字段 */
const wchar_t* XjsNlGroupFieldKey(const std::wstring& spec) {
    const std::wstring s = XjsNlTrim(spec);
    const size_t comma = s.find(L',');
    const std::wstring first = XjsNlTrim(comma == std::wstring::npos ? s : s.substr(0, comma));
    const size_t eq = first.find(L'=');
    const std::wstring head = XjsNlTrim(eq == std::wstring::npos ? first : first.substr(0, eq));
    std::wstring unit;
    const int dim = XjsGroupDimOfHead(head, &unit);
    return dim < 0 ? NULL : XJS_GROUP_DIMS[dim].fieldKey;
}

/* `@分组:` 的值 → 真 SQL (契约见 xjs_nl.h)。**空串 = 读不懂**, 与其余各档同一条铁律。
 * 拆句器只产规范说法, 建段时由宿主调这里编 —— 说法表与 SQL 表都是上面那一份, 不会漂 */
std::string XjsNlGroupSql(const std::wstring& raw) {
    const std::wstring s = XjsNlTrim(raw);
    if (s.empty()) return "";
    int dim = -1;
    int sortTarget = -1; bool sortAsc = false;
    bool minFile = false, maxFile = false, minSize = false, maxSize = false;
    bool latestFile = false;
    bool maxNameLen = false, minNameLen = false;
    std::wstring unit, op, num, limit;
    std::string havingExpr;
    auto addHaving = [&havingExpr](const std::string& e) {
        if (!havingExpr.empty()) havingExpr += " AND ";
        havingExpr += e;
    };
    size_t pos = 0;
    while (pos < s.size()) {
        const size_t c = s.find(L',', pos);
        const std::wstring seg = XjsNlTrim(c == std::wstring::npos ? s.substr(pos) : s.substr(pos, c - pos));
        pos = (c == std::wstring::npos) ? s.size() : c + 1;
        if (seg.empty()) continue;
        if (dim < 0) {
            /* 第一段 = `维度[=单位]`。先认规范词, 再认拆句器那张说法表 —— 于是手写 `@分组:后缀` /
               `@分组:文件夹` 也认 (与 `@一句话:` 同一套词, 用户不必记两套) */
            const size_t eq = seg.find(L'=');
            const std::wstring head = XjsNlTrim(eq == std::wstring::npos ? seg : seg.substr(0, eq));
            const std::wstring tail = eq == std::wstring::npos ? std::wstring() : XjsNlTrim(seg.substr(eq + 1));
            dim = XjsGroupDimOfHead(head, &unit);
            if (dim < 0) return "";
            if (!tail.empty()) unit = tail;
            continue;
        }
        std::wstring o, nn;
        if (XjsAiGroupThrOf(seg, &o, &nn)) { op = o; num = nn; continue; }   /* 份数阈值 */
        {
            std::wstring mm;
            if (XjsAiGroupMinMaxOf(seg, &mm)) {
                if (mm == L"最小文件") minFile = true;
                else if (mm == L"最大文件") maxFile = true;
                else if (mm == L"最小文件大小" || mm == L"最小大小") minSize = true;
                else if (mm == L"最大文件大小" || mm == L"最大大小") maxSize = true;
                else if (mm == L"最新文件") latestFile = true;
                else if (mm == L"最长文件名" || mm == L"文件名最长") maxNameLen = true;
                else if (mm == L"最短文件名" || mm == L"文件名最短") minNameLen = true;
                continue;
            }
        }
        /* 组内格式过滤 (`每个类型里最小的图片`): 不写进组 SQL —— 引擎的组行路径只认
           `Size >= 0` 这一条 WHERE，多挂 AND 会整段回 0。格式先成一颗普通 EXT 胶囊，
           分组段扫的就是它筛完的候选（见 XjsAiGroupMinMaxFormatAlias 的调用点）。 */
        int st = -1; bool sa = false;
        if (XjsAiGroupSortOf(seg, &st, &sa)) {
            /* 多段排序 (`按份数,按总大小`) 只认第一段：引擎一个 GROUP BY 只有一个 ORDER BY，
               后一段不能静默把整条分组 SQL 判空——那样会退化成通配符全量（2026-12-07 macOS
               实测 g35）。第一段是用户先说的口径，保留它比丢掉整组更接近原意。 */
            if (sortTarget < 0) { sortTarget = st; sortAsc = sa; }
            continue;
        }
        /* 前几组: `前N组` / `头N` / `最N个` */
        static const wchar_t* const LEADS[] = { L"前", L"头", L"最", NULL };
        static const wchar_t* const TAILS[] = { L"组", L"个", L"名", L"条", L"行", L"位", NULL };
        bool hit = false;
        for (const wchar_t* const* h = LEADS; *h && !hit; h++) {
            if (seg.size() < 2 || seg.rfind(*h, 0) != 0) continue;
            size_t len = 0; long long v = 0;
            if (!XjsAiGroupFindNumAt(seg, 1, &len, &v)) continue;
            const std::wstring restSeg = seg.substr(1 + len);
            for (const wchar_t* const* t = TAILS; *t; t++)
                if (restSeg.empty() || restSeg == *t) { limit = std::to_wstring(v); hit = true; break; }
        }
        if (hit) continue;
        /* 组行评分条件：`平均评分>3` / `最低评分<=2` / `最小评分>2`。 */
        {
            size_t sat = std::wstring::npos;
            const char* agg = "AVG(Score)";
            if (seg.rfind(L"平均评分", 0) == 0) sat = 4;
            else if (seg.rfind(L"平均星级", 0) == 0) sat = 4;
            else if (seg.rfind(L"最小评分", 0) == 0) { sat = 4; agg = "MIN(Score)"; }
            else if (seg.rfind(L"最低评分", 0) == 0) { sat = 4; agg = "MIN(Score)"; }
            else if (seg.rfind(L"最大评分", 0) == 0) { sat = 4; agg = "MAX(Score)"; }
            else if (seg.rfind(L"最高评分", 0) == 0) { sat = 4; agg = "MAX(Score)"; }
            else if (seg.rfind(L"评分", 0) == 0) sat = 2;
            else if (seg.rfind(L"星级", 0) == 0) sat = 2;
            if (sat != std::wstring::npos) {
                const std::wstring body = XjsNlTrim(seg.substr(sat));
                /* `最小评分在2到5之间`：与尺寸区间同一读法，评分是小数，展开成两条边界。 */
                if (body.rfind(L"在", 0) == 0) {
                    const size_t to = body.find(L"到", 1);
                    const size_t to2 = to == std::wstring::npos ? body.find(L"至", 1) : to;
                    const size_t tailAt = to2 == std::wstring::npos ? std::wstring::npos : body.find(L"之间", to2 + 1);
                    if (tailAt != std::wstring::npos && tailAt + 2 == body.size()) {
                        const std::wstring lo = XjsNlTrim(body.substr(1, to2 - 1));
                        const std::wstring hi = XjsNlTrim(body.substr(to2 + 1, tailAt - to2 - 1));
                        auto parseScore = [](const std::wstring& t, double* v) {
                            if (t.empty()) return false;
                            wchar_t* end = nullptr;
                            *v = wcstod(t.c_str(), &end);
                            return end && *end == L'\0';
                        };
                        double loV = 0, hiV = 0;
                        if (parseScore(lo, &loV) && parseScore(hi, &hiV) && loV <= hiV) {
                            addHaving(std::string(agg) + " >= " + XjsNlUtf16ToUtf8(lo) +
                                      " AND " + agg + " <= " + XjsNlUtf16ToUtf8(hi));
                            continue;
                        }
                    }
                }
                static const struct { const wchar_t* word; const wchar_t* op; } SOPS[] = {
                    { L"不少于", L">=" }, { L"不低于", L">=" }, { L"不小于", L">=" }, { L"至少", L">=" },
                    { L"超过", L">" }, { L"大于", L">" }, { L"高于", L">" }, { L"不超过", L"<=" },
                    { L"不高于", L"<=" }, { L"不大于", L"<=" }, { L"不到", L"<" }, { L"小于", L"<" },
                    { L"少于", L"<" }, { L"低于", L"<" }, { L"等于", L"=" }, { L"=", L"=" },
                    { L">=", L">=" }, { L"<=", L"<=" }, { L">", L">" }, { L"<", L"<" }, { NULL, NULL }
                };
                const wchar_t* sop = NULL;
                size_t sv = 0;
                for (const auto* sopIt = SOPS; sopIt->word; sopIt++) {
                    const size_t n = wcslen(sopIt->word);
                    if (body.size() > n && body.compare(0, n, sopIt->word) == 0) { sop = sopIt->op; sv = n; break; }
                }
                const std::wstring tok = sop ? XjsNlTrim(body.substr(sv)) : std::wstring();
                bool tokNum = !tok.empty();
                for (const wchar_t ch : tok) if (!iswdigit(ch) && ch != L'.') { tokNum = false; break; }
                if (sop && tokNum) {
                    addHaving(std::string(agg) + " " + XjsNlUtf16ToUtf8(sop) + " " + XjsNlUtf16ToUtf8(tok));
                    continue;
                }
                return "";
            }
        }
        /* 裸比较段 `>20` / `<=5`：分句层把 `文件数量大于20` 折成阈值后挂上来的旧形态，
           仍按 COUNT(*) 阈值读，不能因为组行多了具名列就把它判红。 */
        {
            static const struct { const wchar_t* word; const wchar_t* op; } BARE[] = {
                { L">=", L">=" }, { L"<=", L"<=" }, { L">", L">" }, { L"<", L"<" },
                { L"=", L"=" }, { NULL, NULL }
            };
            const wchar_t* bop = NULL;
            size_t bn = 0;
            for (const auto* b = BARE; b->word; b++) {
                const size_t n = wcslen(b->word);
                if (seg.size() > n && seg.compare(0, n, b->word) == 0) { bop = b->op; bn = n; break; }
            }
            const std::wstring btok = bop ? XjsNlTrim(seg.substr(bn)) : std::wstring();
            bool bnum = !btok.empty();
            for (const wchar_t ch : btok) if (!iswdigit(ch)) { bnum = false; break; }
            if (bop && bnum) {
                op = bop;
                num = btok;
                continue;
            }
        }
        /* 组行份数条件：`文件数量 > 10` / `文件数>100`。与阈值档同一条 COUNT(*)。 */
        {
            static const wchar_t* const CNTHEADS[] = {
                L"总文件数", L"文件总数", L"文件数量", L"文件数", L"总数量", L"数量", L"份数", NULL
            };
            const wchar_t* head = NULL;
            for (const wchar_t* const* hp = CNTHEADS; *hp; hp++) {
                const size_t n = wcslen(*hp);
                if (seg.size() > n && seg.compare(0, n, *hp) == 0) { head = *hp; break; }
            }
            if (head) {
                const std::wstring body = XjsNlTrim(seg.substr(wcslen(head)));
                static const struct { const wchar_t* word; const wchar_t* op; } COPS[] = {
                    { L"不少于", L">=" }, { L"不低于", L">=" }, { L"不小于", L">=" }, { L"至少", L">=" },
                    { L"超过", L">" }, { L"大于", L">" }, { L"高于", L">" }, { L"不超过", L"<=" },
                    { L"不高于", L"<=" }, { L"不大于", L"<=" }, { L"不到", L"<" }, { L"小于", L"<" },
                    { L"少于", L"<" }, { L"低于", L"<" }, { L"等于", L"=" }, { L"=", L"=" },
                    { L">=", L">=" }, { L"<=", L"<=" }, { L">", L">" }, { L"<", L"<" }, { NULL, NULL }
                };
                const wchar_t* opFound = NULL;
                size_t valAt = 0;
                for (const auto* opIt = COPS; opIt->word; opIt++) {
                    const size_t n = wcslen(opIt->word);
                    if (body.size() > n && body.compare(0, n, opIt->word) == 0) {
                        opFound = opIt->op; valAt = n; break;
                    }
                }
                const std::wstring tok = opFound ? XjsNlTrim(body.substr(valAt)) : std::wstring();
                bool tokNum = !tok.empty();
                for (const wchar_t ch : tok) if (!iswdigit(ch)) { tokNum = false; break; }
                if (opFound && tokNum) {
                    addHaving(std::string("COUNT(*) ") + XjsNlUtf16ToUtf8(opFound) + " " + XjsNlUtf16ToUtf8(tok));
                    continue;
                }
                return "";
            }
        }
        /* 组行的文件夹聚合条件：`总大小>1G` / `平均大小>10M`。 */
        if (seg.rfind(L"总大小", 0) == 0 || seg.rfind(L"平均大小", 0) == 0) {
            const bool total = seg.rfind(L"总大小", 0) == 0;
            const std::wstring body = XjsNlTrim(seg.substr(total ? 3 : 4));
            /* `平均大小在1M到10M之间`：组行区间用 BETWEEN，左右都必须是带单位的尺寸。 */
            if (body.rfind(L"在", 0) == 0) {
                const size_t to = body.find(L"到", 1);
                const size_t to2 = to == std::wstring::npos ? body.find(L"至", 1) : to;
                if (to2 != std::wstring::npos) {
                    const size_t tailAt = body.find(L"之间", to2 + 1);
                    if (tailAt != std::wstring::npos && tailAt + 2 == body.size()) {
                        const std::wstring lo = XjsNlTrim(body.substr(1, to2 - 1));
                        const std::wstring hi = XjsNlTrim(body.substr(to2 + 1, tailAt - to2 - 1));
                        long long loBytes = 0, hiBytes = 0;
                        if (!lo.empty() && !hi.empty() &&
                            XjsNlSizeBytesLit(lo, &loBytes) && loBytes > 0 &&
                            XjsNlSizeBytesLit(hi, &hiBytes) && hiBytes >= loBytes) {
                            addHaving((total ? "SUM(Size)" : "AVG(Size)") +
                                      std::string(" >= ") + std::to_string(loBytes) +
                                      " AND " + (total ? "SUM(Size)" : "AVG(Size)") +
                                      " <= " + std::to_string(hiBytes));
                            continue;
                        }
                    }
                }
            }
            static const struct { const wchar_t* word; const wchar_t* op; } OPS[] = {
                { L"不少于", L">=" }, { L"不低于", L">=" }, { L"不小于", L">=" }, { L"至少", L">=" }, { L"超过", L">" },
                { L"大于", L">" }, { L"高于", L">" }, { L"不超过", L"<=" }, { L"不高于", L"<=" }, { L"不大于", L"<=" },
                { L"不到", L"<" }, { L"小于", L"<" }, { L"少于", L"<" }, { L"低于", L"<" },
                { L"等于", L"=" }, { L"是", L"=" }, { L"为", L"=" }, { L"=", L"=" }, { L">=", L">=" }, { L"<=", L"<=" },
                { L">", L">" }, { L"<", L"<" }, { NULL, NULL }
            };
            const wchar_t* opFound = NULL;
            size_t valAt = 0;
            for (const auto* opIt = OPS; opIt->word; opIt++) {
                const size_t n = wcslen(opIt->word);
                if (body.size() > n && body.compare(0, n, opIt->word) == 0) {
                    opFound = opIt->op; valAt = n; break;
                }
            }
            if (!opFound) return "";
            const std::wstring sizeTok = XjsNlTrim(body.substr(valAt));
            long long bytes = 0;
            if (sizeTok.empty() || !XjsNlSizeBytesLit(sizeTok, &bytes) || bytes < 0) return "";
            addHaving(std::string(total ? "SUM(Size) " : "AVG(Size) ") + XjsNlUtf16ToUtf8(opFound) +
                      " " + std::to_string(bytes));
            continue;
        }
        return "";                                       /* 认不出的段 = 读不懂, 不猜 */
    }
    if (dim < 0) return "";
    if (maxNameLen && minNameLen) return "";   /* 两个长度极值方向冲突，不静默裁决 */
    if (!op.empty() && !havingExpr.empty()) return "";   /* 两条 HAVING 不静默合并 */
    /* 父文件夹组行没有上限时引擎回 0 行（b164 实测：`按文件夹分组` 0、`前10组` 10）。
       与裸聚合统一截 1000 组同口径，补一个默认组数，避免「每个文件夹的最小文件」这类
       合法问法被无界父文件夹分组吞成 0。 */
    if (limit.empty() && (dim == XJGD_FOLDER || dim == XJGD_SIZE || dim == XJGD_NAME))
        limit = L"1000";
    const XjsGroupDim& d = XJS_GROUP_DIMS[dim];
    /* 单位只对日期维有意义 (`扩展名=月` 是写错了, 不是"忽略那个单位") —— 不猜, 红字 */
    if (!d.timeCol && !unit.empty()) return "";
    std::string cols, key;
    if (d.timeCol) {
        /* 日期维: 按单位现拼 `DATE_TRUNC('month', ModTime)`。单位说法不认识就回空
           (`=季度` 这种引擎没有的单位, 编出来也是假 SQL)。
           再带一列 `MIN(那一列)` = 这一组里的最早时间, 组行的时间列靠它才说得出"多久之前" */
        const wchar_t* u = XjsGroupUnitOf(unit);
        if (!u) return "";
        key = "DATE_TRUNC('" + XjsNlUtf16ToUtf8(std::wstring(u)) + "', " +
              XjsNlUtf16ToUtf8(std::wstring(d.timeCol)) + ")";
        cols = key + ", COUNT(*), SUM(Size), MIN(" + XjsNlUtf16ToUtf8(std::wstring(d.timeCol)) + ")";
    } else {
        cols = XjsNlUtf16ToUtf8(std::wstring(d.cols));
        key = XjsNlUtf16ToUtf8(std::wstring(d.key));
        /* 每一组都带一个"这一组最近被动过"的时间, 组行的时间列才不是整列空白
           (宿主按投影列名找回, 见 XjsApplyAggGroupRow) */
        if (cols.find("MAX(ModTime)") == std::string::npos) cols += ", MAX(ModTime)";
    }
    /* 每组最小/最大文件（大小）：与宿主 GroupSql 同一组投影，供胶囊校验与实际组行统计列取用。
       带 ASCII 别名，宿主按字段名取，不依赖投影顺序。 */
    if (minFile) cols += ", MIN(FName) AS minfile";
    if (maxFile) cols += ", MAX(FName) AS maxfile";
    if (minSize) cols += ", MIN(Size) AS minsize";
    if (maxSize) cols += ", MAX(Size) AS maxsize";
    /* b180：组内文件名长度实值 + 文件名。MAXLEN/MINLEN 只出长度，
       MAXLENFILE/MINLENFILE 同时保留对应文件名；宿主统计列两者都显示。 */
    if (maxNameLen) {
        cols += ", MAXLEN(FName) AS maxnamelen, MAXLENFILE(FName) AS maxnamefile";
        if (sortTarget < 0) { sortTarget = XJGS_NAMELEN; sortAsc = false; }
    }
    if (minNameLen) {
        cols += ", MINLEN(FName) AS minnamelen, MINLENFILE(FName) AS minnamefile";
        if (sortTarget < 0) { sortTarget = XJGS_NAMELEN; sortAsc = true; }
    }
    /* `最新文件` 的组行统计列要显示“最新修改”，日期维也要带一列
       MAX(ModTime)；非日期维的恒带列在上面，不重复。 */
    if (latestFile && d.timeCol && cols.find("MAX(ModTime)") == std::string::npos)
        cols += ", MAX(ModTime)";
    if (latestFile && sortTarget >= 0) return "";   /* 与显式排序冲突，不静默裁决 */
    if (latestFile && !d.timeCol) sortTarget = XJGS_MTIME;
    /* 排序: 没说就按维度表那一行的默认 (`重复`=份数、`父文件夹`=总大小 —— "最占地方"四个字就是总大小),
       说了才换。要按 SUM/AVG 排先把那一列摆进投影: 引擎的组行数据 (合计/份数) 从投影里取,
       没写的列显 '-' (见宿主 XjsApplyAggGroupRow), 拿它排序也就没有依据。
       **日期维例外** (2026-11-03 用户口径"按时间分组,似乎不应该按分组项目数量进行排序,不然时间就是
       乱序的了"): 默认按**时间桶本身**排, 新的在前 —— 按份数排会把 8-18 / 5-12 / 10-19 搅在一起,
       而这一族问的就是"哪天/哪月有多少"。要按份数请明说 `按份数` */
    std::string ord = XjsNlUtf16ToUtf8(std::wstring(d.order));
    if (d.timeCol && sortTarget < 0) ord = key + " DESC";
    if (sortTarget >= 0) {
        if (sortTarget == XJGS_SUM && cols.find("SUM(Size)") == std::string::npos) cols += ", SUM(Size)";
        if (sortTarget == XJGS_AVG && cols.find("AVG(Size)") == std::string::npos) cols += ", AVG(Size)";
        if (sortTarget == XJGS_SCORE && cols.find("AVG(Score)") == std::string::npos) cols += ", AVG(Score)";
        if (sortTarget == XJGS_SCORE_MAX && cols.find("MAX(Score)") == std::string::npos) cols += ", MAX(Score)";
        if (sortTarget == XJGS_SCORE_MIN && cols.find("MIN(Score)") == std::string::npos) cols += ", MIN(Score)";
        std::string e;
        switch (sortTarget) {
            case XJGS_COUNT: e = "COUNT(*)"; break;
            case XJGS_SUM:   e = "SUM(Size)"; break;
            case XJGS_AVG:   e = "AVG(Size)"; break;
            case XJGS_MTIME: e = "MAX(ModTime)"; break;
            case XJGS_SCORE: e = "AVG(Score)"; break;
            case XJGS_SCORE_MAX: e = "MAX(Score)"; break;
            case XJGS_SCORE_MIN: e = "MIN(Score)"; break;
            case XJGS_NAMELEN: e = minNameLen ? "MINLEN(FName)" : "MAXLEN(FName)"; break;
            /* 大小区间维的组键是 CASE 表达式：引擎能 GROUP BY，但 ORDER BY 同一串
               CASE 会整段回 0 行（2026-12-07 macOS 实测）。档位按 MIN(Size) 排就是
               用户要的“从小到大”/反向，语义不变。 */
            default:         e = (dim == XJGD_BAND) ? "MIN(Size)" : key; break;        /* 组键本身 (日期维 = 那个 DATE_TRUNC 表达式) */
        }
        ord = e + (sortAsc ? " ASC" : " DESC");
    }
    /* 分组**不改变查询对象** (2026-11-04 用户实锤: 链上写了 `@扩展名:全部目录`(IsDir=1),
       分组段却硬编码 `WHERE IsDir = 0`, 状态栏那条 SQL 直接把对象改成文件, 结果与用户的
       "C盘的全部目录" 完全相反)。链上"要文件还是要目录"由前面的类型段决定, 分组段排在
       链尾、扫的是前面各段筛完的候选 —— 再自己筛一次 IsDir 就是拿已经收窄的范围重新定义。
       唯一例外 = **按内容分组** (`重复` / `内容`): 目录没有正文, 混进来只会全归到空 MD5 那一组,
       所以这两维仍筛文件。 */
    const bool filesOnly = (dim == XJGD_DUP || dim == XJGD_MD5);
    std::string sql = "SELECT " + cols + " FROM alltable";
    if (filesOnly) sql += " WHERE IsDir = 0";
    /* 无上游筛选的裸分组（`按文件夹分组` / `按总大小排序`）此前在引擎里会回 0 行：
       没有 WHERE 的 GROUP BY 走不到组行执行分支。这里补一条恒真条件 `Size >= 0`
       （文件/目录的 Size 都不小于 0），语义不变，只把语句送进可执行的扫描路径。
       上游已有筛选时也仍然成立，不会改变分组对象。 */
    else if (dim == XJGD_SCORE) {
        /* 未评分行在库里是 int16 上限 32767（macOS 实测首组就是 32767），
           它会冒充"最高分"占据按评分排序的首组；分组时排除。 */
        sql += " WHERE Size >= 0 AND Score <> 32767";
    }
    else if (d.timeCol) {
        /* 根目录等缺时间行在库里是 2^40-1 哨兵（宿主按秒解读会显示 36443-02），
           裸 `WHERE Size >= 0` 会把它送进 DATE_TRUNC 并污染按时间排序的首组。
           这里用一条 BETWEEN 把缺位/哨兵挡在组外；三段 AND 引擎会回 0 组，
           所以仍保持"一条恒真 + 一条时间范围"两条谓词。 */
        sql += " WHERE Size >= 0 AND " + XjsNlUtf16ToUtf8(std::wstring(d.timeCol)) +
               " BETWEEN 1 AND 99999999999";
    }
    else sql += " WHERE Size >= 0";
    sql += " GROUP BY " + key;
    if (!havingExpr.empty()) sql += " HAVING " + havingExpr;
    else if (!op.empty()) sql += " HAVING COUNT(*) " + XjsNlUtf16ToUtf8(op) + " " + XjsNlUtf16ToUtf8(num);
    else if (d.having) sql += std::string(" HAVING ") + XjsNlUtf16ToUtf8(std::wstring(d.having));
    sql += " ORDER BY " + ord;
    if (!limit.empty()) sql += " LIMIT " + XjsNlUtf16ToUtf8(limit);
    return sql;
}

/* 这一句分组说法最终按字节排吗 (`SUM(Size)` / `AVG(Size)`): 分组图表拿它决定条长取合计还是份数。
   **判据 = 上面那条语句自己拼出来的 ORDER BY** —— 维度表里"父文件夹默认按总大小"这种口径只有
   一份 (XJS_GROUP_DIMS), 在这里再抄一张"哪一维按大小"的表迟早漂。回假 = 按份数 (或编不出 SQL) */
bool XjsNlGroupSortBySize(const std::wstring& spec) {
    const std::string sql = XjsNlGroupSql(spec);
    const size_t at = sql.rfind(" ORDER BY ");
    if (at == std::string::npos) return false;
    const std::string frag = sql.substr(at);
    return frag.find("SUM(Size)") != std::string::npos || frag.find("AVG(Size)") != std::string::npos;
}

/* 分组查询的**范围不写进分组语句**: 摘掉触发词与脚手架词后剩下的半句原样交回原链路, 由路径/格式/
   大小/时间各成一颗普通胶囊 —— 多重搜索逐段收窄, 而带 `ORDER BY` 的一段自动排到链尾
   (宿主 `XjsStagePrio`), 所以分组阶段扫的就是前面各段筛完的候选, 范围天然是用户说的那一片
   (2026-11-02 核引擎查询流水线; 早先"聚合拿不到当前链、范围必须折进 WHERE"的口径已推翻)。
   折进 WHERE 还会让条件在界面上看不见、盘符/系统文件夹/通配正则各要在这族里重抄一遍 */
/* 这句剥完句首是不是以**可探测的绝对路径**打头 (盘根/共享形状、不含通配符):
   分组桥据此让位 —— 见 XjsAiTryGroupQuery 头注 */
static bool XjsAiGroupYieldToPath(const std::wstring& s, const XjsAiCtx& cx) {
    if (!cx.fields || !cx.fields->pathProbe) return false;
    std::wstring t = XjsAiPathPeel(s);
    for (auto& c : t) if (c == L'/') c = L'\\';
    if (t.find(L'*') != std::wstring::npos || t.find(L'?') != std::wstring::npos) return false;
    /* 让位要让给**真会跑的档**: 探针答不动 (索引还没建好) 时切分档回 0 什么也不摘，本桥一让位
       就成了"分组桥不跑、切分档也不跑"= 这句必红。探测结果本身不看，只看这一族进不进得来 */
    size_t lastOk = 0; bool full = false;
    return XjsAiProbeAbsPath(t, cx, &lastOk, &full);
}
bool XjsAiTryGroupQuery(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    const std::wstring s0 = XjsNlTrim(raw);
    /* `重复的字符` 是名称特征 (名字里有相邻重复字符), 不是"重复文件"分组 ——
       `文件名里有重复的字符` 曾被分组桥按 `重复` 抢走 (2026-12-03 语料实测:
       落成 @分组:重复 + NAME[的字符])。只让这一种带宾语的说法让位;
       `文件名包含合同的重复文件` 没有 `的字符`, 照旧走分组。 */
    if (s0.find(L"重复的字符") != std::wstring::npos ||
        s0.find(L"重复字符") != std::wstring::npos) return false;
    /* 句首是绝对路径形状 = **分组桥让位给存在性切分档** (2026-11-05 用户实锤
       `D:\视频\软件帮我找出重复文件` 出成 `@路径:…软件出`): 本桥摘词是 find+erase
       全文啃 (STOP 表里有 帮我/找/的/文件…), 会把路径**中段**的字当虚词啃掉、前后粘成假路径 ——
       摘词发生在路径识别之前, 它没有"哪一截是路径"的概念。切分档排在正向链最前:
       先按文件系统切出真边界, 剩下的半句再递归进本桥 (那时句首不再是路径, 啃不到)。
       引号包住的 (`"D:\工作"里的重复文件`) 不让位: 闭引号本来就是地界, 那条走既有三档摘词
       (矩阵钉着); 通配符路径也不让 (glob 没有"存在"可问, 照旧走本桥) */
    if (XjsAiGroupYieldToPath(s0, cx)) return false;
    if (XjsAiGroupBadTimeQty(s0)) return false;
    XjsAiGroupPlan plan;
    /* 组行的排序说法先摘走 (`重复文件按总大小` / `按扩展名分组按份数排`), 剩下的半句才拿去定维 ——
       反过来跑会两头错: ① STOP 把 `大小`/`按` 当连接壳啃掉, 用户明说的排序静默丢掉;
       ② `按大小分组按扩展名排` 里那一截 大小 是分组维、扩展名才是排序列, 定维要先看见干净的句子 */
    std::wstring s = s0;
    XjsAiGroupSortIn(s, &plan.sortTarget, &plan.sortAsc);
    /* 组行排不了的列 (评分/创建时间/属性/别名…) 摘出来交给排序档, 让它照旧成一颗 `@排序:` */
    XjsNlAiCond fileSort;
    const bool gotSort = XjsAiGroupSortOut(s, &fileSort);
    /* 路径 D 只在**入口子句**上认 (cx.depth == 0): 名称+扩展名那类拆分器会把 `归类的文档` 的前半截
       `归类` 单独递归喂回来 (cx.Next()), 那一片段当然"动词站在谓语位"—— 在那里补默认维等于给一句
       "找名叫归类的文档"凭空挂一条分组 (2026-11-03 语料实锤) */
    if (!XjsAiGroupPlanOf(s, &plan) &&
        !(cx.depth == 0 && XjsAiGroupDefaultPlan(s, cx, &plan))) return false;
    /* 先摘阈值/前几组这些话 (它们和触发词叠着: `没有重复的文件` 里先摘 `重复` 就只剩 `没有的文件`,
       那条说法再也认不出), 再摘触发词/维度词 */
    std::wstring work = s;
    XjsAiGroupTune(work, &plan);
    /* 触发词/维度词按内容摘 (不是按原句下标), 所以排序段已经摘走也不会影响这里 */
    for (size_t at; !plan.eraseWord.empty() && (at = work.find(plan.eraseWord)) != std::wstring::npos; )
        work.erase(at, plan.eraseWord.size());
    std::vector<XjsNlAiCond> mods;
    /* 摘词的三档 × 取"产出的条件最少"的那一档:
       ① 连容器词一起摘 (`哪些目录最占地方` 摘完只剩聚合, 不该再多一颗"只要目录")
       ② 留着容器词   (`下载文件夹里的重复文件` 摘掉 文件夹 只剩 `下载`, 那两个字要带 文件夹 才是系统文件夹)
       ③ 完全不摘     (`文件名包含合同的重复文件` 里 STOP 把 `文件` 当连接壳啃掉, 名称档就再也认不出那个标签)
       摘得越狠越容易把真值啃成半截字面量, 所以不是"先试通就收", 而是**三档都试、取最干净的那一档**:
       条件越少 = 剩下的半句越是只说了"怎么分组"; 同分按 ①→②→③ (旧口径优先) (2026-11-03 实测
       `下载文件夹里的重复文件` 走① 落出一颗 `@文件名:下载` 的假条件, 走② 才是 `@路径:下载文件夹`) */
    {
        bool have = false;
        for (int k = 0; k < 3; k++) {
            std::vector<XjsNlAiCond> cand;
            if (!XjsAiGroupMods(work, k >= 1, cx, &cand, k <= 1 ? 2 : 0)) continue;
            /* 条件更少的那一档赢 (摘得越狠越容易把真值啃成半截字面量: ② 的 `@路径:下载文件夹`
               比 ③ 的 `@文件名:下载`+`@扩展名:文件` 干净); **同分取更靠前的档位** = 旧口径
               (`"D:\工作"这个文件夹的重复文件` 走① 得到 `@路径:D:\工作`, 走② 摘掉引号后
               会把 工作 与 文件夹 粘成一个假目录, 2026-11-03 实测) */
            if (!have || cand.size() < mods.size()) { mods = cand; have = true; }
            if (mods.empty()) break;
        }
        if (!have) return false;
    }
    for (const auto& m : mods) XjsAiPush(out, m);   /* 筛选的胶囊在前, 分组那颗在最后 (链是逐段收窄的) */
    if (gotSort) XjsAiPush(out, fileSort);           /* 组行排不了的那一列: 照旧摆一颗 `@排序:` */
    XjsNlAiCond c;
    c.dim = XQD_GROUP;
    c.value = XjsAiGroupSpecOf(plan);
    c.pin = -1;
    XjsAiPush(out, c);
    return true;
}

bool XjsAiParseClauseGate(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    const std::wstring s = XjsNlTrim(raw);
    /* 分组查询族 (`重复文件` / `哪些目录最占地方` / `按扩展名分组`): 引擎没有"重复"这一列, 但能按列
       分组 → 折成一句规范说法交给 `@分组:` (值→SQL 见 XjsNlGroupSql)。**必须排在名称+扩展名拆分器之前** —— 那句
       `只出现一次的图片` 先被拆成"名字+图片"的话, "按份数筛"这一维就再也认不出来了 (只剩一条
       普通搜索), 用户要的分组结果根本没产生 (2026-11-02 自查) */
    const bool negPathLen = (s.rfind(L"除了", 0) == 0 || s.rfind(L"不在", 0) == 0 ||
                             s.rfind(L"不是", 0) == 0 || s.rfind(L"除", 0) == 0) &&
                            s.find(L"路径长度") != std::wstring::npos;
    /* 组内格式极值 (`每个类型里最小的图片`): 格式先成一颗 EXT 胶囊，再挂组行投影。
       顺序不能反 —— 链是逐段收窄的，组段排在 EXT 后面才只统计该格式。
       必须排在 XjsAiTryGroupQuery 之前：普通组桥只认 `最小的文件`，带格式尾时
       它会把 `图片` 留在剩下的半句里（或整句失败），这里先整句收掉。 */
    if (!negPathLen) {
        std::wstring gs, fw;
        if (XjsAiGroupMinMaxFormatAlias(s, &gs, &fw)) {
            XjsNlAiCond ec;
            ec.dim = XQD_EXT;
            ec.value = fw;
            ec.pin = -1;
            XjsAiPush(out, ec);
            XjsNlAiCond gc;
            gc.dim = XQD_GROUP;
            gc.value = gs;
            gc.pin = -1;
            XjsAiPush(out, gc);
            return true;
        }
    }
    /* b178：组行最新/文件名长度/总大小极值。格式词仍先成 EXT，组段只挂组参数。 */
    if (!negPathLen) {
        std::wstring gs, fw;
        if (XjsAiGroupRowExtremeAlias(s, &gs, &fw)) {
            if (!fw.empty()) {
                XjsNlAiCond ec;
                ec.dim = XQD_EXT;
                ec.value = fw;
                ec.pin = -1;
                XjsAiPush(out, ec);
            }
            XjsNlAiCond gc;
            gc.dim = XQD_GROUP;
            gc.value = gs;
            gc.pin = -1;
            XjsAiPush(out, gc);
            return true;
        }
    }
    if (!negPathLen && XjsAiTryGroupQuery(s, out, cx)) return true;
    /* 纯路径否定必须排在名称+扩展名拆分器之前：`除了桌面和下载文件夹的PDF` 先被拆成
       NAME `除了桌面和下载` + EXT `PDF`，取反闸就只剩一个假目标了。 */
    if (XjsAiTryNegPathClause(s, out, cx)) return true;
    if (XjsAiBareLooseCount(s)) return false;
    if (XjsAiNameExtSplit(s, out)) return true;
    /* 属性词优先 (`隐藏文件` / `系统文件`)：`隐藏` 同时挂在取反前缀表里 (2026-10-21 的"隐藏X=Y"那一族)，
       而 `隐藏文件` 说的是属性 —— 反形闸先跑就会把整句判成"把文件藏起来"而红字
       (2026-10-22 用户实锤 `文件夹里有隐藏文件`)。只给**纯属性词**这一条优先权 */
    if (!s.empty()) {
        XjsNlAiCond ac;
        std::wstring tt;
        if (XjsAiTryAttrEarly(s, &ac, &tt)) { XjsAiPushAttr(out, ac, tt); return true; }
    }
    /* 否定字打头的现成特征 (`没有扩展名的文件`) 排在取反闸**之前** — 见 XjsAiTryNegWordRule */
    if (!s.empty()) {
        XjsNlAiCond rc;
        std::wstring tt;
        if (XjsAiTryNegWordRule(s, &rc, &tt)) { XjsAiPushAttr(out, rc, tt); return true; }
    }
    /* 否定字打头的属性说法 (`不要隐藏的文件` / `没被隐藏的文件夹` / `不带临时属性的文件`)：
       属性档自己认得 `〔否定〕属性词` 的形状 (库里能写 `FAttr !~ 'H'`)，走条件取反闸反而会把
       `不要` 剥掉后剩下一个没人认的 `隐藏的文件` (2026-10-22 实测整族红字)。
       只接**开头是否定字**且属性档能翻成字母的那一种，其余句子一律照旧走下面的闸 */
    if (!s.empty() && XjsNlAttrNegHead(s)) {
        XjsNlAiCond ac;
        std::wstring tt;
        if (XjsAiTryAttr(s, &ac, &tt)) { XjsAiPushAttr(out, ac, tt); return true; }
    }
    /* `隐藏或者系统文件`: `隐藏` 同时是取反头，走到下面的取反闸会被当成动词吃掉。
       含 `或` 的整句先让属性档试一次；它只认纯属性词，名字/路径里的 `或` 不会误收。 */
    if (!s.empty() && s.find(L'或') != std::wstring::npos) {
        XjsNlAiCond ac;
        std::wstring tt;
        if (XjsAiTryAttr(s, &ac, &tt)) { XjsAiPushAttr(out, ac, tt); return true; }
    }
    if (!s.empty() && XjsAiTryTailExclude(s, out, cx)) return true;
    /* `除了桌面…` / `不在桌面…` / `不是桌面…`: 这三个前缀不在 XJS_AI_NEG_HEADS 里
       (`除了C盘` 由路径档正面吃)，但系统文件夹否定要靠取反闸。先单独放行，
       失败再走正面链路（`除了图片` 那族仍由扩展名档自己处理）。 */
    if (!s.empty()) {
        static const wchar_t* const PATH_NEG_HEADS[] = { L"除了", L"不在", L"不是", L"除", NULL };
        for (const wchar_t* const* p = PATH_NEG_HEADS; *p; p++) {
            const size_t n = wcslen(*p);
            if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) {
                if (XjsAiTryNegate(s, out, cx)) return true;
                break;
            }
        }
    }
    if (!s.empty() && XjsAiStartsWithNegHead(s)) {
        std::vector<XjsNlAiCond> nat;
        const bool posOk = XjsAiParseClausePositiveRt(s, &nat, cx);
        if (posOk && nat.size() == 1 && XjsAiIsNegCond(nat[0])) {
            XjsAiPush(out, nat[0]);
            return true;
        }
        /* 全员反形 (2026-11-14 正反混写分界: 正面链能把 `不包含A和不包含B` 一类整句吃成
           N 颗反形正则) —— 每颗都是自己的否定, AND 起来正是原句。原先只认"第一颗被翻",
           全反形落进取反闸会被**再翻一次** (双重否定, 方向整个翻错)。判据与下面 shape
           同一档: 只收 名称/内容 的正则反形; 尾上挂着扩展名/类型颗的不算 (那要整体翻,
           交给取反闸按原口径处理) */
        if (posOk && nat.size() >= 2) {
            bool allNeg = true;
            for (const auto& c1 : nat) {
                if ((c1.dim != XQD_NAME && c1.dim != XQD_CONTENT) || c1.pin != XMODE_REGEX ||
                    !XjsAiIsNegCond(c1)) { allNeg = false; break; }
            }
            if (allNeg) {
                for (const auto& c1 : nat) XjsAiPush(out, c1);
                return true;
            }
        }
        /* 否定 + 字面量 + 头名词 (`不要报价的台账`): 正面链的否定支 (XjsAiTryNameNounTail 里
           XjsAiNegLiteralValue 那一步) 已经把"不要"作用在它**紧挨着的那个字面量**上, 尾名词是
           要搜的东西、不是要排除的东西 —— 出来就是 [反形, 正面字面量] 两颗, 正是正确答案。
           原先这里只认 `nat.size()==1`, 两颗被丢掉、落到下面的取反闸, 而取反闸的 allName 支
           对**每一条**做 NegateRe → 用户要的台账被翻成"名字不含台账" (2026-11-05 审计:
           结果集方向整个反了, 还不红字)。
           采用的形状: 第一颗是反形 (否定确实被正面链吃在那一截上), 其余各颗都是正面字面量。 */
        if (posOk && nat.size() >= 2 && XjsAiIsNegCond(nat[0])) {
            bool shape = true;
            for (size_t i = 0; i < nat.size() && shape; i++) {
                if (nat[i].dim != XQD_NAME && nat[i].dim != XQD_CONTENT) shape = false;
                else if (nat[i].pin != XMODE_REGEX) shape = false;
                else if (i > 0 && XjsAiIsNegCond(nat[i])) shape = false;   /* 只认"第一颗被翻" */
            }
            if (shape) {
                for (const auto& c : nat) XjsAiPush(out, c);
                return true;
            }
        }
        return XjsAiTryNegate(s, out, cx);
        /* 不加"取反失败→正面重试"的兜底: `去掉大小`/`不要大于100M的文件` 这类句子正面链会
           产出多颗垃圾条件 (2026-10-24 试过被矩阵三连打回); `排除临时的` 一族的红字记在缺口清单 */
    }
    return XjsAiParseClausePositiveRt(raw, out, cx);
}
/* 入口 = **原样优先, 读不懂才摘掉"比哪一段"的说法重试** (上面说法层口径①: 摘词只发生在失败支,
   所以 `不要扩展名的文件` 这类"把 不要扩展名 当条件本体"的句子零变化)。
   dangling/dangTxt = 整句只剩一个限定时的去处 (`文件名…,不考虑扩展名` 的逗号把限定切成了独立子句):
   交回 XjsNlAiSplit 在句子层面挂上去, 于是限定词写在前写在后都一样。递归调用传 NULL = 不许当独立条件 */
/* 句尾的"还能找到吗"族疑问语气 (2026-10-30 十万句语料): 剥掉 = 同一句检索。
   在链路入口剥而不只靠 ⑭ 重试 —— `九十月份存的东西还能找到不` 的原样解析会先被
   裸计数档收成假条件 ("90 个『月份存的东西』"), 重试永远轮不到。字面量保护:
   句中有 名称/正文/内容 标签时不剥 (那类句子尾巴是要搜的字)。 */
static const wchar_t* const XJS_AI_TAIL_ASK[] = {
    L"还能找到不", L"还能找到吗", L"还能找到么", L"还能搜到不", L"还能搜到吗",
    L"找得到不", L"找得到吗", L"搜得到不", L"还在不在", L"还在吗", L"还有吗",
    /* 问列举/问位置的尾巴 (`电脑上的视频有哪些` `图片都在哪里`): 与句首 有什么/有哪些 同族,
       都是"把这些列出来"的说法。挂在**链路入口**这张表 (不是 ⑭ 的句尾祈使表) —— 原样解析会先
       把尾巴收成假条件 (`图片都在哪里` → NAME[图片都]), 重试永远轮不到 (2026-10-30 用户实锤)。
       `简历在哪个文件夹` 同族 (2026-11-11 探针): 不剥的话 EXT 档把 文件夹 收走、
       简历在哪个 落成字面量, 词典教的触发词永远轮不到认领。
       字面量保护 = 上面 XjsAiStripTailAsk 的 LABEL 闸: 句中有 名字/文件名/正文 标签时不剥 */
    L"都有哪些", L"都有什么", L"都有啥", L"有哪些", L"有什么", L"有啥", L"是哪些", L"是什么",
    L"在哪个文件夹", L"在哪个目录", L"在哪个位置", L"在什么地方",
    L"都在哪里", L"都在哪儿", L"在哪里", L"在哪儿", L"在哪",
    /* `一季度的原图有没有` = "…, 有没有?" 的口语句尾 (2026-10-30 语料配对实锤) */
    L"有没有", NULL
};
bool XjsAiStripTailAsk(std::wstring* s) {
    static const wchar_t* const LABEL[] = { L"文件名", L"主文件名", L"名字", L"名称", L"正文", L"内容", NULL };
    for (const wchar_t* const* p = LABEL; *p; p++)
        if (s->find(*p) != std::wstring::npos) return false;
    bool any = false;
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = XJS_AI_TAIL_ASK; *p; p++) {
            const size_t n = wcslen(*p);
            if (s->size() > n && _wcsicmp(s->c_str() + s->size() - n, *p) == 0) {
                std::wstring rest = XjsNlTrim(s->substr(0, s->size() - n));
                if (!rest.empty()) { *s = rest; any = true; cut = true; }
                break;
            }
        }
        if (!cut) break;
    }
    return any;
}

/* ---- 分组那一维的"时间单位"说法散在别的子句里 (`…分组,按年份哦`) ----
 * 单位词只对**日期维**有意义 (`修改日期=年`), 但用户常把它当独立一小段写 (逗号隔开),
 * 那一截自己既不是筛选条件也不是排序字段 → 整句红字。这里把它认出来, 挂到已解析出的
 * 那颗 `@分组:` 上 (值 = `修改日期=天` → `修改日期=年份`)。
 * 单字单位 (`年/月/周/天/日`) **必须带 按/以 前缀**才认: 裸一个 `月` 在别处是日期片段,
 * 在这里被吞成"按月的分组"就是静默改义。 */
bool XjsAiGroupUnitClause(const std::wstring& s0, std::wstring* word) {
    std::wstring s = XjsNlTrim(XjsNlStripTailPleasure(XjsNlTrim(s0)));
    bool hasPrefix = false;
    static const wchar_t* const PFX[] = { L"按照", L"按", L"以", NULL };
    for (const wchar_t* const* p = PFX; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > n && s.compare(0, n, *p) == 0) { s = XjsNlTrim(s.substr(n)); hasPrefix = true; break; }
    }
    if (s.empty() || (!hasPrefix && s.size() < 2)) return false;
    if (!XjsGroupUnitOf(s)) return false;                  /* 表外说法 (`按季度`) = 不认, 交给链路红字 */
    for (const auto* u = XJS_GROUP_TIME_UNITS; u->word; u++)
        if (s == u->word) { if (word) *word = s; return true; }
    return false;
}
/* 把单位挂到**最后一颗 `@分组:`** 上。回假 = 没有分组 / 那一维不是日期维 (单位没处放) */
bool XjsAiApplyGroupUnit(std::vector<XjsNlAiCond>* out, const std::wstring& word) {
    for (int i = (int)out->size() - 1; i >= 0; i--) {
        if ((*out)[i].dim != XQD_GROUP) continue;
        const std::wstring spec = (*out)[i].value;
        if (XjsNlGroupTimeDim(spec) == 0) return false;
        const size_t eq = spec.find(L'=');
        if (eq == std::wstring::npos) return false;
        size_t e = spec.find(L',', eq);
        if (e == std::wstring::npos) e = spec.size();
        const std::wstring next = spec.substr(0, eq + 1) + word + spec.substr(e);
        if (XjsNlGroupSql(next).empty()) return false;      /* 编不出这一句 = 这个单位说法不成立 */
        (*out)[i].value = next;
        return true;
    }
    return false;
}

