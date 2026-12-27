#pragma once
/*
 * xjs_menu.h — 自绘菜单（现有版 XjsPopupItem + xjs_popup.cpp + xjs_menus.cpp 的同义实现）
 *
 * 【为什么自绘】现有版菜单不是原生菜单：圆角面板、行高 28/分隔 9/内边距 5、
 *   标题 12px、快捷键 11px 贴右、勾选槽位、图标槽位、级联子面板都在同一窗内。
 *   Qt 原生 QMenu 的度量与字体由平台风格决定，做不到 1:1，所以这里照原文件画。
 *
 * 【级联子菜单】每一级子菜单都是独立的无激活弹层窗口（挂在父面板下、随父面板关闭），
 *   子面板紧贴父项侧边展开；父面板的位置与尺寸在子菜单展开/收起时保持不变，
 *   并支持任意层级递归。根面板仍是 Qt::Popup，统一接管鼠标抓取与键盘。
 *
 * 【口径出处】旧版菜单：行高 28、分隔 9、pad 5、
 *   缩进 36(有图标)/26、尾部让位 10/22、sub 上限 190、悬停 rowHover 圆角 6、
 *   面板底色 menuBg（现有版 HwndRT 无逐像素 alpha → 强制不透明）。
 */
#include <QJsonObject>
#include <QPixmap>
#include <QPoint>
#include <QPointer>
#include <QRectF>
#include <QString>
#include <QVector>
#include <QWidget>

#include <functional>

class QInputMethodEvent;
class QWheelEvent;

namespace xjs {

enum class MenuIcon {
    None, Open, Folder, Search, Rename, Alias, Cut, Copy, CopyPath, Delete, Gear,
    Restore, Update, Exit   /* 托盘菜单：恢复窗口/检查更新/退出程序 */
};

struct MenuItem {
    int      id = 0;
    QString  title;
    QString  sub;              /* 快捷键/描述，右对齐 11px */
    bool     checked = false;
    bool     disabled = false;
    bool     sep = false;      /* 分隔线 */
    bool     header = false;   /* 分组标签（暗色、不可点） */
    MenuIcon icon = MenuIcon::None;
    QPixmap iconPix;             /* 非空 = 位图图标（分类图标选择器用）；优先于 icon */
    QVector<MenuItem> children;  /* 非空 = 级联子面板（可继续嵌套） */
    QString keys;                /* 过滤用附加关键词（词条：别名 / 拼音首字母） */
    bool    copyable = false;    /* 行右键 = 复制本行文本（参照 XjsPopupItem.rclickCopy，仅历史条目） */
    /* 自定义模式行尾部内联按钮（参照 XjsPopupItem.editBtn/delBtn）：点按钮回传按钮自己的 id，
       点行体回传 id；✕ 首击原地变红"确定删除"、再击才真删（菜单保持/关闭见 xjs_menu.cpp） */
    bool    editBtn = false;
    bool    delBtn = false;
    int     editId = 0;
    int     delId = 0;
};

/* 菜单动作 id（数字只在本工程内部用；语义与现有版 IDM_* 段一一对应） */
namespace mid {
inline constexpr int ViewDense      = 101;
inline constexpr int ViewList       = 102;
inline constexpr int ViewDetails    = 103;
inline constexpr int ViewMedium     = 104;
inline constexpr int ViewLarge      = 105;
inline constexpr int NewWindow      = 110;
inline constexpr int PreviewPanel   = 111;
inline constexpr int Sidebar        = 112;
/* 应用菜单「图表视图」子菜单：+i = 第 i 个可用脚本（i ≤ 99，点击写 @图表:脚本名 胶囊） */
inline constexpr int ChartScriptBase = 1600;
inline constexpr int Settings       = 120;
inline constexpr int WinSwitchBase  = 130;  /* +i = 窗口启动器第 i 个已开窗口 */
inline constexpr int Market         = 121;
inline constexpr int Sponsor        = 122;  /* 应用菜单「赞助」：打开官网赞助页 */
inline constexpr int UpdateCheck    = 123;
inline constexpr int Guide          = 124;
inline constexpr int TrayRestore    = 125;
inline constexpr int TrayExit       = 126;
inline constexpr int ModeBase       = 200;   /* +0..4 = 五档模式 */
inline constexpr int ModeFilename   = 205;   /* 搜索对象：文件名 */
inline constexpr int ModeContent    = 206;   /* 搜索对象：文件内容 */
inline constexpr int ModeAdd        = 207;
/* 自定义搜索模式段（模式菜单）：菜单下标 → 模式 id 由宿主快照表定位，三段互不重叠 */
inline constexpr int CmodeBase      = 1100;  /* +i = 使用第 i 条自定义模式 */
inline constexpr int CmodeEditBase  = 1200;  /* +i = 编辑第 i 条 */
inline constexpr int CmodeDelBase   = 1300;  /* +i = 删除第 i 条（菜单内已二次确认） */
inline constexpr int PluginModeBase = 1400;  /* +i = 第 i 条插件搜索模式（快照表定位） */
inline constexpr int HistoryBase     = 300;  /* +i = 第 i 条历史 */
inline constexpr int HistoryClearMode = 310;
inline constexpr int HistoryClearAll  = 311;
inline constexpr int FilterBase      = 500;  /* +i = 第 i 个筛选分类（0=全部） */
inline constexpr int FilterExtBase   = 9000; /* +i = 全分类顺排的第 i 个扩展名（选中→@扩展名胶囊） */
inline constexpr int ColumnBase      = 600;  /* +i = 列显隐菜单第 i 个全数组列 */
inline constexpr int AtBase          = 700;  /* +i = @ 维度第 i 项 */
inline constexpr int TagDel          = 800;  /* 胶囊右键：删除这颗 */
inline constexpr int TagMatchWild    = 801;  /* 胶囊 ∨/右键：钉通配 */
inline constexpr int TagMatchRegex   = 802;  /* 胶囊 ∨/右键：钉正则 */
inline constexpr int TagMatchFollow  = 803;  /* 胶囊 ∨/右键：跟随窗口模式 */
inline constexpr int TagCopyQuery    = 804;  /* 胶囊右键：复制查询语句 */
inline constexpr int TagPresetBase   = 830;  /* +i = ∨ 可选输入第 i 项（40 项上限：到 TagTargetBase 前） */
inline constexpr int TagTargetBase   = 870;  /* +i = 匹配目标（自动/路径/完整文件名/主文件名/扩展名） */
inline constexpr int TagHistBase     = 880;  /* +i = 胶囊值输入历史第 i 条（上限 20，到 899） */
inline constexpr int TagHistClear    = 900;  /* 清空这一档的胶囊输入历史 */
inline constexpr int TagHistToggle   = 901;  /* 这一档「允许搜索记录」开关（持久） */
inline constexpr int TagAutoOpenToggle = 902; /* 这一档「默认展开待选项」开关（持久） */
inline constexpr int TagFav          = 903;  /* 胶囊右键：添加到收藏（仅一句话，预填整句） */
inline constexpr int TagCacheToggle  = 904;  /* 插件托管标签「允许缓存数据」开关（持久） */
inline constexpr int TagFieldBase    = 905;  /* +0/1/2 = 时间档切换（创建/修改/访问） */
inline constexpr int TagFeedback     = 910;  /* 一句话胶囊右键：反馈读不懂/有误 */
/* 标题栏 `...` 溢出菜单（窄窗收纳）：筛选分类仍用 FilterBase+i，窗口动作占这一段 */
inline constexpr int OverPin        = 1500;
inline constexpr int OverMin        = 1501;
inline constexpr int OverMax        = 1502;
inline constexpr int OverClose      = 1503;
inline constexpr int CtxOpen        = 400;
inline constexpr int CtxOpenPath    = 401;
inline constexpr int CtxSearchHere  = 402;
inline constexpr int CtxRename      = 403;
inline constexpr int CtxAlias       = 404;
inline constexpr int CtxCut         = 405;
inline constexpr int CtxCopy        = 406;
inline constexpr int CtxCopyName    = 407;
inline constexpr int CtxCopyPath    = 408;
inline constexpr int CtxDelete      = 409;
inline constexpr int CtxProps       = 410;
inline constexpr int CtxOpenMulti   = 411;
inline constexpr int CtxOpenPathMulti = 412;
inline constexpr int CtxGroupToggle = 413;  /* 聚合组行：展开/收起本组 */
inline constexpr int CtxGroupSelect = 414;  /* 聚合组行：选中本组全部成员 */
inline constexpr int CtxGroupCopy   = 415;  /* 聚合组行：复制组键 */
inline constexpr int CtxOpenWith    = 416;  /* 右键：打开方式（级联子菜单父项，点它只展开子面板） */
inline constexpr int CtxOpenWithChoose = 417; /* 打开方式子菜单末项：选择其他应用（系统选择器） */
inline constexpr int FavBase        = 900;   /* +i = 一句话收藏第 i 条（上限 200） */
inline constexpr int CtxOpenWithAppBase = 1700; /* +i = 打开方式子菜单第 i 个推荐应用（i ≤ 99） */
} // namespace mid

/* 打开一个菜单（anchor = 锚点控件的屏幕坐标左下角；widthDip = 根面板宽）。
   onActivate 在点击可执行行时回调（菜单已关闭）。返回的菜单对象自持生命周期。 */
class XjsMenu : public QWidget {
public:
    static XjsMenu* Show(QWidget* owner, const QPoint& anchorGlobal,
                         const QVector<MenuItem>& items, qreal widthDip);
    /* MCP 注入的右键菜单：只影响下一次 Show。缺省 true（正常菜单），
       探针缺省 false = 不 raise/activate、不压前台游戏或别的应用。 */
    static void SetNextTopmost(bool on);
    /* MCP 界面探针：当前唯一活动弹层（关闭即置空，不把菜单指针外借给调用方长期保存）。 */
    static XjsMenu* Active();
    QWidget* Owner() const;   /* 只读归属：设置窗隐藏时只关自己的弹层 */
    /* 根/子面板行、勾选/禁用/悬停、滚动与屏幕矩形；只读快照，不改变菜单状态。
       每行还带 可点/命令(非 0 时)/子菜单项(全部层级语义，不需先展开)/行内按钮(✎/✕)。 */
    QJsonObject ProbeJson() const;
    /* MCP/自动化：当前活动菜单的结构化快照 — 自绘菜单优先（任意所属窗口，含设置窗/商城窗/托盘），
       其次 Qt QMenu 原生弹层（如「原生右键菜单」回退菜单、插件自己的 QMenu）。无活动菜单 = {}。 */
    static QJsonObject ActiveProbeJson();
    /* MCP/自动化：操作当前活动菜单（自绘或 Qt QMenu）。req = {
         "op": "get" | "click" | "open" | "hover" | "close",
         "path": [0, "子项标题", ...],   // 根→子菜单的行下标（m_items/actions 下标，含分隔/标题行）
         "button": "row" | "edit" | "delete"   // 仅 click：行体 / 自定义模式行尾 ✎ / ✕（✕ 首击只进确认态）
       }
       返回 {"ok":bool, "说明"?:…, "菜单"?:{…}}。自绘菜单操作走真实激活语义（先关菜单再回调 onActivate），
       不移动系统鼠标、不抢前台；Qt QMenu 叶子直接 trigger 对应 QAction。 */
    static QJsonObject ActiveOperate(const QJsonObject& req);

    ~XjsMenu() override;

    std::function<void(int)> onActivate;
    std::function<void()>    onClosed;
    /* 行右键 = 复制该条文本（参照 XjsPopupItem.rclickCopy：历史条目右键复制不执行搜索） */
    std::function<void(const QString&)> onItemCopy;
    /* 打字过滤（`@` 候选用）：菜单自己吃字符，把过滤串回调给宿主写回搜索框 */
    std::function<void(const QString&)> onFilterChanged;

    void EnableFilter(bool on);
    void SetFilterText(const QString& text);   /* 不触发 onFilterChanged */
    QString FilterText() const { return Root()->m_filter; }

    qreal  RootWidthDip() const { return m_rootW; }
    qreal  HeightDip() const { return m_rootH; }
    qreal  Zoom() const { return m_zoom; }

protected:
    void paintEvent(QPaintEvent* ev) override;
    void mouseMoveEvent(QMouseEvent* ev) override;
    void mousePressEvent(QMouseEvent* ev) override;
    void mouseReleaseEvent(QMouseEvent* ev) override;
    void wheelEvent(QWheelEvent* ev) override;
    void keyPressEvent(QKeyEvent* ev) override;
    void keyReleaseEvent(QKeyEvent* ev) override;
    void inputMethodEvent(QInputMethodEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;

private:
    static bool s_nextTopmost;
    /* 根面板构造 */
    XjsMenu(QWidget* owner, const QVector<MenuItem>& items, qreal widthDip);
    /* 子面板构造：parentPanel 是本级父面板（作为 QObject 父对象，随父面板销毁） */
    XjsMenu(XjsMenu* parentPanel, const QVector<MenuItem>& items);

    XjsMenu* Root() const { return m_root ? m_root : const_cast<XjsMenu*>(this); }
    QVector<XjsMenu*> Chain() const;                 /* 根 → 最深一级已打开面板 */
    XjsMenu* Deepest() const;
    XjsMenu* PanelAtGlobal(const QPointF& g) const;  /* 全局点落在链上哪一级面板内 */
    QPointF  LocalLogical(const QPointF& g) const;   /* 全局点 → 本面板逻辑坐标（÷zoom） */
    QRectF   PanelGlobalRect() const;

    void BuildLayout();
    void ApplyFilter();
    void PlaceAtAnchor();                            /* 根面板定位：只受自身内容影响 */
    void FitPlaceChild(XjsMenu* child, int row);     /* 子面板贴父项侧边 + 夹进工作区 */
    void OpenSub(int row);
    void CloseSub();
    void CloseAll();

    int  RowAt(qreal y) const;
    int  Step(int from, int d) const;
    /* 超高菜单滚动：每一级面板各自 scroll，视口高 = 夹进工作区后的自身窗口高。 */
    qreal MaxScroll() const;
    void  ScrollPane(qreal v);
    void  EnsureVisible(int row);
    void  SbGeom(QRectF* track, QRectF* thumb) const;
    int   SbHit(const QPointF& pt) const;   /* 1=thumb，2=轨道空白 */

    /* 指针/键盘统一在根面板上路由（子面板转发全局坐标） */
    void HandleMouseMove(const QPointF& g);
    void HandleMousePress(Qt::MouseButton btn, const QPointF& g, Qt::KeyboardModifiers mods);
    void HandleMouseRelease(Qt::MouseButton btn, const QPointF& g);
    void HandleWheel(int deltaY, const QPointF& g);
    void HandleKeyPress(QKeyEvent* ev);
    void HandleKeyRelease(QKeyEvent* ev);
    void ClearTopmost();

    QWidget* m_owner = nullptr;
    XjsMenu* m_root = nullptr;          /* 根面板（根面板自身 = this） */
    XjsMenu* m_parentPanel = nullptr;   /* 上一级面板（仅子面板） */
    QPointer<XjsMenu> m_child;          /* 本级展开的子面板 */
    QPointer<XjsMenu> m_sbDragPanel;    /* 根面板记录：正在进行 thumb 拖拽的面板 */

    QVector<MenuItem> m_items;      /* 当前可见行 */
    QVector<MenuItem> m_allItems;   /* 过滤前的全量（根） */
    QPoint  m_anchor;               /* 锚点屏幕坐标（根；过滤后重排要留在这） */
    bool    m_filterOn = false;
    QString m_filter;
    bool    m_topmost = true;

    qreal m_rootW = 260;     /* 本面板宽（逻辑 DIP） */
    qreal m_rootH = 0;       /* 本面板视口高（夹进工作区后） */
    qreal m_contentH = 0;    /* 本面板内容高 */
    qreal m_viewH = 0;
    qreal m_scroll = 0;
    int   m_sbHover = 0;     /* 0 无 / 1 thumb */
    bool  m_sbDrag = false;
    qreal m_sbGrab = 0;
    qreal m_zoom = 1.0;      /* 页面缩放：面板实际尺寸 = 逻辑尺寸 × zoom */
    bool  m_hasIcon = false;
    QVector<qreal> m_y;      /* 行上缘（本面板逻辑坐标） */

    int   m_openSub = -1;    /* 本级已展开的子菜单父项行号 */
    int   m_hover = -1;      /* 绘制与回车生效的当前行（鼠标/键盘共用） */
    int   m_kbSel = -1;      /* 键盘游标（-1 = 导航权在鼠标；参照 XjsPopupState.kbSel） */
    int   m_mouseRow = -1;   /* 指针所在行（同一行抖动不抢键盘游标，参照 mouseRow） */
    int   m_delConfirmRow = -1;   /* 自定义模式 ✕ 首次点进确认态的行号（重开菜单复位） */
};
} // namespace xjs