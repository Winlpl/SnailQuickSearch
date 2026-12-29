/*
 * xjs_plugin_lifecycle.cpp — 插件生命周期：清单扫描、加载/卸载、ABI 校验、启用表
 *
 * 边界：本文件只管“插件怎么进来、怎么出去”，不接插件命令/菜单/事件。
 * 所有进程级状态仍归 PluginRuntime；PluginHost 只是 facade。
 */
#include "xjs_plugin_runtime.h"
#include "xjs_data_change.h"
#include "xjs_path.h"
#include "xjs_plugin_signature.h"
#include "xjs_plugin_window_port.h"
#include "xjs_virtual_mouse.h"

#include <QCoreApplication>
#include <QSet>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QDebug>
#include <QSharedPointer>

#include "xjs_app.h"

namespace xjs {

namespace {

/* 插件退出前把本插件的 modes.add 运行时模式一起收走：会话级条目只活在 customModes，
   先从列表摘掉，再清各窗胶囊并按当前输入重搜，避免插件禁用后留下失效来源（参照
   XjsPluginApiPruneOwners → XjsHostedPurgeMode）。 */
bool PluginDirWritable(const QString& dir) {
    const QString probePath = XjsPathJoin(dir, QStringLiteral(".xjs_plug_probe_%1")
                                                   .arg(QCoreApplication::applicationPid()));
    QFile probe(probePath);
    if (!probe.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    probe.close();
    probe.remove();
    return true;
}

void PurgeRuntimeModes(const QString& pluginId) {
    const QString prefix = QStringLiteral("p:%1:").arg(pluginId);
    QVector<QString> ids;
    auto& list = App::Get().customModes;
    for (int i = list.size() - 1; i >= 0; --i) {
        if (!list[i].id.startsWith(prefix)) continue;
        ids.prepend(list[i].id);
        list.removeAt(i);
    }
    if (IPluginWindowPort* port = Port())
        for (const QString& id : ids) port->PurgeModeTags(id);
}

} // namespace

QSharedPointer<PluginEntry> ScanPluginDirectory(const QFileInfo& di, const QJsonObject& enabledTable) {
    const QString manifestPath = XjsPathJoin(di.absoluteFilePath(), QStringLiteral("manifest.json"));
    if (!QFileInfo::exists(manifestPath)) return nullptr;
    QSharedPointer<PluginEntry> e(new PluginEntry);
    e->dir = di.absoluteFilePath();
    e->id = di.fileName();
    if (PluginDirWritable(e->dir)) {
        e->dataDir = XjsPathJoin(e->dir, QStringLiteral("data"));
    } else {
        /* 安装目录只读（如 Program Files）：插件私有数据落到可写数据根，与宿主设置/索引同口径 */
        e->dataDir = XjsPathJoin(XjsPathJoin(XjsPathJoin(DataDir(), QStringLiteral("plugins")),
                                             e->id), QStringLiteral("data"));
    }
    e->manifest = ReadJsonObject(manifestPath);
    e->name = e->manifest.value(QStringLiteral("名称")).toString(e->id);
    e->version = e->manifest.value(QStringLiteral("版本")).toString();
    e->author = e->manifest.value(QStringLiteral("作者")).toString();
    e->desc = e->manifest.value(QStringLiteral("简介")).toString();
    e->type = e->manifest.value(QStringLiteral("类型")).toString(QStringLiteral("library"));
    e->abi = e->manifest.value(QStringLiteral("接口版本")).toInt(0);
    e->configSchema = e->manifest.value(QStringLiteral("配置")).toArray();
    e->configDefaults = ConfigDefaults(e->configSchema);
    e->configValues = MergeConfig(e->configDefaults,
                                  ReadJsonObject(XjsPathJoin(e->dataDir, QStringLiteral("配置.json"))));
    e->capabilities = e->manifest.value(QStringLiteral("能力")).toArray();
    /* 清单「分类图标」：设置-分类与别名的图标选择器用它填充「插件图标」组。
       只认 标识/名称/文件 三键；文件按插件目录归一，越界或不存在的整项跳过。 */
    const QJsonArray iconDefs = e->manifest.value(QStringLiteral("分类图标")).toArray();
    if (iconDefs.size() <= 64) {
        for (const QJsonValue& iv : iconDefs) {
            if (!iv.isObject()) continue;
            const QJsonObject io = iv.toObject();
            const QString iconId = io.value(QStringLiteral("标识")).toString().trimmed();
            if (iconId.isEmpty() || iconId.size() > 64 || iconId.contains(QLatin1Char('/'))) continue;
            bool dup = false;
            for (const PluginIconInfo& old : e->categoryIcons)
                if (old.iconId == iconId) { dup = true; break; }
            if (dup) continue;
            PluginIconInfo info;
            info.pluginId = e->id;
            info.pluginName = e->name;
            info.iconId = iconId;
            info.name = io.value(QStringLiteral("名称")).toString(iconId);
            info.filePath = ResolveInsidePlugin(e->dir, io.value(QStringLiteral("文件")).toString());
            if (info.filePath.isEmpty()) continue;
            e->categoryIcons.push_back(info);
        }
    }
    QString dyn = e->manifest.value(QStringLiteral("动态库")).toString();
    e->staticPlugin = dyn.isEmpty();
    if (e->staticPlugin) dyn = e->id + QStringLiteral(".dll");
#if !defined(Q_OS_WIN)
    /* 同一份 manifest 跨平台复用：Windows 的 xxx.dll 在 Linux/macOS 换成本地后缀。 */
    if (!e->staticPlugin && dyn.endsWith(QStringLiteral(".dll"))) {
        dyn.chop(4);
#ifdef Q_OS_MACOS
        dyn += QStringLiteral(".dylib");
#else
        dyn += QStringLiteral(".so");
#endif
    }
#endif
    e->dllPath = XjsPathJoin(e->dir, dyn);
    const QString manifestId = e->manifest.value(QStringLiteral("标识")).toString();
    if (manifestId != e->id) {
        e->error = QStringLiteral("清单标识与目录名不一致");
    } else if (e->type != QLatin1String("library") && e->type != QLatin1String("app")) {
        e->error = QStringLiteral("Qt 宿主只加载 library / app 型插件（未知类型: %1）").arg(e->type);
    } else if (e->abi <= 0 || e->abi > XJS_PLUGIN_ABI_VERSION) {
        e->error = QStringLiteral("接口版本 %1 超出宿主 ABI %2").arg(e->abi).arg(XJS_PLUGIN_ABI_VERSION);
    } else if (!e->staticPlugin && !QFileInfo::exists(e->dllPath)) {
        e->error = QStringLiteral("动态库不存在: %1").arg(e->dllPath);
    } else {
        e->manifestOk = true;
        /* 只有目录、标识、版本与全部非运行期文件都能通过内置公钥验签才算官方插件；
           无签名、签名被改或文件被替换一律按第三方插件显示。 */
        e->official = VerifyOfficialPluginDir(e->dir, e->id, e->version);
    }
    /* 启用表：mcp-service / 空间地图 / SQL 生成器 / 批量重命名 / 磁盘活动 / 媒体预览
       + 默认侧栏的四个分组来源（常用位置 / 磁盘卷 / 文件类型 / 快捷条件）默认开，
       其余默认关；侧栏没展开时这些分组不占界面，展开即得默认布局。 */
    bool enabled = (e->id == QLatin1String("mcp-service") ||
                    e->id == QLatin1String("space-map") ||
                    e->id == QLatin1String("sql-generator") ||
                    e->id == QLatin1String("batch-rename") ||
                    e->id == QLatin1String("disk-activity") ||
                    e->id == QLatin1String("media-preview") ||
                    e->id == QLatin1String("common-places") ||
                    e->id == QLatin1String("volumes") ||
                    e->id == QLatin1String("type-stats") ||
                    e->id == QLatin1String("quick-filters") ||
                    e->id == QLatin1String("lua-chart"));
    if (enabledTable.contains(e->id)) enabled = enabledTable.value(e->id).toBool(enabled);
    e->enabled = enabled && e->manifestOk;
    return e;
}

void PluginHost::Startup(XjsWindowToken mainWindow) {
    if (Runtime().Started()) return;
    Runtime().SetMainToken(mainWindow);
    if (!HasMainWindow()) {
        qWarning() << "插件宿主启动失败：首窗令牌无效";
        return;
    }
    Runtime().BuildHostTable();
    Runtime().SetEnabledPath(XjsPathJoin(DataDir(), QStringLiteral("plugins.json")));

    const QJsonObject enabledTable = ReadJsonObject(Runtime().EnabledPath())
                                          .value(QStringLiteral("启用")).toObject();

    /* 双目录合并扫描：先可写用户根（DataRoot/plugins），再内置根（exeDir/plugins）；
       同名 id 用户根优先（内置版被跳过）。便携模式下两根相同，只扫一次 */
    QStringList roots;
    roots.append(WritablePluginsRoot());
    if (QDir::cleanPath(BuiltinPluginsRoot()) != QDir::cleanPath(WritablePluginsRoot()))
        roots.append(BuiltinPluginsRoot());
    QSet<QString> seenIds;
    for (const QString& root : roots) {
        const QDir pluginsDir(root);
        const QFileInfoList dirs = pluginsDir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo& di : dirs) {
            QSharedPointer<PluginEntry> e = ScanPluginDirectory(di, enabledTable);
            if (!e) continue;
            if (seenIds.contains(e->id)) continue;
            seenIds.insert(e->id);
            Runtime().AppendEntry(e);
        }
    }

    Runtime().SetStarted(true);

    for (const auto& e : Runtime().Entries()) {
        if (!e->enabled) continue;
        QString err;
        SetEnabled(e->id, true, &err);
    }
    qInfo().noquote() << "插件宿主: 扫描" << Runtime().Entries().size() << "个清单，"
                      << "已加载" << ([](const QVector<QSharedPointer<PluginEntry>>& es) {
                             int n = 0; for (const auto& e : es) if (e->loaded) ++n; return n;
                         })(Runtime().Entries()) << "个";
    PushSidebar();
}

void PluginHost::Shutdown() {
    if (!Runtime().Started()) return;
    for (const auto& e : Runtime().Entries()) {
        if (!e || (!e->loaded && !e->retained)) continue;
        /* 先撤订阅域：Shutdown 期间不再给正在卸载的插件派发 SYNC；
           fnShutdown 返回后再按 loaded=false 清一次，兜住异步迟到登记。 */
        DataChangeHub::Instance().RemoveSubscriber(e->id);
        /* 先关面板：插件面板容器（宿主创建）里可能挂着插件 new 出来的布局/控件，
           其本地虚表在插件 DLL 里；DLL 卸载后容器随主窗析构会触到已卸载的虚表。
           这里趁 DLL 还在，走正常 CLOSE → 宿主销毁容器。 */
        Runtime().ClosePanelsFor(e.get());
        if (e->fnOnHostGone) e->fnOnHostGone(e->ctx);
        if (e->fnShutdown) e->fnShutdown(e->ctx);
        VirtualMouse::Instance().ReleaseOwner(e->id);
        e->fnListPaint = nullptr;
        e->listPaintUser = nullptr;
        e->fnListInput = nullptr;
        e->listInputUser = nullptr;
        e->loaded = false;
        DataChangeHub::Instance().RemoveSubscriber(e->id);
        e->retained = false;
        if (e->lib) { e->lib->unload(); delete e->lib; e->lib = nullptr; }
        delete e->ctx;
        e->ctx = nullptr;
    }
    Runtime().ClearPanels();
    Runtime().ClearPreviewSessions();
    Runtime().ClearEntries();
    Runtime().SetMainToken(0);
    Runtime().SetDialogPort(nullptr);
    Runtime().SetWindowPort(nullptr);
    Runtime().SetStarted(false);
}
bool PluginHost::SetEnabled(const QString& id, bool enabled, QString* err) {
    QSharedPointer<PluginEntry> target;
    for (const auto& e : Runtime().Entries()) if (e->id == id) { target = e; break; }
    if (!target) {
        if (err) *err = QStringLiteral("插件不存在: %1").arg(id);
        return false;
    }
    if (enabled == target->enabled && enabled == target->loaded) return true;

    if (!enabled) {
        PurgeRuntimeModes(target->id);
        DataChangeHub::Instance().RemoveSubscriber(target->id);
        VirtualMouse::Instance().ReleaseOwner(target->id);
        if (target->loaded) {
            const int panelsClosed = Runtime().ClosePanelsFor(target.data());
            /* 带原生子窗的插件（如 AI 助手的 WebView2）在 DLL 卸载后仍有异步回调，
               立即 Shutdown/unload 会把回调打进已卸载模块。这里保留 ctx 与 DLL，
               只做“热禁用”；下次启用直接恢复，进程退出时统一收尾。 */
            if ((target->retained || target->panelSeen || panelsClosed > 0) &&
                target->lib && target->ctx && !target->fnOnDisabled) {
                /* 热保留（DLL 未卸载）：回调指针保持有效 —— PaintList 只认 enabled && loaded，
                   所以禁用期间不会被调；再启用时直接恢复 loaded，不能再调 Init 重新注册。 */
                target->retained = true;
                target->loaded = false;
                DataChangeHub::Instance().RemoveSubscriber(target->id);
                target->enabled = false;
                target->error.clear();
                QJsonObject table = ReadJsonObject(Runtime().EnabledPath()).value(QStringLiteral("启用")).toObject();
                table.insert(id, false);
                WriteJsonObject(Runtime().EnabledPath(), QJsonObject{{QStringLiteral("启用"), table}});
                PushSidebar();
                DispatchEvent(XJS_PLUGIN_EVT_PLUGINS, 0, nullptr);
                return true;
            }
            if (target->fnOnDisabled) target->fnOnDisabled(target->ctx);
            if (target->fnShutdown) target->fnShutdown(target->ctx);
            target->fnListPaint = nullptr;
            target->listPaintUser = nullptr;
            target->fnListInput = nullptr;
            target->listInputUser = nullptr;
            target->loaded = false;
            DataChangeHub::Instance().RemoveSubscriber(target->id);
            target->retained = false;
            if (target->lib) { target->lib->unload(); delete target->lib; target->lib = nullptr; }
            delete target->ctx;
            target->ctx = nullptr;
        }
        target->enabled = false;
        target->error.clear();
          QJsonObject table = ReadJsonObject(Runtime().EnabledPath()).value(QStringLiteral("启用")).toObject();
        table.insert(id, false);
        WriteJsonObject(Runtime().EnabledPath(), QJsonObject{{QStringLiteral("启用"), table}});
        PushSidebar();
        DispatchEvent(XJS_PLUGIN_EVT_PLUGINS, 0, nullptr);
        return true;
    }

    if (target->retained && target->lib && target->ctx) {
        target->enabled = true;
        target->loaded = true;
        target->error.clear();
        QJsonObject table = ReadJsonObject(Runtime().EnabledPath()).value(QStringLiteral("启用")).toObject();
        table.insert(id, true);
        WriteJsonObject(Runtime().EnabledPath(), QJsonObject{{QStringLiteral("启用"), table}});
        PushSidebar();
        DispatchEvent(XJS_PLUGIN_EVT_PLUGINS, 0, nullptr);
        return true;
    }

    target->enabled = true;
    if (target->staticPlugin) {
        /* 纯声明式插件没有动态库也没有生命周期回调；启用即“已加载”，
           侧栏/菜单等能力全部从清单读取。 */
        target->loaded = true;
        target->error.clear();
        QJsonObject table = ReadJsonObject(Runtime().EnabledPath()).value(QStringLiteral("启用")).toObject();
        table.insert(id, true);
        WriteJsonObject(Runtime().EnabledPath(), QJsonObject{{QStringLiteral("启用"), table}});
        PushSidebar();
        DispatchEvent(XJS_PLUGIN_EVT_PLUGINS, 0, nullptr);
        return true;
    }

    QLibrary* lib = new QLibrary(target->dllPath);
    lib->setLoadHints(QLibrary::ResolveAllSymbolsHint);
    if (!lib->load()) {
        target->enabled = false;
        target->error = QStringLiteral("加载动态库失败: %1").arg(lib->errorString());
        delete lib;
        if (err) *err = target->error;
        return false;
    }
    auto getInfo = reinterpret_cast<const XjsPluginInfo* (XJS_PLUGIN_CALL*)()>(
        lib->resolve("XjsPlugin_GetInfo"));
    auto init = reinterpret_cast<int (XJS_PLUGIN_CALL*)(XjsPluginCtx*, const XjsPluginHost*)>(
        lib->resolve("XjsPlugin_Init"));
    auto shutdown = reinterpret_cast<void (XJS_PLUGIN_CALL*)(XjsPluginCtx*)>(
        lib->resolve("XjsPlugin_Shutdown"));
    if (!getInfo || !init || !shutdown) {
        target->enabled = false;
        target->error = QStringLiteral("缺少固定导出 GetInfo/Init/Shutdown");
        lib->unload();
        delete lib;
        if (err) *err = target->error;
        return false;
    }
    const XjsPluginInfo* info = getInfo();
    if (!info || !info->id || target->id != QString::fromUtf8(info->id) ||
        info->abiVersion > XJS_PLUGIN_ABI_VERSION) {
        target->enabled = false;
        target->error = QStringLiteral("GetInfo 的标识/ABI 与清单不一致");
        lib->unload();
        delete lib;
        if (err) *err = target->error;
        return false;
    }
    target->lib = lib;
    target->fnGetInfo = getInfo;
    target->fnInit = init;
    target->fnShutdown = shutdown;
    target->fnOnDisabled = reinterpret_cast<void (XJS_PLUGIN_CALL*)(XjsPluginCtx*)>(
        lib->resolve("XjsPlugin_OnDisabled"));
    target->fnOnHostGone = reinterpret_cast<void (XJS_PLUGIN_CALL*)(XjsPluginCtx*)>(
        lib->resolve("XjsPlugin_OnHostGone"));
    target->fnOnConfigChanged = reinterpret_cast<void (XJS_PLUGIN_CALL*)(XjsPluginCtx*, const char*)>(
        lib->resolve("XjsPlugin_OnConfigChanged"));
    target->fnDynamicConfig = reinterpret_cast<int (XJS_PLUGIN_CALL*)(XjsPluginCtx*, const char*,
                                                                     char*, int)>(
        lib->resolve("XjsPlugin_DynamicConfig"));
    target->fnOnPluginMessage = reinterpret_cast<int (XJS_PLUGIN_CALL*)(XjsPluginCtx*, const char*,
                                                                       const char*, char*, int)>(
        lib->resolve("XjsPlugin_OnPluginMessage"));
    target->fnOnCommand = reinterpret_cast<void (XJS_PLUGIN_CALL*)(XjsPluginCtx*, const char*,
                                                                  XjsWindowToken, const int*, int, int)>(
        lib->resolve("XjsPlugin_OnCommand"));
    target->fnBuildMenu = reinterpret_cast<int (XJS_PLUGIN_CALL*)(XjsPluginCtx*, const char*,
                                                                 XjsWindowToken, const int*, int,
                                                                 const char*, char*, int)>(
        lib->resolve("XjsPlugin_BuildMenu"));
    target->fnOnSearchMode = reinterpret_cast<int (XJS_PLUGIN_CALL*)(XjsPluginCtx*, const char*,
                                                                    XjsWindowToken, const char*)>(
        lib->resolve("XjsPlugin_OnSearchMode"));
    target->fnOnInput = reinterpret_cast<int (XJS_PLUGIN_CALL*)(XjsPluginCtx*, XjsWindowToken,
                                                               const char*)>(
        lib->resolve("XjsPlugin_OnInput"));
    target->fnOnPreview = reinterpret_cast<int (XJS_PLUGIN_CALL*)(XjsPluginCtx*, int,
                                                                 XjsWindowToken, int)>(
        lib->resolve("XjsPlugin_OnPreview"));
    target->fnOnEvent = reinterpret_cast<void (XJS_PLUGIN_CALL*)(XjsPluginCtx*, int,
                                                                XjsWindowToken, void*)>(
        lib->resolve("XjsPlugin_OnEvent"));
    target->fnOnPanelEvent = reinterpret_cast<void (XJS_PLUGIN_CALL*)(XjsPluginCtx*,
                                                                     XjsWindowToken,
                                                                     const XjsPanelEvent*)>(
        lib->resolve("XjsPlugin_OnPanelEvent"));
    target->fnOnTagRequest = reinterpret_cast<int (XJS_PLUGIN_CALL*)(XjsPluginCtx*, const char*,
                                                                    char*, int)>(
        lib->resolve("XjsPlugin_OnTagRequest"));
    target->fnOnDrop = reinterpret_cast<void (XJS_PLUGIN_CALL*)(XjsPluginCtx*, const char*,
                                                               XjsWindowToken, const char*,
                                                               const char*)>(
        lib->resolve("XjsPlugin_OnDrop"));
    target->fnOnOpenRequest = reinterpret_cast<int (XJS_PLUGIN_CALL*)(XjsPluginCtx*,
                                                                     XjsWindowToken,
                                                                     const char*)>(
        lib->resolve("XjsPlugin_OnOpenRequest"));
    target->info = const_cast<XjsPluginInfo*>(info);
    target->ctx = new XjsPluginCtx;
    target->ctx->entry = target.data();
    target->loaded = true;
    const int rc = init(target->ctx, &Runtime().HostTable());
    if (rc != XJS_PLUGIN_OK) {
        target->loaded = false;
        target->enabled = false;
        target->error = QStringLiteral("XjsPlugin_Init 返回 %1").arg(rc);
        if (shutdown) shutdown(target->ctx);
        target->fnListPaint = nullptr;
        target->listPaintUser = nullptr;
        target->fnListInput = nullptr;
        target->listInputUser = nullptr;
        delete target->ctx;
        target->ctx = nullptr;
        lib->unload();
        delete lib;
        target->lib = nullptr;
        if (err) *err = target->error;
        return false;
    }
    target->error.clear();
    {
        QJsonObject table = ReadJsonObject(Runtime().EnabledPath()).value(QStringLiteral("启用")).toObject();
        table.insert(id, true);
        WriteJsonObject(Runtime().EnabledPath(), QJsonObject{{QStringLiteral("启用"), table}});
    }
    PushSidebar();
    BootstrapSearchEvents();
    DispatchEvent(XJS_PLUGIN_EVT_PLUGINS, 0, nullptr);
    return true;
}

bool DetachReadOnlyBuiltinForReplace(const QString& id, QString* oldDataDir, QString* err) {
    if (oldDataDir) oldDataDir->clear();
    if (err) err->clear();
    QSharedPointer<PluginEntry> target;
    for (const auto& e : Runtime().Entries()) {
        if (e->id == id) { target = e; break; }
    }
    if (!target) {
        if (err) *err = QStringLiteral("插件不存在: %1").arg(id);
        return false;
    }
    if (oldDataDir) *oldDataDir = target->dataDir;

    /* 停用走正常路径会通知插件并卸载 DLL；只读目录不能移动，处理完只在运行时摘除条目。 */
    if (target->enabled || target->loaded) {
        QString stopErr;
        if (!PluginHost::Instance().SetEnabled(id, false, &stopErr)) {
            if (err) *err = stopErr;
            return false;
        }
    }
    if (target->retained || target->ctx || target->lib) {
        DataChangeHub::Instance().RemoveSubscriber(target->id);
        Runtime().ClosePanelsFor(target.data());
        if (target->fnOnHostGone && target->ctx) target->fnOnHostGone(target->ctx);
        if (target->fnShutdown && target->ctx) target->fnShutdown(target->ctx);
        VirtualMouse::Instance().ReleaseOwner(target->id);
        target->fnListPaint = nullptr;
        target->listPaintUser = nullptr;
        target->fnListInput = nullptr;
        target->listInputUser = nullptr;
        target->loaded = false;
        DataChangeHub::Instance().RemoveSubscriber(target->id);
        target->retained = false;
        if (target->lib) { target->lib->unload(); delete target->lib; target->lib = nullptr; }
        delete target->ctx;
        target->ctx = nullptr;
        target->enabled = false;
    }
    Runtime().RemoveEntry(target);
    return true;
}

bool UninstallPlugin(const QString& id, QString* movedTo, QString* err) {
    if (movedTo) movedTo->clear();
    QSharedPointer<PluginEntry> target;
    for (const auto& e : Runtime().Entries()) {
        if (e->id == id) { target = e; break; }
    }
    if (!target) {
        if (err) *err = QStringLiteral("插件不存在: %1").arg(id);
        return false;
    }
    const bool prevEnabled = target->enabled;

    /* 先走正常停用路径：插件自己收窗、Shutdown、QLibrary::unload。
       直接删目录会在 DLL 仍映射时失败，也会留下已禁用的僵尸侧栏/菜单项。 */
    if (target->enabled || target->loaded) {
        QString stopErr;
        if (!PluginHost::Instance().SetEnabled(id, false, &stopErr)) {
            if (err) *err = stopErr;
            return false;
        }
    }

    /* 热保留的插件（带原生面板、无 OnDisabled）在卸载时必须真正停机并卸载 DLL：
       否则目录仍被映射改名失败；条目摘掉后 ctx/lib 也再没人收尾。 */
    if (target->retained || target->ctx || target->lib) {
        DataChangeHub::Instance().RemoveSubscriber(target->id);
        Runtime().ClosePanelsFor(target.data());
        if (target->fnOnHostGone && target->ctx) target->fnOnHostGone(target->ctx);
        if (target->fnShutdown && target->ctx) target->fnShutdown(target->ctx);
        VirtualMouse::Instance().ReleaseOwner(target->id);
        target->fnListPaint = nullptr;
        target->listPaintUser = nullptr;
        target->fnListInput = nullptr;
        target->listInputUser = nullptr;
        target->loaded = false;
        DataChangeHub::Instance().RemoveSubscriber(target->id);
        target->retained = false;
        if (target->lib) { target->lib->unload(); delete target->lib; target->lib = nullptr; }
        delete target->ctx;
        target->ctx = nullptr;
        target->enabled = false;
    }

    /* 同卷改名到 plugins/.trash：DLL 句柄释放后仍可能被其它进程短暂占用，
       直接递归删除会半途失败；待删区不参与扫描（无 manifest 的子目录会被跳过）。 */
    /* .trash 落在插件自身所在的插件根下（保证同卷 rename 且目录可写） */
    const QString pluginsRoot = QFileInfo(target->dir).path();
    const QString trashRoot = XjsPathJoin(pluginsRoot, QStringLiteral(".trash"));
    QDir().mkpath(trashRoot);
    const QString destBase = XjsPathJoin(trashRoot, target->id);
    QString dest = destBase;
    for (int n = 1; QFileInfo::exists(dest); ++n)
        dest = destBase + QLatin1Char('_') + QString::number(n);

    if (!QDir().rename(target->dir, dest)) {
        /* 目录没挪走 = 卸载没发生。回滚启用态，别让用户看到“卸载失败”却已被静默禁用。 */
        if (prevEnabled) {
            QString rollbackErr;
            PluginHost::Instance().SetEnabled(id, true, &rollbackErr);
        }
        if (err) *err = QStringLiteral("插件目录移动失败（文件被其它程序占用？）");
        PluginHost::Instance().PushSidebar();
        PluginHost::Instance().DispatchEvent(XJS_PLUGIN_EVT_PLUGINS, 0, nullptr);
        return false;
    }
    if (movedTo) *movedTo = dest;

    /* 只关闭本插件占用的面板；别的插件仍可能在别的窗口接管预览 */
    Runtime().ClosePanelsFor(target.data());
    Runtime().RemoveEntry(target);

    QJsonObject table = ReadJsonObject(Runtime().EnabledPath()).value(QStringLiteral("启用")).toObject();
    table.remove(id);
    WriteJsonObject(Runtime().EnabledPath(), QJsonObject{{QStringLiteral("启用"), table}});

    PluginHost::Instance().PushSidebar();
    PluginHost::Instance().DispatchEvent(XJS_PLUGIN_EVT_PLUGINS, 0, nullptr);
    return true;
}

bool PluginHost::Uninstall(const QString& id, QString* err) {
    return UninstallPlugin(id, nullptr, err);
}

} // namespace xjs
