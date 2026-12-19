#pragma once
/*
 * xjs_search_list_feedback_state.h — 列表指针反馈
 *
 * 当前悬停行 / 行悬停拖尾 / 框选橡皮筋。配置开关（rowHover / rowHoverFade）仍由窗口判断：
 * 关掉残影时不录拖尾，本类只持有状态与衰减模型。
 */
#include <QRectF>
#include <QtGlobal>

#include "xjs_tick_anim.h"

namespace xjs {

class SearchListFeedbackState {
public:
    int  HoverRow() const { return m_hoverRow; }
    void SetHoverRow(int row) { m_hoverRow = row; }
    void ResetHoverRow() { m_hoverRow = -1; }

    void RecordLeft(int row, qint64 nowMs) { m_hoverFade.RecordLeft(row, nowMs); }

    /* 当前悬停行恒满亮；其它行读拖尾衰减值。调用方负责 rowHover / rowHoverFade 开关判断。 */
    qreal HoverAlpha(int row, qint64 nowMs) const {
        if (row == m_hoverRow) return 1.0;
        return m_hoverFade.AlphaOf(row, nowMs);
    }

    bool Tick(qint64 nowMs) { return m_hoverFade.Tick(nowMs); }

    QRectF MarqueeRect() const { return m_marqueeRect; }
    bool   MarqueeMoved() const { return m_marqueeMoved; }
    void   SetMarqueeRect(const QRectF& rect, bool moved) {
        m_marqueeRect = rect;
        m_marqueeMoved = moved;
    }

private:
    int     m_hoverRow = -1;
    HoverFadeModel m_hoverFade;
    QRectF  m_marqueeRect;
    bool    m_marqueeMoved = false;
};

} // namespace xjs
