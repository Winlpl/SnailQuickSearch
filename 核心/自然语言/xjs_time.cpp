/*
 * xjs_time.cpp — 搜索框"时间档"胶囊的自然语言表达解析 (2026-10-16)
 *   属 核心/自然语言/ 自然语言解析模块 (对外契约见同目录 xjs_nl.h, 入口 XjsNlTimeSql)。
 *
 * 职责单一: 把用户打在胶囊值里的人话 (`昨天下午三点` / `最近3个月` / `3月15日到4月2日` /
 * `上周之前` / `昨天和今天`) 翻成引擎能编译的时间谓词 SQL。档表与字段闸门在 xjs_hosted.cpp,
 * 胶囊 UI 在 xjs_chrome.cpp —— 本文件不碰界面、不碰引擎句柄。
 *
 * 三条铁律:
 *  ① **用户文字绝不进 SQL 串** —— 一律先解析成 年/月/日/时/分, 再由本文件自己拼 ASCII 时间串
 *     (无注入面, 也不会因为引号/中文标点把 WHERE 打坏)。
 *  ② 右值只写日期时间字符串 `'YYYY-MM-DD HH:MM:SS'` —— 引擎《SQL 搜索指南》确证时间列直接收它。
 *     **禁止对常量 CAST** (`CAST('2025-01-01' AS int)` 编译报"比较表达式右侧既不是常量也不是
 *     时间表达式", 2026-10-16 实测); 也不用 NOW()/INTERVAL (没有 week 单位, month 按 30 天、
 *     year 按 365 天是近似) —— 周/月/年一律本文件自己算。
 *  ③ **读不懂 = 回空串** = 该胶囊暂不入链 (用户还在打字), 绝不"猜一个条件"塞进去;
 *     整段必须被吃完 (尾部只剩填充词), 否则视为没读懂。**算出来的窗口越出可表达范围 (年/月不合法)
 *     同样按读不懂处理** —— 拼一条引擎编译不过的 SQL 交给用户, 比"这句还没生效"更糟。
 *  ④ 产出**可以是多段** `(A) OR (B)` —— 并集连接词 (`或` `和` `、`) 两侧不相接时真取并集, 不再折成跨度
 *     (`前天或者今天` 不含昨天, 2026-10-17 用户实锤)。整条括一层 = 引擎还会往 WHERE 尾部 AND 上筛选/
 *     范围条件; `AND` `OR` `()` 均见引擎《SQL 搜索指南》的逻辑运算符与示例。
 *
 * 识别用的中文词是**数据串** (不进界面, 故不受 i18n 约束; 界面语言只影响胶囊前缀与 ∨ 菜单标签)。
 *
 * 语法一览 (2026-10-17 三轮补齐 + 同日一轮除错, 2026-10-19 又按用户报告补了一轮;
 * 每族的实测断言共 500+ 条):
 *   2026-10-19 新增: 日词连写 (昨晚/今早/今晚/明早/明晚/第二天/当前/刚才) · 裸 前/后 ·
 *        开始/为止/截至/至今/之间/期间 · 假期跨度 (春节/国庆/五一) · 跨年与过夜区间 ·
 *        多日+时段 (周末下午/工作日早上/周一到周五早上) · 每个X=本周期 · Q3/第三季度2026 ·
 *        数字分隔日期与英文日期 · 钟点细节 (差一刻钟/三点差五分/三点过五分/3点整点/15:30:20) ·
 *        中文数量 (一年半/一个半小时/一百天) · 英文相对时间 (last 3 days / last night / last week Monday) ·
 *        类型词尾缀 (`昨晚下载的文件` / `文件夹` / `目录` / `文件|文件夹`, 追加 IsDir 过滤) ·
 *        `当前季度/当前月/当前年/当前工作日` (裸 `当前` 才归一成今天, 不拆周期前缀)
 *   日   今天 今日 当天 当日 本日 此刻 目前 现在 · 昨天 昨日 昨儿(个) 昨个 头(一)天 上一天 ·
 *        前天 前日 前儿(个) 大前天 大前儿 ·
 *        明天 明日 翌日 次日 隔天 转天 来日 明儿(个) 明个 · 后天 大后天 后儿(个) 大后儿 /
 *        today yesterday tomorrow · the day before yesterday · the day after tomorrow  (裸"那天"是回指 → 读不懂)
 *   周   (大)?(这|这个|这一|本|上|上上|上上上|前|下|下下|下下下|后)[个]周|星期|礼拜
 *        [+ 一..日|0..7 (可连写: 本周三五 = 取首末跨度) | 末 | 工作日]   —— 周一为一周始
 *        裸 工作日|工作周 = 本周周一至周五 · 裸 整周|全周 = 本周七天 · `上周工作日` · `下个工作日` (周字可省)
 *   季节 春|春季|春天|初春|暮春 = [3,6) · 夏|夏季|夏天|盛夏 = [6,9) · 秋|秋季|秋天|初秋|深秋 = [9,12) ·
 *        冬|冬季|冬天|寒冬|隆冬|初冬 = [12, **次年3**) —— 跨年靠"锚在当年1/1 再平移月数", 不从年末回数
 *        (口径后果如实写明: 裸"冬天"永远指**当年**那个冬天, 所以 10 月里点它 = 今年 12 月起的**将来**窗口;
 *         要刚过去的那个冬天请写 `去年冬天`)
 *        单字季节后面跟 分/至/节 的是节气或节日, 不算季节 (`春分` `冬至` `春节`)
 *   第N周 第?N周|星期|礼拜 = 该年第N个整周 (含1月1日那一周的周一 = 第1周) · `2026年第10周`
 *   月   (大)?(这|这个|本|当|上|上上|上上上|前|去|往|下|下下|后|来)[个]月|个月
 *        [+ 月初|上旬|中旬|月中|下旬|月底|月末|上半月|下半月|全月|整月] [+ 15日|20号 (本月15日)]
 *        —— 段与取值之间隔着"的"也认 (本月的中旬 / 上个月的初 / 本月的15号)
 *   季   (本|这|这个|当前|今|上|上上|前|去|下|下下|后|来)[个]季[度] · 第?N季度 · `去年三季度`
 *   年   今年 本年 当年 去年 前年 大前年 明年 后年 大后年 (上|下一年 也认) [+ 上半年|下半年|年初|
 *        年中|年末|全年|整年|第N季度|上季度|冬天|8月|8月15日|国庆|春节|冬至]  —— `去年8月` `前年3月` 都算
 *   日期 2026年3月15日 · 2026-3-15 · 2026/3/15 · 2026.3.15 · 20260315 · 3月15日 · 3月15 · 15日 15号 ·
 *        五月一日 · 3月 · 2026年 · 2026年3月 · 3-15 / 3/15 / 12-25 (裸 月-日, 后面不接时长单位才算)
 *        —— 缺年补上文出现过的年份 (yctx), 缺月补本月; "年/月 + 裸数字"只在后面真是 月/日/号 或整段结束才接,
 *        否则 `2026年七夕` 的"七"会被当成月份
 *        —— **跨年区间要把年写全**: `12月31日到1月2日` 两端都缺年 = 都落今年 = 反序 → 读不懂;
 *        写成 `2026年12月31日到2027年1月2日` 才成 (自动滚到次年是替用户猜, 不做)
 *   时段 凌晨 半夜 下半夜 后半夜 大半夜 清晨 清早 一大早 一大清早 大清早 一清早 一早 大早上 破晓 拂晓 黎明
 *        天明 天亮 日出 早晨 早上 白天 大白天 半晌 前半晌 后半晌 上午 中午 大中午 正午 晌午 下午 午后
 *        傍晚 傍晚时分 黄昏 黄昏时分 日落 天黑 晚上 大晚上 夜里 夜间 入夜 夜晚 深夜 上半夜 午夜
 *        · 全天 整天 一整天 (= 不夹窄) · morning afternoon evening night noon midnight
 *        + 十二时辰 子时(23:00..次日01:00, 跨天) 丑时 寅时 卯时 辰时 巳时 午时 未时 申时 酉时 戌时 亥时
 *   钟点 3点 三点 3点半 三点一刻 三点三刻 差五分三点 差两刻三点 差一刻零点(借到前一天) 9点20分 3点30 15:30 15时 3点整
 *        中文数字含"几十"形: 二十三点 · 三点二十分 · 差二十分三点 (曾只认 十五/十二 这类"十X")
 *        (`差半刻` 不收 = 7.5 分, 分钟精度拍不出整数)
 *        24点(=次日零点) 3pm 3:30pm 5am · 区间 3点到5点 / 上午9点到下午5点 / 15:30到16:45 / 3pm to 5pm
 *        —— 区间终点**含它自己那一格** (`3点到5点` = [3:00, 6:00): 5:00..5:59 也算"5点"), 与日期段"含两端"同口径
 *        —— 时段词与钟点之间可带空格或"的" (`下午 3点` `上午的9点`)
 *        · 左右 大约 大概 约 前后 (只写时段/点 = 默认今天)
 *   相对 [最近|近|过去|前|这] (N|半|几) (个)?(天|周|星期|礼拜|月|季度|小时|钟头|分钟|秒钟|秒|年)
 *        ("个"是量词: 半个小时 / 3个星期 / 2个小时前 都通;`一` 紧跟 `个` 时按冠词处理不当数量 ——
 *        `这一个星期` = 本周, "一个小时" 请写 `1个小时`|`一小时`)
 *        [内|以内|之内|前|以前|之前]           —— 往回看; `N单位前` = 往回数 N 格后的那一格 (天取那天 · 周取那周 ·
 *             月/季/年 取那一个日历单位 · 小时以下取那一格) · N单位以前 = 更早 · 无后缀 = 最近
 *        [未来|接下来|后面|今后|往后|将来] N…  —— 往前看 = [现在, 现在+N]
 *        N…[后|以后|之后]                      —— 从那之后 = [现在+N, ∞)   (半年/半个月/半天 同族)
 *        `个把` (小时|钟头|月|星期|礼拜|天) = 一个上下 —— 裸"月"只在带量词 (个/个把) 的语境收,
 *        收进通用列表会把 `3月` 抢成"最近3个月"
 *        模糊量 [前些|前阵|前段|前一段|这几|这些|这阵|这段|这一段|早先|先前|往日|昔日] = 最近3天 (与 `几` 同一默认值;
 *        表序长的在前 —— `XjsTcList` 取第一个命中的);
 *        **光杆 `最近` 一族** [最近|近期|近来|近日] (后面没有数量/单位) = 最近7天 (2026-10-21 用户口径:
 *        `最近下载的视频` 是最高频说法; 有跨度时它们只是普通前导词, `最近3天` 仍按 3 天);
 *        那几天|那阵子|早年间|多少 不收 —— 说不清的范围猜一个就违铁律③。
 *        口语区间 `两三天` / `三五天` / `1-3天` = 取外沿 (`N天` 按大者), 不是取后一个数字
 *   算子 > >= < <= = (含全角与 ≥ ≤ ≧ ≦ ＞ ＜) · 早于|晚于|大于|小于|高于|低于|迟于 ·
 *        不早于|不晚于|不小于|不大于|不超过|不低于|不高于|不少于 · X之前/以前 · X之后/以后/以来/起 ·
 *        X内/以内/之内 = **那一段之内** (两侧都有界就整段保留: `本周内` = 本周一..下周一, 不再漏成"周一至今";
 *        只有一侧的 = 相对量那种, 仍按"从该侧算起")   (时长比较"多于/少于/不到/超过"与相对量语义纠缠, 有意不收)
 *   连接 区间 `A到B` `A至B` `A~B` `A-B` `A—B` `从A到B` = 取跨度 (含两端) · 反序区间 = 读不懂
 *        (`明天到昨天` `本周一到上周五` 不折成外包络 —— 折了就静默圈进用户没写的日子, 与钟点区间同一条闸) ·
 *        **例外: 右端只写月日且紧挨年界** (`12月31日到1月2日` / `去年12月31日到1月2日`) 自动滚到次年;
 *        3月→2月这种大跨度反序仍读不懂 (不替用户猜"跨了整整一年") ·
 *        并集 `A和B` `A或B` `A或者B` `A与B` `A及B`
 *        `A、B` = **各段真并起来**: 相接/重叠自动并成一段 (`昨天和今天` 仍是一条跨度), 中间有缺口就出
 *        `(A) OR (B)` —— `前天或者今天` 不把昨天圈进来 ·
 *        A and B / A or B / A to B / A until B / A through B · 连接词后可直接跟时段 (`昨天上午或下午`)
 *   左右 也管日期段: 两侧各放宽**一个同精度单位** (日→±1天 · 月/季→±1月 · 年→±1年) —— `3月15日左右`
 *        `左右|前后` 带数量时按数量放宽 (`中秋节前后三天` = 两侧各 3 天, 含当天 7 天) · `大约|大概|约` 不接数量
 *   复指 日期段后面跟 当天|当日|那天|那一天|的时候|时候|那时|那会儿 = 复指前面那一段, 不改窗口
 *        (`五一当天` `春节的时候下载的文件`) —— 表只有一份 (`XjsTsReindex`), 首段与并集段共用
 *   锚点偏移 日期段后面跟 日词 (`中秋节的前一天` 经口语归一= 昨天) 或 `前|后 + N|几 + 天/日/周/星期/礼拜/月/年`
 *        (`3月15日前3天` `国庆后一周`) = **相对那个日期**而不是今天; 日词取单日 (`前一天`=那一天),
 *        `前|后+N+单位` 取**贴着锚点的那一段** (`前三天`=节前3天, 与今天锚定的 `前3天`=最近3天同一条口径),
 *        约数 `几` = 3 (全模块共用的默认值)。只认单日锚点 (本周/本月那种 `前几天` 说的是"头几天", 意思相反);
 *        锚点是日词且没写 `的` 时不认 (`今天明天` 是漏了连接词的并集) · 并集段里同锚点算 (`中秋节前一天和后一天`)
 *   临近 前导 `快|快要|就要|马上|眼看|即将|临近|邻近|接近` (可接 `过X`: 过春节) 或尾部 `快到了|要到了|临近了`
 *        = 那个日期**前**的 3 天那一小段 (`快过年的时候` `临近春节` `春节快到了`); `前夕` 经归一 = 前一天 (1 天)。
 *        整段交易式: 后面接不上日期段就吐回 (`快三点` 仍归时段段的约数词表)
 *   节日 一律 = **该节日当天**的单日窗口 (要"假期那几天"写 `10月1日到10月7日` —— 法定调休年年变, 不入库);
 *        年份 = 年段先落 yctx (`去年中秋` `2026年春节`) 否则今年 · 支持 下一个|上个 找最近的那一次
 *        公历: 元旦 新年 情人节 女生节 妇女节 植树节 愚人节 劳动节 五一 青年节 520 521 儿童节 六一 618
 *              建党节 七一 建军节 八一 教师节 国庆 国庆节 十一 万圣节 光棍节 双十一 双十二 平安夜 圣诞 圣诞节
 *              christmas xmas halloween "new year" valentine "april fools"
 *        第N个周X: 母亲节(5月第2个周日) 父亲节(6月第3个周日) 感恩节(11月第4个周四) 黑色星期五(感恩节次日)
 *        可计算: 24 节气 (视黄经, 见顶部"节气"一节 —— 不设年份表范围) · 复活节 (computus)
 *        农历 (按公历年归档的实测表, 表外年份 = 读不懂, 不外推): 除夕 春节 过年 大年初一 正月初一 元宵
 *              正月十五 上元节 龙抬头 春龙节 端午 七夕 中秋 重阳 腊八 小年 祭灶
 *              —— `二月二`=龙抬头 · `八月十五`=中秋 · `九月九`=重阳 (与数字日期写法不同, 不会抢公历日期;
 *                 写公历 2月2日 / 8月15日 请保留"日") · `上巳节` `中元节` `寒食节` `白色情人节` 也收
 *   英文 this/last/previous/prior/next/following/coming + week|month|year|星期名 · 裸星期名 (friday)
 *        · 月份名日期 (March 15 · Mar 15, 2026 · 15 March 2026 · March 2026 · March) · Q1..Q4 (可带年)
 *        · N days|weeks|months|years|hours|minutes ago · in N days · 裸 N days = 最近N天
 *   语义修饰 (2026-10-19): 时间短语**后面**可带一句"是什么时候变的", 只做语义校验不改窗口:
 *        下载|新建|新增|创建|建立|生成|保存到本地|拷进来|复制进来|移进来 + 的|过|了|文件|东西
 *        修改|编辑|改动|更改|更新|保存|改过|动过 + 同上
 *        访问|打开|看过|读过|用过 + 同上
 *        例: 最近3天下载的 · 上周保存的文件 · 这个月改过的 · 昨天打开的 · 2024年新建的
 *        —— 引擎无"下载时间"列 (只有 CreateTime/ModTime/AccessTime, 已在 dll 列名表核过),
 *           "下载"按**创建时间**口径; 访问时间列上写 下载/新建/修改、修改时间列上写 下载/新建、
 *           创建时间列上写 访问 = **语义冲突 → 读不懂** (宁可红字, 不给一条意思被换掉的结果)。
 *           词只认窗口之后的位置 (`下载的最近3天` 读不懂)。不收的一族 = 离开本机的动作
 *           (上传/发送/发/传/拉) 与三列都不动的 (移动/删除/清理/重命名/卸载/刻录/预览/分享);
 *           解压/安装/同步/备份 **2026-10-31 已按落地族入表** (XJS_W_VERB, 与本文件 546 行那条
 *           "推翻 10-20 旧口径"的注同一轮) —— 这句头注曾长期把它们列在"不算"里, 照它维护会反向删词。
 *           导入/打印/拍摄一族 2026-10-19 已按落地族入表。
 */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define NOMINMAX
#include "xjs_nl_timeport.h"    /* SYSTEMTIME/FILETIME/GetLocalTime (Qt 移植: 可移植时间基建) */
#include <cmath>        /* sin/fmod (libstdc++ 不隐式带入, Windows 侧侥幸可用) */
#include <map>          /* 线程内 memo (模块独立: 不经主程序的头间接获得) */
#include "xjs_nl.h"     /* XjsNlScopeStrip / XjsNlCnNum / XjsNlOpAt 等共享基建的声明 */
#include "xjs_nl_crt.h"  /* _wcsicmp/_wcsnicmp/_wtoll 等跨平台兼容 */
#include <cstdio>

/* 表元素个数 (不赌 <iterator> 有没有被间接带进来) */
#define XJS_N(a) (sizeof(a) / sizeof(*(a)))

/* ==================== 时刻与窗口 ==================== */

struct XjsTm { int y = 2000, mo = 1, d = 1, h = 0, mi = 0; };
static const LONGLONG XJS_MIN100 = 600000000LL;        /* 1 分钟 (100ns 单位) */
static const LONGLONG XJS_QUARTER = 15 * XJS_MIN100;
static const LONGLONG XJS_HR100 = 36000000000LL;
static const LONGLONG XJS_DAY100 = 864000000000LL;

static FILETIME XjsTmFT(const XjsTm& t) {
    SYSTEMTIME st = {};
    st.wYear = (WORD)t.y; st.wMonth = (WORD)t.mo; st.wDay = (WORD)t.d;
    st.wHour = (WORD)t.h; st.wMinute = (WORD)t.mi;
    FILETIME ft = {};
    SystemTimeToFileTime(&st, &ft);        /* 墙上时钟口径: 与引擎解析日期字符串用同一把尺 */
    return ft;
}
static XjsTm XjsTmFromFT(const FILETIME& ft) {
    SYSTEMTIME st = {};
    XjsTm t;
    /* 换算失败 (FILETIME 回绕/越界) 必须给出**通不过 XjsTmSane** 的值: 默认 2000-01-01 会
       骗过闸 —— `最近1000000天` 曾静默出 `>= '2000-01-01'` 而不是红字 (铁律③的漏网路径) */
    if (!FileTimeToSystemTime(&ft, &st)) { t.y = 0; return t; }
    t.y = st.wYear; t.mo = st.wMonth; t.d = st.wDay; t.h = st.wHour; t.mi = st.wMinute;
    return t;
}
static XjsTm XjsTmAdd(const XjsTm& t, LONGLONG hundredNs) {
    FILETIME ft = XjsTmFT(t);
    ULARGE_INTEGER u; u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
    u.QuadPart += hundredNs;
    FILETIME o; o.dwLowDateTime = u.LowPart; o.dwHighDateTime = u.HighPart;
    return XjsTmFromFT(o);
}
static LONGLONG XjsTmDiff(const XjsTm& a, const XjsTm& b) {   /* a - b (100ns) */
    FILETIME fa = XjsTmFT(a), fb = XjsTmFT(b);
    ULARGE_INTEGER ua, ub;
    ua.LowPart = fa.dwLowDateTime; ua.HighPart = fa.dwHighDateTime;
    ub.LowPart = fb.dwLowDateTime; ub.HighPart = fb.dwHighDateTime;
    return (LONGLONG)(ua.QuadPart - ub.QuadPart);
}
static XjsTm XjsTmNow() {
    SYSTEMTIME st; GetLocalTime(&st);
    XjsTm t; t.y = st.wYear; t.mo = st.wMonth; t.d = st.wDay; t.h = st.wHour; t.mi = st.wMinute;
    return t;
}
static XjsTm XjsTmToday() { XjsTm t = XjsTmNow(); t.h = 0; t.mi = 0; return t; }
static int XjsTmDaysInMonth(int y, int mo) {
    static const int T[12] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
    if (mo < 1 || mo > 12) return 31;
    if (mo == 2 && (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))) return 29;
    return T[mo - 1];
}
static int XjsTmWeekday(const XjsTm& t) {   /* 0=周日 .. 6=周六 */
    SYSTEMTIME st = {}, out = {};
    st.wYear = (WORD)t.y; st.wMonth = (WORD)t.mo; st.wDay = (WORD)t.d;
    FILETIME ft = {};
    if (!SystemTimeToFileTime(&st, &ft) || !FileTimeToSystemTime(&ft, &out)) return 1;
    return out.wDayOfWeek;
}
static XjsTm XjsTmMonday(const XjsTm& t) {   /* 所在周的周一 (与引擎 DATE_TRUNC('week') 同口径) */
    return XjsTmAdd(t, -(LONGLONG)((XjsTmWeekday(t) + 6) % 7) * XJS_DAY100);
}
static XjsTm XjsTmMonthShift(const XjsTm& t, int months) {   /* 日超出目标月天数则夹到月末 */
    const int idx = t.y * 12 + (t.mo - 1) + months;
    XjsTm r; r.y = idx / 12; r.mo = idx % 12 + 1;
    const int last = XjsTmDaysInMonth(r.y, r.mo);
    r.d = t.d < last ? t.d : last;
    r.h = t.h; r.mi = t.mi;
    return r;
}
static XjsTm XjsTmMonthStart(const XjsTm& t) { XjsTm r = t; r.d = 1; r.h = 0; r.mi = 0; return r; }
/* 某一天上的钟点: h 允许 24 (= 次日零点, 用户写"24点"指的就是那一天的末尾), 也允许负数
   (= 借到前一天, `差一刻零点` = 前一天 23:45); 分钟 0..59 */
static XjsTm XjsTmAt(const XjsTm& day, int h, int mi) {
    if (h < 0) return XjsTmAdd(XjsTmAdd(day, -XJS_DAY100), (LONGLONG)(h + 24) * XJS_HR100 + (LONGLONG)mi * XJS_MIN100);
    if (h < 24) return XjsTm{ day.y, day.mo, day.d, h, mi };
    return XjsTmAdd(XjsTmAdd(day, XJS_DAY100), (LONGLONG)(h - 24) * XJS_HR100 + (LONGLONG)mi * XJS_MIN100);
}
/* 某年某月"第 nth 个星期 wd" (wd: 0=周日..6=周六) —— 母亲节/父亲节/感恩节这类"第N个周X"规则 */
static XjsTm XjsTmNthWd(int y, int mo, int nth, int wd) {
    const XjsTm first{ y, mo, 1, 0, 0 };
    const int delta = (wd - XjsTmWeekday(first) + 7) % 7;
    return XjsTmAdd(first, (LONGLONG)(delta + (nth - 1) * 7) * XJS_DAY100);
}
/* ==================== 节气 (太阳视黄经) ==================== */
/* 节气 = 太阳视黄经到达 15° 整倍数的瞬间, 按北京时间取日。式子 = Meeus《Astronomical Algorithms》
   第 25 章的低精度视黄经: 与 2026 年公布节表逐条核对 **24/24 全中**, 全 24 项最大角差 0.0085°(≈12 分钟)。
   为什么不用"寿星经验常数 + 个别年份修正表": 那要人抄 24 个魔法数外加一张修正表, 漏一行就差一天
   (2028/2032 这类闰年项本来就靠修正表打补丁) —— 算得来比抄得来更好维护。
   残余风险 (如实写明, 不靠叠表掩盖): 交节时刻落在午夜 ±15 分钟内时日期可能差一天
   (2026 芒种 23:48 · 2035 立夏 23:56 都贴线, 已核对 2026 这组全中)。
   全程按"北京时间"算: XjsTmFT/XjsTmFromFT 是**墙上时钟**口径, 所以起点要 -8h 换成真 UTC 毫秒喂给黄经式,
   拿到交节时刻再 +8h 换回墙上日 (两端各一次, 少一次就整体差 8 小时 —— 清明 2026 (02:40) 会被算成 4/4)。 */
static const long long XJS_UNIX_EPOCH_FT = 116444736000000000LL;      /* 1970-01-01 的 FILETIME(100ns) */
static const long long XJS_MS_DAY = 86400000LL;
static const long long XJS_MS_BJ = 8 * 3600000LL;                    /* 东八区偏移 */
static long long XjsFtMs(const FILETIME& ft) {
    ULARGE_INTEGER u; u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
    /* 必须**有符号**相减: 1970 前的 FILETIME 小于 UNIX 历元, 无符号减回绕成 ~1.8e19 毫秒 →
       黄经式拿到荒谬的 T, sin 出来是噪声, 扫描找到的"第一次过零"是假的
       (1900 年立春曾算成 5 月 6 日、1969 年冬至算成 3 月 20 日, 2026-10-17 实测) */
    return ((LONGLONG)u.QuadPart - XJS_UNIX_EPOCH_FT) / 10000LL;
}
static FILETIME XjsMsFt(long long ms) {
    ULARGE_INTEGER u; u.QuadPart = (ULONGLONG)(ms * 10000LL + XJS_UNIX_EPOCH_FT);
    FILETIME ft; ft.dwLowDateTime = u.LowPart; ft.dwHighDateTime = u.HighPart;
    return ft;
}
static double XjsSunApparentLon(long long ms) {                        /* 太阳视黄经 (度, 0..360) */
    static const double D2R = 3.14159265358979323846 / 180.0;
    const double T = ((double)ms / (double)XJS_MS_DAY + 2440587.5 - 2451545.0) / 36525.0;
    const double L0 = 280.46646 + 36000.76983 * T + 0.0003032 * T * T;
    const double M = 357.52911 + 35999.05029 * T - 0.0001537 * T * T;
    const double C = (1.914602 - 0.004817 * T - 0.000014 * T * T) * sin(M * D2R)
                   + (0.019993 - 0.000101 * T) * sin(2 * M * D2R)
                   + 0.000289 * sin(3 * M * D2R);
    const double Om = 125.04 - 1934.136 * T;
    double lam = fmod(L0 + C - 0.00569 - 0.00478 * sin(Om * D2R), 360.0);
    if (lam < 0) lam += 360.0;
    return lam;
}
static double XjsLonDiff(double lam, double target) {                  /* 有符号角差: 过零即交节 */
    return fmod(lam - target + 540.0, 360.0) - 180.0;
}
/* 某年某个节气 (视黄经 target) 的北京日期: 从当年 1/1 逐日扫到**第一次**过零, 再二分细化。
   锚点必须这样取 —— 早先按"1/1 + target/360 年"起步, 小寒/立春/惊蛰 会跨到下一年去抓交节点 (假性差一天)。
   已知不适用的形状: 若 1/1 当天恰好已过该节气 (prev >= 0), 找到的是下一次过零 = 明年那一次
   —— 24 节气里 1/1 前后只有小寒(1/5 起) 与冬至(12/22 止), 不会落在 1/1, 故不触发; 加新算法时留意。 */
static bool XjsSolarTermDay(int y, double target, int* mo, int* d) {
    const long long jan1 = XjsFtMs(XjsTmFT(XjsTm{ y, 1, 1, 0, 0 })) - XJS_MS_BJ;   /* 真 UTC 毫秒 */
    long long lo = jan1, hi = 0;
    double prev = XjsLonDiff(XjsSunApparentLon(lo), target);
    for (int k = 1; k < 380 && !hi; k++) {
        const long long t = jan1 + (long long)k * XJS_MS_DAY;
        const double cur = XjsLonDiff(XjsSunApparentLon(t), target);
        if (prev < 0 && cur >= 0) { lo = t - XJS_MS_DAY; hi = t; }
        prev = cur;
    }
    if (!hi) return false;
    for (int i = 0; i < 50; i++) {
        const long long mid = lo + (hi - lo) / 2;
        if (XjsLonDiff(XjsSunApparentLon(mid), target) < 0) lo = mid; else hi = mid;
    }
    const XjsTm t = XjsTmFromFT(XjsMsFt(lo + (hi - lo) / 2 + XJS_MS_BJ));             /* 换回北京时间 */
    *mo = t.mo; *d = t.d;
    return true;
}
/* 复活节 = 春分 (教会固定 3/21) 后第一个满月之后的第一个周日 (Anonymous Gregorian computus)。
   与公布日期核对: 2020/4/12 · 2021/4/4 · 2022/4/17 · 2023/4/9 · 2024/3/31 · 2025/4/20 · 2026/4/5 · 2027/3/28 */
static XjsTm XjsEaster(int y) {
    const int a = y % 19, b = y / 100, c = y % 100, d = b / 4, e = b % 4;
    const int f = (b + 8) / 25, g = (b - f + 1) / 3;
    const int h = (19 * a + b - d - g + 15) % 30;
    const int i = c / 4, k = c % 4, l = (32 + 2 * e + 2 * i - h - k) % 7;
    const int m = (a + 11 * h + 22 * l) / 451;
    return XjsTm{ y, (h + l - 7 * m + 114) / 31, ((h + l - 7 * m + 114) % 31) + 1, 0, 0 };
}
static std::string XjsTmSql(const XjsTm& t) {
    char b[32];
    std::snprintf(b, sizeof(b), "'%04d-%02d-%02d %02d:%02d:00'", t.y, t.mo, t.d, t.h, t.mi);
    return b;
}
/* 窗口是否落在"能拼成合法日期串、且时间列表达得到"的范围。相对量的 N 很大时
   XjsTmMonthShift 会算出负年/负月 (曾拼出 `ModTime >= '-7972--2-17 00:00:00'`), 那是条编译不过
   的 SQL —— 按铁律③ 一律回"读不懂", 不把垃圾交给引擎 (日期段自己有 1900..2999 闸, 这里补齐) */
static bool XjsTmSane(const XjsTm& t) {
    return t.y >= 1601 && t.y <= 9999 && t.mo >= 1 && t.mo <= 12 && t.d >= 1 && t.d <= 31 &&
           t.h >= 0 && t.h <= 23 && t.mi >= 0 && t.mi <= 59;
}

/* 半开区间 [lo, hi); 缺一侧 = 该侧不设界 (单侧只由"最近N/更早"这类相对量产生) */
struct XjsTWin { XjsTm lo{}, hi{}; bool hasLo = false, hasHi = false; bool startAnchor = false; };
static bool XjsTwSane(const XjsTWin& x) {
    return (!x.hasLo || XjsTmSane(x.lo)) && (!x.hasHi || XjsTmSane(x.hi));
}
static void XjsTwSet(XjsTWin& w, const XjsTm& lo, const XjsTm& hi) { w.lo = lo; w.hi = hi; w.hasLo = w.hasHi = true; }
/* 两段的外包络 (= 区间连接词 `A到B` 的语义)。缺一侧 = 该侧无限, 包络后仍缺一侧 */
static XjsTWin XjsTwSpan(const XjsTWin& x, const XjsTWin& y) {
    XjsTWin r{};
    if (x.hasLo && y.hasLo) r.lo = XjsTmDiff(x.lo, y.lo) <= 0 ? x.lo : y.lo;
    r.hasLo = x.hasLo && y.hasLo;
    if (x.hasHi && y.hasHi) r.hi = XjsTmDiff(x.hi, y.hi) >= 0 ? x.hi : y.hi;
    r.hasHi = x.hasHi && y.hasHi;
    return r;
}
static bool XjsTwLoBefore(const XjsTWin& x, const XjsTWin& y) {   /* x 的起点不晚于 y (缺起点 = 最早) */
    if (!x.hasLo) return y.hasLo;
    if (!y.hasLo) return false;
    return XjsTmDiff(x.lo, y.lo) <= 0;
}
/* 并集归一: 按起点排序后把**相接或重叠**的段并起来 —— `昨天和今天` 并成一段 (与旧的"取跨度"同形),
   `前天或者今天` 中间缺昨天 = 留两段, 出 SQL 时才写成 `(A) OR (B)`。半开区间相接 = y.lo <= x.hi */
static void XjsTwNorm(std::vector<XjsTWin>& p) {
    for (size_t i = 1; i < p.size(); i++)
        for (size_t j = i; j > 0 && XjsTwLoBefore(p[j], p[j - 1]); j--) { const XjsTWin t = p[j]; p[j] = p[j - 1]; p[j - 1] = t; }
    std::vector<XjsTWin> m;
    for (const XjsTWin& x : p) {
        if (!m.empty()) {
            const XjsTWin& last = m.back();
            const bool touch = !last.hasHi || !x.hasLo || XjsTmDiff(x.lo, last.hi) <= 0;
            if (touch) { m.back() = XjsTwSpan(last, x); continue; }
        }
        m.push_back(x);
    }
    p.swap(m);
}

/* ==================== 游标 (简易分词的地基) ==================== */

struct XjsTc {
    const wchar_t* s = L""; size_t i = 0, n = 0; int yctx = 0;   /* yctx = 上文出现过的年份 */
    bool implicitY = false;   /* 刚解析出的日期没有显式年份 (跨年区间据此把右端滚到次年) */
    bool dayWord = false;     /* 刚解析出的日期段是一个日词 (昨天/明天…), 即**相对今天**——
                                 后面再裸挂日词时它是"并集少写了连接词", 不是偏移 (见 XjsTsDateShift) */
    /* ---- 右端承左端的上下文 (2026-10-21 穷举修) ----
       `3月15日到20日` 的 `20日` 说的是**那个月**的 20 号, 不是本月的; `上周三到周五` 同理。
       两个上下文都在同一次解析里顺着游标往后传, 只被"没写前缀/没写月份"的段使用 */
    int moctx = 0;            /* 上文出现过的月份 (1..12; 0 = 没有) */
    int weekOff = 0;          /* 上文周段的偏移 (上周 = -1; 本周 = 0) */
    bool hasWeek = false;     /* 是否见过周段 */
    bool bareDay = false;     /* 刚解析出的是"只有日号"的日期 (`20日`), 区间右端据此决定要不要滚月 */
};
static bool XjsTcEq(wchar_t a, wchar_t b) {
    /* 拉丁词大小写不敏感 = **双向**折: 早先只折"输入大写 vs 字面量小写"一支, 于是字面量写成
       大写的 `Q` (季度档 :1742/:1749) 永远匹配不上小写输入 `q3` → 整条红字, 而 `Q3` 正常
       (本文件 :1557 "大小写不敏感由 XjsTcEq 保证" 与 :122 "Q1..Q4" 的口径都对不上)。
       只碰 ASCII 字母, 中文与数字仍走相等比较 */
    return a == b
        || (a >= L'A' && a <= L'Z' && a + 32 == b)
        || (b >= L'A' && b <= L'Z' && b + 32 == a);
}
static bool XjsTcAt(XjsTc& c, const wchar_t* lit) {             /* 前缀匹配则消费; 长词必须先试 */
    const size_t L = wcslen(lit);
    if (c.n - c.i < L) return false;
    for (size_t k = 0; k < L; k++) if (!XjsTcEq(c.s[c.i + k], lit[k])) return false;
    c.i += L;
    return true;
}
static bool XjsTcPeek(const XjsTc& c, const wchar_t* lit) {     /* 只比对不消费 (供最长匹配) */
    const size_t L = wcslen(lit);
    if (c.n - c.i < L) return false;
    for (size_t k = 0; k < L; k++) if (!XjsTcEq(c.s[c.i + k], lit[k])) return false;
    return true;
}
/* 表驱动词组的"最长匹配"唯一实现: 表里谁长谁短不用人排 (中秋 vs 中秋节、国庆 vs 国庆节 一旦靠书写
   顺序取胜, 加词的人必然踩) —— 返回下标, -1 = 一个都不匹配; 调用方自己 c.i += 长度 */
template <class T> static int XjsTsLongest(const XjsTc& c, const T* tab, size_t n) {
    int best = -1;
    size_t bl = 0;
    for (size_t i = 0; i < n; i++) {
        const size_t L = wcslen(tab[i].w);
        if (L > bl && XjsTcPeek(c, tab[i].w)) { bl = L; best = (int)i; }
    }
    return best;
}
static bool XjsTcList(XjsTc& c, const wchar_t* const* list) {
    for (; *list; list++) if (XjsTcAt(c, *list)) return true;
    return false;
}
static int XjsTcDigitVal(wchar_t ch) {                          /* 阿拉伯或中文数字 → 0..9, 认不出 -1 */
    if (ch >= L'0' && ch <= L'9') return ch - L'0';
    if (ch == L'两' || ch == L'俩') return 2;
    if (ch == L'零' || ch == L'〇') return 0;
    static const wchar_t* const SEQ = L"一二三四五六七八九";
    const wchar_t* hit = wcschr(SEQ, ch);
    return hit ? (int)(hit - SEQ) + 1 : -1;
}
static bool XjsTcNum(XjsTc& c, int* out) {                      /* 阿拉伯串 或 中文数字 (含百/千/万/亿) */
    size_t j = c.i;
    int v = 0, cnt = 0;
    while (j < c.n && c.s[j] >= L'0' && c.s[j] <= L'9') {
        if (cnt >= 8) return false;                     /* 限位在累加之前: 事后判 = 先把 int 加溢了 */
        v = v * 10 + (c.s[j] - L'0'); j++; cnt++;
    }
    if (cnt) { c.i = j; *out = v; return true; }
    /* 中文数字: 吃到最长的一段数字字符 (含 十百千万亿 与 廿卅 大写), 交给共享的
       XjsNlCnNum 统一解释 (一百二十 / 两千三 / 一万二)。**纯数字连写不在这层认**
       (`两三` / `三五` 是口语区间, 由相对量段自己按"取大者"处理; `二零二六` 这种
       年份写法本档不收 —— 日期请写阿拉伯数字)。 */
    j = c.i;
    int digitRun = 0;
    bool hasUnit = false;
    while (j < c.n && XjsNlIsCnNum(c.s[j])) {
        if (XjsNlIsCnNum(c.s[j]) && (c.s[j] >= L'0' && c.s[j] <= L'9')) { j++; break; }
        const wchar_t ch = c.s[j];
        if (ch == L'十' || ch == L'百' || ch == L'千' || ch == L'万' || ch == L'亿' ||
            ch == L'拾' || ch == L'佰' || ch == L'仟' || ch == L'萬' || ch == L'億') hasUnit = true;
        else if (ch != L'廿' && ch != L'卅') digitRun++;
        j++;
    }
    if (j == c.i) return false;
    if (!hasUnit && digitRun > 1) return false;          /* 两三 / 二零二六: 不是一个"数" */
    long long n = 0;
    if (!XjsNlCnNum(std::wstring(c.s + c.i, j - c.i), &n) || n < 0 || n > 2000000000LL) return false;
    c.i = j;
    *out = (int)n;
    return true;
}
static void XjsTcFiller(XjsTc& c) {                             /* 语气/结构填充词: 不参与语义 */
    for (; c.i < c.n; ) {
        const wchar_t ch = c.s[c.i];
        if (ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' || ch == L'\u3000' ||
            ch == L'的' || ch == L'从' || ch == L'在' || ch == L'份' || ch == L'，' || ch == L',') { c.i++; continue; }
        return;
    }
}
/* 窗口与语义修饰词之间的方位/起止词 (`最近3天里下载的` / `最近3天中修改的` / `从上周开始改过的`)。
   **不能并进 XjsTcFiller**: 那里的 `在/从` 是无条件吞的, 而 `里/中` 只在"窗口已定、后面跟动词"的
   位置才安全 —— 并进全局填充词会把 `中` 从 `中国` 这类词里挖掉。故单独一层, 只在 XjsTsVerbMod 里用 */
static void XjsTcVerbLead(XjsTc& c) {
    for (;;) {
        const size_t s = c.i;
        XjsTcFiller(c);
        if (XjsTcAt(c, L"里") || XjsTcAt(c, L"中") || XjsTcAt(c, L"之内") || XjsTcAt(c, L"以内") ||
            XjsTcAt(c, L"开始") || XjsTcAt(c, L"起") || XjsTcAt(c, L"以来") ||
            /* 活动名词 (`今年春游拍的照片` / `出去玩拍的照片`): 交代"在干什么", 不参与取值 ——
               不剥的话动词表够不着 (2026-10-24 语料; 季节段那边同时加了 春+游 的词边界闸,
               两处配合) */
            XjsTcAt(c, L"春游") || XjsTcAt(c, L"秋游") || XjsTcAt(c, L"郊游") ||
            XjsTcAt(c, L"旅游") || XjsTcAt(c, L"旅行") || XjsTcAt(c, L"游玩") ||
            XjsTcAt(c, L"出去玩"))
            continue;
        c.i = s;                                                 /* 一个都没吃到 = 回到原处, 别把填充词吐回去 */
        return;
    }
}
/* 词表 (NULL 收尾): MSVC 的 C++ 模式没有 C99 复合字面量, 内联 { L"…", NULL } 会报 C4576 —— 一律具名 */
static const wchar_t* const XJS_W_TOL[]    = { L"左右", L"大约", L"大概", L"前后", L"约", NULL };
static const wchar_t* const XJS_W_LEAD[]   = { L"最近", L"过去", L"前", L"近", L"这", NULL };   /* 这 = 指代式 (这几天) */
/* `最近` 一族**光杆**写法 (`最近下载的视频` / `最近的图片`): 没有跨度也没有单位时按 **最近7天**
   (2026-10-21 用户口径, 与 ∨ 预设「最近7天」同形)。有跨度 (`最近3天` / `最近半个月`) 时这只是
   普通前导词, 走下面的相对量分支, 不被这条抢走。原先光杆 `最近` 一律读不懂 —— 而 `最近` 恰好是
   口语里最高频的说法, 用户实锤 "最近下载的视频 不支持啊" */
static const wchar_t* const XJS_W_RECENT[] = { L"最近", L"近期", L"近来", L"近日", NULL };
/* 模糊量前导: 没有数量也没有单位时按"最近3天"处理 (与 `几` 同一个默认值);
   近日/近期/近来/那几天/那阵子/早年间 一律不收 —— 那些是"说不清的范围", 猜一个就违铁律③ */
static const wchar_t* const XJS_W_VAGUE[]  = { L"前一段", L"这一段", L"前阵子", L"前一阵子",
                                               L"前一阵", L"这阵子", L"那阵子", L"前段", L"这段",
                                               L"前些", L"前阵", L"前几", L"头几", L"这几", L"这些",
                                               L"这阵", L"早先", L"先前", L"往日", L"昔日",
                                               /* 裸说的"之前/以前/上次" (`之前看过的视频` / `上次打开的文档`):
                                                  说不清的模糊范围, 按同族默认最近3天 (2026-10-24 语料) */
                                               L"之前", L"以前", L"上次", L"上回", NULL };
static const wchar_t* const XJS_W_VAGUETAIL[] = { L"子", L"头", L"日子", L"时间", L"天", L"个", L"的", NULL };
static const wchar_t* const XJS_W_LEADFUT[]= { L"未来", L"接下来", L"后面", L"今后", L"往后", L"将来", NULL };
static const wchar_t* const XJS_W_BEFORE[] = { L"以前", L"之前", NULL };
static const wchar_t* const XJS_W_AFTER[]  = { L"之后", L"以后", NULL };
static const wchar_t* const XJS_W_UNION[]  = { L"以及", L"或者", L"或是", L"还是", L"或", L"和", L"与", L"及", L"跟", L"、", NULL };
static const wchar_t* const XJS_W_RANGE[]  = { L"到", L"至", L"~", L"～", L"—", NULL };
/* "五一/十一/六一/二月二"这类节日短写与数量词同形 —— 后面紧跟日/号/点/天…这类单位时它是数量不是节日
   (裸"十一号"= 11号、"五一天"= 5月1那天?), 只有不带后缀单位才当节日 */
static const wchar_t* const XJS_W_NUMUNIT[]= { L"日", L"号", L"点", L"时", L"天", L"周", L"月", L"年", L"岁", L"分", L"秒", L"元", NULL };

/* ---- 语义指代修饰词 (`最近3天下载的` · `上周保存的文件` · `这个月改过的`) ----
   用户常在时间短语后面带一句"是什么时候变的", 而引擎 alltable 只有三条时间列
   (CreateTime/ModTime/AccessTime, **没有"下载时间"** —— 已在 xunjieso.dll 的列名表里核过,
   也没有 Zone.Identifier 这类下载标记可借)。这里的处理口径:
   · 词表只写引擎真能表达的那几类; 未列的动词 (上一段已从表里删掉的) 一律不算
     —— 认成"某个时间列"就等于替用户把条件换了意思 (铁律③)。
   · 窗口与动词之间允许夹主语 (`昨天我下载的视频` / `最近3天我老婆下载的`): 主语只说"谁做的",
     不参与取值 —— 表与句首剥离同一份 (XjsNlPossAt), 剥完接不上动词表就整段吐回, 不改变原判。
   · 冲突判据是"这个动作会不会落到这一列上", 不是字面像不像:
       创建列 ← 下载/新建/创建/保存/修改 ✓   访问/打开 ✗
       修改列 ← 下载/新建/创建/保存/修改 ✓   访问/打开 ✗
       访问列 ← 访问/打开/看过 ✓             下载/新建/修改 ✗
     `下载` 同时存在于创建与修改两列的理由: 文件落到本机那一刻两列同刻, 那是 `最近3天下载的`
     最常见的落点 (默认档就是 ModTime), 在这里按字面归"创建"会把用户原话判死 (2026-10-19 实测)。
     `打开/访问` **不落**修改列 —— 只看不改就不会动 mtime, 认成修改等于替用户放宽条件。 */
static const struct { const wchar_t* w; int kind; } XJS_W_VERB[] = {
    /* kind: 1=创建/落地  2=修改/保存  3=访问/打开 */
    /* V好 完成体必须排在裸动词之前 (表序取第一个命中): `昨天下载好的电影` 若被 `下载`
       先吃就剩 `好的…` 谁也不认 (2026-10-24 语料) */
    { L"下载好", 1 }, { L"下载", 1 }, { L"新建", 1 }, { L"新增", 1 }, { L"创建", 1 }, { L"建立", 1 }, { L"生成", 1 },
    /* 拍摄/录音/扫描/导出/导入/打印 = 文件在本机落地 (创建列); 与 xjs_nl_ai.cpp 的
       XJS_AI_TIME_VERBS 必须同步 —— 那边定列, 这边验语义, 缺一边整句就回空 */
    /* `出去拍的照片` / `出去录的视频` (2026-10-24 语料): `出去` 是动词前的方式状语
       ("出去玩拍的那族"), 光收 拍/录 时 `出去` 没人吃 → 整句红字。表序取第一个命中:
       出去拍摄 必须排在 拍摄 之前 (不然 `出去拍摄的照片` 被拍摄先吃剩 `出去` 没人收) */
    { L"出去拍摄", 1 }, { L"出去拍照", 1 }, { L"出去录制", 1 }, { L"出去录像", 1 },
    { L"出去拍", 1 }, { L"出去录", 1 },
    /* V好 补齐拍摄/录制/扫描/截图 四族 (`昨天拍好的照片` 曾红而 `昨天下好的电影` 绿 ——
       单字闸放行集没有 `好`, 没有 X好 整词就没人接; 与 AI 侧同轮同步) */
    { L"拍摄好", 1 }, { L"拍好", 1 },
    { L"拍摄", 1 }, { L"拍照", 1 }, { L"拍", 1 },
    /* 截图/截屏（v2 普查 271 形状报 `截的`）—— 与 拍/扫描 同族"落地即创建"，
       **必须与 XJS_AI_TIME_VERBS 同步**。裸 `截` 撤掉：实锤把 `视频剪辑文件` 打断
       （时间档在 `剪辑` 中间认出 截 → 格式分组词读法丢失，2026-11-04 探针）。
       `3月15日截的` 这类省写要接得先把"截"的单字切分歧义闸做出来，另开一轮。
       V好 完成体排在裸动词前 (本表按表序取第一个命中, 不是最长匹配) —— `截图好/截屏好/截好`
       曾排在 截图/截屏 之后整排是死条目, `昨天截图好的图片` 整句红 (2026-11-07 对账修) */
    { L"截图好", 1 }, { L"截屏好", 1 }, { L"截好", 1 },
    { L"截图", 1 }, { L"截屏", 1 },
    { L"录制好", 1 }, { L"录像好", 1 }, { L"录好", 1 },
    { L"录制", 1 }, { L"录像", 1 }, { L"录", 1 },
    { L"扫描好", 1 }, { L"扫好", 1 },
    { L"扫描", 1 }, { L"导出", 1 }, { L"导入", 1 }, { L"打印好", 1 }, { L"打印", 1 },
    /* `昨天扫的合同` 的裸 `扫` = 扫描 的省写 (单字闸 `的|了|过` 挡住 `扫码/扫一扫`);
       `倒进来/导进来` 与 搬进来 同族 (2026-10-25 语料, 与 AI 侧同轮) */
    { L"扫", 1 },
    { L"保存到本地", 1 }, { L"拷进来", 1 }, { L"拷贝进来", 1 }, { L"复制进来", 1 }, { L"移进来", 1 }, { L"搬进来", 1 },
    { L"倒进来", 1 }, { L"导进来", 1 },
    /* 与 XJS_AI_TIME_VERBS 同轮补: `弄进来`/`搬过来` 同族; `备份`/`压缩` = 动作产物落地 (创建列)。
       V好 排在裸动词前 (死条目教训同上): `压缩好/备份好` 曾排在 压缩/备份 之后,
       `昨天压缩好的文件` 整句红 (2026-11-07 对账修); `同步过来/同步进来` 同理
       (裸 `同步` 在前把它们啃死), `恢复出来` 同理 —— 三个整词都曾永远轮不到 */
    { L"弄进来", 1 }, { L"搬过来", 1 },
    { L"压缩好", 1 }, { L"备份好", 1 }, { L"压缩", 1 }, { L"备份", 1 },
    { L"同步过来", 1 }, { L"同步进来", 1 }, { L"同步", 1 }, { L"恢复出来", 1 }, { L"恢复", 1 },
    /* 2026-10-30 十万句语料 d02 动词池对账后入表 (两表同步): 落本机那一刻 = 创建列。
       推翻 2026-10-20 "安装/解压 故意不在两表" 的旧口径 —— 语料把 `上周解压的压缩包`/
       `昨天安装的驱动`/`最近同步的文件` 当常见说法生成, 且三列语义都成立 (落地=创建)。
       不收的: 上传/发送/发/传/拉 (离开本机), 移动/删除/清理/重命名/卸载/刻录 (三列都不动) */
    { L"转存", 1 }, { L"打包", 1 }, { L"转换", 1 }, { L"合并", 1 }, { L"拆分", 1 },
    { L"解压", 1 }, { L"安装", 1 }, { L"接收", 1 }, { L"同步", 1 }, { L"剪辑", 1 }, { L"翻译", 1 },
    { L"加密", 2 }, { L"排版", 2 }, { L"配音", 2 },
    /* `昨天复制的照片` / `上周拷贝的资料` = 落本机那一刻 (创建列; 2026-10-30 十万句语料
       d09 `映射盘里没复制完的合照` 一族, 两表同步老规矩) */
    { L"复制", 1 }, { L"拷贝", 1 },
    { L"修改", 2 }, { L"编辑", 2 }, { L"改动", 2 }, { L"更改", 2 }, { L"更新", 2 }, { L"保存", 2 },
    { L"处理", 2 }, { L"导", 1 },
    /* `整理好` 必须排在 `整理` 之前 —— XJS_W_VERB 按表序取**第一个**命中 (不是最长),
       `上礼拜整理好的文件夹` 的 `整理` 先吃就剩 `好的、…` (2026-10-24 语料)。
       AI 侧那张表是"最长命中"扫描, 两边判据不同, 加词时别想当然 */
    { L"整理好", 2 }, { L"收拾好", 2 }, { L"整理", 2 },
    { L"改过", 2 }, { L"动过", 2 },
    /* 第十七轮真实语料: `上个月归档的项目文件` 的 `归档` 曾被格式分组抢成"压缩包" (EXT 假条件);
       `搬运/录入/批注/签署` 与 拷进来/整理 同族。`上传/刻录/收藏` 不收 —— 那三个动作不落本机
       三列 (口径: 未列动词一律不猜)。`同步过来/恢复出来` 只收带方向补语的整词 (裸 `同步/恢复`
       方向不明) */
    { L"归档", 2 }, { L"搬运", 1 }, { L"录入", 1 }, { L"批注", 2 }, { L"签署", 2 }, { L"签", 2 },
    /* `签` = 签署 的单字省写 (2026-10-24 语料 `列出今年签的合同`); 单字闸放行 `签的`,
       `签名/签到` 的 `签` 后面不是助词仍被闸住 */
    /* `收到` = 邮件/文件接到本机那一刻 (落地, 创建列); 裸 `收` 仍不收 (收发方向不明) */
    { L"收到", 1 },
    /* `新导入` 在 导入 之后排也没事 (匹配起点是 `新`, 导入 吃不到它); 裸 `恢复`/`同步`
       已提到各自整词前 (见 550 行那批), 这里不再重复登记 */
    { L"新导入", 1 },
    /* 口语单字动词 (2026-10-23 真实语料: `昨天改的` / `昨天下的` / `昨天存的` 全族红字, 而同义的
       `昨天修改的` / `昨天下载的` / `昨天保存的` 全绿 —— 一个字的省写决定成败)。
       单字必须排在同族长词**之后** (XjsTsVerbMod 按表序取第一个命中, `下载` 先于 `下`)。
       `发`/`收` 有条件不收: 发出去/收进来都不落本机三列, 按"未列动词一律不猜"处理 */
    { L"改", 2 }, { L"弄", 2 }, { L"搞", 2 }, { L"写", 2 }, { L"存", 2 },
    { L"下", 1 }, { L"建", 1 }, { L"做", 1 }, { L"拷", 1 },
    /* 第十七轮再补的单字 (`昨天开的发票` / `印的合同` / `编的文档` / `抄的笔记` / `画的图`):
       开=开票/开会 (产出), 印=打印, 编=编辑, 抄=誊抄/拷贝, 画=绘制 —— 都是产出或改动。
       单字闸 (`的|了|过`) 同样适用: `开放/开始/离开/计划` 的首字都接不上这三个助词 */
    { L"开", 1 }, { L"印", 1 }, { L"编", 2 }, { L"抄", 1 }, { L"画", 1 },
    /* 单字+完成体 `好` (`下好/改好/存好`): 收成整词而不是把 `好` 加进单字闸 —— 那会连
       `找一下好的电影` 的 `下好` 一起吃 (2026-10-23 权衡); 整词只在这四个组合里成立 */
    { L"下好", 1 }, { L"改好", 2 }, { L"存好", 2 }, { L"弄好", 2 }, { L"搞好", 2 },
    { L"写好", 2 }, { L"做好", 1 }, { L"建好", 1 }, { L"拷好", 1 }, { L"导好", 1 },
    { L"开好", 1 }, { L"印好", 1 }, { L"编好", 2 }, { L"抄好", 1 }, { L"画好", 1 },
    { L"访问", 3 }, { L"打开", 3 }, { L"看过", 3 }, { L"读过", 3 }, { L"用过", 3 },
    { L"播放", 3 }, { L"听过", 3 }, { L"收听", 3 }, { L"听", 3 },
    /* 截图好/截屏好/截好 与 压缩好/备份好 已提到各自裸动词前 (见上面那两批); 截图/截屏
       在 539 行登记过, 不重复 */
    /* 口语捞取/整理动词 + 发来 (2026-10-31 百万句语料): 与 xjs_nl_ai.cpp 的
       XJS_AI_TIME_VERBS 同轮同步 —— 那边定列, 这边验语义, 缺一边整句就回空 */
    { L"捞", 1 }, { L"拎", 1 }, { L"拽", 1 }, { L"抠", 1 }, { L"拾掇", 1 },
    { L"归置", 1 }, { L"张罗", 1 }, { L"拣", 1 }, { L"扒", 1 }, { L"整", 1 },
    { L"发来", 1 },
    /* 裸 `截` = 截图的省写, 与 xjs_nl_ai.cpp 的 XJS_AI_TIME_VERBS 同轮同步 (那边定列, 这边验语义)。
       必须排在 `截图/截屏` **之后** —— 这张表按表序取第一个命中, 不是最长匹配。
       切分歧义 (拦截的/半截的) 由下面单字闸的前置字黑名单挡 */
    { L"截", 1 },
};
/* 列 → 语义类别 (1/2/3 同上; 0 = 这列不吃语义修饰词 —— 列名不是三条时间列之一) */
static int XjsTsColKind(const char* col) {
    if (!col) return 0;
    if (_stricmp(col, "CreateTime") == 0) return 1;
    if (_stricmp(col, "ModTime") == 0) return 2;
    if (_stricmp(col, "AccessTime") == 0) return 3;
    return 0;
}
/* 冲突判据: 1 = 这个词与这一列说的不是一回事。
   口径来源是"这个动作会同时改哪一列", 不是"字面像不像":
   · `下载` = 文件落到本机, 那一刻 CreateTime 与 ModTime **同刻** (刚写出来的文件两列相等),
     所以它对创建列/修改列都成立 —— 唯一的死路是访问列。用户原句 `最近3天下载的` 落在默认的
     ModTime 档上, 这里若按字面归"创建"就会把整句判死 (2026-10-19 实测)。
   · `新建/创建` 只保证创建列; 修改列上文件可能被改过很多次, 两者常不相等 → 不拼。
   · `修改/保存` 只保证修改列; 创建列上"保存"于刚拿到的文件常同刻, 故保存对创建列放行,
     而"修改"对创建列仍放行 (用户拿"最近3天修改的"在创建档上说的就是"这三天里动过的"),
     早前那一版对这两对都设了闸, 反而把最常见说法全判死了。 */
static bool XjsTsVerbClash(int kind, int colKind) {
    switch (colKind) {
        case 3:  return kind == 1 || kind == 2;      /* 访问时间列: 下载/新建/修改 都对不上 */
        case 2:  return kind == 3;                   /* 修改时间列: 落地(下载/新建)与改动都落在这里, 但"打开"不落 */
        case 1:  return kind == 3;                   /* 创建时间列: 访问 ≠ 创建 */
    }
    return true;                                     /* 非时间列 (理论走不到) = 一律不拼 */
}
/* 吃掉窗口后面的语义修饰词: [的] 动词 [的] [文件|东西|条目]? [过|了]?   回 0 = 这里没有。
   回 -1 = 有词但与列语义冲突 (调用方据此整条回读不懂); 回 1 = 吃掉且相容 */
static int XjsTsVerbMod(XjsTc& c, int colKind) {
    if (!colKind) return 0;
    const size_t save = c.i;
    XjsTcVerbLead(c);
    /* 句中主语 (`昨天我下载的视频` / `春节前几天老婆买的东西`): 说的是"谁做的", 不参与取值。
       表与句首剥离同一份 (XjsNlPossAt); 剥完接不上动词表时下面一律吐回 save, 不改变原判 */
    c.i += XjsNlPossAt(c.s, c.n, c.i);
    /* 来源状语 (`前天从相机里导出来的照片` / `从微信里保存的文件`): "从X里"交代来源,
       不参与取值 —— 不剥的话动词表够不着 (`导出` 在 `从相机里` 后面), 整句红字。
       **白名单只收明确不是本机目录的来源**: `从下载里`/`从D盘里` 是真位置 (剥了丢路径),
       日期那种 `从3月到5月` 也走不到这里 (动词段在日期之后) */
    if (c.i < c.n && c.s[c.i] == L'从') {
        static const wchar_t* const FROM[] = {
            L"相机", L"摄像机", L"手机相册", L"微信", L"QQ", L"网盘", L"云端", L"邮箱",
            L"邮件", L"聊天记录", L"浏览器", L"剪贴板", L"备忘录", NULL };
        for (const auto* f = FROM; *f; f++) {
            const size_t fn = wcslen(*f);
            if (c.n - c.i < fn + 2 || _wcsnicmp(c.s + c.i + 1, *f, fn) != 0) continue;
            const wchar_t tail = c.s[c.i + 1 + fn];
            if (tail == L'里' || tail == L'中' || tail == L'内') { c.i += fn + 2; break; }
        }
    }
    int kind = 0;
    /* "在/从 + 容器 + (里|中|内|上|的)? + 动词" 的中置位置语 (`帮我把上礼拜在旧电脑上存的
       合同` / `昨天在这台电脑备份的方案` / `大前天在下载文件夹里整理过的资料`): 时间窗后面
       夹着"在哪儿做的", 之前整族红字 (2026-10-24 记缺口 "时间 + 在 + 容器 + 动词";
       2026-10-30 十万句语料 d01/d07 大批超时与红字都是这个形状)。做法 = 从 在/从 起
       逐个候选切点 (里|中|内|上|的) 试探: 切点后真站着动词表里的词才消费 —— 量不出
       一字不动, 零回归。`在` 本身可能是真介词(`在C盘里的`), 所以**必须有动词兜底**才剥 */
    if (c.i < c.n && (c.s[c.i] == L'在' || c.s[c.i] == L'从')) {
        auto verbAt = [&](size_t pos, size_t* wlen) -> int {
            for (const auto& v : XJS_W_VERB) {
                const size_t vn = wcslen(v.w);
                if (pos + vn > c.n || _wcsnicmp(c.s + pos, v.w, vn) != 0) continue;
                if (vn == 1) {
                    const size_t nx = pos + 1;
                    if (nx >= c.n) continue;
                    const wchar_t ch = c.s[nx];
                    if (ch != L'的' && ch != L'了' && ch != L'过' && ch != L'完' &&
                        ch != L'出' && ch != L'进' && ch != L'回' && ch != L'上' && ch != L'起' &&
                        ch != L'来')
                        continue;
                }
                *wlen = vn;
                return v.kind;
            }
            return 0;
        };
        const size_t lim = (c.i + 13 < c.n) ? c.i + 13 : c.n;
        for (size_t j = c.i + 1; j < lim; j++) {
            const wchar_t ch = c.s[j];
            if (ch != L'里' && ch != L'中' && ch != L'内' && ch != L'上' && ch != L'的') continue;
            size_t k = j + 1;
            size_t vlen = 0;
            int kk = verbAt(k, &vlen);
            if (!kk && k < c.n && c.s[k] == L'的') { k++; vlen = 0; kk = verbAt(k, &vlen); }
            if (kk) { c.i = k + vlen; kind = kk; break; }   /* 动词连同容器一起消费 (主循环会跳过) */
        }
    }
    /* 动词前的修饰字 (`今年新签的合同` / `上周刚改的方案` / `去年重新拍的证件照`):
       新/刚/重/补/预/曾/才 + (重)新 打头时先量一下后面是不是真站着动词表里的词,
       是才消费修饰字 —— 量不出就原样吐回, 零回归 (2026-10-30 十万句语料: `新签的合同`
       整族红字, 时间窗找得到而动词被 `新` 挡住) */
    static const wchar_t* const PREMOD1[] = { L"重新", L"新", L"刚", L"重", L"补", L"预", L"曾", L"才", NULL };
    for (const wchar_t* const* m = PREMOD1; *m && !kind; m++) {
        const size_t mn = wcslen(*m);
        if (c.i + mn >= c.n || _wcsnicmp(c.s + c.i, *m, mn) != 0) continue;
        const size_t saveM = c.i;
        c.i += mn;
        int k2 = 0;
        for (const auto& v : XJS_W_VERB) {
            if (!XjsTcPeek(c, v.w)) continue;
            if (wcslen(v.w) == 1) {
                const size_t nx = c.i + 1;
                if (nx >= c.n) continue;
                const wchar_t ch = c.s[nx];
                if (ch != L'的' && ch != L'了' && ch != L'过' && ch != L'完' &&
                    ch != L'出' && ch != L'进' && ch != L'回' && ch != L'上' && ch != L'起' &&
                    ch != L'来')
                    continue;
            }
            XjsTcAt(c, v.w);                     /* 与主循环同口径: 修饰字连同动词一起消费 */
            k2 = v.kind;
            break;
        }
        if (k2) { kind = k2; break; }
        c.i = saveM;
    }
    for (const auto& v : XJS_W_VERB) {
        if (kind) break;
        if (!XjsTcPeek(c, v.w)) continue;
        /* 单字动词 (`下`/`改`/`存`…) 必须紧跟 `的|了|过` **或方向补语/完成体的头一个字** 才算:
           否则 `一个月以下` 的 `下`、`三小时以下` 的 `下` 会被读成"下载", 整条时间条件被翻到
           创建列 (2026-10-23 回归实锤 `一个月以下` 由 MTIME 变 CTIME); `昨天录完的视频` 的
           `录` 紧跟补语 `完`, 不放行就整句红字 (2026-10-24 语料, 与 AI 侧同一张闸集)。
           `下载/修改/保存` 这类长词不受这条约束 */
        if (wcslen(v.w) == 1) {
            const size_t nx = c.i + 1;
            if (nx >= c.n) continue;
            /* 单字 `截` 的前置字黑名单: `拦截的` / `半截的` / `阻截的` / `堵截的` 不是截图
               (与 AI 侧同一条闸) */
            if (v.w[0] == L'截' && c.i > 0 &&
                (c.s[c.i - 1] == L'拦' || c.s[c.i - 1] == L'半' ||
                 c.s[c.i - 1] == L'阻' || c.s[c.i - 1] == L'堵'))
                continue;
            const wchar_t ch = c.s[nx];
            if (ch != L'的' && ch != L'了' && ch != L'过' && ch != L'完' &&
                ch != L'出' && ch != L'进' && ch != L'回' && ch != L'上' && ch != L'起' &&
                ch != L'来')
                continue;
        }
        XjsTcAt(c, v.w);
        kind = v.kind;
        break;
    }
    if (!kind) {
        /* `最近3天的文件` / `最近3天里的东西` = 纯对象名词, 没有动词也无所谓列冲突 */
        const size_t s0 = c.i;
        XjsTcFiller(c);
        if (XjsTcAt(c, L"文件") || XjsTcAt(c, L"东西") || XjsTcAt(c, L"条目") ||
            XjsTcAt(c, L"项") || XjsTcAt(c, L"资料") || XjsTcAt(c, L"文件们")) return 1;
        c.i = save;
        (void)s0;
        return 0;
    }
    for (;;) {                                       /* 动词后允许 的/过/了 与空宾语, 反复收 (顺序随意) */
        const size_t s2 = c.i;
        XjsTcFiller(c);
        /* 方向补语 (`昨天打印出来的说明书` / `搬运过来的资料`): 动词落地后的"从哪到哪"不参与
           取值, 不收的话残段 `出来的说明书` 没人认、整句红字。**复合词必须排在单字 `过` 之前**
           —— `过` 先吃掉 `过来` 的头一个字, 剩 `来` 就没人收了 (2026-10-24 语料实锤)。
           单字 `进/出/上/下` 不收 —— 那会啃掉真宾语; `来/完` 只在动词后这一格收 */
        if (XjsTcAt(c, L"出来") || XjsTcAt(c, L"进来") || XjsTcAt(c, L"过来") ||
            XjsTcAt(c, L"出去") || XjsTcAt(c, L"进去") || XjsTcAt(c, L"起来") ||
            XjsTcAt(c, L"回来") || XjsTcAt(c, L"过去") || XjsTcAt(c, L"上来") ||
            XjsTcAt(c, L"上去") || XjsTcAt(c, L"完")) continue;
        if (XjsTcAt(c, L"过") || XjsTcAt(c, L"了") || XjsTcAt(c, L"的") || XjsTcAt(c, L"来") ||
            XjsTcAt(c, L"文件") || XjsTcAt(c, L"东西") || XjsTcAt(c, L"条目") || XjsTcAt(c, L"项")) continue;
        c.i = s2;
        break;
    }
    if (XjsTsVerbClash(kind, colKind)) { c.i = save; return -1; }
    return 1;
}
static bool XjsTsDate(XjsTc& c, XjsTWin* w);                    /* 前置声明 (月内段要回推日期窗口) */
static bool XjsTsDateParts(XjsTc& c, XjsTWin* w);               /* 同上, 但不含"临近"前导 (XjsTsApproach 用它免得递归) */
static bool XjsTsNumDate(XjsTc& c, XjsTWin* w);                 /* 前置声明 (年段后面接 8月/8月15日) */
static bool XjsTsHoliday(XjsTc& c, XjsTWin* w);                 /* 前置声明 (年段后面接 国庆 / 去年春节) */
static bool XjsTsQuarter(XjsTc& c, XjsTWin* w);                 /* 前置声明 (年段后面接 上季度) */
static bool XjsTsEnglish(XjsTc& c, XjsTWin* w);                 /* 前置声明 (英文写法, 见函数头注) */
static bool XjsTsSeason(XjsTc& c, XjsTWin* w);                  /* 前置声明 (年段后面接 冬天/春天) */
static bool XjsTsZodiac(XjsTc& c, XjsTWin* w);                  /* 前置声明 (生肖年, 见函数头注) */

/* 时段词表: lo..hi = 该段钟点区间 (hi=24 即到当日末, hi=25 = 次日一点 —— 只有子时这种跨天的时辰用),
   pm = 紧跟的裸数字按下午/晚上算 (下午3点=15:00)。中英·传统时辰同表, 按最长匹配取词 (加词不用管顺序) */
static const struct { const wchar_t* w; int lo, hi, pm; } XJS_MERS[] = {
    { L"凌晨", 0, 6, 0 }, { L"半夜", 0, 6, 0 }, { L"下半夜", 0, 6, 0 }, { L"后半夜", 0, 6, 0 },
    { L"清晨", 5, 8, 0 }, { L"清早", 5, 8, 0 }, { L"一大早", 5, 8, 0 }, { L"大清早", 5, 8, 0 },
    { L"一清早", 5, 8, 0 }, { L"一大清早", 5, 8, 0 }, { L"一早", 6, 9, 0 }, { L"大早上", 6, 9, 0 },
    { L"破晓", 4, 7, 0 }, { L"拂晓", 4, 7, 0 }, { L"黎明", 4, 7, 0 }, { L"天亮", 5, 7, 0 },
    { L"天明", 4, 7, 0 }, { L"日出", 5, 7, 0 }, { L"早晨", 6, 9, 0 }, { L"早上", 6, 9, 0 },
    { L"白天", 6, 18, 1 }, { L"大白天", 6, 18, 1 }, { L"半晌", 9, 11, 0 }, { L"前半晌", 9, 11, 0 },
    { L"后半晌", 14, 17, 0 },
    { L"上午", 6, 12, 0 }, { L"中午", 11, 13, 1 }, { L"大中午", 11, 13, 1 }, { L"正午", 11, 13, 1 }, { L"晌午", 11, 13, 1 },
    /* 生活节奏说法 (2026-10-22 穷举: `午饭时间下载的` / `下班后的截图` 整族读不懂):
       窗口取同族既有那一段 —— 午饭 = 中午那一格, 上班 = 工作日 9 点到 18 点, 下班后 = 18 点起 */
    { L"午饭时间", 11, 13, 0 }, { L"吃午饭", 11, 13, 0 }, { L"午饭", 11, 13, 0 },
    { L"午餐时间", 11, 13, 0 }, { L"午餐", 11, 13, 0 }, { L"中午饭", 11, 13, 0 },
    { L"上班时间", 9, 18, 0 }, { L"工作时间", 9, 18, 0 }, { L"上班", 9, 18, 0 },
    { L"下班后", 18, 24, 0 }, { L"下班以后", 18, 24, 0 }, { L"下班", 18, 24, 0 },
    { L"午时", 11, 13, 1 }, { L"noon", 11, 13, 1 }, { L"下午", 12, 18, 1 }, { L"午后", 12, 18, 1 },
    /* `半下午改的文档` 的 半X = "那一晌"的口语 (与 大X 系同族, 2026-10-25 语料);
       窗口就取那一段 (不猜更窄的"正中间") */
    { L"半上午", 6, 12, 0 }, { L"半下午", 12, 18, 1 }, { L"半晚上", 18, 24, 1 },
    { L"未时", 13, 15, 1 }, { L"afternoon", 12, 18, 1 }, { L"傍晚", 17, 19, 1 }, { L"傍晚时分", 17, 19, 1 },
    { L"黄昏", 17, 19, 1 }, { L"黄昏时分", 17, 19, 1 }, { L"日落", 17, 19, 1 }, { L"天黑", 18, 20, 1 },
    { L"申时", 15, 17, 1 },
    { L"酉时", 17, 19, 1 }, { L"晚上", 18, 24, 1 }, { L"大晚上", 18, 24, 1 }, { L"夜里", 20, 24, 1 },
    { L"夜间", 20, 24, 1 }, { L"入夜", 18, 24, 1 }, { L"夜晚", 18, 24, 1 }, { L"深夜", 22, 24, 1 },
    { L"上半夜", 18, 24, 1 }, { L"戌时", 19, 21, 1 }, { L"亥时", 21, 23, 1 }, { L"午夜", 23, 24, 1 },
    { L"深更半夜", 23, 24, 1 }, { L"三更半夜", 23, 24, 1 }, { L"大半夜", 0, 6, 0 },
    { L"子时", 23, 25, 1 }, { L"丑时", 1, 3, 0 }, { L"寅时", 3, 5, 0 },
    { L"卯时", 5, 7, 0 }, { L"辰时", 7, 9, 0 }, { L"巳时", 9, 11, 0 },
    { L"evening", 18, 24, 1 }, { L"night", 20, 24, 1 }, { L"morning", 6, 12, 0 }, { L"midnight", 23, 24, 1 },
};
static bool XjsTsMeridiem(XjsTc& c, int* lo, int* hi, int* pm) {
    const int best = XjsTsLongest(c, XJS_MERS, XJS_N(XJS_MERS));
    if (best < 0) return false;
    *lo = XJS_MERS[best].lo; *hi = XJS_MERS[best].hi; *pm = XJS_MERS[best].pm;
    c.i += wcslen(XJS_MERS[best].w);
    return true;
}
/* 一个钟点 = [差N分/刻] 数字 + (点|时|点钟|:|：) 或 (am|pm|a.m|p.m|oclock)
            + (半 | 一刻 | 三刻 | MM分 | :MM | 裸MM); 分钟缺省回 -1 (只给点 = 一小时宽)。
   24点 = 次日零点、差十分零点 = 前一天 23:50 (都由 XjsTmAt 归一);
   英文 am/pm 在这里就换成 24 小时制 (12am=0点、12pm=12点), 中文时段的换算仍归调用方 (它才知道"下午3点") */
static bool XjsTsClock(XjsTc& c, int* hour, int* minute) {
    const size_t save = c.i;
    int diff = 0;
    if (XjsTcAt(c, L"差")) {                                      /* 差五分三点 = 2:55 · 差一刻三点 = 2:45 */
        if (XjsTcAt(c, L"一刻") || XjsTcAt(c, L"一刻钟")) { XjsTcAt(c, L"钟"); diff = 15; }
        else if (XjsTcAt(c, L"三刻") || XjsTcAt(c, L"三刻钟")) { XjsTcAt(c, L"钟"); diff = 45; }
        else if (XjsTcAt(c, L"两刻") || XjsTcAt(c, L"二刻")) { XjsTcAt(c, L"钟"); diff = 30; }   /* 半刻 = 7.5 分, 分钟精度下只能拍一个整数, 不收 */
        else {
            int v = 0;
            const size_t qb = c.i;
            /* `差1刻` = 一刻 的阿拉伯写法 (与 `3点1刻` 同族, 2026-10-29 补)。
               数字被这一支消费过但条件不成立时必须**归位**再试 差N分 —— `差五分三点`
               曾因此整句读不懂 (五 被啃掉, 分 后面接不上数字) */
            if (XjsTcNum(c, &v) && v >= 1 && v <= 3 && XjsTcAt(c, L"刻")) { XjsTcAt(c, L"钟"); diff = v * 15; }
            else {
                c.i = qb;
                if (XjsTcNum(c, &v) && v <= 59 && (XjsTcAt(c, L"分钟") || XjsTcAt(c, L"分"))) diff = v;
            }
        }
        if (!diff) { c.i = save; return false; }                  /* "差"后面接不出量 = 不是钟点 */
        XjsTcFiller(c);
        if (!XjsTcAt(c, L"到")) XjsTcAt(c, L"至");                 /* 差一刻到三点 / 差十分至三点 */
        XjsTcFiller(c);
    }
    int h = 0;
    if (!XjsTcNum(c, &h)) { c.i = save; return false; }
    const bool colon = XjsTcAt(c, L":") || XjsTcAt(c, L"：");
    const bool cn = colon || XjsTcAt(c, L"点钟") || XjsTcAt(c, L"点") || XjsTcAt(c, L"时");
    if (XjsTcAt(c, L"整点")) { }                                 /* 3点整点 = 3:00 */
    else if (!(c.i + 1 < c.n && c.s[c.i] == L'整' && c.s[c.i + 1] == L'理'))
        XjsTcAt(c, L"整");       /* 3点整 = 3:00 (`整天/整年` 在各自段里先判, 不会被这里吃掉)。
                                    `五点整理的教案` 的 整 让位给动词 整理 —— 贪吃会把整句
                                    切成 五点整+理 读不懂 (2026-10-31 线上场景集实锤;
                                    动词两表的 整 族只有 整理/整理好, 闸就收这么宽) */
    int mi = -1;
    if (XjsTcAt(c, L"半")) { XjsTcAt(c, L"钟"); mi = 30; }        /* 三点半钟 */
    else if (XjsTcAt(c, L"一刻")) { XjsTcAt(c, L"钟"); mi = 15; }
    else if (XjsTcAt(c, L"三刻")) { XjsTcAt(c, L"钟"); mi = 45; }
    else {
        const size_t b = c.i;
        int mv = 0;
        /* `9点零5分` / `三点零五分`: 分钟位的 `零` 是占位读法 (零五=5、零5=5)。共享的
           XjsTcNum 把 `零五` 按"纯数字连写无位权"拒掉、`零5` 混写也读不出 → 整句红。
           分钟位特判: 先吞一个 `零` 再读数, 读不出归位走原路 (2026-11-13 审计;
           XjsTcNum 本身不动 —— `二零二六` 年份写法依旧不收) */
        bool got = false;
        if (c.i < c.n && c.s[c.i] == L'零') {
            const size_t zb = c.i;
            c.i++;
            got = XjsTcNum(c, &mv) && mv <= 59;
            if (!got) { c.i = zb; mv = 0; }
        }
        if (!got) got = XjsTcNum(c, &mv) && mv <= 59;
        if (got) {
            /* `3点1刻` = 3:15 —— 裸数字 + 刻 与 一刻/三刻 同族 (阿拉伯写法曾把 1 当 1 分钟、
               `刻` 残留没人认整句红, 2026-10-29 补) */
            if (mv >= 1 && mv <= 3 && c.i < c.n && c.s[c.i] == L'刻') {
                c.i++; XjsTcAt(c, L"钟"); mi = mv * 15;
            } else {
            /* 分钟三种写法: `15:30` (冒号后必是分钟) · `20分/20分钟` · 裸接 (`3点30` = 3:30)。
               裸接要排除后面还跟着 点/时/半 的情形 —— 那是第二个钟点 (`3点5点`), 不是分钟 */
            const bool unit = colon || XjsTcAt(c, L"分钟") || XjsTcAt(c, L"分");
            const bool bare = c.i >= c.n || (c.s[c.i] != L'点' && c.s[c.i] != L'时' && c.s[c.i] != L'半'
                                             && c.s[c.i] != L'一' && c.s[c.i] != L'三');
            if (unit || bare) mi = mv;
            else c.i = b;
            }
        } else c.i = b;
    }
    /* 秒: `15:30:20` / `3点15分30秒` —— 窗口精度只有分钟, 秒只消费不改窗口 */
    {
        const size_t sb = c.i;
        bool got = false;
        if (c.i < c.n && (c.s[c.i] == L':' || c.s[c.i] == L'：')) {
            const size_t q = c.i++;
            int sv = 0;
            if (XjsTcNum(c, &sv) && sv <= 59) got = true; else c.i = q;
        } else {
            int sv = 0;
            if (XjsTcNum(c, &sv) && sv <= 59 && (XjsTcAt(c, L"秒钟") || XjsTcAt(c, L"秒"))) got = true;
            else c.i = sb;
        }
        (void)got;
    }
    /* 后置偏移: `三点过五分` / `三点差五分` / `三点缺五分` / `三点还差五分` */
    {
        const size_t pb = c.i;
        bool after = false, before = false;
        if (XjsTcAt(c, L"过")) after = true;
        else if (XjsTcAt(c, L"还差") || XjsTcAt(c, L"差") || XjsTcAt(c, L"缺")) before = true;
        if (after || before) {
            int v = 0;
            bool ok = false;
            if (XjsTcAt(c, L"一刻")) { v = 15; XjsTcAt(c, L"钟"); ok = true; }
            else if (XjsTcAt(c, L"三刻")) { v = 45; XjsTcAt(c, L"钟"); ok = true; }
            else if (XjsTcNum(c, &v) && v <= 59 && (XjsTcAt(c, L"分钟") || XjsTcAt(c, L"分"))) ok = true;
            if (ok) {
                mi = (mi < 0 ? 0 : mi) + (after ? v : -v);
                while (mi < 0) { mi += 60; h--; }
                while (mi >= 60) { mi -= 60; h++; }
            } else c.i = pb;
        } else c.i = pb;
    }
    int pm = -1;
    bool oclock = false;
    const size_t b2 = c.i;
    XjsTcFiller(c);                                              /* `3 pm` 中间的空格 */
    if (XjsTcAt(c, L"pm") || XjsTcAt(c, L"p.m")) pm = 1;
    else if (XjsTcAt(c, L"am") || XjsTcAt(c, L"a.m")) pm = 0;
    else if (XjsTcAt(c, L"oclock")) oclock = true;
    else c.i = b2;
    if (!cn && pm < 0 && !oclock) { c.i = save; return false; }  /* 裸数字后面没单位 = 不是钟点 */
    if (h > 24 || mi > 59) { c.i = save; return false; }         /* 24点 = 次日零点, 由 XjsTmAt 归一 */
    if (pm == 1 && h >= 1 && h <= 11) h += 12;
    if (pm == 0 && h == 12) h = 0;
    if (diff) {                                                  /* 差X分/刻 = 从这个钟点往回退 (可借位到前一天) */
        mi = (mi < 0 ? 0 : mi) - diff;
        while (mi < 0) { mi += 60; h--; }
    }
    if (h < -1 || h > 24) { c.i = save; return false; }
    *hour = h; *minute = mi;
    return true;
}
static bool XjsTsRangeWord(XjsTc& c) {
    /* 长破折号与日期侧 XJS_W_RANGE 同表 (钟点区间缺它时 `下午3点—5点` 红, 2026-10-29 补) */
    if (XjsTcAt(c, L"到") || XjsTcAt(c, L"至") || XjsTcAt(c, L"-") || XjsTcAt(c, L"~") || XjsTcAt(c, L"～") ||
        XjsTcAt(c, L"—")) return true;
    /* 英文的 to/until 要带尾空格 (成词) —— 裸 `to` 会咬 today; 前导空格无所谓, 调用方先吞过填充词 */
    return XjsTcAt(c, L"to ") || XjsTcAt(c, L"until ");
}

/* ==================== 段解析 ==================== */

/* 日词 → 单日窗口 (口语儿化/方言形一起收; 裸"那天/那日"是回指不是取值, 不在这里 = 读不懂) */
static const struct { const wchar_t* w; int off; } XJS_DAYW[] = {
    { L"大前天", -3 }, { L"大前儿", -3 }, { L"大后天", 3 }, { L"大后儿", 3 }, { L"前天", -2 }, { L"前儿个", -2 },
    { L"前儿", -2 }, { L"前日", -2 }, { L"昨天", -1 }, { L"昨日", -1 },
    /* 儿化/次序写法的三个缺字 (2026-11-04 一亿行普查: `昨个儿导出的` 490 行、`头前儿下的` 318 行、
       `后一日下载的` 484 行全部停在"日词没登记"这一步)。`昨个儿` 与既有 `昨儿个` 同义;
       `头前儿` 是方言里的"前天"(与 `前儿` 同档, -2); `X一日` 是书面次序写法 (`前一日` = 前一天,
       `后一日` = 次日, 与表里 `前日/次日` 同一档); `今个儿` 补上 `今个` 的儿化形。
       不收 `上昨天` `今日子` `昨日子` 这类机器拼出来的怪形 —— 自然口语不这么说 (§7.5) */
    { L"昨个儿", -1 }, { L"头前儿", -2 }, { L"前一日", -1 }, { L"后一日", 1 },
    /* 大前日/大后日/后日 与 前日 同族 (2026-11-11 普查 slice B: `大前日新导入的录音`
       整族红在"日词没登记"; `后日导入的文件` 同病) */
    { L"大前日", -3 }, { L"大后日", 3 }, { L"后日", 1 },
    /* 口语 次序日词: 前一天/后一天/下一天/第二天 (2026-11-11 从盲替换归一表挪来 ——
       裸用窗口不变, 锚点用法 (昨天的前一天 / 春节后第二天) 才能按锚点算) */
    { L"前一天", -1 }, { L"后一天", 1 }, { L"下一天", 1 }, { L"第二天", 1 },
    { L"昨儿个", -1 }, { L"昨儿", -1 }, { L"昨个", -1 }, { L"头一天", -1 }, { L"头天", -1 }, { L"上一天", -1 },
    { L"今天", 0 }, { L"今日", 0 }, { L"当天", 0 }, { L"当日", 0 }, { L"本日", 0 }, { L"今儿个", 0 },
    { L"今儿", 0 }, { L"今个儿", 0 }, { L"今个", 0 }, { L"此刻", 0 }, { L"目前", 0 }, { L"现在", 0 }, { L"明天", 1 },
    { L"明日", 1 }, { L"翌日", 1 }, { L"次日", 1 }, { L"隔天", 1 }, { L"转天", 1 }, { L"来日", 1 },
    { L"明儿个", 1 }, { L"明儿", 1 }, { L"明个", 1 }, { L"后儿个", 2 }, { L"后儿", 2 }, { L"后天", 2 },
    { L"yesterday", -1 }, { L"tomorrow", 1 }, { L"today", 0 },
};
/* 命中就消费那个词并回相对今天的偏移天数 (表里就那几档, 调用方按 ±N 天平移即可) */
static bool XjsTsDayWordScan(XjsTc& c, int* off) {
    const int best = XjsTsLongest(c, XJS_DAYW, XJS_N(XJS_DAYW));
    if (best < 0) return false;
    c.i += wcslen(XJS_DAYW[best].w);
    *off = XJS_DAYW[best].off;
    return true;
}
static bool XjsTsDayWord(XjsTc& c, XjsTWin* w) {
    int off = 0;
    if (!XjsTsDayWordScan(c, &off)) return false;
    const XjsTm d = XjsTmAdd(XjsTmToday(), (LONGLONG)off * XJS_DAY100);
    XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100));
    c.dayWord = true;
    return true;
}

/* 周段: (大)?(这|这个|这一|本|上|上上|上上上|前|下|下下|下下下|后)?(个)?(周|星期|礼拜)
        (一..日|0..7|末|工作日)?  —— 周一为一周始; 多个日号连写 (本周三五) = 取首末跨度 (含中间那些天) */
static bool XjsTsWeek(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    const XjsTm mon0 = XjsTmMonday(XjsTmToday());
    if (XjsTcAt(c, L"工作周") || XjsTcAt(c, L"工作日")) {       /* 裸写 = 本周的工作日 (周一至周五) */
        XjsTwSet(*w, mon0, XjsTmAdd(mon0, 5 * XJS_DAY100));
        return true;
    }
    if (XjsTcAt(c, L"整周") || XjsTcAt(c, L"全周")) {           /* 裸写 = 本周整七天 (与"本月全月"同族) */
        XjsTwSet(*w, mon0, XjsTmAdd(mon0, 7 * XJS_DAY100));
        return true;
    }
    int off = 0;
    bool hasPre = false;                                         /* 有没有写 这/上/下 这类前缀 */
    const bool big = XjsTcAt(c, L"大");                          /* 大上周 = 上上周 (同"大前天"一档) */
    if (XjsTcAt(c, L"当前") || XjsTcAt(c, L"这个") || XjsTcAt(c, L"这一") || XjsTcAt(c, L"这") || XjsTcAt(c, L"本")) { off = 0; hasPre = true; }
    else if (XjsTcAt(c, L"上上上")) { off = -3; hasPre = true; }
    else if (XjsTcAt(c, L"上上")) { off = -2; hasPre = true; }
    /* 同月段: `前一个星期` = 上周, 与 `上一个星期` 同形 (2026-10-23 穷举) */
    else if (XjsTcAt(c, L"上一") || XjsTcAt(c, L"上") || XjsTcAt(c, L"前一") || XjsTcAt(c, L"前")) { off = -1; hasPre = true; }
    else if (XjsTcAt(c, L"下下下")) { off = 3; hasPre = true; }
    else if (XjsTcAt(c, L"下下")) { off = 2; hasPre = true; }
    else if (XjsTcAt(c, L"下一") || XjsTcAt(c, L"下") || XjsTcAt(c, L"后")) { off = 1; hasPre = true; }
    else if (big) { c.i = save; return false; }                  /* 大本周/大这周 不是话, 别硬凑 */
    if (big) { if (!off) { c.i = save; return false; } off += (off < 0 ? -1 : 1); }
    /* 区间右端承左端的周 (`上周三到周五` 的 周五 = 上周五, 不是本周五) */
    const bool prevHasWeek = c.hasWeek;      /* 承左端的前缀要能退回: 下面 星期/礼拜/周 那道闸失败时
                                                只回滚 c.i 会把这半截前缀泄漏给后段 —— `上午10点或周三`
                                                的 `上` 被当周前缀记下, 后段 `周三` 就被读成上周三
                                                (2026-10-29 实测: 静默错日期, 不出红字) */
    const int prevWeekOff = c.weekOff;
    if (!hasPre && c.hasWeek) off = c.weekOff;
    else if (hasPre) { c.weekOff = off; c.hasWeek = true; }
    XjsTcAt(c, L"个");                                           /* 上个星期 / 下个工作日 (月段靠"个月"躲过, 周段得自己吞) */
    XjsTcAt(c, L"一");                                           /* 这一个星期 (星期X 里的"一"在这之后才轮到取值表) */
    const XjsTm mon = XjsTmAdd(mon0, (LONGLONG)off * 7 * XJS_DAY100);
    if (XjsTcAt(c, L"工作日") || XjsTcAt(c, L"工作周")) {          /* 下个工作日 / 上周工作日 (周字可省) */
        XjsTwSet(*w, mon, XjsTmAdd(mon, 5 * XJS_DAY100));
        return true;
    }
    if (!XjsTcAt(c, L"星期") && !XjsTcAt(c, L"礼拜") && !XjsTcAt(c, L"周")) {
        c.i = save; c.hasWeek = prevHasWeek; c.weekOff = prevWeekOff;   /* 游标与周状态一起退回 */
        return false;
    }
    if (XjsTcAt(c, L"工作日")) {                                 /* 上周工作日 */
        XjsTwSet(*w, mon, XjsTmAdd(mon, 5 * XJS_DAY100));
        return true;
    }
    /* `本周初` / `上周初`: 一周的头两天（周一、周二）。 */
    if (XjsTcAt(c, L"初")) {
        XjsTwSet(*w, mon, XjsTmAdd(mon, 2 * XJS_DAY100));
        return true;
    }
    if (XjsTcAt(c, L"末") || XjsTcAt(c, L"周末") || XjsTcAt(c, L"双休日")) {   /* 周末/双休日 = 周六+周日 */
        const XjsTm sat = XjsTmAdd(mon, 5 * XJS_DAY100);
        XjsTwSet(*w, sat, XjsTmAdd(sat, 2 * XJS_DAY100));
        return true;
    }
    /* 周内序数 (`本周最后一天` / `上周第一天`): 月有 最后一天/第一天 (翻日历族), 周没有
       = 同族异命 (2026-11-03 审计)。归一表把 最后一天 自保成 最后1天, 两种写法都收 */
    if (XjsTcAt(c, L"最后1天") || XjsTcAt(c, L"最后一天") || XjsTcAt(c, L"最末一天")) {
        XjsTwSet(*w, XjsTmAdd(mon, 6 * XJS_DAY100), XjsTmAdd(mon, 7 * XJS_DAY100));
        return true;
    }
    if (XjsTcAt(c, L"第一天") || XjsTcAt(c, L"第1天")) {
        XjsTwSet(*w, mon, XjsTmAdd(mon, XJS_DAY100));
        return true;
    }
    /* 周内工作日边界 (`上周最后一个工作日` / `本周第一个工作日`): 周一为一周始,
       最后一个工作日按周五收 (法定调休不入库, 与月/季度工作日同口径)。 */
    if (XjsTcAt(c, L"最后一个工作日") || XjsTcAt(c, L"最后的工作日")) {
        const XjsTm fri = XjsTmAdd(mon, 4 * XJS_DAY100);
        XjsTwSet(*w, fri, XjsTmAdd(fri, XJS_DAY100));
        return true;
    }
    if (XjsTcAt(c, L"第一个工作日")) {
        XjsTwSet(*w, mon, XjsTmAdd(mon, XJS_DAY100));
        return true;
    }
    static const wchar_t* const CN = L"〇零一二三四五六日天";
    int lo = -1, hi = -1;
    XjsTcFiller(c);                                              /* 上周的周三 ("的"是填充词, 不该挡住日号) */
    for (int guard = 0; guard < 7; guard++) {                    /* 连写多日 (本周三五) 取首末跨度 */
        if (c.i >= c.n) break;
        const size_t sb = c.i;
        XjsTcAt(c, L"星期"); XjsTcAt(c, L"礼拜"); XjsTcAt(c, L"周");   /* 上周的周三: 日号前可再带一个"周"字 */
        int wd = -1;
        if (c.i < c.n) {
            const wchar_t* hit = wcschr(CN, c.s[c.i]);
            if (hit) { wd = (int)(hit - CN) - 2; if (wd > 6) wd = 6; if (wd < 0) wd = 6; c.i++; }   /* 〇零=周日; 日/天=周日 */
            else if (c.s[c.i] == L'0') { wd = 6; c.i++; }
            else if (c.s[c.i] >= L'1' && c.s[c.i] <= L'7') { wd = c.s[c.i] - L'1'; c.i++; }
        }
        if (wd < 0) { c.i = sb; break; }
        if (lo < 0 || wd < lo) lo = wd;
        if (wd > hi) hi = wd;
        /* 不在这里消费 和/或/与/及/、: 那是**并集连接词**, 归尾部 XjsTsJoin + XjsTwNorm 出 (A) OR (B)。
           这里一吃就把 `上周三和周五` 连成周三..周五的跨度 (周四被静默圈进来); 连写日号 (本周三五)
           本来就是"首末跨度"口径, 没有连接词, 照旧走这个循环 */
    }
    if (lo < 0) { XjsTwSet(*w, mon, XjsTmAdd(mon, 7 * XJS_DAY100)); return true; }
    const XjsTm a = XjsTmAdd(mon, (LONGLONG)lo * XJS_DAY100);
    XjsTwSet(*w, a, XjsTmAdd(mon, (LONGLONG)(hi + 1) * XJS_DAY100));
    return true;
}

/* 第N周 = 该年第N个整周 (含1月1日那一周的周一 = 第1周, 与 XjsTmMonday 同口径; 周一起算) */
static bool XjsTsWeekNo(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    XjsTcAt(c, L"第");
    int n = 0;
    /* 周一制一年最多 53 周 (52×7=364, 闰年+对齐余量最多再整出一周): 第 54 周不存在,
       放过去 = 窗口溢出到次年 1 月 (2026年第54周 实为 2027 年, 2026-11-05 自查) */
    if (!XjsTcNum(c, &n) || n < 1 || n > 53) { c.i = save; return false; }
    XjsTcAt(c, L"个");                                          /* 第10个星期 */
    if (!(XjsTcAt(c, L"周") || XjsTcAt(c, L"星期") || XjsTcAt(c, L"礼拜"))) { c.i = save; return false; }
    const int y = c.yctx ? c.yctx : XjsTmToday().y;
    const XjsTm mon = XjsTmMonday(XjsTm{ y, 1, 1, 0, 0 });
    const XjsTm lo = XjsTmAdd(mon, (LONGLONG)(n - 1) * 7 * XJS_DAY100);
    XjsTwSet(*w, lo, XjsTmAdd(lo, 7 * XJS_DAY100));
    return true;
}

/* 月内段: 月初|上旬(1-10) 中旬|月中(11-20) 下旬|月底|月末(21-月末) 上半月(1-15) 下半月(16-月末)
   全月|整月 = 不夹窄 —— 把整月窗口夹窄。
   2026-10-23 补"翻日历才定得下来"的那一族: 最后一天/第一天/第N个周X/最后一个周X/第|最后一个工作日
   —— 都是**单日**窗口 (与节日 `第N个周X` 用同一个日历助手 XjsTmNthWd)。
   **坑**: `最后一天` 会被归一化表的 `后一天 → 明天` 吃成 `最明天`, 所以 `XjsTsNormText` 里要有
   `{ L"最后一天", L"最后1天" }` 这道自保 (与既有的 `前后一天 → 前后1天` 同一手法), 本函数两种写法都收 */
static int XjsTsMonthPartWeekday(XjsTc& c) {                     /* 周X 的那个 X → 0=周日..6=周六 */
    if (c.i >= c.n) return -1;
    static const wchar_t* const D = L"日一二三四五六";
    const wchar_t ch = c.s[c.i];
    const wchar_t* hit = wcschr(D, ch);
    if (hit) { c.i++; return (int)(hit - D); }
    if (ch == L'天') { c.i++; return 0; }
    if (ch == L'0') { c.i++; return 0; }
    if (ch >= L'1' && ch <= L'7') { c.i++; return ch - L'0'; }
    return -1;
}
/* 该月最后一个星期 wd 是几号 (wd: 0=周日..6=周六) */
static int XjsTsMonthLastWeekday(int y, int mo, int wd) {
    const int last = XjsTmDaysInMonth(y, mo);
    const int back = (XjsTmWeekday(XjsTm{ y, mo, last, 0, 0 }) - wd + 7) % 7;
    return last - back;
}
static bool XjsTsMonthPart(XjsTc& c, XjsTWin* w) {
    int lo = 0, hi = 0;                                          /* hi = 右开日, 32 = 到月末 */
    const int wy = w->lo.y, wmo = w->lo.mo, wlast = XjsTmDaysInMonth(wy, wmo);
    const auto oneDay = [&](int d) {
        if (d < 1 || d > wlast) return false;
        XjsTwSet(*w, XjsTm{ wy, wmo, d, 0, 0 }, XjsTmAdd(XjsTm{ wy, wmo, d, 0, 0 }, XJS_DAY100));
        return true;
    };
    XjsTcAt(c, L"的");                                           /* `2月的第一天` 的 `的` */
    if (XjsTcAt(c, L"最后1天") || XjsTcAt(c, L"最末1天") || XjsTcAt(c, L"最后一天") ||
        XjsTcAt(c, L"末日")) return oneDay(wlast);
    if (XjsTcAt(c, L"第一天")) return oneDay(1);
    /* 第|最后一个工作日 (周末不是工作日; 法定调休不入库, 与假期跨度同一条口径) */
    {
        const size_t s = c.i;
        const bool last = XjsTcAt(c, L"最后一个工作日") || XjsTcAt(c, L"最后的工作日");
        const bool first = !last && XjsTcAt(c, L"第一个工作日");
        if (last || first) {
            int d = last ? wlast : 1;
            while (d >= 1 && d <= wlast) {
                const int wd = XjsTmWeekday(XjsTm{ wy, wmo, d, 0, 0 });
                if (wd != 0 && wd != 6) break;
                d += last ? -1 : 1;
            }
            if (d >= 1 && d <= wlast) return oneDay(d);
        }
        c.i = s;
    }
    /* 最后一个周X (`上个月最后一个周五` / `本月最后一个周日`) */
    {
        const size_t s = c.i;
        const bool lastHead = XjsTcAt(c, L"最后一个") || XjsTcAt(c, L"最后的") || XjsTcAt(c, L"最后");
        if (lastHead && (XjsTcAt(c, L"周") || XjsTcAt(c, L"星期") || XjsTcAt(c, L"礼拜"))) {
            const int wd = XjsTsMonthPartWeekday(c);
            if (wd >= 0) return oneDay(XjsTsMonthLastWeekday(wy, wmo, wd));
        }
        c.i = s;
    }
    /* 第N个周X (`本月第一个周一` / `本月第2个周二`) */
    {
        const size_t s = c.i;
        if (XjsTcAt(c, L"第")) {
            int nth = 0;
            if (XjsTcNum(c, &nth) && nth >= 1 && nth <= 5) {
                XjsTcAt(c, L"个");
                if (XjsTcAt(c, L"周") || XjsTcAt(c, L"星期") || XjsTcAt(c, L"礼拜")) {
                    const int wd = XjsTsMonthPartWeekday(c);
                    if (wd >= 0) {
                        const XjsTm t = XjsTmNthWd(wy, wmo, nth, wd);
                        if (t.mo == wmo) return oneDay(t.d);      /* 这个月没有第 N 个那个星期几 = 不认 */
                    }
                }
            }
        }
        c.i = s;
    }
    /* `上个月最后一周` = 月末往前七天（最后一周的口语口径；不按跨月日历周切，
       因为"上个月"已经把范围收在这个月里）。 */
    if (XjsTcAt(c, L"最后一周") || XjsTcAt(c, L"最后一个周") || XjsTcAt(c, L"最末一周")) {
        lo = wlast - 6;
        hi = 32;
        if (lo < 1) lo = 1;
    }
    else if (XjsTcAt(c, L"全月") || XjsTcAt(c, L"整月")) return true;
    else if (XjsTcAt(c, L"上半月")) { lo = 1; hi = 16; }
    else if (XjsTcAt(c, L"下半月")) { lo = 16; hi = 32; }
    else if (XjsTcAt(c, L"月初") || XjsTcAt(c, L"上旬") || XjsTcAt(c, L"初")) { lo = 1; hi = 11; }
    else if (XjsTcAt(c, L"中旬") || XjsTcAt(c, L"月中")) { lo = 11; hi = 21; }
    else if (XjsTcAt(c, L"下旬") || XjsTcAt(c, L"月底") || XjsTcAt(c, L"月末") || XjsTcAt(c, L"底") || XjsTcAt(c, L"末")) { lo = 21; hi = 32; }
    else if (c.i < c.n && c.s[c.i] == L'第') {                   /* `这个月第3周` = 月内第 N 个七天段
                                                                    (`2026年第3周` 是年周, 走另一条路;
                                                                    第N个周X 的单日形在前面已接过) */
        const size_t sv = c.i;
        c.i++;
        int nth = 0;
        if (XjsTcNum(c, &nth) && nth >= 1 && nth <= 6) {
            XjsTcAt(c, L"个");
            static const wchar_t WD[] = L"〇零一二三四五六日天0123456";
            if (XjsTcAt(c, L"周") && !(c.i < c.n && wcschr(WD, c.s[c.i]))) {
                lo = (nth - 1) * 7 + 1;
                hi = lo + 7;
                if (lo > wlast) { c.i = sv; return false; }
                if (hi > wlast + 1) hi = wlast + 1;              /* hi = 右开日 */
            }
            else { c.i = sv; return false; }
        }
        else { c.i = sv; return false; }
    }
    else return false;
    const int y = w->lo.y, mo = w->lo.mo, last = XjsTmDaysInMonth(y, mo);
    const XjsTm first{ y, mo, 1, 0, 0 };
    XjsTwSet(*w, XjsTm{ y, mo, lo, 0, 0 }, hi > last ? XjsTmMonthShift(first, 1) : XjsTm{ y, mo, hi, 0, 0 });
    return true;
}

/* 月段: (大)?(这|这个|本|当|上|上上|上上上|前|去|往|下|下下|下下下|后|来)?(个)?(个月|月)
        [+ 月初/中旬/下旬/月底] [+ 15日/20号]  —— 月名后面直接跟日号也认 (本月15日 / 上个月20号) */
static bool XjsTsMonth(XjsTc& c, XjsTWin* w) {
    const XjsTm today = XjsTmToday();
    const size_t head = c.i;
    XjsTWin self{};                                              /* 光写月内段 (中旬/上半月/月中) = 本月那一段 */
    const XjsTm m0 = XjsTmMonthStart(today);
    XjsTwSet(self, m0, XjsTmMonthShift(m0, 1));
    if (XjsTsMonthPart(c, &self)) { *w = self; c.implicitY = true; c.moctx = self.lo.mo; return true; }
    c.i = head;
    const size_t save = c.i;
    int off = 0;
    const bool big = XjsTcAt(c, L"大");                           /* 大上个月 = 上上个月 */
    /* `这一` 与 `这个` 同形 (`这一个月` = 本月): 少了这一项, `这个月` 认而 `这一个月` 不认
       (2026-10-23 穷举; 与上面 `前一`/`上一` 同一类) */
    if (XjsTcAt(c, L"当前") || XjsTcAt(c, L"这个") || XjsTcAt(c, L"这一") || XjsTcAt(c, L"这") ||
        XjsTcAt(c, L"本") || XjsTcAt(c, L"当")) off = 0;
    else if (XjsTcAt(c, L"上上上")) off = -3;
    else if (XjsTcAt(c, L"上上")) off = -2;
    /* `前一` 与 `上一` 同形 (`前一个月` = 上个月): 少了这一项, `上一个月` 认而 `前一个月` 不认 ——
       同一句话两种写法两种结果 (2026-10-23 穷举抓到的同族异值) */
    else if (XjsTcAt(c, L"上一") || XjsTcAt(c, L"上") || XjsTcAt(c, L"前一") || XjsTcAt(c, L"前") ||
             XjsTcAt(c, L"去") || XjsTcAt(c, L"往")) off = -1;
    else if (XjsTcAt(c, L"下下下")) off = 3;
    else if (XjsTcAt(c, L"下下")) off = 2;
    else if (XjsTcAt(c, L"下一") || XjsTcAt(c, L"下") || XjsTcAt(c, L"后") || XjsTcAt(c, L"来")) off = 1;
    else if (big) { c.i = save; return false; }
    if (big) { if (!off) { c.i = save; return false; } off += (off < 0 ? -1 : 1); }
    XjsTcAt(c, L"个");
    if (!XjsTcAt(c, L"个月") && !XjsTcAt(c, L"月")) { c.i = save; return false; }
    const XjsTm first = XjsTmMonthShift(XjsTmMonthStart(today), off);
    XjsTwSet(*w, first, XjsTmMonthShift(first, 1));
    c.moctx = first.mo;                                       /* 本月的 15 号 / 上个月 20 号: 后段裸日号承这个月 */
    XjsTcFiller(c);                                          /* 本月的中旬 / 上个月的初 —— "的"不该挡住后面的段
                                                                (数字日期那条路 `12月的月初` 早有这一步) */
    const size_t s2 = c.i;
    if (!XjsTsMonthPart(c, w)) {                             /* 本月15日 / 下个月5日 / 上个月二十号 */
        int dn = 0;
        if (XjsTcNum(c, &dn) && dn >= 1 && dn <= 31 &&
            (XjsTcAt(c, L"日") || XjsTcAt(c, L"号") || c.i >= c.n)) {   /* 本月15 (裸日号到结尾也认) */
            const int last = XjsTmDaysInMonth(w->lo.y, w->lo.mo);
            if (dn <= last) { const XjsTm a{ w->lo.y, w->lo.mo, dn, 0, 0 }; XjsTwSet(*w, a, XjsTmAdd(a, XJS_DAY100)); }
            /* 日号超出当月天数 = 整段不认 (红字), 与写全的 `2月30日` 同一条闸 (XjsTsNumDate 里
               d > DaysInMonth 即回退整段)。**不许回落整月窗口** —— 那不是用户说的范围 */
            else { c.i = save; return false; }
        } else c.i = s2;
    }
    c.implicitY = true;                                       /* 月日缺年: 跨年区间的右端可滚到次年 */
    return true;
}

/* 年内段: 上半年|下半年|年初|年末|年底|第?N?季度 —— 只夹窄"整年宽"的窗口 (守卫不满足就原样不认) */
/* 季度内子段：周/日 + 第N个月 / 最后一个月。只在窗口为整季 [lo, hi) 时调用；
   `本季度最后一周` 与 `去年第四季度最后一周` 共用这一份，避免两处口径漂移。 */
static void XjsTsQuarterSub(XjsTc& c, XjsTWin* w) {
    XjsTcFiller(c);
    if (XjsTcAt(c, L"最后一周") || XjsTcAt(c, L"最后一个周") || XjsTcAt(c, L"最末一周") ||
        XjsTcAt(c, L"最后1周")) {
        const XjsTm last = XjsTmAdd(w->hi, -XJS_DAY100);
        XjsTwSet(*w, XjsTmAdd(last, -6 * XJS_DAY100), w->hi);
        return;
    }
    if (XjsTcAt(c, L"第一周") || XjsTcAt(c, L"首个周") || XjsTcAt(c, L"第1周")) {
        XjsTwSet(*w, w->lo, XjsTmAdd(w->lo, 7 * XJS_DAY100));
        return;
    }
    if (XjsTcAt(c, L"最后一天") || XjsTcAt(c, L"最后1天")) {
        XjsTwSet(*w, XjsTmAdd(w->hi, -XJS_DAY100), w->hi);
        return;
    }
    /* 季度最后一个工作日 (`去年第四季度最后一个工作日`): 季末往前退周末;
       法定调休不入库, 与月内工作日同一口径。 */
    if (XjsTcAt(c, L"最后一个工作日") || XjsTcAt(c, L"最后的工作日")) {
        XjsTm d = XjsTmAdd(w->hi, -XJS_DAY100);
        for (int guard = 0; guard < 7; guard++) {
            const int wd = XjsTmWeekday(d);
            if (wd != 0 && wd != 6) break;
            d = XjsTmAdd(d, -XJS_DAY100);
        }
        XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100));
        return;
    }
    if (XjsTcAt(c, L"第一个工作日")) {
        XjsTm d = w->lo;
        for (int guard = 0; guard < 7; guard++) {
            const int wd = XjsTmWeekday(d);
            if (wd != 0 && wd != 6) break;
            d = XjsTmAdd(d, XJS_DAY100);
        }
        XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100));
        return;
    }
    if (XjsTcAt(c, L"第一天") || XjsTcAt(c, L"第1天")) {
        XjsTwSet(*w, w->lo, XjsTmAdd(w->lo, XJS_DAY100));
        return;
    }
    if (XjsTcAt(c, L"末") || XjsTcAt(c, L"底")) {
        XjsTwSet(*w, XjsTmAdd(w->hi, -XJS_DAY100), w->hi);
        return;
    }
    /* 季度内第 N 个月：季度恒为三个月，直接按季初月份加偏移；最后一个月 = 第三个月。 */
    if (XjsTcAt(c, L"第一个月") || XjsTcAt(c, L"第1个月") || XjsTcAt(c, L"首个月")) {
        XjsTwSet(*w, w->lo, XjsTmMonthShift(w->lo, 1));
        return;
    }
    if (XjsTcAt(c, L"第二个月") || XjsTcAt(c, L"第2个月")) {
        XjsTwSet(*w, XjsTmMonthShift(w->lo, 1), XjsTmMonthShift(w->lo, 2));
        return;
    }
    if (XjsTcAt(c, L"第三个月") || XjsTcAt(c, L"第3个月") || XjsTcAt(c, L"最后一个月") ||
        XjsTcAt(c, L"最末一个月")) {
        XjsTwSet(*w, XjsTmMonthShift(w->lo, 2), w->hi);
        return;
    }
}
static bool XjsTsYearPart(XjsTc& c, XjsTWin* w) {
    if (!(w->hasLo && w->hasHi && w->lo.mo == 1 && w->lo.d == 1 &&
          w->hi.mo == 1 && w->hi.d == 1 && w->hi.y == w->lo.y + 1)) return false;
    const int y = w->lo.y;
    int m1 = 0, m2 = 0;                                          /* 月序 [m1, m2), 13 = 到年末 */
    int qsel = 0;                                                 /* 命中的季度序号，1..4；0 = 非季度段 */
    bool half = false;                                            /* 上半年/下半年：后续可接首末一天 */
    if (XjsTcAt(c, L"一整年") || XjsTcAt(c, L"全年") || XjsTcAt(c, L"整年")) return true;  /* 整年窗口就是它, 不夹窄 */
    else if (XjsTcAt(c, L"上半年")) { m1 = 1; m2 = 7; half = true; }
    else if (XjsTcAt(c, L"下半年")) { m1 = 7; m2 = 13; half = true; }
    /* 年内的首/末一天 (`去年最后一天` / `今年第一天`): 年份窗口已由年段落好,
       直接收成单日窗; `今年最后一天` 仍是未来窗口, 由上层 pending 闸报，不在这里猜。 */
    else if (XjsTcAt(c, L"最后1天") || XjsTcAt(c, L"最后一天")) {
        XjsTwSet(*w, XjsTm{ y, 12, 31, 0, 0 }, XjsTm{ y + 1, 1, 1, 0, 0 });
        return true;
    } else if (XjsTcAt(c, L"第一天") || XjsTcAt(c, L"第1天")) {
        XjsTwSet(*w, XjsTm{ y, 1, 1, 0, 0 }, XjsTm{ y, 1, 2, 0, 0 });
        return true;
    }
    /* 裸 初/中/底/末 只在**前面真消费过文字**时收 (`今年中` / `明年初`) —— 否则光杆 `中`
       (整句就一个字) / 量词剥剩下的 `期中` 会被当成"年中/年初"静默出窗 (2026-10-30 语料:
       `期中的说明书` 曾出 MTIME[6-9月] 假窗口; `中午12点` 的"中"有末尾闸护着) */
    else if (XjsTcAt(c, L"年初") || XjsTcAt(c, L"开年") || (c.i > 0 && XjsTcAt(c, L"初"))) { m1 = 1; m2 = 4; }
    else if (XjsTcAt(c, L"年中") || (c.i > 0 && c.i + 1 >= c.n && XjsTcAt(c, L"中"))) { m1 = 6; m2 = 9; }
    else if (XjsTcAt(c, L"年末") || XjsTcAt(c, L"年底") || (c.i > 0 && (XjsTcAt(c, L"底") || XjsTcAt(c, L"末")))) { m1 = 10; m2 = 13; }
    else {
        const size_t s = c.i;
        XjsTcAt(c, L"第");
        static const wchar_t* const Q = L"一二三四1234";
        int q = 0;
        if (c.i < c.n) {
            const wchar_t* hit = wcschr(Q, c.s[c.i]);
            if (hit) { q = (int)(hit - Q) % 4 + 1; c.i++; }
        }
        bool qSuffix = false, fromQ = false;
        if (!q) {                                                 /* 2026年Q3 / Q1季度 */
            c.i = s;
            if (XjsTcAt(c, L"Q") || XjsTcAt(c, L"q")) {
                int qv = 0;
                if (XjsTcNum(c, &qv) && qv >= 1 && qv <= 4) {
                    q = qv; fromQ = true;
                    if (XjsTcAt(c, L"季度") || XjsTcAt(c, L"季")) qSuffix = true;
                }
            }
        }
        if (!q || (!fromQ && !qSuffix && !(XjsTcAt(c, L"季度") || XjsTcAt(c, L"季")))) { c.i = s; return false; }
        m1 = (q - 1) * 3 + 1; m2 = m1 + 3;
        qsel = q;
    }
    const XjsTm first{ y, 1, 1, 0, 0 };
    XjsTwSet(*w, XjsTmMonthShift(first, m1 - 1), XjsTmMonthShift(first, m2 - 1));
    if (half) {
        /* `今年上半年最后一天` / `下半年第一天`：半年段先落成半年窗口，
           再把首末一天/工作日收成单日窗；不引入季度桶。 */
        XjsTcAt(c, L"的");
        if (XjsTcAt(c, L"最后1天") || XjsTcAt(c, L"最后一天") || XjsTcAt(c, L"最末一天")) {
            const XjsTm end = XjsTmAdd(w->hi, -XJS_DAY100);
            XjsTwSet(*w, end, w->hi);
            return true;
        }
        if (XjsTcAt(c, L"第一天") || XjsTcAt(c, L"第1天")) {
            XjsTwSet(*w, w->lo, XjsTmAdd(w->lo, XJS_DAY100));
            return true;
        }
        if (XjsTcAt(c, L"最后一个工作日") || XjsTcAt(c, L"最后的工作日")) {
            XjsTm d = XjsTmAdd(w->hi, -XJS_DAY100);
            for (int guard = 0; guard < 7; guard++) {
                const int wd = XjsTmWeekday(d);
                if (wd != 0 && wd != 6) break;
                d = XjsTmAdd(d, -XJS_DAY100);
            }
            XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100));
            return true;
        }
        if (XjsTcAt(c, L"第一个工作日")) {
            XjsTm d = w->lo;
            for (int guard = 0; guard < 7; guard++) {
                const int wd = XjsTmWeekday(d);
                if (wd != 0 && wd != 6) break;
                d = XjsTmAdd(d, XJS_DAY100);
            }
            XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100));
            return true;
        }
    }
    if (qsel) XjsTsQuarterSub(c, w);
    return true;
}

/* 年段: (今|本|这|去|上|往|前|大前|明|下|后|大后|来)[一]年 [+ 8月 / 8月15日 / 上半年 / 三季度 / 国庆]
   `去年8月` 这类"年 + 后面的月日"靠游标上的 yctx 传年份 —— 月日自己不带年, 但落在这个年里。
   注意 前年/大前年/后年/大后年 是**整词自带年字**, 不能再要求第二个"年" (曾经如此, 四个词全废过一次) */
static bool XjsTsYear(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    int off = 0;
    bool hadYearChar = false;
    if (XjsTcAt(c, L"当前")) { off = 0; }
    else if (XjsTcAt(c, L"大前年")) { off = -3; hadYearChar = true; }
    else if (XjsTcAt(c, L"大后年")) { off = 3; hadYearChar = true; }
    else if (XjsTcAt(c, L"上上上年")) { off = -3; hadYearChar = true; }
    else if (XjsTcAt(c, L"上上年")) { off = -2; hadYearChar = true; }
    else if (XjsTcAt(c, L"下下下年")) { off = 3; hadYearChar = true; }
    else if (XjsTcAt(c, L"下下年")) { off = 2; hadYearChar = true; }
    else if (XjsTcAt(c, L"前一年")) { off = -1; hadYearChar = true; }
    else if (XjsTcAt(c, L"后一年")) { off = 1; hadYearChar = true; }
    else if (XjsTcAt(c, L"前年")) { off = -2; hadYearChar = true; }
    else if (XjsTcAt(c, L"后年")) { off = 2; hadYearChar = true; }
    else {
        const wchar_t ch = c.i < c.n ? c.s[c.i] : 0;
        if (ch == L'今' || ch == L'本' || ch == L'这') off = 0;
        else if (ch == L'去' || ch == L'上' || ch == L'往') off = -1;
        else if (ch == L'明' || ch == L'下' || ch == L'来') off = 1;
        else return false;
        c.i++;
        XjsTcAt(c, L"一");                                       /* 上一年 / 下一年 / 这一年 */
    }
    if (!hadYearChar && !XjsTcAt(c, L"年")) { c.i = save; return false; }
    const int y = XjsTmToday().y + off;
    XjsTwSet(*w, XjsTm{ y, 1, 1, 0, 0 }, XjsTm{ y + 1, 1, 1, 0, 0 });
    c.yctx = y;
    XjsTcFiller(c);
    const size_t after = c.i;
    /* 节日先于季节: `春节/春分/春龙节` 都是"春"字头的长词, 先让季节段吃 `春` 会把
       后半截留在原地 (`春龙节` → `龙节` 读不懂, 2026-10-21 审计)。季节段自己的
       `分/至/节` 让位闸只覆盖三个后缀字, 盖不住 `龙`。 */
    if (!XjsTsHoliday(c, w) && !XjsTsSeason(c, w) && !XjsTsYearPart(c, w) && !XjsTsQuarter(c, w) &&
        !XjsTsWeekNo(c, w) && !XjsTsNumDate(c, w)) c.i = after;
    c.implicitY = false;                                      /* 年段本身已经写死了年份 */
    return true;
}

/* 裸 "月-日" (3-15 / 3/15 / 3.15) 的判据: 分隔符后是数字, 且那串数字后面不再跟时长/数量单位
   —— 否则 "1-3天" 会被当成 1月3日。它**就是**读不懂: 相对量只接 "N单位" 一种形状, 没有
   "N-M单位" 这种连写区间 (`1天到3天` 走区间词, 但两端都是"最近"型单侧界, 折出来 = 最近3天),
   所以这里宁可判不成日期, 也不抢那层意思 */
static bool XjsTsMDashAhead(const XjsTc& c) {
    static const wchar_t* const UNIT[] = { L"天", L"周", L"星期", L"礼拜", L"个月", L"月", L"年",
                                           L"点", L"时", L"分", L"秒", L"元", NULL };
    size_t j = c.i;
    if (j >= c.n) return false;
    const wchar_t ch = c.s[j];
    if (ch != L'-' && ch != L'/' && ch != L'.') return false;
    j++;
    size_t dn = 0;
    while (j < c.n && c.s[j] >= L'0' && c.s[j] <= L'9') { j++; dn++; }
    if (!dn) return false;
    XjsTc t{ c.s, j, c.n, 0 };
    for (size_t k = 0; UNIT[k]; k++) if (XjsTcAt(t, UNIT[k])) return false;
    return true;
}

/* 纯数字分隔日期 (2026-10-19): `03/15/2026` `15/03/2026` `15.03.2026` `2026/3/15`
   `3/2026` `3-2026`。**只在其中出现 4 位年份时才接管** —— `3/15` 这种裸月日仍归
   XjsTsNumDate (那边还要防 `1-3天` 被当日期)。 */
static bool XjsTsDelimDate(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    int v[3] = { 0, 0, 0 };
    int n = 0;
    for (; n < 3; n++) {
        if (!XjsTcNum(c, &v[n])) break;
        if (n < 2 && c.i < c.n &&
            (c.s[c.i] == L'/' || c.s[c.i] == L'.' || c.s[c.i] == L'-')) { c.i++; continue; }
        if (n < 2) break;
    }
    /* n 的含义: 读到了 n+1 个数字 (循环在末尾 n++ 后退出) */
    const int cnt = (n < 2) ? n + 1 : 3;
    if (cnt < 2) { c.i = save; return false; }
    int y = 0, mo = 0, d = 0;
    bool hasY = false, hasD = false;
    if (cnt == 3) {
        if (v[2] >= 1000 && v[2] <= 9999) {
            y = v[2]; hasY = true; hasD = true;
            if (v[0] > 12 && v[1] >= 1 && v[1] <= 12) { d = v[0]; mo = v[1]; }
            else { mo = v[0]; d = v[1]; }                  /* 两位都 ≤12 按 月/日 (美式) */
        } else if (v[0] >= 1000 && v[0] <= 9999) {
            y = v[0]; mo = v[1]; d = v[2]; hasY = hasD = true;   /* ISO: 2026/3/15 */
        } else { c.i = save; return false; }
    } else {
        if (v[1] >= 1000 && v[1] <= 9999) { y = v[1]; mo = v[0]; hasY = true; }       /* 3/2026 */
        else if (v[0] >= 1000 && v[0] <= 9999) { y = v[0]; mo = v[1]; hasY = true; }  /* 2026/3 */
        else { c.i = save; return false; }
    }
    if (!hasY || mo < 1 || mo > 12) { c.i = save; return false; }
    if (!hasD) d = 1;
    if (y < 1900 || y > 2999 || d < 1 || d > XjsTmDaysInMonth(y, mo)) { c.i = save; return false; }
    const XjsTm lo{ y, mo, d, 0, 0 };
    const XjsTm hi = hasD ? XjsTmAdd(lo, XJS_DAY100) : XjsTmMonthShift(lo, 1);
    XjsTwSet(*w, lo, hi);
    c.yctx = y;
    return true;
}

/* 数字日期: 逐段吃 "数字 + 单位/分隔符"; 段数与单位决定精度 (年月日可缺省) */
static bool XjsTsNumDate(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    c.implicitY = false;
    const XjsTm today = XjsTmToday();
    /* `九十月份` = 9月和10月的口语连写 (2026-10-30 十万句语料: 数字读成 90 月不成立,
       落下去会被裸计数读成"90 个『月份存的东西』" 假条件)。只收 九十 这一族 ——
       `一二月份`/`十一二月份` 两头都能读, 歧义不猜 */
    {
        XjsTc p{ c.s, c.i, c.n, c.yctx };
        if (XjsTcAt(p, L"九十") && (XjsTcAt(p, L"个月") || XjsTcAt(p, L"月"))) {
            const int yy = c.yctx ? c.yctx : today.y;
            const XjsTm a{ yy, 9, 1, 0, 0 };
            XjsTwSet(*w, a, XjsTmMonthShift(a, 2));          /* 9月1日 .. 11月1日 = 9∪10 两整月 */
            c.i = p.i;
            c.implicitY = true;
            c.moctx = 9;
            XjsTcFiller(c);
            return true;
        }
    }
    int y = 0, mo = 0, d = 0;
    bool hasY = false, hasM = false, hasD = false;
    bool decade = false;                                      /* `90年代` = 十个日历年宽的那一段 */
    size_t stopAt = save;                                        /* 撞见重复字段时退回到这里 (= 上一段读完的位置) */
    for (int guard = 0; guard < 3; guard++) {
        int v = 0;
        if (!XjsTcNum(c, &v)) break;
        /* `90年代` / `八十年代` / `00年代` = 那十年 (1/1 起十个日历年)。
           两位数按"活着的世纪"折: 30 及以上算 19xx, 以下算 20xx (`二十年代` = 2020s,
           与 `八十年代` = 1980s 同一把尺); 四位数就是它自己 (`2020年代` = 2020s) */
        if (XjsTcPeek(c, L"年代") && !(c.i + 2 < c.n && c.s[c.i + 2] == L'表')) {   /* `年代表` 是词不是年份 */
            if (hasY) { c.i = stopAt; break; }
            const int base = v >= 1000 ? v - v % 10 : (v >= 30 ? 1900 : 2000) + v - v % 10;
            if (base < 1900 || base > 2990) { c.i = save; return false; }
            c.i += 2;                                       /* 吞掉 `年代` */
            y = base; hasY = true; decade = true;
            stopAt = c.i;
            XjsTcFiller(c);
            break;
        }
        const bool uY = XjsTcAt(c, L"年");
        const bool uM = !uY && XjsTcAt(c, L"月");
        const bool uD = !uY && !uM && (XjsTcAt(c, L"日") || XjsTcAt(c, L"号"));
        if (!uY && !uM && !uD) {
            if (!hasY && !hasM && !hasD && v >= 10000000 && v <= 99991231) {   /* 20260315 */
                y = v / 10000; mo = v / 100 % 100; d = v % 100; hasY = hasM = hasD = true; break;
            }
            if (hasY || hasM || hasD) {                          /* 后续裸数字 = 下一级 */
                if (hasY && !hasM && !hasD) mo = v, hasM = true;
                else if ((hasY || hasM) && !hasD) d = v, hasD = true;
                else { c.i = save; return false; }
            } else if (v >= 1000) { y = v; hasY = true; }         /* 四位数打头 = 年 */
            else if (v >= 1 && v <= 12 && XjsTsMDashAhead(c)) { mo = v; hasM = true; }   /* 3-15 = 3月15日 */
            else { c.i = save; return false; }                    /* 裸 "3" 不是日期 ("3点"/"3天" 另有其人) */
            stopAt = c.i;
            XjsTcFiller(c);
            const size_t sep = c.i;
            if (!(XjsTcAt(c, L"-") || XjsTcAt(c, L"/") || XjsTcAt(c, L"."))) { c.i = sep; break; }
            XjsTcFiller(c);
            continue;
        }
        if (uY) { if (hasY) { c.i = stopAt; break; } y = v; hasY = true; }
        else if (uM) {
            if (hasM) { c.i = stopAt; break; }
            mo = v; hasM = true;
            /* `3月2026` = 2026年3月 (月后直接跟四位年, 且到此结束) */
            XjsTc probe{ c.s, c.i, c.n, c.yctx };
            int yv = 0;
            if (!hasY && XjsTcNum(probe, &yv) && yv >= 1900 && yv <= 2999 && probe.i >= probe.n) {
                y = yv; hasY = true; c.i = probe.i;
            }
        }
        else { if (hasD) { c.i = stopAt; break; } d = v; hasD = true; break; }
        stopAt = c.i;                                            /* "1月-3月" 里那个 - 留给连接词当区间用 */
        XjsTcFiller(c);
        const size_t sep = c.i;
        if (!(XjsTcAt(c, L"-") || XjsTcAt(c, L"/") || XjsTcAt(c, L"."))) {
            c.i = sep;
            /* 单位后直接跟下一段数字 = 中文日期不用分隔符 (2026年3月15日 / 五月一日), 继续吃下一级。
               用游标试探而不是只看首字符 (中文数字"一日"不是 ASCII 数字, 照样要接得住), 但**只有后面
               真是 月/日/号 或整段到此结束**才接 —— 否则 `2026年七夕` 的"七"会被当成月份、`2026年三季度`
               的"三"会被当成月份 (那些归年内段/季度段/节日段自己管) */
            XjsTc probe{ c.s, c.i, c.n, c.yctx };
            int pv = 0;
            bool next = false;
            if ((hasY || hasM) && XjsTcNum(probe, &pv)) {
                if (probe.i >= probe.n) next = true;               /* 到此结束 = 裸日号 (3月15) */
                else {                                             /* 判据打在**那串数字之后**的位置上, 不是当前游标 */
                    XjsTc q{ c.s, probe.i, c.n, 0 };
                    next = XjsTcAt(q, L"月") || XjsTcAt(q, L"日") || XjsTcAt(q, L"号");
                }
            }
            if (next) continue;
            break;
        }
        XjsTcFiller(c);
    }
    if (!hasY && !hasM && !hasD) { c.i = save; return false; }
    if (!hasY) y = c.yctx ? c.yctx : today.y;                    /* 缺年 = 承上文年份 (去年8月 / …到10月20日) */
    /* 缺月份时: 只有日号的日期**承上文月份** (`3月15日到20日` 的 20 号是 3 月的 20 号,
       2026-10-21 穷举前一直拿今天所在月, 区间会一路撑到十月); 上文没有月份才退回本月 */
    if (!hasM) mo = hasD ? (c.moctx ? c.moctx : today.mo) : 1;
    if (!hasD) d = 1;
    if (y < 1900 || y > 2999 || mo < 1 || mo > 12 || d < 1 || d > XjsTmDaysInMonth(y, mo)) { c.i = save; return false; }
    if (hasY) c.yctx = y;
    if (hasM) c.moctx = mo;
    c.bareDay = hasD && !hasM && !hasY;                           /* `20日` = 只有日号 (区间右端滚月的判据) */
    const XjsTm lo{ y, mo, d, 0, 0 };
    const XjsTm hi = hasD ? XjsTmAdd(lo, XJS_DAY100)
                   : decade ? XjsTm{ y + 10, 1, 1, 0, 0 }
                   : (hasM ? XjsTmMonthShift(lo, 1) : XjsTm{ y + 1, 1, 1, 0, 0 });
    XjsTwSet(*w, lo, hi);
    if (!hasD) {                                                 /* 3月中旬 / 12月底 / 2026年上半年 / 2024年春节 / 2026年第10周 / 2026年冬季 */
        const size_t s4 = c.i;
        if (!(XjsTsMonthPart(c, w) || XjsTsYearPart(c, w) || XjsTsSeason(c, w) || XjsTsQuarter(c, w) ||
              XjsTsWeekNo(c, w) || XjsTsHoliday(c, w))) c.i = s4;
    }
    c.implicitY = !hasY;
    return true;
}

/* 日期段总入口 */
/* 季度段: (本|这|这个|当前|今|上|上上|前|去|下|下下|后|来)[个]季[度] —— 偏移量按当前月所在季度加减,
   跨年自动滚 (上季度在今年是一季度时 = 去年四季度)。光写"一季度"由 XjsTsYearOnly 接 */
static bool XjsTsQuarter(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    int off = 0;
    if (XjsTcAt(c, L"当前") || XjsTcAt(c, L"这个") || XjsTcAt(c, L"这一") || XjsTcAt(c, L"这") ||
        XjsTcAt(c, L"本") || XjsTcAt(c, L"今")) off = 0;
    else if (XjsTcAt(c, L"上上上") || XjsTcAt(c, L"前前前")) off = -3;   /* 三层与周/月/年段对齐 (曾只到两层) */
    else if (XjsTcAt(c, L"上上") || XjsTcAt(c, L"前前")) off = -2;
    else if (XjsTcAt(c, L"上一") || XjsTcAt(c, L"上") || XjsTcAt(c, L"前") || XjsTcAt(c, L"去")) off = -1;
    else if (XjsTcAt(c, L"下下下") || XjsTcAt(c, L"后后后")) off = 3;
    else if (XjsTcAt(c, L"下下") || XjsTcAt(c, L"后后")) off = 2;
    else if (XjsTcAt(c, L"下一") || XjsTcAt(c, L"下") || XjsTcAt(c, L"后") || XjsTcAt(c, L"来")) off = 1;
    else return false;
    XjsTcAt(c, L"个");
    if (!(XjsTcAt(c, L"季度") || XjsTcAt(c, L"季"))) { c.i = save; return false; }
    int yy = c.yctx ? c.yctx : XjsTmToday().y;
    int qq = (XjsTmToday().mo - 1) / 3 + off;                    /* 可越界, 下面按年滚 */
    while (qq < 0) { qq += 4; yy--; }
    while (qq > 3) { qq -= 4; yy++; }
    const XjsTm first{ yy, 1, 1, 0, 0 };
    XjsTwSet(*w, XjsTmMonthShift(first, qq * 3), XjsTmMonthShift(first, qq * 3 + 3));
    XjsTsQuarterSub(c, w);
    c.implicitY = false;
    return true;
}
static bool XjsTsYearOnly(XjsTc& c, XjsTWin* w) {
    /* 光写年内段 = 今年那一段 (`一季度` `下半年`) */
    const size_t save = c.i;
    const int y = c.yctx ? c.yctx : XjsTmToday().y;
    XjsTWin t{};
    XjsTwSet(t, XjsTm{ y, 1, 1, 0, 0 }, XjsTm{ y + 1, 1, 1, 0, 0 });
    const size_t partStart = c.i;
    if (!XjsTsYearPart(c, &t)) { c.i = save; return false; }
    /* `第三季度2026` = 2026 年第三季度 (年内段后面再挂四位年) */
    const size_t after = c.i;
    XjsTcFiller(c);
    int yv = 0;
    if (XjsTcNum(c, &yv) && yv >= 1900 && yv <= 2999 && c.i >= c.n) {
        const size_t afterYear = c.i;
        c.i = partStart;
        XjsTWin t2{};
        XjsTwSet(t2, XjsTm{ yv, 1, 1, 0, 0 }, XjsTm{ yv + 1, 1, 1, 0, 0 });
        if (!XjsTsYearPart(c, &t2)) { c.i = save; return false; }
        c.i = afterYear;                                         /* 末尾那四位年份也要吃掉 */
        *w = t2;
        c.implicitY = false;
        return true;
    }
    c.i = after;
    *w = t;
    c.implicitY = false;
    return true;
}
/* ==================== 节假日 ==================== */
/* 一律 = 该节日**当天**的单日窗口 —— 想要"假期那几天"请写 `10月1日到10月7日`: 法定调休年年变, 写进代码必然过期。
   年份 = 年段先落 yctx (`去年国庆` `2024年端午`), 没写就按今年。表外年份 = 读不懂 (铁律③: 不外推、不猜)。
   四张表 = 公历固定日 / "第N个星期X"(可再 +N 天, 如黑色星期五) / 节气 (视黄经算) / 农历节日 (按公历年归档的实测表);
   外加复活节 (computus 算)。
   收 `二月二` / `八月十五` / `九月九` (分别=龙抬头/中秋/重阳; 它们与公历 `2月2日`/`8月15日` 写法不同,
   不会互相抢), 另收 `上巳节` `中元节` `寒食节` `白色情人节`。
   农历表列序 = 除夕 春节 元宵 龙抬头 端午 七夕 中秋 重阳 腊八 小年; 值 = 月*100+日; 0 = 该自然年没有这一节日
   (2023 全年确实没有腊八: 它落在 2022-12-30 与 2024-01-18)。
   事实源 = Windows 自带的 .NET ChineseLunisolarCalendar 逐日扫描生成 (2026-10-17),
   已核对公开锚点: 2020 中秋=10-01、2023 小年=01-14、2024 春节=02-10、2025 中秋=10-06、2026 春节=02-17。 */
static const struct { const wchar_t* w; unsigned char mo, d; bool num; } XJS_HOL_FIX[] = {
    { L"元旦", 1, 1, false }, { L"新年", 1, 1, false }, { L"情人节", 2, 14, false },
    { L"白色情人节", 3, 14, false },
    { L"妇女节", 3, 8, false }, { L"国际妇女节", 3, 8, false }, { L"三八妇女节", 3, 8, false },
    { L"女生节", 3, 7, false }, { L"植树节", 3, 12, false }, { L"愚人节", 4, 1, false },
    { L"劳动节", 5, 1, false }, { L"五一劳动节", 5, 1, false }, { L"国际劳动节", 5, 1, false },
    { L"五一", 5, 1, true }, { L"521", 5, 21, true }, { L"520", 5, 20, true }, { L"青年节", 5, 4, false },
    { L"儿童节", 6, 1, false }, { L"六一", 6, 1, true }, { L"618", 6, 18, true },
    { L"建党节", 7, 1, false }, { L"七一", 7, 1, true }, { L"建军节", 8, 1, false },
    { L"八一", 8, 1, true }, { L"教师节", 9, 10, false }, { L"国庆节", 10, 1, false },
    { L"国庆", 10, 1, false }, { L"十一", 10, 1, true }, { L"万圣节", 10, 31, false },
    { L"光棍节", 11, 11, false }, { L"双十一", 11, 11, true }, { L"双十二", 12, 12, true },
    { L"跨年夜", 12, 31, false }, { L"跨年", 12, 31, false },
    /* 2026-10-31 百万句语料: 跨年夜是唯一没入库的大节日 (跨年倒数那晚 = 公历 12/31 当天) */
    { L"平安夜", 12, 24, false }, { L"圣诞夜", 12, 24, false },
    { L"圣诞节", 12, 25, false }, { L"圣诞", 12, 25, false },
    { L"christmas", 12, 25, false }, { L"xmas", 12, 25, false }, { L"halloween", 10, 31, false },
    { L"new year", 1, 1, false }, { L"valentine", 2, 14, false }, { L"valentines day", 2, 14, false },
    { L"april fools", 4, 1, false },
};
/* "第 nth 个星期 wd" (+ plus 天) —— 母亲节/父亲节/感恩节, 以及"感恩节的次日"= 黑色星期五 */
static const struct { const wchar_t* w; unsigned char mo, nth, wd, plus; } XJS_HOL_WD[] = {
    { L"母亲节", 5, 2, 0, 0 }, { L"父亲节", 6, 3, 0, 0 }, { L"感恩节", 11, 4, 4, 0 },
    { L"黑色星期五", 11, 4, 4, 1 }, { L"感恩节次日", 11, 4, 4, 1 },
    { L"thanksgiving", 11, 4, 4, 0 }, { L"mothers day", 5, 2, 0, 0 }, { L"fathers day", 6, 3, 0, 0 },
};
/* 节气 = 太阳视黄经度数 (春分 0°, 每气 +15°); 算法与核对见文件顶部"节气"一节。清明在这里, 不再是单独的通式分支。 */
static const struct { const wchar_t* w; unsigned short deg; } XJS_HOL_JQ[] = {
    { L"小寒", 285 }, { L"大寒", 300 }, { L"立春", 315 }, { L"雨水", 330 }, { L"惊蛰", 345 },
    { L"春分", 0 }, { L"清明节", 15 }, { L"清明", 15 }, { L"谷雨", 30 }, { L"立夏", 45 },
    { L"小满", 60 }, { L"芒种", 75 }, { L"夏至", 90 }, { L"小暑", 105 }, { L"大暑", 120 },
    { L"立秋", 135 }, { L"处暑", 150 }, { L"白露", 165 }, { L"秋分", 180 }, { L"寒露", 195 },
    { L"霜降", 210 }, { L"立冬", 225 }, { L"小雪", 240 }, { L"大雪", 255 }, { L"冬至", 270 },
};
static const struct { const wchar_t* w; signed char col; } XJS_HOL_LUNW[] = {
    { L"除夕夜", 0 }, { L"除夕", 0 }, { L"大年初一", 1 }, { L"农历新年", 1 }, { L"正月初一", 1 },
    { L"春节", 1 }, { L"新春", 1 }, { L"过年", 1 }, { L"上元节", 2 }, { L"灯节", 2 },
    { L"正月十五", 2 }, { L"元宵节", 2 }, { L"元宵", 2 },
    /* 与日期同形的节日短写 (2026-10-19 用户口径): `二月二` `八月十五` `九月九` 一律按节日解释,
       想写公历请加"日" (`8月15日`) —— 这两者写法本来就不一样, 不再让数字段先吃掉 */
    { L"龙抬头", 3 }, { L"春龙节", 3 }, { L"二月二", 3 },
    { L"端午节", 4 }, { L"端午", 4 }, { L"七夕节", 5 }, { L"七夕", 5 },
    { L"中秋节", 6 }, { L"中秋", 6 }, { L"八月十五", 6 },
    { L"重阳节", 7 }, { L"重阳", 7 }, { L"九月九", 7 }, { L"腊八节", 8 },
    { L"腊八", 8 }, { L"小年夜", 9 }, { L"祭灶", 9 }, { L"小年", 9 },
    { L"上巳节", 10 }, { L"上巳", 10 }, { L"中元节", 11 }, { L"中元", 11 }, { L"盂兰盆节", 11 },
};
/* d[] = 除夕 春节 元宵 龙抬头 端午 七夕 中秋 重阳 腊八 小年 上巳(3/3) 中元(7/15)
   **定时雷**: 表只到 2041 年 —— 过界后 春节/中秋/除夕 全族按"读不懂"红字 (口径见上, 不猜)。
   **2041 年前必须续表** (来源: 香港天文台公历农历对照表, 续表时对照 12 列别名) */
static const struct { int y; unsigned short d[12]; } XJS_HOL_LUN[] = {
    { 2020, { 124,125,208,224,625,825,1001,1025,102,117,326,902 } },
    { 2021, { 211,212,226,314,614,814,921,1014,120,204,414,822 } },
    { 2022, { 131,201,215,304,603,804,910,1004,110,125,403,812 } },
    { 2023, { 121,122,205,221,622,822,929,1023,0,114,422,830 } },
    { 2024, { 209,210,224,311,610,810,917,1011,118,202,411,818 } },
    { 2025, { 128,129,212,301,531,829,1006,1029,107,122,331,906 } },
    { 2026, { 216,217,303,320,619,819,925,1018,126,210,419,827 } },
    { 2027, { 205,206,220,309,609,808,915,1008,115,130,409,816 } },
    { 2028, { 125,126,209,226,528,826,1003,1026,104,119,328,903 } },
    { 2029, { 212,213,227,316,616,816,922,1016,122,206,416,824 } },
    { 2030, { 202,203,217,305,605,805,912,1005,111,126,405,813 } },
    { 2031, { 122,123,206,222,624,824,1001,1024,101,116,424,901 } },
    { 2032, { 210,211,225,313,612,812,919,1012,120,204,412,820 } },
    { 2033, { 130,131,214,302,601,801,908,1001,108,123,402,809 } },
    { 2034, { 218,219,305,321,620,820,927,1020,127,211,421,828 } },
    { 2035, { 207,208,222,311,610,810,916,1009,116,131,410,818 } },
    { 2036, { 127,128,211,228,530,828,1004,1027,105,120,330,905 } },
    { 2037, { 214,215,301,318,618,817,924,1017,123,207,418,825 } },
    { 2038, { 203,204,218,307,607,807,913,1007,112,127,407,815 } },
    { 2039, { 123,124,207,224,527,826,1002,1026,102,117,327,903 } },
    { 2040, { 211,212,226,314,614,814,920,1014,121,205,413,822 } },
    { 2041, { 131,201,215,303,603,803,910,1003,110,125,403,811 } },
};
/* 某一天上的节日日期。tab: 0=公历固定 · 1=第N个周X(可 plus 天) · 2=节气(视黄经) · 3=农历表 · 4=复活节
   回假 = 该年没有这一项 (农历表外年份 / 该自然年确实没有) */
static bool XjsHolDay(int y, int tab, int idx, int* mo, int* d) {
    if (tab == 0) { *mo = XJS_HOL_FIX[idx].mo; *d = XJS_HOL_FIX[idx].d; return true; }
    if (tab == 1) {
        const XjsTm t = XjsTmAdd(XjsTmNthWd(y, XJS_HOL_WD[idx].mo, XJS_HOL_WD[idx].nth, XJS_HOL_WD[idx].wd),
                                 (LONGLONG)XJS_HOL_WD[idx].plus * XJS_DAY100);
        *mo = t.mo; *d = t.d; return true;
    }
    if (tab == 2) return XjsSolarTermDay(y, XJS_HOL_JQ[idx].deg, mo, d);
    if (tab == 4) { const XjsTm t = XjsEaster(y); *mo = t.mo; *d = t.d; return true; }
    if (tab == 5) {                                     /* 寒食 = 清明前一天 */
        if (!XjsSolarTermDay(y, 15, mo, d)) return false;
        const XjsTm q{ y, *mo, *d, 0, 0 };
        const XjsTm h = XjsTmAdd(q, -XJS_DAY100);
        *mo = h.mo; *d = h.d; return true;
    }
    for (size_t k = 0; k < XJS_N(XJS_HOL_LUN); k++)
        if (XJS_HOL_LUN[k].y == y) {
            const int v = XJS_HOL_LUN[k].d[XJS_HOL_LUNW[idx].col];
            if (!v) return false;                                 /* 该自然年确实没有 (如 2023 年无腊八) */
            *mo = v / 100; *d = v % 100; return true;
        }
    return false;                                                 /* 表外年份 = 不外推 */
}
static bool XjsTsHolidayCore(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    int dir = 0;                                                  /* 0=本年 · +1=往后最近 · -1=往前最近 */
    if (XjsTcAt(c, L"下一个") || XjsTcAt(c, L"下个")) dir = 1;
    else if (XjsTcAt(c, L"上一个") || XjsTcAt(c, L"上个")) dir = -1;
    int tab = -1, idx = -1;
    if (XjsTcAt(c, L"寒食节") || XjsTcAt(c, L"寒食")) { tab = 5; idx = 0; }   /* 清明前一天 */
    else if ((idx = XjsTsLongest(c, XJS_HOL_FIX, XJS_N(XJS_HOL_FIX))) >= 0) tab = 0;
    else if ((idx = XjsTsLongest(c, XJS_HOL_WD, XJS_N(XJS_HOL_WD))) >= 0) tab = 1;
    else if ((idx = XjsTsLongest(c, XJS_HOL_JQ, XJS_N(XJS_HOL_JQ))) >= 0) tab = 2;
    else if (XjsTcAt(c, L"复活节")) { tab = 4; idx = 0; }                     /* 词已消费, 无表下标 */
    else if ((idx = XjsTsLongest(c, XJS_HOL_LUNW, XJS_N(XJS_HOL_LUNW))) >= 0) tab = 3;
    else { c.i = save; return false; }
    c.i += (tab == 0) ? wcslen(XJS_HOL_FIX[idx].w)
           : (tab == 1) ? wcslen(XJS_HOL_WD[idx].w)
           : (tab == 2) ? wcslen(XJS_HOL_JQ[idx].w)
           : (tab == 3) ? wcslen(XJS_HOL_LUNW[idx].w) : 0;
    if (tab == 0 && XJS_HOL_FIX[idx].num) {                       /* "十一号"是 11 号、不是 10月1日 */
        const size_t s = c.i;
        if (XjsTcList(c, XJS_W_NUMUNIT)) { c.i = save; return false; }
        c.i = s;
    }
    /* 假期类后缀: 春节/国庆/五一 按确定性的假期跨度展开 (法定调休年年变, 这里只给
       "节日那几天"的通行口径: 春节=除夕..初六, 国庆=10/1..10/7, 五一=5/1..5/5) */
    bool span = false;
    int spanDays = 0;                 /* 用户自己数了天数 (`国庆那七天`) = 照他写的个数展开 */
    if (XjsTcAt(c, L"假期期间") || XjsTcAt(c, L"黄金周") || XjsTcAt(c, L"假期") ||
        XjsTcAt(c, L"长假") || XjsTcAt(c, L"假日") || XjsTcAt(c, L"那几天") || XjsTcAt(c, L"期间") ||
        XjsTcAt(c, L"那阵子") || XjsTcAt(c, L"那阵")) span = true;   /* `过年那阵` 与 `那几天` 同族 (2026-10-23 语料) */
    else {
        const size_t s = c.i;
        int n = 0;
        /* `国庆七天` 与 `国庆那七天` 同族: `那` 可省 (2026-11-03 审计: 数字量词形整族红) */
        XjsTcAt(c, L"那");
        if (XjsTcNum(c, &n) && n >= 1 && n <= 31 &&
            (XjsTcAt(c, L"天") || XjsTcAt(c, L"日"))) { span = true; spanDays = n; }
        else c.i = s;
    }
    const int y0 = c.yctx ? c.yctx : XjsTmToday().y;
    const XjsTm now = XjsTmToday();
    for (int k = 0; k <= 2; k++) {                                /* 本年 + 往后/往前两年内找得到就停 */
        const int y = dir > 0 ? y0 + k : (dir < 0 ? y0 - k : y0);
        int mo = 0, d = 0;
        if (!XjsHolDay(y, tab, idx, &mo, &d)) continue;
        if (mo < 1 || mo > 12 || d < 1 || d > XjsTmDaysInMonth(y, mo)) continue;
        const XjsTm a{ y, mo, d, 0, 0 };
        if (dir > 0 && XjsTmDiff(a, now) < 0) continue;            /* 已经过去了 → 看下一年 */
        if (dir < 0 && XjsTmDiff(a, now) >= 0) continue;           /* 还没到 → 看上一年 */
        XjsTm start = a;
        int days = 1;
        if (span) {
            if (spanDays > 0) days = spanDays;                   /* `那七天` 按用户写的个数走 */
            else {
            const int lunCol = (tab == 3) ? XJS_HOL_LUNW[idx].col : -1;
            if (tab == 3 && (lunCol == 0 || lunCol == 1)) {          /* 除夕 / 春节 */
                if (lunCol == 1) start = XjsTmAdd(a, -XJS_DAY100);
                days = 7;
            } else if (mo == 10 && d == 1) days = 7;                /* 国庆黄金周 */
            else if (mo == 5 && d == 1) days = 5;                   /* 五一假期 */
            }
        }
        XjsTwSet(*w, start, XjsTmAdd(start, (LONGLONG)days * XJS_DAY100));
        return true;
    }
    c.i = save;
    return false;
}

/* `过春节` / `过中秋` = 春节 / 中秋 —— 挂上"快|临近"那类前导时必须接得住 (`快过春节了`)。
   原样先试, 接不上才吞掉一个 `过` 再试一次, 两次都不成就整段吐回 (`过年` 本身在表里, 第一试就中) */
static bool XjsTsHoliday(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    if (XjsTsHolidayCore(c, w)) return true;
    c.i = save;
    if (XjsTcAt(c, L"过") && XjsTsHolidayCore(c, w)) return true;
    c.i = save;
    return false;
}

/* ==================== 英文写法 ==================== */
/* 收: this/last/previous/prior/next/following/coming + (week|month|year|星期名) · 裸星期名 (friday=本周五)
      · the day before yesterday / the day after tomorrow · 月份名日期 (March 15 · Mar 15, 2026 · 15 March 2026
      · March 2026 · March) · Q1 / 2026 Q3 / Q3 2026 · N days ago (=N天前) · in N days (=未来N天) · 3 days (=最近3天)
   大小写不敏感由 XjsTcEq 保证; 认不出一律整体回退。日历算术全走文件顶部那组公用助手 ——
   这里只是**另一套词表**, 不是第二条实现路径 (语言不同 = 数据不同)。 */
static const struct { const wchar_t* w; int mo; } XJS_EN_MON[] = {
    { L"january", 1 }, { L"jan", 1 }, { L"february", 2 }, { L"feb", 2 }, { L"march", 3 }, { L"mar", 3 },
    { L"april", 4 }, { L"apr", 4 }, { L"may", 5 }, { L"june", 6 }, { L"jun", 6 }, { L"july", 7 },
    { L"jul", 7 }, { L"august", 8 }, { L"aug", 8 }, { L"september", 9 }, { L"sept", 9 }, { L"sep", 9 },
    { L"october", 10 }, { L"oct", 10 }, { L"november", 11 }, { L"nov", 11 }, { L"december", 12 }, { L"dec", 12 },
};
static const struct { const wchar_t* w; int wd; } XJS_EN_WD[] = {   /* wd: 0=周日..6=周六 */
    { L"sunday", 0 }, { L"monday", 1 }, { L"tuesday", 2 }, { L"wednesday", 3 }, { L"thursday", 4 },
    { L"friday", 5 }, { L"saturday", 6 }, { L"sun", 0 }, { L"mon", 1 }, { L"tue", 2 }, { L"tues", 2 },
    { L"wed", 3 }, { L"thu", 4 }, { L"thur", 4 }, { L"thurs", 4 }, { L"fri", 5 }, { L"sat", 6 },
};
static const struct { const wchar_t* w; int off; } XJS_EN_REL[] = {
    { L"this", 0 }, { L"last", -1 }, { L"previous", -1 }, { L"prior", -1 },
    { L"next", 1 }, { L"following", 1 }, { L"coming", 1 },
};
/* 英文数字: a/an/one/.../twelve 与阿拉伯串 (B 段里的 `a week ago` / `one week ago`) */
static bool XjsTcEnNum(XjsTc& c, int* out) {
    if (XjsTcNum(c, out)) return true;
    static const struct { const wchar_t* w; int v; } N[] = {
        { L"twelve", 12 }, { L"eleven", 11 }, { L"ten", 10 }, { L"nine", 9 }, { L"eight", 8 },
        { L"seven", 7 }, { L"six", 6 }, { L"five", 5 }, { L"four", 4 }, { L"three", 3 },
        { L"two", 2 }, { L"one", 1 }, { L"an", 1 }, { L"a", 1 }, { NULL, 0 }
    };
    const size_t save = c.i;
    for (const auto* q = N; q->w; q++) {
        const size_t n = wcslen(q->w);
        if (c.n - c.i >= n && _wcsnicmp(c.s + c.i, q->w, n) == 0) {
            const wchar_t nx = (c.i + n < c.n) ? c.s[c.i + n] : 0;
            if (nx == 0 || nx == L' ' || nx == L'\t') { c.i += n; *out = q->v; return true; }
        }
    }
    c.i = save;
    return false;
}

static bool XjsTsEnglish(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    const XjsTm today = XjsTmToday();
    XjsTcFiller(c);
    /* A) (the) day before yesterday / (the) day after tomorrow */
    {
        const size_t s = c.i;
        if (XjsTcAt(c, L"the ")) {
            if (XjsTcAt(c, L"day before yesterday")) {
                const XjsTm d = XjsTmAdd(today, -2 * XJS_DAY100);
                XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100)); return true;
            }
            if (XjsTcAt(c, L"day after tomorrow")) {
                const XjsTm d = XjsTmAdd(today, 2 * XJS_DAY100);
                XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100)); return true;
            }
            c.i = s;
        }
        if (XjsTcAt(c, L"day before yesterday")) {
            const XjsTm d = XjsTmAdd(today, -2 * XJS_DAY100);
            XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100)); return true;
        }
        if (XjsTcAt(c, L"day after tomorrow")) {
            const XjsTm d = XjsTmAdd(today, 2 * XJS_DAY100);
            XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100)); return true;
        }
    }
    /* A2) last night / tonight / this morning / this afternoon / this evening —— 固定的日+时段 */
    {
        const size_t s = c.i;
        struct P { const wchar_t* w; int dayOff, lo, hi; };
        static const P P[] = {
            { L"last night", -1, 18, 24 }, { L"tonight", 0, 18, 24 },
            { L"this morning", 0, 6, 12 }, { L"this afternoon", 0, 12, 18 },
            { L"this evening", 0, 18, 24 }, { NULL, 0, 0, 0 }
        };
        for (const auto* p = P; p->w; p++) {
            const size_t n = wcslen(p->w);
            if (c.n - c.i >= n && _wcsnicmp(c.s + c.i, p->w, n) == 0) {
                c.i += n;
                const XjsTm d = XjsTmAdd(today, (LONGLONG)p->dayOff * XJS_DAY100);
                XjsTwSet(*w, XjsTmAt(d, p->lo, 0), XjsTmAt(d, p->hi, 0));
                return true;
            }
        }
        c.i = s;
    }
    /* B) in/next/last/past/after/before N <unit> · N <unit> ago / before / earlier / later / from now
          · N <unit> 裸写 = 最近N */
    {
        const size_t s = c.i;
        bool inFut = false, past = false, afterOnly = false, beforeOnly = false;
        if (XjsTcAt(c, L"in ")) inFut = true;
        else if (XjsTcAt(c, L"last ") || XjsTcAt(c, L"past ")) past = true;
        else if (XjsTcAt(c, L"next ") || XjsTcAt(c, L"following ") || XjsTcAt(c, L"coming ")) inFut = true;
        else if (XjsTcAt(c, L"after ")) afterOnly = true;
        else if (XjsTcAt(c, L"before ")) beforeOnly = true;
        int n = 0;
        bool got = XjsTcEnNum(c, &n) && n >= 1 && n <= 9999;
        LONGLONG fixed = 0; int months = 0; bool dayUnit = false;
        if (got) {
            XjsTcAt(c, L" ");
            if (!(XjsTcAt(c, L"days") || XjsTcAt(c, L"day"))) {
                if (XjsTcAt(c, L"weeks") || XjsTcAt(c, L"week")) { fixed = (LONGLONG)n * 7 * XJS_DAY100; dayUnit = true; }
                else if (XjsTcAt(c, L"months") || XjsTcAt(c, L"month")) months = n;
                else if (XjsTcAt(c, L"years") || XjsTcAt(c, L"year")) months = n * 12;
                else if (XjsTcAt(c, L"hours") || XjsTcAt(c, L"hour")) fixed = (LONGLONG)n * XJS_HR100;
                else if (XjsTcAt(c, L"minutes") || XjsTcAt(c, L"minute")) fixed = (LONGLONG)n * XJS_MIN100;
                else got = false;
            } else { fixed = (LONGLONG)n * XJS_DAY100; dayUnit = true; }
        }
        if (!got) c.i = s;
        else {
            const bool dayAligned = months > 0 || dayUnit;
            const XjsTm base = dayAligned ? today : XjsTmNow();
            const XjsTm fwd = months > 0 ? XjsTmMonthShift(base, months) : XjsTmAdd(base, fixed);
            const XjsTm bck = months > 0 ? XjsTmMonthShift(base, -months) : XjsTmAdd(base, -fixed);
            if (afterOnly) { w->lo = fwd; w->hasLo = true; return true; }       /* after 3 days = 从那时起 */
            if (beforeOnly) { w->hi = bck; w->hasHi = true; return true; }      /* before 3 days = 更早 */
            if (inFut) { XjsTwSet(*w, base, fwd); return true; }                /* in/next N = 未来N */
            XjsTcFiller(c);
            bool fromNow = false, later = false;
            if (XjsTcAt(c, L"from now")) fromNow = true;
            else if (XjsTcAt(c, L"later")) later = true;
            else if (XjsTcAt(c, L"ago") || XjsTcAt(c, L"before") || XjsTcAt(c, L"earlier")) {
                if (months > 0) { const XjsTm a = XjsTmMonthShift(today, -months); XjsTwSet(*w, a, XjsTmMonthShift(a, 1)); }
                else if (dayAligned) XjsTwSet(*w, bck, XjsTmAdd(bck, XJS_DAY100));
                else XjsTwSet(*w, bck, XjsTmAdd(bck, fixed));
                return true;
            }
            if (fromNow || later) {
                if (months > 0) XjsTwSet(*w, fwd, XjsTmMonthShift(fwd, 1));
                else if (dayAligned) XjsTwSet(*w, fwd, XjsTmAdd(fwd, XJS_DAY100));
                else XjsTwSet(*w, fwd, XjsTmAdd(fwd, fixed));
                return true;
            }
            w->lo = bck; w->hasLo = true; return true;              /* 裸 N days = 最近N (past 同) */
        }
        (void)past;
    }
    /* C) this/last/next/... + week|month|year|星期名; 裸星期名 = 本周那天 (friday = 本周五) */
    {
        const size_t s = c.i;
        int roff = 0;
        const int rb = XjsTsLongest(c, XJS_EN_REL, XJS_N(XJS_EN_REL));
        if (rb >= 0) { roff = XJS_EN_REL[rb].off; c.i += wcslen(XJS_EN_REL[rb].w); XjsTcFiller(c); }
        const int wb = XjsTsLongest(c, XJS_EN_WD, XJS_N(XJS_EN_WD));
        if (XjsTcAt(c, L"weekends") || XjsTcAt(c, L"weekend")) {
            const XjsTm mon = XjsTmAdd(XjsTmMonday(today), (LONGLONG)roff * 7 * XJS_DAY100);
            const XjsTm sat = XjsTmAdd(mon, 5 * XJS_DAY100);
            XjsTwSet(*w, sat, XjsTmAdd(sat, 2 * XJS_DAY100)); return true;
        }
        if (XjsTcAt(c, L"weeks") || XjsTcAt(c, L"week")) {
            /* last week monday = 上一周的周一 (先看周后有没有星期名, 有就收窄到那一天) */
            const size_t afterWeek = c.i;
            XjsTcFiller(c);
            const int wb2 = XjsTsLongest(c, XJS_EN_WD, XJS_N(XJS_EN_WD));
            if (wb2 >= 0) {
                c.i += wcslen(XJS_EN_WD[wb2].w);
                const XjsTm mon = XjsTmAdd(XjsTmMonday(today), (LONGLONG)roff * 7 * XJS_DAY100);
                const XjsTm d = XjsTmAdd(mon, (LONGLONG)((XJS_EN_WD[wb2].wd + 6) % 7) * XJS_DAY100);
                XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100)); return true;
            }
            c.i = afterWeek;
            const XjsTm mon = XjsTmAdd(XjsTmMonday(today), (LONGLONG)roff * 7 * XJS_DAY100);
            XjsTwSet(*w, mon, XjsTmAdd(mon, 7 * XJS_DAY100)); return true;
        }
        if (XjsTcAt(c, L"months") || XjsTcAt(c, L"month")) {
            const XjsTm first = XjsTmMonthShift(XjsTmMonthStart(today), roff);
            XjsTwSet(*w, first, XjsTmMonthShift(first, 1)); return true;
        }
        if (XjsTcAt(c, L"years") || XjsTcAt(c, L"year")) {
            const int y = today.y + roff;
            XjsTwSet(*w, XjsTm{ y, 1, 1, 0, 0 }, XjsTm{ y + 1, 1, 1, 0, 0 });
            c.yctx = y; return true;
        }
        if (wb >= 0) {
            c.i += wcslen(XJS_EN_WD[wb].w);
            const XjsTm mon = XjsTmAdd(XjsTmMonday(today), (LONGLONG)roff * 7 * XJS_DAY100);
            const XjsTm d = XjsTmAdd(mon, (LONGLONG)((XJS_EN_WD[wb].wd + 6) % 7) * XJS_DAY100);
            XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100)); return true;
        }
        c.i = s;
    }
    /* D) Q3 / 2026 Q3 / Q3 2026 */
    {
        const size_t s = c.i;
        int q = 0, yq = 0;
        if (XjsTcAt(c, L"Q") && XjsTcNum(c, &q) && (q < 1 || q > 4)) q = 0;
        if (!q) {                                                  /* 年头在前: 2026 Q3 */
            c.i = s;
            int v = 0;
            const size_t s2 = c.i;
            if (XjsTcNum(c, &v) && v >= 1900 && v <= 2999) {
                XjsTcFiller(c);
                if (XjsTcAt(c, L"Q")) { if (!(XjsTcNum(c, &q) && q >= 1 && q <= 4)) q = 0; else yq = v; }
            }
            if (!q) c.i = s2;
        } else {
            XjsTcFiller(c);                                        /* 年尾在后: Q3 2026 */
            int v = 0;
            const size_t s3 = c.i;
            if (XjsTcNum(c, &v) && v >= 1900 && v <= 2999) yq = v; else c.i = s3;
        }
        if (q) {
            const int y = yq ? yq : (c.yctx ? c.yctx : today.y);
            const XjsTm first{ y, 1, 1, 0, 0 };
            XjsTwSet(*w, XjsTmMonthShift(first, (q - 1) * 3), XjsTmMonthShift(first, q * 3));
            if (yq) c.yctx = yq;
            return true;
        }
        c.i = s;
    }
    /* E) 月份名日期: March 15 · Mar. 15, 2026 · 15 March 2026 · 15th of March · March the 15th
          · March 2026 · March */
    {
        size_t s = c.i;
        XjsTcAt(c, L"the ");                                       /* the 15th of March */
        s = c.i;
        int mo = 0, dd = 0, yy = 0;
        const int mb = XjsTsLongest(c, XJS_EN_MON, XJS_N(XJS_EN_MON));
        if (mb >= 0) {
            mo = XJS_EN_MON[mb].mo; c.i += wcslen(XJS_EN_MON[mb].w);
            XjsTcAt(c, L".");                                      /* Mar. / Sept. */
            XjsTcFiller(c);
            XjsTcAt(c, L"the ");                                   /* March the 15th */
            XjsTcFiller(c); XjsTcAt(c, L","); XjsTcFiller(c);
            int v = 0;
            const size_t s2 = c.i;
            if (XjsTcNum(c, &v)) {
                if (v >= 1000) yy = v;
                else if (v >= 1 && v <= 31) {
                    dd = v;
                    XjsTcAt(c, L"st"); XjsTcAt(c, L"nd"); XjsTcAt(c, L"rd"); XjsTcAt(c, L"th");
                    XjsTcFiller(c); XjsTcAt(c, L","); XjsTcFiller(c);
                    int y3 = 0;
                    const size_t s3 = c.i;
                    if (XjsTcNum(c, &y3) && y3 >= 1000 && y3 <= 2999) yy = y3; else c.i = s3;
                } else c.i = s2;
            }
        } else {
            int v = 0;
            const size_t s2 = c.i;
            if (XjsTcNum(c, &v) && v >= 1 && v <= 31) {
                XjsTcAt(c, L"st"); XjsTcAt(c, L"nd"); XjsTcAt(c, L"rd"); XjsTcAt(c, L"th");
                XjsTcFiller(c);
                XjsTcAt(c, L"of ");                                /* 15th of March */
                XjsTcFiller(c);
                const int mb2 = XjsTsLongest(c, XJS_EN_MON, XJS_N(XJS_EN_MON));
                if (mb2 >= 0) {
                    dd = v; mo = XJS_EN_MON[mb2].mo; c.i += wcslen(XJS_EN_MON[mb2].w);
                    XjsTcAt(c, L".");
                    XjsTcFiller(c); XjsTcAt(c, L","); XjsTcFiller(c);
                    int y3 = 0;
                    const size_t s3 = c.i;
                    if (XjsTcNum(c, &y3) && y3 >= 1000 && y3 <= 2999) yy = y3; else c.i = s3;
                } else c.i = s2;
            } else c.i = s2;
        }
        if (mo) {
            const int y = yy ? yy : (c.yctx ? c.yctx : today.y);
            if (dd && dd > XjsTmDaysInMonth(y, mo)) { c.i = save; return false; }
            if (dd) {
                const XjsTm lo{ y, mo, dd, 0, 0 };
                XjsTwSet(*w, lo, XjsTmAdd(lo, XJS_DAY100));
            } else {
                const XjsTm lo{ y, mo, 1, 0, 0 };
                XjsTwSet(*w, lo, XjsTmMonthShift(lo, 1));
            }
            c.yctx = y;
            return true;
        }
        c.i = s;
    }
    c.i = save;                                                    /* 一句英文也没接上 */
    return false;
}

/* 季节段: 春|夏|秋|冬 及其口语形 [+ 天|季|季节] (后缀可省, `去年冬` 合法)
   春 [3-01,6-01) · 夏 [6-01,9-01) · 秋 [9-01,12-01) · 冬 [12-01,次年3-01)
   冬天跨年: 锚点恒取"该年1月1日"再用 XjsTmMonthShift 平移到 12月 与 次年3月 —— 从年初正向数,
   不会碰到"从年末回数"的越界问题 (先减月份再归一才是坑)。年份 = yctx (`去年冬天`) 否则今年;
   裸 `冬天` 在 10 月问 = 本年 12-01 起的那个冬天, 不是去年那个 (用户要的是"下一个"直觉)。 */
static const struct { const wchar_t* w; int season; } XJS_SEASONW[] = {
    /* `开春/入夏/入秋/入冬` = "进入那一季"的口语 (2026-10-23 真实语料: `开春拍的照片`/
       `入秋以后下的电影`/`去年入冬存的` 全红而 `春天拍的照片` 正常) */
    { L"开春", 0 }, { L"入春", 0 }, { L"初春", 0 }, { L"暮春", 0 }, { L"春天", 0 }, { L"春季", 0 }, { L"春", 0 },
    { L"入夏", 1 }, { L"初夏", 1 }, { L"盛夏", 1 }, { L"夏天", 1 }, { L"夏季", 1 }, { L"夏", 1 },
    { L"入秋", 2 }, { L"初秋", 2 }, { L"深秋", 2 }, { L"秋天", 2 }, { L"秋季", 2 }, { L"秋", 2 },
    { L"入冬", 3 }, { L"寒冬", 3 }, { L"隆冬", 3 }, { L"初冬", 3 }, { L"冬天", 3 }, { L"冬季", 3 }, { L"冬", 3 },
};
static bool XjsTsSeason(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    const int best = XjsTsLongest(c, XJS_SEASONW, XJS_N(XJS_SEASONW));
    if (best < 0) return false;
    c.i += wcslen(XJS_SEASONW[best].w);
    /* 单字季节后面紧跟 分/至 = 节气 (春分/秋分/夏至/冬至), 跟 节 = 节日 (春节),
       跟 游 = 出游活动 (春游/秋游) —— 都不是"那一季" (2026-10-24 语料:
       `今年春游拍的照片` 的 `春` 曾被季节段吃掉, 残段 `游拍的照片` 没人认) */
    if (wcslen(XJS_SEASONW[best].w) == 1 && c.i < c.n &&
        (c.s[c.i] == L'分' || c.s[c.i] == L'至' || c.s[c.i] == L'节' || c.s[c.i] == L'游')) { c.i = save; return false; }
    XjsTcFiller(c);
    const size_t sfx = c.i;
    if (!(XjsTcAt(c, L"季节") || XjsTcAt(c, L"季") || XjsTcAt(c, L"天"))) c.i = sfx;
    const int y = c.yctx ? c.yctx : XjsTmToday().y;
    static const int M1[4] = { 3, 6, 9, 12 }, M2[4] = { 6, 9, 12, 15 };
    const XjsTm first{ y, 1, 1, 0, 0 };
    w->lo = XjsTmMonthShift(first, M1[XJS_SEASONW[best].season] - 1);
    w->hi = XjsTmMonthShift(first, M2[XJS_SEASONW[best].season] - 1);
    w->hasLo = w->hasHi = true;
    /* `入秋以后` = 从入秋(9/1)起, 不是从秋末(12/1)起: `入/开` 打头的词说的是**进入那一季**
       这个动作, 它的"以后/后/之前"都该锚在窗口起点 (`开春以来` 走 use==2 一直是对的;
       `入秋以后` 走 use==1 曾落到 >= 秋末, 意思正好反了)。普通季节词 (春天/深秋) 不锚 */
    if (XJS_SEASONW[best].w[0] == L'入' || XJS_SEASONW[best].w[0] == L'开') w->startAnchor = true;
    return true;
}

/* 日期段的"左右" = 两侧各放宽**一个同精度单位** (日→1天, 月/季→1月, 年→1年) —— 与钟点段的
   "3点左右 = ±1小时"同一条口径, 别给日期段拍一个固定天数。
   `左右|前后` 后面带数量时按那个数量放宽 (`中秋节前后三天` = 前后各 3 天, 含当天 = 7 天;
   `3月15日左右10天`), 单位只收 天/日/周/星期/礼拜/月/年 —— 2026-10-21 用户实锤这一族读不懂。
   `大约|大概|约` 不接数量: 那句里的 "约3天" 说的是时长不是窗口, 接了就等于替用户拍一个对称区间 */
static void XjsTsDateTol(XjsTc& c, XjsTWin* w) {
    const size_t s = c.i;
    const bool sym = XjsTcPeek(c, L"左右") || XjsTcPeek(c, L"前后");
    if (!XjsTcList(c, XJS_W_TOL) || !(w->hasLo && w->hasHi)) { c.i = s; return; }
    if (sym) {
        const size_t afterTol = c.i;
        XjsTcFiller(c);
        int n = 0;
        LONGLONG d = 0; int months = 0;
        if (XjsTcNum(c, &n) && n >= 1 && n <= 1000) {
            XjsTcAt(c, L"个");                                   /* 左右3个星期 */
            if (XjsTcAt(c, L"天") || XjsTcAt(c, L"日")) d = (LONGLONG)n * XJS_DAY100;
            else if (XjsTcAt(c, L"星期") || XjsTcAt(c, L"礼拜") || XjsTcAt(c, L"周"))
                d = (LONGLONG)n * 7 * XJS_DAY100;
            else if (XjsTcAt(c, L"月")) months = n;
            else if (XjsTcAt(c, L"年")) months = n * 12;
        }
        if (d > 0 || months > 0) {
            w->lo = months > 0 ? XjsTmMonthShift(w->lo, -months) : XjsTmAdd(w->lo, -d);
            w->hi = months > 0 ? XjsTmMonthShift(w->hi, months) : XjsTmAdd(w->hi, d);
            return;
        }
        c.i = afterTol;                                          /* 数量接不上单位 = 不是这一族, 回到默认放宽 */
    }
    const int days = (int)(XjsTmDiff(w->hi, w->lo) / XJS_DAY100);
    if (days <= 1) { w->lo = XjsTmAdd(w->lo, -XJS_DAY100); w->hi = XjsTmAdd(w->hi, XJS_DAY100); }
    else if (days <= 95) { w->lo = XjsTmMonthShift(w->lo, -1); w->hi = XjsTmMonthShift(w->hi, 1); }
    else { w->lo = XjsTmMonthShift(w->lo, -12); w->hi = XjsTmMonthShift(w->hi, 12); }
}

/* 日期段尾部的复指/框定说法 = "就是前面那一段", 不改窗口。必须在**时段**之前吃掉, 否则
   `教师节那天上午` 的"那天"会挡住时段 (2026-10-19)。首段与并集段两个调用点共用这一份表 */
static void XjsTsReindex(XjsTc& c) {
    XjsTcFiller(c);
    static const wchar_t* const RE[] = { L"那一天", L"那天", L"当天", L"当日",
                                         L"的时候", L"时候", L"那时", L"那会儿",
                                         /* `去年那阵的台账` / `过年那阵子`: "那阵(子)" 与 那会儿
                                            同族的复指 (2026-10-30 十万句语料, T_FEST/T_STUDY 池) */
                                         L"那阵子", L"那阵", NULL };
    const size_t s = c.i;
    if (!XjsTcList(c, RE)) c.i = s;
}

/* 临近说法 (`快过年的时候` / `临近春节` / `春节快到了`) = 那个日期**前**的一小段。
   宽度拍 3 天: 与 `几` / `前阵子` / `前几天` 在全模块共用的那个默认值同一条 (2026-10-21 用户定口径)。
   整段是交易式的 —— 前后都没有临近词、或临近词后面接不上日期段，就原样吐回 (`快三点` 那种
   钟点说法仍由时段段的约数词表接) */
static const wchar_t* const XJS_W_NEAR[] = {
    L"快要", L"就要", L"马上要", L"马上", L"眼看要", L"眼看", L"即将", L"临近", L"邻近", L"接近", L"快", NULL
};
static const wchar_t* const XJS_W_NEAR_TAIL[] = { L"快到了", L"就要到了", L"要到了", L"临近了", NULL };
static bool XjsTsApproach(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    const bool lead = XjsTcList(c, XJS_W_NEAR);
    if (lead) XjsTcFiller(c);
    XjsTWin a{};
    if (!XjsTsDateParts(c, &a)) { c.i = save; return false; }
    if (!lead && !XjsTcList(c, XJS_W_NEAR_TAIL)) { c.i = save; return false; }
    XjsTcAt(c, L"了");                                          /* `快过年了` 的尾巴是语气 */
    XjsTsReindex(c);                                            /* `快过年的时候` 的"的时候"复指, 不改窗口 */
    XjsTwSet(*w, XjsTmAdd(a.lo, -3 * XJS_DAY100), a.lo);
    return true;
}

/* ==================== 生肖年 ====================
 * `猴年拍的照片` / `鼠年存的文件`: 生肖年 = 农历年, 从该年春节到下一年春节 (半开区间)。
 * 生肖序 鼠牛虎兔龙蛇马羊猴鸡狗猪, 农历年 y 的生肖 = (y-4) % 12 (2008/2020 都是鼠年)。
 * 春节锚点: 2020 起直接用农历节日表 XJS_HOL_LUN 的春节列 (同一事实源, 不另抄一份);
 * 2008-2019 在农历表之外, 用公开的春节日期补一行 (与节日表 .NET ChineseLunisolarCalendar
 * 同源的公开锚点, 续表/复核时按既有口径再对一遍)。表外年份整族红字 (与节日表同一条铁律)。
 * 同一生肖在覆盖范围内出现多轮, 取**最近一个已经过去的** (查文件天然朝过去看);
 * 全在未来 = 取最近的那个, 由"时间还没到"闸收口。 */
static const struct { int y; unsigned short cny; } XJS_ZODIAC_CNY[] = {
    { 2008, 207 }, { 2009, 126 }, { 2010, 214 }, { 2011, 203 }, { 2012, 123 },
    { 2013, 210 }, { 2014, 131 }, { 2015, 219 }, { 2016, 208 }, { 2017, 128 },
    { 2018, 216 }, { 2019, 205 },
};
static bool XjsTsZodiacCny(int y, int* mo, int* d) {            /* 农历年 y 的春节 (公历月/日) */
    if (y >= 2020 && y <= 2041) {
        for (const auto& e : XJS_HOL_LUN)
            if (e.y == y) { *mo = e.d[1] / 100; *d = e.d[1] % 100; return true; }
        return false;
    }
    for (const auto& e : XJS_ZODIAC_CNY)
        if (e.y == y) { *mo = e.cny / 100; *d = e.cny % 100; return true; }
    return false;
}
static bool XjsTsZodiac(XjsTc& c, XjsTWin* w) {
    static const wchar_t* const Z[] = { L"鼠", L"牛", L"虎", L"兔", L"龙", L"蛇",
                                        L"马", L"羊", L"猴", L"鸡", L"狗", L"猪" };
    const size_t save = c.i;
    int zi = -1;
    for (int k = 0; k < 12; k++) if (XjsTcAt(c, Z[k])) { zi = k; break; }
    if (zi < 0 || !XjsTcAt(c, L"年")) { c.i = save; return false; }
    const XjsTm today = XjsTmToday();
    /* 今天落在哪个农历年: 过了当年春节 = y, 还没到 = y-1 */
    int cnyMo = 0, cnyD = 0;
    int lunarThis = today.y;
    if (XjsTsZodiacCny(today.y, &cnyMo, &cnyD) &&
        (today.mo < cnyMo || (today.mo == cnyMo && today.d < cnyD)))
        lunarThis = today.y - 1;
    int pick = -1;
    for (int y = 2008; y <= 2041; y++)
        if ((y - 4) % 12 == zi && y <= lunarThis && y > pick) pick = y;
    if (pick < 0) {                          /* 覆盖范围内还没有过去的这一轮: 取最近的未来一轮 */
        for (int y = 2008; y <= 2041; y++)
            if ((y - 4) % 12 == zi && (pick < 0 || y < pick)) pick = y;
    }
    int sm = 0, sd = 0, em = 0, ed = 0;
    if (pick < 0 || !XjsTsZodiacCny(pick, &sm, &sd) ||
        !XjsTsZodiacCny(pick + 1, &em, &ed)) { c.i = save; return false; }
    XjsTwSet(*w, XjsTm{ pick, sm, sd, 0, 0 }, XjsTm{ pick + 1, em, ed, 0, 0 });
    c.implicitY = false;
    return true;
}

/* 日期段总入口 (一个循环试完所有形状, 谁先接上算谁; 各段自己负责失败回退) */
static bool XjsTsDate(XjsTc& c, XjsTWin* w) {
    return XjsTsApproach(c, w) || XjsTsDateParts(c, w);
}
static bool XjsTsDateParts(XjsTc& c, XjsTWin* w) {
    c.implicitY = false;                                  /* 只有"月日缺年"的数字日期会把它置真 */
    c.dayWord = false;                                    /* 只有日词段会把它置真 (锚点偏移判据) */
    c.bareDay = false;                                    /* 只有「数字日期」里裸日号那支会置真 */
    /* 节日在季节之前: `春龙节` 不能被单字季节 `春` 先吃成 `龙节` (2026-10-21 审计)。
       节日表没有 `春天/夏天/秋/冬` 这类词, 提前不抢季节; `春节/春分` 本来就在季节段里让位。 */
    return XjsTsDayWord(c, w) || XjsTsWeek(c, w) || XjsTsWeekNo(c, w) || XjsTsHoliday(c, w) ||
           XjsTsSeason(c, w) || XjsTsMonth(c, w) || XjsTsYear(c, w) || XjsTsQuarter(c, w) ||
           XjsTsYearOnly(c, w) || XjsTsEnglish(c, w) || XjsTsDelimDate(c, w) || XjsTsNumDate(c, w) ||
           XjsTsZodiac(c, w);
}

/* 时段/钟点 → 24 小时制换算 (2026-10-19 修正口径):
   · 下午/傍晚 pm=1: 1..11 点 +12 (下午3点=15)
   · 中午/白天 = 下午型 (中午1点=13, 中午12点仍是 12)
   · **钟点已落在时段区间内的不挪** (中午 = [11,13): `中午11点` 曾被 1..11 那条通用支
     +12 成 23:00, 2026-11-07 修 —— 11 本来就是中午, 不是深夜)
   · 晚间 (hi==24) 的 1..3 点 = **次日凌晨** (晚上1点=次日01, 不是 13)
   · 晚间 12 点 = 24:00 = 次日零点
   · 凌晨/半夜 (lo==0) 的 12 点 = 00:00 (早上/上午 的 12 点仍是 12) */
static void XjsTsFixHour(int* h, int mlo, int mhi, int pm) {
    int hh = *h;
    if (pm == 1) {
        /* 子时 hi=25 (跨天到次日一点) 与晚间 hi=24 同一条借位口径 —— 硬编码 ==24 曾把
           `子时1点` 算成 13:00、`子时12点` 算成中午 (2026-10-29 审计) */
        if (hh == 12) { if (mhi >= 24) hh = 24; }
        else if (hh >= 1 && hh <= 3 && mlo >= 18 && mhi >= 24) hh += 24;
        else if (hh >= 1 && hh <= 11 && !(hh >= mlo && hh < mhi)) hh += 12;
    } else if (pm == 0 && hh == 12 && mlo == 0) {
        hh = 0;
    }
    *h = hh;
}

/* 时段: [时段词] [钟点] [到 第二个钟点]? [左右]? —— 只夹窄"整天宽"的窗口。
   `昨天下午3点` · `昨天 15:30` · `昨天上午9点到下午5点` · `15:30到16:45` · `昨天全天` 都走这里 */
static bool XjsTsTime(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    if (!(w->hasLo && w->hasHi && XjsTmDiff(w->hi, w->lo) == XJS_DAY100)) return false;
    XjsTcFiller(c);                                        /* `昨天 15:30` 中间的空格 */
    const XjsTm day = w->lo;
    if (XjsTcAt(c, L"一整天") || XjsTcAt(c, L"全天") || XjsTcAt(c, L"整天")) return true;   /* 整天窗口就是它, 不夹窄 */
    /* 前置约数词: `大约三点` `快三点` `将近三点` —— 只吃词, 窗口仍是那一小时 (不做无根据的偏移) */
    {
        static const wchar_t* const AP[] = {
            L"差不多", L"将近", L"接近", L"大概", L"大约", L"约摸", L"约", L"快", L"近", NULL };
        for (;;) {
            bool cut = false;
            for (const wchar_t* const* p = AP; *p; p++) {
                const size_t n = wcslen(*p);
                if (c.n - c.i > n && _wcsnicmp(c.s + c.i, *p, n) == 0) { c.i += n; cut = true; break; }
            }
            if (!cut) break;
            XjsTcFiller(c);
        }
    }
    int mlo = 0, mhi = 24, pm = 0;
    const bool haveM = XjsTsMeridiem(c, &mlo, &mhi, &pm);
    if (haveM) XjsTcFiller(c);                               /* `下午 3点` / `上午的9点` */
    /* `中午那会儿下的订单` / `上午的时候改的文档`: 时段词后面的复指与日期段同一份表
       (XjsTsReindex), 不吃掉它后面的动词就接不上 (2026-10-25 语料) */
    if (haveM) XjsTsReindex(c);
    int hour = 0, minute = -1;
    const bool haveClock = XjsTsClock(c, &hour, &minute);
    /* **换算必须带 haveM 闸** (与本函数第二段 1675 行 `if (haveM2)` 同一条口径): 没命中中文时段词时
       mlo/pm 还是上面的默认值 (0/0), 而 XjsTsFixHour 的"凌晨/半夜 12 点 = 00:00"判据恰是
       `pm==0 && hh==12 && mlo==0` —— 少了闸, 裸 `昨天12点` `12:30` 被整体挪到 00:xx (差 12 小时)。
       英文 am/pm 已由 XjsTsClock 内部换算 (12pm=12点), 这里不需要再动。
       注意闸只包住换算那一步: 下面 `else if (!haveM)` 是"既无时段也无钟点 = 这里不是时间"的拒绝分支,
       把 haveClock&&!haveM 也赶进去就把 `一点` `3点到5点` 整族判成读不懂 (2026-10-21 矩阵实锤) */
    if (haveClock) { if (haveM) XjsTsFixHour(&hour, mlo, mhi, pm); }
    else if (!haveM) { c.i = save; return false; }                  /* 既无时段也无钟点 = 这里不是时间 */
    XjsTm a{}, b{};
    LONGLONG tol = XJS_HR100;
    bool ranged = false;          /* 钟点后面接了"到X点"区间 (startAnchor 判据要用, 见函数尾) */
    if (haveClock) {                                                   /* 钟点可以为负 (`差一刻零点` = 前一天 23:45) */
        const LONGLONG span = minute >= 0 ? XJS_QUARTER : XJS_HR100;  /* 给到分 = 一刻钟宽, 只给点 = 一小时宽 */
        tol = minute >= 0 ? 30 * XJS_MIN100 : XJS_HR100;
        a = XjsTmAt(day, hour, minute < 0 ? 0 : minute);              /* 24点 = 次日零点 */
        b = XjsTmAdd(a, span);
        const size_t after = c.i;
        XjsTcFiller(c);                                        /* `3点 到 5点` · `3pm to 5pm` */
        if (XjsTsRangeWord(c)) {
            XjsTcFiller(c);
            int dayOff = 0;
            if (XjsTcAt(c, L"次日") || XjsTcAt(c, L"第二天") || XjsTcAt(c, L"明天") ||
                XjsTcAt(c, L"隔天") || XjsTcAt(c, L"转天") || XjsTcAt(c, L"翌日")) {
                dayOff = 1; XjsTcFiller(c);
            }
            int lo2 = 0, hi2 = 24, pm2 = -1, h2 = -1, mi2 = -1;
            const bool haveM2 = XjsTsMeridiem(c, &lo2, &hi2, &pm2);   /* `到下午5点` = 第二段自带时段 */
            if (haveM2) XjsTcFiller(c);
            if (XjsTsClock(c, &h2, &mi2)) {
                if (haveM2) XjsTsFixHour(&h2, lo2, hi2, pm2);
                else {
                    /* 第二段没写时段: 下午/上午型可沿用第一段的半天 (下午3点到5点=15..17);
                       晚间型不 +12 —— `晚上10点到2点` 是次日凌晨 2 点, 交给下面的跨天判定。
                       但**同晚**的第二段裸钟点也不能整个留在上午: 晚间型 (mhi==24) 的 1..11 点
                       抬 12 小时后能落在起点之后就按当晚读 (`晚上8点到10点` = 20..23, 曾被
                       过夜判定抬到次日 11 点圈进整个上午, 2026-11-07 修); 抬不动 (> 起点)
                       才是跨天读法 (`晚上10点到2点` 的 2 = 次日 02)。晚间的 12 点 = 24:00
                       (午夜, 当夜最后一格): `晚上10点到12点` 曾出到次日 13:00 的 13 小时窗 */
                    if (pm == 1 && mhi != 24 && h2 >= 1 && h2 <= 11) h2 += 12;
                    else if (pm == 0 && mlo < 12 && mhi <= 12 && h2 >= 1 && h2 <= 11 && h2 < hour) h2 += 12;
                    else if (pm == 1 && mhi == 24 && h2 >= 1 && h2 <= 11 && h2 + 12 >= hour) h2 += 12;
                    else if (pm == 1 && mhi == 24 && h2 == 12) h2 = 24;
                }
                const XjsTm endDay = XjsTmAdd(day, (LONGLONG)dayOff * XJS_DAY100);
                XjsTm b2 = XjsTmAt(endDay, h2, mi2 < 0 ? 0 : mi2);
                /* h2=24 (午夜) 本身就是终点那一格的右边界, 不再加宽一小时 */
                if (h2 != 24) b2 = XjsTmAdd(b2, mi2 >= 0 ? XJS_QUARTER : XJS_HR100);
                if (dayOff == 0 && XjsTmDiff(b2, a) <= 0 &&
                    ((haveM2 && hi2 <= 12) ||
                     (!haveM2 && ((pm == 1 && mhi == 24) || (!haveM && hour >= 12))))) {
                    b2 = XjsTmAdd(b2, XJS_DAY100);                /* 过夜: 晚上10点到凌晨2点 / 17点到9点 */
                }
                if (XjsTmDiff(b2, a) > 0) {
                    b = b2; ranged = true;                        /* 含终点那一格 (3点到5点 = 3:00..6:00) */
                }
            } else if (haveM2) {
                /* 第二段只写时段 (`晚上到凌晨`): 起点按次日算, 终点用该时段的结束 */
                const XjsTm endDay = XjsTmAdd(day, (LONGLONG)dayOff * XJS_DAY100);
                const XjsTm e2 = hi2 >= 24 ? XjsTmAt(XjsTmAdd(endDay, XJS_DAY100), hi2 - 24, 0)
                                           : XjsTmAt(endDay, hi2, 0);
                XjsTm s2 = XjsTmAt(endDay, lo2, 0);
                if (dayOff == 0 && XjsTmDiff(s2, a) <= 0) s2 = XjsTmAdd(s2, XJS_DAY100);
                XjsTm e3 = e2;
                if (dayOff == 0 && XjsTmDiff(e3, a) <= 0) e3 = XjsTmAdd(e3, XJS_DAY100);
                if (XjsTmDiff(e3, a) > 0) { b = e3; ranged = true; }
            }
        }
        if (!ranged) c.i = after;
    } else {                                                          /* 只给时段 = 那一段区间 */
        a = XjsTmAt(day, mlo, 0);
        /* mhi=24 → 当日末; mhi=25 → 次日一点 (只有跨天的时辰用到, 如 子时 23:00..01:00) */
        b = mhi >= 24 ? XjsTmAt(XjsTmAdd(day, XJS_DAY100), mhi - 24, 0) : XjsTmAt(day, mhi, 0);
        /* `晚上到凌晨` / `上午到下午` = 两个时段词之间的区间 (第二段可再带钟点) */
        const size_t afterRange = c.i;
        XjsTcFiller(c);
        if (XjsTsRangeWord(c)) {
            XjsTcFiller(c);
            int dayOff = 0;
            if (XjsTcAt(c, L"次日") || XjsTcAt(c, L"第二天") || XjsTcAt(c, L"明天") ||
                XjsTcAt(c, L"隔天") || XjsTcAt(c, L"转天") || XjsTcAt(c, L"翌日")) {
                dayOff = 1; XjsTcFiller(c);
            }
            int lo2 = 0, hi2 = 24, pm2 = -1, h2 = -1, mi2 = -1;
            const bool haveM2 = XjsTsMeridiem(c, &lo2, &hi2, &pm2);
            if (haveM2) XjsTcFiller(c);
            const bool haveC2 = XjsTsClock(c, &h2, &mi2);
            XjsTm e2{};
            bool ok = false;
            const XjsTm endDay = XjsTmAdd(day, (LONGLONG)dayOff * XJS_DAY100);
            if (haveC2) {
                if (haveM2) XjsTsFixHour(&h2, lo2, hi2, pm2);
                e2 = XjsTmAdd(XjsTmAt(endDay, h2, mi2 < 0 ? 0 : mi2), mi2 >= 0 ? XJS_QUARTER : XJS_HR100);
                ok = true;
            } else if (haveM2) {
                e2 = hi2 >= 24 ? XjsTmAt(XjsTmAdd(endDay, XJS_DAY100), hi2 - 24, 0) : XjsTmAt(endDay, hi2, 0);
                ok = true;
            }
            if (ok) {
                if (dayOff == 0 && XjsTmDiff(e2, a) <= 0) e2 = XjsTmAdd(e2, XJS_DAY100);
                if (XjsTmDiff(e2, a) > 0) { b = e2; }
                else c.i = afterRange;
            } else c.i = afterRange;
        } else c.i = afterRange;
    }
    const bool widen = XjsTcList(c, XJS_W_TOL) || XjsTcAt(c, L"上下") ||
                       XjsTcAt(c, L"差不多") || XjsTcAt(c, L"将近") || XjsTcAt(c, L"快");
    if (!widen) {
        if (!XjsTcAt(c, L"多"))                             /* `三点多` = 3:00..4:00 那一小时, 只吃词不扩窗 */
            XjsTcAt(c, L"来钟");                            /* `七点来钟` 同义 (2026-10-31 百万句语料) */
    }
    else { a = XjsTmAdd(a, -tol); b = XjsTmAdd(b, tol); }
    /* `下午三点以后` = 从 3 点起 (不是从 4 点起): 单格钟点的"以后/后"锚在**起点**。
       区间 (`3点到5点`) 与只写时段 (`晚上`) 不锚 —— 那两种的"以后"没有合理读法, 维持原样 */
    w->startAnchor = haveClock && !ranged;
    XjsTwSet(*w, a, b);
    return true;
}
/* 多日窗口 + 时段 (`周末下午` `周一到周五早上` `工作日晚上`): 把时段应用到窗口里的**每一天**,
   各占一段 (最后按并集归一; 相邻日之间的夜晚不会被静默圈进来)。
   不是整天宽的窗口 (相对小时等) 或天数过多 ( > 62) = 不接管, 交由调用方沿用原窗口。 */
static bool XjsTsTimeMulti(XjsTc& c, const XjsTWin& base, std::vector<XjsTWin>* out) {
    out->clear();
    if (!(base.hasLo && base.hasHi)) return false;
    if (base.lo.h != 0 || base.lo.mi != 0) return false;
    const LONGLONG span = XjsTmDiff(base.hi, base.lo);
    if (span < XJS_DAY100 || span % XJS_DAY100 != 0) return false;
    const int days = (int)(span / XJS_DAY100);
    if (days < 1 || days > 62) return false;
    const size_t save = c.i;
    XjsTWin one{};
    XjsTwSet(one, base.lo, XjsTmAdd(base.lo, XJS_DAY100));
    if (!XjsTsTime(c, &one)) { c.i = save; return false; }
    const LONGLONG dlo = XjsTmDiff(one.lo, base.lo);
    const LONGLONG dhi = XjsTmDiff(one.hi, base.lo);
    for (int k = 0; k < days; k++) {
        XjsTWin p{};
        p.hasLo = p.hasHi = true;
        p.lo = XjsTmAdd(base.lo, (LONGLONG)k * XJS_DAY100 + dlo);
        p.hi = XjsTmAdd(base.lo, (LONGLONG)k * XJS_DAY100 + dhi);
        if (XjsTmDiff(p.hi, p.lo) <= 0) continue;
        out->push_back(p);
    }
    if (out->empty()) { c.i = save; return false; }
    return true;
}

/* 把"某一段日期 + 一个时段"的时段偏移 (dlo/dhi, 相对当天的零点) 摊到整段日期里的**每一天**:
   `周一到周五早上` = 周一..周五 每天 6..9 各一段 —— 不能折成"周一零点..周五九点" (中间的夜晚会被圈进来)。 */
static void XjsTsExpandTimeSpan(const XjsTWin& span, LONGLONG dlo, LONGLONG dhi, std::vector<XjsTWin>* out) {
    out->clear();
    if (!(span.hasLo && span.hasHi) || span.lo.h != 0 || span.lo.mi != 0) return;
    const LONGLONG total = XjsTmDiff(span.hi, span.lo);
    if (total < XJS_DAY100 || total % XJS_DAY100 != 0) return;
    const int days = (int)(total / XJS_DAY100);
    if (days < 1 || days > 62) return;
    for (int k = 0; k < days; k++) {
        XjsTWin p{};
        p.hasLo = p.hasHi = true;
        p.lo = XjsTmAdd(span.lo, (LONGLONG)k * XJS_DAY100 + dlo);
        p.hi = XjsTmAdd(span.lo, (LONGLONG)k * XJS_DAY100 + dhi);
        out->push_back(p);
    }
}

/* 相对量: [最近|过去|近|前|这] N|几|半 (天|周|星期|礼拜|个月|个季度|小时|分钟|秒|年)
            [内|以内|之内|前|以前|之前]      —— 往回看
          [未来|接下来|后面|今后|往后|将来] N …  —— 往前看 = [现在, 现在+N]
          N …[以后|之后|后]                —— 从那之后 = [现在+N, ∞)
   `N<单位>前` = 往回数 N 个单位后的**那一格** (一格 = 该单位的一个): `3年前` = 三年前那一整年
   (不是"三年前的某一个月"), `2个季度前` = 两个季度宽, `2周前` = 那一整周, `3天前` = 那一天,
   `2小时前` = 两小时前那一小时 —— 与"最近N单位"是两回事, 后者上界开放式 */
/* `三年没动过` / `存了五年以上` (2026-10-23 语料): 从"现在往回数 N 个单位"往前的**开放段**。
   两类说法:
     ① `<存/放/留/保存>了 N 个单位 + 以上|有余|出头|多` = 已经存在至少 N 年 → 创建列
        (创建列没开时宿主按同一套换列规则换到修改列);
     ② `N 个单位 + 没(有)/未 + <动过/改过/打开过/用过/看过>` = 至少 N 时间没碰过
        (列由拆分器按动词选: 动过/改过 → 修改, 打开过 → 访问)。
   **裸 `放了三年`** (没有"以上"也没有"没动过") 意思不定 (正好三年?), 不接 —— 请写 `三年以上`。 */
static bool XjsTsAgoSpan(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    const XjsTm now = XjsTmToday();
    /* `最近三年没动过` / `过去半年没改过` 的前导词不改窗口 ("最近三年没动" ≡ "三年没动"):
       不剥的话 AgoSpan 在 `最` 字上回假, Relative 把 `最近三年` 解成开放式窗口后
       `没动过` 残留整句红 —— 去掉"最近"反而绿, 同一句话两种命 (2026-10-29 补)。
       `前` 不剥: `前三年` 更像"前三年那段时间", 两头说不清 */
    bool peeled = XjsTcList(c, XJS_W_RECENT);
    if (!peeled) peeled = XjsTcAt(c, L"过去");
    if (!peeled) peeled = XjsTcAt(c, L"这");
    if (!peeled) peeled = XjsTcAt(c, L"近");
    (void)peeled;
    /* 小时/分钟族 = 从现在起算的滚动量 (口径同 XjsTsRelative: "天以上对齐零点, 小时以下滚动") */
    const XjsTm cur = XjsTmNow();
    bool exist = false;
    for (const wchar_t* const wd : { L"保存了", L"存了", L"放了", L"留了", L"建了" })
        if (XjsTcAt(c, wd)) { exist = true; break; }
    int n = 0;
    /* `大半个月前存的` / `大半年没动过` 的 `大` 是程度前缀 (比"半"略多), 窗口按"半"拍
       (半本来就近似) —— 不收它 `大半` 卡死数量读取 (2026-10-24 语料, `大半个月` 缺了三轮) */
    const bool half = XjsTcAt(c, L"大半") || XjsTcAt(c, L"半");   /* `半年没改过` / `半个月没动过` */
    if (!half) {
        if (!XjsTcNum(c, &n)) {
            /* `几个月没动过` / `好几个月没动过` 的 `几` = 约数, 按全模块共用的默认 3 */
            static const wchar_t* const VQ[] = { L"好几个", L"好些个", L"好些", L"几个", NULL };
            bool vq = false;
            for (const auto* q = VQ; *q; q++) if (XjsTcAt(c, *q)) { vq = true; break; }
            if (!vq) { c.i = save; return false; }
            n = 3;
        }
        if (n < 1 || n > 100) { c.i = save; return false; }
    }
    if (half) n = 1;
    XjsTcAt(c, L"个");   /* 量词 `个`: `三个小时/2个小时没动过` —— U 表的 `个月` 自带个, 其余单位也要能带 */
    std::wstring u;
    {
        static const wchar_t* const U[] = { L"个月", L"小时", L"钟头", L"星期", L"礼拜",
                                            L"月", L"年", L"周", L"天", L"日", NULL };
        for (const wchar_t* const* p = U; *p; p++) if (XjsTcAt(c, *p)) { u = *p; break; }
    }
    if (u.empty()) { c.i = save; return false; }
    if (exist) {
        bool marked = false;
        for (const wchar_t* const wd : { L"以上", L"有余", L"出头", L"多了", L"多" })
            if (XjsTcAt(c, wd)) { marked = true; break; }
        if (!marked) {
            /* `放了半年没动的` / `存了三年没打开过`: 存放动词 + N + 没动(过) 两族合体 ——
               按没动那族读 (窗口只到 now-N); 早前 exist 分支没有标记就整体回假,
               整句掉进包含档被收成"名字含半年没动的子项" (2026-10-24 语料实锤) */
            XjsTcAt(c, L"都");
            XjsTcAt(c, L"已经");
            if (!(XjsTcAt(c, L"没有") || XjsTcAt(c, L"没") || XjsTcAt(c, L"未"))) { c.i = save; return false; }
            bool verb = false;
            for (const wchar_t* const wd : { L"修改过", L"动过", L"改过", L"打开过", L"用过", L"看过", L"碰过",
                                             L"动", L"改", L"打开", L"用", L"看", L"碰" })
                if (XjsTcAt(c, wd)) { verb = true; break; }
            if (!verb) { c.i = save; return false; }
        }
    } else {
        XjsTcAt(c, L"都");
        XjsTcAt(c, L"已经");
        if (!(XjsTcAt(c, L"没有") || XjsTcAt(c, L"没") || XjsTcAt(c, L"未"))) { c.i = save; return false; }
        bool verb = false;
        for (const wchar_t* const wd : { L"修改过", L"动过", L"改过", L"打开过", L"用过", L"看过", L"碰过",
                                         L"动", L"改", L"打开", L"用", L"看", L"碰" })
            if (XjsTcAt(c, wd)) { verb = true; break; }
        if (!verb) { c.i = save; return false; }
    }
    XjsTm edge{};
    if (u == L"年") edge = XjsTmMonthShift(now, half ? -6 : -12 * n);
    else if (u == L"个月" || u == L"月") edge = half ? XjsTmAdd(now, -15 * XJS_DAY100) : XjsTmMonthShift(now, -n);
    else if (u == L"周" || u == L"星期" || u == L"礼拜") {
        if (half) { c.i = save; return false; }               /* 半周拍不出整天, 不猜 */
        edge = XjsTmAdd(now, -(LONGLONG)n * 7 * XJS_DAY100);
    } else if (u == L"天" || u == L"日") {
        /* `半天没动过` = 至少 12 小时没碰 (滚动); 整 N 天仍对齐日历零点 */
        if (half) edge = XjsTmAdd(cur, -XJS_DAY100 / 2);
        else edge = XjsTmAdd(now, -(LONGLONG)n * XJS_DAY100);
    }
    else edge = XjsTmAdd(cur, half ? -30 * XJS_MIN100 : -(LONGLONG)n * XJS_HR100);   /* 小时/钟头 = 滚动量 */
    w->hasLo = false;
    w->hasHi = true;
    w->hi = edge;
    return true;
}
/* `两个月零三天前` / `一年零两个月前` / `三天零五个小时前`: 两个时间单位用 零/又 串成
   一个相对量。原相对量只吃第一个单位, 后面的 `零三天` 留成残字; 这里在整段入口先接住,
   合成一次偏移。窗口宽度取**最后一个单位**一格 (月/季/年按日历月, 其余按定长)。 */
struct XjsTsCompositePart {
    int months = 0;
    LONGLONG fixed = 0;
    LONGLONG one = 0;
    int unitMonths = 1;
    bool timeUnit = false;
};
static bool XjsTsCompositePartAt(XjsTc& c, XjsTsCompositePart* p) {
    const size_t save = c.i;
    /* `半年零十天前`: 半单位不是数字，但复合量的第一部分允许它；
       只接 `半年` 这一种（半年 = 6 个月），其余半单位仍回原相对量分支。 */
    if (XjsTcAt(c, L"半年")) { p->months = 6; p->unitMonths = 6; return true; }
    int n = 0;
    if (!XjsTcNum(c, &n) || n < 1 || n > 1000) { c.i = save; return false; }
    XjsTcAt(c, L"个");
    std::wstring u;
    static const wchar_t* const U[] = { L"个月", L"季度", L"小时", L"钟头", L"分钟", L"秒钟",
                                        L"星期", L"礼拜", L"年", L"周", L"天", L"日", L"秒", L"月", NULL };
    for (const wchar_t* const* q = U; *q; q++)
        if (XjsTcAt(c, *q)) { u = *q; break; }
    if (u.empty()) { c.i = save; return false; }
    if (XjsTcAt(c, L"半")) { c.i = save; return false; }   /* 半单位仍交给原相对量那一支 */
    if (u == L"年") { p->months = n * 12; p->unitMonths = 12; }
    else if (u == L"个月" || u == L"月") { p->months = n; p->unitMonths = 1; }
    else if (u == L"季度") { p->months = n * 3; p->unitMonths = 3; }
    else if (u == L"周" || u == L"星期" || u == L"礼拜")
        { p->fixed = (LONGLONG)n * 7 * XJS_DAY100; p->one = 7 * XJS_DAY100; }
    else if (u == L"天" || u == L"日")
        { p->fixed = (LONGLONG)n * XJS_DAY100; p->one = XJS_DAY100; }
    else if (u == L"小时" || u == L"钟头")
        { p->fixed = (LONGLONG)n * XJS_HR100; p->one = XJS_HR100; p->timeUnit = true; }
    else if (u == L"分钟")
        { p->fixed = (LONGLONG)n * XJS_MIN100; p->one = XJS_MIN100; p->timeUnit = true; }
    else if (u == L"秒" || u == L"秒钟")
        { p->fixed = (LONGLONG)n * 10000000LL; p->one = 10000000LL; p->timeUnit = true; }
    else { c.i = save; return false; }
    return true;
}
static bool XjsTsCompositeAgo(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    bool lead = XjsTcList(c, XJS_W_RECENT);
    if (!lead) lead = XjsTcAt(c, L"过去");
    if (!lead) lead = XjsTcAt(c, L"近");
    if (!lead) lead = XjsTcAt(c, L"这");
    XjsTsCompositePart a, b;
    if (!XjsTsCompositePartAt(c, &a)) { c.i = save; return false; }
    if (!(XjsTcAt(c, L"零") || XjsTcAt(c, L"又"))) { c.i = save; return false; }
    if (!XjsTsCompositePartAt(c, &b)) { c.i = save; return false; }
    int kind = 0;   /* 0=最近 · 2=以内 · 3=前 · 4=以后 */
    if (XjsTcAt(c, L"以前") || XjsTcAt(c, L"之前") || XjsTcAt(c, L"前")) kind = 3;
    else if (XjsTcAt(c, L"以内") || XjsTcAt(c, L"之内") || XjsTcAt(c, L"内")) kind = 2;
    else if (XjsTcAt(c, L"以后") || XjsTcAt(c, L"之后") || XjsTcAt(c, L"后")) kind = 4;
    if (kind == 0 && !lead) { c.i = save; return false; }
    const XjsTm base = (a.timeUnit || b.timeUnit) ? XjsTmNow() : XjsTmToday();
    XjsTm start = base;
    auto back = [&](const XjsTsCompositePart& p) {
        if (p.months > 0) start = XjsTmMonthShift(start, -p.months);
        if (p.fixed > 0) start = XjsTmAdd(start, -p.fixed);
    };
    back(a);
    back(b);
    if (kind == 3) {
        const XjsTm hi = b.months > 0 ? XjsTmMonthShift(start, b.unitMonths)
                                      : XjsTmAdd(start, b.one > 0 ? b.one : XJS_DAY100);
        XjsTwSet(*w, start, hi);
    } else if (kind == 4) {
        w->lo = start;
        w->hasLo = true;
    } else {
        w->lo = start;
        w->hi = XjsTmNow();
        w->hasLo = w->hasHi = true;
    }
    return true;
}
static bool XjsTsRelative(XjsTc& c, XjsTWin* w) {
    if (XjsTsCompositeAgo(c, w)) return true;
    /* `90年代` 的那 `90年` **不是**"90 年前" (相对量): 数字后面紧跟 `年代` 说的是十年那一段,
       让给日期段 (2026-10-23 实测: 少了这道闸, `90年代的文件` 被读成"1936 年以来" + 残字 `代的文件`) */
    {
        XjsTc q{ c.s, c.i, c.n, 0 };
        int nv = 0;
        if (XjsTcNum(q, &nv) && XjsTcPeek(q, L"年代") && !(q.i + 2 < q.n && q.s[q.i + 2] == L'表')) return false;
    }
    const size_t save = c.i;
    c.implicitY = false;
    const bool vague = XjsTcList(c, XJS_W_VAGUE);                 /* 前些/前阵/这些天/这一段 → 默认 3 天 */
    /* 指示代词 这些 兼作模糊时间前导, 但跟普通名词时是"这些X"的指代, 不是时间
       (`这些iso`/`这些视频` 曾被读成"最近3天的iso" = 假时间窗, 把旧文件全滤掉)。
       记下是不是它: 下面"没单位=默认3天"的兜底对它收紧, 只有跟着 日子/时间 这类时间名词
       才算时间 (这些日子); 显式单位 (这些天/这些个星期) 在上面已认走, 不受影响。
       这几/前些/前几/头几 不收: 它们不在指代剥词表里, 收紧后残串反而谎报别的维 (拍摄参数),
       且 这几 加进剥词表会把量词 张/个 漏进 NAME —— 只修实锤的 这些, 其余留原样。 */
    const std::wstring vagueWord = vague ? std::wstring(c.s + save, c.i - save) : std::wstring();
    const bool vagueDem = vague && vagueWord == L"这些";
    /* 光杆 `最近` (后面没有数量/单位) = 最近7天; 有跨度时它只是普通前导, 与 XJS_W_LEAD 同义 */
    const bool recent = !vague && XjsTcList(c, XJS_W_RECENT);
    const size_t leadAt = c.i;                                   /* 记下前导词原文: 下面是"这/前"还是"最近/过去/近"要分得清 */
    const bool lead = vague ? false : (recent ? true : XjsTcList(c, XJS_W_LEAD));
    const std::wstring leadWord = (vague || recent) ? std::wstring()
                                                    : std::wstring(c.s + leadAt, c.i - leadAt);
    const bool fut = !lead && !vague && XjsTcList(c, XJS_W_LEADFUT);
    /* 比较前缀: `超过3天` = 3天以上 (更早) · `不到3天` = 最近3天 */
    int cmp = 0;
    if (!lead && !fut && !vague) {
        static const wchar_t* const OVER[] = { L"超过", L"多于", L"大于", L"至少", L"不少于", L"不低于", NULL };
        static const wchar_t* const UNDER[] = { L"不到", L"少于", L"小于", L"不超过", L"不足", NULL };
        if (XjsTcList(c, OVER)) cmp = 1;
        else if (XjsTcList(c, UNDER)) cmp = 2;
    }
    /* `一` 紧跟 `个` 不当数量 —— 那是冠词: `这一个星期` 的 一 不是"一周", 整句该归周段 (= 本周)。
       例外: `一个半…` = 1.5 个 (见下面的 个+半 分支)。
       **冠词只在指示词 `这` / `前` 后面成立** (`这一个星期`=本周、`前一个星期`=上周、`前一个月`=上个月);
       `最近/过去/近` 与**裸写**的 `一个X` 里那个 `一` 就是数量 1 ——
       此前裸写也走冠词分支, `个` 不被消费 → c.i 停在 `个`, 底下 `月/小时/季度/星期` 一个都匹配不上,
       于是 `一个月内` / `一个小时` / `一个星期内` / `一个季度` 整族红字, 而 `二个月内` 正常
       (2026-10-23 用户实锤 "一个月内不行, 二个月内却可以")。 */
    const bool yiGe = c.i < c.n && c.s[c.i] == L'一' && c.i + 1 < c.n && c.s[c.i + 1] == L'个';
    /* 冠词条只让给**日期段接得住**的单位 (周/月/季/年): `这一个小时`/`前一个小时` 的 小时
       在日期段没有落脚点, 冠词条把 `个` 留着只会卡死相对量 → 按数量 1 走
       (2026-10-29 实锤 `前一个小时下载的文件` 红 而 `一个小时以内` 绿) */
    bool yiGeArt = yiGe && !recent && (leadWord == L"这" || leadWord == L"前");
    if (yiGeArt) {
        static const wchar_t* const ART_U[] = { L"星期", L"礼拜", L"周", L"季度", L"季", L"个月", L"月", L"年", NULL };
        bool artOk = false;
        for (const wchar_t* const* p = ART_U; *p; p++) {
            const size_t un = wcslen(*p);
            if (c.i + 2 + un <= c.n && _wcsnicmp(c.s + c.i + 2, *p, un) == 0) { artOk = true; break; }
        }
        if (!artOk) yiGeArt = false;
    }
    int n = 0;
    bool half = false, geBa = false, postHalf = false;            /* 个把 = 一个上下 · postHalf = 1.5 个 */
    /* 数量是不是阿拉伯数字 (`25年` 这种年份缩写形状只有 ASCII 写法像, `二十五年` 不会误当年份) */
    const bool asciiNum = c.i < c.n && c.s[c.i] >= L'0' && c.s[c.i] <= L'9';
    /* `大半天前创建的文件夹` / `大半个月前`: `大半` = 略多于半, 窗口按"半"拍 (半本来就近似)。
       只在 `大` 紧跟 `半` 时消费 —— `大前天`/`大后天` 的 `大` 不动 (2026-10-24 语料) */
    if (c.i + 1 < c.n && c.s[c.i] == L'大' && c.s[c.i + 1] == L'半') { c.i += 2; half = true; }
    else if (!XjsTcNum(c, &n)) {
        if (c.i + 1 < c.n) {                                      /* 两三 / 三五 = 口语区间, 取大者 */
            const int d1 = XjsTcDigitVal(c.s[c.i]);
            const int d2 = XjsTcDigitVal(c.s[c.i + 1]);
            if (d1 >= 0 && d2 >= 0) { n = d1 > d2 ? d1 : d2; c.i += 2; }
            else if (XjsTcAt(c, L"几")) n = 3;
            else if (XjsTcAt(c, L"个把")) { n = 1; geBa = true; }
            else if (XjsTcAt(c, L"半")) half = true;
            else if (vague) n = 3;
            else if (recent) n = 7;                               /* 光杆 `最近` = 最近7天 */
            else { c.i = save; return false; }
        } else if (XjsTcAt(c, L"几")) n = 3;
        else if (XjsTcAt(c, L"个把")) { n = 1; geBa = true; }
        else if (XjsTcAt(c, L"半")) half = true;
        else if (vague) n = 3;
        else if (recent) n = 7;                                   /* 光杆 `最近` = 最近7天 */
        else { c.i = save; return false; }
    } else if (n < 1 || n > 1000000) { c.i = save; return false; }
    else {
        /* `3到5天` = 取大者 (与"两三"同口径: 模糊区间按外沿) */
        const size_t mid = c.i;
        if (XjsTcAt(c, L"到") || XjsTcAt(c, L"至") || XjsTcAt(c, L"-") || XjsTcAt(c, L"~") || XjsTcAt(c, L"～")) {
            int b = 0;
            if (XjsTcNum(c, &b) && b >= 1 && b <= 1000000) { if (b > n) n = b; }
            else c.i = mid;
        }
    }
    bool ge = false;
    if (c.i < c.n && c.s[c.i] == L'个') {
        /* 冠词口径: 只有 `这一个X` / `前一个X` 才不消费 `个` (留给周段/月段当"本周/上个月")。
           其余一律按数量 1 走 —— `最近一个月` (recent) 与裸 `一个月内` 都落在这一支 */
        if (yiGeArt) {
            if (c.i + 1 < c.n && c.s[c.i + 1] == L'半') { c.i += 2; ge = true; postHalf = true; }
            /* 一个X (冠词) 不在这里消费, 留给日期段 (这一个星期) */
        } else { c.i++; ge = true; }
    }
    if (ge && !postHalf && XjsTcAt(c, L"半")) postHalf = true;      /* 两个半小时 / 三个半月 */
    /* 数/量词后的 `来` 是约数语气 (`一个来小时前` / `十来天前`): 不剥就卡死单位匹配
       (2026-10-24 语料 `一个来小时前保存的文件` 整句红字)。与包含档 CountAtHead 的
       `来/把` 剥除同一条口径 —— 放在量词 `个` 消费之后, `一个来` 才轮得到它 */
    if (c.i < c.n && c.s[c.i] == L'来') c.i++;
    const double qty = half ? 0.5 : ((double)n + (postHalf ? 0.5 : 0.0));
    LONGLONG fixed = 0, one = 0;                                 /* 两种算法: 定长(天/时/分/秒) vs 日历(月/季/年); one = 该单位的"一格"宽 */
    int months = 0, unitMonths = 1;                              /* `N<单位>前` 取往回数 N 格后的那一格 (见下方"前"分支) */
    bool unit = true, bareQuarter = false, dayUnit = false;
    /* `一年半` / `两天半` / `一周半` / `一个小时半` —— 数量后面再挂"半" (口语 1.5 个单位) */
    if (XjsTcAt(c, L"年半")) { months = n * 12 + 6; unitMonths = 1; }
    else if (XjsTcAt(c, L"周半") || XjsTcAt(c, L"星期半") || XjsTcAt(c, L"礼拜半"))
        { fixed = (LONGLONG)n * 7 * XJS_DAY100 + (XJS_DAY100 * 7) / 2; one = 7 * XJS_DAY100; dayUnit = true; }
    else if (XjsTcAt(c, L"天半")) { fixed = (LONGLONG)n * XJS_DAY100 + 12 * XJS_HR100; one = XJS_DAY100; dayUnit = true; }
    else if (XjsTcAt(c, L"小时半")) { fixed = (LONGLONG)n * XJS_HR100 + 30 * XJS_MIN100; one = XJS_HR100; }
    else if (XjsTcAt(c, L"月半")) { fixed = (LONGLONG)n * 30 * XJS_DAY100 + 15 * XJS_DAY100; one = 30 * XJS_DAY100; dayUnit = true; }
    else if (XjsTcAt(c, L"季度")) { months = (int)(qty * 3 + 0.5); unitMonths = 3; bareQuarter = !ge; }   /* 裸"季度"只在带后缀时归相对量 */
    else if (XjsTcAt(c, L"月")) { if (!ge && !geBa && !postHalf) unit = false;   /* 裸"月"仍只在带量词 (个/个把) 的语境收 */
                                  else if (half || postHalf) { fixed = (LONGLONG)(qty * 30 * XJS_DAY100); one = half ? fixed : XJS_DAY100; dayUnit = true; } else months = n; }
    else if (XjsTcAt(c, L"星期") || XjsTcAt(c, L"礼拜") || XjsTcAt(c, L"周"))
        { fixed = (LONGLONG)(qty * 7 * XJS_DAY100); one = half ? fixed : 7 * XJS_DAY100; dayUnit = true; }
    else if (XjsTcAt(c, L"小时") || ((ge || geBa) && XjsTcAt(c, L"钟头")))
        { fixed = (LONGLONG)(qty * XJS_HR100); one = half ? fixed : XJS_HR100; }
    else if (XjsTcAt(c, L"分钟"))
        { fixed = (LONGLONG)(qty * XJS_MIN100); one = half ? fixed : XJS_MIN100; }
    else if (XjsTcAt(c, L"刻钟"))
        { fixed = (LONGLONG)(qty * 15 * XJS_MIN100); one = half ? fixed : 15 * XJS_MIN100; }
    else if (XjsTcAt(c, L"秒钟") || XjsTcAt(c, L"秒"))
        { fixed = (LONGLONG)(qty * 10000000LL); one = half ? fixed : 10000000LL; }
    else if (XjsTcAt(c, L"天"))
        { fixed = (LONGLONG)(qty * XJS_DAY100); one = half ? fixed : XJS_DAY100; dayUnit = true; }
    else if (XjsTcAt(c, L"年")) { months = (int)(qty * 12 + 0.5); unitMonths = (half || postHalf) ? 1 : 12; }
    else if (vague) {
        /* 指示量词后面没有显式时间单位: 只有跟着 日子/时间 这类时间名词才落"最近3天"
           (前些日子/这些日子); 跟普通名词 (这些iso) 或光杆 (这些) = 指代"这些", 回假交回
           链路当指示代词剥掉 (与 那些 同口径)。用 Peek 不消费, 尾巴留给下面 VAGUETAIL 剥 */
        if (vagueDem && !XjsTcPeek(c, L"日子") && !XjsTcPeek(c, L"时间")) { c.i = save; return false; }
        fixed = (LONGLONG)n * XJS_DAY100; one = XJS_DAY100; dayUnit = true;   /* 前阵子/这一段 后面没单位 = 天 */
    }
    else if (recent) { fixed = (LONGLONG)n * XJS_DAY100; one = XJS_DAY100; dayUnit = true; }  /* 光杆 `最近` = 最近7天 */
    else unit = false;
    if (!unit) { c.i = save; return false; }
    if (vague) XjsTcList(c, XJS_W_VAGUETAIL);                     /* 前阵**子** / 这**些天** / 这一段**的** */
    /* 裸 "N年" 且数字像年份 (2026年) → 交给日期段; "个月/星期" 这类带量词的不会撞 */
    if (!lead && !fut && months > 0 && n >= 100) { c.i = save; return false; }
    /* 天/周/月/季/年 = 对齐日历天零点; 小时/分钟/秒 = 从现在起算的滚动量 (即使 N 小时超过一天!) */
    const bool dayAligned = months > 0 || dayUnit;
    const XjsTm base = dayAligned ? XjsTmToday() : XjsTmNow();
    const XjsTm from = months > 0 ? XjsTmMonthShift(base, -months) : XjsTmAdd(base, -fixed);
    const XjsTm fwd  = months > 0 ? XjsTmMonthShift(base,  months) : XjsTmAdd(base,  fixed);
    if (fut) { XjsTwSet(*w, base, fwd); return true; }             /* 未来N天 = 含今天往后那一段 */

    /* 后缀: 先长词后短词 (以前 先于 前, 及以上 先于 以上) */
    const size_t sufAt = c.i;
    int kind = 0;   /* 0=最近 · 1=更早 · 2=以内 · 3=那一格之前 · 4=以后 · 5=以上(更早) */
    if (cmp == 1) kind = 5;
    else if (cmp == 2) kind = 2;
    else if (XjsTcList(c, XJS_W_BEFORE)) kind = 1;
    else if (XjsTcAt(c, L"以内") || XjsTcAt(c, L"之内") || XjsTcAt(c, L"以里") || XjsTcAt(c, L"内")) kind = 2;
    else if (XjsTcAt(c, L"前")) kind = 3;
    else if (XjsTcList(c, XJS_W_AFTER) || XjsTcAt(c, L"后")) kind = 4;
    else if (XjsTcAt(c, L"及以上") || XjsTcAt(c, L"以上") || XjsTcAt(c, L"开外") || XjsTcAt(c, L"往上")) kind = 5;
    else if (XjsTcAt(c, L"及以下") || XjsTcAt(c, L"以下") || XjsTcAt(c, L"不到") ||
             XjsTcAt(c, L"以里") || XjsTcAt(c, L"往下")) kind = 2;
    else if (XjsTcAt(c, L"左右") || XjsTcAt(c, L"上下") || XjsTcAt(c, L"前后") || XjsTcAt(c, L"多")) kind = 0;
    const bool noSuffix = (c.i == sufAt);
    /* 裸 `25年` / `98年` (两位阿拉伯数字 + 年, 无前导无后缀): 读"最近N年"太宽 (98年 = 1928 年
       以来), 读年份 (2025年/1998年) 又不到四位数的让位线 —— 两种读法都拍不实, 红字不猜
       (2026-11-13 审计)。带前导 (`近25年`)、带后缀 (`25年以内/25年前/25年以上/25年多`) 与
       中文数字写法 (`二十五年`) 照旧走原路; 四位数年份由上面 n>=100 那道闸交给日期段 */
    if (!lead && !fut && cmp == 0 && noSuffix && months > 0 && unitMonths == 12 &&
        asciiNum && n >= 10 && n <= 99) { c.i = save; return false; }
    /* 裸 `一季度` / `2季度` 没有后缀 = 历季, 让日期段去认 (带前/内/以后才按相对量) */
    if (bareQuarter && kind == 0 && !lead && !fut && !vague && !ge && !geBa) { c.i = save; return false; }

    if (kind == 4) { w->lo = fwd; w->hasLo = true; return true; }   /* N天以后 = 从那之后 */
    if (kind == 1 || kind == 5) { w->hi = from; w->hasHi = true; return true; }   /* 更早 / N天以上 */
    if (kind == 2) { w->lo = from; w->hasLo = true; return true; }  /* 以内 / 不到 */
    if (kind == 3) {                                                /* N天前 = 那一段本身 */
        if (months > 0) { const XjsTm a = XjsTmMonthShift(XjsTmToday(), -months); XjsTwSet(*w, a, XjsTmMonthShift(a, unitMonths)); }
        else if (half) { const XjsTm a = XjsTmAdd(base, -2 * fixed); XjsTwSet(*w, a, XjsTmAdd(a, fixed)); }
        else if (!dayAligned && n == 1) {
            /* 滚动单位 N=1 (`一小时前` / `一分钟前`): 起点锚定会把"刚刚"都圈进来
               (= 最近1小时, 与 `过去一小时` 同窗不同义)。终点锚定 = 那一刻**之前**的
               那一格, 与 `半小时前` 的读法一致 (2026-11-03 审计) */
            XjsTwSet(*w, XjsTmAdd(from, -one), from);
        }
        else XjsTwSet(*w, from, XjsTmAdd(from, one));
        return true;
    }
    w->lo = from; w->hasLo = true;                                  /* 无后缀 / 左右 = 最近N */
    return true;
}

/* ==================== 锚点偏移 ==================== */
/* 紧跟在**一个已解析的日期段**后面的偏移短语 —— 相对那个日期，不是相对今天。
   `中秋节的前一天` `3月15日前3天` `国庆的后一周` (2026-10-21 用户实锤前一种整句读不懂)。
   两条认法:
   ① 日词: `前一天` 经口语归一已是 `昨天`, `后一天/下一天/第二天` 已是 `明天` —— 挪到锚点日上去。
      锚点自己就是日词、又没写 `的` 时 (`今天明天` 这种连写) 不认: 那多半是漏了连接词的**并集**,
      挑一侧 = 偷换意思; 带 `的` (`昨天的前一天`) 才是偏移。
   ② `(之前|前|之后|后) N|几 [个] (天|日|周|星期|礼拜|月|年)` = 贴着锚点的**那一段**
      (`春节前三天` = 春节往前 3 天 · `国庆后一周` = 国庆次日往后 7 天)，与今天锚定的前导式 `前3天`
      (= 最近3天) 同一条口径；约数 `几` 用全模块共用的默认值 3。单日说法走 ① 或 `3天前`。
   只认**单日**锚点: 多日锚点 (本周/本月) 后面写 `前几天` 一般指"那一段的**头**几天",
   与这里"往前数 N 天"正好相反, 猜不准就不收 (铁律③)。 */
static bool XjsTsDateShift(XjsTc& c, const XjsTWin& anc, bool ancIsDayWord, XjsTWin* w) {
    if (!(anc.hasLo && anc.hasHi && XjsTmDiff(anc.hi, anc.lo) == XJS_DAY100 &&
          anc.lo.h == 0 && anc.lo.mi == 0)) return false;
    const size_t save = c.i;
    /* 复指块可能已经吞掉了这里的 `的`, 回看原位: 有 `的` 就是"相对那个日期"的明说,
       锚点是日词也照收 (`昨天的前一天` = 前天) */
    size_t bk = save;
    while (bk > 0 && (c.s[bk - 1] == L' ' || c.s[bk - 1] == L'\t')) bk--;
    const bool explicitOf = bk > 0 && c.s[bk - 1] == L'的';
    XjsTcFiller(c);
    /* ① 日词 */
    if (explicitOf || !ancIsDayWord) {
        const size_t s1 = c.i;
        int off = 0;
        if (XjsTsDayWordScan(c, &off) && off != 0) {           /* off==0 (今天/此刻) 不是偏移 */
            const XjsTm d = XjsTmAdd(anc.lo, (LONGLONG)off * XJS_DAY100);
            XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100));
            return true;
        }
        c.i = s1;
    }
    /* ② 那一段的算法: 前 = [锚点 − N单位, 锚点) · 后 = [锚点次日, +N单位) */
    const bool past = XjsTcAt(c, L"之前") || XjsTcAt(c, L"前");
    if (!past && !(XjsTcAt(c, L"之后") || XjsTcAt(c, L"后"))) { c.i = save; return false; }
    /* ②b 序数形: 后(的)?第N天 / 前第N天 = **那单独一天** 的窗口 —— 与 ② 的 N 单位跨度是
       两个意思 (`后三天` = 次日起三天; `后第三天` = 第三天那一天)。不收的话 第三天 落进
       文件名档 = "名字含第三天" 的假条件 (2026-11-11 用户实锤 去年过完年后的第三天)。
       `过完年` 归一成 `春节后` 后面再挂 后 → 连写两个方向词, 一并吃掉。
       窗口: 后第N天 = [锚点次日+(N-1), +1天] (后第一天 = 次日); 前第N天 = [锚点−N, +1天]
       (前第一天 = 前一天, 与日词 `前一天` 同窗)。 */
    {
        const size_t s2 = c.i;
        while (XjsTcAt(c, L"后")) { }                          /* 春节后后 ← `过完年后的` 归一残形 */
        XjsTcAt(c, L"的");
        /* ②b-1 序数形 (先于日词残读: 第二天 现在是日词, 但锚点序数语义要 +N 而不是日词的 +1) */
        int on = 0;
        if (XjsTcAt(c, L"第") && XjsTcNum(c, &on) && on >= 1 && on <= 1000 &&
            (XjsTcAt(c, L"天") || XjsTcAt(c, L"日"))) {
            const XjsTm d = past ? XjsTmAdd(anc.lo, -(LONGLONG)on * XJS_DAY100)
                                 : XjsTmAdd(anc.hi, (LONGLONG)(on - 1) * XJS_DAY100);
            XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100));
            return true;
        }
        /* ②b-2 日词残形: `春节后明天` (手写) —— 日词按**锚点**算 (off 相对今天, 平移到锚点上),
           与 ① 的 `昨天的前一天` 同一条公式 */
        {
            const size_t s3 = c.i;
            int doff = 0;
            if (XjsTsDayWordScan(c, &doff) && doff != 0) {
                const XjsTm d = XjsTmAdd(anc.lo, (LONGLONG)doff * XJS_DAY100);
                XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100));
                return true;
            }
            c.i = s3;
        }
        c.i = s2;
    }
    XjsTcAt(c, L"的");                                        /* `后的三天` 的 的 与序数形同一口 */
    int n = 0;
    if (!XjsTcNum(c, &n)) {
        if (!XjsTcAt(c, L"几")) { c.i = save; return false; }
        n = 3;
    }
    if (n < 1 || n > 1000000) { c.i = save; return false; }
    XjsTcAt(c, L"个");                                        /* 前3个星期 / 后2个月 (量词可省) */
    LONGLONG one = 0; int months = 0;
    if (XjsTcAt(c, L"天") || XjsTcAt(c, L"日")) one = XJS_DAY100;
    else if (XjsTcAt(c, L"星期") || XjsTcAt(c, L"礼拜") || XjsTcAt(c, L"周")) one = 7 * XJS_DAY100;
    else if (XjsTcAt(c, L"月")) months = n;
    else if (XjsTcAt(c, L"年")) months = n * 12;
    else { c.i = save; return false; }
    /* 定长单位按天加减, 月/年走日历平移 (与相对量那套同一分工) */
    auto by = [&](const XjsTm& t, int sign) {
        return months > 0 ? XjsTmMonthShift(t, sign * months)
                          : XjsTmAdd(t, (LONGLONG)sign * n * one);
    };
    XjsTwSet(*w, past ? by(anc.lo, -1) : anc.hi, past ? anc.lo : by(anc.hi, 1));
    return true;
}

/* 算子 (前缀式): 符号 + 明确的 早于/晚于/大于/小于 族 (不到/超过/多于 这类与相对量语义纠缠, 不收) */
static int XjsTsOp(XjsTc& c) {
    if (XjsTcAt(c, L">=") || XjsTcAt(c, L"≥") || XjsTcAt(c, L"≧")) return 2;
    if (XjsTcAt(c, L"<=") || XjsTcAt(c, L"≤") || XjsTcAt(c, L"≦")) return 4;
    if (XjsTcAt(c, L">") || XjsTcAt(c, L"＞")) return 1;
    if (XjsTcAt(c, L"<") || XjsTcAt(c, L"＜")) return 3;
    if (XjsTcAt(c, L"=") || XjsTcAt(c, L"＝")) return 0;
    if (XjsTcAt(c, L"不早于") || XjsTcAt(c, L"不小于") || XjsTcAt(c, L"不低于") ||
        XjsTcAt(c, L"不少于")) return 2;
    if (XjsTcAt(c, L"不晚于") || XjsTcAt(c, L"不大于") || XjsTcAt(c, L"不超过") ||
        XjsTcAt(c, L"不高于")) return 4;
    if (XjsTcAt(c, L"早于") || XjsTcAt(c, L"小于") || XjsTcAt(c, L"低于")) return 3;
    if (XjsTcAt(c, L"晚于") || XjsTcAt(c, L"大于") || XjsTcAt(c, L"高于") ||
        XjsTcAt(c, L"迟于")) return 1;
    return 0;
}
/* 算子 (后缀式) */
static int XjsTsPostOp(XjsTc& c) {
    /* 6 = 至今 (窗口起点 → 现在) · 7 = 吃掉但窗口不变 (`到4月2日之间` / `左右` / `当天`) */
    if (XjsTcAt(c, L"为止") || XjsTcAt(c, L"截止")) return 4;
    if (XjsTcAt(c, L"至今") || XjsTcAt(c, L"到现在") || XjsTcAt(c, L"到今天") ||
        XjsTcAt(c, L"迄今") || XjsTcAt(c, L"迄今为止")) return 6;
    if (XjsTcList(c, XJS_W_BEFORE)) return 3;
    if (XjsTcAt(c, L"以来") || XjsTcAt(c, L"开始") || XjsTcAt(c, L"起")) return 2;   /* 今年以来 / 从昨天开始 */
    if (XjsTcList(c, XJS_W_AFTER)) return 1;
    if (XjsTcAt(c, L"以内") || XjsTcAt(c, L"之内") || XjsTcAt(c, L"以里") || XjsTcAt(c, L"内")) return 5;
    if (XjsTcAt(c, L"前")) return 3;                             /* 春节前 / 月底前 / 3月15日前 */
    if (XjsTcAt(c, L"后")) return 1;                             /* 春节后 / 3月15日后 */
    if (XjsTcAt(c, L"之间") || XjsTcAt(c, L"期间") || XjsTcAt(c, L"中间") ||
        XjsTcAt(c, L"里") || XjsTcAt(c, L"中") ||
        XjsTcAt(c, L"那一天") || XjsTcAt(c, L"那天") || XjsTcAt(c, L"当天") || XjsTcAt(c, L"当日") ||
        XjsTcList(c, XJS_W_TOL) || XjsTcAt(c, L"上下") || XjsTcAt(c, L"多") ||
        XjsTcAt(c, L"差不多") || XjsTcAt(c, L"将近")) return 7;
    return 0;
}
/* `N个月前的今天` = 那天本身（不是"N个月前那一整月"）。`两个月前的今天上午` 的
   时段归到这一天；只认带 `的今天` 的形状，裸 `两个月前` 仍走相对量（那一整月）。 */
static bool XjsTsMonthsAgoToday(XjsTc& c, XjsTWin* w) {
    const size_t save = c.i;
    int n = 0;
    if (!XjsTcNum(c, &n) || n < 1 || n > 1200) { c.i = save; return false; }
    XjsTcAt(c, L"个");
    if (!XjsTcAt(c, L"月")) { c.i = save; return false; }
    if (!XjsTcAt(c, L"前")) { c.i = save; return false; }
    XjsTcAt(c, L"的");
    if (!XjsTcAt(c, L"今天")) { c.i = save; return false; }
    const XjsTm d = XjsTmMonthShift(XjsTmToday(), -n);
    XjsTwSet(*w, d, XjsTmAdd(d, XJS_DAY100));
    return true;
}

/* 连接词: 1=并集 (和/与/及/以及/跟/、/and/or) 2=区间 (到/至/~/～/-/—/to/until/through) */
static int XjsTsJoin(XjsTc& c) {
    if (XjsTcList(c, XJS_W_UNION)) return 1;
    if (XjsTcList(c, XJS_W_RANGE)) return 2;
    if (XjsTcAt(c, L"-")) return 2;
    /* 英文连接词要成词 (带尾空格), 前面由调用方吞过填充词 */
    if (XjsTcAt(c, L"and ") || XjsTcAt(c, L"or ")) return 1;
    if (XjsTcAt(c, L"to ") || XjsTcAt(c, L"until ") || XjsTcAt(c, L"through ")) return 2;
    return 0;
}

/* ==================== 口语归一 (解析前替换成规范写法) ==================== */
/* 只做**等价改写**, 不改变语义: 把「日词 + 时段」这类连写拆成解析器已经认识的形状
   (`昨晚11点` → `昨天晚上11点`), 把"每个X"收成当前周期 (`每周五` → `本周五`)。
   表按长词在前; 替换是纯文本, 用户输入里没有这些词就不会动。 */
static void XjsTsReplaceAll(std::wstring& s, const wchar_t* from, const wchar_t* to) {
    const size_t n = wcslen(from);
    if (!n) return;
    for (size_t p = 0; (p = s.find(from, p)) != std::wstring::npos; ) {
        s.replace(p, n, to);
        p += wcslen(to);
    }
}
/* 带左界的替换: 只在这些两字词**不是**骑在"相对量/方位 + 晚"的接缝上时才认。
   `三天前晚上的照片` 曾无边界地把 `前晚` 换成 `前天 晚上` → 整句碎成没人认的残段,
   拆句器再落一颗 NAME[三天前晚上] 的恒空假条件 (2026-11-05 审计实锤); `以后晚上` 同病
   (`后晚`)。左邻是数字/中文数字/时间单位/关系字 → 这一刀不切, 让 `N天前` + `晚上`
   照原样走既有的相对量 + 时段链路。 */
static void XjsTsReplaceBounded(std::wstring& s, const wchar_t* from, const wchar_t* to) {
    const size_t n = wcslen(from);
    if (!n) return;
    static const wchar_t BADL[] = { L'天', L'日', L'号', L'月', L'年', L'周', L'点', L'时', L'刻',
                                    L'分', L'秒', L'以', L'之', L'后', L'前', L'里', L'中', L'上',
                                    L'下', L'间', L'末', L'初', 0 };
    for (size_t p = 0; (p = s.find(from, p)) != std::wstring::npos; ) {
        if (p > 0) {
            const wchar_t c = s[p - 1];
            if ((c >= L'0' && c <= L'9') || XjsNlIsCnNum(c) || wcschr(BADL, c)) { p += n; continue; }
        }
        s.replace(p, n, to);
        p += wcslen(to);
    }
}
static std::wstring XjsTsNormTextBuild(const std::wstring& in) {
    std::wstring s = in;
    /* `至今/迄今/迄今为止/至今为止/直到现在` **裸句** = "到目前为止" (bare `至今` 只在
       后置算子表里, 没有锚点值就红, 2026-11-03 审计)。**只整句替换** —— `2024年至今`
       的 至今 是后置算子, 全局替换会把它打碎 (2026-11-03 实锤: 归一表整条替换曾让
       `2024年至今` 由绿转红)。`到现在` 不收: 它在 `从周一到现在` 里是后置算子 */
    {
        static const wchar_t* const BARE[] = { L"迄今为止", L"至今为止", L"直到现在", L"迄今", L"至今", NULL };
        for (const wchar_t* const* b = BARE; *b; b++)
            if (_wcsicmp(s.c_str(), *b) == 0) { s = L"目前为止"; break; }
    }
    /* `满N年/满N个月` 的 满 = 凑整语气, 不是取值 (`满一个月之前` = 一个月之前)。
       只剥紧跟数字/中文数字的 满 —— 充满/满足/满分 都不挨着数字 (2026-10-31 百万句语料) */
    for (int pass = 0; pass < 4; pass++) {
        const size_t at = s.find(L'满');
        if (at == std::wstring::npos || at + 1 >= s.size()) break;
        const wchar_t nx = s[at + 1];
        if ((nx >= L'0' && nx <= L'9') || XjsNlIsCnNum(nx)) s.erase(at, 1);
        else break;
    }
    static const struct { const wchar_t* w, * to; } T[] = {
        { L"大前天晚上", L"大前天 晚上" }, { L"大后天晚上", L"大后天 晚上" },
        { L"前天晚上", L"前天 晚上" }, { L"昨天晚上", L"昨天 晚上" },
        { L"大前晚", L"大前天 晚上" }, { L"大后晚", L"大后天 晚上" },
        /* 裸 `前晚/后晚` 不在这张无边界表里 (三字的大前晚/大后晚没这个歧义):
           见下面 XjsTsReplaceBounded 的注释 */
        { L"今夜晚上", L"今天 晚上" }, { L"昨夜晚上", L"昨天 晚上" }, { L"昨晚晚上", L"昨天 晚上" },
        { L"昨晚上", L"昨天 晚上" },
        { L"昨晚", L"昨天 晚上" }, { L"昨夜", L"昨天 晚上" }, { L"昨早", L"昨天 早上" },
        { L"昨晨", L"昨天 早上" }, { L"今早", L"今天 早上" }, { L"今晨", L"今天 早上" },
        { L"今夜", L"今天 晚上" }, { L"今晚上", L"今天 晚上" }, { L"今晚", L"今天 晚上" },
        { L"明早", L"明天 早上" }, { L"明晨", L"明天 早上" },
        { L"明晚上", L"明天 晚上" }, { L"明晚", L"明天 晚上" },
        { L"大前儿个", L"大前儿" }, { L"大后儿个", L"大后儿" },
        /* `前后一天` 必须先归一: 否则下面那行把 `后一天` 换成 `明天`, 整句成了"前明天"没人认得 (2026-10-21)。
           写成 `前后1天` 而不是 `前后` = 多日锚点 ("春节假期前后一天") 要按 1 天放宽, 不是"一个同精度单位" */
        { L"前后一天", L"前后1天" },
        /* `最后一天` 同理得先自保: 否则下面 `后一天 → 明天` 会把它吃成 `最明天`
           (2026-10-23 实锤: `本月最后一天` 一直红字, 追了半天是这一行) */
        { L"最后一天", L"最后1天" }, { L"最末一天", L"最末1天" },
        /* 前夕 = 前一日 (2026-10-21 用户口径): 展成 `前一天` 后由口语归一接着换成 `昨天`,
           正好落进锚点偏移的日词那一支 —— 别再另开一条"前夕"分支 */
        { L"前夕", L"前一天" },
        /* `中秋节过后三天` 的 `过后` = `之后` (锚点偏移段只认 之前/前/之后/后, 2026-10-24 语料);
           `过完年` = 春节过后 (`过X` 形只吞一个 `过`, `完` 没人认);
           `最近一次/上一次` = 上回 (VAGUE `上次` 同窗口, `一次/一回` 是量词残渣) */
        { L"过后", L"之后" }, { L"过完年", L"春节后" }, { L"过完五一", L"五一后" }, { L"过完国庆", L"国庆后" },
        { L"最近一次", L"上次" }, { L"上一次", L"上次" }, { L"头一回", L"上次" },
        /* `跨年夜那天` = 跨年夜 (节日+那天 后缀只在这一条上收: 裸"那天"是回指仍不收,
           泛化的"节日+那天"等语料再点名 —— 2026-10-31 百万句语料) */
        { L"跨年夜那天", L"跨年夜" },
        /* `往前数三周` = 近三周 (今日锚点的过去N周窗口口语数法, 2026-10-31 百万句语料;
           与 DateShift 注释里"多日锚点+前几天"的歧义场景无关 —— 那里猜不准就不收) */
        { L"往前数", L"近" }, { L"往前推", L"近" },
        /* 第二天/前一天/后一天/下一天 **不再盲替换** (2026-11-11): 盲替换把 `春节后第二天`
           劈成 春节后+明天, 锚点偏移只剩 +1, 与序数列 (后第N天 = 锚点+N, 用户实锤
           `去年过完年后的第三天`) 对不上 —— 挪进 XJS_DAYW 日词表: 裸用窗口不变
           (第二天 = 明天), 锚点用法交回偏移/序数那两支 */
        { L"刚才", L"最近10分钟" }, { L"刚刚", L"最近10分钟" }, { L"方才", L"最近10分钟" },
        { L"这会儿", L"最近10分钟" }, { L"这会", L"最近10分钟" },
        /* 每个X = 当前周期 (文件时间没有"周期性日程"的语义, 用户问的是本周期那一段) */
        { L"每个工作日", L"本周工作日" }, { L"每工作日", L"本周工作日" },
        { L"每个季度", L"本季度" }, { L"每一个季度", L"本季度" }, { L"每季度", L"本季度" },
        { L"每半年", L"最近半年" },
        { L"每个周末", L"本周末" }, { L"每个星期", L"本星期" }, { L"每个礼拜", L"本礼拜" },
        { L"每个月", L"本月" }, { L"每一年", L"今年" },
        { L"每天", L"今天" }, { L"每日", L"今天" },
        /* "月底/年底"本身是"那个周期的最后一段", 但"月底前/年底前" = 到那个周期结束为止
           (`月底` 的窗口是 21..月末, 直接加"前"会变成"21号之前")。
           带周期前缀的写法必须整段先替换 (ReplaceAll 没有边界): `今年年底之前` 若只命中
           `年底之前` 会改写成 `今年`+`明年1月1日前` 两段粘死没人认 —— 前缀版窗口与裸写
           完全相同 (今年年底之前 = 明年1月1日前, 2026-10-29 实锤 `今年年底之前保存的` 红) */
        { L"去年年底之前", L"今年1月1日前" }, { L"去年年底前", L"今年1月1日前" },
        { L"去年年末之前", L"今年1月1日前" }, { L"去年年末前", L"今年1月1日前" },
        { L"今年年底之前", L"明年1月1日前" }, { L"今年年底前", L"明年1月1日前" },
        { L"今年年末之前", L"明年1月1日前" }, { L"今年年末前", L"明年1月1日前" },
        { L"明年年底之前", L"后年1月1日前" }, { L"明年年底前", L"后年1月1日前" },
        { L"明年年末之前", L"后年1月1日前" }, { L"明年年末前", L"后年1月1日前" },
        { L"这个月月底之前", L"下个月1日前" }, { L"这个月月底前", L"下个月1日前" },
        { L"本月月底之前", L"下个月1日前" }, { L"本月月底前", L"下个月1日前" },
        { L"本月月末之前", L"下个月1日前" }, { L"本月月末前", L"下个月1日前" },
        { L"这月底之前", L"下个月1日前" }, { L"这月底前", L"下个月1日前" },
        { L"月底之前", L"下个月1日前" }, { L"月底前", L"下个月1日前" },
        { L"月末之前", L"下个月1日前" }, { L"月末前", L"下个月1日前" },
        { L"年底之前", L"明年1月1日前" }, { L"年底前", L"明年1月1日前" },
        { L"年末之前", L"明年1月1日前" }, { L"年末前", L"明年1月1日前" },
        { L"每周", L"本周" }, { L"每星期", L"本星期" }, { L"每礼拜", L"本礼拜" },
        { L"每月", L"本月" }, { L"每年", L"今年" },
        /* 口语同义 (2026-10-23 真实语料: `双休日拍的照片`/`前几日编辑的` 红, 而 `周末`/`前几天` 绿):
           归一化最省 —— `双休日` 不带 周/星期/礼拜 字头, 周段的前缀表接不到它 */
        { L"双休日", L"周末" }, { L"前几日", L"前几天" },
        /* `周一早更新的压缩包` (2026-11-11 普查 slice B): 周X + 单字 早/中/晚 是口语连写,
           展开成 `周X 早上/中午/晚上` 走既有的 日+时段 链路。长词在前, 单字时段不单独收 */
        { L"周一早上", L"周一 早上" }, { L"周二早上", L"周二 早上" }, { L"周三早上", L"周三 早上" },
        { L"周四早上", L"周四 早上" }, { L"周五早上", L"周五 早上" }, { L"周六早上", L"周六 早上" },
        { L"周日早上", L"周日 早上" }, { L"周一早", L"周一 早上" }, { L"周二早", L"周二 早上" },
        { L"周三早", L"周三 早上" }, { L"周四早", L"周四 早上" }, { L"周五早", L"周五 早上" },
        { L"周六早", L"周六 早上" }, { L"周日早", L"周日 早上" },
        { L"周一中午", L"周一 中午" }, { L"周二中午", L"周二 中午" }, { L"周三中午", L"周三 中午" },
        { L"周四中午", L"周四 中午" }, { L"周五中午", L"周五 中午" }, { L"周六中午", L"周六 中午" },
        { L"周日中午", L"周日 中午" },
        { L"周一晚上", L"周一 晚上" }, { L"周二晚上", L"周二 晚上" }, { L"周三晚上", L"周三 晚上" },
        { L"周四晚上", L"周四 晚上" }, { L"周五晚上", L"周五 晚上" }, { L"周六晚上", L"周六 晚上" },
        { L"周日晚上", L"周日 晚上" }, { L"周一晚", L"周一 晚上" }, { L"周二晚", L"周二 晚上" },
        { L"周三晚", L"周三 晚上" }, { L"周四晚", L"周四 晚上" }, { L"周五晚", L"周五 晚上" },
        { L"周六晚", L"周六 晚上" }, { L"周日晚", L"周日 晚上" },
        /* 口语补充 (2026-10-24 语料): `周末两天` 说的还是那个周末 (两 = "那两天"的语气);
           `头两天` = 前几天的口语形, 归到同族模糊档 */
        { L"周末两天", L"周末" }, { L"周末那两天", L"周末" }, { L"头两天", L"前几天" },
        /* 儿化 (`礼拜天儿拍的东西`): 周词的儿化形没人认 (2026-10-30 十万句语料 T_WEEK 池) */
        { L"礼拜天儿", L"礼拜天" }, { L"星期天儿", L"星期天" }, { L"周六儿", L"周六" },
        { L"周日儿", L"周日" }, { L"礼拜六儿", L"礼拜六" },
        /* 节日别名。裸 `农历` 剥除必须排在**整段农历别名之后**: 无边界的全局剥除曾把
           `农历新年` 啃成 `新年` 落到公历元旦 (错一个节日, 2026-10-29 审计) ——
           先把成词的农历说法归一到节日名, 兜底剥除只管 `农历X月X日` 那种残形
           (那种剥完按公历读仍是既有边界, 农历日号锚定没做) */
        { L"农历新年", L"春节" }, { L"农历正月初一", L"正月初一" },
        { L"农历八月十五", L"中秋" }, { L"农历正月十五", L"元宵" },
        { L"大年三十", L"除夕" }, { L"年三十", L"除夕" }, { L"大年夜", L"除夕" },
        { L"腊月初八节", L"腊八节" }, { L"腊月初八", L"腊八" },
        { L"腊月二十三", L"小年" }, { L"腊月廿三", L"小年" }, { L"腊月二十四", L"小年" }, { L"腊月廿四", L"小年" },
        { L"六一儿童节", L"儿童节" }, { L"五四青年节", L"青年节" }, { L"七一建党节", L"建党节" },
        { L"八一建军节", L"建军节" }, { L"十一国庆节", L"国庆节" }, { L"五一劳动节", L"劳动节" },
        { L"双11", L"双十一" }, { L"双12", L"双十二" },
        { NULL, NULL }
    };
    /* 长词先替换: 按表序已经排好 (昨晚 在 昨天晚上 之后; 每个工作日 在 每周 之前) */
    for (const auto* t = T; t->w; t++) XjsTsReplaceAll(s, t->w, t->to);
    /* 两个字的口语日词 (`前晚`=前天晚上 / `后晚`=后天晚上) 单独走带左界那一版:
       三字的大前晚/大后晚上面已经吃掉, 不会有重叠替换 */
    XjsTsReplaceBounded(s, L"前晚", L"前天 晚上");
    XjsTsReplaceBounded(s, L"后晚", L"后天 晚上");
    /* `当前` = 今天, 但 `当前季度/当前月/当前年/当前工作日` 是周期前缀, 不能拆成"今天季…"
       (全局替换会把 XjsTsQuarter/Month/Year/Week 的 `当前` 前缀一起废掉) */
    if (s == L"当前") s = L"今天";
    else if (s.size() > 2 && s.compare(0, 2, L"当前") == 0) {
        const wchar_t c = s[2];
        if (c == L'的' || c == L'下' || c == L'上' || c == L'晚' || c == L'凌' ||
            c == L'早' || c == L'中' || c == L'傍' || c == L'夜' || c == L'白') {
            s.replace(0, 2, L"今天");
        }
    }
    return s;
}
/* 纯函数 (上面那张表逐条替换), 但整表 200+ 条每调用全串扫一遍, 而时间档在拆句器的每个
   切点候选上都会被试一次 —— 语料实测同一句要重放几百遍。线程内 memo, 容量截断。 */
static std::wstring XjsTsNormText(const std::wstring& in) {
    static thread_local std::map<std::wstring, std::wstring> memo;
    if (memo.size() > 16384) memo.clear();
    {
        const auto it = memo.find(in);
        if (it != memo.end()) return it->second;
    }
    const std::wstring out = XjsTsNormTextBuild(in);
    memo[in] = out;
    return out;
}

/* ==================== 对外入口 ==================== */

/* 人话时间 → 完整 SQL (UTF-8)。空串 = 读不懂 = 该胶囊暂不入链 (调用方按"还在打字"处理) */
/* "这一串时间说法落在未来"的标志 (见 XjsNlTimePending): Core 命中一次就置位, 由对外入口清/读。
   thread_local —— 解析在多线程里跑 (拆句器的失败探测), 不能是进程全局 */
static thread_local bool g_timePending = false;

static std::string XjsNlTimeSqlCore(const char* col, const std::wstring& raw) {
    if (!col || raw.empty()) return std::string();
    static const wchar_t* const LABELS[] = {
        L"修改时间", L"创建时间", L"访问时间", L"修改日期", L"创建日期", L"访问日期",
        L"时间", L"日期", L"时候", NULL
    };
    std::wstring s = XjsNlScopeStrip(raw);            /* 剥句首限定前缀 (只要/仅/只要最近3天 …) */
    s = XjsNlStripLeadPhrase(s);                      /* 请/帮我/找/查/显示/列出… */
    s = XjsNlStripLabel(s, LABELS);                   /* 时间在… / 修改时间… */
    s = XjsNlStripTailPleasure(s);                    /* …都行 / 吧 / 啊 */
    s = XjsTsNormText(s);
    /* 前置"到/至/截至/截止到" = 截止到那一段 (与尾部"为止"同义) */
    bool leadUntil = false;
    for (;;) {
        const size_t b = s.size();
        static const wchar_t* const PRE[] = { L"截止到", L"截止至", L"截至", L"截止", NULL };
        for (const wchar_t* const* p = PRE; *p; p++) {
            const size_t n = wcslen(*p);
            if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) { s.erase(0, n); s = XjsNlTrim(s); leadUntil = true; }
        }
        if (s.size() > 1 && (s[0] == L'到' || s[0] == L'至')) { s.erase(0, 1); s = XjsNlTrim(s); leadUntil = true; }
        if (s.size() == b) break;
    }
    if (s.empty()) return std::string();
    XjsTc c{ s.c_str(), 0, s.size() };
    XjsTcFiller(c);
    const int op = XjsTsOp(c);
    XjsTcFiller(c);

    std::vector<XjsTWin> parts;
    XjsTWin a{};
    bool anchShift = false;      /* 本句已用过锚点偏移: 后面并集段里的日词同锚点算, 不再按今天 */
    XjsTWin anchor{};            /* 那个锚点 (被偏移的日期本身) */
    if (XjsTsAgoSpan(c, &a)) {          /* `三年没动过` / `存了五年以上`: 开放段 (只有上界) */
        parts.push_back(a);
    } else if (XjsTsMonthsAgoToday(c, &a)) {
        std::vector<XjsTWin> tp;
        if (XjsTsTimeMulti(c, a, &tp)) parts = tp;
        else parts.push_back(a);
    } else if (XjsTsRelative(c, &a)) {
        /* `三天前的下午` / `一周前的凌晨`: 相对量先闭出那一天/那一周, 时段再摊到
           窗口里的每一天。开放段 (`最近3天`) 没有整天窗口, 不在这里吞时段。 */
        std::vector<XjsTWin> tp;
        if (a.hasLo && a.hasHi && XjsTsTimeMulti(c, a, &tp)) parts = tp;
        else parts.push_back(a);
    } else if (XjsTsDate(c, &a)) {
        if (a.hasLo && a.hasHi) XjsTsReindex(c);            /* `3月15日当天` / `五一那天` = 复指, 不改窗口 */
        /* 锚点偏移必须在**时段**之前: `中秋节前一天下午` 的下午属于偏移出来的那一天, 不是锚点日 */
        XjsTWin sh{};
        if (XjsTsDateShift(c, a, c.dayWord, &sh)) { anchor = a; a = sh; anchShift = true; }
        std::vector<XjsTWin> tp;
        if (XjsTsTimeMulti(c, a, &tp)) parts = tp;
        else parts.push_back(a);
        /* 日期的"左右"只消费一次, 再按同一量摊到多日时段的每一段 */
        if (!parts.empty() && parts[0].hasLo && parts[0].hasHi) {
            const XjsTWin before = parts[0];
            XjsTsDateTol(c, &parts[0]);
            const LONGLONG dlo = XjsTmDiff(parts[0].lo, before.lo);
            const LONGLONG dhi = XjsTmDiff(parts[0].hi, before.hi);
            if (dlo || dhi)
                for (size_t i = 1; i < parts.size(); i++) {
                    if (parts[i].hasLo) parts[i].lo = XjsTmAdd(parts[i].lo, dlo);
                    if (parts[i].hasHi) parts[i].hi = XjsTmAdd(parts[i].hi, dhi);
                }
        }
    } else {                                          /* 只写时段/钟点 = 今天那一段 */
        const XjsTm today = XjsTmToday();
        XjsTwSet(a, today, XjsTmAdd(today, XJS_DAY100));
        std::vector<XjsTWin> tp;
        if (XjsTsTimeMulti(c, a, &tp)) parts = tp;
        else { if (!XjsTsTime(c, &a)) return std::string(); parts.push_back(a); }
    }

    /* 连接: 区间词 (`到 至 ~ -`) = 取跨度含两端; 并集词 (`和 与 及 、 或 或者`) = 各段真并起来。
       两类都可链式 (昨天、今天、明天), 连接词后面接不上时间段就整体回退 */
    for (int guard = 0; guard < 8; guard++) {
        const size_t beforeJoin = c.i;
        XjsTcFiller(c);
        const int jk = XjsTsJoin(c);
        if (!jk) { c.i = beforeJoin; break; }
        XjsTcFiller(c);
        std::vector<XjsTWin> tp;
        bool parsed = false, secondIsDate = false;
        XjsTWin t{};
        /* 已进偏移语境时, 连接词后面的日词**同锚点**算 (`中秋节前一天和后一天` 的"后一天"
           是中秋的第二天, 不是明天) —— 不先试就会被日期段按今天读掉, 静默换意思 */
        if (anchShift && XjsTsDateShift(c, anchor, false, &t)) { tp.push_back(t); parsed = true; }
        else if (XjsTsRelative(c, &t)) { tp.push_back(t); parsed = true; }
        else if (XjsTsDate(c, &t)) {
            secondIsDate = true;
            if (t.hasLo && t.hasHi) XjsTsReindex(c);
            XjsTWin sh2{};                                        /* 这一段自己也可以带锚点偏移 (`和五一前两天`) */
            if (XjsTsDateShift(c, t, c.dayWord, &sh2)) { anchor = t; t = sh2; anchShift = true; }
            std::vector<XjsTWin> tt;
            if (XjsTsTimeMulti(c, t, &tt)) tp = tt;
            else tp.push_back(t);
            if (!tp.empty() && tp[0].hasLo && tp[0].hasHi) {
                const XjsTWin before = tp[0];
                XjsTsDateTol(c, &tp[0]);
                const LONGLONG dlo = XjsTmDiff(tp[0].lo, before.lo);
                const LONGLONG dhi = XjsTmDiff(tp[0].hi, before.hi);
                if (dlo || dhi)
                    for (size_t i = 1; i < tp.size(); i++) {
                        if (tp[i].hasLo) tp[i].lo = XjsTmAdd(tp[i].lo, dlo);
                        if (tp[i].hasHi) tp[i].hi = XjsTmAdd(tp[i].hi, dhi);
                    }
            }
            /* 跨年区间: 右端只写了月日 (没有显式年份) 且落在起点之前 → 滚到次年。
               `12月31日到1月2日` / `去年12月31日到1月2日` 收; `明天到昨天` /
               `本周一到上周五` 不是数字月日 (implicitY 为假) 仍按反序读不懂。 */
            if (jk == 2 && c.implicitY && tp.size() == 1 && !parts.empty()) {
                XjsTWin& e = tp[0];
                XjsTWin acc = parts.front();
                for (size_t i = 1; i < parts.size(); i++) acc = XjsTwSpan(acc, parts[i]);
                const int gap = (12 - acc.lo.mo + e.lo.mo) % 12;   /* 跨年只认"紧挨着年界"的两三个月 */
                if (e.hasLo && e.hasHi && acc.hasLo && XjsTmDiff(e.hi, acc.lo) <= 0 &&
                    e.lo.mo < acc.lo.mo && gap >= 1 && gap <= 2) {
                    e.lo = XjsTmMonthShift(e.lo, 12);
                    e.hi = XjsTmMonthShift(e.hi, 12);
                    c.implicitY = false;
                }
            }
            parsed = true;
        }
        if (!parsed) {
            /* 连接词后面只写时段/钟点 (`昨天上午或下午`): 归到已累积窗口的那一天, 别跳到今天 */
            const XjsTWin& last = parts.back();
            const XjsTm d0 = last.hasLo ? XjsTm{ last.lo.y, last.lo.mo, last.lo.d, 0, 0 } : XjsTmToday();
            XjsTwSet(t, d0, XjsTmAdd(d0, XJS_DAY100));
            if (!XjsTsTime(c, &t)) { c.i = beforeJoin; break; }
            tp.push_back(t);
        }
        if (jk == 2) {                                            /* 区间: 把已累积的各段折成一条跨度 */
            XjsTWin acc = parts.front();
            for (size_t i = 1; i < parts.size(); i++) acc = XjsTwSpan(acc, parts[i]);
            XjsTWin te = tp.front();
            for (size_t i = 1; i < tp.size(); i++) te = XjsTwSpan(te, tp[i]);
            /* 右端**只写日号**又算在起点之前 (`1月31日到2日` / `3月15日到2日`) = **下个月**那个日号:
               裸日号自己没有月份, 承左端月份是这句话唯一的读法, 与"反序区间读不懂"不冲突
               (显式写了月份的 `3月15日到2月1日` 仍按反序红字) */
            if (c.bareDay && secondIsDate && acc.hasLo && tp.size() == 1 && tp[0].hasLo && tp[0].hasHi &&
                XjsTmDiff(tp[0].lo, acc.lo) <= 0) {
                tp[0].lo = XjsTmMonthShift(tp[0].lo, 1);
                tp[0].hi = XjsTmMonthShift(tp[0].hi, 1);
                te = tp[0];
                t = tp[0];    /* 同步给下面的多日+时段展开用: 不同步会拿滚之前的日期去摊时段 */
            }
            /* 反序区间 = 读不懂, 与钟点区间 `5点到3点` 同一条闸 (用跨年滚动后的 tp 判:
               `12月31日到1月2日` 已滚到次年, 不再算反序) */
            if (acc.hasLo && te.hasHi && XjsTmDiff(te.hi, acc.lo) <= 0) { c.i = beforeJoin; break; }
            /* `周一到周五早上` = 时段摊到区间里的每一天 (右端只写了一个日期 + 一个时段时) */
            if (secondIsDate && tp.size() == 1 && t.hasLo && t.hasHi &&
                XjsTmDiff(t.hi, t.lo) == XJS_DAY100) {
                const LONGLONG dlo = XjsTmDiff(tp[0].lo, t.lo);
                const LONGLONG dhi = XjsTmDiff(tp[0].hi, t.lo);
                if (dlo != 0 || dhi != XJS_DAY100) {
                    const XjsTWin comb = XjsTwSpan(acc, t);
                    std::vector<XjsTWin> ex;
                    XjsTsExpandTimeSpan(comb, dlo, dhi, &ex);
                    if (!ex.empty()) { parts = ex; continue; }
                }
            }
            parts.clear();
            parts.push_back(XjsTwSpan(acc, te));
        } else parts.insert(parts.end(), tp.begin(), tp.end());   /* 并集: 收尾时再并相接的 */
    }
    XjsTwNorm(parts);
    if (parts.empty()) return std::string();
    XjsTWin w = parts.front();
    for (size_t i = 1; i < parts.size(); i++) w = XjsTwSpan(w, parts[i]);
    int post = 0;
    if (!op) { const size_t s2 = c.i; XjsTcFiller(c); post = XjsTsPostOp(c); if (!post) c.i = s2; }
    if (leadUntil && !op && !post) post = 4;          /* 截至3月15日 = 到那天结束为止 */
    if (post == 6) {                                  /* 至今 = 窗口起点 → 现在 */
        w.hi = XjsTmNow(); w.hasHi = true; post = 0;
        parts.clear();
        parts.push_back(w);
    } else if (post == 7) post = 0;                   /* 吃掉但窗口不变 */
    /* 尾部的语义修饰词 (`最近3天下载的` / `上周改过的文件`): 只判"说得通说不通", 不参与窗口计算
       (列由档位定, 词只用来拦明显换意思的组合)。位置在算子/后置语之后, 所以 `最近3天以前下载的`
       与 `最近3天下的` 都收得到; 出现在窗口**之前**的 (`下载的最近3天`) 走到这里已无可吃 → 读不懂 */
    const int vm = XjsTsVerbMod(c, XjsTsColKind(col));
    if (vm < 0) return std::string();                 /* 有词但与本列冲突 = 不猜, 读完不懂 */
    XjsTcFiller(c);
    if (c.i < c.n) return std::string();              /* 尾部还有没吃掉的文字 = 读不懂 */
    /* 出口校验: 任何一侧界算出了越界年/月 = 整条按读不懂处理 (拼出来的串引擎编译不过) */
    for (const XjsTWin& p : parts) if (!XjsTwSane(p)) return std::string();

    /* 码 5 = `X内/以内/之内`: 段本身两侧有界就整段保留 (`本周内` = 本周一..下周一, 曾丢上界
       把下周三之后的文件也召进来);只有一侧的 (相对量那种) 退成"从该侧算起" */
    int use = op ? op : post;
    if (use) {                                              /* 算子/后置语作用在整体跨度上 */
        parts.clear();
        parts.push_back(w);
    }
    if (use == 5 && !(w.hasLo && w.hasHi)) use = 2;
    /* `月底下载的` / `明天修改的` / `下个月新建的` / `明年拍的照片`: 窗口**整段落在现在之后**。
       文件不可能在还没到的时刻被下载或修改, 这条查询恒空, 而用户从空结果里看不出是自己说错了时间
       (2026-11-04 用户点名: 应当红字告知, 但仍要照常运行)。
       判据 = 每一段的**最早时刻**都晚于现在; `…以前/之前`(use 3/4) 含过去, 永远说得通, 不判;
       `未来3天` 的 lo 就是"现在这一分钟", 不是严格晚于现在 —— 它明说了往前看, 也不判。
       命中 = 按"读不懂"返回空 (胶囊红字、不入链, 其余条件照跑), 另置 g_timePending 让上层把
       文案说成"这个时间还没到"而不是"读不懂"。 */
    {
        bool pending = !parts.empty();
        if (use != 3 && use != 4) {
            const XjsTm now = XjsTmNow();
            for (const auto& p : parts) {
                if (!p.hasLo) { pending = false; break; }        /* 只有上界 = 说的是"以前", 含过去 */
                if (XjsTmDiff(p.lo, now) <= 0) { pending = false; break; }
            }
        } else {
            pending = false;
        }
        if (pending) { g_timePending = true; return std::string(); }
    }
    const std::string C = col, HEAD = XJS_SQL_ALLTABLE " WHERE ";
    if (use == 1) {
        /* 单格钟点 (`下午三点以后` = >= 3:00) 与进入式季节 (`入秋以后` = >= 9/1) 的"以后"
           锚在窗口**起点**; 其余 (`春节后` = 春节那天结束之后) 仍从 hi 算 */
        if (w.startAnchor && w.hasLo) return HEAD + C + " >= " + XjsTmSql(w.lo);
        return w.hasHi ? HEAD + C + " >= " + XjsTmSql(w.hi) : std::string();   /* 晚于 = 从那一段结束之后 */
    }
    if (use == 2) return w.hasLo ? HEAD + C + " >= " + XjsTmSql(w.lo) : std::string();
    if (use == 3) return w.hasLo ? HEAD + C + " < " + XjsTmSql(w.lo) : (w.hasHi ? HEAD + C + " < " + XjsTmSql(w.hi) : std::string());
    if (use == 4) return w.hasHi ? HEAD + C + " < " + XjsTmSql(w.hi) : std::string();    /* 不晚于 = 那一段结束前 */
    /* 一段 = `col >= .. AND col < ..` (缺一侧就只留一侧) */
    auto piece = [&](const XjsTWin& x) {
        std::string s;
        if (x.hasLo) s = C + " >= " + XjsTmSql(x.lo);
        if (x.hasHi) { if (!s.empty()) s += " AND "; s += C + " < " + XjsTmSql(x.hi); }
        return s;
    };
    if (parts.size() > 1) {
        /* 并集里各段不相接 = 真并集, 出 `(A) OR (B)` (早前一律折成跨度, 于是 `前天或者今天`
           把昨天也圈了进来 —— 2026-10-17 用户实锤)。整条再括一层: 引擎还会往 WHERE 尾部 AND
           上筛选/范围条件, 不括起来 `A OR B AND 范围` 就变味了 */
        std::string ors = "(";
        for (size_t i = 0; i < parts.size(); i++) {
            const std::string p = piece(parts[i]);
            if (p.empty()) return std::string();
            if (i) ors += " OR ";
            ors += "(" + p + ")";
        }
        return HEAD + ors + ")";
    }
    const std::string p = piece(w);
    return p.empty() ? std::string() : HEAD + p;
}

/* 对外入口: 先把结尾的类型词 (`文件/文件夹/目录`, 可 `|`/`或`/`和` 连写) 剥出来,
   时间部分交给 Core; 类型部分作为 `AND IsDir = N` 追加。整句都是类型词时直接出 IsDir 谓词。
   例: `昨晚下载的文件` → 时间谓词 AND IsDir=0 · `昨晚下载的文件夹|目录` → AND IsDir=1 ·
       `昨晚下载的文件|文件夹` → 两类都要 = 不加 IsDir。 */
static std::string XjsNlTimeSqlMake(const char* col, const std::wstring& raw) {
    if (!col || raw.empty()) return std::string();
    const std::wstring s = XjsNlStripTailPleasure(raw);
    size_t start = 0;
    int isDir = -1;
    if (!XjsNlTypeTail(s, &start, &isDir)) return XjsNlTimeSqlCore(col, raw);
    const std::string HEAD = XJS_SQL_ALLTABLE " WHERE ";
    if (start == 0) {
        if (isDir < 0) return HEAD + "1=1";
        return HEAD + "IsDir = " + std::to_string(isDir);
    }
    const std::string sql = XjsNlTimeSqlCore(col, XjsNlTrim(s.substr(0, start)));
    if (sql.empty() || isDir < 0) return sql;
    return sql + " AND IsDir = " + std::to_string(isDir);
}
std::string XjsNlTimeSql(const char* col, const std::wstring& raw) {
    /* 时间档**不是纯函数**: 折出来的窗口挂在 XjsTmNow() 上, 所以 memo 键必须带"分钟桶"。
       旧键 (tag 恒为 "time") 在这一线程的生命周期内永不过期 —— UI 线程活得和程序一样久,
       夜里敲过 `今天`/`最近3天` 之后挂着托盘, 第二天再敲同一串照样命中, 拿到的是**昨天**的
       窗口 (2026-11-05 审计)。按分钟分桶后, 一次拆句里上百个候选切位重复喂同一对 (列, 原文)
       仍落在同一个桶, 该省的那一次没少省。 */
    const XjsTm n = XjsTmNow();
    const long long minutes = (((long long)n.y * 400 + n.mo * 31 + n.d) * 24 + n.h) * 60 + n.mi;
    const std::string tag = "time/" + std::to_string(minutes);
    std::string memo;
    if (XjsNlMemoGet(tag.c_str(), col, raw, &memo)) return memo;
    g_timePending = false;
    memo = XjsNlTimeSqlMake(col, raw);
    XjsNlMemoPut(tag.c_str(), col, raw, memo);
    return memo;
}
bool XjsNlTimePending(const char* col, const std::wstring& raw) {
    if (!col || raw.empty()) return false;
    g_timePending = false;
    (void)XjsNlTimeSqlMake(col, raw);      /* 故意不吃 memo: memo 里只有"成不成", 没有"为什么不成" */
    return g_timePending;
}
