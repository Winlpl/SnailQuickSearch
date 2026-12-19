#include "xjs_category_icons.h"
#include "xjs_path.h"

#include "xjs_config.h"

#include <QBuffer>
#include <QColor>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QFont>
#include <QHash>
#include <QIcon>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeDatabase>
#include <QMimeType>
#include <QPainter>
#include <QPainterPath>
#include <QPixmapCache>
#include <QRegularExpression>
#include <QSaveFile>

namespace xjs {
namespace {

CategoryIconPluginSource* g_iconSource = nullptr;

constexpr int kIconPx = 32;   /* 缓存尺寸：表格 18~20、侧栏 16、菜单 16，统一从 32 缩 */

/* 内置候选（短表）：key 的后缀就是拿来问系统要哪个扩展名的图标。 */
struct BuiltinDef { const char* key; const char* label; };
const BuiltinDef kBuiltinIcons[] = {
    {"内置:全部", "全部文件"},
    {"内置:文件夹", "文件夹"},
    {"内置:PNG", "图片"},
    {"内置:MP4", "视频"},
    {"内置:MP3", "音频"},
    {"内置:TXT", "文本文档"},
    {"内置:DOCX", "办公文档"},
    {"内置:EXE", "程序"},
    {"内置:ZIP", "压缩包"},
    {"内置:LNK", "快捷方式"},
};

QString BuiltinSuffix(const QString& key) {
    if (!key.startsWith(QStringLiteral("内置:"))) return {};
    return key.mid(QStringLiteral("内置:").size());
}

/* Linux/macOS 的 QFileIconProvider 对不存在的探针文件常回空图标（Windows 会按扩展名
   解析），主题也可能没有对应 MIME 图标。没有系统图标时画一枚同色系徽标，保证侧栏、
   表格、设置页的分类图标不会整行空白；只在系统图标失败时使用。 */
QIcon FallbackBuiltinIcon(const QString& suffix) {
    QPixmap pm(32, 32);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);

    QColor bg(QStringLiteral("#5f6672"));
    QString glyph = QStringLiteral("•");
    if (suffix == QStringLiteral("ZIP")) { bg = QColor(QStringLiteral("#e8a33d")); glyph = QStringLiteral("Z"); }
    else if (suffix == QStringLiteral("DOCX")) { bg = QColor(QStringLiteral("#4a7fd4")); glyph = QStringLiteral("W"); }
    else if (suffix == QStringLiteral("TXT")) { bg = QColor(QStringLiteral("#6b7785")); glyph = QStringLiteral("T"); }
    else if (suffix == QStringLiteral("PNG")) { bg = QColor(QStringLiteral("#26a69a")); glyph = QStringLiteral("P"); }
    else if (suffix == QStringLiteral("MP4")) { bg = QColor(QStringLiteral("#8e6bd8")); glyph = QStringLiteral("▶"); }
    else if (suffix == QStringLiteral("MP3")) { bg = QColor(QStringLiteral("#d85f9a")); glyph = QStringLiteral("♪"); }
    else if (suffix == QStringLiteral("EXE")) { bg = QColor(QStringLiteral("#4f8ef7")); glyph = QStringLiteral("E"); }
    else if (suffix == QStringLiteral("LNK")) { bg = QColor(QStringLiteral("#42a5f5")); glyph = QStringLiteral("↗"); }
    else if (suffix.isEmpty() || suffix == QStringLiteral("全部")) { glyph = QStringLiteral("＊"); }

    if (suffix == QStringLiteral("文件夹")) {
        bg = QColor(QStringLiteral("#e8a33d"));
        QPainterPath path;
        path.moveTo(5, 10);
        path.lineTo(13, 10);
        path.lineTo(15, 7);
        path.lineTo(27, 7);
        path.quadTo(29, 7, 29, 9);
        path.lineTo(29, 25);
        path.quadTo(29, 27, 27, 27);
        path.lineTo(5, 27);
        path.quadTo(3, 27, 3, 25);
        path.lineTo(3, 12);
        path.quadTo(3, 10, 5, 10);
        p.setPen(Qt::NoPen);
        p.setBrush(bg);
        p.drawPath(path);
    } else {
        p.setPen(Qt::NoPen);
        p.setBrush(bg);
        p.drawRoundedRect(QRectF(2, 2, 28, 28), 7, 7);
        QFont f = p.font();
        f.setPixelSize(glyph == QStringLiteral("▶") || glyph == QStringLiteral("♪") ? 17 : 15);
        f.setBold(true);
        p.setFont(f);
        p.setPen(Qt::white);
        p.drawText(QRectF(2, 2, 28, 28), Qt::AlignCenter, glyph);
    }
    p.end();
    return QIcon(pm);
}

QIcon BuiltinIcon(const QString& suffix) {
    QFileIconProvider provider;
    if (suffix == QStringLiteral("文件夹")) {
        const QIcon folder = provider.icon(QFileIconProvider::Folder);
        return folder.isNull() ? FallbackBuiltinIcon(suffix) : folder;
    }
    if (suffix.isEmpty() || suffix == QStringLiteral("全部")) {
        const QIcon file = provider.icon(QFileIconProvider::File);
        return file.isNull() ? FallbackBuiltinIcon(suffix) : file;
    }

    const QString probe = QStringLiteral("xjs-cat.") + suffix;
    const QFileInfo fi(probe);
    QMimeDatabase db;
    const QMimeType mt = db.mimeTypeForFile(fi, QMimeDatabase::MatchExtension);
    QIcon icon = QIcon::fromTheme(mt.iconName());
    if (icon.isNull() && !mt.genericIconName().isEmpty())
        icon = QIcon::fromTheme(mt.genericIconName());
#ifdef Q_OS_WIN
    /* Windows 的 shell 图标会按扩展名解析，即使探针文件不存在也能拿到真实图标。 */
    if (icon.isNull()) icon = provider.icon(fi);
#else
    /* macOS/Linux 对不存在的探针只回一张通用白页图标，等于把分类图标抹平；
       主题没有对应 MIME 图标时直接用内置徽标，保证各分类可区分。 */
#endif
    if (icon.isNull()) icon = FallbackBuiltinIcon(suffix);
    return icon;
}

QString CustomDir() {
    const QString cfg = ConfigDirPath();
    return cfg.isEmpty() ? QString() : XjsPathJoin(cfg, QStringLiteral("CategoryIcons"));
}

/* 自定义文件名 = 40 位 sha1 + .png；只认这一种形状，JSON 被手改成 ../ 也逃不出去。 */
bool IsCustomIconName(const QString& name) {
    if (name.size() != 44 || !name.endsWith(QStringLiteral(".png"))) return false;
    for (int i = 0; i < 40; ++i) {
        const QChar c = name.at(i);
        if (!((c >= QLatin1Char('0') && c <= QLatin1Char('9')) ||
              (c >= QLatin1Char('a') && c <= QLatin1Char('f'))))
            return false;
    }
    return true;
}

QIcon PluginIcon(const QString& key) {
    if (!key.startsWith(QStringLiteral("插件:")) || !g_iconSource) return {};
    const QString rest = key.mid(QStringLiteral("插件:").size());
    const int slash = rest.indexOf(QLatin1Char('/'));
    if (slash <= 0 || slash + 1 >= rest.size()) return {};
    const QString path = g_iconSource->IconPath(rest.left(slash), rest.mid(slash + 1));
    if (path.isEmpty()) return {};
    return QIcon(path);
}

/* Filter.json 分类名 → 图标主键。表格保存后由 InvalidateCategoryIconCache 失效；
   文件大小/修改时间变化也会自动重读，手改文件不必重启。 */
struct FilterIconCache {
    bool loaded = false;
    QString path;
    qint64 sig = 0;
    QHash<QString, QString> byName;
};
FilterIconCache& Cache() {
    static FilterIconCache c;
    return c;
}

qint64 FileSig(const QFileInfo& fi) {
    return fi.size() * 1000003 + fi.lastModified().toMSecsSinceEpoch();
}

void LoadFilterIcons() {
    FilterIconCache& c = Cache();
    c.path = XjsPathJoin(ConfigDirPath(), QStringLiteral("Filter.json"));
    const QFileInfo fi(c.path);
    const qint64 sig = fi.exists() ? FileSig(fi) : 0;
    if (c.loaded && c.sig == sig) return;
    c.loaded = true;
    c.sig = sig;
    c.byName.clear();
    QFile f(c.path);
    if (!f.open(QIODevice::ReadOnly)) return;
    const QString src = QString::fromUtf8(f.readAll());

    /* 正常路径：Qt 设置窗保存的是严格 JSON。旧文件可能带注释/尾逗号，
       解析失败退回与设置窗同口径的逐对象正则，保证只读场景不整份丢弃。 */
    const QJsonDocument doc = QJsonDocument::fromJson(src.toUtf8());
    if (doc.isArray()) {
        for (const QJsonValue& v : doc.array()) {
            const QJsonObject o = v.toObject();
            const QString name = o.value(QStringLiteral("名称")).toString().trimmed();
            if (!name.isEmpty()) c.byName.insert(name, o.value(QStringLiteral("图标")).toString().trimmed());
        }
        return;
    }
    QRegularExpression objRe(QStringLiteral("\\{[^{}]*\\}"));
    auto it = objRe.globalMatch(src);
    while (it.hasNext()) {
        const QString body = it.next().captured(0);
        const auto nm = QRegularExpression(QStringLiteral("\"名称\"\\s*:\\s*\"([^\"]*)\"")).match(body);
        if (!nm.hasMatch()) continue;
        const auto ic = QRegularExpression(QStringLiteral("\"图标\"\\s*:\\s*\"([^\"]*)\"")).match(body);
        c.byName.insert(nm.captured(1).trimmed(), ic.hasMatch() ? ic.captured(1).trimmed() : QString());
    }
}

} // namespace

void SetCategoryIconPluginSource(CategoryIconPluginSource* source) {
    g_iconSource = source;
}

QVector<CategoryIconChoice> BuiltinCategoryIcons() {
    QVector<CategoryIconChoice> out;
    for (const BuiltinDef& d : kBuiltinIcons)
        out.push_back({QString::fromUtf8(d.key), QString::fromUtf8(d.label), QStringLiteral("内置图标")});
    return out;
}

QVector<CategoryIconChoice> PluginCategoryIcons() {
    QVector<CategoryIconChoice> out;
    if (!g_iconSource) return out;
    for (const CategoryPluginIcon& info : g_iconSource->Icons()) {
        CategoryIconChoice c;
        c.key = QStringLiteral("插件:") + info.pluginId + QLatin1Char('/') + info.iconId;
        c.label = info.name.isEmpty() ? info.iconId : info.name;
        c.group = info.pluginName.isEmpty() ? info.pluginId : info.pluginName;
        out.push_back(c);
    }
    return out;
}

QVector<CategoryIconChoice> AllCategoryIcons() {
    QVector<CategoryIconChoice> out = BuiltinCategoryIcons();
    out += PluginCategoryIcons();
    return out;
}

QPixmap CategoryIconPixmap(const QString& key) {
    if (key.isEmpty()) return {};
    const QString cacheKey = QStringLiteral("xjs/category/") + key;
    QPixmap pm;
    if (QPixmapCache::find(cacheKey, &pm)) return pm;

    QIcon icon;
    if (key.startsWith(QStringLiteral("自定义:"))) {
        const QString path = CustomCategoryIconPath(key);
        if (!path.isEmpty()) icon = QIcon(path);
    } else if (key.startsWith(QStringLiteral("插件:"))) {
        icon = PluginIcon(key);
    } else {
        icon = BuiltinIcon(BuiltinSuffix(key));
    }
    if (icon.isNull()) return {};
    pm = icon.pixmap(QSize(kIconPx, kIconPx));
    if (!pm.isNull()) QPixmapCache::insert(cacheKey, pm);
    return pm;
}

QString CustomCategoryIconPath(const QString& key) {
    if (!key.startsWith(QStringLiteral("自定义:"))) return {};
    const QString name = key.mid(QStringLiteral("自定义:").size());
    if (!IsCustomIconName(name)) return {};
    const QString dir = CustomDir();
    if (dir.isEmpty()) return {};
    const QString path = XjsPathJoin(dir, name);
    return QFileInfo::exists(path) ? path : QString();
}

QString ImportCategoryIconFile(const QString& sourcePath, QString* error) {
    auto fail = [error](const QString& why) {
        if (error) *error = why;
        return QString();
    };
    if (sourcePath.isEmpty()) return fail(QStringLiteral("没有选择文件"));
    const QFileInfo src(sourcePath);
    if (!src.isFile()) return fail(QStringLiteral("文件不存在"));
    if (src.size() > 32LL * 1024 * 1024) return fail(QStringLiteral("图片文件超过 32 MB"));

    QImageReader reader(sourcePath);
    reader.setAutoTransform(true);
    const QSize declared = reader.size();
    if (declared.isValid() && (declared.width() > 8192 || declared.height() > 8192))
        return fail(QStringLiteral("图片尺寸超过 8192 像素"));
    QImage image = reader.read();
    if (image.isNull())
        return fail(QStringLiteral("读不出图片：") + reader.errorString());

    /* 分类图最大只画 32，存 256 足够 4 倍屏；缩一下避免把几 MB 的原图塞进配置目录。 */
    if (image.width() > 256 || image.height() > 256)
        image = image.scaled(256, 256, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG"))
        return fail(QStringLiteral("转成 PNG 失败"));
    buffer.close();

    const QString name = QString::fromLatin1(
        QCryptographicHash::hash(png, QCryptographicHash::Sha1).toHex()) + QStringLiteral(".png");
    const QString dir = CustomDir();
    if (dir.isEmpty()) return fail(QStringLiteral("找不到可写的 Config 目录"));
    if (!QDir().mkpath(dir)) return fail(QStringLiteral("创建 CategoryIcons 目录失败"));
    const QString path = XjsPathJoin(dir, name);
    if (!QFileInfo::exists(path)) {
        QSaveFile out(path);
        if (!out.open(QIODevice::WriteOnly) || out.write(png) != png.size() || !out.commit())
            return fail(QStringLiteral("写入图标文件失败"));
    }
    return QStringLiteral("自定义:") + name;
}

QString CategoryIconKeyForName(const QString& name) {
    LoadFilterIcons();
    const QString key = name.trimmed();
    const auto it = Cache().byName.constFind(key);
    if (it != Cache().byName.constEnd() && !it.value().isEmpty()) return it.value();
    /* Filter.json 只在 Windows 输出目录/用户 Config 里随包；Linux/macOS 构建目录向上
       找不到它时，常见分类会整行没图标。这里按分类名回落到内置图标，保证三端至少
       有同类文件图标；老 Filter.json 只有“名称”没有“图标”，空值也按未配置处理。 */
    static const QHash<QString, QString> kFallback = {
        {QStringLiteral("全部"), QStringLiteral("内置:全部")},
        {QStringLiteral("文件夹"), QStringLiteral("内置:文件夹")},
        {QStringLiteral("压缩包"), QStringLiteral("内置:ZIP")},
        {QStringLiteral("办公"), QStringLiteral("内置:DOCX")},
        {QStringLiteral("文档"), QStringLiteral("内置:TXT")},
        {QStringLiteral("图片"), QStringLiteral("内置:PNG")},
        {QStringLiteral("视频"), QStringLiteral("内置:MP4")},
        {QStringLiteral("音频"), QStringLiteral("内置:MP3")},
        {QStringLiteral("程序"), QStringLiteral("内置:EXE")},
        {QStringLiteral("快捷方式"), QStringLiteral("内置:LNK")},
    };
    return kFallback.value(key);
}

void InvalidateCategoryIconCache() {
    Cache().loaded = false;
}

} // namespace xjs
