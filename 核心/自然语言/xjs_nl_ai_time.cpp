#include "xjs_nl_crt.h"
/* xjs_nl_ai_time.cpp — @一句话拆句器的时间三档认领（自 xjs_nl_ai.cpp 拆分，契约见 xjs_nl.h） */
#include "xjs_nl_ai_int.h"

/* ==================== 时间三档 ==================== */
/* 时长/周期形状 (定义在本文件"分辨率/时长/周期"一节, 尺寸档与时间档共用同一判据) */
bool XjsAiDurationShape(const std::wstring& s);
bool XjsAiRecurShape(const std::wstring& s);
bool XjsAiTryTime(const std::wstring& s, XjsNlAiCond* out) {
    /* `文件+目录` 里的 `目录` 含时间动词 `录` —— 不先挡掉, 整句会被误判成创建时间
       (2026-10-20 矩阵实锤)。`+` 只属于类型/计数的组合, 不是时间语法 */
    if (s.find(L'+') != std::wstring::npos || s.find(L'＋') != std::wstring::npos) return false;
    /* 时长 (`30秒的视频` 的前缀 `30秒的`) 与周期 (`每周三` / `每月1号`): 引擎既没有时长列,
       日期谓词也只能表达一段连续区间 —— 读成"昨天那一天"是偷换意思 (2026-10-22 实测) */
    if (XjsAiDurationShape(s) || XjsAiRecurShape(s)) return false;
    /* 整串只是类型词/类型并集 (`文件` / `文件或目录` / `文件|文件夹|目录`): 时间档也认
       纯类型词 (它自己会出 IsDir), 但胶囊会显示成"修改时间:文件" —— 档位是错的;
       同理 `目录` 里的 `录` 会把整句带到创建时间。纯类型条件一律交给扩展名档。 */
    int typeDir = -1;
    if (XjsNlTypeExpr(s, &typeDir)) return false;
    /* `1.5拍` 是 1.5 PB, 不是"1 月 5 日拍的": 裸小数日期 + 尺寸单位同时成立时,
       尺寸单位优先 (2026-10-21 两表碰撞审计; 裸 `3.15` 没有单位, 仍按日期走) */
    if (XjsNlSizeNumberUnitOnly(s)) return false;
    /* 定列 + 验语义 = 一次"试读"。抽成 lambda 是为了下面那句归一化重试: 同一套判据要跑两遍,
       各抄一份迟早只改一处 (2026-10-23) */
    auto tryOne = [&](const std::wstring& t) -> bool {
        int dim = XQD_MTIME;
        const char* col = "ModTime";
        size_t best = 0;
        for (const auto* v = XJS_AI_TIME_VERBS; v->w; v++) {
            const size_t n = wcslen(v->w);
            if (n <= best) continue;
            if (t.find(v->w) == std::wstring::npos) continue;
            /* 单字动词必须紧跟 `的|了|过` **或方向补语/完成体的头一个字** 才算
               (与 xjs_time.cpp 的 XjsTsVerbMod 同一条闸): `一个月以下` 的 `下` 不是"下载",
               认了就把列翻到创建时间 (2026-10-23 回归实锤); `昨天录完的视频` 的 `录` 紧跟
               补语 `完`, 不放行就整句红字 (2026-10-24 语料) */
            if (n == 1) {
                bool ok = false;
                for (size_t at = t.find(v->w); at != std::wstring::npos && !ok; at = t.find(v->w, at + 1)) {
                    const size_t nx = at + 1;
                    if (nx >= t.size()) break;
                    const wchar_t c1 = t[nx];
                    /* 单字 `截` 的前置字黑名单 (`拦截的网页` / `半截的绳子` / `阻截的` / `堵截的`):
                       这几个词的 `截` 是名词/动词的一部分, 不是"截图"的省写。与 xjs_time.cpp
                       同一条闸, 两侧必须同步 (那边验不过, 这里的列判定就走空) */
                    if (v->w[0] == L'截' && at > 0 &&
                        (t[at - 1] == L'拦' || t[at - 1] == L'半' ||
                         t[at - 1] == L'阻' || t[at - 1] == L'堵'))
                        continue;
                    /* `好` 不进这张闸集: `下好/存好` 是整词, 单字 `下`+`好` 抢先会把
                       `昨天下好的电影` 啃坏 (2026-10-24 回归实锤) */
                    if (c1 == L'的' || c1 == L'了' || c1 == L'过' || c1 == L'完' ||
                        c1 == L'出' || c1 == L'进' || c1 == L'回' || c1 == L'上' || c1 == L'起' ||
                        c1 == L'来')
                        ok = true;
                }
                if (!ok) continue;
            }
            best = n;
            dim = v->dim;
            col = v->col;
        }
        if (XjsNlTimeSql(col, t).empty()) {
            /* 时间窗整个落在**未来** (`明天修改的` / `3点到5点` 凌晨): 解析本身成立, 只是
               "还没到" —— 照常认领 (value=原串), 生成层末尾的 pending 闸统一翻成红字。
               不认领的话前缀试切会把这里当"不是时间"落到更短的残段上 (`后一日下载的文档`
               曾出 NAME[后一日下载] 恒空字面量、`今天中午的稿子翻出来哈` 曾切成
               `今天中`+`午的稿子…`, 2026-11-11 探针实锤) */
            if (!XjsNlTimePending(col, t)) return false;
        }
        out->dim = dim;
        /* value 必须是**实际解析成功的那串** (`最近下载的`), 不能回原话 `最新下载的` ——
           宿主会拿 value 再解析一次, 而 `最新` 只有在这一层的归一化里才成立,
           回原话就是 "BAD CTIME 解析失败" (2026-10-23 实锤) */
        out->value = t;
        out->pin = -1;
        return true;
    };
    if (tryOne(s)) return true;
    /* `最新下载的` / `最新修改的` = `最近下载的`: `最新` 单独成句时归排序 (`最新` → @排序),
       但**后面紧跟动词**时说的是时间窗 (2026-10-23 实测 `最新下载的` 被切成"排序 + 下载的"
       → 后半截没时间窗 = 红字)。换上 `最近` 再走同一套, 不另开一张词表 */
    if (s.size() > 2 && s.compare(0, 2, L"最新") == 0) {
        if (tryOne(L"最近" + s.substr(2))) return true;
    }
    return false;
}

/* ①a 时间动词兼类型词 —— 整句时间把尾上那一类文件一起吞掉时, 补回扩展名条件。
   实锤 (2026-11-07 用户): `@一句话:搜索昨天的截图` 只出 CTIME[昨天的截图], 没有 EXT。
   根因: `截图/录像/压缩/备份/归档/打包/扫描/安装` 既是 XJS_AI_TIME_VERBS 里"落地即创建"
   的动词, 又是 xjs_nl_ext.cpp 里一类文件的叫法; 时间解析器认下整串后 ① 就 return,
   链路再也走不到「时间前缀 + 尾段扩展名」那两颗条件。普通的 `昨天的图片` 不受影响
   (① 整句时间本就不认, 由 XjsAiTryTimeExtTail 接走)。

   判据全用既有事实源, 不另抄一张词表, 也不写整句 if:
     ① 尾段能编出非空 EXT 且不是 noop; 不是 文件/文件夹/目录 这类纯类型词;
     ② 尾段里真站着 XJS_AI_TIME_VERBS 的多字动词 (= 动词兼名词, 这一族才会被吞);
     ③ 切掉尾段后前缀仍按时间解析得通 (= 这一刀没把时间词劈开)。
   时间胶囊**原样保留**: 剥掉尾词再生成时间会把"截图/录像"定下的创建列翻成默认修改列,
   那才是真的偷换意思。宿主拿 value 再解析一次也仍认得 (`昨天的截图` 是合法时间串)。 */
bool XjsAiTimeVerbNounExt(const std::wstring& sIn, XjsNlAiCond* out, const XjsAiCtx& cx) {
    /* 尾客套 (`昨天的截图吧` 的 吧) 只是语气, 不进 EXT 值; 时间胶囊仍带原串,
       宿主再解析那串时本就认得 (时间解析器自己会剥垫字) */
    const std::wstring s = XjsNlTrim(XjsNlStripTailPleasure(XjsNlTrim(sIn)));
    if (s.size() < 3) return false;
    for (size_t i = 1; i + 2 <= s.size(); i++) {
        const std::wstring tail = XjsNlTrim(s.substr(i));
        if (tail.size() < 2 || tail.size() > 12) continue;      /* 便宜闸: 不扫长尾 */
        int td = -1;
        if (XjsNlTypeExpr(tail, &td)) continue;
        /* 必须是词表里的**整词**: XjsNlExtSql 会剥掉 "的/吧" 之类的垫字, 拿它当判据会把
           `的截图` / `压缩的文件` / `截图吧` 也认成格式词, 胶囊值就成了带定语的残串 */
        if (!XjsNlExtKnownFormat(tail)) continue;
        const std::string es = XjsNlExtSql("Ext", tail);
        if (es.empty() || XjsAiExtNoop(tail, es)) continue;
        bool verb = false;
        for (const XjsAiTimeVerb* v = XJS_AI_TIME_VERBS; v->w && !verb; v++)
            if (wcslen(v->w) >= 2 && tail.find(v->w) != std::wstring::npos) verb = true;
        if (!verb) continue;
        const std::wstring pre = XjsNlTrim(s.substr(0, i));
        if (pre.empty()) continue;
        /* 递归层里 ① 常是上层切剩下的**动词短语** (`上个月归档的项目文件` 的时间支是
           `上个月归档`): 那个 "归档" 是动词, 不是用户点的一类文件, 补 EXT[归档](压缩包)
           就是凭空造一条假条件 (2026-11-07 矩阵实锤)。没有 "的" 把它跟时间词隔开时,
           只在顶层认它是名词宾语; `C盘昨天的截图` 这种带 "的" 的递归层照旧补。 */
        if (cx.depth > 0 && pre.back() != L'的') continue;
        XjsNlAiCond t;
        if (!XjsAiTryTime(pre, &t)) continue;
        out->dim = XQD_EXT;
        out->value = tail;
        out->pin = -1;
        return true;
    }
    return false;
}

/* ==================== 时间动词访问器 (2026-10-31 模型线新增; 语义按 xjs_nl.h 契约) ====================
 * 重建说明: 本节实现于百万句回归验收的源码恢复 (原实现随一次误切丢失), 逐条按 xjs_nl.h
 * 契约注释与 xjs_time.cpp 的 PREMOD1/单字闸 同套规则重写; 模型线侧应对照原实现复核一遍。
 * 表序即匹配序: 调用方按"取最长命中"语义消费, 表内长词必须排在同族短词之前。 */
static size_t XjsAiVerbTailScan(const std::wstring& s, size_t pos, size_t* verbLen) {
    /* 在 pos 处量一个"表动词(+可选 修饰字/助词/方向补语)"组合, 回组合总长; 无 = 0 */
    size_t best = 0, bestVerb = 0;
    for (const XjsAiTimeVerb* v = XJS_AI_TIME_VERBS; v->w; v++) {
        const size_t n = wcslen(v->w);
        if (pos + n > s.size() || s.compare(pos, n, v->w) != 0) continue;
        if (n > best) { best = n; bestVerb = n; }
    }
    if (!best) return 0;
    *verbLen = bestVerb;
    size_t total = best;
    /* 助词 过|了 (仅当 助词前还站着表动词; 不误吃 通过/经过 — 表动词里没有 通过) */
    if (pos + total + 1 <= s.size()) {
        const wchar_t c = s[pos + total];
        if (c == L'过' || c == L'了') total += 1;
    }
    /* 方向补语 (补语前必须还站着表动词) */
    static const wchar_t* const DIR[] = {
        L"出来", L"进来", L"过来", L"回来", L"起来", L"下来",
        L"出去", L"过去", L"上去", L"进去", NULL };
    for (const wchar_t* const* d = DIR; *d; d++) {
        const size_t dn = wcslen(*d);
        if (pos + total + dn <= s.size() && s.compare(pos + total, dn, *d) == 0) {
            total += dn;
            break;
        }
    }
    return total;
}

size_t XjsNlAiVerbTailLen(const std::wstring& s) {
    if (s.empty()) return 0;
    /* 从尾往头找动词落点: 动词之后允许 方向补语/助词 已被上面吸收, 这里直接量
       "动词(+修饰字) 起 → 串尾" 的整段 (修饰字在动词**前**, 剥离长度含它) */
    for (size_t start = 0; start < s.size(); start++) {
        size_t verbLen = 0;
        const size_t total = XjsAiVerbTailScan(s, start, &verbLen);
        if (!total) continue;
        if (start + total != s.size()) continue;             /* 必须贴到串尾 */
        /* 动词前挂 PREMOD1 修饰字 (与 xjs_time.cpp:687 同套: 重新/新/刚/重/补/预/曾/才) */
        size_t head = start;
        static const wchar_t* const PREMOD1[] = {
            L"重新", L"新", L"刚", L"重", L"补", L"预", L"曾", L"才", NULL };
        for (;;) {
            bool cut = false;
            for (const wchar_t* const* m = PREMOD1; *m; m++) {
                const size_t mn = wcslen(*m);
                if (head >= mn && s.compare(head - mn, mn, *m) == 0) { head -= mn; cut = true; break; }
            }
            if (!cut) break;
        }
        return s.size() - head;
    }
    return 0;
}

bool XjsNlAiHasTimeVerb(const std::wstring& s, std::wstring* verb) {
    size_t best = 0, bestLen = 0;
    for (size_t start = 0; start < s.size(); start++) {
        size_t verbLen = 0;
        (void)XjsAiVerbTailScan(s, start, &verbLen);
        if (!verbLen) continue;
        /* 单字动词须紧跟 的|了|过|好|进|出|回|来 (单字闸, 与 XjsAiTryTime 同口径) */
        if (verbLen == 1) {
            const wchar_t nx = (start + 1 < s.size()) ? s[start + 1] : 0;
            if (!wcschr(L"的了过好进出回来", nx) || !nx) continue;
        }
        if (verbLen > bestLen) { best = start; bestLen = verbLen; }
    }
    if (!bestLen) return false;
    if (verb) *verb = s.substr(best, bestLen);
    return true;
}


