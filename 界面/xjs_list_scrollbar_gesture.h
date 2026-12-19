#pragma once
/*
 * xjs_list_scrollbar_gesture.h — 列表滚动条的按下/拖动/轨道连发状态
 *
 * 【为什么单独成类】横向/纵向两条滚动条的“thumb 拖动 / 轨道空白连发”共用一套
 *   抓取偏移与轨道方向；原来七个字段散在宿主里，按下、移动、定时器、松开四处
 *   都要各自判一遍。收进来后宿主只做几何换算与翻页。
 *
 * 【边界】不取几何、不翻页、不碰 QTimer、不重绘；几何命中、页宽、hover 与
 *   拖动态、定时器启停仍由宿主执行。
 */
#include <QPointF>
#include <QtGlobal>

namespace xjs {

class ListScrollbarGesture {
public:
    enum class Axis { None, Horizontal, Vertical };
    enum class PressAction { None, DragH, DragV, TrackH, TrackV };

    /* 命中结果由宿主按现有顺序算好：横轨带 kScrollHitTol 外扩，纵轨不外扩。 */
    struct PressInput {
        bool    hTrackHit = false;
        bool    hThumbHit = false;
        qreal   hGrabX = 0;
        int     hDir = 0;

        bool    vTrackHit = false;
        bool    vThumbHit = false;
        qreal   vGrabY = 0;
        int     vDir = 0;

        QPointF pt;
    };

    /* 横向优先；thumb 起拖，空白起连发。 */
    PressAction Press(const PressInput& in);

    bool  DragH() const { return m_dragH; }
    bool  DragV() const { return m_dragV; }
    Axis  DragAxis() const;
    qreal GrabX() const { return m_grabX; }
    qreal GrabY() const { return m_grabY; }

    bool    TrackActive() const { return m_trackDir != 0; }
    Axis    TrackAxis() const { return m_trackAxis; }
    int     TrackDir() const { return m_trackDir; }
    QPointF TrackPt() const { return m_trackPt; }

    bool Active() const { return m_dragH || m_dragV || TrackActive(); }

    void StopTrack();   /* 只清轨道态；QTimer 仍由宿主 stop */
    bool Release();     /* 清 drag+track；返回释放前是否有 thumb 拖动 */

private:
    bool    m_dragH = false;
    bool    m_dragV = false;
    qreal   m_grabX = 0;
    qreal   m_grabY = 0;
    int     m_trackDir = 0;
    Axis    m_trackAxis = Axis::None;
    QPointF m_trackPt;
};

/* 分类栏底部横向 thumb 拖动：只有“在拖 + 抓取偏移”两态，无轨道连发。 */
class FilterScrollDrag {
public:
    void Begin(qreal grabX);   /* thumb 内按下：记抓取偏移 */
    bool Active() const { return m_active; }
    qreal GrabX() const { return m_grabX; }
    bool End();                /* 返回释放前是否在拖；同时清态 */

private:
    bool  m_active = false;
    qreal m_grabX = 0;
};

}   // namespace xjs
