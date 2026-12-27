#pragma once
/*
 * xjs_search_window.h — 一个搜索窗 = 一个实例（对应现有版的 XjsSearchWindow）
 *
 * 【纪律】窗口级状态一律是本类字段；禁止按 hwnd 建平行散表、禁止第二份窗口状态。
 * 【范围】布局/标题栏/输入/结果行/表头/空态/状态栏 + 悬停；菜单、预览在 M4/M5。
 */
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QPointF>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>
#include <utility>

#include "xjs_aggregation_preview.h"
#include "xjs_chrome.h"
#include "xjs_column_header_gesture.h"
#include "xjs_columns.h"
#include "xjs_dims.h"
#include "xjs_layout.h"
#include "xjs_list_scroll_state.h"
#include "xjs_markdown.h"
#include "xjs_navigation_state.h"
#include "xjs_preview_panel.h"
#include "xjs_rename_state.h"
#include "xjs_row.h"
#include "xjs_skin.h"
#include "xjs_search_chrome_hover.h"
#include "xjs_search_caret_state.h"
#include "xjs_search_edit_gesture.h"
#include "xjs_search_guide_state.h"
#include "xjs_search_list_feedback_state.h"
#include "xjs_search_plugin_panel_state.h"
#include "xjs_search_query_state.h"
#include "xjs_search_row_cache_state.h"
#include "xjs_search_results_state.h"
#include "xjs_search_window_frame_state.h"
#include "xjs_search_selection_state.h"
#include "xjs_search_sidebar_state.h"
#include "xjs_search_status_state.h"
#include "xjs_search_undo_state.h"
#include "xjs_sidebar_model.h"
#include "xjs_tags.h"
#include "xjs_text_edit_state.h"
#include "xjs_tick_anim.h"

class QKeyEvent;   /* RenameKey(QKeyEvent*) 只作形参：全局前置声明（Qt 类不在 xjs 命名空间） */

namespace xjs {

class Canvas;
class Engine;
struct AppWindowConfig;

/* 命中区（鼠标落点分类；窗口按钮由平台壳执行动作） */
enum class HitKind {
    None, Client, Caption, ListArea, StatusArea,
    Menu, Filter, FilterChip, FilterChipArrow, FilterScrollbar, ModeBtn, HistoryBtn, ClearBtn, Tag,
    WndPin, WndMin, WndMax, WndClose, Overflow, SearchBox,
    PreviewArea, PreviewResizer, PathBar
};

class XjsSearchWindow {
public:
    explicit XjsSearchWindow(const QString& title);

    /* 每窗结果对象：首窗回落到 App 的进程引擎，后续窗口由宿主注入独立 Engine */
    Engine& Eng() const;
    void SetEngine(Engine* e) { m_eng = e; }
    /* 每窗显示配置由宿主注入；未注入时回落到进程默认 */
    void SetConfig(AppWindowConfig* c) { m_cfg = c; }
    const AppWindowConfig& Cfg() const;
    void ApplyConfig(const AppWindowConfig& cfg);
    /* 每窗皮肤真值：本窗色板自持，不随其它窗口换肤/激活改变；绘制与浮层全部读这份 */
    void SetSkin(const Skin& s) { m_skin = s; }
    const Skin& SkinColors() const { return m_skin; }
    void RefreshPreviewSkin() { m_preview.RebuildMarkdown(*this); }
    /* 每窗列集：列表档/详情档各一套；列交互直接改这份，落盘由宿主档案接管 */
    const ColumnSet& Columns() const;
    ColumnSet& ColumnsMut();

    /* 一帧的绘制编排：背景 → 标题栏 → 列表区 → 状态栏 */
    void Paint(Canvas& c);


    /* 实参 = 窗口客户区实际 DIP；内部内容坐标 = 实际 / 页面缩放（参照 XSF 的 zoom 口径） */
    void SetSizeDip(int w, int h);
    int  WidthDip() const { return m_frame.WidthDip(); }
    int  HeightDip() const { return m_frame.HeightDip(); }
    /* 页面缩放（十分之一档，5..20；参照 XjsApplyZoom）。只改内容坐标空间，窗口尺寸不动。 */
    qreal UiZoom() const;
    void RelayoutForZoom();

    const QString& Title() const { return m_frame.Title(); }
    void SetTitle(const QString& t) { m_frame.SetTitle(t); }
    const Layout& CurrentLayout() const { return m_L; }

    /* 悬停：返回 true 表示悬停态变了（调用方决定要不要重绘） */
    bool UpdateHover(const QPointF& posDip);
    void ClearHover();
    /* 空态“打开搜索范围设置”按钮按下：与悬停同住一窗，绘制按参照 hot=hover||press */
    bool EmptyScopePress() const { return m_chromeHover.EmptyScopePress(); }
    void SetEmptyScopePress(bool on) { m_chromeHover.SetEmptyScopePress(on); }

    HitKind HitTest(const QPointF& posDip) const;

    void SetTopmost(bool on) { m_frame.SetTopmost(on); }
    bool Topmost() const { return m_frame.Topmost(); }
    void SetMaximized(bool on) { m_frame.SetMaximized(on); }
    bool Maximized() const { return m_frame.Maximized(); }

    /* 搜索框聚焦底加深（现有版 g_searchFocused 同义）；返回 true = 变了 */
    bool SetSearchFocused(bool on);
    bool SearchFocused() const { return m_frame.SearchFocused(); }

    /* ---- 自绘输入（现有版 XjsLineEdit 的语义子集；IME 见 SetPreedit/CommitPreedit）---- */
    const QString& Text() const { return m_textEdit.text; }
    void SetText(const QString& t, bool selectAll = false);
    /* 只换尾区文字，保留已有胶囊链（@ 菜单插入模板 / 就地清尾用） */
    void SetTailText(const QString& t);
    void InsertText(const QString& t);
    void SetPreedit(const QString& p);
    void CommitPreedit();
    bool HasPreedit() const { return !m_textEdit.preedit.isEmpty(); }
    void Backspace();
    void DeleteForward();
    void MoveCaret(int delta, bool extend);
    void MoveCaretEdge(bool toEnd, bool extend);
    /* Ctrl+←/→ = 按词跳；Ctrl+Backspace/Delete = 删到词边界（原生 EDIT 同义） */
    void MoveCaretWord(bool left, bool extend);
    void DeleteWord(bool forward);
    void SelectAll();
    void ClearSelection();
    bool HasSelection() const { return m_textEdit.selStart >= 0 && m_textEdit.selEnd > m_textEdit.selStart; }
    /* 整条链被选中 = 链上有胶囊且尾区处于整体选中态（含尾区为空时 0..0），
       与现有版 XjsSearchChainSel 同一个从选区现推的派生判据，不另存选中标志 */
    bool ChainSelected() const;
    int  CaretPos() const { return m_textEdit.caret; }
    QString SelectedText() const;
    void SetCaretOn(bool on) { m_caretState.SetOn(on); }
    bool CaretOn() const { return m_caretState.On(); }
    /* 光标是否可显（现有版“编辑权”口径：窗口激活即闪，不随键盘路由焦点熄灭） */
    void SetCaretActive(bool on) { m_caretState.SetActive(on); }
    bool CaretActive() const { return m_caretState.Active(); }
    /* 窗口激活态（宿主 ActivationChange 每帧同步一次）：只影响标题栏 Mac 风格三圆的着色 */
    void SetTitlebarActive(bool on) { m_titlebarActive = on; }
    /* 窗口按钮按下态（宿主 mousePress/mouseRelease 同步）：Mac 风格三圆按住压暗，松开即恢复。
       传 HitKind，只认 WndPin/WndMin/WndMax/WndClose；返回值 = 状态是否真的变了（宿主据此决定重绘） */
    bool SetPressedHit(HitKind hit);

    /* ---- 编辑区鼠标手势（现有版 XjsLineEdit.MouseDown/Move/Up/DoubleClick 同构） ----
       点选定位 + 按住拖选 + Shift 扩展 + 双击选词。按下不成选区：锚点先挂起，
       第一次真的移动才落成选区（拖回起点仍算无选区，参照 2026-10-19 口径）。 */
    int    EditIndexAt(const QPointF& pt) const;
    void   EditMouseDown(const QPointF& pt, bool shift);
    void   EditMouseMove(const QPointF& pt);
    void   EditMouseUp();
    void   EditDoubleClick(const QPointF& pt);
    void   EnsureEditCaretVisible();
    /* 搜索框插入点几何（内容 DIP）：与 ChromeRenderTitlebar 画文字同源（左内距 2 + 横向滚动）。
       宿主的光标补画与 IME 候选窗都读这一份，禁止各自拿 editRect.left() 现算。 */
    QRectF EditCaretRect() const;
    /* 就地编辑值非法/字段未开启（错误红字态）：宿主补画光标按它切 err 色 */
    bool EditValueError() const;

    /* ---- 行悬停拖尾（现有版 XjsListHoverChanged/Alpha：280ms 线性衰减，量化 1/12） ---- */
    qreal  HoverAlpha(int idx) const;
    bool   HoverFadeTick();   /* 拖尾推进（宿主 30ms 定时器调）；假 = 拖尾已空可摘表 */

    /* ---- 框选橡皮筋（现有版 g_marqueeRect：1px accent 描边 + 淡底，渲染尾段画） ---- */
    void   SetMarqueeRect(const QRectF& r, bool moved) { m_listFeedback.SetMarqueeRect(r, moved); }
    QRectF MarqueeRect() const { return m_listFeedback.MarqueeRect(); }
    bool   MarqueeMoved() const { return m_listFeedback.MarqueeMoved(); }
    /* 框选行集重放（参照 XjsApplyMarquee：清空+span 逐行加，每帧重放不做差集；组行跳过）。
       主选中项不动 = 预览冻结（参照 XjsMarqueeMoved 闸：拖动期预览不逐帧重载） */
    void   ApplyMarqueeSpans(const QVector<QPair<int,int>>& spans);
    /* 松开补刷终态：主选中项落到最终框选结果（不动行集；-1 = 清预览） */
    void   SetSelIndexKeepRows(int idx);

    /* ---- 行内重命名（参照 xjs_util.cpp XjsRenameStart/Finish/Undo/Render 全套） ----
       编辑状态每窗一份；提交 = 校验 + FileOpsPort::Rename（平台适配 MoveFileW），引擎 USN 同步自动跟进；
       撤销栈按「新路径 → 旧路径」回退（MoveFileW 不注册 shell 撤销事件）。 */
    bool   RenameActive() const { return m_rename.Active(); }
    bool   RenameHasSelection() const { return m_renEdit.HasSelection(); }
    int    RenameTargetIdx() const { return m_rename.TargetIndex(); }
    bool   RenameUndoPending() const { return m_rename.UndoPending(); }
    int    RenameCaretPos() const { return m_renEdit.caret; }
    const QString& RenameText() const { return m_renEdit.text; }
    bool   RenameStart(int idx);            /* 假 = 驱动器/组行/无效行自拒（调用方按需提示） */
    bool   RenameFinish(bool commit);       /* 假 = 校验/改名失败留在编辑态（错误文案已置） */
    /* 按文件ID执行改名（整块自绘页输入卡复用这套校验/改名/状态栏/撤销栈；失败回 *why） */
    bool   RenameApply(int fileId, const QString& newName, QString* why = nullptr);
    void   RenameUndo();                    /* Ctrl+Z：栈尾回退，失败不弹栈不跳过 */
    void   RenameCancel() { RenameFinish(false); }
    QRectF RenameRect() const;              /* 编辑框矩形（名称列锚定；滚出视口仍算得出） */
    void   RenameRender(QPainter& p) const; /* 框 + 文本 + 选区 + 光标 + 占位符（裁剪内部自管） */
    /* 编辑态键路由：Enter=提交 Esc=取消，其余（方向/Home/End/Backspace/Del/Ctrl+A,C,V/字符）归编辑框；
       Tab 跳行需要滚动，由宿主在调本函数前拦。返回 真=已吞 */
    bool   RenameKey(QKeyEvent* ev);
    void   RenameInputText(const QString& t);     /* 键盘字符/IME commitString 统一入口 */
    void   RenameSetPreedit(const QString& p) { m_renEdit.preedit = p; RenameEnsureCaretVisible(); }
    void   RenameBlinkTick() { m_renEdit.caretOn = !m_renEdit.caretOn; }
    bool   RenameCaretOn() const { return m_renEdit.caretOn; }
    void   RenameEnsureCaretVisible();
    void   RenameMouseDown(const QPointF& pt, bool shift);
    void   RenameMouseMove(const QPointF& pt);
    void   RenameMouseUp();
    void   RenameDoubleClick(const QPointF& pt);
    bool   RenameDragging() const { return m_rename.Dragging(); }
    /* 编辑框右键菜单动作（参照 XjsShowRenameBoxMenu：剪切/复制/粘贴/全选/删除） */
    void   RenameEditCopy();
    void   RenameEditCut();
    void   RenameEditPaste();
    void   RenameEditSelectAll();
    void   RenameEditDelete();
    void   RenameSnapshotUndo();            /* 编辑框文字单级撤销快照（参照 XjsLineEdit::SnapshotUndo） */
    void   RenameUndoText();                /* 编辑态 Ctrl+Z：恢复最近一次文字改动前快照 */

    /* ---- 会话导航栈（参照 xjs_engine.cpp:593-770：每窗会话态，不落盘） ---- */
    void   NavCommit(const QString& word) { m_nav.Commit(word); }   /* 提交型搜索记账：截断前进/相邻去重/上限 200 */
    int    NavPos() const { return m_nav.Pos(); }
    bool   NavJumping() const { return m_nav.Jumping(); }
    void   SetNavJumping(bool on) { m_nav.SetJumping(on); }
    QString NavPeek(int dir) { return m_nav.Peek(dir); }             /* 返回 dir 方向的目标词（不到头才非空；游标推进由 NavGo 管） */
    void   NavStep(int dir) { m_nav.Step(dir); }

    /* ---- 搜索历史（每窗每模式档；存储上限 1000，菜单显示 14） ---- */
    void   AddHistoryAt(int mode, const QString& text);
    const QStringList& HistoryBucket(int mode) const { return m_query.HistoryBucket(mode); }
    void   SetHistoryAll(const QStringList* h);
    void   ClearHistoryAt(int mode) { m_query.ClearHistoryAt(mode); }
    /* 落账词（链/整串）取词口径：有链取链文本，否则取框内文字 */
    QString HistWord() const { return QString(HasTags() ? ChainText() : Text()).trimmed(); }

    /* ---- 托管标签链（搜索框胶囊） ---- */
    TagStrip& Tags() { return m_tags; }
    const TagStrip& Tags() const { return m_tags; }
    /* 插件 API 直接改 Tags().items 后，胶囊几何要跟着重排；否则会话里已经有条件、
       搜索框却还按旧（空）布局画，表现为“点了快捷条件没立刻出现胶囊”。 */
    void RefreshTagsLayout() { RecomputeLayout(); }
    /* 按当前数据库已开启字段刷新每颗胶囊的 fieldOff（参照 XjsHostedRefreshFieldOff：
       每次执行前对一次；字段勾回来/重建索引后红字要能自己消失）。 */
    void SyncTagFields();
    bool HasTags() const { return !m_tags.items.isEmpty() || m_tags.editIndex >= 0; }
    bool IsEditingTag() const { return m_tags.editIndex >= 0; }
    /* 输入框末尾正好是 `@别名:` → 切一颗空胶囊并展开（尾区文字留在 stash） */
    bool TakeOpenTagAtEnd();
    /* 收口当前展开的胶囊；cancel = Esc 还原；返回 true = 链变了 */
    bool CloseTagEdit(bool cancel);
    /* 回车/失焦：把文字里所有 `@别名:值` 提交成胶囊 */
    bool CommitInlineTags();
    /* 就地编辑期把当前文字同步回链上那颗；一句话档按当前半句实时重建生成物（边打边搜）。
       返回 true = 链/胶囊尺寸变了（调用方无需再等回车）。 */
    bool SyncLiveEdit();
    /* 链 + 当前文字 → 引擎多重搜索 JSON（空 = 没有可执行阶段） */
    QString QueryJson(QString* error) const;
    QString ChainText() const;
    int  TagIndexAt(const QPointF& pt, bool* closeHit = nullptr) const;
    void SetTagHover(int index, bool closeHit);
    void RemoveTag(int index);
    /* 成段摘胶囊 / 清整链的唯一入口（内部重算布局）；宿主别直接摸 TagStrip 的 RemoveRange/Clear */
    void RemoveTagRange(int lo, int hi);
    void ClearTags();
    /* 整条链取走（剪切/删除）：清全部胶囊 + 尾区文字，记一帧撤销并重算布局 */
    void TakeChain();
    void OpenTagEdit(int index);
    /* 回归设施：抓帧时直接摆一条链（不出现在正常交互路径） */
    void DevAddTag(int dim, const QString& value);
    void DevExpandAiLast();

    /* ---- 搜索框撤销（参照 XjsSearchUndoRecord/XjsSearchUndo：打字与胶囊同一条栈） ----
       帧 = 框内文字 + 光标 + 整条胶囊链（含编辑态）；所有会改形状的入口在动手前记一帧，
       相同指纹不重记。Ctrl+Z 回上一帧（宿主负责按还原后的形状重跑查询）。 */
    void UndoRecord();
    bool UndoOnce();                 /* 真 = 已回到上一帧（假 = 没有更早的一帧） */

    /* ---- 结果行 / 滚动 / 选中 ---- */
    int    RowCount() const { return m_results.Count(); }
    qreal  RowHeight() const;
    int    GridCols() const;
    int    MaxScroll() const;
    int    ScrollTop() const { return m_scroll.ScrollTop(); }
    void   SetScroll(int px);
    void   ScrollBy(int dy);

    /* 滚动条：几何由窗口类算（渲染/命中/拖拽三处同源，现有版 XjsV/HThumbGeom） */
    struct ScrollGeom {
        QRectF track;
        QRectF thumb;
        qreal  maxScroll = 0;
    };
    bool   HScrollVisible() const;
    bool   VScrollVisible() const;
    bool   VScrollGeom(ScrollGeom* g) const;
    bool   HScrollGeom(ScrollGeom* g) const;
    qreal  HScroll() const { return m_scroll.HScroll(); }
    void   SetHScroll(qreal px);
    void   ScrollHBy(qreal dx);
    qreal  MaxHScroll() const;

    /* 下方分类栏横向滚动：布局只读 m_scroll.FilterScroll()，拖动/滚轮都经这个入口 */
    bool   FilterScrollGeom(ScrollGeom* g) const;
    qreal  FilterScroll() const { return m_scroll.FilterScroll(); }
    void   SetFilterScroll(qreal px);
    void   ScrollFilterBy(qreal dx);
    bool   FilterScrollDragging() const { return m_scroll.FilterScrollDragging(); }
    void   SetFilterScrollDragging(bool v) { m_scroll.SetFilterScrollDragging(v); }
    qreal  ListViewHeight() const;       /* 行视口高：横条可见时底部扣掉横轨带 */
    QRectF RowClipRect() const;          /* 行内容裁剪区：扣除可见纵/横滚动条带 */
    int    ScrollbarHover() const { return m_scroll.ScrollbarHover(); }
    void   SetScrollbarHover(int v) { m_scroll.SetScrollbarHover(v); }
    int    StatusHover() const { return m_statusHover; }   /* 状态栏插件槽悬停下标（-1 = 无） */
    bool   VScrollDragging() const { return m_scroll.VScrollDragging(); }
    bool   HScrollDragging() const { return m_scroll.HScrollDragging(); }
    void   SetScrollbarDragging(bool v, bool h) { m_scroll.SetScrollbarDragging(v, h); }
    int    ScrollbarHoverAt(const QPointF& pt) const;

    int    RowAtPoint(const QPointF& pt) const;
    /* 显示行 idx 的行矩形（窗口 DIP；与 RowsRender 的 row 同源；网格档 = 该格矩形）与 fileId */
    QRectF RowRectForIndex(int idx) const;
    int    RowFileIdAt(int idx) const;
    bool   ListContains(const QPointF& pt) const { return m_L.list.contains(pt); }
    void   SetHoverRow(int idx);
    int    HoverRow() const { return m_listFeedback.HoverRow(); }
    void   SetSelectedIndex(int idx);            /* 单选：清空选中集后选中 idx */
    int    SelectedIndex() const { return m_selection.SelIndex(); }
    int    SelectedFileId() const;
    /* 键盘焦点行（与选中集分离：Ctrl+方向只移焦点，Ctrl+Space 再切换该行勾选） */
    void   SetFocusRow(int idx);
    int    FocusRow() const { return m_selection.FocusRow(); }
    void   SetResults(const QVector<int>& ids);
    /* 普通结果不把整份文件 ID 复制进 UI：只给结果数，行号→ID 现问引擎。 */
    void   SetEngineResults(int count, std::function<int(int)> idAt);
    /* 慢查询增量：只改结果数，行 ID 仍现问引擎（不复制新增行 ID 表）。 */
    void   GrowEngineResults(int count);
    bool   EngineResultBacked() const { return m_results.EngineBacked(); }
    /* 查询提交前只拷当前可见行 ID，避免空窗闪烁；新结果到达即释放。 */
    void   FreezeVisibleResults();
    void   SetSearchProgress(int scanned, int total, int found);
    void   SetSearchMark(bool on) { m_searchStatus.SetSearchMark(on); }
    bool   SearchMark() const { return m_searchStatus.SearchMark(); }
    const QVector<int>& Ids() const { return m_results.Ids(); }   /* 仅本地行源；普通结果用 IdAt */
    int    IdAt(int row) const { return m_results.IdAt(row); }
    ResultIdLookup ResultIds() const { return m_results.Lookup(); }
    int    FileIdOfRow(int row) const { return m_results.IdAt(row); }
    /* 行数据缓存（参照现有版 XjsEnsureRowData/g_rowCache）：按行号缓存、按 fileId 校验；
       宿主每次重绘不再为每个可见行走一遍 xjs_db_GetName/GetAlias/GetParentDirectory 与驱动器 QStorageInfo。 */
    RowInfo RowData(int idx) const;
    void    ClearRowCache();
    /* D-450：只作废指定文件的行缓存（同步通知按文件ID来，改名/修改只涉及几条）；
       比 ClearRowCache 便宜得多，重绘时只有命中行需要重取引擎数据。 */
    void    InvalidateRowCacheForIds(const QSet<int>& ids);
    /* FileId → 当前显示行号（引擎结果二分；聚合树本地拼装行回退扫描 m_results.Ids()）。
       结果集换血后按文件ID重映射选中/主选中/焦点/悬停的唯一入口（参照 SDK 按文件ID存选中） */
    int    RowOfFileId(int fileId) const;
    /* 选中行是否已与引擎当前索引错位：数量不变的同步（删一个又加一个/重排）
       也要触发一次按文件ID换血，否则行号仍指着旧位置（选中漂到别的文件上）。 */
    bool   SelectionDrifted() const;
    /* 焦点行的文件ID快照（选定那一刻记的；换血前读它，别拿新结果里的旧行号现问） */
    int    SelectionFocusFileId() const { return m_selection.FocusId(); }

    /* 多选（资源管理器口径）：Ctrl 点切换、Shift 点连选、Ctrl+A 全选、Esc 清空 */
    void   ToggleSelected(int idx);
    void   SelectRange(int from, int to);
    void   SelectAllRows();
    void   ClearRowSelection();
    bool   IsRowSelected(int idx) const { return m_selection.Rows().contains(idx); }
    int    SelCount() const { return m_selection.Rows().size(); }
    /* 选中统计（参照 XjsSelStatsGet）：条数 + 文件大小合计 + 目录/文件计数；
       >10,000 只报条数（dirs/files/bytes 为 0），≤10,000 计算并缓存（脏标志+80ms 节流）。 */
    void   SelStatsNow(int* count, qint64* bytes, int* files, int* dirs);
    int    PrimaryRow() const { return m_selection.SelIndex(); }
    const QSet<int>& SelectedRows() const { return m_selection.Rows(); }
    /* 剪切灰显（参照 g_cutSet）：按行号记，结果集换血/聚合展开/外部剪贴板替换/Esc 首级清 */
    const QSet<int>& CutRows() const { return m_selection.CutRows(); }
    void   SetCutRows(const QSet<int>& rows) { m_selection.CutRows() = rows; }
    void   ClearCutRows() { m_selection.CutRows().clear(); }
    void   PruneSelection();
    void   DevSelectRow(int idx);     /* 回归设施：直接置单选行（抓预览帧用） */
    void   DevSelectRowNamed(const QString& name);

    /* 表头：命中的列下标（-1 = 不在表头/无列）。排序态以引擎结果对象为准，
       这里只存"当前列 + 方向"用于画箭头。 */
    int    HeaderColumnAt(const QPointF& pt) const;
    /* 列交互（参照 xjs_list.cpp 的 XjsHitTestColHandle/XjsListMouseDown/Move/Up）：
       状态在本窗；宿主转事件，成功提交后调 PersistConfig。 */
    int    ColumnHandleAt(const QPointF& pt) const;
    int    ColumnHover() const { return m_colHeader.Hover(); }
    void   SetColumnHover(int idx) { m_colHeader.SetHover(idx); }
    bool   ColumnResizeStart(const QPointF& pt);
    bool   ColumnResizeMove(const QPointF& pt);
    void   ColumnResizeEnd();
    bool   ColumnResizing() const { return m_colHeader.Resizing(); }
    bool   ColumnPressStart(const QPointF& pt);
    bool   ColumnPressMove(const QPointF& pt);
    void   ColumnCancelGesture();
    bool   ColumnGestureActive() const { return m_colHeader.Active(); }
    /* >=0 = 松开且未拖动，按该可见列排序；-1 = 已完成换位；-2 = 无待定手势 */
    int    ColumnPressEnd();
    bool   ColumnAutoFit(int visIdx);
    void   SetSortState(const QString& field, bool asc) { m_results.SetSortField(field); m_results.SetSortAsc(asc); }
    const QString& SortField() const { return m_results.SortField(); }
    bool   SortAsc() const { return m_results.SortAsc(); }

    /* 视图档位（0 严密 / 1 紧凑 / 2 详情 / 3 中图标 / 4 大图标；网格绘制见 xjs_rows.cpp GridRender） */
    void   SetViewMode(int m);
    int    ViewMode() const { return m_in.viewMode; }
    /* 最近一帧渲染的可见行区间（渲染帧回写，现有版 w->visFirst/visLast 同义；
       异步图标闸门在引擎线程按它拒绝屏外请求，只读不加锁） */
    void SetVisRange(int first, int last) const { m_results.SetVisRange(first, last); }
    int  VisFirst() const { return m_results.VisFirst(); }
    int  VisLast() const { return m_results.VisLast(); }

    /* 搜索模式（0 通配符 / 1 正则 / 2 SQL / 3 Lua 过滤 / 4 Lua 执行） */
    void SetMode(int m) { m_query.SetMode(m); m_tags.hostMode = m; }
    int  Mode() const { return m_query.Mode(); }
    void SetContentSearch(bool on) { m_query.SetContentSearch(on); }
    /* 只读“搜索对象”开关本身（不含链上的内容胶囊）；新窗跟随主窗时用它，
       不能读 ContentSearch() —— 那会把主窗的临时胶囊状态也带过去 */
    bool ContentSearchSetting() const { return m_query.ContentSearchSetting(); }
    bool ContentSearch() const {
        if (m_query.ContentSearchSetting()) return true;
        for (const InputTag& t : m_tags.items)
            if (t.dim == TD_CONTENT && !t.value.trimmed().isEmpty()) return true;
        return false;
    }

    /* 搜索历史（每窗、按模式分档；现有版 XjsSearchWindow::history） */
    void AddHistory(const QString& text);
    const QStringList& History() const { return m_query.History(); }
    void ClearHistory() { m_query.ClearHistory(); }
    void ClearAllHistory();

    /* ---- 预览面板（现有版 preview 域子集） ---- */
    using PreviewData = xjs::PreviewData;
    bool PreviewVisible() const { return m_preview.Visible(); }
    void SetPreviewVisible(bool on);
    /* 预览可见性变化钩子：宿主用它关闭接管型插件面板（UI 层不依赖插件宿主）。 */
    void SetPreviewVisibleHook(std::function<void(bool)> hook) { m_previewVisibleHook = std::move(hook); }
    /* 插件列表绘制桥 (list.paint): 宿主注入; scope 0=整块图表视图 1=行; 返回非 0 = 画了内容。
       UI 层不依赖插件宿主 —— 与预览钩子同一套窄口。
       scrollY = 整块自绘页当前滚动偏移 (DIP; 行模式恒 0); contentH = 整块自绘页声明的内容总高
       (宿主传给插件 ops->SetContentHeight 收集, 插件没声明 = 0 → 按视口缩放无滚动条)。 */
    using ListPaintHook = std::function<int(QPainter&, int, int, int, const QRectF&, qreal scrollY,
                                             qreal* contentH, bool* viewportLocal)>;
    void SetListPaintHook(ListPaintHook hook) { m_listPaintHook = std::move(hook); }
    bool HasListPaintHook() const { return bool(m_listPaintHook); }
    /* 预览面板/侧栏等非列表区域的插件绘制入口 (scope 见 XjsPaintOps::Scope: 3=预览内容区 4=侧栏);
       画布 = bounds (DIP, 对应区域窗口坐标), 无滚动。返回非 0 = 有插件接管该区域。 */
    int PaintPluginScope(QPainter& p, int scope, const QRectF& bounds) {
        if (!m_listPaintHook || bounds.width() <= 0 || bounds.height() <= 0) return 0;
        return m_listPaintHook(p, scope, -1, -1, bounds, 0, nullptr, nullptr);
    }
    /* 上一帧预览内容区是否由插件画出 (list.paint scope=PREVIEW)：决定预览画布是否向插件转发指针事件。 */
    bool PluginPreviewPainted() const { return m_pluginPreviewPainted; }
    void SetPluginPreviewPainted(bool on) { m_pluginPreviewPainted = on; }
    /* 整块图表视图开关 (每窗瞬态; 宿主 ☰ 菜单切换; 仅 list.paint 插件可用时开启) */
    void SetChartView(bool on) {
        m_chartView = on;
        if (!on) {
            m_chartScrollY = 0;
            m_chartContentH = 0;
            m_chartViewportLocal = false;
            m_chartSbHover = false;
            m_chartSbDrag = false;
        }
    }
    bool ChartView() const { return m_chartView; }
    /* 整块自绘页滚动 (list.paint scope=BLOCK, 脚本 SetContentHeight > 视口高时):
       内容坐标 = 视口坐标 + ChartScrollY(); 宿主按 scrollY 平移绘制并叠画右侧滚动条。 */
    qreal ChartScrollY() const { return m_chartScrollY; }
    qreal ChartContentH() const { return m_chartContentH; }
    bool  ChartViewportLocal() const { return m_chartViewportLocal; }
    qreal ChartMaxScroll() const;
    bool  ChartScrollable() const;
    bool  ChartScrollGeom(ScrollGeom* g) const;
    void  SetChartScrollY(qreal y);   /* 夹到 [0, ChartMaxScroll()] */
    bool  SetChartScrollbarActive(bool hover, bool drag);   /* 返回是否有变化 (调用方据此 update) */
    bool  ChartScrollbarHover() const { return m_chartSbHover; }
    bool  ChartScrollbarDrag() const { return m_chartSbDrag; }
    /* 预览几何（宽度/布局）变化钩子：面板接管中据此派发 RESIZE，插件按新尺寸重交位图。 */
    void SetPreviewGeometryHook(std::function<void()> hook) { m_previewGeometryHook = std::move(hook); }
    int  PreviewWidth() const { return m_preview.Width(); }
    void SetPreviewWidth(int w);
    void TogglePreviewWidth();
    bool PreviewLocked() const { return m_preview.Locked(); }
    void TogglePreviewLock() { m_preview.ToggleLock(); }
    int  PreviewFileId() const;
    int  PreviewScroll() const { return m_preview.Scroll(); }
    void PreviewScrollBy(int lines);
    bool PreviewPageBy(int dir) { return m_preview.PageBy(dir, *this); }
    bool PreviewScrollbarHoverAt(const QPointF& pt) const { return m_preview.ScrollbarHoverAt(pt, *this); }
    int  PreviewScrollbarTrackDir(const QPointF& pt) const { return m_preview.ScrollbarTrackDir(pt, *this); }
    bool PreviewScrollbarPageFromTrack(int dir, const QPointF& pt) { return m_preview.ScrollbarPageFromTrack(dir, pt, *this); }
    bool PreviewScrollbarPress(const QPointF& pt) { return m_preview.ScrollbarPress(pt, *this); }
    quint64 PreviewScrollbarKey() const { return m_preview.Key(); }
    void PreviewScrollbarDrag(const QPointF& pt) { m_preview.ScrollbarDragTo(pt, *this); }
    void PreviewScrollbarRelease() { m_preview.ScrollbarRelease(); }
    bool PreviewScrollbarDragging() const { return m_preview.ScrollbarDragging(); }
    bool PreviewScrollbarHover() const { return m_preview.ScrollbarHover(); }
    bool PreviewDragging() const { return m_preview.Dragging(); }
    void SetPreviewDragging(bool on) { m_preview.SetDragging(on); }
    int  PreviewHover() const { return m_preview.Hover(); }
    bool PreviewResizerHover() const { return m_preview.ResizerHover(); }
    void SetPreviewResizerHover(bool on) { m_preview.SetResizerHover(on); }
    /* 预览命中：1=关闭 2=宽窄 3=锁定 7=定位 8=打开；0=无。resizer 单独用 PreviewResizerHit */
    int  PreviewCommandAt(const QPointF& pt) const;
    bool PreviewResizerHit(const QPointF& pt) const;

    /* 插件接管预览面板（SDK v4 Panel*）：插件提供位图，宿主不再画内置内容 */
    void PluginPanelBegin();
    void PluginPanelEnd();
    bool PluginPanelActive() const { return m_pluginPanel.Active(); }
    void PluginPanelSetImage(const QImage& img);
    const QImage& PluginPanelImage() const { return m_pluginPanel.Image(); }

    /* preview 接管（P2）：与 preview-panel 是两条独立通道。
       Begin 后 PreviewPrepare 不再读内置文件；插件交付的位图/文本直接走内置渲染管线。 */
    void PreviewPluginBegin(int requestId, int fileId);
    void PreviewPluginEnd();
    bool PreviewPluginActive() const { return m_preview.PluginActive(); }
    int  PreviewPluginRequest() const { return m_preview.PluginRequest(); }
    int  PreviewPluginFile() const { return m_preview.PluginFile(); }
    void PreviewPluginSetImage(int requestId, const QImage& img);
    void PreviewPluginSetText(int requestId, const QString& text);
    const QImage& PreviewPluginImage() const { return m_preview.PluginImage(); }

    /* 分组图表（预览面板无单文件可预览时）：口径 / 包含其他 / 命中区由渲染帧记账 */
    int  AggChartMetric() const { return m_aggPreview.Metric(); }
    void SetAggChartMetric(int m) { m_aggPreview.SetMetric(m); }
    bool AggChartIncludeOther() const { return m_aggPreview.IncludeOther(); }
    void ToggleAggChartIncludeOther() { m_aggPreview.ToggleIncludeOther(); }
    int  AggExpandedCount() const { return m_aggPreview.ExpandedCount(); }
    void SetAggExpandedCount(int n) { m_aggPreview.SetExpandedCount(n); }
    void SetAggExpandedGroups(const QSet<int>& g) { m_aggPreview.SetExpandedGroups(g); }
    bool AggGroupExpanded(int g) const { return m_aggPreview.GroupExpanded(g); }
    int  AggChartHoverGroup() const { return m_aggPreview.HoverGroup(); }
    QRectF AggChartPie() const { return m_aggPreview.Pie(); }
    int  AggChartRowsCap() const { return m_aggPreview.RowsCap(); }
    void AggChartBeginHits() { m_aggPreview.BeginHits(); }
    void AggChartAddTab(const QRectF& r, int metric) { m_aggPreview.AddTab(r, metric); }
    void AggChartAddLegend(const QRectF& r, int group) { m_aggPreview.AddLegend(r, group); }
    void AggChartSetPie(const QRectF& r, int rowsCap) { m_aggPreview.SetPie(r, rowsCap); }
    void AggChartSetOtherBox(const QRectF& r) { m_aggPreview.SetOtherBox(r); }
    void AggChartSetArea(const QRectF& r) { m_aggPreview.SetArea(r); }
    int  AggChartLegendGroupAt(const QPointF& pt) const;
    int  AggChartPieGroupAt(const QPointF& pt) const;
    int  AggChartTabAt(const QPointF& pt) const;
    int  AggChartPick() const { return m_aggPreview.Pick(); }
    void SetAggChartPick(int g) const { m_aggPreview.SetPick(g); }
    bool AggChartOtherBoxAt(const QPointF& pt) const { return m_aggPreview.OtherBoxAt(pt); }
    bool AggChartAreaAt(const QPointF& pt) const { return m_aggPreview.AreaAt(pt); }
    /* 惰性装载（Paint 每帧调一次；目标/尺寸没变直接命中缓存） */
    void PreviewPrepare();
    bool PreviewPending() const { return m_preview.Pending(); }
    /* 预览内容版本号：每次真正落地新内容（含续载/换文件/清空）递增。
       宿主轮询用它判断「这一拍有没有变化」，没变化就不整窗 update。 */
    quint64 PreviewVersion() const { return m_preview.Version(); }
    const PreviewData& PreviewCurrent() const { return m_preview.Data(); }
    int  PreviewRot() const { return m_preview.Rot(); }
    void RotatePreview(int quarterDelta) { m_preview.Rotate(quarterDelta); }
    /* 图片预览缩放（Ctrl/普通滚轮）：0 = 适应；>0 = 相对原图的绝对比例（0.05..4，参照 s_imgZoom）。
       适应比例由渲染帧现算并回写，滚轮从它起步；缩放溢出由预览内容区裁剪；换文件复位适应。 */
    bool  PreviewImageActive() const { return m_preview.ImageActive(); }
    qreal PreviewZoom() const { return m_preview.Zoom(); }
    void  PreviewSetFitBase(qreal b) { m_preview.SetFitBase(b); }
    void  PreviewZoomBy(int dir) { m_preview.ZoomBy(dir); }
    void  PreviewReleaseBuffers() { m_preview.ReleaseBuffers(); }

    /* ---- 状态栏 ---- */
    void SetShowSidebar(bool on) { m_in.showSidebar = on; RecomputeLayout(); }
    bool ShowSidebar() const { return m_in.showSidebar; }
    void SetPluginSidebar(const QVector<PluginSidebarGroup>& groups) {
        m_sidebar.SetGroups(groups);
    }
    const QVector<PluginSidebarGroup>& PluginSidebar() const { return m_sidebar.Groups(); }
    /* 拖入侧栏的视觉状态（armed = 本窗能收，group/item = 当前指针压住的落点；
       -1/-1 = 还没压到可落项，整条可收组压淡底）。只在交互层写，渲染层只读。 */
    void SetPluginSidebarDropState(bool armed, int group, int item) {
        m_sidebar.SetDropState(armed, group, item);
    }
    bool PluginSidebarDropArmed() const { return m_sidebar.DropArmed(); }
    int  PluginSidebarDropGroup() const { return m_sidebar.DropGroup(); }
    int  PluginSidebarDropItem() const { return m_sidebar.DropItem(); }
    bool PluginSidebarItemHit(const QPointF& pt, int* group, int* item) const;
    int  PluginSidebarHeadAt(const QPointF& pt) const;   /* 标题行命中组号；-1 = 不在标题上 */
    int  PluginSidebarHoverGroup() const { return m_sidebar.HoverGroup(); }
    int  PluginSidebarHoverItem() const { return m_sidebar.HoverItem(); }
    int  PluginSidebarHoverHead() const { return m_sidebar.HoverHead(); }
    bool PluginSidebarHoverClose() const { return m_sidebar.HoverClose(); }
    bool PluginSidebarHoverCta() const { return m_sidebar.HoverCta(); }
    bool PluginSidebarHoverThumb() const { return m_sidebar.HoverThumb(); }
    /* 侧栏滚动：内容高/可滚量/右缘 thumb 与渲染同一套算式；wheel 每格 3 行 */
    qreal SidebarContentHeight() const;
    qreal SidebarMaxScroll() const;
    qreal SidebarScroll() const { return m_sidebar.Scroll(); }
    void  ClampSidebarScroll();
    void  SidebarWheel(int delta);
    bool  SidebarThumbPress(const QPointF& pt);
    bool  SidebarThumbMove(const QPointF& pt);
    bool  SidebarThumbRelease();
    bool  SidebarThumbDragging() const { return m_sidebar.ThumbDragging(); }
    void SetSidebarWidth(int w);
    bool SidebarResizerHit(const QPointF& pt) const;
    bool SidebarResizerHover() const { return m_sidebar.ResizerHover(); }
    void SetSidebarResizerHover(bool on) { m_sidebar.SetResizerHover(on); }
    bool SidebarDragging() const { return m_sidebar.Resizing(); }
    void SetSidebarDragging(bool on) { m_sidebar.SetResizing(on); }
    bool SidebarCloseHit(const QPointF& pt) const;
    bool EmptyScopeHit(const QPointF& pt) const;   /* 空态“打开搜索范围设置”按钮命中（零矩形=假） */
    bool SidebarCtaHit(const QPointF& pt) const;
    void SetShowStatusbar(bool on) { m_in.showStatusbar = on; RecomputeLayout(); }
    bool ShowStatusbar() const { return m_in.showStatusbar; }
    void SetShowFilterBox(bool on) { SetFilterMode(on ? 1 : 0); }
    bool ShowFilterBox() const { return m_in.filterMode != 0; }
    /* 筛选分类栏位置：0=不显示 1=标题栏 2=标题栏下方整条分类栏（每窗设置） */
    void SetFilterMode(int mode) {
        const int m = qBound(0, mode, 2);
        if (m_in.filterMode == m) return;
        m_in.filterMode = m;
        RecomputeLayout();
    }
    int FilterMode() const { return m_in.filterMode; }
    /* Filter.json 分类名（不含“全部”）；下方档绘制分类栏，空清单只画“全部” */
    void SetFilterCategories(const QStringList& cats) {
        if (m_in.filterCategories == cats) return;
        m_in.filterCategories = cats;
        RecomputeLayout();
    }
    const QStringList& FilterCategories() const { return m_in.filterCategories; }
    /* 有后缀、需要显示右侧下拉箭头的分类名；空清单 = 所有分类按钮都不画箭头 */
    void SetFilterDropdownCategories(const QStringList& cats) {
        if (m_in.filterDropdownCategories == cats) return;
        m_in.filterDropdownCategories = cats;
        RecomputeLayout();
    }
    /* 筛选分类名（空 = "全部"）；只改标题栏按钮文案，结果由引擎分类筛选重跑 */
    void SetFilterName(const QString& n) {
        if (m_in.filterName == n) return;
        m_in.filterName = n;
        RecomputeLayout();
    }
    QString FilterName() const { return m_in.filterName; }
    void SetCtrlStyle(int cfgStyle);
    bool ShowCtrlBtns() const { return m_in.ctrlStyle != 0; }
    void SetShowPin(bool on) {
        if (m_in.showPin == on) return;
        m_in.showPin = on;
        RecomputeLayout();
    }
    bool ShowPin() const { return m_in.showPin; }
    void SetMinimalCtrlMenu(bool on) { m_in.minimalCtrlMenu = on; RecomputeLayout(); }
    bool MinimalCtrlMenu() const { return m_in.minimalCtrlMenu; }
    /* 列表右键菜单样式：原生菜单不改布局，只影响下一次 ShowContextMenu 走哪套。 */
    void SetNativeCtxMenu(bool on) { m_in.nativeCtxMenu = on; }
    bool NativeCtxMenu() const { return m_in.nativeCtxMenu; }
    void SetStatusText(const QString& t) { m_searchStatus.SetStatusText(t); }
    /* 搜索失败文案（现有版 g_errText）：非空时状态栏用 hl 色替换状态文字，
       直到下一次查询提交成功才清（现有版 xjs_engine.cpp 提交成功即清口径） */
    void SetErrText(const QString& t) { m_searchStatus.SetErrText(t); }
    void ClearErrText() { m_searchStatus.ClearErrText(); }
    const QString& ErrText() const { return m_searchStatus.ErrText(); }
    /* 程序化落一整句「一句话」条件链（收藏执行/历史回填同口径）：清旧链，建一颗 AI 并拆条件 */
    void SetAiSentence(const QString& sentence);
    /* 追加一颗条件（path 右键“搜索此文件夹”这类程序化条件走这里） */
    void AddTag(int dim, const QString& value);
    /* 以一组目录作为搜索范围：并入链上已有的路径胶囊（值用 | 连写），并清空纯文字尾词。
       返回 true = 链或尾词有变化（调用方据此决定是否重搜）；目录全在链上且框空返回 false。 */
    bool SetPathTags(const QStringList& dirs);

    /* ---- 搜索框内路径面包屑：未聚焦、无其它胶囊且内容为单一绝对路径时，替代纯文本显示 ---- */
    QString CurrentScopePath() const;
    /* 当前限定的单一目录在磁盘上存在但不在引擎索引库中时返回该目录路径（供空态提示与一键纳入索引）；否则空。
       excludedRoot 非空指针时回填命中的排除规则根：等于目录自身表示该目录被直接排除，为其上级表示位于上级排除目录内 */
    QString UnindexedScopeDir(QString* excludedRoot = nullptr) const;
    bool ShowSearchBreadcrumb() const {
        return !SearchFocused() && m_tags.items.isEmpty() && !HasPreedit() && !CurrentScopePath().isEmpty();
    }
    /* >=0 = 可见段下标；-2 = 「...」芯片；-1 = 搜索框文本区空白；-3 = 不在面包屑显示态 */
    int  PathBarHitAt(const QPointF& pt) const;
    QString PathBarSegPathAt(int idx) const { return m_bcItems.value(idx).path; }
    const QVector<QString>& PathBarHiddenLabels() const { return m_bcHiddenLabels; }
    const QVector<QString>& PathBarHiddenPaths() const { return m_bcHiddenPaths; }
    int  PathBarHover() const { return m_pathBarHover; }
    void SetPathBarHover(int v) { m_pathBarHover = v; }
    const QString& StatusText() const { return m_searchStatus.StatusText(); }
    void SetSearching(bool on) { m_searchStatus.SetSearching(on); }
    bool Searching() const { return m_searchStatus.Searching(); }
    int  TotalCount() const { return m_results.TotalCount(); }
    void SetTotalCount(int n) { m_results.SetTotalCount(n); }

    /* ---- 新手引导（参照 xjs_guide.cpp：模态遮罩/高亮环/说明卡/演示光标；状态每窗） ----
       自动播由宿主在主窗显示 800ms 后触发；完成或"不再提示"记进程配置，跳过/Esc 不记。
       引导期宿主把所有输入先转给 GuideKey/GuideMouse*，绘制在整帧最后盖住全部层。 */
    bool GuideActive() const { return m_guide.Active(); }
    void GuideStart();
    void GuideStop();
    bool GuideKey(QKeyEvent* ev);
    void GuideMousePress(const QPointF& pt);
    bool GuideMouseMove(const QPointF& pt);   /* true = 悬停目标变化，宿主据此标脏 */
    void GuideMouseRelease(const QPointF& pt);
    void GuideRender(QPainter& p);

private:
    /* 换血唯一实现：localIds 非空 = 本地行源；否则行号→ID 由 idAt 现取。 */
    void ApplyResultSource(int count, const QVector<int>* localIds,
                           std::function<int(int)> idAt, bool comparePrefix);
    /* 选中集/主选中/焦点的文件ID快照：任何改选中的动作收尾都要调一次（此时行号与引擎
       结果还对齐）。换血前不能现算——引擎结果已经先变了，旧行号问到的是新一行的人。 */
    void CaptureSelectionIds();
    void RecomputeLayout();
    void ClampScroll();
    void ClampHScroll();
    qreal ColumnsContentWidth() const;
    qreal ListContentHeight() const;
    TitlebarState TitlebarNow() const;
    SearchInputView InputNow() const;

    /* 窗口外框：标题 / 内容与实际尺寸 / 置顶 / 最大化 / 搜索框焦点 */
    SearchWindowFrameState m_frame;
    /* 窗口是否激活（宿主 ActivationChange 同步；本类不是 QWidget，问不到 isActiveWindow）。
       Mac 风格红黄绿据此在"彩色 ↔ 中性灰"之间换 */
    bool m_titlebarActive = true;
    /* 窗口按钮按下中的那一枚（WBTN_*；0 = 没有按住）。Mac 风格按住压暗用 */
    int  m_pressedWndBtn = 0;

    Layout  m_L;
    LayoutInput m_in;
    SearchSidebarState m_sidebar;   /* 侧栏模型 / 滚动 / thumb / 拖宽 / 落点 / 悬停 */

    /* 输入：文本/选区/光标/组字串，复用 TextEditState。
       本对象只用 text/preedit/caret/selStart/selEnd 五个字段；
       anchor/caretOn/scroll 不从这里读写（分别归 m_editGesture / m_caretState）。 */
    TextEditState m_textEdit;
    SearchCaretState m_caretState;
    /* 搜索框编辑视口与拖选手势：横向滚动 / 按下锚点 / 拖动态 */
    SearchEditGestureState m_editGesture;
    TagStrip m_tags;
    SearchUndoState m_undoState;
    QString  UndoSig() const;
    Engine*  m_eng = nullptr;   /* 每窗结果对象；空 = 首窗用 App 进程引擎 */
AppWindowConfig* m_cfg = nullptr;   /* 宿主注入的每窗显示配置（窗口只读展示，列交互/设置窗写入均落这份） */
    Skin m_skin;                        /* 本窗皮肤色板（宿主载入档案皮肤后 SetSkin；绘制不读全局 App::skin） */

    /* 结果集 / 总数 / 可见行区间 / 排序列与方向 */
    SearchResultsState m_results;
    /* 列表纵向/横向与分类栏滚动、滚动条悬停与拖动态（每窗一份） */
    ListScrollState m_scroll;
    /* 列表选中集 / 主选中行 / 焦点行 / 剪切行 / 合计大小缓存 */
    SearchSelectionState m_selection;
    void InvalidateSelStats() { m_selection.MarkStatsDirty(); }
    /* 行数据缓存：键 = 显示行号，值带 fileId 校验；上限 4096 条，超限整体清空 */
    mutable SearchRowCacheState m_rowCache;
    /* 列表指针反馈：悬停行 / 悬停拖尾 / 框选橡皮筋 */
    SearchListFeedbackState m_listFeedback;
    int m_statusHover = -1;             /* 状态栏右端插件槽悬停下标（-1 = 无） */
    int m_pathBarHover = -1;            /* 搜索框面包屑悬停：>=0 可见段下标，-2 = 「...」，-1 = 无 */
    mutable QString m_unindexedCacheKey, m_unindexedCacheRet, m_unindexedCacheExcl;
    mutable qint64 m_unindexedCacheMs = 0;
    /* 面包屑几何/命中缓存：RecomputeLayout 末尾同步重建，不依赖背缓冲重绘，保证与 m_L.editRect 恒一致。
       项数组按绘制顺序排列（含「...」项，ellipsis=true），命中返回值与数组下标一一对应。 */
    struct BcItem { QRectF rect; QString label, path; bool ellipsis = false; };
    QVector<BcItem> m_bcItems;
    QVector<QString> m_bcHiddenLabels;
    QVector<QString> m_bcHiddenPaths;
    void BuildSearchBreadcrumbLayout();
    void PaintSearchBreadcrumb(QPainter& p);
    void RecordHoverLeft(int oldRow);   /* 悬停行换走时录拖尾（UpdateHover 变更分支调） */
    /* 搜索状态栏与慢查询进度：文字/错误/搜索中/三计数/防闪标志 */
    SearchStatusState m_searchStatus;
    /* 表头列交互（悬停手柄 / 拖宽 / 换位待定）；几何与列集修改仍在本类 */
    ColumnHeaderGesture m_colHeader;
    /* 拖宽冻结：起拖那一刻各可见列的"渲染宽"快照 + 是否已按快照冻结。
       存储宽 ≠ 渲染宽（弹性伸展 / 溢出压缩），第一次移动时据此把被拖列及其左侧列转固定列，
       左侧列才不会被重新分配、手柄才跟手，被拖列也才从眼前的位置起算。 */
    qreal m_colResizeW[ColumnSet::MAX] = {};
    int   m_colResizeN = 0;
    bool  m_colResizeFrozen = false;
    /* 查询语义与每模式历史：模式 / 内容搜索开关 / 5 档 MRU */
    SearchQueryState m_query;

    /* 行内重命名会话：活动/目标行/拖选/旧路径旧名/撤销栈；文本编辑状态仍是 m_renEdit */
    RenameState m_rename;
    TextEditState m_renEdit;       /* 文本/选区/光标/组字串/横向滚动（共用状态机） */
    /* 校验 + 落盘 + 状态栏 + 清行缓存 + 压撤销栈（行内提交与整块自绘页输入卡共用） */
    bool   RenameCommitPath(const QString& oldPath, const QString& oldName,
                            const QString& newName, QString* why);
    QString m_renUndoText;         /* 编辑框单级撤销：最近一次文字改动前的文本/光标 */
    int     m_renUndoCaret = 0;
    bool    m_renUndoValid = false;
    /* 编辑态文本操作私有辅件 */
    void   RenDeleteSelection();
    void   RenMoveCaret(int delta, bool extend, bool word);
    void   RenMoveEdge(bool toEnd, bool extend);

    /* 会话导航栈（参照 xjs_app.h:864-866 navStack/navPos/navJumping；每窗会话态） */
    NavigationState m_nav;

    /* 预览 */
    /* 插件接管预览面板（SDK v4 Panel*）：活动标志 + 插件交付位图 + 接管前可见性 */
    SearchPluginPanelState m_pluginPanel;
    bool m_pluginPanelWasVisible = false;

    /* 预览面板自持状态；宿主只通过上面的公共方法读写 */
    PreviewPanelView m_preview;
    std::function<void(bool)> m_previewVisibleHook;
    std::function<void()> m_previewGeometryHook;
    ListPaintHook m_listPaintHook;   /* 插件列表绘制桥 (宿主注入; UI 层不依赖插件宿主) */
    bool m_pluginPreviewPainted = false; /* 上一帧 preview scope 是否有插件输出（帧内刷新） */
    bool m_chartView = false;        /* 整块图表视图 (每窗瞬态; 宿主 ☰ 菜单切换) */
    qreal m_chartScrollY = 0;        /* 整块自绘页滚动偏移 (DIP; 只有脚本声明内容高才可滚) */
    qreal m_chartContentH = 0;       /* 整块自绘页内容总高 (DIP; 上一帧插件声明值; 0 = 未声明) */
    bool  m_chartViewportLocal = false; /* 上一帧插件声明视口虚拟长页 (SetViewportHeight): 输入坐标保持视口坐标 */
    bool m_chartSbHover = false;     /* 自绘页滚动条悬停/拖动态 (只影响 thumb 配色) */
    bool m_chartSbDrag = false;

    /* 分组统计预览：口径/包含其他/树展开快照/悬停组/饼图与图例命中区 */
    AggregationPreviewState m_aggPreview;

    /* 标题栏/搜索框/空态按钮悬停与按下；比较/清零在类内，矩形命中仍在窗口 */
    SearchChromeHoverState m_chromeHover;

    /* 新手引导（每窗一份；状态与步进边界归 SearchGuideState，步骤表/布局/绘制在 xjs_guide.cpp） */
    SearchGuideState m_guide;
};

} // namespace xjs
