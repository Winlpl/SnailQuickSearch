/*
 * xjs_plugin_api_storage.cpp — 宿主 API 表：存储 / 日志 / 配置 / 注册表 / 消息 / 环境清单
 *
 * 只接插件自己的数据与注册表读写；不碰窗口状态、面板会话与事件分发。
 * 插件的配置写盘仍走同一个 Config 值对象与 plugins.json 启用表。
 */
#include "xjs_plugin_runtime.h"
#include "xjs_path.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStringList>

#include "xjs_app.h"

namespace xjs {
namespace {

int HostSubscribe(XjsPluginCtx* ctx, unsigned int mask) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    /* 订阅可来自任意线程；只存位，派发仍固定在 UI 线程。位 6 是已撤销的
       FILEDLG，按 SDK 约定保留不复用，这里也不做特殊处理。 */
    e->subscribeMask.fetch_or(mask, std::memory_order_relaxed);
    return XJS_PLUGIN_OK;
}
int HostStorageGet(XjsPluginCtx* ctx, const char* key, char* buf, int cap) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    const QString p = SafeStoragePath(e->dataDir, Utf8(key));
    if (p.isEmpty()) return XJS_PLUGIN_ERR_ARG;
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly)) return 0;
    return BufOut(buf, cap, f.readAll());
}

int HostStorageSet(XjsPluginCtx* ctx, const char* key, const char* data, int len) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    const QString p = SafeStoragePath(e->dataDir, Utf8(key));
    if (p.isEmpty()) return XJS_PLUGIN_ERR_ARG;
    QDir().mkpath(e->dataDir);
    QSaveFile f(p);
    if (!f.open(QIODevice::WriteOnly)) return XJS_PLUGIN_ERR_IO;
    if (len > 0 && !f.write(data, len)) return XJS_PLUGIN_ERR_IO;
    return f.commit() ? XJS_PLUGIN_OK : XJS_PLUGIN_ERR_IO;
}

int HostStorageRemove(XjsPluginCtx* ctx, const char* key) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    const QString p = SafeStoragePath(e->dataDir, Utf8(key));
    if (p.isEmpty()) return XJS_PLUGIN_ERR_ARG;
    return QFile::remove(p) ? XJS_PLUGIN_OK : XJS_PLUGIN_ERR_NOTFOUND;
}

void HostLog(XjsPluginCtx* ctx, int level, const char* utf8) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    const QString tag = e ? e->id : QStringLiteral("plugin");
    qDebug().noquote() << QStringLiteral("[plugin/%1/%2] %3")
                              .arg(tag).arg(level).arg(Utf8(utf8));
}
int ApiPluginsList(XjsPluginCtx*, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    QJsonArray a;
    for (const auto& p : Runtime().Entries()) {
        QJsonObject o;
        o.insert(QStringLiteral("标识"), p->id);
        o.insert(QStringLiteral("名称"), p->name);
        o.insert(QStringLiteral("版本"), p->version);
        o.insert(QStringLiteral("作者"), p->author);
        o.insert(QStringLiteral("简介"), p->desc);
        o.insert(QStringLiteral("类型"), p->type);
        o.insert(QStringLiteral("启用"), p->enabled);
        o.insert(QStringLiteral("已加载"), p->loaded.load());
        o.insert(QStringLiteral("错误"), p->error);
        a.append(o);
    }
    return BufOut(buf, cap, JsonBytes(a));
}

int ApiPluginsState(XjsPluginCtx*, const char* idUtf8, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    const QString id = Utf8(idUtf8);
    QJsonObject o;
    for (const auto& p : Runtime().Entries()) {
        if (p->id == id) {
            o.insert(QStringLiteral("存在"), true);
            o.insert(QStringLiteral("启用"), p->enabled);
            o.insert(QStringLiteral("已加载"), p->loaded.load());
            o.insert(QStringLiteral("名称"), p->name);
            o.insert(QStringLiteral("版本"), p->version);
            o.insert(QStringLiteral("作者"), p->author);
            o.insert(QStringLiteral("简介"), p->desc);
            o.insert(QStringLiteral("类型"), p->type);
            o.insert(QStringLiteral("错误"), p->error);
            break;
        }
    }
    if (!o.contains(QStringLiteral("存在"))) o.insert(QStringLiteral("存在"), false);
    return BufOut(buf, cap, JsonBytes(o));
}

int ApiMsgSend(XjsPluginCtx* ctx, const char* targetIdUtf8, const char* jsonUtf8,
               char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    const QSharedPointer<PluginEntry> pinFrom = EntryOfCtx(ctx);
    PluginEntry* from = pinFrom.data();
    if (!from) return XJS_PLUGIN_ERR_STATE;
    const QString targetId = Utf8(targetIdUtf8);
    for (const auto& p : Runtime().Entries()) {
        if (p->id != targetId) continue;
        if (!p->loaded || !p->enabled || !p->fnOnPluginMessage) return XJS_PLUGIN_ERR_STATE;
        return p->fnOnPluginMessage(p->ctx, from->id.toUtf8().constData(),
                                    jsonUtf8 ? jsonUtf8 : "", buf, cap);
    }
    return XJS_PLUGIN_ERR_NOTFOUND;
}

int ApiMsgBroadcast(XjsPluginCtx* ctx, const char* jsonUtf8) {
    if (!IsUiThread()) return kUiThreadError;
    const QSharedPointer<PluginEntry> pinFrom = EntryOfCtx(ctx);
    PluginEntry* from = pinFrom.data();
    if (!from) return XJS_PLUGIN_ERR_STATE;
    for (const auto& p : Runtime().Entries()) {
        if (p->id == from->id || !p->loaded || !p->enabled || !p->fnOnPluginMessage) continue;
        p->fnOnPluginMessage(p->ctx, from->id.toUtf8().constData(), jsonUtf8 ? jsonUtf8 : "",
                             nullptr, 0);
    }
    return XJS_PLUGIN_OK;
}
int ApiSkinsList(XjsPluginCtx*, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    QJsonArray a;
    for (const QString& name : EnumerateSkinNames()) a.append(name);
    /* 清单为空时仍回当前皮肤名，保持旧契约「至少一项」，避免插件把空数组当异常。 */
    if (a.isEmpty()) a.append(App::Get().skinName);
    return BufOut(buf, cap, JsonBytes(a));
}

int ApiLangsList(XjsPluginCtx*, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    QJsonArray a;
    auto add = [&a](const char* code, const char* name) {
        QJsonObject o;
        o.insert(QStringLiteral("代码"), QString::fromUtf8(code));
        o.insert(QStringLiteral("名称"), QString::fromUtf8(name));
        a.append(o);
    };
    add("zh", "简体中文");
    add("zh-TW", "繁體中文");
    add("en", "English");
    add("ko", "한국어");
    add("th", "ไทย");
    add("ms", "Bahasa Melayu");
    return BufOut(buf, cap, JsonBytes(a));
}
int ApiConfigGet(XjsPluginCtx* ctx, char* buf, int cap) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    return BufOut(buf, cap, JsonBytes(e->ConfigCopy()));
}

int ApiConfigSet(XjsPluginCtx* ctx, const char* membersJsonUtf8) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    const QJsonObject in = QJsonDocument::fromJson(Utf8(membersJsonUtf8).toUtf8()).object();
    if (in.isEmpty()) return XJS_PLUGIN_ERR_ARG;
    QJsonObject cur = e->ConfigCopy();
    for (auto it = in.begin(); it != in.end(); ++it) {
        if (!cur.contains(it.key())) return XJS_PLUGIN_ERR_NOTFOUND;
        cur.insert(it.key(), NormalizeConfigValue(it.value()));
    }
    e->SetConfig(cur);
    QJsonObject disk;
    for (auto it = cur.begin(); it != cur.end(); ++it) disk.insert(it.key(), it.value());
    WriteJsonObject(XjsPathJoin(e->dataDir, QStringLiteral("配置.json")), disk);
    return XJS_PLUGIN_OK;
}
int ApiPluginsSetEnable(XjsPluginCtx*, const char* idUtf8, int enable, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    const QString id = Utf8(idUtf8);
    QString err;
    const bool ok = PluginHost::Instance().SetEnabled(id, enable != 0, &err);
    QJsonObject o;
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("标识"), id);
    o.insert(QStringLiteral("启用"), PluginHost::Instance().IsEnabled(id));
    o.insert(QStringLiteral("加载错误"), err);
    return BufOut(buf, cap, JsonBytes(o));
}

int ApiPluginsConfig(XjsPluginCtx*, const char* idUtf8, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    const QString id = Utf8(idUtf8);
    for (const auto& p : Runtime().Entries()) {
        if (p->id != id) continue;
        QJsonObject o;
        o.insert(QStringLiteral("标识"), p->id);
        o.insert(QStringLiteral("名称"), p->name);
        o.insert(QStringLiteral("配置"), PluginHost::Instance().ConfigValues(id));
        return BufOut(buf, cap, JsonBytes(o));
    }
    return XJS_PLUGIN_ERR_NOTFOUND;
}

int ApiPluginsConfigSet(XjsPluginCtx*, const char* idUtf8, const char* kvJsonUtf8,
                        char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    const QString id = Utf8(idUtf8);
    QString err;
    const QJsonObject kv = QJsonDocument::fromJson(Utf8(kvJsonUtf8).toUtf8()).object();
    if (!PluginHost::Instance().SetConfigValues(id, kv, &err)) {
        QJsonObject o;
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("错误"), err);
        return BufOut(buf, cap, JsonBytes(o));
    }
    QJsonArray keys;
    for (auto it = kv.begin(); it != kv.end(); ++it) keys.append(it.key());
    QJsonObject o;
    o.insert(QStringLiteral("ok"), true);
    o.insert(QStringLiteral("标识"), id);
    o.insert(QStringLiteral("已写"), keys);
    return BufOut(buf, cap, JsonBytes(o));
}
const pluginapi::QueryBinding kStorageQueries[] = {
    {XJS_API_CONFIG_GET, reinterpret_cast<void*>(&ApiConfigGet)},
    {XJS_API_CONFIG_SET, reinterpret_cast<void*>(&ApiConfigSet)},
    {XJS_API_PLUGINS_LIST, reinterpret_cast<void*>(&ApiPluginsList)},
    {XJS_API_PLUGINS_STATE, reinterpret_cast<void*>(&ApiPluginsState)},
    {XJS_API_PLUGINS_SETENABLE, reinterpret_cast<void*>(&ApiPluginsSetEnable)},
    {XJS_API_PLUGINS_CONFIG, reinterpret_cast<void*>(&ApiPluginsConfig)},
    {XJS_API_PLUGINS_CONFIG_SET, reinterpret_cast<void*>(&ApiPluginsConfigSet)},
    {XJS_API_MSG_SEND, reinterpret_cast<void*>(&ApiMsgSend)},
    {XJS_API_MSG_BROADCAST, reinterpret_cast<void*>(&ApiMsgBroadcast)},
    {XJS_API_SKINS_LIST, reinterpret_cast<void*>(&ApiSkinsList)},
    {XJS_API_LANGS_LIST, reinterpret_cast<void*>(&ApiLangsList)},
};

} // namespace

bool PluginHost::SetConfigValues(const QString& id, const QJsonObject& values, QString* err) {
    QSharedPointer<PluginEntry> target;
    for (const auto& e : Runtime().Entries()) if (e->id == id) { target = e; break; }
    if (!target) {
        if (err) *err = QStringLiteral("插件不存在: %1").arg(id);
        return false;
    }
    QJsonObject cur = target->ConfigCopy();
    QJsonObject staticDelta;
    QJsonObject dynIn;
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (cur.contains(it.key())) {
            const QJsonValue nv = NormalizeConfigValue(it.value());
            cur.insert(it.key(), nv);
            staticDelta.insert(it.key(), nv);
        } else {
            dynIn.insert(it.key(), it.value());
        }
    }
    /* 非静态键转交插件动态配置 (XjsPlugin_DynamicConfig)；先整批校验/写入，再落静态配置。 */
    if (!dynIn.isEmpty()) {
        if (!target->enabled || !target->loaded || !target->fnDynamicConfig) {
            if (err) *err = QStringLiteral("未知配置键: %1").arg(dynIn.begin().key());
            return false;
        }
        for (auto it = dynIn.begin(); it != dynIn.end(); ++it) {
            QJsonObject req;
            req.insert(QStringLiteral("动作"), QStringLiteral("设值"));
            req.insert(QStringLiteral("键"), it.key());
            req.insert(QStringLiteral("值"), NormalizeConfigValue(it.value()).toString());
            bool ok = false;
            const QJsonObject resp = PluginHost::Instance().DynamicConfig(id, req, &ok);
            if (!ok || !resp.value(QStringLiteral("成功")).toBool(false)) {
                QString why = resp.value(QStringLiteral("错误")).toString();
                if (why.isEmpty()) why = QStringLiteral("未知配置键: %1").arg(it.key());
                if (err) *err = why;
                return false;
            }
        }
    }
    if (!staticDelta.isEmpty()) {
        target->SetConfig(cur);
        WriteJsonObject(XjsPathJoin(target->dataDir, QStringLiteral("配置.json")), cur);
        if (target->fnOnConfigChanged && target->loaded) {
            QJsonArray keys;
            for (auto it = staticDelta.begin(); it != staticDelta.end(); ++it) keys.append(it.key());
            target->fnOnConfigChanged(target->ctx, JsonBytes(keys).constData());
        }
    }
    return true;
}

namespace pluginapi {

void FillStorageApi(XjsPluginHost* h) {
    h->Subscribe = &HostSubscribe;
    h->StorageGet = &HostStorageGet;
    h->StorageSet = &HostStorageSet;
    h->StorageRemove = &HostStorageRemove;
    h->Log = &HostLog;
}

const QueryBinding* StorageQueries(int* count) {
    *count = int(sizeof(kStorageQueries) / sizeof(kStorageQueries[0]));
    return kStorageQueries;
}

} // namespace pluginapi
} // namespace xjs
