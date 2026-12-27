#pragma once
/*
 * xjs_at_menu.h — 搜索框内嵌 `@` 候选浮层（现有版 XjsAtMenuRender 的 Qt 实现）
 *
 * 【为什么不是弹出菜单】
 *   现有版的 `@` 候选画在搜索窗自己的列表区之上，键盘始终留在搜索框：
 *   打字照常进框、拼音候选窗贴着光标、↑↓/回车/Esc 才由浮层接管。
 *   做成 Qt::Popup 会把键盘抢走，输入法候选窗跟到菜单底边（用户截图实锤）。
 *
 * 【几何口径】旧版候选条：行 26、上下 pad 5、左右 pad 11、
 *   面板最小宽 190、圆角 9、不会超高时不出滚动条；宽度按标签与提示实测。
 */
#include <QFont>
#include <QPoint>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

#include <functional>

#include "xjs_skin.h"

namespace xjs {

struct AtMenuRow {
    QString label;
    QString hint;               /* 右侧淡色提示（现有版是其余别名/模式简介） */
    QString word;               /* 接受后写回框内的规范词（标签行 = @别名:） */
    QString def;                /* 标签行默认值：非空时与 word 一并写回并直接收成完整胶囊（参照 c.def） */
    QStringList keys;           /* 过滤附加词（拼音/首拼/别名） */
    int     dim = -1;           /* 标签行 */
    int     mode = -1;          /* 内置五档搜索模式行 */
    QString cmodeId;            /* 用户自定义模式行：模式标识（空 = 非自定义模式行） */
    QString pluginId;            /* 插件搜索模式行：所属插件（空 = 非插件模式行） */
    QString pluginModeId;        /* 插件搜索模式行：清单里的模式标识 */
    bool    modeExtra = false;   /* 用户/插件模式行：与内置五档分开口径，共享 XJS_AT_MODE_MAX 名额 */
    bool    modeCapFooter = false; /* 搜索模式组末尾的“候选还有 N 个模式”占位（按命中数动态显隐） */
    bool    labelOnly = false;   /* 过滤只比显示名（参照原版模式候选只比模式名，简介不参与命中） */
    int     tagMatch = -2;      /* 胶囊值层：-1 跟随 / 0 通配 / 1 正则；-2 = 普通值行 */
    int     tagTarget = -2;     /* 胶囊值层：0..4 = 匹配目标；-2 = 普通值行 */
    int     histMatch = -2;     /* 胶囊历史行：落地时一并恢复的匹配方式；-2 = 非历史行 */
    int     fieldDim = -1;      /* 胶囊字段行：切到哪个等价档（时间三档）；-1 = 非字段行 */
    QString fieldPluginId;      /* 插件托管标签等价档：所属插件 */
    QString fieldTagId;         /* 插件托管标签等价档：目标档标识（空 = 非插件字段行） */
    bool    header = false;     /* 分组标题：不可点、不可选 */
    bool    hintOnly = false;   /* 只是「这档能怎么写」的提示语（参照 XJTO_HINT）：不可点、不可选、不算一条值 */
    bool    checked = false;    /* 已在链上/正生效 */
    bool    deletable = false;  /* 历史行：行尾给 ✕（只有输入历史行有） */
};

class AtMenuOverlay : public QWidget {
public:
    explicit AtMenuOverlay(QWidget* owner);

    void SetRows(const QVector<AtMenuRow>& rows);
    /* fragment = 过滤片段；dropExact = 整词打满时要摘掉的那条文本（空 = 不摘，参照 build(true)）。
       每次过滤现算而不是永久删行：值改短后那条候选还要回来。 */
    bool SetFilter(const QString& fragment, const QString& dropExact = QString());
    void Place(const QPointF& topLeft, qreal hostWidth, qreal hostBottom);
    void SetZoom(qreal zoom);
    /* 所属搜索窗皮肤：由宿主在创建/换肤时注入，浮层不读全局皮肤镜像 */
    void SetSkin(const Skin& s) { m_skin = s; }
    void Close();
    /* 双击第二击穿透保护：首击已接受并收起浮层时，系统把第二击派给底下列表，
       命中「刚刚点过浮层」的时间/位置窗口就吞掉这一击（参照 XjsAtMenuDblClick）。 */
    bool ConsumeDoubleClickGuard(const QPoint& globalPos);

    bool IsOpen() const { return isVisible(); }
    bool HasSelection() const { return m_sel >= 0; }
    int  SelectableCount() const;
    QString SelectedLabel() const;
    bool MoveSelection(int dir);   /* 假 = 整列没有可选行（调用方放行按键） */
    bool AcceptSelection();
    /* 清单一行的删除重建（历史 ✕）：按原行号/悬停行/滚动槽复位（参照 XjsAtMenuStep：
       片段没变时不回首行、不重置游标；原行失效或落在不可选行才回第一条） */
    int  SelectedRowIndex() const { return m_sel; }
    int  HoverRowIndex() const { return m_hover; }
    int  TopSlot() const { return m_top; }
    void RestoreAfterRebuild(int selRow, int hoverRow, int topSlot);

    std::function<void(const AtMenuRow&)> onActivate;
    std::function<void(const AtMenuRow&)> onDelete;   /* 历史行行尾 ✕：删除该条输入历史 */

protected:
    void paintEvent(QPaintEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;
    void wheelEvent(QWheelEvent*) override;

private:
    void RebuildVisible();
    void RebuildGeometry();
    void EnsureSelectionVisible();
    int  SlotAt(const QPointF& pt) const;
    QRectF DelRect(const QRectF& row) const;      /* 历史行行尾 ✕ 方框（22×22，右缩 4） */
    int  DelSlotAt(const QPointF& pt) const;      /* 命中 ✕ 的可见槽号（-1 = 无） */
    int  NextSelectable(int from, int dir) const;
    qreal ComputeWidth() const;
    bool  SbGeom(qreal& ty, qreal& th, int& maxTop) const;
    void DrawLabel(QPainter& p, const QString& s, const QRectF& r, const QColor& plain,
                   const QColor& key, qreal maxW, const QFont& font, bool rightAlign = false);

    QVector<AtMenuRow> m_rows;
    QVector<int>       m_visible;   /* m_rows 的下标（含分组标题） */
    QVector<QRectF>    m_rowRects;  /* 与 m_visible 对齐 */
    QString            m_frag;
    QString            m_dropExact;
    QPoint             m_lastPressGlobal;
    qint64             m_lastPressMs = 0;
    int                m_top = 0;
    int                m_sel = -1;
    int                m_hover = -1;
    int                m_pressSlot = -1;
    bool               m_pressDel = false;   /* 本次按下落在历史行 ✕ 上 */
    QPointF            m_lastPt;
    bool               m_haveLast = false;
    bool               m_sbHover = false;
    bool               m_sbDrag = false;
    qreal              m_sbGrabDy = 0;
    qreal              m_panelW = 190;
    qreal              m_panelH = 0;
    qreal              m_zoom = 1.0;   /* 页面缩放：面板逻辑尺寸 × zoom = 子窗口实际 DIP */
    Skin               m_skin;         /* 所属搜索窗皮肤副本（宿主换肤时同步） */
    int                m_shown = 0;
};

} // namespace xjs
