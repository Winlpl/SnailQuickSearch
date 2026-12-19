#pragma once
/*
 * xjs_columns.h — 列规格 / 可见列 / 列几何（对应现有版 XjsColSpec / XjsColumnSet / XjsGetColumnRects）
 *
 * 【事实源】默认列表在 界面/xjs_columns.cpp::DefaultColumns（与参照 s_colsDetailsDef /
 *          s_colsListDef 同值）；列几何与表头绘制同在本文件实现。
 * 【口径】默认可见列 = 名称/别名/文件夹/评分/大小/修改时间（创建/访问/属性/统计默认隐藏）；
 *          每窗列集由 AppWindowConfig::columnsList / columnsDetails 持有。
 * 【能力】表头拖宽、拖动换位、双击自适应、右键列显隐；列集按显示字段 JSON 落盘。
 */
#include <QJsonObject>
#include <QRectF>
#include <QString>

#include "xjs_layout.h"

class QPainter;

namespace xjs {

struct Skin;

struct ColSpec {
    QString labelKey;        /* i18n 键（列表视图的名称列是字面 "名称"，与现有版一致） */
    int     width = 0;       /* 逻辑宽 */
    bool    right = false;   /* 右对齐 */
    const char* sortField = nullptr;
    bool    flex = false;    /* 弹性列 */
    qreal   fr = 0.0;
    bool    visible = true;
    bool    dyn = false;     /* 动态统计列 */
};

struct ColumnSet {
    static const int MAX = 10;
    ColSpec arr[MAX];
    int n = 0;
};

/* 两套默认列（详情 9 / 列表 10），与现有版 s_colsDetailsDef / s_colsListDef 同值 */
const ColumnSet& DefaultColumns(bool listView);

/* 可见序 ↔ 全数组槽位；换位只动可见序，隐藏列原槽位不动（参照 XjsVisFull/XjsMoveColVis） */
int  ColumnVisibleToFull(const ColumnSet& set, int visIdx);
void ColumnMoveVisible(ColumnSet& set, int fromVis, int toVis);

/* 显示字段 JSON：顺序[] / 宽度{} / 弹性{} / 显隐{}，键名 = sortField（参照 XjsColsApplyJson/SaveJson）。
   Apply 只改已知列、宽度 50..800 才收、动态列显隐不读；ToJson 动态列只写顺序/宽度。 */
void ColumnsApplyJson(ColumnSet& set, const QJsonObject& obj);
QJsonObject ColumnsToJson(const ColumnSet& set);

/* 可见列 + 列矩形（含横向 12px padding 与滚动条让位；hscroll = 横向滚动偏移） */
struct ColumnGeom {
    const ColSpec* cols[ColumnSet::MAX] = {};
    qreal xs[ColumnSet::MAX] = {};
    qreal ws[ColumnSet::MAX] = {};
    int   n = 0;
    qreal contentWidth = 0;   /* 可见列总宽（含左右 padding），横向溢出判定用 */
};
ColumnGeom ColumnsGeometry(const Layout& L, const ColumnSet& set, bool vscrollVisible,
                           bool previewVisible = false, qreal hscroll = 0);

/* 表头瞬态（悬停手柄 / 拖宽 / 换位 ghost），只影响绘制，不参与列集持久化 */
struct ColumnVisual {
    int  hoverHandle = -1;
    int  resizeIdx = -1;       /* 正在拖宽的可见列 */
    int  moveFrom = -1;        /* 换位源可见列 */
    bool moveDragging = false;
    int  dropTo = -1;
    qreal moveCurX = 0;
    qreal moveStartX = 0;
};
void ColumnsRenderHeader(QPainter& p, const Layout& L, const Skin& s, const ColumnGeom& g,
                         const QString& sortField, bool sortAsc, const ColumnVisual* visual);

} // namespace xjs
