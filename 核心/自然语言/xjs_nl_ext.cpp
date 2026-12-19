#include "xjs_nl_crt.h"
/* xjs_nl_ext.cpp — "@扩展名" 档的自然语言解析 (格式分组 + 裸扩展名 + 多选 + 排除 + 补集)
 * 契约见 xjs_nl.h, 入口 XjsNlExtSql。空串 = 读不懂。
 *
 * 扩展名列 = 引擎 alltable 的 `Ext` (见 xunjieso.h 表结构; **核心列, 无需开索引字段**)。
 * 扩展名按小写存与比, 用户输入先做全角折半角 + ASCII 折小写。
 *
 * 值语法 (一颗胶囊内, 分隔符 = 标点 / 连接词 / 空白 / 换行):
 *   裸扩展名   pdf / docx / .PDF / *.pdf / "pdf" / pdf. / pdf(1) / tar.gz / pdf.doc
 *   格式分组   图片 / 视频 / 音频 / 文档 / 表格 / 演示 / office / 压缩包 / 程序 / 脚本 / 代码 /
 *              字体 / 电子书 / 字幕 / 日志 / 临时文件 / 快捷方式 / word / excel / python /
 *              javascript / typescript / 安装包 / 动图 / 文本 / 照片 / 视频 / 音乐 …
 *   多选       、 , ， ; ； | 和 及 或 与 跟 同 以及 或者 或是 还有 加上 / \ + & 空白 换行
 *   混合并集   视频或文件夹 / 图片、文件夹 (扩展名/分组 **OR** 纯类型词; 只收两侧都正选)
 *   排除       非图片 / 不要图片 / !视频 / 不含exe / not pdf / 图片 非 pdf / 图片 但不要 jpg
 *              图片不要 / 图片排除 / 把图片去掉 / 除去 pdf 之外 / 除了图片
 *   补集       除了视频其他都要 / 除了视频其他不要 / 视频以外都行 / 图片 以外都可以
 *              图片和视频都不要 / 视频保留 / 不要图片，只留视频
 *   全量       全部 / 所有 / 任意 / 任何 / 随便 / 不限 / 都要 / 都行 / 啥都行 / 全部图片
 *   修饰词     请 / 帮我 / 我要 / 找 / 显示 / 列出 / pdf 文件 / pdf 格式 / pdf 后缀 …
 *
 * 结构口径:
 *   ① 否定前缀与否定整词共用一张来源表; `但不要` / `也不要` 先剥连词再判否定。
 *   ② 分句边界 = ; ； | 。 换行 —— 分隔符串里只要出现一个就重置句首否定态
 *      (旧实现只看串首字符, `不要图片 ; pdf` 的分号被空格挡掉, pdf 被误排除)。
 *   ③ 正选集与排除集 = 集合差, 不是"相交即读不懂": `图片 不要 jpg` = 图片组去掉 jpg。
 *      只有正选集被排除干净 (自相矛盾) 才回空串。
 *   ④ `以外的补集陈述` 用独立的 ALL/ONLY/NEG_ALL 标记处理, 不再把"其他都要"当扩展名去认。
 *   ⑤ 单字符扩展名只收已知真实扩展名 (c/h/z), 避免把 p/1/a 当扩展名。
 *   ⑥ 超过 512 个扩展名整条读不懂, 不再静默截断丢掉尾部条件。
 *   2026-10-19 补齐: 新增 网页/前端/数据库/设计图/3D/种子/配置/证书/密钥/虚拟磁盘/镜像/jar包/WPS 分组;
 *      词中间否定 (`图片不要jpg` / `只要图片不要视频` / `非图片非视频` / `不要图片不要视频`);
 *      `除图片和视频外` / `除图片外的都要` / `图片以外的其他都要` / `图片以外的都不要` 一族;
 *      一侧否定一侧正选的"或" (`非图片 或 pdf`) 仍按读不懂 (无法用 AND 组合表达, 不静默换意思) ·
 *      纯类型词值 (`文件` → IsDir=0 · `文件夹`/`目录` → IsDir=1 · `文件|文件夹|目录` → 不限类型 ·
 *      `不要文件夹` → IsDir=0 · `不要文件` → IsDir=1) ·
 *      孤立否定词在句尾必须翻转正选 (`图片 不要` = 不要图片; 旧实现把 pendingNegAlone 清掉, 反成"只要图片")。
 */
#include "xjs_nl.h"
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

/* 一条查询最多收 512 个扩展名; 超过整条读不懂, 不静默截断丢尾部条件 */
#define XJS_NL_EXT_CAP 512

/* ================= 归一 ================= */
/* 全角 ASCII → 半角; 全角空格 → 空格; U+301C 波浪线 → ~ */
static wchar_t XjsNlExtFold(wchar_t c) {
    if (c >= 0xFF01 && c <= 0xFF5E) return (wchar_t)(c - 0xFF01 + 0x21);
    if (c == 0x3000) return L' ';
    if (c == 0x301C) return L'~';
    return c;
}
/* 归一时把 "其他的/其它的/其余的" 折成 "其他/其它/其余":
   这样 "其他的也要" 与 "其他也要" 同一张词表, 不用为每个尾巴再抄一份 */
static void XjsNlExtReplaceAll(std::wstring& s, const wchar_t* from, const wchar_t* to) {
    const size_t n = wcslen(from);
    if (!n) return;
    for (size_t p = 0; (p = s.find(from, p)) != std::wstring::npos; ) {
        s.replace(p, n, to);
        p += wcslen(to);
    }
}
/* 归一 + 折小写 + 把 c++ / c# 换成组名 (避免 + / # 被当分隔符切开) */
static const wchar_t* const XJS_EXT_TAIL_PLEASURE[] = {
    L"就行", L"就好", L"都行", L"呗", L"哈", L"哦", L"呢", L"啦", L"吧", L"呀",
    L"嘛", L"咯", L"嘞", L"哟", L"啊", L"么", L"吗", NULL };

static std::wstring XjsNlExtNorm(const std::wstring& in) {
    std::wstring t;
    t.reserve(in.size());
    for (wchar_t c : in) {
        c = XjsNlExtFold(c);
        if (c >= L'A' && c <= L'Z') c += 32;
        t.push_back(c);
    }
    XjsNlExtReplaceAll(t, L"其他的", L"其他");
    XjsNlExtReplaceAll(t, L"其它的", L"其它");
    XjsNlExtReplaceAll(t, L"其余的", L"其余");
    std::wstring out;
    out.reserve(t.size());
    for (size_t i = 0; i < t.size();) {
        if (t.compare(i, 3, L"c++") == 0) { out += L"cplusplus"; i += 3; }
        else if (t.compare(i, 2, L"c#") == 0) { out += L"csharp"; i += 2; }
        else { out.push_back(t[i]); i++; }
    }
    /* 值尾语气收口 (2026-10-31 百万句验真): `工程图哈` / `pdf呢` —— 语气词永远不是
       扩展名/分组词的一部分, 留着就把整条值变成搜不到的乱码正则 */
    for (;;) {
        bool cut = false;
        for (const wchar_t* const* p = XJS_EXT_TAIL_PLEASURE; *p; p++) {
            const size_t n = wcslen(*p);
            while (out.size() > n && out.compare(out.size() - n, n, *p) == 0) {
                out.erase(out.size() - n);
                cut = true;
            }
        }
        if (!cut) break;
    }
    return out;
}
static bool XjsNlExtStarts(const std::wstring& s, const wchar_t* p) {
    const size_t n = wcslen(p);
    return s.size() >= n && _wcsnicmp(s.c_str(), p, n) == 0;
}
static bool XjsNlExtEq(const std::wstring& s, const wchar_t* p) {
    return _wcsicmp(s.c_str(), p) == 0;
}
static bool XjsNlExtInList(const std::wstring& s, const wchar_t* const* list) {
    for (const wchar_t* const* p = list; *p; p++) if (XjsNlExtEq(s, *p)) return true;
    return false;
}
/* 剥包裹引号 (半角/弯引号/角引号); 不要求成对, 尾部/头部残留也清掉 */
static bool XjsNlExtIsOpenQuote(wchar_t c, wchar_t* close) {
    switch (c) {
        case L'"':  *close = L'"';  return true;
        case L'\'': *close = L'\''; return true;
        case 0x201C: *close = 0x201D; return true;
        case 0x2018: *close = 0x2019; return true;
        case 0x300C: *close = 0x300D; return true;
        case 0x300E: *close = 0x300F; return true;
    }
    return false;
}
static bool XjsNlExtIsCloseQuote(wchar_t c) {
    return c == L'"' || c == L'\'' || c == 0x201D || c == 0x2019 || c == 0x300D || c == 0x300F;
}
static void XjsNlExtStripQuotes(std::wstring& s) {
    for (;;) {
        if (s.empty()) return;
        wchar_t close = 0;
        if (XjsNlExtIsOpenQuote(s.front(), &close)) { s.erase(0, 1); continue; }
        if (XjsNlExtIsCloseQuote(s.back())) { s.pop_back(); continue; }
        return;
    }
}
/* 剪贴板常见的 "pdf(1)" / "pdf - 副本" 尾巴 */
static void XjsNlExtStripCopySuffix(std::wstring& s) {
    for (;;) {
        const size_t n = s.size();
        if (n >= 3 && (s[n - 1] == L')' || s[n - 1] == 0x0029)) {
            size_t b = s.rfind(L'(');
            size_t b2 = s.rfind((wchar_t)0xFF08);
            if (b2 != std::wstring::npos && (b == std::wstring::npos || b2 > b)) b = b2;
            if (b != std::wstring::npos && b > 0) { s.resize(b); s = XjsNlTrim(s); continue; }
        }
        /* `pdf-副本` / `pdf -  副本` / `pdf 副本2` 一族并成一条: 最后一个 副本 后面只许挂
           序号数字, 前面的 `-`/`_` 与空格不拘个数一并剥 —— 逐条死串曾把双空格形剥剩
           孤立 `-` 整条红字、带序号形整条红 (2026-10-29 审计) */
        {
            const size_t fb = s.rfind(L"副本");
            if (fb != std::wstring::npos && fb > 0) {
                bool ok = true;
                for (size_t k = fb + 2; k < n; k++)
                    if (s[k] < L'0' || s[k] > L'9') { ok = false; break; }
                if (ok) {
                    size_t b = fb;
                    while (b > 0 && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == 0x3000)) b--;
                    if (b > 0 && (s[b - 1] == L'-' || s[b - 1] == L'_')) {
                        b--;
                        while (b > 0 && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == 0x3000)) b--;
                    }
                    s.resize(b); s = XjsNlTrim(s); continue;
                }
            }
        }
        break;
    }
}

/* ================= 格式分组表 ================= */
static const wchar_t* const G_IMG[] = {
    L"图片", L"图像", L"照片", L"相片", L"图片格式", L"图像格式", L"图", L"图文件", L"图片文件",
    L"图像文件", L"照片文件", L"相片文件", L"截图", L"截图文件", L"图画", L"图片类", L"图像类",
    /* 截屏 = 截图的同义叫法 (2026-11-07 对账: `昨天的截屏` 被时间动词吞成一颗 CTIME,
       而词表里压根没有这个词, 连 EXT 都编不出来) */
    L"截屏", L"截屏文件",
    L"照片类", L"壁纸",
    /* 表情包 = 图片组的日常叫法 (2026-11-13 缺词审计) */
    L"表情包",
    L"picture", L"pictures", L"image",
    L"images", L"photo", L"photos", L"pic", L"pics", NULL };
static const wchar_t* const E_IMG[] = { L"jpg", L"jpeg", L"png", L"gif", L"bmp", L"webp", L"tiff", L"tif",
    L"svg", L"ico", L"heic", L"heif", L"psd", L"apng", L"raw",
    L"cr2", L"cr3", L"nef", L"arw", L"dng", L"orf", L"rw2", NULL };
/* 相机 RAW 族 (2026-10-31 百万句语料: `raw文件` 红字 —— 单反原片是真实存在的扩展名);
   dmg/pkg 是安装包形态, 归 E_ZIP 后面的安装包族由 G_INSTALL 语义兜, 这里补进压缩/包族 */
/* dmg/pkg/deb/rpm 并进安装包族的 E_INSTALL (挂 XJS_NL_EXT_GROUPS 的 G_INSTALL 行) */
static const wchar_t* const G_VID[] = {
    L"视频", L"影片", L"录像", L"视频格式", L"影视", L"影视文件", L"片子", L"短片", L"视频文件",
    L"影片文件", L"电影", L"电视剧", L"剧集", L"连续剧", L"动漫", L"视频档", L"短视频", L"小视频",
    L"小电影", L"动画", L"高清视频",
    /* `录屏` **故意不进这张表** (2026-11-07 实锤): 它是用户一句话词典里登记过的词
       (`录屏软件在哪里` / `隐藏的录屏软件` 一族), 一旦成为引擎格式词, 尾段切法会把
       触发词典的正则抢成 EXT[录屏软件] —— 用户教过的词必须优先。走词表整词的新闸
       同理只对"时间动词兼格式词"生效, 不碰词典族。 */
    L"video", L"videos", L"movie", L"movies", L"film", L"films",
    L"mv", L"vlog", NULL };
static const wchar_t* const E_VID[] = { L"mp4", L"mkv", L"avi", L"mov", L"wmv", L"flv", L"webm", L"m4v",
    L"mpg", L"mpeg", L"3gp", L"ts", L"m2ts", L"rm", L"rmvb", L"vob", L"ogv", NULL };
static const wchar_t* const G_AUD[] = {
    L"音频", L"音乐", L"声音", L"歌曲", L"歌", L"音频格式", L"音乐文件", L"声音文件", L"音频文件",
    L"歌曲文件", L"乐曲", L"音效", L"录音",
    /* 音乐场景缺词 (2026-11-13 缺词审计): BGM/配乐/插曲/原声 与 有声书 都是音频的日常叫法 */
    L"背景音乐", L"配乐", L"bgm", L"插曲", L"原声", L"原声带", L"ost", L"soundtrack",
    L"有声书", L"有声读物",
    L"music", L"audio",
    L"song", L"songs", NULL };
static const wchar_t* const E_AUD[] = { L"mp3", L"wav", L"flac", L"aac", L"ogg", L"wma", L"m4a", L"m4b", L"ape",
    L"amr", L"mid", L"midi", L"aiff", L"opus", L"alac", NULL };
static const wchar_t* const G_DOC[] = {
    L"文档", L"文稿", L"文本文档", L"文字", L"文档文件", L"文本文件", L"文稿文件", L"文字文件",
    L"文章", L"文档格式", L"document", L"documents", NULL };
static const wchar_t* const E_DOC[] = { L"pdf", L"doc", L"docx", L"txt", L"md", L"markdown", L"rtf",
    L"odt", L"pages", L"tex", NULL };
/* `excel` / `excel文件` 曾同时挂在下面两组 (本组与 G_EXCEL) —— `XjsNlExtGroupLookup` 按表序**首命中即回**,
   于是同义词两种写法出两条不同的 IN 表: `@扩展名:excel` 吃本组 6 项, `@扩展名:excel表格` 吃 G_EXCEL 10 项
   (E_EXCEL 是 E_SHEET 的超集, 差的正是 xlsm/xlsb/xlt/xltx)。品牌词归品牌组, 通用叫法留在本组。
   一张组表里不许出现别组已经认领的 key —— 加词先跑一遍全表重复键核对 (54 组 371 键, 现在只剩这一处历史违例) */
static const wchar_t* const G_SHEET[] = { L"表格", L"电子表格", L"工作表", L"表格文件", L"表文件",
    L"电子表格文件", L"spreadsheet", L"spreadsheets", NULL };
static const wchar_t* const E_SHEET[] = { L"xls", L"xlsx", L"csv", L"ods", L"et", L"numbers", NULL };
static const wchar_t* const G_SLIDE[] = { L"演示", L"幻灯片", L"演示文稿", L"ppt", L"演示文件",
    L"幻灯片文件", L"ppt文件", L"演示文档", L"powerpoint", L"presentation", L"presentations", NULL };
static const wchar_t* const E_SLIDE[] = { L"ppt", L"pptx", L"pptm", L"pps", L"ppsx", L"odp", L"key", NULL };
static const wchar_t* const G_OFF[] = { L"office", L"办公", L"办公文档", L"办公文件", L"办公软件",
    L"office文档", L"办公套件", NULL };
static const wchar_t* const E_OFF[] = { L"doc", L"docx", L"xls", L"xlsx", L"ppt", L"pptx", L"pot", L"potx", NULL };
static const wchar_t* const G_ZIP[] = { L"压缩包", L"压缩文件", L"归档", L"压缩", L"打包", L"压缩包文件",
    L"打包文件", L"归档文件", L"归档包", L"压缩档", L"archive", L"archives", L"compressed", NULL };
static const wchar_t* const E_ZIP[] = { L"zip", L"rar", L"7z", L"tar", L"gz", L"gzip", L"bz2", L"xz",
    L"z", L"iso", L"cab", L"arj", L"lz4", L"zst", NULL };
static const wchar_t* const G_EXE[] = { L"程序", L"可执行", L"可执行文件", L"应用", L"软件", L"软件文件",
    L"程序文件", L"应用程序", L"应用文件", L"可执行程序",
    L"program", L"programs", L"application", L"applications", L"software", L"app", NULL };
/* 程序组随平台取默认后缀：Windows 保持 exe/msi/com/scr + lnk；Linux 取 ELF/AppImage
   等本机可执行/包/启动器；macOS 取 app/dmg/pkg/command 等。
   `lnk` / `desktop` / `.app` 算程序 (2026-11-04 用户口径): 装完的程序在桌面/开始菜单留下的就是快捷方式,
   只认 exe/msi 会整族漏掉 —— `昨天安装的程序` 恰恰要连快捷方式一起看。
   **不收 `url`**: 网页书签不是程序 (要网址快捷方式说 `快捷方式`, 走 E_LINK 那一组)。
   这张表被 test_nl_parse 的 SQL 断言钉着 (`剔除程序`), 加项要同步改那边 */
#if defined(_WIN32)
static const wchar_t* const E_EXE[] = { L"exe", L"msi", L"com", L"scr", L"lnk", NULL };
#elif defined(__APPLE__)
static const wchar_t* const E_EXE[] = { L"app", L"dmg", L"pkg", L"command", L"sh", L"bin", NULL };
#else
static const wchar_t* const E_EXE[] = { L"elf", L"sh", L"appimage", L"deb", L"rpm", L"bin", L"run",
    L"desktop", NULL };
#endif
static const wchar_t* const G_INSTALL[] = { L"安装包", L"安装文件", L"安装程序", L"installer", L"setup", NULL };
static const wchar_t* const E_INSTALL[] = { L"exe", L"msi", L"msix", L"appx", L"msixbundle",
    L"appxbundle", L"iso", L"img", L"com", L"scr", L"dmg", L"pkg", L"deb", L"rpm", L"appimage", NULL };
static const wchar_t* const G_SCRIPT[] = { L"脚本", L"批处理", L"脚本文件", L"批处理文件", L"脚本程序",
    L"脚本档", L"script", L"scripts", NULL };
#if defined(_WIN32)
static const wchar_t* const E_SCRIPT[] = { L"bat", L"cmd", L"ps1", L"vbs", L"sh", NULL };
#elif defined(__APPLE__)
static const wchar_t* const E_SCRIPT[] = { L"sh", L"zsh", L"bash", L"command", NULL };
#else
static const wchar_t* const E_SCRIPT[] = { L"sh", L"bash", L"zsh", L"fish", NULL };
#endif
static const wchar_t* const G_CODE[] = { L"代码", L"源码", L"源代码", L"程序代码", L"源码文件", L"代码文件",
    L"程序代码文件", L"源代码文件", L"编程文件", L"程序源码", L"code", L"source", L"sourcecode", NULL };
static const wchar_t* const E_CODE[] = { L"c", L"cpp", L"cc", L"h", L"hpp", L"cs", L"java", L"py", L"js",
    L"ts", L"jsx", L"tsx", L"html", L"htm", L"css", L"scss", L"less", L"json", L"xml", L"yaml", L"yml",
    L"go", L"rs", L"rb", L"php", L"swift", L"kt", L"sql", L"lua", NULL };
static const wchar_t* const G_FONT[] = { L"字体", L"字体文件", L"字型", L"字库", L"font", L"fonts", NULL };
static const wchar_t* const E_FONT[] = { L"ttf", L"otf", L"woff", L"woff2", L"ttc", L"fon", NULL };
static const wchar_t* const G_EBOOK[] = { L"电子书", L"电纸书", L"电子书文件", L"电子书籍", L"电子书格式",
    /* `的书`/`的书籍` 这一族口语尾缀 (`讲的是投资的书` = 正文条件 + 电子书扩展名):
       单字 `书` 只在**整词**位置收, 逐词回退到的更短尾段照旧先试整词 (2026-10-24) */
    L"书", L"书籍", L"ebook", L"ebooks", NULL };
static const wchar_t* const E_EBOOK[] = { L"epub", L"mobi", L"azw", L"azw3", L"fb2", L"djvu", L"lit", NULL };
static const wchar_t* const G_SUB[] = { L"字幕", L"字幕文件", L"字幕档", L"subtitle", L"subtitles", NULL };
static const wchar_t* const E_SUB[] = { L"srt", L"ass", L"ssa", L"sub", L"vtt", L"smi", NULL };
static const wchar_t* const G_LOG[] = { L"日志", L"日志文件", L"记录文件", L"运行记录", L"日志档",
    /* 带用途前缀的日志名 (`错误日志` / `系统日志`) 是高频检索词, 整词红字落名字字面量
       (2026-11-13 缺词审计) */
    L"运行日志", L"错误日志", L"调试日志", L"系统日志", L"输出日志", L"log", L"logs", NULL };
static const wchar_t* const E_LOG[] = { L"log", NULL };
static const wchar_t* const G_TMP[] = { L"临时文件", L"缓存", L"临时", L"缓存文件", L"缓存档", L"临时档",
    L"temporary", NULL };
static const wchar_t* const E_TMP[] = { L"tmp", L"temp", L"bak", L"cache", L"swp", L"db-journal", NULL };
static const wchar_t* const G_LINK[] = { L"快捷方式", L"链接", L"链接文件", L"快捷方式文件", L"快捷方式档",
    L"shortcut", L"shortcuts", L"link", L"links", NULL };
#if defined(_WIN32)
static const wchar_t* const E_LINK[] = { L"lnk", L"url", NULL };
#elif defined(__APPLE__)
static const wchar_t* const E_LINK[] = { L"webloc", L"url", NULL };
#else
static const wchar_t* const E_LINK[] = { L"desktop", L"url", NULL };
#endif

/* 英文/中文专名 → 具体子集 (不是"所有代码"那种大桶) */
static const wchar_t* const G_WORD[] = { L"word", L"word文档", L"word文件", L"微软word", NULL };
static const wchar_t* const E_WORD[] = { L"doc", L"docx", L"docm", L"dot", L"dotx", L"rtf", L"odt", L"pages", L"wps", NULL };
static const wchar_t* const G_EXCEL[] = { L"excel", L"excel表格", L"excel文件", NULL };
static const wchar_t* const E_EXCEL[] = { L"xls", L"xlsx", L"xlsm", L"xlsb", L"xlt", L"xltx", L"csv", L"ods", L"et", L"numbers", NULL };
static const wchar_t* const G_PY[] = { L"python", L"python3", L"python文件", NULL };
static const wchar_t* const E_PY[] = { L"py", L"pyw", L"pyi", L"ipynb", NULL };
static const wchar_t* const G_JS[] = { L"javascript", L"node", L"nodejs", L"node.js", L"react", NULL };
static const wchar_t* const E_JS[] = { L"js", L"jsx", L"mjs", L"cjs", L"ts", L"tsx", L"mts", L"cts", NULL };
static const wchar_t* const G_TS[] = { L"typescript", L"ts代码", NULL };
static const wchar_t* const E_TS[] = { L"ts", L"tsx", L"mts", L"cts", NULL };
static const wchar_t* const G_CPP[] = { L"cplusplus", L"cplusplus代码", L"c语言", NULL };
static const wchar_t* const E_CPP[] = { L"c", L"cpp", L"cc", L"cxx", L"h", L"hpp", L"hxx", L"inl", NULL };
static const wchar_t* const G_CS[] = { L"csharp", L"csharp代码", NULL };
static const wchar_t* const E_CS[] = { L"cs", L"csx", NULL };
static const wchar_t* const G_APK[] = { L"android", L"安卓", L"apk安装包", NULL };
static const wchar_t* const E_APK[] = { L"apk", L"aab", L"apks", L"xapk", NULL };
static const wchar_t* const G_ANIM[] = { L"动图", L"动图文件", L"动态图片", NULL };
static const wchar_t* const E_ANIM[] = { L"gif", L"webp", L"apng", L"mng", NULL };
static const wchar_t* const G_TEXT[] = { L"文本", L"纯文本", L"文本类", NULL };
static const wchar_t* const E_TEXT[] = { L"txt", L"md", L"markdown", L"rtf", L"tex", L"log", L"ini", L"cfg", L"conf", NULL };
static const wchar_t* const G_SCAN[] = { L"扫描件", L"扫描文件", L"扫描图片", L"发票", NULL };
static const wchar_t* const E_SCAN[] = { L"pdf", L"jpg", L"jpeg", L"png", L"tif", L"tiff", L"bmp", NULL };
static const wchar_t* const G_LOSS[] = { L"无损音乐", L"无损音频", L"无损", NULL };
static const wchar_t* const E_LOSS[] = { L"flac", L"wav", L"ape", L"aiff", L"alac", NULL };
static const wchar_t* const G_PSD[] = { L"photoshop", L"psd源文件", NULL };
static const wchar_t* const E_PSD[] = { L"psd", L"psb", NULL };
static const wchar_t* const G_TEX[] = { L"latex", L"tex文件", NULL };
static const wchar_t* const E_TEX[] = { L"tex", L"latex", L"sty", L"cls", L"bib", NULL };
static const wchar_t* const G_DOCKER[] = { L"docker", L"dockerfile", NULL };
static const wchar_t* const E_DOCKER[] = { L"yml", L"yaml", L"json", L"sh", L"toml", L"dockerfile", NULL };
static const wchar_t* const G_NOTEPAD[] = { L"notepad", L"记事本", NULL };
static const wchar_t* const E_NOTEPAD[] = { L"txt", L"log", L"ini", L"cfg", L"md", NULL };
/* 2026-10-19 补齐: 报告里"会说但表里没有"的格式分组 */
static const wchar_t* const G_WEB[] = { L"网页", L"网页文件", L"网页格式", L"前端", L"前端文件",
    L"前端代码", L"web", L"website", L"webpage", L"webpages", NULL };
static const wchar_t* const E_WEB[] = { L"html", L"htm", L"mhtml", L"mht", L"webarchive", L"xhtml", NULL };
static const wchar_t* const G_DB[] = { L"数据库", L"数据库文件", L"数据文件", L"database", L"databases", NULL };
static const wchar_t* const E_DB[] = { L"db", L"db3", L"sqlite", L"sqlite3", L"mdb", L"accdb", L"dbf",
    L"frm", L"ibd", L"myd", L"myi", NULL };
static const wchar_t* const G_DESIGN[] = { L"设计图", L"设计文件", L"设计稿", L"设计源文件", L"设计",
    L"design", L"designs", NULL };
static const wchar_t* const E_DESIGN[] = { L"psd", L"ai", L"indd", L"sketch", L"fig", L"xd", L"cdr",
    L"dwg", L"dxf", L"afdesign", L"afphoto", NULL };
static const wchar_t* const G_3D[] = { L"3d", L"3d模型", L"3d文件", L"三维", L"三维模型", L"三维文件",
    /* 裸 `模型` / `模型文件` = 3D 组的日常叫法 (2026-11-13 缺词审计) */
    L"模型", L"模型文件",
    L"3dmodel", L"3dmodels", NULL };
static const wchar_t* const E_3D[] = { L"obj", L"fbx", L"stl", L"blend", L"max", L"ma", L"mb", L"c4d",
    L"3ds", L"gltf", L"glb", L"usd", L"usdz", NULL };
static const wchar_t* const G_TORRENT[] = { L"种子", L"种子文件", L"bt", L"bt文件", L"torrent",
    L"torrents", L"磁力", L"磁力链接", L"磁力链", L"magnet", NULL };
static const wchar_t* const E_TORRENT[] = { L"torrent", NULL };
static const wchar_t* const G_CONF[] = { L"配置文件", L"配置", L"设置文件", NULL };
static const wchar_t* const E_CONF[] = { L"ini", L"cfg", L"conf", L"config", L"json", L"yaml", L"yml",
    L"toml", L"xml", L"properties", L"env", NULL };
static const wchar_t* const G_CERT[] = { L"证书", L"证书文件", L"数字证书", L"certificate", L"certificates", NULL };
static const wchar_t* const E_CERT[] = { L"crt", L"cer", L"pem", L"pfx", L"p12", L"der", L"p7b", NULL };
static const wchar_t* const G_KEY[] = { L"密钥", L"密钥文件", L"私钥", L"公钥", NULL };
static const wchar_t* const E_KEY[] = { L"key", L"pem", L"p12", L"pfx", L"asc", L"gpg", L"pgp", NULL };
static const wchar_t* const G_VHD[] = { L"虚拟磁盘", L"虚拟硬盘", L"虚拟磁盘文件", L"vhd文件",
    /* `虚拟盘` 是少一个字的同一说法 (2026-10-24 实测曾被路径档当内存盘读走 = 静默换义);
       与第八轮 "`虚拟磁盘` 整串按格式分组读, 不再按内存盘路径读" 同一条口径。
       `虚拟机镜像` 一族同收 (`虚拟机镜像` 曾落成 NAME[虚拟机] + EXT[镜像=光盘组],
       用户说的是 VM 磁盘那批格式, 2026-10-24 语料) */
    L"虚拟盘", L"虚拟机镜像", L"虚拟机磁盘", L"虚拟机硬盘", NULL };
static const wchar_t* const E_VHD[] = { L"vhd", L"vhdx", L"vmdk", L"vdi", L"qcow", L"qcow2", NULL };
static const wchar_t* const G_ISO[] = { L"镜像", L"镜像文件", L"系统镜像", L"光盘镜像", L"光盘映像",
    L"系统映像", L"iso文件", NULL };
static const wchar_t* const E_ISO[] = { L"iso", L"img", L"bin", L"cue", L"nrg", L"mdf", L"mds", L"toast", NULL };
static const wchar_t* const G_JAR[] = { L"jar包", L"java包", L"java归档", NULL };
static const wchar_t* const E_JAR[] = { L"jar", L"war", L"ear", NULL };
static const wchar_t* const G_WPS[] = { L"wps文档", L"wps文件", L"wps表格", L"wps演示", NULL };
static const wchar_t* const E_WPS[] = { L"wps", L"et", L"dps", NULL };
/* ==== 2026-10-22 补的一批 (用户口径"丰富一下 @包含: 的内容")：以下每族的后缀清单都是
   **该族独有的**，不收 `exe`/`dat`/`bin` 这类到处都有的通吃后缀，免得一句话把别的族也捞进来 ==== */
static const wchar_t* const G_ICON[] = { L"图标", L"图标文件", L"图标库", L"icon", L"icons", NULL };
static const wchar_t* const E_ICON[] = { L"ico", L"icns", L"cur", L"ani", NULL };
/* ---- 2026-11-03 审计补的分组词族 (引擎认得这些扩展名, 分组表没词 = 整句红) ---- */
static const wchar_t* const G_VEC[] = { L"矢量图", L"矢量图文件", L"矢量文件", L"vector", NULL };
static const wchar_t* const E_VEC[] = { L"ai", L"eps", L"svg", L"cdr", L"wmf", L"emf", NULL };
static const wchar_t* const G_BMAP[] = { L"位图", L"位图文件", L"bitmap", NULL };
static const wchar_t* const E_BMAP[] = { L"bmp", L"dib", L"tga", NULL };
/* 程序库 (so/lib/dylib 裸写是真实扩展名, 此前不在白名单整句红, 2026-11-03 审计)。
   **不并进 E_EXE/E_JAR**: 那两张 ext 清单被 test_nl_parse 的 SQL 断言钉死, 加一项就翻红。
   `工程文件/项目文件` 同理**不收** —— `上个月归档的项目文件` 钉的是 NAME[项目] 读法,
   分组词抢走就是错档 (铁律: 新闸打死已验收句就退回) */
static const wchar_t* const G_SYSLIB[] = { L"库文件", L"程序库", L"动态库", L"静态库", L"动态链接库",
    /* `库文件格式的` 与别族同形 (图片格式/视频格式/电子书格式…都有带 `格式` 的条目):
       缺这一条时 `库文件格式的简历` 整句红字 (2026-11-04 一亿行普查 `格式的` 565 行) */
    L"库文件格式", L"程序库格式", NULL };
static const wchar_t* const E_SYSLIB[] = { L"so", L"lib", L"dylib", L"a", L"o", NULL };
static const wchar_t* const G_PLUGIN[] = { L"插件", L"插件文件", L"浏览器插件", L"扩展插件", NULL };
static const wchar_t* const E_PLUGIN[] = { L"xpi", L"crx", L"vsix", L"wgt", NULL };
static const wchar_t* const G_RING[] = { L"铃声", L"铃声文件", L"手机铃声", NULL };
static const wchar_t* const E_RING[] = { L"m4r", L"mmf", NULL };
static const wchar_t* const G_CONTACT[] = { L"联系人", L"联系人文件", L"通讯录", L"通讯录文件", NULL };
static const wchar_t* const E_CONTACT[] = { L"vcf", L"vcard", NULL };
static const wchar_t* const G_CAL[] = { L"日历", L"日历文件", L"日程表", L"日程文件", NULL };
static const wchar_t* const E_CAL[] = { L"ics", L"vcs", NULL };
static const wchar_t* const G_EDITPRJ[] = { L"剪辑工程", L"剪辑工程文件", L"视频工程", L"视频工程文件", NULL };
static const wchar_t* const E_EDITPRJ[] = { L"prproj", L"aep", L"aepx", L"drp", L"veg", L"fcpxml", L"mlt", NULL };
static const wchar_t* const G_LRC[] = { L"歌词", L"歌词文件", L"lyrics", NULL };
static const wchar_t* const E_LRC[] = { L"lrc", L"kar", NULL };
/* 驱动：`驱动` 裸词不收 (路径档有"驱动器"一族说法)，只认 驱动程序/驱动文件/driver */
static const wchar_t* const G_DRV[] = { L"驱动程序", L"驱动文件", L"驱动包", L"driver", L"drivers", NULL };
static const wchar_t* const E_DRV[] = { L"sys", L"inf", L"drv", L"cat", L"ocx", L"cpl", L"dll", NULL };
static const wchar_t* const G_BACKUP[] = { L"备份", L"备份文件", L"备份包", L"backup", L"backups",
    L"存档文件", NULL };
static const wchar_t* const E_BACKUP[] = { L"bak", L"backup", L"old", L"acr", L"tbi", L"wbcat",
    L"001", L"002", L"003", NULL };
static const wchar_t* const G_MIND[] = { L"思维导图", L"思维导图文件", L"脑图", L"脑图文件",
    L"mindmap", L"mindmaps", L"xmind", NULL };
static const wchar_t* const E_MIND[] = { L"xmind", L"mm", L"mmp", L"kmm", L"opml", L"emmx", L"freemind", NULL };
static const wchar_t* const G_CAD[] = { L"图纸", L"工程图", L"机械图", L"建筑图", L"cad", L"cad图纸",
    L"cad文件", L"平面图", NULL };
static const wchar_t* const E_CAD[] = { L"dwg", L"dxf", L"dwf", L"dwt", L"dws", L"step", L"stp",
    L"iges", L"igs", L"skp", L"prt", L"asm", L"slprt", NULL };
static const wchar_t* const G_MAIL[] = { L"邮件", L"邮件文件", L"mail", L"mails", L"eml", NULL };
static const wchar_t* const E_MAIL[] = { L"eml", L"msg", L"mbox", L"pst", L"ost", NULL };
static const wchar_t* const G_REG[] = { L"注册表", L"注册表文件", L"reg文件", NULL };
static const wchar_t* const E_REG[] = { L"reg", NULL };
static const wchar_t* const G_HELP[] = { L"帮助文档", L"帮助文件", L"帮助", L"chm", L"手册", NULL };
static const wchar_t* const E_HELP[] = { L"chm", L"hlp", NULL };

struct ExtGroup { const wchar_t* const* keys; const wchar_t* const* exts; };
static const ExtGroup XJS_NL_EXT_GROUPS[] = {
    { G_IMG, E_IMG }, { G_VID, E_VID }, { G_AUD, E_AUD }, { G_DOC, E_DOC }, { G_SHEET, E_SHEET },
    { G_SLIDE, E_SLIDE }, { G_OFF, E_OFF }, { G_ZIP, E_ZIP }, { G_EXE, E_EXE }, { G_INSTALL, E_INSTALL }, { G_SCRIPT, E_SCRIPT },
    { G_CODE, E_CODE }, { G_FONT, E_FONT }, { G_EBOOK, E_EBOOK }, { G_SUB, E_SUB }, { G_LOG, E_LOG },
    { G_TMP, E_TMP }, { G_LINK, E_LINK },
    { G_WORD, E_WORD }, { G_EXCEL, E_EXCEL }, { G_PY, E_PY }, { G_JS, E_JS }, { G_TS, E_TS },
    { G_CPP, E_CPP }, { G_CS, E_CS }, { G_APK, E_APK }, { G_ANIM, E_ANIM }, { G_TEXT, E_TEXT },
    { G_SCAN, E_SCAN }, { G_LOSS, E_LOSS }, { G_PSD, E_PSD }, { G_TEX, E_TEX }, { G_DOCKER, E_DOCKER },
    { G_NOTEPAD, E_NOTEPAD },
    { G_WEB, E_WEB }, { G_DB, E_DB }, { G_DESIGN, E_DESIGN }, { G_3D, E_3D }, { G_TORRENT, E_TORRENT },
    { G_CONF, E_CONF }, { G_CERT, E_CERT }, { G_KEY, E_KEY }, { G_VHD, E_VHD }, { G_ISO, E_ISO },
    { G_JAR, E_JAR }, { G_WPS, E_WPS },
    { G_ICON, E_ICON }, { G_DRV, E_DRV }, { G_BACKUP, E_BACKUP }, { G_MIND, E_MIND },
    { G_CAD, E_CAD }, { G_MAIL, E_MAIL }, { G_REG, E_REG }, { G_HELP, E_HELP },
    { G_VEC, E_VEC }, { G_BMAP, E_BMAP }, { G_SYSLIB, E_SYSLIB }, { G_PLUGIN, E_PLUGIN },
    { G_RING, E_RING }, { G_CONTACT, E_CONTACT }, { G_CAL, E_CAL }, { G_EDITPRJ, E_EDITPRJ },
    { G_LRC, E_LRC },
};

/* ================= 分组/扩展名解析 ================= */
static void XjsNlExtAdd(std::vector<std::wstring>& v, const std::wstring& e) {
    for (const auto& x : v) if (x == e) return;
    v.push_back(e);
}
static bool XjsNlExtGroupLookup(const std::wstring& key, std::vector<std::wstring>* out) {
    for (const auto& g : XJS_NL_EXT_GROUPS)
        for (const wchar_t* const* k = g.keys; *k; k++)
            if (_wcsicmp(key.c_str(), *k) == 0) {
                if (out) for (const wchar_t* const* e = g.exts; *e; e++) XjsNlExtAdd(*out, *e);
                return true;
            }
    return false;
}
static bool XjsNlExtKnownExt(const std::wstring& key) {
    for (const auto& g : XJS_NL_EXT_GROUPS)
        for (const wchar_t* const* e = g.exts; *e; e++)
            if (_wcsicmp(key.c_str(), *e) == 0) return true;
    return false;
}
/* 是格式分组词或已知扩展名 (对外契约, 供"收不收成名字关键词"判别用;
   裸 [a-z0-9] 串**不算** —— BarePart 什么小写串都收, 不能当"是格式"的证据) */
bool XjsNlExtKnownFormat(const std::wstring& w) {
    return XjsNlExtGroupLookup(w, NULL) || XjsNlExtKnownExt(w);
}
static bool XjsNlExtBarePart(const std::wstring& p, std::vector<std::wstring>* out, bool explicitDot,
                             bool listMode = false) {
    if (p.empty()) return false;
    if (XjsNlExtGroupLookup(p, out)) return true;
    if (XjsNlExtKnownExt(p)) { XjsNlExtAdd(*out, p); return true; }
    /* `<已知后缀>文件` (`psd文件` / `zip文件` / `mp4文件`): 组表只登记了 图片文件/视频文件/
       安装文件 那几族, 裸后缀带"文件"两字的整词此前红字 —— 后缀本体认识就等价
       (2026-11-13 缺词审计)。放在组表/裸后缀两次整词命中之后, 显式登记的 key 优先 */
    if (p.size() > 2 && p.compare(p.size() - 2, 2, L"文件") == 0) {
        const std::wstring pre = p.substr(0, p.size() - 2);
        if (XjsNlExtGroupLookup(pre, out) || XjsNlExtKnownExt(pre)) return true;
    }
    if (p.size() > 12) return false;
    /* 字符白名单。清单模式 (胶囊值 = 明确列举) 额外收 `_`/`-`：它们是**真实后缀字符**，
       `.php_cs` / `.php-cs` 磁盘上真有、对话框类型清单也照抄。2026-10-28 实锤：96 项的
       对话框清单里只有 `php_cs` 一项带下划线，整条胶囊就被读成"无法识别的扩展名或格式"
       (状态栏把整串当错误值显示，看着像"太长了"，其实是这一项不在老白名单里)。
       自然语言句子仍按老白名单 —— 那里问的是"这词像不像扩展名"，不是抄清单 */
    for (wchar_t c : p) {
        const bool alnum = (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9');
        const bool listChar = listMode && (c == L'_' || c == L'-');
        if (!alnum && !listChar) return false;
    }
    /* 单字符只收已知真实扩展名 (c/h/z), p/1/a 这类多半是打错。
       两个豁免：**用户显式写了点号** (`.e` / `*.e`) = 明确在说扩展名 (2026-10-20 用户实锤)；
       或这颗值来自**明确写出的清单** (胶囊里敲的 `v,sv,svh`) = 单字母是列举的一项，不是手滑 (2026-10-28)。
       清单豁免也只收**字母数字**单字 —— 单独一项 `-`/`_` 不是扩展名 (`txt,-,pdf` 曾编出
       Ext='-'；复合后缀里的 _- 由上面的白名单放行, 2026-10-29 补) */
    if (p.size() == 1 && !explicitDot && !XjsNlExtKnownExt(p)) {
        if (!listMode) return false;
        if (!((p[0] >= L'a' && p[0] <= L'z') || (p[0] >= L'0' && p[0] <= L'9'))) return false;
    }
    XjsNlExtAdd(*out, p);
    return true;
}
/* 一个值 → 扩展名集。支持前导点、*号、引号、点分复合 (tar.gz / pdf.doc)。
   isGroup = 这整个词是格式分组词 (图片/文档/word…), 供"否定辖域"判断用 */
static bool XjsNlExtResolve(const std::wstring& in, std::vector<std::wstring>* out, bool* isGroup = NULL,
                            bool listMode = false) {
    if (isGroup) *isGroup = false;
    std::wstring t = XjsNlExtNorm(in);
    t = XjsNlTrim(t);
    XjsNlExtStripQuotes(t);
    XjsNlExtStripCopySuffix(t);
    bool explicitDot = false;                       /* `.e` / `*.e` = 用户显式写点号 */
    while (!t.empty() && t.front() == L'*') { t.erase(0, 1); explicitDot = true; }
    while (!t.empty() && t.front() == L'.') { t.erase(0, 1); explicitDot = true; }
    while (!t.empty() && t.back() == L'.') t.pop_back();
    /* 尾 `的` 是修饰语 (`扩展名.e的` / `pdf的`): 标签剥完后会把它留在值尾 */
    while (!t.empty() && t.back() == L'的') t.pop_back();
    if (t.empty()) return false;

    if (XjsNlExtGroupLookup(t, out)) {
        if (isGroup) *isGroup = true;
        return true;
    }
    std::vector<std::wstring> one;
    if (XjsNlExtBarePart(t, &one, explicitDot, listMode)) {
        for (const auto& e : one) XjsNlExtAdd(*out, e);
        return true;
    }
    if (t.find(L'.') == std::wstring::npos) return false;

    std::vector<std::wstring> all;
    size_t at = 0;
    bool any = false;
    while (at <= t.size()) {
        const size_t d = t.find(L'.', at);
        const std::wstring p = t.substr(at, d == std::wstring::npos ? std::wstring::npos : d - at);
        if (!p.empty()) {
            if (!XjsNlExtBarePart(p, &all, explicitDot, listMode)) return false;
            any = true;
        }
        if (d == std::wstring::npos) break;
        at = d + 1;
    }
    if (!any) return false;
    for (const auto& e : all) XjsNlExtAdd(*out, e);
    return true;
}

/* ================= 词表 (一律长词在前) ================= */
static const wchar_t* const XJS_EXT_ALONE[] = {
    L"既不包括", L"既不包含", L"既不需要", L"既不想要", L"既不要", L"既非",
    L"不包括", L"不包含", L"不需要", L"不想要", L"不要", L"别要", L"甭要", L"勿要",
    /* `不显示/别显示` 与 `屏蔽` 同族 (2026-10-24 实测 `不显示临时文件` 曾整句红字 ——
       本档认得 `屏蔽临时文件`, 拆句器取反闸那边只差这两个词) */
    L"不显示", L"别显示", L"别给我",
    L"不含", L"不是", L"没有", L"无需", L"不用", L"不必", L"不选", L"别选",
    L"排除掉", L"排除", L"剔除掉", L"剔除", L"去掉", L"去除掉", L"去除", L"除去", L"除开", L"除了",
    L"过滤掉", L"过滤", L"筛除掉", L"筛除", L"删掉", L"删除掉", L"删除", L"跳过",
    L"避免", L"禁止", L"屏蔽", L"忌",
    L"别", L"甭", L"勿", L"非", L"not", L"no", L"!", L"！", NULL };
static const wchar_t* const XJS_EXT_NEG[] = {
    L"既不包括", L"既不包含", L"既不需要", L"既不想要", L"既不要", L"既非",
    L"不包括", L"不包含", L"不需要", L"不想要", L"不要", L"别要", L"甭要", L"勿要",
    L"不显示", L"别显示", L"别给我",
    L"不含", L"不是", L"没有", L"无需", L"不用", L"不必", L"不选", L"别选",
    L"排除掉", L"排除", L"剔除掉", L"剔除", L"去掉", L"去除掉", L"去除", L"除去", L"除开", L"除了",
    L"过滤掉", L"过滤", L"筛除掉", L"筛除", L"删掉", L"删除掉", L"删除", L"跳过",
    L"避免", L"禁止", L"屏蔽", L"忌", L"除",
    L"甭", L"勿", L"非", L"!", L"！", NULL };
static const wchar_t* const XJS_EXT_TAIL[] = {
    L"以外都行", L"之外都行", L"外都行", L"除外都行",
    L"以外都可以", L"之外都可以", L"外都可以", L"除外都可以",
    L"以外全都要", L"之外全都要", L"外全都要", L"除外全都要",
    L"以外都要", L"之外都要", L"外都要", L"除外都要",
    L"以外", L"之外", L"除外", L"外", NULL };
static const wchar_t* const XJS_EXT_NEG_TAIL[] = {
    L"不包含", L"不包括", L"不想要", L"不需要", L"不要了", L"别要", L"甭要", L"勿要",
    L"不用", L"不必", L"无需", L"没有", L"不含", L"不是",
    L"排除掉", L"剔除掉", L"去除掉", L"过滤掉", L"筛除掉", L"删除掉",
    L"都删掉", L"都删除", L"都剔除", L"都去掉", L"都排除",
    L"不要", L"排除", L"剔除", L"去掉", L"去除", L"删掉", L"删除",
    L"跳过", L"过滤", L"筛除", L"不选", L"别选", L"避免", L"禁止", L"屏蔽", L"忌", NULL };
static const wchar_t* const XJS_EXT_POS_TAIL[] = {
    L"保留", L"留下", L"留", L"想要", L"需要", L"选择", L"选中", L"要", NULL };
static const wchar_t* const XJS_EXT_POS_HEAD[] = {
    L"保留", L"留下", L"留", L"想要", L"需要", L"选择", L"选中", L"要", NULL };
static const wchar_t* const XJS_EXT_FILLER[] = {
    L"麻烦你", L"麻烦", L"请帮我", L"请给我", L"请", L"帮我找", L"帮我", L"帮忙", L"给我",
    L"我要找", L"我要", L"我想要", L"我想", L"查找", L"搜索", L"搜", L"查", L"显示",
    L"列出", L"列一下", L"来点", L"来一些", L"看看", L"看", L"打开", L"筛选", NULL };
static const wchar_t* const XJS_EXT_FILLER_TAIL[] = {
    L"谢谢", L"多谢", L"感谢", L"辛苦了", L"拜托", L"麻烦",
    L"也可以", L"也行", L"可以", L"行", NULL };
static const wchar_t* const XJS_EXT_SCOPE[] = {
    L"就只要", L"只要是", L"仅限于", L"只留下", L"仅留下", L"只需要", L"仅需要",
    L"只是想", L"只想要", L"就是", L"只是",
    L"只要", L"只需", L"仅需", L"仅限", L"只限", L"限定", L"只求", L"只取", L"只留",
    L"仅留", L"仅取", L"单单", L"只有", L"专门要", L"专门", L"光是", L"单是", L"纯是",
    L"仅仅是", L"仅是", L"一定要", L"必须", L"非要", L"非得",
    L"就", L"只", L"光", L"单", L"纯", L"仅", L"要", L"想要", L"需要", NULL };
static const wchar_t* const XJS_EXT_QUANT[] = {
    L"每一种", L"每一个", L"每种", L"每个", L"各个", L"各种", L"一切",
    L"全部", L"所有", L"任何", L"任意", L"全都", L"每", NULL };
static const wchar_t* const XJS_EXT_CONJ[] = {
    L"但是", L"而且", L"并且", L"然后", L"但", L"而", L"且", L"也", L"又", L"还", L"并", NULL };
static const wchar_t* const XJS_EXT_LEAD_PARTICLE[] = { L"把", L"的", L"地", L"得", NULL };
static const wchar_t* const XJS_EXT_TAIL_PARTICLE[] = {
    L"吧", L"呢", L"啊", L"呀", L"哦", L"嘛", L"哈", L"啦", L"了", L"哟", L"噢", L"呗",
    L"吗", L"的", L"地", L"得", NULL };
static const wchar_t* const XJS_EXT_NOUN[] = {
    L"文件格式", L"文件类型", L"后缀名", L"扩展名", L"后缀", L"格式", L"类型",
    L"源代码", L"源文件", L"源码",
    L"文件", L"文档", L"档案", L"档", L"这类", L"那种", L"这种", L"之类", L"东西", L"类",
    /* 软件族后缀名词 (2026-10-31 百万句语料: `flv格式的软件` 红字 —— 这族词做后缀时
       整串按前面的格式词落一条, 不再切出 AND 恒空的第二条件) */
    L"软件", L"程序", L"应用", L"驱动程序", L"游戏", L"工具", NULL };
static const wchar_t* const XJS_EXT_MARK_ONLY[] = {
    L"其他的都不要", L"其它的都不要", L"其余的都不要", L"别的都不要",
    L"其他都不要", L"其它都不要", L"其余都不要",
    L"其他的不要", L"其它的不要", L"其余的不要",
    L"其他全不要", L"其它全不要", L"其余全不要", L"别的全不要",
    L"其他不想要", L"其它不想要", L"其余不想要", L"别的不想要",
    L"其他都不想要", L"其它都不想要", L"其余都不想要", L"别的都不想要",
    L"其他都别要", L"其它都别要", L"其余都别要", L"别的都别要",
    L"其他不要", L"其它不要", L"其余不要", L"别的不要", NULL };
/* 不依赖前文的"全量"词: 已经有具体条件时只起强调作用 (图片 全部 = 图片) */
static const wchar_t* const XJS_EXT_MARK_ALL[] = {
    L"全部都要", L"全都要", L"全部都行", L"全都行", L"全部都可以", L"全都可以", L"全部要", L"全要",
    L"都要", L"都行", L"都可以", L"都成", L"也行", L"也可以", L"就行", L"即可",
    L"就可以了", L"就好了", L"就可以", L"就好", L"随便", L"不限", L"啥都行", L"都无所谓",
    L"全部", L"所有", L"任何", L"任意", L"一切", L"全都", NULL };
/* "其他/别的/剩下的…都要" = 除已排除项外全部都要: 清掉正选集, 只保留排除集 */
static const wchar_t* const XJS_EXT_MARK_COMP_ALL[] = {
    L"其他全部都要", L"其它全部都要", L"其余全部都要", L"别的全部都要",
    L"其他全都要", L"其它全都要", L"其余全都要", L"别的全都要",
    L"其他都要", L"其它都要", L"其余都要", L"别的都要",
    L"其他也要", L"其它也要", L"其余也要", L"别的也要",
    L"其他的都要", L"其它的都要", L"其余的都要",
    L"其他都行", L"其它都行", L"其余都行", L"别的都行",
    L"其他也行", L"其它也行", L"其余也行", L"别的也行",
    L"其他也可以", L"其它也可以", L"其余也可以", L"别的也可以",
    L"其他可以", L"其它可以", L"其余可以", L"别的可以",
    L"其他都可以", L"其它都可以", L"其余都可以", L"别的都可以",
    L"其他的都行", L"其它的都行", L"其余的都行",
    L"其他的都可以", L"其它的都可以", L"其余的都可以",
    L"其他随便", L"其它随便", L"其余随便", L"别的随便",
    L"其他都随便", L"其它都随便", L"其余都随便", L"别的都随便",
    L"其他都随意", L"其它都随意", L"其余都随意", L"别的都随意",
    L"其他无所谓", L"其它无所谓", L"其余无所谓", L"别的无所谓",
    L"其他任何", L"其它任何", L"其余任何", L"别的任何",
    L"其他全部", L"其它全部", L"其余全部", L"别的全部",
    L"余下的都要", L"剩下的都要", L"余下都要", L"剩下都要", L"剩余的都要", L"剩余都要",
    L"余下的都行", L"剩下的都行", L"余下的都可以", L"剩下的都可以",
    L"其他", L"其它", L"其余", L"别的", L"剩下", L"余下", L"剩余", NULL };
static const wchar_t* const XJS_EXT_MARK_NEG_ALL[] = {
    L"全部都排除掉", L"全部排除掉", L"全都排除掉", L"都排除掉",
    L"全部都排除", L"全部排除", L"全排除", L"全都排除", L"都排除",
    L"都过滤", L"都筛除", L"都跳过", L"都删除", L"都剔除", L"都去掉",
    L"全部都不想要", L"全都不想要", L"都不想要",
    L"全部都不要", L"全都不要", L"都不要", L"全部都别要", L"全都别要", L"都别要",
    L"全部不要", L"全不要", L"全都不要", NULL };

/* 整词就是这些词 = 标记/连接词, 不按扩展名认 */
static bool XjsNlExtIsConnectorWord(const std::wstring& s) {
    return XjsNlExtEq(s, L"or") || XjsNlExtEq(s, L"and") || XjsNlExtEq(s, L"plus") ||
           XjsNlExtEq(s, L"also") || XjsNlExtEq(s, L"和") || XjsNlExtEq(s, L"及") ||
           XjsNlExtEq(s, L"或") || XjsNlExtEq(s, L"与") || XjsNlExtEq(s, L"跟") ||
           XjsNlExtEq(s, L"同");
}

/* ================= 分词 ================= */
struct XjsNlExtTok {
    std::wstring text;
    bool hardBefore = false;
    bool connBefore = false;
    bool spaceOnlyBefore = false;
};
/* 分隔符长度; conn/hard/spaceOnly 出参 */
static size_t XjsNlExtSepAt(const std::wstring& s, size_t i, bool* conn, bool* hard, bool* spaceOnly) {
    static const wchar_t* const MULTI[] = {
        L"或者", L"或是", L"还是", L"还有", L"以及", L"及其", L"加上", L"并且", L"然后", L"而且", L"但是", NULL };
    for (const wchar_t* const* p = MULTI; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.compare(i, n, *p) == 0) { if (conn) *conn = true; return n; }
    }
    if (i >= s.size()) return 0;
    const wchar_t c = s[i];
    if (c == L';' || c == L'|' || c == 0x3002 || c == L'\n' || c == L'\r') {
        if (hard) *hard = true;
        if (spaceOnly) *spaceOnly = false;
        return 1;
    }
    if (c == L' ' || c == L'\t') {
        if (spaceOnly) *spaceOnly = true;
        return 1;
    }
    if (c == L',' || c == 0x3001 || c == L'+' || c == L'&' || c == L'/' || c == L'\\' ||
        c == L'~' || c == 0x00B7 || c == 0x2014 || c == 0x2013 || c == L':' || c == 0xFE51 ||
        c == 0x3001) {
        if (conn) *conn = true;
        if (spaceOnly) *spaceOnly = false;
        return 1;
    }
    if (c == L'和' || c == L'及' || c == L'或' || c == L'与' || c == L'跟' || c == L'同' ||
        c == L'但' || c == L'而' || c == L'且' || c == L'也' || c == L'又' || c == L'还' || c == L'并') {
        if (conn) *conn = true;
        if (spaceOnly) *spaceOnly = false;
        return 1;
    }
    return 0;
}
static std::vector<XjsNlExtTok> XjsNlExtTokenize(const std::wstring& s) {
    std::vector<XjsNlExtTok> out;
    size_t i = 0;
    while (i < s.size()) {
        bool hard = false, conn = false, spaceOnly = true, anySep = false;
        while (i < s.size()) {
            bool c = false, h = false, sp = false;
            const size_t n = XjsNlExtSepAt(s, i, &c, &h, &sp);
            if (!n) break;
            anySep = true;
            conn = conn || c;
            hard = hard || h;
            spaceOnly = spaceOnly && sp;
            i += n;
        }
        if (i >= s.size()) break;
        const size_t start = i;
        while (i < s.size()) {
            bool c = false, h = false, sp = false;
            if (XjsNlExtSepAt(s, i, &c, &h, &sp)) break;
            i++;
        }
        if (i > start) {
            XjsNlExtTok t;
            t.text = s.substr(start, i - start);
            t.hardBefore = hard;
            t.connBefore = conn;
            t.spaceOnlyBefore = anySep ? spaceOnly : false;
            out.push_back(t);
        }
    }
    return out;
}
/* 把 "p d f" / "o f f i c e" 这类逐字母输入并回一个已知词 (只在空白分隔、且拼接结果是已知组/扩展名时) */
static void XjsNlExtMergeLetters(std::vector<XjsNlExtTok>& t) {
    for (size_t i = 0; i < t.size();) {
        const std::wstring& w = t[i].text;
        if (w.size() != 1 || !( (w[0] >= L'a' && w[0] <= L'z') || (w[0] >= L'0' && w[0] <= L'9') )) { i++; continue; }
        size_t j = i + 1;
        std::wstring cat = w, best;
        size_t bestEnd = i;
        while (j < t.size() && t[j].text.size() == 1 &&
               ((t[j].text[0] >= L'a' && t[j].text[0] <= L'z') || (t[j].text[0] >= L'0' && t[j].text[0] <= L'9')) &&
               t[j].spaceOnlyBefore && !t[j].connBefore && !t[j].hardBefore && cat.size() < 12) {
            cat += t[j].text;
            if (cat.size() >= 2 && (XjsNlExtGroupLookup(cat, NULL) || XjsNlExtKnownExt(cat))) {
                best = cat;
                bestEnd = j;
            }
            j++;
        }
        if (bestEnd > i) {
            t[i].text = best;
            t.erase(t.begin() + i + 1, t.begin() + bestEnd + 1);
        }
        i++;
    }
}

/* ================= 词条裁剪 (取最长匹配, 不依赖表内书写顺序) ================= */
static bool XjsNlExtCutPrefixBest(std::wstring& s, const wchar_t* const* list, bool allowWhole) {
    size_t best = 0;
    for (const wchar_t* const* p = list; *p; p++) {
        const size_t n = wcslen(*p);
        if (n > best && s.size() >= n && (allowWhole || s.size() > n) &&
            _wcsnicmp(s.c_str(), *p, n) == 0) best = n;
    }
    if (!best) return false;
    s.erase(0, best);
    return true;
}
static bool XjsNlExtCutSuffixBest(std::wstring& s, const wchar_t* const* list, bool allowWhole) {
    size_t best = 0;
    for (const wchar_t* const* p = list; *p; p++) {
        const size_t n = wcslen(*p);
        if (n > best && s.size() >= n && (allowWhole || s.size() > n) &&
            _wcsnicmp(s.c_str() + s.size() - n, *p, n) == 0) best = n;
    }
    if (!best) return false;
    s.resize(s.size() - best);
    return true;
}

/* ================= 补集标记 ================= */
enum XjsNlExtMark { XEM_NONE = 0, XEM_ONLY, XEM_ALL, XEM_NEG_ALL };
static bool XjsNlExtCutMarkerBest(std::wstring& s, XjsNlExtMark* mark, bool allowWhole) {
    size_t best = 0;
    XjsNlExtMark bestm = XEM_NONE;
    struct MList { const wchar_t* const* list; XjsNlExtMark m; };
    const MList lists[] = {
        { XJS_EXT_MARK_ONLY, XEM_ONLY },
        { XJS_EXT_MARK_ALL, XEM_ALL },
        { XJS_EXT_MARK_NEG_ALL, XEM_NEG_ALL },
    };
    for (const auto& l : lists) {
        for (const wchar_t* const* p = l.list; *p; p++) {
            const size_t n = wcslen(*p);
            if (n > best && s.size() >= n && (allowWhole || s.size() > n) &&
                _wcsnicmp(s.c_str() + s.size() - n, *p, n) == 0) {
                best = n;
                bestm = l.m;
            }
        }
    }
    if (bestm == XEM_NONE) return false;
    s.resize(s.size() - best);
    if (mark) *mark = bestm;
    return true;
}
static bool XjsNlExtIsNounWord(const std::wstring& t) {
    for (const wchar_t* const* p = XJS_EXT_NOUN; *p; p++) if (XjsNlExtEq(t, *p)) return true;
    return false;
}
/* 后缀名词: 整词本身已是分组词/已知扩展名时不动 (文档 / 图片文件 / 文本文件) */
static bool XjsNlExtCutNoun(std::wstring& t) {
    if (t.empty()) return false;
    if (XjsNlExtGroupLookup(t, NULL) || XjsNlExtKnownExt(t)) return false;
    return XjsNlExtCutSuffixBest(t, XJS_EXT_NOUN, true);
}
/* 整串是不是格式分组短语 (`光盘镜像` / `虚拟磁盘文件` = 分组词 + 可选后缀名词)。
   给 @一句话 在路径切分前认领用: `光盘` / `虚拟磁盘` 同时是盘符类别词, 先切会把一个格式短语
   拆成 PATH + EXT (2026-10-21 审计)。与 XjsNlExtSql 不同, 这里**只认整串**, 不做否定/并集。 */
bool XjsNlExtIsGroupPhrase(const std::wstring& raw) {
    std::wstring t = XjsNlExtNorm(raw);
    t = XjsNlTrim(t);
    XjsNlExtStripQuotes(t);
    XjsNlExtStripCopySuffix(t);
    while (!t.empty() && t.back() == L'的') t.pop_back();
    if (t.empty()) return false;
    if (XjsNlExtGroupLookup(t, NULL)) return true;
    std::wstring p = t;
    while (XjsNlExtCutNoun(p)) { }
    return !p.empty() && p != t && XjsNlExtGroupLookup(p, NULL);
}

/* ================= 上下文 ================= */
struct XjsNlExtCtx {
    std::vector<std::wstring> pos;
    std::vector<std::wstring> neg;
    size_t sentPos = 0;          /* 当前句已收的正选起点 */
    size_t sentNeg = 0;          /* 当前句已收的排除起点 */
    size_t plainPosStart = 0;    /* 本句"普通清单项"起点: 词尾否定只吞这些, 不吞显式"要"的 */
    bool pendingNeg = false;     /* 否定前缀/孤立否定词, 作用于后续项 */
    bool pendingNegAlone = false;/* 这个否定是孤立否定词 (不要/非/除了): 句尾无对象时翻转本句正选 */
    bool pendingNegGroup = false;/* 刚被否定的是格式分组: 空格后的具体扩展名视为新正选 */
    bool allMode = false;        /* 只有全量词, 无具体条件 */
    bool explicitList = false;   /* 值来自明确写出的清单 (胶囊) = 单字母扩展名照收 */
};
static void XjsNlExtMoveRange(std::vector<std::wstring>& src, size_t from,
                              std::vector<std::wstring>& dst) {
    if (from >= src.size()) return;
    for (size_t k = from; k < src.size(); k++) XjsNlExtAdd(dst, src[k]);
    src.resize(from);
}
/* 以外/之外: 有排除项 = 关闭"除了…之外"; 否则翻转本句全部正选 */
static bool XjsNlExtApplyTail(XjsNlExtCtx& c) {
    if (c.neg.size() > c.sentNeg) {
        c.sentPos = c.pos.size();
        c.sentNeg = c.neg.size();
        c.plainPosStart = c.pos.size();
        return true;
    }
    if (c.pos.size() > c.sentPos) {
        XjsNlExtMoveRange(c.pos, c.sentPos, c.neg);
        c.sentPos = c.pos.size();
        c.sentNeg = c.neg.size();
        c.plainPosStart = c.pos.size();
        return true;
    }
    return false;                /* 孤零零的"以外"没有指代对象 */
}
/* 其他不要 / 别的不要: 有正选 = 只要这些; 只有排除 = 把排除翻成正选 */
static bool XjsNlExtApplyOnly(XjsNlExtCtx& c) {
    const size_t np = c.pos.size() - c.sentPos;
    const size_t nn = c.neg.size() - c.sentNeg;
    if (np == 0 && nn > 0) XjsNlExtMoveRange(c.neg, c.sentNeg, c.pos);
    else if (np == 0 && nn == 0) return false;
    c.sentPos = c.pos.size();
    c.sentNeg = c.neg.size();
    c.plainPosStart = c.pos.size();
    return true;
}
/* 其他都要 / 其他都行: 有具体条件就保持; 没条件 = 全部 */
static bool XjsNlExtApplyAll(XjsNlExtCtx& c) {
    const bool has = c.pos.size() > c.sentPos || c.neg.size() > c.sentNeg;
    if (!has) { c.allMode = true; return true; }
    c.sentPos = c.pos.size();
    c.sentNeg = c.neg.size();
    c.plainPosStart = c.pos.size();
    return true;
}
/* 都不要: 本句正选全翻成排除; 本句只有排除 (除了X都不要) = 只要 X */
static bool XjsNlExtApplyNegAll(XjsNlExtCtx& c) {
    /* 正选只吞"普通清单项": `pdf和css要,js和ts都不要` 不能把显式"要"的 pdf/css 翻掉 */
    const size_t np = c.pos.size() - c.plainPosStart;
    const size_t nn = c.neg.size() - c.sentNeg;
    if (np > 0) XjsNlExtMoveRange(c.pos, c.plainPosStart, c.neg);
    else if (nn > 0) XjsNlExtMoveRange(c.neg, c.sentNeg, c.pos);
    else return false;
    c.sentPos = c.pos.size();
    c.sentNeg = c.neg.size();
    c.plainPosStart = c.pos.size();
    return true;
}

/* ================= 单 term 处理 ================= */
struct XjsNlExtFlags {
    bool neg = false;
    bool trailingNeg = false;    /* 不要/不想要 贴在词尾: 作用于本句已收的整串清单 */
    bool pos = false;
    bool tail = false;
    bool onlyMark = false;
    bool allMark = false;
    bool complementAll = false;  /* 其他/别的…都要: 全量相对排除集, 不是强调 */
    bool negAllMark = false;
    bool hadFiller = false;
    bool hadNoun = false;
    bool hadQuant = false;
    bool hadParticle = false;
    bool hadConnector = false;
};
static void XjsNlExtSetMark(XjsNlExtFlags& f, XjsNlExtMark m) {
    if (m == XEM_ONLY) f.onlyMark = true;
    else if (m == XEM_ALL) f.allMark = true;
    else if (m == XEM_NEG_ALL) f.negAllMark = true;
}
/* "其他/别的…都要" 单独认: 它表示"除已排除项外全都要", 与裸"全部/都要"的强调语义不同 */
static bool XjsNlExtCutCompAll(std::wstring& t) {
    return XjsNlExtCutSuffixBest(t, XJS_EXT_MARK_COMP_ALL, true);
}
/* 词中间的否定词 (`图片不要jpg` `只要图片不要视频` `非图片非视频`): 找不到 = 假。
   必须是"前面至少有一个字符", 所以开头的否定词仍归前缀处理。 */
static bool XjsNlExtMidNegAt(const std::wstring& t, size_t* at, size_t* len) {
    static const wchar_t* const MID[] = {
        L"不包括", L"不包含", L"不想要", L"不需要", L"不要", L"别要", L"不含", L"排除", L"剔除",
        L"去掉", L"去除", L"过滤", L"筛除", L"删掉", L"删除", L"非", NULL };
    size_t best = std::wstring::npos, bl = 0;
    for (const wchar_t* const* p = MID; *p; p++) {
        const size_t n = wcslen(*p);
        const size_t pos = t.find(*p, 1);
        if (pos != std::wstring::npos && pos > 0 && pos < best) { best = pos; bl = n; }
    }
    if (best == std::wstring::npos) return false;
    *at = best; *len = bl;
    return true;
}

static bool XjsNlExtTerm(XjsNlExtCtx& c, const XjsNlExtTok& tok) {
    std::wstring t = XjsNlExtNorm(tok.text);
    t = XjsNlTrim(t);
    XjsNlExtStripQuotes(t);
    XjsNlExtStripCopySuffix(t);
    if (t.empty()) return true;
    if (XjsNlExtIsConnectorWord(t)) return true;
    if (t == L"*") { c.allMode = true; return true; }

    /* 空格后紧跟的名词是"后缀"而非并列条件: pdf 文件 / 图片 格式 / 压缩包 类型。
       **整词自己就是分组词/已知扩展名时不许当后缀** (`视频 文档` 的 `文档` 是 G_DOC、
       `代码 源码` 的 `源码` 是 G_CODE): 与本文件 XjsNlExtCutNoun 同一道闸, 漏了它就把用户
       要的整组静默丢掉 (违反铁律①"读不懂也不丢条件") */
    if (tok.spaceOnlyBefore && (!c.pos.empty() || !c.neg.empty()) && XjsNlExtIsNounWord(t) &&
        !XjsNlExtGroupLookup(t, NULL) && !XjsNlExtKnownExt(t)) return true;

    /* 只有一个点/一串点: pdf . png 里的点当分隔符跳过; 单独的点读不懂 */
    bool onlyDots = true;
    for (wchar_t ch : t) if (ch != L'.') { onlyDots = false; break; }
    if (onlyDots) return !c.pos.empty() || !c.neg.empty();

    XjsNlExtFlags f;
    for (;;) {
        if (t.empty()) break;
        /* 0. 整词就是格式分组键 (`光盘映像` / `纯文本` / `高清视频`): 不再剥词首词尾 ——
           词首表里的单字 scope (`光`/`纯`/`全`…) 会吃掉分组键首字, 让整条读不懂
           (`光盘映像` 曾剥成 `盘映像`, 2026-10-21 审计) */
        if (XjsNlExtGroupLookup(t, NULL)) break;
        /* 1. 整词就是否定词 / 标记 / 连接词 */
        if (XjsNlExtInList(t, XJS_EXT_ALONE)) {
            /* 孤立否定词直接生效并返回: **不要设 f.neg** —— 下面 `if (f.neg)` 分支会把
               pendingNegAlone 清成 false, 于是 `图片 不要` 不会在句尾翻转正选, 反而变成
               "只要图片" (与用户原话相反, 2026-10-19 实锤)。pendingNegAlone 留给入口末尾统一翻转。 */
            c.pendingNeg = true;
            c.pendingNegAlone = true;
            c.pendingNegGroup = false;
            return true;
        }
        XjsNlExtMark mk = XEM_NONE;
        if (XjsNlExtCutCompAll(t)) {
            f.allMark = true;
            f.complementAll = true;
            continue;
        }
        if (XjsNlExtCutMarkerBest(t, &mk, true)) {
            XjsNlExtSetMark(f, mk);
            continue;
        }
        if (XjsNlExtIsConnectorWord(t)) { t.clear(); break; }

        /* 2. 词首: 把/的 → 连词 → 保留/要 → 只/光/就… → 请/帮我… → 全部/所有 → 否定 */
        if (XjsNlExtCutPrefixBest(t, XJS_EXT_LEAD_PARTICLE, true)) { f.hadParticle = true; continue; }
        if (XjsNlExtCutPrefixBest(t, XJS_EXT_CONJ, true)) { f.hadConnector = true; continue; }
        if (XjsNlExtCutPrefixBest(t, XJS_EXT_POS_HEAD, true)) { f.pos = true; continue; }
        if (XjsNlExtCutPrefixBest(t, XJS_EXT_SCOPE, true)) { f.pos = true; continue; }
        if (XjsNlExtCutPrefixBest(t, XJS_EXT_FILLER, true)) { f.hadFiller = true; continue; }
        if (XjsNlExtCutPrefixBest(t, XJS_EXT_QUANT, true)) { f.hadQuant = true; continue; }
        if (XjsNlExtCutPrefixBest(t, XJS_EXT_NEG, true)) {
            if (f.neg) return false;                       /* 双重否定 (不要不含pdf / !!pdf) = 说不清 */
            f.neg = true; continue;
        }

        /* 3. 词尾: 语气词 → 以外 → 补集标记 → 谢谢 → 文件/格式 → 不要/保留 */
        if (XjsNlExtCutSuffixBest(t, XJS_EXT_TAIL_PARTICLE, true)) { f.hadParticle = true; continue; }
        if (XjsNlExtCutSuffixBest(t, XJS_EXT_TAIL, true)) { f.tail = true; continue; }
        if (XjsNlExtCutCompAll(t)) { f.allMark = true; f.complementAll = true; continue; }
        if (XjsNlExtCutMarkerBest(t, &mk, true)) { XjsNlExtSetMark(f, mk); continue; }
        if (!XjsNlExtGroupLookup(t, NULL) && !XjsNlExtKnownExt(t) &&
            XjsNlExtCutSuffixBest(t, XJS_EXT_FILLER_TAIL, true)) { f.hadFiller = true; continue; }
        if (XjsNlExtCutNoun(t)) { f.hadNoun = true; continue; }
        if (XjsNlExtCutSuffixBest(t, XJS_EXT_NEG_TAIL, true)) { f.neg = true; f.trailingNeg = true; continue; }
        if (XjsNlExtCutSuffixBest(t, XJS_EXT_POS_TAIL, true)) { f.pos = true; continue; }
        break;
    }
    /* 除视频外 / 除此以外: 剥掉剩下的"除"字 */
    if (f.tail && !t.empty() && XjsNlExtStarts(t, L"除") &&
        !XjsNlExtStarts(t, L"除了") && !XjsNlExtStarts(t, L"除去")) {
        t.erase(0, 1);
        f.neg = true;
    }

    /* 词中间的否定词: `图片不要jpg` / `只要图片不要视频` / `非图片非视频` / `不要图片不要视频`
       —— 按否定词切成若干节, 首节沿用当前否定态, 之后每遇一个否定词后续都转否定 */
    {
        size_t midAt = 0, midLen = 0;
        if (!t.empty() && XjsNlExtMidNegAt(t, &midAt, &midLen)) {
            bool neg = f.neg || f.tail || c.pendingNeg;
            std::wstring rest = t;
            auto addHead = [&](const std::wstring& h, bool negative) -> bool {
                std::wstring one = XjsNlExtNorm(h);
                one = XjsNlTrim(one);
                XjsNlExtStripQuotes(one);
                XjsNlExtStripCopySuffix(one);
                XjsNlExtCutSuffixBest(one, XJS_EXT_TAIL_PARTICLE, true);
                XjsNlExtCutNoun(one);
                if (one.empty()) return true;
                std::vector<std::wstring> set;
                if (!XjsNlExtResolve(one, &set, NULL, c.explicitList)) return false;
                for (const auto& e : set) XjsNlExtAdd(negative ? c.neg : c.pos, e);
                return true;
            };
            for (;;) {
                size_t at = 0, len = 0;
                if (!XjsNlExtMidNegAt(rest, &at, &len)) {
                    if (!rest.empty() && !addHead(rest, neg)) return false;
                    break;
                }
                const std::wstring head = rest.substr(0, at);
                if (!head.empty() && !addHead(head, neg)) return false;
                rest = rest.substr(at + len);
                neg = true;
            }
            c.pendingNeg = false;
            c.pendingNegAlone = false;
            c.pendingNegGroup = false;
            if (c.pos.size() + c.neg.size() > XJS_NL_EXT_CAP) return false;
            return true;
        }
    }

    if (t.empty()) {
        if (f.tail) { c.pendingNeg = false; c.pendingNegAlone = false; c.pendingNegGroup = false; return XjsNlExtApplyTail(c); }
        if (f.onlyMark) { c.pendingNeg = false; c.pendingNegAlone = false; c.pendingNegGroup = false; return XjsNlExtApplyOnly(c); }
        if (f.negAllMark) { c.pendingNeg = false; c.pendingNegAlone = false; c.pendingNegGroup = false; return XjsNlExtApplyNegAll(c); }
        if (f.allMark) {
            c.pendingNeg = false;
            c.pendingNegAlone = false;
            c.pendingNegGroup = false;
            if (f.complementAll) {
                c.pos.clear();
                c.sentPos = 0;
                c.plainPosStart = 0;
                if (c.neg.empty()) c.allMode = true;
                c.sentNeg = c.neg.size();
                return true;
            }
            return XjsNlExtApplyAll(c);
        }
        if (f.neg) { c.pendingNeg = true; c.pendingNegAlone = false; c.pendingNegGroup = false; return true; }
        if (f.pos) return !c.pos.empty() || !c.neg.empty() || c.allMode;
        if ((f.hadNoun || f.hadQuant) && c.pos.empty() && c.neg.empty()) { c.allMode = true; return true; }
        if (!c.pos.empty() || !c.neg.empty() || c.allMode) return true;
        return false;
    }

    std::vector<std::wstring> set;
    bool isGroup = false;
    /* 名词/助词剥完剩下的**裸 [a-z0-9] 非已知格式** (`todo的文件` 剥完的 `todo`): 那是取值里的
       关键词不是扩展名 —— BarePart 什么小写串都收, 收下就把 `含有todo的文件` 撕成
       `含有` + `todo` 两颗垃圾 (2026-10-25 实锤)。整词回空交回名称档; 直接搜非标准扩展
       名请带点写 (`.todo`) */
    if ((f.hadNoun || f.hadParticle) && !t.empty()) {
        bool bare = true;
        for (wchar_t ch : t)
            if (!((ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9'))) { bare = false; break; }
        if (bare && !XjsNlExtKnownFormat(t)) return false;
    }
    if (!XjsNlExtResolve(t, &set, &isGroup, c.explicitList)) return false;
    /* 后置否定贴在词尾 (`pdf和css不要`) 或词尾"除外/以外" (`pdf和css除外`)
       = 本句普通清单项都不要, 不只是最后一个词;
       显式"要"过的项 (`pdf要,css不要`) 不吞 */
    if (f.trailingNeg || f.tail) {
        XjsNlExtMoveRange(c.pos, c.plainPosStart, c.neg);
        c.plainPosStart = c.pos.size();
        c.sentPos = c.pos.size();
        c.sentNeg = c.neg.size();
    }
    /* 否定辖域: "不要图片 pdf" 里的 pdf 是空格后的具体扩展名 = 新正选;
       "不要图片 视频" 里 视频 仍是分组, 继续归否定 (= 两个都不要)。
       后置否定 ("图片不要 jpg") 不适用这条 —— 它本来就是清单级否定。 */
    const bool closeNeg = c.pendingNeg && c.pendingNegGroup && tok.spaceOnlyBefore && !isGroup;
    bool negative = f.neg || f.tail || c.pendingNeg;
    if (f.pos || closeNeg) {
        negative = false;
        c.pendingNeg = false;
        c.pendingNegAlone = false;
        c.pendingNegGroup = false;
    }
    if (negative) {
        c.pendingNeg = true;
        c.pendingNegAlone = false;
        c.pendingNegGroup = isGroup && !f.trailingNeg && !f.tail;
    } else {
        c.pendingNegAlone = false;
        c.pendingNegGroup = false;
    }
    for (const auto& e : set) XjsNlExtAdd(negative ? c.neg : c.pos, e);
    if (c.pos.size() + c.neg.size() > XJS_NL_EXT_CAP) return false;
    if (f.trailingNeg) {
        c.sentPos = c.pos.size();
        c.sentNeg = c.neg.size();
    } else if (!negative && (f.pos || closeNeg)) {
        /* 显式"要/保留/只"过的一项是一条新正选, 后续词尾否定不再回头吞它 */
        c.plainPosStart = c.pos.size();
    }

    if (f.onlyMark || f.allMark || f.negAllMark) {
        c.pendingNeg = false;
        c.pendingNegAlone = false;
        c.pendingNegGroup = false;
        if (f.onlyMark) return XjsNlExtApplyOnly(c);
        if (f.negAllMark) return XjsNlExtApplyNegAll(c);
        if (f.allMark) {
            if (f.complementAll) {
                c.pos.clear();
                c.sentPos = 0;
                c.plainPosStart = 0;
                if (c.neg.empty()) c.allMode = true;
                c.sentNeg = c.neg.size();
                return true;
            }
            return XjsNlExtApplyAll(c);
        }
        return true;
    }
    return true;
}

/* ================= 入口 ================= */
/* `视频或文件夹` = 扩展名/格式分组 OR 纯类型词 (`文件` / `文件夹` / `目录`)。
   扩展名档的谓词结构是"扩展名集合 AND 类型", 混合成 OR 只能在这一层拼
   (2026-10-19 用户口径 "应该是 @扩展名:视频或文件夹, 而不是拆成 @扩展名:视频 @扩展名:或文件夹")。
   只收**两侧都是正选**的简单形态: 一侧是扩展名/分组、另一侧是纯类型词;
   两侧都是类型/都是扩展名时不在这里处理 (后者本来就按多选并集走既有路径)。
   递归调用自身解析扩展名侧 —— 连接词每次都会把它切短, 不会成环。 */
static bool XjsNlExtStartsNeg(const std::wstring& s) {
    static const wchar_t* const NEG[] = {
        L"不想要", L"不需要", L"不包括", L"不包含", L"不是", L"不要", L"别要", L"不含",
        L"排除", L"剔除", L"去掉", L"去除", L"过滤", L"筛除", L"删除", L"删掉",
        L"除了", L"除去", L"非", L"除", L"!", L"！", NULL };
    for (const wchar_t* const* p = NEG; *p; p++) if (s.find(*p) != std::wstring::npos) return true;
    return false;
}
static bool XjsNlExtTypeOr(const char* col, const std::wstring& s, std::string* out, bool listMode) {
    static const wchar_t* const JOIN[] = {
        L"或者", L"或是", L"还是", L"以及", L"和", L"与", L"及", L"、", L",", L"，", L"或", NULL
    };
    const std::string HEAD = XJS_SQL_ALLTABLE " WHERE ";
    for (const wchar_t* const* p = JOIN; *p; p++) {
        const size_t n = wcslen(*p);
        for (size_t at = s.find(*p); at != std::wstring::npos && at > 0; at = s.find(*p, at + 1)) {
            const std::wstring l = XjsNlTrim(s.substr(0, at));
            const std::wstring r = XjsNlTrim(s.substr(at + n));
            if (l.empty() || r.empty()) continue;
            int dl = -1, dr = -1;
            const bool lt = XjsNlTypeExpr(l, &dl);
            const bool rt = XjsNlTypeExpr(r, &dr);
            if (lt == rt) continue;              /* 同一侧 = 交给既有路径 (多选并集 / 纯类型) */
            const std::wstring& ext = lt ? r : l;
            const int dir = lt ? dl : dr;   /* 取**类型词那一侧**的方向 (左侧是类型 = dl) */
            if (XjsNlExtStartsNeg(ext)) continue; /* 否定不在这里拼 OR (口径未定义, 不猜) */
            /* listMode 必须穿过这里: 清单模式里单字母/`_`/`-` 是明确列举, 不穿的话
               `v或文件夹` 这类混合清单的扩展名侧按自然句口径解析, 单字母被拒 → 整颗红字
               (2026-11-07 对账: 本函数其他递归点都穿了, 唯这一处漏) */
            std::string es = XjsNlExtSql(col, ext, listMode);
            if (es.compare(0, HEAD.size(), HEAD) != 0) continue;
            es.erase(0, HEAD.size());
            const std::string type = (dir < 0) ? std::string("1=1")
                                               : ("IsDir = " + std::to_string(dir));
            *out = HEAD + "((" + es + ") OR (" + type + "))";
            return true;
        }
    }
    return false;
}
/* 分辨率写法 (`1080p` / `1920x1080` / 被截半的 `1920x`): 不是扩展名, 也不是尺寸 */
static bool XjsNlExtResShape(const std::wstring& w) {
    size_t i = 0;
    while (i < w.size() && w[i] >= L'0' && w[i] <= L'9') i++;
    if (i < 2 || i == w.size()) return false;
    const wchar_t c = w[i];
    /* `1920x` / `1920x1` / `1920x1080`: 数字打头紧跟 x = 分辨率写法 (含被逐词解析截半的那一种) */
    if (i >= 3 && (c == L'x' || c == L'X' || c == L'×')) {
        if (i + 1 == w.size()) return true;
        size_t k = i + 1, d2 = 0;
        while (k < w.size() && w[k] >= L'0' && w[k] <= L'9') { k++; d2++; }
        return d2 >= 1 && k == w.size();
    }
    return i + 1 == w.size() && i >= 3 && (c == L'p' || c == L'P');
}

static std::string XjsNlExtSqlMake(const char* col, const std::wstring& raw, bool listMode) {
    if (!col) return std::string();
    /* `过滤<分组词/扩展名>` 的惯用语义是**排除** (本档词表 XJS_EXT_NEG 也把 `过滤` 当否定词),
       但句首剥离表把 `过滤` 当祈使剥掉, 剥完剩下的分组正选与用户原意正相反
       (`过滤临时的` 曾出 Ext IN = "只要临时文件", 2026-10-25 实锤 P0)。
       原串以 `过滤` 打头且**剩余部分本档能读出非平凡正选**时按否定重读;
       `过滤出` 打头不算 —— 那是"筛出来"的正选 (LEAD 表长词先剥); 剩余部分本档
       读不出的 (`过滤中文` = 名称特征) 照旧交回原链路。 */
    {
        const std::wstring rawT = XjsNlTrim(raw);
        if (rawT.size() >= 4 && rawT.compare(0, 2, L"过滤") == 0 && rawT.compare(0, 3, L"过滤出") != 0) {
            const std::wstring rest = XjsNlTrim(rawT.substr(2));
            if (!rest.empty()) {
                const std::string probe = XjsNlExtSql(col, rest, listMode);
                if (!probe.empty() && probe.find("1=1") == std::string::npos &&
                    probe.find("NOT IN") == std::string::npos && probe.find("!=") == std::string::npos)
                    return XjsNlExtSql(col, L"没有" + rest, listMode);
            }
        }
    }
    static const wchar_t* const LABELS[] = {
        L"文件扩展名", L"扩展名", L"后缀名", L"后缀", L"文件格式", L"格式", L"文件类型", L"类型", NULL };
    std::wstring pre = XjsNlStripLeadPhrase(XjsNlScopeStrip(raw));
    /* `包含扩展名.e的文件` / `有后缀 .pdf 的文件`: 句首"动词+标签"是说话方式, 不是取值。
       只收连写的动词+标签 (不剥裸 `有`/`包含`), 免得动到 `有损音频` 这类真取值 */
    static const wchar_t* const VERB[] = {
        L"包含文件扩展名", L"有文件扩展名", L"包含扩展名", L"有扩展名",
        L"包含后缀名", L"有后缀名", L"包含后缀", L"有后缀",
        L"包含文件格式", L"有文件格式", L"包含格式", L"有格式", NULL
    };
    for (const wchar_t* const* p = VERB; *p; p++) {
        const size_t n = wcslen(*p);
        if (pre.size() > n && _wcsnicmp(pre.c_str(), *p, n) == 0) {
            pre = XjsNlTrim(pre.substr(n));
            break;
        }
    }
    static const wchar_t* const VERB_COP[] = { L"为", L"是", L"：", L":", NULL };
    for (const wchar_t* const* p = VERB_COP; *p; p++) {
        const size_t n = wcslen(*p);
        if (pre.size() > n && _wcsnicmp(pre.c_str(), *p, n) == 0) {
            pre = XjsNlTrim(pre.substr(n));
            break;
        }
    }
    /* `pdf - 副本` 的副本后缀在**整串**上先剥: 逐词解析会把 `-` 当分隔符切开,
       等不到单 token 的 CopySuffix 处理 */
    XjsNlExtStripCopySuffix(pre);
    std::wstring s = XjsNlExtNorm(XjsNlStripLabel(pre, LABELS));
    /* 标签在动词**前面**的说法 (`扩展名包含视频` / `后缀里有pdf`): 公用系词表刻意不含 包含 (动了它会波及
       其余各档), 这里对本档单独试一次"再剥一层 包含" —— **剥完解析得出才算** (`扩展名包含中文` 剥完剩
       `中文`, 本档认不出中文这种非 ASCII 字面量 = 回空, 那句话该由一句话的段限定去读成"扩展名里有汉字") */
    static const wchar_t* const INCL[] = { L"里面有", L"里面包含", L"中包含", L"中含有", L"里有", L"内包含",
                                           L"包含", L"含有", L"带有", L"具有", L"中带", NULL };
    for (const wchar_t* const* p = INCL; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() <= n || _wcsnicmp(s.c_str(), *p, n) != 0) continue;
        const std::wstring rest = XjsNlTrim(s.substr(n));
        /* 剥完剩余的必须是**真格式** 才接 —— `含有todo` 的 `todo` 是裸字面量, 收成
           `Ext = 'todo'` 是静默错档 (用户说的是"文件里/名字里有 todo", 2026-10-25 实锤 P0),
           交回名称/内容档按"包含 todo"读。分组词 (`包含视频`)、已知扩展名 (`包含jpg`)、
           点号复合 (`tar.gz`) 照旧; 含中文的 (`包含中文`) 本来就编不出, 让递归回空 */
        bool restReal = !rest.empty() && (rest.find(L'.') != std::wstring::npos ||
                                          XjsNlExtGroupLookup(rest, NULL) || XjsNlExtKnownExt(rest));
        if (!restReal) {
            /* 递归内部会剥名词尾 (`todo的文件` → `todo`) 与助词 (`的`) —— 清洗后再判,
               否则 `包含todo的文件` 的 rest 含中文放行递归, 递归剥完把裸 `todo` 收成扩展名 */
            std::wstring probe = rest;
            XjsNlExtCutNoun(probe);
            XjsNlExtCutSuffixBest(probe, XJS_EXT_TAIL_PARTICLE, true);
            restReal = !probe.empty() && (probe.find(L'.') != std::wstring::npos ||
                                          XjsNlExtGroupLookup(probe, NULL) || XjsNlExtKnownExt(probe));
            if (!restReal) {
                bool allAsciiWord = !probe.empty();
                for (wchar_t ch : probe)
                    if (!((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9')))
                        { allAsciiWord = false; break; }
                if (!allAsciiWord) restReal = true;      /* 含中文等复杂形状 = 交给递归回空走原路 */
            }
        }
        if (restReal) {
            const std::string alt = XjsNlExtSql(col, rest, listMode);
            if (!alt.empty()) return alt;
        }
        break;
    }
    if (s.empty()) return std::string();
    /* 分辨率写法不是扩展名 (`1920x` / `1920x1080` / `1080p`): 逐词解析会把 `1920x` 当成扩展名值
       (2026-10-22 实测 `1920x1080以上的视频` → Ext='1920x' + "1080 个视频") */
    if (XjsNlExtResShape(s)) return std::string();

    /* 扩展名/分组 + 纯类型词的并集 (`视频或文件夹`): 必须排在纯类型词检查**之前** ——
       整串不是纯类型, 往下走逐词解析会把"或文件夹"当成另一颗条件/读不懂 */
    {
        std::string mixed;
        if (XjsNlExtTypeOr(col, s, &mixed, listMode)) return mixed;
    }

    /* 纯类型词值: `文件` / `文件夹` / `目录` / `文件|文件夹|目录` (也认 所有/全部/任何/任意 前缀)。
       这不是扩展名谓词, 直接出 IsDir; 两类都有 = 不加类型条件。
       带否定/限定前缀时 (`不要文件夹` / `只要文件夹` / `非文件夹`) 也在这里落地:
       不要文件夹 = IsDir=0 · 不要文件 = IsDir=1 · 两类都排除 = 1=0。 */
    {
        std::wstring t = XjsNlStripTailPleasure(s);
        bool neg = false;
        static const wchar_t* const NEGPRE[] = {
            L"不想要", L"不需要", L"不包括", L"不包含", L"不是", L"不要", L"别要", L"不含",
            L"排除", L"剔除", L"去掉", L"去除", L"过滤", L"筛除", L"删除", L"删掉",
            L"除了", L"除去", L"非", L"除", NULL };
        static const wchar_t* const POSPRE[] = {
            L"只要", L"只需", L"仅需", L"仅限", L"只限", L"只留", L"仅留", L"只取", L"仅取",
            L"只", L"仅", L"光", L"单", L"纯", NULL };
        for (;;) {
            const wchar_t* const* hit = NULL;
            bool isNeg = false;
            for (const wchar_t* const* p = NEGPRE; *p; p++) {
                const size_t n = wcslen(*p);
                if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0) { hit = p; isNeg = true; break; }
            }
            if (!hit) for (const wchar_t* const* p = POSPRE; *p; p++) {
                const size_t n = wcslen(*p);
                if (t.size() > n && _wcsnicmp(t.c_str(), *p, n) == 0) { hit = p; isNeg = false; break; }
            }
            if (!hit) break;
            t = XjsNlTrim(t.substr(wcslen(*hit)));
            neg = neg || isNeg;
        }
        int tdir = -1;
        if (!t.empty() && XjsNlTypeExpr(t, &tdir)) {
            const std::string HEAD = XJS_SQL_ALLTABLE " WHERE ";
            if (!neg) {
                if (tdir < 0) return HEAD + "1=1";
                return HEAD + "IsDir = " + std::to_string(tdir);
            }
            if (tdir < 0) return HEAD + "1=0";          /* 两类都排除 = 没有结果 */
            const int keep = (tdir == 1) ? 0 : 1;        /* 排除文件夹 → 只留文件, 反之亦然 */
            return HEAD + "IsDir = " + std::to_string(keep);
        }
    }

    /* 一侧否定、一侧正选的"或"说不成 `IN + NOT IN` 的 AND 组合 (`非图片 或 pdf`):
       不能静默拼成"两个都排除"或"pdf 且非图片", 语义已经被换了 = 读不懂 */
    if (s.find(L'或') != std::wstring::npos || s.find(L"还是") != std::wstring::npos) {
        static const wchar_t* const NEGW[] = {
            L"不要", L"别要", L"不含", L"不包括", L"不包含", L"不想要", L"不需要",
            L"排除", L"剔除", L"去掉", L"去除", L"过滤", L"筛除", L"删掉", L"删除",
            L"非", L"除", NULL };
        for (const wchar_t* const* p = NEGW; *p; p++)
            if (s.find(*p) != std::wstring::npos) return std::string();
    }

    std::vector<XjsNlExtTok> toks = XjsNlExtTokenize(s);
    XjsNlExtMergeLetters(toks);

    XjsNlExtCtx c;
    c.explicitList = listMode;
    for (const auto& tok : toks) {
        if (tok.hardBefore) {
            /* 分句前先结掉上一句"图片 不要"这种悬空否定, 再重置句首状态 */
            if (c.pendingNeg && c.pendingNegAlone && c.neg.size() == c.sentNeg)
                XjsNlExtMoveRange(c.pos, c.sentPos, c.neg);
            c.sentPos = c.pos.size();
            c.sentNeg = c.neg.size();
            c.plainPosStart = c.pos.size();
            c.pendingNeg = false;
            c.pendingNegAlone = false;
            c.pendingNegGroup = false;
        }
        if (!XjsNlExtTerm(c, tok)) return std::string();
    }
    /* 句尾悬空否定: 图片 不要 / 图片 not = 排除图片。
       只处理"孤立否定词"; `css不要` 这种词尾否定已经在 term 内结清, 不能再回头吞显式正选 */
    if (c.pendingNeg && c.pendingNegAlone && c.neg.size() == c.sentNeg)
        XjsNlExtMoveRange(c.pos, c.sentPos, c.neg);

    if (c.pos.empty() && c.neg.empty()) {
        if (c.allMode) return std::string(XJS_SQL_ALLTABLE " WHERE 1=1");
        return std::string();
    }

    /* 正选集减排除集: 图片 不要 jpg = 图片组去掉 jpg, 不是"相交即空" */
    std::vector<std::wstring> posEff;
    for (const auto& e : c.pos) {
        bool blocked = false;
        for (const auto& n : c.neg) if (n == e) { blocked = true; break; }
        if (!blocked) XjsNlExtAdd(posEff, e);
    }
    /* 正选集被排除干净 = 自相矛盾, 仍按读不懂处理 (与旧口径一致) */
    if (!c.pos.empty() && posEff.empty()) return std::string();

    auto inClause = [&](const std::vector<std::wstring>& v, const char* eq, const char* in) -> std::string {
        if (v.empty()) return std::string();
        std::string list;
        for (const auto& e : v) {
            if (!list.empty()) list += ", ";
            list += std::string("'") + XjsNlUtf16ToUtf8(e) + "'";
        }
        if (v.size() == 1) return std::string(col) + " " + eq + " " + list;
        return std::string(col) + " " + in + " (" + list + ")";
    };

    std::string w;
    /* **正选扩展名一律限定"是文件"** (2026-10-21 用户口径): 目录没有扩展名的说法,
       叫 `报告.docx` 的文件夹不该被当成文档 (引擎内置 SQL 指南的示例同样写作
       `Size > '500M' AND IsDir = 0`)。否定式**不加** —— `不要视频` 说的是"扩展名不是它",
       目录本来就没有扩展名, 加上就把所有目录一起排除了 (改的是结果集口径, 不是修 bug)。
       `视频或文件夹` 那类并集在本函数里递归组合, 括号已把这一限定关在扩展名那一侧 */
    if (!posEff.empty()) w = inClause(posEff, "=", "IN") + " AND IsDir = 0";
    if (!c.neg.empty()) {
        if (!w.empty()) w += " AND ";
        w += inClause(c.neg, "!=", "NOT IN");
    }
    if (w.empty()) return std::string();
    return std::string(XJS_SQL_ALLTABLE " WHERE ") + w;
}
std::string XjsNlExtSql(const char* col, const std::wstring& raw, bool listMode) {
    /* 纯函数 (memo 机制见 xjs_nl.h): 拆句器失败路径最热的叶子, 几百个候选切位反复喂同一对 */
    std::string memo;
    if (XjsNlMemoGet(listMode ? "extL" : "ext", col, raw, &memo)) return memo;
    memo = XjsNlExtSqlMake(col, raw, listMode);
    XjsNlMemoPut(listMode ? "extL" : "ext", col, raw, memo);
    return memo;
}
