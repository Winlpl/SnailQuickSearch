#pragma once
/*
 * xjs_preview_scrollbar_track.h — 预览面板滚动条轨道连发状态
 *
 * 【为什么单独成类】预览条与列表条各有一套方向/按下点/按住标志/预览目标 key；
 *   两套不能共用状态，但都只是“按下记态、定时器到点检查、停表清态”。
 *   收进来后宿主只保留 QTimer 与预览翻页调用。
 *
 * 【边界】不取系统时间、不调搜索窗、不碰 QTimer、不重绘；key 比对与翻页仍由宿主执行。
 */
#include <QPointF>
#include <QtGlobal>

namespace xjs {

class PreviewScrollbarTrack {
public:
    void Begin(int dir, const QPointF& pt, quint64 key);

    bool    Active() const { return m_dir != 0; }
    bool    Held() const { return m_held; }
    int     Dir() const { return m_dir; }
    QPointF Pt() const { return m_pt; }
    quint64 Key() const { return m_key; }

    void Stop();   /* 清 held/key/dir，保留 pt（与现实现一致） */

private:
    int     m_dir = 0;
    QPointF m_pt;
    bool    m_held = false;
    quint64 m_key = 0;
};

}   // namespace xjs
