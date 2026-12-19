#include "xjs_skin.h"
#include "xjs_path.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <iterator>

namespace xjs {
namespace {

/* 把 CSS 颜色值转 QColor：支持 #rgb #rrggbb #rrggbbaa 与 rgba(r,g,b,a)。 */
bool ParseColor(const QString& raw, QColor* out) {
    QString v = raw.trimmed();
    if (v.isEmpty()) return false;

    if (v.startsWith(QLatin1Char('#'))) {
        QColor c(v);
        if (!c.isValid()) return false;
        *out = c;
        return true;
    }
    if (v.startsWith(QStringLiteral("rgb"), Qt::CaseInsensitive)) {
        const int open = v.indexOf(QLatin1Char('('));
        const int close = v.indexOf(QLatin1Char(')'));
        if (open < 0 || close <= open) return false;
        const QStringList parts = v.mid(open + 1, close - open - 1).split(QLatin1Char(','));
        if (parts.size() < 3) return false;
        const int r = parts[0].trimmed().toInt();
        const int g = parts[1].trimmed().toInt();
        const int b = parts[2].trimmed().toInt();
        int a = 255;
        if (parts.size() >= 4) a = qRound(parts[3].trimmed().toDouble() * 255.0);
        *out = QColor(r, g, b, a);
        return out->isValid();
    }
    return false;
}

/* 把一个 :root 块里的 `--name: value;` 逐行塞进槽位表。 */
struct Slot { const char* name; QColor* out; };
bool ParseRoot(const QString& body, const Slot* list, int n, QString* missing) {
    /* 先剥块注释：皮肤每个变量行尾都带一段说明，按"含注释就跳过"会把整块变量全丢掉 */
    QString stripped;
    stripped.reserve(body.size());
    int i = 0;
    while (i < body.size()) {
        if (i + 1 < body.size() && body.at(i) == QLatin1Char('/') && body.at(i + 1) == QLatin1Char('*')) {
            const int end = body.indexOf(QStringLiteral("*/"), i + 2);
            i = (end < 0) ? body.size() : end + 2;
            continue;
        }
        stripped.append(body.at(i));
        ++i;
    }

    static const QRegularExpression re(QStringLiteral("^\\s*--([A-Za-z0-9-]+)\\s*:\\s*([^;]+);"));
    for (const QString& line : stripped.split(QLatin1Char('\n'))) {
        const auto m = re.match(line);
        if (!m.hasMatch()) continue;
        const QString name = m.captured(1).trimmed();
        const QString value = m.captured(2).trimmed();
        for (int k = 0; k < n; ++k) {
            if (name == QLatin1String(list[k].name)) {
                ParseColor(value, list[k].out);
                break;
            }
        }
    }
    for (int k = 0; k < n; ++k) {
        if (!list[k].out->isValid()) {
            if (missing) *missing = QString::fromLatin1(list[k].name);
            return false;
        }
    }
    return true;
}

} // namespace

bool LoadSkin(const QString& path, Skin* out, QString* err) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (err) *err = QStringLiteral("皮肤文件打开失败: %1").arg(path);
        return false;
    }
    const QString all = QString::fromUtf8(f.readAll());

    const int rootAt = all.indexOf(QStringLiteral(":root"));
    if (rootAt < 0) {
        if (err) *err = QStringLiteral("皮肤文件缺少 :root 块: %1").arg(path);
        return false;
    }
    const int open = all.indexOf(QLatin1Char('{'), rootAt);
    if (open < 0) {
        if (err) *err = QStringLiteral(":root 后缺少 {");
        return false;
    }
    int depth = 0, close = -1;
    for (int i = open; i < all.size(); ++i) {
        if (all.at(i) == QLatin1Char('{')) ++depth;
        else if (all.at(i) == QLatin1Char('}')) {
            if (--depth == 0) { close = i; break; }
        }
    }
    if (close < 0) {
        if (err) *err = QStringLiteral(":root 块未闭合");
        return false;
    }
    const QString body = all.mid(open + 1, close - open - 1);

    /* 必需色板：界面每一处都靠它们，缺一个就报错（不静默兜底成灰） */
    Skin s;
    const Slot required[] = {
        { "bg1", &s.bg1 }, { "bg2", &s.bg2 },
        { "panel", &s.panel }, { "panel-2", &s.panel2 },
        { "border", &s.border }, { "border-strong", &s.borderStrong },
        { "text", &s.text }, { "text-dim", &s.textDim }, { "text-faint", &s.textFaint },
        { "accent", &s.accent }, { "accent2", &s.accent2 }, { "accent-soft", &s.accentSoft },
        { "row-hover", &s.rowHover },
    };
    QString missing;
    if (!ParseRoot(body, required, int(std::size(required)), &missing)) {
        if (err) *err = QStringLiteral("皮肤缺少必需变量 --%1: %2").arg(missing, path);
        return false;
    }

    /* 次要色板：缺失时按"同族派生"补齐（派生规则集中在这里，别散到绘制处） */
    QString ignored;
    const Slot optional[] = {
        { "snippet", &s.snippet }, { "hl", &s.hl }, { "hl-bg", &s.hlBg },
        { "time-badge", &s.timeBadge }, { "menu-bg", &s.menuBg },
        { "drive-track", &s.driveTrack }, { "zebra-bg", &s.zebraBg },
        { "ok", &s.ok }, { "ok-soft", &s.okSoft }, { "err", &s.err }, { "err-soft", &s.errSoft },
        { "warn", &s.warn },
    };
    ParseRoot(body, optional, int(std::size(optional)), &ignored);

    if (!s.snippet.isValid()) s.snippet = s.textDim;
    if (!s.hl.isValid()) s.hl = s.accent;
    if (!s.hlBg.isValid()) { QColor c = s.hl; c.setAlphaF(0.12f); s.hlBg = c; }
    if (!s.timeBadge.isValid()) { QColor c = s.hl; c.setAlphaF(0.55f); s.timeBadge = c; }
    if (!s.menuBg.isValid()) { QColor c = s.panel; c.setAlphaF(0.88f); s.menuBg = c; }
    if (!s.driveTrack.isValid()) { QColor c(255, 255, 255); c.setAlphaF(0.06f); s.driveTrack = c; }
    if (!s.zebraBg.isValid()) { QColor c = s.accent; c.setAlphaF(0.04f); s.zebraBg = c; }
    if (!s.ok.isValid()) s.ok = s.accent;
    if (!s.okSoft.isValid()) s.okSoft = s.accentSoft;
    if (!s.err.isValid()) s.err = s.hl;
    if (!s.errSoft.isValid()) { QColor c = s.err; c.setAlphaF(0.13f); s.errSoft = c; }
    if (!s.warn.isValid()) s.warn = s.hl;

    *out = s;
    return true;
}

QString FindSkinFile(const QString& name) {
    const QString fileName = QStringLiteral("skin-%1.css").arg(name);
    const QString appDir = QCoreApplication::applicationDirPath();

    const QString beside = XjsPathJoin(XjsPathJoin(appDir, QStringLiteral("skin")), fileName);
    if (QFile::exists(beside)) return beside;

/* 开发构建：exe 不在部署目录时，向上回退仓库自带种子资源（只读，不依赖仓库外目录） */
    QDir dir(appDir);
    for (int i = 0; i < 6; ++i) {
        const QString cand = dir.absoluteFilePath(QStringLiteral("资源/种子/skin/") + fileName);
        if (QFile::exists(cand)) return cand;
        if (!dir.cdUp()) break;
    }
    return QString();
}

QStringList EnumerateSkinNames() {
    const QString appDir = QCoreApplication::applicationDirPath();
    QDir sd(XjsPathJoin(appDir, QStringLiteral("skin")));
    if (!sd.exists()) {
        QDir up(appDir);
        for (int i = 0; i < 6 && !sd.exists(); ++i) {
            if (up.exists(QStringLiteral("资源/种子/skin")))
                sd = QDir(up.absoluteFilePath(QStringLiteral("资源/种子/skin")));
            if (!up.cdUp()) break;
        }
    }

    QStringList names;
    if (!sd.exists()) return names;
    const QFileInfoList files =
        sd.entryInfoList(QStringList{QStringLiteral("skin-*.css")}, QDir::Files, QDir::Name);
    for (const QFileInfo& fi : files) {
        const QString n = fi.completeBaseName().mid(5);
        if (!n.isEmpty() && !names.contains(n)) names << n;
    }
    return names;
}

} // namespace xjs
