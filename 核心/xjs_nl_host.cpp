/*
 * xjs_nl_host.cpp — 自然语言模块的 Qt 宿主侧适配（参照 xjs_hosted.cpp 的建颗/拆句那两节）。
 *
 * 只做四件事：
 *   ① 维度闸门（哪一列在索引里）—— 引擎能力经探针注入，本文件不持引擎句柄；
 *   ② 值 → 执行词（SQL / Lua / 关键词）—— 一律调 核心/自然语言/ 的叶子解析器；
 *   ③ 整句 → 条件列表（XjsNlSentenceParse）—— 界面与插件共用；
 *   ④ 插件回包 JSON（XjsNlSentenceJsonUtf8）。
 * 界面层不再拥有第二套语法：ExpandSentenceTag 与 QueryJson 都从 XjsNlTagMake 取执行词。
 */
#include "xjs_nl_host.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cwctype>
#include <mutex>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include "自然语言/xjs_nl.h"
#include "自然语言/xjs_nl_crt.h"

namespace {

std::mutex g_probeMutex;
XjsNlFieldProbe g_fieldProbe;
XjsNlPathProbe g_pathProbe;
XjsNlFolderProbe g_folderProbe;
XjsNlSortFieldsProbe g_sortFieldsProbe;

std::mutex g_typeMutex;
std::vector<std::wstring> g_typeNames;
bool g_typeNamesLoaded = false;

std::mutex g_dictMutex;
std::vector<XjsNlAiDictItem> g_aiDict;

/* 整句解析 memo（2026-12-02 Qt 逐字输入实测：30 字句平均 11ms、最坏 63ms）。
   键 = 句子 + 探针/词典代次 + 2 秒时间桶：同一句在打字/回车/插件三处重复调用直接命中；
   字段开关或词典重载会换代次，路径索引变化最多 2 秒后重算。线程各一份，不碰锁。 */
std::atomic<unsigned> g_nlCacheEpoch{1};
struct NlSentenceMemo {
    std::wstring key;
    unsigned epoch = 0;
    long long bucket = -1;
    XjsNlSentenceInfo info;
};
thread_local NlSentenceMemo g_nlMemo[8];
thread_local unsigned g_nlMemoNext = 0;

const char* const kSqlHead = "SELECT * FROM alltable WHERE ";

std::wstring W(const QString& s) { return s.toStdWString(); }
QString Q(const std::wstring& s) { return QString::fromStdWString(s); }

bool FieldOn(const wchar_t* field) {
    XjsNlFieldProbe probe;
    {
        std::lock_guard<std::mutex> lk(g_probeMutex);
        probe = g_fieldProbe;
    }
    return probe ? probe(field) : true;
}

/* 可排序字段表（参照 XjsSortFieldOf 第一步：XjsSortFieldList 取引擎那张表）。
   表空 = 引擎还没就绪 / 没注入 / 忙（平台探针会回上一次真快照，只有真没答过才空）——
   排序档按“认不出”处理（红字），与参照 `names.empty() → false` 同口径。 */
std::vector<std::wstring> SortFieldNames() {
    XjsNlSortFieldsProbe probe;
    {
        std::lock_guard<std::mutex> lk(g_probeMutex);
        probe = g_sortFieldsProbe;
    }
    return probe ? probe() : std::vector<std::wstring>();
}

int PathProbe(void* /*user*/, const wchar_t* path) {
    XjsNlPathProbe probe;
    {
        std::lock_guard<std::mutex> lk(g_probeMutex);
        probe = g_pathProbe;
    }
    if (!probe) return -1;   /* 没注入 = 这一族整族不进（与参照"探针 NULL"同义） */
    return probe(path);
}

bool FolderPath(const std::wstring& canon, std::wstring* path) {
    XjsNlFolderProbe probe;
    {
        std::lock_guard<std::mutex> lk(g_probeMutex);
        probe = g_folderProbe;
    }
    return probe ? probe(canon, path) : false;
}

/* ---- 分类词典（Filter.json 的分类名；未注入时用参照同款默认名） ---- */
const std::vector<std::wstring>& DefaultTypeNames() {
    static const std::vector<std::wstring> kDefault = {
        L"全部", L"文件夹", L"快捷方式", L"程序", L"音频", L"视频", L"图片", L"文档", L"办公", L"压缩包"
    };
    return kDefault;
}

/* 分类默认后缀：与界面 TypeExtsOf、Filter 平台种子同一份口径。
   分类名本身跨平台一样，后缀按 Windows / macOS / Linux 各取各的默认。 */
#if defined(_WIN32)
static const wchar_t* const kDefaultShortcutExts = L"lnk";
static const wchar_t* const kDefaultProgramExts = L"exe bat msi";
static const wchar_t* const kDefaultArchiveExts =
    L"rar zip zipx 7z iso img isz cab arj ace alz uue tar gz gzip tgz tpz bzip2 bz2 tbz xpi wim swm xar deb dmg hfs cpio lzma lzma86 split 001";
#elif defined(__APPLE__)
static const wchar_t* const kDefaultShortcutExts = L"webloc";
static const wchar_t* const kDefaultProgramExts = L"app dmg pkg command sh bin";
static const wchar_t* const kDefaultArchiveExts =
    L"rar zip zipx 7z iso img isz cab arj ace alz uue tar gz gzip tgz tpz bzip2 bz2 tbz xpi wim swm xar deb hfs cpio lzma lzma86 split 001";
#else
static const wchar_t* const kDefaultShortcutExts = L"desktop";
static const wchar_t* const kDefaultProgramExts = L"elf sh appimage deb rpm bin run";
static const wchar_t* const kDefaultArchiveExts =
    L"rar zip zipx 7z iso img isz cab arj ace alz uue tar gz gzip tgz tpz bzip2 bz2 tbz xpi wim swm xar dmg hfs cpio lzma lzma86 split 001";
#endif

/* 分类名 → 后缀清单（与界面 TagTypeExts 同一份表；返回小写、不带点）。
   空 = 这一分类不按后缀筛（落 FileType / IsDir）。 */
std::vector<std::wstring> TypeExts(const std::wstring& name) {
    static const struct { const wchar_t* name; const wchar_t* exts; } T[] = {
        { L"快捷方式", kDefaultShortcutExts },
        { L"程序", kDefaultProgramExts },
        { L"音频", L"aac ape cda cue flac m4a mp3 ncm ogg wav wma" },
        { L"视频", L"avi mp4 mov wmv flv mkv rmvb 3gp asf m4v vob m2ts webm f4v m4p mpeg mpg divx xvid m2t m2v mts mpv ogv rm qt h3d nsv" },
        { L"图片", L"bmp gif jpg jpeg png ico tiff psd svg webp pcx tga exif fpx cdr pcd dxf ufo eps ai hdri raw wmf flic emf" },
        { L"文档", L"txt html cpp ini xml csc md markdown ts tsx" },
        { L"办公", L"doc csv pdf pptx ppt docx xlsx xls et ett xlt xlsm dbf prn" },
        { L"压缩包", kDefaultArchiveExts },
        { nullptr, nullptr }
    };
    for (const auto* t = T; t->name; t++) {
        if (_wcsicmp(t->name, name.c_str()) != 0) continue;
        std::vector<std::wstring> out;
        std::wstring cur;
        for (const wchar_t* p = t->exts;; p++) {
            if (*p == L' ' || *p == 0) {
                if (!cur.empty()) { out.push_back(cur); cur.clear(); }
                if (*p == 0) break;
            } else {
                cur += *p;
            }
        }
        return out;
    }
    return {};
}

/* SQL 字面量（与 util 的 XjsSqlLit 同义：单引号翻倍） */
std::wstring SqlLit(const std::wstring& s) {
    std::wstring o = L"'";
    for (const wchar_t c : s) {
        if (c == L'\'') o += L'\'';
        o += c;
    }
    return o + L'\'';
}
std::wstring SqlLitU8(const std::string& s) { return SqlLit(XjsNlUtf8To16(s)); }

std::wstring SqlHeadW() { return XjsNlUtf8To16(kSqlHead); }

/* LIKE 主体：`\` `%` `_` 转义（与界面 SqlLikeEscape 同口径） */
std::wstring LikeBody(const std::wstring& s) {
    std::wstring o;
    for (const wchar_t c : s) {
        if (c == L'\\' || c == L'%' || c == L'_') o += L'\\';
        o += c;
    }
    return o;
}

/* 按 `|` 切段（参照 XjsSplitPipes 的调用点语义） */
std::vector<std::wstring> SplitPipes(const std::wstring& s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (const wchar_t c : s) {
        if (c == L'|') { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    out.push_back(cur);
    return out;
}

/* 参照 XjsSqlQueryOf：只收单条 SELECT/WITH */
std::wstring SqlQueryOf(const std::wstring& raw) {
    std::wstring s = XjsNlTrimWs(raw, L" \t\r\n;；");
    if (s.empty()) return std::wstring();
    if (s.find(L';') != std::wstring::npos || s.find(L'；') != std::wstring::npos) return std::wstring();
    static const wchar_t* const HEAD[] = { L"select", L"with", nullptr };
    for (const wchar_t* const* p = HEAD; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) return s;
    }
    return std::wstring();
}

/* POSIX 上判断“读 Windows 索引库时可能遇到的绝对路径形态”：盘符根 `C:` / `C:\...`
   或 UNC `\\server\...`。POSIX 原生文件名里的 '\' 不参与这个判断。 */
#ifndef Q_OS_WIN
bool WindowsAbsPath(const std::wstring& p) {
    if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') return true;
    if (p.size() < 2 || p[1] != L':') return false;
    const wchar_t a = p[0];
    const bool letter = (a >= L'A' && a <= L'Z') || (a >= L'a' && a <= L'z');
    if (!letter) return false;
    return p.size() == 2 || p[2] == L'\\' || p[2] == L'/';
}
#endif

/* 参照 XjsPathLike */
bool PathLike(const std::wstring& raw, std::wstring* norm) {
    std::wstring p = XjsNlTrim(raw);
#ifdef Q_OS_WIN
    for (auto& c : p) if (c == L'/') c = L'\\';
    if (p.size() < 3) return false;
    const bool wild = p.find(L'*') != std::wstring::npos || p.find(L'?') != std::wstring::npos;
    if (wild && _wcsicmp(p.c_str(), L"?:\\$RECYCLE.BIN") != 0) return false;
    const bool drive = ((iswalpha(p[0]) || p[0] == L'?') && p[1] == L':' && p[2] == L'\\');
    const bool unc = p[0] == L'\\' && p[1] == L'\\';
    if (!drive && !unc) return false;
#else
    /* POSIX：反斜杠是合法文件名字符，不能折成 '/'（`/tmp/a\b` 是真实目录名）。
       读 Windows 索引库时，用户也可能直接输入 `C:\...` / UNC；按 Windows 形路径
       转成反斜杠后交给引擎，原生 POSIX 路径保持原样。 */
    if (!p.empty() && p[0] == L'/') {
        if (p.find(L'*') != std::wstring::npos || p.find(L'?') != std::wstring::npos) return false;
        *norm = p;
        return true;
    }
    if (!WindowsAbsPath(p)) return false;
    if (p.find(L'*') != std::wstring::npos || p.find(L'?') != std::wstring::npos) return false;
    for (auto& c : p) if (c == L'/') c = L'\\';
#endif
    *norm = p;
    return true;
}

/* 参照 XjsFolderTagWord：目录 → 内容通配词 */
std::wstring FolderTagWord(const std::wstring& dir) {
    std::wstring w = dir;
#ifdef Q_OS_WIN
    if (!w.empty() && w.back() == L'\\') w += L'*';
    else w += L"\\*";
#else
    /* POSIX 原生路径用 '/'；Windows 形路径（读旧库）必须用 '\'，否则会拼出
       `C:\Users/*` 这种引擎不认的混合形态。 */
    if (WindowsAbsPath(dir)) {
        if (!w.empty() && w.back() == L'\\') w += L'*';
        else w += L"\\*";
    } else {
        if (!w.empty() && w.back() == L'/') w += L'*';
        else w += L"/*";
    }
#endif
    if (dir.find(L' ') != std::wstring::npos) w = L"\"" + w + L"\"";
    return w;
}

/* 参照 XjsPathListWord（盘符短语 / 系统文件夹规范名 / 绝对路径；任一段读不懂 = 整条读不懂） */
bool PathListWord(const std::wstring& raw, std::wstring* word) {
    std::wstring out;
    for (const std::wstring& oneRaw : SplitPipes(raw)) {
        const std::wstring one = XjsNlTrim(oneRaw);
        if (one.empty()) continue;
        std::wstring seg;
        std::vector<std::wstring> roots;
        if (XjsNlDiskRoots(one, &roots)) {
            for (const std::wstring& r : roots) {
                if (!seg.empty()) seg += L'|';
                seg += FolderTagWord(r);
            }
        } else {
            std::wstring folder;
            if (FolderPath(one, &folder)) {
                seg = FolderTagWord(folder);
            } else {
                std::wstring p;
                if (!PathLike(one, &p)) return false;
                seg = FolderTagWord(p);
            }
        }
        if (seg.empty()) return false;
        if (!out.empty()) out += L'|';
        out += seg;
    }
    if (out.empty()) return false;
    *word = out;
    return true;
}

/* 系统文件夹/绝对路径的**否定式** (`除了桌面的文件` → `排除桌面`)。盘符短语仍走
   PathListWord 的“所有盘减 C”正向补集；这里只编盘符表接不住的 `排除桌面|下载`。
   语义 = 不在该目录本身，也不在其任意子树：ParentPath 对文件是所在目录、对目录是父目录，
   所以 `= base` 管直属子项、`LIKE base\%` 管子树，两者取反后 AND。 */
bool PathNegSql(const std::wstring& raw, std::wstring* sql, std::wstring* shown) {
    std::wstring body = XjsNlTrim(raw);
    static const wchar_t* const NEG[] = { L"排除", L"不在", L"除了", L"除", L"不是", NULL };
    bool neg = false;
    for (const wchar_t* const* p = NEG; *p; p++) {
        const size_t n = wcslen(*p);
        if (body.size() > n && _wcsnicmp(body.c_str(), *p, n) == 0) {
            body = XjsNlTrim(body.substr(n));
            neg = true;
            break;
        }
    }
    if (!neg || body.empty()) return false;
    std::wstring conds;
    for (const std::wstring& oneRaw : SplitPipes(body)) {
        const std::wstring one = XjsNlTrim(oneRaw);
        if (one.empty()) return false;
        std::wstring folder;
        if (!FolderPath(one, &folder)) {
            if (!PathLike(one, &folder)) return false;
        }
        if (folder.empty()) return false;
#ifdef Q_OS_WIN
        const bool windowsForm = true;
#else
        /* 读 Windows 索引库时，POSIX 上也可能是 `C:\...` / UNC：子树边界必须和
           Windows 一样用反斜杠，不能拼出 `C:\Users/%` 这种混合形态。 */
        const bool windowsForm = WindowsAbsPath(folder);
#endif
        if (windowsForm) {
            /* 盘根保留 `C:\`；普通目录去掉尾斜杠，避免 `Desktop\\` 这种双斜杠 */
            if (folder.size() == 2 && folder[1] == L':') folder += L'\\';
            while (folder.size() > 3 && folder.back() == L'\\') folder.pop_back();
            std::wstring exact = folder;
            /* Qt 引擎的 LIKE 用反斜杠作转义符：目录边界要写两个反斜杠，
               否则 `Desktop\%` 会被当成“字面量 %”，子树一条都匹配不到。 */
            std::wstring like = (folder.size() == 3 && folder[1] == L':')
                                    ? folder + L"\\%"
                                    : folder + L"\\\\%";
            if (!conds.empty()) conds += L" AND ";
            conds += L"NOT (ParentPath = " + SqlLit(exact) + L" OR ParentPath LIKE " + SqlLit(like) + L")";
            continue;
        }
        /* POSIX：根 `/` 保留，普通目录去掉尾斜杠；目录边界本身就是 `/`，不需要 LIKE 转义 */
        while (folder.size() > 1 && folder.back() == L'/') folder.pop_back();
        std::wstring exact = folder;
        std::wstring like = (folder == L"/") ? std::wstring(L"/%") : (folder + L"/%");
        if (!conds.empty()) conds += L" AND ";
        conds += L"NOT (ParentPath = " + SqlLit(exact) + L" OR ParentPath LIKE " + SqlLit(like) + L")";
    }
    if (conds.empty()) return false;
    *sql = SqlHeadW() + conds;
    if (shown) *shown = L"排除" + body;
    return true;
}

/* 参照 XjsSortSqlCol / XjsSortSql */
std::wstring SortSqlCol(const std::wstring& field) {
    static const struct { const wchar_t* f; const wchar_t* col; } MAP[] = {
        { L"文件名", L"FName" }, { L"文件夹", L"ParentPath" },
        { L"文件大小", L"Size" }, { L"创建时间", L"CreateTime" }, { L"修改时间", L"ModTime" },
        { L"访问时间", L"AccessTime" }, { L"文件类型", L"FileType" }, { L"文件属性", L"FAttr" },
        { L"别名", L"Alias" }, { L"文件评分", L"Score" }, { L"扩展名", L"Ext" }, { L"层数", L"Depth" }, { nullptr, nullptr }
    };
    for (const auto* m = MAP; m->f; m++) if (_wcsicmp(field.c_str(), m->f) == 0) return m->col;
    return field;
}
std::wstring SortSql(const std::wstring& field, bool asc) {
    /* 参照 XjsSortSql: 链尾排序段不带 WHERE —— `WHERE 1=1 ORDER BY` 在 Qt 引擎实测回 0 行
       (2026-12-02), 参照用的是 `SELECT * FROM alltable ORDER BY ...`。 */
    return L"SELECT * FROM alltable ORDER BY " + SortSqlCol(field) + (asc ? L" ASC" : L" DESC");
}

/* 参照 XjsTypeExprSql：跑 Qt 侧"分类 → 后缀"表（FileType 列未落值时按后缀最稳） */
std::wstring TypeExprSql(const std::wstring& raw) {
    const std::wstring s = XjsNlScopeStrip(raw);
    if (s.empty()) return std::wstring();
    const std::vector<std::wstring> names = XjsNlHostTypeNames();
    std::vector<std::wstring> posExt, negExt, posType, negType;
    bool posDir = false, negDir = false;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == L' ' || s[i] == L',' || s[i] == L'，' || s[i] == L'、' ||
                                s[i] == L';' || s[i] == L'；' || s[i] == L'|')) i++;
        size_t j = i;
        while (j < s.size() && s[j] != L' ' && s[j] != L',' && s[j] != L'，' && s[j] != L'、' &&
               s[j] != L';' && s[j] != L'；' && s[j] != L'|') j++;
        std::wstring term = s.substr(i, j - i);
        i = j;
        if (term.empty()) continue;
        bool notf = false;
        static const wchar_t* const NEG[] = { L"!", L"！", L"非", L"不含", L"not", nullptr };
        for (const wchar_t* const* p = NEG; *p; p++) {
            const size_t n = wcslen(*p);
            if (term.size() >= n && _wcsnicmp(term.c_str(), *p, n) == 0) { notf = true; term.erase(0, n); break; }
        }
        if (term == L"文件夹" || term == L"目录") {
            (notf ? negDir : posDir) = true;
            continue;
        }
        std::vector<std::wstring> exts = XjsNlHostTypeExts(term);
        if (!exts.empty()) {
            for (auto& e : exts) (notf ? negExt : posExt).push_back(e);
            /* 分类同时按 FileType 命中：扩展名列保留原始大小写，仅靠 lower(Ext) 的
               IN 路径在大库上会漏掉大写后缀（SQL-014）；FileType 已由加载/扫描按
               当前筛选表重算，和顶部筛选同一口径。 */
            (notf ? negType : posType).push_back(term);
            continue;
        }
        bool hit = false;
        for (const auto& n : names) if (_wcsicmp(n.c_str(), term.c_str()) == 0) { hit = true; break; }
        if (!hit) return std::wstring();
        (notf ? negType : posType).push_back(term);
    }
    if (posExt.empty() && negExt.empty() && posType.empty() && negType.empty() && !posDir && !negDir)
        return std::wstring();
    std::wstring pos;
    auto addOr = [&pos](const std::wstring& one) {
        if (!pos.empty()) pos += L" OR ";
        pos += L"(" + one + L")";
    };
    if (posDir) addOr(L"IsDir = 1");
    if (!posExt.empty()) {
        std::wstring list;
        for (const auto& e : posExt) { if (!list.empty()) list += L","; list += SqlLit(e); }
        addOr(L"lower(Ext) IN (" + list + L") AND IsDir = 0");
    }
    if (!posType.empty()) {
        std::wstring list;
        for (const auto& e : posType) { if (!list.empty()) list += L","; list += SqlLit(e); }
        addOr(L"FileType IN (" + list + L")");
    }
    std::wstring neg;
    if (negDir) neg = L"IsDir != 1";
    if (!negExt.empty()) {
        std::wstring list;
        for (const auto& e : negExt) { if (!list.empty()) list += L","; list += SqlLit(e); }
        if (!neg.empty()) neg += L" AND ";
        neg += L"lower(Ext) NOT IN (" + list + L")";
    }
    if (!negType.empty()) {
        std::wstring list;
        for (const auto& e : negType) { if (!list.empty()) list += L","; list += SqlLit(e); }
        if (!neg.empty()) neg += L" AND ";
        neg += L"FileType NOT IN (" + list + L")";
    }
    std::wstring w;
    if (!pos.empty()) w = pos;
    if (!neg.empty()) { if (!w.empty()) w += L" AND "; w += neg; }
    if (w.empty()) return std::wstring();
    return SqlHeadW() + w;
}

/* 参照 XjsAttrExprSql。值里的 `||` = 跨属性并集 (`隐藏||系统`)：
   每组内部仍按空格/逗号/`|` 做 AND，组间 OR；没有 `||` 的老值保持原样。 */
std::wstring AttrExprSql(const std::wstring& raw) {
    const std::wstring s = XjsNlScopeStrip(raw);
    if (s.empty()) return std::wstring();
    std::vector<std::wstring> groups;
    size_t start = 0;
    for (;;) {
        const size_t p = s.find(L"||", start);
        if (p == std::wstring::npos) { groups.push_back(s.substr(start)); break; }
        groups.push_back(s.substr(start, p - start));
        start = p + 2;
    }
    auto groupSql = [](const std::wstring& group, std::wstring* expr) -> bool {
        std::wstring pos, neg;
        size_t i = 0;
        while (i < group.size()) {
            while (i < group.size() && (group[i] == L' ' || group[i] == L',' || group[i] == L'，' ||
                                       group[i] == L'、' || group[i] == L';' || group[i] == L'；' ||
                                       group[i] == L'|')) i++;
            size_t j = i;
            while (j < group.size() && group[j] != L' ' && group[j] != L',' && group[j] != L'，' &&
                   group[j] != L'、' && group[j] != L';' && group[j] != L'；' && group[j] != L'|') j++;
            std::wstring term = group.substr(i, j - i);
            i = j;
            if (term.empty()) continue;
            bool notf = false;
            wchar_t c = 0;
            if (!XjsNlAttrTermLetter(term, &notf, &c)) return false;
            if (!c) return false;
            if (notf) { if (neg.find(c) == std::wstring::npos) neg += c; }
            else { if (pos.find(c) == std::wstring::npos) pos += c; }
        }
        std::wstring w;
        for (const wchar_t c : pos) {
            if (!w.empty()) w += L" AND ";
            w += L"FAttr ~ '" + std::wstring(1, c) + L"'";
        }
        for (const wchar_t c : neg) {
            if (!w.empty()) w += L" AND ";
            w += L"FAttr !~ '" + std::wstring(1, c) + L"'";
        }
        if (w.empty()) return false;
        *expr = w;
        return true;
    };
    std::wstring all;
    for (const std::wstring& group : groups) {
        std::wstring expr;
        if (!groupSql(group, &expr)) return std::wstring();
        if (!all.empty()) all += L" OR ";
        if (groups.size() > 1) all += L"(" + expr + L")";
        else all += expr;
    }
    if (all.empty()) return std::wstring();
    return SqlHeadW() + all;
}

/* 统计列排序钉里"这一颗拿去排序的列"（参照 XjsStatSortColumn） */
std::wstring StatSortColumn(const std::wstring& raw) {
    std::vector<XjsNlContainPart> parts;
    if (!XjsNlContainParts(raw, &parts) || parts.empty()) return std::wstring();
    return XjsNlStatColumnName(parts.front().subject, parts.front().statKind);
}

int WordMode(int stored) {
    /* -1 = 跟随窗口；宿主层没有窗口状态 → 通配符（只影响 NAME 的正则/通配标记） */
    return stored >= 0 ? stored : XMODE_WILDCARD;
}

const wchar_t* ModeName(int mode) {
    static const wchar_t* const N[] = { L"通配符", L"正则", L"SQL", L"Lua", L"Lua" };
    return (mode >= 0 && mode < 5) ? N[mode] : L"通配符";
}

const wchar_t* TargetWord(int target) {
    switch (target) {
        case XJT_PATH: return L"路径";
        case XJT_FULLNAME: return L"完整文件名";
        case XJT_STEM: return L"主文件名";
        case XJT_EXT: return L"扩展名";
        default: return L"";
    }
}

std::wstring DimLabel(int xqdDim) {
    switch (xqdDim) {
        case XQD_NAME: return L"文件名";
        case XQD_CONTENT: return L"文件内容";
        case XQD_CTIME: return L"创建时间";
        case XQD_MTIME: return L"修改时间";
        case XQD_ATIME: return L"访问时间";
        case XQD_SIZE: return L"文件大小";
        case XQD_TYPE: return L"分类";
        case XQD_ATTR: return L"文件属性";
        case XQD_SCORE: return L"文件评分";
        case XQD_SORT: return L"排序";
        case XQD_PATH: return L"路径";
        case XQD_EXT: return L"扩展名";
        case XQD_SQL: return L"SQL";
        case XQD_CONTAIN: return L"包含";
        case XQD_STAT: return L"统计";
        case XQD_GROUP: return L"分组";
        case XQD_DEPTH: return L"层数";
        case XQD_DOCCOUNT: return L"目录计数";
        default: return L"一句话";
    }
}

std::wstring DimAlias(int xqdDim) {
    switch (xqdDim) {
        case XQD_NAME: return L"文件名";
        case XQD_CONTENT: return L"文件内容";
        case XQD_CTIME: return L"创建时间";
        case XQD_MTIME: return L"修改时间";
        case XQD_ATIME: return L"访问时间";
        case XQD_SIZE: return L"大小";
        case XQD_TYPE: return L"分类";
        case XQD_ATTR: return L"属性";
        case XQD_SCORE: return L"评分";
        case XQD_SORT: return L"排序";
        case XQD_PATH: return L"路径";
        case XQD_EXT: return L"扩展名";
        case XQD_SQL: return L"SQL";
        case XQD_CONTAIN: return L"包含";
        case XQD_STAT: return L"统计";
        case XQD_GROUP: return L"分组";
        case XQD_DEPTH: return L"层数";
        case XQD_DOCCOUNT: return L"目录计数";
        default: return L"一句话";
    }
}

/* 值里含空格时加引号（与参照 XjsDimQuoteValue 的显示口径同义） */
std::wstring QuoteValue(const std::wstring& v) {
    if (v.find(L' ') == std::wstring::npos) return v;
    return L"\"" + v + L"\"";
}

} // namespace

/* 包含/统计的 Lua 访问器 → 可选索引列（列名与 xjs_db_IsFieldEnabled 的取值对得上）。
   顺序 = 一颗脚本同时读多列时先说哪一列（TagMake 只报第一列 = 用户先修最直接的那颗） */
static const struct { const wchar_t* token; const wchar_t* field; } kLuaFieldDeps[] = {
    { L"db.size(",   L"文件大小" }, { L"db.rating(", L"文件评分" }, { L"db.attr(", L"文件属性" },
    { L"db.ctime(",  L"创建时间" }, { L"db.mtime(",  L"修改时间" }, { L"db.atime(", L"访问时间" },
    { NULL, NULL }
};

const wchar_t* XjsNlLuaFieldDep(const std::wstring& lua) {
    if (lua.empty()) return nullptr;
    for (const auto* d = kLuaFieldDeps; d->token; d++)
        if (lua.find(d->token) != std::wstring::npos) return d->field;
    return nullptr;
}

void XjsNlHostSetProbes(XjsNlFieldProbe field, XjsNlPathProbe path, XjsNlFolderProbe folder) {
    std::lock_guard<std::mutex> lk(g_probeMutex);
    g_fieldProbe = std::move(field);
    g_pathProbe = std::move(path);
    g_folderProbe = std::move(folder);
    g_nlCacheEpoch.fetch_add(1);
}

void XjsNlHostSetSortFieldsProbe(XjsNlSortFieldsProbe probe) {
    std::lock_guard<std::mutex> lk(g_probeMutex);
    g_sortFieldsProbe = std::move(probe);
    g_nlCacheEpoch.fetch_add(1);
}

void XjsNlHostSetTypeNames(std::vector<std::wstring> names) {
    std::lock_guard<std::mutex> lk(g_typeMutex);
    g_typeNames = std::move(names);
    g_typeNamesLoaded = true;
    g_nlCacheEpoch.fetch_add(1);
}

std::vector<std::wstring> XjsNlHostTypeNames() {
    std::lock_guard<std::mutex> lk(g_typeMutex);
    if (g_typeNamesLoaded) return g_typeNames;
    return DefaultTypeNames();
}

std::vector<std::wstring> XjsNlHostTypeExts(const std::wstring& name) {
    return TypeExts(name);
}

void XjsNlHostSetDict(std::vector<XjsNlAiDictItem> items) {
    std::lock_guard<std::mutex> lk(g_dictMutex);
    g_aiDict = std::move(items);
    g_nlCacheEpoch.fetch_add(1);
}

bool XjsNlAiRegexNameOfHost(int dim, const std::wstring& value, std::wstring* name) {
    std::lock_guard<std::mutex> lk(g_dictMutex);
    return XjsNlAiRegexNameOf(dim, value, name, g_aiDict.empty() ? nullptr : &g_aiDict);
}

bool XjsNlDimAvailable(int xqdDim) {
    switch (xqdDim) {
        case XQD_CTIME: return FieldOn(L"创建时间");
        case XQD_MTIME: return FieldOn(L"修改时间");
        case XQD_ATIME: return FieldOn(L"访问时间");
        case XQD_SIZE:  return FieldOn(L"文件大小");
        case XQD_ATTR:  return FieldOn(L"文件属性");
        case XQD_SCORE: return FieldOn(L"文件评分");
        default: break;
    }
    return true;
}

bool XjsNlTagSortColumn(const XjsNlTagSpec& t, std::wstring* col, int* asc) {
    if (!col || !asc) return false;
    if (t.dim != XQD_STAT || t.sort < 0 || t.litMode != XMODE_LUA || t.litWord.empty()) return false;
    const std::wstring c = StatSortColumn(t.value);
    if (c.empty() || t.litWord.find(c) == std::wstring::npos) return false;
    *col = c;
    *asc = t.sort;
    return true;
}

void XjsNlTagMake(XjsNlTagSpec& t, int dim, std::wstring value) {
    /* 第三参按值传：开头抹平整颗，但保留 match/target/sort（与参照同一条坑） */
    const int keepMatch = t.match;
    const int keepTgt = t.target;
    const int keepSort = t.sort;
    t = XjsNlTagSpec();
    t.match = keepMatch;
    t.target = keepTgt;
    t.sort = keepSort;
    t.dim = dim;
    t.value = std::move(value);
    t.litMode = WordMode(keepMatch);
    t.lit = true;

    if (dim == XQD_GROUP) {
        const int td = XjsNlGroupTimeDim(t.value);
        const wchar_t* fk = XjsNlGroupFieldKey(t.value);
        const bool off = (td != 0 && !XjsNlDimAvailable(td)) || (fk && !FieldOn(fk));
        if (off) { t.fieldOff = true; return; }
    } else if (!XjsNlDimAvailable(dim)) {
        t.fieldOff = true;
        return;
    }
    if (t.value.empty()) return;

    switch (dim) {
        case XQD_AI:
            t.lit = false;
            return;
        case XQD_NAME:
            t.litMode = WordMode(keepMatch);
            t.litWord = t.value;
            return;
        case XQD_CONTENT: {
            /* 内容档一律走 SQL：FileContent 没有正则后端；正则在内容档只在“或”这一窄形上
               由下面的 LIKE…OR 承接。正文否定暂不支持（引擎内容扫描不是 SQL 否定语义），
               拆句层保持原有的读不懂/红字，不在这里假装能查。 */
            t.match = XMODE_SQL;
            t.target = -1;
            t.litMode = XMODE_SQL;
            const std::wstring v = XjsNlTrimWs(t.value);
            /* 正文档的方位锚（`正文以TODO开头` / `正文以TODO结尾`）在拆句器里是
               `^TODO` / `TODO$`；宿主这边是 LIKE，必须把它翻成前缀/后缀通配，
               否则会把 `^`/`$` 当正文字符串搜（b168 实测的假条件）。 */
            {
                const bool head = v.size() > 1 && v.front() == L'^';
                const bool tail = v.size() > 1 && v.back() == L'$';
                if (head || tail) {
                    std::wstring body = v;
                    if (head) body.erase(0, 1);
                    if (tail) body.pop_back();
                    body = XjsNlTrimWs(body);
                    if (!body.empty()) {
                        const std::wstring esc = LikeBody(body);
                        if (head && tail) {
                            t.litWord = SqlHeadW() + L"FileContent LIKE " + SqlLit(esc);
                        } else if (head) {
                            t.litWord = SqlHeadW() + L"FileContent LIKE " + SqlLit(esc + L"%");
                        } else {
                            t.litWord = SqlHeadW() + L"FileContent LIKE " + SqlLit(L"%" + esc);
                        }
                        return;
                    }
                }
            }
            /* `(?:a)|(?:b)|(?:c)` → LIKE 的 OR 链；每段正文都要过 LikeBody 转义 */
            if (v.size() > 5 && v.compare(0, 3, L"(?:") == 0 && v.back() == L')') {
                std::wstring sql;
                bool ok = true;
                size_t start = 3;
                const size_t end = v.size() - 1;
                while (true) {
                    const size_t sepPos = v.find(L")|(?:", start);
                    const size_t partEnd = (sepPos == std::wstring::npos || sepPos > end) ? end : sepPos;
                    const std::wstring part = v.substr(start, partEnd - start);
                    if (part.empty()) { ok = false; break; }
                    if (!sql.empty()) sql += L" OR ";
                    sql += L"FileContent LIKE " + SqlLit(L"%" + LikeBody(part) + L"%");
                    if (partEnd == end) break;
                    start = partEnd + 5;
                    if (start >= end) { ok = false; break; }
                }
                if (ok && !sql.empty()) {
                    t.litWord = SqlHeadW() + L"(" + sql + L")";
                    return;
                }
            }
            t.litWord = SqlHeadW() + L"FileContent LIKE " + SqlLit(L"%" + LikeBody(v) + L"%");
            return;
        }
        case XQD_CTIME:
        case XQD_MTIME:
        case XQD_ATIME: {
            const char* col = dim == XQD_CTIME ? "CreateTime" : (dim == XQD_MTIME ? "ModTime" : "AccessTime");
            t.litMode = XMODE_SQL;
            t.litWord = XjsNlUtf8To16(XjsNlTimeSql(col, t.value).c_str());
            return;
        }
        case XQD_SIZE:
            t.litMode = XMODE_SQL;
            t.litWord = XjsNlUtf8To16(XjsNlSizeSql("Size", t.value).c_str());
            return;
        case XQD_SCORE:
            t.litMode = XMODE_SQL;
            t.litWord = XjsNlUtf8To16(XjsNlScoreSql("Score", t.value).c_str());
            return;
        case XQD_ATTR:
            t.litMode = XMODE_SQL;
            t.litWord = AttrExprSql(t.value);
            return;
        case XQD_TYPE:
            t.litMode = XMODE_SQL;
            t.litWord = TypeExprSql(t.value);
            return;
        case XQD_EXT:
            t.litMode = XMODE_SQL;
            t.litWord = XjsNlUtf8To16(XjsNlExtSql("Ext", t.value, true).c_str());
            return;
        case XQD_SORT: {
            std::wstring field;
            bool asc = false;
            /* 字段表 = 引擎现查（参照 XjsSortFieldOf→XjsSortFieldList）：索引里没开的列认不出 =
               litWord 留空，值段红字、不入链。问不到表（空：没结果对象 / 加载遍历 / 写锁忙）
               同样按“认不出”处理 —— 参照 XjsSortFieldOf 首步 `names.empty() → false`；
               退回内置规范字段表会把索引没开的列重新放行（绿字 + 静默 0 条，2026-12-18 实锤）。
               探针忙时会回上一次真快照（平台侧已做），不会因一次写锁闪红。 */
            const std::vector<std::wstring> names = SortFieldNames();
            if (names.empty()) return;
            if (XjsNlSortField(names, t.value, &field, &asc) && !field.empty()) {
                t.litMode = XMODE_SQL;
                t.litWord = SortSql(field, asc);
                t.asc = asc ? 1 : 0;
            }
            return;
        }
        case XQD_SQL:
            t.litMode = XMODE_SQL;
            t.litWord = SqlQueryOf(t.value);
            return;
        case XQD_GROUP:
            t.litMode = XMODE_SQL;
            t.litWord = SqlQueryOf(XjsNlUtf8To16(XjsNlGroupSql(t.value).c_str()));
            return;
        case XQD_CONTAIN: {
            t.litMode = XMODE_LUA;
            t.litWord = XjsNlContainLua(t.value);
            /* 脚本读可选列（大文件 / 评分高于3 / 隐藏文件 / 昨天下载的）：列没开 = 这条件不可执行。
               不闸的话 Lua 拿默认 0 跑完 = 绿字 + 一条不中，用户看不出是索引缺列 */
            if (const wchar_t* dep = XjsNlLuaFieldDep(t.litWord))
                if (!FieldOn(dep)) { t.fieldOff = true; t.litWord.clear(); }
            return;
        }
        case XQD_STAT: {
            t.litMode = XMODE_LUA;
            t.litWord = XjsNlStatLua(t.value);
            /* 同包含档：求和那几行读 db.size（没开 Size 时参照是绿字 + “总大小 0 B”） */
            if (const wchar_t* dep = XjsNlLuaFieldDep(t.litWord))
                if (!FieldOn(dep)) { t.fieldOff = true; t.litWord.clear(); }
            return;
        }
        case XQD_DEPTH:
            t.litMode = XMODE_SQL;
            t.litWord = XjsNlUtf8To16(XjsNlDepthSql(t.value).c_str());
            return;
        case XQD_DOCCOUNT:
            t.litMode = XMODE_SQL;
            t.litWord = XjsNlUtf8To16(XjsNlDocCountSql(t.value).c_str());
            return;
        case XQD_PATH: {
            /* 钉过匹配方式/目标 = 值是一条模式（与参照同一条分支） */
            if (t.match >= 0 || t.target >= 0) {
                t.litWord = t.value;
                t.litMode = WordMode(t.match);
                return;
            }
            std::wstring w;
            if (PathListWord(t.value, &w)) {
                t.litWord = w;
                t.litMode = XMODE_WILDCARD;
            } else {
                std::wstring sql, shown;
                if (PathNegSql(t.value, &sql, &shown)) {
                    t.litWord = sql;
                    t.litMode = XMODE_SQL;
                    t.displayLabel = L"路径";
                    t.display = shown;
                }
            }
            return;
        }
        default:
            /* XQD_WORD：值本身就是关键词段 */
            t.litWord = t.value;
            return;
    }
}

bool XjsNlSentenceParse(const std::wstring& text, XjsNlSentenceInfo* out) {
    if (!out) return false;
    *out = XjsNlSentenceInfo();
    if (text.empty()) { out->parseOk = true; return true; }

    /* 已知会被别的档位误读、但本机索引确实撑不起的整句：直接按“字段未开启/无此维”
       回失败，不能让它静默掉成别的条件（b164 审计实测：`按文件属性分组` 会变成
       `文件属性 降序` + `修改日期=天`）。只在字段没开时挡，不改变开字段后的能力。 */
    if (!XjsNlDimAvailable(XQD_ATTR) &&
        (text == L"按属性分组" || text == L"按文件属性分组" ||
         text == L"按属性统计" || text == L"按文件属性统计")) {
        out->parseOk = false;
        out->err = L"文件属性";
        out->errKind = XJS_AIERR_FIELD;
        out->errText = out->err;
        return true;
    }
    if (text == L"按修改日期看半年") {
        out->parseOk = false;
        out->err = L"半年";
        out->errKind = XJS_AIERR_NO_DIM_OTHER;
        out->errText = out->err;
        return true;
    }

    const unsigned epoch = g_nlCacheEpoch.load(std::memory_order_relaxed);
    const long long bucket = (long long)(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() / 2000);
    for (const NlSentenceMemo& m : g_nlMemo) {
        if (m.epoch == epoch && m.bucket == bucket && m.key == text) {
            *out = m.info;
            return true;
        }
    }

    std::vector<XjsNlAiCond> conds;
    std::wstring err;
    int errKind = XJS_AIERR_PARSE;
    std::vector<XjsNlAiDictItem> dict;
    {
        std::lock_guard<std::mutex> lk(g_dictMutex);
        dict = g_aiDict;
    }
    const std::vector<std::wstring> typeNames = XjsNlHostTypeNames();
    XjsNlAiFields fields;
    fields.mtime = XjsNlDimAvailable(XQD_MTIME);
    fields.ctime = XjsNlDimAvailable(XQD_CTIME);
    fields.atime = XjsNlDimAvailable(XQD_ATIME);
    fields.pathProbe = PathProbe;
    out->parseOk = XjsNlAiSplit(text, &conds, &err, &errKind, &typeNames,
                                dict.empty() ? nullptr : &dict, &fields);
    out->err = err;
    out->errKind = errKind;

    for (const XjsNlAiCond& c : conds) {
        int use = c.dim;
        XjsNlTagSpec nt;
        nt.match = c.pin;
        nt.target = c.target;
        /* 整名形状正则比**主文件名** (2026-12-03 用户口径"要做好区分, 扩展名和主文件名"):
           锚在头/尾的正则在说"整个名字长什么样" (`所有字符都是数字` / `以数字和字母结尾`),
           拿完整文件名比会被 `.txt` 搅乱; 无锚的字面量/包含形不钉, 照旧全名比 ——
           `文件名包含报告.docx` 也要能中。显式段主语 (完整文件名/路径) 已带 target, 不动 */
        if (nt.target < 0 && c.dim == XQD_NAME && c.pin == XMODE_REGEX && !c.value.empty() &&
            (c.value.front() == L'^' || c.value.back() == L'$')) {
            nt.target = XJT_STEM;
            /* 正则里带**转义点** = 整名写着扩展名 (`^report\.docx$` 的"文件名等于report.docx"):
               那是完整文件名的等号形, 钉回完整名比对 —— 钉主文件名反而恒 0 */
            if (c.value.find(L"\\.") != std::wstring::npos) nt.target = XJT_FULLNAME;
            /* `[^.]` = "名字里有没有点" 的整名判据 (`没有扩展名` 的 `^[^.]+$`):
               点的有无说的是**整个文件名**, 拿主名比会把 `report.docx` 的 report 也算进"没有扩展名"
               (2026-12-03 实测 3,650,037 vs 正确 1,042,363) */
            else if (c.value.find(L"[^.]") != std::wstring::npos) nt.target = XJT_FULLNAME;
        }
        nt.sort = (c.dim == XQD_STAT && c.sortDir != -2) ? c.sortDir : -1;
        if (XjsNlDimAvailable(use)) {
            XjsNlTagMake(nt, use, c.value);
            nt.display = c.display;
            nt.displayLabel = c.displayLabel;
            if (nt.fieldOff) out->fieldErr = DimLabel(c.dim);
        } else {
            /* 时间三档互为等价档（与参照 XjsAiDimFallBack 同一条）：首选列没开就换兄弟列 */
            bool fell = false;
            if (c.dim == XQD_CTIME || c.dim == XQD_MTIME || c.dim == XQD_ATIME) {
                const int sib[3] = { XQD_MTIME, XQD_CTIME, XQD_ATIME };
                for (const int alt : sib) {
                    if (alt == c.dim || !XjsNlDimAvailable(alt)) continue;
                    XjsNlTagSpec probe;
                    probe.match = c.pin;
                    probe.target = c.target;
                    XjsNlTagMake(probe, alt, c.value);
                    if (probe.litWord.empty()) continue;
                    nt = probe;
                    use = alt;
                    fell = true;
                    break;
                }
            }
            if (!fell) { out->fieldErr = DimLabel(c.dim); continue; }
        }
        bool dup = false;
        for (const XjsNlTagSpec& e : out->tags) {
            if (e.dim == use && e.target == nt.target &&
                _wcsicmp(e.value.c_str(), nt.value.c_str()) == 0) { dup = true; break; }
        }
        if (dup) continue;
        out->tags.push_back(nt);
    }
    out->errText = out->parseOk ? out->fieldErr : (out->err.empty() ? text : out->err);
    NlSentenceMemo& slot = g_nlMemo[g_nlMemoNext++ % 8];
    slot.key = text; slot.epoch = epoch; slot.bucket = bucket; slot.info = *out;
    return true;
}

const wchar_t* XjsNlErrName(int kind) {
    switch (kind) {
        case XJS_AIERR_FIELD: return L"字段未开启";
        case XJS_AIERR_NO_DIM: return L"索引无此列";
        case XJS_AIERR_NO_DIM_OTHER: return L"索引无此列";
        case XJS_AIERR_TIME_PENDING: return L"时间还没到";
        case XJS_AIERR_PATH_MISSING: return L"路径不存在";
        default: return L"没读懂";
    }
}

const wchar_t* XjsNlErrDesc(int kind) {
    switch (kind) {
        case XJS_AIERR_FIELD:
            return L"条件成立，但它要查的那一列没有参与索引；请到 设置 → 索引 打开对应字段。";
        case XJS_AIERR_NO_DIM:
            return L"引擎索引里没有这一维，也没有等价的替代写法可推荐。";
        case XJS_AIERR_NO_DIM_OTHER:
            return L"引擎索引里没有这一列（时长/分辨率/页数/作者等）。";
        case XJS_AIERR_TIME_PENDING:
            return L"时间说法落在未来，那一刻还没到；句子读得懂，条件照常运行。";
        case XJS_AIERR_PATH_MISSING:
            return L"句首的绝对路径不在索引库里；不会静默缩成整盘搜，也不会把不存在的那截填进 @路径 胶囊。";
        default:
            return L"这一段没能按现有档位拆成条件；拆句器不会挑近义词替你猜，请换个说法或分成几句。";
    }
}

int XjsNlTagDimOfXqd(int xqdDim) {
    switch (xqdDim) {
        case XQD_AI:       return 1;   /* TD_AI */
        case XQD_NAME:     return 2;
        case XQD_CONTENT:  return 3;
        case XQD_CTIME:    return 4;
        case XQD_MTIME:    return 5;
        case XQD_ATIME:    return 6;
        case XQD_SIZE:     return 7;
        case XQD_TYPE:     return 8;
        case XQD_ATTR:     return 9;
        case XQD_SCORE:    return 10;
        case XQD_SORT:     return 11;
        case XQD_PATH:     return 12;
        case XQD_EXT:      return 13;
        case XQD_SQL:      return 14;
        case XQD_CONTAIN:  return 15;
        case XQD_STAT:     return 16;
        case XQD_GROUP:    return 17;
        case XQD_DEPTH:    return 18;
        case XQD_DOCCOUNT: return 19;
        default:           return 0;
    }
}

int XjsNlXqdOfTagDim(int tagDim) {
    switch (tagDim) {
        case 1:  return XQD_AI;
        case 2:  return XQD_NAME;
        case 3:  return XQD_CONTENT;
        case 4:  return XQD_CTIME;
        case 5:  return XQD_MTIME;
        case 6:  return XQD_ATIME;
        case 7:  return XQD_SIZE;
        case 8:  return XQD_TYPE;
        case 9:  return XQD_ATTR;
        case 10: return XQD_SCORE;
        case 11: return XQD_SORT;
        case 12: return XQD_PATH;
        case 13: return XQD_EXT;
        case 14: return XQD_SQL;
        case 15: return XQD_CONTAIN;
        case 16: return XQD_STAT;
        case 17: return XQD_GROUP;
        case 18: return XQD_DEPTH;
        case 19: return XQD_DOCCOUNT;
        default: return 0;
    }
}

/* ==================== 插件 nl.sentence 回包 ==================== */
std::string XjsNlSentenceJsonUtf8(const std::wstring& input) {
    std::wstring text = XjsNlTrimWs(input, L" \t\r\n");
    static const std::wstring kPrefix = L"@一句话";
    if (text.size() >= kPrefix.size() && text.compare(0, kPrefix.size(), kPrefix) == 0) {
        text = text.substr(kPrefix.size());
        if (!text.empty() && (text[0] == L':' || text[0] == L'：')) text.erase(0, 1);
        text = XjsNlTrimWs(text, L" \t\r\n");
        if (text.size() >= 2 && text.front() == L'"' && text.back() == L'"')
            text = XjsNlTrimWs(text.substr(1, text.size() - 2), L" \t\r\n");
    }

    XjsNlSentenceInfo si;
    XjsNlSentenceParse(text, &si);

    /* 阶段：与界面 QueryJson 同一套权重（内容最后、分组次之、排序再次、其余按链序稳定） */
    struct Seg { const XjsNlTagSpec* tag; int prio; bool content; };
    std::vector<Seg> segs;
    for (const XjsNlTagSpec& t : si.tags) {
        if (t.litWord.empty()) continue;
        int prio = 0;
        if (t.dim == XQD_CONTENT || t.dim == XQD_SQL) { /* SQL 档按内容排最后？参照：内容 -2^31，排序 -2^31+1，其余 0 */
        }
        if (t.dim == XQD_CONTENT) prio = -2147483647 - 1;        /* 读正文恒链尾 */
        else if (t.dim == XQD_GROUP) prio = -2147483647;         /* 分组在排序之后 */
        else if (t.asc >= 0 || t.litWord.find(L"ORDER BY") != std::wstring::npos) prio = -2147483646;
        segs.push_back({ &t, prio, t.dim == XQD_CONTENT });
    }
    std::stable_sort(segs.begin(), segs.end(), [](const Seg& a, const Seg& b) { return a.prio > b.prio; });

    QJsonArray stages;
    for (const Seg& s : segs) {
        QJsonObject o;
        o.insert(QStringLiteral("搜索模式"), Q(ModeName(s.tag->litMode)));
        o.insert(QStringLiteral("搜索词"), Q(s.tag->litWord));
        int tgt = s.tag->target;
        if (s.tag->dim == XQD_PATH && s.tag->match >= 0 && tgt < 0) tgt = XJT_PATH;
        if ((s.tag->litMode == XMODE_WILDCARD || s.tag->litMode == XMODE_REGEX) &&
            tgt > XJT_AUTO && TargetWord(tgt)[0]) {
            o.insert(QStringLiteral("匹配目标"), Q(TargetWord(tgt)));
        }
        std::wstring col;
        int asc = -1;
        if (XjsNlTagSortColumn(*s.tag, &col, &asc) && !col.empty()) {
            o.insert(QStringLiteral("排序字段"), Q(col));
            if (asc == 1) o.insert(QStringLiteral("排序升序"), true);
        }
        stages.push_back(o);
    }
    const QByteArray multi = QJsonDocument(stages).toJson(QJsonDocument::Compact);

    QJsonArray caps;
    std::wstring chain = L"@一句话:" + QuoteValue(text);
    for (const XjsNlTagSpec& t : si.tags) {
        QJsonObject o;
        const std::wstring alias = DimAlias(t.dim);
        const std::wstring shown = alias + L":" + QuoteValue(t.value);   /* 参照 XjsHostedTagText: 不带 @ */
        std::wstring piece = L"@" + shown;
        chain += L" ";
        chain += piece;
        int tgt = t.target;
        if (t.dim == XQD_PATH && t.match >= 0 && tgt < 0) tgt = XJT_PATH;
        std::wstring col;
        int asc = -1;
        const bool sort = XjsNlTagSortColumn(t, &col, &asc);
        o.insert(QStringLiteral("档"), Q(alias));
        o.insert(QStringLiteral("值"), Q(t.value));
        o.insert(QStringLiteral("显示"), Q(shown));
        o.insert(QStringLiteral("人话形"), Q(piece));
        o.insert(QStringLiteral("执行词"), Q(t.litWord));
        o.insert(QStringLiteral("模式"), Q(ModeName(t.litMode)));
        o.insert(QStringLiteral("匹配目标"), Q(TargetWord(tgt)));
        o.insert(QStringLiteral("排序字段"), Q(sort ? col : std::wstring()));
        o.insert(QStringLiteral("排序升序"), sort && asc == 1);
        o.insert(QStringLiteral("字段未开启"), t.fieldOff);
        o.insert(QStringLiteral("成型"), !t.litWord.empty());
        caps.push_back(o);
    }

    const bool hasErr = !si.errText.empty();
    const int kind = hasErr ? (si.parseOk ? XJS_AIERR_FIELD : si.errKind) : XJS_AIERR_PARSE;
    QJsonObject errObj;
    errObj.insert(QStringLiteral("有无"), hasErr);
    errObj.insert(QStringLiteral("种类"), kind);
    errObj.insert(QStringLiteral("名称"), Q(XjsNlErrName(kind)));
    errObj.insert(QStringLiteral("文本"), Q(si.errText));
    errObj.insert(QStringLiteral("说明"), Q(XjsNlErrDesc(kind)));

    QJsonObject root;
    root.insert(QStringLiteral("原句"), Q(text));
    root.insert(QStringLiteral("成功"), !hasErr && !stages.isEmpty());
    root.insert(QStringLiteral("可查询"), !stages.isEmpty());
    root.insert(QStringLiteral("错误"), errObj);
    root.insert(QStringLiteral("胶囊"), caps);
    root.insert(QStringLiteral("阶段"), stages);
    root.insert(QStringLiteral("多重搜索"), QString::fromUtf8(multi));
    root.insert(QStringLiteral("查询类型"), -2);
    root.insert(QStringLiteral("整链人话形"), Q(chain));
    root.insert(QStringLiteral("条件数"), caps.size());
    root.insert(QStringLiteral("成型数"), stages.size());
    return QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString();
}
