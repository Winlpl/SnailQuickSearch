#include "xjs_virtual_mouse.h"

#include <QApplication>
#include <QCursor>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonValue>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPen>
#include <QScreen>
#include <QTimer>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace xjs {
namespace {

constexpr int kSize = 64;          /* 覆盖窗逻辑尺寸 (DIP) */
constexpr qreal kHotX = 18.0;      /* 指针尖热点在覆盖窗内的逻辑位置 */
constexpr qreal kHotY = 18.0;
constexpr int kClickRippleMs = 320;
constexpr int kClickPressMs = 95;
constexpr int kTickMs = 16;

QJsonArray PtJson(const QPointF& p) {
    return QJsonArray{qRound(p.x() * 100.0) / 100.0, qRound(p.y() * 100.0) / 100.0};
}

QJsonObject FailJson(const QString& why) {
    return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("说明"), why}};
}

double NumOr(const QJsonObject& o, const char* key, double def) {
    const QJsonValue v = o.value(QLatin1String(key));
    return v.isDouble() ? v.toDouble() : def;
}

bool HasNum(const QJsonObject& o, const char* key) {
    return o.value(QLatin1String(key)).isDouble();
}

QPointF BezierPoint(const QPointF& p0, const QPointF& p1, const QPointF& p2,
                    const QPointF& p3, double t) {
    const double u = 1.0 - t;
    const double a = u * u * u;
    const double b = 3.0 * u * u * t;
    const double c = 3.0 * u * t * t;
    const double d = t * t * t;
    return QPointF(a * p0.x() + b * p1.x() + c * p2.x() + d * p3.x(),
                   a * p0.y() + b * p1.y() + c * p2.y() + d * p3.y());
}

} // namespace

class VirtualMouseOverlay final : public QWidget {
public:
    explicit VirtualMouseOverlay(VirtualMouse* owner) : QWidget(nullptr), m_owner(owner) {}
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        if (m_owner) m_owner->DrawOverlay(p);
    }
private:
    VirtualMouse* m_owner = nullptr;
};

VirtualMouse& VirtualMouse::Instance() {
    static VirtualMouse* inst = new VirtualMouse();
    return *inst;
}

VirtualMouse::VirtualMouse() : QObject(nullptr) {
    m_mu = new QMutex();
    m_clock = new QElapsedTimer();
    m_clock->start();
    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    m_timer->setInterval(kTickMs);
    connect(m_timer, &QTimer::timeout, this, [this]() { Tick(); });
}

VirtualMouse::~VirtualMouse() {
    if (m_overlay) {
        delete m_overlay;
        m_overlay = nullptr;
    }
    delete m_timer;
    m_timer = nullptr;
    delete m_clock;
    m_clock = nullptr;
    delete m_mu;
    m_mu = nullptr;
}

bool VirtualMouse::IsEnabled() const {
    QMutexLocker lk(m_mu);
    return m_snap.enabled;
}

void VirtualMouse::EnsureOverlay() {
    if (m_overlay) return;
    m_overlay = new VirtualMouseOverlay(this);
    m_overlay->setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                              Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput |
                              Qt::NoDropShadowWindowHint);
    m_overlay->setAttribute(Qt::WA_TranslucentBackground, true);
    m_overlay->setAttribute(Qt::WA_NoSystemBackground, true);
    m_overlay->setAttribute(Qt::WA_ShowWithoutActivating, true);
    m_overlay->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_overlay->setAttribute(Qt::WA_QuitOnClose, false);
    m_overlay->setFocusPolicy(Qt::NoFocus);
    m_overlay->resize(kSize, kSize);
}

void VirtualMouse::ApplyNativeStyle() {
#ifdef _WIN32
    if (!m_overlay) return;
    HWND hwnd = reinterpret_cast<HWND>(static_cast<quintptr>(m_overlay->winId()));
    if (!hwnd) return;
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    ex |= WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
#endif
}

void VirtualMouse::UpdateGeometry() {
    if (!m_overlay) return;
    const int x = qRound(m_pos.x() - kHotX);
    const int y = qRound(m_pos.y() - kHotY);
    m_overlay->move(x, y);
    m_overlay->update();
}

double VirtualMouse::EaseInOutCubic(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t < 0.5 ? 4.0 * t * t * t : 1.0 - std::pow(-2.0 * t + 2.0, 3.0) / 2.0;
}

void VirtualMouse::StartTimer() {
    if (m_timer && !m_timer->isActive()) m_timer->start();
}

void VirtualMouse::Tick() {
    if (!m_enabled) {
        if (m_timer) m_timer->stop();
        return;
    }
    const qint64 now = m_clock ? m_clock->elapsed() : 0;
    bool keep = false;

    if (m_move.active) {
        const int dur = std::max(1, m_move.durationMs);
        const double raw = double(now - m_move.startMs) / double(dur);
        if (raw >= 1.0) {
            m_pos = m_move.to;
            m_move.active = false;
        } else {
            m_pos = BezierPoint(m_move.from, m_move.c1, m_move.c2, m_move.to,
                                EaseInOutCubic(raw));
            keep = true;
        }
    }
    if (m_clicking) {
        if (now - m_clickStartMs >= kClickRippleMs) m_clicking = false;
        else keep = true;
    }

    UpdateGeometry();
    RefreshSnapshot();
    if (!keep && !m_move.active && !m_clicking && m_timer) m_timer->stop();
}

void VirtualMouse::DrawOverlay(QPainter& p) const {
    const qint64 now = m_clock ? m_clock->elapsed() : 0;
    const bool clicking = m_clicking && (now - m_clickStartMs < kClickRippleMs);
    const bool pressed = clicking && (now - m_clickStartMs < kClickPressMs);

    /* 点击脉冲：先在指针热点周围扩散一圈半透明环，再画指针本体。 */
    if (clicking) {
        const double t = std::clamp(double(now - m_clickStartMs) / double(kClickRippleMs), 0.0, 1.0);
        const double e = 1.0 - (1.0 - t) * (1.0 - t);
        const double radius = 3.0 + 13.0 * e;
        QColor ring = (m_clickButton == QLatin1String("right"))
                          ? QColor(255, 176, 74) : QColor(64, 158, 255);
        const int alpha = qRound(235.0 * (1.0 - t));
        ring.setAlpha(alpha);
        p.setBrush(Qt::NoBrush);
        QPen pen(ring, 2.2);
        pen.setCapStyle(Qt::RoundCap);
        p.setPen(pen);
        p.drawEllipse(QPointF(kHotX, kHotY), radius, radius);
        QColor fill = ring;
        fill.setAlpha(qRound(alpha * 0.16));
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawEllipse(QPointF(kHotX, kHotY), radius * 0.82, radius * 0.82);
    }

    const qreal s = pressed ? 0.92 : 1.0;
    auto pt = [s](qreal x, qreal y) {
        return QPointF(kHotX + x * s, kHotY + y * s);
    };
    QPainterPath path;
    path.moveTo(pt(0.0, 0.0));
    path.lineTo(pt(0.0, 17.4));
    path.lineTo(pt(4.5, 13.9));
    path.lineTo(pt(7.5, 20.3));
    path.lineTo(pt(10.4, 19.0));
    path.lineTo(pt(7.4, 12.7));
    path.lineTo(pt(12.6, 12.7));
    path.closeSubpath();

    /* 轻微投影保证浅色/深色背景上都清晰。 */
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 72));
    p.drawPath(path.translated(1.2, 1.8));

    p.setBrush(pressed ? QColor(222, 232, 244) : QColor(255, 255, 255));
    QPen edge(QColor(22, 24, 28), 1.5);
    edge.setJoinStyle(Qt::MiterJoin);
    p.setPen(edge);
    p.drawPath(path);
}

void VirtualMouse::RefreshSnapshot() {
    Snapshot s;
    const qint64 now = m_clock ? m_clock->elapsed() : 0;
    s.enabled = m_enabled;
    s.moving = m_move.active;
    s.clicking = m_clicking && (now - m_clickStartMs < kClickRippleMs);
    s.pos = m_pos;
    s.from = m_move.from;
    s.to = m_move.to;
    s.c1 = m_move.c1;
    s.c2 = m_move.c2;
    s.durationMs = m_move.durationMs;
    s.button = m_clickButton;
    s.curve = QStringLiteral("bezier");
    if (m_move.active) {
        s.remainingMs = std::max<qint64>(0, qint64(m_move.durationMs) - (now - m_move.startMs));
    } else if (s.clicking) {
        s.remainingMs = std::max<qint64>(0, qint64(kClickRippleMs) - (now - m_clickStartMs));
    }

    const bool visible = m_enabled && m_overlay && !m_overlay->isHidden();
    s.visible = visible;
    if (visible && m_overlay) {
        qreal dpr = m_overlay->devicePixelRatioF();
        if (dpr < 0.5) dpr = 1.0;
        s.dpr = dpr;
        const int pw = std::max(1, qRound(kSize * dpr));
        const int ph = std::max(1, qRound(kSize * dpr));
        QImage img(pw, ph, QImage::Format_RGBA8888);
        img.fill(Qt::transparent);
        {
            QPainter p(&img);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.scale(double(pw) / double(kSize), double(ph) / double(kSize));
            DrawOverlay(p);
        }
        s.imageW = pw;
        s.imageH = ph;
        s.pixels.resize(pw * ph * 4);
        for (int y = 0; y < ph; ++y) {
            const uchar* row = img.constScanLine(y);
            std::memcpy(s.pixels.data() + qsizetype(y) * pw * 4, row,
                        size_t(pw) * 4);
        }

        const QPoint tl = m_overlay->mapToGlobal(QPoint(0, 0));
        s.logicalRect = QRectF(QPointF(tl), QSizeF(kSize, kSize));
#ifdef _WIN32
        HWND hwnd = reinterpret_cast<HWND>(static_cast<quintptr>(m_overlay->winId()));
        RECT rc{};
        if (hwnd && GetWindowRect(hwnd, &rc)) {
            s.pxRect = QRect(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top);
        } else {
            s.pxRect = QRect(qRound(tl.x() * dpr), qRound(tl.y() * dpr),
                             qRound(kSize * dpr), qRound(kSize * dpr));
        }
#else
        s.pxRect = QRect(qRound(tl.x() * dpr), qRound(tl.y() * dpr),
                         qRound(kSize * dpr), qRound(kSize * dpr));
#endif
    }

    QMutexLocker lk(m_mu);
    m_snap = std::move(s);
}

void VirtualMouse::PaintOntoPixmap(QPixmap* pm, const QWidget* target) {
    if (!m_enabled || !m_overlay || m_overlay->isHidden() || !pm || pm->isNull() || !target) return;
    const QPoint overlayGlobal = m_overlay->mapToGlobal(QPoint(0, 0));
    const QPoint targetGlobal = target->mapToGlobal(QPoint(0, 0));
    QPainter p(pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.translate(overlayGlobal - targetGlobal);
    DrawOverlay(p);
}

void VirtualMouse::EnableInternal(const QString& ownerId, bool hasX, double x, bool hasY, double y) {
    if (hasX && hasY) {
        m_pos = QPointF(x, y);
        m_hasPos = true;
        m_move.active = false;
        m_clicking = false;
    }
    if (!m_hasPos) {
        QPointF c(0.0, 0.0);
        if (const QScreen* scr = QGuiApplication::primaryScreen()) {
            const QRect g = scr->availableGeometry();
            c = QPointF(g.center().x(), g.center().y());
        }
        m_pos = c;
        m_hasPos = true;
    }
    m_enabled = true;
    if (!ownerId.isEmpty() || m_ownerId.isEmpty()) m_ownerId = ownerId;
    EnsureOverlay();
    m_overlay->resize(kSize, kSize);
    UpdateGeometry();
    m_overlay->show();
    ApplyNativeStyle();
    UpdateGeometry();
    RefreshSnapshot();
    if (m_move.active || m_clicking) StartTimer();
}

void VirtualMouse::DisableInternal() {
    m_enabled = false;
    m_move.active = false;
    m_clicking = false;
    m_ownerId.clear();
    if (m_timer) m_timer->stop();
    if (m_overlay) m_overlay->hide();
    RefreshSnapshot();
}

void VirtualMouse::ReleaseOwner(const QString& ownerId) {
    if (m_enabled && !ownerId.isEmpty() && m_ownerId == ownerId) DisableInternal();
}

void VirtualMouse::Shutdown() {
    if (m_timer) m_timer->stop();
    if (m_overlay) {
        m_overlay->hide();
        delete m_overlay;
        m_overlay = nullptr;
    }
    m_enabled = false;
    m_move.active = false;
    m_clicking = false;
    RefreshSnapshot();
}

QJsonObject VirtualMouse::StateJson(const Snapshot& s) const {
    QJsonObject o;
    o.insert(QStringLiteral("ok"), true);
    o.insert(QStringLiteral("开启"), s.enabled);
    o.insert(QStringLiteral("可见"), s.visible);
    o.insert(QStringLiteral("x"), qRound(s.pos.x() * 100.0) / 100.0);
    o.insert(QStringLiteral("y"), qRound(s.pos.y() * 100.0) / 100.0);
    o.insert(QStringLiteral("移动中"), s.moving);
    o.insert(QStringLiteral("点击中"), s.clicking);
    o.insert(QStringLiteral("剩余毫秒"), static_cast<double>(s.remainingMs));
    o.insert(QStringLiteral("时长毫秒"), s.durationMs);
    o.insert(QStringLiteral("曲线"), s.curve);
    o.insert(QStringLiteral("起点"), PtJson(s.from));
    o.insert(QStringLiteral("终点"), PtJson(s.to));
    o.insert(QStringLiteral("控制点"), QJsonArray{PtJson(s.c1), PtJson(s.c2)});
    if (!s.button.isEmpty()) o.insert(QStringLiteral("按钮"), s.button);
    o.insert(QStringLiteral("缩放比例"), s.dpr);
    return o;
}

QJsonObject VirtualMouse::HandleApi(const QJsonObject& reqIn, const QString& ownerId,
                                    bool onUiThread) {
    QString op = reqIn.value(QStringLiteral("op")).toString().trimmed().toLower();
    if (op.isEmpty()) op = reqIn.value(QStringLiteral("操作")).toString().trimmed().toLower();
    if (op == QStringLiteral("开启") || op == QStringLiteral("打开") ||
        op == QStringLiteral("显示") || op == QStringLiteral("show"))
        op = QStringLiteral("enable");
    else if (op == QStringLiteral("关闭") || op == QStringLiteral("隐藏") ||
             op == QStringLiteral("hide"))
        op = QStringLiteral("disable");
    else if (op == QStringLiteral("移动") || op == QStringLiteral("move") ||
             op == QStringLiteral("move_to"))
        op = QStringLiteral("move");
    else if (op == QStringLiteral("点击") || op == QStringLiteral("click"))
        op = QStringLiteral("click");
    else if (op == QStringLiteral("状态") || op == QStringLiteral("查询") ||
             op == QStringLiteral("get"))
        op = QStringLiteral("state");
    else if (op == QStringLiteral("snapshot") || op == QStringLiteral("快照"))
        op = QStringLiteral("snapshot");
    else if (op == QStringLiteral("enable")) op = QStringLiteral("enable");
    else if (op == QStringLiteral("disable")) op = QStringLiteral("disable");

    const bool readOnly = (op == QLatin1String("state") || op == QLatin1String("snapshot"));
    if (!readOnly && !onUiThread)
        return FailJson(QStringLiteral("ui.virtualMouse 的开启/关闭/移动/点击只能在 UI 线程调用"));

    if (op == QLatin1String("state")) {
        Snapshot s;
        {
            QMutexLocker lk(m_mu);
            s = m_snap;
        }
        QJsonObject o = StateJson(s);
        o.insert(QStringLiteral("等待毫秒"), 0);
        return o;
    }
    if (op == QLatin1String("snapshot")) {
        Snapshot s;
        {
            QMutexLocker lk(m_mu);
            s = m_snap;
        }
        QJsonObject o;
        o.insert(QStringLiteral("ok"), true);
        o.insert(QStringLiteral("可见"), s.visible);
        if (s.visible && !s.pixels.isEmpty() && s.imageW > 0 && s.imageH > 0) {
            o.insert(QStringLiteral("物理矩形"), QJsonArray{
                s.pxRect.x(), s.pxRect.y(), s.pxRect.width(), s.pxRect.height()});
            o.insert(QStringLiteral("逻辑矩形"), QJsonArray{
                qRound(s.logicalRect.x() * 100.0) / 100.0,
                qRound(s.logicalRect.y() * 100.0) / 100.0,
                qRound(s.logicalRect.width() * 100.0) / 100.0,
                qRound(s.logicalRect.height() * 100.0) / 100.0});
            o.insert(QStringLiteral("宽"), s.imageW);
            o.insert(QStringLiteral("高"), s.imageH);
            o.insert(QStringLiteral("缩放比例"), s.dpr);
            o.insert(QStringLiteral("格式"), QStringLiteral("rgba8888"));
            o.insert(QStringLiteral("像素"),
                     QString::fromLatin1(s.pixels.toBase64(QByteArray::Base64Encoding)));
        }
        return o;
    }

    if (op == QLatin1String("enable")) {
        const bool hx = HasNum(reqIn, "x");
        const bool hy = HasNum(reqIn, "y");
        EnableInternal(ownerId, hx && hy, NumOr(reqIn, "x", 0.0),
                       hx && hy, NumOr(reqIn, "y", 0.0));
        Snapshot s;
        {
            QMutexLocker lk(m_mu);
            s = m_snap;
        }
        QJsonObject o = StateJson(s);
        o.insert(QStringLiteral("等待毫秒"), 0);
        return o;
    }
    if (op == QLatin1String("disable")) {
        DisableInternal();
        Snapshot s;
        {
            QMutexLocker lk(m_mu);
            s = m_snap;
        }
        QJsonObject o = StateJson(s);
        o.insert(QStringLiteral("等待毫秒"), 0);
        return o;
    }
    if (op == QLatin1String("move")) {
        if (!HasNum(reqIn, "x") || !HasNum(reqIn, "y"))
            return FailJson(QStringLiteral("move 需要 x 与 y（全局屏幕逻辑像素）"));
        const double tx = NumOr(reqIn, "x", 0.0);
        const double ty = NumOr(reqIn, "y", 0.0);
        const bool hasFrom = HasNum(reqIn, "from_x") && HasNum(reqIn, "from_y");
        const double fx = NumOr(reqIn, "from_x", 0.0);
        const double fy = NumOr(reqIn, "from_y", 0.0);

        if (!m_enabled) EnableInternal(ownerId, hasFrom, fx, hasFrom, fy);
        if (hasFrom) {
            m_move.active = false;
            m_pos = QPointF(fx, fy);
            m_hasPos = true;
        }
        const QPointF p0 = m_pos;
        const QPointF p3(tx, ty);
        const double dx = p3.x() - p0.x();
        const double dy = p3.y() - p0.y();
        const double dist = std::hypot(dx, dy);

        int dur = 0;
        if (HasNum(reqIn, "duration_ms")) dur = qRound(NumOr(reqIn, "duration_ms", 0.0));
        else if (HasNum(reqIn, "时长毫秒")) dur = qRound(NumOr(reqIn, "时长毫秒", 0.0));
        else if (HasNum(reqIn, "时长")) dur = qRound(NumOr(reqIn, "时长", 0.0));
        else dur = (dist < 0.5) ? 0 : std::clamp(qRound(160.0 + dist * 0.55), 220, 900);
        dur = std::clamp(dur, 0, 4000);

        QPointF c1, c2;
        if (HasNum(reqIn, "cx1") && HasNum(reqIn, "cy1") &&
            HasNum(reqIn, "cx2") && HasNum(reqIn, "cy2")) {
            c1 = QPointF(NumOr(reqIn, "cx1", 0.0), NumOr(reqIn, "cy1", 0.0));
            c2 = QPointF(NumOr(reqIn, "cx2", 0.0), NumOr(reqIn, "cy2", 0.0));
        } else {
            const double sign = (m_moveSerial++ & 1) ? -1.0 : 1.0;
            double bend = 0.0;
            if (dist > 0.5) bend = std::min(110.0, std::max(20.0, dist * 0.18)) * sign;
            const double nx = dist > 0.5 ? -dy / dist : 0.0;
            const double ny = dist > 0.5 ? dx / dist : 0.0;
            c1 = QPointF(p0.x() + dx * 0.30 + nx * bend, p0.y() + dy * 0.30 + ny * bend);
            c2 = QPointF(p0.x() + dx * 0.68 + nx * bend * 0.55,
                         p0.y() + dy * 0.68 + ny * bend * 0.55);
        }

        m_move.from = p0;
        m_move.to = p3;
        m_move.c1 = c1;
        m_move.c2 = c2;
        m_move.durationMs = dur;
        m_clicking = false;
        if (dur > 0 && dist > 0.01) {
            m_move.startMs = m_clock ? m_clock->elapsed() : 0;
            m_move.active = true;
            StartTimer();
        } else {
            m_move.active = false;
            m_pos = p3;
        }
        UpdateGeometry();
        RefreshSnapshot();
        Snapshot s;
        {
            QMutexLocker lk(m_mu);
            s = m_snap;
        }
        QJsonObject o = StateJson(s);
        o.insert(QStringLiteral("等待毫秒"), m_move.active ? dur : 0);
        return o;
    }
    if (op == QLatin1String("click")) {
        const bool hasXY = HasNum(reqIn, "x") && HasNum(reqIn, "y");
        const double cx = NumOr(reqIn, "x", 0.0);
        const double cy = NumOr(reqIn, "y", 0.0);
        if (!m_enabled) EnableInternal(ownerId, hasXY, cx, hasXY, cy);
        if (hasXY) {
            m_move.active = false;
            m_pos = QPointF(cx, cy);
            m_hasPos = true;
        }
        QString button = reqIn.value(QStringLiteral("button")).toString().trimmed().toLower();
        if (button == QStringLiteral("右") || button == QStringLiteral("right")) button = QStringLiteral("right");
        else button = QStringLiteral("left");
        m_clickButton = button;
        m_clicking = true;
        m_clickStartMs = m_clock ? m_clock->elapsed() : 0;
        StartTimer();
        UpdateGeometry();
        RefreshSnapshot();
        Snapshot s;
        {
            QMutexLocker lk(m_mu);
            s = m_snap;
        }
        QJsonObject o = StateJson(s);
        o.insert(QStringLiteral("等待毫秒"), kClickRippleMs);
        return o;
    }

    return FailJson(QStringLiteral("不认识的虚拟鼠标操作: %1（可用: enable/disable/move/click/state/snapshot）")
                        .arg(op));
}

} // namespace xjs