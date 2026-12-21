#pragma once
/*
 * xjs_list_click_controller.h — 列表点击待定状态机
 *
 * 【为什么单独成类】慢速二击重命名、单击打开、聚合组行折叠三组判定都靠
 *   “按下记候选、松开按时间和位移结算”的同一套时序；状态散在宿主里时，
 *   任何一处调整都要同时改按下和松开两段。收进来后宿主只执行动作。
 *
 * 【边界】不持 QWidget/QPainter/引擎/配置，不取系统时间；nowMs 与双击间隔
 *   由宿主传入。选中、重命名、打开、折叠、重绘仍由宿主执行。
 */
#include <QPointF>
#include <QSet>
#include <QVector>
#include <QtGlobal>

#include "xjs_search_results_state.h"

namespace xjs {

class ListClickController {
public:
    /* 按下快照：ids/selected 只在调用期借用，控制器不保存引用。 */
    struct PressInput {
        PressInput(const ResultIdLookup& ids_, const QSet<int>& selected_)
            : ids(ids_), selected(selected_) {}

        int     row = -1;
        bool    ctrl = false;
        bool    shift = false;
        bool    mouseOpen = false;
        bool    groupRow = false;
        QPointF pt;
        qint64  nowMs = 0;
        int     dblMs = 0;

        ResultIdLookup ids;
        const QSet<int>& selected;
    };

    /* 松开快照：ResolveRename 在选中落定前调用，ResolveOpen 在选中落定后调用。 */
    struct ReleaseInput {
        ReleaseInput(const ResultIdLookup& ids_, const QSet<int>& selected_)
            : ids(ids_), selected(selected_) {}

        QPointF pt;
        int     rowAtPt = -1;
        bool    ctrl = false;
        bool    shift = false;
        bool    marqueeMoved = false;
        bool    mouseOpen = false;
        qint64  nowMs = 0;
        int     dblMs = 0;

        ResultIdLookup ids;
        const QSet<int>& selected;
    };

    struct RenameRelease {
        bool active = false;
        int  row = -1;
    };

    struct OpenRelease {
        bool active = false;
        int  id = -1;
    };

    struct AggReleaseInput {
        int    rowAtPt = -1;
        bool   marqueeMoved = false;
        qint64 nowMs = 0;
        int    dblMs = 0;
    };

    struct AggRelease {
        bool hadPending = false;
        bool toggle = false;
        int  row = -1;
    };

    void Press(const PressInput& in);

    /* 只结算慢速二击；命中时一并清掉打开候选，宿主重命名后直接返回。 */
    RenameRelease ResolveRename(const ReleaseInput& in);

    /* 只结算单击打开；必须在“未选行落选”之后调用，保持原清理时序。 */
    OpenRelease ResolveOpen(const ReleaseInput& in);

    /* 聚合组行松开；hadPending=false 时宿主继续走框选/其他分支。 */
    AggRelease ResolveAgg(const AggReleaseInput& in);

    /* 松开丢失后候选已死：只清“本次按下”的三类待定，双击时序（上一击的行/时刻）不动。 */
    void Cancel();

private:
    int     m_slowRenPendIdx = -1;
    QPointF m_slowRenPt;
    qint64  m_lastRowClickTick = 0;

    int     m_openPendIdx = -1;
    int     m_openPendId = -1;
    QPointF m_openPendPt;
    int     m_lastOpenIdx = -1;
    int     m_lastOpenId = -1;
    qint64  m_lastOpenTick = 0;

    int     m_aggTogglePend = -1;
    int     m_aggToggleRow = -1;
    qint64  m_aggToggleTick = 0;
};

}   // namespace xjs
