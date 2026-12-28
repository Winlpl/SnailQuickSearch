/*
 * xjs_plugin_catalog.cpp — 插件目录的只读投影
 *
 * 只把 PluginRuntime 里的清单条目投影成界面/设置页读取的 DTO 与 JSON，
 * 不加载、不卸载、不派发事件；写操作仍归 lifecycle / storage。
 */
#include "xjs_plugin_runtime.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <algorithm>

#include "xjs_app.h"
#include "xjs_i18n.h"
#include "xjs_path.h"
#include "xunjieso.h"

namespace xjs {
namespace {

/* 内置插件状态栏文案：清单里的“空间地图/AI 助手”是中文默认值，英文等界面
   按当前语言换显示名；提示同理。第三方插件/用户改名不动，继续尊重清单原文。 */
QString LocalizedPluginStatusText(const QString& id, const QString& text, bool tip) {
    if (text.isEmpty()) return text;
    QString key;
    if (id == QStringLiteral("space-map")) {
        if (!tip && text == QStringLiteral("空间地图"))
            key = QStringLiteral("插件状态.空间地图");
        else if (tip && text == QStringLiteral("打开空间地图, 可视化查看磁盘/目录占用"))
            key = QStringLiteral("插件状态.空间地图.提示");
    } else if (id == QStringLiteral("ai-assistant")) {
        if (!tip && text == QStringLiteral("AI 助手"))
            key = QStringLiteral("插件状态.AI助手");
        else if (tip && text == QStringLiteral("在预览面板打开 AI 助手对话"))
            key = QStringLiteral("插件状态.AI助手.提示");
    }
    if (key.isEmpty()) return text;
    const QString translated = Tr(key);
    return translated != key ? translated : text;
}

} // namespace

QJsonArray PluginHost::ListJson() const {
    QJsonArray a;
    for (const auto& e : Runtime().Entries()) {
        QJsonObject o;
        o.insert(QStringLiteral("标识"), e->id);
        o.insert(QStringLiteral("名称"), e->name);
        o.insert(QStringLiteral("版本"), e->version);
        o.insert(QStringLiteral("作者"), e->author);
        o.insert(QStringLiteral("官方"), e->official);
        o.insert(QStringLiteral("简介"), e->desc);
        o.insert(QStringLiteral("类型"), e->type);
        o.insert(QStringLiteral("启用"), e->enabled);
        o.insert(QStringLiteral("已加载"), e->loaded.load());
        o.insert(QStringLiteral("错误"), e->error);
        o.insert(QStringLiteral("能力"), e->capabilities);
        a.append(o);
    }
    return a;
}

QJsonObject PluginHost::StateJson(const QString& id) const {
    for (const auto& e : Runtime().Entries()) {
        if (e->id != id) continue;
        QJsonObject o;
        o.insert(QStringLiteral("存在"), true);
        o.insert(QStringLiteral("启用"), e->enabled);
        o.insert(QStringLiteral("已加载"), e->loaded.load());
        o.insert(QStringLiteral("名称"), e->name);
        o.insert(QStringLiteral("版本"), e->version);
        o.insert(QStringLiteral("作者"), e->author);
        o.insert(QStringLiteral("官方"), e->official);
        o.insert(QStringLiteral("简介"), e->desc);
        o.insert(QStringLiteral("类型"), e->type);
        o.insert(QStringLiteral("错误"), e->error);
        return o;
    }
    return QJsonObject{{QStringLiteral("存在"), false}};
}

int PluginHost::Count() const { return Runtime().Entries().size(); }
QStringList PluginHost::Ids() const {
    QStringList ids;
    for (const auto& e : Runtime().Entries()) ids << e->id;
    return ids;
}

bool PluginHost::IsEnabled(const QString& id) const {
    for (const auto& e : Runtime().Entries()) if (e->id == id) return e->enabled;
    return false;
}
bool PluginHost::IsLoaded(const QString& id) const {
    for (const auto& e : Runtime().Entries()) if (e->id == id) return e->loaded;
    return false;
}

bool PluginHost::HasCapability(const QString& id, const QString& cap) const {
    for (const auto& e : Runtime().Entries()) {
        if (e->id != id) continue;
        for (const QJsonValue& v : e->capabilities)
            if (v.toString() == cap) return true;
        return false;
    }
    return false;
}
QJsonObject PluginHost::DynamicConfig(const QString& id, const QJsonObject& request, bool* ok) const {
    if (ok) *ok = false;
    for (const auto& e : Runtime().Entries()) {
        if (e->id != id || !e->enabled || !e->loaded || !e->fnDynamicConfig) continue;
        const QByteArray in = QJsonDocument(request).toJson(QJsonDocument::Compact);
        int cap = 4096;
        for (int attempt = 0; attempt < 3; ++attempt) {
            QByteArray buf(cap, '\0');
            const int got = e->fnDynamicConfig(e->ctx, in.constData(), buf.data(), int(buf.size()));
            if (got <= 0) return {};
            if (got > int(buf.size())) {
                cap = got + 1;
                continue;
            }
            QJsonParseError pe;
            const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(buf.constData(), got), &pe);
            if (pe.error != QJsonParseError::NoError || !doc.isObject()) return {};
            if (ok) *ok = true;
            return doc.object();
        }
        return {};
    }
    return {};
}

QJsonObject PluginHost::ConfigValues(const QString& id) const {
    for (const auto& e : Runtime().Entries()) {
        if (e->id != id) continue;
        QJsonObject out = e->ConfigCopy();
        const QJsonObject dyn = DynamicConfig(id, QJsonObject{{QStringLiteral("动作"), QStringLiteral("读取")}});
        const QJsonObject dv = dyn.value(QStringLiteral("值")).toObject();
        for (auto it = dv.begin(); it != dv.end(); ++it) out.insert(it.key(), it.value());
        return out;
    }
    return {};
}

QJsonArray PluginHost::ConfigSchema(const QString& id) const {
    for (const auto& e : Runtime().Entries()) {
        if (e->id != id) continue;
        QJsonArray out = e->configSchema;
        const QJsonObject dyn = DynamicConfig(id, QJsonObject{{QStringLiteral("动作"), QStringLiteral("读取")}});
        const QJsonArray extra = dyn.value(QStringLiteral("配置")).toArray();
        for (const QJsonValue& v : extra) {
            if (v.isObject()) out.append(v);
        }
        return out;
    }
    return {};
}
QVector<PluginStatusBarItem> PluginHost::StatusBarItems() const {
    QVector<PluginStatusBarItem> items;
    for (const auto& e : Runtime().Entries()) {
        if (!e->manifestOk) continue;
        const QJsonArray arr = e->manifest.value(QStringLiteral("状态栏")).toArray();
        for (const QJsonValue& v : arr) {
            const QJsonObject o = v.toObject();
            PluginStatusBarItem it;
            it.pluginId = e->id;
            it.cmd = o.value(QStringLiteral("标识")).toString(
                o.value(QStringLiteral("cmd")).toString());
            it.text = o.value(QStringLiteral("文字")).toString(
                o.value(QStringLiteral("label")).toString());
            if (it.text.isEmpty()) continue;
            it.tip = o.value(QStringLiteral("提示")).toString(
                o.value(QStringLiteral("tip")).toString());
            it.text = LocalizedPluginStatusText(e->id, it.text, false);
            it.tip = LocalizedPluginStatusText(e->id, it.tip, true);
            it.order = int(o.value(QStringLiteral("顺序")).toDouble(10));
            it.enabled = e->enabled && e->loaded;
            items.push_back(it);
        }
    }
    std::sort(items.begin(), items.end(), [](const PluginStatusBarItem& a,
                                             const PluginStatusBarItem& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.pluginId > b.pluginId;
    });
    return items;
}
QString PluginHost::DisplayName(const QString& id) const {
    for (const auto& e : Runtime().Entries())
        if (e->id == id) return e->name.isEmpty() ? e->id : e->name;
    return id;
}
QVector<PluginModeInfo> PluginHost::SearchModes() const {
    QVector<PluginModeInfo> out;
    for (const auto& e : Runtime().Entries()) {
        if (!e->enabled || !e->loaded || !e->manifestOk) continue;
        if (!PluginHasCap(*e, "searchModes")) continue;
        const QJsonArray arr = e->manifest.value(QStringLiteral("搜索模式")).toArray();
        for (int i = 0; i < arr.size() && i < 64; ++i) {
            if (!arr.at(i).isObject()) continue;
            const QJsonObject o = arr.at(i).toObject();
            PluginModeInfo m;
            m.pluginId = e->id;
            m.pluginName = e->name.isEmpty() ? e->id : e->name;
            m.name = o.value(QStringLiteral("名称")).toString().trimmed();
            if (m.name.isEmpty()) continue;
            m.modeId = o.value(QStringLiteral("标识")).toString().trimmed();
            if (m.modeId.isEmpty()) m.modeId = m.name;
            m.desc = o.value(QStringLiteral("简介")).toString();
            m.type = o.value(QStringLiteral("类型")).toString().trimmed();
            if (m.type.isEmpty()) m.type = QStringLiteral("sql");
            m.tpl = o.value(QStringLiteral("模板")).toString();
            out.push_back(m);
            if (out.size() >= 100) return out;
        }
    }
    /* modes.add 的运行时模式（会话级）：Qt 旧实现直接塞进 customModes，菜单会按用户模式
       画编辑/删除按钮。这里把 p: 前缀项投影回插件模式视图，自定义段负责跳过它们。 */
    for (const CustomMode& cm : App::Get().customModes) {
        if (!cm.id.startsWith(QStringLiteral("p:"))) continue;
        const int sep = cm.id.indexOf(QLatin1Char(':'), 2);
        if (sep <= 2) continue;
        const QString pid = cm.id.mid(2, sep - 2);
        bool enabled = false;
        for (const auto& e : Runtime().Entries()) {
            if (e->id == pid && e->enabled && e->loaded && e->manifestOk) { enabled = true; break; }
        }
        if (!enabled) continue;
        PluginModeInfo m;
        m.pluginId = pid;
        m.pluginName = DisplayName(pid);
        m.modeId = cm.id;
        m.name = cm.name;
        m.desc = cm.desc;
        m.type = cm.type;
        m.tpl = cm.tpl;
        out.push_back(m);
        if (out.size() >= 100) return out;
    }
    return out;
}

/* 清单「可选输入」/回调「候选」共用的选项表：分割线不进 Qt 菜单（单层行）。 */
static QVector<HostedTagOption> ParseHostedOptions(const QJsonArray& arr) {
    QVector<HostedTagOption> out;
    for (int i = 0; i < arr.size() && i < 64; ++i) {
        if (!arr.at(i).isObject()) continue;
        const QJsonObject o = arr.at(i).toObject();
        const QString type = o.value(QStringLiteral("类型")).toString();
        if (type == QStringLiteral("分割线") || type == QStringLiteral("分隔线")) continue;
        HostedTagOption op;
        op.value = o.value(QStringLiteral("值")).toString();
        if (op.value.isEmpty()) continue;
        op.label = o.value(QStringLiteral("显示")).toString(op.value);
        op.hint = o.value(QStringLiteral("提示")).toString();
        out.push_back(op);
    }
    return out;
}

/* 清单「托管标签」→ 统一声明表。Qt 侧只做只读投影：别名识别在 TagStrip，
   取值/候选仍回 XjsPlugin_OnTagRequest。字段依赖与参照宿主同一口径：
   依赖字段没开 = 这一档不进识别表（用户看不到一颗永远空结果的胶囊）。 */
QVector<HostedTagInfo> PluginHost::HostedTags() const {
    QVector<HostedTagInfo> out;
    void* engine = xjs_GetDefaultEngine();
    for (const auto& e : Runtime().Entries()) {
        if (!e->enabled || !e->loaded || !e->manifestOk) continue;
        if (!PluginHasCap(*e, "hostedSearch")) continue;
        const QJsonArray tags = e->manifest.value(QStringLiteral("托管标签")).toArray();
        for (int i = 0; i < tags.size() && i < 16; ++i) {
            const QJsonObject o = tags.at(i).toObject();
            const QString label = o.value(QStringLiteral("标签")).toString().trimmed();
            if (label.isEmpty()) continue;
            HostedTagInfo t;
            t.pluginId = e->id;
            t.label = label;
            t.key = o.value(QStringLiteral("标识")).toString().trimmed();
            if (t.key.isEmpty()) t.key = label;
            t.aliases << label;
            for (const QJsonValue& av : o.value(QStringLiteral("别名")).toArray()) {
                const QString a = av.toString().trimmed();
                bool dup = false;
                for (const QString& have : t.aliases)
                    if (have.compare(a, Qt::CaseInsensitive) == 0) { dup = true; break; }
                if (!dup && !a.isEmpty() && t.aliases.size() < 16) t.aliases << a;
            }
            t.defaultValue = o.value(QStringLiteral("默认值")).toString();
            const QJsonValue eb = o.value(QStringLiteral("输入框"));
            t.editable = !eb.isBool() || eb.toBool(true);
            t.fieldKey = o.value(QStringLiteral("依赖字段")).toString();
            t.options = ParseHostedOptions(o.value(QStringLiteral("可选输入")).toArray());
            const QJsonValue hb = o.value(QStringLiteral("历史输入"));
            t.history = !hb.isBool() || hb.toBool(true);
            const QJsonValue cb = o.value(QStringLiteral("缓存数据"));
            t.cache = !cb.isBool() || cb.toBool(true);
            for (const QJsonValue& av : o.value(QStringLiteral("等价档")).toArray()) {
                const QString k = av.toString().trimmed();
                if (!k.isEmpty() && k != t.key && !t.altKeys.contains(k) && t.altKeys.size() < 16)
                    t.altKeys << k;
            }
            t.callable = e->fnOnTagRequest != nullptr;
            if (!t.fieldKey.isEmpty() && engine &&
                xjs_db_IsFieldEnabled(static_cast<xjs_engine*>(engine), t.fieldKey.toUtf8().constData()) == FALSE)
                continue;
            out.push_back(t);
        }
    }
    /* 「等价档」双向补齐（参照 XjsDimAltList）：只认同一插件内真实存在的兄弟档。 */
    const QVector<HostedTagInfo> declared = out;
    for (int idx = 0; idx < out.size(); ++idx) {
        HostedTagInfo& t = out[idx];
        for (const HostedTagInfo& other : declared) {
            if (other.pluginId != t.pluginId || other.key == t.key) continue;
            if (declared.at(idx).altKeys.contains(other.key) || other.altKeys.contains(t.key)) {
                if (!t.altKeys.contains(other.key) && t.altKeys.size() < 16) t.altKeys << other.key;
            }
        }
        for (int i = t.altKeys.size() - 1; i >= 0; --i) {
            bool exists = false;
            for (const HostedTagInfo& other : declared)
                if (other.pluginId == t.pluginId && other.key == t.altKeys.at(i)) { exists = true; break; }
            if (!exists || t.altKeys.at(i) == t.key) t.altKeys.removeAt(i);
        }
    }
    return out;
}

bool PluginHost::HostedTagByAlias(const QString& alias, HostedTagInfo* out) const {
    const QString a = alias.trimmed();
    if (a.isEmpty()) return false;
    const QVector<HostedTagInfo> all = HostedTags();
    for (const HostedTagInfo& t : all) {
        for (const QString& word : t.aliases) {
            if (a.compare(word, Qt::CaseInsensitive) == 0) {
                if (out) *out = t;
                return true;
            }
        }
    }
    return false;
}

bool PluginHost::HostedTagById(const QString& pluginId, const QString& tagId,
                               HostedTagInfo* out) const {
    if (pluginId.isEmpty() || tagId.isEmpty()) return false;
    for (const HostedTagInfo& t : HostedTags()) {
        if (t.pluginId == pluginId && t.key == tagId) {
            if (out) *out = t;
            return true;
        }
    }
    return false;
}

QVector<HostedTagOption> PluginHost::TagCandidates(const QString& pluginId,
                                                       const QString& tagId) const {
    QVector<HostedTagOption> out;
    const QVector<HostedTagInfo> all = HostedTags();
    const HostedTagInfo* tag = nullptr;
    for (const HostedTagInfo& t : all) {
        if (t.pluginId == pluginId && t.key == tagId) { tag = &t; break; }
    }
    if (!tag) return out;
    if (tag->callable) {
        QJsonObject req;
        req.insert(QStringLiteral("请求"), QStringLiteral("候选"));
        req.insert(QStringLiteral("标识"), tagId);
        QString answer;
        if (TagRequest(pluginId,
                       QString::fromUtf8(QJsonDocument(req).toJson(QJsonDocument::Compact)),
                       &answer)) {
            const QJsonObject o = QJsonDocument::fromJson(answer.toUtf8()).object();
            out = ParseHostedOptions(o.value(QStringLiteral("可选输入")).toArray());
            if (!out.isEmpty()) return out;
        }
    }
    return tag->options;
}

QStringList PluginHost::PluginScriptNames(const QString& pluginId) const {
    for (const auto& e : Runtime().Entries()) {
        if (e->id != pluginId) continue;
        if (!e->enabled || !e->loaded || !e->manifestOk) return {};
        const QDir dir(XjsPathJoin(e->dataDir, QStringLiteral("scripts")));
        if (!dir.exists()) return {};
        return dir.entryList(QStringList{QStringLiteral("*.lua")}, QDir::Files,
                             QDir::Name | QDir::IgnoreCase);
    }
    return {};
}

QVector<PluginIconInfo> PluginHost::CategoryIcons() const {
    QVector<PluginIconInfo> out;
    for (const auto& e : Runtime().Entries()) {
        if (!e->manifestOk) continue;   /* 清单坏/ABI 不符不列，避免选了也点不亮 */
        for (const PluginIconInfo& info : e->categoryIcons) out.push_back(info);
    }
    return out;
}

QString PluginHost::CategoryIconPath(const QString& pluginId, const QString& iconId) const {
    for (const auto& e : Runtime().Entries()) {
        if (e->id != pluginId) continue;
        for (const PluginIconInfo& info : e->categoryIcons)
            if (info.iconId == iconId) return info.filePath;
        break;
    }
    return {};
}

} // namespace xjs
