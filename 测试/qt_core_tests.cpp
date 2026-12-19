// Qt6 核心层最小回归：只测不依赖窗口/QApplication 的纯函数。
// 运行：ctest --test-dir build/windows-x64 -C Release --output-on-failure
#include "xjs_ext_groups.h"
#include "xjs_app.h"
#include "xjs_config_store.h"
#include "xjs_dir_tree.h"
#include "xjs_i18n.h"
#include "自然语言/xjs_nl.h"
#include "自然语言/xjs_nl_ai_int.h"
#include "xjs_nl_host.h"
#include "xjs_text_edit.h"
#include "xjs_url_params.h"
#include "xjs_config.h"
#include "xjs_columns.h"
#include "xjs_window_token_registry.h"
#include "xjs_path.h"

#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include <cstdio>

namespace xjs {
/* 测试不链平台 xjs_engine.cpp；DataDir 由测试指向临时目录，显式路径的
   ConfigStore 与默认路径的 ProfileStore 共用同一个空实现。 */
QString g_测试数据目录;
QString DataDir() { return g_测试数据目录; }
}  // namespace xjs

namespace {

int g_失败 = 0;

void 检查(bool 通过, const char* 名称) {
    if (!通过) {
        ++g_失败;
        std::printf("[失败] %s\n", 名称);
    }
}

/* 扩展名条件的值在 Windows / POSIX 上大小写口径不同，断言统一忽略大小写。 */
bool 忽略大小写相等(const std::wstring& 实际, const wchar_t* 期望) {
    return QString::fromStdWString(实际)
        .compare(QString::fromWCharArray(期望), Qt::CaseInsensitive) == 0;
}

QString 读文本文件(const QString& 路径);

void 测试扩展名分组() {
    using xjs::ExtGroupExtensions;
    using xjs::ExtensionGroupPresetWords;
    using xjs::IsExtGroupWord;
    using xjs::IsKnownExtensionToken;
    using xjs::NormalizeExtensionToken;

    检查(NormalizeExtensionToken(QStringLiteral("*.PDF")) == QStringLiteral("pdf"),
         "*.PDF 规范化为 pdf");
    检查(NormalizeExtensionToken(QStringLiteral(" .Tar. ")) == QStringLiteral("tar"),
         " .Tar. 去点/空白并折小写");
    检查(NormalizeExtensionToken(QStringLiteral("\"pdf\"")) == QStringLiteral("pdf"),
         "引号包裹只剥最外层");
    检查(NormalizeExtensionToken(QStringLiteral("tar.gz")).isEmpty(),
         "复合后缀单段规范化拒绝内部点");
    检查(NormalizeExtensionToken(QStringLiteral("a b")).isEmpty(),
         "带空格后缀非法");

    检查(IsKnownExtensionToken(QStringLiteral("MP4")), "MP4 是已知后缀");
    检查(!IsKnownExtensionToken(QStringLiteral("报告")), "报告 不是后缀");

    QStringList 视频后缀;
    检查(ExtGroupExtensions(QStringLiteral("视频"), &视频后缀), "视频 是格式分组词");
    检查(视频后缀.contains(QStringLiteral("mp4")) &&
             视频后缀.contains(QStringLiteral("mkv")),
         "视频 展开 mp4/mkv");
    QStringList 程序组后缀;
    检查(ExtGroupExtensions(QStringLiteral("程序"), &程序组后缀), "程序 是格式分组词");
#if defined(Q_OS_WIN)
    检查(程序组后缀.contains(QStringLiteral("exe")) &&
             程序组后缀.contains(QStringLiteral("lnk")),
         "Windows 程序组含 exe/lnk");
#elif defined(Q_OS_MACOS)
    检查(程序组后缀.contains(QStringLiteral("app")) &&
             程序组后缀.contains(QStringLiteral("command")),
         "macOS 程序组含 app/command");
#else
    检查(程序组后缀.contains(QStringLiteral("elf")) &&
             程序组后缀.contains(QStringLiteral("appimage")) &&
             程序组后缀.contains(QStringLiteral("desktop")),
         "Linux 程序组含 elf/appimage/desktop");
#endif
    QStringList 快捷方式组后缀;
    检查(ExtGroupExtensions(QStringLiteral("快捷方式"), &快捷方式组后缀),
         "快捷方式 是格式分组词");
#if defined(Q_OS_WIN)
    检查(快捷方式组后缀.contains(QStringLiteral("lnk")), "Windows 快捷方式组含 lnk");
#elif defined(Q_OS_MACOS)
    检查(快捷方式组后缀.contains(QStringLiteral("webloc")), "macOS 快捷方式组含 webloc");
#else
    检查(快捷方式组后缀.contains(QStringLiteral("desktop")), "Linux 快捷方式组含 desktop");
#endif

    /* 自然语言侧与扩展名分组同口径：程序/快捷方式都不能再套 Windows 清单。 */
    const QString 程序SQL = QString::fromStdString(XjsNlExtSql("Ext", L"程序"));
    检查(!程序SQL.isEmpty(), "自然语言 程序 能编出 SQL");
#if defined(Q_OS_WIN)
    检查(程序SQL.contains(QStringLiteral("exe")) && 程序SQL.contains(QStringLiteral("lnk")),
         "Windows 自然语言 程序 含 exe/lnk");
#elif defined(Q_OS_MACOS)
    检查(程序SQL.contains(QStringLiteral("app")) && 程序SQL.contains(QStringLiteral("command")),
         "macOS 自然语言 程序 含 app/command");
#else
    检查(程序SQL.contains(QStringLiteral("elf")) && 程序SQL.contains(QStringLiteral("desktop")),
         "Linux 自然语言 程序 含 elf/desktop");
#endif
    QStringList 代码后缀;
    检查(ExtGroupExtensions(QStringLiteral("C++"), &代码后缀), "C++ 映射到代码组");
    检查(代码后缀.contains(QStringLiteral("cpp")), "C++ 组含 cpp");
    检查(ExtGroupExtensions(QStringLiteral("C++代码"), &代码后缀) &&
             代码后缀.contains(QStringLiteral("cpp")),
         "C++代码 归一后仍可查组");
    QStringList CSharp后缀;
    检查(ExtGroupExtensions(QStringLiteral("C#代码"), &CSharp后缀) &&
             CSharp后缀.contains(QStringLiteral("cs")),
         "C#代码 归一后仍可查组");
    检查(XjsNlExtIsGroupPhrase(L"C++代码"), "自然语言 C++代码 仍认作格式分组");
    检查(XjsNlExtIsGroupPhrase(L"C#代码"), "自然语言 C#代码 仍认作格式分组");
    检查(!ExtGroupExtensions(QStringLiteral("mp4"), nullptr), "mp4 不是格式分组词");

    检查(IsExtGroupWord(QStringLiteral("代码")), "代码 是格式分组词");
    检查(!IsExtGroupWord(QStringLiteral("mp4")), "mp4 不是格式分组词");
    const QStringList 预设 = ExtensionGroupPresetWords();
    检查(预设.contains(QStringLiteral("视频")) && 预设.contains(QStringLiteral("图片")),
         "预设组含视频/图片");
}

void 测试自然语言绝对路径标签() {
#ifndef Q_OS_WIN
    /* `@路径:` 标签同样要能接住 Windows 形路径：Linux/mac 读旧库时用户会直接粘贴
       `C:\Users`，不能因为本机分隔符是 '/' 就判非法。 */
    XjsNlTagSpec windows;
    XjsNlTagMake(windows, XQD_PATH, L"C:\\Users\\Public");
    检查(windows.litMode == XMODE_WILDCARD, "POSIX 上 Windows 形路径标签走通配模式");
    检查(windows.litWord == L"C:\\Users\\Public\\*", "Windows 形路径标签补反斜杠通配");

    XjsNlTagSpec native;
    XjsNlTagMake(native, XQD_PATH, L"/tmp/a\\b");
    检查(native.litMode == XMODE_WILDCARD, "POSIX 原生路径标签走通配模式");
    检查(native.litWord == L"/tmp/a\\b/*", "POSIX 文件名里的反斜杠保持字面量");

    XjsNlTagSpec forward;
    XjsNlTagMake(forward, XQD_PATH, L"C:/Users/Public");
    检查(forward.litWord == L"C:\\Users\\Public\\*", "Windows 形正斜杠路径标签归一成反斜杠");

    XjsNlTagSpec unc;
    XjsNlTagMake(unc, XQD_PATH, L"\\\\server\\share");
    检查(unc.litWord == L"\\\\server\\share\\*", "UNC 路径标签补反斜杠通配");

    XjsNlTagSpec negWindows;
    XjsNlTagMake(negWindows, XQD_PATH, L"除了C:\\Users\\Public");
    检查(negWindows.litMode == XMODE_SQL, "POSIX 上 Windows 形否定路径走 SQL 模式");
    检查(negWindows.litWord.find(L"C:\\Users\\Public\\\\%") != std::wstring::npos,
         "Windows 形否定路径的子树 LIKE 用反斜杠边界");

    XjsNlTagSpec negNative;
    XjsNlTagMake(negNative, XQD_PATH, L"除了/tmp/a");
    检查(negNative.litMode == XMODE_SQL, "POSIX 原生否定路径走 SQL 模式");
    检查(negNative.litWord.find(L"ParentPath LIKE '/tmp/a/%'") != std::wstring::npos,
         "POSIX 原生否定路径的子树 LIKE 用正斜杠边界");

    XjsNlTagSpec relative;
    XjsNlTagMake(relative, XQD_PATH, L"a:b");
    检查(relative.litWord.empty(), "POSIX 相对名里的冒号不按盘符路径处理");
#endif
}

void 测试自然语言绝对路径() {
    XjsNlAiCond 条件;
#if defined(Q_OS_WIN)
    const wchar_t* const 路径 = L"D:\\Tools\\季度报告.pdf";
#else
    const wchar_t* const 路径 = L"/home/user/季度报告.pdf";
#endif
    检查(XjsAiTryPath(路径, &条件), "自然语言 绝对路径 可解析");
    检查(条件.dim == XQD_PATH, "自然语言 绝对路径 维度是 PATH");
    检查(条件.value == 路径, "自然语言 绝对路径 值保持原平台分隔符");
#if !defined(Q_OS_WIN)
    /* 读 Windows 索引库时，POSIX 上输入 `C:\...` / UNC 也应被认成绝对路径值；
       不能因为本机原生分隔符是 `/` 就判非法。 */
    XjsNlAiCond windows条件;
    检查(XjsAiTryPath(L"C:\\Users\\季度报告.pdf", &windows条件), "POSIX 上 Windows 形路径可解析");
    检查(windows条件.dim == XQD_PATH && windows条件.value == L"C:\\Users\\季度报告.pdf",
         "POSIX 上 Windows 形路径值原样保留");
    XjsNlAiCond unc条件;
    检查(XjsAiTryPath(L"\\\\server\\share\\报告.pdf", &unc条件), "POSIX 上 UNC 路径可解析");
    检查(unc条件.dim == XQD_PATH, "POSIX 上 UNC 路径维度是 PATH");

    /* POSIX 文件名里的 '\' 是合法字符：路径标签不能把 `/tmp/a\b` 改写为 `/tmp/a/b`。 */
    XjsNlTagSpec 反斜杠目录;
    XjsNlTagMake(反斜杠目录, XQD_PATH, L"/tmp/a\\b");
    检查(反斜杠目录.litWord == L"/tmp/a\\b/*", "POSIX 路径标签保留文件名里的 '\\'");
    检查(反斜杠目录.litWord.find(L"/tmp/a/b") == std::wstring::npos,
         "POSIX 路径标签不把 '\\' 折成 '/'");

    /* 读 Windows 索引库时，正斜杠形态的盘符路径同样要能切开尾部方位壳。 */
    std::vector<XjsNlAiCond> 斜杠尾;
    bool 斜杠尾命中 = XjsAiTryAbsPathTail(L"C:/Users/Public里的pdf", &斜杠尾, XjsAiCtx());
    bool 斜杠尾有路径 = false, 斜杠尾有类型 = false;
    for (const auto& c : 斜杠尾) {
        if (c.dim == XQD_PATH && c.value.find(L"Public") != std::wstring::npos) 斜杠尾有路径 = true;
        if (c.dim == XQD_EXT && 忽略大小写相等(c.value, L"PDF")) 斜杠尾有类型 = true;
    }
    检查(斜杠尾命中 && 斜杠尾有路径 && 斜杠尾有类型,
         "POSIX 上正斜杠盘符路径的尾部方位壳可切分");
#endif
#if defined(Q_OS_WIN)
    /* 反斜杠形态先作对照，确认切点与尾段解析本身在 Windows 上成立。 */
    std::vector<XjsNlAiCond> 反斜杠尾;
    bool 反斜杠尾命中 = XjsAiTryAbsPathTail(L"D:\\Tools里的pdf", &反斜杠尾, XjsAiCtx());
    检查(反斜杠尾命中, "Windows 反斜杠盘符路径的尾部方位壳可切分");
    /* Windows 也接受 `C:/...` 正斜杠路径：尾部 `里的pdf` 必须切成 EXT。 */
    std::vector<XjsNlAiCond> 正斜杠尾;
    bool 正斜杠尾命中 = XjsAiTryAbsPathTail(L"C:/Users/Public里的pdf", &正斜杠尾, XjsAiCtx());
    bool 正斜杠尾有路径 = false, 正斜杠尾有类型 = false;
    for (const auto& c : 正斜杠尾) {
        if (c.dim == XQD_PATH && c.value.find(L"Public") != std::wstring::npos) 正斜杠尾有路径 = true;
        if (c.dim == XQD_EXT && 忽略大小写相等(c.value, L"PDF")) 正斜杠尾有类型 = true;
    }
    检查(正斜杠尾命中 && 正斜杠尾有路径 && 正斜杠尾有类型,
         "Windows 正斜杠盘符路径的尾部方位壳可切分");
#endif
}

void 测试自然语言否定路径() {
#ifndef Q_OS_WIN
    XjsAiCtx cx;
    std::vector<XjsNlAiCond> 单路径;
    bool 单路径命中 = XjsAiTryNegate(L"除了/tmp/a的PDF", &单路径, cx);
    bool 单路径有路径 = false, 单路径有类型 = false;
    for (const auto& c : 单路径) {
        if (c.dim == XQD_PATH && c.value.find(L"/tmp/a") != std::wstring::npos) 单路径有路径 = true;
        if (c.dim == XQD_EXT && c.value == L"PDF") 单路径有类型 = true;
    }
    检查(单路径命中 && 单路径有路径 && 单路径有类型,
         "POSIX 否定路径 /tmp/a 生成 PATH + EXT");

    std::vector<XjsNlAiCond> 并列路径;
    bool 并列命中 = XjsAiTryNegate(L"除了/tmp/a和/tmp/b的PDF", &并列路径, cx);
    bool 并列有甲 = false, 并列有乙 = false, 并列有分隔 = false;
    for (const auto& c : 并列路径) {
        if (c.dim != XQD_PATH) continue;
        if (c.value.find(L"/tmp/a") != std::wstring::npos) 并列有甲 = true;
        if (c.value.find(L"/tmp/b") != std::wstring::npos) 并列有乙 = true;
        if (c.value.find(L'|') != std::wstring::npos) 并列有分隔 = true;
    }
    检查(并列命中 && 并列有甲 && 并列有乙 && 并列有分隔,
         "POSIX 并列否定路径 /tmp/a|/tmp/b 折成并集");

    /* 读 Windows 索引库时，POSIX 上同样可能输入 `除了C:\Users的PDF`。 */
    std::vector<XjsNlAiCond> windows路径;
    bool windows命中 = XjsAiTryNegate(L"除了C:\\Users\\Public的PDF", &windows路径, cx);
    bool windows有路径 = false, windows有类型 = false;
    for (const auto& c : windows路径) {
        if (c.dim == XQD_PATH && c.value.find(L"C:\\Users\\Public") != std::wstring::npos)
            windows有路径 = true;
        if (c.dim == XQD_EXT && c.value == L"PDF") windows有类型 = true;
    }
    检查(windows命中 && windows有路径 && windows有类型,
         "POSIX 否定路径 C:\\Users\\Public 生成 PATH + EXT");

    std::vector<XjsNlAiCond> unc路径;
    bool unc命中 = XjsAiTryNegate(L"除了\\\\server\\share的PDF", &unc路径, cx);
    bool unc有路径 = false;
    for (const auto& c : unc路径) {
        if (c.dim == XQD_PATH && c.value.find(L"\\\\server\\share") != std::wstring::npos)
            unc有路径 = true;
    }
    检查(unc命中 && unc有路径, "POSIX 否定 UNC 路径生成 PATH 条件");
#endif
}

void 测试目录树() {
    using xjs::DirTree;
    using xjs::DirNode;

    检查(DirTree::NaturalCompare(QStringLiteral("第2章"), QStringLiteral("第10章")) < 0,
         "自然序 2 < 10");
    检查(DirTree::NaturalCompare(QStringLiteral("a02"), QStringLiteral("a2")) == 0,
         "前导零不参与比较");
    检查(DirTree::NaturalCompare(QStringLiteral("A"), QStringLiteral("a")) == 0,
         "名称比较大小写不敏感");
    检查(DirTree::Key(QStringLiteral("/tmp/")) == QStringLiteral("/tmp"),
         "Key 去尾部斜杠");
#ifndef Q_OS_WIN
    检查(DirTree::Key(QStringLiteral("/tmp/a\\b")) == QStringLiteral("/tmp/a\\b"),
         "POSIX Key 保留文件名里的反斜杠");
    检查(DirTree::Key(QStringLiteral("C:\\Users\\Me")) == DirTree::Key(QStringLiteral("c:/users/me")),
         "POSIX 上 Windows 形 Key 大小写不敏感");
    检查(DirTree::Key(QStringLiteral("/tmp/A")) != DirTree::Key(QStringLiteral("/tmp/a")),
         "POSIX 原生 Key 保持大小写敏感");
#endif
#ifdef Q_OS_WIN
    检查(DirTree::Key(QStringLiteral("C:\\Users\\")) == DirTree::Key(QStringLiteral("c:/users")),
         "Windows Key 大小写不敏感");
#endif

    /* 节点结构每多 8 字节，58 万节点就是 4.6MB；名称池改造后锁死 56 字节。 */
    static_assert(sizeof(DirNode) == 56, "DirNode 应保持 56 字节");
    DirTree tree;
    const QVector<QString> paths = {
        QStringLiteral("C:\\Users\\me\\Desktop"),
        QStringLiteral("C:\\Users\\me\\Docs"),
        QStringLiteral("C:\\Users\\other"),
        QStringLiteral("C:\\Users\\me\\Desktop")
    };
    const QVector<qlonglong> counts = {1, 2, 3, 4};
    const QVector<qlonglong> sums = {10, 20, 30, 40};
    const QVector<qlonglong> mtimes = {100, 200, 300, 400};
    检查(tree.Build(paths, counts, sums, mtimes), "多路径建树成功");
    检查(tree.Count() == 6, "节点数 = 盘根/Users/me/Desktop/Docs/other");
    检查(tree.Roots().size() == 1 && tree.Name(tree.Roots().first()) == QStringLiteral("C:"),
         "盘根是唯一根");
    const int users = tree.NodeOfPath(QStringLiteral("C:\\Users"));
    const int me = tree.NodeOfPath(QStringLiteral("C:\\Users\\me"));
    const int desktop = tree.NodeOfPath(QStringLiteral("C:\\Users\\me\\Desktop"));
    检查(users >= 0 && me >= 0 && desktop >= 0, "路径查节点成功");
    检查(tree.At(users).count == 10 && tree.At(users).sum == 100,
         "Users 子树计数/大小上卷");
    检查(tree.At(me).count == 7, "me 子树只累计自己的 1+2+4");
    检查(tree.At(desktop).count == 5 && tree.At(desktop).sum == 50,
         "Desktop 合并重复组");
    检查(tree.GroupCount(desktop) == 2 && tree.NodeOfGroup(0) == desktop &&
             tree.NodeOfGroup(3) == desktop,
         "重复组都挂同一节点");
    检查(tree.Ancestors(desktop).size() == 4, "Desktop 祖先链含自身");
    检查(tree.NodeOfGroup(99) == -1, "未知组号回 -1");

    DirTree 相对盘符;
    const QVector<QString> 相对路径 = {QStringLiteral("C:relative")};
    const QVector<qlonglong> 一个 = {1};
    检查(!相对盘符.Build(相对路径, 一个, 一个, 一个),
         "C:relative 不是绝对路径，应跳过");

    DirTree 盘根;
    const QVector<QString> 盘根路径 = {QStringLiteral("D:")};
    检查(盘根.Build(盘根路径, 一个, 一个, 一个) && 盘根.Count() == 1 &&
             盘根.Name(0) == QStringLiteral("D:"),
         "D: 作为盘根可建树");

    检查(DirTree::LeafName(QStringLiteral("C:\\Users\\me")) == QStringLiteral("me"),
         "LeafName 取 Windows 末段");
    检查(DirTree::LeafName(QStringLiteral("C:\\")) == QStringLiteral("C:"),
         "LeafName 盘根");
    检查(DirTree::LeafName(QStringLiteral("\\\\server\\share")) == QStringLiteral("share"),
         "LeafName UNC 共享名");
    检查(DirTree::LeafName(QStringLiteral("/tmp/a")) == QStringLiteral("a"),
         "LeafName 取 POSIX 末段");
    检查(DirTree::LeafName(QStringLiteral("/")) == QStringLiteral("/"),
         "LeafName POSIX 根");
    检查(DirTree::LeafNameUtf8("C:\\Users\\me") == QStringLiteral("me"),
         "LeafNameUtf8 取 Windows 末段");
    检查(DirTree::LeafNameUtf8("C:\\") == QStringLiteral("C:"),
         "LeafNameUtf8 盘根");
    检查(DirTree::LeafNameUtf8("\\\\server\\share") == QStringLiteral("share"),
         "LeafNameUtf8 UNC 共享名");
    检查(DirTree::LeafNameUtf8("/tmp/a") == QStringLiteral("a"),
         "LeafNameUtf8 取 POSIX 末段");
    检查(DirTree::LeafNameUtf8("/") == QStringLiteral("/"),
         "LeafNameUtf8 POSIX 根");
    检查(DirTree::LeafNameUtf8("C:\\Users\\文档\\😀.txt") == QStringLiteral("😀.txt"),
         "LeafNameUtf8 中文与四字节字符");

    /* UTF-8 直接解码进名称池：与 AddGroupById 同口径，父组可后到。 */
    DirTree 按组号Utf8;
    按组号Utf8.BeginGroupBuild(4);
    检查(按组号Utf8.AddGroupByIdUtf8(3, 2, "C:\\Users\\文档\\😀.txt", 4, 40, 400, 0),
         "UTF-8 组加叶子");
    检查(按组号Utf8.AddGroupByIdUtf8(2, 1, "C:\\Users\\文档", 3, 30, 300, 1),
         "UTF-8 组加中文目录");
    检查(按组号Utf8.AddGroupByIdUtf8(1, 0, "C:\\Users", 2, 20, 200, 2),
         "UTF-8 组加父目录");
    检查(按组号Utf8.AddGroupByIdUtf8(0, -1, "C:\\", 1, 10, 100, 3),
         "UTF-8 组加盘根");
    检查(按组号Utf8.EndGroupBuild(), "UTF-8 组建树成功");
    const int utf8根 = 按组号Utf8.NodeOfPath(QStringLiteral("C:\\"));
    const int utf8叶 = 按组号Utf8.NodeOfPath(QStringLiteral("C:\\Users\\文档\\😀.txt"));
    检查(utf8根 >= 0 && utf8叶 >= 0, "UTF-8 组路径查节点成功");
    检查(按组号Utf8.Name(utf8叶) == QStringLiteral("😀.txt"),
         "UTF-8 组叶名解码正确");
    检查(按组号Utf8.At(utf8根).count == 10 && 按组号Utf8.At(utf8根).sum == 100,
         "UTF-8 组计数/大小上卷");

    /* 按父目录行 ID 建树：子组可以先于父组出现，EndGroupBuild 再统一解父链。 */
    DirTree 按组号;
    按组号.BeginGroupBuild(4);
    检查(按组号.AddGroupById(11, 10, QStringLiteral("me"), QString(), 3, 30, 300, 1),
         "按组号加子目录");
    检查(按组号.AddGroupById(10, 0, QStringLiteral("Users"), QString(), 2, 20, 200, 2),
         "按组号加父目录");
    检查(按组号.AddGroupById(0, -1, QStringLiteral("C:"), QStringLiteral("C:\\"),
                              1, 10, 100, 3),
         "按组号加盘根");
    检查(按组号.AddGroupById(12, 11, QStringLiteral("Desktop"), QString(), 4, 40, 400, 0),
         "按组号加叶子目录");
    检查(按组号.EndGroupBuild(), "按组号建树成功");
    检查(按组号.Count() == 4 && 按组号.Roots().size() == 1,
         "按组号节点数与唯一根");
    const int 组根 = 按组号.NodeOfPath(QStringLiteral("C:\\"));
    const int 组me = 按组号.NodeOfPath(QStringLiteral("C:\\Users\\me"));
    检查(组根 >= 0 && 组me >= 0, "按组号路径查节点成功");
    检查(按组号.At(组根).count == 10 && 按组号.At(组根).sum == 100,
         "按组号计数/大小上卷");
    检查(按组号.NodeOfGroup(1) == 组me, "按组号组号映射到节点");

    DirTree 缺父;
    缺父.BeginGroupBuild(2);
    检查(缺父.AddGroupById(21, 20, QStringLiteral("child"), QString(), 1, 1, 1, 0),
         "缺父节点可暂存");
    检查(!缺父.EndGroupBuild(), "父组缺失时拒绝建树");

    DirTree 重复键;
    重复键.BeginGroupBuild(2);
    检查(重复键.AddGroupById(31, -1, QStringLiteral("C:"), QStringLiteral("C:\\"),
                              1, 1, 1, 0), "重复键首组");
    检查(!重复键.AddGroupById(31, -1, QStringLiteral("D:"), QStringLiteral("D:\\"),
                              1, 1, 1, 1), "重复组键被拒绝");

#ifndef Q_OS_WIN
    /* POSIX 的反斜杠是合法文件名字符，不是目录分隔符：`/tmp/a\b` 必须是一个目录段，
       不能拆成 `a` / `b`；Windows 形路径（盘符/UNC）仍按 `\` 拆。 */
    DirTree posix反斜杠;
    const QVector<QString> 反斜杠路径 = {QStringLiteral("/tmp/a\\b/file.txt")};
    检查(posix反斜杠.Build(反斜杠路径, 一个, 一个, 一个), "POSIX 反斜杠文件名可建树");
    检查(posix反斜杠.Count() == 4, "POSIX 反斜杠路径节点数 = 根/tmp/a\\b/file");
    const int 反斜杠目录 = posix反斜杠.NodeOfPath(QStringLiteral("/tmp/a\\b"));
    检查(反斜杠目录 >= 0 && posix反斜杠.Name(反斜杠目录) == QStringLiteral("a\\b"),
         "POSIX 反斜杠目录名保持完整");
    检查(posix反斜杠.NodeOfPath(QStringLiteral("/tmp/a/b")) == -1,
         "POSIX 反斜杠不能当目录分隔符拆段");

    /* 中文名 + 冒号 + 反斜杠在 POSIX 是合法文件名；不能因为 QChar::isLetter()
       把任意 Unicode 字母当盘符，从而把这个目录拆成 Windows 盘根。 */
    检查(DirTree::Key(QStringLiteral("文:\\a")) == QStringLiteral("文:\\a"),
         "POSIX 中文名 + 冒号不按 Windows 盘符归一");
    DirTree 中文冒号;
    const QVector<QString> 中文冒号路径 = {QStringLiteral("/tmp/文:\\a/file.txt")};
    检查(中文冒号.Build(中文冒号路径, 一个, 一个, 一个), "POSIX 中文冒号目录可建树");
    检查(中文冒号.Count() == 4, "中文冒号路径只按 '/' 拆段");
    检查(中文冒号.NodeOfPath(QStringLiteral("/tmp/文:\\a")) >= 0,
         "中文冒号目录名保持完整");
#endif

    /* 建树键与 NodeOfPath 必须同一套字符归一化；ß 的 casefold 与 lower 不同，
       旧实现会出现"树建出来了，按原路径却查不到"。 */
    DirTree unicode路径;
    const QVector<QString> unicode组 = {QStringLiteral("C:/Straße")};
    检查(unicode路径.Build(unicode组, 一个, 一个, 一个), "Unicode 路径可建树");
    检查(unicode路径.NodeOfPath(QStringLiteral("C:/Straße")) >= 0,
         "Unicode 路径按原样可查节点");
#ifdef Q_OS_WIN
    检查(unicode路径.NodeOfPath(QStringLiteral("c:\\straße")) >= 0,
         "Windows Unicode 路径大小写不敏感");
#endif

    DirTree unc根;
    const QVector<QString> unc路径 = {QStringLiteral("\\\\server\\share")};
    检查(unc根.Build(unc路径, 一个, 一个, 一个), "UNC 共享根本身可建树");
    检查(unc根.Count() == 1 && unc根.Name(0) == QStringLiteral("share") &&
             unc根.Path(0) == QStringLiteral("\\\\server\\share"),
         "UNC 根名称取共享名，完整路径保留");

    DirTree unc子目录;
    const QVector<QString> unc子路径 = {QStringLiteral("\\\\server\\share\\dir")};
    检查(unc子目录.Build(unc子路径, 一个, 一个, 一个), "UNC 子目录可建树");
    检查(unc子目录.Count() == 2 && unc子目录.Name(0) == QStringLiteral("share") &&
             unc子目录.Name(1) == QStringLiteral("dir") &&
             unc子目录.At(1).parent == 0,
         "UNC 子目录根名称与父子关系正确");
}

void 写文本文件(const QString& 路径, const QByteArray& 内容) {
    QFile f(路径);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        检查(false, "测试文件可写");
        return;
    }
    f.write(内容);
}

void 测试语言包() {
    QTemporaryDir 目录;
    检查(目录.isValid(), "临时目录可建");
    const QString 路径 = 目录.filePath(QStringLiteral("zh.json"));

    写文本文件(路径, QByteArrayLiteral("{\"测试.键\":\"旧文案\"}"));
    QString 错误;
    检查(xjs::LoadLanguage(路径, &错误), "有效语言包加载成功");
    检查(xjs::Tr(QStringLiteral("测试.键")) == QStringLiteral("旧文案"),
         "有效语言包可翻译");

    写文本文件(路径, QByteArrayLiteral("{\"测试.空\":\"\",\"测试.键\":\"新文案\"}"));
    检查(xjs::LoadLanguage(路径, &错误), "含空译文的语言包可加载");
    检查(xjs::Tr(QStringLiteral("测试.空")) == QStringLiteral("测试.空"),
         "空译文回退键名");
    检查(xjs::Tr(QStringLiteral("测试.键")) == QStringLiteral("新文案"),
         "非空译文正常返回");

    /* 合法 JSON 但一个字符串键都没有：必须拒载，且不能把已加载的旧表清空。 */
    写文本文件(路径, QByteArrayLiteral("{\"只有数字\":1}"));
    检查(!xjs::LoadLanguage(路径, &错误), "无字符串键的语言包拒载");
    检查(xjs::Tr(QStringLiteral("测试.键")) == QStringLiteral("新文案"),
         "拒载后保留旧语言表");

    /* 坏 JSON 同样不能影响旧表。 */
    写文本文件(路径, QByteArrayLiteral("{不是 JSON"));
    检查(!xjs::LoadLanguage(路径, &错误), "坏 JSON 语言包拒载");
    检查(xjs::Tr(QStringLiteral("测试.键")) == QStringLiteral("新文案"),
         "坏 JSON 后保留旧语言表");
}

void 测试语言包回退() {
    QTemporaryDir 目录;
    检查(目录.isValid(), "语言包回退临时目录可建");
    const QString 英文 = 目录.filePath(QStringLiteral("en.json"));
    const QString 中文 = 目录.filePath(QStringLiteral("zh.json"));
    const QString 韩文 = 目录.filePath(QStringLiteral("ko.json"));
    写文本文件(英文, QByteArrayLiteral("{\"测试.键\":\"English\",\"测试.仅英\":\"Only EN\"}"));
    写文本文件(中文, QByteArrayLiteral("{\"测试.键\":\"中文\",\"测试.仅中\":\"只中文\"}"));
    写文本文件(韩文, QByteArrayLiteral("{\"测试.键\":\"한국\"}"));

    QString 错误;
    检查(xjs::LoadLanguage(韩文, &错误), "韩语语言包加载成功");
    检查(xjs::Tr(QStringLiteral("测试.键")) == QStringLiteral("한국"),
         "当前语言译文优先");
    检查(xjs::Tr(QStringLiteral("测试.仅英")) == QStringLiteral("Only EN"),
         "当前语言缺键时回退英文");
    检查(xjs::Tr(QStringLiteral("测试.仅中")) == QStringLiteral("只中文"),
         "英文也缺键时回退简体中文");
    检查(xjs::Tr(QStringLiteral("测试.不存在")) == QStringLiteral("测试.不存在"),
         "三表皆缺时回退键名");

    检查(xjs::LoadLanguage(英文, &错误), "英语语言包加载成功");
    检查(xjs::Tr(QStringLiteral("测试.仅中")) == QStringLiteral("只中文"),
         "英文为当前语言时仍可回退中文");

    /* 换到没有 en/zh 回退包的目录：旧目录的回退表必须清掉。 */
    QTemporaryDir 空目录;
    检查(空目录.isValid(), "空语言目录可建");
    const QString 另一韩文 = 空目录.filePath(QStringLiteral("ko.json"));
    写文本文件(另一韩文, QByteArrayLiteral("{\"测试.键\":\"다른 한국\"}"));
    检查(xjs::LoadLanguage(另一韩文, &错误), "另一目录韩语包加载成功");
    检查(xjs::Tr(QStringLiteral("测试.键")) == QStringLiteral("다른 한국"),
         "新目录当前语言生效");
    检查(xjs::Tr(QStringLiteral("测试.仅英")) == QStringLiteral("测试.仅英"),
         "旧目录英文回退表已清空");
    检查(xjs::Tr(QStringLiteral("测试.仅中")) == QStringLiteral("测试.仅中"),
         "旧目录中文回退表已清空");
}

void 测试中文反查() {
    QTemporaryDir 目录;
    检查(目录.isValid(), "中文反查临时目录可建");
    const QString 英文 = 目录.filePath(QStringLiteral("en.json"));
    const QString 中文 = 目录.filePath(QStringLiteral("zh.json"));
    写文本文件(英文, QByteArrayLiteral("{\"设置.自制\":\"Custom\"}"));
    写文本文件(中文, QByteArrayLiteral("{\"设置.自制\":\"自制中文\"}"));

    QString 错误;
    检查(xjs::LoadLanguage(英文, &错误), "英文包加载成功");
    检查(xjs::TrZh(QStringLiteral("自制中文")) == QStringLiteral("Custom"),
         "中文反查使用当前目录的 zh 回退表");

    /* 换语言代次后反查缓存必须重建。 */
    const QString 韩文 = 目录.filePath(QStringLiteral("ko.json"));
    写文本文件(韩文, QByteArrayLiteral("{\"设置.自制\":\"한국自制\"}"));
    检查(xjs::LoadLanguage(韩文, &错误), "韩文包加载成功");
    检查(xjs::TrZh(QStringLiteral("自制中文")) == QStringLiteral("한국自制"),
         "语言切换后中文反查缓存重建");
}

void 测试格式化() {
    using xjs::Fmt;
    检查(Fmt(QStringLiteral("{0}-{1}"),
             QStringList{QStringLiteral("{1}"), QStringLiteral("x")}) == QStringLiteral("{1}-x"),
         "参数内花括号不参与二次替换");
    检查(Fmt(QStringLiteral("{0}{0}"), QStringList{QStringLiteral("a")}) == QStringLiteral("aa"),
         "同一占位可重复使用");
    检查(Fmt(QStringLiteral("{1}"), QStringList{QStringLiteral("a")}) == QStringLiteral("{1}"),
         "越界占位原样保留");
    检查(Fmt(QStringLiteral("{{0}}"), QStringList{QStringLiteral("a")}) == QStringLiteral("{a}"),
         "双花括号包住的占位仍替换");
    检查(Fmt(QStringLiteral("{01}"), QStringList{QStringLiteral("a"), QStringLiteral("b")}) ==
             QStringLiteral("{01}"),
         "前导零占位保持字面");
}

void 测试配置存储() {
    QTemporaryDir 目录;
    检查(目录.isValid(), "配置测试临时目录可建");
    const QString 路径 = 目录.filePath(QStringLiteral("nested/qt_settings.json"));

    xjs::ConfigStore 存储(路径);
    检查(存储.FilePath() == 路径, "显式路径优先");
    QJsonObject 根;
    根.insert(QStringLiteral("数"), 1);
    根.insert(QStringLiteral("文"), QStringLiteral("旧"));
    QString 错误;
    检查(存储.WriteAll(根, QStringLiteral("测试写入"), &错误), "配置写入成功");
    检查(存储.Value(QStringLiteral("数")).toInt() == 1, "写入后按 key 取值");
    检查(存储.ReadAll().value(QStringLiteral("文")).toString() == QStringLiteral("旧"),
         "整份读取保留字符串");

    检查(存储.Update(QStringLiteral("测试追加"),
                     [](QJsonObject& o) { o.insert(QStringLiteral("新"), true); }, &错误),
         "读改写成功");
    const QJsonObject 追加后 = 存储.ReadAll();
    检查(追加后.value(QStringLiteral("数")).toInt() == 1 &&
             追加后.value(QStringLiteral("新")).toBool(),
         "读改写保留旧键并写入新键");

    写文本文件(路径, QByteArrayLiteral("{坏 JSON"));
    检查(存储.ReadAll().isEmpty(), "坏 JSON 读成空对象");
    检查(!存储.Update(QStringLiteral("坏配置更新"),
                      [](QJsonObject& o) { o.insert(QStringLiteral("新"), true); }, &错误),
         "坏 JSON 拒绝读改写");
    检查(读文本文件(路径) == QStringLiteral("{坏 JSON"), "拒绝更新后坏配置原样保留");

    xjs::ConfigStore 坏目标(目录.path());
    检查(!坏目标.WriteAll(根, QStringLiteral("目录目标"), &错误),
         "目标是目录时写失败");
}

QString 读文本文件(const QString& 路径) {
    QFile f(路径);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.readAll());
}

void 测试列布局() {
    using xjs::ColumnMoveVisible;
    using xjs::ColumnsApplyJson;
    using xjs::ColumnsToJson;
    using xjs::ColumnSet;
    using xjs::ColumnVisibleToFull;
    using xjs::DefaultColumns;

    const ColumnSet& 默认 = DefaultColumns(true);
    检查(默认.n == 10, "列表默认 10 列");
    检查(ColumnVisibleToFull(默认, 0) == 1, "默认首可见列是名称");
    检查(ColumnVisibleToFull(默认, -1) == -1 && ColumnVisibleToFull(默认, 99) == -1,
         "可见列越界回 -1");

    ColumnSet 换位 = 默认;
    const int 原首列 = ColumnVisibleToFull(换位, 0);
    const int 原次列 = ColumnVisibleToFull(换位, 1);
    ColumnMoveVisible(换位, 0, 2);
    检查(ColumnVisibleToFull(换位, 0) == 原首列 && ColumnVisibleToFull(换位, 1) == 原次列 &&
             QString::fromUtf8(换位.arr[原首列].sortField) ==
                 QString::fromUtf8(默认.arr[原次列].sortField) &&
             QString::fromUtf8(换位.arr[原次列].sortField) ==
                 QString::fromUtf8(默认.arr[原首列].sortField),
         "可见列换位只交换可见槽，隐藏槽不动");

    ColumnSet 回读 = DefaultColumns(true);
    ColumnsApplyJson(回读, ColumnsToJson(默认));
    bool 往返一致 = 回读.n == 默认.n;
    for (int i = 0; 往返一致 && i < 默认.n; ++i) {
        往返一致 = 回读.arr[i].width == 默认.arr[i].width &&
                   回读.arr[i].visible == 默认.arr[i].visible &&
                   回读.arr[i].flex == 默认.arr[i].flex &&
                   QString::fromUtf8(回读.arr[i].sortField) ==
                       QString::fromUtf8(默认.arr[i].sortField);
    }
    检查(往返一致, "列布局 JSON 往返保持顺序/宽度/显隐/弹性");

    QJsonObject 越界宽 = ColumnsToJson(默认);
    QJsonObject 宽度 = 越界宽.value(QStringLiteral("宽度")).toObject();
    宽度.insert(QStringLiteral("名称"), 10);
    越界宽.insert(QStringLiteral("宽度"), 宽度);
    ColumnSet 宽度回读 = DefaultColumns(true);
    ColumnsApplyJson(宽度回读, 越界宽);
    检查(宽度回读.arr[1].width == 默认.arr[1].width, "小于 50 的列宽被拒绝");
}

void 测试窗口令牌() {
    using xjs::WindowTokenRegistry;
    int 甲 = 1;
    int 乙 = 2;
    WindowTokenRegistry& 表 = WindowTokenRegistry::Instance();
    检查(表.Add(nullptr) == 0, "空窗口不登记令牌");
    const auto 甲令牌 = 表.Add(&甲);
    const auto 乙令牌 = 表.Add(&乙);
    检查(甲令牌 != 0 && 乙令牌 != 0 && 甲令牌 != 乙令牌, "令牌非零且唯一");
    检查(表.Find(甲令牌) == &甲 && 表.Find(乙令牌) == &乙, "令牌查回原窗口");
    表.Remove(甲令牌);
    检查(表.Find(甲令牌) == nullptr, "注销后令牌失效");
    检查(表.Find(乙令牌) == &乙, "注销一个不影响另一个");
    表.Remove(乙令牌);
}

void 测试路径拼接() {
    /* Qt 内部规范是 '/'；XjsPathJoin 只保证不重复/不丢分隔符，不能把 URL 当路径。 */
    using xjs::XjsPathJoin;
    using xjs::XjsPathSeparator;
    检查(XjsPathSeparator == QDir::separator(), "平台路径分隔符与 Qt 一致");
    const QString 普通 = QDir::fromNativeSeparators(
        XjsPathJoin(QStringLiteral("base"), QStringLiteral("sub/file.txt")));
    检查(普通 == QStringLiteral("base/sub/file.txt"), "路径拼接保留单层分隔符");
    const QString 尾分隔 = QDir::fromNativeSeparators(
        XjsPathJoin(QStringLiteral("base/"), QStringLiteral("sub")));
    检查(尾分隔 == QStringLiteral("base/sub"), "基目录尾分隔符不产生双斜杠");
    const QString 空基 = QDir::fromNativeSeparators(XjsPathJoin(QString(), QStringLiteral("sub")));
    检查(空基 == QStringLiteral("sub"), "空基目录只返回子路径");
#ifdef Q_OS_WIN
    const QString 盘根 = QDir::fromNativeSeparators(
        XjsPathJoin(QStringLiteral("C:"), QStringLiteral("sub")));
    检查(盘根 == QStringLiteral("C:/sub"), "盘符根不带上子名变成盘符相对路径");
#endif

    using xjs::XjsPathDirPrefix;
    检查(XjsPathDirPrefix(QString()) == QString(), "空目录前缀仍为空");
    检查(XjsPathDirPrefix(QStringLiteral("dir")) ==
               QStringLiteral("dir") + XjsPathSeparator,
           "目录前缀补平台分隔符");
    检查(XjsPathDirPrefix(QStringLiteral("dir/")) == QStringLiteral("dir/"),
           "目录前缀已有正斜杠不重复");
#ifdef Q_OS_WIN
    检查(XjsPathDirPrefix(QStringLiteral("dir\\")) == QStringLiteral("dir\\"),
           "Windows 目录前缀已有反斜杠不重复");
#else
    检查(XjsPathDirPrefix(QStringLiteral("dir\\")) == QStringLiteral("dir\\") + XjsPathSeparator,
           "POSIX 反斜杠是文件名字符，目录前缀必须补正斜杠");
#endif
    检查(XjsPathDirPrefix(QStringLiteral("/")) == QStringLiteral("/"),
           "POSIX 根前缀不再追加斜杠");

    using xjs::XjsPathBaseName;
    检查(XjsPathBaseName(QStringLiteral("C:\\Users\\foo")) == QStringLiteral("foo"),
         "Windows 形路径取末段名");
#ifndef Q_OS_WIN
    检查(XjsPathBaseName(QStringLiteral("/tmp/a\\b")) == QStringLiteral("a\\b"),
         "POSIX 反斜杠目录名整段作为末段");
#endif

    using xjs::XjsPathLooksLikePath;
    检查(!XjsPathLooksLikePath(QStringLiteral("plain")), "普通模式不算路径");
#if defined(Q_OS_WIN)
    检查(XjsPathLooksLikePath(QStringLiteral("C:\\Windows")), "Windows 盘符路径算完整路径");
    检查(XjsPathLooksLikePath(QStringLiteral("dir/file")), "Windows 正斜杠路径算完整路径");
#else
    检查(XjsPathLooksLikePath(QStringLiteral("/tmp/*.txt")), "POSIX 正斜杠模式算完整路径");
    检查(XjsPathLooksLikePath(QStringLiteral("C:\\Users\\*.txt")), "POSIX 上 Windows 形规则仍算完整路径");
    检查(!XjsPathLooksLikePath(QStringLiteral("a\\b*.txt")),
         "POSIX 普通文件名里的反斜杠不算路径");
    using xjs::XjsPathIsWindowsForm;
    检查(XjsPathIsWindowsForm(QStringLiteral("C:\\Users")), "POSIX 上 ASCII 盘符是 Windows 形");
    检查(!XjsPathIsWindowsForm(QStringLiteral("文:\\a")),
         "POSIX 中文名 + 冒号 + 反斜杠不是盘符，不能算 Windows 形");
    检查(!XjsPathLooksLikePath(QStringLiteral("文:\\a")),
         "POSIX 中文名里的反斜杠不算路径分隔符");
#endif
}


void 测试文本步进() {
    using xjs::text::Step;
    using xjs::text::TruncateUtf16;
    const QString 笑脸 = QString(QChar(0xD83D)) + QChar(0xDE00);
    检查(Step(笑脸, 0, 1) == 2, "代理对向前整颗跳过");
    检查(Step(笑脸, 2, -1) == 0, "代理对向后整颗跳过");
    检查(Step(QStringLiteral("abc"), -4, 1) == 1, "负下标夹到开头后前进一格");
    检查(Step(QStringLiteral("abc"), 99, 1) == 3, "越界下标夹到末尾");
    检查(Step(QStringLiteral("abc"), 99, -1) == 2, "越界下标向后退一格");
    检查(Step(QString(), 0, 1) == 0 && Step(QString(), 0, -1) == 0, "空文本步进");
    检查(TruncateUtf16(笑脸, 1).isEmpty(), "截断点在高代理后不留下半个代理对");
    检查(TruncateUtf16(笑脸, 2) == 笑脸, "完整代理对可保留");
    检查(TruncateUtf16(QStringLiteral("abc"), 2) == QStringLiteral("ab"), "普通字符按单元截断");
    检查(TruncateUtf16(QStringLiteral("abc"), -1).isEmpty(), "负上限回空串");
}

void 测试URL文件动作路径() {
    using xjs::url::AbsoluteFilePath;
    using xjs::url::IsExecutableFilePath;

    检查(AbsoluteFilePath(QStringLiteral("C:/Windows/notepad.exe")) ==
             QStringLiteral("C:\\Windows\\notepad.exe"),
         "URL 文件动作路径：斜杠归一");
    检查(AbsoluteFilePath(QStringLiteral("  \\\\server\\share\\a.txt \r\n")) ==
             QStringLiteral("\\\\server\\share\\a.txt"),
         "URL 文件动作路径：UNC 去 ASCII 边距");
    const QString 带控制字符 = QStringLiteral(" C:\\a") + QChar(1) + QStringLiteral("b.txt ");
    检查(AbsoluteFilePath(带控制字符) == QStringLiteral("C:\\ab.txt"),
         "URL 文件动作路径：剥控制字符");
    检查(AbsoluteFilePath(QStringLiteral("相对\\路径.txt")).isEmpty(),
         "URL 文件动作路径：拒绝相对路径");
    检查(AbsoluteFilePath(QStringLiteral("C:\\a\\*.txt")).isEmpty(),
         "URL 文件动作路径：拒绝通配符");
    检查(AbsoluteFilePath(QStringLiteral("C:/")) == QStringLiteral("C:\\"),
         "URL 文件动作路径：盘根可收");
    检查(AbsoluteFilePath(QStringLiteral("C:\\") + QString(4000, QLatin1Char('a'))).isEmpty(),
         "URL 文件动作路径：超长拒绝");

    检查(IsExecutableFilePath(QStringLiteral("C:\\x\\evil.EXE")), "URL 文件动作：EXE 拒绝");
    检查(IsExecutableFilePath(QStringLiteral("C:\\x\\evil.bat.")), "URL 文件动作：尾点仍认 BAT");
    检查(IsExecutableFilePath(QStringLiteral("C:\\x\\evil.bat  ")), "URL 文件动作：尾部空格仍认 BAT");
    检查(IsExecutableFilePath(QStringLiteral("C:\\x\\macro.docm")), "URL 文件动作：带宏文档拒绝");
    检查(IsExecutableFilePath(QStringLiteral("C:\\x\\disk.iso")), "URL 文件动作：挂载载体拒绝");
    检查(IsExecutableFilePath(QStringLiteral("C:\\x\\tool.py")), "URL 文件动作：脚本拒绝");
    检查(!IsExecutableFilePath(QStringLiteral("C:\\x\\report.pdf")), "URL 文件动作：普通文档放行");
    检查(!IsExecutableFilePath(QStringLiteral("C:\\x\\noext")), "URL 文件动作：无扩展名放行");
    检查(!IsExecutableFilePath(QStringLiteral("C:\\x\\a.bat.txt")), "URL 文件动作：看最后一段扩展名");
}

void 测试URL强制覆写名单() {
    using namespace xjs::url;

    const ForceSpec 空 = ParseForce(QString());
    检查(空.mask == 0 && !空.all && 空.unknown.isEmpty(), "force：空值 = 空名单");
    检查(ForceAllows(空, ForceView, false), "force：新窗不受闸");
    检查(!ForceAllows(空, ForceView, true), "force：已存在窗默认拒绝");

    const ForceSpec 两项 = ParseForce(QStringLiteral("view,size"));
    检查(两项.mask == (ForceView | ForceSize) && !两项.all, "force：逗号切项");
    检查(ForceAllows(两项, ForceView, true) && ForceAllows(两项, ForceSize, true),
         "force：名单内放行");
    检查(!ForceAllows(两项, ForceMode, true), "force：名单外仍拒绝");

    const ForceSpec 混排 = ParseForce(QStringLiteral("VIEW;Pos、scope|order"));
    检查(混排.mask == (ForceView | ForcePos | ForceScope | ForceSort), "force：分号/顿号/竖线切项");
    检查(ForceAllows(混排, ForcePos, true), "force：项名大小写不敏感");

    const ForceSpec 全体 = ParseForce(QStringLiteral("all"));
    检查(全体.all && ForceAllows(全体, ForceMode, true) && ForceAllows(全体, ForceSkin, true),
         "force：all 全放行");

    const ForceSpec 未知 = ParseForce(QStringLiteral("view, Bogus"));
    检查(未知.mask == ForceView && 未知.unknown == QStringList{QStringLiteral("Bogus")},
         "force：未知项原样回执");

    const ForceSpec 参照词 = ParseForce(QStringLiteral("hotkey,pinyinfull,cat"));
    检查(参照词.unknown.isEmpty() &&
             参照词.mask == (ForceHotkey | ForcePinyinFull | ForceFilter),
         "force：参照项名（暂未实现的位也认）");
    检查(ParseForce(QStringLiteral("order")).mask == ParseForce(QStringLiteral("sort")).mask &&
             ParseForce(QStringLiteral("cat")).mask == ParseForce(QStringLiteral("filter")).mask,
         "force：sort/order 与 filter/cat 同位");
}

void 测试打开评分档位() {
    using xjs::SnapOpenScore;
    检查(xjs::kOpenScoreRateCount == 12, "评分：档位表 12 档");
    检查(SnapOpenScore(-1) == 0, "评分：负数 = 禁用");
    检查(SnapOpenScore(0) == 0, "评分：0 = 禁用");
    检查(SnapOpenScore(3) == 2, "评分：表外值降到不超过它的最大档");
    检查(SnapOpenScore(7) == 6, "评分：7 降到 6");
    检查(SnapOpenScore(30) == 30, "评分：表内值保持");
    检查(SnapOpenScore(51) == 50, "评分：超过最大值收最高档");
}

void 测试URL搜索范围() {
    using xjs::url::ParseScope;

    const auto 单条 = ParseScope(QStringLiteral("C:/Windows"));
    检查(单条.error.isEmpty() && 单条.entries.size() == 1
             && 单条.entries.first().path == QStringLiteral("C:\\Windows")
             && 单条.entries.first().recursive,
         "scope：单条绝对路径 + 斜杠归一 + 默认递归");

    const auto 字符串数组 = ParseScope(
        QStringLiteral("[\"C:/a\",\"\\\\\\\\server\\\\share\\\\b\"]"));
    检查(字符串数组.error.isEmpty() && 字符串数组.entries.size() == 2
             && 字符串数组.entries.at(0).path == QStringLiteral("C:\\a")
             && 字符串数组.entries.at(1).path == QStringLiteral("\\\\server\\share\\b")
             && 字符串数组.entries.at(1).recursive,
         "scope：字符串数组两条 + UNC");

    const auto 对象数组 = ParseScope(QStringLiteral(
        "[{\"p\":\"C:\\\\a\",\"rec\":false},{\"path\":\"C:\\\\b\",\"recursive\":0}]"));
    检查(对象数组.error.isEmpty() && 对象数组.entries.size() == 2
             && !对象数组.entries.at(0).recursive && !对象数组.entries.at(1).recursive,
         "scope：对象数组 p/path + rec/recursive 数字零");

    const auto 中文键 = ParseScope(
        QStringLiteral("[{\"路径\":\"C:\\\\中\",\"递归子目录\":\"false\"}]"));
    检查(中文键.error.isEmpty() && 中文键.entries.size() == 1
             && 中文键.entries.first().path == QStringLiteral("C:\\中")
             && !中文键.entries.first().recursive,
         "scope：中文键 + rec 字符串 false");

    const auto 包裹 = ParseScope(
        QStringLiteral("{\"搜索范围\":[{\"p\":\"C:\\\\a\",\"rec\":true}]}"));
    检查(包裹.error.isEmpty() && 包裹.entries.size() == 1 && 包裹.entries.first().recursive,
         "scope：对象包裹 搜索范围");

    const auto 坏JSON = ParseScope(QStringLiteral("[{\"p\":"));
    检查(坏JSON.entries.isEmpty() && !坏JSON.error.isEmpty(), "scope：坏 JSON 回执");

    const auto 相对 = ParseScope(QStringLiteral("[{\"p\":\"相对\\\\a\"}]"));
    检查(相对.entries.isEmpty() && !相对.error.isEmpty(), "scope：相对路径全拒");

    const auto 通配 = ParseScope(QStringLiteral("[\"C:\\\\a\\\\*.txt\"]"));
    检查(通配.entries.isEmpty() && !通配.error.isEmpty(), "scope：通配符全拒");

    const auto 空 = ParseScope(QString());
    检查(空.entries.isEmpty() && 空.error.isEmpty(), "scope：空值不算错");

    const auto 无数组 = ParseScope(QStringLiteral("{\"搜索范围\":\"C:\\\\a\"}"));
    检查(无数组.entries.isEmpty() && !无数组.error.isEmpty(), "scope：包裹值不是数组");
}

void 测试窗口档案() {
    QTemporaryDir 目录;
    检查(目录.isValid(), "档案测试临时目录可建");
    xjs::g_测试数据目录 = 目录.path();
    const QString 档案路径 = 目录.filePath(QStringLiteral("qt_windows.json"));

    /* 坏档案：只保留 main 档案，但不能把原文件覆盖成新 JSON。 */
    写文本文件(档案路径, QByteArrayLiteral("{坏档案"));
    xjs::ProfileStore 坏档;
    坏档.EnsureLoaded();
    检查(坏档.Items().size() == 1 && 坏档.Items().first().id == QStringLiteral("main"),
         "坏档案只保留 main");
    坏档.Save();
    检查(读文本文件(档案路径) == QStringLiteral("{坏档案"), "坏档案 Save 也不覆盖原文件");

    /* 合法 JSON 但没有 "窗口" 数组：同样是结构损坏，不能规范覆盖。 */
    写文本文件(档案路径, QByteArrayLiteral("{\"别的\":1}"));
    xjs::ProfileStore 结构缺;
    结构缺.EnsureLoaded();
    检查(结构缺.Items().size() == 1 && 结构缺.Items().first().id == QStringLiteral("main"),
         "缺窗口数组只保留 main");
    检查(读文本文件(档案路径) == QStringLiteral("{\"别的\":1}"), "缺窗口数组原文件不被覆盖");

    /* 正常档案：读回标识/名称/矩形/窗口配置，再保存仍是完整 JSON。 */
    QJsonObject 条目;
    条目.insert(QStringLiteral("标识"), QStringLiteral("w1"));
    条目.insert(QStringLiteral("名称"), QStringLiteral("窗口一"));
    条目.insert(QStringLiteral("横坐标"), 10);
    条目.insert(QStringLiteral("纵坐标"), 20);
    条目.insert(QStringLiteral("宽"), 800);
    条目.insert(QStringLiteral("高"), 600);
    QJsonObject cfg;
    cfg.insert(QStringLiteral("预览"), true);
    cfg.insert(QStringLiteral("鼠标打开"), 1);
    条目.insert(QStringLiteral("窗口配置"), cfg);
    QJsonObject 根;
    根.insert(QStringLiteral("窗口"), QJsonArray{条目});
    写文本文件(档案路径, QJsonDocument(根).toJson());

    /* 未载入就 Save：不能把现有 w1 覆盖成只有 main。 */
    xjs::ProfileStore 未载入先存;
    未载入先存.Save();
    const QJsonObject 先存后 = QJsonDocument::fromJson(读文本文件(档案路径).toUtf8()).object();
    检查(先存后.value(QStringLiteral("窗口")).toArray().size() == 2,
         "未载入先存保留 main 与 w1");

    xjs::ProfileStore 正常;
    正常.EnsureLoaded();
    检查(正常.IndexOfId(QStringLiteral("main")) == 0 &&
             正常.IndexOfId(QStringLiteral("w1")) == 1,
         "正常档案补 main 并保留 w1");
    const xjs::WindowProfile& p = 正常.Items().at(1);
    检查(p.name == QStringLiteral("窗口一") && p.rect == QRect(10, 20, 800, 600) &&
             p.cfgValid && p.cfg.preview && p.cfg.mouseOpen == 1,
         "档案字段读回");

    正常.Save();
    const QJsonObject 保存后 = QJsonDocument::fromJson(读文本文件(档案路径).toUtf8()).object();
    检查(保存后.value(QStringLiteral("窗口")).toArray().size() == 2,
         "保存后窗口数组含 main/w1");
    {
        QJsonObject 保存w1;
        for (const QJsonValue& v : 保存后.value(QStringLiteral("窗口")).toArray()) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("标识")).toString() == QStringLiteral("w1")) 保存w1 = o;
        }
        检查(保存w1.value(QStringLiteral("窗口配置")).toObject()
                     .value(QStringLiteral("鼠标打开")).toInt(-1) == 1 &&
                 保存w1.contains(QStringLiteral("标识")) &&
                 保存w1.contains(QStringLiteral("窗口配置")) &&
                 !保存w1.contains(QStringLiteral("id")) &&
                 !保存w1.contains(QStringLiteral("cfg")),
             "窗口配置以中文键落盘");
    }

    /* 中文键落盘后必须能被同一读取端原样读回（不是只写不读的新格式）。 */
    xjs::ProfileStore 中文回读;
    中文回读.EnsureLoaded();
    const int 中文槽 = 中文回读.IndexOfId(QStringLiteral("w1"));
    检查(中文槽 == 1 && 中文回读.Items().at(中文槽).cfg.preview &&
             中文回读.Items().at(中文槽).cfg.mouseOpen == 1,
         "中文键档案可回读");

    /* 重复 id：只保留首条，不能在 Items 里留下两个 w1。 */
    QJsonObject 重复二 = 条目;
    重复二.insert(QStringLiteral("名称"), QStringLiteral("窗口二"));
    QJsonObject 重复根;
    重复根.insert(QStringLiteral("窗口"), QJsonArray{条目, 重复二});
    写文本文件(档案路径, QJsonDocument(重复根).toJson());

    xjs::ProfileStore 重复;
    重复.EnsureLoaded();
    检查(重复.Items().size() == 2 && 重复.IndexOfId(QStringLiteral("w1")) == 1 &&
             重复.Items().at(1).name == QStringLiteral("窗口一"),
         "重复 id 只保留首条");

    /* main 不在首项：应移到首位，而不是再补一个 main。 */
    QJsonObject 主档;
    主档.insert(QStringLiteral("标识"), QStringLiteral("main"));
    主档.insert(QStringLiteral("名称"), QStringLiteral("手改默认"));
    主档.insert(QStringLiteral("横坐标"), 1);
    主档.insert(QStringLiteral("纵坐标"), 2);
    主档.insert(QStringLiteral("宽"), 640);
    主档.insert(QStringLiteral("高"), 480);
    QJsonObject 后置根;
    后置根.insert(QStringLiteral("窗口"), QJsonArray{条目, 主档});
    写文本文件(档案路径, QJsonDocument(后置根).toJson());

    xjs::ProfileStore 后置;
    后置.EnsureLoaded();
    检查(后置.Items().size() == 2 && 后置.Items().at(0).id == QStringLiteral("main") &&
             后置.IndexOfId(QStringLiteral("w1")) == 1,
         "main 后置移到首位");

    /* 两个档案同名：保留两个，但名称要能区分，避免按名字查找只命中第一个。 */
    QJsonObject 同名二 = 条目;
    同名二.insert(QStringLiteral("标识"), QStringLiteral("w2"));
    QJsonObject 同名根;
    同名根.insert(QStringLiteral("窗口"), QJsonArray{条目, 同名二});
    写文本文件(档案路径, QJsonDocument(同名根).toJson());

    xjs::ProfileStore 同名;
    同名.EnsureLoaded();
    检查(同名.Items().size() == 3 && 同名.Items().at(1).name == QStringLiteral("窗口一") &&
             同名.Items().at(2).name == QStringLiteral("窗口一 (2)"),
         "同名档案追加后缀");

    /* 重名追加后缀会截断到 40 单元；截断点落在 emoji 高代理时不能留下半个代理对。 */
    QString emoji;
    emoji += QChar(0xD83D);
    emoji += QChar(0xDE00);
    QString 长名;
    for (int i = 0; i < 17; ++i) 长名 += emoji;
    长名 += QLatin1Char('a');
    长名 += emoji;
    长名 += QStringLiteral("bcd");   /* 34 + 1 + 2 + 3 = 40 个 UTF-16 单元 */
    QJsonObject 长名一 = 条目;
    长名一.insert(QStringLiteral("标识"), QStringLiteral("w5"));
    长名一.insert(QStringLiteral("名称"), 长名);
    QJsonObject 长名二 = 长名一;
    长名二.insert(QStringLiteral("标识"), QStringLiteral("w6"));
    QJsonObject 长名根;
    长名根.insert(QStringLiteral("窗口"), QJsonArray{长名一, 长名二});
    写文本文件(档案路径, QJsonDocument(长名根).toJson());

    xjs::ProfileStore 长名档;
    长名档.EnsureLoaded();
    const QString 去重名 = 长名档.Items().size() > 2 ? 长名档.Items().at(2).name : QString();
    bool 代理成对 = true;
    for (int i = 0; i < 去重名.size(); ++i) {
        if (去重名.at(i).isHighSurrogate()) {
            if (i + 1 >= 去重名.size() || !去重名.at(i + 1).isLowSurrogate()) 代理成对 = false;
            else ++i;
        } else if (去重名.at(i).isLowSurrogate()) {
            代理成对 = false;
        }
    }
    检查(长名档.Items().size() == 3 && 去重名.size() <= 40 && 代理成对,
         "重名截断不拆代理对");

    /* 唯一但超长的档案名也要在载入时夹到 40 单元，且不拆 emoji。 */
    QString 超长emoji名;
    for (int i = 0; i < 21; ++i) 超长emoji名 += emoji;   /* 42 个 UTF-16 单元 */
    QJsonObject 超长档 = 条目;
    超长档.insert(QStringLiteral("标识"), QStringLiteral("w7"));
    超长档.insert(QStringLiteral("名称"), 超长emoji名);
    QJsonObject 超长根;
    超长根.insert(QStringLiteral("窗口"), QJsonArray{超长档});
    写文本文件(档案路径, QJsonDocument(超长根).toJson());

    xjs::ProfileStore 超长;
    超长.EnsureLoaded();
    const QString 夹后名 = 超长.Items().size() > 1 ? 超长.Items().at(1).name : QString();
    bool 夹后成对 = true;
    for (int i = 0; i < 夹后名.size(); ++i) {
        if (夹后名.at(i).isHighSurrogate()) {
            if (i + 1 >= 夹后名.size() || !夹后名.at(i + 1).isLowSurrogate()) 夹后成对 = false;
            else ++i;
        } else if (夹后名.at(i).isLowSurrogate()) {
            夹后成对 = false;
        }
    }
    检查(超长.Items().size() == 2 && 夹后名.size() == 40 && 夹后成对,
         "超长档案名载入时夹到 40 单元");

    /* 快速启动标记只能有一个；多出来的标记不能留到下次打开时再生成第二扇快速窗。 */
    QJsonObject 快启一 = 条目;
    快启一.insert(QStringLiteral("快速启动"), true);
    QJsonObject 快启二 = 条目;
    快启二.insert(QStringLiteral("标识"), QStringLiteral("w3"));
    快启二.insert(QStringLiteral("名称"), QStringLiteral("窗口三"));
    快启二.insert(QStringLiteral("快速启动"), true);
    QJsonObject 快启根;
    快启根.insert(QStringLiteral("窗口"), QJsonArray{快启一, 快启二});
    写文本文件(档案路径, QJsonDocument(快启根).toJson());

    xjs::ProfileStore 快启;
    快启.EnsureLoaded();
    检查(快启.Items().size() == 3 && 快启.Items().at(1).quickLaunch &&
             !快启.Items().at(2).quickLaunch,
         "重复快速启动标记只保留首个");

    /* 越界枚举/尺寸：载入层夹到界面层同一组边界，不把非法值带进布局。 */
    QJsonObject 异常cfg;
    异常cfg.insert(QStringLiteral("预览宽度"), 1);
    异常cfg.insert(QStringLiteral("侧栏宽度"), 1);
    异常cfg.insert(QStringLiteral("视图模式"), 99);
    异常cfg.insert(QStringLiteral("时间显示方式"), -3);
    异常cfg.insert(QStringLiteral("驱动器进度条"), 9);
    异常cfg.insert(QStringLiteral("默认选中"), 9);
    异常cfg.insert(QStringLiteral("失焦行为"), -2);
    异常cfg.insert(QStringLiteral("出现位置"), 99);
    异常cfg.insert(QStringLiteral("新建填充"), 9);
    异常cfg.insert(QStringLiteral("页面缩放"), 99);
    异常cfg.insert(QStringLiteral("筛选框位置"), 9);
    QJsonObject 异常档;
    异常档.insert(QStringLiteral("标识"), QStringLiteral("wbad"));
    异常档.insert(QStringLiteral("名称"), QStringLiteral("越界窗口"));
    异常档.insert(QStringLiteral("窗口配置"), 异常cfg);
    QJsonObject 异常根;
    异常根.insert(QStringLiteral("窗口"), QJsonArray{异常档});
    写文本文件(档案路径, QJsonDocument(异常根).toJson());

    xjs::ProfileStore 越界;
    越界.EnsureLoaded();
    const int 越界槽 = 越界.IndexOfId(QStringLiteral("wbad"));
    检查(越界槽 == 1, "越界档案读入");
    if (越界槽 >= 0 && 越界槽 < 越界.Items().size()) {
        const xjs::AppWindowConfig& 越界cfg = 越界.Items().at(越界槽).cfg;
        检查(越界cfg.previewWidth == 280 && 越界cfg.sidebarWidth == 140 &&
                 越界cfg.viewMode == 4 && 越界cfg.timeStyle == 0 && 越界cfg.driveBar == 2 &&
                 越界cfg.defaultSel == 1 && 越界cfg.focusAction == 0 && 越界cfg.appearPos == 11 &&
                 越界cfg.createFill == 2 && 越界cfg.uiZoom == 20 && 越界cfg.filterMode == 2,
             "越界枚举/尺寸夹取");
    }

    /* 档案名首尾空白：载入时按参照 XjsTrimWs 默认集收敛，手改文件不能把换行带进名称。 */
    QJsonObject 空白名 = 条目;
    空白名.insert(QStringLiteral("标识"), QStringLiteral("w4"));
    空白名.insert(QStringLiteral("名称"), QStringLiteral("\t 窗口四 \r\n"));
    QJsonObject 空白根;
    空白根.insert(QStringLiteral("窗口"), QJsonArray{空白名});
    写文本文件(档案路径, QJsonDocument(空白根).toJson());
    xjs::ProfileStore 空白;
    空白.EnsureLoaded();
    检查(空白.Items().size() == 2 && 空白.Items().at(1).name == QStringLiteral("窗口四"),
         "档案名载入去首尾空白");

    /* 改名规则：主档/空名/保留名/超长/重名拒绝；合法名同样去首尾空白。 */
    xjs::ProfileRenameError why = xjs::ProfileRenameError::None;
    检查(!同名.RenameAt(0, QStringLiteral("新主档"), &why) && why == xjs::ProfileRenameError::ReservedSlot,
         "主档不可改名");
    检查(!同名.RenameAt(1, QStringLiteral(" \t\r\n"), &why) && why == xjs::ProfileRenameError::EmptyName,
         "空白名称拒绝");
    检查(!同名.RenameAt(1, QStringLiteral("默认窗口"), &why) && why == xjs::ProfileRenameError::ReservedName,
         "保留名称拒绝");
    检查(!同名.RenameAt(1, QString(41, QLatin1Char('x')), &why) &&
             why == xjs::ProfileRenameError::TooLong,
         "超长名称拒绝");
    检查(!同名.RenameAt(1, QStringLiteral("窗口一 (2)"), &why) && why == xjs::ProfileRenameError::Duplicate,
         "重名拒绝");
    检查(同名.RenameAt(1, QStringLiteral("\t新名字\r\n"), &why) && why == xjs::ProfileRenameError::None &&
             同名.Items().at(1).name == QStringLiteral("新名字"),
         "合法改名去首尾空白");
}

void 测试包含统计预设() {
    const wchar_t* const 词[] = {
        L"大文件", L"小文件", L"大于100M", L"评分高于3", L"隐藏文件",
        L"隐藏", L"只读", L"大", L"小",
        L"昨天下载的", L"名字含中文", L"数字开头", L"只读文件", L"文件", L"文件夹"
    };
    for (const wchar_t* w : 词) {
        const std::wstring lua = XjsNlContainLua(w);
        const std::wstring stat = XjsNlStatLua(w);
        QByteArray 名称 = QString::fromWCharArray(w).toUtf8();
        检查(!lua.empty(), (QByteArray("包含预设可编译: ") + 名称).constData());
        检查(!stat.empty(), (QByteArray("统计预设可编译: ") + 名称).constData());
    }
    const std::wstring 大 = XjsNlContainLua(L"大文件");
    检查(大.find(L"db.size") != std::wstring::npos && 大.find(L"not db.isdir") != std::wstring::npos,
         "大文件包含段带大小谓词且排除文件夹");
    const std::wstring 隐 = XjsNlStatLua(L"隐藏文件");
    检查(隐.find(L"db.attr") != std::wstring::npos && 隐.find(L"not db.isdir") != std::wstring::npos,
         "隐藏文件统计段带属性位且排除文件夹");
}

}  // namespace

int main() {
    测试包含统计预设();
    测试扩展名分组();
    测试自然语言绝对路径();
    测试自然语言绝对路径标签();
    测试自然语言否定路径();
    测试目录树();
    测试语言包();
    测试语言包回退();
    测试中文反查();
    测试格式化();
    测试配置存储();
    测试列布局();
    测试窗口令牌();
    测试路径拼接();
    测试文本步进();
    测试URL文件动作路径();
    测试URL强制覆写名单();
    测试打开评分档位();
    测试URL搜索范围();
    测试窗口档案();

    if (g_失败 != 0) {
        std::printf("=== Qt 核心测试：%d 项失败 ===\n", g_失败);
        return 1;
    }
    std::printf("=== Qt 核心测试：全部通过 ===\n");
    return 0;
}
