#include "xjs_nl_crt.h"
/* xjs_nl_ai_folder.cpp — @一句话拆句器的空文件夹·目录内容形态·包含父子认领（自 xjs_nl_ai.cpp 拆分，契约见 xjs_nl.h） */
#include "xjs_nl_ai_int.h"

/* ==================== 空文件夹 ==================== */
/* `空的文件夹` / `空文件夹` / `啥样没有的文件夹` / `啥都没有的文件夹` = **里面什么都没有**。
   为什么必须排在大小档前: 尺寸档把 `空` 当"0 字节" (空文件那一档), 拿去筛文件夹恒真 ——
   目录大小本来就是 0, 用户要的是"没有子项", 不是"体积为 0"。
   只认外层是文件夹/目录 (IsDir=1) 且前面恰好是空词; `空文件` / 裸 `空` 仍走尺寸档旧口径。
   生成形状 = 包含(没有文件和子文件夹) + 扩展名(文件夹/目录)。 */
/* 外层目录/内容形态前的全量词 (`所有空文件夹` / `每个没有视频的文件夹`): 剥掉不改变集合语义 */
void XjsAiStripScopeHead(std::wstring* head) {
    static const wchar_t* const ALL[] = {
        L"每一个", L"每一种", L"所有", L"全部", L"任何", L"任意", L"每一", L"每个", NULL
    };
    for (const wchar_t* const* p = ALL; *p; p++) {
        const size_t n = wcslen(*p);
        if (head->size() > n && _wcsnicmp(head->c_str(), *p, n) == 0) {
            const std::wstring rest = XjsNlTrim(head->substr(n));
            /* `所有盘` / `全部盘` 是一个**盘符短语**, 不是"范围词 + 盘": 剥掉 `所有` 只剩
               `盘`, 路径档认不出 → `所有盘的空文件夹` 曾因此整句红字 (2026-10-20 审计) */
            if (!rest.empty() && (rest[0] == L'盘' || rest[0] == L'区')) break;
            /* `全部是文件的文件夹` / `所有都是空的文件夹`: 全量词后面跟系词时它是**谓语**
               (全部都是…), 不是范围词。剥掉就把排他语义放宽成"至少一个"
               (2026-10-21 审计: `全部是文件` 曾落成 包含(是文件)) */
            if (!rest.empty() && (rest[0] == L'是' || rest[0] == L'均')) break;
            *head = rest;
            break;
        }
    }
    if (!head->empty() && (*head)[0] == L'的') *head = XjsNlTrim(head->substr(1));
}
/* 空词表 (文件级: XjsAiIsEmptyWord 与"空词夹在目录短语里"的闸共用一份, 别各抄一张) */
extern const wchar_t* const XJS_AI_EMPTY_WORDS[] = {
    L"啥样没有", L"啥也没有", L"啥都没有", L"什么都没有", L"什么也没有",
    L"啥都没",   L"什么都没", L"没有任何东西", L"没有东西", L"没东西",
    L"什么东西都没有", L"什么内容都没有", L"没有任何内容", L"没有内容",
    L"空无一物", L"空空如也", L"空荡荡", L"空空", L"空着", L"空", NULL
};
static bool XjsAiIsEmptyWord(const std::wstring& h0) {
    const wchar_t* const* EMPTY = XJS_AI_EMPTY_WORDS;
    /* 尾 `的` 是修饰语 (`文件夹里面空空的`): 剥掉再认空词 */
    std::wstring t0 = XjsNlTrim(h0);
    while (!t0.empty() && t0.back() == L'的') { t0.pop_back(); t0 = XjsNlTrim(t0); }
    const std::wstring& h0r = t0;
    /* 空词前面的程度/范围副词 (`都是空的文件夹` / `全都空`) 不改变"里面什么都没有":
       曾因只认裸 `空`, `所有都是空的文件夹` 被拆成 扩展名:所有 + 大小:都是空的文件夹
       (后者 = 目录大小 0 字节, 恒真) 两颗错条件 (2026-10-20 审计) */
    static const wchar_t* const ADV[] = {
        L"通通", L"一律", L"全都", L"全部", L"都是", L"全是", L"整个", L"整整",
        L"完全", L"彻底", L"根本", L"真的", L"干脆",
        L"都", L"全", L"皆", L"是", NULL
    };
    std::wstring h = h0r;
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = ADV; *p; p++) {
            const size_t n = wcslen(*p);
            if (h.size() <= n) continue;
            if (_wcsnicmp(h.c_str(), *p, n) != 0) continue;
            h = XjsNlTrim(h.substr(n));
            cut = true;
            break;
        }
        if (!cut) break;
    }
    for (const wchar_t* const* p = EMPTY; *p; p++)
        if (_wcsicmp(h.c_str(), *p) == 0) return true;
    return false;
}
/* ---- 空词的"词边界"判据 (2026-10-20 第四轮审计) ----
   `空` 是高频汉字 (航空/空间/空调), 判"这段里有没有空词"不能只看子串: 左边必须是
   起始/助词/限定词, 右边必须是结尾/助词/类型词, 才认作"里面什么都没有"的那个空。
   `只有|空|文件夹` 命中; `航|空|文件夹` 不命中。 */
static bool XjsAiEmptyBoundaryLeft(wchar_t c) {
    static const wchar_t* const L = L"的是都全有只仅光着了的里中内面和与及或、，,";
    return wcschr(L, c) != NULL;
}
static bool XjsAiEmptyBoundaryRight(const std::wstring& h, size_t end) {
    if (end >= h.size()) return true;
    static const wchar_t* const R = L"的目文和与及或、，,";
    return wcschr(R, h[end]) != NULL;
}
/* 这段里有没有"带边界的空词" (`只有空文件夹` / `空文件夹的` / `啥也没有的`) */
static bool XjsAiHasEmptyWordPhrase(const std::wstring& h) {
    for (size_t i = 0; i < h.size(); i++) {
        if (i > 0 && !XjsAiEmptyBoundaryLeft(h[i - 1])) continue;
        for (const wchar_t* const* p = XJS_AI_EMPTY_WORDS; *p; p++) {
            const size_t n = wcslen(*p);
            if (h.size() - i < n) continue;
            if (_wcsnicmp(h.c_str() + i, *p, n) != 0) continue;
            if (!XjsAiEmptyBoundaryRight(h, i + n)) continue;
            return true;
        }
    }
    return false;
}
/* 外层对象是**目录**、头里却带着空词, 而 ②b 没认领 = "只装空子目录"这类嵌套谓词,
   搜索表达不了。必须红字: 放它往下走会被尺寸档读成 `0 字节`/目录自身大小 (目录大小恒 0),
   静默恒真 —— 例 `只有空文件夹的文件夹` 曾生成 大小:[有空] + 扩展名:文件夹,
   `空文件夹的文件夹` 曾生成 大小:[空文件夹] (2026-10-20 审计)。 */
bool XjsAiEmptyDirHeadLeak(const std::wstring& s) {
    size_t ts = 0;
    int d = 0;
    if (!XjsNlTypeTail(s, &ts, &d) || ts == 0 || d != 1) return false;
    return XjsAiHasEmptyWordPhrase(XjsNlTrim(s.substr(0, ts)));
}
/* 一整段是不是"空的说法" (`空` / `空的` / `所有空`): 空词不是**被数的东西** ——
   尺寸档把 `空` 读成 0 字节, 当成包含主体就会生成 `包含(0 字节)` 这种假条件
   (`空与空的文件夹` 曾出 包含:[空和空]、`空的文件夹与空的目录` 曾出
   大小:[空] + 包含:[的文件夹和空] 三颗错条件, 2026-10-20 审计)。 */
static bool XjsAiIsEmptySide(const std::wstring& raw) {
    std::wstring t = XjsNlTrim(raw);
    for (;;) {
        const std::wstring before = t;
        while (!t.empty() && t.back() == L'的') t.pop_back();
        t = XjsNlTrim(t);
        XjsAiStripScopeHead(&t);
        if (t == before) break;
    }
    if (t.empty()) return false;
    return XjsAiIsEmptyWord(t);
}
/* 外层目录各档的"头"归一 (定义在"目录内容形态"一节: 要调 only/both/包含分段判定) */
void XjsAiNormFolderHead(std::wstring* head);
/* "说的是目录里面"的主语/方位前缀 —— **只此一份** (空词归一与包含档共用)。原先两处各抄一张,
   补方位词必然漏一处: `文件夹里边有视频` / `文件夹底下有视频` 就是只认连写形不认口语形的症状
   (2026-10-21 审计)。长词在前 (`文件夹里面` 先于 `文件夹里`), 裸 `文件夹`/`目录` 也收 ——
   `文件夹包含exe` 与 `文件夹里包含exe` 是同一句话。 */
extern const wchar_t* const XJS_AI_INNER_SUBJ[] = {
    L"文件夹里面", L"文件夹里边", L"文件夹里", L"文件夹中", L"文件夹内",
    L"文件夹下面", L"文件夹底下", L"文件夹下", L"文件夹",
    L"目录里面", L"目录里边", L"目录里", L"目录中", L"目录内",
    L"目录下面", L"目录底下", L"目录下", L"目录",
    /* `子目录里/子文件夹中` 说的是"下一层"，与本档"只看直接子项"是同口径 (2026-10-22 补，
       原先 `子目录中有3个视频` 整句红字) */
    L"子目录里面", L"子目录里边", L"子目录里", L"子目录中", L"子目录内",
    L"子文件夹里面", L"子文件夹里边", L"子文件夹里", L"子文件夹中", L"子文件夹内",
    L"里面", L"里边", L"里头", L"其中", L"底下", NULL
};
/* 句首方位介词 (`在文件夹里有三个以上的视频` / `放在桌面的文件`) —— 只交代"说的是哪一处的里面",
   不参与取值。原先只有路径档剥它 (`在C盘里的视频`，2026-10-20 第四轮)，包含档没接 →
   `在文件夹里有三个以上的视频` 整句红字 (2026-10-22 用户实锤)。**只在后面真站着方位主语时才剥**
   —— 裸 `在`/`从` 也可能是正文 (`文件名是从册`) 或排序方向 (`从大到小`)，不猜 */
static const wchar_t* const XJS_AI_LOC_PREP[] = {
    L"保存在", L"存放在", L"存储于", L"存在于", L"放置在", L"收藏在",
    L"搞到", L"整到", L"挪到", L"搬到", L"移到", L"扔到", L"丢到", L"倒腾到",
    /* `藏在D盘的视频` 与 收藏在/藏于/藏进 同族 (缺它时介词剥不动, 盘符验不过整句红) */
    L"藏在",
    L"位于", L"存在", L"存放", L"保存", L"放置", L"放在", L"放到", L"存于", L"存到", L"藏于", L"藏进",
    L"在", L"从", NULL
};
/* 包含档的标记词 (`文件夹里有视频` / `目录中装着视频`) —— **只此一份** (形状闸与拆句档共用)。
   表序 = 同一位置长词优先: `包括有` 必须排在 `包括` 前, 否则 `包括有` 只吃掉前两字 */
extern const wchar_t* const XJS_AI_CONTAIN_MARK[] = {
    L"里面包含", L"里包含", L"内包含", L"包含", L"含有", L"带有", L"具有",
    L"内有", L"里有", L"下面有", L"下边有",
    L"存放着", L"收藏着", L"存在着", L"装着", L"装了", L"装有", L"藏着",
    L"存放", L"存着", L"存了", L"收藏", L"放了", L"放着", L"收录",
    /* `含三个文件的目录` 与 有/含有 同族: 只在剥完能取出显式个数/否定时才会真落包含
       (CountOnly 认不出的 `含中文的文件` 走原路 —— 特征层/HaveNameTail 不受影响)。
       **排在 含有 之后** (长词先吃)。**刻意不收 `带`** —— `带GPS的照片`/`带字幕的电影`
       是"拍摄参数/字幕轨"那族无此维的锁红句 (矩阵 3949), 带进包含档就绕过 NoDim 闸
       出 CONTAIN{GPS} 恒空假条件 (2026-10-24 回归实锤) */
    L"含",
    /* 裸 `安装` 与单字 `含` 同病: 后面必须站着**显式个数/否定**才当包含标记
       (`文件夹里安装3个软件`)。`安装的游戏`/`安装包exe` 的 `安装` 是名词首字 (装机这个动作),
       无条件剥掉就把名词砍头 → CONTAIN{主体=的游戏} / CONTAIN{包exe} 这种谁也筛不出的假条件
       (2026-10-29 真实语料实锤)。`安装有/安装着/安装了` 是完整动词形, 照旧收 */
    L"安装有", L"安装着", L"安装了", L"安装",
    L"里面都有", L"里都有", L"中都有", L"内都有", L"都有", L"都包含", L"都含有", L"都带有",
    L"包括有", L"包括", L"存在",
    /* `有个七八份合同的文件夹`: `有个` 的 `个` 是数量冠词, 只剥 `有` 会把它留给主体
       (出 CONTAIN{主体=个七八份合同} 恒空假条件)。排在 `有` 之前整词吃掉 */
    L"有个", L"有", NULL
};
/* 常见 `有X` 词形里的 有 不当"有/包含"标记用 (`有限公司` 的 有 属于词, 不是动词):
   包含档标记词扫描与 HaveNameTail 共用这一张 (表只此一份, 别各抄一遍) */
extern const wchar_t* const XJS_AI_HAVE_WORD[] = {
    L"有限", L"有效", L"有序", L"有关", L"有声", L"有意",
    L"有用", L"有趣", L"有望", L"有些", L"有毒", NULL };
/* 只剥句首方位介词 (不要求后面站着方位主语) —— 给**盘符短语**用: `位于D盘的文件夹里有视频` 的
   `位于` 不属于盘符，带着它 `XjsNlDiskRoots` 认不出，PathHead 那一刀就切不出来 (2026-10-22)。
   调用点自己拿盘符表把关，所以这里不做主语闸 */
bool XjsAiPeelLocPrep(std::wstring* t) {
    for (const wchar_t* const* p = XJS_AI_LOC_PREP; *p; p++) {
        const size_t n = wcslen(*p);
        if (t->size() <= n || _wcsnicmp(t->c_str(), *p, n) != 0) continue;
        *t = XjsNlTrim(t->substr(n));
        return true;
    }
    return false;
}
extern const wchar_t* const XJS_AI_DEMON_PRON[] = {   /* 指示/领属限定：`这个文件夹里有视频` */
    L"这一些", L"那一些", L"每一个", L"任何一个", L"这一个", L"那一个", L"这俩", L"那俩",
    L"这个", L"那个", L"这些", L"那些", L"每个", L"各个", L"各种", L"所有", L"全部",
    L"任何", L"任意",
    /* `<指示/疑问 + 量词>` 连写形 (2026-11-06 行业级普查 `那份报告`/`哪份合同` 整族把指代
       粘进 NAME 字面量 = 恒空假条件): 量词清单与包含档 XJS_AI_COUNT_UNITS 同族。
       **必须排在单字 这/那 之前** —— XjsAiStripDemonHead 按表序取第一个命中，
       单字先命中就把 `那份` 啃成 `份` */
    L"这份", L"那份", L"哪份", L"每张", L"每份", L"这本", L"那本", L"哪本",
    L"这张", L"那张", L"哪张", L"这条", L"那条", L"哪条", L"这部", L"那部", L"哪部",
    L"这台", L"那台", L"哪台", L"这款", L"那款", L"哪款", L"这项", L"那项", L"这件",
    L"那件", L"这种", L"那种", L"哪种", L"这类", L"那类", L"这批", L"那批",
    L"本", L"该", L"这", L"那", NULL
};
/* 句首"记忆壳" (2026-11-06 行业级普查 族34 模糊指代 1.32 亿行): `好像有个报销单` /
   `记不清名字的合同` / `上次说的那份方案` —— 这几个字是用户在回忆，不是文件名的一部分，
   留在 NAME 里 = 恒空且不红字（比红字更坏）。与 XJS_AI_DEMON_PRON 同一族判据，
   差别在它们自带"我记不清"的语气，剥完必须还剩一个字，且只在**串首**剥。 */
static const wchar_t* const XJS_AI_MEMO_SHELL[] = {
    L"想不起来叫啥的那个", L"想不起来名字的那个", L"想不起来叫什么", L"忘记名字的那个",
    L"忘记叫啥的那个", L"记不清名字的那个", L"记不清名字的", L"记不清楚名字", L"忘了名字的那个",
    L"之前说的那份", L"上次说的那份", L"上回说的那份", L"前几天说的那份", L"之前提过的那份",
    L"前几天说的", L"之前说的", L"上次说的", L"上回说的", L"早先说的", L"之前提过",
    L"是不是有个", L"是不是有一个", L"有没有一个", L"好像有个", L"好像有一个", L"好像有",
    L"似乎有个", L"似乎有", L"大概叫", L"大约叫", L"可能叫", L"估计叫", L"好像叫",
    L"记得有份", L"记得有个", L"记忆中有个", L"印象中", L"印象里", L"我记得", L"记忆里",
    L"说的", L"提到的", L"讲过的", L"提过的", NULL
};
/* 剥一个句首记忆壳/指示代词 (取最长命中，**只剥两个字以上的**)。调用点自己判"剥完必须还剩字"。
   单字前导 这/那/本/该 不进这一路: 既可能是指代 (`那个文件`) 也可能是词的一部分
   (`那阵子写的` / `本地文件` / `该文件夹`)，洗掉半个词比不洗更坏
   (2026-11-06 基线对账: 洗单字把 `那阵子写` 啃成 `阵子写`)。 */
bool XjsAiStripMemoShell(const std::wstring& s, std::wstring* rest) {
    static const wchar_t* const* const TABS[] = { XJS_AI_MEMO_SHELL, XJS_AI_DEMON_PRON, NULL };
    const wchar_t* best = NULL;
    for (const wchar_t* const* const* t = TABS; *t; t++)
        for (const wchar_t* const* p = *t; *p; p++) {
            const size_t n = wcslen(*p);
            if (n < 2) continue;
            if (s.size() < n || _wcsnicmp(s.c_str(), *p, n) != 0) continue;
            if (best && wcslen(best) >= n) continue;
            best = *p;
        }
    if (!best) return false;
    *rest = XjsNlTrim(s.substr(wcslen(best)));
    return true;
}
/* 兜底收成名字前一律先洗句首壳 (循环剥, `记得好像有个…` 两层壳连着说)。
   剥完为空或没变化就原样返回 —— 剥壳只负责"别把指代当名字", 不制造新的放行形状。 */
void XjsAiWashShellHead(std::wstring& s) {
    for (int guard = 0; guard < 4; guard++) {
        std::wstring bare;
        if (!XjsAiStripMemoShell(s, &bare) || bare.empty() || bare == s) break;
        s = bare;
    }
}
/* 名字字面量里 `的X` 以同一个词连排 (`视频的文件夹的文件夹的文件夹…`): 无界嵌套的字面量
   = 恒空假条件 (2026-11-11 探针锁红)。判据: 按 的 切开, 段数 ≥4 且有相邻两段相同。
   两层嵌套 (`报告的终稿的备份`) 与不相邻重复不受影响 */
bool XjsAiNestedDupName(const std::wstring& t) {
    std::vector<std::wstring> segs;
    size_t pos = 0;
    for (;;) {
        const size_t d = t.find(L'的', pos);
        if (d == std::wstring::npos) { segs.push_back(t.substr(pos)); break; }
        segs.push_back(t.substr(pos, d - pos));
        pos = d + 1;
    }
    if (segs.size() < 4) return false;
    for (size_t i = 2; i < segs.size(); i++)
        if (!segs[i].empty() && segs[i] == segs[i - 1]) return true;
    return false;
}
/* 指代**上文已经给出的路径** (`D:\X, 找出属于这个目录的视频`): `属于这个目录的` 说的是上面
   那颗路径条件, 它自己不是名字、也不是"再要一个目录条件" —— 有路径在前时整截剥掉, 剩下的
   照链路解析; 前面没有路径 (单独一句 `属于这个目录的视频`) = 没有可指的"这个目录", 照旧红字不猜。
   只认「(属于)? (这个/该/本/当前…) (目录/文件夹) (里/中/内)? 的」这一种**带 `的` 的定语形**:
   没有 `的` 的是方位主语 (`这个目录里有3个视频`), 归包含档, 不许在这里剥。
   **不许**把 `它/上面/刚才那个` 一并收进来 —— 还没有对应的语义口径 (见 `它里面的视频` 留档红)。 */
static bool XjsAiPathRefEndAt(const std::wstring& s, size_t de, size_t* start) {
    if (de == 0 || s[de] != L'的') return false;
    size_t p = de;
    if (p > 0 && (s[p - 1] == L'里' || s[p - 1] == L'中' || s[p - 1] == L'内')) p--;
    static const wchar_t* const OBJ[] = { L"文件夹", L"目录", NULL };   /* 长词在前 */
    bool obj = false;
    for (const wchar_t* const* q = OBJ; *q; q++) {
        const size_t n = wcslen(*q);
        if (p >= n && s.compare(p - n, n, *q) == 0) { p -= n; obj = true; break; }
    }
    if (!obj) return false;
    static const wchar_t* const DEM[] = { L"当前", L"这个", L"那个", L"这些", L"那些",
                                          L"该", L"本", L"这", L"那", NULL };
    bool demon = false;
    for (const wchar_t* const* q = DEM; *q; q++) {
        const size_t n = wcslen(*q);
        if (p >= n && s.compare(p - n, n, *q) == 0) { p -= n; demon = true; break; }
    }
    bool rel = false;
    if (p >= 2 && s.compare(p - 2, 2, L"属于") == 0) { p -= 2; rel = true; }
    if (!demon && !rel) return false;                      /* 裸 `目录的…` 不是在指代上文 */
    *start = p;
    return true;
}
bool XjsAiStripPathRef(std::wstring* s) {
    for (size_t de = s->find(L'的'); de != std::wstring::npos; de = s->find(L'的', de + 1)) {
        size_t start = 0;
        if (!XjsAiPathRefEndAt(*s, de, &start)) continue;
        std::wstring t = XjsNlTrim(s->substr(0, start) + s->substr(de + 1));
        if (t.empty()) continue;
        *s = t;
        return true;
    }
    return false;
}
/* 串首挂着"介词/指示限定"时，能不能一路跳过到方位主语：真 = *rest = 剩下的那一截 */
static bool XjsAiLocHeadSkip(const std::wstring& s, std::wstring* rest) {
    static const wchar_t* const* const HEADS[] = { XJS_AI_LOC_PREP, XJS_AI_DEMON_PRON, NULL };
    std::wstring t = s;
    bool skipped = false;
    for (int guard = 0; guard < 4; guard++) {
        bool cut = false;
        for (const wchar_t* const* const* h = HEADS; *h; h++) {
            for (const wchar_t* const* q = *h; *q; q++) {
                const size_t n = wcslen(*q);
                if (t.size() <= n || _wcsnicmp(t.c_str(), *q, n) != 0) continue;
                t = XjsNlTrim(t.substr(n));
                skipped = true;
                cut = true;
                break;
            }
            if (cut) break;
        }
        if (!cut) break;
    }
    if (!skipped) return false;
    for (const wchar_t* const* q = XJS_AI_INNER_SUBJ; *q; q++) {     /* 后面必须真站着方位主语 */
        const size_t qn = wcslen(*q);
        if (t.size() > qn && _wcsnicmp(t.c_str(), *q, qn) == 0) { *rest = t; return true; }
    }
    return false;
}
/* 剥**方位主语前缀** (可反复) 与挂在它前面的**方位介词 / 指示限定**; 回真 = 剥到过主语。
   三处消费者 (包含形状闸 / 空词归一 / 包含档) 共用这一份, 补一个说法只改上面那几张表。
   介词与限定词 (`在这个文件夹里有3个视频`) **只有后面真站着方位主语才剥** ——
   裸 `在`/`从`/`这` 也可能是正文 (`文件名是从册`) 或排序方向 (`从大到小`)，不猜 */
bool XjsAiPeelInnerSubj(std::wstring* t) {
    bool hadSubj = false;
    for (;;) {
        std::wstring rest;
        if (XjsAiLocHeadSkip(*t, &rest)) { *t = rest; continue; }
        bool cut = false;
        for (const wchar_t* const* p = XJS_AI_INNER_SUBJ; *p; p++) {
            const size_t n = wcslen(*p);
            if (t->size() <= n || _wcsnicmp(t->c_str(), *p, n) != 0) continue;
            *t = XjsNlTrim(t->substr(n));
            hadSubj = true; cut = true; break;
        }
        if (!cut) break;
    }
    return hadSubj;
}
/* 这句是不是"**<方位>有/包含 + 主体**"的包含形状 (`里面有英文` / `文件夹里包含三个视频`)。
   只判形状、不判内层编不编得出来: 形状成立 = 这一句的主语是"目录", 条件必须由包含档给,
   **不许让特征层把 `里面`/`有` 当虚词吃掉** —— 否则 `里面有英文` 会静默变成"这一行的名字
   含英文"(比的对象从子项变成当前行 = 错档, 2026-10-21)。 */
bool XjsAiContainShape(const std::wstring& raw) {
    std::wstring t = XjsNlTrim(raw);
    /* 句首已经点名 `文件名/名字/内容` 时, 后面的 `里有…` 说的是**名字/正文里有**,
       不是"文件夹里装着…" —— `文件名里有重复的字符` 曾被剥成 `有重复的字符` 走包含档,
       名字特征层被整层跳过 (2026-12-03 语料实测)。显式标签优先, 不抢。 */
    for (const wchar_t* const* lab = XJS_AI_NAME_LABELS; *lab; lab++) {
        const size_t n = wcslen(*lab);
        if (t.size() > n && _wcsnicmp(t.c_str(), *lab, n) == 0) return false;
    }
    for (const wchar_t* const* lab = XJS_AI_CONTENT_LABELS; *lab; lab++) {
        const size_t n = wcslen(*lab);
        if (t.size() > n && _wcsnicmp(t.c_str(), *lab, n) == 0) return false;
    }
    if (!XjsAiPeelInnerSubj(&t)) return false;       /* 裸 `包含中文` 是文件名特征, 不是包含形状 */
    for (const wchar_t* const* p = XJS_AI_CONTAIN_MARK; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0) return true;
    }
    /* 裸 `含abc` / `带abc` 与 `包含abc` 同一读法 (2026-11-03 审计: 同族一半通一半红)。
       守卫 = 剩余那截能被**别的档**认出来就不抢: 属性头 (`带隐藏属性的文件`) / 纯类型词 /
       格式词 / 尺寸说法 —— 那些是属性/扩展名/尺寸档的条件, 抢成包含主体就是错档 */
    static const wchar_t* const HB[] = { L"含有", L"带有", L"含", L"带", NULL };
    for (const wchar_t* const* p = HB; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() <= n || _wcsnicmp(t.c_str(), *p, n) != 0) continue;
        const std::wstring rest = XjsNlTrim(t.substr(n));
        if (rest.empty()) continue;
        static const wchar_t* const ATTRH[] = { L"只读", L"隐藏", L"系统", L"存档", L"归档",
                                                L"加密", L"压缩", L"临时", NULL };
        bool other = false;
        for (const wchar_t* const* q = ATTRH; *q; q++)
            if (rest.compare(0, wcslen(*q), *q) == 0) { other = true; break; }
        int td = -1;
        if (!other && (XjsNlTypeExpr(rest, &td) || !XjsNlExtSql("Ext", rest).empty() ||
                       !XjsNlSizeSql("Size", rest).empty())) other = true;
        if (!other) return true;
    }
    return false;
}
/* 空词前面的主语/方位 (`里面空的文件夹` / `文件夹里啥都没有的文件夹`): 只交代"说的是里面" */
static void XjsAiStripInnerSubject(std::wstring* head) {
    (void)XjsAiPeelInnerSubj(head);
}
/* 空词头的归一: 句首祈使/量词/范围/方位 + 尾"的" (`找一个空文件夹` 的 `找一个空`)。
   只用于"整串最后落在外层目录"的句子, 不做通用递归解析。 */
static void XjsAiNormEmptyHead(std::wstring* head) {
    /* 模糊量词 (很多/许多/大量…): 空目录这一档里它们只是"很多个空目录"的语气, 不改变条件。
       放在这里而不是共享量词表: 尺寸/包含两档按"至少 N 个"吃这些词, 语义完全不同 */
    static const wchar_t* const MANY[] = {
        L"很大一堆", L"一大堆", L"很多", L"许多", L"大量", L"好多", L"不少", L"无数", NULL
    };
    for (;;) {
        const std::wstring before = *head;
        *head = XjsNlTrim(XjsNlStripLeadPhrase(*head));
        XjsAiStripInnerSubject(head);
        size_t qn = 0;
        if (XjsNlQuantHead(*head, &qn)) {
            /* `全部盘的空`: `全部` 是盘符短语的一部分, 剥掉只剩 `盘` (路径档认不出) */
            const std::wstring rest = XjsNlTrim(head->substr(qn));
            const bool diskPhrase = !rest.empty() &&
                (rest[0] == L'盘' || rest[0] == L'区' || rest.compare(0, 2, L"磁盘") == 0);
            if (!diskPhrase) *head = rest;
        }
        for (const wchar_t* const* p = MANY; *p; p++) {
            const size_t n = wcslen(*p);
            if (head->size() <= n || _wcsnicmp(head->c_str(), *p, n) != 0) continue;
            *head = XjsNlTrim(head->substr(n));
            break;
        }
        XjsAiStripScopeHead(head);
        while (!head->empty() && head->back() == L'的') head->pop_back();
        *head = XjsNlTrim(*head);
        if (*head == before) break;
    }
}
/* 外层是目录时, 前缀里的**排除式扩展名** (`没有视频` / `不含pdf`) 说的是"里面没有这类子项",
   不是"目录自身的扩展名不等于…" (目录没有扩展名, 后者恒真)。转成 CONTAIN 才是有意义的条件 */
void XjsAiNegExtToContain(std::vector<XjsNlAiCond>* pre) {
    for (auto& c : *pre) {
        if (c.dim != XQD_EXT) continue;
        const std::string sql = XjsNlExtSql("Ext", c.value);
        if (sql.find("!=") == std::string::npos && sql.find("NOT IN") == std::string::npos) continue;
        std::wstring v = c.value;
        while (!v.empty() && v.back() == L'的') v.pop_back();
        if (v.empty()) continue;
        c.dim = XQD_CONTAIN;
        c.value = v;
        c.pin = -1;
    }
}
static void XjsAiPushEmptyFolder(std::vector<XjsNlAiCond>* out, const std::wstring& extValue) {
    XjsNlAiCond c;
    c.dim = XQD_CONTAIN;
    c.value = L"没有文件和子文件夹";                 /* 文件 0 个 且 子目录 0 个 = 空目录 */
    c.pin = -1;
    XjsAiPush(out, c);
    XjsNlAiCond e;
    e.dim = XQD_EXT;
    e.value = extValue;                               /* 文件夹 / 目录 */
    e.pin = -1;
    XjsAiPush(out, e);
}
bool XjsAiTryEmptyFolder(const std::wstring& sIn, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    std::wstring s = sIn;
    /* 疑问代词插在容器词与空词中间 (`桌面上的文件夹哪些是空的`): 外层对象是那个目录词,
       问句只是语气 —— 把空词挪到容器词前面, 变成既有的 `前缀 + 空 + 容器` 形状
       (2026-10-24 语料: 原先整句红字)。`哪些` 后面接的不是空词就不动, 别的问句不归这档 */
    {
        static const wchar_t* const QW[] = { L"哪些是", L"哪个是", L"哪些个", L"哪些", L"哪个", NULL };
        for (const wchar_t* const* qw = QW; *qw; qw++) {
            const size_t qn = wcslen(*qw);
            const size_t at = s.find(*qw);
            if (at == std::wstring::npos) continue;
            std::wstring tail2 = XjsNlTrim(s.substr(at + qn));
            if (!XjsAiIsEmptyWord(tail2)) continue;
            std::wstring headq = s.substr(0, at);
            /* 容器词后面还挂着方位词 (`文件夹里哪些是空的`): `里` 只是交代"说的是里面" */
            while (!headq.empty() && (headq.back() == L'里' || headq.back() == L'中' || headq.back() == L'内')) {
                headq.pop_back();
                headq = XjsNlTrim(headq);
            }
            size_t ts2 = 0;
            int d2 = -1;
            if (!XjsNlTypeTail(headq, &ts2, &d2) || d2 != 1) continue;
            s = headq.substr(0, ts2) + tail2 + headq.substr(ts2);
            break;
        }
    }
    size_t ts = 0;
    int isDir = 0;
    if (!XjsNlTypeTail(s, &ts, &isDir) || ts == 0 || isDir != 1) return false;
    std::wstring head = XjsNlTrim(s.substr(0, ts));
    XjsAiNormEmptyHead(&head);                        /* `找一个空文件夹` / `里面空的文件夹` */
    const std::wstring extValue = XjsNlTrim(s.substr(ts));
    if (XjsAiIsEmptyWord(head)) { XjsAiPushEmptyFolder(out, extValue); return true; }
    /* 前缀条件 + 空 (`昨天修改的空文件夹` / `C盘里的空文件夹`): 空词前面那截先按普通条件解析,
       成条件才成立 (时间/路径/大小/名称都可以)。空词按长词在前找后缀。
       **词表只用 XJS_AI_EMPTY_WORDS 一份**: 早前这里另抄了 7 个短词, `啥也没有`/`空荡荡`
       一族在"前缀 + 空"里整片读不懂 (2026-10-21 表对账)。 */
    for (const wchar_t* const* p = XJS_AI_EMPTY_WORDS; *p; p++) {
        const size_t n = wcslen(*p);
        if (head.size() <= n || _wcsicmp(head.c_str() + head.size() - n, *p) != 0) continue;
        const std::wstring prefix = XjsNlTrim(head.substr(0, head.size() - n));
        if (prefix.empty()) continue;
        /* `空的空文件夹` 这种空词叠用: 前半截本身就是空词, 再解析只能出 `Size = 0`
           (与"空目录"矛盾) —— 让位给 ②b2 的闸回红字 (2026-10-20 审计) */
        if (XjsAiIsEmptySide(prefix)) continue;
        std::vector<XjsNlAiCond> pre;
        if (!XjsAiParseClause(prefix, &pre, cx.Next()) || pre.empty()) continue;
        XjsAiNegExtToContain(&pre);
        for (const auto& c : pre) XjsAiPush(out, c);
        XjsAiPushEmptyFolder(out, extValue);
        return true;
    }
    return false;
}

/* ==================== 目录内容形态 ("只有…" / "既有…又有…") ==================== */
/* 一段是不是"文件" (1) / "目录" (2), 可带 只包含/只有/有/包含 前缀 */
static int XjsAiFolderItemKind(std::wstring w) {
    static const wchar_t* const PRE[] = {
        L"只包含", L"只含有", L"只含", L"仅包含", L"仅含有", L"仅含",
        L"只有", L"仅有", L"全是", L"都是", L"光有", L"包含",
        L"只放", L"只装", L"只存", L"清一色", L"有", NULL
    };
    for (const wchar_t* const* p = PRE; *p; p++) {
        const size_t n = wcslen(*p);
        if (w.size() > n && _wcsnicmp(w.c_str(), *p, n) == 0) { w = XjsNlTrim(w.substr(n)); break; }
    }
    while (!w.empty() && (w[0] == L'了' || w[0] == L'着')) w = XjsNlTrim(w.substr(1));
    if (w == L"文件") return 1;
    if (w == L"文件夹" || w == L"目录" || w == L"子文件夹" || w == L"子目录") return 2;
    return 0;
}
/* `只有…` → 包含档规范值:
     只有文件        → 有文件和没有子文件夹
     只有目录        → 有目录和没有文件
     只有文件或者目录 → 有文件和没有子文件夹或者有目录和没有文件
   "只有 X" = X 至少 1 个, 且另一类 0 个; 两种都写 = 两段排他形态的 OR。 */
/* 排他前缀 (只此一份: `XjsAiOnlyValue` 与"外层目录 + 单格式"的排斥闸共用) */
static const wchar_t* const XJS_AI_ONLY_LEADS[] = {
    L"全部都是", L"全部是", L"全部都", L"全都是", L"统统是", L"通通是", L"一律是", L"均是", L"均为",
    L"只包含", L"只含有", L"只含", L"仅包含", L"仅含有", L"仅含",
    L"只剩下", L"只剩", L"只有", L"仅有", L"全是", L"都是",
    L"光有", L"只留", L"只余", L"只存放", L"只存", L"只放", L"只装", L"清一色", NULL
};
bool XjsAiOnlyValue(std::wstring head, std::wstring* value) {
    if (!value) return false;
    bool only = false;
    for (const wchar_t* const* p = XJS_AI_ONLY_LEADS; *p; p++) {
        const size_t n = wcslen(*p);
        if (head.size() > n && _wcsnicmp(head.c_str(), *p, n) == 0) {
            head = XjsNlTrim(head.substr(n));
            only = true;
            break;
        }
    }
    if (!only || head.empty()) return false;
    /* `只放了文件` / `只装着目录`: 动词后的 了/着 是时态助词, 不是内容 */
    while (!head.empty() && (head[0] == L'了' || head[0] == L'着')) head = XjsNlTrim(head.substr(1));
    if (head.empty()) return false;
    /* `只有文件没有文件夹的文件夹`: 后半句是同一件事的否定说法。
       左类 = 正选, 右类必须与它不同 (只有文件没有文件夹 = 只有文件);
       两边同类 (`只有文件没有文件`) = 自相矛盾, 回假 */
    {
        static const wchar_t* const NEG[] = { L"没有", L"不含", NULL };
        for (const wchar_t* const* np = NEG; *np; np++) {
            const size_t nn = wcslen(*np);
            const size_t at = head.find(*np);
            if (at == std::wstring::npos || at == 0) continue;
            const int kl = XjsAiFolderItemKind(XjsNlTrim(head.substr(0, at)));
            const int kr = XjsAiFolderItemKind(XjsNlTrim(head.substr(at + nn)));
            if (!kl || !kr) continue;
            if (kl == kr) return false;
            *value = (kl == 1) ? L"有文件和没有子文件夹" : L"有目录和没有文件";
            return true;
        }
    }
    /* `只有文件夹和目录`: `和/与/及` 只在两侧是**同一类**时才是同义重复 (仍是排他);
       两侧不同 (`只有文件和目录`) 不表达, 回假 (2026-10-20 已定边界) */
    {
        static const wchar_t* const ANDC[] = { L"和", L"与", L"及", L"跟", NULL };
        for (const wchar_t* const* ap = ANDC; *ap; ap++) {
            const size_t n = wcslen(*ap);
            const size_t at = head.find(*ap);
            if (at == std::wstring::npos || at == 0) continue;
            const int kl = XjsAiFolderItemKind(XjsNlTrim(head.substr(0, at)));
            const int kr = XjsAiFolderItemKind(XjsNlTrim(head.substr(at + n)));
            if (!kl || !kr || kl != kr) continue;
            *value = (kl == 1) ? L"有文件和没有子文件夹" : L"有目录和没有文件";
            return true;
        }
    }
    static const wchar_t* const OR[] = { L"或者", L"或是", L"还是", L"或", L"、", L"/", NULL };
    value->clear();
    const int one = XjsAiFolderItemKind(head);
    if (one == 1) *value = L"有文件和没有子文件夹";
    else if (one == 2) *value = L"有目录和没有文件";
    else {
        for (const wchar_t* const* p = OR; *p; p++) {
            const size_t n = wcslen(*p);
            const size_t at = head.find(*p);
            if (at == std::wstring::npos || at == 0) continue;
            const int kl = XjsAiFolderItemKind(XjsNlTrim(head.substr(0, at)));
            const int kr = XjsAiFolderItemKind(XjsNlTrim(head.substr(at + n)));
            if (!kl || !kr) continue;
            if (kl == kr) *value = (kl == 1) ? L"有文件和没有子文件夹" : L"有目录和没有文件";
            else if (kl == 1) *value = L"有文件和没有子文件夹或者有目录和没有文件";
            else *value = L"有目录和没有文件或者有文件和没有子文件夹";
            break;
        }
    }
    return !value->empty();
}
/* 一条条件能不能进包含档的计数脚本 (Ext/Size/Score/Type + 名字 + 属性 + 时间三档 + 纯类型词) */
static bool XjsAiContainCondOk(const XjsNlAiCond& c) {
    if (c.dim == XQD_EXT || c.dim == XQD_SIZE || c.dim == XQD_SCORE || c.dim == XQD_TYPE) return true;
    /* **子项名字** (`里面有英文` / `里面有报告`): 引擎 `db.match(id, 模式[, 目标])` 与 SQL regexp
       同源 (2026-10-22 上线)，宿主逐子项编 Lua。特征层与字面量**都收** —— 字面量生成的就是
       `文件名包含报告` 那一形 (通配缺省 = 包含即命中)，"必须有正则形才收"那条闸在 db.match
       上线后已无意义 (2026-10-22 用户口径"丰富 @包含: 的内容") */
    if (c.dim == XQD_NAME) return true;
    /* 子项属性 / 子项时间 (2026-10-22 用户点名): -3 有 `db.attr(id)` 与 `db.ctime/mtime/atime(id)`
       (13 位 Unix 毫秒)，宿主把 `FAttr ~ 'H'` 翻成位测试、把日期串折成毫秒比较。
       翻不了的原子 (时间并集 OR / 内容 / 未知属性字母) 由宿主回空 = 红字，不在这里放行 */
    if (c.dim == XQD_ATTR) return true;
    if (c.dim == XQD_CTIME || c.dim == XQD_MTIME || c.dim == XQD_ATIME) return true;
    return false;
}
/* 包含档内层主体 → 条件 (契约见 xjs_nl.h)。拆句器验形状与宿主编脚本共用同一个入口。
   `types` = 宿主的分类词典 (给了才认子项条件里的 `分类是文档`; 老调用点不传 = 行为不变) */
bool XjsNlContainInnerConds(const std::wstring& subject, std::vector<XjsNlAiCond>* out, int depth,
                            const std::vector<std::wstring>* types) {
    if (!out) return false;
    const std::wstring t = XjsNlTrim(subject);
    if (t.empty()) return false;
    /* 这一条路**没有触发词典** (契约签名里就没 dict): 于是 `@包含:` 的内层主体拿不到用户教的词,
       而同一截文字在主链上却能用 —— 同深度同 types 的 memo 结果因此不能两边互借, 指纹按 dict=null 单算一份。
       把词典接进内层要先确认宿主的包含档 Lua 编译器认不认 @路径: 那颗 (内层出现非名字档 = 编不出计数器), 别在这儿顺手改 */
    const XjsAiCtx cx{ depth, types, nullptr, XjsAiVocabFp(types, nullptr) };
    if (XjsAiParseClause(t, out, cx) && !out->empty()) return true;
    out->clear();
    /* 一条档都不沾 = 把这截当**子项名字包含** (`里面有报告`)。这句既然已经是包含形状
       (方位主语 + 标记词)，用户写的就是"里面有个叫这名字的"，比红字更贴合。
       **但只接"像个名字"的串**：单字 (`有些视频` 剥剩 `些`) 与挂着指代/方位尾巴的
       (`3个视频之中`) 都是半句话，收下来就是一条谁也筛不出的字面量 (2026-10-22 矩阵实锤) */
    if (t.size() < 2) return false;
    /* 整串就是个标记词 (`包含存着视频的文件夹` 被切成 包含 + 存着 + 视频 + 文件夹 时，
       `存着` 会被当成内层主体) —— 那是虚词，不是名字 */
    for (const wchar_t* const* p = XJS_AI_CONTAIN_MARK; *p; p++)
        if (_wcsicmp(t.c_str(), *p) == 0) return false;
    /* 数不出的残词 (`3个视频以上视频` / `很多` / `上百`) 不是名字：模糊量整串、
       挂着比较语或计数标签的，都是**上一段没切干净**，收成字面量就是一条谁也对不上的条件 */
    if (XjsNlContainVagueOnly(t)) return false;
    /* 整串就是**纯数量说法** (`3个` / `至少3个` / `5个以上`): 没说数什么 = 半句话。
       收成字面量会静默变成"至少 1 个名叫『3个』的子项" (`文件夹里有3个` 曾出
       {主体=3个;cmp=0;n=1}, 2026-10-24 实测) —— 计数没取走时主体不允许是计数词本身 */
    if (XjsNlContainCountOnly(t)) return false;
    /* "单字母 + 属性" (`U属性` / `V属性或G属性`): 这是**属性字母**的说法, 不认识的字母该红字 ——
       不许当子项名字收下 (`有U属性的文件` 曾落成 `@包含:U属性` = 假条件, 2026-10-23 实测)。
       **只拦真写着 `属性` 二字的** —— 裸 ASCII 词 (`含有todo` 的 `todo`) 是名字关键词,
       2026-10-25 起由名称路收下 (整串纯字母一律拒会把它误伤成红字) */
    if (t.find(L"属性") != std::wstring::npos) {
        std::wstring s2 = t;
        for (size_t at = s2.find(L"属性"); at != std::wstring::npos; at = s2.find(L"属性"))
            s2.erase(at, 2);
        static const wchar_t* const J[] = { L"或者", L"或", L"和", L"与", L"及", L"、", NULL };
        for (const wchar_t* const* p = J; *p; p++) {
            const size_t n = wcslen(*p);
            for (size_t at = s2.find(*p); at != std::wstring::npos; at = s2.find(*p)) s2.erase(at, n);
        }
        bool letters = !s2.empty();
        for (const wchar_t ch : s2) if (ch >= 0x80 || !iswalpha(ch)) { letters = false; break; }
        if (letters) return false;
    }
    static const wchar_t* const CRUMB[] = {
        L"以上", L"以下", L"以内", L"之内", L"到", L"至", L"大于", L"小于", L"等于",
        L"超过", L"不少于", L"不超过", L"至少", L"最多", L"最少", L"正好", L"恰好",
        L"数量", L"个数", L"数目", L"条数", L"项数", NULL
    };
    for (const wchar_t* const* p = CRUMB; *p; p++) if (t.find(*p) != std::wstring::npos) return false;
    static const wchar_t* const BADTAIL[] = {
        L"之中", L"之类", L"等等", L"那些", L"这些", L"什么的", NULL
    };
    for (const wchar_t* const* p = BADTAIL; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() > n && _wcsicmp(t.c_str() + t.size() - n, *p) == 0) return false;
    }
    /* 要的是库里没有的那一维 (`有密码的压缩包` / `文件夹里有带封面的mp3`): 收成"名字里含这几个字"
       的子项是一条谁也筛不出的假条件 —— 让这一截回假, 由 XjsAiExplainFailure 报出维度名
       (2026-10-22 实测 `有密码的压缩包` 曾落成 包含(密码的压缩包)) */
    {
        std::wstring dim;
        if (XjsNlAiNoDimName(t, &dim)) return false;
    }
    /* 疑问词残渣当主体 (`文件夹里有什么视频` / `有多少种格式`): 在问问题, 不是在说子项名字
       —— 收成字面量是恒空假条件, 回假整句红字 (2026-11-03 审计) */
    if (XjsAiQuestionResidue(t)) return false;
    /* 模糊时长/泛时词当主体 (`存了很久` 的 很久 / `有史以来` 的 史以来 / `有几多` 的 几多):
       说的是"时间上说不清", 不是子项名字 —— 无锚时长与 `刚下载的`/`很久以前` 同一条
       "不拍窗"口径, 红字 (2026-11-03 审计) */
    static const wchar_t* const VAGUE_T[] = {
        L"很久", L"好久", L"许久", L"很长时间", L"好长时间", L"很久很久",
        L"史以来", L"有史以来", NULL };
    for (const wchar_t* const* p = VAGUE_T; *p; p++)
        if (t.find(*p) != std::wstring::npos) return false;
    XjsNlAiCond c;
    c.dim = XQD_NAME;
    c.value = XjsAiLitEsc(t);           /* 子项名字按字面量比 (元字符不许当正则用) */
    c.pin = XMODE_REGEX;
    out->push_back(c);
    return true;
}
static bool XjsAiContainSideOk(const std::wstring& side, const XjsAiCtx& cx) {
    const std::wstring t = XjsNlTrim(side);
    /* "单字母 + 属性" (`U属性` / `V属性`): 那是**属性字母**的说法，不认识的字母该红字 ——
       不许掉进包含档当成子项名字 (`有U属性的文件` 曾落成 `@包含:U属性` = 假条件, 2026-10-23) */
    if (t.size() >= 3 && t[0] < 0x80 && iswalpha(t[0]) && _wcsicmp(t.c_str() + 1, L"属性") == 0) return false;
    /* 空词不是被数的东西 (`空与空的文件夹` / `文件夹与空`): 尺寸档把 `空` 读成 0 字节,
       收下来就是 `包含(0 字节)` 的假条件 (2026-10-20 审计) */
    if (XjsAiIsEmptySide(t)) return false;
    /* 排他说法 (`只有文件`) 不是能被"数"的正面主体: 段内只有…表达不了, 整段 only 由
       XjsAiOnlyValue 接 (`只有文件和目录的文件夹` 曾落成 包含:[只有文件和目录],
       2026-10-20 审计) */
    if (t[0] == L'只' || t[0] == L'仅' || t[0] == L'光' || t[0] == L'清') return false;
    /* 否定侧 (`没有视频`) 不能当"两样都有"的正面主体: 扩展名档会把它编成"非视频文件"，
       与"里面没有视频"不是一回事 (2026-10-20 回归) */
    static const wchar_t* const NEG[] = {
        L"没有", L"不含", L"不要", L"排除", L"除了", L"非", L"不", NULL
    };
    for (const wchar_t* const* p = NEG; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() >= n && _wcsnicmp(t.c_str(), *p, n) == 0) return false;
    }
    std::vector<XjsNlAiCond> cs;
    if (!XjsAiParseClause(side, &cs, cx.Next()) || cs.empty()) return false;
    for (const auto& c : cs) {
        if (!XjsAiContainCondOk(c)) return false;
        if (c.dim == XQD_EXT) {
            const std::string sql = XjsNlExtSql("Ext", c.value);
            if (sql.find("Ext != ") != std::string::npos ||
                sql.find("Ext NOT IN") != std::string::npos) return false;
        }
    }
    return true;
}
/* `既有X又有Y` / `X+ Y` (裸形式) → 包含(两样都有)。
   文件/目录这一对落规范 `文件和目录`; 其它主体 (视频+图片 / 大于100M+大文件…) 只要
   双方都能进包含档, 就按 `X和Y` 原样落 (宿主按 AND 分别计数)。
   带 `有/包含` 前缀的 (`有视频和图片`) 不在这里接 —— 既有的包含前缀路已经能出同一个值。 */
static bool XjsAiBothValue(std::wstring head, std::wstring* value, const XjsAiCtx& cx, bool folderCtx) {
    if (!value) return false;
    value->clear();
    static const wchar_t* const LEAD[] = {
        L"既包含", L"既含有", L"既有", L"又包含", L"又含有", L"又有", L"既含", L"又含", NULL
    };
    bool hadLead = false;
    for (const wchar_t* const* p = LEAD; *p; p++) {
        const size_t n = wcslen(*p);
        if (head.size() > n && _wcsnicmp(head.c_str(), *p, n) == 0) {
            head = XjsNlTrim(head.substr(n));
            hadLead = true;
            break;
        }
    }
    /* `文件与目录都有` / `视频和图片都有的文件夹`: 句尾 `都有` 就是"两样都有"的标记词,
       剥掉后再按连接词切 (2026-10-20 审计: 原先整句读不懂) */
    if (!hadLead) {
        static const wchar_t* const DOU[] = { L"都包含", L"都含有", L"都有", NULL };
        for (const wchar_t* const* p = DOU; *p; p++) {
            const size_t n = wcslen(*p);
            if (head.size() > n && _wcsicmp(head.c_str() + head.size() - n, *p) == 0) {
                head = XjsNlTrim(head.substr(0, head.size() - n));
                hadLead = true;
                break;
            }
        }
    }
    /* `有视频有图片的文件夹` / `有文件有目录的文件夹` (2026-10-20 审计): 每个 `有` 带一个主体,
       后一个 `有` 就是 AND 连接词。只剥**前导**那一个, 剩下的由 JOIN 表切; 只有一个 `有`
       (`有视频的文件夹`) 时 JOIN 找不到切点 → 回假, 仍走包含档旧口径。
       这一支的取值**保留用户原连接词** (`视频也有图片` / `文件+目录`), 与 `既有…又有…`
       归一成 `和` 的口径分开: 前者是口语列举, 后者是规范双主体说法。 */
    bool keepJoin = false;
    if (!hadLead && !head.empty() && head[0] == L'有') {
        head = XjsNlTrim(head.substr(1));
        hadLead = true;
        keepJoin = true;
    }
    /* 没有 `既有/又有/有…有…` 的显式提示时 (`视频+文档` / `图片、pdf` / 无目录上下文的
       `视频和文档`), 那是格式并集不是"目录里两样都有" —— 交给扩展名档拼一颗 OR。
       判据只看语法形状, 不按具体词特判 (2026-10-20 矩阵: 原先被本档抢成 @包含)。 */
    if (!hadLead && !folderCtx) return false;
    /* `、` 在扩展名/包含口径里都是"任一", 不能当 AND 的 `既有…又有…` 连接词 */
    static const wchar_t* const JOIN[] = {
        L"又包含", L"又含有", L"又含", L"又有", L"又", L"也有", L"也", L"+", L"＋",
        /* `既有` 在句中 (`文件既有目录的文件夹`): 句首那颗由 LEAD 剥, 剥剩下的这半句靠它接
           (此前只有裸 `有` 会把 `既` 孤悬左段过不了 ContainSideOk) */
        L"既有",
        L"和", L"与", L"及", L"有", NULL
    };
    for (const wchar_t* const* p = JOIN; *p; p++) {
        const size_t n = wcslen(*p);
        const size_t at = head.find(*p);
        if (at == std::wstring::npos || at == 0) continue;
        /* 裸 `有` 前面站着 `没` = 它是 `没有` 的一半, 不是连接词: `文件名是数字开头的没有视频
           的文件夹` 曾在这里被切成 `开头的没` + `视频`, 拼出 CONTAIN[开头的没和视频] 假主体
           (2026-10-24 实测; 切点让给 XjsNlContainParts 的 NEG 表, 它才是 `没有` 的正主) */
        if (at > 0 && head[at - 1] == L'没' && _wcsicmp(*p, L"有") == 0) continue;
        const std::wstring l = XjsNlTrim(head.substr(0, at));
        const std::wstring r = XjsNlTrim(head.substr(at + n));
        /* 裸 `有` / `也` / `又` 不是包含档认得的分隔词 (会被当成主体的一部分), 归一成 `和`;
           其余保留原文 (也有/又有/+ 都在 XjsNlContainParts 的 AND 表里) */
        const std::wstring j = *p;
        const bool bare = (j == L"有" || j == L"也" || j == L"又");
        const std::wstring joiner = (keepJoin && !bare) ? j : L"和";
        /* 排他前缀 (`只有文件和目录`) 不是"两样都有": `只有` = 别无他物, 当成 AND 收下来
           会把集合静默放大成"两样都有" (2026-10-20 审计) */
        const bool onlyL = !l.empty() && (l[0] == L'只' || l[0] == L'仅' || l[0] == L'光' || l[0] == L'清');
        const bool onlyR = !r.empty() && (r[0] == L'只' || r[0] == L'仅' || r[0] == L'光' || r[0] == L'清');
        if (onlyL || onlyR) continue;
        const int kl = XjsAiFolderItemKind(l);
        const int kr = XjsAiFolderItemKind(r);
        if (kl && kr && kl != kr) { *value = l + joiner + r; return true; }
        if (!XjsAiContainSideOk(l, cx)) continue;
        if (!XjsAiContainSideOk(r, cx)) {
            /* 三样都有 (`既有视频又有图片又有文档`): 右边本身又是一句"又有…" —— 递归并进来,
               值 = 各主体用 `和` 连起来 (宿主按 AND 分别计数) */
            std::wstring rv;
            if (XjsAiBothValue(r, &rv, cx.Next(), true)) { *value = l + L"和" + rv; return true; }
            continue;
        }
        *value = l + joiner + r;
        return true;
    }
    return false;
}
static void XjsAiPushContainExt(std::vector<XjsNlAiCond>* out, const std::wstring& value,
                                const std::wstring& extValue);   /* 定义在下 */
/* 外层目录各档的"头"归一: 范围词 (`所有/全部/每个`) + 句首祈使/量词 + 尾 `的`。
   `一个只有文件的文件夹` / `找一些没有视频的文件夹` 曾因量词没剥而整句读不懂
   (2026-10-20 审计)。**只归一, 不改语义** —— 剥完仍然按原口径判。
   三条纪律 (都是踩过的):
   ① **不能用 XjsAiNormHead**: 它过 XjsNlScopeStrip 会把 `只有` 当范围词剥掉, 而 `只有文件`
      的 `只有` 正是本档的语义词;
   ② 只剥 **qn >= 2** 的量词: 裸量词 `只` 与副词 `只` 同形 (`只要没有视频和文档` 曾被剥成
      `要没有视频和文档`);
   ③ 剥完得**真的是个目录内容短语**才算数: `5个视频以上` 的 `5个` 是计数的一部分, 剥掉就剩
      `视频以上` (读不懂) —— 判据 = 剩下那截能进 only / 两样都有 / 带显式个数的包含。 */
static bool XjsAiFolderHeadTailOk(const std::wstring& r) {
    std::wstring t = r, v;
    while (!t.empty() && t.back() == L'的') t.pop_back();
    t = XjsNlTrim(t);
    if (t.empty()) return false;
    if (XjsAiOnlyValue(t, &v)) return true;
    if (XjsAiBothValue(t, &v, XjsAiCtx{}, true)) return true;
    std::vector<XjsNlContainPart> ps;
    if (XjsNlContainParts(t, &ps) && !ps.empty()) {
        for (const auto& p : ps) {
            if (p.cmp == 0) continue;
            /* 主体里还挂着比较语 (`视频以上`) = **区间被切坏了**, 不是"目录内容短语":
               `2个视频以上5个以内的文件夹` 的 `2个` 会被 TakeCount 的尾置路当成"5个以内"的
               量词留痕, 剥掉就丢掉下界 (2026-10-20 区间计数实测)。判据只看语法形状。 */
            if (p.subject.empty()) return false;
            static const wchar_t* const QW[] = { L"及以上", L"以上", L"以内", L"以下", L"之内", NULL };
            for (const wchar_t* const* q = QW; *q; q++)
                if (p.subject.find(*q) != std::wstring::npos) return false;
            return true;
        }
    }
    return false;
}
void XjsAiNormFolderHead(std::wstring* head) {
    /* 头里有"或"分支时, 前导量词属于**第一个分支** (`3个视频或者4个文档` 的 `3个`):
       剥掉就把它静默放宽成"至少 1 个"(2026-10-20 审计实测 → 生成 `视频或者4个文档`) */
    static const wchar_t* const ORSEP[] = { L"或者", L"或是", L"还是", L"或", NULL };
    auto hasOr = [](const std::wstring& s) {
        for (const wchar_t* const* p = ORSEP; *p; p++)
            if (s.find(*p) != std::wstring::npos) return true;
        return false;
    };
    for (;;) {
        const std::wstring before = *head;
        XjsAiStripScopeHead(head);
        *head = XjsNlTrim(XjsNlStripLeadPhrase(*head));
        size_t qn = 0;
        /* 区间计数 (`2个视频以上5个以内`): `2个` 是**下界**不是量词, 一个字都不许剥 ——
           剥了就只剩上界, 用户写的 2..5 静默变成 >=5 (2026-10-20 区间实测)。
           判据来自自然语言模块, 别在这里再猜一遍形状 */
        if (!XjsNlContainIsRange(*head) && !hasOr(*head) &&
            XjsNlQuantHead(*head, &qn) && qn >= 2) {
            const std::wstring rest = XjsNlTrim(head->substr(qn));
            if (XjsAiFolderHeadTailOk(rest)) *head = rest;
        }
        while (!head->empty() && head->back() == L'的') head->pop_back();
        *head = XjsNlTrim(*head);
        if (*head == before) break;
    }
}
/* 外层目录 + 排他前缀 + **非类型内容** (`只有视频的文件夹` / `仅含图片的文件夹`):
   搜索表达不了"别无他物", 扩展名档又会把 `只有/仅含` 当 scope 剥掉 —— 落下来就静默
   放宽成"里面有视频" (2026-10-21 审计; 文档早已把这一类列为已知缺口, 应红字)。
   必须在 ParseClause 入口就拦: 尾段前缀的归一化重试会剥掉 `仅` 再读成 `包含视频`,
   放在单档里挡不住 (`仅包含视频的文件夹` 曾从 ⑫ 的前缀递归绕回 CONTAIN)。 */
bool XjsAiOnlyDirHeadLeak(const std::wstring& s) {
    size_t ts = 0;
    int d = 0;
    if (!XjsNlTypeTail(s, &ts, &d) || ts == 0 || d != 1 || s[ts - 1] != L'的') return false;
    std::wstring head = XjsNlTrim(s.substr(0, ts - 1));
    XjsAiNormFolderHead(&head);
    for (const wchar_t* const* p = XJS_AI_ONLY_LEADS; *p; p++) {
        const size_t n = wcslen(*p);
        if (head.size() <= n || _wcsnicmp(head.c_str(), *p, n) != 0) continue;
        std::wstring v;
        if (XjsAiOnlyValue(head, &v)) return false;    /* 类型内容 (`只有文件`) 是另一档 */
        /* `只有3个文件` / `只有一个文件` = **正好 N 个**: `只有` 是计数的前置算子
           (XJS_NL_CONTAIN_PRE cmp=3), 不是排他内容 —— 放行给 ②d/裸计数 */
        std::vector<XjsNlContainPart> ps;
        if (XjsNlContainParts(head, &ps) && !ps.empty()) {
            bool countOnly = true;
            for (const auto& c : ps)
                if (c.cmp == 0 || c.subject.empty() || !XjsNlAiHeadOk(c.subject)) {
                    countOnly = false; break;
                }
            if (countOnly) return false;
        }
        return true;                                   /* 其余排他内容 (`只有视频`) = 红字 */
    }
    return false;
}

/* 外层目录 + 单一格式 (`视频的文件夹` / `程序或者压缩包的文件夹`):
   `X的文件夹` 里 X 是格式/扩展名时, 说的是"里面装着 X 的文件夹" —— 尾段扩展名路会把它
   拆成 `扩展名:X` + `扩展名:文件夹` (同一子项不可能既是 X 又是目录, 恒空)。
   只接**单个正选 EXT 条件**且 SQL 里没有 IsDir/OR 的纯格式头; 类型词/时间/名称/大小
   各有自己的语义, 不在这一档接。 */
bool XjsAiTryFolderFormat(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    size_t ts = 0;
    int isDir = 0;
    if (!XjsNlTypeTail(s, &ts, &isDir) || ts == 0 || isDir != 1) return false;
    if (s[ts - 1] != L'的') return false;
    std::wstring head = XjsNlTrim(s.substr(0, ts - 1));
    XjsAiNormFolderHead(&head);                       /* 范围/祈使/量词/尾 `的` 归一 */
    /* `扩展名.e的文件夹` / `后缀 .pdf 的文件夹`: 标签只是说明, 值从标签后面开始 */
    static const wchar_t* const EXTLABELS[] = {
        L"文件扩展名", L"扩展名", L"后缀名", L"后缀", L"文件格式", L"格式", NULL
    };
    for (const wchar_t* const* p = EXTLABELS; *p; p++) {
        const size_t n = wcslen(*p);
        if (head.size() > n && _wcsnicmp(head.c_str(), *p, n) == 0) {
            head = XjsNlTrim(head.substr(n));
            break;
        }
    }
    if (head.empty()) return false;
    if (XjsNlTypeExpr(head, &isDir)) return false;        /* 文件/文件夹/目录 不在此档 */
    std::vector<XjsNlAiCond> conds;
    if (!XjsAiParseClause(head, &conds, cx.Next()) || conds.empty()) return false;
    /* 头可以是一条或多条**包含档能编**的条件 (`大于100M的视频` = 大小 + 扩展名);
       必须至少有一条正选 EXT, 或者头本身以"文件"收尾 (`大文件的文件夹`) —— 后者是
       包含档能计数的文件条件, 与文档写明的 `大于100M的文件夹`(目录自身大小) 形状不同:
       前者的尺寸词长在"文件"上, 后者没有文件类型尾。 */
    bool fileTail = false;
    {
        size_t tts = 0;
        int td = -1;
        if (XjsNlTypeTail(head, &tts, &td) && tts > 0 && td == 0) fileTail = true;
    }
    bool hasExt = false;
    for (const auto& c : conds) {
        if (c.dim == XQD_EXT) {
            const std::string sql = XjsNlExtSql("Ext", c.value);
            /* 单个扩展名是 `Ext = 'e'`, 多个才是 `Ext IN (...)`; 排除式 (Ext != / NOT IN) 不接 */
            const bool posExt = sql.find("Ext = ") != std::string::npos ||
                                sql.find("Ext IN ") != std::string::npos;
            if (!posExt) {
                /* 头里的纯类型词 `文件` (= IsDir=0) 是文件条件的另一种写法 */
                if (fileTail && sql.find("IsDir = 0") != std::string::npos &&
                    sql.find("Ext ") == std::string::npos) continue;
                return false;
            }
            /* 头里要求**目录**时不接 (外层已经是目录, 同一个子项不可能又是目录): 只挡 `IsDir = 1`。
               `IsDir = 0` 现在是正选扩展名的**固有形状** (目录没有扩展名, 见 xjs_nl_ext.cpp),
               整串判 "IsDir" 会把 `视频的文件夹` 一族全判成读不懂 (2026-10-21 矩阵实锤) */
            if (sql.find("IsDir = 1") != std::string::npos) return false;
            if (sql.find(" OR ") != std::string::npos) return false;
            hasExt = true;
        } else if (c.dim == XQD_SIZE || c.dim == XQD_SCORE || c.dim == XQD_TYPE) {
            /* 包含档 Lua 能编的其它条件 */
        } else {
            int d = -1;
            if (!(c.dim == XQD_MTIME && XjsNlTypeExpr(c.value, &d))) return false;   /* 纯类型词 */
        }
    }
    if (!hasExt && !fileTail) return false;
    XjsAiPushContainExt(out, head, XjsNlTrim(s.substr(ts)));
    return true;
}
static void XjsAiPushContainExt(std::vector<XjsNlAiCond>* out, const std::wstring& value,
                                const std::wstring& extValue) {
    XjsNlAiCond c;
    c.dim = XQD_CONTAIN;
    c.value = value;
    c.pin = -1;
    XjsAiPush(out, c);
    XjsNlAiCond e;
    e.dim = XQD_EXT;
    e.value = extValue;
    e.pin = -1;
    XjsAiPush(out, e);
}
/* 外层目录 + "只有…" (`只有文件的文件夹` / `只有文件或者目录的文件夹`) */
bool XjsAiTryFolderOnly(const std::wstring& s, std::vector<XjsNlAiCond>* out) {
    size_t ts = 0;
    int isDir = 0;
    if (!XjsNlTypeTail(s, &ts, &isDir) || ts == 0 || isDir != 1) return false;
    if (s[ts - 1] != L'的') return false;
    std::wstring head = XjsNlTrim(s.substr(0, ts - 1));
    XjsAiNormFolderHead(&head);                       /* 范围/祈使/量词/尾 `的` 归一 */
    std::wstring value;
    if (!XjsAiOnlyValue(head, &value)) return false;
    XjsAiPushContainExt(out, value, XjsNlTrim(s.substr(ts)));
    return true;
}
/* 外层目录 + "两样都有" (`既有文件又有目录的文件夹` / `文件+目录的文件夹`) */
bool XjsAiTryFolderBoth(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    size_t ts = 0;
    int isDir = 0;
    if (!XjsNlTypeTail(s, &ts, &isDir) || ts == 0 || isDir != 1) return false;
    if (s[ts - 1] != L'的') return false;
    std::wstring head = XjsNlTrim(s.substr(0, ts - 1));
    XjsAiNormFolderHead(&head);                       /* 范围/祈使/量词/尾 `的` 归一 */
    std::wstring value;
    if (!XjsAiBothValue(head, &value, cx, true)) return false;
    XjsAiPushContainExt(out, value, XjsNlTrim(s.substr(ts)));
    return true;
}

/* ==================== 包含 (父子关联) ==================== */
/* `里面有视频` / `文件夹里包含三个视频` / `目录中带有…` / `下面有大于100M的文件` → `@包含:` 胶囊。
   **排在文件名/内容特征层之后**: `包含中文` 那种写法是文件名特征, 先被特征层领走 —— 这一档放前面
   会把 `包含中文` 抢成"里面有中文"。
   两段式 (2026-10-20 用户口径"有可以、包含则不行，要考虑全面"):
     ① 先剥**主语前缀** (`文件夹里` / `目录中` / `里面` / `其中`…) —— 它只交代"说的是目录里面";
     ② 再认**标记词** (`包含 / 含有 / 带有 / 具有 / 内有 / 里有 / 下面有 / 有`).
   原先只认 `文件夹里有` 这种连写, 换成 `文件夹里包含` 就整句读不懂。
   剥完剩的那截必须自己就能拆成条件 (递归走同一套链路) —— 拆不出来 = 这一档不成立。
   值存**剥完的那一截原文**: 胶囊上看得懂, 宿主再编一次也同一个结果。 */
bool XjsAiTryContain(const std::wstring& s, XjsNlAiCond* out, const XjsAiCtx& cx, bool* blocked) {
    if (blocked) *blocked = false;
    std::wstring t = XjsNlTrim(s);
    /* ① 主语前缀: 剥到不能再剥 (里面/里头 这类也收 —— 不改变条件)。
       裸 `文件夹` / `目录` 也要收: `文件夹包含exe` 和 `文件夹里包含exe` 是同一句话
       (2026-10-20 用户口径"文件夹包含exe 必要有'里面'?"——不该要求带方位词)。
       剥完找不到标记词的, 本档直接不成立 (return false), 不会把句子吞坏 */
    const bool hadSubj = XjsAiPeelInnerSubj(&t);   /* 主语/方位/介词前缀: 与形状闸、空词归一同一份 */
    /* `文件夹里只有文件` / `目录中全是目录`: 主语前缀后直接是"只有…", 没有 有/包含 标记词 ——
       走与 `只有文件的文件夹` 同一份 only 口径 (带口语前缀时也能落到包含) */
    {
        std::wstring only;
        if (XjsAiOnlyValue(t, &only)) {
            out->dim = XQD_CONTAIN;
            out->value = only;
            out->pin = -1;
            return true;
        }
    }
    /* `文件夹里既有文件又有目录`: 主语前缀后直接写"两样都有", 与 `既有…又有…的文件夹` 同口径 */
    {
        std::wstring both;
        if (XjsAiBothValue(t, &both, cx, hadSubj)) {
            out->dim = XQD_CONTAIN;
            out->value = both;
            out->pin = -1;
            return true;
        }
    }
    /* ② 标记词 (长词在前; `有` 最后, 最宽)。
       否定标记 (`没有…` / `不含…`) **整词留在值里** —— 剥掉就成肯定式了, 与"有"完全相反;
       包含档按"这一类 0 个"计价 (见 xjs_nl_contain.cpp 的否定式)。
       **否定只在有主语前缀时接** (`文件夹里没有视频` / `里面没有文档`): 裸 `没有文档` 是
       扩展名档的"排除文档", 不能被抢成"目录里没有文档" —— `没有文档的文件` 的尾段前缀
       递归就会走到这里, 抢了就把"不是文档的文件"变成"没有文档的目录"(恒空)。 */
    static const wchar_t* const MARK_NEG[] = { L"不包含", L"不含有", L"不带", L"没有", L"不含", NULL };
    bool hit = false;
    /* `有些视频` 的 `有` 是模糊量词的一部分, 不是包含标记词: 剥掉就把"至少 2 个"
       静默变成"至少 1 个" (2026-10-21 审计)。与 ContainParts 的段首剥除共用同一判据。 */
    const bool vagueHead = XjsNlContainStartsVague(t);
    /* 纯空词 (`里面没有东西` / `里头没有东西` / `文件夹里没有东西`) 必须先判: `没有` 是 MARK_NEG,
       先扫标记词就把它读成"里面有 0 个「东西」", 可 `没有东西` 本身在 XJS_AI_EMPTY_WORDS 里 =
       空目录。原先 `里面啥也没有` 能过、`里面没有东西` 红字 (2026-10-21 审计: 同一意思两种结果) */
    const bool emptyWord = hadSubj && XjsAiIsEmptyWord(t);
    if (hadSubj && !emptyWord)
        for (const wchar_t* const* p = MARK_NEG; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() <= n) continue;                   /* 标记词吃光整句 = 里面什么都没有, 不算 */
            if (_wcsnicmp(t.c_str(), *p, n) == 0) { hit = true; break; }
        }
    if (!hit)
        for (const wchar_t* const* p = XJS_AI_CONTAIN_MARK; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() <= n) continue;
            if (vagueHead && _wcsicmp(*p, L"有") == 0) continue;
            if (_wcsnicmp(t.c_str(), *p, n) != 0) continue;
            /* 裸 `有` 的词首护栏 (`有限公司的章程` 曾出 CONTAIN{限公司的章程} —— `有限`
               的 有 是词不是动词, 吃掉就把名词砍头; 与 HaveNameTail 同一张表, 2026-10-25 实锤)。
               标记词在扫描里恒打头, 词首表的词也全以 `有` 打头 → 从 0 比起 */
            if (_wcsicmp(*p, L"有") == 0) {
                bool wordHead = false;
                for (const wchar_t* const* q = XJS_AI_HAVE_WORD; *q; q++)
                    if (t.compare(0, wcslen(*q), *q) == 0) { wordHead = true; break; }
                if (wordHead) continue;
            }
            /* 单字 `含` 与裸 `安装` 的闸 (词表注释宣称的口径在此落地): 只有后面站着**显式个数/否定**时
               才当包含标记 (`含三个文件的目录` / `含没有标签的视频`); `含税发票清单` 的 含、
               `安装的游戏`/`安装包exe` 的 安装 是名词首字, 吃掉就把名词砍头出假条件 (2026-10-24 / 2026-10-29 审计) */
            if (_wcsicmp(*p, L"含") == 0 || _wcsicmp(*p, L"安装") == 0) {
                const std::wstring r = XjsNlTrim(t.substr(n));
                const bool cntHead = !r.empty() && (iswdigit((wint_t)r[0]) || XjsNlIsCnNum(r[0]) ||
                                                    r[0] == L'几' || wcschr(L"不没未", r[0]) != NULL);
                if (!cntHead) continue;
            }
            /* 标记词后面紧跟"容器后缀字"时，那两个字的词是**一个名词** (`收藏夹` / `回收站` /
               `文件箱`) 而不是"动词 + 宾语"：剥掉 `收藏` 会留下 `夹里的视频` 当子项名 =
               一条谁也筛不出的假条件 (2026-10-22 实测 `收藏夹里的视频`) */
            static const wchar_t* const NOUN_TAIL[] = {
                L"夹", L"架", L"栏", L"站", L"箱", L"柜", NULL };
            bool nounWord = false;
            for (const wchar_t* const* q = NOUN_TAIL; *q; q++)
                if (t.size() > n && _wcsnicmp(t.c_str() + n, *q, wcslen(*q)) == 0) { nounWord = true; break; }
            if (nounWord) continue;
            t = XjsNlTrim(t.substr(n)); hit = true;
            /* 标记词后面站的是**疑问代词** (`文件夹里有哪些说明书` 的 `哪些` / `桌面上有什么说明书`
               的 `什么`)：问"有哪些"的语气字，不是子项名字的一部分。留着就编出"名字里含
               『哪些说明书』"这种恒空假条件 —— 与句首 有哪些/有什么 同一口径 (xjs_nl.cpp 的 LEAD 表)。
               后面紧跟 `都/没/不/曾` 时不动 (`里有啥都没有的` 是空词形状，不是问句)。 */
            {
                static const wchar_t* const QW[] = {
                    L"都有哪些", L"有哪些", L"有什么", L"有啥", L"哪些", L"什么", L"啥", NULL
                };
                for (const wchar_t* const* q = QW; *q; q++) {
                    const size_t qn = wcslen(*q);
                    if (t.size() <= qn || _wcsnicmp(t.c_str(), *q, qn) != 0) continue;
                    const wchar_t nx = t[qn];
                    if (wcschr(L"都没不曾也", nx) != NULL) break;
                    t = XjsNlTrim(t.substr(qn));
                    break;
                }
            }
            break;
        }
    if (!hit && hadSubj && XjsAiIsEmptyWord(t)) {
        /* `文件夹里啥也没有` / `目录中空着`: 主语前缀 + 纯空词 = 空目录 (没有外层类型词也要认,
           用户写的就是这一句). 生成形状与 `空的文件夹` 一致 */
        out->dim = XQD_CONTAIN;
        out->value = L"没有文件和子文件夹";
        out->pin = -1;
        return true;
    }
    /* 主语前缀后直接写个数短语 (`文件夹里5个文件` / `里面3个视频`) 也成立 —— 口语常省 `有`。
       没有主语前缀的裸个数仍不接 (`5个文件,每个…` 的合并要可挂靠的包含, 见对外入口) */
    const bool noMarker = !hit;
    if (noMarker && !hadSubj) return false;
    /* 句尾是排序段 (`包含扩展名.e的文件夹按大小排序`) 时让位给尾段排序 ——
       不把 `按大小排序` 一起吞进包含值 (会在宿主侧编成一条假条件) */
    if (t.find(L"排序") != std::wstring::npos || t.find(L"升序") != std::wstring::npos ||
        t.find(L"降序") != std::wstring::npos) return false;
    /* 尾上的方位词 (`文件夹里` / `目录中` / `C盘下`) 只是交代"说的是里面"; 但
       `以下/之下/之中` 是**个数限定词**, 剥掉 `下/中` 会把 `视频以下` 变成 `视频以`
       (2026-10-21 审计)。判据看前一个字, 与 XJS_NL_CONTAIN_QUAL/RQUAL 的口径一致。 */
    while (!t.empty()) {
        const wchar_t c = t.back();
        if (c != L'的' && c != L'里' && c != L'中' && c != L'下') break;
        if (t.size() >= 2 && (t[t.size() - 2] == L'以' || t[t.size() - 2] == L'之') &&
            (c == L'下' || c == L'中')) break;
        t.pop_back(); t = XjsNlTrim(t);
    }
    if (t.empty()) return false;
    /* 剥完标记词剩下的**整段就是个数字** (`装着2` ← 外层切点在 `23` 中间下刀切出的前缀;
       `有5个` 同病): 数字不是子项名, TakeCount 认不出时静默落成 {2;cmp=0;n=1} =
       "有 1 个叫『2』的" 恒空假条件 (2026-10-24 语料实锤 P0) —— 拒收交回红字 */
    {
        bool allNum = true;
        for (wchar_t ch : t)
            if (!(ch >= L'0' && ch <= L'9') && !XjsNlIsCnNum(ch) && ch != L'个') { allNum = false; break; }
        if (allNum) return false;
    }
    /* `里面有视频的文件夹` 这一类连写: 末尾那个类型词说的是**外层对象**, 不是里面的东西 ——
       本档不许把它一起吞进内层 (吞了就变成"里面有文件夹")。让开, 交给后面的尾段扩展名层去分
       (它切出 `文件夹` 当外层, 前缀 `里面有视频的` 再回到本档 → 包含:视频 + 扩展名:文件夹)。
       判据看**类型词前面是不是 `的`**: 有 `的` 才是"…的文件夹"这种外层说法;
       没有 `的` 的 (`至少3个大文件` / `3个文件`) 是内层自己的说法, 不许让 (2026-10-20 实测:
       只看"结尾是类型词"会把 `大文件` 也判成外层, 拆出"包含:至少3个大") */
    {
        size_t ts = 0;
        int isDir = 0;
        if (XjsNlTypeTail(t, &ts, &isDir) && ts > 0 && t[ts - 1] == L'的') {
            const std::wstring head = t.substr(0, ts - 1);
            /* 主语前缀已经交代了"说的是目录里面"，尾上再挂的 `的文件` 指的就是**子项**，不是外层
               对象 (`文件夹里有大于100M的文件`)。早先一律按"类型词让位"切给尾段扩展名层，会补出
               一颗 `@扩展名:文件` (谓词带 `IsDir = 0`)，和包含脚本首句 `if not f.isdir()` 打架
               = **恒空** (2026-10-22 用户实锤 `文件夹里有视频的文件` 落成两颗垃圾扩展名)。
               包含档缺省就数文件，这个类型词从值上摘掉就走通了 */
            if (hadSubj && !isDir) {
                t = XjsNlTrim(head);
                if (t.empty()) return false;
            } else if (!XjsNlContainCountOnly(head)) {
                /* `视频的文件夹` = 外层对象, 让位; `5个以上的文件夹` = 纯数量 + 内层类型词, 不许让
                   (2026-10-20 用户实锤 `文件夹里面包含5个以上的文件夹` 整句读不懂) */
                return false;
            }
        }
    }
    /* `存了电影的盘`: 尾上的 `盘/磁盘` 是**外层容器** (驱动器根也是目录) —— 从**值**上摘掉,
       按"筛目录本身"落 (与 `2个视频` 裸计数同口径)。包含条件的语义在值文本里 (宿主拿值
       重编脚本), 只剥分段不剥值会留下 `电影的盘` 这条恒空子项名 (2026-10-25 语料) */
    for (const wchar_t* dw : { L"的磁盘", L"的硬盘", L"的U盘", L"的盘" }) {
        const size_t dn = wcslen(dw);
        if (t.size() > dn && t.compare(t.size() - dn, dn, dw) == 0) {
            t = XjsNlTrim(t.substr(0, t.size() - dn));
            break;
        }
    }
    if (t.empty()) return false;
    /* 值不许以连接词开头: 主语前缀剥剩下的 `或/和/与` 是**上一段**的连接词
       (`文件夹或没有图片` 曾把 `或没有图片` 整段收成包含值, 再被编成一条"里面或没有图片"的
       假条件; `没有视频的文件夹或没有图片的文件夹` 三颗错条件之一就是它, 2026-10-20 审计) */
    if (XjsAiStartsJoin(t)) return false;
    /* 值不许以 `的` 开头: 那是**标记词砍头后剩下的助词** (`安装的游戏` 剥 `安装` 剩 `的游戏` →
       编成"里面有 1 个叫『的游戏』的子项" = 恒空)。与上一条同一族, 只是切点在助词上
       (2026-10-29 真实语料实锤) */
    if (!t.empty() && t[0] == L'的') return false;
    /* 按"并且"切段 + 每段收个数 (`3个视频和4个文档`): 切法与收数与宿主共用 XjsNlContainParts,
       每段的**主体**还得自己拆得动, 否则这一档不成立 */
    std::vector<XjsNlContainPart> parts;
    if (!XjsNlContainParts(t, &parts) || parts.empty()) return false;
    if (noMarker) {
        /* 省了 `有` 的写法必须自带显式个数/否定, 否则 `文件夹里视频` 会被当成"里面有视频"
           (那是少了标记词的半句话, 不替用户猜) */
        bool anyCount = false;
        for (const auto& p : parts) if (p.cmp != 0) anyCount = true;
        if (!anyCount) return false;
    }
    for (const auto& part : parts) {
        /* 主体尾上挂着 `的+格式词/文件词` (`含有电话号码的文档` 的主体 `电话号码的文档`) 或以
           `字样/字眼` 收尾 (`有"作废"字样`) = 用户在描述**文档的内容**, 不是在数"一个叫这个名字
           的子项" —— 字面量兜底会编出恒空的子项名正则, 拒掉交回红字 (2026-10-23 真实语料:
           两句都出了 CONTAIN 假主体) */
        {
            static const wchar_t* const FAKE_TAIL[] = {
                L"的文件", L"的文档", L"的视频", L"的图片", L"的音乐", L"的音频", L"的压缩包",
                L"的程序", L"的文件夹", L"的目录", L"的表格", L"的安装包", L"的邮件",
                /* 尾上是**名称标签** (`包含『绝密』的文件名`): 用户在说"名字那一段", 不是在数
                   子项 —— 让给名称档 (2026-10-24 实测曾被收成 CONTAIN 假主体换意思) */
                L"的文件名", L"的名称", L"的名字", L"的文件夹名", L"的目录名", NULL };
            bool fake = false;
            for (const wchar_t* const* q = FAKE_TAIL; *q; q++) {
                const size_t n = wcslen(*q);
                if (part.subject.size() > n &&
                    part.subject.compare(part.subject.size() - n, n, *q) == 0) { fake = true; break; }
            }
            if (!fake) {
                static const wchar_t* const WORDING[] = { L"字样", L"字眼", NULL };
                for (const wchar_t* const* q = WORDING; *q; q++) {
                    const size_t n = wcslen(*q);
                    if (part.subject.size() > n &&
                        part.subject.compare(part.subject.size() - n, n, *q) == 0) { fake = true; break; }
                }
            }
            if (!fake) {
                /* 通用形状: 主体尾上挂着 `的 + 扩展名/格式词` (`里面有网址的txt` /
                   `里面有错误代码500的日志` —— 上面的中文表只列了那十几个词, 英文扩展名与
                   `日志` 这类分组词漏网, 出 CONTAIN 假主体恒空)。剥掉尾巴那截是扩展名档
                   认得出的词 = 用户在描述那个文件本身, 不是在数子项 → 拒收交回红字 */
                const size_t de = part.subject.find(L'的');
                if (de != std::wstring::npos && de + 1 < part.subject.size()) {
                    int dirTmp = -1;
                    const std::wstring tailw = XjsNlTrim(part.subject.substr(de + 1));
                    if (!tailw.empty() && !XjsNlTypeExpr(tailw, &dirTmp) && !XjsNlExtSql("Ext", tailw).empty())
                        fake = true;
                }
            }
            if (fake) {
                if (blocked && hadSubj) *blocked = true;
                return false;
            }
        }
        std::vector<XjsNlAiCond> inner;
        /* 内层主体走**包含档共用的那个入口**: 各档都沾不上时它会把这一截当子项名字包含
           (`里面有报告`) —— 宿主编脚本时调的是同一个函数, 两边不会漂 */
        if (!XjsNlContainInnerConds(part.subject, &inner, cx.depth + 1, cx.types) || inner.empty()) {
            /* 有方位前缀 + 标记词 = 这句真在说"里面有什么", 但内层主体拆不动
               (`里面有英文文件名的` 的 `英文文件名的`): 交回上层红字 */
            if (blocked && hadSubj) *blocked = true;
            return false;
        }
        /* 内层主体必须是**包含档能计数**的东西 (格式/大小/类型/名字正则): `包含中文或英文` 的
           `中文`/`英文` 现在能落成子项名字正则 (引擎 db.match), 正文/时间/路径仍不进包含档
           (文档第 7 节已写明) */
        for (const auto& c : inner)
            if (!XjsAiContainCondOk(c)) {
                /* `里面有报告` (字面量名) / `里面有正文含TODO的文件`: 包含档编不出来 ——
                   **必须红字**, 不许落到后面的特征层被静默读成"这一行自己的名字…" (那是错档:
                   比的对象从子项变成了当前行) */
                if (blocked && hadSubj) *blocked = true;
                return false;
            }
    }
    out->dim = XQD_CONTAIN;
    XjsAiStripCountTailSpec(t);                       /* `包含合同两个字` 的计量说明剥掉留词本体 */
    out->value = t;
    out->pin = -1;
    return true;
}

/* 外层目录 + 个数/否定 (`5个视频以上的文件夹` / `没有视频和文档的文件夹`):
   把标记词全省了, 只剩 `内容 + 的 + 目录词`。进来先剥句首限定 (`只要…`), 生成的条件里
   不带那两个字。**只认带显式个数、或否定式** (cmp != 0): `视频的文件夹` / `大于100M的文件夹`
   仍走原来的"前缀条件 + 扩展名"两档路, 不许被本档改读成"里面有…的文件夹" (那会换掉意思)。
   生成形状与 `里面有视频的文件夹` 一致 = 包含在前、外层目录词在后。 */
/* 一段 suffix 是不是**带显式个数/否定的包含短语** (顺带验证每段主体拆得动) */
bool XjsAiContainPhraseOk(const std::wstring& suffix, std::wstring* value, const XjsAiCtx& cx,
                                 bool requireCount) {
    /* 切点落在 "X的|Y" 中间时, 剩余段以 `的` 开头 = 前一截的修饰语被切断, 不是包含短语:
       `没有视频的文件夹或没有图片的文件夹` 曾把 `的文件夹或没有图片` 整段收成包含值,
       再生成 扩展名:没有视频 + 包含:的文件夹或没有图片 + 扩展名:文件夹 三颗错条件
       (2026-10-20 审计) */
    if (!suffix.empty() && suffix[0] == L'的') return false;
    std::vector<XjsNlContainPart> parts;
    if (!XjsNlContainParts(suffix, &parts) || parts.empty()) return false;
    bool hasCount = false;
    for (const auto& part : parts) {
        /* 主体尾上挂着 `的` = 这一刀把前缀修饰语切进了包含短语
           (`大于100M的|没有视频`: 主体 `大于100M的` 不是被数的东西) —— 让位给前缀切分路 */
        {
            const std::wstring ps = XjsNlTrim(part.subject);
            if (!ps.empty() && ps.back() == L'的') return false;
        }
        /* 空词段 (`空` / `啥也没有`) 不是被数的主体 (同上一条: 尺寸档读成 0 字节) */
        if (XjsAiIsEmptySide(part.subject)) return false;
        /* 排他说法 (`只有文件和目录`) 不是计数主体: 内含档数的是"有几样", 表达不了"只有"。
           整段 only 由 XjsAiOnlyValue 接 (`只有文件的文件夹`), 这里混进来只会得到一条
           把 `只有` 当主体一部分的假条件 (2026-10-20 审计) */
        {
            const std::wstring ps = XjsNlTrim(part.subject);
            if (!ps.empty() && (ps[0] == L'只' || ps[0] == L'仅' || ps[0] == L'光' ||
                                ps[0] == L'清')) return false;
        }
        std::vector<XjsNlAiCond> inner;
        if (!XjsAiParseClause(part.subject, &inner, cx.Next()) || inner.empty()) return false;
        /* 每段主体必须是**包含档能计数**的东西 (`视频` / `大文件` / `文件`);
           时间/名称/路径前缀 (`昨天修改的没有视频`) 不是被数的主体 —— 让它们回到
           "前缀条件 + 的 + 包含" 的切分路，不许整段吞成一颗包含。 */
        for (const auto& c : inner) if (!XjsAiContainCondOk(c)) return false;
        if (part.cmp != 0) hasCount = true;          /* cmp 非 0 = 这一段真写了个数/否定 */
        else {
            /* 主体是"条件 + 的 + 文件/格式词" (`大小超过1G的文件` / `大于1G的文件`) =
               子项条件的**完整描述**, 不是 `文件夹里的视频` 那种半句话 —— 有数。
               不豁免的话 `包含大小超过1G的文件的文件夹` 会被尺寸档撕成
               CONTAIN{大} + SIZE{小超过1G…} 两条谁也对不上的垃圾 (2026-10-25 实锤) */
            static const wchar_t* const FILETAIL[] = {
                L"的文件", L"的文档", L"的视频", L"的图片", L"的音乐", L"的音频",
                L"的压缩包", L"的程序", L"的表格", L"的日志", L"的电子书", NULL };
            const std::wstring ps = XjsNlTrim(part.subject);
            for (const wchar_t* const* q = FILETAIL; *q; q++) {
                const size_t n = wcslen(*q);
                if (ps.size() > n && _wcsicmp(ps.c_str() + ps.size() - n, *q) == 0) { hasCount = true; break; }
            }
        }
    }
    /* 包含档要"这一段真写了个数/否定"才算这句话是包含 (`文件夹里的视频` 是半句话);
       统计档反过来 —— 个数是包含的活, 它只看形状 (2026-10-22 用户口径分工) */
    if (requireCount && !hasCount) return false;
    /* 首个"或"分支的主体是**纯类型词** (`文件夹或没有图片`): 那是把外层对象当成了内层的
       计数项, 两个分支还是"有/没有"两张皮 —— 用户的 "X 或 Y 两张皮" 是跨条件 OR,
       搜索表达不了 (2026-10-20 审计)。合法的 `有视频或者图片` 首个分支是格式词, 不在此列 */
    bool hasAlt = false;
    for (const auto& part : parts) if (part.alt != 0) hasAlt = true;
    if (hasAlt) {
        int d0 = -1;
        if (XjsNlTypeExpr(XjsNlTrim(parts[0].subject), &d0)) return false;
    }
    {
        std::wstring v = suffix;
        XjsAiStripCountTailSpec(v);                       /* `包含合同两个字` 的计量说明剥掉留词本体 */
        if (v.empty()) return false;
        *value = v;
    }
    return true;
}
bool XjsAiTryContainOuter(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    size_t ts = 0;
    int isDir = 0;
    if (!XjsNlTypeTail(s, &ts, &isDir) || ts == 0 || isDir != 1) return false;
    if (s[ts - 1] != L'的') return false;
    std::wstring rawHead = XjsNlTrim(s.substr(0, ts - 1));
    /* `仅一份文件` 的 `仅` 是**正好**的语义, 不能被范围词剥掉 (剥了就静默放宽成"至少1份") */
    bool keepJin = false;
    if (rawHead.size() > 1 && rawHead[0] == L'仅' &&
        (iswdigit(rawHead[1]) || XjsNlIsCnNum(rawHead[1]))) keepJin = true;
    std::wstring head = keepJin ? rawHead : XjsNlTrim(XjsNlScopeStrip(rawHead));
    XjsAiNormFolderHead(&head);                       /* `每个没有视频的文件夹` / `所有空…` /
                                                         `找一些没有视频的文件夹` (量词/祈使) */
    if (head.empty()) return false;
    const std::wstring extValue = XjsNlTrim(s.substr(ts));   /* 文件夹 / 目录 (IsDir=1) */
    auto emit = [&](const std::wstring& value) -> bool {
        /* 包含值不许以连接词开头 (`…的文件夹或没有图片` 的 `或没有图片` 是上一段的连接词) */
        if (value.empty() || XjsAiStartsJoin(value)) return false;
        XjsNlAiCond c;
        c.dim = XQD_CONTAIN;
        c.value = value;
        c.pin = -1;
        XjsAiPush(out, c);
        XjsNlAiCond e;
        e.dim = XQD_EXT;
        e.value = extValue;
        e.pin = -1;
        XjsAiPush(out, e);
        return true;
    };
    std::wstring value;
    if (XjsAiContainPhraseOk(head, &value, cx)) { return emit(value); }
    /* 纯数量说法 + 目录类型词 (`5个以上的文件夹`): 数的是**子目录**, 类型词属于内层 ——
       与 `包含5个以上的文件夹` 同一口径 (走不到上面那支是因为主体就是那个类型词本身) */
    if (XjsNlContainCountOnly(head)) {
        return emit(head + L"的" + extValue);   /* 规范形与 `包含5个以上的文件夹` 一致 (带 `的`) */
    }
    /* 纯数量的**区间** + 目录类型词 (`2个以上5个以下的文件夹` = 子目录数在 2..5 之间):
       与上面 `5个以上的文件夹` 同一口径, 只是两个边界都算内层 —— 补上类型词再问一句
       "这是不是区间", 于是 `2个以上5个以下` 里省掉的主体 (`子目录`) 由类型词补位 */
    if (XjsNlContainIsRange(head + L"的" + extValue)) {
        return emit(head + L"的" + extValue);
    }
    /* 前缀条件 + 的/标记词 + 包含短语 (`昨天修改的没有视频的文件夹` /
       `今天下午没有文档的文件夹` / `C盘里的5个视频以上的文件夹`):
       在每个可能的切点把 head 分成"前缀条件 + 包含/只有/两样都有",
       前缀先剥尾 `的` 再解析 (剥不掉就按原样再试一次)。 */
    for (size_t i = 1; i < head.size(); i++) {
        /* 切点不落在**数字中缝** (`装着23个视频` 在 `2|3` 下刀 → 前缀 `装着2` 出
           {2;cmp=0;n=1} 假条件, 后缀 `3个视频` 又合法 = 三颗假条件; 2026-10-24 语料实锤
           P0)。两侧都是数字类 (ASCII/中文数字) 的缝是同一个数, 不是两个条件的边界 */
        if ((iswdigit(head[i - 1]) || XjsNlIsCnNum(head[i - 1])) &&
            (iswdigit(head[i]) || XjsNlIsCnNum(head[i])))
            continue;
        const std::wstring suffix = XjsNlTrim(head.substr(i));
        std::wstring prefix = XjsNlTrim(head.substr(0, i));
        if (prefix.empty() || suffix.empty()) continue;
        std::wstring sv;
        bool okSuffix = XjsAiContainPhraseOk(suffix, &sv, cx);
        if (!okSuffix && XjsAiOnlyValue(suffix, &sv)) okSuffix = true;
        if (!okSuffix && XjsAiBothValue(suffix, &sv, cx.Next(), true)) okSuffix = true;
        /* 标记式包含 (`包含扩展名.e` / `有文档`, 没有个数): 交给包含档自己的标记词解析 */
        if (!okSuffix) {
            XjsNlAiCond mc;
            if (XjsAiTryContain(suffix, &mc, cx.Next())) { sv = mc.value; okSuffix = true; }
        }
        if (!okSuffix) continue;
        std::wstring preStr = prefix;
        if (!preStr.empty() && preStr.back() == L'的') {
            preStr.pop_back();
            preStr = XjsNlTrim(preStr);
        }
        std::vector<XjsNlAiCond> pre;
        if (preStr.empty() || !XjsAiParseClause(preStr, &pre, cx.Next()) || pre.empty()) {
            pre.clear();
            if (!XjsAiParseClause(prefix, &pre, cx.Next()) || pre.empty()) continue;
        }
        /* 前缀条件作用在**外层目录**上: 时间/名称/路径/大小/属性都成立;
           正文/包含/排序对目录没有意义 (目录没有正文, 包含/排序是别的层级), 不接 */
        XjsAiNegExtToContain(&pre);
        bool badPre = false;
        for (const auto& p : pre)
            if (p.dim == XQD_CONTENT || p.dim == XQD_SORT) { badPre = true; break; }
        if (badPre) continue;
        for (const auto& p : pre) XjsAiPush(out, p);
        return emit(sv);
    }
    return false;
}

/* `在ocam文件夹里` / `微信文件夹下的` / `放在那个目录里`: 说的是**路径里含这一段**。
   落成一颗 `@文件名[通配,路径]:ocam` (2026-11-01 用户给的形状 —— 路径本质上和文件名一样,
   "比哪一段"由 匹配目标 说, 不必为它新开一档, 也不编成 SQL 打在 ParentPath 上)。
   三道形状闸, 免得抢走别的档:
   ① 尾上必须站着方位词 (里/内/中/下/里面/里头/之中) —— `文件夹里有视频` 尾上没有, 归 ⑦ 包含档;
   ② 方位词之后只许再挂 `的` + 一段能独立解析的条件 (`ocam文件夹里的视频` = 路径 + 格式两颗),
      出现 有/包含 那族标记词一律不接 (`微信文件夹里有视频` 仍走包含档);
   ③ 对象词取**最后一次**出现的位置, 所以 `微信文件夹` 的名字段是 `微信` 而不是空。 */
bool XjsAiTryFolderIn(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    std::wstring s = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(raw)));
    static const wchar_t* const PREP[] = { L"位于", L"保存在", L"存放在", L"放在", L"存在", L"在", NULL };
    for (const wchar_t* const* p = PREP; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) { s = XjsNlTrim(s.substr(n)); break; }
    }
    static const wchar_t* const OBJ[] = { L"文件夹", L"目录", NULL };
    static const wchar_t* const LOC[] = { L"里面", L"里头", L"之中", L"里", L"内", L"中", L"下", NULL };
    for (const wchar_t* const* o = OBJ; *o; o++) {
        const size_t on = wcslen(*o);
        size_t at = std::wstring::npos;
        for (size_t i = 0; i + on <= s.size(); i++) if (_wcsnicmp(s.c_str() + i, *o, on) == 0) at = i;
        if (at == std::wstring::npos || at == 0) continue;
        std::wstring tail = XjsNlTrim(s.substr(at + on));
        size_t ln = 0;
        for (const wchar_t* const* p = LOC; *p; p++) {
            const size_t n = wcslen(*p);
            if (tail.size() >= n && _wcsnicmp(tail.c_str(), *p, n) == 0) { ln = n; break; }
        }
        if (ln == 0) continue;
        std::wstring rest = XjsNlTrim(XjsNlStripTailPleasure(tail.substr(ln)));
        if (!rest.empty() && rest.front() == L'的') {
            rest = XjsNlTrimWs(rest.substr(1));
            while (!rest.empty() && rest.back() == L'的') rest = XjsNlTrimWs(rest.substr(0, rest.size() - 1));
        } else if (!rest.empty()) continue;            /* 闸②: 方位词后面只许挂 `的…` */
        const std::wstring name0 = XjsNlTrim(s.substr(0, at));
        if (name0.empty() || name0.size() > 120) continue;
        /* 容器头自己就是盘符短语 (`D盘根目录下` 的 D盘根): 归路径档 (`D盘根目录` 整串是
           路径值), 本档收了就是"路径含 D盘根"的怪条件 (2026-11-11 探针) */
        {
            std::vector<std::wstring> dr;
            if (XjsNlDiskRoots(name0, &dr)) continue;
        }
        /* 对象词裹着疑问词 (`同一个文件在几个目录里` 的 几个): 在问问题不是在说文件夹名,
           收成"路径含这几个字"是恒空假条件 → 本档不接, 让位给后面的分组桥/红字 (2026-11-03 审计) */
        if (XjsAiQuestionResidue(name0)) continue;
        /* 用户拿 `.` `。` 当小句分隔写 (`昨天下载的视频.在ocam文件夹里`)：本档排在主链里,
           看到的是**整段**, 直接把 `昨天下载的视频.在ocam` 当名字就错了。切最后一刀,
           前截交回链路自己解析, 解不通就整条不认 (宁可红字也不静默丢前半截条件) */
        static const wchar_t SEPS[] = L".。,，、;；";
        std::wstring name = name0;
        std::vector<XjsNlAiCond> mine;
        /* 时间前缀 + 在 + 容器 (`前阵子在缓存目录里的录音`): 容器词取"最后一次出现",
           name0 会把 `前阵子在` 一起裹进容器名 → "路径含『前阵子在缓存』" 恒空。
           从右往左找中段的 在/位于/保存在, 之前那截能解析出**纯时间**条件才拆
           (纯时间闸与词典前缀处置同一条口径; `视频在线观看文件夹` 的 在 在词中、
           左截是格式词不是时间 → 不拆, 防啃真名字, 2026-11-03 审计) */
        {
            static const wchar_t* const INPREP[] = { L"保存在", L"存放在", L"位于", L"放在", L"在", NULL };
            for (size_t i = name0.size(); i-- > 1; ) {
                bool hitP = false;
                for (const wchar_t* const* q = INPREP; *q; q++) {
                    const size_t m = wcslen(*q);
                    if (i < m || i == m) continue;               /* 介词前必须还有内容 = 那是前缀条件 */
                    if (name0.compare(i - m, m, *q) != 0) continue;
                    const std::wstring left = XjsNlTrim(name0.substr(0, i - m));
                    const std::wstring right = XjsNlTrim(name0.substr(i));
                    if (left.empty() || right.empty()) continue;
                    std::vector<XjsNlAiCond> lc;
                    if (!XjsAiParseClause(left, &lc, cx.Next()) || lc.empty()) continue;
                    bool allTime = true;
                    for (const auto& e : lc)
                        if (e.dim != XQD_CTIME && e.dim != XQD_MTIME && e.dim != XQD_ATIME) { allTime = false; break; }
                    if (!allTime) continue;
                    name = right;
                    mine = std::move(lc);
                    hitP = true;
                    break;
                }
                if (hitP) break;
            }
        }
        const size_t sp = mine.empty() ? name0.find_last_of(SEPS) : std::wstring::npos;
        if (sp != std::wstring::npos) {
            const std::wstring front = XjsNlTrim(name0.substr(0, sp));
            name = XjsNlTrim(name0.substr(sp + 1));
            static const wchar_t* const PREP2[] = { L"位于", L"放在", L"在", NULL };
            for (const wchar_t* const* p = PREP2; *p; p++) {
                const size_t n2 = wcslen(*p);
                if (name.size() > n2 && _wcsnicmp(name.c_str(), *p, n2) == 0) { name = XjsNlTrim(name.substr(n2)); break; }
            }
            if (front.empty() || name.empty()) continue;
            if (!XjsAiParseClause(front, &mine, cx.Next())) continue;
        }
        XjsNlAiCond c;
        c.dim = XQD_NAME; c.value = name; c.pin = XMODE_WILDCARD; c.target = XJT_PATH;
        mine.push_back(c);
        if (!rest.empty()) {
            std::vector<XjsNlAiCond> more;
            if (!XjsAiParseClause(rest, &more, cx.Next())) continue;
            for (auto& e : more) mine.push_back(e);
        }
        for (auto& e : mine) XjsAiPush(out, e);
        return true;
    }
    return false;
}


