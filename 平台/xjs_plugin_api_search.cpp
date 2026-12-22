/*
 * xjs_plugin_api_search.cpp — 宿主 API 表：设置 / 搜索模式 / 胶囊链 / URL / 拆句
 *
 * 只接“搜索语义”的名字 API；窗口令牌的 UI 细节仍走 IPluginWindowPort。
 */
#include "xjs_plugin_runtime.h"
#include "xjs_plugin_window_port.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "xjs_app.h"
#include "xjs_host_window.h"
#include "xjs_nl_host.h"

namespace xjs {
namespace {

int ApiSettingsGet(XjsPluginCtx*, XjsWindowToken window, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    return BufOut(buf, cap, JsonBytes(Port()->SettingsJson(window)));
}

int ApiSettingsSet(XjsPluginCtx*, XjsWindowToken window, const char* membersJsonUtf8) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    const QJsonObject m = QJsonDocument::fromJson(Utf8(membersJsonUtf8).toUtf8()).object();
    if (m.isEmpty()) return XJS_PLUGIN_ERR_ARG;
    return Port()->ApplySettings(window, m, nullptr);
}

int ApiGlobalGet(XjsPluginCtx*, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    QJsonObject o;
    o.insert(QStringLiteral("双击Ctrl目标"), DoubleCtrlTarget());
    o.insert(QStringLiteral("绘制引擎"), QStringLiteral("qt"));
    return BufOut(buf, cap, JsonBytes(o));
}

int ApiGlobalSet(XjsPluginCtx*, const char* membersJsonUtf8) {
    if (!IsUiThread()) return kUiThreadError;
    const QJsonObject m = QJsonDocument::fromJson(Utf8(membersJsonUtf8).toUtf8()).object();
    if (m.isEmpty()) return XJS_PLUGIN_ERR_ARG;

    /* 参照 xjs_plugin_api.cpp：先整批校验类型/目标名，再应用；未知键或档案名不存在
       都是整批拒绝，不能先改一半。双击 Ctrl 目标按档案名绑定，主窗固定“默认窗口”。 */
    QString target;
    bool hasTarget = false;
    for (auto it = m.begin(); it != m.end(); ++it) {
        if (it.key() == QStringLiteral("双击Ctrl目标")) {
            if (!it.value().isString()) return XJS_PLUGIN_ERR_ARG;
            target = it.value().toString();
            if (!target.isEmpty() && target != QStringLiteral("默认窗口")
                && !App::Get().profiles.Names().contains(target))
                return XJS_PLUGIN_ERR_NOTFOUND;
            hasTarget = true;
        } else if (it.key() == QStringLiteral("绘制引擎")) {
            if (!it.value().isString() || it.value().toString() != QLatin1String("qt"))
                return XJS_PLUGIN_ERR_ARG;
        } else {
            return XJS_PLUGIN_ERR_ARG;
        }
    }
    if (hasTarget) {
        QString err;
        if (!App::Get().config.Update(QStringLiteral("settings.global.set"), [&](QJsonObject& root) {
                root.insert(QStringLiteral("双击Ctrl目标"), target);
            }, &err))
            return XJS_PLUGIN_ERR_STATE;
        SetDoubleCtrlTarget(target);
    }
    return XJS_PLUGIN_OK;
}
int ApiModesList(XjsPluginCtx*, XjsWindowToken window, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    QJsonArray a;
    for (const CustomMode& m : App::Get().customModes) {
        QJsonObject o;
        o.insert(QStringLiteral("标识"), m.id);
        o.insert(QStringLiteral("名称"), m.name);
        o.insert(QStringLiteral("简介"), m.desc);
        o.insert(QStringLiteral("类型"), m.type);
        o.insert(QStringLiteral("模板"), m.tpl);
        QString src = QStringLiteral("用户");
        if (m.id.startsWith(QStringLiteral("p:"))) {
            const int sep = m.id.indexOf(QLatin1Char(':'), 2);
            if (sep > 2) src = QStringLiteral("插件:") + m.id.mid(2, sep - 2);
        }
        o.insert(QStringLiteral("来源"), src);
        a.append(o);
    }
    return BufOut(buf, cap, JsonBytes(a));
}

int ApiModesAdd(XjsPluginCtx* ctx, XjsWindowToken window, const char* defJsonUtf8,
                char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e || !Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_STATE;
    const QJsonObject d = QJsonDocument::fromJson(Utf8(defJsonUtf8).toUtf8()).object();
    const QString name = d.value(QStringLiteral("名称")).toString();
    const QString tpl = d.value(QStringLiteral("模板")).toString();
    const QString type = d.value(QStringLiteral("类型")).toString(QStringLiteral("sql"));
    if (name.isEmpty() || tpl.isEmpty() || ModeIndex(type) < 0) return XJS_PLUGIN_ERR_ARG;
    static int seq = 0;
    CustomMode m;
    m.id = QStringLiteral("p:%1:%2").arg(e->id).arg(++seq);
    m.name = name;
    m.desc = d.value(QStringLiteral("简介")).toString();
    m.type = type;
    m.tpl = tpl;
    App::Get().customModes.push_back(m);
    QJsonObject o;
    o.insert(QStringLiteral("标识"), m.id);
    return BufOut(buf, cap, JsonBytes(o));
}

int ApiModesRemove(XjsPluginCtx* ctx, const char* modeIdUtf8) {
    if (!IsUiThread()) return kUiThreadError;
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    const QString id = Utf8(modeIdUtf8);
    if (!id.startsWith(QStringLiteral("p:%1:").arg(e->id))) return XJS_PLUGIN_ERR_PERM;
    for (int i = 0; i < App::Get().customModes.size(); ++i) {
        if (App::Get().customModes[i].id == id) {
            App::Get().customModes.removeAt(i);
            if (Port()) Port()->PurgeModeTags(id);   /* 参照 XjsHostedPurgeMode：旧胶囊同删并重搜 */
            return XJS_PLUGIN_OK;
        }
    }
    return XJS_PLUGIN_ERR_NOTFOUND;
}

int ApiModesApply(XjsPluginCtx*, XjsWindowToken window, const char* modeIdUtf8,
                  const char* inputUtf8) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    const QString id = Utf8(modeIdUtf8);
    for (const CustomMode& m : App::Get().customModes) {
        if (m.id != id) continue;
        const QString text = inputUtf8 && *inputUtf8 ? Utf8(inputUtf8) : Port()->SearchText(window);
        return Port()->SetSearchText(window, text.isEmpty() ? m.tpl : text, m.type, true)
                   ? XJS_PLUGIN_OK : XJS_PLUGIN_ERR_FAIL;
    }
    return XJS_PLUGIN_ERR_NOTFOUND;
}
int ApiSidebarSet(XjsPluginCtx* ctx, const char* groupsJsonUtf8) {
    if (!IsUiThread()) return kUiThreadError;
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    if (!e->capabilities.contains(QJsonValue(QStringLiteral("sidebar"))))
        return XJS_PLUGIN_ERR_STATE;   /* 与参照能力位一致：没声明 sidebar 的插件不许推 */
    if (!groupsJsonUtf8 || !*groupsJsonUtf8) return XJS_PLUGIN_ERR_ARG;
    const QJsonDocument doc = QJsonDocument::fromJson(Utf8(groupsJsonUtf8).toUtf8());
    if (!doc.isArray()) return XJS_PLUGIN_ERR_ARG;
    QVector<PluginSidebarGroup> parsed;
    if (!ParseSidebarGroups(doc.array(), e->id, &parsed, e->dir)) return XJS_PLUGIN_ERR_ARG;
    e->sidebar = doc.array();
    e->sidebarSet = true;
    PluginHost::Instance().PushSidebar();
    return XJS_PLUGIN_OK;
}
int ApiHostedFolders(XjsPluginCtx*, XjsWindowToken window, const char* pathsJsonUtf8) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    if (!pathsJsonUtf8 || !*pathsJsonUtf8) return XJS_PLUGIN_ERR_ARG;
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(Utf8(pathsJsonUtf8).toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isArray()) return XJS_PLUGIN_ERR_ARG;
    const QJsonArray a = doc.array();
    /* 显式空数组 = 只撤临时范围：摘掉链上所有 @路径 胶囊，其它条件保留并重搜。
       与“参数缺失/坏 JSON”分开，避免调用方误以为清空是失败。 */
    if (a.isEmpty())
        return Port()->ClearHostedFolders(window) ? XJS_PLUGIN_OK : XJS_PLUGIN_ERR_FAIL;
    QStringList dirs;
    for (const QJsonValue& v : a) {
        /* 非字符串 / 空串不是“无效目录”，而是坏参数：直接回 ARG，
           别让 QDir("") 落到当前目录、也别让调用方只看到 NOTFOUND 猜原因。 */
        if (!v.isString() || v.toString().trimmed().isEmpty())
            return XJS_PLUGIN_ERR_ARG;
        const QString p = v.toString();
        /* 目录必须真实存在且能被路径档读懂（相对路径 `.` 也能过 QDir 的存在性判断，
           但编不出路径条件；参照 XjsHostedTagFolders 的不建判据，入口就拦掉）。 */
        if (QDir(p).exists() && !TagValueBad(TD_PATH, p)) dirs << p;
    }
    if (dirs.isEmpty()) return XJS_PLUGIN_ERR_NOTFOUND;
    /* 不再拼 `@路径:` 文本走 SetChainText：那会清掉链上已有的分类/时间/文件名等胶囊。
       交给窗口端口并入路径胶囊（多目录 | 连写），纯文字让位，其它条件保留。 */
    return Port()->SetHostedFolders(window, dirs, true)
               ? XJS_PLUGIN_OK : XJS_PLUGIN_ERR_FAIL;
}

int ApiHostedToggle(XjsPluginCtx*, XjsWindowToken window, const char* dimUtf8,
                    const char* valueUtf8, int op, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    QByteArray out;
    const int rc = Port()->ToggleHostedTag(window, Utf8(dimUtf8), Utf8(valueUtf8), op, &out);
    if (rc != XJS_PLUGIN_OK) return rc;
    return BufOut(buf, cap, out);
}

int ApiHostedChain(XjsPluginCtx*, XjsWindowToken window, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    return BufOut(buf, cap, JsonBytes(Port()->ChainJson(window)));
}
int ApiUrlRun(XjsPluginCtx*, XjsWindowToken window, const char* urlUtf8, char* err, int errCap) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    const QString url = Utf8(urlUtf8);
    if (!url.startsWith(QStringLiteral("snailsearch://"))) {
        if (err) BufOut(err, errCap, QStringLiteral("不是 snailsearch:// URL"));
        return XJS_PLUGIN_ERR_ARG;
    }
    QString why;
    if (!Port()->ApplyUrlCommand(window, url, &why)) {
        if (err) BufOut(err, errCap, why.isEmpty() ? QStringLiteral("URL 参数被拒绝") : why);
        return XJS_PLUGIN_ERR_ARG;
    }
    /* 参照 url.run 契约：执行成功时 err 仍可携带“坏 JSON 已忽略 / force 未知项”这类回执。 */
    if (!why.isEmpty() && err) BufOut(err, errCap, why);
    return XJS_PLUGIN_OK;
}
int ApiSearchChainSet(XjsPluginCtx*, XjsWindowToken window, const char* chainUtf8,
                      const char* modeUtf8, int execute) {
    if (!IsUiThread()) return kUiThreadError;
    if (!Port() || !Port()->HasWindow(window)) return XJS_PLUGIN_ERR_NOTFOUND;
    return Port()->SetChainText(window, Utf8(chainUtf8), Utf8(modeUtf8), execute)
               ? XJS_PLUGIN_OK : XJS_PLUGIN_ERR_ARG;
}
int ApiNlSentence(XjsPluginCtx*, const char* sentenceUtf8, char* buf, int cap) {
    /* 与界面 `ExpandSentenceTag` 共用同一份拆句结果：入参认纯句子或整段 `@一句话:…`，
       回包形状照参照 `XjsNlSentenceJsonUtf8`（阶段数组即多重搜索的搜索词）。 */
    const std::string json = XjsNlSentenceJsonUtf8(Utf8(sentenceUtf8).toStdWString());
    return BufOut(buf, cap, QByteArray(json.data(), int(json.size())));
}

const pluginapi::QueryBinding kSearchQueries[] = {
    {XJS_API_SETTINGS_GET, reinterpret_cast<void*>(&ApiSettingsGet)},
    {XJS_API_SETTINGS_SET, reinterpret_cast<void*>(&ApiSettingsSet)},
    {XJS_API_GLOBAL_GET, reinterpret_cast<void*>(&ApiGlobalGet)},
    {XJS_API_GLOBAL_SET, reinterpret_cast<void*>(&ApiGlobalSet)},
    {XJS_API_MODES_LIST, reinterpret_cast<void*>(&ApiModesList)},
    {XJS_API_MODES_ADD, reinterpret_cast<void*>(&ApiModesAdd)},
    {XJS_API_MODES_REMOVE, reinterpret_cast<void*>(&ApiModesRemove)},
    {XJS_API_MODES_APPLY, reinterpret_cast<void*>(&ApiModesApply)},
    {XJS_API_SIDEBAR_SET, reinterpret_cast<void*>(&ApiSidebarSet)},
    {XJS_API_HOSTED_FOLDERS, reinterpret_cast<void*>(&ApiHostedFolders)},
    {XJS_API_HOSTED_TOGGLE, reinterpret_cast<void*>(&ApiHostedToggle)},
    {XJS_API_HOSTED_CHAIN, reinterpret_cast<void*>(&ApiHostedChain)},
    {XJS_API_URL_RUN, reinterpret_cast<void*>(&ApiUrlRun)},
    {XJS_API_SEARCH_CHAIN_SET, reinterpret_cast<void*>(&ApiSearchChainSet)},
    {XJS_API_NL_SENTENCE, reinterpret_cast<void*>(&ApiNlSentence)},
};

} // namespace

namespace pluginapi {

const QueryBinding* SearchQueries(int* count) {
    *count = int(sizeof(kSearchQueries) / sizeof(kSearchQueries[0]));
    return kSearchQueries;
}

} // namespace pluginapi
} // namespace xjs
