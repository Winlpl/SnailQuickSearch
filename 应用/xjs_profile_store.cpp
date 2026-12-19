#include "xjs_app.h"
#include "xjs_path.h"
#include "xjs_dims.h"
#include "xjs_text_edit.h"

/*
 * xjs_profile_store.cpp — 窗口档案（qt_windows.json）的唯一读写实现
 *
 * 【职责】把 WindowProfile 与 JSON 互转、首次载入、整份原子保存。
 *        不参与窗口生命周期，不弹 UI，不决定默认窗口行为。
 * 【键名】档案读写只认中文键；旧英文档案不再兼容，缺键按默认值载入。
 */
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QtDebug>

namespace xjs {

namespace {

QString ProfilesPath() {
    return XjsPathJoin(DataDir(), QStringLiteral("qt_windows.json"));
}

/* 硬件/手改档案可能带不可见空白；名称口径与参照 XjsTrimWs 默认集一致：
   只去首尾空格、制表、CR、LF，不碰全角空格等正文可见字符。 */
QString TrimProfileName(const QString& raw) {
    int begin = 0;
    int end = raw.size();
    auto trimmable = [](QChar c) {
        return c == QLatin1Char(' ') || c == QLatin1Char('\t') ||
               c == QLatin1Char('\r') || c == QLatin1Char('\n');
    };
    while (begin < end && trimmable(raw.at(begin))) ++begin;
    while (end > begin && trimmable(raw.at(end - 1))) --end;
    return raw.mid(begin, end - begin);
}

/* 手改档案可能出现重名；UI 的新建/改名都禁止重名。保留全部档案，
   后续同名追加 " (2)" / " (3)"，并守住 RenameAt 的 40 字上限。
   截断走 xjs::text::TruncateUtf16：不能把 emoji 的高代理留在名字末尾。 */
QString UniqueProfileName(QString base, const QSet<QString>& used) {
    if (base.isEmpty()) base = QStringLiteral("窗口");
    if (!used.contains(base)) return base;
    if (base == QStringLiteral("默认窗口")) {
        base = QStringLiteral("窗口");
        if (!used.contains(base)) return base;
    }
    for (int n = 2;; ++n) {
        const QString suffix = QStringLiteral(" (%1)").arg(n);
        const QString candidate = xjs::text::TruncateUtf16(base, 40 - suffix.size()) + suffix;
        if (!used.contains(candidate)) return candidate;
    }
}

/* 档案键名统一中文。参数按 UTF-8 窄串传，转成 QString 后再查表；
   不再接受旧英文键，缺键时由调用方保留默认值。 */
QString Zh(const char* key) {
    return QString::fromUtf8(key);
}

/* 每窗配置 → JSON，落盘键全部中文。 */
QJsonObject CfgToJson(const AppWindowConfig& c) {
    QJsonObject o;
    o.insert(QStringLiteral("预览"), c.preview);
    o.insert(QStringLiteral("预览宽度"), c.previewWidth);
    o.insert(QStringLiteral("媒体静音"), c.mediaMute);
    o.insert(QStringLiteral("媒体音量"), c.mediaVolume);
    o.insert(QStringLiteral("视图模式"), c.viewMode);
    o.insert(QStringLiteral("搜索模式"), c.searchMode);
    o.insert(QStringLiteral("时间显示方式"), c.timeStyle);
    o.insert(QStringLiteral("显示筛选框"), c.showFilter);
    o.insert(QStringLiteral("筛选框位置"), c.filterMode);
    o.insert(QStringLiteral("显示状态栏"), c.showStatus);
    o.insert(QStringLiteral("显示侧栏"), c.showSidebar);
    o.insert(QStringLiteral("侧栏宽度"), c.sidebarWidth);
    o.insert(QStringLiteral("控制按钮"), c.ctrlStyle);
    o.insert(QStringLiteral("极简控制菜单"), c.minimalCtrl);
    o.insert(QStringLiteral("原生右键菜单"), c.nativeCtxMenu);
    o.insert(QStringLiteral("显示置顶"), c.showPin);
    o.insert(QStringLiteral("任务栏图标"), c.taskbarIcon);
    o.insert(QStringLiteral("搜索拖拽窗口"), c.searchDragWindow);
    o.insert(QStringLiteral("失焦暗化"), c.dimInactive);
    o.insert(QStringLiteral("窗口置顶"), c.topmost);
    o.insert(QStringLiteral("驱动器进度条"), c.driveBar);
    o.insert(QStringLiteral("默认选中"), c.defaultSel);
    o.insert(QStringLiteral("鼠标打开"), c.mouseOpen);
    o.insert(QStringLiteral("悬停高亮"), c.rowHover);
    o.insert(QStringLiteral("悬停残影"), c.rowHoverFade);
    o.insert(QStringLiteral("打开后隐藏"), c.openHide);
    o.insert(QStringLiteral("异步打开"), c.asyncOpen);
    o.insert(QStringLiteral("打开提权"), c.elevation);
    o.insert(QStringLiteral("打开评分"), c.openScore);
    o.insert(QStringLiteral("失焦行为"), c.focusAction);
    o.insert(QStringLiteral("出现位置"), c.appearPos);
    o.insert(QStringLiteral("新建填充"), c.createFill);
    o.insert(QStringLiteral("新建关键词"), c.createKeyword);
    o.insert(QStringLiteral("上次搜索"), c.lastSearch);
    o.insert(QStringLiteral("快捷键修饰键"), c.hotkeyMod);
    o.insert(QStringLiteral("快捷键虚拟键"), c.hotkeyVk);
    o.insert(QStringLiteral("排序字段"), c.sortField);
    o.insert(QStringLiteral("排序方向"), c.sortAsc);
    /* 搜索范围（每窗档案条目，键名同参照 K_SCOPEON/K_SCOPE；没设置过就不写，
       启动时才能区分“沿用进程级默认”与“用户显式清空”）。 */
    if (c.scopeDefined) {
        o.insert(QStringLiteral("搜索范围启用"), c.scopeOn);
        if (!c.scope.isEmpty()) o.insert(QStringLiteral("搜索范围"), c.scope);
    }
    /* 显示字段（每窗列布局；键名同参照窗口条目：{列表:{顺序/宽度/弹性/显隐},详情:{...}}） */
    {
        QJsonObject co;
        co.insert(QStringLiteral("列表"), ColumnsToJson(c.columnsList));
        co.insert(QStringLiteral("详情"), ColumnsToJson(c.columnsDetails));
        o.insert(QStringLiteral("显示字段"), co);
    }
    o.insert(QStringLiteral("皮肤"), c.skinName);
    o.insert(QStringLiteral("语言"), c.language);
    o.insert(QStringLiteral("页面缩放"), c.uiZoom);
    QJsonObject m;
    m.insert(QStringLiteral("匹配全角"), c.match.fullWidth);
    m.insert(QStringLiteral("区分大小写"), c.match.caseSensitive);
    m.insert(QStringLiteral("同音别字容错"), c.match.homophone);
    m.insert(QStringLiteral("拼音完整匹配"), c.match.pinyinExact);
    m.insert(QStringLiteral("搜索词为空时显示所有文件"), c.match.emptyShowsAll);
    m.insert(QStringLiteral("支持全拼"), c.match.fullPinyin);
    m.insert(QStringLiteral("支持星号"), c.match.star);
    m.insert(QStringLiteral("支持问号"), c.match.question);
    m.insert(QStringLiteral("支持首拼"), c.match.initialPinyin);
    m.insert(QStringLiteral("简繁互搜"), c.match.simpTrad);
    m.insert(QStringLiteral("英文混合缩写"), c.match.englishAbbr);
    o.insert(QStringLiteral("搜索设置"), m);
    /* 搜索历史（每窗档案条目，参照"窗口条目内 搜索历史"对象 {模式名:[词条]}；空档不写键） */
    static const char* kHistModes[5] = { "通配符", "正则", "SQL", "Lua 过滤", "Lua 执行" };
    QJsonObject hist;
    for (int m2 = 0; m2 < 5; ++m2) {
        if (!c.history[m2].isEmpty())
            hist.insert(QString::fromUtf8(kHistModes[m2]), QJsonArray::fromStringList(c.history[m2]));
    }
    if (!hist.isEmpty()) o.insert(QStringLiteral("搜索历史"), hist);
    return o;
}

void CfgFromJson(const QJsonObject& o, AppWindowConfig* c) {
    auto b = [&](const char* key, bool AppWindowConfig::*field) {
        const QJsonValue v = o.value(Zh(key));
        if (!v.isUndefined()) c->*field = v.toBool();
    };
    auto i = [&](const char* key, int AppWindowConfig::*field) {
        const QJsonValue v = o.value(Zh(key));
        if (!v.isUndefined()) c->*field = int(v.toDouble());
    };
    /* 每窗列集基线 = 内置默认；档案没有"显示字段"（老档案）时保持默认，不落成空列集 */
    c->columnsList = DefaultColumns(true);
    c->columnsDetails = DefaultColumns(false);
    if (o.contains(QStringLiteral("显示字段"))) {
        const QJsonObject co = o.value(QStringLiteral("显示字段")).toObject();
        ColumnsApplyJson(c->columnsList, co.value(QStringLiteral("列表")).toObject());
        ColumnsApplyJson(c->columnsDetails, co.value(QStringLiteral("详情")).toObject());
    }
    b("预览", &AppWindowConfig::preview);
    i("预览宽度", &AppWindowConfig::previewWidth);
    b("媒体静音", &AppWindowConfig::mediaMute);
    i("媒体音量", &AppWindowConfig::mediaVolume);
    i("视图模式", &AppWindowConfig::viewMode);
    i("搜索模式", &AppWindowConfig::searchMode);
    i("时间显示方式", &AppWindowConfig::timeStyle);
    b("显示筛选框", &AppWindowConfig::showFilter);
    const QJsonValue fm = o.value(QStringLiteral("筛选框位置"));
    if (!fm.isUndefined()) {
        c->filterMode = qBound(0, int(fm.toDouble()), 2);
    } else {
        c->filterMode = c->showFilter ? 1 : 0;   /* 只有布尔时：开=标题栏，关=不显示 */
    }
    c->showFilter = c->filterMode != 0;
    b("显示状态栏", &AppWindowConfig::showStatus);
    b("显示侧栏", &AppWindowConfig::showSidebar);
    i("侧栏宽度", &AppWindowConfig::sidebarWidth);
    i("控制按钮", &AppWindowConfig::ctrlStyle);
    c->ctrlStyle = qBound(0, c->ctrlStyle, 3);
    b("极简控制菜单", &AppWindowConfig::minimalCtrl);
    b("原生右键菜单", &AppWindowConfig::nativeCtxMenu);
    b("显示置顶", &AppWindowConfig::showPin);
    if (!c->showPin) c->topmost = false;   /* 图钉藏了就不留“看不见的置顶” */
    b("任务栏图标", &AppWindowConfig::taskbarIcon);
    b("搜索拖拽窗口", &AppWindowConfig::searchDragWindow);
    b("失焦暗化", &AppWindowConfig::dimInactive);
    b("窗口置顶", &AppWindowConfig::topmost);
    i("驱动器进度条", &AppWindowConfig::driveBar);
    i("默认选中", &AppWindowConfig::defaultSel);
    i("鼠标打开", &AppWindowConfig::mouseOpen);
    b("悬停高亮", &AppWindowConfig::rowHover);
    b("悬停残影", &AppWindowConfig::rowHoverFade);
    b("打开后隐藏", &AppWindowConfig::openHide);
    b("异步打开", &AppWindowConfig::asyncOpen);
    b("打开提权", &AppWindowConfig::elevation);
    i("打开评分", &AppWindowConfig::openScore);
    i("失焦行为", &AppWindowConfig::focusAction);
    i("出现位置", &AppWindowConfig::appearPos);
    i("新建填充", &AppWindowConfig::createFill);
    const QJsonValue ck = o.value(QStringLiteral("新建关键词"));
    if (!ck.isUndefined()) c->createKeyword = ck.toString();
    const QJsonValue ls = o.value(QStringLiteral("上次搜索"));
    if (!ls.isUndefined()) c->lastSearch = ls.toString();
    i("快捷键修饰键", &AppWindowConfig::hotkeyMod);
    i("快捷键虚拟键", &AppWindowConfig::hotkeyVk);
    const QJsonValue sf = o.value(QStringLiteral("排序字段"));
    if (!sf.isUndefined()) c->sortField = sf.toString();
    b("排序方向", &AppWindowConfig::sortAsc);
    if (o.contains(QStringLiteral("搜索范围启用")) || o.contains(QStringLiteral("搜索范围"))) {
        c->scopeDefined = true;
        if (o.contains(QStringLiteral("搜索范围启用")))
            c->scopeOn = o.value(QStringLiteral("搜索范围启用")).toBool();
        if (o.contains(QStringLiteral("搜索范围")))
            c->scope = o.value(QStringLiteral("搜索范围")).toArray();
        if (c->scope.isEmpty()) c->scopeOn = false;
    }
    const QJsonValue skin = o.value(QStringLiteral("皮肤"));
    if (!skin.isUndefined()) c->skinName = skin.toString();
    const QJsonValue lang = o.value(QStringLiteral("语言"));
    if (!lang.isUndefined()) c->language = lang.toString();
    i("页面缩放", &AppWindowConfig::uiZoom);
    c->uiZoom = qBound(5, c->uiZoom, 20);   /* 手改档案不越界（与 XjsApplyZoom 同夹取） */
    /* 枚举/尺寸与界面层同一组边界：档案模型先收敛，别把越界值再传给布局。 */
    c->previewWidth = qBound(dims::kPreviewMinW, c->previewWidth, dims::kPreviewDefW * 3);
    c->mediaVolume = qBound(0, c->mediaVolume, 100);
    c->sidebarWidth = qBound(dims::kSidebarMinW, c->sidebarWidth, dims::kSidebarMaxW);
    c->viewMode = qBound(0, c->viewMode, 4);
    c->searchMode = qBound(0, c->searchMode, 4);
    c->timeStyle = qBound(0, c->timeStyle, 2);
    c->driveBar = qBound(0, c->driveBar, 2);
    c->defaultSel = qBound(0, c->defaultSel, 1);
    c->mouseOpen = qBound(0, c->mouseOpen, 1);
    c->focusAction = qBound(0, c->focusAction, 2);
    c->appearPos = qBound(0, c->appearPos, 11);
    c->createFill = qBound(0, c->createFill, 2);
    const QJsonValue msValue = o.value(QStringLiteral("搜索设置"));
    const QJsonObject m = msValue.toObject();
    if (!m.isEmpty()) {
        auto mb = [&](const char* key, bool SearchMatchConfig::*field) {
            const QJsonValue v = m.value(Zh(key));
            if (!v.isUndefined()) (c->match).*field = v.toBool();
        };
        auto mi = [&](const char* key, int SearchMatchConfig::*field) {
            const QJsonValue v = m.value(Zh(key));
            if (!v.isUndefined()) (c->match).*field = int(v.toDouble());
        };
        mb("匹配全角", &SearchMatchConfig::fullWidth);
        mb("区分大小写", &SearchMatchConfig::caseSensitive);
        mi("同音别字容错", &SearchMatchConfig::homophone);
        mb("拼音完整匹配", &SearchMatchConfig::pinyinExact);
        mb("搜索词为空时显示所有文件", &SearchMatchConfig::emptyShowsAll);
        mb("支持全拼", &SearchMatchConfig::fullPinyin);
        mb("支持星号", &SearchMatchConfig::star);
        mb("支持问号", &SearchMatchConfig::question);
        mb("支持首拼", &SearchMatchConfig::initialPinyin);
        mb("简繁互搜", &SearchMatchConfig::simpTrad);
        mb("英文混合缩写", &SearchMatchConfig::englishAbbr);
    }
    /* 搜索历史（对象形态逐档读；不信任手改文件——去重 + 截上限） */
    static const char* kHistModes[5] = { "通配符", "正则", "SQL", "Lua 过滤", "Lua 执行" };
    const QJsonObject hist = o.value(QStringLiteral("搜索历史")).toObject();
    for (int m2 = 0; m2 < 5; ++m2) {
        c->history[m2].clear();
        const QJsonArray a = hist.value(QString::fromUtf8(kHistModes[m2])).toArray();
        for (const QJsonValue& v : a) {
            const QString t = v.toString();
            if (t.isEmpty()) continue;
            if (!c->history[m2].contains(t)) c->history[m2].push_back(t);
        }
        while (c->history[m2].size() > 1000) c->history[m2].removeLast();
    }
}

} // namespace

void ProfileStore::EnsureLoaded() {
    if (m_loaded) return;
    m_loaded = true;
    const QString 路径 = ProfilesPath();
    /* 文件存在但读不出来/解析失败时不写回：保留原档案，避免坏文件被 main 覆盖。 */
    bool 可写回 = !QFileInfo::exists(路径);
    QFile f(路径);
    if (f.open(QIODevice::ReadOnly)) {
        const QByteArray 原始 = f.readAll();
        f.close();   /* 必须先关读句柄；Windows 上 QSaveFile 替换被打开的文件会失败。 */
        QJsonParseError pe{};
        const QJsonDocument doc = QJsonDocument::fromJson(原始, &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            qWarning().noquote() << "窗口档案解析失败，保留原文件:" << 路径 << pe.errorString();
            可写回 = false;
        } else {
            const QJsonValue wv = doc.object().value(QStringLiteral("窗口"));
            if (!wv.isArray()) {
                qWarning().noquote() << "窗口档案缺少窗口数组，保留原文件:" << 路径;
                可写回 = false;
            } else {
                const QJsonArray a = wv.toArray();
                可写回 = true;   /* 合法档案：读句柄已关，可安全规范化写回（补 main 等）。 */
                QSet<QString> 已见id;
                QSet<QString> 已用名称;
                已用名称.insert(QStringLiteral("默认窗口"));   /* main 的保留名，先占位 */
                bool 已见快速启动 = false;
                for (const QJsonValue& v : a) {
                    const QJsonObject o = v.toObject();
                    WindowProfile p;
                    p.id = o.value(QStringLiteral("标识")).toString();
                    p.name = TrimProfileName(o.value(QStringLiteral("名称")).toString());
                    /* 与 RenameAt 的 40 字上限同一口径：手改档案也不能把超长名带进界面。
                       TruncateUtf16 保证末尾不会留下半个代理对。 */
                    p.name = xjs::text::TruncateUtf16(p.name, 40);
                    if (p.id.isEmpty() || 已见id.contains(p.id)) continue;
                    已见id.insert(p.id);
                    if (p.name.isEmpty()) p.name = QStringLiteral("窗口");
                    p.quickLaunch = o.value(QStringLiteral("快速启动")).toBool(false);
                    const QJsonValue cfgValue = o.value(QStringLiteral("窗口配置"));
                    if (cfgValue.isObject()) {
                        CfgFromJson(cfgValue.toObject(), &p.cfg);
                        p.cfgValid = true;
                    }
                    const int w = o.value(QStringLiteral("宽")).toInt(0);
                    const int h = o.value(QStringLiteral("高")).toInt(0);
                    if (w > 0 && h > 0)
                        p.rect = QRect(o.value(QStringLiteral("横坐标")).toInt(0),
                                       o.value(QStringLiteral("纵坐标")).toInt(0), w, h);
                    if (p.id == QStringLiteral("main")) {
                        p.name = QStringLiteral("默认窗口");
                        p.quickLaunch = false;   /* 主档不能占快速启动标记（服务从槽 1 起查）。 */
                    } else {
                        p.name = UniqueProfileName(p.name, 已用名称);
                        if (p.quickLaunch) {
                            if (已见快速启动) p.quickLaunch = false;
                            else 已见快速启动 = true;
                        }
                    }
                    已用名称.insert(p.name);
                    m_items.push_back(p);
                }
            }
        }
    }
    int mainIdx = -1;
    for (int i = 0; i < m_items.size(); ++i) {
        if (m_items[i].id == QStringLiteral("main")) {
            mainIdx = i;
            break;
        }
    }
    if (mainIdx < 0) {
        WindowProfile p;
        p.id = QStringLiteral("main");
        p.name = QStringLiteral("默认窗口");
        m_items.prepend(p);
    } else if (mainIdx != 0) {
        m_items.move(mainIdx, 0);   /* 合法档案里 main 不必在首项；移到首位而不是补第二个。 */
    }
    m_canWrite = 可写回;
    if (可写回) Save();
}

QStringList ProfileStore::Names() {
    EnsureLoaded();
    QStringList out;
    for (const WindowProfile& p : m_items) out << p.name;
    return out;
}

int ProfileStore::IndexOfId(const QString& id) {
    EnsureLoaded();
    for (int i = 0; i < m_items.size(); ++i)
        if (m_items[i].id == id) return i;
    return -1;
}

int ProfileStore::HotkeyModAt(int idx) {
    EnsureLoaded();
    if (idx < 0 || idx >= m_items.size() || !m_items[idx].cfgValid) return 0;
    return m_items[idx].cfg.hotkeyMod;
}

int ProfileStore::HotkeyVkAt(int idx) {
    EnsureLoaded();
    if (idx < 0 || idx >= m_items.size() || !m_items[idx].cfgValid) return 0;
    return m_items[idx].cfg.hotkeyVk;
}

bool ProfileStore::RenameAt(int idx, const QString& rawName, ProfileRenameError* error) {
    EnsureLoaded();
    auto fail = [error](ProfileRenameError why) {
        if (error) *error = why;
        return false;
    };
    if (idx <= 0 || idx >= m_items.size()) return fail(ProfileRenameError::ReservedSlot);

    QString name = TrimProfileName(rawName);
    if (name.isEmpty()) return fail(ProfileRenameError::EmptyName);
    if (name == QStringLiteral("默认窗口")) return fail(ProfileRenameError::ReservedName);
    if (name.size() > 40) return fail(ProfileRenameError::TooLong);
    for (int i = 0; i < m_items.size(); ++i) {
        if (i != idx && m_items[i].name == name) return fail(ProfileRenameError::Duplicate);
    }
    m_items[idx].name = name;
    if (error) *error = ProfileRenameError::None;
    return true;
}

void ProfileStore::Save() {
    if (!m_loaded) {
        /* 未载入直接落盘会把现有档案覆盖成只有 main；先载入，载入成功时自身会保存。 */
        EnsureLoaded();
        return;
    }
    if (!m_canWrite) {
        qWarning().noquote() << "窗口档案不可写，跳过保存:" << ProfilesPath();
        return;
    }
    QJsonArray a;
    for (const WindowProfile& p : m_items) {
        QJsonObject o;
        o.insert(QStringLiteral("标识"), p.id);
        o.insert(QStringLiteral("名称"), p.name);
        if (p.rect.isValid()) {
            o.insert(QStringLiteral("横坐标"), p.rect.x());
            o.insert(QStringLiteral("纵坐标"), p.rect.y());
            o.insert(QStringLiteral("宽"), p.rect.width());
            o.insert(QStringLiteral("高"), p.rect.height());
        }
        if (p.cfgValid) o.insert(QStringLiteral("窗口配置"), CfgToJson(p.cfg));
        if (p.quickLaunch) o.insert(QStringLiteral("快速启动"), true);
        a.push_back(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("窗口"), a);
    QSaveFile f(ProfilesPath());
    if (!f.open(QIODevice::WriteOnly)) {
        qWarning().noquote() << "保存窗口档案失败:" << f.fileName();
        return;
    }
    const QByteArray 内容 = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (f.write(内容) != 内容.size()) {
        qWarning().noquote() << "保存窗口档案不完整:" << f.fileName();
        f.cancelWriting();
        return;
    }
    if (!f.commit())
        qWarning().noquote() << "提交窗口档案失败:" << f.fileName();
}

} // namespace xjs
