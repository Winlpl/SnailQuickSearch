#include "xjs_i18n.h"
#include "xjs_path.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QStringList>

#include <memory>
#include <utility>

namespace xjs {
namespace {

QHash<QString, QString> g_map;
QHash<QString, QString> g_en;
QHash<QString, QString> g_zh;
int g_langGeneration = 0;

/* 每窗语言表缓存：shared_ptr 保证 QHash 堆地址在后续插入其它语言时不移动；
   LangScope 只把线程局部指针指向已缓存的只读表，绝不改 g_map（并发读安全）。 */
QHash<QString, std::shared_ptr<QHash<QString, QString>>> g_packCache;
thread_local const QHash<QString, QString>* t_langOverride = nullptr;

bool ParseLanguageFile(const QString& path, QHash<QString, QString>* out, QString* err) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = QStringLiteral("语言包打开失败: %1").arg(path);
        return false;
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (err) *err = QStringLiteral("语言包不是合法 JSON 对象: %1 (%2)").arg(path, pe.errorString());
        return false;
    }
    QHash<QString, QString> 新表;
    const QJsonObject o = doc.object();
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (it.value().isString()) 新表.insert(it.key(), it.value().toString());
    }
    if (新表.isEmpty()) {
        if (err) *err = QStringLiteral("语言包没有任何字符串键: %1").arg(path);
        return false;
    }
    *out = std::move(新表);
    return true;
}

void LoadFallbackLanguage(const QString& dir, const QString& file, QHash<QString, QString>* out) {
    /* 回退表必须跟当前语言包同目录；缺失/坏包时清空，不能拿上一次目录的旧表补洞。 */
    out->clear();
    const QString path = XjsPathJoin(dir, file);
    if (!QFile::exists(path)) return;
    QHash<QString, QString> 新表;
    QString 错误;
    if (ParseLanguageFile(path, &新表, &错误)) *out = std::move(新表);
}

} // namespace

bool LoadLanguage(const QString& path, QString* err) {
    QHash<QString, QString> 新表;
    if (!ParseLanguageFile(path, &新表, err)) return false;
    /* 先完整解析到临时表，成功后再换入：坏包/空包不能把当前语言表清空。 */
    g_map = std::move(新表);
    /* 参照 XjsT 的三表回落：当前语言缺键时依次查 en / zh。
       只从当前语言包同目录取，找不到就保持原回退表，不影响当前语言载入。 */
    const QFileInfo fi(path);
    const QString base = fi.completeBaseName();
    if (base.compare(QLatin1String("en"), Qt::CaseInsensitive) == 0) {
        g_en = g_map;   /* 当前表就是英文表，回退表不能留旧目录内容 */
    } else {
        LoadFallbackLanguage(fi.absolutePath(), QStringLiteral("en.json"), &g_en);
    }
    if (base.compare(QLatin1String("zh"), Qt::CaseInsensitive) == 0) {
        g_zh = g_map;
    } else {
        LoadFallbackLanguage(fi.absolutePath(), QStringLiteral("zh.json"), &g_zh);
    }
    g_packCache.insert(base, std::make_shared<QHash<QString, QString>>(g_map));
    ++g_langGeneration;
    return true;
}

QString FindLanguageFile(const QString& code) {
    const QString fileName = code + QStringLiteral(".json");
    const QString appDir = QCoreApplication::applicationDirPath();

    const QString beside = XjsPathJoin(XjsPathJoin(appDir, QStringLiteral("languages")), fileName);
    if (QFile::exists(beside)) return beside;

/* 开发构建：exe 不在部署目录时，向上回退仓库自带种子资源（只读，不依赖仓库外目录） */
    QDir dir(appDir);
    for (int i = 0; i < 6; ++i) {
        const QString cand = dir.absoluteFilePath(QStringLiteral("资源/种子/languages/") + fileName);
        if (QFile::exists(cand)) return cand;
        if (!dir.cdUp()) break;
    }
    return QString();
}

QString SystemLanguageCode() {
    /* 参照 XjsI18nSystemLang：优先系统 UI 语言（Windows 为界面语言，Linux 取 LANG/LC_*）。
       中文子标签/文字：台、港、澳、Hant = 繁体，其余中文 = 简体；韩/泰/马来各自成档，其余英语。 */
    QStringList tags = QLocale::system().uiLanguages();
    if (tags.isEmpty()) tags << QLocale::system().name();
    for (const QString& raw : tags) {
        QString tag = raw.trimmed();
        if (tag.isEmpty()) continue;
        tag.replace(QLatin1Char('-'), QLatin1Char('_'));
        const QStringList parts = tag.split(QLatin1Char('_'), Qt::SkipEmptyParts);
        if (parts.isEmpty()) continue;
        const QString lang = parts.first().toLower();
        if (lang == QLatin1String("zh")) {
            bool traditional = false;
            for (int i = 1; i < parts.size(); ++i) {
                const QString sub = parts[i].toLower();
                if (sub == QLatin1String("tw") || sub == QLatin1String("hk") ||
                    sub == QLatin1String("mo") || sub == QLatin1String("hant")) {
                    traditional = true;
                    break;
                }
            }
            return traditional ? QStringLiteral("zh-TW") : QStringLiteral("zh");
        }
        if (lang == QLatin1String("ko")) return QStringLiteral("ko");
        if (lang == QLatin1String("th")) return QStringLiteral("th");
        if (lang == QLatin1String("ms")) return QStringLiteral("ms");
    }
    return QStringLiteral("en");
}

QString EffectiveLanguageCode(const QString& code) {
    const QString c = code.trimmed();
    if (c.isEmpty() || c.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0)
        return SystemLanguageCode();
    return c;
}

bool EnsureLanguagePack(const QString& code, QString* err) {
    const QString eff = EffectiveLanguageCode(code);
    if (!g_packCache.contains(eff)) {
        const QString path = FindLanguageFile(eff);
        if (path.isEmpty()) {
            if (err) *err = QStringLiteral("找不到语言包: %1").arg(eff);
            return false;
        }
        auto tab = std::make_shared<QHash<QString, QString>>();
        if (!ParseLanguageFile(path, tab.get(), err)) return false;
        g_packCache.insert(eff, tab);
        if (g_en.isEmpty()) LoadFallbackLanguage(QFileInfo(path).absolutePath(), QStringLiteral("en.json"), &g_en);
        if (g_zh.isEmpty()) LoadFallbackLanguage(QFileInfo(path).absolutePath(), QStringLiteral("zh.json"), &g_zh);
    }
    return true;
}

LangScope::LangScope(const QString& languageCode) : m_prev(t_langOverride) {
    const QString eff = EffectiveLanguageCode(languageCode);
    auto it = g_packCache.constFind(eff);
    if (it == g_packCache.constEnd()) {
        if (EnsureLanguagePack(eff)) it = g_packCache.constFind(eff);
    }
    if (it != g_packCache.constEnd() && it.value()) {
        m_keep = it.value();
        t_langOverride = m_keep.get();
    } else {
        /* 语言包缺失时保留上一层覆盖（而不是退回进程默认表），避免嵌套作用域串语言。 */
        t_langOverride = m_prev;
    }
}

LangScope::~LangScope() {
    t_langOverride = m_prev;
}

QString Tr(const QString& key) {
    /* 参照 XjsT：当前语言 → en → zh → 键名；空译文不阻断后继回退。
       当前语言优先取 LangScope 绑定的本窗语言表，未绑定时用进程默认表。 */
    const QHash<QString, QString>& primary = t_langOverride ? *t_langOverride : g_map;
    const QHash<QString, QString>* 表[] = {&primary, &g_en, &g_zh};
    for (const auto* 当前 : 表) {
        const auto it = 当前->constFind(key);
        if (it != 当前->cend() && !it.value().isEmpty()) return it.value();
    }
    return key;
}

QString TrZh(const QString& zhText) {
    static QHash<QString, QString> rev;
    static int revGeneration = -1;
    if (revGeneration != g_langGeneration) {
        rev.clear();
        /* 反查表必须跟当前语言目录的 zh 回退表同源；没有已载入表时才回落到默认 zh.json。 */
        QHash<QString, QString> zhTab = g_zh;
        if (zhTab.isEmpty()) {
            const QString zhPath = FindLanguageFile(QStringLiteral("zh"));
            if (!zhPath.isEmpty()) {
                QHash<QString, QString> 新表;
                QString 错误;
                if (ParseLanguageFile(zhPath, &新表, &错误)) zhTab = std::move(新表);
            }
        }
        for (auto it = zhTab.cbegin(); it != zhTab.cend(); ++it) {
            if (!it.key().startsWith(QStringLiteral("设置."))) continue;
            if (it.value().isEmpty()) continue;
            if (!rev.contains(it.value())) rev.insert(it.value(), it.key());
        }
        revGeneration = g_langGeneration;
    }
    const auto it = rev.constFind(zhText);
    if (it == rev.cend()) return zhText;
    const QString t = Tr(it.value());
    return (t.isEmpty() || t.startsWith(QStringLiteral("设置."))) ? zhText : t;
}

namespace {

/* 设置页短标签常省掉语言包标题里的空格/标点（`双击 Ctrl` vs 键尾 `双击Ctrl`），
   卡片标题又可能直接等于分类键尾（`搜索匹配`）。这里做一层"键尾同名"反查，
   只服务设置窗，不改变 TrZh 原有的精确语义。 */
QString NormalizeSettingsLabel(const QString& s) {
    QString out;
    out.reserve(s.size());
    for (const QChar c : s) {
        if (c.isSpace() || c.isPunct()) continue;
        out.append(c.toLower());
    }
    return out;
}

struct SettingsTextIndex {
    QHash<QString, QString> exact;   /* zh 值 → 键（设置域优先） */
    QHash<QString, QString> leaf;    /* 键尾规范化 → 键（设置域优先） */
    int generation = -1;
};

const SettingsTextIndex& GetSettingsTextIndex() {
    static SettingsTextIndex idx;
    if (idx.generation == g_langGeneration) return idx;
    idx.exact.clear();
    idx.leaf.clear();
    QHash<QString, QString> zhTab = g_zh;
    if (zhTab.isEmpty()) {
        const QString zhPath = FindLanguageFile(QStringLiteral("zh"));
        if (!zhPath.isEmpty()) {
            QHash<QString, QString> 新表;
            QString 错误;
            if (ParseLanguageFile(zhPath, &新表, &错误)) zhTab = std::move(新表);
        }
    }
    /* 先放通用词（下拉当前值回退），再放设置分类（卡片标题回退），最后放设置域覆盖同名键尾。
       同一中文值可能既是设置键、又是使用说明/引导键（如 `URL 协议`）；
       优先选带 `.说明` 的设置键，行说明才能跟着标题一起换语言。 */
    auto hasDesc = [&zhTab](const QString& key) {
        return zhTab.contains(key + QStringLiteral(".说明"));
    };
    auto preferKey = [&hasDesc](const QString& candidate, const QString& old) {
        if (old.isEmpty()) return true;
        if (hasDesc(candidate) != hasDesc(old)) return hasDesc(candidate);
        const bool candSetting = candidate.startsWith(QStringLiteral("设置."));
        const bool oldSetting = old.startsWith(QStringLiteral("设置."));
        if (candSetting != oldSetting) return candSetting;
        return candidate.size() < old.size();
    };
    auto domainOf = [](const QString& key) {
        if (key.startsWith(QStringLiteral("设置."))) return 2;
        if (key.startsWith(QStringLiteral("设置分类."))) return 1;
        if (key.startsWith(QStringLiteral("通用词."))) return 0;
        return -1;
    };
    for (int pass = 0; pass < 3; ++pass) {
        for (auto it = zhTab.cbegin(); it != zhTab.cend(); ++it) {
            if (domainOf(it.key()) != pass) continue;
            if (it.value().isEmpty()) continue;
            auto e = idx.exact.find(it.value());
            if (e == idx.exact.end()) idx.exact.insert(it.value(), it.key());
            else if (preferKey(it.key(), e.value())) e.value() = it.key();
            if (it.key().endsWith(QStringLiteral(".说明"))) continue;
            const QString leaf = it.key().section(QLatin1Char('.'), -1);
            const QString norm = NormalizeSettingsLabel(leaf);
            if (norm.isEmpty()) continue;
            auto l = idx.leaf.find(norm);
            if (l == idx.leaf.end()) idx.leaf.insert(norm, it.key());
            else if (preferKey(it.key(), l.value())) l.value() = it.key();
        }
    }
    idx.generation = g_langGeneration;
    return idx;
}

QString SettingsKeyOf(const QString& title) {
    const SettingsTextIndex& idx = GetSettingsTextIndex();
    /* 少量"短标签与键尾不同名"的历史文案，集中在这里改名，不散落到各页面。 */
    static const QHash<QString, QString> alias{
        {QStringLiteral("匹配全角"), QStringLiteral("设置.搜索匹配.全角半角")},
        {QStringLiteral("单实例"), QStringLiteral("设置.通用.单实例")},
        {QStringLiteral("启动与集成"), QStringLiteral("设置.通用.启动与集成")},
        {QStringLiteral("数据库"), QStringLiteral("设置.索引.数据库")},
    };
    const auto a = alias.constFind(title);
    if (a != alias.cend()) return a.value();
    const auto e = idx.exact.constFind(title);
    if (e != idx.exact.cend()) return e.value();
    const QString norm = NormalizeSettingsLabel(title);
    if (norm.isEmpty()) return QString();
    const auto l = idx.leaf.constFind(norm);
    return l == idx.leaf.cend() ? QString() : l.value();
}

} // namespace

void TranslateSettingsText(QString* title, QString* desc, bool descAllow) {
    if (!title) return;
    const QString key = SettingsKeyOf(*title);
    if (!key.isEmpty()) {
        const QString translated = Tr(key);
        if (!translated.isEmpty() && translated != key) *title = translated;
        if (descAllow && desc && !desc->isEmpty()) {
            const QString descKey = key + QStringLiteral(".说明");
            const QString descText = Tr(descKey);
            if (!descText.isEmpty() && descText != descKey) *desc = descText;
        }
        return;
    }
    *title = TrZh(*title);
    if (desc) *desc = TrZh(*desc);
}

QString Fmt(const QString& pattern, const QStringList& args) {
    /* 单趟扫模板：只认模板里的 {数字}，替换进去的参数内容不再参与解析。
       否则 Fmt("{0}-{1}", {"{1}", "x"}) 会把文件名里的 {1} 二次替换成 x。 */
    QString out;
    out.reserve(pattern.size());
    for (int i = 0; i < pattern.size();) {
        if (pattern.at(i) == QLatin1Char('{')) {
            int j = i + 1;
            while (j < pattern.size() && pattern.at(j).isDigit()) ++j;
            if (j > i + 1 && j < pattern.size() && pattern.at(j) == QLatin1Char('}')) {
                const QString digits = pattern.mid(i + 1, j - i - 1);
                /* 旧实现只认 {0} 这类规范占位；{01}/{00} 保持字面，避免兼容性漂移。 */
                if (digits.size() > 1 && digits.at(0) == QLatin1Char('0')) {
                    out += pattern.at(i);
                    ++i;
                    continue;
                }
                bool ok = false;
                const int index = digits.toInt(&ok);
                if (ok && index >= 0 && index < args.size()) {
                    out += args.at(index);
                    i = j + 1;
                    continue;
                }
            }
        }
        out += pattern.at(i);
        ++i;
    }
    return out;
}

QString NumText(qlonglong n) {
    return QLocale(QLocale::English, QLocale::UnitedStates).toString(n);
}

QString WanText(qlonglong n) {
    QString s = QLocale(QLocale::English, QLocale::UnitedStates).toString(n);
    if (n >= 10000) {
        const double wan = double(n) / 10000.0;
        const QString num = qFuzzyCompare(wan, double(qlonglong(wan)))
                                ? QString::number(qlonglong(wan))
                                : QString::number(wan, 'f', 1);
        s += Fmt(Tr(QStringLiteral("时间.N万")), {num});
    }
    return s;
}

} // namespace xjs
