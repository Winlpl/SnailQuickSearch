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

}   // namespace xjs
