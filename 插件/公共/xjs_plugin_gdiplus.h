/*
 * xjs_plugin_gdiplus.h — 窗口型插件公共绘制垫片（GDI+ 名称 → QPainter）
 *
 * 只服务"从 Windows 版复制过来改"的自绘插件：源码里 Graphics/Pen/Brush/Font/StringFormat/
 * GraphicsPath/LinearGradientBrush 的调用面基本不动，底层落到 QPainter。
 * 坐标 = Qt 逻辑像素（与 xjs_plugin_window.h 的消息坐标同一套）。
 *
 * 不支持的东西（源码里也只在 DrawFrame 双缓冲用过）：
 *   Gdiplus::Bitmap / Graphics::DrawImage —— Qt 的 QWidget 自带双缓冲，整帧直接画。
 */
#pragma once

#include "xjs_plugin_window.h"

#include <QColor>
#include <QFont>
#include <QFontMetricsF>
#include <QGradient>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QRegion>
#include <QString>
#include <QTextLayout>
#include <QTextOption>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace Gdiplus {

typedef float REAL;
typedef int INT;
typedef unsigned char BYTE;
typedef int GraphicsState;

static const int Ok = 0;
static const int FontStyleRegular = 0;
static const int FontStyleBold = 1;
static const int FontStyleItalic = 2;
enum Unit { UnitWorld, UnitDisplay, UnitPixel, UnitPoint, UnitInch, UnitDocument, UnitMillimeter };

const int SmoothingModeAntiAlias = 4;
enum DashStyle { DashStyleSolid = 0, DashStyleDash = 1, DashStyleDot = 2, DashStyleDashDot = 3,
                 DashStyleDashDotDot = 4, DashStyleCustom = 5 };
const int TextRenderingHintClearTypeGridFit = 4;
const int PixelOffsetModeHalf = 4;

const int LineCapRound = 2;
const int LineJoinRound = 2;

const int StringAlignmentNear = 0;
const int StringAlignmentCenter = 1;
const int StringAlignmentFar = 2;

const int StringTrimmingNone = 0;
const int StringTrimmingCharacter = 1;
const int StringTrimmingWord = 2;
const int StringTrimmingEllipsisCharacter = 3;
const int StringTrimmingEllipsisWord = 4;
const int StringTrimmingEllipsisPath = 5;

const unsigned StringFormatFlagsDirectionRightToLeft = 0x00000001;
const unsigned StringFormatFlagsDirectionVertical = 0x00000002;
const unsigned StringFormatFlagsNoFitBlackBox = 0x00000004;
const unsigned StringFormatFlagsDisplayFormatControl = 0x00000020;
const unsigned StringFormatFlagsNoFontFallback = 0x00000400;
const unsigned StringFormatFlagsMeasureTrailingSpaces = 0x00000800;
const unsigned StringFormatFlagsNoWrap = 0x00001000;
const unsigned StringFormatFlagsLineLimit = 0x00002000;
const unsigned StringFormatFlagsNoClip = 0x00004000;

const int PixelFormat32bppPARGB = 0x000E200B;

/* 全局 UI 字体（插件从宿主 skin 的 "font" 字段同步；Linux 上不要硬写雅黑） */
inline QString& UiFontFamily()
{
    static QString s_family;
    if (s_family.isEmpty()) {
        s_family = QFont().family();
    }
    return s_family;
}
inline void SetUiFontFamily(const QString& family)
{
    if (!family.isEmpty()) UiFontFamily() = family;
}

struct PointF {
    REAL X = 0;
    REAL Y = 0;
    PointF() = default;
    PointF(REAL x, REAL y) : X(x), Y(y) {}
};

struct RectF {
    REAL X = 0;
    REAL Y = 0;
    REAL Width = 0;
    REAL Height = 0;
    RectF() = default;
    RectF(REAL x, REAL y, REAL w, REAL h) : X(x), Y(y), Width(w), Height(h) {}
    REAL GetLeft() const { return X; }
    REAL GetTop() const { return Y; }
    REAL GetRight() const { return X + Width; }
    REAL GetBottom() const { return Y + Height; }
    QRectF ToQRectF() const { return QRectF(X, Y, Width, Height); }
};

inline RectF ToRectF(const QRectF& r)
{
    return RectF(REAL(r.x()), REAL(r.y()), REAL(r.width()), REAL(r.height()));
}

struct Color {
    BYTE A = 255, R = 0, G = 0, B = 0;
    Color() = default;
    Color(BYTE a, BYTE r, BYTE g, BYTE b) : A(a), R(r), G(g), B(b) {}
    Color(BYTE r, BYTE g, BYTE b) : A(255), R(r), G(g), B(b) {}
    QColor Qc() const { return QColor(int(R), int(G), int(B), int(A)); }
    BYTE GetR() const { return R; }
    BYTE GetG() const { return G; }
    BYTE GetB() const { return B; }
    BYTE GetA() const { return A; }
};

struct Matrix {
    QTransform t;
    void RotateAt(REAL angle, const PointF& center)
    {
        t.translate(center.X, center.Y);
        t.rotate(angle);
        t.translate(-center.X, -center.Y);
    }
    void Reset() { t.reset(); }
};

class Font {
public:
    Font() : m_px(12.0f), m_style(0) {}
    Font(const wchar_t*, REAL px, INT style, Unit) : m_px(px), m_style(style) {}
    REAL GetSize() const { return m_px; }
    bool Bold() const { return (m_style & FontStyleBold) != 0; }
    QFont::Weight Weight() const { return Bold() ? QFont::DemiBold : QFont::Normal; }
    float PixelSize() const { return m_px; }
    QFont Make() const
    {
        QFont f(UiFontFamily());
        f.setPixelSize(std::max(1, int(std::lround(m_px))));
        f.setWeight(Weight());
        f.setStyle((m_style & FontStyleItalic) ? QFont::StyleItalic : QFont::StyleNormal);
        return f;
    }
    QFontMetricsF Metrics() const { return QFontMetricsF(Make()); }
private:
    REAL m_px;
    INT m_style;
};

struct StringFormat {
    unsigned flags = 0;
    INT alignment = StringAlignmentNear;
    INT lineAlignment = StringAlignmentNear;
    INT trimming = StringTrimmingNone;
    void SetFormatFlags(unsigned f) { flags = f; }
    unsigned GetFormatFlags() const { return flags; }
    void SetAlignment(INT a) { alignment = a; }
    void SetLineAlignment(INT a) { lineAlignment = a; }
    void SetTrimming(INT t) { trimming = t; }
    INT GetTrimming() const { return trimming; }
    static StringFormat GenericTypographic() { return StringFormat(); }
};

class Brush {
public:
    virtual ~Brush() = default;
    virtual QBrush Make() const = 0;
};

class SolidBrush : public Brush {
public:
    explicit SolidBrush(const Color& c) : m_color(c) {}
    void SetColor(const Color& c) { m_color = c; }
    Color GetColor() const { return m_color; }
    QBrush Make() const override { return QBrush(m_color.Qc()); }
private:
    Color m_color;
};

class LinearGradientBrush : public Brush {
public:
    LinearGradientBrush(const RectF& rc, const Color& c1, const Color& c2, REAL angle)
        : m_rect(rc), m_c1(c1), m_c2(c2), m_angle(angle) {}
    LinearGradientBrush(const PointF& p1, const PointF& p2, const Color& c1, const Color& c2)
        : m_rect(RectF(std::min(p1.X, p2.X), std::min(p1.Y, p2.Y),
                       std::abs(p2.X - p1.X), std::abs(p2.Y - p1.Y))),
          m_c1(c1), m_c2(c2), m_angle(0.0f)
    {
        m_p1 = p1;
        m_p2 = p2;
        m_explicit = true;
    }
    QBrush Make() const override
    {
        QLinearGradient lg;
        if (m_explicit) {
            lg.setStart(m_p1.X, m_p1.Y);
            lg.setFinalStop(m_p2.X, m_p2.Y);
        } else {
            const REAL rad = m_angle * 3.1415926f / 180.0f;
            const REAL cx = m_rect.X + m_rect.Width / 2;
            const REAL cy = m_rect.Y + m_rect.Height / 2;
            const REAL d = std::sqrt(m_rect.Width * m_rect.Width + m_rect.Height * m_rect.Height) / 2;
            lg.setStart(cx - std::cos(rad) * d, cy - std::sin(rad) * d);
            lg.setFinalStop(cx + std::cos(rad) * d, cy + std::sin(rad) * d);
        }
        lg.setColorAt(0.0, m_c1.Qc());
        lg.setColorAt(1.0, m_c2.Qc());
        return QBrush(lg);
    }
private:
    RectF m_rect;
    Color m_c1, m_c2;
    REAL m_angle = 0;
    PointF m_p1, m_p2;
    bool m_explicit = false;
};

class Pen {
public:
    Pen(const Color& c, REAL width) : m_color(c), m_width(width) {}
    void SetColor(const Color& c) { m_color = c; }
    Color GetColor() const { return m_color; }
    void SetWidth(REAL w) { m_width = w; }
    REAL GetWidth() const { return m_width; }
    void SetStartCap(INT) {}
    void SetEndCap(INT) {}
    void SetLineJoin(INT) {}
    void SetDashStyle(INT style) { m_dash = style; }
    QPen Make() const
    {
        QPen p(m_color.Qc());
        p.setWidthF(std::max(0.1, double(m_width)));
        p.setCapStyle(Qt::RoundCap);
        p.setJoinStyle(Qt::RoundJoin);
        if (m_dash == DashStyleDash || m_dash == DashStyleDashDot || m_dash == DashStyleDashDotDot)
            p.setStyle(Qt::DashLine);
        else if (m_dash == DashStyleDot)
            p.setStyle(Qt::DotLine);
        return p;
    }
private:
    Color m_color;
    REAL m_width = 1.0f;
    INT m_dash = DashStyleSolid;
};

class GraphicsPath {
public:
    QPainterPath path;
    void AddRectangle(const RectF& rc) { path.addRect(rc.ToQRectF()); }
    void AddArc(REAL x, REAL y, REAL w, REAL h, REAL start, REAL sweep)
    {
        /* GDI+ 正角度顺时针; QPainter 正角度逆时针。
           QPainterPath 的空路径当前点是 (0,0)，直接 arcTo 会先补一条 (0,0)→弧起点的线
           （圆角矩形因此多出跨越整窗的斜线/三角）。首个弧必须先 arcMoveTo 落点。 */
        QRectF qr(x, y, w, h);
        const double qs = -double(start);
        if (path.elementCount() == 0) path.arcMoveTo(qr, qs);
        path.arcTo(qr, qs, -double(sweep));
    }
    void AddLine(REAL x1, REAL y1, REAL x2, REAL y2)
    {
        if (path.elementCount() == 0) path.moveTo(x1, y1);
        path.lineTo(x2, y2);
    }
    void AddLine(const PointF& a, const PointF& b) { AddLine(a.X, a.Y, b.X, b.Y); }
    void AddLines(const PointF* pts, INT n)
    {
        if (!pts || n <= 0) return;
        path.moveTo(pts[0].X, pts[0].Y);
        for (int i = 1; i < n; ++i) path.lineTo(pts[i].X, pts[i].Y);
    }
    void AddEllipse(const RectF& rc) { path.addEllipse(rc.ToQRectF()); }
    void CloseFigure() { path.closeSubpath(); }
    void Transform(const Matrix* m)
    {
        if (m) path = m->t.map(path);
    }
};

enum CombineMode { CombineModeReplace = 0, CombineModeIntersect = 1 };

class Region {
public:
    QRegion r;
    Region() = default;
    explicit Region(const RectF& rc) : r(rc.ToQRectF().toRect()) {}
    explicit Region(const QRect& rc) : r(rc) {}
    void Intersect(const RectF& rc) { r = r.intersected(rc.ToQRectF().toRect()); }
    void Intersect(const Region& o) { r = r.intersected(o.r); }
};

class Graphics {
public:
    explicit Graphics(void* h) : m_hwnd(h) {}
    explicit Graphics(QPainter* p) : m_p(p) {}
    explicit Graphics(QPainter& p) : m_p(&p) {}

    QPainter* Painter() const { return m_p; }

    void SetSmoothingMode(int) {}
    void SetTextRenderingHint(int) {}
    void SetPixelOffsetMode(int) {}

    void SetClip(const RectF& rc, INT combine = CombineModeReplace)
    {
        if (!m_p) return;
        m_p->setClipRect(rc.ToQRectF(), combine == CombineModeIntersect ? Qt::IntersectClip : Qt::ReplaceClip);
    }
    void GetClip(Region* out) const
    {
        if (m_p && out) out->r = m_p->clipRegion();
    }
    void SetClip(const Region* region, INT combine = CombineModeReplace)
    {
        if (!m_p || !region) return;
        m_p->setClipRegion(combine == CombineModeIntersect
                               ? m_p->clipRegion().intersected(region->r)
                               : region->r);
    }

    GraphicsState Save()
    {
        if (m_p) m_p->save();
        return 0;
    }
    void Restore(GraphicsState)
    {
        if (m_p) m_p->restore();
    }

    void FillRectangle(Brush* br, const RectF& rc)
    {
        if (!m_p || !br) return;
        m_p->fillRect(rc.ToQRectF(), br->Make());
    }
    void FillRectangle(Brush* br, REAL x, REAL y, REAL w, REAL h)
    {
        FillRectangle(br, RectF(x, y, w, h));
    }
    void DrawRectangle(Pen* pen, const RectF& rc)
    {
        if (!m_p || !pen) return;
        m_p->setPen(pen->Make());
        m_p->setBrush(Qt::NoBrush);
        m_p->drawRect(rc.ToQRectF());
    }
    void DrawLine(Pen* pen, const PointF& a, const PointF& b)
    {
        if (!m_p || !pen) return;
        m_p->setPen(pen->Make());
        m_p->drawLine(QPointF(a.X, a.Y), QPointF(b.X, b.Y));
    }
    void DrawLine(Pen* pen, REAL x1, REAL y1, REAL x2, REAL y2)
    {
        DrawLine(pen, PointF(x1, y1), PointF(x2, y2));
    }
    void DrawLines(Pen* pen, const PointF* pts, INT n)
    {
        if (!m_p || !pen || !pts || n < 2) return;
        QPolygonF poly;
        for (int i = 0; i < n; ++i) poly << QPointF(pts[i].X, pts[i].Y);
        m_p->setPen(pen->Make());
        m_p->drawPolyline(poly);
    }
    void DrawArc(Pen* pen, const RectF& rc, REAL start, REAL sweep)
    {
        DrawArc(pen, rc.X, rc.Y, rc.Width, rc.Height, start, sweep);
    }
    void DrawArc(Pen* pen, REAL x, REAL y, REAL w, REAL h, REAL start, REAL sweep)
    {
        if (!m_p || !pen) return;
        m_p->setPen(pen->Make());
        m_p->setBrush(Qt::NoBrush);
        m_p->drawArc(QRectF(x, y, w, h), int(std::lround(-double(start) * 16.0)),
                     int(std::lround(-double(sweep) * 16.0)));
    }
    void DrawEllipse(Pen* pen, const RectF& rc)
    {
        if (!m_p || !pen) return;
        m_p->setPen(pen->Make());
        m_p->setBrush(Qt::NoBrush);
        m_p->drawEllipse(rc.ToQRectF());
    }
    void FillEllipse(Brush* br, const RectF& rc)
    {
        if (!m_p || !br) return;
        m_p->setPen(Qt::NoPen);
        m_p->setBrush(br->Make());
        m_p->drawEllipse(rc.ToQRectF());
    }
    void FillEllipse(Brush* br, REAL x, REAL y, REAL w, REAL h)
    {
        FillEllipse(br, RectF(x, y, w, h));
    }
    void DrawPolygon(Pen* pen, const PointF* pts, INT n)
    {
        if (!m_p || !pen || !pts || n < 2) return;
        QPolygonF poly;
        for (int i = 0; i < n; ++i) poly << QPointF(pts[i].X, pts[i].Y);
        m_p->setPen(pen->Make());
        m_p->setBrush(Qt::NoBrush);
        m_p->drawPolygon(poly);
    }
    void FillPolygon(Brush* br, const PointF* pts, INT n)
    {
        if (!m_p || !br || !pts || n < 2) return;
        QPolygonF poly;
        for (int i = 0; i < n; ++i) poly << QPointF(pts[i].X, pts[i].Y);
        m_p->setPen(Qt::NoPen);
        m_p->setBrush(br->Make());
        m_p->drawPolygon(poly);
    }
    void DrawPath(Pen* pen, GraphicsPath* path)
    {
        if (!m_p || !pen || !path) return;
        m_p->setPen(pen->Make());
        m_p->setBrush(Qt::NoBrush);
        m_p->drawPath(path->path);
    }
    void FillPath(Brush* br, GraphicsPath* path)
    {
        if (!m_p || !br || !path) return;
        m_p->setPen(Qt::NoPen);
        m_p->setBrush(br->Make());
        m_p->drawPath(path->path);
    }

    void MeasureString(const wchar_t* text, INT len, Font* font, const RectF& layout,
                       const StringFormat* fmt, RectF* out)
    {
        if (!out) return;
        out->X = 0;
        out->Y = 0;
        out->Width = 0;
        out->Height = 0;
        if (!text || len <= 0 || !font) return;
        const QString s = QString::fromStdWString(std::wstring(text, size_t(len)));
        const QFontMetricsF fm(font->Make());
        const REAL layoutW = layout.Width > 0 ? layout.Width : 10000.0f;
        if (fmt && (fmt->flags & StringFormatFlagsNoWrap)) {
            out->Width = REAL(fm.horizontalAdvance(s));
            out->Height = REAL(fm.height());
            return;
        }
        QTextLayout layoutText(s, font->Make());
        QTextOption opt;
        opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        layoutText.setTextOption(opt);
        layoutText.beginLayout();
        REAL totalH = 0;
        REAL maxW = 0;
        while (true) {
            QTextLine line = layoutText.createLine();
            if (!line.isValid()) break;
            line.setLineWidth(layoutW);
            line.setPosition(QPointF(0, totalH));
            maxW = std::max(maxW, REAL(line.naturalTextWidth()));
            totalH += REAL(line.height());
        }
        layoutText.endLayout();
        out->Width = std::min(layoutW, maxW);
        out->Height = totalH > 0 ? totalH : REAL(fm.height());
    }

    void MeasureString(const wchar_t* text, INT len, Font* font, const PointF& origin,
                       const StringFormat* fmt, RectF* out)
    {
        MeasureString(text, len, font, RectF(origin.X, origin.Y, 100000.0f, 100000.0f), fmt, out);
        if (out) { out->X = origin.X; out->Y = origin.Y; }
    }

    void DrawString(const wchar_t* text, INT len, Font* font, const RectF& layout,
                    const StringFormat* fmt, Brush* br)
    {
        if (!m_p || !text || len <= 0 || !font || !br) return;
        const QString s = QString::fromStdWString(std::wstring(text, size_t(len)));
        const QFontMetricsF fm(font->Make());
        const QRectF box = layout.ToQRectF();
        const int align = fmt ? fmt->alignment : StringAlignmentNear;
        const int valign = fmt ? fmt->lineAlignment : StringAlignmentNear;
        const bool noWrap = !fmt || (fmt->flags & StringFormatFlagsNoWrap);
        const bool ellipsis = fmt && (fmt->trimming == StringTrimmingEllipsisWord ||
                                  fmt->trimming == StringTrimmingEllipsisCharacter ||
                                  fmt->trimming == StringTrimmingEllipsisPath);
        m_p->setPen(QPen(br->Make().color()));
        if (noWrap) {
            // 单行分支必须把本调用声明的字体交给 painter：否则量宽走 font->Make()、
            // 绘制走 painter 残留的默认字体，两者字宽不一致，elidedText 认为放得下、
            // 实际画出去更宽，尾部被裁（多行分支用 QTextLayout(font->Make()) 不受影响）。
            m_p->setFont(font->Make());
            QString draw = s;
            // 省略宽必须向上取整：调用方常把框宽直接设成 MeasureString 的返回值，
            // 该值是浮点advance，int() 向下取整后必然小于串宽，于是"刚好放得下"的文本
            // 也被判为放不下、多吃一个省略号（空间地图瓦片标题条的 "…" 就是这么来的）。
            if (ellipsis) draw = fm.elidedText(s, Qt::ElideRight, int(std::ceil(box.width())));
            const REAL tw = REAL(fm.horizontalAdvance(draw));
            REAL x = REAL(box.x());
            if (align == StringAlignmentCenter) x = REAL(box.center().x()) - tw / 2;
            else if (align == StringAlignmentFar) x = REAL(box.right()) - tw;
            REAL y = REAL(box.y());
            if (valign == StringAlignmentCenter) y = REAL(box.center().y()) - REAL(fm.height()) / 2;
            else if (valign == StringAlignmentFar) y = REAL(box.bottom()) - REAL(fm.height());
            m_p->drawText(QPointF(x, y + fm.ascent()), draw);
            return;
        }
        QTextLayout lt(s, font->Make());
        QTextOption opt;
        opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        if (align == StringAlignmentCenter) opt.setAlignment(Qt::AlignHCenter);
        else if (align == StringAlignmentFar) opt.setAlignment(Qt::AlignRight);
        lt.setTextOption(opt);
        lt.beginLayout();
        REAL totalH = 0;
        while (true) {
            QTextLine line = lt.createLine();
            if (!line.isValid()) break;
            line.setLineWidth(box.width());
            line.setPosition(QPointF(0, totalH));
            totalH += REAL(line.height());
        }
        lt.endLayout();
        REAL y = REAL(box.y());
        if (valign == StringAlignmentCenter) y = REAL(box.center().y()) - totalH / 2;
        else if (valign == StringAlignmentFar) y = REAL(box.bottom()) - totalH;
        QColor c = br->Make().color();
        m_p->setPen(QPen(c));
        lt.draw(m_p, QPointF(box.x(), y));
    }

    void DrawString(const wchar_t* text, INT len, Font* font, const PointF& origin,
                    const StringFormat* fmt, Brush* br)
    {
        DrawString(text, len, font, RectF(origin.X, origin.Y, 100000.0f, 100000.0f), fmt, br);
    }

private:
    void* m_hwnd = nullptr;
    QPainter* m_p = nullptr;
};

}   // namespace Gdiplus
