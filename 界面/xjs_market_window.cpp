#include "xjs_market_window.h"
#include "xjs_path.h"
#include "xjs_menu.h"

#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#endif

#include <QApplication>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFontMetrics>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QHash>
#include <QSet>
#include <QKeySequence>
#include <QLineEdit>
#include <QIntValidator>
#include <QLinearGradient>
#include <QMessageBox>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScreen>
#include <QShowEvent>
#include <QStringList>
#include <QTextLayout>
#include <QTextOption>
#include <QTimer>
#include <QUrl>
#include <QWheelEvent>

#include <algorithm>

#include "xjs_app.h"
#include "xjs_config.h"
#include "xjs_crash.h"
#include "xjs_i18n.h"
#include "xjs_market_plugin_source.h"
#include "xjs_market_service.h"
#include "xjs_skin.h"

namespace xjs {

namespace {

XjsMarketWindow* s_market = nullptr;
MarketPluginSource* g_pluginSource = nullptr;

constexpr int kRailMin = 260;
constexpr int kRailMax = 300;
constexpr int kContentTop = 160;
constexpr int kCardHeader = 64;
constexpr int kRowH = 78;
constexpr int kFeaturedRowH = 58;
constexpr int kSide = 24;
constexpr qreal kIntroImageMaxH = 560;
constexpr qreal kIntroImagePortraitMaxH = 640;

/* 介绍正文只做最轻量的行内清理：粗体标记 / 行内代码 / 链接只保留可读文字，
   图片、标题、列表由 BuildIntroBlocks 按块排版。 */
QString IntroPlainText(const QString& raw) {
    static const QRegularExpression linkRe(QStringLiteral("\\[([^\\]]+)\\]\\([^)]+\\)"));
    static const QRegularExpression boldRe(QStringLiteral("\\*\\*([^*]+)\\*\\*"));
    QString s = raw;
    s.replace(linkRe, QStringLiteral("\\1"));
    s.replace(boldRe, QStringLiteral("\\1"));
    s.remove(QStringLiteral("**"));
    s.remove(QLatin1Char('`'));
    return s;
}
constexpr int kCardRadius = 8;
constexpr int kNavRowH = 34;    /* 分类导航行高：9 个用户分类在最小窗高下也能完整放下 */
constexpr int kNavStep = 34;

QString InstallButtonText(bool installing, const QString& phase, int percent, bool update) {
    if (!installing) return update ? QStringLiteral("更新") : QStringLiteral("安装");
    if (phase == QLatin1String("download")) {
        return percent >= 0 ? QStringLiteral("下载 %1%").arg(percent) : QStringLiteral("下载中…");
    }
    if (phase == QLatin1String("verify")) return QStringLiteral("校验中…");
    if (phase == QLatin1String("extract")) {
        return percent >= 0 ? QStringLiteral("解压 %1%").arg(percent) : QStringLiteral("解压中…");
    }
    return update ? QStringLiteral("更新中…") : QStringLiteral("安装中…");
}

/* 面向普通用户的错误文案：原始系统错误含本机路径/错误码，只在内部保留，界面给可理解的原因和建议。 */
QString FriendlyPluginError(const QString& raw) {
    if (raw.isEmpty()) return QString();
    const QString low = raw.toLower();
    if (low.contains(QStringLiteral("cannot load library")) ||
        low.contains(QStringLiteral("不是有效的 win32")) ||
        low.contains(QStringLiteral("找不到指定的模块")) ||
        low.contains(QStringLiteral("specified module could not be found")) ||
        low.contains(QStringLiteral("image format")) ||
        low.contains(QStringLiteral("dll")))
        return QStringLiteral("插件文件损坏、缺少组件或与当前系统不兼容，建议卸载后重新安装。");
    return QStringLiteral("插件加载异常，可以尝试先关闭再启用；仍然失败请卸载后重新安装。");
}

// 插件版本号口径与服务端一致：1~4 段无符号整数（容忍前缀 v）。解析失败返回空。
QVector<int> ParsePluginVersion(const QString& raw) {
    QString s = raw.trimmed();
    if (s.startsWith(QLatin1Char('v'), Qt::CaseInsensitive)) s = s.mid(1);
    if (s.isEmpty()) return {};
    const QStringList parts = s.split(QLatin1Char('.'));
    if (parts.isEmpty() || parts.size() > 4) return {};
    QVector<int> out;
    out.reserve(4);
    for (const QString& part : parts) {
        if (part.isEmpty() || part.size() > 9) return {};
        for (const QChar ch : part) {
            if (ch < QLatin1Char('0') || ch > QLatin1Char('9')) return {};
        }
        out.append(part.toInt());
    }
    while (out.size() < 4) out.append(0);
    return out;
}

// 商城版本是否比本机（清单）版本更新；两者都按 1~4 段数值比较，缺段按 0。
bool IsNewerPluginVersion(const QString& remoteRaw, const QString& localRaw) {
    const QVector<int> remote = ParsePluginVersion(remoteRaw);
    if (remote.isEmpty()) return false;
    const QVector<int> local = ParsePluginVersion(localRaw);
    if (local.isEmpty()) return true;   // 本机版本读不出数值时按“可更新到最新”处理
    for (int i = 0; i < 4; ++i) {
        if (remote.at(i) != local.at(i)) return remote.at(i) > local.at(i);
    }
    return false;
}

struct UiPalette {
    bool dark = true;
    QColor bgTop;
    QColor bgBottom;
    QColor rail;
    QColor card;
    QColor cardHover;
    QColor stroke;
    QColor strokeStrong;
    QColor text;
    QColor dim;
    QColor faint;
    QColor accent;
    QColor accent2;
    QColor accentSoft;
    QColor onAccent;
    QColor ok;
    QColor okSoft;
    QColor warn;
    QColor warnSoft;
    QColor err;
    QColor errSoft;
};

int MarketProbeKey(const QString& name) {
    const QString n = name.trimmed();
    if (n.isEmpty()) return 0;
    if (n.compare(QStringLiteral("Return"), Qt::CaseInsensitive) == 0 ||
        n.compare(QStringLiteral("Enter"), Qt::CaseInsensitive) == 0 ||
        n == QStringLiteral("回车")) return Qt::Key_Return;
    if (n.compare(QStringLiteral("Escape"), Qt::CaseInsensitive) == 0 ||
        n.compare(QStringLiteral("Esc"), Qt::CaseInsensitive) == 0 ||
        n == QStringLiteral("退出")) return Qt::Key_Escape;
    if (n.compare(QStringLiteral("Backspace"), Qt::CaseInsensitive) == 0 ||
        n == QStringLiteral("退格")) return Qt::Key_Backspace;
    if (n.compare(QStringLiteral("Delete"), Qt::CaseInsensitive) == 0 ||
        n == QStringLiteral("删除")) return Qt::Key_Delete;
    if (n.compare(QStringLiteral("Tab"), Qt::CaseInsensitive) == 0) return Qt::Key_Tab;
    if (n.compare(QStringLiteral("Space"), Qt::CaseInsensitive) == 0 ||
        n == QStringLiteral("空格")) return Qt::Key_Space;
    if (n.compare(QStringLiteral("Left"), Qt::CaseInsensitive) == 0 ||
        n == QStringLiteral("左")) return Qt::Key_Left;
    if (n.compare(QStringLiteral("Right"), Qt::CaseInsensitive) == 0 ||
        n == QStringLiteral("右")) return Qt::Key_Right;
    if (n.compare(QStringLiteral("Up"), Qt::CaseInsensitive) == 0 ||
        n == QStringLiteral("上")) return Qt::Key_Up;
    if (n.compare(QStringLiteral("Down"), Qt::CaseInsensitive) == 0 ||
        n == QStringLiteral("下")) return Qt::Key_Down;
    if (n.compare(QStringLiteral("Home"), Qt::CaseInsensitive) == 0) return Qt::Key_Home;
    if (n.compare(QStringLiteral("End"), Qt::CaseInsensitive) == 0) return Qt::Key_End;
    if (n.compare(QStringLiteral("PageUp"), Qt::CaseInsensitive) == 0) return Qt::Key_PageUp;
    if (n.compare(QStringLiteral("PageDown"), Qt::CaseInsensitive) == 0) return Qt::Key_PageDown;
    if (n.compare(QStringLiteral("BrowserBack"), Qt::CaseInsensitive) == 0 ||
        n == QStringLiteral("后退")) return Qt::Key_Back;
    if (n.compare(QStringLiteral("BrowserForward"), Qt::CaseInsensitive) == 0 ||
        n == QStringLiteral("前进")) return Qt::Key_Forward;
    if (n.size() >= 2 && (n.at(0) == QLatin1Char('F') || n.at(0) == QLatin1Char('f'))) {
        bool ok = false;
        const int num = n.mid(1).toInt(&ok);
        if (ok && num >= 1 && num <= 12) return Qt::Key_F1 + num - 1;
    }
    if (n.size() == 1) return n.at(0).toUpper().unicode();
    return 0;
}

UiPalette Palette() {
    const Skin& s = App::Get().skin;
    const qreal lum = s.bg1.isValid()
                          ? 0.2126 * s.bg1.red() + 0.7152 * s.bg1.green() + 0.0722 * s.bg1.blue()
                          : 31.0;
    UiPalette p;
    p.dark = lum < 128.0;
    if (p.dark) {
        p.bgTop = QColor(32, 32, 32);
        p.bgBottom = QColor(24, 24, 24);
        p.rail = QColor(28, 28, 28);
        p.card = QColor(43, 43, 43);
        p.cardHover = QColor(52, 52, 52);
        p.stroke = QColor(58, 58, 58);
        p.strokeStrong = QColor(78, 78, 78);
        p.text = QColor(255, 255, 255);
        p.dim = QColor(190, 190, 190);
        p.faint = QColor(138, 138, 138);
    } else {
        p.bgTop = QColor(243, 243, 243);
        p.bgBottom = QColor(236, 236, 236);
        p.rail = QColor(235, 235, 235);
        p.card = QColor(255, 255, 255);
        p.cardHover = QColor(246, 246, 246);
        p.stroke = QColor(225, 225, 225);
        p.strokeStrong = QColor(198, 198, 198);
        p.text = QColor(26, 26, 26);
        p.dim = QColor(92, 92, 92);
        p.faint = QColor(132, 132, 132);
    }
    p.accent = s.accent.isValid() ? s.accent : QColor(0, 120, 212);
    p.accent.setAlpha(255);
    p.accent2 = s.accent2.isValid() ? s.accent2 : p.accent.lighter(125);
    p.accent2.setAlpha(255);
    p.accentSoft = p.accent;
    p.accentSoft.setAlpha(p.dark ? 40 : 28);
    p.onAccent = p.accent.lightness() > 172 ? QColor(16, 16, 16) : QColor(255, 255, 255);
    p.ok = s.ok.isValid() ? s.ok : QColor(82, 196, 26);
    p.okSoft = p.ok;
    p.okSoft.setAlpha(36);
    p.warn = s.warn.isValid() ? s.warn : QColor(230, 160, 40);
    p.warnSoft = p.warn;
    p.warnSoft.setAlpha(36);
    p.err = s.err.isValid() ? s.err : QColor(232, 80, 80);
    p.errSoft = p.err;
    p.errSoft.setAlpha(36);
    return p;
}

QColor WithAlpha(QColor c, int a) {
    c.setAlpha(a);
    return c;
}

QFont FontOf(const QFont& base, int px, QFont::Weight weight = QFont::Normal) {
    QFont f = base;
    f.setPixelSize(px);
    f.setWeight(weight);
    return f;
}

QString ElideText(const QString& text, const QFont& font, int width) {
    if (width <= 0) return QString();
    return QFontMetrics(font).elidedText(text, Qt::ElideRight, qMax(1, width));
}

bool CfgIsOn(const QString& v) {
    return v == QLatin1String("1") || v.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0;
}

QString CfgOptionLabel(const QJsonArray& opts, const QString& raw) {
    for (const QJsonValue& v : opts) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("值")).toVariant().toString() == raw)
            return o.value(QStringLiteral("标签")).toString(raw);
    }
    return raw;
}

void DrawElided(QPainter& p, const QRectF& r, const QString& text, const QFont& font,
                const QColor& color, int flags = Qt::AlignLeft | Qt::AlignVCenter) {
    p.setFont(font);
    p.setPen(color);
    p.drawText(r, flags, ElideText(text, font, int(r.width())));
}

QPainterPath Rounded(const QRectF& r, qreal radius) {
    QPainterPath path;
    path.addRoundedRect(r, radius, radius);
    return path;
}

void DrawSquares(QPainter& p, const QRectF& r, const QColor& color, qreal radius = 2.0) {
    const qreal gap = qMax<qreal>(2.0, r.width() / 12.0);
    const qreal cell = (r.width() - gap) / 2.0;
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    for (int row = 0; row < 2; ++row) {
        for (int col = 0; col < 2; ++col) {
            const QRectF cellRect(r.left() + col * (cell + gap), r.top() + row * (cell + gap),
                                  cell, cell);
            p.drawRoundedRect(cellRect, radius, radius);
        }
    }
}

void DrawSearchGlyph(QPainter& p, const QPointF& c, const QColor& color) {
    p.setPen(QPen(color, 1.4));
    p.setBrush(Qt::NoBrush);
    const qreal rad = 6.0;
    p.drawEllipse(QRectF(c.x() - rad, c.y() - rad, rad * 2, rad * 2));
    p.drawLine(QPointF(c.x() + rad - 0.8, c.y() + rad - 0.8),
               QPointF(c.x() + rad + 4.0, c.y() + rad + 4.0));
}

void DrawChevron(QPainter& p, const QPointF& c, const QColor& color, qreal size = 10.0) {
    p.setPen(QPen(color, 1.4));
    p.setBrush(Qt::NoBrush);
    p.drawLine(QPointF(c.x() - size * 0.5, c.y() - size * 0.28),
               QPointF(c.x(), c.y() + size * 0.24));
    p.drawLine(QPointF(c.x(), c.y() + size * 0.24),
               QPointF(c.x() + size * 0.5, c.y() - size * 0.28));
}

void DrawRightChevron(QPainter& p, const QPointF& c, const QColor& color, qreal size = 9.0) {
    p.setPen(QPen(color, 1.4));
    p.setBrush(Qt::NoBrush);
    p.drawLine(QPointF(c.x() - size * 0.28, c.y() - size * 0.5),
               QPointF(c.x() + size * 0.24, c.y()));
    p.drawLine(QPointF(c.x() + size * 0.24, c.y()),
               QPointF(c.x() - size * 0.28, c.y() + size * 0.5));
}

void DrawFoldMark(QPainter& p, const QPointF& c, bool folded, const QColor& color, qreal size = 9.0) {
    p.setPen(QPen(color, 1.4));
    p.setBrush(Qt::NoBrush);
    if (folded) {   /* 收起 = 指向右 */
        p.drawLine(QPointF(c.x() - size * 0.2, c.y() - size * 0.5),
                   QPointF(c.x() + size * 0.3, c.y()));
        p.drawLine(QPointF(c.x() + size * 0.3, c.y()),
                   QPointF(c.x() - size * 0.2, c.y() + size * 0.5));
    } else {        /* 展开 = 指向下 */
        p.drawLine(QPointF(c.x() - size * 0.5, c.y() - size * 0.25),
                   QPointF(c.x(), c.y() + size * 0.3));
        p.drawLine(QPointF(c.x(), c.y() + size * 0.3),
                   QPointF(c.x() + size * 0.5, c.y() - size * 0.25));
    }
}

qreal SliderThumbX(const QRectF& track, int v, int mn, int mx) {
    if (mx <= mn) return track.left();
    const qreal pad = 7;
    const qreal k = qBound<qreal>(0, qreal(v - mn) / qreal(mx - mn), 1);
    return track.left() + pad + (track.width() - pad * 2) * k;
}

int SliderValueAt(const QRectF& track, qreal x, int mn, int mx, int step) {
    if (track.width() <= 16 || mx <= mn) return mn;
    const qreal pad = 7;
    qreal k = (x - track.left() - pad) / (track.width() - pad * 2);
    k = qBound<qreal>(0, k, 1);
    int v = mn + int(k * (mx - mn) + 0.5);
    if (step > 1) {
        const int off = v - mn;
        v = mn + ((off + step / 2) / step) * step;
        if (v > mx) v = mx - ((v - mx) % step);
    }
    if (v < mn) v = mn;
    if (v > mx) v = mx;
    return v;
}

void DrawCloseGlyph(QPainter& p, const QPointF& c, const QColor& color, qreal size = 8.0) {
    p.setPen(QPen(color, 1.4));
    p.drawLine(QPointF(c.x() - size * 0.5, c.y() - size * 0.5),
               QPointF(c.x() + size * 0.5, c.y() + size * 0.5));
    p.drawLine(QPointF(c.x() + size * 0.5, c.y() - size * 0.5),
               QPointF(c.x() - size * 0.5, c.y() + size * 0.5));
}

void DrawBackGlyph(QPainter& p, const QPointF& c, const QColor& color) {
    p.setPen(QPen(color, 1.6));
    p.drawLine(QPointF(c.x() - 4, c.y()), QPointF(c.x() + 6, c.y()));
    p.drawLine(QPointF(c.x() + 5, c.y() - 6), QPointF(c.x() - 4, c.y()));
    p.drawLine(QPointF(c.x() - 4, c.y()), QPointF(c.x() + 5, c.y() + 6));
}

void DrawFolderGlyph(QPainter& p, const QRectF& r, const QColor& color) {
    p.setPen(QPen(color, 1.25));
    p.setBrush(Qt::NoBrush);
    QPainterPath path;
    path.moveTo(r.left(), r.top() + r.height() * 0.32);
    path.lineTo(r.left() + r.width() * 0.34, r.top() + r.height() * 0.32);
    path.lineTo(r.left() + r.width() * 0.42, r.top() + r.height() * 0.22);
    path.lineTo(r.right(), r.top() + r.height() * 0.22);
    path.lineTo(r.right(), r.bottom() - 1);
    path.lineTo(r.left(), r.bottom() - 1);
    path.closeSubpath();
    p.drawPath(path);
    p.drawLine(QPointF(r.left(), r.top() + r.height() * 0.38),
               QPointF(r.right(), r.top() + r.height() * 0.38));
}

void DrawIcon(QPainter& p, const QRectF& r, int kind, const QColor& color) {
    p.setPen(QPen(color, 1.35));
    p.setBrush(Qt::NoBrush);
    const QRectF i = r.adjusted(1, 1, -1, -1);
    switch (kind) {
    case 0: // 四格
        DrawSquares(p, i.adjusted(1, 1, -1, -1), color, 1.5);
        break;
    case 1: { // 勾选
        p.drawEllipse(i);
        p.drawLine(QPointF(i.left() + i.width() * 0.25, i.top() + i.height() * 0.52),
                   QPointF(i.left() + i.width() * 0.43, i.top() + i.height() * 0.70));
        p.drawLine(QPointF(i.left() + i.width() * 0.43, i.top() + i.height() * 0.70),
                   QPointF(i.left() + i.width() * 0.76, i.top() + i.height() * 0.30));
        break;
    }
    case 2: // 停用
        p.drawEllipse(i);
        p.drawLine(QPointF(i.left() + i.width() * 0.22, i.top() + i.height() * 0.28),
                   QPointF(i.left() + i.width() * 0.78, i.top() + i.height() * 0.72));
        break;
    case 3: { // 库型
        QPainterPath path;
        path.addRoundedRect(i.adjusted(0, 2, 0, -2), 3, 3);
        p.drawPath(path);
        p.drawLine(QPointF(i.left() + 3, i.top() + i.height() * 0.52),
                   QPointF(i.right() - 3, i.top() + i.height() * 0.52));
        break;
    }
    case 4: { // 应用型
        p.drawRoundedRect(i.adjusted(0, 1, 0, -1), 3, 3);
        p.drawLine(QPointF(i.left(), i.top() + 4), QPointF(i.right(), i.top() + 4));
        p.setBrush(color);
        p.drawEllipse(QPointF(i.left() + 4, i.top() + 2.4), 1, 1);
        break;
    }
    case 5: { // 警告
        QPainterPath path;
        path.moveTo(i.center().x(), i.top());
        path.lineTo(i.right(), i.bottom());
        path.lineTo(i.left(), i.bottom());
        path.closeSubpath();
        p.drawPath(path);
        p.drawLine(QPointF(i.center().x(), i.top() + 4),
                   QPointF(i.center().x(), i.top() + i.height() * 0.56));
        p.setBrush(color);
        p.drawEllipse(QPointF(i.center().x(), i.bottom() - 3), 1.1, 1.1);
        break;
    }
    case 6: // 文件夹
        DrawFolderGlyph(p, i, color);
        break;
    case 7: // 搜索
        DrawSearchGlyph(p, i.center(), color);
        break;
    case 8: // 信息
        p.drawEllipse(i);
        p.drawLine(QPointF(i.center().x(), i.top() + i.height() * 0.42),
                   QPointF(i.center().x(), i.bottom() - i.height() * 0.18));
        p.setBrush(color);
        p.drawEllipse(QPointF(i.center().x(), i.top() + i.height() * 0.28), 1.2, 1.2);
        break;
    default:
        break;
    }
}

QString CountText(int n, const QString& unit = QStringLiteral("个")) {
    return QStringLiteral("%1 %2").arg(n).arg(unit);
}

} // namespace

void SetMarketPluginSource(MarketPluginSource* source) {
    g_pluginSource = source;
}

XjsMarketWindow::XjsMarketWindow(QWidget* owner, bool topmost)
    : QWidget(owner, Qt::Window) {
    setWindowTitle(Tr(QStringLiteral("应用.商城窗口标题")));
    setMinimumSize(940, 640);
    resize(1180, 820);
    setAttribute(Qt::WA_DeleteOnClose);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    if (topmost) setWindowFlag(Qt::WindowStaysOnTopHint, true);

    m_search = new QLineEdit(this);
    m_search->setFrame(false);
    m_search->setClearButtonEnabled(false);
    m_search->setAttribute(Qt::WA_MacShowFocusRect, false);
    m_search->setPlaceholderText(QStringLiteral("搜索插件、功能或作者"));
    m_search->installEventFilter(this);
    connect(m_search, &QLineEdit::textChanged, this, [this](const QString& text) {
        m_searchText = text.trimmed();
        // 搜索是全局的：从“未启用”等分类里直接输入关键词时，
        // 分类筛选会把真正命中的插件挡在外面，先回到全部插件。
        if (!m_searchText.isEmpty() && m_cat != CatAll) m_cat = CatAll;
        m_scroll = 0;
        RebuildView();
        Layout();
        update();
    });

    m_noticeTimer = new QTimer(this);
    m_noticeTimer->setSingleShot(true);
    connect(m_noticeTimer, &QTimer::timeout, this, [this] {
        m_notice.clear();
        m_noticeErr = false;
        update();
    });

    connect(this, &QObject::destroyed, this, [this] {
        if (s_market == this) s_market = nullptr;
    });

    PluginMarketService& market = PluginMarketService::Instance();
    connect(&market, &PluginMarketService::catalogChanged, this, [this] {
        Reload();
    });
    connect(&market, &PluginMarketService::installProgress, this,
            [this](const QString& id, const QString& phase, int percent, qint64, qint64) {
        for (Item& it : m_all) {
            if (it.id != id) continue;
            if (!it.remote && !it.updateAvailable && !it.installing) continue;
            it.installing = true;
            it.installPhase = phase;
            it.installPercent = percent;
            update();
            return;
        }
    });
    connect(&market, &PluginMarketService::installFinished, this,
            [this](const QString& id, bool ok, const QString& error) {
        QString name = id;
        bool wasUpdate = false;
        QString targetVer;
        for (const Item& it : m_all) {
            if (it.id != id) continue;
            name = it.name;
            wasUpdate = !it.remote;
            targetVer = it.updateVersion;
            break;
        }
        if (ok) {
            if (wasUpdate) {
                Notice(targetVer.isEmpty()
                           ? QStringLiteral("已更新“%1”").arg(name)
                           : QStringLiteral("已更新“%1”至 v%2").arg(name, targetVer),
                       false);
            } else {
                Notice(QStringLiteral("已安装“%1”").arg(name), false);
            }
        } else {
            Notice((wasUpdate ? QStringLiteral("更新失败：") : QStringLiteral("安装失败：")) +
                       error,
                   true);
        }
    });

    Reload();
    UpdateSearchStyle();
    SyncCaptionTheme();
}

XjsMarketWindow* XjsMarketWindow::Open(QWidget* owner, bool topmost, const QString& detailId,
                                      QString* err) {
    CrashSetPhase("market.open");
    if (!owner) {
        if (err) *err = QStringLiteral("没有宿主窗口");
        return nullptr;
    }
    if (!detailId.isEmpty()) {
        const QJsonObject st = g_pluginSource
            ? g_pluginSource->StateJson(detailId) : QJsonObject();
        bool exists = st.value(QStringLiteral("存在")).toBool();
        if (!exists) {
            for (const MarketPlugin& p : PluginMarketService::Instance().Catalog()) {
                if (p.id == detailId) { exists = true; break; }
            }
        }
        const QString marketStatus = PluginMarketService::Instance().Status();
        const bool waitingCatalog = marketStatus.isEmpty() ||
                                    marketStatus == QLatin1String("idle") ||
                                    marketStatus == QLatin1String("loading");
        if (!exists && !waitingCatalog) {
            if (err) *err = QStringLiteral("插件不存在: ") + detailId;
            return nullptr;
        }
    }
    if (!s_market) s_market = new XjsMarketWindow(owner, topmost);
    s_market->m_detailId = detailId;
    /* 直达详情也是一次导航：历史里先放栅格，否则侧键后退后无法再前进回来。 */
    s_market->m_navHistory = detailId.isEmpty()
        ? QStringList{ QString() } : QStringList{ QString(), detailId };
    s_market->m_navPos = s_market->m_navHistory.size() - 1;
    s_market->m_navReplay = false;
    s_market->m_notice.clear();
    s_market->m_noticeErr = false;
    s_market->m_scroll = 0;
    s_market->m_gridScroll = 0;
    if (s_market->m_search) {
        s_market->m_search->clear();
        s_market->m_search->clearFocus();
    }
    s_market->m_searchText.clear();
    s_market->Reload();
    PluginMarketService::Instance().RefreshCatalog();
    if (!s_market->isVisible()) {
        const QRect avail = owner->screen() ? owner->screen()->availableGeometry() : QRect();
        if (avail.isValid()) {
            const int w = qMin(1180, qMax(940, avail.width() - 48));
            const int h = qMin(820, qMax(640, avail.height() - 64));
            s_market->resize(w, h);
        }
        const QRect g = owner->geometry();
        const QSize sz = s_market->size();
        QPoint pos = g.center() - QPoint(sz.width() / 2, sz.height() / 2);
        if (avail.isValid()) {
            pos.setX(qMax(avail.left() + 12, qMin(pos.x(), avail.right() - sz.width() + 1)));
            pos.setY(qMax(avail.top() + 12, qMin(pos.y(), avail.bottom() - sz.height() + 1)));
        }
        s_market->move(pos);
    }
    s_market->show();
    s_market->raise();
    s_market->activateWindow();
    s_market->SyncCaptionTheme();
    s_market->setFocus(Qt::OtherFocusReason);
    return s_market;
}

XjsMarketWindow* XjsMarketWindow::Instance() { return s_market; }

void XjsMarketWindow::CloseInstance() {
    if (s_market) s_market->close();
}

void XjsMarketWindow::Reload() {
    EndCfgEdit(false);
    m_lightbox.Close();
    m_all.clear();
    QHash<QString, int> localIndex;
    const QJsonArray all = g_pluginSource
        ? g_pluginSource->ListJson() : QJsonArray();
    for (int i = 0; i < all.size(); ++i) {
        const QJsonObject o = all.at(i).toObject();
        Item it;
        it.id = o.value(QStringLiteral("标识")).toString();
        it.name = o.value(QStringLiteral("名称")).toString();
        if (it.name.isEmpty()) it.name = it.id;
        it.version = o.value(QStringLiteral("版本")).toString();
        it.author = o.value(QStringLiteral("作者")).toString();
        it.official = o.value(QStringLiteral("官方")).toBool();
        it.desc = o.value(QStringLiteral("简介")).toString();
        it.type = o.value(QStringLiteral("类型")).toString();
        it.error = o.value(QStringLiteral("错误")).toString();
        it.enabled = o.value(QStringLiteral("启用")).toBool();
        it.loaded = o.value(QStringLiteral("已加载")).toBool();
        QStringList caps;
        const QJsonArray capArr = o.value(QStringLiteral("能力")).toArray();
        for (const QJsonValue& v : capArr) {
            const QString c = v.toString();
            if (!c.isEmpty()) caps << c;
        }
        it.caps = caps.join(QStringLiteral("、"));
        it.tile = TileColor(it.id);
        localIndex.insert(it.id, m_all.size());
        m_all.append(it);
    }

    /* 插件商城远程目录：未安装的补成远程条目；已安装的对比版本号，商城更新则标记「可更新」。 */
    const PluginMarketService& market = PluginMarketService::Instance();
    const QString installing = market.InstallingId();
    const bool installingUpdate = market.InstallingIsUpdate();
    for (const MarketPlugin& p : market.Catalog()) {
        const auto localIt = localIndex.constFind(p.id);
        if (localIt != localIndex.constEnd()) {
            Item& local = m_all[localIt.value()];
            /* 已安装插件也优先沿用商城目录里的名称/大白话简介/作者，避免列表里仍看到
               本机清单那套偏技术的旧简介；离线或无目录数据时自然回退到本机清单。 */
            if (!p.name.isEmpty()) local.name = p.name;
            if (!p.desc.isEmpty()) local.desc = p.desc;
            const QString installedAuthor = local.author;
            local.updateSourceChanged = (local.official != p.official) ||
                                        (!installedAuthor.isEmpty() && !p.author.isEmpty() &&
                                         installedAuthor != p.author);
            local.updateOfficial = p.official;
            local.updateAuthor = p.author;
            if (!p.author.isEmpty()) local.author = p.author;
            local.category = p.category;
            local.detail = p.detail;
            local.shots = p.shots;
            local.videoUrl = p.videoUrl;
            local.videoCover = p.videoCover;
            local.sizeText = p.sizeText;
            local.platform = p.platform;
            local.minHost = p.minHost;
            local.updateAvailable = IsNewerPluginVersion(p.version, local.version);
            local.updateVersion = local.updateAvailable ? p.version : QString();
            if (!installing.isEmpty() && installingUpdate && p.id == installing) {
                local.installing = true;
                local.installPhase = market.InstallingPhase();
                local.installPercent = market.InstallingPercent();
            }
            continue;
        }
        Item it;
        it.id = p.id;
        it.name = p.name.isEmpty() ? p.id : p.name;
        it.version = p.version;
        it.author = p.author;
        it.category = p.category;
        it.desc = p.desc;
        it.detail = p.detail;
        it.shots = p.shots;
        it.videoUrl = p.videoUrl;
        it.videoCover = p.videoCover;
        it.sizeText = p.sizeText;
        it.platform = p.platform;
        it.minHost = p.minHost;
        it.remote = true;
        it.official = p.official;   /* 远程条目：官网包签名通过内置公钥校验才显示官方 */
        it.installing = !installing.isEmpty() && p.id == installing;
        if (it.installing) {
            it.installPhase = market.InstallingPhase();
            it.installPercent = market.InstallingPercent();
        }
        it.tile = TileColor(it.id);
        m_all.append(it);
    }

    m_detailItem = -1;
    if (!m_detailId.isEmpty()) {
        for (int i = 0; i < m_all.size(); ++i) {
            if (m_all.at(i).id == m_detailId) {
                m_detailItem = i;
                break;
            }
        }
        if (m_detailItem < 0) {
            const QString st = market.Status();
            const bool waitingCatalog = st.isEmpty() || st == QLatin1String("idle") ||
                                        st == QLatin1String("loading");
            if (!waitingCatalog) m_detailId.clear();
        }
    }
    m_cfgFor.clear();
    m_cfgCard = QRectF();

    PruneNavHistory();
    RebuildView();
    UpdateSearchStyle();
    Layout();
    update();
}

void XjsMarketWindow::RebuildView() {
    m_view.clear();
    auto matches = [&](const Item& it) -> bool {
        if (m_cat == CatAll) return true;
        if (m_cat == CatAvailable) return it.remote || (!it.remote && it.updateAvailable);
        if (m_cat == CatInstalled) return !it.remote;
        if (m_cat == CatError) return !it.remote && !it.error.isEmpty();
        return ItemCategory(it) == m_cat;
    };
    auto hitSearch = [&](const Item& it) -> bool {
        if (m_searchText.isEmpty()) return true;
        return it.name.contains(m_searchText, Qt::CaseInsensitive) ||
               it.id.contains(m_searchText, Qt::CaseInsensitive) ||
               it.desc.contains(m_searchText, Qt::CaseInsensitive) ||
               it.detail.contains(m_searchText, Qt::CaseInsensitive) ||
               it.author.contains(m_searchText, Qt::CaseInsensitive) ||
               (it.official ? QStringLiteral("官方") : QStringLiteral("第三方"))
                   .contains(m_searchText, Qt::CaseInsensitive) ||
               it.caps.contains(m_searchText, Qt::CaseInsensitive) ||
               CategoryLabel(it).contains(m_searchText, Qt::CaseInsensitive);
    };
    /* 两轮遍历：先放「可安装 / 有更新」，再放已安装且最新的插件。
       这样默认页和分类页都能先看到值得装、值得更新的内容，而不是先划过一长串本机插件。 */
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < m_all.size(); ++i) {
            const Item& it = m_all.at(i);
            if (!matches(it) || !hitSearch(it)) continue;
            const bool actionable = it.remote || (!it.remote && it.updateAvailable);
            if ((pass == 0) != actionable) continue;
            m_view.append(i);
        }
    }
    m_scroll = qBound(0, m_scroll, MaxScroll());
}

int XjsMarketWindow::RailWidth() const {
    if (width() >= 1100) return kRailMax;
    return kRailMin;
}

int XjsMarketWindow::ContentX() const { return RailWidth() + 32; }

int XjsMarketWindow::ContentW() const {
    return qMax(320, width() - ContentX() - kSide - 8);
}

int XjsMarketWindow::MaxScroll() const {
    const int viewport = height() - ContentTop() - 16;
    return qMax(0, m_contentH - viewport);
}

QVector<int> XjsMarketWindow::FeaturedItems() const {
    QVector<int> out;
    if (m_cat != CatAll || !m_searchText.isEmpty()) return out;
    const QStringList prefer = {QStringLiteral("ai-assistant"), QStringLiteral("mcp-service"),
                                QStringLiteral("file-dialog")};
    for (const QString& id : prefer) {
        for (int idx : m_view) {
            if (m_all.at(idx).id == id && m_all.at(idx).enabled) {
                if (!out.contains(idx)) out.append(idx);
                break;
            }
        }
        if (out.size() >= 3) return out;
    }
    for (int idx : m_view) {
        if (out.size() >= 3) break;
        if (m_all.at(idx).enabled && m_all.at(idx).loaded && !out.contains(idx)) out.append(idx);
    }
    if (out.isEmpty()) {
        for (int idx : m_view) {
            if (out.size() >= 3) break;
            out.append(idx);
        }
    }
    return out;
}

int XjsMarketWindow::ItemCategory(const Item& item) const {
    // 服务端分类优先：官网与客户端使用同一套白名单，新增第三方插件也能自动归类。
    if (item.category == QStringLiteral("AI 与自动化")) return CatAI;
    if (item.category == QStringLiteral("预览与图表")) return CatPreview;
    if (item.category == QStringLiteral("侧边栏")) return CatSidebar;
    if (item.category == QStringLiteral("文件与磁盘")) return CatFiles;
    if (item.category == QStringLiteral("搜索与连接")) return CatSearch;
    const QString& id = item.id;
    if (id == QLatin1String("ai-assistant") || id == QLatin1String("mcp-service"))
        return CatAI;
    if (id == QLatin1String("media-preview") || id == QLatin1String("lua-chart") ||
        id == QLatin1String("type-stats"))
        return CatPreview;
    if (id == QLatin1String("common-places") || id == QLatin1String("volumes") ||
        id == QLatin1String("saved-searches") || id == QLatin1String("quick-filters") ||
        id == QLatin1String("side-groups"))
        return CatSidebar;
    if (id == QLatin1String("batch-rename") || id == QLatin1String("space-map") ||
        id == QLatin1String("disk-activity"))
        return CatFiles;
    if (id == QLatin1String("sql-generator") || id == QLatin1String("everything-bridge"))
        return CatSearch;
    /* 以后新增的插件：优先按能力做兜底归类，不认识就只出现在「全部插件 / 可安装与更新」里。 */
    const QString caps = item.caps;
    if (caps.contains(QStringLiteral("preview")) || caps.contains(QStringLiteral("listPaint")))
        return CatPreview;
    if (caps.contains(QStringLiteral("sidebar"))) return CatSidebar;
    if (caps.contains(QStringLiteral("batchRename")) ||
        caps.contains(QStringLiteral("fileContextMenu")))
        return CatFiles;
    if (caps.contains(QStringLiteral("searchBoxMenu")) ||
        caps.contains(QStringLiteral("urlCommand")) ||
        caps.contains(QStringLiteral("searchModes")))
        return CatSearch;
    return -1;
}

QString XjsMarketWindow::CategoryLabel(const Item& item) const {
    const int c = ItemCategory(item);
    if (c == CatPreview) return QStringLiteral("预览与图表");
    if (c == CatSidebar) return QStringLiteral("侧边栏");
    if (c == CatFiles) return QStringLiteral("文件与磁盘");
    if (c == CatSearch) return QStringLiteral("搜索与连接");
    if (c == CatAI) return QStringLiteral("AI 与自动化");
    return QStringLiteral("其他");
}

QString XjsMarketWindow::CategoryTitle(int cat) const {
    switch (cat) {
    case CatAvailable: return QStringLiteral("可安装与更新");
    case CatInstalled: return QStringLiteral("已安装");
    case CatPreview: return QStringLiteral("预览与图表");
    case CatSidebar: return QStringLiteral("侧边栏");
    case CatFiles: return QStringLiteral("文件与磁盘");
    case CatSearch: return QStringLiteral("搜索与连接");
    case CatAI: return QStringLiteral("AI 与自动化");
    case CatError: return QStringLiteral("需要处理");
    default: return QStringLiteral("全部插件");
    }
}

QString XjsMarketWindow::CategorySubtitle(int cat) const {
    switch (cat) {
    case CatAvailable: {
        const PluginMarketService& market = PluginMarketService::Instance();
        if (market.Status() == QLatin1String("loading"))
            return QStringLiteral("正在从插件商城获取匹配当前平台的插件…");
        if (market.Status() == QLatin1String("error"))
            return QStringLiteral("暂时连不上插件商城，请检查网络后重试");
        return QStringLiteral("商城可安装的新插件，以及本机可更新的插件");
    }
    case CatInstalled: return QStringLiteral("已经安装到本机的插件，可在这里启用、停用或修改设置");
    case CatPreview: return QStringLiteral("在预览面板或图表视图里看视频、图片和统计结果");
    case CatSidebar: return QStringLiteral("把常用位置、筛选条件、磁盘等放在左侧栏，点一下就能用");
    case CatFiles: return QStringLiteral("批量改名、查看磁盘读写、找出占空间的文件");
    case CatSearch: return QStringLiteral("扩充搜索方式，或让其他搜索工具也能调用蜗牛快搜");
    case CatAI: return QStringLiteral("用大白话让 AI 帮你找文件、处理任务，也能把搜索结果交给外部 AI 工具");
    case CatError: return QStringLiteral("文件损坏、缺少组件或与当前系统不兼容的插件");
    default: return QStringLiteral("本机已安装与商城可安装的全部插件");
    }
}

QString XjsMarketWindow::TypeLabel(const QString& type) const {
    if (type == QStringLiteral("library")) return QStringLiteral("库型插件");
    if (type == QStringLiteral("app")) return QStringLiteral("应用型插件");
    if (type == QStringLiteral("theme")) return QStringLiteral("主题扩展");
    return type.isEmpty() ? QStringLiteral("未知类型") : type;
}

QColor XjsMarketWindow::TileColor(const QString& id) const {
    static const QColor colors[] = {
        QColor(90, 162, 255), QColor(102, 187, 106), QColor(232, 163, 61),
        QColor(168, 85, 247), QColor(229, 72, 77), QColor(38, 198, 218),
        QColor(245, 197, 66), QColor(124, 152, 255)
    };
    const uint h = uint(qHash(id));
    return colors[h % (sizeof(colors) / sizeof(colors[0]))];
}

QString XjsMarketWindow::GlyphOf(const QString& name, const QString& id) const {
    QString src = name.trimmed();
    if (src.isEmpty()) src = id;
    if (src.isEmpty()) return QStringLiteral("?");
    if (src.at(0).unicode() < 128) {
        QString out;
        for (const QChar& c : src) {
            if (!c.isLetterOrNumber()) {
                if (!out.isEmpty()) break;
                continue;
            }
            out.append(c.toUpper());
            if (out.size() >= 2) break;
        }
        return out.isEmpty() ? QStringLiteral("?") : out;
    }
    return QString(src.at(0));
}

int XjsMarketWindow::TextHeight(const QString& text, const QFont& f, int width) const {
    if (text.isEmpty()) return QFontMetrics(f).height();
    const QRect br = QFontMetrics(f).boundingRect(
        QRect(0, 0, qMax(1, width), 100000),
        Qt::TextWordWrap | Qt::TextWrapAnywhere, text);
    return qMax(QFontMetrics(f).height(), br.height());
}

void XjsMarketWindow::Layout() {
    const int rw = RailWidth();
    m_searchRect = QRectF(ContentX(), 16, ContentW(), 34);
    /* 返回是“< 插件商城”整颗按钮：靶区/绘制/布局共用这一份矩形，文字也包在命中区里。
       宽度按“左内缩 + 箭头 + 文字实测 + 右内缩”算，文字不再贴右边缘。 */
    const int backTextW = QFontMetrics(FontOf(font(), 12)).horizontalAdvance(QStringLiteral("插件商城"));
    const int backW = qMin(rw - 32, 30 + backTextW + 15);
    m_backRect = QRectF(16, 16, backW, 34);
    m_navRects.clear();
    for (int i = 0; i < CatCount; ++i) {
        m_navRects.append(QRectF(16, 204 + i * kNavStep, rw - 32, kNavRowH));
    }
    m_openDirRect = QRectF(16, height() - 92, rw - 32, 38);
    m_clearRect = QRectF(m_searchRect.right() - 34, m_searchRect.top() + 7, 24, 24);
    m_noticeCloseRect = QRectF(ContentX() + ContentW() - 32, height() - 49, 20, 20);

    if (IsDetail()) LayoutDetail();
    else LayoutGrid();
    UpdateSearchGeometry();
    m_scroll = qBound(0, m_scroll, MaxScroll());
    update();
}

void XjsMarketWindow::LayoutGrid() {
    const int cw = ContentW();
    const int nv = m_view.size();
    /* 旧版的「品牌大卡 + 推荐插件」和下面的全部列表重复，首屏信息密度低；
       现在把首屏还给真正的插件清单，默认停靠「可安装与更新」。 */
    m_showSummary = false;
    m_showFeatured = false;
    m_summaryRect = QRectF();
    m_summaryLinkRect = QRectF();
    m_featuredCard = QRectF();
    m_retryRect = QRectF();

    const int y = 0;
    if (!m_searchText.isEmpty()) {
        m_listTitle = QStringLiteral("搜索结果");
        m_listSubtitle = QStringLiteral("包含“%1”的插件").arg(m_searchText);
    } else if (m_cat != CatAll) {
        m_listTitle = CategoryTitle(m_cat);
        m_listSubtitle = CategorySubtitle(m_cat);
    } else {
        m_listTitle = QStringLiteral("全部插件");
        m_listSubtitle = QStringLiteral("本机已安装与商城可安装的全部插件");
    }

    const PluginMarketService& market = PluginMarketService::Instance();
    const bool catalogError = m_searchText.isEmpty() && m_cat == CatAvailable &&
                              market.Status() == QLatin1String("error");
    const int rowCount = nv;
    const int emptyH = catalogError ? 132 : 72;
    const int listH = kCardHeader + (rowCount > 0 ? rowCount * kRowH : emptyH) + 8;
    m_allCard = QRectF(0, y, cw, listH);
    if (catalogError)
        m_retryRect = QRectF((cw - 124) / 2.0, m_allCard.top() + kCardHeader + 64, 124, 34);

    m_rows.clear();
    for (int k = 0; k < nv; ++k) {
        RowHit row;
        row.item = m_view.at(k);
        row.rect = QRectF(m_allCard.left(), m_allCard.top() + kCardHeader + k * kRowH, cw, kRowH);
        const qreal cy = row.rect.center().y();
        const Item& it = m_all.at(row.item);
        if (it.remote) {
            row.install = QRectF(m_allCard.right() - 142, cy - 15, 82, 30);
        } else if (it.updateAvailable) {
            row.install = QRectF(m_allCard.right() - 214, cy - 15, 80, 30);
            if (!it.installing) row.toggle = QRectF(m_allCard.right() - 94, cy - 10, 40, 20);
        } else {
            row.toggle = QRectF(m_allCard.right() - 94, cy - 10, 40, 20);
        }
        row.chevron = QPointF(m_allCard.right() - 28, cy);
        m_rows.append(row);
    }

    m_contentH = int(m_allCard.bottom()) + 24;
}

void XjsMarketWindow::RebuildConfigRows() {
    m_cfgRows.clear();
    m_hoverCfgGroup = -1;
    m_hoverCfgLink = -1;
    m_sliderDrag = -1;
    m_cfgFor = m_detailId;
    if (m_detailId.isEmpty() || !g_pluginSource) return;
    const QJsonArray schema = g_pluginSource->ConfigSchema(m_detailId);
    const QJsonObject values = g_pluginSource->ConfigValues(m_detailId);
    const QStringList& folded = App::Get().pluginMarketFolded;
    for (const QJsonValue& sv : schema) {
        if (!sv.isObject()) continue;
        const QJsonObject o = sv.toObject();
        CfgRow r;
        r.kind = o.value(QStringLiteral("类型")).toString(QStringLiteral("文本")).trimmed();
        r.key = o.value(QStringLiteral("键")).toString().trimmed();
        if (r.key.isEmpty() && r.kind == QStringLiteral("按钮")) {
            r.key = o.value(QStringLiteral("命令")).toString().trimmed();
            if (r.key.isEmpty()) r.key = o.value(QStringLiteral("标识")).toString().trimmed();
        }
        r.name = o.value(QStringLiteral("名称")).toString(r.key);
        r.btnText = o.value(QStringLiteral("按钮文字")).toString().trimmed();
        r.confirmTitle = o.value(QStringLiteral("确认标题")).toString().trimmed();
        r.confirmText = o.value(QStringLiteral("确认文字")).toString().trimmed();
        r.confirmDetail = o.value(QStringLiteral("确认说明")).toString().trimmed();
        r.desc = o.value(QStringLiteral("说明")).toString();
        r.linkText = o.value(QStringLiteral("链接文字")).toString();
        r.linkUrl = o.value(QStringLiteral("链接地址")).toString();
        if (!(r.linkUrl.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) ||
              r.linkUrl.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive) ||
              r.linkUrl.startsWith(QStringLiteral("snailsearch://"), Qt::CaseInsensitive)))
            r.linkText.clear(), r.linkUrl.clear();
        r.options = o.value(QStringLiteral("选项")).toArray();
        r.minV = int(o.value(QStringLiteral("最小")).toDouble(0));
        r.maxV = int(o.value(QStringLiteral("最大")).toDouble(0));
        r.step = qMax(1, int(o.value(QStringLiteral("步进")).toDouble(1)));
        r.lines = qMax(1, int(o.value(QStringLiteral("行数")).toDouble(4)));
        if (!r.key.isEmpty()) {
            const QJsonValue v = values.value(r.key);
            r.value = v.isUndefined() ? o.value(QStringLiteral("默认")).toVariant().toString()
                                      : v.toVariant().toString();
        }
        if (r.kind == QStringLiteral("分组"))
            r.folded = folded.contains(m_detailId + QChar(0x1f) + r.name);
        m_cfgRows.push_back(std::move(r));
    }
}

void XjsMarketWindow::LayoutConfigRows(qreal top) {
    const int cw = ContentW();
    const qreal x1 = cw - 24;
    qreal y = top;
    bool groupFolded = false;
    for (CfgRow& r : m_cfgRows) {
        if (r.kind == QStringLiteral("分组")) {
            r.hidden = false;
            groupFolded = r.folded;
        } else {
            r.hidden = groupFolded;
        }
        if (r.hidden) {
            r.rect = QRectF();
            r.ctl = QRectF();
            continue;
        }
        qreal ctlW = 0;
        if (r.kind == QStringLiteral("开关")) ctlW = 44;
        else if (r.kind == QStringLiteral("按钮")) ctlW = 150;
        else if (r.kind == QStringLiteral("下拉") || r.kind == QStringLiteral("分段")) ctlW = 220;
        else if (r.kind == QStringLiteral("多行")) ctlW = 280;
        else if (r.kind == QStringLiteral("路径")) ctlW = 300;
        else if (r.kind == QStringLiteral("滑条")) ctlW = 290;
        else if (!r.key.isEmpty()) ctlW = 240;
        const qreal textR = ctlW > 0 ? x1 - ctlW - 16 : x1;
        const int descW = qMax(40, int(textR - 24));
        const int descH = r.desc.isEmpty()
                              ? 0
                              : TextHeight(r.desc, FontOf(font(), 12), descW);
        const qreal multiH = qBound<qreal>(34, 12 + 20 * qMax(1, r.lines), 160);
        r.linkRects.clear();
        if (!r.linkText.isEmpty() && !r.linkUrl.isEmpty() && !r.desc.isEmpty()) {
            const int pos = r.desc.indexOf(r.linkText);
            if (pos >= 0) {
                QTextLayout lay(r.desc, FontOf(font(), 12));
                QTextOption opt;
                opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
                lay.setTextOption(opt);
                lay.beginLayout();
                qreal ly = 0;
                for (;;) {
                    QTextLine line = lay.createLine();
                    if (!line.isValid()) break;
                    line.setLineWidth(descW);
                    line.setPosition(QPointF(0, ly));
                    ly += line.height();
                }
                lay.endLayout();
                const int lastPos = pos + r.linkText.size() - 1;
                const QTextLine first = lay.lineForTextPosition(pos);
                const QTextLine last = lay.lineForTextPosition(lastPos);
                if (first.isValid() && last.isValid()) {
                    for (int ln = first.lineNumber(); ln <= last.lineNumber(); ++ln) {
                        const QTextLine line = lay.lineAt(ln);
                        const int segStart = qMax(pos, line.textStart());
                        const int segEnd = qMin(lastPos + 1, line.textStart() + line.textLength());
                        if (segEnd <= segStart) continue;
                        const qreal segX1 = line.cursorToX(segStart);
                        const qreal segX2 = line.cursorToX(segEnd);
                        r.linkRects.push_back(QRectF(24 + segX1, y + 32 + line.y(),
                                                     segX2 - segX1, line.height()));
                    }
                }
            }
        }
        qreal h = 58;
        if (r.kind == QStringLiteral("分组")) h = 40;
        else if (r.kind == QStringLiteral("信息")) h = qMax<qreal>(56, 30 + descH + 12);
        else if (r.kind == QStringLiteral("多行"))
            h = qMax<qreal>(58, multiH + descH + 12);
        else h = qMax<qreal>(58, 34 + descH + 12);
        r.rect = QRectF(0, y, cw, h);
        r.ctl = QRectF();
        r.browse = QRectF();
        r.track = QRectF();
        r.valRect = QRectF();
        if (ctlW > 0) {
            const qreal ctlH = (r.kind == QStringLiteral("开关") || r.kind == QStringLiteral("滑条"))
                                   ? 22
                                   : (r.kind == QStringLiteral("按钮") ? 30
                                      : (r.kind == QStringLiteral("多行") ? multiH : 34));
            r.ctl = QRectF(x1 - ctlW, y + (h - ctlH) / 2, ctlW, ctlH);
        }
        if (r.kind == QStringLiteral("路径") && !r.ctl.isEmpty()) {
            const qreal bw = 66;
            r.browse = QRectF(r.ctl.right() - bw, r.ctl.top(), bw, r.ctl.height());
            r.ctl.setWidth(r.ctl.width() - bw - 8);
        }
        if (r.kind == QStringLiteral("滑条") && !r.ctl.isEmpty()) {
            const qreal cy = r.ctl.center().y();
            r.valRect = QRectF(r.ctl.right() - 56, cy - 10, 56, 20);
            r.track = QRectF(r.ctl.left(), cy - 10, r.valRect.left() - r.ctl.left() - 10, 20);
        }
        y += h;
    }
    m_cfgCard.setHeight(y - m_cfgCard.top() + 12);
    m_contentH = int(m_cfgCard.bottom()) + 24;
}

int XjsMarketWindow::CfgRowAt(const QPointF& contentPt) const {
    for (int i = 0; i < m_cfgRows.size(); ++i) {
        const CfgRow& r = m_cfgRows.at(i);
        if (r.hidden) continue;
        if (!r.ctl.isEmpty() && r.ctl.contains(contentPt)) return i;
        if (!r.browse.isEmpty() && r.browse.contains(contentPt)) return i;
        for (const QRectF& lr : r.linkRects)
            if (lr.contains(contentPt)) return i;
        if (r.kind == QStringLiteral("分组") && r.rect.contains(contentPt)) return i;
    }
    return -1;
}

void XjsMarketWindow::ReloadCfgValues() {
    if (m_detailId.isEmpty() || !g_pluginSource) return;
    const QJsonObject values = g_pluginSource->ConfigValues(m_detailId);
    for (CfgRow& r : m_cfgRows) {
        if (r.key.isEmpty()) continue;
        const QJsonValue v = values.value(r.key);
        if (!v.isUndefined()) r.value = v.toVariant().toString();
    }
}

void XjsMarketWindow::CommitCfgValue(int idx, const QString& value) {
    if (idx < 0 || idx >= m_cfgRows.size()) return;
    const CfgRow& r = m_cfgRows.at(idx);
    if (r.key.isEmpty() || !g_pluginSource) return;
    QJsonObject one;
    one.insert(r.key, value);
    QString err;
    if (!g_pluginSource->SetConfigValues(m_detailId, one, &err)) {
        Notice(QStringLiteral("保存失败：%1").arg(err.isEmpty() ? QStringLiteral("未知错误") : err),
               true);
        return;
    }
    ReloadCfgValues();
    Notice(QStringLiteral("已保存：%1").arg(r.name), false);
    update();
}

void XjsMarketWindow::ActivateCfgRow(int idx, bool browse, bool link) {
    if (idx < 0 || idx >= m_cfgRows.size()) return;
    const CfgRow r = m_cfgRows.at(idx);
    if (r.kind == QStringLiteral("分组")) {
        const bool now = !r.folded;
        m_cfgRows[idx].folded = now;
        QStringList& folded = App::Get().pluginMarketFolded;
        const QString foldKey = m_detailId + QChar(0x1f) + r.name;
        folded.removeAll(foldKey);
        if (now) folded.push_back(foldKey);
        SavePluginMarketPrefs(folded);
        LayoutConfigRows(m_cfgCard.top() + kCardHeader);
        m_scroll = qBound(0, m_scroll, MaxScroll());
        m_hoverCfgGroup = idx;
        update();
        return;
    }
    if (link) {
        if (!r.linkUrl.isEmpty()) QDesktopServices::openUrl(QUrl(r.linkUrl));
        return;
    }
    if (r.hidden || r.key.isEmpty()) return;
    if (r.kind == QStringLiteral("路径") && browse) {
        const QString dir = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择目录"), r.value,
            QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
        if (!dir.isEmpty()) CommitCfgValue(idx, dir);
        return;
    }
    if (r.kind == QStringLiteral("按钮")) {
        if (!g_pluginSource) return;
        if (!r.confirmText.isEmpty() || !r.confirmDetail.isEmpty()) {
            QMessageBox box(this);
            box.setWindowTitle(r.confirmTitle.isEmpty() ? QStringLiteral("请确认") : r.confirmTitle);
            box.setIcon(QMessageBox::Warning);
            box.setText(r.confirmText.isEmpty() ? QStringLiteral("确定执行“%1”？").arg(r.name) : r.confirmText);
            if (!r.confirmDetail.isEmpty()) box.setInformativeText(r.confirmDetail);
            QAbstractButton* okBtn = box.addButton(
                r.btnText.isEmpty() ? QStringLiteral("确定") : r.btnText, QMessageBox::DestructiveRole);
            QAbstractButton* cancelBtn = box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
            box.setDefaultButton(qobject_cast<QPushButton*>(cancelBtn));
            box.exec();
            if (box.clickedButton() != okBtn) return;
        }
        QString err;
        if (!g_pluginSource->ConfigCommand(m_detailId, r.key, &err)) {
            Notice(QStringLiteral("执行失败：%1").arg(err.isEmpty() ? QStringLiteral("未知错误") : err),
                   true);
            return;
        }
        Notice(QStringLiteral("已执行：%1")
                   .arg(r.btnText.isEmpty() ? r.name : r.btnText), false);
        /* 动态配置行可能随命令结果变化（如删除/恢复脚本）：整段重取并重排配置区 */
        m_cfgFor.clear();
        const int keepScroll = m_scroll;
        LayoutDetail();
        m_scroll = qBound(0, keepScroll, MaxScroll());
        update();
        return;
    }
    if (r.kind == QStringLiteral("开关")) {
        CommitCfgValue(idx, CfgIsOn(r.value) ? QStringLiteral("0") : QStringLiteral("1"));
        return;
    }
    if (r.kind == QStringLiteral("下拉") || r.kind == QStringLiteral("分段")) {
        QVector<MenuItem> items;
        for (int i = 0; i < r.options.size(); ++i) {
            const QJsonObject o = r.options.at(i).toObject();
            MenuItem mi;
            mi.id = i + 1;
            mi.title = o.value(QStringLiteral("标签")).toString(
                o.value(QStringLiteral("值")).toVariant().toString());
            mi.checked = o.value(QStringLiteral("值")).toVariant().toString() == r.value;
            items.append(mi);
        }
        if (items.isEmpty()) return;
        XjsMenu* menu = XjsMenu::Show(this,
                                      mapToGlobal(QPoint(int(r.ctl.left()), int(r.ctl.bottom()))),
                                      items, 240);
        if (!menu) return;
        menu->onActivate = [this, idx, r](int id) {
            const int oi = id - 1;
            if (oi < 0 || oi >= r.options.size()) return;
            CommitCfgValue(idx, r.options.at(oi).toObject()
                                    .value(QStringLiteral("值")).toVariant().toString());
        };
        return;
    }
    StartCfgEdit(idx);
}

QRectF XjsMarketWindow::CfgEditRect(const CfgRow& row) const {
    return QRectF(row.ctl.left() + ContentX(), row.ctl.top() + ContentTop() - m_scroll,
                  row.ctl.width(), row.ctl.height());
}

void XjsMarketWindow::StyleCfgEdit() {
    const UiPalette c = Palette();
    const QString css =
        QStringLiteral("background:transparent;border:none;padding:0 8px;"
                       "color:%1;selection-background-color:%2;selection-color:%3;")
            .arg(c.text.name(), c.accent.name(), c.onAccent.name());
    const QString cssMulti =
        QStringLiteral("background:transparent;border:none;padding:4px 6px;"
                       "color:%1;selection-background-color:%2;selection-color:%3;")
            .arg(c.text.name(), c.accent.name(), c.onAccent.name());
    QPalette pal = palette();
    pal.setColor(QPalette::Base, Qt::transparent);
    pal.setColor(QPalette::Text, c.text);
    pal.setColor(QPalette::Highlight, c.accent);
    pal.setColor(QPalette::HighlightedText, c.onAccent);
    if (m_cfgEditLine) {
        m_cfgEditLine->setPalette(pal);
        m_cfgEditLine->setFrame(false);
        m_cfgEditLine->setStyleSheet(QStringLiteral("QLineEdit{") + css + QLatin1Char('}'));
    }
    if (m_cfgEditMulti) {
        m_cfgEditMulti->setPalette(pal);
        m_cfgEditMulti->setFrameShape(QFrame::NoFrame);
        m_cfgEditMulti->setStyleSheet(QStringLiteral("QPlainTextEdit{") + cssMulti + QLatin1Char('}'));
    }
}

void XjsMarketWindow::StartCfgEdit(int idx) {
    if (idx < 0 || idx >= m_cfgRows.size()) return;
    EndCfgEdit(true);
    if (idx >= m_cfgRows.size()) return;
    const CfgRow& row = m_cfgRows.at(idx);
    if (row.hidden || row.ctl.isEmpty()) return;
    const QRectF r = CfgEditRect(row);
    if (r.bottom() <= ContentTop() || r.top() >= height()) return;
    m_cfgEditRow = idx;
    if (row.kind == QStringLiteral("多行")) {
        m_cfgEditMulti = new QPlainTextEdit(this);
        m_cfgEditMulti->setPlainText(row.value);
        m_cfgEditMulti->setFont(FontOf(font(), 12));
        m_cfgEditMulti->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        m_cfgEditMulti->installEventFilter(this);
        m_cfgEditMulti->setGeometry(r.toRect());
        m_cfgEditMulti->show();
        m_cfgEditMulti->raise();
        m_cfgEditMulti->setFocus();
        m_cfgEditMulti->moveCursor(QTextCursor::End);
    } else {
        m_cfgEditLine = new QLineEdit(this);
        m_cfgEditLine->setText(row.value);
        m_cfgEditLine->setFont(FontOf(font(), 12));
        if (row.kind == QStringLiteral("密钥"))
            m_cfgEditLine->setEchoMode(QLineEdit::Password);
        if (row.kind == QStringLiteral("整数")) {
            const int lo = row.maxV > row.minV ? row.minV : -2147483647;
            const int hi = row.maxV > row.minV ? row.maxV : 2147483647;
            m_cfgEditLine->setValidator(new QIntValidator(lo, hi, m_cfgEditLine));
        }
        m_cfgEditLine->installEventFilter(this);
        m_cfgEditLine->setGeometry(r.toRect());
        m_cfgEditLine->show();
        m_cfgEditLine->raise();
        m_cfgEditLine->setFocus();
        m_cfgEditLine->selectAll();
    }
    StyleCfgEdit();
    update();
}

void XjsMarketWindow::EndCfgEdit(bool commit) {
    if (m_cfgEditRow < 0 || (!m_cfgEditLine && !m_cfgEditMulti) || m_cfgEditClosing) return;
    const int idx = m_cfgEditRow;
    QString value;
    if (m_cfgEditLine) value = m_cfgEditLine->text();
    else if (m_cfgEditMulti) value = m_cfgEditMulti->toPlainText();
    m_cfgEditClosing = true;
    if (m_cfgEditLine) {
        m_cfgEditLine->hide();
        m_cfgEditLine->deleteLater();
        m_cfgEditLine = nullptr;
    }
    if (m_cfgEditMulti) {
        m_cfgEditMulti->hide();
        m_cfgEditMulti->deleteLater();
        m_cfgEditMulti = nullptr;
    }
    m_cfgEditRow = -1;
    m_cfgEditClosing = false;
    if (commit && idx >= 0 && idx < m_cfgRows.size()) {
        const CfgRow& row = m_cfgRows.at(idx);
        if (row.kind == QStringLiteral("整数")) {
            bool ok = false;
            const int v = value.trimmed().toInt(&ok);
            const int lo = row.maxV > row.minV ? row.minV : -2147483647;
            const int hi = row.maxV > row.minV ? row.maxV : 2147483647;
            if (ok && v >= lo && v <= hi && QString::number(v) != row.value)
                CommitCfgValue(idx, QString::number(v));
        } else if (value != row.value) {
            CommitCfgValue(idx, value);
        }
    }
    update();
}

void XjsMarketWindow::DrawConfigField(QPainter& p, const CfgRow& row) {
    const bool editingThis = m_cfgEditRow >= 0 && m_cfgEditRow < m_cfgRows.size() &&
                             &row == &m_cfgRows[m_cfgEditRow];
    const UiPalette c = Palette();
    const QFont base = font();
    if (row.kind == QStringLiteral("开关")) {
        DrawSwitch(p, row.ctl, CfgIsOn(row.value), false);
        return;
    }
    if (row.ctl.isEmpty()) return;
    if (row.kind == QStringLiteral("按钮")) {
        p.setPen(QPen(c.accent, 1));
        p.setBrush(c.accent.lighter(118));
        p.drawRoundedRect(row.ctl, 6, 6);
        DrawElided(p, row.ctl.adjusted(8, 0, -8, 0),
                   row.btnText.isEmpty() ? row.name : row.btnText, FontOf(base, 12),
                   c.onAccent, Qt::AlignCenter);
        return;
    }
    if (row.kind == QStringLiteral("滑条")) {
        int v = row.value.toInt();
        if (m_sliderDrag >= 0 && m_sliderDrag < m_cfgRows.size() &&
            &row == &m_cfgRows[m_sliderDrag])
            v = m_sliderValue;
        const qreal cy = row.track.center().y();
        p.setPen(Qt::NoPen);
        p.setBrush(c.stroke);
        p.drawRoundedRect(QRectF(row.track.left(), cy - 2, row.track.width(), 4), 2, 2);
        const qreal k = row.maxV > row.minV
                            ? qBound<qreal>(0, qreal(v - row.minV) / qreal(row.maxV - row.minV), 1)
                            : 0;
        p.setBrush(c.accent);
        p.drawRoundedRect(QRectF(row.track.left(), cy - 2, row.track.width() * k, 4), 2, 2);
        const QPointF thumb(SliderThumbX(row.track, v, row.minV, row.maxV), cy);
        p.setBrush(c.bgTop);
        p.setPen(QPen(c.accent, 2));
        p.drawEllipse(thumb, 6, 6);
        p.setPen(c.text);
        p.setFont(FontOf(base, 12));
        p.drawText(row.valRect, Qt::AlignRight | Qt::AlignVCenter, QString::number(v));
        return;
    }
    if (row.kind == QStringLiteral("路径")) {
        p.setPen(QPen(c.stroke, 1));
        p.setBrush(c.bgTop);
        p.drawRoundedRect(row.ctl, 6, 6);
        if (!editingThis)
            DrawElided(p, row.ctl.adjusted(12, 0, -12, 0),
                       row.value.isEmpty() ? QStringLiteral("—") : row.value,
                       FontOf(base, 12), c.text, Qt::AlignLeft | Qt::AlignVCenter);
        p.setPen(QPen(c.strokeStrong, 1));
        p.setBrush(c.cardHover);
        p.drawRoundedRect(row.browse, 6, 6);
        DrawElided(p, row.browse.adjusted(6, 0, -6, 0), QStringLiteral("浏览…"),
                   FontOf(base, 12), c.text, Qt::AlignCenter);
        return;
    }
    if (editingThis) {
        p.setPen(QPen(c.stroke, 1));
        p.setBrush(c.bgTop);
        p.drawRoundedRect(row.ctl, 6, 6);
        return;
    }
    p.setPen(QPen(c.stroke, 1));
    p.setBrush(c.bgTop);
    p.drawRoundedRect(row.ctl, 6, 6);
    QString text = row.value;
    if (row.kind == QStringLiteral("下拉") || row.kind == QStringLiteral("分段"))
        text = CfgOptionLabel(row.options, row.value);
    else if (row.kind == QStringLiteral("密钥"))
        text = QString(row.value.size(), QChar(0x2022));
    else if (row.kind == QStringLiteral("多行"))
        text = text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    if (text.isEmpty()) text = QStringLiteral("—");
    const bool enumRow = row.kind == QStringLiteral("下拉") || row.kind == QStringLiteral("分段");
    const int textR = int(row.ctl.right() - (enumRow ? 28 : 12));
    DrawElided(p, QRectF(row.ctl.left() + 12, row.ctl.top(), textR - row.ctl.left() - 12,
                         row.ctl.height()),
               text, FontOf(base, 12), c.text, Qt::AlignLeft | Qt::AlignVCenter);
    if (enumRow)
        DrawChevron(p, QPointF(row.ctl.right() - 14, row.ctl.center().y()), c.faint, 8);
}

void XjsMarketWindow::DrawConfigSection(QPainter& p) {
    if (m_cfgRows.isEmpty() || m_cfgCard.isEmpty()) return;
    const UiPalette c = Palette();
    const QFont base = font();
    int configurable = 0;
    for (const CfgRow& row : m_cfgRows) {
        if (row.kind != QStringLiteral("分组") && row.kind != QStringLiteral("信息"))
            ++configurable;
    }
    p.setPen(QPen(c.stroke, 1));
    p.setBrush(c.card);
    p.drawRoundedRect(m_cfgCard, kCardRadius, kCardRadius);
    p.setFont(FontOf(base, 15, QFont::DemiBold));
    p.setPen(c.text);
    p.drawText(QRectF(m_cfgCard.left() + 24, m_cfgCard.top() + 12, 220, 28),
               Qt::AlignLeft | Qt::AlignVCenter,
               configurable > 0 ? QStringLiteral("插件设置") : QStringLiteral("使用说明"));
    if (configurable > 0) {
        p.setFont(FontOf(base, 11));
        p.setPen(c.faint);
        p.drawText(QRectF(m_cfgCard.right() - 220, m_cfgCard.top() + 14, 196, 24),
                   Qt::AlignRight | Qt::AlignVCenter,
                   QStringLiteral("%1 项可调").arg(configurable));
    }

    bool prevVisible = false;
    for (int i = 0; i < m_cfgRows.size(); ++i) {
        const CfgRow& r = m_cfgRows.at(i);
        if (r.hidden) continue;
        if (prevVisible) {
            p.setPen(QPen(c.stroke, 1));
            p.drawLine(QPointF(m_cfgCard.left() + 24, r.rect.top()),
                       QPointF(m_cfgCard.right() - 24, r.rect.top()));
        }
        prevVisible = true;
        const qreal tx = m_cfgCard.left() + 24;
        if (r.kind == QStringLiteral("分组")) {
            const QRectF hot = r.rect.adjusted(8, 1, -8, -1);
            if (m_hoverCfgGroup == i) {
                p.setPen(Qt::NoPen);
                p.setBrush(c.cardHover);
                p.drawRoundedRect(hot, 6, 6);
            }
            DrawFoldMark(p, QPointF(hot.left() + 12, hot.center().y()), r.folded, c.accent);
            p.setFont(FontOf(base, 13, QFont::DemiBold));
            p.setPen(c.accent);
            p.drawText(QRectF(tx + 14, r.rect.top(), m_cfgCard.width() - 62, r.rect.height()),
                       Qt::AlignLeft | Qt::AlignVCenter, r.name);
            continue;
        }
        const int textR = r.ctl.isEmpty() ? int(m_cfgCard.right() - 24)
                                          : int(r.ctl.left() - 16);
        p.setFont(FontOf(base, 13));
        p.setPen(c.text);
        p.drawText(QRectF(tx, r.rect.top() + 8, textR - tx, 22),
                   Qt::AlignLeft | Qt::AlignVCenter, ElideText(r.name,
                                                               FontOf(base, 13), textR - int(tx)));
        if (!r.desc.isEmpty()) {
            const QFont df = FontOf(base, 12);
            if (!r.linkRects.isEmpty()) {
                const int pos = r.desc.indexOf(r.linkText);
                QTextLayout lay(r.desc, df);
                QTextOption opt;
                opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
                lay.setTextOption(opt);
                lay.beginLayout();
                qreal ly = 0;
                const qreal maxW = qMax<qreal>(40, textR - tx);
                for (;;) {
                    QTextLine line = lay.createLine();
                    if (!line.isValid()) break;
                    line.setLineWidth(maxW);
                    line.setPosition(QPointF(0, ly));
                    ly += line.height();
                }
                lay.endLayout();
                QTextLayout::FormatRange fr;
                fr.start = pos;
                fr.length = r.linkText.size();
                fr.format.setForeground(c.accent);
                fr.format.setFontUnderline(true);
                QVector<QTextLayout::FormatRange> formats;
                formats.append(fr);
                lay.draw(&p, QPointF(tx, r.rect.top() + 32), formats);
            } else {
                p.setFont(df);
                p.setPen(c.dim);
                p.drawText(QRectF(tx, r.rect.top() + 32, textR - tx,
                                  r.rect.height() - 38),
                           Qt::TextWordWrap | Qt::TextWrapAnywhere, r.desc);
            }
        }
        DrawConfigField(p, r);
    }
}

void XjsMarketWindow::LayoutDetail() {
    const int cw = ContentW();
    m_crumbRect = QRectF(ContentX(), 16, 76, 30);
    m_detailUninstallRect = QRectF();
    m_detailInstallRect = QRectF();
    m_previewCard = QRectF();
    m_overviewToggleRect = QRectF();
    m_previewRects.clear();
    m_previewKeys.clear();
    m_introBlocks.clear();
    m_introImageRects.clear();
    m_introImageUrls.clear();
    m_infoRows = 7;
    if (m_detailItem < 0) {
        for (int i = 0; i < m_all.size(); ++i) {
            if (m_all.at(i).id == m_detailId) {
                m_detailItem = i;
                break;
            }
        }
    }
    if (m_detailItem < 0) {
        m_cfgRows.clear();
        m_cfgFor.clear();
        m_cfgCard = QRectF();
        m_detailCard = QRectF(0, 0, cw, 112);
        m_detailSwitchRect = QRectF(cw - 92, 24, 44, 22);
        m_overviewCard = QRectF(0, 128, cw, 96);
        m_overviewToggleRect = QRectF(16, m_overviewCard.top() + 6, cw - 32, 40);
        m_infoCard = QRectF(0, m_overviewCard.bottom() + 16, cw, kCardHeader + 7 * 40 + 8);
        m_contentH = int(m_infoCard.bottom()) + 24;
        m_rows.clear();
        return;
    }

    const Item& it = m_all.at(m_detailItem);
    /* 概述默认状态：未安装的商城插件展开（用户要先看介绍再决定装不装）；
       已安装插件默认收起，避免每次进详情页都被大段图文顶走。用户点标题行可手动展开/收起。 */
    const bool installed = !it.remote;
    if (m_overviewFor != it.id) {
        m_overviewFor = it.id;
        m_overviewOpen = !installed;
        m_overviewWasInstalled = installed;
    } else if (!m_overviewWasInstalled && installed) {
        /* 详情页里刚点安装并完成：远程条目变成已安装，自动收起概述。 */
        m_overviewWasInstalled = true;
        m_overviewOpen = false;
    } else {
        m_overviewWasInstalled = installed;
    }
    /* 头部右侧操作药丸：未安装插件只显示「安装插件」，不显示启用开关/卸载；
       已安装且有更新时与「卸载插件」并排。靶区/绘制/命中共用这一份矩形。 */
    const QFont btnFont = FontOf(font(), 12);
    const QFontMetrics btnFm(btnFont);
    int rightEdge = cw;
    if (!it.remote) {
        const int btnW = qBound(96, btnFm.horizontalAdvance(QStringLiteral("卸载插件")) + 32, 128);
        m_detailUninstallRect = QRectF(ContentX() + cw - btnW, 66, btnW, 34);
        rightEdge = cw - btnW - 8;
    }
    if (it.remote || it.updateAvailable) {
        const QString actionText = it.installing
                                       ? InstallButtonText(true, it.installPhase, it.installPercent,
                                                           !it.remote)
                                       : (it.remote ? QStringLiteral("安装插件")
                                                    : QStringLiteral("更新插件"));
        const int btnW = qBound(96, btnFm.horizontalAdvance(actionText) + 32, 156);
        m_detailInstallRect = QRectF(ContentX() + rightEdge - btnW, 66, btnW, 34);
    }
    m_detailCard = QRectF(0, 0, cw, 112);
    m_detailSwitchRect = it.remote ? QRectF() : QRectF(cw - 94, 24, 44, 22);

    const QString detailText = it.detail.isEmpty()
                                   ? (it.desc.isEmpty() ? QStringLiteral("暂无简介") : it.desc)
                                   : it.detail;
    const int errH = it.error.isEmpty() ? 0 : TextHeight(it.error, FontOf(font(), 12), cw - 48);
    const int overviewH = m_overviewOpen ? BuildIntroBlocks(detailText, errH) : 52;
    m_overviewCard = QRectF(0, 144, cw, overviewH);
    m_overviewToggleRect = QRectF(16, m_overviewCard.top() + 6, cw - 32, 40);

    qreal y = m_overviewCard.bottom();
    /* 详情里已经用 Markdown 图片展示过的截图不再在「预览展示」重复一遍；
       视频与未被正文引用的额外截图照常留在预览卡。概述收起时没有布局正文，
       但同样要从正文提取图片地址，避免收起后截图又跑到预览卡里重复展示。 */
    QSet<QString> inlineUrls;
    if (m_overviewOpen) {
        for (const IntroBlock& b : m_introBlocks)
            if (b.kind == IntroBlock::Image) inlineUrls.insert(b.url);
    } else {
        static const QRegularExpression imgRe(
            QStringLiteral("^!\\[([^\\]]*)\\]\\(([^)\\s]+)\\)$"));
        const QStringList lines = detailText.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
        for (QString line : lines) {
            const QRegularExpressionMatch im = imgRe.match(line.trimmed());
            if (im.hasMatch()) inlineUrls.insert(im.captured(2).trimmed());
        }
    }
    QStringList galleryShots;
    for (const QString& shot : it.shots)
        if (!inlineUrls.contains(shot)) galleryShots.append(shot);
    const int mediaCount = galleryShots.size() + (it.videoUrl.isEmpty() ? 0 : 1);
    if (mediaCount > 0) {
        const int cols = mediaCount == 1 ? 1 : 2;
        const qreal innerW = cw - 48;
        const qreal cellW = (innerW - (cols - 1) * 12) / cols;
        const qreal cellH = cols == 1
                                ? qMin<qreal>(360, qMax<qreal>(180, cellW * 0.60))
                                : qBound<qreal>(150, cellW * 0.62, 260);
        const int rows = (mediaCount + cols - 1) / cols;
        m_previewCard = QRectF(0, y + 16, cw,
                               kCardHeader + rows * cellH + (rows - 1) * 12 + 16);
        qreal py = m_previewCard.top() + kCardHeader;
        int slot = 0;
        if (!it.videoUrl.isEmpty()) {
            const int col = slot % cols;
            const int row = slot / cols;
            m_previewKeys.append(QStringLiteral("vid:") + it.videoUrl);
            m_previewRects.append(QRectF(24 + col * (cellW + 12), py + row * (cellH + 12),
                                         cellW, cellH));
            ++slot;
        }
        for (const QString& url : galleryShots) {
            const int col = slot % cols;
            const int row = slot / cols;
            m_previewKeys.append(QStringLiteral("img:") + url);
            m_previewRects.append(QRectF(24 + col * (cellW + 12), py + row * (cellH + 12),
                                         cellW, cellH));
            ++slot;
        }
        y = m_previewCard.bottom();
    }

    /* 已安装插件的主要诉求是启停与改设置：有配置项时把「插件设置/使用说明」放在
       插件信息前面，减少为了找个开关先滚过一大段技术资料的情况。 */
    if (m_cfgFor != m_detailId) RebuildConfigRows();
    m_cfgCard = QRectF();
    const bool hasCfg = !m_cfgRows.isEmpty();
    const bool cfgFirst = !it.remote && hasCfg;
    if (cfgFirst) {
        m_cfgCard = QRectF(0, y + 16, cw, 0);
        LayoutConfigRows(m_cfgCard.top() + kCardHeader);
        y = m_cfgCard.bottom();
    }
    m_infoRows = it.remote ? 7 : 5;
    m_infoCard = QRectF(0, y + 16, cw, kCardHeader + m_infoRows * 40 + 8);
    if (hasCfg && !cfgFirst) {
        m_cfgCard = QRectF(0, m_infoCard.bottom() + 16, cw, 0);
        LayoutConfigRows(m_cfgCard.top() + kCardHeader);
    } else {
        m_contentH = int(m_infoCard.bottom()) + 24;
    }
    EnsurePreviewImages(it);
    m_rows.clear();
}

void XjsMarketWindow::UpdateSearchGeometry() {
    if (!m_search) return;
    m_search->setVisible(!IsDetail());
    if (IsDetail()) return;
    const QRect r(int(m_searchRect.left()) + 40, int(m_searchRect.top()) + 2,
                  int(qMax<qreal>(20.0, m_searchRect.width() - 76)),
                  int(m_searchRect.height()) - 4);
    m_search->setGeometry(r);
}

void XjsMarketWindow::UpdateSearchStyle() {
    if (!m_search) return;
    const UiPalette p = Palette();
    QPalette pal = m_search->palette();
    pal.setColor(QPalette::Base, Qt::transparent);
    pal.setColor(QPalette::Window, Qt::transparent);
    pal.setColor(QPalette::Text, p.text);
    pal.setColor(QPalette::PlaceholderText, p.faint);
    pal.setColor(QPalette::Highlight, p.accent);
    pal.setColor(QPalette::HighlightedText, p.onAccent);
    m_search->setPalette(pal);
    m_search->setFont(FontOf(font(), 13));
    m_search->setStyleSheet(
        QStringLiteral("QLineEdit{background:transparent;border:none;padding:0px;margin:0px;"
                       "color:%1;selection-background-color:%2;selection-color:%3;}")
            .arg(p.text.name(), p.accent.name(), p.onAccent.name()));
}

void XjsMarketWindow::SyncCaptionTheme() {
#ifdef Q_OS_WIN
    const bool dark = Palette().dark;
    HWND hwnd = reinterpret_cast<HWND>(winId());
    if (!hwnd) return;
    BOOL v = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &v, sizeof(v)))
        && FAILED(DwmSetWindowAttribute(hwnd, 19, &v, sizeof(v))) && dark) {
        /* 旧系统没有沉浸式暗色属性时保持系统原样，不硬改成黑边。 */
    }
    DWORD corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33, &corner, sizeof(corner));
#endif
}

void XjsMarketWindow::GoDetail(const QString& id) {
    if (id.isEmpty()) return;
    EndCfgEdit(true);
    m_lightbox.Close();
    const bool found = std::any_of(m_all.cbegin(), m_all.cend(),
                                   [&](const Item& it) { return it.id == id; });
    if (!found) return;
    m_gridScroll = m_scroll;
    m_detailId = id;
    m_detailItem = -1;
    m_overviewFor.clear();
    m_cfgRows.clear();
    m_cfgFor.clear();
    m_cfgCard = QRectF();
    m_scroll = 0;
    m_notice.clear();
    if (m_search) m_search->clearFocus();
    Layout();
    update();
    RecordNav();
}

void XjsMarketWindow::LeaveDetail() {
    if (m_detailId.isEmpty()) return;
    EndCfgEdit(true);
    m_lightbox.Close();
    m_detailId.clear();
    m_detailItem = -1;
    m_overviewFor.clear();
    m_cfgRows.clear();
    m_cfgFor.clear();
    m_cfgCard = QRectF();
    m_scroll = 0;
    Layout();
    m_scroll = qBound(0, m_gridScroll, MaxScroll());
    update();
    RecordNav();
}

void XjsMarketWindow::RecordNav() {
    if (m_navReplay) return;
    const QString state = m_detailId;
    if (m_navHistory.isEmpty()) {
        /* 初始栅格也是历史项：详情页按一次“后退”必须能回列表。 */
        m_navHistory.append(QString());
        m_navPos = 0;
    }
    if (m_navPos >= 0 && m_navPos < m_navHistory.size() &&
        m_navHistory.at(m_navPos) == state)
        return;
    while (m_navHistory.size() > m_navPos + 1) m_navHistory.removeLast();
    m_navHistory.append(state);
    m_navPos = m_navHistory.size() - 1;
    while (m_navHistory.size() > 32) {
        m_navHistory.removeFirst();
        --m_navPos;
    }
}

void XjsMarketWindow::ApplyNavState() {
    if (m_navPos < 0 || m_navPos >= m_navHistory.size()) return;
    const QString state = m_navHistory.at(m_navPos);
    m_navReplay = true;
    if (state.isEmpty()) {
        if (IsDetail()) LeaveDetail();
    } else if (state != m_detailId) {
        GoDetail(state);
    }
    m_navReplay = false;
}

void XjsMarketWindow::NavigateBack() {
    if (m_navPos <= 0) {
        /* 没有历史（例如外部直接 market.window 打开详情）时，返回按钮仍回列表。 */
        LeaveDetail();
        return;
    }
    --m_navPos;
    ApplyNavState();
}

void XjsMarketWindow::NavigateForward() {
    if (m_navPos < 0 || m_navPos + 1 >= m_navHistory.size()) return;
    ++m_navPos;
    ApplyNavState();
}

void XjsMarketWindow::PruneNavHistory() {
    if (m_navHistory.isEmpty()) return;
    for (int i = m_navHistory.size() - 1; i >= 0; --i) {
        const QString& id = m_navHistory.at(i);
        if (id.isEmpty()) continue;
        const bool exists = std::any_of(m_all.cbegin(), m_all.cend(),
                                        [&](const Item& it) { return it.id == id; });
        if (!exists) {
            m_navHistory.removeAt(i);
            if (i < m_navPos) --m_navPos;
        }
    }
    if (m_navHistory.isEmpty()) {
        m_navPos = -1;
    } else {
        m_navPos = qBound(0, m_navPos, m_navHistory.size() - 1);
    }
}

void XjsMarketWindow::UninstallDetail() {
    if (m_detailItem < 0) return;
    const Item it = m_all.at(m_detailItem);
    QMessageBox box(this);
    box.setWindowTitle(QStringLiteral("卸载插件"));
    box.setIcon(QMessageBox::Warning);
    box.setText(QStringLiteral("确定卸载“%1”？").arg(it.name));
    box.setInformativeText(QStringLiteral("插件目录会移到 plugins/.trash，配置和它产生的数据一并移走；之后可在插件商店重新安装。"));
    QAbstractButton* unBtn = box.addButton(QStringLiteral("卸载"), QMessageBox::DestructiveRole);
    QAbstractButton* cancelBtn = box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(qobject_cast<QPushButton*>(cancelBtn));
    box.exec();
    if (box.clickedButton() != unBtn) return;

    QString err;
    if (!g_pluginSource || !g_pluginSource->Uninstall(it.id, &err)) {
        Notice(QStringLiteral("卸载失败：%1").arg(err.isEmpty() ? QStringLiteral("未知错误") : err),
               true);
        return;
    }
    m_detailId.clear();
    m_detailItem = -1;
    m_cfgRows.clear();
    m_cfgFor.clear();
    m_cfgCard = QRectF();
    Reload();
    Notice(QStringLiteral("已卸载“%1”").arg(it.name), false);
}

void XjsMarketWindow::SetCategory(int cat) {
    m_cat = qBound(0, cat, int(CatCount) - 1);
    m_detailId.clear();
    m_detailItem = -1;
    m_cfgRows.clear();
    m_cfgFor.clear();
    m_cfgCard = QRectF();
    m_scroll = 0;
    m_gridScroll = 0;
    if (m_search) m_search->clearFocus();
    RebuildView();
    Layout();
    update();
    RecordNav();
}

void XjsMarketWindow::OpenPluginDirectory() {
    const QString dir = XjsPathJoin(QCoreApplication::applicationDirPath(), QStringLiteral("plugins"));
    if (!QDir(dir).exists()) {
        Notice(QStringLiteral("插件目录不存在: %1").arg(dir), true);
        return;
    }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(dir)))
        Notice(QStringLiteral("无法打开插件目录"), true);
}

void XjsMarketWindow::Notice(const QString& text, bool err) {
    m_notice = text;
    m_noticeErr = err;
    if (m_noticeTimer) {
        /* 成功提示 4.5 秒淡出即可；失败提示常驻到用户关闭或发起下一次操作，避免还没看清就消失。 */
        if (err) m_noticeTimer->stop();
        else m_noticeTimer->start(4500);
    }
    update();
}

void XjsMarketWindow::StartItemInstall(const Item& it) {
    const bool isUpdate = !it.remote && it.updateAvailable;
    if (!it.remote && !isUpdate) return;
    if (it.installing) {
        Notice(isUpdate ? QStringLiteral("正在更新“%1”…").arg(it.name)
                        : QStringLiteral("正在安装“%1”…").arg(it.name),
               false);
        return;
    }
    if (isUpdate) {
        /* 热更新前让用户自己确认：明确告知版本变化、无需重启以及配置/数据保留。 */
        QMessageBox box(this);
        box.setWindowTitle(QStringLiteral("更新插件"));
        box.setIcon(QMessageBox::Question);
        const QString verFrom = it.version.isEmpty() ? QStringLiteral("当前版本")
                                                      : QStringLiteral("v") + it.version;
        const QString verTo = it.updateVersion.isEmpty() ? QStringLiteral("最新版本")
                                                          : QStringLiteral("v") + it.updateVersion;
        box.setText(QStringLiteral("把“%1”从 %2 更新到 %3？").arg(it.name, verFrom, verTo));
        QString info = QStringLiteral(
            "更新时会在后台下载并校验新版本，完成后插件自动换成新版并恢复原来的启用状态，"
            "不需要退出蜗牛快搜；配置和个人数据都会保留。");
        if (it.updateSourceChanged) {
            const QString oldSrc = it.official ? QStringLiteral("官方") : QStringLiteral("第三方");
            const QString newSrc = it.updateOfficial ? QStringLiteral("官方") : QStringLiteral("第三方");
            if (it.official != it.updateOfficial) {
                info += QStringLiteral("\n\n注意：商城中的新版本来源为「%1」，与当前已安装版本的「%2」不同；"
                                       "更新后来源标识会变为「%1」。")
                            .arg(newSrc, oldSrc);
            } else {
                info += QStringLiteral("\n\n注意：商城中的新版本作者为「%1」，与当前已安装版本的作者不同，"
                                       "请确认来源可信后再更新。")
                            .arg(it.updateAuthor.isEmpty() ? QStringLiteral("未知") : it.updateAuthor);
            }
            if (it.official && !it.updateOfficial) box.setIcon(QMessageBox::Warning);
        }
        box.setInformativeText(info);
        QAbstractButton* goBtn = box.addButton(QStringLiteral("立即更新"), QMessageBox::AcceptRole);
        QAbstractButton* laterBtn = box.addButton(QStringLiteral("暂不更新"), QMessageBox::RejectRole);
        box.setDefaultButton(qobject_cast<QPushButton*>(laterBtn));
        box.exec();
        if (box.clickedButton() != goBtn) return;
    }
    QString err;
    PluginMarketService& market = PluginMarketService::Instance();
    const bool started = isUpdate ? market.Update(it.id, &err) : market.Install(it.id, &err);
    if (!started) {
        Notice(err.isEmpty() ? (isUpdate ? QStringLiteral("无法开始更新")
                                         : QStringLiteral("无法开始安装"))
                             : err,
               true);
    } else if (isUpdate) {
        Notice(QStringLiteral("正在下载并更新“%1”至 v%2，无需退出…")
                   .arg(it.name, it.updateVersion),
               false);
    } else {
        Notice(QStringLiteral("正在下载安装“%1”…").arg(it.name), false);
    }
    update();
}

int XjsMarketWindow::BuildIntroBlocks(const QString& text, int errH) {
    m_introBlocks.clear();
    m_introImageRects.clear();
    m_introImageUrls.clear();
    const QFont base = font();
    const QFont body = FontOf(base, 13);
    const QFont h1 = FontOf(base, 17, QFont::DemiBold);
    const QFont h2 = FontOf(base, 15, QFont::DemiBold);
    const QFont h3 = FontOf(base, 13, QFont::DemiBold);
    const int cw = ContentW();
    const qreal x = 24;
    const qreal w = qMax(80, cw - 48);
    const int cardTop = 144;
    qreal y = cardTop + 46 + errH + (errH > 0 ? 8 : 0);
    bool any = false;
    QStringList para;

    auto flushPara = [&]() {
        if (para.isEmpty()) return;
        const QString joined = IntroPlainText(para.join(QLatin1Char('\n')).trimmed());
        para.clear();
        if (joined.isEmpty()) return;
        if (any) y += 8;
        const int h = TextHeight(joined, body, int(w));
        IntroBlock b;
        b.kind = IntroBlock::Paragraph;
        b.text = joined;
        b.rect = QRectF(x, y, w, h);
        m_introBlocks.append(b);
        y += h;
        any = true;
    };

    static const QRegularExpression imgRe(
        QStringLiteral("^!\\[([^\\]]*)\\]\\(([^)\\s]+)\\)$"));
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
        const QString t = line.trimmed();
        if (t.isEmpty()) {
            flushPara();
            continue;
        }
        const QRegularExpressionMatch im = imgRe.match(t);
        if (im.hasMatch()) {
            flushPara();
            const QString url = im.captured(2).trimmed();
            if (!url.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive) &&
                !url.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive))
                continue;
            const QString alt = IntroPlainText(im.captured(1).trimmed());
            if (any) y += 8;
            const QPixmap pm = m_imgCache.value(url);
            const bool failed = m_imgFailed.contains(url);
            qreal boxH = 220;
            QRectF imgRect;
            if (!pm.isNull()) {
                const qreal aspect = qreal(pm.height()) / qMax(1, pm.width());
                // 竖版截图（例如对话记录）按 380 高会压成很窄的一条，给它更高的上限。
                const qreal maxH = aspect > 1.1 ? kIntroImagePortraitMaxH : kIntroImageMaxH;
                boxH = qBound<qreal>(150.0, qMin<qreal>(maxH, w * aspect), maxH);
                const qreal scale = qMin(w / qMax(1, pm.width()),
                                         boxH / qMax(1, pm.height()));
                const qreal dw = pm.width() * scale;
                const qreal dh = pm.height() * scale;
                imgRect = QRectF(x + (w - dw) / 2.0, y + (boxH - dh) / 2.0, dw, dh);
            } else if (failed) {
                boxH = 88;
            }
            IntroBlock b;
            b.kind = IntroBlock::Image;
            b.url = url;
            b.text = alt;
            b.rect = QRectF(x, y, w, boxH);
            b.imageRect = imgRect;
            m_introBlocks.append(b);
            m_introImageRects.append(b.rect);
            m_introImageUrls.append(url);
            y += boxH;
            if (!alt.isEmpty()) y += 22;
            y += 10;
            any = true;
            continue;
        }
        int level = 0;
        QString ht = t;
        if (t.startsWith(QStringLiteral("### "))) {
            level = 3;
            ht = t.mid(4);
        } else if (t.startsWith(QStringLiteral("## "))) {
            level = 2;
            ht = t.mid(3);
        } else if (t.startsWith(QStringLiteral("# "))) {
            level = 1;
            ht = t.mid(2);
        }
        if (level > 0) {
            flushPara();
            const QString clean = IntroPlainText(ht.trimmed());
            if (clean.isEmpty()) continue;
            if (any) y += 12;
            const QFont hf = level == 1 ? h1 : (level == 2 ? h2 : h3);
            const int hh = TextHeight(clean, hf, int(w));
            IntroBlock b;
            b.kind = IntroBlock::Heading;
            b.level = level;
            b.text = clean;
            b.rect = QRectF(x, y, w, hh);
            m_introBlocks.append(b);
            y += hh + 4;
            any = true;
            continue;
        }
        if (t.startsWith(QStringLiteral("- ")) || t.startsWith(QStringLiteral("* ")) ||
            t.startsWith(QStringLiteral("• "))) {
            flushPara();
            const QString bt = IntroPlainText(t.mid(2).trimmed());
            if (bt.isEmpty()) continue;
            if (any) y += 5;
            const int bh = TextHeight(bt, body, int(w - 18));
            IntroBlock b;
            b.kind = IntroBlock::Bullet;
            b.text = bt;
            b.rect = QRectF(x + 18, y, w - 18, bh);
            m_introBlocks.append(b);
            y += bh;
            any = true;
            continue;
        }
        para << t;
    }
    flushPara();
    if (!any) {
        IntroBlock b;
        b.kind = IntroBlock::Paragraph;
        b.text = QStringLiteral("暂无简介");
        b.rect = QRectF(x, y, w, TextHeight(b.text, body, int(w)));
        m_introBlocks.append(b);
        y += b.rect.height();
    }
    return int(y + 16 - cardTop);
}

void XjsMarketWindow::DrawImageLoading(QPainter& p, const QRectF& rect, const QString& text) {
    if (rect.isEmpty()) return;
    const UiPalette c = Palette();
    const QFont base = font();
    const qreal radius = 8;
    const QColor bg = c.dark ? QColor(255, 255, 255, 10) : QColor(0, 0, 0, 8);
    p.save();
    p.setPen(QPen(c.stroke, 1));
    p.setBrush(bg);
    p.drawRoundedRect(rect, radius, radius);

    /* 一道柔和的高光从左到右扫过占位框，告诉用户“在加载，不是卡住了”。 */
    p.save();
    p.setClipPath(Rounded(rect.adjusted(1, 1, -1, -1), radius - 1), Qt::IntersectClip);
    const qreal bandW = qMax<qreal>(70.0, rect.width() * 0.34);
    const qreal travel = rect.width() + bandW * 2.0;
    const qreal t = qreal(m_imgSpinPhase) / 24.0;
    const qreal x0 = rect.left() - bandW + travel * t;
    QLinearGradient g(x0, 0, x0 + bandW, 0);
    const QColor hi = c.dark ? QColor(255, 255, 255, 22) : QColor(255, 255, 255, 170);
    QColor lo = hi;
    lo.setAlpha(0);
    g.setColorAt(0.0, lo);
    g.setColorAt(0.45, hi);
    g.setColorAt(0.55, hi);
    g.setColorAt(1.0, lo);
    p.fillRect(rect, g);
    p.restore();

    const bool compact = rect.height() < 150 || rect.width() < 240;
    const qreal R = compact ? 9.0 : 12.0;
    const QFont tf = FontOf(base, compact ? 11 : 12);
    const int dots = (m_imgSpinPhase / 3) % 4;
    const QString label = text + QString(dots, QLatin1Char('.'));
    const QFontMetrics fm(tf);
    const qreal blockH = R * 2 + 6 + fm.height();
    const qreal cy = rect.top() + (rect.height() - blockH) / 2.0 + R;
    const QPointF center(rect.center().x(), cy);
    const QRectF ring(center.x() - R, center.y() - R, R * 2, R * 2);

    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(WithAlpha(c.stroke, 150), 2.0));
    p.drawEllipse(ring);
    p.setPen(QPen(c.accent, 2.2, Qt::SolidLine, Qt::RoundCap));
    p.drawArc(ring, (90 - m_imgSpinPhase * 15) * 16, 100 * 16);

    p.setFont(tf);
    p.setPen(c.dim);
    const QRectF tr(rect.left() + 8, center.y() + R + 6, rect.width() - 16, fm.height());
    p.drawText(tr, Qt::AlignCenter, label);
    p.restore();
}

void XjsMarketWindow::DrawIntroBlocks(QPainter& p) {
    const UiPalette c = Palette();
    const QFont base = font();
    const QFont body = FontOf(base, 13);
    for (const IntroBlock& b : m_introBlocks) {
        switch (b.kind) {
        case IntroBlock::Paragraph:
            p.setFont(body);
            p.setPen(c.dim);
            p.drawText(b.rect, Qt::TextWordWrap | Qt::TextWrapAnywhere, b.text);
            break;
        case IntroBlock::Heading: {
            const QFont hf = b.level == 1 ? FontOf(base, 17, QFont::DemiBold)
                                          : (b.level == 2 ? FontOf(base, 15, QFont::DemiBold)
                                                          : FontOf(base, 13, QFont::DemiBold));
            p.setFont(hf);
            p.setPen(c.text);
            p.drawText(b.rect, Qt::TextWordWrap | Qt::TextWrapAnywhere, b.text);
            break;
        }
        case IntroBlock::Bullet: {
            p.setFont(body);
            p.setPen(c.accent);
            p.drawText(QRectF(b.rect.left() - 18, b.rect.top(), 14,
                              QFontMetrics(body).height()),
                       Qt::AlignLeft | Qt::AlignTop, QStringLiteral("•"));
            p.setPen(c.dim);
            p.drawText(b.rect, Qt::TextWordWrap | Qt::TextWrapAnywhere, b.text);
            break;
        }
        case IntroBlock::Image: {
            const QPixmap pm = m_imgCache.value(b.url);
            p.save();
            if (!pm.isNull()) {
                const QPainterPath clip = Rounded(b.imageRect, 8);
                p.setClipPath(clip, Qt::IntersectClip);
                p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                p.drawPixmap(b.imageRect, pm, QRectF(0, 0, pm.width(), pm.height()));
                p.restore();
                p.save();
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(c.stroke, 1));
                p.drawRoundedRect(b.imageRect, 8, 8);
            } else if (m_imgFailed.contains(b.url)) {
                const QColor bg = c.dark ? QColor(255, 255, 255, 10)
                                         : QColor(0, 0, 0, 8);
                p.setPen(QPen(c.stroke, 1));
                p.setBrush(bg);
                p.drawRoundedRect(b.rect, 8, 8);
                p.setFont(FontOf(base, 12));
                p.setPen(c.faint);
                p.drawText(b.rect, Qt::AlignCenter, QStringLiteral("配图加载失败 · 点击重试"));
            } else {
                DrawImageLoading(p, b.rect, QStringLiteral("正在加载配图"));
            }
            p.restore();
            if (!b.text.isEmpty()) {
                p.setFont(FontOf(base, 11));
                p.setPen(c.faint);
                p.drawText(QRectF(b.rect.left(), b.rect.bottom() + 4, b.rect.width(), 18),
                           Qt::AlignHCenter | Qt::AlignVCenter, b.text);
            }
            break;
        }
        }
    }
}

/* 配图/预览图点击后的窗内灯箱：直接使用已经加载的缓存图，不跳转浏览器。
   灯箱统一深色底，避免详情页浅色皮肤下半透明遮罩发白、工具条文字看不清。 */
void XjsMarketWindow::OpenImageZoom(const QString& url) {
    const QPixmap pm = m_imgCache.value(url);
    if (pm.isNull()) return;
    m_zoomRot = 0;
    if (!m_lightbox.Open(pm.toImage(), 0)) return;
    m_lightbox.SetFullRequest(0);
    ClearHover();
    update();
}

void XjsMarketWindow::DrawImageZoom(QPainter& p) {
    if (!m_lightbox.Active()) return;
    const UiPalette c = Palette();
    Skin lb = App::Get().skin;
    lb.bg1 = QColor(8, 10, 14);
    lb.panel2 = QColor(32, 35, 42);
    lb.border = QColor(78, 84, 94);
    lb.rowHover = QColor(255, 255, 255, 30);
    lb.text = QColor(245, 246, 248);
    lb.textDim = QColor(206, 210, 218);
    lb.textFaint = QColor(160, 166, 176);
    lb.accent = c.accent.lightness() > 140 ? c.accent : QColor(96, 165, 250);
    m_lightbox.Paint(p, 1.0, width(), height(), lb);

    const QString hint = QStringLiteral("点击空白处或按 Esc 关闭 · 滚轮缩放 · 按住图片拖动");
    const QFont hf = FontOf(font(), 12);
    const QFontMetrics fm(hf);
    const qreal tw = fm.horizontalAdvance(hint) + 24;
    const QRectF pill((width() - tw) / 2.0, 10, tw, 26);
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 150));
    p.drawRoundedRect(pill, 13, 13);
    p.setFont(hf);
    p.setPen(QColor(235, 238, 244));
    p.drawText(pill, Qt::AlignCenter, hint);
    p.restore();
}

void XjsMarketWindow::SyncImageSpin() {
    if (!m_imgSpinTimer) {
        m_imgSpinTimer = new QTimer(this);
        m_imgSpinTimer->setInterval(70);
        connect(m_imgSpinTimer, &QTimer::timeout, this, [this]() {
            if (m_imgLoading.isEmpty() || !IsDetail()) {
                m_imgSpinTimer->stop();
                return;
            }
            m_imgSpinPhase = (m_imgSpinPhase + 1) % 24;
            update();
        });
    }
    if (!m_imgLoading.isEmpty() && IsDetail()) {
        if (!m_imgSpinTimer->isActive()) m_imgSpinTimer->start();
    } else {
        m_imgSpinTimer->stop();
    }
}

void XjsMarketWindow::EnsurePreviewImages(const Item& it) {
    QStringList urls = it.shots;
    for (const QString& u : m_introImageUrls)
        if (!urls.contains(u)) urls.append(u);
    if (!it.videoCover.isEmpty()) urls.prepend(it.videoCover);
    if (urls.isEmpty()) {
        SyncImageSpin();
        return;
    }
    if (!m_imgNam) m_imgNam = new QNetworkAccessManager(this);
    for (const QString& raw : urls) {
        const QString url = raw.trimmed();
        if (url.isEmpty() || m_imgCache.contains(url) || m_imgLoading.contains(url) ||
            m_imgFailed.contains(url))
            continue;
        m_imgLoading.insert(url);
        QNetworkRequest req{QUrl(url)};
        // 网络慢时多等一会儿；等待期间占位框有加载动画，不会像卡死。
        req.setTransferTimeout(20000);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
        QNetworkReply* reply = m_imgNam->get(req);
        connect(reply, &QNetworkReply::finished, this, [this, reply, url]() {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const bool ok = reply->error() == QNetworkReply::NoError && status == 200;
            const QByteArray data = ok ? reply->readAll() : QByteArray();
            reply->deleteLater();
            m_imgLoading.remove(url);
            if (ok && !data.isEmpty() && data.size() <= 12 * 1024 * 1024) {
                QPixmap pm;
                if (pm.loadFromData(data) && !pm.isNull()) m_imgCache.insert(url, pm);
                else m_imgFailed.insert(url);
            } else {
                m_imgFailed.insert(url);
            }
            SyncImageSpin();
            // 图文介绍里的配图从占位高度变为真实比例后，概述卡和下方卡片都要跟着重排。
            if (IsDetail()) {
                const qreal keep = m_scroll;
                Layout();
                m_scroll = qBound<qreal>(0, keep, MaxScroll());
                update();
            } else {
                update();
            }
            SyncImageSpin();
        });
    }
    SyncImageSpin();
}

QPointF XjsMarketWindow::ContentPoint(const QPointF& pt) const {
    return QPointF(pt.x() - ContentX(), pt.y() - ContentTop() + m_scroll);
}

int XjsMarketWindow::RowAt(const QPointF& pt) const {
    // 滚出固定页头的内容不算命中：可见视口之外的“半行”不能点。
    if (pt.y() < ContentTop() || pt.y() >= height() - 16) return -1;
    if (pt.x() < ContentX() || pt.x() >= ContentX() + ContentW()) return -1;
    const QPointF cp = ContentPoint(pt);
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).rect.contains(cp)) return i;
    }
    return -1;
}

QRectF XjsMarketWindow::ScrollTrack() const {
    return QRectF(width() - 13, ContentTop() + 8, 4, height() - ContentTop() - 24);
}

QRectF XjsMarketWindow::ScrollThumb() const {
    const int maxScroll = MaxScroll();
    if (maxScroll <= 0) return QRectF();
    const QRectF track = ScrollTrack();
    const int viewport = height() - ContentTop() - 16;
    const qreal thumbH = qMax<qreal>(30.0, track.height() * viewport / qMax(1, m_contentH));
    const qreal y = track.top() + (track.height() - thumbH) * (qreal(m_scroll) / maxScroll);
    return QRectF(track.left(), y, track.width(), thumbH);
}

QJsonObject XjsMarketWindow::UiLayout() {
    Layout();   /* 现算一次，保证 m_rows / 各卡片矩形与当前尺寸一致 */
    QJsonObject o;
    o.insert(QStringLiteral("页"), QStringLiteral("插件商城"));
    o.insert(QStringLiteral("客户区"), QJsonArray{width(), height()});
    o.insert(QStringLiteral("滚动"), m_scroll);
    o.insert(QStringLiteral("最大滚动"), MaxScroll());
    o.insert(QStringLiteral("详情"), IsDetail());
    o.insert(QStringLiteral("分类"), CategoryTitle(m_cat));
    o.insert(QStringLiteral("商城状态"), PluginMarketService::Instance().Status());
    if (!PluginMarketService::Instance().ErrorText().isEmpty())
        o.insert(QStringLiteral("商城错误"), PluginMarketService::Instance().ErrorText());
    if (!PluginMarketService::Instance().InstallingId().isEmpty()) {
        o.insert(QStringLiteral("安装中"), PluginMarketService::Instance().InstallingId());
        o.insert(QStringLiteral("安装阶段"), PluginMarketService::Instance().InstallingPhase());
        o.insert(QStringLiteral("安装进度"), PluginMarketService::Instance().InstallingPercent());
        if (PluginMarketService::Instance().InstallingIsUpdate())
            o.insert(QStringLiteral("更新中"), PluginMarketService::Instance().InstallingId());
    }
    if (!m_detailId.isEmpty()) {
        o.insert(QStringLiteral("详情插件"), m_detailId);
        if (m_detailItem >= 0 && m_detailItem < m_all.size()) {
            const Item& dit = m_all.at(m_detailItem);
            o.insert(QStringLiteral("官方"), dit.official);
            o.insert(QStringLiteral("来源"), dit.official ? QStringLiteral("官方")
                                                           : QStringLiteral("第三方"));
            o.insert(QStringLiteral("插件分类"), CategoryLabel(dit));
            if (dit.updateAvailable) {
                o.insert(QStringLiteral("新版官方"), dit.updateOfficial);
                o.insert(QStringLiteral("来源变化"), dit.updateSourceChanged);
                o.insert(QStringLiteral("新版作者"), dit.updateAuthor);
            }
        }
    }
    if (!m_searchText.isEmpty()) o.insert(QStringLiteral("搜索"), m_searchText);
    auto rectJson = [](const QRectF& r) {
        QJsonArray a;
        a.append(r.x()); a.append(r.y()); a.append(r.width()); a.append(r.height());
        return a;
    };
    const QRectF viewport(ContentX(), ContentTop(), ContentW(),
                          qMax<qreal>(0, height() - ContentTop() - 16));
    auto contentToClient = [&](QRectF r) {
        r.translate(ContentX(), ContentTop() - m_scroll);
        return r;
    };
    auto baseCtl = [&](const QString& name, const QString& act, const QRectF& r) {
        QJsonObject c;
        c.insert(QStringLiteral("名称"), name);
        c.insert(QStringLiteral("动作"), act);
        c.insert(QStringLiteral("矩形"), rectJson(r));
        return c;
    };
    QJsonArray controls;
    for (int i = 0; i < m_navRects.size(); ++i) {
        QJsonObject c = baseCtl(CategoryTitle(i), QStringLiteral("点击"), m_navRects[i]);
        c.insert(QStringLiteral("分类"), i);
        c.insert(QStringLiteral("选中"), !IsDetail() && i == m_cat);
        controls.append(c);
    }
    controls.append(baseCtl(QStringLiteral("打开插件目录"), QStringLiteral("点击"), m_openDirRect));
    if (!IsDetail()) {
        controls.append(baseCtl(QStringLiteral("搜索框"), QStringLiteral("输入"), m_searchRect));
        if (!m_searchText.isEmpty())
            controls.append(baseCtl(QStringLiteral("清空搜索"), QStringLiteral("点击"), m_clearRect));
        if (m_showSummary)
            controls.append(baseCtl(QStringLiteral("打开插件目录（推荐卡）"),
                                    QStringLiteral("点击"), contentToClient(m_summaryLinkRect)));
        if (!m_retryRect.isEmpty())
            controls.append(baseCtl(QStringLiteral("重新加载"), QStringLiteral("点击"),
                                    contentToClient(m_retryRect)));
        for (int i = 0; i < m_rows.size(); ++i) {
            const RowHit& row = m_rows[i];
            if (row.item < 0 || row.item >= m_all.size()) continue;
            const Item& it = m_all[row.item];
            QJsonObject c = baseCtl(it.name, QStringLiteral("点击"), contentToClient(row.rect));
            c.insert(QStringLiteral("行"), i);
            c.insert(QStringLiteral("标识"), it.id);
            c.insert(QStringLiteral("官方"), it.official);
            c.insert(QStringLiteral("来源"), it.official ? QStringLiteral("官方")
                                                           : QStringLiteral("第三方"));
            c.insert(QStringLiteral("启用"), it.enabled);
            c.insert(QStringLiteral("精选"), row.featured);
            c.insert(QStringLiteral("可安装"), it.remote);
            c.insert(QStringLiteral("远程"), it.remote);
            c.insert(QStringLiteral("可更新"), it.updateAvailable);
            if (it.updateAvailable) c.insert(QStringLiteral("远程版本"), it.updateVersion);
            c.insert(QStringLiteral("安装中"), it.installing);
            if (it.remote || it.updateAvailable) {
                c.insert(QStringLiteral("安装阶段"), it.installing ? it.installPhase : QString());
                c.insert(QStringLiteral("安装进度"), it.installing ? it.installPercent : -1);
            }
            c.insert(QStringLiteral("版本"), it.version);
            if (!row.toggle.isEmpty())
                c.insert(QStringLiteral("开关"), rectJson(contentToClient(row.toggle)));
            if (!row.install.isEmpty())
                c.insert(QStringLiteral("安装按钮"), rectJson(contentToClient(row.install)));
            if (contentToClient(row.rect).intersects(viewport) == false)
                c.insert(QStringLiteral("屏幕外"), true);
            controls.append(c);
            if (!row.install.isEmpty()) {
                const bool isUpdate = !it.remote && it.updateAvailable;
                QJsonObject btn = baseCtl(
                    it.name + (isUpdate ? QStringLiteral("（更新）") : QStringLiteral("（安装）")),
                    QStringLiteral("点击"), contentToClient(row.install));
                btn.insert(QStringLiteral("行"), i);
                btn.insert(QStringLiteral("标识"), it.id);
                btn.insert(QStringLiteral("可安装"), it.remote);
                btn.insert(QStringLiteral("可更新"), isUpdate);
                btn.insert(QStringLiteral("安装中"), it.installing);
                btn.insert(QStringLiteral("安装阶段"), it.installing ? it.installPhase : QString());
                btn.insert(QStringLiteral("安装进度"), it.installing ? it.installPercent : -1);
                if (isUpdate) btn.insert(QStringLiteral("目标版本"), it.updateVersion);
                controls.append(btn);
            }
        }
    } else {
        controls.append(baseCtl(QStringLiteral("返回"), QStringLiteral("点击"), m_backRect));
        controls.append(baseCtl(QStringLiteral("面包屑"), QStringLiteral("点击"), m_crumbRect));
        if (!m_detailInstallRect.isEmpty() && m_detailItem >= 0) {
            const Item& it = m_all.at(m_detailItem);
            const bool isUpdate = !it.remote && it.updateAvailable;
            QJsonObject btn = baseCtl(
                it.installing
                    ? InstallButtonText(true, it.installPhase, it.installPercent, isUpdate)
                    : (it.remote ? QStringLiteral("安装插件") : QStringLiteral("更新插件")),
                QStringLiteral("点击"), m_detailInstallRect);
            btn.insert(QStringLiteral("标识"), it.id);
            btn.insert(QStringLiteral("可安装"), it.remote);
            btn.insert(QStringLiteral("可更新"), isUpdate);
            btn.insert(QStringLiteral("安装中"), it.installing);
            btn.insert(QStringLiteral("安装阶段"), it.installing ? it.installPhase : QString());
            btn.insert(QStringLiteral("安装进度"), it.installing ? it.installPercent : -1);
            controls.append(btn);
        }
        if (!m_detailUninstallRect.isEmpty())
            controls.append(baseCtl(QStringLiteral("卸载插件"), QStringLiteral("点击"),
                                    m_detailUninstallRect));
        if (!m_detailSwitchRect.isEmpty()) {
            QJsonObject sw = baseCtl(QStringLiteral("详情开关"), QStringLiteral("点击"),
                                      contentToClient(m_detailSwitchRect));
            if (m_detailItem >= 0 && m_detailItem < m_all.size())
                sw.insert(QStringLiteral("启用"), m_all.at(m_detailItem).enabled);
            controls.append(sw);
        }
        if (!m_overviewToggleRect.isEmpty()) {
            QJsonObject ov = baseCtl(QStringLiteral("概述"), QStringLiteral("点击"),
                                     contentToClient(m_overviewToggleRect));
            ov.insert(QStringLiteral("类型"), QStringLiteral("概述折叠"));
            ov.insert(QStringLiteral("展开"), m_overviewOpen);
            if (m_detailItem >= 0 && m_detailItem < m_all.size())
                ov.insert(QStringLiteral("已安装"), !m_all.at(m_detailItem).remote);
            controls.append(ov);
        }
        for (int i = 0; i < m_previewRects.size() && i < m_previewKeys.size(); ++i) {
            const QString key = m_previewKeys.at(i);
            const bool isVideo = key.startsWith(QStringLiteral("vid:"));
            QJsonObject ctl = baseCtl(isVideo ? QStringLiteral("播放演示视频")
                                               : QStringLiteral("预览图片 %1").arg(i + 1),
                                      QStringLiteral("点击"), contentToClient(m_previewRects.at(i)));
            ctl.insert(QStringLiteral("类型"), isVideo ? QStringLiteral("视频")
                                                       : QStringLiteral("图片"));
            ctl.insert(QStringLiteral("地址"), key.mid(4));
            controls.append(ctl);
        }
        for (int i = 0; i < m_introImageRects.size(); ++i) {
            QJsonObject ctl = baseCtl(QStringLiteral("介绍配图 %1").arg(i + 1),
                                      QStringLiteral("点击"),
                                      contentToClient(m_introImageRects.at(i)));
            ctl.insert(QStringLiteral("类型"), QStringLiteral("介绍配图"));
            ctl.insert(QStringLiteral("地址"), m_introImageUrls.value(i));
            controls.append(ctl);
        }
        for (int i = 0; i < m_cfgRows.size(); ++i) {
            const CfgRow& r = m_cfgRows.at(i);
            if (r.hidden) continue;
            if (r.kind == QStringLiteral("分组")) {
                QJsonObject ctl = baseCtl(r.name, QStringLiteral("配置"),
                                          contentToClient(r.rect));
                ctl.insert(QStringLiteral("类型"), r.kind);
                ctl.insert(QStringLiteral("键"), r.name);
                ctl.insert(QStringLiteral("行"), i);
                ctl.insert(QStringLiteral("折叠"), r.folded);
                if (contentToClient(r.rect).intersects(viewport) == false)
                    ctl.insert(QStringLiteral("屏幕外"), true);
                controls.append(ctl);
                continue;
            }
            if (!r.linkRects.isEmpty()) {
                for (int lr = 0; lr < r.linkRects.size(); ++lr) {
                    QJsonObject ctl = baseCtl(r.linkText, QStringLiteral("配置"),
                                              contentToClient(r.linkRects.at(lr)));
                    ctl.insert(QStringLiteral("类型"), QStringLiteral("说明链接"));
                    ctl.insert(QStringLiteral("链接"), r.linkUrl);
                    ctl.insert(QStringLiteral("行"), i);
                    if (r.linkRects.size() > 1) ctl.insert(QStringLiteral("段"), lr + 1);
                    controls.append(ctl);
                }
            }
            if (r.ctl.isEmpty()) continue;
            QJsonObject ctl = baseCtl(r.name.isEmpty() ? r.key : r.name,
                                      QStringLiteral("配置"), contentToClient(r.ctl));
            ctl.insert(QStringLiteral("类型"), r.kind);
            ctl.insert(QStringLiteral("键"), r.key);
            ctl.insert(QStringLiteral("值"), r.value);
            controls.append(ctl);
            if (r.kind == QStringLiteral("路径") && !r.browse.isEmpty()) {
                QJsonObject btn = baseCtl(r.name + QStringLiteral("（浏览）"),
                                          QStringLiteral("配置"), contentToClient(r.browse));
                btn.insert(QStringLiteral("类型"), QStringLiteral("路径浏览"));
                btn.insert(QStringLiteral("键"), r.key);
                btn.insert(QStringLiteral("值"), r.value);
                controls.append(btn);
            }
        }
    }
    if (!m_notice.isEmpty())
        controls.append(baseCtl(QStringLiteral("关闭提示"), QStringLiteral("点击"), m_noticeCloseRect));
    o.insert(QStringLiteral("控件"), controls);
    if (const QJsonObject menu = XjsMenu::ActiveProbeJson(); !menu.isEmpty())
        o.insert(QStringLiteral("菜单"), menu);
    return o;
}

void XjsMarketWindow::UpdateHover(const QPointF& pt) {
    if (m_lightbox.Active()) return;
    const int oldNav = m_hoverNav;
    const int oldRow = m_hoverRow;
    const int oldToggle = m_hoverToggleRow;
    const int oldInstall = m_hoverInstallRow;
    const bool oldBack = m_hoverBack, oldCrumb = m_hoverCrumb;
    const bool oldOpenDir = m_hoverOpenDir, oldClear = m_hoverClear;
    const bool oldSummary = m_hoverSummaryLink;
    const bool oldRetry = m_hoverRetry;
    const bool oldNotice = m_hoverNoticeClose, oldSb = m_hoverSb;
    const bool oldDS = m_hoverDetailSwitch;
    const bool oldDI = m_hoverDetailInstall;
    const bool oldDU = m_hoverDetailUninstall;
    const bool oldIntroImg = m_hoverIntroImg;
    const bool oldOverview = m_hoverOverviewToggle;
    const int oldCfgGroup = m_hoverCfgGroup;
    const int oldCfgLink = m_hoverCfgLink;

    m_hoverNav = -1;
    m_hoverRow = -1;
    m_hoverToggleRow = -1;
    m_hoverInstallRow = -1;
    m_hoverCfgGroup = -1;
    m_hoverCfgLink = -1;
    m_hoverBack = m_hoverCrumb = m_hoverOpenDir = m_hoverClear = m_hoverNoticeClose = false;
    m_hoverSummaryLink = false;
    m_hoverRetry = false;
    m_hoverSb = m_hoverDetailSwitch = m_hoverDetailInstall = m_hoverDetailUninstall =
        m_hoverIntroImg = m_hoverOverviewToggle = false;

    if (!m_notice.isEmpty() && m_noticeCloseRect.contains(pt)) m_hoverNoticeClose = true;
    if (MaxScroll() > 0 && ScrollThumb().adjusted(-4, -2, 4, 2).contains(pt)) m_hoverSb = true;

    for (int i = 0; i < m_navRects.size(); ++i) {
        if (m_navRects.at(i).contains(pt)) {
            m_hoverNav = i;
            break;
        }
    }
    if (m_openDirRect.contains(pt)) m_hoverOpenDir = true;
    if (IsDetail() && m_backRect.contains(pt)) m_hoverBack = true;
    if (IsDetail() && m_crumbRect.contains(pt)) m_hoverCrumb = true;
    if (IsDetail() && !m_detailInstallRect.isEmpty() && m_detailInstallRect.contains(pt))
        m_hoverDetailInstall = true;
    if (IsDetail() && !m_detailUninstallRect.isEmpty() && m_detailUninstallRect.contains(pt))
        m_hoverDetailUninstall = true;

    if (IsDetail()) {
        const QPointF cp = ContentPoint(pt);
        if (!m_overviewToggleRect.isEmpty() && m_overviewToggleRect.contains(cp))
            m_hoverOverviewToggle = true;
        for (const QRectF& r : m_introImageRects)
            if (r.contains(cp)) {
                m_hoverIntroImg = true;
                break;
            }
        if (!m_hoverIntroImg) {
            for (int i = 0; i < m_previewRects.size() && i < m_previewKeys.size(); ++i) {
                if (m_previewKeys.at(i).startsWith(QStringLiteral("img:")) &&
                    m_previewRects.at(i).contains(cp)) {
                    m_hoverIntroImg = true;   /* 图片可点击放大；视频仍保持原动作 */
                    break;
                }
            }
        }
        if (!m_detailSwitchRect.isEmpty() && m_detailSwitchRect.contains(cp) && m_detailItem >= 0)
            m_hoverDetailSwitch = true;
        if (!m_cfgCard.isEmpty() && m_cfgCard.contains(cp)) {
            const int cfg = CfgRowAt(cp);
            if (cfg >= 0 && m_cfgRows.at(cfg).kind == QStringLiteral("分组"))
                m_hoverCfgGroup = cfg;
            if (cfg >= 0) {
                for (const QRectF& lr : m_cfgRows.at(cfg).linkRects)
                    if (lr.contains(cp)) {
                        m_hoverCfgLink = cfg;
                        break;
                    }
            }
        }
    } else {
        if (!m_searchText.isEmpty() && !m_clearRect.isEmpty() && m_clearRect.contains(pt)) m_hoverClear = true;
        if (m_showSummary && m_summaryLinkRect.contains(ContentPoint(pt))) m_hoverSummaryLink = true;
        if (!m_retryRect.isEmpty() && m_retryRect.contains(ContentPoint(pt))) m_hoverRetry = true;
        const int r = RowAt(pt);
        if (r >= 0) {
            m_hoverRow = r;
            const QPointF cp = ContentPoint(pt);
            if (!m_rows.at(r).featured && m_rows.at(r).toggle.contains(cp))
                m_hoverToggleRow = r;
            if (!m_rows.at(r).featured && m_rows.at(r).install.contains(cp))
                m_hoverInstallRow = r;
        }
    }

    if (oldNav != m_hoverNav || oldRow != m_hoverRow || oldToggle != m_hoverToggleRow ||
        oldInstall != m_hoverInstallRow ||
        oldBack != m_hoverBack || oldCrumb != m_hoverCrumb ||
        oldOpenDir != m_hoverOpenDir || oldClear != m_hoverClear ||
        oldSummary != m_hoverSummaryLink || oldRetry != m_hoverRetry ||
        oldNotice != m_hoverNoticeClose || oldSb != m_hoverSb ||
        oldDS != m_hoverDetailSwitch || oldDI != m_hoverDetailInstall ||
        oldDU != m_hoverDetailUninstall || oldIntroImg != m_hoverIntroImg ||
        oldOverview != m_hoverOverviewToggle ||
        oldCfgGroup != m_hoverCfgGroup || oldCfgLink != m_hoverCfgLink) {
        UpdateCursor();
        update();
    }
}

void XjsMarketWindow::ClearHover() {
    if (m_hoverNav == -1 && m_hoverRow == -1 && !m_hoverBack && !m_hoverCrumb &&
        !m_hoverOpenDir && !m_hoverSummaryLink && !m_hoverClear && !m_hoverNoticeClose &&
        !m_hoverRetry && !m_hoverSb && !m_hoverDetailSwitch && !m_hoverDetailInstall &&
        !m_hoverDetailUninstall && !m_hoverIntroImg && !m_hoverOverviewToggle &&
        m_hoverToggleRow == -1 && m_hoverInstallRow == -1 &&
        m_hoverCfgGroup == -1 && m_hoverCfgLink == -1) return;
    m_hoverNav = m_hoverRow = m_hoverToggleRow = m_hoverInstallRow = m_hoverCfgGroup = m_hoverCfgLink = -1;
    m_hoverBack = m_hoverCrumb = m_hoverOpenDir = m_hoverSummaryLink = m_hoverClear =
        m_hoverNoticeClose = m_hoverRetry = false;
    m_hoverSb = m_hoverDetailSwitch = m_hoverDetailInstall = m_hoverDetailUninstall =
        m_hoverIntroImg = m_hoverOverviewToggle = false;
    unsetCursor();
    update();
}

void XjsMarketWindow::UpdateCursor() {
    const bool hand = m_hoverNav >= 0 || m_hoverRow >= 0 || m_hoverToggleRow >= 0 ||
                      m_hoverInstallRow >= 0 ||
                      m_hoverBack || m_hoverCrumb || m_hoverOpenDir || m_hoverSummaryLink ||
                      m_hoverRetry || m_hoverClear || m_hoverNoticeClose || m_hoverDetailSwitch ||
                      m_hoverDetailInstall || m_hoverDetailUninstall || m_hoverIntroImg ||
                      m_hoverOverviewToggle || m_hoverCfgGroup >= 0 || m_hoverCfgLink >= 0;
    if (hand) setCursor(Qt::PointingHandCursor);
    else unsetCursor();
}

void XjsMarketWindow::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    DrawBackground(p);
    DrawRail(p);
    DrawHeader(p);

    p.save();
    const int top = ContentTop();
    const int bottom = height() - 16;
    p.translate(ContentX(), top - m_scroll);
    p.setClipRect(QRectF(0, m_scroll, ContentW(), qMax(0, bottom - top)));
    if (IsDetail()) DrawDetailContent(p);
    else DrawGridContent(p);
    p.restore();

    // 内容向上滚到固定页头下面时，用一小段背景渐隐盖住被裁断的半行文字。
    if (m_scroll > 0) {
        const UiPalette c = Palette();
        const int fadeTop = ContentTop();
        QLinearGradient fade(0, fadeTop, 0, fadeTop + 22);
        QColor base = c.bgTop;
        base.setAlpha(245);
        fade.setColorAt(0, base);
        base.setAlpha(0);
        fade.setColorAt(1, base);
        p.fillRect(QRectF(ContentX(), fadeTop, ContentW() + 8, 22), fade);
    }

    DrawScrollbar(p);
    DrawNotice(p);
    DrawImageZoom(p);
}

void XjsMarketWindow::DrawBackground(QPainter& p) {
    const UiPalette c = Palette();
    QLinearGradient g(0, 0, 0, height());
    g.setColorAt(0, c.bgTop);
    g.setColorAt(1, c.bgBottom);
    p.fillRect(rect(), g);
}

void XjsMarketWindow::DrawRail(QPainter& p) {
    const UiPalette c = Palette();
    const int rw = RailWidth();
    p.fillRect(QRectF(0, 0, rw, height()), c.rail);
    p.setPen(QPen(c.stroke, 1));
    p.drawLine(QPointF(rw, 0), QPointF(rw, height()));

    const QFont base = font();
    const QFont smallFont = FontOf(base, 11);

    if (IsDetail()) {
        /* 导航不是主操作：常态只留箭头与文字，悬停才浮出一层淡底；靶区仍是整颗按钮。 */
        if (m_hoverBack) {
            p.setPen(Qt::NoPen);
            p.setBrush(c.cardHover);
            p.drawRoundedRect(m_backRect, 7, 7);
        }
        DrawBackGlyph(p, QPointF(m_backRect.left() + 15, m_backRect.center().y()),
                      m_hoverBack ? c.text : c.dim);
        p.setFont(FontOf(base, 12));
        p.setPen(m_hoverBack ? c.text : c.dim);
        p.drawText(QRectF(m_backRect.left() + 30, m_backRect.top(),
                          m_backRect.width() - 34, m_backRect.height()),
                   Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("插件商城"));
    } else {
        p.setFont(FontOf(base, 12));
        p.setPen(c.faint);
        p.drawText(QRectF(24, 16, rw - 48, 30), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("插件商城"));
    }

    // 品牌块（照 WinUI 设置页的账户块）
    const QRectF avatar(24, 76, 50, 50);
    QLinearGradient ag(avatar.topLeft(), avatar.bottomRight());
    ag.setColorAt(0, c.accent);
    ag.setColorAt(1, c.accent2);
    p.setPen(Qt::NoPen);
    p.setBrush(ag);
    p.drawRoundedRect(avatar, 25, 25);
    DrawSquares(p, QRectF(avatar.left() + 15, avatar.top() + 15, 20, 20), QColor(255, 255, 255), 2.0);

    p.setFont(FontOf(base, 15, QFont::DemiBold));
    p.setPen(c.text);
    p.drawText(QRectF(86, 78, rw - 100, 24), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("蜗牛快搜"));
    p.setFont(FontOf(base, 11));
    p.setPen(c.faint);
    p.drawText(QRectF(86, 101, rw - 100, 20), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("本地插件库"));

    p.setFont(FontOf(base, 11));
    p.setPen(c.faint);
    p.drawText(QRectF(24, 176, rw - 48, 20), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("浏览"));

    const QStringList labels = {QStringLiteral("可安装与更新"), QStringLiteral("已安装"),
                                QStringLiteral("全部插件"), QStringLiteral("预览与图表"),
                                QStringLiteral("侧边栏"), QStringLiteral("文件与磁盘"),
                                QStringLiteral("搜索与连接"), QStringLiteral("AI 与自动化"),
                                QStringLiteral("需要处理")};
    const int iconKinds[] = {6, 1, 0, 4, 8, 3, 7, 1, 5};
    int counts[CatCount] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
    for (const Item& it : m_all) {
        ++counts[CatAll];
        if (it.remote) {
            ++counts[CatAvailable];
        } else {
            ++counts[CatInstalled];
            if (it.updateAvailable) ++counts[CatAvailable];
            if (!it.error.isEmpty()) ++counts[CatError];
        }
        const int itemCat = ItemCategory(it);
        if (itemCat >= 0 && itemCat < CatCount) ++counts[itemCat];
    }

    for (int i = 0; i < m_navRects.size(); ++i) {
        const QRectF r = m_navRects.at(i);
        const bool selected = !IsDetail() && (m_cat == i);
        const bool hot = (m_hoverNav == i);
        if (selected || hot) {
            p.setPen(Qt::NoPen);
            // WinUI 的选中项是中性浅底 + 左侧强调色小竖条，不是整行着色。
            p.setBrush(c.cardHover);
            p.drawRoundedRect(r, 6, 6);
        }
        if (selected) {
            p.setPen(Qt::NoPen);
            p.setBrush(c.accent);
            p.drawRoundedRect(QRectF(r.left() + 2, r.center().y() - 9, 3, 18), 1.5, 1.5);
        }
        const QColor fg = (selected || hot) ? c.text : c.dim;
        DrawIcon(p, QRectF(r.left() + 13, r.center().y() - 9, 18, 18), iconKinds[i], fg);
        p.setFont(FontOf(base, 13, selected ? QFont::DemiBold : QFont::Normal));
        p.setPen(fg);
        p.drawText(QRectF(r.left() + 40, r.top(), r.width() - 88, r.height()),
                   Qt::AlignLeft | Qt::AlignVCenter, labels.at(i));
        p.setFont(smallFont);
        p.setPen(c.faint);
        p.drawText(QRectF(r.right() - 46, r.top(), 32, r.height()),
                   Qt::AlignRight | Qt::AlignVCenter, QString::number(counts[i]));
    }

    p.setPen(QPen(c.stroke, 1));
    p.drawLine(QPointF(16, height() - 112), QPointF(rw - 16, height() - 112));

    const QRectF openRect = m_openDirRect;
    if (m_hoverOpenDir) {
        p.setPen(Qt::NoPen);
        p.setBrush(c.cardHover);
        p.drawRoundedRect(openRect, 6, 6);
    }
    DrawFolderGlyph(p, QRectF(openRect.left() + 12, openRect.center().y() - 9, 18, 18),
                    m_hoverOpenDir ? c.text : c.dim);
    p.setFont(FontOf(base, 12));
    p.setPen(m_hoverOpenDir ? c.text : c.dim);
    p.drawText(QRectF(openRect.left() + 40, openRect.top(), openRect.width() - 48, openRect.height()),
               Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("打开插件目录"));

    int loaded = 0, enabled = 0, installed = 0;
    for (const Item& it : m_all) {
        if (it.remote) continue;
        ++installed;
        if (it.loaded) ++loaded;
        if (it.enabled) ++enabled;
    }
    p.setFont(FontOf(base, 10));
    p.setPen(c.faint);
    p.drawText(QRectF(24, height() - 40, rw - 48, 20), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("%1 个插件 · %2 个已启用 · %3 个已加载")
                   .arg(installed)
                   .arg(enabled)
                   .arg(loaded));
}

void XjsMarketWindow::DrawHeader(QPainter& p) {
    const UiPalette c = Palette();
    const QFont base = font();
    const int cx = ContentX();
    const int cw = ContentW();

    if (IsDetail()) {
        const QFont crumbFont = FontOf(base, 12);
        p.setFont(crumbFont);
        p.setPen(m_hoverCrumb ? c.text : c.faint);
        p.drawText(m_crumbRect, Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("插件商城"));
        const int crumbW = QFontMetrics(crumbFont).horizontalAdvance(QStringLiteral("插件商城"));
        p.setPen(c.faint);
        p.drawText(QRectF(cx + crumbW + 8, 16, cw - crumbW - 8, 30),
                   Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("›  插件详情"));
        const QString name = (m_detailItem >= 0) ? m_all.at(m_detailItem).name : m_detailId;
        qreal titleRight = cx + cw;
        if (!m_detailUninstallRect.isEmpty()) titleRight = qMin(titleRight, m_detailUninstallRect.left());
        if (!m_detailInstallRect.isEmpty()) titleRight = qMin(titleRight, m_detailInstallRect.left());
        const int nameW = qMax(160, int(titleRight - cx - 16));
        p.setFont(FontOf(base, 28, QFont::DemiBold));
        p.setPen(c.text);
        p.drawText(QRectF(cx, 66, nameW, 42), Qt::AlignLeft | Qt::AlignVCenter,
                   ElideText(name, FontOf(base, 28, QFont::DemiBold), nameW));
        QString meta;
        if (m_detailItem >= 0) {
            const Item& it = m_all.at(m_detailItem);
            meta = CategoryLabel(it);
            if (!it.version.isEmpty()) meta += QStringLiteral("  ·  v") + it.version;
            if (!it.author.isEmpty()) meta += QStringLiteral("  ·  ") + it.author;
        } else {
            meta = m_detailId;
        }
        p.setFont(FontOf(base, 12));
        p.setPen(c.faint);
        p.drawText(QRectF(cx, 112, nameW, 24), Qt::AlignLeft | Qt::AlignVCenter,
                   ElideText(meta, FontOf(base, 12), nameW));
        if (!m_detailInstallRect.isEmpty() && m_detailItem >= 0) {
            const Item& it = m_all.at(m_detailItem);
            p.setPen(Qt::NoPen);
            p.setBrush(it.installing ? c.strokeStrong
                                     : (m_hoverDetailInstall ? c.accent2 : c.accent));
            p.drawRoundedRect(m_detailInstallRect, m_detailInstallRect.height() / 2,
                              m_detailInstallRect.height() / 2);
            p.setFont(FontOf(base, 12, QFont::DemiBold));
            p.setPen(it.installing ? c.dim : c.onAccent);
            p.drawText(m_detailInstallRect, Qt::AlignCenter,
                       InstallButtonText(it.installing, it.installPhase, it.installPercent,
                                         !it.remote));
        }
        if (!m_detailUninstallRect.isEmpty()) {
            /* 危险红淡底药丸：与启用/停用分开，右缘和资料卡对齐；悬停加深一档。 */
            p.setPen(Qt::NoPen);
            p.setBrush(m_hoverDetailUninstall ? WithAlpha(c.err, 64) : c.errSoft);
            p.drawRoundedRect(m_detailUninstallRect, m_detailUninstallRect.height() / 2,
                              m_detailUninstallRect.height() / 2);
            p.setFont(FontOf(base, 12, QFont::DemiBold));
            p.setPen(c.err);
            p.drawText(m_detailUninstallRect, Qt::AlignCenter, QStringLiteral("卸载插件"));
        }
    } else {
        p.setFont(FontOf(base, 28, QFont::DemiBold));
        p.setPen(c.text);
        p.drawText(QRectF(cx, 66, cw, 42), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("插件商城"));
        int loaded = 0;
        for (const Item& it : m_all) if (it.loaded) ++loaded;
        p.setFont(FontOf(base, 12));
        p.setPen(c.faint);
        p.drawText(QRectF(cx, 112, cw, 24), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("浏览、安装和管理本机插件 · 已加载 %1 个").arg(loaded));

        p.setPen(QPen(c.stroke, 1));
        p.setBrush(c.card);
        p.drawRoundedRect(m_searchRect, 8, 8);
        if (m_searchFocused) {
            p.setPen(QPen(c.accent, 2));
            p.drawLine(QPointF(m_searchRect.left() + 12, m_searchRect.bottom() - 1),
                       QPointF(m_searchRect.right() - 12, m_searchRect.bottom() - 1));
        }
        DrawSearchGlyph(p, QPointF(m_searchRect.left() + 18, m_searchRect.center().y()),
                        m_searchFocused ? c.accent : c.faint);
        if (!m_searchText.isEmpty()) {
            if (m_hoverClear) {
                p.setPen(Qt::NoPen);
                p.setBrush(c.cardHover);
                p.drawRoundedRect(m_clearRect, 4, 4);
            }
            DrawCloseGlyph(p, m_clearRect.center(), m_hoverClear ? c.text : c.faint, 8);
        }
    }

    p.setPen(QPen(c.stroke, 1));
    p.drawLine(QPointF(cx, 148), QPointF(width() - kSide + 8, 148));
}

void XjsMarketWindow::DrawGridContent(QPainter& p) {
    const UiPalette c = Palette();
    const QFont base = font();

    if (m_showSummary) DrawSummary(p);

    if (m_showFeatured && !m_featuredCard.isEmpty()) {
        DrawCardHeader(p, m_featuredCard, QStringLiteral("推荐插件"),
                       QStringLiteral("常用且已启用的插件"), FeaturedItems().size());
        p.save();
        p.setClipPath(Rounded(m_featuredCard, kCardRadius), Qt::IntersectClip);
        const int start = 0;
        for (int i = 0; i < m_rows.size(); ++i) {
            if (!m_rows.at(i).featured) break;
            if (i > start) {
                p.setPen(QPen(c.stroke, 1));
                p.drawLine(QPointF(m_rows.at(i).rect.left() + 64, m_rows.at(i).rect.top()),
                           QPointF(m_rows.at(i).rect.right() - 16, m_rows.at(i).rect.top()));
            }
            DrawRow(p, m_rows.at(i), m_all.at(m_rows.at(i).item));
        }
        p.restore();
    }

    DrawCardHeader(p, m_allCard, m_listTitle, m_listSubtitle, m_view.size());
    p.save();
    p.setClipPath(Rounded(m_allCard, kCardRadius), Qt::IntersectClip);
    if (m_view.isEmpty()) {
        const QRectF empty(m_allCard.left(), m_allCard.top() + kCardHeader,
                           m_allCard.width(), m_retryRect.isNull() ? 72 : 64);
        p.setFont(FontOf(base, 13));
        p.setPen(c.faint);
        QString emptyText = m_searchText.isEmpty() ? QStringLiteral("这个分类下没有插件")
                                                   : QStringLiteral("没有找到匹配的插件");
        if (m_searchText.isEmpty() && m_cat == CatAvailable) {
            const PluginMarketService& market = PluginMarketService::Instance();
            if (market.Status() == QLatin1String("loading"))
                emptyText = QStringLiteral("正在从插件商城获取匹配当前平台的插件…");
            else if (market.Status() == QLatin1String("error"))
                emptyText = QStringLiteral("暂时连不上插件商城，请检查网络后重试");
            else if (market.Status() == QLatin1String("ready"))
                emptyText = QStringLiteral("当前平台与宿主版本下没有可安装的插件，且本机插件都是最新版");
        }
        p.drawText(empty, Qt::AlignCenter | Qt::TextWordWrap, emptyText);
        if (!m_retryRect.isEmpty()) {
            p.setPen(Qt::NoPen);
            p.setBrush(m_hoverRetry ? c.accent2 : c.accent);
            p.drawRoundedRect(m_retryRect, 6, 6);
            p.setFont(FontOf(base, 12, QFont::DemiBold));
            p.setPen(c.onAccent);
            p.drawText(m_retryRect, Qt::AlignCenter, QStringLiteral("重新加载"));
        }
    } else {
        int seen = 0;
        for (int i = 0; i < m_rows.size(); ++i) {
            if (m_rows.at(i).featured) continue;
            if (seen > 0) {
                p.setPen(QPen(c.stroke, 1));
                p.drawLine(QPointF(m_rows.at(i).rect.left() + 64, m_rows.at(i).rect.top()),
                           QPointF(m_rows.at(i).rect.right() - 16, m_rows.at(i).rect.top()));
            }
            DrawRow(p, m_rows.at(i), m_all.at(m_rows.at(i).item));
            ++seen;
        }
    }
    p.restore();
}

void XjsMarketWindow::DrawSummary(QPainter& p) {
    const UiPalette c = Palette();
    const QFont base = font();
    const QRectF& sr = m_summaryRect;

    /* 品牌图标块收小：它只是页头标识，不能比下面的插件行还抢眼。 */
    const QRectF art(sr.left(), sr.top() + 10, 56, 56);
    QLinearGradient g(art.topLeft(), art.bottomRight());
    g.setColorAt(0, c.accent2);
    g.setColorAt(1, c.accent);
    p.setPen(Qt::NoPen);
    p.setBrush(g);
    p.drawRoundedRect(art, 8, 8);
    DrawSquares(p, QRectF(art.left() + 14, art.top() + 14, 28, 28), QColor(255, 255, 255), 2.4);

    int total = 0;
    int loaded = 0, enabled = 0, errors = 0;
    for (const Item& it : m_all) {
        if (it.remote) continue;
        ++total;
        if (it.loaded) ++loaded;
        if (it.enabled) ++enabled;
        if (!it.error.isEmpty()) ++errors;
    }

    p.setFont(FontOf(base, 18, QFont::DemiBold));
    p.setPen(c.text);
    p.drawText(QRectF(sr.left() + 80, sr.top() + 2, sr.width() - 404, 28),
               Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("蜗牛快搜插件库"));
    p.setFont(FontOf(base, 12));
    p.setPen(c.dim);
    p.drawText(QRectF(sr.left() + 80, sr.top() + 31, sr.width() - 404, 22),
               Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("本机 %1 个插件 · %2 个已加载").arg(total).arg(loaded));
    p.setFont(FontOf(base, 12));
    p.setPen(m_hoverSummaryLink ? c.text : c.accent);
    p.drawText(m_summaryLinkRect, Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("打开插件目录"));

    if (sr.width() > 660) {
        const qreal right = sr.right();
        const QRectF s1(right - 300, sr.top() + 10, 132, 52);
        DrawIcon(p, QRectF(s1.left(), s1.top() + 4, 22, 22), 1, c.accent);
        p.setFont(FontOf(base, 13));
        p.setPen(c.text);
        p.drawText(QRectF(s1.left() + 32, s1.top(), 100, 22), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("已启用"));
        p.setFont(FontOf(base, 11));
        p.setPen(c.faint);
        p.drawText(QRectF(s1.left() + 32, s1.top() + 23, 100, 20), Qt::AlignLeft | Qt::AlignVCenter,
                   CountText(enabled));

        const QRectF s2(right - 150, sr.top() + 10, 132, 52);
        DrawIcon(p, QRectF(s2.left(), s2.top() + 4, 22, 22), 5, errors > 0 ? c.warn : c.faint);
        p.setFont(FontOf(base, 13));
        p.setPen(c.text);
        p.drawText(QRectF(s2.left() + 32, s2.top(), 100, 22), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("需要处理"));
        p.setFont(FontOf(base, 11));
        p.setPen(c.faint);
        p.drawText(QRectF(s2.left() + 32, s2.top() + 23, 100, 20), Qt::AlignLeft | Qt::AlignVCenter,
                   CountText(errors));
    }
}

void XjsMarketWindow::DrawCardHeader(QPainter& p, const QRectF& card, const QString& title,
                                     const QString& subtitle, int count) {
    const UiPalette c = Palette();
    const QFont base = font();
    p.setPen(QPen(c.stroke, 1));
    p.setBrush(c.card);
    p.drawRoundedRect(card, kCardRadius, kCardRadius);

    p.setFont(FontOf(base, 15, QFont::DemiBold));
    p.setPen(c.text);
    p.drawText(QRectF(card.left() + 24, card.top() + 10, card.width() - 140, 30),
               Qt::AlignLeft | Qt::AlignVCenter, ElideText(title, FontOf(base, 15, QFont::DemiBold),
                                                         int(card.width()) - 150));
    p.setFont(FontOf(base, 11));
    p.setPen(c.faint);
    p.drawText(QRectF(card.left() + 24, card.top() + 38, card.width() - 140, 20),
               Qt::AlignLeft | Qt::AlignVCenter, ElideText(subtitle, FontOf(base, 11), int(card.width()) - 150));
    p.setFont(FontOf(base, 12));
    p.setPen(c.faint);
    p.drawText(QRectF(card.right() - 100, card.top() + 10, 76, 32),
               Qt::AlignRight | Qt::AlignVCenter, CountText(count));
}

QSizeF XjsMarketWindow::SourceBadgeSize(bool official, int px) const {
    const QFont f = FontOf(font(), px, QFont::DemiBold);
    const QFontMetrics fm(f);
    const QString text = official ? QStringLiteral("官方") : QStringLiteral("第三方");
    return QSizeF(fm.horizontalAdvance(text) + 16, 18);
}

QRectF XjsMarketWindow::DrawSourceBadge(QPainter& p, const QPointF& topLeft, bool official,
                                        int px) {
    const UiPalette c = Palette();
    const QFont f = FontOf(font(), px, QFont::DemiBold);
    const QString text = official ? QStringLiteral("官方") : QStringLiteral("第三方");
    const QSizeF sz = SourceBadgeSize(official, px);
    const QRectF r(topLeft, sz);
    const QColor bg = official ? WithAlpha(c.accent, c.dark ? 46 : 26)
                               : WithAlpha(c.stroke, c.dark ? 150 : 110);
    const QColor border = official ? WithAlpha(c.accent, c.dark ? 150 : 120) : c.stroke;
    const QColor fg = official ? c.accent : c.dim;
    p.save();
    p.setPen(QPen(border, 1));
    p.setBrush(bg);
    p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), r.height() / 2, r.height() / 2);
    p.setFont(f);
    p.setPen(fg);
    p.drawText(r, Qt::AlignCenter, text);
    p.restore();
    return r;
}

void XjsMarketWindow::DrawRow(QPainter& p, const RowHit& row, const Item& item) {
    const UiPalette c = Palette();
    const QFont base = font();
    const int idx = int(&row - m_rows.constData());
    const bool hot = (idx == m_hoverRow);
    const bool showsToggle = !row.featured && !item.remote && !item.installing;
    const bool showsInstall = !row.featured && (item.remote || item.updateAvailable) &&
                              !row.install.isEmpty();
    const bool isUpdateAction = !item.remote && item.updateAvailable;
    const int rowH = int(row.rect.height());

    if (hot) {
        const QRectF hoverRect = row.rect.adjusted(8, 4, -8, -4);
        p.setPen(Qt::NoPen);
        p.setBrush(c.cardHover);
        p.drawRoundedRect(hoverRect, 4, 4);
    }

    const qreal pad = row.featured ? 18.0 : 18.0;
    const qreal iconSize = row.featured ? 30.0 : 36.0;
    const QRectF iconRect(row.rect.left() + pad, row.rect.center().y() - iconSize / 2, iconSize,
                          iconSize);
    QColor tile = item.tile;
    QColor tileFill = tile;
    tileFill.setAlpha(c.dark ? 42 : 32);
    QColor tileBorder = tile;
    tileBorder.setAlpha(c.dark ? 96 : 80);
    p.setPen(QPen(tileBorder, 1));
    p.setBrush(tileFill);
    p.drawRoundedRect(iconRect, row.featured ? 7 : 8, row.featured ? 7 : 8);
    p.setFont(FontOf(base, row.featured ? 11 : 13, QFont::DemiBold));
    p.setPen(tile);
    p.drawText(iconRect, Qt::AlignCenter, GlyphOf(item.name, item.id));

    const qreal textX = iconRect.right() + 16;
    int rightReserve = 46;
    if (!row.featured) {
        if (item.remote) rightReserve = 160;
        else if (item.updateAvailable) rightReserve = 230;
    }
    const int textRight = int(row.rect.right() - rightReserve);
    const QFont nameFont = FontOf(base, row.featured ? 13 : 14, QFont::DemiBold);
    const QFont metaFont = FontOf(base, 11);
    const QFont descFont = FontOf(base, row.featured ? 11 : 12);

    const qreal nameY = row.featured ? row.rect.top() + 5 : row.rect.top() + 11;
    const qreal nameH = row.featured ? 20 : 22;
    const QSizeF badgeSz = SourceBadgeSize(item.official, 10);
    const qreal nameAvail = qMax<qreal>(60.0, textRight - textX - badgeSz.width() - 8);
    const QString shownName = ElideText(item.name, nameFont, int(nameAvail));
    p.setFont(nameFont);
    p.setPen(c.text);
    p.drawText(QRectF(textX, nameY, nameAvail, nameH),
               Qt::AlignLeft | Qt::AlignVCenter, shownName);
    const qreal nameUsed = qMin<qreal>(nameAvail,
                                       QFontMetrics(nameFont).horizontalAdvance(shownName));
    DrawSourceBadge(p, QPointF(textX + nameUsed + 8, nameY + (nameH - badgeSz.height()) / 2.0),
                    item.official, 10);
    QString meta = CategoryLabel(item);
    if (!item.version.isEmpty()) meta += QStringLiteral(" · v") + item.version;
    if (!item.author.isEmpty()) meta += QStringLiteral(" · ") + item.author;
    if (item.remote) meta += QStringLiteral(" · 可安装");
    if (item.updateAvailable && !item.updateVersion.isEmpty())
        meta += QStringLiteral(" · 可更新至 v") + item.updateVersion;
    const qreal metaY = row.featured ? row.rect.top() + 27 : row.rect.top() + 33;
    p.setFont(metaFont);
    p.setPen(item.updateAvailable ? c.accent : c.faint);
    p.drawText(QRectF(textX, metaY, textRight - textX, 16),
               Qt::AlignLeft | Qt::AlignVCenter, ElideText(meta, metaFont, int(textRight - textX)));

    if (!row.featured) {
        QString desc = item.error.isEmpty() ? item.desc : FriendlyPluginError(item.error);
        if (desc.isEmpty()) desc = QStringLiteral("暂无简介");
        if (!item.error.isEmpty()) desc = QStringLiteral("!  ") + desc;
        const QColor descColor = item.error.isEmpty() ? c.dim : c.err;
        p.setFont(descFont);
        p.setPen(descColor);
        p.drawText(QRectF(textX, row.rect.top() + 51, textRight - textX, 18),
                   Qt::AlignLeft | Qt::AlignVCenter, ElideText(desc, descFont, int(textRight - textX)));
    }

    if (!item.remote && !item.installing && !item.loaded && item.enabled && item.error.isEmpty()) {
        p.setFont(FontOf(base, 10));
        p.setPen(c.warn);
        p.drawText(QRectF(row.rect.right() - 170, row.rect.top(), 70, rowH),
                   Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("待加载"));
    }

    if (showsToggle) {
        p.setFont(FontOf(base, 10));
        p.setPen(c.dim);
        p.drawText(QRectF(row.rect.right() - 128, row.rect.top(), 24, rowH),
                   Qt::AlignRight | Qt::AlignVCenter, item.enabled ? QStringLiteral("开")
                                                                   : QStringLiteral("关"));
        DrawSwitch(p, row.toggle, item.enabled, idx == m_hoverToggleRow);
    } else if (showsInstall) {
        const bool hotBtn = (idx == m_hoverInstallRow) && !item.installing;
        p.setPen(Qt::NoPen);
        if (item.installing) {
            p.setBrush(c.strokeStrong);
            p.setFont(FontOf(base, 12));
            p.setPen(c.dim);
        } else {
            p.setBrush(hotBtn ? c.accent2 : c.accent);
            p.setFont(FontOf(base, 12, QFont::DemiBold));
            p.setPen(c.onAccent);
        }
        p.drawRoundedRect(row.install, 6, 6);
        p.drawText(row.install, Qt::AlignCenter,
                   InstallButtonText(item.installing, item.installPhase, item.installPercent,
                                     isUpdateAction));
    }
    DrawRightChevron(p, row.chevron, hot ? c.text : c.faint);
}

void XjsMarketWindow::DrawSwitch(QPainter& p, const QRectF& track, bool on, bool hot) {
    const UiPalette c = Palette();
    QColor trackColor;
    QColor knobColor;
    if (on) {
        trackColor = hot ? c.accent.lighter(112) : c.accent;
        knobColor = c.onAccent;
    } else {
        trackColor = hot ? c.strokeStrong.lighter(112) : c.strokeStrong;
        knobColor = c.dim;
    }
    p.setPen(Qt::NoPen);
    p.setBrush(trackColor);
    p.drawRoundedRect(track, track.height() / 2, track.height() / 2);
    const qreal knob = track.height() - 6;
    const qreal x = on ? track.right() - knob - 3 : track.left() + 3;
    p.setBrush(knobColor);
    p.drawEllipse(QRectF(x, track.top() + 3, knob, knob));
}

void XjsMarketWindow::DrawDetailContent(QPainter& p) {
    const UiPalette c = Palette();
    const QFont base = font();
    if (m_detailItem < 0) {
        const QString st = PluginMarketService::Instance().Status();
        const bool loading = !m_detailId.isEmpty() &&
                             (st.isEmpty() || st == QLatin1String("idle") ||
                              st == QLatin1String("loading"));
        p.setFont(FontOf(base, 13));
        p.setPen(c.faint);
        p.drawText(QRectF(0, 20, ContentW(), 80), Qt::AlignCenter,
                   loading ? QStringLiteral("正在从插件商城获取插件信息…")
                           : QStringLiteral("插件不存在或已被移除"));
        return;
    }
    const Item& it = m_all.at(m_detailItem);

    // 顶部资料卡
    p.setPen(QPen(c.stroke, 1));
    p.setBrush(c.card);
    p.drawRoundedRect(m_detailCard, kCardRadius, kCardRadius);

    const QRectF iconRect(m_detailCard.left() + 24, m_detailCard.top() + 24, 72, 72);
    QColor tile = it.tile;
    QColor fill = tile;
    fill.setAlpha(c.dark ? 42 : 32);
    QColor border = tile;
    border.setAlpha(c.dark ? 96 : 80);
    p.setPen(QPen(border, 1));
    p.setBrush(fill);
    p.drawRoundedRect(iconRect, 10, 10);
    p.setFont(FontOf(base, 22, QFont::DemiBold));
    p.setPen(tile);
    p.drawText(iconRect, Qt::AlignCenter, GlyphOf(it.name, it.id));

    const qreal tx = iconRect.right() + 20;
    const QFont detailTitleFont = FontOf(base, 18, QFont::DemiBold);
    const QSizeF detailBadgeSz = SourceBadgeSize(it.official, 10);
    const qreal detailTitleW = qMax<qreal>(80.0, m_detailCard.width() - tx - 130 -
                                                     detailBadgeSz.width() - 8);
    const QString detailTitle = ElideText(it.name, detailTitleFont, int(detailTitleW));
    p.setFont(detailTitleFont);
    p.setPen(c.text);
    p.drawText(QRectF(tx, m_detailCard.top() + 18, detailTitleW, 28),
               Qt::AlignLeft | Qt::AlignVCenter, detailTitle);
    const qreal detailTitleUsed = qMin<qreal>(
        detailTitleW, QFontMetrics(detailTitleFont).horizontalAdvance(detailTitle));
    DrawSourceBadge(p, QPointF(tx + detailTitleUsed + 8,
                               m_detailCard.top() + 18 + (28 - detailBadgeSz.height()) / 2.0),
                    it.official, 10);
    QString meta = CategoryLabel(it);
    if (!it.version.isEmpty()) meta += QStringLiteral(" · v") + it.version;
    if (!it.author.isEmpty()) meta += QStringLiteral(" · ") + it.author;
    p.setFont(FontOf(base, 11));
    p.setPen(c.faint);
    p.drawText(QRectF(tx, m_detailCard.top() + 45, m_detailCard.width() - tx - 130, 18),
               Qt::AlignLeft | Qt::AlignVCenter,
               ElideText(meta, FontOf(base, 11), int(m_detailCard.width() - tx - 130)));
    const QString oneLine = it.error.isEmpty() ? it.desc : FriendlyPluginError(it.error);
    p.setFont(FontOf(base, 12));
    p.setPen(it.error.isEmpty() ? c.dim : c.err);
    p.drawText(QRectF(tx, m_detailCard.top() + 68, m_detailCard.width() - tx - 130, 18),
               Qt::AlignLeft | Qt::AlignVCenter,
               ElideText(oneLine, FontOf(base, 12), int(m_detailCard.width() - tx - 130)));

    if (!m_detailSwitchRect.isEmpty()) {
        p.setFont(FontOf(base, 10));
        p.setPen(c.dim);
        p.drawText(QRectF(m_detailSwitchRect.left() - 34, m_detailSwitchRect.top(), 24, 22),
                   Qt::AlignRight | Qt::AlignVCenter,
                   it.enabled ? QStringLiteral("开") : QStringLiteral("关"));
        DrawSwitch(p, m_detailSwitchRect, it.enabled, m_hoverDetailSwitch);
    }

    // 概述
    p.setPen(QPen(c.stroke, 1));
    p.setBrush(c.card);
    p.drawRoundedRect(m_overviewCard, kCardRadius, kCardRadius);
    p.setFont(FontOf(base, 15, QFont::DemiBold));
    p.setPen(c.text);
    p.drawText(QRectF(m_overviewCard.left() + 24, m_overviewCard.top() + 12, 200, 28),
               Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("概述"));

    /* 标题行右侧是整行的折叠入口：已安装默认收起，用户想读介绍时点这一行展开。 */
    const QString foldHint = m_overviewOpen
                                 ? QStringLiteral("收起")
                                 : (it.remote ? QStringLiteral("点击展开查看介绍")
                                              : QStringLiteral("已安装 · 点击展开查看介绍"));
    const QFont hintFont = FontOf(base, 11);
    const qreal arrowX = m_overviewCard.right() - 28;
    const qreal hintW = QFontMetrics(hintFont).horizontalAdvance(foldHint);
    p.setFont(hintFont);
    p.setPen(m_hoverOverviewToggle ? c.dim : c.faint);
    p.drawText(QRectF(arrowX - 14 - hintW, m_overviewCard.top() + 12, hintW, 28),
               Qt::AlignRight | Qt::AlignVCenter, foldHint);
    DrawFoldMark(p, QPointF(arrowX, m_overviewCard.top() + 26), !m_overviewOpen,
                 m_hoverOverviewToggle ? c.text : c.faint, 10);

    if (m_overviewOpen) {
        qreal ty = m_overviewCard.top() + 46;
        if (!it.error.isEmpty() && it.type != QStringLiteral("app")) {
            const QFont ef = FontOf(base, 12);
            const QString friendly = FriendlyPluginError(it.error);
            const int eh = TextHeight(friendly, ef, int(m_overviewCard.width()) - 48);
            p.setFont(ef);
            p.setPen(c.err);
            p.drawText(QRectF(m_overviewCard.left() + 24, ty, m_overviewCard.width() - 48, eh),
                       Qt::TextWordWrap | Qt::TextWrapAnywhere, friendly);
            ty += eh + 8;
        }
        DrawIntroBlocks(p);
    }

    if (!m_previewCard.isEmpty()) DrawPreviewSection(p, it);

    // 插件信息
    p.setPen(QPen(c.stroke, 1));
    p.setBrush(c.card);
    p.drawRoundedRect(m_infoCard, kCardRadius, kCardRadius);
    p.setFont(FontOf(base, 15, QFont::DemiBold));
    p.setPen(c.text);
    p.drawText(QRectF(m_infoCard.left() + 24, m_infoCard.top() + 12, 220, 28),
               Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("插件信息"));

    QStringList keys;
    QStringList vals;
    if (it.remote) {
        QString status = QStringLiteral("未安装");
        if (it.installing) {
            status = QStringLiteral("安装中 · ") +
                     InstallButtonText(true, it.installPhase, it.installPercent, false);
        }
        QString platform = it.platform.trimmed();
        if (platform.compare(QStringLiteral("windows"), Qt::CaseInsensitive) == 0)
            platform = QStringLiteral("Windows");
        else if (platform.compare(QStringLiteral("macos"), Qt::CaseInsensitive) == 0)
            platform = QStringLiteral("macOS");
        else if (platform.compare(QStringLiteral("linux"), Qt::CaseInsensitive) == 0)
            platform = QStringLiteral("Linux");
        else if (platform.compare(QStringLiteral("harmonyos"), Qt::CaseInsensitive) == 0)
            platform = QStringLiteral("HarmonyOS");
        if (platform.isEmpty()) platform = QStringLiteral("—");
        keys = {QStringLiteral("版本"), QStringLiteral("作者"), QStringLiteral("来源"),
                QStringLiteral("分类"), QStringLiteral("大小"), QStringLiteral("平台"),
                QStringLiteral("状态")};
        vals = {it.version.isEmpty() ? QStringLiteral("—") : it.version,
                it.author.isEmpty() ? QStringLiteral("—") : it.author,
                it.official ? QStringLiteral("官方插件") : QStringLiteral("第三方插件"),
                CategoryLabel(it),
                it.sizeText.isEmpty() ? QStringLiteral("—") : it.sizeText,
                platform, status};
    } else {
        QString status = it.enabled ? QStringLiteral("已启用") : QStringLiteral("已停用");
        if (it.enabled && it.loaded) status += QStringLiteral(" · 已加载");
        if (it.enabled && !it.loaded && it.error.isEmpty()) status += QStringLiteral(" · 待加载");
        if (!it.error.isEmpty()) status += QStringLiteral(" · 加载异常");
        keys = {QStringLiteral("版本"), QStringLiteral("作者"), QStringLiteral("来源"),
                QStringLiteral("分类"), QStringLiteral("状态")};
        vals = {it.version.isEmpty() ? QStringLiteral("—") : it.version,
                it.author.isEmpty() ? QStringLiteral("—") : it.author,
                it.official ? QStringLiteral("官方插件") : QStringLiteral("第三方插件"),
                CategoryLabel(it), status};
    }
    for (int i = 0; i < keys.size(); ++i) {
        const QRectF row(m_infoCard.left(), m_infoCard.top() + kCardHeader + i * 40,
                         m_infoCard.width(), 40);
        if (i > 0) {
            p.setPen(QPen(c.stroke, 1));
            p.drawLine(QPointF(row.left() + 24, row.top()), QPointF(row.right() - 24, row.top()));
        }
        p.setFont(FontOf(base, 12));
        p.setPen(c.faint);
        p.drawText(QRectF(row.left() + 24, row.top(), 92, row.height()),
                   Qt::AlignLeft | Qt::AlignVCenter, keys.at(i));
        p.setFont(FontOf(base, 13));
        const bool errStatus = !it.remote && keys.at(i) == QStringLiteral("状态") && !it.error.isEmpty();
        p.setPen(errStatus ? c.err : c.text);
        p.drawText(QRectF(row.left() + 116, row.top(), row.width() - 140, row.height()),
                   Qt::AlignLeft | Qt::AlignVCenter,
                   ElideText(vals.at(i), FontOf(base, 13), int(row.width()) - 140));
    }

    DrawConfigSection(p);
}

void XjsMarketWindow::DrawPreviewSection(QPainter& p, const Item& it) {
    if (m_previewCard.isEmpty()) return;
    const UiPalette c = Palette();
    const QFont base = font();
    p.setPen(QPen(c.stroke, 1));
    p.setBrush(c.card);
    p.drawRoundedRect(m_previewCard, kCardRadius, kCardRadius);
    p.setFont(FontOf(base, 15, QFont::DemiBold));
    p.setPen(c.text);
    p.drawText(QRectF(m_previewCard.left() + 24, m_previewCard.top() + 12, 240, 28),
               Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("预览展示"));
    p.setFont(FontOf(base, 11));
    p.setPen(c.faint);
    p.drawText(QRectF(m_previewCard.left() + 120, m_previewCard.top() + 14, 320, 24),
               Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("看看插件界面与实际效果"));

    for (int i = 0; i < m_previewRects.size() && i < m_previewKeys.size(); ++i) {
        const QString key = m_previewKeys.at(i);
        const QRectF r = m_previewRects.at(i);
        const bool isVideo = key.startsWith(QStringLiteral("vid:"));
        const QString url = key.mid(4);
        p.save();
        p.setClipPath(Rounded(r, 7), Qt::IntersectClip);
        if (isVideo) {
            const QPixmap cover = !it.videoCover.isEmpty()
                                      ? m_imgCache.value(it.videoCover)
                                      : QPixmap();
            if (!cover.isNull()) {
                const qreal rAspect = r.width() / qMax<qreal>(1.0, r.height());
                QRectF src(0, 0, cover.width(), cover.height());
                const qreal pAspect = qreal(cover.width()) / qMax(1, cover.height());
                if (pAspect > rAspect) {
                    src.setWidth(cover.height() * rAspect);
                    src.moveLeft((cover.width() - src.width()) / 2.0);
                } else {
                    src.setHeight(cover.width() / rAspect);
                    src.moveTop((cover.height() - src.height()) / 2.0);
                }
                p.drawPixmap(r, cover, src);
            } else {
                QLinearGradient vg(r.topLeft(), r.bottomRight());
                vg.setColorAt(0, c.bgTop);
                vg.setColorAt(1, c.stroke);
                p.fillRect(r, vg);
            }
            const QPointF center = r.center();
            p.setPen(Qt::NoPen);
            p.setBrush(WithAlpha(c.accent, 225));
            p.drawEllipse(center, 23, 23);
            QPainterPath tri;
            tri.moveTo(center.x() - 6, center.y() - 10);
            tri.lineTo(center.x() + 11, center.y());
            tri.lineTo(center.x() - 6, center.y() + 10);
            tri.closeSubpath();
            p.setBrush(c.onAccent);
            p.drawPath(tri);
            const QFont vf = FontOf(base, 11, QFont::DemiBold);
            const QString vt = QStringLiteral("在外部播放演示视频");
            const QFontMetrics vfm(vf);
            const qreal pillW = qMin<qreal>(r.width() - 20, vfm.horizontalAdvance(vt) + 22);
            const QRectF pill(r.left() + 10, r.bottom() - 34, pillW, 24);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0, 0, 0, 150));
            p.drawRoundedRect(pill, 12, 12);
            p.setFont(vf);
            p.setPen(Qt::white);
            p.drawText(pill, Qt::AlignCenter, ElideText(vt, vf, int(pill.width()) - 8));
        } else {
            if (m_imgCache.contains(url)) {
                const QPixmap pm = m_imgCache.value(url);
                if (!pm.isNull()) {
                    const qreal rAspect = r.width() / qMax<qreal>(1.0, r.height());
                    QRectF src(0, 0, pm.width(), pm.height());
                    const qreal pAspect = qreal(pm.width()) / qMax(1, pm.height());
                    if (pAspect > rAspect) {
                        src.setWidth(pm.height() * rAspect);
                        src.moveLeft((pm.width() - src.width()) / 2.0);
                    } else {
                        src.setHeight(pm.width() / rAspect);
                        src.moveTop((pm.height() - src.height()) / 2.0);
                    }
                    p.drawPixmap(r, pm, src);
                } else {
                    p.fillRect(r, c.bgTop);
                }
            } else if (m_imgFailed.contains(url)) {
                p.fillRect(r, c.bgTop);
                p.setFont(FontOf(base, 12));
                p.setPen(c.faint);
                p.drawText(r, Qt::AlignCenter, QStringLiteral("图片加载失败 · 点击重试"));
            } else {
                DrawImageLoading(p, r, QStringLiteral("图片加载中"));
            }
        }
        p.restore();
        p.setPen(QPen(c.stroke, 1));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r, 7, 7);
    }
}

void XjsMarketWindow::DrawScrollbar(QPainter& p) {
    const int maxScroll = MaxScroll();
    if (maxScroll <= 0) return;
    const UiPalette c = Palette();
    const QRectF track = ScrollTrack();
    const QRectF thumb = ScrollThumb();
    p.setPen(Qt::NoPen);
    p.setBrush(WithAlpha(c.stroke, 120));
    p.drawRoundedRect(track, 2, 2);
    p.setBrush(m_hoverSb ? c.text : c.strokeStrong);
    p.drawRoundedRect(thumb, 2, 2);
}

void XjsMarketWindow::DrawNotice(QPainter& p) {
    if (m_notice.isEmpty()) return;
    const UiPalette c = Palette();
    const QFont base = font();
    const int cx = ContentX();
    const int cw = ContentW();
    const QRectF r(cx, height() - 62, cw, 46);
    p.setPen(QPen(m_noticeErr ? c.err : c.accent, 1));
    p.setBrush(m_noticeErr ? c.errSoft : c.accentSoft);
    p.drawRoundedRect(r, 8, 8);

    DrawIcon(p, QRectF(r.left() + 14, r.center().y() - 9, 18, 18), m_noticeErr ? 5 : 8,
             m_noticeErr ? c.err : c.accent);
    p.setFont(FontOf(base, 12));
    p.setPen(c.text);
    p.drawText(QRectF(r.left() + 42, r.top(), r.width() - 82, r.height()),
               Qt::AlignLeft | Qt::AlignVCenter,
               ElideText(m_notice, FontOf(base, 12), int(r.width()) - 82));

    QRectF closeRect = m_noticeCloseRect;
    closeRect.moveCenter(QPointF(r.right() - 22, r.center().y()));
    if (m_hoverNoticeClose) {
        p.setPen(Qt::NoPen);
        p.setBrush(c.cardHover);
        p.drawRoundedRect(closeRect, 4, 4);
    }
    DrawCloseGlyph(p, closeRect.center(), m_hoverNoticeClose ? c.text : c.faint, 8);
}

void XjsMarketWindow::mousePressEvent(QMouseEvent* ev) {
    if (m_lightbox.Active()) {
        if (ev->button() == Qt::LeftButton) {
            bool closeRequested = false;
            m_lightbox.Press(ev->position(), &closeRequested);
            if (closeRequested) {
                m_lightbox.Close();
                unsetCursor();
            }
        } else if (ev->button() == Qt::RightButton ||
                   ev->button() == Qt::BackButton || ev->button() == Qt::ForwardButton) {
            m_lightbox.Close();
            unsetCursor();
        }
        update();
        ev->accept();
        return;
    }
    /* 鼠标侧键：后退/前进按页面历史走；只在商城内部翻页，不碰主窗搜索历史。 */
    if (ev->button() == Qt::BackButton) {
        NavigateBack();
        ev->accept();
        return;
    }
    if (ev->button() == Qt::ForwardButton) {
        NavigateForward();
        ev->accept();
        return;
    }
    if (m_cfgEditRow >= 0 && ev->button() == Qt::LeftButton) EndCfgEdit(true);
    if (ev->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(ev);
        return;
    }
    const QPointF pt = ev->position();
    m_pressKind = PressNone;
    m_pressIndex = -1;
    m_pressRect = QRectF();

    // 清除按钮落在搜索框矩形内，必须先于“点进输入框”的分支判断，
    // 否则整块搜索区都被 QLineEdit 收走，× 永远点不到。
    if (!IsDetail() && !m_searchText.isEmpty() && m_clearRect.contains(pt)) {
        m_pressKind = PressClear;
        m_pressRect = m_clearRect;
        return;
    }
    if (!IsDetail() && m_search && m_searchRect.contains(pt)) {
        QWidget::mousePressEvent(ev);
        return;
    }
    if (m_search) m_search->clearFocus();

    if (MaxScroll() > 0 && ScrollTrack().adjusted(-7, 0, 7, 0).contains(pt)) {
        const QRectF thumb = ScrollThumb();
        m_sbDrag = true;
        if (thumb.contains(pt)) {
            m_sbGrab = pt.y() - thumb.top();
        } else {
            const qreal trackH = ScrollTrack().height();
            const qreal thumbH = thumb.height();
            const qreal rel = qBound<qreal>(0.0, (pt.y() - ScrollTrack().top() - thumbH / 2) /
                                                    qMax<qreal>(1.0, trackH - thumbH), 1.0);
            m_scroll = int(rel * MaxScroll());
            m_sbGrab = thumbH / 2;
            update();
        }
        return;
    }

    if (!m_notice.isEmpty() && m_noticeCloseRect.contains(pt)) {
        m_pressKind = PressNotice;
        m_pressRect = m_noticeCloseRect;
        return;
    }

    if (IsDetail()) {
        const QPointF cp = ContentPoint(pt);
        if (!m_overviewToggleRect.isEmpty() && m_overviewToggleRect.contains(cp)) {
            m_pressKind = PressOverviewToggle;
            m_pressRect = m_overviewToggleRect;
            return;
        }
        if (m_crumbRect.contains(pt)) {
            m_pressKind = PressCrumb;
            m_pressRect = m_crumbRect;
            return;
        }
        if (m_backRect.contains(pt)) {
            m_pressKind = PressBack;
            m_pressRect = m_backRect;
            return;
        }
        if (!m_detailInstallRect.isEmpty() && m_detailInstallRect.contains(pt) &&
            m_detailItem >= 0) {
            m_pressKind = PressDetailInstall;
            m_pressRect = m_detailInstallRect;
            return;
        }
        if (!m_detailUninstallRect.isEmpty() && m_detailUninstallRect.contains(pt) &&
            m_detailItem >= 0) {
            m_pressKind = PressUninstall;
            m_pressRect = m_detailUninstallRect;
            return;
        }
        for (int i = 0; i < m_navRects.size(); ++i) {
            if (m_navRects.at(i).contains(pt)) {
                m_pressKind = PressNav;
                m_pressIndex = i;
                m_pressRect = m_navRects.at(i);
                return;
            }
        }
        if (m_openDirRect.contains(pt)) {
            m_pressKind = PressOpenDir;
            m_pressRect = m_openDirRect;
            return;
        }
        for (int i = 0; i < m_previewRects.size(); ++i) {
            if (m_previewRects.at(i).contains(cp)) {
                m_pressKind = PressPreview;
                m_pressIndex = i;
                m_pressRect = m_previewRects.at(i);
                return;
            }
        }
        for (int i = 0; i < m_introImageRects.size(); ++i) {
            if (m_introImageRects.at(i).contains(cp)) {
                m_pressKind = PressIntroImage;
                m_pressIndex = i;
                m_pressRect = m_introImageRects.at(i);
                return;
            }
        }
        if (!m_detailSwitchRect.isEmpty() && m_detailSwitchRect.contains(cp) && m_detailItem >= 0) {
            m_pressKind = PressDetailToggle;
            m_pressRect = m_detailSwitchRect;
            return;
        }
        const int ci = CfgRowAt(cp);
        if (ci >= 0) {
            const CfgRow& cfgRow = m_cfgRows.at(ci);
            if (cfgRow.kind == QStringLiteral("滑条")) {
                m_sliderDrag = ci;
                m_sliderOrig = cfgRow.value.toInt();
                m_sliderValue = SliderValueAt(cfgRow.track, cp.x(), cfgRow.minV,
                                               cfgRow.maxV, cfgRow.step);
                m_pressKind = PressNone;
                m_pressIndex = -1;
                m_pressRect = QRectF();
                update();
                return;
            }
            m_pressKind = PressCfg;
            m_pressIndex = ci;
            QRectF linkHit;
            for (const QRectF& lr : cfgRow.linkRects)
                if (lr.contains(cp)) {
                    linkHit = lr;
                    break;
                }
            m_pressCfgLink = !linkHit.isNull();
            m_pressCfgBrowse = !cfgRow.browse.isEmpty() && cfgRow.browse.contains(cp);
            m_pressRect = cfgRow.kind == QStringLiteral("分组") ? cfgRow.rect
                          : (m_pressCfgLink ? linkHit
                             : (m_pressCfgBrowse ? cfgRow.browse : cfgRow.ctl));
            return;
        }
        return;
    }

    if (!m_retryRect.isEmpty() && m_retryRect.contains(ContentPoint(pt))) {
        m_pressKind = PressRetry;
        m_pressRect = m_retryRect;
        return;
    }

    for (int i = 0; i < m_navRects.size(); ++i) {
        if (m_navRects.at(i).contains(pt)) {
            m_pressKind = PressNav;
            m_pressIndex = i;
            m_pressRect = m_navRects.at(i);
            return;
        }
    }
    if (m_openDirRect.contains(pt)) {
        m_pressKind = PressOpenDir;
        m_pressRect = m_openDirRect;
        return;
    }
    if (m_showSummary && m_summaryLinkRect.contains(ContentPoint(pt))) {
        m_pressKind = PressSummaryLink;
        m_pressRect = m_summaryLinkRect;
        return;
    }
    const int r = RowAt(pt);
    if (r >= 0) {
        const QPointF cp = ContentPoint(pt);
        if (!m_rows.at(r).featured && m_rows.at(r).install.contains(cp)) {
            m_pressKind = PressInstall;
            m_pressIndex = r;
            m_pressRect = m_rows.at(r).install;
        } else if (!m_rows.at(r).featured && m_rows.at(r).toggle.contains(cp)) {
            m_pressKind = PressToggle;
            m_pressIndex = r;
            m_pressRect = m_rows.at(r).toggle;
        } else {
            m_pressKind = PressRow;
            m_pressIndex = r;
            m_pressRect = m_rows.at(r).rect;
        }
        return;
    }
}

void XjsMarketWindow::mouseMoveEvent(QMouseEvent* ev) {
    const QPointF pt = ev->position();
    if (m_lightbox.Active()) {
        if (m_lightbox.Dragging()) {
            m_lightbox.Drag(pt);
            setCursor(Qt::ClosedHandCursor);
        } else {
            bool changed = false;
            const int cmd = m_lightbox.HoverAt(pt, &changed);
            if (cmd != 0) setCursor(Qt::PointingHandCursor);
            else if (m_lightbox.Pannable()) setCursor(Qt::OpenHandCursor);
            else unsetCursor();
            if (changed) update();
        }
        if (m_lightbox.Dragging()) update();
        ev->accept();
        return;
    }
    if (m_sliderDrag >= 0 && m_sliderDrag < m_cfgRows.size()) {
        const CfgRow& row = m_cfgRows.at(m_sliderDrag);
        const QPointF cp = ContentPoint(pt);
        const int v = SliderValueAt(row.track, cp.x(), row.minV, row.maxV, row.step);
        if (v != m_sliderValue) {
            m_sliderValue = v;
            update();
        }
        return;
    }
    if (m_sbDrag) {
        const QRectF thumb = ScrollThumb();
        const qreal trackH = ScrollTrack().height();
        const qreal thumbH = thumb.height();
        const qreal rel = qBound<qreal>(0.0, (pt.y() - ScrollTrack().top() - m_sbGrab) /
                                                qMax<qreal>(1.0, trackH - thumbH), 1.0);
        m_scroll = int(rel * MaxScroll());
        update();
        return;
    }
    UpdateHover(pt);
    QWidget::mouseMoveEvent(ev);
}

void XjsMarketWindow::mouseReleaseEvent(QMouseEvent* ev) {
    if (m_lightbox.Active()) {
        if (ev->button() == Qt::LeftButton) {
            int cmd = 0;
            bool closeRequested = false;
            m_lightbox.Release(ev->position(), &cmd, &closeRequested);
            if (closeRequested) {
                m_lightbox.Close();
                unsetCursor();
            } else if (cmd != 0) {
                const int delta = m_lightbox.Run(cmd);
                if (delta == 1 || delta == -1) {
                    m_zoomRot = (m_zoomRot + delta * 90 + 360) % 360;
                    m_lightbox.SetRotation(m_zoomRot);
                }
            }
            update();
        }
        ev->accept();
        return;
    }
    if (ev->button() != Qt::LeftButton) {
        QWidget::mouseReleaseEvent(ev);
        return;
    }
    if (m_sbDrag) {
        m_sbDrag = false;
        update();
        return;
    }
    const QPointF pt = ev->position();
    const QPointF cp = ContentPoint(pt);
    const PressKind kind = m_pressKind;
    const int index = m_pressIndex;
    const bool cfgBrowse = m_pressCfgBrowse;
    const bool cfgLink = m_pressCfgLink;
    const bool contentHit = kind == PressRow || kind == PressToggle || kind == PressInstall ||
                            kind == PressSummaryLink || kind == PressDetailToggle ||
                            kind == PressPreview || kind == PressIntroImage ||
                            kind == PressOverviewToggle || kind == PressCfg ||
                            kind == PressRetry;
    const bool hit = !m_pressRect.isNull() && m_pressRect.contains(contentHit ? cp : pt);
    m_pressKind = PressNone;
    m_pressIndex = -1;
    m_pressCfgBrowse = false;
    m_pressCfgLink = false;
    m_pressRect = QRectF();
    if (m_sliderDrag >= 0) {
        const int drag = m_sliderDrag;
        const int value = m_sliderValue;
        const int orig = m_sliderOrig;
        m_sliderDrag = -1;
        if (drag < m_cfgRows.size() && value != orig)
            CommitCfgValue(drag, QString::number(value));
        update();
        UpdateHover(pt);
        return;
    }
    if (!hit) {
        UpdateHover(pt);
        return;
    }

    switch (kind) {
    case PressNav:
        SetCategory(index);
        break;
    case PressRow:
        if (index >= 0 && index < m_rows.size()) GoDetail(m_all.at(m_rows.at(index).item).id);
        break;
    case PressInstall:
        if (index >= 0 && index < m_rows.size())
            StartItemInstall(m_all.at(m_rows.at(index).item));
        break;
    case PressDetailInstall:
        if (m_detailItem >= 0 && m_detailItem < m_all.size())
            StartItemInstall(m_all.at(m_detailItem));
        break;
    case PressPreview:
        if (index >= 0 && index < m_previewKeys.size()) {
            const QString key = m_previewKeys.at(index);
            const QString url = key.mid(4);
            if (key.startsWith(QStringLiteral("img:"))) {
                if (m_imgFailed.contains(url)) {
                    m_imgFailed.remove(url);
                    if (m_detailItem >= 0 && m_detailItem < m_all.size())
                        EnsurePreviewImages(m_all.at(m_detailItem));
                    Notice(QStringLiteral("正在重新加载图片…"), false);
                } else {
                    OpenImageZoom(url);
                }
            } else if (!url.isEmpty() && !QDesktopServices::openUrl(QUrl(url))) {
                Notice(QStringLiteral("无法打开预览内容"), true);
            }
        }
        break;
    case PressIntroImage:
        if (index >= 0 && index < m_introImageUrls.size()) {
            const QString url = m_introImageUrls.at(index);
            if (m_imgFailed.contains(url)) {
                m_imgFailed.remove(url);
                if (m_detailItem >= 0 && m_detailItem < m_all.size())
                    EnsurePreviewImages(m_all.at(m_detailItem));
                Notice(QStringLiteral("正在重新加载图片…"), false);
            } else {
                OpenImageZoom(url);
            }
        }
        break;
    case PressRetry:
        PluginMarketService::Instance().RefreshCatalog();
        Notice(QStringLiteral("正在重新加载插件列表…"), false);
        break;
    case PressOverviewToggle:
        if (m_detailItem >= 0) {
            m_overviewOpen = !m_overviewOpen;
            const int keep = m_scroll;
            Layout();
            m_scroll = qBound(0, keep, MaxScroll());
            update();
        }
        break;
    case PressToggle:
        if (index >= 0 && index < m_rows.size()) {
            const Item& it = m_all.at(m_rows.at(index).item);
            const QString id = it.id;
            const bool now = !it.enabled;
            QString err;
            if (!g_pluginSource) err = QStringLiteral("插件宿主未就绪");
            else g_pluginSource->SetEnabled(id, now, &err);
            if (!err.isEmpty()) Notice(err, true);
            else Notice((now ? QStringLiteral("已启用: ") : QStringLiteral("已停用: ")) + it.name, false);
            Reload();
        }
        break;
    case PressBack:
        NavigateBack();
        break;
    case PressCrumb:
        NavigateBack();
        break;
    case PressOpenDir:
        OpenPluginDirectory();
        break;
    case PressSummaryLink:
        OpenPluginDirectory();
        break;
    case PressClear:
        if (m_search) {
            m_search->clear();
            m_search->setFocus();
        }
        break;
    case PressNotice:
        m_notice.clear();
        m_noticeErr = false;
        update();
        break;
    case PressDetailToggle:
        if (m_detailItem >= 0) {
            const Item& it = m_all.at(m_detailItem);
            const QString id = it.id;
            const bool now = !it.enabled;
            QString err;
            if (!g_pluginSource) err = QStringLiteral("插件宿主未就绪");
            else g_pluginSource->SetEnabled(id, now, &err);
            if (!err.isEmpty()) Notice(err, true);
            else Notice((now ? QStringLiteral("已启用: ") : QStringLiteral("已停用: ")) + it.name, false);
            Reload();
        }
        break;
    case PressUninstall:
        UninstallDetail();
        break;
    case PressCfg:
        ActivateCfgRow(index, cfgBrowse, cfgLink);
        break;
    default:
        break;
    }
    UpdateHover(pt);
    update();
}

void XjsMarketWindow::leaveEvent(QEvent* ev) {
    if (m_lightbox.Active()) {
        m_lightbox.CancelGesture();
        update();
        QWidget::leaveEvent(ev);
        return;
    }
    ClearHover();
    QWidget::leaveEvent(ev);
}

void XjsMarketWindow::wheelEvent(QWheelEvent* ev) {
    if (m_lightbox.Active()) {
        const int d = ev->angleDelta().y();
        if (d != 0) {
            m_lightbox.Zoom(d > 0);
            update();
        }
        ev->accept();
        return;
    }
    if (m_cfgEditRow >= 0) EndCfgEdit(true);
    if (ev->position().y() >= ContentTop() && MaxScroll() > 0) {
        m_scroll -= ev->angleDelta().y() / 3;
        if (!ev->pixelDelta().isNull()) m_scroll -= ev->pixelDelta().y();
        m_scroll = qBound(0, m_scroll, MaxScroll());
        UpdateHover(ev->position());
        update();
        ev->accept();
        return;
    }
    QWidget::wheelEvent(ev);
}

void XjsMarketWindow::resizeEvent(QResizeEvent* ev) {
    QWidget::resizeEvent(ev);
    Layout();
}

void XjsMarketWindow::keyPressEvent(QKeyEvent* ev) {
    if (m_lightbox.Active()) {
        if (ev->key() == Qt::Key_Escape) {
            m_lightbox.Close();
            unsetCursor();
            update();
        } else if (ev->key() == Qt::Key_0) {
            m_lightbox.Run(12);
            update();
        } else if (ev->key() == Qt::Key_1) {
            m_lightbox.Run(13);
            update();
        }
        ev->accept();
        return;
    }
    const bool alt = ev->modifiers().testFlag(Qt::AltModifier);
    if (ev->key() == Qt::Key_Back || (alt && ev->key() == Qt::Key_Left)) {
        NavigateBack();
        ev->accept();
        return;
    }
    if (ev->key() == Qt::Key_Forward || (alt && ev->key() == Qt::Key_Right)) {
        NavigateForward();
        ev->accept();
        return;
    }
    if (ev->key() == Qt::Key_Escape) {
        if (IsDetail()) {
            NavigateBack();
        } else if (!m_searchText.isEmpty() && m_search) {
            m_search->clear();
        } else {
            close();
        }
        ev->accept();
        return;
    }
    if (ev->matches(QKeySequence::Find) && m_search && !IsDetail()) {
        m_search->setFocus();
        m_search->selectAll();
        ev->accept();
        return;
    }
    if (ev->key() == Qt::Key_Slash && m_search && !IsDetail() && !m_search->hasFocus()) {
        m_search->setFocus();
        ev->accept();
        return;
    }
    if (ev->key() == Qt::Key_F5) {
        Reload();
        PluginMarketService::Instance().RefreshCatalog();
        ev->accept();
        return;
    }
    /* 内容区键盘翻页：与设置窗同一口径（PageUp/PageDown 一屏留 40px 重叠，Home/End 顶底）。
       搜索框不拦 Page 键：QLineEdit 本身没有翻页语义，让列表跟着翻更符合浏览直觉。 */
    {
        const int nav = ev->key();
        if (nav == Qt::Key_PageDown || nav == Qt::Key_PageUp
            || nav == Qt::Key_Home || nav == Qt::Key_End) {
            const int page = qMax(40, height() - ContentTop() - 16 - 40);
            int next = m_scroll;
            if (nav == Qt::Key_PageDown) next += page;
            else if (nav == Qt::Key_PageUp) next -= page;
            else if (nav == Qt::Key_Home) next = 0;
            else next = MaxScroll();
            next = qBound(0, next, MaxScroll());
            if (next != m_scroll) {
                m_scroll = next;
                update();
            }
            ev->accept();
            return;
        }
    }
    QWidget::keyPressEvent(ev);
}

void XjsMarketWindow::showEvent(QShowEvent* ev) {
    QWidget::showEvent(ev);
    SyncCaptionTheme();
    UpdateSearchGeometry();
    // 打开页面时不自动把焦点塞进搜索框：WinUI 搜索框只在点击/Ctrl+F/斜杠后出现强调下划线
    QTimer::singleShot(0, this, [this] {
        setFocus(Qt::OtherFocusReason);
    });
}

bool XjsMarketWindow::UiProbe(const QJsonObject& p, QString* err) {
    if (!isVisible()) {
        if (err) *err = QStringLiteral("商城窗没有打开");
        return false;
    }
    const QString op = p.value(QStringLiteral("op")).toString();
    const int x = int(p.value(QStringLiteral("x")).toDouble(-1));
    const int y = int(p.value(QStringLiteral("y")).toDouble(-1));
    if (op == QLatin1String("click")) {
        if (x < 0 || y < 0 || x >= width() || y >= height()) {
            if (err) *err = QStringLiteral("点击坐标超出商城窗客户区");
            return false;
        }
        const QPoint pos(x, y);
        QWidget* target = childAt(pos);
        if (!target) target = this;
        const QPointF local = (target == this) ? QPointF(pos) : target->mapFrom(this, pos);
        const QPointF global = target->mapToGlobal(local.toPoint());
        QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton,
                            Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(target, &press);
        QApplication::sendEvent(target, &release);
        update();
        return true;
    }
    if (op == QLatin1String("move")) {
        if (x < 0 || y < 0 || x >= width() || y >= height()) {
            if (err) *err = QStringLiteral("移动坐标超出商城窗客户区");
            return false;
        }
        const QPoint pos(x, y);
        QWidget* target = childAt(pos);
        if (!target) target = this;
        const QPointF local = (target == this) ? QPointF(pos) : target->mapFrom(this, pos);
        const QPointF global = target->mapToGlobal(local.toPoint());
        QMouseEvent move(QEvent::MouseMove, local, global, Qt::NoButton, Qt::NoButton,
                         Qt::NoModifier);
        QApplication::sendEvent(target, &move);
        UpdateHover(QPointF(x, y));
        return true;
    }
    if (op == QLatin1String("wheel")) {
        if (x < 0 || y < 0 || x >= width() || y >= height()) {
            if (err) *err = QStringLiteral("滚轮坐标超出商城窗客户区");
            return false;
        }
        int delta = int(p.value(QStringLiteral("delta")).toDouble(-120));
        if (delta == 0) delta = -120;
        QWheelEvent wheel(QPointF(x, y), mapToGlobal(QPoint(x, y)), QPoint(),
                          QPoint(0, delta), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QApplication::sendEvent(this, &wheel);
        update();
        return true;
    }
    if (op == QLatin1String("type")) {
        const QString text = p.value(QStringLiteral("text")).toString();
        if (text.isEmpty()) {
            if (err) *err = QStringLiteral("要输入的文字为空");
            return false;
        }
        QWidget* target = nullptr;
        if (IsDetail()) {
            if (m_cfgEditLine) target = m_cfgEditLine;
            else if (m_cfgEditMulti) target = m_cfgEditMulti;
        }
        if (!target && (!m_search || IsDetail())) {
            if (err) *err = QStringLiteral("当前不在插件列表页，也没有打开配置编辑器");
            return false;
        }
        if (!target) target = m_search;
        target->setFocus(Qt::OtherFocusReason);
        for (const QChar ch : text) {
            QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(ch));
            QKeyEvent release(QEvent::KeyRelease, 0, Qt::NoModifier, QString(ch));
            QApplication::sendEvent(target, &press);
            QApplication::sendEvent(target, &release);
        }
        return true;
    }
    if (op == QLatin1String("key")) {
        const int key = MarketProbeKey(p.value(QStringLiteral("key")).toString());
        if (key == 0) {
            if (err) *err = QStringLiteral("key 不认识 (Return/Enter/Escape/Backspace/Delete/Tab/Space/Left/Right/Up/Down/Home/End/PageUp/PageDown/F1–F12)");
            return false;
        }
        QWidget* target = this;
        if (IsDetail()) {
            if (m_cfgEditLine) target = m_cfgEditLine;
            else if (m_cfgEditMulti) target = m_cfgEditMulti;
        }
        QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
        QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
        QApplication::sendEvent(target, &press);
        QApplication::sendEvent(target, &release);
        update();
        return true;
    }
    if (err) *err = QStringLiteral("未知测试动作: ") + op;
    return false;
}

bool XjsMarketWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_cfgEditLine || watched == m_cfgEditMulti) {
        if (event->type() == QEvent::FocusOut) {
            EndCfgEdit(true);
            return false;
        }
        if (event->type() == QEvent::KeyPress) {
            QKeyEvent* ke = static_cast<QKeyEvent*>(event);
            if (ke->key() == Qt::Key_Escape) {
                EndCfgEdit(false);
                return true;
            }
            if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
                if (watched == m_cfgEditLine || (ke->modifiers() & Qt::ControlModifier)) {
                    EndCfgEdit(true);
                    return true;
                }
            }
        }
    }
    if (watched == m_search) {
        // 搜索框是真实 QLineEdit 子控件：鼠标事件先到它，父窗口收不到。
        // 因此 × 的悬停/按下/松开与整块搜索区的悬停都在这里回放给父窗口画法，
        // 否则“× 看得见点不到”会从真实鼠标一路漏到 MCP 注入测试。
        if (!IsDetail() && event->type() == QEvent::MouseMove) {
            QMouseEvent* me = static_cast<QMouseEvent*>(event);
            UpdateHover(QPointF(m_search->mapTo(this, me->position().toPoint())));
        }
        if (!IsDetail() && event->type() == QEvent::MouseButtonPress) {
            QMouseEvent* me = static_cast<QMouseEvent*>(event);
            /* 搜索框是真实子控件：侧键落在它上面时先在这里接住，别让后退/前进被 QLineEdit 吞掉。 */
            if (me->button() == Qt::BackButton) {
                NavigateBack();
                return true;
            }
            if (me->button() == Qt::ForwardButton) {
                NavigateForward();
                return true;
            }
            const QPointF p = QPointF(m_search->mapTo(this, me->position().toPoint()));
            if (me->button() == Qt::LeftButton && !m_searchText.isEmpty() && m_clearRect.contains(p)) {
                m_searchClearPressed = true;
                return true;
            }
        }
        if (!IsDetail() && event->type() == QEvent::MouseButtonRelease) {
            QMouseEvent* me = static_cast<QMouseEvent*>(event);
            if (m_searchClearPressed) {
                m_searchClearPressed = false;
                const QPointF p = QPointF(m_search->mapTo(this, me->position().toPoint()));
                if (me->button() == Qt::LeftButton && !m_searchText.isEmpty() &&
                    m_clearRect.contains(p)) {
                    m_search->clear();
                    m_search->setFocus();
                    update();
                }
                return true;
            }
        }
        if (event->type() == QEvent::FocusIn) {
            m_searchFocused = true;
            update();
        } else if (event->type() == QEvent::FocusOut) {
            m_searchFocused = false;
            update();
        }
    }
    return QWidget::eventFilter(watched, event);
}

} // namespace xjs
