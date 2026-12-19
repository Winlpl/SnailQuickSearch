#include "xjs_url_params.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLatin1Char>
#include <QLatin1String>

namespace xjs::url {

namespace {

/* 参照 XjsTrimWs 的默认字符集：只认 \r \n \t 与半角空格，全角空格不当边距。 */
bool IsTrimChar(QChar c) {
    return c == QLatin1Char(' ') || c == QLatin1Char('\t')
           || c == QLatin1Char('\r') || c == QLatin1Char('\n');
}

/* rec/recursive/递归/递归子目录 的值口径：bool、数字非零、字符串 "false/0/no/off" 视为不递归，
   其余（含缺省/看不懂）按递归 true。 */
bool RecursiveValue(const QJsonValue& v) {
    if (v.isBool()) return v.toBool();
    if (v.isDouble()) return v.toDouble() != 0.0;
    if (v.isString()) {
        const QString s = v.toString().trimmed().toLower();
        return !(s == QLatin1String("0") || s == QLatin1String("false")
                 || s == QLatin1String("no") || s == QLatin1String("off"));
    }
    return true;
}

QString PathValue(const QJsonObject& o) {
    for (const char* key : {"p", "path", "word"}) {
        const QJsonValue v = o.value(QLatin1String(key));
        if (v.isString()) return v.toString();
    }
    const QJsonValue v = o.value(QStringLiteral("路径"));
    return v.isString() ? v.toString() : QString();
}

void AppendEntries(const QJsonArray& arr, QList<ScopeEntry>* out) {
    for (const QJsonValue& e : arr) {
        QString raw;
        bool recursive = true;
        if (e.isString()) {
            raw = e.toString();
        } else if (e.isObject()) {
            const QJsonObject o = e.toObject();
            raw = PathValue(o);
            bool recSeen = false;
            for (const char* key : {"rec", "recursive"}) {
                if (o.contains(QLatin1String(key))) {
                    recursive = RecursiveValue(o.value(QLatin1String(key)));
                    recSeen = true;
                    break;
                }
            }
            if (!recSeen) {
                for (const QString& key : {QStringLiteral("递归"), QStringLiteral("递归子目录")}) {
                    if (o.contains(key)) {
                        recursive = RecursiveValue(o.value(key));
                        break;
                    }
                }
            }
        }
        if (raw.isEmpty()) continue;
        const QString path = AbsoluteFilePath(raw);
        if (!path.isEmpty()) out->append(ScopeEntry{path, recursive});
    }
}

} // namespace

QString AbsoluteFilePath(const QString& value) {
    /* 控制字符先剥（与参照 UrlAbsPath 同序）：值来自外部 URL，可能带 \0 与不可见字符。 */
    QString s;
    s.reserve(value.size());
    for (const QChar c : value) {
        const ushort u = c.unicode();
        if (u >= 32 && u != 127) s += c;
    }

    int begin = 0;
    int end = s.size();
    while (begin < end && IsTrimChar(s.at(begin))) ++begin;
    while (end > begin && IsTrimChar(s.at(end - 1))) --end;
    QString path = s.mid(begin, end - begin);

    if (path.isEmpty() || path.size() > 4000) return QString();
    if (path.contains(QLatin1Char('*')) || path.contains(QLatin1Char('?'))) return QString();

    /* Windows 形路径（盘符 / UNC）在两端都按反斜杠归一：测试与既有 URL 都按这个口径。
       POSIX 绝对路径在 Windows 分支之外单独接受，不能先把 '/' 全换成 '\'。 */
    const bool drive = path.size() >= 3 && path.at(1) == QLatin1Char(':')
                       && ((path.at(0) >= QLatin1Char('A') && path.at(0) <= QLatin1Char('Z'))
                           || (path.at(0) >= QLatin1Char('a') && path.at(0) <= QLatin1Char('z')))
                       && (path.at(2) == QLatin1Char('\\') || path.at(2) == QLatin1Char('/'));
    const bool unc = path.size() >= 2
                     && (path.at(0) == QLatin1Char('\\') || path.at(0) == QLatin1Char('/'))
                     && (path.at(1) == QLatin1Char('\\') || path.at(1) == QLatin1Char('/'));
    if (drive || unc) {
        for (QChar& c : path) {
            if (c == QLatin1Char('/')) c = QLatin1Char('\\');
        }
        return path;
    }

#ifdef Q_OS_WIN
    return QString();
#else
    /* macOS/Linux：只认以 '/' 开头的绝对路径；反斜杠是合法文件名字符，保持原样。 */
    return path.startsWith(QLatin1Char('/')) ? path : QString();
#endif
}

bool IsExecutableFilePath(const QString& path) {
#if !defined(Q_OS_WIN)
    /* macOS/Linux 没有扩展名白名单可依赖：可执行位本身就是“双击可能执行”的事实。
       `.app` 是目录，也要按程序包拒绝；不存在的路径交给后续扩展名表兜底。
       另有三类无执行位也可能被桌面环境当启动器：Linux `.desktop`/`.appimage`、
       macOS `.command` —— 与 Windows `.lnk`/`.url` 同口径拒绝。 */
    const QFileInfo fi(path);
    if (fi.isDir()) return path.endsWith(QStringLiteral(".app"), Qt::CaseInsensitive);
    if (fi.isExecutable()) return true;
    const QString suffix = fi.suffix().toLower();
    if (suffix == QLatin1String("desktop") || suffix == QLatin1String("appimage") ||
        suffix == QLatin1String("command"))
        return true;
#endif
    /* Win32 路径规范化会剥掉尾部点/空格（"evil.bat." 实际执行的是 evil.bat），
       判定前先剥同等修饰；扩展名搜索必须夹在 end 之内，否则尾点会被当成“没有扩展名”。 */
    int end = path.size();
    while (end > 0
           && (path.at(end - 1) == QLatin1Char('.') || path.at(end - 1) == QLatin1Char(' ')))
        --end;
    if (end == 0) return false;
    const int dot = path.lastIndexOf(QLatin1Char('.'), end - 1);
    if (dot < 0 || dot + 1 >= end) return false;
    const QString ext = path.mid(dot + 1, end - dot - 1).toLower();

    /* 名单照参照 UrlExecExtension：微软自带 + 第三方解释器/脚本 + mmc 管理单元。
       新增项前先问“双击会不会执行代码”，不要按“看起来像文档”放宽。 */
    static const char* const kDeny[] = {
        "exe", "com", "bat", "cmd", "msi", "msp", "msm", "ps1", "psm1", "ps1xml", "psc1",
        "scr", "cpl", "hta", "js", "jse", "vbs", "vbe", "ws", "wsh", "wsf", "jar", "lnk",
        "url", "reg", "chm", "msh", "msh1", "msh2", "application", "gadget", "cab", "iso",
        "img", "vhd", "vhdx", "docm", "dotm", "xlsm", "xltm", "xlam", "pptm", "potm", "ppam",
        "xll", "settingcontent-ms", "library-ms", "searchconnector-ms", "computerlauncher",
        "pif", "scf", "shb", "shs",
        "py", "pyw", "ahk", "au3", "pl", "rb", "msc"
    };
    for (const char* deny : kDeny)
        if (ext == QLatin1String(deny)) return true;
    return false;
}

ForceSpec ParseForce(const QString& value) {
    ForceSpec out;
    /* 项名表照参照 UrlForceItem：同名同位，大小写不敏感；sort/order 与 filter/cat 各同位。 */
    static const struct { const char* name; unsigned bit; } kMap[] = {
        {"mode", ForceMode},          {"view", ForceView},          {"preview", ForcePreview},
        {"zoom", ForceZoom},          {"skin", ForceSkin},          {"pos", ForcePos},
        {"size", ForceSize},          {"cfg", ForceCfg},            {"scope", ForceScope},
        {"sort", ForceSort},          {"order", ForceSort},         {"filter", ForceFilter},
        {"cat", ForceFilter},         {"hotkey", ForceHotkey},
        {"pinyinfull", ForcePinyinFull},        {"pinyininitial", ForcePinyinInitial},
        {"pinyinexact", ForcePinyinExact},      {"wildstar", ForceWildStar},
        {"wildq", ForceWildQ},        {"fullwidth", ForceFullWidth},
        {"casesensitive", ForceCaseSensitive},  {"emptyall", ForceEmptyAll},
        {"homophone", ForceHomophone},{"simptrad", ForceSimpTrad},
        {"engabbrev", ForceEngAbbrev}
    };
    QString item;
    auto addItem = [&out, &item]() {
        if (item.isEmpty()) return;
        const QString lo = item.toLower();
        if (lo == QLatin1String("all")) {
            out.all = true;
        } else {
            bool known = false;
            for (const auto& m : kMap) {
                if (lo == QLatin1String(m.name)) { out.mask |= m.bit; known = true; break; }
            }
            if (!known) out.unknown << item;
        }
        item.clear();
    };
    for (const QChar c : value) {
        const ushort u = c.unicode();
        if (u == ',' || u == ';' || u == 0x3001 || u == '|')
            addItem();
        else if (u > 32)
            item += c;
    }
    addItem();
    return out;
}

bool ForceAllows(const ForceSpec& spec, unsigned bit, bool existed) {
    return !existed || spec.all || (spec.mask & bit) != 0;
}

ScopeSpec ParseScope(const QString& value) {
    ScopeSpec out;
    int begin = 0;
    while (begin < value.size() && IsTrimChar(value.at(begin))) ++begin;
    if (begin >= value.size()) return out;

    /* 不是 JSON 就按单条绝对路径容错（`scope=D:\电影` 这种手写最常见）。 */
    const QChar first = value.at(begin);
    if (first != QLatin1Char('[') && first != QLatin1Char('{')) {
        const QString path = AbsoluteFilePath(value);
        if (path.isEmpty()) {
            out.error = QStringLiteral(
                "scope 不是绝对路径（要 Windows 盘符/UNC，或 macOS/Linux 以 / 开头的路径；不含 *?）");
        } else {
            out.entries.append(ScopeEntry{path, true});
        }
        return out;
    }

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(value.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError) {
        /* 坏 JSON 九成栽在裸双引号：命令行剥取 URL 时第一个裸引号就是终止符。 */
        out.error = QStringLiteral(
            "scope 的 JSON 无法解析（JSON 类参数必须整段百分号编码，不能带裸引号）");
        return out;
    }

    if (doc.isArray()) {
        AppendEntries(doc.array(), &out.entries);
    } else if (doc.isObject()) {
        const QJsonObject o = doc.object();
        QJsonArray arr;
        for (const QString& key : {QStringLiteral("搜索范围"), QStringLiteral("范围"),
                                   QStringLiteral("scope")}) {
            const QJsonValue v = o.value(key);
            if (v.isArray()) { arr = v.toArray(); break; }
        }
        if (arr.isEmpty()) {
            out.error = QStringLiteral(
                "scope 顶层不是数组（要 [{\"p\":..},..] 或 [\"路径\",..]）");
            return out;
        }
        AppendEntries(arr, &out.entries);
    } else {
        out.error = QStringLiteral(
            "scope 顶层不是数组（要 [{\"p\":..},..] 或 [\"路径\",..]）");
        return out;
    }

    if (out.entries.isEmpty()) {
        out.error = QStringLiteral(
            "scope 里没有一条绝对路径（要 Windows 盘符/UNC，或 macOS/Linux 以 / 开头的路径；不含 *?）");
    }
    return out;
}

} // namespace xjs::url
