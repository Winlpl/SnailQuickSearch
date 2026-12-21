#pragma once
/*
 * xjs_list_gesture_controller.h — 列表按下/拖出/框选手势态
 *
 * 【边界】只保存“按下行待定、拖出武装、框选起点/是否过阈值”这些值；
 * 选谁、开谁、拖出、停止自动滚动、重绘全部由宿主执行。
 * 不碰 QWidget/QPainter/引擎/配置，也不持有定时器。
 */
#include <QPointF>
#include <QtGlobal>

namespace xjs {

class ListGestureController {
public:
    enum class PressAction {
        None,            /* 聚合组行：只武装框选，折叠留给宿主 */
        ClearSelection,  /* 空白按下 */
        ToggleRow,       /* Ctrl */
        RangeToRow,      /* Shift */
        ArmDrag,         /* 已选行按下 */
        PendRow          /* 未选行按下 */
    };
    struct PressInput {
        int row = -1;
        int fileId = -1;
        bool ctrl = false;
        bool shift = false;
        bool selected = false;
        bool groupRow = false;      /* 聚合组行：不设 rowPend/drag */
        QPointF pt;                 /* 内容坐标 */
        double startContentY = 0;   /* pt.y - list.top + scrollTop */
    };
    struct MoveResult {
        enum class Action { None, Consume, DragOut, MarqueeTrack, MarqueeCancel };
        Action action = Action::None;
    };
    struct RowRelease {
        bool hadGesture = false;
        int pendingRow = -1;
        int pendingId = -1;
        bool marqueeMoved = false;
    };

    PressAction Press(const PressInput& in);
    MoveResult Move(const QPointF& pt, bool leftDown, double listTop, double scrollTop);
    /* 读并复位 drag/rowPend/marqueeOn；moved 保留到下一次 Press（慢速二击/单击打开/组行要读）。 */
    RowRelease TakeRowGesture();
    /* 框选松开/取消：只复位 marqueeOn，moved 同样保留到下一次 Press。 */
    void EndMarquee();
    /* 松开丢失（失焦 / 弹层抢走 / 窗口收起）后手势已死：清 drag/rowPend/marqueeOn；
       moved 按同口径留到下一次 Press 复位。不结账、不返回任何动作。 */
    void Cancel();

    bool MarqueeOn() const { return m_marqueeOn; }
    bool MarqueeMoved() const { return m_marqueeMoved; }
    QPointF MarqueeStartPt() const { return m_marqueeStartPt; }
    double MarqueeStartY() const { return m_marqueeStartY; }

private:
    int m_rowPendIdx = -1;
    int m_rowPendId = -1;
    bool m_dragFiles = false;
    QPointF m_dragFilesStart;
    bool m_marqueeOn = false;
    bool m_marqueeMoved = false;
    QPointF m_marqueeStartPt;
    double m_marqueeStartY = 0;
};

} // namespace xjs
