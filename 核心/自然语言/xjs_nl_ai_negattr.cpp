#include "xjs_nl_crt.h"
/* xjs_nl_ai_negattr.cpp — @一句话拆句器的条件取反·属性·否定字面量认领（自 xjs_nl_ai.cpp 拆分，契约见 xjs_nl.h） */
#include "xjs_nl_ai_int.h"

/* ==================== 条件取反 (链路最前) ==================== */
/* `去掉评分低于20的` / `隐藏评分低于20的` / `不要大于100M` —— 用户 2026-10-21 定的口径:
   **逐档翻成反形、生成普通胶囊** (不出 `@SQL:NOT(...)`)。五条纪律:
   ① **排在整条链路最前** (`XjsAiParseClause` 开头那道闸): 否定管的是整条子句, 其余档都会"截短前缀
      再递归", 让它们先跑就会把否定式剥在半路边上 (`去掉大小` 曾拆成 `大小<100MB` + `小`);
   ② 只认**一颗**内层条件: `NOT (A AND B)` = `¬A ∨ ¬B`, 链里只有 AND, 两颗表达不了;
   ③ 评分/大小**先让本档解析器给出执行词**, 只有一条比较才敢翻 —— 模糊档 (`约500兆`)、区间、
      或集、带类型限定 (`大于100M的文件`) 的 SQL 都是两条原子 AND, 反形是"或" → 红字;
   ④ 内层解析若把尾上的类型词丢了 (只认成一颗尺寸), 翻完那颗类型条件就没人管 → 红字
      (`不要大于100M的文件` 会做成"只要文件夹且不大", 与用户说的相反);
   ⑤ 时间档有意不收: 反形是 `早于lo 或 晚于hi` 两截, 一颗时间胶囊装不下 (它的并集只并**日期段**、
      不带算子); 包含/排序/类型词也没有"反形"一说 → 一并红字, 不猜。 */
/* 从一条比较式 SQL 造出反形文本 (`Score < 20` + 标签`评分` → `评分>=20`) */
static bool XjsAiFlipCompareSql(const std::string& sql, const wchar_t* label, std::wstring* out) {
    static const std::string HEAD = XJS_SQL_ALLTABLE " WHERE ";
    if (sql.compare(0, HEAD.size(), HEAD) != 0) return false;
    const std::string b = sql.substr(HEAD.size());
    if (b.find(" AND ") != std::string::npos || b.find(" OR ") != std::string::npos) return false;
    size_t i = b.find_first_of("<>=!~");
    if (i == std::string::npos || i == 0) return false;
    size_t j = i;
    while (j < b.size() && (b[j] == L'<' || b[j] == L'>' || b[j] == L'=' || b[j] == L'!' || b[j] == L'~')) j++;
    const std::string op = b.substr(i, j - i);
    std::string val = b.substr(j);
    while (!val.empty() && val.front() == ' ') val.erase(val.begin());
    while (!val.empty() && val.back() == ' ') val.pop_back();
    if (val.size() >= 2 && val.front() == '\'' && val.back() == '\'') val = val.substr(1, val.size() - 2);
    std::wstring wval;
    for (char ch : val) {
        if ((unsigned char)ch < 0x20 || (unsigned char)ch > 0x7e) return false;   /* 反形文本只走 ASCII */
        wval += (wchar_t)ch;
    }
    std::wstring flop;
    if (op == "<") flop = L">=";
    else if (op == "<=") flop = L">";
    else if (op == ">") flop = L"<=";
    else if (op == ">=") flop = L"<";
    else if (op == "=") flop = L"不等于";                    /* `!=` 的符号形本档不收, 用中文反义 */
    else if (op == "!=" || op == "<>") flop = L"=";
    else return false;
    if (wval.empty()) return false;
    *out = std::wstring(label) + flop + wval;
    return true;
}
static const wchar_t* const XJS_AI_NEG_HEADS[] = {              /* **长词在前** (与 XjsTcList 同一条老规矩) */
    L"过滤掉", L"筛掉", L"排除掉", L"剔除掉", L"屏蔽掉", L"去除掉", L"去掉", L"去除", L"剔除",
    L"滤掉", L"排除", L"隐藏", L"不显示", L"别显示", L"屏蔽", L"不要",
    /* `拿掉隐藏属性的` 的 `拿掉` = 去掉 的口语 (2026-10-25 语料) */
    L"拿掉",
    /* `扣掉缓存目录的补丁备份` / `刨去临时的` / `把这些歌曲里离线的统统刨去`:
       扣掉/刨去(掉) = 去掉 的又一批口语同义 (2026-10-30 十万句语料 d08 整族红) */
    L"扣掉", L"刨去掉", L"刨去", L"刨掉",
    /* `别给我整补丁备份嘞`: 别给我 与 裸祈使 整 之间还夹一层, 整体进 NEG 复合形
       (裸 `整` 进 LEAD 会把盘符类别词 `整盘` 剥残, 2026-10-30 矩阵回归实锤) */
    L"别给我整",
    /* `别给我临时文件` = "别拿…给我"的排除语气, 与 `不要` 同义 (2026-10-24 语料);
       `不带附件的文档` 与 `不包含` 同族 —— 内层解析出 名称+尾类型词 两颗时只翻名称那颗。
       **不收 `不包含/不含`**: 加进来会把 `不包含视频的文件夹` (包含档否定, 既有绿) 抢进取反闸
       翻不出 → 整句红; 那族该走 HaveNameTail 的否定钩 (2026-10-25 实测打回) */
    L"别给我", L"不带", NULL
};
/* 这一串是不是以"排除/取反前缀"开头 → 回那个词并把 *at 写成它占几个字 (NULL = 不要长度)。
   表按**长词在前**取第一个命中；⑫ 尾段扩展名闸、取反闸、触发词典认领三处共用这一份判据 */
const wchar_t* XjsAiNegHeadAt(const std::wstring& s, size_t* at) {
    for (const wchar_t* const* p = XJS_AI_NEG_HEADS; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) {
            /* `隐藏` 在表里是**动词**用法 (`隐藏临时文件` = 不显示临时文件); 后面紧跟 `的`
               时是**属性形容词** (`隐藏的去掉系统属性的` = 隐藏 且 非系统) —— 当取反头吃掉
               会让剩下的否定段再翻一次 = 双非 (`非非系统`), 2026-10-24 语料实锤 */
            if (wcscmp(*p, L"隐藏") == 0 && s[n] == L'的') continue;
            if (at) *at = n;
            return *p;
        }
    }
    return NULL;
}
bool XjsAiStartsWithNegHead(const std::wstring& s) { return XjsAiNegHeadAt(s, NULL) != NULL; }
/* 句尾的排除动词 (尾置排除与触发词典认领共用这一份表, 别各抄一遍) */
static const wchar_t* const XJS_AI_TAIL_EXCLUDE[] = {
    /* **长词在前** (`XjsAiTailExcludeLen` 取表序第一个命中): `滤掉` 是 `过滤掉` 的后缀,
       排在它后面就永远轮不到 —— 2026-10-29 补 `过滤掉` 想让 `只读的过滤掉` 转绿, 实际被
       这一格里的 `滤掉` 截走 (剥 2 字剩 `只读的过`, 尾字剥离不吃 `过`) → 补丁形同没打
       (2026-11-05 审计)。与前置 XJS_AI_NEG_HEADS 同一条排序纪律 */
    /* `就不要了` 必须排在 `不要了` 前面: 后缀匹配按表序取首中, 短词在前会把长词截成死条目
       (2026-11-06 审计, 与下面 `过滤掉/滤掉` 同一条纪律的漏网之鱼) */
    L"不想要", L"就不要了", L"不要了", L"就不用了", L"就不必了", L"不要", L"排除掉", L"排除",
    L"去掉", L"过滤掉", L"筛掉", L"滤掉", L"拿掉",
    /* `带TODO的说明书拉倒` = "X 就算了/不要了" 的口语收尾 (2026-10-30 十万句语料 d08);
       只在头是成立条件时才走这里, 光杆名词接不上, 不抢字面量 */
    L"拉倒",
    /* `录屏工具除外` = "把它排除"的收尾写法, 与 排除/不要 同族 (2026-10-30 触发词典认领要判
       "这句是不是排除式", 漏它就成正面条件了) */
    L"除外",
    L"屏蔽掉", L"屏蔽", L"不显示", L"别显示", L"剔除掉", L"剔除", L"去除掉", L"去除", NULL };
/* 这句是不是以排除动词收尾 → 那个词的长度 (0 = 不是)。整词收尾, 且剥完必须还剩字 */
size_t XjsAiTailExcludeLen(const std::wstring& s) {
    for (const wchar_t* const* p = XJS_AI_TAIL_EXCLUDE; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > n && _wcsicmp(s.c_str() + s.size() - n, *p) == 0) return n;
    }
    return 0;
}
/* 尾置排除 (`少于1M的不要` / `只读的排除` / `大于1G的不要`): 排除动词挂在**句尾**,
   前面那截本来是一条成立的条件 —— 整句意思是"把它排除掉"。正面链路会把残词
   `不要`/`排除` 收成 NAME 字面量 (静默错档, 2026-10-24 语料实锤), 所以在取反闸之前
   改写成 `去掉…` 复用同一条取反路 (能翻则翻, 翻不出仍红字)。要求排除动词**整词收尾**,
   且去掉后剩下的那截真的是条件 —— 否则原样放行 (`文件名是不要` 照旧是字面量) */
/* 否定支里的系统文件夹别名：整句入口的 XjsAiNormalizePathAlias 只认句首，
   `除了我的文档的PDF` / `不在我的图片里的图片` 里的别名在否定词后面，走不进去；
   这里把 `我的文档[里/中/的]` 折成 `文档文件夹的`，让路径档整段吃下。 */
static std::wstring XjsAiNegPathAlias(const std::wstring& in) {
    static const struct { const wchar_t* alias; const wchar_t* canon; } MAP[] = {
        { L"我的文档", L"文档文件夹" }, { L"我的图片", L"图片文件夹" },
        { L"我的视频", L"视频文件夹" }, { L"我的音乐", L"音乐文件夹" },
        { L"我的下载", L"下载文件夹" }, { NULL, NULL }
    };
    std::wstring s = in;
    for (const auto* m = MAP; m->alias; m++) {
        const size_t n = wcslen(m->alias);
        if (s.size() <= n || s.compare(0, n, m->alias) != 0) continue;
        const wchar_t c = s[n];
        if (c == L'里' || c == L'中') s = std::wstring(m->canon) + s.substr(n + 1);
        else if (c == L'的') s = std::wstring(m->canon) + s.substr(n);
        else if (c == L'和' || c == L'与' || c == L'、' || c == L'及' || c == L'跟')
            s = std::wstring(m->canon) + s.substr(n);
        break;
    }
    /* `除了桌面的PDF外`: 取反支只认 `以外/之外`, 单个 `外` 是口语省略。
       整句尾部恰好一个 `外` 时剥掉；`以外/之外` 已在入口处理。 */
    if (!s.empty() && s.back() == L'外' && (s.size() < 2 || s[s.size() - 2] != L'以'))
        s = XjsNlTrim(s.substr(0, s.size() - 1));
    return s;
}

bool XjsAiTryTailExclude(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {    const size_t n = XjsAiTailExcludeLen(s);
    if (n == 0) return false;
    std::wstring head = XjsNlTrim(s.substr(0, s.size() - n));
    while (!head.empty() && (head.back() == L'的' || head.back() == L'就' ||
                             head.back() == L'都' || head.back() == L'也')) {
        head.pop_back();
        head = XjsNlTrim(head);
    }
    if (head.empty()) return false;
    std::vector<XjsNlAiCond> probe;
    if (!XjsAiParseClausePositiveRt(head, &probe, cx) || probe.empty()) return false;
    return XjsAiTryNegate(L"去掉" + head, out, cx);
}
bool XjsAiTryNegate(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx);
/* `除了A和B文件夹的PDF` / `除了D:\迅雷下载的PDF`: 这两族都该走路径否定，但
   `除了` 会被 XJS_AI_NEG_HEADS 先吃掉，剩下的并列路径/绝对路径被路径档读成
   NAME 目标或整段路径值。统一折成 `不在…` 再走 PATH_NEG 那条既有的纯路径支，
   只在否定支里生效，正面句不受影响。 */
static bool XjsAiNegPathish(const std::wstring& s) {
    if (s.find(L'的') != std::wstring::npos) {
        static const wchar_t* const MARK[] = {
            L"桌面", L"下载", L"文档", L"图片", L"视频", L"音乐", L"收藏夹",
            L"用户目录", L"系统目录", L"临时目录", L"OneDrive", NULL
        };
        for (const wchar_t* const* p = MARK; *p; p++)
            if (s.find(*p) != std::wstring::npos) return true;
    }
    if (s.find(L"文件夹") != std::wstring::npos && s != L"文件夹") return true;
    if (s.find(L':') != std::wstring::npos || s.find(L'\\') != std::wstring::npos ||
        s.find(L'/') != std::wstring::npos) return true;
    return s.find(L"盘") != std::wstring::npos;
}
/* `除了D:\迅雷下载和C:\Users\Public\Desktop的PDF`：两个绝对路径之间的 `和/、`
   不是路径名的一部分，折成 `|` 让路径档按并集切；只认连接词后面紧跟盘符/UNC，
   目录名里本来带 `和` 的不动。 */
static std::wstring XjsAiNegSplitAbsConj(const std::wstring& in) {
    std::wstring s = in;
    for (size_t i = 0; i < s.size(); i++) {
        const wchar_t c = s[i];
        if (c != L'和' && c != L'与' && c != L'、' && c != L'及' && c != L'跟' && c != L'或') continue;
        size_t j = i + 1;
        while (j < s.size() && (s[j] == L' ' || s[j] == L'\t')) j++;
        const bool drive = j + 2 < s.size() &&
            ((s[j] >= L'A' && s[j] <= L'Z') || (s[j] >= L'a' && s[j] <= L'z')) &&
            s[j + 1] == L':' && (s[j + 2] == L'\\' || s[j + 2] == L'/');
        /* `C盘和D盘` / `C盘、D盘` / `C盘或D盘`: 盘符别名不带冒号，按"单字母 + 盘"单独认一形，
           否则并集会被路径档收成一个不存在的 `C盘和D盘`。`C、D盘` 的 `盘` 只挂在最后一项上，
           前一项要补回 `盘` 才能成为 `C盘|D盘`；`C盘、D盘` 的前一项已经带 `盘`，直接折。 */
        const bool driveWord = j + 1 < s.size() &&
            ((s[j] >= L'A' && s[j] <= L'Z') || (s[j] >= L'a' && s[j] <= L'z')) &&
            s[j + 1] == L'盘';
        const bool unc = j + 1 < s.size() && s[j] == L'\\' && s[j + 1] == L'\\';
        /* POSIX 绝对路径以 `/` 开头：`除了/tmp/a和/tmp/b的PDF` 的并列词后面
           紧跟 `/` 时按路径并集折，`/tmp/foo和bar` 这种目录名里的 `和` 后面
           不是分隔符，保持字面量。 */
        const bool posixAbs = j < s.size() && s[j] == L'/';
        if (!(drive || driveWord || unc || posixAbs)) continue;
        if (driveWord && i > 0 && s[i - 1] != L'盘') {
            s.replace(i, 1, L"盘|");
        } else {
            s.replace(i, 1, L"|");
        }
    }
    return s;
}
static std::wstring XjsAiNegPathShape(const std::wstring& in) {    std::wstring s = in;
    /* `里的所有PDF` / `中的全部图片`: 全量词在路径内部，先摘掉再判类型尾，
       否则路径档把 `所有PDF` 整段收进目标。 */
    static const struct { const wchar_t* from; const wchar_t* to; } TAIL[] = {
        { L"里的所有", L"里的" }, { L"里的全部", L"里的" },
        { L"中的所有", L"中的" }, { L"中的全部", L"中的" },
        { L"内的所有", L"内的" }, { L"内的全部", L"内的" }, { NULL, NULL }
    };
    for (const auto* t = TAIL; t->from; t++) {
        size_t at;
        while ((at = s.find(t->from)) != std::wstring::npos) s.replace(at, wcslen(t->from), t->to);
    }
    const bool conj = s.find(L"和") != std::wstring::npos || s.find(L"与") != std::wstring::npos ||
                      s.find(L"、") != std::wstring::npos;
    const bool folder = s.find(L"文件夹") != std::wstring::npos;
    const bool absolute = s.find(L':') != std::wstring::npos || s.find(L'\\') != std::wstring::npos ||
                         s.find(L'/') != std::wstring::npos;
    if (!conj && !folder && !absolute) return s;
    /* 用**最后一个 `的`** 切路径与尾类型：`XjsNlTypeTail` 在 `文件夹的图片` 上会先命中
       `文件夹` 这个词（ts 落在路径中段），拿不到真正的尾。尾必须是合法类型/扩展名，
       否则 `D:\我的报告`、`桌面和我的报告` 这种名字里的 `的` 不动。 */
    const size_t de = s.rfind(L'的');
    if (de == std::wstring::npos || de + 1 >= s.size()) return s;
    const std::wstring suf = s.substr(de + 1);
    std::wstring typeVal = suf;
    if (typeVal.size() > 2 && typeVal.compare(typeVal.size() - 2, 2, L"文件") == 0)
        typeVal = XjsNlTrim(typeVal.substr(0, typeVal.size() - 2));
    int td = 0;
    if (XjsNlExtSql("Ext", typeVal).empty() && !XjsNlTypeExpr(typeVal, &td)) return s;
    std::wstring head = s.substr(0, de);
    if (head.empty()) return s;
    /* `桌面文件夹` / `D:\迅雷下载文件夹`：文件夹标记是说明词，不是目录名的一部分。
       带并列时不动（`我的文档和图片文件夹` 的尾标记属于最后一个并列项，路径档要整段读）；
       不带并列时把尾标记收掉，避免路径档把 `文件夹` 当成名称字面量后只留下半截路径。 */
    const bool headConj = head.find(L'和') != std::wstring::npos ||
                          head.find(L'与') != std::wstring::npos ||
                          head.find(L'、') != std::wstring::npos ||
                          head.find(L'及') != std::wstring::npos ||
                          head.find(L'跟') != std::wstring::npos;
    if (!headConj) {
        static const struct { const wchar_t* from; const wchar_t* to; } LOC[] = {
            { L"文件夹里", L"里" }, { L"文件夹中", L"中" }, { L"文件夹内", L"内" },
            { L"目录里", L"里" }, { L"目录中", L"中" }, { L"目录内", L"内" }, { NULL, NULL }
        };
        for (const auto* p = LOC; p->from; p++) {
            const size_t n = wcslen(p->from);
            if (head.size() > n && head.compare(head.size() - n, n, p->from) == 0) {
                head.replace(head.size() - n, n, p->to);
                break;
            }
        }
        for (const wchar_t* suf2 : { L"文件夹", L"目录" }) {
            const size_t n = wcslen(suf2);
            if (head.size() > n && head.compare(head.size() - n, n, suf2) == 0) {
                /* `图片文件夹` / `音乐文件夹` / `视频文件夹` / `文档文件夹` 本身就是
                   系统文件夹名：`文件夹` 是名字的一部分，剥掉只剩格式词，路径档会把它
                   当类型/名称条件（b155–b157 回归实锤）。这四类不收尾，其余照旧收。 */
                const std::wstring stem = head.substr(0, head.size() - n);
                static const wchar_t* const KEEP[] = { L"图片", L"视频", L"音乐", L"文档", NULL };
                bool keep = false;
                for (const wchar_t* const* k = KEEP; *k; k++)
                    if (stem == *k) { keep = true; break; }
                if (!keep) head.erase(head.size() - n);
                break;
            }
        }
        if (head.empty()) return s;
    }
    /* `我的下载和图片` / `我的视频和音乐`：`我的…` 已把整段钉成文件夹清单，
       尾上裸格式词（图片/视频/音乐/文档）补 `文件夹` 才能进系统文件夹并集；
       `图片和视频` 这种没有 `我的`/文件夹标记的纯格式并列不动。 */
    bool folderList = head.find(L"我的") != std::wstring::npos ||
                      head.find(L"文件夹") != std::wstring::npos ||
                      head.find(L"夹") != std::wstring::npos;
    /* `桌面、下载、文档和图片`：没有 `我的/文件夹` 标记时，不能因为 `图片` 是格式词
       就把整段读成“排除桌面/下载/文档 + 扩展名图片”。只要清单里有一个明确的系统文件夹
       锚点（桌面/下载），且每一项都是系统文件夹名或格式词，就按文件夹清单折。 */
    if (!folderList && headConj) {
        std::wstring probe = head;
        if (!probe.empty() && (probe.back() == L'里' || probe.back() == L'中' || probe.back() == L'内'))
            probe.pop_back();
        int ntok = 0;
        bool anchor = false, allKnown = true;
        size_t seg2 = 0;
        for (size_t i = 0; i <= probe.size(); i++) {
            const bool cut = i == probe.size() || probe[i] == L'和' || probe[i] == L'与' ||
                             probe[i] == L'、' || probe[i] == L'及' || probe[i] == L'跟' ||
                             probe[i] == L'或';
            if (!cut) continue;
            const std::wstring tok = XjsNlTrim(probe.substr(seg2, i - seg2));
            seg2 = i + 1;
            if (tok.empty()) continue;
            ++ntok;
            if (tok == L"桌面" || tok == L"下载") anchor = true;
            static const wchar_t* const KNOWN[] = {
                L"桌面", L"下载", L"文档", L"图片", L"视频", L"音乐", L"收藏夹", NULL
            };
            bool hit = false;
            for (const wchar_t* const* k = KNOWN; *k; k++)
                if (tok == *k) { hit = true; break; }
            if (!hit) allKnown = false;
        }
        if (ntok >= 2 && anchor && allKnown) folderList = true;
    }
    if (headConj && folderList) {
        /* 三项以上的 `我的文档、图片和音乐`：只给尾项补 `文件夹` 不够，中间的
           `图片` 仍会被格式词闸读成 EXT/NAME；把清单里每一项都折成系统文件夹
           的候选形（`文档夹`/`图片夹`/`视频夹`/`音乐夹`），再整段交给路径档。 */
        static const struct { const wchar_t* from; const wchar_t* to; } ALIAS[] = {
            { L"我的文档", L"文档夹" }, { L"我的图片", L"图片夹" },
            { L"我的视频", L"视频夹" }, { L"我的音乐", L"音乐夹" },
            { L"我的下载", L"下载文件夹" }, { L"文档", L"文档夹" },
            { L"图片", L"图片夹" }, { L"视频", L"视频夹" }, { L"音乐", L"音乐夹" },
            { NULL, NULL }
        };
        wchar_t loc = 0;
        if (!head.empty() && (head.back() == L'里' || head.back() == L'中' || head.back() == L'内')) {
            loc = head.back();
            head.pop_back();
        }
        std::vector<std::wstring> toks;
        size_t seg = 0;
        for (size_t i = 0; i <= head.size(); i++) {
            const bool cut = i == head.size() || head[i] == L'和' || head[i] == L'与' ||
                             head[i] == L'、' || head[i] == L'及' || head[i] == L'跟' ||
                             head[i] == L'或';
            if (!cut) continue;
            std::wstring tok = XjsNlTrim(head.substr(seg, i - seg));
            for (const auto* a = ALIAS; a->from; a++) {
                if (tok == a->from) { tok = a->to; break; }
            }
            if (!tok.empty()) toks.push_back(tok);
            seg = i + 1;
        }
        static const wchar_t* const FOLDERS[] = {
            L"文档夹", L"文档文件夹", L"图片夹", L"图片文件夹", L"视频夹", L"视频文件夹",
            L"音乐夹", L"音乐文件夹", L"下载文件夹", L"桌面", L"下载", NULL
        };
        bool allFolders = toks.size() >= 2;
        for (const auto& t : toks) {
            bool hit = false;
            for (const wchar_t* const* f = FOLDERS; *f; f++)
                if (t == *f) { hit = true; break; }
            if (!hit) { allFolders = false; break; }
        }
        if (allFolders) {
            /* 给路径档一个方括号并集，避免 `文档夹、图片夹和音乐文件夹` 在取反支里
               只吃掉第一项、后面的 `图片夹和音乐` 落成 NAME。 */
            head = L"[";
            for (size_t i = 0; i < toks.size(); i++) {
                std::wstring ent = toks[i];
                /* 方括号里 `下载` 已能按规范名走系统文件夹档；带 `文件夹` 会被当成
                   真实目录名（`排除下载文件夹`），与既有的 `排除下载` 不同形。 */
                if (ent == L"下载文件夹") ent = L"下载";
                else if (ent == L"文档文件夹") ent = L"文档夹";
                else if (ent == L"图片文件夹") ent = L"图片夹";
                else if (ent == L"视频文件夹") ent = L"视频夹";
                else if (ent == L"音乐文件夹") ent = L"音乐夹";
                if (i) head += L"|";
                head += ent;
            }
            head += L"]";
            if (loc) head += loc;
            /* 方括号并集已是完整路径体，下面的裸尾补词不再适用。 */
            return head + (loc ? L"的" : L"里的") + suf;
        }
        head = L"";
        for (size_t i = 0; i < toks.size(); i++) {
            if (i) head += L"、";
            head += toks[i];
        }
        if (loc) head += loc;
    }
    if (head.back() == L'里' || head.back() == L'中' || head.back() == L'内')
        return head + L"的" + suf;
    return head + L"里的" + suf;
}
std::wstring XjsAiNegPathRewriteText(const std::wstring& raw) {
    std::wstring t = XjsNlTrim(raw);
    size_t n = 0;
    if (t.rfind(L"除了", 0) == 0) n = 2;
    else if (t.rfind(L"不是", 0) == 0) n = 2;
    else if (t.rfind(L"除", 0) == 0) n = 1;
    if (n == 0) return std::wstring();
    std::wstring rest = XjsNlTrim(t.substr(n));
    if (rest.empty() || !XjsAiNegPathish(rest)) return std::wstring();
    /* 两个文件夹用顿号并列（`桌面文件夹、下载文件夹`）时路径档只认第一段，
       把 `下载` 落成 NAME；两项之间的顿号折成 `和`，与已经跑通的两项 `和` 同形。
       三项以上的顿号列表路径档本来就能切，不动。 */
    if (rest.find(L'、') != std::wstring::npos && rest.find(L'、', rest.find(L'、') + 1) == std::wstring::npos &&
        rest.find(L"和") == std::wstring::npos && rest.find(L"与") == std::wstring::npos &&
        rest.find(L"及") == std::wstring::npos && rest.find(L"跟") == std::wstring::npos) {
        rest.replace(rest.find(L'、'), 1, L"和");
    }
    /* 路径并集后面挂条件（`除了桌面和下载里大于100M的视频` /
       `…里最近一周修改的视频` / `…里隐藏的文件`）先交给取反闸的
       XjsAiTryNegPathTailCond 分段：这里整句改写成 `不在…里的视频` 会把条件收进路径值。
       没有条件尾的纯路径否定仍走下面原来的整句归一。 */
    const size_t locAt = std::min({ rest.find(L"里"), rest.find(L"中"), rest.find(L"内") });
    if (locAt != std::wstring::npos) {
        static const wchar_t* const TAIL_COND[] = {
            L"大于", L"小于", L"超过", L"不到", L"不低于", L"不超过", L"以上", L"以下",
            L"最近", L"今年", L"去年", L"前年", L"上周", L"本周", L"这周", L"上个月", L"本月",
            L"昨天", L"今天", L"前天", L"一周", L"一个月", L"半年", L"季度", L"20",
            L"周一", L"周二", L"周三", L"周四", L"周五", L"周六", L"周日", L"周天",
            L"星期", L"工作日", L"上午", L"下午", L"晚上", L"凌晨", L"中午",
            L"文件数量", L"文件数", L"子文件数", L"子目录数",
            L"文件名", L"名字", L"名称", L"正文", L"内容",
            L"路径长度", L"路径",
            L"隐藏", L"只读", L"系统", L"临时", L"评分", L"分数", NULL
        };
        for (const wchar_t* const* p = TAIL_COND; *p; p++)
            if (rest.find(*p, locAt) != std::wstring::npos) return std::wstring();
    }
    /* `桌面文件夹` 不是系统文件夹别名表里的词（表里只有 `桌面`/`我的桌面`），
       带并列时会把整个并集打散成名称条件；这里先把这层说明词收掉。 */
    for (const wchar_t* f : { L"桌面文件夹", L"桌面目录" }) {
        size_t at;
        while ((at = rest.find(f)) != std::wstring::npos)
            rest.replace(at, wcslen(f), L"桌面");
    }
    rest = XjsAiNegSplitAbsConj(rest);
    rest = XjsAiNegPathShape(rest);
    return L"不在" + rest;
}
static bool XjsAiTryNegPathRewrite(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    const std::wstring rewritten = XjsAiNegPathRewriteText(raw);
    if (rewritten.empty()) return false;
    return XjsAiTryNegate(rewritten, out, cx);
}
/* `除了桌面和下载里大于100M的视频`：路径并集后面还挂着大小条件。
   路径档先按最后一个 `的` 切，会把 `大于100M` 收进路径值；这里在 `里/中/内`
   处切成两段：前半段用 `不在…里的文件` 借一颗 PATH（再丢掉借来的文件类型），
   后半段按普通条件解析，最后 AND 回一条链。只接尾段真的带尺寸的句子，
   纯 `除了桌面和下载里的视频` 仍走原来的整句路径档。 */
static bool XjsAiTryNegPathTailCond(const std::wstring& raw, std::vector<XjsNlAiCond>* out,
                                    const XjsAiCtx& cx) {
    const std::wstring s = XjsNlTrim(raw);
    size_t hn = 0;
    if (s.rfind(L"除了", 0) == 0) hn = 2;
    else if (s.rfind(L"不在", 0) == 0) hn = 2;
    else if (s.rfind(L"不是", 0) == 0) hn = 2;
    else return false;
    std::wstring rest = XjsNlTrim(s.substr(hn));
    const bool hasConj = rest.find(L"和") != std::wstring::npos ||
                         rest.find(L"与") != std::wstring::npos ||
                         rest.find(L"、") != std::wstring::npos ||
                         rest.find(L"及") != std::wstring::npos ||
                         rest.find(L"跟") != std::wstring::npos ||
                         rest.find(L"或") != std::wstring::npos;
    /* `除了桌面的文件名包含报告的文件`: 路径后面没有 `里/中/内`，而是
       `的 + 条件标签`。只在这类明确条件标签前切，`除了桌面的所有PDF` 不走这里。 */
    static const wchar_t* const COND_LABEL[] = {
        L"文件名", L"名字", L"名称", L"文件内容", L"正文", L"内容",
        L"大小", L"体积", L"评分", L"扩展名", L"后缀", L"格式", L"类型", L"分类",
        L"路径长度", L"路径",
        L"修改时间", L"创建时间", L"访问时间", L"文件数量", L"文件数", NULL
    };
    size_t condSep = std::wstring::npos;
    for (const wchar_t* const* p = COND_LABEL; *p; p++) {
        const std::wstring needle = std::wstring(L"的") + *p;
        const size_t at = rest.find(needle);
        if (at != std::wstring::npos && (condSep == std::wstring::npos || at < condSep)) condSep = at;
    }
    if (!hasConj && rest.rfind(L"我的", 0) != 0 && condSep == std::wstring::npos &&
        rest.find_first_of(L"里中内") == std::wstring::npos) return false;
    auto tryAt = [&](size_t pos) -> bool {
        const std::wstring pathBody = XjsNlTrim(rest.substr(0, pos));
        std::wstring tail = XjsNlTrim(rest.substr(pos + 1));
        if (tail.rfind(L"的", 0) == 0) tail = XjsNlTrim(tail.substr(1));
        if (pathBody.empty() || tail.empty()) return false;
        std::vector<XjsNlAiCond> tailConds;
        bool tailOk = XjsAiTryPathLength(tail, &tailConds, cx);
        if (!tailOk) tailOk = XjsAiParseClausePositiveRt(tail, &tailConds, cx);
        if (!tailOk || tailConds.empty()) return false;
        bool hasCond = false;
        for (const auto& c1 : tailConds)
            if (c1.dim != XQD_EXT && c1.dim != XQD_TYPE) { hasCond = true; break; }
        if (!hasCond) return false;
        std::vector<XjsNlAiCond> pathConds;
        std::wstring pathBody2 = XjsAiNegSplitAbsConj(pathBody);
        std::wstring pathText = XjsAiNegPathShape(pathBody2 + L"里的pdf");
        if (pathText.empty()) return false;
        if (pathText.rfind(L"不在", 0) != 0) pathText = L"不在" + pathText;
        if (!XjsAiTryNegate(pathText, &pathConds, cx) || pathConds.empty()) return false;
        bool hasPath = false;
        for (const auto& c1 : pathConds)
            if (c1.dim == XQD_PATH || (c1.dim == XQD_NAME && c1.target == XJT_PATH)) { hasPath = true; break; }
        if (!hasPath) return false;
        while (!pathConds.empty() &&
               (pathConds.back().dim == XQD_EXT || pathConds.back().dim == XQD_TYPE))
            pathConds.pop_back();
        if (pathConds.empty()) return false;
        for (const auto& c1 : pathConds) XjsAiPush(out, c1);
        for (const auto& c1 : tailConds) XjsAiPush(out, c1);
        return true;
    };
    for (size_t i = 0; i < rest.size(); i++) {
        const wchar_t c = rest[i];
        if (c != L'里' && c != L'中' && c != L'内') continue;
        if (tryAt(i)) return true;
    }
    if (condSep != std::wstring::npos && tryAt(condSep)) return true;
    return false;
}
bool XjsAiTryNegPathClause(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    if (XjsAiTryNegPathTailCond(raw, out, cx)) return true;
    return XjsAiTryNegPathRewrite(raw, out, cx);
}
bool XjsAiTryNegate(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    if (XjsAiTryNegPathRewrite(raw, out, cx)) return true;
    /* **先在原文上认前缀, 再去归一**: 句首剥离表里有 `过滤出/过滤`, 先归一的话
       `过滤掉中文` 会被啃成 `掉中文`, 前缀再也认不出 (2026-10-21 穷举实锤)。
       前缀表与判据只有 XjsAiNegHeadAt 那一份 */
    std::wstring t = XjsNlTrim(raw);
    size_t hn = 0;
    const wchar_t* hit = XjsAiNegHeadAt(t, &hn);
    if (!hit) {
        t = XjsNlTrim(XjsNlScopeStrip(XjsNlStripLeadPhrase(raw)));
        hit = XjsAiNegHeadAt(t, &hn);
    }
    /* `除了桌面…` / `不在桌面…` / `不是桌面…`: 正面链路对系统文件夹否定整句读不懂，
       先折成既有的 `排除…` 反形再走同一套（盘符 `除了C盘` 通常已被路径档正面吃掉，
       到不了这里；到了也仍是同义）。`除` 放最后，避免抢 `除了`。 */
    if (!hit) {
        static const wchar_t* const PATH_NEG[] = { L"除了", L"不在", L"不是", L"除", NULL };
        for (const wchar_t* const* p = PATH_NEG; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0) {
                std::wstring rest = XjsNlTrim(t.substr(n));
                /* `除了桌面以外的文件` / `除了桌面之外的文件`: 把框定尾巴摘掉再折；
                   路径名里真含“以外”的极少，摘在取反支里不影响正向路径。 */
                for (const wchar_t* f : { L"以外", L"之外" }) {
                    size_t at;
                    while ((at = rest.find(f)) != std::wstring::npos) rest.erase(at, wcslen(f));
                    rest = XjsNlTrim(rest);
                }
                if (!rest.empty()) return XjsAiTryNegate(L"排除" + rest, out, cx);
            }
        }
    }
    if (!hit) return false;
    t = XjsNlTrim(t.substr(hn));
    t = XjsAiNegPathAlias(t);
    t = XjsAiNormalizePathTextForNeg(t);
    /* 尾上只剥**纯框定** (`…的` / `…的东西`): `不要大于100M的文件` 的"文件"是类型限定,
       剥掉就等于把目录也放进来, 那是偷偷放宽条件 */
    static const wchar_t* const TAIL[] = { L"的东西", L"的东西。", L"的", NULL };
    for (const wchar_t* const* p = TAIL; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() > n && _wcsicmp(t.c_str() + t.size() - n, *p) == 0) { t = XjsNlTrim(t.substr(0, t.size() - n)); break; }
    }
    if (t.empty()) return false;
    /* `主文件名不是空的` / `名字不是空的` = 名字非空 (至少一个字符)。主名/全名本来就
       不可能为空, 等价于不额外筛。此前 `不是` 被剥掉后 `空` 进内层链, 再整体取反 →
       "名字里不含『空』字"的假条件 (2026-12-03 残余实测)。扩展名的非空由扩展名档
       落 `[.]`, 内容域没有"正文为空"谓词, 都不到这里。 */
    if (_wcsicmp(t.c_str(), L"空") == 0 || _wcsicmp(t.c_str(), L"为空") == 0) {
        static const wchar_t* const CONTENTLBL[] = { L"内容", L"正文", NULL };
        static const wchar_t* const EXTLBL[] = { L"扩展名", L"后缀", NULL };
        bool contentLbl = false, extLbl = false;
        for (const wchar_t* const* p = CONTENTLBL; *p; p++)
            if (raw.find(*p) != std::wstring::npos) { contentLbl = true; break; }
        for (const wchar_t* const* p = EXTLBL; *p; p++)
            if (raw.find(*p) != std::wstring::npos) { extLbl = true; break; }
        if (!contentLbl && !extLbl) {
            XjsNlAiCond c;
            c.dim = XQD_NAME;
            c.value = L"^.+$";
            c.pin = XMODE_REGEX;
            XjsAiPush(out, c);
            return true;
        }
    }
    /* 取反前缀后面**只跟一个档位标签** (`去掉大小` / `去掉评分`) = 裸标签, 与既有边界 `大小` 同一个道理
       (剥掉标签会把句子拆成 大/小 那种互相矛盾的条件)。标签带着取值 (`去掉评分低于20的`) 才往下走 */
    static const wchar_t* const BARE_LABEL[] = {
        L"大小", L"体积", L"尺寸", L"评分", L"分数", L"文件名", L"名字", L"文件内容", L"正文",
        L"扩展名", L"后缀", L"格式", L"路径", L"排序", NULL
    };
    for (const wchar_t* const* p = BARE_LABEL; *p; p++)
        if (_wcsicmp(t.c_str(), *p) == 0) return false;
    std::vector<XjsNlAiCond> inner;
    if (!XjsAiParseClause(t, &inner, cx.Next()) || inner.empty()) {        /* `不带附件的文档`: 否定词把系词 (带) 一起吃掉了, 剩下的 `附件的文档` 没有系词
           没人认 —— 归还 `有` 再读一次 (不带X = 没有X = 有X 的否定, 同一个意思),
           否定翻的还是那颗名称条件。**只对 `不带`** —— NEG_HEADS 表里没有 没有/没
           (那族走 HaveNameTail 的否定钩), 早前把两个永远比不中的词也写进来 = 死代码
           (2026-10-24 审计)。**不归还 `带`**: HaveNameTail 收裸 `带`
           会让 `带字幕的电影`/`带GPS的照片` 那族"无此维"锁红句绕过 NoDim 闸变绿 */
        const bool giveCop = _wcsicmp(hit, L"不带") == 0;
        if (!giveCop || !XjsAiParseClause(std::wstring(L"有") + t, &inner, cx.Next()) || inner.empty())
            return false;
    }
    /* 内层**混着极性** (有的条件已被否定、有的是正面) = 这句的否定被内层吃掉了一颗
       (2026-11-14 正反混写分界后, 段中否定词会在特征层翻成反形) —— 外层再整体取反,
       反的那颗被翻回正面、正的那颗翻成反面, 方向整个拧反 → 红字不猜。
       **全员已反**的不拦: 双重否定 = 逐颗翻回正面 (`去掉不包含数字的` = 要含数字的),
       语义恰好正确, 与 `没有离线的都不要` 的既有绿是同一条路 */
    {
        size_t negN = 0;
        for (const auto& e : inner) if (XjsAiIsNegCond(e)) negN++;
        if (negN > 0 && negN < inner.size()) return false;
    }
    /* 名称/内容的一族 (`去掉中文和数字`): 每项都"不想要" = 各自取反后 AND —— 与
       `文件名不能包含中文和数字` 同一口径; 全是字符类时合成**一颗**取反类 (与特征层同一套合并) */
    {
        bool allName = true;
        for (const auto& e : inner) if (e.dim != XQD_NAME && e.dim != XQD_CONTENT) allName = false;
        if (allName) {
            std::vector<std::wstring> bodies;
            bool allCls = true;
            for (const auto& e : inner) {
                std::wstring b;
                if (XjsAiClassBody(e.value, &b)) bodies.push_back(b); else allCls = false;
            }
            if (allCls) {
                XjsNlAiCond m;
                m.dim = inner[0].dim; m.pin = XMODE_REGEX; m.value = XjsAiMergeForbidden(bodies);
                XjsAiPush(out, m);
                return true;
            }
            for (auto e : inner) { e.value = XjsAiNegateRe(e.value); XjsAiPush(out, e); }
            return true;
        }
        if (inner.size() != 1) {
            /* `<否定前缀> + 属性词 + 类型/格式词` (`不显示临时文件` / `不显示隐藏的视频`): 属性档
               给两颗 (属性 + 对象), 尾上那个词说的是"哪一类东西"、不参与翻转 (翻它成了
               "不要'是视频'", 说不通)。属性那颗前面加否定字即反形 —— 属性值里的否定字宿主
               按同一张表翻成 `!~` (2026-10-24 实测: 缺这条时两颗形状整句红字)。
               只放行**单词条属性值** (多词 = NOT(A∧B) 表达不了) */
            if (inner.size() == 2 && inner[0].dim == XQD_ATTR &&
                inner[0].value.find(L' ') == std::wstring::npos &&
                inner[0].value.find(L"||") == std::wstring::npos && inner[1].dim == XQD_EXT) {
                XjsNlAiCond a = inner[0];
                a.value = L"非" + a.value;
                XjsAiPush(out, a);
                XjsAiPush(out, inner[1]);
                return true;
            }
            /* `除了桌面和下载的图片` / `除了下载文件夹的文件`: 路径档可能把并列目录
               拆成多颗 PATH，最后才是类型/格式词。多颗 PATH 合并回 `|` 再整体取反，
               不要因为 inner.size()>2 就红字。 */
            if (inner.size() >= 2) {
                bool allPath = true;
                for (size_t k = 0; k + 1 < inner.size(); k++)
                    if (inner[k].dim != XQD_PATH) { allPath = false; break; }
                const int tailDim = inner.back().dim;
                if (allPath && (tailDim == XQD_EXT || tailDim == XQD_TYPE)) {
                    /* `除了桌面的所有PDF` / `除了桌面的PDF外` / `除了桌面的PDF文件`：
                       尾词里的 所有/全部/外/文件 是限定壳，不是扩展名本身。不剥就会生成
                       `Ext = '所有pdf'` / `'pdf外'` / `'pdf文件'` 这类恒空假条件。 */
                    std::wstring tv = inner.back().value;
                    for (const wchar_t* pre : { L"所有", L"全部" })
                        if (tv.rfind(pre, 0) == 0) { tv = XjsNlTrim(tv.substr(wcslen(pre))); break; }
                    if (!tv.empty() && tv.back() == L'外') tv = XjsNlTrim(tv.substr(0, tv.size() - 1));
                    if (tv.size() > 2 && tv.compare(tv.size() - 2, 2, L"文件") == 0)
                        tv = XjsNlTrim(tv.substr(0, tv.size() - 2));
                    if (tv.empty()) return false;
                    inner.back().value = tv;
                    XjsNlAiCond p = inner[0];
                    std::wstring pv;
                    for (size_t k = 0; k + 1 < inner.size(); k++) {
                        if (!pv.empty()) pv += L"|";
                        pv += inner[k].value;
                    }
                    p.value = (pv.rfind(L"排除", 0) == 0) ? pv : L"排除" + pv;
                    XjsAiPush(out, p);
                    XjsAiPush(out, inner.back());
                    return true;
                }
            }
            /* `不带附件的文档` / `不带水印的图片`: 正面解析 = 名称条件 + 尾类型/格式词 ——
               否定管的是**名称那颗** (翻成前瞻反形), 尾上那个词说的是"哪一类东西"、照原样
               保留 (与上面属性那条同形)。类型词与**格式分组词** (文档/图片/视频…) 都算
               "哪一类东西"; 别的值 (`不带pdf的文档` → 非 pdf 是扩展名档自己的排除) 不猜。
               target<0 = 名称那颗必须来自特征/字面量本体 —— 段主语路径剥剩的碎片
               (`不要扩展名的文件` 内层出 NAME[的], target=4) 不是真条件, 翻了就出垃圾正则 */
            if (inner.size() == 2 && inner[0].dim == XQD_NAME && inner[0].pin == XMODE_REGEX &&
                inner[0].target < 0 && inner[1].dim == XQD_EXT) {
                int dd = -1;
                if (XjsNlTypeExpr(inner[1].value, &dd) || !XjsNlExtSql("Ext", inner[1].value).empty()) {
                    XjsNlAiCond a = inner[0];
                    a.value = XjsAiNegateRe(inner[0].value);
                    XjsAiPush(out, a);
                    XjsAiPush(out, inner[1]);
                    return true;
                }
            }
            return false;
        }
    }
    XjsNlAiCond c = inner[0];
    /* 否定管的是**整条**子句: 内层解析若把尾上的类型词丢了 (它只认成一颗尺寸条件), 翻完之后那颗
       类型条件就没人管了 —— `不要大于100M的文件` 会做成 `¬(>100M) ∧ IsDir=1` = "只要文件夹且不大",
       与用户说的正相反 (2026-10-21 实锤)。内层条件的执行词里没带 IsDir 的, 一律红字 */
    {
        size_t ts = 0;
        int dir = 0;
        if (XjsNlTypeTail(t, &ts, &dir) && ts > 0) {
            const std::string sql = c.dim == XQD_SIZE ? XjsNlSizeSql("Size", c.value)
                              : (c.dim == XQD_SCORE ? XjsNlScoreSql("Score", c.value) : std::string());
            if (sql.find("IsDir") == std::string::npos) return false;
        }
    }
    std::wstring flip;
    switch (c.dim) {
    case XQD_NAME:
    case XQD_CONTENT:
        c.value = XjsAiNegateRe(c.value);
        break;
    case XQD_SCORE:
        if (!XjsAiFlipCompareSql(XjsNlScoreSql("Score", c.value), L"评分", &flip)) return false;
        if (XjsNlScoreSql("Score", flip).empty()) return false;
        c.value = flip;
        break;
    case XQD_SIZE:
        if (!XjsAiFlipCompareSql(XjsNlSizeSql("Size", c.value), L"大小", &flip)) return false;
        if (XjsNlSizeSql("Size", flip).find("Size") == std::string::npos) return false;
        c.value = flip;
        break;
    case XQD_EXT: {
        /* 本档自己认得的排除说法 (`不要视频` / `去掉文件` / `不要文件夹` —— 否定前缀本来就在这档
           的词表里) 先按**原句**收成排除式: 值文本就是用户原话, 一个字不改
           (2026-10-21: 既有矩阵这一族全是原样, 不许改写成 `没有视频`; 类型词的排除 `不要文件夹`
           翻成 `没有文件夹` 本档根本不认, 只能走这条) */
        XjsNlAiCond nat;
        const std::string pos = XjsNlExtSql("Ext", c.value);
        if (XjsAiTryTypeWord(raw, &nat) && nat.dim == XQD_EXT) {
            const std::string nsql = XjsNlExtSql("Ext", nat.value);
            if (!nsql.empty() && nsql != pos) { c = nat; break; }
        }
        static const wchar_t* const NEG[] = {
            L"不包含", L"不含有", L"不带有", L"不带", L"不含", L"没有", L"不要", L"除了", L"除", NULL
        };
        std::wstring v = c.value;
        bool wasNeg = false;
        for (const wchar_t* const* p = NEG; *p; p++) {
            const size_t n = wcslen(*p);
            if (v.size() > n && _wcsnicmp(v.c_str(), *p, n) == 0) { v = XjsNlTrim(v.substr(n)); wasNeg = true; break; }
        }
        while (!v.empty() && v.back() == L'的') { v.pop_back(); v = XjsNlTrim(v); }
            /* `去掉临时的` 的内层 `临时的`: 尾"的"是修饰语, 扩展名取值不收 (`没有临时的` 编不出) */
        c.value = wasNeg ? v : L"没有" + v;                  /* 正选↔排除: 排除式不加 IsDir=0, 目录本来就没扩展名 */
        if (XjsNlExtSql("Ext", c.value).empty()) return false;
        break;
    }
    case XQD_ATTR:
        /* 单颗属性的取反 (`只读的排除` → `去掉只读`): 与两颗形状同一条口径 ——
           值前加"非", 宿主按属性表翻成 `!~`。只放行**单词条**属性值
           (带空格的多词 = NOT(A∧B) 表达不了)。
           值先过属性词表归一: 内层**已经是否定**时再翻 = 双重否定, 按"非X = 排除X"
           塌成肯定 (`没有离线的都不要` = 只要有离线的), 否则会出 `非没有离线` 这种
           宿主翻不出的值 (2026-10-30 语料 badCond 实锤, 七个属性词同族) */
        if (c.value.find(L' ') != std::wstring::npos || c.value.find(L"||") != std::wstring::npos) return false;
        {
            bool neg = false;
            wchar_t letter = 0;
            std::wstring word;
            if (XjsNlAttrTermLetter(c.value, &neg, &letter, &word))
                c.value = (neg ? L"" : L"非") + word;
            else
                c.value = L"非" + c.value;
        }
        break;
    case XQD_PATH: {
        std::wstring v = c.value;
        /* 长词在前: `除` 排在 `除了` 前时 `除了C盘` 被啃成 `了C盘` 过不了盘符闸
           (同函数 EXT 分支的 NEG[] 顺序是对的, 兄弟表对账, 2026-10-29 修) */
        static const wchar_t* const EXC[] = { L"排除", L"不在", L"除了", L"除", NULL };
        bool wasExc = false;
        for (const wchar_t* const* p = EXC; *p; p++) {
            const size_t n = wcslen(*p);
            if (v.size() > n && _wcsnicmp(v.c_str(), *p, n) == 0) { v = XjsNlTrim(v.substr(n)); wasExc = true; break; }
        }
        if (v.empty()) return false;
        /* 裸盘符仍走既有的“所有盘减 C”反形；系统文件夹/绝对路径没有可枚举的补集，
           交给宿主 PathNegSql 编成 ParentPath NOT (...)。值形统一成 `排除X`，与盘符同形。 */
        if (v.rfind(L"排除", 0) != 0) c.value = wasExc ? v : L"排除" + v;
        else c.value = v;
        if (c.value == L"排除") return false;
        break;
    }
    default:
        return false;                                        /* 见函数头④: 时间/包含/排序/类型 不猜反形 */
    }
    XjsAiPush(out, c);
    return true;
}

bool XjsAiTryTailModifier(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    std::wstring head = s;
    XjsNlAiCond sizeCond;
    bool hasSize = false;
    if (!XjsAiStripTailMod(&head, &sizeCond, &hasSize)) return false;
    if (head.empty()) {
        /* 整段就是一个修饰词 (`蓝光` / `流畅` / `原画`) = 剥完**一颗条件都没有**。回真等于把
           用户写下的那截无声吞掉: 子句层不校验"这一段有没有产出条件", 于是整句成功返回、
           那半句凭空消失 (2026-11-05 审计: `昨天下载的视频，蓝光`)。
           剥出来的是尺寸 (`大` → 大文件) 才算这一档真成立; 其余一律回假交回链路后面的档 ——
           这一族没有对应维度, 结局是红字点名, 正是"读不懂要红字, 不许静默丢词"那条铁律 */
        if (!hasSize) return false;
        XjsAiPush(out, sizeCond);
        return true;
    }
    std::vector<XjsNlAiCond> tmp;
    if (!XjsAiParseClause(head, &tmp, cx.Next())) return false;
    /* 前缀又解析出一颗尺寸 = 尾上的 大/小(文件) 是"的+档位词"连排尾巴 (`三四个M的|小文件`),
       不是独立条件 —— head 那颗与它 AND 可能恒空; 放它回去走"尺寸+类型词"的正确切分
       (2026-10-24 语料, 三道闸的第五道; `昨天修改过的大视频` head 是时间不受影响) */
    if (hasSize)
        for (const auto& e : tmp)
            if (e.dim == XQD_SIZE) return false;
    for (const auto& e : tmp) XjsAiPush(out, e);
    if (hasSize) XjsAiPush(out, sizeCond);
    return true;
}

/* ==================== 属性 (隐藏 / 只读 / 系统…) ==================== */
/* `隐藏文件` / `只读的文件` / `属性是隐藏的` / `文件夹里有系统文件` → `@属性:` 胶囊。
   属性档过去不进拆句器，理由是"依赖文件属性表"—— 其实取值是一张**固定的词表**
   (`XjsNlAttrLetter`，宿主拼 SQL 用的就是它)，不需要词典也不需要引擎状态，2026-10-22 用户
   点名要"文件夹里有隐藏文件"这类说法，所以补上这一档。
   **排在尾段扩展名之后**：`临时文件` / `压缩包` / `链接文件` 这些同时有格式分组词的说法
   仍归扩展名档 (那族带明确后缀表，比属性位更贴用户想搜的东西)。
   只认"整串都是属性词"的形状：壳词 (属性/带/有/的/文件) 剥干净后每个词都要能翻成
   FAttr 字母，认不出就整档不成立 —— 绝不半认 (`隐藏和加密的备份` 里 `备份` 不是属性词)。 */
bool XjsAiTryAttr(const std::wstring& raw, XjsNlAiCond* out, std::wstring* typeTail) {
    if (typeTail) typeTail->clear();
    static const wchar_t* const LAB[] = {        /* 标签头 (长词在前) */
        L"文件属性是", L"文件属性为", L"文件属性", L"带有属性", L"带属性", L"有属性",
        L"属性是", L"属性为", L"属性有", L"属性的", L"属性", NULL
    };
    static const wchar_t* const SEP[] = {        /* 且关系连接词 (长词在前)。**故意不收 `或`**：
                                                     一颗属性胶囊只能写一组"且"字母，并集得两颗。
                                                     `的` / `也` / `既` / `又` 是中文并列属性的口头形
                                                     (`隐藏的系统和存档` / `不是隐藏的也不带系统` /
                                                     `既隐藏又系统`)：它们不在任何属性词里, 当分隔切得动 */
        L"以及", L"并且", L"而且", L"同时", L"和", L"与", L"及", L"、", L"，", L",", L" ",
        L"的", L"也", L"既", L"又", NULL
    };
    static const wchar_t* const TAIL[] = {       /* 尾壳 (长词在前)。`存档属性的文件` 的 `属性` 是说法, 不是取值 */
        L"的文件", L"的文件夹", L"的属性", L"文件夹", L"目录", L"文件", L"条目", L"属性", L"的", NULL
    };
    std::wstring t = XjsNlTrim(raw);
    if (t.empty()) return false;
    bool hadLabel = false;                       /* 显式写了 `属性/文件属性` 标签 */
    for (;;) {                                   /* 头壳：标签 + 系词 */
        bool cut = false;
        for (const wchar_t* const* p = LAB; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() <= n || _wcsnicmp(t.c_str(), *p, n) != 0) continue;
            t = XjsNlTrim(t.substr(n)); hadLabel = true; cut = true; break;
        }
        if (cut) continue;
        for (const wchar_t c : { L'是', L'为', L'有', L'带', L':', L'：', L'的' }) {
            if (t.size() > 1 && t[0] == c) { t = XjsNlTrim(t.substr(1)); cut = true; break; }
        }
        if (!cut) break;
    }
    bool typeTaken = false;                      /* 尾上已经剥到一个类型词 (`文件` / `文件夹` / `目录`) */
    for (;;) {                                   /* 尾壳 */
        bool cut = false;
        for (const wchar_t* const* p = TAIL; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() <= n || _wcsicmp(t.c_str() + t.size() - n, *p) != 0) continue;
            /* 剥掉的是**类型词**时记下来 —— `只读文件` = 属性只读 **且** 是文件，
               只发属性会把目录也捞进来 (2026-10-22：属性档接进拆句器时定的口径)。
               连着两个类型词 (`系统文件的文件夹`) 说的是两层，猜不出哪一层是外层 → 整档不成立 */
            std::wstring w = XjsNlTrim(*p);
            const bool bare = w.front() != L'的';
            if (!bare) w = XjsNlTrim(w.substr(1));
            const bool isType = (w == L"文件" || w == L"文件夹" || w == L"目录");
            if (isType) {
                if (typeTaken) return false;
                typeTaken = true;
                if (typeTail) *typeTail = w;
            }
            t = XjsNlTrim(t.substr(0, t.size() - n)); cut = true; break;
        }
        if (!cut) break;
    }
    /* `隐藏的文档` / `只读的视频`: 尾壳表只收 文件/文件夹/目录 三个类型词, 垫着"的"的
       **格式词**尾巴不在表里 → 属性档回假 → `隐藏` 落进取反前缀表被翻成 `没有文档`,
       意思整个反过来 (2026-10-23 真实语料实锤)。剥下来记成 EXT 尾巴, 与 `隐藏文件`
       的 typeTail 同一条路 */
    if (!typeTaken && t.size() >= 2) {
        const size_t dt = t.rfind(L'的');
        if (dt != std::wstring::npos && dt + 1 < t.size()) {
            const std::wstring ft = XjsNlTrim(t.substr(dt + 1));
            int fd = -1;
            if (!ft.empty() && !XjsNlTypeExpr(ft, &fd) && !XjsNlExtSql("Ext", ft).empty()) {
                t = XjsNlTrim(t.substr(0, dt));
                typeTaken = true;
                if (typeTail) *typeTail = ft;
            }
        }
    }
    if (t.empty()) return false;
    /* `隐藏或者系统` / `只读或者存档`: `或` 是跨属性的并集，不能并进一颗 AND 值。
       值里用 `||` 分组（每组仍按 SEP 做 AND），宿主 AttrExprSql 编成
       `(FAttr ~ 'H') OR (FAttr ~ 'S')`。`或者` 先切，避免被单字 `或` 切成 `者`。 */
    std::vector<std::wstring> orGroups;
    {
        std::wstring rest = t;
        for (;;) {
            size_t p = rest.find(L"或者");
            size_t n = 2;
            const size_t p1 = rest.find(L'或');
            if (p1 != std::wstring::npos && (p == std::wstring::npos || p1 < p)) { p = p1; n = 1; }
            if (p == std::wstring::npos) { orGroups.push_back(XjsNlTrim(rest)); break; }
            orGroups.push_back(XjsNlTrim(rest.substr(0, p)));
            rest = XjsNlTrim(rest.substr(p + n));
            if (rest.empty()) return false;
        }
    }
    /* `不是隐藏或者系统`: 句首否定作用在整串 OR 上 = ¬(H∨S)，而 `||` 值只能表达
       (¬H)∨S。中文这句本身也两读，宁可红字，不编一个方向可能相反的并集。 */
    if (orGroups.size() > 1 && t.rfind(L"不是", 0) == 0) return false;
    auto parseGroup = [&](const std::wstring& group, std::wstring* gv) -> bool {        size_t i = 0;
        while (i < group.size()) {
            size_t j = i;
            for (; j < group.size(); j++) {
                bool sep = false;
                for (const wchar_t* const* p = SEP; *p; p++) {
                    const size_t n = wcslen(*p);
                    if (group.compare(j, n, *p) == 0) { sep = true; break; }
                }
                if (sep) break;
            }
            std::wstring term = XjsNlTrim(group.substr(i, j - i));
            i = j;
            while (i < group.size()) {                   /* 吃掉分隔词 */
                bool hit = false;
                for (const wchar_t* const* p = SEP; *p; p++) {
                    const size_t n = wcslen(*p);
                    if (group.compare(i, n, *p) == 0) { i += n; hit = true; break; }
                }
                if (!hit) break;
            }
            if (term.empty()) continue;
            const std::wstring orig = term;            /* 值里留着否定字 (`非隐藏` / `不要隐藏`) —— 宿主按同一张表出 `!~` */
            std::wstring bare;
            if (!XjsNlAttrTermLetter(term, NULL, NULL, &bare)) return false;
            /* 裸一个字母 (`e` = 加密) 只在写了标签时才认：`隐藏文件` 这种口语形靠中文词，
               而单独一个拉丁字母太容易撞上正文/扩展名 (`e盘` 之外还有 `文件名是e`) */
            if (!hadLabel && bare.size() == 1 && bare[0] < 0x80) return false;
            if (!gv->empty()) *gv += L" ";
            *gv += orig;
        }
        return !gv->empty();
    };
    std::wstring value;
    for (const std::wstring& group : orGroups) {
        std::wstring gv;
        if (!parseGroup(group, &gv)) return false;
        if (!value.empty()) value += L"||";
        value += gv;
    }
    if (value.empty()) return false;
    out->dim = XQD_ATTR;
    out->value = value;
    out->pin = -1;
    if (orGroups.size() > 1) {
        out->display = value;
        size_t p = 0;
        while ((p = out->display.find(L"||", p)) != std::wstring::npos) out->display.replace(p, 2, L"或");
        out->displayLabel = L"属性";
    }
    return true;
}

/* 排序与分组聚合这两类生成物恒在末尾。排序是"看着顺"(文档口径), 执行序另由链段权重保证;
   聚合那颗在这里同样是**显示序**的收口 —— 执行序已由宿主 `XjsStagePrio` 保证: 执行词里带 `ORDER BY`
   的段落自动落到链尾, 所以 `GROUP BY` 阶段扫的必然是前面各段筛完的候选 (多重搜索逐段收窄,
   2026-11-02 核引擎查询流水线; 早先"聚合拿不到当前链、范围必须折进 WHERE"的口径已推翻)。
   这里仍把 SQL 摆到最后, 是为了 ①胶囊读法与执行序一致 ②不带 ORDER BY 的手写聚合也按"先筛后组" */
void XjsAiMoveTailLast(std::vector<XjsNlAiCond>* out) {
    std::stable_partition(out->begin(), out->end(), [](const XjsNlAiCond& c) {
        return c.dim != XQD_SQL && c.dim != XQD_SORT && c.dim != XQD_GROUP;
    });
}

/* 裸确数计数 (`2个视频` / `三个文档` / `500文件`): 判据 = "有确数 + 主体自己是条件"。
   为什么拦: 量词一剥 `2个视频` 就变成 `视频`, 用户要的 2 个变成"全部视频" (静默错);
   `500文件` 还会被尺寸档读成 500 字节。**命中后落 @包含** (不是红字, 2026-10-21 用户实测
   口径推翻了早前的边界) —— 由 ParseClause ②e 生成一颗 CONTAIN。
   只拦**确数** (阿拉伯数字 / 两俩 / 二三四…十百千 / 廿卅): `一个文件` `一些图片`
   `几部电影` 的量词是"找一个"的语气词, 照旧剥掉落扩展名 —— 那些句子的计数不是条件。
   **两/俩 必须收** (2026-10-21 审计): 它们是确数 2, 与 `三个视频`=≥3、`2个视频`=≥2 同族;
   漏了这两个字, `两个视频` 的"2 个"会被静默丢掉落成"全部视频", `俩文件` 还会被尺寸档读成
   2 字节。带外层目录的 (`2个视频的文件夹`) 在前面 ②d 包含外层档已经接走, 走不到这里。 */
/* 裸计数共用的**量级词表** (`几百/几十/上百/好几百…`): 量级打头的裸计数是"约那么多"的
   计数条件 (`几百个文件` = 装着几百个文件的目录), 与"找一个"的语气词 (`几个`) 分属两路 ——
   BareExactCount 收它进 @包含, BareLooseCount 的泛称闸给它让行。两处共用, 别各抄一份 */
extern const wchar_t* const XJS_AI_COUNT_MAGN[] = {
    L"好几百", L"好几千", L"好几十", L"上百", L"数百", L"成百", L"上千", L"数千",
    L"成千", L"几百", L"几千", L"几十", L"十几",
    /* 与 XJS_NL_CONTAIN_VAGUE 同轮同步 (2026-10-25): 少一边就是"一边认得一边整句红/丢条件" */
    L"十好几", L"大几十", L"好几万", L"几万", L"万把", L"千把", L"百把", NULL };
bool XjsAiBareExactCount(const std::wstring& s) {
    if (s.empty()) return false;
    const wchar_t c0 = s[0];
    bool exact = (c0 >= L'0' && c0 <= L'9');
    if (!exact) {
        switch (c0) {
        case L'两': case L'俩':
        case L'二': case L'三': case L'四': case L'五': case L'六': case L'七':
        case L'八': case L'九': case L'十': case L'百': case L'千': case L'万':
        case L'廿': case L'卅':
            exact = true; break;
        default: break;
        }
    }
    /* 真量级打头 (`上百个视频` / `几十个视频`): 与确数同一颗裸计数。首字闸原先只认数字,
       这族句子整句红字 (2026-10-24)。**只收"量级"那一类** —— `一些/几/有些` 是"找几个"的
       语气词, 口径明确照旧剥量词 (`一些图片` = 全部图片, `有些视频` 有意红字, 2026-10-24
       矩阵实锤); HeadOk 那道闸照旧兜底 */
    if (!exact) {
        for (const wchar_t* const* p = XJS_AI_COUNT_MAGN; *p; p++)
            if (s.compare(0, wcslen(*p), *p) == 0) { exact = true; break; }
    }
    /* **前置算子打头** (`不下十个文件` / `顶多五个视频`): 算子自己就说明这是计数, 首字闸
       原先只认数字/量级 → `至少十个文件` 一族整句红而 `超出一百个文档` (算子居中) 绿
       (2026-10-25 语料)。**只收 cmp≠3 的比较算子形** —— `就/才/只有` 那族是"正好", 与
       `就一个文件` 的冠词语气同形, 收了会把"找一个文件"静默换成"装着1个文件的目录";
       表只在 contain.cpp 一份, 经 XjsNlContainStartsPreOp 问 (别抄第二份) */
    if (!exact && XjsNlContainStartsPreOp(s)) exact = true;
    /* `一百个文件` / `一千张照片`: `一` + **量级字** 打头 = 确数一百/一千, 不是冠词"一个" ——
       裸 `一个文件` 的"一个"照旧是"找一个"的语气 (s[1] 不是量级字就不收, 2026-10-24 语料) */
    if (!exact && c0 == L'一' && s.size() >= 2) {
        static const wchar_t MAG[] = L"十百千万亿";
        for (const wchar_t* p = MAG; *p; p++) if (s[1] == *p) { exact = true; break; }
    }
    if (!exact) return false;
    /* 真有计数段、且**主体自己是个条件**才算 (`500文件` / `2个视频`):
       `5分`(评分值) 的"主体"是单位字 `分`、`八位数字日期` 的主体是 `位数字日期` ——
       都不是条件, 不能当计数拦 (2026-10-20 回归) */
    std::vector<XjsNlContainPart> ps;
    if (!XjsNlContainParts(s, &ps) || ps.empty()) return false;
    for (const auto& p : ps) {
        if (p.cmp != 0 && !p.subject.empty() && XjsNlAiHeadOk(p.subject)) {
            /* 主体里挂着**尺寸单位** (`几十MB的文档` 的主体 `MB的文档`): 那是大小不是个数,
               交给大小档 (第八轮钉的边界; 量级首字闸放进来后必须再挡一道, 2026-10-24 矩阵) */
            std::wstring low;
            for (wchar_t ch : p.subject) low += towlower(ch);
            static const wchar_t* const SZU[] = { L"kb", L"mb", L"gb", L"tb", L"pb", L"兆", L"字节", NULL };
            bool sz = false;
            for (const wchar_t* const* u = SZU; *u && !sz; u++)
                if (low.find(*u) != std::wstring::npos) sz = true;
            if (sz) return false;
            return true;
        }
    }
    return false;
}
/* 钟点区间形状 (`5点到3点` / `5点至3点` / `5点-3点`): 时间档先试过, 走到这里说明它被
   时间档拒了 (反序区间 = 读不懂, 与 `明天到昨天` 同一条闸)。剩下的链路会把 `点` 当评分单位,
   生成 "5 分 到 3 分" 这条恒空条件 —— 时间形状的句子不许落到评分档 (2026-10-20 审计)。 */
bool XjsAiClockRangeLike(const std::wstring& s) {
    bool unit = false, sep = false;
    for (size_t i = 0; i < s.size(); i++) {
        const wchar_t c = s[i];
        if (c == L'点' || c == L'时') {
            if (sep) return true;
            unit = true;
            continue;
        }
        if (!unit) continue;
        if (c == L'到' || c == L'至' || c == L'~' || c == L'～' || c == L'-' ||
            c == L'—' || c == L'－') { sep = true; continue; }
    }
    return false;
}
/* 日期字面量形状 (`2月30日` / `11月31日` / `2023年2月29日`) 但时间档没认 = 日历上
   不存在的日子 —— 往下走会被尺寸档把 `2` 吃成 2 字节、`月30日` 落成本月 30 日
   (静默两条假条件, 2026-11-03 审计实锤)。红字, 与钟点反序那道闸同型:
   只拦"整串就是一个日期字面量"的形状, `3月15日到20日` 这类时间档认得出的区间到不了这里 */
bool XjsAiDateLitLike(const std::wstring& s0) {
    std::wstring s = XjsNlTrim(s0);
    while (!s.empty() && s.back() == L'的') s.pop_back();
    size_t i = 0;
    while (i < s.size() && (iswdigit(s[i]) || XjsNlIsCnNum(s[i]))) i++;
    if (i == 0 || i >= s.size() || s[i] != L'月') return false;
    i++;
    const size_t d0 = i;
    while (i < s.size() && (iswdigit(s[i]) || XjsNlIsCnNum(s[i]))) i++;
    if (i == d0) return false;                                   /* `12月` = 合法月份形状, 不是日期 */
    if (i < s.size() && (s[i] == L'日' || s[i] == L'号')) i++;
    return i == s.size();
}
/* 这一颗是不是"已经是排除式" (否定式执行词里带 NOT IN / != / IsDir=1) —— 取反档用它判断
   正面链路是不是已经把整句的否定接住了 (那样的话**值文本就是用户原话**, 不许改写) */
bool XjsAiIsNegCond(const XjsNlAiCond& c) {
    std::string sql;
    if (c.dim == XQD_EXT) sql = XjsNlExtSql("Ext", c.value);
    else if (c.dim == XQD_SIZE) sql = XjsNlSizeSql("Size", c.value);
    else if (c.dim == XQD_SCORE) sql = XjsNlScoreSql("Score", c.value);
    else if (c.dim == XQD_NAME || c.dim == XQD_CONTENT) {
        if (c.value.rfind(L"^(?!", 0) == 0) return true;   /* 已经是反形正则 (前瞻) */
        /* 合并取反类 (`^[^0-9]*$`, XjsAiMergeForbidden 的产物): 与 `纯符号` 那族**正形**
           整名 `^[^…]+$` 只差结尾 —— 取反类禁的是"这些字都不许出现", 尾上 `]*$` 是它的指纹
           (2026-11-14 正反混写分界后, 这一种形状也要认成"已反形") */
        return c.value.size() > 6 && c.value.rfind(L"^[^", 0) == 0 &&
               c.value.compare(c.value.size() - 3, 3, L"]*$") == 0;
    }
    if (!sql.empty())
        return sql.find("NOT IN") != std::string::npos || sql.find("!=") != std::string::npos ||
               sql.find("IsDir = 1") != std::string::npos;
    static const wchar_t* const NEG[] = { L"排除", L"除", L"不在", L"除了", L"没有", L"不含",
                                          L"不包含", L"不要", L"去掉", L"去除", L"剔除", NULL };
    for (const wchar_t* const* p = NEG; *p; p++)
        if (c.value.size() > wcslen(*p) && _wcsnicmp(c.value.c_str(), *p, wcslen(*p)) == 0) return true;
    return false;
}
/* ==================== 否定 + 字面量 (`不要报价的台账` 族, 2026-11-05 十亿语料普查) ====================
 * 矩阵 §4.1 族5 的正例形状: `不要/不含/排除… + 名字字面量 (+的) (+头名词)`。普查里
 * NEG 字面量前缀整族红 (族05 ok 39.4%, `不要报价的` 片段 373 行), 而否定+字符类
 * (`不要中文的报表`) 一直绿 —— 差的就是"字面量不是一条独立条件"这一步。
 * 否定词本身带着明确的搜索意图, 与"整串裸名词不猜"不冲突: 肯定形 `报价的台账`
 * 仍按不猜口径红字。值闸 = BareNounShape 同一套 (无方位/虚词/档位标签/语气尾),
 * 另拒时间字 (`不要2023年的台账` 是要否定时间档, 收成名字取反就是改义)。 */
bool XjsAiNegLiteralValue(const XjsAiCtx& cx, const std::wstring& pre, std::wstring* val) {
    std::wstring body = pre;
    std::wstring w;
    if (!XjsAiNegHead(body, &w)) return false;
    /* 剥完**还剩一个否定头** = 这句话里有两层否定 (`不要不含报价的台账`)。本函数只翻一层,
       直接把 `不含报价` 四个字当取值 → "名字不含『不含报价』"这种恒真级假条件; 回假让外层
       取反闸去处理 (它对这一形翻两次 = 名字含报价, 正好是双重否定的意思) (2026-11-05 审计) */
    if (XjsAiNegHeadAt(body, NULL) != NULL) return false;
    /* 裸 `不` 不进这一族 (`不考虑扩展名` 是"匹配目标"的说法, 收成名字取反就是改义,
       2026-11-05 断言 5 条实锤); 与"裸 无X 取反不收"的既有口径同一边 */
    if (wcslen(w.c_str()) < 2) return false;
    while (!body.empty() && body.back() == L'的') body.pop_back();
    body = XjsNlTrim(body);
    if (body.size() < 2 || body.size() > 12) return false;
    if (body.find_first_of(L"年月日周天号时分秒") != std::wstring::npos) return false;
    /* 连接词残渣 (`没有视频但是有文档` 的 `视频但是有`): 那是两条条件被硬并成一截 */
    if (body.find(L"但是") != std::wstring::npos || body.find(L"并且") != std::wstring::npos ||
        body.find(L"或者") != std::wstring::npos || body.find(L"还是") != std::wstring::npos ||
        body.find(L"而且") != std::wstring::npos || body.find(L"同时") != std::wstring::npos)
        return false;
    if (!XjsAiBareNounShape(body)) return false;
    /* 盘符/系统文件夹不是名字取反的值 (`去掉C盘的` 是排除路径, `不要桌面的` 是排除位置):
       收成 NAME 不含"C盘"就是改义 (2026-11-05 断言实锤) */
    {
        std::vector<std::wstring> roots;
        std::wstring canon;
        if (XjsNlDiskRoots(body, &roots) || XjsNlSysFolderCanon(body, &canon)) return false;
    }
    /* 属性词走属性档 (`隐藏并且去掉系统的` 的 `系统` = ATTR 非系统, 不是名字不含"系统") */
    {
        static const wchar_t* const ATTRW[] = {
            L"只读", L"隐藏", L"系统", L"目录", L"文件夹", L"存档", L"压缩", L"加密",
            L"临时", L"稀疏", L"离线", L"脱机", L"链接", L"普通", NULL };
        for (const wchar_t* const* p = ATTRW; *p; p++)
            if (body == *p) return false;
    }
    /* 词典教过的词让位 (`不要录屏工具` 由词典按教过的读法认领): 这里抢先把
       "名字不含录屏工具"顶上去, 教过的读法永远轮不到 (2026-11-05 断言 5 条实锤)。
       剥了否定词的 body 和原 pre 都要问 —— 有的教的就是 `排除故障工具` 整个短语 */
    if (cx.dict) {
        std::vector<XjsNlAiCond> dk;
        std::wstring preBody = pre;
        while (!preBody.empty() && preBody.back() == L'的') preBody.pop_back();
        if (XjsAiTryDictClause(body, &dk, cx.dict, cx.Next()) ||
            (!preBody.empty() && XjsAiTryDictClause(preBody, &dk, cx.dict, cx.Next())))
            return false;
    }
    *val = body;
    return true;
}
bool XjsAiPushNegLitCond(std::vector<XjsNlAiCond>* out, const std::wstring& val) {
    XjsNlAiCond nc;
    nc.dim = XQD_NAME;
    /* 反形只此一个出口: 自拼一形 (`.*(` 捕获组那版) 与 XjsAiNegateRe 的输出**不是同一串**,
       XjsAiNegatePeel 认不出它 → 这颗胶囊反查不到名字, 显示成原始正则
       ("XjsAiNegateRe 的全部输出 = XjsAiNegatePeel 认的全部输入", 见该函数头上那条纪律) */
    nc.value = XjsAiNegateRe(XjsAiLitEsc(val));
    nc.pin = 1;                                               /* XMODE_REGEX: 与取反档同一形 */
    XjsAiPush(out, nc);
    return true;
}
/* 条件 + 裸名词 (`昨天修改的报告` / `大于10M的教案` / `2008年的教案`): 前缀必须是一条成立的条件,
   尾巴是上面那个形状。整串没有条件遮挡的裸名词 (`报告`) 仍不当字面量 (口径: 不猜) */
bool XjsAiTryNameNounTail(const std::wstring& sIn, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    /* 句尾祈使 (`这周弄的压缩包找出来`): `找出来` 不是名字的一部分 —— 先剥 (与归一化重试
       第 4 条道同一张表)。剥完若是格式词 (`压缩包`), 本档形状闸自然让位给 时间+格式 那条路
       (2026-10-24 实测 `这周弄的报告找出来` 曾出 NAME[报告找出来] 恒空假条件) */
    const std::wstring s = XjsAiNormTailImp(XjsNlTrim(sIn));
    size_t at = s.rfind(L'的');
    if (at == 0 || (at != std::wstring::npos && at + 1 >= s.size())) return false;
    /* 整串没有 `的` 时, 试**方位壳当断点** (`C盘中合同` / `桌面里合同` —— 2026-11-05 十亿
     * 语料普查: 盘符/容器 + 单字方位 + 裸名词 缺 `的` 一族): pre=`C盘中` 走路径头
     * (与 `C盘里的` 同一条归一化路由, canonical 一致), noun=合同。
     * 断点后一个字不能还是壳尾 (`里头/里边/里面` 的 头/边/面), 那是壳的一部分。 */
    if (at == std::wstring::npos) {
        /* 词典教过的整句让位 (`电脑上用来录屏的软件` / `我电脑上有录屏工具吗` —— 教过的
         * 词带 定语壳/问句尾, 词典的认领比 "路径 + 名字字面量" 的拼装更准; 链路读不懂
         * 之后消费点② 还会再问一次词典, 这里不抢) */
        if (cx.dict) {
            std::vector<XjsNlAiCond> dk;
            if (XjsAiTryDictClause(s, &dk, cx.dict, cx.Next())) return false;
        }
        for (size_t p = s.size() - 1; p >= 2; p--) {
            const wchar_t c = s[p];
            if (c != L'里' && c != L'中' && c != L'内' && c != L'上' && c != L'下' && c != L'外') continue;
            if (p + 1 >= s.size()) break;
            const wchar_t nxt = s[p + 1];
            /* 只认壳尾三个字: 这一支的前提是整串没有 `的` (上面 rfind 回 npos), 原来的
               `|| nxt == L'的'` 恒不成立 (2026-11-05 审计删) */
            if (nxt == L'头' || nxt == L'边' || nxt == L'面') continue;
            std::vector<XjsNlAiCond> pc;
            if (XjsAiParseClause(s.substr(0, p + 1), &pc, cx.Next()) && !pc.empty() &&
                XjsAiBareNounShape(s.substr(p + 1)) && !XjsAiEndsSortMark(s.substr(p + 1))) {
                /* 只服务**路径头**一族 (`文件名不能包含中` 那种否定字类前缀也解析得出,
                 * 但那不是这一族 —— 2026-11-05 断言 2 条实锤); 名字里带列表残渣的
                 * (`文、不包含数字` = NEG 合并句被劈开) 不收 */
                bool onlyPath = true;
                for (const auto& c2 : pc)
                    if (c2.dim != XQD_PATH) { onlyPath = false; break; }
                if (!onlyPath) continue;
                const std::wstring noun2 = s.substr(p + 1);
                if (noun2.find_first_of(L"、｜|，,") != std::wstring::npos) continue;
                /* 方式词打头的"名词" (`电脑上用来录屏的软件` 内层递归的 `用来录屏`)
                 * 是个短语不是名字 —— 收成 NAME 恒空, 词典的定语壳认领也被抢。
                 * 闸按**词首**认, 不设长度下限 (2026-11-05 实锤: 原来要求 >=4, 于是尾巴正好
                 * 是 `用来`/`可以` 这两个字时整道闸形同不存在, `电脑里用来` 出 NAME[用来] 假条件) */
                if (noun2.size() >= 2 &&
                    (noun2.compare(0, 2, L"用来") == 0 || noun2.compare(0, 2, L"用于") == 0 ||
                     noun2.compare(0, 2, L"可以") == 0 || noun2.compare(0, 2, L"能够") == 0))
                    continue;
                for (const auto& c2 : pc) XjsAiPush(out, c2);
                XjsNlAiCond nc;
                nc.dim = XQD_NAME;
                nc.value = XjsAiLitEsc(noun2);
                nc.pin = 1;
                XjsAiPush(out, nc);
                return true;
            }
        }
        return false;
    }
    const std::wstring pre = XjsNlTrim(s.substr(0, at));
    const std::wstring noun = XjsNlTrim(s.substr(at + 1));
    if (pre.empty() || !XjsAiBareNounShape(noun)) return false;
    /* 尾名词结尾挂着排序说法 (`上周改的报告排前面`) = 那两个字不是名字, 是排序档没接成的残段
       (与字面量兜底出口同一判据、同一张表) */
    if (XjsAiEndsSortMark(noun)) return false;
    /* 尾名词里带**档位标签词** (`上周新建的名字带报告的表格` 的 `名字带报告`): 那是一个
       条件短句, 不是要搜的名词 —— 收成 NAME[名字带报告] 就是恒空假条件 (2026-10-24 语料
       实锤)。拒掉后 pre 递归失败, 整段交回名称档按"标签 + 关系词 + 取值"读 */
    {
        static const wchar_t* const LBL[] = {
            L"文件名", L"文件夹名", L"目录名", L"名字", L"名称", L"标题", L"题目",
            L"内容", L"正文", L"属性", L"扩展名", L"后缀", NULL };
        for (const wchar_t* const* p = LBL; *p; p++)
            if (noun.find(*p) != std::wstring::npos) return false;
    }
    std::vector<XjsNlAiCond> pc;
    if (!XjsAiParseClause(pre, &pc, cx.Next()) || pc.empty()) {
        /* 前缀以**单字动词**收尾 (`上个月录的课件` 剥掉 `的课件` 剩 `上个月录`): 单字动词闸
           要求后面跟 的/了/过, 裸收尾过不了 —— 补回那个 `的` 再试一次 (`上个月录的` 成立,
           2026-10-23 语料 `上个月录的课/上周做的报表` 整族红字即此)。只认单字动词收尾:
           宽判会把 `路径中的名字…` 的前缀 `路径中` 也补成 `路径中的` 走出脏条件 (矩阵实锤) */
        bool singleVerb = false;
        if (!pre.empty()) {
            const wchar_t last = pre.back();
            for (const auto* v = XJS_AI_TIME_VERBS; v->w; v++)
                if (wcslen(v->w) == 1 && v->w[0] == last) { singleVerb = true; break; }
        }
        if (!singleVerb) {
            /* 前缀兜底: 否定 + 字面量 (`不要报价的台账` / `不含合同的报表`)。
               前缀自己不是独立条件, 但否定词带明确意图 —— 出 NAME 取反 + 头名词字面量。
               肯定形 (`报价的台账`) 不在这里放行 (裸字面量不猜口径) */
            std::wstring negVal;
            if (XjsAiNegLiteralValue(cx, pre, &negVal)) {
                XjsAiPushNegLitCond(out, negVal);
                XjsNlAiCond nc;
                nc.dim = XQD_NAME;
                nc.value = XjsAiLitEsc(noun);
                nc.pin = 1;
                XjsAiPush(out, nc);
                return true;
            }
            return false;
        }
        pc.clear();
        if (!XjsAiParseClause(pre + L"的", &pc, cx.Next()) || pc.empty()) return false;
    }
    for (const auto& c : pc)                                  /* 包含/统计/排序不是"前缀条件" */
        if (c.dim == XQD_CONTAIN || c.dim == XQD_STAT || c.dim == XQD_SORT) return false;
    /* 前缀那一截只捞出一颗"名字里含这几个字"的字面量 = 它不是条件, 是没被任何档认领的说法残渣
       (`文件夹里的视频`→NAME[文件夹里]、`数量最多的文件夹`→NAME[数量最多]、
       `打开过的评分低于3的视频`→NAME[过的评分低于3]、`哪些目录`→NAME[哪些]、
       `群里发的照片`→NAME[群里发] —— 2026-11-05 审计: 这五条恒空假条件里三条是矩阵里
       早就喊"应读不懂"的断言)。尾名词过 XjsAiBareNounShape, 前缀却没过 —— 补同一道闸,
       用同一张表, 不在这里另发明一套"什么不像名字"的判据 */
    {
        bool onlyLiteral = !pc.empty();
        for (const auto& c : pc)
            if (c.dim != XQD_NAME || c.pin != XMODE_REGEX || c.value != XjsAiLitEsc(pre)) {
                onlyLiteral = false;
                break;
            }
        if (onlyLiteral && !XjsAiBareNounShape(pre)) return false;
    }
    for (const auto& c : pc) XjsAiPush(out, c);
    XjsNlAiCond nc;
    nc.dim = XQD_NAME;
    nc.value = XjsAiLitEsc(noun);
    nc.pin = 1;                                               /* XMODE_REGEX: 与字面量兜底同一形 (含这几个字) */
    XjsAiPush(out, nc);
    return true;
}
/* ==================== 关联壳 → NAME 字面量 (2026-10-31 百万句语料, 用户种子) ====================
 * `和广场舞有关的视频` / `和体检相关的文档` / `关于报销的表格` / `社保相关的` /
 * `U盘里和有关广场舞的视频` —— "和X有关/相关/关于X" 只说"主题是X"。索引里没有"主题"这一维,
 * 落成 NAME[X] 字面量正则 (与 名字包含X 同一形状: 文件名含主题词是这类请求的通行退路,
 * 不会"搜出一堆无关文件" —— 只命中名字里真带主题词的, 不是第 4 类那种假条件)。
 * 取尾 = 标记词**右半截**直接当尾段 —— XjsNlTypeTail 的类型词表只有 文件/文件夹/图片/
 * 视频 那一小族, 电影/音乐/pdf 不在其中, 依赖它会把尾静默丢掉 (验真实锤)。
 * X 闸: 非空、≤24 字、不含逻辑/结构/疑问词/时间词/位置残渣/括号引号。 */
bool XjsAiTryRelatedName(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    const size_t mark = out->size();
    std::wstring kw, tail;
    static const wchar_t* const MARK[] = {
        L"相关联的", L"有关联的", L"相关的", L"有关的", L"相关联", L"有关联", L"相关", L"有关", NULL };
    auto takeKw = [](std::wstring pre) -> std::wstring {
        while (!pre.empty() && (pre.back() == L'的' || pre.back() == L'了')) pre.pop_back();
        for (;;) {
            bool cut = false;
            for (const wchar_t* f : { L"和", L"与", L"跟", L"及" }) {
                if (pre.compare(0, 1, f) == 0 && pre.size() > 1) { pre.erase(0, 1); cut = true; break; }
            }
            if (!cut) break;
        }
        while (!pre.empty() && pre.back() == L'的') pre.pop_back();
        return XjsNlTrim(pre);
    };
    bool aboutForm = false;
    bool midForm = false;
    std::vector<XjsNlAiCond> preC;              /* 句中 `关于` 形态的前缀条件 (时间/路径…各自成颗) */
    if (s.rfind(L"关于", 0) == 0) {
        aboutForm = true;                       /* 关于X的Y: X 到最后一个 的, Y 是尾 */
    } else {
        /* 句中 `关于X的Y` (`找去年写的那个关于 RAG 的方案`): `关于` 前面是**独立条件**
           (时间/路径…), 不是主题词的一部分 —— 前缀剥掉尾巴上的指示代词 (`…那个`) 后
           递归解析, 全部成立才收; kw/tail 沿用与句首同一套切法与公共闸。MARK (相关/有关)
           的前缀是主题词的一部分, 与这里语义不同, 不合并 (2026-11-06 用户实锤) */
        const size_t at = s.find(L"关于", 1);
        if (at != std::wstring::npos) {
            const size_t de = s.rfind(L'的');
            if (de != std::wstring::npos && de > at + 2) {
                const std::wstring kw2 = takeKw(s.substr(at + 2, de - at - 2));
                const std::wstring tail2 = XjsNlTrim(s.substr(de + 1));
                std::wstring pre = XjsNlTrim(s.substr(0, at));
                for (bool cut = true; cut && !pre.empty();) {   /* 前缀尾的指示代词 (`…那个`) */
                    cut = false;
                    for (const wchar_t* const* p = XJS_AI_DEMON_PRON; *p; p++) {
                        const size_t n = wcslen(*p);
                        if (pre.size() > n && pre.compare(pre.size() - n, n, *p) == 0) {
                            pre.resize(pre.size() - n); cut = true; break;
                        }
                    }
                    if (cut) pre = XjsNlTrim(pre);
                }
                if (!kw2.empty() && !pre.empty() &&
                    XjsAiParseClause(pre, &preC, cx.Next()) && !preC.empty()) {
                    midForm = true;
                    kw = kw2;
                    tail = tail2;
                }
            }
        }
        if (!midForm) {
            for (const wchar_t* const* p = MARK; *p && kw.empty(); p++) {
                const size_t n = wcslen(*p);
                const size_t mat = s.find(*p);
                if (mat == std::wstring::npos || mat == 0) continue;
                kw = takeKw(s.substr(0, mat));
                tail = XjsNlTrim(s.substr(mat + n));
            }
        }
    }
    if (aboutForm) {
        const std::wstring rest = s.substr(2);
        const size_t de = rest.rfind(L'的');
        if (de == std::wstring::npos || de == 0) return false;
        kw = takeKw(rest.substr(0, de));
        tail = XjsNlTrim(rest.substr(de + 1));
    } else if (s.rfind(L"和有关", 0) == 0 || s.rfind(L"跟有关", 0) == 0) {
        const std::wstring rest = s.substr(3);
        const size_t de = rest.rfind(L'的');
        if (de == std::wstring::npos || de == 0) return false;
        kw = XjsNlTrim(rest.substr(0, de));
        tail = XjsNlTrim(rest.substr(de + 1));
    }
    if (kw.empty() || kw.size() > 24) return false;
    if (kw.find(L'的') != std::wstring::npos) return false;
    {
        static const wchar_t* const LOC[] = { L"里和", L"上和", L"中和", L"内和", NULL };
        for (const wchar_t* const* p = LOC; *p; p++)
            if (kw.find(*p) != std::wstring::npos) return false;
        const wchar_t lc = kw.back();
        if (lc == L'里' || lc == L'上' || lc == L'中' || lc == L'内') return false;
    }
    static const wchar_t* const STOP[] = {
        L"什么", L"哪些", L"怎么", L"多少", L"谁", L"哪", NULL };
    for (const wchar_t* const* p = STOP; *p; p++)
        if (kw.find(*p) != std::wstring::npos) return false;
    for (wchar_t ch : kw)
        if (ch == L'(' || ch == L'（' || ch == L'"' || ch == L'“' || ch == L'”' ||
            ch == L'【' || ch == L'《' || ch == L')' || ch == L'）')
            return false;   /* 括号/引号残渣 = 名字字面量族的事, 不抢 */
    {
        static const wchar_t* const TW[] = {
            L"昨天", L"今天", L"前天", L"明天", L"后天", L"上周", L"本周", L"这周",
            L"去年", L"今年", L"最近", L"月初", L"月底", L"年初", L"年底", NULL };
        for (const wchar_t* const* p = TW; *p; p++)
            if (kw.find(*p) != std::wstring::npos) return false;
        for (wchar_t ch : kw)
            if (iswdigit(ch)) return false;
    }
    if (XjsAiHasLogicWord(kw) || XjsAiHasStructureWord(kw)) return false;
    XjsNlAiCond c;
    c.dim = XQD_NAME;
    c.value = XjsAiLitEsc(kw);        /* 主题词落"名字含这几个字"= 字面量, 不许当正则解释 */
    c.pin = XMODE_REGEX;
    for (const auto& e : preC) XjsAiPush(out, e);   /* 句中关于形态: 前缀条件先落 (空 = 句首形态) */
    XjsAiPush(out, c);
    if (!tail.empty()) {
        XjsAiTrimTrialTail(&tail);
        std::vector<XjsNlAiCond> tailc;
        /* 尾段走**完整入口**语义 (与用户单打这几个字完全一致) */
        if (!XjsNlAiSplit(tail, &tailc, NULL, NULL, cx.types, cx.dict, cx.fields) || tailc.empty()) {
            out->resize(mark);                       /* 半截条件不外漏 (验真实锤) */
            return false;
        }
        for (const auto& e : tailc)
            if (e.dim == XQD_CONTAIN || e.dim == XQD_STAT || e.dim == XQD_SORT) {
                out->resize(mark);
                return false;
            }
        for (const auto& e : tailc) XjsAiPush(out, e);
    }
    return true;
}

/* ==================== 对象词+里 → EXT + 余段 (2026-10-31 百万句语料) ====================
 * `文章里超过5M的` / `视频里超过100M的` / `归档里有排班` —— "X里" 的 X 是**格式分组词**
 * 不是位置: X 落 EXT, 里 后面照常拆。rest=有+子项词 → CONTENT; 压缩族容器+裸子项词 →
 * CONTAIN (EXT∧EXT 是恒空交叉)。文件夹/桌面 等容器词让路既有 CONTAIN 路径。 */
/* 容器类分组词 (`归档里有排班` 的 `归档`): 这一族的"里面有X"是**父子关联** (压缩包里装着叫 X 的文件),
   不是正文条件 —— 表只此一份 (本函数两处判据共用, 早前在这里各抄了一遍同一张表) */
static bool XjsAiIsZipContainer(const std::wstring& w) {
    static const wchar_t* const ZIP[] = {
        L"压缩包", L"压缩文件", L"归档", L"备份包", L"压缩档", NULL };
    for (const wchar_t* const* z = ZIP; *z; z++) {
        const size_t zn = wcslen(*z);
        if (w.size() >= zn && w.compare(0, zn, *z) == 0) return true;
    }
    return false;
}
bool XjsAiTryTypeLocHead(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    const size_t mark = out->size();
    for (size_t i = 1; i + 1 < s.size(); i++) {
        const wchar_t ch = s[i];
        if (ch != L'里' && ch != L'中') continue;
        std::wstring head = XjsNlTrim(s.substr(0, i));
        std::wstring rest = XjsNlTrim(s.substr(i + 1));
        if (!rest.empty() && rest[0] == L'的') rest = XjsNlTrim(rest.substr(1));
        XjsAiTrimTrialTail(&rest);
        if (head.empty() || rest.empty()) continue;
        if (!XjsNlExtIsGroupPhrase(head)) continue;
        {
            static const wchar_t* const FOLD[] = {
                L"文件夹", L"目录", L"子文件夹", L"子目录", L"桌面", L"回收站", NULL };
            bool isFold = false;
            for (const wchar_t* const* f = FOLD; *f; f++)
                if (head == *f) { isFold = true; break; }
            if (isFold) return false;
        }
        XjsNlAiCond e;
        e.dim = XQD_EXT;
        e.value = head;
        if (XjsNlExtSql("Ext", head).empty()) { out->resize(mark); return false; }
        XjsAiPush(out, e);
        if (rest.compare(0, 1, L"有") == 0 && rest.size() > 1) {
            std::wstring kw = XjsNlTrim(rest.substr(1));
            while (!kw.empty() && kw.back() == L'的') kw.pop_back();
            kw = XjsNlTrim(kw);
            if (kw.empty() || XjsAiHasLogicWord(kw) || XjsAiQuestionResidue(kw)) {
                /* 疑问量词不是要搜的文字: `图片里有多少文档` 说的是在问**数量**, 把 `多少文档`
                   四个字收成正文条件 = 用户问"有几张文档"、系统搜"正文含『多少文档』的图片"
                   (猜条件 + 抢走 ⑪c2 那条统计读法, 2026-11-05 审计)。回假让链路往下走 */
                out->resize(mark);
                return false;
            }
            {
                const bool zip = XjsAiIsZipContainer(head);
                XjsNlAiCond c;
                c.dim = zip ? XQD_CONTAIN : XQD_CONTENT;
                /* 两颗的"值"不是同一种东西: 包含那颗交回的是**内层原话** (宿主拿去再解析一遍,
                   转义只会把字弄脏), 正文那颗交回的是**正则** (走 FileContent ~ '模式', 要按字面比) */
                c.value = zip ? kw : XjsAiLitEsc(kw);
                /* 只有一颗是模式: 正文那颗交回转义好的正则, 按正则解释才对;
                   包含那颗交回**内层原话**, 钉成 REGEX 会让宿主把 `报告(终稿)` 当捕获组
                   (本文件其余 CONTAIN 生成点全是 pin=-1, 2026-11-05 审计) */
                c.pin = zip ? -1 : XMODE_REGEX;
                XjsAiPush(out, c);
                return true;
            }
        }
        std::vector<XjsNlAiCond> rc;
        if (!XjsNlAiSplit(rest, &rc, NULL, NULL, cx.types, cx.dict, cx.fields) || rc.empty()) {
            out->resize(mark);
            return false;
        }
        for (const auto& e2 : rc)
            if (e2.dim == XQD_CONTAIN || e2.dim == XQD_STAT || e2.dim == XQD_SORT) {
                out->resize(mark);
                return false;
            }
        if (XjsAiIsZipContainer(head) && rc.size() == 1 && rc[0].dim == XQD_EXT) rc[0].dim = XQD_CONTAIN;
        for (const auto& e2 : rc) XjsAiPush(out, e2);
        return true;
    }
    out->resize(mark);
    return false;
}

/* ==================== {对象}是{属性词}的 → ATTR + EXT (2026-10-31 百万句语料) ====================
 * `字体是压缩的` / `代码是只读的` —— "X是A的" 归属壳与 "A的X" 同一条件。 */
bool XjsAiTryAttrIsClause(const std::wstring& s, std::vector<XjsNlAiCond>* out) {
    const size_t mark = out->size();
    if (s.size() < 5 || s.back() != L'的') return false;
    const size_t shi = s.rfind(L'是');
    if (shi == std::wstring::npos || shi == 0) return false;
    const std::wstring obj = XjsNlTrim(s.substr(0, shi));
    const std::wstring attr = XjsNlTrim(s.substr(shi + 1, s.size() - shi - 2));
    if (obj.empty() || attr.empty() || attr.size() > 12) return false;
    if (XjsNlAttrNegHead(attr)) return false;
    if (!XjsNlAttrTermLetter(attr, NULL, NULL) || XjsAiHasLogicWord(attr)) {
        out->resize(mark);
        return false;
    }
    if (XjsNlExtSql("Ext", obj).empty()) {
        out->resize(mark);
        return false;
    }
    XjsNlAiCond a;
    a.dim = XQD_ATTR;
    a.value = attr;
    XjsAiPush(out, a);
    XjsNlAiCond e;
    e.dim = XQD_EXT;
    e.value = obj;
    XjsAiPush(out, e);
    return true;
}


