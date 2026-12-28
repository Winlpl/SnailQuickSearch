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
 *   17px 标题 + 7px 状态点 + 30px 图标按钮；用户暖橙气泡、助手中性卡、26px 圆头像；
 *   12px 圆角输入容器 + 圆形发送钮；右侧 260px 历史侧栏（窄面板悬浮覆盖）；空态建议；
 *   顶部居中 Toast。颜色全部取宿主皮肤五色，再按 CSS 变量同款比例派生。
 *
 * 2026-12-24 界面打磨：图标改为 QPainter 矢量自绘 (AiGlyph/PaintGlyph)，不再依赖
 *   Segoe 图标字体（缺字即豆腐块、三端不一致）；顶栏/输入区按钮去描边改 hover 底色；
 *   气泡圆角 12 / 内边距 14×10 / 正文 13px；Markdown 表格在文档层统一细格线 + 内边距
 *   + 表头浅底 + 按内容分配列宽 (StyleTables)；行宽按滚动区可视宽计算，修掉滚动条
 *   出现后右溢出、头像被裁的问题。
 */
#include "ai_panel_qt.h"

#include "ai_assistant.h"
#include "ai_mermaid.h"

#include <QAction>
#include <QAbstractButton>
#include <QAbstractScrollArea>
#include <QAbstractTextDocumentLayout>
#include <QApplication>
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
#include <QEnterEvent>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QIcon>
#include <QPixmap>
#include <QImage>
#include <QImageReader>
#include <QMimeData>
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
#include <QStyleOptionSlider>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextFragment>
#include <QTextOption>
#include <QTextTable>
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

/* 带 alpha 的实色，专给自绘控件（QColor 参数）用。别把 Rgba() 的字符串传给 QColor：
   QColor(QString) 不认 "rgba(...)"，会得到无效色，QPen/QBrush 退化成纯黑。 */
QColor Ac(const QColor& c, int alpha) {
    return QColor(c.red(), c.green(), c.blue(), std::clamp(alpha, 0, 255));
}

QString Hex(const QColor& c) {
    return c.name(QColor::HexRgb);
}

/* 与宿主 App::UiFont 同口径的面板字体：西文/数字走 Segoe UI、汉字回落 YaHei UI；
   点值 px×0.75 保住半像素字号；只开纵向 hinting + 抗锯齿 —— 面板文字与主窗口列表
   同样清晰，不再出现 12~13px 汉字边缘发虚。 */
QFont PanelFont(qreal px, int weight = QFont::Normal) {
    /* 纯字体参数构造缓存（与皮肤/会话无关，不随会话清理；仅几十个字号×字重）：
       QFont 隐式共享，命中只是原子加引用计数。 */
    thread_local QHash<qint64, QFont> s_fontCache;
    const qint64 key = (qint64(qRound(px * 4.0)) << 16) | (weight & 0xffff);
    const auto hit = s_fontCache.constFind(key);
    if (hit != s_fontCache.constEnd()) return hit.value();
    QFont f(QStringLiteral("Microsoft YaHei UI"));
#if defined(Q_OS_WIN)
    f.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei UI")});
#endif
    f.setPointSizeF(px * 0.75);
    f.setWeight(static_cast<QFont::Weight>(weight));
    f.setHintingPreference(QFont::PreferVerticalHinting);
    f.setStyleStrategy(QFont::PreferAntialias);
    if (s_fontCache.size() < 128) s_fontCache.insert(key, f);
    return f;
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


/* ---- 矢量图标 (QPainter 自绘) --------------------------------------------------
 * 全部画在 16×16 逻辑网格上再按尺寸缩放：不依赖系统图标字体（缺字会变豆腐块），
 * 三端（Windows/Linux/macOS）观感一致，任意尺寸都清晰。 */
enum class AiGlyph {
    Spark, Settings, History, NewChat, Close, Send, Stop, Copy, Retry,
    Attach, File, Command, Sync, Check, ChevronDown, ChevronRight,
    Search, ArrowRight, Trash, User, Image, Video, Audio, Refresh,
};

void PaintGlyph(QPainter& p, AiGlyph g, const QRectF& box, const QColor& color) {
    const qreal side = std::min(box.width(), box.height());
    if (side <= 0) return;
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.translate(box.center().x() - side / 2.0, box.center().y() - side / 2.0);
    p.scale(side / 16.0, side / 16.0);
    QPen pen(color, 1.4);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    auto line = [&p](qreal x1, qreal y1, qreal x2, qreal y2) {
        p.drawLine(QPointF(x1, y1), QPointF(x2, y2));
    };
    auto poly = [&p](std::initializer_list<QPointF> pts) {
        QPainterPath path;
        bool first = true;
        for (const QPointF& pt : pts) {
            if (first) { path.moveTo(pt); first = false; }
            else path.lineTo(pt);
        }
        p.drawPath(path);
    };
    auto arc = [&p](qreal cx, qreal cy, qreal r, qreal fromDeg, qreal spanDeg) {
        const QRectF rct(cx - r, cy - r, 2 * r, 2 * r);
        QPainterPath path;
        path.arcMoveTo(rct, fromDeg);
        path.arcTo(rct, fromDeg, spanDeg);
        p.drawPath(path);
    };
    auto dot = [&p, &color](qreal x, qreal y, qreal r) {
        p.save();
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawEllipse(QPointF(x, y), r, r);
        p.restore();
    };
    auto rounded = [&p](qreal x, qreal y, qreal w, qreal h, qreal r, bool fill,
                        const QColor& fillColor) {
        p.save();
        if (fill) {
            p.setPen(Qt::NoPen);
            p.setBrush(fillColor);
        }
        p.drawRoundedRect(QRectF(x, y, w, h), r, r);
        p.restore();
    };

    switch (g) {
        case AiGlyph::Spark: {
            QPainterPath s;
            s.moveTo(8, 1.5);
            s.cubicTo(8.9, 5.4, 10.6, 7.1, 14.5, 8);
            s.cubicTo(10.6, 8.9, 8.9, 10.6, 8, 14.5);
            s.cubicTo(7.1, 10.6, 5.4, 8.9, 1.5, 8);
            s.cubicTo(5.4, 7.1, 7.1, 5.4, 8, 1.5);
            p.save();
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawPath(s);
            p.restore();
            break;
        }
        case AiGlyph::Settings: {
            arc(8, 8, 2.35, 0, 360);
            p.save();
            pen.setWidthF(1.8);
            p.setPen(pen);
            for (int i = 0; i < 8; ++i) {
                const qreal a = i * 3.14159265358979323846 / 4.0;
                const qreal c = std::cos(a), s = std::sin(a);
                p.drawLine(QPointF(8 + 4.15 * c, 8 + 4.15 * s),
                           QPointF(8 + 5.55 * c, 8 + 5.55 * s));
            }
            p.restore();
            break;
        }
        case AiGlyph::History: {
            arc(8, 8, 5.6, 0, 360);
            poly({QPointF(8, 4.7), QPointF(8, 8), QPointF(10.7, 9.3)});
            break;
        }
        case AiGlyph::NewChat:
            line(8, 3.4, 8, 12.6);
            line(3.4, 8, 12.6, 8);
            break;
        case AiGlyph::Close:
            line(4.3, 4.3, 11.7, 11.7);
            line(11.7, 4.3, 4.3, 11.7);
            break;
        case AiGlyph::Send:
            line(8, 13.0, 8, 3.6);
            poly({QPointF(4.5, 7.0), QPointF(8, 3.4), QPointF(11.5, 7.0)});
            break;
        case AiGlyph::Stop:
            rounded(4.5, 4.5, 7.0, 7.0, 1.8, true, color);
            break;
        case AiGlyph::Copy: {
            rounded(5.5, 5.5, 7.8, 7.8, 1.8, false, color);
            QPainterPath back;
            back.moveTo(4.0, 10.5);
            back.quadTo(2.7, 10.2, 2.7, 8.9);
            back.lineTo(2.7, 4.4);
            back.quadTo(2.7, 2.7, 4.4, 2.7);
            back.lineTo(8.9, 2.7);
            back.quadTo(10.2, 2.7, 10.5, 4.0);
            p.drawPath(back);
            break;
        }
        case AiGlyph::Retry:
        case AiGlyph::Refresh: {
            /* 圆环箭头是「重试」的主图标，原 5.25 半径 + 1.4 线宽在 14px 下几乎看不见；
               这里加大半径/线宽与箭头头部，并让弧段占满 16 网格。 */
            QPen gp = p.pen();
            gp.setWidthF(1.9);
            p.setPen(gp);
            const qreal r = 5.9;
            arc(8, 8, r, 95, -265);
            const qreal a = (95 - 265) * 3.14159265358979323846 / 180.0;
            const QPointF end(8 + r * std::cos(a), 8 - r * std::sin(a));
            const QPointF tan(std::sin(a), std::cos(a));
            const QPointF nrm(-tan.y(), tan.x());
            QPainterPath head;
            head.moveTo(end + tan * 2.9);
            head.lineTo(end + nrm * 2.35 - tan * 0.4);
            head.lineTo(end - nrm * 2.35 - tan * 0.4);
            head.closeSubpath();
            p.save();
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawPath(head);
            p.restore();
            break;
        }
        case AiGlyph::Attach:
            line(8, 10.4, 8, 3.4);
            poly({QPointF(5.0, 6.2), QPointF(8, 3.1), QPointF(11.0, 6.2)});
            poly({QPointF(3.4, 10.0), QPointF(3.4, 11.6), QPointF(4.6, 12.8),
                  QPointF(11.4, 12.8), QPointF(12.6, 11.6), QPointF(12.6, 10.0)});
            break;
        case AiGlyph::File: {
            QPainterPath f;
            f.moveTo(4.4, 2.5);
            f.lineTo(9.0, 2.5);
            f.lineTo(12.0, 5.5);
            f.lineTo(12.0, 13.5);
            f.lineTo(4.4, 13.5);
            f.closeSubpath();
            p.drawPath(f);
            poly({QPointF(9.0, 2.5), QPointF(9.0, 5.5), QPointF(12.0, 5.5)});
            break;
        }
        case AiGlyph::Command:
            rounded(2.4, 3.4, 11.2, 9.2, 2.2, false, color);
            poly({QPointF(5.0, 6.3), QPointF(6.5, 7.8), QPointF(5.0, 9.3)});
            line(7.9, 9.4, 10.4, 9.4);
            break;
        case AiGlyph::Sync:
            rounded(2.7, 2.7, 10.6, 10.6, 2.4, false, color);
            poly({QPointF(5.3, 8.2), QPointF(7.2, 10.1), QPointF(10.8, 5.9)});
            break;
        case AiGlyph::Check:
            poly({QPointF(3.6, 8.2), QPointF(6.6, 11.2), QPointF(12.4, 4.8)});
            break;
        case AiGlyph::ChevronDown:
            poly({QPointF(3.4, 5.6), QPointF(8, 10.6), QPointF(12.6, 5.6)});
            break;
        case AiGlyph::ChevronRight:
            poly({QPointF(5.6, 3.4), QPointF(10.6, 8), QPointF(5.6, 12.6)});
            break;
        case AiGlyph::Search:
            arc(7.1, 7.1, 4.1, 0, 360);
            line(10.2, 10.2, 13.1, 13.1);
            break;
        case AiGlyph::ArrowRight:
            line(2.8, 8, 13.0, 8);
            poly({QPointF(9.4, 4.6), QPointF(12.8, 8), QPointF(9.4, 11.4)});
            break;
        case AiGlyph::Trash:
            line(3.0, 4.4, 13.0, 4.4);
            poly({QPointF(6.0, 4.4), QPointF(6.0, 3.0), QPointF(10.0, 3.0), QPointF(10.0, 4.4)});
            poly({QPointF(4.4, 4.4), QPointF(4.9, 12.8), QPointF(11.1, 12.8), QPointF(11.6, 4.4)});
            line(6.7, 7.2, 6.9, 10.4);
            line(9.3, 7.2, 9.1, 10.4);
            break;
        case AiGlyph::User:
            arc(8, 5.5, 2.5, 0, 360);
            arc(8, 14.2, 5.2, 28, 124);
            break;
        case AiGlyph::Image:
            rounded(2.4, 3.2, 11.2, 9.6, 2.0, false, color);
            dot(5.7, 6.3, 1.05);
            poly({QPointF(3.4, 11.9), QPointF(6.3, 8.8), QPointF(8.5, 10.9),
                  QPointF(10.2, 9.5), QPointF(12.6, 11.9)});
            break;
        case AiGlyph::Video:
            rounded(2.4, 3.9, 8.4, 8.2, 1.8, false, color);
            p.save();
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            {
                QPainterPath t;
                t.moveTo(10.9, 8.0);
                t.lineTo(13.6, 5.9);
                t.lineTo(13.6, 10.1);
                t.closeSubpath();
                p.drawPath(t);
            }
            p.restore();
            break;
        case AiGlyph::Audio:
            p.save();
            pen.setWidthF(1.8);
            p.setPen(pen);
            line(3.7, 6.4, 3.7, 9.6);
            line(6.5, 3.6, 6.5, 12.4);
            line(9.3, 5.0, 9.3, 11.0);
            line(12.1, 6.8, 12.1, 9.2);
            p.restore();
            break;
    }
    p.restore();
}

QPixmap MakeGlyphPixmap(AiGlyph g, int pixelSize, const QColor& color) {
    const int px = std::max(4, pixelSize);
    QPixmap pm(px, px);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    PaintGlyph(p, g, QRectF(0, 0, px, px), color);
    p.end();
    return pm;
}

QIcon MakeGlyphIcon(AiGlyph g, int pixelSize, const QColor& color) {
    return QIcon(MakeGlyphPixmap(g, pixelSize, color));
}

/* 纯图标 QLabel（可放行内小图标用）：透明底、不参与布局撑高。 */
QLabel* MakeGlyphLabel(AiGlyph g, int pixelSize, const QColor& color, QWidget* parent) {
    auto* lab = new QLabel(parent);
    lab->setPixmap(MakeGlyphPixmap(g, pixelSize, color));
    lab->setFixedSize(pixelSize, pixelSize);
    lab->setAttribute(Qt::WA_TransparentForMouseEvents);
    lab->setStyleSheet(QStringLiteral("background:transparent;"));
    return lab;
}

/* 折叠箭头：展开 = 向下，收起 = 向右。 */
void SetChevron(QLabel* lab, int pixelSize, const QColor& color, bool open) {
    if (!lab) return;
    lab->setPixmap(MakeGlyphPixmap(open ? AiGlyph::ChevronDown : AiGlyph::ChevronRight,
                                   pixelSize, color));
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
    AvatarDot(AiGlyph glyph, bool assistant, const QColor& bg, const QColor& fg,
              QWidget* parent = nullptr)
        : QWidget(parent), m_glyph(glyph), m_assistant(assistant), m_bg(bg), m_fg(fg) {
        setFixedSize(26, 26);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(m_bg);
        p.drawEllipse(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5));
        const qreal gs = m_assistant ? 14.0 : 13.0;
        PaintGlyph(p, m_glyph,
                   QRectF((width() - gs) / 2.0, (height() - gs) / 2.0, gs, gs), m_fg);
    }

private:
    AiGlyph m_glyph = AiGlyph::Spark;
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

/* 自绘胶囊按钮：矢量图标 + 文本 + 矢量下拉 chevron。
   用于顶栏模型选择与输入条的策略/同步按钮 —— QToolButton 文本尾部只能塞字符 "▾"
   (11px 下不足 5px 高，几乎看不见)；QPushButton + QSS 的 border-radius 在本宿主里
   也不生效（首页推荐话术按钮会被画成直角）。这一组控件统一自绘，观感与矢量图标一致。 */
class AiChipButton : public QAbstractButton {
public:
    explicit AiChipButton(AiGlyph glyph, QWidget* parent = nullptr)
        : QAbstractButton(parent), m_glyph(glyph) {
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::NoFocus);
        setAttribute(Qt::WA_Hover, true);
        setFont(PanelFont(12));
    }

    void SetGlyph(AiGlyph g, int px = 14) {
        m_glyph = g;
        m_glyphPx = px;
        updateGeometry();
        update();
    }
    void SetShowText(bool on) {
        if (m_showText == on) return;
        m_showText = on;
        updateGeometry();
        update();
    }
    void SetShowChevron(bool on) {
        if (m_showChevron == on) return;
        m_showChevron = on;
        updateGeometry();
        update();
    }
    void SetBordered(bool on) {
        if (m_bordered == on) return;
        m_bordered = on;
        update();
    }
    void SetHintHeight(int h) {
        if (m_hintH == h) return;
        m_hintH = h;
        updateGeometry();
    }
    void SetColors(const QColor& fg, const QColor& hoverFg, const QColor& bg,
                   const QColor& hoverBg, const QColor& pressedBg, const QColor& border,
                   const QColor& hoverBorder, const QColor& disabledFg) {
        m_fg = fg;
        m_hoverFg = hoverFg;
        m_bg = bg;
        m_hoverBg = hoverBg;
        m_pressedBg = pressedBg;
        m_border = border;
        m_hoverBorder = hoverBorder;
        m_disabledFg = disabledFg;
        update();
    }
    /* 语义强调（权限=允许 / 同步=开启）；生效时覆盖普通态配色。 */
    void SetAccent(bool on, const QColor& fg, const QColor& bg, const QColor& border) {
        m_accent = on;
        m_accFg = fg;
        m_accBg = bg;
        m_accBorder = border;
        update();
    }
    /* 左侧图标单独配色（模型胶囊：Spark 恒为强调色，文字走普通态）。 */
    void SetGlyphColor(const QColor& fg, const QColor& hoverFg) {
        m_glyphFg = fg;
        m_glyphHoverFg = hoverFg;
        update();
    }

    QSize sizeHint() const override {
        const QFontMetricsF fm(font());
        qreal w = m_padL + m_glyphPx;
        if (m_showText && !text().isEmpty()) w += m_gapText + fm.horizontalAdvance(text());
        if (m_showChevron) w += m_gapChev + m_chevPx;
        w += m_padR;
        return QSize(static_cast<int>(std::ceil(w)), m_hintH);
    }
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void enterEvent(QEnterEvent* e) override {
        m_hover = true;
        update();
        QAbstractButton::enterEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        m_hover = false;
        update();
        QAbstractButton::leaveEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const bool enabled = isEnabled();
        const bool hot = enabled && (m_hover || isDown());
        const QColor fg = !enabled ? m_disabledFg
                                   : (m_accent ? m_accFg : (hot ? m_hoverFg : m_fg));
        QColor bg = m_bg;
        QColor border = m_border;
        if (m_accent) {
            bg = m_accBg;
            border = m_accBorder;
        } else if (isDown()) {
            bg = m_pressedBg;
            border = m_hoverBorder;
        } else if (hot) {
            bg = m_hoverBg;
            border = m_hoverBorder;
        }
        const bool showFill = (m_bordered || m_accent || hot) && (bg.alpha() > 0 || border.alpha() > 0);
        if (showFill) {
            p.setPen(border.alpha() > 0 ? QPen(border, 1.0) : QPen(Qt::NoPen));
            p.setBrush(bg);
            p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), m_radius, m_radius);
        }
        const qreal h = height();
        qreal x = m_padL;
        const QColor gfg = !enabled ? m_disabledFg
                                    : (m_accent ? m_accFg
                                                : (hot && m_glyphHoverFg.isValid()
                                                       ? m_glyphHoverFg
                                                       : (m_glyphFg.isValid() ? m_glyphFg : fg)));
        PaintGlyph(p, m_glyph, QRectF(x, (h - m_glyphPx) / 2.0, m_glyphPx, m_glyphPx), gfg);
        x += m_glyphPx;
        const qreal chevX = width() - m_padR - m_chevPx;
        if (m_showText && !text().isEmpty()) {
            x += m_gapText;
            const qreal rightEdge = m_showChevron ? (chevX - m_gapChev) : (width() - m_padR);
            const qreal avail = std::max<qreal>(0, rightEdge - x);
            const QFontMetricsF fm(font());
            const QString shown = fm.elidedText(text(), Qt::ElideRight, avail);
            p.setFont(font());
            p.setPen(fg);
            p.drawText(QPointF(x, (h + fm.ascent() - fm.descent()) / 2.0), shown);
        }
        if (m_showChevron)
            PaintGlyph(p, AiGlyph::ChevronDown,
                       QRectF(chevX, (h - m_chevPx) / 2.0, m_chevPx, m_chevPx), fg);
    }

private:
    AiGlyph m_glyph = AiGlyph::Spark;
    int m_glyphPx = 14;
    int m_chevPx = 12;
    int m_padL = 6;
    int m_padR = 4;
    int m_gapText = 4;
    int m_gapChev = 3;
    int m_hintH = 28;
    int m_radius = 8;
    bool m_showText = true;
    bool m_showChevron = true;
    bool m_bordered = true;
    bool m_hover = false;
    bool m_accent = false;
    QColor m_fg, m_hoverFg, m_bg, m_hoverBg, m_pressedBg, m_border, m_hoverBorder, m_disabledFg;
    QColor m_accFg, m_accBg, m_accBorder;
    QColor m_glyphFg, m_glyphHoverFg;
};

/* 首页推荐话术按钮：自绘圆角胶囊（QPushButton + QSS 的 border-radius 在本宿主里
   被画成直角矩形，2026-12-24 实锤）。 */
class PillButton : public QAbstractButton {
public:
    explicit PillButton(const QString& label, QWidget* parent = nullptr) : QAbstractButton(parent) {
        setText(label);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::NoFocus);
        setAttribute(Qt::WA_Hover, true);
        setFont(PanelFont(12.5));
    }
    void SetColors(const QColor& fg, const QColor& hoverFg, const QColor& bg, const QColor& hoverBg,
                   const QColor& border, const QColor& hoverBorder) {
        m_fg = fg;
        m_hoverFg = hoverFg;
        m_bg = bg;
        m_hoverBg = hoverBg;
        m_border = border;
        m_hoverBorder = hoverBorder;
        update();
    }
    QSize sizeHint() const override {
        const QFontMetricsF fm(font());
        return QSize(static_cast<int>(std::ceil(fm.horizontalAdvance(text()))) + 28, 30);
    }
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void enterEvent(QEnterEvent* e) override {
        m_hover = true;
        update();
        QAbstractButton::enterEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        m_hover = false;
        update();
        QAbstractButton::leaveEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const bool hot = m_hover || isDown();
        p.setPen(QPen(hot ? m_hoverBorder : m_border, 1.0));
        p.setBrush(hot ? m_hoverBg : m_bg);
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 15, 15);
        p.setFont(font());
        p.setPen(hot ? m_hoverFg : m_fg);
        p.drawText(rect(), Qt::AlignCenter, text());
    }

private:
    bool m_hover = false;
    QColor m_fg, m_hoverFg, m_bg, m_hoverBg, m_border, m_hoverBorder;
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

/* ---- 抗锯齿圆角框 ------------------------------------------------------------
 * Qt 的 QSS border-radius 画 1px 圆角边框不做抗锯齿，拐角是一格一格的台阶（2026-12-24
 * 用户反馈「边框有锯齿」）。面板里所有圆角卡片/气泡/输入容器改用这个自绘基类：
 * QPainter + Antialiasing，1px 描边内缩 0.5px 居中，拐角平滑且不糊边。 */
class AaFrame : public QFrame {
public:
    explicit AaFrame(QWidget* parent = nullptr) : QFrame(parent) {
        setFrameShape(QFrame::NoFrame);
        setLineWidth(0);
    }
    /* 普通圆角框：bg 填充 + border 描边（透明 = 不画那一层）。 */
    void SetBox(const QColor& bg, const QColor& border, qreal radius, qreal borderW = 1.0,
                bool topOnly = false) {
        m_bg = bg;
        m_border = border;
        m_radius = radius;
        m_bw = borderW;
        m_topOnly = topOnly;
        m_header = false;
        update();
    }
    /* 卡片头行：仅上方两角圆角 + 填充底 + 底部 1px 分隔线。 */
    void SetHeaderStyle(const QColor& bg, const QColor& bottomLine, qreal radius = 5.0) {
        m_bg = bg;
        m_border = bottomLine;
        m_radius = radius;
        m_bw = 1.0;
        m_topOnly = true;
        m_header = true;
        update();
    }
    void SetBg(const QColor& c) {
        m_bg = c;
        update();
    }
    void SetBorder(const QColor& c) {
        m_border = c;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        if (m_bg.alpha() <= 0 && m_border.alpha() <= 0) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        if (m_header) {
            const qreal w = width(), h = height();
            const qreal rad = std::min<qreal>(m_radius, std::min(w, h) / 2.0);
            QPainterPath path;
            path.moveTo(0, h);
            path.lineTo(0, rad);
            path.quadTo(0, 0, rad, 0);
            path.lineTo(w - rad, 0);
            path.quadTo(w, 0, w, rad);
            path.lineTo(w, h);
            path.closeSubpath();
            if (m_bg.alpha() > 0) {
                p.setPen(Qt::NoPen);
                p.setBrush(m_bg);
                p.drawPath(path);
            }
            if (m_border.alpha() > 0) {
                p.setPen(QPen(m_border, 1.0));
                p.drawLine(QPointF(0, h - 0.5), QPointF(w, h - 0.5));
            }
            return;
        }
        const qreal inset = m_bw / 2.0;
        const QRectF r = QRectF(rect()).adjusted(inset, inset, -inset, -inset);
        if (r.width() <= 0 || r.height() <= 0) return;
        QPainterPath path;
        if (m_topOnly) {
            const qreal rad = std::min<qreal>(m_radius, std::min(r.width(), r.height()) / 2.0);
            path.moveTo(r.left(), r.bottom());
            path.lineTo(r.left(), r.top() + rad);
            path.quadTo(r.left(), r.top(), r.left() + rad, r.top());
            path.lineTo(r.right() - rad, r.top());
            path.quadTo(r.right(), r.top(), r.right(), r.top() + rad);
            path.lineTo(r.right(), r.bottom());
            path.closeSubpath();
        } else {
            path.addRoundedRect(r, m_radius, m_radius);
        }
        if (m_bg.alpha() > 0) {
            p.setPen(Qt::NoPen);
            p.setBrush(m_bg);
            p.drawPath(path);
        }
        if (m_border.alpha() > 0 && m_bw > 0) {
            p.setPen(QPen(m_border, m_bw, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
        }
    }

    QColor m_bg = Qt::transparent;
    QColor m_border = Qt::transparent;
    qreal m_radius = 8.0;
    qreal m_bw = 1.0;
    bool m_topOnly = false;
    bool m_header = false;
};

class AaClickableFrame : public AaFrame {
public:
    explicit AaClickableFrame(QWidget* parent = nullptr) : AaFrame(parent) {
        setAttribute(Qt::WA_Hover, true);
    }
    std::function<void()> onClick;
    std::function<void(const QPoint&)> onContext;
    void SetHoverBox(const QColor& bg, const QColor& border) {
        m_hBg = bg;
        m_hBorder = border;
        m_hasHover = true;
    }
    void SetSelectedBox(const QColor& bg, const QColor& border) {
        m_sBg = bg;
        m_sBorder = border;
        m_hasSel = true;
    }
    void SetSelected(bool on) {
        if (m_selected == on) return;
        m_selected = on;
        update();
    }

protected:
    void enterEvent(QEnterEvent* e) override {
        m_hover = true;
        update();
        AaFrame::enterEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        m_hover = false;
        update();
        AaFrame::leaveEvent(e);
    }
    void paintEvent(QPaintEvent* ev) override {
        const QColor ob = m_bg, obd = m_border;
        if (m_selected && m_hasSel) {
            m_bg = m_sBg;
            m_border = m_sBorder;
        } else if (m_hover && m_hasHover) {
            m_bg = m_hBg;
            m_border = m_hBorder;
        }
        AaFrame::paintEvent(ev);
        m_bg = ob;
        m_border = obd;
    }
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
        AaFrame::mouseReleaseEvent(ev);
    }

private:
    QColor m_hBg, m_hBorder, m_sBg, m_sBorder;
    bool m_hover = false, m_hasHover = false, m_selected = false, m_hasSel = false;
};

/* 自绘圆角标签（Toast）：先画抗锯齿圆角底+描边，再让 QLabel 画富文本（内层仍走 QSS 的
   padding/color；背景与边框由这里负责）。 */
class AaLabel : public QLabel {
public:
    explicit AaLabel(QWidget* parent = nullptr) : QLabel(parent) {}
    void SetBox(const QColor& bg, const QColor& border, qreal radius) {
        m_bg = bg;
        m_border = border;
        m_radius = radius;
        update();
    }

protected:
    void paintEvent(QPaintEvent* ev) override {
        const bool hasBg = m_bg.isValid() && m_bg.alpha() > 0;
        const bool hasBorder = m_border.isValid() && m_border.alpha() > 0;
        if (hasBg || hasBorder) {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing, true);
            const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
            QPainterPath path;
            path.addRoundedRect(r, m_radius, m_radius);
            if (hasBg) {
                p.setPen(Qt::NoPen);
                p.setBrush(m_bg);
                p.drawPath(path);
            }
            if (hasBorder) {
                p.setPen(QPen(m_border, 1.0, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin));
                p.setBrush(Qt::NoBrush);
                p.drawPath(path);
            }
        }
        QLabel::paintEvent(ev);
    }

private:
    QColor m_bg = Qt::transparent, m_border = Qt::transparent;
    qreal m_radius = 10.0;
};

class ClickableLabel : public AaLabel {
public:
    explicit ClickableLabel(QWidget* parent = nullptr) : AaLabel(parent) {}
    std::function<void()> onClick;

protected:
    void mouseReleaseEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton && rect().contains(ev->position().toPoint())) {
            if (onClick) onClick();
            ev->accept();
            return;
        }
        AaLabel::mouseReleaseEvent(ev);
    }
};

/* 圆形图标按钮（发送/停止）：QSS 的圆形 border-radius 在 32px 下拐角同样有台阶，
   改自绘抗锯齿圆 + 图标。 */
class RoundIconButton : public QToolButton {
public:
    explicit RoundIconButton(QWidget* parent = nullptr) : QToolButton(parent) {
        setAttribute(Qt::WA_Hover, true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::NoFocus);
    }
    void SetColors(const QColor& bg, const QColor& hover, const QColor& press, const QColor& disabled) {
        m_bg = bg;
        m_hover = hover;
        m_press = press;
        m_disabled = disabled;
        update();
    }

protected:
    void enterEvent(QEnterEvent* e) override {
        m_in = true;
        update();
        QToolButton::enterEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        m_in = false;
        update();
        QToolButton::leaveEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QColor c = !isEnabled() ? m_disabled : (isDown() ? m_press : (m_in ? m_hover : m_bg));
        if (c.alpha() > 0) {
            p.setPen(Qt::NoPen);
            p.setBrush(c);
            p.drawEllipse(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5));
        }
        const QIcon ic = icon();
        if (!ic.isNull()) {
            const QSize s = iconSize();
            const QPixmap pm = ic.pixmap(s, QIcon::Normal);
            if (!pm.isNull())
                p.drawPixmap(QPointF((width() - s.width()) / 2.0, (height() - s.height()) / 2.0), pm);
        }
    }

private:
    QColor m_bg, m_hover, m_press, m_disabled;
    bool m_in = false;
};

/* ---- 通用抗锯齿圆角底/描边（供 Qt 内置控件复用）------------------------------
 * QSS 的 border-radius 1px 描边在 Windows 下不走抗锯齿，拐角呈台阶。统一在
 * paintEvent 里先铺 QPainter 抗锯齿圆角底+描边，再让基类画文字/光标/箭头
 * （对应 QSS 只留 color / padding，border:0、background:transparent）。 */
static void DrawAaBox(QWidget* w, const QColor& bg, const QColor& border,
                      qreal radius, qreal bw = 1.0) {
    /* 注意：默认构造的 QColor() 是“无效但 alpha=255 的黑色”，必须判 isValid，
       否则未设置配色的控件会被画出黑色圆角底（2026-12-24 空态「换一批」变黑块）。 */
    const bool hasBg = bg.isValid() && bg.alpha() > 0;
    const bool hasBorder = border.isValid() && border.alpha() > 0;
    if (!hasBg && !hasBorder) return;
    QPainter p(w);
    p.setRenderHint(QPainter::Antialiasing, true);
    const qreal inset = bw / 2.0;
    const QRectF r = QRectF(w->rect()).adjusted(inset, inset, -inset, -inset);
    if (r.width() <= 0 || r.height() <= 0) return;
    QPainterPath path;
    path.addRoundedRect(r, radius, radius);
    if (hasBg) {
        p.setPen(Qt::NoPen);
        p.setBrush(bg);
        p.drawPath(path);
    }
    if (hasBorder && bw > 0) {
        p.setPen(QPen(border, bw, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }
}

/* 非 QObject 接口：换肤时统一重设配色（不用 RTTI，纯接口指针） */
struct AaBoxIface {
    virtual ~AaBoxIface() = default;
    virtual void SetAaBox(const QColor& bg, const QColor& border, qreal radius) = 0;
    virtual void SetAaFocusBorder(const QColor&) {}
};

class AaLineEdit : public QLineEdit, public AaBoxIface {
public:
    explicit AaLineEdit(QWidget* parent = nullptr) : QLineEdit(parent) {}
    void SetAaBox(const QColor& bg, const QColor& border, qreal radius) override {
        m_bg = bg; m_border = border; m_radius = radius; update();
    }
    void SetAaFocusBorder(const QColor& c) override { m_focus = c; update(); }
protected:
    void paintEvent(QPaintEvent* ev) override {
        DrawAaBox(this, m_bg, hasFocus() ? m_focus : m_border, m_radius);
        QLineEdit::paintEvent(ev);
    }
private:
    QColor m_bg = Qt::transparent, m_border = Qt::transparent, m_focus = Qt::transparent;
    qreal m_radius = 6.0;
};

class AaComboBox : public QComboBox, public AaBoxIface {
public:
    explicit AaComboBox(QWidget* parent = nullptr) : QComboBox(parent) {}
    void SetAaBox(const QColor& bg, const QColor& border, qreal radius) override {
        m_bg = bg; m_border = border; m_radius = radius; update();
    }
    void SetAaFocusBorder(const QColor& c) override { m_focus = c; update(); }
protected:
    void paintEvent(QPaintEvent* ev) override {
        DrawAaBox(this, m_bg, hasFocus() ? m_focus : m_border, m_radius);
        QComboBox::paintEvent(ev);
    }
private:
    QColor m_bg = Qt::transparent, m_border = Qt::transparent, m_focus = Qt::transparent;
    qreal m_radius = 6.0;
};

class AaPlainTextEdit : public QPlainTextEdit, public AaBoxIface {
public:
    explicit AaPlainTextEdit(QWidget* parent = nullptr) : QPlainTextEdit(parent) {}
    void SetAaBox(const QColor& bg, const QColor& border, qreal radius) override {
        m_bg = bg; m_border = border; m_radius = radius; update();
    }
    void SetAaFocusBorder(const QColor& c) override { m_focus = c; update(); }
protected:
    void paintEvent(QPaintEvent* ev) override {
        DrawAaBox(this, m_bg, hasFocus() ? m_focus : m_border, m_radius);
        QPlainTextEdit::paintEvent(ev);
    }
private:
    QColor m_bg = Qt::transparent, m_border = Qt::transparent, m_focus = Qt::transparent;
    qreal m_radius = 6.0;
};

class AaPushButton : public QPushButton, public AaBoxIface {
public:
    explicit AaPushButton(const QString& text = QString(), QWidget* parent = nullptr)
        : QPushButton(text, parent) {
        setAttribute(Qt::WA_Hover, true);
    }
    void SetAaBox(const QColor& bg, const QColor& border, qreal radius) override {
        m_bg = bg; m_border = border; m_radius = radius; update();
    }
    void SetAaStates(const QColor& hoverBg, const QColor& hoverBorder,
                     const QColor& pressBg, const QColor& accentBg,
                     const QColor& accentHover) {
        m_hoverBg = hoverBg; m_hoverBorder = hoverBorder; m_pressBg = pressBg;
        m_accentBg = accentBg; m_accentHover = accentHover; update();
    }
    void SetArmedColors(const QColor& bg, const QColor& border) {
        m_armedBg = bg; m_pink = border; update();
    }
protected:
    void paintEvent(QPaintEvent* ev) override {
        const bool primary = property("primary").toBool();
        const bool armed = property("armed").toBool();
        const bool hot = underMouse() || isDown();
        QColor bg = primary ? m_accentBg : m_bg;
        QColor bd = primary ? m_accentBg : m_border;
        if (primary && hot) bg = m_accentHover;
        else if (armed) { bg = m_armedBg; bd = m_pink; }
        else if (isDown() && !primary) bg = m_pressBg;
        else if (underMouse() && !primary) { bg = m_hoverBg; bd = m_hoverBorder; }
        DrawAaBox(this, bg, bd, m_radius);
        QPushButton::paintEvent(ev);
    }
private:
    QColor m_bg = Qt::transparent, m_border = Qt::transparent;
    QColor m_hoverBg = Qt::transparent, m_hoverBorder = Qt::transparent;
    QColor m_pressBg = Qt::transparent, m_accentBg = Qt::transparent, m_accentHover = Qt::transparent;
    QColor m_armedBg = Qt::transparent, m_pink = Qt::transparent;
    qreal m_radius = 6.0;
};

class AaToolButton : public QToolButton, public AaBoxIface {
public:
    explicit AaToolButton(QWidget* parent = nullptr) : QToolButton(parent) {
        setAttribute(Qt::WA_Hover, true);
    }
    void SetAaBox(const QColor& bg, const QColor& border, qreal radius) override {
        m_bg = bg; m_border = border; m_radius = radius; update();
    }
    void SetAaHover(const QColor& bg, const QColor& border) {
        m_hBg = bg; m_hBorder = border; update();
    }
protected:
    void paintEvent(QPaintEvent* ev) override {
        const bool hot = underMouse();
        DrawAaBox(this, hot ? m_hBg : m_bg, hot ? m_hBorder : m_border, m_radius);
        QToolButton::paintEvent(ev);
    }
private:
    QColor m_bg = Qt::transparent, m_border = Qt::transparent;
    QColor m_hBg = Qt::transparent, m_hBorder = Qt::transparent;
    qreal m_radius = 6.0;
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
        m_font = PanelFont(12);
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
            /* 对勾坐标系以方框左上角为原点（旧值直接用控件坐标，垂直偏移出框外）。 */
            p.setPen(QPen(m_accent, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            const QPointF o = r.topLeft();
            p.drawLine(o + QPointF(3.1, 6.5), o + QPointF(5.4, 9.2));
            p.drawLine(o + QPointF(5.4, 9.2), o + QPointF(10.0, 3.2));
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

/* AI 输入框高度口径（与旧前端 .ai-input 的 min-height 22 / max-height 132 对齐）：
   13px 字体单行实测 18px（QTextLayout 行高，比 QFontMetrics::lineSpacing() 的 17.3 取整高 1px），
   上下再留 6px 呼吸；132 ≈ 7 行封顶，再多就交给内部纵向滚动条。 */
constexpr int kAiInputMinH = 24;
constexpr int kAiInputMaxH = 132;
constexpr int kAiInputVSpace = 6;

/* 面板内纵向滚动条：自绘抗锯齿胶囊滑块（悬停/拖动加深），不用原生样式，也不靠 QSS 圆角
   （QSS 的 border-radius 无抗锯齿、拐角有台阶）。QScrollBar 基类照旧管拖拽/翻页命中，
   滑块矩形取自 style()->subControlRect（与 QSS 的 min-height 等规则同一份几何），
   绘制只在这个矩形里缩一圈画圆角 —— 命中区与画面一致。 */
class AiScrollBar : public QScrollBar {
public:
    explicit AiScrollBar(QWidget* parent = nullptr) : QScrollBar(Qt::Vertical, parent) {
        setObjectName(QStringLiteral("aiScrollBar"));
        setFocusPolicy(Qt::NoFocus);
        setFixedWidth(10);
    }
    void SetColors(const QColor& idle, const QColor& hover, const QColor& press) {
        m_idle = idle;
        m_hover = hover;
        m_press = press;
        update();
    }
    QSize sizeHint() const override { return QSize(10, QScrollBar::sizeHint().height()); }
    QSize minimumSizeHint() const override { return QSize(10, 24); }

protected:
    void enterEvent(QEnterEvent* e) override {
        m_hovered = true;
        update();
        QScrollBar::enterEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        m_hovered = false;
        update();
        QScrollBar::leaveEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        QStyleOptionSlider opt;
        initStyleOption(&opt);
        const QRect slider = style()->subControlRect(QStyle::CC_ScrollBar, &opt,
                                                     QStyle::SC_ScrollBarSlider, this);
        if (slider.isEmpty()) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(isSliderDown() ? m_press : (m_hovered ? m_hover : m_idle));
        QRectF pill = QRectF(slider).adjusted(2, 2, -2, -2);
        if (pill.height() < 20) {   /* 超长文本时别把滑块缩成一条看不清的线 */
            const qreal cy = pill.center().y();
            pill.setTop(cy - 10);
            pill.setBottom(cy + 10);
        }
        const qreal r = pill.width() / 2.0;
        p.drawRoundedRect(pill, r, r);
    }

private:
    QColor m_idle = QColor(90, 100, 120, 90);
    QColor m_hover = QColor(90, 100, 120, 170);
    QColor m_press = QColor(90, 100, 120, 220);
    bool m_hovered = false;
};

/* 输入框：Enter 发送 / Shift+Enter 换行；不做 Q_OBJECT，避免 moc。 */
class AiInputEdit : public QPlainTextEdit {
public:
    std::function<void()> onSend;
    std::function<void(bool)> onFocusChange;
    std::function<void()> onResize;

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

    /* 宽度变了会重新折行（行数变 → 高度得跟着变），通知面板重新算高度。 */
    void resizeEvent(QResizeEvent* ev) override {
        QPlainTextEdit::resizeEvent(ev);
        if (onResize) onResize();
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
    ~AiPanelWidget() override { ClearRenderCaches(); }
    AiPanelWidget(AiSess* sess, QWidget* parent) : QWidget(parent), m_sess(sess) {
        setObjectName(QStringLiteral("aiPanel"));
        setAttribute(Qt::WA_StyledBackground, true);
        setAutoFillBackground(false);
        setFocusPolicy(Qt::StrongFocus);
        /* 整棵面板控件树共用与主窗口同口径的字体（清晰度/字重见 PanelFont）。 */
        setFont(PanelFont(13));
        m_pal = MakePal(sess, true);
        m_mdCss = MarkdownCss();
        BuildUi();
        /* 面板内所有编辑框改用自绘中文右键菜单（屏蔽 Qt 默认英文菜单）：
           输入框、设置页各输入项（AaLineEdit / AaPlainTextEdit）都在 BuildUi 里建好了。 */
        for (QPlainTextEdit* e : findChildren<QPlainTextEdit*>()) AttachEditorMenu(e);
        for (QLineEdit* e : findChildren<QLineEdit*>()) AttachEditorMenu(e);
        m_lastBuild.start();
        m_throttle.setSingleShot(true);
        m_throttle.setInterval(100);
        connect(&m_throttle, &QTimer::timeout, this, [this] {
            m_pending = false;
            RunSync();
        });
        m_liveReflowTimer.setSingleShot(true);
        m_liveReflowTimer.setInterval(0);
        connect(&m_liveReflowTimer, &QTimer::timeout, this, [this] {
            ApplyLiveWidthReflow();
        });
        m_widthSettleTimer.setSingleShot(true);
        m_widthSettleTimer.setInterval(150);
        connect(&m_widthSettleTimer, &QTimer::timeout, this, [this] {
            FinalizeWidthReflow();
        });
    }

    void FocusInput() { m_input->setFocus(Qt::OtherFocusReason); }

    /* 回归设施（--grab-ai tools）：展开当前会话所有过程面板、工具组与明细卡，只改面板视图缓存。 */
    void DevExpandTools() {
        if (!m_sess) return;
        const QString cid = QString::number(static_cast<qulonglong>(m_sess->curId));
        size_t i = 0;
        while (i < m_sess->msgs.size()) {
            if (m_sess->msgs[i].role == 0) { ++i; continue; }
            const size_t start = i;
            size_t end = start;
            while (end < m_sess->msgs.size() && m_sess->msgs[end].role != 0) ++end;
            m_turnLogOpen.insert(cid + QStringLiteral(":") + QString::number(static_cast<qulonglong>(start)), true);
            for (size_t k = start; k < end; ++k)
                for (AiToolStep& st : m_sess->msgs[k].steps) st.open = true;
            i = end;
        }
        size_t j = 0;
        while (j < m_sess->msgs.size()) {
            if (m_sess->msgs[j].role != 2 || m_sess->msgs[j].steps.empty()) { ++j; continue; }
            size_t r = j;
            while (r < m_sess->msgs.size() && m_sess->msgs[r].role == 2 && !m_sess->msgs[r].steps.empty()) ++r;
            m_toolOpen.insert(cid + QStringLiteral(":") + QString::number(static_cast<qulonglong>(j)), true);
            j = r;
        }
        m_forceBuild = true;
        SyncNow();
    }

    /* 回归设施（--grab-ai 抓帧）：载入最近一条历史会话 (按最后活动时间)，只读。 */
    void DevLoadLatestConv() {
        if (!m_sess || m_sess->sending) return;
        unsigned long long id = 0;
        long long best = -1;
        for (const AiConvRef& r : g_hist) {
            if (r.id && r.t >= best) {
                id = r.id;
                best = r.t;
            }
        }
        if (id) LoadConv(id);
    }

    /* 回归设施（--grab-ai mm-<kind>）：在对话顶部插一张示例 mermaid 卡，便于目检；
       不改 m_sess->msgs，下次 Sync 重建即消失，不落盘。 */
    void ShowMermaidDemo(const QString& kind) {
        if (!m_sess || !m_thread || !m_threadLayout) return;
        QString sample;
        if (kind == QLatin1String("xychart")) {
            sample = QStringLiteral(
                "xychart-beta\n"
                "    title \"2026-12-23 各小时改动文件数(用户文件)\"\n"
                "    x-axis [\"0时\", \"1时\", \"2时\", \"3时\", \"4时\", \"5时\", \"6时\", \"7时\", \"8时\", \"9时\"]\n"
                "    y-axis \"文件数\" 0 --> 1200\n"
                "    bar [12, 29, 20, 5, 0, 1, 31, 85, 16, 14]\n"
                "    line [12, 29, 20, 5, 0, 1, 31, 85, 16, 14]");
        } else if (kind == QLatin1String("pie")) {
            sample = QStringLiteral(
                "pie showData\n"
                "    title 文件类型占比\n"
                "    \"文档\" : 42\n"
                "    \"图片\" : 28\n"
                "    \"视频\" : 15\n"
                "    \"压缩包\" : 9\n"
                "    \"其他\" : 6");
        } else if (kind == QLatin1String("treemap")) {
            sample = QStringLiteral(
                "treemap-beta\n"
                "\"工作\"\n"
                "    \"方案\" : 32\n"
                "    \"报表\" : 18\n"
                "    \"会议记录\" : 9\n"
                "\"学习\"\n"
                "    \"笔记\" : 21\n"
                "    \"电子书\" : 14\n"
                "\"娱乐\"\n"
                "    \"照片\" : 26\n"
                "    \"音乐\" : 12");
        } else if (kind == QLatin1String("timeline")) {
            sample = QStringLiteral(
                "timeline\n"
                "    title 项目演进\n"
                "    section 2024\n"
                "        立项 : 需求调研 : 原型设计\n"
                "        开发 : 核心功能 : 内部测试\n"
                "    section 2025\n"
                "        发布 : 正式上线 : 用户反馈收集");
        } else if (kind == QLatin1String("flow")) {
            sample = QStringLiteral(
                "flowchart TD\n"
                "    A[收到搜索请求] --> B{关键词为空?}\n"
                "    B -->|是| C[返回最近文件]\n"
                "    B -->|否| D[拆词并匹配索引]\n"
                "    D --> E{命中数量}\n"
                "    E -->|超过 1000| F[提示缩小范围]\n"
                "    E -->|正常| G[按时间排序展示]");
        } else if (kind == QLatin1String("state")) {
            sample = QStringLiteral(
                "stateDiagram-v2\n"
                "    [*] --> 空闲\n"
                "    空闲 --> 解析中: 发送消息\n"
                "    解析中 --> 调用工具: 需要数据\n"
                "    调用工具 --> 解析中: 返回结果\n"
                "    解析中 --> 空闲: 输出完成");
        } else if (kind == QLatin1String("seq")) {
            sample = QStringLiteral(
                "sequenceDiagram\n"
                "    participant U as 用户\n"
                "    participant A as AI 助手\n"
                "    participant E as 索引引擎\n"
                "    U->>A: 找出上周修改的文档\n"
                "    A->>E: run_search(时间, 扩展名)\n"
                "    E-->>A: 返回 12 条结果\n"
                "    Note over A,E: 结果来自本地索引\n"
                "    A-->>U: 列出文件并给出链接");
        } else if (kind == QLatin1String("gantt")) {
            sample = QStringLiteral(
                "gantt\n"
                "    title 交付计划\n"
                "    dateFormat YYYY-MM-DD\n"
                "    section 设计\n"
                "    需求梳理 :a1, 2025-01-06, 4d\n"
                "    交互设计 :a2, after a1, 5d\n"
                "    section 研发\n"
                "    前端实现 :b1, after a2, 7d\n"
                "    联调测试 :done, b2, after b1, 4d");
        } else if (kind == QLatin1String("mind")) {
            sample = QStringLiteral(
                "mindmap\n"
                "  root((文件整理))\n"
                "    按类型\n"
                "      文档\n"
                "      图片\n"
                "      压缩包\n"
                "    按时间\n"
                "      今天\n"
                "      上周\n"
                "    按大小\n"
                "      大文件\n"
                "      重复文件");
        } else if (kind == QLatin1String("quadrant")) {
            sample = QStringLiteral(
                "quadrantChart\n"
                "    title 优先级评估\n"
                "    x-axis 低影响 --> 高影响\n"
                "    y-axis 低紧急 --> 高紧急\n"
                "    quadrant-1 立即处理\n"
                "    quadrant-2 计划安排\n"
                "    quadrant-3 暂缓\n"
                "    quadrant-4 授权他人\n"
                "    备份方案: [0.75, 0.85]\n"
                "    清理缓存: [0.30, 0.65]\n"
                "    整理桌面: [0.25, 0.25]\n"
                "    升级插件: [0.80, 0.35]");
        } else {
            return;
        }
        const int maxW = std::max(160, width() - 48);
        if (QWidget* card = MakeMermaidCard(QStringLiteral("mermaid"), sample, maxW, m_thread)) {
            if (m_threadLayout->count() > 0 && m_threadLayout->itemAt(0)->widget())
                m_threadLayout->insertWidget(0, card, 0, Qt::AlignHCenter);
            else
                m_threadLayout->addWidget(card, 0, Qt::AlignHCenter);
            m_thread->adjustSize();
        }
    }

    QSize minimumSizeHint() const override { return QSize(0, 0); }
    QSize sizeHint() const override { return QSize(0, 0); }

    void ApplySkin() {
        if (!m_sess) return;
        ClearRenderCaches();
        m_pal = MakePal(m_sess, false);
        m_mdCss = MarkdownCss();
        setStyleSheet(PanelCss());
        if (m_composerBox)
            static_cast<AaFrame*>(m_composerBox)->SetBox(
                m_pal.raised, (m_input && m_input->hasFocus()) ? Ac(m_pal.accent, 150) : Ac(m_pal.text, 28), 14);
        if (m_pendBar)
            static_cast<AaFrame*>(m_pendBar)->SetBox(Ac(m_pal.accent, 33), Ac(m_pal.accent, 140), 9);
        if (m_toast) m_toast->SetBox(m_pal.raised, Ac(m_pal.text, 56), 10);
        StyleAaPendButtons();
        StyleAaUsageBox();
        StyleAaLightbox();
        RefreshConfigPalette();
        UpdateInputPalette();
        RefreshChrome();
        m_forceBuild = true;
        if (m_historyVisible) {
            /* 历史侧栏开着时底图是旧皮肤的快照：立刻按新皮肤重建，再关-开一次
               让 ToggleHistory 重新抓一张新底图（并刷新条目配色）。 */
            SyncNow();
            ToggleHistory();
            QApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 10);
            ToggleHistory();
            return;
        }
        Sync();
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
            m_lastChromeSig = BuildChromeSig();
            if (m_historyVisible) RefreshHistory();
            return;
        }
        if (m_lastBuild.isValid() && m_lastBuild.elapsed() < 100) {
            m_pending = true;
            if (!m_throttle.isActive()) m_throttle.start();
            return;
        }
        RunSync();
    }

    /* 节流闸放行后的实际同步：结构键没变（流式只在末条正文/推理上增长）走尾部增量，
       其余（新增消息/工具步骤/换会话/发送态切换）走全量重建。 */
    void RunSync() {
        if (!m_sess) return;
        const QString key = BuildChatKey();
        const QString shape = BuildChatShapeKey();
        if (!m_forceBuild && shape == m_lastShapeKey && m_tailValid &&
            m_tailMsgIdx + 1 == m_sess->msgs.size()) {
            SyncTail(key, shape);
            return;
        }
        SyncNow();
    }

    /* ── 流式尾部增量（上下文长时不卡、不闪）──────────────────────────
       旧实现每 100ms 把整条 transcript 拆了重建：历史轮数一多，每拍都要重新
       Markdown 解析/链接化/建控件，肉眼就是整面板闪一下＋卡顿。
       结构键相同（只有末条助手正文、推理在增长）时改为只动尾部：
         ① 推理正文 setText（已有 label 就地换文字）；
         ② 末尾气泡整颗换新（RebuildTailBubble）——**不做同浏览器原地 setHtml**：
            2026-12-25 实锤，反复对同一个 QTextBrowser setHtml 灌流式中间态后，
            该气泡（连完成后的整面板）会整块掉进宋体回退（字体很不对）；
            每拍新建气泡（MakeMarkdownBubble → MakeHtmlView 全新 QTextBrowser）则
            字体恒为 PanelFont（Segoe UI + YaHei UI）。只重建这一颗气泡，历史不动。
       前置校验（视口宽变了 = 滚动条挤窄 → 交回全量重建统一列宽）。 */
    void SyncTail(const QString& key, const QString& shape) {
        if (!m_sess || m_sess->msgs.empty() || !m_tailValid || !m_tailBubble || !m_tailCol ||
            m_tailMsgIdx + 1 != m_sess->msgs.size()) {
            SyncNow();
            return;
        }
        const int vpW = m_scroll ? std::max(m_scroll->viewport()->width(), m_scroll->width()) : width();
        const int maxW = std::max(160, (vpW > 80 ? vpW : width()) - 24 - 36);
        if (maxW != m_tailMaxW) {
            SyncNow();
            return;
        }
        AiMsg& fm = m_sess->msgs[m_tailMsgIdx];
        m_lastKey = key;
        m_lastShapeKey = shape;
        m_lastBuild.restart();
        m_forceBuild = false;

        QScrollBar* sb = m_scroll ? m_scroll->verticalScrollBar() : nullptr;
        const bool atBottom = sb && sb->maximum() - sb->value() <= 12;
        const int oldValue = sb ? sb->value() : 0;

        if (m_tailReason && !fm.reason.empty()) m_tailReason->setText(ReasoningBodyHtml(fm.reason));

        RebuildTailBubble();
        if (m_thread) m_thread->adjustSize();

        const QString chrome = BuildChromeSig();
        if (chrome != m_lastChromeSig) {
            m_lastChromeSig = chrome;
            RefreshChrome();
            UpdatePendBar();
        }
        RaiseOverlays();
        if (sb) {
            QTimer::singleShot(0, this, [this, atBottom, oldValue] {
                if (!m_scroll) return;
                QScrollBar* b = m_scroll->verticalScrollBar();
                b->setValue(atBottom ? b->maximum() : std::min(oldValue, b->maximum()));
                RaiseOverlays();
            });
        }
    }

    /* 记录「最后一个助手气泡」的增量更新绑定（BuildThread 每轮开头清空）。 */
    void BindTailBubble(QWidget* bubble, QWidget* col, QVBoxLayout* colLay, int maxW, size_t mi) {
        if (!bubble || !col || !colLay) return;
        m_tailBubble = bubble;
        m_tailCol = col;
        m_tailMaxW = maxW;
        m_tailMsgIdx = mi;
        m_tailValid = true;
    }

    /* 推理卡正文 HTML（初次构建与流式增量共用同一格式）。 */
    QString ReasoningBodyHtml(const std::wstring& reason) const {
        const QColor reasonCol = Mix(m_pal.secondary, m_pal.tertiary, 0.62);
        return QStringLiteral("<div style=\"color:%1;font-size:12px;line-height:1.65\">%2</div>")
            .arg(Hex(reasonCol), TextBlock(reason));
    }

    /* 流式每拍只换末尾这一颗气泡（MakeMarkdownBubble 全新建控件/文档），其余历史不动。 */
    void RebuildTailBubble() {
        auto* col = m_tailCol.data();
        QWidget* old = m_tailBubble.data();
        if (!m_sess || !col || !old || m_tailMsgIdx >= m_sess->msgs.size()) return;
        auto* lay = qobject_cast<QVBoxLayout*>(col->layout());
        if (!lay) return;
        const int idx = lay->indexOf(old);
        if (idx < 0) return;
        AiMsg& fm = m_sess->msgs[m_tailMsgIdx];
        QWidget* nb = MakeMarkdownBubble(fm.text, m_tailMaxW, fm.err, col);
        lay->insertWidget(idx, nb);
        lay->removeWidget(old);
        old->removeEventFilter(this);
        for (QObject* child : old->findChildren<QObject*>()) child->removeEventFilter(this);
        old->hide();
        old->setParent(nullptr);
        old->deleteLater();
        nb->show();
        BindTailBubble(nb, col, lay, m_tailMaxW, m_tailMsgIdx);
    }

    /* 拖宽轻量重排：把已有气泡外框、内部 QTextBrowser 文档折行、代码卡/搜索胶囊宽度
       按新列宽就地改一遍；外框高度按子件实测高重算。不解析 Markdown、不新建控件。 */
    /* 拖宽实时就地折行（2026-12-25 15:57 改版）：
       宽度变化只改现有控件的宽高与 maximumWidth，永不走 SyncNow/BuildThread 全量重建，
       也不再用静态位图顶替内容（用户要看着文字宽度实时跟随面板宽度变化）。
       全部受 maxW 约束的外容器（助手列 col / 用户列 col / aiTurnLog / 推理卡 / 步骤卡 /
       工具组）工厂里打了 aiWMax 标记并缓存进 m_maxWList，每次实时重排同步放开/收紧其
       maximumWidth（只改气泡 fixedWidth 不改外容器上限曾导致右侧空出一大块）。 */
    void RebuildWidthCache() {
        m_bubbleList.clear();
        m_maxWList.clear();
        if (!m_thread) return;
        for (QFrame* f : m_thread->findChildren<QFrame*>(QStringLiteral("aiBubble")))
            m_bubbleList.append(QPointer<QFrame>(f));
        for (QWidget* w : m_thread->findChildren<QWidget*>()) {
            if (w->property("aiWMax").toBool()) m_maxWList.append(QPointer<QWidget>(w));
        }
    }

    void ApplyWidthReflowCore(int newMaxW, bool visibleOnly) {
        int yTop = -1000000, yBot = 10000000;
        if (visibleOnly && m_scroll) {
            QScrollBar* sb = m_scroll->verticalScrollBar();
            const int sy = sb ? sb->value() : 0;
            yTop = sy - 80;
            yBot = sy + m_scroll->viewport()->height() + 80;
        }
        if (!m_thread || !m_threadLayout) return;
        for (const QPointer<QWidget>& pw : m_maxWList) {
            if (pw && pw->maximumWidth() != newMaxW) pw->setMaximumWidth(newMaxW);
        }
        for (const QPointer<QFrame>& pf : m_bubbleList) {
            QFrame* f = pf.data();
            if (!f) continue;
            if (visibleOnly) {
                const int fy = f->mapTo(m_thread, QPoint(0, 0)).y();
                if (fy + f->height() < yTop || fy > yBot) continue;
            }
            QVBoxLayout* lay = qobject_cast<QVBoxLayout*>(f->layout());
            if (!lay) continue;
            const int padX = lay->contentsMargins().left();
            const int avail = std::max(36, newMaxW - padX * 2);
            const int idealW = f->property("aiIdealW").isValid() ? f->property("aiIdealW").toInt() : -1;
            const int innerW = idealW > 0 ? std::max(36, std::min(idealW, avail)) : avail;
            const int newOuterW = innerW + padX * 2;

            for (int i = 0; i < lay->count(); ++i) {
                QLayoutItem* item = lay->itemAt(i);
                QWidget* w = item ? item->widget() : nullptr;
                if (!w) continue;
                const QString nm = w->objectName();
                if (nm == QLatin1String("aiBubbleText")) {
                    auto* tb = qobject_cast<QTextBrowser*>(w);
                    if (!tb || !tb->document()) continue;
                    QTextDocument* doc = tb->document();
                    if (doc->textWidth() != innerW) doc->setTextWidth(innerW);
                    const int h = std::max(16, static_cast<int>(std::ceil(doc->size().height())));
                    if (tb->width() != innerW || tb->height() != h) tb->setFixedSize(innerW, h);
                } else if (nm == QLatin1String("aiCodeCard")) {
                    if (w->width() != innerW) {
                        w->setFixedWidth(innerW);
                        if (w->layout()) w->layout()->activate();
                    }
                } else if (nm == QLatin1String("aiChip")) {
                    FitSearchChipWidth(w, innerW);
                }
            }
            int h = lay->contentsMargins().top() + lay->contentsMargins().bottom();
            int cnt = 0;
            for (int i = 0; i < lay->count(); ++i) {
                QLayoutItem* item = lay->itemAt(i);
                QWidget* cw = item ? item->widget() : nullptr;
                if (!cw) continue;
                if (cnt++) h += lay->spacing();
                h += cw->height();
            }
            const int finalH = std::max(16, h);
            if (f->width() != newOuterW || f->height() != finalH)
                f->setFixedSize(newOuterW, finalH);
            f->setProperty("aiBaseOuterW", newOuterW);
            f->setProperty("aiBaseMaxW", newMaxW);
        }
        m_threadLayout->invalidate();
        m_thread->adjustSize();
    }

    int CurrentBubbleMaxW() const {
        if (!m_scroll) return std::max(160, width() - 24 - 36);
        const int vpW = qMax(m_scroll->viewport()->width(), m_scroll->width());
        return std::max(160, (vpW > 80 ? vpW : width()) - 24 - 36);
    }

    void ApplyLiveWidthReflow() {
        if (!m_thread || !m_scroll || m_rebuildingThread) return;
        QScrollBar* sb = m_scroll->verticalScrollBar();
        const bool atBottom = sb && sb->maximum() - sb->value() <= 12;
        const int oldValue = sb ? sb->value() : 0;
        ApplyWidthReflowCore(CurrentBubbleMaxW(), true);
        if (sb) sb->setValue(atBottom ? sb->maximum() : std::min(oldValue, sb->maximum()));
    }

    void FinalizeWidthReflow() {
        m_liveReflowTimer.stop();
        m_widthSettleTimer.stop();
        if (!m_thread || !m_scroll || m_rebuildingThread) return;
        RebuildWidthCache();
        QScrollBar* sb = m_scroll->verticalScrollBar();
        const bool atBottom = sb && sb->maximum() - sb->value() <= 12;
        const int oldValue = sb ? sb->value() : 0;
        ApplyWidthReflowCore(CurrentBubbleMaxW(), false);
        FitStepLabels();
        if (sb) sb->setValue(atBottom ? sb->maximum() : std::min(oldValue, sb->maximum()));
        m_lastReflowW = width();
        RaiseOverlays();
    }

protected:
    void resizeEvent(QResizeEvent* ev) override {
        QWidget::resizeEvent(ev);
        if (width() <= 0 || height() <= 0) return;
        /* 不再 setMask 圆角：蒙版会让 Windows 把整棵面板的文字退成灰度抗锯齿（发虚）；
           宿主窗口自身由系统圆角裁切，面板四角保持直角不影响观感。 */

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
        if (m_statusText) m_statusText->setVisible(width() >= 440);
        UpdateComposerCompact();
        if (m_filePolicy) UpdatePolicyLabels();
        PositionToast();

        /* 拖预览面板分隔条改宽时每像素都会触发这里：旧做法直接 m_forceBuild 把整棵
           transcript 拆光重建（实测单次约 140~170ms），拖起来像幻灯片。改为立即「就地改
           现有气泡外框/文档/代码卡宽度」（不重解 Markdown、不建控件），全量统一重建
           （图表/代码卡、工具明细测高等）放到停手 120ms 后只做一次。 */
        if (m_thread && m_lastThreadWidth > 0 && width() != m_lastReflowW) {
            m_lastReflowW = width();
            m_liveReflowTimer.start();
            m_widthSettleTimer.start();
        }
    }

private:
    struct Palette {
        QColor bg, raised, text, secondary, tertiary, accent, cyan, emerald, amber, pink;
        QColor userAccent, border, overlay, divider, hover, sideBg;
    };

    static QColor Col(const AiColor& c, const QColor& fallback) {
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

    /* 浅色皮肤判定：按背景相对亮度（Rec.709 权重），供派生浅底深字/深底浅字。 */
    bool IsLightSkin() const {
        return m_pal.bg.red() * 0.2126 + m_pal.bg.green() * 0.7152 +
                   m_pal.bg.blue() * 0.0722 >
               140.0;
    }

    /* 链接色要一眼可辨且随皮肤走：深底用亮青蓝；浅底必须压暗，否则白底上几乎看不见。 */
    QColor LinkColor() const {
        return IsLightSkin() ? Mix(m_pal.accent, QColor(0, 0, 0), 0.86)
                             : Mix(m_pal.cyan, QColor(255, 255, 255), 0.80);
    }

    /* 正文色统一用最外层 <div style="color:..."> 注入：QTextDocument 不认 body{color}
       这类继承色，纯文本（无 <p>）更会直接落到控件调色板上；显式 div 对两者都稳。 */
    QString ColorWrap(const QString& html, const QColor& fg) const {
        return QStringLiteral("<div style=\"color:%1;\">%2</div>").arg(Hex(fg), html);
    }

    /* 给普通链接在 <a> 内包一层带颜色的 <span>：Qt 富文本对 <a> 自身的 color
       样式/调色板 Link 角色支持不稳定（浅色皮肤下会沿用旧的亮青，几乎看不清），
       但 <a> 内部的 span 颜色一定能生效，且不破坏 href 点击。 */
    QString StyleHyperlinks(const QString& html) const {
        static const QRegularExpression re(QStringLiteral(R"RE(<a\b([^>]*)>(.*?)</a>)RE"),
                                           QRegularExpression::CaseInsensitiveOption |
                                               QRegularExpression::DotMatchesEverythingOption);
        static const QRegularExpression innerColorRe(
            QStringLiteral(R"RE(color\s*:\s*[^;"']+;?)RE"),
            QRegularExpression::CaseInsensitiveOption);
        QString out;
        int last = 0;
        const QString open = QStringLiteral("<a$1><span style=\"color:%1;text-decoration:underline;\">$2</span></a>")
                                 .arg(Hex(LinkColor()));
        const QRegularExpression rep(re);
        QRegularExpressionMatchIterator it = rep.globalMatch(html);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            out += html.mid(last, static_cast<int>(m.capturedStart()) - last);
            /* 已有自绘内联样式（搜索胶囊/路径链接）的不再包 span，避免冲掉它们自己的配色。 */
            if (m.captured(1).contains(QLatin1String("style="), Qt::CaseInsensitive)) {
                out += m.captured(0);
            } else {
                /* fromMarkdown 会在 <a> 内部自带一层 <span style=" color:#d1e7e9;">（Qt 默认浅灰青链接色），
                   优先级高于外层 span → 白底上几乎看不见。剥掉内层 span 的 color 声明，让外层
                   LinkColor() 生效（纯字符串处理，不再用昂贵的逐片段 cursor mergeCharFormat）。 */
                QString inner = m.captured(2);
                inner.remove(innerColorRe);
                out += QString(open).replace(QStringLiteral("$1"), m.captured(1))
                             .replace(QStringLiteral("$2"), inner);
            }
            last = static_cast<int>(m.capturedEnd());
        }
        if (last == 0) return html;
        out += html.mid(last);
        return out;
    }

    /* QTextDocument 不认 body{color} 这类继承色：正文默认色实际来自 QTextBrowser 的
       QPalette::Text，链接来自 QPalette::Link。换肤后必须显式重设，否则浅色皮肤下正文
       仍是系统/旧皮肤的浅字，白底白字整段看不见。 */
    void TintBrowser(QTextBrowser* b, const QColor& fg) const {
        if (!b) return;
        QPalette pal = b->palette();
        pal.setColor(QPalette::Text, fg);
        pal.setColor(QPalette::WindowText, fg);
        pal.setColor(QPalette::Base, Qt::transparent);
        pal.setColor(QPalette::Window, Qt::transparent);
        pal.setColor(QPalette::Link, LinkColor());
        pal.setColor(QPalette::LinkVisited, LinkColor());
        b->setPalette(pal);
        /* 链接色由外层保证，不再逐片段 mergeCharFormat（每次 merge 都触发文档重排，白花十几 ms）：
           StyleHyperlinks 在字符串层已剥掉 fromMarkdown 内层 span 的默认浅色 color 并包上
           LinkColor() 外 span；PathAnchor/SearchAnchor 自带内联 style；另有 CSS a{color} 与 QPalette::Link。
           注意不能删掉 StyleHyperlinks 里剥内层 color 那步——fromMarkdown 的 <a> 内层 span 自带 #d1e7e9。 */
    }

    QString MarkdownCss() const {
        const QColor linkCol = LinkColor();
        return QStringLiteral(
                   "body{color:%1;font-family:'Segoe UI','Microsoft YaHei UI','Microsoft YaHei',"
                   "'PingFang SC','Noto Sans CJK SC',sans-serif;font-size:13px;}"
                   "p{margin:0 0 8px;}p:last-child{margin-bottom:0;}"
                   "ul,ol{margin:4px 0 8px;padding-left:20px;}li{margin:3px 0;}"
                   "strong{font-weight:600;color:%1;}em{color:%1;}"
                   "s,del{color:%2;text-decoration:line-through;}"
                   "a{color:%4;text-decoration:underline;}"
                   "code{background-color:%5;color:%6;font-family:Consolas,'Cascadia Mono',monospace;"
                   "font-size:12px;}"
                   "pre{background-color:%7;border:1px solid %3;padding:8px 10px;white-space:pre-wrap;"
                   "font-family:Consolas,'Cascadia Mono',monospace;font-size:12px;}"
                   "blockquote{margin:8px 0;padding:6px 12px;border-left:3px solid %8;"
                   "background-color:%9;color:%2;}"
                   "h1,h2,h3,h4{margin:12px 0 6px;font-weight:600;}"
                   "h1{font-size:17px;border-bottom:1px solid %3;padding-bottom:5px;}"
                   "h2{font-size:15.5px;}h3{font-size:14.5px;}h4{font-size:13.5px;}h5,h6{margin:8px 0 5px;}"
                   "table{width:100%;border-collapse:collapse;font-size:12px;}"
                   "th,td{padding:7px 10px;border:1px solid %10;text-align:left;vertical-align:top;}"
                   "th{background-color:%11;color:%1;font-weight:600;}"
                   "hr{border:0;height:1px;background-color:%3;}")
            .arg(Hex(m_pal.text), Hex(m_pal.secondary), Hex(m_pal.divider), Hex(linkCol),
                 Rgba(m_pal.accent, 34), Hex(Mix(m_pal.accent, m_pal.text, 0.8)),
                 Rgba(m_pal.text, 12), Rgba(m_pal.accent, 140), Rgba(m_pal.accent, 18),
                 Rgba(m_pal.text, 34), Rgba(m_pal.text, 14));
    }

    /* 表格统一外观：Qt 的 Markdown 导入给的是无内边距 + 亮色格线的表格，塞进窄气泡里
       文字贴着格线非常粗糙。这里在文档层直接改 QTextTable 格式：细格线、7px 内边距、
       表头行浅底、列宽按内容长度分配（短列不再被均分挤成竖排）。 */
    void StyleTables(QTextDocument* doc) const {
        if (!doc) return;
        const QColor line = QColor(m_pal.text.red(), m_pal.text.green(), m_pal.text.blue(), 30);
        const QColor headBg = QColor(m_pal.text.red(), m_pal.text.green(), m_pal.text.blue(), 14);
        QVector<QTextFrame*> stack;
        stack.append(doc->rootFrame());
        while (!stack.isEmpty()) {
            QTextFrame* f = stack.takeLast();
            const QList<QTextFrame*> kids = f->childFrames();
            for (QTextFrame* c : kids) {
                auto* t = qobject_cast<QTextTable*>(c);
                if (!t) {
                    stack.append(c);
                    continue;
                }
                QTextTableFormat tf = t->format();
                tf.setBorder(1);
                tf.setBorderBrush(QBrush(line));
                tf.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
                tf.setCellSpacing(0);
                tf.setCellPadding(6);
                const int cols = t->columns();
                if (cols > 0 && cols <= 12) {
                    QVector<double> w(cols, 4.0);
                    for (int r = 0; r < t->rows(); ++r) {
                        for (int cc = 0; cc < cols; ++cc) {
                            const QTextTableCell cell = t->cellAt(r, cc);
                            QTextCursor cur = cell.firstCursorPosition();
                            const int start = cur.position();
                            const int end = cell.lastCursorPosition().position();
                            if (end > start) {
                                cur.setPosition(end, QTextCursor::KeepAnchor);
                            }
                            const QString txt = cur.selectedText();
                            double len = 0.0;
                            for (const QChar ch : txt)
                                len += (ch.unicode() >= 0x2E80 ? 2.0 : 1.0);
                            w[cc] = std::max(w[cc], std::min(22.0, len));
                        }
                    }
                    QVector<double> pct(cols, 0.0);
                    double total = 0.0;
                    for (int i = 0; i < cols; ++i) total += w[i];
                    double acc = 0.0;
                    for (int i = 0; i < cols; ++i) {
                        const double base = total > 0 ? w[i] / total : 1.0 / cols;
                        pct[i] = std::clamp(base, 0.36, 0.55);
                        acc += pct[i];
                    }
                    if (acc > 0) {
                        QList<QTextLength> widths;
                        for (int i = 0; i < cols; ++i)
                            widths.append(QTextLength(QTextLength::PercentageLength, pct[i] * 100.0 / acc));
                        tf.setColumnWidthConstraints(widths);
                    }
                }
                t->setFormat(tf);
                if (t->rows() > 0) {
                    for (int cc = 0; cc < cols; ++cc) {
                        QTextTableCell cell = t->cellAt(0, cc);
                        QTextCharFormat cf = cell.format();
                        cf.setBackground(headBg);
                        cell.setFormat(cf);
                    }
                }
            }
        }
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
        const QColor lc = LinkColor();   /* 与 Markdown 链接同色，随皮肤明暗切换 */
        return QStringLiteral(
                   "<a href=\"%1\" style=\"color:%2;text-decoration:underline;\" "
                   "title=\"点击打开 · 右键更多操作\">%3</a>")
            .arg(href, Hex(lc), Esc(path));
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

        auto* chip = new AaClickableFrame(parent);
        chip->setObjectName(QStringLiteral("aiChip"));
        chip->setCursor(Qt::PointingHandCursor);
        chip->setToolTip(QStringLiteral("点击执行搜索: ") + text +
                         QStringLiteral(" · 右键更多操作"));
        chip->SetBox(Ac(violet, 20), Ac(violet, 104), 8);
        chip->SetHoverBox(Ac(violet, 40), Ac(violet, 168));

        auto* row = new QHBoxLayout(chip);
        row->setContentsMargins(10, 0, 8, 0);
        row->setSpacing(7);
        auto* icon = MakeGlyphLabel(AiGlyph::Search, 14, violet, chip);
        row->addWidget(icon);

        auto* textLab = new QLabel(shown, chip);
        textLab->setObjectName(QStringLiteral("aiChipText"));
        const QFont f = PanelFont(12);
        textLab->setFont(f);
        textLab->setStyleSheet(QStringLiteral(
            "color:%1;background:transparent;font-family:Consolas,'Cascadia Mono',monospace;"
            "font-size:11.5px;").arg(Hex(m_pal.text)));
        textLab->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        row->addWidget(textLab);

        if (!mode.isEmpty()) {
            auto* modeLab = new QLabel(ModeLabel(mode), chip);
            modeLab->setObjectName(QStringLiteral("aiChipMode"));
            modeLab->setAlignment(Qt::AlignCenter);
            modeLab->setFixedHeight(17);
            modeLab->setStyleSheet(QStringLiteral(
                "color:%1;background:%2;border-radius:8px;padding:0 7px;font-size:9px;")
                                       .arg(Hex(Mix(violet, m_pal.text, 0.82)),
                                            Rgba(violet, 46)));
            modeLab->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            row->addWidget(modeLab);
        }

        auto* go = MakeGlyphLabel(AiGlyph::ArrowRight, 12, m_pal.tertiary, chip);
        row->addWidget(go);

        chip->setProperty("aiChipShown", shown);
        FitSearchChipWidth(chip, maxW);
        chip->onClick = [this, u] { RunActionSearch(u, true); };
        chip->onContext = [this, href](const QPoint& gp) { ShowSearchMenu(href, gp); };
        return chip;
    }

    /* 搜索胶囊定宽：必须用 textLab 应用完 QSS 后的真实字体测字宽（旧版用 PanelFont 测宽、
       QSS 却按 Consolas 渲染 → 固定宽偏小把末尾字直接切掉）；mode 徽标用 sizeHint() 实测宽
       （旧版写死 modeW=62，SQL 徽标右侧多出约 26px 空白）；不加 stretch，按固定占用精确求和，
       文字能放下就完整显示，放不下才带省略号 elide。构建与拖宽实时重排共用同一函数。 */
    void FitSearchChipWidth(QWidget* chip, int maxW) {
        if (!chip) return;
        auto* textLab = chip->findChild<QLabel*>(QStringLiteral("aiChipText"));
        if (!textLab) return;
        textLab->ensurePolished();
        const QString shown = chip->property("aiChipShown").isValid()
                                  ? chip->property("aiChipShown").toString()
                                  : textLab->text();
        const QFontMetricsF fm(textLab->font());
        QWidget* modeLab = chip->findChild<QWidget*>(QStringLiteral("aiChipMode"));
        int modePart = 0;
        if (modeLab) {
            modeLab->ensurePolished();
            modePart = 7 + std::max(1, int(std::ceil(modeLab->sizeHint().width())));
        }
        /* 与 row 布局逐项对应：左 margin 10 + 图标 14 + 间距 7 + [modePart] + 间距 7 + 箭头 12 + 右 margin 8 */
        const int fixedPart = 10 + 14 + 7 + modePart + 7 + 12 + 8;
        const int availText = std::max(24, maxW - fixedPart);
        const QString elided = fm.elidedText(shown, Qt::ElideRight, availText);
        const int textW = std::max(12, std::min(availText,
                                int(std::ceil(fm.horizontalAdvance(elided))) + 3));
        const int chipW = maxW >= 80 ? std::min(maxW, std::max(80, fixedPart + textW))
                                     : std::max(24, maxW);
        textLab->setText(elided);
        textLab->setFixedWidth(textW);
        chip->setFixedSize(chipW, 32);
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

    /* 正文气泡右键菜单 —— 取代 Qt 自带的英文菜单（Copy / Copy Link Location / Select All）：
       复制（需有选区）/ 复制全部 / 全选；光标压在未识别的链接（http 等）上时另给
       打开链接 / 复制链接地址。非阻塞 popup，样式与搜索/路径菜单同源（new QMenu(this)）。 */
    void ShowTextMenu(QTextBrowser* b, const QPoint& vpPos, const QString& href) {
        if (!b) return;
        const QPoint gp = b->viewport()->mapToGlobal(vpPos);
        const bool hasSel = b->textCursor().hasSelection();
        QMenu* menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        QAction* copy = menu->addAction(QStringLiteral("复制"));
        QAction* copyAll = menu->addAction(QStringLiteral("复制全部"));
        QAction* selAll = menu->addAction(QStringLiteral("全选"));
        copy->setEnabled(hasSel);
        const bool extLink = !href.isEmpty() && !href.startsWith(QStringLiteral("xjs://")) &&
                             !DecodePathHref(href, nullptr);
        QAction* openLink = nullptr;
        QAction* copyLink = nullptr;
        if (extLink) {
            menu->addSeparator();
            openLink = menu->addAction(QStringLiteral("打开链接"));
            copyLink = menu->addAction(QStringLiteral("复制链接地址"));
        }
        connect(copy, &QAction::triggered, this, [this, b] {
            b->copy();
            ShowToast(QStringLiteral("已复制"), false);
        });
        connect(copyAll, &QAction::triggered, this, [this, b] {
            QApplication::clipboard()->setText(b->toPlainText());
            ShowToast(QStringLiteral("已复制全部"), false);
        });
        connect(selAll, &QAction::triggered, this, [b] { b->selectAll(); });
        if (extLink) {
            connect(openLink, &QAction::triggered, this,
                    [href] { QDesktopServices::openUrl(QUrl(href)); });
            connect(copyLink, &QAction::triggered, this, [this, href] {
                QApplication::clipboard()->setText(href);
                ShowToast(QStringLiteral("链接已复制"), false);
            });
        }
        menu->popup(gp);
    }

    /* 输入框 / 设置项 / 代码卡的右键菜单 —— 同样取代 Qt 默认英文菜单：
       只读（代码卡）= 复制 / 复制全部 / 全选；
       可编辑 = 撤销 / 重做 / 剪切 / 复制 / 粘贴 / 删除 / 全选（按当前状态启用）。 */
    void ShowEditorMenu(QWidget* target, const QPoint& globalPos) {
        auto* plain = qobject_cast<QPlainTextEdit*>(target);
        auto* line = qobject_cast<QLineEdit*>(target);
        if (!plain && !line) return;
        const bool ro = plain ? plain->isReadOnly() : line->isReadOnly();
        const bool hasSel = plain ? plain->textCursor().hasSelection() : line->hasSelectedText();
        QMenu* menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        if (ro) {
            QAction* copy = menu->addAction(QStringLiteral("复制"));
            copy->setEnabled(hasSel);
            QAction* copyAll = menu->addAction(QStringLiteral("复制全部"));
            QAction* selAll = menu->addAction(QStringLiteral("全选"));
            connect(copy, &QAction::triggered, this, [this, plain, line] {
                if (plain) plain->copy();
                else line->copy();
                ShowToast(QStringLiteral("已复制"), false);
            });
            connect(copyAll, &QAction::triggered, this, [this, plain, line] {
                QApplication::clipboard()->setText(plain ? plain->toPlainText() : line->text());
                ShowToast(QStringLiteral("已复制全部"), false);
            });
            connect(selAll, &QAction::triggered, this, [plain, line] {
                if (plain) plain->selectAll();
                else line->selectAll();
            });
            menu->popup(globalPos);
            return;
        }
        QAction* undo = menu->addAction(QStringLiteral("撤销"));
        QAction* redo = menu->addAction(QStringLiteral("重做"));
        undo->setEnabled(plain ? plain->document()->isUndoAvailable() : line->isUndoAvailable());
        redo->setEnabled(plain ? plain->document()->isRedoAvailable() : line->isRedoAvailable());
        menu->addSeparator();
        QAction* cut = menu->addAction(QStringLiteral("剪切"));
        QAction* copy = menu->addAction(QStringLiteral("复制"));
        QAction* paste = menu->addAction(QStringLiteral("粘贴"));
        QAction* del = menu->addAction(QStringLiteral("删除"));
        menu->addSeparator();
        QAction* selAll = menu->addAction(QStringLiteral("全选"));
        cut->setEnabled(hasSel);
        copy->setEnabled(hasSel);
        del->setEnabled(hasSel);
        bool canPaste = false;
        if (plain) {
            canPaste = plain->canPaste();
        } else {
            const QMimeData* md = QApplication::clipboard()->mimeData();
            canPaste = md && md->hasText();
        }
        paste->setEnabled(canPaste);
        connect(undo, &QAction::triggered, this, [plain, line] {
            if (plain) plain->undo();
            else line->undo();
        });
        connect(redo, &QAction::triggered, this, [plain, line] {
            if (plain) plain->redo();
            else line->redo();
        });
        connect(cut, &QAction::triggered, this, [plain, line] {
            if (plain) plain->cut();
            else line->cut();
        });
        connect(copy, &QAction::triggered, this, [this, plain, line] {
            if (plain) plain->copy();
            else line->copy();
            ShowToast(QStringLiteral("已复制"), false);
        });
        connect(paste, &QAction::triggered, this, [plain, line] {
            if (plain) plain->paste();
            else line->paste();
        });
        connect(del, &QAction::triggered, this, [plain, line] {
            if (plain) {
                QTextCursor c = plain->textCursor();
                c.removeSelectedText();
                plain->setTextCursor(c);
            } else {
                line->del();
            }
        });
        connect(selAll, &QAction::triggered, this, [plain, line] {
            if (plain) plain->selectAll();
            else line->selectAll();
        });
        menu->popup(globalPos);
    }

    /* 把自绘右键菜单挂到编辑控件上。策略必须设在**控件自身**（QPlainTextEdit /
       AiInputEdit / AaPlainTextEdit / QLineEdit / AaLineEdit 同理）：设在滚动区
       viewport 上不生效（Qt 6.8.3 探针实测，内部英文菜单照弹）。
       滚动区类控件的上下文事件落在 viewport、位置原样转发 → 信号 pos 是 viewport 坐标。 */
    void AttachEditorMenu(QWidget* w) {
        if (!w) return;
        w->setContextMenuPolicy(Qt::CustomContextMenu);
        if (auto* area = qobject_cast<QAbstractScrollArea*>(w)) {
            QWidget* vp = area->viewport();
            connect(w, &QWidget::customContextMenuRequested, this, [this, w, vp](const QPoint& pos) {
                ShowEditorMenu(w, vp ? vp->mapToGlobal(pos) : w->mapToGlobal(pos));
            });
        } else {
            connect(w, &QWidget::customContextMenuRequested, this, [this, w](const QPoint& pos) {
                ShowEditorMenu(w, w->mapToGlobal(pos));
            });
        }
    }

    void OpenPathHref(const QString& href) {
        QString path;
        if (DecodePathHref(href, &path)) OpenPath(path);
    }

    /* xjs://open|reveal?id=<FileId>（提示词《回答格式》第 2 条的文件动作链接）：
       链接只带引擎 FileId。先优先宿主 OpenFile 走统一打开行为，失败再按 ID 反查路径自开；
       ID 无效 / 索引重建后失效分开提示（对齐旧 Web 前端口径）。 */
    QString FileActionHrefPath(const QString& href) const {
        const QUrlQuery q{QUrl(href)};
        const QString pathQ = q.queryItemValue(QStringLiteral("path"), QUrl::FullyDecoded).trimmed();
        if (!pathQ.isEmpty()) return pathQ;
        bool ok = false;
        const int fid = q.queryItemValue(QStringLiteral("id")).trimmed().toInt(&ok);
        if (!ok || fid <= 0) return QString();
        xjs_engine* eng = xjs_GetDefaultEngine();
        const char* p = eng ? xjs_db_GetPath(eng, fid) : nullptr;
        return p ? QString::fromUtf8(p) : QString();
    }

    void HandleFileActionHref(const QString& href) {
        const QUrl u(href);
        const bool isReveal = u.host() == QStringLiteral("reveal");
        const QUrlQuery q(u);
        const QString idText = q.queryItemValue(QStringLiteral("id")).trimmed();
        const QString pathQ = q.queryItemValue(QStringLiteral("path"), QUrl::FullyDecoded).trimmed();
        if (!idText.isEmpty()) {
            bool ok = false;
            const int fid = idText.toInt(&ok);
            if (!ok || fid <= 0) {
                ShowToast(QStringLiteral("链接无效: 没有有效的文件 ID"), true);
                return;
            }
            if (g_host && g_host->OpenFile && m_sess) {
                if (g_host->OpenFile(g_ctx, m_sess->tok, fid, isReveal ? 1 : 0) == XJS_PLUGIN_OK)
                    return;
            }
            xjs_engine* eng = xjs_GetDefaultEngine();
            const char* p = eng ? xjs_db_GetPath(eng, fid) : nullptr;
            const QString path = p ? QString::fromUtf8(p) : QString();
            if (path.isEmpty()) {
                ShowToast(
                    QStringLiteral("文件 ID 已失效（索引重建后 ID 会变化），请让 AI 重新搜索这个文件"),
                    true);
                return;
            }
            if (isReveal) RevealPath(path);
            else OpenPath(path);
            return;
        }
        if (!pathQ.isEmpty()) {
            if (isReveal) RevealPath(pathQ);
            else OpenPath(pathQ);
            return;
        }
        ShowToast(QStringLiteral("链接无效: 缺少文件 ID"), true);
    }

    /* 工具明细换行标签：自身宽度变化（含滚动条出现挤窄视口）时立刻按 QLabel 自身 heightForWidth
       同步 minimumHeight（只设下限不设死高，绝不压矮削顶，也不会像 setFixedHeight 那样在滚动条
       出现后宽度变化时失效），同时保持 sizeHint / minimumSizeHint 与实际换行高度一致。 */
    class StepWrapLabel : public QLabel {
    public:
        explicit StepWrapLabel(QWidget* p = nullptr) : QLabel(p) { setProperty("aiStepWrap", true); }
        StepWrapLabel(const QString& text, QWidget* p = nullptr) : QLabel(text, p) {
            setProperty("aiStepWrap", true);
        }
        bool hasHeightForWidth() const override { return true; }
        int heightForWidth(int w) const override {
            /* +6px 余量：像素实测 h4w 纯行高会让上下边缘只剩 1~2px 导致抗锯齿字形贴边削顶，
               +6 后单行/多行上下各留 4px 以上净空。 */
            return w > 0 ? qMax(14, QLabel::heightForWidth(w)) + 6 : 20;
        }
        QSize sizeHint() const override { return QSize(60, heightForWidth(width())); }
        QSize minimumSizeHint() const override { return QSize(0, heightForWidth(width())); }
        void SyncMinHeight() {
            const int h = heightForWidth(width());
            if (minimumHeight() != h) setMinimumHeight(h);
        }
    protected:
        void resizeEvent(QResizeEvent* e) override {
            QLabel::resizeEvent(e);
            if (e->oldSize().width() != width()) {
                SyncMinHeight();
                updateGeometry();
            }
        }
    };

    QLabel* MakePathLabel(const QString& path, QWidget* parent) {
        auto* lab = new StepWrapLabel(PathAnchor(path), parent);
        lab->setTextFormat(Qt::RichText);
        lab->setWordWrap(true);
        lab->setMinimumWidth(0);
        lab->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
        lab->setStyleSheet(QStringLiteral("QLabel{background:transparent;font-size:11px;}"));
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
                else if (u.host() == QStringLiteral("open") || u.host() == QStringLiteral("reveal"))
                    HandleFileActionHref(u.toString());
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
        /* 右键菜单：CustomContextMenu 策略必须设在 QTextBrowser **自身**（设在 viewport 上不
           生效 —— Qt 6.8.3 探针实测：事件仍走 QTextEdit 内部右键菜单直弹英文 Copy/Select All，
           customContextMenuRequested 根本不触发，这就是之前"英文菜单一直弹"的真根因）。
           上下文事件落在 viewport、位置原样转发，信号 pos 即 viewport 坐标。
           唯一入口：链接类给搜索/路径专用菜单，其余给自绘 复制/复制全部/全选。 */
        b->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(b, &QWidget::customContextMenuRequested, b, [this, b](const QPoint& pos) {
            const QString href = b->anchorAt(pos);
            const QPoint gp = b->viewport()->mapToGlobal(pos);
            if (href.startsWith(QStringLiteral("xjs://search"))) {
                ShowSearchMenu(href, gp);
                return;
            }
            if (href.startsWith(QStringLiteral("xjs://open")) ||
                href.startsWith(QStringLiteral("xjs://reveal"))) {
                const QString faPath = FileActionHrefPath(href);
                if (!faPath.isEmpty()) {
                    ShowPathMenu(faPath, gp);
                    return;
                }
            }
            QString path;
            if (DecodePathHref(href, &path)) {
                ShowPathMenu(path, gp);
                return;
            }
            ShowTextMenu(b, pos, href);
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

    /* 路径边界解析含多次 QFileInfo::exists 磁盘探测，按原文缓存结果（会话内有效）。 */
    QString ResolvePathText(const QString& raw) const {
        const auto hit = m_pathResolveCache.constFind(raw);
        if (hit != m_pathResolveCache.constEnd()) return hit.value();
        const QString out = ResolvePathTextUncached(raw);
        if (m_pathResolveCache.size() >= 1024) m_pathResolveCache.clear();
        m_pathResolveCache.insert(raw, out);
        return out;
    }

    QString ResolvePathTextUncached(const QString& raw) const {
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

    /* 路径链接化结果缓存：命中后连正则扫描和磁盘探测全省掉。 */
    QString LinkifyHtml(const QString& html) const {
        const auto hit = m_linkHtmlCache.constFind(html);
        if (hit != m_linkHtmlCache.constEnd()) return hit.value();
        const QString out = LinkifyHtmlUncached(html);
        if (m_linkHtmlCache.size() >= 256) m_linkHtmlCache.clear();
        m_linkHtmlCache.insert(html, out);
        return out;
    }

    QString LinkifyHtmlUncached(const QString& html) const {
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
        /* 颜色命名表：克制的中性表面 + 单一蓝主色，hover/边框只比底色亮一档，
           避免旧版那种 "每个按钮一圈亮描边" 的老式工具栏观感。 */
        QString css = QStringLiteral(
            "QWidget#aiPanel{background:{bg};border:0;}"
            "QWidget#aiToolbar{background:{bg};border:0;border-bottom:1px solid {line};}"
            "QLabel#aiTitle{color:{text};background:transparent;}"
            "QLabel#aiStatusText{color:{secondary};background:transparent;font-size:11px;}"
            "QToolButton#aiToolBtn{background:transparent;color:{secondary};border:0;"
            "border-radius:8px;padding:0;}"
            "QToolButton#aiToolBtn:hover{background:{hover};color:{text};}"
            "QToolButton#aiToolBtn:pressed{background:{pressed};}"
            "QToolButton#aiToolBtn:checked{background:{accentSoft};color:{accent};}"
            "QToolButton#aiToolBtn:checked:hover{background:{accentSoft2};}"
            "QToolButton#aiToolBtn:disabled{color:{tertiary};}"
            "QToolButton#aiCloseBtn{background:transparent;border:0;border-radius:8px;}"
            "QToolButton#aiCloseBtn:hover{background:{hover};}"
            "QScrollArea#aiThreadScroll{background:{bg};border:0;}"
            "QWidget#aiThread{background:{bg};}"
            "QPlainTextEdit#aiInput{background:transparent;color:{text};border:0;padding:0;"
            "font-size:13px;selection-background-color:{accent};selection-color:#ffffff;}"
            "QToolButton#aiAttachBtn{background:transparent;color:{secondary};border:0;"
            "border-radius:8px;}"
            "QToolButton#aiAttachBtn:hover{background:{hover};color:{text};}"
            "QFrame#aiHistorySidebar{background:{sideBg};border-left:1px solid {line};}"
            "QLabel#aiHistoryTitle{color:{text};background:transparent;font-size:13px;font-weight:600;}"
            "QToolButton#aiHistoryAct{background:transparent;color:{secondary};border:0;"
            "border-radius:6px;padding:0 6px;font-size:11.5px;}"
            "QToolButton#aiHistoryAct:hover{background:{hover};color:{text};}"
            "QToolButton#aiHistoryAct[armed=\"true\"]{color:{pink};background:{pinkSoft};}"
            "QScrollArea#aiHistoryScroll{background:transparent;border:0;}"
            "QWidget#aiHistoryViewport{background:transparent;}"
            "QWidget#aiHistoryHost{background:transparent;}"
            "QLabel#aiHistTitle{color:{text};background:transparent;font-size:12.5px;}"
            "QLabel#aiHistTime{color:{tertiary};background:transparent;font-size:11px;}"
            "QToolButton#aiHistDel{background:transparent;color:{tertiary};border:0;border-radius:6px;}"
            "QToolButton#aiHistDel:hover{background:{pinkSoft};color:{pink};}"
            "QLabel#aiToast{background:transparent;color:{text};border:0;"
            "padding:8px 14px;font-size:12px;}"
            "QWidget#aiConfigPanel{background:{cfgBg};border:0;border-bottom:1px solid {line};}"
            "QLabel#aiCfgLabel{color:{secondary};background:transparent;font-size:12px;}"
            "QLineEdit#aiCfgInput,QComboBox#aiCfgInput,QPlainTextEdit#aiCfgArea{"
            "background:transparent;color:{text};border:0;padding:0 8px;"
            "font-size:12px;selection-background-color:{accent};selection-color:#ffffff;}"
            "QComboBox#aiCfgInput::drop-down{width:18px;border:0;background:transparent;}"
            "QComboBox#aiCfgInput QAbstractItemView{background:{raised};color:{text};border:1px solid {lineHi};"
            "selection-background-color:{accentSoft};selection-color:{text};}"
            "QPushButton#aiCfgBtn{background:transparent;color:{secondary};border:0;"
            "padding:0 8px;font-size:12px;}"
            "QPushButton#aiCfgBtn:hover{color:{text};}"
            "QPushButton#aiCfgBtn[primary=\"true\"]{color:#ffffff;}"
            "QPushButton#aiCfgBtn[armed=\"true\"]{color:{pink};}"
            "QToolButton#aiCfgTab{background:transparent;color:{tertiary};border:0;"
            "border-bottom:2px solid transparent;padding:5px 12px 7px;font-size:12px;}"
            "QToolButton#aiCfgTab:hover{color:{secondary};}"
            "QToolButton#aiCfgTab[selected=\"true\"]{color:{accent};border-bottom-color:{accent};}"
            "QScrollBar:vertical{background:transparent;width:10px;margin:0;}"
            "QScrollBar::handle:vertical{background:{scroll};min-height:28px;border-radius:3px;"
            "margin:4px 3px;}"
            "QScrollBar::handle:vertical:hover{background:{scrollHi};}"
            "QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical{height:0;}"
            "QScrollBar::add-page:vertical,QScrollBar::sub-page:vertical{background:transparent;}"
            "QLabel#aiPendTitle{color:{text};background:transparent;font-size:11px;}"
            "QLabel#aiPendDetail{color:{secondary};background:transparent;font-size:11px;}"
            "QPushButton#aiPendAllow{background:transparent;border:0;color:#ffffff;"
            "font-size:11px;padding:4px 13px;}"
            "QPushButton#aiPendDeny{background:transparent;border:0;"
            "color:{secondary};font-size:11px;padding:4px 13px;}"
            "QWidget#aiLightbox{background:{lightboxMask};}"
            "QLabel#aiLightboxImg{background:transparent;border:0;}"
            "QToolButton#aiLightboxClose{background:transparent;border:0;color:{secondary};}"
            "QToolButton#aiLightboxClose:hover{color:{pink};}"
            "QMenu{background:{raised};color:{text};border:1px solid {lineHi};border-radius:8px;"
            "padding:4px;}"
            "QMenu::item{padding:6px 12px;border-radius:5px;}"
            "QMenu::item:selected{background:{accentSoft};color:{text};}"
            "QMenu::separator{height:1px;background:{line};margin:4px 6px;}");

        css.replace(QStringLiteral("{bg}"), Hex(p.bg));
        css.replace(QStringLiteral("{raised}"), Hex(p.raised));
        css.replace(QStringLiteral("{cfgBg}"), Hex(Mix(p.raised, p.bg, 0.70)));
        css.replace(QStringLiteral("{sideBg}"), Hex(p.sideBg));
        css.replace(QStringLiteral("{text}"), Hex(p.text));
        css.replace(QStringLiteral("{secondary}"), Hex(p.secondary));
        css.replace(QStringLiteral("{tertiary}"), Hex(p.tertiary));
        css.replace(QStringLiteral("{accent}"), Hex(p.accent));
        css.replace(QStringLiteral("{accentHover}"), Hex(Mix(p.accent, QColor(255, 255, 255), 0.84)));
        css.replace(QStringLiteral("{accentPress}"), Hex(Mix(p.accent, QColor(0, 0, 0), 0.88)));
        css.replace(QStringLiteral("{accentSoft}"), Rgba(p.accent, 36));
        css.replace(QStringLiteral("{accentSoft2}"), Rgba(p.accent, 54));
        css.replace(QStringLiteral("{accentLine}"), Rgba(p.accent, 125));
        css.replace(QStringLiteral("{accentFocus}"), Rgba(p.accent, 150));
        css.replace(QStringLiteral("{pink}"), Hex(p.pink));
        css.replace(QStringLiteral("{pinkHover}"), Hex(Mix(p.pink, QColor(255, 255, 255), 0.86)));
        css.replace(QStringLiteral("{pinkSoft}"), Rgba(p.pink, 36));
        css.replace(QStringLiteral("{amberLine}"), Rgba(p.amber, 110));
        css.replace(QStringLiteral("{amberSoft}"), Rgba(p.amber, 38));
        css.replace(QStringLiteral("{amberText}"), Hex(Mix(p.amber, p.text, 0.82)));
        css.replace(QStringLiteral("{line}"), Rgba(p.text, 28));
        css.replace(QStringLiteral("{lineHi}"), Rgba(p.text, 56));
        css.replace(QStringLiteral("{hover}"), Rgba(p.text, 26));
        css.replace(QStringLiteral("{pressed}"), Rgba(p.text, 46));
        css.replace(QStringLiteral("{disabledBg}"), Rgba(p.text, 24));
        css.replace(QStringLiteral("{scroll}"), Rgba(p.secondary, 90));
        css.replace(QStringLiteral("{scrollHi}"), Rgba(p.secondary, 150));
        /* 大图遮罩：按皮肤底色压暗派生，不写死近黑。 */
        css.replace(QStringLiteral("{lightboxMask}"), Rgba(Mix(p.bg, QColor(0, 0, 0), 0.28), 235));
        return css;
    }

    QToolButton* MakeToolButton(AiGlyph glyph, const QString& tip, bool checkable = false,
                                int pixel = 15) {
        auto* b = new QToolButton(this);
        b->setObjectName(QStringLiteral("aiToolBtn"));
        b->setIcon(MakeGlyphIcon(glyph, pixel, m_pal.secondary));
        b->setIconSize(QSize(pixel, pixel));
        b->setToolButtonStyle(Qt::ToolButtonIconOnly);
        b->setToolTip(tip);
        b->setCheckable(checkable);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedSize(28, 28);
        b->setAutoRaise(true);
        return b;
    }

    QLineEdit* MakeCfgInput(const QString& placeholder, QWidget* parent) {
        auto* e = new AaLineEdit(parent);
        e->setObjectName(QStringLiteral("aiCfgInput"));
        e->setPlaceholderText(placeholder);
        e->setFixedHeight(28);
        e->SetAaBox(m_pal.raised, Ac(m_pal.text, 44), 6);
        e->SetAaFocusBorder(Ac(m_pal.accent, 150));
        m_aaCfgBoxes.append(e);
        return e;
    }

    QPushButton* MakeCfgButton(const QString& text, bool primary, QWidget* parent) {
        auto* b = new AaPushButton(text, parent);
        b->setObjectName(QStringLiteral("aiCfgBtn"));
        b->setProperty("primary", primary);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(28);
        StyleAaCfgButton(b);
        m_aaCfgBtns.append(b);
        return b;
    }

    void StyleAaCfgButton(AaPushButton* b) {
        if (!b) return;
        b->SetAaBox(m_pal.raised, Ac(m_pal.text, 44), 6);
        b->SetAaStates(Ac(m_pal.text, 24), Ac(m_pal.text, 68), Ac(m_pal.text, 34),
                       m_pal.accent, Mix(m_pal.accent, QColor(255, 255, 255), 0.84));
        b->SetArmedColors(Ac(m_pal.pink, 36), m_pal.pink);
    }

    void StyleAaPendButtons() {
        if (auto* b = static_cast<AaPushButton*>(m_pendAllow)) {
            b->SetAaBox(m_pal.accent, m_pal.accent, 7);
            b->SetAaStates(Mix(m_pal.accent, QColor(255, 255, 255), 0.84), m_pal.accent,
                           m_pal.accent, m_pal.accent, m_pal.accent);
        }
        if (auto* b = static_cast<AaPushButton*>(m_pendDeny)) {
            b->SetAaBox(Qt::transparent, Ac(m_pal.text, 76), 7);
            b->SetAaStates(Ac(m_pal.text, 26), Ac(m_pal.text, 110), Ac(m_pal.text, 34),
                           m_pal.accent, m_pal.accent);
        }
    }

    void StyleAaUsageBox() {
        if (auto* b = static_cast<AaClickableFrame*>(m_usageBox)) {
            b->SetBox(Qt::transparent, Qt::transparent, 8);
            b->SetHoverBox(Ac(m_pal.text, 26), Ac(m_pal.text, 56));
        }
    }

    void StyleAaLightbox() {
        if (m_lightboxImg) m_lightboxImg->SetBox(Qt::transparent, Ac(m_pal.text, 56), 8);
        if (auto* b = static_cast<AaToolButton*>(m_lightboxBtn)) {
            b->SetAaBox(Ac(m_pal.text, 18), Ac(m_pal.text, 56), 6);
            b->SetAaHover(Ac(m_pal.pink, 36), m_pal.pink);
        }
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
        auto* profLay = new QVBoxLayout(profRow);
        profLay->setContentsMargins(0, 0, 0, 0);
        profLay->setSpacing(6);
        auto* profCombo = new AaComboBox(profRow);
        m_profCombo = profCombo;
        m_profCombo->setObjectName(QStringLiteral("aiCfgInput"));
        m_profCombo->setFixedHeight(28);
        profCombo->SetAaBox(m_pal.raised, Ac(m_pal.text, 44), 6);
        profCombo->SetAaFocusBorder(Ac(m_pal.accent, 150));
        m_aaCfgBoxes.append(profCombo);
        m_profCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        profLay->addWidget(m_profCombo);
        /* 新建/复制/删除 单独一行靠右：窄面板里挤在同一行会把档案下拉压成 30px 只露一个字。 */
        auto* profBtns = new QWidget(profRow);
        auto* profBtnLay = new QHBoxLayout(profBtns);
        profBtnLay->setContentsMargins(0, 0, 0, 0);
        profBtnLay->setSpacing(6);
        m_profNewBtn = MakeCfgButton(QStringLiteral("新建"), false, profBtns);
        m_profDupBtn = MakeCfgButton(QStringLiteral("复制"), false, profBtns);
        m_profDelBtn = MakeCfgButton(QStringLiteral("删除"), false, profBtns);
        profBtnLay->addStretch(1);
        profBtnLay->addWidget(m_profNewBtn);
        profBtnLay->addWidget(m_profDupBtn);
        profBtnLay->addWidget(m_profDelBtn);
        profLay->addWidget(profBtns);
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

        m_profReason = MakeReasonToggle(QStringLiteral("深度思考"), api);
        m_profReason->setToolTip(QStringLiteral("开启后请求附带 reasoning.effort=high"));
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

        auto* agentInstr = new AaPlainTextEdit(agent);
        m_agentInstr = agentInstr;
        m_agentInstr->setObjectName(QStringLiteral("aiCfgArea"));
        m_agentInstr->setPlaceholderText(
            QStringLiteral("例如：回答尽量简洁；找文件时优先按修改时间排序…（留空 = 不追加）"));
        m_agentInstr->setFixedHeight(64);
        agentInstr->SetAaBox(m_pal.raised, Ac(m_pal.text, 44), 6);
        agentInstr->SetAaFocusBorder(Ac(m_pal.accent, 150));
        m_aaCfgBoxes.append(agentInstr);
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
        toolbar->setFixedHeight(44);
        auto* top = new QHBoxLayout(toolbar);
        top->setContentsMargins(14, 8, 8, 8);
        top->setSpacing(2);

        auto* title = new QLabel(QStringLiteral("AI 助手"), toolbar);
        title->setObjectName(QStringLiteral("aiTitle"));
        title->setFont(PanelFont(16, QFont::DemiBold));
        title->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);

        m_statusDot = new StatusDot(toolbar);
        m_statusText = new QLabel(toolbar);
        m_statusText->setObjectName(QStringLiteral("aiStatusText"));

        /* 模型选择胶囊：Spark 图标 + 档名 + 矢量 chevron（窄宽只留图标+chevron）。 */
        m_modelBtn = new AiChipButton(AiGlyph::Spark, toolbar);
        m_modelBtn->SetGlyph(AiGlyph::Spark, 15);
        m_modelBtn->SetBordered(false);
        m_modelBtn->SetHintHeight(28);
        m_modelBtn->SetShowText(false);
        m_modelBtn->SetShowChevron(true);
        m_modelBtn->setFixedHeight(28);
        connect(m_modelBtn, &QAbstractButton::clicked, this, [this] { OpenModelMenu(); });

        m_settingsBtn = MakeToolButton(AiGlyph::Settings, QStringLiteral("设置"), true);
        connect(m_settingsBtn, &QToolButton::clicked, this, [this] { OpenSettings(); });
        m_histBtn = MakeToolButton(AiGlyph::History, QStringLiteral("历史对话"), true);
        connect(m_histBtn, &QToolButton::clicked, this, [this] { ToggleHistory(); });
        m_newBtn = MakeToolButton(AiGlyph::NewChat, QStringLiteral("新对话"));
        connect(m_newBtn, &QToolButton::clicked, this, [this] { NewChat(); });
        m_closeBtn = MakeToolButton(AiGlyph::Close, QStringLiteral("关闭 AI 面板"));
        m_closeBtn->setObjectName(QStringLiteral("aiCloseBtn"));
        connect(m_closeBtn, &QToolButton::clicked, this, [this] {
            /* 宿主 PanelClose 会同步派发 CLOSE，QtPanelDestroy 可能在本信号里 delete 本控件；
               排到下一拍再关，避免在信号栈上自删。 */
            QTimer::singleShot(0, this, [this] {
                if (g_host && g_host->PanelClose && m_sess) g_host->PanelClose(g_ctx, m_sess->tok);
            });
        });

        top->addWidget(title);
        top->addSpacing(4);
        top->addWidget(m_statusDot);
        top->addSpacing(3);
        top->addWidget(m_statusText);
        top->addStretch(1);
        top->addWidget(m_modelBtn);
        top->addSpacing(3);
        top->addWidget(m_settingsBtn);
        top->addWidget(m_histBtn);
        top->addWidget(m_newBtn);
        top->addSpacing(2);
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
        auto* threadBar = new AiScrollBar(m_scroll);
        m_scroll->setVerticalScrollBar(threadBar);
        m_threadBar = threadBar;

        m_thread = new QWidget(m_scroll);
        m_thread->setObjectName(QStringLiteral("aiThread"));
        m_threadLayout = new QVBoxLayout(m_thread);
        m_threadLayout->setContentsMargins(12, 12, 12, 12);
        m_threadLayout->setSpacing(14);
        m_threadLayout->setSizeConstraint(QLayout::SetMinAndMaxSize);
        m_scroll->setWidget(m_thread);
        root->addWidget(m_scroll, 1);

        /* 旧 .ai-pendbar：输入框上方的挂起确认常驻条，只认 kind 11/13 的 state==4。 */
        m_pendWrap = new QWidget(this);
        auto* pendWrapLay = new QVBoxLayout(m_pendWrap);
        pendWrapLay->setContentsMargins(10, 0, 10, 6);
        pendWrapLay->setSpacing(0);
        m_pendBar = new AaFrame(m_pendWrap);
        m_pendBar->setObjectName(QStringLiteral("aiPendBar"));
        static_cast<AaFrame*>(m_pendBar)->SetBox(Ac(m_pal.accent, 33), Ac(m_pal.accent, 140), 9);
        auto* pendLay = new QVBoxLayout(m_pendBar);
        pendLay->setContentsMargins(10, 7, 10, 7);
        pendLay->setSpacing(6);
        auto* pendRow = new QWidget(m_pendBar);
        auto* pendRowLay = new QHBoxLayout(pendRow);
        pendRowLay->setContentsMargins(0, 0, 0, 0);
        pendRowLay->setSpacing(8);
        m_pendTitle = new QLabel(pendRow);
        m_pendTitle->setObjectName(QStringLiteral("aiPendTitle"));
        m_pendTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        m_pendAllow = new AaPushButton(QStringLiteral("允许一次"), pendRow);
        m_pendAllow->setObjectName(QStringLiteral("aiPendAllow"));
        m_pendAllow->setFixedHeight(26);
        m_pendAllow->setCursor(Qt::PointingHandCursor);
        StyleAaPendButtons();
        connect(m_pendAllow, &QPushButton::clicked, this, [this] { SendPanelCmd(L"eallow"); });
        m_pendDeny = new AaPushButton(QStringLiteral("拒绝"), pendRow);
        m_pendDeny->setObjectName(QStringLiteral("aiPendDeny"));
        m_pendDeny->setFixedHeight(26);
        m_pendDeny->setCursor(Qt::PointingHandCursor);
        StyleAaPendButtons();
        connect(m_pendDeny, &QPushButton::clicked, this, [this] { SendPanelCmd(L"edeny"); });
        pendRowLay->addWidget(m_pendTitle, 1);
        pendRowLay->addWidget(m_pendAllow);
        pendRowLay->addWidget(m_pendDeny);
        m_pendDetail = new QLabel(m_pendBar);
        m_pendDetail->setObjectName(QStringLiteral("aiPendDetail"));
        m_pendDetail->setWordWrap(true);
        m_pendDetail->setMaximumHeight(118);
        m_pendDetail->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_pendDetail->hide();
        pendLay->addWidget(pendRow);
        pendLay->addWidget(m_pendDetail);
        pendWrapLay->addWidget(m_pendBar);
        m_pendWrap->hide();
        root->addWidget(m_pendWrap);

        auto* composerWrap = new QWidget(this);
        m_composerWrap = composerWrap;
        auto* wrapLay = new QVBoxLayout(composerWrap);
        wrapLay->setContentsMargins(12, 6, 12, 12);
        wrapLay->setSpacing(0);
        m_composerBox = new AaFrame(composerWrap);
        m_composerBox->setObjectName(QStringLiteral("aiComposerBox"));
        static_cast<AaFrame*>(m_composerBox)->SetBox(m_pal.raised, Ac(m_pal.text, 28), 14);
        auto* boxLay = new QVBoxLayout(m_composerBox);
        boxLay->setContentsMargins(14, 10, 10, 8);
        boxLay->setSpacing(8);

        m_attRow = new QWidget(m_composerBox);
        m_attRow->setObjectName(QStringLiteral("aiAttRow"));
        auto* attLay = new QVBoxLayout(m_attRow);
        attLay->setContentsMargins(0, 0, 0, 0);
        attLay->setSpacing(4);
        m_attRow->hide();
        boxLay->addWidget(m_attRow);

        m_input = new AiInputEdit(m_composerBox);
        m_input->setObjectName(QStringLiteral("aiInput"));
        m_input->setFont(PanelFont(13));
        m_input->setPlaceholderText(QStringLiteral("描述你的目标，例如：找上周的文档"));
        m_input->setFrameShape(QFrame::NoFrame);
        m_input->setFixedHeight(kAiInputMinH);
        m_input->setTabChangesFocus(false);
        /* 长文在框内自动换行、横向滚动条恒关（原生横向滚动条又丑又会挤掉文字高度）；
           多出来的行由 AdjustInputHeight 撑高输入框，超过 kAiInputMaxH 才轮到纵向滚动条。 */
        m_input->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        m_input->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        m_input->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_input->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        m_input->document()->setDocumentMargin(0);
        auto* inputBar = new AiScrollBar(m_input);
        m_input->setVerticalScrollBar(inputBar);
        m_inputBar = inputBar;
        UpdateInputPalette();
        m_input->onSend = [this] { OnSend(); };
        m_input->onFocusChange = [this](bool on) {
            if (!m_composerBox) return;
            static_cast<AaFrame*>(m_composerBox)->SetBorder(on ? Ac(m_pal.accent, 150) : Ac(m_pal.text, 28));
        };
        m_input->onResize = [this] { AdjustInputHeight(); };
        connect(m_input, &QPlainTextEdit::textChanged, this, [this] {
            AdjustInputHeight();
            RefreshChrome();
        });
        boxLay->addWidget(m_input);

        auto* bar = new QHBoxLayout();
        bar->setContentsMargins(0, 0, 0, 0);
        bar->setSpacing(5);
        m_attachBtn = new QToolButton(m_composerBox);
        m_attachBtn->setObjectName(QStringLiteral("aiAttachBtn"));
        m_attachBtn->setIcon(MakeGlyphIcon(AiGlyph::Attach, 16, m_pal.secondary));
        m_attachBtn->setIconSize(QSize(16, 16));
        m_attachBtn->setToolTip(QStringLiteral("添加附件"));
        m_attachBtn->setFixedSize(26, 26);
        m_attachBtn->setCursor(Qt::PointingHandCursor);
        m_attachBtn->hide();
        connect(m_attachBtn, &QToolButton::clicked, this, [this] { PickAttachments(); });

        m_filePolicy = new AiChipButton(AiGlyph::File, m_composerBox);
        m_filePolicy->SetGlyph(AiGlyph::File, 13);
        m_filePolicy->SetHintHeight(26);
        m_filePolicy->SetShowChevron(true);
        m_filePolicy->setFixedHeight(26);
        connect(m_filePolicy, &QAbstractButton::clicked, this, [this] { OpenPolicyMenu(true); });
        m_execPolicy = new AiChipButton(AiGlyph::Command, m_composerBox);
        m_execPolicy->SetGlyph(AiGlyph::Command, 13);
        m_execPolicy->SetHintHeight(26);
        m_execPolicy->SetShowChevron(true);
        m_execPolicy->setFixedHeight(26);
        connect(m_execPolicy, &QAbstractButton::clicked, this, [this] { OpenPolicyMenu(false); });

        m_syncBtn = new AiChipButton(AiGlyph::Sync, m_composerBox);
        m_syncBtn->SetGlyph(AiGlyph::Sync, 14);
        m_syncBtn->SetHintHeight(26);
        m_syncBtn->SetShowChevron(false);
        m_syncBtn->setCheckable(true);
        m_syncBtn->setText(QStringLiteral("同步"));
        m_syncBtn->setFont(PanelFont(11.5));
        m_syncBtn->setFixedHeight(26);
        m_syncBtn->setToolTip(QStringLiteral("结果同步：AI 工具搜索的结果同步到左侧列表"));
        connect(m_syncBtn, &QAbstractButton::clicked, this, [this] {
            g_cfg.syncResults = m_syncBtn->isChecked();
            CfgSave();
            RefreshChrome();
            ShowToast(g_cfg.syncResults ? QStringLiteral("结果同步已开启")
                                        : QStringLiteral("结果同步已关闭"), false);
        });

        m_usageBox = new AaClickableFrame(m_composerBox);
        m_usageBox->setObjectName(QStringLiteral("aiUsageBox"));
        m_usageBox->setFixedHeight(26);
        StyleAaUsageBox();
        auto* usageLay = new QHBoxLayout(m_usageBox);
        usageLay->setContentsMargins(4, 0, 4, 0);
        usageLay->setSpacing(5);
        m_usageBar = new UsageBar(m_usageBox);
        m_usageLabel = new QLabel(m_usageBox);
        m_usageLabel->setFont(PanelFont(11.5));
        m_usageLabel->setStyleSheet(QStringLiteral("color:%1;background:transparent;")
                                        .arg(Hex(m_pal.secondary)));
        auto* usageCaret = MakeGlyphLabel(AiGlyph::ChevronDown, 13, m_pal.secondary, m_usageBox);
        usageLay->addWidget(m_usageBar);
        usageLay->addWidget(m_usageLabel);
        usageLay->addWidget(usageCaret);
        m_usageBox->setCursor(Qt::PointingHandCursor);
        m_usageBox->installEventFilter(this);

        m_send = new RoundIconButton(m_composerBox);
        m_send->setObjectName(QStringLiteral("aiSend"));
        m_send->setIcon(MakeGlyphIcon(AiGlyph::Send, 15, QColor(0xff, 0xff, 0xff)));
        m_send->setIconSize(QSize(15, 15));
        m_send->setFixedSize(32, 32);
        m_send->SetColors(m_pal.accent, Mix(m_pal.accent, QColor(255, 255, 255), 0.84),
                          Mix(m_pal.accent, QColor(0, 0, 0), 0.88), Ac(m_pal.text, 24));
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
        /* 底色/分隔线统一由 PanelCss 的 QFrame#aiHistorySidebar 管（ApplySkin 时重设）；
           不要在这里内联调色板或样式表，否则换肤后侧栏仍是建面板时的旧配色。 */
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
        m_histClear->setFont(PanelFont(11.5));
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
            ClearRenderCaches();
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
        m_sideClose = new QToolButton(m_historySidebar);
        m_sideClose->setObjectName(QStringLiteral("aiHistoryAct"));
        m_sideClose->setIcon(MakeGlyphIcon(AiGlyph::Close, 13, m_pal.secondary));
        m_sideClose->setIconSize(QSize(13, 13));
        m_sideClose->setFixedSize(24, 24);
        m_sideClose->setCursor(Qt::PointingHandCursor);
        m_sideClose->setToolTip(QStringLiteral("收起历史栏"));
        connect(m_sideClose, &QToolButton::clicked, this, [this] { ToggleHistory(); });
        sideHead->addWidget(histTitle);
        sideHead->addStretch(1);
        sideHead->addWidget(m_histClear);
        sideHead->addWidget(m_sideClose);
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
        m_histBar = new AiScrollBar(m_historySidebar);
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

        m_toast = new AaLabel(this);
        m_toast->setObjectName(QStringLiteral("aiToast"));
        m_toast->SetBox(m_pal.raised, Ac(m_pal.text, 56), 10);
        m_toast->setTextFormat(Qt::RichText);
        m_toast->setWordWrap(true);
        m_toast->setMaximumWidth(420);
        m_toast->hide();

        /* 旧版 .ai-lightbox：整面板近黑遮罩 + contain 大图 + 右上关闭。 */
        m_lightbox = new QWidget(this);
        m_lightbox->setObjectName(QStringLiteral("aiLightbox"));
        m_lightbox->setAttribute(Qt::WA_StyledBackground, true);
        m_lightbox->hide();
        m_lightbox->installEventFilter(this);
        m_lightboxImg = new AaLabel(m_lightbox);
        m_lightboxImg->setObjectName(QStringLiteral("aiLightboxImg"));
        m_lightboxImg->setAlignment(Qt::AlignCenter);
        m_lightboxBtn = new AaToolButton(m_lightbox);
        m_lightboxBtn->setObjectName(QStringLiteral("aiLightboxClose"));
        m_lightboxBtn->setIcon(MakeGlyphIcon(AiGlyph::Close, 16, m_pal.text));
        m_lightboxBtn->setIconSize(QSize(16, 16));
        m_lightboxBtn->setFixedSize(30, 30);
        StyleAaLightbox();
        m_lightboxBtn->setCursor(Qt::PointingHandCursor);
        m_lightboxBtn->setToolTip(QStringLiteral("关闭大图"));
        connect(m_lightboxBtn, &QToolButton::clicked, this, [this] { CloseLightbox(); });

        m_input->setFocusPolicy(Qt::StrongFocus);
        UpdatePolicyLabels();
        UpdateSendState();
    }

    bool eventFilter(QObject* obj, QEvent* ev) override {
        if (m_rebuildingThread || !obj || !ev) return QWidget::eventFilter(obj, ev);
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
            /* 右键菜单只走 viewport 的 customContextMenuRequested（AttachPathBrowser），
               这里不再弹 —— 原先「松开鼠标弹一次 + 上下文菜单事件再弹一次」的双入口
               是右键出现两层菜单的根源。 */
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
                if (href.startsWith(QStringLiteral("xjs://open")) ||
                    href.startsWith(QStringLiteral("xjs://reveal"))) {
                    HandleFileActionHref(href);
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
        QTextDocument* doc = m_input->document();
        if (!doc) return;
        /* 旧实现读 document()->size().height() 是错的：QPlainTextDocumentLayout::documentSize()
           返回 (最宽行宽, 可视行数)，height 是行数不是像素 —— clamp(行数+2, 22, 132) 恒等于 22，
           输入框永远停在单行高（多行时文字被裁切 + 冒出滚动条）。真实文本高度要读文档布局里
           最后一段的底边；但刚 setPlainText / 粘贴多行时 textChanged 早于新块排版完成
           （最后一段还是旧几何），所以再用 行数 × 单行高 兜底取大值。 */
        int contentH = 0;
        if (doc->documentLayout()) {
            const QTextBlock last = doc->lastBlock();
            if (last.isValid()) {
                contentH = static_cast<int>(
                    std::ceil(doc->documentLayout()->blockBoundingRect(last).bottom()));
            }
        }
        const int lineH = static_cast<int>(std::ceil(QFontMetricsF(m_input->font()).lineSpacing()));
        contentH = std::max(contentH, doc->lineCount() * std::max(1, lineH));
        const int h = std::clamp(contentH + kAiInputVSpace, kAiInputMinH, kAiInputMaxH);
        if (m_input->height() != h) m_input->setFixedHeight(h);
    }

    void UpdateAttachVisibility() {
        if (!m_attachBtn) return;
        AiProfile* p = CfgActive();
        const bool on = p && (p->img || p->video || p->audio);
        m_attachBtn->setVisible(on);
    }

    QFrame* MakePendingAttChip(const AiAttach& a, int index) {
        auto* chip = new AaFrame(m_attRow);
        chip->setObjectName(QStringLiteral("aiAttChip"));
        chip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        chip->setFixedHeight(42);
        chip->SetBox(Ac(m_pal.text, 10), Ac(m_pal.text, 46), 6);
        chip->setStyleSheet(QStringLiteral(
            "QLabel{background:transparent;}"
            "QToolButton#aiAttDel{background:transparent;border:0;border-radius:4px;color:%1;}"
            "QToolButton#aiAttDel:hover{background:%2;color:%3;}")
                                .arg(Hex(m_pal.tertiary), Rgba(m_pal.pink, 36), Hex(m_pal.pink)));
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
                thumb->setPixmap(MakeGlyphPixmap(AiGlyph::File, 18, m_pal.tertiary));
                thumb->setStyleSheet(QStringLiteral("background:%1;border-radius:5px;")
                                         .arg(Rgba(m_pal.text, 16)));
            }
        } else {
            thumb->setPixmap(MakeGlyphPixmap(a.kind == 1 ? AiGlyph::Video : AiGlyph::Audio, 18,
                                             m_pal.tertiary));
            thumb->setStyleSheet(QStringLiteral("background:%1;border-radius:5px;")
                                     .arg(Rgba(m_pal.text, 16)));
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
        del->setIcon(MakeGlyphIcon(AiGlyph::Close, 12, m_pal.tertiary));
        del->setIconSize(QSize(12, 12));
        del->setFixedSize(22, 22);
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

    void UpdateComposerCompact() {
        const int w = width();
        const bool wideSync = w >= 450;
        const bool showUsage = w >= 360;
        const bool fullUsage = w >= 500;
        m_usageFull = fullUsage;
        if (m_syncBtn) m_syncBtn->SetShowText(wideSync);
        if (m_usageBox) m_usageBox->setVisible(showUsage);
        if (m_usageBar) m_usageBar->setVisible(fullUsage);
        UpdateUsage();
    }

    void UpdatePolicyLabels() {
        if (!m_filePolicy || !m_execPolicy) return;
        const QString sig = QStringLiteral("%1/%2/%3/%4")
                                .arg(g_cfg.filePolicy)
                                .arg(g_cfg.execPolicy)
                                .arg(m_pal.text.rgba(), 0, 16)
                                .arg(m_pal.amber.rgba(), 0, 16);
        if (sig == m_lastPolicySig) return;
        m_lastPolicySig = sig;
        static const char* kFile[4] = {"禁用", "只读", "询问", "允许"};
        static const char* kExec[4] = {"禁用", "禁用", "询问", "允许"};
        const int fp = std::clamp(g_cfg.filePolicy, 0, 3);
        const int ep = (g_cfg.execPolicy == 1) ? 0 : std::clamp(g_cfg.execPolicy, 0, 3);
        const QString fpText = QString::fromUtf8(kFile[fp]);
        const QString epText = QString::fromUtf8(kExec[ep]);
        const QColor amberFg = Mix(m_pal.amber, m_pal.text, 0.82);
        auto apply = [this, amberFg](AiChipButton* b, const QString& txt, const QString& name,
                                     bool isOff, bool allow) {
            b->setText(txt);
            b->SetShowChevron(true);
            b->SetColors(isOff ? m_pal.tertiary : m_pal.secondary, m_pal.text, Qt::transparent,
                         Ac(m_pal.text, 26), Ac(m_pal.text, 46), Ac(m_pal.text, 28),
                         Ac(m_pal.text, 56), m_pal.tertiary);
            b->SetAccent(allow, amberFg, Ac(m_pal.amber, 38), Ac(m_pal.amber, 110));
            b->setToolTip(QStringLiteral("%1：%2").arg(name, txt));
            b->updateGeometry();
        };
        apply(m_filePolicy, fpText, QStringLiteral("文件操作权限"), fp == 0, fp == 3);
        apply(m_execPolicy, epText, QStringLiteral("命令执行权限"), ep == 0, ep == 3);
    }

    /* 图标是定位色 pixmap（不跟 QSS 的 color 走），换肤/选中态变化时要重画一遍。 */
    void RefreshIcons() {
        auto paint = [this](QToolButton* b, AiGlyph g, int px, const QColor& c) {
            if (!b) return;
            b->setIcon(MakeGlyphIcon(g, px, c));
            b->setIconSize(QSize(px, px));
        };
        const QColor hi = m_pal.accent;
        const QColor lo = m_pal.secondary;
        paint(m_settingsBtn, AiGlyph::Settings, 15,
              (m_settingsBtn && m_settingsBtn->isChecked()) ? hi : lo);
        paint(m_histBtn, AiGlyph::History, 15, (m_histBtn && m_histBtn->isChecked()) ? hi : lo);
        paint(m_newBtn, AiGlyph::NewChat, 15, lo);
        paint(m_closeBtn, AiGlyph::Close, 15, lo);
        paint(m_attachBtn, AiGlyph::Attach, 16, lo);
        paint(m_sideClose, AiGlyph::Close, 13, lo);
        paint(m_lightboxBtn, AiGlyph::Close, 16, lo);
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
        if (m_statusDot) {
            m_statusDot->SetColor(dot);
            m_statusDot->setToolTip(status);
        }
        if (m_statusText) m_statusText->setText(status);
        if (m_statusText)
            m_statusText->setToolTip(QStringLiteral("AI 助手状态：%1").arg(status));
        if (m_settingsBtn) m_settingsBtn->setChecked(m_cfgPanel && m_cfgPanel->isVisible());
        if (m_histBtn) m_histBtn->setChecked(m_historyVisible);
        if (m_settingsBtn) m_settingsBtn->setChecked(m_cfgPanel && m_cfgPanel->isVisible());
        if (m_histBtn) m_histBtn->setChecked(m_historyVisible);

        const QString model = QString::fromStdWString(CfgDisplayName(CfgActive()));
        if (m_modelBtn) {
            const bool wide = width() >= 380;
            m_modelBtn->setText(wide ? model : QString());
            m_modelBtn->SetShowText(wide);
            m_modelBtn->SetShowChevron(true);
            m_modelBtn->SetGlyphColor(m_pal.accent, m_pal.accent);
            m_modelBtn->SetColors(m_pal.secondary, m_pal.text, Qt::transparent, Ac(m_pal.text, 26),
                                  Ac(m_pal.text, 46), Qt::transparent, Qt::transparent,
                                  m_pal.tertiary);
            m_modelBtn->setMaximumWidth(wide ? 180 : 48);
            m_modelBtn->updateGeometry();
            m_modelBtn->setToolTip(QStringLiteral("当前模型：%1\n点击切换模型档案").arg(model));
        }

        if (m_syncBtn) {
            m_syncBtn->setChecked(g_cfg.syncResults);
            m_syncBtn->SetColors(m_pal.secondary, m_pal.text, Qt::transparent, Ac(m_pal.text, 26),
                                 Ac(m_pal.text, 46), Ac(m_pal.text, 28), Ac(m_pal.text, 56),
                                 m_pal.tertiary);
            m_syncBtn->SetAccent(g_cfg.syncResults, m_pal.accent, Ac(m_pal.accent, 36),
                                 Ac(m_pal.accent, 125));
            m_syncBtn->setToolTip(g_cfg.syncResults
                ? QStringLiteral("结果同步已开启：AI 工具搜索的结果同步到左侧列表")
                : QStringLiteral("结果同步已关闭：开启后 AI 工具搜索的结果同步到左侧列表"));
        }
        UpdatePolicyLabels();
        UpdateComposerCompact();
        UpdateAttachVisibility();
        UpdateSendState();
        UpdateUsage();
        RefreshIcons();
    }

    void UpdateUsage() {
        if (!m_sess || !m_usageBar || !m_usageLabel) return;
        const long long win = AiCtxWindowGuess(g_cfg.model, g_cfg.ctx);
        const long long used = m_sess->usageHas ? (m_sess->uLastPrompt + m_sess->uLastCompletion) : 0;
        const double ratio = win > 0 ? std::clamp(static_cast<double>(used) / win, 0.0, 1.0) : 0.0;
        const double free = 1.0 - ratio;
        const bool warn = free <= 0.1 && m_sess->usageHas;
        if (ratio != m_lastUsageRatio || warn != m_lastUsageWarn) {
            m_lastUsageRatio = ratio;
            m_lastUsageWarn = warn;
            m_usageBar->SetValue(ratio, warn, Ac(m_pal.text, 46),
                                 Mix(m_pal.accent, QColor(255, 255, 255), 0.7));
        }
        QString tokens = QStringLiteral("--");
        if (m_sess->usageHas && used > 0) {
            if (used >= 1000000)
                tokens = QStringLiteral("%1M").arg(used / 1000000.0, 0, 'f', 1);
            else if (used >= 1000)
                tokens = QStringLiteral("%1K").arg(used / 1000.0, 0, 'f', 1);
            else
                tokens = QString::number(used);
        }
        const int freePct = static_cast<int>(std::lround(free * 100));
        /* 宽面板显示「剩余 98% · 12K」+ 占用条；中等宽度只留「98%」+ chevron，不挤发送钮。 */
        const QString txt = m_usageFull
                                ? QStringLiteral("剩余 %1% · %2").arg(freePct).arg(tokens)
                                : QStringLiteral("%1%").arg(freePct);
        if (txt != m_lastUsageText) {
            m_lastUsageText = txt;
            m_usageLabel->setText(txt);
        }
        const QString css = QStringLiteral("color:%1;background:transparent;")
                                .arg(Hex(warn ? Mix(m_pal.amber, m_pal.secondary, 0.85)
                                              : m_pal.secondary));
        if (css != m_lastUsageCss) {
            m_lastUsageCss = css;
            m_usageLabel->setStyleSheet(css);
        }
        const QString tip = QStringLiteral("上下文占用：%1%").arg(static_cast<int>(ratio * 100));
        if (tip != m_lastUsageTip) {
            m_lastUsageTip = tip;
            m_usageBox->setToolTip(tip);
        }
    }

    void UpdateSendState() {
        if (!m_send) return;
        const bool sending = m_sess && m_sess->sending;
        const bool hasText = m_input && !m_input->toPlainText().trimmed().isEmpty();
        const bool hasAtt = !m_atts.empty();
        const bool active = sending || hasText || hasAtt;
        /* 图标是矢量 pixmap，颜色跟着状态走（可用 = 白 / 禁用与停止 = 对应语义色）。 */
        const QColor icoCol = sending ? QColor(0xff, 0xff, 0xff)
                                      : (active ? QColor(0xff, 0xff, 0xff) : m_pal.tertiary);
        m_send->setIcon(MakeGlyphIcon(sending ? AiGlyph::Stop : AiGlyph::Send,
                                      sending ? 13 : 15, icoCol));
        m_send->setIconSize(sending ? QSize(13, 13) : QSize(15, 15));
        m_send->SetColors(sending ? m_pal.pink : m_pal.accent,
                          sending ? Mix(m_pal.pink, QColor(255, 255, 255), 0.86)
                                  : Mix(m_pal.accent, QColor(255, 255, 255), 0.84),
                          sending ? Mix(m_pal.pink, QColor(0, 0, 0), 0.88)
                                  : Mix(m_pal.accent, QColor(0, 0, 0), 0.88),
                          Ac(m_pal.text, 24));
        m_send->setEnabled(active);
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
        auto* b = new AaPushButton(text, parent);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(24);
        b->setStyleSheet(QStringLiteral("QPushButton{border:0;background:transparent;"
                                        "padding:0 10px;font-size:11px;color:%1;}")
                             .arg(Hex(primary ? QColor(255, 255, 255) : m_pal.secondary)));
        b->SetAaBox(primary ? m_pal.accent : Ac(m_pal.text, 10),
                    primary ? m_pal.accent : Ac(m_pal.text, 46), 4);
        b->SetAaStates(Ac(m_pal.text, 26), Ac(m_pal.text, 68), Ac(m_pal.text, 34),
                       Mix(m_pal.accent, QColor(255, 255, 255), 0.84), m_pal.accent);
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
        ClearRenderCaches();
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
        if (m_historyVisible) ToggleHistory();
        m_forceBuild = true;
        Sync();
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
            auto* item = new AaClickableFrame(m_histHost);
            item->setObjectName(QStringLiteral("aiHistItem"));
            item->setCursor(Qt::PointingHandCursor);
            item->SetBox(Qt::transparent, Qt::transparent, 8);
            item->SetHoverBox(Ac(m_pal.text, 26), Qt::transparent);
            item->SetSelectedBox(Ac(m_pal.accent, 36), Ac(m_pal.accent, 125));
            item->SetSelected(m_sess && m_sess->curId == h.id);
            item->setProperty("current", m_sess && m_sess->curId == h.id);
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
            del->setIcon(MakeGlyphIcon(AiGlyph::Trash, 12, m_pal.tertiary));
            del->setIconSize(QSize(12, 12));
            del->setFixedSize(24, 24);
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
            ClearRenderCaches();
            m_sess->msgs.clear();
            m_sess->curId = 0;
            if (m_historyVisible) ToggleHistory();
            m_forceBuild = true;
            Sync();
        }
        RefreshHistory();
        ShowToast(QStringLiteral("对话已删除"), false);
    }

    void LoadConv(qulonglong id) {
        if (!m_sess || m_sess->sending) return;
        ClearRenderCaches();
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
        /* 侧栏是覆盖层 (旧前端窄窗口径: 选中后收起露出对话区): 不收起的话下面用的是
           开侧栏时抓的静态快照, 新会话要等用户手动关侧栏才看得到 (2026-12-24 实锤)。 */
        if (m_historyVisible) ToggleHistory();
        m_forceBuild = true;
        Sync();
        FocusInput();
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
        for (AaBoxIface* b : m_aaCfgBoxes) {
            b->SetAaBox(m_pal.raised, Ac(m_pal.text, 44), 6);
            b->SetAaFocusBorder(Ac(m_pal.accent, 150));
        }
        for (AaPushButton* b : m_aaCfgBtns) StyleAaCfgButton(b);
    }

    void UpdateInputPalette() {
        if (m_input) {
            QPalette p = m_input->palette();
            p.setColor(QPalette::PlaceholderText, m_pal.tertiary);
            p.setColor(QPalette::Text, m_pal.text);
            m_input->setPalette(p);
        }
        /* 面板内三条自绘纵向滚动条（输入框 / 对话区 / 历史侧栏）统一按皮肤色走。
           颜色是给 QPainter 的 QColor，必须用 Ac() 带 alpha；Rgba() 是 QSS 字符串，传给 QColor 会变纯黑。 */
        const QColor idle = Ac(m_pal.secondary, 90);
        const QColor hover = Ac(m_pal.secondary, 170);
        const QColor press = Ac(m_pal.secondary, 215);
        for (AiScrollBar* b : {m_inputBar, m_threadBar, m_histBar}) {
            if (b) b->SetColors(idle, hover, press);
        }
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

    /* 结构键 = 会影响 transcript 结构/卡片内容的全部字段（与 BuildChatKey 的差别是
       **不含**末条消息正文/推理文本的长度）。两者相等即「只有尾部流式文本在增长」，
       RunSync 据此走 SyncTail 增量；其余一律 SyncNow 全量重建。
       不走 pushStamp 是因为收尾（sending 翻 0 + 落库）也会 ++pushStamp，而那种情况下
       结构其实没变（只需就地换文字 + 刷 chrome），不该为它整面板重建。 */
    QString BuildChatShapeKey() const {
        if (!m_sess) return QString();
        QString k = QString::number(m_sess->msgs.size());
        k += QLatin1Char('|') + QString::number(m_sess->sending ? 1 : 0);
        k += QLatin1Char('|') + QString::number(m_sess->netStatus);
        for (const AiMsg& m : m_sess->msgs) {
            k += QLatin1Char('|') + QString::number(m.role);
            k += m.text.empty() ? QLatin1Char('0') : QLatin1Char('1');
            k += m.reason.empty() ? QLatin1Char('0') : QLatin1Char('1');
            k += m.err ? QLatin1Char('1') : QLatin1Char('0');
            k += QLatin1Char(',') + QString::number(m.atts.size());
            k += QLatin1Char(',') + QString::number(m.steps.size());
            for (const AiToolStep& st : m.steps) {
                /* 步骤卡上会显示的字段（见 MakeStepCard / MakeToolGroup 摘要）：
                   任一变化都要整轮重建，否则卡片停旧。open 是纯 UI 开合态，不入键。 */
                k += QLatin1Char(':') + QString::number(st.kind);
                k += QLatin1Char('x') + QString::number(st.state);
                k += QLatin1Char('x') + QString::number(st.name.size());
                k += QLatin1Char('x') + QString::number(st.query.size());
                k += QLatin1Char('x') + QString::number(st.argz.size());
                k += QLatin1Char('x') + QString::number(st.arg.size());
                k += QLatin1Char('x') + QString::number(st.count);
                k += QLatin1Char('x') + QString::number(st.elapsedMs);
                k += QLatin1Char('x') + QString::number(st.err.size());
                k += QLatin1Char('x') + QString::number(st.top.size());
                k += QLatin1Char('x') + QString::number(st.chg.size());
                k += QLatin1Char('x') + QString::number(st.wrote.size());
                k += QLatin1Char('x') + QString::number(st.adj.items.size());
                for (const AiAdjustItem& it : st.adj.items)
                    k += QLatin1Char('x') + QString::number(it.state);
            }
        }
        if (m_historyVisible) k += QLatin1Char('|') + BuildHistKey();
        return k;
    }

    /* 顶栏/输入区状态签名：尾部增量路径只在签名变化时刷 RefreshChrome
       （它会重画全部矢量图标，不能每 100ms 无条件跑）。 */
    QString BuildChromeSig() const {
        QString c;
        if (m_sess)
            c = QString::number(m_sess->sending ? 1 : 0) + QLatin1Char('|') +
                QString::number(m_sess->netStatus) + QLatin1Char('|') +
                QString::number(m_sess->usageHas ? 1 : 0) + QLatin1Char('|') +
                QString::number(m_sess->uLastPrompt) + QLatin1Char('|') +
                QString::number(m_sess->uLastCompletion);
        c += QLatin1Char('|') + QString::number(g_cfg.filePolicy) + QLatin1Char('|') +
             QString::number(g_cfg.execPolicy) + QLatin1Char('|') +
             QString::number(g_cfg.syncResults ? 1 : 0);
        c += QLatin1Char('|') +
             QString::number(m_input && !m_input->toPlainText().trimmed().isEmpty() ? 1 : 0);
        c += QLatin1Char('|') + QString::number(static_cast<int>(m_atts.size()));
        return c;
    }

    /* Windows 路径里的 `/`、`_`、`*` 在 Markdown 里会被当强调/链接语法；
       先把这些字符换成私用区占位，Markdown 渲染后再由 RestorePathChars 还原，
       最后由 LinkifyHtml 变成 file: 链接。只处理路径片段，不动正常 Markdown。 */
    QString ProtectMarkdownPaths(const QString& md) const {
        /* `]` 不进路径字符集：`[D:\x\a.png](xjs://open?id=1)` 这类文件动作链接的
           标号结束符若被吞进路径并换成占位符，Markdown 链接语法整条失效，页面上
           会露出 `[路径](xjs://open?id=…)` 原文（2026-12-24 实锤）。 */
        static const QRegularExpression re(QString::fromUtf8(
            R"((?<![A-Za-z0-9])(?:[A-Za-z]:[\\/]|\\\\)[^\s'"`<>|*/:?\]]+)"));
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

    /* Markdown → HTML 结果缓存（纯解析结果，不含皮肤色；切换会话/关闭面板清空）。
       长对话重建、来回拖宽、切回历史时直接命中，跳过 fromMarkdown 全量解析。 */
    mutable QHash<QString, QString> m_mdHtmlCache;
    mutable QHash<QString, QString> m_linkHtmlCache;
    mutable QHash<QString, QString> m_pathResolveCache;

    QString MdChunk(const QString& md) const {
        if (md.trimmed().isEmpty()) return QString();
        const auto hit = m_mdHtmlCache.constFind(md);
        if (hit != m_mdHtmlCache.constEnd()) return hit.value();
        const QString out = MdChunkUncached(md);
        if (m_mdHtmlCache.size() >= 256) m_mdHtmlCache.clear();
        m_mdHtmlCache.insert(md, out);
        return out;
    }

    QString MdChunkUncached(const QString& md) const {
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

    struct ViewHtmlEntry {
        QString finalHtml;   /* 链接化 + 搜索胶囊 + 颜色包裹后的最终 HTML */
        int idealInnerW = 0; /* MakeBubble 短气泡的自然内宽（ceil(idealWidth+2)），0=未算 */
        bool longPlain = false;
        bool metaDone = false;
    };
    mutable QHash<QString, ViewHtmlEntry> m_viewHtmlCache;

    static QString ViewCacheKey(const QString& html, bool flat) {
        return QString(flat ? QLatin1String("1|") : QLatin1String("0|")) + html;
    }

    QString HtmlCss(bool flat) const {
        QString css = m_mdCss;
        if (flat) {
            const QColor flatFg = Mix(m_pal.secondary, m_pal.tertiary, 0.62);
            css += QStringLiteral(" body{color:%1;font-size:12px;line-height:1.68;}"
                                  " p{margin:0 0 5px;} p:last-child{margin-bottom:0;}")
                       .arg(Hex(flatFg));
        }
        return css;
    }

    /* 最终可直接 setHtml 的 HTML 缓存（含皮肤色，故换肤 ApplySkin 也必须清缓存）。 */
    ViewHtmlEntry GetViewEntry(const QString& html, bool flat) {
        const QString key = ViewCacheKey(html, flat);
        auto it = m_viewHtmlCache.find(key);
        if (it != m_viewHtmlCache.end()) return it.value();
        const QString linked = StyleHyperlinks(StyleActionLinks(LinkifyHtml(html)));
        const QColor fg = flat ? Mix(m_pal.secondary, m_pal.tertiary, 0.62) : m_pal.text;
        ViewHtmlEntry e;
        e.finalHtml = ColorWrap(linked, fg);
        if (m_viewHtmlCache.size() >= 300) m_viewHtmlCache.clear();
        it = m_viewHtmlCache.insert(key, std::move(e));
        return it.value();
    }

    void ClearRenderCaches() {
        m_mdHtmlCache.clear();
        m_linkHtmlCache.clear();
        m_pathResolveCache.clear();
        m_viewHtmlCache.clear();
        m_lastUsageRatio = -1;
        m_lastPolicySig.clear();
    }

    /* 标题（h1~h6）单独关 hinting：PanelFont 的 PreferVerticalHinting 是为 12~13px 正文对齐像素
       网格设计的，套到 h2/h3（15.5/14.5px，weight 600）粗体上会把横画强行吸到整数像素，
       出现横画断口、边缘阶梯与锯齿感。给标题块设 PreferNoHinting（走平滑轮廓抗锯齿），
       正文保持原样（探针实测与全文 PreferNoHinting 逐像素一致，20 颗气泡额外成本 <1ms）。
       必须在 setHtml 后、setTextWidth 定宽排版前调用；不含 <h 标签的气泡零开销直接返回。 */
    void StyleHeadingHinting(QTextDocument* doc, const QString& finalHtml) const {
        if (!doc || !finalHtml.contains(QLatin1String("<h"))) return;
        QTextCharFormat hf;
        hf.setFontHintingPreference(QFont::PreferNoHinting);
        for (QTextBlock blk = doc->begin(); blk.isValid(); blk = blk.next()) {
            if (blk.blockFormat().headingLevel() <= 0) continue;
            QTextCursor c(doc);
            c.setPosition(blk.position());
            c.setPosition(blk.position() + std::max(0, blk.length() - 1), QTextCursor::KeepAnchor);
            c.mergeCharFormat(hf);
        }
    }

    QTextBrowser* MakeHtmlView(const QString& html, int width, bool flat, QWidget* parent) {
        if (html.trimmed().isEmpty()) return nullptr;
        const ViewHtmlEntry entry = GetViewEntry(html, flat);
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
        QTextDocument* doc = b->document();
        doc->setDocumentMargin(0);
        doc->setDefaultFont(PanelFont(13));
        doc->setDefaultStyleSheet(HtmlCss(flat));
        b->setHtml(entry.finalHtml);
        StyleHeadingHinting(doc, entry.finalHtml);
        if (entry.finalHtml.contains(QLatin1String("<table"))) StyleTables(doc);
        doc->setTextWidth(width);
        const int h = std::max(16, static_cast<int>(std::ceil(doc->size().height())));
        b->setFixedSize(width, h);
        TintBrowser(b, flat ? Mix(m_pal.secondary, m_pal.tertiary, 0.62) : m_pal.text);
        AttachPathBrowser(b);
        return b;
    }

    /* 代码块做成独立卡片：QTextBrowser 会把长代码按字符硬折行，旧前端是 pre + 横向
       滚动，所以这里用 QPlainTextEdit(NoWrap) 单独承载代码，头行保留语言 + 复制。 */
    QWidget* MakeCodeCard(const QString& lang, const QString& code, int width, QWidget* parent) {
        auto* card = new AaFrame(parent);
        card->setObjectName(QStringLiteral("aiCodeCard"));
        card->SetBox(m_pal.bg, Ac(m_pal.text, 46), 6);
        card->setStyleSheet(QStringLiteral(
            "QLabel#aiCodeLang{color:%1;font-family:Consolas,'Cascadia Mono',monospace;"
            "font-size:10px;background:transparent;}"
            "QToolButton#aiCodeCopy{color:%1;background:transparent;border:0;padding:1px 4px;"
            "font-size:10px;}QToolButton#aiCodeCopy:hover{color:%2;background:%3;border-radius:3px;}"
            "QPlainTextEdit{background:%4;color:%2;border:0;"
            "font-family:Consolas,'Cascadia Mono',monospace;font-size:11px;}")
                                .arg(Hex(m_pal.tertiary), Hex(m_pal.text), Rgba(m_pal.text, 31),
                                     Hex(m_pal.bg)));
        card->setFixedWidth(width);

        auto* lay = new QVBoxLayout(card);
        lay->setContentsMargins(1, 1, 1, 1);
        lay->setSpacing(0);
        auto* head = new AaFrame(card);
        head->setObjectName(QStringLiteral("aiCodeHead"));
        head->SetHeaderStyle(Ac(m_pal.text, 10), Ac(m_pal.text, 46), 5);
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
        AttachEditorMenu(edit);   /* 只读代码卡：右键给 复制/复制全部/全选（不弹 Qt 英文菜单） */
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

    /* mermaid 图表卡：头部（图表类型 + 复制源码）+ 原生绘制的图表控件。 */
    QWidget* MakeMermaidCard(const QString& info, const QString& code, int width, QWidget* parent) {
        Q_UNUSED(info);
        if (code.trimmed().isEmpty()) return nullptr;
        const int bodyW = std::max(80, width - 2);
        QWidget* chart = BuildMermaidChart(code, bodyW, m_pal.bg, m_pal.text, m_pal.secondary, m_pal.tertiary,
                                           m_pal.accent, m_pal.cyan, m_pal.emerald, m_pal.amber, m_pal.pink,
                                           Ac(m_pal.text, 40), PanelFont(11.5), parent);
        if (!chart) return nullptr;
        const QString kind = MermaidKindName(code);
        auto* card = new AaFrame(parent);
        card->setObjectName(QStringLiteral("aiCodeCard"));
        card->SetBox(m_pal.bg, Ac(m_pal.text, 46), 6);
        card->setStyleSheet(QStringLiteral(
            "QLabel#aiMmLang{color:%1;font-family:Consolas,'Cascadia Mono',monospace;"
            "font-size:10px;background:transparent;}"
            "QToolButton#aiMmCopy{color:%1;background:transparent;border:0;padding:1px 4px;"
            "font-size:10px;}QToolButton#aiMmCopy:hover{color:%2;background:%3;border-radius:3px;}")
                                .arg(Hex(m_pal.tertiary), Hex(m_pal.text), Rgba(m_pal.text, 31)));
        card->setFixedWidth(width);
        auto* lay = new QVBoxLayout(card);
        lay->setContentsMargins(1, 1, 1, 1);
        lay->setSpacing(0);
        auto* head = new AaFrame(card);
        head->setObjectName(QStringLiteral("aiMmHead"));
        head->SetHeaderStyle(Ac(m_pal.text, 10), Ac(m_pal.text, 46), 5);
        head->setFixedHeight(25);
        auto* hLay = new QHBoxLayout(head);
        hLay->setContentsMargins(8, 0, 6, 0);
        hLay->setSpacing(4);
        auto* langLab = new QLabel(
            QStringLiteral("MERMAID · %1").arg(kind.isEmpty() ? QStringLiteral("图表") : kind), head);
        langLab->setObjectName(QStringLiteral("aiMmLang"));
        auto* copy = new QToolButton(head);
        copy->setObjectName(QStringLiteral("aiMmCopy"));
        copy->setText(QStringLiteral("复制"));
        copy->setCursor(Qt::PointingHandCursor);
        copy->setFixedHeight(20);
        hLay->addWidget(langLab);
        hLay->addStretch(1);
        hLay->addWidget(copy);
        lay->addWidget(head);
        lay->addWidget(chart);
        card->setFixedHeight(25 + chart->height() + 2);
        connect(copy, &QToolButton::clicked, this, [this, code] {
            QApplication::clipboard()->setText(code);
            ShowToast(QStringLiteral("图表源码已复制"), false);
        });
        return card;
    }

    /* Markdown 正文按围栏切成「文本段 + 代码卡片」：文本仍走 QTextBrowser，
       代码走 NoWrap 的独立编辑区，避免长行被硬折成多截。 */
    QFrame* MakeMarkdownBubble(const std::wstring& w, int maxW, bool err, QWidget* parent,
                               bool flat = false) {
        const QString md = Qs(w);
        const int padX = flat ? 10 : 14;
        const int padY = flat ? 7 : 10;
        const int contentW = std::max(36, maxW - padX * 2);
        auto* frame = new AaFrame(parent);
        frame->setObjectName(QStringLiteral("aiBubble"));
        const QColor bg = err ? Mix(m_pal.pink, m_pal.raised, 0.12) : m_pal.raised;
        const QColor border = err ? QColor(m_pal.pink.red(), m_pal.pink.green(), m_pal.pink.blue(), 107)
                                  : QColor(m_pal.text.red(), m_pal.text.green(), m_pal.text.blue(), 26);
        if (flat) frame->SetBox(Qt::transparent, Qt::transparent, 0);
        else frame->SetBox(bg, border, 12);
        auto* lay = new QVBoxLayout(frame);
        lay->setContentsMargins(padX, padY, padX, padY);
        lay->setSpacing(8);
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
            const QString fenceCode = md.mid(codeStart, close - codeStart);
            /* ```mermaid 围栏：Qt 面板没有 WebView/mermaid.js，改走原生 QPainter 图表卡
               （ai_mermaid.cpp）；解析不了/类型未支持时回落普通代码卡，源码不丢。 */
            QWidget* fenceCard = nullptr;
            const QString fenceLang = info.trimmed();
            const QString fenceLow = fenceLang.toLower();
            if (fenceLow == QStringLiteral("mermaid") || fenceLow.startsWith(QStringLiteral("mermaid "))) {
                fenceCard = MakeMermaidCard(fenceLang, fenceCode, contentW, frame);
            }
            if (!fenceCard) fenceCard = MakeCodeCard(info, fenceCode, contentW, frame);
            add(fenceCard);
            pos = close + 4;
            if (pos < md.size() && md.at(pos) == QLatin1Char('\n')) ++pos;
        }

        for (int i = 0; i < count; ++i) {
            if (QWidget* child = lay->itemAt(i)->widget()) {
                extraH += child->height();
                if (i) extraH += 8;
            }
        }
        frame->setFixedSize(contentW + padX * 2, extraH + padY * 2);
        frame->setProperty("aiBaseOuterW", contentW + padX * 2);
        frame->setProperty("aiBaseMaxW", maxW);
        frame->setProperty("aiIdealW", -1);
        return frame;
    }

    QFrame* MakeBubble(const QString& html, int maxW, bool user, bool err, QWidget* parent,
                       bool flat = false) {
        const ViewHtmlEntry constEntry = GetViewEntry(html, flat);
        const QString finalHtml = constEntry.finalHtml;
        const int padX = flat ? 10 : 14;
        const int padY = flat ? 7 : 10;
        const QColor fg = flat ? Mix(m_pal.secondary, m_pal.tertiary, 0.62) : m_pal.text;

        auto* frame = new AaFrame(parent);
        frame->setObjectName(QStringLiteral("aiBubble"));
        const QColor bg = user ? Mix(m_pal.userAccent, m_pal.raised, 0.20)
                               : (err ? Mix(m_pal.pink, m_pal.raised, 0.12) : m_pal.raised);
        const QColor border = user ? QColor(m_pal.userAccent.red(), m_pal.userAccent.green(),
                                            m_pal.userAccent.blue(), 88)
                                   : (err ? QColor(m_pal.pink.red(), m_pal.pink.green(),
                                                   m_pal.pink.blue(), 107)
                                          : QColor(m_pal.text.red(), m_pal.text.green(),
                                                   m_pal.text.blue(), 26));
        if (flat) frame->SetBox(Qt::transparent, Qt::transparent, 0);
        else frame->SetBox(bg, border, 12);
        frame->setStyleSheet(QStringLiteral(
            "QTextBrowser{background:transparent;border:0;padding:0;margin:0;"
            "selection-background-color:%1;selection-color:#ffffff;}")
                                 .arg(Hex(m_pal.accent)));

        auto* lay = new QVBoxLayout(frame);
        lay->setContentsMargins(padX, padY, padX, padY);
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
        QTextDocument* doc = b->document();
        doc->setDocumentMargin(0);
        doc->setDefaultFont(PanelFont(13));
        doc->setDefaultStyleSheet(HtmlCss(flat));
        b->setHtml(finalHtml);
        StyleHeadingHinting(doc, finalHtml);
        if (finalHtml.contains(QLatin1String("<table"))) StyleTables(doc);

        /* 宽度与高度直接用这一颗真文档算：省掉旧版临时 QTextDocument 的整套 setHtml/StyleTables。
           idealWidth / longPlain 也缓存在 entry 里（仅短气泡首次算一次）。 */
        auto keyIt = m_viewHtmlCache.find(ViewCacheKey(html, flat));
        if (!keyIt.value().metaDone) {
            doc->setTextWidth(-1);
            double ideal = doc->idealWidth();
            if (ideal < 20) ideal = 40;
            keyIt.value().idealInnerW = static_cast<int>(std::ceil(ideal + 2.0));
            keyIt.value().longPlain = !user && b->toPlainText().trimmed().size() > 30;
            keyIt.value().metaDone = true;
        }
        const int idealInnerW = keyIt.value().idealInnerW;
        const bool fullW = flat || keyIt.value().longPlain;
        int innerW = fullW ? std::max(36, maxW - padX * 2)
                           : std::max(36, std::min(idealInnerW, maxW - padX * 2));
        doc->setTextWidth(innerW);
        const int textH = std::max(16, static_cast<int>(std::ceil(doc->size().height())));

        frame->setFixedSize(innerW + padX * 2, textH + padY * 2);
        frame->setProperty("aiBaseOuterW", innerW + padX * 2);
        frame->setProperty("aiBaseMaxW", maxW);
        /* 拖动结束做非破坏性重排时按工厂同一公式重算 innerW：-1 表示吃满容器宽，正值为理想宽上限。 */
        frame->setProperty("aiIdealW", fullW ? -1 : idealInnerW);
        b->setFixedSize(innerW, textH);
        TintBrowser(b, fg);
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
                img->SetBox(Ac(m_pal.text, 18), Ac(m_pal.text, 46), 6);
                img->setToolTip(AttDisplayName(a));
                img->setCursor(Qt::PointingHandCursor);
                const AiAttach copy = a;
                img->onClick = [this, copy] { OpenLightbox(copy); };
                return img;
            }
        }
        auto* chip = new AaFrame(parent);
        chip->setMaximumWidth(std::max(80, maxW));
        chip->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        chip->SetBox(Ac(m_pal.text, 13), Ac(m_pal.text, 46), 6);
        chip->setStyleSheet(QStringLiteral("QLabel{background:transparent;}"));
        auto* lay = new QHBoxLayout(chip);
        lay->setContentsMargins(9, 4, 9, 4);
        lay->setSpacing(5);
        auto* icon = MakeGlyphLabel(a.kind == 0 ? AiGlyph::File
                                                : (a.kind == 1 ? AiGlyph::Video : AiGlyph::Audio),
                                    15, m_pal.tertiary, chip);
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
        del->setIcon(MakeGlyphIcon(AiGlyph::Trash, 13, m_pal.tertiary));
        del->setIconSize(QSize(13, 13));
        del->setFixedSize(24, 24);
        del->setCursor(Qt::PointingHandCursor);
        del->setToolTip(QStringLiteral("删除此条问答 (含回复; 需二次确认)"));
        del->hide();
        const QString delBase = QStringLiteral(
            "QToolButton#aiUserDel{background:transparent;border:0;border-radius:6px;color:%1;"
            "font-size:11px;font-weight:600;padding:0;}"
            "QToolButton#aiUserDel:hover{background:%2;color:%3;}")
            .arg(Hex(m_pal.tertiary), Rgba(m_pal.pink, 34), Hex(m_pal.pink));
        del->setStyleSheet(delBase);
        QTimer* disarmTimer = new QTimer(del);
        disarmTimer->setSingleShot(true);
        connect(disarmTimer, &QTimer::timeout, del, [this, del, delBase] {
            del->setProperty("armed", false);
            del->setText(QString());
            del->setIcon(MakeGlyphIcon(AiGlyph::Trash, 13, m_pal.tertiary));
            del->setIconSize(QSize(13, 13));
            del->setFixedSize(24, 24);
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
                del->setIcon(QIcon());
                del->setText(QStringLiteral("确认删除"));
                del->setFixedSize(62, 24);
                del->setStyleSheet(QStringLiteral(
                    "QToolButton#aiUserDel{background:%1;border:0;border-radius:6px;color:%2;"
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
        col->setProperty("aiWMax", true);
        lay->addWidget(del, 0, Qt::AlignVCenter);
        lay->addWidget(col);
        auto* avatar = new AvatarDot(AiGlyph::User, false,
                                     QColor(m_pal.text.red(), m_pal.text.green(), m_pal.text.blue(), 28),
                                     m_pal.secondary, row);
        lay->addWidget(avatar, 0, Qt::AlignTop);
        return row;
    }

    QFrame* MakeReasoningCard(AiMsg& m, int maxW, QWidget* parent = nullptr, bool flat = false,
                              QLabel** outBody = nullptr) {
        auto* card = new AaClickableFrame(parent ? parent : m_thread);
        card->setObjectName(QStringLiteral("aiReasonCard"));
        card->setMaximumWidth(maxW);
        card->setProperty("aiWMax", true);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        if (flat) card->SetBox(Qt::transparent, Qt::transparent, 0);
        else card->SetBox(Ac(m_pal.text, 8), Ac(m_pal.text, 46), 8);
        if (!flat) card->setStyleSheet(QStringLiteral("QLabel{background:transparent;}"));
        auto* lay = new QVBoxLayout(card);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(0);

        const bool thinking = m_sess && m_sess->sending && m.text.empty();
        auto* head = new ClickableFrame(card);
        head->setCursor(Qt::PointingHandCursor);
        auto* hLay = new QHBoxLayout(head);
        hLay->setContentsMargins(10, 6, 10, 6);
        hLay->setSpacing(6);
        const QColor reasonCol = Mix(m_pal.secondary, m_pal.tertiary, 0.62);
        auto* ic = MakeGlyphLabel(AiGlyph::Spark, 12, reasonCol, head);
        auto* label = new QLabel(thinking ? QStringLiteral("正在深度思考…")
                                          : QStringLiteral("已深度思考（推理过程）"), head);
        label->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11.5px;")
                                 .arg(Hex(reasonCol)));
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto* arr = new QLabel(head);
        arr->setFixedSize(16, 16);
        arr->setAlignment(Qt::AlignCenter);
        arr->setStyleSheet(QStringLiteral("background:transparent;"));
        arr->setAttribute(Qt::WA_TransparentForMouseEvents);
        hLay->addWidget(ic);
        hLay->addWidget(label, 1);
        hLay->addWidget(arr);
        lay->addWidget(head);

        auto* body = new QLabel(card);
        body->setTextFormat(Qt::RichText);
        body->setText(ReasoningBodyHtml(m.reason));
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
        SetChevron(arr, 12, m_pal.tertiary, open);
        card->onClick = [this, &m, body, arr, card] {
            m.reasonOpen = !body->isVisible();
            body->setVisible(m.reasonOpen);
            SetChevron(arr, 12, m_pal.tertiary, m.reasonOpen);
            card->updateGeometry();
            FitStepLabels();
        };
        head->onClick = card->onClick;
        if (outBody) *outBody = body;
        return card;
    }

    QFrame* MakeStepCard(AiToolStep& st, int maxW, QWidget* parent, size_t mi, size_t si,
                         bool flat = false) {
        auto* card = new AaFrame(parent);
        card->setObjectName(QStringLiteral("aiStepCard"));
        card->setMaximumWidth(maxW);
        card->setProperty("aiWMax", true);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        const bool failed = st.state == 3;
        if (flat) card->SetBox(Qt::transparent, Qt::transparent, 0);
        else card->SetBox(Mix(m_pal.text, m_pal.bg, 0.05), failed ? Ac(m_pal.pink, 97) : Ac(m_pal.text, 46), 5);
        if (!flat) card->setStyleSheet(QStringLiteral("QLabel{background:transparent;}"));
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
        auto* arr = new QLabel(head);
        arr->setFixedSize(16, 16);
        arr->setAlignment(Qt::AlignCenter);
        arr->setStyleSheet(QStringLiteral("background:transparent;"));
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
            auto* lab = new StepWrapLabel(text, body);
            lab->setTextFormat(Qt::AutoText);
            lab->setWordWrap(true);
            lab->setMinimumWidth(0);
            lab->setTextInteractionFlags(Qt::TextSelectableByMouse);
            lab->setStyleSheet(QStringLiteral("color:%1;background:transparent;font-size:11px;")
                                   .arg(Hex(color)));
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
                auto* lab = new StepWrapLabel(html, box);
                lab->setTextFormat(Qt::RichText);
                lab->setWordWrap(true);
                lab->setMinimumWidth(0);
                lab->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
                lab->setStyleSheet(QStringLiteral("background:transparent;font-size:11px;"));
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
            auto* box = new AaFrame(body);
            box->SetBox(Ac(m_pal.amber, 20), Ac(m_pal.amber, 90), 5);
            box->setStyleSheet(QStringLiteral("QLabel{background:transparent;}"));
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
        SetChevron(arr, 11, m_pal.tertiary, body->isVisible());
        lay->addWidget(body);
        head->onClick = [this, &st, body, arr, card] {
            st.open = !body->isVisible();
            body->setVisible(st.open);
            SetChevron(arr, 11, m_pal.tertiary, st.open);
            card->updateGeometry();
            FitStepLabels();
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
                col->setProperty("aiWMax", true);
                return col;
            }
        }
        auto* group = new AaClickableFrame(parent);
        group->setObjectName(QStringLiteral("aiToolGroup"));
        group->setMaximumWidth(maxW);
        group->setProperty("aiWMax", true);
        group->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        if (flat) group->SetBox(Qt::transparent, Qt::transparent, 0);
        else group->SetBox(Mix(m_pal.text, m_pal.bg, 0.03), Ac(m_pal.text, 46), 5);
        if (!flat) group->setStyleSheet(QStringLiteral("QLabel{background:transparent;}"));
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
        auto* arr = new QLabel(head);
        arr->setFixedSize(16, 16);
        arr->setAlignment(Qt::AlignCenter);
        arr->setStyleSheet(QStringLiteral("background:transparent;"));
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
        SetChevron(arr, 11, m_pal.tertiary, open);
        lay->addWidget(body);
        group->onClick = [this, body, arr, openKey, group] {
            const bool now = !body->isVisible();
            body->setVisible(now);
            SetChevron(arr, 11, m_pal.tertiary, now);
            m_toolOpen.insert(openKey, now);
            group->updateGeometry();
            FitStepLabels();
        };
        head->onClick = group->onClick;
        return group;
    }

    QWidget* MakeAssistantTurn(size_t& i, int maxW) {
        auto* row = new QWidget(m_thread);
        auto* lay = new QHBoxLayout(row);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(10);
        auto* avatar = new AvatarDot(AiGlyph::Spark, true,
                                     QColor(m_pal.accent.red(), m_pal.accent.green(),
                                            m_pal.accent.blue(), 46),
                                     m_pal.accent, row);
        lay->addWidget(avatar, 0, Qt::AlignTop);

        auto* col = new QWidget(row);
        auto* colLay = new QVBoxLayout(col);
        colLay->setContentsMargins(0, 0, 0, 0);
        colLay->setSpacing(8);
        col->setMaximumWidth(maxW);
        col->setProperty("aiWMax", true);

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

        auto* log = new AaFrame(col);
        log->setObjectName(QStringLiteral("aiTurnLog"));
        log->SetBox(Ac(m_pal.text, 8), Ac(m_pal.text, 46), 8);
        log->setMaximumWidth(maxW);
        log->setProperty("aiWMax", true);
        log->setMinimumWidth(0);
        log->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        log->setStyleSheet(QStringLiteral(
            "QFrame#aiTurnLogHead{background:transparent;border:0;}"
            "QFrame#aiTurnLogHead:hover{background:%1;}"
            "QLabel{background:transparent;}")
                               .arg(Rgba(m_pal.accent, 20)));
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
        auto* ic = MakeGlyphLabel(AiGlyph::Spark, 12, reasoningCol, head);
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
        auto* arr = new QLabel(head);
        arr->setFixedSize(16, 16);
        arr->setAlignment(Qt::AlignCenter);
        arr->setStyleSheet(QStringLiteral("background:transparent;"));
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
                if (!m.reason.empty()) {
                    QLabel* rbody = nullptr;
                    addRow(MakeReasoningCard(m, innerW, body, true, &rbody));
                    if (k + 1 == m_sess->msgs.size()) m_tailReason = rbody;
                }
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
            SetChevron(arr, 11, m_pal.tertiary, open);
            head->onClick = [this, key, body, arr, log] {
                const bool now = !body->isVisible();
                body->setVisible(now);
                SetChevron(arr, 11, m_pal.tertiary, now);
                m_turnLogOpen.insert(key, now);
                log->updateGeometry();
                FitStepLabels();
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
                /* 最后一条消息的正文气泡 = 流式尾部增量更新的绑定目标（见 SyncTail）。 */
                if (finalIdx + 1 == m_sess->msgs.size())
                    BindTailBubble(bubble, col, colLay, maxW, finalIdx);

                auto* meta = new QWidget(col);
                auto* mLay = new QHBoxLayout(meta);
                mLay->setContentsMargins(0, 0, 0, 0);
                mLay->setSpacing(2);
                auto* retry = new QToolButton(meta);
                retry->setIcon(MakeGlyphIcon(AiGlyph::Retry, 16, m_pal.secondary));
                retry->setIconSize(QSize(16, 16));
                retry->setFixedSize(28, 28);
                retry->setToolTip(QStringLiteral("重新生成"));
                retry->setCursor(Qt::PointingHandCursor);
                retry->setStyleSheet(QStringLiteral(
                    "QToolButton{background:transparent;border:0;border-radius:6px;}"
                    "QToolButton:hover{background:%1;}")
                                         .arg(Rgba(m_pal.text, 28)));
                connect(retry, &QToolButton::clicked, this, [this] {
                    if (!m_sess || m_sess->sending) return;
                    Jv msg = MakeCmd(L"retry");
                    WebCommand(m_sess, msg);
                });
                auto* copy = new QToolButton(meta);
                copy->setIcon(MakeGlyphIcon(AiGlyph::Copy, 16, m_pal.secondary));
                copy->setIconSize(QSize(16, 16));
                copy->setFixedSize(28, 28);
                copy->setToolTip(QStringLiteral("复制回答"));
                copy->setCursor(Qt::PointingHandCursor);
                copy->setStyleSheet(QStringLiteral(
                    "QToolButton{background:transparent;border:0;border-radius:6px;}"
                    "QToolButton:hover{background:%1;}")
                                        .arg(Rgba(m_pal.text, 28)));
                /* 流式尾部增量会就地换气泡文字而不重建本行 → 复制必须现读 live 文本，
                   不能捕获构建那一刻的 plain（回退/截断追加后会复制到旧文）。 */
                const size_t copyIdx = finalIdx;
                connect(copy, &QToolButton::clicked, this, [this, copyIdx] {
                    if (!m_sess || copyIdx >= m_sess->msgs.size()) return;
                    QApplication::clipboard()->setText(Qs(m_sess->msgs[copyIdx].text));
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
        lay->setContentsMargins(20, 36, 20, 24);
        lay->setSpacing(10);
        auto* icon = MakeGlyphLabel(AiGlyph::Spark, 36, Mix(m_pal.accent, m_pal.text, 0.72), page);
        auto* title = new QLabel(QStringLiteral("用对话来查找和整理文件"), page);
        title->setAlignment(Qt::AlignCenter);
        title->setFont(PanelFont(15, QFont::DemiBold));
        title->setStyleSheet(QStringLiteral("color:%1;background:transparent;")
                                 .arg(Hex(m_pal.text)));
        auto* desc = new QLabel(page);
        desc->setTextFormat(Qt::RichText);
        desc->setText(QStringLiteral(
            "我可以读取索引库的全部实时数据（文件名、路径、大小、时间、分类），"
            "直接执行搜索并打开文件；每一步工具调用都会以卡片展示。"));
        desc->setAlignment(Qt::AlignHCenter);
        desc->setWordWrap(true);
        desc->setMaximumWidth(460);
        desc->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
        desc->setFont(PanelFont(12.5));
        desc->setStyleSheet(QStringLiteral("background:transparent;color:%1;")
                                .arg(Hex(Mix(m_pal.secondary, m_pal.text, 0.30))));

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
            /* 自绘圆角胶囊：QPushButton+QSS 的 border-radius 在本宿主里会被画成直角矩形 */
            auto* b = new PillButton(label, suggWrap);
            b->SetColors(Mix(m_pal.secondary, m_pal.text, 0.35), m_pal.text, m_pal.raised,
                         Ac(m_pal.text, 26), Ac(m_pal.text, 38), Ac(m_pal.accent, 140));
            b->setToolTip(prompt.isEmpty() ? label : prompt);
            connect(b, &QAbstractButton::clicked, this, [this, label, prompt] {
                SendSuggestion(prompt.isEmpty() ? label : prompt);
            });
            flow->addWidget(b);
        }
        auto* refresh = new ClickableLabel(page);
        refresh->setObjectName(QStringLiteral("aiSuggRefresh"));
        refresh->setText(QStringLiteral("换一批"));
        refresh->setFont(PanelFont(11.5));
        refresh->setAlignment(Qt::AlignCenter);
        refresh->setCursor(Qt::PointingHandCursor);
        refresh->setStyleSheet(QStringLiteral(
            "QLabel#aiSuggRefresh{background:transparent;color:%1;padding:4px 12px;}"
            "QLabel#aiSuggRefresh:hover{color:%2;}")
                                   .arg(Hex(m_pal.secondary), Hex(Mix(m_pal.accent, m_pal.text, 0.7))));
        refresh->onClick = [this] {
            g_suggOffset += 6;
            m_forceBuild = true;
            Sync();
        };
        auto* about = new ClickableLabel(page);
        about->setObjectName(QStringLiteral("aiAboutAuthor"));
        about->setText(QStringLiteral("关于作者"));
        about->setFont(PanelFont(11.5));
        about->setAlignment(Qt::AlignCenter);
        about->setCursor(Qt::PointingHandCursor);
        about->setStyleSheet(QStringLiteral(
            "QLabel#aiAboutAuthor{background:transparent;color:%1;padding:2px 4px;}"
            "QLabel#aiAboutAuthor:hover{color:%2;}")
                                .arg(Hex(m_pal.secondary), Hex(Mix(m_pal.accent, m_pal.text, 0.7))));
        about->onClick = [this] { SendSuggestion(QStringLiteral("介绍一下作者和这个软件")); };

        lay->addWidget(icon, 0, Qt::AlignHCenter);
        lay->addWidget(title);
        lay->addWidget(descRow);
        lay->addWidget(suggWrap);
        lay->addWidget(refresh, 0, Qt::AlignHCenter);
        lay->addWidget(about, 0, Qt::AlignHCenter);
        lay->addStretch(1);
        return page;
    }

    void BuildThread() {
        /* 重建守卫：同步删除旧控件时，Qt 的 ~QWidget 会向鼠标所在控件及祖先派发合成
           Leave 事件，若 eventFilter 再去 findChild 遍历正在析构的 QObject 子链表会触发 AV。
           这里在守卫期内摘下并延迟析构旧控件，eventFilter 在守卫期内直接放行。 */
        m_rebuildingThread = true;
        struct RebuildGuard {
            bool& flag;
            ~RebuildGuard() { flag = false; }
        } rebuildGuard(m_rebuildingThread);
        while (QLayoutItem* item = m_threadLayout->takeAt(0)) {
            if (QWidget* w = item->widget()) {
                w->removeEventFilter(this);
                for (QObject* child : w->findChildren<QObject*>()) child->removeEventFilter(this);
                w->hide();
                w->setParent(nullptr);
                w->deleteLater();
            }
            delete item;
        }
        /* 清掉上一帧的尾部增量绑定：本轮重建过程中 MakeAssistantTurn 会按最后一条消息重绑。 */
        m_tailValid = false;
        m_tailMsgIdx = static_cast<size_t>(-1);
        m_tailBubble.clear();
        m_tailCol.clear();
        m_tailReason.clear();
        if (!m_sess) return;
        m_lastThreadWidth = width();
        m_lastReflowW = width();
        m_bubbleList.clear();
        m_maxWList.clear();
        if (m_sess->msgs.empty()) {
            m_threadLayout->addWidget(MakeEmptyState());
            m_threadLayout->addStretch(1);
            return;
        }
        /* 列宽按滚动区可视宽现算（已排除滚动条）：行内容 = 头像 26 + 间距 10 + 气泡 maxW，
           thread 左右各留 12。旧公式用面板宽减固定值，滚动条一出现就溢出、头像被裁半。 */
        const int vpW = m_scroll
                            ? qMax(m_scroll->viewport()->width(), m_scroll->width())
                            : width();
        const int maxW = std::max(160, (vpW > 80 ? vpW : width()) - 24 - 36);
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
        RebuildWidthCache();
    }

    /* 工具明细换行标签同步：构建/开合后各标签宽度已定，统一刷一次 minimumHeight；
       后续视口宽度再变（滚动条显隐）由 StepWrapLabel::resizeEvent 自己跟随。 */
    void FitStepLabels() {
        if (!m_thread || !m_threadLayout) return;
        for (int pass = 0; pass < 3; ++pass) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            for (QLabel* base : m_thread->findChildren<QLabel*>()) {
                if (!base->property("aiStepWrap").toBool()) continue;
                auto* lab = static_cast<StepWrapLabel*>(base);
                if (!lab->isVisibleTo(m_thread) || lab->width() <= 8) continue;
                lab->ensurePolished();
                lab->SyncMinHeight();
            }
            m_threadLayout->activate();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            m_thread->adjustSize();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        }
    }

    void SyncNow() {
        if (!m_sess || !m_scroll || !m_thread) return;
        const QString key = BuildChatKey();
        m_lastKey = key;
        m_lastShapeKey = BuildChatShapeKey();
        m_lastChromeSig = BuildChromeSig();
        m_lastBuild.restart();
        m_forceBuild = false;

        QScrollBar* sb = m_scroll->verticalScrollBar();
        const bool atBottom = sb->maximum() - sb->value() <= 12;
        const int oldValue = sb->value();

        BuildThread();
        m_thread->adjustSize();
        FitStepLabels();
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
    AiChipButton* m_modelBtn = nullptr;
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
    AiScrollBar* m_threadBar = nullptr;   /* 对话区自绘纵向滚动条（换肤重着色） */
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
    AiScrollBar* m_inputBar = nullptr;    /* 输入框自绘纵向滚动条（超出 kAiInputMaxH 才出现） */
    QToolButton* m_attachBtn = nullptr;
    AiChipButton* m_filePolicy = nullptr;
    AiChipButton* m_execPolicy = nullptr;
    AiChipButton* m_syncBtn = nullptr;
    QFrame* m_usageBox = nullptr;
    UsageBar* m_usageBar = nullptr;
    QLabel* m_usageLabel = nullptr;
    bool m_usageFull = true;   /* 宽面板才显示「剩余 xx% · 用量」全文与进度条 */
    RoundIconButton* m_send = nullptr;

    QFrame* m_historySidebar = nullptr;
    QToolButton* m_sideClose = nullptr;
    QVBoxLayout* m_rootLayout = nullptr;
    QSpacerItem* m_cfgSpacer = nullptr;
    bool m_scrollInLayout = true;
    QLabel* m_historySnapshot = nullptr;
    HistoryViewport* m_histViewport = nullptr;
    QWidget* m_histHost = nullptr;
    QVBoxLayout* m_histLayout = nullptr;
    AiScrollBar* m_histBar = nullptr;
    QToolButton* m_histClear = nullptr;
    bool m_historyVisible = false;
    bool m_histClearArmed = false;
    QString m_lastHistKey;
    QHash<QString, bool> m_turnLogOpen;
    QHash<QString, bool> m_toolOpen;

    QVector<AaBoxIface*> m_aaCfgBoxes;   /* 设置页自绘抗锯齿输入框（换肤统一重着色） */
    QVector<AaPushButton*> m_aaCfgBtns;
    AaLabel* m_toast = nullptr;
    QWidget* m_lightbox = nullptr;
    AaLabel* m_lightboxImg = nullptr;
    AaToolButton* m_lightboxBtn = nullptr;
    QPixmap m_lightboxPm;
    QTimer m_throttle;
    QTimer m_liveReflowTimer;    /* 宽度变化 0ms 合并成一拍实时就地折行 */
    QTimer m_widthSettleTimer;   /* 拖宽停手 150ms 后做一次收尾统一（含工具标签测高） */
    int m_lastReflowW = 0;
    QVector<QPointer<QFrame>> m_bubbleList;     /* 缓存的气泡列表（BuildThread 末尾重建） */
    QVector<QPointer<QWidget>> m_maxWList;      /* 带 aiWMax 标记的外容器列表 */
    double m_lastUsageRatio = -1;
    bool m_lastUsageWarn = false;
    QString m_lastUsageText, m_lastUsageCss, m_lastUsageTip;
    QString m_lastPolicySig;
    QElapsedTimer m_lastBuild;
    QString m_lastKey;
    QString m_lastShapeKey;   /* 结构键（不含末条正文/推理长度）：相等 = 可走 SyncTail 增量 */
    QString m_lastChromeSig;  /* 顶栏/输入区状态签名：SyncTail 只在变化时刷 chrome */
    /* 流式尾部增量绑定（每个 AiPanelWidget 只绑「最后一条助手消息」）： */
    bool m_tailValid = false;
    size_t m_tailMsgIdx = static_cast<size_t>(-1);
    int m_tailMaxW = 0;
    QPointer<QWidget> m_tailBubble;        /* 末尾气泡外层（MakeMarkdownBubble 返回） */
    QPointer<QWidget> m_tailCol;           /* 末尾气泡所在列容器（替换/定位用） */
    QPointer<QLabel> m_tailReason;         /* 末尾消息推理卡正文（就地 setText） */
    bool m_pending = false;
    bool m_forceBuild = true;
    bool m_rebuildingThread = false;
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

void QtPanelDevLoadLatest(AiSess* s) {
    if (s && s->qt) s->qt->DevLoadLatestConv();
}

void QtPanelDevShowMermaid(AiSess* s, const char* kind) {
    if (s && s->qt && kind) s->qt->ShowMermaidDemo(QString::fromUtf8(kind));
}

void QtPanelDevExpandTools(AiSess* s) {
    if (s && s->qt) s->qt->DevExpandTools();
}
