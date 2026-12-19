#include "xjs_nl_crt.h"
/* xjs_nl_ai.cpp — "@一句话:" 整句自然语言 → 多颗条件胶囊的拆句器
 * 契约见 xjs_nl.h。本文件不碰胶囊链/界面: 只把一句话拆成 (档号, 值, 匹配方式) 列表,
 * 由宿主原位替换掉那颗一句话胶囊。
 *
 * 设计口径:
 *   ① **每条候选都交给对应档的既有解析器验证** (XjsNlTimeSql / XjsNlSizeSql / XjsNlScoreSql /
 *      XjsNlExtSql) —— 本文件不自己发明条件, 与"读不懂 = 回空串"同一条铁律。
 *   ② 一个子句可以拆出多个条件: `我昨天晚上下载的视频` = 创建时间 + 扩展名。做法 = 先整句试
 *      时间/大小/评分 (它们认得尾缀 `…下载的文件`), 整句不成立再把**尾段**交给扩展名解析器,
 *      剩下的前缀继续解析。
 *   ③ **任何一段没读懂 = 整句失败** (调用方保留一句话胶囊并说出来), 不静默丢条件。
 *   ④ 文件名规则 (`数字开头` / `包含中文` …) 生成的是正则字面量, pin = 正则 —— 与用户手打
 *      `@文件名[正则]:^\d+` 产出同一个形状。
 *   ⑤ **原样解析优先, 归一化重试殿后** (步骤⑭): 整句读不懂时才剥句首客套/祈使 + 量词
 *      再解读 (`找一个文件` = 找 + 一个 + 文件 → 扩展名档 IsDir=0)。原样能解析的句子
 *      (含动词型祈使 `看过的视频`) 零变化; 量词剥除有"剥完必须剩可独立解析的条件头"
 *      的闸 (`一点`=一点钟 `这个月` `一分`=1分 不会被剥坏)。
 *   ⑥ **尾段切点词边界闸** (2026-10-20): 步骤④/⑩/⑪/⑫ 的切点不许落在连续 ASCII 字母数字串
 *      中间 (`mp4` 切不成 `mp` + `4`) —— 否则扩展名尾巴会被大小档当字节数收走, 见
 *      XjsAiMidAsciiWord 处注释。
 *
 * 支持范围: 时间三档 / 大小 / 评分 / 文件名规则 / 扩展名 / 路径 (盘符短语与绝对路径) /
 * 排序 (按大小排序 → `@排序:` 胶囊, 词表在 xjs_nl_sort.cpp) /
 * 包含 (里面有视频 → `@包含:` 胶囊, 宿主编成父子关联子查询)。
 * 属性与分类不在这一层 (需要词典/引擎状态, 不属于自然语言模块), 文档如实写。
 * 已知边界 (读不懂 = 红字, 不猜): 特征之间 `或` 已能拼成**一条**并集正则 (`包含中文或英文` →
 * `[\p{sc:Han}A-Za-z]`), 但一侧混了 AND (`中文、英文和数字`) 或跨档 (`非图片 或 pdf`) 仍红字;
 * 否定前导一处照旧 (`文件名不是数字` = 反形正则 ✓ 2026-10-21), 正反混写 (`包含中文和不包含数字`)
 * 2026-11-14 起按段中否定词分界翻成 正∧反 两颗 (但-连接 / 左截带 或 / 删除动词后接非特征词仍红字,
 * 见 xjs_nl_ai_namefeat.cpp 逻辑闸那支); 条件取反翻不出反形的 (时间窗 = 早于或晚于两段、
 * 一条里两个对象、模糊档) 红字; 时间档既有口径外的窗口写法 (`一个小时前` 请写 `一小时`,
 * 见 xjs_time.cpp 冠词口径); 单档胶囊 (`@扩展名:一个视频`) 的量词 —— 那是结构化入口,
 * 2026-11-13 拆分: 本文件只留子句切分/归一化/入口/匹配目标/错误族等骨架,
 *   各域认领拆到同目录 xjs_nl_ai_<域>.cpp, 内部契约收口在 xjs_nl_ai_int.h。
 * 量词归一只做在 @一句话 子句层。 */

#include "xjs_nl.h"
#include <algorithm>
#include <chrono>      /* 探测缓存的 TTL 时钟 (本文件不引 windows.h, 所以不用 XjsTickMs) */
#include <cwchar>
#include <cwctype>
#include <map>         /* 缓存表 (模块独立: 不经主程序的头间接获得) */
#include <string>
#include <vector>
#include "xjs_nl_ai_int.h"

/* 性能口径 (2026-10-30 语料实测, 计时插桩已拆): 失败行的大头是"失败定位 + 各档切点扫描"
   要跑几百个不同前缀的全链, 单链成本均匀摊在各档 (path ~13ms / name ~7ms / 尾段各 ~2-4ms,
   单句 27 字最长 ~890ms), 没有单一病态档。为此做的纯函数 memo (XjsNlMemoGet 一族 /
   XjsTsNormText / XjsAiParseClause) 只能压重复入参, 压不了不同前缀 —— 批量回归靠
   runner 多进程并行吃掉; 交互场景 (打字逐字重解析重叠前缀) 则正好被 memo 命中。
   **别为提速把 ⑭ 重试搬出 XjsAiParseClausePositive 尾部** —— 那是位置语义 (各档中段
   return false 必须跳过重试, 排他红字闸靠它不被翻案, 2026-10-30 矩阵 2 条回归实锤)。 */

/* 一句话最多拆几段/几颗: 超过 = 整句失败, 不静默截断 (与扩展名档 512 上限同一条口径) */
#define XJS_AI_MAX_CLAUSE 16
#define XJS_AI_MAX_COND   24
/* 正向梯子 (取反/分组桥/名称拆分都住在它里): 仅骨架内递归使用, 定义在链路末尾 */
static bool XjsAiParseClausePositive(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
/* 裸名词 + 尾类型词 (`报告文件夹`): 定义在链路末尾 (归一化重试之前), 声明提前给链路用 */
static bool XjsAiTryNounTypeTail(const std::wstring& raw, std::vector<XjsNlAiCond>* out);
/* 分类档 (定义在文件末尾的入口之前): 链路里各层递归都要认 `分类是X`, 所以先声明 */
static bool XjsAiTryTypeClause(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
/* 这一子句的时间说法是不是落在未来 (定义在失败说明一节): 链路入口的"未来闸"在定义之前要用 */
static bool XjsAiTimePendingClause(const std::wstring& s);


/* ==================== 子句切分 ==================== */
/* 导出 (xjs_nl.h): 宿主"一句话收藏"替换闸与这里共用一份分隔符表, 不许抄第二张 */
bool XjsAiHardSep(wchar_t c) {
    return c == L',' || c == L'，' || c == L';' || c == L'；' || c == L'。' ||
           c == L'!' || c == L'！' || c == L'?' || c == L'？' || c == L'\n' || c == L'\r';
}
/* 连接词 (长词在前)。只收**并列条件**的连接, 不收 和/与/及/或 —— 那几个在值里是"多项任一"
   (`图片 或 pdf` / `C盘和D盘`), 切开就把一个值拆坏了 */
static const wchar_t* const XJS_AI_JOIN[] = {
    L"并且", L"而且", L"还有", L"同时", L"以及", L"另外", L"然后", L"接着", L"再者", L"且", NULL
};
/* `后缀为jpg,png` 里的逗号是**列举**不是条件分隔: 切开就成两颗 EXT 条件, 而链上只有 AND
   → `Ext='jpg' AND Ext='png'` = 恒空, 且没有任何提示 (2026-10-23 实测)。
   判据: 左段带 `后缀/扩展名/格式/类型` 这类标签词, 右段整段是纯格式词 (`pdf`/`png`)。
   `扩展名是pdf,大小大于1M` 的右段不是纯格式词 → 照旧切开。 */
static bool XjsAiExtEnumPair(const std::wstring& left, const std::wstring& right) {
    if (left.empty() || right.empty()) return false;
    static const wchar_t* const TAG[] = { L"后缀", L"扩展名", L"格式", L"类型", NULL };
    bool hasTag = false;
    /* 标签必须是**左段自己的开头**才算标签。用 find 全串扫会把"要搜的那几个字"当标签:
       `文件名包含格式,图片` 的左段里那个 `格式` 正是用户要匹配的文字, 于是逗号被折成顿号、
       `图片` 的 EXT 条件被并进名称段的"任一"语义里 —— 一颗条件静默换了档, 还不红字
       (2026-11-05 审计)。同一条"标签只在值首"的纪律见 XjsNlStripLabel */
    for (const wchar_t* const* p = TAG; *p; p++) {
        const size_t n = wcslen(*p);
        if (left.size() >= n && _wcsnicmp(left.c_str(), *p, n) == 0) { hasTag = true; break; }
    }
    if (!hasTag) return false;
    /* 右段带 `的<格式词/类型词>` 口语尾巴 (`后缀为jpg,png的图`): 剥掉尾巴再判 ——
       不剥就切成两个子句, 两颗 EXT AND = 恒空 (2026-10-24 实测三颗 EXT: jpg/png/图) */
    std::wstring r = right;
    const size_t de = r.rfind(L'的');
    if (de != std::wstring::npos && de > 0 && de + 1 < r.size()) {
        const std::wstring tail = XjsNlTrim(r.substr(de + 1));
        int td = -1;
        if (!tail.empty() && (!XjsNlExtSql("Ext", tail).empty() || XjsNlTypeExpr(tail, &td)))
            r = XjsNlTrim(r.substr(0, de));
    }
    if (r.empty()) return false;
    int d = -1;
    if (XjsNlTypeExpr(r, &d)) return false;      /* `文件夹/目录` 是类型词, 不是格式列举 */
    const std::string es = XjsNlExtSql("Ext", r);
    return !es.empty() && !XjsAiExtNoop(r, es);
}
/* 句中**没有逗号**就直接点名第二段 (`主文件名包含报告扩展名是txt`): 扩展名/后缀标签
   后面紧跟系词或包含词时, 它就是新子句的开头 (2026-12-03 语料: 此前整段被当成主名取值
   `报告扩展名是txt`)。左边以标签/助词收尾 (`文件名的扩展名是…` 归一后已不长这样) 不切。 */
static bool XjsAiSegStartAt(const std::wstring& s, size_t i) {
    static const wchar_t* const T[] = {
        L"扩展名是", L"扩展名为", L"扩展名等于", L"扩展名包含", L"扩展名不是",
        L"后缀名是", L"后缀名包含", L"后缀是", L"后缀为", L"后缀等于", L"后缀包含", L"后缀不是",
        NULL };
    for (const wchar_t* const* p = T; *p; p++) {
        const size_t n = wcslen(*p);
        if (i + n <= s.size() && s.compare(i, n, *p) == 0) return true;
    }
    return false;
}
/* `主文件名和扩展名都包含报告` = 两段各含报告 (2026-12-03): 把同一个取值复制成
   两条子句, 后面照常走分句/段主语。"都/均" 只在连接词后出现才算合取, 值截到句读/
   下一个连接词为止。关系词收 包含/是/为/否定/以 五族 —— `都是数字`/`都不含数字`/
   `都以数字开头` 拆开才能各挂到主名与扩展名两段; `都是报告` 的扩展名等值虽多为恒空,
   但也是用户明写的语义, 不再退化成一颗字面量。 */
static void XjsAiExpandBothParts(std::wstring& s) {
    static const wchar_t* const HEAD[] = {
        L"主文件名和扩展名", L"主文件名与扩展名", L"主文件名、扩展名",
        L"扩展名和主文件名", L"扩展名与主文件名", L"扩展名、主文件名",
        L"文件名和扩展名", L"文件名与扩展名", L"文件名、扩展名",
        L"扩展名和文件名", L"扩展名与文件名", L"扩展名、文件名", NULL };
    static const wchar_t* const REL[] = {
        L"都包含", L"都含有", L"都含", L"都不包含", L"都不含有", L"都不含", L"都没有", L"都不带", L"都不是", L"都不为",
        L"均包含", L"均含有", L"均含", L"均不包含", L"均不含有", L"均不含", L"均没有", L"均不带", L"均不是", L"均不为",
        L"都是", L"都为", L"均是", L"均为", L"都以", L"均以", NULL };
    for (const wchar_t* const* h = HEAD; *h; h++) {
        const std::wstring head = *h;
        const size_t pos = s.find(head);
        if (pos == std::wstring::npos) continue;
        size_t at = pos + head.size();
        std::wstring rel;
        for (const wchar_t* const* r = REL; *r; r++) {
            const size_t n = wcslen(*r);
            if (s.compare(at, n, *r) == 0) { rel = *r; at += n; break; }
        }
        if (rel.empty()) continue;
        while (at < s.size() && (s[at] == L' ' || s[at] == L'　')) at++;
        size_t end = at;
        while (end < s.size()) {
            const wchar_t c = s[end];
            if (c == L'，' || c == L',' || c == L'、' || c == L';' || c == L'；' || c == L'。') break;
            if (s.compare(end, 2, L"并且") == 0 || s.compare(end, 2, L"同时") == 0) break;
            end++;
        }
        const std::wstring val = XjsNlTrim(s.substr(at, end - at));
        if (val.empty()) continue;
        /* `都包含` 的 `都` 是合取副词, 复制出去时只留动词 (`都包含报告` 会被当成字面量) */
        const std::wstring verb = rel.substr(1);   /* 剥 `都/均` */
        const bool stemFirst = head.compare(0, 4, L"主文件名") == 0;
        const std::wstring stemName = head.find(L"主文件名") != std::wstring::npos ? L"主文件名" : L"文件名";
        /* `都不是空的` 的扩展名侧 = "有扩展名" (没有点才是空)。复制成
           `扩展名不是空的` 会先被段主语摘掉 `扩展名`, 只剩 `不是空` 落成
           "名字非空" (主名/全名恒真) —— 扩展名侧的限定整个丢掉 (2026-12-03 残余实测)。
           换成 XjsAiTextFeatures 的 HASExt 整 phrase (`有扩展名`), 摘不摘标签都认。 */
        const bool emptyVal = (val == L"空" || val == L"空的" || val == L"为空");
        const bool negVal = (verb == L"不是" || verb == L"不为");
        std::wstring stemPart = stemName + verb + val;
        std::wstring extPart = L"扩展名" + verb + val;
        if (emptyVal && negVal) extPart = L"有扩展名";
        const std::wstring two = stemFirst
            ? stemPart + L"，" + extPart
            : extPart + L"，" + stemPart;
        s.replace(pos, end - pos, two);
        return;                                  /* 一句只展开一处, 其余交给分句 */
    }
}
/* 两段并列说法的共用头表：`主文件名/文件名/名字 + 或 + 扩展名/后缀(名)` 及反序。
   包含族折成一颗“完整文件名包含”，等值族编成完整文件名并集正则；两张都从这里取，
   避免同一串头表抄两份后漏改。 */
static const wchar_t* const XJS_AI_EITHER_HEADS[] = {
    L"主文件名或扩展名", L"主文件名或者扩展名", L"主文件名或后缀名", L"主文件名或者后缀名",
    L"主文件名或后缀", L"主文件名或者后缀",
    L"文件名或扩展名", L"文件名或者扩展名", L"文件名或后缀名", L"文件名或者后缀名",
    L"文件名或后缀", L"文件名或者后缀",
    L"名字或扩展名", L"名字或者扩展名", L"名字或后缀名", L"名字或者后缀名",
    L"扩展名或主文件名", L"扩展名或者主文件名", L"后缀名或主文件名", L"后缀名或者主文件名",
    L"后缀或主文件名", L"后缀或者主文件名",
    L"扩展名或文件名", L"扩展名或者文件名", L"后缀名或文件名", L"后缀名或者文件名",
    L"后缀或文件名", L"后缀或者文件名", NULL
};
/* `主文件名或扩展名包含报告` = 主名含报告 **或** 扩展名含报告。扩展名是完整文件名的一部分,
   两支的并集恰好等于"完整文件名含报告", 所以折成一颗全名包含条件 (target 走 AUTO=完整名),
   不需要引擎支持跨条件 OR。只收 **包含** 族; 等值并集交给下面的
   XjsAiTryEitherEquality 编成完整文件名并集正则。 */
static void XjsAiFoldEitherContains(std::wstring& s) {
    static const wchar_t* const REL[] = { L"都包含", L"都含有", L"均包含", L"均含有",
                                          L"包含", L"含有", L"含", NULL };
    for (const wchar_t* const* h = XJS_AI_EITHER_HEADS; *h; h++) {
        const std::wstring head = *h;
        const size_t pos = s.find(head);
        if (pos == std::wstring::npos) continue;
        size_t at = pos + head.size();
        std::wstring rel;
        for (const wchar_t* const* r = REL; *r; r++) {
            const size_t n = wcslen(*r);
            if (s.compare(at, n, *r) == 0) { rel = *r; at += n; break; }
        }
        if (rel.empty()) continue;
        while (at < s.size() && (s[at] == L' ' || s[at] == L'　')) at++;
        size_t end = at;
        while (end < s.size()) {
            const wchar_t c = s[end];
            if (c == L'，' || c == L',' || c == L'、' || c == L';' || c == L'；' || c == L'。') break;
            if (s.compare(end, 2, L"并且") == 0 || s.compare(end, 2, L"同时") == 0) break;
            end++;
        }
        const std::wstring val = XjsNlTrim(s.substr(at, end - at));
        if (val.empty()) continue;
        /* `都包含` 的 `都` 是合取副词, 折成单颗时只留动词 */
        const std::wstring verb = rel.compare(0, 1, L"都") == 0 || rel.compare(0, 1, L"均") == 0
                                      ? rel.substr(1) : rel;
        s.replace(pos, end - pos, L"文件名" + verb + val);
        return;
    }
}
/* 两段等值 OR：`主文件名或扩展名是txt` / `文件名或扩展名是txt` 及反序。
   单颗完整文件名并集正则：主名侧 `V` 或 `V.任意扩展名`，全名侧 `V`，扩展名侧
   `任意主名.V`；整体锚定。只收整句、值不带 `的` 的窄形；带类型尾巴/混合关系
   （包含 + 等值）仍交回红字，不在这一层猜。 */
static bool XjsAiTryEitherEquality(const std::wstring& raw, std::vector<XjsNlAiCond>* out) {
    if (!out) return false;
    const std::wstring s = XjsNlTrim(raw);
    for (const wchar_t* const* h = XJS_AI_EITHER_HEADS; *h; h++) {
        const std::wstring head = *h;
        const size_t hn = head.size();
        if (s.size() <= hn || s.compare(0, hn, head) != 0) continue;
        size_t at = hn;
        while (at < s.size() && (s[at] == L' ' || s[at] == L'　')) at++;
        static const wchar_t* const REL[] = { L"等于", L"名为", L"叫做", L"是", L"为", L"叫", NULL };
        size_t rn = 0;
        for (const wchar_t* const* r = REL; *r; r++) {
            const size_t n = wcslen(*r);
            if (s.compare(at, n, *r) == 0) { rn = n; break; }
        }
        if (!rn) continue;
        at += rn;
        while (at < s.size() && (s[at] == L' ' || s[at] == L'　')) at++;
        const std::wstring value = XjsNlTrim(s.substr(at));
        if (value.empty() || value.size() > 40) return false;
        /* 值里带 `的` = 类型尾巴/所属助词，当前窄形不剥；交回红字，不生成错正则。 */
        if (value.find(L'的') != std::wstring::npos) return false;
        if (value.find_first_of(L"，,、;；。") != std::wstring::npos) return false;
        /* 只收已知扩展名值：`主文件名是报告` 的单颗语义仍是“主名含报告”，
           并集若按严格等值只回 1 条，和单颗 126 条打架；非扩展名值先红字，
           等单颗“是”的包含语义统一后再放开。 */
        if (!XjsNlExtKnownFormat(value)) return false;
        const bool stemFirst = head.find(L"主文件名") != std::wstring::npos;
        std::wstring re;
        if (!XjsAiRegexGen::EitherEquality(value, stemFirst, &re)) return false;
        XjsNlAiCond c;
        c.dim = XQD_NAME;
        c.value = re;
        c.pin = XMODE_REGEX;
        c.target = XJT_FULLNAME;
        XjsAiPush(out, c);
        return true;
    }
    return false;
}
static void XjsAiClauses(const std::wstring& text, std::vector<std::wstring>* out) {    out->clear();
    std::wstring cur;
    bool qIn = false;                /* 当前是否在成对引号内 (见主循环引号态) */
    wchar_t qClose = 0;
    auto flush = [&]() {
        std::wstring t = XjsNlTrim(cur);
        /* 子句开头的弱连接词 (`没有视频的文件夹,也没有文档的文件夹`): 逗号切开的第二段常带
           `也/又/并`。只在**子句开头**剥, 不当中缀切 —— `视频还是图片` 里的 `还` 不能被碰
           (那是"或"的一半)。`还有/并且/另外…` 已在上面的连接词表里, 句首会被直接跳过。
           `并有/又有` 要分开看: 后面带外层目录时保留"有" (`并有文档的文件夹` = 有文档的文件夹);
           没有外层目录时整词当连接词剥 (`视频,并有文档` = 视频 + 文档) */
        static const wchar_t* const LEAD2[] = { L"并有", L"又有", NULL };
        bool lead2 = false;
        for (const wchar_t* const* p = LEAD2; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() <= n || _wcsnicmp(t.c_str(), *p, n) != 0) continue;
            const std::wstring rest = XjsNlTrim(t.substr(n));
            size_t ts = 0;
            int dir = 0;
            const bool outer = !rest.empty() && XjsNlTypeTail(rest, &ts, &dir) &&
                               ts > 0 && dir == 1 && rest[ts - 1] == L'的';
            t = outer ? (L"有" + rest) : rest;
            lead2 = true;
            break;
        }
        /* 子句开头的转折词 (`视频,但是文档`): 与逗号同属条件分隔, 剥掉再读;
           值内部的 `但是` 不动 (包含档的 `没有A但是有B` 是 AND 分段语义) */
        static const wchar_t* const BUT[] = { L"但是", L"不过", L"然而", L"可是", L"但", NULL };
        for (; !lead2;) {
            bool cutBut = false;
            for (const wchar_t* const* p = BUT; *p; p++) {
                const size_t n = wcslen(*p);
                if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0) {
                    t = XjsNlTrim(t.substr(n)); cutBut = true; break;
                }
            }
            if (!cutBut) break;
        }
        static const wchar_t* const LEAD[] = { L"也", L"又", L"并", NULL };
        for (; !lead2;) {
            bool cut = false;
            for (const wchar_t* const* p = LEAD; *p; p++) {
                const size_t n = wcslen(*p);
                if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0) {
                    t = XjsNlTrim(t.substr(n)); cut = true; break;
                }
            }
            if (!cut) break;
        }
        /* 子句开头的系词 `是` (`文件名是数字开头的,中间有汉字,是昨天晚上下载的` —— 2026-10-23
           用户实锤: 前两段成, 第三段卡在这个字上, 尾巴=[是昨天晚上下载的])。与 `也/又/并`
           同一层 (只在子句开头), 但 **`是不是/是否/是的` 不许剥** —— 剥了就把反问读成肯定。 */
        for (; !lead2;) {
            if (t.size() <= 1 || t[0] != L'是') break;
            const wchar_t c1 = t[1];
            if (c1 == L'不' || c1 == L'否' || c1 == L'的' || c1 == L'吗' || c1 == L'谁' || c1 == L'哪') break;
            t = XjsNlTrim(t.substr(1));
        }
        /* 子句开头的冒号 (`找一下：昨天下载的` —— 祈使词后的冒号只是说话方式, 2026-10-24 实测
           缺它整句红字、尾巴=[下：昨天下载的])。标签后的冒号 (`文件名:报告`) 不在这里剥 ——
           那是标签的一部分, 由名称/内容档的"标签后剥冒号"处理; 子句**开头**的冒号前面没有标签 */
        while (t.size() > 1 && (t[0] == L'：' || t[0] == L':')) t = XjsNlTrim(t.substr(1));
        /* 句末英文句点 = 收句标点。`.` 不能进硬分隔符表 (会拆坏 2026.10.20 / a.txt),
           只剥**结尾**的连续点: `5个视频以上的文件夹.` 与不带点同解 (2026-10-20 用户实锤) */
        while (!t.empty() && t.back() == L'.') t = XjsNlTrim(t.substr(0, t.size() - 1));
        if (!t.empty()) out->push_back(t);
        cur.clear();
    };
    for (size_t i = 0; i < text.size();) {
        /* 引号态: 成对引号里的句读不是条件分隔 (`文件名包含"报告,总结"` 切开就红),
           整段留给值层当字面量。开引号即入态、遇同对闭引号出态 —— 直引号自成对,
           弯引号/书名号配对收 */
        static const struct { wchar_t open, close; } QP[] = {
            { L'"', L'"' }, { L'\'', L'\'' }, { L'“', L'”' }, { L'‘', L'’' }, { L'《', L'》' },
        };
        if (qIn) {
            cur += text[i];
            if (text[i] == qClose) qIn = false;
            i++;
            continue;
        }
        bool qOpened = false;
        for (const auto& q : QP) {
            if (text[i] == q.open) { qIn = true; qClose = q.close; qOpened = true; break; }
        }
        if (qOpened) { cur += text[i++]; continue; }
        /* 无逗号的第二段 (`主文件名包含报告扩展名是txt`): 左边不是标签/助词收尾才切;
           切完 i 不前进 = 下一轮从 `扩展名…` 原样开始读 */
        if (!XjsNlTrim(cur).empty() && XjsAiSegStartAt(text, i)) {
            const wchar_t last = XjsNlTrim(cur).back();
            static const wchar_t* const NO = L"的件名字称式类型";
            if (!wcschr(NO, last)) {
                /* 枚举合并留下的尾顿号 (`主文件名包含报告、扩展名是txt` 被 ExtEnumPair
                   当成一条) 不能带进前半句 */
                std::wstring c = XjsNlTrim(cur);
                while (!c.empty() && (c.back() == L'、' || c.back() == L'，' || c.back() == L','))
                    c.pop_back();
                cur = c;
                flush();
                continue;
            }
        }
        if (XjsAiHardSep(text[i])) {
            /* `!=` / `！=` 是**比较算子**不是句读: `评分!=8` 曾被切成 `评分` + `=8` 两颗,
               前半截没有值、后半截没标签, 整句红字 (2026-11-04 一亿行普查 `评分` 851 行)。
               硬分隔符表本身不改 (它还被宿主"一句话收藏"替换闸共用, 单字符 API 看不到下一个字),
               在这一层按"后面跟等号"豁免 */
            if ((text[i] == L'!' || text[i] == L'！') && i + 1 < text.size() &&
                (text[i + 1] == L'=' || text[i + 1] == L'＝')) { cur += text[i++]; continue; }
            /* 千分位逗号 (`1,000M`): 两侧都是数字时它是数字的一部分, 不是条件分隔 */
            if ((text[i] == L',' || text[i] == L'，') && i > 0 && i + 1 < text.size() &&
                iswdigit(text[i - 1]) && iswdigit(text[i + 1])) { cur += text[i++]; continue; }
            /* 扩展名列举 (`后缀为jpg,png` / `后缀为jpg;png`): 逗号/分号当顿号用, 不切子句
               (见 XjsAiExtEnumPair; 分号与逗号同一句话的两种写法, 2026-10-23 语料) */
            if (text[i] == L',' || text[i] == L'，' || text[i] == L';' || text[i] == L'；') {
                size_t k = i + 1;
                while (k < text.size() && !XjsAiHardSep(text[k])) k++;
                if (XjsAiExtEnumPair(XjsNlTrim(cur), XjsNlTrim(text.substr(i + 1, k - i - 1)))) {
                    cur += L'、';
                    i++;
                    continue;
                }
            }
            flush(); i++; continue;
        }
        const wchar_t* hit = NULL;
        size_t hn = 0;
        for (const wchar_t* const* p = XJS_AI_JOIN; *p; p++) {
            const size_t n = wcslen(*p);
            if (text.compare(i, n, *p) == 0) { hit = *p; hn = n; break; }
        }
        if (hit) {
            /* `文件数大于0且子目录数等于0的文件夹`：`且` 两侧都点名了目录计数列时不是两颗
               独立条件，而是同一颗文件夹谓词的 AND 复合，必须留给 XjsAiTryIntDim 一次读完。
               普通 `文件名包含报告且大于1M` 仍按连接词切开，不在这里吞并。 */
            if (_wcsicmp(hit, L"且") == 0) {
                const std::wstring left = XjsNlTrim(cur);
                const std::wstring rightAll = text.substr(i + hn);
                const size_t de = rightAll.find(L'的');
                if (!left.empty() && de != std::wstring::npos) {
                    const std::wstring right = XjsNlTrim(rightAll.substr(0, de));
                    if (!XjsNlDocCountSql(left).empty() && !XjsNlDocCountSql(right).empty()) {
                        cur += text.substr(i, hn);
                        i += hn;
                        continue;
                    }
                }
            }
            /* `还有` 后面若是 `…的文件夹/目录`, 且前半段本身是个"有…"条件
               (`有文件还有目录的文件夹`), 保留"有"的语义把两样并成一句;
               前半段是格式词时 (`视频还有文档的文件夹`) 仍是两颗条件, 不许吞成"有视频有文档" */
            if (_wcsicmp(hit, L"还有") == 0 || _wcsicmp(hit, L"以及") == 0) {
                const std::wstring curTrim = XjsNlTrim(cur);
                size_t cts = 0;
                int ctd = -1;
                const bool curType = !curTrim.empty() && XjsNlTypeExpr(curTrim, &ctd);
                const bool curHas = curType ||
                    (!curTrim.empty() &&
                     (curTrim[0] == L'有' || curTrim.compare(0, 2, L"包含") == 0 ||
                      curTrim.compare(0, 2, L"含有") == 0) &&
                     XjsNlTypeTail(curTrim, &cts, &ctd) && cts > 0);
                const std::wstring rest = text.substr(i + hn);
                size_t ts = 0;
                int dir = 0;
                if (curHas && XjsNlTypeTail(rest, &ts, &dir) && ts > 0 && dir == 1 && rest[ts - 1] == L'的') {
                    cur += (_wcsicmp(hit, L"以及") == 0) ? L"和" : L"有";
                    i += hn;
                    continue;
                }
            }
            if (!XjsNlTrim(cur).empty()) { flush(); i += hn; continue; }
            /* 句首 `还有` 后面若是 `…的文件夹/目录`, 保留"有"的语义 (`还有文档的文件夹`
               = 有文档的文件夹); 否则按纯连接词跳过 (`视频,还有文档` 的"还有"只是并列) */
            if (_wcsicmp(hit, L"还有") == 0) {
                const std::wstring rest = text.substr(i + hn);
                size_t ts = 0;
                int dir = 0;
                if (XjsNlTypeTail(rest, &ts, &dir) && ts > 0 && dir == 1 && rest[ts - 1] == L'的') {
                    cur += L"有";
                    i += hn;
                    continue;
                }
            }
            i += hn;                      /* 句首连接词: 直接跳过 */
            continue;
        }
        cur += text[i++];
    }
    flush();
}

/* 并列条件里的裸第二边界：`评分大于4并且小于5` / `文件名长度大于10并且小于20` /
   `路径长度大于50并且小于100`。分句器把后半截切成 `小于5`，裸比较默认落大小档
   (`Size < 5`)，把评分/长度条件静默换成体积。这里只在**上一子句以同一维度开头**
   时补回标签；值里本来就有维度的 (`大小小于2M`) 不受影响。 */
static void XjsAiInheritBareBounds(std::vector<std::wstring>* clauses) {
    static const wchar_t* const LABELS[] = {
        L"文件名长度", L"名称长度", L"名字长度", L"路径长度", L"文件大小",
        L"大小", L"评分", L"分数", L"得分", L"星级", NULL
    };
    static const wchar_t* const CMP[] = {
        L"不少于", L"不低于", L"不超过", L"不多于", L"不大于", L"不小于", L"不高于",
        L"至少", L"至多", L"最多", L"最少", L"大于等于", L"小于等于",
        L"大于", L"小于", L"高于", L"低于", L"超过", L"不到", L"等于", L"为", NULL
    };
    auto labelOf = [](const std::wstring& s) -> const wchar_t* {
        for (const wchar_t* const* p = LABELS; *p; p++) {
            const size_t n = wcslen(*p);
            if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) return *p;
        }
        return NULL;
    };
    auto bareBound = [](const std::wstring& s) -> bool {
        for (const wchar_t* const* p = CMP; *p; p++) {
            const size_t n = wcslen(*p);
            if (s.size() <= n || _wcsnicmp(s.c_str(), *p, n) != 0) continue;
            for (size_t i = n; i < s.size(); i++) {
                if (iswdigit(s[i]) || XjsNlIsCnNum(s[i])) return true;
            }
            return false;
        }
        return false;
    };
    if (!clauses || clauses->size() < 2) return;
    for (size_t i = 1; i < clauses->size(); i++) {
        const std::wstring cur = XjsNlTrim((*clauses)[i]);
        if (!bareBound(cur)) continue;
        const std::wstring prev = XjsNlTrim((*clauses)[i - 1]);
        const wchar_t* lab = labelOf(prev);
        if (!lab) continue;
        if (_wcsicmp(lab, L"评分") == 0 || _wcsicmp(lab, L"分数") == 0 ||
            _wcsicmp(lab, L"得分") == 0 || _wcsicmp(lab, L"星级") == 0) {
            /* 评分的多边界在同一档里本来就认 (`评分大于4小于5`)；并成一句，
               免得宿主看到两颗 SCORE 条件。 */
            (*clauses)[i - 1] = prev + cur;
            (*clauses)[i].clear();
            continue;
        }
        (*clauses)[i] = std::wstring(lab) + cur;
    }
}

/* ==================== 切点词边界 ==================== */
/* 三个尾段切分器 (③ 两段尺寸 / ⑪ 尾段大小 / ⑫ 尾段扩展名) 共用一条纪律: 切点不许落在
   **连续 ASCII 字母数字串中间**。2026-10-20 用户实锤 `只要视频但是排除mp4` 被 ⑦ 在
   `mp|4` 之间切开: 扩展名档收到 `只要视频但是排除mp` (mp 按裸扩展名收下), 大小档收到
   `4` (裸数字 = 字节) → 两颗错条件, 且各自都"解析成功"不报红字, 用户无从发现。
   CJK 与 ASCII 之间、ASCII 与标点/空白之间都是天然边界 (视频|大于10M · 10M|的视频 ·
   mp4|视频 都照切); 只有 字母|数字 这类同一串内部不切 —— 那正是扩展名/带单位尺寸自身。 */
/* 疑问词残渣 (`图片都在哪些目录` 的 哪些 / `有多少种格式` 的 多少 / `文件夹里有什么视频`
   的 什么): 语句在**问问题**, 不是在说一个名字/子项 —— 这些字落进裸字面量兜底 =
   恒空假条件。只挡裸兜底的出口, 带标签的检索 (`名字包含多少` / `文件名叫哪个`) 不经此处
   (2026-10-15 记族、2026-11-03 审计扩成整族) */
bool XjsAiQuestionResidue(const std::wstring& s) {
    static const wchar_t* const Q[] = { L"多少", L"几个", L"几种", L"几多", L"哪些", L"哪个", L"哪类",
                                        L"什么样", L"怎么", L"怎样", L"哪里", L"哪儿", L"啥地方", L"啥样", NULL };
    for (const wchar_t* const* q = Q; *q; q++)
        if (s.find(*q) != std::wstring::npos) return true;
    return false;
}
/* 排序说法标记词 —— 唯一一份 (XjsAiApplySeg 的"整段等于"判据与字面量出口的"结尾挂着"判据共用,
   不在两处抄两份)。`名字短的排前面` 曾落 NAME[短的排前面]、`偏大的搁垫底` 曾落 NAME[搁垫底]
   = 恒空假字面量 (2026-11-03 十万句精度侧) —— 那是排序档没接成的残段, 不是用户要搜的字。
   **tail 这一列是"能不能当结尾拦"**：方向短语 (`排前面`/`在前头`/`垫底`) 不可能是一个文件名的
   尾巴，可以拦；裸 `排`/`统计`/`优先`/`排序` 这类**也是常见名词的一部分** (`值班安排`、
   `数据统计`、`优先级`) —— 只按"整段等于"拦，当结尾拦会把 A 档改成 145 句回归 (本轮 A/B 实锤)。 */
static const struct { const wchar_t* w; bool tail; } XJS_AI_SORT_MARK[] = {
    { L"排序", false }, { L"排列", false }, { L"顺序", false }, { L"优先", false }, { L"排", false },
    { L"倒序", false }, { L"正序", false }, { L"升序", false }, { L"降序", false },
    { L"排前面", true }, { L"排后面", true }, { L"排前头", true }, { L"排后头", true },
    { L"排第一个", true }, { L"排第一", true }, { L"放前面", true }, { L"放后面", true },
    { L"搁前面", true }, { L"搁后面", true }, { L"搁垫底", true }, { L"搁前头", true },
    { L"搁后头", true }, { L"垫底", true }, { L"沉底", true }, { L"置顶", true },
    { L"在前头", true }, { L"在前面", true }, { L"在后面", true }, { L"在后头", true },
    { L"归拢", true }, { L"归堆", true }, { L"由高到低", true }, { L"由低到高", true },
    { L"从低到高", true }, { L"从高到低", true }, { L"倒着排", true }, { L"倒过来排", true },
    /* ⑭ 方位归一 (`前面`→`开头`) **之后**的形状 (第十七轮踩过的坑: 拦在原语上, 归一改写抢先
       就把拦截绕过去了) —— `大的在前头就行` 归一后是 `在开头`, `名字短的排前面` 是 `排开头` */
    { L"在开头", true }, { L"排开头", true }, { L"搁开头", true }, { L"放开头", true },
    { L"到开头", true }, { NULL, false }
};
bool XjsAiEndsSortMark(const std::wstring& v) {
    for (const auto* p = XJS_AI_SORT_MARK; p->w; p++) {
        if (!p->tail) continue;
        const size_t n = wcslen(p->w);
        if (v.size() >= n && _wcsicmp(v.c_str() + v.size() - n, p->w) == 0) return true;
    }
    return false;
}
static bool XjsAiIsSortMark(const std::wstring& v) {
    for (const auto* p = XJS_AI_SORT_MARK; p->w; p++)
        if (v == p->w) return true;
    return false;
}
static bool XjsAiAsciiAlnum(wchar_t c) {    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9');
}
bool XjsAiMidAsciiWord(const std::wstring& s, size_t i) {
    if (i == 0 || i >= s.size()) return false;
    if (XjsAiAsciiAlnum(s[i - 1]) && XjsAiAsciiAlnum(s[i])) return true;
    /* 点号也是文件名内部的连接符: `7z.001` 的 `7z.` / `001` 曾被切成
       扩展名 + 裸数字(当字节数) 两颗错条件 (2026-10-20 审计)。点在两个 ASCII
       片段中间 = 同一个名字, 不切; 词首的点 (`.ez` 这种显式扩展名) 不受影响 */
    if (s[i - 1] == L'.' && XjsAiAsciiAlnum(s[i]) && i >= 2 && XjsAiAsciiAlnum(s[i - 2])) return true;
    return false;
}
/* 句尾挂着连接词 = 半句话 (`文件夹或` / `视频、`): 不是任何一档的合法取值。
   不挡裸 `+`: `C++` 的结尾也是加号。 */
static bool XjsAiEndsJoin(const std::wstring& s) {
    /* 盘根/UNC 的收尾斜杠是路径本身 (`C:/` `\\server\share\`), 不是挂着的连接词 */
    if (!s.empty() && (s.back() == L'/' || s.back() == L'\\')) {
        if (s.find(L":\\") != std::wstring::npos || s.find(L":/") != std::wstring::npos ||
            (s.size() > 1 && s[0] == L'\\' && s[1] == L'\\')) return false;
    }
    static const wchar_t* const END[] = {
        L"或者", L"或是", L"还是", L"以及", L"或", L"和", L"与", L"及", L"跟",
        L"、", L"，", L",", L"|", L"／", L"/", NULL
    };
    for (const wchar_t* const* p = END; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() >= n && _wcsicmp(s.c_str() + s.size() - n, *p) == 0) return true;
    }
    return false;
}

/* ==================== 归一化重试 (原样读不懂时才启用) ==================== */
/* 用户实锤的一族句子全卡在同一处: `找一个文件` / `找一个文件夹` / `找一首歌曲` ——
   祈使动词 (找) + 量词 (一个/一首) + 类型/分类词, 而一句话子句层是全模块唯一不过
   XjsNlScopeStrip/XjsNlStripLeadPhrase 的入口 (其余入口都过; `找一下歌曲` 能过纯属
   扩展名档内部自己调了 StripLeadPhrase 的巧合), 量词又不在任何词表里。
   修法 = **原样解析优先, 失败才归一化重试** (步骤⑭): 剥句首客套/祈使 + 有条件量词后
   再走同一套链路。放在最后 = 原样能解析的句子 (含动词型祈使 `看过的视频`) 零变化,
   只有整句读不懂时才换"剥了客套量词"的解读。 */
/* 量词只在"剥完剩一个能独立成立的条件头"时才剥: `一个文件`→`文件` 成立;
   `一点`(一点钟) `这个月` `一分`(1分) 后面跟的不是计物件量词 (XjsNlQuantHead 根本不
   匹配), 即便匹配上, 剥空或剥掉合法取值头也不剥 (本闸) */
bool XjsNlAiHeadOk(const std::wstring& t) {
    if (t.empty()) return false;
    /* 日期残渣不是条件 (`2026年2月29日` 里剩下的 `月29日`): 以单位字打头且紧跟数字的短串
       不许当计数主体 —— 否则非法日期会被读成"里面有 2 个月29日" (2026-10-21 穷举) */
    if ((t[0] == L'月' || t[0] == L'日' || t[0] == L'号' || t[0] == L'年' || t[0] == L'季' || t[0] == L'周') &&
        t.size() >= 2 && t[1] >= L'0' && t[1] <= L'9') return false;
    int d = 0;
    if (XjsNlTypeExpr(t, &d)) return true;                     /* 文件/文件夹/所有文件… */
    if (!XjsNlExtSql("Ext", t).empty()) return true;           /* 歌曲/视频/pdf… */
    if (!XjsNlSizeSql("Size", t).empty()) return true;         /* 大文件/大于100M… */
    if (!XjsNlScoreSql("Score", t).empty()) return true;       /* 5分/高分… */
    if (!XjsNlTimeSql("ModTime", t).empty()) return true;      /* 昨天/最近3天/一点… */
    return false;
}
/* 问列举的口语壳 (`电脑上有哪些视频` `有什么图片` `都有啥` `都在哪里`)：说的是"把这些列出来"。
   **只在剥完剩下一个成立的条件头 (或什么都不剩) 时才摘** —— `U盘里有哪些说明书` 的 `说明书`
   不是条件头，摘掉就把"里面有说明书"那种包含读法砍成没头没尾的裸名词 (红字)；不摘则包含档 +
   标记词后的疑问代词剥离 (`哪些`/`什么`) 那条路走得通 (2026-10-30 A/B 实锤：LEAD 表里无条件摘
   让 21 条语料从有结果变红字)。挂在链路入口 (与句尾疑问尾同一层)，各档不用各自防。 */
static void XjsAiStripAskLister(std::wstring* s) {
    static const wchar_t* const ASK[] = {
        L"都有哪些", L"都有什么", L"都有啥", L"有哪些", L"有什么", L"有啥",
        L"是哪些", L"是什么", NULL
    };
    for (;;) {
        *s = XjsNlTrim(*s);
        const wchar_t* hit = NULL;
        for (const wchar_t* const* p = ASK; *p; p++) {
            const size_t n = wcslen(*p);
            if (s->size() <= n || _wcsnicmp(s->c_str(), *p, n) != 0) continue;
            if (!hit || n > wcslen(hit)) hit = *p;              /* 取最长命中 */
        }
        if (!hit) return;
        const std::wstring rest = XjsNlTrim(s->substr(wcslen(hit)));
        if (!rest.empty() && !XjsNlAiHeadOk(rest)) return;        /* 剩下的不是条件头 = 这句归包含档 */
        *s = rest;
        if (s->empty()) return;
    }
}
/* 来源壳 (2026-10-31 百万句语料): `微信收到的图片` / `群里国庆前一天访问的源码` /
   `同事发来的合同` —— 来源不是索引里的一维 (微信/群里没有对应文件夹), 与"我老婆"同族:
   只说"东西从哪来", 不参与取值。**U盘/移动硬盘/共享文件夹 不进这张表** —— 它们是真实
   位置, 路径档认领 (XjsNlDiskRoots / 系统文件夹), 收进来就把真路径剥没了。
   剥除闸 = 剥完剩下的必须以 时间动词/方位壳/时间值(含节气与数字日期) 开头 ——
   `微信红包` 剩 `红包` 不是这些, 不剥 (名字字面量照旧)。 */
static const wchar_t* const XJS_AI_SRC_SHELL[] = {
    L"网盘同步目录里", L"聊天记录里", L"微信里", L"群里", L"群聊里", L"邮箱里", L"邮件里",
    L"同事那儿", L"领导那儿", L"客户那儿", L"师傅那儿", L"同学那儿", L"朋友那儿",
    L"旧电脑上", L"别的电脑上", L"隔壁电脑上", L"新电脑上", L"服务器上", L"扫描仪上",
    L"打印机上", L"相机里", L"手机里", L"网盘里", L"微信", L"QQ里", L"邮箱", L"网上",
    L"网络里", L"同事", L"领导", L"客户", L"同学", L"朋友", L"师傅", NULL
};
static bool XjsAiSrcTimeHead(const std::wstring& s) {
    static const wchar_t* const T[] = {
        L"最近", L"近", L"今天", L"今天早上", L"昨天", L"前天", L"大前天", L"明天", L"后天",
        L"上周", L"本周", L"这周", L"上个月", L"这个月", L"本月", L"去年", L"今年", L"前年",
        L"上礼拜", L"这礼拜", L"星期", L"礼拜", L"周日", L"周一", L"周二", L"周三", L"周四",
        L"周五", L"周六", L"周末", L"早上", L"清晨", L"大清早", L"中午", L"下午", L"傍晚",
        L"晚上", L"半夜", L"凌晨", L"上半年", L"下半年", L"月初", L"月底", L"年初", L"年底",
        L"春节", L"元旦", L"国庆", L"五一", L"清明", L"端午", L"中秋", L"双十一", L"跨年夜",
        /* 二十四节气 (`隔壁电脑上大暑搞的配置文件` 的 rest 以节气开头) */
        L"立春", L"雨水", L"惊蛰", L"春分", L"清明", L"谷雨", L"立夏", L"小满", L"芒种",
        L"夏至", L"小暑", L"大暑", L"立秋", L"处暑", L"白露", L"秋分", L"寒露", L"霜降",
        L"立冬", L"小雪", L"大雪", L"冬至", L"小寒", L"大寒",
        NULL };
    for (const wchar_t* const* p = T; *p; p++)
        if (s.compare(0, wcslen(*p), *p) == 0) return true;
    if (!s.empty() && ((s[0] >= L'0' && s[0] <= L'9') || XjsNlIsCnNum(s[0])))
        return true;   /* 数字日期/钟点头 (`相机里6月2号转存的…`) */
    return false;
}
static bool XjsAiSrcRestOk(const std::wstring& rest) {
    static const wchar_t* const SHELL[] = {
        L"里面的", L"里头的", L"里边的", L"里面", L"里头", L"里边", L"里的", L"中的", L"中", NULL };
    for (const wchar_t* const* q = SHELL; *q; q++)
        if (rest.compare(0, wcslen(*q), *q) == 0) return true;
    if (XjsAiSrcTimeHead(rest)) return true;
    size_t best = 0;
    for (const XjsAiTimeVerb* v = XJS_AI_TIME_VERBS; v->w; v++) {
        const size_t n = wcslen(v->w);
        if (n > best && rest.compare(0, n, v->w) == 0) best = n;
    }
    return best > 0;
}
static bool XjsAiStripSrcHead(std::wstring* t) {
    bool any = false;
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = XJS_AI_SRC_SHELL; *p; p++) {
            const size_t n = wcslen(*p);
            if (t->size() <= n || t->compare(0, n, *p) != 0) continue;
            const std::wstring rest = t->substr(n);
            if (!XjsAiSrcRestOk(rest)) continue;
            t->erase(0, n);
            /* 来源壳与动词之间的方位壳一并吃 (`微信里的文件`): 剩的从实词起头 */
            for (;;) {
                static const wchar_t* const SH2[] = {
                    L"里面的", L"里头的", L"里边的", L"里面", L"里头", L"里边", L"里的", NULL };
                bool sh = false;
                for (const wchar_t* const* q = SH2; *q; q++) {
                    const size_t m = wcslen(*q);
                    if (t->size() > m && t->compare(0, m, *q) == 0) { t->erase(0, m); sh = true; break; }
                }
                if (!sh) break;
            }
            any = true;
            cut = true;
            break;
        }
        if (!cut) break;
    }
    return any;
}
/* 裸 `动词的` 头 (`我老婆下载的文档` 剥完主语剩 `下载的文档`): 时间动词打头又没有时间
   锚, 动词是叙述不是条件 —— 剥一层 (V+的), 剩的必须非空。只在归一化重试路径跑。 */
static bool XjsAiStripBareVerbHead(std::wstring* t) {
    bool any = false;
    for (;;) {
        size_t best = 0;
        for (const XjsAiTimeVerb* v = XJS_AI_TIME_VERBS; v->w; v++) {
            const size_t n = wcslen(v->w);
            if (n > best && t->size() > n + 1 && t->compare(0, n, v->w) == 0 && (*t)[n] == L'的')
                best = n;
        }
        if (!best) break;
        t->erase(0, best + 1);
        any = true;
    }
    return any;
}
/* 试验尾修剪: 语气词/句点漏进取值是验真抓到的第一大污染源 (EXT[图画呢]/CONTENT[笔记就好]) */
void XjsAiTrimTrialTail(std::wstring* t) {
    static const wchar_t* const T[] = {
        L"就行", L"就好", L"都行", L"呗", L"哈", L"哦", L"呢", L"啦", L"吧", L"呀",
        L"嘛", L"咯", L"嘞", L"哟", L"啊", L"么", L"吗", L"。", NULL };
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = T; *p; p++) {
            const size_t n = wcslen(*p);
            while (t->size() > n && t->compare(t->size() - n, n, *p) == 0) {
                t->erase(t->size() - n);
                cut = true;
            }
        }
        if (!cut) break;
    }
    while (!t->empty() && t->back() == L'的') t->pop_back();
    *t = XjsNlTrim(*t);
}

/* 子句归一化: 范围限定 + 句首客套/祈使 (与四档解析器同一张表) + 循环剥有条件量词。
   幂等 —— 已归一化的串再走一遍不变, 故递归重试不会无限套娃 */
std::wstring XjsAiNormHead(const std::wstring& s) {
    std::wstring t = XjsNlTrim(XjsNlScopeStrip(XjsNlStripLeadPhrase(s)));
    /* 来源壳与裸动词的头 (百万句语料): 剥完还得剩出条件, 见两函数的闸注释 */
    XjsAiStripSrcHead(&t);
    XjsAiStripBareVerbHead(&t);
    /* `文件夹格式的` 尾壳 (百万句语料): 纯类型词 + 格式的 = 还是那个类型,
       剥掉尾壳让既有 folder 档接手 (闸: 剥完剩的必须是纯类型表达式) */
    {
        static const wchar_t* const SUFF[] = { L"格式的", L"格式", NULL };
        for (const wchar_t* const* p = SUFF; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() > n && t.compare(t.size() - n, n, *p) == 0) {
                std::wstring rest = XjsNlTrim(t.substr(0, t.size() - n));
                int isDir = 0;
                if (!rest.empty() && XjsNlTypeExpr(rest, &isDir)) { t = rest; }
                break;
            }
        }
    }
    /* 复指代词头 (百万句语料, 用户种子: `给我找音频，它的名字是数字开头的`):
       逗号第二子句的 它的/他的/她的/其 站在名字标签前面, 剥掉代词剩下的
       `名字是数字开头的` 由既有名字规则档接手 */
    for (;;) {
        bool cut = false;
        static const wchar_t* const PR[] = { L"它的", L"她的", L"他的", L"其", NULL };
        static const wchar_t* const LB[] = { L"文件名", L"名字", NULL };
        for (const wchar_t* const* p = PR; *p && !cut; p++) {
            const size_t pn = wcslen(*p);
            if (t.compare(0, pn, *p) != 0) continue;
            for (const wchar_t* const* l = LB; *l; l++) {
                const size_t ln = wcslen(*l);
                if (t.compare(pn, ln, *l) == 0) { t.erase(0, pn); cut = true; break; }
            }
        }
        if (!cut) break;
    }
    /* 祈使词后面的冒号 (`找一下：昨天下载的`): 客套剥完它才落在句首 —— 与子句层那道冒号
       剥除同一口径 (标签后的冒号不在这条路上, `文件名:报告` 的冒号前有标签) */
    while (!t.empty() && (t[0] == L'：' || t[0] == L':')) t = XjsNlTrim(t.substr(1));
    for (;;) {
        const std::wstring before = t;
        size_t n = 0;
        if (XjsNlQuantHead(t, &n)) {
            const std::wstring rest = XjsNlTrim(t.substr(n));
            /* `一个月内` / `一个季度前`: 这里的 `一` 是**数量**不是量词, 剥掉就把
               "最近一个月" 静默缩成"本月" (2026-10-21 矩阵实锤 `一个月内` → `月内`) */
            static const wchar_t* const TU[] = {
                L"个月", L"个星期", L"个礼拜", L"个季度", L"个钟头", L"个小时", L"分钟", L"小时",
                L"天", L"周", L"星期", L"礼拜", L"月", L"季", L"年", L"秒", NULL
            };
            bool timeUnit = false;
            for (const wchar_t* const* u = TU; *u; u++)
                if (rest.compare(0, wcslen(*u), *u) == 0) { timeUnit = true; break; }
            if (!timeUnit && XjsNlAiHeadOk(rest)) t = rest;
        }
        /* `所有文件` / `所有昨天修改的` 的全量词: 只表强调, 不改变集合 (与各档的 ScopeStrip 同口径) */
        XjsAiStripScopeHead(&t);
        /* 句首指示代词 (`那个去年建的文件夹` / `这些天改的`): 指代不改变条件, 剥掉后
           剩下的还得真是个条件头 (`那个视频` 剥完就没了 = 不剥, 照旧红字) */
        {
            static const wchar_t* const DEMO[] = {
                L"那些", L"这些", L"那个", L"这个", L"此种", L"这种", L"这类", NULL };
            for (const wchar_t* const* p = DEMO; *p; p++) {
                const size_t dn = wcslen(*p);
                if (t.size() <= dn || t.compare(0, dn, *p) != 0) continue;
                const std::wstring rest = XjsNlTrim(t.substr(dn));
                if (!rest.empty() && XjsNlAiHeadOk(rest)) { t = rest; break; }
            }
        }
        if (t == before) break;
    }
    return t;
}
/* 整句(归一化后)只是一个类型词或格式分类 (`文件` / `文件夹` / `歌曲` / `视频` / `pdf`):
   落扩展名档 —— 纯类型值 (`@扩展名:文件夹` = IsDir=1) 是契约认可的类型条件通道。
   时间档也认裸类型词 (同样出 IsDir), 但胶囊显示成"修改时间:文件"是错档, 不接它的。 */
/* 整串只是一个全量词 (`每一个` / `每个` / `所有`): 扩展名档会把它收成 `WHERE 1=1`,
   它不是格式, 不能当 "…的文件夹" 的前缀 (2026-10-21 审计) */
bool XjsAiPureQuant(const std::wstring& s) {
    size_t n = 0;
    return XjsNlQuantHead(s, &n) && n >= s.size();
}
/* 扩展名档对"没有取值的全量词" (`每一个` / `一个` / `全部`) 会回 `WHERE 1=1` 空条件。
   它不是格式; 只有**纯类型词并集** (`文件|文件夹|目录` = 两类都要) 的无过滤是真语义 */
bool XjsAiExtNoop(const std::wstring& v, const std::string& sql) {
    if (sql.find("1=1") == std::string::npos) return false;
    int d = -1;
    return !XjsNlTypeExpr(v, &d);
}
bool XjsAiTryTypeWord(const std::wstring& s, XjsNlAiCond* out) {
    if (s.empty() || XjsAiPureQuant(s) || XjsNlExtSql("Ext", s).empty() ||
        XjsAiExtNoop(s, XjsNlExtSql("Ext", s))) return false;
    out->dim = XQD_EXT;
    out->value = s;
    out->pin = -1;
    return true;
}

/* ==================== 句中类型词 → `@分类:` 颗 (2026-11-13 用户口径: 类型区分收口分类档) ====================
   句子里的 `文件/文件夹/目录` 是**分类档的话** (`@分类:!文件夹` = 排除文件夹 ≈ 只要文件,
   `@分类:文件夹` = 只要文件夹; 宿主 XjsTypeExprSql 认 `!` 前缀与白名单"文件夹")。@一句话
   拆句不许把它折进别的档: 时间/大小/评分档把它折成 SQL 的 `AND IsDir = N`、扩展名尾段把它
   落成 `@扩展名:文件夹` —— 都是替分类档做主 (单档直连是叶子档既有口径, 拆句路径不跟)。
   XjsAiTypeTailSplit = 找 s **尾上**的类型词表达式 (XjsNlTypeTail, 与时间档同一判据):
   回真时 *head = 剥掉类型尾的余段 (原样喂各档验证, 时间档核本来吃的就是这一截),
   *typeVal = 应产的分类值 (dir=0 → `!文件夹` 要产颗, dir=1 → `文件夹`, dir=-1 两类都要 → 空
   = 不产颗, 与既有"两类都写 = 不加 IsDir"同义)。整串都是类型词 (ts==0) 回假 —— 那是裸类型
   词颗的形状, 调用方各自处理。 */
static bool XjsAiTypeTailSplit(const std::wstring& s, std::wstring* head, std::wstring* typeVal) {
    size_t ts = 0;
    int dir = -1;
    if (!XjsNlTypeTail(s, &ts, &dir) || ts == 0) return false;
    if (head) *head = XjsNlTrim(s.substr(0, ts));
    if (typeVal) *typeVal = (dir == 0) ? std::wstring(L"!文件夹") :
                             (dir == 1) ? std::wstring(L"文件夹") : std::wstring();
    return true;
}
/* 一个**纯类型词** → `@分类:` 颗 (dim=XQD_TYPE)。回假 = 不是类型词 (格式分组词照旧走扩展名档)
   或两类都要 (没有可产的类型条件)。给扩展名尾段/属性尾/裸名词尾那些"把类型词落成 @扩展名:"
   的产出点做统一收口 —— 换算只动 胶囊归属, SQL 语义与今天一字不差。 */
bool XjsAiTypeCondOf(const std::wstring& w, XjsNlAiCond* out) {
    int d = -1;
    if (!XjsNlTypeExpr(w, &d) || d < 0) return false;
    out->dim = XQD_TYPE;
    out->value = (d == 0) ? std::wstring(L"!文件夹") : std::wstring(L"文件夹");
    out->pin = -1;
    return true;
}

/* ==================== "比哪一段文本" (匹配目标) 的说法层 ====================
   2026-10-21 引擎给多重搜索的 通配/正则 阶段加了 `匹配目标`, 用户口径"一句话可以根据自然语言选择参数哦"
   (实锤例 `文件名只能有数字和英文,不考虑扩展名`)。这一层**不产条件**, 只做一件事: 把这些说法从子句里
   摘掉、记下它指哪一段, 剩下的话原样走既有档链路, 产出的条件回头补上这一段。
   四条口径:
   ① **原样优先, 读不懂才摘** (与"归一化重试"同一条纪律): 摘词只发生在原样解析失败的那一支,
      所以 `不要扩展名的文件` 这种"把 不要扩展名 当条件本体"的既有句子零变化。
   ② **只认整词, 不碰裸标签**: 表里没有裸 `扩展名`/`后缀` (那是 `@扩展名:` 档的地盘, `扩展名是pdf`
      必须继续走扩展名档), 也没有 `文件名` (那是条件本体)。
   ③ 说法由**词根拼出来** (`不考虑/不算/去掉/忽略/排除…` × `扩展名/后缀名/后缀/副档名` 双向,
      再挂可选尾巴 `的部分/后/的话…`), 加一种说法只改词表 —— 全模块"词表 + 机制扩一类"同一条做法。
   ④ 一段里出现**两个不同的段** (`不考虑扩展名,按全路径比`) = 说不清比哪一段, 一个字也不摘 = 红字, 不猜。
      说成 路径 时把条件本体从 `@文件名:` 翻到 `@路径:` (值仍是生成的正则, pin 恒 正则) —— 那颗胶囊
      "钉过 匹配目标" 就是模式形 (见 xjs_hosted.cpp 的 XDV_PATH), 于是正则原样上链、由引擎比路径。 */
enum XjsAiSegDir { XJS_SEG_STEM = 0, XJS_SEG_FULL = 1, XJS_SEG_EXT = 2, XJS_SEG_PATH = 3 };
/* 摘法三种 (`mode`, 详见 XjsAiSegLead / XjsAiSegStrip):
   0 = **限定语** (`不考虑扩展名`) → 整段删掉, 主语另有其人 (`文件名…`);
   1 = **主语本身** (`主文件名` / `完整文件名` / `扩展名部分` / `完整路径`) → 换成规范主语 `文件名`, 因为
       那一档认字面量**要有标签**(`完整文件名是a.txt` 删光主语只剩 `是a.txt` 就读不懂了);
       这一档还参与"打头先按这段读"那条 (XjsAiSegLead);
   2 = **裸标签主语** (`扩展名` / `后缀`) → 与 1 同法换成 `文件名`, 但只在原样读不懂之后才摘,
       也不参与打头先读 —— 扩展名档认得 `扩展名是pdf` / `扩展名为视频`, 那些句子它读得更准 */
struct XjsAiSegPhrase { std::wstring s; int tgt; int mode; };
static const wchar_t* const XJS_SEG_NOUNS[] = { L"扩展名", L"后缀名", L"后缀", L"副档名", NULL };   /* "扩展名"那一段 */
static const wchar_t* const XJS_SEG_NEGS[] = {
    L"不考虑", L"不计算", L"不算", L"不计", L"不要", L"不含", L"不包含", L"不包括", L"不带", L"不比",
    L"不比较", L"不看", L"不管", L"不分", L"忽略", L"无视", L"去掉", L"去除", L"剥离", L"排除",
    L"剔除", L"省去", L"免掉", NULL
};
static const wchar_t* const XJS_SEG_POSTS[] = { L"不算", L"不计", L"除外", L"不考虑", L"不参与",
                                                L"另算", L"不算数", L"排除在外", NULL };
static const wchar_t* const XJS_SEG_ONLYS[] = { L"只看", L"只比", L"只算", L"仅看", L"仅比", L"单看",
                                                L"光看", L"只比较", L"按", L"比", L"单独看", NULL };
static const wchar_t* const XJS_SEG_PARTS[] = { L"部分", L"的那部分", L"那一部分", L"那一段", L"那段",
                                                L"本身", NULL };
static const wchar_t* const XJS_SEG_TAILS[] = { L"的部分", L"的那部分", L"那一段", L"那段", L"部分",
                                                 L"的话", L"之后", L"以后", L"后", L"来看", L"来比",
                                                 L"的情况下", L"的情形下", L"的情况", NULL };
/* 主语形 (换成 `文件名`) */
static const wchar_t* const XJS_SEG_OWNER[] = { L"文件名", L"名字", L"名称", L"文件的名", NULL };   /* `文件名的扩展名` 的所属头 */
static const wchar_t* const XJS_SEG_SUBJ_STEM[] = { L"主文件名", L"主名称", L"主名", L"主档名", L"名干", L"词干",
                                                   L"主干", L"基础名", L"本体名", NULL };
static const wchar_t* const XJS_SEG_SUBJ_FULL[] = { L"完整文件名", L"完整的文件名", L"完整名字", L"完整的名字",
                                                   L"整个文件名", L"整个名字", L"整名", L"全名", NULL };
static const wchar_t* const XJS_SEG_SUBJ_PATH[] = { L"完整路径", L"完整的路径", L"全路径", L"整条路径", L"整个路径",
                                                   L"绝对路径", L"所在路径", L"文件路径", L"路径名", L"路径",
                                                   L"路径里", L"路径中", L"路径上", L"在路径里", L"整个路径里",
                                                   L"路径部分", L"路径那一段", L"只看路径", L"只比路径",
                                                   L"按路径比", L"按路径", L"比路径", NULL };
/* 限定形 (整段删掉) */
static const wchar_t* const XJS_SEG_POSS[] = { L"考虑", L"算上", L"加上", L"带上", L"带着", L"连同",
                                               L"连着", L"计入", L"兼顾", L"也要考虑", L"也得算上", NULL };
static const wchar_t* const XJS_SEG_QUAL_FULL[] = { L"连扩展名一起", L"连后缀一起", L"连后缀名一起", L"连副档名一起",
                                                   L"扩展名也算", L"扩展名也要算", L"扩展名另算",
                                                   L"包含扩展名", L"含扩展名", NULL };
/* 词根拼出的完整短语表 (长词在前 = 同一位置先吃长的, `不考虑扩展名的话` 不会被截剩 `的话`) */
static const std::vector<XjsAiSegPhrase>& XjsAiSegList() {
    static const std::vector<XjsAiSegPhrase> TABLE = [] {
        std::vector<XjsAiSegPhrase> v;
        auto add = [&v](const std::wstring& w, int tgt, int mode) {
            if (!w.empty()) v.push_back({ w, tgt, mode });
        };
        /* 1) 不带尾巴的核心说法 */
        for (const wchar_t* const* n = XJS_SEG_NOUNS; *n; n++) {
            const std::wstring noun = *n;
            for (const wchar_t* const* g = XJS_SEG_NEGS; *g; g++) add(*g + noun, XJS_SEG_STEM, 0);
            for (const wchar_t* const* p = XJS_SEG_POSTS; *p; p++) add(noun + *p, XJS_SEG_STEM, 0);
            for (const wchar_t* const* o = XJS_SEG_ONLYS; *o; o++) {          /* `只看扩展名` = 比那一段 */
                add(*o + noun, XJS_SEG_EXT, 1);
                add(noun + *o, XJS_SEG_EXT, 1);
                if (_wcsicmp(*o, L"按") == 0) add(*o + noun + L"比", XJS_SEG_EXT, 1);   /* `按扩展名比` */
            }
            for (const wchar_t* const* q = XJS_SEG_PARTS; *q; q++) add(noun + *q, XJS_SEG_EXT, 1);
            for (const wchar_t* const* s = XJS_SEG_POSS; *s; s++) add(*s + noun, XJS_SEG_FULL, 0);
            /* 裸标签也当主语 (`扩展名必须包含中文` / `后缀不能是数字`): 摘词只发生在**原样读不懂**之后,
               而扩展名档认得 分组词与 ASCII 字面扩展名 (`扩展名是pdf` `扩展名为视频` `后缀是txt`) ——
               那些句子原样就走通了, 不会被这条抢走; 抢不到的正是本档解不出的特征说法 (2026-10-21 用户实锤)。
               mode=2 (不是 1) = 它**不参与"打头先按这段读"**, 免得 `按扩展名比是pdf` 这类把扩展名档的
               精确读法 (Ext='pdf') 换成"扩展名里含 pdf"的松读法 */
            add(noun, XJS_SEG_EXT, 2);
        }
        for (const wchar_t* const* w = XJS_SEG_SUBJ_STEM; *w; w++) add(*w, XJS_SEG_STEM, 1);
        for (const wchar_t* const* w = XJS_SEG_SUBJ_FULL; *w; w++) add(*w, XJS_SEG_FULL, 1);
        /* 段名也能套"只看/按…比"外壳 (`只看主文件名` / `按完整文件名比`): 与扩展名段同一种说法 */
        for (const wchar_t* const* w = XJS_SEG_SUBJ_STEM; *w; w++)
            for (const wchar_t* const* o = XJS_SEG_ONLYS; *o; o++) {
                add(std::wstring(*o) + *w, XJS_SEG_STEM, 1);
                add(std::wstring(*w) + *o, XJS_SEG_STEM, 1);
                if (_wcsicmp(*o, L"按") == 0) add(*o + std::wstring(*w) + L"比", XJS_SEG_STEM, 1);
            }
        for (const wchar_t* const* w = XJS_SEG_SUBJ_FULL; *w; w++)
            for (const wchar_t* const* o = XJS_SEG_ONLYS; *o; o++) {
                add(std::wstring(*o) + *w, XJS_SEG_FULL, 1);
                add(std::wstring(*w) + *o, XJS_SEG_FULL, 1);
                if (_wcsicmp(*o, L"按") == 0) add(*o + std::wstring(*w) + L"比", XJS_SEG_FULL, 1);
            }
        for (const wchar_t* const* w = XJS_SEG_QUAL_FULL; *w; w++) add(*w, XJS_SEG_FULL, 0);
        /* 所属主语 (`文件名的主名` / `名字的扩展名`): 整串就是一个主语, 与裸主语同档 */
        for (const wchar_t* const* o = XJS_SEG_OWNER; *o; o++) {
            const std::wstring own = std::wstring(*o) + L"的";
            for (const wchar_t* const* w = XJS_SEG_SUBJ_STEM; *w; w++) add(own + *w, XJS_SEG_STEM, 1);
            for (const wchar_t* const* n = XJS_SEG_NOUNS; *n; n++) add(own + *n, XJS_SEG_EXT, 1);
        }
        /* 路径段: 裸形 + 与主文件名/完整文件名**同一套** `只看…/按…比` 外壳
           (2026-10-21 审计: 先前只拼了裸形, `按完整路径比包含中文` 会在 `完整路径` 处命中、
           剩一个裸 `比` 当路径正则 —— 静默生成一条恒空条件; `按完整路径比` 则整句红字) */
        for (const wchar_t* const* w = XJS_SEG_SUBJ_PATH; *w; w++) {
            add(*w, XJS_SEG_PATH, 1);
            for (const wchar_t* const* o = XJS_SEG_ONLYS; *o; o++) {
                add(std::wstring(*o) + *w, XJS_SEG_PATH, 1);
                add(std::wstring(*w) + *o, XJS_SEG_PATH, 1);
                if (_wcsicmp(*o, L"按") == 0) add(*o + std::wstring(*w) + L"比", XJS_SEG_PATH, 1);
            }
        }
        /* 2) 每一条都能再挂一个尾巴 (`去掉扩展名后` / `主文件名那一段` / `全路径来看`) —— 只挂一层 */
        const size_t core = v.size();
        for (size_t i = 0; i < core; i++)
            for (const wchar_t* const* t = XJS_SEG_TAILS; *t; t++)
                add(v[i].s + *t, v[i].tgt, v[i].mode);
        std::sort(v.begin(), v.end(), [](const XjsAiSegPhrase& a, const XjsAiSegPhrase& b) {
            return a.s.size() > b.s.size();
        });
        v.erase(std::unique(v.begin(), v.end(), [](const XjsAiSegPhrase& a, const XjsAiSegPhrase& b) {
                    return a.s == b.s; }), v.end());
        return v;
    }();
    return TABLE;
}
/* `文件名` 那一档的标签有没有已经站在 pos 之前 (`文件名主名是readme`: `主名` 的位置前面有标签) */
static bool XjsAiHasNameLabelBefore(const std::wstring& s, size_t pos) {
    for (const wchar_t* const* p = XJS_AI_NAME_LABELS; *p; p++) {
        const size_t n = wcslen(*p);
        for (size_t i = 0; i + n <= pos; i++)
            if (s.compare(i, n, *p) == 0) return true;
    }
    return false;
}
/* 算子 (关系词) 第一次出现的位置 = 中文主语的右界: 段主语站在它**前面**才是"比哪一段",
   站在后面就是要搜的文字本身 (`文件名包含主名` 搜的就是"主名"这两个字) */
static size_t XjsAiCopulaAt(const std::wstring& s) {
    /* 与主 COP 表 (XjsAiTextBody 里那张) 同族: 写着/提到/讲到/出现 一族缺位时, "写着后面的
       段主语"找不到右界, 会被当成主语误摘 (`文件名写着主文件名` 曾整段被摘走, 2026-10-29 对账) */
    static const wchar_t* const COP[] = { L"里面包含", L"不包含", L"包含", L"含有", L"带有", L"具有",
                                          L"需要", L"要求", L"叫做", L"等于", L"就是", L"不是", L"是",
                                          L"写着", L"写到", L"写了", L"写有", L"提到", L"提到过", L"讲到",
                                          L"讲到过", L"讲的是", L"说的是", L"说到", L"谈到", L"出现",
                                          L"印着", L"印有", L"内含",
                                          L"为", L"以", L"要", L"有", L"在", L"像", NULL };
    size_t best = std::wstring::npos;
    for (const wchar_t* const* p = COP; *p; p++) {
        const size_t f = s.find(*p);
        if (f != std::wstring::npos && f < best) best = f;
    }
    return best;
}
/* 摘掉句里所有"比哪一段"的说法: 改 s、回它指的段 (XJS_SEG_*; -1 = 这句里没说 或 两个段互相冲突)。
   一句里出现**两个不同的段** = 说不清 → 一个字也不改, 交回原样解析 (读不懂就红字, 不猜)。
   subjOnly/limit 给"原样读通了但主语位置站着段主语"那一条重读用 (见 XjsAiParseClauseEx) */
static int XjsAiSegStrip(std::wstring& s, bool subjOnly = false, size_t limit = std::wstring::npos) {
    const auto& tab = XjsAiSegList();
    /* 摘词全程在副本上进行: 摘到一半撞上**两个不同的段**要原样退回 —— 直接在 s 上边扫边改,
       冲突时 s 已是半改残串, 调用方的"一字未改 / 只摘了所属短语"两种合法形态之外会多出
       第三种 (半改残串被当普通句子解析, 段限定没挂上) (2026-11-06 审计) */
    std::wstring w = s;
    int seg = -1;
    for (size_t i = 0; i < w.size();) {
        const XjsAiSegPhrase* hit = NULL;
        for (const auto& p : tab) {                        /* 表已按长度降序 = 第一个命中就是最长的那个 */
            if (p.s.size() > w.size() - i || w.compare(i, p.s.size(), p.s) != 0) continue;
            if (subjOnly && p.mode != 1) continue;         /* 只看主语形 = 更短的候选接着试 */
            hit = &p;
            break;
        }
        if (!hit || i >= limit) { i++; continue; }
        /* 路径主语后面**紧跟着名称标签** (`路径里的文件名包含中文` / `路径中的名字…`):
           这种 `路径里` 是**所属短语**("路径里的那个文件名"), 不是"只比路径" —— 只当噪声删掉
           (连走它的 `的`, 标签本身留着), **不记段号**: 记了就整颗被翻成 @路径:, 与
           "路径里的文件名包含中文 不许被翻" 那条边界相反 (2026-10-21 审计)。
           判据只看"带方位词的路径主语", 别的段主语 (`主文件名` / `后缀之后`) 照常记段 */
        if (hit->mode != 0 && hit->tgt == XJS_SEG_PATH && !hit->s.empty()) {
            /* 只有**带方位词的路径主语** (`路径里` / `路径中` / `在路径里`) 才是"…里的"所属短语:
               `后缀之后文件名只能是数字` 里的 `后缀之后` 是货真价实的段主语, 不许当噪声吃掉 */
            const wchar_t tail = hit->s.back();
            if (tail == L'里' || tail == L'中' || tail == L'上' || tail == L'内' || tail == L'下' || tail == L'面') {
                size_t lbl = i + hit->s.size();
                if (lbl < w.size() && w[lbl] == L'的') lbl++;
                bool labelAfter = false;
                for (const wchar_t* const* p = XJS_AI_NAME_LABELS; *p && !labelAfter; p++) {
                    const size_t n = wcslen(*p);
                    if (lbl + n <= w.size() && _wcsnicmp(w.c_str() + lbl, *p, n) == 0) labelAfter = true;
                }
                if (labelAfter) { w.erase(i, lbl - i); continue; }
            }
        }
        if (seg >= 0 && seg != hit->tgt) return -1;        /* 两个段互相冲突: s 一字未改地退回 */
        seg = hit->tgt;
        /* 主语形: 前面已有标签就整段删掉 (免得补出两个标签), 否则换成规范主语 `文件名`;
           限定语整段删掉。删掉时不推进下标 = 同一位置还能再摘一条 */
        if (hit->mode != 0 && !XjsAiHasNameLabelBefore(w, i)) { w.replace(i, hit->s.size(), L"文件名"); i += 3; }
        else w.erase(i, hit->s.size());
    }
    s = std::move(w);
    return seg;
}
/* 摘完只剩一个**光杆标签** (`只看扩展名` 换成 `文件名` / `不考虑扩展名` 删光) = 这一子句只是限定, 不产条件 */
static bool XjsAiSegBareLabel(const std::wstring& t) {
    if (t.empty()) return true;
    for (const wchar_t* const* p = XJS_AI_NAME_LABELS; *p; p++)
        if (t == *p) return true;
    return false;
}
/* 段号 → 条件里的那一格 (说法层用四个内部档, 出参用 XjsDimTarget) */
static int XjsAiSegToTarget(int seg) {
    switch (seg) {
        case XJS_SEG_STEM: return XJT_STEM;
        case XJS_SEG_FULL: return XJT_FULLNAME;
        case XJS_SEG_EXT:  return XJT_EXT;
        case XJS_SEG_PATH: return XJT_PATH;
        default: return -1;
    }
}
/* 把段落到本句产出的条件上: 只有"值当模式解释"的名称档接得住 (生成的正则, pin 恒 正则);
   说成 路径 时整颗从 `@文件名:` 翻到 `@路径:` —— 那颗的模式形判据就是"钉过 匹配方式/匹配目标 任一件" */
static bool XjsAiApplySeg(std::vector<XjsNlAiCond>* out, size_t from, int seg) {
    const int tgt = XjsAiSegToTarget(seg);
    if (tgt < 0) return false;
    bool done = false;
    for (size_t i = from; i < out->size(); i++) {
        XjsNlAiCond& c = (*out)[i];
        /* 说"完整文件名/主文件名"而条件被扩展名档接走 (`完整文件名以.pdf结尾` → EXT=.pdf):
           扩展名本来就是名字的一段, 段限定成立, 不许因此判整句红字
           (2026-12-03 语料: 此前 `完整文件名以pdf结尾` 报 名以pdf结尾、`主文件名以.docx结尾` 报 结尾) */
        if (c.dim == XQD_EXT && (seg == XJS_SEG_FULL || seg == XJS_SEG_STEM)) { done = true; continue; }
        if (c.dim != XQD_NAME || c.pin != XMODE_REGEX) continue;
        /* 值**整段**等于排序标记词 = 那不是用户要搜的字, 是排序档没排成的残段
           (`视频按扩展名排序`: 扩展名不给排 → 段限定摘掉 `按扩展名` 后剩 `排序`
           被当字面量, 还挂上 target 成了恒空假条件, 2026-10-25 按第十轮记的
           "整段等于才拦"窄判据落地; `文件名包含排序` 这类真字面量不走段限定, 不受影响)。
           标记词只有 XJS_AI_SORT_MARK 这一份 (定义在疑问残渣闸旁边) */
        if (XjsAiIsSortMark(c.value)) return false;
        if (c.target >= 0 && c.target != tgt) return false;   /* 同一句说了两个段 = 冲突, 交回上层红字 */
        if (seg == XJS_SEG_PATH) c.dim = XQD_PATH;
        c.target = tgt;
        done = true;
    }
    return done;
}
/* `去掉扩展名` / `扩展名之外` / `点前面` 打头, 后面直接跟系词或"的名字" =
   说的是**主文件名那一段** (`去掉扩展名的名字是报告` / `后缀前面是报告`)。
   只在后接 是/为/包含/含/等于/开头/结尾/以/不 时成立; `去掉扩展名后的文件名…` 的
   `后` 不接 → 留给表里的 mode 0 限定语义, 不许抢 (2026-12-03 语料: 这族此前落
   NAME[之外的名字是报告] / 取反正则 / 红字)。 */
static bool XjsAiSegStemPhrase(std::wstring& s, int* seg) {
    static const wchar_t* const STEM_LEAD[] = {
        L"第一个点的前面", L"第一个点前面", L"第一个点之前", L"第一个点的之前",
        L"点的前面", L"点前面", L"点的之前", L"点之前",
        L"扩展名前面", L"后缀名前面", L"后缀前面", L"扩展名之前", L"后缀名之前", L"后缀之前",
        L"扩展名之外", L"后缀名之外", L"后缀之外", L"扩展名以外", L"后缀名以外", L"后缀以外",
        L"除了扩展名之外", L"除了后缀名之外", L"除了后缀之外",
        L"除扩展名之外", L"除后缀名之外", L"除后缀之外",
        L"除扩展名外", L"除后缀名外", L"除后缀外",
        L"去掉扩展名", L"去掉后缀名", L"去掉后缀", L"去除扩展名", L"去除后缀名", L"去除后缀",
        /* `不含扩展名的文件包含报告`: 修饰语后紧跟关系词时整句在说**主名**
           (主名天然无点); 后面什么都没有的 `不含扩展名的文件` 仍是"无扩展名"筛选 */
        L"不含扩展名的文件", L"不含后缀名的文件", L"不含后缀的文件",
        L"没有扩展名的文件", L"没有后缀名的文件", L"没有后缀的文件",
        L"不带扩展名的文件", L"不带后缀名的文件", L"不带后缀的文件",
        L"不含点的文件", L"没有点的文件", L"不带点的文件",
        NULL };
    static const wchar_t* const LBL[] = { L"文件名", L"名字", L"名称", L"那部分", L"部分", NULL };
    static const wchar_t* const NEXT[] = {
        L"是", L"为", L"包含", L"含有", L"含", L"等于", L"开头", L"结尾", L"以",
        L"不", L"没有", L"没", NULL };
    auto startsNext = [](const std::wstring& x) {
        for (const wchar_t* const* q = NEXT; *q; q++) {
            const size_t n = wcslen(*q);
            if (x.size() >= n && _wcsnicmp(x.c_str(), *q, n) == 0) return true;
        }
        return false;
    };
    for (const wchar_t* const* p = STEM_LEAD; *p; p++) {
        const size_t k = wcslen(*p);
        if (s.compare(0, k, *p) != 0) continue;
        std::wstring rest = XjsNlTrim(s.substr(k));
        if (!rest.empty() && rest[0] == L'的') rest = XjsNlTrim(rest.substr(1));
        /* `去掉扩展名后(面)的文件名是报告`: `后/后面` 只是时间状语, 主句仍是"名字是报告"
           (2026-12-03 语料: 此前整句落成 `^(?!.*的文件名是报告)` 这种恒真假条件) */
        if (!rest.empty() && rest[0] == L'后') {
            std::wstring t = XjsNlTrim(rest.substr(1));
            if (!t.empty() && t[0] == L'面') t = XjsNlTrim(t.substr(1));
            if (!t.empty() && t[0] == L'的') t = XjsNlTrim(t.substr(1));
            if (!t.empty()) rest = t;
        } else if (rest.size() >= 2 && (rest.compare(0, 2, L"之后") == 0 || rest.compare(0, 2, L"以后") == 0)) {
            std::wstring t = XjsNlTrim(rest.substr(2));
            if (!t.empty() && t[0] == L'的') t = XjsNlTrim(t.substr(1));
            if (!t.empty()) rest = t;
        }
        if (startsNext(rest)) {
            s = L"文件名" + rest;
            *seg = XJS_SEG_STEM;
            return true;
        }
        for (const wchar_t* const* l = LBL; *l; l++) {
            const size_t n = wcslen(*l);
            if (rest.size() > n && _wcsnicmp(rest.c_str(), *l, n) == 0) {
                const std::wstring t2 = XjsNlTrim(rest.substr(n));
                if (!startsNext(t2)) continue;
                s = L"文件名" + t2;
                *seg = XJS_SEG_STEM;
                return true;
            }
        }
    }
    return false;
}
/* 子句**打头**就是某一段的叫法 (`完整文件名是报告.docx` / `主文件名包含中文` / `按扩展名比是tar.gz`)
   → 先按那段读。不参与这条的两种: 裸标签 (`扩展名是pdf` 归扩展名档, 它读得比这段准) 与 路径段
   (`路径里的文件名包含中文` 的 `路径` 是所属短语, 原样读法才对) */
static bool XjsAiSegLead(std::wstring& s, int* seg) {
    if (XjsAiSegStemPhrase(s, seg)) return true;
    /* ① 限定形说法站到**句首当主语** (`考虑扩展名是报告` / `连同扩展名是报告.docx` /
       `算上后缀是报告`): 它们与 `完整文件名` 同义, 只是语序不同 —— 同一意思必须同解
       (2026-10-21 全量扫查: `完整文件名是报告` 能过、这三个红字)。词表直接由
       POSS × NOUNS 拼, 不另抄一份; **后面紧跟 `的` 就不是主语** (`考虑扩展名的…` 是限定语,
       留给 SegStrip 按 mode 0 处理) */
    for (const wchar_t* const* g = XJS_SEG_POSS; *g; g++)
        for (const wchar_t* const* n = XJS_SEG_NOUNS; *n; n++) {
            const std::wstring q = std::wstring(*g) + *n;
            if (s.size() <= q.size() || s.compare(0, q.size(), q) != 0) continue;
            if (s[q.size()] == L'的') continue;
            s.replace(0, q.size(), L"文件名");
            *seg = XJS_SEG_FULL;
            return true;
        }
    for (const auto& p : XjsAiSegList()) {                 /* 表按长度降序 = 第一个命中就是最长的主语 */
        if (p.mode != 1 || p.tgt == XJS_SEG_PATH) continue;
        if (p.s.size() > s.size() || s.compare(0, p.s.size(), p.s) != 0) continue;
        s.replace(0, p.s.size(), L"文件名");
        *seg = p.tgt;
        return true;
    }
    return false;
}
/* 链路入口 = 取反闸 + 正面链路。子句以**取反前缀**开头 (`去掉评分低于20的` / `不要视频`) 时:
   ① 先让正面链路整句试一次 —— 扩展名/路径这些档**本来就认得** `不要视频` / `排除C盘和D盘` /
      `不要视频的文件` 这类排除说法, 认出来的值文本就是用户原话 (2026-10-21: 闸放最前曾把
      这两族打成红字, 因为"翻反形"那步只认单颗 `X盘` / 单个扩展名);
   ② 正面链路接不住 (或接出来的不是否定式) 才翻反形; 翻不出 = 红字。
   其余档都会"截短前缀再递归", 让否定式被剥在半路边上 (`去掉大小` 曾拆成 `大小<100MB` + `小`),
   所以这一步必须在链路最前、且只有一条出口 */
/* 早认档 (取反闸之前) 允许的**纯属性词**：`压缩/链接/临时/目录/文件夹/普通/重解析` 不在列 ——
   它们同时是扩展名分组词或类型词 (`压缩文件`=压缩包、`临时文件`=tmp/temp、`普通文件`=常规文件)，
   抢在前面认成属性就把那些既有说法换掉了。带 `属性` 标签的写法不受这条限制 */
static bool XjsAiAttrEarlyWord(const std::wstring& w) {
    static const wchar_t* const ONLY[] = {
        L"隐藏", L"只读", L"系统", L"加密", L"已加密", L"存档", L"稀疏",
        L"脱机", L"离线", L"不被索引", L"校验流", NULL
    };
    for (const wchar_t* const* p = ONLY; *p; p++) if (_wcsicmp(w.c_str(), *p) == 0) return true;
    return false;
}
/* 属性词能不能**早认** (在取反闸之前)：整串每个词都得是上面那张纯属性词表里的词 */
bool XjsAiTryAttrEarly(const std::wstring& raw, XjsNlAiCond* out, std::wstring* typeTail) {
    XjsNlAiCond c;
    if (!XjsAiTryAttr(raw, &c, typeTail)) return false;
    size_t i = 0;
    while (i < c.value.size()) {
        size_t j = c.value.find(L' ', i);
        const std::wstring term = c.value.substr(i, j == std::wstring::npos ? std::wstring::npos : j - i);
        if (!XjsAiAttrEarlyWord(term)) return false;
        if (j == std::wstring::npos) break;
        i = j + 1;
    }
    *out = c;
    return true;
}
/* 属性档唯一出口：ATTR 一颗 + 尾上剥下来的类型词一颗 (`只读文件` = 属性只读 **且** 是文件)。
   早认闸与 ⑫b 两个调用点共用，别各写一遍。
   类型尾是**纯类型词**时落 `@分类:` 颗不落 `@扩展名:` (2026-11-13 用户口径越界收口;
   `文件夹`/`目录` → `@分类:文件夹`, `文件` → `@分类:!文件夹`; 格式分组词照旧 @扩展名:) */
void XjsAiPushAttr(std::vector<XjsNlAiCond>* out, const XjsNlAiCond& ac,
                          const std::wstring& typeTail) {
    XjsAiPush(out, ac);
    if (typeTail.empty()) return;
    XjsNlAiCond e;
    if (!XjsAiTypeCondOf(typeTail, &e)) {
        e.dim = XQD_EXT;
        e.value = typeTail;
        e.pin = -1;
    }
    XjsAiPush(out, e);
}
/* `几百个文件` / `几十个文件` / `一堆文件` / `若干个文件`: 数量词 + **泛类型词**。
   链上没有"结果个数"这一列, 包含档又必须先有外层目录才谈得上"里面有几个" —— 这类句子
   早前被扩展名档当"所有文件"接走: 用户以为筛了, 实际与裸 `文件` 的生成物一字不差
   (2026-10-23 实测 `几百个文件`→EXT(文件)/1=1)。留红字, 不猜。
   **只拦泛类型词**: `三个视频` 落 CONTAIN、`一些图片` 落 EXT(图片) —— 各自至少留下一条
   真条件, 不属于"什么都没有", 不许拦 (拦了就是让原本成立的能力变红)。 */
bool XjsAiBareLooseCount(const std::wstring& raw) {
    std::wstring t = XjsNlTrim(XjsNlScopeStrip(XjsNlTrim(XjsNlStripLeadPhrase(XjsNlTrim(raw)))));
    t = XjsNlTrim(XjsNlStripTailPleasure(t));
    while (!t.empty() && t.back() == L'的') t.pop_back();
    t = XjsNlTrim(t);
    if (t.empty()) return false;
    size_t qn = 0;
    if (!XjsNlQuantHead(t, &qn) || qn == 0) return false;
    const std::wstring q = t.substr(0, qn), rest = XjsNlTrim(t.substr(qn));
    static const wchar_t* const GENERIC[] = {
        L"文件", L"文件夹", L"目录", L"东西", L"条目", L"项", L"资料", NULL
    };
    bool generic = false;
    for (const wchar_t* const* p = GENERIC; *p; p++)
        if (_wcsicmp(rest.c_str(), *p) == 0) { generic = true; break; }
    if (!generic) return false;
    static const wchar_t* const BIG[] = {
        L"很多", L"许多", L"大量", L"不少", L"若干", L"好几", L"好些",
        L"一堆", L"一叠", L"一摞", L"一批", L"一帮", L"一串", L"成堆", L"大堆", NULL
    };
    for (const wchar_t* const* p = BIG; *p; p++)
        if (q.find(*p) != std::wstring::npos) return true;
    /* `一个`/`两个` 常常是冠词 (`找一个文件`), 只拦 >=3 与量级字 */
    static const wchar_t* const BIG1 = L"三四五六七八九十百千万亿几数堆批些叠摞";
    /* 量级词打头 (`几百个文件` / `好几十个文档`) 是"约那么多"的真计数, 与 `上百个视频`
       同一颗 @包含 —— 给它让行 (泛称闸只拦 `几个/很多` 这类语气与确数, 2026-10-25 语料) */
    for (const wchar_t* const* p = XJS_AI_COUNT_MAGN; *p; p++)
        if (q.compare(0, wcslen(*p), *p) == 0) return false;
    for (const wchar_t ch : q)
        if (wcschr(BIG1, ch) != NULL) return true;
    return false;
}
/* `D盘的报告、pdf` / `报告、pdf`: 顿号右段若是**纯格式词**, 它是另一条条件 (名字含"报告" +
   扩展名 pdf), 不是名字的一部分 —— 整段当字面量就成了"名字里含『报告、pdf』"这条谁也筛不出
   的假条件 (`D盘的报告 pdf` 空格版一直拆得开, 顿号版拆不开, 2026-10-23 实测)。
   **只认无标签的裸写法**: 左段带 `文件名/名字/内容` 这类标签时是"包含中文、英文"那种并集
   正则 (名称档自己有这条路), 不许在这里抢。 */
bool XjsAiNameExtSplit(const std::wstring& s, std::vector<XjsNlAiCond>* out) {
    const size_t sep = s.rfind(L'、');
    if (sep == std::wstring::npos || sep == 0 || sep + 1 >= s.size()) return false;
    const std::wstring l = XjsNlTrim(s.substr(0, sep));
    std::wstring r = XjsNlTrim(s.substr(sep + 1));
    while (!r.empty() && r.back() == L'的') r.pop_back();
    r = XjsNlTrim(r);
    if (l.empty() || r.empty()) return false;
    /* 左段带盘符/路径 (`D盘的报告、pdf`) 时先让路径档切一刀 —— 在这里接走会把 `D盘的报告`
       当成文件名字面量, 路径条件整个丢掉 (2026-10-23 自查) */
    if (l.find(L'盘') != std::wstring::npos || l.find(L':') != std::wstring::npos ||
        l.find(L'\\') != std::wstring::npos || l.find(L'/') != std::wstring::npos) return false;
    for (const wchar_t* const* p = XJS_AI_NAME_LABELS; *p; p++)
        if (l.find(*p) != std::wstring::npos) return false;
    int d = -1;
    if (XjsNlTypeExpr(r, &d)) return false;          /* `文件夹/目录` 是类型词, 不是格式 */
    const std::string es = XjsNlExtSql("Ext", r);
    if (es.empty() || XjsAiExtNoop(r, es)) return false;
    /* 左段本身也是格式词 (`视频、图片` / `pdf、docx`) = **格式列举**, 那颗该由扩展名档
       编成一条 OR; 在这儿拆就成"名字含视频 + 扩展名图片"两条 AND (2026-10-23 自查) */
    {
        const std::string esL = XjsNlExtSql("Ext", l);
        if (!esL.empty() && !XjsAiExtNoop(l, esL)) return false;
    }
    /* 左段 = `时间短语 + 的 + 格式词` (`昨天安装的视频、图片`): 顿号两侧是**同一颗扩展名的
       列举**, 不是"名字 / 扩展名"的边界。在这儿接走会落成 NAME[昨天安装的视频] + EXT[图片] ——
       时间条件整条消失、图片也没有时间限定 (静默错档)。让下面 `XjsAiTryTimeExtTail` 切成
       `时间 + EXT[视频、图片]` (它把整段列举交给 XjsNlExtSql, 一条 IN 说完, 2026-11-04 用户语料)。
       只认"的"前面**真是一条时间短语**的: `我的报告、pdf` 这类前缀不是时间, 照旧按名字+扩展名拆 */
    {
        const size_t de = l.rfind(L'的');
        if (de != std::wstring::npos && de + 1 < l.size()) {
            const std::wstring tWord = XjsNlTrim(l.substr(de + 1));
            const std::string esT = XjsNlExtSql("Ext", tWord);
            XjsNlAiCond tc;
            if (!esT.empty() && !XjsAiExtNoop(tWord, esT) && XjsAiTryTime(l.substr(0, de + 1), &tc))
                return false;
        }
    }
    XjsNlAiCond c1;
    c1.dim = XQD_NAME; c1.value = XjsAiLitEsc(l); c1.pin = XMODE_REGEX;   /* 顿号左段 = 字面量 */
    XjsAiPush(out, c1);
    XjsNlAiCond c2;
    /* 右段是纯类型词 (`报告、文件夹`) → `@分类:` 颗 (2026-11-13 用户口径越界收口) */
    if (!XjsAiTypeCondOf(r, &c2)) { c2.dim = XQD_EXT; c2.value = r; c2.pin = -1; }
    XjsAiPush(out, c2);
    return true;
}
/* 子句入口红字闸 (共用入口, 两处调用 —— 判据漂移 = 同一句话两种命):
   ① 元数据维度 (引擎没有的列); ② 单字母属性位值没确认; ③ 裸时间动词打头 (没有时间窗);
   ④ 前/头+数量+量词 (引擎没有 LIMIT)。
   调用点 1 = ParseClauseEx 头上 (解析之前拦); 调用点 2 = XjsNlAiSplit 子句成立之后终审 ——
   入口拦下的句子, 补救梯子 (空格拆段/归一重拆/裸名词兜底) 会把子句切成小段再各自捞回来,
   每段单独看都"成立", 拼起来却不是用户要的 (2026-11-11 探针实锁: 前三份的合同 /
   内容包含TODO但不包含FIXME / 带脚注的文档 入口红、兜底绿)。终审按**子句原文**过同一批闸。
   skipMetaDim: 终审用 —— `重复/去重` 这些词同时在元数据拒绝表与分组档的词表里, 分组档
   在入口闸**之前**认领 (ParseClauseEx 头上先跑 TryGroupQuery) 是既有合法读法; 子句已经
   产出分组条件时元数据闸不再参与终审, 否则整个 `重复文件` 族被错杀。 */
static bool XjsAiClauseEntryRed(const std::wstring& s, bool skipMetaDim = false) {
    if (s.empty()) return false;
    if (!skipMetaDim && XjsAiMetaDimHit(s, NULL)) return true;
    for (size_t at = s.find(L"属性"); at != std::wstring::npos && at >= 1;
         at = s.find(L"属性", at + 1)) {
        const bool alpha1 = s[at - 1] < 0x80 && iswalpha(s[at - 1]);
        if (!alpha1) continue;
        if (at >= 2 && ((s[at - 2] >= L'0' && s[at - 2] <= L'9') ||
                        (s[at - 2] < 0x80 && iswalpha(s[at - 2])))) continue;
        return true;
    }
    for (const XjsAiTimeVerb* v = XJS_AI_TIME_VERBS; v->w; v++) {
        const size_t n = wcslen(v->w);
        if (v->w[n - 1] == L'好') continue;                  /* V好 完成形是既有合法读法 */
        if (s.size() > n && _wcsnicmp(s.c_str(), v->w, n) == 0 && s[n] == L'的') {
            /* 加密 这类动词兼属性词: 整串是纯属性形状 (`加密的文件`) 归属性档,
               裸动词红字口径让位 (属性档"整串都是属性词"认不下才轮到红字) */
            XjsNlAiCond ac;
            std::wstring att;
            if (XjsAiTryAttr(s, &ac, &att)) break;
            return true;
        }
    }
    if (s.size() > 2 && (s[0] == L'前' || s[0] == L'头')) {
        static const wchar_t* const ORD_Q[] = { L"份", L"名", L"位", L"条", L"张", L"篇", L"封",
                                                L"集", L"期", L"行", L"笔", L"件", L"批", L"页", NULL };
        size_t qi = 1;
        while (qi < s.size() && (iswdigit(s[qi]) || XjsNlIsCnNum(s[qi]))) qi++;
        if (qi > 1 && qi < s.size())
            for (const wchar_t* const* q = ORD_Q; *q; q++)
                if (s[qi] == (*q)[0]) return true;
    }
    /* 正文/名字的"但-双条件" (`内容包含TODO但不包含FIXME`): 第二颗否定取值这一档表达不了,
       残段会被扩展名档收成"排除某格式"的假条件。挂 内容/正文 标签才拦 —— 名称档自己的
       否定读法 (`文件名不含abc`) 不受影响 */
    {
        const bool bodyLbl = s.find(L"内容") != std::wstring::npos ||
                             s.find(L"正文") != std::wstring::npos;
        if (bodyLbl) {
            static const wchar_t* const BUTNEG[] = { L"但是不包含", L"但不包含", L"但是不含",
                                                     L"但不含", L"但是不包括", L"但不包括", NULL };
            for (const wchar_t* const* p = BUTNEG; *p; p++)
                if (s.find(*p) != std::wstring::npos) return true;
        }
    }
    /* 裸否定对比 (`没有视频但是有文档`): "没有A但是有B" 说的是一个容器里的两种情况, 裸写
       没有外层对象 = 说不清 (写成 `没有视频但是有文档的文件夹` 是包含档的合法读法)。
       扩展名档把前半截读成"非视频"、包含档接走后半截 = 两条互不相干的条件。两侧都得是
       格式分组词才拦 (`没有钱但是有时间` 这种不相干句子不归这里管) */
    {
        size_t negEnd = 0;
        if (s.compare(0, 2, L"没有") == 0 || s.compare(0, 2, L"不含") == 0) negEnd = 2;
        const size_t bt = negEnd ? s.find(L"但是有", negEnd) : std::wstring::npos;
        if (bt != std::wstring::npos) {
            const std::wstring negPart = XjsNlTrim(s.substr(negEnd, bt - negEnd));
            const std::wstring tail = XjsNlTrim(s.substr(bt + 3));
            if (!negPart.empty() && !tail.empty() &&
                tail.find(L"文件夹") == std::wstring::npos &&
                tail.find(L"目录") == std::wstring::npos &&
                !XjsNlExtSql("Ext", negPart).empty() && !XjsNlExtSql("Ext", tail).empty())
                return true;
        }
    }
    /* 句首 `以X开头/结尾` 没有名称标签且 X 是**字面量** (`以abc开头的文档`): 名称档的关系
       词表会吃掉句首的 `以`, 剩下 `abc开头` 不是明说的方位锚 → 红字 (要写 `文件名以abc开头`,
       2026-10-22 实测)。落成 NAME[以abc开头] 的字面量 = 搜"以abc开头"这几个字, 不是用户要的
       前缀。X 是特征词的 (`以数字结尾` / `以中文开头`) 是名称特征表自己的合法读法, 不拦 */
    if (s[0] == L'以') {
        static const wchar_t* const ANCH[] = { L"开头", L"起始", L"起头", L"收尾", L"结尾", L"末尾", NULL };
        for (const wchar_t* const* p = ANCH; *p; p++) {
            const size_t ap = s.find(*p);
            if (ap == std::wstring::npos) continue;
            bool literal = false;
            for (size_t k = 1; k < ap && !literal; k++)
                if (s[k] < 0x80 && iswalnum(s[k])) literal = true;
            if (!literal) break;
            bool labeled = false;
            for (const wchar_t* const* q = XJS_AI_NAME_LABELS; *q && !labeled; q++)
                if (s.find(*q) != std::wstring::npos) labeled = true;
            if (!labeled) return true;
            break;
        }
    }
    /* 光杆学期词 (`期中/期末`) 没有锚 (`整点期中的说明书`): 时间档的年内段有末尾闸,
       拆句层落到 NAME[期中] 的字面量 = 假条件 (2026-11-07 语料同病)。
       前面挂着 年/学/考 是锚 (`学年中期末` 那族); 长在长名词里的 (`期中考试`) 由劈词判据让位 */
    {
        static const wchar_t* const TERM[] = { L"期中", L"期末", NULL };
        for (const wchar_t* const* p = TERM; *p; p++) {
            for (size_t at = s.find(*p); at != std::wstring::npos; at = s.find(*p, at + 1)) {
                if (at >= 1 && (s[at - 1] == L'年' || s[at - 1] == L'学' || s[at - 1] == L'考')) continue;
                if (XjsAiDimWordGlued(s, at, wcslen(*p))) continue;
                return true;
            }
        }
    }
    return false;
}

static std::wstring XjsAiNormSizeLiterals(const std::wstring& raw);
/* 方括号系统文件夹并集（`[桌面|下载|文档夹]里的PDF`）：正向整句在 XjsNlAiSplit
   已经折成这一形，取反支剥掉否定头后拿到的是同一形，但原先只有整句入口懂它，
   XjsAiParseClause 直接解析会红。这里把方括号清单接成一颗 PATH，尾巴照常递归。 */
static bool XjsAiBracketPathClause(const std::wstring& raw, std::vector<XjsNlAiCond>* out,
                                   const XjsAiCtx& cx) {
    if (raw.empty() || raw.front() != L'[') return false;
    const size_t close = raw.find(L']');
    if (close == std::wstring::npos || close < 2) return false;
    const std::wstring list = raw.substr(1, close - 1);
    if (list.find(L'|') == std::wstring::npos) return false;
    std::wstring rest = XjsNlTrim(raw.substr(close + 1));
    static const wchar_t* const LOC[] = {
        L"里的所有", L"里的全部", L"中的所有", L"中的全部", L"内的所有", L"内的全部",
        L"里的", L"中的", L"内的", L"的", NULL
    };
    bool matched = false;
    for (const wchar_t* const* p = LOC; *p; p++) {
        const size_t n = wcslen(*p);
        if (rest.size() >= n && rest.compare(0, n, *p) == 0) {
            rest = XjsNlTrim(rest.substr(n));
            matched = true;
            break;
        }
    }
    if (!matched || rest.empty()) return false;
    std::vector<std::wstring> names;
    size_t start = 0;
    while (start <= list.size()) {
        const size_t bar = list.find(L'|', start);
        std::wstring name = XjsNlTrim(list.substr(start, bar == std::wstring::npos ? std::wstring::npos : bar - start));
        if (name == L"文档夹") name = L"文档";
        else if (name == L"图片夹") name = L"图片";
        else if (name == L"视频夹") name = L"视频";
        else if (name == L"音乐夹") name = L"音乐";
        if (name.empty() || name.find(L'[') != std::wstring::npos || name.find(L']') != std::wstring::npos)
            return false;
        names.push_back(name);
        if (bar == std::wstring::npos) break;
        start = bar + 1;
    }
    if (names.empty()) return false;
    std::vector<XjsNlAiCond> tail;
    if (!XjsAiParseClause(rest, &tail, cx) || tail.empty()) return false;
    XjsNlAiCond path;
    path.dim = XQD_PATH;
    path.target = -1;
    for (size_t i = 0; i < names.size(); i++) {
        if (i) path.value += L'|';
        path.value += names[i];
    }
    XjsAiPush(out, path);
    for (const auto& c : tail) XjsAiPush(out, c);
    return true;
}
static bool XjsAiParseClauseEx(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx,
                               int* dangling, std::wstring* dangTxt) {
    if (XjsAiBracketPathClause(raw, out, cx)) return true;
    /* 句首祈使在**链路最外层**统一剥 (2026-10-30): `有没有昨天下载的视频` 曾被包含档按
       标记词 `有` 劈成 "没有隐藏文件" 这类反义条件 —— 各档各自的句首剥离次序不一,
       包含档先抢就坏; 统一在入口剥掉 (裸 `有没有` 已进 LEAD 表, 长词 看看有没有 在前)。
       **`过滤` 打头的整句不剥** (过滤/过滤出/过滤掉): ext 档的"过滤=排除"重读与条件取反闸
       都要看原文里的否定动词, 入口剥掉意思就反了 (`过滤掉评分低于20` = 评分>=20,
       2026-10-30 矩阵五条回归实锤); 它们各自的档内/闸内剥离照旧 */
    std::wstring t0 = XjsNlTrim(raw);
    {
        /* 顶层入口也走 XjsAiParseClauseEx（不经过 XjsAiParseClause），两条归一必须在这里
           也落一次；两处都幂等，子句递归重复走不会变。 */
        const std::wstring pathNorm = XjsAiNegPathRewriteText(t0);
        if (!pathNorm.empty()) t0 = pathNorm;
        t0 = XjsAiNormSizeLiterals(t0);
    }
    /* 连续句号是输入噪声 (`大前天。。。改的`): 收掉再走链路 —— 单个句号照旧是分句符
       (2026-10-30 十万句语料 d06; 撞句尾的 `找一下。。。` 也归这里) */
    for (size_t at; (at = t0.find(L"。。")) != std::wstring::npos; ) {
        size_t e = at + 2;
        while (e < t0.size() && t0[e] == L'。') e++;
        t0.erase(at, e - at);
    }
    /* 分组族先用**还没剥句首祈使**的这一份试一次: `帮我查重` 的 `查` 在句首祈使表里 (查/查看/查找),
       剥完只剩 `重`, 这一族再也认不出"这是查重请求" (2026-11-02 实测)。
       摘词与两道闸与下面那两处钩子用的是同一个 `XjsAiTryGroupQuery`, 幂等 */
    if (XjsAiTryGroupQuery(t0, out, cx)) return true;
    if (!(t0.size() >= 2 && t0.compare(0, 2, L"过滤") == 0))
        t0 = XjsNlTrim(XjsNlStripLeadPhrase(t0));
    XjsAiStripAskLister(&t0);                              /* 问列举壳 (`有哪些视频`)，见函数注释 */
    XjsAiStripTailAsk(&t0);                                  /* 句尾"还能找到吗"族 (表见上) */
    const std::wstring s = t0;
    /* 指代**上文那条路径** (`D:\X, 找出属于这个目录的视频`): `属于这个目录的` 这一截说的是
       前面已经解析出来的 @路径:, 不是名字也不是"再要一个目录" —— 剥掉后剩的才是真条件。
       判据必须看**进本子句之前** out 里真有 PATH, 或**残句自己就编得出 PATH**
       (`找出 "D:\X" 属于这个目录的视频` —— 路径与指代同句, 先行词就是残句里那颗);
       两者都没有就不猜 (单独一句 `属于这个目录的视频` 照旧红字)。残句自己读不懂时也不回落到
       原文那套假条件 —— 指代既然成立, 红字比 NAME[属于这个]+EXT[目录] 的恒空链诚实 */
    {
        std::wstring t = s;
        if (XjsAiStripPathRef(&t)) {
            bool priorPath = false;
            for (const auto& c : *out)
                if (c.dim == XQD_PATH) { priorPath = true; break; }
            std::vector<XjsNlAiCond> rc;
            if (!XjsAiParseClause(t, &rc, cx) || rc.empty()) return false;
            /* 前面没有路径可指 = 指代要么落在残句自己的路径上, 要么根本没有 (`该目录的视频`):
               残句编不出 PATH 就回假, 不许落成 NAME[属于这个] + EXT[目录] 的恒空假条件 */
            if (!priorPath) {
                bool selfPath = false;
                for (const auto& c : rc) if (c.dim == XQD_PATH) selfPath = true;
                if (!selfPath) return false;
            }
            for (const auto& c : rc) XjsAiPush(out, c);
            return true;
        }
    }
    /* 句首绝对路径在库里不存在 (`D:\新建文件夹里的视频` 而库里没有这个目录, 或 Z 盘根本没索引):
       用户不是在说一条搜得出的路径 —— 整子句红字报"路径不存在" (2026-11-05 用户口径)。
       不许回落成"整串当路径"的恒空胶囊, 也不许静默缩成整盘搜 (那等于换了用户要的范围)。
       判据与存在性切分档共用 `XjsAiAbsPathMissing` (这里走**顶闸形**: 不含"续段没落到"那一条 ——
       `D:\资料\视频` 的续段读得出条件, 要留给切分档拆两颗); 探针没注入/答不动时这一闸不进 */
    if (XjsAiAbsPathMissing(s, cx, NULL)) return false;
    /* 句首存在性路径先摘走 (切分档的 Ex 级入口, 判据见 XjsAiTryAbsPathProbe): 剩下的半句照常走 Ex。
       这道必须排在**元数据闸之前** —— 分组桥让位后, `重复` 这类词挂在元数据拒绝表里,
       整句会先被"没这一列"打死, 切分档永远轮不到 (2026-11-05 用户实锤
       `D:\...\软件里的重复文件` 整句红)。摘走路径后残句干净,
       分组/大小/时间各闸看到的都是没有路径头的半句。 -1 = 那一截路径库里没有/尾巴读不成条件
       (整子句红, 不再回落整串当路径; 兜递归支路) */
    {
        const int pr = XjsAiTryAbsPathProbe(s, out, cx);
        if (pr > 0) return true;
        if (pr < 0) return false;
    }
    /* 路径长度 (`路径长度大于100的文件`): 编成 ParentPath 的 LENGTH 正则；
       必须排在下面的“路径长度没有这一列”闸之前，否则能查的句子会被旧闸打死。 */
    if (XjsAiTryPathLength(s, out, cx)) return true;
    /* 路径的"长度/深度"库里没有 (`路径长度大于260的` 曾被拆成 PATH 正则 + 大小 260 字节两条胡说)。
       这道闸必须排在**摘"比哪一段"之前** —— 摘掉 `路径` 后剩下 `长度大于260的` 会被名称长度档
       认下来, 再把 target 翻回路径 = 看着成立的一条假条件。整句回假, 由 XjsAiNoDimName 报名字。
       否定式路径 (`除了桌面的路径长度大于50的文件`) 是反形闸自己分段的活, 不能在这里先打死。 */
    const bool negPathHead = s.rfind(L"除了", 0) == 0 || s.rfind(L"不在", 0) == 0 ||
                             s.rfind(L"不是", 0) == 0 || s.rfind(L"除", 0) == 0;
    if (!negPathHead && (s.find(L"路径长度") != std::wstring::npos || s.find(L"路径太深") != std::wstring::npos ||
        s.find(L"路径深度") != std::wstring::npos || s.find(L"路径最长") != std::wstring::npos ||
        s.find(L"路径最短") != std::wstring::npos)) return false;
    /* 层数 / 目录计数 (2026-11-04 引擎扩列): 引擎补了 Depth 与子项计数五列, 这里把它们当普通
       人话维度接住 (`第三层的文件夹` / `子文件数大于100的目录`)。**必须排在元数据闸与各档兜底
       之前** —— 以前这一族靠"库里没有这一列"整句回假, 而 `级` 会被评分档读成 Score>=N 假条件 */
    if (XjsAiTryIntDim(s, out, cx)) return true;
    /* `扩展名从A到Z` 一族: 引擎不给 Ext 排序 (与 `按扩展名排序` 红字同口径)。不拦的话段限定层
       摘掉 `扩展名`, 残句 `从A到Z` 被拆成 NAME[从]+PATH[A到Z] 两条假条件 (2026-10-24 实测) */
    if ((s.find(L"扩展名从") != std::wstring::npos || s.find(L"后缀从") != std::wstring::npos) &&
        s.find(L"到") != std::wstring::npos) return false;
    /* 分组查询族 (`重复文件` / `哪些目录最占地方`): 引擎没有"重复"这一列, 但能按列分组 ——
       必须在元数据闸**之前**跑, 否则 `重复` 挂在拒绝表里, 整句直接红字说"没这一列" */
    if (XjsAiTryGroupQuery(s, out, cx)) return true;
    /* 元数据维度 / 属性字母 / 裸时间动词 / 前+数量+量词: 判据与口径见 XjsAiClauseEntryRed
       (拦截点在解析之前, 什么都不消费, 失败说明报整句) */
    if (!negPathHead && XjsAiClauseEntryRed(s)) return false;
    /* 分类查询形状命中但名字不在分类词典 (`分类是报告`, 词典只有 文档/图片/…): 字面量读法
       = 替用户猜一个相近分类 —— 铁律"词典里没有的名字 = 红字" (2026-11-11 探针)。
       排除形 (`不属于文档分类`) 有自己的读法闸, 不进这道。判据见 XjsAiTypeQueryUnknown */
    if (XjsAiTypeQueryUnknown(s, cx.types)) return false;
    const size_t mark = out->size();
    std::wstring lead = s;
    int lseg = -1;
    if (XjsAiSegLead(lead, &lseg)) {
        if (XjsAiParseClauseGate(lead, out, cx) && XjsAiApplySeg(out, mark, lseg)) return true;
        out->resize(mark);                       /* 打头这条读法不通 = 退回原样, 半截条件不留 */
    }
    if (XjsAiParseClauseGate(s, out, cx)) {
        /* 原样读通了, 但**算子之前**站着一个段主语 (`文件名主名是readme` 把 `主名` 当字面量吞了 = 去搜
           "主名是readme"): 中文主语在算子前, 那一格的"某一段"是在说比哪一段, 不是要搜的文字。
           只在原样读出来的**就是名称条件**时才重读 —— `扩展名是pdf` / `扩展名不要jpg` 这些扩展名档
           本来认得 (且读得比段限定准), 不许被抢走。路径段也不参与 (`路径里的文件名包含中文` 原样是对的) */
        bool onlyName = out->size() > mark;
        for (size_t i = mark; onlyName && i < out->size(); i++)
            if ((*out)[i].dim != XQD_NAME) onlyName = false;
        if (onlyName) {
            std::wstring t = s;
            const int seg = XjsAiSegStrip(t, true, XjsAiCopulaAt(s));
            if (seg >= 0 && seg != XJS_SEG_PATH && t != s) {
                std::vector<XjsNlAiCond> nat(out->begin() + mark, out->end());
                out->resize(mark);
                if (XjsAiParseClauseGate(t, out, cx) && XjsAiApplySeg(out, mark, seg)) return true;
                out->resize(mark);                                       /* 失败支可能已推进半截, 先收干净再回原样那份 */
                out->insert(out->end(), nat.begin(), nat.end());   /* 重读不通 = 原样那份留着, 行为与今天一致 */
            }
        }
        return true;
    }
    /* 第一试失败时可能已经推进了半截条件 (失败支的既有行为 = 留住半截给"半句话"看), 先收回来 */
    std::vector<XjsNlAiCond> part(out->begin() + mark, out->end());
    out->resize(mark);
    std::wstring t = s;
    const int seg = XjsAiSegStrip(t);
    auto back = [&]() { out->insert(out->end(), part.begin(), part.end()); return false; };
    if (seg < 0) {
        /* 没有任何"比哪一段"的说法: 要么一字未改 (原样退回), 要么只摘掉了**所属短语**
           (`路径里的文件名包含中文` 的 `路径里的`) —— 剩下那截照常解析, 不记段号 */
        if (t == s) return back();
        if (!XjsAiParseClauseGate(t, out, cx)) return back();
        return true;
    }
    if (t == s) return back();
    if (XjsAiSegBareLabel(XjsNlTrim(t))) {
        if (!dangling) return back();                     /* 递归调用里不许当独立条件 */
        *dangling = seg;
        if (dangTxt && dangTxt->empty()) *dangTxt = s;
        return true;                                      /* 这一子句被限定词吃满了, 不产条件 */
    }
    if (!XjsAiParseClauseGate(t, out, cx)) return back();
    if (!XjsAiApplySeg(out, mark, seg)) return back();        /* 摘了限定却挂不到任何模式条件上 = 不认 */
    return true;
}
/* `五星评分的视频` / `高分评分的文件`: 定性词站在 `评分` 前面，评分档只认 `评分五星`。
   原位换成规范语序（等长，不改变后续切点/错误尾段），四种常见星级与高/低/满分族。 */
static std::wstring XjsAiScoreLabelSwap(const std::wstring& raw) {
    static const wchar_t* const QUAL[] = {
        L"五星级", L"四星级", L"三星级", L"二星级", L"一星级",
        L"五颗星", L"四颗星", L"三颗星", L"两颗星", L"一颗星",
        L"五星", L"四星", L"三星", L"二星", L"一星",
        L"5星", L"4星", L"3星", L"2星", L"1星",
        L"高分", L"低分", L"满分", L"中等", NULL
    };
    for (const wchar_t* const* q = QUAL; *q; q++) {
        const size_t qn = wcslen(*q);
        if (raw.size() <= qn) continue;
        if (raw.compare(0, qn, *q) != 0) continue;
        size_t at = qn;
        if (raw.compare(at, 2, L"评分") == 0) {
            return std::wstring(*q) + raw.substr(at + 2);
        }
        if (raw.compare(at, 2, L"分数") == 0) {
            return std::wstring(*q) + raw.substr(at + 2);
        }
    }
    return raw;
}
/* `大于一百M的视频` / `超过一百K的图片`: 中文数字 + 单字母 ASCII 单位紧贴 `的` 时,
   尾段切分器会把 M/K/G/T 当成独立的名称段 (`@大小:大于一百` + `@文件名:M`)，语义整个丢了。
   在子句入口把这一形补成双字母单位 (M→MB …)，仍走尺寸档同一张单位表；只认 `数字+字母+的`，
   不碰 `MB` 已写全的形，也不碰句尾裸 `M` (那句本来就能读)。 */
static std::wstring XjsAiNormSizeLiterals(const std::wstring& raw) {
    std::wstring s = raw;
    /* 尺寸非负，`总大小不为0` / `平均大小不等于0` 与 `>0` 同义；先折成既有
       `大于` 形，避免组行 HAVING 的 `!=` 新算子只在解析层成立、执行层却没人验。 */
    static const struct { const wchar_t* from; const wchar_t* to; } ZERO_NEG[] = {
        { L"总大小不等于0", L"总大小大于0" }, { L"总大小不为0", L"总大小大于0" },
        { L"总大小不等于零", L"总大小大于0" }, { L"总大小不为零", L"总大小大于0" },
        { L"平均大小不等于0", L"平均大小大于0" }, { L"平均大小不为0", L"平均大小大于0" },
        { L"平均大小不等于零", L"平均大小大于0" }, { L"平均大小不为零", L"平均大小大于0" },
        { NULL, NULL }
    };
    for (const auto* z = ZERO_NEG; z->from; z++) {
        size_t at;
        while ((at = s.find(z->from)) != std::wstring::npos)
            s.replace(at, wcslen(z->from), z->to);
    }
    for (size_t i = 1; i + 1 < s.size(); i++) {
        wchar_t u = s[i];
        if (u >= L'a' && u <= L'z') u = (wchar_t)(u - 32);
        if (u != L'M' && u != L'G' && u != L'K' && u != L'T') continue;
        if (s[i + 1] != L'的') continue;
        if (!iswdigit(s[i - 1]) && !XjsNlIsCnNum(s[i - 1])) continue;
        s.replace(i, 1, std::wstring(1, u) + L"B");
        i++;
    }
    return s;
}
bool XjsAiParseClause(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    /* 失败路径会以几十种切法重复喂同一段文字 (⑭ 归一化重试逐位开关 × 失败定位的逐前缀
       探测 × 各档切点扫描的前缀递归), 每次都是全链重跑 —— 语料实测一句失败可拖到百毫秒级。
       解析是纯函数 (只依赖 raw + 深度 + 词典), 这里做线程内 memo, 容量截断防膨胀。
       记的是 **out 的增量** (ParseClauseEx 失败也会留半截条件, 见上面 `part` 那条既有行为),
       命中时原样重放增量、失败/成功返回值一并复刻 —— 调用方看不出差别。
       键 = 深度 + **两份词典的内容指纹** (XjsAiCtx.vocabFp) + **时间字段开关** (cx.fields):
       任一不同, 结果就不同 (统计等档有 depth 闸; 触发词典会改认领, 分类词典会改 `分类是X`;
       分组默认维按开着的时间列挑 修改→创建→访问 —— fields 翻转后同一句必须重解,
       否则照旧维分组再被 XjsDimAvailable 判红字, 2026-11-05 自查)。 */
    struct Entry { int depth; size_t vocabFp; int fieldsMask; bool ok; std::vector<XjsNlAiCond> delta; };
    static thread_local std::map<std::wstring, Entry> memo;
    if (memo.size() > 8192) memo.clear();
    /* 空指针 = 默认可按修改时间分组 (同分组默认维分支 `!cx.fields || cx.fields->mtime`) */
    const int fmask = cx.fields ? ((cx.fields->mtime ? 1 : 0) | (cx.fields->ctime ? 2 : 0) |
                                   (cx.fields->atime ? 4 : 0)) : 1;
    {
        const auto it = memo.find(raw);
        if (it != memo.end() && it->second.depth == cx.depth &&
            it->second.vocabFp == cx.vocabFp && it->second.fieldsMask == fmask) {
            /* 增量必须**重放 XjsAiPush**, 不能直接 insert: 去重是按"当前 out 里有没有同一颗"
               现判的, 绕过它就等于把同一颗条件在链上放两遍 (跨子句去重也走 XjsAiPush,
               见那边那条纪律); CONTAIN/STAT 值的尾词清洗也在 Push 里, 且已经幂等 */
            for (const auto& c : it->second.delta) XjsAiPush(out, c);
            return it->second.ok;
        }
    }
    const size_t mark = out->size();
    const std::wstring pathRaw = XjsAiNegPathRewriteText(raw);
    const std::wstring parseRaw = XjsAiNormSizeLiterals(
        XjsAiScoreLabelSwap(pathRaw.empty() ? raw : pathRaw));
    const bool ok = XjsAiParseClauseEx(parseRaw, out, cx, NULL, NULL);
    memo[raw] = Entry{ cx.depth, cx.vocabFp, fmask, ok,
                       std::vector<XjsNlAiCond>(out->begin() + mark, out->end()) };
    return ok;
}
/* 方位同义词归一 (2026-10-21 用户实锤: `文件名前面是中文` 读不懂, 而 `文件名开头是中文` 认得)。
   规则表里每个特征都按 `X开头 / 开头是X / X开始 / 开头为X` 四形态配齐了 key (见 XJS_AI_NAME_RULES 那段
   注释), 再给每个 key 补一整套"前面"形 = 表长一倍还容易漏; **归一一次**就接上整族。
   `中间/里/中有` 不在表里 —— 那一族是"包含"语义 (不锚定), 归到 开头 会把意思改掉。
   只在原样读不懂之后启用 (步骤⑭), 所以字面量里真写着"前面"的句子 (`文件名是前面`) 一个字都不动 */
static std::wstring XjsAiNormPosWord(const std::wstring& s) {
    static const struct { const wchar_t* from, *to; } MAP[] = {
        { L"最前面", L"开头" }, { L"前面", L"开头" }, { L"前边", L"开头" }, { L"前头", L"开头" },
        { L"前部", L"开头" }, { L"前端", L"开头" },
        { L"最后面", L"结尾" }, { L"最后", L"结尾" }, { L"后面", L"结尾" }, { L"后边", L"结尾" },
        { L"后头", L"结尾" }, { L"后部", L"结尾" }, { L"后端", L"结尾" },
        { L"末尾", L"结尾" }, { L"尾部", L"结尾" }, { L"尾巴", L"结尾" },
        { L"末端", L"结尾" }, { NULL, NULL }
    };
    std::wstring t = s;
    for (const auto* m = MAP; m->from; m++) {
        const size_t fn = wcslen(m->from), tn = wcslen(m->to);
        for (size_t at = 0; (at = t.find(m->from, at)) != std::wstring::npos;) {
            /* 后面跟着数量/序数 (`最后一个` / `后面第3个`) = 在说"第几个", 不是方位 ——
               换成 开头/结尾 会被锚定成 `一个$` 这种假正则 (2026-10-24 语料实锤) */
            const wchar_t nx = (at + fn < t.size()) ? t[at + fn] : 0;
            static const wchar_t ORD[] = L"0123456789一二两三四五六七八九十百千第这那每几个";
            bool ord = false;
            for (const wchar_t* p = ORD; *p; p++) if (nx == *p) { ord = true; break; }
            if (ord) { at += fn; continue; }
            t.replace(at, fn, m->to);
            at += tn;
        }
    }
    return t;
}

/* `<方位词> + <否定词> + <特征>` → `<否定词> + <特征> + <方位词>`
   (`文件名开头不是数字` → `文件名不是数字开头`)。
   为什么: 规则层的取反只认"否定词紧跟标签"那一形, 方位词站到否定词前面就整句红字 ——
   `开头不是数字` / `开头没有数字` / `开头不包含数字` / `结尾不是数字` / `起始不是数字` /
   `末尾不是数字` 一族全读不懂, 而意思完全一样的 `不是数字开头` 一直认得 (2026-10-23 穷举)。
   同族基准 (产出一致): `文件名不是数字开头` `不是中文开头` `不是英文开头` `不是大写开头`
   `不是符号开头` `不包含数字开头` `不含数字开头` `没有数字开头`。
   与 `XjsAiNormPosWord` (`前面`→`开头`) 同一手法: 归一一次接上整族, 不给规则表补第二套 key。
   只在原样读不懂之后启用 (步骤⑭), 所以名字里真写着"开头不是"的句子一个字都不动。 */
static std::wstring XjsAiNormNegPos(const std::wstring& sIn) {
    static const wchar_t* const POS[] = { L"开头", L"开始", L"打头", L"起始",
                                          L"结尾", L"结束", L"收尾", L"末尾", NULL };
    static const wchar_t* const NEG[] = { L"不包含", L"不含有", L"不带有", L"不含",
                                          L"没有", L"不是", L"非", NULL };
    std::wstring s = XjsNlTrim(sIn);
    for (const wchar_t* const* p = POS; *p; p++) {
        const size_t pn = wcslen(*p);
        const size_t at = s.find(*p);
        if (at == std::wstring::npos) continue;
        std::wstring rest = XjsNlTrim(s.substr(at + pn));
        for (const wchar_t* const* q = NEG; *q; q++) {
            const size_t qn = wcslen(*q);
            if (rest.size() <= qn || _wcsnicmp(rest.c_str(), *q, qn) != 0) continue;
            std::wstring body = XjsNlTrim(rest.substr(qn));
            if (body.empty()) continue;
            return s.substr(0, at) + *q + body + *p;   /* 标签原样留在前面, 只把方位词挪到句尾 */
        }
    }
    return sIn;
}

/* 句尾的祈使/客套尾巴 (`音频都找出来` / `视频给我看看`): 与句首祈使同一族, 只是长在尾巴上。
   剥完必须还剩字 (整句就是祈使词 = 半句话)。**只在原样读不懂之后启用** (步骤⑭第 4 条道),
   名字里真写着这些字的句子 (`文件名包含找出来`) 原样能解析、一个字不动 (2026-10-24 真实语料
   `视频;音频都找出来` 第二段整句红字)。长词在前 (`都找出来` 先于 `找出来`) */
std::wstring XjsAiNormTailImp(const std::wstring& s) {
    static const wchar_t* const IMP[] = {
        /* `给我` + V出来 复合必须排在裸 `调出来/翻出来…` 之前: 单遍剥离只吃一个词,
           `把昨天下载的pdf给我调出来` 先被 `调出来` 吃掉就剩 `…给我` —— 尾上的 `给我`
           没人再剥, 值成了 NAME[pdf给我] 恒空正则 (2026-10-24 语料实锤) */
        L"给我调出来", L"给我翻出来", L"给我整出来", L"给我理出来", L"给我挑出来",
        L"给我捞出来", L"给我拎出来", L"给我拽出来", L"给我抠出来", L"给我拾掇出来", L"给我拣出来",
        L"给我找出来", L"给我拿出来", L"给我弄出来", L"给我列出来", L"给我显示出来",
        L"发给我",
        L"都找出来", L"找出来", L"都翻出来", L"翻出来", L"都挑出来", L"挑出来",
        /* 拿出来/弄出来 与 给我拿出来/给我弄出来 对称 (裸形缺它时 `音频都拿出来` 红 而
           `音频都找出来` 绿, 2026-10-29 对账补) */
        L"都拿出来", L"拿出来", L"都弄出来", L"弄出来",
        L"都调出来", L"调出来", L"调出",
        /* 裸形补齐 (2026-11-05 十亿语料普查: `把今天批注的报表归置出来` 一族红在尾巴上 ——
           `给我归置出来` 在上面排过, 裸形漏了; 拽/拎/拣/拾掇 同批。动词本体都在
           XJS_AI_TIME_VERBS 里, 尾巴表与它同轮同步)
           同批) */
        L"都归置出来", L"归置出来", L"都拽出来", L"拽出来",
        L"都拎出来", L"拎出来", L"都拣出来", L"拣出来",
        L"都拾掇出来", L"拾掇出来",
        L"给我看看", L"给我瞧瞧", L"先给我",   /* 给我列出来/给我显示出来 已在前排 (上面新块), 勿重复登记 */
        /* 句尾"叫人做动作"的客套与轻动词 (2026-11-03 十万句精度侧实锤): 片段 (⑫ 前缀递归、尾段
           拆出来的半句) 不走链路入口那一次剥壳, 于是 `今年年初下的电影帮我翻出来` 落
           NAME[电影帮我]、`E盘里的申请表看看` 落 NAME[申请表看看] = **恒空假字面量** (比红字更坏)。
           长词排在裸 `帮我/看看` 之前 (表序取第一个命中, `谁帮我` 排在 `帮我` 后面就永远轮不到);
           整段就是那一个词的 (`文件名是帮我`) 由上面的 `rest 非空` 守卫保住 —— 不碰取值 */
        L"谁帮我", L"谁给我", L"都看看", L"都瞧瞧", L"都翻翻", L"都找找", L"都查查",
        L"帮我", L"劳驾", L"拜托", L"看看", L"瞅瞅", L"瞧瞧", L"翻翻", L"找找", L"查查",
        L"一遍", L"一趟",
        /* 句尾的 `V一下 / V下` (2026-11-04 十万句按"读不懂的那几个字"排名: **432 行尾巴全是 `下`**)。
           这一族在**句首**表 `XJS_NL_LEAD` 里逐个登记过 (找一下/找下/查一下/查下/搜一下/搜下…)，
           句尾那张却没有 —— 于是 `下载文件夹里上周的安装包找一下` 明明是三颗成立的条件
           (路径+时间+扩展名)，被最后这两个字拖成整句红字，报出来的还是孤零零一个 `下`。
           长词排在短词前 (`找一下` 先于 `找下` 先于 `一下`)，与句首表同一条表序纪律；
           裸 `一下` 垫在最后。`排一下/列一下/数一下/统计一下` **不收** —— 那几族有自己的
           排序/统计动词表 (8103/4762 行)，在这里再认一遍就是第二张事实源。
           `看下` 只剥**尾巴**上的：句中 `我看了下雨天` 走不到这一层 (整句原样先试) */
        L"找一下", L"查一下", L"搜一下", L"看一下", L"瞧一下", L"瞅一下", L"翻一下",
        L"整一下", L"理一下", L"捞一下", L"调一下", L"筛一下",
        /* 语料里同一形状的另外几个动词 (432 行 `尾巴=下` 的实测分布: `…都给我列一下` 106 行、
           `…我要整理一下` 44 行、`…调出来一下` 26 行、`…排除一下/去掉一下/汇总一下/显示一下/
           收拾一下` 各若干)。`统计一下/数一下/排一下` **不登记在这里** —— 那三族有自己的
           统计/排序动词表 (4762/8103 行)，在这里再认一遍就是第二张事实源 */
        L"列一下", L"整理一下", L"收拾一下", L"显示一下", L"排除一下", L"去掉一下",
        L"汇总一下", L"找下", L"查下", L"搜下", L"看下", L"瞧下", L"瞅下", L"翻下",
        L"整下", L"理下", L"捞下", L"调下", L"筛下",
        L"一下儿", L"一下",
        L"都列出来", L"列出来", L"都显示出来", L"显示出来", L"给我",
        /* `帮我把最近三天开的发票理出来` 的 `理出来` (2026-10-24 语料: 缺它尾巴=[理出来]
           整句红字) —— 与 调出来/翻出来 同族的口语收尾 */
        L"都理出来", L"理出来", L"都整出来", L"整出来", L"都收拾出来", L"收拾出来",
        /* 口语捞取收尾 (百万句语料: `把昨天下载的视频捞出来` 尾巴=[捞出来] 整句红) */
        L"都捞出来", L"捞出来", L"都拎出来", L"拎出来", L"都拽出来", L"拽出来",
        L"都抠出来", L"抠出来", L"都拾掇出来", L"拾掇出来", L"都拣出来", L"拣出来",
        /* 疑问尾 (2026-10-30 十万句语料: `九十月份存的东西还能找到不` / `还能找到吗` 整族
           红字, 尾巴全是"还能不能找到"的口语问句) —— 剥掉后就是同一句检索 */
        L"还能找到不", L"还能找到吗", L"还能搜到不", L"还能搜到吗", L"还能找到么",
        L"找得到不", L"找得到吗", L"搜得到不", L"还在不在", L"还在吗", L"还有吗",
        /* `一季度的原图有没有` = "…, 有没有?" 的口语句尾, 与句首 看看有没有 同义 (2026-10-30
           语料配对实锤: `给我翻出来隔天的简历` 绿而 `…简历吧` 红、`…原图` 与 `…原图有没有`
           一对) —— 剥掉即同一句。注意只在**尾上**剥, 句中的 有没有 仍归疑问闸 */
        L"有没有",
        /* "它在哪儿" 的整族口语问句 (2026-10-30 用户实锤 `看一下我的简历在哪里` 之外,
           `我的简历放哪了` / `简历哪去了` / `简历在哪个文件夹` 全红字): 放的/存的/搁的
           与 哪 组合出来的一族, 长词在前。剥完必须还剩字 (整句就是问句 = 半句话) */
        L"放在哪个文件夹", L"放在哪个目录", L"放在哪个盘", L"放在哪里", L"放在哪儿", L"放在哪",
        L"保存在哪个文件夹", L"保存在哪个目录", L"保存在哪里", L"保存在哪儿", L"保存在哪",
        L"存在哪个文件夹", L"存在哪个目录", L"存在哪里", L"存在哪儿", L"存在哪",
        L"在哪个文件夹", L"在哪个目录", L"在哪个盘", L"在哪个位置", L"在什么位置",
        L"放哪里了", L"放哪儿了", L"放哪了", L"放哪里", L"放哪儿", L"放哪",
        L"存哪里了", L"存哪儿了", L"存哪了", L"存哪里", L"存哪儿", L"存哪",
        L"搁哪里了", L"搁哪儿了", L"搁哪了", L"搁哪儿", L"搁哪",
        L"去哪儿了", L"去哪里了", L"上哪儿了", L"上哪去了",
        L"在哪里呢", L"在哪儿呢", L"在哪呢",
        /* `简历哪去了` 的 哪+去 (中间可带 儿): 长短两个写法都得登记, 单遍剥离只吃一个词 */
        L"到哪去了", L"哪去了", L"哪儿去了", L"哪里去了",
        L"在哪里", L"在哪儿", L"在哪", NULL
    };
    std::wstring t = XjsNlTrim(s);
    for (;;) {   /* 循环剥: 祈使/疑问尾剥掉后常再露出语气词 (`…找出来吧` → `…找出来` → `…`),
                    语气词剥掉又可能再露出祈使 (`…哈` → `…翻出来`), 剥到不动为止 */
        const std::wstring before = t;
        t = XjsNlStripTailPleasure(t);
        bool hitAct = false;
        for (const wchar_t* const* p = IMP; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() > n && _wcsicmp(t.c_str() + t.size() - n, *p) == 0) {
                const std::wstring rest = XjsNlTrim(t.substr(0, t.size() - n));
                if (!rest.empty()) { t = rest; hitAct = true; break; }
            }
        }
        /* 真剥掉一个动作尾之后，尾巴上常再露出**一个弱连接字** —— `都给我列一下` 剥到 `…都`、
           `上周的也翻一下` 剥到 `…也` (2026-11-04 语料 158 行卡在这一步：条件部分全都成立，
           剩一个 `都` 谁也不认 = 整句红字)。两条守卫：① **只在上一趟真剥到词时**才续剥
           (裸句尾的 `都/也` 不动，`数量都在100以上` 这类不经过这里)；② 剥完必须还剩字
           (整句就是 `都` 一个字 = 半句话，不许吃空)。与既有 `都找出来` 那种**复合条目**同一条
           语义，但这一刀覆盖 都/也/还/又/全/就/再 与任意动作尾的乘积，不再逐条登记 */
        if (hitAct && t.size() > 1) {
            static const wchar_t* const WEAK[] = { L"都", L"也", L"还", L"又", L"全", L"就", L"再", NULL };
            for (const wchar_t* const* p = WEAK; *p; p++) {
                if (_wcsicmp(t.c_str() + t.size() - 1, *p) == 0) {
                    const std::wstring rest = XjsNlTrim(t.substr(0, t.size() - 1));
                    if (!rest.empty()) { t = rest; break; }
                }
            }
        }
        if (t == before) break;
    }
    return t;
}

/* `<方位前缀> + 的? + <文件名特征>` (`文件夹里的英文` / `文件夹中的数字`): **没有** `有/包含` 时
   才是纯方位 —— "这些文件里, 名字是英文的", 条件落在结果行自己的名字上 (先例 = `C盘里的英文`
   一直是 路径+名字特征)。带 `有/包含` 的 (`文件夹里面有英文`) 由包含档按"目录里存在这样的子项"
   接走 (引擎 db.match, 见 XjsAiContainCondOk), **本函数不碰** —— 两种读法结果集不一样, 不能混。
   闸门 = 剩下的正文**必须原样解析成文件名特征**(pin=正则); 编不出来 (`文件夹里的报告`) 或落到
   别的档 (`文件夹里的视频` → 扩展名) 就整条不接, 不猜。 */
static bool XjsAiTryLocativeName(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    const wchar_t* const* const MARK = XJS_AI_CONTAIN_MARK;   /* 与包含档同一张表 (只此一份) */
    std::wstring t = XjsNlTrim(raw);
    bool hadSubj = false;
    bool bareNoun = false;                              /* 摘到的最后一段是裸 `文件夹/目录` (没有方位字) */
    for (;;) {                                          /* 长词在前 = 贪心吃满 (`文件夹里面` 先于 `文件夹`) */
        bool cut = false;
        for (const wchar_t* const* p = XJS_AI_INNER_SUBJ; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() <= n || _wcsnicmp(t.c_str(), *p, n) != 0) continue;
            t = XjsNlTrim(t.substr(n));
            hadSubj = true;
            bareNoun = (_wcsicmp(*p, L"文件夹") == 0 || _wcsicmp(*p, L"目录") == 0);
            cut = true;
            break;
        }
        if (!cut) break;
    }
    if (!hadSubj) return false;
    if (!t.empty() && t[0] == L'的') t = XjsNlTrim(t.substr(1));
    for (const wchar_t* const* p = MARK; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() <= n || _wcsnicmp(t.c_str(), *p, n) != 0) continue;   /* 吃光整句 = 没有正文 */
        return false;                                   /* 带 `有/包含` = 包含档的话, 让给 ⑦ */
    }
    /* 裸 `文件夹/目录` 后面直接跟特征词 (`文件夹英文`) 不是话: 那种写法少了方位或 `有` */
    if (bareNoun) return false;
    if (t.empty()) return false;
    std::vector<XjsNlAiCond> one;
    if (!XjsAiParseClause(t, &one, cx.Next()) || one.empty()) return false;
    for (const auto& c : one)
        if (c.dim != XQD_NAME || c.pin != XMODE_REGEX) return false;       /* 只接"已知的名字特征词" */
    for (const auto& c : one) XjsAiPush(out, c);
    return true;
}

/* 裸名词尾巴的形状: 2..12 字、只由中文/字母/数字/空格/-/_ 组成、不含虚词/方位/类型/格式词。
   类型词与格式词各有自己的档 (扩展名/大小), 这里**必须**让位 —— 否则 `大于10M的文件夹` 会被
   收成"名字含 文件夹"的假条件 */
bool XjsAiBareNounShape(const std::wstring& noun) {
    if (noun.size() < 2 || noun.size() > 12) return false;
    static const wchar_t* const BAD[] = {
        L"的", L"了", L"吗", L"吧", L"呢", L"啊", L"和", L"或", L"与", L"及",
        L"里", L"中", L"内", L"上", L"下", L"前", L"后",
        L"文件", L"文件夹", L"目录", L"资料", L"东西", L"内容", L"正文",
        /* 模糊量词/计量语不是名字 (`C盘里上周新建的几个视频` 的 `几个` 曾落成
           NAME[几个] 假条件; `评分低于` 曾被当"前缀条件的裸名词尾巴") */
        L"几", L"些", L"大于", L"小于", L"高于", L"低于", L"超过", L"不到", L"等于",
        L"以上", L"以下", L"以内", L"之内", L"评分", L"分数", L"大小", L"尺寸", L"长度",
        L"数量", L"个数", L"排序", L"升序", L"降序", L"优先", L"左右", L"上下",
        NULL
    };
    for (const wchar_t* const* p = BAD; *p; p++)
        if (noun.find(*p) != std::wstring::npos) return false;
    /* 疑问词/指代量词残渣 (`图片都在哪些目录` 的 哪些 / `那些个文档` 的 那些个):
       在问问题或指代, 不是名字 —— 收成字面量是恒空假条件 (2026-11-03 审计) */
    if (XjsAiQuestionResidue(noun)) return false;
    static const wchar_t* const DEMON[] = { L"那些个", L"这些个", L"些许", L"某个", L"某些",
                                            L"某一天", L"某个时候", NULL };
    for (const wchar_t* const* p = DEMON; *p; p++)
        if (noun.find(*p) != std::wstring::npos) return false;
    /* 尾语气字不能整串当名字 (`稿子翻出来哈` 曾落成 NAME[稿子翻出来哈] 恒空正则 ——
       2026-10-30 语料配对: 无`哈`的那句是 NAME[稿子], 加个`哈`就成了脏值)。只看**结尾**
       不用 substring: `哈尔滨/哈希` 这类真名词不能误杀 */
    {
        static const wchar_t* const TAILP = L"吧呢吗啊哈呗啦哦噢哟嘛咯呀";
        if (noun.find_last_of(TAILP) == noun.size() - 1) return false;
        if (noun.find(L"出来") != std::wstring::npos) return false;   /* 尾祈使族 (找出来/翻出来…) */
    }
    for (const wchar_t ch : noun) {
        if (ch >= 0x80) continue;                            /* 中文按字收 */
        if (iswalnum(ch) || ch == L' ' || ch == L'-' || ch == L'_' || ch == L'+') continue;
        return false;
    }
    int td = -1;
    if (XjsNlTypeExpr(noun, &td)) return false;               /* 纯类型词归扩展名档 */
    if (!XjsNlExtSql("Ext", noun).empty()) return false;      /* 格式/分组词同理 */
    return true;
}
static bool XjsAiParseClausePositive(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    if (cx.depth > 6) return false;
    std::wstring s = XjsNlTrim(raw);
    if (s.empty()) return true;
    /* 整句的时间说法落在**未来** (`明年1月新建的` / `月底下载的` / `明年的照片`): 时间档已经把它
       判成"还没到"了, 这一层不许再降级成别的读法 —— 否则会拼出 `名字含"明年" + 创建时间:1月`
       这种自相矛盾的条件 (2026-11-04 复查实锤)。直接回假, 由失败说明报"这个时间还没到"。
       带名称/正文标签的句子不判: `文件名包含明年` 是在名字里搜那两个字, 不是时间条件 */
    if (cx.depth == 0 && XjsAiTimePendingClause(s)) {
        bool labeled = false;
        for (const wchar_t* const* p = XJS_AI_NAME_LABELS; *p && !labeled; p++)
            if (s.find(*p) != std::wstring::npos) labeled = true;
        for (const wchar_t* const* p = XJS_AI_CONTENT_LABELS; *p && !labeled; p++)
            if (s.find(*p) != std::wstring::npos) labeled = true;
        if (!labeled) return false;
    }
    /* 句尾挂连接词 = 半句话, 任何档都不该把它当成合法取值 */
    if (XjsAiEndsJoin(s)) return false;
    /* 句首挂连接词同理 (`和视频` / `视频,和文档` 的第二段): 那是上一段被逗号切开的半句话,
       当名字字面量收下就是 NAME[和] 这种恒空条件 (2026-11-04 复查)。
       判据收紧到"连接词 + 纯类型/格式词" —— `和号`(井号和号) 这类合法名字用同一个字开头,
       一概拦会把名称特征读法打掉 (矩阵 `和号` / `和号开头` 两条实锤) */
    {
        static const wchar_t* const JOIN_HEAD[] = {
            L"以及", L"和", L"与", L"及", L"、", L",", L"，", NULL };
        for (const wchar_t* const* p = JOIN_HEAD; *p; p++) {
            const size_t n = wcslen(*p);
            if (s.size() <= n || s.compare(0, n, *p) != 0) continue;
            const std::wstring rest = XjsNlTrim(s.substr(n));
            int jd = -1;
            if (!rest.empty() && (XjsNlTypeExpr(rest, &jd) || XjsNlExtKnownFormat(rest))) return false;
            break;
        }
    }
    /* `有没有X` 是**疑问** ("到底有没有"), 不是"0 个": 标记词 `有` 一剥就剩下 `没有X`, 会被否定表
       读成"正好 0 个", 语义整个反过来 (2026-10-22 实测 `有没有昨天下载的视频`)。
       收在链路最前一道 = 唯一入口, 各档不必各自防。
       **剥完句首客套再判** (2026-10-24): `看看有没有X` 的 `看看有没有` 是"找 X"的祈使 (LEAD 表
       整词), 原样整串含 `有没有` 就回假会把这句连同归一化重试一起拦死 —— 客套剥完还剩
       `有没有` 的才是真疑问 (`找有没有视频` 仍红字)。
       **句尾客套也先剥再判** (2026-11-11): `今天下载的视频有没有呢` 的 `有没有呢` 是句尾追问客套
       (与 好吗/行不行 同族, 剥掉即同一句检索), 不是 `有没有X` 那种真疑问。它站在句尾时先被
       XjsNlStripTailPleasure 剥掉, 闸就看不见 有没有 → 放行交给下游正常解析; 句首/句中的 有没有
       不是句尾客套, 剥不掉, 照旧拦 (口径不变) */
    {
        const std::wstring st = XjsNlTrim(XjsNlStripTailPleasure(XjsNlStripLeadPhrase(XjsNlScopeStrip(s))));
        const size_t q = st.find(L"有没有");
        if (q != std::wstring::npos && q > 0) {
            /* `在X里有没有Y` = "去X找找Y" (与句首 有没有 的祈使读法同一条), 不是纯疑问:
               前面那一截是路径/文件夹短语时放行, 交给路径档切一刀后递归 (那一层的句首 `有没有`
               由 LEAD 表剥)。`上周有没有下载的文件` 前面不是路径, 照旧红字 (2026-10-22 口径) */
            std::wstring pre = XjsNlTrim(st.substr(0, q));
            XjsNlStripLocShells(&pre, false);
            XjsNlAiCond pc;
            if (!XjsAiTryPath(pre, &pc)) return false;
        } else if (q != std::wstring::npos) {
            return false;
        }
    }
    /* 时长形状 (`30秒的视频` / `2小时的电影`) 在**链路入口**就回假: 让它走下去会被归一化剥掉尾 `的`
       再解读成"最近30秒"的时间窗, 而用户问的是时长 (2026-10-22 实测) */
    if (XjsAiDurationShape(s)) return false;
    /* 存在性切分 (`D:\视频\电影里的视频` / `D:\新建文件夹里的exe` / `D:\X 视频`):
       必须排在**整条正向链最前** (形状闸之后) —— 句首是绝对路径形状时, 探针 (索引库) 给出的边界
       比任何词表档都准: 词表档会把路径里的 `文件夹里` / `中心` 这类字当对象词/方位壳抢走
       (`D:\新建文件夹里的exe` 曾被 ④c 切成 NAME[路径含 D:\新建] 的假条件)。
       -1 = 那一截路径库里没有、或存在前缀之后的尾巴读不成条件 (整子句红, 2026-11-05 用户口径
       "库里没有的路径不许填进胶囊"; 判据与 Ex 顶闸同一份函数, 只差 onlyRed 那一条);
       0 = 不是这一档 (探针没注入/答不动), 原样落回词表链 */
    {
        const int pr = XjsAiTryAbsPathProbe(s, out, cx);
        if (pr > 0) return true;
        if (pr < 0) return false;
    }
    /* 来源壳/裸动词剥离 → **整句重入** (验真 R13): `相机里2024年3月扫描的归档` 剥完与用户
       直接打那句完全同义, 必须享受整句链的完整解析 —— 在子句内被多刀切分会撕出
       MTIME[2024年]+SCORE[3]+CTIME[月扫描的] 这种碎片。depth==0 才试 (嵌套碎片不重试,
       每片都试曾把失败路径拖成 4x = 231 超时实锤); 试优先, 不通落回原链。 */
    {
        /* 只在 SrcHead/BareVerbHead 真剥了东西时才重试 —— ScopeStrip/LeadPhrase 链内
           NormHead 本来就会做, 因它们触发的重试是白花 (381 超时实锤) */
        std::wstring stripped = s;
        const bool srcChanged = XjsAiStripSrcHead(&stripped);
        const bool verbChanged = XjsAiStripBareVerbHead(&stripped);
        /* 剥完只剩一个**光秃秃的类型/格式词** (`微信收到的文件` → `文件`, `找一下我录制的视频`
           → `视频`): 被剥掉的那一截是用户唯一的限定 (来源 / 动作), 剥掉就成"搜全部这一类" ——
           静默换义, 比红字坏得多。这一路不认, 让原句照旧读不懂, 由触发词典认领 (② 整段/定语壳)
           或红字接手 (2026-11-04 复查: 教过的词因此永远轮不到认领, 6 条断言一直红) */
        int bareDir = -1;
        const bool bareType = !stripped.empty() &&
                              (XjsNlTypeExpr(stripped, &bareDir) ||
                               (!XjsNlExtSql("Ext", stripped).empty() &&
                                !XjsAiExtNoop(stripped, XjsNlExtSql("Ext", stripped))));
        if (cx.depth == 0 && (srcChanged || verbChanged) && !stripped.empty() && !bareType) {
            std::vector<XjsNlAiCond> rc;
            if (XjsNlAiSplit(stripped, &rc, NULL, NULL, cx.types, cx.dict, cx.fields) && !rc.empty()) {
                /* 再验一次重试的**结果**: 递归那一层可能又剥一次 (`微信` → `收到的文件` → `文件`),
                   最后只剩一颗泛类型条件 = 用户的来源/动作条件被一路剥光。这种"降级成搜全部"的
                   结果不收, 整句照旧读不懂 (词典认领/红字比静默换义诚实) */
                bool onlyBare = true;
                for (const auto& e : rc) {
                    int bd = -1;
                    const bool bare = !e.value.empty() &&
                                      (XjsNlTypeExpr(e.value, &bd) ||
                                       !XjsNlExtSql("Ext", e.value).empty());
                    if (!bare) { onlyBare = false; break; }
                }
                if (!onlyBare) {
                    for (const auto& e : rc) XjsAiPush(out, e);
                    return true;
                }
            }
        }
    }
    /* 关联壳: 标记词自带主题语义, 必须在名词尾档之前认领 —— `和账单相关的电影` 的 电影
       会被名词尾档吞掉, 扩展名条件静默丢失 (验真实锤)。标签头不在这条路 */
    {
        std::wstring rs = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(s)));
        static const wchar_t* const LABELHEAD[] = {
            L"文件名", L"名字", L"名称", L"内容", L"正文", L"标题", NULL };
        bool labeled = false;
        for (const wchar_t* const* p = LABELHEAD; *p; p++)
            if (rs.compare(0, wcslen(*p), *p) == 0) { labeled = true; break; }
        if (!labeled && XjsAiTryRelatedName(rs, out, cx)) return true;
    }
    /* 对象词+里 (文章里超过5M的 / 归档里有排班): 分组词落 EXT, 里 后照常拆 */
    if (XjsAiTryTypeLocHead(s, out, cx)) return true;
    /* {对象}是{属性词}的 (字体是压缩的): 归属壳拆 属性+扩展名 两颗 */
    if (XjsAiTryAttrIsClause(s, out)) return true;
    /* 正文条件不能套在目录上 (`内容包含TODO的文件夹`): 目录没有正文, 包含档也不支持
       子项正文条件 —— 这一类必须红字, 不许退化成"文件名含 TODO的文件夹"或字面量正则 */
    {
        std::wstring t = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(s)));
        bool contentLabel = false;
        for (const wchar_t* const* p = XJS_AI_CONTENT_LABELS; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0) { contentLabel = true; break; }
        }
        if (contentLabel) {
            size_t ts = 0;
            int d = 0;
            if (XjsNlTypeTail(t, &ts, &d) && ts > 0 && d != 0) return false;
        }
        /* `内容是空的文件` / `正文为空`: 引擎没有"正文为空"谓词, 字面量路径会把 `空` 当
           检索词 (变成"正文含『空』字", 意思反了) —— 红字, 不静默换义 (2026-10-23 语料) */
        if (contentLabel) {
            std::wstring b = t;
            for (const wchar_t* const* p = XJS_AI_CONTENT_LABELS; *p; p++) {
                const size_t n = wcslen(*p);
                if (b.size() > n && _wcsnicmp(b.c_str(), *p, n) == 0) { b = XjsNlTrim(b.substr(n)); break; }
            }
            while (!b.empty() && (b[0] == L'是' || b[0] == L'为')) b = XjsNlTrim(b.substr(1));
            static const wchar_t* const CEMPTY[] = { L"空的", L"空", L"没有内容", L"无内容", L"没内容", NULL };
            for (const wchar_t* const* e = CEMPTY; *e; e++) {
                const size_t en = wcslen(*e);
                if (b.compare(0, en, *e) != 0) continue;
                std::wstring rest = XjsNlTrim(b.substr(en));
                while (!rest.empty() && rest.back() == L'的') rest.pop_back();
                rest = XjsNlTrim(rest);
                if (rest.empty() || rest == L"文件" || rest == L"文档") return false;
            }
        }
    }
    /* 分类档 (`分类是文档` / `文档分类的文件` / `不属于文档分类`): 点名宿主筛选器词典里的那一类。
       挂在**链路内**而不是入口那一层 —— `C盘` / `回收站里` 这种前缀是链路内部剥掉再递归进来的,
       词典随上下文一起走, 于是 `C盘分类是文档` 也认得出 (2026-10-23 实锤后改的接线) */
    {
        std::vector<XjsNlAiCond> tc;
        if (XjsAiTryTypeClause(s, &tc, cx)) {
            for (const auto& c : tc) XjsAiPush(out, c);
            return true;
        }
    }
    /* 空目录 + 正选内容条件 = 自相矛盾 (`只有文件的空文件夹`: 空 = 文件 0 个, 同一句又说
       文件 ≥1) → 恒空集。宁可红字也不生成两颗互相矛盾的条件 (2026-10-20 审计)。
       只在该形状出现时才算 (尾是目录类型词 + 头以空词收尾), 不给普通句子加开销。 */
    {
        size_t ts2 = 0;
        int d2 = 0;
        if (XjsNlTypeTail(s, &ts2, &d2) && ts2 > 0 && d2 == 1) {
            std::wstring head = XjsNlTrim(s.substr(0, ts2));
            if (!head.empty() && head.back() == L'的') head.pop_back();
            XjsAiNormFolderHead(&head);
            /* 与空目录档共用同一张词表 (别在这里再抄一份短表) */
            for (const wchar_t* const* p = XJS_AI_EMPTY_WORDS; *p; p++) {
                const size_t n = wcslen(*p);
                if (head.size() <= n) continue;
                if (_wcsicmp(head.c_str() + head.size() - n, *p) != 0) continue;
                const std::wstring prefix = XjsNlTrim(head.substr(0, head.size() - n));
                if (prefix.empty()) continue;
                /* `只有文件的空文件夹` = 只有 X ∧ 空 = 恒空: 两种写法各验一次
                   (`只有文件的` 与剥掉尾 `的` 的 `只有文件`) */
                {
                    std::wstring pv = prefix, vv;
                    while (!pv.empty() && pv.back() == L'的') pv.pop_back();
                    if (XjsAiOnlyValue(prefix, &vv) || XjsAiOnlyValue(XjsNlTrim(pv), &vv)) return false;
                }
                std::vector<XjsNlAiCond> pre;
                if (!XjsAiParseClause(prefix, &pre, cx.Next()) || pre.empty()) continue;
                /* 只有**正选**内容 (`只有文件`) 才与"空"互斥; 否定式 (`没有文件` /
                   `没有子文件夹` = 每类 0 个) 与"空"是同一句话的两种说法, 不矛盾 ——
                   `没有文件的空文件夹` 应落 空目录, 不许跟着 `只有文件的空文件夹` 一起红字
                   (2026-10-20 审计) */
                for (const auto& e : pre) {
                    if (e.dim != XQD_CONTAIN) continue;
                    std::vector<XjsNlContainPart> ps;
                    bool allNeg = XjsNlContainParts(e.value, &ps) && !ps.empty();
                    for (const auto& 条件 : ps) if (条件.cmp != 3) allNeg = false;
                    if (!allNeg) return false;
                }
                break;
            }
        }
    }
    /* 只有大小标签没有取值 (`大小` / `体积`): 不许被尾段修饰词拆成 大 + 小 两条矛盾条件
       (2026-10-21 矩阵实锤 `大小` → SIZE 大 + SIZE 小, 恒空) */
    {
        static const wchar_t* const BARE[] = {
            L"大小", L"体积", L"尺寸", L"文件大小", L"文件体积", L"文件尺寸", NULL
        };
        for (const wchar_t* const* p = BARE; *p; p++)
            if (_wcsicmp(s.c_str(), *p) == 0) return false;
    }
    XjsNlAiCond c;
    /* ① 整句时间 (时间解析器自己认得 `…下载的` / `…下载的文件` 这类尾缀)。
       时间档对 `…下载的文件` 是**整串吞下** (文件→IsDir), 句尾客套 (`今天下载的文件有没有呢` /
       `…好吗`) 会被一并吸进 value 且首试即成功 —— 尾剥归一化 (步骤⑭) 只在读不懂后才跑, 轮不到它。
       扩展名那条路 (视频) 走切分天然剥了尾, 两档要一致: 喂时间档前先剥句尾客套。
       只剥客套尾不碰名字字面量: 走到①的本就是时间形状, `文件名包含好吗` 这类根本到不了这里 */
    const std::wstring sTime = XjsNlStripTailPleasure(s);
    {
        /* ①-类型尾收口 (2026-11-13 用户口径): 尾上挂着类型词 (`昨天修改的文件`) 时, 时间颗只许
           吃剥掉类型尾的余段 (时间核本来吃的就是这一截), 类型另出 `@分类:` 颗 —— 整串喂进去会
           把 `AND IsDir = 0` 折进时间 SQL (替分类档做主 = 越界)。剥后时间档不认 = 落回原链
           (整串 TryTime 不再试: 它认领的唯一方式就是把类型词折进 IsDir, 正是要收口的那条)。 */
        std::wstring head, typeVal;
        if (XjsAiTypeTailSplit(sTime, &head, &typeVal)) {
            XjsNlAiCond tc;
            if (XjsAiTryTime(head, &tc)) {
                XjsAiPush(out, tc);
                if (!typeVal.empty()) {
                    XjsNlAiCond ty;
                    ty.dim = XQD_TYPE;
                    ty.value = typeVal;
                    ty.pin = -1;
                    XjsAiPush(out, ty);
                }
                XjsNlAiCond ve;
                if (XjsAiTimeVerbNounExt(head, &ve, cx)) XjsAiPush(out, ve);
                return true;
            }
        } else if (XjsAiTryTime(sTime, &c)) {
            XjsAiPush(out, c);
            /* ①a 尾上既是时间动词又是一类文件的叫法 (`昨天的截图` / `上周的录像`):
               整句时间把它吞了, 得把那颗扩展名补回来 (判据见 XjsAiTimeVerbNounExt) */
            XjsNlAiCond ve;
            if (XjsAiTimeVerbNounExt(sTime, &ve, cx)) XjsAiPush(out, ve);
            return true;
        }
    }
    /* ①b 钟点区间形状但时间档没认 (= 反序/半句): 红字, 不许往评分档掉 (见 XjsAiClockRangeLike) */
    if (XjsAiClockRangeLike(s)) return false;
    /* ①c 日期字面量形状但时间档没认 (= 日历上不存在的日子): 红字, 不许被尺寸/时间档拆碎
       成两条假条件 (见 XjsAiDateLitLike) */
    if (XjsAiDateLitLike(s)) return false;
    /* ② 整句排序 (`按大小排序` / `以修改时间倒序`): 排在大小/评分前 —— `大小` 两字在尺寸档里
       是模糊档位词根, 让它先认领会把"按大小排序"读成尺寸条件 */
    if (XjsAiTrySort(s, &c)) { XjsAiPush(out, c); return true; }
    /* ②a2 大小不限 (`大小不限的文件`): 必须排在大小/评分与尾段修饰词前 (见 XjsAiTrySizeAny)。
       只写"大小不限"没有对象 = 红字, 不许被 ⑬ 拆成 大 + 小 两条矛盾尺寸 */
    {
        bool sizeAny = false;
        if (XjsAiTrySizeAny(s, out, &sizeAny)) return true;
        if (sizeAny) return false;
    }
    /* ②a3 统计 (`统计一下文件最多的文件夹` / `文件最多的文件夹` / `数一下视频`):
       必须排在 ②b~②d 那几档目录形状之前 —— 它们吃的都是"目录里有什么/有几个", 而这句说的是
       "数出几个、谁数得多", 让位给它们只会拿到一条不含列的包含 (排不起来)。
       判据很窄: 句首真站着统计动词, 或 尾上的目录类型词前面真站着 最多/最少 */
    bool statBlocked = false;
    if (XjsAiTryStat(s, out, cx, &statBlocked)) return true;
    /* 句子是统计形状、却没留下可数的主体 (`统计数量最多的文件夹`): 到此为止 = 红字报整句 */
    if (statBlocked) return false;
    /* ②b 空文件夹 (`空的文件夹` / `啥样没有的文件夹`): 必须排在大小档前 —— 尺寸档把 `空`
       当"0 字节", 拿去筛文件夹恒真 (目录大小本来就是 0), 用户要的是"没有子项" */
    if (XjsAiTryEmptyFolder(s, out, cx)) return true;
    /* ②b2 空词夹在目录短语里但 ②b 没认领 (`只有空文件夹的文件夹` / `空文件夹的文件夹`):
       要的是"只装空子目录"这类**嵌套谓词**, 搜索表达不了 → 红字。放在这里是因为
       ②c/②c2/②c3/②d 都会把这几个字拆成一条看着成立、实则恒真/恒空的条件:
       尺寸档把 `空` 读成 `Size = 0` (目录大小恒 0 → 恒真)。 */
    if (XjsAiEmptyDirHeadLeak(s)) return false;
    /* ②b3 排他前缀 + 非类型内容 (`只有视频的文件夹` / `仅含有图片的文件夹`): 表达不了
       "别无他物" → 红字, 不许被下游归一化重试静默放宽成"里面有视频" */
    if (XjsAiOnlyDirHeadLeak(s)) return false;
    /* ②c 目录内容形态 (`只有文件的文件夹` / `只有文件或者目录的文件夹`): 必须排在
       大小/包含外层之前 —— 否则会被扩展名档读成"文件 + 文件夹"两个互斥条件 */
    if (XjsAiTryFolderOnly(s, out)) return true;
    /* ②c2 两样都有 (`既有文件又有目录的文件夹` / `文件+目录的文件夹`) */
    if (XjsAiTryFolderBoth(s, out, cx)) return true;
    /* ②c3 外层目录 + 单一格式 (`视频的文件夹` / `程序或者压缩包的文件夹`): 格式头不是
       "一个子项既是视频又是目录", 应落包含; 必须排在尾段扩展名前 */
    if (XjsAiTryFolderFormat(s, out, cx)) return true;
    /* ②d 外层目录 + 个数/否定 (`5个视频以上的文件夹` / `500文件的文件夹` / `没有视频的文件夹`):
       必须排在**大小档前** —— `500文件的文件夹` 会被尺寸档读成"500 字节的文件夹" (目录大小
       恒 0, 恒真), 计数条件丢掉; 本档只接带显式个数或否定式的说法, `大于100M的文件夹`
       (没有个数) 仍原样交给大小档。必须排在路径/扩展名尾段前 (见原位置注释)。 */
    if (XjsAiTryContainOuter(s, out, cx)) return true;
    /* ②e 裸确数计数 (`2个视频` / `500文件`): 没有外层目录可挂靠时也落 @包含 (父子关联),
       剥掉数字就成了"全部视频", `500文件` 还会被尺寸档读成 500 字节 —— 不许漏到后面。
       必须排在大小档前 (见 XjsAiBareExactCount), 但排在 ②d 之后 (`2个视频的文件夹` 要能落包含)。 */
    /* 裸计数 = 按目录内容筛 (`2个视频` / `5个及以上视频` / `文件数量为0` → `@包含:`):
       @包含 本来就是父子关联, 没有外层目录词时它筛的是"装着这些子项的目录"
       (2026-10-21 用户实测口径; 早前"裸计数红字"的边界作废) */
    /* 裸计数短语 (`视频5个以上` / `文件数量为0`): 每段都带显式个数/否定、主体能独立成立,
       → 一颗 @包含 (筛"装着这些子项的目录"); 无个数的半句仍红字 */
    /* 约数前缀 (`快一百个文件` / `差不多五十张图片`): 计数入口的形状闸看的是**原串**,
       约数词打头进不去 —— 剥掉约数再验形状; 值仍是原话 (宿主侧 CountAtHead 同样剥,
       两边一致), 阈值取那个数 (2026-10-24 语料) */
    std::wstring sApx = s;
    {
        static const wchar_t* const APX[] = { L"差不多", L"将近", L"大概", L"大约", L"快", L"约", NULL };
        for (;;) {
            bool cut = false;
            for (const wchar_t* const* p = APX; *p; p++) {
                const size_t n2 = wcslen(*p);
                if (sApx.size() > n2 && sApx.compare(0, n2, *p) == 0) { sApx.erase(0, n2); cut = true; break; }
            }
            if (!cut) break;
        }
    }
    bool bareCount = XjsAiBareExactCount(sApx) || XjsAiBareRangeOk(sApx) ||
                     XjsAiBareExactCount(s) || XjsAiBareRangeOk(s);
    /* 主体在前、算子居中 (`文件超过100个` / `视频不少于3个` / `文件数量大于100`):
       首字既不是数字也不是算子, 早前的"首字=数字/算子"判据接不住; 主体自己得是条件 */
    if (!bareCount) {
        std::wstring subj;
        if (XjsNlContainOpMiddle(s, &subj) && XjsNlAiHeadOk(subj)) bareCount = true;
    }
    /* 句尾否定 (`一个文件都没有` / `连一个视频都没有`) = 这一类 0 个:
       与裸确数同一颗 @包含 (文档第五轮口径; 早前只有宿主 @包含 能编, @一句话 入口漏了) */
    if (!bareCount && XjsNlContainTrailingNeg(s)) {
        std::vector<XjsNlContainPart> ps;
        if (XjsNlContainParts(s, &ps) && !ps.empty()) {
            bool allZero = true;
            for (const auto& p : ps)
                if (p.cmp != 3 || p.n != 0 || p.subject.empty() || !XjsNlAiHeadOk(p.subject)) {
                    allZero = false; break;
                }
            bareCount = allZero;
        }
    }
    if (!bareCount) {
        /* 只认**明确的计数形状**, 不拿"含有量词"当判据 (否则 `一个月内` / `几十MB的文档`
           也会被当成裸计数) */
        static const wchar_t* const OPHEAD[] = {
            L"不少于", L"不低于", L"至少", L"最少", L"起码", L"不超过", L"不多于", L"至多",
            L"最多", L"少于", L"不到", L"小于", L"超过", L"多于", L"大于", L"不止",
            L"正好", L"恰好", L"刚好", L"只有", L"仅有", L"仅仅", L"仅", NULL
        };
        static const wchar_t* const QUALTAIL[] = {
            L"及以上", L"及以内", L"以上", L"以内", L"以下", L"之内", NULL
        };
        bool shape = false;
        for (const wchar_t* const* p = OPHEAD; *p; p++)
            if (s.compare(0, wcslen(*p), *p) == 0) { shape = true; break; }
        if (!shape) {
            /* `文件数量为0` / `个数等于零` */
            static const wchar_t* const LABEL[] = { L"数量", L"个数", L"数目", L"条数", L"项数", NULL };
            for (const wchar_t* const* l = LABEL; *l && !shape; l++) {
                const size_t at = s.find(*l);
                if (at == std::wstring::npos || at == 0) continue;
                std::wstring tail = XjsNlTrim(s.substr(at + wcslen(*l)));
                if (!tail.empty() && (tail[0] == L'为' || tail[0] == L'是' || tail[0] == L'=')) tail = XjsNlTrim(tail.substr(1));
                else if (tail.compare(0, 2, L"等于") == 0) tail = XjsNlTrim(tail.substr(2));
                else continue;
                if (tail == L"0" || tail == L"零") shape = true;
            }
        }
        if (!shape) {
            for (const wchar_t* const* q = QUALTAIL; *q; q++) {
                const size_t qn = wcslen(*q);
                if (s.size() <= qn || _wcsicmp(s.c_str() + s.size() - qn, *q) != 0) continue;
                const std::wstring body = XjsNlTrim(s.substr(0, s.size() - qn));
                static const wchar_t* const UNIT[] = { L"个", L"份", L"张", L"部", L"首", L"集", L"篇", L"本", L"条", L"款" };
                for (size_t i = 0; i < sizeof(UNIT) / sizeof(UNIT[0]); i++) {
                    const size_t un = wcslen(UNIT[i]);
                    if (body.size() > un && _wcsicmp(body.c_str() + body.size() - un, UNIT[i]) == 0) {
                        std::wstring num = body.substr(0, body.size() - un);
                        size_t k = num.size();
                        while (k > 0 && (iswdigit(num[k - 1]) || XjsNlIsCnNum(num[k - 1]))) k--;
                        if (k < num.size()) { shape = true; break; }
                    }
                }
                if (shape) break;
            }
        }
        if (shape) {
            std::vector<XjsNlContainPart> bps;
            if (XjsNlContainParts(s, &bps) && !bps.empty()) {
                bareCount = true;
                for (const auto& bp : bps)
                    if (bp.cmp == 0 || bp.subject.empty() || !XjsNlAiHeadOk(bp.subject)) { bareCount = false; break; }
            }
        }
    }
    if (bareCount) {
        /* 主体是**裸尺寸短语** (`两个半G` 的主体 `半G`): 那是在报大小不是在数子项 ——
           收成包含会变成"装着 2 个 ≥0.5G 子项的目录" (静默换义), 让给整句尺寸档
           (2026-10-24 语料: `两个半G` 曾出 CONTAIN{半G;n=2})。带比较语/类型词的
           (`100M以上的` / `10M的视频`) 是子项条件, 照旧算计数 */
        std::vector<XjsNlContainPart> szps;
        bool bareSizeSubj = false;
        if (XjsNlContainParts(s, &szps) && !szps.empty()) {
            bareSizeSubj = true;
            for (const auto& p : szps) {
                const std::wstring subj = XjsNlTrim(p.subject);
                bool isSize = !subj.empty() && !XjsNlSizeSql("Size", subj).empty();
                if (isSize) {
                    static const wchar_t* const OP[] = {
                        L"大于", L"小于", L"超过", L"不到", L"多于", L"少于", L"等于",
                        L"以上", L"以下", L"以内", L"之内", L"至少", L"最多", L"最少", NULL };
                    for (const wchar_t* const* q = OP; *q && isSize; q++)   /* 哨兵是 *q 不是 q —— q 永不为空 */
                        if (subj.find(*q) != std::wstring::npos) isSize = false;
                    int td = -1;
                    if (XjsNlTypeExpr(subj, &td) || !XjsNlExtSql("Ext", subj).empty()) isSize = false;
                }
                if (!isSize) { bareSizeSubj = false; break; }
            }
        }
        if (!bareSizeSubj) {
            XjsNlAiCond bc;
            bc.dim = XQD_CONTAIN;
            bc.value = s;
            bc.pin = -1;
            XjsAiPush(out, bc);
            return true;
        }
    }
    /* ③ 整句大小/评分 (`大文件` / `大于100M`): 必须排在扩展名前 —— 否则 `大文件` 会被
       扩展名档的"文件"类型词接走, 大小条件丢掉 */
    {
        /* ③-类型尾收口 (2026-11-13 用户口径): `大于100M的文件` 的时间/大小颗不许把类型词
           折进 SQL 的 `AND IsDir = 0`, 类型另出 `@分类:` 颗。剥后大小/评分档不认 = 落回原链
           (整串 TrySizeScore 不再试, 理由同 ①-类型尾收口)。 */
        std::wstring head, typeVal;
        if (XjsAiTypeTailSplit(s, &head, &typeVal)) {
            XjsNlAiCond c3;
            if (XjsAiTrySizeScore(head, &c3)) {
                XjsAiPush(out, c3);
                if (!typeVal.empty()) {
                    XjsNlAiCond ty;
                    ty.dim = XQD_TYPE;
                    ty.value = typeVal;
                    ty.pin = -1;
                    XjsAiPush(out, ty);
                }
                return true;
            }
        } else if (XjsAiTrySizeScore(s, &c)) { XjsAiPush(out, c); return true; }
    }
    /* ④ 两段前置算子的尺寸 (`大于1G小于2G`) */
    if (XjsAiTrySizeTwo(s, out, cx)) return true;
    /* ④b 方位前缀 + 名字特征 (`文件夹里面有英文文件名的` / `里面有数字`): 方位当方位读,
       不接就当没这一支 (见 XjsAiTryLocativeName)。排在 ⑤ 之前 = 抢在"包含形状"的红字前 */
    if (XjsAiTryLocativeName(s, out, cx)) return true;
    /* ⑤ 文件名特征 (规则层与文件内容共用; 多特征 = 多条 AND 条件)。
       **包含形状的子句跳过这两层**: `里面有英文` 若让特征层先跑, `里面`+`有` 是虚词表里的词,
       会被吃干净 → 静默变成"名字含英文"(错档)。形状成立时只允许 ⑦ 包含档来解释, 编不出就红字 */
    /* `文件名有后缀` / `有扩展名` / `带后缀` (= 名字里有点): 否则会被 ⑦ 包含档读成
       "名字含 后缀 二字" 的恒空字面量 (2026-12-03 语料)。只认**名称标签 + 整 phrase**,
       `文件名是后缀`(真要搜"后缀"两字) 与 `有后缀.txt的`(扩展名标签形) 都不进这里 */
    {
        std::wstring t = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(s)));
        bool named = false;
        for (const wchar_t* const* p = XJS_AI_NAME_LABELS; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0) {
                t = XjsNlTrim(t.substr(n));
                named = true;
                break;
            }
        }
        if (named) {
            while (!t.empty() && t.back() == L'的') t.pop_back();
            t = XjsNlTrim(t);
            static const wchar_t* const HASEXT[] = {
                L"有后缀", L"有扩展名", L"带后缀", L"带扩展名",
                L"含有后缀", L"含有扩展名", L"包含后缀", L"包含扩展名", NULL };
            for (const wchar_t* const* p = HASEXT; *p; p++) {
                if (t != *p) continue;
                XjsNlAiCond hc;
                hc.dim = XQD_NAME;
                /* “有扩展名” = 最后一个点后面还有字符；裸 `[.]` 会把 `abc.` 也算成有扩展名。
                   与 `主文件名和扩展名都不是空的` 的扩展名侧同一条口径。 */
                hc.value = L"\\.[^.]+$";
                hc.pin = XMODE_REGEX;
                XjsAiPush(out, hc);
                return true;
            }
        }
    }
    const bool containShape = XjsAiContainShape(s);
    /* ④c `在X文件夹里` → 路径含 X (排在名字特征前: 这一句里没有名字标签, 让给 ⑤ 只会读不懂) */
    if (!containShape && XjsAiTryFolderIn(s, out, cx)) return true;
    if (!containShape && XjsAiTextFeatures(s, XJS_AI_NAME_LABELS, XQD_NAME, out)) return true;
    /* ⑥ 文件内容特征 (同一规则层, 换标签/档位: `内容包含中文`) */
    if (!containShape && XjsAiTextFeatures(s, XJS_AI_CONTENT_LABELS, XQD_CONTENT, out)) return true;
    /* ⑦ 包含 (`里面有视频` / `下面有压缩包`): 排在特征层之后 (见 XjsAiTryContain) */
    bool containBlocked = false;
    if (XjsAiTryContain(s, &c, cx, &containBlocked)) { XjsAiPush(out, c); return true; }
    /* 句子是"里面有什么"的形状、但子项条件编不出来 (`里面有英文`): 到此为止 = 红字。
       放它往下走会被特征层吃掉 `里面` 这个虚词, 静默变成"这一行的名字含英文" (错档) */
    if (containBlocked) return false;
    /* ⑥b 空格后面站着**集数** (`上周下的视频 EP12` / `下载的视频 第5集`): 扩展名档里空格是
       "格式 + 后缀"的写法 (`图片 pdf` = 图片类且后缀 pdf)，但 `EP12` 不是后缀、是第几集 ——
       不先切这一刀会被吞成**一个**扩展名值 (`视频 EP12`) = 恒空且不红字 (2026-11-01 用户实锤)。
       判据 = 尾截自己恰好是一条集数写法 (XjsAiEpisodeRe)，且前截能独立解析 */
    {
        const size_t sp = s.find_last_of(L' ');
        if (sp != std::wstring::npos && sp > 0) {
            const std::wstring tail = XjsNlTrim(s.substr(sp + 1)), head = XjsNlTrim(s.substr(0, sp));
            std::wstring er;
            if (!head.empty() && XjsAiEpisodeRe(tail, &er)) {
                std::vector<XjsNlAiCond> hc;
                if (XjsAiParseClause(head, &hc, cx.Next()) && !hc.empty()) {
                    for (const auto& e : hc) XjsAiPush(out, e);
                    XjsNlAiCond epc;                       /* 别叫 c: 外层链路已有一个 c (C4456) */
                    epc.dim = XQD_NAME; epc.value = er; epc.pin = XMODE_REGEX;
                    XjsAiPush(out, epc);
                    return true;
                }
            }
        }
    }
    /* ⑦b 整串就是格式分组短语 (`光盘镜像` / `虚拟磁盘文件`): 必须排在路径切分前 ——
       `光盘` / `虚拟磁盘` 同时是盘符类别词, 先切会把一个格式短语拆成 PATH + EXT
       (2026-10-21 审计)。只认整串 (分组词 + 可选后缀名词), 不接 `视频文件夹` 这类恒空形。 */
    if (XjsNlExtIsGroupPhrase(s)) {
        XjsNlAiCond e;
        e.dim = XQD_EXT;
        e.value = s;
        e.pin = -1;
        XjsAiPush(out, e);
        return true;
    }
    /* 路径 (`只要C盘的哦` / `D盘里的视频` 的前缀 / 绝对路径): 必须排在尾段扩展名前 ——
       否则 `C盘` 里的 `C` 会被当成单字符扩展名 c */
    /* 绝对路径 + 方位 + 条件段 (`D:\Tools里的exe`): 必须排在整串路径档前 —— 那一档会把
       `里的exe` 一起吃进路径值; 本档失败 (尾上没有条件段) 时原样落回去 */
    if (XjsAiTryAbsPathTail(s, out, cx)) return true;
    if (XjsAiTryPath(s, &c)) { XjsAiPush(out, c); return true; }
    /* ⑨b 盘符前缀 + 条件 (`C盘啥也没有的目录`): 整串不是纯盘符短语时按前缀切;
       必须排在整串路径之后 (纯 `C盘D盘` 是一颗多盘并集) 与尾段扩展名前 */
    if (XjsAiTryPathHead(s, out, cx)) return true;
    /* ⑨b2 系统文件夹前缀 + 条件 (`桌面上的截图` / `下载文件夹里的安装包`): 与盘符前缀同一套切法 */
    if (XjsAiTrySysFolderHead(s, out, cx)) return true;
    /* ⑨c 条件中间的盘符 (`昨天修改的C盘里的没有视频的文件夹`): 盘符不必在句首;
       排在整串路径与 PathHead 之后 = 纯盘符短语不会被拆; 排在尾段排序/扩展名前 = C 不被当扩展名 */
    if (XjsAiTryPathTail(s, out, cx)) return true;
    /* ⑩ 尾段排序 + 前缀递归 (`所有视频按大小排序` = 扩展名 + 排序): 必须排在尾段大小/扩展名前 */
    if (XjsAiTrySortTail(s, out, cx)) return true;
    /* ⑪ 尾段大小 + 前缀递归 (`视频大于10M`): 必须排在尾段扩展名前 (10M 会被当扩展名) */
    if (XjsAiTrySizeTail(s, out, cx)) return true;
    if (XjsAiTryScoreTail(s, out, cx)) return true;     /* 尾段评分 + 前缀 (`打开过的评分低于3的`) */
    if (XjsAiTrySizeHead(s, out, cx)) return true;      /* 尺寸在前 + 其余条件 (`大于10M昨天修改的`) */
    /* ⑪b 时间前缀 + 格式词 (`昨天打开的视频`): 短后缀优先, 防时间动词被
       "最长可解析后缀" (`打开的视频`) 吞掉 —— 必须排在通用尾段扩展名前 */
    if (XjsAiTryTimeExtTail(s, out, cx)) return true;
    /* ⑪b2 尾段时间 + 前缀 (`视频昨天下载的` / `电脑上的报告今天改的`): 与 ⑪b 同一句话的倒装形 */
    if (XjsAiTryTimeTailPhrase(s, out, cx)) return true;
    /* ⑪c 大小前缀 + 格式词 (`几十MB的文档`) */
    if (XjsAiTrySizeExtTail(s, out)) return true;
    /* ⑪c2 前缀 + `<容器>里面有多少X` (`上个月整理的文件夹里面有多少文档` → 时间 + 扩展名(文件夹)
       + 统计(文档)): 统计档 depth>0 不接递归, 这种"先限定范围再问数量"的句子原先整句红字
       (2026-10-24 语料)。疑问量词整族吸收不进值 (与统计档同形状) */
    if (XjsAiTryStatAskTail(s, out, cx)) return true;
    /* ⑪d 条件前缀 + 裸计数尾段 (`昨天修改的2个视频` → 时间 + 包含) */
    if (XjsAiTryBareCountTail(s, out, cx)) return true;
    /* ⑫ 尾段扩展名 + 前缀递归 (`我昨天晚上下载的视频` = 时间 + 扩展名;
       `文件名是数字开头的视频` = 文件名 + 扩展名) */
    std::wstring prefix;
    XjsNlAiCond ext;
    size_t extStart = 0, extAt = 0;
    while (XjsAiTryExtTail(s, &prefix, &ext, extStart, &extAt)) {
        if (prefix.empty()) {
            /* 尾段是纯类型词 (`文件` / `文件夹`) → `@分类:` 颗 (2026-11-13 用户口径越界收口;
               无前缀无同伴, 直接换算) */
            XjsNlAiCond extOut;
            if (!XjsAiTypeCondOf(ext.value, &extOut)) extOut = ext;
            XjsAiPush(out, extOut);
            return true;
        }
        std::vector<XjsNlAiCond> pre;
        if (XjsAiTryHaveNameTail(prefix, ext, &pre, cx)) {
            for (const auto& e : pre) XjsAiPush(out, e);
            return true;
        }
        if (XjsAiParseClause(prefix, &pre, cx.Next())) {
            /* 前缀尾巴的目录深度词 (`C盘一级目录` / `桌面三级目录`): 引擎 2026-11-04 补了 Depth,
               这条前缀由 XjsAiTryIntDim 编成 PATH + 层数 两颗真条件 —— 原先那道"拦成红字"的闸
               (防 `一级` 被评分档读成 Score>=1) 已无必要, 删掉 */
            /* 外层目录类型词 + 纯格式前缀 (`视频文件夹` / `图片目录`): 同一个子项不可能既是
               视频又是目录, 两颗 EXT 条件 AND = 恒空。要"里面装着 X 的文件夹"请写 `视频的文件夹`
               (那条走 XjsAiTryFolderFormat)。宁可红字, 也不把恒空集静默塞给用户 (2026-10-20 审计) */
            size_t ets = 0;
            int edir = -1;
            if (XjsNlTypeTail(ext.value, &ets, &edir) && ets == 0 && edir == 1 && !pre.empty()) {
                bool onlyExt = true;
                for (const auto& e : pre) if (e.dim != XQD_EXT) onlyExt = false;
                if (onlyExt) return false;
            }
            /* 两颗正选 EXT 的后缀清单不相交 (`文档的视频` = 文档集 ∩ 视频集 = ∅) = 恒空集。
               "X的Y"这一形用户说的就是"Y 这一类里那些算 X 的"，给两条 AND 条件只会永远 0 结果；
               要"里面装着 X 的文件夹"走 XjsAiTryFolderFormat，要两类都要写逗号 `文档,视频`
               (2026-10-22 实测 `文档的视频` / `图片的视频` / `Program Files的视频`) */
            for (const auto& e : pre) {
                if (e.dim != XQD_EXT) continue;
                if (XjsAiExtImpossiblePair(e.value, ext.value)) return false;
            }
            /* 尾段恰好是用户教的**名字类**触发词 (`电脑上的录像软件` 的 录像软件): 词典让位。
               不换的话扩展名档把 录像+软件 读成"搜视频文件" (假条件)。只换 @文件名 类
               条目 —— @路径: 的整段认领有自己的前缀处置, 在这里拆两颗会 AND 出恒空 */
            {
                const XjsNlAiDictItem* dit = NULL;
                if (cx.dict) {
                    for (const auto& it : *cx.dict) {
                        if (it.dim != XQD_NAME) continue;
                        bool hit = false;
                        for (const auto& t : it.triggers)
                            if (!t.empty() && XjsAiDictWordEq(ext.value, t, &it.classTails)) { hit = true; break; }
                        if (hit) { dit = &it; break; }
                    }
                }
                if (dit) {
                    XjsNlAiCond dc;
                    if (XjsAiDictCondOf(*dit, &dc)) {
                        for (const auto& e : pre) XjsAiPush(out, e);
                        XjsAiPush(out, dc);
                        return true;
                    }
                }
            }
            /* 两颗**纯类型词**打对台 (`系统文件的文件夹` = `IsDir = 0` AND `IsDir = 1`)：恒空。
               属性档会把尾上的类型词补成一颗 EXT (`只读文件`)，所以前缀里也可能带一颗 ——
               上面那条"全 EXT"闸拦不住这种混排 (2026-10-22 属性档接进拆句器时补) */
            {
                int tdir = -1;
                const bool extIsType = XjsNlTypeExpr(ext.value, &tdir);
                if (extIsType) {
                    for (const auto& e : pre) {
                        if (e.dim != XQD_EXT) continue;
                        int pdir = -1;
                        if (!XjsNlTypeExpr(e.value, &pdir)) continue;
                        if ((pdir == 0 && tdir == 1) || (pdir == 1 && tdir == 0)) return false;
                    }
                }
            }
            /* CONTAIN(数子项) + 纯"文件"类型词 (`含有mp4的视频` 曾出
               包含:mp4 + 扩展名:视频 = 数子项 ∧ IsDir=0)：文件没有子项 = 恒空组合
               —— CONTAIN 只配外层是目录/无外层类型词的句子 (2026-10-25 实锤)。
               同一道形状闸也管正文：`文档的内容包含数字的文件夹` 的前缀经所属主语剥成
               正文条件 + EXT(文档)，尾上的 `文件夹` 落到这颗 EXT = 正文条件 ∧ IsDir=1，
               目录没有正文 (与链路入口"正文条件套目录"那道闸同一口径，2026-10-27 补) */
            {
                int tdir2 = -1;
                const bool tailIsType = XjsNlTypeExpr(ext.value, &tdir2);
                if (tailIsType && tdir2 == 0)
                    for (const auto& e : pre)
                        if (e.dim == XQD_CONTAIN || e.dim == XQD_STAT) return false;
                if (tailIsType && tdir2 != 0)
                    for (const auto& e : pre)
                        if (e.dim == XQD_CONTENT) return false;
            }
            for (const auto& e : pre) XjsAiPush(out, e);
            {
                /* 尾段是纯类型词 → `@分类:` 颗 (2026-11-13 用户口径越界收口)。**只在同伴里没有
                   集合类/正文条件时换算**: 有同伴时今天的几颗形状闸 (后缀清单不相交 / 纯类型词
                   打对台 / CONTAIN×纯文件恒空 / 正文×文件夹恒空) 靠 `XjsNlTypeExpr(ext.value)`
                   认形状, 换成 `!文件夹` 判据就落空 —— 组合形状照旧, 简单形状 (`桌面的文件` =
                   PATH + `@分类:!文件夹`) 收口。 */
                bool setPeer = false;
                for (const auto& e : pre)
                    if (e.dim == XQD_EXT || e.dim == XQD_TYPE || e.dim == XQD_CONTAIN ||
                        e.dim == XQD_STAT || e.dim == XQD_SORT || e.dim == XQD_CONTENT) { setPeer = true; break; }
                if (!setPeer) {
                    XjsNlAiCond extOut;
                    if (XjsAiTypeCondOf(ext.value, &extOut)) ext = extOut;
                }
            }
            XjsAiPush(out, ext);
            return true;
        }
        /* 前缀**尾上挂着模糊量词** (`C盘里上周新建的几个` + `视频`): `几个` 是语气量词
           (裸 `几个视频` = 全部视频, 2026-10-23 口径), 剥掉它前缀就成立 —— 剥完
           `C盘里上周新建的` 解析得动才采用 (PATH+CTIME+EXT), 否则照旧试更短后缀。
           尾上挂**指示代词** (`之前看过的那个` + `视频`) 同理: "那个"是口语指代, 不是名字 */
        {
            std::wstring pq = prefix;
            bool peeled = XjsNlContainVagueTailPeel(&pq);
            if (!peeled) {
                static const wchar_t* const DEMO[] = {
                    L"那些个", L"这些个", L"那些", L"这些", L"那个", L"这个", NULL };
                for (const wchar_t* const* dw = DEMO; *dw; dw++) {
                    const size_t dn = wcslen(*dw);
                    if (pq.size() > dn && pq.compare(pq.size() - dn, dn, *dw) == 0) {
                        pq.resize(pq.size() - dn);
                        pq = XjsNlTrim(pq);
                        peeled = true;
                        break;
                    }
                }
            }
            if (peeled && !pq.empty() && pq != prefix) {
                std::vector<XjsNlAiCond> ppre;
                if (XjsAiParseClause(pq, &ppre, cx.Next()) && !ppre.empty()) {
                    bool bad = false;
                    for (const auto& e : ppre)
                        if (e.dim == XQD_CONTAIN || e.dim == XQD_STAT || e.dim == XQD_SORT) { bad = true; break; }
                    if (!bad) {
                        for (const auto& e : ppre) XjsAiPush(out, e);
                        {
                            bool setPeer2 = false;
                            for (const auto& e : ppre)
                                if (e.dim == XQD_EXT || e.dim == XQD_TYPE || e.dim == XQD_CONTENT) { setPeer2 = true; break; }
                            if (!setPeer2) {
                                XjsNlAiCond extOut;
                                if (XjsAiTypeCondOf(ext.value, &extOut)) ext = extOut;
                            }
                        }
                        XjsAiPush(out, ext);
                        return true;
                    }
                }
            }
        }
        extStart = extAt + 1;
    }
    /* ⑫b 属性 (`隐藏文件` / `只读的文件` / `属性是隐藏的` / `文件夹里有系统文件`):
       排在尾段扩展名之后 = 有格式分组词的说法 (`临时文件` / `压缩包`) 仍归扩展名档 */
    {
        XjsNlAiCond ac;
        std::wstring tt;
        if (XjsAiTryAttr(s, &ac, &tt)) { XjsAiPushAttr(out, ac, tt); return true; }
    }
    /* ⑬ 尾部修饰词/连接词回退 (`昨天修改过的大视频` / `高清视频` / `大视频和高清视频`) */
    /* ⑬a 否定 + 字面量整句 (`不要报价的` / `不含合同的`): 逗号堆叠的**前段子句** ——
       只出一颗 NAME 取反、不带头 (与时间前段子句同一挂法, `不要报价的,大前天截图的公证书`
       的前半句); 头名词在后面的子句里。肯定形 (`报价的`) 不放行 (裸字面量不猜口径)。
       整句就是这一颗条件的 (`不要合同的` 孤立半句) 也成立 —— 取反条件自己站得住 */
    {
        std::wstring negVal;
        if (XjsAiNegLiteralValue(cx, XjsNlTrim(s), &negVal)) {
            XjsAiPushNegLitCond(out, negVal);
            return true;
        }
    }
    /* `<条件>的<裸名词>` (`昨天修改的报告` / `大于10M的教案` / `2008年的教案`):
       前缀必须**是一条成立的条件**, `的` 后面那截要像个名字 (2..12 字, 不含方位/虚词/类型/格式词)。
       这是"裸名词尾巴"**唯一**放行的形状 —— 整串没有条件遮挡的裸名词 (`报告`) 仍不当字面量,
       与"不猜"同一条口径 (2026-10-23 语料: `2008年的教案` 一族原先整句红字) */
    if (XjsAiTryNameNounTail(s, out, cx)) return true;
    if (XjsAiTryTailModifier(s, out, cx)) return true;
    /* ⑬b 裸名词 + 尾类型词 (`报告文件夹` / `合同的文档`): 排在归一化重试之前 */
    if (XjsAiTryNounTypeTail(s, out)) return true;
    /* ⑭ 归一化重试 (2026-10-19 用户实锤 `找一个文件` 一族): 原样整句读不懂时, 剥掉句首
       客套/祈使 + 量词再解读一次。**必须排在最后, 且只能在链路自然走到底时才跑** ——
       上面任何一档的中段 `return false` 都会**跳过**这里 (那是"这一档明确说不"的语义,
       不是"链路读不懂"; `仅包含视频的文件夹` 的排他红字闸就靠这一点不被重试翻案,
       2026-10-30 语料实测把循环搬出本函数会让两条红字断言翻绿)。
       归一化重试 = 四条道各自单独试、也合起来试: 剥句首客套/量词、方位同义词归一
       (`前面是中文`→`开头是中文`)、方位+否定换位 (`开头不是数字`→`不是数字开头`)、
       剥句尾祈使 (`音频都找出来`→`音频`)。
       每条都要求"归一后确实变了"，所以原样能解析的句子永远走不到这里 */
    for (int k = 1; k < 16; k++) {
        std::wstring t = (k & 1) ? XjsAiNormHead(s) : s;
        if (k & 2) t = XjsAiNormPosWord(t);
        if (k & 4) t = XjsAiNormNegPos(t);
        if (k & 8) t = XjsAiNormTailImp(t);
        if (t.empty() || t == s) continue;
        XjsNlAiCond tc;
        if (XjsAiTryTypeWord(t, &tc)) {
            /* 纯类型词 (`找一个文件` 剥成 `文件`) → `@分类:` 颗 (2026-11-13 用户口径越界收口) */
            XjsNlAiCond ty;
            if (XjsAiTypeCondOf(t, &ty)) tc = ty;
            XjsAiPush(out, tc);
            return true;
        }
        std::vector<XjsNlAiCond> tmp;
        if (XjsAiParseClause(t, &tmp, cx.Next())) {
            for (const auto& e : tmp) XjsAiPush(out, e);
            return true;
        }
    }
    return false;
}
/* ⑬b 裸名词 + 尾类型词 (`报告文件夹` / `合同的文档` / `报告目录`): 读法 = 名字里含那一截
   **且** 是那一类 (2026-11-01 用户点名; 此前整串红字, 而 `名字是报告的文件夹` 是通的 ——
   同一件事要逼用户补标签)。
   排在 ⑫ 尾段扩展名与 ⑬ 各档之后 = 只有更具体的形状都不成立时才兜这一刀
   (`视频文件`/`光盘镜像` 的分组词、`大文件` 的大小档、`含有mp4的视频` 的包含档都被前面接走)。
   三条闸: ① 整串没有 有/包含/方位/算子/时间 那族字 —— 它们各有各的档, 抢过来就是错档;
   ② 前截自己不是类型词/分组词 (那样该由 ⑦b/⑫ 接走); ③ 前截不含并列与标点分隔。 */
static bool XjsAiTryNounTypeTail(const std::wstring& raw, std::vector<XjsNlAiCond>* out) {
    const std::wstring s = XjsNlTrim(XjsNlStripTailPleasure(XjsNlTrim(raw)));
    static const wchar_t* const TYP[] = {
        L"文件夹", L"目录", L"文档", L"表格", L"图片", L"照片", L"视频", L"音频", L"音乐",
        L"压缩包", L"电子书", L"快捷方式",
        /* `预算审批文件` / `董事会决议文件` 的 `文件` 尾 (2026-11-06 行业语料): 与 文件夹 同族
           的通用类型尾 —— 排在 文件夹 之后, `X文件夹` 先按长词命中不冲突 */
        L"文件",
        /* 行业语料 P_TYPE 池里"这一类文件"的称呼，引擎格式分组词表认得出、这张表原先没列的
           一批 (2026-11-06 十亿行行业级普查: `找报表PPT` / `合同截图` / `台账扫描件` /
           `界面思维导图` / `软件安装包` 整族红字，而 `报价单表格` 一直通)。
           **不收** 软件/程序/网页/代码 那几条: 它们是"分组词"但不当类型尾 —— 试做成
           "尾段凡是分组词就切"的通用闸，结果把 `64位的程序` (应报无此维)、`拦截的网页`
           (应读不懂) 与 6 条触发词典断言 (`录屏软件在哪里` 一族 —— 用户教过的词必须优先)
           全抢走 (基线对账实锤, 已退回逐词登记)。 */
        L"PPT", L"截图", L"录音", L"思维导图", L"扫描件", L"安装包", L"字体", L"备份",
        L"日志文件", L"字幕文件", L"设计源文件", NULL };
    static const wchar_t* const BAD[] = {
        L"有", L"包含", L"含有", L"带有", L"里面", L"里头", L"中间", L"开头", L"结尾", L"末尾",
        L"大于", L"小于", L"超过", L"以上", L"以内", L"最近", L"昨天", L"今天", L"星期", L"周",
        L"月", L"日", L"排", L"序", L"统计", L"多少", L"不", L"没",
        /* 方位**单字** (上面只收了 里面/里头/中间 三个连写形): `文件夹里的视频` 的 head 就是
           从这条缝钻进来的 → NAME[文件夹里] + EXT[视频] 恒空且不红 (2026-11-05 审计)。
           同族那道裸名词闸 XjsAiBareNounShape 早把这些字列进黑名单, 两条"裸名词"判据必须一致 */
        L"里", L"中", L"内", L"上", L"下", L"前", L"后", L"旁", L"边",
        /* 档位/统计说法的残渣同样各有各的档: `数量最多的文件夹`→NAME[数量最多]、
           `打开过的评分低于3的视频`→NAME[过的评分低于3] (同一轮审计实锤) */
        L"数量", L"个数", L"最多", L"最少", L"评分", L"分数", L"大小", L"体积", L"尺寸", L"长度",
        L"升序", L"降序", L"排序",
        /* 动词时态尾字 (`打开过的` 的 过): 那是时间档的动词, 不是名字的一部分 */
        L"过", L"了", NULL };
    /* 尾候选两路: ① 下面这张手写的容器/类型尾; ② **格式分组词表认得出的那一截** ——
       判据走 XjsNlExtKnownFormat (事实源 = xjs_nl_ext.cpp 的 G_* 词表), 不再往 TYP 里抄第二份:
       `登录模块PPT` / `报价单扫描件` / `方案甘特图` / `合同录屏` 原先整句红字, 而
       `报价单表格` 一直通 —— 差的就是"这一尾有没有被手写表列到" (2026-11-06 行业级普查)。
       长尾先试 (`安装包` 赢过 `装包`), 两路共用同一组闸。 */
    auto take = [&](const std::wstring& w) -> bool {
        const size_t n = w.size();
        if (s.size() <= n || _wcsicmp(s.c_str() + s.size() - n, w.c_str()) != 0) return false;
        std::wstring head = XjsNlTrim(s.substr(0, s.size() - n));
        while (!head.empty() && head.back() == L'的') head = XjsNlTrim(head.substr(0, head.size() - 1));
        /* 句首挂着指代/记忆壳先洗掉 (`那个报表PPT` 收成 NAME[那个报表] = 恒空假条件,
           与品类词兜底同一道洗: 那几个字永远不是文件名的一部分) */
        XjsAiWashShellHead(head);
        if (head.empty() || head.size() > 60) return false;
        /* **整句必须"干净到达"**: 句首还有客套/祈使/量词可剥就不接这一刀。
           探针抽样实锤: `弄点今年开春的照片` 走到这里 head 已经是 `点今年开春` (链路剥了 `弄`
           留下量词 `点`), 接过来就成了"名字含 点今年开春" = 恒空且不红字, 比原来的整句红字更坏。
           宁可让它照旧红字 (那是"这句没读懂"的既有口径), 也不自己造一个搜不到的条件 */
        if (XjsAiNormHead(s) != s) return false;
        if (head.find_first_of(L"、，,;；或/") != std::wstring::npos) return false;
        bool bad = false;
        for (const wchar_t* const* q = BAD; *q; q++)
            if (head.find(*q) != std::wstring::npos) { bad = true; break; }
        if (bad) return false;
        int d = -1;
        if (XjsNlTypeExpr(head, &d)) return false;                   /* 前截自己就是类型词 */
        if (!XjsNlExtSql("Ext", head).empty()) return false;         /* 前截是格式词 → 分组词, 归 ⑦b/⑫ */
        /* 头是说不成条件的形状 → 拒收 (整句红字, 不落恒空字面量):
           ① 裸小数/纯数字 (`2.0的文件`): 没有单位的裸数不是尺寸 (版本号是2.0 同一口径),
              "名字含 2.0" 是谁也对不上的假条件;
           ② 量词+单字母尺寸单位 (`三四个M小文件` 的 `三四个M小`): 口语尺寸连写无切分依据
              (红字不猜口径); 500M/4K 这种 ASCII 数字打头的是真尺寸/分辨率, 不拦;
           ③ 裸 `分组/归类` 当定语 (`分组的文件`): 没有"要分组"这个动作, 与
              `包含分组的文件` (搜"分组"两个字) / `有个分组的文件夹` (包含档) 的边界;
           ④ `的X` 同词连排的嵌套 (`视频的文件夹的文件夹的文件夹…`): 无界嵌套字面量恒空。 */
        {
            bool bareNum = !head.empty();
            for (const wchar_t ch : head)
                if (!((ch >= L'0' && ch <= L'9') || ch == L'.')) { bareNum = false; break; }
            if (bareNum) return false;
            for (size_t i = 0; i + 1 < head.size(); i++) {
                const wchar_t u = head[i + 1];
                if (u != L'M' && u != L'm' && u != L'G' && u != L'g' &&
                    u != L'K' && u != L'k' && u != L'T' && u != L't') continue;
                const wchar_t pc = head[i];
                if (pc == L'个' || pc == L'几' || XjsNlIsCnNum(pc)) return false;
            }
            if (head == L"分组" || head == L"归类") return false;
            if (XjsAiNestedDupName(head)) return false;
            /* ⑤ 颜色形容词 (`蓝色视频`): 索引里没有"颜色"这一列, 收成名字字面量 = 恒空假条件。
               只拒"整截就是颜色词"的形状, `蓝色星球.mp4` 这种真文件名仍走显式引号/文件名标签 */
            static const wchar_t* const COLOR_HEADS[] = {
                L"红色", L"橙色", L"黄色", L"绿色", L"青色", L"蓝色", L"紫色",
                L"黑色", L"白色", L"灰色", L"粉色", L"棕色", L"彩色", L"透明", NULL
            };
            for (const wchar_t* const* q = COLOR_HEADS; *q; q++)
                if (head == *q) return false;
        }
        XjsNlAiCond c;
        c.dim = XQD_NAME; c.value = XjsAiLitEsc(head); c.pin = XMODE_REGEX;
        XjsAiPush(out, c);
        XjsNlAiCond e;
        /* 尾词是纯类型词 (`报告文件夹` / `合同的文档`) → `@分类:` 颗, 不落 `@扩展名:`
           (2026-11-13 用户口径越界收口; 文档/表格/PPT 等格式分组词照旧 @扩展名:) */
        if (!XjsAiTypeCondOf(w, &e)) { e.dim = XQD_EXT; e.value = w; e.pin = -1; }
        XjsAiPush(out, e);
        return true;
    };
    /* 尾词按**长度降序**试 (`设计源文件` 必须先于 `文件`, 否则前缀被啃成 `设计源`);
       表序不再承担正确性 —— 与句尾客套表同一口"取最长命中"的纪律 */
    std::vector<const wchar_t*> cand;
    for (const wchar_t* const* p = TYP; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > n && _wcsicmp(s.c_str() + s.size() - n, *p) == 0) cand.push_back(*p);
    }
    std::sort(cand.begin(), cand.end(), [](const wchar_t* a, const wchar_t* b) {
        return wcslen(a) > wcslen(b);
    });
    for (const wchar_t* w : cand)
        if (take(w)) return true;
    return false;
}
/* ⑭ 归一化重试 (2026-10-19 用户实锤 `找一个文件` 一族): 原样整句读不懂时, 剥掉句首
   客套/祈使 + 量词再解读一次。**必须排在原样链路之后** —— 原样能解析的句子先按原样成立,
   动词型祈使 (`看过的视频` 的"看过"是访问时间动词) 不会被剥坏;
   归一化后只剩一个类型/分类词 → 扩展名档; 否则归一化串递归走同一套链路
   (`一个大文件` → `大文件` → 大小档; `找一个昨天修改的视频` → 时间 + 扩展名)。
   归一化重试 = 四条道各自单独试、也合起来试: 剥句首客套/量词、方位同义词归一
   (`前面是中文`→`开头是中文`)、方位+否定换位 (`开头不是数字`→`不是数字开头`)、
   剥句尾祈使 (`音频都找出来`→`音频`)。
   每条都要求"归一后确实变了"，所以原样能解析的句子永远走不到这里。
   **单放一层** (2026-10-30 语料实测): 15 路重试每路都是全链重跑, 失败定位 (XjsAiExplainFailure)
   的逐前缀探测若也走这里, 一句失败要重放几百遍全链 —— 探测只走 XjsAiParseClausePositive 原样链,
   正式解析才带重试。 */
bool XjsAiParseClausePositiveRt(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    /* 句首挂着**时间动词 + 的** (`下载的视频` / `我录制的视频` / `D盘下载的电影` 的内层 /
       `微信收到的文件` 的来源壳剥完之后): 某一档会把这一截当修饰剥掉, 于是只剩一颗"视频/文件"
       = 范围被悄悄放宽成"搜全部这一类"。动词说的那一维是**时间**, 剥完又没生出任何时间条件
       = 用户唯一的限定没了着落。2026-11-04 复查已对"剥完只剩光秃秃类型词"的**重试路径**下过
       这道闸, 正链本身漏了 —— 矩阵里 `下载的视频` / `D盘下载的电影` / `在D盘下载的大于500M的视频`
       / `我录制的视频` 那批"应读不懂"的断言因此一直红。红字比泛查询诚实; 子句失败之后
       触发词典照样有机会认领 (拆句层那条兜底路不变)。 */
    const size_t mark = out->size();
    /* 只在**子句自己那一层**判 (cx.depth==0): 路径头/前缀切分那些片段层的动词, 它的时间锚
       常常在上半截 (`上个月在E盘改的日志` 的 `上个月`) —— 在片段层判会把这类句子整句判红
       (2026-11-05 两万次 A/B 实锤: 254 条绿→红里有一批就是这个)。片段层的账由子句层
       最终生成的条件自己兜: 那一批句子若要降级成泛查询, 子句层照样看得见 */
    std::wstring vprobe;
    bool verbHead = false;
    if (cx.depth == 0) {
        vprobe = XjsNlTrim(XjsNlScopeStrip(XjsNlStripLeadPhrase(raw)));
        XjsAiStripSrcHead(&vprobe);
        verbHead = XjsAiStripBareVerbHead(&vprobe) && !vprobe.empty();
    }
    if (!XjsAiParseClausePositive(raw, out, cx)) return false;   /* ⑭ 重试留在 Positive 尾部 (各档中段 return false 会跳过它) */
    if (verbHead) {
        bool hasTime = false;
        for (size_t i = mark; i < out->size(); i++) {
            const int d = (*out)[i].dim;
            if (d == XQD_CTIME || d == XQD_MTIME || d == XQD_ATIME) { hasTime = true; break; }
        }
        if (!hasTime) { out->resize(mark); return false; }
    }
    return true;
}

/* 失败定位: 找"最长可解析前缀", 把剩下的尾巴当作不支持的文字 (`我昨天晚上下载的蓝色视频`
   → 前缀 `我昨天晚上下载的` 认得出, 不支持的就是 `蓝色视频`)。一个前缀都找不到 = 整段原样返回。
   只说"这句没读懂"用户还得自己猜是哪几个字, 精确到尾巴才改得动 (2026-10-19 用户口径) */
/* 按"哪个工具下载的"问 = **引擎索引里没有这一维**：库里记的是 路径/文件名/扩展名/父目录/大小/
   时间/属性/分类/评分/别名/正文，没有"谁把它下载下来的"这一件事（也没索引文件流 Zone.Identifier）。
   所以这句不是"没认字"，红字得说清是**这一维查不了**，并给出能查的替代（按下载目录）。
   判据只在**已经失败的句子**上用：`昨天下载的` `路径包含迅雷下载` 这些成立的写法走不到这里，抢不走。 */
static bool XjsAiNoDimDownloadTool(const std::wstring& s) {
    size_t dl = s.find(L"下载");
    if (dl == std::wstring::npos) dl = s.find(L"下的");
    if (dl == std::wstring::npos) return false;
    std::wstring pre = s.substr(0, dl);              /* `下载` 前面那一截: 介词或工具词站在这里才是这句在问来源 */
    while (!pre.empty() && iswspace(pre.back())) pre.pop_back();
    if (pre.empty()) return false;
    /* 判据是**紧邻** (pre 以介词/工具名收尾), 不是"前面某处出现过": 用/由 这些单字在中文句子里
       到处都是 —— `用户目录下的文件` 曾因 pre=`用户目录` 里含 `用` 被报成"没有下载工具这一列"
       (2026-10-22 实测), 把人引去改措辞, 而真正缺的是系统文件夹那一族 */
    auto endsWith = [&pre](const wchar_t* w) {
        const size_t n = wcslen(w);
        return pre.size() >= n && _wcsicmp(pre.c_str() + pre.size() - n, w) == 0;
    };
    static const wchar_t* const PREP[] = { L"使用", L"借助", L"通过", L"来自", L"用", L"由", L"拿", L"靠", L"从", NULL };
    for (const wchar_t* const* p = PREP; *p; p++)
        if (endsWith(*p)) return true;
    for (auto& ch : pre) ch = towlower(ch);          /* 工具名大小写混着写 (`IDM` / `idm`) */
    static const wchar_t* const TOOL[] = {
        L"浏览器", L"chrome", L"edge", L"firefox", L"火狐", L"360", L"qq", L"sogou", L"搜狗",
        L"quark", L"夸克", L"迅雷", L"thunder", L"idm", L"fdm", L"flashget", L"网际快车",
        L"快车", L"旋风", L"bitcomet", L"比特彗星", L"比特精灵",
        /* 微信收文件是主场景之一 (`用微信下载的文件` 红字时该报"没有下载工具列",
           与 用QQ 同一维度, 2026-11-13 审计补) */
        L"微信", L"wechat", NULL
    };
    for (const wchar_t* const* p = TOOL; *p; p++)
        if (endsWith(*p)) return true;
    return false;
}
/* 引擎索引里没有的其他维度 (2026-10-22 穷举补齐): 与上面 `下载工具` 同一条口径 —— 库里没有这一列,
   改措辞也救不了, 报错要说"索引里没有 X 这一列"而不是"这段没读懂" (否则用户会一直改字)。
   判据只在**已经失败**的句子上用 (成立的写法走不到这里, 抢不走)。
   `大小/体积/时间/评分/属性/别名/正文/字幕/压缩/编码?` 这些**有自己档位或格式分组**的词不进这张表
   —— 收了就会把本来读得通的句子截胡成"查不了" */
bool XjsNlAiNoDimName(const std::wstring& s0, std::wstring* name) {
    static const struct { const wchar_t* w; const wchar_t* dim; } T[] = {
        { L"播放时长", L"时长" }, { L"时长", L"时长" }, { L"片长", L"时长" },
        { L"分辨率", L"分辨率" }, { L"像素", L"分辨率" }, { L"宽高", L"分辨率" },
        { L"横版", L"画面朝向" }, { L"竖版", L"画面朝向" }, { L"横屏", L"画面朝向" }, { L"竖屏", L"画面朝向" },
        { L"比特率", L"码率" }, { L"码率", L"码率" }, { L"kbps", L"码率" }, { L"mbps", L"码率" },
        { L"帧率", L"帧率" }, { L"帧数", L"帧率" }, { L"fps", L"帧率" },
        { L"采样率", L"采样率" }, { L"位深", L"采样率" },
        { L"多音轨", L"音轨" }, { L"音轨", L"音轨" }, { L"声道", L"音轨" },
        { L"专辑封面", L"封面" }, { L"封面", L"封面" },
        { L"歌手", L"歌手" }, { L"演唱", L"歌手" }, { L"作曲", L"歌手" }, { L"作词", L"歌手" },
        { L"专辑", L"专辑" }, { L"歌词", L"歌词" }, { L"流派", L"音乐流派" }, { L"曲风", L"音乐流派" },
        { L"相机型号", L"拍摄设备" }, { L"相机", L"拍摄设备" }, { L"镜头", L"拍摄设备" },
        { L"光圈", L"拍摄参数" }, { L"快门", L"拍摄参数" }, { L"感光度", L"拍摄参数" }, { L"iso", L"拍摄参数" },
        { L"exif", L"拍摄参数" }, { L"拍摄参数", L"拍摄参数" },
        { L"经纬度", L"拍摄地点" }, { L"拍摄地", L"拍摄地点" }, { L"gps", L"拍摄地点" },
        { L"页数", L"页数" }, { L"字数", L"字数" }, { L"行数", L"行数" }, { L"段落数", L"段落数" },
        { L"作者", L"作者" }, { L"署名", L"作者" }, { L"创建者", L"作者" },
        { L"备注", L"备注" }, { L"标签", L"标签" }, { L"关键词", L"关键词" },
        { L"版权", L"版权" }, { L"出版社", L"出版社" }, { L"isbn", L"出版社" },
        { L"字符集", L"文本编码" }, { L"编码格式", L"文本编码" }, { L"utf-8", L"文本编码" },
        { L"utf8", L"文本编码" }, { L"gbk", L"文本编码" }, { L"ansi", L"文本编码" }, { L"bom", L"文本编码" },
        { L"换行符", L"换行格式" }, { L"crlf", L"换行格式" }, { L"行尾", L"换行格式" },
        { L"解压后", L"解压后大小" }, { L"分卷", L"压缩包分卷" }, { L"密码", L"压缩包密码" },
        { L"拥有者", L"文件所有者" }, { L"所有者", L"文件所有者" }, { L"属主", L"文件所有者" },
        { L"权限", L"权限" }, { L"数字签名", L"数字签名" }, { L"签名", L"数字签名" }, { L"发布者", L"数字签名" },
        { L"打开次数", L"打开次数" }, { L"访问次数", L"打开次数" }, { L"使用次数", L"打开次数" },
        { L"同步状态", L"同步状态" }, { L"未同步", L"同步状态" }, { L"已同步", L"同步状态" },
        { L"占位符", L"云文件状态" },
        /* 文档的"标题"不是文件名: 引擎索引里没有这一列 (`标题里有2024年1月的pdf` 2026-10-23 语料)。
           `书名` 同族 —— 书籍元数据也只在文件内部, 不在一句话能筛的列里 */
        { L"标题", L"标题" }, { L"题目", L"标题" }, { L"书名", L"书名" }, { L"副标题", L"标题" },
        /* 2026-10-23 第三轮穷举: 影像/文档这一族用户说得很自然, 库里同样没有那一列。
           `字幕` **裸词不进表** (它是扩展名分组词, `字幕文件` 那一档要用), 只收挂修饰的写法 */
        { L"字幕轨", L"字幕" }, { L"内嵌字幕", L"字幕" }, { L"外挂字幕", L"字幕" },
        { L"双语字幕", L"字幕" }, { L"多字幕", L"字幕" }, { L"硬字幕", L"字幕" }, { L"软字幕", L"字幕" },
        { L"带字幕", L"字幕" }, { L"有字幕", L"字幕" },
        { L"透明", L"透明通道" }, { L"透明度", L"透明通道" },
        /* 颜色 (2026-12-02 Qt 移植): 引擎索引里没有颜色列, `蓝色视频` 这类句子报"颜色"而不是
           把它当文件名收下 (`蓝色星球.mp4` 仍可用引号/文件名标签显式搜) */
        { L"红色", L"颜色" }, { L"橙色", L"颜色" }, { L"黄色", L"颜色" }, { L"绿色", L"颜色" },
        { L"青色", L"颜色" }, { L"蓝色", L"颜色" }, { L"紫色", L"颜色" }, { L"黑色", L"颜色" },
        { L"白色", L"颜色" }, { L"灰色", L"颜色" }, { L"粉色", L"颜色" }, { L"棕色", L"颜色" },
        { L"彩色", L"颜色" },
        { L"水印", L"水印" },
        { L"页码", L"页码" }, { L"页眉", L"页眉页脚" }, { L"页脚", L"页眉页脚" },
        { L"页码范围", L"页码" },
        { L"排版", L"排版方式" }, { L"双栏", L"排版方式" }, { L"单栏", L"排版方式" }, { L"分栏", L"排版方式" },
        { L"脚注", L"脚注尾注" }, { L"尾注", L"脚注尾注" }, { L"批注", L"批注" },
        { L"目录页", L"目录页" },
        { L"版次", L"版次" }, { L"初版", L"版次" }, { L"再版", L"版次" }, { L"修订版", L"版次" },
        { L"名字长度", L"名称长度" }, { L"文件名长度", L"名称长度" }, { L"名称长度", L"名称长度" },
        { L"随机", L"随机排序" }, { L"打乱", L"随机排序" }, { L"乱序", L"随机排序" },
        { L"路径长度", L"路径长度" }, { L"路径最长", L"路径长度" }, { L"路径最短", L"路径长度" },
        /* `目录深度/层级/层数` **不在这张表里了**: 引擎 2026-11-04 补了现算列 `Depth`,
           这一族现在由 XjsAiTryIntDim 编成真条件 (见上方同名节), 留在拒绝表里会把能查的句子
           谎报成"索引里没有这一维" */
        /* `重复/去重/重名` **不在这张表里了**: 这一族现在由 `@分组:` 承接 (见 XJS_GROUP_DIMS)。
           留着会让分组族因为别的原因失败时, 红字谎报"索引里没有 重复文件 这一维"
           (2026-11-03 语料: `文件名叫重复` 的报错指的是名字档, 不是没这一列) */
        { L"md5", L"文件哈希" }, { L"sha1", L"文件哈希" },
        { L"sha256", L"文件哈希" }, { L"哈希", L"文件哈希" }, { L"校验值", L"文件哈希" },
        { L"32位", L"程序位数" }, { L"64位", L"程序位数" }, { L"x64", L"程序位数" },
        { L"x86", L"程序位数" }, { L"arm64", L"程序位数" },
        { NULL, NULL }
    };
    std::wstring low = XjsNlTrim(s0);
    for (auto& ch : low) ch = towlower(ch);          /* ASCII 那一族大小写混着写 (`ISO` / `MD5` / `x64`) */
    /* ASCII 那一族 key 会被**格式词**抢走: `大小超过1G的iso` 曾报成"索引里没有 拍摄参数 这一列"
       (表里的 `iso` = 感光度)。判据 = 命中的那截是个**独立站着的格式词** (前后是 句边界/`的`/标点/数字,
       不是紧贴着修饰词) 且引擎认得它 → 这一条不算, 用户写的是格式不是那一维;
       而 `高ISO的照片` 里 `ISO` 前面贴着 `高` = 它真在说感光度, 照旧报名字。中文 key 没这问题 */
    for (const auto* e = T; e->w; e++) {
        const size_t at = low.find(e->w);
        if (at == std::wstring::npos) continue;
        /* `书名号` 是标点词 (`书名号开头` 要的是名称特征), 报"书名列不存在"是误导 */
        if (_wcsicmp(e->w, L"书名") == 0 && at + wcslen(e->w) < low.size() && low[at + wcslen(e->w)] == L'号') continue;
        /* `密码` 一词两读: 问"压缩包密码"那一列 (引擎没有), 或当**正文/名字的检索词**
           (`内容包含密码` / `正文不含密码` / `文件名不含密码`) —— 后者是搜索档的正经活,
           被这张表劫走会谎报"无此维: 压缩包密码"。句里挂着内容/名字标签或 包含/不含
           那族标记 = 用户在搜那个词, 让路 (2026-11-03 审计) */
        if (_wcsicmp(e->w, L"密码") == 0) {
            static const wchar_t* const GUARD[] = { L"内容", L"正文", L"文件名", L"名字", L"名称",
                                                    L"包含", L"含有", L"带有", L"不含", L"不包含", NULL };
            bool guarded = false;
            for (const wchar_t* const* g = GUARD; *g; g++)
                if (low.find(*g) != std::wstring::npos) { guarded = true; break; }
            if (guarded) continue;
        }
        bool ascii = true;
        for (const wchar_t ch : std::wstring(e->w)) if (ch > 0x7f) { ascii = false; break; }
        if (ascii) {
            const auto word = [](wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                                                     (c >= L'0' && c <= L'9') || c == L'.' || c == L'-' || c == L'+'; };
            size_t b = at;
            while (b > 0 && word(low[b - 1])) b--;
            size_t j = at + wcslen(e->w);
            while (j < low.size() && word(low[j])) j++;
            const auto alone = [](wchar_t c) { return c == L'的' || c == L' ' || c == L'，' || c == L',' ||
                                                     c == L'、' || c == L'。' || iswpunct(c); };
            const bool beforeOk = (b == 0) || alone(low[b - 1]) || iswdigit(low[b - 1]);
            const bool afterOk = (j >= low.size()) || alone(low[j]);
            /* 让位判据用 KnownFormat 不用 XjsNlExtSql —— BarePart 什么裸小写串都收,
               `带GPS的照片` 的 GPS 曾被当成"格式"让位, NoDim 报不出 → 收成 NAME[GPS]
               (2026-10-25 实锤); `iso` 这类真已知扩展名照旧让位 */
            if (beforeOk && afterOk && XjsNlExtKnownFormat(low.substr(b, j - b))) continue;
        }
        /* 中文 key 走同一份劈词判据 (`老赵发我的权限系统日志` 的 `权限` 长在 `权限系统` 里,
           报"没有权限这一列"是把用户引去改措辞) */
        if (!ascii && XjsAiDimWordGlued(low, at, wcslen(e->w))) continue;
        /* ASCII 那一族的编码词 (`物料清单BOM`) 必须旁边真挂着编码说法: BOM 在这里是行业缩写,
           不是"文本编码"那一维 (2026-11-07 行业级普查 804 代表行) */
        if (ascii && _wcsicmp(e->dim, L"文本编码") == 0) {
            static const wchar_t* const CCTX[] = { L"编码", L"格式", L"字符集", L"charset",
                                                   L"转码", L"保存", L"存储", NULL };
            bool has = false;
            for (const wchar_t* const* q = CCTX; *q; q++)
                if (low.find(*q) != std::wstring::npos) { has = true; break; }
            if (!has) continue;
        }
        *name = e->dim; return true;
    }
    /* 没写标签词但形状确定: `30秒的视频` = 时长, `1080p` / `1920x1080` = 分辨率 */
    {
        /* 数量前缀与 `XjsAiDurationShape` 同一份集合 (含 几/半/多/夹在中间的 个): 少一个字
           同族句子就两种报错 —— `3分钟以上`/`半小时以上` 报"没有时长这一列", `一个半小时的电影`
           却报"没读懂" (2026-10-29 对账补 个, 与 DurationShape 的"数字后夹 个"同口径) */
        size_t i = 0;
        while (i < low.size() && (iswdigit(low[i]) || XjsNlIsCnNum(low[i]) ||
                                  low[i] == L'几' || low[i] == L'半' || low[i] == L'多' ||
                                  low[i] == L'个')) i++;
        if (i > 0 && i < low.size()) {
            /* 开头站着"数量 + 时长单位" (`30秒的视频` / `2小时的电影`): 后面还挂着什么不影响,
               这一句要的就是时长那一列 */
            for (const wchar_t* const* p = XJS_AI_DURATION_UNITS; *p; p++)
                if (low.compare(i, wcslen(*p), *p) == 0) { *name = L"时长"; return true; }
        }
        for (size_t k = 0; k + 1 < low.size(); k++) {
            if (low[k] < L'0' || low[k] > L'9') continue;
            size_t j = k;
            while (j < low.size() && low[j] >= L'0' && low[j] <= L'9') j++;
            if (j - k < 3 || j >= low.size()) { k = j; continue; }
            const wchar_t c = low[j];
            if (c == L'p') { *name = L"分辨率"; return true; }
            if ((c == L'x' || c == L'×') && j + 1 < low.size() && low[j + 1] >= L'0' && low[j + 1] <= L'9') {
                *name = L"分辨率"; return true;
            }
            k = j;
        }
    }
    /* 带算子/挂在影像名词上的分辨率写法 (`4k以下的电影` / `大于720p`) 与上面同一判据 */
    if (XjsAiResTokInText(low)) { *name = L"分辨率"; return true; }
    /* 目录层级 (`二级目录` / `第三层子文件夹`) 没写"层级/深度"那两个字的自然写法: 报**那一维** */
    if (XjsAiDepthPhrase(s0)) { *name = L"目录深度"; return true; }
    /* 元数据维度兜底 (`水印/哈希/重复/相似度…` 没进上面那张 T 表的): 报命中的那个词本身。
       判据与链路入口那道闸同一份 (XjsAiMetaDimHit), 闸拦下的句子到这里必须报得出名字 */
    {
        std::wstring w;
        if (XjsAiMetaDimHit(s0, &w)) { *name = w; return true; }
    }
    return false;
}
/* 这句读不懂时, 报**哪一截**说不通 (2026-10-19 用户口径"生成错误, 要具体到哪个文字不支持") */
/* 这一子句的**时间说法**是不是落在未来 (见 XjsNlTimePending)。整串判不出来时剥掉最长的
   格式词尾再问一次 (`明年的照片` / `月底下载的视频`: 时间说法在格式词前面)。
   "未来闸"与失败说明共用这一份判据 —— 两处各写一遍迟早一个认一个不认。 */
static bool XjsAiTimePendingClause(const std::wstring& s) {
    if (s.empty()) return false;
    if (XjsNlTimePending("ModTime", s)) return true;
    for (size_t i = 1; i + 1 < s.size(); i++) {
        if (XjsNlExtSql("Ext", s.substr(i)).empty()) continue;
        const std::wstring head = XjsNlTrim(s.substr(0, i));
        return !head.empty() && XjsNlTimePending("ModTime", head);
    }
    return false;
}
static std::wstring XjsAiExplainFailure(const std::wstring& s, int* kind, const XjsAiCtx& cx) {
    if (kind) *kind = XJS_AIERR_PARSE;
    /* 时间说法落在**未来** (`月底下载的` / `明天修改的` / `下个月新建的` / `明年拍的照片`):
       句子读得懂, 只是那一刻还没到 —— 文件不可能那时被下载/修改, 查询恒空。与"没读懂"分开报,
       界面换成"这个时间还没到"的说法 (用户口径: 红字告知, 但仍照常运行) */
    if (XjsAiTimePendingClause(s)) {
        if (kind) *kind = XJS_AIERR_TIME_PENDING;
        return s;
    }
    /* 句首绝对路径在库里没有 (红字闸同一条判据): 报**那截路径**, 界面说"路径不存在" ——
       句子形状读得懂, 错的是路径本身 (2026-11-05 用户口径)。
       这里比顶闸多一条"存在前缀之后紧跟 `\`"的续段判据 (onlyRed): 失败说明已经知道这句读不通,
       把 `D:\视频\不存在的东西` 说成"路径不存在"比说成"读不懂 不存在的东西"准;
       顶闸不带这一条, 否则 `D:\资料\视频` 那一族会被整句拦红 */
    {
        std::wstring bad;
        if (XjsAiAbsPathMissing(s, cx, &bad, true)) {
            if (kind) *kind = XJS_AIERR_PATH_MISSING;
            return bad;
        }
    }
    /* 单字母属性 (`有U属性的文件`): 报**那个词**。不认识的属性字母正是说不通的那一截,
       报成 `文件` 等于没说 (2026-10-23 实测) */
    for (size_t at = 0; at + 3 <= s.size(); at++) {
        if (s[at] >= 0x80 || !iswalpha(s[at])) continue;
        if (s.compare(at + 1, 2, L"属性") != 0) continue;
        if (at > 0 && (s[at - 1] >= 0x80 || iswalpha(s[at - 1]))) continue;   /* 前面还粘着字 = 不是这个词 */
        return s.substr(at, 3);
    }
    /* 颜色形容词 (`蓝色视频`): 引擎没有颜色列, 报**那个颜色词**本身最精确
       (用户改的是"蓝色"两个字, 报"颜色"还得再猜是哪句)。只在这句已经失败时走到,
       `蓝色星球.mp4` 这种读得通的句子不受影响。 */
    {
        static const wchar_t* const COLORS[] = {
            L"红色", L"橙色", L"黄色", L"绿色", L"青色", L"蓝色", L"紫色",
            L"黑色", L"白色", L"灰色", L"粉色", L"棕色", L"彩色", NULL
        };
        for (const wchar_t* const* c = COLORS; *c; c++) {
            if (s.find(*c) == std::wstring::npos) continue;
            if (kind) *kind = XJS_AIERR_NO_DIM_OTHER;
            return *c;
        }
    }
    /* 这一维引擎里根本没有 → 报**维度名**, 由界面换成"索引里没有这一列"的说法 */
    if (XjsAiNoDimDownloadTool(s)) {
        if (kind) *kind = XJS_AIERR_NO_DIM;
        return L"下载工具";
    }
    {
        std::wstring dim;
        if (XjsNlAiNoDimName(s, &dim)) {
            if (kind) *kind = XJS_AIERR_NO_DIM_OTHER;
            return dim;
        }
    }
    /* 周期说法 (`每周三` / `每月1号`): 库里没有时间列的"星期几"这一维, 但缺的是**表达方式**不是列,
       报整句比切在 `周` / `号` 上更能说明"这句得改成具体日期" */
    if (XjsAiRecurShape(XjsNlTrim(s))) return s;
    /* 统计动词 + 带个数的主体 (`统计3个视频`): 这一档不做个数, 报**整句**。
       切在 `个视频` 上只会让人以为数字写错了, 真正说不通的是"统计"和"有几个"这两件事不能同写 */
    {
        std::wstring st = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(s)));
        if (XjsAiStatVerbHead(&st) && XjsAiBareExactCount(st)) return s;
    }
    /* 裸确数计数若整句仍走到失败 (例如主体不是条件), 报整句, 别切成 `个视频` */
    if (XjsAiBareExactCount(s)) return s;
    /* 统计形状没留下主体 (`统计数量最多的文件夹`): 说不通的是整句, 别切成 `文件夹` */
    if (XjsAiStatNoSubject(s)) return s;
    /* 钟点区间形状 (`5点到3点`): 整句就是说不通的那一段, 别报成 `点` */
    if (XjsAiClockRangeLike(s)) return s;
    /* 正文条件套目录: 精确报出尾部类型词 (`文件夹`), 不报"夹"这种切半截的尾巴 */
    {
        std::wstring t = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(s)));
        bool contentLabel = false;
        for (const wchar_t* const* p = XJS_AI_CONTENT_LABELS; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0) { contentLabel = true; break; }
        }
        if (contentLabel) {
            size_t ts = 0;
            int d = 0;
            if (XjsNlTypeTail(t, &ts, &d) && ts > 0 && d != 0) return XjsNlTrim(t.substr(ts));
        }
    }
    for (size_t cut = s.size(); cut > 0; cut--) {
        std::vector<XjsNlAiCond> tmp;
        /* 失败定位是纯诊断 (尾巴文本不进任何断言/条件), 探测走**不带 ⑭ 重试**的原样链:
           逐前缀 × 15 路重试 = 一句失败几百遍全链, 语料实测单句百毫秒级 (2026-10-30)。
           前缀真的只在归一化后才成立时, 探测认不出 → 报的尾巴长一点, 定位语义不变 */
        /* 探测必须带**宿主注入的那份 ctx** (分类词典 / 触发词典 / 时间列开关 / 路径探针):
           传 XjsAiCtx{} 等于在"分类档不进、词典没教、时间列全开"的世界里定位错误 ——
           `分类是课件的视频` 的前缀 `分类是课件` 本该读得通 (真链路读得通、错在尾巴), 这里认不出
           就报出更长的尾巴; fields 缺省按"都开着"还会接受真链路拒掉的前缀 (2026-11-05 审计,
           与"红字要精确到不支持的那几个字"同一条口径)。⑭ 重试照旧不进 (本函数走的是
           ParseClausePositive, 不带归一化重试), 成本仍与原样链一致 */
        if (!XjsAiParseClausePositive(s.substr(0, cut), &tmp, cx)) continue;
        /* 纯类型词前缀 (`文件`) 不算有效定位: 它只是把错误往后推一个字
           (`文件名不是数字` 曾报成 `名不是数字`) */
        int d = -1;
        if (XjsNlTypeExpr(XjsNlTrim(s.substr(0, cut)), &d)) continue;
        const std::wstring rest = XjsNlTrim(s.substr(cut));
        if (!rest.empty()) {
            /* 尾巴不许切在类型词中间 (`只有文件的空文件夹` 曾报成 `夹`): 切点落在某个
               类型词内部时, 报整个类型词 —— 用户才看得懂该改哪一截 */
            static const wchar_t* const TW[] = { L"子文件夹", L"子目录", L"文件夹", L"目录", L"文件", NULL };
            const std::wstring tail = XjsNlTrim(s.substr(cut));
            for (const wchar_t* const* p = TW; *p; p++) {
                const size_t n = wcslen(*p);
                if (tail.size() >= n) continue;
                if (s.size() < n) continue;
                if (_wcsicmp(s.c_str() + s.size() - n, *p) != 0) continue;
                if (cut > s.size() - n) return *p;
            }
            return rest;
        }
        break;
    }
    return s;
}

/* ==================== 对外入口 ==================== */
/* 空格拆段重试 (2026-10-21 用户实锤: `昨天下载的视频 文件名没有中文` 读不懂, 把空格换成逗号却可以)。
   **空格默认不是分隔符** —— 字面量里可以带空格 (`文件名是hello world` 的正文就是那两个词), 所以这条
   只在整句读不懂之后才按空格再切一次: 每一段各自走一遍链路, **全部成立**才算这句成立;
   有一段不成或不成立任何条件 = 一段也不留, 交回调用方按原样报错 (口径与今天完全一致) */
static bool XjsAiSpaceSplit(const std::wstring& s, std::vector<XjsNlAiCond>* out, int* dangle,
                            std::wstring* dangTxt, const XjsAiCtx& cx,
                            const wchar_t* seps = L" \t\u3000") {
    std::vector<std::wstring> parts;
    for (size_t i = 0; i < s.size();) {
        size_t j = i;
        while (j < s.size() && !wcschr(seps, s[j])) j++;
        const std::wstring one = XjsNlTrim(s.substr(i, j - i));
        if (!one.empty()) parts.push_back(one);
        i = j + 1;
    }
    if (parts.size() < 2) return false;                   /* 没空格可切 = 别动 */
    const size_t mark = out->size();
    std::vector<XjsNlAiCond> got;
    for (const auto& p : parts) {
        std::vector<XjsNlAiCond> one;
        const int prevD = dangle ? *dangle : -1;
        if (!XjsAiParseClauseEx(p, &one, cx, dangle, dangTxt) || one.empty()) {
            /* 这一段读不懂: 触发词典认领 (消费点②) —— **以触发词收尾**才认, 认不了 = 整句
               仍按读不懂报。`录像软件 大于100M` 两段各走各的路 (一段词典一段尺寸) 靠的就是这里 */
            if (!XjsAiTryDictClause(p, &one, cx.dict, cx)) {
                out->resize(mark);
                return false;                                  /* 有一段不成 = 整句按读不懂报 */
            }
        }
        /* 两段各自挂了一个**不同**的段限定 = 同一句里说了两件冲突的事 (与句子级同一口径) */
        if (dangle && prevD >= 0 && *dangle >= 0 && *dangle != prevD) {
            out->resize(mark);
            return false;
        }
        for (const auto& e : one) got.push_back(e);
    }
    if (got.empty()) { out->resize(mark); return false; }
    for (const auto& e : got) XjsAiPush(out, e);
    return true;
}

/* 并列清单 `[A|B|C]` 的候选上限: 再多就不是"顺手列几个"而是拼错了, 红字比硬扛好 */
#define XJS_AI_BRACKET_MAX 8
/* 某一档的"任一"写法 (各档自己的并集口径, 没有就回假 = 这句不并列):
   正则 = `(?:A|B)` · 扩展名 = 顿号 · 路径 = 竖线 · 包含/统计 = `或` 分支 */
static bool XjsAiUnionValue(int dim, int pin, const std::vector<std::wstring>& vals, std::wstring* out) {
    if (vals.size() < 2 || out == NULL) return false;
    auto join = [&vals](const wchar_t* sep) {
        std::wstring j;
        for (size_t i = 0; i < vals.size(); i++) { if (i) j += sep; j += vals[i]; }
        return j;
    };
    if (pin == XMODE_REGEX) { *out = L"(?:" + join(L"|") + L")"; return true; }
    switch (dim) {
        case XQD_EXT: *out = join(L"、"); return true;
        case XQD_PATH: *out = join(L"|"); return true;
        case XQD_CONTAIN: case XQD_STAT: *out = join(L"或"); return true;
        default: return false;      /* 大小/时间/评分/属性/正文… 没有"任一"的写法, 不硬凑 */
    }
}
/* 这一子句是不是**并列清单**：是就展开成各候选分别走档、形状一致则并成一颗 (写进 *out)。
   **只在 @一句话 这一层认** —— `@文件名[正则]:[你好|您好]` 里那对方括号是 PCRE 的字符类,
   那是那一档自己的语法, 这里不许抢 (2026-10-22 用户口径"在 @一句话 里认成或清单, 不进正则")。
   以下情况一律回假, 让整句按老路报错 (红字精确到那一段, 不静默丢候选)：
   方括号里没有 `|` / 有空候选 / 候选多于上限 / 一句里两组清单 / 某个候选自己走不通 /
   各候选落到的档·匹配方式·匹配目标·排序钉不一致 / 那一档没有并集的写法 */
static bool XjsAiTryBracketList(const std::wstring& s, std::vector<XjsNlAiCond>* out,
                                 const XjsAiCtx& cx) {
    size_t b = s.find(L'[');
    const size_t ob = s.find(L'【');                          /* 全角也收 (`【A｜B】`) */
    if (ob != std::wstring::npos && (b == std::wstring::npos || ob < b)) b = ob;
    if (b == std::wstring::npos) return false;
    const bool wide = (s[b] == L'【');
    size_t be = wide ? s.find(L'】', b) : s.find(L']', b);
    if (be == std::wstring::npos || be <= b) return false;
    if (s.find(wide ? L'】' : L'[', be) != std::wstring::npos) return false;   /* 两组清单: 不展开第二组, 整句走老路 */
    std::wstring body = s.substr(b + 1, be - b - 1);
    for (auto& ch : body) if (ch == L'｜') ch = L'|';
    /* 清单候选是**字面量**不是正则片段: 体里带着 `\` 或 `[` 说明用户写的是正则素材
       (`[0-9|a-f]` 一类), 按候选拆开只会编出谁也不认识的条件 —— 回假让整句红字,
       正则请走 `@文件名[正则]:` (2026-11-13 审计) */
    if (body.find(L'\\') != std::wstring::npos || body.find(L'[') != std::wstring::npos) return false;
    if (body.find(L'|') == std::wstring::npos) return false;
    std::vector<std::wstring> alts;
    for (size_t i = 0; i <= body.size();) {
        const size_t at = body.find(L'|', i);
        const std::wstring one = XjsNlTrim(body.substr(i, at == std::wstring::npos ? std::wstring::npos : at - i));
        if (one.empty()) return false;
        alts.push_back(one);
        if (at == std::wstring::npos) break;
        i = at + 1;
    }
    if (alts.size() < 2 || alts.size() > XJS_AI_BRACKET_MAX) return false;
    const std::wstring head = XjsNlTrim(s.substr(0, b)), tail = XjsNlTrim(s.substr(be + 1));
    std::vector<XjsNlAiCond> merged;
    std::vector<std::vector<std::wstring>> vals;
    for (size_t i = 0; i < alts.size(); i++) {
        std::vector<XjsNlAiCond> cs;
        if (!XjsAiParseClause(head + alts[i] + tail, &cs, cx) || cs.empty()) return false;
        if (i == 0) { merged = cs; vals.assign(cs.size(), std::vector<std::wstring>()); }
        else if (cs.size() != merged.size()) return false;
        for (size_t k = 0; k < merged.size(); k++) {
            if (cs[k].dim != merged[k].dim || cs[k].pin != merged[k].pin ||
                cs[k].target != merged[k].target || cs[k].sortDir != merged[k].sortDir) return false;
            vals[k].push_back(cs[k].value);
        }
    }
    for (size_t k = 0; k < merged.size(); k++) {
        bool same = true;
        for (const auto& v : vals[k]) if (v != merged[k].value) { same = false; break; }
        if (same) continue;                                   /* 各候选在这一颗上写的同一个值: 并一次就够 */
        if (!XjsAiUnionValue(merged[k].dim, merged[k].pin, vals[k], &merged[k].value)) return false;
    }
    if (!out) return false;
    *out = merged;
    return true;
}
/* ---- 分类档进句子 (2026-10-23) ----
   合法值 = 宿主递进来的文件筛选器词典里那些分类名 (与那颗 `@分类:` 胶囊的 ∨ 清单同一份事实源,
   本模块不抄第二张表, 也不查引擎状态)。只认**点了分类标签**的写法, 名字必须整词对得上词典 ——
   对不上就回假 (红字), 不替用户猜一个相近的分类 (与排序档"有歧义回假"同一条纪律)。
   并集与排除归一成胶囊那侧认得的表达式 (`文档和图片` → `文档|图片`、`不是图片` → `!图片`):
   宿主的 XjsTypeExprSql 按同一套分隔符与取反前缀拆, 这里只负责把话说成它认得的形状 */
bool XjsAiTypeExprOf(std::wstring body, const std::vector<std::wstring>* types, std::wstring* expr,
                            bool allNeg = false) {
    /* `或` 必须排在 `或者` 后面: 替换按表序全文进行, `或` 在前会把 `或者` 啃成 `|者`。
       漏收裸 `或` 时 `分类是文档或图片` 整串成一个词, 词典等值比对必败 (2026-11-06 审计;
       否定歧义检查那张 UNI 表早收了 `或`, 两表不同步) */
    static const wchar_t* const SEP[] = { L"以及", L"或者", L"还是", L"或", L"和", L"与", L"及", L"、",
                                          L"，", L",", L"|", L"/", L" ", NULL };
    for (const wchar_t* const* p = SEP; *p; p++) {
        const size_t n = wcslen(*p);
        for (size_t at = body.find(*p); at != std::wstring::npos; at = body.find(*p, at + 1))
            body.replace(at, n, L"|");
    }
    std::wstring outExpr;
    for (size_t at = 0; at <= body.size();) {
        const size_t sep = body.find(L'|', at);
        const std::wstring one = XjsNlTrim(body.substr(at, sep == std::wstring::npos ? std::wstring::npos : sep - at));
        at = (sep == std::wstring::npos) ? body.size() + 1 : sep + 1;
        if (one.empty()) continue;
        static const wchar_t* const NEG[] = { L"不是", L"不含", L"不要", L"没有", L"非", L"!", L"！", L"not", NULL };
        bool notf = false;
        std::wstring term = one;
        for (const wchar_t* const* p = NEG; *p; p++) {
            const size_t n = wcslen(*p);
            if (term.size() >= n && _wcsnicmp(term.c_str(), *p, n) == 0) { notf = true; term.erase(0, n); break; }
        }
        term = XjsNlTrim(term);
        bool hit = false;
        for (const auto& t : *types) if (_wcsicmp(t.c_str(), term.c_str()) == 0) { hit = true; break; }
        if (!hit) return false;                       /* 有一个名字不在词典里 = 这一串读不懂 */
        if (!outExpr.empty()) outExpr += L'|';
        outExpr += (notf || allNeg ? L"!" : L"") + term;
    }
    if (outExpr.empty()) return false;
    *expr = outExpr;
    return true;
}
/* 整句 → 分类条件 (+ 剩下的话继续解析)。回真 = 这一句里分类那一截已经落成条件.
   词典从上下文里取 (递归到任何一层都在), 为空 = 这一档不进句子 */
static bool XjsAiTryTypeClause(const std::wstring& raw, std::vector<XjsNlAiCond>* out,
                               const XjsAiCtx& cx) {
    const std::vector<std::wstring>* types = cx.types;
    if (!types || types->empty() || cx.depth > 2) return false;
    static const wchar_t* const LABEL[] = { L"文件分类", L"分类", L"类别", L"种类", NULL };
    static const wchar_t* const LEAD[] = { L"属于", L"是", L"为", L"叫", L"：", L":", NULL };
    const std::wstring s = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(raw)));
    if (s.empty()) return false;
    std::wstring terms, tail, prefix;
    bool head = false;
    bool negAll = false;                              /* `不属于文档分类` = 排除那一类 (只允许单个名字) */
    for (const wchar_t* const* p = LABEL; *p && !head; p++) {          /* ① 标签打头: `分类是文档的文件` */
        const size_t n = wcslen(*p);
        if (s.size() <= n || _wcsnicmp(s.c_str(), *p, n) != 0) continue;
        std::wstring rest = XjsNlTrim(s.substr(n));
        for (const wchar_t* const* q = LEAD; *q; q++) {
            const size_t m = wcslen(*q);
            if (rest.size() >= m && _wcsnicmp(rest.c_str(), *q, m) == 0) { rest = XjsNlTrim(rest.substr(m)); break; }
        }
        const size_t de = rest.find(L'的');                            /* `的` 后面是剩下的话 (分类名里没有 `的`) */
        if (de != std::wstring::npos && de > 0) { terms = XjsNlTrim(rest.substr(0, de)); tail = XjsNlTrim(rest.substr(de + 1)); }
        else { terms = rest; }
        head = true;
    }
    if (!head) {                                                      /* ② 名字后面挂标签: `文档分类的文件` */
        for (const wchar_t* const* p = LABEL; *p; p++) {
            const size_t n = wcslen(*p);
            const size_t at = s.find(*p);
            if (at == std::wstring::npos || at == 0) continue;
            terms = XjsNlTrim(s.substr(0, at));
            /* 标签左边只有**最后一段**是分类名, 前面还挂着条件时它是前缀 (`大于10M的文档分类`
               的 `大于10M` / `回收站里的文档分类` 的 `回收站里`) —— 前缀自己也得是个成立的条件,
               不成立就整句回假 (不静默丢用户写的字) */
            {
                const size_t cut = terms.find_last_of(L" 的，,、");
                if (cut != std::wstring::npos) {
                    prefix = XjsNlTrim(terms.substr(0, cut));
                    terms = XjsNlTrim(terms.substr(cut + 1));
                }
            }
            static const wchar_t* const PRE[] = { L"属于", L"是", L"为", NULL };
            for (const wchar_t* const* q = PRE; *q; q++) {            /* `属于文档分类` 的 `属于` */
                const size_t m = wcslen(*q);
                if (terms.size() >= m && _wcsnicmp(terms.c_str(), *q, m) == 0) terms.erase(0, m);
            }
            for (const wchar_t* const* q = PRE; *q; q++) {
                const size_t m = wcslen(*q);
                if (terms.size() >= m && _wcsnicmp(terms.c_str() + terms.size() - m, *q, m) == 0)
                    terms.erase(terms.size() - m);
            }
            terms = XjsNlTrim(terms);
            static const wchar_t* const NOT[] = { L"不属于", L"不是", L"不含", L"没有", NULL };
            for (const wchar_t* const* q = NOT; *q; q++) {
                const size_t m = wcslen(*q);
                if (terms.size() >= m && _wcsnicmp(terms.c_str(), *q, m) == 0) {
                    negAll = true; terms = XjsNlTrim(terms.substr(m)); break;
                }
            }
            tail = XjsNlTrim(s.substr(at + n));
            while (!tail.empty() && tail[0] == L'的') tail = XjsNlTrim(tail.substr(1));
            break;
        }
    }
    if (terms.empty()) return false;
    std::wstring expr;
    static const wchar_t* const UNI[] = { L"和", L"与", L"及", L"或", L"、", L"|", L",", L"，", NULL };
    /* `不属于文档和图片分类` 有两种读法 (!A且!B / !(A或B)) —— 说了多个名字又整体取反 = 意思不定, 红字 */
    if (negAll) for (const wchar_t* const* q = UNI; *q; q++) if (terms.find(*q) != std::wstring::npos) return false;
    if (!XjsAiTypeExprOf(terms, types, &expr, negAll)) return false;
    std::vector<XjsNlAiCond> rest;                                    /* 剩下的话必须是**成立的条件**, 不许静默丢 */
    if (!tail.empty()) {
        std::vector<XjsNlAiCond> sub;
        if (!XjsAiParseClause(tail, &sub, cx.Next()) || sub.empty()) return false;
        for (const auto& c : sub) rest.push_back(c);
    }
    std::vector<XjsNlAiCond> pre;                                     /* 标签左边挂着的条件 (`大于10M的文档分类`) */
    if (!prefix.empty()) {
        std::vector<XjsNlAiCond> sub;
        if (!XjsAiParseClause(prefix, &sub, cx.Next()) || sub.empty()) return false;
        for (const auto& c : sub) pre.push_back(c);
    }
    for (const auto& e : pre) XjsAiPush(out, e);
    XjsNlAiCond c;
    c.dim = XQD_TYPE;
    c.value = expr;
    c.pin = -1;
    XjsAiPush(out, c);
    for (const auto& e : rest) XjsAiPush(out, e);
    return true;
}

/* `<右界=现在/未来的时间词> + (弱副词)? + 没 + <时间动词>(过)` → `<时间词>以前<动词>(过)`
   (`今年没打开过` → `今年以前打开过` = "最后打开在窗口之前" —— 时间列存的是**最后一次**
   动作时刻, 窗口右界到现在之间不可能出现时间戳, 所以单段精确等价, 不需要两段 OR)。
   `去年没打开过` **不归一**: 那种窗口否定真是两段 OR (去年以前 ∨ 今年以来) 装不下一颗,
   收了就是把"今年打开过、去年没打开过"的文件漏掉 —— 照旧红字。
   只在句级归一重拆里启用 (原样读不通之后), 名字里真写着 `没` 的句子不受影响 */
static std::wstring XjsAiNormNegTime(const std::wstring& sIn) {
    /* 右界 = 现在/未来的一族 (`今年` 右界是明年元旦 > 现在; `去年` 右界是今年元旦 < 现在) */
    static const wchar_t* const T[] = {
        L"这个月", L"这个礼拜", L"这个星期", L"今年", L"本年", L"本月", L"这月",
        L"今天", L"今日", L"这周", L"这星期", L"本周", L"现在", L"最近", L"近期", NULL };
    /* `没` 前面的弱副词 (`今年还没打开过` / `今年一直没打开过`) 剥掉再认时间词, 归一时保留 */
    static const wchar_t* const ADV[] = {
        L"一直", L"始终", L"压根", L"从来", L"还", L"都", L"也", L"就", NULL };
    std::wstring t = sIn;
    for (size_t at = 0; (at = t.find(L'没', at)) != std::wstring::npos; at++) {
        size_t k = at;                                        /* 从 `没` 往左扫 */
        for (bool adv = true; adv && k > 0;) {
            adv = false;
            for (const wchar_t* const* p = ADV; *p; p++) {
                const size_t n = wcslen(*p);
                if (k >= n && t.compare(k - n, n, *p) == 0) { k -= n; adv = true; break; }
            }
        }
        bool hitT = false;
        for (const wchar_t* const* p = T; *p; p++) {
            const size_t n = wcslen(*p);
            if (k >= n && t.compare(k - n, n, *p) == 0) { hitT = true; break; }
        }
        if (!hitT) continue;
        bool hitV = false;
        for (const XjsAiTimeVerb* v = XJS_AI_TIME_VERBS; v->w; v++) {   /* 时间档动词表 = 单一事实源 */
            const size_t n = wcslen(v->w);
            if (t.compare(at + 1, n, v->w) == 0) { hitV = true; break; }
        }
        if (!hitV) continue;
        t.replace(at, 1, L"以前");                            /* `没` → `以前`, 动词/尾段原样 */
        at += 2;
    }
    return t;
}
/* 句级归一重拆 (2026-11-06 用户实锤 `找出去年修改过但今年没打开过的项目文档`):
   原样与空格/顿号拆段都读不通时最后试一把 ——
   ① 句中 `但/但是` → `并且` (子句切分符): "但是"在包含档值里本来就是 AND
      (`没有文件夹但是有视频`), 语义等价; 只在原样读不通后才改写, 那族包含档整句读得通,
      走不到这里。**不收 `不过`** —— `不过100M` 是"不超过"(尺寸档前置算子), 换成
      连接词就把大小条件毁了。
   ② `XjsAiNormNegTime`: 时间否定 → `以前`。
   归一后按子句分隔重切, **逐段全部成立才收**; 一段不成 = 回假 (原样那一路的词典认领/报错照旧) */
static bool XjsAiTryNormResplit(const std::wstring& s, std::vector<XjsNlAiCond>* out,
                                const XjsAiCtx& cx, size_t mark) {
    std::wstring t = s;
    static const wchar_t* const BUT[] = { L"但是", L"但", NULL };
    for (const wchar_t* const* p = BUT; *p; p++)
        for (size_t at; (at = t.find(*p)) != std::wstring::npos; )
            t.replace(at, wcslen(*p), L"并且");
    t = XjsAiNormNegTime(t);
    if (t == s) return false;
    std::vector<std::wstring> pieces;
    XjsAiClauses(t, &pieces);
    std::vector<XjsNlAiCond> nc;
    for (const auto& p : pieces) {
        if (p.empty()) continue;
        std::vector<XjsNlAiCond> one;
        if (!XjsAiParseClauseEx(p, &one, cx, NULL, NULL) || one.empty()) return false;
        for (const auto& e : one) XjsAiPush(&nc, e);
    }
    if (nc.empty()) return false;
    out->resize(mark);                                       /* 原样那一路推进的半截条件收回 */
    for (const auto& e : nc) XjsAiPush(out, e);
    return true;
}

/* top-N 尾巴里的纯排序词（`前10个最新的图片` / `前20个评分最高的图片`）：
   没有筛选条件，只把 ORDER BY 接到 LIMIT 前面；`最新/最旧/最大/最小/评分最高` 都认。 */
static bool XjsAiTopNOrder(const std::wstring& cond, std::wstring* orderBy) {
    static const struct { const wchar_t* word; const wchar_t* order; } T[] = {
        { L"修改时间最晚", L"ModTime DESC" }, { L"修改时间最早", L"ModTime ASC" },
        { L"创建时间最晚", L"CreateTime DESC" }, { L"创建时间最早", L"CreateTime ASC" },
        { L"访问时间最晚", L"AccessTime DESC" }, { L"访问时间最早", L"AccessTime ASC" },
        { L"时间最晚", L"ModTime DESC" }, { L"时间最早", L"ModTime ASC" },
        { L"最新", L"ModTime DESC" }, { L"最近", L"ModTime DESC" }, { L"最近修改", L"ModTime DESC" },
        { L"最早修改", L"ModTime ASC" }, { L"最晚修改", L"ModTime DESC" },
        { L"最早创建", L"CreateTime ASC" }, { L"最晚创建", L"CreateTime DESC" },
        { L"最早访问", L"AccessTime ASC" }, { L"最晚访问", L"AccessTime DESC" },
        { L"最旧", L"ModTime ASC" }, { L"最早", L"ModTime ASC" },
        { L"创建时间最新", L"CreateTime DESC" }, { L"创建时间最旧", L"CreateTime ASC" },
        { L"修改时间最新", L"ModTime DESC" }, { L"修改时间最旧", L"ModTime ASC" },
        { L"访问时间最新", L"AccessTime DESC" }, { L"访问时间最旧", L"AccessTime ASC" },
        { L"最大", L"Size DESC" }, { L"最小", L"Size ASC" },
        { L"评分最高", L"Score DESC" }, { L"高分", L"Score DESC" },
        { L"评分最低", L"Score ASC" }, { L"低分", L"Score ASC" },
        /* 长度排序：`前5个文件名最长的文件` / `前5个路径最长的文件`。
           LENGTH() 在分组维已实测可执行，这里只把它接到 top-N 的 ORDER BY。 */
        { L"文件名最长", L"LENGTH(FName) DESC" }, { L"名字最长", L"LENGTH(FName) DESC" },
        { L"名称最长", L"LENGTH(FName) DESC" },
        { L"文件名最短", L"LENGTH(FName) ASC" }, { L"名字最短", L"LENGTH(FName) ASC" },
        { L"名称最短", L"LENGTH(FName) ASC" },
        { L"完整路径最长", L"LENGTH(ParentPath) DESC" }, { L"路径最长", L"LENGTH(ParentPath) DESC" },
        { L"完整路径最短", L"LENGTH(ParentPath) ASC" }, { L"路径最短", L"LENGTH(ParentPath) ASC" },
        { NULL, NULL }
    };
    for (const auto* t = T; t->word; t++)
        if (cond == t->word) { *orderBy = t->order; return true; }
    return false;
}

/* top-N 尾巴里的名称/路径/正文条件（`前5个名字包含报告的文件`）：
   支持包含/不包含、以…开头/结尾，以及同一列的 `或者` 并集；值里的 SQL 单引号翻倍。
   含 `并且` 等复合连接词时返回 false，让外层先拆条件，绝不把 `报告并且大于1M`
   当成一个文件名。 */
static bool XjsAiTopNLikeSql(const std::wstring& cond, std::string* where) {
    struct Subj { const wchar_t* word; const char* col; };
    static const Subj SUBJ[] = {
        { L"文件名", "FName" }, { L"名字", "FName" }, { L"名称", "FName" },
        { L"路径", "ParentPath" }, { L"内容", "FileContent" }, { L"正文", "FileContent" },
        { NULL, NULL }
    };
    for (const Subj* s = SUBJ; s->word; s++) {
        const size_t n = wcslen(s->word);
        if (cond.size() <= n || cond.compare(0, n, s->word) != 0) continue;
        std::wstring rest = XjsNlTrim(cond.substr(n));
        if (rest.empty()) return false;
        bool neg = false;
        int mode = 0;   /* 0=包含 1=前缀 2=后缀 */
        if (rest.rfind(L"不包含", 0) == 0) { neg = true; rest = XjsNlTrim(rest.substr(3)); }
        else if (rest.rfind(L"包含", 0) == 0) { rest = XjsNlTrim(rest.substr(2)); }
        else if (rest.rfind(L"以", 0) == 0) {
            rest = XjsNlTrim(rest.substr(1));
            if (rest.size() > 2 && rest.compare(rest.size() - 2, 2, L"开头") == 0) {
                mode = 1; rest = XjsNlTrim(rest.substr(0, rest.size() - 2));
            } else if (rest.size() > 2 && rest.compare(rest.size() - 2, 2, L"结尾") == 0) {
                mode = 2; rest = XjsNlTrim(rest.substr(0, rest.size() - 2));
            } else return false;
        } else if (rest.rfind(L"开头是", 0) == 0) { mode = 1; rest = XjsNlTrim(rest.substr(3)); }
        else if (rest.rfind(L"结尾是", 0) == 0) { mode = 2; rest = XjsNlTrim(rest.substr(3)); }
        else return false;
        if (rest.empty()) return false;
        const bool simultaneous = rest.rfind(L"同时包含", 0) == 0;
        if (!simultaneous &&
            (rest.find(L"并且") != std::wstring::npos || rest.find(L"而且") != std::wstring::npos ||
             rest.find(L"同时") != std::wstring::npos))
            return false;
        auto likeOne = [&](const std::wstring& one) -> std::string {
            std::wstring lit = L"'";
            if (mode != 1) lit += L'%';
            for (wchar_t c : one) {
                if (c == L'\'') lit += L"''";
                else lit += c;
            }
            if (mode != 2) lit += L'%';
            lit += L"'";
            return std::string(s->col) + (neg ? " NOT LIKE " : " LIKE ") + XjsNlUtf16ToUtf8(lit);
        };
        /* `名字同时包含报告和2024`：两个关键词都要命中，是 AND 不是 OR。只在
           `同时包含` 这一形里认，普通 `包含A和B` 仍按单个文件名处理。 */
        if (simultaneous) {
            rest = XjsNlTrim(rest.substr(4));
            std::vector<std::wstring> vals;
            size_t start = 0;
            for (;;) {
                size_t cut = std::wstring::npos, cutLen = 0;
                static const wchar_t* const SEPS[] = { L"以及", L"和", L"与", L"、", NULL };
                for (const wchar_t* const* sp = SEPS; *sp; sp++) {
                    const size_t at = rest.find(*sp, start);
                    if (at != std::wstring::npos && (cut == std::wstring::npos || at < cut)) {
                        cut = at; cutLen = wcslen(*sp);
                    }
                }
                const std::wstring one = XjsNlTrim(rest.substr(start, cut == std::wstring::npos ? std::wstring::npos : cut - start));
                if (one.empty()) return false;
                vals.push_back(one);
                if (cut == std::wstring::npos) break;
                start = cut + cutLen;
            }
            if (vals.size() < 2) return false;
            std::string out = "(";
            for (size_t k = 0; k < vals.size(); k++) {
                if (k) out += " AND ";
                out += likeOne(vals[k]);
            }
            out += ")";
            *where = out;
            return true;
        }
        if (neg || mode != 0) { *where = likeOne(rest); return true; }
        std::vector<std::wstring> alts;
        size_t start = 0;
        for (;;) {
            const size_t cut = rest.find(L"或者", start);
            const std::wstring one = XjsNlTrim(rest.substr(start, cut == std::wstring::npos ? std::wstring::npos : cut - start));
            if (one.empty()) return false;
            alts.push_back(one);
            if (cut == std::wstring::npos) break;
            start = cut + 2;
        }
        if (alts.size() == 1) { *where = likeOne(alts[0]); return true; }
        std::string out = "(";
        for (size_t k = 0; k < alts.size(); k++) {
            if (k) out += " OR ";
            out += likeOne(alts[k]);
        }
        out += ")";
        *where = out;
        return true;
    }
    /* `名字以报告开头并且以2024结尾` 拆开后第二截只剩 `以2024结尾`：裸前缀/后缀
       默认按文件名，不把 `以` 当成别的维度。 */
    if (cond.rfind(L"以", 0) == 0 || cond.rfind(L"包含", 0) == 0 || cond.rfind(L"不包含", 0) == 0)
        return XjsAiTopNLikeSql(std::wstring(L"名字") + cond, where);
    return false;
}

/* top-N 尾巴里带普通条件的窄组合（`前5个大于100M的视频` / `前10个最近修改的文件`）：
   只接三个已经在叶子层有 SQL 编译器的维度（大小/时间/评分），其余仍按“整句 top-N”失败，
   不在这里偷偷丢掉用户说过的条件。返回空串 = 这一截不认识。 */
static std::string XjsAiTopNCondSql(const std::wstring& cond, std::wstring* orderBy);
static std::string XjsAiTopNCondSqlOne(const std::wstring& cond, std::wstring* orderBy) {
    if (cond.empty()) return std::string();
    {
        std::wstring psql;
        if (XjsAiPathLengthSql(cond, &psql)) return XjsNlUtf16ToUtf8(psql);
    }
    /* 属性条件（`前10个只读文件` / `前10个隐藏文件`）：与 `@属性:` 胶囊共用
       XjsNlAttrTermLetter 的字母表，直接在 SQL 档上用 FAttr 位测试。 */
    {
        bool neg = false;
        wchar_t letter = 0;
        if (XjsNlAttrTermLetter(cond, &neg, &letter) && letter) {
            std::string w = "FAttr ";
            w += neg ? "!~ '" : "~ '";
            w += (char)letter;
            w += "'";
            return w;
        }
    }
    auto whereOf = [](const std::string& q) -> std::string {
        const std::string pre = std::string(XJS_SQL_ALLTABLE) + " WHERE ";
        if (q.compare(0, pre.size(), pre) == 0) return q.substr(pre.size());
        return q;
    };
    {
        std::string like;
        if (XjsAiTopNLikeSql(cond, &like)) return like;
    }
    /* `前10个文件名是纯数字的文件` / `前10个名字长度大于10的文件`：尾段本身就是名称档
       认得的规则/长度说法，借同一份 XjsAiTextFeatures 编成正则，不再另抄一张特征表。
       只收恰好一颗名称正则条件；多颗/带外层类型的结果不在这里猜。 */
    {
        std::vector<XjsNlAiCond> fc;
        if (XjsAiTextFeatures(cond, XJS_AI_NAME_LABELS, XQD_NAME, &fc) && fc.size() == 1 &&
            fc[0].dim == XQD_NAME && fc[0].pin == XMODE_REGEX && !fc[0].value.empty()) {
            std::wstring q = L"FName ~ '";
            for (wchar_t ch : fc[0].value) {
                if (ch == L'\'') q += L"''";
                else q += ch;
            }
            q += L"'";
            return XjsNlUtf16ToUtf8(q);
        }
    }
    /* `前10个C盘里的视频` / `前5个D盘里的压缩包`：top-N 尾巴里的盘符范围，
       与路径档一样按 ParentPath 前缀收；只认裸盘符 + 里/上/中，不猜别的路径别名。
       盘符后面还挂着条件 (`C盘里大于100M` / `D盘里最近修改`) 时递归编后半段，
       再用 AND 合起来，不把 `大于100M` 丢成路径字面量。 */
    if (cond.size() >= 2 && ((cond[0] >= L'A' && cond[0] <= L'Z') ||
                             (cond[0] >= L'a' && cond[0] <= L'z')) && cond[1] == L'盘') {
        size_t p = 2;
        if (p < cond.size() && (cond[p] == L'里' || cond[p] == L'上' || cond[p] == L'中')) p++;
        const wchar_t drive = (wchar_t)towupper(cond[0]);
        std::wstring q = L"ParentPath LIKE '";
        q += drive;
        q += L":%'";
        const std::wstring rest = XjsNlTrim(cond.substr(p));
        if (rest.empty()) return XjsNlUtf16ToUtf8(q);
        std::wstring subOrder;
        const std::string sub = XjsAiTopNCondSql(rest, &subOrder);
        if (sub.empty()) return std::string();
        if (!subOrder.empty()) *orderBy = subOrder;
        return XjsNlUtf16ToUtf8(q) + " AND (" + sub + ")";
    }
    {
        const std::string d = XjsNlDepthSql(cond);
        if (!d.empty()) return whereOf(d);
        const std::string c = XjsNlDocCountSql(cond);
        if (!c.empty()) return whereOf(c);
    }
    /* `前5个扩展名是dwg的文件`：扩展名/类型/后缀的等值条件在 top-N 尾巴里也收。 */
    {
        static const wchar_t* const LBL[] = { L"扩展名是", L"格式是", L"后缀是", L"类型是", NULL };
        for (const wchar_t* const* p = LBL; *p; p++) {
            const size_t n = wcslen(*p);
            if (cond.size() <= n || cond.compare(0, n, *p) != 0) continue;
            const std::wstring val = XjsNlTrim(cond.substr(n));
            if (val.empty()) break;
            // TypeExprOf / ExtSql: 值不在已知类型表就不猜；扩展名档会原样收。
            const std::string ext = XjsNlExtSql("Ext", val);
            if (!ext.empty()) return whereOf(ext);
            break;
        }
    }
    if (cond.find(L"评分") != std::wstring::npos || cond.find(L'分') != std::wstring::npos) {
        const std::string q = XjsNlScoreSql("Score", cond);
        if (!q.empty()) return whereOf(q);
    }
    /* `大于1G小于2G` 是两条独立的尺寸叶子，整段交给一个叶子会读不懂；在第二个
       比较词处切开，两边都成立才收。 */
    static const wchar_t* const RANGE_CUT[] = { L"小于", L"不到", L"最多", L"不超过", NULL };
    for (const wchar_t* const* c = RANGE_CUT; *c; c++) {
        const size_t at = cond.find(*c);
        if (at == std::wstring::npos || at == 0) continue;
        const std::string q1 = XjsNlSizeSql("Size", XjsNlTrim(cond.substr(0, at)));
        const std::string q2 = XjsNlSizeSql("Size", XjsNlTrim(cond.substr(at)));
        if (!q1.empty() && !q2.empty()) return whereOf(q1) + " AND " + whereOf(q2);
        break;
    }
    const std::string q = XjsNlSizeSql("Size", cond);
    if (!q.empty()) return whereOf(q);
    const char* col = cond.find(L"创建") != std::wstring::npos ? "CreateTime"
                    : cond.find(L"访问") != std::wstring::npos ? "AccessTime" : "ModTime";
    const std::string t = XjsNlTimeSql(col, cond);
    if (!t.empty()) {
        *orderBy = XjsNlUtf8To16(col) + L" DESC";
        return whereOf(t);
    }
    return std::string();
}

/* top-N 尾巴的复合条件：先按 `并且/而且/同时` 拆成多条，再逐条交给单条件编译器。
   任何一段不认识就整条失败，宁红不把 `名字包含报告并且大于1M` 当成一个文件名。 */
static std::string XjsAiTopNCondSql(const std::wstring& cond, std::wstring* orderBy) {
    orderBy->clear();
    static const wchar_t* const ANDS[] = { L"并且", L"而且", L"同时", NULL };
    std::vector<std::wstring> parts;
    size_t start = 0;
    for (;;) {
        size_t cut = std::wstring::npos;
        for (const wchar_t* const* a = ANDS; *a; a++) {
            const size_t at = cond.find(*a, start);
            if (at == std::wstring::npos) continue;
            /* `文件名同时包含报告和2024` 里的 `同时` 是谓语的一部分，不是两个条件的分隔符；
               整段留给单条件编译器按两个 LIKE 的 AND 处理。 */
            if (std::wstring(*a) == L"同时" && cond.compare(at, 4, L"同时包含") == 0) continue;
            if (cut == std::wstring::npos || at < cut) cut = at;
        }
        const std::wstring one = XjsNlTrim(cond.substr(start, cut == std::wstring::npos ? std::wstring::npos : cut - start));
        if (one.empty()) return std::string();
        std::wstring p = one;
        if (p.size() > 1 && (p[0] == L'是' || p[0] == L'为')) p = XjsNlTrim(p.substr(1));
        if (p == L"没有文件" || p == L"没有子文件" || p == L"没有文件了") p = L"子文件数=0";
        else if (p == L"没有子文件夹" || p == L"没有子目录") p = L"子目录数=0";
        parts.push_back(p);
        if (cut == std::wstring::npos) break;
        start = cut + 2;
    }
    if (parts.size() == 1) return XjsAiTopNCondSqlOne(parts[0], orderBy);
    std::string sql;
    for (const std::wstring& p : parts) {
        const std::string one = XjsAiTopNCondSqlOne(p, orderBy);
        if (one.empty()) return std::string();
        if (!sql.empty()) sql += " AND ";
        sql += "(" + one + ")";
    }
    return sql;
}

/* `前10个视频` / `前十个视频` / `只看前10个视频` / `前100个文件`：
   引擎的普通筛选链没有 LIMIT，但 SQL 档本身支持 LIMIT。这里收**整句 top-N**，以及
   `前5个大于100M的视频` / `前10个最近修改的文件` 这类“数量 + 的 + 类型”尾巴；
   直接编一条 `SELECT ... LIMIT n`，不把 `前N` 混进普通条件链（混进去会被当成字面量或静默丢掉）。
   `文件` = 只要非目录；其余尾部交给 XjsNlExtSql 认格式（视频/图片/PDF…）。 */
/* top-N 尾巴里的系统文件夹范围（`前5个我的下载里的文档` / `前10个桌面和下载里的图片`）：
   与盘符分支同一思路，路径本身交给宿主按规范名换成本机路径，类型/剩余条件仍由
   XjsAiTopNCondSql 编成 SQL。方括号并集形由 XjsAiNormalizeSysFolderUnion 生成。 */
static bool XjsAiTopNSysPathCond(const std::wstring& cond, std::wstring* path, std::wstring* rest) {
    std::wstring s = XjsNlTrim(cond);
    auto canonName = [](const std::wstring& raw, std::wstring* out) {
        if (raw == L"文档夹") { *out = L"文档"; return true; }
        if (raw == L"图片夹") { *out = L"图片"; return true; }
        if (raw == L"视频夹") { *out = L"视频"; return true; }
        if (raw == L"音乐夹") { *out = L"音乐"; return true; }
        if (XjsNlSysFolderCanon(raw, out)) return true;
        if (XjsNlSysFolderIsCanon(raw)) { *out = raw; return true; }
        return false;
    };
    /* 纯方位壳 (`里`/`上`/`中`) 剥完会空，XjsNlStripLocShells 按“剥完必须还剩字”拒绝；
       这里把“整段就是一个壳”单独认成空，和后面还挂条件 (`里大于100M`) 分开。 */
    auto stripHeadShell = [](std::wstring* t) {
        if (t->empty() || (*t)[0] == L'的') return;
        if (*t == L"里" || *t == L"上" || *t == L"中" || *t == L"内") {
            t->clear();
            return;
        }
        if (XjsNlLocShellAt(t->c_str(), t->size(), 0, true, true) == t->size()) {
            t->clear();
            return;
        }
        XjsNlStripLocShells(t, true);
    };
    if (s.size() > 3 && s[0] == L'[') {
        const size_t close = s.find(L']');
        if (close == std::wstring::npos || close <= 1 || close + 1 >= s.size()) return false;
        std::wstring list;
        size_t start = 1;
        for (;;) {
            const size_t bar = s.find(L'|', start);
            const std::wstring one = XjsNlTrim(s.substr(start, bar == std::wstring::npos ? std::wstring::npos : bar - start));
            std::wstring c;
            if (one.empty() || !canonName(one, &c)) return false;
            if (!list.empty()) list += L'|';
            list += c;
            if (bar == std::wstring::npos) break;
            start = bar + 1;
        }
        std::wstring tail = s.substr(close + 1);
        stripHeadShell(&tail);
        while (!tail.empty() && tail[0] == L'的') tail.erase(0, 1);
        *path = list;
        *rest = XjsNlTrim(tail);
        return true;
    }
    /* top-N 在归一化之前先跑，`桌面和下载里` / `桌面、下载和文档里` 还没折成方括号；
       这里按“可归一文件夹名 + 连接词”逐段吃，至少两个名字才算并集。 */
    {
        static const wchar_t* const SEP[] = { L"以及", L"和", L"与", L"及", L"跟", L"、", NULL };
        std::vector<std::wstring> names;
        bool hasReal = false, ok = false;
        size_t pos = 0;
        while (pos < s.size()) {
            size_t bestLen = 0;
            std::wstring best;
            for (size_t len = s.size() - pos; len >= 2; len--) {
                std::wstring c;
                if (!canonName(s.substr(pos, len), &c)) continue;
                bestLen = len;
                best = c;
                hasReal = hasReal || !(best == L"文档" || best == L"图片" || best == L"视频" || best == L"音乐") ||
                          s.substr(pos, len) != best;
                break;
            }
            if (!bestLen) break;
            names.push_back(best);
            pos += bestLen;
            if (pos >= s.size()) { ok = names.size() >= 2; break; }
            if (s[pos] == L'的' || XjsNlLocShellAt(s.c_str(), s.size(), pos, true, true) > 0) {
                ok = names.size() >= 2;
                break;
            }
            size_t sepLen = 0;
            for (const wchar_t* const* sp = SEP; *sp; sp++)
                if (s.compare(pos, wcslen(*sp), *sp) == 0) { sepLen = wcslen(*sp); break; }
            if (!sepLen) break;
            pos += sepLen;
        }
        if (ok && hasReal) {
            std::wstring list;
            for (const auto& c : names) {
                if (!list.empty()) list += L'|';
                list += c;
            }
            std::wstring tail = s.substr(pos);
            stripHeadShell(&tail);
            while (!tail.empty() && tail[0] == L'的') tail.erase(0, 1);
            *path = list;
            *rest = XjsNlTrim(tail);
            return true;
        }
    }
    /* 取最长可归一前缀，避免 `下载文件夹` 被截成 `下载` 后把 `文件夹` 留进剩余条件。 */
    for (size_t len = s.size(); len >= 2; len--) {
        std::wstring canon;
        if (!XjsNlSysFolderCanon(s.substr(0, len), &canon)) {
            /* 裸规范名 (`文档`/`视频`) 只在后面紧跟方位壳时按文件夹认；裸格式词仍归扩展名。 */
            if (!XjsNlSysFolderIsCanon(s.substr(0, len))) continue;
            canon = s.substr(0, len);
        }
        std::wstring tail = s.substr(len);
        if (!tail.empty() && tail[0] != L'的') {
            if (XjsNlLocShellAt(tail.c_str(), tail.size(), 0, true, true) == tail.size())
                tail.clear();
            else if (!XjsNlStripLocShells(&tail, true))
                continue;
        }
        while (!tail.empty() && tail[0] == L'的') tail.erase(0, 1);
        *path = canon;
        *rest = XjsNlTrim(tail);
        return true;
    }
    return false;
}

static bool XjsAiTopN(const std::wstring& in, std::vector<XjsNlAiCond>* out) {
    std::wstring s = XjsNlTrim(in);
    /* b186：`D盘里总大小最大的空文件夹` 没有数量词，但 `最大的` 是单数语义，
       先折成 `前1个…`，与 `前5个D盘里总大小最大的空文件夹` 共用下面的盘符 SQL。 */
    if (s.size() > 4 && ((s[0] >= L'A' && s[0] <= L'Z') || (s[0] >= L'a' && s[0] <= L'z')) &&
        s[1] == L'盘' && s[0] != L'前') {
        size_t p = 2;
        if (p < s.size() && (s[p] == L'里' || s[p] == L'上' || s[p] == L'中')) p++;
        const std::wstring rest = XjsNlTrim(s.substr(p));
        const bool hasOrder = rest.find(L"最大") != std::wstring::npos ||
                              rest.find(L"最小") != std::wstring::npos ||
                              rest.find(L"排序") != std::wstring::npos;
        const bool dirTail =
            (rest.size() >= 4 && (rest.compare(rest.size() - 4, 4, L"空文件夹") == 0 ||
                                  rest.compare(rest.size() - 4, 4, L"非空文件夹") == 0)) ||
            (rest.size() >= 3 && (rest.compare(rest.size() - 3, 3, L"空目录") == 0 ||
                                  rest.compare(rest.size() - 3, 3, L"非空目录") == 0));
        if (hasOrder && dirTail) s = L"前1个" + s;
    }
    /* b182：空目录 top-N 的口语顺序/同义词，先折成 `前N个…空文件夹` 再走同一套。
       只对空文件夹/空目录放行，避免把普通 `最大的5个文件`、`前5个没有文件的文件夹`
       改成严格空目录。 */
    {
        auto takeNum = [](const std::wstring& t, size_t at, size_t* end) {
            size_t p = at;
            while (p < t.size() && (iswdigit(t[p]) || XjsNlIsCnNum(t[p]))) p++;
            *end = p;
            return t.substr(at, p - at);
        };
        static const wchar_t* const ADJ[] = {
            L"总大小最大的", L"总体积最大的", L"占用空间最大的", L"体积最大的", L"容量最大的",
            L"总大小最小的", L"总体积最小的", L"占用空间最小的", L"体积最小的", L"容量最小的",
            L"最大的", L"最小的", NULL
        };
        for (const wchar_t* const* a = ADJ; *a; a++) {
            const size_t n = wcslen(*a);
            if (s.size() <= n || s.compare(0, n, *a) != 0) continue;
            size_t numEnd = 0;
            const std::wstring num = takeNum(s, n, &numEnd);
            if (num.empty() || numEnd >= s.size() || s[numEnd] != L'个') break;
            const std::wstring rest = XjsNlTrim(s.substr(numEnd + 1));
            /* b185：形容词前置的尾巴可以再带排序段（`最大的5个空文件夹按名称排序`），
               先把尾巴拆成“目录种类 + 尾部排序”，统一折成 `前N个最大的…`。 */
            static const wchar_t* const TAIL_SORT[] = {
                L"并按名称排序", L"并按大小排序", L"按名称排序", L"按大小排序", NULL
            };
            std::wstring base = rest;
            std::wstring tailSort;
            for (const wchar_t* const* q = TAIL_SORT; *q; q++) {
                const size_t qn = wcslen(*q);
                if (base.size() > qn && base.compare(base.size() - qn, qn, *q) == 0) {
                    tailSort = *q;
                    base = XjsNlTrim(base.substr(0, base.size() - qn));
                    break;
                }
            }
            if (base == L"空文件夹" || base == L"空目录" ||
                base == L"没有文件的文件夹" || base == L"没有文件的目录" ||
                base == L"空的文件夹" || base == L"空的目录" ||
                base == L"非空文件夹" || base == L"非空目录") {
                s = L"前" + num + L"个" + *a + base + tailSort;
            }
            break;
        }
        /* `前5个总大小最大的没有文件的文件夹` / `…空的文件夹`：只在容量排序的
           top-N 尾巴里把同义词折成严格空目录；裸 `前5个没有文件的文件夹` 仍走
           ChildFileCount=0 的旧语义，不在这里升格。 */
        if ((s.compare(0, 1, L"前") == 0 || s.compare(0, 1, L"头") == 0) &&
            (s.find(L"总大小") != std::wstring::npos || s.find(L"总体积") != std::wstring::npos ||
             s.find(L"体积") != std::wstring::npos || s.find(L"容量") != std::wstring::npos ||
             s.find(L"占用空间") != std::wstring::npos || s.find(L"最大") != std::wstring::npos ||
             s.find(L"最小") != std::wstring::npos)) {
            static const struct { const wchar_t* from; const wchar_t* to; } SYN[] = {
                { L"没有文件的文件夹", L"空文件夹" }, { L"空的文件夹", L"空文件夹" },
                { L"没有文件的目录", L"空目录" }, { L"空的目录", L"空目录" },
                { NULL, NULL }
            };
            for (const auto* y = SYN; y->from; y++) {
                const size_t n = wcslen(y->from);
                if (s.size() > n && s.compare(s.size() - n, n, y->from) == 0) {
                    s.replace(s.size() - n, n, y->to);
                    break;
                }
            }
        }
        /* `前5个按总大小排序的空文件夹`：把数量后的排序前缀折算成容量极值，
           让 `XjsAiTopNOrder`/空目录容量分支继续统一处理。 */
        if (s.compare(0, 1, L"前") == 0) {
            size_t numEnd = 0;
            const std::wstring num = takeNum(s, 1, &numEnd);
            if (!num.empty() && numEnd < s.size() && s[numEnd] == L'个') {
                std::wstring rest = XjsNlTrim(s.substr(numEnd + 1));
                static const struct { const wchar_t* from; const wchar_t* to; } SORT[] = {
                    { L"按总大小从大到小排序的", L"总大小最大的" },
                    { L"按体积从大到小排序的", L"体积最大的" },
                    { L"按占用空间从大到小排序的", L"占用空间最大的" },
                    { L"按容量从大到小排序的", L"容量最大的" },
                    { L"按总大小排序的", L"总大小最大的" }, { L"按体积排序的", L"体积最大的" },
                    { L"按占用空间排序的", L"占用空间最大的" }, { L"按容量排序的", L"容量最大的" },
                    { L"按总大小升序排序的", L"总大小最小的" }, { L"按体积升序排序的", L"体积最小的" },
                    { L"按占用空间升序排序的", L"占用空间最小的" }, { L"按容量升序排序的", L"容量最小的" },
                    { NULL, NULL }
                };
                for (const auto* p = SORT; p->from; p++) {
                    const size_t n = wcslen(p->from);
                    if (rest.size() <= n || rest.compare(0, n, p->from) != 0) continue;
                    rest = std::wstring(p->to) + rest.substr(n);
                    s = L"前" + num + L"个" + rest;
                    break;
                }
            }
        }
    }
    /* `路径最长的5个文件` / `文件名最短的10个文件` = `前5个路径最长的文件`：
       top-N 的 N 写在 `的` 后面，前置的只有条件词。先翻成前 N 形，仍走下面同一套。 */
    if (!s.empty() && s[0] != L'前' && s[0] != L'头') {
        const size_t p = s.rfind(L"最");
        const size_t de = p == std::wstring::npos ? std::wstring::npos : s.find(L'的', p + 1);
        if (p != std::wstring::npos && p > 0 && de != std::wstring::npos && de > p + 1) {
            const std::wstring adj = XjsNlTrim(s.substr(p + 1, de - p - 1));
            size_t i = de + 1;
            const size_t n0 = i;
            while (i < s.size() && iswdigit(s[i])) i++;
            const std::wstring num = s.substr(n0, i - n0);
            if (!num.empty() && i < s.size() && s[i] == L'个') {
                const std::wstring rest = XjsNlTrim(s.substr(i + 1));
                if ((adj == L"长" || adj == L"短") &&
                    (rest == L"文件" || rest == L"文件夹" || rest == L"目录")) {
                    s = L"前" + num + L"个" + XjsNlTrim(s.substr(0, p)) + L"最" + adj + L"的" + rest;
                }
            }
        }
    }
    /* `评分最高的前20个视频` / `最新的前10个文件`：把排序词翻到数量后面，
       还原成 `前20个评分最高的视频`，仍走 tail 的 cond/fmt 解析。 */
    {
        const size_t q = s.find(L"的前");
        if (q != std::wstring::npos && q > 0) {
            const size_t p = s.rfind(L"最", q);
            const size_t after = q + 2;
            if (p != std::wstring::npos && q - p < 8 && after < s.size() &&
                (iswdigit(s[after]) || XjsNlIsCnNum(s[after]))) {
                const std::wstring head = s.substr(0, q);
                const size_t ge = s.find(L'个', after);
                if (ge != std::wstring::npos) {
                    const std::wstring num = s.substr(after, ge - after);
                    const std::wstring rest = XjsNlTrim(s.substr(ge + 1));
                    /* `总大小最大的前5个空文件夹`：`大小` 是空目录的排序词，不是文件大小条件，
                       允许和 `体积最大的前10个…` 一样翻成 `前5个总大小最大的空文件夹`。 */
                    const bool emptyFolder = rest == L"空文件夹" || rest == L"空目录";
                    if (head.find(L"数量") == std::wstring::npos &&
                        (head.find(L"大小") == std::wstring::npos || emptyFolder) &&
                        head.find(L"容量") == std::wstring::npos) {
                        s = L"前" + num + L"个" + head + L"的" + rest;
                    }
                }
            }
        }
    }
    /* `按总大小排序的前10个文件夹`：排序前缀与 top-N 之间的 `的` 只是口语垫字。 */
    {
        const size_t q = s.find(L"排序的前");
        if (q != std::wstring::npos) s.erase(q + 2, 1);
    }
    /* `按大小排序前10个文件` / `按修改时间排序前10个图片`：排序前缀不是条件，
       摘下来变成 top-N 的 ORDER BY；不能把它留给后面的子句解析。 */
    std::wstring forcedOrder;
    static const struct { const wchar_t* pfx; const wchar_t* order; } SORT_PFX[] = {
        { L"按文件大小从大到小排序", L"Size DESC" }, { L"按文件大小排序", L"Size DESC" },
        { L"按大小从大到小排序", L"Size DESC" }, { L"按大小排序", L"Size DESC" },
        { L"按总大小排序", L"Size DESC" },
        { L"按修改时间从新到旧排序", L"ModTime DESC" }, { L"按修改时间排序", L"ModTime DESC" },
        { L"按创建时间排序", L"CreateTime DESC" }, { L"按访问时间排序", L"AccessTime DESC" },
        { L"按评分从高到低排序", L"Score DESC" }, { L"按评分排序", L"Score DESC" },
        { NULL, NULL }
    };
    auto stripSort = [&]() {
        for (const auto* p = SORT_PFX; p->pfx; p++) {
            const size_t n = wcslen(p->pfx);
            if (s.size() > n && s.compare(0, n, p->pfx) == 0) {
                forcedOrder = p->order;
                s = XjsNlTrim(s.substr(n));
                return;
            }
        }
    };
    stripSort();
    static const wchar_t* const LEAD[] = { L"请帮我列出", L"帮我列出", L"帮我找出", L"请找出", L"请列出", L"帮我看看", L"帮我显示",
                                            L"帮我筛选", L"帮我找", L"帮我查", L"麻烦",
                                            L"只看", L"只列出", L"只看一下", L"查看一下", L"查看",
                                            L"只要", L"给我", L"列出", L"显示", L"看看", L"看下",
                                            L"查一下", L"查", L"找", L"搜", NULL };
    for (const wchar_t* const* p = LEAD; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) { s = XjsNlTrim(s.substr(n)); break; }
    }
    stripSort();
    if (s.size() < 3 || (s[0] != L'前' && s[0] != L'头')) return false;
    size_t i = 1;
    const size_t n0 = i;
    while (i < s.size() && iswdigit(s[i])) i++;
    std::wstring num = s.substr(n0, i - n0);
    if (num.empty()) {
        const size_t c0 = i;
        while (i < s.size() && XjsNlIsCnNum(s[i])) i++;
        num = s.substr(c0, i - c0);
    }
    if (num.empty()) return false;
    if (i < s.size() && (s[i] == L'个' || s[i] == L'条' || s[i] == L'份' || s[i] == L'只')) i++;
    const std::wstring tail = XjsNlTrim(s.substr(i));
    if (tail.empty()) return false;
    long long n = 0;
    if (num[0] >= L'0' && num[0] <= L'9') n = _wtoi64(num.c_str());
    else if (!XjsNlCnNumRun(num, &n)) return false;
    if (n <= 0 || n > 100000) return false;
    std::wstring cond, fmt = tail;
    const size_t cut = tail.rfind(L'的');
    if (cut != std::wstring::npos && cut > 0 && cut + 1 < tail.size()) {
        cond = XjsNlTrim(tail.substr(0, cut));
        fmt = XjsNlTrim(tail.substr(cut + 1));
    }
    /* b185：空目录/非空目录 top-N 的尾部再排序段（`空文件夹按名称排序` /
       `空文件夹并按总大小排序`）不是目录种类的一部分，先摘成附加 ORDER BY。 */
    std::wstring fmtTailOrder;
    {
        static const wchar_t* const BASES[] = {
            L"非空文件夹", L"非空目录", L"空文件夹", L"空目录", NULL
        };
        static const struct { const wchar_t* suffix; const wchar_t* order; } SUFFIX[] = {
            { L"并按名称排序", L"FName ASC" }, { L"按名称排序", L"FName ASC" },
            { L"并按总大小排序", L"Size DESC" }, { L"按总大小排序", L"Size DESC" },
            { L"并按大小排序", L"Size DESC" }, { L"按大小排序", L"Size DESC" },
            { NULL, NULL }
        };
        for (const wchar_t* const* b = BASES; *b; b++) {
            const size_t bn = wcslen(*b);
            if (fmt.size() < bn || fmt.compare(0, bn, *b) != 0) continue;
            const std::wstring suffix = fmt.substr(bn);
            for (const auto* p = SUFFIX; p->suffix; p++) {
                if (suffix != p->suffix) continue;
                fmt = *b;
                fmtTailOrder = p->order;
                break;
            }
            break;
        }
    }
    /* b186：盘符 + 容量极值 + 空/非空目录（`前5个D盘里总大小最大的空文件夹`）。
       盘符写在排序词前面时，通用 tail 只看到 `D盘里总大小最大` 这个条件，
       不能交给类型/名称档；这里直接出一条带 ParentPath 前缀的 SQL。 */
    if ((fmt == L"空文件夹" || fmt == L"空目录" ||
         fmt == L"非空文件夹" || fmt == L"非空目录") &&
        cond.size() > 2 && ((cond[0] >= L'A' && cond[0] <= L'Z') ||
                            (cond[0] >= L'a' && cond[0] <= L'z')) && cond[1] == L'盘') {
        size_t p = 2;
        if (p < cond.size() && (cond[p] == L'里' || cond[p] == L'上' || cond[p] == L'中')) p++;
        const std::wstring orderWord = XjsNlTrim(cond.substr(p));
        static const struct { const wchar_t* word; const wchar_t* order; } O[] = {
            { L"总大小最大", L"Size DESC" }, { L"总体积最大", L"Size DESC" },
            { L"占用空间最大", L"Size DESC" }, { L"体积最大", L"Size DESC" },
            { L"容量最大", L"Size DESC" }, { L"总大小最小", L"Size ASC" },
            { L"总体积最小", L"Size ASC" }, { L"占用空间最小", L"Size ASC" },
            { L"体积最小", L"Size ASC" }, { L"容量最小", L"Size ASC" },
            { L"按总大小排序", L"Size DESC" }, { L"按总大小从大到小排序", L"Size DESC" },
            { L"按总大小升序排序", L"Size ASC" }, { L"按体积排序", L"Size DESC" },
            { L"按体积从大到小排序", L"Size DESC" }, { L"按体积升序排序", L"Size ASC" },
            { L"按容量排序", L"Size DESC" }, { L"按容量从大到小排序", L"Size DESC" },
            { L"按容量升序排序", L"Size ASC" }, { L"按占用空间排序", L"Size DESC" },
            { L"按占用空间从大到小排序", L"Size DESC" }, { L"按占用空间升序排序", L"Size ASC" },
            { NULL, NULL }
        };
        for (const auto* o = O; o->word; o++) {
            if (orderWord != o->word) continue;
            std::wstring sql = L"" XJS_SQL_ALLTABLE L" WHERE IsDir = 1 AND ";
            if (fmt == L"非空文件夹" || fmt == L"非空目录")
                sql += L"(ChildFileCount > 0 OR ChildDirCount > 0)";
            else
                sql += L"ChildFileCount = 0 AND ChildDirCount = 0";
            sql += L" AND ParentPath LIKE '";
            sql += (wchar_t)towupper(cond[0]);
            sql += L":%' ORDER BY ";
            sql += o->order;
            sql += L" LIMIT ";
            sql += std::to_wstring(n);
            XjsNlAiCond c;
            c.dim = XQD_SQL;
            c.value = sql;
            c.display = std::to_wstring(n) + L"个" + tail;
            c.displayLabel = L"前N";
            XjsAiPush(out, c);
            return true;
        }
    }
    /* `前10个只读文件` / `前10个隐藏文件`：属性词和类型词之间没有 `的`，
       在尾部把「属性词 + 文件/文件夹/目录」拆开；只认全词属性，避免把文件名拆坏。 */
    if (fmt == tail && cond.empty()) {
        for (size_t an = 2; an < tail.size() && an <= 4; an++) {
            const std::wstring a = tail.substr(0, an);
            if (!XjsNlAttrLetter(a)) continue;
            const std::wstring rest = XjsNlTrim(tail.substr(an));
            if (rest == L"文件" || rest == L"文件夹" || rest == L"目录") {
                cond = a;
                fmt = rest;
                break;
            }
        }
    }
    if (fmt.empty()) return false;
    /* `D盘里空文件夹`: 盘符和类型词之间没有 `的`，cond 为空，fmt 是整段。
       这里只拆“盘符 + 空文件夹/空目录”这一种，仍按 ParentPath 前缀收。 */
    if (cond.empty() && fmt.size() >= 2 &&
        ((fmt[0] >= L'A' && fmt[0] <= L'Z') || (fmt[0] >= L'a' && fmt[0] <= L'z')) &&
        fmt[1] == L'盘') {
        size_t p = 2;
        if (p < fmt.size() && (fmt[p] == L'里' || fmt[p] == L'上' || fmt[p] == L'中')) p++;
        const std::wstring rest = XjsNlTrim(fmt.substr(p));
        if (rest == L"空文件夹" || rest == L"空目录" ||
            rest == L"非空文件夹" || rest == L"非空目录") {
            std::wstring sql = L"" XJS_SQL_ALLTABLE L" WHERE IsDir = 1 AND ";
            if (rest == L"非空文件夹" || rest == L"非空目录")
                sql += L"(ChildFileCount > 0 OR ChildDirCount > 0)";
            else
                sql += L"ChildFileCount = 0 AND ChildDirCount = 0";
            sql += L" AND ParentPath LIKE '";
            sql += (wchar_t)towupper(fmt[0]);
            sql += L":%' LIMIT ";
            sql += std::to_wstring(n);
            XjsNlAiCond c;
            c.dim = XQD_SQL;
            c.value = sql;
            c.display = std::to_wstring(n) + L"个" + tail;
            c.displayLabel = L"前N";
            XjsAiPush(out, c);
            return true;
        }
    }
    /* `磁盘上/里/中的视频`: 整机范围不是某一块盘；顶层归一还没跑到这里，
       先把这颗"无条件"摘掉，仍按后面的类型词收。 */
    if (cond == L"磁盘" || cond == L"磁盘上" || cond == L"磁盘里" || cond == L"磁盘中")
        cond.clear();
    /* `前5个我的下载里的文档` / `前10个桌面和下载里的图片`：路径段先记下，等类型/剩余
       条件都编成功后再入链，避免半截失败时留下一颗孤立 @路径。 */
    std::wstring sysPath, sysRest;
    bool sysPathOk = false;
    if (!cond.empty() && XjsAiTopNSysPathCond(cond, &sysPath, &sysRest)) {
        cond = sysRest;
        sysPathOk = true;
    }
    /* `前10个除了桌面之外的PDF` / `前10个不在下载里路径长度大于100的PDF`：
       否定路径不是 SQL 条件，仍是宿主侧的 @路径 胶囊；top-N 只把范围段摘走，
       路径长度条件（若有）继续编进 SQL，类型/顺序/LIMIT 不变。 */
    std::wstring negPath, negPathSql;
    bool negPathOk = false;
    if (!cond.empty() && !sysPathOk) {
        std::vector<XjsNlAiCond> nc;
        const XjsAiCtx cx;
        /* top-N 的 cond 已经把类型词切走，否定路径档看不到 `的PDF` 这个落点；
           补一个中性 `的文件` 只是为了给路径档一个收尾，取完 PATH 后再丢掉类型。 */
        const std::wstring negText = cond + L"的文件";
        const bool gotNeg = XjsAiTryNegPathClause(negText, &nc, cx) || XjsAiTryNegate(negText, &nc, cx);
        if (gotNeg && !nc.empty()) {
            bool onlyPath = true;
            for (const auto& c : nc) {
                if (c.dim == XQD_PATH && !c.value.empty()) negPath = c.value;
                else if (c.dim == XQD_TYPE) continue;          /* 类型已由 fmt/EXT 决定 */
                else if (c.dim == XQD_NAME && c.target == XJT_PATH) {
                    std::wstring ps;
                    if (XjsAiPathLengthRegexSql(c.value, &ps)) negPathSql = ps;
                    else onlyPath = false;
                } else onlyPath = false;
            }
            if (onlyPath && !negPath.empty()) {
                cond.clear();
                negPathOk = true;
            }
        }
    }
    std::wstring orderBy = forcedOrder;
    /* `前5个总大小最大的空文件夹`：空目录这一档的 fmt 在最后，`总大小最大` 只表示
       按目录自身 Size 倒序；不能让通用 `XjsAiTopNOrder` 只认 `最大`，否则整句落回关键词。 */
    if (fmt == L"空文件夹" || fmt == L"空目录" ||
        fmt == L"非空文件夹" || fmt == L"非空目录") {
        static const struct { const wchar_t* word; const wchar_t* order; } C[] = {
            { L"总大小最大", L"Size DESC" }, { L"总体积最大", L"Size DESC" },
            { L"占用空间最大", L"Size DESC" }, { L"体积最大", L"Size DESC" },
            { L"容量最大", L"Size DESC" }, { L"总大小最小", L"Size ASC" },
            { L"总体积最小", L"Size ASC" }, { L"占用空间最小", L"Size ASC" },
            { L"体积最小", L"Size ASC" }, { L"容量最小", L"Size ASC" },
            { NULL, NULL }
        };
        for (const auto* c = C; c->word; c++) {
            if (cond == c->word) { orderBy = c->order; cond.clear(); break; }
        }
    }
    std::string condSql;
    if (negPathOk && !negPathSql.empty()) {
        condSql = XjsNlUtf16ToUtf8(negPathSql);
    } else if (!cond.empty()) {
        if (!XjsAiTopNOrder(cond, &orderBy)) {
            condSql = XjsAiTopNCondSql(cond, &orderBy);
            if (condSql.empty()) return false;
        }
    }
    /* 尾部排序必须排在主排序解析之后：`最大的5个空文件夹按名称排序` 的主排序
       `最大` 会先把 orderBy 写成 Size DESC，附加的 FName ASC 只能在后面追。
       尾部排序与主排序同向时不重复写（`按大小排序` 对 `最大` 是同一个键）。 */
    if (!fmtTailOrder.empty() && fmtTailOrder != orderBy) {
        if (!orderBy.empty()) orderBy += L", ";
        orderBy += fmtTailOrder;
    }
    std::wstring sql;
    if (fmt == L"文件") {
        sql = L"" XJS_SQL_ALLTABLE L" WHERE IsDir = 0";
    } else if (fmt == L"文件夹" || fmt == L"目录") {
        sql = L"" XJS_SQL_ALLTABLE L" WHERE IsDir = 1";
    } else if (fmt == L"空文件夹" || fmt == L"空目录") {
        sql = L"" XJS_SQL_ALLTABLE L" WHERE IsDir = 1 AND ChildFileCount = 0 AND ChildDirCount = 0";
    } else if (fmt == L"非空文件夹" || fmt == L"非空目录") {
        sql = L"" XJS_SQL_ALLTABLE L" WHERE IsDir = 1 AND (ChildFileCount > 0 OR ChildDirCount > 0)";
    } else {
        /* `D盘里的视频文件夹`: 类型词尾巴带“文件夹/目录”时，把扩展名表的
           `IsDir = 0` 换成 `IsDir = 1`，不另写一张类型表。 */
        std::wstring obj = fmt;
        bool folderType = false;
        if (obj.size() > 3 && obj.compare(obj.size() - 3, 3, L"文件夹") == 0) {
            obj = XjsNlTrim(obj.substr(0, obj.size() - 3));
            folderType = true;
        } else if (obj.size() > 2 && obj.compare(obj.size() - 2, 2, L"目录") == 0) {
            obj = XjsNlTrim(obj.substr(0, obj.size() - 2));
            folderType = true;
        }
        const std::string ext = XjsNlExtSql("Ext", obj);
        if (ext.empty()) return false;
        std::string extSql = ext;
        if (folderType) {
            const size_t at = extSql.find(" AND IsDir = 0");
            if (at != std::string::npos) extSql.replace(at, 14, " AND IsDir = 1");
        }
        sql = XjsNlUtf8To16(extSql.c_str());
    }
    if (!condSql.empty()) sql += L" AND (" + XjsNlUtf8To16(condSql.c_str()) + L")";
    if (!orderBy.empty()) sql += L" ORDER BY " + orderBy;
    sql += L" LIMIT " + std::to_wstring(n);
    if (negPathOk) {
        XjsNlAiCond pc;
        pc.dim = XQD_PATH;
        pc.value = negPath;
        pc.pin = -1;
        XjsAiPush(out, pc);
    }
    if (sysPathOk) {
        XjsNlAiCond pc;
        pc.dim = XQD_PATH;
        pc.value = sysPath;
        pc.pin = -1;
        XjsAiPush(out, pc);
    }
    XjsNlAiCond c;
    c.dim = XQD_SQL;
    c.value = sql;
    c.display = std::to_wstring(n) + L"个" + tail;
    c.displayLabel = L"前N";
    XjsAiPush(out, c);
    return true;
}

/* 常见路径口语的窄归一（只改开头这一截，不改后面的条件）：
   `我的下载` = 下载文件夹；`磁盘上/里/中` = 整机（电脑）范围。
   不碰 `我的文档/我的图片` —— 这两个词在文件类型语境里也成立，不能替用户猜文件夹。 */
static std::wstring XjsAiNormalizeNameCompound(const std::wstring& in) {
    std::wstring s = in;
    /* `文件名以A开头并以B结尾`：`并` 不是名称 AND 链认的连接词，先补成 `并且`。 */
    {
        const size_t p = s.find(L"开头并以");
        if (p != std::wstring::npos) s.replace(p + 2, 2, L"并且以");
    }
    static const wchar_t* const LABELS[] = { L"文件名称", L"文件名", L"名字", L"名称", NULL };
    auto labelAt = [&](size_t end) -> const wchar_t* {
        for (const wchar_t* const* p = LABELS; *p; p++) {
            const size_t n = wcslen(*p);
            if (end >= n && s.compare(end - n, n, *p) == 0) return *p;
        }
        return NULL;
    };
    /* `文件名同时包含报告和2024的文档`：两个关键词都要命中。改写成两段带主语的条件，
       交给既有的名称 AND 链；普通 `包含A和B` 不在改名范围内。 */
    {
        const size_t p = s.find(L"同时包含");
        const wchar_t* lab = p == std::wstring::npos ? NULL : labelAt(p);
        if (lab) {
            const size_t bodyAt = p + 4;
            const size_t de = s.find(L'的', bodyAt);
            const size_t end = de == std::wstring::npos ? s.size() : de;
            const std::wstring body = s.substr(bodyAt, end - bodyAt);
            std::vector<std::wstring> vals;
            size_t start = 0;
            for (;;) {
                size_t at = std::wstring::npos, atLen = 0;
                static const wchar_t* const SEPS[] = { L"以及", L"和", L"与", L"、", NULL };
                for (const wchar_t* const* sp = SEPS; *sp; sp++) {
                    const size_t q = body.find(*sp, start);
                    if (q != std::wstring::npos && (at == std::wstring::npos || q < at)) {
                        at = q; atLen = wcslen(*sp);
                    }
                }
                const std::wstring one = XjsNlTrim(body.substr(start, at == std::wstring::npos ? std::wstring::npos : at - start));
                if (one.empty()) { vals.clear(); break; }
                vals.push_back(one);
                if (at == std::wstring::npos) break;
                start = at + atLen;
            }
            if (vals.size() >= 2) {
                const size_t labLen = wcslen(lab);
                std::wstring out = p >= labLen ? s.substr(0, p - labLen) : std::wstring();
                for (size_t k = 0; k < vals.size(); k++) {
                    if (k) out += L"并且";
                    out += lab;
                    out += L"包含";
                    out += vals[k];
                }
                s = out + s.substr(end);
            }
        }
    }
    /* `名字以报告开头并且以2024结尾`：第二截省略了主语，补回前半句的名称标签。 */
    {
        static const wchar_t* const ANDS[] = { L"并且", L"而且", NULL };
        for (const wchar_t* const* a = ANDS; *a; a++) {
            const size_t p = s.find(*a);
            if (p == std::wstring::npos) continue;
            /* 主语标签可能在第一截的开头 (`名字以报告开头并且以2024结尾`），
               不要求它紧贴在连接词前。 */
            const wchar_t* lab = NULL;
            size_t labPos = std::wstring::npos;
            for (const wchar_t* const* l = LABELS; *l; l++) {
                const size_t q = s.rfind(*l, p);
                if (q != std::wstring::npos && (labPos == std::wstring::npos || q > labPos)) {
                    lab = *l; labPos = q;
                }
            }
            if (!lab) continue;
            const size_t after = p + wcslen(*a);
            if (after >= s.size()) continue;
            bool hasLabel = false;
            for (const wchar_t* const* l = LABELS; *l && !hasLabel; l++)
                if (s.compare(after, wcslen(*l), *l) == 0) hasLabel = true;
            if (hasLabel) continue;
            static const wchar_t* const HEADS[] = { L"不包含", L"包含", L"以", NULL };
            for (const wchar_t* const* h = HEADS; *h; h++) {
                const size_t n = wcslen(*h);
                if (s.compare(after, n, *h) == 0) {
                    s.insert(after, lab);
                    break;
                }
            }
        }
    }
    return s;
}

static std::wstring XjsAiNormalizePathAlias(const std::wstring& in) {
    std::wstring s = XjsNlTrim(in);
    /* “不要文件夹 / 排除文件夹” = 只要文件；沿用已有的 `不是文件夹` 读法。 */
    if (s == L"不要文件夹" || s == L"排除文件夹" || s == L"不含文件夹" || s == L"不要目录" ||
        s == L"排除目录" || s == L"不含目录") return L"不是文件夹";
    /* “除了只读文件” = 排除只读属性，沿用已有的属性取反读法。 */
    if (s == L"除了只读文件" || s == L"除了只读的") return L"不是只读文件";
    if (s == L"除了隐藏文件" || s == L"除了隐藏的") return L"不是隐藏文件";
    if (s == L"排除系统文件" || s == L"除了系统文件") return L"不是系统文件";
    /* `桌面上和下载里的视频`：`桌面上` 的方位后缀在并列清单里先收掉，交给并集归一。 */
    if (s.size() > 3 && s.compare(0, 3, L"桌面上") == 0 &&
        (s[3] == L'和' || s[3] == L'与' || s[3] == L'及' || s[3] == L'跟' || s[3] == L'、'))
        s = L"桌面" + s.substr(3);
    /* `文档里的图片` / `我的文档中的视频`: 裸 `文档` 同时是格式词，路径档不敢认；
       跟了 `里/中` 方位壳就是明确的文件夹，折成带文件夹标记的写法。 */
    static const wchar_t* const DOC_HEAD[] = { L"我的文档里", L"我的文档中", L"文档里", L"文档中", NULL };
    for (const wchar_t* const* h = DOC_HEAD; *h; h++) {
        const size_t n = wcslen(*h);
        if (s.size() > n && s.compare(0, n, *h) == 0)
            return L"文档文件夹" + s.substr(n);
    }
    if (s == L"我的下载" || s == L"我的下载文件夹" || s == L"我的下载目录") return L"下载目录";
    static const wchar_t* const DISK[] = { L"磁盘上", L"磁盘里", L"磁盘中", L"硬盘上", L"硬盘里", L"硬盘中", NULL };
    for (const wchar_t* const* d = DISK; *d; d++) {
        const size_t n = wcslen(*d);
        if (s.size() > n && s.compare(0, n, *d) == 0) return L"电脑" + s.substr(n);
    }
    return s;
}

/* `桌面和下载里的图片` / `下载文件夹与桌面中的视频`：两个系统文件夹并列时，先折成
   `[桌面|下载]里的图片`，交给并列清单那一档展开成 路径(桌面|下载) + 扩展名。
   只认**两边都能归一到系统文件夹规范名**的 `和/与/及/跟/以及`，且右名后面必须
   真是方位壳/`的`/句尾 —— 避免把 `图片和视频`、`文件和文件夹` 这类格式/类型并列、
   或 `桌面和下载工具` 这种半截话改成清单。`图片/视频` 这类裸格式词虽也是规范名，
   由 `XjsNlExtSql` 挡掉（与路径档 XjsAiTrySysFolderHead 同一道闸）。 */
static std::wstring XjsAiNormalizeSysFolderUnion(const std::wstring& in) {
    auto canonOf = [](const std::wstring& x, std::wstring* out) {
        if (!XjsNlSysFolderCanon(x, out)) {
            if (!XjsNlSysFolderIsCanon(x)) return false;
            *out = x;
        }
        /* 带 `我的`/`文件夹` 的别名已经明确是文件夹 (`我的文档` -> `文档`)，不能再拿
           裸规范名的格式词闸挡掉；只有裸 `文档/图片/视频/音乐` 才继续挡。 */
        if (x != *out) return true;
        /* 裸格式词（图片/视频/文档…）虽然也是规范名，但放进方括号会按扩展名读；
           路径档自己认的是 `图片文件夹` 那一形，这里拿规范名会换义，直接不折。 */
        return XjsNlExtSql("Ext", *out).empty();
    };
    std::wstring s = in;
    /* top-N 的 `前10个` 前缀会把并列清单的左名截成 `前10个桌面`，先摘下来再归一，
       最后原样接回；否则 `前10个桌面和下载里的图片` 走不进方括号并集。 */
    std::wstring lead;
    if (s.size() > 2 && s[0] == L'前') {
        size_t i = 1;
        while (i < s.size() && (iswdigit(s[i]) || XjsNlIsCnNum(s[i]))) i++;
        if (i > 1 && i < s.size() && s[i] == L'个') {
            lead = s.substr(0, i + 1);
            s = XjsNlTrim(s.substr(i + 1));
        }
    }
    /* 三个及以上系统文件夹的顿号/混合并列（`桌面、下载和文档里的视频`）：
       先折成 `[桌面|下载|文档夹]里的视频`。`文档夹` / `图片夹` / `视频夹` / `音乐夹`
       是本模块内部候选形，让同时是格式词的文件夹名在方括号里仍走系统文件夹档。
       仅当列表里至少有一个不是格式词的文件夹（桌面/下载/最近文档…）时才按文件夹读，
       `图片、视频和文档` 这种纯格式并列仍交给原链路。 */
    {
        const size_t comma = s.find(L'、');
        if (comma != std::wstring::npos) {
            size_t cut = s.find(L"里的", comma);
            if (cut == std::wstring::npos) cut = s.find(L'的', comma);
            const bool hasTail = cut != std::wstring::npos && cut > comma;
            const std::wstring head = XjsNlTrim(hasTail ? s.substr(0, cut) : s);
            std::vector<std::wstring> names;
            static const wchar_t* const SEP[] = { L"以及", L"和", L"与", L"及", L"跟", L"、", NULL };
            size_t start = 0;
            for (size_t i = 0; i < head.size();) {
                size_t hit = 0;
                for (const wchar_t* const* p = SEP; *p; p++) {
                    const size_t n = wcslen(*p);
                    if (head.compare(i, n, *p) == 0) { hit = n; break; }
                }
                if (!hit) { i++; continue; }
                names.push_back(XjsNlTrim(head.substr(start, i - start)));
                i += hit;
                start = i;
            }
            names.push_back(XjsNlTrim(head.substr(start)));
            if (names.size() >= 3) {
                auto isFormat = [](const std::wstring& c) {
                    return c == L"文档" || c == L"图片" || c == L"视频" || c == L"音乐";
                };
                auto normOne = [](const std::wstring& raw, std::wstring* out) {
                    std::wstring t = raw;
                    if (t.size() > 2 && wcschr(L"在从到去往", t[0]) != nullptr) {
                        std::wstring u = t.substr(1), cu;
                        if (u == L"下载" || XjsNlSysFolderCanon(u, &cu)) t = u;
                    }
                    if (t == L"下载") { *out = L"下载"; return true; }
                    std::wstring c;
                    if (!XjsNlSysFolderCanon(t, &c) || c.empty()) {
                        if (!XjsNlSysFolderIsCanon(t)) return false;
                        c = t;
                    }
                    *out = c;
                    return true;
                };
                std::vector<std::wstring> cs;
                bool ok = true, hasReal = false;
                for (const auto& n : names) {
                    std::wstring c;
                    if (!normOne(n, &c)) { ok = false; break; }
                    cs.push_back(c);
                    if (!isFormat(c)) hasReal = true;
                }
                std::wstring canonList;
                for (auto& c : cs) {
                    if (!ok || !hasReal) break;
                    if (c == L"文档") c = L"文档夹";
                    else if (c == L"图片") c = L"图片夹";
                    else if (c == L"视频") c = L"视频夹";
                    else if (c == L"音乐") c = L"音乐夹";
                    else if (!XjsNlExtSql("Ext", c).empty()) { ok = false; break; }
                    if (!canonList.empty()) canonList += L'|';
                    canonList += c;
                }
                if (ok && hasReal) {
                    std::wstring rest = hasTail ? s.substr(cut) : L"里的文件";
                    if (!rest.empty() && rest[0] == L'的') rest.insert(0, L"里");
                    return lead + L"[" + canonList + L"]" + rest;
                }
            }
        }
    }
    static const wchar_t* const CONJ[] = { L"以及", L"和", L"与", L"及", L"跟", NULL };
    for (bool again = true; again;) {
        again = false;
        for (size_t c = 0; c < s.size() && !again; c++) {
            for (const wchar_t* const* cp = CONJ; *cp && !again; cp++) {
                const size_t cn = wcslen(*cp);
                if (s.compare(c, cn, *cp) != 0) continue;
                /* 左名：从连接词往左取最长可归一的一截 */
                std::wstring left, lc;
                size_t lstart = 0;
                for (size_t ln = (c < 12 ? c : 12); ln >= 2; ln--) {
                    const std::wstring cand = s.substr(c - ln, ln);
                    if (canonOf(cand, &lc)) { left = cand; lstart = c - ln; break; }
                }
                if (left.empty()) continue;
                /* 只接句首或前一字是路径介词/连接词，避免把 `我的桌面和下载…` 的 `我的` 留下 */
                if (lstart > 0 && !wcschr(L"在从到去把将给帮找看搜", s[lstart - 1])) continue;
                /* 右名：从连接词后取最长可归一的一截 */
                std::wstring right, rc;
                size_t rlen = 0;
                for (size_t ln = 2; ln <= 12 && c + cn + ln <= s.size(); ln++) {
                    const std::wstring cand = s.substr(c + cn, ln);
                    if (canonOf(cand, &rc)) { right = cand; rlen = ln; }
                }
                if (right.empty()) continue;
                const size_t after = c + cn + rlen;
                const bool tailOk = after >= s.size() || s[after] == L'的' ||
                                    XjsNlLocShellAt(s.c_str(), s.size(), after, true, false) > 0;
                if (!tailOk) continue;
                /* `我的文档和桌面里的PDF` 左名归一成 `文档`（格式词）后不能直接放方括号，
                   否则会被扩展名档读走；带 `夹` 的内部候选形仍按系统文件夹解析。 */
                auto fmtName = [](const std::wstring& c) {
                    return c == L"文档" || c == L"图片" || c == L"视频" || c == L"音乐";
                };
                std::wstring lb = lc, rb = rc;
                if (fmtName(lb)) lb += L"夹";
                if (fmtName(rb)) rb += L"夹";
                const std::wstring br = L"[" + lb + L"|" + rb + L"]";
                s.replace(lstart, after - lstart, br);
                /* `下载文件夹和桌面的图片` 折完是 `[下载|桌面]的图片`，并列清单档只认
                   `[..]里的...`；补一个 `里`，不改变“两个文件夹取并集”的语义。 */
                const size_t close = lstart + br.size();
                if (close < s.size() && s[close] == L'的') s.insert(close, L"里");
                again = true;
            }
        }
    }
    /* 整句只有两个并列文件夹（`桌面和下载`）：方括号本身没有可解析的条件，
       补一个 `里的文件` 让路径档接住；有后置条件时保持原样。 */
    if (s.size() >= 5 && s.front() == L'[' && s.back() == L']' && s.find(L'|') != std::wstring::npos)
        s += L"里的文件";
    return lead + s;
}

/* 取反支的路径归一：`排除桌面、下载和文档里的PDF` / `排除我的下载和图片里的PDF`
   在剥掉否定头之后，还要走与正向句同一套别名单值 + 并列折方括号。原先只跑
   XjsAiNegPathAlias，三文件夹和顿号并列会停在路径档门外。 */
std::wstring XjsAiNormalizePathTextForNeg(const std::wstring& in) {
    return XjsAiNormalizeSysFolderUnion(XjsAiNormalizePathAlias(in));
}

/* 只有聚合列、没有分组动作的口语（`按总大小排序` / `按视频数量排序` / `统计每个文件夹的视频数量` /
   `子文件数最多的目录`）：这些列不是文件行上的格子，只能落成按父文件夹的组行。用户没点名维度，
   这里按“文件夹分组”这一条默认收口；视频数量那两句先把对象 `视频` 留在链上做扩展名筛选，
   这样组行的 COUNT(*) 就是视频数，而不是“所有文件数”。
   只认**整句**形态，避免把 `图片按总大小排序` 这种还带别的条件的句子偷偷改成组查询。 */
/* 组行的文件夹聚合条件子句（`总大小>1G` / `平均大小>10M`）。它不是独立筛选条件，
   由分句层挂到最后那颗 `@分组:` 上；解析失败时返回 false，让原句走原有红字。 */
static bool XjsAiGroupHavingClause(const std::wstring& in, std::wstring* out) {
    if (!out) return false;
    const std::wstring s = XjsNlTrim(in);
    bool total = false;
    bool score = false;
    std::wstring scoreSubj = L"平均评分";
    size_t at = 0;
    if (s.rfind(L"总大小", 0) == 0) { total = true; at = 3; }
    else if (s.rfind(L"平均大小", 0) == 0) { at = 4; }
    else if (s.rfind(L"平均评分", 0) == 0) { score = true; at = 4; }
    else if (s.rfind(L"平均星级", 0) == 0) { score = true; at = 4; }
    else if (s.rfind(L"最小评分", 0) == 0) { score = true; scoreSubj = L"最小评分"; at = 4; }
    else if (s.rfind(L"最低评分", 0) == 0) { score = true; scoreSubj = L"最小评分"; at = 4; }
    else if (s.rfind(L"最大评分", 0) == 0) { score = true; scoreSubj = L"最大评分"; at = 4; }
    else if (s.rfind(L"最高评分", 0) == 0) { score = true; scoreSubj = L"最大评分"; at = 4; }
    else if (s.rfind(L"评分", 0) == 0) { score = true; at = 2; }
    else if (s.rfind(L"星级", 0) == 0) { score = true; at = 2; }
    else return false;
    const std::wstring body = XjsNlTrim(s.substr(at));
    /* 组行评分聚合条件（`平均评分>3` / `最低评分<=2`）：与大小阈值同一条挂法。 */
    if (score) {
        /* `最小评分在2到5之间`：区间给组行 SQL，原样保留 `在A到B之间`。 */
        if (body.rfind(L"在", 0) == 0) {
            const size_t to = body.find(L"到", 1);
            const size_t to2 = to == std::wstring::npos ? body.find(L"至", 1) : to;
            const size_t tailAt = to2 == std::wstring::npos ? std::wstring::npos : body.find(L"之间", to2 + 1);
            if (tailAt != std::wstring::npos && tailAt + 2 == body.size()) {
                const std::wstring lo = XjsNlTrim(body.substr(1, to2 - 1));
                const std::wstring hi = XjsNlTrim(body.substr(to2 + 1, tailAt - to2 - 1));
                auto num = [](const std::wstring& t) {
                    if (t.empty()) return false;
                    wchar_t* end = nullptr;
                    (void)wcstod(t.c_str(), &end);
                    return end && *end == L'\0';
                };
                if (num(lo) && num(hi)) {
                    *out = scoreSubj + body;
                    return true;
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
        for (const auto* o = SOPS; o->word; o++) {
            const size_t n = wcslen(o->word);
            if (body.size() > n && body.compare(0, n, o->word) == 0) { sop = o->op; sv = n; break; }
        }
        if (!sop) return false;
        const std::wstring tok = XjsNlTrim(body.substr(sv));
        bool num = !tok.empty();
        for (const wchar_t c : tok) if (!iswdigit(c) && c != L'.') { num = false; break; }
        if (!num) return false;
        *out = scoreSubj + sop + tok;
        return true;
    }
    if (body.rfind(L"在", 0) == 0) {
        const size_t to = body.find(L"到", 1);
        const size_t to2 = to == std::wstring::npos ? body.find(L"至", 1) : to;
        const size_t tailAt = to2 == std::wstring::npos ? std::wstring::npos : body.find(L"之间", to2 + 1);
        if (tailAt != std::wstring::npos && tailAt + 2 == body.size()) {
            const std::wstring lo = XjsNlTrim(body.substr(1, to2 - 1));
            const std::wstring hi = XjsNlTrim(body.substr(to2 + 1, tailAt - to2 - 1));
            long long loBytes = 0, hiBytes = 0;
            if (!lo.empty() && !hi.empty() && XjsNlSizeBytesLit(lo, &loBytes) && loBytes > 0 &&
                XjsNlSizeBytesLit(hi, &hiBytes) && hiBytes >= loBytes) {
                *out = std::wstring(total ? L"总大小" : L"平均大小") + body;
                return true;
            }
        }
    }
    static const struct { const wchar_t* word; const wchar_t* op; } OPS[] = {
        { L"不少于", L">=" }, { L"不低于", L">=" }, { L"不小于", L">=" }, { L"至少", L">=" }, { L"超过", L">" },
        { L"大于", L">" }, { L"高于", L">" }, { L"不超过", L"<=" }, { L"不高于", L"<=" }, { L"不大于", L"<=" },
        { L"不到", L"<" }, { L"小于", L"<" }, { L"少于", L"<" }, { L"低于", L"<" },
        { L"等于", L"=" }, { L"是", L"=" }, { L"=", L"=" }, { L">=", L">=" }, { L"<=", L"<=" },
        { L">", L">" }, { L"<", L"<" }, { NULL, NULL }
    };
    const wchar_t* op = NULL;
    size_t valAt = 0;
    for (const auto* o = OPS; o->word; o++) {
        const size_t n = wcslen(o->word);
        if (body.size() > n && body.compare(0, n, o->word) == 0) { op = o->op; valAt = n; break; }
    }
    if (!op) return false;
    const std::wstring tok = XjsNlTrim(body.substr(valAt));
    long long bytes = 0;
    if (tok.empty() || !XjsNlSizeBytesLit(tok, &bytes) || bytes < 0) return false;
    *out = std::wstring(total ? L"总大小" : L"平均大小") + op + tok;
    return true;
}
static bool XjsAiApplyGroupHaving(std::vector<XjsNlAiCond>* out, const std::wstring& hv) {
    if (!out || hv.empty()) return false;
    for (auto it = out->rbegin(); it != out->rend(); ++it) {
        if (it->dim != XQD_GROUP) continue;
        if (it->value.empty()) return false;
        if (it->value.find(hv) == std::wstring::npos) it->value += L"," + hv;
        return true;
    }
    return false;
}

/* 批 140 的通用折叠：用户对聚合条件的说法很多（`总大小超过500M的目录` /
   `平均大小至少2M的文件夹` / `图片数量最少的10个文件夹`），逐条列别名会把表撑爆。
   这里只认**整句就是这一类聚合问法**的形态，仍交给既有 `@分组:` 编译器验证；
   认不出就返回原串，不走第二套 SQL。 */
/* b192：格式计数的口语同义词与量词归一。只处理格式对象及紧随其后的
   `的/文件/个数/总数`，把 `图像/照片`、`歌曲`、`书籍` 等折回引擎已有的
   格式词，再交给 AGGS/MET 同一张表；不在各表里复制同义词。 */
static std::wstring XjsAiFormatCountCanon(const std::wstring& in) {
    std::wstring s = XjsNlTrim(in);
    /* `各类型的音频数量是多少` 的问法尾巴；先摘句末，方便后面的倒装归一。 */
    if (s.size() > 3 && s.compare(s.size() - 3, 3, L"是多少") == 0)
        s = XjsNlTrim(s.substr(0, s.size() - 3));
    auto replaceAll = [&s](const std::wstring& from, const std::wstring& to) {
        size_t at = 0;
        while ((at = s.find(from, at)) != std::wstring::npos) {
            s.replace(at, from.size(), to);
            at += to.size();
        }
    };
    static const struct { const wchar_t* from; const wchar_t* to; } SYN[] = {
        { L"压缩文件", L"压缩包" }, { L"压缩档案", L"压缩包" },
        { L"图像", L"图片" }, { L"照片", L"图片" },
        { L"歌曲", L"音乐" }, { L"乐曲", L"音乐" },
        { L"书籍", L"电子书" }, { L"图书", L"电子书" },
        { NULL, NULL }
    };
    for (const auto* y = SYN; y->from; y++) replaceAll(y->from, y->to);
    static const wchar_t* const OBJS[] = {
        L"压缩包", L"音频", L"音乐", L"电子书", L"图片", L"视频", L"文档", L"PDF", L"pdf", NULL
    };
    /* `音乐的文件的数量` 这类双层“的”也折成连续词；单层形沿用 b191。 */
    for (const wchar_t* const* o = OBJS; *o; o++) {
        const std::wstring obj = *o;
        const struct { const wchar_t* from; const wchar_t* to; } DE[] = {
            { L"的文件的数量", L"文件数量" }, { L"的文件的数", L"文件数" },
            { L"文件的数量", L"文件数量" }, { L"文件的数", L"文件数" },
            { L"的文件数量", L"文件数量" }, { L"的文件数", L"文件数" },
            { L"的数量", L"数量" }, { NULL, NULL }
        };
        for (const auto* d = DE; d->from; d++) replaceAll(obj + d->from, obj + d->to);
    }
    /* `音乐文件个数/音乐总数` → `音乐文件数量/音乐数量`；`文件总数` 也归数量。 */
    replaceAll(L"文件总数量", L"文件数量");
    replaceAll(L"文件总数", L"文件数量");
    replaceAll(L"文件个数", L"文件数量");
    for (const wchar_t* const* o = OBJS; *o; o++) {
        const std::wstring obj = *o;
        replaceAll(obj + L"总数量", obj + L"数量");
        replaceAll(obj + L"总数", obj + L"数量");
        replaceAll(obj + L"个数", obj + L"数量");
    }
    /* `各音频数量的类型` / `音频数量的各类型` / `音频数量按类型分组`：
       指标在维前的倒装形，折成 `各类型音频数量` / `按类型统计音频数量`。
       只接短维词，带“文件/数量/按/分组/和/与/顿号”的尾巴一律不动。 */
    auto plausibleDim = [](const std::wstring& t) {
        return !t.empty() && t.size() <= 8 &&
               t.find(L"数量") == std::wstring::npos &&
               t.find(L"按") == std::wstring::npos && t.find(L"分组") == std::wstring::npos &&
               t.find(L"和") == std::wstring::npos && t.find(L"与") == std::wstring::npos &&
               t.find(L"、") == std::wstring::npos && t.find(L"的") == std::wstring::npos;
    };
    for (const wchar_t* const* o = OBJS; *o; o++) {
        const std::wstring obj = *o;
        const std::wstring eachHead = L"各" + obj + L"数量";
        if (s.rfind(eachHead, 0) == 0) {
            std::wstring dim = XjsNlTrim(s.substr(eachHead.size()));
            if (dim.rfind(L"的", 0) == 0) dim = XjsNlTrim(dim.substr(1));
            if (plausibleDim(dim)) {
                s = L"各" + dim + obj + L"数量";
                break;
            }
        }
        const std::wstring head = obj + L"数量";
        if (s.rfind(head, 0) != 0) continue;
        std::wstring rest = XjsNlTrim(s.substr(head.size()));
        if (rest.rfind(L"的", 0) == 0) rest = XjsNlTrim(rest.substr(1));
        if (rest.rfind(L"按", 0) == 0 && rest.size() > 4 &&
            rest.compare(rest.size() - 2, 2, L"分组") == 0) {
            const std::wstring dim = XjsNlTrim(rest.substr(1, rest.size() - 3));
            if (plausibleDim(dim)) {
                s = L"按" + dim + L"统计" + obj + L"数量";
                break;
            }
        }
        if (rest.rfind(L"各", 0) == 0) rest = XjsNlTrim(rest.substr(1));
        if (plausibleDim(rest)) {
            s = L"各" + rest + obj + L"数量";
            break;
        }
    }
    /* `每类音频数量` 的 `每类` 是类型维的口语缩略，折成 `各类型`。 */
    replaceAll(L"每类", L"各类型");
    return s;
}

static std::wstring XjsAiGenericGroupAlias(const std::wstring& in) {
    std::wstring s = XjsAiFormatCountCanon(in);
    auto isFolder = [](const std::wstring& t) { return t == L"文件夹" || t == L"目录"; };
    auto numOf = [](const std::wstring& t, long long* n) {
        if (t.empty()) return false;
        if (XjsNlCnNum(t, n)) return *n > 0;
        wchar_t* end = NULL;
        const long long v = wcstoll(t.c_str(), &end, 10);
        if (end && *end == L'\0' && v > 0) { *n = v; return true; }
        return false;
    };
    struct Metric { const wchar_t* word; const wchar_t* obj; const wchar_t* sort; };
    static const Metric MET[] = {
        { L"总大小", L"", L"按总大小" },
        { L"平均大小", L"", L"按平均大小" },
        { L"PDF数量", L"PDF", L"按份数" },
        { L"压缩包数量", L"压缩包", L"按份数" }, { L"压缩包数", L"压缩包", L"按份数" },
        { L"压缩包文件数量", L"压缩包", L"按份数" }, { L"压缩包文件数", L"压缩包", L"按份数" },
        { L"音频数量", L"音频", L"按份数" }, { L"音频数", L"音频", L"按份数" },
        { L"音频文件数量", L"音频", L"按份数" }, { L"音频文件数", L"音频", L"按份数" },
        { L"音乐数量", L"音乐", L"按份数" }, { L"音乐数", L"音乐", L"按份数" },
        { L"音乐文件数量", L"音乐", L"按份数" }, { L"音乐文件数", L"音乐", L"按份数" },
        { L"电子书数量", L"电子书", L"按份数" }, { L"电子书数", L"电子书", L"按份数" },
        { L"电子书文件数量", L"电子书", L"按份数" }, { L"电子书文件数", L"电子书", L"按份数" },
        { L"图片数量", L"图片", L"按份数" },
        { L"图片文件数量", L"图片", L"按份数" }, { L"图片文件数", L"图片", L"按份数" },
        { L"视频数量", L"视频", L"按份数" },
        { L"视频文件数量", L"视频", L"按份数" }, { L"视频文件数", L"视频", L"按份数" },
        { L"文档数量", L"文档", L"按份数" },
        { L"文档文件数量", L"文档", L"按份数" }, { L"文档文件数", L"文档", L"按份数" },
        { L"文件数量", L"", L"按份数" },
        { NULL, NULL, NULL }
    };
    static const struct { const wchar_t* word; bool asc; } TOP[] = {
        { L"最大", false }, { L"最小", true }, { L"最多", false }, { L"最少", true }, { NULL, false }
    };
    /* `前5个文件数量最多的文件夹` = `文件数量最多的5个文件夹`：把数量前缀翻到后面，
       仍走同一张 MET/TOP 表，不另写一套组行拼装。 */
    if (s.size() > 2 && s[0] == L'前') {
        const size_t ge = s.find(L'个');
        long long num = 0;
        if (ge != std::wstring::npos && numOf(XjsNlTrim(s.substr(1, ge - 1)), &num)) {
            const std::wstring tail = XjsNlTrim(s.substr(ge + 1));
            for (const Metric* m = MET; m->word; m++) {
                const size_t n = wcslen(m->word);
                if (tail.size() <= n || tail.compare(0, n, m->word) != 0) continue;
                std::wstring rest = XjsNlTrim(tail.substr(n));
                for (const auto* t = TOP; t->word; t++) {
                    const size_t tn = wcslen(t->word);
                    if (rest.size() <= tn || rest.compare(0, tn, t->word) != 0) continue;
                    std::wstring kind = XjsNlTrim(rest.substr(tn));
                    if (!kind.empty() && kind[0] == L'的') kind = XjsNlTrim(kind.substr(1));
                    std::wstring obj;
                    static const wchar_t* const OBJ[] = { L"图片", L"照片", L"相册", L"视频", L"音频", L"文档", L"压缩包", L"音乐", NULL };
                    for (const wchar_t* const* o = OBJ; *o; o++) {
                        const size_t on = wcslen(*o);
                        if (kind.size() > on && kind.compare(0, on, *o) == 0 &&
                            isFolder(XjsNlTrim(kind.substr(on)))) {
                            obj = *o; kind = XjsNlTrim(kind.substr(on)); break;
                        }
                    }
                    if (!isFolder(kind)) continue;
                    if (obj == L"照片" || obj == L"相册") obj = L"图片";
                    std::wstring spec = obj.empty() ? (m->obj[0] ? std::wstring(m->obj) + L"," : L"")
                                                   : obj + L",";
                    spec += L"按文件夹分组,前" + std::to_wstring(num) + L"组," + m->sort;
                    if (t->asc) spec += L"升序";
                    return spec;
                }
            }
        }
    }
    for (const Metric* m = MET; m->word; m++) {
        const size_t n = wcslen(m->word);
        if (s.size() <= n || s.compare(0, n, m->word) != 0) continue;
        std::wstring rest = XjsNlTrim(s.substr(n));
        /* 最大/最小/最多/最少 + N个文件夹 */
        for (const auto* t = TOP; t->word; t++) {
            const size_t tn = wcslen(t->word);
            if (rest.size() <= tn || rest.compare(0, tn, t->word) != 0) continue;
            std::wstring tail = XjsNlTrim(rest.substr(tn));
            if (!tail.empty() && tail[0] == L'的') tail = XjsNlTrim(tail.substr(1));
            const size_t ge = tail.find(L'个');
            if (ge == std::wstring::npos) break;
            long long num = 0;
            if (!numOf(XjsNlTrim(tail.substr(0, ge)), &num)) break;
            std::wstring kind = XjsNlTrim(tail.substr(ge + 1));
            /* `总大小最大的3个视频文件夹` = 视频文件所在的文件夹，不是名字叫“视频文件夹”的目录 */
            std::wstring obj;
            static const wchar_t* const OBJ[] = { L"图片", L"照片", L"相册", L"视频", L"音频", L"文档", L"压缩包", L"音乐", NULL };
            for (const wchar_t* const* o = OBJ; *o; o++) {
                const size_t on = wcslen(*o);
                if (kind.size() > on && kind.compare(0, on, *o) == 0 &&
                    isFolder(XjsNlTrim(kind.substr(on)))) { obj = *o; kind = XjsNlTrim(kind.substr(on)); break; }
            }
            if (!isFolder(kind)) break;
            if (obj == L"照片" || obj == L"相册") obj = L"图片";
            std::wstring spec;
            if (!obj.empty()) spec = obj + L",";
            else if (m->obj[0]) spec = std::wstring(m->obj) + L",";
            spec += L"按文件夹分组,前" + std::to_wstring(num) + L"组," + m->sort;
            if (t->asc) spec += L"升序";
            return spec;
        }
        /* 总大小/平均大小 + 比较词 + 尺寸 + 的文件夹 */
        if (m->obj[0]) continue;
        static const struct { const wchar_t* word; const wchar_t* op; } OPS[] = {
            { L"不少于", L">=" }, { L"不低于", L">=" }, { L"不小于", L">=" }, { L"至少", L">=" }, { L"超过", L">" },
            { L"大于", L">" }, { L"高于", L">" }, { L"不超过", L"<=" }, { L"不高于", L"<=" }, { L"不大于", L"<=" },
            { L"不到", L"<" }, { L"小于", L"<" }, { L"少于", L"<" }, { L"低于", L"<" },
            { L"等于", L"=" }, { L"是", L"=" }, { L"为", L"=" }, { NULL, NULL }
        };
        const wchar_t* op = NULL;
        size_t opAt = 0;
        for (const auto* o = OPS; o->word; o++) {
            const size_t on = wcslen(o->word);
            if (rest.size() > on && rest.compare(0, on, o->word) == 0) { op = o->op; opAt = on; break; }
        }
        if (!op) continue;
        const size_t de = rest.find(L'的');
        if (de == std::wstring::npos) continue;
        const std::wstring tokRaw = XjsNlTrim(rest.substr(opAt, de - opAt));
        const std::wstring kind = XjsNlTrim(rest.substr(de + 1));
        if (!isFolder(kind)) continue;
        const std::wstring tok = tokRaw;
        long long bytes = 0;
        if (tok.empty() || !XjsNlSizeBytesLit(tok, &bytes) || bytes < 0) continue;
        if (m->word == std::wstring(L"文件数量")) {
            const std::wstring thr = XjsAiGroupThrWord(op, tok);
            if (thr.empty()) continue;
            return L"按文件夹分组," + thr + L",前1000组,按份数排序";
        }
        return L"按文件夹分组," + std::wstring(m->word) + op + tok + L",前1000组," + m->sort + L"排序";
    }
    /* 统计问法：按X统计Y / 每个X的Y / 各X的Y / 按X分组按Y */
    struct Dim { const wchar_t* word; const wchar_t* group; };
    static const Dim DIMS[] = {
        { L"修改年份", L"按年份分组" }, { L"修改月份", L"按月份分组" },
        { L"修改周几", L"按周几分组" },
        { L"修改星期几", L"按周几分组" },
        { L"修改礼拜几", L"按周几分组" },
        { L"修改周", L"按修改日期=周分组" },
        { L"修改小时", L"按修改日期=小时分组" },
        { L"修改日期", L"按修改日期分组" }, { L"创建年份", L"按创建日期=年分组" },
        { L"创建月份", L"按创建日期=月分组" }, { L"创建周", L"按创建日期=周分组" },
        { L"创建小时", L"按创建日期=小时分组" },
        { L"访问年份", L"按访问日期=年分组" },
        { L"访问月份", L"按访问日期=月分组" }, { L"访问周", L"按访问日期=周分组" },
        { L"访问小时", L"按访问日期=小时分组" },
        { L"修改日期=日", L"按修改日期=日分组" }, { L"修改日期=天", L"按修改日期=天分组" },
        { L"修改日期=周", L"按修改日期=周分组" }, { L"修改日期=月", L"按修改日期=月分组" },
        { L"修改日期=年", L"按修改日期=年分组" }, { L"修改日期=小时", L"按修改日期=小时分组" },
        { L"创建日期=日", L"按创建日期=日分组" }, { L"创建日期=天", L"按创建日期=天分组" },
        { L"创建日期=周", L"按创建日期=周分组" }, { L"创建日期=月", L"按创建日期=月分组" },
        { L"创建日期=年", L"按创建日期=年分组" }, { L"创建日期=小时", L"按创建日期=小时分组" },
        { L"访问日期=日", L"按访问日期=日分组" }, { L"访问日期=天", L"按访问日期=天分组" },
        { L"访问日期=周", L"按访问日期=周分组" }, { L"访问日期=月", L"按访问日期=月分组" },
        { L"访问日期=年", L"按访问日期=年分组" }, { L"访问日期=小时", L"按访问日期=小时分组" },
        /* b184：周几维的统计问法（`按周几统计文件数量` / `每个星期几的总大小`）。 */
        { L"修改日期=周几", L"按周几分组" }, { L"修改日期=星期几", L"按周几分组" },
        { L"修改日期=礼拜几", L"按周几分组" },
        { L"周几", L"按周几分组" }, { L"星期几", L"按周几分组" },
        { L"礼拜几", L"按周几分组" },
        { L"文件格式", L"按扩展名分组" }, { L"文件扩展名", L"按扩展名分组" },
        { L"扩展名", L"按扩展名分组" }, { L"格式", L"按扩展名分组" }, { L"后缀", L"按扩展名分组" },
        { L"文件类型", L"按类型分组" }, { L"类型", L"按类型分组" }, { L"类", L"按类型分组" },
        { L"大小区间", L"按大小区间分组" }, { L"大小范围", L"按大小区间分组" },
        { L"文件大小", L"按大小分组" }, { L"大小", L"按大小分组" }, { L"容量", L"按大小分组" },
        { L"首字母", L"按首字母分组" }, { L"字母", L"按首字母分组" },
        { L"完整路径", L"按路径分组" }, { L"路径", L"按路径分组" },
        { L"文件名", L"按文件名分组" }, { L"名称", L"按文件名分组" }, { L"名字", L"按文件名分组" },
        { L"文件名长度", L"按文件名长度分组" }, { L"名称长度", L"按文件名长度分组" },
        { L"路径长度", L"按路径长度分组" }, { L"完整路径长度", L"按路径长度分组" },
        /* 层数维：`按目录层数统计数量` / `每个层数的文件数量` 走同一张 DIMS。
           长词在前，`目录层数` 不能被 `目录` 先截走。 */
        { L"目录层数", L"按层数分组" }, { L"目录深度", L"按层数分组" },
        { L"文件夹层数", L"按层数分组" }, { L"文件夹深度", L"按层数分组" },
        { L"层数", L"按层数分组" }, { L"深度", L"按层数分组" },
        { L"别名", L"按别名分组" }, { L"备注名", L"按别名分组" },
        { L"内容", L"按内容分组" }, { L"内容哈希", L"按内容分组" }, { L"哈希", L"按内容分组" },
        { L"盘符", L"按盘符分组" }, { L"磁盘", L"按盘符分组" },
        { L"父文件夹", L"按父文件夹分组" }, { L"上级目录", L"按父文件夹分组" },
        { L"文件夹", L"按文件夹分组" }, { L"目录", L"按文件夹分组" },
        { L"评分", L"按评分分组" }, { L"星级", L"按评分分组" },
        { L"年份", L"按年份分组" }, { L"月份", L"按月份分组" }, { L"月", L"按月份分组" },
        { L"季度", L"按修改日期=季度分组" }, { L"季", L"按修改日期=季度分组" },
        { L"半年", L"按修改日期=半年分组" }, { L"半年度", L"按修改日期=半年分组" },
        { L"小时", L"按小时分组" }, { L"天", L"按修改日期=日分组" }, { L"日", L"按修改日期=日分组" },
        { L"周", L"按修改日期=周分组" }, { L"年", L"按修改日期=年分组" }, { NULL, NULL }
    };
    struct Agg { const wchar_t* word; const wchar_t* obj; const wchar_t* sort; };
    static const Agg AGGS[] = {
        { L"PDF数量", L"PDF", L"按份数排序" }, { L"pdf数量", L"PDF", L"按份数排序" },
        { L"PDF文件数量", L"PDF", L"按份数排序" }, { L"PDF文件数", L"PDF", L"按份数排序" },
        { L"压缩包数量", L"压缩包", L"按份数排序" }, { L"压缩包数", L"压缩包", L"按份数排序" },
        { L"压缩包文件数量", L"压缩包", L"按份数排序" }, { L"压缩包文件数", L"压缩包", L"按份数排序" },
        { L"音频数量", L"音频", L"按份数排序" }, { L"音频数", L"音频", L"按份数排序" },
        { L"音频文件数量", L"音频", L"按份数排序" }, { L"音频文件数", L"音频", L"按份数排序" },
        { L"音乐数量", L"音乐", L"按份数排序" }, { L"音乐数", L"音乐", L"按份数排序" },
        { L"音乐文件数量", L"音乐", L"按份数排序" }, { L"音乐文件数", L"音乐", L"按份数排序" },
        { L"电子书数量", L"电子书", L"按份数排序" }, { L"电子书数", L"电子书", L"按份数排序" },
        { L"电子书文件数量", L"电子书", L"按份数排序" }, { L"电子书文件数", L"电子书", L"按份数排序" },
        { L"图片数量", L"图片", L"按份数排序" }, { L"视频数量", L"视频", L"按份数排序" },
        { L"图片文件数量", L"图片", L"按份数排序" }, { L"图片文件数", L"图片", L"按份数排序" },
        { L"视频文件数量", L"视频", L"按份数排序" }, { L"视频文件数", L"视频", L"按份数排序" },
        { L"文档数量", L"文档", L"按份数排序" },
        { L"文档文件数量", L"文档", L"按份数排序" }, { L"文档文件数", L"文档", L"按份数排序" },
        { L"文件数量", L"", L"按份数排序" }, { L"文件数", L"", L"按份数排序" },
        { L"总文件数", L"", L"按份数排序" }, { L"文件总数", L"", L"按份数排序" },
        { L"总数量", L"", L"按份数排序" }, { L"总数", L"", L"按份数排序" },
        { L"数量", L"", L"按份数排序" }, { L"份数", L"", L"按份数排序" },
        { L"总容量", L"", L"按总大小排序" }, { L"总大小", L"", L"按总大小排序" },
        { L"平均大小", L"", L"按平均大小排序" },
        { L"平均评分", L"", L"按平均评分排序" }, { L"平均星级", L"", L"按平均评分排序" },
        { L"最大评分", L"", L"按最大评分排序" }, { L"最高评分", L"", L"按最大评分排序" },
        { L"最大星级", L"", L"按最大评分排序" }, { L"最高星级", L"", L"按最大评分排序" },
        { L"最小评分", L"", L"按最小评分排序" }, { L"最低评分", L"", L"按最小评分排序" },
        { L"最小星级", L"", L"按最小评分排序" }, { L"最低星级", L"", L"按最小评分排序" },
        { NULL, NULL, NULL }
    };
    for (const Dim* d = DIMS; d->word; d++) {
        for (const Agg* a = AGGS; a->word; a++) {
            const size_t an = wcslen(a->word);
            const std::wstring pre = std::wstring(L"按") + d->word;
            const std::wstring every = std::wstring(L"每个") + d->word;
            const std::wstring everyIn = every + L"里";
            const std::wstring everyInDe = everyIn + L"的";
            const std::wstring everyZhong = every + L"中";
            const std::wstring everyZhongDe = everyZhong + L"的";
            const std::wstring everyXia = every + L"下";
            const std::wstring everyXiaDe = everyXia + L"的";
            const std::wstring eachType = std::wstring(L"每种") + d->word;
            const std::wstring each = std::wstring(L"各") + d->word;
            const std::wstring eachIn = each + L"里";
            const std::wstring eachInDe = eachIn + L"的";
            const std::wstring eachZhong = each + L"中";
            const std::wstring eachZhongDe = eachZhong + L"的";
            const std::wstring eachXia = each + L"下";
            const std::wstring eachXiaDe = eachXia + L"的";
            std::wstring tail = L"";
            if (s.rfind(pre + L"统计", 0) == 0) tail = s.substr(pre.size() + 2);
            else if (s.rfind(pre + L"分组统计", 0) == 0) tail = s.substr(pre.size() + 4);
            else if (s.rfind(pre + L"分组按", 0) == 0) tail = s.substr(pre.size() + 3);
            else if (s.rfind(pre + L"看", 0) == 0) tail = s.substr(pre.size() + 1);
            else if (s.rfind(every + L"的", 0) == 0) tail = s.substr(every.size() + 1);
            /* b191/b193：`每个文件夹里/中/下压缩包的文件数量` 与带“的”的介词形，
               与“的”形同走一张表。 */
            else if (s.rfind(everyInDe, 0) == 0) tail = s.substr(everyInDe.size());
            else if (s.rfind(everyZhongDe, 0) == 0) tail = s.substr(everyZhongDe.size());
            else if (s.rfind(everyXiaDe, 0) == 0) tail = s.substr(everyXiaDe.size());
            else if (s.rfind(everyIn, 0) == 0) tail = s.substr(everyIn.size());
            else if (s.rfind(everyZhong, 0) == 0) tail = s.substr(everyZhong.size());
            else if (s.rfind(everyXia, 0) == 0) tail = s.substr(everyXia.size());
            else if (s.rfind(eachType + L"的", 0) == 0) tail = s.substr(eachType.size() + 1);
            else if (s.rfind(eachInDe, 0) == 0) tail = s.substr(eachInDe.size());
            else if (s.rfind(eachZhongDe, 0) == 0) tail = s.substr(eachZhongDe.size());
            else if (s.rfind(eachXiaDe, 0) == 0) tail = s.substr(eachXiaDe.size());
            else if (s.rfind(eachIn, 0) == 0) tail = s.substr(eachIn.size());
            else if (s.rfind(eachZhong, 0) == 0) tail = s.substr(eachZhong.size());
            else if (s.rfind(eachXia, 0) == 0) tail = s.substr(eachXia.size());
            else if (s.rfind(each + L"的", 0) == 0) tail = s.substr(each.size() + 1);
            /* b188：`各类型PDF数量` / `各季度PDF数量` 这类省略“的”的口语形，
               仍走同一张 DIMS × AGGS；只有尾巴整段等于聚合词才接，避免宽匹配。 */
            else if (s.rfind(every, 0) == 0) tail = s.substr(every.size());
            else if (s.rfind(eachType, 0) == 0) tail = s.substr(eachType.size());
            else if (s.rfind(each, 0) == 0) tail = s.substr(each.size());
            else continue;
            /* `按修改日期统计文件数量并排序` / `按文件夹统计文件数量排序`: 尾巴上的排序词
               不是聚合列名，摘掉后仍走同一张 AGGS；默认排序已经由 a->sort 给出。 */
            std::wstring t = XjsNlTrim(tail);
            static const wchar_t* const SORT_TAIL[] = { L"并排序", L"排序", NULL };
            for (const wchar_t* const* q = SORT_TAIL; *q; q++) {
                const size_t qn = wcslen(*q);
                if (t.size() > qn && t.compare(t.size() - qn, qn, *q) == 0) {
                    t = XjsNlTrim(t.substr(0, t.size() - qn));
                    break;
                }
            }
            if (t != a->word) continue;
            std::wstring spec;
            if (a->obj[0]) spec = std::wstring(a->obj) + L",";
            spec += d->group;
            spec += L",前1000组," + std::wstring(a->sort);
            (void)an;
            return spec;
        }
    }
    return in;
}

/* `每个<维>里最小/最大的文件（大小）` 的维度说法表。抽到文件作用域是因为
   b178 的组行极值（最新/文件名长度/总大小）复用同一张表，避免在第二个函数里
   再抄一份别名（抄两份迟早漂）。 */
struct XjsAiMinMaxDim { const wchar_t* word; const wchar_t* group; };
static const XjsAiMinMaxDim XJS_AI_MINMAX_DIMS[] = {
    { L"文件类型", L"按类型分组" }, { L"类型", L"按类型分组" },
    { L"文件扩展名", L"按扩展名分组" }, { L"扩展名", L"按扩展名分组" },
    { L"格式", L"按扩展名分组" }, { L"后缀", L"按扩展名分组" },
    { L"文件夹", L"按文件夹分组" }, { L"目录", L"按文件夹分组" },
    { L"盘符", L"按盘符分组" }, { L"磁盘", L"按盘符分组" },
    { L"修改年份", L"按修改日期=年分组" }, { L"年份", L"按修改日期=年分组" },
    { L"修改年", L"按修改日期=年分组" }, { L"年", L"按修改日期=年分组" },
    { L"修改月份", L"按修改日期=月分组" }, { L"月份", L"按修改日期=月分组" },
    { L"修改月", L"按修改日期=月分组" }, { L"月", L"按修改日期=月分组" },
    { L"创建年份", L"按创建日期=年分组" }, { L"创建月份", L"按创建日期=月分组" },
    { L"访问年份", L"按访问日期=年分组" }, { L"访问月份", L"按访问日期=月分组" },
    { L"修改日期", L"按修改日期=天分组" }, { L"修改日", L"按修改日期=天分组" },
    { L"修改天", L"按修改日期=天分组" }, { L"天", L"按修改日期=天分组" },
    { L"日", L"按修改日期=天分组" },
    { L"修改周", L"按修改日期=周分组" }, { L"修改星期", L"按修改日期=周分组" },
    { L"周", L"按修改日期=周分组" },
    /* b183：周几桶（周一…周日）。裸 `周几` 与 `星期几/礼拜几` 都归一为同一维。 */
    { L"周几", L"按周几分组" }, { L"星期几", L"按周几分组" },
    { L"礼拜几", L"按周几分组" },
    { L"修改周几", L"按周几分组" }, { L"修改星期几", L"按周几分组" },
    { L"修改小时", L"按修改日期=小时分组" },
    { L"小时", L"按修改日期=小时分组" }, { L"整点", L"按修改日期=小时分组" },
    /* b179：季度/半年桶（引擎 DATE_TRUNC 新增 quarter/half 单位）。 */
    { L"季度", L"按修改日期=季度分组" }, { L"季", L"按修改日期=季度分组" },
    { L"半年", L"按修改日期=半年分组" }, { L"半年度", L"按修改日期=半年分组" },
    { L"文件名长度", L"按文件名长度分组" }, { L"名称长度", L"按文件名长度分组" },
    { L"路径长度", L"按路径长度分组" },
    { L"大小区间", L"按大小区间分组" }, { L"大小范围", L"按大小区间分组" },
    { L"目录层数", L"按层数分组" }, { L"层数", L"按层数分组" }, { L"深度", L"按层数分组" },
    { L"评分", L"按评分分组" }, { L"打分", L"按评分分组" }, { L"星级", L"按评分分组" },
    { L"别名", L"按别名分组" }, { L"备注名", L"按别名分组" },
    { L"首字母", L"按首字母分组" },
    /* b178：裸大小/名称维。`每个大小里最小的图片` / `每个名称里最小的文件`
       此前整句红；规范维在 `@分组:` 表里已有，缺的只是拆句器这张别名表。 */
    { L"大小", L"按大小分组" }, { L"体积", L"按大小分组" }, { L"文件大小", L"按大小分组" },
    { L"文件名", L"按文件名分组" }, { L"名称", L"按文件名分组" }, { L"名字", L"按文件名分组" },
    { L"路径", L"按路径分组" }, { NULL, NULL }
};

static std::wstring XjsAiGroupCanonical(const wchar_t* g) {
    std::wstring r = g ? g : L"";
    if (r.rfind(L"按", 0) == 0) r = r.substr(1);
    if (r.size() >= 2 && r.compare(r.size() - 2, 2, L"分组") == 0)
        r = r.substr(0, r.size() - 2);
    return XjsNlTrim(r);
}

static bool XjsAiMinMaxDimGroupOf(const std::wstring& word, std::wstring* group) {
    for (const auto* d = XJS_AI_MINMAX_DIMS; d->word; d++) {
        if (word == d->word) { *group = d->group; return true; }
    }
    return false;
}

struct XjsAiMinMaxMetric { const wchar_t* word; const wchar_t* arg; };
static const XjsAiMinMaxMetric XJS_AI_MINMAX_METRICS[] = {
    { L"最小文件大小", L"最小文件大小" }, { L"最大文件大小", L"最大文件大小" },
    { L"最小文件的大小", L"最小文件大小" }, { L"最大文件的大小", L"最大文件大小" },
    { L"最小的文件大小", L"最小文件大小" }, { L"最大的文件大小", L"最大文件大小" },
    { L"最小的文件", L"最小文件" }, { L"最大的文件", L"最大文件" },
    { L"最小文件", L"最小文件" }, { L"最大文件", L"最大文件" },
    { NULL, NULL }
};

/* `每个类型的最小文件` / `按类型统计最小文件大小` / `每个扩展名里最大的文件`：
   组行的“每组最小/最大文件（大小）”投影。这里只把口语折成规范分组值，
   SQL 由宿主 GroupSql 的 `最小文件/最小文件大小` 段生成。 */
static bool XjsAiMinMaxFileAlias(const std::wstring& in, std::wstring* out,
                                 std::wstring* format = nullptr) {
    const std::wstring s = XjsNlTrim(in);
    if (s.empty()) return false;
    for (const auto* d = XJS_AI_MINMAX_DIMS; d->word; d++) {
        const std::wstring prefixes[] = {
            std::wstring(L"按") + d->word + L"统计",
            std::wstring(L"按") + d->word + L"分组统计",
            std::wstring(L"按") + d->word + L"分组并统计",
            std::wstring(L"每个") + d->word + L"的",
            std::wstring(L"每种") + d->word + L"的",
            std::wstring(L"每个") + d->word + L"里",
            std::wstring(L"每种") + d->word + L"里",
        };
        for (const std::wstring& pre : prefixes) {
            if (s.size() <= pre.size() || s.compare(0, pre.size(), pre) != 0) continue;
            std::wstring tail = XjsNlTrim(s.substr(pre.size()));
            std::wstring sortTail;
            /* `按扩展名统计最大文件并按大小排序` = 组行投影 + 组间按总大小排；
               排序尾巴单独剥掉，别把整段当成认不出的度量词。 */
            static const std::wstring kSortBySize = L"并按大小排序";
            static const std::wstring kSortPlain = L"并排序";
            if (tail.size() > kSortBySize.size() &&
                tail.compare(tail.size() - kSortBySize.size(), kSortBySize.size(), kSortBySize) == 0) {
                tail = XjsNlTrim(tail.substr(0, tail.size() - kSortBySize.size()));
                sortTail = L",按总大小";
            } else if (tail.size() > kSortPlain.size() &&
                       tail.compare(tail.size() - kSortPlain.size(), kSortPlain.size(), kSortPlain) == 0) {
                /* 没点名排序字段 (`按类型统计最小文件并排序`): 与组查询的裸 `排序` 同口径，
                   按总大小排；若用户想按最小文件大小排，会写 `并按大小排序` 或点名字段。 */
                tail = XjsNlTrim(tail.substr(0, tail.size() - kSortPlain.size()));
                sortTail = L",按总大小";
            }
            for (const auto* m = XJS_AI_MINMAX_METRICS; m->word; m++) {
                if (tail != m->word) continue;
                *out = std::wstring(d->group) + L"," + m->arg + sortTail;
                return true;
            }
            /* `每个类型里最小的图片` / `每个文件夹里最大的PDF`: 只有调用方要格式词时
               才收这一形（归一化阶段不传 format，不能把 `图片` 悄悄丢了）。 */
            if (format) {
                static const struct { const wchar_t* word; const wchar_t* arg; } FMT[] = {
                    { L"最小的", L"最小文件" }, { L"最大的", L"最大文件" }, { NULL, NULL }
                };
                for (const auto* f = FMT; f->word; f++) {
                    const size_t n = wcslen(f->word);
                    if (tail.size() <= n || tail.compare(0, n, f->word) != 0) continue;
                    const std::wstring fw = XjsNlTrim(tail.substr(n));
                    if (fw.empty() || XjsNlExtSql("Ext", fw).empty()) continue;
                    *out = XjsAiGroupCanonical(d->group) + L"," + f->arg + sortTail;
                    *format = fw;
                    return true;
                }
            }
        }
    }
    return false;
}

/* `每个类型里最小的图片` 这类"组内格式极值"：返回组说明 + 格式词两张牌。
   格式词交给普通 EXT 胶囊先收窄候选，分组段只保留组 SQL 认识的 `最小/最大文件`；
   不把格式写进组 SQL（引擎组行路径不接额外 WHERE，见 xjs_nl_ai_group.cpp 注释）。 */
bool XjsAiGroupMinMaxFormatAlias(const std::wstring& in, std::wstring* groupSpec,
                                 std::wstring* format) {
    if (!groupSpec || !format) return false;
    format->clear();
    return XjsAiMinMaxFileAlias(in, groupSpec, format) && !format->empty();
}

/* `每个文件夹里文件名最长的图片` / `每个盘符里最新的图片` / `每个类型里总大小最大的图片`
   这一类组行极值：前缀与最小/最大文件同一张维度表，尾巴换成新的组行参数：
   · `最新文件` = 组行按 MAX(ModTime) 排（组 SQL 本来就带这一列，不新增投影）；
   · `最长文件名` / `最短文件名` = 组行加 MAX/MIN(LENGTH(FName)) 投影；
   · `按总大小` / `按总大小升序` = 既有组间 SUM(Size) 排序。
   格式词仍只交给前置 EXT 胶囊；组 SQL 不接收额外 WHERE（b177 实测）。 */
bool XjsAiGroupRowExtremeAlias(const std::wstring& in, std::wstring* groupSpec,
                               std::wstring* format) {
    if (!groupSpec || !format) return false;
    const std::wstring s = XjsNlTrim(in);
    if (s.empty()) return false;
    static const struct { const wchar_t* word; const wchar_t* arg; } TAILS[] = {
        { L"文件名最长的", L"最长文件名" }, { L"文件名最短的", L"最短文件名" },
        { L"名字最长的", L"最长文件名" }, { L"名字最短的", L"最短文件名" },
        { L"文件名长度最大的", L"最长文件名" }, { L"文件名长度最小的", L"最短文件名" },
        { L"最新的", L"最新文件" }, { L"总大小最大的", L"按总大小" },
        { L"总大小最小的", L"按总大小升序" }, { NULL, NULL }
    };
    for (const auto* d = XJS_AI_MINMAX_DIMS; d->word; d++) {
        const std::wstring prefixes[] = {
            std::wstring(L"每个") + d->word + L"里",
            std::wstring(L"每种") + d->word + L"里",
            std::wstring(L"每个") + d->word + L"的",
            std::wstring(L"每种") + d->word + L"的",
            std::wstring(L"按") + d->word + L"统计",
        };
        for (const std::wstring& pre : prefixes) {
            if (s.size() <= pre.size() || s.compare(0, pre.size(), pre) != 0) continue;
            const std::wstring tail = XjsNlTrim(s.substr(pre.size()));
            for (const auto* t = TAILS; t->word; t++) {
                const size_t n = wcslen(t->word);
                if (tail.size() < n || tail.compare(0, n, t->word) != 0) continue;
                std::wstring fw = XjsNlTrim(tail.substr(n));
                if (fw == L"文件") fw.clear();
                if (!fw.empty() && XjsNlExtSql("Ext", fw).empty()) continue;
                std::wstring canonical;
                if (!XjsAiMinMaxDimGroupOf(d->word, &canonical)) continue;
                *groupSpec = XjsAiGroupCanonical(canonical.c_str()) + L"," + t->arg;
                *format = fw;
                return true;
            }
        }
    }
    return false;
}
/* `总大小在100M到1G之间的文件夹` / `前5个平均大小在10M到100M之间的视频文件夹`：
   组行尺寸区间不再逐个硬编码。只接**点名了总/平均大小**且有明确上下界的说法；
   后面的外层类型词（视频/图片…）原样放在组维前，区间本身交给 XjsNlGroupSql 编译。 */
static bool XjsAiGroupRangeAlias(const std::wstring& in, std::wstring* out) {
    std::wstring s = XjsNlTrim(in);
    long long top = 1000;
    bool hasTop = false;
    if (s.size() > 2 && s[0] == L'前') {
        size_t i = 1;
        const size_t n0 = i;
        while (i < s.size() && iswdigit(s[i])) i++;
        if (i == n0 || i >= s.size() || s[i] != L'个') return false;
        top = _wtoi64(s.substr(n0, i - n0).c_str());
        if (top <= 0) return false;
        hasTop = true;
        s = XjsNlTrim(s.substr(i + 1));
    }
    for (const wchar_t* prefix : { L"总大小", L"平均大小" }) {
        const size_t plen = wcslen(prefix);
        if (s.size() <= plen || s.compare(0, plen, prefix) != 0) continue;
        const std::wstring body = XjsNlTrim(s.substr(plen));
        if (body.size() < 4 || body[0] != L'在') continue;
        const size_t to = body.find(L"到", 1);
        const size_t to2 = to == std::wstring::npos ? body.find(L"至", 1) : to;
        if (to2 == std::wstring::npos) continue;
        const size_t tail = body.find(L"之间", to2 + 1);
        if (tail == std::wstring::npos) continue;
        const std::wstring lo = XjsNlTrim(body.substr(1, to2 - 1));
        const std::wstring hi = XjsNlTrim(body.substr(to2 + 1, tail - to2 - 1));
        long long loBytes = 0, hiBytes = 0;
        if (lo.empty() || hi.empty() || !XjsNlSizeBytesLit(lo, &loBytes) || loBytes <= 0 ||
            !XjsNlSizeBytesLit(hi, &hiBytes) || hiBytes < loBytes) continue;
        std::wstring after = XjsNlTrim(body.substr(tail + 2));
        if (!after.empty() && after[0] == L'的') after = XjsNlTrim(after.substr(1));
        std::wstring outer;
        if (!after.empty()) {
            if (after == L"文件夹" || after == L"目录") {
                outer.clear();
            } else if (after.size() > 3 && after.compare(after.size() - 3, 3, L"文件夹") == 0) {
                outer = XjsNlTrim(after.substr(0, after.size() - 3));
            } else if (after.size() > 2 && after.compare(after.size() - 2, 2, L"目录") == 0) {
                outer = XjsNlTrim(after.substr(0, after.size() - 2));
            } else {
                continue;
            }
        }
        std::wstring spec;
        if (!outer.empty()) spec = outer + L",";
        spec += L"按文件夹分组,";
        spec += prefix;
        spec += body.substr(0, tail + 2);
        spec += L",前" + std::to_wstring(hasTop ? top : 1000) + L"组,按";
        spec += prefix;
        spec += L"排序";
        *out = spec;
        return true;
    }
    return false;
}

/* `平均评分大于4的文件夹` / `前5个总大小超过500M的目录` / `哪些文件夹总大小超过1G`：
   组行比较条件的通用折叠。只接点名了聚合列、带明确比较词、外层是文件夹/目录的整句；
   `的总大小` 这类排序/投影说法不在这里抢，仍走各自档。 */
static bool XjsAiGroupHavingAlias(const std::wstring& in, std::wstring* out) {
    std::wstring s = XjsNlTrim(in);
    bool outerFolder = false;
    if (s.size() > 2 && s.compare(0, 2, L"哪些") == 0) {
        s = XjsNlTrim(s.substr(2));
    }
    long long top = 1000;
    bool hasTop = false;
    if (s.size() > 2 && s[0] == L'前') {
        size_t i = 1;
        const size_t n0 = i;
        while (i < s.size() && iswdigit(s[i])) i++;
        if (i == n0 || i >= s.size() || s[i] != L'个') return false;
        top = _wtoi64(s.substr(n0, i - n0).c_str());
        if (top <= 0) return false;
        hasTop = true;
        s = XjsNlTrim(s.substr(i + 1));
    }
    if (s.rfind(L"文件夹", 0) == 0) { outerFolder = true; s = XjsNlTrim(s.substr(3)); }
    else if (s.rfind(L"目录", 0) == 0) { outerFolder = true; s = XjsNlTrim(s.substr(2)); }
    static const wchar_t* const SUBJ[] = {
        L"平均大小", L"总大小", L"平均评分", L"最小评分", L"最低评分",
        L"最大评分", L"最高评分", L"文件数量", L"文件数", L"数量", L"份数", NULL
    };
    static const struct { const wchar_t* word; const wchar_t* op; } OPS[] = {
        { L"不少于", L">=" }, { L"不低于", L">=" }, { L"不小于", L">=" }, { L"至少", L">=" },
        { L"超过", L">" }, { L"大于", L">" }, { L"高于", L">" }, { L"不超过", L"<=" },
        { L"不高于", L"<=" }, { L"不大于", L"<=" }, { L"不到", L"<" }, { L"小于", L"<" },
        { L"少于", L"<" }, { L"低于", L"<" }, { L"等于", L"=" }, { L"=", L"=" },
        { L">=", L">=" }, { L"<=", L"<=" }, { L">", L">" }, { L"<", L"<" }, { NULL, NULL }
    };
    for (const wchar_t* const* sp = SUBJ; *sp; sp++) {
        const size_t sn = wcslen(*sp);
        if (s.size() <= sn || s.compare(0, sn, *sp) != 0) continue;
        std::wstring body = XjsNlTrim(s.substr(sn));
        /* `最小评分在2到5之间`：区间是两条边界，交给组行 SQL 展开；
           这里先把尾上的 `的文件夹/目录` 摘掉，再原样挂回胶囊。 */
        if (body.rfind(L"在", 0) == 0) {
            std::wstring range = body;
            bool folderWrapped = false;
            if (range.size() > 3 && range.compare(range.size() - 3, 3, L"文件夹") == 0) {
                range = XjsNlTrim(range.substr(0, range.size() - 3));
                folderWrapped = true;
            } else if (range.size() > 2 && range.compare(range.size() - 2, 2, L"目录") == 0) {
                range = XjsNlTrim(range.substr(0, range.size() - 2));
                folderWrapped = true;
            }
            while (!range.empty() && range.back() == L'的') range.pop_back();
            range = XjsNlTrim(range);
            const size_t to = range.find(L"到", 1);
            const size_t to2 = to == std::wstring::npos ? range.find(L"至", 1) : to;
            const size_t tailAt = to2 == std::wstring::npos ? std::wstring::npos : range.find(L"之间", to2 + 1);
            if (tailAt != std::wstring::npos && (folderWrapped || tailAt + 2 == range.size())) {
                std::wstring suffix = XjsNlTrim(range.substr(tailAt + 2));
                if (!suffix.empty() && suffix[0] == L'的') suffix = XjsNlTrim(suffix.substr(1));
                const std::wstring lo = XjsNlTrim(range.substr(1, to2 - 1));
                const std::wstring hi = XjsNlTrim(range.substr(to2 + 1, tailAt - to2 - 1));
                auto num = [](const std::wstring& t) {
                    if (t.empty()) return false;
                    wchar_t* end = nullptr;
                    (void)wcstod(t.c_str(), &end);
                    return end && *end == L'\0';
                };
                if (num(lo) && num(hi)) {
                    std::wstring subj = *sp;
                    std::wstring sort = subj;
                    if (subj == L"最低评分") sort = L"最小评分";
                    else if (subj == L"最高评分") sort = L"最大评分";
                    std::wstring spec;
                    if (!suffix.empty()) spec = suffix + L",";
                    spec += L"按文件夹分组," + subj + range.substr(0, tailAt + 2) + L",前" +
                            std::to_wstring(hasTop ? top : 1000) + L"组,按" + sort + L"排序";
                    *out = spec;
                    return true;
                }
            }
        }
        const wchar_t* op = NULL;
        size_t valAt = 0;
        for (const auto* o = OPS; o->word; o++) {
            const size_t n = wcslen(o->word);
            if (body.size() > n && body.compare(0, n, o->word) == 0) { op = o->op; valAt = n; break; }
        }
        if (!op) continue;
        std::wstring val = XjsNlTrim(body.substr(valAt));
        while (!val.empty() && val.back() == L'的') val.pop_back();
        val = XjsNlTrim(val);
        if (!outerFolder) {
            if (val == L"文件夹" || val == L"目录") {
                val.clear();
            } else if (val.size() > 3 && val.compare(val.size() - 3, 3, L"文件夹") == 0) {
                val = XjsNlTrim(val.substr(0, val.size() - 3));
            } else if (val.size() > 2 && val.compare(val.size() - 2, 2, L"目录") == 0) {
                val = XjsNlTrim(val.substr(0, val.size() - 2));
            } else {
                continue;
            }
        }
        while (!val.empty() && val.back() == L'的') val.pop_back();
        val = XjsNlTrim(val);
        if (val.empty()) continue;
        if (std::wstring(*sp) == L"总大小" || std::wstring(*sp) == L"平均大小") {
            long long bytes = 0;
            if (!XjsNlSizeBytesLit(val, &bytes) || bytes < 0) continue;
        } else {
            bool num = true;
            for (wchar_t ch : val) if (!iswdigit(ch) && ch != L'.') { num = false; break; }
            if (!num) continue;
        }
        std::wstring subj = *sp;
        std::wstring sort = subj;
        const bool countSubj = (subj == L"文件数量" || subj == L"文件数" ||
                                subj == L"数量" || subj == L"份数");
        if (subj == L"最低评分") sort = L"最小评分";
        else if (subj == L"最高评分") sort = L"最大评分";
        else if (countSubj) sort = L"份数";
        std::wstring cond = countSubj ? (std::wstring(op) + val) : (subj + op + val);
        std::wstring spec = L"按文件夹分组," + cond + L",前" +
                            std::to_wstring(hasTop ? top : 1000) + L"组,按" + sort + L"排序";
        *out = spec;
        return true;
    }
    return false;
}

/* `总大小超过500M并且文件数量大于10的文件夹`：两条组行 HAVING 用 AND 串起来。
   只接外层是文件夹/目录、每段都能被单条折叠器读懂的句子；`或者` 的 OR 口径不同，
   没有明确设计前不在这里猜。 */
static bool XjsAiGroupHavingMultiAlias(const std::wstring& in, std::wstring* out) {
    std::wstring s = XjsNlTrim(in);
    if (s.find(L"或者") != std::wstring::npos) return false;
    if (s.size() > 2 && s.compare(0, 2, L"哪些") == 0) s = XjsNlTrim(s.substr(2));
    long long top = 1000;
    bool hasTop = false;
    if (s.size() > 2 && s[0] == L'前') {
        size_t i = 1;
        const size_t n0 = i;
        while (i < s.size() && iswdigit(s[i])) i++;
        if (i == n0 || i >= s.size() || s[i] != L'个') return false;
        top = _wtoi64(s.substr(n0, i - n0).c_str());
        if (top <= 0) return false;
        hasTop = true;
        s = XjsNlTrim(s.substr(i + 1));
    }
    if (s.rfind(L"文件夹", 0) == 0) s = XjsNlTrim(s.substr(3));
    else if (s.rfind(L"目录", 0) == 0) s = XjsNlTrim(s.substr(2));
    if (s.size() > 3 && s.compare(s.size() - 3, 3, L"文件夹") == 0)
        s = XjsNlTrim(s.substr(0, s.size() - 3));
    else if (s.size() > 2 && s.compare(s.size() - 2, 2, L"目录") == 0)
        s = XjsNlTrim(s.substr(0, s.size() - 2));
    while (!s.empty() && s.back() == L'的') s.pop_back();
    s = XjsNlTrim(s);
    static const wchar_t* const CONN[] = { L"并且", L"而且", L"同时", L"但是", L"但", L"且", NULL };
    std::vector<std::wstring> parts;
    size_t start = 0;
    for (size_t i = 0; i < s.size();) {
        bool hit = false;
        for (const wchar_t* const* c = CONN; *c; c++) {
            const size_t n = wcslen(*c);
            if (s.compare(i, n, *c) != 0) continue;
            parts.push_back(XjsNlTrim(s.substr(start, i - start)));
            start = i + n;
            i = start;
            hit = true;
            break;
        }
        if (!hit) i++;
    }
    parts.push_back(XjsNlTrim(s.substr(start)));
    if (parts.size() < 2) return false;
    std::wstring conds;
    std::wstring sort;
    for (const std::wstring& part : parts) {
        if (part.empty()) return false;
        std::wstring one;
        if (!XjsAiGroupHavingAlias(part + L"的文件夹", &one)) return false;
        const std::wstring pre = L"按文件夹分组,";
        if (one.rfind(pre, 0) != 0) return false;
        const size_t end = one.find(L",前", pre.size());
        if (end == std::wstring::npos) return false;
        const std::wstring cond = XjsNlTrim(one.substr(pre.size(), end - pre.size()));
        if (cond.empty()) return false;
        if (!conds.empty()) conds += L",";
        conds += cond;
        if (sort.empty()) {
            if (cond.rfind(L"总大小", 0) == 0) sort = L"总大小";
            else if (cond.rfind(L"平均大小", 0) == 0) sort = L"平均大小";
            else if (cond.rfind(L"平均评分", 0) == 0) sort = L"平均评分";
            else if (cond.rfind(L"最小评分", 0) == 0) sort = L"最小评分";
            else if (cond.rfind(L"最大评分", 0) == 0) sort = L"最大评分";
            else if (cond.rfind(L"文件", 0) == 0 || cond.rfind(L"数量", 0) == 0 ||
                     cond.rfind(L"份数", 0) == 0) sort = L"份数";
        }
    }
    if (conds.empty() || sort.empty()) return false;
    *out = L"按文件夹分组," + conds + L",前" +
           std::to_wstring(hasTop ? top : 1000) + L"组,按" + sort + L"排序";
    return true;
}

/* `按文件数量排序的文件夹` / `按总大小排序的目录并显示前10个` / `按平均评分排序的文件夹`:
   排序说法本身已经能把列翻成组行聚合列, 但原表只收了少量整句别名; 这里把
   `按<聚合列>[方向][排序]的<文件夹|目录>[显示]前N个` 统一折成 `@分组:` 的一行。
   只认带容器的形 (`按总大小排序` 这种裸说法仍走原别名/排序档), 不抢文件级排序。 */
static std::wstring XjsAiGroupSortFolderAlias(const std::wstring& in) {
    const std::wstring s = XjsNlTrim(in);
    struct Pre { const wchar_t* word; const wchar_t* sort; };
    static const Pre PRE[] = {
        { L"按文件数量", L"按份数" }, { L"按文件数", L"按份数" },
        { L"按总大小", L"按总大小" }, { L"按平均大小", L"按平均大小" },
        { L"按平均评分", L"按平均评分" }, { L"按评分", L"按平均评分" },
        { NULL, NULL }
    };
    auto numOf = [](const std::wstring& t, long long* n) {
        if (t.empty()) return false;
        if (XjsNlCnNum(t, n)) return *n > 0;
        wchar_t* end = NULL;
        const long long v = wcstoll(t.c_str(), &end, 10);
        if (end && *end == L'\0' && v > 0) { *n = v; return true; }
        return false;
    };
    for (const Pre* p = PRE; p->word; p++) {
        const size_t pn = wcslen(p->word);
        if (s.size() <= pn || s.compare(0, pn, p->word) != 0) continue;
        std::wstring r = XjsNlTrim(s.substr(pn));
        bool asc = false, dir = false;
        static const wchar_t* const ASC[] = { L"升序", L"正序", L"从小到大", L"从旧到新",
                                              L"从少到多", L"从低到高", L"由低到高", NULL };
        static const wchar_t* const DESC[] = { L"降序", L"倒序", L"逆序", L"从大到小", L"从新到旧",
                                               L"从多到少", L"从高到低", L"由高到低", NULL };
        for (const wchar_t* const* w = ASC; *w; w++)
            if (r.rfind(*w, 0) == 0) { r = XjsNlTrim(r.substr(wcslen(*w))); asc = true; dir = true; break; }
        if (!dir)
            for (const wchar_t* const* w = DESC; *w; w++)
                if (r.rfind(*w, 0) == 0) { r = XjsNlTrim(r.substr(wcslen(*w))); dir = true; break; }
        for (const wchar_t* v : { L"进行排序", L"排序", L"排列", L"排" })
            if (r.rfind(v, 0) == 0) { r = XjsNlTrim(r.substr(wcslen(v))); break; }
        if (r.rfind(L"的", 0) == 0) r = XjsNlTrim(r.substr(1));
        if (r.rfind(L"文件夹", 0) == 0) r = XjsNlTrim(r.substr(3));
        else if (r.rfind(L"目录", 0) == 0) r = XjsNlTrim(r.substr(2));
        else continue;
        for (const wchar_t* v : { L"并显示", L"显示", L"并列出", L"列出", L"取", L"只要" })
            if (r.rfind(v, 0) == 0) { r = XjsNlTrim(r.substr(wcslen(v))); break; }
        long long n = 1000;
        if (r.rfind(L"前", 0) == 0) {
            size_t i = 1;
            const size_t n0 = i;
            while (i < r.size() && iswdigit(r[i])) i++;
            if (i == n0)
                while (i < r.size() && XjsNlIsCnNum(r[i])) i++;
            const std::wstring num = r.substr(n0, i - n0);
            if (!num.empty() && numOf(num, &n)) {
                r = XjsNlTrim(r.substr(i));
                if (r.rfind(L"个", 0) == 0 || r.rfind(L"组", 0) == 0) r = XjsNlTrim(r.substr(1));
            } else n = 0;
        }
        if (n <= 0 || !r.empty()) continue;
        std::wstring out = L"按文件夹分组,前" + std::to_wstring(n) + L"组," + p->sort;
        if (dir && asc) out += L"升序";
        return out;
    }
    return std::wstring();
}

/* b189：`PDF数量最多的前5个类型` / `PDF数量最多的5个类型` / `按PDF数量排序的前5个类型`
   都是同一个组行 top-N，只是数量词在指标后或前缀是“按…排序”。先折成规范
   `前N个<指标>最<方向>的<维>`，后续仍走同一张 MET/DIM 表。 */
static size_t XjsAiFindSortVerb(const std::wstring& s) {
    const size_t a = s.find(L"排序");
    const size_t b = s.find(L"排列");
    if (a == std::wstring::npos) return b;
    if (b == std::wstring::npos) return a;
    return a < b ? a : b;
}

/* b199：把口语排序方向先归一成既有表里的规范词。
   `从多至少`/`由多至少`/`多至少`/`多到少` 都归 `从多到少`，其余方向同理；
   `降幂/升幂/逆序/反序/顺序` 归 `降序/升序/倒序/正序`。只做词形归一，
   不改指标与维名；未识别的方向原样留给后续报错。 */
static void XjsAiCanonSortDirs(std::wstring* out) {
    if (!out) return;
    std::wstring& s = *out;
    auto replaceAll = [&](const wchar_t* from, const wchar_t* to) {
        const std::wstring f = from, t = to;
        size_t pos = 0;
        while ((pos = s.find(f, pos)) != std::wstring::npos) {
            s.replace(pos, f.size(), t);
            pos += t.size();
        }
    };
    auto replaceBare = [&](const wchar_t* from, const wchar_t* to) {
        const std::wstring f = from, t = to;
        size_t pos = 0;
        while ((pos = s.find(f, pos)) != std::wstring::npos) {
            const bool prefixed = pos > 0 && (s[pos - 1] == L'从' || s[pos - 1] == L'由');
            if (prefixed) {
                pos += f.size();
                continue;
            }
            s.replace(pos, f.size(), t);
            pos += t.size();
        }
    };
    replaceAll(L"从多至少", L"从多到少");
    replaceAll(L"由多至少", L"从多到少");
    replaceAll(L"从少至多", L"从少到多");
    replaceAll(L"由少至多", L"从少到多");
    replaceAll(L"从少至少", L"从少到多");
    replaceAll(L"由少至少", L"从少到多");
    replaceAll(L"从大至小", L"从大到小");
    replaceAll(L"由大至小", L"从大到小");
    replaceAll(L"从小至大", L"从小到大");
    replaceAll(L"由小至大", L"从小到大");
    replaceAll(L"从高至低", L"从高到低");
    replaceAll(L"由高至低", L"从高到低");
    replaceAll(L"从低至高", L"从低到高");
    replaceAll(L"由低至高", L"从低到高");
    replaceBare(L"多至少", L"从多到少");
    replaceBare(L"少至多", L"从少到多");
    replaceBare(L"少至少", L"从少到多");
    replaceBare(L"大至小", L"从大到小");
    replaceBare(L"小至大", L"从小到大");
    replaceBare(L"高至低", L"从高到低");
    replaceBare(L"低至高", L"从低到高");
    replaceBare(L"多到少", L"从多到少");
    replaceBare(L"少到多", L"从少到多");
    replaceBare(L"大到小", L"从大到小");
    replaceBare(L"小到大", L"从小到大");
    replaceBare(L"高到低", L"从高到低");
    replaceBare(L"低到高", L"从低到高");
    replaceAll(L"降幂", L"降序");
    replaceAll(L"升幂", L"升序");
    replaceAll(L"逆序", L"倒序");
    replaceAll(L"反序", L"倒序");
    replaceAll(L"顺序", L"正序");
}

/* b200：方向词后连维名、既没有 `的` 也没有 `排序/排列` 时补全。
   `按音乐数量从多至少年份` / `前5组按总大小大至小文件夹` 先归成
   `…从多到少年份`，再由本函数补成 `…从多到少排序的年份`。
   只认已知维名后缀，指标前缀必须非空且不能只剩一个 `按`，不改其他句子。 */
static void XjsAiCompleteDirDim(std::wstring* out) {
    if (!out) return;
    static const wchar_t* const DIMS[] = {
        L"文件名长度", L"路径长度", L"文件类型", L"扩展名", L"文件夹", L"目录",
        L"年份", L"年度", L"月份", L"星期几", L"礼拜几", L"周几",
        L"季度", L"半年", L"盘符", L"评分", L"层数", L"类型",
        L"名称", L"首字母", L"大小", L"内容", L"别名", NULL
    };
    static const wchar_t* const DIRS[] = {
        L"从多到少", L"从少到多", L"从大到小", L"从小到大",
        L"从高到低", L"从低到高", L"降序", L"升序", L"正序", L"倒序",
        L"递增", L"递减", NULL
    };
    std::wstring& s = *out;
    for (const wchar_t* const* d = DIMS; *d; d++) {
        const std::wstring dim = *d;
        if (s.size() <= dim.size() || s.compare(s.size() - dim.size(), dim.size(), dim) != 0)
            continue;
        const std::wstring head = s.substr(0, s.size() - dim.size());
        for (const wchar_t* const* dir = DIRS; *dir; dir++) {
            const std::wstring dirWord = *dir;
            if (head.size() <= dirWord.size() ||
                head.compare(head.size() - dirWord.size(), dirWord.size(), dirWord) != 0)
                continue;
            const std::wstring metric = XjsNlTrim(head.substr(0, head.size() - dirWord.size()));
            if (metric.empty() || metric == L"按" || metric.size() < 2) continue;
            s = head + L"排序的" + dim;
            return;
        }
    }
}

/* b199：方向词后省略 `排序/排列` 时补一个规范动词，例如
   `按音乐数量降序的年份` / `按总大小从多到少的文件夹`。已有动词的
   `…降序排序的…` 不会命中，`…降序排列的…` 也不会被改写。 */
static void XjsAiAddSortVerbBeforeDe(std::wstring* out) {
    if (!out) return;
    static const wchar_t* const DIRS[] = {
        L"从多到少", L"从少到多", L"从大到小", L"从小到大",
        L"从高到低", L"从低到高", L"降序", L"升序", L"正序", L"倒序",
        L"递增", L"递减", NULL
    };
    std::wstring& s = *out;
    for (const wchar_t* const* d = DIRS; *d; d++) {
        const std::wstring from = std::wstring(*d) + L"的";
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::wstring::npos) {
            s.insert(pos + wcslen(*d), L"排序");
            pos += from.size() + 2;
        }
    }
}


static bool XjsAiTopNReverseAlias(const std::wstring& in, std::wstring* out) {
    const std::wstring s = XjsNlTrim(in);
    if (s.empty() || s.rfind(L"前", 0) == 0) return false;
    auto readNum = [](const std::wstring& t, size_t* pos, long long* n) {
        size_t i = 0;
        const size_t n0 = i;
        while (i < t.size() && iswdigit(t[i])) i++;
        if (i == n0)
            while (i < t.size() && XjsNlIsCnNum(t[i])) i++;
        if (i == n0) return false;
        const std::wstring num = t.substr(n0, i - n0);
        if (num.empty()) return false;
        if (num[0] >= L'0' && num[0] <= L'9') *n = _wtoi64(num.c_str());
        else if (!XjsNlCnNum(num, n)) return false;
        *pos = i;
        return *n > 0;
    };
    auto finish = [&](const std::wstring& metric, const std::wstring& adj,
                      const std::wstring& rest, bool allowDefault = false) {
        std::wstring r = XjsNlTrim(rest);
        if (r.rfind(L"前", 0) == 0) r = XjsNlTrim(r.substr(1));
        size_t i = 0;
        long long n = 0;
        std::wstring dim;
        if (readNum(r, &i, &n)) {
            if (i >= r.size() || (r[i] != L'个' && r[i] != L'组')) return false;
            dim = XjsNlTrim(r.substr(i + 1));
        } else if (allowDefault) {
            /* b195：`按音乐数量升序排序的年份` 省略了 `前N个`，按组行默认 1000 组；
               只放行计数/体积/评分/长度这类可聚合指标，`按名称排序的文件夹` 等排序
               说法不在这里截成 top-N。 */
            const bool countLike =
                metric.find(L"数量") != std::wstring::npos ||
                metric.find(L"数") != std::wstring::npos ||
                metric.find(L"份数") != std::wstring::npos ||
                metric.find(L"总大小") != std::wstring::npos ||
                metric.find(L"平均大小") != std::wstring::npos ||
                metric.find(L"平均评分") != std::wstring::npos ||
                metric.find(L"评分") != std::wstring::npos ||
                metric.find(L"星级") != std::wstring::npos ||
                metric.find(L"大小") != std::wstring::npos ||
                metric.find(L"长度") != std::wstring::npos ||
                metric.find(L"容量") != std::wstring::npos;
            if (!countLike) return false;
            /* `按文件数量排序的文件夹并显示前10个` 已有组行别名自己带数量尾，
               缺省 top-N 不能把它改写成 `前1000个…并显示前10个`。 */
            if (r.find(L"显示") != std::wstring::npos) return false;
            n = 1000;
            dim = XjsNlTrim(r);
        } else {
            return false;
        }
        if (dim.empty() || metric.empty() || adj.empty()) return false;
        *out = L"前" + std::to_wstring(n) + L"个" + metric + L"最" + adj + L"的" + dim;
        return true;
    };
    /* `<指标>最<方向>的前N个<维>` 或 `<指标>最<方向>的N个<维>` */
    {
        const size_t p = s.find(L'最');
        const size_t de = (p == std::wstring::npos) ? std::wstring::npos : s.find(L'的', p + 1);
        if (p != std::wstring::npos && de != std::wstring::npos && p > 0 && de > p + 1)
            return finish(XjsNlTrim(s.substr(0, p)), XjsNlTrim(s.substr(p + 1, de - p - 1)),
                          s.substr(de + 1));
    }
    /* `按<指标>[从多到少/从少到多]排序的[前]N个<维>` */
    if (s.rfind(L"按", 0) == 0) {
        const size_t se = XjsAiFindSortVerb(s);
        if (se == std::wstring::npos || se <= 1) return false;
        std::wstring metric = XjsNlTrim(s.substr(1, se - 1));
        std::wstring adj = L"多";
        for (const wchar_t* suf : { L"从少到多", L"从小到大", L"从低到高",
                                    L"由少到多", L"由小到大", L"由低到高",
                                    L"从少往多", L"从小往大", L"从低往高",
                                    L"升序", L"正序", L"递增" }) {
            const size_t sn = wcslen(suf);
            if (metric.size() > sn && metric.compare(metric.size() - sn, sn, suf) == 0) {
                metric = XjsNlTrim(metric.substr(0, metric.size() - sn));
                adj = L"少";
                break;
            }
        }
        for (const wchar_t* suf : { L"从多到少", L"从大到小", L"从高到低",
                                    L"由多到少", L"由大到小", L"由高到低",
                                    L"从多往少", L"从大往小", L"从高往低",
                                    L"降序", L"倒序", L"递减" }) {
            const size_t sn = wcslen(suf);
            if (metric.size() > sn && metric.compare(metric.size() - sn, sn, suf) == 0) {
                metric = XjsNlTrim(metric.substr(0, metric.size() - sn));
                break;
            }
        }
        std::wstring rest = XjsNlTrim(s.substr(se + 2));
        if (rest.rfind(L"的", 0) == 0) rest = XjsNlTrim(rest.substr(1));
        return finish(metric, adj, rest, true);
    }
    return false;
}

static std::wstring XjsAiNormalizeGroupAlias(const std::wstring& in) {
    std::wstring s = XjsAiFormatCountCanon(XjsNlTrim(in));
    /* b199：方向词先归一，再把省略的排序动词补回；这样
       `按音乐数量从多至少的年份` 与 `…从多到少排序的年份` 走同一条路。 */
    XjsAiCanonSortDirs(&s);
    XjsAiAddSortVerbBeforeDe(&s);
    XjsAiCompleteDirDim(&s);
    /* b199：归一后的 `递增/递减` 与其他方向词一样，由 XjsAiAddSortVerbBeforeDe
       统一补 `排序`；`递增排列的` 已有动词，不会被二次改写。 */
    /* `前5组按音乐数量排序的年份` = `按音乐数量排序的前5个年份`：
       数量词后的 `组按` 折成倒装形，仍交给 TopNReverseAlias 的统一表。 */
    if (s.rfind(L"前", 0) == 0) {
        size_t i = 1;
        while (i < s.size() && iswspace(s[i])) i++;
        const size_t n0 = i;
        while (i < s.size() && (iswdigit(s[i]) || XjsNlIsCnNum(s[i]))) i++;
        const std::wstring num = s.substr(n0, i - n0);
        while (i < s.size() && iswspace(s[i])) i++;
        if (!num.empty() && i < s.size() && s[i] == L'组') {
            std::wstring rest = XjsNlTrim(s.substr(i + 1));
            /* b195/b196：`前5组的/里/中/下` 与 `里面/里边/里头/当中/内` 只挡解析，
               先摘掉（长词在前，避免 `里面` 被单字 `里` 摘成 `面`），再进同一套前缀折叠。 */
            static const wchar_t* const PART[] = {
                L"里面的", L"里头的", L"里边的", L"里面", L"里头", L"里边",
                L"当中的", L"当中", L"之中的", L"之中", L"之内的", L"之内",
                L"中间的", L"中间", L"内部的", L"内部", L"内的", L"内",
                L"的", L"里", L"中", L"下", NULL
            };
            for (;;) {
                bool stripped = false;
                for (const wchar_t* const* p = PART; *p; p++) {
                    const size_t pn = wcslen(*p);
                    if (rest.size() >= pn && rest.compare(0, pn, *p) == 0) {
                        rest = XjsNlTrim(rest.substr(pn));
                        stripped = true;
                        break;
                    }
                }
                if (stripped) continue;
                if (!rest.empty() && (rest[0] == L'，' || rest[0] == L',' ||
                                      rest[0] == L'、' || rest[0] == L'；' ||
                                      rest[0] == L';' || rest[0] == L'：' || rest[0] == L':')) {
                    rest = XjsNlTrim(rest.substr(1));
                    continue;
                }
                break;
            }
            /* b197：`前5组PDF数量最多类型` / `…最多，类型` / `…最多的是类型`
               都是同一个组行 top-N，补回 `最多少` 与维名之间被省掉的 `的`。 */
            for (const wchar_t* word : { L"最多", L"最少" }) {
                const size_t p = rest.find(word);
                if (p == std::wstring::npos) continue;
                size_t after = p + wcslen(word);
                while (after < rest.size() &&
                       (rest[after] == L'，' || rest[after] == L',' || rest[after] == L'、' ||
                        rest[after] == L'；' || rest[after] == L';' || rest[after] == L'：' ||
                        rest[after] == L':'))
                    rest.erase(after, 1);
                if (after + 1 < rest.size() && rest[after] == L'的' && rest[after + 1] == L'是')
                    rest.erase(after + 1, 1);
                if (after < rest.size() && rest[after] != L'的') rest.insert(after, L"的");
            }
            /* `前5组 PDF 数量最多…`：只清指标前缀里的 ASCII 空格，不碰维名和值。 */
            size_t cut = rest.find(L'最');
            const size_t sortAt = XjsAiFindSortVerb(rest);
            if (sortAt != std::wstring::npos && (cut == std::wstring::npos || sortAt < cut))
                cut = sortAt;
            if (cut != std::wstring::npos) {
                std::wstring head = rest.substr(0, cut);
                std::wstring clean;
                for (wchar_t c : head)
                    if (!iswspace(c)) clean.push_back(c);
                rest = clean + rest.substr(cut);
            }
            if (rest.rfind(L"按", 0) == 0) rest = XjsNlTrim(rest.substr(1));
            const size_t se = XjsAiFindSortVerb(rest);
            if (se != std::wstring::npos && se > 0) {
                std::wstring metric = XjsNlTrim(rest.substr(0, se));
                std::wstring dim = XjsNlTrim(rest.substr(se + 2));
                if (dim.rfind(L"的", 0) == 0) dim = XjsNlTrim(dim.substr(1));
                if (!metric.empty() && !dim.empty())
                    s = L"按" + metric + L"排序的前" + num + L"个" + dim;
            } else {
                s = L"前" + num + L"组" + rest;
            }
        }
    }
    /* b198：`按音乐数量排名前5的年份` = 倒装 top-N；`排名前` 后的数量词
       可带 `个/组/名/条/份/位`，也可直接跟维名。 */
    if (s.rfind(L"按", 0) == 0) {
        const size_t rk = s.find(L"排名前");
        if (rk != std::wstring::npos && rk > 1) {
            std::wstring metric = XjsNlTrim(s.substr(1, rk - 1));
            size_t p = rk + wcslen(L"排名前");
            const size_t n0 = p;
            while (p < s.size() && (iswdigit(s[p]) || XjsNlIsCnNum(s[p]))) p++;
            const std::wstring num = s.substr(n0, p - n0);
            if (!num.empty()) {
                if (p < s.size() &&
                    (s[p] == L'个' || s[p] == L'组' || s[p] == L'名' ||
                     s[p] == L'条' || s[p] == L'份' || s[p] == L'位'))
                    p++;
                std::wstring dim = XjsNlTrim(s.substr(p));
                if (dim.rfind(L"的", 0) == 0) dim = XjsNlTrim(dim.substr(1));
                if (!metric.empty() && !dim.empty())
                    s = L"按" + metric + L"排序的前" + num + L"个" + dim;
            }
        }
    }
    /* b198：`按音乐数量排序的年份前5组` = `按音乐数量排序的前5个年份`：
       数量词在维名之后的尾巴统一翻到前面。 */
    if (s.rfind(L"按", 0) == 0) {
        const size_t se = XjsAiFindSortVerb(s);
        if (se != std::wstring::npos && se > 1) {
            std::wstring rest = XjsNlTrim(s.substr(se + 2));
            if (rest.rfind(L"的", 0) == 0) rest = XjsNlTrim(rest.substr(1));
            const size_t p = rest.rfind(L"前");
            if (p != std::wstring::npos && p > 0) {
                size_t q = p + 1;
                const size_t n0 = q;
                while (q < rest.size() && (iswdigit(rest[q]) || XjsNlIsCnNum(rest[q]))) q++;
                const std::wstring num = rest.substr(n0, q - n0);
                if (!num.empty()) {
                    if (q < rest.size() &&
                        (rest[q] == L'个' || rest[q] == L'组' || rest[q] == L'名' ||
                         rest[q] == L'条' || rest[q] == L'份' || rest[q] == L'位'))
                        q++;
                    if (q == rest.size()) {
                        const std::wstring dim = XjsNlTrim(rest.substr(0, p));
                        const std::wstring metric = XjsNlTrim(s.substr(1, se - 1));
                        /* `按文件数量排序的文件夹并显示前10个` 的尾巴是旧组行别名，
                           不能把 `并显示` 留在维名里；沿用 b195 的显示守卫。 */
                        if (!dim.empty() && dim.find(L"前") == std::wstring::npos &&
                            dim.find(L"显示") == std::wstring::npos)
                            s = L"按" + metric + L"排序的前" + num + L"个" + dim;
                    }
                }
            }
        }
    }
    {
        std::wstring rev;
        if (XjsAiTopNReverseAlias(s, &rev)) s = rev;
    }
    /* 裸 `按修改日期=星期几/礼拜几/周几分组` 归成路径 B 的 `按周几分组`；
       自然语句的 `每个星期几里…` 不经过这里，仍由下面的组行别名表接。 */
    if (s.rfind(L"按", 0) == 0) {
        for (const wchar_t* unit : { L"周几", L"星期几", L"礼拜几" }) {
            const std::wstring from = std::wstring(L"修改日期=") + unit;
            const size_t at = s.find(from);
            if (at != std::wstring::npos) s.replace(at, from.size(), L"周几");
        }
    }
    /* `按周几分组并按总大小排序`：组排序的 `并` 连接词不是分组动词，
       折成组值里已认的逗号分隔形（仅限 `分组并按…排序`）。 */
    {
        const size_t at = s.find(L"分组并按");
        if (at != std::wstring::npos && s.find(L"排序", at + 4) != std::wstring::npos)
            s.replace(at, 4, L"分组,按");
    }
    /* `每个周几里最大的文件` 这类"维 + 文件级极值"必须走裸组行参数，
       不能先被下面的格式路径把 `文件` 当成格式词吞掉（b183 实锤：周几维会整句红）。 */
    {
        std::wstring minmax;
        if (XjsAiMinMaxFileAlias(s, &minmax)) return minmax;
    }
    /* `每个类型里最小的图片`: 这是一句"格式 + 组行极值"，不是通用分组说法。
       交给 GroupAlias 会被折成 `按类型分组,最小文件`，`图片` 当场丢掉；原样留给
       XjsAiParseClauseGate 的 XjsAiGroupMinMaxFormatAlias 拆成 EXT + GROUP 两颗。 */
    {
        std::wstring gs, fw;
        if (XjsAiGroupMinMaxFormatAlias(s, &gs, &fw)) return s;
    }
    {
        std::wstring gs, fw;
        if (XjsAiGroupRowExtremeAlias(s, &gs, &fw)) return s;
    }
    /* b186：`前5个按总大小排序的文件夹` = 组行 `按总大小排序的文件夹显示前5个`；
       `前N个` 只提前了数量词，不改变“按文件夹分组取前 N 组”的语义。 */
    if (s.size() > 2 && s[0] == L'前') {
        size_t i = 1;
        const size_t n0 = i;
        while (i < s.size() && (iswdigit(s[i]) || XjsNlIsCnNum(s[i]))) i++;
        const std::wstring num = s.substr(n0, i - n0);
        if (!num.empty() && i < s.size() && s[i] == L'个') {
            const std::wstring rest = XjsNlTrim(s.substr(i + 1));
            const bool dirTail = rest.size() > 3 &&
                (rest.compare(rest.size() - 3, 3, L"文件夹") == 0 ||
                 rest.compare(rest.size() - 2, 2, L"目录") == 0);
            if (dirTail && rest.rfind(L"按", 0) == 0 && rest.find(L"排序") != std::wstring::npos) {
                const std::wstring cand = rest + L"显示前" + num + L"个";
                const std::wstring gs = XjsAiGroupSortFolderAlias(cand);
                if (!gs.empty()) return gs;
            }
        }
    }
    {
        const std::wstring sortFold = XjsAiGroupSortFolderAlias(s);
        if (!sortFold.empty()) return sortFold;
    }
    /* `前5个总大小最大的扩展名` / `前10个平均评分最低的类型`：任意分组维的 top-N
       都走同一条组行说法，不再为盘符/类型/扩展名逐个加别名。 */
    {
        if (s.size() > 2 && s[0] == L'前') {
            size_t i = 1;
            const size_t n0 = i;
            while (i < s.size() && iswdigit(s[i])) i++;
            std::wstring num = s.substr(n0, i - n0);
            if (num.empty()) {
                const size_t c0 = i;
                while (i < s.size() && XjsNlIsCnNum(s[i])) i++;
                num = s.substr(c0, i - c0);
            }
            long long n = 0;
            if (!num.empty()) {
                if (num[0] >= L'0' && num[0] <= L'9') n = _wtoi64(num.c_str());
                else if (!XjsNlCnNum(num, &n)) n = 0;
            }
            if (i < s.size() && (s[i] == L'个' || s[i] == L'组')) i++;
            const std::wstring rest = XjsNlTrim(s.substr(i));
            const size_t p = rest.find(L'最');
            if (n > 0 && p != std::wstring::npos && p > 0) {
                const size_t de = rest.find(L'的', p + 1);
                if (de != std::wstring::npos && de > p + 1) {
                    const std::wstring metric = XjsNlTrim(rest.substr(0, p));
                    const std::wstring adj = XjsNlTrim(rest.substr(p + 1, de - p - 1));
                    const std::wstring dim = XjsNlTrim(rest.substr(de + 1));
                    static const struct { const wchar_t* word; const wchar_t* sort; const wchar_t* obj; } MET[] = {
                        { L"总大小", L"按总大小排序", NULL }, { L"平均大小", L"按平均大小排序", NULL },
                        { L"PDF数量", L"按份数排序", L"PDF" }, { L"PDF文件数量", L"按份数排序", L"PDF" },
                        { L"PDF文件数", L"按份数排序", L"PDF" },
                        { L"压缩包数量", L"按份数排序", L"压缩包" }, { L"压缩包数", L"按份数排序", L"压缩包" },
                        { L"压缩包文件数量", L"按份数排序", L"压缩包" }, { L"压缩包文件数", L"按份数排序", L"压缩包" },
                        { L"音频数量", L"按份数排序", L"音频" }, { L"音频数", L"按份数排序", L"音频" },
                        { L"音频文件数量", L"按份数排序", L"音频" }, { L"音频文件数", L"按份数排序", L"音频" },
                        { L"音乐数量", L"按份数排序", L"音乐" }, { L"音乐数", L"按份数排序", L"音乐" },
                        { L"音乐文件数量", L"按份数排序", L"音乐" }, { L"音乐文件数", L"按份数排序", L"音乐" },
                        { L"电子书数量", L"按份数排序", L"电子书" }, { L"电子书数", L"按份数排序", L"电子书" },
                        { L"电子书文件数量", L"按份数排序", L"电子书" }, { L"电子书文件数", L"按份数排序", L"电子书" },
                        { L"图片数量", L"按份数排序", L"图片" }, { L"图片数", L"按份数排序", L"图片" },
                        { L"图片文件数量", L"按份数排序", L"图片" }, { L"图片文件数", L"按份数排序", L"图片" },
                        { L"视频数量", L"按份数排序", L"视频" }, { L"视频数", L"按份数排序", L"视频" },
                        { L"视频文件数量", L"按份数排序", L"视频" }, { L"视频文件数", L"按份数排序", L"视频" },
                        { L"文档数量", L"按份数排序", L"文档" }, { L"文档数", L"按份数排序", L"文档" },
                        { L"文档文件数量", L"按份数排序", L"文档" }, { L"文档文件数", L"按份数排序", L"文档" },
                        { L"文件数量", L"按份数排序", NULL }, { L"文件数", L"按份数排序", NULL },
                        { L"数量", L"按份数排序", NULL }, { L"平均评分", L"按平均评分排序", NULL },
                        { L"平均星级", L"按平均评分排序", NULL }, { L"评分", L"按平均评分排序", NULL },
                        { L"星级", L"按平均评分排序", NULL }, { NULL, NULL, NULL }
                    };
                    static const struct { const wchar_t* word; const wchar_t* group; } DIM[] = {
                        { L"盘符", L"按盘符分组" }, { L"磁盘", L"按盘符分组" },
                        { L"类型", L"按类型分组" }, { L"文件类型", L"按类型分组" },
                        { L"扩展名", L"按扩展名分组" }, { L"格式", L"按扩展名分组" },
                        { L"后缀", L"按扩展名分组" }, { L"年份", L"按年份分组" },
                        { L"年", L"按年份分组" }, { L"月份", L"按月份分组" },
                        { L"月", L"按月份分组" }, { L"文件夹", L"按文件夹分组" },
                        { L"目录", L"按文件夹分组" },
                        /* b184：周几维的组行 top-N。 */
                        { L"周几", L"按周几分组" }, { L"星期几", L"按周几分组" },
                        { L"礼拜几", L"按周几分组" },
                        /* b188：格式计数在任意维上取 top-N，复用同一张 MET/DIM 表。 */
                        { L"季度", L"按修改日期=季度分组" }, { L"季", L"按修改日期=季度分组" },
                        { L"半年", L"按修改日期=半年分组" }, { L"半年度", L"按修改日期=半年分组" },
                        { L"天", L"按修改日期=天分组" }, { L"日", L"按修改日期=天分组" },
                        { L"小时", L"按修改日期=小时分组" }, { L"整点", L"按修改日期=小时分组" },
                        { L"评分", L"按评分分组" }, { L"星级", L"按评分分组" },
                        { L"层数", L"按层数分组" }, { L"深度", L"按层数分组" },
                        { L"首字母", L"按首字母分组" }, { L"文件名长度", L"按文件名长度分组" },
                        { L"路径长度", L"按路径长度分组" }, { L"大小区间", L"按大小区间分组" },
                        { L"大小范围", L"按大小区间分组" }, { L"别名", L"按别名分组" },
                        { L"备注名", L"按别名分组" }, { L"内容", L"按内容分组" },
                        { L"名称", L"按文件名分组" }, { L"文件名", L"按文件名分组" },
                        { L"路径", L"按路径分组" }, { L"大小", L"按大小分组" },
                        { L"体积", L"按大小分组" }, { NULL, NULL }
                    };
                    const wchar_t* sort = NULL;
                    const wchar_t* obj = NULL;
                    /* `前5个文件最多的周几`：裸 `文件` 只在 多/少 时是份数，
                       `文件最大` 不是"组里文件最多"，别把极值误读成计数。 */
                    if (metric == L"文件" && (adj == L"多" || adj == L"少"))
                        sort = L"按份数排序";
                    for (const auto* m = MET; m->word && !sort; m++)
                        if (metric == m->word) { sort = m->sort; obj = m->obj; break; }
                    const wchar_t* group = NULL;
                    for (const auto* d = DIM; d->word; d++)
                        if (dim == d->word) { group = d->group; break; }
                    bool asc = false;
                    if (sort && group && (adj == L"小" || adj == L"少" || adj == L"低")) asc = true;
                    else if (sort && group && (adj == L"大" || adj == L"多" || adj == L"高")) asc = false;
                    else sort = NULL;
                    if (sort && group) {
                        std::wstring out;
                        if (obj && *obj) out = std::wstring(obj) + L",";
                        out += group;
                        out += L",前" + std::to_wstring(n) + L"组," + sort;
                        if (asc) out += L"升序";
                        return out;
                    }
                }
            }
        }
    }
    /* `文件数量最多的前10个文件夹` / `总大小最大的前5个目录`：把组行问法里多出来的
       数量前缀去掉，还原成 `…最多的10个文件夹`，仍走同一张别名/通用折叠表。 */
    {
        const size_t q = s.find(L"的前");
        if (q != std::wstring::npos && q > 0) {
            const size_t p = s.rfind(L"最", q);
            const size_t after = q + 2;
            if (p != std::wstring::npos && q - p < 6 && after < s.size() &&
                (iswdigit(s[after]) || XjsNlIsCnNum(s[after]))) {
                s.erase(q + 1, 1);   /* 去掉 `前`，保留 `的10个…` */
            }
        }
    }
    /* `按文件数量排序的前10个目录` = 按文件夹分组取前 10 组（组行才数得清子项）。 */
    {
        static const wchar_t* const PRE = L"按文件数量排序的前";
        const size_t pn = wcslen(PRE);
        if (s.size() > pn && s.compare(0, pn, PRE) == 0) {
            const size_t ge = s.find(L'个', pn);
            if (ge != std::wstring::npos) {
                const std::wstring num = XjsNlTrim(s.substr(pn, ge - pn));
                long long n = 0;
                if (!num.empty() && iswdigit(num[0])) n = _wtoi64(num.c_str());
                else if (!XjsNlCnNum(num, &n)) n = 0;
                if (n > 0)
                    return L"按文件夹分组,前" + std::to_wstring(n) + L"组,按份数排序";
            }
        }
    }
    /* 组行区间说法必须赶在通用折叠之前：通用折叠只认比较词，会把它拆成
       “按文件夹分组”并把区间留成红字。 */
    {
        std::wstring range;
        if (XjsAiGroupRangeAlias(s, &range)) return range;
        std::wstring multi;
        if (XjsAiGroupHavingMultiAlias(s, &multi)) return multi;
        std::wstring having;
        if (XjsAiGroupHavingAlias(s, &having)) return having;
        static const struct { const wchar_t* from; const wchar_t* to; } RANGE[] = {
            { L"前10个总大小超过500M的文件夹", L"按文件夹分组,总大小>500M,前10组,按总大小排序" },
            { L"前5个平均评分大于3的目录", L"按文件夹分组,平均评分>3,前5组,按平均评分排序" },
            { NULL, NULL }
        };
        for (const auto* r = RANGE; r->from; r++)
            if (s == r->from) return r->to;
    }
    const std::wstring gen = XjsAiGenericGroupAlias(s);
    if (gen != s) return gen;
    static const struct { const wchar_t* from; const wchar_t* to; } ALIAS[] = {
        { L"每个月创建的文件数量", L"按创建日期=月分组,前1000组,按份数排序" },
        { L"每个月修改的文件数量", L"按修改日期=月分组,前1000组,按份数排序" },
        { L"每小时创建的文件数量", L"按创建日期=小时分组,前1000组,按份数排序" },
        { L"每小时修改的文件数量", L"按修改日期=小时分组,前1000组,按份数排序" },
        { L"每天创建的文件数量", L"按创建日期=日分组,前1000组,按份数排序" },
        { L"每天修改的文件数量", L"按修改日期=日分组,前1000组,按份数排序" },
        { L"按总大小排序", L"按文件夹分组,前1000组,按总大小排序" },
        { L"按总大小从大到小排序", L"按文件夹分组,前1000组,按总大小从大到小排序" },
        { L"按平均大小排序", L"按文件夹分组,前1000组,按平均大小排序" },
        { L"按平均大小从大到小排序", L"按文件夹分组,前1000组,按平均大小从大到小排序" },
        { L"按视频数量排序", L"视频,按文件夹分组,按份数排序" },
        { L"按视频数量从多到少排序", L"视频,按文件夹分组,按份数从多到少排序" },
        { L"按文件数量排序", L"按文件夹分组,前1000组,按份数排序" },
        { L"按文件数量排序的文件夹", L"按文件夹分组,前1000组,按份数排序" },
        { L"按文件数量排序的目录", L"按文件夹分组,前1000组,按份数排序" },
        { L"按文件数量排序的文件夹并显示前10个", L"按文件夹分组,前10组,按份数排序" },
        { L"按文件数量排序的目录并显示前10个", L"按文件夹分组,前10组,按份数排序" },
        { L"按文件数量排序的文件夹显示前10个", L"按文件夹分组,前10组,按份数排序" },
        { L"按文件数量排序的目录显示前10个", L"按文件夹分组,前10组,按份数排序" },
        { L"按文件数量从多到少排序的文件夹", L"按文件夹分组,前1000组,按份数从多到少排序" },
        { L"按文件数量从多到少排序的目录", L"按文件夹分组,前1000组,按份数从多到少排序" },
        { L"按文件数量从多到少排序", L"按文件夹分组,前1000组,按份数从多到少排序" },
        { L"统计每个文件夹的文件数量", L"按文件夹分组,前1000组,按份数排序" },
        { L"每个文件夹的文件数量", L"按文件夹分组,前1000组,按份数排序" },
        { L"统计每个文件夹的视频数量", L"视频,按文件夹分组,按份数排序" },
        { L"每个文件夹的视频数量", L"视频,按文件夹分组,按份数排序" },
        { L"统计每个文件夹的图片数量", L"图片,按文件夹分组,按份数排序" },
        { L"每个文件夹的图片数量", L"图片,按文件夹分组,按份数排序" },
        { L"统计每个文件夹的PDF数量", L"PDF,按文件夹分组,按份数排序" },
        { L"每个文件夹的PDF数量", L"PDF,按文件夹分组,按份数排序" },
        { L"每个文件夹的总大小", L"按文件夹分组,前1000组,按总大小排序" },
        { L"统计每个文件夹的总大小", L"按文件夹分组,前1000组,按总大小排序" },
        { L"每个文件夹的平均大小", L"按文件夹分组,前1000组,按平均大小排序" },
        { L"统计每个文件夹的平均大小", L"按文件夹分组,前1000组,按平均大小排序" },
        { L"每种格式的数量", L"按扩展名分组,按份数排序" },
        { L"每种格式有多少", L"按扩展名分组,按份数排序" },
        { L"各类型的占比", L"按类型分组,按份数排序" },
        { L"各类型占比", L"按类型分组,按份数排序" },
        { L"每个盘符的文件数量", L"按盘符分组,按份数排序" },
        { L"每个盘符的文件数", L"按盘符分组,按份数排序" },
        { L"每个盘符的总大小", L"按盘符分组,按总大小排序" },
        { L"每个类型的平均大小", L"按类型分组,按平均大小排序" },
        { L"每个扩展名的总大小", L"按扩展名分组,按总大小排序" },
        { L"平均大小最大的10个文件夹", L"按文件夹分组,前10组,按平均大小排序" },
        { L"平均大小最大的10个目录", L"按文件夹分组,前10组,按平均大小排序" },
        { L"平均评分最高的10个文件夹", L"按文件夹分组,前10组,按平均评分排序" },
        { L"平均评分最高的10个目录", L"按文件夹分组,前10组,按平均评分排序" },
        { L"图片数量最多的5个文件夹", L"图片,按文件夹分组,前5组,按份数排序" },
        { L"视频数量最少的10个目录", L"视频,按文件夹分组,前10组,按份数从少到多排序" },
        { L"按文件夹大小排序", L"按文件夹分组,前1000组,按总大小排序" },
        { L"按文件夹大小从大到小排序", L"按文件夹分组,前1000组,按总大小从大到小排序" },
        { L"按目录大小排序", L"按文件夹分组,前1000组,按总大小排序" },
        { L"按文件夹总大小排序", L"按文件夹分组,前1000组,按总大小排序" },
        { L"按文件夹平均大小排序", L"按文件夹分组,前1000组,按平均大小排序" },
        { L"按子文件数排序", L"不是文件夹,按文件夹分组,前1000组,按份数排序" },
        { L"按子文件数量排序", L"不是文件夹,按文件夹分组,前1000组,按份数排序" },
        { L"按子文件夹数排序", L"文件夹,按文件夹分组,前1000组,按份数排序" },
        { L"按子目录数排序", L"文件夹,按文件夹分组,前1000组,按份数排序" },
        { L"文件数量最多的10个文件夹", L"按文件夹分组,前10组,按份数排序" },
        { L"文件数量最多的10个目录", L"按文件夹分组,前10组,按份数排序" },
        { L"文件数量最多的5个盘符", L"按盘符分组,前5组,按份数排序" },
        { L"总大小最大的5个类型", L"按类型分组,前5组,按总大小排序" },
        { L"平均评分最高的10个类型", L"按类型分组,前10组,按平均评分排序" },
        { L"平均大小最小的10个扩展名", L"按扩展名分组,前10组,按平均大小排序" },
        { L"总大小最大的10个文件夹", L"按文件夹分组,前10组,按总大小排序" },
        { L"总大小最大的10个目录", L"按文件夹分组,前10组,按总大小排序" },
        { L"子文件数最多的10个文件夹", L"不是文件夹,按文件夹分组,前10组,按份数排序" },
        { L"子文件数最多的10个目录", L"不是文件夹,按文件夹分组,前10组,按份数排序" },
        { L"子文件数最多的目录", L"按文件夹分组,前1000组,按份数排序" },
        { L"子文件数最多的文件夹", L"按文件夹分组,前1000组,按份数排序" },
        { L"按类型统计总大小", L"按类型分组,按总大小排序" },
        { L"按类型统计文件数量", L"按类型分组,按份数排序" },
        { L"按类型统计数量", L"按类型分组,按份数排序" },
        { L"按类型看文件数量", L"按类型分组,按份数排序" },
        { L"按类型看文件数", L"按类型分组,按份数排序" },
        { L"按类型看总大小", L"按类型分组,按总大小排序" },
        { L"按类型看平均评分", L"按类型分组,按平均评分排序" },
        { L"按类型看最小评分", L"按类型分组,按最小评分排序" },
        { L"按盘符看总大小", L"按盘符分组,按总大小排序" },
        { L"按盘符看文件数量", L"按盘符分组,按份数排序" },
        { L"按盘符看平均评分", L"按盘符分组,按平均评分排序" },
        { L"按盘符看最大评分", L"按盘符分组,按最大评分排序" },
        { L"按年份看文件数量", L"按年份分组,按份数排序" },
        { L"按年份看总大小", L"按年份分组,按总大小排序" },
        { L"按年份看平均大小", L"按年份分组,按平均大小排序" },
        { L"按月份看文件数量", L"按月份分组,按份数排序" },
        { L"按月份看总大小", L"按月份分组,按总大小排序" },
        { L"按盘符分组统计文件数量", L"按盘符分组,按份数排序" },
        { L"按盘符分组统计总大小", L"按盘符分组,按总大小排序" },
        { L"按修改年份分组统计数量", L"按年份分组,按份数排序" },
        { L"按修改年份分组统计总大小", L"按年份分组,按总大小排序" },
        { L"文件数量最多的文件夹", L"按文件夹分组,前1组,按份数排序" },
        { L"文件数量最多的目录", L"按文件夹分组,前1组,按份数排序" },
        { L"总大小超过1G的文件夹", L"按文件夹分组,总大小>1G,前1000组,按总大小排序" },
        { L"总大小超过1G的目录", L"按文件夹分组,总大小>1G,前1000组,按总大小排序" },
        { L"总大小大于1G的文件夹", L"按文件夹分组,总大小>1G,前1000组,按总大小排序" },
        { L"总大小大于1G的目录", L"按文件夹分组,总大小>1G,前1000组,按总大小排序" },
        { L"总大小至少1G的文件夹", L"按文件夹分组,总大小>=1G,前1000组,按总大小排序" },
        { L"总大小至少1G的目录", L"按文件夹分组,总大小>=1G,前1000组,按总大小排序" },
        { L"总大小不低于2G的文件夹", L"按文件夹分组,总大小>=2G,前1000组,按总大小排序" },
        { L"总大小小于100M的文件夹", L"按文件夹分组,总大小<100M,前1000组,按总大小排序" },
        { L"平均大小大于10M的文件夹", L"按文件夹分组,平均大小>10M,前1000组,按平均大小排序" },
        { L"平均大小大于10M的目录", L"按文件夹分组,平均大小>10M,前1000组,按平均大小排序" },
        { L"平均大小超过10M的文件夹", L"按文件夹分组,平均大小>10M,前1000组,按平均大小排序" },
        { L"平均大小超过5M的目录", L"按文件夹分组,平均大小>5M,前1000组,按平均大小排序" },
        { L"平均大小不小于1M的文件夹", L"按文件夹分组,平均大小>=1M,前1000组,按平均大小排序" },
        { L"平均大小小于1M的文件夹", L"按文件夹分组,平均大小<1M,前1000组,按平均大小排序" },
        { L"平均大小不低于10M的文件夹", L"按文件夹分组,平均大小>=10M,前1000组,按平均大小排序" },
        { L"总大小最大的20个文件夹", L"按文件夹分组,前20组,按总大小排序" },
        { L"总大小最大的20个目录", L"按文件夹分组,前20组,按总大小排序" },
        { L"文件数量最少的5个文件夹", L"按文件夹分组,前5组,按份数从少到多排序" },
        { L"文件数量最少的5个目录", L"按文件夹分组,前5组,按份数从少到多排序" },
        { L"按类型统计平均大小", L"按类型分组,按平均大小排序" },
        { L"按盘符统计总大小", L"按盘符分组,按总大小排序" },
        { L"按盘符统计图片数量", L"图片,按盘符分组,按份数排序" },
        { L"按盘符统计视频数量", L"视频,按盘符分组,按份数排序" },
        { L"按年份统计文件数量", L"按年份分组,按份数排序" },
        { L"按年份统计数量", L"按年份分组,按份数排序" },
        { L"按月份统计图片数量", L"图片,按月份分组,按份数排序" },
        { L"按月份统计文件数量", L"按月份分组,按份数排序" },
        { L"按修改年份统计总大小", L"按年份分组,按总大小排序" },
        { L"按修改年份统计平均大小", L"按年份分组,按平均大小排序" },
        { L"总大小超过1G的文件夹按大小排序", L"按文件夹分组,总大小>1G,前1000组,按总大小排序" },
        { L"总大小超过1G的文件夹按名称排序", L"按文件夹分组,总大小>1G,前1000组,按名称排序" },
        { L"平均大小大于10M的文件夹按大小排序", L"按文件夹分组,平均大小>10M,前1000组,按平均大小排序" },
        { NULL, NULL }
    };
    /* `文件数量最多的文件夹是哪个`：口语问句尾巴不是条件，先剥掉再做整句表。 */
    std::wstring key = s;
    static const wchar_t* const ASK_TAIL[] = { L"是哪一个文件夹", L"是哪个文件夹", L"是哪一个", L"是哪个", NULL };
    for (const wchar_t* const* p = ASK_TAIL; *p; p++) {
        const size_t n = wcslen(*p);
        if (key.size() > n && key.compare(key.size() - n, n, *p) == 0) {
            key = XjsNlTrim(key.substr(0, key.size() - n));
            break;
        }
    }
    for (const auto* a = ALIAS; a->from; a++)
        if (key == a->from) return a->to;
    /* 带前置条件的同款（`图片按总大小排序` / `昨天改过的视频按文件数量排序`）：
       聚合列只能落在组行，前置那一段仍按普通条件解析；只挡明显否定的整句，避免把
       `不要按总大小排序` 这类话改写成一次查询。 */
    static const struct { const wchar_t* suffix; const wchar_t* to; } SUFFIX[] = {
        { L"按总大小从大到小排序", L"按文件夹分组,前1000组,按总大小从大到小排序" },
        { L"按总大小排序", L"按文件夹分组,前1000组,按总大小排序" },
        { L"按平均大小从大到小排序", L"按文件夹分组,前1000组,按平均大小从大到小排序" },
        { L"按平均大小排序", L"按文件夹分组,前1000组,按平均大小排序" },
        { L"按文件数量从多到少排序", L"按文件夹分组,前1000组,按份数从多到少排序" },
        { L"按文件数量排序", L"按文件夹分组,前1000组,按份数排序" },
        { L"按份数从多到少排序", L"按文件夹分组,前1000组,按份数从多到少排序" },
        { L"按份数排序", L"按文件夹分组,前1000组,按份数排序" },
        { NULL, NULL }
    };
    for (const auto* a = SUFFIX; a->suffix; a++) {
        const size_t n = wcslen(a->suffix);
        if (s.size() <= n || s.compare(s.size() - n, n, a->suffix) != 0) continue;
        const std::wstring prefix = XjsNlTrim(s.substr(0, s.size() - n));
        if (prefix.empty()) continue;
        if (prefix.find(L',') != std::wstring::npos || prefix.find(L'，') != std::wstring::npos ||
            prefix.find(L';') != std::wstring::npos || prefix.find(L'；') != std::wstring::npos ||
            prefix.find(L'|') != std::wstring::npos) continue;
        if (prefix.rfind(L"不要", 0) == 0 || prefix.rfind(L"别", 0) == 0 ||
            prefix.rfind(L"不", 0) == 0) continue;
        return prefix + L"," + a->to;
    }
    return s;
}

bool XjsNlAiSplit(const std::wstring& text, std::vector<XjsNlAiCond>* out, std::wstring* err,
                  int* errKind, const std::vector<std::wstring>* types,
                  const std::vector<XjsNlAiDictItem>* dict, const XjsNlAiFields* fields) {
    if (!out) return false;
    out->clear();
    if (err) err->clear();
    if (errKind) *errKind = XJS_AIERR_PARSE;      /* 缺省 = "这句没读懂"; 失败说明里可能改判成别的种类 */
    /* 组内格式极值 (`每个类型里最小的图片` / `每个文件夹里最大的PDF`): 必须在
       路径/系统文件夹归一之前拦下来 —— 后面的 `图片`→系统文件夹别名会把格式词改成
       `图片夹`，组行别名就只剩 `按类型分组,最小文件`，格式当场丢失。 */
    {
        std::wstring gs, fw;
        if ((text.rfind(L"每", 0) == 0 || text.rfind(L"按", 0) == 0) &&
            XjsAiGroupMinMaxFormatAlias(text, &gs, &fw)) {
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
    {
        std::wstring gs, fw;
        if ((text.rfind(L"每", 0) == 0 || text.rfind(L"按", 0) == 0) &&
            XjsAiGroupRowExtremeAlias(text, &gs, &fw)) {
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
    if (XjsAiTopN(text, out)) return true;
    /* b186：非 top-N 的 `非空文件夹/非空目录` 走包含档的 `有文件或者有子文件夹`
       （子项至少一类非空）。top-N 已在上一步接走，`前5个非空文件夹` 仍走它自己的
       SQL 分支，不会被这里改写。 */
    std::wstring nonEmptyText = text;
    {
        static const wchar_t* const DIRS[] = { L"文件夹", L"目录", NULL };
        static const wchar_t* const PRE[] = { L"非空的", L"非空", NULL };
        for (const wchar_t* const* d = DIRS; *d; d++) {
            for (const wchar_t* const* p = PRE; *p; p++) {
                const std::wstring from = std::wstring(*p) + *d;
                const std::wstring to = std::wstring(L"有文件或者有子文件夹的") + *d;
                for (size_t at = nonEmptyText.find(from); at != std::wstring::npos;
                     at = nonEmptyText.find(from, at + to.size()))
                    nonEmptyText.replace(at, from.size(), to);
            }
        }
    }
    const XjsAiCtx cx{ 0, types, dict, XjsAiVocabFp(types, dict), fields };   /* 整条递归链共用一份: 深度从 0 起, 词典与它的指纹整份带走 */
    /* `有且仅有一个视频` = `有正好一个视频`: `且` 在**分句**层是连接词 (`有` + `仅有一个…`),
       必须先归一化再做子句切分, 否则包含档永远见不到这句话 (2026-10-23 语料) */
    std::wstring normText = nonEmptyText;
    /* 两数量连说在**归一/分句之前**先按原文认一次：`两个下划线和一个点`
       走到后面的归一链时，`一个点` 会被截成 `个点`，两数量连说就再也进不去。
       先把句尾 `的<类型词>` 摘下来，正文仍只认两条计数；类型尾巴按原文补回。
       带标签的句子这里失败，照旧走后面。 */
    {
        std::wstring pairText = XjsNlTrim(text);
        std::wstring pairType;
        size_t pairTs = 0;
        int pairDir = -1;
        if (XjsNlTypeTail(pairText, &pairTs, &pairDir) && pairTs > 0 &&
            pairText[pairTs - 1] == L'的') {
            pairType = XjsNlTrim(pairText.substr(pairTs));
            pairText = XjsNlTrim(pairText.substr(0, pairTs - 1));
        }
        /* 格式词尾 (`…的视频`) 不在类型词表里，用同一条“最后一个 的 + 已知格式”兜住。 */
        if (pairType.empty()) {
            const size_t de = pairText.rfind(L'的');
            if (de != std::wstring::npos && de > 0 && de + 1 < pairText.size()) {
                const std::wstring tail = XjsNlTrim(pairText.substr(de + 1));
                int td = -1;
                if (!tail.empty() && (XjsNlTypeExpr(tail, &td) || !XjsNlExtSql("Ext", tail).empty())) {
                    pairType = tail;
                    pairText = XjsNlTrim(pairText.substr(0, de));
                }
            }
        }
        XjsAiPattern pair1, pair2;
        if (XjsAiRegexGen::TryCountPair(pairText, &pair1, &pair2)) {
            XjsAiPush(out, pair1.ToCond(XQD_NAME));
            XjsAiPush(out, pair2.ToCond(XQD_NAME));
            if (!pairType.empty()) {
                XjsNlAiCond e;
                if (!XjsAiTypeCondOf(pairType, &e)) {
                    e.dim = XQD_EXT;
                    e.value = pairType;
                    e.pin = -1;
                }
                XjsAiPush(out, e);
            }
            return true;
        }
    }
    {
        static const struct { const wchar_t* a, *b; } NORM[] = {
            { L"有且仅有", L"有正好" }, { L"有且只有", L"有正好" },
            { L"且仅有", L"正好" }, { L"且只有", L"正好" },
            /* `不是A也不是B`: 两段共用一个"不是", 在**分句前**拆成两条 (各自走取反档) ——
               取反档只认开头的否定词, 合在一句里第二段永远进不去 (2026-10-23)。
               替换串**不许包含被替换串** (`,也不是` 会把循环喂成无限增长)。
               `既不是A也不是B` 是同一句的口语形，先把 `既不是` 折成 `不是`，
               否则 `也不是` 虽然拆开了，前半截 `既不是A` 仍进不了取反档 (2026-12-03 批量语料)。 */
            { L"既不是", L"不是" }, { L"也不是", L",不是" }, { L"并且不是", L",不是" },
            { L"而且不是", L",不是" }, { L"且不是", L",不是" },
            /* `除了A和B的路径长度大于N` 里 `的路径长度` 会在分句前被当成路径尾巴，
               多路径并集只剩第一项；统一折成 `里路径长度`，与 `除了A和B里路径长度` 同路
               (2026-12-03 b170)。 */
            { L"的路径长度", L"里路径长度" },
            /* `名字部分包含报告` = 名字里含报告: `部分` 是口语的"那一栏", 不参与取值
               (2026-12-03 语料此前落字面量 `部分包含报告`) */
            { L"文件名部分", L"文件名" }, { L"名字部分", L"名字" }, { L"名称部分", L"名称" },
            /* `文件名本身/本体包含报告` = 名字里含; `扩展名那一截/那段/部分` = 扩
               展名这一栏 (2026-12-03 语料: 两类此前都落字面量) */
            { L"文件名本身", L"文件名" }, { L"文件名本体", L"文件名" },
            { L"名字本身", L"名字" }, { L"名字本体", L"名字" },
            { L"扩展名那一截", L"扩展名" }, { L"扩展名那段", L"扩展名" },
            { L"扩展名那部分", L"扩展名" }, { L"扩展名部分", L"扩展名" },
            { L"后缀名那一截", L"后缀名" }, { L"后缀那一截", L"后缀名" },
            { L"后缀名那段", L"后缀名" }, { L"后缀那段", L"后缀名" },
            /* `文件名去掉扩展名以后的名字包含报告` = 主名含报告: 整段折回 `文件名`,
               否则残留的 `的名字` 会被当成取值 (2026-12-03 语料) */
            { L"文件名去掉扩展名以后的名字", L"主文件名" },
            { L"文件名去掉扩展名之后的名字", L"主文件名" },
            { L"文件名去掉扩展名后的名字", L"主文件名" },
            { L"文件名去掉后缀名以后的名字", L"主文件名" },
            { L"文件名去掉后缀以后的名字", L"主文件名" },
            { L"文件名去掉后缀之后的名字", L"主文件名" },
            { L"文件名去掉后缀后的名字", L"主文件名" },
            /* `不带扩展名的名字包含报告` = 主名含报告 (主名天然无点): 这一族此前被
               negattr 当成"名字里不含『扩展名』三个字"的取反正则 (2026-12-03 语料) */
            { L"不带扩展名的名字", L"主文件名" }, { L"不带扩展名的名称", L"主文件名" },
            { L"不带扩展名的文件名", L"主文件名" },
            { L"不带后缀的名字", L"主文件名" }, { L"不带后缀的名称", L"主文件名" },
            { L"不带后缀的文件名", L"主文件名" },
            { L"不带点的名字", L"主文件名" }, { L"不带点的名称", L"主文件名" },
            { L"不带点的文件名", L"主文件名" },
            { L"没有点的名字", L"主文件名" }, { L"没有点的名称", L"主文件名" },
            { L"没有点的文件名", L"主文件名" },
            { L"不含扩展名的名字", L"主文件名" }, { L"不含扩展名的名称", L"主文件名" },
            { L"不含扩展名的文件名", L"主文件名" },
            { L"不含后缀的名字", L"主文件名" }, { L"不含后缀的名称", L"主文件名" },
            { L"不含后缀的文件名", L"主文件名" },
            { L"不含点的名字", L"主文件名" }, { L"不含点的名称", L"主文件名" },
            { L"不含点的文件名", L"主文件名" },
            { L"没有后缀的名字", L"主文件名" }, { L"没有后缀的文件名", L"主文件名" },
            /* `文件名的扩展名/后缀` = 所属助词 + 扩展名标签, 折成连写省得各档再猜 `的`
               (`文件名的扩展名长度是4` 曾落 NAME[符数是4] 的怪值, 2026-12-03 语料) */
            { L"文件名的扩展名", L"扩展名" }, { L"文件名的后缀名", L"后缀名" },
            { L"文件名的后缀", L"后缀名" }, { L"文件名的格式", L"文件格式" },
            { L"文件名的类型", L"文件类型" },
            { L"文件的扩展名", L"扩展名" }, { L"文件的后缀", L"后缀名" },
            { L"文件后缀名", L"后缀名" }, { L"文件后缀", L"后缀名" },
            /* `扩展名的长度是2到4` = 扩展名长度 (所属助词挡在长度档前, 2026-12-03 语料) */
            { L"扩展名的长度", L"扩展名长度" }, { L"后缀名的长度", L"后缀名长度" },
            { L"后缀的长度", L"后缀长度" }, { L"扩展的长度", L"扩展长度" },
            /* `去掉扩展名后长度是4` = 主名长度 (去掉后缀剩下的就是主名, 2026-12-03 语料) */
            { L"文件名去掉扩展名后的长度", L"主文件名长度" },
            { L"文件名去掉扩展名后长度", L"主文件名长度" },
            { L"文件名去掉后缀后的长度", L"主文件名长度" },
            { L"文件名去掉后缀后长度", L"主文件名长度" },
            { L"去掉扩展名后的长度", L"主文件名长度" }, { L"去掉扩展名后长度", L"主文件名长度" },
            { L"去掉后缀后的长度", L"主文件名长度" }, { L"去掉后缀后长度", L"主文件名长度" },
            /* `扩展名不为空` = 有扩展名: 折成 `文件名有扩展名` (有后缀形状), 否则会被取反闸
               拆成 NAME 取反 + 大小条件 (2026-12-03 语料)。
               带 `的` 的整 phrase 必须排在裸形前面, 否则 `扩展名不是空的` 会先吃
               `扩展名不是空` 再剩一个 `的`, 落成“有点”而不是“点后还有字符”。 */
            { L"扩展名不是空的", L"文件名有扩展名" }, { L"扩展名不为空的", L"文件名有扩展名" },
            { L"扩展名非空的", L"文件名有扩展名" },
            { L"后缀名不是空的", L"文件名有后缀" }, { L"后缀名不为空的", L"文件名有后缀" },
            { L"后缀不是空的", L"文件名有后缀" }, { L"后缀不为空的", L"文件名有后缀" },
            { L"后缀非空的", L"文件名有后缀" },
            { L"扩展名不为空", L"文件名有扩展名" }, { L"扩展名不是空", L"文件名有扩展名" },
            { L"扩展名非空", L"文件名有扩展名" }, { L"后缀不为空", L"文件名有后缀" },
            { L"后缀不是空", L"文件名有后缀" }, { L"后缀非空", L"文件名有后缀" },
            { NULL, NULL }
        };
        for (const auto* m = NORM; m->a; m++) {
            const size_t n = wcslen(m->a);
            for (size_t at = normText.find(m->a); at != std::wstring::npos; at = normText.find(m->a, at))
                normText.replace(at, n, m->b);
        }
    }
    /* `扩展名长度是4`: 引擎没有"扩展名长度"这一列 (无此列闸直接报 `长度`, 走不到子句解析)。
       名称档能把 `扩展名字符数是4` 编成 `^.{N}$` 钉扩展名 —— 只把 `长度` 归一成 `字符数`;
       比较词 (`扩展名长度大于4`) 不归, 扩展名长度只有"正好"这一读法 (2026-12-03 语料) */
    {
        static const wchar_t* const LEN2CH[] = { L"扩展名长度", L"后缀名长度", L"后缀长度", L"扩展长度", NULL };
        for (const wchar_t* const* q = LEN2CH; *q; q++) {
            const size_t qn = wcslen(*q);
            for (size_t pos = normText.find(*q); pos != std::wstring::npos; pos = normText.find(*q, pos)) {
                size_t r = pos + qn;
                while (r < normText.size() && (normText[r] == L' ' || normText[r] == L'　')) r++;
                bool take = false;
                if (r < normText.size()) {
                    const wchar_t ch = normText[r];
                    take = (ch == L'是' || ch == L'为' || ch == L'等' || ch == L'正' || ch == L'刚' ||
                            ch == L'恰' || ch == L'数' || ch == L'字' || ch == L'大' || ch == L'小' ||
                            ch == L'少' || ch == L'多' || ch == L'超' || ch == L'不' || ch == L'至' ||
                            ch == L'最' || ch == L'高' || ch == L'低' || ch == L'到' ||
                            ch == L'>' || ch == L'<' || ch == L'=' || ch == L'≥' || ch == L'≤' ||
                            iswdigit(ch) || XjsNlIsCnNum(ch));
                }
                if (!take) { pos += qn; continue; }
                const std::wstring rep = std::wstring(*q, qn - 2) + L"字符数";
                normText.replace(pos, qn, rep);
                pos += rep.size();
            }
        }
    }
    XjsAiExpandBothParts(normText);
    XjsAiFoldEitherContains(normText);
    if (XjsAiTryEitherEquality(normText, out)) return true;
    normText = XjsAiNormalizeNameCompound(normText);
    /* 文件级没有“组总大小”这一列：`总大小不为0的文件` 就是 `大小不为0的文件`。
       只收句尾明确是 `文件` 的窄形；`…的文件夹` 仍走分组总大小，不能折。 */
    if (normText.size() > 2 && normText.compare(normText.size() - 2, 2, L"文件") == 0) {
        static const struct { const wchar_t* from; const wchar_t* to; } FILE_TOTAL[] = {
            { L"总大小不为0", L"大小不为0" }, { L"总大小不为零", L"大小不为零" },
            { L"总大小不等于0", L"大小不等于0" }, { L"总大小不等于零", L"大小不等于零" },
            { L"总大小为0", L"大小为0" }, { L"总大小为零", L"大小为零" },
            { NULL, NULL }
        };
        for (const auto* m = FILE_TOTAL; m->from; m++) {
            const size_t at = normText.find(m->from);
            if (at != std::wstring::npos) {
                normText.replace(at, wcslen(m->from), m->to);
                break;
            }
        }
    }
    /* `文件数量为0的文件夹` = 该目录下没有文件；复用空目录族的“没有文件”判据。
       只认整句这一形，`按类型统计文件数量为0` 仍走分组阈值。 */
    for (const wchar_t* dir : { L"文件夹", L"目录" }) {
        const std::wstring from = std::wstring(L"文件数量为0的") + dir;
        if (normText == from) { normText = std::wstring(L"没有文件的") + dir; break; }
    }
    /* 路径否定必须在**别名并集之前**归一：`XjsAiNormalizePathAlias` 会把
       `桌面和下载` 先折成 `[桌面|下载]`，之后就看不见 `和`，也补不出 `里` 了。 */
    {
        const std::wstring pathText = XjsAiNegPathRewriteText(normText);
        if (!pathText.empty()) normText = pathText;
        normText = XjsAiNormSizeLiterals(normText);
    }
    normText = XjsAiNormalizePathAlias(normText);
    normText = XjsAiNormalizeSysFolderUnion(normText);
    normText = XjsAiNormalizeGroupAlias(normText);
    /* 输入过程中的**句尾分隔符** (`…，字幕格式的申请表、`): 一句话胶囊是每敲一个字重算,
       列完几条条件后末尾挂个逗号/顿号是常态; 旧写法把它留给失败定位, 整句被最后一个标点
       拖红 (2026-11-04 亿级语料普查 12284 条代表行报 `err=、`)。只在**句中已有分隔符**
       (确实在列多条件) 时剥整句尾上那一串; 句中的分隔符照旧由 XjsAiClauses 分句。
       单子句的 `视频、` 是"还没说完的半句话", 断言矩阵钉它红字 —— 不许因为容错把它变绿
       (§7.5 反向断言, 2026-10-20 全量审计口径)。剥完为空 = 纯标点噪声, clauses 为空回假。
       收句英文句点由 XjsAiClauses::flush 自己剥, 冒号可能是标签的一部分, 两者都不动 */
    bool hasInnerSep = false;
    for (size_t i = 0; i + 1 < normText.size(); i++) {
        const wchar_t c = normText[i];
        if (c == L',' || c == L'，' || c == L'、' || c == L';' || c == L'；') {
            hasInnerSep = true; break;
        }
    }
    if (hasInnerSep) {
        while (!normText.empty()) {
            const wchar_t c = normText.back();
            if (c == L',' || c == L'，' || c == L'、' || c == L';' || c == L'；' ||
                c == L'。' || c == L'！' || c == L'?' || c == L'？' || iswspace(c)) {
                normText.pop_back();
                continue;
            }
            break;
        }
        normText = XjsNlTrim(normText);
    }
    std::vector<std::wstring> clauses;
    XjsAiClauses(normText, &clauses);
    XjsAiInheritBareBounds(&clauses);
    if (clauses.empty()) return false;
    if (clauses.size() > XJS_AI_MAX_CLAUSE) {
        if (err) *err = text;
        return false;
    }
    /* 被逗号切开的"段限定"子句 (`… ,不考虑扩展名`): 先记下来, 句子解析完再挂 (写法顺序无关) */
    int dangle = -1;
    std::wstring dangTxt;
    /* 被逗号切开的"统计列往哪边排" (`统计一下文件最多的文件夹,按最多的排序`): 同上, 句子解析完再挂。
       statSortSubj = 那句话点名的主体 (`按视频数量排序` → `视频`); 空 = 没点名, 挂最后一颗统计。
       statSortKind = 那句说了哪种数法 (`总大小` 一族 / `数量` 一族), 只写主体没带标签 = -1 两种都认 */
    int statSort = -2;
    int statSortKind = -1;
    std::wstring statSortSubj;
    std::wstring statSortTxt;
    /* 组行的排序说法 (`按平均大小排序`) 写在 `@分组:` 之前时先记在这儿, 句子解析完再挂上去 (-1 = 没说) */
    int grpSort = -1;
    bool grpSortAsc = false;
    std::wstring grpSortTxt;
    /* 组行的另外两段参数 (`重复的文件,至少3份` 的阈值 · `哪些目录最占地方,前10` 的取几组) 同理:
       它们不是一颗筛选条件, 挂在链上那颗 `@分组:` 的值里才成立 (与上面排序同一套挂法) */
    std::wstring grpParam, grpParamTxt;
    /* 组行的文件夹聚合条件（`总大小>1G` / `平均大小>10M`），与阈值/排序同一套“先记后挂”。 */
    std::wstring grpHaving, grpHavingTxt;
    /* 组行的**时间单位**说法 (`…分组,按年份`) 写在分组之外时先记在这儿, 句子解析完再挂 (-1/空 = 没说) */
    std::wstring grpUnit, grpUnitTxt;
    bool noop = false;                                       /* 至少有一个"不排序"这类无操作子句 */
    bool shellNoop = false;                                  /* 至少有一个"整句只是客套"的子句 (见上面) */
    for (const auto& clause : clauses) {
      std::wstring s = XjsNlTrim(clause);
        if (s.empty()) continue;
        /* `包含5个文件,每个文件体积大于5M` / `文件夹里有视频,视频体积大于5G`: 逗号把补充说明切成了
           独立子句 —— 它是**上一颗包含的附加说明** (条件并到同一组、共用一个计数)。挂回去重验,
           验不过再按独立子句走。
           两种认法: ① `每个…` 开头; ② **以上一段的主语开头** (`视频体积大于5G` 里的 `视频` 就是
           上一段的 `视频` —— 重复主语 = 在补充它, 不另起一颗扩展名) */
        /* 可挂靠的包含条件 = **最后一颗 CONTAIN / STAT**, 且它后面只剩外层的类型词 (`文件夹`/`目录`):
           `有视频的文件夹,每个视频大于1G` 的 `文件夹` 是外层对象, 不许因为它在末尾就
           把 `每个…` 当成独立条件 (会拆出 `扩展名:每个` + 一颗打在目录上的大小条件)。
           统计颗的内层与包含共用同一条编译路, 所以那句"每个…"同样并得进去 */
        int ci = -1;
        for (int i = (int)out->size() - 1; i >= 0; i--)
            if ((*out)[i].dim == XQD_CONTAIN || (*out)[i].dim == XQD_STAT) { ci = i; break; }
        bool tailOnlyTypes = ci >= 0;
        for (size_t i = (size_t)ci + 1; tailOnlyTypes && i < out->size(); i++) {
            int td = -1;
            if ((*out)[i].dim != XQD_EXT || !XjsNlTypeExpr((*out)[i].value, &td)) tailOnlyTypes = false;
        }
        if (tailOnlyTypes) {
            bool qualifier = XjsNlContainIsEach(s);
            std::vector<XjsNlContainPart> prev;
            const bool prevOk = XjsNlContainParts((*out)[ci].value, &prev) && !prev.empty();
            if (!qualifier && prevOk) {
                const std::wstring& subj = prev.back().subject;
                if (!subj.empty() && s.size() > subj.size() && _wcsnicmp(s.c_str(), subj.c_str(), subj.size()) == 0)
                    qualifier = true;
            }
            if (qualifier) {
                const std::wstring merged = (*out)[ci].value + L"," + s;
                std::vector<XjsNlContainPart> parts;
                bool okParts = XjsNlContainParts(merged, &parts) && !parts.empty();
                /* 只是挂了个空的 `每个` (没有新条件) = 不成立, 别把垃圾并进值里 */
                if (prevOk && parts.size() <= prev.size()) okParts = false;
                for (size_t pi = 0; okParts && pi < parts.size(); pi++) {
                    std::vector<XjsNlAiCond> tmp;
                    if (!XjsAiParseClause(parts[pi].subject, &tmp, cx) || tmp.empty()) okParts = false;
                }
                /* 挂到统计颗上时"每段都不许写个数"那道闸照样得成立 (统计编不出阈值, 并进去
                   只会静默丢掉个数 —— 与 XjsAiStatValueOk 同一条口径) */
                if (okParts && (*out)[ci].dim == XQD_STAT)
                    for (const auto& p : parts) if (p.cmp != 0) { okParts = false; break; }
                if (okParts) { (*out)[ci].value = merged; continue; }
            }
        }
        /* `5个文件,每个文件大于5M` 这类**裸合并**没有可挂靠的包含条件:
           `每个…` 只能是上一颗 `@包含:` 的附加说明, 不许当成独立条件
           (否则会拆出 `扩展名:每个` 这种不存在的条件)。首颗也拦 —— `每个文件大于5M`
           曾落成 扩展名:每个 + 大小。 */
        if (XjsNlContainIsEach(s)) {
            /* 只拦**没有可挂靠对象**的裸附加说明 (`每个文件大于5M` / `每个`).
               有外层目录 (`每个没有视频的文件夹` / `每一个空文件夹`)、盘符短语 (`每个盘`)、
               纯类型词 (`每个文件夹`) 都是完整的一句, 交给正常链路 */
            size_t ets = 0;
            int edir = -1;
            const bool outerDir = XjsNlTypeTail(s, &ets, &edir) && ets > 0 && edir == 1;
            std::vector<std::wstring> droots;
            const bool disk = XjsNlDiskRoots(s, &droots);
            bool wholeCondAfterQuant = false;
            {
                size_t qn = 0;
                if (XjsNlQuantHead(s, &qn)) {
                    const std::wstring rest = XjsNlTrim(s.substr(qn));
                    int td = -1;
                    if (!rest.empty() && XjsNlTypeExpr(rest, &td)) wholeCondAfterQuant = true;
                    else if (!rest.empty()) {
                        /* 量词后面只跟一个**格式/类型词** (`每个视频` / `每一个视频`)、一句
                           完整包含 (`每个文件夹里有3个视频`) 或**一句完整的分组请求**
                           (`每个文件夹多大` → 一颗 `@分组:`) = 整句自己成立；后面还挂大小/算子
                           (`每个文件大于5M`) 就是没有可挂靠对象的裸合并 → 红字 */
                        std::vector<XjsNlAiCond> rc;
                        wholeCondAfterQuant = XjsAiParseClause(rest, &rc, cx.Next()) && rc.size() == 1 &&
                                              (rc[0].dim == XQD_EXT || rc[0].dim == XQD_CONTAIN ||
                                               rc[0].dim == XQD_SQL || rc[0].dim == XQD_GROUP);
                    }
                }
            }
            if (!outerDir && !disk && !wholeCondAfterQuant) {
                if (err) *err = s;
                XjsAiMoveTailLast(out);
                return false;
            }
        }
        /* `评分>=5且<=10`: `且` 把第二个比较式切成独立子句。上一颗是评分时, 以比较算子
           开头的子句仍归评分档 (否则 `<=10` 会被尺寸档读成 10 字节, 评分上限静默丢失) */
        if (!out->empty() && out->back().dim == XQD_SCORE) {
            /* 算子前缀 (含中文同义词, 长词在前): `评分低于20且高于5` / `评分高于5并且低于20` 里的续句
               与 `且<=10` 同路 —— 早前只认符号和 大于/小于, 高于/低于 会漏到尺寸档 */
            static const wchar_t* const OPHEAD[] = {
                L"<=", L">=", L"<", L">", L"=", L"不等于", L"不为", L"不多于", L"不少于",
                L"不高于", L"不低于", L"不超过", L"大于", L"小于", L"高于", L"低于",
                L"超过", L"不到", L"至少", L"至多", L"最多", L"最少", L"等于", NULL
            };
            bool scoreCont = false;
            for (const wchar_t* const* p = OPHEAD; *p; p++)
                if (s.compare(0, wcslen(*p), *p) == 0) { scoreCont = true; break; }
            if (scoreCont) {
                const std::string sql = XjsNlScoreSql("Score", s);
                if (!sql.empty()) {
                    XjsNlAiCond sc;
                    sc.dim = XQD_SCORE;
                    sc.value = s;
                    sc.pin = -1;
                    XjsAiPush(out, sc);
                    continue;
                }
            }
        }
        /* 先认**普通排序档** (`按类型排序` / `按文件夹排序` = 一列 @排序:)。
           下面那段"统计列往哪边排"的认法吃的是"虚词 + 方向 + 剩下的可数主体", 而 类型/文件夹
           既是可数主体也是引擎的排序字段 —— 让它先跑会把一句正常的 `按X排序` 判成
           "句里没有统计颗可挂" 的红字 (2026-10-22 实测 `按类型排序` 整句读不懂) */
        {
            XjsNlAiCond sc;
            if (XjsAiTrySort(s, &sc)) { XjsAiPush(out, sc); continue; }
        }
        /* `统计一下文件最多的文件夹,按最多的排序`: 后半截自己不产条件, 它说的是句里那颗统计列
           往哪边排。句里已经有统计颗就当场挂上 (写在后面的常见写法); 还没有就先记着,
           句子解析完再补给后面生出来的统计颗 (写在前面那句) —— 两头都对不上 = 把那一截报出来,
           不静默丢掉用户写的字 (与"不考虑扩展名"那组限定语同一套挂法) */
        {
            int sd = 0, sk = -1;
            std::wstring ss;
            if (XjsAiStatSortRef(s, &sd, &ss, &sk)) {
                if (!XjsAiApplyStatSort(out, sd, ss, sk)) {
                    /* 两句限定语互相冲突 (`按最多的排序,按最少的排序` / 点了两个列) = 两段都报出来,
                       不按"最后一句生效"静默裁决 (换个语序结果就变) */
                    if (statSort != -2 && (statSort != sd || statSortSubj != ss || statSortKind != sk)) {
                        if (err) *err = statSortTxt.empty() ? s : (statSortTxt + L"," + s);
                        XjsAiMoveTailLast(out);
                        return false;
                    }
                    statSort = sd;
                    statSortSubj = ss;
                    statSortKind = sk;
                    statSortTxt = s;
                }
                continue;
            }
        }
        /* `最近半年的视频,分组,按年份哦`: 逗号把"按哪一档时间"切成了独立子句 —— 它说的是**分组
           那一维的单位**, 自己不成条件 (排序档里没有"年份"这一列, 筛选档更没有)。
           当场挂到已解析出的日期分组上; 还没有分组就先记着, 句子解析完再挂
           (`按年份,分组` 这个语序同样要说得通) —— 与上面组行排序/阈值同一套挂法 */
        {
            std::wstring gu;
            if (XjsAiGroupUnitClause(s, &gu)) {
                if (!XjsAiApplyGroupUnit(out, gu)) {
                    if (!grpUnit.empty() && grpUnit != gu) {
                        if (err) *err = grpUnitTxt.empty() ? s : (grpUnitTxt + L"," + s);
                        XjsAiMoveTailLast(out);
                        return false;
                    }
                    grpUnit = gu;
                    grpUnitTxt = s;
                }
                continue;
            }
        }
        /* `按月分组,按平均大小排序`: 组行不是文件, `平均大小`/`总大小`/`份数` 这些**排序档里没有的列**
           只有挂在分组那一段才算得出来 (聚合列)。句里已经有 `@分组:` 就当场挂上; 还没有就先记着,
           解析完补给后面那颗 (`按平均大小排序,按文件夹分组` 这个语序同样要说得通) ——
           两头都对不上 = 把那一截报出来, 不静默丢掉用户写的字 (与上面统计列的挂法同一条口径)。
           排在统计列那段**之后**: `按最多数量排序` 那种"数出来那一列往哪排"归统计, 不归组行 */
        {
            int gt = -1; bool ga = false;
            XjsNlAiCond gsc;
            /* **排序档吃得下的不让给它抢**：`按体积排一下哦` 这类带语气词的写法, 第一轮的 XjsAiTrySort
               失手 (它不剥尾上的 哦/呗/哈), 链路上面还有剥气语的兜底 —— 抢过来又挂不上分组,
               等于把这句原有的读法弄丢了 (2026-11-02 语料对账: 11 句 `按X排一下/排呗` 由绿转红) */
            if (XjsAiGroupSortRef(s, &gt, &ga) && !XjsAiTrySort(XjsNlStripTailPleasure(XjsNlTrim(s)), &gsc)) {
                if (!XjsAiApplyGroupSort(out, gt, ga)) {
                    if (grpSort >= 0 && (grpSort != gt || grpSortAsc != ga)) {
                        if (err) *err = grpSortTxt.empty() ? s : (grpSortTxt + L"," + s);
                        XjsAiMoveTailLast(out);
                        return false;
                    }
                    grpSort = gt; grpSortAsc = ga; grpSortTxt = s;
                }
                continue;
            }
        }
        /* `总大小超过1G的文件夹,按总大小排序` 的逗号子句：聚合条件不是独立筛选条，
           挂到最后那颗 `@分组:` 上；还没有分组就先记着，句子解析完再挂。 */
        {
            std::wstring hv;
            if (XjsAiGroupHavingClause(s, &hv)) {
                if (!XjsAiApplyGroupHaving(out, hv)) {
                    if (!grpHaving.empty() && grpHaving != hv) {
                        if (err) *err = grpHavingTxt.empty() ? s : (grpHavingTxt + L"," + s);
                        XjsAiMoveTailLast(out);
                        return false;
                    }
                    grpHaving = hv;
                    grpHavingTxt = s;
                }
                continue;
            }
        }
        /* `重复的文件,至少3份` / `哪些目录最占地方,前10`: 阈值与"取几组"这两段话自己不是一颗筛选
           条件, 它们是**组行的参数** —— 与上面排序那段同一套挂法 (当场挂 / 先记着 / 两头对不上就把
           这一截报出来)。
           **链路吃得下的不抢**: `两份以上` 这种裸计数在包含档有现成读法 (`文件夹里有两份以上的`),
           先把这一截交给档试一次, 成立就让路 —— 与排序那段"排序档吃得下的不给组行抢"同一条口径 */
        {
            std::wstring o2, n2, lm, mm, spec;
            /* 这一截自己可能是"有/存在/出现 + N份"那一形 (`重复的文件,有三份的`) ——
               先剥掉那层"存在"的外壳再问阈值表, 不然整句判读不懂 */
            std::wstring seg = XjsNlTrim(XjsNlStripTailPleasure(XjsNlTrim(s)));
            static const wchar_t* const PFX[] = { L"有过", L"出现过", L"存在", L"出现", L"重复", L"有", NULL };
            for (const wchar_t* const* p = PFX; *p; p++) {
                const size_t n = wcslen(*p);
                if (seg.size() > n && _wcsnicmp(seg.c_str(), *p, n) == 0) { seg = XjsNlTrim(seg.substr(n)); break; }
            }
            if (!seg.empty() && seg.back() == L'的') seg.pop_back();
            if (XjsAiGroupThrOf(seg, &o2, &n2)) spec = XjsAiGroupThrWord(o2, n2);
            else if (XjsAiGroupLimitOf(seg, &lm)) spec = L"前" + lm + L"组";
            else if (XjsAiGroupMinMaxOf(seg, &mm)) spec = mm;
            if (!spec.empty()) {
                /* 句里已经有 `@分组:` = 这一截说的就是那颗组行的参数（`按文件夹分组,10份以内`）；
                   先当场挂上去，不再让 `10份以内` 单独走成 `重复` 这一维。 */
                if (XjsAiApplyGroupTune(out, spec)) continue;
                /* 这一截自己就能成条件 (`至少3份` 单说 = 路径 C 那一颗 `@分组:`) → 交回链路,
                   同维的两颗后面会并成一颗; 只有它**谁也不是**的时候才由这里挂上去 (`前10` 那一类) */
                std::vector<XjsNlAiCond> probe2;
                if (!XjsAiParseClauseGate(s, &probe2, cx)) {
                    if (!XjsAiApplyGroupTune(out, spec)) {
                        if (!grpParam.empty() && grpParam != spec) {
                            if (err) *err = grpParamTxt.empty() ? s : (grpParamTxt + L"," + s);
                            XjsAiMoveTailLast(out);
                            return false;
                        }
                        grpParam = spec; grpParamTxt = s;
                    }
                    continue;
                }
            }
        }
        /* 并列清单 (`文件名包含[你好|您好]` / `[图片|视频]的文件夹`): 展开成各候选走档再并一颗。
           展开不了 (候选自己不通 / 档不一样 / 那一档没有并集写法) 就往下走老路 —— 原句带着方括号
           报错，红字仍然精确，不会因为认了清单反而把"读不懂"糊掉 */
        {
            std::vector<XjsNlAiCond> bl;
            if (XjsAiTryBracketList(s, &bl, cx)) {
                for (const auto& c : bl) XjsAiPush(out, c);
                continue;
            }
        }
        /* `不用排序` / `不分先后` / `不排序`: 明确说"不要排序"。链上没有"取消排序"这一形，但默认顺序
           本来就不排 —— 这一句当**无操作子句**接走 (不产条件、不报错)。与"没读懂"相比更贴用户意思，
           也不会因为一句"不分先后"把整句判死 (2026-10-23 语料) */
        if (XjsAiSortCancelClause(s)) { noop = true; continue; }
        /* 整句就是一句客套/祈使/疑问 (`帮我查重，谢谢` / `…，列出来`): 它不携带任何条件。
           以前判"读不懂"会把整条分组一起拖红 (2026-11-03 语料: `帮我查重，谢谢` 那一族全红)。
           **只在链上已经有条件时**才当无操作吞掉 —— 整句光剩一句客套 (`打开的` / `谢谢`) 仍然红字,
           不摆一条"用户没说任何条件"的全库搜索 */
        if (XjsAiClauseAllShell(s)) { shellNoop = true; continue; }
        /* 整句恰好是用户教的触发词: 早认领 (见函数注 —— `录像软件` 不提前认会被
           "录像+软件"分组短语抢成搜视频文件)。命中的是纯词典句, 无段限定可挂 */
        if (XjsAiDictEarlyClaim(s, cx.dict, out)) continue;
        /* 词典教的触发词挂了教外的尾巴 (`简历模板`: 模板 不在类名尾表, 触发词收不了尾):
           字面量读法 = 替用户猜一个相近分类, 违反"读不懂就说读不懂" —— 红字。
           只锁"整句剥壳后就是 触发词+短尾"这一形, 带时间/其他条件的照旧各档自己管 */
        if (cx.dict && XjsAiDictHeadPoison(s, cx.dict)) {
            if (err) *err = s;
            XjsAiMoveTailLast(out);
            return false;
        }
        const int prevDangle = dangle;
        const std::wstring prevDangTxt = dangTxt;   /* 进这颗子句时的段限定状态 (词典认领后要还原) */
        const size_t mark = out->size();
        if (!XjsAiParseClauseEx(s, out, cx, &dangle, &dangTxt)) {
            /* 整句读不懂 → 先按空格再切一次 (2026-10-21 实锤: `昨天下载的视频 文件名没有中文` 是用户的习惯写法)。
               拆成了就当这一句成立; 拆不成退回原样那一路推进的半截条件 —— 实时输入时"半句话"也要看到
               已经成立的胶囊, 认不出的那段单独报错 */
            std::vector<XjsNlAiCond> part(out->begin() + mark, out->end());
            out->resize(mark);
            /* 空格拆段不成, 再按**顿号**试一次 (`大于100M的、评分4以上的视频`): 顿号在
               扩展名/包含值里是"任一"（那些句子整句就读得通, 到不了这里），但"条件、条件"
               复合句里它是子句分隔 —— 与逗号同义。有一段不成 = 退回原样那一路 (2026-11-03 审计)。
               句里有**否定字样不试顿号**: `文件名不能包含中文、不包含数字` 的顿号两段极性混在
               一层取反里, 拆开就把"哪几条该反"的保守红字 (XjsAiHasLogicWord 口径) 静默翻案。
               **空格拆段与词典兜底不受这个守卫影响** —— `昨天下载的视频 文件名没有中文` 与
               `不要录屏工具` 都是否定句, 走的正是这两条路 */
            const bool hasNeg = s.find(L'不') != std::wstring::npos ||
                                s.find(L"没有") != std::wstring::npos ||
                                s.find(L'别') != std::wstring::npos ||
                                s.find(L"无需") != std::wstring::npos;
            const bool spaceOk = XjsAiSpaceSplit(s, out, &dangle, &dangTxt, cx);
            const bool enumOk = !spaceOk && !hasNeg &&
                                XjsAiSpaceSplit(s, out, &dangle, &dangTxt, cx, L"、");
            /* 归一重拆 (2026-11-06 用户实锤 `找出去年修改过但今年没打开过的项目文档`):
               原样/空格/顿号都救不回时最后试一把 —— `但→并且` + 时间否定 `没X过→以前X`,
               归一后按子句分隔重切, 逐段全部成立才收 (函数头有完整口径与边界)。
               成立 = 这一子句按归一形状算读通, 段限定不跨这段挂 (dangle 还原进子句前) */
            bool normOk = false;
            if (!spaceOk && !enumOk) {
                normOk = XjsAiTryNormResplit(s, out, cx, mark);
                if (!normOk) out->resize(mark);          /* 归一路可能推进半截, 收回再走词典/报错 */
            }
            if (normOk) {
                dangle = prevDangle;
                dangTxt = prevDangTxt;
            } else if (!spaceOk && !enumOk) {
                out->insert(out->end(), part.begin(), part.end());
                /* 触发词典认领 (消费点②): 连空格拆段都救不回来的子句, 段里出现用户教的触发词
                   = 整段由词典条件代表 (半截条件照旧保留)。认领后段限定状态回到进这颗之前
                   (空格拆段失败可能已把 dangle 改写, 留着会让后面的限定挂错对象);
                   认领不了 = 原样报错, 红字仍然精确到那一段。认领成功往下走, 与正常子句
                   共用后面的词典替换 / 冲突闸 / 上限闸 */
                if (XjsAiTryDictClause(s, out, cx.dict, cx)) {
                    dangle = prevDangle;
                    dangTxt = prevDangTxt;
                } else if (XjsAiTryBareTradeNoun(s, out)) {
                    /* 单裸名词兜底 (`找合同` / `病历` / `图纸`): 白名单品类词落 NAME 字面量
                       (表与判据见 XJS_AI_TRADE_NOUNS 那段)。词典认领优先级更高 —— 用户教过
                       的词先走词典正则, 这里只接词典没教的。段限定状态还原进子句前 */
                    dangle = prevDangle;
                    dangTxt = prevDangTxt;
                } else {
                    if (err || errKind) {
                        const std::wstring why = XjsAiExplainFailure(s, errKind, cx);   /* 精确到不支持的那几个字 */
                        if (err) *err = why;
                    }
                    /* 入口闸拦下的句子不保留补救梯子拼出的假条件 (整句红 + 零条件,
                       与 ChkSplit wantTail 那一支的口径一致) */
                    if (XjsAiClauseEntryRed(s)) out->resize(mark);
                    XjsAiMoveTailLast(out);
                    return false;
                }
            }
        }
        /* 逻辑上不可能的条件 (2026-11-04 用户口径: 要明确告知, 但仍照常运行) ——
           ① 时间区间写反 (`昨天到前天` / `3月1日到2月1日`): 时间档按"反序 = 读不懂"回空
              (见 xjs_time.cpp 头注: 折成外包络会静默圈进用户没写的日子), 但拆句器**不许**把它
              降级成 `名字含"昨天到" + 修改时间:前天` 这种垃圾 —— 两段各自都是时间、整句却读不懂
              = 反序, 报整句。
           ② 同一子句给出两个互斥的尺寸界 (`大于1G小于100M`): 两条 AND 起来恒空, 用户看到的
              空结果会以为是索引没建好。只认**单侧**条件 (带上下界的一颗由 size 档自己管)。
           命中 = 这一子句作废并报那一截; 其余子句照旧执行 (用户口径: 仍然要运行)。 */
        {
            bool bad = false;
            for (size_t i = 1; i + 1 < s.size() && !bad; i++) {
                if (s[i] != L'到' && s[i] != L'至') continue;
                if (!XjsNlTimeSql("ModTime", s).empty()) break;      /* 正序区间时间档自己认了 */
                const std::wstring l = XjsNlTrim(s.substr(0, i)), r = XjsNlTrim(s.substr(i + 1));
                if (l.empty() || r.empty()) continue;
                if (!XjsNlTimeSql("ModTime", l).empty() && !XjsNlTimeSql("ModTime", r).empty()) bad = true;
            }
            if (!bad) {
                bool hasLo = false, hasHi = false, loS = false, hiS = false;
                long long lo = 0, hi = 0;
                for (size_t i = mark; i < out->size() && !bad; i++) {
                    if ((*out)[i].dim != XQD_SIZE) continue;
                    size_t used = 0;
                    const char* op = XjsNlOpAt((*out)[i].value, 0, &used);
                    if (!op) continue;
                    long long v = 0;
                    if (!XjsNlSizeBytesLit(XjsNlTrim((*out)[i].value.substr(used)), &v)) continue;
                    const char* c = op;
                    if (c[0] == '>' && (!c[1] || c[1] == '=')) {
                        /* 同侧取紧: 值优先, 同值严格优先 (严格性不能并掉 —— 见下方空区间判定) */
                        const bool st = !c[1];
                        if (!hasLo || v > lo || (v == lo && st)) { lo = v; loS = st; hasLo = true; }
                    } else if (c[0] == '<' && (!c[1] || c[1] == '=')) {
                        const bool st = !c[1];
                        if (!hasHi || v < hi || (v == hi && st)) { hi = v; hiS = st; hasHi = true; }
                    }
                }
                /* 空区间 = lo>hi, 或等值但至少一端严格 (`大于等于1G小于1G` = >=1G AND <1G 恒空,
                   2026-11-05 补判 —— 正是本闸注释声明要拦的互斥场景, 此前只比数值漏掉等值反向;
                   双闭等值 `大于等于1G小于等于1G` = 单点区间, 合法不拦) */
                if (hasLo && hasHi && (lo > hi || (lo == hi && (loS || hiS)))) bad = true;
            }
            /* ③ 同一子句给出两颗**正选**扩展名 (`文档里的图片` = Ext∈文档集 ∧ Ext∈图片集):
               两个集不相交, AND 起来永远搜不到 —— 与上面尺寸上下界互斥同一条口径 (明确告知,
               不出恒空链)。判据复用各档内部已在用的 XjsAiExtImpossiblePair (排除式与纯类型词
               不参与, 单颗"视频或文档"那种并集本来就是一颗 ✓) */
            if (!bad) {
                for (size_t i = mark; i < out->size() && !bad; i++) {
                    if ((*out)[i].dim != XQD_EXT) continue;
                    for (size_t j = i + 1; j < out->size() && !bad; j++) {
                        if ((*out)[j].dim != XQD_EXT) continue;
                        if (XjsAiExtImpossiblePair((*out)[i].value, (*out)[j].value)) bad = true;
                    }
                }
            }
            if (bad) {
                out->resize(mark);
                if (err) *err = s;
                XjsAiMoveTailLast(out);
                return false;
            }
        }
        /* 成品终审 (见 XjsAiClauseEntryRed 函数头): 入口闸拒掉的形状, 补救梯子会把子句切成
           小段再各自捞回来 —— 终审按子句原文把同一批闸再过一遍, 捞回来的也算红。
           本段已产出分组条件 = 分组档认领的既有合法读法, 元数据闸不参与 (见 skipMetaDim) */
        bool grpClaimed = false;
        for (size_t i = mark; i < out->size() && !grpClaimed; i++)
            if ((*out)[i].dim == XQD_GROUP) grpClaimed = true;
        /* 路径长度条件（`路径长度大于100的`）已经由专用档编成 PATH 正则；元数据闸里的裸
           `长度` 会把它再判成“无此列”。本段已有 PATH 目标的正则条件 = 这条读法成立，
           只让元数据闸让位，属性/裸动词等其余入口闸照旧。 */
        bool pathClaimed = false;
        for (size_t i = mark; i < out->size() && !pathClaimed; i++)
            if ((*out)[i].dim == XQD_NAME && (*out)[i].pin == XMODE_REGEX &&
                (*out)[i].target == XJT_PATH) pathClaimed = true;
        if (XjsAiClauseEntryRed(s, grpClaimed || pathClaimed) || XjsAiTypeQueryUnknown(s, cx.types)) {
            if (err || errKind) {
                const std::wstring why = XjsAiExplainFailure(s, errKind, cx);
                if (err) *err = why;
            }
            out->resize(mark);
            XjsAiMoveTailLast(out);
            return false;
        }
        /* 静默丢词兜底 (2026-11-04 复查): 本段只产出一颗扩展名条件、值却明显短于原句
           (`微信收到的文件` → `文件`) = 前半截被某一档当修饰剥掉了。这正是"用户教过的词永远
           轮不到认领"的入口 (认领只在整句读不懂时跑, 而这里"成功"了)。让触发词典按整句 /
           定语壳再认一次: 认到就以词典为准 (教的词优先, 与 ② 的极性口径同源), 认不到保持原样,
           既有读法不翻案。判据收紧到"单颗 EXT + 值短一截", 其余形状一律不碰。 */
        if (cx.dict && out->size() == mark + 1 && (*out)[mark].dim == XQD_EXT &&
            (*out)[mark].value.size() + 1 < s.size()) {
            std::vector<XjsNlAiCond> dk;
            if (XjsAiTryDictClause(s, &dk, cx.dict, cx) && !dk.empty()) {
                out->resize(mark);
                for (const auto& e : dk) XjsAiPush(out, e);
            }
        }
        /* 触发词典替换 (消费点①): 本段产出的条件里, 值恰好等于触发词的名词字面量
           (`上周写的简历` 的 NAME[简历]) 原地换成词典那条正则, 同义词/整批 exe 名一次到位 */
        XjsAiDictApply(out, mark, cx.dict);
        /* 词典认领兜底 (2026-11-11): 子句能被**教过的触发词**收尾认领、链路却没把词典那颗
           认下 (`昨天微信收到的简历` 只出 NAME[微信收到], 简历 整个静默丢失) ——
           让词典按整句再认一次 (认领门槛都在词典那层: 以触发词收尾 / 句腰动词不认 /
           类名尾等价, 时间前缀由词典认领的前缀处置剥)。
           必须排在消费点① (DictApply) **之后**: 覆盖判定按"链路已含词典那颗正则"等值比,
           提前到这里字面量还没换成正则, 判不出。字面量真含触发词尾字的 (`文件名包含简历`
           / `文件名包含下载目录` 那些读法) 不重认 —— 用户在搜那几个字。
           词典认不下 (回假) 时保持链路读法, 不翻案 */
        if (cx.dict && out->size() > mark) {
            const XjsNlAiDictItem* dit = NULL;
            if (XjsAiDictClaimIn(s, cx.dict, &dit)) {
                bool covered = false;
                XjsNlAiCond dc;
                if (XjsAiDictCondOf(*dit, &dc)) {
                    for (size_t i = mark; i < out->size() && !covered; i++) {
                        const auto& c = (*out)[i];
                        if (c.dim == dc.dim && c.pin == dc.pin && c.target == dc.target &&
                            c.value == dc.value)
                            covered = true;             /* 链路已含词典那颗 */
                        else if ((c.dim == XQD_NAME || c.dim == XQD_CONTENT) &&
                                 c.value.find(s.back()) != std::wstring::npos)
                            covered = true;             /* 触发词尾字在某个字面量里 */
                    }
                }
                if (!covered) {
                    std::vector<XjsNlAiCond> dk;
                    if (XjsAiTryDictClause(s, &dk, cx.dict, cx) && !dk.empty()) {
                        out->resize(mark);
                        for (const auto& e : dk) XjsAiPush(out, e);
                    }
                }
            }
        }
        /* 两份"比哪一段"的限定指向不同的段 (`文件名只能有数字,不考虑扩展名,只看扩展名`):
           后写的会覆盖前面那个 int, 用户写两遍就是说了两件互相冲突的事 —— 与其按最后一句静默
           生效 (换个语序结果就变), 不如把两段原文都报出来 (文档第 7 节"冲突 = 红字") */
        if (prevDangle >= 0 && dangle >= 0 && dangle != prevDangle) {
            if (err) *err = dangTxt.empty() ? s : (dangTxt + L"," + s);
            XjsAiMoveTailLast(out);
            return false;
        }
        if (out->size() > XJS_AI_MAX_COND) {
            if (err) *err = text;
            out->clear();
            return false;
        }
    }
    /* 挂在句子上的段限定 (`不考虑扩展名,文件名只能有数字` 那种被逗号切开的写法): 到这里所有子句都
       解析完了, 统一补给整句里那些模式条件 —— 限定词在前在后同一个落点。挂不上 = 这句话里没有
       名称类条件可换比对象, 把那个限定片段报出来 (别静默丢掉用户写的字) */
    if (dangle >= 0 && !XjsAiApplySeg(out, 0, dangle)) {
        if (err) *err = dangTxt;
        XjsAiMoveTailLast(out);
        return false;
    }
    /* 挂在句子上的"按数量排序": 补给句里那颗统计列 (写在前面的那句到这里才生得出来)。
       句里没有统计颗 / 点名的列不是任何一颗的第一个主体 = 没有这一列可排, 把那一截报出来
       (`按最多的排序` 单独一句本来就不成搜索, 不猜用户想排什么) */
    if (statSort != -2 && !XjsAiApplyStatSort(out, statSort, statSortSubj, statSortKind)) {
        /* 挂不上统计颗、但句里有 `@分组:` 那颗 = 这句说的是**组行**怎么排 (`重复文件,按总大小排序` /
           `按扩展名分组,按最多的排序`)。只认没点名主体的那两种数法: 点了"视频数量"那种是统计列的话,
           不冒充。dir: 0 = 多→少 (降), 1 = 少→多 (升) */
        int gtarget = -1;
        if (statSortSubj.empty())
            gtarget = (statSortKind == XJS_NLSTAT_SUMSIZE) ? XJGS_SUM : XJGS_COUNT;
        if (gtarget < 0 || !XjsAiApplyGroupSort(out, gtarget, statSort == 1)) {
            if (err) *err = statSortTxt;
            XjsAiMoveTailLast(out);
            return false;
        }
    }
    /* 组行的排序说法写在句子前面 (`按平均大小排序,按文件夹分组`) = 现在才挂得上了; 整句根本没有
       `@分组:` 那一颗就把它报出来 —— 组行以外的东西没有"平均大小"可排, 红字比冒充一个排序条件诚实 */
    if (grpSort >= 0 && !XjsAiApplyGroupSort(out, grpSort, grpSortAsc)) {
        if (err) *err = grpSortTxt;
        XjsAiMoveTailLast(out);
        return false;
    }
    /* 时间单位说法写在分组之外 (`按年份,分组` / `分组,按年份`) 到这里才挂得上;
       整句根本没有日期分组 (`视频,按年份`) 就把它报出来 —— 单位没有可挂的维度, 红字比吃掉诚实 */
    if (!grpUnit.empty() && !XjsAiApplyGroupUnit(out, grpUnit)) {
        if (err) *err = grpUnitTxt;
        XjsAiMoveTailLast(out);
        return false;
    }
    /* 组行的文件夹聚合条件 (`总大小>1G` / `平均大小>10M`) 到这里才挂得上；
       整句没有 `@分组:` 就报出来，不把条件静默丢掉。 */
    /* 阈值/取几组那一段同理: 写在分组那颗之前 (`前10,哪些目录最占地方`) 到这里才挂得上;
       整句根本没有 `@分组:` 就把它报出来 —— 文件级的搜索没有"几组"可取, 红字比静默丢掉诚实 */
    if (!grpParam.empty() && !XjsAiApplyGroupTune(out, grpParam)) {
        if (err) *err = grpParamTxt;
        XjsAiMoveTailLast(out);
        return false;
    }
    /* 文件夹聚合条件要排在 `前N组` 之后（`XjsNlGroupSql` 的段序允许 limit 再 HAVING），
       否则 `父文件夹,总大小>1G,前1000组` 会因段序被判读不懂。 */
    if (!grpHaving.empty() && !XjsAiApplyGroupHaving(out, grpHaving)) {
        if (err) *err = grpHavingTxt;
        XjsAiMoveTailLast(out);
        return false;
    }
    /* 链上同时有 `@分组:` 与 `@排序:` = 那句排序说的是**组行怎么排**, 不是文件怎么排 (组行没有"那一列",
       只有组键 / 份数 / 合计)。把它折成分组说法里的排序段 (`父文件夹,按总大小`), 那颗 `@排序:` 摘掉 ——
       留在链上它只会把聚合那一段的 ORDER BY 顶掉, 用户要的"按总大小"反而丢了。
       折不动的 (评分/属性/别名/创建·访问时间 —— 聚合算不出这一维) 原样留着, 不悄悄改义 */
    {
        bool hasGroup = false;
        for (const auto& c : *out) if (c.dim == XQD_GROUP) { hasGroup = true; break; }
        if (hasGroup) {
            for (size_t i = out->size(); i-- > 0;) {
                if ((*out)[i].dim != XQD_SORT) continue;
                const std::wstring& v = (*out)[i].value;
                /* `别名` 不是组键 (上面那条注释把"折不动的"点名列在里面): 旧判据只看 `名` 字,
                   `重复文件,按别名排序` 会被折成"按组键(MD5)排"并摘掉那颗 —— 静默改义
                   (2026-11-05 审计) */
                if (v.find(L"别名") != std::wstring::npos) continue;
                const bool asc = v.find(L"升") != std::wstring::npos;
                int target = -1;
                if (v.find(L"大小") != std::wstring::npos || v.find(L"体积") != std::wstring::npos) target = XJGS_SUM;
                else if (v.find(L"时间") != std::wstring::npos || v.find(L"日期") != std::wstring::npos) {
                    /* 创建/访问时间是可选索引字段, 而且聚合里只有 ModTime 一列现成算得出 MAX;
                       用户点名了别的列就不折 (换成 ModTime = 答错了问题, 见分组档字段闸门同一条口径) */
                    if (v.find(L"创建") == std::wstring::npos && v.find(L"访问") == std::wstring::npos)
                        target = XJGS_MTIME;
                } else if (v.find(L"名") != std::wstring::npos || v.find(L"类型") != std::wstring::npos ||
                           v.find(L"扩展名") != std::wstring::npos || v.find(L"分类") != std::wstring::npos) {
                    target = XJGS_KEY;
                }
                if (target < 0) continue;
                std::wstring spec = L"," + XjsAiGroupW(XjsGroupSortWordOf(target));
                if (asc != XjsGroupSortAsc(target)) spec += asc ? L"升序" : L"降序";   /* 与默认朝向不同才写出来 */
                for (auto& c : *out) {
                    if (c.dim != XQD_GROUP) continue;
                    c.value += spec;
                    break;
                }
                out->erase(out->begin() + i);
            }
        }
    }
    /* 同一个维度被逗号切成两颗 `@分组:` (`重复的文件,至少3份`: 前一颗给维、后一颗给参数,
       后一颗自己走路径 C 也长出一颗 `重复,至少3份`) → 并成一颗: 参数段逐条挂到前面那颗。
       挂不上 (同一种参数两边说得不一样) = 两颗都留着, 交给下面那一闸把两个维度都报出来 */
    {
        auto headOf = [](const std::wstring& v) {
            const size_t cm = v.find(L',');
            return XjsNlTrim(cm == std::wstring::npos ? v : v.substr(0, cm));
        };
        for (size_t i = 0; i < out->size(); i++) {
            if ((*out)[i].dim != XQD_GROUP) continue;
            for (size_t j = out->size(); j-- > i + 1;) {
                if ((*out)[j].dim != XQD_GROUP) continue;
                if (headOf((*out)[i].value) != headOf((*out)[j].value)) continue;
                const std::wstring v = (*out)[j].value;
                std::vector<std::wstring> segs;
                size_t pos = 0;
                bool first = true;
                while (pos <= v.size()) {
                    const size_t cm = v.find(L',', pos);
                    const std::wstring seg = XjsNlTrim(cm == std::wstring::npos ? v.substr(pos)
                                                                                : v.substr(pos, cm - pos));
                    pos = (cm == std::wstring::npos) ? v.size() + 1 : cm + 1;
                    if (first) first = false;
                    else if (!seg.empty()) segs.push_back(seg);
                    if (cm == std::wstring::npos) break;
                }
                bool merged = true;
                for (const auto& seg : segs)
                    if (!XjsAiApplyGroupTune(out, seg)) { merged = false; break; }
                if (!merged) continue;
                out->erase(out->begin() + j);
            }
        }
    }
    /* 一句里点名了**两个分组维度** (`D盘的重复文件,按月份分组`): 链上两段 GROUP BY 叠起来 =
       第二段在第一段的"组结果"上再分组, 数出来的东西谁也不是。引擎没有"名字+大小+月份"这种
       多键分组的说法出口, 与其静默按最后一句算, 不如把两个维度都报出来让用户挑一个
       (与上面"两个段限定指向不同段 = 红字"同一条口径) */
    {
        std::wstring g1, g2;
        for (const auto& c : *out) {
            if (c.dim != XQD_GROUP) continue;
            if (g1.empty()) g1 = c.value;
            else if (g2.empty()) g2 = c.value;
        }
        if (!g2.empty()) {
            if (err) *err = g1 + L"," + g2;
            XjsAiMoveTailLast(out);
            return false;
        }
    }
    if (out->empty()) {
        const bool ok = noop && !shellNoop;   /* 只有"不排序"这类 = 成立但没条件;
                                               * 光剩一句客套 (`打开的` / `谢谢`) 仍然红字, 不摆一条全库搜索 */
        /* 红字必须**指出是哪几个字** (2026-11-04 十万句排名: 828 行 err 是空串 —— `找清单`
           `清单挑出来` 这类"整句没有一个条件遮挡的裸名词"走到这里返回假，err 从没被赋值，
           界面只剩"这句没读懂"）。
           **直接报整句，不走 XjsAiExplainFailure**：进到这里说明整句一颗条件都没出，逐前缀
           ×15 路探测注定全试不通 = 白跑；A/B 实测那一次探测把 `((((文档)))里头的合同…)里头的照片`
           这类嵌套句顶过 3s 预算 (新增超时 2 条 = 回归，铁律 12)。报整句与 ⑭/统计/钟点
           那几处"说不清就报整句"同口径。 */
        if (!ok && err && err->empty()) *err = XjsNlTrim(text);
        return ok;
    }
    /* 时间窗整个落在**未来**的条件 (`明天修改的` / `3点到5点`): 拆句照常认领 (XjsAiTryTime
       对 pending 窗口也回真, 见它的 pending 注), 到这里统一翻成"还没到"的红字 —— 与深度 0
       那道整句 pending 闸同一个出口, 不许静默生成恒空条件 (2026-11-04 用户口径)。
       便宜闸走 XjsNlTimeSql 的 memo (成了 = 不是 pending, 不必重放非 memo 的 pending 解析) */
    for (const auto& c : *out) {
        if (c.dim != XQD_CTIME && c.dim != XQD_MTIME && c.dim != XQD_ATIME) continue;
        if (c.value.empty()) continue;
        const char* col = c.dim == XQD_CTIME ? "CreateTime"
                                             : (c.dim == XQD_MTIME ? "ModTime" : "AccessTime");
        if (!XjsNlTimeSql(col, c.value).empty()) continue;      /* 窗口已过 = 正常条件 */
        if (!XjsNlTimePending(col, c.value)) continue;          /* 空但不是 pending = 读不懂 */
        if (errKind) *errKind = XJS_AIERR_TIME_PENDING;
        if (err) *err = XjsNlTrim(text);
        out->clear();
        return false;
    }
    XjsAiMoveTailLast(out);
    return true;
}


