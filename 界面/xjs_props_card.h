#pragma once
/*
 * xjs_props_card.h — 属性窗（右键「属性」/ Alt+Enter / URL props= / MCP 属性）
 *
 * 【职责】属性窗自己的会话态：打开/关闭、悬停/焦点/按下、纵向滚动、整卡排版与绘制，
 *   以及把当前快照整理成「复制信息」用的可读文本。
 * 【边界】不碰 QWidget、不开关定时器、不读引擎、不落配置；文件信息由宿主抓成
 *   PropsSnapshot（索引侧与磁盘侧已合并）再传进来；「系统属性」「复制信息」「复制路径」
 *   的动作结果由宿主按 Action 执行。
 * 【视觉】沿用自绘模态卡：模糊钟罩 + 深色遮罩 + s.panel 圆角卡；内容区分卡、
 *   分区标题、信息行、标签流、类型分布条与项目列表，复用皮肤语义色不写死主题色。
 */
#include <QColor>
#include <QPointF>
#include <QPixmap>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>

class QFont;
class QKeyEvent;
class QPainter;

namespace xjs {

struct Skin;

/* 单项快照（宿主填：引擎索引值 + 磁盘实时值已合并） */
struct PropsItem {
    int       fileId = -1;
    QString   path;
    QString   name;
    QString   folder;
    bool      isDir = false;
    bool      isDrive = false;
    bool      isSymLink = false;
    bool      exists = false;
    qlonglong size = 0;             /* 字节：磁盘优先，缺失时用索引值 */
    bool      hasMtime = false;
    qlonglong mtimeMs = 0;
    bool      hasCtime = false;
    qlonglong ctimeMs = 0;
    bool      hasAtime = false;
    qlonglong atimeMs = 0;
    bool      attrsKnown = false;
    quint32   attrs = 0;            /* Windows FILE_ATTRIBUTE_* 口径位掩码 */
    int       rating = 0;
    QString   alias;
};

struct PropsSnapshot {
    QVector<PropsItem> items;       /* 明细（多选封顶；totalCount 是完整选中数） */
    int                totalCount = 0;
    QStringList        allPaths;    /* 系统属性 / 复制路径用的完整路径表 */
    bool               truncated = false;   /* 多选超过明细上限 */
};

class PropsCard {
public:
    enum class Action { None, Close, CopyPath, CopyInfo, SystemProps };

    void Open(const PropsSnapshot& snap, const QPixmap& backdrop, qreal W, qreal H);
    void Close();
    bool Active() const { return m_open; }

    const PropsSnapshot& Snapshot() const { return m_snap; }
    /* 复制信息：把当前快照格式化成可读多行文本（跟随当前界面语言）。 */
    QString PlainText() const;

    void Paint(QPainter& p, qreal W, qreal H, const Skin& skin);
    bool PressAt(const QPointF& pt);
    bool ReleaseAt(const QPointF& pt, Action* action);
    bool MoveTo(const QPointF& pt);
    bool HandAt(const QPointF& pt) const;
    bool WheelAt(const QPointF& pt, qreal angleDeltaY);
    Action Key(QKeyEvent* ev);
    void ClearHover();

private:
    /* 按钮/可点区域编号（命中、悬停、焦点、按下共用） */
    enum Btn {
        BtNone = 0,
        BtCloseX = 1,
        BtCopyPath = 2,
        BtCopyInfo = 3,
        BtSysProps = 4,
        BtClose = 5
    };
    /* 文件类别：类型名、图标图形、分布条颜色的唯一分类口径 */
    enum Cat {
        CatFolder = 0,
        CatDrive,
        CatImage,
        CatVideo,
        CatAudio,
        CatDoc,
        CatArchive,
        CatApp,
        CatCode,
        CatLink,
        CatFont,
        CatOther,
        CatCount
    };

    struct StatCard {
        QRectF  r;
        QString label, value, sub;
    };
    struct SectionHead {
        qreal   x = 0, y = 0;
        QString title;
    };
    struct InfoRow {
        QRectF  r;
        QString label, value, tail;   /* tail：时间行的相对时长（右对齐灰字） */
        int     tone = 0;             /* 0 text / 1 dim / 2 accent / 3 ok / 4 err / 5 faint */
    };
    struct Chip {
        QRectF  r;
        QString text;
        bool    hot = false;
    };
    struct DistRow {
        QRectF  r, bar;
        QString label, count, size;
        qreal   frac = 0;             /* 条长占比（相对最多的一项） */
        int     cat = CatOther;
    };
    struct ListRow {
        QRectF  r;
        QString name, meta, size;
        int     cat = CatOther;
    };

    void Layout(qreal W, qreal H);
    void BuildSingle(qreal innerW, qreal padX, qreal& bodyH);
    void BuildMulti(qreal innerW, qreal padX, qreal& bodyH);

    int  Hit(const QPointF& pt) const;
    qreal MaxScroll() const { return m_maxScroll; }
    void  ClampScroll();
    void  UpdateScrollGeom();

    bool m_open = false;
    PropsSnapshot m_snap;
    bool m_multi = false;
    QPixmap m_backdrop;

    qreal m_W = 0, m_H = 0;
    qreal m_scroll = 0, m_maxScroll = 0;
    qreal m_contentH = 0;
    int   m_hover = 0, m_focus = 0, m_press = 0;
    bool  m_sbDrag = false;
    qreal m_sbGrab = 0;

    /* 卡片固定区（绝对坐标，随 Layout 更新） */
    QRectF m_card;
    QRectF m_closeX;
    QRectF m_pathRow;
    QRectF m_bCopyInfo, m_bSysProps, m_bClose;
    QRectF m_bodyClip;
    QRectF m_sbTrack, m_sbThumb;
    qreal  m_headerH = 0;
    qreal  m_footerH = 0;

    /* 内容区图元（坐标：x 相对卡片左边，y 相对内容起点） */
    QVector<StatCard>    m_stats;
    QVector<SectionHead> m_heads;
    QVector<InfoRow>     m_rows;
    QVector<Chip>        m_chips;
    QVector<DistRow>     m_dist;
    QVector<ListRow>     m_list;
    QRectF               m_moreRect;
    QString              m_moreText;
};

} // namespace xjs
