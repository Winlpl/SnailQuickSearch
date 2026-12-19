/*
 * xjs_nl_probe.cpp — 自然语言模块的引擎/系统探针（平台层）。
 *
 * 核心层的拆句器是纯逻辑，不持引擎句柄；这里把三件事实注入：
 *   ① 可选索引字段开没开（Engine::FieldEnabled）；
 *   ② 路径在不在索引库里、是目录还是文件（FileIdByPath + Row().isDir）；
 *   ③ 系统常用文件夹规范名 → 本机路径（与 @路径 的 ∨ 清单同一份系统位置口径）。
 * 纯逻辑层被插件工作线程调用时：路径探针回负数（问不了），字段用 UI 线程最近快照。
 */
#include "xjs_app.h"
#include "xjs_config.h"
#include "xjs_nl_host.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QThread>

#include <mutex>

namespace {

struct FieldCache {
    std::mutex mutex;
    QHash<QString, bool> values;
    /* 可排序字段表快照：非 UI 线程（插件）拆句时用最近一次 UI 线程读到的这份 */
    std::vector<std::wstring> sortFields;
};

FieldCache& Cache() {
    static FieldCache c;
    return c;
}

bool OnUiThread() {
    return QCoreApplication::instance() &&
           QThread::currentThread() == QCoreApplication::instance()->thread();
}

QString FoldPath(const QString& base, const QString& sub) {
    if (base.isEmpty()) return QString();
    return QDir::toNativeSeparators(QDir::cleanPath(QDir(base).filePath(sub)));
}

/* 规范名表（与参照 XjsSysFolderCanonPath 的 canon 同词）；本机没有的目录回空。
   Windows 走系统环境变量；Linux/macOS 取各自的实际系统目录，避免把
   `ProgramFiles` / `SystemRoot` 这套 Windows 口径生搬到别的平台。 */
QString SysFolderPath(const std::wstring& canonW) {
    const QString canon = QString::fromStdWString(canonW);
    const QString home = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
    QString p;
    if (canon == QStringLiteral("桌面")) p = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    else if (canon == QStringLiteral("下载")) p = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    else if (canon == QStringLiteral("文档")) p = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    else if (canon == QStringLiteral("图片")) p = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    else if (canon == QStringLiteral("音乐")) p = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
    else if (canon == QStringLiteral("视频")) p = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    else if (canon == QStringLiteral("用户目录")) p = home;
#if defined(Q_OS_WIN)
    else if (canon == QStringLiteral("程序文件")) p = qEnvironmentVariable("ProgramFiles");
    else if (canon == QStringLiteral("系统目录")) p = qEnvironmentVariable("SystemRoot");
    else if (canon == QStringLiteral("系统文件")) p = FoldPath(qEnvironmentVariable("SystemRoot"), QStringLiteral("System32"));
    else if (canon == QStringLiteral("临时目录")) p = qEnvironmentVariable("TEMP");
    else if (canon.compare(QStringLiteral("onedrive"), Qt::CaseInsensitive) == 0) p = qEnvironmentVariable("OneDrive");
    else if (canon == QStringLiteral("收藏夹")) p = FoldPath(qEnvironmentVariable("USERPROFILE"), QStringLiteral("Favorites"));
    else if (canon == QStringLiteral("启动菜单"))
        p = FoldPath(qEnvironmentVariable("APPDATA"), QStringLiteral("Microsoft/Windows/Start Menu"));
    else if (canon == QStringLiteral("最近文档"))
        p = FoldPath(qEnvironmentVariable("APPDATA"), QStringLiteral("Microsoft/Windows/Recent"));
#elif defined(Q_OS_MACOS)
    else if (canon == QStringLiteral("程序文件")) p = QStringLiteral("/Applications");
    else if (canon == QStringLiteral("系统目录")) p = QStringLiteral("/System");
    else if (canon == QStringLiteral("系统文件")) p = QStringLiteral("/System/Library");
    else if (canon == QStringLiteral("临时目录"))
        p = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    else if (canon == QStringLiteral("启动菜单")) p = QStringLiteral("/Applications");
    else if (canon == QStringLiteral("回收站")) p = FoldPath(home, QStringLiteral(".Trash"));
#else
    else if (canon == QStringLiteral("程序文件")) p = QStringLiteral("/usr/bin");
    else if (canon == QStringLiteral("系统目录")) p = QStringLiteral("/usr");
    else if (canon == QStringLiteral("系统文件")) p = QStringLiteral("/usr/lib");
    else if (canon == QStringLiteral("临时目录"))
        p = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    else if (canon == QStringLiteral("启动菜单")) {
        const QString userApps = FoldPath(home, QStringLiteral(".local/share/applications"));
        p = QFileInfo(userApps).isDir() ? userApps : QStringLiteral("/usr/share/applications");
    }
    else if (canon == QStringLiteral("回收站")) {
        QString data = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
        if (data.isEmpty()) data = FoldPath(home, QStringLiteral(".local/share"));
        p = FoldPath(data, QStringLiteral("Trash/files"));
    }
#endif
    /* Windows 的回收站不是"一个具体目录"（每个盘根各一份）→ 交给路径字面量
       ?:\$RECYCLE.BIN 那条路；Linux/macOS 在上面按各自的 Trash 目录解析。 */
    if (p.isEmpty()) return QString();
    p = QDir::toNativeSeparators(QDir::cleanPath(p));
    if (!QFileInfo(p).isDir()) return QString();
    return p;
}

bool FieldProbe(const wchar_t* field) {
    const QString name = QString::fromStdWString(field);
    if (OnUiThread() && xjs::App::Get().engine.Ready()) {
        const bool on = xjs::App::Get().engine.FieldEnabled(name);
        const bool idle = xjs::App::Get().engine.DatabaseIdle();
        if (on || idle) {
            std::lock_guard<std::mutex> lk(Cache().mutex);
            Cache().values.insert(name, on);
            return on;
        }
        /* 忙时 0 超时读锁回的 false 不可信：不覆盖上一次真快照 */
    }
    std::lock_guard<std::mutex> lk(Cache().mutex);
    return Cache().values.value(name, true);
}

/* 可排序字段表（参照 XjsSortFieldList）：引擎 GetAllSortFieldArray 现查 —— 索引里没开的
   可选列（创建时间/访问时间/文件属性）不在表里，@排序 的值就认不出（红字），不拼死 SQL。
   非 UI 线程问不了引擎，回最近一次快照（空 = 问不了，@排序 按认不出处理）。 */
std::vector<std::wstring> SortFieldsProbe() {
    if (OnUiThread() && xjs::App::Get().engine.Ready()) {
        const QStringList list = xjs::App::Get().engine.SortFieldList();
        std::vector<std::wstring> out;
        out.reserve(size_t(list.size()));
        for (const QString& s : list) out.push_back(s.toStdWString());
        std::lock_guard<std::mutex> lk(Cache().mutex);
        /* 空数组 ≠ “没有可排序列”（核心列的文件名/文件夹/类型恒可排）：引擎同步/保存持写锁
           （读锁 0 超时）、还没建结果对象、加载/遍历中都会回空。空答案不覆盖上一次真表 ——
           否则一次写锁就把所有 @排序 判成“认不出”（红字 + 0 条），下次空闲又自己变回来 = 闪红。
           字段表只在重建索引时变，重建完引擎空闲，下一次真答案会把缓存换新。 */
        if (!out.empty()) Cache().sortFields = out;
        return out.empty() ? Cache().sortFields : out;
    }
    std::lock_guard<std::mutex> lk(Cache().mutex);
    return Cache().sortFields;
}

int PathProbe(const wchar_t* path) {
    if (!OnUiThread() || !xjs::App::Get().engine.Ready()) return -1;   /* 问不了 = 这一族不进 */
    const int id = xjs::App::Get().engine.FileIdByPath(QString::fromStdWString(path));
    if (id <= 0) return 0;
    return xjs::App::Get().engine.Row(id).isDir ? 1 : 2;
}

bool FolderProbe(const std::wstring& canon, std::wstring* path) {
    if (!path) return false;
    const QString p = SysFolderPath(canon);
    if (p.isEmpty()) return false;
    *path = p.toStdWString();
    return true;
}

/* 分类名（Filter.json 的「名称」；解析失败 = 参照同款内置名） */
std::vector<std::wstring> LoadTypeNames() {
    std::vector<std::wstring> out;
    const QString path = xjs::ConfigFilePath(QStringLiteral("Filter.json"));
    if (!path.isEmpty()) {
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
            if (doc.isArray()) {
                for (const QJsonValue& v : doc.array()) {
                    const QString name = v.toObject().value(QStringLiteral("名称")).toString().trimmed();
                    if (!name.isEmpty()) out.push_back(name.toStdWString());
                }
            }
        }
    }
    return out;
}

/* 一句话词典文件是 JSON + 注释（给人手改的）；QJsonDocument 只吃严格 JSON，先剥字符串外的注释。 */
QByteArray StripJsonComments(const QByteArray& in) {
    QByteArray out;
    out.reserve(in.size());
    bool inStr = false;
    for (int i = 0; i < in.size(); ++i) {
        const char c = in.at(i);
        if (inStr) {
            out.append(c);
            if (c == '\\' && i + 1 < in.size()) out.append(in.at(++i));
            else if (c == '"') inStr = false;
            continue;
        }
        if (c == '"') { inStr = true; out.append(c); continue; }
        if (c == '/' && i + 1 < in.size() && in.at(i + 1) == '/') {
            while (i < in.size() && in.at(i) != '\n') ++i;
            if (i < in.size()) out.append('\n');
            continue;
        }
        if (c == '/' && i + 1 < in.size() && in.at(i + 1) == '*') {
            i += 2;
            while (i + 1 < in.size() && !(in.at(i) == '*' && in.at(i + 1) == '/')) ++i;
            ++i;
            continue;
        }
        out.append(c);
    }
    return out;
}

QString JoinRegex(const QStringList& words, bool fullMatch) {
    QString re;
    for (const QString& w : words) {
        if (w.isEmpty()) continue;
        if (!re.isEmpty()) re += QLatin1Char('|');
        re += QStringLiteral("(?:") + w + QLatin1Char(')');
    }
    if (re.isEmpty()) return re;
    return fullMatch ? QStringLiteral("^(?:") + re + QStringLiteral(")$") : re;
}

/* 一句话触发词典（Config/一句话词典/*.json）：格式与参照 XjsAiDictLoad 同一口径。
   只收 @文件名:/@路径: 两种胶囊；文件解析不过整份跳过，单条不合法跳过，不猜。 */
std::vector<XjsNlAiDictItem> LoadAiDict() {
    std::vector<XjsNlAiDictItem> out;
    const QString dirPath = xjs::ConfigFilePath(QStringLiteral("一句话词典"));
    QDir dir(dirPath);
    if (dirPath.isEmpty() || !dir.exists()) return out;
    const QStringList files = dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    for (const QString& file : files) {
        QFile f(dir.filePath(file));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QByteArray raw = f.readAll();
        const QJsonDocument doc = QJsonDocument::fromJson(StripJsonComments(raw));
        if (doc.isNull()) continue;
        QJsonArray arr;
        if (doc.isArray()) arr = doc.array();
        else if (doc.isObject()) arr.append(doc.object());
        else continue;
        for (const QJsonValue& ev : arr) {
            const QJsonObject o = ev.toObject();
            const QJsonArray triggerArr = o.value(QStringLiteral("触发词")).toArray();
            XjsNlAiDictItem it;
            bool allWild = true;
            for (const QJsonValue& tv : triggerArr) {
                const QString t = tv.toString().trimmed();
                if (t.isEmpty()) continue;
                it.triggers.push_back(t.toStdWString());
                for (const QChar ch : t)
                    if (ch != QLatin1Char('*') && ch != QLatin1Char('?')) { allWild = false; break; }
            }
            if (it.triggers.empty() || allWild) continue;
            it.name = o.value(QStringLiteral("名称")).toString().toStdWString();
            if (it.name.empty()) it.name = it.triggers[0];
            for (const QJsonValue& cv : o.value(QStringLiteral("类别词")).toArray()) {
                const QString t = cv.toString().trimmed();
                if (!t.isEmpty()) it.classTails.push_back(t.toStdWString());
            }
            QStringList words;
            for (const QJsonValue& wv : o.value(QStringLiteral("词")).toArray()) {
                const QString w = wv.toString();
                if (!w.isEmpty()) words.push_back(w);
            }
            if (words.isEmpty()) {
                for (const std::wstring& tw : it.triggers) {
                    const QString t = QString::fromStdWString(tw);
                    if (!t.contains(QLatin1Char('*')) && !t.contains(QLatin1Char('?'))) words.push_back(t);
                }
                if (words.isEmpty()) continue;
            }
            const QString capsule = o.value(QStringLiteral("胶囊")).toString(QStringLiteral("@文件名:"));
            if (capsule == QStringLiteral("@文件名:")) {
                it.dim = XQD_NAME;
                it.pin = XMODE_REGEX;
                it.target = XJT_FULLNAME;
            } else if (capsule == QStringLiteral("@路径:")) {
                it.dim = XQD_PATH;
                it.pin = XMODE_REGEX;
                it.target = XJT_UNSET;
            } else {
                continue;
            }
            it.regex = JoinRegex(words, o.value(QStringLiteral("完整匹配")).toBool(false)).toStdWString();
            if (it.regex.empty()) continue;
            out.push_back(std::move(it));
        }
    }
    return out;
}

} // namespace

std::wstring XjsNlSysFolderUiPathW(const std::wstring& canonW) {
    const QString canon = QString::fromStdWString(canonW);
#if defined(Q_OS_WIN)
    if (canon == QStringLiteral("回收站"))
        return QStringLiteral("?:\\$RECYCLE.BIN").toStdWString();
#endif
    return SysFolderPath(canonW).toStdWString();
}

void XjsNlInstallEngineProbes() {
    if (OnUiThread() && xjs::App::Get().engine.Ready()) {
        static const char* const kFields[] = {
            "创建时间", "修改时间", "访问时间", "文件大小", "文件属性", "文件评分", "别名"
        };
        /* 库还在加载/扫描时 0 超时读锁会回 false（与“字段没开”同值）：
           只记 IDLE 下的真答案；忙时留空，后续 FieldProbe 用默认 true 等空闲复核。 */
        if (xjs::App::Get().engine.DatabaseIdle()) {
            std::lock_guard<std::mutex> lk(Cache().mutex);
            for (const char* f : kFields) {
                const QString name = QString::fromUtf8(f);
                Cache().values.insert(name, xjs::App::Get().engine.FieldEnabled(name));
            }
        }
    }
    XjsNlHostSetProbes(&FieldProbe, &PathProbe, &FolderProbe);
    XjsNlHostSetSortFieldsProbe(&SortFieldsProbe);
    XjsNlHostSetTypeNames(LoadTypeNames());
    XjsNlHostSetDict(LoadAiDict());
}
