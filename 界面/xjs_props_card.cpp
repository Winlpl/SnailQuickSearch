#include "xjs_props_card.h"

#include <QDateTime>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QSet>
#include <QtMath>

#include <algorithm>

#include "xjs_app.h"
#include "xjs_chrome.h"
#include "xjs_i18n.h"
#include "xjs_skin.h"

namespace xjs {
namespace {

constexpr qreal kHeaderH = 128;
constexpr qreal kFooterH = 58;
constexpr qreal kPadX = 24;

/* 类型类别：顺序与 PropsCard::Cat 一致（头文件私有枚举，这里按整数镜像）。 */
enum {
    CatFolder = 0, CatDrive, CatImage, CatVideo, CatAudio, CatDoc, CatArchive,
    CatApp, CatCode, CatLink, CatFont, CatOther
};

/* 属性位（Windows FILE_ATTRIBUTE_* 口径；顺序 = 展示顺序）。 */
struct AttrDef {
    quint32 bit;
    const char* key;
    bool hot;      /* 语义强调（只读/隐藏/系统/加密）用 accent 标签 */
    bool summary;  /* 多选属性汇总里计数（目录/归档太普遍，不进汇总） */
};
const AttrDef kAttrDefs[] = {
    {0x10,   "属性.目录",       false, false},
    {0x1,    "属性.只读",       true,  true},
    {0x2,    "属性.隐藏",       true,  true},
    {0x4,    "属性.系统",       true,  true},
    {0x800,  "属性.压缩",       false, true},
    {0x4000, "属性.加密",       true,  true},
    {0x20,   "属性.归档",       false, false},
    {0x100,  "属性.临时",       false, true},
    {0x1000, "属性.脱机",       false, true},
    {0x200,  "属性.稀疏",       false, true},
    {0x400,  "属性.重解析点",   false, true},
    {0x2000, "属性.不索引",     false, true},
};

QString ExtOf(const QString& name) {
    const int dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot >= name.size() - 1) return QString();
    return name.mid(dot + 1).toLower();
}

bool ExtIn(const QString& ext, std::initializer_list<const char*> list) {
    for (const char* s : list)
        if (ext == QLatin1String(s)) return true;
    return false;
}

int CategoryOf(const PropsItem& it) {
    if (it.isDrive) return CatDrive;
    if (it.isDir) return CatFolder;
    const QString ext = ExtOf(it.name);
    if (ext.isEmpty()) return CatOther;
    if (ExtIn(ext, {"lnk", "url", "desktop"})) return CatLink;
    if (ExtIn(ext, {"exe", "msi", "msix", "appx", "bat", "cmd", "com", "app", "apk", "dmg", "deb", "rpm"}))
        return CatApp;
    if (ExtIn(ext, {"png", "jpg", "jpeg", "gif", "bmp", "webp", "svg", "ico", "tif", "tiff", "heic", "avif", "psd", "raw"}))
        return CatImage;
    if (ExtIn(ext, {"mp4", "mkv", "avi", "mov", "wmv", "flv", "webm", "m4v", "mpg", "mpeg", "ts", "rmvb", "3gp"}))
        return CatVideo;
    if (ExtIn(ext, {"mp3", "wav", "flac", "aac", "ogg", "m4a", "wma", "ape", "opus"}))
        return CatAudio;
    if (ExtIn(ext, {"zip", "rar", "7z", "tar", "gz", "bz2", "xz", "iso", "cab", "zst"}))
        return CatArchive;
    if (ExtIn(ext, {"doc", "docx", "xls", "xlsx", "ppt", "pptx", "pdf", "txt", "md", "rtf",
                    "odt", "ods", "odp", "csv", "epub", "mobi"}))
        return CatDoc;
    if (ExtIn(ext, {"c", "cc", "cpp", "cxx", "h", "hpp", "py", "js", "jsx", "ts", "tsx", "json",
                    "xml", "html", "htm", "css", "scss", "java", "kt", "go", "rs", "cs", "lua",
                    "sql", "yml", "yaml", "toml", "ini", "sh", "ps1", "vue"}))
        return CatCode;
    if (ExtIn(ext, {"ttf", "otf", "woff", "woff2", "eot"})) return CatFont;
    return CatOther;
}

QString CatLabel(int cat) {
    switch (cat) {
    case CatFolder: return Tr(QStringLiteral("属性窗.类别.文件夹"));
    case CatDrive: return Tr(QStringLiteral("属性窗.类别.驱动器"));
    case CatImage: return Tr(QStringLiteral("属性窗.类别.图片"));
    case CatVideo: return Tr(QStringLiteral("属性窗.类别.视频"));
    case CatAudio: return Tr(QStringLiteral("属性窗.类别.音频"));
    case CatDoc: return Tr(QStringLiteral("属性窗.类别.文档"));
    case CatArchive: return Tr(QStringLiteral("属性窗.类别.压缩包"));
    case CatApp: return Tr(QStringLiteral("属性窗.类别.程序"));
    case CatCode: return Tr(QStringLiteral("属性窗.类别.代码"));
    case CatLink: return Tr(QStringLiteral("属性窗.类别.快捷方式"));
    case CatFont: return Tr(QStringLiteral("属性窗.类别.字体"));
    default: return Tr(QStringLiteral("属性窗.类别.文件"));
    }
}

QColor CatColor(const Skin& s, int cat) {
    switch (cat) {
    case CatFolder:
    case CatDrive:
    case CatDoc:
    case CatApp: return s.accent;
    case CatImage:
    case CatFont: return s.hl;
    case CatVideo:
    case CatLink: return s.accent2;
    case CatAudio:
    case CatCode: return s.ok;
    case CatArchive: return s.warn;
    default: return s.textDim;
    }
}

QString TypeLine(int cat, const QString& name) {
    const QString base = CatLabel(cat);
    if (cat == CatFolder || cat == CatDrive) return base;
    const QString ext = ExtOf(name);
    if (ext.isEmpty()) return base;
    return base + QStringLiteral(" (.") + ext + QLatin1Char(')');
}

QString Thousands(qlonglong v) {
    const bool neg = v < 0;
    QString digits = QString::number(neg ? -v : v);
    for (int i = digits.size() - 3; i > 0; i -= 3)
        digits.insert(i, QLatin1Char(','));
    return neg ? QLatin1Char('-') + digits : digits;
}

QString FormatBytes(qlonglong bytes) {
    if (bytes < 0) return QStringLiteral("—");
    if (bytes < 1024)
        return QString::number(bytes) + QLatin1Char(' ') + Tr(QStringLiteral("属性窗.字节"));
    static const char* const kUnits[] = {"KB", "MB", "GB", "TB", "PB"};
    double v = double(bytes);
    int u = -1;
    while (v >= 1024.0 && u < 4) {
        v /= 1024.0;
        ++u;
    }
    QString num = QString::number(v, 'f', 2);
    while (num.endsWith(QLatin1Char('0'))) num.chop(1);
    if (num.endsWith(QLatin1Char('.'))) num.chop(1);
    return num + QLatin1Char(' ') + QString::fromLatin1(kUnits[u]);
}

QString ExactTime(qlonglong ms, bool seconds = true) {
    if (ms <= 0) return QStringLiteral("—");
    return QDateTime::fromMSecsSinceEpoch(ms).toString(
        seconds ? QStringLiteral("yyyy-MM-dd HH:mm:ss") : QStringLiteral("yyyy-MM-dd HH:mm"));
}

QString RelativeTime(qlonglong ms) {
    if (ms <= 0) return QStringLiteral("—");
    const qlonglong now = QDateTime::currentMSecsSinceEpoch();
    if (ms > now + 60000)
        return QDateTime::fromMSecsSinceEpoch(ms).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
    const qlonglong diff = qMax<qlonglong>(0, (now - ms) / 1000);
    if (diff < 60) return Tr(QStringLiteral("时间.刚刚"));
    if (diff < 3600)
        return Fmt(Tr(QStringLiteral("时间.N分钟")), {QString::number(diff / 60)});
    if (diff < 86400)
        return Fmt(Tr(QStringLiteral("时间.N小时")), {QString::number(diff / 3600)});
    const qlonglong days = diff / 86400;
    if (days < 30) return Fmt(Tr(QStringLiteral("时间.N天")), {QString::number(days)});
    const qlonglong months = days / 30;
    if (months < 12) return Fmt(Tr(QStringLiteral("时间.N个月")), {QString::number(months)});
    return Fmt(Tr(QStringLiteral("时间.N年")), {QString::number(months / 12)});
}

QVector<QPair<QString, bool>> AttrChipsOf(const PropsItem& it) {
    QVector<QPair<QString, bool>> v;
    if (it.attrsKnown) {
        if (it.isDrive) v.push_back({Tr(QStringLiteral("属性.驱动器")), false});
        for (const AttrDef& d : kAttrDefs) {
            if ((it.attrs & d.bit) == 0) continue;
            if (it.isDrive && d.bit == 0x10) continue;   /* 驱动器标题已点明，不再重复“目录” */
            v.push_back({Tr(QString::fromUtf8(d.key)), d.hot});
        }
        if (it.isSymLink && (it.attrs & 0x400) == 0)
            v.push_back({Tr(QStringLiteral("属性.符号链接")), false});
        if (v.isEmpty()) v.push_back({Tr(QStringLiteral("属性.普通文件")), false});
        return v;
    }
    if (it.isDrive) v.push_back({Tr(QStringLiteral("属性.驱动器")), false});
    else if (it.isDir) v.push_back({Tr(QStringLiteral("属性.目录")), false});
    else if (it.isSymLink) v.push_back({Tr(QStringLiteral("属性.符号链接")), false});
    else if (!it.exists) v.push_back({Tr(QStringLiteral("属性窗.不可用")), false});
    else v.push_back({Tr(QStringLiteral("属性.普通文件")), false});
    return v;
}

/* 图标页形（右上角折角）：p 在 tile 中心点附近画 22×30 的纸面。 */
QPainterPath PagePath(qreal cx, qreal cy) {
    QPainterPath path;
    path.moveTo(cx - 9.5, cy - 14);
    path.lineTo(cx + 3.5, cy - 14);
    path.lineTo(cx + 10.5, cy - 7);
    path.lineTo(cx + 10.5, cy + 14);
    path.lineTo(cx - 9.5, cy + 14);
    path.closeSubpath();
    return path;
}

void DrawPageBase(QPainter& p, qreal cx, qreal cy, const QColor& col, bool fill) {
    const QPainterPath path = PagePath(cx, cy);
    if (fill) {
        QColor f = col;
        f.setAlpha(34);
        p.setPen(Qt::NoPen);
        p.setBrush(f);
        p.drawPath(path);
    }
    QColor edge = col;
    edge.setAlpha(225);
    p.setPen(QPen(edge, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPath(path);
    p.drawLine(QPointF(cx + 3.5, cy - 14), QPointF(cx + 3.5, cy - 7));
    p.drawLine(QPointF(cx + 3.5, cy - 7), QPointF(cx + 10.5, cy - 7));
}

void DrawGearGlyph(QPainter& p, const QPointF& c, qreal rad, const QColor& col) {
    /* 两根滑杆（设置/调整语义）：小尺寸下比齿轮更清晰干净 */
    p.save();
    p.setPen(QPen(col, 1.4, Qt::SolidLine, Qt::RoundCap));
    p.setBrush(Qt::NoBrush);
    const qreal x0 = c.x() - rad, x1 = c.x() + rad;
    const qreal y1 = c.y() - rad * 0.42, y2 = c.y() + rad * 0.42;
    p.drawLine(QPointF(x0, y1), QPointF(x1, y1));
    p.drawLine(QPointF(x0, y2), QPointF(x1, y2));
    p.setPen(QPen(col, 1.3));
    p.setBrush(col);
    p.drawEllipse(QPointF(c.x() - rad * 0.35, y1), rad * 0.30, rad * 0.30);
    p.drawEllipse(QPointF(c.x() + rad * 0.35, y2), rad * 0.30, rad * 0.30);
    p.restore();
}

/* 类型图标：tile 是 52×52 的底块，图形全部居中画在 tile 中心。 */
void DrawTypeGlyph(QPainter& p, const QRectF& tile, int cat, bool multi, const QColor& col) {
    const qreal cx = tile.center().x();
    const qreal cy = tile.center().y();
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    if (multi) {
        QColor back = col;
        back.setAlpha(70);
        p.setPen(QPen(back, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(PagePath(cx - 4, cy - 3));
        DrawPageBase(p, cx + 3, cy + 2, col, true);
        p.restore();
        return;
    }
    if (cat == CatFolder) {
        QColor f = col;
        f.setAlpha(235);
        p.setPen(Qt::NoPen);
        p.setBrush(f);
        QPainterPath path;
        path.addRoundedRect(QRectF(cx - 14, cy - 10, 13, 8), 2.5, 2.5);
        path.addRoundedRect(QRectF(cx - 14, cy - 6, 28, 17), 3.5, 3.5);
        p.drawPath(path);
        p.restore();
        return;
    }
    if (cat == CatDrive) {
        QColor f = col;
        f.setAlpha(40);
        p.setPen(QPen(col, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(f);
        p.drawRoundedRect(QRectF(cx - 14, cy - 8, 28, 16), 3.5, 3.5);
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawEllipse(QPointF(cx + 8, cy), 1.8, 1.8);
        p.setPen(QPen(col, 1.3, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(cx - 9, cy), QPointF(cx - 1, cy));
        p.restore();
        return;
    }
    DrawPageBase(p, cx, cy, col, true);
    p.setPen(QPen(col, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    switch (cat) {
    case CatImage: {
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawEllipse(QPointF(cx - 3.5, cy - 2), 1.8, 1.8);
        p.setPen(QPen(col, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        QPainterPath m;
        m.moveTo(cx - 6, cy + 9);
        m.lineTo(cx - 1, cy + 3);
        m.lineTo(cx + 2, cy + 6.5);
        m.lineTo(cx + 5, cy + 3.5);
        m.lineTo(cx + 7, cy + 9);
        p.drawPath(m);
        break;
    }
    case CatVideo: {
        QPainterPath tri;
        tri.moveTo(cx - 3, cy - 2);
        tri.lineTo(cx - 3, cy + 8);
        tri.lineTo(cx + 6, cy + 3);
        tri.closeSubpath();
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawPath(tri);
        break;
    }
    case CatAudio: {
        p.setPen(QPen(col, 2.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(cx - 4.5, cy + 1), QPointF(cx - 4.5, cy + 6));
        p.drawLine(QPointF(cx, cy - 2), QPointF(cx, cy + 6));
        p.drawLine(QPointF(cx + 4.5, cy + 1.5), QPointF(cx + 4.5, cy + 6));
        break;
    }
    case CatArchive: {
        p.setPen(QPen(col, 1.4));
        p.drawLine(QPointF(cx, cy - 12), QPointF(cx, cy + 9));
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        for (int i = 0; i < 4; ++i)
            p.drawRect(QRectF(cx - 2.5, cy - 8 + i * 4.5, 5, 2.4));
        break;
    }
    case CatApp: {
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        for (int i = 0; i < 4; ++i) {
            const qreal dx = (i % 2 == 0) ? -6.5 : 1.2;
            const qreal dy = (i < 2) ? -4.5 : 3.2;
            p.drawRoundedRect(QRectF(cx + dx, cy + dy, 5.3, 5.3), 1.2, 1.2);
        }
        break;
    }
    case CatCode: {
        QFont f = App::Get().UiFont(8.5, QFont::DemiBold);
        p.setFont(f);
        p.setPen(col);
        p.drawText(QRectF(cx - 9, cy - 4, 18, 14), Qt::AlignCenter, QStringLiteral("</>"));
        break;
    }
    case CatLink: {
        p.setPen(QPen(col, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(QPointF(cx - 4, cy + 8), QPointF(cx + 5, cy - 1));
        p.drawLine(QPointF(cx + 5, cy - 1), QPointF(cx, cy - 1));
        p.drawLine(QPointF(cx + 5, cy - 1), QPointF(cx + 5, cy + 4));
        break;
    }
    case CatFont: {
        QFont f = App::Get().UiFont(11, QFont::DemiBold);
        p.setFont(f);
        p.setPen(col);
        p.drawText(QRectF(cx - 9, cy - 4, 18, 14), Qt::AlignCenter, QStringLiteral("A"));
        break;
    }
    default: {
        p.drawLine(QPointF(cx - 5, cy - 2), QPointF(cx + 5, cy - 2));
        p.drawLine(QPointF(cx - 5, cy + 2), QPointF(cx + 5, cy + 2));
        p.drawLine(QPointF(cx - 5, cy + 6), QPointF(cx + 1, cy + 6));
        break;
    }
    }
    p.restore();
}

void DrawChip(QPainter& p, const QRectF& r, const QString& text, bool hot, const QFont& f,
              const Skin& s) {
    p.setPen(QPen(hot ? QColor(s.accent.red(), s.accent.green(), s.accent.blue(), 95) : s.border, 1));
    p.setBrush(hot ? QBrush(s.accentSoft) : QBrush(s.panel2));
    p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 12, 12);
    DrawAskLabel(p, text, r, f, hot ? s.accent : s.textDim, Qt::AlignHCenter);
}

} // namespace

/* ==================== 生命周期 ==================== */

void PropsCard::Open(const PropsSnapshot& snap, const QPixmap& backdrop, qreal W, qreal H) {
    m_snap = snap;
    m_backdrop = backdrop;
    m_open = true;
    m_scroll = 0;
    m_maxScroll = 0;
    m_hover = 0;
    m_focus = 0;
    m_press = 0;
    m_sbDrag = false;
    m_sbGrab = 0;
    m_W = W;
    m_H = H;
    Layout(W, H);
}

void PropsCard::Close() {
    m_open = false;
    m_snap = PropsSnapshot();
    m_backdrop = QPixmap();
    m_stats.clear();
    m_heads.clear();
    m_rows.clear();
    m_chips.clear();
    m_dist.clear();
    m_list.clear();
    m_moreRect = QRectF();
    m_moreText.clear();
    m_scroll = 0;
    m_maxScroll = 0;
    m_hover = 0;
    m_focus = 0;
    m_press = 0;
    m_sbDrag = false;
}

void PropsCard::ClearHover() {
    m_hover = 0;
}

/* ==================== 布局（绘制与命中共用一份几何） ==================== */

void PropsCard::Layout(qreal W, qreal H) {
    m_W = W;
    m_H = H;
    m_multi = m_snap.totalCount > 1 || m_snap.items.size() > 1;
    m_stats.clear();
    m_heads.clear();
    m_rows.clear();
    m_chips.clear();
    m_dist.clear();
    m_list.clear();
    m_moreRect = QRectF();
    m_moreText.clear();

    qreal cw = qMin<qreal>(672, W - 24);
    if (cw < 320) cw = qMax<qreal>(220, W - 8);
    if (cw < 220) cw = qMax<qreal>(140, W - 4);
    const qreal padX = qMin<qreal>(kPadX, cw * 0.06 + 8);
    const qreal innerW = qMax<qreal>(80, cw - padX * 2);

    qreal bodyH = 0;
    if (m_multi) BuildMulti(innerW, padX, bodyH);
    else BuildSingle(innerW, padX, bodyH);
    m_contentH = bodyH;

    const qreal desiredH = kHeaderH + 14 + m_contentH + 12 + kFooterH;
    const qreal maxH = qMax<qreal>(200, H - 24);
    const qreal ch = qMin(desiredH, maxH);
    const qreal x0 = (W - cw) / 2;
    qreal y0 = (H - ch) / 2;
    if (y0 < 8) y0 = 8;
    m_card = QRectF(x0, y0, cw, ch);
    m_bodyClip = QRectF(x0, y0 + kHeaderH + 1, cw, qMax<qreal>(0, ch - kHeaderH - kFooterH - 1));
    /* 内容起点在裁剪区顶下 13（头部留白 14 − 分隔线 1）；可见内容高 = 裁剪高 − 13 */
    const qreal usableH = qMax<qreal>(0, m_bodyClip.height() - 13);
    m_maxScroll = qMax<qreal>(0, m_contentH - usableH);
    m_scroll = qBound<qreal>(0, m_scroll, m_maxScroll);

    m_closeX = QRectF(m_card.right() - padX - 28, y0 + 18, 28, 28);
    m_pathRow = QRectF(x0 + padX, y0 + 84, innerW, 30);

    const QFont fBtn = App::Get().UiFont(12, QFont::Medium);
    const QFontMetricsF fmBtn(fBtn);
    const qreal btnH = 32;
    const qreal btnY = y0 + ch - kFooterH + (kFooterH - btnH) / 2;
    const qreal closeW = qMax<qreal>(76, fmBtn.horizontalAdvance(Tr(QStringLiteral("属性窗.关闭"))) + 32);
    m_bClose = QRectF(x0 + cw - padX - closeW, btnY, closeW, btnH);
    const qreal sysW = qMax<qreal>(104, fmBtn.horizontalAdvance(Tr(QStringLiteral("属性窗.系统属性"))) + 48);
    m_bSysProps = QRectF(m_bClose.left() - 10 - sysW, btnY, sysW, btnH);
    const qreal copyW = qMax<qreal>(84, fmBtn.horizontalAdvance(Tr(QStringLiteral("属性窗.复制信息"))) + 30);
    m_bCopyInfo = QRectF(x0 + padX, btnY + 1, copyW, 30);

    UpdateScrollGeom();
}

void PropsCard::BuildSingle(qreal innerW, qreal padX, qreal& bodyH) {
    bodyH = 0;
    if (m_snap.items.isEmpty()) return;
    const PropsItem& it = m_snap.items.first();
    const int cat = CategoryOf(it);
    const QString ext = ExtOf(it.name);
    const bool isPlainFile = !it.isDir && !it.isDrive;

    qreal y = 0;

    /* 顶部三张统计卡：大小/类型、修改时间、创建时间 */
    const qreal statH = 66, gap = 10;
    const qreal sw = qMax<qreal>(80, (innerW - gap * 2) / 3);
    StatCard c1, c2, c3;
    c1.r = QRectF(padX, y, sw, statH);
    c2.r = QRectF(padX + sw + gap, y, sw, statH);
    c3.r = QRectF(padX + (sw + gap) * 2, y, sw, statH);
    if (isPlainFile) {
        c1.label = Tr(QStringLiteral("属性窗.大小"));
        c1.value = FormatBytes(it.size);
        c1.sub = Thousands(it.size) + QLatin1Char(' ') + Tr(QStringLiteral("属性窗.字节"));
    } else {
        c1.label = Tr(QStringLiteral("属性窗.类型"));
        c1.value = CatLabel(cat);
        c1.sub = it.exists ? QString() : Tr(QStringLiteral("属性窗.不存在"));
    }
    c2.label = Tr(QStringLiteral("属性窗.修改时间"));
    if (it.hasMtime) {
        c2.value = RelativeTime(it.mtimeMs);
        c2.sub = ExactTime(it.mtimeMs, false);
    } else {
        c2.value = QStringLiteral("—");
    }
    c3.label = Tr(QStringLiteral("属性窗.创建时间"));
    if (it.hasCtime) {
        c3.value = RelativeTime(it.ctimeMs);
        c3.sub = ExactTime(it.ctimeMs, false);
    } else {
        c3.value = QStringLiteral("—");
    }
    m_stats.push_back(c1);
    m_stats.push_back(c2);
    m_stats.push_back(c3);
    y += statH + 18;

    /* 左右两列：基本信息 / 时间信息 */
    const qreal colGap = 22;
    const qreal colW = qMax<qreal>(100, (innerW - colGap) / 2);
    const qreal lx = padX;
    const qreal rx = padX + colW + colGap;

    m_heads.push_back({lx, y, Tr(QStringLiteral("属性窗.基本信息"))});
    qreal ly = y + 24;
    auto addRow = [&](qreal x, qreal w, qreal rowY, const QString& label, const QString& value,
                      const QString& tail, int tone) {
        InfoRow row;
        row.r = QRectF(x, rowY, w, 28);
        row.label = label;
        row.value = value;
        row.tail = tail;
        row.tone = tone;
        m_rows.push_back(row);
    };
    addRow(lx, colW, ly, Tr(QStringLiteral("属性窗.类型")), TypeLine(cat, it.name), QString(), 0);
    ly += 28;
    addRow(lx, colW, ly, Tr(QStringLiteral("属性窗.扩展名")),
           ext.isEmpty() ? Tr(QStringLiteral("属性窗.无扩展名")) : QLatin1Char('.') + ext,
           QString(), ext.isEmpty() ? 5 : 0);
    ly += 28;
    addRow(lx, colW, ly, Tr(QStringLiteral("属性窗.所在位置")),
           it.folder.isEmpty() ? QStringLiteral("—") : it.folder, QString(),
           it.folder.isEmpty() ? 5 : 0);
    ly += 28;
    addRow(lx, colW, ly, Tr(QStringLiteral("属性窗.索引评分")),
           it.rating > 0 ? QString::number(it.rating) : Tr(QStringLiteral("属性窗.未评分")),
           QString(), it.rating > 0 ? 2 : 5);
    ly += 28;
    addRow(lx, colW, ly, Tr(QStringLiteral("属性窗.别名")),
           it.alias.isEmpty() ? Tr(QStringLiteral("属性窗.未设置")) : it.alias,
           QString(), it.alias.isEmpty() ? 5 : 0);
    ly += 28;
    addRow(lx, colW, ly, Tr(QStringLiteral("属性窗.索引编号")),
           it.fileId >= 0 ? QLatin1Char('#') + QString::number(it.fileId)
                          : Tr(QStringLiteral("属性窗.未入库")),
           QString(), it.fileId >= 0 ? 1 : 5);
    ly += 28;

    m_heads.push_back({rx, y, Tr(QStringLiteral("属性窗.时间信息"))});
    qreal ry = y + 24;
    auto addTimeRow = [&](const QString& label, bool has, qlonglong ms) {
        addRow(rx, colW, ry, label, has ? ExactTime(ms) : QStringLiteral("—"),
               has ? RelativeTime(ms) : QString(), has ? 0 : 5);
        ry += 28;
    };
    addTimeRow(Tr(QStringLiteral("属性窗.修改时间")), it.hasMtime, it.mtimeMs);
    addTimeRow(Tr(QStringLiteral("属性窗.创建时间")), it.hasCtime, it.ctimeMs);
    addTimeRow(Tr(QStringLiteral("属性窗.访问时间")), it.hasAtime, it.atimeMs);
    addRow(rx, colW, ry, Tr(QStringLiteral("属性窗.磁盘状态")),
           it.exists ? Tr(QStringLiteral("属性窗.在磁盘上")) : Tr(QStringLiteral("属性窗.不存在")),
           QString(), it.exists ? 3 : 4);
    ry += 28;

    y += qMax(ly - y, ry - y) + 16;

    /* 文件属性：标签流 */
    m_heads.push_back({padX, y, Tr(QStringLiteral("属性窗.文件属性"))});
    const QVector<QPair<QString, bool>> chips = AttrChipsOf(it);
    const QFont fChip = App::Get().UiFont(10.5, QFont::Medium);
    const QFontMetricsF fmChip(fChip);
    qreal cx = padX;
    qreal cy = y + 24;
    qreal bottom = cy + 24;
    for (const auto& pair : chips) {
        const qreal w = qCeil(fmChip.horizontalAdvance(pair.first)) + 22;
        if (cx + w > padX + innerW && cx > padX) {
            cx = padX;
            cy += 24 + 6;
        }
        m_chips.push_back({QRectF(cx, cy, w, 24), pair.first, pair.second});
        cx += w + 6;
        bottom = qMax(bottom, cy + 24);
    }
    bodyH = bottom;
}

void PropsCard::BuildMulti(qreal innerW, qreal padX, qreal& bodyH) {
    bodyH = 0;
    const QVector<PropsItem>& items = m_snap.items;
    const int n = items.size();
    if (n == 0) return;

    int fileCount = 0, folderCount = 0, missing = 0, ratingSum = 0, ratingMax = 0, ratingN = 0;
    qlonglong totalSize = 0;
    bool anyMtime = false;
    qlonglong minMtime = 0, maxMtime = 0;
    QSet<QString> folders;
    int attrCounts[sizeof(kAttrDefs) / sizeof(kAttrDefs[0])] = {};

    struct Group { QString key, label; int cat; int count; qlonglong size; };
    QVector<Group> groups;
    for (const PropsItem& it : items) {
        const int cat = CategoryOf(it);
        const QString ext = ExtOf(it.name);
        QString gkey, glabel;
        int gcat = cat;
        if (it.isDrive) { gkey = QStringLiteral("#drive"); glabel = CatLabel(CatDrive); }
        else if (it.isDir) { gkey = QStringLiteral("#dir"); glabel = CatLabel(CatFolder); }
        else if (ext.isEmpty()) {
            gkey = QStringLiteral("#noext"); glabel = Tr(QStringLiteral("属性窗.无扩展名"));
            gcat = CatOther;
        } else {
            gkey = ext; glabel = ext.toUpper();
        }
        if (it.isDrive) ++folderCount;
        else if (it.isDir) ++folderCount;
        else ++fileCount;
        if (!it.exists) ++missing;
        if (!it.isDir && !it.isDrive && it.size > 0) totalSize += it.size;
        if (!it.folder.isEmpty()) folders.insert(it.folder);
        if (it.hasMtime) {
            if (!anyMtime) { minMtime = maxMtime = it.mtimeMs; anyMtime = true; }
            else { minMtime = qMin(minMtime, it.mtimeMs); maxMtime = qMax(maxMtime, it.mtimeMs); }
        }
        if (it.rating > 0) { ratingSum += it.rating; ratingMax = qMax(ratingMax, it.rating); ++ratingN; }
        if (it.attrsKnown) {
            for (size_t i = 0; i < sizeof(kAttrDefs) / sizeof(kAttrDefs[0]); ++i)
                if ((it.attrs & kAttrDefs[i].bit) != 0) ++attrCounts[i];
        }
        bool found = false;
        for (Group& g : groups) {
            if (g.key != gkey) continue;
            ++g.count;
            if (!it.isDir && !it.isDrive && it.size > 0) g.size += it.size;
            found = true;
            break;
        }
        if (!found) {
            Group g;
            g.key = gkey;
            g.label = glabel;
            g.cat = gcat;
            g.count = 1;
            g.size = (!it.isDir && !it.isDrive && it.size > 0) ? it.size : 0;
            groups.push_back(g);
        }
    }
    std::sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) {
        if (a.count != b.count) return a.count > b.count;
        if (a.size != b.size) return a.size > b.size;
        return a.label < b.label;
    });
    QVector<Group> shownGroups = groups;
    if (groups.size() > 4) {
        shownGroups.clear();
        Group other{QStringLiteral("#other"), Tr(QStringLiteral("属性窗.其他类型")), -1, 0, 0};
        for (int i = 0; i < groups.size(); ++i) {
            if (i < 3) shownGroups.push_back(groups[i]);
            else { other.count += groups[i].count; other.size += groups[i].size; }
        }
        shownGroups.push_back(other);
    }

    qreal y = 0;
    const qreal statH = 66, gap = 10;
    const qreal sw = qMax<qreal>(80, (innerW - gap * 2) / 3);
    StatCard c1, c2, c3;
    c1.r = QRectF(padX, y, sw, statH);
    c2.r = QRectF(padX + sw + gap, y, sw, statH);
    c3.r = QRectF(padX + (sw + gap) * 2, y, sw, statH);
    c1.label = Tr(QStringLiteral("属性窗.项目数量"));
    c1.value = Fmt(Tr(QStringLiteral("属性窗.项")), {QString::number(m_snap.totalCount)});
    QStringList subParts;
    if (fileCount > 0) subParts << Fmt(Tr(QStringLiteral("属性窗.文件计数")), {QString::number(fileCount)});
    if (folderCount > 0) subParts << Fmt(Tr(QStringLiteral("属性窗.文件夹计数")), {QString::number(folderCount)});
    c1.sub = subParts.join(QStringLiteral(" · "));
    c2.label = Tr(QStringLiteral("属性窗.总大小"));
    c2.value = totalSize > 0 ? FormatBytes(totalSize) : (fileCount > 0 ? FormatBytes(0) : QStringLiteral("—"));
    if (m_snap.truncated)
        c2.sub = Fmt(Tr(QStringLiteral("属性窗.仅统计前")), {QString::number(n)});
    else if (totalSize > 0 || fileCount > 0)
        c2.sub = Thousands(totalSize) + QLatin1Char(' ') + Tr(QStringLiteral("属性窗.字节"));
    c3.label = Tr(QStringLiteral("属性窗.最近修改"));
    if (anyMtime) {
        c3.value = RelativeTime(maxMtime);
        c3.sub = Fmt(Tr(QStringLiteral("属性窗.最早")), {RelativeTime(minMtime)});
    } else {
        c3.value = QStringLiteral("—");
    }
    m_stats.push_back(c1);
    m_stats.push_back(c2);
    m_stats.push_back(c3);
    y += statH + 18;

    const qreal colGap = 22;
    const qreal totalW = innerW - colGap;
    const qreal colW1 = qMax<qreal>(140, qRound(totalW * 0.52));
    const qreal colW2 = qMax<qreal>(120, totalW - colW1);
    const qreal lx = padX;
    const qreal rx = padX + colW1 + colGap;

    /* 左列：类型分布（圆点 + 名称 + 计数/大小 + 细条） */
    m_heads.push_back({lx, y, Tr(QStringLiteral("属性窗.类型分布"))});
    qreal ly = y + 24;
    const int maxCount = qMax(1, shownGroups.isEmpty() ? 1 : shownGroups.first().count);
    for (const Group& g : shownGroups) {
        DistRow row;
        row.r = QRectF(lx, ly, colW1, 32);
        row.bar = QRectF(lx + 14, ly + 26, qMax<qreal>(10, colW1 - 14), 3);
        row.label = g.label;
        row.count = QStringLiteral("×") + QString::number(g.count);
        row.size = g.size > 0 ? FormatBytes(g.size) : QString();
        row.frac = double(g.count) / double(maxCount);
        row.cat = g.cat;
        m_dist.push_back(row);
        ly += 32;
    }

    /* 右列：概览（位置/磁盘状态/评分 + 属性标签） */
    m_heads.push_back({rx, y, Tr(QStringLiteral("属性窗.概览"))});
    qreal ry = y + 24;
    const QString locText = folders.size() == 1
        ? *folders.constBegin()
        : (folders.isEmpty() ? QStringLiteral("—")
                             : Fmt(Tr(QStringLiteral("属性窗.多个位置")), {QString::number(folders.size())}));
    auto addRow = [&](const QString& label, const QString& value, const QString& tail, int tone) {
        InfoRow row;
        row.r = QRectF(rx, ry, colW2, 28);
        row.label = label;
        row.value = value;
        row.tail = tail;
        row.tone = tone;
        m_rows.push_back(row);
        ry += 28;
    };
    addRow(Tr(QStringLiteral("属性窗.所在位置")), locText, QString(),
           folders.size() == 1 ? 0 : 5);
    if (missing > 0)
        addRow(Tr(QStringLiteral("属性窗.磁盘状态")),
               Fmt(Tr(QStringLiteral("属性窗.缺失N项")), {QString::number(missing)}), QString(), 4);
    else
        addRow(Tr(QStringLiteral("属性窗.磁盘状态")), Tr(QStringLiteral("属性窗.全部存在")), QString(), 3);
    if (ratingN > 0)
        addRow(Tr(QStringLiteral("属性窗.索引评分")),
               Fmt(Tr(QStringLiteral("属性窗.评分汇总")),
                   {QString::number(ratingSum), QString::number(ratingMax)}),
               QString(), 2);
    else
        addRow(Tr(QStringLiteral("属性窗.索引评分")), Tr(QStringLiteral("属性窗.未评分")), QString(), 5);

    /* 属性汇总：与标签列对齐的标签流（放不下折行） */
    const QFont fChip = App::Get().UiFont(10.5, QFont::Medium);
    const QFontMetricsF fmChip(fChip);
    const qreal labelW = qMin<qreal>(74, colW2 * 0.36);
    const qreal chipX = rx + labelW;
    const qreal chipW = qMax<qreal>(40, colW2 - labelW);
    QVector<QPair<QString, bool>> sumChips;
    for (size_t i = 0; i < sizeof(kAttrDefs) / sizeof(kAttrDefs[0]); ++i) {
        if (!kAttrDefs[i].summary || attrCounts[i] <= 0) continue;
        sumChips.push_back({Tr(QString::fromUtf8(kAttrDefs[i].key)) + QLatin1Char(' ') +
                                QString::number(attrCounts[i]), kAttrDefs[i].hot});
    }
    if (sumChips.isEmpty()) {
        addRow(Tr(QStringLiteral("属性窗.文件属性")), QStringLiteral("—"), QString(), 5);
    } else {
        InfoRow row;
        row.r = QRectF(rx, ry, colW2, 28);
        row.label = Tr(QStringLiteral("属性窗.文件属性"));
        row.value.clear();
        row.tail.clear();
        row.tone = 5;
        m_rows.push_back(row);
        qreal cx = chipX;
        qreal cy = ry + 2;
        qreal bottom = ry + 28;
        for (const auto& pair : sumChips) {
            const qreal w = qCeil(fmChip.horizontalAdvance(pair.first)) + 22;
            if (cx + w > chipX + chipW && cx > chipX) {
                cx = chipX;
                cy += 24 + 6;
            }
            m_chips.push_back({QRectF(cx, cy, w, 24), pair.first, pair.second});
            cx += w + 6;
            bottom = qMax(bottom, cy + 24);
        }
        ry = bottom + 6;
    }
    y += qMax(ly - y, ry - y) + 14;

    /* 项目列表：前 5 项 + 还有 N 项 */
    m_heads.push_back({padX, y, Tr(QStringLiteral("属性窗.项目列表"))});
    qreal listY = y + 24;
    const int showN = qMin(n, 5);
    for (int i = 0; i < showN; ++i) {
        const PropsItem& it = items.at(i);
        const int cat = CategoryOf(it);
        ListRow row;
        row.r = QRectF(padX, listY, innerW, 28);
        row.name = it.name.isEmpty() ? it.path : it.name;
        row.meta = TypeLine(cat, it.name);
        row.size = (!it.isDir && !it.isDrive) ? FormatBytes(it.size) : QString();
        row.cat = cat;
        m_list.push_back(row);
        listY += 28;
    }
    const int rest = m_snap.totalCount - showN;
    if (rest > 0) {
        m_moreRect = QRectF(padX, listY, innerW, 22);
        m_moreText = Fmt(Tr(QStringLiteral("属性窗.还有更多")), {QString::number(rest)});
        listY += 22;
    }
    bodyH = listY;
}

void PropsCard::UpdateScrollGeom() {
    m_sbTrack = QRectF();
    m_sbThumb = QRectF();
    if (m_maxScroll <= 0 || m_bodyClip.height() <= 1) return;
    const qreal trackH = qMax<qreal>(24, m_bodyClip.height() - 16);
    const qreal visibleH = qMax<qreal>(1, m_bodyClip.height() - 13);
    const qreal th = qMax<qreal>(30, trackH * visibleH / (visibleH + m_maxScroll));
    const qreal tx = m_card.right() - 9;
    const qreal ty = m_bodyClip.top() + 8;
    m_sbTrack = QRectF(tx, ty, 4, trackH);
    const qreal frac = m_maxScroll > 0 ? m_scroll / m_maxScroll : 0;
    m_sbThumb = QRectF(tx, ty + frac * (trackH - th), 4, th);
}

void PropsCard::ClampScroll() {
    m_scroll = qBound<qreal>(0, m_scroll, m_maxScroll);
}

/* ==================== 绘制 ==================== */

void PropsCard::Paint(QPainter& p, qreal W, qreal H, const Skin& skin) {
    if (!m_open) return;
    if (!qFuzzyCompare(W + 1, m_W + 1) || !qFuzzyCompare(H + 1, m_H + 1)) Layout(W, H);
    const Skin& s = skin;
    if (!m_backdrop.isNull())
        p.drawPixmap(QRectF(0, 0, W, H), m_backdrop, m_backdrop.rect());
    p.fillRect(QRectF(0, 0, W, H), QColor(15, 18, 26, 115));

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    /* 卡片：外沿一层 accent 淡辉 + 面板底 + 常规描边 */
    {
        QColor glow = s.accent;
        glow.setAlpha(20);
        p.setPen(Qt::NoPen);
        p.setBrush(glow);
        p.drawRoundedRect(m_card.adjusted(-2, -2, 2, 2), 16, 16);
        p.setPen(QPen(s.border, 1));
        p.setBrush(s.panel);
        p.drawRoundedRect(m_card.adjusted(0.5, 0.5, -0.5, -0.5), 13.5, 13.5);
    }

    const qreal padX = m_pathRow.left() - m_card.left();
    const qreal x0 = m_card.left(), y0 = m_card.top();
    const QString closeT = Tr(QStringLiteral("属性窗.关闭"));
    const QString sysT = Tr(QStringLiteral("属性窗.系统属性"));
    const QString copyT = Tr(QStringLiteral("属性窗.复制信息"));
    const QString copyPathT = Tr(QStringLiteral("属性窗.复制路径"));

    /* ---- 头部：类型图标 + 标题/副标题 + 路径条 + 关闭 ✕ ---- */
    const PropsItem* first = m_snap.items.isEmpty() ? nullptr : &m_snap.items.first();
    const int headCat = m_multi ? CatFolder
                                : (first ? CategoryOf(*first) : CatOther);
    const QColor typeCol = CatColor(s, headCat);
    const QRectF tile(x0 + padX, y0 + 20, 52, 52);
    {
        QColor tint = typeCol;
        tint.setAlpha(30);
        QColor edge = typeCol;
        edge.setAlpha(95);
        p.setPen(QPen(edge, 1));
        p.setBrush(tint);
        p.drawRoundedRect(tile, 15, 15);
        DrawTypeGlyph(p, tile, headCat, m_multi, typeCol);
    }

    const QFont fTitle = App::Get().UiFont(17, QFont::DemiBold);
    const QFont fSub = App::Get().UiFont(12, QFont::Normal);
    const qreal textX = tile.right() + 16;
    const qreal textW = qMax<qreal>(40, m_closeX.left() - 12 - textX);

    QString title, subtitle;
    if (m_multi) {
        title = Fmt(Tr(QStringLiteral("属性窗.已选择项目")), {QString::number(m_snap.totalCount)});
        QStringList parts;
        int foldersN = 0, filesN = 0;
        qlonglong totalSize = 0;
        for (const PropsItem& it : m_snap.items) {
            if (it.isDir || it.isDrive) ++foldersN; else ++filesN;
            if (!it.isDir && !it.isDrive && it.size > 0) totalSize += it.size;
        }
        if (filesN > 0) parts << Fmt(Tr(QStringLiteral("属性窗.文件计数")), {QString::number(filesN)});
        if (foldersN > 0) parts << Fmt(Tr(QStringLiteral("属性窗.文件夹计数")), {QString::number(foldersN)});
        if (totalSize > 0) parts << FormatBytes(totalSize);
        if (m_snap.truncated) parts << Fmt(Tr(QStringLiteral("属性窗.仅统计前")), {QString::number(m_snap.items.size())});
        subtitle = parts.join(QStringLiteral(" · "));
    } else if (first) {
        title = first->name.isEmpty() ? first->path : first->name;
        QStringList parts;
        parts << CatLabel(headCat);
        if (!first->isDir && !first->isDrive) parts << FormatBytes(first->size);
        if (first->hasMtime)
            parts << Fmt(Tr(QStringLiteral("属性窗.修改于")), {RelativeTime(first->mtimeMs)});
        if (!first->exists) parts << Tr(QStringLiteral("属性窗.不存在"));
        subtitle = parts.join(QStringLiteral(" · "));
    }
    DrawEllText(p, title, QRectF(textX, y0 + 20, textW, 26), fTitle, s.text, Qt::AlignLeft);
    if (!subtitle.isEmpty())
        DrawEllText(p, subtitle, QRectF(textX, y0 + 49, textW, 20), fSub, s.textDim, Qt::AlignLeft);

    /* 路径条：整条可点 = 复制路径；右端“复制路径”药丸 */
    {
        const bool hot = (m_hover == BtCopyPath) || (m_press == BtCopyPath);
        p.setPen(QPen(hot ? s.borderStrong : s.border, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(m_pathRow.adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);
    }
    {
        const QFont fPath = App::Get().UiFont(11.5, QFont::Normal);
        const QFontMetricsF fmPath(fPath);
        const QFont fPill = App::Get().UiFont(10.5, QFont::Medium);
        const QFontMetricsF fmPill(fPill);
        const qreal pillW = qCeil(fmPill.horizontalAdvance(copyPathT)) + 20;
        const QRectF pill(m_pathRow.right() - pillW - 5, m_pathRow.top() + 4,
                          pillW, m_pathRow.height() - 8);
        const bool hot = (m_hover == BtCopyPath) || (m_press == BtCopyPath);
        if (hot) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.accentSoft);
            p.drawRoundedRect(pill, 10, 10);
        }
        QString pathLine;
        if (m_multi) {
            QSet<QString> folders;
            for (const PropsItem& it : m_snap.items)
                if (!it.folder.isEmpty()) folders.insert(it.folder);
            if (folders.size() == 1) pathLine = *folders.constBegin();
            else if (folders.isEmpty()) pathLine = m_snap.allPaths.value(0);
            else pathLine = Fmt(Tr(QStringLiteral("属性窗.多个位置")), {QString::number(folders.size())});
        } else if (first) {
            pathLine = first->path;
        }
        const qreal pw = m_pathRow.width() - 12 - pillW - 14;
        const QString elided = fmPath.elidedText(pathLine, Qt::ElideMiddle, qMax<qreal>(10, pw));
        p.setFont(fPath);
        p.setPen(hot ? s.text : s.textDim);
        p.drawText(QRectF(m_pathRow.left() + 12, m_pathRow.top(), pw, m_pathRow.height()),
                   Qt::AlignLeft | Qt::AlignVCenter, elided);
        DrawAskLabel(p, copyPathT, pill, fPill, s.accent, Qt::AlignHCenter);
    }

    /* 关闭 ✕ */
    {
        const bool hot = (m_hover == BtCloseX);
        if (hot) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.panel2);
            p.drawRoundedRect(m_closeX.adjusted(0, 0, 0, 0), 8, 8);
        }
        p.setPen(QPen(hot ? s.text : s.textDim, 1.6, Qt::SolidLine, Qt::RoundCap));
        const QPointF c = m_closeX.center();
        p.drawLine(QPointF(c.x() - 4.5, c.y() - 4.5), QPointF(c.x() + 4.5, c.y() + 4.5));
        p.drawLine(QPointF(c.x() + 4.5, c.y() - 4.5), QPointF(c.x() - 4.5, c.y() + 4.5));
    }

    /* 头部分隔线 */
    p.setPen(QPen(s.border, 1));
    p.drawLine(QPointF(x0 + padX, y0 + kHeaderH + 0.5), QPointF(x0 + m_card.width() - padX, y0 + kHeaderH + 0.5));

    /* ---- 内容区（可滚动） ---- */
    const QFont fStatLabel = App::Get().UiFont(10.5, QFont::Medium);
    const QFont fStatVal = App::Get().UiFont(16.5, QFont::DemiBold);
    const QFont fStatSub = App::Get().UiFont(10.5, QFont::Normal);
    const QFont fSec = App::Get().UiFont(11.5, QFont::DemiBold);
    const QFont fLabel = App::Get().UiFont(11.5, QFont::Normal);
    const QFont fValue = App::Get().UiFont(12.5, QFont::Normal);
    const QFont fTiny = App::Get().UiFont(10.5, QFont::Normal);
    const QFont fChip = App::Get().UiFont(10.5, QFont::Medium);
    const QFont fDist = App::Get().UiFont(12, QFont::Medium);
    const QFont fList = App::Get().UiFont(12, QFont::Normal);

    p.save();
    p.setClipRect(m_bodyClip);
    p.translate(x0, y0 + kHeaderH + 14 - m_scroll);

    for (const StatCard& c : m_stats) {
        p.setPen(QPen(s.border, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(c.r.adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
        DrawEllText(p, c.label, QRectF(c.r.left() + 14, c.r.top() + 8, c.r.width() - 28, 14),
                    fStatLabel, s.textFaint, Qt::AlignLeft);
        DrawEllText(p, c.value, QRectF(c.r.left() + 14, c.r.top() + 23, c.r.width() - 28, 24),
                    fStatVal, s.text, Qt::AlignLeft);
        if (!c.sub.isEmpty())
            DrawEllText(p, c.sub, QRectF(c.r.left() + 14, c.r.top() + 46, c.r.width() - 28, 14),
                        fStatSub, s.textDim, Qt::AlignLeft);
    }

    for (const SectionHead& h : m_heads) {
        p.setPen(Qt::NoPen);
        p.setBrush(s.accent);
        p.drawRoundedRect(QRectF(h.x, h.y + 5, 3, 12), 1.5, 1.5);
        DrawEllText(p, h.title, QRectF(h.x + 10, h.y, 320, 22), fSec, s.textDim, Qt::AlignLeft);
    }

    auto ToneColor = [&s](int tone) -> QColor {
        switch (tone) {
        case 1: return s.textDim;
        case 2: return s.accent;
        case 3: return s.ok;
        case 4: return s.err;
        case 5: return s.textFaint;
        default: return s.text;
        }
    };
    for (const InfoRow& row : m_rows) {
        const qreal labelW = qMin<qreal>(74, row.r.width() * 0.38);
        DrawEllText(p, row.label, QRectF(row.r.left(), row.r.top(), labelW, row.r.height()),
                    fLabel, s.textFaint, Qt::AlignLeft);
        qreal tailW = 0;
        if (!row.tail.isEmpty()) {
            const QFontMetricsF fmTiny(fTiny);
            tailW = fmTiny.horizontalAdvance(row.tail) + 10;
            p.setFont(fTiny);
            p.setPen(s.textFaint);
            p.drawText(QRectF(row.r.right() - tailW, row.r.top(), tailW, row.r.height()),
                       Qt::AlignRight | Qt::AlignVCenter, row.tail);
        }
        const qreal valW = qMax<qreal>(10, row.r.width() - labelW - tailW);
        DrawEllText(p, row.value, QRectF(row.r.left() + labelW, row.r.top(), valW, row.r.height()),
                    fValue, ToneColor(row.tone), Qt::AlignLeft);
    }

    for (const Chip& chip : m_chips)
        DrawChip(p, chip.r, chip.text, chip.hot, fChip, s);

    for (const DistRow& row : m_dist) {
        const QColor col = row.cat < 0 ? s.textFaint : CatColor(s, row.cat);
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawEllipse(QPointF(row.r.left() + 4, row.r.top() + 11), 3.8, 3.8);
        const qreal sizeW = 64, countW = 38;
        const qreal rightSpace = sizeW + countW + 10;
        const qreal labelW = qMax<qreal>(20, row.r.width() - 18 - rightSpace);
        DrawEllText(p, row.label, QRectF(row.r.left() + 14, row.r.top(), labelW, 22),
                    fDist, s.text, Qt::AlignLeft);
        DrawEllText(p, row.count,
                    QRectF(row.r.right() - sizeW - countW, row.r.top(), countW, 22),
                    fTiny, s.textDim, Qt::AlignRight);
        if (!row.size.isEmpty())
            DrawEllText(p, row.size, QRectF(row.r.right() - sizeW, row.r.top(), sizeW, 22),
                        fTiny, s.textDim, Qt::AlignRight);
        p.setPen(Qt::NoPen);
        p.setBrush(s.border);
        p.drawRoundedRect(row.bar, 1.5, 1.5);
        const qreal fillW = qMax<qreal>(3, row.bar.width() * qBound<qreal>(0.03, row.frac, 1.0));
        QColor fill = col;
        fill.setAlpha(215);
        p.setBrush(fill);
        p.drawRoundedRect(QRectF(row.bar.left(), row.bar.top(), fillW, row.bar.height()), 1.5, 1.5);
    }

    for (const ListRow& row : m_list) {
        const QColor col = CatColor(s, row.cat);
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawEllipse(QPointF(row.r.left() + 4, row.r.top() + 14), 2.8, 2.8);
        const bool showMeta = row.r.width() >= 420;
        const qreal sizeW = row.size.isEmpty() ? 0 : 72;
        const qreal metaW = showMeta ? 118 : 0;
        const qreal nameW = qMax<qreal>(30, row.r.width() - 14 - sizeW - (metaW > 0 ? metaW + 10 : 0) - 12);
        DrawEllText(p, row.name, QRectF(row.r.left() + 14, row.r.top(), nameW, row.r.height()),
                    fList, s.text, Qt::AlignLeft);
        if (metaW > 0)
            DrawEllText(p, row.meta,
                        QRectF(row.r.right() - sizeW - 8 - metaW, row.r.top(), metaW, row.r.height()),
                        fTiny, s.textFaint, Qt::AlignRight);
        if (!row.size.isEmpty())
            DrawEllText(p, row.size,
                        QRectF(row.r.right() - sizeW, row.r.top(), sizeW, row.r.height()),
                        fTiny, s.textDim, Qt::AlignRight);
    }
    if (!m_moreText.isEmpty())
        DrawEllText(p, m_moreText, m_moreRect.adjusted(14, 0, 0, 0), fTiny, s.textFaint, Qt::AlignLeft);

    p.restore();

    /* 滚动条（内容超出时） */
    if (m_maxScroll > 0 && !m_sbTrack.isEmpty() && !m_sbThumb.isEmpty()) {
        p.setPen(Qt::NoPen);
        p.setBrush(s.border);
        p.drawRoundedRect(m_sbTrack, 2, 2);
        QColor th = m_sbDrag ? s.accent : s.borderStrong;
        p.setBrush(th);
        p.drawRoundedRect(m_sbThumb, 2, 2);
    }

    /* ---- 底部操作区 ---- */
    {
        const qreal fy = m_card.bottom() - kFooterH;
        p.setPen(QPen(s.border, 1));
        p.drawLine(QPointF(x0 + padX, fy + 0.5), QPointF(x0 + m_card.width() - padX, fy + 0.5));
    }
    const QFont fBtn = App::Get().UiFont(12, QFont::Medium);
    const QFontMetricsF fmBtn(fBtn);
    auto drawButton = [&](const QRectF& r, const QString& text, int id, int kind, bool gear) {
        /* kind: 0 主按钮(accent) / 1 次按钮 / 2 文字按钮 */
        const bool hot = (m_hover == id) || (m_focus == id);
        const bool down = (m_press == id && m_hover == id);
        QColor fill, edge, fg;
        if (kind == 0) {
            fill = down ? s.accent.darker(108) : (hot ? s.accent.lighter(112) : s.accent);
            edge = s.accent;
            fg = QColor(255, 255, 255);
        } else if (kind == 1) {
            fill = down ? s.panel2 : (hot ? s.rowHover : s.panel2);
            edge = hot ? s.borderStrong : s.border;
            fg = s.text;
        } else {
            fill = (hot || down) ? s.panel2 : QColor(0, 0, 0, 0);
            edge = hot ? s.border : QColor(0, 0, 0, 0);
            fg = hot ? s.text : s.textDim;
        }
        p.setPen(QPen(edge, 1));
        p.setBrush(fill);
        p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
        if (m_focus == id) {
            p.setPen(QPen(s.accent, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(r.adjusted(-3, -3, 3, 3), 10.5, 10.5);
        }
        if (gear) {
            const qreal tw = fmBtn.horizontalAdvance(text);
            const qreal total = 12 + 6 + tw;
            const qreal sx = r.center().x() - total / 2;
            DrawGearGlyph(p, QPointF(sx + 6, r.center().y()), 5.5, hot ? s.text : s.textDim);
            p.setFont(fBtn);
            p.setPen(fg);
            p.drawText(QRectF(sx + 18, r.top(), tw + 4, r.height()),
                       Qt::AlignLeft | Qt::AlignVCenter, text);
        } else {
            DrawAskLabel(p, text, r, fBtn, fg, Qt::AlignHCenter);
        }
    };
    drawButton(m_bCopyInfo, copyT, BtCopyInfo, 2, false);
    drawButton(m_bSysProps, sysT, BtSysProps, 1, true);
    drawButton(m_bClose, closeT, BtClose, 0, false);

    p.restore();
}

/* ==================== 命中 / 交互 ==================== */

int PropsCard::Hit(const QPointF& pt) const {
    if (!m_open) return BtNone;
    if (m_closeX.contains(pt)) return BtCloseX;
    if (m_pathRow.contains(pt)) return BtCopyPath;
    if (m_bCopyInfo.contains(pt)) return BtCopyInfo;
    if (m_bSysProps.contains(pt)) return BtSysProps;
    if (m_bClose.contains(pt)) return BtClose;
    return BtNone;
}

bool PropsCard::PressAt(const QPointF& pt) {
    if (!m_open) return false;
    if (m_maxScroll > 0 && !m_sbThumb.isEmpty() &&
        m_sbThumb.adjusted(-4, -2, 4, 2).contains(pt)) {
        m_sbDrag = true;
        m_sbGrab = pt.y() - m_sbThumb.top();
        m_press = BtNone;
        return true;
    }
    if (m_maxScroll > 0 && !m_sbTrack.isEmpty() &&
        m_sbTrack.adjusted(-4, 0, 4, 0).contains(pt)) {
        const qreal page = qMax<qreal>(48, m_sbTrack.height() * 0.82);
        m_scroll += (pt.y() < m_sbThumb.top()) ? -page : page;
        ClampScroll();
        UpdateScrollGeom();
        m_press = BtNone;
        return true;
    }
    m_press = Hit(pt);
    return true;
}

bool PropsCard::ReleaseAt(const QPointF& pt, Action* action) {
    if (action) *action = Action::None;
    if (!m_open) return false;
    if (m_sbDrag) {
        m_sbDrag = false;
        m_press = BtNone;
        return true;
    }
    const int pressed = m_press;
    m_press = BtNone;
    const int b = Hit(pt);
    if (pressed != BtNone && pressed == b) {
        switch (pressed) {
        case BtCloseX:
        case BtClose: if (action) *action = Action::Close; break;
        case BtCopyPath: if (action) *action = Action::CopyPath; break;
        case BtCopyInfo: if (action) *action = Action::CopyInfo; break;
        case BtSysProps: if (action) *action = Action::SystemProps; break;
        default: break;
        }
        return true;
    }
    if (pressed == BtNone && !m_card.contains(pt)) {
        if (action) *action = Action::Close;
        return true;
    }
    return true;
}

bool PropsCard::MoveTo(const QPointF& pt) {
    if (!m_open) return false;
    if (m_sbDrag) {
        const qreal trackH = m_sbTrack.height() - m_sbThumb.height();
        if (trackH > 0.5) {
            m_scroll = qBound<qreal>(0, (pt.y() - m_sbGrab - m_sbTrack.top()) / trackH * m_maxScroll,
                                     m_maxScroll);
            UpdateScrollGeom();
            return true;
        }
        return false;
    }
    const int hv = Hit(pt);
    if (hv != m_hover) {
        m_hover = hv;
        return true;
    }
    return false;
}

bool PropsCard::HandAt(const QPointF& pt) const {
    if (!m_open) return false;
    if (m_sbDrag) return true;
    if (Hit(pt) != BtNone) return true;
    if (m_maxScroll > 0 && !m_sbTrack.isEmpty() &&
        m_sbTrack.adjusted(-4, -2, 4, 2).contains(pt)) return true;
    return false;
}

bool PropsCard::WheelAt(const QPointF& pt, qreal angleDeltaY) {
    if (!m_open || m_maxScroll <= 0) return false;
    if (!m_card.contains(pt)) return false;
    if (qFuzzyIsNull(angleDeltaY)) return false;
    const qreal steps = qBound<qreal>(0.25, qAbs(angleDeltaY) / 120.0, 6.0);
    m_scroll += (angleDeltaY > 0 ? -1 : 1) * 56 * steps;
    ClampScroll();
    UpdateScrollGeom();
    return true;
}

PropsCard::Action PropsCard::Key(QKeyEvent* ev) {
    if (!m_open || !ev) return Action::None;
    const int key = ev->key();
    const bool shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
    const bool ctrl = (ev->modifiers() & Qt::ControlModifier) != 0;
    if (key == Qt::Key_Escape) return Action::Close;
    if (key == Qt::Key_Tab || key == Qt::Key_Backtab) {
        static const int kOrder[] = {BtCopyInfo, BtSysProps, BtClose};
        int idx = -1;
        for (int i = 0; i < 3; ++i) if (kOrder[i] == m_focus) idx = i;
        const int dir = (key == Qt::Key_Backtab || shift) ? -1 : 1;
        int next = idx < 0 ? (dir > 0 ? 0 : 2) : (idx + dir + 3) % 3;
        m_focus = kOrder[next];
        return Action::None;
    }
    if (key == Qt::Key_Left || key == Qt::Key_Right) {
        static const int kOrder[] = {BtCopyInfo, BtSysProps, BtClose};
        int idx = 0;
        for (int i = 0; i < 3; ++i) if (kOrder[i] == m_focus) idx = i;
        if (m_focus == 0) idx = (key == Qt::Key_Right) ? 0 : 2;
        else idx = (idx + (key == Qt::Key_Right ? 1 : -1) + 3) % 3;
        m_focus = kOrder[idx];
        return Action::None;
    }
    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        if (m_focus == BtSysProps) return Action::SystemProps;
        if (m_focus == BtCopyInfo) return Action::CopyInfo;
        if (m_focus == BtCloseX || m_focus == BtClose) return Action::Close;
        return Action::Close;
    }
    if (key == Qt::Key_Space) {
        if (m_focus == BtSysProps) return Action::SystemProps;
        if (m_focus == BtCopyInfo) return Action::CopyInfo;
        if (m_focus == BtCloseX || m_focus == BtClose) return Action::Close;
        return Action::None;
    }
    if (ctrl && key == Qt::Key_C) return Action::CopyInfo;
    if (m_maxScroll > 0) {
        const qreal page = qMax<qreal>(48, m_bodyClip.height() * 0.82);
        qreal delta = 0;
        if (key == Qt::Key_Down) delta = 44;
        else if (key == Qt::Key_Up) delta = -44;
        else if (key == Qt::Key_PageDown) delta = page;
        else if (key == Qt::Key_PageUp) delta = -page;
        else if (key == Qt::Key_Home) delta = -m_maxScroll;
        else if (key == Qt::Key_End) delta = m_maxScroll;
        if (!qFuzzyIsNull(delta)) {
            m_scroll += delta;
            ClampScroll();
            UpdateScrollGeom();
        }
    }
    return Action::None;
}

/* ==================== 复制信息文本 ==================== */

QString PropsCard::PlainText() const {
    QStringList lines;
    if (m_snap.items.isEmpty()) return QString();
    if (!m_multi) {
        const PropsItem& it = m_snap.items.first();
        const int cat = CategoryOf(it);
        auto add = [&lines](const QString& key, const QString& value) {
            if (value.isEmpty()) return;
            lines << Tr(key) + QStringLiteral(": ") + value;
        };
        add(QStringLiteral("列.名称"), it.name);
        add(QStringLiteral("搜索框.维度路径"), it.path);
        add(QStringLiteral("属性窗.类型"), TypeLine(cat, it.name));
        if (!it.isDir && !it.isDrive)
            add(QStringLiteral("属性窗.大小"), FormatBytes(it.size) + QStringLiteral(" (") +
                Thousands(it.size) + QLatin1Char(' ') + Tr(QStringLiteral("属性窗.字节")) +
                QLatin1Char(')'));
        if (it.hasMtime)
            add(QStringLiteral("属性窗.修改时间"), ExactTime(it.mtimeMs) + QStringLiteral(" (") +
                RelativeTime(it.mtimeMs) + QLatin1Char(')'));
        if (it.hasCtime)
            add(QStringLiteral("属性窗.创建时间"), ExactTime(it.ctimeMs) + QStringLiteral(" (") +
                RelativeTime(it.ctimeMs) + QLatin1Char(')'));
        if (it.hasAtime)
            add(QStringLiteral("属性窗.访问时间"), ExactTime(it.atimeMs) + QStringLiteral(" (") +
                RelativeTime(it.atimeMs) + QLatin1Char(')'));
        const QVector<QPair<QString, bool>> chips = AttrChipsOf(it);
        QStringList attrNames;
        for (const auto& c : chips) attrNames << c.first;
        add(QStringLiteral("属性窗.文件属性"), attrNames.join(QStringLiteral(" · ")));
        if (it.rating > 0) add(QStringLiteral("属性窗.索引评分"), QString::number(it.rating));
        if (!it.alias.isEmpty()) add(QStringLiteral("属性窗.别名"), it.alias);
        if (it.fileId >= 0) add(QStringLiteral("属性窗.索引编号"),
                                 QLatin1Char('#') + QString::number(it.fileId));
        return lines.join(QLatin1Char('\n'));
    }
    const QVector<PropsItem>& items = m_snap.items;
    lines << Fmt(Tr(QStringLiteral("属性窗.已选择项目")), {QString::number(m_snap.totalCount)});
    QSet<QString> folders;
    qlonglong totalSize = 0;
    int fileCount = 0, folderCount = 0;
    for (const PropsItem& it : items) {
        if (it.isDir || it.isDrive) ++folderCount; else ++fileCount;
        if (!it.isDir && !it.isDrive && it.size > 0) totalSize += it.size;
        if (!it.folder.isEmpty()) folders.insert(it.folder);
    }
    if (folders.size() == 1)
        lines << Tr(QStringLiteral("属性窗.所在位置")) + QStringLiteral(": ") + *folders.constBegin();
    else if (folders.size() > 1)
        lines << Tr(QStringLiteral("属性窗.所在位置")) + QStringLiteral(": ") +
                     Fmt(Tr(QStringLiteral("属性窗.多个位置")), {QString::number(folders.size())});
    if (totalSize > 0)
        lines << Tr(QStringLiteral("属性窗.总大小")) + QStringLiteral(": ") +
                     FormatBytes(totalSize) + QStringLiteral(" (") + Thousands(totalSize) +
                     QLatin1Char(' ') + Tr(QStringLiteral("属性窗.字节")) + QLatin1Char(')');
    lines << Tr(QStringLiteral("属性窗.项目数量")) + QStringLiteral(": ") +
                 QString::number(m_snap.totalCount) + QStringLiteral(" (") +
                 Fmt(Tr(QStringLiteral("属性窗.文件计数")), {QString::number(fileCount)}) +
                 QStringLiteral(" · ") +
                 Fmt(Tr(QStringLiteral("属性窗.文件夹计数")), {QString::number(folderCount)}) +
                 QLatin1Char(')');
    lines << QString();
    const int showN = qMin(items.size(), 50);
    for (int i = 0; i < showN; ++i) {
        const PropsItem& it = items.at(i);
        QString line = QStringLiteral("  ") + (it.name.isEmpty() ? it.path : it.name);
        line += QStringLiteral("  [") + TypeLine(CategoryOf(it), it.name) + QStringLiteral("]");
        if (!it.isDir && !it.isDrive) line += QStringLiteral("  ") + FormatBytes(it.size);
        if (!it.exists) line += QStringLiteral("  ") + Tr(QStringLiteral("属性窗.不存在"));
        lines << line;
    }
    if (m_snap.totalCount > showN)
        lines << QStringLiteral("  ") +
                     Fmt(Tr(QStringLiteral("属性窗.还有更多")), {QString::number(m_snap.totalCount - showN)});
    return lines.join(QLatin1Char('\n'));
}

} // namespace xjs
