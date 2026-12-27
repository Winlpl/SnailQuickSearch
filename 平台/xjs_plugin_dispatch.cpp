/*
 * xjs_plugin_dispatch.cpp — 插件事件分发：命令 / 菜单 / 输入 / 预览 / 面板 / 订阅事件
 *
 * 边界：本文件不扫描清单、不加载 DLL、不写启用表；只把运行时里已经加载好的
 * 条目按 SDK 协议派发。面板与预览的世代/焦点/交付也收在这里，状态归 PluginRuntime。
 */
#include "xjs_plugin_runtime.h"
#include "xjs_plugin_window_port.h"

#include <QApplication>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>
#include <QPoint>
#include <QMetaObject>
#include <QRect>
#include <QStringList>

#include <cstring>

#include "xjs_app.h"
#include "xjs_config.h"
#include "xjs_i18n.h"

namespace xjs {
namespace {

/* 插件回调内再触发宿主动作的防重入闸。参照实现是线程 static；Qt 侧同样是
   每线程一份，但收在一个明确的结构里，不再散落 g_ 变量。 */
struct ThreadDepth {
    int event = 0;
    int panel = 0;
    int input = 0;
};
thread_local ThreadDepth t_depth;

/* 内置插件的侧栏分组标题/固定动作在宿主统一本地化：插件 SDK 没有文本翻译
   API，而这些 pluginId + key 是稳定标识；用户数据项（文件夹名、快捷条件名、
   保存的搜索名、卷名）一律不译。 */
QString BuiltinSidebarText(const QString& pluginId, const QString& key,
                           const QString& title) {
    struct Entry { const char* plugin; const char* key; const char* textKey; };
    static const Entry kGroups[] = {
        {"common-places", "places", "侧栏.常用位置"},
        {"quick-filters", "quick", "侧栏.快捷条件"},
        {"saved-searches", "saved", "侧栏.保存的搜索"},
        {"type-stats", "文件类型", "侧栏.文件类型"},
        {"volumes", "volumes", "侧栏.磁盘卷"},
    };
    for (const Entry& e : kGroups) {
        if (pluginId == QString::fromUtf8(e.plugin) && key == QString::fromUtf8(e.key)) {
            const QString textKey = QString::fromUtf8(e.textKey);
            const QString localized = Tr(textKey);
            return localized == textKey ? title : localized;   /* 旧语言包缺键时保留原文 */
        }
    }
    struct Item { const char* plugin; const char* key; const char* textKey; };
    static const Item kItems[] = {
        {"common-places", "cp:add", "侧栏.添加常用位置"},
        {"saved-searches", "ss:save", "侧栏.保存当前搜索"},
        {"type-stats", "ts:other", "侧栏.其他"},
    };
    for (const Item& e : kItems) {
        if (pluginId == QString::fromUtf8(e.plugin) && key == QString::fromUtf8(e.key)) {
            const QString textKey = QString::fromUtf8(e.textKey);
            const QString localized = Tr(textKey);
            return localized == textKey ? title : localized;
        }
    }
    return title;
}

void LocalizeBuiltinSidebarGroup(PluginSidebarGroup* g) {
    if (!g) return;
    g->title = BuiltinSidebarText(g->pluginId, g->key, g->title);
    for (PluginSidebarItem& item : g->items)
        item.title = BuiltinSidebarText(g->pluginId, item.key, item.title);
}

QString SidebarGroupPartKey(const PluginSidebarGroup& g, int indexWithinPlugin) {
    /* 与参照 XjsSideDefaultKeys 同口径：标识 → 标题 → "#组内序号"；无标题组没有折叠入口 */
    if (!g.key.isEmpty()) return g.key;
    if (!g.title.isEmpty()) return g.title;
    return QStringLiteral("#") + QString::number(indexWithinPlugin);
}

QVector<PluginSidebarGroup> BuildSidebarGroups() {
    QVector<PluginSidebarGroup> all;
    for (const auto& p : Runtime().Entries()) {
        if (!p->enabled || !p->loaded || !p->manifestOk) continue;
        if (!p->capabilities.contains(QJsonValue(QStringLiteral("sidebar")))) continue;
        const QJsonArray src = p->sidebarSet
            ? p->sidebar
            : p->manifest.value(QStringLiteral("侧栏")).toArray();
        QVector<PluginSidebarGroup> parsed;
        if (!ParseSidebarGroups(src, p->id, &parsed, p->dir)) continue;   /* 坏清单不拖垮别的插件 */
        for (int i = 0; i < parsed.size(); ++i) {
            LocalizeBuiltinSidebarGroup(&parsed[i]);
            parsed[i].prefKey = p->id + QChar(0x1f) + SidebarGroupPartKey(parsed[i], i);
            parsed[i].acceptsDrop = (p->fnOnDrop != nullptr);
            all.push_back(parsed[i]);
        }
    }

    /* 用户顺序表 ∩ 当前可见键（保持表内相对序）+ 表外键按默认序接后；
       同键重复的分组各占一个坑，用 used[] 做下标映射（参照 XjsSideDisplayMap）。 */
    const QStringList& order = App::Get().pluginSidebarOrder;
    QVector<PluginSidebarGroup> ordered;
    ordered.reserve(all.size());
    QVector<char> used(all.size(), 0);
    for (const QString& k : order) {
        for (int i = 0; i < all.size(); ++i) {
            if (!used[i] && all[i].prefKey == k) {
                used[i] = 1;
                ordered.push_back(all[i]);
                break;
            }
        }
    }
    for (int i = 0; i < all.size(); ++i)
        if (!used[i]) ordered.push_back(all[i]);

    const QStringList& folded = App::Get().pluginSidebarFolded;
    for (PluginSidebarGroup& g : ordered)
        g.folded = !g.title.isEmpty() && folded.contains(g.prefKey);
    return ordered;
}

} // namespace

QVector<PluginSidebarGroup> PluginHost::SidebarGroups() const {
    return BuildSidebarGroups();
}
QJsonArray PluginHost::BuildMenu(const QString& id, const QString& kind, XjsWindowToken w,
                                 const QVector<int>& fileIds, const QString& input) const {
    for (const auto& e : Runtime().Entries()) {
        if (e->id != id || !e->enabled || !e->loaded || !e->fnBuildMenu) continue;
        const QByteArray kindUtf8 = kind.toUtf8();
        const QByteArray inputUtf8 = input.toUtf8();
        const int* ids = fileIds.isEmpty() ? nullptr : fileIds.constData();
        const int count = fileIds.size();
        const XjsWindowToken token = w;
        const int need = e->fnBuildMenu(e->ctx, kindUtf8.constData(), token,
                                        ids, count, inputUtf8.constData(), nullptr, 0);
        if (need <= 0) return {};
        QByteArray buf(need + 1, '\0');
        const int got = e->fnBuildMenu(e->ctx, kindUtf8.constData(), token,
                                       ids, count, inputUtf8.constData(),
                                       buf.data(), buf.size());
        if (got < 0 || got > need) return {};
        return QJsonDocument::fromJson(QByteArray(buf.constData(), got)).array();
    }
    return {};
}

static QJsonArray ManifestMenusOf(const PluginEntry* e, const char* keyUtf8) {
    if (!e || !keyUtf8) return {};
    return e->manifest.value(QString::fromUtf8(keyUtf8)).toArray();
}

QJsonArray PluginHost::StaticMenus(const QString& id) const {
    for (const auto& e : Runtime().Entries()) {
        if (e->id == id && e->enabled && e->loaded && e->manifestOk)
            return ManifestMenusOf(e.get(), "菜单");
    }
    return {};
}

QJsonArray PluginHost::StaticSearchBoxMenus(const QString& id) const {
    for (const auto& e : Runtime().Entries()) {
        if (e->id == id && e->enabled && e->loaded && e->manifestOk)
            return ManifestMenusOf(e.get(), "搜索框菜单");
    }
    return {};
}
bool PluginHost::Command(const QString& pluginId, const QString& key, XjsWindowToken w,
                         const QVector<int>& fileIds, int kind) {
    if (!w || !IsUiThread()) return false;
    for (const auto& p : Runtime().Entries()) {
        if (p->id != pluginId || !p->enabled || !p->loaded) continue;
        if (!p->fnOnCommand) return false;
        const int* ids = fileIds.isEmpty() ? nullptr : fileIds.constData();
        p->fnOnCommand(p->ctx, key.toUtf8().constData(), w, ids, fileIds.size(), kind);
        return true;
    }
    return false;
}

bool PluginHost::ConfigCommand(const QString& id, const QString& key, QString* err) {
    if (!Command(id, key, Runtime().MainToken())) {
        if (err) *err = QStringLiteral("插件未运行或未接该动作");
        return false;
    }
    return true;
}

/* 清单「预览」：扩展名过滤，空表 = 不限制；命中才回调 OnPreview。 */
static bool PreviewExtOk(const PluginEntry& e, const QString& fileName) {
    const QJsonArray arr = e.manifest.value(QStringLiteral("预览")).toArray();
    if (arr.isEmpty()) return true;
    const QString ext = QFileInfo(fileName).suffix().toLower();
    if (ext.isEmpty()) return false;
    for (const QJsonValue& v : arr) {
        if (!v.isObject()) continue;
        const QJsonArray exts = v.toObject().value(QStringLiteral("扩展名")).toArray();
        for (const QJsonValue& x : exts) {
            const QString e2 = x.toString().trimmed().toLower();
            if (e2 == QLatin1String("*") || e2 == ext) return true;
        }
    }
    return false;
}


bool PluginHost::InputIntercept(const QString& text, XjsWindowToken w) {
    if (!IsUiThread() || t_depth.input > 0) return false;
    const QByteArray inputUtf8 = text.toUtf8();
    const XjsWindowToken token = w;
    for (const auto& e : Runtime().Entries()) {
        if (!e->enabled || !e->loaded || !e->fnOnInput) continue;
        if (!PluginHasCap(*e, "searchInputIntercept")) continue;
        ++t_depth.input;
        const int r = e->fnOnInput(e->ctx, token, inputUtf8.constData());
        --t_depth.input;
        if (r == 1) return true;
    }
    return false;
}

bool PluginHost::SearchMode(const QString& pluginId, const QString& modeId, XjsWindowToken w,
                            const QString& input) {
    if (!IsUiThread()) return false;
    for (const auto& e : Runtime().Entries()) {
        if (e->id != pluginId || !e->enabled || !e->loaded || !e->fnOnSearchMode) continue;
        if (!PluginHasCap(*e, "searchModes")) continue;
        return e->fnOnSearchMode(e->ctx, modeId.toUtf8().constData(), w,
                                 input.toUtf8().constData()) == 1;
    }
    return false;
}

bool PluginHost::TakeOpen(const QString& path, int fileId, XjsWindowToken w) {
    if (!IsUiThread()) return false;
    const QByteArray req = QJsonDocument(QJsonObject{
        {QStringLiteral("路径"), path},
        {QStringLiteral("FileId"), fileId}
    }).toJson(QJsonDocument::Compact);
    const XjsWindowToken token = w;
    for (const auto& e : Runtime().Entries()) {
        if (!e->enabled || !e->loaded || !e->fnOnOpenRequest) continue;
        if (e->fnOnOpenRequest(e->ctx, token, req.constData()) != 0) return true;
    }
    return false;
}

bool PluginHost::TagRequest(const QString& pluginId, const QString& reqJson, QString* out) const {
    if (!out || !IsUiThread()) return false;
    out->clear();
    for (const auto& e : Runtime().Entries()) {
        if (e->id != pluginId || !e->enabled || !e->loaded || !e->fnOnTagRequest) continue;
        if (!PluginHasCap(*e, "hostedSearch")) continue;
        const QByteArray req = reqJson.toUtf8();
        const int need = e->fnOnTagRequest(e->ctx, req.constData(), nullptr, 0);
        if (need <= 0 || need > 65536) return false;
        QByteArray buf(need + 1, '\0');
        const int got = e->fnOnTagRequest(e->ctx, req.constData(), buf.data(), buf.size());
        if (got <= 0) return false;
        *out = QString::fromUtf8(buf.constData(), qMin(got, need));
        return true;
    }
    return false;
}

void PluginHost::SidebarDrop(const QString& pluginId, const QString& target,
                             const QString& payloadJson, XjsWindowToken w) {
    if (!IsUiThread()) return;
    for (const auto& e : Runtime().Entries()) {
        if (e->id != pluginId || !e->enabled || !e->loaded || !e->fnOnDrop) continue;
        e->fnOnDrop(e->ctx, "sidebar", w, target.toUtf8().constData(),
                    payloadJson.toUtf8().constData());
        return;
    }
}

bool PluginHost::SidebarAcceptsDrop(const QString& pluginId) const {
    for (const auto& e : Runtime().Entries())
        if (e->id == pluginId && e->enabled && e->loaded && e->fnOnDrop) return true;
    return false;
}

bool PluginHost::PanelHasFocus(XjsWindowToken w) const {
    return Runtime().PanelHasFocus(w);
}

bool PluginHost::PanelEvent(XjsWindowToken w, int type, int x, int y,
                            int delta, unsigned flags, unsigned ch) {
    return Runtime().PanelEvent(w, type, x, y, delta, flags, ch);
}

bool PluginHost::ClosePanel(XjsWindowToken w) {
    if (!IsUiThread() || !w) return false;
    for (const auto& e : Runtime().Entries()) {
        if (!e || (!e->loaded && !e->retained)) continue;
        if (Runtime().PanelClose(e.get(), w) == XJS_PLUGIN_OK) return true;
    }
    return false;
}

bool PluginHost::PreviewTake(int fileId, int requestId, XjsWindowToken w) {
    if (!IsUiThread() || !Port() || !Port()->HasWindow(w) || fileId < 0) return false;
    QString name;
    if (!Port()->PreviewFileInfo(w, fileId, &name)) return false;
    for (const auto& e : Runtime().Entries()) {
        if (!e->enabled || !e->loaded || !e->fnOnPreview) continue;
        if (!PluginHasCap(*e, "preview")) continue;
        if (!PreviewExtOk(*e, name)) continue;
        /* 先把 requestId 绑到窗口/文件，插件在 OnPreview 里同步交付也不会丢帧；
           插件拒绝接管再撤掉这条会话。 */
        Runtime().BindPreviewSession(requestId, w, fileId);
        const int rc = e->fnOnPreview(e->ctx, requestId, w, fileId);
        if (rc == 1) return true;
        Runtime().RemovePreviewSession(requestId);
    }
    return false;
}

void PluginHost::PushSidebar() {
    if (!Port()) return;
    const QVector<PluginSidebarGroup> groups = BuildSidebarGroups();
    for (const PluginWindowInfo& info : Port()->Windows())
        Port()->SetSidebar(info.token, groups);
}

void PluginHost::BootstrapSearchEvents() {
    if (!Port()) return;
    for (const PluginWindowInfo& info : Port()->Windows()) {
        if (!info.token) continue;
        if (void* result = Port()->ResultHandle(info.token))
            DispatchEvent(XJS_PLUGIN_EVT_SEARCH_COMPLETE, info.token, result);
    }
}

void PluginHost::ToggleSidebarFold(const QString& prefKey) {
    if (prefKey.isEmpty()) return;
    bool found = false;
    for (const PluginSidebarGroup& g : BuildSidebarGroups()) {
        if (g.prefKey == prefKey && !g.title.isEmpty()) { found = true; break; }
    }
    if (!found) return;   /* 无标题组没有折叠入口 */
    QStringList& folded = App::Get().pluginSidebarFolded;
    if (folded.contains(prefKey)) folded.removeAll(prefKey);
    else folded.push_back(prefKey);
    SavePluginSidebarPrefs(App::Get().pluginSidebarOrder, folded);
    PushSidebar();
}

void PluginHost::MoveSidebarGroupTo(const QString& prefKey, int targetIndex) {
    if (prefKey.isEmpty()) return;
    QStringList keys;
    for (const PluginSidebarGroup& g : BuildSidebarGroups()) keys.push_back(g.prefKey);
    const int from = keys.indexOf(prefKey);
    if (from < 0) return;
    const int to = qBound(0, targetIndex, keys.size() - 1);
    if (from == to) return;
    keys.removeAt(from);
    keys.insert(to, prefKey);   /* 参照 XjsPluginOrderMove：目标 = 换位后的显示槽 */
    App::Get().pluginSidebarOrder = keys;
    SavePluginSidebarPrefs(keys, App::Get().pluginSidebarFolded);
    PushSidebar();
}

bool PluginHost::SidebarCommand(const QString& pluginId, const QString& key, XjsWindowToken w) {
    return Command(pluginId, key, w);
}

void PluginHost::DispatchEvent(int eventType, XjsWindowToken window, void* result) {
    if (!Started() || !IsUiThread()) return;
    if (t_depth.event > 0) return;   /* 插件回调内再触发 UI 动作不回灌事件，防重入 */
    ++t_depth.event;
    const XjsWindowToken token = window;
    for (const auto& e : Runtime().Entries()) {
        if (!e->enabled || !e->loaded || !e->fnOnEvent) continue;
        const unsigned int mask = e->subscribeMask.load(std::memory_order_relaxed);
        if ((mask & static_cast<unsigned int>(eventType)) == 0) continue;
        e->fnOnEvent(e->ctx, eventType, token, result);
    }
    --t_depth.event;
}

void PluginHost::DispatchEventToSubscribers(const QStringList& subscriberIds, int eventType,
                                            XjsWindowToken window, void* result) {
    if (!Started() || !IsUiThread() || subscriberIds.isEmpty()) return;
    if (t_depth.event > 0) return;
    ++t_depth.event;
    const XjsWindowToken token = window;
    for (const auto& e : Runtime().Entries()) {
        if (!e->enabled || !e->loaded || !e->fnOnEvent) continue;
        if (!subscriberIds.contains(e->id)) continue;
        const unsigned int mask = e->subscribeMask.load(std::memory_order_relaxed);
        if ((mask & static_cast<unsigned int>(eventType)) == 0) continue;
        e->fnOnEvent(e->ctx, eventType, token, result);
    }
    --t_depth.event;
}

void PluginHost::NotifySkinChanged(XjsWindowToken window) {
    DispatchEvent(XJS_PLUGIN_EVT_SKIN, window, nullptr);
}

/* ---------------- 面板接管（PluginRuntime 方法） ---------------- */

bool PluginRuntime::SendPanelEvent(PluginEntry* e, XjsWindowToken token, int type) {
    if (!e || !token || !Port() || !e->fnOnPanelEvent) return false;
    QMutexLocker lock(&m_panelMutex);
    auto it = m_panels.find(token);
    if (it == m_panels.end()) return false;
    PluginPanelState& st = it.value();
    if (type == XJS_PANEL_OPEN || type == XJS_PANEL_RESIZE) {
        const QRect px = Port()->PanelBodyPx(token);
        st.w = px.width();
        st.h = px.height();
        st.scale = float(Port()->DevicePixelRatio(token));
        ++st.serial;
    }
    XjsPanelEvent ev{};
    ev.structSize = sizeof(XjsPanelEvent);
    ev.type = type;
    ev.serial = st.serial;
    ev.w = st.w;
    ev.h = st.h;
    ev.scale = st.scale;
    ev.x = st.caret.x();
    ev.y = st.caret.y();
    if (type == XJS_PANEL_CLOSE) st.active = false;
    lock.unlock();
    ++t_depth.panel;
    e->fnOnPanelEvent(e->ctx, token, &ev);
    --t_depth.panel;
    return true;
}

int PluginRuntime::PanelOpen(PluginEntry* e, XjsWindowToken window) {
    if (!IsUiThread()) return kUiThreadError;
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (!e->capabilities.contains(QJsonValue(QStringLiteral("preview-panel"))) ||
        !e->fnOnPanelEvent) {
        return XJS_PLUGIN_ERR_PERM;
    }
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    if (t_depth.panel > 0) return XJS_PLUGIN_ERR_STATE;
    {
        QMutexLocker lock(&m_panelMutex);
        PluginPanelState& st = m_panels[window];
        if (st.active && st.owner && st.owner != e) return XJS_PLUGIN_ERR_STATE;
        st.owner = e;
        st.active = true;
        st.image = QImage();
        st.childRectAsked = false;
        st.caret = QPoint();
    }
    Port()->BeginPanel(window);
    e->panelSeen = true;
    SendPanelEvent(e, window, XJS_PANEL_OPEN);
    return XJS_PLUGIN_OK;
}

int PluginRuntime::PanelClose(PluginEntry* e, XjsWindowToken window) {
    if (!IsUiThread()) return kUiThreadError;
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    if (t_depth.panel > 0) return XJS_PLUGIN_ERR_STATE;
    {
        QMutexLocker lock(&m_panelMutex);
        auto it = m_panels.find(window);
        if (it == m_panels.end() || !it.value().active || it.value().owner != e)
            return XJS_PLUGIN_ERR_STATE;
    }
    SendPanelEvent(e, window, XJS_PANEL_CLOSE);
    {
        QMutexLocker lock(&m_panelMutex);
        m_panels.remove(window);
    }
    Port()->EndPanel(window);
    return XJS_PLUGIN_OK;
}

int PluginRuntime::ClosePanelsFor(PluginEntry* e) {
    if (!e || !IsUiThread()) return 0;
    QVector<XjsWindowToken> tokens;
    {
        QMutexLocker lock(&m_panelMutex);
        for (auto it = m_panels.begin(); it != m_panels.end(); ++it) {
            if (it.value().active && it.value().owner == e) tokens.push_back(it.key());
        }
    }
    /* 先逐个走正常 PanelClose：插件收到 CLOSE、宿主撤销接管，再允许卸载 DLL。
       关闭失败也把窗口条目从表里摘掉，避免留下指向即将释放 ctx 的 owner。 */
    for (XjsWindowToken token : tokens) {
        if (PanelClose(e, token) != XJS_PLUGIN_OK) {
            QMutexLocker lock(&m_panelMutex);
            auto it = m_panels.find(token);
            if (it != m_panels.end() && it.value().owner == e) m_panels.erase(it);
            if (Port() && Port()->HasWindow(token)) Port()->EndPanel(token);
        }
    }
    return tokens.size();
}

int PluginRuntime::PanelGetInfo(PluginEntry* e, XjsWindowToken window, long long* serial,
                                int* wOut, int* hOut, float* scaleOut) {
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    QMutexLocker lock(&m_panelMutex);
    auto it = m_panels.find(window);
    if (it == m_panels.end() || !it.value().active || it.value().owner != e)
        return XJS_PLUGIN_ERR_STATE;
    const PluginPanelState& st = it.value();
    if (serial) *serial = st.serial;
    if (wOut) *wOut = st.w;
    if (hOut) *hOut = st.h;
    if (scaleOut) *scaleOut = st.scale;
    return XJS_PLUGIN_OK;
}

int PluginRuntime::PanelDeliverBitmap(PluginEntry* e, XjsWindowToken window, long long serial,
                                      int w, int h, const void* bgra, int stride) {
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    if (w <= 0 || h <= 0 || !bgra || stride < w * 4) return XJS_PLUGIN_ERR_ARG;
    QImage img(w, h, QImage::Format_ARGB32_Premultiplied);
    if (img.isNull()) return XJS_PLUGIN_ERR_FAIL;
    const int rowBytes = w * 4;
    for (int y = 0; y < h; ++y) {
        memcpy(img.scanLine(y), static_cast<const uchar*>(bgra) + size_t(y) * size_t(stride),
               size_t(rowBytes));
    }
    {
        QMutexLocker lock(&m_panelMutex);
        auto it = m_panels.find(window);
        if (it == m_panels.end() || !it.value().active || it.value().owner != e ||
            it.value().serial != serial || it.value().w != w || it.value().h != h) {
            return XJS_PLUGIN_OK;   /* SDK 口径：世代/尺寸不符 = 静默丢弃 */
        }
        it.value().image = img;
    }
    if (IsUiThread()) {
        Port()->SetPanelImage(window, img);
    } else {
        QMetaObject::invokeMethod(qApp, [this, e, window, serial, w, h, img]() {
            {
                QMutexLocker lock(&m_panelMutex);
                auto it = m_panels.find(window);
                if (it == m_panels.end() || !it.value().active || it.value().owner != e ||
                    it.value().serial != serial || it.value().w != w || it.value().h != h) {
                    return;   /* 迟到帧：面板已关闭/换主/换代，丢弃 */
                }
            }
            if (Port() && Port()->HasWindow(window)) Port()->SetPanelImage(window, img);
        }, Qt::QueuedConnection);
    }
    return XJS_PLUGIN_OK;
}

int PluginRuntime::PanelSetFocus(PluginEntry* e, XjsWindowToken window, int want) {
    if (!IsUiThread()) return kUiThreadError;
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    QMutexLocker lock(&m_panelMutex);
    auto it = m_panels.find(window);
    if (it == m_panels.end() || !it.value().active || it.value().owner != e)
        return XJS_PLUGIN_ERR_STATE;
    it.value().focus = want != 0;
    return XJS_PLUGIN_OK;
}

int PluginRuntime::PanelSetCaret(PluginEntry* e, XjsWindowToken window, int x, int y) {
    if (!IsUiThread()) return kUiThreadError;
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    QMutexLocker lock(&m_panelMutex);
    auto it = m_panels.find(window);
    if (it == m_panels.end() || !it.value().active || it.value().owner != e)
        return XJS_PLUGIN_ERR_STATE;
    it.value().caret = QPoint(x, y);
    return XJS_PLUGIN_OK;
}

int PluginRuntime::PanelGetRect(PluginEntry* e, XjsWindowToken window, void** hwnd,
                                int* x, int* y, int* wOut, int* hOut) {
    if (!IsUiThread()) return kUiThreadError;
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    QMutexLocker lock(&m_panelMutex);
    auto it = m_panels.find(window);
    if (it == m_panels.end() || !it.value().active || it.value().owner != e)
        return XJS_PLUGIN_ERR_STATE;
    const QRect px = Port()->PanelBodyPx(window);
    if (hwnd) *hwnd = reinterpret_cast<void*>(Port()->NativeHandle(window));
    if (x) *x = px.left();
    if (y) *y = px.top();
    if (wOut) *wOut = px.width();
    if (hOut) *hOut = px.height();
    it.value().childRectAsked = true;
    return XJS_PLUGIN_OK;
}

bool PluginRuntime::PanelHasFocus(XjsWindowToken window) const {
    if (!Port() || !Port()->HasWindow(window)) return false;
    QMutexLocker lock(&m_panelMutex);
    auto it = m_panels.find(window);
    return it != m_panels.end() && it.value().active && it.value().focus;
}

bool PluginRuntime::PanelEvent(XjsWindowToken window, int type, int x, int y,
                               int delta, unsigned flags, unsigned ch) {
    if (!IsUiThread() || !Port() || !Port()->HasWindow(window)) return false;
    PluginEntry* owner = nullptr;
    XjsPanelEvent ev{};
    {
        QMutexLocker lock(&m_panelMutex);
        auto it = m_panels.find(window);
        if (it == m_panels.end() || !it.value().active || !it.value().owner) return false;
        PluginPanelState& st = it.value();
        if (type == XJS_PANEL_KEY_DOWN || type == XJS_PANEL_KEY_CHAR) {
            if (!st.focus) return false;
        }
        if (type == XJS_PANEL_RESIZE) {
            const QRect px = Port()->PanelBodyPx(window);
            st.w = px.width();
            st.h = px.height();
            st.scale = float(Port()->DevicePixelRatio(window));
            ++st.serial;
        }
        owner = st.owner;
        ev.structSize = sizeof(XjsPanelEvent);
        ev.type = type;
        ev.serial = st.serial;
        ev.w = st.w;
        ev.h = st.h;
        ev.scale = st.scale;
        ev.x = x;
        ev.y = y;
        ev.delta = delta;
        ev.flags = flags;
        ev.ch = ch;
    }
    ++t_depth.panel;
    owner->fnOnPanelEvent(owner->ctx, window, &ev);
    --t_depth.panel;
    return true;
}

void PluginRuntime::ClearPanels() {
    QMutexLocker lock(&m_panelMutex);
    m_panels.clear();
}

/* ---------------- 预览异步交付（PluginRuntime 方法） ---------------- */

int PluginRuntime::PreviewDeliverBitmap(int requestId, int w, int h,
                                        const void* bgra, int stride) {
    if (w <= 0 || h <= 0 || w > 32768 || h > 32768 || !bgra) return XJS_PLUGIN_ERR_ARG;
    if (stride < w * 4 || stride > w * 4 + 4096 ||
        static_cast<long long>(stride) * h > (256LL << 20))
        return XJS_PLUGIN_ERR_ARG;
    const XjsWindowToken token = PreviewSessionToken(requestId);
    if (!token) return XJS_PLUGIN_OK;   /* 过期世代：静默丢弃 */
    QImage img(w, h, QImage::Format_ARGB32_Premultiplied);
    if (img.isNull()) return XJS_PLUGIN_ERR_FAIL;
    const size_t rowBytes = size_t(w) * 4;
    for (int y = 0; y < h; ++y) {
        memcpy(img.scanLine(y), static_cast<const uchar*>(bgra) + size_t(y) * size_t(stride),
               rowBytes);
    }
    if (IsUiThread()) {
        if (Port()) Port()->DeliverPreviewBitmap(token, requestId, img);
    } else {
        QMetaObject::invokeMethod(qApp, [token, requestId, img]() {
            if (Port()) Port()->DeliverPreviewBitmap(token, requestId, img);
        }, Qt::QueuedConnection);
    }
    return XJS_PLUGIN_OK;
}

int PluginRuntime::PreviewDeliverText(int requestId, const char* utf8) {
    if (!utf8) return XJS_PLUGIN_ERR_ARG;
    const QByteArray bytes(utf8);
    if (bytes.size() > 5 * 1024 * 1024) return XJS_PLUGIN_ERR_ARG;
    const XjsWindowToken token = PreviewSessionToken(requestId);
    if (!token) return XJS_PLUGIN_OK;   /* 过期世代：静默丢弃 */
    const QString text = QString::fromUtf8(bytes);
    if (IsUiThread()) {
        if (Port()) Port()->DeliverPreviewText(token, requestId, text);
    } else {
        QMetaObject::invokeMethod(qApp, [token, requestId, text]() {
            if (Port()) Port()->DeliverPreviewText(token, requestId, text);
        }, Qt::QueuedConnection);
    }
    return XJS_PLUGIN_OK;
}

} // namespace xjs
