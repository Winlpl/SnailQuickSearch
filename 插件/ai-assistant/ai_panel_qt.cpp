/*
 * ai_panel_qt.cpp — AI 助手原生 Qt 面板
 *
 * 设计口径（2026-12-08 用户拍板）：
 *   - 不再使用 WebView2；面板是宿主给的 QWidget 容器 + 插件自己的 Qt 控件树。
 *   - 每个 XjsWindowToken 一个容器、一个 AiPanelWidget、一个 AiSess；多窗口互不共享。
 *   - 输入/选区/IME/滚轮/复制粘贴/拖放全部交给 Qt，宿主只负责容器几何与面板生命周期。
 *   - 会话数据仍以 AiSess::msgs 为唯一事实源；面板只做只读投影，发送仍走 SendCurrent。
 *
 * 视觉口径（2026-12-08 起）：对齐旧 WebView2 前端 ui/app.css 的设计语言 ——
 *   20px 标题 + 7px 状态点 + 30px 工具按钮；用户暖橙气泡、助手中性卡、26px 圆头像；
 *   12px 圆角输入容器 + 圆形发送钮；右侧 260px 历史侧栏（窄面板悬浮覆盖）；空态建议；
 *   顶部居中 Toast。颜色全部取宿主皮肤五色，再按 CSS 变量同款比例派生。
 */
#include "ai_panel_qt.h"

#include "ai_assistant.h"

#include <QAction>
#include <QApplication>
#include <QAbstractButton>
#include <QBuffer>
#include <QByteArray>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QIcon>
#include <QPixmap>
#include <QImage>
#include <QImageReader>
#include <QMimeDatabase>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGridLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLayout>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRegion>
#include <QRegularExpression>
#include <QSet>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStringList>
#include <QStyle>
#include <QSyntaxHighlighter>
#include <QTextBrowser>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <QVector>
#include <QWheelEvent>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <utility>

namespace {

QString Qs(const std::wstring& w) {
    return QString::fromStdWString(w);
}

QString Esc(const QString& s) {
    return s.toHtmlEscaped();
}

QString TextBlock(const std::wstring& w) {
    QString s = Qs(w);
    s.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    s.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return Esc(s).replace(QLatin1String("\n"), QLatin1String("<br>"));
}

QString AttKindName(int kind) {
    switch (kind) {
        case 0: return QStringLiteral("图片");
        case 1: return QStringLiteral("视频");
        case 2: return QStringLiteral("音频");
        default: return QStringLiteral("附件");
    }
}

qint64 AttDataUrlBytes(const AiAttach& a) {
    const QString u = QString::fromStdWString(a.dataUrl);
    const int comma = u.indexOf(QLatin1Char(','));
    if (comma < 0) return 0;
    return static_cast<qint64>((u.size() - comma - 1) * 3 / 4);
}

QString AttSizeText(qint64 bytes) {
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1048576)
        return QStringLiteral("%1 KB").arg(static_cast<double>(bytes) / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / 1048576.0, 0, 'f', 1);
}

QString AttDisplayName(const AiAttach& a) {
    const QString name = QString::fromStdWString(a.name);
    return name.isEmpty() ? AttKindName(a.kind) : name;
}

QPixmap PixmapFromDataUrl(const std::wstring& url) {
    const QString s = QString::fromStdWString(url);
    const int comma = s.indexOf(QLatin1Char(','));
    if (comma < 0) return QPixmap();
    QPixmap pm;
    pm.loadFromData(QByteArray::fromBase64(s.mid(comma + 1).toLatin1()));
    return pm;
}

/* 附件缩略图：cover=铺满方形并裁切；否则按最大宽高等比缩放。圆角在像素层裁，
   QLabel 的 border-radius 不会裁 pixmap。 */
QPixmap RoundedPixmap(const QPixmap& src, QSize box, bool cover, int radius) {
    if (src.isNull() || box.width() <= 0 || box.height() <= 0) return QPixmap();
    QPixmap scaled = cover
        ? src.scaled(box, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation)
        : src.scaled(box, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    if (!cover) box = scaled.size();
    QPixmap out(box);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing, true);
    QPainterPath clip;
    clip.addRoundedRect(QRectF(0, 0, box.width(), box.height()), radius, radius);
    p.setClipPath(clip);
    p.drawPixmap(QPoint((box.width() - scaled.width()) / 2,
                        (box.height() - scaled.height()) / 2), scaled);
    p.end();
    return out;
}

void ClearLayout(QLayout* lay) {
    if (!lay) return;
    while (QLayoutItem* it = lay->takeAt(0)) {
        if (QWidget* w = it->widget()) w->deleteLater();
        delete it;
    }
}

QColor Mix(const QColor& a, const QColor& b, double t) {    t = std::clamp(t, 0.0, 1.0);
    return QColor(static_cast<int>(std::lround(a.red() * t + b.red() * (1.0 - t))),
                  static_cast<int>(std::lround(a.green() * t + b.green() * (1.0 - t))),
                  static_cast<int>(std::lround(a.blue() * t + b.blue() * (1.0 - t))));
}

QString Rgba(const QColor& c, int alpha = -1) {
    return QStringLiteral("rgba(%1,%2,%3,%4)")
        .arg(c.red())
        .arg(c.green())
        .arg(c.blue())
        .arg(alpha >= 0 ? alpha : c.alpha());
}

QString Hex(const QColor& c) {
    return c.name(QColor::HexRgb);
}

QString StateText(int state) {
    switch (state) {
        case 0: return QStringLiteral("排队");
        case 1: return QStringLiteral("执行中");
        case 2: return QStringLiteral("完成");
        case 3: return QStringLiteral("失败");
        case 4: return QStringLiteral("等待确认");
        default: return QStringLiteral("未知");
    }
}

const QString kGlyphSettings = QString(QChar(0xE713));
const QString kGlyphHistory = QString(QChar(0xE81C));
const QString kGlyphAdd = QString(QChar(0xE72C));
const QString kGlyphClose = QString(QChar(0xE8BB));
const QString kGlyphCaret = QString(QChar(0xE70D));
const QString kTextCaret = QStringLiteral("∨");
const QString kGlyphSend = QString(QChar(0xE74A));
const QString kGlyphStop = QString(QChar(0xE71A));
const QString kGlyphCopy = QString(QChar(0xE8C8));
const QString kGlyphSpark = QStringLiteral("✦");
const QString kGlyphAttach = QString(QChar(0xE8DA));
const QString kGlyphModel = QString(QChar(0xE99A));
const QString kGlyphFile = QString(QChar(0xE756));
const QString kGlyphCommand = QString(QChar(0xE7EE));
const QString kGlyphSearch = QString(QChar(0xE721));
const QString kGlyphGo = QString(QChar(0xE768));
const QString kGlyphCheck = QString(QChar(0xE73E));
const QString kGlyphVideo = QString(QChar(0xE714));
const QString kGlyphAudio = QString(QChar(0xE8D6));

QString IconFamily() {
    static const QString family = [] {
        const QStringList families = QFontDatabase::families();
        if (families.contains(QStringLiteral("Segoe Fluent Icons")))
            return QStringLiteral("Segoe Fluent Icons");
        if (families.contains(QStringLiteral("Segoe MDL2 Assets")))
            return QStringLiteral("Segoe MDL2 Assets");
        return QStringLiteral("Microsoft YaHei UI");
    }();
    return family;
}

QFont IconFont(int pixelSize) {
    QFont f(IconFamily());
    f.setPixelSize(pixelSize);
    f.setStyleStrategy(QFont::PreferAntialias);
    return f;
}

QIcon GlyphIcon(const QString& glyph, int pixelSize, const QColor& color) {
    QPixmap pm(pixelSize, pixelSize);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    QFont f = IconFont(pixelSize);
    f.setStyleStrategy(QFont::StyleStrategy(QFont::PreferAntialias | QFont::NoSubpixelAntialias));
    p.setFont(f);
    p.setPen(color);
    p.drawText(pm.rect(), Qt::AlignCenter, glyph);
    p.end();
    return QIcon(pm);
}

class StatusDot : public QWidget {
public:
    explicit StatusDot(QWidget* parent = nullptr) : QWidget(parent) {
        setFixedSize(7, 7);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    void SetColor(const QColor& c) {
        m_color = c;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(m_color);
        p.drawEllipse(rect());
    }

private:
    QColor m_color = QColor(0x5c, 0x65, 0x77);
};

class AvatarDot : public QWidget {
public:
    AvatarDot(const QString& text, bool assistant, const QColor& bg, const QColor& fg,
              QWidget* parent = nullptr)
        : QWidget(parent), m_text(text), m_assistant(assistant), m_bg(bg), m_fg(fg) {
        setFixedSize(26, 26);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFont(IconFont(assistant ? 13 : 12));
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(m_bg);
        p.drawEllipse(rect());
        p.setPen(m_fg);
        QFont f = font();
        f.setPixelSize(m_assistant ? 13 : 12);
        p.setFont(f);
        p.drawText(rect(), Qt::AlignCenter, m_text);
    }

private:
    QString m_text;
    bool m_assistant = false;
    QColor m_bg;
    QColor m_fg;
};

class UsageBar : public QWidget {
public:
    explicit UsageBar(QWidget* parent = nullptr) : QWidget(parent) {
        setFixedSize(34, 3);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    void SetValue(double ratio, bool warn, const QColor& track, const QColor& fill) {
        m_ratio = std::clamp(ratio, 0.0, 1.0);
        m_warn = warn;
        m_track = track;
        m_fill = fill;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(m_track);
        p.drawRoundedRect(rect(), 2, 2);
        if (m_ratio > 0.0) {
            QRectF r(0, 0, width() * m_ratio, height());
            p.setBrush(m_warn ? QColor(0xf5, 0x9e, 0x0b) : m_fill);
            p.drawRoundedRect(r, 2, 2);
        }
    }

private:
    double m_ratio = 0.0;
    bool m_warn = false;
    QColor m_track;
    QColor m_fill;
};

class ClickableLabel : public QLabel {
public:
    explicit ClickableLabel(QWidget* parent = nullptr) : QLabel(parent) {}
    std::function<void()> onClick;

protected:
    void mouseReleaseEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton && rect().contains(ev->position().toPoint())) {
            if (onClick) onClick();
            ev->accept();
            return;
        }
        QLabel::mouseReleaseEvent(ev);
    }
};

class ClickableFrame : public QFrame {
public:
    explicit ClickableFrame(QWidget* parent = nullptr) : QFrame(parent) {}
    std::function<void()> onClick;
    std::function<void(const QPoint&)> onContext;

protected:
    void mouseReleaseEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton && rect().contains(ev->position().toPoint())) {
            if (onClick) onClick();
            ev->accept();
            return;
        }
        if (ev->button() == Qt::RightButton && rect().contains(ev->position().toPoint())) {
            if (onContext) onContext(ev->globalPosition().toPoint());
            ev->accept();
            return;
        }
        QFrame::mouseReleaseEvent(ev);
    }
};

/* 旧前端 hlGeneric/hlApply 的 Qt 版：注释/字符串/数字/关键字/函数调用近似着色，
   不做完整语法分析。只在 code card 自己的文档上挂，复制仍取原文。 */
class CodeHighlighter : public QSyntaxHighlighter {
public:
    CodeHighlighter(QTextDocument* doc, const QString& langIn, const QColor& text,
                    const QColor& dim, const QColor& cyan)
        : QSyntaxHighlighter(doc) {
        QString lang = langIn.trimmed().toLower();
        if (lang == QStringLiteral("py")) lang = QStringLiteral("python");
        else if (lang == QStringLiteral("js") || lang == QStringLiteral("ts") ||
                 lang == QStringLiteral("typescript")) lang = QStringLiteral("javascript");
        else if (lang == QStringLiteral("sh") || lang == QStringLiteral("shell") ||
                 lang == QStringLiteral("zsh")) lang = QStringLiteral("bash");
        else if (lang == QStringLiteral("cpp") || lang == QStringLiteral("c++") ||
                 lang == QStringLiteral("java")) lang = QStringLiteral("c");
        else if (lang == QStringLiteral("luau")) lang = QStringLiteral("lua");
        else if (lang == QStringLiteral("json")) lang = QStringLiteral("javascript");
        m_lang = lang;
        if (lang == QStringLiteral("python"))
            m_kw = SplitKw(QStringLiteral(
                "False None True and as assert async await break class continue def del elif else except "
                "finally for from global if import in is lambda nonlocal not or pass raise return try "
                "while with yield match case"));
        else if (lang == QStringLiteral("javascript"))
            m_kw = SplitKw(QStringLiteral(
                "async await break case catch class const continue debugger default delete do else enum "
                "export extends false finally for from function if implements import in instanceof "
                "interface let new null of private protected public readonly return static super switch "
                "this throw true try typeof undefined var void while with yield"));
        else if (lang == QStringLiteral("bash"))
            m_kw = SplitKw(QStringLiteral(
                "if then else elif fi for while until do done case esac function in select break continue "
                "return exit local export readonly declare unset shift eval trap echo cd ls pwd grep sed "
                "awk cat chmod chown cp mv rm mkdir rmdir touch find tar zip unzip curl wget sudo apt yum "
                "dnf systemctl service kill ps top df du head tail sort uniq wc xargs tee which whoami git "
                "npm node python pip"));
        else if (lang == QStringLiteral("c"))
            m_kw = SplitKw(QStringLiteral(
                "alignas alignof auto bool break case catch char class const constexpr continue decltype "
                "default delete do double dynamic_cast else enum explicit extern false float for friend "
                "goto if inline int long mutable namespace new noexcept nullptr operator private protected "
                "public register return short signed sizeof static static_cast struct switch template this "
                "throw true try typedef typeid typename union unsigned using virtual void volatile while "
                "include define ifndef endif pragma"));
        else if (lang == QStringLiteral("lua"))
            m_kw = SplitKw(QStringLiteral(
                "and break do else elseif end false for function goto if in local nil not or repeat return "
                "then true until while self"));
        else if (lang == QStringLiteral("sql"))
            m_kw = SplitKw(QStringLiteral(
                "select from where group by order having limit offset as and or not null is like ilike in "
                "between case when then else end distinct join left right inner outer cross on asc desc "
                "union all exists insert into values update set delete create table view index with cast "
                "interval now current_date current_timestamp"));
        m_enabled = !m_kw.isEmpty();

        m_kwFmt.setForeground(Mix(QColor(0x4f, 0x7c, 0xff), text, 0.72));
        m_kwFmt.setFontWeight(QFont::DemiBold);
        m_strFmt.setForeground(QColor(0x10, 0xb9, 0x81));
        m_commentFmt.setForeground(dim);
        m_commentFmt.setFontItalic(true);
        m_numFmt.setForeground(QColor(0xf5, 0x9e, 0x0b));
        m_fnFmt.setForeground(cyan);
    }

protected:
    void highlightBlock(const QString& text) override {
        if (!m_enabled) return;
        int i = 0;
        while (i < text.size()) {
            const QChar c = text.at(i);
            const QChar n = (i + 1 < text.size()) ? text.at(i + 1) : QChar();
            if (c == QLatin1Char('/') && n == QLatin1Char('*')) {
                const int end = text.indexOf(QStringLiteral("*/"), i + 2);
                const int len = (end < 0 ? text.size() : end + 2) - i;
                setFormat(i, len, m_commentFmt);
                i += len;
                continue;
            }
            const bool dashComment = (m_lang == QStringLiteral("lua") ||
                                      m_lang == QStringLiteral("sql")) &&
                                     c == QLatin1Char('-') && n == QLatin1Char('-');
            const bool hashComment = (m_lang != QStringLiteral("lua") &&
                                      m_lang != QStringLiteral("sql")) &&
                                     c == QLatin1Char('#');
            if (dashComment || hashComment ||
                (c == QLatin1Char('/') && n == QLatin1Char('/'))) {
                setFormat(i, text.size() - i, m_commentFmt);
                break;
            }
            if (c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char('`')) {
                int j = i + 1;
                while (j < text.size()) {
                    if (text.at(j) == QLatin1Char('\\') && j + 1 < text.size()) {
                        j += 2;
                        continue;
                    }
                    if (text.at(j) == c) {
                        ++j;
                        break;
                    }
                    ++j;
                }
                setFormat(i, j - i, m_strFmt);
                i = j;
                continue;
            }
            if (c.isDigit()) {
                int j = i + 1;
                while (j < text.size()) {
                    const QChar d = text.at(j);
                    if (d.isDigit() || d == QLatin1Char('.') || d == QLatin1Char('e') ||
                        d == QLatin1Char('E') || d == QLatin1Char('+') || d == QLatin1Char('-')) {
                        ++j;
                    } else {
                        break;
                    }
                }
                setFormat(i, j - i, m_numFmt);
                i = j;
                continue;
            }
            if (c.isLetter() || c == QLatin1Char('_') || c == QLatin1Char('@')) {
                int j = i + 1;
                while (j < text.size()) {
                    const QChar d = text.at(j);
                    if (d.isLetterOrNumber() || d == QLatin1Char('_') || d == QLatin1Char('@') ||
                        d == QLatin1Char('#')) {
                        ++j;
                    } else {
                        break;
                    }
                }
                const QString word = text.mid(i, j - i);
                if (m_kw.contains(word) || m_kw.contains(word.toLower())) {
                    setFormat(i, j - i, m_kwFmt);
                } else {
                    int k = j;
                    while (k < text.size() && (text.at(k) == QLatin1Char(' ') ||
                                               text.at(k) == QLatin1Char('\t'))) {
                        ++k;
                    }
                    if (k < text.size() && text.at(k) == QLatin1Char('('))
                        setFormat(i, j - i, m_fnFmt);
                }
                i = j;
                continue;
            }
            ++i;
        }
    }

private:
    static QSet<QString> SplitKw(const QString& words) {
        QSet<QString> s;
        for (const QString& w : words.split(QLatin1Char(' '), Qt::SkipEmptyParts)) s.insert(w);
        return s;
    }
    QString m_lang;
    bool m_enabled = false;
    QSet<QString> m_kw;
    QTextCharFormat m_kwFmt, m_strFmt, m_commentFmt, m_numFmt, m_fnFmt;
};

/* 历史侧栏的滚动容器：普通 QWidget + 手工抬 m_histHost，刻意不用 QScrollArea。
   QScrollArea 的 viewport 在 Windows 是原生子窗，会盖住侧栏外的普通控件；这里
   只靠父子裁剪 + 一个非原生 QScrollBar，保证覆盖层里的历史条目是真控件可点。 */
class HistoryViewport : public QWidget {
public:
    explicit HistoryViewport(QWidget* parent = nullptr) : QWidget(parent) {}
    std::function<void(int)> onWheel;
    std::function<void()> onResize;

protected:
    void wheelEvent(QWheelEvent* ev) override {
        if (onWheel) {
            int dy = ev->angleDelta().y();
            if (dy == 0) dy = ev->pixelDelta().y();
            if (dy != 0) {
                onWheel(dy);
                ev->accept();
                return;
            }
        }
        QWidget::wheelEvent(ev);
    }
    void resizeEvent(QResizeEvent* ev) override {
        QWidget::resizeEvent(ev);
        if (onResize) onResize();
    }
};

/* 旧 CSS 的 .ai-reason-toggle：13px 方框 + 手绘对勾，点击整行切换。 */
class ReasonToggle : public QAbstractButton {
public:
    explicit ReasonToggle(QWidget* parent = nullptr) : QAbstractButton(parent) {
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::NoFocus);
        m_font = font();
        m_font.setPixelSize(12);
        setFont(m_font);
    }

    QSize sizeHint() const override {
        QFontMetrics fm(m_font);
        return QSize(fm.horizontalAdvance(text()) + 22, 20);
    }

    void SetPalette(const QColor& text, const QColor& accent, const QColor& tertiary,
                    const QColor& bg) {
        m_text = text;
        m_accent = accent;
        m_tertiary = tertiary;
        m_bg = bg;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const int box = 13;
        QRectF r(0, (height() - box) / 2.0, box, box);
        QColor border = isChecked() ? QColor(m_accent.red(), m_accent.green(), m_accent.blue(), 200)
                                    : QColor(m_tertiary.red(), m_tertiary.green(), m_tertiary.blue(), 178);
        p.setPen(QPen(border, 1));
        p.setBrush(isChecked() ? Mix(m_accent, m_bg, 0.20) : m_bg);
        p.drawRoundedRect(r, 3, 3);
        if (isChecked()) {
            p.setPen(QPen(m_accent, 1.6));
            p.drawLine(QPointF(3.3, 6.6), QPointF(5.6, 9.3));
            p.drawLine(QPointF(5.6, 9.3), QPointF(10.2, 2.9));
        }
        p.setPen(underMouse() ? m_text : QColor(m_text.red(), m_text.green(), m_text.blue(), 220));
        p.drawText(QRectF(box + 7, 0, width() - box - 7, height()), Qt::AlignVCenter | Qt::AlignLeft, text());
    }

private:
    QColor m_text = QColor(0x9a, 0xa3, 0xb5);
    QColor m_accent = QColor(0x4f, 0x7c, 0xff);
    QColor m_tertiary = QColor(0x5c, 0x65, 0x77);
    QColor m_bg = QColor(0x1b, 0x20, 0x30);
    QFont m_font;
};

class TypingDots : public QWidget {public:
    explicit TypingDots(QWidget* parent = nullptr) : QWidget(parent) {
        setFixedSize(60, 20);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        m_timer.setInterval(160);
        QObject::connect(&m_timer, &QTimer::timeout, [this] {
            m_phase = (m_phase + 1) % 3;
            update();
        });
        m_timer.start();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        for (int i = 0; i < 3; ++i) {
            const int d = (i + m_phase) % 3;
            QColor c = m_color;
            c.setAlpha(d == 0 ? 255 : (d == 1 ? 160 : 90));
            p.setBrush(c);
            p.drawEllipse(QPointF(9 + i * 12, 10 - (d == 0 ? 2 : 0)), 2.6, 2.6);
        }
    }

public:
    void SetColor(const QColor& c) {
        m_color = c;
        update();
    }

private:
    QTimer m_timer;
    int m_phase = 0;
    QColor m_color = QColor(0x5c, 0x65, 0x77);
};

/* 输入框：Enter 发送 / Shift+Enter 换行；不做 Q_OBJECT，避免 moc。 */
class AiInputEdit : public QPlainTextEdit {
public:
    std::function<void()> onSend;
    std::function<void(bool)> onFocusChange;

    explicit AiInputEdit(QWidget* parent = nullptr) : QPlainTextEdit(parent) {}

protected:
    void keyPressEvent(QKeyEvent* ev) override {
        if ((ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter) &&
            !(ev->modifiers() & Qt::ShiftModifier)) {
            if (onSend) onSend();
            ev->accept();
            return;
        }
        QPlainTextEdit::keyPressEvent(ev);
    }

    void focusInEvent(QFocusEvent* ev) override {
        QPlainTextEdit::focusInEvent(ev);
        if (onFocusChange) onFocusChange(true);
    }

    void focusOutEvent(QFocusEvent* ev) override {
        QPlainTextEdit::focusOutEvent(ev);
        if (onFocusChange) onFocusChange(false);
    }
};

/* 空态建议 chip 的自然宽度换行布局（旧 .ai-suggestions 是 flex-wrap + center）：
   QGridLayout 会把每列拉成等宽，视觉上比旧前端“药丸”重很多。 */
class FlowLayout : public QLayout {
public:
    explicit FlowLayout(QWidget* parent = nullptr, int margin = 0, int hSpacing = 8,
                        int vSpacing = 8)
        : QLayout(parent), m_hSpace(hSpacing), m_vSpace(vSpacing) {
        setContentsMargins(margin, margin, margin, margin);
    }
    ~FlowLayout() override {
        while (QLayoutItem* item = takeAt(0)) delete item;
    }

    void addItem(QLayoutItem* item) override { m_items.append(item); }
    int horizontalSpacing() const {
        return m_hSpace >= 0 ? m_hSpace : smartSpacing(QStyle::PM_LayoutHorizontalSpacing);
    }
    int verticalSpacing() const {
        return m_vSpace >= 0 ? m_vSpace : smartSpacing(QStyle::PM_LayoutVerticalSpacing);
    }
    int count() const override { return m_items.size(); }
    QLayoutItem* itemAt(int index) const override { return m_items.value(index); }
    QLayoutItem* takeAt(int index) override {
        if (index < 0 || index >= m_items.size()) return nullptr;
        return m_items.takeAt(index);
    }
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return doLayout(QRect(0, 0, width, 0), true); }
    QSize minimumSize() const override {
        QSize s;
        for (QLayoutItem* item : m_items) s = s.expandedTo(item->minimumSize());
        const int m = contentsMargins().left() + contentsMargins().right();
        const int n = contentsMargins().top() + contentsMargins().bottom();
        return s + QSize(m, n);
    }
    QSize sizeHint() const override {
        QSize s;
        for (QLayoutItem* item : m_items) s = s.expandedTo(item->sizeHint());
        const int m = contentsMargins().left() + contentsMargins().right();
        const int n = contentsMargins().top() + contentsMargins().bottom();
        return s + QSize(m, n);
    }
    void setGeometry(const QRect& rect) override {
        QLayout::setGeometry(rect);
        doLayout(rect, false);
    }

private:
    int smartSpacing(QStyle::PixelMetric pm) const {
        QObject* parent = this->parent();
        if (!parent) return -1;
        if (parent->isWidgetType()) {
            QWidget* pw = static_cast<QWidget*>(parent);
            return pw->style()->pixelMetric(pm, nullptr, pw);
        }
        return static_cast<QLayout*>(parent)->spacing();
    }

    int doLayout(const QRect& rect, bool testOnly) const {
        const QRect eff = rect.adjusted(contentsMargins().left(), contentsMargins().top(),
                                        -contentsMargins().right(), -contentsMargins().bottom());
        struct Row { QVector<QLayoutItem*> items; int width = 0; int height = 0; };
        QVector<Row> rows;
        Row row;
        int x = 0;
        for (QLayoutItem* item : m_items) {
            if (item->isEmpty()) continue;
            const QSize sz = item->sizeHint();
            if (x > 0 && x + sz.width() > eff.width()) {
                rows.append(row);
                row = Row();
                x = 0;
            }
            row.items.append(item);
            row.width = x + sz.width();
            row.height = std::max(row.height, sz.height());
            x += sz.width() + horizontalSpacing();
        }
        if (!row.items.isEmpty()) rows.append(row);

        int y = eff.y();
        for (const Row& r : rows) {
            int px = eff.x() + std::max(0, (eff.width() - r.width) / 2);
            for (QLayoutItem* item : r.items) {
                const QSize sz = item->sizeHint();
                if (!testOnly) item->setGeometry(QRect(QPoint(px, y), sz));
                px += sz.width() + horizontalSpacing();
            }
            y += r.height + verticalSpacing();
        }
        const int used = y - verticalSpacing() - rect.y();
        return testOnly ? (used < 0 ? 0 : used) : rect.height();
    }

    QVector<QLayoutItem*> m_items;
    int m_hSpace;
    int m_vSpace;
};


} // namespace

class AiPanelWidget : public QWidget {
public:
    AiPanelWidget(AiSess* sess, QWidget* parent) : QWidget(parent), m_sess(sess) {
        setObjectName(QStringLiteral("aiPanel"));
        setAttribute(Qt::WA_StyledBackground, true);
        setAutoFillBackground(false);
        setFocusPolicy(Qt::StrongFocus);
        m_pal = MakePal(sess, true);
        m_mdCss = MarkdownCss();
        BuildUi();
        m_lastBuild.start();
        m_throttle.setSingleShot(true);
        m_throttle.setInterval(100);
        connect(&m_throttle, &QTimer::timeout, this, [this] {
            m_pending = false;
            SyncNow();
        });
    }

    void FocusInput() { m_input->setFocus(Qt::OtherFocusReason); }

    QSize minimumSizeHint() const override { return QSize(0, 0); }
    QSize sizeHint() const override { return QSize(0, 0); }

    void ApplySkin() {
        if (!m_sess) return;
        m_pal = MakePal(m_sess, false);
        m_mdCss = MarkdownCss();
        setStyleSheet(PanelCss());
        RefreshConfigPalette();
        UpdateInputPalette();
        RefreshChrome();
        m_forceBuild = true;
        Sync();
        if (m_historyVisible) RefreshHistory();
    }

    void ShowToast(const QString& text, bool warn) {
        /* 面板内覆盖层报警在部分宿主布局下会被滚动区盖住；提示同时走宿主
           右下角 Toast 兜底（路径不存在、复制成功这类反馈不能静默）。 */
        if (m_sess && m_sess->tok && g_host &&
            g_host->size >= offsetof(XjsPluginHost, Toast) + sizeof(void*)) {
            const QByteArray utf8 = text.toUtf8();
            g_host->Toast(g_ctx, m_sess->tok, utf8.constData(),
                          warn ? XJS_PLUGIN_TOAST_WARN : XJS_PLUGIN_TOAST_INFO);
        }
        if (!m_toast) return;
        const int seq = ++m_toastSeq;
        const QColor dot = warn ? m_pal.pink : m_pal.accent;
        m_toast->setText(QStringLiteral("<span style=\"color:%1\">●</span>&nbsp; %2")
                             .arg(Hex(dot), Esc(text)));
        m_toast->adjustSize();
        m_toast->show();
        PositionToast();
        m_toast->raise();
        QTimer::singleShot(2600, this, [this, seq] {
            if (seq == m_toastSeq && m_toast) m_toast->hide();
        });
    }

    void Sync() {
        if (!m_sess) return;
        const QString key = BuildChatKey();
        if (!m_forceBuild && key == m_lastKey) {
            RefreshChrome();
            if (m_historyVisible) RefreshHistory();
            return;
        }
        if (m_lastBuild.isValid() && m_lastBuild.elapsed() < 100) {
            m_pending = true;
            if (!m_throttle.isActive()) m_throttle.start();
            return;
        }
        SyncNow();
    }

protected:
    void resizeEvent(QResizeEvent* ev) override {
        QWidget::resizeEvent(ev);
        if (width() <= 0 || height() <= 0) return;
        QPainterPath path;
        path.addRoundedRect(QRectF(rect()), 10, 10);
        setMask(QRegion(path.toFillPolygon().toPolygon()));

        if (m_historySidebar) {
            if (width() <= 760) {
                m_historySidebar->setGeometry(width() - 260, 0, 260, height());
            } else {
                m_historySidebar->setGeometry(width() - 260, 0, 260, height());
            }
        }
        if (m_lightbox && m_lightbox->isVisible()) {
            m_lightbox->setGeometry(rect());
            UpdateLightbox();
        }
        if (m_statusText) m_statusText->setVisible(width() >= 640);
        UpdateToolbarCompact();
        if (m_filePolicy) UpdatePolicyLabels();
        UpdateComposerCompact();
        PositionToast();

        /* 气泡宽度随面板宽度现算；尺寸变了就重排一帧。 */
        if (m_thread && m_lastThreadWidth > 0 && width() != m_lastThreadWidth) {
            m_forceBuild = true;
            QTimer::singleShot(0, this, [this] {
                if (m_sess) Sync();
            });
        }
    }

private:
    struct Palette {
        QColor bg, raised, text, secondary, tertiary, accent, cyan, emerald, amber, pink;
        QColor userAccent, border, overlay, divider, hover, sideBg;
    };

    static QColor Col(const Gdiplus::Color& c, const QColor& fallback) {
        if (c.GetA() == 0) return fallback;
        return QColor(c.GetR(), c.GetG(), c.GetB(), c.GetA());
    }

    Palette MakePal(const AiSess* s, bool fallbackOnly) const {
        Q_UNUSED(fallbackOnly);
        Palette p;
        p.bg = s ? Col(s->cBg, QColor(0x14, 0x17, 0x1f)) : QColor(0x14, 0x17, 0x1f);
        p.raised = s ? Col(s->cPanel, QColor(0x1b, 0x20, 0x30)) : QColor(0x1b, 0x20, 0x30);
        p.text = s ? Col(s->cText, QColor(0xe8, 0xea, 0xf0)) : QColor(0xe8, 0xea, 0xf0);
        p.secondary = s ? Col(s->cDim, QColor(0x9a, 0xa3, 0xb5)) : QColor(0x9a, 0xa3, 0xb5);
        p.accent = s ? Col(s->cAccent, QColor(0x4f, 0x7c, 0xff)) : QColor(0x4f, 0x7c, 0xff);
        p.tertiary = Mix(p.secondary, p.bg, 0.48);
        p.cyan = QColor(0x0e, 0xa5, 0xe9);
        p.emerald = QColor(0x10, 0xb9, 0x81);
        p.amber = QColor(0xf5, 0x9e, 0x0b);
        p.pink = QColor(0xef, 0x44, 0x44);
        p.userAccent = QColor(0xf9, 0x73, 0x16);
        p.border = QColor(p.text.red(), p.text.green(), p.text.blue(), 46);
        p.overlay = QColor(p.text.red(), p.text.green(), p.text.blue(), 94);
        p.divider = QColor(p.text.red(), p.text.green(), p.text.blue(), 38);
        p.hover = QColor(p.text.red(), p.text.green(), p.text.blue(), 31);
        p.sideBg = Mix(p.raised, p.bg, 0.55);
        return p;
    }

    QString MarkdownCss() const {
        return QStringLiteral(
                   "body{color:%1;font-family:'Microsoft YaHei UI','Microsoft YaHei',sans-serif;"
                   "font-size:12.5px;line-height:1.72;}"
                   "p{margin:0 0 6px;}p:last-child{margin-bottom:0;}"
                   "ul,ol{margin:4px 0;padding-left:18px;}li{margin:2px 0;}"
                   "strong{font-weight:600;color:%1;}em{color:%1;}"
                   "s,del{color:%2;text-decoration:line-through;}"
                   "a{color:%4;text-decoration:none;}"
                   "code{background-color:%5;color:%6;font-family:Consolas,'Cascadia Mono',monospace;"
                   "font-size:11.5px;}"
                   "pre{background-color:%7;border:1px solid %3;padding:8px 10px;white-space:pre-wrap;"
                   "font-family:Consolas,'Cascadia Mono',monospace;font-size:11.5px;}"
                   "blockquote{margin:6px 0;padding:6px 10px;border-left:3px solid %8;"
                   "background-color:%9;color:%2;}"
                   "h1,h2,h3,h4{margin:10px 0 6px;font-weight:600;}"
                   "h1{font-size:17px;border-bottom:1px solid %3;padding-bottom:4px;}"
                   "h2{font-size:15.5px;}h3{font-size:14px;}h4{font-size:13px;}"
                   "table{width:100%;border-collapse:collapse;font-size:12px;}"
                   "th,td{padding:5px 9px;border:1px solid %3;text-align:left;}"
                   "th{background-color:%10;color:%11;font-weight:600;}h5,h6{margin:8px 0 5px;}"
                   "hr{border:0;height:1px;background-color:%3;}")
            .arg(Hex(m_pal.text), Hex(m_pal.secondary), Hex(m_pal.divider), Hex(m_pal.cyan),
                 Rgba(m_pal.accent, 34), Hex(Mix(m_pal.accent, m_pal.text, 0.8)),
                 Rgba(m_pal.text, 10), Rgba(m_pal.accent, 140), Rgba(m_pal.accent, 18),
                 Rgba(m_pal.accent, 31), Hex(Mix(m_pal.accent, m_pal.text, 0.72)));
    }

    QString StripPathTail(QString p) const {
        static const QString closers = QStringLiteral(")]}】」』》〉");
        static const QString openers = QStringLiteral("([{【「『《〈");
        for (;;) {
            if (p.isEmpty()) return p;
            const QChar ch = p.back();
            const int ci = closers.indexOf(ch);
            if (ci >= 0) {
                const QChar op = openers.at(ci);
                if (p.count(ch) > p.count(op)) {
                    p.chop(1);
                    continue;
                }
                return p;
            }
            if (QStringLiteral(".,。，;；:!?…'\"“”‘’").contains(ch)) {
                p.chop(1);
                continue;
            }
            return p;
        }
    }

    QString PathAnchor(const QString& path) const {
        const QString href = QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded);
        return QStringLiteral(
                   "<a href=\"%1\" style=\"color:%2;text-decoration:underline;\" "
                   "title=\"点击打开 · 右键更多操作\">%3</a>")
            .arg(href, Hex(m_pal.cyan), Esc(path));
    }

    QString ModeLabel(const QString& modeIn) const {
        const QString mode = modeIn.trimmed().toLower();
        if (mode == QStringLiteral("wildcard")) return QStringLiteral("通配符");
        if (mode == QStringLiteral("regex")) return QStringLiteral("正则");
        if (mode == QStringLiteral("sql")) return QStringLiteral("SQL");
        if (mode == QStringLiteral("lua")) return QStringLiteral("Lua过滤");
        if (mode == QStringLiteral("lua-exec") || mode == QStringLiteral("lua_exec"))
            return QStringLiteral("Lua执行");
        return modeIn.trimmed();
    }

    QString SearchAnchor(const QString& rawHref, const QString& label) const {
        const QString href = rawHref;
        const QUrl u(href);
        const QUrlQuery q(u);
        QString text = q.queryItemValue(QStringLiteral("text"), QUrl::FullyDecoded).trimmed();
        if (text.isEmpty()) text = label.trimmed();
        QString mode = q.queryItemValue(QStringLiteral("mode"), QUrl::FullyDecoded).trimmed().toLower();
        if (mode == QStringLiteral("lua_exec")) mode = QStringLiteral("lua-exec");
        if (text.isEmpty()) return QString();
        const QString shown = label.trimmed().isEmpty() ? text : label.trimmed();
        const QString bg = Rgba(m_pal.accent, 24);
        const QString border = Rgba(m_pal.accent, 110);
        QString chip = QStringLiteral(
                          "<span style=\"background-color:%1;border:1px solid %2;\">"
                          "<a href=\"%3\" style=\"color:%4;text-decoration:none;font-size:11.5px;\" "
                          "title=\"%5\">"
                          "<span style=\"font-family:'Segoe Fluent Icons';color:%4;\">&#xE721;</span>"
                          "&nbsp;%6")
                          .arg(bg, border, Esc(href), Hex(m_pal.text),
                               Esc(QStringLiteral("点击执行搜索: ") + text +
                                   QStringLiteral(" · 右键更多操作")),
                               Esc(shown));
        if (!mode.isEmpty()) {
            chip += QStringLiteral(
                        "&nbsp;<span style=\"background-color:%1;color:%2;font-size:9px;\">%3</span>")
                        .arg(Rgba(m_pal.accent, 54), Hex(Mix(m_pal.accent, m_pal.text, 0.82)),
                             Esc(ModeLabel(mode)));
        }
        chip += QStringLiteral(
                    "&nbsp;<span style=\"font-family:'Segoe Fluent Icons';color:%1;\">&#xE768;</span>"
                    "</a></span>")
                    .arg(Hex(m_pal.tertiary));
        return chip;
    }

    QString StyleActionLinks(const QString& html) const {
        static const QRegularExpression re(
            QStringLiteral(R"RE(<a\s+[^>]*href="(xjs://[^"]+)"[^>]*>(.*?)</a>)RE"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
        QString out;
        int last = 0;
        auto it = re.globalMatch(html);
        while (it.hasNext()) {
            const auto m = it.next();
            QString href = m.captured(1);
            href.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
            const QUrl u(href);
            if (u.scheme() != QStringLiteral("xjs") || u.host() != QStringLiteral("search")) continue;
            QString label = m.captured(2);
            label.remove(QRegularExpression(QStringLiteral("<[^>]+>")));
            label = label.trimmed();
            const QString chip = SearchAnchor(href, label);
            if (chip.isEmpty()) continue;
            out += html.mid(last, m.capturedStart() - last);
            out += chip;
            last = m.capturedEnd();
        }
        if (last == 0) return html;
        out += html.mid(last);
        return out;
    }

    void RunActionSearch(const QUrl& u, bool execute) {
        if (!m_sess || !g_host || !g_host->SearchSetText) {
            ShowToast(QStringLiteral("当前宿主不支持发起搜索"), true);
            return;
        }
        const QUrlQuery q(u);
        QString text = q.queryItemValue(QStringLiteral("text"), QUrl::FullyDecoded).trimmed();
        QString mode = q.queryItemValue(QStringLiteral("mode"), QUrl::FullyDecoded).trimmed().toLower();
        if (text.isEmpty()) return;
        if (mode == QStringLiteral("lua_exec")) mode = QStringLiteral("lua-exec");
        const QByteArray text8 = text.toUtf8();
        const QByteArray mode8 = mode.toUtf8();
        const int rc = g_host->SearchSetText(g_ctx, m_sess->tok, text8.constData(),
                                            mode.isEmpty() ? nullptr : mode8.constData(),
                                            execute ? 1 : 0);
        if (rc == XJS_PLUGIN_OK)
            ShowToast(execute ? QStringLiteral("已发起搜索")
                              : QStringLiteral("已填入搜索框"), false);
        else
            ShowToast(QStringLiteral("搜索未能发起"), true);
    }

    void ShowSearchMenu(const QString& href, const QPoint& globalPos) {
        QMenu* menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        QAction* run = menu->addAction(QStringLiteral("执行搜索"));
        QAction* fill = menu->addAction(QStringLiteral("只填入, 不执行"));
        menu->addSeparator();
        QAction* copyText = menu->addAction(QStringLiteral("复制搜索词"));
        const QUrl u(href);
        const QUrlQuery q(u);
        const QString text = q.queryItemValue(QStringLiteral("text"), QUrl::FullyDecoded).trimmed();
        connect(run, &QAction::triggered, this, [this, u] { RunActionSearch(u, true); });
        connect(fill, &QAction::triggered, this, [this, u] { RunActionSearch(u, false); });
        connect(copyText, &QAction::triggered, this, [this, text] {
            QApplication::clipboard()->setText(text);
            ShowToast(QStringLiteral("搜索词已复制"), false);
        });
        /* 非阻塞：exec 会卡住宿主 UI 线程，MCP 随后连截图都进不来；
           旧前端菜单也是点完即关，popup 语义一致。 */
        menu->popup(globalPos);
    }

    /* 旧前端 .ai-chip：violet 边框卡片 + 搜索词 + 模式徽标 + 右侧箭头；
       用真控件而不是 QTextBrowser 里的 anchor，点击/右键才能走 MCP 注入。 */
    QWidget* MakeSearchChip(QString href, const QString& label, int maxW, QWidget* parent) {
        href.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
        const QUrl u(href);
        const QUrlQuery q(u);
        QString text = q.queryItemValue(QStringLiteral("text"), QUrl::FullyDecoded).trimmed();
        if (text.isEmpty()) text = label.trimmed();
        QString mode = q.queryItemValue(QStringLiteral("mode"), QUrl::FullyDecoded).trimmed().toLower();
        if (mode == QStringLiteral("lua_exec")) mode = QStringLiteral("lua-exec");
        const QString shown = label.trimmed().isEmpty() ? text : label.trimmed();
        if (shown.isEmpty()) return nullptr;
        const QColor violet(0x4f, 0x7c, 0xff);   /* 旧前端 --accent-violet */

        auto* chip = new ClickableFrame(parent);
        chip->setObjectName(QStringLiteral("aiChip"));
        chip->setAttribute(Qt::WA_StyledBackground, true);
        chip->setCursor(Qt::PointingHandCursor);
        chip->setToolTip(QStringLiteral("点击执行搜索: ") + text +
                         QStringLiteral(" · 右键更多操作"));
        chip->setStyleSheet(QStringLiteral(
            "QFrame#aiChip{background:%1;border:1px solid %2;border-radius:8px;}"
            "QFrame#aiChip:hover{background:%3;border-color:%4;}")
                                .arg(Rgba(violet, 20), Rgba(violet, 104),
                                     Rgba(violet, 40), Rgba(violet, 168)));

        auto* row = new QHBoxLayout(chip);
        row->setContentsMargins(10, 0, 8, 0);
        row->setSpacing(7);
        auto* icon = new QLabel(kGlyphSearch, chip);
        icon->setStyleSheet(QStringLiteral(
            "color:%1;background:transparent;font-family:'Segoe Fluent Icons';font-size:13px;")
                                .arg(Hex(violet)));
        icon->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        row->addWidget(icon);

        const int modeW = mode.isEmpty() ? 0 : 62;
        const int available = std::max(48, maxW - 24 - 14 - modeW - 22);
        QFont f = QApplication::font();
        f.setPixelSize(12);
        const QFontMetrics fm(f);
        const QString elided = fm.elidedText(shown, Qt::ElideRight, available);
        auto* textLab = new QLabel(elided, chip);
        textLab->setFont(f);
        textLab->setStyleSheet(QStringLiteral(
            "color:%1;background:transparent;font-family:Consolas,'Cascadia Mono',monospace;"
            "font-size:11.5px;").arg(Hex(m_pal.text)));
        textLab->setFixedWidth(std::min(available, fm.horizontalAdvance(elided) + 2));
        textLab->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        row->addWidget(textLab);
        row->addStretch(1);

        if (!mode.isEmpty()) {
            auto* modeLab = new QLabel(ModeLabel(mode), chip);
            modeLab->setAlignment(Qt::AlignCenter);
            modeLab->setFixedHeight(17);
            modeLab->setStyleSheet(QStringLiteral(
                "color:%1;background:%2;border-radius:8px;padding:0 7px;font-size:9px;")
                                       .arg(Hex(Mix(violet, m_pal.text, 0.82)),
                                            Rgba(violet, 46)));
            modeLab->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            row->addWidget(modeLab);
        }

        auto* go = new QLabel(kGlyphGo, chip);
        go->setStyleSheet(QStringLiteral(
            "color:%1;background:transparent;font-family:'Segoe Fluent Icons';font-size:10px;")
                              .arg(Hex(m_pal.tertiary)));
        go->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        row->addWidget(go);

        const int chipW = std::min(maxW, 10 + 14 + 7 +
                                                std::min(available, fm.horizontalAdvance(elided) + 2) +
                                                7 + modeW + 7 + 10 + 8);
        chip->setFixedSize(std::max(80, chipW), 30);
        chip->onClick = [this, u] { RunActionSearch(u, true); };
        chip->onContext = [this, href](const QPoint& gp) { ShowSearchMenu(href, gp); };
        return chip;
    }

    bool DecodePathHref(const QString& href, QString* path) const {
        if (href.startsWith(QStringLiteral("xjs-path:"))) {
            if (path) *path = QUrl::fromPercentEncoding(href.mid(9).toUtf8());
            return path && !path->isEmpty();
        }
        const QUrl u(href);
        if (u.isLocalFile()) {
            if (path) *path = u.toLocalFile();
            return path && !path->isEmpty();
        }
        return false;
    }

    void OpenPath(const QString& path) {
        if (path.isEmpty()) return;
        const QFileInfo fi(path);
        if (!fi.exists()) {
            ShowToast(QStringLiteral("路径不存在：%1").arg(QDir::toNativeSeparators(path)), true);
            return;
        }
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(fi.absoluteFilePath())))
            ShowToast(QStringLiteral("无法打开：%1").arg(QDir::toNativeSeparators(path)), true);
    }

    void RevealPath(const QString& path) {
        if (path.isEmpty()) return;
        const QFileInfo fi(path);
        if (!fi.exists()) {
            ShowToast(QStringLiteral("路径不存在：%1").arg(QDir::toNativeSeparators(path)), true);
            return;
        }
        if (fi.isDir()) {
            OpenPath(path);
            return;
        }
        const QString native = QDir::toNativeSeparators(fi.absoluteFilePath());
        if (!QProcess::startDetached(QStringLiteral("explorer.exe"),
                                     QStringList() << (QStringLiteral("/select,") + native)))
            ShowToast(QStringLiteral("无法定位：%1").arg(native), true);
    }

    void ShowPathMenu(const QString& path, const QPoint& globalPos) {
        QMenu* menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        QAction* open = menu->addAction(QStringLiteral("打开"));
        QAction* reveal = menu->addAction(QStringLiteral("在资源管理器中显示"));
        QAction* copy = menu->addAction(QStringLiteral("复制路径"));
        connect(open, &QAction::triggered, this, [this, path] { OpenPath(path); });
        connect(reveal, &QAction::triggered, this, [this, path] { RevealPath(path); });
        connect(copy, &QAction::triggered, this, [this, path] {
            QApplication::clipboard()->setText(path);
            ShowToast(QStringLiteral("路径已复制"), false);
        });
        menu->popup(globalPos);
    }

    void OpenPathHref(const QString& href) {
        QString path;
        if (DecodePathHref(href, &path)) OpenPath(path);
    }

    QLabel* MakePathLabel(const QString& path, QWidget* parent) {
        auto* lab = new QLabel(PathAnchor(path), parent);
        lab->setTextFormat(Qt::RichText);
        lab->setWordWrap(true);
        lab->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
        lab->setStyleSheet(QStringLiteral("QLabel{background:transparent;font-size:11px;line-height:1.5;}"));
        connect(lab, &QLabel::linkActivated, this, [this](const QString& href) { OpenPathHref(href); });
        lab->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(lab, &QWidget::customContextMenuRequested, this,
                [this, lab, path](const QPoint& pos) { ShowPathMenu(path, lab->mapToGlobal(pos)); });
        return lab;
    }

    void AttachPathBrowser(QTextBrowser* b) {
        connect(b, &QTextBrowser::anchorClicked, b, [this](const QUrl& u) {
            if (u.scheme() == QStringLiteral("xjs")) {
                if (u.host() == QStringLiteral("search")) RunActionSearch(u, true);
                else if (u.host() == QStringLiteral("open") || u.host() == QStringLiteral("reveal")) {
                    const QUrlQuery q(u);
                    const QString p = q.queryItemValue(QStringLiteral("path"), QUrl::FullyDecoded).trimmed();
                    if (!p.isEmpty()) {
                        if (u.host() == QStringLiteral("reveal")) RevealPath(p);
                        else OpenPath(p);
                    }
                }
                return;
            }
            if (u.isLocalFile()) {
                OpenPath(u.toLocalFile());
                return;
            }
            QString path;
            if (DecodePathHref(u.toString(), &path)) {
                OpenPath(path);
                return;
            }
            if (!u.isEmpty()) QDesktopServices::openUrl(u);
        });
        b->viewport()->setContextMenuPolicy(Qt::CustomContextMenu);
        b->installEventFilter(this);
        b->viewport()->installEventFilter(this);
        connect(b->viewport(), &QWidget::customContextMenuRequested, b, [this, b](const QPoint& pos) {
            if (m_suppressContextMenu) return;
            QString href = b->anchorAt(pos);
            if (href.startsWith(QStringLiteral("xjs://search"))) {
                ShowSearchMenu(href, b->viewport()->mapToGlobal(pos));
                return;
            }
            QString path;
            if (DecodePathHref(href, &path)) {
                ShowPathMenu(path, b->viewport()->mapToGlobal(pos));
                return;
            }
            QMenu* menu = b->createStandardContextMenu();
            if (menu) {
                menu->exec(b->viewport()->mapToGlobal(pos));
                delete menu;
            }
        });
    }

    /* 旧前端 linkifyPaths 的 Qt 版：只在正文文本节点里识别 Windows 盘符路径，
       跳过标签 / 实体 / 已有链接 / 行内代码；句尾标点剥出链接外。 */
    /* 路径边界按旧前端 PATH_RE：只硬停在 ASCII 空白/引号/尖括号/管道/星号/冒号/问号/斜杠，
       全角标点与汉字段照吞；真实边界交给存在性梯子（ResolvePathText）裁断。 */
    bool PathStopChar(QChar ch) const {
        return ch.isSpace() || QStringLiteral("'\"`<>|*/:?").contains(ch);
    }

    int ExtendPathEnd(const QString& text, int end) const {
        int k = end;
        for (;;) {
            if (k >= text.size() || text.at(k) != QLatin1Char(' ')) break;
            int j = k + 1;
            while (j < text.size() && !PathStopChar(text.at(j))) ++j;
            if (j <= k + 2) break;   /* 只有单字符的下一段多半是正文里的 " C:"，不并入 */
            k = j;   /* 路径中夹空格：全量并入，存在性决定真实边界 */
        }
        return k;
    }

    QString ResolvePathText(const QString& raw) const {
        const QString clean = raw.trimmed();
        if (QFileInfo::exists(clean)) return clean;
        const QString stripped = StripPathTail(clean);
        if (QFileInfo::exists(stripped)) return stripped;
        static const QString seps = QStringLiteral("。，、；：！？…");
        for (int i = raw.size() - 1; i >= 4; --i) {
            if (!seps.contains(raw.at(i))) continue;
            const QString cand = StripPathTail(raw.left(i).trimmed());
            if (QFileInfo::exists(cand)) return cand;
        }
        /* 路径不存在时也把句读截断：否则链接会把整句中文吞进 href。 */
        for (int i = 4; i < raw.size(); ++i) {
            if (!seps.contains(raw.at(i))) continue;
            const QString cand = StripPathTail(raw.left(i).trimmed());
            if (cand.size() >= 4) return cand;
        }
        return stripped;
    }

    QString LinkifyHtml(const QString& html) const {
        static const QRegularExpression re(QString::fromUtf8(
            R"((?<![A-Za-z0-9])(?:[A-Za-z]:[\\/]|\\\\)[^\s'\"`<>|*/:?]+)"));
        QString out;
        QString text;
        bool inA = false;
        bool inCode = false;
        auto flush = [&] {
            if (text.isEmpty()) return;
            if (inA || inCode) {
                out += text;
                text.clear();
                return;
            }
            QString linked;
            int last = 0;
            auto it = re.globalMatch(text);
            while (it.hasNext()) {
                const auto m = it.next();
                const int start = static_cast<int>(m.capturedStart());
                const QString raw = m.captured();
                const int end = ExtendPathEnd(text, start + static_cast<int>(raw.size()));
                if (start < last) continue;
                const QString path = ResolvePathText(text.mid(start, end - start));
                if (path.size() < 4) continue;
                linked += text.mid(last, start - last);
                linked += PathAnchor(path);
                linked += text.mid(start + path.size(), end - start - path.size());
                last = end;
            }
            linked += text.mid(last);
            out += linked;
            text.clear();
        };
        int i = 0;
        while (i < html.size()) {
            if (html.at(i) == QLatin1Char('<')) {
                flush();
                const int close = html.indexOf(QLatin1Char('>'), i);
                if (close < 0) {
                    out += html.mid(i);
                    break;
                }
                const QString tag = html.mid(i + 1, close - i - 1);
                QString name = tag;
                const int sp = name.indexOf(QRegularExpression(QStringLiteral("\\s")));
                if (sp >= 0) name = name.left(sp);
                const QString lower = name.toLower();
                if (lower == QStringLiteral("/a")) inA = false;
                else if (lower == QStringLiteral("a")) inA = true;
                else if (lower == QStringLiteral("/code")) inCode = false;
                else if (lower == QStringLiteral("code")) inCode = true;
                out += html.mid(i, close - i + 1);
                i = close + 1;
            } else if (html.at(i) == QLatin1Char('&')) {
                flush();
                const int semi = html.indexOf(QLatin1Char(';'), i);
                if (semi < 0) {
                    text += html.mid(i);
                    break;
                }
                out += html.mid(i, semi - i + 1);
                i = semi + 1;
            } else {
                text += html.at(i);
                ++i;
            }
        }
        flush();
        return out;
    }

    QString A(const QColor& c, int alpha) const {
        return Rgba(c, alpha);
    }

    QString PanelCss() const {
        const Palette& p = m_pal;
        return QStringLiteral(
                   "QWidget#aiPanel{background:%1;border:0;}"
                   "QWidget#aiToolbar{background:%1;border:0;border-bottom:1px solid %2;}"
                   "QLabel#aiTitle{color:%3;background:transparent;}"
                   "QLabel#aiStatusText{color:%4;background:transparent;font-size:11px;}"
                   "QToolButton#aiToolBtn{background:%5;color:%4;border:1px solid %2;"
                   "border-radius:4px;padding:0 9px;font-size:12px;}"
                   "QToolButton#aiToolBtn:hover{background:%6;color:%3;border-color:%7;}"
                   "QToolButton#aiToolBtn:checked{background:%8;border-color:%9;color:%10;}"
                   "QToolButton#aiCloseBtn{background:transparent;color:%4;border:0;border-radius:4px;}"
                   "QToolButton#aiCloseBtn:hover{background:%6;color:%3;}"
                   "QToolButton#aiModelBtn{background:%5;color:%4;border:1px solid %2;"
                   "border-radius:4px;padding:0 9px;text-align:left;}"
                   "QToolButton#aiModelBtn:hover{background:%6;color:%3;border-color:%7;}"
                   "QScrollArea#aiThreadScroll{background:%1;border:0;}"
                   "QWidget#aiThread{background:%1;}"
                   "QFrame#aiComposerBox{background:%5;border:1px solid %2;border-radius:12px;}"
                   "QFrame#aiComposerBox[focused=\"true\"]{border-color:%25;}"
                   "QPlainTextEdit#aiInput{background:transparent;color:%3;border:0;padding:0;"
                   "font-size:12.5px;selection-background-color:%10;selection-color:#ffffff;}"
                   "QToolButton#aiSend{background:%10;color:#ffffff;border:0;border-radius:14px;"
                   "font-size:14px;}"
                   "QToolButton#aiSend:hover{background:%11;}"
                   "QToolButton#aiSend[streaming=\"true\"]{background:%12;}"
                   "QToolButton#aiSend:disabled{background:%6;color:%13;}"
                   "QToolButton#aiPolicyBtn{background:transparent;color:%4;border:1px solid %2;"
                   "border-radius:6px;padding:1px 7px;font-size:11px;}"
                   "QToolButton#aiPolicyBtn:hover{background:%6;color:%3;}"
                   "QToolButton#aiPolicyBtn[policy=\"allow\"]{border-color:%14;background:%15;color:%16;}"
                   "QToolButton#aiSyncBtn{background:transparent;color:%4;border:1px solid %2;"
                   "border-radius:6px;padding:1px 5px;}"
                   "QToolButton#aiSyncBtn:hover{background:%6;color:%3;}"
                   "QToolButton#aiSyncBtn:checked{background:%8;border-color:%9;color:%10;}"
                   "QToolButton#aiAttachBtn{background:transparent;color:%4;border:0;border-radius:5px;}"
                   "QToolButton#aiAttachBtn:hover{background:%6;color:%3;}"
                   "QFrame#aiHistorySidebar{background:%17;border-left:1px solid %2;}"
                   "QLabel#aiHistoryTitle{color:%4;background:transparent;font-size:12px;}"
                   "QToolButton#aiHistoryAct{background:transparent;color:%4;border:0;"
                   "border-radius:4px;}"
                   "QToolButton#aiHistoryAct:hover{background:%6;color:%3;}"
                   "QToolButton#aiHistoryAct[armed=\"true\"]{color:%12;background:%18;}"
                   "QScrollArea#aiHistoryScroll{background:transparent;border:0;}"
                   "QWidget#aiHistoryViewport{background:transparent;}"
                   "QWidget#aiHistoryHost{background:transparent;}"
                   "QFrame#aiHistItem{background:transparent;border:1px solid transparent;"
                   "border-radius:6px;}"
                   "QFrame#aiHistItem:hover{background:%8;}"
                   "QFrame#aiHistItem[current=\"true\"]{border-color:%9;background:%19;}"
                   "QLabel#aiHistTitle{color:%3;background:transparent;font-size:12px;}"
                   "QLabel#aiHistTime{color:%13;background:transparent;font-size:11px;}"
                   "QToolButton#aiHistDel{background:transparent;color:%13;border:0;border-radius:4px;}"
                   "QToolButton#aiHistDel:hover{background:%20;color:%12;}"
                   "QLabel#aiToast{background:%21;color:%3;border:1px solid %7;border-radius:8px;"
                   "padding:8px 14px;font-size:12px;}"
                   "QWidget#aiConfigPanel{background:%24;border:0;border-bottom:1px solid %2;}"
                   "QLabel#aiCfgLabel{color:%4;background:transparent;font-size:12px;}"
                   "QLineEdit#aiCfgInput,QComboBox#aiCfgInput,QPlainTextEdit#aiCfgArea{"
                   "background:%5;color:%3;border:1px solid %2;border-radius:4px;padding:0 8px;"
                   "font-size:12px;selection-background-color:%10;selection-color:#ffffff;}"
                   "QLineEdit#aiCfgInput:focus,QComboBox#aiCfgInput:focus,QPlainTextEdit#aiCfgArea:focus{"
                   "border-color:%9;}"
                   "QComboBox#aiCfgInput::drop-down{width:18px;border:0;background:transparent;}"
                   "QComboBox#aiCfgInput QAbstractItemView{background:%5;color:%3;border:1px solid %7;"
                   "selection-background-color:%8;selection-color:%3;}"
                   "QPushButton#aiCfgBtn{background:%5;color:%4;border:1px solid %2;border-radius:4px;"
                   "padding:0 6px;font-size:12px;}"
                   "QPushButton#aiCfgBtn:hover{background:%6;color:%3;border-color:%7;}"
                   "QPushButton#aiCfgBtn[primary=\"true\"]{background:%10;color:#ffffff;border-color:%10;}"
                   "QPushButton#aiCfgBtn[primary=\"true\"]:hover{background:%11;color:#ffffff;}"
                   "QPushButton#aiCfgBtn[armed=\"true\"]{color:%12;border-color:%12;}"
                   "QToolButton#aiCfgTab{background:transparent;color:%13;border:0;border-bottom:2px solid transparent;"
                   "padding:5px 12px 7px;font-size:12px;}"
                   "QToolButton#aiCfgTab:hover{color:%4;}"
                   "QToolButton#aiCfgTab[selected=\"true\"]{color:%10;border-bottom-color:%10;}"
                   "QScrollBar:vertical{background:transparent;width:12px;margin:0;}"
                   "QScrollBar::handle:vertical{background:%22;min-height:24px;border-radius:5px;"
                   "margin:3px;}"
                   "QScrollBar::handle:vertical:hover{background:%23;}"
                   "QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical{height:0;}"
                   "QScrollBar::add-page:vertical,QScrollBar::sub-page:vertical{background:transparent;}"
                   "QMenu{background:%5;color:%3;border:1px solid %7;border-radius:7px;padding:4px;}"
                   "QMenu::item{padding:5px 12px;border-radius:4px;}"
                   "QMenu::item:selected{background:%8;color:%3;}"
                   "QMenu::separator{height:1px;background:%2;margin:4px 6px;}")
            .arg(Hex(p.bg), Hex(p.border), Hex(p.text), Hex(p.secondary), Hex(p.raised),
                 Rgba(p.text, 31), Hex(p.overlay), Rgba(p.accent, 36), Rgba(p.accent, 120),
                 Hex(p.accent), Hex(Mix(p.accent, QColor(255, 255, 255), 0.84)), Hex(p.pink),
                 Hex(p.tertiary), Rgba(p.amber, 115), Rgba(p.amber, 41), Hex(Mix(p.amber, p.text, 0.82)),
                 Hex(p.sideBg), Rgba(p.pink, 36), Rgba(p.accent, 18),
                 Rgba(p.pink, 36), Rgba(p.raised, 242), Rgba(p.secondary, 100),
                 Rgba(p.secondary, 150), Hex(Mix(p.raised, p.bg, 0.70)),
                 Hex(Mix(p.accent, p.border, 0.55)));    }

    QToolButton* MakeToolButton(const QString& glyph, const QString& label,
                                const QString& tip, bool checkable = false, int pixel = 13) {
        auto* b = new QToolButton(this);
        b->setObjectName(QStringLiteral("aiToolBtn"));
        b->setIcon(GlyphIcon(glyph, pixel, m_pal.secondary));
        b->setIconSize(QSize(pixel, pixel));
        b->setText(label);
        b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        b->setToolTip(tip);
        b->setCheckable(checkable);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(30);
        b->setMinimumWidth(30);
        b->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        b->setAutoRaise(false);
        return b;
    }

    QLineEdit* MakeCfgInput(const QString& placeholder, QWidget* parent) {
        auto* e = new QLineEdit(parent);
        e->setObjectName(QStringLiteral("aiCfgInput"));
        e->setPlaceholderText(placeholder);
        e->setFixedHeight(28);
        e->setFrame(false);
        return e;
    }

    QPushButton* MakeCfgButton(const QString& text, bool primary, QWidget* parent) {
        auto* b = new QPushButton(text, parent);
        b->setObjectName(QStringLiteral("aiCfgBtn"));
        b->setProperty("primary", primary);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(28);
        return b;
    }

    ReasonToggle* MakeReasonToggle(const QString& text, QWidget* parent) {
        auto* t = new ReasonToggle(parent);
        t->setText(text);
        t->SetPalette(m_pal.secondary, m_pal.accent, m_pal.tertiary, m_pal.bg);
        return t;
    }

    void AddCfgRow(QVBoxLayout* lay, const QString& labelText, QWidget* field, QWidget* parent) {
        auto* row = new QWidget(parent);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(12);
        auto* label = new QLabel(labelText, row);
        label->setObjectName(QStringLiteral("aiCfgLabel"));
        label->setFixedWidth(72);
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        h->addWidget(label, 0, Qt::AlignVCenter);
        h->addWidget(field, 1);
        lay->addWidget(row);
    }

    QWidget* BuildConfigPanel() {
        auto* panel = new QWidget(this);
        panel->setObjectName(QStringLiteral("aiConfigPanel"));
        panel->setAttribute(Qt::WA_StyledBackground, true);
        panel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
        auto* outer = new QVBoxLayout(panel);
        outer->setContentsMargins(20, 14, 20, 16);
        outer->setSpacing(10);

        auto* tabs = new QWidget(panel);
        tabs->setObjectName(QStringLiteral("aiCfgTabs"));
        tabs->setStyleSheet(QStringLiteral("QWidget#aiCfgTabs{background:transparent;border-bottom:1px solid %1;}")
                                .arg(Rgba(m_pal.text, 30)));
        auto* tabLay = new QHBoxLayout(tabs);
        tabLay->setContentsMargins(0, 0, 0, 0);
        tabLay->setSpacing(2);
        m_cfgTabApi = new QToolButton(tabs);
        m_cfgTabApi->setObjectName(QStringLiteral("aiCfgTab"));
        m_cfgTabApi->setText(QStringLiteral("接口"));
        m_cfgTabApi->setCheckable(true);
        m_cfgTabApi->setChecked(true);
        m_cfgTabApi->setCursor(Qt::PointingHandCursor);
        m_cfgTabAgent = new QToolButton(tabs);
        m_cfgTabAgent->setObjectName(QStringLiteral("aiCfgTab"));
        m_cfgTabAgent->setText(QStringLiteral("Agent"));
        m_cfgTabAgent->setCheckable(true);
        m_cfgTabAgent->setCursor(Qt::PointingHandCursor);
        tabLay->addWidget(m_cfgTabApi);
        tabLay->addWidget(m_cfgTabAgent);
        tabLay->addStretch(1);
        outer->addWidget(tabs);
        m_cfgStack = new QStackedWidget(panel);
        m_cfgStack->setObjectName(QStringLiteral("aiCfgStack"));
        outer->addWidget(m_cfgStack);

        /* ---------------- 接口页 ---------------- */
        auto* api = new QWidget(m_cfgStack);
        auto* apiLay = new QVBoxLayout(api);
        apiLay->setContentsMargins(0, 4, 0, 0);
        apiLay->setSpacing(10);

        auto* profRow = new QWidget(api);
        auto* profLay = new QHBoxLayout(profRow);
        profLay->setContentsMargins(0, 0, 0, 0);
        profLay->setSpacing(8);
        m_profCombo = new QComboBox(profRow);
        m_profCombo->setObjectName(QStringLiteral("aiCfgInput"));
        m_profCombo->setFixedHeight(28);
        m_profCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_profNewBtn = MakeCfgButton(QStringLiteral("新建"), false, profRow);
        m_profDupBtn = MakeCfgButton(QStringLiteral("复制"), false, profRow);
        m_profDelBtn = MakeCfgButton(QStringLiteral("删除"), false, profRow);
        profLay->addWidget(m_profCombo, 1);
        profLay->addWidget(m_profNewBtn);
        profLay->addWidget(m_profDupBtn);
        profLay->addWidget(m_profDelBtn);
        AddCfgRow(apiLay, QStringLiteral("模型"), profRow, api);
        /* 旧 CSS 的 label 是「模型」；档案名另起一行 */
        m_profName = MakeCfgInput(QStringLiteral("例如：DeepSeek 官方"), api);
        AddCfgRow(apiLay, QStringLiteral("名称"), m_profName, api);
        m_profUrl = MakeCfgInput(QStringLiteral("https://api.deepseek.com"), api);
        m_profUrl->setToolTip(QStringLiteral("接口需兼容 OpenAI Responses 协议（/responses）"));
        AddCfgRow(apiLay, QStringLiteral("接口地址"), m_profUrl, api);
        m_profKey = MakeCfgInput(QStringLiteral("sk-...（留空保存 = 保留已存密钥）"), api);
        m_profKey->setEchoMode(QLineEdit::Password);
        m_profKey->setToolTip(QStringLiteral("密钥以本机 GUID 加密后只存在本机配置文件里"));
        AddCfgRow(apiLay, QStringLiteral("API 密钥"), m_profKey, api);
        m_profModel = MakeCfgInput(QStringLiteral("deepseek-flash"), api);
        AddCfgRow(apiLay, QStringLiteral("模型"), m_profModel, api);

        auto* caps = new QWidget(api);
        auto* capsLay = new QGridLayout(caps);
        capsLay->setContentsMargins(0, 0, 0, 0);
        capsLay->setHorizontalSpacing(16);
        capsLay->setVerticalSpacing(5);
        m_profImg = MakeReasonToggle(QStringLiteral("图片 (可粘贴/附带)"), caps);
        m_profVideo = MakeReasonToggle(QStringLiteral("视频"), caps);
        m_profAudio = MakeReasonToggle(QStringLiteral("音频"), caps);
        capsLay->addWidget(m_profImg, 0, 0, 1, 2);
        capsLay->addWidget(m_profVideo, 1, 0);
        capsLay->addWidget(m_profAudio, 1, 1);
        capsLay->setColumnStretch(0, 1);
        capsLay->setColumnStretch(1, 1);
        AddCfgRow(apiLay, QStringLiteral("多模态"), caps, api);
        m_profCtx = MakeCfgInput(QStringLiteral("留空则按模型名自动推断"), api);
        m_profCtx->setToolTip(QStringLiteral("只影响用量里的“剩余”显示；支持 128K、1M 这类写法"));
        AddCfgRow(apiLay, QStringLiteral("上下文长度"), m_profCtx, api);
        m_profMax = MakeCfgInput(QStringLiteral("留空则用服务端默认（不发送该参数）"), api);
        AddCfgRow(apiLay, QStringLiteral("最大输出"), m_profMax, api);

        m_profReason = MakeReasonToggle(QStringLiteral("深度思考 (reasoning.effort=high)"), api);
        AddCfgRow(apiLay, QString(), m_profReason, api);

        auto* acts = new QWidget(api);
        auto* actLay = new QHBoxLayout(acts);
        actLay->setContentsMargins(0, 0, 0, 0);
        actLay->setSpacing(8);
        m_testBtn = MakeCfgButton(QStringLiteral("测试"), false, acts);
        auto* cancel = MakeCfgButton(QStringLiteral("取消"), false, acts);
        auto* save = MakeCfgButton(QStringLiteral("保存"), true, acts);
        actLay->addStretch(1);
        actLay->addWidget(m_testBtn);
        actLay->addWidget(cancel);
        actLay->addWidget(save);
        apiLay->addWidget(acts);
        apiLay->addStretch(1);
        m_cfgStack->addWidget(api);

        /* ---------------- Agent 页 ---------------- */
        auto* agent = new QWidget(m_cfgStack);
        auto* agentLay = new QVBoxLayout(agent);
        agentLay->setContentsMargins(0, 4, 0, 0);
        agentLay->setSpacing(10);
        m_agentTurns = MakeCfgInput(QStringLiteral("1-100（默认 30）"), agent);
        AddCfgRow(agentLay, QStringLiteral("工具调用上限"), m_agentTurns, agent);
        m_agentCtx = MakeCfgInput(QStringLiteral("4-200（默认 30）"), agent);
        AddCfgRow(agentLay, QStringLiteral("历史消息上限"), m_agentCtx, agent);
        m_agentSample = MakeCfgInput(QStringLiteral("3-50（默认 20）"), agent);
        AddCfgRow(agentLay, QStringLiteral("搜索样本条数"), m_agentSample, agent);
        m_agentReadCap = MakeCfgInput(QStringLiteral("4-512 KB（默认 30）"), agent);
        AddCfgRow(agentLay, QStringLiteral("读取内容上限"), m_agentReadCap, agent);
        m_agentCmdTo = MakeCfgInput(QStringLiteral("3-600 秒（默认 120）"), agent);
        AddCfgRow(agentLay, QStringLiteral("命令默认超时"), m_agentCmdTo, agent);
        m_agentHttpTo = MakeCfgInput(QStringLiteral("30-600 秒（默认 120）"), agent);
        AddCfgRow(agentLay, QStringLiteral("请求超时"), m_agentHttpTo, agent);

        m_agentInstr = new QPlainTextEdit(agent);
        m_agentInstr->setObjectName(QStringLiteral("aiCfgArea"));
        m_agentInstr->setPlaceholderText(
            QStringLiteral("例如：回答尽量简洁；找文件时优先按修改时间排序…（留空 = 不追加）"));
        m_agentInstr->setFixedHeight(64);
        m_agentInstr->setFrameShape(QFrame::NoFrame);
        m_agentInstr->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        m_agentInstr->setTabChangesFocus(true);
        AddCfgRow(agentLay, QStringLiteral("自定义指令"), m_agentInstr, agent);

        auto* agentCaps = new QWidget(agent);
        auto* agentCapsLay = new QGridLayout(agentCaps);
        agentCapsLay->setContentsMargins(0, 0, 0, 0);
        agentCapsLay->setHorizontalSpacing(16);
        agentCapsLay->setVerticalSpacing(6);
        m_agentNotify = MakeReasonToggle(QStringLiteral("后台完成时系统通知"), agentCaps);
        m_agentCards = MakeReasonToggle(QStringLiteral("工具卡片默认展开"), agentCaps);
        m_agentWeb = MakeReasonToggle(QStringLiteral("联网搜索"), agentCaps);
        m_agentCompact = MakeReasonToggle(QStringLiteral("自动压缩历史"), agentCaps);
        agentCapsLay->addWidget(m_agentNotify, 0, 0);
        agentCapsLay->addWidget(m_agentCards, 0, 1);
        agentCapsLay->addWidget(m_agentWeb, 1, 0);
        agentCapsLay->addWidget(m_agentCompact, 1, 1);
        agentCapsLay->setColumnStretch(0, 1);
        agentCapsLay->setColumnStretch(1, 1);
        AddCfgRow(agentLay, QString(), agentCaps, agent);

        auto* agentActs = new QWidget(agent);
        auto* agentActLay = new QHBoxLayout(agentActs);
        agentActLay->setContentsMargins(0, 0, 0, 0);
        agentActLay->setSpacing(8);
        auto* agentCancel = MakeCfgButton(QStringLiteral("取消"), false, agentActs);
        auto* agentSave = MakeCfgButton(QStringLiteral("保存"), true, agentActs);
        agentActLay->addStretch(1);
        agentActLay->addWidget(agentCancel);
        agentActLay->addWidget(agentSave);
        agentLay->addWidget(agentActs);
        agentLay->addStretch(1);
        m_cfgStack->addWidget(agent);

        m_cfgDelTimer.setSingleShot(true);
        connect(&m_cfgDelTimer, &QTimer::timeout, this, [this] { ResetDeleteArm(); });

        connect(m_cfgTabApi, &QToolButton::pressed, this, [this] { SetCfgTab(0); });
        connect(m_cfgTabAgent, &QToolButton::pressed, this, [this] { SetCfgTab(1); });
        connect(m_profCombo, &QComboBox::activated, this, [this](int) { OnProfileSelected(); });
        connect(m_profNewBtn, &QPushButton::clicked, this, [this] { OnProfileNew(false); });
        connect(m_profDupBtn, &QPushButton::clicked, this, [this] { OnProfileNew(true); });
        connect(m_profDelBtn, &QPushButton::clicked, this, [this] { OnProfileDelete(); });
        connect(cancel, &QPushButton::clicked, this, [this] { CloseSettings(); });
        connect(save, &QPushButton::clicked, this, [this] { SaveProfile(); });
        connect(m_testBtn, &QPushButton::clicked, this, [this] { TestProfile(); });
        connect(agentCancel, &QPushButton::clicked, this, [this] { CloseSettings(); });
        connect(agentSave, &QPushButton::clicked, this, [this] { SaveAgent(); });

        m_cfgStack->setCurrentIndex(0);
        SetCfgTab(0);
        panel->hide();
        return panel;
    }

    void BuildUi() {
        auto* root = new QVBoxLayout(this);
        m_rootLayout = root;
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(0);

        auto* toolbar = new QWidget(this);
        m_toolbar = toolbar;
        toolbar->setObjectName(QStringLiteral("aiToolbar"));
        toolbar->setFixedHeight(54);
        auto* top = new QHBoxLayout(toolbar);
        top->setContentsMargins(12, 12, 12, 12);
        top->setSpacing(8);

        auto* title = new QLabel(QStringLiteral("AI 助手"), toolbar);
        title->setObjectName(QStringLiteral("aiTitle"));
        QFont tf = title->font();
        tf.setPixelSize(20);
        tf.setWeight(QFont::DemiBold);
        title->setFont(tf);
        title->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);

        m_statusDot = new StatusDot(toolbar);
        m_statusText = new QLabel(toolbar);
        m_statusText->setObjectName(QStringLiteral("aiStatusText"));

        m_modelBtn = new QToolButton(toolbar);
        m_modelBtn->setObjectName(QStringLiteral("aiModelBtn"));
        m_modelBtn->setFont(QApplication::font());
        m_modelBtn->setFixedHeight(30);
        m_modelBtn->setMinimumWidth(70);
        m_modelBtn->setMaximumWidth(190);
        m_modelBtn->setCursor(Qt::PointingHandCursor);
        m_modelBtn->setIcon(GlyphIcon(kGlyphModel, 12, m_pal.secondary));
        m_modelBtn->setIconSize(QSize(12, 12));
        m_modelBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        connect(m_modelBtn, &QToolButton::clicked, this, [this] { OpenModelMenu(); });

        m_settingsBtn = MakeToolButton(kGlyphSettings, QStringLiteral("设置"),
                                       QStringLiteral("设置"), true);
        connect(m_settingsBtn, &QToolButton::clicked, this, [this] { OpenSettings(); });
        m_histBtn = MakeToolButton(kGlyphHistory, QStringLiteral("历史对话"),
                                   QStringLiteral("历史对话"), true);
        connect(m_histBtn, &QToolButton::clicked, this, [this] { ToggleHistory(); });
        m_newBtn = MakeToolButton(kGlyphAdd, QStringLiteral("新对话"),
                                  QStringLiteral("新对话"));
        connect(m_newBtn, &QToolButton::clicked, this, [this] { NewChat(); });
        m_closeBtn = MakeToolButton(kGlyphClose, QString(), QStringLiteral("关闭 AI 面板"));
        m_closeBtn->setObjectName(QStringLiteral("aiCloseBtn"));
        m_closeBtn->setFixedWidth(30);
        connect(m_closeBtn, &QToolButton::clicked, this, [this] {
            /* 宿主 PanelClose 会同步派发 CLOSE，QtPanelDestroy 可能在本信号里 delete 本控件；
               排到下一拍再关，避免在信号栈上自删。 */
            QTimer::singleShot(0, this, [this] {
                if (g_host && g_host->PanelClose && m_sess) g_host->PanelClose(g_ctx, m_sess->tok);
            });
        });

        top->addWidget(title);
        top->addWidget(m_statusDot);
        top->addWidget(m_statusText);
        top->addStretch(1);
        top->addWidget(m_modelBtn);
        top->addWidget(m_settingsBtn);
        top->addWidget(m_histBtn);
        top->addWidget(m_newBtn);
        top->addWidget(m_closeBtn);
        root->addWidget(toolbar, 0, Qt::AlignTop);

        m_cfgPanel = BuildConfigPanel();
        root->addWidget(m_cfgPanel);

        m_scroll = new QScrollArea(this);
        m_scroll->setObjectName(QStringLiteral("aiThreadScroll"));
        m_scroll->setFrameShape(QFrame::NoFrame);
        m_scroll->setWidgetResizable(true);
        m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        m_scroll->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

        m_thread = new QWidget(m_scroll);
        m_thread->setObjectName(QStringLiteral("aiThread"));
        m_threadLayout = new QVBoxLayout(m_thread);
        m_threadLayout->setContentsMargins(6, 10, 12, 8);
        m_threadLayout->setSpacing(12);
        m_scroll->setWidget(m_thread);
        root->addWidget(m_scroll, 1);

        /* 旧 .ai-pendbar：输入框上方的挂起确认常驻条，只认 kind 11/13 的 state==4。 */
        m_pendWrap = new QWidget(this);
        auto* pendWrapLay = new QVBoxLayout(m_pendWrap);
        pendWrapLay->setContentsMargins(10, 0, 10, 6);
        pendWrapLay->setSpacing(0);
        m_pendBar = new QFrame(m_pendWrap);
        m_pendBar->setObjectName(QStringLiteral("aiPendBar"));
        m_pendBar->setAttribute(Qt::WA_StyledBackground, true);
        m_pendBar->setStyleSheet(QStringLiteral(
            "QFrame#aiPendBar{background:%1;border:1px solid %2;border-radius:9px;}"
            "QLabel{background:transparent;}"
            "QPushButton#aiPendAllow{background:%3;border:1px solid transparent;border-radius:7px;"
            "color:#ffffff;font-size:11px;padding:4px 13px;}"
            "QPushButton#aiPendDeny{background:transparent;border:1px solid %4;border-radius:7px;"
            "color:%5;font-size:11px;padding:4px 13px;}")
                                  .arg(Rgba(m_pal.accent, 33), Rgba(m_pal.accent, 140),
                                       Hex(m_pal.accent), Rgba(m_pal.text, 70),
                                       Hex(m_pal.secondary)));
        auto* pendLay = new QVBoxLayout(m_pendBar);
        pendLay->setContentsMargins(10, 7, 10, 7);
        pendLay->setSpacing(6);
        auto* pendRow = new QWidget(m_pendBar);
        auto* pendRowLay = new QHBoxLayout(pendRow);
        pendRowLay->setContentsMargins(0, 0, 0, 0);
        pendRowLay->setSpacing(8);
        m_pendTitle = new QLabel(pendRow);
        m_pendTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        m_pendTitle->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                       .arg(Hex(m_pal.text)));
        m_pendAllow = new QPushButton(QStringLiteral("允许一次"), pendRow);
        m_pendAllow->setObjectName(QStringLiteral("aiPendAllow"));
        m_pendAllow->setFixedHeight(26);
        m_pendAllow->setCursor(Qt::PointingHandCursor);
        connect(m_pendAllow, &QPushButton::clicked, this, [this] { SendPanelCmd(L"eallow"); });
        m_pendDeny = new QPushButton(QStringLiteral("拒绝"), pendRow);
        m_pendDeny->setObjectName(QStringLiteral("aiPendDeny"));
        m_pendDeny->setFixedHeight(26);
        m_pendDeny->setCursor(Qt::PointingHandCursor);
        connect(m_pendDeny, &QPushButton::clicked, this, [this] { SendPanelCmd(L"edeny"); });
        pendRowLay->addWidget(m_pendTitle, 1);
        pendRowLay->addWidget(m_pendAllow);
        pendRowLay->addWidget(m_pendDeny);
        m_pendDetail = new QLabel(m_pendBar);
        m_pendDetail->setWordWrap(true);
        m_pendDetail->setMaximumHeight(118);
        m_pendDetail->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_pendDetail->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;"
                                                   "line-height:1.6;")
                                        .arg(Hex(m_pal.secondary)));
        m_pendDetail->hide();
        pendLay->addWidget(pendRow);
        pendLay->addWidget(m_pendDetail);
        pendWrapLay->addWidget(m_pendBar);
        m_pendWrap->hide();
        root->addWidget(m_pendWrap);

        auto* composerWrap = new QWidget(this);
        m_composerWrap = composerWrap;
        auto* wrapLay = new QVBoxLayout(composerWrap);
        wrapLay->setContentsMargins(16, 8, 16, 10);
        wrapLay->setSpacing(0);
        m_composerBox = new QFrame(composerWrap);
        m_composerBox->setObjectName(QStringLiteral("aiComposerBox"));
        m_composerBox->setAttribute(Qt::WA_StyledBackground, true);
        auto* boxLay = new QVBoxLayout(m_composerBox);
        boxLay->setContentsMargins(12, 9, 9, 7);
        boxLay->setSpacing(6);

        m_attRow = new QWidget(m_composerBox);
        m_attRow->setObjectName(QStringLiteral("aiAttRow"));
        auto* attLay = new QVBoxLayout(m_attRow);
        attLay->setContentsMargins(0, 0, 0, 0);
        attLay->setSpacing(4);
        m_attRow->hide();
        boxLay->addWidget(m_attRow);

        m_input = new AiInputEdit(m_composerBox);
        m_input->setObjectName(QStringLiteral("aiInput"));
        m_input->setPlaceholderText(QStringLiteral("描述你的目标，例如：找出一周内修改过的文档"));
        UpdateInputPalette();
        m_input->setFrameShape(QFrame::NoFrame);
        m_input->setFixedHeight(22);
        m_input->setTabChangesFocus(false);
        m_input->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        m_input->document()->setDocumentMargin(0);
        m_input->onSend = [this] { OnSend(); };
        m_input->onFocusChange = [this](bool on) {
            if (!m_composerBox) return;
            m_composerBox->setProperty("focused", on);
            m_composerBox->style()->unpolish(m_composerBox);
            m_composerBox->style()->polish(m_composerBox);
        };
        connect(m_input, &QPlainTextEdit::textChanged, this, [this] {
            AdjustInputHeight();
            RefreshChrome();
        });
        boxLay->addWidget(m_input);

        auto* bar = new QHBoxLayout();
        bar->setContentsMargins(0, 0, 0, 0);
        bar->setSpacing(6);
        m_attachBtn = new QToolButton(m_composerBox);
        m_attachBtn->setObjectName(QStringLiteral("aiAttachBtn"));
        m_attachBtn->setText(kGlyphAttach);
        m_attachBtn->setFont(IconFont(13));
        m_attachBtn->setToolTip(QStringLiteral("添加附件"));
        m_attachBtn->setFixedSize(24, 24);
        m_attachBtn->hide();
        connect(m_attachBtn, &QToolButton::clicked, this, [this] { PickAttachments(); });

        m_filePolicy = new QToolButton(m_composerBox);
        m_filePolicy->setObjectName(QStringLiteral("aiPolicyBtn"));
        m_filePolicy->setFont(QApplication::font());
        m_filePolicy->setCursor(Qt::PointingHandCursor);
        m_filePolicy->setFixedHeight(22);
        m_filePolicy->setIcon(GlyphIcon(kGlyphFile, 12, m_pal.secondary));
        m_filePolicy->setIconSize(QSize(12, 12));
        m_filePolicy->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        connect(m_filePolicy, &QToolButton::clicked, this, [this] { OpenPolicyMenu(true); });
        m_execPolicy = new QToolButton(m_composerBox);
        m_execPolicy->setObjectName(QStringLiteral("aiPolicyBtn"));
        m_execPolicy->setFont(QApplication::font());
        m_execPolicy->setCursor(Qt::PointingHandCursor);
        m_execPolicy->setFixedHeight(22);
        m_execPolicy->setIcon(GlyphIcon(kGlyphCommand, 12, m_pal.secondary));
        m_execPolicy->setIconSize(QSize(12, 12));
        m_execPolicy->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        connect(m_execPolicy, &QToolButton::clicked, this, [this] { OpenPolicyMenu(false); });

        m_syncBtn = new QToolButton(m_composerBox);
        m_syncBtn->setObjectName(QStringLiteral("aiSyncBtn"));
        m_syncBtn->setCheckable(true);
        m_syncBtn->setIcon(GlyphIcon(kGlyphCheck, 11, m_pal.secondary));
        m_syncBtn->setIconSize(QSize(11, 11));
        m_syncBtn->setText(QStringLiteral("结果同步"));
        m_syncBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        QFont syncFont = m_syncBtn->font();
        syncFont.setPixelSize(11);
        m_syncBtn->setFont(syncFont);
        m_syncBtn->setToolTip(QStringLiteral("结果同步：AI 工具搜索的结果同步到左侧列表"));
        m_syncBtn->setFixedHeight(22);
        m_syncBtn->setMinimumWidth(24);
        m_syncBtn->setCursor(Qt::PointingHandCursor);
        connect(m_syncBtn, &QToolButton::clicked, this, [this] {
            g_cfg.syncResults = m_syncBtn->isChecked();
            CfgSave();
            RefreshChrome();
            ShowToast(g_cfg.syncResults ? QStringLiteral("结果同步已开启")
                                        : QStringLiteral("结果同步已关闭"), false);
        });

        m_usageBox = new QFrame(m_composerBox);
        m_usageBox->setObjectName(QStringLiteral("aiUsageBox"));
        m_usageBox->setAttribute(Qt::WA_StyledBackground, true);
        m_usageBox->setStyleSheet(QStringLiteral(
            "QFrame#aiUsageBox{background:transparent;border:1px solid transparent;"
            "border-radius:5px;}"
            "QFrame#aiUsageBox:hover{background:%1;border-color:%2;}")
                                      .arg(Rgba(m_pal.text, 31), Rgba(m_pal.text, 46)));
        m_usageBox->setFixedHeight(22);
        auto* usageLay = new QHBoxLayout(m_usageBox);
        usageLay->setContentsMargins(6, 0, 6, 0);
        usageLay->setSpacing(7);
        m_usageBar = new UsageBar(m_usageBox);
        m_usageLabel = new QLabel(m_usageBox);
        m_usageLabel->setMinimumWidth(78);
        m_usageLabel->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                        .arg(Hex(m_pal.secondary)));
        auto* usageCaret = new QLabel(QStringLiteral("▾"), m_usageBox);
        usageCaret->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:8px;")
                                      .arg(Hex(m_pal.tertiary)));
        usageLay->addWidget(m_usageBar);
        usageLay->addWidget(m_usageLabel);
        usageLay->addWidget(usageCaret);
        m_usageBox->setCursor(Qt::PointingHandCursor);
        m_usageBox->installEventFilter(this);

        m_send = new QToolButton(m_composerBox);
        m_send->setObjectName(QStringLiteral("aiSend"));
        m_send->setText(kGlyphSend);
        m_send->setFont(IconFont(13));
        m_send->setFixedSize(28, 28);
        m_send->setCursor(Qt::PointingHandCursor);
        m_send->setToolTip(QStringLiteral("发送 · Enter 发送，Shift+Enter 换行"));
        connect(m_send, &QToolButton::clicked, this, [this] {
            if (m_sess && m_sess->sending)
                OnStop();
            else
                OnSend();
        });

        bar->addWidget(m_attachBtn);
        bar->addWidget(m_filePolicy);
        bar->addWidget(m_execPolicy);
        bar->addWidget(m_syncBtn);
        bar->addStretch(1);
        bar->addWidget(m_usageBox);
        bar->addWidget(m_send);
        boxLay->addLayout(bar);
        wrapLay->addWidget(m_composerBox);
        root->addWidget(composerWrap);

        /* 右侧历史栏：窄面板按旧 UI 的 <=760px 规则悬浮在整页之上。 */
        m_historySidebar = new QFrame(this);
        m_historySidebar->setObjectName(QStringLiteral("aiHistorySidebar"));
        m_historySidebar->setAttribute(Qt::WA_StyledBackground, true);
        m_historySidebar->setAutoFillBackground(true);
        QPalette sidePal = m_historySidebar->palette();
        sidePal.setColor(QPalette::Window, m_pal.sideBg);
        m_historySidebar->setPalette(sidePal);
        m_historySidebar->setStyleSheet(
            QStringLiteral("QFrame#aiHistorySidebar{background:%1;border:0;border-left:1px solid %2;}")
                .arg(Hex(m_pal.sideBg), Rgba(m_pal.text, 30)));
        {
            auto* shadow = new QGraphicsDropShadowEffect(m_historySidebar);
            shadow->setBlurRadius(28);
            shadow->setOffset(0, 8);
            shadow->setColor(QColor(0, 0, 0, 72));
            m_historySidebar->setGraphicsEffect(shadow);
        }
        m_historySidebar->hide();

        /* 侧栏下方保留打开前一帧（旧版是半透明覆盖、底层内容可见）：Windows 滚动区
           是原生子窗，无法被普通同级控件盖住，用快照既避免穿透又保住左侧内容。 */
        m_historySnapshot = new QLabel(this);
        m_historySnapshot->setObjectName(QStringLiteral("aiHistorySnapshot"));
        m_historySnapshot->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_historySnapshot->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        m_historySnapshot->hide();

        auto* sideLay = new QVBoxLayout(m_historySidebar);
        sideLay->setContentsMargins(12, 14, 16, 14);
        sideLay->setSpacing(8);

        auto* sideHead = new QHBoxLayout();
        sideHead->setContentsMargins(0, 0, 0, 0);
        sideHead->setSpacing(6);
        auto* histTitle = new QLabel(QStringLiteral("历史对话"), m_historySidebar);
        histTitle->setObjectName(QStringLiteral("aiHistoryTitle"));
        m_histClear = new QToolButton(m_historySidebar);
        m_histClear->setObjectName(QStringLiteral("aiHistoryAct"));
        m_histClear->setText(QStringLiteral("清空记录"));
        m_histClear->setFont(QApplication::font());
        m_histClear->setFixedHeight(24);
        m_histClear->setCursor(Qt::PointingHandCursor);
        m_histClear->setToolTip(QStringLiteral("清空全部历史记录"));
        connect(m_histClear, &QToolButton::clicked, this, [this] {
            if (!m_histClearArmed) {
                m_histClearArmed = true;
                m_histClear->setProperty("armed", true);
                m_histClear->setText(QStringLiteral("确认清空"));
                m_histClear->style()->unpolish(m_histClear);
                m_histClear->style()->polish(m_histClear);
                QTimer::singleShot(4000, this, [this] {
                    if (!m_histClearArmed) return;
                    m_histClearArmed = false;
                    if (!m_histClear) return;
                    m_histClear->setProperty("armed", false);
                    m_histClear->setText(QStringLiteral("清空记录"));
                    m_histClear->style()->unpolish(m_histClear);
                    m_histClear->style()->polish(m_histClear);
                });
                return;
            }
            m_histClearArmed = false;
            HistClearAll();
            if (m_sess) {
                m_sess->msgs.clear();
                m_sess->curId = 0;
                m_sess->ckpt.clear();
                m_sess->ckptCovered = 0;
                m_sess->sampleSeen.clear();
            }
            RefreshHistory();
            m_forceBuild = true;
            Sync();
            ShowToast(QStringLiteral("历史记录已清空"), false);
        });
        auto* sideClose = new QToolButton(m_historySidebar);
        sideClose->setObjectName(QStringLiteral("aiHistoryAct"));
        sideClose->setText(kGlyphClose);
        sideClose->setFont(IconFont(11));
        sideClose->setFixedSize(22, 22);
        sideClose->setCursor(Qt::PointingHandCursor);
        sideClose->setToolTip(QStringLiteral("收起历史栏"));
        connect(sideClose, &QToolButton::clicked, this, [this] { ToggleHistory(); });
        sideHead->addWidget(histTitle);
        sideHead->addStretch(1);
        sideHead->addWidget(m_histClear);
        sideHead->addWidget(sideClose);
        sideLay->addLayout(sideHead);

        auto* histBody = new QHBoxLayout();
        histBody->setContentsMargins(0, 0, 0, 0);
        histBody->setSpacing(0);
        m_histViewport = new HistoryViewport(m_historySidebar);
        m_histViewport->setObjectName(QStringLiteral("aiHistoryViewport"));
        m_histViewport->setAttribute(Qt::WA_StyledBackground, true);
        m_histHost = new QWidget(m_histViewport);
        m_histHost->setObjectName(QStringLiteral("aiHistoryHost"));
        m_histHost->installEventFilter(this);
        m_histLayout = new QVBoxLayout(m_histHost);
        m_histLayout->setContentsMargins(0, 0, 0, 0);
        m_histLayout->setSpacing(4);
        m_histBar = new QScrollBar(Qt::Vertical, m_historySidebar);
        m_histBar->setObjectName(QStringLiteral("aiHistoryBar"));
        m_histBar->setFixedWidth(10);
        m_histBar->setSingleStep(34);
        m_histBar->hide();
        connect(m_histBar, &QScrollBar::valueChanged, this, [this](int v) {
            if (m_histHost) m_histHost->move(0, -v);
        });
        m_histViewport->onWheel = [this](int dy) {
            if (!m_histBar || !m_histBar->isVisible()) return;
            const int step = (std::max)(1, std::abs(dy) / 120) * 34;
            m_histBar->setValue(m_histBar->value() + (dy > 0 ? -step : step));
        };
        m_histViewport->onResize = [this] { LayoutHistoryHost(); };
        histBody->addWidget(m_histViewport, 1);
        histBody->addWidget(m_histBar);
        sideLay->addLayout(histBody, 1);

        m_toast = new QLabel(this);
        m_toast->setObjectName(QStringLiteral("aiToast"));
        m_toast->setTextFormat(Qt::RichText);
        m_toast->setWordWrap(true);
        m_toast->setMaximumWidth(420);
        m_toast->hide();

        /* 旧版 .ai-lightbox：整面板近黑遮罩 + contain 大图 + 右上关闭。 */
        m_lightbox = new QWidget(this);
        m_lightbox->setObjectName(QStringLiteral("aiLightbox"));
        m_lightbox->setAttribute(Qt::WA_StyledBackground, true);
        m_lightbox->setStyleSheet(QStringLiteral(
            "QWidget#aiLightbox{background:rgba(8,10,16,225);}"
            "QToolButton#aiLightboxClose{background:%1;border:1px solid %2;border-radius:6px;color:%3;}"
            "QToolButton#aiLightboxClose:hover{background:%4;color:%5;}")
                                      .arg(Rgba(m_pal.text, 18), Rgba(m_pal.text, 40),
                                           Hex(m_pal.secondary), Rgba(m_pal.pink, 36),
                                           Hex(m_pal.pink)));
        m_lightbox->hide();
        m_lightbox->installEventFilter(this);
        m_lightboxImg = new QLabel(m_lightbox);
        m_lightboxImg->setAlignment(Qt::AlignCenter);
        m_lightboxImg->setStyleSheet(QStringLiteral(
            "background:transparent;border:1px solid %1;border-radius:8px;")
                                         .arg(Rgba(m_pal.text, 34)));
        m_lightboxBtn = new QToolButton(m_lightbox);
        m_lightboxBtn->setObjectName(QStringLiteral("aiLightboxClose"));
        m_lightboxBtn->setText(kGlyphClose);
        m_lightboxBtn->setFont(IconFont(14));
        m_lightboxBtn->setFixedSize(30, 30);
        m_lightboxBtn->setCursor(Qt::PointingHandCursor);
        m_lightboxBtn->setToolTip(QStringLiteral("关闭大图"));
        connect(m_lightboxBtn, &QToolButton::clicked, this, [this] { CloseLightbox(); });

        m_input->setFocusPolicy(Qt::StrongFocus);
        UpdatePolicyLabels();
        UpdateSendState();
    }

    bool eventFilter(QObject* obj, QEvent* ev) override {
        if (ev->type() == QEvent::MouseButtonRelease) {
            auto* me = static_cast<QMouseEvent*>(ev);
            auto anchorFor = [&](QTextBrowser** outTb, QPoint* outVp) -> QString {
                auto* vw = qobject_cast<QWidget*>(obj);
                if (!vw) return QString();
                QTextBrowser* tb = qobject_cast<QTextBrowser*>(vw);
                QPoint vp = me->pos();
                if (tb) vp = tb->viewport()->mapFrom(tb, me->pos());
                else tb = qobject_cast<QTextBrowser*>(vw->parentWidget());
                if (!tb) return QString();
                *outTb = tb;
                *outVp = vp;
                return tb->anchorAt(vp);
            };
            if (me->button() == Qt::RightButton) {
                QTextBrowser* tb = nullptr;
                QPoint vp;
                const QString href = anchorFor(&tb, &vp);
                if (href.startsWith(QStringLiteral("xjs://search"))) {
                    m_suppressContextMenu = true;
                    QTimer::singleShot(350, this, [this] { m_suppressContextMenu = false; });
                    ShowSearchMenu(href, tb->viewport()->mapToGlobal(vp));
                    return true;
                }
                QString path;
                if (DecodePathHref(href, &path)) {
                    m_suppressContextMenu = true;
                    QTimer::singleShot(350, this, [this] { m_suppressContextMenu = false; });
                    ShowPathMenu(path, tb->viewport()->mapToGlobal(vp));
                    return true;
                }
            }
            if (me->button() == Qt::LeftButton) {
                QTextBrowser* tb = nullptr;
                QPoint vp;
                const QString href = anchorFor(&tb, &vp);
                QString path;
                if (DecodePathHref(href, &path)) {
                    OpenPath(path);
                    return true;
                }
                if (href.startsWith(QStringLiteral("xjs://search"))) {
                    RunActionSearch(QUrl(href), true);
                    return true;
                }
            }
        }
        if (obj == m_usageBox && ev->type() == QEvent::MouseButtonRelease) {
            auto* me = static_cast<QMouseEvent*>(ev);
            if (me->button() == Qt::LeftButton) {
                OpenUsageMenu();
                return true;
            }
        }
        if (obj == m_lightbox && ev->type() == QEvent::MouseButtonRelease) {
            auto* me = static_cast<QMouseEvent*>(ev);
            if (me->button() == Qt::LeftButton) {
                CloseLightbox();
                return true;
            }
        }
        if (obj == m_histHost && ev->type() == QEvent::Wheel && m_histBar) {
            auto* we = static_cast<QWheelEvent*>(ev);
            int dy = we->angleDelta().y();
            if (dy == 0) dy = we->pixelDelta().y();
            if (m_histBar->isVisible() && dy != 0) {
                const int step = (std::max)(1, std::abs(dy) / 120) * 34;
                m_histBar->setValue(m_histBar->value() + (dy > 0 ? -step : step));
                return true;
            }
        }
        if (obj->objectName() == QStringLiteral("aiUserRow") &&
            (ev->type() == QEvent::Enter || ev->type() == QEvent::Leave)) {
            if (auto* del = obj->findChild<QToolButton*>(QStringLiteral("aiUserDel"))) {
                if (ev->type() == QEvent::Enter) del->show();
                else if (!del->property("armed").toBool()) del->hide();
            }
        }
        return QWidget::eventFilter(obj, ev);
    }

    void CloseLightbox() {
        if (!m_lightbox) return;
        m_lightbox->hide();
    }

    void UpdateLightbox() {
        if (!m_lightbox || !m_lightboxImg || !m_lightboxBtn || m_lightboxPm.isNull()) return;
        const QRect area = m_lightbox->rect().adjusted(36, 48, 36, 36);
        if (area.width() <= 0 || area.height() <= 0) return;
        QPixmap shown = m_lightboxPm;
        if (shown.width() > area.width() || shown.height() > area.height()) {
            shown = shown.scaled(area.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        m_lightboxImg->setPixmap(shown);
        m_lightboxImg->setFixedSize(shown.size());
        m_lightboxImg->move((m_lightbox->width() - shown.width()) / 2,
                            (m_lightbox->height() - shown.height()) / 2);
        m_lightboxBtn->move(m_lightbox->width() - 44, 14);
        m_lightboxBtn->raise();
    }

    void OpenLightbox(const AiAttach& a) {
        if (!m_lightbox || a.kind != 0) return;
        const QPixmap pm = PixmapFromDataUrl(a.dataUrl);
        if (pm.isNull()) return;
        m_lightboxPm = pm;
        m_lightbox->setGeometry(rect());
        m_lightbox->show();
        m_lightbox->raise();
        UpdateLightbox();
    }

    void LayoutHistoryHost() {
        if (!m_histViewport || !m_histHost || !m_histBar || !m_histLayout) return;
        const int viewW = m_histViewport->width();
        const int viewH = m_histViewport->height();
        if (viewW <= 0 || viewH <= 0) return;
        m_histHost->setFixedWidth(viewW);
        m_histLayout->activate();
        int contentH = m_histLayout->sizeHint().height();
        if (contentH <= 0) contentH = viewH;
        const int maxScroll = (std::max)(0, contentH - viewH);
        {
            QSignalBlocker block(m_histBar);
            m_histBar->setRange(0, maxScroll);
            m_histBar->setPageStep(viewH);
            m_histBar->setValue((std::min)(m_histBar->value(), maxScroll));
        }
        m_histBar->setVisible(maxScroll > 0);
        m_histHost->setFixedHeight((std::max)(viewH, contentH));
        m_histHost->move(0, -m_histBar->value());
    }

    void AdjustInputHeight() {
        if (!m_input) return;
        int h = static_cast<int>(std::ceil(m_input->document()->size().height()));
        h = std::clamp(h + 2, 22, 132);
        if (m_input->height() != h) m_input->setFixedHeight(h);
    }

    void UpdateAttachVisibility() {
        if (!m_attachBtn) return;
        AiProfile* p = CfgActive();
        const bool on = p && (p->img || p->video || p->audio);
        m_attachBtn->setVisible(on);
    }

    QFrame* MakePendingAttChip(const AiAttach& a, int index) {
        auto* chip = new QFrame(m_attRow);
        chip->setObjectName(QStringLiteral("aiAttChip"));
        chip->setAttribute(Qt::WA_StyledBackground, true);
        chip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        chip->setFixedHeight(42);
        chip->setStyleSheet(QStringLiteral(
            "QFrame#aiAttChip{background:%1;border:1px solid %2;border-radius:6px;}"
            "QLabel{background:transparent;}"
            "QToolButton#aiAttDel{background:transparent;border:0;border-radius:4px;color:%3;}"
            "QToolButton#aiAttDel:hover{background:%4;color:%5;}")
                                .arg(Rgba(m_pal.text, 10), Rgba(m_pal.text, 46),
                                     Hex(m_pal.tertiary), Rgba(m_pal.pink, 36), Hex(m_pal.pink)));
        auto* lay = new QHBoxLayout(chip);
        lay->setContentsMargins(3, 3, 4, 3);
        lay->setSpacing(6);

        auto* thumb = new ClickableLabel(chip);
        thumb->setFixedSize(34, 34);
        thumb->setAlignment(Qt::AlignCenter);
        if (a.kind == 0) {
            const QPixmap pm = RoundedPixmap(PixmapFromDataUrl(a.dataUrl), QSize(34, 34), true, 4);
            if (!pm.isNull()) {
                thumb->setPixmap(pm);
                thumb->setCursor(Qt::PointingHandCursor);
                const AiAttach copy = a;
                thumb->onClick = [this, copy] { OpenLightbox(copy); };
            } else {
                thumb->setText(kGlyphFile);
                thumb->setFont(IconFont(16));
                thumb->setStyleSheet(QStringLiteral("color:%1;background:%2;border-radius:4px;")
                                         .arg(Hex(m_pal.tertiary), Rgba(m_pal.text, 16)));
            }
        } else {
            thumb->setText(a.kind == 1 ? kGlyphVideo : kGlyphAudio);
            thumb->setFont(IconFont(16));
            thumb->setStyleSheet(QStringLiteral("color:%1;background:%2;border-radius:4px;")
                                     .arg(Hex(m_pal.tertiary), Rgba(m_pal.text, 16)));
        }
        lay->addWidget(thumb);

        auto* meta = new QWidget(chip);
        auto* metaLay = new QVBoxLayout(meta);
        metaLay->setContentsMargins(0, 0, 0, 0);
        metaLay->setSpacing(1);
        const QString name = AttDisplayName(a);
        auto* nameLab = new QLabel(meta);
        nameLab->setText(nameLab->fontMetrics().elidedText(name, Qt::ElideRight, 150));
        nameLab->setFixedWidth(150);
        nameLab->setToolTip(name);
        nameLab->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                   .arg(Hex(m_pal.text)));
        auto* sizeLab = new QLabel(AttSizeText(AttDataUrlBytes(a)), meta);
        sizeLab->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:10px;")
                                   .arg(Hex(m_pal.tertiary)));
        metaLay->addWidget(nameLab);
        metaLay->addWidget(sizeLab);
        lay->addWidget(meta, 1);

        auto* del = new QToolButton(chip);
        del->setObjectName(QStringLiteral("aiAttDel"));
        del->setText(QString(QChar(0xE74D)));
        del->setFont(IconFont(11));
        del->setFixedSize(20, 20);
        del->setCursor(Qt::PointingHandCursor);
        del->setToolTip(QStringLiteral("移除附件"));
        connect(del, &QToolButton::clicked, this, [this, index] { RemoveAttachment(index); });
        lay->addWidget(del, 0, Qt::AlignVCenter);
        return chip;
    }

    void RebuildAttRow() {
        if (!m_attRow) return;
        ClearLayout(m_attRow->layout());
        m_attRow->setVisible(!m_atts.empty());
        for (size_t i = 0; i < m_atts.size(); ++i)
            m_attRow->layout()->addWidget(MakePendingAttChip(m_atts[i], static_cast<int>(i)));
        if (m_attRow->layout()) m_attRow->layout()->activate();
    }

    void RemoveAttachment(int index) {
        if (index < 0 || static_cast<size_t>(index) >= m_atts.size()) return;
        m_atts.erase(m_atts.begin() + index);
        RebuildAttRow();
        UpdateSendState();
    }

    void AddAttachmentPath(const QString& path) {
        if (m_atts.size() >= AI_ATT_MAX) {
            ShowToast(QStringLiteral("每条消息最多 %1 个附件").arg(static_cast<int>(AI_ATT_MAX)), true);
            return;
        }
        AiProfile* p = CfgActive();
        QMimeDatabase db;
        const QMimeType mt = db.mimeTypeForFile(path, QMimeDatabase::MatchExtension);
        const QString mime = mt.name();
        const int kind = mime.startsWith(QLatin1String("image/")) ? 0
                        : mime.startsWith(QLatin1String("video/")) ? 1
                        : mime.startsWith(QLatin1String("audio/")) ? 2 : -1;
        if (kind < 0) {
            ShowToast(QStringLiteral("不支持的附件类型：%1").arg(QFileInfo(path).fileName()), true);
            return;
        }
        if (!p || (kind == 0 && !p->img) || (kind == 1 && !p->video) || (kind == 2 && !p->audio)) {
            ShowToast(QStringLiteral("当前模型未开启%1输入（接口设置中勾选）").arg(AttKindName(kind)), true);
            return;
        }
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            ShowToast(QStringLiteral("附件读取失败：%1").arg(QFileInfo(path).fileName()), true);
            return;
        }
        QByteArray raw = f.readAll();
        const QString fileName = QFileInfo(path).fileName();
        QByteArray bytes;
        QString outMime = mime;
        if (kind == 0) {
            QImageReader reader(path);
            reader.setAutoTransform(true);
            QImage img = reader.read();
            if (img.isNull()) {
                ShowToast(QStringLiteral("图片读取失败：%1").arg(fileName), true);
                return;
            }
            const int longEdge = std::max(img.width(), img.height());
            if (longEdge <= 1568 && raw.size() <= 1536 * 1024) {
                bytes = raw;
            } else {
                if (longEdge > 1568) {
                    img = img.scaled(1568, 1568, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                }
                QByteArray png;
                QBuffer pngBuf(&png);
                pngBuf.open(QIODevice::WriteOnly);
                img.save(&pngBuf, "PNG");
                pngBuf.close();
                if (png.size() <= 2560 * 1024) {
                    bytes = png;
                    outMime = QStringLiteral("image/png");
                } else {
                    QImage white(img.size(), QImage::Format_RGB32);
                    white.fill(Qt::white);
                    QPainter ip(&white);
                    ip.drawImage(0, 0, img);
                    ip.end();
                    QByteArray jpg;
                    QBuffer jpgBuf(&jpg);
                    jpgBuf.open(QIODevice::WriteOnly);
                    white.save(&jpgBuf, "JPEG", 90);
                    jpgBuf.close();
                    if (jpg.isEmpty()) {
                        ShowToast(QStringLiteral("图片压缩失败：%1").arg(fileName), true);
                        return;
                    }
                    bytes = jpg;
                    outMime = QStringLiteral("image/jpeg");
                }
            }
        } else {
            const qint64 limit = kind == 1 ? 17LL * 1024 * 1024 : 8LL * 1024 * 1024;
            if (raw.size() > limit) {
                ShowToast(QStringLiteral("%1过大（上限约 %2）：%3")
                              .arg(AttKindName(kind), kind == 1 ? QStringLiteral("17MB") : QStringLiteral("8MB"),
                                   fileName), true);
                return;
            }
            bytes = raw;
        }

        const QString dataUrl = QStringLiteral("data:%1;base64,%2")
                                    .arg(outMime, QString::fromLatin1(bytes.toBase64()));
        const int dataLimit = kind == 0 ? 4 * 1024 * 1024
                              : kind == 1 ? 24 * 1024 * 1024 : 12 * 1024 * 1024;
        if (dataUrl.size() > dataLimit) {
            ShowToast(QStringLiteral("%1过大（编码后仍超上限）：%2")
                          .arg(AttKindName(kind), fileName), true);
            return;
        }
        AiAttach a;
        a.kind = kind;
        a.name = fileName.toStdWString();
        a.dataUrl = dataUrl.toStdWString();
        m_atts.push_back(std::move(a));
        RebuildAttRow();
        UpdateSendState();
    }

    void PickAttachments() {
        const QString filter = QStringLiteral(
            "所有支持的附件 (*.png *.jpg *.jpeg *.webp *.bmp *.gif *.mp4 *.webm *.mov *.m4v "
            "*.mp3 *.wav *.m4a *.aac *.ogg);;"
            "图片 (*.png *.jpg *.jpeg *.webp *.bmp *.gif);;"
            "视频 (*.mp4 *.webm *.mov *.m4v);;"
            "音频 (*.mp3 *.wav *.m4a *.aac *.ogg)");
        const QStringList files = QFileDialog::getOpenFileNames(
            this, QStringLiteral("选择附件"), QString(), filter);
        for (const QString& path : files) AddAttachmentPath(path);
    }

    void UpdateToolbarCompact() {
        const bool wide = width() >= 520;
        for (QToolButton* b : {m_settingsBtn, m_histBtn, m_newBtn}) {
            if (!b) continue;
            b->setToolButtonStyle(wide ? Qt::ToolButtonTextBesideIcon : Qt::ToolButtonIconOnly);
            if (wide) {
                b->setMinimumWidth(0);
                b->setMaximumWidth(QWIDGETSIZE_MAX);
            } else {
                b->setFixedWidth(30);
            }
        }
    }

    void UpdateComposerCompact() {
        const bool wide = width() >= 560;
        if (m_syncBtn) {
            m_syncBtn->setToolButtonStyle(wide ? Qt::ToolButtonTextBesideIcon
                                               : Qt::ToolButtonIconOnly);
            if (wide) {
                m_syncBtn->setMinimumWidth(24);
                m_syncBtn->setMaximumWidth(QWIDGETSIZE_MAX);
            } else {
                m_syncBtn->setFixedWidth(24);
            }
        }
        if (m_usageLabel) m_usageLabel->setVisible(wide);
        if (m_usageBox) m_usageBox->setVisible(width() >= 360);
    }

    void UpdatePolicyLabels() {
        if (!m_filePolicy || !m_execPolicy) return;
        const bool wide = width() >= 440;
        static const char* kFile[4] = {"禁用", "只读", "询问", "允许"};
        static const char* kExec[4] = {"禁用", "禁用", "询问", "允许"};
        const int fp = std::clamp(g_cfg.filePolicy, 0, 3);
        const int ep = (g_cfg.execPolicy == 1) ? 0 : std::clamp(g_cfg.execPolicy, 0, 3);
        const QString caret = kTextCaret;
        const QString fpText = QString::fromUtf8(kFile[fp]);
        const QString epText = QString::fromUtf8(kExec[ep]);
        m_filePolicy->setText(wide ? QStringLiteral("%1 %2").arg(fpText, caret)
                                   : caret);
        m_execPolicy->setText(wide ? QStringLiteral("%1 %2").arg(epText, caret)
                                   : caret);
        m_filePolicy->setProperty("policy", fp == 3 ? "allow" : (fp == 0 ? "off" : ""));
        m_execPolicy->setProperty("policy", ep == 3 ? "allow" : (ep == 0 ? "off" : ""));
        m_filePolicy->setToolTip(QStringLiteral("文件操作权限：%1").arg(kFile[fp]));
        m_execPolicy->setToolTip(QStringLiteral("命令执行权限：%1").arg(kExec[ep]));
        for (auto* b : {m_filePolicy, m_execPolicy}) {
            b->style()->unpolish(b);
            b->style()->polish(b);
        }
    }

    void RefreshChrome() {
        if (!m_sess) return;
        const bool missing = g_cfg.apiKey.empty() || g_cfg.baseUrl.empty();
        QColor dot = m_pal.tertiary;
        QString status;
        if (m_sess->sending) {
            status = QStringLiteral("生成中…");
            dot = m_pal.accent;
        } else if (missing) {
            status = QStringLiteral("未配置接口");
            dot = m_pal.amber;
        } else if (m_sess->netStatus == 2) {
            status = QStringLiteral("接口异常");
            dot = m_pal.pink;
        } else {
            status = QStringLiteral("就绪");
            dot = QColor(0x22, 0xc5, 0x5e);
        }
        if (m_statusDot) m_statusDot->SetColor(dot);
        if (m_statusText) m_statusText->setText(status);
        if (m_settingsBtn) m_settingsBtn->setChecked(m_cfgPanel && m_cfgPanel->isVisible());
        if (m_histBtn) m_histBtn->setChecked(m_historyVisible);
        if (m_settingsBtn) m_settingsBtn->setChecked(m_cfgPanel && m_cfgPanel->isVisible());
        if (m_histBtn) m_histBtn->setChecked(m_historyVisible);

        const QString model = QString::fromStdWString(CfgDisplayName(CfgActive()));
        if (m_modelBtn) {
            const bool narrow = width() < 520;
            const int labelWidth = narrow ? 0 : (width() >= 580 ? 150 : 110);
            m_modelBtn->setMinimumWidth(labelWidth);
            m_modelBtn->setMaximumWidth(narrow ? 64 : 190);
            if (narrow) {
                m_modelBtn->setText(kTextCaret);
            } else {
                const QFontMetrics fm(m_modelBtn->font());
                const QString shortName = fm.elidedText(
                    model, Qt::ElideRight, std::max(40, labelWidth - 34 - 12));
                m_modelBtn->setText(shortName + QLatin1Char(' ') + kTextCaret);
            }
            m_modelBtn->setToolTip(QStringLiteral("当前模型：%1\n点击切换模型档案").arg(model));
        }

        if (m_syncBtn) {
            m_syncBtn->setChecked(g_cfg.syncResults);
            m_syncBtn->setToolTip(g_cfg.syncResults
                ? QStringLiteral("结果同步已开启：AI 工具搜索的结果同步到左侧列表")
                : QStringLiteral("结果同步已关闭：开启后 AI 工具搜索的结果同步到左侧列表"));
        }
        UpdatePolicyLabels();
        UpdateComposerCompact();
        UpdateToolbarCompact();
        UpdateAttachVisibility();
        UpdateSendState();
        UpdateUsage();
    }

    void UpdateUsage() {
        if (!m_sess || !m_usageBar || !m_usageLabel) return;
        const long long win = AiCtxWindowGuess(g_cfg.model, g_cfg.ctx);
        const long long used = m_sess->usageHas ? (m_sess->uLastPrompt + m_sess->uLastCompletion) : 0;
        const double ratio = win > 0 ? std::clamp(static_cast<double>(used) / win, 0.0, 1.0) : 0.0;
        const double free = 1.0 - ratio;
        const bool warn = free <= 0.1 && m_sess->usageHas;
        m_usageBar->SetValue(ratio, warn, Rgba(m_pal.tertiary, 66),
                             Mix(m_pal.accent, QColor(255, 255, 255), 0.7));
        QString tokens = QStringLiteral("--");
        if (m_sess->usageHas && used > 0) {
            if (used >= 1000000)
                tokens = QStringLiteral("%1M").arg(used / 1000000.0, 0, 'f', 1);
            else if (used >= 1000)
                tokens = QStringLiteral("%1K").arg(used / 1000.0, 0, 'f', 1);
            else
                tokens = QString::number(used);
        }
        m_usageLabel->setText(QStringLiteral("剩余 %1% · %2")
                                  .arg(static_cast<int>(std::lround(free * 100)))
                                  .arg(tokens));
        m_usageLabel->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                        .arg(Hex(warn ? Mix(m_pal.amber, m_pal.secondary, 0.85)
                                                      : m_pal.secondary)));
        m_usageBox->setToolTip(QStringLiteral("上下文占用：%1%").arg(static_cast<int>(ratio * 100)));
    }

    void UpdateSendState() {
        if (!m_send) return;
        const bool sending = m_sess && m_sess->sending;
        const bool hasText = m_input && !m_input->toPlainText().trimmed().isEmpty();
        const bool hasAtt = !m_atts.empty();
        m_send->setText(sending ? kGlyphStop : kGlyphSend);
        m_send->setProperty("streaming", sending);
        m_send->style()->unpolish(m_send);
        m_send->style()->polish(m_send);
        m_send->setEnabled(sending || hasText || hasAtt);
        m_send->setToolTip(sending ? QStringLiteral("停止生成")
                                   : QStringLiteral("发送 · Enter 发送，Shift+Enter 换行"));
        if (m_attachBtn) m_attachBtn->setEnabled(!sending);
        if (m_newBtn) m_newBtn->setEnabled(!sending);
        if (m_histBtn) m_histBtn->setEnabled(!sending);
    }

    void PositionToast() {
        if (!m_toast || !m_toast->isVisible()) return;
        const int w = std::min(m_toast->sizeHint().width(), std::max(200, width() - 32));
        m_toast->setFixedWidth(w);
        m_toast->adjustSize();
        m_toast->move((width() - m_toast->width()) / 2, 72);
    }

    void OpenUsageMenu() {
        if (!m_sess) return;
        QMenu menu(this);
        menu.setStyleSheet(styleSheet());
        const long long win = AiCtxWindowGuess(g_cfg.model, g_cfg.ctx);
        const long long used = m_sess->usageHas ? (m_sess->uLastPrompt + m_sess->uLastCompletion) : 0;
        auto addRow = [&menu](const QString& k, const QString& v) {
            QAction* a = menu.addAction(QStringLiteral("%1    %2").arg(k, v));
            a->setEnabled(false);
        };
        menu.addSection(QStringLiteral("本次对话累计"));
        addRow(QStringLiteral("输入"), m_sess->usageHas ? QString::number(m_sess->uPrompt) : QStringLiteral("--"));
        addRow(QStringLiteral("输出"), m_sess->usageHas ? QString::number(m_sess->uCompletion) : QStringLiteral("--"));
        addRow(QStringLiteral("缓存命中"),
               (m_sess->usageHas && m_sess->uPrompt > 0)
                   ? QStringLiteral("%1%").arg(static_cast<int>(std::lround(
                         static_cast<double>(m_sess->uCacheHit) / m_sess->uPrompt * 100)))
                   : QStringLiteral("--"));
        menu.addSection(QStringLiteral("上下文"));
        addRow(QStringLiteral("最近占用"), QStringLiteral("%1 / %2").arg(used).arg(win));
        addRow(QStringLiteral("剩余"), QStringLiteral("%1%").arg(
                   win > 0 ? static_cast<int>(std::lround((1.0 - static_cast<double>(used) / win) * 100)) : 100));
        addRow(QStringLiteral("速度"), m_sess->uTokPerSec > 0
                   ? QStringLiteral("%1 tok/s").arg(m_sess->uTokPerSec, 0, 'f', 1)
                   : QStringLiteral("--"));
        QAction* note = menu.addAction(QStringLiteral("数值来自最近一次请求的 usage"));
        note->setEnabled(false);
        menu.exec(m_usageBox->mapToGlobal(QPoint(0, -menu.sizeHint().height() - 6)));
    }

    void OpenPolicyMenu(bool file) {
        QMenu menu(this);
        menu.setStyleSheet(styleSheet());
        const QStringList labels = file
            ? QStringList{QStringLiteral("禁用"), QStringLiteral("只读"),
                          QStringLiteral("询问"), QStringLiteral("允许")}
            : QStringList{QStringLiteral("禁用"), QStringLiteral("询问"), QStringLiteral("允许")};
        const QStringList hints = file
            ? QStringList{QStringLiteral("不允许 AI 执行任何文件操作"),
                          QStringLiteral("只自动执行读取类操作，其余拒绝"),
                          QStringLiteral("写操作先弹出确认卡"),
                          QStringLiteral("直接执行文件操作")}
            : QStringList{QStringLiteral("不允许 AI 运行外部程序"),
                          QStringLiteral("每条命令出确认卡"),
                          QStringLiteral("直接执行外部程序")};
        const int cur = file ? std::clamp(g_cfg.filePolicy, 0, 3)
                             : (g_cfg.execPolicy == 1 ? 0 : std::clamp(g_cfg.execPolicy, 0, 3));
        for (int i = 0; i < labels.size(); ++i) {
            const int val = file ? i : (i == 0 ? 0 : (i == 1 ? 2 : 3));
            QAction* a = menu.addAction(QStringLiteral("%1  ·  %2").arg(labels[i], hints[i]));
            a->setCheckable(true);
            a->setChecked(cur == val);
            a->setData(val);
        }
        connect(&menu, &QMenu::triggered, this, [this, file](QAction* a) {
            const int v = a->data().toInt();
            if (file)
                g_cfg.filePolicy = v;
            else
                g_cfg.execPolicy = v;
            CfgSave();
            RefreshChrome();
            ShowToast(QStringLiteral("权限设置已保存"), false);
        });
        QPoint at = file ? m_filePolicy->mapToGlobal(QPoint(0, -menu.sizeHint().height() - 6))
                         : m_execPolicy->mapToGlobal(QPoint(0, -menu.sizeHint().height() - 6));
        menu.exec(at);
    }

    void OpenModelMenu() {
        QMenu menu(this);
        menu.setStyleSheet(styleSheet());
        QString active = QString::fromStdWString(g_cfg.activeId);
        for (const AiProfile& p : g_cfg.profiles) {
            const QString name = QString::fromStdWString(CfgDisplayName(&p));
            const QString model = QString::fromStdWString(p.model);
            QAction* a = menu.addAction(name + (model.isEmpty() ? QString() : QStringLiteral("  ·  ") + model));
            a->setCheckable(true);
            a->setChecked(QString::fromStdWString(p.id) == active);
            a->setData(QString::fromStdWString(p.id));
        }
        if (g_cfg.profiles.empty()) {
            QAction* none = menu.addAction(QStringLiteral("暂无模型档案"));
            none->setEnabled(false);
        }
        menu.addSeparator();
        QAction* manage = menu.addAction(QStringLiteral("管理模型…"));
        connect(&menu, &QMenu::triggered, this, [this, manage](QAction* a) {
            if (a == manage) {
                OpenSettings();
                return;
            }
            const QString id = a->data().toString();
            if (id.isEmpty()) return;
            g_cfg.activeId = id.toStdWString();
            CfgApplyActive();
            CfgSave();
            for (AiSess& s : g_sess) {
                if (!s.inUse) continue;
                s.netStatus = (!g_cfg.apiKey.empty() && !g_cfg.baseUrl.empty()) ? 1 : 0;
                if (s.qt) QtPanelSync(&s);
            }
            RefreshChrome();
            ShowToast(QStringLiteral("已切换模型：%1")
                          .arg(QString::fromStdWString(CfgDisplayName(CfgActive()))), false);
        });
        menu.exec(m_modelBtn->mapToGlobal(QPoint(0, m_modelBtn->height() + 6)));
    }

    void SendPanelCmd(const wchar_t* c) {
        if (!m_sess) return;
        Jv msg = MakeCmd(c);
        WebCommand(m_sess, msg);
        m_forceBuild = true;
        Sync();
    }

    void SendDelturn(int mi) {
        if (!m_sess) return;
        Jv msg = MakeCmd(L"delturn");
        AddJ(msg, L"mi", JNum(mi));
        WebCommand(m_sess, msg);
        m_toolOpen.clear();
        m_turnLogOpen.clear();
        m_forceBuild = true;
        Sync();
    }

    void UpdatePendBar() {
        if (!m_pendWrap) return;
        const bool covered = m_historyVisible || (m_cfgPanel && m_cfgPanel->isVisible());
        const AiToolStep* hit = nullptr;
        if (m_sess && !covered) {
            for (const AiMsg& m : m_sess->msgs) {
                if (hit || m.role != 2) continue;
                for (const AiToolStep& st : m.steps) {
                    if (st.state != 4) continue;
                    if (st.kind != 11 && st.kind != 13) continue;
                    hit = &st;
                    break;
                }
            }
        }
        if (!hit) {
            m_pendWrap->hide();
            m_pendDetail->hide();
            m_pendTitle->clear();
            return;
        }
        QString title = QString::fromStdWString(hit->argz);
        if (title.isEmpty()) title = QStringLiteral("AI 等待确认");
        m_pendTitle->setText(QStringLiteral("⏸ ") + title);
        m_pendTitle->setToolTip(title);
        const QString detail = QString::fromStdWString(hit->err);
        m_pendDetail->setText(detail);
        m_pendDetail->setVisible(!detail.isEmpty());
        m_pendWrap->show();
    }

    void SendAdjCmd(size_t mi, size_t si, int ii, const wchar_t* act) {
        if (!m_sess) return;
        Jv msg = MakeCmd(L"adj");
        AddJ(msg, L"act", JStr(QString::fromWCharArray(act)));
        AddJ(msg, L"mi", JNum(static_cast<double>(mi)));
        AddJ(msg, L"si", JNum(static_cast<double>(si)));
        AddJ(msg, L"ii", JNum(ii));
        WebCommand(m_sess, msg);
        m_forceBuild = true;
        Sync();
    }

    QPushButton* MakeCardBtn(QWidget* parent, const QString& text, bool primary) {
        auto* b = new QPushButton(text, parent);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(24);
        b->setStyleSheet(primary
            ? QStringLiteral("QPushButton{background:%1;color:#ffffff;border:1px solid %1;"
                             "border-radius:4px;padding:0 10px;font-size:11px;}"
                             "QPushButton:hover{background:%2;border-color:%2;}")
                  .arg(Hex(m_pal.accent), Hex(Mix(m_pal.accent, QColor(255, 255, 255), 0.84)))
            : QStringLiteral("QPushButton{background:%1;color:%2;border:1px solid %3;"
                             "border-radius:4px;padding:0 10px;font-size:11px;}"
                             "QPushButton:hover{background:%4;color:%5;}")
                  .arg(Rgba(m_pal.text, 10), Hex(m_pal.secondary), Rgba(m_pal.text, 46),
                       Rgba(m_pal.text, 31), Hex(m_pal.text)));
        return b;
    }

    void OnSend() {
        if (!m_sess || m_sess->sending) return;
        const QString text = m_input->toPlainText().trimmed();
        if (text.isEmpty() && m_atts.empty()) return;
        if (g_cfg.apiKey.empty()) {
            ShowToast(QStringLiteral("尚未配置接口密钥 — 请填写接口地址、API 密钥与模型"), true);
            OpenSettings();
            return;
        }
        std::vector<AiAttach> atts;
        atts.swap(m_atts);
        m_input->clear();
        RebuildAttRow();
        AdjustInputHeight();
        SendCurrent(m_sess, text.toStdWString(), atts.empty() ? nullptr : &atts);
        m_forceBuild = true;
        Sync();
        FocusInput();
    }

    void OnStop() {
        if (!m_sess || !m_sess->sending) return;
        AbortSend(m_sess);
        ShowToast(QStringLiteral("正在停止…"), false);
    }

    void SendSuggestion(const QString& text) {
        if (!m_sess || m_sess->sending) return;
        m_input->setPlainText(text);
        OnSend();
    }

    void NewChat() {
        if (!m_sess) return;
        if (m_sess->sending) {
            ShowToast(QStringLiteral("生成中，先点停止再新建"), true);
            return;
        }
        if (!m_sess->msgs.empty()) SessSaveConv(m_sess);
        m_sess->msgs.clear();
        m_sess->curId = 0;
        m_sess->ckpt.clear();
        m_sess->ckptCovered = 0;
        m_sess->sampleSeen.clear();
        m_atts.clear();
        m_toolOpen.clear();
        m_turnLogOpen.clear();
        RebuildAttRow();
        m_forceBuild = true;
        Sync();
        if (m_historyVisible) RefreshHistory();
        FocusInput();
    }

    void ToggleHistory() {
        if (!m_sess) return;
        CloseLightbox();
        m_historyVisible = !m_historyVisible;
        if (m_histBtn) m_histBtn->setChecked(m_historyVisible);
        /* 先关设置面板：否则抓到的快照会把设置页一起留在历史栏底下。 */
        if (m_historyVisible && m_cfgPanel && m_cfgPanel->isVisible()) CloseSettings();
        if (m_historyVisible && m_historySnapshot) {
            m_historySnapshot->setGeometry(rect());
            m_historySnapshot->setPixmap(grab());
            m_historySnapshot->show();
            if (m_historySidebar) m_historySnapshot->stackUnder(m_historySidebar);
        } else if (!m_historyVisible && m_historySnapshot) {
            m_historySnapshot->hide();
            m_historySnapshot->clear();
        }
        /* 侧栏是覆盖层；Windows 下滚动区会以原生子窗盖过普通同级控件，
           打开历史时让下层内容停绘，避免对话/输入条穿透侧栏。 */
        if (m_scroll) m_scroll->setVisible(!m_historyVisible);
        if (m_rootLayout && m_scroll) m_rootLayout->setStretchFactor(m_scroll, m_historyVisible ? 0 : 1);
        if (m_composerWrap) m_composerWrap->setVisible(!m_historyVisible);
        if (m_historySidebar) m_historySidebar->setVisible(m_historyVisible);
        if (m_histBar) m_histBar->setValue(0);
        if (m_historyVisible) RefreshHistory();
        RaiseOverlays();
        UpdatePendBar();
        /* 布局/滚动条在下一拍还会改一次几何，非布局子控件必须再抬一次。 */
        QTimer::singleShot(0, this, [this] {
            if (m_historyVisible) RaiseOverlays();
        });
    }

    /* 历史侧栏是覆盖层：BuildThread 后新建的消息控件天然排在它上面，必须重新抬到最前。 */
    void RaiseOverlays() {
        if (m_historySnapshot && m_historyVisible) {
            m_historySnapshot->setGeometry(rect());
            m_historySnapshot->raise();
        }
        if (m_historySidebar && m_historyVisible) {
            m_historySidebar->setGeometry(width() - 260, 0, 260, height());
            m_historySidebar->raise();
            m_historySidebar->update();
        }
        if (m_toast && m_toast->isVisible()) m_toast->raise();
    }

    void RefreshHistory() {
        if (!m_historySidebar || !m_histLayout) return;
        if (m_histClear) m_histClear->setVisible(!g_hist.empty());
        /* 清空旧条目；直接 delete，避免隐藏的旧控件继续响应。 */
        while (QLayoutItem* item = m_histLayout->takeAt(0)) {
            if (item->widget()) delete item->widget();
            delete item;
        }
        if (g_hist.empty()) {
            auto* empty = new QLabel(QStringLiteral("暂无历史对话"), m_histHost);
            empty->setAlignment(Qt::AlignCenter);
            empty->setStyleSheet(QStringLiteral("color:%1;background:transparent;padding:18px 4px;")
                                     .arg(Hex(m_pal.tertiary)));
            m_histLayout->addWidget(empty);
            m_histLayout->addStretch(1);
            m_lastHistKey = BuildHistKey();
            LayoutHistoryHost();
            QTimer::singleShot(0, this, [this] { LayoutHistoryHost(); });
            return;
        }
        for (const AiConvRef& h : g_hist) {
            auto* item = new ClickableFrame(m_histHost);
            item->setObjectName(QStringLiteral("aiHistItem"));
            item->setProperty("current", m_sess && m_sess->curId == h.id);
            item->setCursor(Qt::PointingHandCursor);
            item->setAttribute(Qt::WA_StyledBackground, true);
            auto* lay = new QHBoxLayout(item);
            lay->setContentsMargins(10, 8, 10, 8);
            lay->setSpacing(8);

            auto* textCol = new QWidget(item);
            auto* textLay = new QVBoxLayout(textCol);
            textLay->setContentsMargins(0, 0, 0, 0);
            textLay->setSpacing(2);
            QString title = QString::fromStdWString(h.title.empty() ? L"未命名对话" : h.title);
            if (m_sess && m_sess->sending && m_sess->curId == h.id) title = QStringLiteral("● ") + title;
            auto* titleLab = new QLabel(title, textCol);
            titleLab->setObjectName(QStringLiteral("aiHistTitle"));
            titleLab->setAttribute(Qt::WA_TransparentForMouseEvents);
            titleLab->setToolTip(title);
            titleLab->setText(QFontMetrics(titleLab->font()).elidedText(title, Qt::ElideRight, 178));
            auto* timeLab = new QLabel(HistTimeText(h.t), textCol);
            timeLab->setObjectName(QStringLiteral("aiHistTime"));
            timeLab->setAttribute(Qt::WA_TransparentForMouseEvents);
            textLay->addWidget(titleLab);
            textLay->addWidget(timeLab);

            auto* del = new QToolButton(item);
            del->setObjectName(QStringLiteral("aiHistDel"));
            del->setText(kGlyphClose);
            del->setFont(IconFont(10));
            del->setFixedSize(22, 22);
            del->setToolTip(QStringLiteral("删除此对话"));
            del->setCursor(Qt::PointingHandCursor);
            const qulonglong id = h.id;
            connect(del, &QToolButton::clicked, this, [this, id] {
                DeleteConv(id);
            });

            lay->addWidget(textCol, 1);
            lay->addWidget(del);
            const qulonglong id2 = h.id;
            item->onClick = [this, id2] { LoadConv(id2); };
            m_histLayout->addWidget(item);
        }
        m_histLayout->addStretch(1);
        m_lastHistKey = BuildHistKey();
        LayoutHistoryHost();
        QTimer::singleShot(0, this, [this] { LayoutHistoryHost(); });
    }

    static QString HistTimeText(long long t) {
        QDateTime dt = QDateTime::fromSecsSinceEpoch(t);
        const QDateTime now = QDateTime::currentDateTime();
        if (dt.date() == now.date()) return dt.toString(QStringLiteral("HH:mm"));
        if (dt.date().year() == now.date().year()) return dt.toString(QStringLiteral("M月d日"));
        return dt.toString(QStringLiteral("yyyy/M/d"));
    }

    void DeleteConv(qulonglong id) {
        if (!m_sess) return;
        if (m_sess->sending && m_sess->curId == id) {
            ShowToast(QStringLiteral("生成中，先点停止再删除"), true);
            return;
        }
        HistRemove(id);
        m_toolOpen.clear();
        m_turnLogOpen.clear();
        if (m_sess->curId == id) {
            m_sess->msgs.clear();
            m_sess->curId = 0;
            m_forceBuild = true;
            Sync();
        }
        RefreshHistory();
        ShowToast(QStringLiteral("对话已删除"), false);
    }

    void LoadConv(qulonglong id) {
        if (!m_sess || m_sess->sending) return;
        AiConv c;
        if (!HistGet(id, c)) {
            ShowToast(QStringLiteral("历史对话读取失败"), true);
            return;
        }
        if (!m_sess->msgs.empty()) SessSaveConv(m_sess);
        m_sess->msgs = std::move(c.msgs);
        m_sess->curId = c.id;
        m_sess->ckpt.clear();
        m_sess->ckptCovered = 0;
        m_sess->sampleSeen.clear();
        m_atts.clear();
        m_toolOpen.clear();
        m_turnLogOpen.clear();
        RebuildAttRow();
        m_forceBuild = true;
        Sync();
        if (m_historyVisible) RefreshHistory();
    }

    static Jv JStr(const QString& s) {
        Jv v;
        v.t = 3;
        v.str = s.toStdWString();
        return v;
    }
    static Jv JNum(double n) {
        Jv v;
        v.t = 2;
        v.num = n;
        return v;
    }
    static Jv JBool(bool b) {
        Jv v;
        v.t = 1;
        v.b = b;
        return v;
    }
    static void AddJ(Jv& o, const wchar_t* k, Jv v) { o.obj.emplace_back(k, std::move(v)); }
    static Jv MakeCmd(const wchar_t* c) {
        Jv v;
        v.t = 5;
        AddJ(v, L"c", JStr(QString::fromWCharArray(c)));
        return v;
    }
    bool ParseTok(const QString& text, long long* out) const {
        QString t = text.trimmed();
        if (t.isEmpty()) {
            *out = 0;
            return true;
        }
        double mul = 1;
        if (t.endsWith(QLatin1Char('K'), Qt::CaseInsensitive) ||
            t.endsWith(QLatin1Char('k'), Qt::CaseInsensitive)) {
            mul = 1024;
            t.chop(1);
        } else if (t.endsWith(QLatin1Char('M'), Qt::CaseInsensitive) ||
                   t.endsWith(QLatin1Char('m'), Qt::CaseInsensitive)) {
            mul = 1024.0 * 1024.0;
            t.chop(1);
        }
        bool ok = false;
        const double n = t.trimmed().toDouble(&ok);
        if (!ok || n < 0) return false;
        *out = CfgClampTok(n * mul);
        return true;
    }

    void SetCfgTab(int idx) {
        const int tab = idx == 1 ? 1 : 0;
        if (m_cfgStack) m_cfgStack->setCurrentIndex(tab);
        if (m_cfgTabApi) {
            m_cfgTabApi->setChecked(tab == 0);
            m_cfgTabApi->setProperty("selected", tab == 0);
            m_cfgTabApi->style()->unpolish(m_cfgTabApi);
            m_cfgTabApi->style()->polish(m_cfgTabApi);
        }
        if (m_cfgTabAgent) {
            m_cfgTabAgent->setChecked(tab == 1);
            m_cfgTabAgent->setProperty("selected", tab == 1);
            m_cfgTabAgent->style()->unpolish(m_cfgTabAgent);
            m_cfgTabAgent->style()->polish(m_cfgTabAgent);
        }
    }

    void CloseSettings() {
        if (m_cfgPanel) m_cfgPanel->hide();
        if (m_rootLayout && m_cfgSpacer) {
            m_rootLayout->removeItem(m_cfgSpacer);
            delete m_cfgSpacer;
            m_cfgSpacer = nullptr;
        }
        if (m_scroll) m_scroll->setVisible(!m_historyVisible);
        if (m_rootLayout && m_scroll && !m_scrollInLayout) {
            m_rootLayout->insertWidget(2, m_scroll, 1);
            m_scrollInLayout = true;
        }
        if (m_composerWrap) m_composerWrap->setVisible(!m_historyVisible);
        if (m_settingsBtn) m_settingsBtn->setChecked(false);
        ResetDeleteArm();
        UpdatePendBar();
    }

    void OpenSettings() {
        if (m_cfgPanel && m_cfgPanel->isVisible()) {
            CloseSettings();
            return;
        }
        CloseLightbox();
        if (m_historyVisible) {
            m_historyVisible = false;
            if (m_histBtn) m_histBtn->setChecked(false);
            if (m_historySidebar) m_historySidebar->hide();
            if (m_historySnapshot) {
                m_historySnapshot->hide();
                m_historySnapshot->clear();
            }
        }
        RefreshProfileCombo();
        LoadProfileForm();
        FillAgentForm();
        SetCfgTab(0);
        if (m_scroll) m_scroll->setVisible(false);
        if (m_rootLayout && m_scroll && m_scrollInLayout) {
            m_rootLayout->removeWidget(m_scroll);
            m_scrollInLayout = false;
        }
        if (m_rootLayout && !m_cfgSpacer) {
            m_cfgSpacer = new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding);
            m_rootLayout->insertSpacerItem(2, m_cfgSpacer);
        }
        if (m_composerWrap) m_composerWrap->setVisible(true);
        if (m_cfgPanel) {
            m_cfgPanel->show();
            m_cfgPanel->raise();
        }
        if (m_settingsBtn) m_settingsBtn->setChecked(true);
        UpdatePendBar();
    }

    void RefreshProfileCombo() {
        if (!m_profCombo) return;
        QSignalBlocker block(m_profCombo);
        m_profCombo->clear();
        for (const AiProfile& p : g_cfg.profiles) {
            m_profCombo->addItem(QString::fromStdWString(CfgDisplayName(&p)),
                                 QString::fromStdWString(p.id));
        }
        if (m_profCombo->count() == 0) {
            m_profCombo->addItem(QStringLiteral("未配置接口"), QString());
        }
        int idx = 0;
        for (int i = 0; i < m_profCombo->count(); ++i) {
            if (m_profCombo->itemData(i).toString() == QString::fromStdWString(g_cfg.activeId)) {
                idx = i;
                break;
            }
        }
        m_profCombo->setCurrentIndex(idx);
        const bool has = !g_cfg.profiles.empty();
        if (m_profDupBtn) m_profDupBtn->setEnabled(has);
        if (m_profDelBtn) m_profDelBtn->setEnabled(has);
        if (m_profNewBtn) m_profNewBtn->setEnabled(g_cfg.profiles.size() < (size_t)AiProfileMax);
    }

    void LoadProfileForm() {
        const AiProfile* p = CfgActive();
        if (!p) {
            if (m_profName) m_profName->clear();
            if (m_profUrl) m_profUrl->clear();
            if (m_profKey) m_profKey->clear();
            if (m_profModel) m_profModel->clear();
            if (m_profCtx) m_profCtx->clear();
            if (m_profMax) m_profMax->clear();
            if (m_profImg) m_profImg->setChecked(false);
            if (m_profVideo) m_profVideo->setChecked(false);
            if (m_profAudio) m_profAudio->setChecked(false);
            if (m_profReason) m_profReason->setChecked(g_cfg.reasoning);
            return;
        }
        if (m_profName) m_profName->setText(QString::fromStdWString(p->name));
        if (m_profUrl) m_profUrl->setText(QString::fromStdWString(p->baseUrl));
        if (m_profKey) m_profKey->clear();   /* 明文不出宿主：留空 = 保存时保留旧密钥 */
        if (m_profModel) m_profModel->setText(QString::fromStdWString(p->model));
        if (m_profCtx) m_profCtx->setText(p->ctx > 0 ? QString::number(p->ctx) : QString());
        if (m_profMax) m_profMax->setText(p->maxOut > 0 ? QString::number(p->maxOut) : QString());
        if (m_profImg) m_profImg->setChecked(p->img);
        if (m_profVideo) m_profVideo->setChecked(p->video);
        if (m_profAudio) m_profAudio->setChecked(p->audio);
        if (m_profReason) m_profReason->setChecked(g_cfg.reasoning);
    }

    void FillAgentForm() {
        if (m_agentTurns) m_agentTurns->setText(QString::number(g_cfg.maxTurns));
        if (m_agentCtx) m_agentCtx->setText(QString::number(g_cfg.maxCtxMsgs));
        if (m_agentSample) m_agentSample->setText(QString::number(g_cfg.searchSample));
        if (m_agentReadCap) m_agentReadCap->setText(QString::number(g_cfg.readCapKB));
        if (m_agentCmdTo) m_agentCmdTo->setText(QString::number(g_cfg.cmdTimeoutSec));
        if (m_agentHttpTo) m_agentHttpTo->setText(QString::number(g_cfg.httpTimeoutSec));
        if (m_agentInstr) m_agentInstr->setPlainText(QString::fromStdWString(g_cfg.customInstr));
        if (m_agentNotify) m_agentNotify->setChecked(g_cfg.notifyDone);
        if (m_agentCards) m_agentCards->setChecked(g_cfg.toolCardsOpen);
        if (m_agentWeb) m_agentWeb->setChecked(g_cfg.webSearch);
        if (m_agentCompact) m_agentCompact->setChecked(g_cfg.autoCompact);
    }

    void OnProfileSelected() {
        if (!m_profCombo) return;
        const QString id = m_profCombo->currentData().toString();
        if (id.isEmpty()) return;
        Jv msg = MakeCmd(L"profActive");
        AddJ(msg, L"id", JStr(id));
        if (m_sess) WebCommand(m_sess, msg);
        RefreshProfileCombo();
        LoadProfileForm();
        RefreshChrome();
        if (m_sess) Sync();
    }

    void OnProfileNew(bool dup) {
        if (!m_sess) return;
        if (g_cfg.profiles.size() >= (size_t)AiProfileMax) {
            ShowToast(QStringLiteral("最多只能保存 50 个模型"), true);
            return;
        }
        Jv msg = MakeCmd(L"profNew");
        AddJ(msg, L"dup", JBool(dup));
        WebCommand(m_sess, msg);
        RefreshProfileCombo();
        LoadProfileForm();
        RefreshChrome();
        Sync();
    }

    void ResetDeleteArm() {
        m_cfgDelArmed = false;
        if (m_profDelBtn) {
            m_profDelBtn->setText(QStringLiteral("删除"));
            m_profDelBtn->setProperty("armed", false);
            m_profDelBtn->style()->unpolish(m_profDelBtn);
            m_profDelBtn->style()->polish(m_profDelBtn);
        }
        m_cfgDelTimer.stop();
    }

    void OnProfileDelete() {
        if (!m_sess || g_cfg.profiles.empty()) return;
        if (!m_cfgDelArmed) {
            m_cfgDelArmed = true;
            if (m_profDelBtn) {
                m_profDelBtn->setText(QStringLiteral("确认删除"));
                m_profDelBtn->setProperty("armed", true);
                m_profDelBtn->style()->unpolish(m_profDelBtn);
                m_profDelBtn->style()->polish(m_profDelBtn);
            }
            m_cfgDelTimer.start(4000);
            return;
        }
        ResetDeleteArm();
        const AiProfile* p = CfgActive();
        Jv msg = MakeCmd(L"profDel");
        AddJ(msg, L"id", JStr(p ? QString::fromStdWString(p->id) : QString()));
        WebCommand(m_sess, msg);
        RefreshProfileCombo();
        LoadProfileForm();
        RefreshChrome();
        Sync();
    }

    void SaveProfile() {
        if (!m_sess) return;
        const QString url = m_profUrl ? m_profUrl->text().trimmed() : QString();
        const QString model = m_profModel ? m_profModel->text().trimmed() : QString();
        if (url.isEmpty() || model.isEmpty()) {
            ShowToast(QStringLiteral("请先填写接口地址与模型名称"), true);
            return;
        }
        long long ctx = 0, maxOut = 0;
        if (!ParseTok(m_profCtx ? m_profCtx->text() : QString(), &ctx) ||
            !ParseTok(m_profMax ? m_profMax->text() : QString(), &maxOut)) {
            ShowToast(QStringLiteral("上下文长度 / 最大输出请填写数字，可带 K、M"), true);
            return;
        }
        Jv msg = MakeCmd(L"profSave");
        AddJ(msg, L"name", JStr(m_profName ? m_profName->text() : QString()));
        AddJ(msg, L"url", JStr(url));
        AddJ(msg, L"model", JStr(model));
        AddJ(msg, L"key", JStr(m_profKey ? m_profKey->text() : QString()));
        AddJ(msg, L"ctx", JNum((double)ctx));
        AddJ(msg, L"max", JNum((double)maxOut));
        AddJ(msg, L"reasoning", JBool(m_profReason && m_profReason->isChecked()));
        AddJ(msg, L"img", JBool(m_profImg && m_profImg->isChecked()));
        AddJ(msg, L"video", JBool(m_profVideo && m_profVideo->isChecked()));
        AddJ(msg, L"audio", JBool(m_profAudio && m_profAudio->isChecked()));
        WebCommand(m_sess, msg);
        CloseSettings();
        ShowToast(QStringLiteral("接口设置已保存"), false);
        RefreshChrome();
        m_forceBuild = true;
        Sync();
    }

    void TestProfile() {
        if (!m_sess || !m_testBtn) return;
        const QString url = m_profUrl ? m_profUrl->text().trimmed() : QString();
        const QString model = m_profModel ? m_profModel->text().trimmed() : QString();
        if (url.isEmpty() || model.isEmpty()) {
            ShowToast(QStringLiteral("请先填写接口地址与模型名称"), true);
            return;
        }
        m_testBtn->setEnabled(false);
        m_testBtn->setText(QStringLiteral("测试中…"));
        Jv msg = MakeCmd(L"profTest");
        AddJ(msg, L"url", JStr(url));
        AddJ(msg, L"key", JStr(m_profKey ? m_profKey->text() : QString()));
        AddJ(msg, L"model", JStr(model));
        WebCommand(m_sess, msg);
    }

public:
    void OnTestResult(bool ok, const QString& msg) {
        if (m_testBtn) {
            m_testBtn->setEnabled(true);
            m_testBtn->setText(QStringLiteral("测试"));
        }
        ShowToast(msg.isEmpty() ? (ok ? QStringLiteral("测试成功") : QStringLiteral("测试失败")) : msg, !ok);
    }

private:
    void SaveAgent() {
        if (!m_sess) return;
        struct Lim { QLineEdit* e; int lo, hi; };
        const Lim lims[] = {
            {m_agentTurns, 1, AI_AGENT_TURNS_MAX},
            {m_agentCtx, 4, 200},
            {m_agentSample, 3, 50},
            {m_agentReadCap, 4, 512},
            {m_agentCmdTo, 3, 600},
            {m_agentHttpTo, 30, 600},
        };
        for (const Lim& l : lims) {
            bool ok = false;
            const int n = l.e ? l.e->text().trimmed().toInt(&ok) : 0;
            if (!ok || n < l.lo || n > l.hi) {
                ShowToast(QStringLiteral("请按提示范围内的数字填写"), true);
                if (l.e) l.e->setFocus(Qt::OtherFocusReason);
                return;
            }
        }
        Jv msg = MakeCmd(L"agentCfg");
        AddJ(msg, L"maxTurns", JNum(m_agentTurns->text().toInt()));
        AddJ(msg, L"maxCtxMsgs", JNum(m_agentCtx->text().toInt()));
        AddJ(msg, L"searchSample", JNum(m_agentSample->text().toInt()));
        AddJ(msg, L"readCapKB", JNum(m_agentReadCap->text().toInt()));
        AddJ(msg, L"cmdTo", JNum(m_agentCmdTo->text().toInt()));
        AddJ(msg, L"httpTo", JNum(m_agentHttpTo->text().toInt()));
        AddJ(msg, L"instr", JStr(m_agentInstr ? m_agentInstr->toPlainText() : QString()));
        AddJ(msg, L"notify", JBool(m_agentNotify && m_agentNotify->isChecked()));
        AddJ(msg, L"cardsOpen", JBool(m_agentCards && m_agentCards->isChecked()));
        AddJ(msg, L"web", JBool(m_agentWeb && m_agentWeb->isChecked()));
        AddJ(msg, L"acompact", JBool(m_agentCompact && m_agentCompact->isChecked()));
        WebCommand(m_sess, msg);
        CloseSettings();
        ShowToast(QStringLiteral("Agent 设置已保存"), false);
        m_forceBuild = true;
        Sync();
    }

    void RefreshConfigPalette() {
        for (ReasonToggle* t : {m_profImg, m_profVideo, m_profAudio, m_profReason, m_agentNotify,
                                m_agentCards, m_agentWeb, m_agentCompact}) {
            if (t) t->SetPalette(m_pal.secondary, m_pal.accent, m_pal.tertiary, m_pal.bg);
        }
    }

    void UpdateInputPalette() {
        if (!m_input) return;
        QPalette p = m_input->palette();
        p.setColor(QPalette::PlaceholderText, m_pal.tertiary);
        p.setColor(QPalette::Text, m_pal.text);
        m_input->setPalette(p);
    }

    QString BuildHistKey() const {
        QString k = QString::number(g_hist.size());
        if (!g_hist.empty()) {
            k += QLatin1Char('|') + QString::number(g_hist.front().id);
            k += QLatin1Char('|') + QString::number(g_hist.back().id);
        }
        if (m_sess) k += QLatin1Char('|') + QString::number(m_sess->curId) +
                             QLatin1Char('|') + QString::number(m_sess->sending ? 1 : 0);
        return k;
    }

    QString BuildChatKey() const {
        if (!m_sess) return QString();
        QString k = QString::number(m_sess->msgs.size());
        k += QLatin1Char('|') + QString::number(m_sess->pushStamp);
        k += QLatin1Char('|') + QString::number(m_sess->sending ? 1 : 0);
        k += QLatin1Char('|') + QString::number(m_sess->netStatus);
        if (!m_sess->msgs.empty()) {
            const AiMsg& m = m_sess->msgs.back();
            k += QLatin1Char('|') + QString::number(m.text.size());
            k += QLatin1Char('|') + QString::number(m.reason.size());
            k += QLatin1Char('|') + QString::number(m.steps.size());
            if (!m.steps.empty()) k += QLatin1Char('|') + QString::number(m.steps.back().state);
            k += QLatin1Char('|') + QString::number(m.err ? 1 : 0);
        }
        if (m_historyVisible) k += QLatin1Char('|') + BuildHistKey();
        return k;
    }

    /* Windows 路径里的 `/`、`_`、`*` 在 Markdown 里会被当强调/链接语法；
       先把这些字符换成私用区占位，Markdown 渲染后再由 RestorePathChars 还原，
       最后由 LinkifyHtml 变成 file: 链接。只处理路径片段，不动正常 Markdown。 */
    QString ProtectMarkdownPaths(const QString& md) const {
        static const QRegularExpression re(QString::fromUtf8(
            R"((?<![A-Za-z0-9])(?:[A-Za-z]:[\\/]|\\\\)[^\s'"`<>|*/:?]+)"));
        QString out;
        int last = 0;
        auto it = re.globalMatch(md);
        while (it.hasNext()) {
            const auto m = it.next();
            const int start = static_cast<int>(m.capturedStart());
            QString path = m.captured();
            QString enc;
            bool changed = false;
            enc.reserve(path.size());
            for (const QChar ch : path) {
                if (ch == QLatin1Char('_')) { enc += QChar(0xE000); changed = true; }
                else if (ch == QLatin1Char('*')) { enc += QChar(0xE001); changed = true; }
                else if (ch == QLatin1Char('[')) { enc += QChar(0xE002); changed = true; }
                else if (ch == QLatin1Char(']')) { enc += QChar(0xE003); changed = true; }
                else enc += ch;
            }
            if (!changed) continue;
            out += md.mid(last, start - last);
            out += enc;
            last = start + m.captured().size();
        }
        out += md.mid(last);
        return out;
    }

    QString RestorePathChars(QString html) const {
        html.replace(QChar(0xE000), QLatin1Char('_'));
        html.replace(QChar(0xE001), QLatin1Char('*'));
        html.replace(QChar(0xE002), QLatin1Char('['));
        html.replace(QChar(0xE003), QLatin1Char(']'));
        return html;
    }

    QString MdChunk(const QString& md) const {
        if (md.trimmed().isEmpty()) return QString();
        const QTextDocumentFragment frag =
            QTextDocumentFragment::fromMarkdown(ProtectMarkdownPaths(md), QTextDocument::MarkdownDialectGitHub);
        QString h = frag.toHtml();
        const int bodyAt = h.indexOf(QStringLiteral("<body"), 0, Qt::CaseInsensitive);
        const int bodyEnd = h.lastIndexOf(QStringLiteral("</body>"), -1, Qt::CaseInsensitive);
        if (bodyAt >= 0 && bodyEnd > bodyAt) {
            const int bodyOpenEnd = h.indexOf(QLatin1Char('>'), bodyAt);
            if (bodyOpenEnd > bodyAt) h = h.mid(bodyOpenEnd + 1, bodyEnd - bodyOpenEnd - 1);
        }
        h.remove(QStringLiteral("<!--StartFragment-->"));
        h.remove(QStringLiteral("<!--EndFragment-->"));
        return RestorePathChars(h);
    }

    QTextBrowser* MakeHtmlView(const QString& html, int width, bool flat, QWidget* parent) {
        if (html.trimmed().isEmpty()) return nullptr;
        const QString linked = StyleActionLinks(LinkifyHtml(html));
        QTextDocument doc;
        doc.setDocumentMargin(0);
        doc.setDefaultFont(QApplication::font());
        doc.setDefaultStyleSheet(m_mdCss);
        doc.setHtml(linked);
        doc.setTextWidth(width);
        const int h = std::max(16, static_cast<int>(std::ceil(doc.size().height())));
        auto* b = new QTextBrowser(parent);
        b->setObjectName(QStringLiteral("aiBubbleText"));
        b->setFrameShape(QFrame::NoFrame);
        b->setOpenLinks(false);
        b->setOpenExternalLinks(false);
        b->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        b->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        b->setFocusPolicy(Qt::NoFocus);
        b->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
        b->setStyleSheet(QStringLiteral(
            "QTextBrowser{background:transparent;border:0;padding:0;margin:0;"
            "selection-background-color:%1;selection-color:#ffffff;}")
                             .arg(Hex(m_pal.accent)));
        b->document()->setDocumentMargin(0);
        b->document()->setDefaultFont(QApplication::font());
        QString css = m_mdCss;
        if (flat) {
            css += QStringLiteral(" body{color:%1;font-size:12px;line-height:1.68;}"
                                  " p{margin:0 0 5px;} p:last-child{margin-bottom:0;}")
                       .arg(Hex(Mix(m_pal.secondary, m_pal.tertiary, 0.62)));
        }
        b->document()->setDefaultStyleSheet(css);
        b->setHtml(linked);
        b->document()->setTextWidth(width);
        b->setFixedSize(width, h);
        AttachPathBrowser(b);
        return b;
    }

    /* 代码块做成独立卡片：QTextBrowser 会把长代码按字符硬折行，旧前端是 pre + 横向
       滚动，所以这里用 QPlainTextEdit(NoWrap) 单独承载代码，头行保留语言 + 复制。 */
    QWidget* MakeCodeCard(const QString& lang, const QString& code, int width, QWidget* parent) {
        auto* card = new QFrame(parent);
        card->setObjectName(QStringLiteral("aiCodeCard"));
        card->setAttribute(Qt::WA_StyledBackground, true);
        const QString border = Rgba(m_pal.text, 46);
        const QString headBg = Rgba(m_pal.text, 10);
        card->setStyleSheet(QStringLiteral(
            "QFrame#aiCodeCard{background:%1;border:1px solid %2;border-radius:6px;}"
            "QFrame#aiCodeHead{background:%3;border-bottom:1px solid %2;"
            "border-top-left-radius:6px;border-top-right-radius:6px;}"
            "QLabel#aiCodeLang{color:%4;font-family:Consolas,'Cascadia Mono',monospace;"
            "font-size:10px;background:transparent;}"
            "QToolButton#aiCodeCopy{color:%4;background:transparent;border:0;padding:1px 4px;"
            "font-size:10px;}QToolButton#aiCodeCopy:hover{color:%5;background:%6;border-radius:3px;}"
            "QPlainTextEdit{background:%1;color:%7;border:0;"
            "font-family:Consolas,'Cascadia Mono',monospace;font-size:11px;}")
                                .arg(Hex(m_pal.bg), border, headBg, Hex(m_pal.tertiary),
                                     Hex(m_pal.text), Rgba(m_pal.text, 31), Hex(m_pal.text)));
        card->setFixedWidth(width);

        auto* lay = new QVBoxLayout(card);
        lay->setContentsMargins(1, 1, 1, 1);
        lay->setSpacing(0);
        auto* head = new QFrame(card);
        head->setObjectName(QStringLiteral("aiCodeHead"));
        head->setFixedHeight(25);
        auto* hLay = new QHBoxLayout(head);
        hLay->setContentsMargins(8, 0, 6, 0);
        hLay->setSpacing(4);
        auto* langLab = new QLabel(lang.toUpper(), head);
        langLab->setObjectName(QStringLiteral("aiCodeLang"));
        auto* copy = new QToolButton(head);
        copy->setObjectName(QStringLiteral("aiCodeCopy"));
        copy->setText(QStringLiteral("复制"));
        copy->setCursor(Qt::PointingHandCursor);
        copy->setFixedHeight(20);
        hLay->addWidget(langLab);
        hLay->addStretch(1);
        hLay->addWidget(copy);
        lay->addWidget(head);

        auto* edit = new QPlainTextEdit(card);
        edit->setReadOnly(true);
        edit->setFrameShape(QFrame::NoFrame);
        edit->setFocusPolicy(Qt::NoFocus);
        edit->setLineWrapMode(QPlainTextEdit::NoWrap);
        edit->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        edit->document()->setDocumentMargin(8);
        QFont mono(QStringLiteral("Consolas"));
        mono.setStyleHint(QFont::Monospace);
        mono.setPixelSize(11);
        edit->setFont(mono);
        edit->setPlainText(code);
        auto* highlighter = new CodeHighlighter(edit->document(), lang, m_pal.text,
                                                m_pal.tertiary, m_pal.cyan);
        highlighter->setParent(edit);
        highlighter->rehighlight();
        const int lines = std::max(1, static_cast<int>(code.count(QLatin1Char('\n'))) + 1);
        const int lineH = QFontMetrics(mono).lineSpacing();
        const int fullH = lines * lineH + 34;
        const bool tall = fullH > 560;
        edit->setVerticalScrollBarPolicy(tall ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
        const int bodyH = tall ? 560 : fullH;
        edit->setFixedHeight(bodyH);
        lay->addWidget(edit);
        card->setFixedHeight(25 + bodyH + 2);
        connect(copy, &QToolButton::clicked, this, [this, code] {
            QApplication::clipboard()->setText(code);
            ShowToast(QStringLiteral("代码已复制"), false);
        });
        return card;
    }

    /* Markdown 正文按围栏切成「文本段 + 代码卡片」：文本仍走 QTextBrowser，
       代码走 NoWrap 的独立编辑区，避免长行被硬折成多截。 */
    QFrame* MakeMarkdownBubble(const std::wstring& w, int maxW, bool err, QWidget* parent,
                               bool flat = false) {
        const QString md = Qs(w);
        const int contentW = std::max(36, flat ? maxW - 20 : maxW - 24);
        auto* frame = new QFrame(parent);
        frame->setObjectName(QStringLiteral("aiBubble"));
        frame->setAttribute(Qt::WA_StyledBackground, true);
        const QColor bg = err ? Mix(m_pal.pink, m_pal.raised, 0.12) : m_pal.raised;
        const QColor border = err ? QColor(m_pal.pink.red(), m_pal.pink.green(), m_pal.pink.blue(), 107)
                                  : QColor(m_pal.text.red(), m_pal.text.green(), m_pal.text.blue(), 30);
        if (flat) {
            frame->setStyleSheet(QStringLiteral(
                "QFrame#aiBubble{background:transparent;border:0;border-radius:0;}"));
        } else {
            frame->setStyleSheet(QStringLiteral(
                "QFrame#aiBubble{background:%1;border:1px solid %2;border-radius:8px;}")
                                     .arg(Hex(bg), Rgba(border)));
        }
        auto* lay = new QVBoxLayout(frame);
        lay->setContentsMargins(flat ? 10 : 12, flat ? 7 : 9, flat ? 10 : 12, flat ? 7 : 9);
        lay->setSpacing(6);
        int count = 0;
        int extraH = 0;
        auto add = [&](QWidget* child) {
            if (!child) return;
            lay->addWidget(child);
            ++count;
        };
        auto hasVisibleText = [](QString s) {
            s.remove(QRegularExpression(QStringLiteral("<[^>]+>")));
            return !QTextDocumentFragment::fromHtml(s).toPlainText().trimmed().isEmpty();
        };
        auto addHtml = [&](const QString& html) {
            static const QRegularExpression chipRe(
                QStringLiteral(R"RE(<a\s+[^>]*href="(xjs://search[^"]*)"[^>]*>(.*?)</a>)RE"),
                QRegularExpression::CaseInsensitiveOption |
                    QRegularExpression::DotMatchesEverythingOption);
            int last = 0;
            auto it = chipRe.globalMatch(html);
            while (it.hasNext()) {
                const auto m = it.next();
                const QString before = html.mid(last, m.capturedStart() - last);
                if (hasVisibleText(before)) add(MakeHtmlView(before, contentW, flat, frame));
                QString label = m.captured(2);
                label.remove(QRegularExpression(QStringLiteral("<[^>]+>")));
                add(MakeSearchChip(m.captured(1), label.trimmed(), contentW, frame));
                last = m.capturedEnd();
            }
            const QString tail = html.mid(last);
            if (hasVisibleText(tail)) add(MakeHtmlView(tail, contentW, flat, frame));
        };

        int pos = 0;
        while (pos <= md.size()) {
            int fence = md.indexOf(QStringLiteral("```"), pos);
            while (fence >= 0 && fence > 0 && md.at(fence - 1) != QLatin1Char('\n'))
                fence = md.indexOf(QStringLiteral("```"), fence + 3);
            if (fence < 0) {
                const QString tail = md.mid(pos);
                if (!tail.trimmed().isEmpty()) addHtml(MdChunk(tail));
                break;
            }
            const QString before = md.mid(pos, fence - pos);
            if (!before.trimmed().isEmpty()) addHtml(MdChunk(before));
            const int lineEnd = md.indexOf(QLatin1Char('\n'), fence);
            if (lineEnd < 0) {
                const QString tail = md.mid(fence);
                addHtml(MdChunk(tail));
                break;
            }
            const QString info = md.mid(fence + 3, lineEnd - fence - 3).trimmed();
            const int codeStart = lineEnd + 1;
            const int close = md.indexOf(QStringLiteral("\n```"), codeStart);
            if (close < 0) {
                const QString tail = md.mid(fence);
                addHtml(MdChunk(tail));
                break;
            }
            add(MakeCodeCard(info, md.mid(codeStart, close - codeStart), contentW, frame));
            pos = close + 4;
            if (pos < md.size() && md.at(pos) == QLatin1Char('\n')) ++pos;
        }

        for (int i = 0; i < count; ++i) {
            if (QWidget* child = lay->itemAt(i)->widget()) {
                extraH += child->height();
                if (i) extraH += 6;
            }
        }
        frame->setFixedSize(contentW + (flat ? 20 : 24),
                            extraH + (flat ? 14 : 18));
        return frame;
    }

    QFrame* MakeBubble(const QString& html, int maxW, bool user, bool err, QWidget* parent,
                       bool flat = false) {
        const QString linked = StyleActionLinks(LinkifyHtml(html));
        QTextDocument doc;
        doc.setDocumentMargin(0);
        doc.setDefaultFont(QApplication::font());
        doc.setDefaultStyleSheet(m_mdCss);
        doc.setHtml(linked);
        qreal ideal = doc.idealWidth();
        if (ideal < 20) ideal = 40;
        int innerW;
        if (flat)
            innerW = std::max(36, maxW - 20);
        else if (!user && doc.toPlainText().trimmed().size() > 30)
            innerW = maxW - 24;   /* 长回答按容器宽排版，表格/代码不缩成小方块 */
        else
            innerW = static_cast<int>(std::ceil(std::min<qreal>(ideal + 2, maxW - 24)));
        innerW = std::max(innerW, 36);
        doc.setTextWidth(innerW);
        int textH = static_cast<int>(std::ceil(doc.size().height()));
        textH = std::max(textH, 16);

        auto* frame = new QFrame(parent);
        frame->setObjectName(QStringLiteral("aiBubble"));
        frame->setAttribute(Qt::WA_StyledBackground, true);
        const QColor bg = user ? Mix(m_pal.userAccent, m_pal.raised, 0.18)
                               : (err ? Mix(m_pal.pink, m_pal.raised, 0.12) : m_pal.raised);
        const QColor border = user ? QColor(m_pal.userAccent.red(), m_pal.userAccent.green(),
                                            m_pal.userAccent.blue(), 87)
                                   : (err ? QColor(m_pal.pink.red(), m_pal.pink.green(),
                                                   m_pal.pink.blue(), 107)
                                          : QColor(m_pal.text.red(), m_pal.text.green(),
                                                   m_pal.text.blue(), 30));
        if (flat) {
            frame->setStyleSheet(QStringLiteral(
                "QFrame#aiBubble{background:transparent;border:0;border-radius:0;}"
                "QTextBrowser{background:transparent;border:0;padding:0;margin:0;"
                "selection-background-color:%1;selection-color:#ffffff;}")
                                     .arg(Hex(m_pal.accent)));
        } else {
            frame->setStyleSheet(QStringLiteral(
                "QFrame#aiBubble{background:%1;border:1px solid %2;border-radius:8px;}"
                "QTextBrowser{background:transparent;border:0;padding:0;margin:0;"
                "selection-background-color:%3;selection-color:#ffffff;}")
                                     .arg(Hex(bg), Rgba(border), Hex(m_pal.accent)));
        }
        frame->setFixedSize(flat ? innerW + 20 : innerW + 24, flat ? textH + 14 : textH + 18);

        auto* lay = new QVBoxLayout(frame);
        lay->setContentsMargins(flat ? 10 : 12, flat ? 7 : 9, flat ? 10 : 12, flat ? 7 : 9);
        lay->setSpacing(0);
        auto* b = new QTextBrowser(frame);
        b->setObjectName(QStringLiteral("aiBubbleText"));
        b->setFrameShape(QFrame::NoFrame);
        b->setOpenLinks(false);
        b->setOpenExternalLinks(false);
        b->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        b->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        b->setFocusPolicy(Qt::NoFocus);
        b->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
        b->setStyleSheet(QStringLiteral(
            "QTextBrowser{background:transparent;border:0;padding:0;margin:0;"
            "selection-background-color:%1;selection-color:#ffffff;}")
                             .arg(Hex(m_pal.accent)));
        b->document()->setDocumentMargin(0);
        b->document()->setDefaultFont(QApplication::font());
        QString css = m_mdCss;
        if (flat) {
            css += QStringLiteral(" body{color:%1;font-size:12px;line-height:1.68;}"
                                  " p{margin:0 0 5px;} p:last-child{margin-bottom:0;}")
                       .arg(Hex(Mix(m_pal.secondary, m_pal.tertiary, 0.62)));
        }
        b->document()->setDefaultStyleSheet(css);
        b->setHtml(linked);
        b->document()->setTextWidth(innerW);
        b->setFixedSize(innerW, textH);
        AttachPathBrowser(b);
        lay->addWidget(b);
        return frame;
    }

    QWidget* MakeAttachmentView(const AiAttach& a, int maxW, QWidget* parent) {
        if (a.kind == 0) {
            const int boxW = std::min(240, std::max(80, maxW));
            const QPixmap pm = RoundedPixmap(PixmapFromDataUrl(a.dataUrl),
                                             QSize(boxW, 180), false, 6);
            if (!pm.isNull()) {
                auto* img = new ClickableLabel(parent);
                img->setPixmap(pm);
                img->setFixedSize(pm.size());
                img->setStyleSheet(QStringLiteral("background:%1;border:1px solid %2;border-radius:6px;")
                                       .arg(Rgba(m_pal.text, 18), Rgba(m_pal.text, 46)));
                img->setToolTip(AttDisplayName(a));
                img->setCursor(Qt::PointingHandCursor);
                const AiAttach copy = a;
                img->onClick = [this, copy] { OpenLightbox(copy); };
                return img;
            }
        }
        auto* chip = new QFrame(parent);
        chip->setMaximumWidth(std::max(80, maxW));
        chip->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        chip->setStyleSheet(QStringLiteral(
            "QFrame{background:%1;border:1px solid %2;border-radius:6px;}"
            "QLabel{background:transparent;}")
                                .arg(Rgba(m_pal.text, 13), Rgba(m_pal.text, 46)));
        auto* lay = new QHBoxLayout(chip);
        lay->setContentsMargins(9, 4, 9, 4);
        lay->setSpacing(5);
        auto* icon = new QLabel(chip);
        icon->setText(a.kind == 0 ? kGlyphFile : (a.kind == 1 ? kGlyphVideo : kGlyphAudio));
        icon->setFont(IconFont(12));
        icon->setStyleSheet(QStringLiteral("color:%1;background:transparent;").arg(Hex(m_pal.tertiary)));
        auto* name = new QLabel(AttDisplayName(a), chip);
        name->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                .arg(Hex(m_pal.text)));
        name->setMaximumWidth(std::max(60, maxW - 60));
        name->setText(name->fontMetrics().elidedText(AttDisplayName(a), Qt::ElideRight,
                                                     name->maximumWidth()));
        auto* size = new QLabel(AttSizeText(AttDataUrlBytes(a)), chip);
        size->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:10px;")
                                .arg(Hex(m_pal.tertiary)));
        lay->addWidget(icon);
        lay->addWidget(name);
        lay->addWidget(size);
        return chip;
    }

    QWidget* MakeUserRow(AiMsg& m, size_t mi, int maxW) {
        auto* row = new QWidget(m_thread);
        row->setObjectName(QStringLiteral("aiUserRow"));
        row->installEventFilter(this);
        auto* lay = new QHBoxLayout(row);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(10);
        lay->addStretch(1);

        auto* del = new QToolButton(row);
        del->setObjectName(QStringLiteral("aiUserDel"));
        del->setText(QStringLiteral("\uE74D"));
        del->setFont(IconFont(12));
        del->setFixedSize(22, 22);
        del->setCursor(Qt::PointingHandCursor);
        del->setToolTip(QStringLiteral("删除此条问答 (含回复; 需二次确认)"));
        del->hide();
        const QString delBase = QStringLiteral(
            "QToolButton#aiUserDel{background:transparent;border:0;border-radius:5px;color:%1;"
            "font-size:12px;padding:0;}"
            "QToolButton#aiUserDel:hover{background:%2;color:%3;}")
            .arg(Hex(m_pal.tertiary), Rgba(m_pal.text, 38), Hex(m_pal.text));
        del->setStyleSheet(delBase);
        QTimer* disarmTimer = new QTimer(del);
        disarmTimer->setSingleShot(true);
        connect(disarmTimer, &QTimer::timeout, del, [del, delBase] {
            del->setProperty("armed", false);
            del->setText(QStringLiteral("\uE74D"));
            del->setFont(IconFont(12));
            del->setFixedSize(22, 22);
            del->setStyleSheet(delBase);
        });
        connect(del, &QToolButton::clicked, this, [this, del, mi, disarmTimer] {
            if (!m_sess) return;
            if (m_sess->sending) {
                ShowToast(QStringLiteral("回答进行中，请先停止或等完成后再删除"), true);
                return;
            }
            if (!del->property("armed").toBool()) {
                del->setProperty("armed", true);
                del->setText(QStringLiteral("确认删除"));
                QFont df = QApplication::font();
                df.setPixelSize(11);
                df.setWeight(QFont::DemiBold);
                del->setFont(df);
                del->setFixedSize(64, 22);
                del->setStyleSheet(QStringLiteral(
                    "QToolButton#aiUserDel{background:%1;border:0;border-radius:5px;color:%2;"
                    "font-size:11px;font-weight:600;padding:0;}")
                    .arg(Rgba(m_pal.pink, 36), Hex(m_pal.pink)));
                disarmTimer->start(4000);
                return;
            }
            SendDelturn(static_cast<int>(mi));
        });

        auto* col = new QWidget(row);
        auto* colLay = new QVBoxLayout(col);
        colLay->setContentsMargins(0, 0, 0, 0);
        colLay->setSpacing(6);
        if (!m.text.empty()) {
            auto* bubble = MakeBubble(TextBlock(m.text), maxW, true, m.err, col);
            colLay->addWidget(bubble);
        }
        for (const AiAttach& a : m.atts)
            colLay->addWidget(MakeAttachmentView(a, maxW, col));
        col->setMaximumWidth(maxW);
        lay->addWidget(del, 0, Qt::AlignVCenter);
        lay->addWidget(col);
        auto* avatar = new AvatarDot(QStringLiteral("\uE77B"), false,
                                     QColor(m_pal.text.red(), m_pal.text.green(), m_pal.text.blue(), 31),
                                     m_pal.secondary, row);
        lay->addWidget(avatar, 0, Qt::AlignTop);
        return row;
    }

    QFrame* MakeReasoningCard(AiMsg& m, int maxW, QWidget* parent = nullptr, bool flat = false) {
        auto* card = new ClickableFrame(parent ? parent : m_thread);
        card->setObjectName(QStringLiteral("aiReasonCard"));
        card->setMaximumWidth(maxW);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        card->setAttribute(Qt::WA_StyledBackground, true);
        if (flat) {
            card->setStyleSheet(QStringLiteral(
                "QFrame#aiReasonCard{background:transparent;border:0;border-radius:0;}"
                "QLabel{background:transparent;}"));
        } else {
            card->setStyleSheet(QStringLiteral(
                "QFrame#aiReasonCard{background:%1;border:1px solid %2;border-radius:8px;}"
                "QLabel{background:transparent;}")
                                    .arg(Rgba(m_pal.text, 8), Rgba(m_pal.text, 46)));
        }
        auto* lay = new QVBoxLayout(card);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(0);

        const bool thinking = m_sess && m_sess->sending && m.text.empty();
        auto* head = new ClickableFrame(card);
        head->setCursor(Qt::PointingHandCursor);
        auto* hLay = new QHBoxLayout(head);
        hLay->setContentsMargins(10, 6, 10, 6);
        hLay->setSpacing(6);
        auto* ic = new QLabel(QStringLiteral("\uE9D9"), head);
        ic->setFont(IconFont(11));
        ic->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                              .arg(Hex(Mix(m_pal.secondary, m_pal.tertiary, 0.62))));
        ic->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto* label = new QLabel(thinking ? QStringLiteral("正在深度思考…")
                                          : QStringLiteral("已深度思考（推理过程）"), head);
        label->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                 .arg(Hex(Mix(m_pal.secondary, m_pal.tertiary, 0.62))));
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto* arr = new QLabel(QStringLiteral("\uE76C"), head);
        arr->setFont(IconFont(9));
        arr->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:9px;")
                               .arg(Hex(m_pal.tertiary)));
        arr->setAttribute(Qt::WA_TransparentForMouseEvents);
        hLay->addWidget(ic);
        hLay->addWidget(label, 1);
        hLay->addWidget(arr);
        lay->addWidget(head);

        auto* body = new QLabel(card);
        body->setTextFormat(Qt::RichText);
        body->setText(QStringLiteral("<div style=\"color:%1;font-size:12px;line-height:1.65\">%2</div>")
                          .arg(Hex(Mix(m_pal.secondary, m_pal.tertiary, 0.62)), TextBlock(m.reason)));
        body->setWordWrap(true);
        body->setMinimumWidth(0);
        body->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        body->setTextInteractionFlags(Qt::TextSelectableByMouse);
        body->setContentsMargins(10, 2, 10, 8);
        body->setStyleSheet(QStringLiteral("background:transparent;"));
        lay->addWidget(body);
        bool open = m.reasonOpen;
        if (!open && m_sess && m_sess->sending && m.text.empty()) open = true;
        body->setVisible(open);
        arr->setText(open ? QStringLiteral("\uE70D") : QStringLiteral("\uE76C"));
        card->onClick = [this, &m, body, arr, card] {
            m.reasonOpen = !body->isVisible();
            body->setVisible(m.reasonOpen);
            arr->setText(m.reasonOpen ? QStringLiteral("\uE70D") : QStringLiteral("\uE76C"));
            card->updateGeometry();
        };
        head->onClick = card->onClick;
        return card;
    }

    QFrame* MakeStepCard(AiToolStep& st, int maxW, QWidget* parent, size_t mi, size_t si,
                         bool flat = false) {
        auto* card = new QFrame(parent);
        card->setObjectName(QStringLiteral("aiStepCard"));
        card->setAttribute(Qt::WA_StyledBackground, true);
        card->setMaximumWidth(maxW);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        const bool failed = st.state == 3;
        if (flat) {
            card->setStyleSheet(QStringLiteral(
                "QFrame#aiStepCard{background:transparent;border:0;border-radius:0;}"
                "QLabel{background:transparent;}"));
        } else {
            card->setStyleSheet(QStringLiteral(
                "QFrame#aiStepCard{background:%1;border:1px solid %2;border-radius:5px;}"
                "QLabel{background:transparent;}")
                                    .arg(Hex(Mix(m_pal.text, m_pal.bg, 0.05)),
                                         failed ? Rgba(m_pal.pink, 97) : Rgba(m_pal.text, 46)));
        }
        auto* lay = new QVBoxLayout(card);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(0);

        auto* head = new ClickableFrame(card);
        head->setCursor(Qt::PointingHandCursor);
        auto* hLay = new QHBoxLayout(head);
        hLay->setContentsMargins(flat ? 10 : 8, 5, flat ? 10 : 8, 5);
        hLay->setSpacing(6);

        const QString name = QString::fromStdWString(st.name.empty() ? L"工具" : st.name);
        auto* badge = new QLabel(name, head);
        badge->setStyleSheet(QStringLiteral(
            "color:%1;background:%2;border-radius:3px;padding:0 5px;font-size:10px;")
                                 .arg(Hex(Mix(m_pal.accent, m_pal.text, 0.8)),
                                      Rgba(m_pal.accent, 41)));
        badge->setAttribute(Qt::WA_TransparentForMouseEvents);
        QString cmd = QString::fromStdWString(!st.argz.empty() ? st.argz : st.query);
        if (cmd.isEmpty()) cmd = QString::fromStdString(st.arg);
        cmd.replace(QLatin1Char('\n'), QLatin1Char(' '));
        const QFontMetrics fm(head->font());
        auto* cmdLab = new QLabel(fm.elidedText(cmd, Qt::ElideRight, std::max(40, maxW - 120)), head);
        cmdLab->setStyleSheet(QStringLiteral("color:%1;background:transparent;"
                                             "font-family:Consolas,'Cascadia Mono';font-size:11px;")
                                  .arg(Hex(m_pal.secondary)));
        cmdLab->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto* state = new QLabel(StateText(st.state), head);
        const QColor stColor = failed ? m_pal.pink
                                      : (st.state == 4 ? m_pal.amber
                                                       : (st.state == 2 ? m_pal.tertiary
                                                                        : m_pal.secondary));
        state->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:10px;")
                                 .arg(Hex(stColor)));
        state->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto* arr = new QLabel(QStringLiteral("\uE70D"), head);
        arr->setFont(IconFont(10));
        arr->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:10px;")
                               .arg(Hex(m_pal.tertiary)));
        arr->setAttribute(Qt::WA_TransparentForMouseEvents);
        hLay->addWidget(badge);
        hLay->addWidget(cmdLab, 1);
        hLay->addWidget(state);
        hLay->addWidget(arr);
        lay->addWidget(head);

        auto* body = new QWidget(card);
        auto* bLay = new QVBoxLayout(body);
        bLay->setContentsMargins(8, 6, 8, 6);
        bLay->setSpacing(3);
        auto addLine = [&](const QString& text, const QColor& color) {
            if (text.isEmpty()) return;
            auto* lab = new QLabel(text, body);
            lab->setWordWrap(true);
            lab->setTextInteractionFlags(Qt::TextSelectableByMouse);
            lab->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;"
                                              "line-height:1.5;").arg(Hex(color)));
            bLay->addWidget(lab);
        };
        if (!st.query.empty()) addLine(QStringLiteral("查询：") + Qs(st.query), m_pal.secondary);
        if (!st.argz.empty()) addLine(Qs(st.argz), m_pal.secondary);
        else if (!st.arg.empty()) addLine(QString::fromStdString(st.arg), m_pal.secondary);
        if (st.count >= 0)
            addLine(QStringLiteral("命中 %1 项").arg(st.count), m_pal.tertiary);
        if (st.elapsedMs >= 0)
            addLine(QStringLiteral("耗时 %1 ms").arg(st.elapsedMs), m_pal.tertiary);
        if (!st.err.empty()) addLine(Qs(st.err), m_pal.pink);
        if (!st.top.empty()) {
            auto* samplesBox = new QWidget(body);
            auto* sv = new QVBoxLayout(samplesBox);
            sv->setContentsMargins(0, 2, 0, 0);
            sv->setSpacing(2);
            for (size_t i = 0; i < st.top.size() && i < 5; ++i)
                sv->addWidget(MakePathLabel(QString::fromStdWString(st.top[i]), samplesBox));
            if (st.top.size() > 5) {
                auto* more = new QLabel(QStringLiteral("…"), samplesBox);
                more->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                        .arg(Hex(m_pal.tertiary)));
                sv->addWidget(more);
            }
            bLay->addWidget(samplesBox);
        }
        if (!st.chg.empty()) {
            auto* box = new QWidget(body);
            auto* vl = new QVBoxLayout(box);
            vl->setContentsMargins(0, 4, 0, 0);
            vl->setSpacing(2);
            auto* title = new QLabel(QStringLiteral("文件操作 %1 项").arg(st.chg.size()), box);
            title->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;"
                                                "font-weight:600;").arg(Hex(m_pal.secondary)));
            vl->addWidget(title);
            static const char* kAct[5] = {"复制", "移动", "重命名", "删除", "新建目录"};
            for (const AiFileChange& c : st.chg) {
                const QString act = QString::fromUtf8(kAct[std::clamp(c.act, 0, 4)]);
                QString html = QStringLiteral("<span style=\"color:%1\">%2</span>  ")
                                   .arg(Hex(c.ok ? m_pal.secondary : m_pal.pink), Esc(act));
                if (!c.from.empty()) html += PathAnchor(QString::fromStdWString(c.from));
                if (!c.to.empty())
                    html += QStringLiteral(" <span style=\"color:%1\">→</span> ")
                                .arg(Hex(m_pal.tertiary)) +
                            PathAnchor(QString::fromStdWString(c.to));
                if (!c.ok && !c.err.empty())
                    html += QStringLiteral("  <span style=\"color:%1\">· %2</span>")
                                .arg(Hex(m_pal.pink), Esc(QString::fromStdWString(c.err)));
                auto* lab = new QLabel(html, box);
                lab->setTextFormat(Qt::RichText);
                lab->setWordWrap(true);
                lab->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
                lab->setStyleSheet(QStringLiteral("background:transparent;font-size:11px;line-height:1.5;"));
                connect(lab, &QLabel::linkActivated, this,
                        [this](const QString& href) { OpenPathHref(href); });
                vl->addWidget(lab);
            }
            bLay->addWidget(box);
        }
        if (!st.wrote.empty()) {
            auto* box = new QWidget(body);
            auto* vl = new QVBoxLayout(box);
            vl->setContentsMargins(0, 4, 0, 0);
            vl->setSpacing(2);
            auto* title = new QLabel(QStringLiteral("已写出文件 %1 个").arg(st.wrote.size()), box);
            title->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;"
                                                "font-weight:600;").arg(Hex(m_pal.emerald)));
            vl->addWidget(title);
            for (const std::wstring& p : st.wrote)
                vl->addWidget(MakePathLabel(QString::fromStdWString(p), box));
            bLay->addWidget(box);
        }

        const bool actionAsk = st.state == 4;
        if (actionAsk) {
            auto* row = new QWidget(body);
            auto* h = new QHBoxLayout(row);
            h->setContentsMargins(0, 4, 0, 0);
            h->setSpacing(6);
            h->addStretch(1);
            const bool pend = st.kind == 11 || st.kind == 13;
            auto* allow = MakeCardBtn(row, pend ? QStringLiteral("允许一次")
                                                : QStringLiteral("允许并继续"), true);
            auto* deny = MakeCardBtn(row, pend ? QStringLiteral("拒绝")
                                               : QStringLiteral("保持拒绝"), false);
            if (pend) {
                connect(allow, &QPushButton::clicked, this, [this] { SendPanelCmd(L"eallow"); });
                connect(deny, &QPushButton::clicked, this, [this] { SendPanelCmd(L"edeny"); });
            } else {
                connect(allow, &QPushButton::clicked, this, [this] { SendPanelCmd(L"pallow"); });
                connect(deny, &QPushButton::clicked, this, [this] { SendPanelCmd(L"pdeny"); });
            }
            h->addWidget(allow);
            h->addWidget(deny);
            bLay->addWidget(row);
        } else if (!st.adj.items.empty()) {
            auto* box = new QFrame(body);
            box->setStyleSheet(QStringLiteral(
                "QFrame{background:%1;border:1px solid %2;border-radius:5px;}"
                "QLabel{background:transparent;}")
                                    .arg(Rgba(m_pal.amber, 20), Rgba(m_pal.amber, 90)));
            auto* vl = new QVBoxLayout(box);
            vl->setContentsMargins(7, 5, 7, 6);
            vl->setSpacing(4);
            auto* title = new QLabel(QStringLiteral("待应用调整"), box);
            title->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;"
                                                "font-weight:600;").arg(Hex(m_pal.amber)));
            vl->addWidget(title);
            for (size_t k = 0; k < st.adj.items.size(); ++k) {
                const AiAdjustItem& it = st.adj.items[k];
                auto* row = new QWidget(box);
                auto* h = new QHBoxLayout(row);
                h->setContentsMargins(0, 0, 0, 0);
                h->setSpacing(5);
                QString line = QString::fromStdWString(it.key);
                const QString val = QString::fromStdWString(it.val);
                if (!val.isEmpty()) line += QStringLiteral(" → ") + val;
                auto* lab = new QLabel(line, row);
                lab->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
                lab->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                       .arg(Hex(m_pal.secondary)));
                h->addWidget(lab, 1);
                if (it.state == 0) {
                    auto* apply = MakeCardBtn(row, QStringLiteral("应用"), true);
                    auto* ignore = MakeCardBtn(row, QStringLiteral("忽略"), false);
                    connect(apply, &QPushButton::clicked, this,
                            [this, mi, si, k] { SendAdjCmd(mi, si, static_cast<int>(k), L"apply"); });
                    connect(ignore, &QPushButton::clicked, this,
                            [this, mi, si, k] { SendAdjCmd(mi, si, static_cast<int>(k), L"ignore"); });
                    h->addWidget(apply);
                    h->addWidget(ignore);
                } else {
                    const QString stateText = it.state == 1 ? QStringLiteral("已应用")
                                             : it.state == 2 ? QStringLiteral("已忽略")
                                                             : QStringLiteral("失败");
                    auto* stateLab = new QLabel(stateText, row);
                    stateLab->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:10px;")
                                             .arg(Hex(it.state == 3 ? m_pal.pink : m_pal.tertiary)));
                    h->addWidget(stateLab);
                }
                vl->addWidget(row);
            }
            if (st.adj.items.size() > 1) {
                auto* row = new QWidget(box);
                auto* h = new QHBoxLayout(row);
                h->setContentsMargins(0, 2, 0, 0);
                h->setSpacing(6);
                h->addStretch(1);
                auto* allApply = MakeCardBtn(row, QStringLiteral("全部应用"), true);
                auto* allIgnore = MakeCardBtn(row, QStringLiteral("全部忽略"), false);
                connect(allApply, &QPushButton::clicked, this,
                        [this, mi, si] { SendAdjCmd(mi, si, -1, L"applyAll"); });
                connect(allIgnore, &QPushButton::clicked, this,
                        [this, mi, si] { SendAdjCmd(mi, si, -1, L"ignoreAll"); });
                h->addWidget(allApply);
                h->addWidget(allIgnore);
                vl->addWidget(row);
            }
            bLay->addWidget(box);
        }
        if (bLay->count() == 0) {
            auto* none = new QLabel(QStringLiteral("无更多详情"), body);
            none->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                    .arg(Hex(m_pal.tertiary)));
            bLay->addWidget(none);
        }
        const bool mustOpen = actionAsk || !st.adj.items.empty();
        body->setVisible(st.open || g_cfg.toolCardsOpen || mustOpen);
        arr->setText(body->isVisible() ? QStringLiteral("\uE70E") : QStringLiteral("\uE70D"));
        lay->addWidget(body);
        head->onClick = [&st, body, arr, card] {
            st.open = !body->isVisible();
            body->setVisible(st.open);
            arr->setText(st.open ? QStringLiteral("\uE70E") : QStringLiteral("\uE70D"));
            card->updateGeometry();
        };
        return card;
    }

    QWidget* MakeToolGroup(const std::vector<size_t>& mids, int maxW, QWidget* parent,
                           bool flat = false) {
        /* 一次工具组 = 一轮里连续的 role==2 消息。宿主按 step 逐条建消息，
           所以 ≥2 条就是「多次工具调用」，与旧前端的整组折叠口径对齐。 */
        size_t total = 0;
        for (size_t mid : mids)
            if (mid < m_sess->msgs.size()) total += m_sess->msgs[mid].steps.size();
        if (total == 0) return new QWidget(parent);
        if (total == 1) {
            for (size_t mid : mids) {
                if (mid >= m_sess->msgs.size() || m_sess->msgs[mid].steps.empty()) continue;
                auto* col = new QWidget(parent);
                auto* lay = new QVBoxLayout(col);
                lay->setContentsMargins(0, 0, 0, 0);
                lay->addWidget(MakeStepCard(m_sess->msgs[mid].steps[0], maxW, col, mid, 0, flat));
                col->setMaximumWidth(maxW);
                return col;
            }
        }
        auto* group = new ClickableFrame(parent);
        group->setObjectName(QStringLiteral("aiToolGroup"));
        group->setAttribute(Qt::WA_StyledBackground, true);
        group->setMaximumWidth(maxW);
        group->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        if (flat) {
            group->setStyleSheet(QStringLiteral(
                "QFrame#aiToolGroup{background:transparent;border:0;border-radius:0;}"
                "QLabel{background:transparent;}"));
        } else {
            group->setStyleSheet(QStringLiteral(
                "QFrame#aiToolGroup{background:%1;border:1px solid %2;border-radius:5px;}"
                "QLabel{background:transparent;}")
                                     .arg(Hex(Mix(m_pal.text, m_pal.bg, 0.03)),
                                          Rgba(m_pal.text, 46)));
        }
        auto* lay = new QVBoxLayout(group);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(0);

        auto* head = new ClickableFrame(group);
        head->setCursor(Qt::PointingHandCursor);
        auto* hLay = new QHBoxLayout(head);
        hLay->setContentsMargins(flat ? 10 : 8, 6, flat ? 10 : 8, 6);
        hLay->setSpacing(6);
        auto* label = new QLabel(QStringLiteral("工具调用 · %1 次").arg(total), head);
        label->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;"
                                            "font-weight:600;").arg(Hex(m_pal.secondary)));
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        int running = 0, failed = 0, ask = 0, done = 0, waitAdj = 0;
        bool mustOpen = false;
        for (size_t mid : mids) {
            if (mid >= m_sess->msgs.size()) continue;
            for (const AiToolStep& s : m_sess->msgs[mid].steps) {
                if (s.state == 0 || s.state == 1) ++running;
                else if (s.state == 3) ++failed;
                else if (s.state == 4) ++ask;
                else ++done;
                if (!s.adj.items.empty()) ++waitAdj;
                if (s.state == 4 || !s.adj.items.empty()) mustOpen = true;
            }
        }
        QString sumText;
        if (waitAdj) sumText = QStringLiteral("待应用 × %1").arg(waitAdj);
        else if (ask) sumText = QStringLiteral("等待确认 × %1").arg(ask);
        else if (running) sumText = QStringLiteral("执行中… × %1").arg(running);
        else if (failed)
            sumText = QStringLiteral("%1 次失败%2").arg(failed)
                          .arg(done ? QStringLiteral(" · 完成 %1").arg(done) : QString());
        else sumText = QStringLiteral("完成 %1 次").arg(done);
        auto* sum = new QLabel(sumText, head);
        sum->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:10px;")
                               .arg(Hex((failed || ask || waitAdj) ? m_pal.pink : m_pal.tertiary)));
        sum->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto* arr = new QLabel(QStringLiteral("\uE70D"), head);
        arr->setFont(IconFont(10));
        arr->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:10px;")
                               .arg(Hex(m_pal.tertiary)));
        arr->setAttribute(Qt::WA_TransparentForMouseEvents);
        hLay->addWidget(label);
        hLay->addStretch(1);
        hLay->addWidget(sum);
        hLay->addWidget(arr);
        lay->addWidget(head);

        auto* body = new QWidget(group);
        auto* bLay = new QVBoxLayout(body);
        bLay->setContentsMargins(flat ? 0 : 6, flat ? 0 : 6, flat ? 0 : 6, flat ? 0 : 6);
        bLay->setSpacing(6);
        for (size_t mid : mids) {
            if (mid >= m_sess->msgs.size()) continue;
            AiMsg& mm = m_sess->msgs[mid];
            for (size_t k = 0; k < mm.steps.size(); ++k)
                bLay->addWidget(MakeStepCard(mm.steps[k], maxW - 12, body, mid, k, flat));
        }
        const QString openKey = QStringLiteral("%1:%2")
                                   .arg(static_cast<qulonglong>(m_sess ? m_sess->curId : 0))
                                   .arg(mids.empty() ? 0 : mids.front());
        const bool open = m_toolOpen.contains(openKey)
                              ? m_toolOpen.value(openKey)
                              : (g_cfg.toolCardsOpen || mustOpen);
        body->setVisible(open);
        arr->setText(open ? QStringLiteral("\uE70E") : QStringLiteral("\uE70D"));
        lay->addWidget(body);
        group->onClick = [this, body, arr, openKey, group] {
            const bool now = !body->isVisible();
            body->setVisible(now);
            arr->setText(now ? QStringLiteral("\uE70E") : QStringLiteral("\uE70D"));
            m_toolOpen.insert(openKey, now);
            group->updateGeometry();
        };
        head->onClick = group->onClick;
        return group;
    }

    QWidget* MakeAssistantTurn(size_t& i, int maxW) {
        auto* row = new QWidget(m_thread);
        auto* lay = new QHBoxLayout(row);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(10);
        auto* avatar = new AvatarDot(QStringLiteral("\uE99A"), true,
                                     QColor(m_pal.accent.red(), m_pal.accent.green(),
                                            m_pal.accent.blue(), 51),
                                     m_pal.accent, row);
        lay->addWidget(avatar, 0, Qt::AlignTop);

        auto* col = new QWidget(row);
        auto* colLay = new QVBoxLayout(col);
        colLay->setContentsMargins(0, 0, 0, 0);
        colLay->setSpacing(8);
        col->setMaximumWidth(maxW);

        const size_t start = i;
        size_t end = start;
        while (end < m_sess->msgs.size() && m_sess->msgs[end].role != 0) ++end;
        if (end <= start) { i = end; return row; }
        const size_t finalIdx = end - 1;
        const bool finalIsBubble = m_sess->msgs[finalIdx].role != 2;
        const bool live = m_sess && m_sess->sending && end == m_sess->msgs.size();
        const bool finalHasText = finalIsBubble && !m_sess->msgs[finalIdx].text.empty();
        const QString key = QStringLiteral("%1:%2")
                                .arg(static_cast<qulonglong>(m_sess ? m_sess->curId : 0))
                                .arg(start);
        const bool open = m_turnLogOpen.contains(key)
                              ? m_turnLogOpen.value(key)
                              : (live && !finalHasText);

        auto* log = new QFrame(col);
        log->setObjectName(QStringLiteral("aiTurnLog"));
        log->setAttribute(Qt::WA_StyledBackground, true);
        log->setMaximumWidth(maxW);
        log->setMinimumWidth(0);
        log->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        log->setStyleSheet(QStringLiteral(
            "QFrame#aiTurnLog{background:%1;border:1px solid %2;border-radius:8px;}"
            "QFrame#aiTurnLogHead{background:transparent;border:0;}"
            "QFrame#aiTurnLogHead:hover{background:%3;}"
            "QLabel{background:transparent;}")
                               .arg(Rgba(m_pal.text, 8), Rgba(m_pal.text, 46),
                                    Rgba(m_pal.accent, 20)));
        auto* logLay = new QVBoxLayout(log);
        logLay->setContentsMargins(0, 0, 0, 0);
        logLay->setSpacing(0);

        auto* head = new ClickableFrame(log);
        head->setObjectName(QStringLiteral("aiTurnLogHead"));
        head->setAttribute(Qt::WA_StyledBackground, true);
        head->setCursor(Qt::PointingHandCursor);
        auto* hLay = new QHBoxLayout(head);
        hLay->setContentsMargins(10, 6, 10, 6);
        hLay->setSpacing(7);
        const QColor reasoningCol = Mix(m_pal.secondary, m_pal.tertiary, 0.62);
        auto* ic = new QLabel(QStringLiteral("\uE9D9"), head);
        ic->setFont(IconFont(11));
        ic->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                              .arg(Hex(reasoningCol)));
        ic->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto* label = new QLabel(QStringLiteral("思考与工具调用"), head);
        label->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                 .arg(Hex(reasoningCol)));
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        QString sum;
        if (live) {
            bool executing = false;
            for (size_t k = start; k < end && !executing; ++k) {
                for (const AiToolStep& s : m_sess->msgs[k].steps) {
                    if (s.state == 1) {
                        executing = true;
                        break;
                    }
                }
            }
            sum = executing ? QStringLiteral("执行中…") : QStringLiteral("生成中…");
        }
        auto* sumLab = new QLabel(sum, head);
        sumLab->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                 .arg(Hex(Mix(m_pal.amber, m_pal.text, 0.82))));
        sumLab->setAttribute(Qt::WA_TransparentForMouseEvents);
        sumLab->setVisible(!sum.isEmpty());
        auto* arr = new QLabel(QStringLiteral("\uE70D"), head);
        arr->setFont(IconFont(10));
        arr->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:10px;")
                               .arg(Hex(m_pal.tertiary)));
        arr->setAttribute(Qt::WA_TransparentForMouseEvents);
        hLay->addWidget(ic);
        hLay->addWidget(label, 1);
        hLay->addWidget(sumLab);
        hLay->addWidget(arr);
        logLay->addWidget(head);

        auto* body = new QWidget(log);
        body->setObjectName(QStringLiteral("aiTurnLogBody"));
        auto* bodyLay = new QVBoxLayout(body);
        bodyLay->setContentsMargins(0, 0, 0, 0);
        bodyLay->setSpacing(0);
        int rows = 0;
        auto addRow = [&](QWidget* w) {
            if (!w) return;
            if (rows > 0) {
                auto* line = new QFrame(body);
                line->setFixedHeight(1);
                line->setStyleSheet(QStringLiteral("background:%1;border:0;")
                                        .arg(Rgba(m_pal.text, 30)));
                bodyLay->addWidget(line);
            }
            bodyLay->addWidget(w);
            ++rows;
        };
        const int innerW = maxW - 2;
        for (size_t k = start; k < end; ++k) {
            AiMsg& m = m_sess->msgs[k];
            if (finalIsBubble && k == finalIdx) {
                if (!m.reason.empty()) addRow(MakeReasoningCard(m, innerW, body, true));
                continue;
            }
            if (m.role == 1) {
                if (!m.reason.empty()) addRow(MakeReasoningCard(m, innerW, body, true));
                if (!m.text.empty())
                    addRow(MakeMarkdownBubble(m.text, innerW, m.err, body, true));
            } else if (m.role == 2 && !m.steps.empty()) {
                /* 连续 role==2 消息 = 同一轮里的多次工具调用，按旧前端聚成一组。 */
                std::vector<size_t> mids;
                size_t runEnd = k;
                while (runEnd < end) {
                    const AiMsg& mm = m_sess->msgs[runEnd];
                    if (mm.role != 2 || mm.steps.empty()) break;
                    mids.push_back(runEnd);
                    ++runEnd;
                }
                if (!mids.empty()) {
                    addRow(MakeToolGroup(mids, innerW, body, true));
                    k = runEnd - 1;
                }
            }
        }
        if (rows > 0) {
            auto* topLine = new QFrame(body);
            topLine->setFixedHeight(1);
            topLine->setStyleSheet(QStringLiteral("background:%1;border:0;")
                                       .arg(Rgba(m_pal.text, 30)));
            bodyLay->insertWidget(0, topLine);
            logLay->addWidget(body);
            body->setVisible(open);
            arr->setText(open ? QStringLiteral("\uE70E") : QStringLiteral("\uE70D"));
            head->onClick = [this, key, body, arr, log] {
                const bool now = !body->isVisible();
                body->setVisible(now);
                arr->setText(now ? QStringLiteral("\uE70E") : QStringLiteral("\uE70D"));
                m_turnLogOpen.insert(key, now);
                log->updateGeometry();
            };
            colLay->addWidget(log);
        } else {
            delete log;
        }

        bool any = rows > 0;
        if (finalIsBubble) {
            AiMsg& fm = m_sess->msgs[finalIdx];
            if (!fm.text.empty()) {
                auto* bubble = MakeMarkdownBubble(fm.text, maxW, fm.err, col);
                colLay->addWidget(bubble);
                any = true;

                auto* meta = new QWidget(col);
                auto* mLay = new QHBoxLayout(meta);
                mLay->setContentsMargins(0, 0, 0, 0);
                mLay->setSpacing(2);
                auto* retry = new QToolButton(meta);
                retry->setText(QStringLiteral("\uE72C"));
                retry->setFont(IconFont(11));
                retry->setFixedSize(20, 20);
                retry->setToolTip(QStringLiteral("重试"));
                retry->setCursor(Qt::PointingHandCursor);
                retry->setStyleSheet(QStringLiteral(
                    "QToolButton{background:transparent;color:%1;border:0;border-radius:4px;}"
                    "QToolButton:hover{background:%2;color:%3;}")
                                         .arg(Hex(m_pal.tertiary), Rgba(m_pal.text, 31),
                                              Hex(m_pal.text)));
                connect(retry, &QToolButton::clicked, this, [this] {
                    if (!m_sess || m_sess->sending) return;
                    Jv msg = MakeCmd(L"retry");
                    WebCommand(m_sess, msg);
                });
                auto* copy = new QToolButton(meta);
                copy->setText(kGlyphCopy);
                copy->setFont(IconFont(11));
                copy->setFixedSize(20, 20);
                copy->setToolTip(QStringLiteral("复制回答"));
                copy->setCursor(Qt::PointingHandCursor);
                copy->setStyleSheet(QStringLiteral(
                    "QToolButton{background:transparent;color:%1;border:0;border-radius:4px;}"
                    "QToolButton:hover{background:%2;color:%3;}")
                                        .arg(Hex(m_pal.tertiary), Rgba(m_pal.text, 31),
                                             Hex(m_pal.text)));
                QString plain = Qs(fm.text);
                connect(copy, &QToolButton::clicked, this, [this, plain] {
                    QApplication::clipboard()->setText(plain);
                    ShowToast(QStringLiteral("已复制回答"), false);
                });
                mLay->addWidget(retry);
                mLay->addWidget(copy);
                mLay->addStretch(1);
                colLay->addWidget(meta, 0, Qt::AlignLeft);
            } else if (m_sess->sending && finalIdx + 1 >= m_sess->msgs.size()) {
                auto* dots = new TypingDots(col);
                dots->SetColor(m_pal.tertiary);
                colLay->addWidget(dots, 0, Qt::AlignLeft);
                any = true;
            }
        }
        if (!any) {
            auto* note = new QLabel(QStringLiteral("…"), col);
            note->setStyleSheet(QStringLiteral("color:%1;background:transparent;")
                                    .arg(Hex(m_pal.tertiary)));
            colLay->addWidget(note);
        }
        colLay->addStretch(1);
        lay->addWidget(col, 1);
        lay->addStretch(0);
        i = end;
        return row;
    }

    QWidget* MakeEmptyState() {
        auto* page = new QWidget(m_thread);
        auto* lay = new QVBoxLayout(page);
        lay->setContentsMargins(16, 32, 16, 24);
        lay->setSpacing(8);
        auto* icon = new QLabel(kGlyphModel, page);
        icon->setFont(IconFont(32));
        icon->setAlignment(Qt::AlignCenter);
        icon->setStyleSheet(QStringLiteral("color:%1;background:transparent;")
                                .arg(Hex(Mix(m_pal.accent, m_pal.bg, 0.62))));
        auto* title = new QLabel(QStringLiteral("用对话来查找和整理文件"), page);
        title->setAlignment(Qt::AlignCenter);
        QFont f = title->font();
        f.setPixelSize(14);
        title->setFont(f);
        title->setStyleSheet(QStringLiteral("color:%1;background:transparent;")
                                 .arg(Hex(m_pal.text)));
        auto* desc = new QLabel(page);
        desc->setTextFormat(Qt::RichText);
        desc->setText(QStringLiteral(
            "<div style=\"line-height:175%%;color:%1;font-size:12px;\">"
            "我可以读取索引库的全部实时数据（文件名、路径、大小、时间、分类），"
            "直接执行搜索并打开文件；每一步工具调用都会以卡片展示。</div>")
                          .arg(Hex(m_pal.secondary)));
        desc->setAlignment(Qt::AlignHCenter);
        desc->setWordWrap(true);
        desc->setMaximumWidth(460);
        desc->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
        desc->setStyleSheet(QStringLiteral("background:transparent;"));

        auto* descRow = new QWidget(page);
        auto* descLay = new QHBoxLayout(descRow);
        descLay->setContentsMargins(0, 0, 0, 0);
        descLay->setSpacing(0);
        descLay->addWidget(desc, 1);

        auto* suggWrap = new QWidget(page);
        auto* flow = new FlowLayout(suggWrap, 0, 8, 8);
        flow->setContentsMargins(0, 6, 0, 0);
        suggWrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        const int base = g_suggOffset;
        for (int i = 0; i < 6; ++i) {
            const QString s = kSuggestions[(base + i) % kSuggestions.size()];
            const QString label = s.section(QStringLiteral("->"), 0, 0);
            const QString prompt = s.section(QStringLiteral("->"), 1);
            auto* b = new QPushButton(label, suggWrap);
            b->setCursor(Qt::PointingHandCursor);
            b->setStyleSheet(QStringLiteral(
                "QPushButton{background:%1;color:%2;border:1px solid %3;border-radius:14px;"
                "padding:6px 11px;font-size:12px;}"
                "QPushButton:hover{border-color:%4;background:%5;color:%6;}")
                                     .arg(Hex(m_pal.raised), Hex(m_pal.secondary), Hex(m_pal.border),
                                          Rgba(m_pal.accent, 115), Rgba(m_pal.text, 31),
                                          Hex(m_pal.text)));
            b->setToolTip(prompt.isEmpty() ? label : prompt);
            connect(b, &QPushButton::clicked, this, [this, label, prompt] {
                SendSuggestion(prompt.isEmpty() ? label : prompt);
            });
            flow->addWidget(b);
        }
        auto* refresh = new ClickableLabel(page);
        refresh->setObjectName(QStringLiteral("aiSuggRefresh"));
        refresh->setTextFormat(Qt::RichText);
        refresh->setText(QStringLiteral("<span style=\"font-family:'%1';font-size:12px;\">&#xE72C;</span>"
                                        "&nbsp; 换一批").arg(IconFamily()));
        refresh->setAlignment(Qt::AlignCenter);
        refresh->setCursor(Qt::PointingHandCursor);
        refresh->setStyleSheet(QStringLiteral(
            "QLabel#aiSuggRefresh{background:transparent;color:%1;font-size:11px;padding:3px 10px;}"
            "QLabel#aiSuggRefresh:hover{color:%2;}")
                                   .arg(Hex(m_pal.tertiary), Hex(m_pal.accent)));
        refresh->onClick = [this] {
            g_suggOffset += 6;
            m_forceBuild = true;
            Sync();
        };
        auto* about = new ClickableLabel(page);
        about->setObjectName(QStringLiteral("aiAboutAuthor"));
        about->setTextFormat(Qt::RichText);
        about->setText(QStringLiteral("👤 关于作者"));
        about->setAlignment(Qt::AlignCenter);
        about->setCursor(Qt::PointingHandCursor);
        about->setStyleSheet(QStringLiteral(
            "QLabel#aiAboutAuthor{background:transparent;color:%1;font-size:11px;padding:2px 2px 3px;"
            "border-bottom:1px dotted %3;}"
            "QLabel#aiAboutAuthor:hover{color:%2;}")
                                .arg(Hex(m_pal.tertiary), Hex(m_pal.accent),
                                     Hex(m_pal.tertiary)));
        about->onClick = [this] { SendSuggestion(QStringLiteral("介绍一下作者和这个软件")); };

        lay->addWidget(icon);
        lay->addWidget(title);
        lay->addWidget(descRow);
        lay->addWidget(suggWrap);
        lay->addWidget(refresh, 0, Qt::AlignHCenter);
        lay->addWidget(about, 0, Qt::AlignHCenter);
        lay->addStretch(1);
        return page;
    }

    void BuildThread() {
        while (QLayoutItem* item = m_threadLayout->takeAt(0)) {
            if (item->widget()) delete item->widget();
            delete item;
        }
        if (!m_sess) return;
        m_lastThreadWidth = width();
        if (m_sess->msgs.empty()) {
            m_threadLayout->addWidget(MakeEmptyState());
            m_threadLayout->addStretch(1);
            return;
        }
        const int maxW = std::max(180, width() - 10 - 8 - 36);
        size_t i = 0;
        while (i < m_sess->msgs.size()) {
            if (m_sess->msgs[i].role == 0) {
                m_threadLayout->addWidget(MakeUserRow(m_sess->msgs[i], i, maxW));
                ++i;
            } else {
                m_threadLayout->addWidget(MakeAssistantTurn(i, maxW));
            }
        }
        if (m_sess->sending) {
            /* 如果最后一条不是空助手占位（例如工具执行中），给一个轻量的生成中提示。 */
            const AiMsg& back = m_sess->msgs.back();
            if (back.role == 2) {
                auto* note = new QWidget(m_thread);
                auto* nl = new QHBoxLayout(note);
                nl->setContentsMargins(36, 0, 0, 0);
                auto* dots = new TypingDots(note);
                dots->SetColor(m_pal.tertiary);
                nl->addWidget(dots);
                nl->addStretch(1);
                m_threadLayout->addWidget(note);
            }
        }
        m_threadLayout->addStretch(1);
    }

    void SyncNow() {
        if (!m_sess || !m_scroll || !m_thread) return;
        const QString key = BuildChatKey();
        m_lastKey = key;
        m_lastBuild.restart();
        m_forceBuild = false;

        QScrollBar* sb = m_scroll->verticalScrollBar();
        const bool atBottom = sb->maximum() - sb->value() <= 12;
        const int oldValue = sb->value();

        BuildThread();
        m_thread->adjustSize();
        RefreshChrome();
        UpdatePendBar();
        if (m_historyVisible && BuildHistKey() != m_lastHistKey) RefreshHistory();
        RaiseOverlays();

        QTimer::singleShot(0, this, [this, atBottom, oldValue] {
            if (!m_scroll) return;
            QScrollBar* b = m_scroll->verticalScrollBar();
            b->setValue(atBottom ? b->maximum() : std::min(oldValue, b->maximum()));
            RaiseOverlays();
        });
    }

private:
    AiSess* m_sess = nullptr;
    Palette m_pal;
    QString m_mdCss;

    QWidget* m_toolbar = nullptr;
    QLabel* m_title = nullptr;
    StatusDot* m_statusDot = nullptr;
    QLabel* m_statusText = nullptr;
    QToolButton* m_modelBtn = nullptr;
    QToolButton* m_settingsBtn = nullptr;
    QToolButton* m_histBtn = nullptr;
    QToolButton* m_newBtn = nullptr;
    QToolButton* m_closeBtn = nullptr;

    QWidget* m_cfgPanel = nullptr;
    QStackedWidget* m_cfgStack = nullptr;
    QToolButton* m_cfgTabApi = nullptr;
    QToolButton* m_cfgTabAgent = nullptr;
    QComboBox* m_profCombo = nullptr;
    QLineEdit* m_profName = nullptr;
    QLineEdit* m_profUrl = nullptr;
    QLineEdit* m_profKey = nullptr;
    QLineEdit* m_profModel = nullptr;
    QLineEdit* m_profCtx = nullptr;
    QLineEdit* m_profMax = nullptr;
    ReasonToggle* m_profImg = nullptr;
    ReasonToggle* m_profVideo = nullptr;
    ReasonToggle* m_profAudio = nullptr;
    ReasonToggle* m_profReason = nullptr;
    QPushButton* m_profNewBtn = nullptr;
    QPushButton* m_profDupBtn = nullptr;
    QPushButton* m_profDelBtn = nullptr;
    QPushButton* m_testBtn = nullptr;
    QLineEdit* m_agentTurns = nullptr;
    QLineEdit* m_agentCtx = nullptr;
    QLineEdit* m_agentSample = nullptr;
    QLineEdit* m_agentReadCap = nullptr;
    QLineEdit* m_agentCmdTo = nullptr;
    QLineEdit* m_agentHttpTo = nullptr;
    QPlainTextEdit* m_agentInstr = nullptr;
    ReasonToggle* m_agentNotify = nullptr;
    ReasonToggle* m_agentCards = nullptr;
    ReasonToggle* m_agentWeb = nullptr;
    ReasonToggle* m_agentCompact = nullptr;
    bool m_cfgDelArmed = false;
    QTimer m_cfgDelTimer;

    QScrollArea* m_scroll = nullptr;
    QWidget* m_thread = nullptr;
    QWidget* m_composerWrap = nullptr;
    QWidget* m_pendWrap = nullptr;
    QFrame* m_pendBar = nullptr;
    QLabel* m_pendTitle = nullptr;
    QLabel* m_pendDetail = nullptr;
    QPushButton* m_pendAllow = nullptr;
    QPushButton* m_pendDeny = nullptr;
    QVBoxLayout* m_threadLayout = nullptr;
    int m_lastThreadWidth = 0;

    QFrame* m_composerBox = nullptr;
    QWidget* m_attRow = nullptr;
    std::vector<AiAttach> m_atts;
    AiInputEdit* m_input = nullptr;
    QToolButton* m_attachBtn = nullptr;
    QToolButton* m_filePolicy = nullptr;
    QToolButton* m_execPolicy = nullptr;
    QToolButton* m_syncBtn = nullptr;
    QFrame* m_usageBox = nullptr;
    UsageBar* m_usageBar = nullptr;
    QLabel* m_usageLabel = nullptr;
    QToolButton* m_send = nullptr;

    QFrame* m_historySidebar = nullptr;
    QVBoxLayout* m_rootLayout = nullptr;
    QSpacerItem* m_cfgSpacer = nullptr;
    bool m_scrollInLayout = true;
    QLabel* m_historySnapshot = nullptr;
    HistoryViewport* m_histViewport = nullptr;
    QWidget* m_histHost = nullptr;
    QVBoxLayout* m_histLayout = nullptr;
    QScrollBar* m_histBar = nullptr;
    QToolButton* m_histClear = nullptr;
    bool m_historyVisible = false;
    bool m_histClearArmed = false;
    QString m_lastHistKey;
    QHash<QString, bool> m_turnLogOpen;
    QHash<QString, bool> m_toolOpen;

    QLabel* m_toast = nullptr;
    QWidget* m_lightbox = nullptr;
    QLabel* m_lightboxImg = nullptr;
    QToolButton* m_lightboxBtn = nullptr;
    QPixmap m_lightboxPm;
    QTimer m_throttle;
    QElapsedTimer m_lastBuild;
    QString m_lastKey;
    bool m_pending = false;
    bool m_forceBuild = true;
    bool m_suppressContextMenu = false;
    int m_toastSeq = 0;

    static inline const QStringList kSuggestions = {
        QStringLiteral("昨天下载的文件放哪了->请列出昨天我主动下载的文件，标注每个文件现在所在的完整位置。"),
        QStringLiteral("下载夹里攒了多少东西->请统计下载文件夹的文件数量和总大小，按类型归类并列出其中最大的 10 个。"),
        QStringLiteral("上周写的方案->找出上周修改过的 Word/PPT/PDF 文档，按修改时间顺序列出。"),
        QStringLiteral("帮我找张壁纸->找出分辨率较大、横版为主的图片文件，挑 10 张列出来让我选。"),
        QStringLiteral("照片都是哪天拍的->把我的照片文件按月份分组统计数量，每组给出一个示例文件名。"),
        QStringLiteral("哪些文件命名很乱->找出文件名带“新建”“副本”“未标题”字样的文件，并给每个建议一个更清晰的名字。"),
        QStringLiteral("同一文件存了多份->找出文件名相似、疑似同一文件的多个版本，列出来让我合并清理。"),
        QStringLiteral("我的发票和账单->找出文件名带 发票/收据/订单/账单 字样的文件，按年份月份归类列出。"),
        QStringLiteral("装机要用的安装包->列出电脑里的安装程序，按所在文件夹分组，提醒哪些可能已经用不上。"),
        QStringLiteral("今天的电脑足迹->按小时整理今天新建或修改过的文件时间线。"),
        QStringLiteral("空的没用的->列出所有空文件夹和几乎为零的零散小文件，方便我一次清掉。"),
        QStringLiteral("统计每种扩展名的文件数量->按扩展名统计文件数量并给出占比。"),
        QStringLiteral("找出图片文件夹里的旧截图->找出图片目录里较早的截图文件并列出位置。"),
        QStringLiteral("找出一年都没打开过的旧文档->列出超过一年未访问的文档，按大小排序。"),
        QStringLiteral("找出内容相同的重复大文件->找出内容相同的大文件并给出可释放空间。"),
        QStringLiteral("帮我把下载文件夹按类型分个类->统计下载目录里各类文件的数量和体积。"),
        QStringLiteral("介绍作者和软件->请介绍一下这个软件能做什么。"),
        QStringLiteral("找出最近浏览过但很久没修改的文件->列出最近浏览过但长期未修改的文件。"),
    };
    static inline int g_suggOffset = 0;
};

bool QtPanelActive(const AiSess* s) {
    return s && !s->qt.isNull();
}

void QtPanelCreate(AiSess* s) {
    if (!s || s->qt) return;
    if (!g_host || !g_host->QueryApi) return;
    XjsApiPanelWidget* api =
        reinterpret_cast<XjsApiPanelWidget*>(g_host->QueryApi(g_ctx, XJS_API_PANEL_WIDGET));
    if (!api || api->structSize < sizeof(XjsApiPanelWidget) || !api->Get) return;
    QWidget* host = static_cast<QWidget*>(api->Get(g_ctx, s->tok));
    if (!host) return;

    if (!host->layout()) {
        auto* lay = new QVBoxLayout(host);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(0);
    }
    auto* panel = new AiPanelWidget(s, host);
    s->qt = panel;
    s->bootDone = true;   /* Qt 面板本身已就绪：WebCommand 的 ready 闸门按面板 ready 处理 */
    host->layout()->addWidget(panel);
    panel->show();
    panel->ApplySkin();
    panel->Sync();
}

void QtPanelDestroy(AiSess* s) {
    if (!s || !s->qt) return;
    s->qt->hide();
    delete s->qt;
    s->qt = nullptr;
}

void QtPanelSync(AiSess* s) {
    if (s && s->qt) s->qt->Sync();
}

void QtPanelApplySkin(AiSess* s) {
    if (s && s->qt) s->qt->ApplySkin();
}

void QtPanelToast(AiSess* s, const char* utf8, int kind) {
    if (!s || !s->qt) return;
    s->qt->ShowToast(QString::fromUtf8(utf8 ? utf8 : ""), kind == XJS_PLUGIN_TOAST_WARN ||
                                                       kind == XJS_PLUGIN_TOAST_ERROR);
}

void QtPanelTestResult(AiSess* s, bool ok, const char* utf8) {
    if (!s || !s->qt) return;
    s->qt->OnTestResult(ok, QString::fromUtf8(utf8 ? utf8 : ""));
}
