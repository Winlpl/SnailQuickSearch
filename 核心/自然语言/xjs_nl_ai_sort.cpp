#include "xjs_nl_crt.h"
/* xjs_nl_ai_sort.cpp — @一句话拆句器的排序认领（自 xjs_nl_ai.cpp 拆分，契约见 xjs_nl.h） */
#include "xjs_nl_ai_int.h"

/* ==================== 排序 ==================== */
/* `按大小排序` / `视频按大小进行排序` 的尾段 / `最新的排前面`… → `@排序:` 胶囊。
   词表与三步判定 = xjs_nl_sort.cpp (与胶囊那侧**同一张表**, 不再像时间动词那样两处各抄一份)。
   names 传空 = 只用内置规范字段全集认词; 引擎此刻能不能按这一列排, 由宿主上链那一刻带着真表再判
   (排不了 = 那颗红字, 与"字段没开"同一条路) —— 本模块不查引擎状态。
   值写成 `字段 + 方向词` 的规范形: 胶囊显示、∨ 历史、复制出去的执行词都是这个形状。
   例外 = 语义列 (`下载时间`): 引擎没有这一列, 本模块原样带出, 宿主编胶囊时按引擎可排序表
   落成 创建时间/修改时间 (见 xjs_nl_sort.cpp 的 XJS_NL_SORT_SEM) */
bool XjsAiTrySort(const std::wstring& s, XjsNlAiCond* out) {
    std::wstring f;
    bool asc = false;
    if (!XjsNlSortPhrase(s, &f, &asc)) return false;
    out->dim = XQD_SORT;
    out->value = f + (asc ? L" 升序" : L" 降序");
    out->pin = -1;
    return true;
}
/* 尾段排序 + 前缀递归 (`所有视频按大小排序` = 扩展名 + 排序)。
   必须排在 尾段大小/尾段扩展名 **之前**: `按大小` 那一截若先被尺寸档看见, 就成了"按" + "大小"
   的模糊档位, 排序条件凭空消失 */
bool XjsAiTrySortTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    for (size_t i = 1; i < s.size(); i++) {
        size_t j = i;
        std::wstring tail = XjsNlTrim(s.substr(j));
        while (!tail.empty() && (tail[0] == L'的' || tail[0] == L'是' || tail[0] == L'为')) {
            j++;
            tail = XjsNlTrim(s.substr(j));
        }
        if (XjsAiMidAsciiWord(s, j)) continue;
        XjsNlAiCond c;
        if (!XjsAiTrySort(tail, &c)) continue;
        const std::wstring pre = XjsNlTrim(s.substr(0, j));
        if (pre.empty()) continue;
        std::vector<XjsNlAiCond> tmp;
        if (!XjsAiParseClause(pre, &tmp, cx.Next())) continue;
        for (const auto& e : tmp) XjsAiPush(out, e);
        XjsAiPush(out, c);          /* 排序恒在生成物末尾 (执行序另有权重兜, 这里管的是看着顺) */
        return true;
    }
    return false;
}

/* 两段前置算子的尺寸 (`大于1G小于2G` / `大于10M小于100M`): 拆成两条 Size 条件 (AND)。
   `1G到2G` 这种区间由 size 档自己认, 走不到这里 (整句大小先成功)。 */
/* `周五` / `星期三` / `礼拜六` 里的那个数字**不是尺寸**: 切点紧前面站着 周/星期/礼拜 就不许在这一刀
   切出尺寸尾段 (`最后一个周五` 曾被切成 尺寸:≥5 + 名称:`一个周$` 两颗谁也对不上的假条件,
   2026-10-23 实测)。星期说法由时间档自己管 (`本周五` / `上周一创建的` 那些是成立的写法) */
static bool XjsAiWeekdayDigitSplit(const std::wstring& s, size_t at) {
    if (at == 0 || at >= s.size()) return false;
    const wchar_t d = s[at];
    if (!iswdigit(d) && XjsNlCnDigitValue(d) < 0) return false;
    static const wchar_t* const WD[] = { L"周", L"星期", L"礼拜", NULL };
    for (const wchar_t* const* p = WD; *p; p++) {
        const size_t n = wcslen(*p);
        if (at >= n && s.compare(at - n, n, *p) == 0) return true;
    }
    return false;
}
bool XjsAiTrySizeTwo(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    /* 分辨率写法 + 影像名词 (`1080p的视频` / `视频1080p`) 与时长 (`30秒的视频`): 不是尺寸 */
    if (XjsAiResModClause(s) || XjsAiDurationShape(s) || XjsAiResTokInText(s)) return false;
    if (XjsAiNoUnitDecimalOnly(s)) return false;      /* 无单位的裸小数不是尺寸 (`版本号是2.0的程序`) */
    /* 双尺寸并排只收**显式算子**形 (`大于1G小于2G`, 函数头注释的本义): 没这道闸,
       `三四个M(的)小文件` 会在 `的` 两侧各出一颗 ([3,4)MB ∧ <1MB = 恒空) —— 两段裸值
       连排是"尺寸 + 档位词尾巴", 不是两个条件 (2026-10-24 语料, 第六道闸) */
    auto hasOpWord = [](const std::wstring& x) {
        static const wchar_t* const OP[] = {
            L"大于等于", L"小于等于", L"不小于", L"不大于", L"不多于", L"不少于", L"不高于", L"不低于",
            L"不超过", L"大于", L"小于", L"高于", L"低于", L"超过", L"不到", L"多于", L"少于",
            L"至少", L"至多", L"最多", L"最少", L"以上", L"以下", L"以内", L"之内", L"=", L"<", L">", NULL };
        for (const wchar_t* const* p = OP; *p; p++)
            if (x.find(*p) != std::wstring::npos) return true;
        return false;
    };
    auto twoOps = [&](const std::wstring& m) -> bool {
        /* 段尾的分隔符残留 (`大于100M、小于1G` 的顿号 / 逗号版被子句切开后的残标点):
           顿号在扩展名/包含档另有语义, 只在这两段各自成尺寸的语境里剥掉 (2026-10-25 语料) */
        auto stripSep = [](std::wstring x) {
            while (!x.empty() && (x.back() == L'、' || x.back() == L'，' || x.back() == L',' ||
                                  x.back() == L'；' || x.back() == L';')) x.pop_back();
            return XjsNlTrim(x);
        };
        for (size_t i = 1; i < m.size(); i++) {
            if (XjsAiMidAsciiWord(m, i)) continue;    /* 大于10M小于2G 的 10M 不许从中间切开 */
            if (XjsAiWeekdayDigitSplit(m, i)) continue;    /* 周五 的 五 不是尺寸 */
            /* 刀不许落在 `大小`/`小大` 两个字中间: `大小` 是尺寸档的**标签词**
               (xjs_nl_size.cpp:351 XJS_SIZE_LABEL), 从中间切就得到 `大` + `小超过50M` 两颗 ——
               前者被模糊档读成 "≥100MB", 后者被程度字分支折成 0.75×50M 的区间
               (`文件大小超过50M的图片` 整句因此被改成"两个尺寸 + 文件 + 图片", 2026-10-29 实锤;
               同族旧账见本文件 :5636 "去掉大小 曾拆成 大小<100MB + 小") */
            if ((m[i - 1] == L'大' && m[i] == L'小') || (m[i - 1] == L'小' && m[i] == L'大')) continue;
            const std::wstring l = stripSep(XjsAiStripTailDe(XjsNlTrim(m.substr(0, i))));
            const std::wstring r = stripSep(XjsAiStripTailDe(XjsNlTrim(m.substr(i))));
            if (l.empty() || r.empty()) continue;
            /* 任一侧段首挂着 `的` = 连排残留 (`三四个M|的小文件` / `大于10M|的大文件`),
               不是并排两个尺寸 —— 收了就是两颗 SIZE AND (区间可能恒空, 值里还带 `的`);
               让上层按尾段归并 (与 XjsAiTrySizeScore 同一道闸, 2026-10-24 语料) */
            if (l[0] == L'的' || r[0] == L'的') continue;
            if (!hasOpWord(l) && !hasOpWord(r)) continue;
            if (!XjsAiSizeHasPred(XjsNlSizeSql("Size", l)) || !XjsAiSizeHasPred(XjsNlSizeSql("Size", r))) continue;
            XjsNlAiCond a; a.dim = XQD_SIZE; a.value = l;
            XjsNlAiCond b; b.dim = XQD_SIZE; b.value = r;
            XjsAiPush(out, a); XjsAiPush(out, b);
            return true;
        }
        return false;
    };
    if (twoOps(s)) return true;
    /* 前缀条件 + 双尺寸 + `的`+格式/类型尾 (`今天下载的大于1G小于10G的电影`, 2026-10-25
       语料): 主循环要求整段就是两截, 带前缀/格式尾时原先整句红字 (逗号版
       `大于1G,小于10G的电影` 反而绿)。前缀递归且**不含 SIZE**(含 SIZE 的连排由
       SizeTail 的 dupSize 闸拦), 排序/统计/包含头不接 —— 与 TimeExtTail 第二层同口径 */
    for (size_t j = 2; j + 1 < s.size(); j++) {
        if (s[j - 1] != L'的') continue;
        const std::wstring tail = XjsNlTrim(s.substr(j));
        if (tail.empty() || XjsAiStartsJoin(tail)) continue;
        int dirTmp = -1;
        const std::string es = XjsNlExtSql("Ext", tail);
        const bool isType = XjsNlTypeExpr(tail, &dirTmp);
        if (es.empty() && !isType) continue;
        if (!es.empty() && XjsAiExtNoop(tail, es)) continue;
        for (size_t k = 1; k + 1 < j; k++) {
            const std::wstring mid = XjsNlTrim(s.substr(k, j - 1 - k));
            if (mid.size() < 4 || !hasOpWord(mid)) continue;
            const size_t base = out->size();
            if (!twoOps(mid)) continue;
            std::wstring head = XjsNlTrim(s.substr(0, k));
            while (!head.empty() && head.back() == L'的') { head.pop_back(); head = XjsNlTrim(head); }
            if (head.empty()) { out->resize(base); continue; }
            std::vector<XjsNlAiCond> hc;
            if (!XjsAiParseClause(head, &hc, cx.Next()) || hc.empty()) { out->resize(base); continue; }
            bool bad = false;
            for (const auto& e : hc)
                if (e.dim == XQD_SIZE || e.dim == XQD_SORT || e.dim == XQD_STAT || e.dim == XQD_CONTAIN) bad = true;
            if (bad) { out->resize(base); continue; }
            for (const auto& e : hc) XjsAiPush(out, e);
            XjsNlAiCond e2;
            e2.dim = XQD_EXT;
            e2.value = tail;
            e2.pin = -1;
            XjsAiPush(out, e2);
            return true;
        }
    }
    return false;
}
/* 尾段评分 + 前缀递归 (`打开过的评分低于3的` = 访问时间 + 评分): 与尾段尺寸同族 ——
   评分短语挂在句尾时, 前缀 (时间/路径/格式) 照常解析。切点从**评分标签**处找
   (尾段整段交评分档验证), 不是从数字处切 —— 数字是算子的宾语 (2026-10-24 语料:
   `今天打开过的评分低于3的视频` 的前缀解析原先卡死在这一族) */
bool XjsAiTryScoreTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    for (size_t i = 1; i < s.size(); i++) {
        if (XjsAiMidAsciiWord(s, i)) continue;    /* `排除mp4` 的 4 是扩展名里的数字, 不是 4 分 */
        std::wstring tail = XjsNlTrim(s.substr(i));
        while (!tail.empty() && (tail[0] == L'的' || tail[0] == L'是' || tail[0] == L'为'))
            tail = XjsNlTrim(tail.substr(1));
        if (tail.empty()) continue;
        if (tail.find(L'的') != std::wstring::npos || tail.find(L'是') != std::wstring::npos) continue;
        /* 尾段里不许带数字以外的 ASCII 词 (`3的视频` 那类被截半的串不当评分) */
        bool asciiJunk = false;
        for (wchar_t ch : tail)
            if (ch < 0x80 && !(ch >= L'0' && ch <= L'9') && ch != L'.' && ch != L'<' && ch != L'>' &&
                ch != L'=' && ch != L'~') { asciiJunk = true; break; }
        if (asciiJunk) continue;
        if (XjsNlScoreSql("Score", tail).empty()) continue;
        const std::wstring pre = XjsNlTrim(s.substr(0, i));
        if (pre.empty()) continue;
        std::vector<XjsNlAiCond> pc;
        if (!XjsAiParseClause(pre, &pc, cx.Next()) || pc.empty()) continue;
        for (const auto& e : pc) XjsAiPush(out, e);
        XjsNlAiCond c;
        c.dim = XQD_SCORE;
        c.value = tail;
        c.pin = -1;
        XjsAiPush(out, c);
        return true;
    }
    return false;
}
/* 头部尺寸 + 其余条件 (`大于10M昨天修改的文件` / `大于10M名字包含报告的文件` / `C盘大于10M分类是文档的文件`)。
   尾段尺寸档只管"尺寸写在尾巴"那一形 (`视频大于10M`); 尺寸写在前面时原先是没人接的
   (2026-10-23 语料: 这一类整句红字, 而 `大于10M的空文件夹` 恰好被别档接住 —— 看着像"只认某些尾巴")。
   口径与尾段那档对称: 头部必须**真的是尺寸**, 其余部分必须自己成立, 切点不许落在 ASCII 词中间 */
bool XjsAiTrySizeHead(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    /* 头部必须**真有尺寸记号** (数字/尺寸单位/比较算子)。少了这道闸, 裸量词会被尺寸档读成字节数:
       `一个文件` 的 `一个` = 1 字节、`大` = 100MB —— 那是把一句正常的话切开造条件
       (2026-10-23: 头版一上线就把 `找一个文件`/`一些图片` 全改坏了, 矩阵当场抓出) */
    const auto hasSizeMark = [](const std::wstring& h) {
        for (const wchar_t c : h) if (c >= L'0' && c <= L'9') return true;
        std::wstring low = h;
        for (auto& c : low) c = towlower(c);
        static const wchar_t* const W[] = { L"兆", L"字节", L"千字节", L"kb", L"mb", L"gb", L"tb",
                                            L"大于", L"小于", L"超过", L"不到", L"多于", L"少于",
                                            L"以上", L"以下", L"以内", NULL };
        for (const wchar_t* const* p = W; *p; p++) if (low.find(*p) != std::wstring::npos) return true;
        return false;
    };
    for (size_t i = 1; i < s.size(); i++) {
        if (XjsAiMidAsciiWord(s, i)) continue;
        /* 切点落在小数中间 (`3|.5G的视频`): 切了头部只剩 `3`(3 字节) 尾段又是 `.5G`,
           一句话变两颗尺寸 (2026-10-23 真实语料实锤) —— 整个 `3.5G` 是一个数 */
        if (i + 1 < s.size() && s[i] == L'.' && iswdigit(s[i - 1]) && iswdigit(s[i + 1])) continue;
        if (XjsAiSizeUnitSplit(s, i)) continue;        /* `超过500|兆` 不是"尺寸头 + 其余条件" */
        /* 尺寸之后紧跟约数/余量/区间词 (`1G|半` / `500M|出头` / `几百兆|上下` / `500M|到1G`):
           这些是**同一个数量说法**的后缀, 劈开就剩半截数量 + 一个名字字面量 (`半` / `上下` / `到1G之间`)。
           整段让给 ⑪c「尺寸前缀 + 格式词」—— size 档本来就认这些后缀 (2026-11-04 复查) */
        {
            std::wstring rest0 = XjsNlTrim(s.substr(i));
            while (!rest0.empty() && (rest0[0] == L'的' || rest0[0] == L'是')) rest0 = XjsNlTrim(rest0.substr(1));
            static const wchar_t* const APX[] = {
                L"出头", L"上下", L"左右", L"前后", L"之间", L"开外", L"半", L"来", L"多", L"余",
                L"到", L"至", NULL };
            bool apx = false;
            for (const wchar_t* const* p = APX; *p; p++) {
                const size_t n = wcslen(*p);
                if (rest0.size() >= n && rest0.compare(0, n, *p) == 0) { apx = true; break; }
            }
            if (apx && XjsAiSizeHasPred(XjsNlSizeSql("Size", XjsAiStripTailDe(XjsNlTrim(s.substr(0, i))))))
                continue;
        }
        if (XjsAiDigitOperandBefore(s, i)) continue;   /* 评分低于|3 的 3 是评分宾语 (2026-10-24) */
        if (XjsAiTimeUnitAfter(s, i)) continue;        /* 10|月1号到8号 是日期被腰斩 */
        const std::wstring head = XjsAiStripTailDe(XjsNlTrim(s.substr(0, i)));
        if (XjsAiPureCountHead(head)) continue;        /* `一百来个` 是"约一百个"不是字节数 */
        if (XjsAiCountContinuationAfter(s, i)) continue;   /* 一|百来个文档 是计数短语 */
        if (head.empty() || !hasSizeMark(head)) continue;
        if (!XjsAiSizeHasPred(XjsNlSizeSql("Size", head))) continue;
        if (XjsAiBitTokenShape(head)) continue;              /* `64位的程序` = 程序位数, 不是 64 字节 */
        if (XjsAiDurationShape(head) || XjsAiResTokInText(head)) continue;   /* 时长/分辨率不是字节数 */
        if (XjsAiNoUnitDecimalOnly(head)) continue;    /* `2.0的程序` 的小数不是尺寸 (2026-10-29 语料) */
        std::wstring rest = XjsNlTrim(s.substr(i));
        while (!rest.empty() && (rest[0] == L'的' || rest[0] == L'是' || rest[0] == L'为'))
            rest = XjsNlTrim(rest.substr(1));
        if (rest.empty()) continue;
        std::vector<XjsNlAiCond> tmp;
        if (!XjsAiParseClause(rest, &tmp, cx.Next()) || tmp.empty()) continue;
        /* rest 又解析出一颗尺寸 = 尾巴是"的+档位词"连排 (`三四个M|的小文件` / `大于10M|的大文件`),
           不是独立条件 —— 与头部 AND 可能恒空; 真正的"头尾双尺寸"(`大于1G小于2G`)由 SizeTwo 管
           (2026-10-24 语料, 三道闸的第三道) */
        for (const auto& e : tmp) if (e.dim == XQD_SIZE) { tmp.clear(); break; }
        if (tmp.empty()) continue;
        XjsNlAiCond c;
        c.dim = XQD_SIZE;
        c.value = head;
        c.pin = -1;
        XjsAiPush(out, c);
        for (const auto& e : tmp) XjsAiPush(out, e);
        return true;
    }
    return false;
}
/* 尾段尺寸 + 前缀递归 (`视频大于10M` / `视频和图片大于10M`):
   尾段整段交给 size 档验证, 前缀(扩展名/时间/…)继续解析。
   顺序必须在**尾段扩展名前** —— `10M` 会被扩展名档当裸扩展名 (2026-10-19 审计)。 */
bool XjsAiTrySizeTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    for (size_t i = 1; i < s.size(); i++) {
        size_t j = i;
        std::wstring tail = XjsNlTrim(s.substr(j));
        /* 从"的"上切出来的 tail 很难看 (`昨天拍的大视频` 的递归前缀 `昨天拍的大` → 值 `的大`):
           前导修饰虚词归前缀, tail 从实词开始 */
        while (!tail.empty() && (tail[0] == L'的' || tail[0] == L'是' || tail[0] == L'为')) {
            j++;
            tail = XjsNlTrim(s.substr(j));
        }
        if (XjsAiMidAsciiWord(s, j)) continue;    /* mp4 不许切成 mp + 4 (2026-10-20 实锤) */
        /* 切点落在小数中间 (`3|.5G的视频`): 前一字数字 + 当前 `.` + 后一字数字 = 一个小数,
           切了就出 `SIZE 3字节 + SIZE .5G` 两颗 (2026-10-23 真实语料实锤)。整段交给
           ⑪c "尺寸前缀+格式词" 那一档 (`3.5G` + `视频`) */
        if (j > 0 && j + 1 < s.size() && s[j] == L'.' && iswdigit(s[j - 1]) && iswdigit(s[j + 1])) continue;
        if (XjsAiSizeUnitSplit(s, j)) continue;        /* `超过500|兆的视频` 的尾段不是独立尺寸 */
        if (XjsAiWeekdayDigitSplit(s, j)) continue;    /* 星期三 的 三 不是尺寸 */
        if (XjsAiDigitOperandBefore(s, j)) continue;   /* 评分低于|3 的 3 是评分宾语 (2026-10-24) */
        if (XjsAiTimeUnitAfter(s, j)) continue;        /* 10|月1号 是日期被腰斩 */
        if (XjsAiPureCountHead(XjsAiStripTailDe(XjsNlTrim(s.substr(0, j))))) continue;
            /* `差不多五|十张图片` 的左半边是"约五十张"的前半截 (2026-10-24 语料) */
        tail = XjsAiStripTailDe(tail);
        if (XjsAiBareDecimalTail(tail)) continue; /* `.5` 是小数的碎片, 不是尺寸 */
        /* `2.0的文件` / `版本号是2.0的程序`: **没有单位的裸小数**不是尺寸 (小数点后的位数在字节
           上没有意义, 用户写的是版本号)。带单位的 `1.5G` 有认法 (⑪c) (2026-10-29 真实语料) */
        if (XjsAiNoUnitDecimalOnly(tail)) continue;
        /* 尾段以"有/里"打头 (`括号里有1的文件` 的 `有1的文件`): 尺寸档的系词剥除只认句首,
           这里收下会把 `1` 当 1 字节、前面的字全喂进一条假条件 (2026-10-24 语料实锤) */
        if (!tail.empty() && (tail[0] == L'有' || tail[0] == L'含' || tail[0] == L'带' ||
                              tail[0] == L'里' || tail[0] == L'中')) continue;
        /* `一下` 的 一 不是 1 字节 (`桌面的所有文件分组一下` 的补语残留, 用户实锤):
           尾段是单枚中文数字、且前一个字是 下 = 动词补语被腰斩, 不当尺寸 */
        if (tail.size() == 1 && XjsNlIsCnNum(tail[0]) && j > 0 && s[j - 1] == L'下') continue;
        if (tail.empty() || !XjsAiSizeHasPred(XjsNlSizeSql("Size", tail))) continue;
        const std::wstring pre = XjsNlTrim(s.substr(0, j));
        if (pre.empty()) continue;
        /* 分辨率写法 + 影像名词 (`视频1080p`) 与时长 (`电影30秒`): 数字那一段不是字节数 */
        if (XjsAiResModPair(tail, pre) || XjsAiDurationShape(tail) || XjsAiResTokInText(tail)) continue;
        /* 前缀是日期片段 (`2026年2月`) 而尾段是裸数字 (`29`) = 日期少写了"日", 不猜成"29 字节"
           (2026-10-21 穷举: 非法日期会变成 时间 + 大小 两颗) */
        if (XjsAiDateFragBareTail(pre, tail)) continue;   /* 日期残渣不当字节数 */
        std::vector<XjsNlAiCond> tmp;
        if (!XjsAiParseClause(pre, &tmp, cx.Next())) continue;
        /* 前缀又解析出一颗尺寸 = `的+档位词`连排从中间断开 (`三四个M的|小文件` → prefix 出
           SIZE[三四个M] + tail SIZE[小文件] 两颗矛盾条件恒空), 不是"前缀+尾段尺寸"句 ——
           真正的头尾双尺寸 (`大于1G小于2G`) 走 SizeTwo (2026-10-24 语料, 三道闸的第四道) */
        {
            bool dupSize = false;
            for (const auto& e : tmp) if (e.dim == XQD_SIZE) dupSize = true;
            if (dupSize) continue;
        }
        for (const auto& e : tmp) XjsAiPush(out, e);
        XjsNlAiCond c; c.dim = XQD_SIZE; c.value = tail;
        XjsAiPush(out, c);
        return true;
    }
    return false;
}
/* 尾部修饰词/连接词回退:
   `大/小` = 大小档模糊词 (转 `大文件`/`小文件` 条件);
   `高清/超清/无损/4K/8K/蓝光` = 无对应条件, 只剥掉;
   `和/与/及/、/以及` = 上一段切开后的残留, 只剥掉。
   剥完对 head 递归 (`昨天修改过的大视频` → 时间 + 大小 + 扩展名;
   `高清视频` → head = 高清 → 无条件剥空; `大视频和高清视频` → 剥掉"高清/和"后接回前缀)。 */
struct XjsAiTailMod { const wchar_t* w; const wchar_t* size; };
static const XjsAiTailMod XJS_AI_TAIL_MODS[] = {
    { L"高清", NULL }, { L"超清", NULL }, { L"无损", NULL }, { L"蓝光", NULL },
    { L"4K", NULL }, { L"8K", NULL },
    /* 画质/载体修饰词 (与 4K/8K 同族, 2026-10-22 实测 `HDR视频` 曾被读成 Ext='hdr' ∧ 视频 = 恒空) */
    { L"HDR", NULL }, { L"SDR", NULL }, { L"杜比视界", NULL }, { L"杜比全景声", NULL },
    { L"杜比", NULL }, { L"原画", NULL }, { L"标清", NULL }, { L"流畅", NULL },
    { L"大文件", L"大文件" }, { L"小文件", L"小文件" },
    { L"大", L"大文件" }, { L"小", L"小文件" },
    { L"以及", NULL }, { L"和", NULL }, { L"与", NULL }, { L"及", NULL }, { L"、", NULL },
    { NULL, NULL }
};
bool XjsAiStripTailMod(std::wstring* s, XjsNlAiCond* sizeCond, bool* hasSize) {
    std::wstring t = *s;
    bool hadDe = false;
    if (!t.empty() && t.back() == L'的') { t.pop_back(); t = XjsNlTrim(t); hadDe = true; }
    for (const auto* m = XJS_AI_TAIL_MODS; m->w; m++) {
        const size_t n = wcslen(m->w);
        if (t.size() < n || _wcsicmp(t.c_str() + t.size() - n, m->w) != 0) continue;
        t.resize(t.size() - n);
        t = XjsNlTrim(t);
        *s = t;
        *hasSize = (m->size != NULL);
        if (*hasSize) { sizeCond->dim = XQD_SIZE; sizeCond->value = m->size; sizeCond->pin = -1; }
        return true;
    }
    if (hadDe) { *s = t; return true; }   /* 只剥了"的"也算一步, 递归会继续 */
    return false;
}
/* 明确说"不要排序"的子句 (`不用排序` / `不分先后` / `不排序`): 当无操作子句接走 ——
   链上没有"取消排序"这一形, 但默认顺序本来就不排, 所以"不产条件"正是用户要的 */
bool XjsAiSortCancelClause(const std::wstring& raw) {
    const std::wstring s = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(raw)));
    static const wchar_t* const W[] = { L"不用排序", L"不需要排序", L"不用排", L"不要排序", L"不排序",
                                        L"无需排序", L"不必排序", L"取消排序", L"排序取消", L"别排序",
                                        L"别排了", L"不分先后", L"不按顺序", NULL };
    for (const wchar_t* const* p = W; *p; p++) if (_wcsicmp(s.c_str(), *p) == 0) return true;
    /* 否定打头的"别按 X 排" (`不要按数量排` / `不按大小排序`): X 那一截**排序档自己认得**, 只是前面
       挂了个否定壳, 任何一档都不吃 → 整句红字。现推而不是抄词: 剥掉否定与介词后还能过排序档入口
       (`XjsNlSortPhrase`) 就说明这句只说了"别排"这一件事 —— 默认本来就不排, 当无操作吞掉。
       两句都试: 剥过句首祈使的那一份 (`不要按数量排` → `按数量排`, 否定壳被 LEAD 表吃掉时靠它)
       和原文那一份 */
    static const wchar_t* const NEG[] = { L"不需要", L"不用", L"不要", L"不必", L"无需", L"不会",
                                          L"别", L"不", NULL };
    static const wchar_t* const PRE[] = { L"按照", L"依照", L"根据", L"按", L"照", NULL };
    auto negatedSort = [](const std::wstring& t) {
        for (const wchar_t* const* p = NEG; *p; p++) {
            const size_t pn = wcslen(*p);
            if (_wcsnicmp(t.c_str(), *p, pn) != 0) continue;
            std::wstring body = XjsNlTrim(t.substr(pn));
            for (const wchar_t* const* q = PRE; *q; q++) {
                const size_t qn = wcslen(*q);
                if (_wcsnicmp(body.c_str(), *q, qn) == 0) { body = XjsNlTrim(body.substr(qn)); break; }
            }
            /* 剥完什么都不剩 (`不要` / `不用按`): 不是"取消排序" —— 裸否定壳在这里回真会把
               逗号段的排除意图 (`大于100M的,不要`) 与整句零条件 (`不要` → 摆一条全库搜索)
               一起吞掉, 与"光剩客套仍红字"红线冲突。回假交给下游 (尾置排除/取反闸/红字)
               (2026-11-06 审计; 目标句 `不要按数量排` 的 body=数量排 非空, 不受影响) */
            if (body.empty()) return false;
            /* 必须真说了"排": 裸一个主体 (`不要视频`) 是**排除条件**, 排序档也吃得下裸主体,
               在这里当无操作吞掉就把用户的排除句子吞没了 */
            if (body.find(L'排') == std::wstring::npos && body.find(L'序') == std::wstring::npos) continue;
            std::wstring field;
            bool asc = false;
            if (XjsNlSortPhrase(body, &field, &asc)) return true;
        }
        return false;
    };
    if (negatedSort(s) || negatedSort(XjsNlTrim(raw))) return true;
    return false;
}

