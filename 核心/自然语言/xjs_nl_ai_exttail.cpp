#include "xjs_nl_crt.h"
/* xjs_nl_ai_exttail.cpp — @一句话拆句器的扩展名尾段认领（自 xjs_nl_ai.cpp 拆分，契约见 xjs_nl.h） */
#include "xjs_nl_ai_int.h"

/* ==================== 扩展名尾段 ==================== */
/* 尾段不能从连接词中间切: `视频或文件夹` 若整段认不出, 逐字找后缀会先命中 `或文件夹`
   (扩展名档把前导"或"当修饰词剥掉), 于是拆成 `视频` + `或文件夹` 两颗 (2026-10-19 用户实锤)。
   连接词开头的尾段一律跳过, 让整段作为一个条件去解析 */
bool XjsAiStartsJoin(const std::wstring& s) {
    static const wchar_t* const JOIN[] = {
        /* 转折词 (`但不包含FIXME`) 与并列词同属"上一段被切开"的半句;
           不当成取值, 否则内容档的否定会被扩展名档收成一颗打在文件扩展名上的假条件 */
        L"但是", L"不过", L"然而", L"可是", L"但",
        L"或者", L"或是", L"还是", L"以及", L"或", L"和", L"与", L"及", L"、", L",", L"，", NULL
    };
    for (const wchar_t* const* p = JOIN; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() >= n && _wcsnicmp(s.c_str(), *p, n) == 0) return true;
    }
    return false;
}
/* `.5` 这类裸小数尾巴 = 小数被掐断的碎片 (`评分3.5`), 不当作扩展名/尺寸 */
bool XjsAiBareDecimalTail(const std::wstring& t) {
    if (t.size() < 2 || t[0] != L'.') return false;
    for (size_t i = 1; i < t.size(); i++) if (!iswdigit(t[i])) return false;
    return true;
}
/* 条件前缀 + 裸计数尾段 (`昨天修改的2个视频`): 尾段是明确计数短语时,
   前缀照常解析, 尾段落一颗 @包含 (裸计数口径, 见 ParseClause ②e) */
/* 裸计数区间 (`两个到五个视频`): 两段同主体、主体能独立成立才算;
   `3到5分` / `评分3~5` / `3月15日到2月1日` 是评分/时间区间, 不要被裸计数误收 */
bool XjsAiBareRangeOk(const std::wstring& s) {
    std::vector<XjsNlContainPart> ps;
    if (!XjsNlContainParts(s, &ps) || ps.size() != 2) return false;
    if (ps[0].subject.empty() || ps[0].subject != ps[1].subject) return false;
    if (!XjsNlAiHeadOk(ps[0].subject)) return false;
    return ps[0].n <= ps[1].n;
}
bool XjsAiTryBareCountTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    for (size_t i = 1; i < s.size(); i++) {
        if (XjsAiMidAsciiWord(s, i)) continue;    /* `mp4的视频` 的 `4` 是扩展名里的数字, 不是"4 个" (2026-10-22 实锤) */
        if (XjsAiSizeUnitSplit(s, i)) continue;   /* `超过500|兆` 的左半截不是"条件", 是尺寸的前半段 */
        if (XjsAiDigitOperandBefore(s, i)) continue;   /* 评分低于|3 的 3 是评分宾语 (2026-10-24) */
        const std::wstring tail = XjsNlTrim(s.substr(i));
        if (tail.empty()) continue;
        if (!XjsAiBareExactCount(tail) && !XjsAiBareRangeOk(tail)) continue;
        std::wstring pre = XjsNlTrim(s.substr(0, i));
        while (!pre.empty() && pre.back() == L'的') pre.pop_back();
        pre = XjsNlTrim(pre);
        if (pre.empty()) continue;
        /* 前缀以**数字收尾** (`一百来个文档` 切成 `一|百来个文档`): 那个数字是计数短语的
           前半截, 不是独立条件 —— 切了就出 SIZE[一] + 包含[百来个文档] 两颗
           (2026-10-24 语料实锤)。真前缀 (`昨天修改的` / `上周新建的`) 不以数字收尾 */
        if (iswdigit(pre.back()) || XjsNlIsCnNum(pre.back())) continue;
        std::vector<XjsNlAiCond> pc;
        if (!XjsAiParseClause(pre, &pc, cx.Next()) || pc.empty()) continue;
        /* 前缀里有**排序/统计** (`最大的10个文件`): 用户要的是 top-N, 引擎没有 LIMIT ——
           降级 = 按那一列排 + 那一类；CONTAIN[10个文件] 是假条件 ("装着10个文件的目录"
           ≠ 最大的10个)。裸计数的主体是**纯类型/格式词**时转成扩展名 (`10个视频` →
           @扩展名:视频), 不是类型词的 (`10个大于1M的`) 表达不了 → 红字 (2026-10-25 实锤) */
        bool hasSortStat = false;
        for (const auto& c : pc)
            if (c.dim == XQD_SORT || c.dim == XQD_STAT) hasSortStat = true;
        if (hasSortStat) {
            std::vector<XjsNlContainPart> ps;
            int tdir = -1;
            if (!(XjsNlContainParts(tail, &ps) && ps.size() == 1 && ps[0].cmp != 0 &&
                  !ps[0].subject.empty() &&
                  (XjsNlTypeExpr(ps[0].subject, &tdir) ||          /* `10个文件` = 类型词 */
                   (!XjsNlExtSql("Ext", ps[0].subject).empty() &&  /* `10个视频` = 格式词 */
                    !XjsAiExtNoop(ps[0].subject, XjsNlExtSql("Ext", ps[0].subject))))))
                continue;
            for (const auto& c : pc) XjsAiPush(out, c);
            XjsNlAiCond e;
            e.dim = XQD_EXT;
            e.value = ps[0].subject;
            e.pin = -1;
            XjsAiPush(out, e);
            return true;
        }
        for (const auto& c : pc) XjsAiPush(out, c);
        XjsNlAiCond bc;
        bc.dim = XQD_CONTAIN;
        bc.value = tail;
        bc.pin = -1;
        XjsAiPush(out, bc);
        return true;
    }
    return false;
}
/* 疑问量词后面的量词 (`有多少个文档` 的 `个`): 与包含档单位表同族的小清单 */
static const wchar_t* const XJS_AI_COUNT_UNITS[] = {
    L"个", L"份", L"张", L"部", L"首", L"集", L"篇", L"本", L"条", L"款", NULL
};
/* 前缀 + `<容器>里面有多少X` (`上个月整理的文件夹里面有多少文档` = 时间 + 扩展名(文件夹)
   + 统计(文档)): 统计档 depth>0 不接递归, "先限定范围再问数量"的句子原先整句红字
   (2026-10-24 语料)。疑问量词整族吸收 (不进值, 与统计档同形状); 主体可数才认,
   容器是目录词补扩展名、是盘符短语补路径 */
bool XjsAiTryStatAskTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    static const wchar_t* const ASK[] = { L"有多少个", L"有多少", NULL };
    static const wchar_t* const SEP[] = { L"里面", L"之中", L"里头", L"里边", L"里", L"中", L"内", NULL };
    for (const wchar_t* const* a = ASK; *a; a++) {
        const size_t an = wcslen(*a);
        for (size_t at = s.rfind(*a); at != std::wstring::npos && at > 0; at = s.rfind(*a, at - 1)) {
            std::wstring subj = XjsNlTrim(s.substr(at + an));
            for (const wchar_t* const* u = XJS_AI_COUNT_UNITS; *u; u++) {
                const size_t un = wcslen(*u);
                if (subj.size() > un && _wcsnicmp(subj.c_str(), *u, un) == 0) { subj = XjsNlTrim(subj.substr(un)); break; }
            }
            if (subj.empty()) continue;
            const std::wstring mid = s.substr(0, at);
            bool isDisk = false;
            bool isPrefix = false;                       /* 无容器: 前缀是一条条件 (`今天下载了多少文件`) */
            std::wstring diskVal;
            /* 容器词: 先剥 mid 尾上的方位词 (`文件夹|里面`), 再取剩下的**尾上目录类型词**
               (`上个月整理的|文件夹`) —— 类型词前面还挂着前缀条件时不许把整段当容器
               (2026-10-24 语料: `上个月整理的文件夹里面有多少文档` 曾整句红字) */
            std::wstring dirw;
            std::wstring pre;
            {
                std::wstring mid2 = mid;
                static const wchar_t* const SEP2[] = { L"里面", L"之中", L"里头", L"里边", L"里", L"中", L"内", NULL };
                for (const wchar_t* const* sp = SEP2; *sp; sp++) {
                    const size_t sn = wcslen(*sp);
                    if (mid2.size() > sn && mid2.compare(mid2.size() - sn, sn, *sp) == 0) { mid2.resize(mid2.size() - sn); mid2 = XjsNlTrim(mid2); break; }
                }
                size_t ts2 = 0;
                int d2 = -1;
                if (XjsNlTypeTail(mid2, &ts2, &d2) && d2 == 1 && ts2 > 0) {
                    dirw = mid2.substr(ts2);
                    pre = XjsNlTrim(mid2.substr(0, ts2));
                } else {
                    /* 无类型词: 容器是盘符/系统文件夹短语 (`D盘有多少视频`) */
                    XjsNlAiCond pc3;
                    if (XjsAiTryPath(mid2, &pc3)) {
                        dirw = mid2;
                        pre.clear();
                        diskVal = pc3.value;
                        isDisk = true;
                    } else {
                        /* 前缀是一条**条件** (`今天下载了多少文件` 的 今天下载了): "多少"问的是
                           数量, 前缀照常成颗 —— 与 `<容器>里面有多少X` 同一族, 只是"范围"
                           是条件不是容器; pre 交回下面统一解析验真 (2026-11-03 审计) */
                        pre = mid2;
                        isPrefix = true;
                    }
                }
            }
            if (dirw.empty() && !isPrefix) continue;
            int sd = -1;
            if (!XjsNlTypeExpr(subj, &sd) && XjsNlExtSql("Ext", subj).empty()) continue;
            std::vector<XjsNlAiCond> pc2;
            if (!pre.empty() &&
                (!XjsAiParseClause(pre, &pc2, cx.Next()) || pc2.empty())) continue;
            bool bad = false;
            for (const auto& e : pc2)
                if (e.dim == XQD_CONTAIN || e.dim == XQD_STAT || e.dim == XQD_SORT) { bad = true; break; }
            if (bad) continue;
            for (const auto& e : pc2) XjsAiPush(out, e);
            if (isPrefix) {
                /* 条件前缀形: 没有容器词要落, 直接进统计颗 */
            } else if (!isDisk) {
                XjsNlAiCond e;
                e.dim = XQD_EXT;
                e.value = dirw;
                e.pin = -1;
                XjsAiPush(out, e);
            } else {
                XjsNlAiCond p;
                p.dim = XQD_PATH;
                p.value = diskVal;
                p.pin = -1;
                XjsAiPush(out, p);
            }
            XjsNlAiCond c;
            c.dim = XQD_STAT;
            c.value = subj;
            c.pin = -1;
            XjsAiPush(out, c);
            return true;
        }
    }
    return false;
}
/* 大小前缀 + 格式词 (`几十MB的文档` / `大于100M的图片`): 通用尾段扩展名会把前缀
   `几十MB的` 留给自己再解析, 这里按"的"切, 前缀先过大小/评分档, 尾段是格式就成立。 */
bool XjsAiTrySizeExtTail(const std::wstring& s, std::vector<XjsNlAiCond>* out) {
    const size_t pos = s.rfind(L'的');
    if (pos == std::wstring::npos || pos == 0 || pos + 1 >= s.size()) return false;
    std::wstring tail = XjsNlTrim(s.substr(pos + 1));
    if (tail.empty() || XjsAiStartsJoin(tail) || tail.back() == L'的') return false;
    /* `三四个M的小文件` / `五十M的大文件`: 尾上的 大/小(+文件) 是语气修饰 —— 前面那颗尺寸
       已经说了多大, 修饰字不承载信息 (与 `小两百兆` 的程度前缀同族口径)。剥掉再验;
       剥完仍不是格式/类型词 = 不成立 (2026-10-24 语料, 曾出 [3,4)MB ∧ <1MB 恒空两颗) */
    if (XjsNlExtSql("Ext", tail).empty() && tail.size() > 1 &&
        (tail[0] == L'大' || tail[0] == L'小')) {
        const std::wstring peeled = XjsNlTrim(tail.substr(1));
        if (!peeled.empty() && !XjsNlExtSql("Ext", peeled).empty()) tail = peeled;
    }
    if (XjsNlExtSql("Ext", tail).empty() || XjsAiExtNoop(tail, XjsNlExtSql("Ext", tail))) return false;
    XjsNlAiCond pre;
    const std::wstring szPre = XjsNlTrim(s.substr(0, pos));
    if (XjsAiResModPair(szPre, tail) || XjsAiDurationShape(szPre) || XjsAiResTokInText(szPre)) return false;
    if (!XjsAiTrySizeScore(szPre, &pre)) return false;
    XjsNlAiCond e;
    /* 尾段是纯类型词 (`10M的文件`) → `@分类:` 颗 (2026-11-13 用户口径越界收口) */
    if (!XjsAiTypeCondOf(tail, &e)) { e.dim = XQD_EXT; e.value = tail; e.pin = -1; }
    XjsAiPush(out, pre);
    XjsAiPush(out, e);
    return true;
}
/* 时间前缀 + 格式词 (`昨天打开的视频` / `我昨天晚上下载的视频`):
   时间档只认尾缀类型词 (文件/文件夹/目录), 格式词要走尾段扩展名; 但通用尾段取的是
   "最长可解析后缀", `打开的视频` 会被当成扩展名值 (时间动词被吞掉, 前缀只剩 `昨天`)。
   这里按**短后缀优先**找: 尾段是格式、前缀能按时间解析 → 时间 + 扩展名。 */
/* 前缀是日期片段 (`2026年2月`) 而尾段是裸数字 (`29`) = 日期少写了"日"/"号"。
   这种尾段既不是扩展名也不是字节数 —— 猜哪个都会把非法日期变成"时间 + 一条假条件"
   (2026-10-21 穷举: `2026年2月29` 出成 时间 + 扩展名29)。几条尾段档共用这一道闸 */
bool XjsAiDateFragBareTail(const std::wstring& pre, const std::wstring& tail) {
    if (pre.empty() || tail.empty()) return false;
    const wchar_t pc = pre.back();
    if (!(pc == L'年' || pc == L'月' || pc == L'日' || pc == L'号' || pc == L'季')) return false;
    for (wchar_t ch : tail) if (ch < L'0' || ch > L'9') return false;
    return true;
}
bool XjsAiTryTimeExtTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    if (s.size() < 2) return false;      /* size()-1 的 size_t 下溢保护 (空串时 npos>0 会 substr 抛异常) */
    for (size_t i = s.size() - 1; i > 0; i--) {
        if (XjsAiMidAsciiWord(s, i)) continue;
        const std::wstring tail = XjsNlTrim(s.substr(i));
        if (tail.empty() || XjsAiStartsJoin(tail)) continue;
        if (XjsNlExtSql("Ext", tail).empty()) {
            /* 尾段不是格式词: **品类名词短语** (`查上季度财务报表` 的 `财务报表` /
               `找去年销售总结的教案`) = TIME + NAME —— 与 `去年的教案` (TryNameNounTail)
               同一构造, 差别只是时间档在句里能不能整串吃下 (2026-11-06 行业语料:
               时间+开放组合名词短语一族整句红)。兜底三层判定与轻量闸见 XjsAiTradeNounValue;
               打头时间词的修饰在闸里拒收, 不会把时间吞进名字 */
            std::wstring name;
            if (!XjsAiTradeNounValue(tail, &name)) continue;
            XjsNlAiCond t2;
            if (!XjsAiTryTime(XjsNlTrim(s.substr(0, i)), &t2)) continue;
            XjsNlAiCond e;
            e.dim = XQD_NAME;
            e.value = XjsAiLitEsc(name);
            e.pin = 1;
            XjsAiPush(out, t2);
            XjsAiPush(out, e);
            return true;
        }
        const std::wstring prefix = XjsNlTrim(s.substr(0, i));
        if (prefix.empty()) continue;
        if (XjsAiDateFragBareTail(prefix, tail)) continue;   /* 日期残渣不当扩展名 */
        /* 前缀末尾是类型/连接词 (`文件夹或|视频`) = 这一刀切在类型并集里, 不是时间前缀 */
        const wchar_t last = prefix.back();
        if (last == L'或' || last == L'和' || last == L'与' || last == L'及' ||
            last == L'|' || last == L'、' || last == L'／' || last == L'/' ||
            last == L'＋' || last == L'+') continue;
        XjsNlAiCond t;
        if (!XjsAiTryTime(prefix, &t)) continue;
        XjsNlAiCond e;
        /* 尾段是纯类型词 → `@分类:` 颗 (`评分低于3的昨天修改的文件` 族, 2026-11-13 越界收口) */
        if (!XjsAiTypeCondOf(tail, &e)) { e.dim = XQD_EXT; e.value = tail; e.pin = -1; }
        XjsAiPush(out, t);
        XjsAiPush(out, e);
        return true;
    }
    /* 时间短语前面还挂着条件 (`评分低于3的昨天打开过的视频` / `评分高于3的今天打开过的文档`):
       主循环要求 prefix 整体是时间 —— 不中时⑫的名称档会把 `昨天打开过` 当字面量
       (SCORE + NAME[昨天打开过] + EXT = 静默错档, 2026-10-25 实锤)。这一层认
       "条件 + 时间短语 + 格式词"三层: 从右往左找时间短语的起点, 前半截当条件递归。
       中段必须 TryTime 真认得 (带时间窗; `打开过的` 无窗那族照旧红字)。
       尾段**裸名词**也接 (`只读的大前天安装的流程图` = ATTR+CTIME+NAME —— 流程图 不是
       格式分组词, 尾段扩展名那颗接不住, 整族红字; 2026-11-11 普查 slice B 实锁)。
       裸名词过 BareNounShape 同一道闸 (无虚词/方位/语气/格式), 与 ⑬ 条件+裸名词同口径 */
    for (size_t j = s.size() - 1; j > 0; j--) {
        if (XjsAiMidAsciiWord(s, j)) continue;
        const std::wstring tail = XjsNlTrim(s.substr(j));
        if (tail.empty() || XjsAiStartsJoin(tail)) continue;
        const std::string es = XjsNlExtSql("Ext", tail);
        bool tailExt = !es.empty() && !XjsAiExtNoop(tail, es);
        bool tailNoun = false;
        if (!tailExt) {
            tailNoun = tail.size() >= 2 && XjsAiBareNounShape(tail) && !XjsAiEndsSortMark(tail);
            if (!tailNoun) continue;
        }
        if (XjsAiDateFragBareTail(XjsNlTrim(s.substr(0, j)), tail)) continue;
        /* 时间短语起点**从左往右**试 = 中段先吃长的 (`只读的大前天安装的流程图` 的中段
           必须 整取 大前天安装的; 先吃短的会把 大 劈给前缀落成 SIZE[大] 假条件 ——
           与全库"取最长命中"同一纪律, 2026-11-11 普查 slice B 实锁) */
        for (size_t k = 2; k < j; k++) {
            if (XjsAiMidAsciiWord(s, k)) continue;   /* 切点不落进数字/英文词中间 (`2024年3月` 劈成 20|24) */
            const std::wstring mid = XjsNlTrim(s.substr(k, j - k));
            if (mid.size() < 2) break;               /* k 再往右 mid 只会更短, 直接出循环 */
            if (mid.back() != L'的') continue;       /* 时间短语以 的 收尾 (`昨天打开过的`) */
            if (mid.front() == L'的') continue;      /* 头部连接字不进时间值 (`评分低于3的昨天…`) */
            XjsNlAiCond t;
            if (!XjsAiTryTime(mid, &t)) continue;
            std::wstring head = XjsNlTrim(s.substr(0, k));
            while (!head.empty() && head.back() == L'的') { head.pop_back(); head = XjsNlTrim(head); }
            if (head.empty()) break;                 /* 没有前缀条件 = 主循环已接的形状 */
            std::vector<XjsNlAiCond> hc;
            if (!XjsAiParseClause(head, &hc, cx.Next()) || hc.empty()) continue;
            bool badHead = false;
            for (const auto& c : hc)
                if (c.dim == XQD_SORT || c.dim == XQD_STAT || c.dim == XQD_CONTAIN) badHead = true;
            /* 头里已带时间窗 (`2024年|3月的报表` 把同一条日期复合劈成两颗) = 两个窗口,
               与尾段时间档"读不懂不替用户挑"同一口径 —— 让位给时间档整取 */
            for (const auto& c : hc)
                if (c.dim == XQD_CTIME || c.dim == XQD_MTIME || c.dim == XQD_ATIME) badHead = true;
            if (badHead) continue;
            for (const auto& c : hc) XjsAiPush(out, c);
            XjsAiPush(out, t);
            XjsNlAiCond e;
            if (tailExt) {
                /* 尾段是纯类型词 → `@分类:` 颗 (2026-11-13 用户口径越界收口) */
                if (!XjsAiTypeCondOf(tail, &e)) { e.dim = XQD_EXT; e.value = tail; e.pin = -1; }
            } else {
                e.dim = XQD_NAME;
                e.value = XjsAiLitEsc(tail);
                e.pin = 1;
            }
            XjsAiPush(out, e);
            return true;
        }
    }
    return false;
}
/* 尾段时间 + 前缀条件 (`视频昨天下载的` / `合同上周新建的` / `电脑上的报告今天改的`):
   `昨天下载的视频` 一直认得, 同一句话把时间挪到尾巴上就整句红字 (2026-10-30 用户语料)。
   两道闸: 切点右边必须是**真带窗口**的时间短语 (XjsAiTryTime 按动词定列, `下载的` 那种
   无窗口语照旧回假), 切点左边必须解析成至少一条既有条件 —— 两边都成立才认, 不猜。
   **从最长尾巴起试** (与全库"先吃长的"同一口径): 从右往左会把 `本机上周` 切成
   `本机上` + `周`, 时间档按 本周 认下这个残字 —— 用户说的"上周"静默降一档
   (2026-10-30 实测); 光杆单字窗口 (`周`/`月`/`年`) 也一并拦, 它只会是切错的残渣。 */
/* 时间说法可能打头的字 (字符级超集, 便宜闸): 尾段时间档用它省掉必假的切位;
   词典认领的前缀处置也用它判"这截是不是站着时间说法" (只看**首字**)。
   误报的方向是红字 (诚实), 漏报的方向是吞掉 —— 宁可表偏大 */
static const wchar_t* const XJS_AI_TIME_FIRST =
    L"今昨明后天年月日星礼周旬时点刻分秒春夏秋冬午傍夜凌晨深浅早晚上下来当差左右多约"
    L"刚就才之以内元中圣生节假期末初整每所有大小零一二两三四五六七八九十百千万亿"
    L"0123456789前这那本最新远段期间前后做工班放休过完";
bool XjsAiBareNounShape(const std::wstring& noun);   /* 尾倒装的名词头闸 (定义在 ⑬ 那一节) */
bool XjsAiTryTimeTailPhrase(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    /* 只在**子句原层**跑：这一档每次命中都要把前缀整条链路再跑一遍，嵌套递归里再开一层
       就是乘法 —— 十万句语料里 `除了…以外…那些…还要按名字排一遍` 那一族从 FAIL 变成超时
       (2026-10-30 A/B 实测 4 条)。`主体 + 尾段时间` 的句子本来就在原层 (`视频昨天下载的`
       `电脑上的报告今天改的`)，嵌套那层的尾巴归各档自己管。 */
    if (cx.depth > 0) return false;
    if (s.size() < 3) return false;
    /* 重复/时长形状 (`每月1号` = "每个月的 1 号"的 recurring 请求) 与链路入口同一道闸:
       走到名词头兜底会把 `每月` 当名字、`1号` 当日期, 拆成两条假条件 (2026-11-03 实锤) */
    if (XjsAiDurationShape(s) || XjsAiRecurShape(s)) return false;
    /* 便宜闸: 尾巴第一个字要是时间说法可能打头的字, 否则时间档一定回假, 不必逐位重跑它。
       这档在**每次链路访问**都跑, 复合长句一句二十来个切位 —— 没这道闸十万句语料的超时从
       4/2000 涨到 6/2000 (2026-10-30 A/B 实测)。漏收一种起首字只会让那句回到红字, 不会出错档。 */
    for (size_t i = 1; i + 2 <= s.size(); i++) {
        if (XjsAiMidAsciiWord(s, i)) continue;
        const std::wstring tail = XjsNlTrim(s.substr(i));
        if (tail.empty() || XjsAiStartsJoin(tail)) continue;
        /* 切点上的连接字 `的` 不属于时间短语本身 (`电脑上的上周` 的 上 已被路径吃掉, 的 落在这里):
           剥掉再认, 免得胶囊值显示成 `的上周` 这种带杂字的形状 */
        std::wstring tv = tail;
        if (tv.size() > 1 && tv[0] == L'的') tv = XjsNlTrim(tv.substr(1));
        if (tv.empty() || wcschr(XJS_AI_TIME_FIRST, tv[0]) == NULL) continue;
        XjsNlAiCond t;
        if (!XjsAiTryTime(tv, &t)) continue;
        std::wstring pre = XjsNlTrim(s.substr(0, i));
        while (!pre.empty() && pre.back() == L'的') {
            pre.pop_back();
            pre = XjsNlTrim(pre);
        }
        if (pre.empty()) continue;                    /* 整句就是时间短语 = ① 那一档的辖区 */
        std::vector<XjsNlAiCond> pc;
        if (!XjsAiParseClause(pre, &pc, cx.Next()) || pc.empty()) {
            /* 普通名词头 (`报告今天改的` / `名单上周录入的`): 链路读不出 (裸名词不猜),
               但"头 + 尾时间"的倒装形状与 `视频昨天下载的` 同构 —— 头过裸名词形状闸
               就落 NAME 字面量 + 时间两颗 (与 ⑬ 条件+裸名词同一构造), 不再整句红;
               差别只在头是不是格式词 (2026-11-03 审计)。
               **头里站着 段/档位 标签字不接** (`完整路径包含2026` 的 完整路径 = 段主语,
               2026 是它的取值不是时间窗) —— 那一形归段限定层, 抢过来就是两颗错条件 */
            static const wchar_t* const SEGLIKE[] = { L"文件名", L"名字", L"名称", L"路径", L"扩展名",
                                                      L"后缀", L"主文件名", L"主名", L"完整", L"内容",
                                                      L"正文", L"属性", L"评分", L"大小", L"时间",
                                                      L"日期", NULL };
            bool segLike = false;
            for (const wchar_t* const* p = SEGLIKE; *p; p++)
                if (pre.find(*p) != std::wstring::npos) { segLike = true; break; }
            if (segLike || !XjsAiBareNounShape(pre)) continue;
            XjsNlAiCond nc;
            nc.dim = XQD_NAME;
            nc.value = XjsAiLitEsc(pre);
            nc.pin = 1;
            XjsAiPush(out, nc);
            XjsAiPush(out, t);
            return true;
        }
        /* 前缀自己已经带了时间窗 = 这句里有**两个**窗口 (`今天明天` / `本周的前一天` /
           `过完年那阵子写的`) —— 既有口径是"读不懂, 不替用户挑一个", 不许由本档翻案
           (2026-10-30 断言网实锤: 5 条 `应读不懂` 被这档拆成两颗 MTIME) */
        for (const auto& e : pc)
            if (e.dim == XQD_CTIME || e.dim == XQD_MTIME || e.dim == XQD_ATIME) return false;
        for (const auto& e : pc) XjsAiPush(out, e);
        XjsAiPush(out, t);
        return true;
    }
    return false;
}
/* 前缀是不是"只由无操作修饰词组成" (`4K` / `无损` / `蓝光` / `超清` + 可选 `的`)。
   这些词在 XJS_AI_TAIL_MODS 里是 size=NULL 的无操作项; 尾段扩展名若把它们当前缀去解析,
   `4K` 会被尺寸档读成 4096 字节、`无损` 会被扩展名档读成无损音频分组 —— 与后面的视频
   条件 AND 起来恒空/换义 (2026-10-21 审计)。 */
static bool XjsAiNoopPrefixOnly(const std::wstring& pre) {
    /* 连接词 (`和/与/及/以及/、`) 与真正的前缀修饰词同在 XJS_AI_TAIL_MODS 里,
       但它们表示"上一段被切开"的半句话 (`和视频`) —— 不许当成无操作前缀丢掉 */
    static const wchar_t* const JOIN[] = { L"以及", L"和", L"与", L"及", L"、", NULL };
    for (const wchar_t* const* p = JOIN; *p; p++)
        if (pre.find(*p) != std::wstring::npos) return false;
    std::wstring t = pre;
    bool any = false;
    for (;;) {
        XjsNlAiCond sc;
        bool hasSize = false;
        if (!XjsAiStripTailMod(&t, &sc, &hasSize)) break;
        if (hasSize) return false;                 /* `大`/`小` 是有尺寸语义的前缀, 照常解析 */
        any = true;
        if (t.empty()) break;
    }
    return any && t.empty();
}

/* 扩展名档的取值前面常带着用户写的档位标签 (`扩展名是pdf` / `后缀为视频` / `格式:zip`):
   解析器自己认这些写法, 但胶囊会显示成「扩展名：扩展名是pdf」, 复制/回填也带着那一截
   (2026-10-21 审计)。这里在**存值之前**剥掉句首标签与系词 —— 与文件名档"标签不进值"同一个
   口径; 剥完必须仍解析得动, 否则保留原样 (值为用户所写, 不擅自改写) */
static std::wstring XjsAiStripExtLabel(const std::wstring& v) {
    static const wchar_t* const L[] = {
        L"文件扩展名", L"扩展名", L"后缀名", L"后缀", L"文件格式", L"格式", L"副档名",
        /* `类型是视频` 的 `类型` (2026-10-24 实测: 值里留着标签, 胶囊显示「类型是视频」;
           SQL 侧那张表早就有它, 这里漏了 = 同一句话两种显示) */
        L"文件类型", L"类型", NULL
    };
    for (const wchar_t* const* p = L; *p; p++) {
        const size_t n = wcslen(*p);
        if (v.size() <= n || _wcsnicmp(v.c_str(), *p, n) != 0) continue;
        std::wstring rest = XjsNlTrim(v.substr(n));
        while (!rest.empty() && (rest[0] == L'是' || rest[0] == L'为' || rest[0] == L':' || rest[0] == L'：'))
            rest = XjsNlTrim(rest.substr(1));
        if (!rest.empty() && !XjsNlExtSql("Ext", rest).empty()) return rest;
        return v;
    }
    return v;
}
/* 从最短的尾段开始找 (`视频` / `pdf` / `压缩包`…): 找到后前缀继续解析。
   从 i=0 起 = 取**最长**的可解析后缀, 于是 `我昨天晚上下载的视频` 不会把 `下载的视频` 整段当扩展名 */
/* 候选以"数字 + 尺寸单位"打头 (`10M的文档` / `3.5G视频`): 那是尺寸段不是扩展名 ——
   收下来 `10M的文档` 会被扩展名档读成 `Ext='10m'`, 前缀 `昨天修改的大于` 又被"裸名词
   尾巴"档读出 NAME[大于], 三段连排的句子 (`昨天修改的大于10M的文档`) 整个变成恒空
   (2026-10-23 真实语料实锤)。跳过它, 循环去试更短的真格式词尾 (`的文档`→`文档`),
   前缀 `昨天修改的大于10M` 落回"尾段尺寸"那条正路。`mp4` 不以数字打头, 不受影响 */
/* 数字是**计量语义的宾语** (`评分低于3` 的 3 / `大于100` 的 100 / `数量10` 的 10):
   它属于前面的算子/计量标签, 不是"几个"的起点 —— 各切点档扫到"数字打头的尾段"时
   先过这道闸, 否则一条条件会被撕成两条假的 (2026-10-24 语料:
   `今天打开过的评分低于3的视频` 曾出 ATIME + NAME[评分低于] + CONTAIN[3的视频]) */
bool XjsAiDigitOperandBefore(const std::wstring& s, size_t i) {
    if (i == 0 || i >= s.size()) return false;
    if (!(iswdigit(s[i]) || XjsNlIsCnNum(s[i]))) return false;
    std::wstring pre = XjsNlTrim(s.substr(0, i));
    while (!pre.empty() && pre.back() == L'的') { pre.pop_back(); pre = XjsNlTrim(pre); }
    static const wchar_t* const W[] = {
        L"大于等于", L"小于等于", L"不小于", L"不大于", L"不少于", L"不超过", L"不低于", L"不高于",
        L"大于", L"小于", L"高于", L"低于", L"超过", L"不到", L"多于", L"少于", L"等于", L"不为",
        L"至少", L"最多", L"最少", L"正好", L"恰好", L"以上", L"以下", L"以内", L"之内",
        L"评分", L"分数", L"大小", L"尺寸", L"长度", L"数量", L"个数", L"数目", L"条数", L"项数",
        NULL };
    for (const wchar_t* const* p = W; *p; p++) {
        const size_t n = wcslen(*p);
        if (pre.size() >= n && pre.compare(pre.size() - n, n, *p) == 0) return true;
    }
    return false;
}
/* 切点右边的首字是**数量接续** (`一百来个文档` 切成 `一|百来个文档` / `差不多五|十张图片`):
   那说明头上的"数字"是计数短语的前半截, 不是字节数 —— 让整句走裸计数/整句尺寸那条路
   (2026-10-24 语料: `一百来个文档` 曾出 SIZE[一] + 包含[百来个文档] 两颗) */
bool XjsAiCountContinuationAfter(const std::wstring& s, size_t i) {
    if (i == 0 || i >= s.size()) return false;
    const wchar_t pc = s[i - 1];
    if (!(iswdigit(pc) || XjsNlIsCnNum(pc))) return false;
    static const wchar_t C0[] = L"百千万亿十来几多个张条份首本部名位篇项页枚颗批堆双套半";
    for (const wchar_t* p = C0; *p; p++) if (s[i] == *p) return true;
    return false;
}
/* 切点左半边是不是**纯计数短语** (`一百来个` / `快一百个` / `差不多五十张` = "约 N 个"):
   是数字(可带约数词)+量级/量词语气字拼的, 不是字节数也不是独立条件 ——
   尺寸头/尺寸尾/扩展名尾三个切点先过这道闸, 让整句走裸计数 (2026-10-24 语料:
   `一百来个文档` 曾出 SIZE[一百来个]+EXT[文档] / SIZE[一]+CONTAIN[百来个文档]) */
bool XjsAiPureCountHead(const std::wstring& h0) {
    std::wstring h = XjsNlTrim(h0);
    static const wchar_t C0[] = L"百千万亿十来几多个张条份首本部名位篇项页枚颗批堆双套";
    bool hadNum = false;
    for (;;) {
        while (!h.empty()) {
            const wchar_t c = h.back();
            if (iswdigit(c) || XjsNlIsCnNum(c)) { h.pop_back(); hadNum = true; continue; }
            bool vague = false;
            for (const wchar_t* p = C0; *p; p++) if (c == *p) { vague = true; break; }
            if (!vague) break;
            h.pop_back();
        }
        static const wchar_t* const APX[] = { L"差不多", L"将近", L"大概", L"大约", L"快", L"约", NULL };
        bool cut = false;
        for (const wchar_t* const* p = APX; *p; p++) {
            const size_t n = wcslen(*p);
            if (h.size() >= n && h.compare(h.size() - n, n, *p) == 0) { h.resize(h.size() - n); cut = true; break; }
        }
        if (!cut) break;
    }
    return hadNum && h.empty();
}
/* 切点右边的首字是**时间单位** (`10月1号到8号` 切成 `10|月…`): 那是日期被腰斩,
   左边的数字是月/日号不是字节数 —— 让整句走时间档 (2026-10-24 语料:
   `10月1号到8号的图片` 曾出 SIZE[10] + 时间[月1号到8号] — 后者用"当前月"补位,
   十月碰巧对、十一月就静默错档) */
bool XjsAiTimeUnitAfter(const std::wstring& s, size_t i) {
    if (i == 0 || i >= s.size()) return false;
    if (!(iswdigit(s[i - 1]) || XjsNlIsCnNum(s[i - 1]))) return false;
    static const wchar_t C0[] = L"月日号年点时秒周季";
    for (const wchar_t* p = C0; *p; p++) if (s[i] == *p) return true;
    return false;
}
static bool XjsAiSizeNumHead(const std::wstring& t) {
    size_t i = 0;
    if (i < t.size() && t[i] == L'.') i++;            /* `.5G视频` 形 */
    const size_t d0 = i;
    while (i < t.size() && (iswdigit(t[i]) || t[i] == L'.')) i++;   /* `3.5G` 小数点连着消费 */
    if (i == d0 || i >= t.size()) return false;
    static const wchar_t* const U[] = {
        L"kb", L"mb", L"gb", L"tb", L"pb", L"兆", L"字节", NULL
    };
    for (const wchar_t* const* p = U; *p; p++) {
        const size_t n = wcslen(*p);
        if (t.size() >= i + n && _wcsnicmp(t.c_str() + i, *p, n) == 0) return true;
    }
    const wchar_t c = (wchar_t)towlower(t[i]);
    return c == L'k' || c == L'm' || c == L'g' || c == L't' || c == L'p' || c == L'b';
}
/* `有X的<文件类>` (`有第二版的文件` / `含有报告的文件` / `带有附件的邮件` / `含有'2024'的文件`):
   无方位主语的 `有X` 在这里说的是"名字里带 X", 不是"文件夹里有 X 个子项" ——
   落进包含档会把 X 数到文件头上, 再被尾段 EXT 的 `IsDir = 0` 打对台 = 恒空
   (2026-10-24 语料: `有第二版的文件` 曾出 CONTAIN{第二版} + IsDir=0, 一条结果都不剩)。
   收成名称条件; 目录类尾 (`有视频的文件夹`) 不归这里, 仍走包含。
   A = `有` 前面的前缀条件 (`昨天下载的有报告的文件` 的 `昨天下载的`) */
/* 常见 `有X` 词形里的 有 不当"有/包含"标记用 (表在文件头 XJS_AI_CONTAIN_MARK 之后, 与包含档共用):
   HaveNameTail 与包含档标记词扫描共用这一张 (表只此一份, 别各抄一遍) */
bool XjsAiTryHaveNameTail(const std::wstring& pre0, const XjsNlAiCond& ext,
                                 std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    std::wstring pre = XjsNlTrim(pre0);
    while (!pre.empty() && pre.back() == L'的') { pre.pop_back(); pre = XjsNlTrim(pre); }
    /* 尾上是外层**目录** (`有视频的文件夹`) = 真包含, 不归这里 */
    {
        size_t ts = 0;
        int td = -1;
        if (XjsNlTypeTail(ext.value, &ts, &td) && td == 1) return false;
    }
    static const wchar_t* const HV[] = { L"含有", L"带有", L"带着", L"包含", L"有", L"含", L"带", L"带副本", NULL };
    /* 裸 `有` 撞词首的护栏: `昨天下载的有限公司章程的pdf` 的 有 属于 `有限公司` ——
       rfind 切走就把名词砍头成 NAME[限公司章程] (2026-10-24 审计)。词首表与包含档共用 */
    /* `带副本` 整串就是"带着副本"的标记 (副本 = X 本身, 没有独立的 X 段): 照 `有副本` 读 */
    if (pre == L"带副本") return XjsAiTryHaveNameTail(L"有副本", ext, out, cx);
    for (const wchar_t* const* h = HV; *h; h++) {
        const size_t hn = wcslen(*h);
        const size_t at = pre.rfind(*h);
        if (at == std::wstring::npos) continue;
        if (hn == 1 && (*h)[0] == L'有') {
            bool wordHead = false;
            for (const wchar_t* const* q = XJS_AI_HAVE_WORD; *q; q++)
                if (pre.compare(at, wcslen(*q), *q) == 0) { wordHead = true; break; }
            if (wordHead) continue;
        }
        /* 裸 `含` 只认打头 (`含报告的文件`) 或前面是否定字 (`不含报告`) —— rfind 会命中
           `包含/不包含` 中段的 `含`, 把 `内容包含TODO但不包含FIXME` 切成垃圾三颗
           (2026-10-25 矩阵回归实锤); 那些形状由标签路径/取反闸自己接 */
        if (hn == 1 && (*h)[0] == L'含' && at > 0 &&
            pre[at - 1] != L'不' && pre[at - 1] != L'没') continue;
        std::wstring A = XjsNlTrim(pre.substr(0, at));
        std::wstring X = XjsNlTrim(pre.substr(at + hn));
        if (X.empty() || X == L"的" || X == L"了" || X == L"些") continue;
        if (X.find(L'的') != std::wstring::npos) continue;
        /* 引号包着的 (`含有'2024'的文件`) = 用户点名要搜这段字, 照收;
           X 是**格式分组词/已知扩展名** (`带字幕的电影` / `带MP3的音乐`) = 引擎有格式维,
           收成名字会静默换义, 照旧红字 —— 与 `带GPS的照片` (无此维) 同一条口径。
           裸 ASCII 非格式词 (`带todo的文件`) 是名字关键词, 收成名字 —— 旧判据用
           XjsNlExtSql 非空当"是格式", BarePart 连 `todo` 这种非标准扩展都收, 名字读法
           被整个堵死, `包含todo的文件` 被推进包含档+外层 IsDir=0 的恒空组合 (2026-10-25 实锤) */
        const bool hadQuote = X.find(L'"') != std::wstring::npos || X.find(L'\'') != std::wstring::npos ||
                              X.find(L'“') != std::wstring::npos || X.find(L'‘') != std::wstring::npos;
        if (!hadQuote && XjsNlExtKnownFormat(X)) return false;   /* 格式维词 = 不是"名字含X"形状, 换别的标记只会切出更怪的 (见下) */
        /* X 自己就是标记词 (`含有mp4` 的 `含` 项切出 X=`有`): 那是更早的标记没接住的残渣,
           收成名字 = NAME[有] 垃圾; 整体放弃 (2026-10-25 实锤) */
        bool xIsMarker = false;
        for (const wchar_t* const* q = HV; *q; q++)
            if (_wcsicmp(X.c_str(), *q) == 0) { xIsMarker = true; break; }
        if (xIsMarker) return false;
        XjsAiStripQuoteDe(X);
        XjsAiStripCountTailSpec(X);                       /* `包含合同两个字` 的计量说明剥掉留词本体 */
        if (X.empty()) continue;
        if (XjsNlContainCountOnly(X)) continue;          /* `有三个视频的文件` 不由这里猜 */
        /* X 自己是**扩展名标签形** (`有扩展名.e的文件` / `有后缀.txt的`): 那是扩展名档的
           标记词说法, 收成名字会把 `扩展名.e` 变成名字正则 (2026-10-24 矩阵回归实锤) */
        {
            static const wchar_t* const XL[] = {
                L"扩展名", L"后缀名", L"后缀", L"文件格式", L"格式", L"副档名", NULL };
            bool isLbl = false;
            for (const wchar_t* const* q = XL; *q; q++) {
                const size_t qn = wcslen(*q);
                if (X.compare(0, qn, *q) == 0) { isLbl = true; break; }
            }
            if (isLbl) continue;
        }
        if (X.size() >= 2 && X.compare(X.size() - 2, 2, L"属性") == 0) continue;  /* 属性档 */
        /* 尾上是 `字样/字眼` (`有"作废"字样的文件`): 用户在说**内容**里有这个字样,
           不是名字 —— 收成名字会出 `作废"字样` 这种脏值 (2026-10-24 矩阵回归实锤),
           与包含档的假主体闸同一条口径, 照旧红字 */
        {
            static const wchar_t* const WORDING[] = { L"字样", L"字眼", NULL };
            bool wording = false;
            for (const wchar_t* const* q = WORDING; *q; q++) {
                const size_t wn = wcslen(*q);
                if (X.size() >= wn && X.compare(X.size() - wn, wn, *q) == 0) { wording = true; break; }
            }
            if (wording) continue;
        }
        {
            std::wstring dim;
            if (XjsNlAiNoDimName(X, &dim)) continue;     /* `有密码的压缩包` 保持无此维红字 */
        }
        /* `没有附件的文档` / `上个月没有附件的邮件`: `没` 是系词 `有` 前的否定 = 有X 的
           反形 → 名称那颗翻成前瞻取反 (与 `文件名不含数字` 同形状, 2026-10-24 语料)。
           `不含报告的文档` 同形 (`含` 进 HV 表后 A=`不`): `没/不` 都是 COP 前的否定,
           一起翻 (2026-10-25 语料 —— `不含报告的文档` 曾整句红字而 `没有报告的文档` 绿)。
           `水印` 这类无此维词在上面那道闸照旧拦 (反形也表达不了库里没有的维) */
        bool negA = false;
        if (!A.empty() && (A.back() == L'没' || A.back() == L'不')) {
            A.pop_back(); A = XjsNlTrim(A); negA = true;
        }
        /* 否定钩只在尾类型词**干净**时接: `没有视频的文件夹或没有图片的文件夹` 的
           错误切点会把 `文件夹或没有图片` 当外层尾词 —— 尾词里还挂着虚词 = 这一刀
           切在复合句中间, 不认 (原样红字) */
        if (negA && (ext.value.find(L'或') != std::wstring::npos ||
                     ext.value.find(L'和') != std::wstring::npos ||
                     ext.value.find(L"、") != std::wstring::npos ||
                     ext.value.find(L"没有") != std::wstring::npos))
            continue;
        std::vector<XjsNlAiCond> pc;
        if (!A.empty()) {
            if (!XjsAiParseClause(A, &pc, cx.Next()) || pc.empty()) continue;
            bool bad = false;
            for (const auto& c : pc)
                if (c.dim == XQD_CONTAIN || c.dim == XQD_STAT || c.dim == XQD_SORT) { bad = true; break; }
            if (bad) continue;
        }
        for (const auto& c : pc) XjsAiPush(out, c);
        XjsNlAiCond nc;
        nc.dim = XQD_NAME;
        const std::wstring xRe = XjsAiLitEsc(X);        /* `有X的文档` 的 X 是子项名字的字面量 */
        nc.value = negA ? XjsAiNegateRe(xRe) : xRe;
        nc.pin = XMODE_REGEX;
        XjsAiPush(out, nc);
        XjsAiPush(out, ext);
        return true;
    }
    return false;
}
bool XjsAiTryExtTail(const std::wstring& s, std::wstring* prefix, XjsNlAiCond* out,
                            size_t start, size_t* tailAt) {
    for (size_t i = start; i <= s.size(); i++) {
        std::wstring tail = XjsNlTrim(s.substr(i));
        if (tail.empty() || XjsAiStartsJoin(tail)) continue;
        if (XjsAiSizeNumHead(tail)) continue;    /* `10M的文档` 的 `10M` 是尺寸, 不是扩展名 10m */
        /* 前缀是**纯计数短语** (`一百来个文档` 切成 `一百|来个文档`): 那是"约一百个",
           剩下的 `来个文档` 会被扩展名档当"文档组"接走 = 假条件
           (2026-10-24 语料实锤)。`mp4` / `大于100M` / `2026年` 带着字母单位年号, 不算 */
        {
            std::wstring preProbe = XjsNlTrim(s.substr(0, i));
            while (!preProbe.empty() && preProbe.back() == L'的') { preProbe.pop_back(); preProbe = XjsNlTrim(preProbe); }
            if (i > 0 && XjsAiPureCountHead(preProbe)) continue;
        }
        /* 尾上挂 `的` = 这是**修饰语** (`没有视频的` / `大于100M的`), 不是扩展名取值;
           收下来会生成一颗假的排除式 (2026-10-21 第六轮实锤) */
        if (tail.back() == L'的') continue;
        /* 尾段里带**引号** (`含有'2024'的文件` 整段被当扩展名: 分词剥引号把 `2024` 读成
           扩展名) —— 引号是"搜这段字"的字面量语义, 不是格式词 (2026-10-24 语料实锤) */
        if (tail.find(L'"') != std::wstring::npos || tail.find(L'\'') != std::wstring::npos ||
            tail.find(L'“') != std::wstring::npos || tail.find(L'‘') != std::wstring::npos ||
            tail.find(L'「') != std::wstring::npos) continue;
        /* 开头的 `的` 属于**前缀** (`30秒的视频` 从 `的视频` 切 = 前缀剩 `30秒` + 扩展名 `的视频`):
           这一刀不许成立, 让循环去试更短的后缀 —— 否则前缀被剥成裸相对量, 时长说法静默变成时间窗 */
        if (tail[0] == L'的') continue;
        if (XjsAiPureQuant(tail)) continue;       /* `每一个` 的 `1=1` 不是格式 */
        if (XjsAiBareDecimalTail(tail)) continue; /* `.5` 是小数的碎片, 不是扩展名 */
        if (XjsAiMidAsciiWord(s, i)) continue;    /* mp4 不许切成 mp + 4 (2026-10-20 实锤) */
        if (XjsNlExtSql("Ext", tail).empty()) continue;
        if (XjsAiExtNoop(tail, XjsNlExtSql("Ext", tail))) continue;   /* `每一个`/`一个` 的 1=1 */
        /* 尾段是**裸 [a-z0-9] 且不是已知格式** (`含有todo的文件` 的 `todo`): BarePart 什么
           小写串都收, 切给扩展名就把前缀撕成 `含有` + `todo` (出 NAME[有] 这种垃圾) ——
           交回前缀整体当名字关键词读; 非标准扩展名请带点写 (`.todo`) (2026-10-25 实锤) */
        {
            bool bareLower = true;
            for (wchar_t ch : tail)
                if (!((ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9'))) { bareLower = false; break; }
            if (bareLower && !XjsNlExtKnownFormat(tail)) continue;
        }
        /* 前缀是日期片段 (`2026年2月`) 而尾段是裸数字 (`29`) = 日期少写了"日", 不猜成"扩展名 29"
           (2026-10-21 穷举: 非法日期会变成 时间 + 扩展名 两颗) */
        if (XjsAiDateFragBareTail(XjsNlTrim(s.substr(0, i)), tail)) continue;   /* 日期残渣不当扩展名 */
        std::wstring pre = XjsNlTrim(s.substr(0, i));
        /* 单字中文组词的**词边界闸** (`说明书` 劈成 `说明`+`书(电子书组)`): 尾段是单个中文字
           的格式组词、前面又紧贴中文 (`说明`) 时, 那是一个名词的后半截, 不是格式词 ——
           劈开就是 NAME[说明]+EXT[书] 两条谁也对不上的条件 (2026-10-24 语料实锤;
           `片` 进视频组的顾虑同源)。前缀尾字是助词/边界 (`打印的书` 的 `的`) 不算劈词 */
        if (tail.size() == 1 && tail[0] >= 0x80 && !pre.empty()) {
            const wchar_t pc = pre.back();
            const bool boundary = pc == L'的' || pc == L'了' || pc == L'过' || pc == L'里' ||
                                  pc == L'中' || pc == L'上' || pc == L'下' || pc == L'和' ||
                                  pc == L'与' || pc == L'及' || pc == L'或' || pc == L'、';
            if (pc >= 0x80 && !boundary) continue;
        }
        /* 扩展名解析器会剥掉前导修饰语 (`的视频` 里的"的"), 但那些字属于**前缀**: 让它们跟着
           扩展名走, 前缀就丢掉"的" (`我昨天晚上下载`), 胶囊也显示成 `的视频`。前缀非空时把明确的
           修饰虚词回退给前缀; 回退后 tail 必须仍能解析, 否则继续找更短的尾段 */
        if (!pre.empty()) {
            static const wchar_t* const LEAD[] = {
                L"这些", L"那些", L"这种", L"那种", L"这类", L"之类", L"的", L"是", L"为", NULL
            };
            for (;;) {
                bool cut = false;
                for (const wchar_t* const* p = LEAD; *p; p++) {
                    const size_t n = wcslen(*p);
                    if (tail.size() >= n && _wcsnicmp(tail.c_str(), *p, n) == 0) {
                        pre = XjsNlTrim(pre + tail.substr(0, n));
                        tail = XjsNlTrim(tail.substr(n));
                        cut = true;
                        break;
                    }
                }
                if (!cut) break;
            }
            if (tail.empty() || tail.back() == L'的' || XjsAiPureQuant(tail) ||
                XjsNlExtSql("Ext", tail).empty() ||
                XjsAiExtNoop(tail, XjsNlExtSql("Ext", tail))) continue;
        }
        /* 纯无操作修饰词前缀 (`4K视频` / `无损视频` / `蓝光视频`) 与画质/分辨率写法
           (`1080p的视频` / `2K影片`): 丢掉前缀, 只留格式条件 */
        if (!pre.empty() && (XjsAiNoopPrefixOnly(pre) || XjsAiResModPrefix(pre, tail))) pre.clear();
        *tailAt = i;
        *prefix = pre;
        out->dim = XQD_EXT;
        {
            std::wstring val = XjsAiStripExtLabel(tail);
            /* 整串交进来、ext 档把前面的修饰当标签剥掉 (`微信收到的文件` → 值只剩 `文件`):
               剥掉的那截是**用户说的另一件事**, 不许因为前缀为空就整句吞掉 —— 那样
               `微信收到的文件` 静默变成 `扩展名:文件` (前缀消失, 词典认领也轮不到;
               2026-11-04 复查实锤)。把它还给 prefix, 交给 ⑫ 的前缀解析与词典认领去证明它成立;
               证明不了 = 这一刀接不住, 照旧往上抛 (红字比静默吞词诚实) */
            if (pre.empty() && !val.empty() && val.size() < tail.size() &&
                tail.compare(tail.size() - val.size(), val.size(), val) == 0) {
                /* 剥掉的若是**扩展名标签本身** (`扩展名是pdf` / `类型是视频` / `后缀为jpg`),
                   那是取值的一部分, 不是"用户说的另一件事" —— 照旧整句成交, 不回填 */
                const std::wstring cut = XjsNlTrim(tail.substr(0, tail.size() - val.size()));
                static const wchar_t* const EL[] = {
                    L"文件扩展名", L"扩展名", L"后缀名", L"后缀", L"文件格式", L"格式", L"副档名",
                    L"文件类型", L"类型", NULL };
                bool pureLabel = false;
                for (const wchar_t* const* p = EL; *p && !pureLabel; p++) {
                    const size_t n = wcslen(*p);
                    if (cut.size() < n || _wcsnicmp(cut.c_str(), *p, n) != 0) continue;
                    std::wstring r = XjsNlTrim(cut.substr(n));
                    while (!r.empty() && (r[0] == L'是' || r[0] == L'为' || r[0] == L':' || r[0] == L'：'))
                        r = XjsNlTrim(r.substr(1));
                    if (r.empty()) pureLabel = true;
                }
                if (!pureLabel) *prefix = cut;
            }
            /* 值尾挂 `的+类型词` (`扩展名是tar.gz的文件`): 类型词是外层对象不是取值 ——
               SQL 侧分词本就把它剥了, 值里留着胶囊显示脏 (2026-10-24 语料) */
            const size_t de = val.rfind(L'的');
            if (de != std::wstring::npos && de > 0) {
                int td = -1;
                const std::wstring head = XjsNlTrim(val.substr(0, de));
                const std::wstring tw = XjsNlTrim(val.substr(de + 1));
                if (!head.empty() && !tw.empty() && XjsNlTypeExpr(tw, &td) &&
                    !XjsNlExtSql("Ext", head).empty())
                    val = head;
            }
            out->value = val;
        }
        out->pin = -1;
        return true;
    }
    return false;
}

/* 去重: 同档同值同匹配方式只留一条 (一个子句里重复说同一件事时, 链上不叠两颗)。
   **逗号/分号是条件分隔 (AND), 两颗正选 EXT 不再合并成一颗 OR** (2026-10-21 用户口径,
   推翻 2026-10-20 的临时合并): `视频,文档` = 两颗 `@扩展名:`; 要并集请写在同一个值里
   (`视频或文档` / `视频、文档` / `视频+文档`)。 */
void XjsAiPush(std::vector<XjsNlAiCond>* out, const XjsNlAiCond& c) {
    XjsNlAiCond v = c;
    /* 包含/统计两档的值是**说法原文**, 内层解析器按它再拆一次。片段 (⑫ 前缀递归、尾段拆出来的
       半句) 绕开链路入口那一次剥壳时, 客套/语气尾会跟着钻进值 (`五一的压缩包呢` 的 `呢`、
       `帮我翻翻五一的视频啦` 的 `啦`) —— 多这几个字内层就拆不出条件 = 恒空假条件
       (2026-11-03 十万句精度侧)。用的是**同一张**句尾祈使/客套表, 剥空则原样留着。 */
    if ((v.dim == XQD_CONTAIN || v.dim == XQD_STAT) && !v.value.empty()) {
        /* 便宜闸：值里连一个"客套/语气尾的收尾字"都没有就不可能剥掉什么。NormTailImp 内部是
           一百多个尾词 × 循环，而失败支会为重试反复 Push —— 少了这一道闸，十万句里两句
           `…全翻出来顺便按时间倒序排一下哈` 由 读不懂 变成 超预算 (2026-11-03 A/B 实锤，
           铁律12：新增超时算回归)。漏判的代价 = 维持本轮之前的行为，不改语义。 */
        static const wchar_t* const ENDHINT =
            L"了我呢吧哦哈啦嘛呗哟咯嘞么呀啊看谢托烦排统计多少些哪什便底顶来出趟遍次序先后里面可不行成好";
        bool hint = false;
        for (wchar_t ch : v.value)
            if (wcschr(ENDHINT, ch)) { hint = true; break; }
        if (hint) {
            const std::wstring clean = XjsAiNormTailImp(v.value);
            if (!clean.empty()) v.value = clean;
        }
    }
    for (auto& e : *out) {
        if (e.dim != v.dim || e.pin != v.pin || e.target != v.target) continue;
        if (e.value == v.value) {
            /* 同一颗统计条件的方向可以是**另一截说的** (`统计文件,按最少的排序`): 去重不许把
               后写的方向丢掉 —— 说了话的那一句盖过没说的那一句 */
            if (v.dim == XQD_STAT && v.sortDir != -2) e.sortDir = v.sortDir;
            return;
        }
        /* 逗号/分号是**条件分隔** (AND), 两个格式词各是一颗, 不在这里并成 OR
           (2026-10-21 用户口径: `视频,文档` = 两颗扩展名条件; 并集写 `视频或文档`/`视频、文档`) */
    }
    out->push_back(v);
}

