/*
 * xjs_plugin_runtime.cpp — 插件运行时状态容器 + 共享小工具 + 宿主表组装
 *
 * 这个文件只做三件事：
 *   1) PluginRuntime 单例与状态读写（清单/端口/首窗/启用表路径/预览会话）；
 *   2) 各域共用的 JSON/缓冲/路径小工具（保持原来一份实现，不各域再抄）；
 *   3) 把 xjs_plugin_api_* 的域函数表拼成一张 XjsPluginHost，并解析 QueryApi 名字。
 * 清单扫描/加载卸载在 xjs_plugin_lifecycle.cpp，指令与事件在 xjs_plugin_dispatch.cpp。
 */
#include "xjs_plugin_runtime.h"
#include "xjs_path.h"

#include "xjs_plugin_window_port.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QThread>

#include <cstring>

namespace xjs {
namespace {

void* HostQueryApi(XjsPluginCtx*, const char* name) {
    if (!name) return nullptr;
    return PluginRuntime::Instance().ResolveQueryApi(QByteArray(name));
}

} // namespace

PluginRuntime::PluginRuntime() = default;

PluginRuntime& PluginRuntime::Instance() {
    static PluginRuntime runtime;
    return runtime;
}

void PluginRuntime::SetDialogPort(IPluginDialogPort* port) {
    m_dialogPort = port;
}

void PluginRuntime::SetWindowPort(IPluginWindowPort* port) {
    m_windowPort = port;
}

bool PluginRuntime::HasMainWindow() const {
    return m_mainToken && m_windowPort && m_windowPort->HasWindow(m_mainToken);
}

PluginEntry* PluginRuntime::FindById(const QString& id) {
    for (const auto& e : m_entries)
        if (e->id == id) return e.data();
    return nullptr;
}

const PluginEntry* PluginRuntime::FindById(const QString& id) const {
    for (const auto& e : m_entries)
        if (e->id == id) return e.data();
    return nullptr;
}

void PluginRuntime::AppendEntry(const QSharedPointer<PluginEntry>& e) {
    QMutexLocker lock(&m_entriesMutex);
    m_entries.push_back(e);
}

bool PluginRuntime::RemoveEntry(const QSharedPointer<PluginEntry>& e) {
    QMutexLocker lock(&m_entriesMutex);
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries.at(i) == e) { m_entries.removeAt(i); return true; }
    }
    return false;
}

void PluginRuntime::ClearEntries() {
    QMutexLocker lock(&m_entriesMutex);
    m_entries.clear();
}

QSharedPointer<PluginEntry> PluginRuntime::FindLoadedEntry(PluginEntry* e) {
    QMutexLocker lock(&m_entriesMutex);
    for (const auto& p : m_entries) {
        if (p.data() == e) return p->loaded ? p : QSharedPointer<PluginEntry>();
    }
    return QSharedPointer<PluginEntry>();
}

void PluginRuntime::BuildHostTable() {
    memset(&m_host, 0, sizeof(m_host));
    m_host.abiVersion = XJS_PLUGIN_ABI_VERSION;
    m_host.size = sizeof(XjsPluginHost);
    pluginapi::FillFileApi(&m_host);
    pluginapi::FillUiApi(&m_host);
    pluginapi::FillPreviewApi(&m_host);
    pluginapi::FillStorageApi(&m_host);
    m_host.QueryApi = &HostQueryApi;
}

void* PluginRuntime::ResolveQueryApi(const QByteArray& name) const {
    const pluginapi::QueryBinding* (*resolvers[])(int*) = {
        &pluginapi::FileQueries,
        &pluginapi::UiQueries,
        &pluginapi::WindowQueries,
        &pluginapi::SearchQueries,
        &pluginapi::StorageQueries,
        &pluginapi::PaintQueries,
        &pluginapi::DataQueries,
    };
    for (auto resolve : resolvers) {
        int count = 0;
        const pluginapi::QueryBinding* table = resolve(&count);
        for (int i = 0; i < count; ++i) {
            if (name == table[i].name) return table[i].fn;
        }
    }
    return nullptr;
}

void PluginRuntime::BindPreviewSession(int requestId, XjsWindowToken token, int fileId) {
    QMutexLocker lock(&m_previewMutex);
    PreviewSession s;
    s.token = token;
    s.fileId = fileId;
    m_previewSessions.insert(requestId, s);
}

XjsWindowToken PluginRuntime::PreviewSessionToken(int requestId) const {
    QMutexLocker lock(&m_previewMutex);
    const auto it = m_previewSessions.constFind(requestId);
    return it == m_previewSessions.constEnd() ? 0 : it.value().token;
}

void PluginRuntime::RemovePreviewSession(int requestId) {
    QMutexLocker lock(&m_previewMutex);
    m_previewSessions.remove(requestId);
}

void PluginRuntime::ClearPreviewSessions() {
    QMutexLocker lock(&m_previewMutex);
    m_previewSessions.clear();
}

/* ---------------- 共享小工具 ---------------- */

QString SafeStoragePath(const QString& dataDir, const QString& key) {
    if (key.isEmpty() || key.size() > 128) return QString();
    for (QChar ch : key) {
        if (ch.unicode() < 0x20) return QString();
        if (QStringLiteral("\\/:*?\"<>|").contains(ch)) return QString();
    }
    if (key == QLatin1String(".") || key == QLatin1String("..")) return QString();
    return XjsPathJoin(dataDir, key);
}

QByteArray JsonBytes(const QJsonObject& o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

QByteArray JsonBytes(const QJsonArray& a) {
    return QJsonDocument(a).toJson(QJsonDocument::Compact);
}

int BufOut(char* buf, int cap, const QByteArray& bytes) {
    const int need = bytes.size();
    if (!buf || cap <= 0) return need;
    /* 调用方缓冲约定：容量不足必须报 OVERFLOW，不能把截断后的长度当成功
       返回——PNG/JSON 被截断后解码失败，且调用方没有第二次机会。 */
    if (need > cap) return XJS_PLUGIN_ERR_OVERFLOW;
    if (need > 0) memcpy(buf, bytes.constData(), size_t(need));
    if (need < cap) buf[need] = 0;
    return need;
}

int BufOut(char* buf, int cap, const QString& s) { return BufOut(buf, cap, s.toUtf8()); }

QString Utf8(const char* s) { return s ? QString::fromUtf8(s) : QString(); }

int ModeIndex(const QString& name) {
    if (name.isEmpty() || name == QLatin1String("wildcard") || name == QStringLiteral("通配符")) return 0;
    if (name == QLatin1String("regex") || name == QStringLiteral("正则")) return 1;
    if (name == QLatin1String("sql")) return 2;
    if (name == QLatin1String("lua")) return 3;
    if (name == QLatin1String("lua-exec")) return 4;
    return -1;
}

QJsonValue NormalizeConfigValue(const QJsonValue& v) {
    if (v.isBool()) return v.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    if (v.isDouble()) {
        const double d = v.toDouble();
        return QString::number(qFuzzyIsNull(d - qRound64(d)) ? qlonglong(d) : d);
    }
    if (v.isString()) return v.toString();
    return QString();
}

/* 清单「配置」数组 → {键: 默认值(字符串形)}；分组/信息/按钮不存值。 */
QJsonObject ConfigDefaults(const QJsonArray& schema) {
    QJsonObject out;
    for (const QJsonValue& v : schema) {
        if (!v.isObject()) continue;
        const QJsonObject item = v.toObject();
        const QString type = item.value(QStringLiteral("类型")).toString();
        const QString key = item.value(QStringLiteral("键")).toString();
        if (key.isEmpty()) continue;
        if (type == QStringLiteral("分组") || type == QStringLiteral("信息") ||
            type == QStringLiteral("按钮"))
            continue;
        QJsonValue def = item.value(QStringLiteral("默认"));
        if (type == QStringLiteral("开关") && def.isUndefined())
            def = false;
        if ((type == QStringLiteral("整数") || type == QStringLiteral("小数")) && def.isUndefined())
            def = 0;
        out.insert(key, NormalizeConfigValue(def));
    }
    return out;
}

/* 插件清单里的配置值统一成字符串形；从 data/配置.json 读用户改过的项。 */
QJsonObject MergeConfig(const QJsonObject& defaults, const QJsonObject& saved) {
    QJsonObject out = defaults;
    for (auto it = saved.begin(); it != saved.end(); ++it) {
        if (out.contains(it.key())) out.insert(it.key(), NormalizeConfigValue(it.value()));
    }
    return out;
}

QJsonObject ReadJsonObject(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll());
    return d.object();
}

bool WriteJsonObject(const QString& path, const QJsonObject& o) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    return f.commit();
}

/* 插件清单里的相对资源路径归一：必须落在插件目录内且真实存在。
   侧栏「图标文件」与清单「分类图标」共用这一条边界，避免两处各写一份校验。 */
QString ResolveInsidePlugin(const QString& pluginDir, const QString& raw) {
    if (raw.isEmpty() || pluginDir.isEmpty()) return {};
    const QString path = QDir::isRelativePath(raw) ? QDir(pluginDir).absoluteFilePath(raw) : raw;
    const QString base = QDir(pluginDir).canonicalPath();
    const QString real = QFileInfo(path).canonicalFilePath();
    if (base.isEmpty() || real.isEmpty() || !real.startsWith(XjsPathDirPrefix(base))) return {};
    return real;
}

/* sidebar.set / 清单「侧栏」共用同一套形状：
   [{"标识","分组","项":[{"标识","标题","图标","徽标","选中"}]}] */
bool ParseSidebarGroups(const QJsonArray& a, const QString& pluginId,
                        QVector<PluginSidebarGroup>* out,
                        const QString& pluginDir) {
    if (a.size() > 16) return false;   /* SDK 上限：单插件 ≤16 组 */
    QVector<PluginSidebarGroup> groups;
    for (const QJsonValue& v : a) {
        if (!v.isObject()) return false;
        const QJsonObject g = v.toObject();
        PluginSidebarGroup grp;
        grp.pluginId = pluginId;
        grp.title = g.value(QStringLiteral("分组")).toString(
            g.value(QStringLiteral("标题")).toString(g.value(QStringLiteral("title")).toString()));
        grp.key = g.value(QStringLiteral("标识")).toString(
            g.value(QStringLiteral("key")).toString(grp.title));
        const QJsonArray items = g.value(QStringLiteral("项")).toArray(
            g.value(QStringLiteral("items")).toArray());
        if (items.size() > 64) return false;   /* 每组 ≤64 项 */
        for (const QJsonValue& iv : items) {
            if (!iv.isObject()) return false;
            const QJsonObject io = iv.toObject();
            PluginSidebarItem it;
            it.title = io.value(QStringLiteral("标题")).toString(
                io.value(QStringLiteral("title")).toString());
            if (it.title.isEmpty()) continue;   /* 缺标题 = 整项忽略（SDK 口径） */
            it.key = io.value(QStringLiteral("标识")).toString(
                io.value(QStringLiteral("key")).toString(it.title));
            it.icon = io.value(QStringLiteral("图标")).toString(
                io.value(QStringLiteral("icon")).toString());
            it.iconColor = io.value(QStringLiteral("图标色")).toString();
            it.iconPath = io.value(QStringLiteral("图标路径")).toString();
            it.iconFile = io.value(QStringLiteral("图标文件")).toString();
            if (!it.iconFile.isEmpty())
                it.iconFile = ResolveInsidePlugin(pluginDir, it.iconFile);   /* 防目录逃逸；不存在也清空 */
            it.category = io.value(QStringLiteral("图标分类")).toString();
            const QJsonValue cap = io.value(QStringLiteral("容量"));
            if (cap.isDouble()) {
                it.capacity = cap.toInt();
                if (it.capacity < 0) it.capacity = 0;
                if (it.capacity > 100) it.capacity = 100;
            }
            it.capacityColor = io.value(QStringLiteral("容量色")).toString();
            const QJsonValue badge = io.value(QStringLiteral("徽标"));
            it.badge = badge.isDouble() ? QString::number(badge.toDouble())
                                        : badge.toString(
                                              io.value(QStringLiteral("badge")).toString());
            it.selected = io.value(QStringLiteral("选中")).toBool(
                io.value(QStringLiteral("selected")).toBool(false));
            grp.items.push_back(it);
        }
        groups.push_back(grp);
    }
    if (out) *out = groups;
    return true;
}

bool IsUiThread() {
    /* QApplication 析构后 instance() 返回空；插件可能在这段窗口销毁期仍收到
       原生事件回调，这里必须拒绝而不是解空指针。 */
    QCoreApplication* app = QCoreApplication::instance();
    return app && QThread::currentThread() == app->thread();
}

QSharedPointer<PluginEntry> EntryOfCtx(XjsPluginCtx* ctx) {
    if (!ctx || !ctx->entry) return QSharedPointer<PluginEntry>();
    return Runtime().FindLoadedEntry(static_cast<PluginEntry*>(ctx->entry));
}

bool PluginHasCap(const PluginEntry& e, const char* cap) {
    return e.capabilities.contains(QString::fromUtf8(cap));
}

IPluginWindowPort* Port() { return Runtime().WindowPort(); }

bool HasMainWindow() { return Runtime().HasMainWindow(); }

} // namespace xjs
