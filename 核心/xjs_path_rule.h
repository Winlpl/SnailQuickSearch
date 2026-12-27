#pragma once
/*
 * xjs_path_rule.h — 路径“同一路径”比较口径
 *
 * 【为什么需要】Windows 与 macOS 默认文件系统不区分大小写，Linux 区分。
 *   路径去重/查重若一律用 CaseInsensitive，Linux 上 /tmp/Case 与 /tmp/case
 *   是两个目录却会被合并；若一律用 CaseSensitive，Windows 上同一路径的不同
 *   写法又会被当成两个。
 *
 * 【边界】只用于路径相等/去重判断，不用于文件名显示、后缀判断或排序；
 *   不改变路径字符串本身，不做 canonicalFilePath（调用点可能拿到尚不存在的路径）。
 *   macOS 额外做 NFC 归一化：HFS+ 落盘为 NFD，APFS 查找也按归一化等价，
 *   同一路径可能以两种 Unicode 形式出现；Windows NTFS 不做归一化，不能跟着做。
 */
#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace xjs {

inline Qt::CaseSensitivity XjsPathCaseSensitivity() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    /* macOS 默认 APFS/HFS+ 为大小写不敏感；大小写敏感卷属少数，按默认口径处理。 */
    return Qt::CaseInsensitive;
#else
    return Qt::CaseSensitive;
#endif
}

inline bool XjsPathEquals(const QString& a, const QString& b) {
#if defined(Q_OS_MACOS)
    return a.normalized(QString::NormalizationForm_C)
               .compare(b.normalized(QString::NormalizationForm_C), Qt::CaseInsensitive) == 0;
#else
    return a.compare(b, XjsPathCaseSensitivity()) == 0;
#endif
}

inline bool XjsPathListContains(const QStringList& list, const QString& value) {
    for (const QString& s : list) {
        if (XjsPathEquals(s, value)) return true;
    }
    return false;
}

/* 展开前导 ~ 家目录与 %VAR% 环境变量（仅已知变量名才替换，未知 %...% 原样保留防误伤文件名） */
inline QString XjsExpandPathVarsAndHome(QString p) {
    p = p.trimmed();
    if (p == QLatin1String("~") || p.startsWith(QLatin1String("~/")) || p.startsWith(QLatin1String("~\\"))) {
        const QString home = QDir::homePath();
        if (!home.isEmpty()) p = home + p.mid(1);
    }
    /* 按从左到右扫描：命中的 %VAR% 替换，未命中的原样保留并继续检查后面的变量，
       再对变量值里可能带出的新 %VAR% 做下轮展开（有上限防自引用死循环）。 */
    for (int guard = 0; guard < 32; ++guard) {
        bool expanded = false;
        QString out;
        out.reserve(p.size());
        int pos = 0;
        while (pos < p.size()) {
            const int a = p.indexOf(QLatin1Char('%'), pos);
            if (a < 0) { out += p.mid(pos); break; }
            const int b = p.indexOf(QLatin1Char('%'), a + 1);
            if (b < 0) { out += p.mid(pos); break; }
            const QString var = p.mid(a + 1, b - a - 1);
            const QString val = var.isEmpty()
                ? QString()
                : QString::fromLocal8Bit(qgetenv(var.toUtf8().constData()));
            if (val.isEmpty()) {
                out += p.mid(pos, b - pos + 1);   /* 未知变量原样保留到闭括号 */
                pos = b + 1;
            } else {
                out += p.mid(pos, a - pos);
                out += val;
                pos = b + 1;
                expanded = true;
            }
        }
        p = out;
        if (!expanded) break;
    }
    return p.trimmed();
}

/* 绝对路径归一化（供面包屑显示与裸路径查询编译共用）：
   - 展开 ~ / %VAR%，折叠连续多个分隔符（UNC 开头保留 \\ 前缀）
   - Windows 形路径把 '/' 归一成 '\\'；盘根 C:\ 保留尾 '\'
   - 允许保留通配符 * ?（通配路径搜索），拒绝 | " < > 非路径记号；非绝对路径返回空串 */
inline QString XjsNormalizeAbsPath(const QString& raw) {
    QString p = XjsExpandPathVarsAndHome(raw);
    if (p.isEmpty() || p.contains(QLatin1Char('|')) || p.contains(QLatin1Char('"')) ||
        p.contains(QLatin1Char('<')) || p.contains(QLatin1Char('>')))
        return QString();

#ifdef Q_OS_WIN
    p.replace(QLatin1Char('/'), QLatin1Char('\\'));
    const bool unc = p.startsWith(QStringLiteral("\\\\"));
    QString out;
    out.reserve(p.size());
    for (int i = 0; i < p.size(); ++i) {
        const QChar c = p.at(i);
        if (c == QLatin1Char('\\')) {
            if (!out.isEmpty() && out.back() == QLatin1Char('\\')) continue;   /* 连续 '\' 折叠 */
        }
        out += c;
    }
    if (unc) out.prepend(QLatin1Char('\\'));   /* 折叠后开头只有 1 个 '\'，UNC 补回 2 个 */
    const bool drive = (out.size() >= 3 && out.at(1) == QLatin1Char(':') && out.at(2) == QLatin1Char('\\') &&
                        ((out.at(0) >= QLatin1Char('A') && out.at(0) <= QLatin1Char('Z')) ||
                         (out.at(0) >= QLatin1Char('a') && out.at(0) <= QLatin1Char('z'))));
    if (!drive && !out.startsWith(QStringLiteral("\\\\"))) return QString();
    while (out.size() > 3 && out.endsWith(QLatin1Char('\\'))) out.chop(1);
    if (unc) {
        /* UNC 至少要到共享层 \\srv\share；尾分隔符已在上面收掉 */
        const int s1 = out.indexOf(QLatin1Char('\\'), 2);
        if (s1 <= 2) return QString();
    }
    if (out.endsWith(QLatin1Char('\\')) && out.size() == 3) { /* 盘根 C:\ 保留 */ }
    return out;
#else
    if (p.startsWith(QLatin1Char('/'))) {
        QString out;
        for (int i = 0; i < p.size(); ++i) {
            const QChar c = p.at(i);
            if (c == QLatin1Char('/') && !out.isEmpty() && out.back() == QLatin1Char('/')) continue;
            out += c;
        }
        while (out.size() > 1 && out.endsWith(QLatin1Char('/'))) out.chop(1);
        return out;
    }
    /* 非 / 开头兼容读 Windows 形库路径 */
    p.replace(QLatin1Char('/'), QLatin1Char('\\'));
    QString out;
    for (int i = 0; i < p.size(); ++i) {
        if (p.at(i) == QLatin1Char('\\') && !out.isEmpty() && out.back() == QLatin1Char('\\')) continue;
        out += p.at(i);
    }
    const bool drive = (out.size() >= 3 && out.at(1) == QLatin1Char(':') && out.at(2) == QLatin1Char('\\'));
    if (!drive) return QString();
    while (out.size() > 3 && out.endsWith(QLatin1Char('\\'))) out.chop(1);
    return out;
#endif
}

/* 规范化路径 → 通配执行词：纯目录严格按子树展开 "目录\*"（含空格包引号，与 FolderTagWord 同形）；
   自带 * ? 的通配路径原样作为通配词返回。已存在的单个普通文件按原路径精确通配，
   不能误加 "\*" 把文件当成目录（否则粘贴一条文件绝对路径会零结果）。 */
inline QString XjsPathFolderWord(const QString& normPath) {
    if (normPath.isEmpty()) return QString();
    QString w = normPath;
    const bool hasWild = w.contains(QLatin1Char('*')) || w.contains(QLatin1Char('?'));
    if (!hasWild) {
        bool winForm = false;
        if (w.size() >= 3 && w.at(1) == QLatin1Char(':')) winForm = true;
        else if (w.startsWith(QStringLiteral("\\\\"))) winForm = true;
        bool existingFile = false;
#ifdef Q_OS_WIN
        {
            const QFileInfo fi(w);
            existingFile = fi.exists() && fi.isFile();
        }
#else
        if (!winForm) {
            const QFileInfo fi(w);
            existingFile = fi.exists() && fi.isFile();
        }
#endif
        if (!existingFile) {
            if (winForm) {
                if (w.endsWith(QLatin1Char('\\'))) w += QLatin1Char('*');
                else w += QStringLiteral("\\*");
            } else {
                if (w.endsWith(QLatin1Char('/'))) w += QLatin1Char('*');
                else w += QStringLiteral("/*");
            }
        }
    }
    if (w.contains(QLatin1Char(' '))) w = QLatin1Char('"') + w + QLatin1Char('"');
    return w;
}

}   // namespace xjs
