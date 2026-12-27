/*
 * xjs_qt_plugin_window_port.cpp — 插件宿主访问宿主窗口的 Qt 实现
 *
 * 铁律：插件宿主不得 include 本文件或任何界面头；本文件把协议 JSON、
 * 布局命中、设置窗/商城动作全部收在自己这一层。
 */
#include "xjs_qt_plugin_window_port.h"
#include "xjs_url_protocol.h"

#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMimeData>
#include <QPixmap>
#include <QUrl>
#include <QWidget>

#include "xjs_app.h"
#include "xjs_chrome.h"
#include "xjs_columns.h"
#include "xjs_dims.h"
#include "xjs_host_window.h"
#include "xjs_host_window_registry.h"
#include "xjs_i18n.h"
#include "xjs_market_window.h"
#include "xjs_menu.h"
#include "xjs_path_rule.h"
#include "xjs_plugin_host.h"
#include "xjs_search_window.h"
#include "xjs_skin.h"
#include "xjs_tags.h"
#include "xjs_tray_service.h"
#include "xjs_virtual_mouse.h"
#include "xjs_window_token_registry.h"
#include "xunjieso.h"

namespace xjs {
namespace {

QString ViewName(int view) {
    switch (view) {
    case 0: return QStringLiteral("dense");
    case 1: return QStringLiteral("list");
    case 2: return QStringLiteral("details");
    case 3: return QStringLiteral("medium");
    case 4: return QStringLiteral("large");
    default: return QStringLiteral("list");
    }
}
int ViewIndex(const QString& name) {
    if (name == QLatin1String("dense") || name == QStringLiteral("严密")) return 0;
    if (name == QLatin1String("list") || name == QStringLiteral("紧凑")) return 1;
    if (name == QLatin1String("details") || name == QStringLiteral("详情")) return 2;
    /* 网格两档：ViewName 早就回 medium/large，这里漏了反向映射，导致
       SDK/MCP 的「视图」参数对 3/4 报非法（菜单与配置路径不受影响）。 */
    if (name == QLatin1String("medium") || name == QStringLiteral("中等图标")) return 3;
    if (name == QLatin1String("large") || name == QStringLiteral("大图标")) return 4;
    return -1;
}
/* 与核心 LoadLanguage 的拒绝口径对齐：文件可开、合法 JSON 对象、至少一个字符串键。
   校验段用它「试读」，避免设置一批里皮肤/缩放已改、语言包坏才半途失败。 */
bool LanguageFileReadable(const QString& path) {
    if (path.isEmpty()) return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) return false;
    const QJsonObject o = doc.object();
    for (auto it = o.begin(); it != o.end(); ++it)
        if (it.value().isString()) return true;
    return false;
}
QString ModeName(int mode) {
    switch (mode) {
    case 0: return QStringLiteral("wildcard");
    case 1: return QStringLiteral("regex");
    case 2: return QStringLiteral("sql");
    case 3: return QStringLiteral("lua");
    case 4: return QStringLiteral("lua-exec");
    default: return QStringLiteral("wildcard");
    }
}
int ModeIndex(const QString& name) {
    if (name.isEmpty() || name == QLatin1String("wildcard") || name == QStringLiteral("通配符")) return 0;
    if (name == QLatin1String("regex") || name == QStringLiteral("正则")) return 1;
    if (name == QLatin1String("sql")) return 2;
    if (name == QLatin1String("lua")) return 3;
    if (name == QLatin1String("lua-exec")) return 4;
    return -1;
}

QByteArray JsonBytes(const QJsonObject& o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}
QByteArray JsonBytes(const QJsonArray& a) {
    return QJsonDocument(a).toJson(QJsonDocument::Compact);
}

QByteArray GrabPng(QWidget* w, int* wOut, int* hOut) {
    if (!w) return {};
    QPixmap pm = w->grab();
    if (pm.isNull()) return {};
    VirtualMouse::Instance().PaintOntoPixmap(&pm, w);
    if (wOut) *wOut = pm.width();
    if (hOut) *hOut = pm.height();
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    pm.save(&buf, "PNG");
    return bytes;
}

XjsHostWindow* MainHost(XjsWindowToken token) {
    if (token) {
        XjsHostWindow* w = static_cast<XjsHostWindow*>(
            WindowTokenRegistry::Instance().Find(token));
        if (w) return w;
    }
    for (XjsHostWindow* w : HostWindowRegistry::Instance().All())
        if (w->ProfileId() == QLatin1String("main")) return w;
    QVector<XjsHostWindow*> all = HostWindowRegistry::Instance().All();
    return all.isEmpty() ? nullptr : all.first();
}

} // namespace

XjsHostWindow* QtPluginWindowPort::Host(XjsWindowToken token) const {
    /* SDK 口径：窗口令牌 0 = 主窗。这里保持同一语义，别让 0 变成“不存在”。 */
    if (!token) return MainHost(0);
    return static_cast<XjsHostWindow*>(WindowTokenRegistry::Instance().Find(token));
}

bool QtPluginWindowPort::HasWindow(XjsWindowToken token) const {
    return Host(token) != nullptr;
}

QVector<PluginWindowInfo> QtPluginWindowPort::Windows() const {
    QVector<PluginWindowInfo> out;
    for (XjsHostWindow* w : HostWindowRegistry::Instance().All()) {
        if (!w) continue;
        PluginWindowInfo info;
        info.token = w->PluginToken();
        info.name = w->ProfileName();
        info.profileId = w->ProfileId();
        info.profileSlot = w->PluginProfileSlotText().toInt();
        info.nativeHandle = quintptr(w->winId());
        out.push_back(info);
    }
    return out;
}

XjsWindowToken QtPluginWindowPort::FindByNative(quintptr nativeHandle) const {
    for (XjsHostWindow* w : HostWindowRegistry::Instance().All()) {
        if (w && quintptr(w->winId()) == nativeHandle) return w->PluginToken();
    }
    return 0;
}

XjsWindowToken QtPluginWindowPort::CreateWindowForPlugin(XjsWindowToken inheritFrom, const QString& name) {
    XjsHostWindow* base = Host(inheritFrom);
    if (!base) base = MainHost(0);
    if (!base) return 0;
    if (!name.isEmpty()) {
        for (XjsHostWindow* w : HostWindowRegistry::Instance().All()) {
            if (w && w->ProfileName() == name) return w->PluginToken();
        }
    }
    /* 插件专用窗共享主引擎的数据库，只建自己的结果对象：不再复制/加载 xjs_db.dat。
       旧宿主 OpenNew 也走全局引擎，插件感知不到“数据库加载”这一层。 */
    XjsHostWindow* w = base->DevNewWindow(true);
    if (!w) return 0;
    if (!name.isEmpty()) w->ApplyProfileName(name);
    return w->PluginToken();
}

QJsonObject QtPluginWindowPort::StateJson(XjsWindowToken token) {
    XjsHostWindow* h = Host(token);
    if (!h) return {};
    const XjsSearchWindow& win = h->Window();
    QJsonObject o;
    o.insert(QStringLiteral("令牌"), qlonglong(h->PluginToken()));
    o.insert(QStringLiteral("名称"), h->ProfileName());
    o.insert(QStringLiteral("主窗"), h->ProfileId() == QLatin1String("main"));
    o.insert(QStringLiteral("档案槽"), h->PluginProfileSlotText().toInt());
    o.insert(QStringLiteral("视图"), ViewName(win.ViewMode()));
    o.insert(QStringLiteral("页面缩放"), h->Cfg().uiZoom * 10);
    o.insert(QStringLiteral("皮肤"), h->Cfg().skinName);
    o.insert(QStringLiteral("预览"), win.PreviewVisible());
    o.insert(QStringLiteral("预览宽度"), win.PreviewWidth());
    o.insert(QStringLiteral("显示侧栏"), win.ShowSidebar());
    o.insert(QStringLiteral("侧栏宽度"), h->Cfg().sidebarWidth);
    o.insert(QStringLiteral("置顶"), h->Cfg().topmost);
    o.insert(QStringLiteral("搜索模式"), ModeName(win.Mode()));
    o.insert(QStringLiteral("搜索词"), win.Text());
    o.insert(QStringLiteral("图表脚本"), h->ChartCapsuleScript());
    o.insert(QStringLiteral("图表滚动"), win.ChartScrollY());
    o.insert(QStringLiteral("图表内容高"), win.ChartContentH());
    o.insert(QStringLiteral("一句话错误"), win.Tags().aiError);
    o.insert(QStringLiteral("一句话错误种类"), win.Tags().aiKind);
    o.insert(QStringLiteral("结果数"), win.RowCount());
    o.insert(QStringLiteral("选中数"), win.SelCount());
    o.insert(QStringLiteral("可见"), h->isVisible());
    o.insert(QStringLiteral("托盘"), TrayService::Instance().IsVisible());
    o.insert(QStringLiteral("最小化"), h->isMinimized());
    o.insert(QStringLiteral("最大化"), h->IsZoomed());
    const QRect r = h->frameGeometry();
    o.insert(QStringLiteral("窗口矩形"), QJsonArray{r.left(), r.top(), r.right(), r.bottom()});
    const QPoint clientGlobal = h->mapToGlobal(QPoint(0, 0));
    o.insert(QStringLiteral("客户区屏幕"), QJsonArray{clientGlobal.x(), clientGlobal.y()});
    o.insert(QStringLiteral("缩放比例"), h->devicePixelRatioF());
    return o;
}

QJsonObject QtPluginWindowPort::SettingsJson(XjsWindowToken token) {
    XjsHostWindow* h = Host(token);
    if (!h) return {};
    const XjsSearchWindow& win = h->Window();
    QJsonObject o;
    o.insert(QStringLiteral("窗口名称"), h->ProfileName());
    o.insert(QStringLiteral("主窗"), h->ProfileId() == QLatin1String("main"));
    o.insert(QStringLiteral("档案槽"), h->PluginProfileSlotText().toInt());
    o.insert(QStringLiteral("视图"), ViewName(win.ViewMode()));
    o.insert(QStringLiteral("页面缩放"), h->Cfg().uiZoom * 10);
    o.insert(QStringLiteral("皮肤"), h->Cfg().skinName);
    o.insert(QStringLiteral("预览"), win.PreviewVisible());
    o.insert(QStringLiteral("预览宽度"), win.PreviewWidth());
    o.insert(QStringLiteral("置顶"), h->Cfg().topmost);
    o.insert(QStringLiteral("失焦行为"), h->Cfg().focusAction);
    o.insert(QStringLiteral("控制按钮"), h->Cfg().ctrlStyle);
    o.insert(QStringLiteral("显示控制按钮"), h->Cfg().ctrlStyle != 0);
    o.insert(QStringLiteral("显示筛选框"), h->Cfg().showFilter);
    o.insert(QStringLiteral("筛选框位置"), h->Cfg().filterMode);
    o.insert(QStringLiteral("显示状态栏"), h->Cfg().showStatus);
    o.insert(QStringLiteral("显示侧栏"), h->Cfg().showSidebar);
    o.insert(QStringLiteral("侧栏宽度"), h->Cfg().sidebarWidth);
    o.insert(QStringLiteral("任务栏图标"), h->Cfg().taskbarIcon);
    o.insert(QStringLiteral("默认选中"), h->Cfg().defaultSel);
    o.insert(QStringLiteral("鼠标打开"), h->Cfg().mouseOpen);
    o.insert(QStringLiteral("时间显示方式"), h->Cfg().timeStyle);
    o.insert(QStringLiteral("语言"), h->Cfg().language);
    o.insert(QStringLiteral("搜索模式"), ModeName(win.Mode()));
    return o;
}

int QtPluginWindowPort::ApplySettings(XjsWindowToken token, const QJsonObject& m, QString*) {
    XjsHostWindow* w = Host(token);
    if (!w) return XJS_PLUGIN_ERR_NOTFOUND;
    if (m.isEmpty()) return XJS_PLUGIN_ERR_ARG;

    for (auto it = m.begin(); it != m.end(); ++it) {
        const QString k = it.key();
        if (k == QStringLiteral("视图")) {
            if (ViewIndex(it.value().toString()) < 0) return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("页面缩放")) {
            const int v = it.value().toInt();
            if (v < 50 || v > 200) return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("皮肤")) {
            const QString skin = it.value().toString();
            Skin probe;
            QString probeErr;
            const QString path = FindSkinFile(skin);
            /* 先试解析：名字不存在或文件坏都在校验段整批拒绝，不落半套设置。 */
            if (skin.isEmpty() || path.isEmpty() || !LoadSkin(path, &probe, &probeErr))
                return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("预览") || k == QStringLiteral("显示侧栏") ||
                   k == QStringLiteral("置顶") || k == QStringLiteral("显示控制按钮") ||
                   k == QStringLiteral("显示筛选框") || k == QStringLiteral("显示状态栏") ||
                   k == QStringLiteral("任务栏图标")) {
            if (!it.value().isBool()) return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("控制按钮")) {
            if (!it.value().isDouble()) return XJS_PLUGIN_ERR_ARG;
            const int v = it.value().toInt();
            if (v < 0 || v > 3) return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("筛选框位置")) {
            if (!it.value().isDouble()) return XJS_PLUGIN_ERR_ARG;
            const int mode = it.value().toInt();
            if (mode < 0 || mode > 2) return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("预览宽度")) {
            if (!it.value().isDouble()) return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("侧栏宽度")) {
            /* 参照 xjs_plugin_api.cpp 首轮校验：XJS_SIDE_W_MIN..MAX，越界整批拒绝。 */
            if (!it.value().isDouble()) return XJS_PLUGIN_ERR_ARG;
            const int v = it.value().toInt();
            if (v < dims::kSidebarMinW || v > dims::kSidebarMaxW) return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("失焦行为") || k == QStringLiteral("默认选中")) {
            /* 参照首轮校验：两档 0..1；越界整批拒绝，不写半套。 */
            if (!it.value().isDouble()) return XJS_PLUGIN_ERR_ARG;
            const int v = it.value().toInt();
            if (v < 0 || v > 1) return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("时间显示方式")) {
            /* 参照首轮校验：0=徽章 / 1=日期 / 2=日期时间，越界拒绝。 */
            if (!it.value().isDouble()) return XJS_PLUGIN_ERR_ARG;
            const int v = it.value().toInt();
            if (v < 0 || v > 2) return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("鼠标打开")) {
            if (!it.value().isDouble()) return XJS_PLUGIN_ERR_ARG;
            const int v = it.value().toInt();
            if (v < 0 || v > 1) return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("语言")) {
            const QString lang = it.value().toString();
            if (lang.isEmpty() ||
                !LanguageFileReadable(FindLanguageFile(EffectiveLanguageCode(lang))))
                return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("搜索模式")) {
            if (ModeIndex(it.value().toString()) < 0) return XJS_PLUGIN_ERR_ARG;
        } else {
            return XJS_PLUGIN_ERR_ARG;
        }
    }

    XjsSearchWindow& win = w->Window();
    bool modeChanged = false;
    for (auto it = m.begin(); it != m.end(); ++it) {
        const QString k = it.key();
        if (k == QStringLiteral("视图")) {
            const int vm = ViewIndex(it.value().toString());
            /* 走宿主单一入口：锚点保持 + 档案 + 落盘；只改 Cfg 会让列表滚动跳变。 */
            w->ApplyViewMode(vm);
        } else if (k == QStringLiteral("页面缩放")) {
            /* 走宿主缩放单一入口：重排内容、通知 @ 浮层/设置窗并即时落盘；只改 Cfg 不回执。 */
            w->ApplyUiZoom(qBound(5, it.value().toInt() / 10, 20));
        } else if (k == QStringLiteral("皮肤")) {
            /* 走宿主换肤单一入口：只改本窗皮肤与档案，不碰其它窗/全局镜像。 */
            if (!w->ApplySkinByName(it.value().toString()))
                return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("预览")) {
            w->Cfg().preview = it.value().toBool();
            win.SetPreviewVisible(it.value().toBool());
            if (it.value().toBool()) w->PreparePreview();
        } else if (k == QStringLiteral("预览宽度")) {
            /* 参照 xjs_plugin_api.cpp 应用段：下限 kPreviewMinW、上限 32767，防 int 级巨值落档；
               显示侧仍按窗口宽导出上限，存储保留“用户意图”但不收无界值。 */
            const int n = qBound(dims::kPreviewMinW, it.value().toInt(), 32767);
            w->Cfg().previewWidth = n;
            win.SetPreviewWidth(n);
        } else if (k == QStringLiteral("显示侧栏")) {
            w->Cfg().showSidebar = it.value().toBool();
            win.SetShowSidebar(it.value().toBool());
        } else if (k == QStringLiteral("侧栏宽度")) {
            w->Cfg().sidebarWidth = it.value().toInt();
            win.SetSidebarWidth(it.value().toInt());
        } else if (k == QStringLiteral("置顶")) {
            /* 走宿主单一入口：原生 z-order + 标题栏图钉 + 设置窗跟随一次收口；
               直接 setWindowFlag 会 Unmap/重映射，闪一帧且可能丢前台/置顶位。 */
            w->ApplyTopmost(it.value().toBool());
        } else if (k == QStringLiteral("失焦行为")) {
            w->Cfg().focusAction = it.value().toInt();
        } else if (k == QStringLiteral("控制按钮")) {
            w->Cfg().ctrlStyle = qBound(0, it.value().toInt(), 3);
            win.SetCtrlStyle(w->Cfg().ctrlStyle);
        } else if (k == QStringLiteral("显示控制按钮")) {
            /* 老键兼容：开 = 自动风格，关 = 不显示 */
            w->Cfg().ctrlStyle = it.value().toBool() ? 1 : 0;
            win.SetCtrlStyle(w->Cfg().ctrlStyle);
        } else if (k == QStringLiteral("筛选框位置")) {
            const int mode = qBound(0, it.value().toInt(), 2);
            w->Cfg().filterMode = mode;
            w->Cfg().showFilter = mode != 0;
            win.SetFilterMode(mode);
        } else if (k == QStringLiteral("显示筛选框")) {
            const bool on = it.value().toBool();
            w->Cfg().filterMode = on ? (w->Cfg().filterMode == 0 ? 1 : w->Cfg().filterMode) : 0;
            w->Cfg().showFilter = on;
            win.SetFilterMode(w->Cfg().filterMode);
        } else if (k == QStringLiteral("显示状态栏")) {
            w->Cfg().showStatus = it.value().toBool();
            win.SetShowStatusbar(it.value().toBool());
        } else if (k == QStringLiteral("任务栏图标")) {
            /* 走宿主单一入口：改 ex-style/原生标志并落盘；只写 Cfg 不会动任务栏按钮。 */
            w->ApplyTaskbarIcon(it.value().toBool());
        } else if (k == QStringLiteral("默认选中")) {
            w->Cfg().defaultSel = it.value().toInt();
        } else if (k == QStringLiteral("鼠标打开")) {
            w->Cfg().mouseOpen = qBound(0, it.value().toInt(), 1);
        } else if (k == QStringLiteral("时间显示方式")) {
            w->Cfg().timeStyle = it.value().toInt();
        } else if (k == QStringLiteral("语言")) {
            /* 走宿主换语言单一入口：只改本窗语言与档案，不碰其它窗/全局默认表。 */
            if (!w->ApplyLanguageByName(it.value().toString()))
                return XJS_PLUGIN_ERR_ARG;
        } else if (k == QStringLiteral("搜索模式")) {
            const int modeIndex = ModeIndex(it.value().toString());
            w->Cfg().searchMode = modeIndex;
            win.SetMode(modeIndex);
            modeChanged = true;
        }
    }
    w->PersistConfig();
    /* 与设置页/模式菜单同口径：模式不是只换标签，当前查询要按新解释器重跑，
       否则接口回 ok 而列表仍是上一模式的结果（假成功）。 */
    if (modeChanged) w->RequeryNow();
    w->update();
    return XJS_PLUGIN_OK;
}

QJsonObject QtPluginWindowPort::LayoutJson(XjsWindowToken token) {
    XjsHostWindow* h = Host(token);
    if (!h) return {};
    const Layout& L = h->Window().CurrentLayout();
    const qreal dpr = h->devicePixelRatioF();
    auto r = [dpr](const QRectF& x) -> QJsonArray {
        if (x.isNull() || x.isEmpty()) return QJsonArray{0, 0, 0, 0};
        return QJsonArray{qRound(x.left() * dpr), qRound(x.top() * dpr),
                          qRound(x.right() * dpr), qRound(x.bottom() * dpr)};
    };
    const QPixmap pm = h->grab();
    QJsonObject o;
    QJsonObject win;
    win.insert(QStringLiteral("宽"), pm.width());
    win.insert(QStringLiteral("高"), pm.height());
    win.insert(QStringLiteral("客户区偏移"), QJsonArray{0, 0});
    const QRect fr = h->frameGeometry();
    win.insert(QStringLiteral("屏幕矩形"), QJsonArray{qRound(fr.left() * dpr), qRound(fr.top() * dpr),
                                                   qRound(fr.right() * dpr), qRound(fr.bottom() * dpr)});
    o.insert(QStringLiteral("窗口"), win);
    o.insert(QStringLiteral("视图"), ViewName(h->Window().ViewMode()));
    const bool grid = h->Window().ViewMode() >= 3;   /* 3/4 = 中等/大图标；详情档(2)仍有表头与列几何 */
    const QRectF clip = h->Window().RowClipRect();
    const qreal rowH = h->Window().RowHeight() * dpr;
    const int firstRow = rowH > 0.5 ? int((h->Window().ScrollTop() * dpr) / rowH) : 0;
    const qreal subPx = rowH > 0.5 ? (h->Window().ScrollTop() * dpr) - firstRow * rowH : 0;
    QJsonObject list;
    list.insert(QStringLiteral("区域"), r(L.list));
    list.insert(QStringLiteral("表头"), r((grid && !h->Window().ChartView()) ? QRectF() : L.listHead));
    list.insert(QStringLiteral("行区"), r(clip));
    list.insert(QStringLiteral("行高"), rowH);
    list.insert(QStringLiteral("首行"), firstRow);
    list.insert(QStringLiteral("亚行偏移"), subPx);
    QJsonArray cols;
    if (!grid) {
        const ColumnGeom cg = ColumnsGeometry(L, h->Window().Columns(), h->Window().VScrollVisible(),
                                               L.previewVisible, h->Window().HScroll());
        for (int i = 0; i < cg.n; ++i) {
            const qreal l = qMax(cg.xs[i], clip.left());
            const qreal rr = qMin(cg.xs[i] + cg.ws[i], clip.right());
            if (rr - l <= 0.5) continue;
            const ColSpec* col = cg.cols[i];
            QJsonObject c;
            c.insert(QStringLiteral("字段"), col && col->sortField ? QString::fromUtf8(col->sortField) : QString());
            c.insert(QStringLiteral("标题"), col ? Tr(col->labelKey) : QString());
            c.insert(QStringLiteral("矩形"), r(QRectF(l, clip.top(), rr - l, clip.height())));
            cols.append(c);
        }
    }
    list.insert(QStringLiteral("列"), cols);
    o.insert(QStringLiteral("列表"), list);
    o.insert(QStringLiteral("搜索框"), r(L.searchBox));
    o.insert(QStringLiteral("侧栏"), r(L.side));
    o.insert(QStringLiteral("预览"), r(L.preview));
    /* 预览面板内容区 (标题栏下方 body；list.paint scope=PREVIEW 的画布同此矩形)。
       预览未打开时为全 0；插件用宽高是否 >0 判断预览是否可用。 */
    QRectF pvBody;
    if (h->Window().PreviewVisible() && L.preview.width() > 0 && L.preview.height() > dims::kPreviewHeadH) {
        pvBody = QRectF(L.preview.left() + dims::kPreviewResizerW,
                        L.preview.top() + dims::kPreviewHeadH,
                        qMax<qreal>(0, L.preview.width() - dims::kPreviewResizerW),
                        qMax<qreal>(0, L.preview.height() - dims::kPreviewHeadH));
    }
    o.insert(QStringLiteral("预览内容"), r(pvBody));
    o.insert(QStringLiteral("状态栏"), r(L.statusbar));
    QJsonArray statusItems;
    for (const StatusSlot& slot : StatusbarPluginSlots(L)) {
        QJsonObject e;
        e.insert(QStringLiteral("插件标识"), slot.pluginId);
        e.insert(QStringLiteral("项标识"), slot.cmd);
        e.insert(QStringLiteral("项标题"), slot.text);
        e.insert(QStringLiteral("提示"), slot.tip);
        e.insert(QStringLiteral("矩形"), r(slot.rect));
        statusItems.append(e);
    }
    o.insert(QStringLiteral("状态栏项"), statusItems);
    QJsonArray sideItems;
    const QVector<PluginSidebarGroup>& groups = h->Window().PluginSidebar();
    for (const SidebarHit& hit : L.sideHits) {
        if (hit.group < 0 || hit.group >= groups.size() || hit.item < 0 ||
            hit.item >= groups.at(hit.group).items.size()) continue;
        const PluginSidebarGroup& g = groups.at(hit.group);
        const PluginSidebarItem& it = g.items.at(hit.item);
        QJsonObject e;
        e.insert(QStringLiteral("插件标识"), g.pluginId);
        e.insert(QStringLiteral("组标识"), g.key);
        e.insert(QStringLiteral("组标题"), g.title);
        e.insert(QStringLiteral("项标识"), it.key);
        e.insert(QStringLiteral("项标题"), it.title);
        e.insert(QStringLiteral("选中"), it.selected);
        e.insert(QStringLiteral("矩形"), r(hit.rect));
        sideItems.append(e);
    }
    o.insert(QStringLiteral("侧栏项"), sideItems);
    QJsonArray sideHeads;
    for (const SidebarHeadHit& hit : L.sideHeads) {
        if (hit.group < 0 || hit.group >= groups.size()) continue;
        const PluginSidebarGroup& g = groups.at(hit.group);
        QJsonObject e;
        e.insert(QStringLiteral("组标识"), g.key);
        e.insert(QStringLiteral("组标题"), g.title);
        e.insert(QStringLiteral("折叠"), g.folded);
        e.insert(QStringLiteral("矩形"), r(hit.rect));
        sideHeads.append(e);
    }
    o.insert(QStringLiteral("侧栏标题"), sideHeads);
    QJsonArray titleButtons;
    auto addBtn = [&](const QString& name, const QRectF& rr) {
        if (rr.isNull() || rr.isEmpty()) return;
        QJsonObject e;
        e.insert(QStringLiteral("名称"), name);
        e.insert(QStringLiteral("矩形"), r(rr));
        titleButtons.append(e);
    };
    addBtn(QStringLiteral("菜单"), L.menuBtn);
    addBtn(QStringLiteral("模式"), L.modeBtn);
    addBtn(QStringLiteral("历史"), L.historyBtn);
    addBtn(QStringLiteral("清空"), L.clearBtn);
    addBtn(QStringLiteral("筛选"), L.filterBtn);
    addBtn(QStringLiteral("更多"), L.overflowBtn);
    addBtn(QStringLiteral("置顶"), L.btnRects[1]);
    addBtn(QStringLiteral("最小化"), L.btnRects[2]);
    addBtn(QStringLiteral("最大化"), L.btnRects[3]);
    addBtn(QStringLiteral("关闭"), L.btnRects[4]);
    o.insert(QStringLiteral("标题栏按钮"), titleButtons);
    QJsonArray chips;
    const TagStrip& tags = h->Window().Tags();
    o.insert(QStringLiteral("编辑中"), tags.editIndex);
    const QVector<QRectF> chipRects = tags.Rects();
    for (int i = 0; i < tags.items.size() && i < chipRects.size(); ++i) {
        const InputTag& t = tags.items.at(i);
        const TagDef* def = TagDefOf(t.dim);
        QJsonObject e;
        e.insert(QStringLiteral("索引"), i);
        e.insert(QStringLiteral("档"), def && def->aliases ? QString::fromUtf8(def->aliases[0]) : QString());
        e.insert(QStringLiteral("值"), t.value);
        e.insert(QStringLiteral("矩形"), r(chipRects.at(i)));
        e.insert(QStringLiteral("关闭矩形"), r(tags.CloseRect(i)));
        e.insert(QStringLiteral("菜单矩形"), r(tags.MenuRect(i)));
        chips.append(e);
    }
    o.insert(QStringLiteral("胶囊"), chips);
    if (const QJsonObject menu = XjsMenu::ActiveProbeJson(); !menu.isEmpty())
        o.insert(QStringLiteral("菜单"), menu);
    return o;
}

QJsonObject QtPluginWindowPort::SelectionJson(XjsWindowToken token, int maxIds) {
    XjsHostWindow* w = Host(token);
    if (!w) return {};
    int total = 0;
    const QVector<int> ids = w->PluginSelectedFileIds(maxIds <= 0 ? -1 : maxIds, &total);
    QJsonObject o;
    o.insert(QStringLiteral("窗口名称"), w->ProfileName());
    o.insert(QStringLiteral("选中数"), total);
    QJsonArray a;
    for (int id : ids) a.append(id);
    o.insert(QStringLiteral("文件ID"), a);
    return o;
}

int QtPluginWindowPort::Select(XjsWindowToken token, const XjsSelectReq& req, QJsonObject* out) {
    XjsHostWindow* w = Host(token);
    if (!w) return XJS_PLUGIN_ERR_NOTFOUND;
    QVector<int> ids;
    if (req.idsJson && *req.idsJson) {
        const QJsonArray a = QJsonDocument::fromJson(QByteArray(req.idsJson)).array();
        for (const QJsonValue& v : a) {
            if (v.isString()) {
                bool ok = false;
                const int id = v.toString().toInt(&ok);
                if (ok) ids << id;
            } else if (v.isDouble()) {
                ids << v.toInt();
            }
        }
    }
    int missed = 0;
    if (req.pathsJson && *req.pathsJson) {
        const QJsonArray a = QJsonDocument::fromJson(QByteArray(req.pathsJson)).array();
        for (const QJsonValue& v : a) {
            const QString path = v.toString();
            if (path.isEmpty()) continue;
            const int fid = w->Window().Eng().FileIdByPath(path);
            if (fid < 0) { ++missed; continue; }
            ids << fid;
        }
    }
    const QString op = req.op && *req.op ? QString::fromUtf8(req.op) : QStringLiteral("替换");
    if ((op.isEmpty() || op == QStringLiteral("替换") || op == QStringLiteral("追加") ||
         op == QStringLiteral("移除") || op == QLatin1String("replace") ||
         op == QLatin1String("add") || op == QLatin1String("remove")) && ids.isEmpty())
        return XJS_PLUGIN_ERR_ARG;
    QVector<int> hit;
    if (!w->PluginSelectIds(ids, op, req.row, req.rowTo, req.step, req.jump, req.flags,
                            &hit, &missed)) {
        return XJS_PLUGIN_ERR_ARG;
    }
    if (!out) return XJS_PLUGIN_OK;
    QJsonObject o;
    o.insert(QStringLiteral("操作"), op);
    o.insert(QStringLiteral("行号"), hit.isEmpty() ? -1 : int(hit.first()));
    o.insert(QStringLiteral("焦点行"), w->Window().FocusRow());
    o.insert(QStringLiteral("选中数"), w->Window().SelCount());
    o.insert(QStringLiteral("结果行数"), w->Window().RowCount());
    o.insert(QStringLiteral("未命中"), missed);
    QJsonArray a;
    const int capIds = req.idCap <= 0 ? 64 : qMin(req.idCap, 4096);
    const QVector<int> sel = w->PluginSelectedFileIds();
    for (int i = 0; i < qMin(capIds, int(sel.size())); ++i) a.append(sel[i]);
    o.insert(QStringLiteral("文件ID"), a);
    const int primaryRow = hit.isEmpty() ? w->Window().FocusRow() : hit.first();
    const int primary = (primaryRow >= 0 && primaryRow < w->Window().RowCount())
        ? w->Window().IdAt(primaryRow) : -1;
    const RowInfo rd = primary >= 0 ? w->Window().Eng().Row(primary) : RowInfo();
    o.insert(QStringLiteral("路径"), rd.path);
    o.insert(QStringLiteral("名称"), rd.name);
    *out = o;
    return XJS_PLUGIN_OK;
}

int QtPluginWindowPort::FileMenu(XjsWindowToken token, const XjsFileMenuReq& req, QJsonObject* out) {
    XjsHostWindow* w = Host(token);
    if (!w) return XJS_PLUGIN_ERR_NOTFOUND;
    if (req.structSize < sizeof(XjsFileMenuReq) || req.fileId < 0) return XJS_PLUGIN_ERR_ARG;
    int row = -1;
    QString err;
    if (!w->PluginShowFileMenu(req.fileId, req.x, req.y, &row, &err))
        return err == QStringLiteral("文件不在当前结果中") ? XJS_PLUGIN_ERR_NOTFOUND
                                                           : XJS_PLUGIN_ERR_ARG;
    if (!out) return XJS_PLUGIN_OK;
    QJsonObject o;
    o.insert(QStringLiteral("文件ID"), req.fileId);
    o.insert(QStringLiteral("行号"), row);
    o.insert(QStringLiteral("选中数"), w->Window().SelCount());
    *out = o;
    return XJS_PLUGIN_OK;
}

QJsonObject QtPluginWindowPort::SnippetJson(XjsWindowToken token, int fileId) {
    XjsHostWindow* w = Host(token);
    if (!w || fileId < 0) return {};
    const RowInfo r = w->Window().Eng().Row(fileId);
    if (r.snippetSegs.isEmpty()) return {};
    QString text;
    int kwOff = -1, kwLen = 0;
    for (const RowInfo::SnippetSeg& seg : r.snippetSegs) {
        if (seg.key) {
            if (kwOff < 0) kwOff = text.size();
            kwLen += seg.text.size();
        }
        text += seg.text;
    }
    QJsonObject o;
    o.insert(QStringLiteral("文本"), text);
    o.insert(QStringLiteral("关键词偏移"), kwOff < 0 ? 0 : kwOff);
    o.insert(QStringLiteral("关键词长度"), kwLen);
    o.insert(QStringLiteral("行"), r.snippetLine);
    return o;
}

int QtPluginWindowPort::UiProbe(XjsWindowToken token, const QJsonObject& req, QString* err) {
    XjsHostWindow* h = Host(token);
    if (!h) return XJS_PLUGIN_ERR_NOTFOUND;
    return h->UiProbe(req, err) ? XJS_PLUGIN_OK : XJS_PLUGIN_ERR_ARG;
}

QJsonObject QtPluginWindowPort::SkinJson(XjsWindowToken mainToken) {
    /* 按令牌取对应窗口的皮肤；令牌 0/失效回落主窗。 */
    XjsHostWindow* main = Host(mainToken);
    if (!main) main = MainHost(0);
    const Skin& s = main ? main->SkinColors() : App::Get().skin;
    QJsonObject o;
    o.insert(QStringLiteral("dpi"), main ? main->logicalDpiX() : 96);
    o.insert(QStringLiteral("zoom"), main ? main->Cfg().uiZoom / 10.0 : 1.0);
    o.insert(QStringLiteral("font"), App::Get().fontFamily);
    auto col = [](const QColor& c) {
        if (!c.isValid()) return QStringLiteral("#000000");
        /* 不透明色维持 #RRGGBB 兼容旧插件; 带 alpha 的语义底 (accent-soft 等) 按 #AARRGGBB 输出 */
        return c.alpha() < 255 ? c.name(QColor::HexArgb) : c.name(QColor::HexRgb);
    };
    /* 旧七色仍最先输出: 部分插件只有 512 字节缓冲按名字扫描, 不能因新增字段被挤掉 */
    o.insert(QStringLiteral("bg1"), col(s.bg1));
    o.insert(QStringLiteral("bg2"), col(s.bg2));
    o.insert(QStringLiteral("panel"), col(s.panel));
    o.insert(QStringLiteral("text"), col(s.text));
    o.insert(QStringLiteral("dim"), col(s.textDim));
    o.insert(QStringLiteral("accent"), col(s.accent));
    o.insert(QStringLiteral("line"), col(s.border));
    /* 完整色板: 供所有插件取皮肤具体色值 (与 list.paint 语义色槽同名同源) */
    o.insert(QStringLiteral("panel2"), col(s.panel2));
    o.insert(QStringLiteral("border"), col(s.border));
    o.insert(QStringLiteral("borderStrong"), col(s.borderStrong));
    o.insert(QStringLiteral("textDim"), col(s.textDim));
    o.insert(QStringLiteral("textFaint"), col(s.textFaint));
    o.insert(QStringLiteral("snippet"), col(s.snippet));
    o.insert(QStringLiteral("accent2"), col(s.accent2));
    o.insert(QStringLiteral("accentSoft"), col(s.accentSoft));
    o.insert(QStringLiteral("ok"), col(s.ok));
    o.insert(QStringLiteral("okSoft"), col(s.okSoft));
    o.insert(QStringLiteral("err"), col(s.err));
    o.insert(QStringLiteral("errSoft"), col(s.errSoft));
    o.insert(QStringLiteral("warn"), col(s.warn));
    o.insert(QStringLiteral("rowHover"), col(s.rowHover));
    o.insert(QStringLiteral("hl"), col(s.hl));
    o.insert(QStringLiteral("hlBg"), col(s.hlBg));
    o.insert(QStringLiteral("timeBadge"), col(s.timeBadge));
    o.insert(QStringLiteral("menuBg"), col(s.menuBg));
    o.insert(QStringLiteral("driveTrack"), col(s.driveTrack));
    o.insert(QStringLiteral("zebra"), col(s.zebraBg));
    return o;
}

int QtPluginWindowPort::WindowCommand(XjsWindowToken token, const QString& cmd) {
    XjsHostWindow* w = Host(token);
    if (!w) return XJS_PLUGIN_ERR_NOTFOUND;
    if (cmd == QLatin1String("show") || cmd == QLatin1String("activate")) {
        w->PluginActivate();
    } else if (cmd == QLatin1String("dismiss")) {
        w->PluginDismiss();
    } else if (cmd == QLatin1String("hide")) {
        w->PluginHideOnly();
    } else if (cmd == QLatin1String("minimize")) {
        w->showMinimized();
    } else if (cmd == QLatin1String("maximize")) {
        w->SetZoomed(true);
    } else if (cmd == QLatin1String("restore")) {
        w->SetZoomed(false);
    } else if (cmd == QLatin1String("pin")) {
        w->ApplyTopmost(!w->Topmost());
    } else if (cmd == QLatin1String("close")) {
        /* 全屏标题栏关闭键 = 主标题栏关闭键同义（与 pin/min/max 一样收口到宿主窗口） */
        w->close();
    } else if (cmd == QLatin1String("back")) {
        w->NavGo(-1);
    } else if (cmd == QLatin1String("forward")) {
        w->NavGo(1);
    } else if (cmd == QLatin1String("refresh")) {
        w->PluginRefreshSearch();
    } else if (cmd == QLatin1String("openSettings")) {
        w->PluginOpenSettings();
    } else {
        return XJS_PLUGIN_ERR_ARG;
    }
    return XJS_PLUGIN_OK;
}

void QtPluginWindowPort::MoveWindow(XjsWindowToken token, int x, int y, int w, int h) {
    XjsHostWindow* win = Host(token);
    if (!win) return;
    const QRect r = win->frameGeometry();
    const int nx = x == XJS_PLUGIN_KEEP_COORD ? r.left() : x;
    const int ny = y == XJS_PLUGIN_KEEP_COORD ? r.top() : y;
    const int nw = w > 0 ? w : r.width();
    const int nh = h > 0 ? h : r.height();
    win->ApplyWindowRectPixels(nx, ny, nw, nh);   /* 像素 → DIP 的唯一入口（与 URL pos/size 共用） */
}

void QtPluginWindowPort::Activate(XjsWindowToken token) {
    if (XjsHostWindow* w = Host(token)) w->PluginActivate();
}

void QtPluginWindowPort::Toast(XjsWindowToken token, const QString& text, int type) {
    if (XjsHostWindow* w = Host(token)) w->PluginToast(text, type);
}

void QtPluginWindowPort::ApplyExternalUrl(XjsWindowToken token, const QString& url, bool newWindow) {
    if (XjsHostWindow* w = Host(token)) w->ApplyExternalUrl(url, newWindow);
}

bool QtPluginWindowPort::ApplyUrlCommand(XjsWindowToken token, const QString& url, QString* err) {
    if (XjsHostWindow* w = Host(token)) return UrlProtocol::Instance().ApplyFromTextTo(w, url, err);
    if (err) *err = QStringLiteral("目标窗口不存在");
    return false;
}

void QtPluginWindowPort::SetSidebar(XjsWindowToken token, const QVector<PluginSidebarGroup>& groups) {
    if (XjsHostWindow* w = Host(token)) w->PluginSetSidebar(groups);
}

QStringList QtPluginWindowPort::LastDragPaths(XjsWindowToken token) const {
    if (XjsHostWindow* w = Host(token)) return w->PluginLastDragPaths();
    return {};
}

unsigned long QtPluginWindowPort::LastDragEndTick(XjsWindowToken token) const {
    if (XjsHostWindow* w = Host(token)) return w->PluginLastDragEndTick();
    return 0;
}

void QtPluginWindowPort::SetMode(XjsWindowToken token, int mode) {
    if (XjsHostWindow* w = Host(token)) w->ApplySearchMode(mode);
}

void QtPluginWindowPort::SetText(XjsWindowToken token, const QString& text) {
    if (XjsHostWindow* w = Host(token)) w->Window().SetText(text);
}

QString QtPluginWindowPort::SearchText(XjsWindowToken token) const {
    if (XjsHostWindow* w = Host(token)) return w->Window().Text();
    return {};
}

void QtPluginWindowPort::CommitInlineTags(XjsWindowToken token) {
    if (XjsHostWindow* w = Host(token)) w->Window().CommitInlineTags();
}

void QtPluginWindowPort::RefreshSearch(XjsWindowToken token) {
    if (XjsHostWindow* w = Host(token)) w->PluginRefreshSearch();
}

void QtPluginWindowPort::SyncListInputs(XjsWindowToken token,
                                        const QVector<PluginListInputSpec>& specs) {
    if (XjsHostWindow* h = Host(token)) h->SchedulePluginListInputs(specs);
}

bool QtPluginWindowPort::SetListBlockMode(XjsWindowToken token, bool on) {
    XjsHostWindow* h = Host(token);
    if (!h) return false;
    h->SetPluginBlockMode(on);
    return true;
}

int QtPluginWindowPort::GetListBlockMode(XjsWindowToken token) const {
    XjsHostWindow* h = Host(token);
    return h ? (h->PluginBlockMode() ? 1 : 0) : -1;
}

void QtPluginWindowPort::UpdateWindow(XjsWindowToken token) {
    if (XjsHostWindow* w = Host(token)) w->update();
}

bool QtPluginWindowPort::SetSearchText(XjsWindowToken token, const QString& text,
                                       const QString& mode, bool execute) {
    XjsHostWindow* w = Host(token);
    return w && w->PluginSetSearchText(text, mode, execute);
}

bool QtPluginWindowPort::SetChainText(XjsWindowToken token, const QString& chain,
                                      const QString& mode, bool execute) {
    XjsHostWindow* w = Host(token);
    return w && w->PluginSetChainText(chain, mode, execute);
}

bool QtPluginWindowPort::SetHostedFolders(XjsWindowToken token, const QStringList& dirs,
                                         bool execute) {
    XjsHostWindow* w = Host(token);
    return w && w->PluginSetHostedFolders(dirs, execute);
}

bool QtPluginWindowPort::ClearHostedFolders(XjsWindowToken token) {
    XjsHostWindow* w = Host(token);
    return w && w->PluginClearHostedFolders();
}

void QtPluginWindowPort::PurgeModeTags(const QString& modeId) {
    for (XjsHostWindow* w : HostWindowRegistry::Instance().All())
        if (w) w->PurgeModeTags(modeId);
}

QJsonObject QtPluginWindowPort::ChainJson(XjsWindowToken token) {
    QJsonObject o;
    if (XjsHostWindow* w = Host(token)) o.insert(QStringLiteral("文本"), w->PluginChainText());
    return o;
}

int QtPluginWindowPort::ToggleHostedTag(XjsWindowToken token, const QString& dim,
                                        const QString& value, int op, QByteArray* out) {
    if (out) out->clear();
    XjsHostWindow* w = Host(token);
    if (!w) return XJS_PLUGIN_ERR_NOTFOUND;
    if (op < 0 || op > 4) return XJS_PLUGIN_ERR_ARG;
    /* 档别名由 TagDefByAlias 去首尾空白并忽略大小写匹配（参照 XjsHostedDimValueToggle）；
       档无效时连 op=4 查询也必须报参数错误，别回一份空数组冒充成功。 */
    const TagDef* def = TagDefByAlias(dim);
    if (!def || def->dim == TD_NONE) return XJS_PLUGIN_ERR_ARG;

    XjsSearchWindow& win = w->Window();
    const Qt::CaseSensitivity cs =
        def->dim == TD_PATH ? XjsPathCaseSensitivity() : Qt::CaseInsensitive;
    const auto sameValue = [cs](const QString& a, const QString& b) {
        return a.compare(b, cs) == 0;
    };
    const auto putOut = [out](const QStringList& v) {
        QJsonArray a;
        for (const QString& s : v) a.append(s);
        if (out) *out = JsonBytes(a);
    };
    /* 只读计算：扫该档全部胶囊（同档多颗并按一颗算），去首尾空白/忽略大小写去重，
       套用 op 后按整颗试建一次查询校验。不碰窗口/撤销/历史，调用方先拿副本验过再落地。 */
    const auto computeOutcome = [&](const TagStrip& strip, QVector<int>* outHits,
                                    QStringList* outVals) -> bool {
        QVector<int> h;
        QStringList v;
        const auto addValue = [&](const QString& raw) {
            const QString one = raw.trimmed();
            if (one.isEmpty()) return;
            for (const QString& e : v)
                if (sameValue(e, one)) return;
            v << one;
        };
        for (int i = 0; i < strip.items.size(); ++i) {
            if (strip.items[i].dim != def->dim) continue;
            h << i;
            for (const QString& one : strip.items[i].value.split(QLatin1Char('|')))
                addValue(one);
        }
        if (op == 4) {
            if (outHits) *outHits = h;
            if (outVals) *outVals = v;
            return true;
        }
        const QString val = value.trimmed();
        if (op == 0 || op == 1) {
            if (val.isEmpty()) return false;
            const int before = v.size();
            addValue(val);
            if (op == 0 && v.size() == before) {
                for (int k = 0; k < v.size(); ++k) {
                    if (sameValue(v[k], val)) { v.removeAt(k); break; }
                }
            }
        } else if (op == 2) {
            if (val.isEmpty()) return false;
            for (int k = 0; k < v.size(); ++k) {
                if (sameValue(v[k], val)) { v.removeAt(k); break; }
            }
        } else if (op == 3) {
            v.clear();
            for (const QString& one : value.split(QLatin1Char('|')))
                addValue(one);
        }
        /* 值全去光 = 这颗不再有意义；非空则整颗（含 | 并集）必须能编出查询，
           读不懂 = 参数错误，链与编辑态都一个字不动。 */
        const QString joined = v.join(QLatin1Char('|'));
        if (!joined.isEmpty()) {
            InputTag probeTag;
            probeTag.dim = def->dim;
            probeTag.value = joined;
            TagStrip probe;
            probe.items.push_back(probeTag);
            QString probeError;
            if (probe.QueryJson(win.Mode(), QString(), false, &probeError).isEmpty())
                return false;
        }
        if (outHits) *outHits = h;
        if (outVals) *outVals = v;
        return true;
    };
    if (op == 4) {
        /* 只查：不动链、不收口编辑、不重搜。 */
        QStringList vals;
        computeOutcome(win.Tags(), nullptr, &vals);
        putOut(vals);
        return XJS_PLUGIN_OK;
    }
    /* 先在副本上模拟“收口编辑 + 提交框内内联 @ 胶囊 + 本次增删”，参数非法时绝不碰真链。 */
    TagStrip probeTags = win.Tags();
    QString probeText = win.Text();
    if (win.IsEditingTag()) {
        probeTags.editIndex = -1;
        probeTags.editOriginal.clear();
        probeText = probeTags.stash;
        probeTags.stash.clear();
    }
    if (probeText.contains(QLatin1Char('@')) || probeText.contains(QChar(0xFF20))) {
        probeTags.CommitInline(probeText);
    }
    if (!computeOutcome(probeTags, nullptr, nullptr)) return XJS_PLUGIN_ERR_ARG;

    /* 正在就地编辑：先提交收口再动链。编辑态每键都会把框内值同步回胶囊，直接改 items
       会被随后的重搜冲回旧值（实测切换成功但链纹丝不动）；收口还会把尾词还给输入框。 */
    if (win.IsEditingTag()) win.CloseTagEdit(false);
    if (win.Text().contains(QLatin1Char('@')) || win.Text().contains(QChar(0xFF20)))
        win.CommitInlineTags();
    TagStrip& tags = win.Tags();
    QVector<int> hits;
    QStringList vals;
    if (!computeOutcome(tags, &hits, &vals)) return XJS_PLUGIN_ERR_ARG;
    const QString joined = vals.join(QLatin1Char('|'));
    /* 同档多颗一并合并到第一颗的位置：旧链若留下两颗同档胶囊，只改第一颗仍是 AND 恒空。 */
    tags.SelReset();
    for (int k = hits.size() - 1; k >= 0; --k) {
        const int idx = hits[k];
        if (k == 0 && !joined.isEmpty()) continue;   /* 第一颗留作落点 */
        tags.Remove(idx);
    }
    if (!joined.isEmpty()) {
        if (!hits.isEmpty() && hits[0] < tags.items.size() &&
            tags.items[hits[0]].dim == def->dim) {
            InputTag& t = tags.items[hits[0]];
            t.value = joined;
            t.bad = def->dim != TD_AI && TagValueBad(def->dim, joined);
            /* 上屏覆盖值来自旧值/旧拆句，改值后必须清掉让上屏按新值重算（如路径叶子名）。 */
            TagClearDisplayOverride(t);
        } else {
            tags.Add(def->dim, joined);
        }
    }
    win.RefreshTagsLayout();
    win.UndoRecord();   /* 改链即一个形状，Ctrl+Z 要能只撤回这次切换（参照 RemoveTags/ExecChain） */
    w->update();
    w->PluginRefreshSearch();
    putOut(vals);
    return XJS_PLUGIN_OK;
}

bool QtPluginWindowPort::OpenFile(XjsWindowToken token, int fileId, bool reveal) {
    XjsHostWindow* w = Host(token);
    return w && w->PluginOpenFileId(fileId, reveal);
}

QJsonObject QtPluginWindowPort::CopySelection(XjsWindowToken token, bool cut) {
    XjsHostWindow* w = Host(token);
    if (!w) return {};
    const QVector<int> ids = w->PluginSelectedFileIds();
    QJsonObject o;
    o.insert(QStringLiteral("文件数"), ids.size());
    if (ids.isEmpty()) return o;
    QMimeData* mime = new QMimeData;
    QList<QUrl> urls;
    for (int id : ids) {
        const char* p = xjs_db_GetPath(w->Window().Eng().Handle(), id);
        if (p && *p) urls << QUrl::fromLocalFile(QString::fromUtf8(p));
    }
    mime->setUrls(urls);
    if (cut) mime->setData(QStringLiteral("application/x-snailqt-cut"), QByteArray("1"));
    QApplication::clipboard()->setMimeData(mime);
    return o;
}

QByteArray QtPluginWindowPort::CapturePng(XjsWindowToken token, int* wOut, int* hOut) {
    return GrabPng(Host(token), wOut, hOut);
}

void* QtPluginWindowPort::ResultHandle(XjsWindowToken token) {
    XjsHostWindow* w = Host(token);
    return w ? w->Window().Eng().ResultHandle() : nullptr;
}

void QtPluginWindowPort::BeginPanel(XjsWindowToken token) {
    if (XjsHostWindow* w = Host(token)) w->PluginPanelBegin();
}

void QtPluginWindowPort::EndPanel(XjsWindowToken token) {
    if (XjsHostWindow* w = Host(token)) w->PluginPanelEnd();
}

QWidget* QtPluginWindowPort::PanelWidget(XjsWindowToken token) {
    if (XjsHostWindow* w = Host(token)) return w->EnsurePluginPanelWidget();
    return nullptr;
}

QRect QtPluginWindowPort::PanelBodyPx(XjsWindowToken token) {
    XjsHostWindow* w = Host(token);
    if (!w) return {};
    const Layout& L = w->Window().CurrentLayout();
    if (!L.previewVisible) return {};
    const QRectF dip(L.preview.left() + dims::kPreviewResizerW, L.preview.top(),
                     qMax<qreal>(0, L.preview.width() - dims::kPreviewResizerW),
                     L.preview.height());
    if (dip.isEmpty()) return {};
    const qreal dpr = w->devicePixelRatioF();
    return QRect(qRound(dip.left() * dpr), qRound(dip.top() * dpr),
                 qMax(1, qRound(dip.width() * dpr)), qMax(1, qRound(dip.height() * dpr)));
}

qreal QtPluginWindowPort::DevicePixelRatio(XjsWindowToken token) {
    XjsHostWindow* w = Host(token);
    return w ? w->devicePixelRatioF() : 1.0;
}

quintptr QtPluginWindowPort::NativeHandle(XjsWindowToken token) {
    XjsHostWindow* w = Host(token);
    return w ? quintptr(w->winId()) : 0;
}

void QtPluginWindowPort::SetPanelImage(XjsWindowToken token, const QImage& image) {
    if (XjsHostWindow* w = Host(token)) w->PluginPanelSetImage(image);
}

void QtPluginWindowPort::DeliverPreviewBitmap(XjsWindowToken token, int requestId,
                                              const QImage& image) {
    if (XjsHostWindow* w = Host(token)) w->PluginPreviewDeliverBitmap(requestId, image);
}

void QtPluginWindowPort::DeliverPreviewText(XjsWindowToken token, int requestId,
                                            const QString& text) {
    if (XjsHostWindow* w = Host(token)) w->PluginPreviewDeliverText(requestId, text);
}

bool QtPluginWindowPort::PreviewFileInfo(XjsWindowToken token, int fileId, QString* name) const {
    XjsHostWindow* w = Host(token);
    if (!w || fileId < 0) return false;
    const RowInfo rd = w->Window().Eng().Row(fileId);
    if (!rd.valid) return false;
    if (name) *name = rd.name;
    return true;
}

int QtPluginWindowPort::SettingsWindowOp(XjsWindowToken mainToken, const QString& op,
                                         const QString& page, QByteArray* out) {
    XjsHostWindow* main = MainHost(mainToken);
    if (!main) return XJS_PLUGIN_ERR_NOTFOUND;
    if (op == QLatin1String("input")) {
        if (page.isEmpty()) return XJS_PLUGIN_ERR_ARG;
        QString err;
        const bool ok = main->PluginSettingsInput(page, &err);
        QJsonObject o;
        const QJsonDocument st = QJsonDocument::fromJson(
            main->PluginSettingsStateJson().toUtf8());
        if (st.isObject()) o = st.object();
        o.insert(QStringLiteral("ok"), ok);
        if (!ok) o.insert(QStringLiteral("错误"), err);
        if (out) *out = JsonBytes(o);
        return XJS_PLUGIN_OK;
    }
    if (op == QLatin1String("layout")) {
        if (!main->PluginSettingsWidget()) return XJS_PLUGIN_ERR_NOTFOUND;
        if (out) *out = JsonBytes(main->PluginSettingsLayoutJson());
        return XJS_PLUGIN_OK;
    }
    if (op == QLatin1String("pages")) {
        QJsonArray a;
        for (const QString& name : main->PluginSettingsPageNames()) a.append(name);
        if (out) *out = JsonBytes(a);
        return XJS_PLUGIN_OK;
    }
    if (op == QLatin1String("close")) {
        main->PluginSettingsOp(QStringLiteral("close"), QString());
        return XJS_PLUGIN_OK;
    }
    if (op == QLatin1String("state")) {
        if (out) *out = main->PluginSettingsStateJson().toUtf8();
        return XJS_PLUGIN_OK;
    }
    if (op == QLatin1String("open") || op == QLatin1String("page")) {
        return main->PluginSettingsOp(op, page) ? XJS_PLUGIN_OK : XJS_PLUGIN_ERR_ARG;
    }
    return XJS_PLUGIN_ERR_ARG;
}

QByteArray QtPluginWindowPort::CaptureSettingsPng(XjsWindowToken mainToken, int* wOut, int* hOut) {
    XjsHostWindow* main = MainHost(mainToken);
    QWidget* w = main ? main->PluginSettingsWidget() : nullptr;
    return GrabPng(w, wOut, hOut);
}

int QtPluginWindowPort::MarketWindowOp(XjsWindowToken mainToken, const QString& op,
                                       const QString& id, QByteArray* out) {
    if (op == QLatin1String("input")) {
        XjsMarketWindow* m = XjsMarketWindow::Instance();
        if (!m || !m->IsOpen()) return XJS_PLUGIN_ERR_NOTFOUND;
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(id.toUtf8(), &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject())
            return XJS_PLUGIN_ERR_ARG;
        QString err;
        const bool ok = m->UiProbe(doc.object(), &err);
        QJsonObject o;
        o.insert(QStringLiteral("ok"), ok);
        if (!ok) o.insert(QStringLiteral("错误"), err);
        o.insert(QStringLiteral("滚动"), m->ScrollOffset());
        o.insert(QStringLiteral("最大滚动"), m->MaxScrollValue());
        if (out) *out = JsonBytes(o);
        return XJS_PLUGIN_OK;
    }
    if (op == QLatin1String("layout")) {
        XjsMarketWindow* m = XjsMarketWindow::Instance();
        if (!m || !m->IsOpen()) return XJS_PLUGIN_ERR_NOTFOUND;
        if (out) *out = JsonBytes(m->UiLayout());
        return XJS_PLUGIN_OK;
    }
    if (op == QLatin1String("state")) {
        QJsonObject o;
        XjsMarketWindow* m = XjsMarketWindow::Instance();
        o.insert(QStringLiteral("打开"), m && m->IsOpen());
        o.insert(QStringLiteral("详情插件"), m ? m->DetailId() : QString());
        if (m && m->IsOpen()) {
            o.insert(QStringLiteral("滚动"), m->ScrollOffset());
            o.insert(QStringLiteral("最大滚动"), m->MaxScrollValue());
            const QRect r = m->frameGeometry();
            o.insert(QStringLiteral("窗口矩形"), QJsonArray{r.left(), r.top(), r.right(), r.bottom()});
        }
        if (out) *out = JsonBytes(o);
        return XJS_PLUGIN_OK;
    }
    if (op == QLatin1String("close")) {
        XjsMarketWindow::CloseInstance();
        return XJS_PLUGIN_OK;
    }
    if (op == QLatin1String("open") || op == QLatin1String("page")) {
        XjsHostWindow* main = MainHost(mainToken);
        if (!main) return XJS_PLUGIN_ERR_NOTFOUND;
        QString err;
        if (!XjsMarketWindow::Open(main, main->Cfg().topmost, id, &err)) return XJS_PLUGIN_ERR_NOTFOUND;
        return XJS_PLUGIN_OK;
    }
    return XJS_PLUGIN_ERR_ARG;
}

QByteArray QtPluginWindowPort::CaptureMarketPng(int* wOut, int* hOut) {
    XjsMarketWindow* m = XjsMarketWindow::Instance();
    if (!m || !m->IsOpen()) return {};
    return GrabPng(m, wOut, hOut);
}

} // namespace xjs
