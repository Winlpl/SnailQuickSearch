#pragma once
/*
 * xjs_plugin_host.h — Qt 宿主的插件运行时（清单 + DLL + 宿主 API）
 *
 * 【边界】
 *   本模块只做“插件生命周期 + 宿主 API 表 + QueryApi 解析”，不画任何界面。
 *   界面消费方（设置页/侧栏/菜单/状态栏）只经 PluginHost 的窄口读清单与状态，
 *   不直接持有 XjsPluginEntry 或 DLL 句柄。
 *
 * 【平台】
 *   参照插件是 Windows PE DLL；非 Windows 平台 PluginHost::Startup 是空实现，
 *   UI 仍能用 ListJson() 显示“本平台不支持原生插件”，不会静默假装加载成功。
 */
#include <functional>

#include <QJsonArray>
#include <QRectF>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include "xjs_sidebar_model.h"
#include "xjs_plugin_ui_types.h"
#include "xjs_plugin_sdk.h"

class QPainter;

namespace xjs {

class IPluginDialogPort;
class IPluginWindowPort;

class PluginHost {
public:
    static PluginHost& Instance();

    /* 在首窗构造完成、引擎已打开之后调用一次。mainWindow = 首窗令牌；
       扫描 exe 同级 plugins/，读取清单并按持久化启用表加载 DLL。 */
    void Startup(XjsWindowToken mainWindow);
    void Shutdown();
    /* 由 main 组装时注入：插件请求的保存/打开/输入/确认都走这个端口，
       插件宿主本身不弹任何原生控件。 */
    void SetDialogPort(IPluginDialogPort* port);
    /* 由 main 组装时注入：窗口状态/布局/截图/面板/设置窗/商城等
       UI 动作只经此端口，插件宿主不持有宿主窗口指针。 */
    void SetWindowPort(IPluginWindowPort* port);

    bool Started() const;
    bool NativeSupported() const;

    /* 设置页/状态栏消费：全部清单项（含禁用、清单错误、未加载） */
    QJsonArray ListJson() const;
    QJsonObject StateJson(const QString& id) const;
    int Count() const;
    QStringList Ids() const;

    bool SetEnabled(const QString& id, bool enabled, QString* err = nullptr);
    bool IsEnabled(const QString& id) const;
    bool IsLoaded(const QString& id) const;

    /* 卸载插件：先停用（卸载 DLL），再把插件目录整体移到 plugins/.trash/<id>[_n]，
       摘掉启用表项并从运行时条目移除。移动失败会回滚启用态并返回 false。 */
    bool Uninstall(const QString& id, QString* err = nullptr);

    /* 从插件商城下载的 zip 安装插件（异步）：校验标识/目标目录/压缩包/清单标识后，
       用系统自带工具解压到 plugins/<id>/ 并登记、默认启用/加载（动态库加载失败留在条目错误里）。
       - replace=false（新安装）：同标识插件已安装时拒绝覆盖。
       - replace=true（热更新）：解压到暂存目录并校验清单后，先走卸载路径通知旧插件退出
         （OnDisabled/Shutdown/OnHostGone 并卸载动态库，旧目录移入 plugins/.trash），
         保留旧版 data/ 后把新版换入 plugins/<id>/ 并恢复原启用状态；换入失败则回滚旧版。
       - 启动成功返回 true，随后经 onExtractProgress 报告解压进度（percent=-1 表示总量未知），
         结束（成败均一次）调用 onDone；onDone 可能在返回前同步触发（如启动工具失败），
         故返回 true 后调用方不得再自行重复收尾。
       - 启动前失败（参数/目录/zip 校验不过/无可用解压工具）返回 false 并写 err，不调用回调。 */
    using InstallProgressFn = std::function<void(int percent, qint64 done, qint64 total)>;
    using InstallDoneFn = std::function<void(bool ok, const QString& err)>;
    bool InstallFromZip(const QString& id, const QString& zipPath, bool replace,
                        InstallProgressFn onExtractProgress, InstallDoneFn onDone,
                        QString* err = nullptr);

    /* 声明式配置：manifest 的「配置」数组 → 键值 JSON（当前值）+ 模型 JSON */
    QJsonObject ConfigValues(const QString& id) const;
    bool SetConfigValues(const QString& id, const QJsonObject& values, QString* err = nullptr);
    QJsonArray ConfigSchema(const QString& id) const;
    /* 可选导出 XjsPlugin_DynamicConfig 的宿主入口；插件未加载/未导出时返回空对象。 */
    QJsonObject DynamicConfig(const QString& id, const QJsonObject& request, bool* ok = nullptr) const;
    /* 详情页按钮项：以主搜索窗为 owner 调插件 OnCommand（命令标识 = 清单「标识」）。 */
    bool ConfigCommand(const QString& id, const QString& key, QString* err = nullptr);

    /* 皮肤变化等进程事件：转给已订阅插件（只在 UI 线程调用） */
    void NotifySkinChanged(XjsWindowToken window = 0);
    /* SDK 事件统一派发入口：订阅掩码命中才回调；window=0 表示进程级事件 */
    void DispatchEvent(int eventType, XjsWindowToken window, void* result);
    /* 定向派发：只回调 subscriberIds 里列出的插件（仍须启用/已加载/订阅掩码命中）。
       DataChangeHub 用它在 SYNC 时只通知当前仍有有效数据订阅的插件。 */
    void DispatchEventToSubscribers(const QStringList& subscriberIds, int eventType,
                                    XjsWindowToken window, void* result);

    /* 插件面板/侧栏等后续批次消费的清单能力查询 */
    bool HasCapability(const QString& id, const QString& cap) const;

    /* 侧栏：合并所有已启用插件的动态/静态分组；点击项回插件的 OnCommand(标识) */
    QVector<PluginSidebarGroup> SidebarGroups() const;
    void PushSidebar();
    /* 插件刚启用（或宿主启动时补载）后，把当前窗口结果作为一次 SEARCH_COMPLETE 补发给
       所有窗：动态侧栏插件（type-stats）只靠该事件建组，宿主启动晚于首搜/用户刚开插件时
       不能等下一次输入。 */
    void BootstrapSearchEvents();
    bool SidebarCommand(const QString& pluginId, const QString& key, XjsWindowToken w);
    /* 侧栏分组折叠/拖动顺序（进程共享，随 qt_settings 即时落盘；prefKey 由 SidebarGroups 提供） */
    void ToggleSidebarFold(const QString& prefKey);
    void MoveSidebarGroupTo(const QString& prefKey, int targetIndex);

    /* 状态栏插件项：清单声明 + 已启用状态；点击回 OnCommand(标识) */
    QVector<PluginStatusBarItem> StatusBarItems() const;
    /* 动态菜单：kind = sidebar/tag/fileCtx/searchBox；返回插件给的菜单项数组 */
    QJsonArray BuildMenu(const QString& id, const QString& kind, XjsWindowToken w,
                         const QVector<int>& fileIds, const QString& input) const;
    /* 清单「菜单」静态项（fileCtx 消费；按 时机/扩展名 过滤由调用方做） */
    QJsonArray StaticMenus(const QString& id) const;
    /* 清单「搜索框菜单」静态项（searchBox 消费） */
    QJsonArray StaticSearchBoxMenus(const QString& id) const;
    /* 插件命令（菜单/侧栏共用）：fileIds 只在 fileCtx 类命令里非空 */
    bool Command(const QString& pluginId, const QString& key, XjsWindowToken w,
                 const QVector<int>& fileIds = {}, int kind = 0);
    /* 插件显示名（菜单里多插件分组头） */
    QString DisplayName(const QString& id) const;
    /* 搜索输入拦截（searchInputIntercept）：首个返回 1 的插件接管本次搜索 */
    bool InputIntercept(const QString& text, XjsWindowToken w);
    /* 接管型搜索模式（无 template 的 searchModes）：返回 1 = 插件已接管 */
    bool SearchMode(const QString& pluginId, const QString& modeId, XjsWindowToken w,
                    const QString& input);
    /* "打开"动作前询问（OnOpenRequest）：首个返回非 0 的插件接管打开 */
    bool TakeOpen(const QString& path, int fileId, XjsWindowToken w);
    /* 托管标签请求（OnTagRequest）：hostedSearch 能力插件；out 为空 = 失败 */
    bool TagRequest(const QString& pluginId, const QString& reqJson, QString* out) const;
    /* 清单「托管标签」：只收已启用且清单有效的插件。界面侧在 @别名: 识别、
       胶囊上屏和查询翻译时各取一次（表很小，不做跨模块缓存）。 */
    QVector<HostedTagInfo> HostedTags() const;
    /* 清单「搜索模式」：模板型由宿主转胶囊；接管型点菜单直接回调 OnSearchMode。 */
    QVector<PluginModeInfo> SearchModes() const;
    bool HostedTagByAlias(const QString& alias, HostedTagInfo* out) const;
    bool HostedTagById(const QString& pluginId, const QString& tagId, HostedTagInfo* out) const;
    /* 托管标签候选：优先问 OnTagRequest {"请求":"候选"}，失败回清单「可选输入」。
       只返回「输入值」行；分割线不进 Qt 菜单（Qt 菜单只有单层行）。 */
    QVector<HostedTagOption> TagCandidates(const QString& pluginId, const QString& tagId) const;
    /* 插件数据目录下 data/scripts/*.lua 的文件名（按名排序）；插件未启用/未加载/目录不存在 = 空。
       用于 @图表 胶囊的脚本下拉候选（lua-chart 的脚本放 data/scripts）。 */
    QStringList PluginScriptNames(const QString& pluginId) const;
    /* 侧栏拖放（OnDrop）：payload 为 SDK 规定的三键 JSON */
    void SidebarDrop(const QString& pluginId, const QString& target,
                     const QString& payloadJson, XjsWindowToken w);
    bool SidebarAcceptsDrop(const QString& pluginId) const;
    /* 清单「分类图标」：全部清单有效的插件（启用与否都列，选择器可预览）。
       只做静态清单读取；文件路径在 Startup 扫描时已归一/校验。 */
    QVector<PluginIconInfo> CategoryIcons() const;
    QString CategoryIconPath(const QString& pluginId, const QString& iconId) const;
    /* 预览接管（preview）：返回 true = 插件已接管，异步交付 */
    bool PreviewTake(int fileId, int requestId, XjsWindowToken w);
    /* 面板交互事件（preview-panel）：把宿主鼠标/滚轮/键盘/IME 转给当前 owner */
    bool PanelEvent(XjsWindowToken w, int type, int x, int y,
                    int delta = 0, unsigned flags = 0, unsigned ch = 0);
    bool PanelHasFocus(XjsWindowToken w) const;
    /* 预览由开到关时收掉当前插件接管面板；返回是否真关了一个。 */
    bool ClosePanel(XjsWindowToken w);

    /* 列表绘制扩展 (list.paint): 是否有已启用插件注册了回调 / 按作用域调全部回调。
       scope = XJS_PAINT_SCOPE_BLOCK | XJS_PAINT_SCOPE_ROW; bounds 为画布 DIP 矩形。
       返回非 0 = 至少一个插件画了内容。仅 UI 线程、仅在宿主列表绘制帧内调用。 */
    bool HasListPaint() const;
    int PaintList(XjsWindowToken window, int scope, int rowIndex, int rowFileId,
                  QPainter& p, const QRectF& bounds, qreal scrollY = 0, qreal* contentH = nullptr,
                  bool* viewportLocal = nullptr);
    /* list.paint 交互/输入框 (2026-12-24 追加):
       HasListInput = 有启用插件注册了交互回调; DispatchListInput 把一条输入事件转发给全部注册插件;
       Begin/EndListPaintFrame 包住一帧 m_win.Paint: ops->Input 先暂存, 帧末一次性同步到宿主输入浮层。 */
    bool HasListInput() const;
    int DispatchListInput(XjsWindowToken window, const XjsListInputEvent& ev);
    void BeginListPaintFrame(XjsWindowToken window);
    void EndListPaintFrame(XjsWindowToken window);

private:
    PluginHost();
    ~PluginHost();
    PluginHost(const PluginHost&) = delete;
    PluginHost& operator=(const PluginHost&) = delete;
};

} // namespace xjs
