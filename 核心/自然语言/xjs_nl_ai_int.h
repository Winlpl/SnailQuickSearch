/* xjs_nl_ai_int.h — @一句话拆句器 (xjs_nl_ai*.cpp 拆分文件族) 的内部契约, 不对外。
 * 2026-11-13 自 xjs_nl_ai.cpp 拆分: 拆句链上下文 (XjsAiCtx)、共用小函数与跨文件边界的
 * 声明收口在这里; 各域认领在 xjs_nl_ai_<域>.cpp。对外契约见 xjs_nl.h —— 对外函数
 * 一律以那里的声明为准, 本头不重复对外口径。模块独立口径与 xjs_nl.h 头注 L16-21 相同:
 * 不 include 主程序任何头, 只吃 xjs_nl.h 与标准头。 */
#pragma once
#include "xjs_nl.h"
#include "xjs_nl_ai_regex.h"
#include <algorithm>
#include <chrono>      /* 探测缓存的 TTL 时钟 (本文件不引 windows.h, 所以不用 XjsTickMs) */
#include <cwchar>
#include <cwctype>
#include <map>         /* 缓存表 (模块独立: 不经主程序的头间接获得) */
#include <string>
#include <vector>

/* ==================== 拆句链上下文与共用小函数 (原 xjs_nl_ai.cpp 头部) ==================== */
/* 去重入列 (定义在尾段扩展名之后): 空文件夹/尾段各档都要在定义之前用 */
void XjsAiPush(std::vector<XjsNlAiCond>* out, const XjsNlAiCond& c);
/* 触发词典消费点② (定义在文件末尾对外入口之前): 空格拆段的"每段失败"处也要用。
   cx 只为"前缀处置"那一步的链路重走/递归带走 types (真认领只在入口层与空格拆段两处,
   都是原层; XjsAiTryPathHead 的探针传 cx.Next() 抬一层, 前缀处置的解析不必替它跑 ——
   它只要真假) */
struct XjsAiCtx;                                          /* 定义在下面 (拆句链上下文) */
bool XjsAiTryDictClause(const std::wstring& s, std::vector<XjsNlAiCond>* out,
                        const std::vector<XjsNlAiDictItem>* dict, const XjsAiCtx& cx);
bool XjsAiDictWordEq(const std::wstring& cand, const std::wstring& trig,
                     const std::vector<std::wstring>* extra);   /* ⑫ 尾段词典让位用 (定义在后) */
bool XjsAiDictCondOf(const XjsNlAiDictItem& it, XjsNlAiCond* c);
/* 拆句链的上下文 —— **沿整条递归链整份带着走**: 递归深度 + 宿主递进来的分类词典。
   为什么要有这个结构 (2026-10-23): 分类词典原来只挂在入口子句那一层, 而 `C盘` / `回收站里`
   这种前缀是链路内部 (路径档 / 系统文件夹档) 剥掉之后再递归 `XjsAiParseClause` 的 ——
   词典传不进去, 于是 `C盘分类是文档` / `回收站里的文档分类文件` 全红字。
   加一个"按宿主状态才认"的档, 就往这里挂, 不再另开一条隐式全局通道 */
struct XjsAiCtx {
    int depth = 0;
    const std::vector<std::wstring>* types = nullptr;
    const std::vector<XjsNlAiDictItem>* dict = nullptr;   /* 触发词典 (宿主装载; 只在入口失败认领与字面量替换两处消费) */
    /* 两份词典的**内容指纹**, 在整棵递归树入口算一次带走 (0 = 这棵树没声明自己用哪套词典)。
       为什么不用词典指针当身份: 宿主每次现取分类表 (栈上新建 vector), 地址每键都一样 ——
       拿地址当"内容相同"的凭据, 既让缓存每键都失效 (地址变了), 又能在地址被复用时把旧词典的结果
       判给新词典 (改了分类名却不改的静默错档)。见 XjsAiParseClause 的 memo。 */
    size_t vocabFp = 0;
    /* 可选时间字段开没开 (宿主注入, NULL = 都开着): 只有"没点名维度的分组请求"要它 ——
       默认按修改时间分, 那一列没开就默认换父目录 (2026-11-03 用户口径"如果没有时间字段,就按父目录分组")。
       放在表尾是为了不动上面那几处按位置聚合初始化 (加在中间会把 vocabFp 灌进指针) */
    const XjsNlAiFields* fields = nullptr;
    XjsAiCtx Next() const {                                  /* 下一层递归: 深度 +1, 其余整份带走 */
        XjsAiCtx c;
        c.depth = depth + 1;
        c.types = types;
        c.dict = dict;
        c.vocabFp = vocabFp;
        c.fields = fields;
        return c;
    }
};
/* 词典内容指纹 (FNV-1a over 两份注入表的字面量)。一次顶层调用算一遍, 不在每个切点重算。
   返回值恒不为 0: 0 留给"默认构造的探针 ctx"(它不代表任何一套真词典), 免得与真指纹撞成同一个值 */
inline size_t XjsAiVocabFp(const std::vector<std::wstring>* types,
                           const std::vector<XjsNlAiDictItem>* dict) {
    size_t h = 1469598103934665603ull;
    auto mix = [&h](wchar_t c) { h ^= (size_t)c; h *= 1099511628211ull; };
    auto mixStr = [&mix](const std::wstring& s) {
        for (wchar_t c : s) mix(c);
        mix(L'\x1f');
    };
    mix(L'T');
    if (types) { mix((wchar_t)types->size()); for (const auto& t : *types) mixStr(t); }
    else mix(L'\x00');
    mix(L'D');
    if (dict) {
        mix((wchar_t)dict->size());
        for (const auto& d : *dict) {
            mixStr(d.name); mixStr(d.regex);
            mix((wchar_t)d.dim); mix((wchar_t)d.pin); mix((wchar_t)d.target);
            mix((wchar_t)d.triggers.size());
            for (const auto& w : d.triggers) mixStr(w);
            mix((wchar_t)d.classTails.size());
            for (const auto& w : d.classTails) mixStr(w);
        }
    } else mix(L'\x00');
    if (!h) h = 1;
    return h;
}
/* 字面量 → 正则片段: 把 PCRE 元字符逐个反斜杠转义。
   铁律①说"喂给引擎的右值一律由解析器自己拼", 而**名字/正文的字面量兜底**发的正是
   `@文件名[正则]:<那几个字>` 这种颗 (pin=XMODE_REGEX) —— 过去这里把用户原文当正则原样交出去,
   于是 `和C++有关的文件` 出成模式 `C++` (量化符, 引擎编译不过或换了意思)、`报告(终稿)` 出成一个捕获组、
   `1.5` 里的 `.` 成了通配。转义后: 不含元字符的写法**一字不变** (绝大多数句子的行为零变化),
   含元字符的才变 —— 变的恰好是原来就错的那一批。
   转义集与 XjsAiWildcardLiteralRe 同一条 (它转义 11 个, 这里再加裸 `?`)。
   **只用在"用户原文当字面量"的出口**: 规则表里已组合好的正则 (`^[0-9]+` / `\p{sc:Han}` / `(?:A|B)`)
   与本函数无干, 拿去二次转义会把特征打瘸。
   与下游两层嵌入的接缝: 包含档编 -3 脚本时 XjsLuaStr 把 `\` 写成 `\\` (Lua 串解回 `\`),
   多重搜索阶段的正则词不走 SQL 字符串字面量 —— 两处都只透传, 不会叠成双反斜杠 */
inline std::wstring XjsAiLitEsc(const std::wstring& s) {
    return XjsAiRegexGen::Escape(s);
}
/* 子句 → 条件 (递归入口, 定义在本文件末尾): 空文件夹的"前缀条件 + 空"要拿前截再走一遍链路 */
bool XjsAiParseClause(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
/* 正向闸 (取反/分组桥/名称拆分都住在它里): 路径切分档的残句交回这一层, 不是 ParseClause
   (声明提前给"路径存在性探测"一节用, 定义在后) */
bool XjsAiParseClauseGate(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
/* 品类名词短语三层判定 (定义在触发词典节之前): 时间尾档用它接 TIME+名词尾段 */
bool XjsAiTradeNounValue(const std::wstring& t, std::wstring* name);
bool XjsAiParseClausePositiveRt(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTypeExprOf(std::wstring body, const std::vector<std::wstring>* types, std::wstring* expr,
                     bool negAll);
/* 句首祈使/范围/量词归一 (定义在"归一化重试"一节): 外层目录各档的"头"也要过这一道 */
std::wstring XjsAiNormHead(const std::wstring& s);
std::wstring XjsAiNormTailImp(const std::wstring& s);
/* "剥完是一个能独立成立的条件头" (定义在归一化一节): 裸计数闸用它验计数主体,
   句首祈使剥词 (xjs_nl.cpp) 也共用这一个判据 → 已导出到 xjs_nl.h */
bool XjsNlAiHeadOk(const std::wstring& t);
/* 路径档 (定义在 ⑧ 一节): 统计档的 `<容器>的文件数` 与疑问尾层要认盘符/系统文件夹 */
bool XjsAiTryPath(const std::wstring& raw, XjsNlAiCond* out);
/* 切点守卫 (定义在尾段扩展名一节): 头部尺寸/尾段尺寸/裸计数尾三个切点共用 */
bool XjsAiDigitOperandBefore(const std::wstring& s, size_t i);
/* 取反档 (定义在条件取反一节): 尾置排除 (`少于1M的不要`) 改写成 `去掉…` 复用它 */
bool XjsAiTryNegate(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
/* 纯路径否定 (`除了A和B文件夹的PDF` / `除了D:\…的PDF`) 的提前入口：
   必须在 XjsAiNameExtSplit 之前跑，否则并列路径会被拆成 NAME+EXT，取反闸再也看不到整句 */
bool XjsAiTryNegPathClause(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
/* 取反支里的路径归一：别名（我的下载…）+ 系统文件夹并列（桌面和下载…）一次折完；
   取反支原先只跑 XjsAiNegPathAlias，三文件夹/顿号并列进不了路径档。 */
std::wstring XjsAiNormalizePathTextForNeg(const std::wstring& in);
/* `除了A和B[文件夹]的PDF` → `不在A和B[文件夹]里的PDF`；空串 = 不是纯路径否定。
   在 XjsAiParseClause 入口统一改写，让整条正向路径链按 `不在…` 原样处理，不再被
   NAME+EXT 拆分器抢走。 */
std::wstring XjsAiNegPathRewriteText(const std::wstring& raw);
/* 取反前缀判据 (定义在条件取反一节): 统计排序说法层用它挡"以排除动词打头的查询句" */
bool XjsAiStartsWithNegHead(const std::wstring& s);
/* 串首是不是连接词 (定义在尾段扩展名一节): 包含档的值也不许以连接词开头 */
bool XjsAiStartsJoin(const std::wstring& s);
/* 整串只是一个全量词 (定义在归一化一节): 尾段扩展名在定义之前就要用 */
bool XjsAiPureQuant(const std::wstring& s);
/* 扩展名档的 1=1 空条件判据 (同上) */
bool XjsAiExtNoop(const std::wstring& v, const std::string& sql);
/* 裸计数形状 (定义在大小档前): 尾段扩展名/裸计数尾段在定义之前就要用 */
bool XjsAiBareExactCount(const std::wstring& s);
/* 剥尾段修饰词 (定义在尾段扩展名之后): 尾段扩展名的"无操作前缀"判据在定义之前要用 */
bool XjsAiStripTailMod(std::wstring* s, XjsNlAiCond* sizeCond, bool* hasSize);

/* ==================== 时间动词表 (定义在 xjs_nl_ai_time.cpp; 归一化重拆也要用) ==================== */
struct XjsAiTimeVerb { const wchar_t* w; int dim; const char* col; };
/* 文件名规则合成表 (定义在 xjs_nl_ai_namerule.cpp; 词典/分组/宿主反查名都要读它) */
struct XjsAiRule { std::wstring key; std::wstring re; };
const std::vector<XjsAiRule>& XjsAiNameRules();
/* 动词 → 查哪一列。长词在前; 命中多个时取最长的那个 (`保存到本地` 先于 `保存`)。
   `下载` 归创建列 (文件落到本机那一刻 CreateTime 与 ModTime 同刻, 但用户眼里"下载的"就是
   新建的; XjsNlTimeSql 对访问列会按动词冲突拒绝)。没有动词 = 修改列 (链上最常见的语义) */
inline const XjsAiTimeVerb XJS_AI_TIME_VERBS[] = {
    { L"保存到本地", XQD_CTIME, "CreateTime" },
    /* `存了五年以上` / `放了三年` 的存/放 = 文件落进来 (创建列); 时长那一截由时间档的
       XjsTsAgoSpan 吃, 这里只管把列选对 (2026-10-23 语料) */
    { L"保存了", XQD_CTIME, "CreateTime" }, { L"存了", XQD_CTIME, "CreateTime" },
    { L"放了", XQD_CTIME, "CreateTime" }, { L"留了", XQD_CTIME, "CreateTime" },
    { L"拷贝进来", XQD_CTIME, "CreateTime" }, { L"拷进来", XQD_CTIME, "CreateTime" },
    { L"复制进来", XQD_CTIME, "CreateTime" },
    { L"移进来", XQD_CTIME, "CreateTime" }, { L"搬进来", XQD_CTIME, "CreateTime" },
    /* `弄进来` / `搬过来` 与 拷进来/搬进来 同族 (2026-10-23 真实语料: `昨天弄进来的文件` 红
       而 `上周拷进来的视频` 绿); `备份`/`压缩` 落的是动作产物 (副本/压缩包 = 新文件落地) */
    { L"弄进来", XQD_CTIME, "CreateTime" }, { L"搬过来", XQD_CTIME, "CreateTime" },
    { L"复制", XQD_CTIME, "CreateTime" }, { L"拷贝", XQD_CTIME, "CreateTime" },
    /* 2026-10-30 十万句语料 d02 动词池对账 (与 XJS_W_VERB 同批, 两表同步老规矩) */
    { L"转存", XQD_CTIME, "CreateTime" }, { L"打包", XQD_CTIME, "CreateTime" },
    { L"转换", XQD_CTIME, "CreateTime" }, { L"合并", XQD_CTIME, "CreateTime" },
    { L"拆分", XQD_CTIME, "CreateTime" }, { L"解压", XQD_CTIME, "CreateTime" },
    { L"安装", XQD_CTIME, "CreateTime" }, { L"接收", XQD_CTIME, "CreateTime" },
    { L"同步", XQD_CTIME, "CreateTime" }, { L"剪辑", XQD_CTIME, "CreateTime" },
    { L"翻译", XQD_CTIME, "CreateTime" },
    { L"加密", XQD_MTIME, "ModTime" }, { L"排版", XQD_MTIME, "ModTime" },
    { L"配音", XQD_MTIME, "ModTime" },
    { L"备份", XQD_CTIME, "CreateTime" }, { L"压缩", XQD_CTIME, "CreateTime" },
    /* 拍摄/录音/扫描/导出/导入/打印 = 文件在本机落地的那一类 (创建列)。
       与 xjs_time.cpp 的 XJS_W_VERB 必须同步 (那边验不过, 这里的列判定就走空)。
       安装/解压/同步 **两张表都已经收了** (2026-10-31 百万句语料定口径: 落地那一刻 = 创建列,
       推翻了 10-20 "未列动词一律不猜"时把这三词挡在外面的旧决定) —— 这两条注释曾长期写着"不在表里",
       照它维护会把已收的词反向删掉, 整族回空。仍未收的一侧: 上传/发送/拉 (离开本机)、
       移动/删除/清理/重命名/卸载/刻录 (三列都不动) = 故意红字 */
    { L"拍摄", XQD_CTIME, "CreateTime" }, { L"拍照", XQD_CTIME, "CreateTime" },
    /* 与 xjs_time.cpp 的 XJS_W_VERB 同步：截图/截屏/截 = 落地即创建（v2 普查 271 形状） */
    { L"截图", XQD_CTIME, "CreateTime" }, { L"截屏", XQD_CTIME, "CreateTime" },
    /* V好 与 xjs_time.cpp 的 XJS_W_VERB 同轮同步 (`昨天拍好的照片` 整族曾红) */
    { L"拍摄好", XQD_CTIME, "CreateTime" }, { L"拍好", XQD_CTIME, "CreateTime" },
    { L"录制好", XQD_CTIME, "CreateTime" }, { L"录像好", XQD_CTIME, "CreateTime" }, { L"录好", XQD_CTIME, "CreateTime" },
    { L"扫描好", XQD_CTIME, "CreateTime" }, { L"扫好", XQD_CTIME, "CreateTime" },
    { L"截图好", XQD_CTIME, "CreateTime" }, { L"截屏好", XQD_CTIME, "CreateTime" }, { L"截好", XQD_CTIME, "CreateTime" },
    /* `出去拍的照片` / `出去录的视频` 的方式状语动词 (2026-10-24 语料); 两侧表必须同步 */
    { L"出去拍摄", XQD_CTIME, "CreateTime" }, { L"出去拍照", XQD_CTIME, "CreateTime" },
    { L"出去录制", XQD_CTIME, "CreateTime" }, { L"出去录像", XQD_CTIME, "CreateTime" },
    { L"出去拍", XQD_CTIME, "CreateTime" }, { L"出去录", XQD_CTIME, "CreateTime" },
    { L"拍", XQD_CTIME, "CreateTime" },
    /* 裸 `截` 与 XJS_W_VERB 同步撤回：它在 `剪辑` 中间认出动词，把格式分组词读法打断
       （`视频剪辑文件` 由绿变红，2026-11-04 探针实锤）。只留 截图/截屏 两个复合形 */
    { L"录制", XQD_CTIME, "CreateTime" }, { L"录像", XQD_CTIME, "CreateTime" },
    { L"录", XQD_CTIME, "CreateTime" },
    { L"扫描", XQD_CTIME, "CreateTime" }, { L"导出", XQD_CTIME, "CreateTime" },
    { L"导入", XQD_CTIME, "CreateTime" }, { L"打印", XQD_CTIME, "CreateTime" },
    { L"下载", XQD_CTIME, "CreateTime" }, { L"新建", XQD_CTIME, "CreateTime" },
    { L"新增", XQD_CTIME, "CreateTime" },
    { L"创建", XQD_CTIME, "CreateTime" }, { L"建立", XQD_CTIME, "CreateTime" },
    { L"生成", XQD_CTIME, "CreateTime" },
    { L"修改", XQD_MTIME, "ModTime" }, { L"编辑", XQD_MTIME, "ModTime" },
    { L"改动", XQD_MTIME, "ModTime" }, { L"更改", XQD_MTIME, "ModTime" },
    { L"更新", XQD_MTIME, "ModTime" }, { L"保存", XQD_MTIME, "ModTime" },
    { L"处理", XQD_MTIME, "ModTime" }, { L"整理", XQD_MTIME, "ModTime" },
    { L"改过", XQD_MTIME, "ModTime" }, { L"动过", XQD_MTIME, "ModTime" },
    /* 第十七轮真实语料, 与 XJS_W_VERB 同轮同步: `归档` 曾被格式分组抢成"压缩包" (EXT 假条件);
       `上传/刻录/收藏` 两边都不收 (不落本机三列, 未列动词一律不猜) */
    { L"归档", XQD_MTIME, "ModTime" }, { L"搬运", XQD_CTIME, "CreateTime" },
    { L"录入", XQD_CTIME, "CreateTime" }, { L"批注", XQD_MTIME, "ModTime" },
    { L"签署", XQD_MTIME, "ModTime" }, { L"签", XQD_MTIME, "ModTime" }, { L"收到", XQD_CTIME, "CreateTime" },
    /* 口语捞取/整理动词 + 发来 (2026-10-31 百万句语料): 与 xjs_time.cpp 的 XJS_W_VERB
       同轮同步 —— 那边验语义, 这边定列, 缺一边整族红 */
    { L"捞", XQD_CTIME, "CreateTime" }, { L"拎", XQD_CTIME, "CreateTime" },
    { L"拽", XQD_CTIME, "CreateTime" }, { L"抠", XQD_CTIME, "CreateTime" },
    { L"拾掇", XQD_CTIME, "CreateTime" }, { L"归置", XQD_CTIME, "CreateTime" },
    { L"张罗", XQD_CTIME, "CreateTime" }, { L"拣", XQD_CTIME, "CreateTime" },
    { L"扒", XQD_CTIME, "CreateTime" }, { L"整", XQD_CTIME, "CreateTime" },
    { L"发来", XQD_CTIME, "CreateTime" }, { L"发来的", XQD_CTIME, "CreateTime" },
    { L"同步过来", XQD_CTIME, "CreateTime" }, { L"同步进来", XQD_CTIME, "CreateTime" },
    { L"恢复出来", XQD_CTIME, "CreateTime" }, { L"新导入", XQD_CTIME, "CreateTime" },
    /* 裸 `恢复` 与 V好 `下载好/打印好` (`上周恢复的备份` / `昨天下载好的电影` /
       `打印好了的合同`): 恢复出来的文件落地 = 创建列 (2026-10-24 语料; 第十七轮只收了
       `恢复出来` 复合形)。**裸 `同步` 两表都收了** (397 行与 xjs_time.cpp 同轮; 十七轮那句
       "上传还是落地说不清 → 两边都不收、`最近3天同步的` 有意红字"已被百万句语料的口径推翻,
       别再照它删词) */
    { L"恢复", XQD_CTIME, "CreateTime" },
    { L"下载好", XQD_CTIME, "CreateTime" }, { L"打印好", XQD_CTIME, "CreateTime" },
    { L"整理好", XQD_MTIME, "ModTime" }, { L"收拾好", XQD_MTIME, "ModTime" },
    /* 口语单字动词, 与 xjs_time.cpp 的 XJS_W_VERB 同步补 (2026-10-23 真实语料: `昨天改的/
       下的/存的/做的/建的/写的/弄的/搞的/拷的` 全红, 同义的长词全绿)。单字排在同族长词之后;
       `发`/`收` 有意不收 (发出去/收进来都不落本机三列) */
    { L"改", XQD_MTIME, "ModTime" }, { L"弄", XQD_MTIME, "ModTime" },
    { L"搞", XQD_MTIME, "ModTime" }, { L"写", XQD_MTIME, "ModTime" },
    { L"存", XQD_MTIME, "ModTime" },
    { L"下", XQD_CTIME, "CreateTime" }, { L"建", XQD_CTIME, "CreateTime" },
    { L"做", XQD_CTIME, "CreateTime" }, { L"拷", XQD_CTIME, "CreateTime" },
    { L"导", XQD_CTIME, "CreateTime" },
    /* 第十七轮单字 (`昨天开的发票` / `印的合同` / `编的文档` / `抄的笔记` / `画的图`),
       与 XJS_W_VERB 同轮同步; 单字闸 (`的|了|过`) 两边一致 */
    { L"开", XQD_CTIME, "CreateTime" }, { L"印", XQD_CTIME, "CreateTime" },
    { L"编", XQD_MTIME, "ModTime" }, { L"抄", XQD_CTIME, "CreateTime" },
    { L"画", XQD_CTIME, "CreateTime" },
    /* 裸 `扫` 与 `倒进来/导进来`, 与 XJS_W_VERB 同轮同步 (2026-10-25 语料) */
    { L"扫", XQD_CTIME, "CreateTime" },
    { L"倒进来", XQD_CTIME, "CreateTime" }, { L"导进来", XQD_CTIME, "CreateTime" },
    /* 单字+完成体 `好` (`下好/改好`): 整词收, 不把 `好` 加进单字闸 (`找一下好的电影` 会误伤);
       与 XJS_W_VERB 同轮同步 */
    { L"下好", XQD_CTIME, "CreateTime" }, { L"改好", XQD_MTIME, "ModTime" },
    { L"存好", XQD_MTIME, "ModTime" }, { L"弄好", XQD_MTIME, "ModTime" },
    { L"搞好", XQD_MTIME, "ModTime" }, { L"写好", XQD_MTIME, "ModTime" },
    { L"做好", XQD_CTIME, "CreateTime" }, { L"建好", XQD_CTIME, "CreateTime" },
    { L"拷好", XQD_CTIME, "CreateTime" }, { L"导好", XQD_CTIME, "CreateTime" },
    { L"开好", XQD_CTIME, "CreateTime" }, { L"印好", XQD_CTIME, "CreateTime" },
    { L"编好", XQD_MTIME, "ModTime" }, { L"抄好", XQD_CTIME, "CreateTime" },
    { L"画好", XQD_CTIME, "CreateTime" },
    /* `压缩好/备份好` (2026-11-05 十亿语料普查: `昨儿压缩好的思维导图` 一族 435 行停在
       `好的` 上 —— `压缩/备份` 早就在表里, 完成形漏了; 与 `下好/存好` 同形同批) */
    { L"压缩好", XQD_CTIME, "CreateTime" }, { L"备份好", XQD_CTIME, "CreateTime" },
    { L"访问", XQD_ATIME, "AccessTime" }, { L"打开", XQD_ATIME, "AccessTime" },
    { L"看过", XQD_ATIME, "AccessTime" }, { L"读过", XQD_ATIME, "AccessTime" },
    { L"用过", XQD_ATIME, "AccessTime" }, { L"播放", XQD_ATIME, "AccessTime" },
    { L"听过", XQD_ATIME, "AccessTime" }, { L"收听", XQD_ATIME, "AccessTime" },
    { L"听", XQD_ATIME, "AccessTime" },
    { L"截图", XQD_CTIME, "CreateTime" }, { L"截屏", XQD_CTIME, "CreateTime" },
    /* 裸 `截` = 截图的省写 (`帮我图片3月15日截的` / `月底截的`): 一亿行普查里 **1,870 行** 停在
       `截的` 这一步, 而 `截图` 早就在表里。`xjs_time.cpp` 538 行写的"另开一轮"就是这条 ——
       切分歧义（拦截的 / 半截的 / 阻截的）由下面单字闸的**前置字黑名单**补, `截图/截屏/截取`
       由"下一个字必须是 的|了|过…"这条既有闸天然挡住 */
    { L"截", XQD_CTIME, "CreateTime" },
    { NULL, XQD_NONE, NULL }
};

/* 分组排序目标 (定义在 xjs_nl_ai_group.cpp 的 XJS_GROUP_SORTS 节; 统计颗排序挂不上时
   骨架的组行排序回退也按它取值) */
enum { XJGS_COUNT = 0, XJGS_SUM, XJGS_AVG, XJGS_MTIME, XJGS_KEY, XJGS_SCORE, XJGS_SCORE_MAX, XJGS_SCORE_MIN, XJGS_NAMELEN, XJGS_N };


/* ==================== 拆分后跨文件边界的函数/表 (2026-11-13 拆分; 声明按定义文件分组) ==================== */
/* ---- 来自 xjs_nl_ai_path.cpp ---- */
bool XjsAiAbsPathMissing(const std::wstring& s, const XjsAiCtx& cx, std::wstring* bad,
                                bool onlyRed = false);
std::wstring XjsAiPathPeel(const std::wstring& raw);
bool XjsAiProbeAbsPath(const std::wstring& t, const XjsAiCtx& cx, size_t* lastOk, bool* full);
bool XjsAiTakeDiskHead(const std::wstring& s, size_t from, std::wstring* disk,
                              std::wstring* rest, size_t* next, bool* exclusive);
int XjsAiTryAbsPathProbe(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryAbsPathTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryPathHead(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryPathTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTrySysFolderHead(const std::wstring& sIn, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
/* ---- 来自 xjs_nl_ai_group.cpp ---- */
bool XjsAiGroupMinMaxFormatAlias(const std::wstring& in, std::wstring* groupSpec,
                                 std::wstring* format);
bool XjsAiGroupRowExtremeAlias(const std::wstring& in, std::wstring* groupSpec,
                               std::wstring* format);
bool XjsAiApplyGroupSort(std::vector<XjsNlAiCond>* out, int target, bool asc);
bool XjsAiApplyGroupTune(std::vector<XjsNlAiCond>* out, const std::wstring& spec);
bool XjsAiApplyGroupUnit(std::vector<XjsNlAiCond>* out, const std::wstring& word);
bool XjsAiClauseAllShell(const std::wstring& raw);
bool XjsAiGroupLimitOf(const std::wstring& raw, std::wstring* num);
bool XjsAiGroupSortRef(const std::wstring& raw, int* target, bool* asc);
bool XjsAiGroupThrOf(const std::wstring& seg, std::wstring* op, std::wstring* num);
bool XjsAiGroupMinMaxOf(const std::wstring& seg, std::wstring* arg);
std::wstring XjsAiGroupThrWord(const std::wstring& op, const std::wstring& num);
bool XjsAiGroupUnitClause(const std::wstring& s0, std::wstring* word);
std::wstring XjsAiGroupW(const wchar_t* w);
bool XjsAiStripTailAsk(std::wstring* s);
bool XjsAiTryGroupQuery(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsGroupSortAsc(int t);
const wchar_t* XjsGroupSortWordOf(int t);
/* ---- 来自 xjs_nl_ai_stat.cpp ---- */
bool XjsAiApplyStatSort(std::vector<XjsNlAiCond>* out, int dir, const std::wstring& subj, int kind);
bool XjsAiStatNoSubject(const std::wstring& raw);
bool XjsAiStatSortRef(const std::wstring& raw, int* dir, std::wstring* subj, int* kind);
bool XjsAiStatVerbHead(std::wstring* t);
bool XjsAiTryStat(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx,
                         bool* blocked = NULL);
/* ---- 来自 xjs_nl_ai_exttail.cpp ---- */
bool XjsAiBareDecimalTail(const std::wstring& t);
bool XjsAiBareRangeOk(const std::wstring& s);
bool XjsAiCountContinuationAfter(const std::wstring& s, size_t i);
bool XjsAiDateFragBareTail(const std::wstring& pre, const std::wstring& tail);
bool XjsAiPureCountHead(const std::wstring& h0);
bool XjsAiTimeUnitAfter(const std::wstring& s, size_t i);
bool XjsAiTryBareCountTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryExtTail(const std::wstring& s, std::wstring* prefix, XjsNlAiCond* out,
                            size_t start, size_t* tailAt);
bool XjsAiTryHaveNameTail(const std::wstring& pre0, const XjsNlAiCond& ext,
                                 std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTrySizeExtTail(const std::wstring& s, std::vector<XjsNlAiCond>* out);
bool XjsAiTryStatAskTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryTimeExtTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryTimeTailPhrase(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
/* ---- 来自 xjs_nl_ai.cpp ---- */
bool XjsAiBareLooseCount(const std::wstring& raw);
bool XjsAiBareNounShape(const std::wstring& noun);
bool XjsAiEndsSortMark(const std::wstring& v);
bool XjsAiMidAsciiWord(const std::wstring& s, size_t i);
bool XjsAiNameExtSplit(const std::wstring& s, std::vector<XjsNlAiCond>* out);
void XjsAiPushAttr(std::vector<XjsNlAiCond>* out, const XjsNlAiCond& ac,
                          const std::wstring& typeTail);
bool XjsAiQuestionResidue(const std::wstring& s);
void XjsAiTrimTrialTail(std::wstring* t);
bool XjsAiTryAttrEarly(const std::wstring& raw, XjsNlAiCond* out, std::wstring* typeTail);
bool XjsAiTryTypeWord(const std::wstring& s, XjsNlAiCond* out);
/* 纯类型词 (`文件` / `文件夹` / `目录`, 含 所有/并集 形) → `@分类:` 颗 (`!文件夹` / `文件夹`);
   回假 = 不是类型词或两类都要 (格式分组词照旧走扩展名档)。2026-11-13 用户口径:
   @一句话 拆句里的类型词收口分类档, 不许折进时间/大小/扩展名颗的 IsDir。 */
bool XjsAiTypeCondOf(const std::wstring& w, XjsNlAiCond* out);
/* ---- 来自 xjs_nl_ai_sizegate.cpp ---- */
bool XjsAiBitTokenShape(const std::wstring& w);
bool XjsAiDepthPhrase(const std::wstring& s0);
bool XjsAiDimWordGlued(const std::wstring& s, size_t at, size_t n);
bool XjsAiDurationShape(const std::wstring& s0);
bool XjsAiExtImpossiblePair(const std::wstring& a, const std::wstring& b);
bool XjsAiMetaDimHit(const std::wstring& s, std::wstring* word);
bool XjsAiNoUnitDecimalOnly(const std::wstring& s0);
bool XjsAiRecurShape(const std::wstring& s0);
bool XjsAiResModClause(const std::wstring& s);
bool XjsAiResModPair(const std::wstring& a, const std::wstring& b);
bool XjsAiResModPrefix(const std::wstring& pre, const std::wstring& noun);
bool XjsAiResTokInText(const std::wstring& w);
bool XjsAiSizeHasPred(const std::string& sql);
bool XjsAiSizeUnitSplit(const std::wstring& s, size_t i);
std::wstring XjsAiStripTailDe(std::wstring v);
bool XjsAiTryIntDim(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryPathLength(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiPathLengthSql(const std::wstring& s, std::wstring* sql);
bool XjsAiPathLengthRegexSql(const std::wstring& re, std::wstring* sql);
bool XjsAiTrySizeAny(const std::wstring& s, std::vector<XjsNlAiCond>* out, bool* recognized);
bool XjsAiTrySizeScore(const std::wstring& s, XjsNlAiCond* out);
bool XjsAiTypeQueryUnknown(const std::wstring& s, const std::vector<std::wstring>* types);
/* ---- 来自 xjs_nl_ai_namefeat.cpp ---- */
bool XjsAiClassBody(const std::wstring& re, std::wstring* body);
bool XjsAiEpisodeName(const std::wstring& v, std::wstring* name);
bool XjsAiEpisodeRe(const std::wstring& bodyIn, std::wstring* re);
bool XjsAiHasLogicWord(const std::wstring& s);
bool XjsAiHasStructureWord(const std::wstring& s);
std::wstring XjsAiMergeForbidden(const std::vector<std::wstring>& bodies);
std::wstring XjsAiNegateRe(const std::wstring& re);
bool XjsAiNegHead(std::wstring& body, std::wstring* word);
void XjsAiStripCountTailSpec(std::wstring& t);
void XjsAiStripQuoteDe(std::wstring& t);
bool XjsAiTextFeatures(const std::wstring& raw, const wchar_t* const* labels, int dim,
                              std::vector<XjsNlAiCond>* out, bool bareLiteral = false,
                              bool outerExistential = false);
bool XjsAiTryBareTradeNoun(const std::wstring& raw, std::vector<XjsNlAiCond>* out);
bool XjsAiTryNegWordRule(const std::wstring& s, XjsNlAiCond* out, std::wstring* typeTail);
/* ---- 来自 xjs_nl_ai_negattr.cpp ---- */
bool XjsAiClockRangeLike(const std::wstring& s);
bool XjsAiDateLitLike(const std::wstring& s0);
bool XjsAiIsNegCond(const XjsNlAiCond& c);
void XjsAiMoveTailLast(std::vector<XjsNlAiCond>* out);
const wchar_t* XjsAiNegHeadAt(const std::wstring& s, size_t* at);
bool XjsAiNegLiteralValue(const XjsAiCtx& cx, const std::wstring& pre, std::wstring* val);
bool XjsAiPushNegLitCond(std::vector<XjsNlAiCond>* out, const std::wstring& val);
size_t XjsAiTailExcludeLen(const std::wstring& s);
bool XjsAiTryAttr(const std::wstring& raw, XjsNlAiCond* out, std::wstring* typeTail);
bool XjsAiTryAttrIsClause(const std::wstring& s, std::vector<XjsNlAiCond>* out);
bool XjsAiTryNameNounTail(const std::wstring& sIn, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryRelatedName(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryTailExclude(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryTailModifier(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryTypeLocHead(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
/* ---- 来自 xjs_nl_ai_folder.cpp ---- */
bool XjsAiContainPhraseOk(const std::wstring& suffix, std::wstring* value, const XjsAiCtx& cx,
                                 bool requireCount = true);
bool XjsAiContainShape(const std::wstring& raw);
bool XjsAiEmptyDirHeadLeak(const std::wstring& s);
void XjsAiNegExtToContain(std::vector<XjsNlAiCond>* pre);
bool XjsAiNestedDupName(const std::wstring& t);
void XjsAiNormFolderHead(std::wstring* head);
bool XjsAiOnlyDirHeadLeak(const std::wstring& s);
bool XjsAiOnlyValue(std::wstring head, std::wstring* value);
bool XjsAiPeelInnerSubj(std::wstring* t);
bool XjsAiPeelLocPrep(std::wstring* t);
bool XjsAiStripMemoShell(const std::wstring& s, std::wstring* rest);
bool XjsAiStripPathRef(std::wstring* s);
void XjsAiStripScopeHead(std::wstring* head);
bool XjsAiTryContain(const std::wstring& s, XjsNlAiCond* out, const XjsAiCtx& cx, bool* blocked = NULL);
bool XjsAiTryContainOuter(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryEmptyFolder(const std::wstring& sIn, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryFolderBoth(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryFolderFormat(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryFolderIn(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTryFolderOnly(const std::wstring& s, std::vector<XjsNlAiCond>* out);
void XjsAiWashShellHead(std::wstring& s);
/* ---- 来自 xjs_nl_ai_dict.cpp ---- */
void XjsAiDictApply(std::vector<XjsNlAiCond>* out, size_t mark,
                           const std::vector<XjsNlAiDictItem>* dict);
bool XjsAiDictClaimIn(const std::wstring& cand, const std::vector<XjsNlAiDictItem>* dict,
                             const XjsNlAiDictItem** best);
bool XjsAiDictEarlyClaim(const std::wstring& s0, const std::vector<XjsNlAiDictItem>* dict,
                                std::vector<XjsNlAiCond>* out);
bool XjsAiDictHeadPoison(const std::wstring& s0, const std::vector<XjsNlAiDictItem>* dict);
/* ---- 来自 xjs_nl_ai_namerule.cpp ---- */
std::wstring XjsAiReAtHead(std::wstring re);
std::wstring XjsAiReAtTail(std::wstring re);
/* ---- 来自 xjs_nl_ai_sort.cpp ---- */
bool XjsAiSortCancelClause(const std::wstring& raw);
bool XjsAiTryScoreTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTrySizeHead(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTrySizeTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTrySizeTwo(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
bool XjsAiTrySort(const std::wstring& s, XjsNlAiCond* out);
bool XjsAiTrySortTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
/* ---- 来自 xjs_nl_ai_time.cpp ---- */
bool XjsAiTimeVerbNounExt(const std::wstring& sIn, XjsNlAiCond* out, const XjsAiCtx& cx);
bool XjsAiTryTime(const std::wstring& s, XjsNlAiCond* out);


/* ==================== 拆分后跨文件边界的wchar_t词表 (定义随各自域文件; extern 收口在此) ==================== */
extern const wchar_t* const XJS_AI_NAME_LABELS[];
extern const wchar_t* const XJS_AI_CONTENT_LABELS[];
extern const wchar_t* const XJS_AI_NAME_HEAD_FORMS[];
extern const wchar_t* const XJS_AI_NAME_TAIL_FORMS[];
extern const wchar_t* const XJS_AI_CONTAIN_MARK[];
extern const wchar_t* const XJS_AI_INNER_SUBJ[];
extern const wchar_t* const XJS_AI_EMPTY_WORDS[];
extern const wchar_t* const XJS_AI_DEMON_PRON[];
extern const wchar_t* const XJS_AI_HAVE_WORD[];
extern const wchar_t* const XJS_AI_DURATION_UNITS[];
extern const wchar_t* const XJS_AI_COUNT_MAGN[];

