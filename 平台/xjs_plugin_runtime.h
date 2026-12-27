#pragma once
/*
 * xjs_plugin_runtime.h — 插件运行时的进程级状态唯一 owner
 *
 * 【边界】
 *   PluginHost（xjs_plugin_host.h）仍是对外 facade；本类只被 平台/xjs_plugin_*.cpp
 *   使用。清单、加载状态、首窗令牌、端口、宿主 API 表、面板/预览会话全部住这里，
 *   禁止再出现第二份文件级 g_ 状态。
 *
 * 【文件分工】
 *   xjs_plugin_runtime.cpp    状态容器 + 共享小工具 + 宿主表组装 + QueryApi 解析
 *   xjs_plugin_lifecycle.cpp  清单扫描、加载/卸载、ABI 校验、启用表
 *   xjs_plugin_catalog.cpp    只读目录投影（清单/状态/配置/托管标签/图标）
 *   xjs_plugin_dispatch.cpp   命令/菜单/输入/预览/面板/事件分发
 *   xjs_plugin_api_*.cpp      按域的宿主函数表（文件/界面/窗口/搜索/预览/存储）
 */
#include <QByteArray>
#include <QCoreApplication>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSharedPointer>
#include <QString>
#include <QVector>
#include "xjs_app.h"   /* DataRoot() */

#include "xjs_plugin_types.h"

namespace xjs {

class IPluginDialogPort;
class IPluginWindowPort;

/* UI 线程闸的统一错误码（与 SDK 的 XJS_PLUGIN_ERR_THREAD 同值）。 */
inline constexpr int kUiThreadError = XJS_PLUGIN_ERR_THREAD;

class PluginRuntime {
public:
    static PluginRuntime& Instance();

    /* ---- 组装注入（main 启动时） ---- */
    void SetDialogPort(IPluginDialogPort* port);
    void SetWindowPort(IPluginWindowPort* port);
    IPluginDialogPort* DialogPort() const { return m_dialogPort; }
    IPluginWindowPort* WindowPort() const { return m_windowPort; }

    /* ---- 首窗与启动态 ---- */
    XjsWindowToken MainToken() const { return m_mainToken; }
    void SetMainToken(XjsWindowToken token) { m_mainToken = token; }
    bool HasMainWindow() const;
    bool Started() const { return m_started; }
    void SetStarted(bool started) { m_started = started; }

    /* ---- 清单条目 ---- */
    QVector<QSharedPointer<PluginEntry>>& Entries() { return m_entries; }
    const QVector<QSharedPointer<PluginEntry>>& Entries() const { return m_entries; }
    PluginEntry* FindById(const QString& id);
    const PluginEntry* FindById(const QString& id) const;
    void AppendEntry(const QSharedPointer<PluginEntry>& e);
    bool RemoveEntry(const QSharedPointer<PluginEntry>& e);
    void ClearEntries();
    /* 供插件工作线程安全持有条目生命周期（ctx->entry 裸指针 → 已加载条目的强引用） */
    QSharedPointer<PluginEntry> FindLoadedEntry(PluginEntry* e);

    /* ---- 启用表路径（plugins.json） ---- */
    const QString& EnabledPath() const { return m_enabledPath; }
    void SetEnabledPath(const QString& path) { m_enabledPath = path; }

    /* ---- 宿主 API 表 ---- */
    const XjsPluginHost& HostTable() const { return m_host; }
    void BuildHostTable();
    void* ResolveQueryApi(const QByteArray& name) const;

    /* ---- 运行时搜索模式的序号（modes.add） ---- */
    int NextModeSeq() { return ++m_modeSeq; }

    /* ---- 预览会话（绑定/过期丢弃） ---- */
    void BindPreviewSession(int requestId, XjsWindowToken token, int fileId);
    XjsWindowToken PreviewSessionToken(int requestId) const;
    void RemovePreviewSession(int requestId);
    void ClearPreviewSessions();

    /* 预览异步交付（任意线程；过期 requestId 静默丢弃） */
    int PreviewDeliverBitmap(int requestId, int w, int h, const void* bgra, int stride);
    int PreviewDeliverText(int requestId, const char* utf8);

    /* ---- 插件面板接管（xjs_plugin_dispatch.cpp） ---- */
    int PanelOpen(PluginEntry* e, XjsWindowToken window);
    int PanelClose(PluginEntry* e, XjsWindowToken window);
    int PanelGetInfo(PluginEntry* e, XjsWindowToken window, long long* serial,
                     int* wOut, int* hOut, float* scaleOut);
    int PanelDeliverBitmap(PluginEntry* e, XjsWindowToken window, long long serial,
                           int w, int h, const void* bgra, int stride);
    int PanelSetFocus(PluginEntry* e, XjsWindowToken window, int want);
    int PanelSetCaret(PluginEntry* e, XjsWindowToken window, int x, int y);
    int PanelGetRect(PluginEntry* e, XjsWindowToken window, void** hwnd,
                     int* x, int* y, int* wOut, int* hOut);
    bool PanelHasFocus(XjsWindowToken window) const;
    /* 插件被禁用/卸载前关闭它占用的全部接管面板；必须在 OnDisabled/Shutdown 前调用。
       返回找到并处理的 active 面板数（>0 说明该插件建过原生子窗）。 */
    int ClosePanelsFor(PluginEntry* e);
    bool PanelEvent(XjsWindowToken window, int type, int x, int y,
                    int delta, unsigned flags, unsigned ch);
    void ClearPanels();

private:
    PluginRuntime();
    PluginRuntime(const PluginRuntime&) = delete;
    PluginRuntime& operator=(const PluginRuntime&) = delete;

    bool SendPanelEvent(PluginEntry* e, XjsWindowToken window, int type);

    QVector<QSharedPointer<PluginEntry>> m_entries;
    mutable QMutex m_entriesMutex;
    XjsWindowToken m_mainToken = 0;
    IPluginDialogPort* m_dialogPort = nullptr;
    IPluginWindowPort* m_windowPort = nullptr;
    XjsPluginHost m_host{};
    QString m_enabledPath;
    bool m_started = false;
    int m_modeSeq = 0;

    QHash<XjsWindowToken, PluginPanelState> m_panels;
    mutable QMutex m_panelMutex;
    QHash<int, PreviewSession> m_previewSessions;
    mutable QMutex m_previewMutex;
};

inline PluginRuntime& Runtime() { return PluginRuntime::Instance(); }

/* ---- 共享小工具（定义在 xjs_plugin_runtime.cpp） ---- */
QString Utf8(const char* s);
QByteArray JsonBytes(const QJsonObject& o);
QByteArray JsonBytes(const QJsonArray& a);
/* 调用方缓冲约定：buf 空/容量 0 只报所需字节数；容量不足回 OVERFLOW，不把截断当成功。 */
int BufOut(char* buf, int cap, const QByteArray& bytes);
int BufOut(char* buf, int cap, const QString& s);
QJsonObject ReadJsonObject(const QString& path);
bool WriteJsonObject(const QString& path, const QJsonObject& o);
QJsonValue NormalizeConfigValue(const QJsonValue& v);
QJsonObject ConfigDefaults(const QJsonArray& schema);
QJsonObject MergeConfig(const QJsonObject& defaults, const QJsonObject& saved);
int ModeIndex(const QString& name);

QString SafeStoragePath(const QString& dataDir, const QString& key);
/* 插件包目录双根口径（2026-12-25）：
   - 内置插件根 = exeDir/plugins（随包插件；便携模式下的插件根）
   - 可写插件根 = DataRoot()/plugins（便携模式下 DataRoot==exeDir，两根相同 = 与旧行为完全一致；
     安装到 Program Files 等只读位置时 DataRoot 回退用户数据目录，新装/更新插件落这里不再写失败）
   加载扫描先扫可写根再扫内置根并跳过同 id（用户目录新版优先覆盖内置旧版）。 */
inline QString BuiltinPluginsRoot() {
    return QCoreApplication::applicationDirPath() + QStringLiteral("/plugins");
}
inline QString WritablePluginsRoot() {
    return DataRoot() + QStringLiteral("/plugins");
}

/* 扫描一个插件目录生成清单条目（只读目录与 manifest，不加载动态库）。
   Startup 与 InstallFromZip 共用，避免"启动扫描"和"安装登记"长出两套字段解析。 */
QSharedPointer<PluginEntry> ScanPluginDirectory(const QFileInfo& dirInfo,
                                                const QJsonObject& enabledTable);

/* 卸载插件（实现于 xjs_plugin_lifecycle.cpp）：通知插件退出并卸载动态库，再把插件目录
   整体移入 plugins/.trash/<标识>[_n]。movedTo 非空时返回实际移动到的目录路径
   （热更新换入失败时据此回滚）；失败返回 false 并写 err。 */
bool UninstallPlugin(const QString& id, QString* movedTo, QString* err = nullptr);

/* 只读内置根插件（如 Program Files/plugins 下）热更新前的摘除：
   停止/卸载旧插件并从运行时条目注销，但不移动或改动磁盘上的旧目录（目录可能无写权限）。
   返回旧条目的 dataDir，供新版安装到可写根后迁移用户数据；失败返回 false 并写 err。
   成功后若换入失败，可重新 ScanPluginDirectory(oldDir) 登记并 SetEnabled 回滚。 */
bool DetachReadOnlyBuiltinForReplace(const QString& id, QString* oldDataDir,
                                     QString* err = nullptr);

/* 插件清单里的相对资源路径归一：必须落在插件目录内且真实存在。 */
QString ResolveInsidePlugin(const QString& pluginDir, const QString& raw);

/* sidebar.set / 清单「侧栏」共用同一套形状：
   [{"标识","分组","项":[{"标识","标题","图标","徽标","选中"}]}] */
bool ParseSidebarGroups(const QJsonArray& a, const QString& pluginId,
                        QVector<PluginSidebarGroup>* out,
                        const QString& pluginDir = QString());

bool IsUiThread();
QSharedPointer<PluginEntry> EntryOfCtx(XjsPluginCtx* ctx);
bool PluginHasCap(const PluginEntry& e, const char* cap);

IPluginWindowPort* Port();
bool HasMainWindow();

/* ---- 按域的宿主函数表（定义在 xjs_plugin_api_*.cpp） ---- */
namespace pluginapi {

struct QueryBinding {
    const char* name;
    void* fn;
};

void FillFileApi(XjsPluginHost* host);
void FillUiApi(XjsPluginHost* host);
void FillPreviewApi(XjsPluginHost* host);
void FillStorageApi(XjsPluginHost* host);

const QueryBinding* FileQueries(int* count);
const QueryBinding* UiQueries(int* count);
const QueryBinding* WindowQueries(int* count);
const QueryBinding* SearchQueries(int* count);
const QueryBinding* StorageQueries(int* count);
const QueryBinding* PaintQueries(int* count);
const QueryBinding* DataQueries(int* count);

} // namespace pluginapi

} // namespace xjs
