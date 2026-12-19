#include "xjs_nl_crt.h"
/* xjs_nl_ai_stat.cpp — @一句话拆句器的统计档认领（自 xjs_nl_ai.cpp 拆分，契约见 xjs_nl.h） */
#include "xjs_nl_ai_int.h"

/* ==================== 统计 (`@统计:`) ==================== */
/* 2026-10-22 用户口径"增加一个胶囊统计…包含不要做统计以及排序,包含只做包含计算, 统计就只做统计和排序":
   这一档吃的是**包含那套内层短语** (共用 XjsAiContainPhraseOk 与宿主的 XjsContainLuaBuild), 差别只有两件
   —— ① 每个主体各建一个统计列 (宿主做的事, 这里只交回值); ② 这句话有没有说"往哪边排"决定要不要标
   `排序字段`。值里写了显式个数 (`3个视频`) = 这一档编不了, 交回包含那条路。 */
/* 句首的统计动词 (剥掉后剩下的才是"数什么")。**刻意不收裸 `数量`/`个数`** ——
   `数量大于100的文件夹` 里那两个字段是包含档计数标签的一部分, 剥了就静默丢掉下界 */
bool XjsAiStatVerbHead(std::wstring* t) {
    static const wchar_t* const V[] = {
        L"数量统计", L"统计一下", L"统计下", L"统计", L"计数", L"数一下", L"数一数", L"数出",
        L"数数", L"算一下", L"算出", L"汇总", NULL
    };
    for (const wchar_t* const* p = V; *p; p++) {
        const size_t n = wcslen(*p);
        if (t->size() <= n || t->compare(0, n, *p) != 0) continue;
        std::wstring rest = XjsNlTrim(t->substr(n));
        if (rest.empty()) continue;                       /* 光杆一个动词 = 没说数什么 */
        while (!rest.empty() && (rest[0] == L':' || rest[0] == L'：' || rest[0] == L'是' ||
                                 rest[0] == L'为' || rest[0] == L'了'))
            rest = XjsNlTrim(rest.substr(1));
        if (rest.empty()) continue;
        *t = rest;
        return true;
    }
    return false;
}
/* 尾上的"最高级" (`文件最多` / `数量最少`) → 排序方向并把它摘掉 (回 -2 = 尾上没有)。
   只收 最多/最少 一族: 大/小/新/旧 是大小与时间档自己的说法, 在这里认领会把 `最大的文件夹`
   那类句子抢成统计 */
static int XjsAiStatSuperTail(std::wstring* t) {
    static const struct { const wchar_t* w; int dir; } D[] = {
        { L"数量最多", 0 }, { L"个数最多", 0 }, { L"数量最少", 1 }, { L"个数最少", 1 },
        { L"最多", 0 }, { L"最少", 1 }, { NULL, -2 }
    };
    for (const auto* p = D; p->w; p++) {
        std::wstring s = *t;
        if (!s.empty() && s.back() == L'的') s.pop_back();          /* `最多的` 先剥尾"的" */
        const size_t sn = wcslen(p->w);
        if (s.size() < sn || s.compare(s.size() - sn, sn, p->w) != 0) continue;
        const std::wstring head = XjsNlTrim(s.substr(0, s.size() - sn));
        if (head.empty()) return -2;                                /* 整串就是"最多" = 没说数什么 */
        *t = head;
        return p->dir;
    }
    return -2;
}
/* 统计档的取值 = 包含那套内层短语, 但**每段都不许写个数/否定** (cmp 必须全 0):
   `3个视频` 那种"要有几个"是包含的活, 这里收下只会静默把阈值丢掉 (两颗的分工不能糊) */
static bool XjsAiStatValueOk(const std::wstring& v, std::wstring* norm, const XjsAiCtx& cx) {
    if (!XjsAiContainPhraseOk(v, norm, cx, false)) return false;
    std::vector<XjsNlContainPart> parts;
    if (!XjsNlContainParts(*norm, &parts) || parts.empty()) return false;
    for (const auto& p : parts) if (p.cmp != 0) return false;
    return true;
}
/* 主体**前面**的最高级 (`最多文件` = 文件数最多): 与尾置那一份同一族说法, 同样只收 最多/最少。
   紧跟数字的 (`最多3个文件` / `最少两个视频`) **不剥** —— 那是"至多/至少 N 个"的前置算子, 归 `@包含:`,
   剥了就把上界静默丢掉。剥完允许挂一个 `的` (`最多的文件夹` 那一族仍要留下主体, 见调用方的空值判据) */
static int XjsAiStatSuperHead(std::wstring* t) {
    static const struct { const wchar_t* w; int dir; } D[] = {
        { L"数量最多", 0 }, { L"个数最多", 0 }, { L"数量最少", 1 }, { L"个数最少", 1 },
        { L"最多", 0 }, { L"最少", 1 }, { NULL, -2 }
    };
    for (const auto* p = D; p->w; p++) {
        const size_t n = wcslen(p->w);
        if (t->size() <= n || t->compare(0, n, p->w) != 0) continue;
        std::wstring rest = XjsNlTrim(t->substr(n));
        if (!rest.empty() && rest[0] == L'的') rest = XjsNlTrim(rest.substr(1));
        if (rest.empty()) return -2;                       /* 光杆"最多" = 没说数什么 */
        if (iswdigit(rest[0]) || XjsNlIsCnNum(rest[0])) return -2;   /* 前置算子 + 个数: 交回包含 */
        *t = rest;
        return p->dir;
    }
    return -2;
}
/* 前置: 盘符前缀那一刀 (定义在路径一节) —— 统计颗也要用它:
   `统计D盘的文件夹里有多少视频` 以"统计"开头, ⑨b 的盘符前缀路看不到 (它验的 head 是"统计D盘") */
bool XjsAiTakeDiskHead(const std::wstring& s, size_t from, std::wstring* disk,
                              std::wstring* rest, size_t* next, bool* exclusive = NULL);
/* `<容器>的文件数` (`统计文件夹的文件数` / `统计每个文件夹的文件数`): "文件数"这个标签
   **自带主体"文件"**, 剩下那截是容器 (外层目录), 与 `文件最多的文件夹` 同一颗 ——
   STAT{文件} + 容器条件。`桌面的文件数` 的容器是路径。真 = 已按此形状改写 */
static bool XjsAiStatFileCountTail(std::wstring* t, std::wstring* extValue, std::wstring* pathValue) {
    std::wstring w = XjsNlTrim(*t);
    static const wchar_t* const LBL[] = { L"的文件数", L"文件数", NULL };
    bool hit = false;
    for (const wchar_t* const* p = LBL; *p && !hit; p++) {
        const size_t n = wcslen(*p);
        if (w.size() >= n && w.compare(w.size() - n, n, *p) == 0) { w.resize(w.size() - n); hit = true; }
    }
    if (!hit) return false;
    w = XjsNlTrim(w);
    /* 方位尾壳: 两字组合先剥 (里面/之中/之内/里边/里头), 再剥单字 的/里/中/内。
       **单字 `面` 不剥** —— `桌面` 是规范名表里唯一以 面 收尾的词, 剥了就成 `桌`,
       注释自己点名的 `桌面的文件数` 在下面 SysFolderIsCanon 那一步永远接不住
       (2026-11-06 审计); `X里面` 形由两字组合覆盖 */
    while (!w.empty()) {
        bool cut = false;
        static const wchar_t* const SH[] = { L"里面", L"之中", L"之内", L"里边", L"里头", NULL };
        for (const wchar_t* const* q = SH; *q; q++) {
            const size_t n = wcslen(*q);
            if (w.size() > n && w.compare(w.size() - n, n, *q) == 0) { w.resize(w.size() - n); cut = true; break; }
        }
        if (!cut) {
            const wchar_t b = w.back();
            if (b == L'的' || b == L'里' || b == L'中' || b == L'内') { w.pop_back(); cut = true; }
        }
        if (!cut) break;
        w = XjsNlTrim(w);
    }
    /* 容器上的量词/范围 (`每个文件夹` / `所有目录`): 与目录内容档同一份归一 */
    XjsAiNormFolderHead(&w);
    *t = L"文件";
    extValue->clear();
    pathValue->clear();
    if (w.empty()) return true;                            /* `统计文件数` = 数文件本身 */
    int td = -1;
    if (XjsNlTypeExpr(w, &td)) { *extValue = w; return true; }
    if (XjsNlSysFolderIsCanon(w)) { *pathValue = w; return true; }   /* `桌面的文件数` */
    XjsNlAiCond pc;
    if (XjsAiTryPath(w, &pc)) { *pathValue = pc.value; return true; }
    return false;
}
/* 前导主语 + 最高级 (`文件夹里文件最多的` = 文件数最多的文件夹): 统计档原本只认
   `文件最多的文件夹` 那一形 (最高级在主体前), 口语把容器说在前头时整句红字
   (2026-10-24 语料)。真 = 已剥出 (容器, 主体, 方向) */
static bool XjsAiStatLeadSubjSuper(const std::wstring& t, std::wstring* subj, std::wstring* extValue, int* dir) {
    static const wchar_t* const SEP[] = { L"里面", L"之中", L"里头", L"里", L"中", NULL };
    for (const wchar_t* const* sp = SEP; *sp; sp++) {
        const size_t sn = wcslen(*sp);
        size_t at = t.rfind(*sp);
        for (; at != std::wstring::npos && at > 0; at = (at > sn) ? t.rfind(*sp, at - 1) : std::wstring::npos) {
            const std::wstring left = XjsNlTrim(t.substr(0, at));
            const std::wstring right = XjsNlTrim(t.substr(at + sn));
            if (left.empty() || right.empty()) continue;
            int ld = -1;
            if (!XjsNlTypeExpr(left, &ld) || ld != 1) continue;     /* 左边得真是容器目录词 */
            std::wstring body = right;
            int d = -2;
            static const struct { const wchar_t* w; int dir; } D[] = {
                { L"最多", 0 }, { L"最少", 1 }, { NULL, -2 } };
            for (const auto* p = D; p->w; p++) {
                const size_t pn = wcslen(p->w);
                std::wstring s2 = body;
                if (!s2.empty() && s2.back() == L'的') s2.pop_back();
                if (s2.size() > pn && s2.compare(s2.size() - pn, pn, p->w) == 0) {
                    d = p->dir;
                    body = XjsNlTrim(s2.substr(0, s2.size() - pn));
                    break;
                }
            }
            if (d == -2 || body.empty()) continue;
            int td = -1;
            if (!XjsNlTypeExpr(body, &td) && XjsNlExtSql("Ext", body).empty()) continue;
            *subj = body;
            *extValue = left;
            *dir = d;
            return true;
        }
    }
    return false;
}
/* 主语/方位层剥完**正好露出疑问量词** (`这个文件夹有多少视频` → 数什么 = `视频`): 真 = 这句在问数量。
   先过包含档那层唯一入口剥主语 (不抄第二张表), 再认串首的 `多少`。两道都过才认领,
   免得每句普通话都白跑一遍包含档解析 */
static bool XjsAiStatAskPeel(std::wstring* t, const XjsAiCtx& cx) {
    XjsNlAiCond mc;
    if (!XjsAiTryContain(*t, &mc, cx)) return false;
    std::wstring v = XjsNlTrim(mc.value);
    if (!XjsNlContainTakeAsk(&v)) return false;
    *t = v;
    return true;
}
/* 总大小/占用空间 + 最大/最小 + 文件夹/目录 (`总大小最大的文件夹` / `文件夹的总大小最大`):
   外层要的是**按目录汇总 Size 的统计列**，不是"目录这一行的 Size"（引擎里目录 Size 通常为 0）。
   值统一成 `文件总大小`，与 `统计文件总大小` 同一颗 STAT；目录类型仍走 EXT 让位那一套。 */
static bool XjsAiStatTotalSizeSuper(const std::wstring& raw, std::wstring* value,
                                    std::wstring* extValue, int* dir) {
    const std::wstring t = XjsNlTrim(raw);
    static const wchar_t* const SUBJ[] = { L"总大小", L"总占用", L"占用空间", L"总空间", NULL };
    static const wchar_t* const SUP[] = { L"最大", L"最多", L"最小", L"最少", NULL };
    static const wchar_t* const DIRS[] = { L"文件夹", L"目录", NULL };
    auto isDir = [](const std::wstring& s) {
        int td = -1;
        return XjsNlTypeExpr(s, &td) && td == 1;
    };
    auto dirOf = [&](const std::wstring& s) {
        for (const wchar_t* const* d = DIRS; *d; d++) if (s == *d) return true;
        return isDir(s);
    };
    /* 前缀形: 总大小 + 最大/最小 + 的? + 文件夹/目录 */
    for (const wchar_t* const* sp = SUBJ; *sp; sp++) {
        const size_t sn = wcslen(*sp);
        if (t.size() <= sn || t.compare(0, sn, *sp) != 0) continue;
        std::wstring r = XjsNlTrim(t.substr(sn));
        if (!r.empty() && (r[0] == L'的' || r[0] == L'是')) r = XjsNlTrim(r.substr(1));
        for (const wchar_t* const* up = SUP; *up; up++) {
            const size_t un = wcslen(*up);
            if (r.size() <= un || r.compare(0, un, *up) != 0) continue;
            std::wstring d = XjsNlTrim(r.substr(un));
            if (!d.empty() && d[0] == L'的') d = XjsNlTrim(d.substr(1));
            if (d.empty() || !dirOf(d)) continue;
            *value = L"文件总大小";
            *extValue = d;
            *dir = ((*up)[0] == L'最' && ((*up)[1] == L'大' || (*up)[1] == L'多')) ? 0 : 1;
            return true;
        }
    }
    /* 后缀形: 文件夹/目录 + 的? + 总大小 + 最大/最小 */
    for (const wchar_t* const* dp = DIRS; *dp; dp++) {
        const size_t dn = wcslen(*dp);
        if (t.size() <= dn || t.compare(0, dn, *dp) != 0) continue;
        std::wstring r = XjsNlTrim(t.substr(dn));
        if (!r.empty() && r[0] == L'的') r = XjsNlTrim(r.substr(1));
        for (const wchar_t* const* sp = SUBJ; *sp; sp++) {
            const size_t sn = wcslen(*sp);
            if (r.size() <= sn || r.compare(0, sn, *sp) != 0) continue;
            std::wstring d = XjsNlTrim(r.substr(sn));
            for (const wchar_t* const* up = SUP; *up; up++) {
                if (d != *up) continue;
                *value = L"文件总大小";
                *extValue = *dp;
                *dir = ((*up)[0] == L'最' && ((*up)[1] == L'大' || (*up)[1] == L'多')) ? 0 : 1;
                return true;
            }
        }
    }
    return false;
}

bool XjsAiTryStat(const std::wstring& raw, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx,
                         bool* blocked) {
    if (blocked) *blocked = false;
    if (cx.depth > 0) return false;          /* 统计自己就是一颗条件, 不接"前缀 + 统计"的递归切分 */
    std::wstring t = XjsNlTrim(XjsNlStripTailPleasure(XjsNlScopeStrip(
                         XjsNlTrim(XjsNlStripLeadPhrase(XjsNlTrim(raw))))));
    if (t.empty()) return false;
    const bool hadVerb = XjsAiStatVerbHead(&t);
    /* 总大小的目录级最高级 (`总大小最大的文件夹`): 在普通"最多/最少"之前认，
       否则会被大小档抢成"目录自身 Size 排序"或整句红字 */
    std::wstring totalValue, totalExt;
    int totalDir = -2;
    if (XjsAiStatTotalSizeSuper(t, &totalValue, &totalExt, &totalDir)) {
        XjsNlAiCond c;
        c.dim = XQD_STAT;
        c.value = totalValue;
        c.pin = -1;
        c.sortDir = totalDir;
        XjsAiPush(out, c);
        if (!totalExt.empty()) {
            XjsNlAiCond e;
            e.dim = XQD_EXT;
            e.value = totalExt;
            e.pin = -1;
            XjsAiPush(out, e);
        }
        return true;
    }
    /* 疑问量词 (`有多少视频` / `有多少视频的文件夹`): 问的就是那个数, 与句首站"统计"同义
       (2026-10-22 用户口径"落统计颗建列")。不认成包含 = `多少` 会被当成子项名字里的两个字,
       编出 `db.match(c, '多少视频')` 一条看着成立、实则换了意思的条件 */
    bool hadAsk = XjsNlContainTakeAsk(&t);
    if (!hadAsk) hadAsk = XjsNlContainTakeAskTail(&t);   /* `视频总共有几个` 的倒装形 (表见 xjs_nl.h) */
    /* 盘符/路径前缀 + 统计 (`统计D盘的文件夹里有多少视频` = 路径(D盘) + 统计(视频)): 前半截是
       "在哪儿数", 后半截那句"有多少"才是触发者。⑨b 那条盘符前缀路接不住这种句子 —— 它验的
       head 是 `统计D盘`, 不是盘符短语 (2026-10-22 用户口径"接上") */
    std::wstring pathValue;
    {
        std::wstring d, r;
        size_t nx = 0;
        if (XjsAiTakeDiskHead(t, 1, &d, &r, &nx)) { pathValue = d; t = r; }
    }
    std::wstring value, extValue;
    int dir = -2;
    /* 触发 ④: 三种没有动词也没有疑问量词的统计形 (2026-10-24 语料补):
       ① `<容器>的文件数` (`文件夹的文件数` / `统计每个文件夹的文件数`) — 标签自带主体"文件";
       ② `<容器>里<主体>最多/最少(的)?` (`文件夹里文件最多的`) — 容器说在前头;
       ③ 尾上挂着数法标签 (`视频的总大小` / `视频总数`) — 只验剥完剩下的主体可数,
          值里**保留标签** (宿主按标签定数法, 与 `统计视频的总大小` 同一形状) */
    bool trig4 = false;
    size_t ts = 0;
    int isDir = 0;
    {
        std::wstring fe, fp2, v4 = t;
        if (XjsAiStatFileCountTail(&v4, &fe, &fp2)) {
            t = v4;
            if (!fe.empty()) extValue = fe;
            if (!fp2.empty()) pathValue = fp2;
            value = t;
            trig4 = true;
        }
    }
    if (!trig4) {
        std::wstring subj, lfe;
        int ldir = -2;
        if (XjsAiStatLeadSubjSuper(t, &subj, &lfe, &ldir)) {
            value = subj;
            extValue = lfe;
            dir = ldir;
            trig4 = true;
        }
    }
    if (!trig4 && !hadVerb && !hadAsk) {
        std::wstring probe = t;
        int k4 = -1;
        if (XjsNlContainTakeLabelTail(&probe, &k4, false) && !probe.empty()) {
            int td4 = -1;
            if (XjsNlTypeExpr(probe, &td4) || !XjsNlExtSql("Ext", probe).empty() ||
                !XjsNlSizeSql("Size", probe).empty()) {
                value = t;
                trig4 = true;
            }
        }
    }
    if (trig4) {
        /* 直落取值/发射 (下面两个分支都不进) */
    } else if (XjsNlTypeTail(t, &ts, &isDir) && ts > 0 && isDir == 1 && t[ts - 1] == L'的') {
        /* `文件最多的文件夹` / `最多文件的文件夹` / `统计一下视频最多的目录`: 尾上的目录类型词是
           **外层对象**, 让位补一颗扩展名 (与包含档的"类型词让位"同一条规矩); 它前面站着最高级
           (前后都算) 才是统计 */
        std::wstring head = XjsNlTrim(t.substr(0, ts - 1));
        extValue = XjsNlTrim(t.substr(ts));
        dir = XjsAiStatSuperTail(&head);
        if (dir == -2) dir = XjsAiStatSuperHead(&head);    /* `最多文件的文件夹` */
        if (dir == -2 && !hadVerb && !hadAsk) return false;  /* 既没说"统计"也没问"多少" = 不是这句 */
        value = head;
    } else {
        if (hadVerb || hadAsk) {
            /* 主语/标记词形状 (`统计文件夹里有视频`): 剥主语这一层交回包含档那份唯一入口 (不抄第二张表),
               剩下的那截才是"数什么"; 它带个数 (`统计…有3个视频`) 会在这一步之后被验形状拦下 = 红字 */
            XjsNlAiCond mc;
            if (XjsAiTryContain(t, &mc, cx)) t = XjsNlTrim(mc.value);
            else {
                /* 那颗不要求句里真站着 `有` 或个数 (`统计文件夹里视频和文档的数量` 省了 `有`):
                   包含档要那个标记是因为"文件夹里视频"是半句话、得猜有没有; 这句已经说了"统计/多少",
                   数出来的集合与"至少 1 个"完全相同, 没有可猜的。只借同一份主语表剥前缀 */
                std::wstring peeled = t;
                if (XjsAiPeelInnerSubj(&peeled)) {
                    peeled = XjsNlTrim(peeled);
                    if (!peeled.empty()) t = peeled;
                }
            }
        } else if (!XjsAiStatAskPeel(&t, cx)) {
            return false;
        }
        /* 主语层剥完才露出疑问量词 (`统计D盘的文件夹里有多少视频` → `多少视频`): 这里也剥一次。
           不剥的话编出来的列名照样是 `视频数量` (切段那边认得它), 但胶囊上写着"多少视频" =
           字与数对不上, 用户以为这颗在找名字里含"多少"的子项 */
        if (!hadAsk) hadAsk = XjsNlContainTakeAsk(&t);
        dir = XjsAiStatSuperTail(&t);                     /* `统计数量最多的文件` */
        if (dir == -2) dir = XjsAiStatSuperHead(&t);      /* `统计最多文件` */
        /* 尾上的 `的文件` 说的是**子项** (这颗只留目录, 外层不可能是文件): 与包含档同一条口径摘掉,
           不然列名会被写成 `视频的文件数量` (`统计最少视频的文件` 要的就是 `视频数量`) */
        {
            size_t vs = 0;
            int vd = 0;
            if (XjsNlTypeTail(t, &vs, &vd) && vs > 0 && vd == 0 && t[vs - 1] == L'的') {
                const std::wstring h = XjsNlTrim(t.substr(0, vs - 1));
                if (!h.empty()) t = h;
            }
        }
        value = t;
    }
    std::wstring vv;
    if (!XjsAiStatValueOk(value, &vv, cx)) {
        /* 最高级找到了却没留下主体 (`统计数量最多的文件夹` = 没说数什么的数量): 响亮红字, 报整句。
           不许替用户补一个默认主体 (与"`文件夹里的视频` 没写 有 就红字"同一条口径);
           也不许放它往下走 —— 往下会被目录内容那几档拆成看着成立、实则换意思的条件 */
        if (blocked && dir != -2 && value.empty()) *blocked = true;
        return false;
    }
    /* 顺序与 ⑨b 那颗一致: 路径在前 (链上先限定范围, 再由统计段数子项) */
    if (!pathValue.empty()) {
        XjsNlAiCond p;
        p.dim = XQD_PATH;
        p.value = pathValue;
        p.pin = -1;
        XjsAiPush(out, p);
    }
    XjsNlAiCond c;
    c.dim = XQD_STAT;
    c.value = vv;
    c.pin = -1;
    c.sortDir = dir;
    XjsAiPush(out, c);
    if (!extValue.empty()) {
        XjsNlAiCond e;
        e.dim = XQD_EXT;
        e.value = extValue;
        e.pin = -1;
        XjsAiPush(out, e);
    }
    return true;
}
/* 这句是不是"统计 + 最高级、却没有被数的主体" (`统计数量最多的文件夹` = 没说是什么的数量):
   失败定位要用它报**整句** —— 切在 `文件夹` 上只会让人以为类型词写错了, 真正缺的是主体 */
bool XjsAiStatNoSubject(const std::wstring& raw) {
    static const wchar_t* const ONLY[] = {
        L"数量最多", L"个数最多", L"数目最多", L"数量最少", L"个数最少", L"数目最少",
        L"最多", L"最少", NULL
    };
    std::wstring t = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(XjsNlTrim(raw))));
    XjsAiStatVerbHead(&t);                                /* 有没有统计动词都判 */
    auto bare = [](const std::wstring& s) {
        for (const wchar_t* const* p = ONLY; *p; p++) if (s == *p) return true;
        return false;
    };
    if (bare(t)) return true;                             /* `统计最多` */
    size_t ts = 0;
    int d = 0;
    if (XjsNlTypeTail(t, &ts, &d) && ts > 0 && d == 1 && t[ts - 1] == L'的' &&
        bare(XjsNlTrim(t.substr(0, ts - 1)))) return true;   /* `统计数量最多的文件夹` */
    return false;
}
/* 整串是不是**一句"把那颗统计列拿去排序"的话** (`按最多的排序` / `数量最少的排前面` /
   `按视频数量排序` / `视频数量从多到少` / `按视频总大小排序` / `按视频进行排序`): 它自己不产条件。
   *dir = 方向 (没写方向按引擎缺省 = 多的在前)；*subj = **点名的主体** (`按视频数量排序` → `视频`;
   只说"数量"没点主体 = 空串, 挂句里最后一颗统计)；*kind = 那句话说了哪种数法
   (`数量` 一族 = 计数 / `总大小` 一族 = 求和；只写主体没带标签 = -1, 两种都行)。
   三条闸, 缺一条就会抢走别人的句子:
   ① 原句里必须真站着排序说法 (排序/排列/顺序/排/升序/降序 或 那批方向词) —— `按视频数量` 那种
      半句话不当排序, 交回原链路;
   ② 虚词 + 方向 + 数法标签必须**把整串吃干净**, 剩下的那一截才是主体 —— `文件名包含数量`
      `排除C盘的视频数量大于100的文件夹` 都带"数量"两个字, 但吃不干净, 不许抢;
   ③ 至少得真吃掉一个词 —— `排除mp4` 的 `排`、`sort by size` 那种整串都是别的档的取值,
      MARK 里查得到字却没处可剥, 不是排序说法 */
bool XjsAiStatSortRef(const std::wstring& raw, int* dir, std::wstring* subj, int* kind) {
    *dir = 0; subj->clear(); *kind = -1;
    const std::wstring t0 = XjsNlTrim(XjsNlStripTailPleasure(XjsNlTrim(raw)));
    if (t0.empty()) return false;
    static const struct { const wchar_t* w; int d; } DIR[] = {
        { L"从多到少", 0 }, { L"由多到少", 0 }, { L"多到少", 0 }, { L"数量最多", 0 }, { L"个数最多", 0 },
        { L"数目最多", 0 }, { L"数量多", 0 }, { L"最多", 0 },
        { L"从少到多", 1 }, { L"由少到多", 1 }, { L"少到多", 1 }, { L"数量最少", 1 }, { L"个数最少", 1 },
        { L"数目最少", 1 }, { L"数量少", 1 }, { L"最少", 1 }, { L"降序", 0 }, { L"升序", 1 }, { NULL, -2 }
    };
    bool evidence = false;
    static const wchar_t* const MARK[] = { L"排序", L"排列", L"顺序", L"排", L"sort", L"order", NULL };
    for (const wchar_t* const* m = MARK; *m && !evidence; m++)
        if (t0.find(*m) != std::wstring::npos) evidence = true;
    for (const auto* p = DIR; !evidence && p->w; p++)
        if (t0.find(p->w) != std::wstring::npos) evidence = true;
    if (!evidence) return false;
    /* **以否定/排除动词打头的整句不是排序说法** (`排除临时的` 的 `排` 会命中单字 MARK、
       尾上剥个 `的` 又绕过"一字未吃"闸, `临时` 是格式分组词还能过 HeadOk = 整句被当成
       "往哪边排"的引用、挂不上统计颗整句红字 —— 而它要的是扩展名排除)。真要"按…排除后
       再排"没有这种形状, 不猜 (2026-10-25 语料实锤) */
    if (XjsAiStartsWithNegHead(t0)) return false;
    /* 前导虚词 (`按/按照/以/根据/用/把/给…`): 循环剥, 剥完才是说法本体 */
    static const wchar_t* const PRE[] = {
        L"按照", L"依照", L"根据", L"以", L"用", L"拿", L"把", L"给", L"就", L"再", L"并", L"且",
        L"要", L"按", L"照", L"依", NULL
    };
    std::wstring t = XjsNlTrim(t0);
    size_t ate = 0;                       /* 吃掉了几个词: 一个也没吃 = 这句不是排序说法 (见末尾那道闸) */
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = PRE; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() <= n || t.compare(0, n, *p) != 0) continue;
            t = XjsNlTrim(t.substr(n)); cut = true; ate++; break;
        }
        if (!cut) break;
    }
    /* 尾部: 虚词 → 方向 → 计数标签, 一轮一轮吃到吃不动为止 (长词在前) */
    static const wchar_t* const TAIL[] = {
        L"进行排序", L"排在最前面", L"排在前面", L"排在前", L"排前面", L"放在前面", L"放前面",
        L"先来", L"来排", L"排序", L"排列", L"顺序", L"优先", L"先", L"排", L"的", L"地", L"一下", NULL
    };
    /* 数法标签用包含/统计切段那一份表 (`XjsNlContainTakeLabelTail`) —— 建列那边按它拼列名,
       这里点名也按它剥标签, 抄两份迟早点不到名 */
    int d = -2;
    bool tookLbl = false;
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = TAIL; *p; p++) {
            const size_t n = wcslen(*p);
            if (t.size() <= n || t.compare(t.size() - n, n, *p) != 0) continue;
            t = XjsNlTrim(t.substr(0, t.size() - n)); cut = true; ate++; break;   /* 剥完不许空 (光杆虚词不是说法) */
        }
        if (!cut) for (const auto* p = DIR; p->w; p++) {
            const size_t n = wcslen(p->w);
            if (t.size() < n || t.compare(t.size() - n, n, p->w) != 0) continue;
            d = p->d; t = XjsNlTrim(t.substr(0, t.size() - n)); cut = true; ate++; break;
        }
        if (!cut) {
            int k = XJS_NLSTAT_COUNT;
            /* allowEmpty: `按数量排序` 剥完就空 = 没点主体, 挂句里最后一颗统计 */
            if (XjsNlContainTakeLabelTail(&t, &k, true)) { tookLbl = true; *kind = k; cut = true; ate++; }
        }
        if (!cut) break;
    }
    if (!t.empty()) {
        if (!XjsNlAiHeadOk(t)) return false;          /* 剩下的那截不是"能被数的主体" = 这不是排序说法 */
        *subj = t;
    }
    /* 一个字也没吃掉 = 那句里的 `排/排序` 只是词本身带的字: `排除mp4` 的 `排` 是扩展名档的排除说法、
       `sort by size` 整串就是排序档的取值 (2026-10-22 放宽"按视频进行排序"时实锤: 只看 MARK 会抢走它们) */
    if (!ate) return false;
    /* 点了名 (`按视频进行排序` = 按 `视频` 那一列) 也算说了要排什么: 虚词 + `进行排序` 把整串
       吃干净、剩下的是个能被数的主体, 与"按视频数量排序"是同一句话 (2026-10-22 用户实锤)。
       只剥掉虚词、既没方向又没标签还没主体 = 这句没说要排什么 */
    if (d == -2 && !tookLbl && subj->empty()) return false;
    if (d != -2) *dir = d;
    return true;
}
/* 把方向挂到句里那颗统计列上: 点了名 (`按视频数量排序` / `按视频排序`) 就只认**第一个主体**
   对得上的那颗 —— XjsNlContainParts 已按 和/、/或 那批连接词把多主体值切开, parts[0].subject
   恒是单词元; 宿主那头的排序列也是按**第一个主体**现推的 (XjsStatSortColumn: 一个方向只能
   作用在一列上, 要两列各排一次请拆两颗胶囊)。点第二个主体挂不上也排不动 = 红字, 由调用方把
   那一截报出来。
   (2026-11-07 对账: 2026-11-03 那轮注释许过"点名主体可以是多主体句的一员, 按 和/、/或 拆开
   逐个等值比", 但拆分集与 XjsNlContainParts 的分段集是同一批连接词 —— 主体串里根本不会再有
   这些字, 那个"按成员等值比"从未生效过; 且就算生效, 宿主仍按第一个主体取列 = 排错列。判据与
   注释一并收回到宿主真做得到的那条, 断言 `统计视频和文档,按文档数量排序` = 红字 钉着。)
   点名那句说了数法 (`数量` / `总大小`) 还得对得上数法, 只写主体 (`按视频排序`) 两种都认 */
bool XjsAiApplyStatSort(std::vector<XjsNlAiCond>* out, int dir, const std::wstring& subj, int kind) {
    for (size_t i = out->size(); i-- > 0;) {
        XjsNlAiCond& e = (*out)[i];
        if (e.dim != XQD_STAT) continue;
        if (!subj.empty()) {
            std::vector<XjsNlContainPart> parts;
            if (!XjsNlContainParts(e.value, &parts) || parts.empty()) continue;
            if (XjsNlTrim(parts[0].subject) != subj) continue;
            if (kind >= 0 && parts[0].statKind != kind) continue;
        }
        e.sortDir = dir;
        return true;
    }
    /* 句里没有统计颗、只有包含颗 = **无损升级成统计颗** (2026-10-22 用户口径"换成统计颗"):
       `有视频的文件夹,按最多数量排序` 要的就是"数出来再按那一列排", 而包含那颗不建列 ——
       放它红字等于把用户那句"按数量排"丢掉。升级只限**没写个数**的包含 (缺省"至少 1 个"筛出的
       集合与统计完全相同); 带阈值 (`3个视频`) 或否定 (`没有视频`) 的集合 ≠ 统计那一套守卫,
       悄悄换掉就是改条件 → 不升级, 交回红字 */
    for (size_t i = out->size(); i-- > 0;) {
        XjsNlAiCond& e = (*out)[i];
        if (e.dim != XQD_CONTAIN) continue;
        std::vector<XjsNlContainPart> parts;
        if (!XjsNlContainParts(e.value, &parts) || parts.empty()) continue;
        bool hasCount = false;
        for (const auto& p : parts) if (p.cmp != 0) hasCount = true;
        if (hasCount) continue;                           /* 带个数/否定 = 这一颗不换, 再看前面那颗 */
        if (!subj.empty()) {
            if (XjsNlTrim(parts[0].subject) != subj) continue;
            if (kind >= 0 && parts[0].statKind != kind) continue;
        }
        e.dim = XQD_STAT;
        e.sortDir = dir;
        return true;
    }
    return false;
}

