#pragma once
/*
 * xjs_path.h — 平台路径分隔符与文件系统路径拼接入口
 *
 * 【为什么不是“把代码里的每个 / 都换掉”】
 *   Qt 的 QFile / QDir / QFileInfo 在 Windows 也接受 '/'，Qt 内部规范形式就是 '/'；
 *   URL、SQL LIKE、正则、JSON 里的 '/' 更不是路径分隔符。真正需要平台化的是
 *   “文件系统路径拼接”和“交给平台原生 API / 显示给用户”的边界。
 *
 * 【规则】
 *   1. 文件系统路径拼接一律 XjsPathJoin（QDir::filePath），不手写 base + 分隔符 + leaf；
 *   2. 确实需要“目录前缀的尾分隔符”时用 XjsPathSeparator；
 *   3. 交给平台原生 API 或用户查看时用 XjsPathNative；
 *   4. 上述之外的 '/' 保持原样，不参与路径分隔符替换。
 */
#include <QChar>
#include <QDir>
#include <QString>

namespace xjs {

#if defined(Q_OS_WIN)
inline constexpr QChar XjsPathSeparator = QLatin1Char('\\');
#else
inline constexpr QChar XjsPathSeparator = QLatin1Char('/');
#endif

/* QDir::filePath 会处理基目录尾分隔符与子名中的相对段，统一返回 Qt 规范路径。 */
inline QString XjsPathJoin(const QString& base, const QString& leaf) {
    if (base.isEmpty()) return leaf;
    if (leaf.isEmpty()) return base;
    return QDir(base).filePath(leaf);
}

/* 目录前缀：确保尾部带一个平台分隔符；已经是本平台分隔符的不重复加。
   只用于“盘符根 / 目录前缀 / 用户可见路径”这类确实需要尾分隔符的边界。
   POSIX 下 '\' 是合法文件名字符，不能当分隔符（`dir\` 必须补成 `dir\/`）。 */
inline QString XjsPathDirPrefix(const QString& path) {
    if (path.isEmpty()) return path;
    const QChar tail = path.back();
#if defined(Q_OS_WIN)
    if (tail == QLatin1Char('/') || tail == QLatin1Char('\\')) return path;
#else
    if (tail == QLatin1Char('/')) return path;
#endif
    return path + XjsPathSeparator;
}

/* 只用于需要原生分隔符的边界（平台 shell、另存文件名、用户可见路径）。 */
inline QString XjsPathNative(const QString& path) {
    return QDir::toNativeSeparators(path);
}

/* 盘符只认 ASCII 字母：POSIX 下 `文:\a` 这类中文名 + 冒号 + 反斜杠是合法文件名，
   不能因为 `QChar::isLetter()` 把任意 Unicode 字母都当成盘符。 */
inline bool XjsPathAsciiDriveLetter(QChar c) {
    const ushort u = c.unicode();
    return (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z');
}

/* 取路径最后一段（目录胶囊显示末段名）。不能直接用 QFileInfo::fileName：
   POSIX 上它只认 '/'，读 Windows 索引库时 `C:\Users\foo` 会整串当成文件名。
   这里 Windows 形路径先统一成 '/' 再取末段；POSIX 原生路径里的 '\' 保持字面量。 */
inline QString XjsPathBaseName(const QString& path);

/* 规则/模式文本是否是“按路径匹配”的形态。
   POSIX 原生路径只认 `/`；Windows 形 `C:\…` / `\\server\…` 仍按双分隔符识别，
   这样旧索引里的 Windows 规则在 POSIX 上也能正确显示“按完整路径”，
   而 POSIX 普通文件名里的 `\`（如 `a\b*.txt`）不会误判为路径。 */
inline bool XjsPathIsWindowsForm(const QString& path) {
#if defined(Q_OS_WIN)
    Q_UNUSED(path);
    return true;
#else
    if (path.size() >= 2 && path.at(1) == QLatin1Char(':') && XjsPathAsciiDriveLetter(path.at(0)))
        return true;
    return path.size() >= 2 && path.at(0) == QLatin1Char('\\') && path.at(1) == QLatin1Char('\\');
#endif
}

inline bool XjsPathLooksLikePath(const QString& path) {
    if (path.isEmpty()) return false;
#if defined(Q_OS_WIN)
    return path.contains(QLatin1Char('\\')) || path.contains(QLatin1Char('/')) ||
           (path.size() >= 2 && path.at(1) == QLatin1Char(':') &&
            XjsPathAsciiDriveLetter(path.at(0)));
#else
    if (XjsPathIsWindowsForm(path)) {
        return path.contains(QLatin1Char('\\')) || path.contains(QLatin1Char('/')) ||
               (path.size() >= 2 && path.at(1) == QLatin1Char(':') &&
                XjsPathAsciiDriveLetter(path.at(0)));
    }
    return path.contains(QLatin1Char('/'));
#endif
}

inline QString XjsPathBaseName(const QString& path) {
    QString p = path;
    if (XjsPathIsWindowsForm(p)) p.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (p.size() > 1 && p.endsWith(QLatin1Char('/'))) p.chop(1);
    const int slash = p.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 ? p.mid(slash + 1) : p;
}

}   // namespace xjs
