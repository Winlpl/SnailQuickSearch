/* xjs_nl_path.cpp — "@路径" 档的盘符短语解析 (C盘 / D盘 / 所有盘 / 系统盘 / 非系统盘 / 除C盘外 …)
 * 契约见 xjs_nl.h, 入口 XjsNlDiskRoots。**假 = 不是盘符短语** (宿主回落绝对路径解析)。
 *
 * 为什么路径档的自然语言只做"盘符级": 目录名是用户机器上的事实, 本地解析器无从得知
 * (`下载` `桌面` 这类已知文件夹宿主已由系统文件夹预设表承担, 见 XjsSysFolders);
 * 而"在哪些盘上搜"是纯本机枚举 (GetLogicalDrives/GetDriveTypeW) 就能答的确定性事实,
 * 且是用户最常打的一句话 (`所有盘` `除了C盘`) —— 这一层放进自然语言模块, 宿主只认盘根表。
 *
 * 铁律同其余各档: **读不懂 = 回假** (红字), 绝不猜。认不出的盘符 (机器上没有 Z 盘却说 `除Z盘外`)
 * 也算读不懂 —— 那是用户打错了, 该红的是那一颗, 不是默默按"全盘"搜。
 *
 * 值写法 (一颗胶囊内):
 *   单盘     C盘 / d盘 (大小写都认, 输出恒大写盘根 `C:\`)
 *   多盘     C盘和D盘 / C盘、D盘 / C盘,D盘 / C盘及E盘 / C盘 D盘 / C盘|D盘
 *   全盘     所有盘 / 全部盘 / 所有磁盘 / 全盘 / 每个盘 …
 *   系统     系统盘 / 系统分区 (系统目录所在盘, GetSystemDirectory 取, 不假定是 C)
 *   非系统   非系统盘 / 除了系统盘 / 系统盘以外 / 系统盘之外的所有盘
 *   按类型   本地盘(固定磁盘) / U盘·可移动磁盘(移动) / 光盘·光驱(CD) / 网络盘·映射盘(远程) / 内存盘·虚拟盘
 *   本机范围 电脑 / 计算机 / 笔记本 / 台式机 / 主机 / 机器 / PC / 这台电脑 / 我的电脑 (= 固定磁盘, 与 本机 同值)
 *   排除     除C盘外 / 除了C盘和D盘以外 / C盘之外 / 非C盘 / 不是C盘 / 所有盘除C盘外
 *   2026-10-19 补齐: 多盘分隔 (、,，/) + - 到 至 ／ 换行) · 所有/全部 + 类型 (所有本地盘/所有U盘/全部硬盘) ·
 *      带"的"的排除 (C盘以外的所有盘 / 除了C盘的所有盘 / C盘以外的盘) · 噪声尾巴
 *      (C盘里的/中的/下的/上的/上面的所有文件 · C盘根目录下 · C盘全部文件/全部) ·
 *      系统所在的盘 / 当前系统盘 · 多重否定
 *      (不是C盘也不是D盘 / 非C盘非D盘 / 非C盘、非D盘 / C盘不是D盘)
 */
#include "xjs_nl.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "xjs_nl_platform.h"   /* XjsTickMs + 盘符枚举 (Qt 移植: 模块自带的平台原语) */

/* ---- 系统文件夹的口语名 → 规范名 (2026-10-22) ----
   用户句子里写 `桌面上的截图` / `下载文件夹里的安装包` / `图片文件夹里的照片`。这一族的**机器路径**
   事实源在宿主 (`XJS_SYS_FOLDERS`: KNOWNFOLDERID + 环境常量)，本模块不查 shell、不猜路径 ——
   只把说法归一成那张表上的规范名，宿主建胶囊时再换成本机真实路径 (本机没有 = 红字)。
   两道防冲突:
   ① `视频` `图片` `音乐` `文档` 既是文件夹也是格式分组词 → 只认**带容器标记**的写法
      (`图片文件夹` / `我的图片` / `文档目录`)；裸格式词不算 (`视频的文件名包含中文` 说的是
      "这些视频的名字"，见 xjs_nl_ai.cpp 所属主语那条口径)。
   ② `下载` / `windows` 这类动词或通用词同样要求带标记 (`下载文件夹` / `Windows目录`) */
static const struct { const wchar_t* canon; const wchar_t* alias; } XJS_NL_SYS_FOLDERS[] = {
    { L"桌面", L"桌面" }, { L"桌面", L"我的桌面" }, { L"桌面", L"desktop" },
    { L"下载", L"下载文件夹" }, { L"下载", L"下载目录" }, { L"下载", L"我的下载" }, { L"下载", L"downloads" },
    { L"文档", L"文档文件夹" }, { L"文档", L"文档目录" }, { L"文档", L"我的文档" }, { L"文档", L"documents" },
    /* 内部并列候选形：`文档` 裸词会被格式词闸挡下，三文件夹并集需要在方括号里
       仍按系统文件夹档解析；`文档夹` 只由归一化器生成，不是面向用户的别名。 */
    { L"文档", L"文档夹" },
    { L"图片", L"图片文件夹" }, { L"图片", L"图片目录" }, { L"图片", L"我的图片" }, { L"图片", L"相册" },
    { L"图片", L"相册目录" }, { L"图片", L"pictures" }, { L"图片", L"图片夹" },
    { L"音乐", L"音乐文件夹" }, { L"音乐", L"音乐目录" }, { L"音乐", L"我的音乐" }, { L"音乐", L"music" },
    { L"音乐", L"音乐夹" },
    { L"视频", L"视频文件夹" }, { L"视频", L"视频目录" }, { L"视频", L"我的视频" }, { L"视频", L"影片文件夹" },
    { L"视频", L"videos" }, { L"视频", L"视频夹" },
    { L"用户目录", L"用户目录" }, { L"用户目录", L"用户文件夹" }, { L"用户目录", L"主目录" },
    { L"用户目录", L"个人文件夹" }, { L"用户目录", L"profile" },
    { L"收藏夹", L"收藏夹" }, { L"收藏夹", L"favorites" },
    { L"启动菜单", L"启动菜单" }, { L"启动菜单", L"start menu" },
    /* 最近文档 (Windows Recent, .lnk 聚合): 宿主 ENV 表同批补了对应键 (2026-11-13)；
       Linux/macOS 没有统一目录，探针回空，这句话在这些平台上自然不成立。 */
    { L"最近文档", L"最近文档" }, { L"最近文档", L"最近使用的文件" }, { L"最近文档", L"recent" },
    { L"回收站", L"回收站" }, { L"回收站", L"recycle bin" }, { L"回收站", L"垃圾桶" },
#if defined(__APPLE__)
    /* macOS 的 Finder 叫「废纸篓」，不是 Windows 口径的「回收站」。 */
    { L"回收站", L"废纸篓" },
#endif
    { L"程序文件", L"程序文件夹" }, { L"程序文件", L"程序目录" }, { L"程序文件", L"安装目录" },
#if defined(_WIN32)
    /* 下面这些是 Windows 专用说法；别的平台上系统目录不是 Windows/System32，
       不能把 `windows目录` 悄悄解析成 /usr，也不能把 `system32` 解析成 /usr/lib。 */
    { L"程序文件", L"program files" },
    { L"系统目录", L"windows目录" }, { L"系统目录", L"windows文件夹" },
    { L"系统文件", L"system32" }, { L"系统文件", L"system32文件夹" },
#endif
    { L"系统目录", L"系统目录" },
    { L"系统文件", L"系统文件夹" },
    { L"临时目录", L"临时目录" }, { L"临时目录", L"临时文件夹" }, { L"临时目录", L"temp" },
    { L"onedrive", L"onedrive" }, { L"onedrive", L"onedrive目录" }, { L"onedrive", L"onedrive文件夹" },
    { NULL, NULL }
};
/* 整串比对 (方位壳与 `的` 由调用方先剥: XjsAiTryPath 的头壳循环做过一道) */
bool XjsNlSysFolderCanon(const std::wstring& raw, std::wstring* canon) {
    std::wstring s = XjsNlTrim(raw);
    for (auto& c : s) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c + 32);
    if (s.empty()) return false;
    for (const auto* e = XJS_NL_SYS_FOLDERS; e->canon; e++)
        if (s == e->alias) { *canon = e->canon; return true; }
    return false;
}
/* 这一串是不是**规范名本身** (拆句器给出的就是规范名, 宿主按它查本机路径):
   规范名单独给一个判据, 是为了让"alias 必须带 文件夹/目录/我的 那一族标记"这条闸保持严格 ——
   裸 `图片` / `视频` 仍归扩展名分组词, 不能因为"它也是规范名"就被路径档认走 */
bool XjsNlSysFolderIsCanon(const std::wstring& name) {
    for (const auto* e = XJS_NL_SYS_FOLDERS; e->canon; e++)
        if (_wcsicmp(name.c_str(), e->canon) == 0) return true;
    return false;
}

/* ---- 本机盘符枚举 (bit 0..25 = A..Z; 枚举到但类型未知/无根目录的跳过) ---- */
struct XjsNlDrive { wchar_t letter; UINT type; };
static std::vector<XjsNlDrive> XjsNlDrives() {
    /* GetDriveTypeW 在断连的网络盘/虚拟盘/读卡器上可能**阻塞几十毫秒**, 而拆句器一次失败
       要在几十个候选切位上反复问盘符表 —— 进程级 2 秒 TTL 缓存: 盘符插拔是分钟级事件,
       对交互无感; 读路径走 atomic<shared_ptr> 无锁 (语料 runner 十几个线程并发解析,
       读快照比拿锁拷贝省一个串行点)。 */
    struct Snap { unsigned long long tick; std::vector<XjsNlDrive> v; };
#if defined(_MSC_VER)
    /* MSVC C++20 的 atomic<shared_ptr> 已可用；旧的 atomic_load/store_explicit
       在 C++20 被标记 deprecated，会在 /W4 下刷 STL4029。 */
    static std::atomic<std::shared_ptr<const Snap>> cache;
    auto loadSnap = [&] { return cache.load(std::memory_order_acquire); };
    auto storeSnap = [&](std::shared_ptr<const Snap> p) {
        cache.store(std::move(p), std::memory_order_release);
    };
#else
    /* Apple libc++ 16 还没有 atomic<shared_ptr> 特化，只能用自由函数。 */
    static std::shared_ptr<const Snap> cache;
    auto loadSnap = [&] {
        return std::atomic_load_explicit(&cache, std::memory_order_acquire);
    };
    auto storeSnap = [&](std::shared_ptr<const Snap> p) {
        std::atomic_store_explicit(&cache, std::move(p), std::memory_order_release);
    };
#endif
    static std::mutex mtx;
    const unsigned long long now = XjsTickMs();
    {
        const std::shared_ptr<const Snap> p = loadSnap();
        if (p && p->tick && now - p->tick < 2000) return p->v;
    }
    std::vector<XjsNlDrive> v;
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (!(mask & (1u << i))) continue;
        const wchar_t root[4] = { (wchar_t)(L'A' + i), L':', L'\\', L'\0' };
        const UINT t = GetDriveTypeW(root);
        if (t == DRIVE_NO_ROOT_DIR || t == DRIVE_UNKNOWN) continue;
        v.push_back({ (wchar_t)(L'A' + i), t });
    }
    {
        std::lock_guard<std::mutex> lk(mtx);   /* 重建互斥: 并发过期时只建一份 */
        const std::shared_ptr<const Snap> p = loadSnap();
        if (p && p->tick && now - p->tick < 2000) return p->v;
        storeSnap(std::make_shared<const Snap>(Snap{ now, std::move(v) }));
    }
    const std::shared_ptr<const Snap> p = loadSnap();
    return p ? p->v : std::vector<XjsNlDrive>();
}
/* 系统目录所在盘 (C:\WINDOWS\System32 → C)。取不到回 0 = 没法按"系统盘"解释 */
static wchar_t XjsNlSysDrive() {
    wchar_t dir[MAX_PATH] = { 0 };
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return 0;
    if (!iswalpha(dir[0]) || dir[1] != L':') return 0;
    return (wchar_t)towupper(dir[0]);
}

/* ---- 整句关键词表 (按驱动器类型的"这一类盘") ---- */
static const wchar_t* const K_ALL[] = {      /* 所有盘 (含移动/光盘/网络, 用户说"所有"就是所有) */
    L"所有盘", L"全部盘", L"所有盘符", L"全部盘符", L"所有磁盘", L"全部磁盘",
    L"所有驱动器", L"全部驱动器", L"所有分区", L"全部分区",
    L"所有卷", L"全部卷", L"全盘", L"整盘", L"每个盘", L"各个盘", L"每块盘", L"任何盘", L"任意盘",
    /* 带"的"的强调形全族 (`@路径:所有的盘` 曾红 —— WHOLE 剥除表把 所有的 剥掉后只剩光杆
       类别词谁也不认; `所有的硬盘` 反而绿, 硬盘 自己是 K_LOCAL 整词。2026-10-29 补,
       与 WHOLE 剥除表的"光杆类别词不剥"闸配对) */
    L"所有的盘", L"全部的盘", L"所有的盘符", L"全部的盘符",
    L"所有的磁盘", L"全部的磁盘", L"所有的驱动器", L"全部的驱动器",
    L"所有的分区", L"全部的分区", L"所有的卷", L"全部的卷", NULL
};
static const wchar_t* const K_SYS[] = {
    L"系统盘", L"系统盘符", L"系统磁盘", L"系统硬盘", L"系统分区", L"系统所在盘", L"系统所在分区",
    L"系统所在的盘", L"系统所在磁盘", L"当前系统盘", L"当前系统", L"当前系统分区",
    L"windows所在的盘", L"windows所在盘", L"windows盘", L"系统安装盘", NULL
};
static const wchar_t* const K_LOCAL[] = {    /* 固定磁盘 (本机硬盘; 移动硬盘也是 DRIVE_FIXED, 一并算本地) */
    L"本地盘", L"本地磁盘", L"本地硬盘", L"本地驱动器", L"本机盘", L"本机磁盘", L"本机", L"本机硬盘",
    L"内置盘", L"内置硬盘", L"机械硬盘", L"固态硬盘", L"移动硬盘", L"数据盘", L"资料盘", L"硬盘",
    L"固定盘", L"固定磁盘", NULL
};
/* 本机范围词 (`电脑上的图片` `这台电脑里的视频` `我的电脑上有没有照片`): 说的是"这台机器",
   落到与 本机/本地盘 同一集合 (DRIVE_FIXED) —— 外接存储各有自己的词 (U盘/光盘/网络盘),
   用户要它们会明说。这一族的**说法**比盘符多得多 (电脑/计算机/笔记本/台式机/主机/机器/PC…),
   所以单独一张表, 与 K_LOCAL 同值不同源; 冠在前的指示词/所属词由 XjsNlDiskRoots 先剥。 */
static const wchar_t* const K_MACHINE[] = {
    L"电脑", L"计算机", L"个人电脑", L"微机", L"微型计算机", L"桌面电脑", L"台式电脑", L"一体机",
    L"台式机", L"台机", L"主机", L"电脑主机", L"笔记本", L"笔记本电脑", L"手提电脑", L"便携电脑",
    L"机器", L"pc", L"pc机", L"电脑硬盘", L"电脑磁盘",
    /* `此电脑` = Win10 资源管理器里那一项的官方名, 表里只有 这台/我的 变体 (2026-11-13 审计补) */
    L"此电脑", L"该电脑", L"本台电脑", NULL
};
static const wchar_t* const K_REMOVABLE[] = {
    L"u盘", L"优盘", L"移动盘", L"移动u盘", L"可移动磁盘", L"可移动盘", L"移动磁盘",
    L"移动存储", L"移动存储盘", L"闪存盘", L"外接盘", L"外接硬盘", L"sd卡", L"tf卡", L"存储卡", L"闪存", NULL
};
static const wchar_t* const K_CDROM[] = { L"光盘", L"光驱", L"dvd", L"dvd光驱", L"cdrom", L"cd", L"光盘驱动器", L"蓝光", L"蓝光光驱", L"dvd光盘", L"cd光盘", NULL };
static const wchar_t* const K_REMOTE[] = {
    L"网络盘", L"网络磁盘", L"网络驱动器", L"网络位置", L"映射盘", L"映射驱动器",
    L"远程盘", L"远程磁盘", L"共享盘", L"网盘", L"局域网盘", L"nas", L"nas盘", L"共享磁盘",
    /* `网络硬盘` 与 网络磁盘 同族 (2026-10-29 实锤缺它; 共享文件夹不是盘型, 不收) */
    L"网络硬盘", NULL
};
static const wchar_t* const K_RAMDISK[] = { L"内存盘", L"内存磁盘", L"虚拟盘", L"虚拟磁盘", L"ramdisk", L"ram盘", L"虚拟内存盘", L"内存虚拟盘", NULL };

static bool XjsNlWordIn(const wchar_t* const* tab, const std::wstring& w) {
    for (const wchar_t* const* p = tab; *p; p++) if (_wcsicmp(w.c_str(), *p) == 0) return true;
    return false;
}
/* 整句是一个"这一类盘"关键词 → 该类盘符表 (系统盘是特例: 单指系统目录所在那一盘)。
   回假 = 不是这一类短语 (调用方接着按显式盘符表试) */
static bool XjsNlDrivesByKindOne(const std::wstring& w, std::vector<wchar_t>* out) {
    if (XjsNlWordIn(K_SYS, w)) {
        const wchar_t sys = XjsNlSysDrive();
        if (!sys) return false;
        out->push_back(sys);
        return true;
    }
    UINT want = 0;
    if      (XjsNlWordIn(K_ALL, w))       want = 0xFFFFFFFF;   /* 哨兵: 不按类型过滤 */
    else if (XjsNlWordIn(K_LOCAL, w))     want = DRIVE_FIXED;
    else if (XjsNlWordIn(K_MACHINE, w))   want = DRIVE_FIXED;
    else if (XjsNlWordIn(K_REMOVABLE, w)) want = DRIVE_REMOVABLE;
    else if (XjsNlWordIn(K_CDROM, w))     want = DRIVE_CDROM;
    else if (XjsNlWordIn(K_REMOTE, w))    want = DRIVE_REMOTE;
    else if (XjsNlWordIn(K_RAMDISK, w))   want = DRIVE_RAMDISK;
    else return false;
    for (const auto& d : XjsNlDrives())
        if (want == 0xFFFFFFFF || d.type == want) out->push_back(d.letter);
    /* 本机没有这一类盘时**照样回真 + 空集**: 这一层只负责"这句话是不是盘符短语",
       "机器上有没有"由 XjsNlDiskRoots 组装那一步判 (它不许把空包含集当成"不限盘") */
    return true;
}
/* 整句是一个"这一类盘"关键词 (`所有盘` `本地盘` `所有U盘` `全部固态硬盘`):
   先按原词匹配; 不中再剥掉"所有/全部/每个/各个/一切/全"再匹配一次。 */
static bool XjsNlDrivesByKind(const std::wstring& w0, std::vector<wchar_t>* out) {
    if (XjsNlDrivesByKindOne(w0, out)) return true;
    static const wchar_t* const PRE[] = { L"所有", L"全部", L"每个", L"各个", L"一切", L"全", NULL };
    for (const wchar_t* const* p = PRE; *p; p++) {
        const size_t n = wcslen(*p);
        if (w0.size() > n && _wcsnicmp(w0.c_str(), *p, n) == 0) {
            const std::wstring rest = XjsNlTrim(w0.substr(n));
            if (!rest.empty() && XjsNlDrivesByKindOne(rest, out)) return true;
        }
    }
    return false;
}

/* 多盘之间的连接词 (长的先判: "以及" 含 "及"、"或者" 含 "或" —— 不先吃长的会卡在"以/者"上) */
static bool XjsNlSepAt(const std::wstring& s, size_t i, size_t* len) {
    static const wchar_t* const LONG[] = { L"以及", L"或者", L"还有", NULL };
    for (const wchar_t* const* p = LONG; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.compare(i, n, *p) == 0) { *len = n; return true; }
    }
    const wchar_t c = s[i];
    if (c == L'和' || c == L'及' || c == L'与' || c == L'跟' || c == L'或' ||
        c == L'到' || c == L'至' ||
        c == L'、' || c == L',' || c == L'，' || c == L';' || c == L'；' || c == L'|' ||
        c == L'/' || c == 0xFF0F || c == L'+' || c == L'-' || c == 0x2014 || c == 0x2013 ||
        c == L'~' || c == 0x301C ||
        c == L' ' || c == L'\t' || c == L'　' || c == L'\r' || c == L'\n') { *len = 1; return true; }
    return false;
}

/* 一串 → 显式点名的盘符表 (`C盘和D盘` → [C, D])。整串必须被"盘符 + 连接词"吃光,
   有一个字的杂物 (`C盘里的东西`) 就回假 —— 宁可红字, 不猜 */
static bool XjsNlDriveList(const std::wstring& s, std::vector<wchar_t>* out) {
    /* 兜底: `CD盘` / `C D盘` / `A B C盘` 这种"一串字母 + 单个尾盘" = 每个字母各算一盘
       (用户常这么简写; 与下面"每盘都写 X盘"的常规写法互不冲突) */
    if (s.size() >= 2 && s.back() == L'盘') {
        bool ok = true; std::vector<wchar_t> tmp;
        for (size_t k = 0; k + 1 < s.size(); k++) {
            const wchar_t c = s[k];
            /* 盘符只可能是 ASCII A–Z: 本环境 iswalpha 对汉字(盘/和…)也回真, 不能用它判字母,
               否则 `C盘和D盘` 会把 盘/和 当字母吞进去, 凑出假盘符集 → 后面 exists 校验全挂 */
            if ((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z')) {
                const wchar_t up = (wchar_t)towupper(c);
                bool dup = false; for (const wchar_t e : tmp) if (e == up) dup = true;
                if (!dup) tmp.push_back(up);
            } else if (c == L' ' || c == L'\t' || c == L'　' || c == L'\r' || c == L'\n' ||
                       c == L'、' || c == L',' || c == L'，' || c == L';' || c == L'；' ||
                       c == L'和' || c == L'及' || c == L'与' || c == L'跟' || c == L'或' ||
                       c == L'/' || c == 0xFF0F || c == L'+' || c == L'-' ||
                       c == 0x2014 || c == 0x2013 || c == L'~') {
                continue;                                  /* C、D、E盘 / C/D盘 / C和D盘 */
            } else { ok = false; break; }
        }
        if (ok && !tmp.empty()) { *out = tmp; return true; }
    }
    size_t i = 0;
    while (i < s.size()) {
        size_t len = 0;
        if (XjsNlSepAt(s, i, &len)) { i += len; continue; }
        if (i + 1 < s.size() && ((s[i] >= L'A' && s[i] <= L'Z') || (s[i] >= L'a' && s[i] <= L'z')) && s[i + 1] == L'盘') {
            const wchar_t up = (wchar_t)towupper(s[i]);
            bool dup = false;
            for (const wchar_t e : *out) if (e == up) dup = true;
            if (!dup) out->push_back(up);
            i += 2;
            continue;
        }
        return false;                                   /* 既不是连接词也不是 `X盘` = 读不懂 */
    }
    return !out->empty();
}

/* `C盘到D盘` / `C盘至D盘` / `C盘-D盘` = 从 C 到 D 之间的所有盘 (含两端) */
static bool XjsNlDriveTok(const std::wstring& s, size_t* i, wchar_t* out) {
    if (*i >= s.size()) return false;
    const wchar_t c = s[*i];
    if (!((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z'))) return false;
    *out = (wchar_t)towupper(c);
    (*i)++;
    if (*i < s.size() && s[*i] == L'盘') (*i)++;
    return true;
}
static bool XjsNlDriveRange(const std::wstring& s, std::vector<wchar_t>* out) {
    size_t i = 0;
    wchar_t a = 0, b = 0;
    if (!XjsNlDriveTok(s, &i, &a) || i >= s.size()) return false;
    /* `~` 与 DriveList 兜底那侧同表 (XjsNlSepAt 认 `C~D盘` 而 区间档不认 `C~D`, 同一符号两种命) */
    if (s.compare(i, 1, L"到") == 0 || s.compare(i, 1, L"至") == 0 ||
        s[i] == L'-' || s[i] == 0x2014 || s[i] == 0x2013 ||
        s[i] == L'~' || s[i] == 0xFF5E || s[i] == 0x301C) i++;
    else return false;
    if (!XjsNlDriveTok(s, &i, &b)) return false;
    if (i < s.size()) return false;
    if (a > b) { const wchar_t t = a; a = b; b = t; }
    for (const auto& d : XjsNlDrives())
        if (d.letter >= a && d.letter <= b) out->push_back(d.letter);
    return !out->empty();
}

/* 一串 → 盘符集: 先按"这一类盘"关键词, 再按显式点名表。空表也回真 (调用方据此区分
   "解析成功但一个盘没有" 与 "读不懂") —— 只有 非系统盘 这类在单盘机上会 legit 空 */
static bool XjsNlParseSet(const std::wstring& s, std::vector<wchar_t>* out);
/* 混合清单 (`系统盘和D盘` / `所有本地盘和E盘`): 用连接词切开, 每段各自解析成盘符集再并起来。
   纯 `C盘和D盘` 也走这里; `C、D、E盘` 的单字母段解析不了 → 回假, 由 DriveList 兜底 */
static bool XjsNlMixedKinds(const std::wstring& s, std::vector<wchar_t>* out) {
    static const wchar_t* const SEP[] = {
        L"以及", L"或者", L"还有", L"和", L"与", L"及", L"跟", L"或",
        L"、", L",", L"，", L";", L"；", L"|", L"/", L"+", NULL
    };
    std::vector<std::wstring> toks;
    size_t start = 0;
    for (size_t i = 0; i < s.size();) {
        const wchar_t* hit = NULL;
        size_t hn = 0;
        for (const wchar_t* const* p = SEP; *p; p++)
            if (s.compare(i, wcslen(*p), *p) == 0) { hit = *p; hn = wcslen(*p); break; }
        if (!hit) { i++; continue; }
        toks.push_back(XjsNlTrim(s.substr(start, i - start)));
        i += hn; start = i;
    }
    toks.push_back(XjsNlTrim(s.substr(start)));
    if (toks.size() < 2) return false;
    std::vector<wchar_t> all;
    for (const auto& t : toks) {
        if (t.empty()) return false;
        std::vector<wchar_t> one;
        if (!XjsNlParseSet(t, &one) || one.empty()) return false;
        for (const wchar_t c : one) {
            bool dup = false;
            for (const wchar_t e : all) if (e == c) dup = true;
            if (!dup) all.push_back(c);
        }
    }
    if (all.empty()) return false;
    *out = all;
    return true;
}
static bool XjsNlParseSet(const std::wstring& s, std::vector<wchar_t>* out) {
    if (s.empty()) return true;
    if (XjsNlDriveRange(s, out)) return true;
    if (XjsNlDrivesByKind(s, out)) return true;
    if (XjsNlMixedKinds(s, out)) return true;
    return XjsNlDriveList(s, out);
}

/* 剥尾缀 (`以外` `之外` `外`, 以及 `…以外的所有盘` 里那个多余的"所有盘"限定词)。
   剥到空为止前停手 —— `所有盘` 本身不许被自己的尾缀吃掉。回真 = 剥掉了点什么;
   剥掉的是"以外/之外/外"时 *negTail 置真 —— 那本身就是排除语 (`C盘之外` = 除了 C 盘,
   `系统盘以外的所有盘` = 除了系统盘), 调用方据此把这一半记进排除集。
   allowDe: `除了C盘的所有盘` 这种带"的"的排除语要能剥到 C盘 (平时 `系统所在的盘` 的"的盘"
   是关键词的一部分, 不许剥)。 */
static bool XjsNlStripTail(std::wstring* s, bool* negTail = NULL, bool allowDe = false) {
    static const wchar_t* const TAIL[] = {
        L"以外的其他盘", L"以外的其它盘", L"以外的其余盘", L"以外的剩余盘",
        L"的其他盘", L"的其它盘", L"的其余盘", L"的剩余盘",
        L"以外", L"之外", L"外", NULL
    };
    for (const wchar_t* const* p = TAIL; *p; p++) {
        const size_t n = wcslen(*p);
        if (s->size() > n && s->compare(s->size() - n, n, *p) == 0) {
            s->erase(s->size() - n);
            if (negTail) *negTail = true;
            /* `C盘以外的` → 顺手把"的"剥掉; 免得下一轮才处理 */
            const size_t b = s->find_last_not_of(L" \t　");
            if (b != std::wstring::npos && (*s)[b] == L'的' && b > 0) s->erase(b);
            return true;
        }
    }
    for (const wchar_t* const* p = K_ALL; *p; p++) {         /* 尾上的"所有盘/全部盘/全盘…"限定词 */
        const size_t n = wcslen(*p);
        if (s->size() > n && _wcsicmp(s->substr(s->size() - n).c_str(), *p) == 0) { s->erase(s->size() - n); return true; }
    }
    const bool hasWai = s->find(L"以外") != std::wstring::npos || s->find(L"之外") != std::wstring::npos ||
                        s->find(L'外') != std::wstring::npos;
    if (allowDe || hasWai) {
        if (s->size() > 2 && s->compare(s->size() - 2, 2, L"的盘") == 0) { s->erase(s->size() - 2); return true; }
        if (!s->empty() && s->back() == L'的') { s->pop_back(); return true; }
    }
    return false;
}

/* 路径短语尾巴上的"里的所有文件 / 根目录"之类: 不改变"在哪些盘上找", 剥掉 */
static void XjsNlStripNoise(std::wstring* s) {
    static const wchar_t* const N[] = {
        L"里的所有文件", L"里的文件", L"里的所有东西", L"里的东西", L"里的所有", L"里的",
        L"中的所有文件", L"中的文件", L"中的所有东西", L"中的东西", L"中的所有", L"中的",
        L"下的所有文件", L"下的文件", L"下的所有东西", L"下的东西", L"下的所有", L"下的",
        L"上的所有文件", L"上的文件", L"上的所有东西", L"上的东西", L"上的所有", L"上的",
        L"上面的所有文件", L"上面的文件", L"上面的所有东西", L"上面的东西", L"上面的所有", L"上面的",
        L"根目录下面的所有文件", L"根目录下面的文件", L"根目录下面的所有东西", L"根目录下面的东西",
        L"根目录下面的", L"根目录下的所有文件", L"根目录下的文件", L"根目录下的所有东西",
        L"根目录下的东西", L"根目录下的", L"根目录下面", L"根目录下",
        L"根目录", L"根文件夹", L"根", L"目录",
        L"全部文件夹", L"全部文件", L"全部东西", L"全部的", L"全部",
        L"所有文件夹", L"所有文件", L"所有东西", L"所有的", L"的文件", NULL };
    /* 方位壳 (`C盘上的` `电脑里的` `回收站里头的`) 不在这里列词 —— 全库共用 XjsNlStripLocShells
       (本函数曾自备一张表且缺 `里头`, `C盘里头的` 一族整句红字; 2026-10-30 收口) */
    for (;;) {
        bool cut = XjsNlStripLocShells(s, false);
        for (const wchar_t* const* p = N; *p; p++) {
            const size_t n = wcslen(*p);
            if (s->size() > n && _wcsicmp(s->c_str() + s->size() - n, *p) == 0) {
                s->resize(s->size() - n);
                *s = XjsNlTrim(*s);
                cut = true;
                break;
            }
        }
        if (!cut) break;
    }
}
/* `不是C盘也不是D盘` / `非C盘非D盘` / `非C盘、非D盘` / `C盘不是D盘`:
   按否定词切段, 否定段进 excl、正段进 incl。 */
static bool XjsNlParseNegList(const std::wstring& s, std::vector<wchar_t>* incl, std::vector<wchar_t>* excl) {
    size_t i = 0;
    bool neg = false;
    std::wstring cur;
    auto flush = [&]() -> bool {
        if (cur.empty()) return true;
        std::vector<wchar_t> set;
        if (!XjsNlParseSet(cur, &set)) return false;
        for (const wchar_t c : set) (neg ? excl : incl)->push_back(c);
        cur.clear();
        return true;
    };
    while (i < s.size()) {
        if (s.compare(i, 2, L"不是") == 0) { if (!flush()) return false; neg = true; i += 2; continue; }
        if (s[i] == L'非') { if (!flush()) return false; neg = true; i++; continue; }
        const wchar_t c = s[i];
        if (c == L'也' || c == L'、' || c == L',' || c == L'，' || c == L'和' || c == L'与' ||
            c == L'及' || c == L'或' || c == L' ' || c == L'\t' || c == L'　' ||
            c == L'\r' || c == L'\n') {
            if (!flush()) return false;
            i++;
            continue;
        }
        cur.push_back(c);
        i++;
    }
    return flush();
}

/* 人话盘符短语 → 盘根表 (`C:\` `D:\`…)。真 = 认成了盘符短语 (宿主据此拼目录通配词);
   假 = 不是盘符短语 (宿主回落绝对路径解析)。出参恒按盘符序, 去重 */
bool XjsNlDiskRoots(const std::wstring& raw, std::vector<std::wstring>* roots) {
    /* 空指针闸必须在**任何**写 roots 之前 —— 下面那段"都/全/均"的强调词剥除会 `*roots = probe`
       (递归拿的是局部 probe, 自身安全), 早先它写在函数中段 `if (!roots) return false;` 之前,
       等于"传 NULL 只为了问一句是不是盘符短语"的调用方直接空指针写 */
    if (!roots) return false;
    /* `视频都在E盘` / `音乐都D盘` (2026-10-31 百万句语料): 都/全/均 是"全称强调"不是取值,
       挡在盘符短语前面剥掉 —— 只在 remainder 还能认成盘符短语时才真剥 (递归一次自闸) */
    {
        std::wstring t = XjsNlTrim(raw);
        static const wchar_t* const Q[] = { L"全都", L"都在", L"都", L"全", L"均", NULL };
        for (;;) {
            bool cut = false;
            for (const wchar_t* const* q = Q; *q; q++) {
                const size_t qn = wcslen(*q);
                if (t.size() > qn + 1 && t.compare(0, qn, *q) == 0) {
                    std::wstring rest = XjsNlTrim(t.substr(qn));
                    if (rest.compare(0, 1, L"在") == 0) rest = XjsNlTrim(rest.substr(1));
                    std::vector<std::wstring> probe;
                    if (!rest.empty() && XjsNlDiskRoots(rest, &probe)) {
                        *roots = probe;
                        return true;
                    }
                    t = rest;    /* 没认成也继续剥下一个 (都在/全都 叠写) */
                    cut = true;
                    break;
                }
            }
            if (!cut) break;
        }
    }

    roots->clear();
    std::wstring s = XjsNlStripLeadPhrase(XjsNlScopeStrip(raw));
    if (s.empty()) return false;
    /* 句首连接词 (`或D盘里的`) 不是盘符短语: 那多半是从 `…或D盘…` 里切出来的半截,
       收下来就成了一颗假的"或D盘"路径 (2026-10-21 审计) */
    {
        static const wchar_t* const LEADSEP = L"或和与及跟、，,;；|／/+~～-—–－ ";
        if (s.find_first_not_of(L" \t　") != std::wstring::npos) {
            const wchar_t c0 = s[s.find_first_not_of(L" \t　")];
            if (wcschr(LEADSEP, c0) != NULL) return false;
        }
    }
    /* `整个D盘` / `整块C盘` / `全部的D盘` / `这台电脑` / `那个盘`: 强调范围与指示词,
       不是另一个盘符短语。不剥这层, `整个D盘的pdf`、`这台电脑上的视频` 整句红字
       (2026-10-23 / 2026-10-30 实测)。**只收带"的"的 `全部的`** ——
       裸 `全部` 是"全盘"的一半 (`全部盘` 必须留给下面那张全量表) */
    {
        static const wchar_t* const WHOLE[] = {
            L"整个儿", L"整个", L"整块", L"整张", L"整台", L"全部的", L"所有的",
            L"这台", L"那台", L"这部", L"那部", L"这头", L"那头", L"这个", L"那个",
            /* 本机范围词 / 盘符前面的"哪一台"限定 (`现在用的电脑上的图片` `手头电脑里的视频`
               `新买的笔记本上的照片`)：只交代是哪台机器，不参与取值。
               `当前/目前/现在` 必须收进来，否则 `当前电脑的视频文件` 被切成
               `@修改时间:当前` + `@路径:电脑` —— 时间档把"当前"当窗口吃了，等于把用户的
               结果集偷偷限成"今天改过的" (2026-10-30 用户实锤)。 */
            L"现在用的", L"正在用的", L"在用的", L"常用的", L"常用", L"新买的", L"刚买的", L"新添的",
            L"当前的", L"当前", L"目前的", L"目前", L"现在的", L"现在", L"手头的", L"手头",
            L"手上的", L"手上", L"办公用的", L"家用的", NULL
        };
        /* 所有的/全部的 + 光杆盘型类别词 不剥: 剥完的光杆 (`盘`/`磁盘`/`驱动器`/`分区`/`卷`)
           不是任何 K_ 表的整词, `@路径:所有的盘` 一族曾整句红 (`所有的硬盘` 反而绿 ——
           硬盘 自己是 K_LOCAL 整词)。原串整体交给 K_ALL (那边收 所有的X/全部的X 全族) */
        static const wchar_t* const BARE_N[] = { L"盘", L"盘符", L"磁盘", L"驱动器", L"分区", L"卷", NULL };
        for (bool cut = true; cut;) {
            cut = false;
            for (const wchar_t* const* p = WHOLE; *p; p++) {
                const size_t n = wcslen(*p);
                if (s.size() <= n || _wcsnicmp(s.c_str(), *p, n) != 0) continue;
                const std::wstring rest = XjsNlTrim(s.substr(n));
                bool bareN = false;
                for (const wchar_t* const* q = BARE_N; *q; q++)
                    if (rest == *q) { bareN = true; break; }
                if (bareN) continue;
                s = rest; cut = true; break;
            }
        }
        if (s.empty()) return false;
    }
    /* `排除C盘` / `不在C盘` = 否定式, 与 `除C盘` / `非C盘` 同义 (2026-10-21 审计) */
    if (s.size() > 2 && s.compare(0, 2, L"排除") == 0) s = L"除" + XjsNlTrim(s.substr(2));
    else if (s.size() > 2 && s.compare(0, 2, L"不在") == 0) s = L"非" + XjsNlTrim(s.substr(2));
    /* 绝对路径的地界 (盘根 `C:\` / UNC `\\`) 不归本解析器 —— 宿主的 XjsPathLike 认它,
       这里先放行, 免得"路径里恰好含 除/盘 二字"被误判成盘符短语 */
    if (s.find(L":\\") != std::wstring::npos || (s.size() > 1 && s[0] == L'\\' && s[1] == L'\\')) return false;
    XjsNlStripNoise(&s);
    if (s.empty()) return false;

    /* ① `A 除 B 外` = 在 A 里去掉 B (A 省略 = 所有盘)。`除` 前后两半各自必须解析得动 */
    std::vector<wchar_t> incl, excl;
    const size_t chu = s.find(L'除');
    if (chu != std::wstring::npos) {
        std::wstring left = XjsNlTrim(s.substr(0, chu));
        std::wstring right = s.substr(chu + 1);
        if (!right.empty() && right[0] == L'了') right.erase(0, 1);      /* 除了 */
        right = XjsNlTrim(right);
        while (XjsNlStripTail(&right, NULL, true)) { }                   /* 外 / 以外 / 的所有盘 */
        if (!XjsNlParseSet(left, &incl) || !XjsNlParseSet(right, &excl) || right.empty()) return false;
    } else if (s.find(L"非") != std::wstring::npos || s.find(L"不是") != std::wstring::npos) {
        /* ② 非/不是 (可多次连写): `不是C盘也不是D盘` / `非C盘、非D盘`。
           **必须真排除掉至少一个盘** —— 光有否定词 (`不是` / `、非`) 不是盘符短语:
           否则 `不是图片也不是视频` 的前缀拆分会把裸 `不是` 认成"所有盘" (2026-10-21 审计) */
        if (!XjsNlParseNegList(s, &incl, &excl) || excl.empty()) return false;
    } else {
        /* ③ 尾缀 `以外`/`之外`/`外` = 排除语 (`C盘以外` `系统盘以外的所有盘`) */
        bool tailNeg = false;
        while (XjsNlStripTail(&s, &tailNeg)) { }
        std::vector<wchar_t> pick;
        if (!XjsNlParseSet(s, &pick)) return false;
        if (tailNeg) excl = pick;
        else incl = pick;
    }

    /* ③ 点名了机器上不存在的盘 = 用户打错了, 读不懂 (红字) */
    const std::vector<XjsNlDrive> all = XjsNlDrives();
    auto exists = [&all](wchar_t c) {
        for (const auto& d : all) if (d.letter == c) return true;
        return false;
    };
    for (const wchar_t c : incl) if (!exists(c)) return false;
    for (const wchar_t c : excl) if (!exists(c)) return false;

    /* 认成了"这一类盘"的短语 (`U盘` `映射盘` `光盘` `内存盘` `网络盘`…) 却一个盘都没落到 =
       包含集与排除集都空。这种空集**不许**走下面"包含集省略 = 所有盘"那一步 —— 那一条是给
       `除C盘外` 这种"只写排除"的形状准备的 (那时排除集非空)。把"我的映射盘"静默换成
       "这台机器所有盘" = 换了用户要的范围, 比红字坏得多 (同一条口径见 ③ 与 XjsNlMixedKinds)。
       回真 + 空根表: 拆句器照样交回 `@路径:<那句话>` 这颗 (**整句不连坐**, 后面的 `文件` 照常成颗),
       宿主拿空根表拼不出目录词 → 只有这一颗红字 (XjsPathListWord: seg 空 → false) */
    if (incl.empty() && excl.empty()) return true;

    /* ④ 组装: 包含集省略 = 所有盘; 再减掉排除集。空集 = 读不懂 (如单盘机上打"非系统盘") */
    std::vector<wchar_t> keep;
    if (incl.empty()) keep.reserve(all.size());
    for (const auto& d : all) {
        if (!incl.empty()) {
            bool hit = false;
            for (const wchar_t c : incl) if (c == d.letter) hit = true;
            if (!hit) continue;
        }
        bool drop = false;
        for (const wchar_t c : excl) if (c == d.letter) drop = true;
        if (!drop) keep.push_back(d.letter);
    }
    if (keep.empty()) return false;
    for (const wchar_t c : keep) roots->push_back(std::wstring(1, c) + L":\\");
    return true;
}
