#pragma once
/*
 * xjs_chrome.h — 标题栏 / 背景 / 状态栏 / 列区 的绘制入口（M1）
 *
 * 【分文件对齐现有版】layout+标题栏 = xjs_chrome.cpp；状态栏 = xjs_statusbar.cpp；
 *   列几何+表头+空态 = xjs_columns.cpp。改哪块去哪个文件，别堆一处。
 * 【纪律】这里只画，不改状态；状态在 XjsSearchWindow（一窗一类）。
 */
#include <QColor>
#include <QFont>
#include <QPainter>
#include <QPixmap>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>

#include "xjs_layout.h"
#include "xjs_sidebar_model.h"
#include "xjs_skin.h"

struct xjs_result;

namespace xjs {

class Canvas;
class Engine;
struct ColumnSet;
struct ColumnGeom;
struct ColumnVisual;
struct ColSpec;
struct RowInfo;
class TagStrip;
class XjsSearchWindow;

/* 结果图标统一取用（xjs_rows.cpp；现有版 XjsGetRowIcon 同款异步管线）：
   键 = (fileId, 请求像素) 进程级缓存；排队期（引擎异步图标队列未就绪）返回临时默认图且
   **不进缓存**，真图标就绪经 DRAW_ICON→广播重绘的下一帧落缓存。
   tag = "row:<px>" / "grid:<px>" / "preview:<px>"，供异步闸门区分请求来源；
   itemIndex = 结果表项号（行号/网格格号/预览选中行）。 */
QPixmap CachedIcon(const Engine& eng, int itemIndex, int fileId, int px, const char* tag, qreal scale,
                   bool allowFetch = true);
/* 同上缓存，但直接吃 xjs_result*（供插件列表绘制等拿不到 Engine& 的路径复用同一份进程级图标缓存；
   搜索未完成或图标仍排队时只返回占位图不落缓存，等 DRAW_ICON/完成广播重绘后再缓存真图）。 */
QPixmap CachedIconRaw(::xjs_result* result, int itemIndex, int fileId, int reqPx, const char* tag);
/* 当前帧的图标请求倍率 = Canvas 的 DPR × 页面缩放；直接取自 QPainter 变换，避免各调用点重算。 */
qreal IconRequestScale(const QPainter& p);
/* 释放图标缓存（隐藏到托盘/最小化时调用，下次显示重新按需取图） */
void ClearIconCache();

/* 搜索框底色：聚焦时在 panel 上加深一档（标题栏绘制用这一份；光标熄灭相位靠背缓冲
   重贴擦除，不再用底色补条，所以不会再在加深的聚焦底上留浅线）。 */
QColor SearchBoxBg(const Skin& s, bool focused);

/* 搜索框光标的唯一几何：2px 宽 × 16px 高，纵向居中于 editRect（现有版 XjsLineEdit 单行分支
   cy±8 / 右缘 cx+2）；画布光标、宿主补画光标与 IME 候选窗共用这一份，禁止各自另算。 */
QRectF SearchCaretRect(const QRectF& editRect, qreal x);

/* 筛选器显示名：内置“全部”按当前语言显示（All/전체/…），用户分类名原样。
   过滤/落盘仍用 raw “全部”，只改绘制与菜单标题。 */
QString FilterDisplayName(const QString& name);

/* 搜索框里"自绘输入"的当前样子（现有版 XjsLineEdit 的绘制侧快照） */
struct SearchInputView {
    QString text;
    QString preedit;        /* IME 组合串（下划线显示，未上屏） */
    int     caret = 0;      /* 插入点（text 内下标；-1 = 无光标） */
    int     selStart = -1;  /* 选区 [selStart, selEnd)；-1 = 无选区 */
    int     selEnd = -1;
    bool    chainSel = false; /* 整条链选中（有胶囊且尾区整体选中；与现有版 XjsSearchChainSel 同义） */
    bool    caretOn = false; /* 光标相位（500ms 闪） */
    bool    caretAllowed = false; /* 本窗可显光标（现有版“编辑权”口径：窗口激活 + 无其它输入接管） */
    bool    focused = false;
    bool    error = false;  /* 就地编辑的值读不懂 / 字段未开启 → 输入文字与光标红字（参照 XjsHostedTagBad） */
    qreal   editScroll = 0; /* 编辑器横向滚动（编辑器状态，参照 XjsLineEdit.scroll；点选/拖选命中共用） */
};

/* 标题栏的瞬时状态（悬停/展开/聚焦/置顶） */
struct TitlebarState {
    bool active = true;          /* 窗口是 key（Mac 风格红黄绿只在激活时上色） */
    bool menuOpen = false;
    bool modeMenuOpen = false;
    bool searchFocused = false;  /* 启动不聚焦（现有版启动帧同口径） */
    bool hoverMenu = false;
    bool hoverMode = false;
    bool hoverClear = false;
    bool hoverHistory = false;
    bool hoverFilter = false;
    int  hoverFilterChip = -1;   /* 下方分类栏悬停项（-1=无） */
    int  hoverFilterChipArrow = -1; /* 分类按钮右侧箭头悬停项（-1=无） */
    bool filterScrollHover = false;     /* 分类栏底部横向滚动条悬停 */
    bool filterScrollDragging = false;  /* 分类栏横向滚动条拖动 */
    bool hoverOverflow = false;
    int  hoverWndBtn = 0;        /* WBTN_* */
    bool hoverWndCluster = false; /* Mac 风格：指针在红黄绿整簇内（三枚一起显符号，不是只显悬停那枚） */
    int  pressedWndBtn = 0;      /* 按住中的窗口按钮（WBTN_*，0=无）；Mac 风格圆点按住压暗 */
    bool topmost = false;
    bool maximized = false;
    bool hasTags = false;         /* 搜索框已有胶囊（空输入时的短占位） */
    int  mode = 0;                /* 当前搜索模式（0 通配 / 1 正则 / 2 SQL / 3 Lua 过滤 / 4 Lua 执行） */
    bool contentSearch = false;   /* 搜索对象 = 文件内容（通配/正则档把引导语换成内容口径） */
    int  editDim = -1;            /* 胶囊就地编辑中的档号（-1 = 不在编辑）；空值占位取这一档的人话例子 */
    bool searchMark = false;      /* 慢查询越过 200ms 闸门（搜索框底缘进度条） */
    int  progressScanned = 0;
    int  progressCandidate = 0;
    SearchInputView input;
};

/* 单行文本 + 省略号（DWrite 省略号的同义实现：量宽截断后补 "…"） */
void DrawEllText(QPainter& p, const QString& text, const QRectF& rect,
                 const QFont& font, const QColor& color, int align = Qt::AlignLeft);

/* 按任意字符换行（CJK 询问框正文/标题；行距由调用点给，与参照 UNIFORM 行距同义）。
   行数用于卡片实测高；绘制按 lineH 逐行落位，避免 Qt 默认行距把卡片撑高。 */
int  XjsWrapTextLines(const QString& text, const QFont& font, qreal width);
qreal XjsDrawWrapText(QPainter& p, const QString& text, const QRectF& rect,
                      const QFont& font, const QColor& color, qreal lineH);

/* 确认卡/对话框按钮文字：单行，超宽打省略号（与自绘控件层同一口径）。 */
void DrawAskLabel(QPainter& p, const QString& text, const QRectF& rect,
                  const QFont& font, const QColor& color, int align = Qt::AlignLeft);

/* 模态钟罩底图：抓帧 → 1/2 均值降采样 → 单趟盒模糊 r=2（与参照 xjs_backdrop 同配方）。
   返回放大回原尺寸的模糊图；抓帧失败返回空 QPixmap。 */
QPixmap XjsBlurBackdrop(const QPixmap& src);

void ChromeRenderBackground(QPainter& p, const Layout& L, const Skin& s);
/* 插件侧栏：面板底 + 右缘分隔线 + 带头 ✕；有插件分组时画标题/项，
   空态画居中提醒/按钮。命中矩形回写 L.sideHits / L.sideHeads / L.sideCta。 */
void SidebarRender(QPainter& p, Layout& L, const Skin& s,
                   const QVector<PluginSidebarGroup>& groups = {}, qreal sideScroll = 0,
                   bool dropArmed = false, int dropGroup = -1, int dropItem = -1,
                   int hoverGroup = -1, int hoverItem = -1, int hoverHead = -1,
                   bool hoverClose = false, bool hoverCta = false, bool hoverThumb = false);
/* 侧栏命中表唯一入口：按给定滚动偏移重算 L.sideClose / sideHits / sideHeads / thumb。
   SidebarRender 每帧调用；滚轮/拖 thumb 改了偏移后也先调它，再 UpdateHover 就能立刻用新位置，
   不必等下一帧重画（否则悬停仍是旧行号，滚动后高亮会留在别一行上）。 */
void SidebarSyncHits(Layout& L, const QVector<PluginSidebarGroup>& groups, qreal sideScroll);
/* 侧栏分组拖动落点：按指针在内容流里的位置算目标显示槽（0..N-1，跳过被拖组）。
   与 SidebarRender 的组块高同源；拖到最上=0、最下=N-1，组间/末尾都按组块中点落。 */
int SidebarGroupDropIndex(const Layout& L, const QVector<PluginSidebarGroup>& groups,
                          qreal sideScroll, const QPointF& pt, const QString& dragKey);
/* 侧栏分组拖动：目标槽处画插入线 + 指针旁跟手幽灵（参照 XjsSideRender 同口径）。 */
void SidebarGroupDragRender(QPainter& p, const Layout& L, const Skin& s,
                            const QVector<PluginSidebarGroup>& groups,
                            const QString& dragKey, int dropIndex, qreal sideScroll,
                            const QPointF& pt);
void ChromeRenderTitlebar(QPainter& p, const Layout& L, const Skin& s, const TitlebarState& st,
                          const TagStrip* tags = nullptr);

/* 状态栏（xjs_statusbar.cpp）：顶部 1px 线 + panel 底 + 左段状态文字
   + 选中信息（现有版「已选中 N 项」accent 段 + 合计大小，紧跟状态文字之后）。
   errText 非空 = 搜索失败态：替换状态文字并用 hl 色画（现有版 xjs_statusbar.cpp 的
   g_errText 分支：同一槽位、按实际占用宽推进后续段） */
void StatusbarRender(QPainter& p, const Layout& L, const Skin& s, const QString& statusText,
                     int selCount = 0, const QString& selBytes = QString(),
                     const QString& hint = QString(), bool hintErr = false,
                     const QString& errText = QString(), int hoverBadge = -1);

/* 状态栏右端插件槽：读 plugins\*\manifest.json 的“状态栏”声明（按顺序），
   无插件目录时为空。返回该点命中的提示文本（空 = 未命中）。 */
QString StatusbarPluginTipAt(const Layout& L, const QPointF& pos);
/* 该点命中的插件槽下标（-1 = 未命中），悬停胶囊高亮用 */
int StatusbarPluginIndexAt(const Layout& L, const QPointF& pos);
/* 状态栏插件槽的几何事实源（绘制/命中/MCP layout 三处共用）：每个可见槽位的
   插件 id、命令 id、文字、提示与矩形（窗口逻辑像素，从右往左排）。 */
struct StatusSlot {
    QString pluginId;
    QString cmd;
    QString text;
    QString tip;
    QRectF rect;
};
QVector<StatusSlot> StatusbarPluginSlots(const Layout& L);
/* 命中状态栏插件槽：回插件 id 与该槽声明的命令 id；未命中返回 false */
bool StatusbarPluginAt(const Layout& L, const QPointF& pos,
                       QString* pluginId, QString* cmd);

/* 列区（xjs_columns.cpp）：表头 / 空态；sortField 非空 = 该列画排序箭头（现有版同口径） */
void ColumnsRenderHeader(QPainter& p, const Layout& L, const Skin& s, const ColumnGeom& g,
                         const QString& sortField = QString(), bool sortAsc = false,
                         const ColumnVisual* visual = nullptr);
/* 列单元格文本（绘制与双击自适应共用一个事实源；参照 XjsColTextOf） */
QString ColumnTextFor(const ColSpec& col, const RowInfo& rd, Engine& eng);
/* 空态副文案的混色段：accent=true 的段是模式名/分类名（现有版 NoMatchSub* 高亮 span） */
struct EmptySeg {
    QString text;
    bool accent = false;
};

/* tipKey/subKey 为空 = 用默认"输入关键词/欢迎语"（现有版空态分支在 M3 起按状态给文案）
   subSegs 非空时按段混色居中绘制，hintKey 非空时在副文案下再画一行提示（现有版 cy+100）。
   showScopeCta = 有搜索范围且是本帧无结果分支，按钮矩形回写 L.emptyScopeBtn（零 = 不画/不可点）。 */
void ColumnsRenderEmpty(QPainter& p, Layout& L, const Skin& s,
                        const QString& tipKey = QString(), const QString& subKey = QString(),
                        const QString& hintKey = QString(),
                        const QVector<EmptySeg>* subSegs = nullptr,
                        bool showScopeCta = false, bool scopeHover = false,
                        bool scopePress = false,
                        bool searchProgress = false, qreal progressFrac = 0.18,
                        bool suppressWelcome = false,
                        const QString& ctaTextOverride = QString());

/* 结果行（xjs_rows.cpp）：只画可见区间 + 纵向滚动条；行数据走 XjsSearchWindow::RowData
   的每窗缓存（参照 XjsEnsureRowData/g_rowCache），可见行 ≤ 60 时不再逐帧读引擎。 */struct RowViewState {
    const XjsSearchWindow* win = nullptr;   /* 行数据/高亮从这扇窗的每窗引擎取 */
    const int* ids = nullptr;
    int  count = 0;
    int  scrollTop = 0;
    int  selIndex = -1;
    const QSet<int>* selected = nullptr;   /* 多选集（现有版 XjsSelIsSelected 同义） */
    const QSet<int>* cutRows = nullptr;    /* 剪切待移动行（参照 g_cutSet，渲染尾段罩灰） */
    int  hoverRow = -1;
    int  viewMode = 1;                     /* 0 严密 / 1 紧凑 / 2 详情 */
    int  driveBar = 1;                     /* 0 禁用 / 1 跟随名称列 / 2 铺满（参照 driveBarMode） */
    bool vscrollVisible = false;
    bool contentSearch = false;            /* 内容搜索：行底多一条 22px 片段带 */
    /* 局部重画带（窗口 DIP，空 = 整行视口）：列表滚动只补画露出的一条时，
       把它裁到该带并只遍历带内行（图标可见区间仍按整视口记）。 */
    QRectF bandClip;
    /* 行画完后的外部叠加绘制 (插件 list.paint, scope=ROW): (painter, 行号, fileId, 行矩形) */
    std::function<void(QPainter&, int, int, const QRectF&)> onRowPaint;
};
void RowsRender(QPainter& p, const Layout& L, const Skin& s, const ColumnGeom& g, const RowViewState& st);
void GridRender(QPainter& p, const Layout& L, const Skin& s, const RowViewState& st);
/* 滚动条尾段（纵+横）：几何/渲染状态由窗口类持有 */
class XjsSearchWindow;
void ScrollbarsRender(QPainter& p, const XjsSearchWindow& w);

/* 预览面板（xjs_preview.cpp）：分隔条 + 面板底 + 头部 + 内容卡 + 底部两钮 */
class XjsSearchWindow;
void PreviewRender(QPainter& p, const Layout& L, const Skin& s, XjsSearchWindow& w);

} // namespace xjs
