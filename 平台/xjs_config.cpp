#include "xjs_config.h"
#include "xjs_path.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QtDebug>

#include "xjs_app.h"
#include "xjs_columns.h"

namespace xjs {
namespace {

/* 中文键名必须走 QStringLiteral：UTF-8 的 const char* 经 QLatin1String 会变乱码 */
const QString kCustomModesKey = QStringLiteral("自定义搜索模式");

} // namespace

int AppWindowConfig::ResolveCtrlStyle(int cfgStyle) {
#if defined(Q_OS_MACOS)
    constexpr int kAutoStyle = 2;   /* macOS 自动 = 红黄绿 */
#else
    constexpr int kAutoStyle = 1;   /* Windows/Linux 自动 = Win 图标 */
#endif
    switch (cfgStyle) {
    case 0: return 0;               /* 不显示 */
    case 2: return 1;               /* Win 风格 */
    case 3: return 2;               /* Mac 风格 */
    default: return kAutoStyle;     /* 自动风格 */
    }
}

namespace {

bool DirWritable(const QString& dir) {
    const QString probePath = XjsPathJoin(dir, QStringLiteral(".xjs_cfg_probe_%1")
                                                   .arg(QCoreApplication::applicationPid()));
    QFile probe(probePath);
    if (!probe.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    probe.close();
    probe.remove();
    return true;
}

/* 只读安装目录回退到可写数据根时，把随包 Config 种子（Filter/Alias/词典/收藏）补齐过去；
   已有文件不覆盖。 */
void SeedConfigDir(const QString& from, const QString& to) {
    QDir src(from);
    QDirIterator it(from, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString s = it.next();
        const QString dst = XjsPathJoin(to, src.relativeFilePath(s));
        if (QFileInfo::exists(dst)) continue;
        QDir().mkpath(QFileInfo(dst).absolutePath());
        QFile::copy(s, dst);
    }
}

QString ResolveConfigDir() {
    QDir d(QCoreApplication::applicationDirPath());
    for (int i = 0; i < 8; ++i) {
        const QString p = d.absoluteFilePath(QStringLiteral("Config/Filter.json"));
        if (QFileInfo::exists(p)) {
            const QString seed = QFileInfo(p).absolutePath();
            if (DirWritable(seed)) return seed;
            /* 安装目录只读（如 Program Files）：配置读写落到可写数据根的 Config/ */
            const QString dst = XjsPathJoin(DataRoot(), QStringLiteral("Config"));
            QDir().mkpath(dst);
            SeedConfigDir(seed, dst);
            return dst;
        }
        if (!d.cdUp()) break;
    }
    return QString();
}

} // namespace

QString ConfigDirPath() {
    static const QString dir = ResolveConfigDir();
    return dir;
}

QString ConfigFilePath(const QString& name) {
    const QString dir = ConfigDirPath();
    return dir.isEmpty() ? QString() : XjsPathJoin(dir, name);
}

void LoadUserConfig(App* app) {
    if (!app) return;
    app->winCfg.columnsList = DefaultColumns(true);
    app->winCfg.columnsDetails = DefaultColumns(false);
    /* 只认本机运行目录（缺失即按内置默认，不读仓库外或另一平台的状态目录）。 */
    const QString path = ConfigFilePath(QStringLiteral("xjs_config.json"));
    if (path.isEmpty()) {
        qInfo().noquote() << "未找到用户配置（按内置默认）";
        return;
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        qWarning().noquote() << "配置打不开:" << path;
        return;
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        qWarning().noquote() << "配置解析失败:" << pe.errorString();
        return;
    }
    const QJsonArray wins = doc.object().value(QStringLiteral("窗口")).toArray();
    QJsonObject win;
    for (const QJsonValue& v : wins) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("窗口名称")).toString() == QStringLiteral("默认窗口")) { win = o; break; }
    }
    if (win.isEmpty() && !wins.isEmpty()) win = wins.first().toObject();

    AppWindowConfig& c = app->winCfg;
    c.skinName = win.value(QStringLiteral("皮肤")).toString(QStringLiteral("nvidia"));
    c.language = win.value(QStringLiteral("语言")).toString(QStringLiteral("auto"));   /* 参照默认 XLANG_AUTO */
    c.uiZoom = qBound(5, int(win.value(QStringLiteral("页面缩放")).toDouble(10)), 20);
    c.preview = win.value(QStringLiteral("预览")).toBool(false);
    c.previewWidth = int(win.value(QStringLiteral("预览宽度")).toDouble(400));
    c.timeStyle = int(win.value(QStringLiteral("时间显示方式")).toDouble(0));
    c.showFilter = win.value(QStringLiteral("显示筛选框")).toBool(true);
    c.filterMode = win.contains(QStringLiteral("筛选框位置"))
                       ? qBound(0, int(win.value(QStringLiteral("筛选框位置")).toDouble()), 2)
                       : (c.showFilter ? 1 : 0);
    c.showFilter = c.filterMode != 0;
    c.showStatus = win.value(QStringLiteral("显示状态栏")).toBool(true);
    c.showSidebar = win.value(QStringLiteral("显示侧栏")).toBool(false);
    c.sidebarWidth = int(win.value(QStringLiteral("侧栏宽度")).toDouble(198));
    if (win.contains(QStringLiteral("控制按钮"))) {
        c.ctrlStyle = qBound(0, int(win.value(QStringLiteral("控制按钮")).toDouble(1)), 3);
    } else {
        /* 老配置只有布尔开关：开 = 自动风格，关 = 不显示 */
        c.ctrlStyle = win.value(QStringLiteral("显示控制按钮")).toBool(true) ? 1 : 0;
    }
    c.minimalCtrl = win.value(QStringLiteral("极简控制菜单")).toBool(false);
    c.nativeCtxMenu = win.value(QStringLiteral("原生右键菜单")).toBool(false);   /* 默认关（用户 2026-12-12 口径） */
    c.showPin = win.value(QStringLiteral("显示置顶")).toBool(true);
    c.taskbarIcon = win.value(QStringLiteral("任务栏图标")).toBool(true);
    c.driveBar = int(win.value(QStringLiteral("驱动器进度条")).toDouble(1));
    c.rowHover = win.value(QStringLiteral("悬停高亮")).toBool(true);
    c.rowHoverFade = win.value(QStringLiteral("悬停残影")).toBool(false);
    c.openHide = win.value(QStringLiteral("打开后隐藏")).toBool(false);
    c.asyncOpen = win.value(QStringLiteral("异步打开")).toBool(true);
    c.elevation = win.value(QStringLiteral("打开提权")).toBool(true);
    c.openScore = SnapOpenScore(int(win.value(QStringLiteral("打开评分")).toDouble(2)));
    c.focusAction = int(win.value(QStringLiteral("失焦行为")).toDouble(0));
    c.appearPos = int(win.value(QStringLiteral("出现位置")).toDouble(0));
    c.defaultSel = int(win.value(QStringLiteral("默认选中")).toDouble(0));
    c.mouseOpen = qBound(0, int(win.value(QStringLiteral("鼠标打开")).toDouble(0)), 1);
    const QJsonObject hk = win.value(QStringLiteral("快捷键")).toObject();
    c.hotkeyMod = int(hk.value(QStringLiteral("修饰键")).toDouble(0));
    c.hotkeyVk = int(hk.value(QStringLiteral("虚拟键")).toDouble(0));
    const QJsonObject ms = win.value(QStringLiteral("搜索设置")).toObject();
    if (!ms.isEmpty()) {
        SearchMatchConfig& m = c.match;
        m.fullWidth = ms.value(QStringLiteral("匹配全角")).toBool(true);
        m.caseSensitive = ms.value(QStringLiteral("区分大小写")).toBool(false);
        m.homophone = int(ms.value(QStringLiteral("同音别字容错")).toDouble(2));
        m.pinyinExact = ms.value(QStringLiteral("拼音完整匹配")).toBool(false);
        m.emptyShowsAll = ms.value(QStringLiteral("搜索词为空时显示所有文件")).toBool(true);
        m.fullPinyin = ms.value(QStringLiteral("支持全拼")).toBool(true);
        m.star = ms.value(QStringLiteral("支持星号")).toBool(true);
        m.question = ms.value(QStringLiteral("支持问号")).toBool(true);
        m.initialPinyin = ms.value(QStringLiteral("支持首拼")).toBool(true);
        m.simpTrad = ms.value(QStringLiteral("简繁互搜")).toBool(true);
        m.englishAbbr = ms.value(QStringLiteral("英文混合缩写")).toBool(true);
    }
    c.sortField = win.value(QStringLiteral("排序字段")).toString();
    c.sortAsc = win.value(QStringLiteral("排序方向")).toBool(false);

    const QString view = win.value(QStringLiteral("视图")).toString(QStringLiteral("list"));
    c.viewMode = view == QStringLiteral("dense") ? 0 : view == QStringLiteral("details") ? 2
               : view == QStringLiteral("medium") ? 3 : view == QStringLiteral("large") ? 4 : 1;

    const QJsonObject fields = win.value(QStringLiteral("显示字段")).toObject();
    ColumnsApplyJson(c.columnsList, fields.value(QStringLiteral("列表")).toObject());
    ColumnsApplyJson(c.columnsDetails, fields.value(QStringLiteral("详情")).toObject());
    qInfo().noquote() << "配置:" << path << "预览" << c.preview << c.previewWidth << "视图" << c.viewMode
                      << "排序" << c.sortField << c.sortAsc
                      << "列" << c.columnsList.n << "/" << c.columnsDetails.n;
}

void LoadCustomModes(App* app) {
    if (!app) return;
    app->customModes.clear();
    const QJsonObject root = app->config.ReadAll();
    const QJsonArray arr = root.value(kCustomModesKey).toArray();
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        CustomMode m;
        m.id = o.value(QStringLiteral("标识")).toString();
        m.name = o.value(QStringLiteral("名称")).toString().trimmed();
        m.desc = o.value(QStringLiteral("简介")).toString();
        m.type = o.value(QStringLiteral("类型")).toString();
        m.tpl = o.value(QStringLiteral("模板")).toString();
        m.scope = o.value(QStringLiteral("作用范围")).toInt(0) == 1 ? 1 : 0;
        m.ownerName = m.scope == 1 ? o.value(QStringLiteral("窗口名称")).toString() : QString();
        /* 不信任手改文件：无标识/无名称/无模板的条目不进内存（与参照载入口径一致） */
        if (m.id.isEmpty() || m.name.isEmpty() || m.tpl.isEmpty()) continue;
        if (m.id.startsWith(QStringLiteral("p:"))) continue;   /* 插件运行时模式只活在本会话，绝不从配置复活 */
        if (app->customModes.size() >= 100) break;
        app->customModes.push_back(m);
    }
}

void LoadTagHistory(App* app) {
    if (!app) return;
    app->tagHistory.clear();
    const QJsonObject root = app->config.ReadAll();
    const QJsonObject hist = root.value(QStringLiteral("胶囊输入历史")).toObject();
    for (auto it = hist.begin(); it != hist.end(); ++it) {
        bool ok = false;
        const int dim = it.key().toInt(&ok);
        if (!ok || dim <= 0) continue;
        QVector<TagHistEntry> list;
        for (const QJsonValue& v : it.value().toArray()) {
            const QJsonObject o = v.toObject();
            TagHistEntry e;
            e.value = o.value(QStringLiteral("值")).toString();
            e.match = o.value(QStringLiteral("匹配")).toInt(-1);
            if (e.match < -1 || e.match > 1) e.match = -1;
            if (e.value.isEmpty()) continue;
            bool dup = false;
            for (const TagHistEntry& ex : list)
                if (ex.value.compare(e.value, Qt::CaseInsensitive) == 0) { dup = true; break; }
            if (dup) continue;
            list.push_back(e);
            if (list.size() >= 20) break;
        }
        if (!list.isEmpty()) app->tagHistory.insert(dim, list);
    }
}

void SaveTagHistory(App* app) {
    if (!app) return;
    QJsonObject hist;
    for (auto it = app->tagHistory.begin(); it != app->tagHistory.end(); ++it) {
        if (it.value().isEmpty()) continue;
        QJsonArray arr;
        for (const TagHistEntry& e : it.value()) {
            if (e.value.isEmpty()) continue;
            QJsonObject o;
            o.insert(QStringLiteral("值"), e.value);
            o.insert(QStringLiteral("匹配"), e.match);
            arr.push_back(o);
        }
        if (!arr.isEmpty()) hist.insert(QString::number(it.key()), arr);
    }
    QString err;
    if (!app->config.Update(QStringLiteral("胶囊输入历史"), [&](QJsonObject& root) {
            root.insert(QStringLiteral("胶囊输入历史"), hist);
        }, &err))
        qWarning().noquote() << err;
}

void LoadTagDimUser(App* app) {
    if (!app) return;
    app->dimUser.clear();
    const QJsonObject root = app->config.ReadAll();
    const QJsonObject tab = root.value(QStringLiteral("胶囊档位设置")).toObject();
    for (auto it = tab.begin(); it != tab.end(); ++it) {
        bool ok = false;
        const int dim = it.key().toInt(&ok);
        if (!ok || dim <= 0) continue;
        const QJsonObject o = it.value().toObject();
        App::TagDimUserOpt u;
        if (o.value(QStringLiteral("允许搜索记录")).isBool())
            u.history = o.value(QStringLiteral("允许搜索记录")).toBool() ? 1 : 0;
        if (o.value(QStringLiteral("默认展开待选项")).isBool())
            u.autoOpen = o.value(QStringLiteral("默认展开待选项")).toBool() ? 1 : 0;
        if (u.history < 0 && u.autoOpen < 0) continue;
        app->dimUser.insert(dim, u);
    }
}

void SaveTagDimUser(App* app) {
    if (!app) return;
    QJsonObject tab;
    for (auto it = app->dimUser.begin(); it != app->dimUser.end(); ++it) {
        QJsonObject o;
        if (it.value().history >= 0) o.insert(QStringLiteral("允许搜索记录"), it.value().history != 0);
        if (it.value().autoOpen >= 0) o.insert(QStringLiteral("默认展开待选项"), it.value().autoOpen != 0);
        if (!o.isEmpty()) tab.insert(QString::number(it.key()), o);
    }
    QString err;
    if (!app->config.Update(QStringLiteral("胶囊档位设置"), [&](QJsonObject& root) {
            if (tab.isEmpty()) root.remove(QStringLiteral("胶囊档位设置"));
            else root.insert(QStringLiteral("胶囊档位设置"), tab);
        }, &err))
        qWarning().noquote() << err;
}

void LoadPluginTagHistory(App* app) {
    if (!app) return;
    app->pluginTagHistory.clear();
    const QJsonObject root = app->config.ReadAll();
    const QJsonObject hist = root.value(QStringLiteral("插件标签历史")).toObject();
    for (auto it = hist.begin(); it != hist.end(); ++it) {
        if (!it.key().startsWith(QStringLiteral("p:"))) continue;
        QVector<TagHistEntry> list;
        for (const QJsonValue& v : it.value().toArray()) {
            const QJsonObject o = v.toObject();
            TagHistEntry e;
            e.value = o.value(QStringLiteral("值")).toString();
            e.match = o.value(QStringLiteral("匹配")).toInt(-1);
            if (e.match < -1 || e.match > 1) e.match = -1;
            e.type = o.value(QStringLiteral("类型")).toString();
            e.query = o.value(QStringLiteral("查询")).toString();
            if (e.value.isEmpty()) continue;
            bool dup = false;
            for (const TagHistEntry& ex : list)
                if (ex.value.compare(e.value, Qt::CaseInsensitive) == 0) { dup = true; break; }
            if (dup) continue;
            list.push_back(e);
            if (list.size() >= 20) break;
        }
        if (!list.isEmpty()) app->pluginTagHistory.insert(it.key(), list);
    }
}

void SavePluginTagHistory(App* app) {
    if (!app) return;
    QJsonObject hist;
    for (auto it = app->pluginTagHistory.begin(); it != app->pluginTagHistory.end(); ++it) {
        if (it.value().isEmpty()) continue;
        QJsonArray arr;
        for (const TagHistEntry& e : it.value()) {
            if (e.value.isEmpty()) continue;
            QJsonObject o;
            o.insert(QStringLiteral("值"), e.value);
            o.insert(QStringLiteral("匹配"), e.match);
            if (!e.type.isEmpty()) o.insert(QStringLiteral("类型"), e.type);
            if (!e.query.isEmpty()) o.insert(QStringLiteral("查询"), e.query);
            arr.push_back(o);
        }
        if (!arr.isEmpty()) hist.insert(it.key(), arr);
    }
    QString err;
    if (!app->config.Update(QStringLiteral("插件标签历史"), [&](QJsonObject& root) {
            if (hist.isEmpty()) root.remove(QStringLiteral("插件标签历史"));
            else root.insert(QStringLiteral("插件标签历史"), hist);
        }, &err))
        qWarning().noquote() << err;
}

void LoadPluginTagUser(App* app) {
    if (!app) return;
    app->pluginTagUser.clear();
    const QJsonObject root = app->config.ReadAll();
    const QJsonObject tab = root.value(QStringLiteral("插件标签档位设置")).toObject();
    for (auto it = tab.begin(); it != tab.end(); ++it) {
        if (!it.key().startsWith(QStringLiteral("p:"))) continue;
        const QJsonObject o = it.value().toObject();
        App::TagDimUserOpt u;
        if (o.value(QStringLiteral("允许搜索记录")).isBool())
            u.history = o.value(QStringLiteral("允许搜索记录")).toBool() ? 1 : 0;
        if (o.value(QStringLiteral("默认展开待选项")).isBool())
            u.autoOpen = o.value(QStringLiteral("默认展开待选项")).toBool() ? 1 : 0;
        if (o.value(QStringLiteral("允许缓存数据")).isBool())
            u.cache = o.value(QStringLiteral("允许缓存数据")).toBool() ? 1 : 0;
        if (u.history < 0 && u.autoOpen < 0 && u.cache < 0) continue;
        app->pluginTagUser.insert(it.key(), u);
    }
}

void SavePluginTagUser(App* app) {
    if (!app) return;
    QJsonObject tab;
    for (auto it = app->pluginTagUser.begin(); it != app->pluginTagUser.end(); ++it) {
        QJsonObject o;
        if (it.value().history >= 0) o.insert(QStringLiteral("允许搜索记录"), it.value().history != 0);
        if (it.value().autoOpen >= 0) o.insert(QStringLiteral("默认展开待选项"), it.value().autoOpen != 0);
        if (it.value().cache >= 0) o.insert(QStringLiteral("允许缓存数据"), it.value().cache != 0);
        if (!o.isEmpty()) tab.insert(it.key(), o);
    }
    QString err;
    if (!app->config.Update(QStringLiteral("插件标签档位设置"), [&](QJsonObject& root) {
            if (tab.isEmpty()) root.remove(QStringLiteral("插件标签档位设置"));
            else root.insert(QStringLiteral("插件标签档位设置"), tab);
        }, &err))
        qWarning().noquote() << err;
}

void SaveCustomModes(App* app) {
    if (!app) return;
    QJsonArray arr;
    for (const CustomMode& m : app->customModes) {
        if (m.id.startsWith(QStringLiteral("p:"))) continue;   /* 运行时插件模式不落盘（会话级） */
        QJsonObject o;
        o.insert(QStringLiteral("标识"), m.id);
        o.insert(QStringLiteral("名称"), m.name);
        o.insert(QStringLiteral("简介"), m.desc);
        o.insert(QStringLiteral("类型"), m.type);
        o.insert(QStringLiteral("模板"), m.tpl);
        o.insert(QStringLiteral("作用范围"), m.scope);
        if (m.scope == 1) o.insert(QStringLiteral("窗口名称"), m.ownerName);
        arr.push_back(o);
    }
    QString err;
    if (!app->config.Update(kCustomModesKey, [&](QJsonObject& root) {
            root.insert(kCustomModesKey, arr);
        }, &err))
        qWarning().noquote() << err;
}

void LoadGuideDismissed(App* app) {
    if (!app) return;
    app->guideDismissed = app->config.Value(QStringLiteral("新手引导不再提示")).toBool(false);
}

void SaveGuideDismissed(bool v) {
    QString err;
    if (!App::Get().config.Update(QStringLiteral("新手引导不再提示"), [v](QJsonObject& root) {
        root.insert(QStringLiteral("新手引导不再提示"), v);
    }, &err))
        qWarning().noquote() << err;
}

static QStringList ReadPrefKeys(const QJsonArray& arr) {
    QStringList out;
    for (const QJsonValue& v : arr) {
        const QString k = v.toString();
        if (k.isEmpty() || out.contains(k)) continue;
        out.push_back(k);
        if (out.size() >= 512) break;   /* 手改文件不信任：上限同侧栏可见分组量级 */
    }
    return out;
}

void LoadPluginSidebarPrefs(App* app) {
    if (!app) return;
    const QJsonObject root = app->config.ReadAll();
    app->pluginSidebarOrder = ReadPrefKeys(root.value(QStringLiteral("侧栏分组顺序")).toArray());
    app->pluginSidebarFolded = ReadPrefKeys(root.value(QStringLiteral("侧栏分组折叠")).toArray());
}

void SavePluginSidebarPrefs(const QStringList& order, const QStringList& folded) {
    QString err;
    if (!App::Get().config.Update(QStringLiteral("插件侧栏偏好"), [&](QJsonObject& root) {
        QJsonArray orderArr;
        for (const QString& k : order)
            if (!k.isEmpty()) orderArr.push_back(k);
        QJsonArray foldedArr;
        for (const QString& k : folded)
            if (!k.isEmpty()) foldedArr.push_back(k);
        if (orderArr.isEmpty()) root.remove(QStringLiteral("侧栏分组顺序"));
        else root.insert(QStringLiteral("侧栏分组顺序"), orderArr);
        if (foldedArr.isEmpty()) root.remove(QStringLiteral("侧栏分组折叠"));
        else root.insert(QStringLiteral("侧栏分组折叠"), foldedArr);
    }, &err))
        qWarning().noquote() << err;
}

void LoadPluginMarketPrefs(App* app) {
    if (!app) return;
    const QJsonObject root = app->config.ReadAll();
    app->pluginMarketFolded = ReadPrefKeys(root.value(QStringLiteral("商城配置分组折叠")).toArray());
}

void SavePluginMarketPrefs(const QStringList& folded) {
    QString err;
    if (!App::Get().config.Update(QStringLiteral("商城配置分组折叠"), [&](QJsonObject& root) {
        QJsonArray arr;
        for (const QString& k : folded)
            if (!k.isEmpty()) arr.push_back(k);
        if (arr.isEmpty()) root.remove(QStringLiteral("商城配置分组折叠"));
        else root.insert(QStringLiteral("商城配置分组折叠"), arr);
    }, &err))
        qWarning().noquote() << err;
}

} // namespace xjs
