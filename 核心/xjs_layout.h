#pragma once
/*
 * xjs_layout.h — 一帧的几何（对应现有版 `XjsLayout` / `XjsChromeLayout`）
 *
 * 【口径】每帧现算，不做缓存失效（与现有版同义）。
 * 【单位】DIP。左上是客户区原点；窗口阴影/边距由平台壳负责，这里不管。
 * 【纪律】字段顺序与命名尽量对齐现有版，方便逐条对照 `界面/xjs_chrome.cpp`。
 */
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>

namespace xjs {

/* 侧栏渲染帧回写的命中表（与画面同源，不另算几何） */
struct SidebarHit {
    QRectF rect;
    int group = -1;
    int item = -1;
};
struct SidebarHeadHit {
    QRectF rect;
    int group = -1;
};

/* 布局输入：M1 全部走默认（每窗设置项在 M6 接） */
struct LayoutInput {
    bool showStatusbar = true;
    bool showClear = true;         /* 搜索框有文字或胶囊 = 显清空钮、输入区让出清空位；空框时把宽度还给输入区 */
    int  filterMode = 1;           /* 0=不显示 1=标题栏 2=标题栏下方整条分类栏 */
    QStringList filterCategories;  /* Filter.json 分类名（不含“全部”），下方档画分类栏用 */
    QStringList filterDropdownCategories; /* 其中真正有后缀、需要显示右侧下拉箭头的分类名 */
    qreal filterScroll = 0;        /* 下方分类栏横向滚动偏移（当前窗运行时状态） */
    bool showSidebar = false;     /* 插件分组侧栏（空态也占位） */
    int  sidebarWidth = 198;      /* 每窗记忆（现有版默认 198） */
    int  ctrlStyle = 1;           /* 已解析的控制按钮风格：0 不显示 / 1 Win 图标 / 2 Mac 红黄绿 */
    bool showPin = true;          /* 标题栏置顶图钉是否出现（关掉时按钮矩形留空） */
    bool minimalCtrlMenu = false; /* 极简控制菜单：恒用 `...` 收纳 */
    bool nativeCtxMenu = false;   /* 列表右键默认自绘（开 = Windows 原生样式） */
    int  viewMode = 1;            /* dims::kViewList */
    QString filterName;           /* 筛选分类名（空 = "全部"） */
    bool previewVisible = false;
    int  previewWidth = 400;      /* 存储值（显示侧按列表最小宽钳制） */
};

/* 预览面板宽度上限（DIP）：保证列表区不小于 320（XjsPreviewWidthMaxDip 同义） */
int PreviewWidthMaxDip(qreal winW);

/* 筛选分类栏的一颗分类按钮（下方档；绘制/命中同读这份矩形）
   左侧 body 只筛选；右侧 arrow 独立命中，点它才弹该分类的后缀菜单。 */
struct FilterChip {
    QRectF rect;        /* 整颗按钮 */
    QRectF arrowRect;   /* 右侧下拉箭头；hasArrow=false 时为零矩形 */
    bool hasArrow = false;
    QString name;
    int index = 0;    /* 0=全部，1..N = filterCategories 下标 + 1 */
};

/* 列宽/列几何的下游输入（列表渲染与表头共用） */
struct Layout {
    qreal w = 0, h = 0;

    QRectF titlebar;
    QRectF menuBtn;
    QRectF searchBox;
    QRectF modeBtn;
    QRectF historyBtn;
    QRectF clearBtn;
    QRectF editRect;
    QRectF filterBtn;
    QRectF filterBar;     /* 标题栏下方分类栏（零矩形 = 当前档不用它） */
    QVector<FilterChip> filterChips;  /* 下方档分类按钮；可超出视口，由底部横条滚动 */
    bool   filterScrollable = false;  /* 分类按钮总宽超出可视区：底部横条可滚 */
    qreal  filterScroll = 0;
    qreal  filterScrollMax = 0;
    qreal  filterContentW = 0;
    qreal  filterViewW = 0;
    QRectF filterScrollTrack;
    QRectF filterScrollThumb;
    int    filterMode = 1;
    int    ctrlStyle = 1;  /* 本帧控制按钮风格：0 不显示 / 1 Win 图标 / 2 Mac 红黄绿 */
    QString filterName;   /* 筛选分类名（空 = "全部"） */
    QRectF overflowBtn;
    QRectF btnRects[5];   /* [0] 未用；1=置顶 2=最小化 3=最大化 4=关闭 */
    bool   menuCompact = false;
    bool   filterCompact = false;
    bool   overflowMode = false;

    QRectF listHead;
    QRectF list;
    QRectF side;          /* 插件侧栏（空矩形 = 隐藏） */
    QRectF sideCta;       /* 空态「打开插件商城」按钮（渲染帧回写） */
    QRectF sideClose;     /* 侧栏带头右上角 ✕（渲染帧回写；距离右缘留出滚动条槽） */
    QVector<SidebarHit> sideHits;       /* 侧栏项命中矩形（渲染帧回写） */
    QVector<SidebarHeadHit> sideHeads;  /* 侧栏分组标题命中矩形（渲染帧回写） */
    qreal sideMaxScroll = 0;            /* 侧栏最大滚动量（渲染帧回写） */
    QRectF sideThumb;                   /* 侧栏右缘滚动条 thumb（零矩形 = 无溢出） */
    QRectF sideThumbTrack;              /* 侧栏滚动条轨道（标题带下缘起；拖动与渲染同源） */
    QRectF emptyScopeBtn; /* 空态「打开搜索范围设置」按钮（渲染帧回写；零 = 本帧无按钮） */
    QRectF statusbar;
    QRectF vtrack;
    QRectF preview;          /* 含 3px 分隔条；隐藏时为零矩形 */
    bool   previewVisible = false;

    bool   listView = true;   /* 详情/列表档（网格档 M6 再接） */
};

/* 窗口按钮枚举（现有版 XjsWndBtn 同序） */
enum WndBtn { WBTN_NONE = 0, WBTN_PIN = 1, WBTN_MIN = 2, WBTN_MAX = 3, WBTN_CLOSE = 4 };

Layout ComputeLayout(qreal w, qreal h, const LayoutInput& in);

/* 文本实测宽（现有版 XjsMeasureText 的同义实现；字号见 dims::kFont*） */
qreal MeasureText(const QString& text, qreal px, int weight = 400);

} // namespace xjs
