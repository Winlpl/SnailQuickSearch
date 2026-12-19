#include "xjs_nl_crt.h"
/* xjs_nl_ai_path.cpp — @一句话拆句器的路径认领（自 xjs_nl_ai.cpp 拆分，契约见 xjs_nl.h） */
#include "xjs_nl_ai_int.h"

/* ==================== 路径 ==================== */
/* 成对引号表 (直引号/弯引号/角引号): 路径档用它认"整串被引号包住"与"闭引号后的路径地界" */
static const struct { wchar_t open, close; } XJS_AI_QUOTE_PAIR[] = {
    { L'"', L'"' }, { 0x201C, 0x201D }, { 0x2018, 0x2019 }, { 0x300C, 0x300D }, { 0x300E, 0x300F }
};
/* 整串被一对引号包住 (`"D:\X"` / `“C盘”`): 引号是边界标记不是取值 (路径/盘符短语里不可能有引号)。
   只剥**首尾成对**的 (单侧引号 = 半截话, 照旧红字不猜) */
static bool XjsAiUnwrapQuotePair(std::wstring* t) {
    for (const auto& q : XJS_AI_QUOTE_PAIR)
        if (t->size() >= 3 && (*t)[0] == q.open && t->back() == q.close) {
            *t = XjsNlTrim(t->substr(1, t->size() - 2));
            return true;
        }
    return false;
}
/* 盘符短语 (`C盘` / `所有盘` / `系统盘` / `除C盘外`) 或绝对路径 (`D:\x` / `\\server\share`)。
   先剥范围词/语气/尾"的"与方位词: `只要C盘的哦` → C盘 · `D盘里的视频` 的前缀 `D盘里的` → D盘。
   值原样交给路径档 (`XjsPathListWord` 自己会展开盘根)；含通配符的不收 (半截话不许拿去搜全盘) */
/* 路径短语的句首/句尾剥离 (成对引号/路径标签/方位介词/尾`的`/方位壳): 整串路径档与
   存在性探测档共用这一份 —— 两处各剥一遍迟早一个认一个不认 (2026-11-05 收口) */
std::wstring XjsAiPathPeel(const std::wstring& raw) {
    std::wstring t = XjsNlStripTailPleasure(XjsNlScopeStrip(XjsNlStripLeadPhrase(raw)));
    for (;;) {
        bool cut = false;
        /* 整串被引号包住 (`"D:\X"` / `“C盘”` / `“下载文件夹”`): 剥掉再走下面的判定 */
        if (XjsAiUnwrapQuotePair(&t)) cut = true;
        /* 句首路径标签 (`路径D:\x` / `路径是D:\x`): 只是说明, 后面才是值 */
        if (t.compare(0, 2, L"路径") == 0) {
            std::wstring rest = XjsNlTrim(t.substr(2));
            while (!rest.empty() && (rest[0] == L'是' || rest[0] == L'为' || rest[0] == L'在' ||
                                     rest[0] == L':' || rest[0] == L'：' || rest[0] == L'的'))
                rest = XjsNlTrim(rest.substr(1));
            if (!rest.empty() && rest != t) { t = rest; cut = true; }
        }
        /* 句首方位介词 (`在C盘里的视频` / `从D盘找视频` / `位于C盘的视频` / `存在C盘的视频`):
           只剥一个, 盘符短语本身不动。`在` 保留在句首时路径档认不出盘符, 整句就会红字 */
        if (t.size() > 2 && (t.compare(0, 2, L"位于") == 0 || t.compare(0, 2, L"存在") == 0)) {
            t = XjsNlTrim(t.substr(2)); cut = true;
        } else if (t.size() > 1 && (t[0] == L'在' || t[0] == L'从')) { t = XjsNlTrim(t.substr(1)); cut = true; }
        if (!t.empty() && t.back() == L'的') { t.pop_back(); t = XjsNlTrim(t); cut = true; }
        /* 方位/容器壳 (`C盘里面的` `电脑上的` `回收站里头的`): 全库共用 XjsNlStripLocShells,
           本函数曾自备一张 TAIL 表且缺 `里头` —— `C盘里头的视频` 一族整句红字 (2026-10-30) */
        if (XjsNlStripLocShells(&t, false)) cut = true;
        if (!cut) break;
    }
    return t;
}
/* 盘符字面 = **ASCII** A–Z / a–z。不能用 iswalpha: 本环境它对汉字也回真
   (xjs_nl_path.cpp 的盘符表那处踩过同一颗雷并留了实锤注释), 用它判会把 `资:\x`
   这种半截认成合法绝对路径 (2026-11-05 审计) */
static bool XjsAiDriveLetter(wchar_t c) { return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z'); }
/* 这一串是不是**绝对路径形状** (本地盘 `D:\` 或 UNC `\\`)。整串路径档、引号切分、
   切点前半段三处原先各抄一份判据 (其中一处还允许裸 `?` 当盘符 —— 上面已先拒含 `?` 的串,
   那一格永远比不中 = 死代码), 收成一个入口 */
static bool XjsAiAbsPathShape(const std::wstring& p) {
#ifdef _WIN32
    if (p.size() < 3) return false;
    if (p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) return XjsAiDriveLetter(p[0]);
    return p[0] == L'\\' && p[1] == L'\\';
#else
    /* POSIX：原生绝对路径以 `/` 开头；读到 Windows 索引库时 `C:\...` / `\\server\...`
       仍是合法路径值，不能因为本机分隔符是 `/` 就拒掉。 */
    if (!p.empty() && p[0] == L'/') return true;
    if (p.size() >= 3 && XjsAiDriveLetter(p[0]) && p[1] == L':' &&
        (p[2] == L'\\' || p[2] == L'/'))
        return true;
    return p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\';
#endif
}
bool XjsAiTryPath(const std::wstring& raw, XjsNlAiCond* out) {
    std::wstring t = XjsAiPathPeel(raw);
    if (t.empty()) return false;
    std::vector<std::wstring> roots;
    if (XjsNlDiskRoots(t, &roots)) {
        /* 尾上的 `的+类型词` 不在这档的辖区: `D盘里的文件` / `映射盘里的文件` 的 `文件`
           在盘符短语的噪声表里被当"不改变找哪些盘"剥掉，于是整串成了路径值、**类型限定静默丢失**
           (对照 `D盘里的文件夹` → PATH + EXT 两颗是对的，因为 `文件夹` 不在噪声表)。
           让位给下面的盘符切点档：它会 PATH[盘符] + 递归解析那截类型词 (2026-10-29 真实语料实锤)。
           只在"剥掉那截类型词后剩下的仍是合法盘符短语"时让，免得把 `E盘文件名包含中文的文件`
           这种前半截不是盘符短语的句子推去走递归 */
        {
            size_t ts = 0;
            int isDir = 0;
            if (XjsNlTypeTail(t, &ts, &isDir) && ts > 0 && t[ts - 1] == L'的') {
                std::vector<std::wstring> r2;
                /* 试两版: 连着助词 `的` 的那截正是盘符噪声表认的形式 (`D盘里的` → D盘),
                   剥掉 `的` 反而落回裸 `D盘里` (噪声表没有单字 `里`) */
                if (XjsNlDiskRoots(XjsNlTrim(t.substr(0, ts)), &r2) ||
                    XjsNlDiskRoots(XjsNlTrim(t.substr(0, ts - 1)), &r2)) return false;
            }
        }
        out->dim = XQD_PATH;
        out->value = t;
        out->pin = -1;
        return true;
    }
    /* 系统文件夹的口语名 (`桌面` / `下载文件夹` / `图片文件夹` / `回收站` / `Program Files`)：
       值存**规范名**，本机路径由宿主按规范名查 XJS_SYS_FOLDERS 换 (查不到 = 这颗红字)。
       模块不碰 shell —— 与盘符短语同一分界 (盘符是纯本机枚举, 文件夹名要问 shell) */
    {
        std::wstring canon;
        if (XjsNlSysFolderCanon(t, &canon)) {
            out->dim = XQD_PATH;
            out->value = canon;
            out->pin = -1;
            return true;
        }
    }
    std::wstring p = t;
#ifdef _WIN32
    for (auto& c : p) if (c == L'/') c = L'\\';
#endif
    /* POSIX 的绝对路径以 `/` 开头，反斜杠还是合法文件名字符；不能照搬
       Windows 的“统一成反斜杠”，否则 `/home/...` 会被 XjsAiAbsPathShape 判非法。 */
    if (p.find(L'*') != std::wstring::npos || p.find(L'?') != std::wstring::npos) return false;
    if (!XjsAiAbsPathShape(p)) return false;
    out->dim = XQD_PATH;
    out->value = p;
    out->pin = -1;
    return true;
}
/* 绝对路径 + 方位短语 + 条件段 (`D:\Tools里的exe` / `D:\Tools里面的视频`): 整串路径档
   会把 `里的exe` 一起吃进路径值, 执行词成了 `D:\Tools里的exe\*` (恒空, EXT 也丢,
   2026-10-23 真实语料实锤)。在路径段之后的方位短语上切一刀: 前半段必须仍是合法绝对
   路径、后半段递归解析成功才采用; 任一不成立原样落回整串路径档 (纯 `D:\Tools里的`
   尾上没有条件段, 仍走老路)。方位词只收带 `的`/双字以上的复合形 —— 裸 `里/中` 会把
   `D:\资料中心` 这类中文路径切碎 */
bool XjsAiTryAbsPathTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    /* 引号包住的绝对路径 (`"D:\X" 里的视频` / `"D:\X" 视频` / `“D:\X”`): **闭引号就是显式的路径地界**。
       不带引号的这一刀不能切 —— `D:\Program Files 视频` 是真实目录名带空格, 按空白拆会切坏 (2026-11-05
       用户实锤 `找出 "D:\X" 属于这个目录的视频` 整句红: 引号把盘符判定挡死, 尾段又无处安放)。
       前半段必须是合法绝对路径 (盘符/UNC、无通配符), 后半段剥方位壳后递归解析成功才采用 */
    if (!s.empty()) {
        for (const auto& q : XJS_AI_QUOTE_PAIR) {
            if (s[0] != q.open || s.size() < 4) continue;
            const size_t cl = s.find(q.close, 1);
            if (cl == std::wstring::npos) continue;
            const std::wstring path = XjsNlTrim(s.substr(1, cl - 1));
            if (!XjsAiAbsPathShape(path)) continue;
            if (path.find(L'*') != std::wstring::npos || path.find(L'?') != std::wstring::npos) return false;
            std::wstring rest = XjsNlTrim(s.substr(cl + 1));
            for (;;) {
                if (XjsNlStripLocShells(&rest, true)) continue;
                if (rest.size() > 1 && rest[0] == L'的') { rest.erase(0, 1); rest = XjsNlTrim(rest); continue; }
                break;
            }
            std::vector<XjsNlAiCond> pre;
            if (!rest.empty() && (!XjsAiParseClause(rest, &pre, cx.Next()) || pre.empty())) return false;
            XjsNlAiCond pc;
            pc.dim = XQD_PATH;
            pc.value = path;
            pc.pin = -1;
            XjsAiPush(out, pc);
            for (const auto& e : pre) XjsAiPush(out, e);
            return true;
        }
    }
#if defined(_WIN32)
    size_t colon = s.find(L":\\");
    if (colon == std::wstring::npos) colon = s.find(L":/");   /* Windows 也接受 `/` 分隔符 */
    const size_t base = (colon != std::wstring::npos) ? colon + 2
                        : ((s.size() > 2 && s[0] == L'\\' && s[1] == L'\\') ? 2 : std::wstring::npos);
#else
    /* POSIX 原生绝对路径从第 0 个字就是根；读 Windows 索引库时 `C:\...` / `C:/...` /
       `\\server\...` 同样是完整路径值，尾部方位壳（`里的exe`）必须在这些形态上也能切开，
       否则整串会被当成路径值、EXT 静默丢失。 */
    size_t base = std::wstring::npos;
    if (!s.empty() && s[0] == L'/') base = 0;
    else if (s.size() >= 3 && XjsAiDriveLetter(s[0]) && s[1] == L':' &&
             (s[2] == L'\\' || s[2] == L'/')) base = 2;
    else if (s.size() > 2 && s[0] == L'\\' && s[1] == L'\\') base = 2;
#endif
    if (base == std::wstring::npos || base >= s.size()) return false;
    size_t at = std::wstring::npos, ln = 0;
    /* 共用方位壳表 (`D:\Tools里头的视频` 曾整句红 —— 本档自备表缺 `里头`);
       bare=false = 裸单字 里/中 不当壳, 否则 `D:\资料中心` 这类中文路径被切碎 */
    for (size_t f = base; f + 1 < s.size(); f++) {
        const size_t n = XjsNlLocShellAt(s.c_str(), s.size(), f, false);
        if (!n || f + n >= s.size()) continue;
        at = f;
        ln = n;
        break;
    }
    if (at == std::wstring::npos) return false;
    std::wstring path = XjsNlTrim(s.substr(0, at));
#ifdef _WIN32
    /* Windows 路径值统一成反斜杠，与 XjsAiTryPath 的输出口径一致。 */
    for (auto& c : path) if (c == L'/') c = L'\\';
#endif
    std::wstring rest = XjsNlTrim(s.substr(at + ln));
    while (!rest.empty() && rest.back() == L'的') rest.pop_back();
    rest = XjsNlTrim(rest);
    if (rest.empty()) return false;
    if (path.find(L'*') != std::wstring::npos || path.find(L'?') != std::wstring::npos) return false;
    if (!XjsAiAbsPathShape(path)) return false;
    std::vector<XjsNlAiCond> pre;
    if (!XjsAiParseClause(rest, &pre, cx.Next()) || pre.empty()) return false;
    XjsNlAiCond pc;
    pc.dim = XQD_PATH;
    pc.value = path;
    pc.pin = -1;
    XjsAiPush(out, pc);
    for (const auto& e : pre) XjsAiPush(out, e);
    return true;
}

/* 盘符前缀 + 条件 (`C盘啥也没有的目录` / `除C盘外空的文件夹` / `C盘和D盘没有视频的文件夹`):
   整串不是纯盘符短语时, 在 `盘/区/外` 这些盘符短语的收尾字上找切点, 前半段交给
   XjsNlDiskRoots 验, 后半段递归走同一套链路。必须排在**整串路径之后** —— 纯 `C盘D盘`
   是一颗"多盘并集", 先切就成了两条路径 AND (交集恒空); 也必须排在**尾段扩展名前** ——
   `C盘` 的 `C` 会被扩展名档当单字符扩展名。 */
/* 盘符短语后面的方位/的 (`C盘里的视频` / `C盘和D盘的文件名包含中文的文件`):
   剥掉再解析后半段。方位壳表 = 全库共用 XjsNlStripLocShells (含 `里头` 一族, 2026-10-30 收口);
   裸 `的` 是壳与条件段之间的连接字, 不在方位表里, 在这里单独剥。 */
static void XjsAiStripPathRestLead(std::wstring* rest) {
    for (;;) {
        if (XjsNlStripLocShells(rest, true)) continue;
        *rest = XjsNlTrim(*rest);
        if (rest->size() > 1 && (*rest)[0] == L'的') {
            rest->erase(0, 1);
            *rest = XjsNlTrim(*rest);
            continue;
        }
        break;
    }
}

/* ==================== 路径存在性探测 (2026-11-05 用户口径) ====================
 * 词表猜不出"路径在哪一字收尾" (`D:\视频\电影里的视频` / `D:\X 视频` 的边界),
 * 只有逐段问机器能答: 宿主注入 pathProbe (0=不存在/1=目录/2=文件, **事实源 = 索引库**) 后,
 * 从盘根起**逐字延长**探到没有文字为止, **最后一个存在的路径**就是路径, 剩下的照常编条件。
 * 问库不问磁盘的理由: 搜索结果只来自索引库 —— 按磁盘切出来的边界会往 @路径 里填一条库里根本没有
 * 的路径 (胶囊成立、结果恒空)。
 * 探针答不出的两种情形都不猜：首段都不存在 = 用户不是在说路径或路径打错了 → 整子句红字报
 * "路径不存在" (不静默缩成整盘搜, 也不回落成整串当路径的恒空胶囊); **探针回负数 = 索引还没建好**
 * 与探针没注入 (单测/其它宿主) 同义 = 这一族闸与档全不进, 绝对路径按老路整串收。 */
/* 绝对路径的"根"长度: 本地盘 `D:\` = 3; UNC `\\server\share` = 到 share 名尾 (共享根)。
   回 0 = 不是可探测的形状 (裸 `\\server` 没有共享名、`\\?\`/`\\.\` 设备命名空间、普通文字)。 */
static size_t XjsAiAbsPathRoot(const std::wstring& t) {
    if (t.size() >= 3 && XjsAiDriveLetter(t[0]) && t[1] == L':' &&
        (t[2] == L'\\' || t[2] == L'/')) return 3;
    if (t.size() >= 5 && t[0] == L'\\' && t[1] == L'\\' && t[2] != L'?' && t[2] != L'.') {
        const size_t a = t.find(L'\\', 2);                       /* server 名尾 */
        if (a == std::wstring::npos) return 0;
        const size_t b = t.find(L'\\', a + 1);                  /* share 名尾 */
        return b == std::wstring::npos ? t.size() : b;
    }
    return 0;
}
/* 路径存在性探测的短 TTL 缓存。为什么必须有: 下面的探测是**逐字延长** (中文目录名没有词界,
   只有机器能答"路径在哪一字收尾"), 一次探测就是 n 次探针调用; 而同一个子句里探测要跑
   **三趟** (红字闸 XjsAiAbsPathMissing + 切分档 XjsAiTryAbsPathProbe + 失败说明又一遍),
   失败定位那一步还要逐前缀再重跑 (每截带路径头的前缀又是一整趟)。单次库查询本身很便宜
   (自顶向下走链, 无全表扫描), 但几十×几趟串起来发生在用户边打字边解析的 UI 线程上 =
   看得见的一顿 (2026-11-05 审计)。
   键 = 探针函数指针 + 路径原文 (换探针不看旧值); 2 秒内同一串只问机器一次。
   user (调用方自定义上下文) 同第一条纪律**不进键**: 它只做透传、约定不改答案; 若哪个调用方
   让答案随 user 变, 这里与 XjsAiParseClause 的 memo 键要一起扩 (见 xjs_nl.h 字段注释)。 */
static int XjsAiProbeCached(const XjsAiCtx& cx, const wchar_t* path) {
    struct ProbeRec { unsigned long long tick; int kind; };
    static thread_local std::map<const void*, std::map<std::wstring, ProbeRec>> cache;
    auto& one = cache[reinterpret_cast<const void*>(cx.fields->pathProbe)];
    const unsigned long long now = (unsigned long long)
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    const std::wstring key = path ? path : L"";
    const auto it = one.find(key);
    if (it != one.end() && now - it->second.tick < 2000) return it->second.kind;
    const int k = cx.fields->pathProbe(cx.fields->user, path);
    if (one.size() > 4096) one.clear();          /* 只在使用同一探针时增长; 截断防膨胀 */
    one[key] = ProbeRec{ now, k };
    return k;
}
/* 归一 + 探测的公共前戏 (XjsAiPathPeel + `/`→`\`): 红字闸与切分档原先各写一份, 于是同一句话
   把 peel 和 n 次 stat 跑两遍 (2026-11-05 收口, 与上一条缓存配合才省得下来) */
static std::wstring XjsAiPathProbeText(const std::wstring& s) {
    std::wstring t = XjsAiPathPeel(s);
#ifdef _WIN32
    /* 只有 Win32 把 `/` 当分隔符；POSIX 反斜杠是合法文件名字符，不能改写。 */
    for (auto& c : t) if (c == L'/') c = L'\\';
#endif
    return t;
}
/* 探测内核 (t = XjsAiPathPeel + `/`归一`\` 之后的串)。出参:
   *full   = 整串存在 (路径就是整串, 没有尾条件);
   *lastOk = 最长存在前缀长度 —— 根存在而根之后一段都没落到时 lastOk == 根长,
             盘根/共享本身不存在时 lastOk = 0。回假 = 探针没注入/含通配符/不是路径形状/
             **探针答不动 (宿主回负数 = 索引还没建起来)**。
   逐字延长是中文目录名没有词界的唯一办法 (`D:\电` 不成、`D:\电影` 成);
   探到**文件**就停 —— 文件下面不会再有目录, 再延长必不存在 */
bool XjsAiProbeAbsPath(const std::wstring& t, const XjsAiCtx& cx, size_t* lastOk, bool* full) {
    *lastOk = 0; *full = false;
    if (!cx.fields || !cx.fields->pathProbe) return false;
    if (t.find(L'*') != std::wstring::npos || t.find(L'?') != std::wstring::npos) return false;
    const size_t root = XjsAiAbsPathRoot(t);
    if (!root) return false;
    const int rk = XjsAiProbeCached(cx, t.substr(0, root).c_str());
    if (rk < 0) return false;                                       /* 索引答不动: 这一族整族不进 */
    if (rk == 0) return true;                                       /* 盘根/共享不存在 */
    if (t.size() <= root) { *full = true; *lastOk = root; return true; }      /* 正好写到根 */
    const int fk = XjsAiProbeCached(cx, t.c_str());
    if (fk < 0) return false;
    if (fk != 0) { *full = true; *lastOk = t.size(); return true; }
    *lastOk = root;
    for (size_t i = root + 1; i < t.size(); i++) {
        /* Windows 名字里存不进的字符 (`< > : " |` 与控制字符; `* ?` 整串那关已拒) = 路径**到此为止**:
           非法字符后面的文字不可能是路径的续段, 探测撞上它就截至, 剩下的一律当尾条件
           (2026-11-05 用户口径"遇到路径非法字符也截至获取") */
        const wchar_t c = t[i - 1];
        if (c == L'<' || c == L'>' || c == L'"' || c == L'|' || c == L':' || c < 0x20) break;
        const int k = XjsAiProbeCached(cx, t.substr(0, i).c_str());
        if (k < 0) return false;                                    /* 同上: 中途答不动也不猜 */
        if (k == 0) continue;
        *lastOk = i;
        if (k == 2) break;                                          /* 文件: 不能再深 */
    }
    return true;
}
/* 这句的句首路径是不是"库里没有" (红字闸与失败说明共用这一份判据, *bad 带回剥过句首那截路径形状):
   ① 盘根/共享不存在，或根之后第一段都没落到 —— 用户不是在说一条搜得出的路径;
   ② (onlyRed = true 才判) 前段落到了、但接着写的还是**路径续段** (存在前缀之后紧跟 `\`) 而库里
      没有那一截 —— 报"路径不存在"比报"读不懂 `不存在的东西`"说得准。
   **② 只给失败说明用**：红字闸 (Ex 顶) 传 onlyRed=false，因为 `D:\资料\视频` 正是"续段读得出条件"
   的形状，要留给切分档拆成 路径 + 视频 两颗，顶闸一拦就成了整句红 (2026-11-05 用户口径:
   库里没有的那一截不许填进胶囊，但能拆的条件照拆)。 */
bool XjsAiAbsPathMissing(const std::wstring& s, const XjsAiCtx& cx, std::wstring* bad,
                                bool onlyRed) {
    const std::wstring t = XjsAiPathProbeText(s);
    size_t lastOk = 0; bool full = false;
    if (!XjsAiProbeAbsPath(t, cx, &lastOk, &full) || full) return false;
    const size_t root = XjsAiAbsPathRoot(t);
    if (lastOk > root) {
        if (!onlyRed || lastOk >= t.size() || t[lastOk] != L'\\') return false;
    }
    if (bad) *bad = t;
    return true;
}
/* 剥掉串首的一个**指示代词** (`这个` `那些` `这一个` …，表 = XJS_AI_DEMON_PRON 全库共用那一张)。
   只剥一层、只剥代词本身；*rest 带回剩下的那一截 (可能是空)。真 = 剥掉了点什么。
   调用点自己负责"剥完还得读得通"这道闸 —— 不设这道闸会把 `这个月下载的` 啃成 `月下载的` */
static bool XjsAiStripDemonHead(const std::wstring& s, std::wstring* rest) {
    for (const wchar_t* const* p = XJS_AI_DEMON_PRON; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() < n || _wcsnicmp(s.c_str(), *p, n) != 0) continue;
        *rest = XjsNlTrim(s.substr(n));
        return true;
    }
    return false;
}
/* 存在性切分档: 1 = 编成 (整串是一颗路径, 或"最后一个存在的路径 + 尾条件"两颗起);
   -1 = 整子句红 (路径不存在，或存在前缀之后那一截读不成条件 —— **2026-11-05 用户口径：探针已经
   答出最长存在前缀，就不许再把后面那一截粘进胶囊，填进去的必须是一条库里搜得到的路径**);
   0 = 不是这一档 (探针没注入/含通配符/形状不对/索引答不动 = 按老路整串收) */
int XjsAiTryAbsPathProbe(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    if (!cx.fields || !cx.fields->pathProbe) return 0;
    const std::wstring t = XjsAiPathProbeText(s);
    size_t lastOk = 0; bool full = false;
    if (!XjsAiProbeAbsPath(t, cx, &lastOk, &full)) return 0;
    XjsNlAiCond pc;
    pc.dim = XQD_PATH;
    pc.pin = -1;
    /* Win32 路径解析会裁掉**末段尾随的空格/点** (`D:\X ` 与 `D:\X` 是同一个目录, 名字里
       存不进尾空格) —— 探测按"裁后"算存在, 胶囊值必须裁回干净的那一截 */
    auto trimTail = [](std::wstring& v) {
        const size_t b = v.find_last_not_of(L" \t　.");
        if (b != std::wstring::npos) v.resize(b + 1);
        else v.clear();
    };
    if (full) {
        pc.value = t;
        trimTail(pc.value);
        if (pc.value.empty()) return 0;
        XjsAiPush(out, pc);
        return 1;
    }
    const size_t root = XjsAiAbsPathRoot(t);
    if (lastOk <= root) return -1;
    pc.value = t.substr(0, lastOk);
    trimTail(pc.value);
    std::wstring rest = t.substr(lastOk);
    if (!rest.empty() && rest[0] == L'\\') rest.erase(0, 1);                  /* 存在前缀后的 `\` 是路径分隔字 */
    /* 路径非法字符 (`< > : " |` 与控制字符) 在残句开头 = 用户拿它当"路径到此为止"的分隔字
       (`D:\软件>视频` / `D:\软件|文档`): 剥掉再编条件, 剥完读不成条件就红字 (路径确实在非法字符
       截至, 后面没有可用条件); 与方位壳交替剥 (`>里的视频` 先剥 `>` 再剥 `里的`)。
       不许把分隔字留在任何一颗胶囊的值里 (2026-11-05 用户口径"遇到路径非法字符也截至获取") */
    for (;;) {
        if (!rest.empty()) {
            const wchar_t c = rest[0];
            if (c == L'<' || c == L'>' || c == L'"' || c == L'|' || c == L':' || c < 0x20) {
                rest.erase(0, 1); continue;
            }
        }
        const size_t n0 = rest.size();
        XjsAiStripPathRestLead(&rest);
        if (rest.size() == n0) break;
    }
    if (rest.empty()) { XjsAiPush(out, pc); return 1; }                       /* 尾巴只剩方位壳/分隔字 (`D:\X里的`) */
    std::vector<XjsNlAiCond> rc;
    /* 残句交回 **Gate** 而不是 ParseClause: 分组桥住在 Gate 里 (`D:\X里的重复文件` 的 `重复文件`
       要在这一截认出来); 交回 ParseClause 会先撞 Ex 顶"分组桥先跑"那道闸 —— 而那时整句还带着
       路径头, 让位闸把分组挡掉, 残句里那颗 GROUP 就再也出不来 (2026-11-05 让位改动实锤)。
       残句剥过了句首, 不再以路径打头, 让位闸对它恒假, 两不相干 */
    if (!XjsAiParseClauseGate(rest, &rc, cx.Next()) || rc.empty()) {
        /* 尾巴以指示代词打头 (`D:\…\源码这个` 的 `这个`): 指代不改变范围，也不可能是目录名的一部分
           (真是目录名的话探针已经把它吃进存在前缀了) —— 剥掉再试一次。**只在剥完仍读得通、或正好
           剥空时才剥**，否则 `这个月下载的视频` 会被啃成 `月下载的视频` (2026-11-05 用户实锤:
           `…\源码这个` 把 `这个` 填进了 @路径) */
        std::wstring demonRest;
        if (XjsAiStripDemonHead(rest, &demonRest)) {
            if (demonRest.empty()) { XjsAiPush(out, pc); return 1; }           /* 尾巴只剩一句"这个" */
            std::vector<XjsNlAiCond> rc2;
            if (XjsAiParseClauseGate(demonRest, &rc2, cx.Next()) && !rc2.empty()) {
                XjsAiPush(out, pc);
                for (const auto& e : rc2) XjsAiPush(out, e);
                return 1;
            }
        }
        return -1;
    }
    XjsAiPush(out, pc);
    for (const auto& e : rc) XjsAiPush(out, e);
    return 1;
}
/* 找一个**盘符前缀切点** (`D盘的文件夹里…` → disk=`D盘`, rest=`文件夹里…`)：
   切点两种 —— ① 盘符短语的收尾字 `盘/区/外` (这个字**属于**短语)；② 方位壳与连接字 `的`
   的**起点** (`电脑|上的视频` `本机|上周建的文件` `本机|的文件名包含中文`)，这些字**不属于**短语，
   留给后半段自己按闸剥。
   为什么补 ②：原先只有 ①，于是**不以 `盘` 收尾**的本机范围词 (电脑/计算机/笔记本/台式机/主机/
   机器/PC/本机) 只能靠 ⑫ 的前缀递归切那一刀，而那一层是 depth+1 的递归 —— 统计档的 depth 闸拒收
   (`本机上的视频有多少个` 落进字面量 = 假条件)、`文件名…` 标签被类型词 `文件` 先抢走
   (`本机里的视频文件名包含中文` 红字，HEAD 同形)，还会把 `电脑|上周` 的 `上` 抢进盘符短语
   (`电脑上周建的文件` 静默读成本周)。补 ② 后三族一起通，而"壳字其实是时间词的头"那种
   (`上周`/`下载`) 由 `XjsAiStripPathRestLead` 的起首字闸保住 —— 它剥不到就不剥 (2026-10-30)。
   前半段必须过 `XjsNlDiskRoots` (验不了就不是盘符短语)，后半段以盘符连接词开头 = 这一刀落在
   盘符短语中间 (`C盘和D盘空的文件夹` 不能在第一个 `盘` 处切成两条 AND)，跳过继续往后找。
   `from` = 从哪个字起找；`*next` = 本候选之后的位置 —— 路径前缀那颗**要试完所有候选**
   (第一刀的后半截解析不成立还得往后切)，统计颗只取第一刀。真 = 找到一刀 */
bool XjsAiTakeDiskHead(const std::wstring& s, size_t from, std::wstring* disk,
                              std::wstring* rest, size_t* next, bool* exclusive) {
    static const wchar_t* const JOIN[] = {
        L"或者", L"或是", L"还是", L"以及", L"或", L"和", L"与", L"及", L"跟",
        L"、", L",", L"，", L"|", L"/", NULL
    };
    for (size_t i = from; i < s.size(); i++) {
        size_t cutEnd = 0;                       /* 前半段的右边界 (不含) */
        const wchar_t c = s[i];
        bool excl = false;
        if (c == L'盘' || c == L'区' || c == L'外') {
            cutEnd = i + 1;
            /* `根目录` 是盘符短语的一部分 (`D盘根目录下的文件`): 不归属的话 rest 以 根目录
               打头, 根 字会被字面量档收走, 整句落 NAME[D盘根]+EXT[文件] 的假条件
               (2026-11-11 探针; 对照 `D盘根目录的文件` —— 的 字切点那一路一直是对的) */
            if (s.size() >= cutEnd + 3 && _wcsnicmp(s.c_str() + cutEnd, L"根目录", 3) == 0)
                cutEnd += 3;
        }
        else if (c == L'上' || c == L'下' || c == L'里' || c == L'中' || c == L'内' || c == L'的') {
            cutEnd = i;
            excl = true;
        }
        if (!cutEnd || cutEnd < 1 || cutEnd >= s.size()) continue;
        /* 下一候选恒**前进一个字节**：排他切点的 cutEnd == i，拿它当 next 会让外层
           `from = next` 原地不动，路径那颗的"试完所有候选"循环就死循环 (2026-10-30 实锤：
           探针跑一句 `电脑上的图片文件夹里的照片` 卡死) */
        *next = i + 1;
        const std::wstring h = XjsNlTrim(s.substr(0, cutEnd));
        std::wstring r = XjsNlTrim(s.substr(cutEnd));
        if (h.empty() || r.empty()) continue;
        bool joined = false;
        for (const wchar_t* const* p = JOIN; *p; p++) {
            const size_t n = wcslen(*p);
            if (_wcsnicmp(r.c_str(), *p, n) == 0) { joined = true; break; }
        }
        if (joined) continue;
        XjsAiStripPathRestLead(&r);
        if (r.empty()) continue;
        std::wstring d = h;
        XjsAiPeelLocPrep(&d);              /* `位于D盘的…` / `在C盘里的…`: 介词不属于盘符短语 */
        std::vector<std::wstring> roots;
        if (!XjsNlDiskRoots(d, &roots)) continue;
        *disk = d; *rest = r;
        if (exclusive) *exclusive = excl;
        return true;
    }
    return false;
}
/* 名词头形状闸 (定义在 ⑬ 那一节) —— 路径头两处"方位壳后裸名词"兜底要用 */
bool XjsAiBareNounShape(const std::wstring& noun);
bool XjsAiTryPathHead(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    size_t from = 1;
    for (;;) {
        std::wstring disk, rest;
        size_t next = 0;
        bool excl = false;
        if (!XjsAiTakeDiskHead(s, from, &disk, &rest, &next, &excl)) break;
        from = next;
        /* 排他切点 (方位壳 / `的`) 先让位给触发词典：后半截自己能被词典认领 = 用户教过的那个词
           正站在尾巴上，在这一刀把它切走，这句就"读得懂"了、消费点② 永远轮不到，教过的词被路径
           条件顶掉 (2026-10-30 断言两条实锤: `电脑上的下载目录` `我电脑上有录屏工具吗`)。
           `盘/区/外` 那一形是老口径 (`C盘里的下载目录` 一直走路径档)，不动它。 */
        if (excl && cx.dict) {
            std::vector<XjsNlAiCond> dk;
            /* 探针只要"认不认得了"这个真假 —— cx.Next() 抬一层, 时间前缀那步的链路重跑不必替它做 */
            if (XjsAiTryDictClause(rest, &dk, cx.dict, cx.Next())) continue;
        }
        std::vector<XjsNlAiCond> tmp;
        if (!XjsAiParseClause(rest, &tmp, cx.Next()) || tmp.empty()) continue;
        XjsNlAiCond p;
        p.dim = XQD_PATH;
        p.value = disk;
        p.pin = -1;
        XjsAiPush(out, p);
        for (const auto& c : tmp) XjsAiPush(out, c);
        return true;
    }
    return false;
}

/* 系统文件夹前缀 + 条件 (`桌面上的截图` / `下载文件夹里的安装包` / `回收站里的视频`):
   与 XjsAiTryPathHead 同一种切法 —— 前半段是已知文件夹的口语名时切成 路径 + 后面的条件。
   整串本身就是文件夹名的由 ⑨ 整串路径档先接走 (那里还会剥方位壳), 不会重复。 */
bool XjsAiTrySysFolderHead(const std::wstring& sIn, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    std::wstring s = sIn;
    /* 句首方位介词 (`在下载里的视频`): 盘符路径档剥 在/从/位于/存在 那一条的同款 ——
       不剥则 `下载` 前面多一个字, Canon 永远认不出 (2026-10-25 语料: `下载里的视频` 绿) */
    for (;;) {
        if (s.size() > 2 && (s.compare(0, 2, L"位于") == 0 || s.compare(0, 2, L"存在") == 0)) { s = XjsNlTrim(s.substr(2)); continue; }
        if (s.size() > 1 && (s[0] == L'在' || s[0] == L'从')) { s = XjsNlTrim(s.substr(1)); continue; }
        break;
    }
    if (s.size() < 3) return false;                    /* len = size-1 的 size_t 下溢保护 */
    for (size_t len = s.size() - 1; len >= 2; len--) {
        std::wstring canon;
        bool canonFromBare = false;                     /* 规范名直写 (非 alias 说法) —— 要多两道闸 */
        if (!XjsNlSysFolderCanon(s.substr(0, len), &canon)) {
            /* 规范名直写 (`下载里的压缩包` 的 `下载`): Canon 只认 alias 侧的说法
               (`下载文件夹`/`下载目录`), 裸规范名要过 IsCanon —— 缺这条时 `下载里的X`
               整句红字而 `下载文件夹里的X` 正常 (2026-10-23 真实语料)。
               两道闸 (矩阵 4 条回归逼出来的): ① 同时是格式分组词的规范名 (视频/图片/音乐…)
               不当文件夹头 —— `视频大于10M`/`视频+文档` 是格式条件; 带类型词尾的 (`系统文件`)
               也不认 —— `系统文件的文件夹` 是两层目录, 原口径红字 */
            const std::wstring head = XjsNlTrim(s.substr(0, len));
            if (!XjsNlSysFolderIsCanon(head)) continue;
            if (!XjsNlExtSql("Ext", head).empty()) continue;
            /* 带类型词尾的 (`系统文件`/`系统文件夹`) 不认: 那是两层目录 (`系统文件的文件夹`),
               原口径红字。size 不足时先判 —— compare 的起始下溢 (size-3 在 size==2) 会
               抛 out_of_range, 断言模式直接 FAST_FAIL (2026-10-23 cdb 实锤) */
            const size_t hn = head.size();
            if (hn >= 2 && (head.compare(hn - 2, 2, L"文件") == 0 || head.compare(hn - 2, 2, L"目录") == 0)) continue;
            if (hn >= 3 && head.compare(hn - 3, 3, L"文件夹") == 0) continue;
            canon = head;
            canonFromBare = true;
        }
        std::wstring rest = XjsNlTrim(s.substr(len));
        /* 直写时后面必须真跟着方位词 (`下载里**的**压缩包`): 裸 `的` 开头的 `下载的视频`
           是时间动词残句 (无时间窗 → 红字的既有口径), 不能被文件夹头抢走。
           认壳用全库共用的方位表 (含 `里头`/`外头` 一族) */
        if (canonFromBare && !XjsNlLocShellAt(rest.c_str(), rest.size(), 0, true, true)) continue;
        XjsAiStripPathRestLead(&rest);                 /* `里的` / `下面的` / `中的` 只是方位壳 */
        if (rest.empty()) continue;
        std::vector<XjsNlAiCond> rc;
        if (!XjsAiParseClause(rest, &rc, cx.Next()) || rc.empty()) continue;
        XjsNlAiCond p;
        p.dim = XQD_PATH;
        p.value = canon;
        p.pin = -1;
        XjsAiPush(out, p);
        for (const auto& c : rc) XjsAiPush(out, c);
        return true;
    }
    return false;
}

/* 条件中间的盘符短语 (`昨天修改的C盘里的没有视频的文件夹` / `按大小排序的C盘视频`):
   盘符短语不一定在句首, 也可能挂在时间/名称/排序条件后面。做法 = 在任意起点上试
   "这一小段是不是盘符短语", 成功就把整句切成 前缀条件 + 路径 + 后半段条件。
   **必须排在尾段扩展名/排序之前** —— `C盘` 的 `C` 会被当成单字符扩展名 (同 PathHead 的理由)。
   纯盘符短语 (`C盘D盘` / `C盘和D盘`) 由整串路径档先接走, 不会走到这里被拆成两条 AND。 */
/* 盘符短语左边那一截 (`没有视频的文件夹`) 收尾: 剥掉尾 `的` 与路径前导 `在/位于/放在` ——
   `没有视频的文件夹在C盘` 的 `在` 属于路径短语, 留在前缀里会把整句判死 (2026-10-23 实测) */
static void XjsAiStripPrePathLead(std::wstring* t) {
    for (;;) {
        const size_t before = t->size();
        while (!t->empty() && t->back() == L'的') t->pop_back();
        *t = XjsNlTrim(*t);
        /* `存在` 必须排在裸 `在` 之前 (表序取第一个命中): 只剥 `在` 会把 `视频存在|电脑里`
           剩成 `视频存` 那种半截 (2026-10-30 语料) */
        for (const wchar_t* const tail : { L"存在于", L"位于", L"放在", L"存在", L"在" }) {
            const size_t n = wcslen(tail);
            if (t->size() > n && _wcsicmp(t->c_str() + t->size() - n, tail) == 0) {
                t->erase(t->size() - n);
                *t = XjsNlTrim(*t);
                break;
            }
        }
        if (t->size() == before) break;
    }
}
/* 句中盘符短语试切的最长字数。上限必须按**盘符短语的真实文法**给, 不能拿某一个个例的字数当数:
   `排除语 + 多盘清单 + 类型词 + 的 + 所有盘` 叠得起来 (`除C盘和D盘以外的所有本地盘`=15、
   `windows所在的盘`=11、`系统盘之外的所有盘`=9)。早先这里写死 6 (注释拿 `系统所在的盘` 当"最长"),
   句中的长盘符短语一刀切不到, 整子句红字 (2026-11-05 审计)。
   放宽不会误吞: XjsNlDiskRoots 要求**整段**都是盘符短语, 剩一个杂物字就回假。
   代价按"这一截还剩多少字"封顶 (见下面的 maxLen), 且切点左边的连接符检查提到字数循环之外先做 */
static constexpr size_t XJS_AI_DISK_PHRASE_MAX = 16;
bool XjsAiTryPathTail(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    static const wchar_t* const JOIN[] = {
        L"或者", L"或是", L"还是", L"以及", L"或", L"和", L"与", L"及", L"跟",
        L"、", L",", L"，", L"|", L"/", NULL
    };
    for (size_t a = 1; a < s.size(); a++) {
        /* 切点左边是破折号/顿号这类连接符 = 句子本来就不是"条件 + 盘符"的形状
           (`空的文件夹—只看C盘`), 不在这里拆 —— 只依赖 a, 提到字数循环之外先判掉 */
        if (s[a - 1] == L'—' || s[a - 1] == L'–' || s[a - 1] == L'－' ||
            s[a - 1] == L'-' || s[a - 1] == L'、' || s[a - 1] == L'，' ||
            s[a - 1] == L',' || s[a - 1] == L';' || s[a - 1] == L'；') continue;
        /* 从长到短试, 先吃掉长的 */
        const size_t maxLen = (s.size() - a < XJS_AI_DISK_PHRASE_MAX) ? s.size() - a
                                                                      : XJS_AI_DISK_PHRASE_MAX;
        for (size_t len = maxLen; len >= 2; len--) {
            /* 切点常常正落在空格上 (`空的文件夹 C盘` 的 a 就是那个空格), 短语必须**先 trim**:
               否则盘符值里带一个前导空格, 胶囊显示与序列化 (`@路径: C盘`) 都跟着脏
               (功能上无碍但看得见, 2026-10-21 审计) */
            std::wstring phrase = XjsNlTrim(s.substr(a, len));
            std::vector<std::wstring> roots;
            if (!XjsNlDiskRoots(phrase, &roots)) continue;
            /* 盘符短语后面粘着方位词 (`C盘里的`) 时, 值里只留盘符短语本身 */
            XjsNlStripLocShells(&phrase, false);
            while (phrase.size() > 2 && phrase.back() == L'的') phrase.pop_back();
            phrase = XjsNlTrim(phrase);
            if (phrase.empty()) continue;
            std::wstring rest = XjsNlTrim(s.substr(a + len));
            if (rest.empty()) {
                /* 盘符短语就是这一截的结尾 (`文件名是数字开头的C盘里的`): 前缀条件 + 路径即可,
                   没有后半段条件。不接的话, 这种"前缀 + 盘符"在空目录/包含前缀递归里读不懂 */
                std::wstring preOnly = XjsNlTrim(s.substr(0, a));
                XjsAiStripPrePathLead(&preOnly);
                if (preOnly.empty()) continue;
                std::vector<XjsNlAiCond> preC;
                if (!XjsAiParseClause(preOnly, &preC, cx.Next()) || preC.empty()) continue;
                XjsAiNegExtToContain(&preC);
                for (const auto& c : preC) XjsAiPush(out, c);
                XjsNlAiCond p;
                p.dim = XQD_PATH;
                p.value = phrase;
                p.pin = -1;
                XjsAiPush(out, p);
                return true;
            }
            bool joined = false;
            for (const wchar_t* const* p = JOIN; *p; p++)
                if (rest.compare(0, wcslen(*p), *p) == 0) { joined = true; break; }
            if (joined) continue;                 /* `C盘|D盘` 的中间: 这一刀会把盘符短语切开 */
            XjsAiStripPathRestLead(&rest);
            if (rest.empty()) continue;
            std::wstring pre = XjsNlTrim(s.substr(0, a));
            XjsAiStripPrePathLead(&pre);
            if (pre.empty()) continue;
            std::vector<XjsNlAiCond> preC, postC;
            if (!XjsAiParseClause(pre, &preC, cx.Next()) || preC.empty()) continue;
            if (!XjsAiParseClause(rest, &postC, cx.Next()) || postC.empty()) continue;
            /* 后半段又出现路径 = 跨条件的 `或/和` (`C盘里的空文件夹或D盘里的空文件夹`),
               那是搜索表达不了的组合, 不许在这里拆成两颗路径 AND (2026-10-21 审计) */
            bool postHasPath = false;
            for (const auto& c : postC) if (c.dim == XQD_PATH) postHasPath = true;
            if (postHasPath) continue;
            XjsAiNegExtToContain(&preC);
            for (const auto& c : preC) XjsAiPush(out, c);
            XjsNlAiCond p;
            p.dim = XQD_PATH;
            p.value = phrase;
            p.pin = -1;
            XjsAiPush(out, p);
            for (const auto& c : postC) XjsAiPush(out, c);
            return true;
        }
    }
    return false;
}

