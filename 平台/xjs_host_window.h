#pragma once
/*
 * xjs_host_window.h — 平台壳：一个 QWidget 承载一个搜索窗
 *
 * 【职责边界】
 *   平台壳只做四件事：建窗/无边框、把鼠标/键盘/输入法事件翻译成窗口类的动作、
 *   把一帧交给 Canvas 并 blit 上屏、驱动搜索节流与结果轮询。
 *   它**不画任何东西**，也不持有布局口径 —— 那些在 XjsSearchWindow 里。
 *
 * 【为什么不用 QWidget 的 setGeometry 拖动】走 windowHandle()->startSystemMove()
 *   让窗口管理器/系统接手，Linux 的 _NET_WM_MOVERESIZE 与 macOS 的原生拖动才成立。
 */
#include <QCloseEvent>
#include <QElapsedTimer>
#include <QPixmap>
#include <QPoint>
#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <QVector>
#include <QWidget>
#include <functional>
#include <memory>
#include <mutex>

#include "xjs_menu.h"

class QDragEnterEvent;
class QDragMoveEvent;
class QDragLeaveEvent;
class QDropEvent;
class QJsonObject;

#include "xjs_canvas.h"
#include "xjs_aggregation_view.h"
#include "xjs_dir_tree_view.h"
#include "xjs_sync_refresh_state.h"
#include "xjs_search_history.h"
#include "xjs_search_run_state.h"
#include "xjs_list_selection_state.h"
#include "xjs_mode_menu_snapshot.h"
#include "xjs_delete_landing.h"
#include "xjs_maximized_drag.h"
#include "xjs_toast_state.h"
#include "xjs_at_menu_session.h"
#include "xjs_tag_press_drag.h"
#include "xjs_sidebar_drag.h"
#include "xjs_splitter_drag.h"
#include "xjs_preview_takeover.h"
#include "xjs_confirm_dialog.h"
#include "xjs_props_card.h"
#include "xjs_confirm_request.h"
#include "xjs_window_exit_state.h"
#include "xjs_alias_ask.h"
#include "xjs_mode_dlg.h"
#include "xjs_host_window_registry.h"
#include "xjs_list_click_controller.h"
#include "xjs_list_gesture_controller.h"
#include "xjs_list_scrollbar_gesture.h"
#include "xjs_preview_scrollbar_track.h"
#include "xjs_search_window.h"
#include "xjs_text_edit_state.h"
#include "xjs_tick_anim.h"
#include "xjs_window_session.h"
#include "xjs_app.h"
#include "xjs_delete_ask.h"
#include "xjs_dir_tree.h"
#include "xjs_lightbox.h"
#include "xjs_plugin_host.h"
#include "xjs_plugin_window_port.h"
#include "xjs_profile_window_service.h"
#include "xjs_settings_host_port.h"

class XjsListInputOverlay;   /* 平台/xjs_list_input_overlay.h (全局命名空间) */

namespace xjs {

class AtMenuOverlay;
class Engine;
class UpdateService;
class FeedbackService;
class CrashReportService;
struct AtMenuRow;

class UrlProtocol;

/* 宿主回调生命周期门闩：引擎线程先拿锁确认 alive，再投递/读取窗口；
   窗口析构先拿同一把锁置 false，保证不会在成员销毁后继续碰 this。 */
struct HostCallbackGate {
    std::mutex mu;
    bool alive = true;
};

class XjsHostWindow : public QWidget, public SettingsHostPort {
public:
    friend class HostWindowRegistry;   /* 同步变化广播的唯一入口（OnSyncAfter） */
    friend class UrlProtocol;          /* URL 协议模块：只经这一个窄口碰窗口私有入口 */
    explicit XjsHostWindow(QWidget* parent = nullptr, bool independent = false,
                           const QString& profileId = QString(), bool freshProfile = false,
                           bool sharedEngine = false);
    ~XjsHostWindow() override;

    /* 宿主自身的两种 update 重载顺带同步模态覆盖层：弹层开关/动画/重绘一改就显隐，
       不在 paintEvent 里创建原生子窗（交叉平台时序更稳）。 */
    using QWidget::update;
    void update();
    void update(const QRect& r);

    XjsSearchWindow& Window() { return m_win; }
    const XjsSearchWindow& Window() const { return m_win; }
    Engine& Eng() override;
    bool Topmost() const override;
    QWidget* Widget() override { return this; }
    void RepaintOwner() override { update(); }
    /* 状态栏文字缓存是按切换前语言算的；语言变更后必须重算，不能只 update。 */
    void RefreshStatusText() override;
    /* 插件侧窗口身份：只给插件宿主/公开 API 用；宿主内部不要拿它反查窗口 */
    XjsWindowToken PluginToken() const { return m_pluginToken; }
    /* 插件宿主启动后、show 之前把首帧画进背缓冲：窗口映射时直接贴这一帧，
       不暴露未绘制的白底/空窗（插件侧栏分组也已在 Startup 里就位）。 */
    void PrepareFirstFrame();
    /* 正常启动入口：先预渲染首帧，再在 Windows 上用 DWM cloak 隐藏映射，
       等首次 paintEvent 把首帧贴进窗口背缓冲后取消隐藏——窗口第一次可见即完整界面。 */
    void ShowPrewarmed();
    /* 首帧真正上屏（第 0 帧贴图完成 / 取消 cloak）后回调一次；用于把插件等非首帧必需的加载
       排到窗口可见之后，避免阻塞窗口出现。 */
    void SetAfterRevealCallback(std::function<void()> cb);
    AppWindowConfig& Cfg() { return m_session.Cfg(); }
    const AppWindowConfig& Cfg() const { return m_session.Cfg(); }
    const QString& ProfileId() const { return m_session.ProfileId(); }
    const QString& ProfileName() const { return m_session.Name(); }
    /* 快速启动窗标记（ql=1 / 资源管理器右键）：按标记复用，不按名 */
    bool QuickLaunch() const { return m_session.QuickLaunch(); }
    void SetQuickLaunch(bool on) { m_session.SetQuickLaunch(on); }
    bool UrlTransient() const { return m_session.UrlTransient(); }
    void SetUrlTransient(bool on) { m_session.SetUrlTransient(on); }
    void ApplyProfileName(const QString& name);
    /* 模式删除：本窗链上引用该来源的胶囊摘掉；链变了按当前输入重搜（插件 modes.remove
       与模式菜单 ✕ 同一口径）。 */
    void PurgeModeTags(const QString& modeId);
    void PersistConfig();
    /* 侧栏显隐的唯一入口：同步窗口真值、档案 cfg 与新窗种子并落盘。
       插件 window.state 的「显示侧栏」读窗口真值，不能只改 m_win 让状态分叉。 */
    void ApplySidebarVisible(bool on);
    void ReloadFilterCategories();   /* Filter.json 改过后重读分类名，刷“下方”分类栏 */
    /* 外部唤起（全局快捷键 / 单实例 / URL 协议）：显示、前置、聚焦搜索框 */
    void ActivateFromExternal();    /* 会话导航回放（Alt+←/→ 与鼠标侧键；参照 XjsHistoryNav：边界即"到头不可动"） */
    void NavGo(int dir);
    /* URL 协议唤起：q 主词 + mode/view/filter/scope/cfg/zoom/settings 等。
       allowNewWindow：路径为 new 时是否另开一扇窗（冷启动传 false，落到本次主窗）。 */
    /* existed = 目标窗已存在（ql/win= 命中存活窗或按档案重建）：配置类参数默认不覆写
       （参照 UrlApply 的 force 闸；全新创建才按 URL 初始化样式）。 */
    void ApplyExternalUrl(const QString& url, bool allowNewWindow = true, bool existed = false);
    /* 新手引导：主窗显示 800ms 后自动播（未"不再提示"且窗口可见）；菜单手动重开不改记忆。 */
    void StartGuideAutoTimer();
    void GuideStart();
    /* 启动后检查上次崩溃留下的未发送报告；有则摆确认卡（一次启动只查一次）。 */
    void CheckPendingCrashReports();

    /* 全局快捷键换绑（设置窗录制后调用）；返回 false = 被其它程序占用 */
    bool ApplyHotkey(int mod, int vk);
    bool HotkeyActive() const;
    bool HotkeyManaged() const;   /* 进程是否已建立快捷键登记域（抓帧进程不登记） */
    /* 任务栏/Alt+Tab 显示开关（Qt::Tool 标志） */
    void ApplyTaskbarIcon(bool on);

    /* 置顶：窗口类状态 + 原生层同步（标题栏图钉与设置窗共用，跨平台走 Qt 窗口标志） */
    void ApplyTopmost(bool on);

    /* 最大化/还原：Windows 走原生 IsZoomed/ShowWindow，非 Windows 走 Qt；
       标题栏按钮、MCP window_command 与状态读数共用这两个入口。 */
    bool IsZoomed() const;
    void SetZoomed(bool on);

    /* 页面缩放：改每窗 uiZoom（十分之一档 5..20），重排内容并落盘 */
    void ApplyUiZoom(int tenths);
    /* 每窗皮肤：色板真值在 m_win.SkinColors()，全局 App::skin 仅是当前激活窗/菜单的镜像 */
    const Skin& SkinColors() const override { return m_win.SkinColors(); }
    bool ApplySkinByName(const QString& name) override;
    bool ApplyLanguageByName(const QString& lang) override;
    /* 设置窗换肤后转发插件皮肤事件（xjs_ui 经 SettingsHostPort 调用，不直接依赖平台插件宿主）。 */
    void NotifyPluginSkinChanged();
    qreal UiZoom() const { return m_win.UiZoom(); }
    QPointF ContentPos(const QPointF& clientDip) const;
    /* 内容坐标 → 屏幕全局（弹出菜单/提示锚点用；QWidget 的 mapToGlobal 只认实际 DIP） */
    QPoint ContentToGlobal(const QPointF& contentDip) const;

    /* 搜索口径变更后重跑当前词（设置窗改匹配开关后调用；空词不动作） */
    void RequeryNow();

    /* 视图档切换：窗口内保持视口锚点 + 写档案 + 即时落盘（菜单/Ctrl+滚轮/MCP 共用） */
    void ApplyViewMode(int mode);

    /* 搜索模式切换：写本窗档案并即时落盘（菜单/@菜单/URL/插件/MCP 共用）。
       重搜时机由调用方决定：菜单与 MCP 设置要按新模式重跑，纯切标签不搜。 */
    void ApplySearchMode(int mode);

    /* 设置-列表默认排序：写每窗档案默认值 + 立即下发本窗结果对象并重搜。
       点表头只改当前实时排序，不写这里（参照 XjsSetDefaultSortPreset 口径）。 */
    void ApplyDefaultSort(const QString& field, bool asc);

    /* 回归设施（只给 --grab-query 用）：置词并同步跑完一轮搜索 */
    void DevSetQuery(const QString& kw);
    void DevRunSearch() { StartSearch(true); }
    void DevGuide() { GuideStart(); }   /* 引导抓帧：直接开当前窗引导（不动"不再提示"记忆） */
    void DevOpenLightbox() { OpenLightbox(); }
    void DevLightboxCmd(int cmd) { LightboxRun(cmd); }   /* 10/11 旋转 12 适应 13 1:1（抓帧回归） */
    void DevCloseLightbox() { CloseLightbox(); }
    bool DevQueryPending() const { return m_run.Running(); }
    QWidget* DevOpenMenu(int which);   /* 0=☰ 1=模式 2=历史 3=筛选 4=@（抓帧核对菜单外观） */
    void DevAtFilter(const QString& f);   /* @ 候选过滤（抓帧设施） */
    XjsHostWindow* DevNewWindow(bool sharedEngine = true);         /* 建第二个窗口（多窗回归设施；默认共享主库，只建自己的结果对象） */
    /* 跨窗汇总由 HostWindowRegistry 遍历；本窗只提供自己的待渲染图标数。 */
    int PendingSearchIconCount();          /* 本窗当前搜索待渲染图标（设置-性能页） */
    /* 退出前关窗与实例遍历由 HostWindowRegistry 负责，宿主不再保留静态入口。 */
    /* 档案生命周期与只读查询只做接口转发：实现全部在 ProfileWindowService。 */
    bool TryCustomModeWord();   /* 输入框整串 `@模式名` → 转胶囊/执行（参照 XjsHostedTrySearch） */
    void StartCustomLuaExec(const QString& script);   /* Lua 执行型模式单发（不进多重链） */
    /* 设置-索引页重建确认后：各窗丢掉旧结果行/选中/剪切灰显，等扫描完成再重新查询 */
    /* 重建索引后的跨窗清空由 HostWindowRegistry 遍历；本窗只清自己的结果态。 */
    void ResetAfterIndexRebuild();
    QStringList ProfileNamesList() const override { return ProfileWindowService::Instance().Names(); }
    int PendingSearchIconsValue() const override {
        return HostWindowRegistry::Instance().PendingSearchIcons();
    }
    void IndexRebuilt() override {
        HostWindowRegistry::Instance().ResetAfterIndexRebuild();
    }
    void NotifyDriveScanStarted() override;
    bool RelaunchAsAdmin() override;
    int ProfileIndexOfIdValue(const QString& id) const override {
        return ProfileWindowService::Instance().IndexOfId(id);
    }
    bool ProfileOpened(int idx) const override { return ProfileWindowService::Instance().IsOpen(idx); }
    int PrivateModeCountOf(const QString& name) const override {
        return ProfileWindowService::Instance().PrivateModeCount(name);
    }
    bool RenameProfileAtValue(int idx, const QString& rawName, QString* err) override {
        return ProfileWindowService::Instance().Rename(idx, rawName, err);
    }
    bool DeleteProfileAtValue(int idx) override { return ProfileWindowService::Instance().Remove(idx); }
    int ProfileHotkeyVkValue(int idx) const override {
        return ProfileWindowService::Instance().HotkeyVk(idx);
    }
    int ProfileHotkeyModValue(int idx) const override {
        return ProfileWindowService::Instance().HotkeyMod(idx);
    }
    void DevAskDelete() { AskDeleteSelected(false); }   /* 删除确认框抓帧（不执行删除） */
    void DevAliasAsk(const QString& text = QString());  /* 别名输入卡抓帧（不写库） */
    void DevDeleteAskKey(int key, bool shift);           /* 回归设施：向删除确认框送一次按键 */
    void DevExecFav(int idx);
    void DevCtxAction(int id);
    void DevToggleGroupRow(int row) { ToggleGroupRow(row); }   /* 回归设施：展开第 row 行组 */

    /* ---- 插件宿主桥接（参照 xjs_plugin_api 的窗口动作落点；全部经既有界面原语） ---- */
    void PluginActivate();                 /* show/唤起：还原最小化并提到前台 */
    void ApplyWindowRectPixels(int x, int y, int w, int h);   /* 物理像素窗口矩形 → Qt DIP（URL pos/size 与插件 window.move 共用） */
    void DismissWindow();                  /* 窗口消失统一入口：主窗藏托盘，子窗真关（参照 XjsDismissWindow） */
    void PluginDismiss();                  /* 主窗藏托盘，子窗真关（与 URL close 同策略） */
    void PluginHideOnly();                 /* 暂藏，不销毁 */
    void RequestQuit();                    /* 托盘「退出程序」同一条：置退出标志 + 停事件循环（插件 app.quit 用） */
    void PluginRefreshSearch();            /* F5 同一条路 */
    void PluginOpenSettings(int cat = -1); /* 打开设置窗（插件 settings.window/openSettings） */
    bool PluginOpenFileId(int fileId, bool reveal);   /* 打开/定位索引文件 */
    bool PluginSetSearchText(const QString& text, const QString& mode, bool execute);
    bool PluginSetChainText(const QString& chain, const QString& mode, bool execute);
    QString PluginChainText() const;       /* 整条查询链的人话形 */
    bool PluginSetHostedFolders(const QStringList& dirs, bool execute = true);
    bool PluginClearHostedFolders();       /* 摘掉链上所有 @路径 胶囊，保留其它条件并重搜 */
    /* MCP/自动化测试注入：只向本窗送事件，不激活、不移动真实指针（2026-11-30）。
       坐标缺省为客户区逻辑像素；space="window" 时按 window.layout 的物理窗口坐标换算。 */
    bool UiProbe(const QJsonObject& p, QString* err);
    QVector<int> PluginSelectedFileIds() const;
    /* 只取排序后的前 maxCount 个（maxCount<0 = 全部）；total 回完整选中数。
       大选中集（Ctrl+A 几百万行）不复制整份 ID 表，给 MCP/命令入口用。 */
    QVector<int> PluginSelectedFileIds(int maxCount, int* total) const;
    bool PluginSelectIds(const QVector<int>& fileIds, const QString& op, int row, int rowTo,
                         int step, int jump, int flags, QVector<int>* hitOut,
                         int* missOut = nullptr);
    /* 自绘整页里的文件右键菜单：x/y 是画布局部坐标（与 on_event ev.x/ev.y 同口径）。
       与原生列表右键一致：未选中先单选目标，再弹 ShowContextMenu；rowOut 回列表当前行号。 */
    bool PluginShowFileMenu(int fileId, float x, float y, int* rowOut = nullptr,
                            QString* err = nullptr);
    QString PluginProfileSlotText() const; /* 档案槽号（只读展示） */
    QStringList PluginLastDragPaths() const;
    unsigned long PluginLastDragEndTick() const;
    /* 插件面板内容区命中：p 为窗口坐标，回面板内物理像素 x/y */
    bool PluginPanelPoint(const QPointF& p, int* x, int* y) const;
    void PluginToast(const QString& text, int type = 0);
    /* 设置窗单例（插件 settings.window / settings.capture）：open/page/close/state */
    bool PluginSettingsOp(const QString& op, const QString& page);
    bool PluginSettingsInput(const QString& payload, QString* err);   /* MCP 点击/滚轮/移动/输入/按键注入 */
    QWidget* PluginSettingsWidget() const;  /* 未打开 = nullptr；只给截图用 */
    QStringList PluginSettingsPageNames() const;
    QString PluginSettingsStateJson() const;
    QJsonObject PluginSettingsLayoutJson() const;   /* 控件矩形：MCP 免截图取坐标 */
    void PluginSetSidebar(const QVector<PluginSidebarGroup>& groups) {
        m_win.SetPluginSidebar(groups);
        update();
    }
    /* SDK v4 插件面板：插件接管预览 body；宿主只负责让出绘制与给矩形 */
    void PluginPanelBegin() { m_win.PluginPanelBegin(); update(); }
    void PluginPanelEnd();
    /* 抓帧调试：按指定模式渲染失焦暗化（1=强制按失焦态、-1=强制关闭、0=正常判定），不落盘。 */
    void DevSetDimMode(int mode);
    /* 第一方 Qt 面板：每窗一个宿主容器，插件把 QWidget 子树挂进来；几何随预览布局同步。 */
    QWidget* EnsurePluginPanelWidget();
    void DestroyPluginPanelWidget();
    void SyncPluginPanelWidgetGeometry();
    void PluginPanelSetImage(const QImage& img) {
        m_win.PluginPanelSetImage(img);
        update();
    }
    /* preview 能力（P2）：选中变化时询问插件是否接管；交付值只认当前 requestId。 */
    void PreparePreview();
    bool PluginPreviewDeliverBitmap(int requestId, const QImage& img);
    bool PluginPreviewDeliverText(int requestId, const QString& text);

protected:
    bool event(QEvent* ev) override;   /* 绑定本窗语言作用域（事件内构建的菜单/文案按本窗语言） */
    void paintEvent(QPaintEvent* ev) override;
    void mousePressEvent(QMouseEvent* ev) override;
    void mouseMoveEvent(QMouseEvent* ev) override;
    void mouseReleaseEvent(QMouseEvent* ev) override;
    void mouseDoubleClickEvent(QMouseEvent* ev) override;
    void contextMenuEvent(QContextMenuEvent* ev) override;
    void dragEnterEvent(QDragEnterEvent* ev) override;
    void dragMoveEvent(QDragMoveEvent* ev) override;
    void dragLeaveEvent(QDragLeaveEvent* ev) override;
    void dropEvent(QDropEvent* ev) override;
    void wheelEvent(QWheelEvent* ev) override;
    void leaveEvent(QEvent* ev) override;
    bool eventFilter(QObject* obj, QEvent* ev) override;
    bool focusNextPrevChild(bool next) override;   /* Tab/Shift+Tab 是应用语义键，交 keyPressEvent，不让 Qt 焦点链先吞 */
    void resizeEvent(QResizeEvent* ev) override;
    void closeEvent(QCloseEvent* ev) override;
    void changeEvent(QEvent* ev) override;
    void showEvent(QShowEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

    void keyPressEvent(QKeyEvent* ev) override;
    void keyReleaseEvent(QKeyEvent* ev) override;   /* F3/F4 命令键松开才触发（参照 WM_KEYUP） */
    void inputMethodEvent(QInputMethodEvent* ev) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery q) const override;
    void timerEvent(QTimerEvent* ev) override;   /* 框选边缘自动滚动 40ms / 悬停拖尾 30ms */

    /* 失焦即关的唯一执行体：设置窗/自有菜单/询问框/模式框还开着就豁免，否则按统一消失策略
       收窗（主窗藏托盘、子窗真关闭）。changeEvent 的激活链与 m_fgWatch 的前台兜底都走这里。 */
    void FocusLostAction();
    /* m_fgWatch 每拍：以系统前台（GetForegroundWindow）为准兜底 “窗口已失焦但 Qt 没收到
       WM_ACTIVATE(WA_INACTIVE)”，见实现处注释（跨完整性级别激活后系统静默改前台）。 */
    void ForegroundWatchTick();

public:
    /* macOS 菜单栏等外部入口：只暴露“打开设置页”，不暴露整组内部实现 */
    void OpenSettingsPage(int cat) { OpenSettingsWindow(cat); }
private:
    enum class Zone {
        None, Client, Caption,
        Left, Right, Top, Bottom,
        TopLeft, TopRight, BottomLeft, BottomRight
    };

    /* 6px 热区（只判边角；标题栏与控件区在 XjsSearchWindow::HitTest 里） */
    Zone EdgeZoneAt(const QPointF& posDip) const;
    void ApplyCursorFor(Zone z);
    /* 统一悬停光标：表头手柄=横向调整；重命名框/已聚焦搜索框文本区=I-beam；
       其余按四边热区。所有 mouseMove/编辑态进入都走这一处，避免两套光标互相覆盖。 */
    void ApplyHoverCursorAt(const QPointF& posDip);
    Qt::Edges EdgesOf(Zone z) const;

    void Activate(HitKind hit, const QPointF& pos = QPointF());
    /* 失焦暗化是否生效：开关 + 真失活 + 无自绘弹层（菜单开着不算失焦） */
    bool DimInactiveNow() const;
    /* 失焦暗化唯一入口：用铺满主窗客户区的独立覆盖子控件承载（透传鼠标），盖住宿主画布
       （含列表/竖滚动条/底部状态栏）以及插件面板、列表输入浮层等所有原生子控件，不再往
       paintEvent 的 QPainter 里 fillRect（会受局部 update 脏区与 popup 豁免翻转影响，出现
       底部/滚动条窄带局部亮带）。Toast/灯箱/模态层保持在它上面清晰。 */
    void SyncDimOverlay();
    /* 隐藏到托盘/最小化后释放宿主侧大块内存（背缓冲/图标缓存/预览内容）并压缩工作集 */
    void TrimMemoryNow();
    void SyncCaretBlink();                   /* 光标闪烁只在“窗口激活且编辑权在搜索框”时跑，失活/弹卡停表 */
    /* D-453：搜索框光标画在主窗自己的表面（不建独立顶层窗，绝不会闪到别的进程窗口上）；
       闪烁只标脏 1px 宽那条，父窗口整帧 7ms 不再为相位付费。 */
    QRect CaretRectInWindow() const;         /* 窗口内逻辑像素；不该亮/无插入点时回空 */
    void PaintSearchCaret(QPainter& p);      /* paintEvent 里补画（画布背缓冲永不含光标） */
    void SnapshotVisibleRows();              /* 渲染完一帧后记录视口行 ID，供同步换血比对 */
    void ScheduleRevealAfterFirstFrame();    /* 首次真绘制后排队取消 DWM cloak（等背缓冲刷新） */
    void SyncCaretDot();
    void FocusSearch(bool on);
    /* Tab/Shift+Tab = 键盘交给列表（参照 XjsSearchYieldKeys）：
       收胶囊编辑/@ 浮层/胶囊块选，清尾区选区，落账待记词，列表获得键盘；不选首行。 */
    void YieldKeysToList();
    /* 搜索框“全选”：无胶囊 = 选满尾区文字；有胶囊 = 整条链选中（同 Ctrl+A 的搜索框分支）。 */
    void SelectAllSearchContents();
    /* 自绘滚动条：thumb 拖动 / 轨道翻页（几何全部取窗口类，不在这里另算） */
    bool ScrollbarPress(const QPointF& pt);
    bool ScrollbarMove(const QPointF& pt);
    void ScrollbarRelease();
    void ScrollbarTrackTick();
    void StopScrollbarTrack();
    /* 预览面板右缘滚动条：轨道按住与列表条同语义，400ms 首延 → 150ms/步 */
    void PreviewScrollbarTrackTick();
    void StopPreviewScrollbarTrack();
    /* 指针离开宿主表面（出窗或进入插件面板子控件）：清宿主全部悬停态并还原光标 */
    void ClearHostHover();
    /* 下方分类栏自己的横向滚动条：与列表横条互不共用拖动态 */
    bool FilterScrollPress(const QPointF& pt);
    bool FilterScrollMove(const QPointF& pt);
    void FilterScrollRelease();
    /* 松开丢失后的统一收口：左键已不在按下状态时把所有拖动/待定一次清掉 */
    void CancelDeadGestures();

    /* 搜索流水线：文字变化 → 立即提交（现有版逐字即搜，无节流）→ 100ms 轮询 → 落结果 */
    void ScheduleSearch(bool record = true);
    void StartSearch(bool immediate, bool record = true);
    /* 收口就地编辑的单一入口：链真变了才重搜（参照 XjsHostedEditClose 的 same 早退）。
       值一个字没动还照旧提交 = 同一查询重跑 = 列表清空再回填，用户看到的就是闪一下。 */
    bool CommitTagEdit(bool cancel, bool record = true);
    /* 当前链若与上一次真正提交的查询完全一样，就不让引擎重跑；返回是否提交了新查询 */
    bool RequeryIfChainChanged(bool record = true);
    /* 当前链的提交串：有胶囊 = 多重链 JSON；无胶囊 = 模式 + 尾区文字（与 StartSearch 同口径） */
    QString CurrentQueryKey();
    void ArmHistory();          /* 记待落账词并重置 2s（打字中间态永远到不了落账点） */
    void FlushHistory();        /* 输入结束（回车/点列表/失焦）立即落账 */
    void PollSearch();
    void FinishSearch(int fingerprint);
    /* 遍历期间挂 400ms 轮询：刷新“已遍历 N 项”，扫描结束停表并补一次首搜 */
    void WatchScan();
    /* 删除后选中落点（参照 XjsDelSelAnchor/XjsDeleteSelectionLand）：删除触发的同步收缩
       那一拍补选「现落在首个被删行下标上的行」；一次性消费，15s 超时作废。 */
    void ApplyDeleteLanding();
    /* 文件同步变化合并刷新（现有版 XjsSyncWatchTick）：结果对象已随库变化更新，宿主按
       200ms 合并收回行（数量变了才换行；数量不变只重绘，行数据本就按 ID 现取） */
    void OnResultChangedEvent();
    void RefreshAfterSync();
    /* 文件同步逐条变化（引擎 XJS_EVENT_SYNC_AFTER 广播，UI 线程）：新建/修改/重命名
       在结果对象里没有事件，只置脏标记；由 m_syncPoll 按「范围查询可重跑」消费。 */
    void OnSyncAfter(const QString& json);
    /* 窗口侧只接受已过滤好的新建/修改/重命名路径（UI 线程合并排空后广播）。 */
    void OnSyncPath(const QString& path);
    /* 盘变化（18 到达 / 17 移除，UI 线程）：引擎只报盘符，删索引/扫单盘按设置页策略。 */
    void OnDriveChange(int kind, const QString& drive);
    void SyncPollTick();                     /* 150ms：数量比对 + 脏标记消费（参照 XjsSyncWatchTick） */
    bool SyncQueryRequeryable() const;       /* 当前查询是否允许为外部新增整份重跑 */
    bool SyncPathsTouchScope(const QStringList& paths) const;   /* 变化路径是否落在当前范围里 */
    void SoftRefreshFromSync();              /* 保留选中/焦点/滚动量地重跑当前查询 */
    void RestoreSoftRefreshSelection();      /* 重跑完成：按 FileId 找回选中并回滚滚动量 */
    /* 搜索结束钩子（照参照 XjsSyncLuaStatsCol）：本轮脚本建过统计列或 SQL 聚合时，
       列表/详情两套列集的动态列一起显示；列位置/宽度不碰，显隐不落盘。 */
    void SyncDynamicStatsColumn();
    /* 搜索失败收尾（现有版 WM_SEARCH_FAILED 分支）：取走 {指纹,错误JSON} → 清搜索态
       → 按模式前缀落错误文案；两个入口共用（引擎回调排队投递 / 轮询抢先完成时兜住） */
    bool ConsumeSearchFailure(int fingerprint);
    void OnSearchFailedEvent();   /* 引擎失败回调的 UI 线程落点（invokeMethod 排队） */
    /* 搜索节奏事件驱动（现有版 WM_SEARCH_COMPLETE/PARTIAL 同语义）：完成即收尾、
       一批命中即刷增量行；轮询降级为兜底。合并闸 = 已有一条排队就不重复投。
       完成槽带指纹：被丢弃场/旧指纹的完成按参照 lParam 闸门丢弃 */
    void OnSearchCompleteEvent(int fingerprint);
    void OnSearchPartialEvent();
    void RefreshStatus();
    /* 皮肤：载入本窗档案皮肤到 m_win；SyncGlobalSkinMirror 仅把本窗皮肤镜像给全局（菜单/弹窗用） */
    void LoadProfileSkin();
    void SyncGlobalSkinMirror();

    void SelectRow(int idx, bool scrollIntoView);
    /* Shift 锚点唯一写入口：行号连同那一刻的文件ID一起记（结果重排后按ID找回原文件） */
    void SetSelAnchor(int row);
    void EnsureSelAnchor(int row);
    void NotifySelectionChanged();
    void EnsureRowVisible(int idx);
    /* 键盘导航落地：无修饰=单选；Shift=锚点扩选；Ctrl=只移焦点（不动选中/锚点） */
    void MoveFocusRow(int next, bool shift, bool ctrl);
    void SelectRowWithModifiers(int idx, Qt::KeyboardModifiers mod, bool extendAnchor);
    /* 菜单键/Shift+F10：在键盘焦点行弹出右键菜单（组行照组行动作，不动选中） */
    void ShowContextMenuAtFocusRow();
    QVector<int> SelectedFileIdsSorted() const;   /* 选中集 FileId（行升序，跳过组行） */
    void OpenSelected();                          /* 回车/双击：只开首条选中（参照 case 1 / VK_RETURN） */
    void OpenMultiSelected();                     /* 右键“打开”：整批，>10 先确认 */
    void RevealSelected();                        /* 右键“打开路径”：定位首条选中 */
    void RevealMultiSelected();                   /* 右键多选“打开路径”：整批，>20 先确认 */
    void OpenFileId(int fileId);
    /* 按住已选行拖动 >5px = 拖出文件（现有版 XjsDragOutSelected：多选拖整个集合，偏好复制） */
    void DragOutSelected();
    /* 胶囊拖出搜索框 = 只带人话形文本（块选中的几颗一起走；外部输入框也能收到） */
    void DragOutTagText(const QString& text);
    /* 行内重命名触发收口（启动成功挂 500ms 光标闪烁表；驱动器/组行自拒由窗口类判） */
    bool StartRenameFor(int idx);
    /* 整块自绘页（list.paint BLOCK）没有原生行几何：改用宿主的窗内输入卡，
       键盘/IME/光标/错误提示仍走同一套模态卡，提交仍走 XjsSearchWindow::RenameApply */
    bool StartRenameAskFor(int idx);
    /* 框选（现有版 XjsMarquee* 同构）：矩形随点更新 + 选区按 y-span 下发 + 边缘自动滚动 */
    void ListMarqueeTrackTo(const QPointF& pt);
    void ApplyMarqueeSelection(double y0c, double y1c, double rx1, double rx2);
    bool ListMarqueeAutoScrollStep(const QPointF& pt, qint64 nowMs);
    void ListMarqueeScrollEnsureTimer();
    void ListMarqueeScrollStop();
    /* 框选松开的终态补刷（空白 / 未选行 / 组行三种起手共用）：
       拖动期主选中项与预览是冻结的，松开才把主选中项落到最终选区并通知一次。 */
    void FinishMarqueeRelease();
    /* 清空“结果视图”：平铺行 + 聚合组行 + 路径组树 + 总数一起还回去。
       搜索失败/清空输入时只清 SetResults 会把上一轮的组行留在屏上（MCP 实测）。 */
    void ClearResultRows();
    /* 聚合树：组行整行是展开/折叠靶区（与现有版 XjsAggToggleHit 同口径） */
    void ToggleGroupRow(int row);
    void RebuildAggList(int focusGroup);

    /* 菜单（现有版 xjs_menus.cpp 四套：☰ / 模式 / 历史 / 右键） */
    void ShowAppMenu();
    XjsHostWindow* OpenNewWindow();
    void ShowModeMenu();
    void ShowHistoryMenu();
    void ShowFilterMenu();
    void ShowFilterExtensions(const QRectF& anchorRect, const QString& categoryName);  /* 贴分类按钮下拉扩展名 */
    void ShowOverflowMenu();   /* 窄窗标题栏 `...`：筛选分类 + 置顶/最小化/最大化/关闭 */
    void ShowColumnMenu(const QPoint& globalPos);   /* 表头右键：列显隐 */
    void ShowAtMenu();
    void ShowTagCandidates(int idx, bool forced);   /* 值区/∨：同一内嵌浮层，绑到某颗胶囊 */
    QVector<TagOption> TagOptionsFor(const InputTag& t) const;   /* 预设置 + 分组字段闸门 + 插件候选 */
    void OpenTagEditUi(int idx);   /* 展开胶囊；分组顺手摆候选（同一动作三处入口都走它） */
    void OnAtMenuActivate(const AtMenuRow& row);
    void AtMenuClose();
    void AtMenuPlace();
    /* 链上 [lo, hi] 这几颗被摘掉（ClearTags 传 0..INT_MAX）后，挂在被删那颗/整条链上的
       候选浮层跟着收：浮层的行与锚点都属于那颗胶囊，胶囊没了提示还杵着 = "删了胶囊提示没关" */
    void TagsRemoved(int lo, int hi);
    void ShowTagMenu(int idx, bool optionsOnly);   /* 胶囊 ∨（可选输入）/ 右键（含删除、复制查询） */
    /* 多来源模式胶囊：悬停 180ms 打开“切换搜索来源”菜单（参照 XjsHostedHoverTimer）。 */
    void UpdateModeSourceHoverTimer();
    void ShowModeSourceMenu(int idx);
    void PickModeSource(int idx, const TagModeSource& source);
    void ShowSearchBoxMenu(const QPoint& globalPos);   /* 搜索框右键/键盘菜单：剪切/复制/粘贴/全选/删除 */
    void ShowContextMenu(const QPoint& globalPos, int row);
    /* 列表右键统一出口：设置「原生右键菜单」开 + 单选有效路径 = 系统 IContextMenu
       （资源管理器同款，带第三方扩展）；多选或创建失败回退 QMenu（Qt 系统风格），
       开关关 = 自绘 XjsMenu。多选保留自绘语义（合并菜单的复制/剪切会只作用一项）。 */
    void PopupCtxMenu(const QPoint& globalPos, const QVector<MenuItem>& items,
                      const QStringList& 系统路径, std::function<void(int)> onActivate);
    void OnMenuAction(int id);
    /* 整块图表视图 (list.paint 插件): 选定脚本 → 胶囊 @图表:脚本名 + 切视图 + 重搜; 列表区命中短路判定 */
    void ApplyChartScript(const QString& script);
    bool ChartListActive() const;
    public:
    /* list.paint 扩展 (2026-12-24): 输入框浮层按帧同步 / 整块视图开关 (插件 API 用) */
    void SchedulePluginListInputs(const QVector<PluginListInputSpec>& specs);
    void SetPluginBlockMode(bool on);
    bool PluginBlockMode() const;
    /* @图表:<脚本> 胶囊当前值 (已收口且非空; 插件经 window.state「图表脚本」读取) */
    QString ChartCapsuleScript() const;
    private:
    /* 胶囊 ↔ 整块图表视图同步：胶囊进来切视图，胶囊摘掉/改空退出 */
    void SyncChartCapsule();
    bool HasChartCapsule() const;
    /* 退出图表视图时顺手摘掉 @图表 胶囊 (不重搜; 胶囊不参与查询, 结果本来就对得上) */
    void RemoveChartCapsulesQuiet();
    QString m_chartCapsuleScript;    /* 上一次生效的 @图表 胶囊脚本 (空 = 无胶囊驱动) */
    /* list.paint 交互事件: 组装 XjsListInputEvent 并转发给已注册插件 (窗口坐标已由调用方换算成画布 DIP) */
    void SendListInput(int kind, int scope, int rowIndex, int rowFileId, const QPointF& canvasPt,
                       int button = 0, int wheelDelta = 0, Qt::KeyboardModifiers mods = {});
    /* 整块自绘页指针点换算: 普通整页 = 视口点 + 滚动偏移 (内容坐标); 视口虚拟长页 = 视口本地坐标 */
    QPointF ChartBlockPoint(const QPointF& cp, const QRectF& listRect) const;
    /* 清掉指针进入/按下跟踪; sendLeave=true 时补发 LEAVE (退出图表视图/离开列表区) */
    void ResetListPointerState(bool sendLeave);
    /* 预览内容区被插件接管 (list.paint PREVIEW scope) 时的画布矩形 (窗口 DIP); 未接管返回空矩形 */
    QRectF PreviewPluginCanvasRect() const;
    void ResetPreviewPointerState(bool sendLeave);
    /* 宿主浮层统一层级: 插件面板 < @候选 < 模态 < Toast; list.paint 控件 Sync 后调一次,
       保证控件永远垫在宿主浮层下面 (不把弹层改成独立组件)。 */
    void RaiseHostOverlays();
    /* list.paint 整块自绘页滚动 (脚本 SetContentHeight > 视口高): 滚动条命中/拖动 + 滚轮/翻页键。
       偏移变更经 Host::ApplyChartScroll 通知插件 SCROLL 事件并重绘。 */
    bool ChartScrollbarPress(const QPointF& pt);
    bool ChartScrollbarMove(const QPointF& pt);
    void ChartScrollbarRelease();
    void ApplyChartScroll(qreal y);
    void UpdateChartScrollbarHover(const QPointF& pt);
    /* list.paint 行区尺寸变化检测 (窗口缩放/侧栏/预览/缩放档): 变化时合并一轮后派发 RESIZE 事件 */
    void NotifyListAreaResizeIfNeeded();
    QRectF m_lastNotifiedListRect;
    bool m_listResizeNotifyPending = false;
    bool m_chartSbDrag = false;
    qreal m_chartSbGrabY = 0;
    int m_listPointerRow = -1;       /* ROW 模式当前悬停行 (-1 = 无) */
    int m_listPointerFileId = -1;
    bool m_listPointerInList = false; /* BLOCK 模式指针是否在列表画布内 */
    bool m_listPressedInList = false;
    int m_listPressButton = 0;
    bool m_listPressRowMode = false;
    int m_listPressRow = -1;
    bool m_previewPointerIn = false; /* 预览画布 (插件 PREVIEW scope) 指针是否在内 */
    bool m_previewPressed = false;
    int m_previewPressButton = 0;
    std::unique_ptr<XjsListInputOverlay> m_listInputs;
    bool ActivateIndexedMenuCommand(int id);   /* 收藏/自定义模式/插件模式等动态下标命令；命中=true */
    bool ActivateContextMenuCommand(int id);   /* 选中项打开/定位/复制/删除/重命名；命中=true */
    bool ActivateNavigationMenuCommand(int id);   /* 视图/侧栏/预览/设置/商城/更新/窗口动作；命中=true */
    bool ActivateSearchModeMenuCommand(int id);   /* 五档模式/文件名·内容/新模式/清历史；命中=true */
    bool ActivateDynamicFilterMenuCommand(int id);   /* 已开窗切换/扩展名/筛选分类；命中=true */
    QStringList SelectedPaths();   /* 选中项路径（无选中 = 当前项） */
    QStringList SelectedNames();   /* 选中项文件名（无选中 = 空） */
    void OpenSettingsWindow(int cat = -1, bool scrollScope = false);
    void ApplyAppearPos();
    void EnsureTrayService();
    void StartUpdateCheck();
    void ApplySortColumn(int col);
    void RefreshSortState();
    void HandlePreviewCommand(int cmd);
    /* 删除确认（模态，自绘）：Del = 进回收站；Shift+Del = 默认勾永久删除 */
    void AskDeleteSelected(bool permanentDefault);
    void RenderDeleteAsk(QPainter& p);
    void DeleteAskHoverAt(const QPointF& pt);
    bool DeleteAskPress(const QPointF& pt);
    bool DeleteAskRelease(const QPointF& pt);
    void DeleteAskCommit();
    /* 通用确认卡（多选打开/定位、目标不存在）：与删除确认同一套模态外观，无复选框 */
    void ShowConfirmAsk(ConfirmAskKind kind, const QVector<int>& ids,
                        const QString& missingPath = QString());
    void ShowUpdateAsk(const QString& desc, const QString& url);   /* 检查更新：发现新版本确认后开下载页 */
    void ShowFeedbackAsk(const QString& sentence, const QString& chain);   /* 一句话反馈确认卡 */
    void ShowUrlRunAsk(const QString& path);   /* URL run=：外部请求打开文件，先摊开路径让用户点头 */
    void OpenUrlRunTarget(const QString& path);   /* run= 确认后的打开（异步/提权/打开后隐藏同列表） */
    void ShowProperties(const QStringList& paths);   /* 自带属性窗（含“系统属性”按钮） */
    void ShowPropertiesSelected();                  /* 当前选中集 → 属性窗（封顶抓快照） */
    void OpenPropertiesCard(const PropsSnapshot& snap);
    void ClosePropertiesCard();
    bool PropertiesPress(const QPointF& pt);
    bool PropertiesRelease(const QPointF& pt);
    bool PropertiesMove(const QPointF& pt);
    bool PropertiesWheel(const QPointF& pt, qreal angleDeltaY);
    void PropertiesKey(QKeyEvent* ev);
    void PropertiesRunAction(PropsCard::Action action);
    void RenderPropertiesCard(QPainter& p);
    void PostFeedback(const QString& sentence, const QString& chain);      /* POST /api/feedback */
    /* 崩溃诊断：启动弹简短确认，点发送直接上传完整报告；暂不发送/关闭即归档为 skipped。 */
    void ShowCrashPrompt(const QString& path);
    void SkipCrashReport(const QString& path);
    void SendCrashReport(const QString& path);
    void CloseConfirmAsk();
    void RenderConfirmAsk(QPainter& p);
    void ConfirmAskHoverAt(const QPointF& pt);
    bool ConfirmAskPress(const QPointF& pt);
    bool ConfirmAskRelease(const QPointF& pt);
    void ConfirmAskCommit();
    /* 设置别名卡（右键 / 多选批量）：同删除确认同一套模态外观，中间多一条文本输入框。
       文本编辑走本类字段，IME/剪贴板/方向键/选区都在这里收口；提交一次性写选中集。 */
    void ShowAliasAsk();
    void ShowAiFavAsk(const QString& sentence);   /* 胶囊右键「添加到收藏」：同一张输入卡，回执写一句话收藏.json */
    void CloseAliasAsk();
    void RenderAliasAsk(QPainter& p);
    void AliasAskHoverAt(const QPointF& pt);
    bool AliasAskPress(const QPointF& pt, bool shift);
    bool AliasAskRelease(const QPointF& pt);
    void AliasAskCommit();
    void CommitRenameAsk();   /* 重命名输入卡（purpose=2）确认：校验/落盘失败把提示写回卡内红字 */
    void AliasClearError();   /* 重命名卡用户继续编辑时清掉上一次红字并按空说明重排 */
    bool AliasKey(QKeyEvent* ev);
    void AliasInputText(const QString& t);
    void AliasSetPreedit(const QString& t);
    void AliasDeleteSelection();
    void AliasCaretTo(int idx, bool keepSel);
    void AliasSelectAll();
    void AliasEnsureCaretVisible();
    void AliasDoubleClick(const QPointF& pt);
    void ShowAliasEditMenu(const QPoint& globalPos);
    void AliasEditCmd(int id);
    /* 搜索模式对话框（添加/编辑，参照 xjs_modedlg.cpp）：窗内模态卡（470×532 DIP），
       名称/简介/模板三字段 + 5 类型段 + 2 作用范围段 + 删除/取消/保存按钮。
       模板多行：Enter 换行、Ctrl+Enter 保存；字段编辑/IME/选区/右键菜单全套与别名卡同源。 */
    using ModeDlgField = ModeDlgCard::Field;
    void ShowModeDlg(bool edit, const QString& id);
    void CloseModeDlg();
    void RenderModeDlg(QPainter& p);
    bool ModeDlgPress(const QPointF& pt);
    bool ModeDlgRelease(const QPointF& pt);
    void ModeDlgMove(const QPointF& pt);
    void ModeDlgDoubleClick(const QPointF& pt);
    bool ModeDlgKey(QKeyEvent* ev);
    void ModeDlgInputText(const QString& t);
    void ModeDlgSetPreedit(const QString& t);
    void ModeDlgCaretTo(int idx, bool keepSel);
    void ModeDlgSelectAll();
    void ModeDlgDeleteSelection();
    void ModeDlgEnsureCaretVisible();
    void ModeDlgEditMenu(const QPoint& globalPos);
    void ModeDlgEditCmd(int id);
    void ModeDlgSave();
    void ModeDlgBlinkTick();
    ModeDlgField* ActiveModeField();
    const ModeDlgField* ActiveModeField() const;
    int    ModeDlgFieldAt(const QPointF& pt) const;
    QRectF ModeDlgTextArea(int field) const;
    /* 模板区滚动条几何（渲染/命中共用；无溢出返回空矩形） */
    void   ModeDlgSbGeom(bool horizontal, QRectF* track, QRectF* thumb) const;
    bool AskModal() const {
        return m_del.Active() || m_confirm.Active() || m_alias.Active() || m_modeDlg.Active() ||
               m_props.Active();
    }
    /* 图片灯箱：预览点图放大，支持适应/1:1/左右旋/滚轮缩放/拖动/点空白关闭 */
    void OpenLightbox();
    void CloseLightbox();
    void PaintLightbox(QPainter& p);
    void PaintToast(QPainter& p);
    void ShowToast(const QString& text, bool err = false, bool warn = false);
    void ShowToastType(const QString& text, int type);
    /* Toast 卡片栈：布局/命中/重绘区域与 30ms 计时推进（绘制与命中同源一份几何） */
    struct ToastGeom { QRectF card, copy, close; };
    QVector<ToastGeom> ToastGeoms() const;
    int  ToastHitAt(const QPointF& pt, int* btn) const;
    QRectF ToastUnionDip() const;
    QRect ToastDirtyPx() const;
    void ToastTick();
    void SyncToastOverlay();
    /* 全窗模态层覆盖子控件：删除/确认/别名/模式卡、新手引导、灯箱统一由它绘制与收鼠标事件，
       作为原生子控件压在右侧插件面板之上（不改任何插件，含自带原生子窗的第三方面板）。 */
    bool ModalOverlayActive() const;
    void SyncModalOverlay();
    void PaintModalOverlay(QPainter& p);
    void RaiseModalOverlay();
    QPixmap CaptureModalBackdrop();
    bool ToastPressWidget(const QPointF& hostPos);
    bool ToastHoverWidget(const QPointF& hostPos);
    bool ToastReleaseWidget(const QPointF& hostPos);
    bool ToastDoubleWidget(const QPointF& hostPos);
    /* 复制/剪切/删除三条重活共用：选中项超过 30000 先弹 warn 色 Toast，不拦路 */
    void WarnBulkSelection(int n);
    /* 文件剪贴板单一出口：copy/cut 共用；cut=true 同时登记剪切行集合供灰显 */
    void SetFileClipboard(const QStringList& paths, bool cut);
    int  LightboxHit(const QPointF& pt) const;
    void LightboxRun(int cmd);
    bool LightboxMousePress(const QPointF& pt);
    void LightboxMouseRelease(const QPointF& pt);

    std::unique_ptr<Engine> m_ownEngine;   /* 独立窗口的每窗结果对象；首窗为空 */
    Engine*          m_failNotifyEngine = nullptr;  /* 本窗挂失败通知的引擎（析构按此清） */
    std::shared_ptr<HostCallbackGate> m_cbGate = std::make_shared<HostCallbackGate>();
    std::atomic<bool> m_partialQueued{false};       /* PARTIAL 排队合并闸（回调在搜索线程） */
    bool             m_independent = false;
    XjsWindowToken   m_pluginToken = 0;     /* 插件宿主用的不透明窗口令牌 */
    WindowSession    m_session;             /* 档案身份 + 每窗配置（qt_windows.json 快照） */
    XjsSearchWindow m_win;
    Canvas           m_canvas;
    XjsLightbox      m_lb;
    /* 灯箱被鼠标单击关闭的时刻/落点：同一连击的第二击（DblClick）按双击时限+落点吞掉，
       防穿透到底下列表误开文件（参照灯箱关闭连击保护） */
    qint64           m_lbCloseMs = 0;
    QPointF          m_lbClosePt;
    WindowExitState  m_exitState;           /* 正在退出 / 失焦消失进行中 */
    UpdateService*   m_updates = nullptr;   /* 检查更新（网络与版本判定在应用层） */
    FeedbackService* m_feedback = nullptr;  /* 一句话反馈上传（同上） */
    CrashReportService* m_crash = nullptr;  /* 崩溃报告扫描/上传（同上） */
    bool m_crashChecked = false;            /* 本次启动是否已查过未处理崩溃报告 */
    Zone             m_hoverZone = Zone::None;
    bool             m_hostHoverOnSelf = false; /* 最近一次指针移动落在宿主自身表面：进入插件子控件时据此清残留悬停 */
    HitKind          m_pressed = HitKind::None;
    /* 列表选中时序：Shift 锚点 + 在途回车待选首项 */
    ListSelectionState m_sel;
    /* 列表鼠标手势：按下待定/拖出/框选态；选谁、开谁、停表、重绘由宿主执行 */
    ListGestureController m_listGesture;
    /* 列表点击待定：慢速二击/单击打开/聚合组行折叠；动作仍由宿主执行 */
    ListClickController m_listClick;
    bool             m_editPress = false;    /* 搜索框按下待拖选（move=拖选，release=收尾） */
    int              m_pathBarPressed = -99; /* 路径面包屑按下目标：>=0 段下标 / -2 「...」 / -99 无按下（UP 取走清零） */
    void             PathBarGoTo(const QString& targetDir);
    void             PathBarActivate(int hitVal, const QPoint& anchorGlobal);
    /* 搜索框未聚焦按下：原地松开 = 聚焦+定位，越 6px = 系统拖窗（现有版 s_searchDragPending） */
    bool             m_searchDragPending = false;
    QPointF          m_searchDragPress;
    /* 尾区/条带空白按下转胶囊块选：按下边界 + 按下 x（参照 s_tailSelAnchor / s_tailSelPressX） */
    int              m_tailSelAnchor = -1;
    qreal            m_tailSelPressX = 0;
    /* 框选边缘自动滚动（参照 Raymond Chen 口径：速度∝离缘距离、40ms 拍绝不重置、整行步进带余量） */
    int              m_mqTimerId = 0;        /* 0 = 表未挂 */
    qint64           m_mqLastMs = 0;         /* 上次续滚推进时刻（与参照 s_mqScrollLastMs 同口径写回） */
    QPointF          m_mqPt;                 /* 最近一次框选指针点（timer 续滚基准，越界时为窗外坐标） */
    QElapsedTimer    m_mqClock;              /* 单调毫秒源 */
    SmoothScrollAnimator m_mqAnim;           /* dir / 不足一行余量 / 上次整行步进时刻 */
    int              m_hoverFadeTimerId = 0; /* 悬停拖尾动画表（30ms，拖尾空即摘） */
    int              m_renBlinkTimerId = 0;   /* 行内编辑框光标闪烁 500ms（重命名结束后摘） */
    QPointer<QWidget> m_lastMenu;   /* 菜单 WA_DeleteOnClose，悬空即自动置空 */
    AtMenuOverlay*   m_atMenu = nullptr;    /* @ 维度候选（单实例，嵌在搜索窗内） */
    AtMenuSession    m_at;                  /* 这一层是谁/从哪来/是否强制/摆不摆控制行 */
    QPointer<QWidget> m_tagMenu;   /* 胶囊 ∨/右键（单实例，自析构自动置空） */
    TagPressDrag     m_tagPress;   /* 胶囊卡体按下：颗号/按下点/4px 拖动阈值 */
    SidebarDrag      m_sideDrag;            /* 侧栏标题按下：键/按下点/4px 换序阈值 */
    SplitterDrag     m_splitter;            /* 预览分隔条 / 侧栏右缘拖宽二选一 */
    bool             m_pluginPanelPressed = false;  /* 插件面板按下中：松手在面板外也要补 LUP/RUP */
    QWidget*         m_pluginPanelWidget = nullptr; /* 第一方 Qt 面板容器（每窗一个；面板 CLOSE 销毁） */
    QWidget*         m_dimOverlay = nullptr;        /* 主窗画布失焦暗化叠层（挂在主窗上，铺满客户区） */
    int              m_dimPreviewMode = 0;          /* 仅抓帧调试用：1 强制失焦态 / -1 强制关闭 / 0 正常 */
    PreviewTakeover  m_previewTakeover;     /* 预览插件接管：当前 fileId 与请求世代 */
    /* 列表滚动条：thumb 拖动/轨道连发态；几何、翻页、hover、定时器仍由宿主执行 */
    ListScrollbarGesture m_scrollbar;
    FilterScrollDrag m_filterScroll;   /* 分类栏底部横向 thumb 拖动 */
    /* 预览面板滚动条轨道连发：方向/按下点/按住/key；定时器仍由宿主执行 */
    PreviewScrollbarTrack m_pvTrack;
    /* 最大化标题栏拖动：先还原再交给系统移动（Windows 标准标题栏语义） */
    MaximizedTitleDrag m_maxDrag;
    XjsDeleteAsk     m_del;
    /* 删除后选中落点：确认前快照，由 ApplyDeleteLanding 消费 */
    DeleteLandingState m_delLand;
    XjsConfirmDialog m_confirm;           /* 卡片显示/命中/绘制；业务快照在 m_ask */
    ConfirmRequest  m_ask;                /* 确认对象：种类 + FileId/URL/路径/反馈句快照 */
    AliasAskCard    m_alias;              /* 设置别名 / 收藏标题共用输入卡 */
    ModeDlgCard     m_modeDlg;            /* 添加/编辑搜索模式模态卡 */
    PropsCard       m_props;              /* 自带属性窗（文件信息 / 系统属性入口） */
    /* 模式菜单打开时的行快照：自定义 id / 插件模式，命令回来按下标取 */
    ModeMenuSnapshot m_modeMenu;

    QTimer m_debounce;      /* 已废弃：现有版逐字即搜，无节流（保留字段只为不改构造顺序） */
    QTimer m_histTimer;     /* 单发 2s：输入停稳后落历史（现有版 ID_TIMER_HISTCOMMIT） */
    QTimer m_modeSrcTimer;  /* 单发 180ms：多来源模式胶囊悬停打开来源切换菜单 */
    int    m_modeSrcHoverKey = -999;  /* 上次排程悬停的胶囊下标（-999 = 无，避免同一颗反复排程） */
    SearchHistoryRecorder m_history;   /* 待落账词 + arm 时模式；判定/清场在类内，定时器仍留宿主 */
    QTimer m_poll;          /* 100ms：搜索完成轮询 */
    QTimer m_previewPoll;   /* 30ms：预览异步装载落地（无请求自停；连续无进展阶梯降频） */
    int    m_previewIdleTicks = 0;  /* 预览轮询连续「无内容变化」拍数：到点降频，防 pending 卡死时空转 */
    QTimer m_statusFlash;   /* 单发 200ms：状态栏防闪（现有版 ID_TIMER_SEARCHSTATUS） */
    QTimer m_syncRefresh;   /* 单发 200ms：文件同步变化合并刷新（现有版 XJS_SYNC_REFRESH_MS） */
    QTimer m_syncPoll;      /* 150ms：结果数量比对 + 新建/修改脏标记（现有版 ID_TIMER_SYNCWATCH） */
    QTimer m_scanPoll;      /* 400ms：遍历进度刷新；扫描结束补一次首搜（现有版 WM_SCAN_PROGRESS） */
    /* 同步监视：脏路径 / 保留选中重跑排队 / 大结果限速 / 重跑快照；定时器仍留宿主 */
    SyncRefreshState m_syncState;
    qint64 m_syncPaintMs = 0;   /* 上次“脏标记 → 清行缓存 + 重绘”的时刻：同步风暴里限到 ≤0.5 次/秒 */
    qint64 m_syncCountMs = 0;   /* 结果数量上次发生变化的时刻：活结果自己插行的证据，用于免掉白干的整份重跑 */
    qint64 m_syncSoftMs = 0;    /* 上次真正整份重跑的时刻：一次 1.1 秒 CPU，兜底路径也要有地板间隔 */
    /* D-461：上一帧画出来的“视口行 ID 快照”。换血后拿它比对，就能知道这一帧到底
       有没有行换人 —— 没换人（纯尾部追加）时只刷状态栏/滚动条两条窄带，不整窗重画。 */
    QVector<int> m_visIds;
    int m_visFirst = -1;
    int m_visLast = -1;
    QTimer m_caretBlink;    /* 500ms：光标相位 */
    /* 搜索框光标最近一次标脏/绘制的窗口内矩形（空 = 不亮）。
       光标只画进本窗表面，背缓冲里永远没有它，相位翻转只刷这一条。 */
    QRect m_caretRect;
    bool m_frameValid = false;       /* 背缓冲里有整帧（D-453：局部 update 直接贴回，不整窗重画） */
    bool m_warmFirstFrame = false;   /* 首帧已在 show 前预渲染进 m_canvas，首次 paint 直接贴图 */
    bool m_revealAfterFirstFrame = false; /* 首帧映射时已 DWM cloak，首次 paint 落屏后取消隐藏 */
    std::function<void()> m_afterReveal;  /* 首帧上屏后的单次回调（插件启动等延后工作） */
    QTimer m_idle;          /* 400ms：数据库加载完成后的状态刷新 */
    bool m_idleStarted = false; /* 首次显示才启动，避免构造期到期在首帧揭幕前抢跑阻塞 */
    QTimer m_sbTrack;       /* 滚动条轨道按住：400ms 首延 → 150ms/步 */
    QTimer m_pvSbTrack;     /* 预览面板滚动条轨道按住：同上语义，独立状态 */
    QTimer m_guideAnim;     /* 30ms：新手引导呼吸环/点击演示（关引导自停） */
    QTimer m_fgWatch;       /* 200ms：系统前台兜底拍（只在窗口可见时跑；见 ForegroundWatchTick） */
    bool m_fgSeen = false;  /* 本轮可见期内是否真拿到过系统前台：没拿到过就不做静默失焦判定 */
    /* 窗内右下角 Toast 卡片栈（计时/悬停/复制/关闭在 ToastState；30ms 动画驱动在本窗） */
    ToastState m_toast;
    QTimer m_toastTimer;
    bool m_toastPressed = false;
    /* Toast 必须盖在插件面板原生子控件之上：独立透明子控件承载绘制与鼠标命中 */
    QWidget* m_toastOverlay = nullptr;
    /* 模态层覆盖子控件（懒建）：宿主画布里的弹层/引导/灯箱改由它承载，盖住插件面板 */
    QWidget* m_modalOverlay = nullptr;
    QPixmap  m_modalBackdrop;            /* 弹层打开前的整窗快照（不透明底图，原生覆盖层用） */
    bool     m_modalOverlayDown = false; /* 覆盖层上左键按下未松开：点外取消后保持到松开再收 */
    bool     m_overlaySyncing = false;   /* SyncModalOverlay 重入闸门（show/update 可能同步回调宿主） */

    /* 聚合树：组行源/组号顺序/展开态/排序；目录树节点行也经它替换 */
    AggregationView m_agg;

    /* 目录树（按路径分组）：树/展开集/可见成员/树内排序/计数；与平铺聚合树互斥 */
    DirTreeView m_dir;

    /* 本轮分组维度是不是完整路径：SQL 投影第 0 列 = ParentPath（手写 @SQL 同判），
       或链上 @分组 的说法以 `路径/完整路径/绝对路径` 开头。 */
    bool IsPathGrouping(const QString& spec) const;
    /* 只看 @分组 维度词是否是路径（不看引擎投影列），供 StartSearch 在查询前定
       “路径树不需要投影列”的紧凑无投影开关。 */
    bool IsPathGroupSpec(const QString& spec) const;
    /* 由平铺组行建目录树 + 节点行源；rows = 组行（name=完整目录），ids 出参 = 树的可见行。
       返回 false = 建不出树（调用方保持平铺组行）。 */
    bool BuildDirTreeRows(QVector<int>* ids);
    /* 快路径：GROUP BY ParentPath 的组键整数 = 父目录行 ID，一趟 SqlGroupBatch
       建节点/搬成员/记父 ID；父组缺失、重复键或索引环返回 false，
       BuildDirTreeRows 再退回完整路径拆段建树。 */
    bool BuildDirTreeByGroupIds();
    /* 路径树已把组键/成员搬进树、图表也已取完：SQL 分组数组不再被读取后，延到首帧
       画完再释放（全盘 58 万组释放约 12–19ms），把这段时间移出首屏交互路径。
       serial 防止旧查询的延迟释放误放掉新查询的分组。 */
    void QueueSqlRelease(int groups);
    void FlushSqlRelease();
    /* 按当前展开态把可见行排出来（节点行 + 展开节点的成员行） */
    void CollectDirRows(QVector<int>* ids, QHash<int, int>* members);
    /* 按当前展开态重排树行源；focusPath 非空 = 焦点落回该节点行。 */
    void RebuildDirRows(const QString& focusPath);
    void SyncDirExpandedToWindow();
    /* 树内排序唯一入口：设键 → 同级重排 → 表头状态 → 焦点/滚动留住（不重跑 SQL）。 */
    void ApplyDirSort(int key, bool asc);
    /* 树排序键 → 表头字段名（"文件名" / "统计结果" / "文件大小" / "修改时间"）。 */
    QString DirSortFieldName() const;
    /* URL / MCP（sort_view）的 sort=：不给新搜索、只改排序时调用（引擎 SetSortField 已原地重排当前结果）。
       目录树 = 树已建好就立刻重排兄弟（没建树只记引擎排序，建树时接手）；
       平铺列表 = 表头排序态 + 宿主选中/焦点/锚点按文件ID归位。 */
    void ApplyUrlSortField(const QString& field, bool asc);

    SearchRunState m_run;             /* 本轮搜索：指纹 / 查询键 / 在途 / 字段拒态 */
    quint64 m_searchSerial = 0;       /* 每次 StartSearch 递增：延迟释放的唯一代际判据 */
    bool m_sqlReleasePending = false; /* 路径树成功：SQL 分组等首帧后再释放 */
    quint64 m_sqlReleaseSerial = 0;   /* 排队时的 m_searchSerial */
    int m_sqlReleaseGroups = 0;       /* 排队时引擎分组数 */
    bool m_aggChartPending = false;   /* 路径树：图表 12–16ms 也等首帧后再算 */
    ScanWatchState m_scanWatch;       /* 扫描监视：见过扫描态 / 未见扫描态等待拍数 */
    bool m_imePreedit = false;
    void    SyncHistoryToCfg();     /* 窗口历史桶 → 档案字段（落账/清空的落盘前置步） */
};

/* 双击 Ctrl 目标（进程级，设置-通用 与主窗轮询共用）：空 = 禁用；否则按档案名匹配 */
QString DoubleCtrlTarget();
void SetDoubleCtrlTarget(const QString& name);

} // namespace xjs
