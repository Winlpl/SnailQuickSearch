/* xjs_nl.cpp — 自然语言解析模块的共享基建 (算子 / 区间 / 中文数字)
 * 契约见 xjs_nl.h。这里只放"各域解析器都要用"的归一与识别, 不含任何具体档位的业务。 */
#include "xjs_nl.h"
#include <cstdlib>     /* _wtoll */
#include <cwctype>     /* 疑问闸/词判定用的宽字符分类 (不赌间接带进来) */
#include <map>         /* 线程内 memo (模块独立: 不经主程序的头间接获得) */
#include <wchar.h>     /* _wtoll/_wcsicmp 等宽字符 CRT (windows.h 不保证带进来) */
#include "xjs_nl_crt.h"  /* _wcsicmp/_wcsnicmp/_wtoll 的跨平台兼容 (Qt 移植) */

/* ---- 模块自带的字符串工具 (2026-10-31 解耦: 主程序同名工具在 xjs_util.cpp, 本模块不许调) ---- */
std::wstring XjsNlTrimWs(const std::wstring& s, const wchar_t* set) {
    const size_t b = s.find_first_not_of(set);
    if (b == std::wstring::npos) return L"";
    const size_t e = s.find_last_not_of(set);
    return s.substr(b, e - b + 1);
}
/* UTF-16 ↔ UTF-8：Qt 移植版自带编解码（原实现走 WideCharToMultiByte，模块不再依赖 windows.h）。
   wchar_t 16 位（Windows）按代理对处理；32 位（Linux/macOS）一个元素就是一个码点。 */
std::string XjsNlUtf16ToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    std::string r;
    r.reserve(s.size() * 3);
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned int cp = (unsigned int)s[i];
        if constexpr (sizeof(wchar_t) == 2) {
            cp &= 0xFFFFu;
            if (cp >= 0xD800u && cp <= 0xDBFFu && i + 1 < s.size()) {
                const unsigned int lo = (unsigned int)s[i + 1] & 0xFFFFu;
                if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                    ++i;
                }
            }
        }
        if (cp < 0x80u) {
            r += (char)cp;
        } else if (cp < 0x800u) {
            r += (char)(0xC0u | (cp >> 6));
            r += (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            r += (char)(0xE0u | (cp >> 12));
            r += (char)(0x80u | ((cp >> 6) & 0x3Fu));
            r += (char)(0x80u | (cp & 0x3Fu));
        } else {
            r += (char)(0xF0u | (cp >> 18));
            r += (char)(0x80u | ((cp >> 12) & 0x3Fu));
            r += (char)(0x80u | ((cp >> 6) & 0x3Fu));
            r += (char)(0x80u | (cp & 0x3Fu));
        }
    }
    return r;
}
std::wstring XjsNlUtf8To16(const std::string& s) {
    if (s.empty()) return std::wstring();
    std::wstring r;
    r.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        unsigned int cp = 0;
        size_t n = 0;
        if (c < 0x80u) { cp = c; n = 1; }
        else if ((c & 0xE0u) == 0xC0u) { cp = c & 0x1Fu; n = 2; }
        else if ((c & 0xF0u) == 0xE0u) { cp = c & 0x0Fu; n = 3; }
        else if ((c & 0xF8u) == 0xF0u) { cp = c & 0x07u; n = 4; }
        else { r += (wchar_t)0xFFFD; ++i; continue; }
        if (i + n > s.size()) { r += (wchar_t)0xFFFD; break; }
        bool ok = true;
        for (size_t k = 1; k < n; ++k) {
            const unsigned char cc = (unsigned char)s[i + k];
            if ((cc & 0xC0u) != 0x80u) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        if (!ok) { r += (wchar_t)0xFFFD; ++i; continue; }
        i += n;
        if constexpr (sizeof(wchar_t) == 2) {
            if (cp <= 0xFFFFu) {
                r += (wchar_t)cp;
            } else {
                cp -= 0x10000u;
                r += (wchar_t)(0xD800u + (cp >> 10));
                r += (wchar_t)(0xDC00u + (cp & 0x3FFu));
            }
        } else {
            r += (wchar_t)cp;
        }
    }
    return r;
}

/* ---- 归一 ---- */
std::wstring XjsNlTrim(const std::wstring& s) {
    std::wstring t = s;
    for (auto& c : t) {
        if (c == L'　' || c == L' ') { c = L' '; continue; }
        /* 全角字母/数字折半角: 盘符 (`Ｅ盘的手册`) / 年份 (`２０２６年`) / 裸扩展名这族
           结构性词全靠 ASCII 判据, 不折 = 整族读不懂 (2026-10-30 十万句语料, 标点方向
           的"半角转全角"同义配对整族 90%+ 落在这)。全角**标点**不折 —— 逗号/问号是
           分句与疑问的结构信号, 各档自己认。代价: 字面量取值里的全角字母也会被折成
           半角去搜 (`文件名是ＡＢＣ` 搜 ABC) —— 与语料"同义同结果"的口径一致 */
        if (c >= L'０' && c <= L'９') { c = c - L'０' + L'0'; continue; }
        if (c >= L'Ａ' && c <= L'Ｚ') { c = c - L'Ａ' + L'A'; continue; }
        if (c >= L'ａ' && c <= L'ｚ') { c = c - L'ａ' + L'a'; continue; }
    }
    return XjsNlTrimWs(t);
}
/* ---- 纯函数叶子解析器的线程内 memo (契约见 xjs_nl.h) ----
   表只有 XjsNlMemo() 这一张。早前 Get 与 Put 各自在函数体里 `static thread_local` 声明了一张同名表,
   而函数内 static 是**每个函数各一个对象** —— Put 往自己那张写、Get 读另一张永远空的,
   四档叶子 (time/size/score/ext) 的 memo 实际上一次都没命中过, 还白占一份容量。加访问器 = 两处共用同一对象。 */
static std::map<std::wstring, std::string>& XjsNlMemo() {
    static thread_local std::map<std::wstring, std::string> memo;
    return memo;
}
static std::wstring XjsNlMemoKey(const char* tag, const char* col, const std::wstring& raw) {
    std::wstring key;
    key.reserve(raw.size() + 32);
    for (const char* p = tag; *p; p++) key.push_back(*p);
    key.push_back(L'\x01');
    for (const char* p = col ? col : ""; *p; p++) key.push_back(*p);
    key.push_back(L'\x02');
    key.append(raw);
    return key;
}
bool XjsNlMemoGet(const char* tag, const char* col, const std::wstring& raw, std::string* out) {
    auto& memo = XjsNlMemo();
    const auto it = memo.find(XjsNlMemoKey(tag, col, raw));
    if (it == memo.end()) return false;
    *out = it->second;
    return true;
}
void XjsNlMemoPut(const char* tag, const char* col, const std::wstring& raw, const std::string& v) {
    auto& memo = XjsNlMemo();
    if (memo.size() > 16384) memo.clear();     /* 容量截断只在写入侧: 读路径不该改表 */
    memo[XjsNlMemoKey(tag, col, raw)] = v;
}
/* 统计列名 = 主体的字 + `数量` (`视频` → `视频数量`)。
   **建列的一方与读列名的另一方必须同串**: 宿主用它 `output.GetKeyIndex` 建列、标 JSON `排序字段`,
   拆句器用它认"按视频数量排序"里点名的那一列 —— 抄两份就会一个建 `视频数量`、一个读成别的字 */
std::wstring XjsNlStatColumnName(const std::wstring& subject, int kind) {
    const std::wstring s = XjsNlTrim(subject);
    if (s.empty()) return std::wstring();
    return s + (kind == XJS_NLSTAT_SUMSIZE ? L"总大小" : L"数量");
}

/* 句首"限定/范围"前缀: 只收"仅表强调/限定"、绝不改变集合语义、也不充当否定或组成合法取值的词。
   与各档既有的否定词 (非/不含/不要/除…外) 不冲突; 不含裸 "只" (会误伤属性档 "只读" 等合法值)。
   表按**长词在前**排: `只要是` 必须先于 `只要`, `仅限` 先于 `仅`, 否则长词被短词截掉
   (`只要是视频` 若先轮到 `只要` 会剥成 `是视频` 整条读不懂)。循环剥: 多个前缀连写也吃得下 */
static const wchar_t* const XJS_NL_SCOPE[] = {
    L"只要是", L"就是", L"只是", L"只要", L"只需", L"仅需", L"仅限", L"只限", L"限定",
    L"只求", L"只取", L"只保留", L"仅保留",
    /* `只留下` 必须排在 `只留` 之前 (本表自订的长词在前): 先命中 `只留` 会把 `只留下昨天…`
       剥成 `下昨天…` → 整条读不懂红字 (2026-10-29 复核; 同族 `只剩下` 一开始就排对了) */
    L"只留下", L"只留", L"仅留", L"仅取",
    L"只剩下", L"只剩", L"仅剩",
    /* `只看` / `只显示` / `只在` = 同一类范围限定 (2026-10-20 用户实锤 `只看C盘`):
       不带裸 `只` —— `只读` 是属性档的合法值, 不能剥 */
    L"只显示", L"仅显示", L"只看", L"仅看", L"就看", L"光看", L"单看", L"只想", L"只在", L"仅在",
    L"单单", L"仅", NULL
};
std::wstring XjsNlScopeStrip(const std::wstring& raw) {
    std::wstring s = XjsNlTrim(raw);
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = XJS_NL_SCOPE; *p; p++) {
            const size_t n = wcslen(*p);
            if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) {
                s.erase(0, n);
                s = XjsNlTrim(s);
                cut = true;
                break;
            }
        }
        if (!cut) break;
    }
    return s;
}

/* 句首客套/祈使动词: 只剥句首、只收不改变取值的词。表按长词在前, 循环剥
   (`麻烦帮我找一下…` 连写也吃得下)。与 ScopeStrip 分开: 那是范围限定, 这里是语气。 */
static const wchar_t* const XJS_NL_LEAD[] = {
    /* 复合祈使的最长形放最前 (`请帮我找出去年存的设计图` 不许被 `请帮我找` 先吃剩 `出…`;
       `查下` 同理 —— `请帮我查` 先吃剩 `下上周…`) */
    L"麻烦你帮我找出", L"麻烦帮我找出", L"请帮我找出", L"麻烦你帮我查下", L"麻烦帮我查下",
    L"请帮我查下", L"麻烦你帮我查", L"麻烦帮我查", L"请帮我查",
    L"麻烦你帮我找", L"麻烦帮我找", L"麻烦你帮我", L"麻烦帮我", L"麻烦你", L"麻烦您",
    /* `麻烦给我整点…` 的 `麻烦给我`: 必须排在裸 `麻烦` 之前 (表序铁律, 2026-10-24 语料) */
    L"麻烦给我", L"麻烦",
    L"请帮我找", L"请帮我查", L"请帮我", L"请帮忙", L"请给我", L"请问", L"请",
    /* 帮我/给我 族的**长词**必须排在 `帮我/给我` 短词之前 (表按数组序取第一个命中):
       `帮我找出昨天改的合同` 若被 `帮我找` 先吃就剩 `出…` 整句红字 (2026-10-24 实锤,
       第十七轮把 给我找出 加在了我找后面、十八轮整体搬到短词前) */
    L"给我找出", L"帮我找出",
    L"给我整一下", L"给我调一下", L"给我整点", L"帮我整一下", L"帮我调一下", L"帮我整点",
    /* `帮我整理一下…` 的 整理 必须整词走 —— 裸 `帮我整` 会把 整理 的 整 吃掉,
       剩 `理一下…` 落成字面量假条件 (2026-11-03 审计)。匹配口径是最长命中,
       补长词即治, 不用挪 `帮我整` 的位置 */
    L"帮我整理一下", L"帮我整理", L"给我整理一下", L"给我整理",
    L"帮我整", L"给我整",
    /* 裸 `整一下/调一下` (`麻烦帮我整一下上个月的报表`: 复合壳剥完落到句首没人认, 2026-10-29 补) */
    L"整一下", L"调一下",
    L"捞出来", L"调出",
    /* `X出` 连写形 (`挖出来/翻出/挑出/选出/查出/搜出/筛一下`, 2026-10-25 语料):
       必须排在对应单字动词之前 (表序取第一个命中, `翻出` 排在 `翻` 后面就永远轮不到) */
    L"挖出来", L"挖出", L"筛一下", L"筛出",
    L"帮我找", L"帮我查", L"帮我看", L"帮我", L"帮个忙", L"帮忙", L"帮",
    L"我想找", L"我想查", L"我想看", L"我想要", L"我想", L"我要找", L"我要查", L"我要",
    L"快帮我",
    L"给我找", L"给我", L"替我找", L"替我",
    L"查找一下", L"查找", L"查一下", L"查下", L"查查", L"查出", L"查到", L"查",
    L"搜索一下", L"搜索", L"搜一下", L"搜下", L"搜出", L"搜到", L"搜",
    L"找出来", L"找出", L"找到", L"寻找", L"找一下", L"找下", L"找找看", L"找找", L"找来看看", L"找",
    /* 句首裸 `一下` (`帮我找一下涉及数据安全的所有资料`): `帮我找` 剥掉后祈使补语 `一下`
       露在句首, 句中不存在 `一下X` 这种说法 —— 不剥就整族卡死 (2026-11-06 行业语料) */
    L"一下",
    L"列出", L"列一下", L"列",
    /* `列出来` 与 `找出来` 同族 (`帮我查重，列出来` 的整截): 以前只有 列出 在表里,
       剥完剩一个孤字 `来` 谁也不认 → 那一句判读不懂, 把整条分组一起拖红 (2026-11-03 语料) */
    L"列出来", L"列成表", L"整理出来",
    L"显示一下", L"显示",
    L"挑出", L"选出",
    /* `看看有没有X` 整词 (2026-10-24): 只剥 `看看` 剩 `有没有…` 会撞疑问闸 (`有没有X`
       有意回假), 整词剥掉才是"找 X"的祈使; 裸 `有没有视频` 不受影响 (不走这张表) */
    L"看看有没有", L"看一下有没有", L"看下有没有", L"瞅瞅有没有",
    L"看看", L"看一下", L"看下", L"看", L"打开", L"筛选出", L"筛选", L"过滤出", L"过滤",
    /* 口语动词扩大 (`翻一下/瞅一眼/瞅瞅`, 2026-10-24 真实语料): 长词在前;
       `翻出/翻出来` 排在裸 `翻` 之前 (2026-10-25 语料 `翻出上个月存的发票`) */
    L"翻一下", L"翻下", L"翻翻", L"翻出来", L"翻出", L"翻",
    L"瞅一眼", L"瞅瞅", L"瞅",
    /* 祈使缩短形与语气壳 (`能不能/先看/瞧瞧`): 2026-10-23 真实语料 — `麻烦找下昨天改的文档`
       红字 (剥完 `麻烦` 剩 `找下…`, `下` 无人认), 而 `麻烦找一下` 正常。**必须排在对应单字
       动词之前** —— 表按数组序扫第一个命中, `找下` 排在 `找` 后面就永远轮不到它。
       `先(给我)看/找(下)` 同理: `先看` 剥完剩 `下…` 整句红字, 整词要连 `下` 一起剥 (2026-10-25 语料) */
    L"先给我看下", L"先给我找下", L"先给我看", L"先给我找",
    L"先看下", L"先找下",
    L"能不能", L"瞧瞧", L"先看", L"先找", L"想找", L"想看",
    /* 客套第二批 (2026-10-31 百万句语料: `可不可以帮我当天保存的源码` `您给看看上周的报表`
       `抽空帮我昨天下午下载的截图` 整族红字) —— 剥词循环会连剥, 只补没有的形 */
    L"可不可以", L"拜托", L"请您", L"您给", L"请帮忙", L"劳您", L"辛苦", L"抽空",
    /* `谁帮我/谁给我 + 动词` 的口语请托 (2026-11-03 十万句精度侧: `谁给我拣出桌面文件夹里的文档`
       曾把 `拣出桌面` 当成路径段的字面量 = 恒空假条件)。长词排在裸 `帮我/给我` 之前;
       裸 `谁` 不进表 (`谁最多谁排前面` 那一族按口径就是红字) */
    L"有谁帮我", L"有谁给我", L"谁帮我", L"谁给我", L"谁帮",
    /* 口语捞取动词的 `X出` 形, 与表里 `挑出/选出/翻出` 同族 (此前只有 X出来 在 IMP 句尾表,
       句首形态没人认 → 残段落进字面量) */
    L"拣出", L"扒出", L"抠出", L"拎出", L"拽出", L"捞", L"扒拉",
    /* `麻烦给我整点上周日改的文件`: 剥完 `麻烦给我` 后落到句首的 `整点` (`整一点` 的省写)。
       只在祈使壳剥完才站得到句首, 无歧义 (2026-10-24 语料)。`弄点/弄几个` 同族
       (`给我弄点最近改过的方案`) */
    /* 裸 `弄` = 方言祈使 (`弄上个月配音的脑图`): 与 裸 `整` 不同 —— `整盘` 是盘符类别词
       所以 整 不进表, `弄` 没有这个撞车 (2026-10-31 百万句语料) */
    L"弄",
    /* `整理/整理一下/收拾` 双字祈使, 与 `整盘` 不撞车 (整 的下一字是 理/收 不是 盘)
       —— `帮我整理一下下载文件夹` 曾被啃出 `理一下下载` 字面量假条件 (2026-11-03 审计) */
    L"整理一下", L"整理", L"收拾一下", L"收拾",
    /* 回忆口气词在**句首** (`我记得文件名有报告`): 口气词族此前只进标签后的 COP 表,
       句首形态没人剥 → 整句红字 (2026-11-03 审计)。只收带主语的整词, 裸 记得/印象
       会吃真取值 (与 COP 那一批同一条纪律) */
    L"我记得", L"我印象中", L"我印象里", L"印象中", L"印象里", L"我好像",
    L"整点", L"弄点", L"弄几个",
    /* `按修改时间排序,再按大小排序` 第二子句的 `再按` (`先…再…` 的连接; `先按类型排再按
       评分排` 那种无标点连排仍表达不了) */
    L"再按",
    /* `帮我找一下昨天修改的文档`: `帮我找` + `一下` 是两层, 表里只有 `找一下` 这一个整词,
       剥完祈使后剩的裸 `一下` 没人吃 → 尾巴 `[下昨天修改的文档]` 整句红字
       (2026-10-23 实测, 真实用户最常这么说)。`一下` 只在剥完祈使后才会落到句首, 无歧义 */
    L"一下",
    /* 客套/把字句引导 (`顺带看下…` / `劳驾找下…` / `谁帮我翻翻…` / `把这周弄的…找出来`):
       `把` 是把字句的引导字, 句尾的 `找出来` 由归一化重试第 4 条道剥 (2026-10-24) */
    L"顺带", L"劳驾", L"有劳你", L"有劳", L"谁帮我", L"谁给我", L"把",
    /* 口语祈使第二批 (2026-10-30 十万句语料: 失败样本整族):
       `寻摸下昨天的快递单` / `张罗点大前年的简历` / `得空帮我整点去年的活动照片` /
       `各位谁帮我看看昨天的合照` / `扒下上个月的演出票根` —— 复合形必须排在单字前
       (表序铁律: `寻摸` 先吃剩 `下…` 谁也不认); `来仨/来两份/来三份` 与 来一份 同族;
       裸 `有没有` = "找找有没有X"的口语祈使, 排在 看看有没有 那组长词之后 (2026-10-30:
       语料把 `有没有{t}的{obj}` 当检索说法生成, 有没有 本身当"找"读, 不再撞疑问闸 ——
       句中的 有没有 仍由链路入口那道疑问闸拦) */
    L"寻摸下", L"寻摸", L"张罗点", L"张罗", L"倒腾", L"得空", L"各位", L"扒下", L"扒",
    L"来仨", L"来两份", L"来三份",
    /* 裸 `整` 不进 LEAD —— `整盘` 是盘符类别词, 光杆祈使由 NEG 复合形 `别给我整` 与
       既有 给我整/帮我整/整点 覆盖 (2026-10-30 矩阵回归实锤) */
    L"来点", L"来一些", L"来几个", L"来一份", L"来一首", L"来个",
    /* 问列举的口语壳 (`电脑上有哪些视频`) 不在这里 —— 那族要**看剥完剩下什么**才能决定摘不摘
       (摘错了会把"里面有说明书"的包含读法砍成裸名词红字)，收在链路入口的 XjsAiStripAskLister。
       裸 `有没有` 留在这里：它 2026-10-30 起当"找找有没有X"的祈使读，与"有哪些"不同一条路。 */
    L"有没有", NULL
    /* 句首人称不在这张表: 统一走 XJS_NL_POSS_PREFIX/ROLE 的两段式 (我老婆/我的电脑…),
       且必须先于祈使短语判定 (`我想找` 里的"我"不能先被剥成"想找") —— 见 XjsNlStripLeadPhrase */
};
/* 主语/所属短语: `我老婆昨晚下载的视频` / `我的电脑昨天改过的文档` / `我家孩子拍的照片`。
   两段式 = 人称前缀 + 常见称谓/物件名词; 只剥句首、不改变取值。只枚举"整个短语"会漏掉
   各种叫法 (我老婆/我媳妇/我太太/我爱人…), 两段式加词只改下面两张表。
   前缀后允许再吞一个"的" (`我 的 电脑` 也能拼出来); 认不出称谓时只剥前缀本身。 */
static const wchar_t* const XJS_NL_POSS_PREFIX[] = {
    L"自己的", L"我的", L"我家", L"我们", L"咱们", L"本人", L"自己", L"俺", L"我", NULL
};
static const wchar_t* const XJS_NL_POSS_ROLE[] = {
    L"老婆", L"媳妇", L"妻子", L"太太", L"爱人", L"对象", L"老公", L"丈夫", L"先生",
    L"男朋友", L"女朋友", L"儿子", L"女儿", L"孩子", L"娃", L"宝宝",
    L"爸爸", L"妈妈", L"父亲", L"母亲", L"老爸", L"老妈", L"爸", L"妈", L"爹", L"娘",
    L"爷爷", L"奶奶", L"姥爷", L"姥姥", L"外公", L"外婆", L"岳父", L"岳母", L"公公", L"婆婆",
    L"哥哥", L"姐姐", L"弟弟", L"妹妹", L"兄弟", L"姐妹", L"表哥", L"表姐", L"堂哥", L"堂姐",
    L"哥", L"姐", L"弟", L"妹", L"朋友", L"同事", L"同学", L"老板", L"领导", L"客户",
    L"姑姑", L"叔叔", L"舅舅", L"姨妈", L"小姨", L"阿姨", L"师傅", L"师父",
    /* 第二批称谓 (2026-10-31 百万句语料: `看看我徒弟冬至签署的驱动程序` 整族红字) */
    L"徒弟", L"甲方", L"室友", L"搭档", L"合伙人", L"闺蜜", L"发小", L"邻居", L"亲戚",
    L"师兄", L"师姐", L"师弟", L"师妹", L"表弟", L"表妹", L"堂弟", L"堂妹", L"侄子",
    L"侄女", L"外甥", L"上司", L"部下", L"手下", L"下属", L"员工",
    L"家人", L"家里", L"手机", NULL
    /* 2026-10-30: `电脑` `机器` `本机` 从这张表移出 —— 它们说的是**在哪儿**(范围), 不是"谁做的"
       (主语)。留在主语表里 `我电脑上的视频` 会被整段剥成 `上的视频` (方位壳打头, 谁也不认) 而红字;
       剥到 `我` 为止把 `电脑上的…` 交给路径档, 才落得成 @路径 + @扩展名 两颗。
       `手机` 故意留着: 手机里的东西本机索引里没有, 不能翻成一条盘符条件。 */
};
/* 在 s[i] 处量一个"主语/所属"短语, 回它占几个字符 (0 = 这里不是主语)。
   句首剥离与时间档尾部的 `昨天我下载的视频` 共用这一份表 (表只此一份, 别各抄一遍) */
size_t XjsNlPossAt(const wchar_t* s, size_t n, size_t i) {
    if (!s || i > n) return 0;
    for (const wchar_t* const* p = XJS_NL_POSS_PREFIX; *p; p++) {
        const size_t m = wcslen(*p);
        if (n - i <= m || _wcsnicmp(s + i, *p, m) != 0) continue;
        size_t used = m;
        if (i + used < n && s[i + used] == L'的') used++;
        for (const wchar_t* const* r = XJS_NL_POSS_ROLE; *r; r++) {
            const size_t k = wcslen(*r);
            if (i + used + k <= n && _wcsnicmp(s + i + used, *r, k) == 0) { used += k; break; }
        }
        return used;
    }
    return 0;
}
std::wstring XjsNlStripLeadPhrase(const std::wstring& raw) {
    std::wstring s = XjsNlTrim(raw);
    for (;;) {
        bool cut = false;
        /* ① 句首客套/祈使动词**先剥**: `我想找昨晚…` 的"我想找"必须整词先走, 否则会先被
           主语前缀"我"拆掉、剩下"想找"再也认不出。
           **按最长命中选, 不靠数组序** (2026-11-01 实锤: `弄点` 早就在表里, 但裸 `弄` 排在它
           前面, first-hit 让复合形成了死条目 → `弄点今年开春的照片` 落出 `点今年开春` 这种
           恒空字面量)。这张表的注释从第十七轮起反复写"长词必须排前面", 根因是匹配口径
           不是数组序 —— 改成最长命中后那条纪律整条作废。 */
        const wchar_t* best = NULL;
        for (const wchar_t* const* p = XJS_NL_LEAD; *p; p++) {
            const size_t n = wcslen(*p);
            if (n > 0 && s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0 &&
                (!best || n > wcslen(best))) best = *p;
        }
        if (best) {
            s.erase(0, wcslen(best));
            s = XjsNlTrim(s);
            /* 动词壳剥完露出的「下」补语 (`帮我找下视频`): 最长命中先吃 帮我找, 剩 下视频 无人认。
               仅当"带下不成头、去掉下才成头"时才剥 —— 下周/下个月/下午 本身就是时间头 (带下即成立)
               → 不剥; 下载/下面/下划线 去掉下也不成头 → 不剥。fail-closed, 杜绝把 下周 啃成 周 的错档。
               判据复用条件头单一事实源 XjsNlAiHeadOk (只调叶子解析器, 残串严格变短, 重入有界) */
            if (s.size() > 1 && s[0] == L'下' && !XjsNlAiHeadOk(s) && XjsNlAiHeadOk(s.substr(1)))
                s = XjsNlTrim(s.substr(1));
            cut = true;
        }
        if (cut) continue;
        /* ② 主语/所属短语: 前缀 + [的] + 称谓 (`帮我找我老婆昨晚…` 剥完祈使后接着剥它) */
        const size_t used = XjsNlPossAt(s.c_str(), s.size(), 0);
        if (used) { s.erase(0, used); s = XjsNlTrim(s); continue; }
        break;
    }
    return s;
}

/* ---- 方位/容器壳 (`电脑上的` `C盘里面的` `回收站里头的` `桌面上的`) ----
   同一件事 (认壳 / 剥壳) 此前在 xjs_nl_ai.cpp 抄了四份、xjs_nl_path.cpp 抄了一份,
   于是 `里头` 只进了包含档 —— `C盘里头的视频` `回收站里头的照片` `桌面里头的图片` 整族红字
   (2026-10-30 实锤)。以后加一种方位说法只改下面这一张表。
   匹配口径 = **取最长命中** (不靠数组序), 免得 `上面的` 被 `上` 抢先吃。 */
static const wchar_t* const XJS_NL_LOC_COMPOUND[] = {
    L"上面的", L"上边的", L"上头的", L"上面", L"上边", L"上头", L"上的",
    L"下面的", L"下边的", L"下头的", L"下面", L"下边", L"下头", L"下的",
    L"里面的", L"里头的", L"里边的", L"里面", L"里头", L"里边", L"里的",
    L"中间的", L"中间", L"之中的", L"之中", L"中的",
    /* `本地盘之内` / `C盘之内` 这类**以 之内 收尾**的方位壳原先只在"后面还挂着名词"时才被剥
       (表里只有 `之中的/之中`), 于是 `帮我本地盘之内,去年保存的图片` 的第一句整句红字
       (2026-11-04 一亿行普查 `之内` 1,383 行)。`以内` 故意不收 —— 时间档的
       `最近一个月以内` 要靠它, 收到方位壳表里会被提前啃掉 */
    L"之内的", L"之内",
    L"内部的", L"内面的", L"内部", L"内面", L"内的",
    L"外部的", L"外头的", L"外面的", L"外边", L"外面", L"外部", L"外的",
    NULL
};
/* 裸单字壳。**故意不含 `外`** —— `C盘之外` `除C盘外` 的那个 外 是**排除语** (由路径档的
   尾缀表负责), 当方位壳剥掉就把排除语义洗成"读不懂" (2026-10-30 断言 `C盘之外` 实锤)。
   复合形 `外面/外部/外边/外头` 与排除尾缀不冲突, 留在上面那张表里。 */
static const wchar_t* const XJS_NL_LOC_BARE[] = { L"里", L"中", L"内", L"上", L"下", NULL };
/* 裸 `上/下` 后面紧跟这些字 = 那一个字属于后面的时间/量词 (`D盘里上周改的` 的 `上` 是 `上周`
   的头), 不当方位壳剥 —— 剥了就静默把"上周"读成"本周" (2026-10-23 实测) */
static const wchar_t* const XJS_NL_LOC_TIME_HEAD = L"周月年午旬个半次期上下载传";

size_t XjsNlLocShellAt(const wchar_t* s, size_t n, size_t i, bool bare, bool atSegHead) {
    if (!s || i >= n) return 0;
    size_t best = 0;
    for (const wchar_t* const* p = XJS_NL_LOC_COMPOUND; *p; p++) {
        const size_t k = wcslen(*p);
        if (i + k > n || best >= k) continue;
        if (_wcsnicmp(s + i, *p, k) == 0) best = k;
    }
    if (bare) {
        const wchar_t c = s[i];
        for (const wchar_t* const* p = XJS_NL_LOC_BARE; *p; p++) {
            if ((*p)[0] != c) continue;
            /* 裸 `内` 只在**串尾**认 (`C盘内` `所有盘内`): 段首的 内 几乎都是 `内容/内存/内网`
               的头 —— 剥掉就把 `C盘里的内容包含TODO` 切成 `容包含TODO` (2026-10-30 断言网实锤) */
            if (atSegHead && c == L'内') return best;
            if ((c == L'上' || c == L'下') && i + 1 < n &&
                wcschr(XJS_NL_LOC_TIME_HEAD, s[i + 1]) != NULL) return best;
            if (best < 1) best = 1;
            break;
        }
    }
    return best;
}
/* 串尾那截是不是一个壳: 单趟扫表取最长 (尾匹配没有"从头量"的现成函数, 也不许按 4..1
   逐长度重扫全表 —— 盘符候选切点会把这个函数打到几千次, 语料实测整轮慢一档) */
static size_t XjsNlLocShellTail(const wchar_t* s, size_t n) {
    size_t best = 0;
    for (const wchar_t* const* p = XJS_NL_LOC_COMPOUND; *p; p++) {
        const size_t k = wcslen(*p);
        if (k <= best || k > n) continue;
        if (_wcsnicmp(s + n - k, *p, k) == 0) best = k;
    }
    if (!best) {
        const wchar_t c = s[n - 1];
        for (const wchar_t* const* p = XJS_NL_LOC_BARE; *p; p++)
            if ((*p)[0] == c) { best = 1; break; }     /* 裸 `内` 在串尾照认 (`C盘内`) */
    }
    return best;
}
bool XjsNlStripLocShells(std::wstring* s, bool atHead) {
    if (!s) return false;
    bool any = false;
    for (;;) {
        *s = XjsNlTrim(*s);
        const size_t n = s->size();
        if (!n) break;
        const size_t k = atHead ? XjsNlLocShellAt(s->c_str(), n, 0, true, true)
                                : XjsNlLocShellTail(s->c_str(), n);
        if (!k || n <= k) break;
        s->erase(atHead ? 0 : n - k, k);
        any = true;
    }
    return any;
}

/* 列标签 + 系词: `时间在最近3天` `修改时间最近3天` `评分在5分以上` `扩展名是pdf`。
   标签只认句首; 剥完标签再剥一个系词 (`在/是/为/有/约`), 两族都可循环 (`时间是在…`)。 */
std::wstring XjsNlStripLabel(const std::wstring& raw, const wchar_t* const* labels) {
    std::wstring s = XjsNlTrim(raw);
    if (!labels) return s;
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = labels; *p; p++) {
            const size_t n = wcslen(*p);
            if (n && s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) {
                s.erase(0, n);
                s = XjsNlTrim(s);
                cut = true;
                break;
            }
        }
        if (!cut) break;
        /* 系词只在**剥掉列标签之后**才剥: `有评分` 的"有"是词的一部分, 不能当系词吃掉
           (`评分在…` 的 在/是/为/有 才是系词; 连写 时间是在… 也吃得下) */
        static const wchar_t* const COP[] = {
            L"应该是", L"应当", L"应该", L"应是", L"需要", L"大约", L"大概",
            L"在", L"是", L"为", L"有", L"约", L"：", L":", NULL
        };
        for (;;) {
            bool cop = false;
            for (const wchar_t* const* p = COP; *p; p++) {
                const size_t n = wcslen(*p);
                if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) {
                    s.erase(0, n);
                    s = XjsNlTrim(s);
                    cop = true;
                    break;
                }
            }
            if (!cop) break;
        }
    }
    return s;
}

/* 句尾语气/客套: 不改变取值。只剥词尾, 循环剥 (`…以下吧` `…都行啊`)。 */
std::wstring XjsNlStripTailPleasure(const std::wstring& raw) {
    std::wstring s = XjsNlTrim(raw);
    static const wchar_t* const TAIL[] = {
        L"都可以", L"都行", L"都成", L"也行", L"也可以", L"就可以", L"就行", L"即可", L"就好了", L"就好",
        L"随便", L"吧", L"啊", L"呀", L"呢", L"嘛", L"吗", L"么", L"哦", L"噢", L"哟", L"啦", L"哈", L"呗", L"咯",
        /* `谢谢了` 必须整词在 `谢谢` 之前 (下面已改成取最长命中, 表序不再承担这条; 留着是为了
           读表的人一眼看见这一族) */
        L"谢谢了", L"多谢了", L"感谢了",
        L"嘞",
        /* 问一句"行不行"的客套尾 (`帮我查重可以吗` / `…行不行` / `…好不好`): 与 都可以/就行 同族,
           只起客气作用, 不改变取值 (2026-11-03 分组族语料: 这一族尾巴整族红字)。
           曾经靠"排在裸 `吗` 前面"保正确 —— 表序并没有真排, 这一族就一直没生效 (见下面取最长命中) */
        L"可以吗", L"可不可以", L"行不行", L"好不好", L"成不成",
        /* v2 形状普查（2026-11-04，6 万形状）按"读不懂的那几个字"排出来的疑问/客套尾族：
           `照片今晚导出的中不中`(113) `帮我文档,这阵子扫描过好吗`(76)
           `帮我今天下的方案有没有呢`(69) `帮我把今天新建的文件夹挑出来能不能`(63)。
           只剥**句尾**：句中的 有没有/能不能 仍归疑问闸与包含档 */
        L"有没有呢", L"有没有", L"中不中", L"能不能", L"行不行呢", L"好吗",
        L"谢谢", L"多谢", L"感谢", L"辛苦了", L"拜托", NULL
    };
    /* 行业级 v1 普查（2026-11-06，十亿行→23.8 万形状）按"读不懂的那几个字"排出来的第二批
       客套/祈使尾：`找登录模块表格有的话给我说`(整句红) `…完事儿` `…不着急` `…咋样`
       `…越快越好` `…麻烦您嘞` `…有多少来多少`。与上面同族：只起客气/催促作用，不改变取值。
       `先来十个`/`有多少来多少` 里那半截"要几条"**故意不收进这一条** —— 引擎执行链没有
       LIMIT（口径见《搜索条件说明》top-N 那段），收成壳 = 静默丢掉用户说过的数量 */
    static const wchar_t* const TAIL2[] = {
        L"完事儿", L"完事", L"有多少来多少", L"来多少算多少", L"不着急", L"不急",
        L"麻烦您嘞", L"麻烦您", L"麻烦了", L"劳驾了", L"劳驾", L"有劳了", L"有劳",
        L"快点", L"快些", L"尽快", L"越快越好", L"急用", L"等着用", L"急得很",
        L"是不是", L"咋样", L"怎么样", L"得了", L"看看就好", L"有的话给我说",
        L"有的话告诉我", L"有的话说一声", L"没有就算了", L"辛苦啦", L"辛苦", L"拜托啦",
        L"谢了", L"行吗", L"可以吗呢",
        /* 索取壳 (2026-11-07 行业级普查 族32: `上周改过的用户中心设计文档给我一份` 128 行、
           `…给我一份完事儿` 128 行、`…发我` 一族) —— "给我一份/发我"要的是**几条结果**，
           与 都行/就行 同族，不改变筛选取值 (引擎没有"只返回 N 条"的档，见 top-N 口径) */
        L"给我一份", L"给我来一份", L"来一份", L"发我一份", L"给我看看",
        L"给我说说", L"发给我", L"给我吧",
        /* 问一句"还有吗/有吗"的疑问尾 (2026-11-07 行业级普查 族32: `检索一下上半年打开过的
           大客户方案书还有吗` 整句红) —— 与 有没有/行不行 同族, 只起追问作用 */
        L"还有吗", L"还有呢", L"还有么", L"有吗", L"有么", NULL
    };
    /* **取最长命中**, 不按表序取第一个命中 —— 表序那版让裸 `吗`/`呢` 抢在 `可以吗`/`好吗`/
       `有没有呢`/`行不行呢` 前面, 只吃掉一个字就把 `可以`/`好`/`有没有` 留在值里 = 该档读不懂
       (442-443 与 448-449 的注释早就写明"必须排在裸 吗/呢 前面", 实际表序却排在后面,
       2026-11-05 审计实锤: 这一族四条尾巴全白收)。改成按长度取胜 = 加词的人不必再记表序 */
    for (;;) {
        const wchar_t* best = NULL;
        static const wchar_t* const* const TABS[] = { TAIL, TAIL2, NULL };
        for (const wchar_t* const* const* t = TABS; *t; t++) {
            for (const wchar_t* const* p = *t; *p; p++) {
                const size_t n = wcslen(*p);
                if (!(s.size() > n && _wcsicmp(s.c_str() + s.size() - n, *p) == 0)) continue;
                /* `什么` 是疑问代词的整词，`么` 在这里不是语气尾：剥掉会把值切成 `什`
                   (`文件名是什么` 的取值就得是 `什么`) */
                if (n == 1 && (*p)[0] == L'么' && s[s.size() - 2] == L'什') continue;
                if (best && wcslen(best) >= n) continue;
                best = *p;
            }
        }
        if (!best) break;
        s.resize(s.size() - wcslen(best));
        s = XjsNlTrim(s);
    }
    return s;
}

/* ---- 算子词表 (与旧 xjs_hosted.cpp 的 XJS_VAL_OPS 逐条一致, 行为不变) ---- */
static const struct { const wchar_t* w; const char* op; } XJS_NL_OPS[] = {
    /* 小于族与大于族对称 (此前只有 大于或等于/大于等于: `大小小于等于100M` 剥剩 `等于100M` 红);
       不下/不止 与包含档 PRE 的同名词对齐 (`不下100M` 曾红而 `不下十个文件` 绿) */
    { L"小于或等于", "<=" }, { L"小于等于", "<=" },
    { L"大于或等于", ">=" }, { L"大于等于", ">=" }, { L"不少于", ">=" }, { L"不高于", "<=" },
    { L"不下", ">=" }, { L"不止", ">=" },
    { L"不多于", "<=" }, { L"高于", ">" }, { L"低于", "<" }, { L"超出", ">" }, { L"不足", "<" },
    { L"大过", ">" }, { L"小过", "<" }, { L"最多", "<=" }, { L"至多", "<=" }, { L"顶多", "<=" },
    { L"未满", "<" }, { L"不满", "<" },
    { L"起码", ">=" }, { L"最少", ">=" },
    { L"不等于", "!=" }, { L"不是", "!=" }, { L"不为", "!=" }, { L"!=", "!=" }, { L"≠", "!=" },
    { L">=", ">=" }, { L"=>", ">=" }, { L"≥",  ">=" }, { L"不小于", ">=" }, { L"不低于", ">=" },
    { L"至少", ">=" }, { L"以上", ">=" }, { L"超过", ">" },  { L"大于", ">" },  { L"多于", ">" },
    { L"<=", "<=" }, { L"=<", "<=" }, { L"≤",  "<=" }, { L"不大于", "<=" }, { L"不超过", "<=" },
    { L"以内", "<=" }, { L"以下", "<=" }, { L"不到", "<" },  { L"小于", "<" }, { L"少于", "<" },
    { L"＝", "=" },  { L"等于", "=" }, { L">",  ">" },  { L"＜", "<" }, { L"<",  "<" },
    { L">",  ">" },  { L"=",   "=" },  { NULL, NULL }
};

const char* XjsNlOpAt(const std::wstring& s, size_t i, size_t* used) {
    const char* best = NULL; size_t bestLen = 0;
    for (const auto* o = XJS_NL_OPS; o->w; o++) {
        const size_t n = wcslen(o->w);
        if (n > bestLen && s.compare(i, n, o->w) == 0) { best = o->op; bestLen = n; }
    }
    if (best) *used = bestLen;
    return best;
}

/* 后置比较语 (写在数字后面: `500兆以上`)。最长优先 (及以上 先于 以上) */
const char* XjsNlOpTail(const std::wstring& s, size_t* len) {
    static const struct { const wchar_t* w; const char* op; } T[] = {
        { L"及以上", ">=" }, { L"及以下", "<=" }, { L"或以上", ">=" }, { L"或以下", "<=" },
        { L"以上", ">=" }, { L"以下", "<=" }, { L"以内", "<=" }, { L"之内", "<=" }, { L"以里", "<=" },
        { L"之上", ">" }, { L"之下", "<" }, { L"往上", ">" }, { L"往下", "<" }, { L"未满", "<" }, { L"不满", "<" },
        { L"至少", ">=" }, { L"不低于", ">=" }, { L"不小于", ">=" }, { L"不超过", "<=" },
        { L"不大于", "<=" }, { L"不到", "<" }, { L"开外", ">" },
        { NULL, NULL }
    };
    for (const auto* t = T; t->w; t++) {
        const size_t n = wcslen(t->w);
        if (s.size() >= n && s.compare(s.size() - n, n, t->w) == 0) { *len = n; return t->op; }
    }
    return NULL;
}

/* 区间分隔: `..` `~` `～` `到` `至` `-` (含两端) —— 返回起点, 出参 = 分隔符长度 */
size_t XjsNlRangeSep(const std::wstring& s, size_t* len) {
    static const wchar_t* const SEP[] = { L"..", L"～", L"~", L"到", L"至", L"—", L"–", L"－", L"-", NULL };
    for (const wchar_t* const* p = SEP; *p; p++) {
        const size_t at = s.find(*p);
        if (at != std::wstring::npos && at > 0) { *len = wcslen(*p); return at; }
    }
    return std::wstring::npos;
}

/* ---- 中文数字 ---- */
static int XjsNlCnDigit(wchar_t c) {
    switch (c) {
        case L'0': case L'〇': case L'零': return 0;
        case L'1': case L'一': case L'壹': return 1;
        case L'2': case L'二': case L'两': case L'俩': case L'贰': case L'貳': return 2;
        case L'3': case L'三': case L'仨': case L'叁': case L'參': case L'叄': return 3;
        case L'4': case L'四': case L'肆': return 4;
        case L'5': case L'五': case L'伍': return 5;
        case L'6': case L'六': case L'陆': case L'陸': return 6;
        case L'7': case L'七': case L'柒': return 7;
        case L'8': case L'八': case L'捌': return 8;
        case L'9': case L'九': case L'玖': return 9;
    }
    return -1;
}
/* 位权 (大小写数字都认: 壹佰 / 贰拾 / 叁仟 / 萬 / 億) */
static long long XjsNlCnUnit(wchar_t c) {
    switch (c) {
        case L'十': case L'拾': return 10;
        case L'百': case L'佰': case L'陌': return 100;
        case L'千': case L'仟': return 1000;
        case L'万': case L'萬': return 10000;
        case L'亿': case L'億': return 100000000LL;
    }
    return 0;
}

bool XjsNlIsCnNum(wchar_t c) {
    return XjsNlCnDigit(c) >= 0 || XjsNlCnUnit(c) > 0 || c == L'廿' || c == L'卅';
}

int XjsNlCnDigitValue(wchar_t c) { return XjsNlCnDigit(c); }
bool XjsNlIsCnUnitChar(wchar_t c) { return XjsNlCnUnit(c) > 0 || c == L'廿' || c == L'卅'; }

/* 已扫好的中文数字串段 → 值 (连写取大者口径; 声明与收口背景见 xjs_nl.h) */
bool XjsNlCnNumRun(const std::wstring& numStr, long long* out) {
    if (numStr.empty()) return false;
    bool hasUnit = false;
    for (const wchar_t c : numStr) if (XjsNlIsCnUnitChar(c)) hasUnit = true;
    long long n = 0;
    if (!hasUnit) {
        /* 纯数字连写: `两三M` = 两三兆 (取大者), 不是 23M; 3 位以上不当数量 */
        if (numStr.size() == 1) {
            const int d = XjsNlCnDigitValue(numStr[0]);
            if (d < 0) return false;
            n = d;
        } else if (numStr.size() == 2) {
            const int d1 = XjsNlCnDigitValue(numStr[0]);
            const int d2 = XjsNlCnDigitValue(numStr[1]);
            if (d1 < 0 || d2 < 0) return false;
            n = d1 > d2 ? d1 : d2;
        } else return false;
    } else if (!XjsNlCnNum(numStr, &n)) return false;
    *out = n;
    return true;
}

/* ==================== 类型词 (文件/文件夹/目录) ==================== */
static bool XjsNlTypeSpace(wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'　';
}
static bool XjsNlTypeWordAt(const std::wstring& s, size_t i, int* dir, size_t* len) {
    const size_t n = s.size();
    /* `子文件夹` / `子目录` = 文件夹的同义说法 (2026-10-20 `没有子文件夹的文件夹`)。
       长词必须先于 `文件夹` / `目录`, 否则 `子` 会被剩在类型词外面 */
    if (i + 4 <= n && s.compare(i, 4, L"子文件夹") == 0) { *dir = 1; *len = 4; return true; }
    if (i + 3 <= n && s.compare(i, 3, L"子目录") == 0)   { *dir = 1; *len = 3; return true; }
    if (i + 3 <= n && s.compare(i, 3, L"文件夹") == 0) { *dir = 1; *len = 3; return true; }
    if (i + 3 <= n && s.compare(i, 3, L"资料夹") == 0) { *dir = 1; *len = 3; return true; }
    if (i + 2 <= n && s.compare(i, 2, L"目录") == 0)   { *dir = 1; *len = 2; return true; }
    if (i + 2 <= n && s.compare(i, 2, L"文件") == 0)   { *dir = 0; *len = 2; return true; }
    /* 口语对象词 (`回收站里的东西` / `上礼拜搬运过来的资料`): 用户说的就是"文件们",
       没有更细的类型 —— 补进类型词表它们就能当尾段/尾缀接上 (2026-10-24 语料)。
       `资料夹` 的判据在上面, 两个字的 `资料` 不冲突 */
    if (i + 2 <= n && s.compare(i, 2, L"资料") == 0)   { *dir = 0; *len = 2; return true; }
    if (i + 2 <= n && s.compare(i, 2, L"东西") == 0)   { *dir = 0; *len = 2; return true; }
    return false;
}
static bool XjsNlTypeSepAt(const std::wstring& s, size_t* i) {
    static const wchar_t* const LONG[] = { L"以及", L"或者", L"或是", L"还是", L"还有", NULL };
    for (const wchar_t* const* p = LONG; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.compare(*i, n, *p) == 0) { *i += n; return true; }
    }
    const wchar_t c = s[*i];
    if (XjsNlTypeSpace(c) || c == L'|' || c == 0xFF5C || c == L'/' || c == 0xFF0F || c == L'\\' ||
        c == L'、' || c == L',' || c == L'，' || c == L';' || c == L'；' || c == L'+' || c == L'&' ||
        c == L'~' || c == 0x301C || c == L'-' || c == 0x2014 || c == 0x2013 ||
        c == L'或' || c == L'和' || c == L'与' || c == L'及' || c == L'跟' || c == L'也' || c == L'都') {
        (*i)++;
        return true;
    }
    return false;
}
static bool XjsNlTypePrefixAt(const std::wstring& s, size_t* i) {
    static const wchar_t* const PRE[] = {
        L"所有", L"全部", L"任何", L"任意", L"每一", L"每个", L"各个", L"各种", L"一切", L"每种", NULL };
    for (const wchar_t* const* p = PRE; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.compare(*i, n, *p) == 0) { *i += n; return true; }
    }
    return false;
}
static bool XjsNlTypeExprImpl(const std::wstring& s, int* isDir) {
    size_t i = 0;
    bool any = false, hasFile = false, hasDir = false;
    for (;;) {
        while (i < s.size() && XjsNlTypeSpace(s[i])) i++;
        if (i >= s.size()) break;
        bool sep = false;
        while (i < s.size() && XjsNlTypeSepAt(s, &i)) sep = true;
        while (i < s.size() && XjsNlTypeSpace(s[i])) i++;
        if (i >= s.size()) break;
        if (XjsNlTypePrefixAt(s, &i)) {
            while (i < s.size() && XjsNlTypeSpace(s[i])) i++;
            if (i >= s.size()) return false;
        }
        int d = -1;
        size_t len = 0;
        if (!XjsNlTypeWordAt(s, i, &d, &len)) return false;
        any = true;
        if (d == 0) hasFile = true; else hasDir = true;
        i += len;
        (void)sep;
    }
    if (!any) return false;
    *isDir = (hasFile && hasDir) ? -1 : (hasFile ? 0 : 1);
    return true;
}
bool XjsNlTypeExpr(const std::wstring& s, int* isDir) {
    if (!isDir || s.empty()) return false;
    return XjsNlTypeExprImpl(s, isDir);
}
bool XjsNlTypeTail(const std::wstring& s, size_t* start, int* isDir) {
    if (!start || !isDir) return false;
    for (size_t i = 0; i < s.size(); i++) {
        int d = -1;
        if (XjsNlTypeExprImpl(s.substr(i), &d)) { *start = i; *isDir = d; return true; }
    }
    return false;
}

/* ==================== 句首量词 (祈使句的 "数词 + 量词") ==================== */
/* 全量词: 与 XjsNlTypeExpr 的前缀表同族 (长词在前, `每一种` 先于 `每种`) */
static const wchar_t* const XJS_NL_QUANT_ALL[] = {
    L"每一种", L"每一个", L"每种", L"每个", L"各个", L"各种", L"一切",
    L"每一", L"全部", L"所有", L"任何", L"任意", L"每", NULL
};
/* 计物件的量词 (文件/歌曲/电影/照片/文档…)。**不含**时间与计分单位
   (点/分/秒/号/日/月/年/天/周/季/度/岁/次/下): 那些是取值的一部分, 不是量词 */
static const wchar_t* const XJS_NL_MEASURE[] = {
    L"个", L"首", L"部", L"件", L"条", L"张", L"份", L"台", L"本", L"支",
    L"只", L"袋", L"盒", L"堆", L"批", L"些", L"篇",
    /* `一叠截图` / `一摞发票` 的叠/摞: 与 堆/批 同族的集合量词 (XJS_NL_CONTAIN_VAGUE 里
       一叠/一摞 早就有, 这里漏了 → `一堆截图` 绿而这俩红, 2026-10-25 语料) */
    L"叠", L"摞",
    /* `三场直播回放` / `两集动漫` / `一期综艺` / `几节网课` / `十段音效`: 对象池自带的
       量词族, 量词头认不出 = `十段音效` 整句红 (2026-10-30 十万句语料) */
    L"场", L"集", L"期", L"节", L"段", NULL
};
bool XjsNlQuantHead(const std::wstring& s, size_t* len) {
    if (s.empty() || !len) return false;
    /* `若干` 是**不带量词**的计量词 (`若干图片` / `若干个文件`): 表里没有它的单字量词,
       单独先认, 否则 `若干图片` 整族读不懂 (2026-10-21 审计) */
    if (s.size() > 2 && _wcsnicmp(s.c_str(), L"若干", 2) == 0) {
        for (const wchar_t* const* p = XJS_NL_MEASURE; *p; p++) {
            const size_t n = wcslen(*p);
            if (s.size() > 2 + n && _wcsnicmp(s.c_str() + 2, *p, n) == 0) { *len = 2 + n; return true; }
        }
        *len = 2;
        return true;
    }
    size_t i = 0;
    /* ① 全量词 (所有/每一/全部…): 可与后面的 "数词+量词" 连写 (`每一首歌曲`) */
    for (const wchar_t* const* p = XJS_NL_QUANT_ALL; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) { i = n; break; }
    }
    /* 全量词本身已经带量词 (`每一个` / `每个` / `每一份`): 不许再要求第二个量词 ——
       表序先命中 `每一个`, i 已越过 `个`, 再去量词表找下一个字当然找不到,
       于是 `每一个文件夹` 整族失效 (2026-10-21 审计) */
    if (i > 0 && s.size() > i) {
        for (const wchar_t* const* p = XJS_NL_MEASURE; *p; p++) {
            const size_t n = wcslen(*p);
            if (n != 1) continue;
            if (_wcsnicmp(s.c_str() + i - 1, *p, 1) == 0) { *len = i; return true; }
        }
    }
    /* ② 数词 (中文/阿拉伯/两/几/数/俩 都算; 可省 —— 裸量词 `找个文件` 也认)。
       上限 4 字符: 量词前面的数词不会是长数字 (2026 这种写法请直接写阿拉伯) */
    const size_t numFrom = i;
    while (i < s.size() && i - numFrom < 4 &&
           (XjsNlIsCnNum(s[i]) || s[i] == L'几' || s[i] == L'数')) i++;
    /* ③ 量词: 带上一步的前缀也行, 光杆量词 (i 可能为 0) 也行 */
    for (const wchar_t* const* p = XJS_NL_MEASURE; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > i + n && _wcsnicmp(s.c_str() + i, *p, n) == 0) { *len = i + n; return true; }
    }
    return false;
}

/* 中文数字 → 非负整数 (纯阿拉伯串也走这里, 直接十进制)。
   支持:
     · 十/百/千/万/亿 组合: 三十五=35 · 一百二十三万=1230000
     · **口语缩写** (尾数省略最末位权): 一百二=120 · 两千三=2300 · 一万二=12000 · 三亿五=350000000
       —— 判据 = 结尾数字紧跟单位且中间没有"零"; 有零的是严格写法 (一百零二=102)
     · 大写数字: 壹佰兆 / 贰拾天 / 叁个月
     · 廿/卅: 廿三=23 · 卅日=30
     · 纯数字连写: 二零二六=2026 (时间档的计数场景会另行拒绝"两三"这种连写, 见 xjs_time.cpp)
   上限按 long long 安全范围夹住, 溢出 = 读不懂 (不返回一个被截断的数)。 */
bool XjsNlCnNum(const std::wstring& s, long long* out) {
    if (s.empty()) return false;
    bool allDigit = true;
    for (wchar_t c : s) if (c < L'0' || c > L'9') { allDigit = false; break; }
    if (allDigit) {
        if (s.size() > 18) return false;
        *out = _wtoll(s.c_str());
        return true;
    }

    bool allCnDigit = true;
    for (wchar_t c : s)
        if (XjsNlCnDigit(c) < 0 && c != L'廿' && c != L'卅') { allCnDigit = false; break; }
    if (allCnDigit) {                                  /* 纯数字连写 (二零二六 / 两三) */
        long long v = 0;
        bool tenPending = false;   /* 尾随 廿/卅 = 二十/三十 的缩写: 下一位数字落在个位, 串完无尾数则整体 ×10 */
        for (wchar_t c : s) {
            if (v > 900000000000000LL) return false;
            if (c == L'廿' || c == L'卅') {
                v = v * 10 + ((c == L'廿') ? 2 : 3);
                tenPending = true;
            } else {
                v = v * 10 + XjsNlCnDigit(c);   /* 廿三=23: 下一次 v*10 恰好把 廿 的"十位"补上 */
                tenPending = false;
            }
        }
        if (tenPending) v *= 10;   /* 卅日=30 · 廿=20 (后随"日/个"等单位时不再有尾数) */
        *out = v;
        return true;
    }

    long long total = 0, section = 0, number = 0, lastUnit = 0;
    bool any = false, zeroAfterUnit = false;
    auto flushNumber = [&](long long nextUnit) -> bool {
        (void)nextUnit;
        if (number > 0 && lastUnit >= 10 && !zeroAfterUnit) {
            const long long add = number * (lastUnit / 10);   /* 口语缩写: 一百二 → 20 */
            if (section > 900000000000000LL - add) return false;
            section += add;
        } else {
            if (section > 900000000000000LL - number) return false;
            section += number;
        }
        number = 0;
        zeroAfterUnit = false;
        return true;
    };
    for (wchar_t c : s) {
        if (c == L'廿' || c == L'卅') {
            if (!flushNumber(0)) return false;
            section += (c == L'廿') ? 20 : 30;
            any = true;
            continue;
        }
        const int d = XjsNlCnDigit(c);
        if (d >= 0) {
            if (d == 0) zeroAfterUnit = true;
            /* 阿拉伯数字**连写要累加**: XjsNlCnDigit 也认 '0'-'9'。纯数字串在函数开头由 allDigit
               支按十进制折掉, 可一旦串里混了位权字 (`10万`) 就落到这个加权循环, 而原先这里是
               逐位**覆盖** —— `10万`→1万=1e4、`25万`→5万=5e4、`100万`→1万=1e4 (差 10~100 倍
               且照常执行、不红字, 2026-11-05 审计)。
               只对 ASCII 数字累加: 中文数字连写 (`两三` `二零二六`) 归 allCnDigit 支与
               XjsNlCnNumRun 的"取大者"口径管, 在这里叠会把 三五万 折成 35万 (抢走那条口径) */
            if (c >= L'0' && c <= L'9' && number > 0) {
                if (number > 900000000000000LL / 10) return false;
                number = number * 10 + d;
            } else number = d;
            any = true;
            continue;
        }
        const long long unit = XjsNlCnUnit(c);
        if (!unit) return false;
        any = true;
        if (unit >= 10000) {                            /* 万/亿 = 节切换 */
            /* 裸 万/亿 = 一万/一亿 (此前折成 0; `万二`=12000 也靠这条) —— 仅在节内还空时补 1:
               节里已有前一位权折出的值 (二十万 section=20) 时再补 1, 会被 flushNumber 的口语缩写支
               当成"尾数省略的个位"加进去 → 二十万=21万 / 一百万=110万 / 十万=11万 (2026-11-05 实锤)
               **并且** total 非空时也不补: `一万亿` 的 亿 是**在已折出的 1万 这个节之上**再乘一级
               (1e4 × 1e8 = 1e12), 补出来的 1 既走不进"节内前导 1"的语义, 又被口语缩写支加成
               lastUnit/10 = 1000 → 一万亿=1.1e12、五十万亿=5.01e13 (同一条 2026-11-05 审计) */
            if (number == 0 && section == 0 && total == 0) number = 1;
            if (!flushNumber(unit)) return false;
            if (unit == 10000) {
                if (section > 900000000000000LL / unit) return false;
                section *= unit;
                total += section;
            } else {
                if (total + section > 900000000000000LL / unit) return false;
                total = (total + section) * unit;
            }
            section = 0;
            lastUnit = unit;
            zeroAfterUnit = false;
        } else {
            if (number == 0) number = 1;                /* 前导 十/百/千 = 1十/1百 (十五=15) */
            if (section > 900000000000000LL - number * unit) return false;
            section += number * unit;
            number = 0;
            lastUnit = unit;
            zeroAfterUnit = false;
        }
    }
    if (!any) return false;
    if (!flushNumber(0)) return false;
    if (total > 900000000000000LL - section) return false;
    *out = total + section;
    return true;
}

/* 属性短语 `〔否定〕属性词` → 否定标志 + 字母 (2026-10-22):
   否定词表原先在拆句器与宿主 XjsAttrExprSql 各抄一份, 两份都只有单字 `不/非/无/没`,
   于是 `不要隐藏的文件` / `没被隐藏的文件夹` / `不带临时属性的文件` 整族读不懂
   —— 收到这里做唯一入口, 加一种说法只改这张表。**长词在前** (否则 `不` 先吃掉 `不要隐藏`) */
static const wchar_t* const XJS_NL_ATTR_NEG[] = {
    L"没有设置", L"不具有", L"不带有", L"未设置", L"不设置", L"不包含", L"不包括",
    L"不要", L"没被", L"没有", L"不带", L"不含", L"不有", L"不是",
    L"非", L"无", L"未", L"不", L"没", L"!", L"！", L"not", NULL
};
/* 这截是不是以属性的否定词开头 —— 拆句器拿它决定"要不要先让属性档试一次" (库里能写 `!~ 'H'`,
   不必绕道条件取反闸) */
bool XjsNlAttrNegHead(const std::wstring& termIn) {
    const std::wstring t = XjsNlTrim(termIn);
    for (const wchar_t* const* p = XJS_NL_ATTR_NEG; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() >= n && _wcsnicmp(t.c_str(), *p, n) == 0) return true;
    }
    return false;
}
bool XjsNlAttrTermLetter(const std::wstring& termIn, bool* notFlag, wchar_t* letter,
                         std::wstring* word) {
    std::wstring t = XjsNlTrim(termIn);
    if (t.empty()) return false;
    bool neg = false;
    for (const wchar_t* const* p = XJS_NL_ATTR_NEG; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() <= n || _wcsnicmp(t.c_str(), *p, n) != 0) continue;
        t = XjsNlTrim(t.substr(n));
        neg = true;
        break;
    }
    /* 否定词后面的系词 (`不是隐藏` → `隐藏`) 也是说法的一部分 */
    if (!t.empty() && (t[0] == L'是' || t[0] == L'为' || t[0] == L'有')) t = XjsNlTrim(t.substr(1));
    const wchar_t c = XjsNlAttrLetter(t);
    if (!c) return false;
    if (notFlag) *notFlag = neg;
    if (letter) *letter = c;
    if (word) *word = t;
    return true;
}

/* 属性词 → 引擎 FAttr 的字母 (顺序固定 A S H R D I O T P C E V N U L G)。
   这张表原先长在 xjs_hosted.cpp 的 XjsAttrLetter 里，@一句话 的属性档也要用同一个口径
   —— 收进本模块做唯一入口，宿主与拆句器不再各抄一份 (2026-10-22) */
wchar_t XjsNlAttrLetter(const std::wstring& w) {
    static const struct { const wchar_t* w; wchar_t c; } T[] = {
        { L"隐藏", L'H' }, { L"只读", L'R' }, { L"系统", L'S' }, { L"目录", L'D' }, { L"文件夹", L'D' },
        { L"存档", L'A' }, { L"压缩", L'C' }, { L"已压缩", L'C' }, { L"加密", L'E' }, { L"已加密", L'E' },
        { L"临时", L'T' }, { L"稀疏", L'P' }, { L"重解析", L'U' }, { L"链接", L'U' }, { L"符号链接", L'U' },
        { L"脱机", L'O' }, { L"离线", L'O' }, { L"不被索引", L'I' }, { L"普通", L'N' }, { L"校验流", L'V' },
        { NULL, 0 }
    };
    for (const auto* t = T; t->w; t++) if (_wcsicmp(w.c_str(), t->w) == 0) return t->c;
    if (w.size() == 1) {
        static const wchar_t* const L = L"ASHRDIOTPCEVNULG";   /* 字母写法也认 (属性:h) */
        for (const wchar_t* p = L; *p; p++) if (towupper(w[0]) == *p) return *p;
    }
    return 0;
}
