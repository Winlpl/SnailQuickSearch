/*
 * xjs_plugin_api_window.cpp — 宿主 API 表：窗口 / 选择 / 截图 / 插件自建窗口
 *
 * 只做“按令牌读写窗口状态、操作插件自建窗口”的协议转发；布局/绘制/命中都在
 * QtPluginWindowPort 与目标插件自身，本文件不持有任何宿主窗口指针。
 */
#include "xjs_plugin_runtime.h"
#include "xjs_plugin_window.h"
#include "xjs_plugin_window_port.h"
#include "xjs_menu.h"
#include "xjs_virtual_mouse.h"
#include "../插件/公共/xjs_result_tree.h"
#include "../核心/xjs_path.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QWidget>

#include "xunjieso.h"

namespace xjs {
namespace {

int ApiWindowsEnum(XjsPluginCtx*, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port()) return XJS_PLUGIN_ERR_STATE;
    QJsonArray a;
    for (const PluginWindowInfo& w : Port()->Windows()) {
        QJsonObject o;
        o.insert(QStringLiteral("令牌"), qlonglong(w.token));
        o.insert(QStringLiteral("名称"), w.name);
        o.insert(QStringLiteral("主窗"), w.profileId == QLatin1String("main"));
        o.insert(QStringLiteral("档案槽"), w.profileSlot);
        a.append(o);
    }
    return BufOut(buf, cap, JsonBytes(a));
}

int ApiWindowState(XjsPluginCtx*, XjsWindowToken window, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    return BufOut(buf, cap, JsonBytes(Port()->StateJson(window)));
}

int ApiWindowCmd(XjsPluginCtx*, XjsWindowToken window, const char* cmdUtf8) {
    if (!IsUiThread()) return kUiThreadError;
    if (!cmdUtf8 || !Port()) return XJS_PLUGIN_ERR_ARG;
    return Port()->WindowCommand(window, Utf8(cmdUtf8));
}

int ApiWindowCreate(XjsPluginCtx*, XjsWindowToken inheritFrom, const char* profileNameUtf8,
                    XjsWindowToken* tokenOut) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port()) return XJS_PLUGIN_ERR_STATE;
    const XjsWindowToken token = Port()->CreateWindowForPlugin(inheritFrom, Utf8(profileNameUtf8));
    if (!token) return XJS_PLUGIN_ERR_FAIL;
    if (tokenOut) *tokenOut = token;
    return XJS_PLUGIN_OK;
}

int ApiWindowEnsure(XjsPluginCtx*, XjsWindowToken inheritFrom, const char* profileNameUtf8,
                    XjsWindowToken* tokenOut) {
    if (!profileNameUtf8 || !*profileNameUtf8) return XJS_PLUGIN_ERR_ARG;
    return ApiWindowCreate(nullptr, inheritFrom, profileNameUtf8, tokenOut);
}

int ApiWindowMove(XjsPluginCtx*, XjsWindowToken window, int x, int y, int w, int h) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    Port()->MoveWindow(window, x, y, w, h);
    return XJS_PLUGIN_OK;
}
int ApiWindowSelection(XjsPluginCtx*, XjsWindowToken window, int maxIds, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    return BufOut(buf, cap, JsonBytes(Port()->SelectionJson(window, maxIds)));
}

xjs_result* ApiWindowResult(XjsPluginCtx*, XjsWindowToken window) {
    if (!IsUiThread()) return nullptr;
    if (!Port() || !Port()->HasWindow(window)) return nullptr;
    return static_cast<xjs_result*>(Port()->ResultHandle(window));
}

/* result.dirTree: 当前结果集的目录层级树全量聚合。实现与公共头 插件/公共/xjs_result_tree.h
   共用同一份算法; 不碰窗口/UI, 工作线程可直接调 (不套 UI 线程闸)。 */
struct DirTreeProgressCtx {
    const XjsDirTreeReq* req = nullptr;
};

int DirTreeProgressBridge(void* user, long long done, long long total) {
    const auto* ctx = static_cast<const DirTreeProgressCtx*>(user);
    if (!ctx || !ctx->req || !ctx->req->progress) return 0;
    return ctx->req->progress(ctx->req->progressUser, done, total);
}

QJsonObject DirTreeNodeJson(const xjs_plugin::ResultDirTreeNode& n) {
    QJsonObject o;
    if (n.isFile) {
        o.insert(QStringLiteral("kind"), QStringLiteral("file"));
        o.insert(QStringLiteral("id"), static_cast<qint64>(n.fileId));
        o.insert(QStringLiteral("name"), QString::fromUtf8(n.name.data(), int(n.name.size())));
        o.insert(QStringLiteral("size"), static_cast<qint64>(n.size));
        o.insert(QStringLiteral("mtime"), static_cast<qint64>(n.mtime));
        return o;
    }
    o.insert(QStringLiteral("kind"), QStringLiteral("dir"));
    o.insert(QStringLiteral("name"), QString::fromUtf8(n.name.data(), int(n.name.size())));
    o.insert(QStringLiteral("folder"), QString::fromUtf8(n.folder.data(), int(n.folder.size())));
    o.insert(QStringLiteral("size"), static_cast<qint64>(n.size));
    o.insert(QStringLiteral("count"), static_cast<qint64>(n.count));
    o.insert(QStringLiteral("restSize"), static_cast<qint64>(n.restSize));
    o.insert(QStringLiteral("restCount"), static_cast<qint64>(n.restCount));
    QJsonArray kids;
    for (const auto& child : n.children) kids.append(DirTreeNodeJson(child));
    o.insert(QStringLiteral("children"), kids);
    return o;
}

int ApiResultDirTree(XjsPluginCtx*, const XjsDirTreeReq* req, char* buf, int cap) {
    if (!req || req->structSize < offsetof(XjsDirTreeReq, flags) + sizeof(int))
        return XJS_PLUGIN_ERR_ARG;
    if (!req->result) return XJS_PLUGIN_ERR_ARG;
    xjs_engine* eng = req->engine ? req->engine : xjs_GetDefaultEngine();
    if (!eng || !xjs_result_IsEffective(req->result)) return XJS_PLUGIN_ERR_STATE;

    xjs_plugin::ResultDirTreeOptions opts;
    opts.maxNodes = req->maxNodes;
    opts.maxChildren = req->maxChildren;
    opts.maxDepth = req->maxDepth;
    opts.fullFileLimit = req->fullFileLimit == 0 ? 400
                         : (req->fullFileLimit < 0 ? 0 : req->fullFileLimit);
    opts.total = req->total;

    DirTreeProgressCtx progressCtx{req};
    xjs_plugin::ResultDirTreeProgress progressFn = nullptr;
    /* 先确认 structSize 覆盖到 progress/progressUser 再读这两个字段，避免旧版小结构越界读。 */
    if (req->structSize >= offsetof(XjsDirTreeReq, progressUser) + sizeof(void*) &&
        req->progress) {
        progressFn = &DirTreeProgressBridge;
    }
    xjs_plugin::ResultDirTree tree;
    int status = 0;
    if (!xjs_plugin::BuildResultDirTree(eng, req->result, opts, &tree,
                                        progressFn, progressFn ? &progressCtx : nullptr,
                                        &status)) {
        if (status == xjs_plugin::XJS_DIR_TREE_CANCELED) return XJS_PLUGIN_ERR_STATE;
        if (status == xjs_plugin::XJS_DIR_TREE_NO_ENGINE) return XJS_PLUGIN_ERR_STATE;
        if (status == xjs_plugin::XJS_DIR_TREE_INVALID) return XJS_PLUGIN_ERR_ARG;
        return XJS_PLUGIN_ERR_FAIL;
    }
    QJsonObject out;
    out.insert(QStringLiteral("total"), static_cast<qint64>(tree.total));
    out.insert(QStringLiteral("files"), static_cast<qint64>(tree.files));
    out.insert(QStringLiteral("sum"), static_cast<qint64>(tree.sum));
    out.insert(QStringLiteral("dirs"), static_cast<qint64>(tree.dirs));
    out.insert(QStringLiteral("tree"), DirTreeNodeJson(tree.root));
    return BufOut(buf, cap, JsonBytes(out));
}

/* result.dirChildren: 把目录树里折叠的 "其余" 展开为真实直属子项列表。
   与 result.dirTree 共用公共头同一份数据源; 任意线程可调 (不套 UI 线程闸)。 */
struct DirChildrenProgressCtx {
    const XjsDirChildrenReq* req = nullptr;
};

int DirChildrenProgressBridge(void* user, long long done, long long total) {
    const auto* ctx = static_cast<const DirChildrenProgressCtx*>(user);
    if (!ctx || !ctx->req || !ctx->req->progress) return 0;
    return ctx->req->progress(ctx->req->progressUser, done, total);
}

int ApiResultDirChildren(XjsPluginCtx*, const XjsDirChildrenReq* req, char* buf, int cap) {
    if (!req || req->structSize < offsetof(XjsDirChildrenReq, flags) + sizeof(int))
        return XJS_PLUGIN_ERR_ARG;
    if (!req->result) return XJS_PLUGIN_ERR_ARG;
    xjs_engine* eng = req->engine ? req->engine : xjs_GetDefaultEngine();
    if (!eng || !xjs_result_IsEffective(req->result)) return XJS_PLUGIN_ERR_STATE;

    xjs_plugin::ResultDirChildrenOptions opts;
    if (req->structSize >= offsetof(XjsDirChildrenReq, folder) + sizeof(const char*) && req->folder)
        opts.folder = req->folder;
    opts.offset = req->offset;
    opts.limit = req->limit;
    opts.total = req->total;

    DirChildrenProgressCtx progressCtx{req};
    xjs_plugin::ResultDirTreeProgress progressFn = nullptr;
    if (req->structSize >= offsetof(XjsDirChildrenReq, progressUser) + sizeof(void*) &&
        req->progress) {
        progressFn = &DirChildrenProgressBridge;
    }
    xjs_plugin::ResultDirChildren children;
    int status = 0;
    if (!xjs_plugin::BuildResultDirChildren(eng, req->result, opts, &children,
                                            progressFn, progressFn ? &progressCtx : nullptr,
                                            &status)) {
        if (status == xjs_plugin::XJS_DIR_TREE_CANCELED) return XJS_PLUGIN_ERR_STATE;
        if (status == xjs_plugin::XJS_DIR_TREE_NO_ENGINE) return XJS_PLUGIN_ERR_STATE;
        if (status == xjs_plugin::XJS_DIR_TREE_INVALID) return XJS_PLUGIN_ERR_ARG;
        return XJS_PLUGIN_ERR_FAIL;
    }
    QJsonArray items;
    for (const auto& c : children.items) {
        QJsonObject o;
        if (c.isFile) {
            o.insert(QStringLiteral("kind"), QStringLiteral("file"));
            o.insert(QStringLiteral("id"), static_cast<qint64>(c.fileId));
            o.insert(QStringLiteral("name"), QString::fromUtf8(c.name.data(), int(c.name.size())));
            o.insert(QStringLiteral("size"), static_cast<qint64>(c.size));
            o.insert(QStringLiteral("mtime"), static_cast<qint64>(c.mtime));
        } else {
            o.insert(QStringLiteral("kind"), QStringLiteral("dir"));
            o.insert(QStringLiteral("name"), QString::fromUtf8(c.name.data(), int(c.name.size())));
            o.insert(QStringLiteral("folder"), QString::fromUtf8(c.folder.data(), int(c.folder.size())));
            o.insert(QStringLiteral("size"), static_cast<qint64>(c.size));
            o.insert(QStringLiteral("count"), static_cast<qint64>(c.count));
        }
        items.append(o);
    }
    QJsonObject out;
    out.insert(QStringLiteral("total"), static_cast<qint64>(children.total));
    out.insert(QStringLiteral("files"), static_cast<qint64>(children.files));
    out.insert(QStringLiteral("sum"), static_cast<qint64>(children.sum));
    out.insert(QStringLiteral("count"), static_cast<qint64>(children.count));
    out.insert(QStringLiteral("dirs"), static_cast<qint64>(children.dirs));
    out.insert(QStringLiteral("offset"), children.offset);
    out.insert(QStringLiteral("hasMore"), children.hasMore);
    out.insert(QStringLiteral("items"), items);
    return BufOut(buf, cap, JsonBytes(out));
}

unsigned long ApiDragPaths(XjsPluginCtx*, const wchar_t* const** paths, unsigned long* count) {
    static std::vector<std::wstring> keep;
    static std::vector<const wchar_t*> ro;
    keep.clear();
    ro.clear();
    unsigned long endTick = 0;
    if (Port() && HasMainWindow()) {
        for (const QString& p : Port()->LastDragPaths(Runtime().MainToken()))
            keep.push_back(p.toStdWString());
        endTick = Port()->LastDragEndTick(Runtime().MainToken());
    }
    for (const std::wstring& p : keep) ro.push_back(p.c_str());
    if (paths) *paths = ro.empty() ? nullptr : ro.data();
    if (count) *count = (unsigned long)ro.size();
    return endTick;
}
int ApiWindowCapture(XjsPluginCtx*, XjsWindowToken window, int* wOut, int* hOut,
                     char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    const QByteArray png = Port()->CapturePng(window, wOut, hOut);
    if (png.isEmpty()) return XJS_PLUGIN_ERR_STATE;
    return BufOut(buf, cap, png);
}

int ApiWindowSelect(XjsPluginCtx*, XjsWindowToken window, const XjsSelectReq* req,
                    char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    if (!req || req->structSize < offsetof(XjsSelectReq, flags) + sizeof(int))
        return XJS_PLUGIN_ERR_ARG;
    QJsonObject out;
    const int rc = Port()->Select(window, *req, &out);
    if (rc != XJS_PLUGIN_OK) return rc;
    return BufOut(buf, cap, JsonBytes(out));
}
int ApiWindowFileMenu(XjsPluginCtx*, XjsWindowToken window, const XjsFileMenuReq* req,
                      char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    if (!req || req->structSize < sizeof(XjsFileMenuReq)) return XJS_PLUGIN_ERR_ARG;
    QJsonObject out;
    const int rc = Port()->FileMenu(window, *req, &out);
    if (rc != XJS_PLUGIN_OK) return rc;
    return BufOut(buf, cap, JsonBytes(out));
}
int ApiSettingsWindow(XjsPluginCtx*, const char* opUtf8, const char* pageUtf8, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!opUtf8 || !*opUtf8) return XJS_PLUGIN_ERR_ARG;
    if (!Port() || !HasMainWindow()) return XJS_PLUGIN_ERR_NOTFOUND;
    QByteArray out;
    const int rc = Port()->SettingsWindowOp(Runtime().MainToken(), Utf8(opUtf8), Utf8(pageUtf8), &out);
    if (rc != XJS_PLUGIN_OK) return rc;
    return out.isEmpty() ? XJS_PLUGIN_OK : BufOut(buf, cap, out);
}

int ApiSettingsCapture(XjsPluginCtx*, int* wOut, int* hOut, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !HasMainWindow()) return XJS_PLUGIN_ERR_NOTFOUND;
    const QByteArray png = Port()->CaptureSettingsPng(Runtime().MainToken(), wOut, hOut);
    if (png.isEmpty()) return XJS_PLUGIN_ERR_NOTFOUND;
    return BufOut(buf, cap, png);
}

int ApiWindowSnippet(XjsPluginCtx*, XjsWindowToken window, int fileId, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    if (fileId < 0) return XJS_PLUGIN_ERR_ARG;
    const QJsonObject o = Port()->SnippetJson(window, fileId);
    return BufOut(buf, cap, o.isEmpty() ? QByteArray("{}") : JsonBytes(o));
}
int ApiMarketWindow(XjsPluginCtx*, const char* opUtf8, const char* idUtf8, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !HasMainWindow()) return XJS_PLUGIN_ERR_NOTFOUND;
    QByteArray out;
    const int rc = Port()->MarketWindowOp(Runtime().MainToken(), Utf8(opUtf8), Utf8(idUtf8), &out);
    if (rc != XJS_PLUGIN_OK) return rc;
    return out.isEmpty() ? XJS_PLUGIN_OK : BufOut(buf, cap, out);
}

int ApiMarketCapture(XjsPluginCtx*, int* wOut, int* hOut, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port()) return XJS_PLUGIN_ERR_STATE;
    const QByteArray png = Port()->CaptureMarketPng(wOut, hOut);
    if (png.isEmpty()) return XJS_PLUGIN_ERR_NOTFOUND;
    return BufOut(buf, cap, png);
}
int ApiWindowLayout(XjsPluginCtx*, XjsWindowToken window, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    return BufOut(buf, cap, JsonBytes(Port()->LayoutJson(window)));
}

int ApiWindowInput(XjsPluginCtx*, XjsWindowToken window, const char* reqJsonUtf8, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(reqJsonUtf8 ? reqJsonUtf8 : ""), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        BufOut(buf, cap, QStringLiteral("window.input 参数必须是 JSON 对象"));
        return XJS_PLUGIN_ERR_ARG;
    }
    QString err;
    const int rc = Port()->UiProbe(window, doc.object(), &err);
    if (rc != XJS_PLUGIN_OK) {
        BufOut(buf, cap, err.isEmpty() ? QStringLiteral("window.input 失败") : err);
        return rc;
    }
    QJsonObject o;
    o.insert(QStringLiteral("ok"), true);
    o.insert(QStringLiteral("op"), doc.object().value(QStringLiteral("op")).toString());
    return BufOut(buf, cap, JsonBytes(o));
}

/* ui.menu: 全局活动菜单探针/操作。只做协议解析与转发，菜单语义在 XjsMenu::ActiveOperate。 */
int ApiUiMenu(XjsPluginCtx*, const char* reqJsonUtf8, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(reqJsonUtf8 ? reqJsonUtf8 : ""), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        BufOut(buf, cap, QStringLiteral("ui.menu 参数必须是 JSON 对象"));
        return XJS_PLUGIN_ERR_ARG;
    }
    const QJsonObject out = XjsMenu::ActiveOperate(doc.object());
    return BufOut(buf, cap, JsonBytes(out));
}

/* ui.virtualMouse: 宿主通用虚拟鼠标覆盖窗。坐标缺省全局屏幕逻辑像素；
   space=client|window 时先按目标搜索窗的客户区屏幕原点 / 物理窗口坐标换算成全局逻辑像素，
   state/snapshot 任意线程可读（快照互斥），其余动作只有 UI 线程可做。 */
int ApiUiVirtualMouse(XjsPluginCtx* ctx, const char* reqJsonUtf8, char* buf, int cap) {
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(reqJsonUtf8 ? reqJsonUtf8 : ""), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        BufOut(buf, cap, QStringLiteral("ui.virtualMouse 参数必须是 JSON 对象"));
        return XJS_PLUGIN_ERR_ARG;
    }
    QJsonObject req = doc.object();
    QString op = req.value(QStringLiteral("op")).toString().trimmed().toLower();
    if (op.isEmpty()) op = req.value(QStringLiteral("操作")).toString().trimmed().toLower();
    const bool readOnly = (op == QLatin1String("state") || op == QLatin1String("snapshot") ||
                           op == QLatin1String("get") || op == QLatin1String("query") ||
                           op == QStringLiteral("状态") || op == QStringLiteral("查询") ||
                           op == QStringLiteral("查") || op == QStringLiteral("快照"));
    if (!readOnly && !IsUiThread()) return kUiThreadError;

    QString space = req.value(QStringLiteral("space")).toString().trimmed().toLower();
    if (space == QStringLiteral("屏幕")) space = QStringLiteral("screen");
    else if (space == QStringLiteral("客户区")) space = QStringLiteral("client");
    else if (space == QStringLiteral("窗口")) space = QStringLiteral("window");
    if (!space.isEmpty() && space != QLatin1String("screen") &&
        space != QLatin1String("client") && space != QLatin1String("window")) {
        BufOut(buf, cap, QStringLiteral("ui.virtualMouse 的 space 只支持 screen/client/window"));
        return XJS_PLUGIN_ERR_ARG;
    }
    if (!readOnly && IsUiThread() && (space == QLatin1String("client") || space == QLatin1String("window"))) {
        if (!Port()) return XJS_PLUGIN_ERR_STATE;
        const XjsWindowToken tok = static_cast<XjsWindowToken>(
            qint64(req.value(QStringLiteral("window")).toDouble(0.0)));
        if (!Port()->HasWindow(tok)) {
            BufOut(buf, cap, QStringLiteral("虚拟鼠标坐标换算：窗口令牌不存在或窗口已关闭"));
            return XJS_PLUGIN_ERR_NOTFOUND;
        }
        const QJsonObject st = Port()->StateJson(tok);
        const QJsonArray cg = st.value(QStringLiteral("客户区屏幕")).toArray();
        if (cg.size() < 2) return XJS_PLUGIN_ERR_STATE;
        const double ox = cg.at(0).toDouble();
        const double oy = cg.at(1).toDouble();
        double dpr = st.value(QStringLiteral("缩放比例")).toDouble(1.0);
        if (dpr < 0.05) dpr = 1.0;
        const bool windowSpace = (space == QLatin1String("window"));
        auto convert = [&](const char* key, double origin) {
            const QString k = QLatin1String(key);
            const QJsonValue v = req.value(k);
            if (!v.isDouble()) return;
            const double n = v.toDouble();
            req.insert(k, (windowSpace ? n / dpr : n) + origin);
        };
        convert("x", ox);
        convert("from_x", ox);
        convert("y", oy);
        convert("from_y", oy);
        req.insert(QStringLiteral("space"), QStringLiteral("screen"));
    }

    QString ownerId;
    if (const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx)) ownerId = pin->id;
    const QJsonObject out = VirtualMouse::Instance().HandleApi(req, ownerId, IsUiThread());
    return BufOut(buf, cap, JsonBytes(out));
}

/* 插件窗口控制: 宿主只认 token/找插件 id/转发 JSON；抓帧、送事件、关窗由目标插件
   自己的 XjsPlugin_OnPluginMessage 执行。宿主不再 grab/sendEvent 目标 QWidget。 */
PluginEntry* PluginEntryById(const QString& id)
{
    for (const auto& p : Runtime().Entries()) {
        if (p->id == id) return p.data();
    }
    return nullptr;
}

int RoutePluginWindowControl(const QString& token, const QJsonObject& req, char* buf, int cap)
{
    QWidget* w = XjsPluginWindowBridge::Find(token);
    if (!w) return XJS_PLUGIN_ERR_NOTFOUND;
    const QString pluginId = w->property("xjsPluginId").toString();
    PluginEntry* target = PluginEntryById(pluginId);
    if (!target || !target->loaded || !target->enabled || !target->fnOnPluginMessage)
        return XJS_PLUGIN_ERR_STATE;
    QJsonObject msg = req;
    msg.insert(QStringLiteral("xjs.window"), true);
    msg.insert(QStringLiteral("token"), token);
    return target->fnOnPluginMessage(target->ctx, "exe", JsonBytes(msg), buf, cap);
}

/* ---------------- 插件自建窗口（MCP 观测/注入） ---------------- */
int ApiPluginWindows(XjsPluginCtx*, const char* reqJsonUtf8, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    bool visibleOnly = false;
    if (reqJsonUtf8 && *reqJsonUtf8) {
        const QJsonObject req = QJsonDocument::fromJson(Utf8(reqJsonUtf8).toUtf8()).object();
        visibleOnly = req.value(QStringLiteral("仅可见")).toBool(false) ||
                      req.value(QStringLiteral("visible")).toBool(false);
    }
    QJsonObject o;
    o.insert(QStringLiteral("windows"), XjsPluginWindowBridge::ListJson(visibleOnly));
    return BufOut(buf, cap, JsonBytes(o));
}

int ApiPluginWindowCapture(XjsPluginCtx*, const char* tokenUtf8, int* wOut, int* hOut,
                           char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!tokenUtf8 || !*tokenUtf8) return XJS_PLUGIN_ERR_ARG;
    const QString token = Utf8(tokenUtf8);
    QJsonObject req;
    req.insert(QStringLiteral("op"), QStringLiteral("capture"));
    const int need = RoutePluginWindowControl(token, req, nullptr, 0);
    if (need < 0) return need;
    QByteArray reply(need + 1, 0);
    const int got = RoutePluginWindowControl(token, req, reply.data(), reply.size());
    if (got < 0) return got;
    const QJsonObject o = QJsonDocument::fromJson(QByteArray(reply.constData(), got)).object();
    const QByteArray png = QByteArray::fromBase64(
        o.value(QStringLiteral("png_base64")).toString().toUtf8());
    if (png.isEmpty()) return XJS_PLUGIN_ERR_FAIL;
    if (wOut) *wOut = o.value(QStringLiteral("宽")).toInt();
    if (hOut) *hOut = o.value(QStringLiteral("高")).toInt();
    return BufOut(buf, cap, png);
}

/* pluginwindow.open: 按插件标识触发它的开窗命令（MCP 无需先算状态栏槽位再点）。
   命令缺省 open-app；命中后由插件自己的 OnCommand 打开窗口，与用户点状态栏同一条路。 */
int ApiPluginWindowOpen(XjsPluginCtx*, XjsWindowToken window, const char* reqJsonUtf8,
                        char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    QJsonObject req;
    if (reqJsonUtf8 && *reqJsonUtf8)
        req = QJsonDocument::fromJson(Utf8(reqJsonUtf8).toUtf8()).object();
    const QString id = req.value(QStringLiteral("插件标识")).toString(
        req.value(QStringLiteral("id")).toString());
    QString cmd = req.value(QStringLiteral("命令")).toString(
        req.value(QStringLiteral("cmd")).toString());
    const QString path = req.value(QStringLiteral("路径")).toString(
        req.value(QStringLiteral("path")).toString());
    QVector<int> ids;
    if (!path.isEmpty()) {
        if (cmd.isEmpty()) cmd = QStringLiteral("open-dir");
        xjs_engine* eng = xjs_GetDefaultEngine();
        int fid = eng ? xjs_db_GetFileIdByPathIgnoreCase(eng, path.toUtf8().constData()) : -1;
        if (eng && fid <= 0) {
            /* 跨平台客户端可能传另一端分隔符: 原样查不到再换成本机分隔符重试。
               POSIX 下 '\' 是合法文件名字符，不能整串替换（`a\b` 换成 `a/b` 会误命中
               另一个文件）；只做 Windows 的 '/'→'\' 归一，再按本机分隔符去掉尾部。 */
            QString alt = path;
#ifdef Q_OS_WIN
            alt.replace(QLatin1Char('/'), QLatin1Char('\\'));
            const int rootLen = 3;
#else
            const int rootLen = 1;
#endif
            while (alt.size() > rootLen && alt.back() == xjs::XjsPathSeparator)
                alt.chop(1);
            fid = xjs_db_GetFileIdByPathIgnoreCase(eng, alt.toUtf8().constData());
        }
        if (fid > 0) ids.push_back(fid);
    }
    if (cmd.isEmpty()) cmd = QStringLiteral("open-app");
    QJsonObject o;
    o.insert(QStringLiteral("标识"), id);
    o.insert(QStringLiteral("命令"), cmd);
    if (!path.isEmpty()) {
        o.insert(QStringLiteral("路径"), path);
        o.insert(QStringLiteral("文件ID"), ids.isEmpty() ? 0 : ids.first());
    }
    if (id.isEmpty()) {
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("说明"), QStringLiteral("要 插件标识"));
        return BufOut(buf, cap, JsonBytes(o));
    }
    /* SDK 口径: 令牌 0 = 主窗。PluginHost::Command 只认非 0 令牌, 这里先归一到真实令牌,
       否则 MCP 不带窗口调过来会被 Command 的 `!w` 挡成"插件没有该命令"。 */
    const XjsWindowToken win = window ? window : Runtime().MainToken();
    const bool ok = PluginHost::Instance().Command(id, cmd, win, ids);
    o.insert(QStringLiteral("ok"), ok);
    bool opened = false;
    QString openedToken;
    if (ok) {
        const QJsonArray wins = XjsPluginWindowBridge::ListJson(false);
        for (const QJsonValue& v : wins) {
            const QJsonObject wo = v.toObject();
            if (wo.value(QStringLiteral("plugin")).toString() == id) {
                opened = true;
                openedToken = wo.value(QStringLiteral("token")).toString();
                break;
            }
        }
    }
    /* 传了路径却没在索引里解析出 fileId: 插件 OnCommand 拿不到文件上下文会直接返回,
       视图不会切 —— 窗口早已开着时不能跟着回 ok:true（看着成功其实什么都没发生）。 */
    const bool pathMissed = !path.isEmpty() && ids.isEmpty();
    o.insert(QStringLiteral("窗口已开"), opened);
    if (!openedToken.isEmpty()) o.insert(QStringLiteral("令牌"), openedToken);
    if (!ok) {
        o.insert(QStringLiteral("说明"), QStringLiteral("插件未启用/未加载或没有该命令"));
    } else if (pathMissed) {
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("说明"),
                 opened ? QStringLiteral("路径不在索引内，视图保持原样；可只传插件标识开默认视图")
                        : QStringLiteral("路径不在索引内，插件没有打开窗口；可只传插件标识开默认视图"));
    } else if (!opened) {
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("说明"), QStringLiteral("插件没有打开窗口"));
    }
    return BufOut(buf, cap, JsonBytes(o));
}

/* 通用关窗: 按 token 找到插件后，把 close 交给插件自己的收信口；
   插件基类 closeEvent 仍负责 WM_DESTROY 清理。宿主不再直接 w->close()。 */
int ApiPluginWindowClose(XjsPluginCtx*, const char* tokenUtf8, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    const QString token = Utf8(tokenUtf8).trimmed();
    if (token.isEmpty()) {
        QJsonObject o;
        o.insert(QStringLiteral("token"), token);
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("说明"), QStringLiteral("要 令牌"));
        return BufOut(buf, cap, JsonBytes(o));
    }
    QJsonObject req;
    req.insert(QStringLiteral("op"), QStringLiteral("close"));
    const int need = RoutePluginWindowControl(token, req, nullptr, 0);
    if (need < 0) {
        QJsonObject o;
        o.insert(QStringLiteral("token"), token);
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("说明"), need == XJS_PLUGIN_ERR_NOTFOUND
            ? QStringLiteral("插件窗口不存在或已关闭")
            : QStringLiteral("插件没有窗口控制收信口"));
        return BufOut(buf, cap, JsonBytes(o));
    }
    QByteArray reply(need + 1, 0);
    const int got = RoutePluginWindowControl(token, req, reply.data(), reply.size());
    if (got < 0) return got;
    return BufOut(buf, cap, QByteArray(reply.constData(), got));
}

int ApiPluginWindowInput(XjsPluginCtx*, const char* reqJsonUtf8, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(reqJsonUtf8 ? reqJsonUtf8 : ""), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        BufOut(buf, cap, QStringLiteral("pluginwindow.input 参数必须是 JSON 对象"));
        return XJS_PLUGIN_ERR_ARG;
    }
    const QJsonObject req = doc.object();
    const QString token = req.value(QStringLiteral("token")).toString();
    if (token.isEmpty()) {
        BufOut(buf, cap, QStringLiteral("缺 token（先调 plugin_windows 列表取 token）"));
        return XJS_PLUGIN_ERR_ARG;
    }
    const int need = RoutePluginWindowControl(token, req, nullptr, 0);
    if (need < 0) {
        BufOut(buf, cap, need == XJS_PLUGIN_ERR_NOTFOUND
            ? QStringLiteral("插件窗口不存在或已关闭")
            : QStringLiteral("插件拒绝窗口事件或没有窗口控制收信口"));
        return need;
    }
    QByteArray reply(need + 1, 0);
    const int got = RoutePluginWindowControl(token, req, reply.data(), reply.size());
    if (got < 0) {
        BufOut(buf, cap, QStringLiteral("插件拒绝窗口事件"));
        return got;
    }
    return BufOut(buf, cap, QByteArray(reply.constData(), got));
}

int ApiClipboardFiles(XjsPluginCtx*, XjsWindowToken window, int cut, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    return BufOut(buf, cap, JsonBytes(Port()->CopySelection(window, cut != 0)));
}

const pluginapi::QueryBinding kWindowQueries[] = {
    {XJS_API_WINDOWS_ENUM, reinterpret_cast<void*>(&ApiWindowsEnum)},
    {XJS_API_WINDOW_STATE, reinterpret_cast<void*>(&ApiWindowState)},
    {XJS_API_WINDOW_CMD, reinterpret_cast<void*>(&ApiWindowCmd)},
    {XJS_API_WINDOW_CREATE, reinterpret_cast<void*>(&ApiWindowCreate)},
    {XJS_API_WINDOW_ENSURE, reinterpret_cast<void*>(&ApiWindowEnsure)},
    {XJS_API_WINDOW_MOVE, reinterpret_cast<void*>(&ApiWindowMove)},
    {XJS_API_WINDOW_SELECTION, reinterpret_cast<void*>(&ApiWindowSelection)},
    {XJS_API_WINDOW_RESULT, reinterpret_cast<void*>(&ApiWindowResult)},
    {XJS_API_RESULT_DIR_TREE, reinterpret_cast<void*>(&ApiResultDirTree)},
    {XJS_API_RESULT_DIR_CHILDREN, reinterpret_cast<void*>(&ApiResultDirChildren)},
    {XJS_API_DRAG_PATHS, reinterpret_cast<void*>(&ApiDragPaths)},
    {XJS_API_WINDOW_CAPTURE, reinterpret_cast<void*>(&ApiWindowCapture)},
    {XJS_API_WINDOW_SELECT, reinterpret_cast<void*>(&ApiWindowSelect)},
    {XJS_API_WINDOW_FILE_MENU, reinterpret_cast<void*>(&ApiWindowFileMenu)},
    {XJS_API_CLIPBOARD_FILES, reinterpret_cast<void*>(&ApiClipboardFiles)},
    {XJS_API_SETTINGS_WINDOW, reinterpret_cast<void*>(&ApiSettingsWindow)},
    {XJS_API_SETTINGS_CAPTURE, reinterpret_cast<void*>(&ApiSettingsCapture)},
    {XJS_API_WINDOW_SNIPPET, reinterpret_cast<void*>(&ApiWindowSnippet)},
    {XJS_API_MARKET_WINDOW, reinterpret_cast<void*>(&ApiMarketWindow)},
    {XJS_API_MARKET_CAPTURE, reinterpret_cast<void*>(&ApiMarketCapture)},
    {XJS_API_WINDOW_LAYOUT, reinterpret_cast<void*>(&ApiWindowLayout)},
    {XJS_API_WINDOW_INPUT, reinterpret_cast<void*>(&ApiWindowInput)},
    {XJS_API_UI_MENU, reinterpret_cast<void*>(&ApiUiMenu)},
    {XJS_API_UI_VIRTUAL_MOUSE, reinterpret_cast<void*>(&ApiUiVirtualMouse)},
    {XJS_API_PLUGIN_WINDOWS, reinterpret_cast<void*>(&ApiPluginWindows)},
    {XJS_API_PLUGIN_CAPTURE, reinterpret_cast<void*>(&ApiPluginWindowCapture)},
    {XJS_API_PLUGIN_INPUT, reinterpret_cast<void*>(&ApiPluginWindowInput)},
    {XJS_API_PLUGIN_OPEN, reinterpret_cast<void*>(&ApiPluginWindowOpen)},
    {XJS_API_PLUGIN_CLOSE, reinterpret_cast<void*>(&ApiPluginWindowClose)},
};

} // namespace

namespace pluginapi {

const QueryBinding* WindowQueries(int* count) {
    *count = int(sizeof(kWindowQueries) / sizeof(kWindowQueries[0]));
    return kWindowQueries;
}

} // namespace pluginapi
} // namespace xjs
