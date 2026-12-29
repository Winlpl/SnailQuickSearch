/*
 * media_preview.cpp — 蜗牛快搜 Qt 版插件「媒体预览」（跨平台，preview + preview-panel）
 *
 * 宿主内置预览对视频/音频只有首帧与标签，不能播放。本插件在选中单个视频或音频
 * 文件时接管预览面板，用 panel.widget 提供的宿主 QWidget 容器挂载原生 Qt 控件：
 *   - 视频：画面区 + 播放/暂停、进度拖动、音量/静音、点击画面暂停、滚轮调音量
 *            + 窗口全屏 / 屏幕全屏（自绘标题栏、控制栏与光标自动隐藏，双击画面切换）
 *   - 音频：音频卡片 + 实时频谱（AnalyserNode 同口径 64 频点），同样可播放/暂停/拖动/调音量
 * 播放后端见 media_backend_win.cpp（系统 Media Foundation）与 media_backend_ffmpeg.cpp
 * （Linux/macOS 的 ffmpeg/ffplay/ffprobe），界面与后端均不依赖 QtMultimedia。
 * 空闲暂停后定时器停止，面板不播放时不做轮询，避免常驻 CPU 占用。
 */
#define NOMINMAX 1
#include "xjs_plugin_sdk.h"
#include "xunjieso.h"

#include "media_backend.h"

#include <QApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QLinearGradient>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointer>
#include <QPolygonF>
#include <QRadialGradient>
#include <QScreen>
#include <QSet>
#include <QSizePolicy>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>

namespace {

/* 切换媒体时保留旧画面，超过此时间仍未就绪才切到加载态，避免快速换源时闪一下转圈。 */
constexpr qint64 kSwitchLoadingDelayMs = 600;

/* ==================== 插件全局状态 ==================== */
XjsPluginCtx* g_ctx = nullptr;
const XjsPluginHost* g_host = nullptr;
const XjsApiPanelWidget* g_panelWidgetApi = nullptr;
XjsApiWindowState g_winStateApi = nullptr;
XjsApiWindowCmd g_winCmdApi = nullptr;
QObject* g_dispatcher = nullptr;
QHash<XjsWindowToken, QPointer<QWidget>> g_panels;
QHash<XjsWindowToken, QString> g_pendingPath;
QHash<XjsWindowToken, bool> g_pendingIsVideo;
QSet<XjsWindowToken> g_closeQueued;

const QSet<QString>& VideoExts() {
    static const QSet<QString> s = {
        QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("mov"),
        QStringLiteral("avi"), QStringLiteral("webm"), QStringLiteral("m4v"),
        QStringLiteral("flv"), QStringLiteral("wmv"), QStringLiteral("ts"),
        QStringLiteral("m2ts"), QStringLiteral("mpg"), QStringLiteral("mpeg"),
        QStringLiteral("3gp"), QStringLiteral("ogv"), QStringLiteral("rmvb"),
        QStringLiteral("rm"), QStringLiteral("vob"), QStringLiteral("asf")
    };
    return s;
}

const QSet<QString>& AudioExts() {
    static const QSet<QString> s = {
        QStringLiteral("mp3"), QStringLiteral("wav"), QStringLiteral("flac"),
        QStringLiteral("aac"), QStringLiteral("m4a"), QStringLiteral("ogg"),
        QStringLiteral("opus"), QStringLiteral("wma"), QStringLiteral("aiff"),
        QStringLiteral("aif"), QStringLiteral("ape"), QStringLiteral("dts"),
        QStringLiteral("mka"), QStringLiteral("amr"), QStringLiteral("mid"),
        QStringLiteral("midi"), QStringLiteral("ac3"), QStringLiteral("m4b")
    };
    return s;
}

QString FileExtLower(const QString& path) {
    return QFileInfo(path).suffix().toLower();
}

bool IsMediaPath(const QString& path) {
    const QString ext = FileExtLower(path);
    return VideoExts().contains(ext) || AudioExts().contains(ext);
}

bool IsVideoPath(const QString& path) {
    return VideoExts().contains(FileExtLower(path));
}

QString PathForFileId(int fileId) {
    if (fileId < 0) return QString();
    xjs_engine* eng = xjs_GetDefaultEngine();
    if (!eng) return QString();
    const char* p = xjs_db_GetPath(eng, fileId);
    if (!p || !*p) return QString();
    return QString::fromUtf8(p);
}

QString FormatSeconds(double sec) {
    if (!std::isfinite(sec) || sec < 0.0) sec = 0.0;
    const int total = static_cast<int>(sec + 0.5);
    const int h = total / 3600;
    const int m = (total % 3600) / 60;
    const int s = total % 60;
    if (h > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(h, 2, 10, QLatin1Char('0'))
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}

QColor MixColor(const QColor& a, const QColor& b, qreal t) {
    t = std::clamp<qreal>(t, 0.0, 1.0);
    return QColor(qRound(a.red() * (1.0 - t) + b.red() * t),
                  qRound(a.green() * (1.0 - t) + b.green() * t),
                  qRound(a.blue() * (1.0 - t) + b.blue() * t));
}

QColor ColorFromJson(const QJsonObject& o, const char* key, const QColor& def) {
    const QColor c(o.value(QString::fromUtf8(key)).toString());
    return c.isValid() ? c : def;
}

struct MediaSkin {
    QColor bg1 = QColor(20, 23, 31);
    QColor bg2 = QColor(27, 32, 48);
    QColor panel = QColor(25, 29, 39);
    QColor text = QColor(232, 235, 242);
    QColor dim = QColor(150, 158, 175);
    QColor accent = QColor(80, 150, 255);
    QColor line = QColor(55, 62, 78);
    double zoom = 1.0;
    QString font = QStringLiteral("Microsoft YaHei UI");
    bool dark = true;
};

MediaSkin DefaultSkin() { return MediaSkin(); }

MediaSkin ParseSkin(const QByteArray& json) {
    MediaSkin s = DefaultSkin();
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    if (o.isEmpty()) return s;
    s.bg1 = ColorFromJson(o, "bg1", s.bg1);
    s.bg2 = ColorFromJson(o, "bg2", s.bg2);
    s.panel = ColorFromJson(o, "panel", s.panel);
    s.text = ColorFromJson(o, "text", s.text);
    s.dim = ColorFromJson(o, "dim", s.dim);
    s.accent = ColorFromJson(o, "accent", s.accent);
    s.line = ColorFromJson(o, "line", s.line);
    const double z = o.value(QStringLiteral("zoom")).toDouble(1.0);
    if (std::isfinite(z) && z > 0.0) s.zoom = std::clamp(z, 0.6, 2.4);
    const QString f = o.value(QStringLiteral("font")).toString();
    if (!f.trimmed().isEmpty()) s.font = f;
    const int lum = (s.panel.red() * 299 + s.panel.green() * 587 + s.panel.blue() * 114) / 1000;
    s.dark = lum < 128;
    return s;
}

QFont SkinFont(const MediaSkin& s, double pt, bool bold, QFont::Weight weight = QFont::Normal) {
    QFont f;
    f.setFamily(s.font);
    f.setPointSizeF(std::max(6.0, pt * s.zoom));
    f.setBold(bold);
    if (weight != QFont::Normal) f.setWeight(weight);
    return f;
}

QString BuildSliderStyle(const MediaSkin& s, double z) {
    const int groove = std::max(3, qRound(4 * z));
    const int handle = std::max(10, qRound(12 * z));
    const int rad = std::max(2, groove / 2);
    const int hrad = std::max(5, handle / 2);
    const int margin = -std::max(2, (handle - groove) / 2);
    const QString line = s.line.name();
    const QString accent = s.accent.name();
    return QStringLiteral(
        "QSlider { background: transparent; }"
        "QSlider::groove:horizontal { height: %1px; background: %2; border-radius: %3px; }"
        "QSlider::sub-page:horizontal { background: %4; border-radius: %3px; }"
        "QSlider::add-page:horizontal { background: %2; border-radius: %3px; }"
        "QSlider::handle:horizontal { width: %5px; height: %5px; margin: %6px 0;"
        " border-radius: %7px; background: %4; }"
        "QSlider::handle:horizontal:hover { background: %8; }")
        .arg(groove)
        .arg(line)
        .arg(rad)
        .arg(accent)
        .arg(handle)
        .arg(margin)
        .arg(hrad)
        .arg(s.accent.lighter(122).name());
}

/* ==================== 小图标按钮 ==================== */
class MediaButton : public QWidget {
public:
    enum Icon {
        Play, Pause, Mute, Volume, CloseIcon,
        Fullscreen, ScreenFullscreen, PinIcon, MinIcon, MaxIcon
    };
    MediaButton(Icon icon, int sizePx, QWidget* parent = nullptr)
        : QWidget(parent), m_icon(icon) {
        setFixedSize(sizePx, sizePx);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setFocusPolicy(Qt::NoFocus);
    }
    std::function<void()> onClicked;
    void SetIcon(Icon icon) {
        if (m_icon == icon) return;
        m_icon = icon;
        update();
    }
    void SetSkin(const MediaSkin& s) {
        m_skin = s;
        update();
    }
    void SetActive(bool on) {
        if (m_active == on) return;
        m_active = on;
        update();
    }

protected:
    void enterEvent(QEnterEvent*) override { m_hover = true; update(); }
    void leaveEvent(QEvent*) override { m_hover = false; m_down = false; update(); }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton) {
            m_down = true;
            update();
            e->accept();
            return;
        }
        QWidget::mousePressEvent(e);
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && m_down) {
            m_down = false;
            update();
            const bool inside = rect().contains(e->pos());
            e->accept();
            if (inside && onClicked) onClicked();
            return;
        }
        QWidget::mouseReleaseEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = rect();
        const qreal rad = r.width() * 0.5;
        if (m_hover || m_down) {
            QColor bg = m_icon == CloseIcon ? QColor(220, 72, 72) : m_skin.accent;
            bg.setAlpha(m_down ? 70 : 40);
            p.setPen(Qt::NoPen);
            p.setBrush(bg);
            p.drawRoundedRect(r.adjusted(1, 1, -1, -1), rad, rad);
        }
        QColor fg = m_icon == CloseIcon && m_hover ? QColor(255, 255, 255) : m_skin.text;
        if (m_icon == Play || m_icon == Pause) fg = m_skin.accent.lighter(115);
        if (m_active) fg = m_skin.accent.lighter(118);
        if (m_icon == PinIcon && m_active) {
            p.save();
            p.translate(r.center());
            p.rotate(45.0);
            p.translate(-r.center());
            DrawIcon(p, r, fg);
            p.restore();
            return;
        }
        DrawIcon(p, r, fg);
    }

private:
    void DrawIcon(QPainter& p, const QRectF& r, const QColor& fg) {
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        const qreal side = std::min(r.width(), r.height()) * 0.46;
        const QPointF c = r.center();
        p.save();
        p.translate(c);
        const qreal unit = side / 24.0;
        p.scale(unit, unit);
        switch (m_icon) {
        case Play: {
            QPolygonF tri;
            tri << QPointF(-7, -9) << QPointF(10, 0) << QPointF(-7, 9);
            p.drawPolygon(tri);
            break;
        }
        case Pause:
            p.drawRoundedRect(QRectF(-7, -8, 5, 16), 1.5, 1.5);
            p.drawRoundedRect(QRectF(2, -8, 5, 16), 1.5, 1.5);
            break;
        case Mute:
        case Volume: {
            QPolygonF spk;
            spk << QPointF(-10, -3.5) << QPointF(-5.5, -3.5) << QPointF(0, -8)
                << QPointF(0, 8) << QPointF(-5.5, 3.5) << QPointF(-10, 3.5);
            p.drawPolygon(spk);
            QPen pen(fg, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            if (m_icon == Volume) {
                p.drawArc(QRectF(2, -5, 10, 10), -55 * 16, 110 * 16);
                p.drawArc(QRectF(2, -8, 15, 16), -50 * 16, 100 * 16);
            } else {
                p.drawLine(QPointF(4, -4), QPointF(11, 4));
                p.drawLine(QPointF(11, -4), QPointF(4, 4));
            }
            break;
        }
        case CloseIcon:
        case MinIcon: {
            QPen pen(fg, m_icon == MinIcon ? 2.0 : 2.2, Qt::SolidLine, Qt::RoundCap);
            p.setPen(pen);
            if (m_icon == MinIcon) {
                p.drawLine(QPointF(-7, 0), QPointF(7, 0));
            } else {
                p.drawLine(QPointF(-6.5, -6.5), QPointF(6.5, 6.5));
                p.drawLine(QPointF(6.5, -6.5), QPointF(-6.5, 6.5));
            }
            break;
        }
        case MaxIcon: {
            QPen pen(fg, 2.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            p.drawRect(QRectF(-6.5, -6.5, 13, 13));
            break;
        }
        case Fullscreen: {
            /* 四个 L 形角，还原窗口全屏图标 */
            QPen pen(fg, 2.6, Qt::SolidLine, Qt::FlatCap, Qt::MiterJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            auto corner = [&p](const QPointF& a, const QPointF& b, const QPointF& d) {
                QPainterPath path;
                path.moveTo(a);
                path.lineTo(b);
                path.lineTo(d);
                p.drawPath(path);
            };
            corner(QPointF(-8, -3), QPointF(-8, -8), QPointF(-3, -8));
            corner(QPointF(3, -8), QPointF(8, -8), QPointF(8, -3));
            corner(QPointF(8, 3), QPointF(8, 8), QPointF(3, 8));
            corner(QPointF(-3, 8), QPointF(-8, 8), QPointF(-8, 3));
            break;
        }
        case ScreenFullscreen: {
            /* 显示器 + 右上/右下展开角 */
            QPen pen(fg, 1.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(-10, -8.5, 16.5, 11.5), 2.0, 2.0);
            p.drawLine(QPointF(-1.75, 3.0), QPointF(-1.75, 7.5));
            p.drawLine(QPointF(-5.5, 7.5), QPointF(2.0, 7.5));
            p.drawLine(QPointF(10.5, -6.0), QPointF(10.5, -8.5));
            p.drawLine(QPointF(10.5, -8.5), QPointF(8.0, -8.5));
            p.drawLine(QPointF(10.5, -0.5), QPointF(10.5, 2.0));
            p.drawLine(QPointF(10.5, 2.0), QPointF(8.0, 2.0));
            break;
        }
        case PinIcon: {
            QPen pen(fg, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            QPainterPath head;
            head.moveTo(-3.2, -8.5);
            head.lineTo(3.2, -8.5);
            head.lineTo(2.5, -4.0);
            head.lineTo(5.2, -1.2);
            head.lineTo(5.2, 0.4);
            head.lineTo(-5.2, 0.4);
            head.lineTo(-5.2, -1.2);
            head.lineTo(-2.5, -4.0);
            head.closeSubpath();
            p.drawPath(head);
            p.drawLine(QPointF(0, 0.4), QPointF(0, 9.0));
            break;
        }
        }
        p.restore();
    }

    Icon m_icon;
    MediaSkin m_skin;
    bool m_hover = false;
    bool m_down = false;
    bool m_active = false;
};

/* ==================== 顶部标题带（含关闭按钮） ==================== */
class HeaderWidget : public QWidget {
public:
    explicit HeaderWidget(QWidget* parent = nullptr) : QWidget(parent) {
        m_close = new MediaButton(MediaButton::CloseIcon, 26, this);
        m_close->onClicked = [this]() {
            if (onCloseRequested) onCloseRequested();
        };
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    std::function<void()> onCloseRequested;

    void SetTitle(const QString& filePath, const QString& kind) {
        m_path = filePath;
        m_name = QFileInfo(filePath).fileName();
        m_kind = kind;
        update();
    }
    void SetKind(const QString& kind) {
        if (m_kind == kind) return;
        m_kind = kind;
        update();
    }
    QString FileName() const { return m_name; }
    void SetSkin(const MediaSkin& s) {
        m_skin = s;
        setFixedHeight(std::max(34, qRound(46 * s.zoom)));
        const int btn = std::max(22, qRound(26 * s.zoom));
        m_close->setFixedSize(btn, btn);
        m_close->SetSkin(s);
        RepositionButtons();
        update();
    }

protected:
    void resizeEvent(QResizeEvent*) override { RepositionButtons(); }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = rect();
        const QColor base = MixColor(m_skin.panel, m_skin.bg2, m_skin.dark ? 0.55 : 0.35);
        p.fillRect(r, base);
        p.setPen(QPen(m_skin.line, 1));
        p.drawLine(QPointF(0, r.height() - 0.5), QPointF(r.width(), r.height() - 0.5));

        const qreal z = m_skin.zoom;
        const qreal pad = 14.0 * z;
        const qreal badge = std::min<qreal>(r.height() - 14.0 * z, 26.0 * z);
        const QRectF br(pad, (r.height() - badge) / 2.0, badge, badge);
        QLinearGradient g(br.topLeft(), br.bottomRight());
        g.setColorAt(0.0, m_skin.accent.lighter(112));
        g.setColorAt(1.0, m_skin.accent.darker(118));
        p.setPen(Qt::NoPen);
        p.setBrush(g);
        p.drawRoundedRect(br, badge * 0.28, badge * 0.28);
        /* 媒体图标：小播放三角 + 声波 */
        p.save();
        p.translate(br.center());
        const qreal u = badge / 24.0;
        p.scale(u, u);
        p.setBrush(QColor(255, 255, 255, 238));
        QPolygonF tri;
        tri << QPointF(-6, -7) << QPointF(7, 0) << QPointF(-6, 7);
        p.drawPolygon(tri);
        p.restore();

        const qreal textLeft = br.right() + 10.0 * z;
        const qreal textRight = m_close ? m_close->x() - 8.0 * z : r.width() - pad;
        const qreal avail = std::max<qreal>(10.0, textRight - textLeft);
        const QFont titleFont = SkinFont(m_skin, 10.5, true);
        const QFont kindFont = SkinFont(m_skin, 8.0, false);
        const QFontMetricsF tfm(titleFont);
        p.setFont(titleFont);
        p.setPen(m_skin.text);
        const QString elided = tfm.elidedText(m_name.isEmpty() ? QStringLiteral("媒体预览") : m_name,
                                              Qt::ElideMiddle, avail);
        const bool twoLine = r.height() >= 40;
        if (twoLine) {
            p.drawText(QRectF(textLeft, r.height() * 0.5 - 19.0 * z, avail, 19.0 * z),
                       Qt::AlignLeft | Qt::AlignVCenter, elided);
            p.setFont(kindFont);
            p.setPen(m_skin.dim);
            p.drawText(QRectF(textLeft, r.height() * 0.5 + 1.0 * z, avail, 15.0 * z),
                       Qt::AlignLeft | Qt::AlignVCenter, m_kind);
        } else {
            p.drawText(QRectF(textLeft, 0, avail, r.height()),
                       Qt::AlignLeft | Qt::AlignVCenter, elided);
        }
    }

private:
    void RepositionButtons() {
        if (!m_close) return;
        const int margin = std::max(6, qRound(10 * m_skin.zoom));
        m_close->move(width() - m_close->width() - margin,
                      (height() - m_close->height()) / 2);
    }
    QString m_path;
    QString m_name;
    QString m_kind = QStringLiteral("媒体");
    MediaSkin m_skin;
    MediaButton* m_close = nullptr;
};

/* ==================== 画面区（视频帧 / 音频卡片 / 状态） ==================== */
class FrameView : public QWidget {
public:
    explicit FrameView(QWidget* parent = nullptr) : QWidget(parent) {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMinimumHeight(60);
        setMouseTracking(true);
        setCursor(Qt::ArrowCursor);
    }
    std::function<void()> onTogglePlay;
    std::function<void(bool)> onSetPlaying; /* 拖动唱臂松手：拖到黑胶=播放，拖回停靠架=暂停 */
    std::function<void()> onReload;
    std::function<void(int)> onWheelVolume;
    std::function<void()> onActivate;
    std::function<void(int, int)> onDisplaySize;
    std::function<void()> onToggleFullscreen;
    std::function<void(double)> onSeekFraction;
    bool m_fullscreen = false;
    bool IsScrubbing() const { return m_scrubbing; }

    void SetSpecWidget(QWidget* w) {
        m_spec = w;
        PositionSpec();
    }
    void SetFileName(const QString& name) {
        if (m_fileName == name) return;
        m_fileName = name;
        m_vinylCache = QPixmap();
        update();
    }
    void ResetTurntable() {
        m_angle = 0.0;
        m_angSpeed = 0.0;
        m_armDeg = -14.0;
        m_needle = 0.0;
        m_scrubbing = false;
        m_armArmed = false;
        update();
    }
    /* 唱片机动画：33⅓ 转/分（200°/秒）带惯性启停；唱臂播放时由外圈(8°)随进度持续摆向内圈(38°)并落针，
       暂停先抬针、再回停靠架(-14°)。 */
    void AdvanceTurntable(double dtMs) {
        if (m_fullscreen || m_state.hasVideo || m_state.loading || m_state.failed) return;
        const qreal dt = std::clamp(dtMs, 1.0, 100.0) / 1000.0;
        const bool playing = m_state.playing;
        const qreal target = playing ? 200.0 : 0.0;
        m_angSpeed += (target - m_angSpeed) * (1.0 - std::exp(-dt * 3.2));
        if (!playing && std::abs(m_angSpeed) < 0.04) m_angSpeed = 0.0;
        m_angle = std::fmod(m_angle + m_angSpeed * dt, 360.0);
        if (m_scrubbing) {
            m_armDeg = m_scrubArmDeg;
            m_needle = ArmOnVinyl(m_armDeg) ? 1.0 : 0.0;
            update();
            return;
        }
        const qreal progress = m_state.duration > 0.0
                                   ? std::clamp(m_state.position / m_state.duration, 0.0, 1.0)
                                   : 0.0;
        if (playing) {
            const qreal targetArm = 8.0 + 30.0 * progress;
            if (m_armDeg > 4.0) {
                m_needle += (1.0 - m_needle) * (1.0 - std::exp(-dt * 8.0));
            } else {
                m_needle += (0.0 - m_needle) * (1.0 - std::exp(-dt * 10.0));
            }
            m_armDeg += (targetArm - m_armDeg) * (1.0 - std::exp(-dt * 6.0));
        } else {
            m_needle += (0.0 - m_needle) * (1.0 - std::exp(-dt * 8.0));
            if (m_needle < 0.35) m_armDeg += (-14.0 - m_armDeg) * (1.0 - std::exp(-dt * 4.8));
        }
        if (!playing && m_needle < 0.02) m_needle = 0.0;
        update();
    }
    bool TurntableAnimating() const {
        if (m_fullscreen || m_state.hasVideo || m_state.loading || m_state.failed) return false;
        return m_state.playing || m_angSpeed > 0.05 ||
               std::abs(m_armDeg + 14.0) > 0.15 || m_needle > 0.02;
    }
    void SetSkin(const MediaSkin& s) {
        m_skin = s;
        updateDisplaySize();
        PositionSpec();
        update();
    }
    void SetFullscreen(bool on) {
        if (m_fullscreen == on) return;
        m_fullscreen = on;
        updateDisplaySize();
        update();
    }
    /* 视频帧按原生像素 1:1 显示的门槛：显示区只比原片大一点（≤1.25×）时，
       让后端按原生分辨率出帧、画面居中 1:1 呈现，录屏文字保持锐利；
       需要明显放大（大屏全屏 / 低清小视频铺满面板）仍按显示尺寸出帧铺满。 */
    static constexpr double kNativeUpscaleMax = 1.25;
    bool PreferNativeVideoPixels(const QRectF& area) const {
        if (!m_state.hasVideo || m_state.videoW <= 0 || m_state.videoH <= 0) return false;
        const qreal dpr = devicePixelRatioF();
        const double f = std::min(area.width() * dpr / m_state.videoW,
                                  area.height() * dpr / m_state.videoH);
        return f > 1.0 && f <= kNativeUpscaleMax;
    }
    void SetState(const MediaState& st) {
        const bool wasBand = ShowSpecBand();
        const bool geoChanged = m_state.hasVideo != st.hasVideo ||
                                m_state.videoW != st.videoW || m_state.videoH != st.videoH;
        const bool changed = m_state.frameSerial != st.frameSerial ||
                             m_state.hasVideo != st.hasVideo ||
                             m_state.playing != st.playing ||
                             m_state.loading != st.loading ||
                             m_state.failed != st.failed ||
                             m_state.ended != st.ended ||
                             m_state.error != st.error ||
                             m_state.frame.size() != st.frame.size();
        m_state = st;
        /* 原片尺寸/有无画面变化会改变“按原生像素还是按显示尺寸出帧”的判定，重报一次。 */
        if (geoChanged) updateDisplaySize();
        if (m_scrubbing && (st.hasVideo || st.loading || st.failed || st.duration <= 0.0)) {
            m_scrubbing = false;
            m_armArmed = false;
            setCursor(Qt::ArrowCursor);
        }
        if (ShowSpecBand() != wasBand) PositionSpec();
        if (changed) update();
    }
    void AdvanceAnim() {
        ++m_phase;
        if (m_state.loading) update();
    }

protected:
    QRectF ContentRect() const {
        if (m_fullscreen) return QRectF(rect());
        const qreal z = m_skin.zoom;
        const qreal mx = 10.0 * z;
        const qreal my = 8.0 * z;
        return QRectF(mx, my, std::max<qreal>(0, width() - 2 * mx),
                      std::max<qreal>(0, height() - 2 * my));
    }
    /* 频谱只在常规模式的音频卡片内部显示；视频不需要频谱。 */
    bool ShowSpecBand() const {
        return !m_fullscreen && !m_state.hasVideo && !m_state.loading && !m_state.failed;
    }
    QRectF AudioBodyRect(const QRectF& card) const {
        if (!ShowSpecBand()) return card;
        const qreal z = m_skin.zoom;
        const qreal band = std::min<qreal>(card.height() * 0.40, 92.0 * z) + 12.0 * z;
        return QRectF(card.left(), card.top(), card.width(),
                      std::max<qreal>(1.0, card.height() - band));
    }
    void PositionSpec() {
        if (!m_spec) return;
        const QRectF card = ContentRect();
        if (!ShowSpecBand() || card.width() < 20 || card.height() < 20) return;
        const qreal z = m_skin.zoom;
        const int h = qRound(std::min<qreal>(card.height() * 0.38, 92.0 * z));
        const int inset = qRound(12.0 * z);
        const int bottom = qRound(10.0 * z);
        m_spec->setGeometry(qRound(card.left()) + inset,
                            qRound(card.bottom()) - bottom - h,
                            std::max(1, qRound(card.width()) - inset * 2), h);
    }
    void resizeEvent(QResizeEvent*) override {
        updateDisplaySize();
        PositionSpec();
    }
    void updateDisplaySize() {
        if (!onDisplaySize) return;
        const QRectF c = ContentRect();
        if (c.width() < 8 || c.height() < 8) return;
        const qreal dpr = devicePixelRatioF();
        int pw = std::max(2, qRound(c.width() * dpr));
        int ph = std::max(2, qRound(c.height() * dpr));
        /* 显示区只比原片略大：别让后端先放大再贴图（放大后的帧再 1:1 画出来文字会糊），
           直接按原生分辨率要帧，绘制层 1:1 居中留边。 */
        if (PreferNativeVideoPixels(c)) {
            pw = m_state.videoW;
            ph = m_state.videoH;
        }
        if (pw != m_lastPw || ph != m_lastPh) {
            m_lastPw = pw;
            m_lastPh = ph;
            onDisplaySize(pw, ph);
        }
    }
    void mouseDoubleClickEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && m_state.hasVideo &&
            !m_state.failed && !m_state.loading && onToggleFullscreen) {
            /* 双击视频画面切换全屏：首次按下已切换过播放，这里还原后进/出全屏
               （参照网页端双击 = 两次 click 播放切换相抵 + dblclick 全屏） */
            if (onTogglePlay) onTogglePlay();
            onToggleFullscreen();
            e->accept();
            return;
        }
        QWidget::mouseDoubleClickEvent(e);
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton) {
            if (onActivate) onActivate();
            e->accept();
            if (m_state.failed) {
                if (onReload) onReload();
            } else if (CanScrubAudio()) {
                const QRectF card = ContentRect();
                if (card.width() >= 8 && card.height() >= 8) {
                    const QRectF body = AudioBodyRect(card);
                    if (body.width() >= 8 && body.height() >= 8) {
                        const TtLayout lay = ComputeTtLayout(body);
                        if (ArmHit(lay, e->position())) {
                            /* 按在唱臂（含配重把手）上：先记下按下角度，超过阈值才算拖动；
                               普通点击不调进度，松手按切换播放/暂停处理 */
                            m_armArmed = true;
                            m_pressPos = e->position();
                            m_pressArmDeg = m_armDeg;
                            m_pressPointerDeg = ArmPointerDeg(lay, e->position());
                            setCursor(Qt::ClosedHandCursor);
                            e->accept();
                            return;
                        }
                    }
                }
                if (onTogglePlay) onTogglePlay();
            } else if (onTogglePlay) {
                onTogglePlay();
            }
            return;
        }
        QWidget::mousePressEvent(e);
    }
    void UpdateArmDrag(const QPointF& pos) {
        const QRectF body = AudioBodyRect(ContentRect());
        const TtLayout lay = ComputeTtLayout(body);
        const qreal delta = NormDeg(ArmPointerDeg(lay, pos) - m_pressPointerDeg);
        m_scrubArmDeg = std::clamp(m_pressArmDeg + delta, -14.0, 38.0);
        m_scrubFrac = ArmProgressOf(m_scrubArmDeg);
        if (std::abs(m_scrubFrac - m_lastScrubSent) >= 0.001 &&
            (!m_scrubClock.isValid() || m_scrubClock.elapsed() >= 80)) {
            m_lastScrubSent = m_scrubFrac;
            m_scrubClock.restart();
            if (onSeekFraction) onSeekFraction(m_scrubFrac);
        }
        update();
    }
    void UpdateHoverCursor(const QPointF& pos) {
        /* 平时标准箭头；悬停在唱臂（含配重把手/管身/唱头）上变手型；按住拖动时握拳 */
        if (m_armArmed || m_scrubbing) {
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        bool overArm = false;
        if (CanScrubAudio()) {
            const QRectF card = ContentRect();
            if (card.width() >= 8 && card.height() >= 8) {
                const QRectF body = AudioBodyRect(card);
                if (body.width() >= 8 && body.height() >= 8) {
                    overArm = ArmHit(ComputeTtLayout(body), pos);
                }
            }
        }
        setCursor(overArm ? Qt::PointingHandCursor : Qt::ArrowCursor);
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (m_armArmed && !m_scrubbing &&
            (e->position() - m_pressPos).manhattanLength() >= 4.0) {
            m_armArmed = false;
            m_scrubbing = true;
            m_scrubArmDeg = m_pressArmDeg;
            m_scrubFrac = ArmProgressOf(m_scrubArmDeg);
            m_lastScrubSent = -1.0;
            m_scrubClock.restart();
        }
        if (m_scrubbing) {
            UpdateArmDrag(e->position());
            e->accept();
            return;
        }
        if (e->buttons() == Qt::NoButton) UpdateHoverCursor(e->position());
        QWidget::mouseMoveEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        if (!m_armArmed && !m_scrubbing) setCursor(Qt::ArrowCursor);
        QWidget::leaveEvent(e);
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if ((m_armArmed || m_scrubbing) && e->button() == Qt::LeftButton) {
            if (m_scrubbing) {
                UpdateArmDrag(e->position());
                m_scrubbing = false;
                m_armDeg = m_scrubArmDeg;
                const bool onVinyl = ArmOnVinyl(m_armDeg);
                m_needle = onVinyl ? 1.0 : 0.0;
                /* 唱针落在黑胶盘内：从拖动落点对应进度开始播放；落在盘外/停靠架：停止并回 00:00 */
                if (std::abs(m_scrubFrac - m_lastScrubSent) >= 0.0005 && onSeekFraction) {
                    m_lastScrubSent = m_scrubFrac;
                    onSeekFraction(m_scrubFrac);
                } else if (!onVinyl && onSeekFraction && m_scrubFrac <= 0.0) {
                    onSeekFraction(0.0);
                }
                if (onSetPlaying) onSetPlaying(onVinyl);
            } else if (onTogglePlay) {
                onTogglePlay();   /* 只是点了一下唱臂：不调进度，切换播放/暂停 */
            }
            m_armArmed = false;
            UpdateHoverCursor(e->position());
            update();
            e->accept();
            return;
        }
        QWidget::mouseReleaseEvent(e);
    }
    void wheelEvent(QWheelEvent* e) override {
        if (!onWheelVolume) {
            QWidget::wheelEvent(e);
            return;
        }
        const int steps = e->angleDelta().y() / 120;
        if (steps != 0 && onWheelVolume) onWheelVolume(steps);
        e->accept();
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        /* 始终允许平滑缩放：常态预览里帧位图尺寸 == 绘制区（后端按显示尺寸回写帧目标），
           走 1:1 直贴、不平滑也不慢；窗口全屏 / 拖宽预览后显示区只比原片略大时，后端改按
           原生分辨率出帧、这里居中 1:1 呈现（见 PreferNativeVideoPixels）；只有屏幕全屏等
           需要明显放大的场景才真正重采样，用平滑避免最近邻锯齿马赛克
           （Xvfb 软件渲染的慢只在真正缩放时才会碰到）。 */
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.fillRect(rect(), m_fullscreen ? QColor(0, 0, 0) : m_skin.panel);
        const QRectF card = ContentRect();
        if (card.width() < 4 || card.height() < 4) return;
        const qreal z = m_skin.zoom;
        const qreal rad = 10.0 * z;
        p.save();
        if (m_fullscreen) {
            p.setClipRect(card);
        } else {
            /* 圆角卡：先铺整块圆角浅色细边（外缘抗锯齿只与面板底色混合），再把内容
               裁进内缩 1px 的圆角路径。注意圆角裁剪带覆盖率：浅色音频卡片若先铺一层
               黑底再画桌面渐变，两层都按覆盖率混一次，四角会叠出深灰锯齿弧。 */
            QPainterPath outer;
            outer.addRoundedRect(card, rad, rad);
            p.fillPath(outer, MixColor(m_skin.line, m_skin.panel, 0.25));
            const QRectF inner = card.adjusted(1, 1, -1, -1);
            const qreal innerRad = std::max<qreal>(0.0, rad - 1.0);
            QPainterPath clip;
            clip.addRoundedRect(inner, innerRad, innerRad);
            p.setClipPath(clip);
        }
        /* 音频卡片不要先铺这层黑底：圆角是带覆盖率的裁剪路径，黑底和后面的浅色桌面
           各按覆盖率混一次，会在四角叠出一圈比描边还深的灰弧，看起来像锯齿。
           只有深底状态（视频/加载/失败）才铺黑底，音频由 DrawTurntable 自己铺渐变。 */
        const bool audioArt = !m_state.hasVideo && !m_state.failed && !m_state.loading;
        if (!audioArt) p.fillRect(card, QColor(7, 9, 13));

        if (m_state.failed) {
            DrawError(p, card);
            p.restore();
            return;
        }
        if (m_state.hasVideo) {
            if (!m_state.frame.isNull()) {
                const QSizeF fs = m_state.frame.size();
                const qreal dpr = devicePixelRatioF();
                /* 帧位图是物理像素：换算成逻辑尺寸再求缩放；原生帧（PreferNative）封顶 1:1，
                   不再向上重采样——略放大场景宁可靠黑边居中，文字才不糊。 */
                const QSizeF base(fs.width() / dpr, fs.height() / dpr);
                qreal scale = std::min(card.width() / base.width(), card.height() / base.height());
                if (PreferNativeVideoPixels(card)) scale = std::min<qreal>(scale, 1.0);
                const QSizeF dst(base.width() * scale, base.height() * scale);
                const QRectF dr(card.center().x() - dst.width() / 2.0,
                                card.center().y() - dst.height() / 2.0,
                                dst.width(), dst.height());
                p.drawImage(dr, m_state.frame);
            } else {
                DrawLoading(p, card);
            }
            if (!m_state.frame.isNull() && !m_state.playing && !m_state.loading) {
                const qreal playRad = std::max<qreal>(20.0, 28.0 * z);
                const QPointF c = card.center();
                p.setPen(QPen(QColor(255, 255, 255, 55), 1.2));
                p.setBrush(QColor(0, 0, 0, 132));
                p.drawEllipse(c, playRad, playRad);
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(255, 255, 255, 235));
                QPolygonF tri;
                tri << QPointF(c.x() - playRad * 0.26, c.y() - playRad * 0.38)
                    << QPointF(c.x() + playRad * 0.42, c.y())
                    << QPointF(c.x() - playRad * 0.26, c.y() + playRad * 0.38);
                p.drawPolygon(tri);
            }
        } else {
            DrawAudioArt(p, card);
        }
        p.restore();
    }

private:
    void DrawLoading(QPainter& p, const QRectF& card) const {
        const qreal z = m_skin.zoom;
        const QPointF c = card.center();
        const qreal rad = 15.0 * z;
        const qreal start = (m_phase * 14) % 360;
        QPen pen(m_skin.accent, std::max<qreal>(2.0, 2.6 * z), Qt::SolidLine, Qt::RoundCap);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        for (int i = 0; i < 3; ++i) {
            const int a = static_cast<int>(start - i * 90);
            p.drawArc(QRectF(c.x() - rad, c.y() - rad - 8 * z, rad * 2, rad * 2),
                      a * 16, 70 * 16);
        }
        p.setPen(m_skin.dim);
        p.setFont(SkinFont(m_skin, 9.0, false));
        p.drawText(QRectF(card.left(), c.y() + rad + 4 * z, card.width(), 22 * z),
                   Qt::AlignCenter, QStringLiteral("正在加载媒体…"));
    }

    void DrawError(QPainter& p, const QRectF& card) const {
        const qreal z = m_skin.zoom;
        const QPointF c = card.center();
        const qreal rad = std::max<qreal>(18.0, 22.0 * z);
        p.setPen(Qt::NoPen);
        QColor warn = QColor(235, 150, 60);
        p.setBrush(QColor(warn.red(), warn.green(), warn.blue(), 40));
        p.drawEllipse(QPointF(c.x(), c.y() - 34 * z), rad, rad);
        p.setPen(QPen(warn, std::max<qreal>(2.0, 2.2 * z), Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(c.x(), c.y() - 34 * z - 9 * z), QPointF(c.x(), c.y() - 34 * z + 2 * z));
        p.setBrush(warn);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(c.x(), c.y() - 34 * z + 8 * z), 1.6 * z, 1.6 * z);

        p.setFont(SkinFont(m_skin, 10.5, true));
        p.setPen(m_skin.text);
        const QString msg = m_state.error.isEmpty() ? QStringLiteral("无法预览该媒体") : m_state.error;
        QRectF er(card.left() + 24 * z, c.y() - 4 * z, card.width() - 48 * z, 60 * z);
        p.drawText(er, Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, msg);
        p.setFont(SkinFont(m_skin, 8.5, false));
        p.setPen(m_skin.dim);
        QRectF hr(card.left() + 24 * z, er.bottom() + 4 * z, card.width() - 48 * z, 24 * z);
        p.drawText(hr, Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
                   QStringLiteral("点击画面重试，或选择其它媒体文件"));
    }

    /* 柔和径向光斑（替代 SVG 高斯模糊：用缩放后的径向渐变画椭圆） */
    void SoftGlowEllipse(QPainter& p, qreal cx, qreal cy, qreal rx, qreal ry,
                         qreal rotDeg, const QColor& col) const {
        p.save();
        p.translate(cx, cy);
        p.rotate(rotDeg);
        p.scale(rx, ry);
        QRadialGradient g(0.0, 0.0, 1.0);
        g.setColorAt(0.0, col);
        QColor edge = col;
        edge.setAlpha(0);
        g.setColorAt(1.0, edge);
        p.setPen(Qt::NoPen);
        p.setBrush(g);
        p.drawEllipse(QPointF(0.0, 0.0), 1.0, 1.0);
        p.restore();
    }

    /* 黑胶唱片静态内容（局部坐标以唱片圆心为原点，半径 296）：盘面、细密沟槽、米白宽环、
       深棕贴纸与文字。整张缓存成位图后按播放角度整体旋转，避免每帧重画上百圈沟槽。 */
    void DrawVinylBody(QPainter& p) const {
        QRadialGradient base(-47.4, -71.0, 384.8);
        base.setColorAt(0.0, QColor(0x1d, 0x1e, 0x21));
        base.setColorAt(0.48, QColor(0x0d, 0x0e, 0x10));
        base.setColorAt(0.84, QColor(0x15, 0x16, 0x19));
        base.setColorAt(1.0, QColor(0x07, 0x07, 0x08));
        p.setPen(Qt::NoPen);
        p.setBrush(base);
        p.drawEllipse(QPointF(0.0, 0.0), 296.0, 296.0);

        /* 暗灰细密同心沟槽（含每 28 一段的曲目间隔暗槽） */
        p.setBrush(Qt::NoBrush);
        for (qreal r = 111.0; r <= 293.0; r += 1.5) {
            const bool gap = std::abs(std::fmod(r, 28.0) - 14.0) < 1.15;
            if (gap) {
                p.setPen(QPen(QColor(0, 0, 0, 140), 1.7));
                p.drawEllipse(QPointF(0.0, 0.0), r, r);
                p.setPen(QPen(QColor(255, 255, 255, 12), 0.65));
                p.drawEllipse(QPointF(0.0, 0.0), r + 0.8, r + 0.8);
            } else {
                const qreal op = 0.016 + std::fmod(r * 13.0, 10.0) * 0.0032;
                const int alpha = static_cast<int>(std::clamp(op, 0.0, 1.0) * 255.0);
                p.setPen(QPen(QColor(255, 255, 255, alpha), 0.68));
                p.drawEllipse(QPointF(0.0, 0.0), r, r);
            }
        }

        /* 随唱片旋转的极淡非对称纹理（帮助感知转动） */
        QPainterPath discClip;
        discClip.addEllipse(QPointF(0.0, 0.0), 296.0, 296.0);
        p.save();
        p.setClipPath(discClip);
        SoftGlowEllipse(p, -70.0, -140.0, 280.0, 170.0, 35.0, QColor(255, 255, 255, 14));
        SoftGlowEllipse(p, 120.0, 210.0, 270.0, 150.0, 35.0, QColor(255, 255, 255, 11));
        SoftGlowEllipse(p, 88.0, -95.0, 70.0, 120.0, 28.0, QColor(255, 255, 255, 8));
        p.restore();

        /* 米白宽环 */
        QRadialGradient wg(-22.0, -33.0, 143.0);
        wg.setColorAt(0.0, QColor(0xfc, 0xfb, 0xf7));
        wg.setColorAt(0.58, QColor(0xef, 0xec, 0xe5));
        wg.setColorAt(0.86, QColor(0xd2, 0xce, 0xc3));
        wg.setColorAt(1.0, QColor(0x9a, 0x96, 0x8c));
        p.setBrush(wg);
        p.setPen(QPen(QColor(0x8d, 0x8a, 0x80), 1.4));
        p.drawEllipse(QPointF(0.0, 0.0), 110.0, 110.0);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(255, 255, 255, 191), 0.9));
        p.drawEllipse(QPointF(0.0, 0.0), 104.0, 104.0);
        QPen dashRing(QColor(120, 116, 105, 51), 2.0);
        dashRing.setDashPattern({2.0, 3.0});
        p.setPen(dashRing);
        p.drawEllipse(QPointF(0.0, 0.0), 99.0, 99.0);

        /* 中心深棕贴纸（r88：文件名是主信息，需足够大可读） */
        QRadialGradient lg(-14.1, -24.6, 114.4);
        lg.setColorAt(0.0, QColor(0x5a, 0x4b, 0x3c));
        lg.setColorAt(0.55, QColor(0x34, 0x2a, 0x21));
        lg.setColorAt(0.88, QColor(0x1d, 0x17, 0x12));
        lg.setColorAt(1.0, QColor(0x10, 0x0c, 0x09));
        p.setBrush(lg);
        p.setPen(QPen(QColor(0xa5, 0x9c, 0x8c), 1.8));
        p.drawEllipse(QPointF(0.0, 0.0), 88.0, 88.0);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(255, 255, 255, 36), 0.9));
        p.drawEllipse(QPointF(0.0, 0.0), 82.0, 82.0);

        /* 中心贴纸：上方大字画文件名（超长按可用宽度中间省略，并裁剪在贴纸圆内不越界），
           主轴下方保留品牌文字 */
        QPainterPath labelClip;
        labelClip.addEllipse(QPointF(0.0, 0.0), 83.0, 83.0);
        QFont f(m_skin.font);
        f.setPixelSize(20);
        f.setWeight(QFont::DemiBold);
        f.setLetterSpacing(QFont::AbsoluteSpacing, 0.2);
        p.setFont(f);
        p.setPen(QColor(0xf3, 0xe8, 0xd2));
        const QString labelName = m_fileName.isEmpty() ? QStringLiteral("蜗牛快搜") : m_fileName;
        const qreal nameMaxW = 132.0;
        const QString shown = QFontMetricsF(f).elidedText(labelName, Qt::ElideMiddle, nameMaxW);
        p.save();
        p.setClipPath(labelClip);
        p.drawText(QRectF(-70.0, -45.0, 140.0, 26.0), Qt::AlignCenter, shown);
        p.restore();
        QFont fs(m_skin.font);
        fs.setPixelSize(17.0);
        fs.setWeight(QFont::Medium);
        fs.setLetterSpacing(QFont::AbsoluteSpacing, 1.2);
        p.setFont(fs);
        p.setPen(QColor(223, 212, 190, 200));
        p.save();
        p.setClipPath(labelClip);
        p.drawText(QRectF(-70.0, 18.0, 140.0, 24.0), Qt::AlignCenter,
                   QStringLiteral("蜗牛快搜"));
        p.restore();
    }

    void EnsureVinylCache(qreal s, qreal dpr) const {
        const qreal k = s * dpr;
        if (!m_vinylCache.isNull() && std::abs(m_vinylKey - k) < 1e-4) return;
        const int D = std::max(16, static_cast<int>(std::ceil(592.0 * k)) + 8);
        m_vinylCache = QPixmap(D, D);
        m_vinylCache.fill(Qt::transparent);
        QPainter vp(&m_vinylCache);
        vp.setRenderHint(QPainter::Antialiasing, true);
        vp.scale(k, k);
        vp.translate(D / (2.0 * k), D / (2.0 * k));
        DrawVinylBody(vp);
        vp.end();
        m_vinylKey = k;
    }

    /* 复古黑胶唱片机：银色转盘外圈 + 细密沟槽黑胶 + 米白宽环 + 深棕贴纸 + 金属主轴 +
       停靠支架 + 枢轴底座 + S 型银色唱臂 / 黑色配重 / 唱头 / 橙色点缀 / 唱针。
       返回状态文字的起始 y（唱机 + 文字整体在 body 内垂直居中）。 */
    struct TtLayout {
        qreal s = 1.0;
        qreal tx = 0.0;
        qreal ty = 0.0;
        bool hint = false;
    };
    /* 转盘场景布局：转盘各层严格同心于（332,345），以该圆心对齐卡片水平中线；唱臂/停靠架在右侧同框内，
       绘制与悬停命中测试共用同一套几何。 */
    TtLayout ComputeTtLayout(const QRectF& body) const {
        const qreal z = m_skin.zoom;
        constexpr qreal kH = 680.0;
        constexpr qreal kCenterX = 332.0;
        constexpr qreal kLeftMin = -12.0;
        constexpr qreal kRightMax = 742.0;
        TtLayout lay;
        lay.hint = body.height() > 230.0 * z;   /* 固定为提示行留位：播放/暂停/拖动时布局不跳动，命中也用同一几何 */
        const qreal textBlock = 22.0 * z + (lay.hint ? 20.0 * z : 0.0);
        const qreal gap = 10.0 * z;
        const qreal availH = std::max<qreal>(1.0, body.height() - textBlock - gap);
        const qreal halfW = std::max<qreal>(1.0, body.width() / 2.0 - 4.0 * z);
        lay.s = std::max<qreal>(1e-4, std::min({halfW / (kCenterX - kLeftMin),
                                                halfW / (kRightMax - kCenterX),
                                                availH / kH}));
        const qreal total = kH * lay.s + gap + textBlock;
        const qreal top = body.top() + std::max<qreal>(0.0, (body.height() - total) / 2.0);
        lay.tx = body.center().x() - kCenterX * lay.s;
        lay.ty = top;
        return lay;
    }
    bool CanScrubAudio() const {
        return !m_fullscreen && !m_state.hasVideo && !m_state.loading &&
               !m_state.failed && m_state.duration > 0.0;
    }
    qreal ArmPointerDeg(const TtLayout& lay, const QPointF& pos) const {
        /* 指针绕唱臂枢轴的角度（度）：唱臂朝下方向为 0，顺时针为正 */
        constexpr qreal kPivotX = 648.0, kPivotY = 138.0;
        const qreal sx = (pos.x() - lay.tx) / lay.s;
        const qreal sy = (pos.y() - lay.ty) / lay.s;
        return std::atan2(-(sx - kPivotX), sy - kPivotY) * 180.0 / 3.14159265358979;
    }
    static qreal NormDeg(qreal d) {
        while (d > 180.0) d -= 360.0;
        while (d < -180.0) d += 360.0;
        return d;
    }
    /* 拖动唱臂按角度映射播放进度：唱针刚压到黑胶外缘（约 3.9°，与 ArmOnVinyl 盘径 296 的相切角一致）为 0，
       转到内圈 38° 为 1；落在盘外为 0 */
    qreal ArmProgressOf(qreal armDeg) const {
        constexpr qreal kOuterDeg = 3.9;
        constexpr qreal kInnerDeg = 38.0;
        return std::clamp((armDeg - kOuterDeg) / (kInnerDeg - kOuterDeg), 0.0, 1.0);
    }
    /* 唱针尖是否落在黑胶盘面内（场景坐标：盘心 332,345 半径 296）：落在盘内=从当前落点进度播放，盘外=停止 */
    bool ArmOnVinyl(qreal armDeg) const {
        constexpr qreal kPi = 3.14159265358979;
        const qreal rad = armDeg * kPi / 180.0;
        const qreal nx = 648.0 + (-12.74) * std::cos(rad) - 294.3 * std::sin(rad);
        const qreal ny = 138.0 + (-12.74) * std::sin(rad) + 294.3 * std::cos(rad);
        return std::hypot(nx - 332.0, ny - 345.0) <= 296.0;
    }
    bool ArmHit(const TtLayout& lay, const QPointF& pos) const {
        /* 把指针换算到唱臂局部坐标（绕枢轴反向旋转），覆盖配重把手、后延伸杆、S 型管与唱头 */
        const qreal sx = (pos.x() - lay.tx) / lay.s;
        const qreal sy = (pos.y() - lay.ty) / lay.s;
        const qreal liftY = (1.0 - m_needle) * -8.5;
        const qreal dx = sx - 648.0, dy = sy - (138.0 + liftY);
        const qreal rad = m_armDeg * 3.14159265358979 / 180.0;
        const qreal lx = dx * std::cos(rad) + dy * std::sin(rad);
        const qreal ly = -dx * std::sin(rad) + dy * std::cos(rad);
        auto segDist = [&](qreal x0, qreal y0, qreal x1, qreal y1) {
            const qreal vx = x1 - x0, vy = y1 - y0;
            const qreal len2 = std::max<qreal>(1e-4, vx * vx + vy * vy);
            const qreal t = std::clamp(((lx - x0) * vx + (ly - y0) * vy) / len2, 0.0, 1.0);
            return std::hypot(lx - (x0 + vx * t), ly - (y0 + vy * t));
        };
        if (segDist(0.0, -102.0, 0.0, -58.0) <= 26.0) return true;   /* 配重把手 */
        if (segDist(0.0, -58.0, 0.0, 13.0) <= 15.0) return true;     /* 后延伸杆 */
        if (segDist(0.0, 13.0, -10.0, 190.0) <= 16.0) return true;   /* 唱臂上段 */
        if (segDist(-10.0, 190.0, -20.0, 252.0) <= 18.0) return true;/* 唱臂下段 */
        return std::hypot(lx + 22.0, ly - 262.0) <= 32.0;            /* 唱头 */
    }
    qreal DrawTurntable(QPainter& p, const QRectF& card, const QRectF& body) const {
        /* 桌面/背景板跟随当前皮肤：由皮肤面板色与背景色混出渐变，深色皮肤为深色桌面、浅色皮肤为浅色桌面 */
        const QColor deskTop = MixColor(m_skin.panel, m_skin.bg2, 0.45).lighter(m_skin.dark ? 116 : 104);
        const QColor deskMid = MixColor(m_skin.bg2, m_skin.panel, 0.35);
        const QColor deskBot = MixColor(m_skin.bg1, m_skin.bg2, 0.50).darker(m_skin.dark ? 108 : 103);
        QLinearGradient desk(card.topLeft(), card.bottomRight());
        desk.setColorAt(0.0, deskTop);
        desk.setColorAt(0.55, deskMid);
        desk.setColorAt(1.0, deskBot);
        p.fillRect(card, desk);

        /* 布局：转盘外圈/银边/黑胶/白环/贴纸/主轴全部严格同心于（332,345），该圆心对齐卡片水平中线；
           唱机 + 状态文字整体在 body 内垂直居中 */
        const TtLayout lay = ComputeTtLayout(body);
        const qreal s = lay.s;
        const qreal tx = lay.tx;
        const qreal ty = lay.ty;
        const qreal gap = 10.0 * m_skin.zoom;
        auto enterScene = [&]() {
            p.save();
            p.translate(tx, ty);
            p.scale(s, s);
        };

        /* 1. 转盘投影 + 银色金属外圈（与黑胶同心 332,345） */
        enterScene();
        SoftGlowEllipse(p, 332.0, 357.0, 350.0, 342.0, 0.0, QColor(0, 0, 0, 95));
        QLinearGradient rim(22, 35, 642, 655);
        rim.setColorAt(0.0, QColor(0x8c, 0x91, 0x9a));
        rim.setColorAt(0.24, QColor(0xee, 0xf1, 0xf6));
        rim.setColorAt(0.48, QColor(0x6f, 0x74, 0x7d));
        rim.setColorAt(0.76, QColor(0xcf, 0xd4, 0xdc));
        rim.setColorAt(1.0, QColor(0x44, 0x48, 0x50));
        p.setBrush(rim);
        p.setPen(QPen(QColor(0x5b, 0x5f, 0x66), 1.5));
        p.drawEllipse(QPointF(332.0, 345.0), 310.0, 310.0);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(255, 255, 255, 133), 1.0));
        p.drawEllipse(QPointF(332.0, 345.0), 305.5, 305.5);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x11, 0x12, 0x14));
        p.drawEllipse(QPointF(332.0, 345.0), 303.0, 303.0);
        p.restore();

        /* 2. 旋转黑胶唱片（缓存位图整张旋转） */
        const qreal dpr = devicePixelRatioF();
        EnsureVinylCache(s, dpr);
        const QPointF rc(tx + 332.0 * s, ty + 345.0 * s);
        const qreal pmSide = m_vinylCache.width() / dpr;
        p.save();
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.translate(rc);
        p.rotate(m_angle);
        p.drawPixmap(QRectF(-pmSide / 2.0, -pmSide / 2.0, pmSide, pmSide),
                     m_vinylCache, QRectF(m_vinylCache.rect()));
        p.restore();

        /* 3. 唱片倒角 + 固定不旋转的柔和漫反射高光 + 主轴 + 停靠架 + 枢轴 + 唱臂 */
        enterScene();
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(5, 5, 6), 2.4));
        p.drawEllipse(QPointF(332.0, 345.0), 296.0, 296.0);
        p.setPen(QPen(QColor(255, 255, 255, 15), 0.8));
        p.drawEllipse(QPointF(332.0, 345.0), 294.7, 294.7);

        QPainterPath discClip;
        discClip.addEllipse(QPointF(332.0, 345.0), 296.0, 296.0);
        p.save();
        p.setClipPath(discClip);
        SoftGlowEllipse(p, 265.0, 230.0, 430.0, 125.0, 38.0, QColor(255, 255, 255, 30));
        SoftGlowEllipse(p, 95.0, 520.0, 230.0, 130.0, -26.0, QColor(255, 255, 255, 17));
        SoftGlowEllipse(p, 330.0, 60.0, 250.0, 85.0, 0.0, QColor(255, 255, 255, 15));
        SoftGlowEllipse(p, 610.0, 340.0, 75.0, 210.0, 12.0, QColor(255, 255, 255, 12));
        p.restore();

        /* 中心金属主轴（圆心与唱盘一致 332,345） */
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 140));
        p.drawEllipse(QPointF(332.0, 345.0), 12.0, 12.0);
        QRadialGradient sp(328.94, 340.92, 13.26);
        sp.setColorAt(0.0, QColor(255, 255, 255));
        sp.setColorAt(0.38, QColor(0xcf, 0xd3, 0xda));
        sp.setColorAt(0.75, QColor(0x6b, 0x70, 0x78));
        sp.setColorAt(1.0, QColor(0x1b, 0x1d, 0x20));
        p.setBrush(sp);
        p.setPen(QPen(QColor(0x2c, 0x2e, 0x33), 1.0));
        p.drawEllipse(QPointF(332.0, 345.0), 10.2, 10.2);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(255, 255, 255, 224));
        p.drawEllipse(QPointF(329.0, 342.0), 2.9, 2.9);

        /* 右侧唱臂停靠支架 */
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 66));
        p.drawEllipse(QPointF(716.0, 434.0), 17.0, 11.0);
        QLinearGradient restG(700, 415, 728, 440);
        restG.setColorAt(0.0, QColor(0xf7, 0xf9, 0xfc));
        restG.setColorAt(0.35, QColor(0xb9, 0xbe, 0xc7));
        restG.setColorAt(0.70, QColor(0x62, 0x67, 0x70));
        restG.setColorAt(1.0, QColor(0x23, 0x26, 0x2b));
        p.setBrush(restG);
        p.setPen(QPen(QColor(0x4a, 0x4e, 0x55), 1.1));
        p.drawEllipse(QPointF(714.0, 427.0), 12.5, 12.5);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x2c, 0x2f, 0x35));
        p.drawEllipse(QPointF(714.0, 427.0), 6.5, 6.5);
        QPainterPath fork;
        fork.moveTo(706.0, 421.0);
        fork.cubicTo(706.0, 407.0, 710.0, 402.0, 715.0, 402.0);
        fork.cubicTo(720.0, 402.0, 723.0, 407.0, 722.0, 421.0);
        QLinearGradient forkG(706, 0, 724, 0);
        forkG.setColorAt(0.0, QColor(0x45, 0x49, 0x51));
        forkG.setColorAt(0.30, QColor(255, 255, 255));
        forkG.setColorAt(0.55, QColor(0xbc, 0xc1, 0xcb));
        forkG.setColorAt(0.80, QColor(0x2e, 0x31, 0x37));
        forkG.setColorAt(1.0, QColor(0x92, 0x97, 0xa1));
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QBrush(forkG), 4.0, Qt::SolidLine, Qt::RoundCap));
        p.drawPath(fork);

        /* 唱臂枢轴底座 */
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 69));
        p.drawEllipse(QPointF(652.0, 146.0), 42.0, 33.0);
        p.save();
        p.translate(648.0, 138.0);
        p.rotate(-18.0);
        QLinearGradient mountG(-38, -33, 38, 33);
        mountG.setColorAt(0.0, QColor(0xf7, 0xf9, 0xfc));
        mountG.setColorAt(0.35, QColor(0xb9, 0xbe, 0xc7));
        mountG.setColorAt(0.70, QColor(0x62, 0x67, 0x70));
        mountG.setColorAt(1.0, QColor(0x23, 0x26, 0x2b));
        p.setBrush(mountG);
        p.setPen(QPen(QColor(0x4e, 0x52, 0x5a), 1.5));
        p.drawEllipse(QPointF(0.0, 0.0), 38.0, 33.0);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(255, 255, 255, 166), 1.0));
        p.drawEllipse(QPointF(0.0, 0.0), 30.0, 26.0);
        p.restore();
        p.setBrush(QColor(0x22, 0x24, 0x2a));
        p.setPen(QPen(QColor(0x8e, 0x93, 0x9d), 2.0));
        p.drawEllipse(QPointF(648.0, 138.0), 20.0, 20.0);

        /* 可动唱臂：停止在 -14° 停靠架；播放由 8° 随进度持续摆向 38°（外圈→内圈）；待机抬臂 liftY<0；
           手动拖动唱片选进度时唱针直接落在对应进度位置 */
        const qreal armDeg = m_scrubbing ? m_scrubArmDeg : m_armDeg;
        const qreal needle = m_scrubbing ? (ArmOnVinyl(m_scrubArmDeg) ? 1.0 : 0.0) : m_needle;
        const qreal liftY = (1.0 - needle) * -8.5;
        p.save();
        p.translate(648.0, 138.0 + liftY);
        p.rotate(armDeg);

        QPainterPath armPath;
        armPath.moveTo(0.0, 13.0);
        armPath.cubicTo(3.0, 82.0, 2.0, 142.0, -6.0, 190.0);
        armPath.cubicTo(-12.0, 218.0, -17.0, 236.0, -20.0, 252.0);

        auto tubeGrad = [](qreal x0, qreal x1) {
            QLinearGradient g(x0, 0.0, x1, 0.0);
            g.setColorAt(0.0, QColor(0x45, 0x49, 0x51));
            g.setColorAt(0.30, QColor(255, 255, 255));
            g.setColorAt(0.55, QColor(0xbc, 0xc1, 0xcb));
            g.setColorAt(0.80, QColor(0x2e, 0x31, 0x37));
            g.setColorAt(1.0, QColor(0x92, 0x97, 0xa1));
            return g;
        };

        /* 唱臂柔和投影 */
        p.save();
        p.translate(-10.0, 15.0);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 0, 0, 78), 12.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(armPath);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 78));
        p.drawRoundedRect(QRectF(-16.0, -102.0, 32.0, 38.0), 7.0, 7.0);
        p.save();
        p.translate(-22.0, 260.0);
        p.rotate(-18.0);
        p.drawRoundedRect(QRectF(-16.0, 1.0, 32.0, 27.0), 4.0, 4.0);
        p.restore();
        p.restore();

        /* 后部延伸杆 + 银色刻度环 + 黑色配重锤 */
        p.setBrush(tubeGrad(-5.0, 5.0));
        p.setPen(QPen(QColor(0x26, 0x29, 0x2e), 0.8));
        p.drawRect(QRectF(-4.5, -76.0, 9.0, 54.0));
        p.setBrush(QColor(0xb8, 0xbd, 0xc7));
        p.setPen(QPen(QColor(0x33, 0x33, 0x33), 0.8));
        p.drawRoundedRect(QRectF(-14.0, -66.0, 28.0, 6.0), 2.0, 2.0);
        QLinearGradient weightG(-16, 0, 16, 0);
        weightG.setColorAt(0.0, QColor(0x0b, 0x0c, 0x0e));
        weightG.setColorAt(0.30, QColor(0x4e, 0x52, 0x5a));
        weightG.setColorAt(0.55, QColor(0x17, 0x18, 0x1c));
        weightG.setColorAt(0.85, QColor(0x06, 0x06, 0x07));
        weightG.setColorAt(1.0, QColor(0x2d, 0x30, 0x37));
        p.setBrush(weightG);
        p.setPen(QPen(QColor(0x3b, 0x3e, 0x45), 1.0));
        p.drawRoundedRect(QRectF(-16.0, -102.0, 32.0, 38.0), 7.0, 7.0);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(255, 255, 255, 71));
        p.drawRect(QRectF(-16.0, -90.0, 32.0, 2.5));
        p.setBrush(QColor(255, 255, 255, 51));
        p.drawRect(QRectF(-16.0, -78.0, 32.0, 2.5));

        /* 转轴关节 */
        p.setBrush(QColor(0x1b, 0x1d, 0x21));
        p.setPen(QPen(QColor(0x9e, 0xa3, 0xad), 2.0));
        p.drawEllipse(QPointF(0.0, 0.0), 16.0, 16.0);
        QLinearGradient bossG(-9.5, -9.5, 9.5, 9.5);
        bossG.setColorAt(0.0, QColor(0xf7, 0xf9, 0xfc));
        bossG.setColorAt(0.35, QColor(0xb9, 0xbe, 0xc7));
        bossG.setColorAt(0.70, QColor(0x62, 0x67, 0x70));
        bossG.setColorAt(1.0, QColor(0x23, 0x26, 0x2b));
        p.setPen(Qt::NoPen);
        p.setBrush(bossG);
        p.drawEllipse(QPointF(0.0, 0.0), 9.5, 9.5);
        p.setBrush(QColor(0x14, 0x15, 0x18));
        p.drawEllipse(QPointF(0.0, 0.0), 3.8, 3.8);

        /* S 型银色唱臂管 */
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0x23, 0x26, 0x2b), 11.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(armPath);
        p.setPen(QPen(QBrush(tubeGrad(-22.0, 4.0)), 8.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(armPath);
        QPainterPath armHl;
        armHl.moveTo(-1.8, 14.0);
        armHl.cubicTo(1.2, 82.0, 0.2, 142.0, -7.8, 189.0);
        armHl.cubicTo(-13.8, 217.0, -18.8, 235.0, -21.8, 251.0);
        p.setPen(QPen(QColor(255, 255, 255, 204), 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(armHl);

        /* 唱头盖 + 黑色唱头 + 橙色点缀 + 唱针 */
        p.save();
        p.translate(-22.0, 260.0);
        p.rotate(-18.0);
        QLinearGradient connG(-12, -12, 12, 1);
        connG.setColorAt(0.0, QColor(0xf7, 0xf9, 0xfc));
        connG.setColorAt(0.35, QColor(0xb9, 0xbe, 0xc7));
        connG.setColorAt(0.70, QColor(0x62, 0x67, 0x70));
        connG.setColorAt(1.0, QColor(0x23, 0x26, 0x2b));
        p.setBrush(connG);
        p.setPen(QPen(QColor(0x33, 0x36, 0x3d), 1.0));
        p.drawRoundedRect(QRectF(-12.0, -12.0, 24.0, 13.0), 3.0, 3.0);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x22, 0x25, 0x2a));
        p.drawEllipse(QPointF(-5.5, -5.5), 2.0, 2.0);
        p.drawEllipse(QPointF(5.5, -5.5), 2.0, 2.0);

        QPainterPath hs;
        hs.moveTo(-14.0, 1.0);
        hs.lineTo(14.0, 1.0);
        hs.lineTo(16.0, 23.0);
        hs.cubicTo(16.0, 26.0, 13.0, 28.0, 9.0, 28.0);
        hs.lineTo(-9.0, 28.0);
        hs.cubicTo(-13.0, 28.0, -16.0, 26.0, -16.0, 23.0);
        hs.closeSubpath();
        QLinearGradient hsG(-16, 1, 16, 28);
        hsG.setColorAt(0.0, QColor(0x35, 0x38, 0x40));
        hsG.setColorAt(0.50, QColor(0x17, 0x18, 0x1c));
        hsG.setColorAt(1.0, QColor(0x08, 0x08, 0x0a));
        p.setBrush(hsG);
        p.setPen(QPen(QColor(0x3d, 0x41, 0x4a), 1.2));
        p.drawPath(hs);
        QLinearGradient orangeG(-11.5, 0, 11.5, 0);
        orangeG.setColorAt(0.0, QColor(0xff, 0xb6, 0x5e));
        orangeG.setColorAt(1.0, QColor(0xd1, 0x55, 0x09));
        p.setBrush(orangeG);
        p.setPen(QPen(QColor(0x5c, 0x24, 0x00), 0.6));
        p.drawRoundedRect(QRectF(-11.5, 7.5, 8.0, 11.0), 1.5, 1.5);
        p.drawRoundedRect(QRectF(3.5, 7.5, 8.0, 11.0), 1.5, 1.5);
        p.setBrush(QColor(0x2b, 0x2e, 0x34));
        p.setPen(QPen(QColor(0x77, 0x7c, 0x86), 0.8));
        p.drawRoundedRect(QRectF(-10.5, 20.0, 21.0, 5.0), 1.8, 1.8);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0xf3, 0xc9, 0x8b));
        QPolygonF stylus;
        stylus << QPointF(-1.2, 25.0) << QPointF(-3.2, 33.0) << QPointF(0.8, 33.0);
        p.drawPolygon(stylus);
        p.setBrush(QColor(255, 255, 255));
        p.drawEllipse(QPointF(-1.8, 33.5), 2.0, 2.0);
        p.restore();

        p.restore();   /* tonearm */
        p.restore();   /* scene */
        return lay.ty + 680.0 * s + gap;
    }

    void DrawAudioArt(QPainter& p, const QRectF& card) const {
        const qreal z = m_skin.zoom;
        if (m_state.loading) {
            DrawLoading(p, card);
            return;
        }
        /* 频谱在卡片内部底端，画面区让出底部频谱带 */
        const QRectF body = AudioBodyRect(card);
        const qreal textY = DrawTurntable(p, card, body);

        /* 状态文字跟随皮肤：播放/拖动用皮肤强调色，其它用次要文字色 */
        QString line = QStringLiteral("已暂停");
        if (m_scrubbing) {
            line = FormatSeconds(m_scrubFrac * m_state.duration) + QStringLiteral(" / ") +
                   FormatSeconds(m_state.duration);
        } else if (m_state.playing) {
            line = QStringLiteral("正在播放音频");
        } else if (m_state.ended) {
            line = QStringLiteral("播放结束");
        }
        const bool active = m_state.playing || m_scrubbing;
        const bool hint = !active && body.height() > 230.0 * z;
        p.setFont(SkinFont(m_skin, 9.0, false));
        p.setPen(active
                     ? (m_skin.dark ? m_skin.accent.lighter(112) : m_skin.accent.darker(112))
                     : m_skin.dim);
        p.drawText(QRectF(body.left(), textY, body.width(), 22.0 * z),
                   Qt::AlignCenter, line);
        if (hint) {
            p.setFont(SkinFont(m_skin, 8.5, false));
            QColor hc = m_skin.dim;
            hc.setAlpha(185);
            p.setPen(hc);
            p.drawText(QRectF(body.left(), textY + 20.0 * z, body.width(), 20.0 * z),
                       Qt::AlignCenter, QStringLiteral("拖动唱臂调整进度 · 拖回停靠架暂停"));
        }
    }

    MediaState m_state;
    MediaSkin m_skin;
    int m_phase = 0;
    int m_lastPw = 0;
    int m_lastPh = 0;
    QWidget* m_spec = nullptr;
    QString m_fileName;
    qreal m_angle = 0.0;     /* 唱片旋转角（度） */
    qreal m_angSpeed = 0.0;  /* 当前角速度（度/秒），带惯性启停 */
    qreal m_armDeg = -14.0;  /* 唱臂角度：-14 停靠架 / +8 外圈 / +38 内圈 */
    qreal m_needle = 0.0;    /* 唱针落下程度 0..1 */
    bool m_scrubbing = false;      /* 正在拖动唱臂调整进度 */
    bool m_armArmed = false;       /* 左键按在唱臂上，尚未达到拖动阈值 */
    QPointF m_pressPos;            /* 按下位置（判定拖动阈值用） */
    qreal m_pressArmDeg = -14.0;   /* 按下瞬间的唱臂角度 */
    qreal m_pressPointerDeg = 0.0; /* 按下瞬间指针绕枢轴角度 */
    qreal m_scrubArmDeg = -14.0;   /* 拖动中的目标唱臂角度 */
    qreal m_scrubFrac = 0.0;       /* 拖动中的落点进度 0..1 */
    qreal m_lastScrubSent = -1.0;  /* 上次真正 seek 的进度 */
    QElapsedTimer m_scrubClock;    /* 拖动 seek 节流 */
    mutable QPixmap m_vinylCache;
    mutable qreal m_vinylKey = 0.0;
};

/* ==================== 实时频谱 ==================== */
/* 与参照 Web Audio AnalyserNode(fftSize=128, smoothingTimeConstant=0.82) 同口径：
   后端给最近 128 个时域采样 → 64 频点线性幅度 → 0.82 逐帧时间平滑 →
   转 dB 按默认 minDecibels=-100 / maxDecibels=-30 归一化 → 默认经典柱状样式。 */
class SpectrumAnalyzer {
public:
    static constexpr int kBins = 64;
    static constexpr int kN = MediaState::kSpectrumSize;

    explicit SpectrumAnalyzer(int sampleRate = 44100) {
        Q_UNUSED(sampleRate);
        for (int n = 0; n < kN; ++n) {
            m_window[n] = 0.5f - 0.5f * std::cos(2.0f * 3.14159265358979f * n / (kN - 1));
        }
        for (int k = 0; k < kBins; ++k) {
            const int bin = k + 1;   /* 与浏览器一致跳过直流 */
            for (int n = 0; n < kN; ++n) {
                const float ang = 2.0f * 3.14159265358979f * bin * n / kN;
                m_cos[k][n] = std::cos(ang) * m_window[n];
                m_sin[k][n] = std::sin(ang) * m_window[n];
            }
        }
        m_smooth.fill(0.0f);
        m_bars.fill(0.0f);
    }
    const std::array<float, kBins>& Bars() const { return m_bars; }
    void Reset() {
        m_smooth.fill(0.0f);
        m_bars.fill(0.0f);
    }
    void Process(const float* time, double dtMs) {
        const float att = std::pow(0.82f, static_cast<float>(std::clamp(dtMs, 5.0, 200.0) / 16.6667));
        for (int k = 0; k < kBins; ++k) {
            float re = 0.0f;
            float im = 0.0f;
            for (int n = 0; n < kN; ++n) {
                const float x = time[n];
                re += x * m_cos[k][n];
                im += x * m_sin[k][n];
            }
            const float mag = std::sqrt(re * re + im * im) / static_cast<float>(kN);
            m_smooth[k] = att * m_smooth[k] + (1.0f - att) * mag;
            const float db = 20.0f * std::log10(std::max(m_smooth[k], 1e-6f));
            const float v = (db + 100.0f) / 70.0f;
            m_bars[k] = std::clamp(v, 0.0f, 1.0f);
        }
    }

private:
    std::array<float, kN> m_window{};
    std::array<std::array<float, kN>, kBins> m_cos{};
    std::array<std::array<float, kN>, kBins> m_sin{};
    std::array<float, kBins> m_smooth{};
    std::array<float, kBins> m_bars{};
};

class SpectrumWidget : public QWidget {
public:
    explicit SpectrumWidget(QWidget* parent = nullptr) : QWidget(parent) {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
    }
    void SetSkin(const MediaSkin& s) {
        m_skin = s;
        update();
    }
    void Reset() {
        m_analyzer.Reset();
        update();
    }
    void Process(const float* time, double dtMs) {
        m_analyzer.Process(time, dtMs);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = rect();
        if (r.width() < 4 || r.height() < 4) return;
        /* 容器底：跟随皮肤的 line 色极淡渐变，圆角 8 */
        QPainterPath box;
        box.addRoundedRect(r, 8.0, 8.0);
        const int boxAlpha = m_skin.dark ? 30 : 22;
        QLinearGradient bg(0, r.top(), 0, r.bottom());
        bg.setColorAt(0.0, QColor(m_skin.line.red(), m_skin.line.green(), m_skin.line.blue(), 0));
        bg.setColorAt(1.0, QColor(m_skin.line.red(), m_skin.line.green(), m_skin.line.blue(), boxAlpha));
        p.fillPath(box, bg);
        p.save();
        p.setClipPath(box);
        const qreal w = r.width();
        const qreal h = r.height();
        const qreal bins = SpectrumAnalyzer::kBins;
        const qreal bw = w / bins;
        const qreal gap = 1.0;
        const qreal rad = std::min(bw * 0.35, 3.0);
        const auto& bars = m_analyzer.Bars();
        /* 柱色跟随皮肤 accent：围绕 accent 色相左右摆动，上亮下淡（替代原先固定紫→青） */
        float accentHf = 0.0f, accentSf = 0.85f, accentLf = 0.55f, accentAf = 1.0f;
        m_skin.accent.getHslF(&accentHf, &accentSf, &accentLf, &accentAf);
        qreal accentH = accentHf;
        qreal accentS = accentSf;
        const qreal accentL = accentLf;
        if (accentH < 0.0) accentH = 210.0 / 360.0;
        accentS = std::clamp(accentS, 0.35, 1.0);
        const qreal topL = m_skin.dark ? std::clamp(accentL + 0.22, 0.58, 0.74)
                                       : std::clamp(accentL + 0.02, 0.38, 0.55);
        const qreal botL = std::max<qreal>(0.18, topL - 0.22);
        p.setPen(Qt::NoPen);
        for (int i = 0; i < SpectrumAnalyzer::kBins; ++i) {
            const qreal v = bars[static_cast<size_t>(i)];
            const qreal bh = v * h * 0.78;
            if (bh < 0.3) continue;
            const qreal x = i * bw;
            const qreal y = h - bh;
            const qreal t = static_cast<qreal>(i) / static_cast<qreal>(bins - 1);
            qreal hue = accentH + 0.085 - 0.17 * t;
            if (hue < 0.0) hue += 1.0;
            if (hue > 1.0) hue -= 1.0;
            const QColor top = QColor::fromHslF(static_cast<float>(hue), static_cast<float>(accentS),
                                                static_cast<float>(topL), 1.0f);
            const QColor bot = QColor::fromHslF(static_cast<float>(hue), static_cast<float>(accentS),
                                                static_cast<float>(botL), 0.35f);
            QLinearGradient g(0, y, 0, h);
            g.setColorAt(0.0, top);
            g.setColorAt(1.0, bot);
            p.setBrush(g);
            p.drawRoundedRect(QRectF(x + gap, y, std::max(bw - 2.0 * gap, 1.0), bh), rad, rad);
        }
        p.restore();
    }

private:
    MediaSkin m_skin;
    SpectrumAnalyzer m_analyzer;
};

/* ==================== 全屏自绘层（视频窗口全屏 / 屏幕全屏） ==================== */
QJsonObject FetchWindowState(XjsWindowToken token) {
    if (!g_winStateApi || !g_ctx || !token) return {};
    char buf[4096];
    buf[0] = '\0';
    if (g_winStateApi(g_ctx, token, buf, static_cast<int>(sizeof(buf))) <= 0) return {};
    buf[sizeof(buf) - 1] = '\0';
    return QJsonDocument::fromJson(QByteArray(buf)).object();
}

void SendWindowCmd(XjsWindowToken token, const char* cmd) {
    if (!g_winCmdApi || !g_ctx || !token) return;
    g_winCmdApi(g_ctx, token, cmd);
}

class FsWinButton : public QWidget {
public:
    enum Kind { Pin, Min, Max, Close };
    FsWinButton(Kind kind, const MediaSkin& skin, QWidget* parent = nullptr)
        : QWidget(parent), m_kind(kind), m_skin(skin) {
        setFocusPolicy(Qt::NoFocus);
        setAttribute(Qt::WA_Hover, true);
        setCursor(Qt::PointingHandCursor);
        setMouseTracking(true);
        setFixedWidth(std::max(30, qRound(42 * skin.zoom)));
    }
    std::function<void()> onClicked;
    void SetSkin(const MediaSkin& s) {
        m_skin = s;
        setFixedWidth(std::max(30, qRound(42 * s.zoom)));
        update();
    }
    void SetPinActive(bool on) {
        if (m_pinActive == on) return;
        m_pinActive = on;
        update();
    }

protected:
    void enterEvent(QEnterEvent*) override { m_hover = true; update(); }
    void leaveEvent(QEvent*) override { m_hover = false; m_down = false; update(); }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton) {
            m_down = true;
            update();
            e->accept();
            return;
        }
        QWidget::mousePressEvent(e);
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && m_down) {
            m_down = false;
            update();
            const bool inside = rect().contains(e->pos());
            e->accept();
            if (inside && onClicked) onClicked();
            return;
        }
        QWidget::mouseReleaseEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = rect();
        if (m_hover || m_down) {
            QColor bg = (m_kind == Close && m_hover) ? QColor(0xe0, 0x44, 0x2e)
                                                      : QColor(255, 255, 255, m_down ? 56 : 41);
            p.fillRect(r, bg);
        }
        QColor fg = m_hover ? QColor(255, 255, 255) : QColor(255, 255, 255, 217);
        if (m_kind == Pin && m_pinActive) fg = m_skin.accent.lighter(118);
        p.save();
        p.translate(r.center());
        const qreal u = std::max(10.0, 12.0 * m_skin.zoom) / 24.0;
        p.scale(u, u);
        if (m_kind == Pin && m_pinActive) p.rotate(45.0);
        QPen pen(fg, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        switch (m_kind) {
        case Pin: {
            QPainterPath head;
            head.moveTo(-4.0, -8.5);
            head.lineTo(4.0, -8.5);
            head.lineTo(3.2, -4.2);
            head.lineTo(6.4, -1.2);
            head.lineTo(6.4, 0.6);
            head.lineTo(-6.4, 0.6);
            head.lineTo(-6.4, -1.2);
            head.lineTo(-3.2, -4.2);
            head.closeSubpath();
            p.drawPath(head);
            p.drawLine(QPointF(0, 0.6), QPointF(0, 9.2));
            break;
        }
        case Min:
            p.drawLine(QPointF(-7, 0), QPointF(7, 0));
            break;
        case Max:
            p.drawRect(QRectF(-6.5, -6.5, 13, 13));
            break;
        case Close:
            p.drawLine(QPointF(-6.5, -6.5), QPointF(6.5, 6.5));
            p.drawLine(QPointF(6.5, -6.5), QPointF(-6.5, 6.5));
            break;
        }
        p.restore();
    }

private:
    Kind m_kind = Min;
    MediaSkin m_skin;
    bool m_hover = false;
    bool m_down = false;
    bool m_pinActive = false;
};

class FsTitleBar : public QWidget {
public:
    FsTitleBar(const MediaSkin& skin, const QString& fileName, QWidget* parent = nullptr)
        : QWidget(parent), m_skin(skin), m_name(fileName) {
        setFocusPolicy(Qt::NoFocus);
        setMouseTracking(true);
        m_pin = new FsWinButton(FsWinButton::Pin, skin, this);
        m_min = new FsWinButton(FsWinButton::Min, skin, this);
        m_max = new FsWinButton(FsWinButton::Max, skin, this);
        m_close = new FsWinButton(FsWinButton::Close, skin, this);
        m_pin->onClicked = [this]() { if (onPin) onPin(); };
        m_min->onClicked = [this]() { if (onMin) onMin(); };
        m_max->onClicked = [this]() { if (onMax) onMax(); };
        m_close->onClicked = [this]() { if (onClose) onClose(); };
        SetScreenMode(false);
    }
    std::function<void()> onPin, onMin, onMax, onClose;
    std::function<void()> onDragStart, onToggleMax;

    int BarHeight() const { return std::max(30, qRound(40 * m_skin.zoom)); }
    void SetScreenMode(bool screen) {
        m_screen = screen;
        m_pin->setVisible(!screen);
        m_min->setVisible(!screen);
        m_max->setVisible(!screen);
        m_close->setVisible(!screen);
        ResizeButtons();
    }
    void SetPinActive(bool on) { m_pin->SetPinActive(on); }
    void SetFileName(const QString& name) {
        if (m_name == name) return;
        m_name = name;
        update();
    }
    void SetSkin(const MediaSkin& s) {
        m_skin = s;
        m_pin->SetSkin(s);
        m_min->SetSkin(s);
        m_max->SetSkin(s);
        m_close->SetSkin(s);
        ResizeButtons();
        update();
    }

protected:
    void resizeEvent(QResizeEvent*) override { ResizeButtons(); }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(16, 17, 20, 235));
        p.setPen(QPen(QColor(255, 255, 255, 23), 1));
        p.drawLine(QPointF(0, height() - 0.5), QPointF(width(), height() - 0.5));
        const qreal z = m_skin.zoom;
        const qreal left = 14.0 * z;
        const qreal rightPad = m_screen ? 14.0 * z
                                        : (m_pin ? m_pin->width() * 4 + 8.0 * z : 14.0 * z);
        const qreal avail = std::max<qreal>(10.0, width() - left - rightPad);
        QFont f = SkinFont(m_skin, 9.5, false);
        p.setFont(f);
        p.setPen(QColor(255, 255, 255));
        const QFontMetricsF fm(f);
        const QString shown = fm.elidedText(m_name.isEmpty() ? QStringLiteral("媒体预览") : m_name,
                                            Qt::ElideRight, avail);
        p.drawText(QRectF(left, 0, avail, height()), Qt::AlignLeft | Qt::AlignVCenter, shown);
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton) {
            e->accept();
            if (!m_screen && onDragStart) onDragStart();
            return;
        }
        QWidget::mousePressEvent(e);
    }
    void mouseDoubleClickEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton) {
            e->accept();
            if (!m_screen && onToggleMax) onToggleMax();
            return;
        }
        QWidget::mouseDoubleClickEvent(e);
    }

private:
    void ResizeButtons() {
        const int bh = height();
        const int bw = std::max(30, qRound(42 * m_skin.zoom));
        int x = width() - bw;
        const std::array<FsWinButton*, 4> order = {m_close, m_max, m_min, m_pin};
        for (FsWinButton* b : order) {
            if (!b) continue;
            b->setFixedWidth(bw);
            b->setGeometry(x, 0, bw, bh);
            x -= bw;
        }
    }
    MediaSkin m_skin;
    QString m_name;
    bool m_screen = false;
    FsWinButton* m_pin = nullptr;
    FsWinButton* m_min = nullptr;
    FsWinButton* m_max = nullptr;
    FsWinButton* m_close = nullptr;
};

class FsStage : public QWidget {
public:
    FsStage(QWidget* parent, const MediaSkin& skin, const QString& fileName,
            FrameView* frame, QWidget* controls)
        : QWidget(parent), m_skin(skin), m_frame(frame), m_controls(controls) {
        setFocusPolicy(Qt::NoFocus);
        setMouseTracking(true);
        m_frame->SetFullscreen(true);
        m_frame->setParent(this);
        m_controls->setParent(this);
        m_title = new FsTitleBar(skin, fileName, this);
        m_title->onPin = [this]() { if (onPin) onPin(); };
        m_title->onMin = [this]() { if (onMin) onMin(); };
        m_title->onMax = [this]() { if (onMax) onMax(); };
        m_title->onClose = [this]() { if (onClose) onClose(); };
        m_title->onDragStart = [this]() { StartSystemMove(); };
        m_title->onToggleMax = [this]() { if (onMax) onMax(); };
        for (QWidget* w : findChildren<QWidget*>()) w->setMouseTracking(true);
        m_frame->setMouseTracking(true);
        m_controls->setMouseTracking(true);
        m_frame->show();
        m_controls->show();
        m_title->show();
        m_controls->raise();
        m_title->raise();
        if (qApp) qApp->installEventFilter(this);

        m_hideTimer = new QTimer(this);
        m_hideTimer->setSingleShot(true);
        m_hideTimer->setInterval(1500);
        connect(m_hideTimer, &QTimer::timeout, this, [this]() { HideChrome(); });
        m_cursorTimer = new QTimer(this);
        m_cursorTimer->setSingleShot(true);
        m_cursorTimer->setInterval(2500);
        connect(m_cursorTimer, &QTimer::timeout, this, [this]() { HideCursor(); });
        LayoutChildren();
        Poke();
    }
    ~FsStage() override {
        RestoreCursor();
        if (qApp) qApp->removeEventFilter(this);
    }

    std::function<void()> onPin, onMin, onMax, onClose;

    void SetScreenMode(bool screen) {
        m_screen = screen;
        if (m_title) m_title->SetScreenMode(screen);
        update();
    }
    void SetSkin(const MediaSkin& s) {
        m_skin = s;
        if (m_title) m_title->SetSkin(s);
        LayoutChildren();
        update();
    }
    void SetPinActive(bool on) { if (m_title) m_title->SetPinActive(on); }
    void SetFileName(const QString& name) { if (m_title) m_title->SetFileName(name); }

    void Poke() {
        ShowChrome();
        RestoreCursor();
        if (m_hideTimer) m_hideTimer->start();
        if (m_cursorTimer) m_cursorTimer->start();
    }
    void Release() {
        RestoreCursor();
        if (qApp) qApp->removeEventFilter(this);
        if (m_hideTimer) m_hideTimer->stop();
        if (m_cursorTimer) m_cursorTimer->stop();
    }
    void HideChrome() {
        if (m_controls) m_controls->hide();
        if (m_title) m_title->hide();
        update();
    }
    void ShowChrome() {
        if (m_controls) {
            m_controls->show();
            m_controls->raise();
        }
        if (m_title) {
            m_title->show();
            m_title->raise();
        }
        update();
    }

protected:
    void resizeEvent(QResizeEvent*) override { LayoutChildren(); }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(0, 0, 0));
        if (m_controls && m_controls->isVisible()) {
            const QRectF cr(m_controls->geometry());
            p.fillRect(cr, QColor(16, 17, 20, 235));
            p.setPen(QPen(QColor(255, 255, 255, 23), 1));
            p.drawLine(QPointF(cr.left(), cr.top() + 0.5), QPointF(cr.right(), cr.top() + 0.5));
        }
    }
    bool eventFilter(QObject* watched, QEvent* ev) override {
        switch (ev->type()) {
        case QEvent::MouseMove:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::MouseButtonDblClick:
        case QEvent::Wheel:
        case QEvent::KeyPress: {
            QWidget* w = qobject_cast<QWidget*>(watched);
            if (w && (w == this || isAncestorOf(w))) Poke();
            break;
        }
        default:
            break;
        }
        return QWidget::eventFilter(watched, ev);
    }

private:
    void LayoutChildren() {
        if (m_frame) m_frame->setGeometry(rect());
        const int barH = m_title ? m_title->BarHeight() : 0;
        if (m_title) m_title->setGeometry(0, 0, width(), barH);
        if (m_controls) {
            int ch = m_controls->height();
            if (ch <= 0) ch = m_controls->sizeHint().height();
            ch = std::max(40, ch);
            m_controls->setGeometry(0, height() - ch, width(), ch);
        }
    }
    void RestoreCursor() {
        if (!m_cursorHidden) return;
        m_cursorHidden = false;
        QGuiApplication::restoreOverrideCursor();
    }
    void HideCursor() {
        if (m_cursorHidden) return;
        m_cursorHidden = true;
        QApplication::setOverrideCursor(Qt::BlankCursor);
    }
    void StartSystemMove() {
        if (m_screen) return;
        QWidget* top = window();
        if (!top) return;
        if (!top->windowHandle()) top->winId();
        if (QWindow* wh = top->windowHandle()) wh->startSystemMove();
    }

    MediaSkin m_skin;
    FrameView* m_frame = nullptr;
    QWidget* m_controls = nullptr;
    FsTitleBar* m_title = nullptr;
    QTimer* m_hideTimer = nullptr;
    QTimer* m_cursorTimer = nullptr;
    bool m_screen = false;
    bool m_cursorHidden = false;
};

/* 点击轨道任意位置直接定位：Fusion 风格 QSlider 左键点凹槽只翻一页（1000 格里的
   pageStep=50 ≈ 0.2s，用户点中点几乎不动），且松开事件 ignored 会冒泡回宿主造成
   合成事件递归。这里自己处理左键按下/拖动/松开并 accept 事件，三平台一致。 */
class JumpSlider : public QSlider {
public:
    explicit JumpSlider(Qt::Orientation o, QWidget* parent = nullptr)
        : QSlider(o, parent) {}

protected:
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton) {
            setSliderDown(true);
            SetFromX(e->position().x());
            e->accept();
            return;
        }
        QSlider::mousePressEvent(e);
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (isSliderDown() && (e->buttons() & Qt::LeftButton)) {
            SetFromX(e->position().x());
            e->accept();
            return;
        }
        QSlider::mouseMoveEvent(e);
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && isSliderDown()) {
            SetFromX(e->position().x());
            setSliderDown(false);
            e->accept();
            return;
        }
        QSlider::mouseReleaseEvent(e);
    }

private:
    void SetFromX(int x) {
        QStyleOptionSlider opt;
        initStyleOption(&opt);
        const QRect groove = style()->subControlRect(QStyle::CC_Slider, &opt,
                                                     QStyle::SC_SliderGroove, this);
        const QRect handle = style()->subControlRect(QStyle::CC_Slider, &opt,
                                                     QStyle::SC_SliderHandle, this);
        const int span = std::max(1, groove.width() - handle.width());
        const int pos = x - groove.x() - handle.width() / 2;
        setSliderPosition(QStyle::sliderValueFromPosition(minimum(), maximum(), pos, span));
    }
};

/* ==================== 面板根控件 ==================== */
class MediaPanelWidget : public QWidget {
public:
    MediaPanelWidget(XjsWindowToken token, QWidget* parent = nullptr)
        : QWidget(parent), m_token(token) {
        setAttribute(Qt::WA_StyledBackground, false);
        setAutoFillBackground(false);
        /* 普通预览嵌在宿主窗口里：根控件不接收 Qt 焦点，真实焦点留在宿主，
           这样点击播放/唱片后直接打字与中文输入法都能进搜索框；只有切到屏幕全屏
           独立顶层窗时才临时改为 StrongFocus 自己兜键盘。 */
        setFocusPolicy(Qt::NoFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        m_backend = CreateMediaBackend();

        m_root = new QVBoxLayout(this);
        m_root->setContentsMargins(0, 0, 0, 0);
        m_root->setSpacing(0);

        m_header = new HeaderWidget(this);
        m_header->onCloseRequested = [this]() {
            if (onCloseRequested) onCloseRequested();
        };
        m_root->addWidget(m_header);

        m_frame = new FrameView(this);
        m_frame->onTogglePlay = [this]() { TogglePlay(); };
        m_frame->onSetPlaying = [this](bool play) { SetPlaying(play); };
        m_frame->onReload = [this]() { Reload(); };
        m_frame->onWheelVolume = [this](int steps) { StepVolume(steps * 5); };
        m_frame->onActivate = [this]() { ActivatePanel(); };
        m_frame->onDisplaySize = [this](int w, int h) {
            if (!m_backend) return;
            m_backend->setDisplaySize(w, h);
            KickPoll();
        };
        m_frame->onToggleFullscreen = [this]() { OnFrameDoubleClick(); };
        m_frame->onSeekFraction = [this](double frac) { SeekFraction(frac); };
        m_root->addWidget(m_frame, 1);

        /* 实时频谱：放进音频卡片内部底端（FrameView 负责定位；仅音频显示，视频不需要） */
        m_spectrum = new SpectrumWidget(m_frame);
        m_spectrum->hide();
        m_frame->SetSpecWidget(m_spectrum);

        m_controls = new QWidget(this);
        m_controls->setAttribute(Qt::WA_StyledBackground, false);
        auto* cbox = new QVBoxLayout(m_controls);
        cbox->setContentsMargins(14, 8, 14, 12);
        cbox->setSpacing(6);

        auto* top = new QHBoxLayout();
        top->setContentsMargins(0, 0, 0, 0);
        top->setSpacing(10);
        m_progress = new JumpSlider(Qt::Horizontal, m_controls);
        m_progress->setRange(0, 1000);
        m_progress->setSingleStep(1);
        m_progress->setPageStep(50);
        m_progress->setFocusPolicy(Qt::NoFocus);
        m_progress->setFixedHeight(22);
        m_time = new QLabel(QStringLiteral("00:00 / 00:00"), m_controls);
        m_time->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_time->setMinimumWidth(96);
        top->addWidget(m_progress, 1);
        top->addWidget(m_time);
        cbox->addLayout(top);

        auto* bottom = new QHBoxLayout();
        bottom->setContentsMargins(0, 0, 0, 0);
        bottom->setSpacing(8);
        m_playBtn = new MediaButton(MediaButton::Play, 30, m_controls);
        m_playBtn->onClicked = [this]() { ActivatePanel(); TogglePlay(); };
        m_muteBtn = new MediaButton(MediaButton::Volume, 26, m_controls);
        m_muteBtn->onClicked = [this]() { ActivatePanel(); ToggleMute(); };
        m_volume = new JumpSlider(Qt::Horizontal, m_controls);
        m_volume->setRange(0, 100);
        m_volume->setValue(100);
        m_volume->setFocusPolicy(Qt::NoFocus);
        m_volume->setFixedHeight(22);
        m_volume->setMinimumWidth(64);
        m_meta = new QLabel(m_controls);
        m_meta->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_fsBtn = new MediaButton(MediaButton::Fullscreen, 26, m_controls);
        m_fsBtn->onClicked = [this]() { ActivatePanel(); ToggleWindowFullscreen(); };
        m_fsdBtn = new MediaButton(MediaButton::ScreenFullscreen, 26, m_controls);
        m_fsdBtn->onClicked = [this]() { ActivatePanel(); ToggleScreenFullscreen(); };
        m_fsBtn->hide();
        m_fsdBtn->hide();
        bottom->addWidget(m_playBtn);
        bottom->addWidget(m_muteBtn);
        bottom->addWidget(m_volume);
        bottom->addSpacing(4);
        bottom->addStretch(1);
        bottom->addWidget(m_meta);
        bottom->addWidget(m_fsBtn);
        bottom->addWidget(m_fsdBtn);
        cbox->addLayout(bottom);
        m_root->addWidget(m_controls, 0);

        connect(m_progress, &QSlider::sliderPressed, this, [this]() {
            ActivatePanel();
            m_seeking = true;
        });
        connect(m_progress, &QSlider::sliderMoved, this, [this](int v) {
            if (m_state.duration > 0.0) {
                m_time->setText(FormatSeconds(v / 1000.0 * m_state.duration) + QStringLiteral(" / ") +
                                FormatSeconds(m_state.duration));
            }
        });
        connect(m_progress, &QSlider::sliderReleased, this, [this]() {
            m_seeking = false;
            SeekFraction(m_progress->value() / 1000.0);
        });
        connect(m_progress, &QSlider::valueChanged, this, [this](int v) {
            if (m_seeking || m_syncingProgress || !m_backend) return;
            if (m_state.duration <= 0.0 || m_state.loading || m_state.failed) return;
            SeekFraction(v / 1000.0);
        });
        connect(m_volume, &QSlider::valueChanged, this, [this](int v) {
            if (m_syncingVolume) return;
            ActivatePanel();
            SetVolumePct(v);
        });

        m_timer = new QTimer(this);
        m_timer->setInterval(40);
        connect(m_timer, &QTimer::timeout, this, [this]() { Tick(); });

        SetSkin(DefaultSkin());
    }

    ~MediaPanelWidget() override {
        Shutdown();
        if (m_backend) {
            delete m_backend;
            m_backend = nullptr;
        }
    }

    std::function<void()> onCloseRequested;
    std::function<void(bool)> onKeyFocus;

    void ActivatePanel() {
        /* 仅屏幕全屏的独立顶层窗需要真实 Qt 焦点；普通/窗口全屏只向宿主登记“面板导航键上下文”，
           真实焦点仍留在宿主搜索窗，避免打字和输入法被预览面板截走。 */
        if (m_fsMode == 2) setFocus(Qt::MouseFocusReason);
        if (onKeyFocus) onKeyFocus(true);
    }

    void ClearPanelFocus() {
        if (hasFocus()) clearFocus();
        if (onKeyFocus) onKeyFocus(false);
    }

    /* 合成事件转发给子控件时防重入：QSlider 松开会把 ignored 事件继续冒泡到宿主
       XjsHostWindow::mouseReleaseEvent，宿主把它当面板松开再次 PanelEvent(LUP) 回送，
       直接 sendEvent 会形成无限递归（Linux 实测点击进度条栈溢出崩溃）。 */
    bool m_forwardingHostInput = false;
    void ForwardEvent(QWidget* target, QEvent* ev) {
        if (!target || !ev || m_forwardingHostInput) return;
        m_forwardingHostInput = true;
        QApplication::sendEvent(target, ev);
        m_forwardingHostInput = false;
    }

    /* 宿主自绘窗的注入路径（测试 MCP window_input / 宿主未被子控件直接接住的鼠标）
       会把面板事件送进来：按事件坐标找到面板内的真实子控件，合成 Qt 事件交给它，
       与真实鼠标命中同一批控件代码；真实鼠标直接命中子控件时不经过这里。 */
    void HandleHostMouse(int type, int x, int y, int evW, int evH, unsigned flags) {
        if (m_forwardingHostInput) return;
        const qreal sx = evW > 0 ? static_cast<qreal>(width()) / evW : 1.0;
        const qreal sy = evH > 0 ? static_cast<qreal>(height()) / evH : 1.0;
        const QPointF local(x * sx, y * sy);
        QWidget* target = childAt(local.toPoint());
        if (type == XJS_PANEL_LUP && m_frame && m_frame->IsScrubbing()) target = m_frame;
        if (!target) target = this;
        const QPointF tpos = target->mapFrom(this, local.toPoint());
        const QPointF global = target->mapToGlobal(tpos.toPoint());
        Qt::KeyboardModifiers mods = Qt::NoModifier;
        if (flags & 1u) mods |= Qt::ControlModifier;
        if (flags & 2u) mods |= Qt::ShiftModifier;
        if (flags & 4u) mods |= Qt::AltModifier;
        if (type == XJS_PANEL_LDOWN) {
            m_hostMouseDown = true;
            QMouseEvent me(QEvent::MouseButtonPress, tpos, global, Qt::LeftButton,
                           Qt::LeftButton, mods);
            ForwardEvent(target, &me);
        } else if (type == XJS_PANEL_LUP) {
            m_hostMouseDown = false;
            QMouseEvent me(QEvent::MouseButtonRelease, tpos, global, Qt::LeftButton,
                           Qt::NoButton, mods);
            ForwardEvent(target, &me);
        } else if (type == XJS_PANEL_MOUSE_MOVE) {
            QMouseEvent me(QEvent::MouseMove, tpos, global, Qt::NoButton,
                           m_hostMouseDown ? Qt::LeftButton : Qt::NoButton, mods);
            ForwardEvent(target, &me);
        } else if (type == XJS_PANEL_DBLCLK) {
            QMouseEvent dbl(QEvent::MouseButtonDblClick, tpos, global, Qt::LeftButton,
                            Qt::LeftButton, mods);
            ForwardEvent(target, &dbl);
            QMouseEvent up(QEvent::MouseButtonRelease, tpos, global, Qt::LeftButton,
                           Qt::NoButton, mods);
            ForwardEvent(target, &up);
        }
    }

    void HandleHostWheel(int x, int y, int delta, int evW, int evH, unsigned flags) {
        if (m_forwardingHostInput) return;
        const qreal sx = evW > 0 ? static_cast<qreal>(width()) / evW : 1.0;
        const qreal sy = evH > 0 ? static_cast<qreal>(height()) / evH : 1.0;
        const QPointF local(x * sx, y * sy);
        QWidget* target = childAt(local.toPoint());
        if (!target) target = this;
        const QPointF tpos = target->mapFrom(this, local.toPoint());
        const QPointF global = target->mapToGlobal(tpos.toPoint());
        Qt::KeyboardModifiers mods = Qt::NoModifier;
        if (flags & 1u) mods |= Qt::ControlModifier;
        if (flags & 2u) mods |= Qt::ShiftModifier;
        if (flags & 4u) mods |= Qt::AltModifier;
        QWheelEvent we(tpos, global, QPoint(), QPoint(0, delta), Qt::NoButton, mods,
                       Qt::NoScrollPhase, false);
        ForwardEvent(target, &we);
    }

    void HandleHostKey(int vk) {
        if (m_stage) m_stage->Poke();
        switch (vk) {
        case 0x20: TogglePlay(); break;              /* Space */
        case 0x25: SeekRelative(-5.0); break;        /* Left */
        case 0x27: SeekRelative(5.0); break;         /* Right */
        case 0x26: StepVolume(5); break;             /* Up */
        case 0x28: StepVolume(-5); break;            /* Down */
        case 0x24: SeekFraction(0.0); break;         /* Home */
        case 0x23: SeekFraction(1.0); break;         /* End */
        case 0x4D: ToggleMute(); break;              /* M */
        case 0x1B:                                   /* Escape */
            if (m_fsMode != 0) {
                ExitFullscreen();
                break;
            }
            if (onCloseRequested) onCloseRequested();
            break;
        default: break;
        }
    }

    void Shutdown() {
        if (m_fsMode != 0) ExitFullscreen();
        if (m_timer) m_timer->stop();
        if (m_backend) m_backend->closeFile();
        m_tickClock.invalidate();
        onCloseRequested = nullptr;
    }

    void SetSkin(const MediaSkin& s) {
        m_skin = s;
        const qreal z = s.zoom;
        m_header->SetSkin(s);
        m_frame->SetSkin(s);
        m_spectrum->SetSkin(s);
        m_playBtn->SetSkin(s);
        m_muteBtn->SetSkin(s);
        m_fsBtn->SetSkin(s);
        m_fsdBtn->SetSkin(s);
        m_controls->setFixedHeight(std::max(46, qRound(68 * z)));
        if (QLayout* cbox = m_controls->layout()) {
            cbox->setContentsMargins(qRound(14 * z), qRound(8 * z), qRound(14 * z), qRound(12 * z));
            cbox->setSpacing(qRound(6 * z));
        }
        const int btn = std::max(24, qRound(30 * z));
        m_playBtn->setFixedSize(btn, btn);
        const int mute = std::max(22, qRound(26 * z));
        m_muteBtn->setFixedSize(mute, mute);
        m_fsBtn->setFixedSize(mute, mute);
        m_fsdBtn->setFixedSize(mute, mute);
        const int volW = std::max(56, qRound(86 * z));
        m_volume->setFixedWidth(volW);
        m_progress->setFixedHeight(std::max(18, qRound(22 * z)));
        m_volume->setFixedHeight(std::max(18, qRound(22 * z)));
        m_time->setFont(SkinFont(s, 8.5, false));
        m_meta->setFont(SkinFont(s, 8.5, false));
        m_time->setMinimumWidth(qRound(104 * z));
        const QString labelStyle = QStringLiteral("QLabel { color: %1; background: transparent; }")
                                       .arg(s.dim.name());
        m_time->setStyleSheet(labelStyle);
        m_meta->setStyleSheet(labelStyle);
        const QString sliderStyle = BuildSliderStyle(s, z);
        m_progress->setStyleSheet(sliderStyle);
        m_volume->setStyleSheet(sliderStyle);
        if (m_stage) m_stage->SetSkin(s);
        update();
    }

    void OpenMedia(const QString& path, bool isVideoHint) {
        if (!m_backend) return;
        if (path == m_path && m_hasOpened && !m_state.failed) return;
        if (m_fsMode != 0) ExitFullscreen();
        const bool keepOldVisual = m_hasOpened && !m_state.failed;
        m_path = path;
        m_isVideoHint = isVideoHint;
        m_hasOpened = true;
        m_lastFrameSerial = 0;
        m_kindResolved = false;
        m_posterWaitTicks = 0;
        m_tickClock.invalidate();
        m_header->SetTitle(path, QStringLiteral("媒体"));
        if (keepOldVisual) {
            /* 已有预览时保留旧画面直到新源就绪（或超时），避免 loading 闪屏。 */
            m_switchPending = true;
            m_switchTimer.start();
        } else {
            m_switchPending = false;
            m_switchTimer.invalidate();
            m_state = MediaState();
            m_spectrum->Reset();
            m_frame->SetFileName(QFileInfo(path).fileName());
            m_frame->ResetTurntable();
            m_frame->SetState(MediaState());
        }
        m_backend->setVolume(m_volumePct / 100.0f);
        m_backend->setMuted(m_muted);
        m_backend->openFile(path, isVideoHint);
        SyncFromBackend();
        KickPoll();
    }

    void OnHostResize() {
        m_posterWaitTicks = 0;
        KickPoll();
    }

    void KickPoll() {
        m_forceTicks = std::max(m_forceTicks, 60);
        if (m_timer && !m_timer->isActive()) m_timer->start();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), m_skin.panel);
    }
    void mousePressEvent(QMouseEvent* e) override {
        ActivatePanel();
        QWidget::mousePressEvent(e);
    }
    bool eventFilter(QObject* watched, QEvent* ev) override {
        if (ev && ev->type() == QEvent::Resize && m_fsMode == 1 && m_fsContainer &&
            watched == m_fsContainer->parentWidget()) {
            m_fsContainer->setGeometry(static_cast<QWidget*>(watched)->rect());
        }
        return QWidget::eventFilter(watched, ev);
    }
    void keyPressEvent(QKeyEvent* e) override {
        if (m_stage) m_stage->Poke();
        if (!m_backend) {
            QWidget::keyPressEvent(e);
            return;
        }
        const Qt::KeyboardModifiers mod = e->modifiers();
        if (mod == Qt::NoModifier) {
            switch (e->key()) {
            case Qt::Key_Space:
                TogglePlay();
                e->accept();
                return;
            case Qt::Key_Left:
                SeekRelative(-5.0);
                e->accept();
                return;
            case Qt::Key_Right:
                SeekRelative(5.0);
                e->accept();
                return;
            case Qt::Key_Up:
                StepVolume(5);
                e->accept();
                return;
            case Qt::Key_Down:
                StepVolume(-5);
                e->accept();
                return;
            case Qt::Key_Home:
                SeekFraction(0.0);
                e->accept();
                return;
            case Qt::Key_End:
                SeekFraction(1.0);
                e->accept();
                return;
            case Qt::Key_M:
                ToggleMute();
                e->accept();
                return;
            case Qt::Key_Escape:
                if (m_fsMode != 0) {
                    ExitFullscreen();
                } else if (onCloseRequested) {
                    onCloseRequested();
                }
                e->accept();
                return;
            default:
                break;
            }
        }
        QWidget::keyPressEvent(e);
    }

private:
    void OnFrameDoubleClick() {
        if (m_fsMode != 0) ExitFullscreen();
        else EnterFullscreen(false);
    }

    void ToggleWindowFullscreen() {
        if (m_fsMode != 0) ExitFullscreen();
        else EnterFullscreen(false);
    }

    void ToggleScreenFullscreen() {
        if (m_fsMode == 2) ExitFullscreen();
        else if (m_fsMode == 1) SwitchToScreenFullscreen();
        else EnterFullscreen(true);
    }

    void ToggleWindowPin() {
        if (!m_token || !g_winCmdApi) return;
        SendWindowCmd(m_token, "pin");
        const bool topmost = FetchWindowState(m_token).value(QStringLiteral("置顶")).toBool();
        if (m_stage) m_stage->SetPinActive(topmost);
    }

    /* 全屏标题栏的最大化键与主标题栏同义：已最大化再点 = 还原（宿主「最大化/还原」同一颗键）。 */
    void ToggleWindowMax() {
        if (!m_token || !g_winCmdApi) return;
        const bool zoomed = FetchWindowState(m_token).value(QStringLiteral("最大化")).toBool();
        SendWindowCmd(m_token, zoomed ? "restore" : "maximize");
    }

    void PokeFullscreen() {
        if (m_stage) m_stage->Poke();
    }

    /* 窗口全屏 = 在宿主窗口视口内贴一层铺满的容器（宿主标题栏/列表都被盖住）；
       屏幕全屏 = 同一容器升为无边框置顶顶层窗并 showFullScreen 铺满所在显示器。 */
    void EnterFullscreen(bool wantScreen) {
        if (m_fsMode != 0) return;
        if (!m_backend || !m_state.hasVideo || m_state.failed || m_state.loading) return;
        QWidget* normalParent = parentWidget();
        if (!normalParent) return;
        QWidget* hostWin = normalParent->window();
        if (!hostWin) return;
        m_normalParent = normalParent;
        m_normalLayout = normalParent->layout();
        if (m_normalLayout) m_normalLayout->removeWidget(this);

        m_header->hide();
        m_root->removeWidget(m_frame);
        m_root->removeWidget(m_controls);
        m_stage = new FsStage(this, m_skin, m_header->FileName(), m_frame, m_controls);
        m_stage->onPin = [this]() { ToggleWindowPin(); };
        m_stage->onMin = [this]() { SendWindowCmd(m_token, "minimize"); };
        m_stage->onMax = [this]() { ToggleWindowMax(); };
        /* 与正式版 fs-titlebar 一致：关闭键走宿主窗口关闭（主标题栏同款命令），不是关预览面板。 */
        m_stage->onClose = [this]() { SendWindowCmd(m_token, "close"); };
        m_root->addWidget(m_stage, 1);
        m_stage->SetPinActive(
            FetchWindowState(m_token).value(QStringLiteral("置顶")).toBool());

        auto* container = new QWidget(nullptr);
        container->setAttribute(Qt::WA_StyledBackground, false);
        auto* lay = new QVBoxLayout(container);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(0);
        lay->addWidget(this);
        m_fsContainer = container;
        m_fsMode = 1;
        container->setWindowFlags(Qt::Widget);
        container->setParent(hostWin);
        container->setGeometry(hostWin->rect());
        hostWin->installEventFilter(this);
        container->show();
        container->raise();
        m_stage->SetScreenMode(false);
        UpdateButtons();
        PokeFullscreen();
        ActivatePanel();
        if (wantScreen) SwitchToScreenFullscreen();
    }

    void SwitchToScreenFullscreen() {
        if (m_fsMode != 1 || !m_fsContainer) return;
        QWidget* hostWin = m_fsContainer->parentWidget();
        QScreen* scr = nullptr;
        if (hostWin) {
            scr = QGuiApplication::screenAt(hostWin->mapToGlobal(hostWin->rect().center()));
            if (!scr && hostWin->windowHandle()) scr = hostWin->windowHandle()->screen();
            hostWin->removeEventFilter(this);
        }
        if (!scr) scr = QGuiApplication::primaryScreen();
        m_fsContainer->setParent(nullptr);
        m_fsContainer->setWindowFlags(Qt::Window | Qt::FramelessWindowHint |
                                      Qt::WindowStaysOnTopHint);
        m_fsContainer->setAttribute(Qt::WA_QuitOnClose, false);
        if (scr) m_fsContainer->setGeometry(scr->geometry());
        m_fsMode = 2;
        setFocusPolicy(Qt::StrongFocus);
        m_fsContainer->showFullScreen();
        m_fsContainer->raise();
        m_fsContainer->activateWindow();
        if (m_stage) m_stage->SetScreenMode(true);
        UpdateButtons();
        PokeFullscreen();
        ActivatePanel();
    }

    void ExitFullscreen() {
        if (m_fsMode == 0) return;
        const int oldMode = m_fsMode;
        QWidget* container = m_fsContainer;
        m_fsMode = 0;
        m_fsContainer = nullptr;
        setFocusPolicy(Qt::NoFocus);
        if (hasFocus()) clearFocus();
        if (oldMode == 1 && container) {
            if (QWidget* hostWin = container->parentWidget()) hostWin->removeEventFilter(this);
        }
        if (m_stage) m_stage->Release();
        m_root->removeWidget(m_stage);
        m_root->insertWidget(1, m_frame, 1);
        m_root->addWidget(m_controls, 0);
        m_frame->SetFullscreen(false);
        m_frame->show();
        m_controls->show();
        m_header->show();
        if (m_stage) {
            FsStage* st = m_stage;
            m_stage = nullptr;
            st->hide();
            st->deleteLater();
        }
        QWidget* normalParent = m_normalParent.data();
        if (container) {
            if (QLayout* cl = container->layout()) cl->removeWidget(this);
            if (normalParent && m_normalLayout) {
                setParent(normalParent);
                m_normalLayout->addWidget(this);
                show();
            } else {
                setParent(nullptr);
                hide();
            }
            container->hide();
            container->deleteLater();
        } else if (normalParent && m_normalLayout) {
            setParent(normalParent);
            m_normalLayout->addWidget(this);
            show();
        }
        m_normalLayout = nullptr;
        m_normalParent.clear();
        if (normalParent) {
            if (QWidget* hw = normalParent->window()) {
                hw->raise();
                hw->activateWindow();
                hw->setFocus(Qt::ActiveWindowFocusReason);
            }
        }
        UpdateButtons();
        ActivatePanel();
    }

    void Reload() {
        if (!m_backend || m_path.isEmpty()) return;
        m_hasOpened = false;
        OpenMedia(m_path, m_isVideoHint);
    }

    void TogglePlay() {
        if (!m_backend) return;
        if (m_state.failed) {
            Reload();
            return;
        }
        if (m_state.loading) return;
        if (m_state.playing) {
            m_backend->pause();
            KickPoll();
        } else {
            m_backend->play();
            m_forceTicks = 60;
            if (m_timer && !m_timer->isActive()) m_timer->start();
        }
        SyncFromBackend();
    }

    void SetPlaying(bool want) {
        if (!m_backend) return;
        if (m_state.failed) {
            if (want) Reload();
            return;
        }
        if (m_state.loading) return;
        if (m_state.playing == want) return;
        if (want) {
            m_backend->play();
            m_forceTicks = 60;
            if (m_timer && !m_timer->isActive()) m_timer->start();
        } else {
            m_backend->pause();
            KickPoll();
        }
        SyncFromBackend();
    }

    void SeekFraction(double frac) {
        if (!m_backend || m_state.failed || m_state.loading) return;
        if (m_state.duration <= 0.0) return;
        m_backend->seekFraction(std::clamp(frac, 0.0, 1.0));
        KickPoll();
        SyncFromBackend();
    }

    void SeekRelative(double deltaSec) {
        if (!m_backend || m_state.duration <= 0.0) return;
        const double target = std::clamp(m_state.position + deltaSec, 0.0, m_state.duration);
        SeekFraction(target / m_state.duration);
    }

    void SetVolumePct(int pct) {
        pct = std::clamp(pct, 0, 100);
        m_volumePct = pct;
        if (m_backend) m_backend->setVolume(pct / 100.0f);
        if (pct > 0 && m_muted) {
            m_muted = false;
            if (m_backend) m_backend->setMuted(false);
        }
        m_syncingVolume = true;
        if (m_volume->value() != pct) m_volume->setValue(pct);
        m_syncingVolume = false;
        UpdateButtons();
    }

    void StepVolume(int delta) {
        SetVolumePct(m_volumePct + delta);
        m_syncingVolume = true;
        m_volume->setValue(m_volumePct);
        m_syncingVolume = false;
    }

    void ToggleMute() {
        m_muted = !m_muted;
        if (m_backend) m_backend->setMuted(m_muted);
        UpdateButtons();
    }

    void Tick() {
        if (!m_backend) {
            m_timer->stop();
            return;
        }
        const double dtMs = m_tickClock.isValid() ? static_cast<double>(m_tickClock.restart()) : 40.0;
        if (!m_tickClock.isValid()) m_tickClock.start();
        m_backend->poll();
        SyncFromBackend();
        const MediaState& st = m_backend->state();
        if (!st.loading && !st.failed && !st.hasVideo) {
            m_spectrum->Process(st.spectrum, dtMs);
            m_frame->AdvanceTurntable(dtMs);
        }
        if (st.loading) {
            m_frame->AdvanceAnim();
        }
        if (!st.loading && !st.playing) {
            if (st.hasVideo && !st.failed && st.frame.isNull() && m_posterWaitTicks < 125) {
                ++m_posterWaitTicks;
                m_forceTicks = std::max(m_forceTicks, 3);
            } else if (!st.frame.isNull()) {
                m_posterWaitTicks = 0;
            }
            if (m_forceTicks > 0) --m_forceTicks;
            if (m_forceTicks <= 0 && !m_frame->TurntableAnimating() && m_timer->isActive()) {
                m_timer->stop();
                m_tickClock.invalidate();
            }
        } else {
            m_forceTicks = std::max(m_forceTicks, 15);
        }
    }

    void SyncFromBackend() {
        if (!m_backend) return;
        const MediaState& st = m_backend->state();
        if (m_switchPending) {
            const bool failed = st.failed;
            const bool ready = !st.loading && (!st.hasVideo || !st.frame.isNull());
            const bool timeout = !m_switchTimer.isValid() ||
                                 m_switchTimer.elapsed() >= kSwitchLoadingDelayMs;
            if (!failed && !ready && !timeout) return;
            m_switchPending = false;
            m_switchTimer.invalidate();
            m_spectrum->Reset();
            m_frame->SetFileName(QFileInfo(m_path).fileName());
            m_frame->ResetTurntable();
        }
        m_state = st;
        m_frame->SetState(st);
        if (m_spectrum) {
            /* 只有音频在卡片内显示频谱；视频不显示 */
            const bool showSpec = !st.loading && !st.failed && !st.hasVideo;
            if (m_spectrum->isVisible() != showSpec) m_spectrum->setVisible(showSpec);
        }

        if (!m_kindResolved && !st.loading && !st.failed) {
            m_kindResolved = true;
            m_header->SetKind(st.hasVideo ? QStringLiteral("视频") : QStringLiteral("音频"));
        }
        if (st.failed && m_kindResolved) {
            m_kindResolved = false;
        }

        UpdateButtons();

        QString cur = FormatSeconds(st.position);
        QString total = st.duration > 0.0 ? FormatSeconds(st.duration) : QStringLiteral("--:--");
        if (st.loading) {
            m_time->setText(QStringLiteral("00:00 / --:--"));
        } else {
            m_time->setText(cur + QStringLiteral(" / ") + total);
        }
        if (!m_seeking) {
            const int val = st.duration > 0.0
                                ? static_cast<int>(std::clamp(st.position / st.duration, 0.0, 1.0) * 1000.0)
                                : 0;
            if (m_progress->value() != val) {
                m_syncingProgress = true;
                m_progress->setValue(val);
                m_syncingProgress = false;
            }
        }
        m_progress->setEnabled(!st.loading && !st.failed && st.duration > 0.0);

        QString meta;
        if (st.failed) {
            meta.clear();
        } else if (st.loading) {
            meta = QStringLiteral("正在加载…");
        } else if (st.hasVideo) {
            if (st.videoW > 0 && st.videoH > 0) {
                meta = QStringLiteral("视频 · %1×%2").arg(st.videoW).arg(st.videoH);
            } else {
                meta = QStringLiteral("视频");
            }
        } else {
            const QString ext = FileExtLower(m_path).toUpper();
            meta = ext.isEmpty() ? QStringLiteral("音频预览")
                                 : QStringLiteral("音频预览 · %1").arg(ext);
        }
        if (m_meta->text() != meta) m_meta->setText(meta);
    }

    void UpdateButtons() {
        if (m_playBtn) {
            m_playBtn->SetIcon(m_state.playing ? MediaButton::Pause : MediaButton::Play);
        }
        if (m_muteBtn) {
            const bool silent = m_muted || m_volumePct <= 0;
            m_muteBtn->SetIcon(silent ? MediaButton::Mute : MediaButton::Volume);
        }
        if (m_fsBtn) {
            const bool vid = m_state.hasVideo && !m_state.failed && !m_state.loading;
            if (m_fsBtn->isVisible() != vid) m_fsBtn->setVisible(vid);
            if (m_fsdBtn && m_fsdBtn->isVisible() != vid) m_fsdBtn->setVisible(vid);
            m_fsBtn->SetActive(m_fsMode == 1);
            if (m_fsdBtn) m_fsdBtn->SetActive(m_fsMode == 2);
        }
    }

    MediaBackend* m_backend = nullptr;
    MediaState m_state;
    MediaSkin m_skin;
    XjsWindowToken m_token = 0;
    QVBoxLayout* m_root = nullptr;
    HeaderWidget* m_header = nullptr;
    FrameView* m_frame = nullptr;
    SpectrumWidget* m_spectrum = nullptr;
    QWidget* m_controls = nullptr;
    QSlider* m_progress = nullptr;
    QSlider* m_volume = nullptr;
    QLabel* m_time = nullptr;
    QLabel* m_meta = nullptr;
    MediaButton* m_playBtn = nullptr;
    MediaButton* m_muteBtn = nullptr;
    MediaButton* m_fsBtn = nullptr;
    MediaButton* m_fsdBtn = nullptr;
    QTimer* m_timer = nullptr;
    QElapsedTimer m_tickClock;
    QPointer<QWidget> m_normalParent;
    QLayout* m_normalLayout = nullptr;
    QWidget* m_fsContainer = nullptr;
    FsStage* m_stage = nullptr;
    int m_fsMode = 0;   /* 0 常规 / 1 窗口全屏 / 2 屏幕全屏 */
    QString m_path;
    bool m_isVideoHint = false;
    bool m_hasOpened = false;
    bool m_kindResolved = false;
    bool m_seeking = false;
    bool m_syncingVolume = false;
    bool m_syncingProgress = false;
    bool m_muted = false;
    int m_volumePct = 100;
    int m_forceTicks = 0;
    int m_posterWaitTicks = 0;
    bool m_hostMouseDown = false;
    bool m_switchPending = false;
    QElapsedTimer m_switchTimer;
    quint64 m_lastFrameSerial = 0;
};

MediaSkin FetchSkin(XjsWindowToken token) {
    if (!g_host || !g_ctx) return DefaultSkin();
    char buf[4096];
    buf[0] = '\0';
    const int rc = g_host->GetSkinJsonOf(g_ctx, token, buf, static_cast<int>(sizeof(buf)));
    if (rc <= 0) return DefaultSkin();
    buf[sizeof(buf) - 1] = '\0';
    return ParseSkin(QByteArray(buf));
}

MediaPanelWidget* PanelOf(XjsWindowToken token) {
    auto it = g_panels.find(token);
    if (it == g_panels.end()) return nullptr;
    MediaPanelWidget* p = static_cast<MediaPanelWidget*>(it.value().data());
    if (!p) g_panels.erase(it);
    return p;
}

void ClosePanelNow(XjsWindowToken token) {
    if (!g_host || !g_ctx) return;
    auto it = g_panels.find(token);
    if (it == g_panels.end() || !it.value()) return;
    g_host->PanelClose(g_ctx, token);
}

void ScheduleClosePanel(XjsWindowToken token) {
    if (!g_dispatcher || !g_host || !g_ctx) return;
    if (g_closeQueued.contains(token)) return;
    g_closeQueued.insert(token);
    QMetaObject::invokeMethod(g_dispatcher, [token]() {
        g_closeQueued.remove(token);
        if (!g_host || !g_ctx) return;
        auto it = g_panels.find(token);
        if (it == g_panels.end() || !it.value()) return;
        g_host->PanelClose(g_ctx, token);
    }, Qt::QueuedConnection);
}

void OpenPanelFor(XjsWindowToken token, const QString& path, bool isVideo) {
    if (!g_host || !g_ctx || !g_panelWidgetApi || path.isEmpty()) return;
    if (MediaPanelWidget* p = PanelOf(token)) {
        p->OpenMedia(path, isVideo);
        return;
    }
    g_pendingPath.insert(token, path);
    g_pendingIsVideo.insert(token, isVideo);
    const int rc = g_host->PanelOpen(g_ctx, token);
    if (rc != XJS_PLUGIN_OK || !PanelOf(token)) {
        g_pendingPath.remove(token);
        g_pendingIsVideo.remove(token);
        if (rc == XJS_PLUGIN_OK) g_host->PanelClose(g_ctx, token);
    }
}

void CreatePanelForWindow(XjsWindowToken token) {
    if (!g_panelWidgetApi || !g_panelWidgetApi->Get) return;
    if (PanelOf(token)) return;
    QWidget* container = static_cast<QWidget*>(g_panelWidgetApi->Get(g_ctx, token));
    if (!container) return;
    QVBoxLayout* lay = qobject_cast<QVBoxLayout*>(container->layout());
    if (!lay) {
        lay = new QVBoxLayout(container);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(0);
    }
    auto* panel = new MediaPanelWidget(token, container);
    panel->SetSkin(FetchSkin(token));
    panel->onCloseRequested = [token]() { ScheduleClosePanel(token); };
    panel->onKeyFocus = [token](bool want) {
        if (g_host && g_ctx) g_host->PanelSetFocus(g_ctx, token, want ? 1 : 0);
    };
    lay->addWidget(panel);
    panel->show();
    g_panels.insert(token, panel);

    const QString path = g_pendingPath.take(token);
    const bool isVideo = g_pendingIsVideo.take(token);
    if (!path.isEmpty()) panel->OpenMedia(path, isVideo);
}

} // namespace

/* ==================== SDK 导出 ==================== */
extern "C" XJS_PLUGIN_EXPORT const XjsPluginInfo* XJS_PLUGIN_CALL XjsPlugin_GetInfo(void) {
    static XjsPluginInfo info = {
        XJS_PLUGIN_ABI_VERSION,
        sizeof(XjsPluginInfo),
        "media-preview",
        "1.0.0"
    };
    return &info;
}

extern "C" XJS_PLUGIN_EXPORT int XJS_PLUGIN_CALL XjsPlugin_Init(XjsPluginCtx* ctx,
                                                                const XjsPluginHost* host) {
    if (!ctx || !host) return XJS_PLUGIN_ERR_ARG;
    if (host->abiVersion < XJS_PLUGIN_ABI_VERSION) return XJS_PLUGIN_ERR_FAIL;
    if (host->size < offsetof(XjsPluginHost, QueryApi) + sizeof(void*)) return XJS_PLUGIN_ERR_FAIL;
    g_ctx = ctx;
    g_host = host;
    g_panelWidgetApi = static_cast<const XjsApiPanelWidget*>(
        host->QueryApi(ctx, XJS_API_PANEL_WIDGET));
    if (!g_panelWidgetApi || g_panelWidgetApi->structSize < sizeof(XjsApiPanelWidget) ||
        !g_panelWidgetApi->Get) {
        g_panelWidgetApi = nullptr;
        g_host = nullptr;
        g_ctx = nullptr;
        return XJS_PLUGIN_ERR_FAIL;
    }
    g_winStateApi = reinterpret_cast<XjsApiWindowState>(host->QueryApi(ctx, XJS_API_WINDOW_STATE));
    g_winCmdApi = reinterpret_cast<XjsApiWindowCmd>(host->QueryApi(ctx, XJS_API_WINDOW_CMD));
    g_dispatcher = new QObject();
    host->Subscribe(ctx, XJS_PLUGIN_EVT_SELECTION | XJS_PLUGIN_EVT_SKIN);
    return XJS_PLUGIN_OK;
}

extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx* ctx) {
    Q_UNUSED(ctx);
    for (auto it = g_panels.begin(); it != g_panels.end(); ++it) {
        if (it.value()) {
            if (MediaPanelWidget* p = static_cast<MediaPanelWidget*>(it.value().data()))
                p->Shutdown();
        }
    }
    g_panels.clear();
    g_pendingPath.clear();
    g_pendingIsVideo.clear();
    g_closeQueued.clear();
    if (g_dispatcher) {
        delete g_dispatcher;
        g_dispatcher = nullptr;
    }
    MediaBackendGlobalShutdown();
    g_panelWidgetApi = nullptr;
    g_winStateApi = nullptr;
    g_winCmdApi = nullptr;
    g_host = nullptr;
    g_ctx = nullptr;
}

extern "C" XJS_PLUGIN_EXPORT int XJS_PLUGIN_CALL XjsPlugin_OnPreview(
    XjsPluginCtx* ctx, int requestId, XjsWindowToken window, int fileId) {
    Q_UNUSED(ctx);
    Q_UNUSED(requestId);
    if (!g_host || !g_ctx) return 0;
    const QString path = PathForFileId(fileId);
    if (path.isEmpty() || !IsMediaPath(path)) return 0;
    OpenPanelFor(window, path, IsVideoPath(path));
    return PanelOf(window) ? 1 : 0;
}

extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnEvent(
    XjsPluginCtx* ctx, int eventType, XjsWindowToken window, void* resultRaw) {
    Q_UNUSED(ctx);
    if (!g_host || !g_ctx) return;
    xjs_result* result = static_cast<xjs_result*>(resultRaw);
    if (eventType == XJS_PLUGIN_EVT_SELECTION) {
        if (!PanelOf(window)) return;
        int count = result ? xjs_result_GetSelectedCount(result) : 0;
        if (count != 1) {
            ClosePanelNow(window);
            return;
        }
        int id = -1;
        const int got = result ? xjs_result_CopySelectedFileId(result, &id, 1) : 0;
        if (got < 1 || id < 0) {
            ClosePanelNow(window);
            return;
        }
        const QString path = PathForFileId(id);
        if (path.isEmpty() || !IsMediaPath(path)) {
            ClosePanelNow(window);
            return;
        }
        if (MediaPanelWidget* p = PanelOf(window)) p->OpenMedia(path, IsVideoPath(path));
    } else if (eventType == XJS_PLUGIN_EVT_SKIN) {
        if (window != 0) {
            if (MediaPanelWidget* p = PanelOf(window)) p->SetSkin(FetchSkin(window));
        } else {
            for (auto it = g_panels.begin(); it != g_panels.end(); ++it) {
                if (MediaPanelWidget* p = static_cast<MediaPanelWidget*>(it.value().data()))
                    p->SetSkin(FetchSkin(it.key()));
            }
        }
    }
}

extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnPanelEvent(
    XjsPluginCtx* ctx, XjsWindowToken window, const XjsPanelEvent* ev) {
    Q_UNUSED(ctx);
    if (!ev) return;
    if (ev->type == XJS_PANEL_OPEN) {
        CreatePanelForWindow(window);
    } else if (ev->type == XJS_PANEL_RESIZE) {
        if (MediaPanelWidget* p = PanelOf(window)) p->OnHostResize();
    } else if (ev->type == XJS_PANEL_CLOSE) {
        if (MediaPanelWidget* p = PanelOf(window)) p->Shutdown();
        g_panels.remove(window);
        g_pendingPath.remove(window);
        g_pendingIsVideo.remove(window);
        g_closeQueued.remove(window);
    } else {
        MediaPanelWidget* p = PanelOf(window);
        if (!p) return;
        switch (ev->type) {
        case XJS_PANEL_LDOWN:
        case XJS_PANEL_LUP:
        case XJS_PANEL_MOUSE_MOVE:
        case XJS_PANEL_DBLCLK:
            p->HandleHostMouse(ev->type, ev->x, ev->y, ev->w, ev->h, ev->flags);
            break;
        case XJS_PANEL_WHEEL:
            p->HandleHostWheel(ev->x, ev->y, ev->delta, ev->w, ev->h, ev->flags);
            break;
        case XJS_PANEL_KEY_DOWN:
            p->HandleHostKey(ev->delta);
            break;
        case XJS_PANEL_KEY_BLUR:
            p->ClearPanelFocus();
            break;
        default:
            break;
        }
    }
}