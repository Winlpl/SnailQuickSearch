#pragma once
/*
 * xjs_lightbox.h — 图片灯箱的显示状态与绘制
 *
 * 【边界】本类只管“灯箱怎么画、命中哪块、鼠标手势落在哪”：
 *   图像缩放/平移、工具条几何、悬停与按下态、预缩缓存。
 *   预览数据、显示向（旋转）与窗口重绘仍归 XjsHostWindow；
 *   本类不读引擎、不读配置、不碰窗口生命周期。
 */
#include <QImage>
#include <QPointF>
#include <QRectF>

class QPainter;

namespace xjs {

struct Skin;

class XjsLightbox {
public:
    /* 打开：先用调用方给的图立即显示（通常是面板预缩图）；原图由 ReplaceImage 异步替换。 */
    bool Open(const QImage& image, int rotation);
    /* 原图异步解码完成：替换图像，保留当前适应/缩放/旋转/平移态，不重开灯箱。 */
    bool ReplaceImage(const QImage& image);
    void Close();
    bool Active() const { return m_lightbox; }

    int Hit(const QPointF& pt) const;
    /* 返回旋转增量：10 = -1，11 = +1，其余为 0。宿主据此同步预览面板。 */
    int Run(int cmd);
    void SetRotation(int rotation) { m_lbRot = rotation; }

    void Paint(QPainter& p, qreal uiZoom, qreal widthDip, qreal heightDip, const Skin& skin);
    int HoverAt(const QPointF& pt, bool* changed);
    void Zoom(bool in);

    /* 返回是否消费本次按下；closeRequested = 点在工具条与图面之外。 */
    bool Press(const QPointF& pt, bool* closeRequested);
    /* 返回是否消费本次松开；cmd = 仍命中的工具条命令，closeRequested = 拖动手势视为点击关闭。 */
    bool Release(const QPointF& pt, int* cmd, bool* closeRequested);
    void Drag(const QPointF& pt);

    /* 松开丢失（失焦 / 弹层抢走）后手势已死：清平移拖动与工具条按下态；返回是否真有挂起态。
       不收口 = 图面跟着指针走，且下一次工具条松开会被旧拖动当成"点击关闭"吞掉。 */
    bool CancelGesture() {
        const bool had = m_lbDragging || m_lbPress != 0;
        m_lbDragging = false;
        m_lbPress = 0;
        return had;
    }

    bool Dragging() const { return m_lbDragging; }
    bool Pannable() const { return m_lbPannable; }
    QRectF ImageRect() const { return m_lbImgRect; }
    /* 原图异步请求代号：只随灯箱保存，完成回调按它丢弃旧结果。 */
    void SetFullRequest(quint64 key) { m_lbFullSeq = key; }
    quint64 FullRequest() const { return m_lbFullSeq; }

private:
    bool    m_lightbox = false;
    QImage  m_lbImg;
    qreal   m_lbScale = 1;
    bool    m_lbFit = true;
    int     m_lbRot = 0;
    QPointF m_lbPan;
    bool    m_lbDragging = false;
    QPointF m_lbDragFrom;
    QRectF  m_lbRotL, m_lbRotR, m_lbOne, m_lbFitR, m_lbImgRect;
    bool    m_lbPannable = false;
    int     m_lbHover = 0;
    int     m_lbPress = 0;
    QImage  m_lbScaled;          /* 按当前显示向/缩放预缩的贴图（拖动不再每帧重缩） */
    int     m_lbScaledRot = -1;
    int     m_lbScaledW = 0;
    int     m_lbScaledH = 0;
    qreal   m_lbScaledScale = 0;
    quint64 m_lbFullSeq = 0;     /* 原图异步请求代号（旧结果按它丢弃） */
};

} // namespace xjs
