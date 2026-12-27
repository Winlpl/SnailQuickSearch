/*
 * xjs_plugin_api_data.cpp — 宿主 API 表：统一数据变更中心（任意线程只读）
 */
#include "xjs_plugin_runtime.h"
#include "xjs_data_change.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QStringList>
#include <cstddef>

namespace xjs {
namespace {

int ApiDataVersion(XjsPluginCtx*, char* buf, int cap) {
    return BufOut(buf, cap, JsonBytes(DataChangeHub::Instance().VersionJson()));
}

int ApiDataChangesSince(XjsPluginCtx*, const XjsDataChangesReq* req, char* buf, int cap) {
    if (!req || req->structSize < offsetof(XjsDataChangesReq, limit) + sizeof(req->limit))
        return XJS_PLUGIN_ERR_ARG;
    return BufOut(buf, cap, JsonBytes(DataChangeHub::Instance().ChangesSinceJson(
        static_cast<qint64>(req->epoch), static_cast<qint64>(req->revision), req->limit)));
}

/* data.watch: 插件级订阅域登记（覆盖式；任意线程可调，Hub 锁内直接更新）。
   插件卸载时宿主会 RemoveSubscriber 集中清理；这里登记后再检查 loaded 原子标志，
   兜住“线程刚过 EntryOfCtx、UI 同时卸载”的竞态，避免卸载后残留 watcher。 */
int ApiDataWatch(XjsPluginCtx* ctx, const char* scopeJsonUtf8) {
    auto entry = EntryOfCtx(ctx);
    if (!entry || entry->id.isEmpty()) return XJS_PLUGIN_ERR_ARG;
    const auto stillLoaded = [&entry]() {
        return entry->loaded.load(std::memory_order_acquire);
    };
    if (!stillLoaded()) return XJS_PLUGIN_ERR_STATE;
    DataChangeHub& hub = DataChangeHub::Instance();
    const QString raw = scopeJsonUtf8 ? QString::fromUtf8(scopeJsonUtf8).trimmed() : QString();
    if (raw.isEmpty()) {
        hub.SetWatch(entry->id, false, false, QStringList());
        return XJS_PLUGIN_OK;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) return XJS_PLUGIN_ERR_ARG;
    const QJsonObject o = doc.object();
    if (o.value(QStringLiteral("enabled")).isBool() &&
        !o.value(QStringLiteral("enabled")).toBool()) {
        hub.SetWatch(entry->id, false, false, QStringList());
        return XJS_PLUGIN_OK;
    }
    bool all = o.value(QStringLiteral("all")).toBool(false);
    QStringList roots;
    if (o.contains(QStringLiteral("paths"))) {
        const QJsonValue pv = o.value(QStringLiteral("paths"));
        if (!pv.isArray()) return XJS_PLUGIN_ERR_ARG;
        const QJsonArray arr = pv.toArray();
        roots.reserve(arr.size());
        for (const QJsonValue& v : arr) {
            if (!v.isString()) return XJS_PLUGIN_ERR_ARG;
            roots.append(v.toString());
        }
    }
    qint64 sinceEpoch = -1;
    qint64 sinceRevision = -1;
    if (o.value(QStringLiteral("epoch")).isDouble())
        sinceEpoch = static_cast<qint64>(o.value(QStringLiteral("epoch")).toDouble());
    if (o.value(QStringLiteral("revision")).isDouble())
        sinceRevision = static_cast<qint64>(o.value(QStringLiteral("revision")).toDouble());
    hub.SetWatch(entry->id, true, all, roots, sinceEpoch, sinceRevision);
    if (!stillLoaded()) hub.SetWatch(entry->id, false, false, QStringList());
    return XJS_PLUGIN_OK;
}

const pluginapi::QueryBinding kDataQueries[] = {
    {XJS_API_DATA_VERSION, reinterpret_cast<void*>(&ApiDataVersion)},
    {XJS_API_DATA_CHANGES_SINCE, reinterpret_cast<void*>(&ApiDataChangesSince)},
    {XJS_API_DATA_WATCH, reinterpret_cast<void*>(&ApiDataWatch)},
};

} // namespace

namespace pluginapi {

const QueryBinding* DataQueries(int* count) {
    *count = int(sizeof(kDataQueries) / sizeof(kDataQueries[0]));
    return kDataQueries;
}

} // namespace pluginapi
} // namespace xjs