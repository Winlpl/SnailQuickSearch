#include "xjs_host_window.h"
#include "xjs_list_input_overlay.h"
#include "xjs_host_window_registry.h"
#include "xjs_profile_window_service.h"
#include "xjs_window_chrome.h"
#include "xjs_url_protocol.h"
#include "xjs_nl_host.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QCursor>
#include <QDateTime>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QInputMethod>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMenu>
#include <QAction>
#include <QMimeData>
#include <QMouseEvent>
#include <QToolTip>
#include <QtDebug>
#include <QTimer>
#include <QTextLayout>
#include <QTextOption>
#include <QPainter>
#include <QPainterPath>
#include <QPixmapCache>
#include <QSaveFile>
#include <QScreen>
#include <QSet>
#include <QStyleHints>
#include <QUrl>
#include <QUrlQuery>
#include <QVector>
#include <QWheelEvent>
#include <QWindow>

#include "xjs_category_icons.h"
#include "xjs_feedback_service.h"
#include "xjs_crash_service.h"
#include "xjs_update_service.h"
#include "xjs_window_token_registry.h"
#include "xjs_tray_service.h"
#include "xjs_hotkey_service.h"

#include "自然语言/xjs_nl.h"   /* XJS_AIERR_*：一句话 toast 按错误种类分岔 */

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <QRegularExpression>
#include "xjs_app.h"
#include "xjs_at_menu.h"
#include "xjs_chrome.h"
#include "xjs_columns.h"
#include "xjs_config.h"
#include "xjs_market_window.h"
#include "xjs_preview_service.h"
#include "xjs_plugin_host.h"
#include "xjs_plugin_sdk.h"
#include "xjs_dims.h"
#include "xjs_i18n.h"
#include "xjs_menu.h"
#include "xjs_path_rule.h"
#include "xjs_shell.h"
#include "xjs_text_edit.h"
#include "xjs_url_params.h"
#include <algorithm>
#include <functional>
#include "xjs_settings_window_service.h"
#include "xunjieso.h"


namespace xjs {

/* preview 接管 requestId 全进程递增：SDK 交付只带 requestId，不能按窗口各发一套（会撞号）。 */
static int s_previewRequestSeq = 0;

/* 大批量文件操作提示阈值（参照 XJS_BULK_WARN_N）：复制文件/剪切/删除三条重活共用。 */
static constexpr int kXjsBulkWarnN = 30000;

/*
 * 剪贴板写入令牌（参照 g_clipSeqOurs + WM_CLIPBOARDUPDATE）：
 * Windows 取系统序列号，任何进程（包括自己）写剪贴板都会递增；Linux 取 Qt 剪贴板所有权，
 * 外部程序抢到 selection 后为 false。只比较令牌，不比较文本——外部程序写回完全相同的
 * 文本时序列号/所有权仍然变了，剪切灰显必须跟着失效。
 */
static quint64 ClipboardWriteToken() {
#ifdef Q_OS_WIN
    return static_cast<quint64>(GetClipboardSequenceNumber());
#else
    return QGuiApplication::clipboard()->ownsClipboard() ? 1u : 0u;
#endif
}

/* 参照 g_clipSeqOurs 是进程级唯一：任一窗口写剪贴板都更新同一令牌，
   否则 B 窗自写会被 A 窗当成“外部替换”而误清 A 的剪切灰显。 */
struct ClipboardWriteGate {
    quint64 token = 0;
    bool    selfWrite = false;
};
static ClipboardWriteGate s_clipGate;

/* Toast 透明覆盖子控件：绘制/鼠标全部回调宿主，自身不持有业务状态。
   为什么必须独立成子控件：插件预览面板是宿主内真实 QWidget 子树，直接画在宿主
   paintEvent 里会被子控件盖住（媒体预览打开时 Toast 整张消失），且点击到不了宿主。 */
class ToastOverlayWidget : public QWidget {
public:
    explicit ToastOverlayWidget(QWidget* parent) : QWidget(parent) {
        setObjectName(QStringLiteral("xjsToastOverlay"));
        setAttribute(Qt::WA_TranslucentBackground, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setFocusPolicy(Qt::NoFocus);
        setMouseTracking(true);
    }
    std::function<void(QPainter&)> onPaint;
    std::function<void(QMouseEvent*)> onPress, onMove, onRelease, onDblClick;
    std::function<void()> onLeave;
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        if (onPaint) onPaint(p);
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (onPress) onPress(e); else e->ignore();
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (onMove) onMove(e); else e->ignore();
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (onRelease) onRelease(e); else e->ignore();
    }
    void mouseDoubleClickEvent(QMouseEvent* e) override {
        if (onDblClick) onDblClick(e); else e->ignore();
    }
    void leaveEvent(QEvent* e) override {
        if (onLeave) onLeave();
        QWidget::leaveEvent(e);
    }
};

/* 全窗模态层覆盖子控件：宿主画布里画的弹层（删除/确认/别名/模式卡、新手引导、灯箱）
   改由本控件承载绘制与鼠标事件，自身不持有业务状态，全部回调宿主。
   为什么独立成原生子控件：右侧插件预览面板是宿主内真实 QWidget 子树（甚至第三方面板
   自带原生 HWND 子窗），宿主 paintEvent 画的东西压不过它；原生子窗 raise 后同级 Z 序最顶，
   不改任何插件即可盖住。内容始终自铺不透明底（打开前整窗快照 / 卡片自带模糊底），
   不依赖透明子窗（Windows 上透明只支持顶层窗）。 */
class ModalOverlayWidget : public QWidget {
public:
    explicit ModalOverlayWidget(QWidget* parent) : QWidget(parent) {
        setObjectName(QStringLiteral("xjsModalOverlay"));
        setAttribute(Qt::WA_NativeWindow, true);
        setAttribute(Qt::WA_OpaquePaintEvent, true);
        setFocusPolicy(Qt::NoFocus);
        setMouseTracking(true);
    }
    std::function<void(QPainter&)> onPaint;
    std::function<void(QMouseEvent*)> onPress, onMove, onRelease, onDblClick;
    std::function<void(QWheelEvent*)> onWheel;
    std::function<void(QContextMenuEvent*)> onContextMenu;
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        if (onPaint) onPaint(p);
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (onPress) onPress(e); else e->ignore();
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (onMove) onMove(e); else e->ignore();
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (onRelease) onRelease(e); else e->ignore();
    }
    void mouseDoubleClickEvent(QMouseEvent* e) override {
        if (onDblClick) onDblClick(e); else e->ignore();
    }
    void wheelEvent(QWheelEvent* e) override {
        if (onWheel) onWheel(e); else e->ignore();
    }
    void contextMenuEvent(QContextMenuEvent* e) override {
        if (onContextMenu) onContextMenu(e); else e->ignore();
    }
};


bool XjsHostWindow::IsZoomed() const {
    return xjs::WindowZoomed(const_cast<XjsHostWindow*>(this));
}

void XjsHostWindow::SetZoomed(bool on) {
    xjs::SetWindowZoomed(this, on);
}

/* 窗口实例表：多窗口切换与设置-窗口管理共用；登记/注销在 HostWindowRegistry。 */

/* 双击 Ctrl 目标（进程级，对应现有版 g_doubleCtrlTarget）：空 = 禁用；否则按档案名匹配。
   状态已收进 HotkeyService；设置-通用 与轮询共用同一份。 */
QString DoubleCtrlTarget() {
    return HotkeyService::Instance().DoubleCtrlTarget();
}

void SetDoubleCtrlTarget(const QString& name) {
    HotkeyService::Instance().SetDoubleCtrlTarget(name);
}

/* 档案数据唯一 owner 在 App::Get().profiles；宿主不再保留文件级同名包装。 */
/* 新窗无档案时跟随主窗配置（现有版构造里的 Main 分支） */
/* 新档案的“上一次搜索词”种子由 HostWindowRegistry 提供。 */

int XjsHostWindow::PendingSearchIconCount() {
    const int fp = m_run.Fingerprint();
    return fp >= 0 ? m_win.Eng().PendingIconCount(fp) : 0;
}

/* 档案表 → 热键服务入参由 HotkeyService::SyncProfiles 读取。 */

namespace {

/* Filter.json 的一条分类：名称 / 扩展名清单 / 图标主键。
   正式文件是合法 JSON；极端手改导致解析失败时只回退“名称”列表，分类筛选仍可用。 */
struct FilterCatInfo {
    QString name;
    QStringList exts;
    QString iconKey;
};

QVector<FilterCatInfo> LoadFilterCatalog() {
    QVector<FilterCatInfo> out;
    const QString path = ConfigFilePath(QStringLiteral("Filter.json"));
    if (path.isEmpty()) return out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QByteArray bytes = f.readAll();
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error == QJsonParseError::NoError && doc.isArray()) {
        for (const QJsonValue& v : doc.array()) {
            const QJsonObject o = v.toObject();
            FilterCatInfo info;
            info.name = o.value(QStringLiteral("名称")).toString().trimmed();
            if (info.name.isEmpty()) continue;
            info.iconKey = o.value(QStringLiteral("图标")).toString().trimmed();
            const QString suffix = o.value(QStringLiteral("后缀")).toString();
            for (const QString& raw : suffix.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                QString ext = raw.trimmed().toLower();
                while (ext.startsWith(QLatin1Char('.'))) ext.remove(0, 1);
                if (!ext.isEmpty()) info.exts << ext;
            }
            out.push_back(info);
        }
        if (!out.isEmpty()) return out;
    }

    /* 回退：只认名称，保证分类栏不至于空白 */
    const QString text = QString::fromUtf8(bytes);
    static const QRegularExpression re(QStringLiteral("\"名称\"\\s*:\\s*\"([^\"]*)\""));
    auto it = re.globalMatch(text);
    while (it.hasNext()) {
        const QString name = it.next().captured(1).trimmed();
        if (!name.isEmpty()) out.push_back({name, {}, {}});
    }
    return out;
}

/* 分类栏/筛选菜单用的分类名（跳过“全部”）。 */
QStringList LoadFilterCategories() {
    QStringList out;
    for (const FilterCatInfo& info : LoadFilterCatalog())
        if (info.name != QStringLiteral("全部")) out << info.name;
    return out;
}

/* 需要画右侧下拉箭头的分类：只有真的带后缀的分类才画。 */
QStringList LoadFilterDropdownCategories() {
    QStringList out;
    for (const FilterCatInfo& info : LoadFilterCatalog())
        if (info.name != QStringLiteral("全部") && !info.exts.isEmpty()) out << info.name;
    return out;
}

/* 菜单扩展名项的动作下标表：顺序必须与 BuildFilterMenuItems 建子项时完全一致。 */
QStringList FilterExtensionChoices() {
    QStringList out;
    for (const FilterCatInfo& info : LoadFilterCatalog()) {
        if (info.name == QStringLiteral("全部")) continue;
        for (const QString& ext : info.exts) out << ext;
    }
    return out;
}

/* 一句话收藏的占位符替换上下文（路径/父目录/文件名/主文件名/扩展名） */
struct AiFav { QString name; QString target; QString text; };
struct FavCtx {
    bool isDir = false;
    QString path, parent, name, stem, ext;
};

bool FavHardSep(QChar c) {
    return c == QLatin1Char(',') || c == QStringLiteral("，").at(0) ||
           c == QLatin1Char(';') || c == QStringLiteral("；").at(0) ||
           c == QStringLiteral("。").at(0) || c == QLatin1Char('!') ||
           c == QStringLiteral("！").at(0) || c == QLatin1Char('?') ||
           c == QStringLiteral("？").at(0) || c == QLatin1Char('\n') || c == QLatin1Char('\r');
}

bool FavCtxOf(const RowInfo& rd, FavCtx* cx) {
    if (!rd.valid || rd.path.isEmpty() || !cx) return false;
    *cx = FavCtx{};
    const QString p = rd.path;
    cx->path = p;
    cx->isDir = rd.isDir || rd.isDrive;
    const QFileInfo fi(p);
    const QString base = fi.fileName().isEmpty() ? p : fi.fileName();
    cx->name = base;
    if (cx->isDir) {
        cx->parent = p;
        if (!cx->parent.endsWith(QLatin1Char('/')) && !cx->parent.endsWith(QLatin1Char('\\')))
            cx->parent += QDir::separator();
        cx->stem = base;
    } else {
        cx->parent = fi.path() + QDir::separator();
        const int dot = base.lastIndexOf(QLatin1Char('.'));
        if (dot > 0) {
            cx->stem = base.left(dot);
            cx->ext = base.mid(dot + 1);
        } else {
            cx->stem = base;
        }
    }
    return true;
}

bool FavSubstitute(const AiFav& f, const FavCtx& cx, QString* out, QString* why) {
    if (out) out->clear();
    if (why) why->clear();
    QString r;
    for (int i = 0; i < f.text.size();) {
        if (f.text.at(i) != QLatin1Char('{')) { r += f.text.at(i); ++i; continue; }
        const int e = f.text.indexOf(QLatin1Char('}'), i);
        if (e < 0) { r += f.text.at(i); ++i; continue; }
        const QString tok = f.text.mid(i + 1, e - i - 1);
        QString val;
        if (tok == QStringLiteral("路径")) val = cx.path;
        else if (tok == QStringLiteral("父目录")) val = cx.parent;
        else if (tok == QStringLiteral("文件名")) val = cx.name;
        else if (tok == QStringLiteral("主文件名")) val = cx.stem;
        else if (tok == QStringLiteral("扩展名")) val = cx.ext;
        else { if (why) *why = QStringLiteral("收藏.未知占位符"); return false; }
        if (val.isEmpty()) {
            if (why) *why = (tok == QStringLiteral("扩展名")) ? QStringLiteral("收藏.没有扩展名")
                                                              : QStringLiteral("收藏.缺属性");
            return false;
        }
        for (const QChar ch : val) {
            if (FavHardSep(ch)) { if (why) *why = QStringLiteral("收藏.值含分隔符"); return false; }
        }
        r += val;
        i = e + 1;
    }
    if (out) *out = r;
    return true;
}
/* 内容里的 {…} 只认五个已知占位符（没配对的 { 当字面量放行，与 FavSubstitute 同一判据）：
   参照 XjsAiFavTokensOk，装载滤条与替换共用这一份，不许抄第二张占位符表 */
bool AiFavTokensOk(const QString& text) {
    for (int i = text.indexOf(QLatin1Char('{')); i >= 0; i = text.indexOf(QLatin1Char('{'), i + 1)) {
        const int e = text.indexOf(QLatin1Char('}'), i);
        if (e < 0) break;
        const QString tok = text.mid(i + 1, e - i - 1);
        if (tok != QStringLiteral("路径") && tok != QStringLiteral("父目录") &&
            tok != QStringLiteral("文件名") && tok != QStringLiteral("主文件名") &&
            tok != QStringLiteral("扩展名"))
            return false;
        i = e;
    }
    return true;
}

QVector<AiFav> LoadAiFavs() {
    QVector<AiFav> out;
    const QString path = ConfigFilePath(QStringLiteral("一句话收藏.json"));
    if (path.isEmpty()) return out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return out;
    QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    /* 只写了一条忘打中括号也收（参照 XjsAiFavLoad 的同款宽容） */
    QJsonArray arr;
    if (doc.isObject()) arr.push_back(doc.object());
    else arr = doc.array();
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        AiFav it;
        it.name = o.value(QStringLiteral("名称")).toString();
        it.target = o.value(QStringLiteral("目标")).toString();
        it.text = o.value(QStringLiteral("内容")).toString().trimmed();
        if (it.text.isEmpty() || !AiFavTokensOk(it.text)) continue;
        if (it.target != QStringLiteral("文件夹") && it.target != QStringLiteral("文件"))
            it.target.clear();   /* 只认 文件夹/文件，别的值当空（= 都可用） */
        out.push_back(it);
    }
    return out;
}

bool SaveAiFavs(const QVector<AiFav>& favs) {
    const QString path = ConfigFilePath(QStringLiteral("一句话收藏.json"));
    if (path.isEmpty()) return false;
    QJsonArray arr;
    for (const AiFav& f : favs) {
        if (f.text.isEmpty()) continue;
        QJsonObject o;
        if (!f.name.isEmpty()) o.insert(QStringLiteral("名称"), f.name);
        if (!f.target.isEmpty()) o.insert(QStringLiteral("目标"), f.target);
        o.insert(QStringLiteral("内容"), f.text);
        arr.push_back(o);
    }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(QJsonDocument(arr).toJson(QJsonDocument::Indented));
    return f.commit();
}

/* 参照 XjsAiFavAdd：同句已在收藏里 = 拒加（回 false 让调用方给“已在收藏中”的回声） */
bool AiFavAdd(const QString& text) {
    const QString t = text.trimmed();
    if (t.isEmpty()) return false;
    QVector<AiFav> favs = LoadAiFavs();
    for (const AiFav& f : favs)
        if (f.text.compare(t, Qt::CaseSensitive) == 0) return false;
    AiFav it;
    it.text = t;
    favs.push_back(it);
    return SaveAiFavs(favs);
}

/* `@` 候选的过滤关键词：全拼 + 首字母（与现有版“@sj 命中修改时间”同义） */
QString AtKeyWords(int dim) {
    switch (dim) {
    case TD_AI:       return QStringLiteral("yijuhua yjh renhua ziran yuyan ai");
    case TD_NAME:     return QStringLiteral("wenjianming wjm mingcheng name");
    case TD_CONTENT:  return QStringLiteral("wenjianneirong wjnr neirong content");
    case TD_CTIME:    return QStringLiteral("chuangjianshijian cjsj chuangjian ctime");
    case TD_MTIME:    return QStringLiteral("xiugaishijian xgsj xiugai shijian mtime");
    case TD_ATIME:    return QStringLiteral("fangwenshijian fwsj fangwen atime");
    case TD_SIZE:     return QStringLiteral("daxiao dx wenjiandaxiao size");
    case TD_TYPE:     return QStringLiteral("fenlei fl leixing type");
    case TD_ATTR:     return QStringLiteral("shuxing sx attr");
    case TD_SCORE:    return QStringLiteral("pingfen pf score");
    case TD_SORT:     return QStringLiteral("paixu px sort");
    case TD_PATH:     return QStringLiteral("lujing lj suozai path");
    case TD_EXT:      return QStringLiteral("kuozhanming kzm houzhui ext");
    case TD_SQL:      return QStringLiteral("sql yuju");
    case TD_CONTAIN:  return QStringLiteral("baohan bh contain");
    case TD_STAT:     return QStringLiteral("tongji tj stat");
    case TD_GROUP:    return QStringLiteral("fenzu fz group");
    case TD_DEPTH:    return QStringLiteral("cengshu cs shendu depth");
    case TD_DOCCOUNT: return QStringLiteral("mulujishu mljs zijixiang doccount");
    case TD_CHART:    return QStringLiteral("tubiao tb zihui chart");
    default:          return QString();
    }
}

/* 内置五档：模式菜单与 @ 候选共用同一份名称/简介（禁止两处各写一份） */
const char* const kQtModeName[5] = {"通配符", "正则表达式", "SQL", "Lua 过滤", "Lua 执行"};
const char* const kQtModeDesc[5] = {
    "支持 * ? 通配与拼音/首拼搜索",
    "按正则语法匹配文件名",
    "执行 SQL 语句查询 (SELECT ...)",
    "用 Lua 表达式过滤每个文件 (f 为文件信息)",
    "脚本即程序: 自己遍历数据库、自己排序 (return ID 数组)" };

QString QtModeName(int i) { return (i >= 0 && i < 5) ? QString::fromUtf8(kQtModeName[i]) : QString(); }
QString QtModeDesc(int i) { return (i >= 0 && i < 5) ? QString::fromUtf8(kQtModeDesc[i]) : QString(); }

/* 自定义模式按 id 定位（编辑/删除用；返回可写指针，找不到 = 空） */
CustomMode* FindCustomMode(const QString& id) {
    if (id.isEmpty()) return nullptr;
    for (CustomMode& m : App::Get().customModes)
        if (m.id == id) return &m;
    return nullptr;
}

/* 模式名转胶囊（参照 XjsHostedWordAsTag 的非执行分支）：同名多来源合并/刷新，否则链尾新增一颗。
   模式编辑后标签按当前来源现取新模板，不改标签的显示词。 */
void AddCustomModeTag(XjsSearchWindow& win, const CustomMode& cm) {
    const int before = win.Tags().items.size();
    if (!win.Tags().AddModeByName(cm.name, win.Title())) return;
    win.RefreshTagsLayout();   /* 名称/来源数变了 = 胶囊宽度变，必须重排 */
    if (win.Tags().items.size() != before) win.UndoRecord();
}

/* 插件模板模式转胶囊：与同名用户模式合并为同一颗多来源胶囊（active 保留/取首来源）。
   模板在 QueryJson/来源菜单里按当前来源现取（插件禁用/卸载后该来源被 prune）。 */
void AddPluginModeTag(XjsSearchWindow& win, const PluginModeInfo& pm) {
    const int before = win.Tags().items.size();
    if (!win.Tags().AddModeByName(pm.name, win.Title())) return;
    win.RefreshTagsLayout();
    if (win.Tags().items.size() != before) win.UndoRecord();
}

/* ==================== 胶囊「这一档」的持久开关 ====================
   声明/覆盖/记账三件事都在标签层（xjs_tags）：值收口与候选点选两条路共用同一个
   TagHistoryRemember，这里的菜单只是那套开关的第二个消费者。 */
enum { kDimFlagHistory = TAG_DIM_HISTORY, kDimFlagAutoOpen = TAG_DIM_AUTOOPEN,
       kDimFlagCache = TAG_DIM_CACHE };

/* 模式删除：把本窗链上引用该来源的胶囊摘掉；多来源标签只剔除该来源并尽量保留当前 active，
   来源清空的整颗移除（参照 XjsHostedPurgeMode）。返回 true = 链变了 */
bool PurgeCustomModeTags(XjsSearchWindow& win, const QString& id) {
    bool changed = false;
    TagStrip& ts = win.Tags();
    for (int i = ts.items.size() - 1; i >= 0; --i) {
        InputTag& t = ts.items[i];
        if (t.dim != TD_CMODE) continue;
        TagModeSource active;
        const bool hasActive = t.modeActive >= 0 && t.modeActive < t.modeSources.size();
        if (hasActive) active = t.modeSources.at(t.modeActive);
        bool removed = false;
        for (int s = t.modeSources.size() - 1; s >= 0; --s) {
            const TagModeSource& src = t.modeSources.at(s);
            const bool hit = (!src.plugin && src.customId == id) ||
                             (src.plugin && src.modeId == id);
            if (!hit) continue;
            t.modeSources.remove(s);
            removed = true;
        }
        if (!removed) continue;
        changed = true;
        if (t.modeSources.isEmpty()) {
            win.RemoveTag(i);
            continue;
        }
        t.modeActive = 0;
        if (hasActive) {
            for (int s = 0; s < t.modeSources.size(); ++s) {
                if (t.modeSources[s] == active) { t.modeActive = s; break; }
            }
        }
    }
    return changed;
}

} // namespace

/* D-453：搜索框光标画进主窗自己的表面。
   早先把光标做成一个独立 Qt::ToolTip 顶层窗（自带原生表面 + 置顶），它不受主窗裁剪，
   主窗被别的进程盖住时那条 1px 仍会闪在桌面最上层（实测能在资源管理器、豆包窗口上闪）。
   顶层窗这个形态本身就不成立，改回窗内绘制：画布背缓冲永远不含光标，闪烁只标脏它
   那一小条，paintEvent 走背缓冲局部贴回快路径，代价与原来的子控件相当。
   位置按 XjsSearchWindow::EditCaretRect（与画布文字同一原点 + 滚动），颜色按皮肤文字色。 */
QRect XjsHostWindow::CaretRectInWindow() const {
    const bool want = isActiveWindow() && isVisible() && m_win.CaretActive() && !m_lb.Active();
    if (!want) return QRect();
    const QRectF cr = m_win.EditCaretRect();
    if (cr.isEmpty()) return QRect();
    const qreal z = UiZoom();
    return QRect(QPoint(qRound(cr.left() * z), qRound(cr.top() * z)),
                 QSize(qMax(1, qRound(cr.width() * z)), qMax(1, qRound(cr.height() * z))));
}

/* 光标区标脏：旧位置 + 新位置一起刷，挪动时不把上一帧的 1px 留在别处 */
void XjsHostWindow::SyncCaretDot() {
    const QRect r = CaretRectInWindow();
    const QRect dirty = m_caretRect.united(r);
    if (dirty.isEmpty()) return;
    m_caretRect = r;
    update(dirty);
}

/* paintEvent 末尾补画：本帧现算几何（标脏后又被打字/滚动改掉时，补一次下一帧）。
   相位关只留底色 —— 上方刚贴回的背缓冲本来就没有光标，这一刷就是擦除。 */
void XjsHostWindow::PaintSearchCaret(QPainter& p) {
    const QRect r = CaretRectInWindow();
    if (r != m_caretRect) {
        const QRect dirty = m_caretRect.united(r);
        m_caretRect = r;
        if (!dirty.isEmpty()) update(dirty);   /* 本帧没覆盖到 = 下一帧补上 */
    }
    if (r.isEmpty() || !m_win.CaretOn()) return;
    p.fillRect(r, m_win.EditValueError() ? m_win.SkinColors().err : m_win.SkinColors().text);
}

/* 光标闪烁的唯一开关：窗口失焦或编辑权被别名卡/模式卡接管时停表，回来再起。
   定时器回调里也兜底停一次，避免新增 SetCaretActive(false) 路径漏接。 */
void XjsHostWindow::SyncCaretBlink() {
    const bool want = isActiveWindow() && m_win.CaretActive();
    if (want) {
        if (!m_caretBlink.isActive()) m_caretBlink.start();
    } else if (m_caretBlink.isActive()) {
        m_caretBlink.stop();
    }
    SyncCaretDot();
}

/* 删除确认卡的按钮文字：单行，超宽打省略号（与自绘控件层同一口径） */
XjsHostWindow::XjsHostWindow(QWidget* parent, bool independent, const QString& profileId, bool freshProfile,
                             bool sharedEngine)
    : QWidget(parent),
    m_ownEngine((independent || sharedEngine) ? std::make_unique<Engine>() : nullptr),
    m_independent(independent),
    m_win(QStringLiteral("蜗牛快搜")) {
    m_pluginToken = WindowTokenRegistry::Instance().Add(this);
    /* 插件列表绘制桥 (list.paint): UI 层不依赖插件宿主, 经这个窄口把绘制帧交给插件回调 */
    m_win.SetListPaintHook([this](QPainter& p, int scope, int rowIndex, int rowFileId,
                                  const QRectF& bounds, qreal scrollY, qreal* contentH,
                                  bool* viewportLocal) -> int {
        return PluginHost::Instance().PaintList(m_pluginToken, scope, rowIndex, rowFileId, p, bounds,
                                                scrollY, contentH, viewportLocal);
    });
    /* list.paint 输入框浮层: 插件声明 -> 宿主叠真实 QLineEdit; 编辑/回车/失焦经 Sink 回插件 */
    m_listInputs = std::make_unique<XjsListInputOverlay>(this);
    m_listInputs->SetSink([this](int kind, int scope, int rowIndex, int rowFileId,
                                 const QString& id, const QString& value, int index, int checked) {
        XjsListInputEvent ev{};
        ev.kind = kind;
        ev.scope = scope;
        ev.rowIndex = rowIndex;
        ev.rowFileId = rowFileId;
        ev.button = 0;
        ev.mods = 0;
        ev.index = index;
        ev.checked = checked;
        ev.scrollY = float(m_win.ChartScrollY());
        ev.contentH = float(m_win.ChartContentH());
        const QByteArray idU = id.toUtf8();
        const QByteArray valU = value.toUtf8();
        ev.inputIdUtf8 = idU.constData();
        ev.valueUtf8 = valU.constData();
        PluginHost::Instance().DispatchListInput(m_pluginToken, ev);
    });
    setAcceptDrops(true);   /* 侧栏插件分组要接受资源管理器/列表拖入 */
    SettingsWindowService::Instance().SetTopmostApplier(
        [](QWidget* w, bool on) { xjs::SyncChildTopmost(w, on); });
    App::Get().profiles.EnsureLoaded();
    const bool newProfile = freshProfile || profileId.isEmpty() || App::Get().profiles.IndexOfId(profileId) < 0;
    QString resolvedProfileId = profileId;
    if (resolvedProfileId.isEmpty())
        resolvedProfileId = independent ? ProfileWindowService::Instance().NewProfileId()
                                   : QStringLiteral("main");
    if (App::Get().profiles.IndexOfId(resolvedProfileId) < 0)
        resolvedProfileId = ProfileWindowService::Instance().NewProfileId();
    m_session.Initialize(resolvedProfileId, newProfile);
    /* 档案名先落到窗口标题：后面任何一次布局重算都按它修剪窗口专属模式来源，
       不能等到填过初始搜索词之后才设（那时档案名还是占位产品名）。 */
    m_win.SetTitle(m_session.Name());
    setWindowTitle(m_session.Name());
    const bool hadProfileCfg = m_session.HadProfileConfig();
    m_win.SetConfig(&m_session.Cfg());
    m_win.ApplyConfig(m_session.Cfg());
    LoadProfileSkin();   /* 本窗皮肤色板按本窗档案载入，与全局皮肤镜像解耦 */
    /* 预览关掉时先收接管面板：WebView2 子窗挂在预览体上，宿主只藏预览不会
       触发插件 PANEL_CLOSE，子窗会留在原位置。 */
    m_win.SetPreviewVisibleHook([this](bool on) {
        if (!on && m_win.PluginPanelActive())
            PluginHost::Instance().ClosePanel(m_pluginToken);
    });
    m_win.SetPreviewGeometryHook([this]() {
        SyncPluginPanelWidgetGeometry();
        /* 分隔条拖动中只更新布局，等松开再派一次 RESIZE；否则每个像素都让插件重画。 */
        if (m_win.PluginPanelActive() && !m_win.PreviewDragging())
            PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_RESIZE, 0, 0);
    });
    m_win.SetFilterCategories(LoadFilterCategories());
    m_win.SetFilterDropdownCategories(LoadFilterDropdownCategories());
    setProperty("xjsUiZoom", m_session.Cfg().uiZoom / 10.0);   /* 弹出菜单等附属窗按同一页面缩放排版 */
    /* 每窗语言只进共享语言包缓存，不替换进程默认表 g_map；
       本窗绘制/事件里的 Tr 由 LangScope 绑定 m_session.Cfg().language 解析。
       主窗额外认领进程默认语言表，供未绑定窗口的进程级文案读取。 */
    EnsureLanguagePack(m_session.Cfg().language);
    setProperty("xjsLanguage", m_session.Cfg().language);   /* 本窗弹层菜单按本窗语言解析 */
    if (m_session.ProfileId() == QLatin1String("main")) {
        const QString lp = FindLanguageFile(EffectiveLanguageCode(m_session.Cfg().language));
        QString lerr;
        if (!lp.isEmpty()) LoadLanguage(lp, &lerr);
        /* 进程默认种子/镜像 = 主窗档案快照（子窗档案互不覆盖）。 */
        App::Get().winCfg = m_session.Cfg();
        SyncGlobalSkinMirror();
    }
    m_win.SetHistoryAll(m_session.Cfg().history);   /* 每窗历史回填（档案条目"搜索历史"，落账后即时写回） */
    /* 创建套用（现有版 ApplyCreateSetup）：按本档案“新窗口初始搜索词”预填。
       指定关键词直接填；上一次搜索词先读档案，空则回落主窗当前词（无档案新窗同口径）。
       引擎加载完成后由 m_idle 补跑首搜，窗口亮出来即有结果。 */
    {
        QString fill;
        if (m_session.Cfg().createFill == 1) fill = m_session.Cfg().createKeyword;
        else if (m_session.Cfg().createFill == 2) {
            fill = m_session.Cfg().lastSearch;
            if (fill.isEmpty() && m_session.ProfileId() != QLatin1String("main")) fill = HostWindowRegistry::Instance().MainSearchText();
        }
        if (!fill.isEmpty()) m_win.SetText(fill, false);
    }
    /* 新窗口只建自己的结果对象；数据库句柄共享主引擎（一个进程一份库）。 */
    if (m_ownEngine) {
        QString err;
        const bool opened = sharedEngine
                                ? m_ownEngine->OpenShared(App::Get().engine.Handle(), &err)
                                : m_ownEngine->Open(&err);
        if (!opened) {
            qWarning().noquote() << "新窗口引擎打开失败:" << err;
            /* 共享引擎拿不到主库时不要把半成品包装层挂给窗口（它没有结果对象，
               失败/图标通知会落空）；退回 App 进程引擎，与首窗同一条路。 */
            if (sharedEngine) m_ownEngine.reset();
        } else {
            m_win.SetEngine(m_ownEngine.get());
        }
    }
    /* 每窗 match 与搜索范围下发到本窗实际使用的 Engine（主窗 = App 进程引擎，
       子窗 = 共享数据库但独立结果对象的 m_ownEngine）：重启后主窗档案同样生效，
       显式未设范围的档案也清掉本 Engine 上的旧范围，不继承别的窗口。 */
    m_win.Eng().ApplyMatchConfig(m_session.Cfg().match);
    m_win.Eng().SetScopeFilter(m_session.Cfg());
    /* 全新档案窗跟随主窗当前搜索模式与搜索对象（参照 xjs_app.cpp:441-442
       的 Main 分支；档案里不存这两项，重启后仍按默认，不能从持久配置代抄） */
    if (m_session.NewProfile() && m_session.ProfileId() != QLatin1String("main")) {
        if (XjsHostWindow* main = HostWindowRegistry::Instance().Main()) {
            m_win.SetMode(main->Window().Mode());
            m_win.SetContentSearch(main->Window().ContentSearchSetting());
        }
    }
    /* 搜索失败通知挂到本窗实际用的引擎（首窗 = App 进程引擎，独立窗 = own 引擎）；
       App 引擎活得比窗久，析构按 m_failNotifyEngine 清，不留悬垂 */
    m_failNotifyEngine = m_ownEngine ? m_ownEngine.get() : &App::Get().engine;
    const auto cbGate = m_cbGate;
    m_failNotifyEngine->SetFailNotify([this, cbGate] {
        std::lock_guard<std::mutex> lk(cbGate->mu);
        if (!cbGate->alive) return;
        QMetaObject::invokeMethod(this, &XjsHostWindow::OnSearchFailedEvent, Qt::QueuedConnection);
    });
    /* 图标异步管线（现有版 Xjs_DrawIcon / Xjs_IconAsk 同款）：
       就绪广播 = 逐窗 update()（图标字节缓存进程级共享，参照广播各窗语义）；
       闸门三条拒绝线 = 旧指纹 / 尺寸档≠当前视图像素 / 表项不在最近一帧可见区间。
       引擎线程读窗口类只读整数字段（visFirst/visLast 渲染帧回写），不加锁不等待 */
    m_failNotifyEngine->SetIconNotify([] {
        HostWindowRegistry::Instance().UpdateAll();
    });
    m_failNotifyEngine->SetIconAsk([this, cbGate](int fp, int fileId, int itemIndex,
                                                   int iconSize, const char* info) -> int {
        std::lock_guard<std::mutex> lk(cbGate->mu);
        if (!cbGate->alive) return 0;
        if (fp != m_run.Fingerprint()) return 0;                                 // ① 旧搜索残留
        if (info && strcmp(info, "lua-chart") == 0) return 1;                    // Lua 图表只对可见行取图标
        if (info && strstr(info, "preview"))                                     // 预览卡小图：只取当前预览文件
            return fileId == m_win.PreviewFileId() ? 1 : 0;
        if (iconSize != int(dims::kIconPx[m_win.ViewMode()] * m_win.UiZoom() + 0.5)) return 0; // ② 尺寸档（含页面缩放）
        if (itemIndex < m_win.VisFirst() || itemIndex > m_win.VisLast()) return 0;   // ③ 屏外
        return 1;
    });
    /* 搜索节奏事件驱动（现有版 Xjs_SearchComplete/Xjs_SearchPartial 同语义）：
       完成/增量都经 invokeMethod 排队落 UI 线程；PARTIAL 用合并闸（已排队不再投），
       引擎每批一投、UI 每轮事件循环至多处理一次，高频批不淹没事件队列 */
    m_failNotifyEngine->SetCompleteNotify([this, cbGate](int fp) {
        std::lock_guard<std::mutex> lk(cbGate->mu);
        if (!cbGate->alive) return;
        QMetaObject::invokeMethod(this, [this, fp] { OnSearchCompleteEvent(fp); },
                                  Qt::QueuedConnection);
    });
    m_failNotifyEngine->SetPartialNotify([this, cbGate] {
        std::lock_guard<std::mutex> lk(cbGate->mu);
        if (!cbGate->alive) return;
        if (m_partialQueued.exchange(true)) return;
        QMetaObject::invokeMethod(this, &XjsHostWindow::OnSearchPartialEvent, Qt::QueuedConnection);
    });
    /* 文件同步变化（XJS_RESULT_EVENT_CHANGE，引擎写锁内）：排到 UI 线程，200ms 合并后
       按结果对象重收行；删除/外部新建删除都在这里落到列表（现有版 XjsSyncWatchTick 同义） */
    m_failNotifyEngine->SetChangeNotify([this, cbGate] {
        std::lock_guard<std::mutex> lk(cbGate->mu);
        if (!cbGate->alive) return;
        QMetaObject::invokeMethod(this, &XjsHostWindow::OnResultChangedEvent, Qt::QueuedConnection);
    });
    /* 无边框 + 自绘：与现有版"全自绘、无原生控件"一致 */
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
    setAttribute(Qt::WA_OpaquePaintEvent, true);   /* 全帧重绘，不需要系统擦背景 */
    {
        QPalette pal = palette();
        pal.setColor(QPalette::Window, m_win.SkinColors().bg1);
        setPalette(pal);
    }
    setAttribute(Qt::WA_InputMethodEnabled, true); /* 自绘输入框：IME 事件发到本窗 */
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(dims::kMinWidth, dims::kMinHeight);
    resize(dims::kMainWidth, dims::kMainHeight);
    /* 档案矩形恢复（参照 XjsProfileRectToCreate）：先做显示器校验再套用，
       外接屏拔掉时回落默认落点，不把窗口丢到屏幕外。 */
    {
        const int profileIndex = App::Get().profiles.IndexOfId(m_session.ProfileId());
        const QRect rc = ProfileWindowService::FitProfileRect(App::Get().profiles.Items()[profileIndex].rect);
        if (!rc.isNull()) {
            setGeometry(rc);
        } else if (QScreen* scr = QGuiApplication::primaryScreen()) {
            /* 首次运行无档案矩形：主屏工作区居中（否则按系统默认落点贴在左上角级联） */
            const QRect a = scr->availableGeometry();
            const QSize sz = size().boundedTo(a.size());
            resize(sz);
            move(a.x() + (a.width() - sz.width()) / 2, a.y() + (a.height() - sz.height()) / 2);
        }
    }
    setWindowTitle(m_win.Title());
    setWindowIcon(QApplication::windowIcon());
    /* 档案里的窗口级标志（首次构造时 ApplyConfig 只改自绘状态，原生标志在这里补） */
#ifndef Q_OS_MACOS
    /* macOS 没有每窗任务栏按钮；Qt::Tool 只会让窗口失去 Dock/任务切换归属。 */
    if (!m_session.Cfg().taskbarIcon) setWindowFlag(Qt::Tool, true);
#endif
    if (m_session.Cfg().topmost) setWindowFlag(Qt::WindowStaysOnTopHint, true);

    /* 网络业务对象 = 应用层；本窗只订阅结果，不持有请求/版本比较/组包规则 */
    m_updates = new UpdateService(AppVersionText(), this);
    connect(m_updates, &UpdateService::checkFailed, this, [this] {
        ShowToast(Tr(QStringLiteral("更新.检查失败")), true);
    });
    connect(m_updates, &UpdateService::upToDate, this, [this] {
        ShowToastType(Tr(QStringLiteral("更新.已是最新")), 3);
    });
    connect(m_updates, &UpdateService::updateAvailable, this,
            [this](const QString& latest, const QString& notes, const QString& url) {
                /* 发现新版本先摆确认卡（打开下载页 / 下次再说），确认后才开浏览器 */
                ShowUpdateAsk(Fmt(Tr(QStringLiteral("更新.发现说明")),
                                  {latest, AppVersionText(),
                                   notes.isEmpty() ? QStringLiteral("-") : notes}), url);
            });
    m_feedback = new FeedbackService(this);
    connect(m_feedback, &FeedbackService::submitted, this, [this] {
        ShowToastType(Tr(QStringLiteral("反馈.已提交")), 3);
    });
    connect(m_feedback, &FeedbackService::failed, this, [this] {
        ShowToast(Tr(QStringLiteral("反馈.提交失败")), true);
    });
    m_crash = new CrashReportService(this);
    connect(m_crash, &CrashReportService::submitted, this, [this](const QString& path) {
        CrashReportService::MarkHandled(path, QStringLiteral("sent"));
        ShowToastType(Tr(QStringLiteral("崩溃.已发送")), 3);
    });
    connect(m_crash, &CrashReportService::failed, this, [this](const QString& path) {
        CrashReportService::MarkHandled(path, QStringLiteral("failed"));
        ShowToast(Tr(QStringLiteral("崩溃.发送失败")), true);
    });

    /* 现有版逐字即搜、无节流；状态栏"正在搜索…"有 200ms 防闪（ID_TIMER_SEARCHSTATUS 同义） */
    m_statusFlash.setSingleShot(true);
    m_statusFlash.setInterval(200);
    connect(&m_statusFlash, &QTimer::timeout, this, [this] {
        if (!m_run.Running()) return;
        m_win.SetSearchMark(true);
        /* 首次越过 200ms：旧结果先清掉，后续增量行才有干净起点（快查询不会走到这里） */
        ClearResultRows();
        m_win.SetSearchProgress(0, 0, 0);
        PollSearch();   /* 同拍补第一批增量，别让列表空 100ms 才出 */
    });

    m_poll.setInterval(100);
    connect(&m_poll, &QTimer::timeout, this, [this] { PollSearch(); });

    /* 预览读盘在 PreviewService 工作线程；这里只做落地轮询。
       按需三条：①隐藏/最小化即停（唤起后 Paint 会看 PreviewPending 重启）；
       ②无 pending 即停；③pending 但内容版本没变时不再整窗 update，连续空转阶梯降频
       （30→200→500ms）—— 预览请求被独占文件卡住时，pending 可以长期为真，此前
       每 30ms 一次 update 就是 33fps 空转的源头。 */
    m_previewPoll.setInterval(30);
    connect(&m_previewPoll, &QTimer::timeout, this, [this] {
        if (!isVisible() || isMinimized()) { m_previewPoll.stop(); return; }
        if (!m_win.PreviewPending()) { m_previewPoll.stop(); return; }
        const quint64 版本 = m_win.PreviewVersion();
        PreparePreview();
        if (m_win.PreviewVersion() != 版本) {
            m_previewIdleTicks = 0;
            m_previewPoll.setInterval(30);
            update();
            return;
        }
        ++m_previewIdleTicks;
        if (m_previewIdleTicks == 4) m_previewPoll.setInterval(200);        /* 120ms 无进展：降到 5 拍/秒 */
        else if (m_previewIdleTicks == 40) m_previewPoll.setInterval(500);  /* 卡死兜底：2 拍/秒等结果 */
    });

    /* 同步变化合并闸：一阵同步风暴只刷一次。200→500ms：空闲期整窗 Paint 实测 8~11ms，
       同步事件在本机持续不断，200ms 时每秒要整窗重画 ~2 次，换来的是看不见的行变化。 */
    m_syncRefresh.setSingleShot(true);
    m_syncRefresh.setInterval(500);
    connect(&m_syncRefresh, &QTimer::timeout, this, &XjsHostWindow::RefreshAfterSync);

    /* 同步轮询拍（现有版 ID_TIMER_SYNCWATCH，100ms 轮询 / 200ms 节流）：CHANGE 回调只覆盖
       “结果对象随库收缩”，材料化结果的新建/改名没有事件，必须靠数量比对 + SYNC_AFTER
       脏标记在轮询里收口，否则外部新建文件永远进不了当前列表。 */
    m_syncPoll.setInterval(150);
    connect(&m_syncPoll, &QTimer::timeout, this, &XjsHostWindow::SyncPollTick);
    m_syncPoll.start();

    /* 遍历进度拍（现有版 WM_SCAN_PROGRESS 的宿主侧）：引擎回调只在工作线程写快照，
       这里按 400ms 读一次刷空态/状态栏；扫描结束停表并补一次首搜（扫描中不提交查询）。 */
    m_scanPoll.setInterval(400);
    connect(&m_scanPoll, &QTimer::timeout, this, [this] {
        Engine& eng = m_win.Eng();
        const ScanWatchState::Step step = m_scanWatch.Observe(eng.Scanning());
        if (step == ScanWatchState::Step::Scanning) {
            RefreshStatus();
            update();
            return;
        }
        if (step == ScanWatchState::Step::WaitNoScan) return;
        m_scanPoll.stop();
        m_win.ClearErrText();         /* 扫描中被拦下的那次提交不算错误 */
        StartSearch(true, false);     /* 补一次首搜（重建清库后列表本来为空） */
    });
    /* 首启无库时 Engine::Open 已在建窗前提交自动建索引；这里把 400ms 进度拍接上。
       数据库只在关机/重启/主动退出时落盘，扫描结束不在这里保存。
       加载期间也要起进度拍：拍子负责加载结束后的首次搜索。 */
    if (m_win.Eng().Scanning()) m_scanPoll.start();

    /* 现有版搜索历史"落账制"：输入停稳 2s 且这条链没再变才记（不是每敲一个字记一条） */
    m_histTimer.setSingleShot(true);
    m_histTimer.setInterval(2000);
    connect(&m_histTimer, &QTimer::timeout, this, [this] {
        if (m_run.Running()) { m_histTimer.start(500); return; }
        FlushHistory();
    });

    /* 多来源模式胶囊悬停 180ms 打开来源菜单（一次性；离开/换颗/清悬停即取消）。 */
    m_modeSrcTimer.setSingleShot(true);
    m_modeSrcTimer.setInterval(180);
    connect(&m_modeSrcTimer, &QTimer::timeout, this, [this] {
        const int i = m_win.Tags().hoverIndex;
        if (i < 0 || i >= m_win.Tags().items.size()) return;
        if (m_win.Tags().hoverPart != 0) return;   /* 卡体悬停（多来源 ▾ 区按卡体计） */
        const InputTag& t = m_win.Tags().items.at(i);
        if (t.dim != TD_CMODE || t.modeSources.size() < 2) return;
        ShowModeSourceMenu(i);
    });

    /* 系统前台兜底拍：Windows 上“外部唤起”后，系统可能静默把前台还给原来的程序，
       且不给本窗发 WM_ACTIVATE(WA_INACTIVE) —— Qt 记不到失焦，“失焦即关”首轮就失效。
       这里按 GetForegroundWindow 兜底判失焦（只在窗口可见时跑，200ms 一拍开销可忽略）。 */
    m_fgWatch.setInterval(200);
    connect(&m_fgWatch, &QTimer::timeout, this, &XjsHostWindow::ForegroundWatchTick);
    /* 菜单等 popup 开关会改变 QApplication::activeWindow()/activePopupWidget()（DimInactiveNow 的
       豁免判据），但不一定触发主窗 ActivationChange：焦点窗一变立即同步一次失焦暗化叠层。 */
    connect(qApp, &QGuiApplication::focusWindowChanged, this,
            [this](QWindow*) { SyncDimOverlay(); });

    m_caretBlink.setInterval(500);
    connect(&m_caretBlink, &QTimer::timeout, this, [this] {
        /* 光标跟随“编辑权”（现有版 XjsSearchCaretAttach）：窗口激活就闪，
           不因键盘路由交给列表而熄灭；其它输入接管/窗口失活才停。
           停表后由 SyncCaretBlink 在激活/弹卡关闭时恢复，失活期不再每 500ms 空转。 */
        if (!m_win.CaretActive() || !isActiveWindow()) { m_caretBlink.stop(); return; }
        m_win.SetCaretOn(!m_win.CaretOn());
        SyncCaretDot();      /* D-453：只翻相位并标脏 1px 那条，不再整窗 update()（一帧 7ms） */
    });
    SyncCaretBlink();

    /* 外部剪贴板替换：剪切行集合立即失效（参照 WM_CLIPBOARDUPDATE 只认自己最后写入的序列号）。
       不比较文本：外部程序把同一串路径再写一遍时文本相同，但剪贴板令牌已经变了。 */
    auto onClipboardChanged = [this] {
        if (s_clipGate.selfWrite || m_win.CutRows().isEmpty()) return;
        if (ClipboardWriteToken() == s_clipGate.token) return;
        m_win.ClearCutRows();
        s_clipGate.token = 0;
        update();
    };
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, onClipboardChanged);
    connect(QGuiApplication::clipboard(), &QClipboard::changed, this,
            [onClipboardChanged](QClipboard::Mode mode) {
                if (mode == QClipboard::Clipboard) onClipboardChanged();
            });

    m_idle.setInterval(400);
    connect(&m_idle, &QTimer::timeout, this, [this] {
        if (m_win.Eng().Loading()) return;
        RefreshStatus();
        /* 旧宿主 WM_LOAD_COMPLETE 的 XjsEngineApplySavedConfigs：已有库加载完成后
           必须把 Config/Alias.json 补发给引擎，否则路径别名配置一直是空的。 */
        m_win.Eng().ApplySavedAliasOnce();
        /* 库加载完成补跑首搜：有词按词，无词按“空词显示全部”判定（现有版 ApplyCreateSetup 同口径）；
           启动恢复词不入历史、不推导航栈 */
        if (!m_run.Running()) StartSearch(true, false);
        m_idle.stop();
    });

    /* 现有版 XjsListTrackTick：轨道空白按住 400ms 首延，之后 150ms/步 */
    m_sbTrack.setSingleShot(false);
    connect(&m_sbTrack, &QTimer::timeout, this, [this] { ScrollbarTrackTick(); });
    m_pvSbTrack.setSingleShot(false);
    connect(&m_pvSbTrack, &QTimer::timeout, this, [this] { PreviewScrollbarTrackTick(); });

    /* 新手引导 30ms 驱动（呼吸环/点击演示）；关引导后下一拍自停，不空转 */
    m_guideAnim.setInterval(30);
    connect(&m_guideAnim, &QTimer::timeout, this, [this] {
        if (!m_win.GuideActive()) { m_guideAnim.stop(); return; }
        if (!isVisible() || isMinimized()) return;   /* 看不见时驱帧纯烧 CPU：布局/绘制都白算 */
        update();
    });
    /* Toast 进出场/进度/复制绿勾 30ms 驱动；栈空自停，不空转 */
    m_toastTimer.setInterval(30);
    connect(&m_toastTimer, &QTimer::timeout, this, [this] { ToastTick(); });

    /* 读取上限是引擎口径，仍按进程落盘值下发（不属于每窗显示配置） */
    {
        const QJsonObject ro = App::Get().config.ReadAll();
        if (ro.contains(QStringLiteral("读取上限MB")))
            m_win.Eng().SetReadLimitMB(int(ro.value(QStringLiteral("读取上限MB")).toDouble()));
    }

    if (!m_independent && !hadProfileCfg) PersistConfig();

    if (!m_independent) EnsureTrayService();
    RefreshStatus();
    HostWindowRegistry::Instance().Add(this);
    /* 主窗持有全局快捷键的登记 hwnd：一次性注册全部档案槽（含未打开档案）。
       抓帧回归进程不加 --grab 参数时不注册，避免测试进程抢占用户真实快捷键；
       --autostart 是交互进程，热键照常注册。 */
    if (!m_independent && !xjs::IsAutomationLaunch(qApp->arguments())) {
        HotkeyService::Instance().SetHost(this,
            [](const QString& id) {
                const int idx = App::Get().profiles.IndexOfId(id);
                if (idx >= 0) ProfileWindowService::Instance().Open(idx);
            },
            [](const QString& name) {
                const int idx = ProfileWindowService::Instance().Names().indexOf(name);
                if (idx >= 0) ProfileWindowService::Instance().Open(idx);
            });
        HotkeyService::Instance().SyncProfiles();
    }
}

XjsHostWindow::~XjsHostWindow() {
    /* 先拿回调门闩：引擎线程可能已拷贝了 lambda，等它退出临界区后置 false，
       再拆回调；之后的回调只看到 alive=false，不会再碰本窗成员。 */
    if (m_cbGate) {
        std::lock_guard<std::mutex> lk(m_cbGate->mu);
        m_cbGate->alive = false;
    }
    PreviewService::Instance().CancelFullImage(reinterpret_cast<quintptr>(this));
    if (m_failNotifyEngine) {
        /* App 引擎比窗活得久：摘掉本窗挂的失败投递与图标/节奏钩子，不留悬垂 */
        m_failNotifyEngine->SetFailNotify(nullptr);
        m_failNotifyEngine->SetIconNotify(nullptr);
        m_failNotifyEngine->SetIconAsk(nullptr);
        m_failNotifyEngine->SetCompleteNotify(nullptr);
        m_failNotifyEngine->SetPartialNotify(nullptr);
        m_failNotifyEngine->SetChangeNotify(nullptr);
    }
    m_win.SetListPaintHook(nullptr);
    WindowTokenRegistry::Instance().Remove(m_pluginToken);
    m_pluginToken = 0;
    HostWindowRegistry::Instance().Remove(this);
    if (!m_independent) {
        /* 关闭即销毁口径：托盘是进程级常驻，不能随主窗一起 Stop（停了就等于“点 X 后托盘消失、
           看着像进程没了”），图标留给 MainOrCreate 重建后的新窗继续用。
           全局热键属于窗口，随窗摘掉，新窗重建时重新登记。 */
        HotkeyService::Instance().Clear();
    }
    const int pi = App::Get().profiles.IndexOfId(m_session.ProfileId());
    if (pi >= 0) {
        const QRect g = geometry();
        if (g.isValid()) App::Get().profiles.Items()[pi].rect = g;
        m_session.PersistConfig(m_win.Text());   /* 关窗时记住本档案配置与上次搜索词 */
    }
}

/* 全局快捷键换绑：按档案槽登记在主窗 hwnd，失败则恢复旧键（不留空档） */
bool XjsHostWindow::ApplyHotkey(int mod, int vk) {
    const bool ok = HotkeyService::Instance().Apply(m_session.ProfileId(), mod, vk);
    if (ok) {
        m_session.Cfg().hotkeyMod = mod;
        m_session.Cfg().hotkeyVk = vk;
        PersistConfig();
    }
    return ok;
}

bool XjsHostWindow::HotkeyActive() const {
    return HotkeyService::Instance().Active(m_session.ProfileId());
}

bool XjsHostWindow::HotkeyManaged() const {
    return HotkeyService::Instance().Managed();
}

/* 任务栏/Alt+Tab 显示开关 */
void XjsHostWindow::ApplyTaskbarIcon(bool on) {
    m_session.Cfg().taskbarIcon = on;
#ifdef Q_OS_WIN
    const bool changed = xjs::SetWindowToolWindow(this, !on);
    /* 参照 XjsSearchWindow::ApplyTaskbarIcon：改完 ex-style 后做一次可见性翻转，
       让 explorer 重建任务栏按钮；SW_SHOWNOACTIVATE 不抢前台；最小化/隐藏态跳过。 */
    if (changed) {
        const HWND hwnd = reinterpret_cast<HWND>(winId());
        if (hwnd && IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
            ShowWindow(hwnd, SW_HIDE);
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            if (m_session.Cfg().topmost) xjs::SetWindowTopmost(this, true);
        }
    }
#elif !defined(Q_OS_MACOS)
    xjs::SetWindowToolWindow(this, !on);
#endif
    PersistConfig();
    update();
}

/* 外部唤起（全局快捷键 / 单实例 / URL）：显示前置 + 搜索框聚焦 */
void XjsHostWindow::ApplyAppearPos() {
    const int p = m_session.Cfg().appearPos;
    if (p <= 0) return;   /* 0 = 之前的位置，不动 */
    if (p == 1) {         /* 跟随鼠标：左上角贴光标右下 +12，再夹进光标所在屏工作区 */
        const QPoint at = QCursor::pos() + QPoint(12, 12);
        QScreen* scr = QGuiApplication::screenAt(QCursor::pos());
        if (!scr) scr = QGuiApplication::primaryScreen();
        if (!scr) return;
        const QRect wk = scr->availableGeometry();
        move(qBound(wk.left(), at.x(), wk.right() + 1 - width()),
             qBound(wk.top(), at.y(), wk.bottom() + 1 - height()));
        return;
    }
    const int idx = p - 2;
    if (idx < 0 || idx >= 10) return;
    QScreen* scr = (idx / 5 == 0) ? QGuiApplication::primaryScreen()
                                  : QGuiApplication::screenAt(QCursor::pos());
    if (!scr) return;
    const QRect wk = scr->availableGeometry();
    int x = wk.left(), y = wk.top();
    switch (idx % 5) {
    case 1: break;                                      /* 左上 */
    case 2: x = wk.right() + 1 - width(); break;        /* 右上 */
    case 3: y = wk.bottom() + 1 - height(); break;      /* 左下 */
    case 4: x = wk.right() + 1 - width(); y = wk.bottom() + 1 - height(); break;   /* 右下 */
    default:                                            /* 居中 */
        x = wk.left() + (wk.width() - width()) / 2;
        y = wk.top() + (wk.height() - height()) / 2;
        break;
    }
    /* QRect::right/bottom 含端点，参照的夹取是右开区间口径，这里换算成 +1 减宽高 */
    x = qMax(wk.left(), qMin(x, wk.right() + 1 - width()));
    y = qMax(wk.top(), qMin(y, wk.bottom() + 1 - height()));
    move(x, y);
}

void XjsHostWindow::ActivateFromExternal() {
#ifdef Q_OS_WIN
    /* 借前台线程必须在 show 之前（参照 XjsSummonActivate 的 borrow → ShowWindow →
       SetForegroundWindow 同序）：ShowWindow 自己会尝试把窗口激活，只有已经 Attach 到
       前台输入队列时，这次“从隐藏到可见”的激活才真正落地并粘住。反过来先 show 再借，
       窗口已按“未激活”映射，补的 SetForegroundWindow 常常只短暂生效，系统随后悄悄把
       前台弹回原窗口（连 WA_INACTIVE 都不发），Qt 仍记 active —— “失焦即关”首轮失效。 */
    struct ForegroundBorrow {
        DWORD fgThread = 0;
        DWORD myThread = 0;
        bool attached = false;
        ForegroundBorrow() {
            myThread = GetCurrentThreadId();
            fgThread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
            if (fgThread && fgThread != myThread)
                attached = AttachThreadInput(myThread, fgThread, TRUE) != FALSE;
        }
        ~ForegroundBorrow() {
            if (attached) AttachThreadInput(myThread, fgThread, FALSE);
        }
    } borrow;
#endif
    /* 托盘/外部唤起时窗口可能处于 hide 态（关闭=收进托盘，或失焦自动隐藏）。
       必须先走 Qt 的 show() 让窗口重新映射并重建 backing store；
       旧代码直接还原最大化 → ShowWindow(SW_RESTORE)，
       对隐藏窗等于绕过 Qt 的 show 流程，窗口会露出未绘制的白底。 */
    const bool wasZoomed = xjs::WindowZoomed(this);
    if (!isVisible()) show();
    else if (isMinimized()) showNormal();
    /* 参照 XjsSummonActivate：只有最小化才还原，最大化窗唤起后保持最大化 */
    if (wasZoomed && !xjs::WindowZoomed(this)) xjs::SetWindowZoomed(this, true);
    if (!xjs::WindowZoomed(this) && !isMinimized()) ApplyAppearPos();
    raise();
    activateWindow();
#ifdef Q_OS_WIN
    /* Qt 的 activateWindow 在“窗口刚 show、Qt 仍认为自己是 active”时可能不发
       SetForegroundWindow；前台锁场景再补一次原生调用（仍在 borrow 作用域内）。
       不要用 SetActiveWindow：它只改“本线程的活动窗”并发一条伪造的 WM_ACTIVATE，
       系统前台并没真过来 —— Qt 记成 active 后，真正失焦时的 WM_ACTIVATE(WA_INACTIVE)
       永远不来，“失焦即关”会变成“先点窗、再点别处”才生效。 */
    if (HWND native = reinterpret_cast<HWND>(winId())) {
        BringWindowToTop(native);
        SetForegroundWindow(native);
    }
#endif
    FocusSearch(true);
    m_win.SetCaretOn(true);
    update();
}

/* ---------------- 状态 ---------------- */

void XjsHostWindow::DevSetQuery(const QString& kw) {
    m_win.SetText(kw, false);
    FocusSearch(true);
    
    StartSearch(true, false);
}

QWidget* XjsHostWindow::DevOpenMenu(int which) {
    if (which == 0) ShowAppMenu();
    else if (which == 1) ShowModeMenu();
    else if (which == 2) ShowHistoryMenu();
    else if (which == 3) ShowFilterMenu();
    else if (which == 5) {
        if (!m_win.HasTags()) m_win.DevAddTag(TD_NAME, QStringLiteral("xjs"));
        ShowTagCandidates(m_win.Tags().items.size() - 1, true);
    } else if (which == 6) {
        if (!m_win.HasTags()) m_win.DevAddTag(TD_NAME, QStringLiteral("xjs"));
        ShowTagMenu(m_win.Tags().items.size() - 1, false);
    } else if (which == 7) {
        ShowContextMenu(mapToGlobal(rect().center()), -1);
    } else { m_win.SetTailText(QStringLiteral("@")); ShowAtMenu(); }
    return m_lastMenu;
}

void XjsHostWindow::DevExecFav(int idx) { OnMenuAction(mid::FavBase + idx); }
void XjsHostWindow::DevCtxAction(int id) { OnMenuAction(id); }

void XjsHostWindow::DevAtFilter(const QString& f) {
    if (!m_atMenu || !m_atMenu->isVisible()) return;
    m_win.SetTailText(m_at.Head() + QStringLiteral("@") + f);
    if (!m_atMenu->SetFilter(f)) { AtMenuClose(); return; }
    AtMenuPlace();
    update();
}

void XjsHostWindow::WatchScan() {
    const Engine& eng = m_win.Eng();
    m_scanWatch.NoteScanning(eng.Scanning());
    if (!m_scanPoll.isActive()) m_scanPoll.start();
    RefreshStatus();
    update();
}

void XjsHostWindow::NotifyDriveScanStarted() {
    // 设置页发起的单盘重扫不在主窗“盘接入”链路里：这里补上进度轮询。
    // 数据库不在这里落盘，等关机/重启/用户主动退出时统一保存。
    WatchScan();
}

bool XjsHostWindow::RelaunchAsAdmin() {
#ifdef Q_OS_WIN
    // 运行中已有单实例互斥：用“等父进程退出再启动”的提权启动器，不能直接
    // 调启动期的 TryRelaunchAsAdmin（子进程会因互斥把自己转交给旧实例）。
    if (!xjs::RelaunchAsAdminAfterExit()) return false;
    RequestQuit();
    return true;
#else
    return false;   // 非 Windows 无 USN 提权语义
#endif
}

/* 纯聚合（无 GROUP BY 的 COUNT/SUM）在列表里没有文件行；那一个数不能只报“共 0 项”。
   这里按参照 XjsSqlAggSingleValueText 的字段口径现拼：字段名 + 值，最多四列。 */
static QString SqlAggSingleValueText(const Engine& eng) {
    if (!eng.SqlAggregate() || eng.SqlGroupCount() > 0) return QString();
    const int fields = eng.SqlFieldCount();
    const int rows = eng.SqlRowCount();
    if (fields <= 0 || rows <= 0) return QString();
    QStringList parts;
    const int count = qMin(fields, 4);
    for (int f = 0; f < count; ++f) {
        const QString name = eng.SqlFieldName(f);
        if (name.isEmpty()) continue;
        const int type = eng.SqlFieldType(f);
        QString value;
        if (type == 1) {
            value = eng.SqlTextValue(f, 0);
        } else if (type == 2) {
            value = QString::number(eng.SqlIntValue(f, 0));
        } else {
            const qlonglong number = eng.SqlInt64Value(f, 0);
            if (name.contains(QStringLiteral("大小")) ||
                name.contains(QStringLiteral("Size"), Qt::CaseInsensitive))
                value = eng.FormatSize(number);
            else
                value = QString::number(number);
        }
        parts << QStringLiteral("%1 = %2").arg(name, value);
    }
    return parts.join(QStringLiteral(" · "));
}

/* 遍历进度文案由 Engine 侧统一提供（空态/状态栏同源，避免两处读数相位差）。 */
void XjsHostWindow::RefreshStatus() {
    const LangScope ls(m_session.Cfg().language);
    const Engine& eng = m_win.Eng();
    if (eng.Loading()) {
        m_win.SetStatusText(Tr(QStringLiteral("状态栏.正在加载数据库")));
        return;
    }
    if (eng.Scanning()) {
        m_win.SetStatusText(ScanProgressText(eng));
        return;
    }
    if (m_run.Running()) {
        const int scanned = eng.PartialScanned();
        if (scanned > 0) {
            const bool content = m_win.ContentSearch() || eng.PartialReadsContent();
            m_win.SetStatusText(Fmt(Tr(content ? QStringLiteral("状态栏.搜索内容进度")
                                               : QStringLiteral("状态栏.搜索进度")),
                                    {WanText(scanned),
                                     WanText(eng.PartialCandidate()),
                                     WanText(eng.PartialTotal())}));
        } else {
            /* 无进度判据与有进度同源（现有版 XjsSearchProgressText：引擎在读正文 或 内容对象开着），
               SQL 档读 FileContent 无进度时同样说“正在搜索内容” */
            m_win.SetStatusText(Tr(m_win.ContentSearch() || eng.PartialReadsContent()
                                       ? QStringLiteral("状态栏.正在搜索内容")
                                       : QStringLiteral("状态栏.正在搜索")));
        }
        return;
    }
    if (eng.SqlAggregate() && eng.SqlGroupCount() <= 0) {
        /* 纯聚合没有组行可显示，但引擎算出的标量必须在状态栏露出来；
           否则列表 0 行时用户只看到“共 0 项”，会以为查询失败。 */
        const QString one = SqlAggSingleValueText(eng);
        m_win.SetStatusText(one.isEmpty()
            ? Fmt(Tr(QStringLiteral("状态栏.共N项")), {WanText(0)})
            : Fmt(Tr(QStringLiteral("状态栏.SQL聚合单值")), {one}));
        return;
    }
    if (m_win.RowCount() > 0) {
        /* 目录树：报「N 组 · M 项」——组 = 有命中的目录，项 = 命中文件总数。
           平铺聚合树展开的成员行不算"结果项"：状态栏报组数（现有版 g_sqlAggGroups 口径） */
        if (m_dir.Active()) {
            m_win.SetStatusText(Fmt(Tr(QStringLiteral("状态栏.聚合共N组M项")),
                                    {WanText(m_dir.GroupsTotal()), WanText(m_dir.MembersTotal())}));
            return;
        }
        const int shown = !m_agg.HasGroups() ? m_win.RowCount() : m_win.TotalCount();
        m_win.SetStatusText(Fmt(Tr(QStringLiteral("状态栏.共N项")),
                                {WanText(shown)}));
    } else if (m_run.Fingerprint() >= 0) {
        /* 现有版 XjsUpdateStatusTextOnComplete(0)：搜完 0 结果 = “共 0 项”；
           “就绪索引”只属启动/库加载完成时点（现有版 main.cpp WM_LOAD_COMPLETE） */
        m_win.SetStatusText(Fmt(Tr(QStringLiteral("状态栏.共N项")),
                                {WanText(0)}));
    } else {
        m_win.SetStatusText(Fmt(Tr(QStringLiteral("状态栏.就绪索引")),
                                {WanText(eng.FileCount())}));
    }
}

void XjsHostWindow::RefreshStatusText() {
    /* 语言切换后状态栏缓存仍是旧语言；按本窗语言与结果态重算，再交给正常绘制。 */
    const LangScope ls(m_session.Cfg().language);
    RefreshStatus();
    update();
}

static bool IsTagMark(QChar c) { return c == QLatin1Char('@') || c == QChar(0xFF20); }
static bool HasTagMark(const QString& t) {
    for (const QChar c : t)
        if (IsTagMark(c)) return true;
    return false;
}

/* 值区里的 `@` 触发点（参照 XjsAtTriggerAt）：最后一个 `@`/`＠` 必须在段首或空白后，
   其后片段不含空白与冒号且不超过 24 字。返回 `@` 下标，无 = -1。
   就地编辑胶囊时打 `@` = 问“这一档能填什么”：候选按 `@` 之后的片段过滤，控制行也算“明确要看”。 */
static int TagValueAtTrigger(const QString& t) {
    const int k = qMax(t.lastIndexOf(QLatin1Char('@')), t.lastIndexOf(QChar(0xFF20)));
    if (k < 0) return -1;
    if (k > 0 && !t.at(k - 1).isSpace() && t.at(k - 1) != QChar(0x3000)) return -1;
    const QString tail = t.mid(k + 1);
    if (tail.size() > 24) return -1;
    for (const QChar c : tail)
        if (c.isSpace() || c == QChar(0x3000) || c == QLatin1Char(':') || c == QChar(0xFF1A)) return -1;
    return k;
}

/* ---------------- 搜索 ---------------- */

void XjsHostWindow::ScheduleSearch(bool record) {
    /* 现有版 XjsSearchAfterEdit：文本真变了就立刻重搜，不做输入节流 */
    /* 末尾正好 `@`：弹维度候选；`@` 之后继续打字：浮层留在原地按片段过滤，
       **键盘与输入法仍在搜索框**（现有版 xjs_atmenu.cpp 同义）。 */
    const QString text = m_win.Text();
    if (m_atMenu && m_atMenu->isVisible()) {
        if (m_at.Tag() >= 0) {
            if (!m_win.IsEditingTag() || m_win.Tags().editIndex != m_at.Tag()) {
                AtMenuClose();
            } else {
                /* 参照 ctlWanted = 点过 ∨ || 值区有字：弹那层时值还空着，打字后要把
                   「换字段 / 匹配方式 / 搜索目标」补上；退格回空 = 再撤掉（默认展开关着就收层）。
                   只在“有无控制行”翻转时重问一轮，普通打字仍走原地的 SetFilter。 */
                const bool wantCtl = m_at.Forced() || !text.isEmpty();
                const int atk = m_at.Forced() ? -1 : TagValueAtTrigger(text);
                const QString filt = atk >= 0 ? text.mid(atk + 1) : text;
                if (wantCtl != m_at.Ctl()) {
                    const InputTag& tag = m_win.Tags().items[m_at.Tag()];
                    if (!wantCtl && !TagFlagOn(tag, kDimFlagAutoOpen)) AtMenuClose();
                    else ShowTagCandidates(m_at.Tag(), false);
                    if (m_atMenu && m_atMenu->isVisible() && !m_atMenu->HasSelection()) AtMenuClose();
                } else if (!m_atMenu->SetFilter(filt, atk < 0 ? text : QString())) {
                    if (m_at.Forced()) {
                        m_atMenu->SetFilter(QString(), QString());   /* ∨ 层：过滤空表仍摆全表 */
                        if (!m_atMenu->HasSelection()) AtMenuClose();
                    } else {
                        AtMenuClose();                    /* 打字自动弹：匹配不上就收起 */
                    }
                }
            }
            if (m_atMenu && m_atMenu->isVisible()) AtMenuPlace();
            StartSearch(true);
            return;
        }
        const int at = TagValueAtTrigger(text);
        if (at < 0 || at != m_at.Start()) {
            AtMenuClose();
        } else if (!m_atMenu->SetFilter(text.mid(at + 1))) {
            AtMenuClose();          /* 候选收起了也不能就此 return：紧接着的 `@别名:` 要开颗 */
        } else {
            AtMenuPlace();
            StartSearch(true);
            return;
        }
    }
    if (m_win.IsEditingTag()) {
        /* 值区里直接打字也弹这一档的可选输入（源码 autoPop；匹配不上就不摆）；
           空值胶囊刚展开时按声明 autoOpen 摆出预设/历史，不能只在打了一字后才摆 */
        const int ei = m_win.Tags().editIndex;
        if (ei >= 0 && ei < m_win.Tags().items.size()) {
            const InputTag& tag = m_win.Tags().items[ei];
            if (!text.isEmpty() || tag.dim == TD_GROUP || TagFlagOn(tag, kDimFlagAutoOpen))
                ShowTagCandidates(ei, false);
            else if (m_atMenu && m_atMenu->isVisible() && m_at.Tag() == ei)
                AtMenuClose();   /* 值清空且未开默认展开：候选跟着收（参照 autoPop 不成立 = cands 空收起） */
        }
    } else if (TagValueAtTrigger(text) == text.size() - 1) {
        ShowAtMenu();
    } else if (m_win.TakeOpenTagAtEnd()) {
        /* 正好 `@别名:`：就地展开成胶囊（框内继续打字即值）；
           按声明 autoOpen / 分组把候选摆出来——不然用户不知道能输入什么 */
        const int ei = m_win.Tags().editIndex;
        if (ei >= 0 && ei < m_win.Tags().items.size()
            && (m_win.Tags().items[ei].dim == TD_GROUP
                || TagFlagOn(m_win.Tags().items[ei], kDimFlagAutoOpen)))
            ShowTagCandidates(ei, false);
    }
    StartSearch(true, record);
}

bool XjsHostWindow::PluginPanelPoint(const QPointF& p, int* x, int* y) const {
    if (!m_win.PluginPanelActive()) return false;
    const Layout& L = m_win.CurrentLayout();
    const QRectF body(L.preview.left() + dims::kPreviewResizerW, L.preview.top(),
                      L.preview.width() - dims::kPreviewResizerW, L.preview.height());
    if (!body.contains(p)) return false;
    const qreal dpr = devicePixelRatioF();
    if (x) *x = int((p.x() - body.left()) * dpr);
    if (y) *y = int((p.y() - body.top()) * dpr);
    return true;
}

void XjsHostWindow::ClearResultRows() {
    m_aggChartPending = false;
    m_win.SetResults({});
    /* 聚合组行与路径组树是另一套行源，SetResults 不会碰它们；失败/清空时一起还回去，
       否则状态栏已经报错、屏上还留着上一轮的组行（2026-12-07 MCP 实测）。 */
    m_agg.ClearForFlat();
    m_dir.ClearForFlat();
    m_win.Eng().ClearResult();   /* SQL 输出/分组数组也一起清；SetResults({}) 只清行模型 */
    m_win.Eng().SetGroupRows(nullptr);
    m_win.Eng().SetTreeMembers(QHash<int, int>());
    m_win.Eng().ClearAggChart();
    m_win.SetAggExpandedCount(0);
    m_win.SetAggExpandedGroups(QSet<int>());
    m_win.SetTotalCount(0);
}

void XjsHostWindow::StartSearch(bool immediate, bool record) {
    /* D-456：新查询发起 = 结果马上要刷新一遍，同步兜底重跑从这一刻重新计时
       （否则首搜没走 FinishSearch 的路径上，第一个同步事件就能撞上“5 秒没动”）。 */
    m_syncCountMs = QDateTime::currentMSecsSinceEpoch();
    m_syncSoftMs = m_syncCountMs;
    m_aggChartPending = false;  /* 旧查询未画出的图表一并作废 */
    FlushSqlRelease();          /* 上一轮路径树若还欠一次延迟释放，先在这里结清 */
    ++m_searchSerial;           /* 新查询代际：任何在途的旧延迟释放立即失效 */
    (void)immediate;
    m_sel.ClearFirstPending();   /* 新查询提交：上一轮“回车等完成选首项”随之作废 */
    m_delLand.Clear();    /* 结果换血：删除落点锚点作废（参照 XjsSearchFingerprintSet 口径） */
    m_win.ClearCutRows();       /* 查询换血前先清剪切灰显（参照新查询启动清 g_cutSet） */
    /* 程序自动恢复（启动首搜 / URL / 切模式重搜 / 历史回放 / 导航）：只查不记历史，
       上一段输入的待落账词一并作废（参照 XjsHistYieldFlush 的"程序词不入库"） */
    if (!record) {
        m_history.Clear();
        m_histTimer.stop();
    }
    /* 就地编辑的胶囊先同步回链上：一句话档按当前半句实时重建条件，边打边搜；
       否则 QueryJson 只看到一句尚未拆句的原文 → 回落通配符 `*` 的全量结果。 */
    const bool wasEditing = m_win.IsEditingTag();
    if (m_win.SyncLiveEdit()) update();
    if (wasEditing && !m_win.IsEditingTag()) {
        /* 值区打到空格切出尾词 = 编辑收口：旧候选层收掉；尾区正好停在 @ 就弹维度层 */
        if (m_atMenu && m_atMenu->isVisible() && m_at.Tag() >= 0) AtMenuClose();
        if (TagValueAtTrigger(m_win.Text()) == m_win.Text().size() - 1) ShowAtMenu();
    }
    /* 所有入口最后一道兜底：插件 SearchSetText、历史/URL 回放、启动恢复只要把
       `@档:值` 原样写进框里，就在这里统一落成胶囊；否则某条入口漏了 CommitInline
       就会留下“框里一串 @ 文本、链上零胶囊”的半截状态（2026-11-30 用户实锤）。
       正在编辑某颗胶囊时不碰：框内文字是这颗的值，里面出现 @ 也只是一个普通字符。 */
    if (!m_win.IsEditingTag() && HasTagMark(m_win.Text()) &&
        m_win.CommitInlineTags())
        update();
    /* @图表 胶囊: 值一变成现有脚本文件名 (下拉选一项 / 手动打在位) 就即时收口触发,
       不用等失焦或回车; 其余胶囊保持原有“编辑中保留编辑权”行为。 */
    if (m_win.IsEditingTag()) {
        const TagStrip& ts = m_win.Tags();
        const int ei = ts.editIndex;
        if (ei >= 0 && ei < ts.items.size() && ts.items[ei].dim == TD_CHART) {
            const QString cur = m_win.Text().trimmed();
            if (!cur.isEmpty() &&
                PluginHost::Instance().PluginScriptNames(QStringLiteral("lua-chart")).contains(cur)) {
                if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
                m_win.CloseTagEdit(false);
                m_win.RefreshTagsLayout();
                FocusSearch(true);
                update();
            }
        }
    }
    /* @图表:<脚本> 胶囊 ↔ 整块图表视图：胶囊收口进来就切视图，胶囊被摘掉/改空就退出 */
    SyncChartCapsule();
    /* 执行链前扫尾（参照 XjsHostedRegenAiTags）：链上第一颗已收口但还没实时生成的
       `@一句话`（正在编辑的那颗/编辑中的链不碰），值变了就重建它后面的全部胶囊。 */
    {
        TagStrip& ts = m_win.Tags();
        if (!m_win.IsEditingTag()) {
            for (int i = 0; i < ts.items.size(); ++i) {
                if (ts.items[i].dim != TD_AI) continue;
                const QString sentence = ts.items[i].value.trimmed();
                if (sentence != ts.aiGenText) {
                    const bool ok = ExpandSentenceTag(ts, i);
                    ts.items[i].bad = !ok && !sentence.isEmpty();
                    if (!ok && !sentence.isEmpty()) ts.aiToastPending = true;
                    m_win.RefreshTagsLayout();
                    update();
                }
                break;
            }
        }
    }
    /* 一句话刚收口且整句没读懂：按现有版 `搜索框.一句话未读懂` 的文案提示一次；
       只提示，不改查询口径（结果仍按能认出的条件继续查）。 */
    if (m_win.Tags().aiToastPending) {
        m_win.Tags().aiToastPending = false;
        const QString err = m_win.Tags().aiError;
        if (!err.isEmpty()) {
            QString text;
            switch (m_win.Tags().aiKind) {
                case XJS_AIERR_FIELD:
                    text = Fmt(Tr(QStringLiteral("搜索框.维度字段未开启")), {err});
                    break;
                case XJS_AIERR_TIME_PENDING:
                    text = Fmt(Tr(QStringLiteral("搜索框.一句话时间还没到")), {err});
                    break;
                case XJS_AIERR_PATH_MISSING:
                    text = Fmt(Tr(QStringLiteral("搜索框.一句话路径不存在")), {err});
                    break;
                case XJS_AIERR_NO_DIM:
                case XJS_AIERR_NO_DIM_OTHER:
                    text = Fmt(Tr(QStringLiteral("搜索框.一句话无此维其它")), {err});
                    break;
                default:
                    text = Fmt(Tr(QStringLiteral("搜索框.一句话未读懂")), {err});
                    break;
            }
            ShowToast(text, true);
        }
    }
    Engine& eng = m_win.Eng();
    if (!eng.Ready()) { m_run.InvalidateLastQuery(); return; }
    if (eng.Loading()) {
        m_run.Invalidate();   /* 没提交成：下一次收口必须真的搜一次 */
        m_win.SetSearching(false);
        RefreshStatus();
        return;
    }
    /* 遍历期间不提交查询（引擎会以 8:正在忙/状态不允许拒绝，参照版也不在这时发查询）：
       列表保持空态由扫描文案接管，扫描结束由 m_scanPoll 补一次首搜。 */
    if (eng.Scanning()) {
        m_run.Invalidate();
        m_win.SetSearching(false);
        m_win.ClearErrText();
        WatchScan();
        return;
    }
    /* 输入框整串 `@自定义模式名`：转胶囊接管并重搜（参照 XjsHostedTrySearch；每键即查，
       与参照 XjsSearchNow 的接入口径一致）。lua-exec 走单发分支。 */
    if (TryCustomModeWord()) return;
    m_run.ClearFieldBlock();
    m_win.SyncTagFields();   /* 执行前对一次字段开关：属性/时间等列没开 → 值段红字（参照 XjsHostedRefreshFieldOff） */
    const QString text = m_win.Text().trimmed();
    /* searchInputIntercept：插件先于原生搜索接管本次输入（首个返回 1 的插件即接管）。
       插件 url.run 执行期间跳过：否则它自己发起的查询又回到插件入口，形成自递归。 */
    if (!UrlProtocol::CommandInFlight() &&
        PluginHost::Instance().InputIntercept(text, PluginToken())) {
        m_run.StopRunning();
        m_win.SetSearching(false);
        RefreshStatus();
        update();
        return;
    }
    const bool hasTags = m_win.HasTags();
    const bool emptyAll = text.isEmpty() && !hasTags;
    QString stagesJson;
    bool chartOnlyEmptyQuery = false;   /* 只有 @图表 胶囊（无其它条件）：按空词全量快速路径查，不拼通配符链 */
    if (hasTags) {
        QString err;
        stagesJson = m_win.QueryJson(&err);
        if (stagesJson.isEmpty()) {
            if (!err.isEmpty()) {
                /* 参照 XjsHostedExecChainNow 的 XJS_AIERR_FIELD：字段没开不是“没条件”，
                   不能回落通配符全量，否则用户看到的就是“搜了却没变”。 */
                m_statusFlash.stop();
                m_run.BlockOnField();   /* 字段没开：结果被清空，下一次收口重搜 */
                m_win.SetSearching(false);
                m_win.SetErrText(err);
                ClearResultRows();
                m_win.ClearRowSelection();
                m_win.SetSelectedIndex(-1);
                m_sel.ClearAnchor();
                NotifySelectionChanged();
                m_poll.stop();
                RefreshStatus();
                update();
                return;
            }
            if (HasChartCapsule()) {
                if (m_win.IsEditingTag()) {
                    /* 正在编辑胶囊值（含 @图表: 脚本名打到一半）：不拿半截链查全库，等收口再执行 */
                    m_win.SetSearching(false);
                    RefreshStatus();
                    update();
                    return;
                }
                chartOnlyEmptyQuery = true;
            } else {
                stagesJson = QStringLiteral("[{\"搜索模式\":\"通配符\",\"搜索词\":\"*\"}]");
            }
        }
    }
    if (emptyAll && !m_session.Cfg().match.emptyShowsAll) {
        m_statusFlash.stop();
        m_win.SetSearchMark(false);
        m_win.SetSearchProgress(0, 0, 0);
        ClearResultRows();
        m_win.SetSelectedIndex(-1);
        m_sel.ClearAnchor();
        NotifySelectionChanged();
        m_run.StopRunning();
        m_run.ClearFingerprint();
        m_win.SetSearching(false);
        m_poll.stop();
        RefreshStatus();
        update();
        return;
    }
    m_statusFlash.stop();
    m_win.SetSearchMark(false);
    m_win.SetSearchProgress(0, 0, 0);
    /* 引擎结果集即将被新查询换血：只留当前可见行 ID 一小段给旧画面撑住，
       不再整表 CopyIds（普通结果的行 ID 由引擎自己管理）。 */
    m_win.FreezeVisibleResults();
    QString groupSpec;
    bool hasPathScope = false;
    if (hasTags) {
        for (const InputTag& t : m_win.Tags().items) {
            if (t.dim == TD_GROUP) groupSpec = t.value.trimmed();
            if (t.dim == TD_PATH && !t.bad && !t.value.trimmed().isEmpty()) hasPathScope = true;
        }
    }
    /* 路径树建树只读 SqlGroupBatch/SqlGroupAt；无投影时引擎还会把 ParentPath 组键
       退化成叶名（省 58 万条完整路径）。带路径范围时父组闭包可能不完整，仍需全路径
       才能走拆段兜底，所以这条查询继续保留投影与完整键。 */
    const bool skipGroupProjection =
        hasTags && !hasPathScope && IsPathGroupSpec(groupSpec) &&
        !groupSpec.contains(QStringLiteral("最小")) &&
        !groupSpec.contains(QStringLiteral("最大")) &&
        !groupSpec.contains(QStringLiteral("最长文件名")) &&
        !groupSpec.contains(QStringLiteral("最短文件名"));
    /* 空词 + 链上仅一颗纯正向 @分类 胶囊 + 顶部筛选为「全部」：
       与顶部筛选里选中同一批分类是完全相同的集合（引擎文件类型字节与类型筛选同口径），
       直接走引擎「空词 + 类型筛选」的位图快路径（实测 ~20ms），不再拼 SQL 全表扫（~250ms）。
       值不在分类表里（取反 / 别名 / 扩展名等）或设了搜索范围时照旧走 SQL 链，口径不变。 */
    QString classifyFastFilter;
    if (hasTags && text.isEmpty() && !m_win.IsEditingTag() &&
        m_win.Tags().items.size() == 1 &&
        (m_win.FilterName().isEmpty() || m_win.FilterName() == QStringLiteral("全部")) &&
        !eng.HasScope()) {
        const InputTag& t = m_win.Tags().items.at(0);
        if (t.dim == TD_TYPE && !t.bad && !t.value.isEmpty()) {
            const QStringList cats = LoadFilterCategories();
            QStringList picked;
            bool ok = true;
            for (const QString& raw : t.value.split(QLatin1Char('|'), Qt::SkipEmptyParts)) {
                const QString one = raw.trimmed();
                if (one.isEmpty() || !cats.contains(one)) { ok = false; break; }
                if (!picked.contains(one)) picked << one;
            }
            if (ok && !picked.isEmpty()) classifyFastFilter = picked.join(QChar(0x3001));
        }
    }
    const int fp = [&] {
        /* 首轮查询前把档案里的排序字段落到结果对象（现有版 g_sortField 口径），
           引擎空字段 = 尚未设置，不能每轮都覆盖用户点表头选的方向 */
        if (eng.EnsureResult(nullptr) && eng.SortField().isEmpty() && !m_win.SortField().isEmpty())
            eng.SetSortField(m_win.SortField(), m_win.SortAsc());
        /* 分组视图只读 SQLGroup*，不需要引擎把每个成员展开成字段行；普通查询继续用完整 SQL 输出。
           这是查询期开关，每轮都必须显式设一次，避免上一轮分组查询的紧凑态残留。 */
        const bool compactGroup =
            (hasTags && stagesJson.contains(QStringLiteral("group by"), Qt::CaseInsensitive)) ||
            (!hasTags && m_win.Mode() == 2 &&
             text.contains(QStringLiteral("group by"), Qt::CaseInsensitive));
        eng.SetSQLCompactGroupOutput(compactGroup);
        eng.SetSQLCompactGroupNoProjection(compactGroup && skipGroupProjection);
        if (hasTags) {
            if (!classifyFastFilter.isEmpty())
                return eng.StartQueryWithFilter(QString(), 0, classifyFastFilter);
            if (chartOnlyEmptyQuery)   /* 仅 @图表 胶囊 = 无条件：空词全量（同空搜索框口径，别走通配符链） */
                return eng.HasScope() ? eng.StartQuery(QStringLiteral("*"), 0)
                                      : eng.StartQuery(QString(), 0);
            return eng.StartMultiQuery(stagesJson);
        }
        /* 空词首搜：无范围 = 空串全量（引擎按“空词显示全部”判定）；
           有范围 = 显式 `*` —— 引擎对“空词 + scope”不走范围过滤，`/dir` 右键会退回全盘。 */
        if (emptyAll)
            return eng.HasScope() ? eng.StartQuery(QStringLiteral("*"), 0)
                                  : eng.StartQuery(QString(), 0);
        if (m_win.ContentSearch() && m_win.Mode() <= 1)
            return eng.StartContentQuery(text, m_win.Mode(), m_session.Cfg().match.caseSensitive);
        /* 无胶囊裸尾词路径统一收口: 多分隔符/正斜杠/~/ %VAR% 归一后, 纯目录严格按子树通配 "目录\*"
           执行并与 @路径: 胶囊同模式(通配符=0); 自带 * ? 的通配路径原样通配查询 */
        if (!m_win.ContentSearch()) {
            const QString normPath = XjsNormalizeAbsPath(text);
            if (!normPath.isEmpty())
                return eng.StartQuery(XjsPathFolderWord(normPath), 0);
        }
        return eng.StartQuery(text, m_win.Mode());
    }();
    if (fp < 0) {
        m_statusFlash.stop();
        m_run.Invalidate();   /* 提交失败：屏幕上的结果已不可信，下一次收口重搜 */
        m_win.SetSearching(false);
        m_win.SetErrText(Tr(QStringLiteral("错误.查询提交失败")));   /* 现有版 fingerprint=-1：错误态而非普通状态文字 */
        /* 旧结果集已失效：选中/焦点/锚点一并归零（参照 showSearchFailedList 的 clearSelection），
           防闪快照也一并释放，别让旧行继续挂在错误态列表上。 */
        m_win.SetResults(QVector<int>());
        m_win.SetTotalCount(0);
        m_win.ClearRowSelection();
        m_win.SetSelectedIndex(-1);
        m_sel.ClearAnchor();
        NotifySelectionChanged();
        update();
        return;
    }
    m_run.Begin(fp, CurrentQueryKey());
    /* 新查询提交：旧结果集索引含义全变，选中/焦点/锚点先归零（参照页面 clearSelection；
       文件同步 searchChanged 只校正不清空，走 RefreshAfterSync 的另一条路） */
    m_win.ClearRowSelection();
    m_win.SetSelectedIndex(-1);
    m_sel.ClearAnchor();
    NotifySelectionChanged();
    m_win.ClearErrText();   /* 提交成功即清上一次错误（现有版 XjsStartSearch 的 g_errText.clear() 口径） */
    m_win.SetSearching(true);
    if (!emptyAll && record) ArmHistory();   /* 空词首搜/程序恢复不进历史 */
    /* 不立刻刷"正在搜索…"：200ms 仍未完成才显（现有版状态栏防闪） */
    m_statusFlash.start();
    m_poll.start();
    update();
}

/* 当前链的“提交串”：有胶囊 = 多重链 JSON（与 StartSearch 交给引擎的 stagesJson 同源）；
   无胶囊 = 模式 + 内容开关 + 尾区文字。只用来判“这次提交和上次是不是同一条查询”。 */
QString XjsHostWindow::CurrentQueryKey() {
    if (m_win.HasTags()) {
        const QString q = m_win.QueryJson(nullptr);
        const QString chart = ChartCapsuleScript();   /* 换 @图表 脚本 = 换整页，指纹必须跟着变 */
        return chart.isEmpty() ? q : (QStringLiteral("\x03") + chart + QLatin1Char('\x1f') + q);
    }
    QString k = QStringLiteral("\x02");
    k += QString::number(static_cast<int>(m_win.Mode()));
    k += m_win.ContentSearch() ? QLatin1Char('c') : QLatin1Char('n');
    k += QLatin1Char('\x1f');
    k += m_win.Text();
    return k;
}

bool XjsHostWindow::RequeryIfChainChanged(bool record) {
    /* 胶囊就地编辑收口后链指纹可能没变（比如改回原值/取消），但编辑期自绘页可能已让位，先把视图同步回来 */
    SyncChartCapsule();
    const QString key = CurrentQueryKey();
    if (m_run.SameAsLast(key)) {
        update();   /* 链没变：只重画收口后的条带/红字，不惊动引擎（否则列表清空再回填 = 闪） */
        return false;
    }
    StartSearch(true, record);
    return true;
}

bool XjsHostWindow::CommitTagEdit(bool cancel, bool record) {
    if (!m_win.IsEditingTag()) return false;
    m_win.CloseTagEdit(cancel);
    if (m_atMenu && m_atMenu->isVisible() && m_at.Tag() >= 0) AtMenuClose();
    return RequeryIfChainChanged(record);
}

/* 输入框整串 `@模式名` → 转胶囊接管（参照 XjsHostedTrySearch：trim 后首字必须是 @，
   整串就是模式名；模式名可含空格，不做分词）。非执行型把词转成链尾胶囊（保留已有链），
   lua-exec 清链后单发。返回 true = 已接管，调用方不得再走普通搜索。 */
bool XjsHostWindow::TryCustomModeWord() {
    if (m_win.IsEditingTag()) return false;   /* 胶囊值区里的文字不参与整串模式词接管 */
    const QString t = m_win.Text().trimmed();
    if (t.size() < 2 || !IsTagMark(t.at(0))) return false;
    const QString name = t.mid(1).trimmed();
    if (name.isEmpty()) return false;
    const CustomMode* cm = nullptr;
    for (const CustomMode& m : App::Get().customModes) {
        if (m.id.startsWith(QStringLiteral("p:"))) continue;   /* 插件运行时模式不在用户模式段接管 */
        if (!CustomModeApplies(m, m_session.Name())) continue;
        if (m.name.compare(name, Qt::CaseInsensitive) == 0) { cm = &m; break; }
    }
    if (!cm) return false;
    if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();   /* 词已成型：候选浮层收起 */
    if (cm->type == QStringLiteral("lua-exec")) {
        m_win.SetText(QString());   /* 清掉输入词与残留链（参照 WordAsTag 的 XjsHostedClearTags + 清框） */
        StartCustomLuaExec(cm->tpl);
        return true;
    }
    m_win.SetTailText(QString());   /* 只清输入词，已有胶囊链保留 */
    AddCustomModeTag(m_win, *cm);
    StartSearch(true);
    return true;
}

/* Lua 执行型模式：脚本原样提交（单发，不入多重搜索链）。收尾状态与 StartSearch 同口径：
   清在途、指纹闸门、200ms 防闪、轮询由既有搜索完成路径接管；程序提交不记历史。 */
void XjsHostWindow::StartCustomLuaExec(const QString& script) {
    m_sel.ClearFirstPending();
    m_win.ClearCutRows();
    m_history.Clear();
    m_histTimer.stop();
    Engine& eng = m_win.Eng();
    if (!eng.Ready()) return;
    if (eng.Loading()) {
        m_run.StopRunning();
        m_win.SetSearching(false);
        RefreshStatus();
        return;
    }
    m_statusFlash.stop();
    m_win.SetSearchMark(false);
    m_win.SetSearchProgress(0, 0, 0);
    const int fp = eng.StartQuery(script, 4);   /* 4 = XMODE_LUA_EXEC */
    if (fp < 0) {
        m_run.StopRunning();
        m_win.SetSearching(false);
        m_win.SetErrText(Tr(QStringLiteral("错误.查询提交失败")));
        update();
        return;
    }
    m_run.BeginLua(fp);
    m_win.ClearErrText();
    m_win.SetSearching(true);
    m_statusFlash.start();
    m_poll.start();
    update();
}

void XjsHostWindow::SyncHistoryToCfg() {
    for (int m = 0; m < 5; ++m) m_session.Cfg().history[m] = m_win.HistoryBucket(m);
}

void XjsHostWindow::ArmHistory() {
    const QString t = m_win.HasTags() ? m_win.ChainText().trimmed() : m_win.Text().trimmed();
    if (t.isEmpty()) { m_history.Clear(); m_histTimer.stop(); return; }
    m_history.Arm(t, m_win.Mode());   /* 模式在 arm 时快照（防落账前切档记错档，参照同口径） */
    m_histTimer.start(2000);
}

void XjsHostWindow::FlushHistory() {
    if (!m_history.Pending()) return;
    const QString now = m_win.HasTags() ? m_win.ChainText().trimmed() : m_win.Text().trimmed();
    const SearchHistoryRecorder::Decision d =
        m_history.Decide(now, m_run.Running(), !m_win.ErrText().isEmpty());
    /* 查询还在跑 = 先不落账（参照 XjsHistYieldFlush 的搜索中延后），等完成后再试 */
    if (d == SearchHistoryRecorder::Decision::Wait) { m_histTimer.start(300); return; }
    if (d == SearchHistoryRecorder::Decision::Write) {
        m_win.AddHistoryAt(m_history.Mode(), m_history.Text());   /* 落进 arm 时快照的模式档 */
        SyncHistoryToCfg();
        PersistConfig();   /* 参照 XjsAddHistory 末尾 XjsSaveHistory：每次入库立即落盘 */
    }
    m_history.Clear();
    m_histTimer.stop();
}

void XjsHostWindow::PollSearch() {
    if (!m_run.Running()) { m_poll.stop(); return; }
    Engine& eng = m_win.Eng();
    if (eng.QueryDone(m_run.Fingerprint())) { FinishSearch(m_run.Fingerprint()); return; }
    if (!m_win.SearchMark()) return;
    /* 慢查询增量行：引擎结果集是最终结果的前缀，只更新结果数，行 ID 按行现问；
       不再把新增行 ID 拷成宿主 QVector。首次增量若旧结果是组行/目录树，才建引擎行源。 */
    const int total = eng.ResultCount();
    const int shown = m_win.RowCount();
    if (total > shown) {
        if (m_win.EngineResultBacked()) {
            m_win.GrowEngineResults(total);
        } else {
            Engine* engineForIds = &eng;
            m_win.SetEngineResults(total, [engineForIds](int row) { return engineForIds->IdAt(row); });
        }
    }
    m_win.SetSearchProgress(eng.PartialScanned(), eng.PartialCandidate(), m_win.RowCount());
    RefreshStatus();
    update();
}

/* 搜索结束钩子（照参照 XjsSyncLuaStatsCol）：两个来源共一列 —— 本轮 Lua 脚本建过统计键，
   或这场是 SQL 聚合（组信息借同一列显出）。只翻动态列的显隐，列位置/宽度是用户资产；
   两套列集一起动，否则切列表/详情会一会儿有一会儿没有。 */
void XjsHostWindow::SyncDynamicStatsColumn() {
    const bool on = m_win.Eng().SqlAggregate() || m_win.Eng().HasLuaStats();
    m_win.Eng().SetLuaStatsActive(on);
    /* `@统计:` 的求和列（视频总大小…）按字节格式化：列名不存进胶囊，
       与建 Lua 脚本同一份现推（参照 XjsStatColumnNames）。 */
    QSet<QString> sizeCols;
    if (on) {
        for (const InputTag& t : m_win.Tags().items) {
            if (t.dim != TD_STAT || t.bad || t.fieldOff || t.value.trimmed().isEmpty()) continue;
            std::vector<XjsNlContainPart> parts;
            if (!XjsNlContainParts(t.value.toStdWString(), &parts)) continue;
            for (const XjsNlContainPart& p : parts) {
                if (p.statKind != XJS_NLSTAT_SUMSIZE) continue;
                const std::wstring col = XjsNlStatColumnName(p.subject, p.statKind);
                if (col.empty()) continue;
                QString key = QString::fromStdWString(col);
                sizeCols.insert(key);
                /* 拆句器有时把“的”留在主体里（`视频的总大小` → 主体「视频的」），
                   引擎列名却是 `视频总大小`；两种写法都收，别让格式只因一个“的”漏掉。 */
                QString bare = key;
                bare.replace(QStringLiteral("的总大小"), QStringLiteral("总大小"));
                bare.replace(QStringLiteral("的总体积"), QStringLiteral("总体积"));
                bare.replace(QStringLiteral("的总尺寸"), QStringLiteral("总尺寸"));
                if (bare != key) sizeCols.insert(bare);
            }
        }
    }
    m_win.Eng().SetLuaSizeCols(sizeCols);
    m_win.ClearRowCache();   /* 统计列显隐翻转后，缓存行里的 luaStats 可能已过期 */
    for (ColumnSet* set : {&m_session.Cfg().columnsList, &m_session.Cfg().columnsDetails}) {
        for (int i = 0; i < set->n; ++i)
            if (set->arr[i].dyn) set->arr[i].visible = on;
    }
}

void XjsHostWindow::FinishSearch(int fingerprint) {
    Engine& eng = m_win.Eng();
    if (!m_run.Matches(fingerprint)) return;
    if (ConsumeSearchFailure(fingerprint)) return;   /* 失败查询不走“共 0 项”（现有版 WM_SEARCH_FAILED 同款收尾） */
    m_statusFlash.stop();
    m_run.Finish();
    m_win.SetSearchMark(false);
    m_win.SetSearching(false);
    m_win.SetSearchProgress(0, 0, 0);
    m_poll.stop();

    const int total = eng.ResultCount();
    /* D-456：刚查完的结果是最新的，同步兜底重跑从这一刻起重新计时（否则启动后第一个
       同步事件就能撞上“3 秒内数量没动”，白烧一次 1.1 秒的整份重跑）。 */
    m_syncCountMs = QDateTime::currentMSecsSinceEpoch();
    m_syncSoftMs = m_syncCountMs;
    /* D-457：刚查完的列表本来就和引擎一致，别让紧接着的同步事件立刻撞上“距离上次换血
       30 秒”而把 511 万行整份重建一次 —— 这一次重建就是空词场景启动后那 200 ms/秒的尖峰。 */
    m_syncState.NoteApply(m_syncCountMs);
    QVector<int> ids;
    const bool isAgg = eng.SqlAggregate();
    /* 目录树状态每轮先归零：只有本轮分组维度确实是「路径」且建得出树才重新立起来。
       排序键也归 -1（未定）：建树时按引擎排序推 —— 用户点过的树内排序与 URL 的 sort= 都不跨查询留影。 */
    m_dir.ResetForSearch();
    if (isAgg) {
        /* GROUP BY：结果对象里是分组，不是文件 ID；负数合成 ID 交给列表按组行取数 */
        QString spec;
        for (const InputTag& t : m_win.Tags().items)
            if (t.dim == TD_GROUP) spec = t.value.trimmed();
        /* 路径树只读 SqlGroup*，不读按成员展开的投影列；建树成功后释放投影列
           （58 万组时投影列本身有几十万个重复路径字符串）。建树失败会退回平铺组行，
           那些组行还要靠投影第 0 列补组名，所以释放必须放在建树成功之后。 */
        const bool pathGrouping = IsPathGrouping(spec);
        QString unit;
        const int eq = spec.indexOf(QLatin1Char('='));
        if (eq >= 0) unit = spec.mid(eq + 1).trimmed();
        const bool dateDim = spec.startsWith(QStringLiteral("时间")) || spec.startsWith(QStringLiteral("修改")) ||
                             spec.startsWith(QStringLiteral("创建")) || spec.startsWith(QStringLiteral("访问")) ||
                             spec.startsWith(QStringLiteral("日期"));
        const int groups = eng.SqlGroupCount();
        /* 非日期维的组时间取投影里的 MAX(ModTime)（分组 SQL 一定带这一列）：引擎给的是
           1601 起秒，宿主统一按 13 位毫秒显示。投影行数 = 组数时行号才等于组号，否则不用。 */
        int maxTimeField = -1;
        for (int f = 0; f < eng.SqlFieldCount(); ++f) {
            const QString nm = eng.SqlFieldName(f).toUpper();
            if (nm.startsWith(QStringLiteral("MAX(")) && nm.contains(QStringLiteral("TIME"))) {
                maxTimeField = f;
                break;
            }
        }
        const bool projPerGroup = eng.SqlFieldCount() > 0 && total == groups;
        /* `@分组:…,最小文件` / `…,最小文件大小` 的投影列。组行统计列顺带显示，
           字段名由 GroupSql 的 ASCII 别名固定，不靠投影顺序猜。 */
        int minFileField = -1, maxFileField = -1, minSizeField = -1, maxSizeField = -1;
        int maxNameLenField = -1, minNameLenField = -1, maxNameFileField = -1, minNameFileField = -1;
        for (int f = 0; f < eng.SqlFieldCount(); ++f) {
            const QString nm = eng.SqlFieldName(f).toUpper();
            if (nm == QStringLiteral("MINFILE")) minFileField = f;
            else if (nm == QStringLiteral("MAXFILE")) maxFileField = f;
            else if (nm == QStringLiteral("MINSIZE")) minSizeField = f;
            else if (nm == QStringLiteral("MAXSIZE")) maxSizeField = f;
            else if (nm == QStringLiteral("MAXNAMELEN")) maxNameLenField = f;
            else if (nm == QStringLiteral("MINNAMELEN")) minNameLenField = f;
            else if (nm == QStringLiteral("MAXNAMEFILE")) maxNameFileField = f;
            else if (nm == QStringLiteral("MINNAMEFILE")) minNameFileField = f;
        }
        /* `文件名` 组的引擎文本键在 SQL `GROUP BY FName` 下会与组统计错位
           （实测 63,879 项组的键文本回 `System.Runtime.Serialization.Xml.xml`，
           而成员/纯 COUNT 都是 `strings.xml`；5,659 项组回 `4.0.10`，成员是 `src`）。
           该维不走文本键/投影列，直接取组内首个成员 ID 反查成员名；其余维仍按下面的
           文本键 → 投影第 0 列 → 整数键 → 首成员逐级退。 */
        QString nameDim = spec;
        const int commaAt = nameDim.indexOf(QLatin1Char(','));
        if (commaAt >= 0) nameDim = nameDim.left(commaAt);
        nameDim = nameDim.trimmed();
        const bool isNameDimBase = nameDim == QStringLiteral("文件名") || nameDim == QStringLiteral("名称") ||
                                   nameDim.compare(QStringLiteral("FName"), Qt::CaseInsensitive) == 0;
        bool isNameDim = isNameDimBase;
        /* 数值维的组键必须由宿主管展示格式：引擎给 `Size`/`Score` 的文本键就是裸十进制
           （`121`、`-1`），不能当最终组名；`同大小` 同属大小列。 */
        const bool isSizeDim = nameDim == QStringLiteral("大小") || nameDim == QStringLiteral("同大小");
        const bool isScoreDim = nameDim == QStringLiteral("评分") || nameDim == QStringLiteral("打分") ||
                                nameDim == QStringLiteral("星级");
        if (!isNameDim && spec.isEmpty()) {
            /* SQL 直查自身 GROUP BY FName 时没有 @分组 胶囊，仍按文件名组处理。 */
            static const QRegularExpression nameGroupRe(
                QStringLiteral("\\bgroup\\s+by\\s+(?:\\w+\\.)?fname\\b"),
                QRegularExpression::CaseInsensitiveOption);
            isNameDim = nameGroupRe.match(m_win.Text()).hasMatch();
        }
        /* 引擎时间列的三种尺度都可能出现：库内 1601 起秒（约 1.3e10）、13 位毫秒（1.7e12）、
           少数接口回 1970 起秒。5 字节上限 2^40-1 是驱动器行的哨兵，当无效。 */
        auto toMs = [](qlonglong v) -> qlonglong {
            if (v <= 0 || v == 1099511627775LL) return 0;
            if (v > 100000000000LL) return v;
            if (v > 1000000000LL) return (v - 11644473600LL) * 1000LL;
            return v * 1000LL;
        };
        ids.reserve(groups);
        Engine* engineForRows = &eng;
        auto buildGroupRow = [=](int i) -> RowInfo {
            Engine& eng = *engineForRows;
            const Engine::SqlGroupInfo g = eng.SqlGroupAt(i);
            RowInfo r;
            r.fileId = -(i + 1);
            r.valid = true;
            r.isDir = true;
            r.childCount = int(qMin<qlonglong>(g.count, INT_MAX));
            /* 其余维的组键文本按参照 XjsSqlAggKeyOf 的可信度逐级退：文本键 → 投影第 0 列 →
               整数键 → 该组首个成员名。`文件名` 维已在上方按组内首成员名取，避免
               `GROUP BY FName` 的引擎键文本错位。 */
            QString label;
            if (isNameDim) {
                const int member0 = eng.SqlGroupMemberId(i, 0);
                if (member0 >= 0) {
                    const RowInfo m0 = eng.Row(member0);
                    if (m0.valid && !m0.name.isEmpty()) label = m0.name;
                }
            }
            /* 大小/同大小：按字节格式化；评分：负数也要有组名（引擎文本键可能为空）。
               两者都必须抢在 keyText 与投影回退之前，否则列表/图表会把裸字节或成员行的值当组名。 */
            if (label.isEmpty() && isSizeDim && g.key >= 0) label = eng.FormatSize(g.key);
            if (label.isEmpty() && isScoreDim) label = QString::number(g.key);
            if (label.isEmpty()) label = g.keyText;
            /* 无投影路径树把组键退化成叶名（省 58 万条完整路径）；图表图例仍要
               完整目录，这里只在图例/兜底组行取前几十次 PathOf，不回到逐组拼串。 */
            if (eng.SqlFieldCount() == 0 && g.key >= 0 &&
                !label.contains(QLatin1Char('/')) && !label.contains(QLatin1Char('\\'))) {
                const QString full = eng.PathOf(int(g.key));
                if (!full.isEmpty()) label = full;
            }
            if (label.isEmpty() && eng.SqlFieldCount() > 0 && eng.SqlRowCount() > i) {
                label = eng.SqlTextValue(0, i);
                if (label.isEmpty()) {
                    const int ty = eng.SqlFieldType(0);
                    if (ty == 2 || ty == 3) label = QString::number(eng.SqlInt64Value(0, i));
                }
            }
            if (label.isEmpty() && g.key != 0) {
                if (isSizeDim)
                    label = eng.FormatSize(g.key);
                else
                    label = QString::number(g.key);
            }
            if (label.isEmpty() && g.members > 0) {
                const int member0 = eng.SqlGroupMemberId(i, 0);
                if (member0 >= 0) label = eng.Row(member0).name;
            }
            if (label.isEmpty() &&
                (spec.startsWith(QStringLiteral("扩展名")) || spec.startsWith(QStringLiteral("后缀"))))
                label = Tr(QStringLiteral("通用词.无"));
            r.name = label;
            /* 组行只有「统计结果」列写份数（参照 XjsApplyAggGroupRow：luaStats 写
               `共 N 项`、hasAlias=false）。别把同一句再塞进别名列 —— 两列同显一份数
               = 用户看到“别名”也变成份数，和组键/合计的列义打架。 */
            r.alias.clear();
            r.hasAlias = false;
            r.luaStats = Fmt(Tr(QStringLiteral("状态栏.共N项")), {WanText(g.count)});
            QString mm;
            if (minFileField >= 0) {
                const QString v = eng.SqlTextValue(minFileField, i);
                if (!v.isEmpty()) mm += (mm.isEmpty() ? QString() : QStringLiteral(" · ")) + QStringLiteral("最小文件 ") + v;
            }
            if (maxFileField >= 0) {
                const QString v = eng.SqlTextValue(maxFileField, i);
                if (!v.isEmpty()) mm += (mm.isEmpty() ? QString() : QStringLiteral(" · ")) + QStringLiteral("最大文件 ") + v;
            }
            if (minSizeField >= 0)
                mm += (mm.isEmpty() ? QString() : QStringLiteral(" · ")) + QStringLiteral("最小大小 ") + eng.FormatSize(eng.SqlInt64Value(minSizeField, i));
            if (maxSizeField >= 0)
                mm += (mm.isEmpty() ? QString() : QStringLiteral(" · ")) + QStringLiteral("最大大小 ") + eng.FormatSize(eng.SqlInt64Value(maxSizeField, i));
            if (maxNameLenField >= 0 || maxNameFileField >= 0) {
                const qlonglong n = maxNameLenField >= 0 ? eng.SqlInt64Value(maxNameLenField, i) : 0;
                const QString f = maxNameFileField >= 0 ? eng.SqlTextValue(maxNameFileField, i) : QString();
                mm += (mm.isEmpty() ? QString() : QStringLiteral(" · ")) + QStringLiteral("最长文件名 ");
                if (n > 0) mm += QString::number(n);
                if (!f.isEmpty()) mm += (n > 0 ? QStringLiteral(" ") : QString()) + f;
            }
            if (minNameLenField >= 0 || minNameFileField >= 0) {
                const qlonglong n = minNameLenField >= 0 ? eng.SqlInt64Value(minNameLenField, i) : 0;
                const QString f = minNameFileField >= 0 ? eng.SqlTextValue(minNameFileField, i) : QString();
                mm += (mm.isEmpty() ? QString() : QStringLiteral(" · ")) + QStringLiteral("最短文件名 ");
                if (n > 0) mm += QString::number(n);
                if (!f.isEmpty()) mm += (n > 0 ? QStringLiteral(" ") : QString()) + f;
            }
            if (spec.contains(QStringLiteral("最新文件"))) {
                const qlonglong latestMs = maxTimeField >= 0
                    ? toMs(eng.SqlInt64Value(maxTimeField, i)) : toMs(g.max);
                if (latestMs > 0)
                    mm += (mm.isEmpty() ? QString() : QStringLiteral(" · ")) + QStringLiteral("最新修改 ") +
                          QDateTime::fromMSecsSinceEpoch(latestMs).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
            }
            if (!mm.isEmpty()) r.luaStats = mm + QStringLiteral(" · ") + r.alias;
            r.size = g.sum;
            r.treeKind = 1;
            r.mtime = 0;
            if (dateDim) {
                QDate d;
                QTime tm;
                if (unit == QStringLiteral("年") || unit == QStringLiteral("年份") || unit == QStringLiteral("年度"))
                    d = QDate(label.toInt(), 1, 1);
                else if (unit == QStringLiteral("月") || unit == QStringLiteral("月份"))
                    d = QDate::fromString(label, QStringLiteral("yyyy-MM"));
                else if (unit == QStringLiteral("季度") || unit == QStringLiteral("季")) {
                    /* 引擎组键 `YYYY-Qn`；Q1 = 1 月 1 日。 */
                    if (label.size() >= 7 && label.at(4) == QLatin1Char('-') &&
                        (label.at(5) == QLatin1Char('Q') || label.at(5) == QLatin1Char('q'))) {
                        const int y = label.left(4).toInt();
                        const int q = label.mid(6, 1).toInt();
                        if (q >= 1 && q <= 4) d = QDate(y, (q - 1) * 3 + 1, 1);
                    }
                } else if (unit == QStringLiteral("半年") || unit == QStringLiteral("半年度")) {
                    /* 引擎组键 `YYYY-Hn`；H1 = 1 月 1 日，H2 = 7 月 1 日。 */
                    if (label.size() >= 7 && label.at(4) == QLatin1Char('-') &&
                        (label.at(5) == QLatin1Char('H') || label.at(5) == QLatin1Char('h'))) {
                        const int y = label.left(4).toInt();
                        const int h = label.mid(6, 1).toInt();
                        if (h == 1 || h == 2) d = QDate(y, h == 1 ? 1 : 7, 1);
                    }
                } else if (unit == QStringLiteral("小时")) {
                    const QDateTime dt = QDateTime::fromString(label, QStringLiteral("yyyy-MM-dd HH:mm"));
                    if (dt.isValid()) r.mtime = dt.toMSecsSinceEpoch();
                } else
                    d = QDate::fromString(label, QStringLiteral("yyyy-MM-dd"));
                if (d.isValid() && d.year() >= 1980 && d.year() <= 2200)
                    r.mtime = QDateTime(d, tm.isValid() ? tm : QTime(0, 0)).toMSecsSinceEpoch();
                r.aggBucket = r.mtime;
            } else if (projPerGroup && maxTimeField >= 0) {
                r.mtime = toMs(eng.SqlInt64Value(maxTimeField, i));
            } else if (g.max > 0) {
                r.mtime = toMs(g.max);
            }
            return r;
        };
        for (int i = 0; i < groups; ++i) ids << -(i + 1);
        /* 路径/平铺都先装组行 provider；路径树建成功后 provider 会被节点行覆盖。
           不再为路径分组先构造整张组 RowInfo 表去喂 BuildDirTreeRows。 */
        eng.SetGroupRowProvider(buildGroupRow, groups);
        if (pathGrouping) {
            /* 图表 12–16ms 也挪到首帧后：列表先出，图表在下一拍补齐（内容不变）。 */
            m_aggChartPending = true;
            const quint64 serial = m_searchSerial;
            QTimer::singleShot(250, this, [this, serial]() {
                if (m_aggChartPending && m_searchSerial == serial) {
                    m_aggChartPending = false;
                    m_win.Eng().BuildAggChart(false);
                    update();
                }
            });
        } else {
            eng.BuildAggChart();
        }
        m_agg.SetGroupSource(ids,
            [engineForRows](int i) { return int(qMin<qlonglong>(engineForRows->SqlGroupAt(i).count, INT_MAX)); },
            [engineForRows](int i) { return engineForRows->SqlGroupAt(i).sum; });
        m_win.SetAggExpandedCount(0);
        m_win.SetAggExpandedGroups(QSet<int>());
        eng.SetTreeMembers(QHash<int, int>());
        /* 路径分组 → 目录树：行源换成目录节点行（负数 ID = 节点号），组行表被节点行表取代。
           建不出树（路径全空/维度不是 ParentPath）就保持平铺组行。 */
        m_dir.SetGroupsTotal(groups);
        /* 成员总数不在这里逐组 SqlGroupAt：那会给 58 万组各拷一条完整路径 QString，
           只为读 count；树建完由根节点累计，失败才回退这里补算。 */
        m_dir.SetMembersTotal(0);
        QVector<int> treeIds;
        if (pathGrouping && BuildDirTreeRows(&treeIds)) {
            ids = treeIds;   /* BuildDirTreeRows 成功时已整块释放 SQL 投影/组结构 */
        } else if (pathGrouping) {
            qlonglong members = 0;
            for (int i = 0; i < groups; ++i) members += eng.SqlGroupAt(i).count;
            m_dir.SetMembersTotal(members);
        }
    } else {
        /* 离开分组视图：组行表（引擎与宿主各一份引用）与目录树容器必须当场还回去。
           全盘 `@分组:路径` 一次 57 万组，只 clear 不还容量的话，切到普通查询后进程仍多挂 1GB 以上。 */
        m_agg.ClearForFlat();
        m_win.SetAggExpandedCount(0);
        m_win.SetAggExpandedGroups(QSet<int>());
        eng.SetTreeMembers(QHash<int, int>());
        eng.SetGroupRows(nullptr);
        m_dir.ClearForFlat();
        /* 普通结果不把整份文件 ID 复制进宿主：行号→ID 现问引擎（IdAt）。 */
    }
    m_win.SetTotalCount(total);
    /* 结果换血：选中/焦点/主选中按文件ID重映射（增量期已点过的行不丢）；
       宿主侧的 Shift 锚点同一口径按文件ID找回，别拿旧行号扩选到别的文件。
       锚点通常就是焦点行 —— 焦点ID在选定那一刻已快照，别拿旧行号问新结果。 */
    /* 锚点按选中那一刻记下的文件ID找回（锚点!=焦点行时旧行号在重排后的结果里已是别的文件）；
       没记到ID（组行锚点等）再看焦点快照，最后才退旧行号口径 */
    const int anchorFileId = m_sel.AnchorId() >= 0
                                 ? m_sel.AnchorId()
                                 : ((m_sel.Anchor() >= 0 && m_sel.Anchor() == m_win.FocusRow() &&
                                     m_win.SelectionFocusFileId() >= 0)
                                        ? m_win.SelectionFocusFileId()
                                        : m_win.IdAt(m_sel.Anchor()));
    if (isAgg) {
        m_win.SetResults(ids);          /* 组行/目录节点行是宿主本地拼装，UI 持有行表 */
    } else {
        Engine* engineForIds = &m_win.Eng();
        m_win.SetEngineResults(total, [engineForIds](int row) { return engineForIds->IdAt(row); });
    }
    /* 结果换血后不拿旧锚点扩选：焦点已失效则清锚点 */
    m_sel.RemapAnchor(anchorFileId, m_win.RowOfFileId(anchorFileId), m_win.FocusRow() >= 0);
    RestoreSoftRefreshSelection();   /* 同步触发的重跑：按文件ID把选中/焦点/滚动量找回来 */
    SyncDynamicStatsColumn();   /* 动态列显隐随本轮统计清单翻转（行数据随后按新列口径取） */
    /* 默认选中首行（每窗配置"默认选中"=1 才做；0 = 保留无选中态，参照 g_defaultSel 口径）。
       结果为空或聚合组时不自动选中；慢查询增量期用户已点过的行保留，不被完成瞬间抢回首行 */
    if (m_session.Cfg().defaultSel == 1 && m_win.SelectedIndex() < 0) {
        m_win.DevSelectRow(m_win.RowCount() == 0 ? -1 : (isAgg ? -1 : 0));
        NotifySelectionChanged();
    }
    /* 回车落在在途搜索：完成后再把焦点交给列表并选中首项（参照 XjsSearchJumpToList 的 selFirstPending 两段式） */
    if (m_sel.TakeFirstPending()) {
        if (m_win.RowCount() > 0) MoveFocusRow(0, false, false);
        FocusSearch(false);
    }
    RefreshSortState();
    if (isAgg) {
        /* 聚合树箭头只认组级排序列，不显示档案默认排序；目录树跟树内排序键走 */
        if (m_dir.Active()) m_win.SetSortState(DirSortFieldName(), m_dir.SortAsc());
        else m_win.SetSortState(m_agg.SortField(), m_agg.SortAsc());
    }
    RefreshStatus();
    update();
    /* 新查询完成 = 整块自绘页内容换血：滚动回到顶部（与网页跳转同口径），再派发搜索完成 */
    if (m_win.ChartView()) m_win.SetChartScrollY(0);
    /* SDK v4：搜索完成事件必须带 result 对象；插件可能起后台线程统计，
       这里只做 UI 线程同步派发（回调内不得重入搜索）。 */
    PluginHost::Instance().DispatchEvent(XJS_PLUGIN_EVT_SEARCH_COMPLETE, PluginToken(),
                                         m_win.Eng().ResultHandle());
}

/* 文件同步变化合并刷新（现有版 XjsSyncWatchTick 的 Qt 落点）：XJS_RESULT_EVENT_CHANGE 已在
   引擎侧把结果对象随库更新，这里做两件事 —— ①数量变了就从结果对象重收行（旧行已消失，
   顺带消费删除落点）；②数量没变（改名/修改/别名）行数据本就按 ID 现取，重绘即可。 */
void XjsHostWindow::OnResultChangedEvent() {
    if (isMinimized()) return;   /* 最小化期间不排刷新；还原时 SyncPollTick() 当场补收口 */
    if (!m_syncRefresh.isActive()) m_syncRefresh.start();   /* 200ms 合并（现有版刷新率上限） */
}

void XjsHostWindow::RefreshAfterSync() {
    /* D-456：换血 = 界面刚刚跟引擎对齐过（引擎把命中新行插进了活结果）。这条路径就是
       “结果在动”的证据，软重跑的 5 秒门槛从这里重新计时。 */
    m_syncCountMs = QDateTime::currentMSecsSinceEpoch();
    Engine& eng = m_win.Eng();
    if (isMinimized()) return;   /* 最小化期间不换血/不重绘；还原时补一次 */
    if (!eng.Ready() || eng.Loading() || m_run.Running() || m_run.FieldBlocked()) return;   /* 搜索中数量是瞬态；字段错误态保持空列表 */
    /* 聚合组行由 FinishSearch 构建，这里只重绘（组内计数等下次查询刷新） */
    if (eng.SqlAggregate()) { m_win.ClearRowCache(); update(); return; }
    const int total = eng.ResultCount();
    /* 数量没变也可能“删一个又加一个”或重排：选中行按文件ID校验，错位就走下面的换血，
       否则行号还指着旧位置（选中看着被取消/漂到别的文件上）。 */
    if (total == m_win.RowCount() && !m_win.SelectionDrifted()) {
        /* 数量与选中都没变 = 结果集没换血：本分支只是“同步可能改了大小/时间/评分”。
           D-459：这里连 ClearRowCache() 也不做了。清整表行缓存本身只要 0.03ms，但下一帧
           要把视口里几十行全部重新取引擎数据、重新排版（实测一帧 3.4ms，其中约 3ms 出自
           这次全清），而这一帧往往还是被状态栏数字/光标相位顺手触发的 —— 实测空词场景
           每秒 3 帧 ≈ 10ms/秒，占同步态总占用的半壁。真正变化的那几行的缓存由
           SyncPollTick 按脏路径 FileIdByPath 精确作废，不会画出旧值。 */
        return;
    }
    const int keepScroll = m_win.ScrollTop();
    m_win.SetTotalCount(total);
    /* 文件同步换血：SetResults 按文件ID重映射选中/主选中/焦点——外部新增/删除把
       行号整体顶开后，幸存行仍保持原文件的选中（参照 searchChanged 不清选中，
       fetchRange 时按 SDK 文件ID反查新索引下发 selectIndices）。
       行 ID 不复制整表：引擎结果对象已经是行号→ID 的事实源，UI 只拿结果数。
       锚点同口径：焦点行有快照就用快照ID，别拿旧行号问已经换过血的结果。 */
    /* 锚点按选中那一刻记下的文件ID找回（锚点!=焦点行时旧行号在重排后的结果里已是别的文件）；
       没记到ID（组行锚点等）再看焦点快照，最后才退旧行号口径 */
    const int anchorFileId = m_sel.AnchorId() >= 0
                                 ? m_sel.AnchorId()
                                 : ((m_sel.Anchor() >= 0 && m_sel.Anchor() == m_win.FocusRow() &&
                                     m_win.SelectionFocusFileId() >= 0)
                                        ? m_win.SelectionFocusFileId()
                                        : m_win.IdAt(m_sel.Anchor()));
    Engine* engineForIds = &eng;
    m_win.SetEngineResults(total, [engineForIds](int row) { return engineForIds->IdAt(row); });
    m_sel.RemapAnchor(anchorFileId, m_win.RowOfFileId(anchorFileId), m_win.FocusRow() >= 0);
    m_win.SetScroll(keepScroll);   /* 外部变化不把列表弹回顶部（滚动量由 SetScroll 自行夹取） */
    ApplyDeleteLanding();          /* 删除触发的收缩：补选落在原行号上的行 */
    RefreshStatus();
    /* D-461：整窗一帧在旧版画布上 3.2ms，落到窗口表面还要再撤一次整幅位图（8.3 MB，
       实测 ~1.5ms），合计约 4.7ms；1 文件/秒的流就是 0.47% 单核。而空词全量列表的新
       文件都追加在表尾，视口里那几十行一个都没换人 —— 拿上一帧的 ID 快照比一遍（30 次
       引擎数组读，微秒级），没换人就只把状态栏“共 N 项”和滚动条长度这两条窄带刷掉，
       整窗帧留给真正换人/换序的场合。 */
    bool 视口未变 = m_visFirst >= 0 && m_visIds.size() == m_visLast - m_visFirst + 1;
    if (视口未变) {
        for (int r = m_visFirst; r <= m_visLast; ++r) {
            if (m_win.IdAt(r) != m_visIds[r - m_visFirst]) { 视口未变 = false; break; }
        }
    }
    const auto& L = m_win.CurrentLayout();
    const qreal 缩放 = m_win.UiZoom();
    auto 窄带 = [&](const QRectF& r) {
        if (r.isEmpty()) return;
        update(QRectF(r.x() * 缩放, r.y() * 缩放, r.width() * 缩放, r.height() * 缩放).toRect());
    };
    if (视口未变) {
        窄带(L.statusbar);
        窄带(L.vtrack);
    } else {
        update();
    }
}

/* 文件同步逐条变化（引擎同步线程排队 → UI 线程广播）：新建/修改/重命名在结果对象里
   没有事件（引擎只把“删除”移出结果集），只能记脏标记，由轮询拍决定怎么收口。
   删除不在这里处理：结果对象收缩会触发 CHANGE，走 RefreshAfterSync。 */
void XjsHostWindow::OnSyncAfter(const QString& json) {
    const QJsonDocument d = QJsonDocument::fromJson(json.toUtf8());
    if (!d.isObject()) return;
    const QJsonObject o = d.object();
    const int kind = o.value(QStringLiteral("变化类型")).toInt(0);
    if (kind != 1 && kind != 3 && kind != 4) return;   /* 新建/修改/重命名 */
    QString p = o.value(QStringLiteral("路径")).toString();
    if (p.isEmpty()) p = o.value(QStringLiteral("旧路径")).toString();
    OnSyncPath(p);
}

void XjsHostWindow::OnSyncPath(const QString& path) {
    m_syncState.MarkDirty(path);
}

/* 盘变化（17/18，UI 线程）：引擎只报盘符，是否删索引/建索引按设置页策略走。
   只由主窗执行（registry 只投递给 Main）；共享窗靠引擎的结果变化事件收口。
   两个动作都不在回调线程里做：17 已排除“盘还在”的误报，18 到达时盘已挂载。 */
void XjsHostWindow::OnDriveChange(int kind, const QString& drive) {
    Engine& eng = m_win.Eng();
    if (!eng.Ready()) return;
    QString root = drive.trimmed();
    if (root.isEmpty()) return;

    const QJsonObject cfg = App::Get().config.ReadAll();
    if (kind == XJS_EVENT_SYNC_PARTITION_REMOVED) {
        if (!cfg.value(QStringLiteral("拔盘清理索引")).toBool(true)) return;
        const int removed = eng.RemoveDriveIndex(root);
        if (removed > 0) {
            qInfo().noquote() << QStringLiteral("盘移除，已清理索引 %1 项: %2").arg(removed).arg(root);
            /* 不在这里落盘：数据库只在关机/重启/用户主动退出时保存。 */
        } else {
            qWarning().noquote() << QStringLiteral("盘移除，清理索引失败或无可删项: %1").arg(root);
        }
        return;
    }
    if (kind != XJS_EVENT_SYNC_PARTITION_ADDED) return;

    // 按盘自动同步是“是否参与这套自动策略”的总闸：关闭后插盘也不自动扫描，
    // 与引擎“关闭后拔盘不摘记录/不清索引”保持一致（冻结该盘，手动重扫才更新）。
    if (!eng.SyncDriveAuto(root)) {
        qInfo().noquote() << QStringLiteral("盘接入，按盘自动同步已关闭，跳过: %1").arg(root);
        return;
    }
    const int type = eng.DriveKind(root);
    const bool want = (type == 2 && cfg.value(QStringLiteral("U盘自动遍历")).toBool(true)) ||
                      (type == 3 && cfg.value(QStringLiteral("固定盘自动遍历")).toBool(false));
    if (!want) return;
    if (eng.Scanning()) {
        qWarning().noquote() << QStringLiteral("盘接入时正在扫描，跳过自动建索引: %1").arg(root);
        return;
    }
    QString err;
    if (!eng.ScanSingleDrive(root, &err)) {
        qWarning().noquote() << QStringLiteral("盘接入自动建索引失败 %1: %2").arg(root, err);
    } else {
        qInfo().noquote() << QStringLiteral("盘接入，已开始自动建索引: %1（类型 %2）").arg(root).arg(type);
        WatchScan();   /* 启动 400ms 进度拍；数据库仍只在退出时保存 */
    }
}

/* 同步轮询拍（现有版 XjsSyncWatchTick 的 Qt 落点，多两条：材料化结果的“新建”与
   “队列排空后再重跑”）。顺序：①到点的保留选中重跑 → ②结果数量比对（直读视图的新建/
   删除没有任何事件，只能靠数量）→ ③脏标记（改名/修改，数量不变的场景）。 */
void XjsHostWindow::SyncPollTick() {
    if (isMinimized()) { m_syncPoll.stop(); return; }   /* 最小化自停：即便被误重启也不空转 */
    Engine& eng = m_win.Eng();
    if (!eng.Ready() || eng.Loading()) return;
    if (m_run.Running()) return;         /* 搜索中数量是瞬态 0/半截 */
    if (!isVisible() || isMinimized()) return;   /* 隐藏/最小化只留脏标记，唤起后再收口 */
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    if (m_syncState.SoftPending()) {
        if (now < m_syncState.SoftDueMs()) return;
        if (eng.SyncPendingCount() > 0) {   /* 同步还在进：等队列排空再重跑，别边进边查 */
            m_syncState.DeferSoft(now, 300);
            return;
        }
        /* D-455：窗口不在前台时不重跑。这类“外部新增就整份重查”的代价不小 ——
           本机实测目录条件查询一次 118~123ms（对 512 万行做路径前缀过滤），
           边下载边看目录时一秒一个新文件就是每秒 120ms 的 CPU，而用户根本
           没在看这个列表。标记留着，切回前台由 ActivationChange → SyncPollTick
           当场补一次收口。 */
        if (!isActiveWindow()) {
            m_syncState.DeferSoft(now, 1500);
            return;
        }
        /* D-456：这里原本无条件整份重跑，实测一次“目录条件查询”的整份重跑在宿主里要烧
           1.1~1.2 秒 CPU（并行扫描 + 全量结果 + 排序统计，比 MCP 单次 120ms 高一个量级），
           1 文件/秒的流就是 70% 单核 —— 而这段钱完全是白花的：引擎的“活结果”本来就会
           把命中新行自己插进来（实测关掉软重跑后结果数照样 161→181，一行不差）。
           所以只在“3 秒内结果数量一个都没动”时才兜底重跑（改名/改属性/排序位这类
           不体现在数量上的变化），数量在动就说明引擎自己在维护，不重跑。 */
        if (now - m_syncCountMs < 5000) {
            m_syncState.DeferSoft(now, 1200);
            return;
        }
        /* 兜底路径同样要有地板：一次整份重跑 1.1 秒 CPU，改名/改属性的风暴里 3 秒一次
           就是 40% 单核。15 秒一次最多 7%，且这条路径只在“数量不动”时才走到。 */
        if (now - m_syncSoftMs < 15000) {
            m_syncState.DeferSoft(now, 1500);
            return;
        }
        m_syncSoftMs = now;
        m_syncState.ConsumeSoft();
        SoftRefreshFromSync();
        return;
    }

    const int total = eng.ResultCount();
    if (total != m_win.RowCount()) {
        m_syncCountMs = now;   /* D-456：引擎在往活结果里插行/删行 —— 软重跑这拍不必花 */
        /* 大结果整份换血限速：复制几百万 ID + 行缓存全清不允许跟着同步风暴每 150ms 跑一次。
           D-450：400ms → 1200ms —— 每次换血必然 update()，整窗 Paint 一帧 8~11ms，
           2.5 次/秒就是 2% 单核（C 盘同步打开、窗口显示时的主要剩余项）。列表是
           「后台文件在变」的视图，1.2 秒延迟用户无感；小结果不动这条门槛。
           D-451：数量小幅波动（C 盘临时文件）先 O(1) 改结果数，整份换血压到 6 秒一次。
           D-452：窗口不在前台（用户看不到列表）时再放宽到 8~15 秒 —— 空转画一帧
           7ms 没人看，切回前台时由 ActivationChange 补一次 RefreshAfterSync 收口。 */
        const bool active = isActiveWindow();
        const int cur = m_win.RowCount();
        const int delta = total - cur;
        /* D-454：小结果此前没有任何门槛 —— 零星新增每来一个文件就整份换血 + 整窗
           重绘一次（实测一帧 ~24ms，1 个文件/秒的流就是 2.4% 单核），而窗口往往
           根本不在前台。窗口不在前台时统一压到 2 秒一次：列表是「后台在变」的
           视图，晚 2 秒看到新文件无感；切回前台由 ActivationChange 当场补收口。 */
        if (!active && now - m_syncState.LastApplyMs() < 2000) {
            m_win.SetTotalCount(total);   /* O(1) 改总数，滚动条/状态栏数字不落后 */
            return;
        }
        const bool smallDelta = total > 200000 && delta > -5000 && delta <= 5000;
        if (smallDelta && delta != 0) {
            m_win.SetTotalCount(total);
            /* D-457：500 万行级别的换血一次要重建整张 ID 映射（20 MB + 511 万行逐行），
               实测一次就是上百毫秒。空词全量列表每 6 秒重建一次 = 每秒白烧 20~30 ms，
               这正是"同步时 6%"的主项。全量列表本来就不是"盯着看新文件"的视图，
               放到 30 秒（前台）/ 2 分钟（后台）重建一次足够；期间只 O(1) 改总数。 */
            if (now - m_syncState.LastApplyMs() < (active ? 60000 : 300000)) return;
        } else if (total > 200000 &&
                   (eng.SyncPendingCount() > 0 ||
                    now - m_syncState.LastApplyMs() < (active ? 3000 : 30000))) {
            return;
        }
        m_syncState.NoteApply(now);
        RefreshAfterSync();
        return;
    }

    if (!m_syncState.Dirty()) return;
    /* 脏标记在同步风暴里几乎每拍都有：150ms 一拍「清行缓存 + 整窗重绘」实测把空闲 CPU
       顶到 ~5% 单核（整窗 Paint 8~11ms）。D-450：500ms → 2000ms（≤0.5 帧/秒）——
       行数据按 ID 现取，晚 2 秒清缓存不会画错值；可见行真变了才补帧。 */
    if (now - m_syncPaintMs < 2000) return;
    const QStringList paths = m_syncState.TakeDirty();
    /* D-450：只作废「本批变化涉及的文件」的行缓存，不再整表清空 —— 整表清空会让下一帧
       把视口里几十行全部重取引擎数据（整窗一帧 8~11ms，其中行渲染 6~7.7ms）。
       没被命中的行继续复用缓存文字/尺寸；不在视口里的脏行也一并作废，滚回来时不会画旧值。 */
    QSet<int> 脏ID;
    for (const QString& p : paths) {
        const int id = eng.FileIdByPath(p);
        if (id > 0) 脏ID.insert(id);
    }
    if (!脏ID.isEmpty()) m_win.InvalidateRowCacheForIds(脏ID);
    /* 变化行不在可见区间就不重绘：整窗 Paint 一帧 8~11ms（行渲染占 6~7.7ms），
       为看不见的行付费是空闲 CPU 的最大浪费。可见行变了才置节拍。
       D-452：窗口不在前台时连这一帧也不画（缓存已经按 ID 作废，切回前台补收口）。
       D-458：可见性判定改成直接用上面这批 ID 去比视口 —— 此前是 SyncDirtyVisible()
       再对每条路径调一遍 FileIdByPath，一个路径查两次（实测单次 0.5~1.4 ms，
       4~5 个路径/秒就是每小时几千万次白查）。 */
    bool 可见命中 = false;
    if (!脏ID.isEmpty()) {
        const qreal rowH = m_win.RowHeight();
        const qreal viewH = m_win.ListViewHeight();
        if (rowH <= 1 || viewH <= 1) {
            可见命中 = true;
        } else {
            const int first = qMax(0, int(m_win.ScrollTop() / rowH));
            const int rows = qMax(1, int(viewH / rowH) + 2);
            const int 行数 = m_win.RowCount();
            for (int r = first; r < first + rows && r < 行数 && !可见命中; ++r) {
                const int id = m_win.IdAt(r);
                if (id > 0 && 脏ID.contains(id)) 可见命中 = true;
            }
        }
    } else {
        可见命中 = true;   /* 一条都换不出 ID（组行/空表/路径不在库）：保底重绘 */
    }
    if (可见命中 && isActiveWindow()) {
        m_syncPaintMs = now;
        update();
    }
    if (!SyncQueryRequeryable()) return;
    if (eng.SyncPendingCount() > 0) {   /* 队列没排空：标记留着下一拍再判，不丢变化 */
        m_syncState.RestoreDirty(paths);
        return;
    }
    if (!SyncPathsTouchScope(paths)) return;
    m_syncState.ScheduleSoft(now + 1200);   /* D-455：400→1200ms：一次重查 120ms，连播的文件流不该一秒一次 */
}

/* 哪些查询允许为“外部新增”整份重跑：只限轻量的范围查询（@路径 胶囊 / 设置-搜索范围），
   即“在看某个文件夹”的场景。关键词/内容/正则/SQL/属性过滤的命中集变化不归宿主擅自重跑
   （代价大且会打断输入语义），与参照 XjsSyncWatchTick 的口径保持一致。 */
bool XjsHostWindow::SyncQueryRequeryable() const {
    const Engine& eng = m_win.Eng();
    if (eng.SqlAggregate()) return false;
    if (m_win.ContentSearch()) return false;
    if (m_win.Mode() > 1) return false;
    if (m_win.RowCount() > 300000) return false;
    /* 目录范围有两类：显式 `@路径` 胶囊 / 直接键入的目录路径。这类查询的代价被目录本身兜住，
       带不带关键词都可以重跑（“在某个文件夹里再过滤”是最常看的形态）。
       只设置了设置-搜索范围（没有显式目录）的查询，仅在空文本时重跑，避免没在看目录时反复扫范围。 */
    const QString text = m_win.Text().trimmed();
    bool hasPathTag = false;
    for (const InputTag& t : m_win.Tags().items)
        if (t.dim == TD_PATH && !t.value.trimmed().isEmpty()) { hasPathTag = true; break; }
    if (hasPathTag || (!text.isEmpty() && QFileInfo(text).isDir())) return true;
    return text.isEmpty() && eng.HasScope();
}

/* 变化路径是否落在当前查询的范围里：@路径 胶囊值（多颗之间任一命中即算）；
   没有路径胶囊（纯设置-搜索范围或其它条件链）时无从判定，按“算”处理（查询本身很轻）。 */
bool XjsHostWindow::SyncPathsTouchScope(const QStringList& paths) const {
    QStringList roots;
    for (const InputTag& t : m_win.Tags().items)
        if (t.dim == TD_PATH && !t.value.trimmed().isEmpty()) roots << t.value.trimmed();
    const QString text = m_win.Text().trimmed();   /* 直接键入的目录路径也是一条范围 */
    if (!text.isEmpty() && QFileInfo(text).isDir()) roots << text;
    if (roots.isEmpty() || paths.isEmpty()) return true;
    auto norm = [](QString s) {
        s = QDir::fromNativeSeparators(s);
        while (s.size() > 1 && s.endsWith(QLatin1Char('/'))) s.chop(1);
        return s;
    };
    for (const QString& raw : paths) {
        const QString p = norm(raw);
        const Qt::CaseSensitivity cs = XjsPathCaseSensitivity();
        for (const QString& r0 : roots) {
            const QString r = norm(r0);
            if (p.compare(r, cs) == 0 ||
                (p.size() > r.size() && p.startsWith(r, cs) && p.at(r.size()) == QLatin1Char('/')))
                return true;
        }
    }
    return false;
}

/* 脏路径是否命中当前可见行：可见区间按“行高 + 视口高 + 纵向偏移”现算，行号→文件ID 问窗口。
   命中 = 画出来的内容会变，值得整窗重绘；全不命中 = 只清行缓存、不重绘（下一帧自然取新值）。
   算不出几何（窗口还没排过版）时按“命中”处理，宁可多画一帧也不漏刷新。 */


/* 保留选中/焦点/滚动量，重跑当前查询（引擎不给材料化结果插新行，只能整份重查）。
   快照在 FinishSearch 里按 FileId 还原；这不是用户动作，不记搜索历史。 */
void XjsHostWindow::SoftRefreshFromSync() {
    Engine& eng = m_win.Eng();
    if (!eng.Ready() || eng.Loading() || m_run.Running() || m_win.IsEditingTag()) {
        m_syncState.ScheduleSoft(QDateTime::currentMSecsSinceEpoch() + 400);
        return;
    }
    const QVector<int> ids = SelectedFileIdsSorted();
    const int focusId = m_win.IdAt(m_win.FocusRow());
    const int scroll = m_win.ScrollTop();
    m_syncState.SaveSnapshot(ids, focusId, scroll);
    StartSearch(true, false);
    if (!m_run.Running()) m_syncState.DiscardSnapshot();   /* 提交失败/被插件接管：快照作废 */
}

/* 重跑完成：结果换血后按 FileId 找回选中/主选中，再把滚动量滚回去（SetScroll 自行夹取）。
   找不到的行（重跑期间又被外部删掉）就跳过，不扩到别的文件上。 */
void XjsHostWindow::RestoreSoftRefreshSelection() {
    QVector<int> ids;
    int focusId = -1;
    int scroll = 0;
    if (!m_syncState.TakeSnapshot(&ids, &focusId, &scroll)) return;
    if (focusId >= 0) {
        const int row = m_win.RowOfFileId(focusId);
        if (row >= 0) m_win.SetFocusRow(row);
    }
    int first = -1;
    for (int id : ids) {
        const int row = m_win.RowOfFileId(id);
        if (row < 0) continue;
        if (first < 0) {
            first = row;
            m_win.SetSelectedIndex(row);
        } else {
            m_win.ToggleSelected(row);
        }
    }
    if (first >= 0) SetSelAnchor(first);
    m_win.SetScroll(scroll);
    NotifySelectionChanged();
}

/* 删除后选中落点（参照 xjs_list.cpp:XjsDeleteSelectionLand）：删除触发的同步收缩那一拍
   补选「现落在首个被删行下标上的行」，资源管理器口径。
   判据：①结果没变（行数没缩）= 不动，锚点留着等真正的收缩那一拍（陈旧锚点由超时兜住）；
   ②旧行已消失（该下标不再是原来那个 FileId / 下标已越界）才补选，越界钳到末行；
   ③一次性消费，免得之后的无关收缩又挪一次选中。 */
void XjsHostWindow::ApplyDeleteLanding() {
    if (!m_delLand.Pending()) return;
    if (m_delLand.Expired(QDateTime::currentMSecsSinceEpoch())) {
        m_delLand.Clear();   /* 超时作废 */
        return;
    }
    const int bound = m_win.RowCount();
    if (bound >= m_delLand.OldCount()) return;   /* 结果没缩：锚点留着等真正收缩那一拍 */
    const bool oldGone = m_delLand.Row() >= bound ||
                         (m_delLand.OldFileId() >= 0 &&
                          m_win.IdAt(m_delLand.Row()) != m_delLand.OldFileId());
    const int idx = qMin(m_delLand.Row(), bound - 1);
    m_delLand.Clear();                 /* 一次性消费 */
    if (oldGone && bound > 0 && idx >= 0) SelectRow(idx, true);
}

/* 搜索失败收尾（现有版 main.cpp WM_SEARCH_FAILED 分支）：取走 {指纹,错误JSON}、清搜索态、
   按模式四前缀落错误文案；FinishSearch 抢先（轮询先见完成标志）与引擎回调排队投递两路共用。
   增量行保留（现有版只清行缓存不动结果），状态栏错误槽由 SearchStatusState 接管显示 */
bool XjsHostWindow::ConsumeSearchFailure(int fingerprint) {
    QString json;
    if (!m_win.Eng().TakeSearchError(fingerprint, &json)) return false;
    m_sel.ClearFirstPending();   /* 失败无结果可落，取消“完成选首项” */
    m_statusFlash.stop();
    m_run.Finish();
    m_win.SetSearchMark(false);
    m_win.SetSearching(false);
    m_win.SetSearchProgress(0, 0, 0);
    m_poll.stop();
    /* 错误JSON → 人类可读：串是 JSON 对象时取「错误信息」键，否则原文直转（现有版 XjsEngineErrText，
       同样只剥一层——引擎装配期失败外层"参数装配失败"包内层 JSON，参照状态栏原样显示内层串，
       本实现逐字对齐；内层「出错位置/出错长度」供输入框高亮，宿主状态栏不消费） */
    QString msg = json;
    const QJsonDocument d = QJsonDocument::fromJson(json.toUtf8());
    if (d.isObject()) {
        const QString m = d.object().value(QStringLiteral("错误信息")).toString();
        if (!m.isEmpty()) msg = m;
    }
    /* 按模式前缀（现有版 main.cpp：Lua/SQL/正则/搜索失败；内容搜索不改模式，跟随 g_mode 口径） */
    const QString key = (m_win.Mode() == 3 || m_win.Mode() == 4)
                            ? QStringLiteral("错误.Lua前缀")
                            : (m_win.Mode() == 2 ? QStringLiteral("错误.SQL前缀")
                                                 : (m_win.Mode() == 1 ? QStringLiteral("错误.正则前缀")
                                                                      : QStringLiteral("错误.搜索失败前缀")));
    m_win.SetErrText(Fmt(Tr(key), {msg}));
    SyncDynamicStatsColumn();   /* 失败场同样收口动态列（参照完成/失败两处都调） */
    update();
    return true;
}

void XjsHostWindow::OnSearchFailedEvent() {
    ConsumeSearchFailure(m_run.Fingerprint());   /* 指纹不匹配 = 已被新查询取代，取不到即丢 */
}

void XjsHostWindow::OnSearchCompleteEvent(int fingerprint) {
    /* 现有版 WM_SEARCH_COMPLETE：lParam 指纹闸门同款——被丢弃场/旧指纹的完成静默丢弃；
       轮询定时器保留作兜底，完成感知不再等 100ms 拍 */
    if (m_run.Running() && m_run.Matches(fingerprint))
        FinishSearch(fingerprint);
}

void XjsHostWindow::OnSearchPartialEvent() {
    m_partialQueued.store(false, std::memory_order_relaxed);
    PollSearch();   /* 200ms 防闪未过（SearchMark 假）时内部不刷行，只探完成 */
}

/* ---------------- 焦点 / 输入 ---------------- */

void XjsHostWindow::FocusSearch(bool on) {
    m_searchDragPending = false;   /* 焦点变化作废“未聚焦拖窗”待定（现有版同口径） */
    const bool changed = m_win.SetSearchFocused(on);
    if (on) {
        m_win.SetCaretOn(true);
    } else {
        m_win.CommitPreedit();
        /* 参照 XjsSearchFocus(false)：失焦清选区（anchor=-1）与胶囊块选；
           否则残留的文本选区会让列表态 Delete 误走“删搜索词”而不是删选中文件。 */
        m_win.ClearSelection();
        if (m_win.Tags().HasBlockSel()) {
            m_win.Tags().SelReset();
            m_win.RefreshTagsLayout();
        }
    }
    if (changed) update();
}

/* 参照 XjsSearchYieldKeys（xjs_chrome.cpp:443）：Tab 只把键盘路由交给列表，
   不选首行、不动已选行；尾区选区/胶囊块选/胶囊编辑/@ 浮层全部先收口，
   待记词在焦点让出前落账。 */
void XjsHostWindow::YieldKeysToList() {
    if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
    if (m_win.IsEditingTag()) {
        /* 胶囊值提交后立即重搜（值没变则只收口，不把同一查询再提交一次） */
        CommitTagEdit(false, true);
    }
    TagStrip& ts = m_win.Tags();
    if (ts.HasBlockSel()) {
        ts.SelReset();
        m_win.RefreshTagsLayout();
    }
    if (m_win.SearchFocused()) {
        m_win.ClearSelection();
        FlushHistory();
        FocusSearch(false);
    }
    update();
}

/* 搜索框“全选”单一入口：Ctrl+A 的搜索框分支与 Ctrl+F 共用。
   就地编辑期 = 选中那颗胶囊的值文本（参照 XjsSearchChainSel 明确排除 editIdx：
   编辑框里的选区就是这颗的值，不能摊成整条链，否则 Ctrl+C 复制走的是链不是用户选的字）；
   不在编辑 = 尾区文字全选（含无胶囊 / 有胶囊与尾词），有胶囊时“整条链选中”由
   ChainSelected 从尾区选区现推，胶囊高亮与尾词选区同拍出现；块选让位。 */
void XjsHostWindow::SelectAllSearchContents() {
    TagStrip& ts = m_win.Tags();
    if (ts.HasBlockSel()) {
        ts.SelReset();
        m_win.RefreshTagsLayout();
    }
    if (m_win.IsEditingTag()) m_win.SetCaretOn(true);
    m_win.SelectAll();
    update();
}

static int QtKeyToVk(int key) {
    if ((key >= Qt::Key_A && key <= Qt::Key_Z) || (key >= Qt::Key_0 && key <= Qt::Key_9))
        return key;
    switch (key) {
    case Qt::Key_Return: case Qt::Key_Enter: return 13;
    case Qt::Key_Escape: return 27;
    case Qt::Key_Space: return 32;
    case Qt::Key_Backspace: return 8;
    case Qt::Key_Tab: return 9;
    case Qt::Key_Delete: return 46;
    case Qt::Key_Left: return 37;
    case Qt::Key_Up: return 38;
    case Qt::Key_Right: return 39;
    case Qt::Key_Down: return 40;
    case Qt::Key_Home: return 36;
    case Qt::Key_End: return 35;
    case Qt::Key_PageUp: return 33;
    case Qt::Key_PageDown: return 34;
    case Qt::Key_Shift: return 16;
    case Qt::Key_Control: return 17;
    case Qt::Key_Alt: return 18;
    default:
        if (key >= Qt::Key_F1 && key <= Qt::Key_F12) return 112 + (key - Qt::Key_F1);
        return 0;
    }
}

/* 原生 Qt 面板（媒体预览）软焦点下只转交面板导航键：空格播放、方向/Home/End 调进度与音量、Esc 退全屏/关面板。
   字母/数字等文本键一律留给宿主搜索框（避免点过预览后打 “m” 被静音快捷键吞掉），
   其它编辑键也先归还面板焦点再走宿主常规语义。 */
static bool IsPanelMediaNavKey(const QKeyEvent* ev) {
    if (!ev || ev->modifiers() != Qt::NoModifier) return false;
    switch (ev->key()) {
    case Qt::Key_Space:
    case Qt::Key_Left:
    case Qt::Key_Right:
    case Qt::Key_Up:
    case Qt::Key_Down:
    case Qt::Key_Home:
    case Qt::Key_End:
    case Qt::Key_Escape:
        return true;
    default:
        return false;
    }
}

/* QWidget::event 对 Tab/Backtab 会先走焦点链，命中时根本不进 keyPressEvent；
   本窗全自绘、Tab/Shift+Tab 都有应用语义（搜索框让键给列表、重命名提交跳行、询问卡切按钮），
   这里统一拒绝默认焦点遍历，让按键落到 keyPressEvent。 */
bool XjsHostWindow::focusNextPrevChild(bool next) {
    Q_UNUSED(next);
    return false;
}

void XjsHostWindow::keyPressEvent(QKeyEvent* ev) {
    if (m_win.GuideActive()) {
        m_win.GuideKey(ev);
        update();            /* Esc/完成只改状态，必须主动标脏，否则遮罩要等下一次其它重绘才消失 */
        ev->accept();
        return;
    }
    /* 模态层先于插件面板焦点块：卡片/灯箱打开期间键盘不再漏进面板 */
    if (m_props.Active()) {
        PropertiesKey(ev);
        ev->accept();
        return;
    }
    if (m_modeDlg.Active()) {
        ModeDlgKey(ev);   /* 模态卡自己的输入/光标/快捷键；补一次重绘让键入立即上屏 */
        update();
        ev->accept();
        return;
    }
    if (m_alias.Active()) {
        AliasKey(ev);
        ev->accept();
        return;
    }
    if (m_confirm.Active()) {
        const int key = ev->key();
        if (key == Qt::Key_Escape) {
            const ConfirmAskKind kind = m_ask.Kind();
            if (kind == ConfirmAskKind::CrashPrompt)
                SkipCrashReport(m_ask.CrashPath());
            CloseConfirmAsk();
        } else if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
            if (m_confirm.Focus() == 1 && m_confirm.HasCancel()) {
                const ConfirmAskKind kind = m_ask.Kind();
                if (kind == ConfirmAskKind::CrashPrompt)
                    SkipCrashReport(m_ask.CrashPath());
                CloseConfirmAsk();
            }
            else ConfirmAskCommit();
        } else if (key == Qt::Key_Left || key == Qt::Key_Up || key == Qt::Key_Right ||
                   key == Qt::Key_Down || key == Qt::Key_Tab || key == Qt::Key_Backtab) {
            if (m_confirm.HasCancel()) {
                const bool back = (key == Qt::Key_Left || key == Qt::Key_Up ||
                                   key == Qt::Key_Backtab ||
                                   (ev->modifiers() & Qt::ShiftModifier));
                m_confirm.SetFocus(back ? 0 : 1);
                update();
            }
        }
        ev->accept();
        return;
    }
    if (m_del.Active()) {
        const int key = ev->key();
        if (key == Qt::Key_Escape) {
            m_del.Close();
            update();
        } else if (key == Qt::Key_Space && m_del.Focus() == 2) {
            m_del.TogglePermanent();
            update();
        } else if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
            /* 复选框持焦点时 Enter = 主动作钮；Space 已在上面切勾选 */
            if (m_del.Focus() == 1) {
                m_del.Close();
                update();
            } else {
                DeleteAskCommit();
            }
        } else if (key == Qt::Key_Left || key == Qt::Key_Up) {
            m_del.SetFocus((m_del.Focus() + 2) % 3);
            update();
        } else if (key == Qt::Key_Right || key == Qt::Key_Down) {
            m_del.SetFocus((m_del.Focus() + 1) % 3);
            update();
        } else if (key == Qt::Key_Tab || key == Qt::Key_Backtab) {
            const bool back = (key == Qt::Key_Backtab ||
                               (ev->modifiers() & Qt::ShiftModifier));
            m_del.SetFocus((m_del.Focus() + (back ? 2 : 1)) % 3);
            update();
        }
        ev->accept();
        return;
    }
    if (m_lb.Active() && ev->key() == Qt::Key_Escape) {
        CloseLightbox();
        ev->accept();
        return;
    }
    if (m_win.PluginPanelActive() && PluginHost::Instance().PanelHasFocus(PluginToken())) {
        QWidget* fw = QApplication::focusWidget();
        const bool nativePanel = m_pluginPanelWidget != nullptr;
        const bool focusInPanel = nativePanel && fw &&
            (fw == m_pluginPanelWidget || m_pluginPanelWidget->isAncestorOf(fw));
        if (!nativePanel || focusInPanel) {
            unsigned flags = 0;
            if (ev->modifiers() & Qt::ControlModifier) flags |= 1;
            if (ev->modifiers() & Qt::ShiftModifier) flags |= 2;
            if (ev->modifiers() & Qt::AltModifier) flags |= 4;
            const int vk = QtKeyToVk(ev->key());
            if (vk > 0) PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_KEY_DOWN, 0, 0, vk, flags);
            const QString text = ev->text();
            for (const QChar ch : text) {
                if (ch.isNull() || ch.category() == QChar::Other_Control) continue;
                PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_KEY_CHAR, 0, 0, 0, flags,
                                                  unsigned(ch.unicode()));
            }
            ev->accept();
            return;
        }
        /* 原生面板仅“借”了面板快捷键上下文，真实 Qt 焦点仍在宿主：只吞导航键，
           其余键先清面板焦点，再落到宿主搜索框/列表的正常按键语义。 */
        if (IsPanelMediaNavKey(ev)) {
            const int vk = QtKeyToVk(ev->key());
            if (vk > 0) PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_KEY_DOWN, 0, 0, vk, 0);
            ev->accept();
            return;
        }
        PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_KEY_BLUR, 0, 0);
    }
    /* @ 浮层：键盘始终在本窗，↑↓/回车/Esc 先由浮层接管；←→/退格/Tab 收浮层后照常进框 */
    if (m_atMenu && m_atMenu->isVisible()) {
        const int key = ev->key();
        if (key == Qt::Key_Escape) {
            AtMenuClose();
            ev->accept();
            return;
        }
        if (key == Qt::Key_Down || key == Qt::Key_Up) {
            if (m_atMenu->MoveSelection(key == Qt::Key_Down ? 1 : -1)) {
                ev->accept();
                return;
            }
            /* 整列没有可选行（只有分组标题/说明行）：放行，不吞方向键 */
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            if (m_atMenu->AcceptSelection()) { ev->accept(); return; }
            /* 整列只有分组标题/说明行 = 没有可接受行：回车照常提交搜索（参照 XjsAtMenuKey 342 行） */
        }
        if (key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Backspace
            || key == Qt::Key_Tab || key == Qt::Key_Backtab) {
            if (!m_at.Forced()) AtMenuClose();
        }
    }
    const Qt::KeyboardModifiers mod = ev->modifiers();
    const int key = ev->key();

    /* Ctrl+V / Shift+Insert 共用一条粘贴路径：先聚焦搜索框，落字后再按整链/普通串收口。 */
    auto pasteSearchClipboard = [this]() {
        FocusSearch(true);
        /* 参照 XjsLineEdit::Paste（multiline=false）：单行搜索框把剪贴板换行折成空格 */
        QString clip = QGuiApplication::clipboard()->text();
        for (QChar& ch : clip) {
            if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) ch = QLatin1Char(' ');
        }
        if (!clip.isEmpty()) {
            m_win.InsertText(clip);
            /* 粘进来的 `@别名:值` 整链立即收成胶囊（与打字/IME 落字后同一条收口语义）；
               整串收成胶囊的那一次必须立即查——节流窗口里列表会先摆“输入关键词”空态，
               等 300ms 才出结果（M82 实测整串一句话粘贴后首帧空态）。 */
            if (!m_win.IsEditingTag() && HasTagMark(clip) &&
                m_win.CommitInlineTags()) {
                StartSearch(true);
            } else {
                ScheduleSearch();
            }
            update();
        }
    };
    /* Shift+Insert = 粘贴的第二键位（参照 XjsChromeKey 的 pasteKey）。 */
    if (key == Qt::Key_Insert && (mod & Qt::ShiftModifier) && m_win.SearchFocused()) {
        pasteSearchClipboard();
        ev->accept();
        return;
    }
    /* 页面缩放快捷键（参照 XjsHandleZoomKey）：Ctrl+= 放大、Ctrl+- 缩小、Ctrl+0 重置。
       十进档 5..20；重命名编辑态全量吞键，缩放让位（参照 main.cpp 的重命名分支先于缩放）。 */
    if (!m_win.RenameActive() && (mod & Qt::ControlModifier)) {
        if (key == Qt::Key_Plus || key == Qt::Key_Equal) {
            ApplyUiZoom(m_session.Cfg().uiZoom + 1);
            ev->accept();
            return;
        }
        if (key == Qt::Key_Minus || key == Qt::Key_Underscore) {
            ApplyUiZoom(m_session.Cfg().uiZoom - 1);
            ev->accept();
            return;
        }
        if (key == Qt::Key_0) {
            ApplyUiZoom(10);
            ev->accept();
            return;
        }
    }

    /* 行内重命名：编辑态按键先归编辑框（参照 main.cpp 分流口径，排在最前）；
       Tab/Shift+Tab = 先提交当前，再从当前行向后/向前找第一个可重命名行，到表尾回绕 */
    if (m_win.RenameActive()) {
        if (key == Qt::Key_Tab) {
            const bool back = (mod & Qt::ShiftModifier) != 0;
            const int from = m_win.RenameTargetIdx();
            if (!m_win.RenameFinish(true)) { update(); ev->accept(); return; }   /* 校验失败留在编辑态 */
            const int n = m_win.RowCount();
            if (n > 0 && from >= 0) {
                for (int step = 1; step < n; ++step) {
                    int idx = from + (back ? -step : step);
                    idx = ((idx % n) + n) % n;                 /* 到表尾回绕 */
                    const int fid = m_win.IdAt(idx);
                    if (fid < 0) continue;                     /* 组行/截断行不是文件 */
                    if (m_win.Eng().Row(fid).isDrive) continue;
                    if (!m_win.RenameStart(idx)) continue;
                    SelectRow(idx, true);                      /* 列表选中跟着走 + 滚入视口 */
                    break;
                }
            }
            update();
            ev->accept();
            return;
        }
        m_win.RenameKey(ev);   /* 成败都吞：重命名编辑态全量吞键（参照 main.cpp 1441-1443） */
        if (!m_win.RenameActive())
            ApplyHoverCursorAt(ContentPos(mapFromGlobal(QCursor::pos())));
        update(); ev->accept(); return;
    }
    /* Ctrl+Z = 撤销行内重命名：仅列表态（搜索框持焦时归搜索框撤销，不抢改名撤销栈）；
       栈空 / 搜索框持焦时不吞键，回落搜索框文字撤销——Qt 无文字撤销则继续默认 */
    if ((mod & Qt::ControlModifier) && key == Qt::Key_Z && !m_win.SearchFocused()
        && m_win.RenameUndoPending()) {
        m_win.RenameUndo();
        update();
        ev->accept();
        return;
    }
    /* Ctrl+Z = 搜索框撤销（打字与胶囊同一条栈，参照 XjsSearchUndo）：回到上一帧形状并按它重跑 */
    if ((mod & Qt::ControlModifier) && key == Qt::Key_Z && !m_win.RenameActive()) {
        FocusSearch(true);   /* 参照 XjsSearchKey：归搜索框的撤销按下即聚焦 */
        if (m_atMenu && m_atMenu->isVisible())
            AtMenuClose();   /* 浮层是"此刻正在编什么"的从属状态，不跟回退（参照 XjsSearchUndo） */
        if (m_win.UndoOnce()) {
            StartSearch(true, false);   /* 按还原后的形状重跑，不重新落账 */
            update();
        }
        ev->accept();
        return;
    }
    /* Alt+←/→ 与鼠标侧键 = 会话导航（参照 WM_SYSKEYDOWN：搜索框持焦点时不导航，重命名期让位已由上面吃掉） */
    if ((mod & Qt::AltModifier) && !m_win.SearchFocused() &&
        (key == Qt::Key_Left || key == Qt::Key_Right)) {
        NavGo(key == Qt::Key_Left ? -1 : 1);
        ev->accept();
        return;
    }

    /* Ctrl 组合：搜索框有焦点 = 文本语义；否则 = 列表语义（现有版按焦点分区） */
    if (mod & Qt::ControlModifier) {
        TagStrip& ts = m_win.Tags();
        /* 整条链选中：剪/复/取走的是整条链（含尾词），先于块选判断（参照 XjsSearchChainSel 优先级） */
        if (m_win.SearchFocused() && m_win.ChainSelected() &&
            (key == Qt::Key_C || key == Qt::Key_X || key == Qt::Key_Insert)) {
            QGuiApplication::clipboard()->setText(m_win.ChainText());
            if (key == Qt::Key_X) {
                m_win.TakeChain();
                StartSearch(true);
                update();
            }
            ev->accept();
            return;
        }
        if (ts.HasBlockSel() && (key == Qt::Key_C || key == Qt::Key_X || key == Qt::Key_Insert)) {
            TagStrip tmp;
            for (int i = ts.SelLo(); i < ts.SelHi(); ++i) tmp.items.append(ts.items[i]);
            QGuiApplication::clipboard()->setText(tmp.ChainText(QString()));
            if (key == Qt::Key_X) {
                const int lo = ts.SelLo(), hi = ts.SelHi();
                m_win.RemoveTagRange(lo, hi);   /* 带布局重算，别直调 RemoveRange */
                TagsRemoved(lo, hi - 1);
                StartSearch(true);
                update();
            }
            ev->accept();
            return;
        }
        if (key == Qt::Key_F && !m_win.SearchFocused()) {
            /* 参照列表 Ctrl+F：聚焦搜索框并全选（搜索框持焦时无第二语义，不重复吞）。 */
            FocusSearch(true);
            SelectAllSearchContents();
            ev->accept();
            return;
        }
        if (key == Qt::Key_A) {
            if (m_win.SearchFocused()) {
                SelectAllSearchContents();
            } else {
                m_win.SelectAllRows();
                NotifySelectionChanged();
                FocusSearch(false);
            }
            update();
            ev->accept();
            return;
        }
        if (key == Qt::Key_C || key == Qt::Key_X || key == Qt::Key_Insert) {
            if (m_win.SearchFocused() && m_win.HasSelection()) {
                QGuiApplication::clipboard()->setText(m_win.SelectedText());
                if (key == Qt::Key_X) {
                    m_win.Backspace();   /* 带选区时 Backspace = 删选区 */
                    ScheduleSearch();
                    update();
                }
            } else if (!m_win.SearchFocused() && m_win.SelCount() > 0) {
                /* 列表态：复制/剪切选中项（文件剪贴板 = urls，资源管理器可粘贴） */
                QStringList paths;
                for (int row : m_win.SelectedRows()) {
                    const QString path = m_win.Eng().PathOf(m_win.IdAt(row));
                    if (!path.isEmpty()) paths << path;
                }
                SetFileClipboard(paths, key == Qt::Key_X);
            }
            ev->accept();
            return;
        }
        if (key == Qt::Key_V) {
            /* 参照 main.cpp：列表焦点下 V 无列表语义（不是文件粘贴），回落搜索框粘贴并聚焦 */
            pasteSearchClipboard();
            ev->accept();
            return;
        }
    }

    auto tagEditableAt = [this](int i) -> bool {
        const TagStrip& ts = m_win.Tags();
        return i >= 0 && i < ts.items.size() && TagCanEdit(ts.items[i]);
    };
    auto deleteTagAt = [this](int idx, bool forward) {
        TagStrip& ts = m_win.Tags();
        if (idx < 0 || idx >= ts.items.size()) return;
        const InputTag& t = ts.items[idx];
        const bool editable = TagCanEdit(t);
        if (!editable || t.value.isEmpty()) {
            m_win.RemoveTag(idx);
            TagsRemoved(idx, idx);
            StartSearch(true);
            update();
            return;
        }
        FocusSearch(true);
        OpenTagEditUi(idx);
        if (!m_win.IsEditingTag()) return;
        if (forward) {
            m_win.MoveCaretEdge(false, false);
            m_win.DeleteForward();
        } else {
            m_win.Backspace();
        }
        ScheduleSearch();
        update();
    };

    /* 标签光标模式（参照 XjsHostedKey / XjsHostedCaret）：
       光标条停在某颗左缘，←→ 逐颗穿行（可编辑即进值区），Shift+←→ 扩成块选，
       退格删左侧颗、Delete 删所指颗，其它键退出模式继续原逻辑。 */
    {
        TagStrip& cts = m_win.Tags();
        if (cts.InCaretMode()) {
            const int ci = cts.caretIndex;
            const int n = cts.items.size();
            if ((mod & Qt::ShiftModifier) && (key == Qt::Key_Left || key == Qt::Key_Right)) {
                const int to = ci + (key == Qt::Key_Left ? -1 : 1);
                if (to >= 0 && to <= n) {
                    cts.SelApply(ci, to);
                    m_win.MoveCaretEdge(true, false);   /* 块选后落字接尾词后面（参照 SelApply） */
                    m_win.RefreshTagsLayout();
                    update();
                }
                ev->accept();
                return;
            }
            if (key == Qt::Key_Left) {
                if (ci > 0) {
                    const int to = ci - 1;
                    if (tagEditableAt(to)) {
                        OpenTagEditUi(to);   /* 默认光标落值末尾 */
                    } else {
                        cts.EnterCaret(to);
                        m_win.RefreshTagsLayout();
                    }
                    update();
                }
                ev->accept();
                return;
            }
            if (key == Qt::Key_Right) {
                if (tagEditableAt(ci)) {
                    OpenTagEditUi(ci);
                    m_win.MoveCaretEdge(false, false);   /* 落值开头 */
                } else if (ci + 1 < n) {
                    cts.EnterCaret(ci + 1);
                    m_win.RefreshTagsLayout();
                } else {
                    cts.ExitCaret();
                    m_win.RefreshTagsLayout();
                    m_win.MoveCaretEdge(false, false);
                    m_win.ClearSelection();
                }
                update();
                ev->accept();
                return;
            }
            if (key == Qt::Key_Backspace || key == Qt::Key_Delete) {
                const bool forward = key == Qt::Key_Delete;
                const int del = forward ? (ci < n ? ci : n - 1) : (ci > 0 ? ci - 1 : 0);
                deleteTagAt(del, forward);
                ev->accept();
                return;
            }
            if (key == Qt::Key_Escape) {
                cts.ExitCaret();
                m_win.RefreshTagsLayout();
                /* 不吞：继续走下面的 Esc 链（与参照 XjsHostedKey 返回 false 后同路） */
            } else if (key != Qt::Key_Shift && key != Qt::Key_Control
                       && key != Qt::Key_Alt && key != Qt::Key_Meta) {
                cts.ExitCaret();
                m_win.RefreshTagsLayout();
            }
        }
    }

    /* 胶囊块选：Shift+←/→ 扩选，Del/退格摘掉选中的几颗，Esc 取消 */
    {
        TagStrip& ts = m_win.Tags();
        if (ts.HasBlockSel()) {
            auto collapseBlockTo = [this](int boundary) {
                TagStrip& strip = m_win.Tags();
                const int n = strip.items.size();
                strip.SelReset();
                m_win.ClearSelection();
                if (boundary >= n) {
                    strip.ExitCaret();
                    m_win.MoveCaretEdge(true, false);   /* 收回到链尾 = 尾区文字末尾 */
                } else {
                    strip.EnterCaret(boundary);         /* 收回到标签边界 = 标签光标原位 */
                    m_win.MoveCaretEdge(false, false);  /* 尾区文字光标归 0 */
                }
                m_win.RefreshTagsLayout();
                update();
            };
            if (key == Qt::Key_Escape) {
                ts.SelReset();
                m_win.RefreshTagsLayout();
                update();
                ev->accept();
                return;
            }
            if (key == Qt::Key_Delete || key == Qt::Key_Backspace) {
                const int lo = ts.SelLo(), hi = ts.SelHi();
                m_win.RemoveTagRange(lo, hi);   /* 带布局重算，别直调 RemoveRange */
                TagsRemoved(lo, hi - 1);
                StartSearch(true);
                update();
                ev->accept();
                return;
            }
            if ((key == Qt::Key_Left || key == Qt::Key_Right) && (mod & Qt::ShiftModifier)) {
                const int nc = qBound(0, ts.selCaret + (key == Qt::Key_Left ? -1 : 1), ts.items.size());
                if (nc == ts.selAnchor) {
                    collapseBlockTo(nc);
                } else {
                    ts.SelApply(ts.selAnchor, nc);
                    m_win.MoveCaretEdge(true, false);
                    m_win.RefreshTagsLayout();
                    update();
                }
                ev->accept();
                return;
            }
            if (key == Qt::Key_Left || key == Qt::Key_Right) {
                collapseBlockTo(key == Qt::Key_Left ? ts.SelLo() : ts.SelHi());
                ev->accept();
                return;
            }
            const QString typed = ev->text();
            const bool typingChar = !typed.isEmpty() && typed.at(0).isPrint();
            if (key != Qt::Key_Shift && key != Qt::Key_Control && key != Qt::Key_Alt && !typingChar) {
                const bool hadSel = ts.HasBlockSel();
                ts.SelReset();
                if (hadSel) m_win.RefreshTagsLayout();
            }   /* 可打印字符留给 InsertText 覆盖选中的胶囊，别在这里先清块选 */
        }
        if (!m_win.IsEditingTag() && (mod & Qt::ShiftModifier) && key == Qt::Key_Left &&
            m_win.CaretPos() == 0 && !m_win.HasSelection() && ts.items.size() > 0) {
            /* 从尾区最左 Shift+← = 选中最后一颗，再按继续向左扩 */
            ts.SelApply(ts.items.size(), ts.items.size() - 1);
            m_win.MoveCaretEdge(true, false);
            m_win.RefreshTagsLayout();
            update();
            ev->accept();
            return;
        }
    }

    if (m_win.IsEditingTag()) {
        const int ed = m_win.Tags().editIndex;
        const bool plain = !(mod & Qt::ShiftModifier) && !m_win.HasSelection();
        if (plain && key == Qt::Key_Left && m_win.CaretPos() == 0) {
            if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
            m_win.CloseTagEdit(false);
            if (ed > 0 && tagEditableAt(ed - 1)) {
                OpenTagEditUi(ed - 1);   /* 从右侧退回上一颗 = 默认落值末尾 */
            } else {
                m_win.Tags().EnterCaret(ed > 0 ? ed - 1 : 0);
                m_win.RefreshTagsLayout();
            }
            /* 换编辑对象不改链：值没动就不重搜（同一条查询重提会让列表闪一下） */
            RequeryIfChainChanged(true);
            update();
            ev->accept();
            return;
        }
        if (plain && key == Qt::Key_Right && m_win.CaretPos() == m_win.Text().size()) {
            if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
            m_win.CloseTagEdit(false);
            const int n = m_win.Tags().items.size();
            if (ed + 1 < n && tagEditableAt(ed + 1)) {
                OpenTagEditUi(ed + 1);
                m_win.MoveCaretEdge(false, false);   /* 从左侧进下一颗 = 落值开头 */
            } else if (ed + 1 < n) {
                m_win.Tags().EnterCaret(ed + 1);
                m_win.RefreshTagsLayout();
            } else {
                FocusSearch(true);
                m_win.MoveCaretEdge(false, false);   /* 最后一颗往右 = 回尾区文字开头 */
                m_win.ClearSelection();
            }
            RequeryIfChainChanged(true);
            update();
            ev->accept();
            return;
        }
        if (key == Qt::Key_Down) {
            /* 参照 XjsSearchKey：编辑中 ↓ = 先提交收回胶囊，再照常走下面的“选中列表首项并交键” */
            if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
            CommitTagEdit(false);
            update();
            /* 不 return：落到下方公共 ↓ 语义 */
        }
        if (key == Qt::Key_Escape) {
            CommitTagEdit(true);   /* 还原这颗的值，尾区文字回到框里；值没动过则不重搜 */
            update();
            ev->accept();
            return;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Tab
            || key == Qt::Key_Backtab) {
            if (key == Qt::Key_Tab || key == Qt::Key_Backtab) {
                /* 参照 XjsSearchKey：编辑态 Tab/Shift+Tab 也先提交收回胶囊，再把键盘交给列表 */
                if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
                CommitTagEdit(false);
                update();
                YieldKeysToList();   /* Tab/Shift+Tab = 提交胶囊后把键盘交给列表（参照 VK_TAB 分支） */
                ev->accept();
                return;
            }
            if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
            /* 参照 XjsSearchKey：回车 = 先提交收回胶囊，再照常走下面的回车语义（打开选中项/交键列表） */
            CommitTagEdit(false);
            update();
            /* 不 return：落到下方公共回车语义 */
        }
    }
    if ((key == Qt::Key_Tab || key == Qt::Key_Backtab) && m_win.SearchFocused()) {
        YieldKeysToList();
        ev->accept();
        return;
    }
    /* 整条链选中：Delete/Backspace 取走整条链（须先于“尾区空删最后一颗胶囊”分支） */
    if (m_win.ChainSelected() && (key == Qt::Key_Delete || key == Qt::Key_Backspace)) {
        FocusSearch(true);
        m_win.TakeChain();
        StartSearch(true);
        update();
        ev->accept();
        return;
    }
    if (!(mod & Qt::ShiftModifier) && !m_win.HasSelection() &&
        key == Qt::Key_Left && m_win.CaretPos() == 0 && m_win.HasTags()) {
        /* 尾区最左再按 ←：最后一颗可编辑就进值区（落末尾），不可编辑则标签光标停其左缘 */
        if (m_atMenu && m_atMenu->isVisible() && m_at.Tag() >= 0) AtMenuClose();
        const int last = m_win.Tags().items.size() - 1;
        if (tagEditableAt(last)) {
            OpenTagEditUi(last);   /* 默认光标落值末尾（进编辑才夺焦，参照 XjsHostedEditEnter） */
        } else {
            m_win.Tags().EnterCaret(last);
            m_win.RefreshTagsLayout();
        }
        update();
        ev->accept();
        return;
    }
    if (key == Qt::Key_Delete && m_win.SearchFocused() && m_win.Text().isEmpty()
        && !m_win.IsEditingTag() && !m_win.HasSelection() && m_win.HasTags()) {
        /* 尾区空 + Delete：可编辑非空先展开删首字，否则摘链尾那颗；列表持焦时不许走这里 */
        deleteTagAt(m_win.Tags().items.size() - 1, true);
        ev->accept();
        return;
    }
    if (key == Qt::Key_Escape) {
        /* 整块图表视图优先退出 (再按 Esc 才落到清除/藏窗链)；@图表 胶囊随页面一起摘掉，不重搜 */
        if (ChartListActive()) {
            RemoveChartCapsulesQuiet();
            ResetListPointerState(true);
            m_win.SetChartView(false);
            m_win.ClearHover();
            update();
            ev->accept();
            return;
        }
        if (!m_win.CutRows().isEmpty()) {
            /* Esc 第一级：先撤剪切灰显（参照 xjs_list.cpp 2893），不动选中与查询 */
            m_win.ClearCutRows();
            s_clipGate.token = 0;
            update();
        } else if (!m_win.SearchFocused() && m_win.SelCount() > 0) {
            /* 列表持焦：Esc 第二级先清选中，查询词保留（参照 xjs_list.cpp 2894-2899 的顺序）；
               若先清词会连带 StartSearch 换血结果集，选中也一起没了。 */
            m_win.ClearRowSelection();
            NotifySelectionChanged();
            update();
        } else if (!m_win.Text().isEmpty() || m_win.HasPreedit() || m_win.HasTags()) {
            m_win.SetText(QString());   /* 同时清链（SetText 里 Clear） */
            StartSearch(true);
            update();
        } else if (m_win.SelCount() > 0) {
            /* 搜索框持焦且仍有选中（未交列表）时补清，保持旧链末级行为 */
            m_win.ClearRowSelection();
            NotifySelectionChanged();
            update();
        } else {
            m_win.SetSelectedIndex(-1);
            NotifySelectionChanged();
            m_win.ClearHover();
            update();
            DismissWindow();   /* Esc 末级：主窗藏托盘 / 子窗关闭（参照 EscapeClearOrDismiss） */
        }
        ev->accept();
        return;
    }
    /* 整块图表视图：列表不参与键盘导航/打开/勾选（搜索框与全局键照常）；
       自绘页可滚动时方向键/翻页/Home/End 滚动页面。F2 不吞：落到下面通用重命名分支，
       由 StartRenameFor → StartRenameAskFor 弹宿主的窗内重命名输入卡。 */
    if (ChartListActive() && !m_win.SearchFocused()
        && (key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_Home || key == Qt::Key_End
            || key == Qt::Key_PageUp || key == Qt::Key_PageDown || key == Qt::Key_Return
            || key == Qt::Key_Enter || key == Qt::Key_Space
            || key == Qt::Key_Menu || (key == Qt::Key_F10 && (mod & Qt::ShiftModifier)))) {
        if (m_win.ChartScrollable()) {
            const qreal page = m_win.CurrentLayout().list.height() * 0.9;
            const qreal cur = m_win.ChartScrollY();
            if (key == Qt::Key_Up) ApplyChartScroll(cur - 48);
            else if (key == Qt::Key_Down) ApplyChartScroll(cur + 48);
            else if (key == Qt::Key_PageUp) ApplyChartScroll(cur - page);
            else if (key == Qt::Key_PageDown) ApplyChartScroll(cur + page);
            else if (key == Qt::Key_Home) ApplyChartScroll(0);
            else if (key == Qt::Key_End) ApplyChartScroll(m_win.ChartMaxScroll());
        }
        ev->accept();
        return;
    }
    if ((mod & Qt::ControlModifier) && key == Qt::Key_N && !(mod & Qt::ShiftModifier)) {
        OpenNewWindow();
        ev->accept();
        return;
    }
    if (key == Qt::Key_F5) {
        /* 参照 XjsSearchNow(false)：重查前清索引类选中态（新查询会换血结果集），不进历史；
           搜索框持焦也刷新（源 WM_KEYDOWN 的 VK_F5 在焦点分流之前，不挑焦点） */
        m_win.ClearRowSelection();
        m_win.SetSelectedIndex(-1);
        m_sel.ClearAnchor();
        NotifySelectionChanged();
        StartSearch(true, false);
        update();
        ev->accept();
        return;
    }
    if (key == Qt::Key_F2 && !m_win.SearchFocused()) {
        /* 重命名（单选；驱动器禁用——只有"确实是驱动器行"才给那句提示，组行不误导） */
        if (m_win.SelCount() == 1) {
            const int idx = m_win.SelectedIndex();
            const int fid = m_win.IdAt(idx);
            const bool isDrive = (fid >= 0 && m_win.Eng().Row(fid).isDrive);
            if (idx >= 0 && !StartRenameFor(idx) && isDrive)
                m_win.SetStatusText(Tr(QStringLiteral("状态栏.驱动器不可重命名")));
            update();
        }
        /* 多选 = 批量重命名（参照 XjsPluginBatchRename：有活跃 batchRename 插件就交给它，
           文件上下文直接给选中集 FileId，插件自建窗口处理；无插件才保持状态栏提示） */
        else if (m_win.SelCount() > 1) {
            const QVector<int> ids = SelectedFileIdsSorted();
            if (ids.isEmpty() ||
                !PluginHost::Instance().Command(QStringLiteral("batch-rename"),
                                                QStringLiteral("batchRename"), PluginToken(), ids,
                                                XJS_PLUGIN_CTX_FILE)) {
                m_win.SetStatusText(Tr(QStringLiteral("状态栏.批量重命名未实现")));
            }
            update();
        }
        ev->accept();
        return;
    }

    /* 菜单键/Shift+F10：列表持焦时在焦点行弹右键菜单（参照 VK_APPS 分支） */
    if (!m_win.SearchFocused() && (key == Qt::Key_Menu || (key == Qt::Key_F10 && (mod & Qt::ShiftModifier)))) {
        ShowContextMenuAtFocusRow();
        ev->accept();
        return;
    }
    /* Ctrl+Space = 切换焦点行勾选（不做成第二套选中状态，走 ToggleSelected 同一入口） */
    if (!m_win.SearchFocused() && key == Qt::Key_Space && (mod & Qt::ControlModifier)
        && !(mod & Qt::ShiftModifier)) {
        const int idx = m_win.FocusRow();
        if (idx >= 0 && idx < m_win.RowCount() && m_win.IdAt(idx) >= 0) {
            m_win.ToggleSelected(idx);
            RefreshStatus();
            EnsureRowVisible(idx);
            update();
            NotifySelectionChanged();
        }
        ev->accept();
        return;
    }

    /* ←/→ 恒归搜索框编辑（参照 main.cpp 的 VK_LEFT/RIGHT 分流与 XjsSearchKey：
       列表持焦也照常移搜索框光标，但只移光标不夺焦；尾已空也不抢列表焦点） */
    if (key == Qt::Key_Left || key == Qt::Key_Right) {
        const bool left = key == Qt::Key_Left;
        if (mod & Qt::ControlModifier)
            m_win.MoveCaretWord(left, (mod & Qt::ShiftModifier) != 0);   /* Ctrl+←/→ 按词跳 */
        else
            m_win.MoveCaret(left ? -1 : 1, mod & Qt::ShiftModifier);
        update();
        ev->accept();
        return;
    }
    if (key == Qt::Key_Home || key == Qt::Key_End) {
        if (m_win.SearchFocused()) {
            FocusSearch(true);
            m_win.MoveCaretEdge(key == Qt::Key_End, mod & Qt::ShiftModifier);
            update();
            ev->accept();
            return;
        }
        const bool ctrl = (mod & Qt::ControlModifier) != 0;
        const bool shift = (mod & Qt::ShiftModifier) != 0;
        MoveFocusRow(key == Qt::Key_Home ? 0 : m_win.RowCount() - 1, shift, ctrl);
        ev->accept();
        return;
    }
    if (key == Qt::Key_Up || key == Qt::Key_Down) {
        if (m_win.SearchFocused()) {
            /* 参照 XjsSearchKey：搜索框里 ↓ = 选中列表首项并把键盘焦点交给列表；↑ 不落列表 */
            if (key == Qt::Key_Down && m_win.RowCount() > 0) {
                int first = 0;
                while (first < m_win.RowCount() && m_win.IdAt(first) < 0) ++first;   /* 聚合组行不是文件 */
                if (first < m_win.RowCount()) {
                    m_win.SetSelectedIndex(first);
                    SetSelAnchor(first);
                    FocusSearch(false);
                    EnsureRowVisible(first);
                    RefreshStatus();
                    update();
                    NotifySelectionChanged();
                }
            }
            ev->accept();
            return;
        }
        if (m_win.RowCount() > 0) {
            int cur = m_win.FocusRow();
            if (cur < 0) cur = m_win.SelectedIndex();
            if (cur < 0) cur = (key == Qt::Key_Down) ? -1 : m_win.RowCount();
            MoveFocusRow(cur + (key == Qt::Key_Down ? 1 : -1),
                         (mod & Qt::ShiftModifier) != 0, (mod & Qt::ControlModifier) != 0);
        }
        ev->accept();
        return;
    }
    if (key == Qt::Key_PageDown || key == Qt::Key_PageUp) {
        if (m_win.SearchFocused() || m_win.RowCount() <= 0) {
            /* 搜索框聚焦时 PageUp/PageDown 原本是空操作；预览打开且可滚时改为翻预览页，
               列表有焦点时仍走下面的 10 行列表导航。 */
            if (m_win.SearchFocused() && m_win.PreviewVisible() &&
                m_win.PreviewPageBy(key == Qt::Key_PageDown ? 1 : -1))
                update();
            ev->accept();
            return;
        }
        /* 参照步长固定 10 行（Home/End 走独立跳转，不能靠步长数值编码） */
        const bool ctrl = (mod & Qt::ControlModifier) != 0;
        const bool shift = (mod & Qt::ShiftModifier) != 0;
        int cur = m_win.FocusRow();
        if (cur < 0) cur = m_win.SelectedIndex();
        if (cur < 0) cur = (key == Qt::Key_PageDown) ? -10 : m_win.RowCount() + 10;
        MoveFocusRow(cur + (key == Qt::Key_PageDown ? 10 : -10), shift, ctrl);
        ev->accept();
        return;
    }

    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        if (TryCustomModeWord()) {   /* 整串 `@模式名` 回车 = 转胶囊接管 */
            m_win.NavCommit(m_win.HistWord());
            update();
            ev->accept();
            return;
        }
        if (m_win.CommitInlineTags()) {   /* 框里敲完整 `@别名:值` 再回车 = 收成胶囊 */
            m_win.NavCommit(m_win.HistWord());   /* 提交型搜索记账（会话导航栈，参照 XjsSearchCommitHistory） */
            StartSearch(true);
            update();
            ev->accept();
            return;
        }
        const int selRow = m_win.SelectedIndex();
        const int selId = m_win.IdAt(selRow);
        const int primaryId = SelectedFileIdsSorted().value(0, -1);
        const bool groupSel = (selRow >= 0 && selId < 0);
        if (groupSel) {
            ToggleGroupRow(selRow);   /* 组行回车 = 展开/折叠（现有版同义） */
            ev->accept();
            return;
        }
        /* 搜索框持焦：默认选中=1 且非在途且有选中项才打开；否则照 XjsSearchJumpToList(true)
           ——提交历史 + 重查 + 交键给列表，在途则完成后再选中首项（chrome.cpp:728-744） */
        if (m_win.SearchFocused()) {
            if (m_session.Cfg().defaultSel == 1 && !m_run.Running() && m_win.SelCount() > 0) {
                /* 参照 xjs_chrome.cpp:732-741：动作先由列表回车分支执行，随后 XjsSearchNow(true)
                   换血结果并清选中（Shift 分支由 XjsHostedTagFolders 自己重搜，不再补一刀）。 */
                auto refreshAfterAction = [this] {
                    FlushHistory();
                    m_win.NavCommit(m_win.HistWord());
                    StartSearch(true, false);
                };
                if (ev->modifiers() & Qt::ShiftModifier) {
                    OnMenuAction(mid::CtxSearchHere);
                    ev->accept();
                    return;
                }
                if (ev->modifiers() & Qt::ControlModifier) {
                    if (primaryId >= 0) xjs::RevealInFolder(m_win.Eng().Row(primaryId).path);
                    refreshAfterAction();
                    ev->accept();
                    return;
                }
                if (ev->modifiers() & Qt::AltModifier) {
                    OnMenuAction(mid::CtxProps);
                    refreshAfterAction();
                    ev->accept();
                    return;
                }
                OpenSelected();
                refreshAfterAction();
                ev->accept();
                return;
            }
            FlushHistory();
            m_win.NavCommit(m_win.HistWord());
            StartSearch(true);
            if (m_run.Running())
                m_sel.MarkFirstPending();
            else if (m_win.RowCount() > 0)
                MoveFocusRow(0, false, false);
            FocusSearch(false);
            ev->accept();
            return;
        }

        /* 列表持焦：无选中先选首项（两段式，不打开）；有选中再按修饰键分发 */
        if (m_win.SelCount() <= 0) {
            FlushHistory();
            if (m_run.Running()) {
                m_sel.MarkFirstPending();
            } else if (m_win.RowCount() > 0) {
                MoveFocusRow(0, false, false);
            } else if (m_win.HasTags() || !m_win.Text().isEmpty()) {
                m_win.NavCommit(m_win.HistWord());
                StartSearch(true);
            }
            ev->accept();
            return;
        }
        if (ev->modifiers() & Qt::ControlModifier) {
            if (primaryId >= 0) xjs::RevealInFolder(m_win.Eng().Row(primaryId).path);
            ev->accept();
            return;
        }
        if (ev->modifiers() & Qt::ShiftModifier) {
            OnMenuAction(mid::CtxSearchHere);
            ev->accept();
            return;
        }
        if (ev->modifiers() & Qt::AltModifier) {
            OnMenuAction(mid::CtxProps);
            ev->accept();
            return;
        }
        FlushHistory();   /* 回车 = 输入结束（现有版 XjsHistYieldFlush） */
        m_win.NavCommit(m_win.HistWord());   /* 打开选中项前也记账（参照 XjsSearchNow(true) 同拍提交） */
        OpenSelected();
        ev->accept();
        return;
    }
    if (key == Qt::Key_Backspace) {
        const bool ctrlKey = (mod & Qt::ControlModifier) != 0;
        if (m_win.IsEditingTag()) {
            FocusSearch(true);
            /* 编辑期：值空且无选区 = 退格摘掉**正在编的这颗**（参照 XjsHostedKey 编辑期
               `atTail && text.empty()` → XjsHostedRemoveTag(ed)；不是链尾那颗）。 */
            if (m_win.Text().isEmpty() && !m_win.HasSelection()) {
                const int ed = m_win.Tags().editIndex;
                if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
                m_win.CloseTagEdit(false);   /* 值空收口，不触发查询 */
                m_win.RemoveTag(ed);
                TagsRemoved(ed, ed);
                StartSearch(true);
                update();
                ev->accept();
                return;
            }
            if (ctrlKey) m_win.DeleteWord(false);
            else m_win.Backspace();
            ScheduleSearch();
            update();
            ev->accept();
            return;
        }
        if (m_win.CaretPos() == 0 && !m_win.HasSelection() && m_win.HasTags()) {
            /* 尾区最左（含尾词非空但光标在 0）：退格先走 DeleteAt 语义，
               可编辑非空 = 展开并删值尾字，删空/不可编辑才摘整颗（不在这里夺焦） */
            deleteTagAt(m_win.Tags().items.size() - 1, false);
            ev->accept();
            return;
        }
        /* 参照 XjsSearchKey：只有真的删了字（有选区或光标不在首）才夺焦；
           空框/首光标退格无删除，列表焦点保持不动。 */
        const bool willDelete = m_win.HasSelection() || m_win.CaretPos() > 0;
        if (willDelete) FocusSearch(true);
        if (ctrlKey) m_win.DeleteWord(false);
        else m_win.Backspace();
        if (willDelete) ScheduleSearch();
        update();
        ev->accept();
        return;
    }
    if (key == Qt::Key_Delete) {
        if (m_win.IsEditingTag() && m_win.Text().isEmpty() && !m_win.HasSelection()) {
            /* 编辑期空值 Delete = 摘掉正在编的这颗（参照同一条 atTail 分支） */
            const int ed = m_win.Tags().editIndex;
            if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
            m_win.CloseTagEdit(false);
            m_win.RemoveTag(ed);
            TagsRemoved(ed, ed);
            StartSearch(true);
            update();
            ev->accept();
            return;
        }
        if (m_win.SearchFocused()) {
            FocusSearch(true);
            if (mod & Qt::ControlModifier) m_win.DeleteWord(true);
            else m_win.DeleteForward();
            ScheduleSearch();
            update();
        } else if (m_win.SelCount() > 0) {
            /* 列表态 Delete = 删除确认框（Shift+Del 默认勾永久删除）；确认后才动文件 */
            AskDeleteSelected((mod & Qt::ShiftModifier) != 0);
        }
        ev->accept();
        return;
    }

    /* 可打印字符：焦点不在搜索框时也直接进搜索框（现有版同口径：打字即搜） */
    const QString t = ev->text();
    if (!t.isEmpty() && t.at(0).isPrint()) {
        FocusSearch(true);
        m_win.InsertText(t);
        ScheduleSearch();
        update();
        ev->accept();
        return;
    }
    QWidget::keyPressEvent(ev);
}

/* F3/F4 是命令键：按下只留给编辑态/重命名吞，动作落在松开（参照 main.cpp WM_KEYUP）。
   自动重复的 release 不触发；模态/灯箱/面板持键时让位。 */
void XjsHostWindow::keyReleaseEvent(QKeyEvent* ev) {
    const int key = ev->key();
    if ((key == Qt::Key_F3 || key == Qt::Key_F4) && !ev->isAutoRepeat()) {
        const bool panelKeys = m_win.PluginPanelActive()
                               && PluginHost::Instance().PanelHasFocus(PluginToken());
        if (!m_win.GuideActive() && !panelKeys && !AskModal() && !m_lb.Active()
            && !m_win.RenameActive()) {
            if (key == Qt::Key_F3) {
                ShowModeMenu();
            } else {
                m_win.SetPreviewVisible(!m_win.PreviewVisible());
                PreparePreview();
                update();
            }
            ev->accept();
            return;
        }
    }
    QWidget::keyReleaseEvent(ev);
}

void XjsHostWindow::inputMethodEvent(QInputMethodEvent* ev) {
    if (m_win.GuideActive()) {
        ev->accept();
        return;
    }
    /* 模态卡/灯箱输入法优先于插件面板软焦点：上屏只进宿主当前模态字段 */
    if (m_modeDlg.Active()) {
        if (!ev->commitString().isEmpty()) {
            if (ModeDlgField* f = ActiveModeField()) f->edit.preedit.clear();
            ModeDlgInputText(ev->commitString());
        } else {
            ModeDlgSetPreedit(ev->preeditString());
        }
        ev->accept();
        return;
    }
    if (m_alias.Active()) {
        if (!ev->commitString().isEmpty()) {
            m_alias.Edit().preedit.clear();
            AliasInputText(ev->commitString());
        } else {
            AliasSetPreedit(ev->preeditString());
        }
        ev->accept();
        return;
    }
    if (AskModal()) {
        ev->accept();
        return;
    }
    if (m_win.PluginPanelActive() && PluginHost::Instance().PanelHasFocus(PluginToken())) {
        QWidget* fw = QApplication::focusWidget();
        const bool nativePanel = m_pluginPanelWidget != nullptr;
        const bool focusInPanel = nativePanel && fw &&
            (fw == m_pluginPanelWidget || m_pluginPanelWidget->isAncestorOf(fw));
        if (!nativePanel || focusInPanel) {
            const QString commit = ev->commitString();
            for (const QChar ch : commit) {
                if (ch.isNull()) continue;
                PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_KEY_CHAR, 0, 0, 0, 0,
                                                  unsigned(ch.unicode()));
            }
            ev->accept();
            return;
        }
        /* 原生面板软焦点：输入法组合/上屏属于搜索输入，先归还面板焦点再走宿主搜索框。 */
        PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_KEY_BLUR, 0, 0);
    }
    /* 行内重命名编辑态：IME 先归编辑框（焦点不回搜索框），commit/preedit 都落到 m_ren* 字段 */
    if (m_win.RenameActive()) {
        if (!ev->commitString().isEmpty()) {
            m_win.RenameSetPreedit(QString());
            m_win.RenameInputText(ev->commitString());
        } else {
            m_win.RenameSetPreedit(ev->preeditString());
        }
        update();
        ev->accept();
        return;
    }
    FocusSearch(true);
    if (!ev->commitString().isEmpty()) {
        m_win.SetPreedit(QString());
        m_imePreedit = false;
        m_win.InsertText(ev->commitString());
        ScheduleSearch();
    } else {
        const QString pre = ev->preeditString();
        m_imePreedit = !pre.isEmpty();
        m_win.SetPreedit(pre);
    }
    update();
    ev->accept();
}

QVariant XjsHostWindow::inputMethodQuery(Qt::InputMethodQuery q) const {
    /* 模式对话框：候选窗贴聚焦字段的 caret（模板多行按逻辑行定位） */
    if (m_modeDlg.Active()) {
        const ModeDlgField* f = ActiveModeField();
        switch (q) {
        case Qt::ImEnabled:
            return QVariant(f != nullptr);
        case Qt::ImSurroundingText:
            return QVariant(f ? f->edit.text : QString());
        case Qt::ImCursorPosition:
            return QVariant(f ? int(f->edit.caret) : 0);
        case Qt::ImAnchorPosition:
            return QVariant(f ? int(f->edit.selEnd > f->edit.selStart ? f->edit.selStart : f->edit.caret) : 0);
        case Qt::ImCursorRectangle: {
            if (!f || m_modeDlg.ActiveField() < 0) return QVariant();
            const QRectF area = ModeDlgTextArea(m_modeDlg.ActiveField());
            const qreal lh = 12.5 * 1.5;   /* 模板多行行高（与对话框实现同值） */
            const QFontMetricsF fm(App::Get().UiFont(12.5, QFont::Normal));
            qreal x = area.left() - f->edit.scroll;
            qreal y = area.top();
            if (m_modeDlg.ActiveField() != 2) {
                x += fm.horizontalAdvance(f->edit.text.left(f->edit.caret));
            } else {
                int lineStart = 0, li = 0;
                for (int i = 0; i <= f->edit.text.size(); ++i) {
                    if (i == f->edit.text.size() || f->edit.text.at(i) == QLatin1Char('\n')) {
                        if (f->edit.caret <= i) break;
                        lineStart = i + 1;
                        ++li;
                    }
                }
                x += fm.horizontalAdvance(f->edit.text.mid(lineStart, f->edit.caret - lineStart));
                y += li * lh - f->scrollY;
            }
            if (!f->edit.preedit.isEmpty()) x += fm.horizontalAdvance(f->edit.preedit);
            x = qBound(area.left(), x, qMax<qreal>(area.left(), area.right() - 2));
            const qreal z = UiZoom();
            const qreal h = m_modeDlg.ActiveField() == 2 ? lh : area.height();
            return QVariant(QRectF(x * z, y * z, 2 * z, h * z));
        }
        default:
            return QWidget::inputMethodQuery(q);
        }
    }
    /* 设置别名卡：候选窗必须贴别名输入框的 caret，不能吊在窗口左上角 */
    if (m_alias.Active()) {
        const QRectF tr = m_alias.Input().adjusted(9, 2, -6, -2);
        const QFontMetricsF fm(App::Get().UiFont(13, QFont::Normal));
        switch (q) {
        case Qt::ImCursorRectangle: {
            qreal x = tr.left() - m_alias.Edit().scroll + fm.horizontalAdvance(m_alias.Edit().text.left(m_alias.Edit().caret));
            if (!m_alias.Edit().preedit.isEmpty()) x += fm.horizontalAdvance(m_alias.Edit().preedit);
            x = qBound(tr.left(), x, qMax<qreal>(tr.left(), tr.right() - 2));
            const qreal z = UiZoom();
            return QVariant(QRectF(x * z, tr.top() * z, 2 * z, tr.height() * z));
        }
        case Qt::ImSurroundingText:
            return QVariant(m_alias.Edit().text);
        case Qt::ImCursorPosition:
            return QVariant(int(m_alias.Edit().caret));
        case Qt::ImAnchorPosition:
            return QVariant(int(m_alias.Edit().selEnd > m_alias.Edit().selStart ? m_alias.Edit().selStart : m_alias.Edit().caret));
        case Qt::ImEnabled:
            return QVariant(true);
        default:
            return QWidget::inputMethodQuery(q);
        }
    }
    /* 行内重命名编辑态：候选窗贴行内编辑框的 caret（与搜索框同一套 advance 算式） */
    if (m_win.RenameActive()) {
        const QRectF rr = m_win.RenameRect();
        const QRectF inner(rr.left() + 3, rr.top(), qMax<qreal>(0, rr.width() - 7), rr.height());
        const QFontMetricsF fm(App::Get().UiFont(dims::kFontRow, QFont::Normal));
        switch (q) {
        case Qt::ImCursorRectangle: {
            const int caret = m_win.RenameCaretPos();
            qreal x = inner.left() + fm.horizontalAdvance(m_win.RenameText().left(caret));
            x = qBound(inner.left(), x, qMax<qreal>(inner.left(), inner.right() - 2));
            const qreal z = UiZoom();
            return QVariant(QRectF(x * z, (inner.top() + 2) * z, 2 * z, (inner.height() - 4) * z));
        }
        case Qt::ImSurroundingText:
            return QVariant(m_win.RenameText());
        case Qt::ImCursorPosition:
            return QVariant(int(m_win.RenameCaretPos()));
        case Qt::ImAnchorPosition:
            return QVariant(int(m_win.RenameCaretPos()));
        case Qt::ImEnabled:
            return QVariant(true);
        default:
            return QWidget::inputMethodQuery(q);
        }
    }
    switch (q) {
    case Qt::ImEnabled:
        return QVariant(true);
    case Qt::ImCursorRectangle: {
        /* 光标矩形跟真实 caret 走，输入法候选窗才会贴着搜索框里的那个字，
           而不是固定吊在编辑区左缘 / 被 @ 浮层抢到菜单底边。
           几何与搜索框光标同源（EditCaretRect：文字左内距 2 + 横向滚动），
           旧写法少 2px 内距，候选窗会中心偏左。 */
        const QRectF cr = m_win.EditCaretRect();
        if (cr.isEmpty()) return QVariant();
        const qreal z = UiZoom();
        return QVariant(QRectF(cr.left() * z, cr.top() * z, 2 * z, cr.height() * z));
    }
    case Qt::ImSurroundingText:
        return QVariant(m_win.Text());
    case Qt::ImCursorPosition:
        return QVariant(int(m_win.CaretPos()));
    case Qt::ImAnchorPosition:
        return QVariant(int(m_win.CaretPos()));
    default:
        break;
    }
    return QWidget::inputMethodQuery(q);
}

/* ---------------- 选中 / 打开 ---------------- */

void XjsHostWindow::NotifySelectionChanged() {
    /* 插件通过 SDK 的 xjs_result_GetSelectedCount / CopySelectedFileId 读选中集，
       数据源是结果对象自身的选中集合；界面选中集必须同步过去插件才看得到。 */
    if (xjs_result* r = m_win.Eng().ResultHandle()) {
        xjs_result_SelectClear(r);
        const QVector<int> ids = SelectedFileIdsSorted();
        for (int id : ids) {
            if (id >= 0) xjs_result_SelectAdd(r, id);
        }
    }
    PluginHost::Instance().DispatchEvent(XJS_PLUGIN_EVT_SELECTION, PluginToken(),
                                         m_win.Eng().ResultHandle());
    /* 鼠标/键盘选到新媒体文件时，由预览接管流程调用插件的 OnPreview。 */
    PreparePreview();
}

void XjsHostWindow::SetSelAnchor(int row) {
    m_sel.SetAnchor(row, row >= 0 ? m_win.IdAt(row) : -1);
}

void XjsHostWindow::EnsureSelAnchor(int row) {
    if (!m_sel.HasAnchor()) SetSelAnchor(row);
}

void XjsHostWindow::SelectRow(int idx, bool scrollIntoView) {
    if (idx < 0 || idx >= m_win.RowCount()) return;
    m_win.SetSelectedIndex(idx);
    SetSelAnchor(idx);
    if (scrollIntoView) EnsureRowVisible(idx);
    update();
    NotifySelectionChanged();
}

/* 键盘焦点行滚进视口（参照 XjsEnsureVisible）：上下各贴边一像素留白 */
void XjsHostWindow::EnsureRowVisible(int idx) {
    if (idx < 0 || idx >= m_win.RowCount()) return;
    const qreal rh = m_win.RowHeight();
    const qreal top = idx * rh;
    const qreal bottom = top + rh;
    const qreal view = m_win.CurrentLayout().list.height();
    if (top < m_win.ScrollTop()) m_win.SetScroll(int(top));
    else if (bottom > m_win.ScrollTop() + view) m_win.SetScroll(int(bottom - view));
}

/* 键盘导航落地（参照 XjsListKey 尾段三分）：Shift 从锚点扩选（先清旧集合），Ctrl 只移焦点，
   无修饰单选；三种都保证焦点行在视口内。 */
void XjsHostWindow::MoveFocusRow(int next, bool shift, bool ctrl) {
    if (m_win.RowCount() <= 0) return;
    next = qBound(0, next, m_win.RowCount() - 1);
    if (shift) {
        int anchor = m_sel.Anchor();
        if (anchor < 0) anchor = m_win.FocusRow();
        if (anchor < 0) anchor = next;
        m_win.SelectRange(anchor, next);
        SetSelAnchor(anchor);
        RefreshStatus();
    } else if (ctrl) {
        m_win.SetFocusRow(next);
    } else {
        m_win.SetSelectedIndex(next);
        SetSelAnchor(next);
        RefreshStatus();
    }
    EnsureRowVisible(next);
    update();
    if (!ctrl) NotifySelectionChanged();
}

/* 菜单键/Shift+F10：焦点行优先，否则回落到主选中项；索引越界（结果收缩）不弹 */
void XjsHostWindow::ShowContextMenuAtFocusRow() {
    int idx = m_win.FocusRow();
    if (idx < 0) idx = m_win.PrimaryRow();
    if (idx < 0 || idx >= m_win.RowCount()) return;
    const int fileId = m_win.IdAt(idx);
    /* 组行不是文件：走组行菜单，不进选中集；文件行未选中则先单选（同右键） */
    if (fileId >= 0 && !m_win.IsRowSelected(idx)) SelectRow(idx, false);
    EnsureRowVisible(idx);
    const Layout& L = m_win.CurrentLayout();
    const qreal rh = m_win.RowHeight();
    const qreal y = L.list.top() + idx * rh - m_win.ScrollTop();
    const qreal x = L.list.left() + 120;
    ShowContextMenu(ContentToGlobal(QPointF(x, y)), idx);
}

/* Ctrl 点 = 切换；Shift 点 = 从锚点连选（资源管理器口径）；普通点 = 单选 */
void XjsHostWindow::SelectRowWithModifiers(int idx, Qt::KeyboardModifiers mod, bool extendAnchor) {
    if (idx < 0 || idx >= m_win.RowCount()) return;
    if (mod & Qt::ControlModifier) {
        m_win.ToggleSelected(idx);
        SetSelAnchor(idx);
    } else if ((mod & Qt::ShiftModifier) && !extendAnchor && m_sel.HasAnchor()) {
        m_win.SelectRange(m_sel.Anchor(), idx);
    } else {
        SelectRow(idx, false);
    }
    update();
    NotifySelectionChanged();
}

QVector<int> XjsHostWindow::SelectedFileIdsSorted() const {
    /* 参照 XjsSelFileIds：复制序 = 结果行序；这里按显示行升序，组行（负 ID）跳过 */
    QVector<int> ids;
    QList<int> rows = m_win.SelectedRows().values();
    std::sort(rows.begin(), rows.end());
    for (int row : rows) {
        const int id = m_win.IdAt(row);
        if (id >= 0) ids.push_back(id);
    }
    if (ids.isEmpty()) {
        const int id = m_win.SelectedFileId();
        if (id >= 0) ids.push_back(id);
    }
    return ids;
}

void XjsHostWindow::OpenSelected() {
    /* 回车/双击 = 只开首条选中（参照 main.cpp case 1 与 xjs_list.cpp VK_RETURN：
       选中集非空时取复制序首项，不是"把所有选中项都打开"） */
    const QVector<int> ids = SelectedFileIdsSorted();
    if (!ids.isEmpty()) {
        OpenFileId(ids[0]);
        return;
    }
    const int id = m_win.SelectedFileId();
    if (id >= 0) OpenFileId(id);
}

void XjsHostWindow::OpenMultiSelected() {
    const QVector<int> ids = SelectedFileIdsSorted();
    if (ids.isEmpty()) return;
    /* 参照 main.cpp case 11：>10 项先确认，确认前抓 FileId，确认后逐个打开 */
    if (ids.size() > 10) {
        ShowConfirmAsk(ConfirmAskKind::OpenMulti, ids);
        return;
    }
    for (int id : ids) OpenFileId(id);
}

void XjsHostWindow::RevealSelected() {
    const QVector<int> ids = SelectedFileIdsSorted();
    if (ids.isEmpty()) return;
    const QString path = m_win.Eng().PathOf(ids.first());
    if (!path.isEmpty()) xjs::RevealInFolder(path);
}

void XjsHostWindow::RevealMultiSelected() {
    const QVector<int> ids = SelectedFileIdsSorted();
    if (ids.isEmpty()) return;
    /* 参照 main.cpp case 12：>20 项先确认；确认前抓 FileId，确认后逐个定位 */
    if (ids.size() > 20) {
        ShowConfirmAsk(ConfirmAskKind::RevealMulti, ids);
        return;
    }
    for (int id : ids) {
        const QString path = m_win.Eng().PathOf(id);
        if (!path.isEmpty()) xjs::RevealInFolder(path);
    }
}

void XjsHostWindow::OpenFileId(int fileId) {
    const QString path = m_win.Eng().PathOf(fileId);
    if (path.isEmpty()) return;
    /* 参照 XjsOpenFile：打开前先做存在性检查 —— “打开后隐藏”开启时，失败提示会被藏窗吞掉 */
    if (!QFileInfo::exists(path)) {
        ShowConfirmAsk(ConfirmAskKind::Missing, {}, path);
        return;
    }
    /* OnOpenRequest：插件可先接管"打开"（首个返回非 0 的插件即接管，宿主不再打开） */
    if (PluginHost::Instance().TakeOpen(path, fileId, PluginToken())) {
        RefreshStatus();
        return;
    }
    /* 打开加分走写队列：内容搜索持读锁时不能直写（会卡到整轮搜完）；落库后由
       BroadcastWritesLanded 统一清缓存、按文件ID把选中/焦点归位（评分改序会重排结果） */
    if (m_session.Cfg().openScore > 0)
        m_win.Eng().SubmitRating(fileId, m_session.Cfg().openScore);
    /* 设置-打开：asyncOpen = 工作线程启动（不卡 UI）；elevation = 继承本程序管理员令牌，
       关 = 借 Explorer Shell 通道以标准权限打开（委托动词/zip 等仍由 Shell 展开）。 */
    OpenPath(path, m_session.Cfg().elevation, m_session.Cfg().asyncOpen);
    if (m_session.Cfg().openHide) hide();
    RefreshStatus();
}

/* ==================== 拖出文件（现有版 XjsDragOutSelected 同语义） ==================== */

/* 参照 g_dragOutPaths / g_dragOutEndTick：拖出快照是**进程级**的（拖出模态串行，
   不存在并发会话），插件 drag.lastPaths 只能从主窗读；挂某个窗口会让副窗拖出丢快照。 */
static QStringList s_lastDragPaths;
static unsigned long s_lastDragEndTick = 0;

QStringList XjsHostWindow::PluginLastDragPaths() const { return s_lastDragPaths; }
unsigned long XjsHostWindow::PluginLastDragEndTick() const { return s_lastDragEndTick; }

void XjsHostWindow::DragOutSelected() {
    QList<QUrl> urls;
    QStringList paths;
    QList<int> rows = m_win.SelectedRows().values();
    std::sort(rows.begin(), rows.end());
    for (const int row : rows) {
        const int id = m_win.IdAt(row);
        if (id < 0) continue;   /* 聚合组行不是文件：拖整个集合时跳过 */
        const QString path = m_win.Eng().PathOf(id);
        if (!path.isEmpty()) {
            urls << QUrl::fromLocalFile(path);
            paths << path;
        }
    }
    if (urls.isEmpty()) return;
    s_lastDragPaths = paths;
    auto* mime = new QMimeData;
    mime->setUrls(urls);   /* uri-list：资源管理器/桌面可直接落（CF_HDROP 的 shell 路同义） */
    QDrag drag(this);
    drag.setMimeData(mime);
    /* 参照只允许 DROPEFFECT_COPY：Windows 资源管理器同盘落放若接受 Move 会直接移动源文件 */
    drag.exec(Qt::CopyAction);
    /* 参照 g_dragOutEndTick：拖出结束（落下/取消）才更新时间，插件按它判“是不是刚拖的” */
    s_lastDragEndTick = static_cast<unsigned long>(QDateTime::currentMSecsSinceEpoch());
    update();
}

void XjsHostWindow::DragOutTagText(const QString& text) {
    if (text.trimmed().isEmpty()) return;
    auto* mime = new QMimeData;
    mime->setText(text);   /* 只带人话形：丢进记事本/别的输入框也是可读文字，粘回搜索框还能长回胶囊 */
    QDrag drag(this);
    drag.setMimeData(mime);
    drag.exec(Qt::CopyAction);   /* 与文件拖出同口径：只复制，不让接收方搬走源数据 */
    update();
}

/* ==================== 框选（现有版 XjsMarquee* 同构） ==================== */

/* 框选“矩形+选区”随点更新：pt=视口坐标。绘制矩形 x=水平包络，y=内容 span 投回视口；
   选择计算走内容坐标（随滚动伸长 = 选区向下/上续） */
void XjsHostWindow::ListMarqueeTrackTo(const QPointF& pt) {
    m_mqPt = pt;
    const Layout& L = m_win.CurrentLayout();
    const double curContent = pt.y() - L.list.top() + m_win.ScrollTop();
    const QPointF startPt = m_listGesture.MarqueeStartPt();
    const double startY = m_listGesture.MarqueeStartY();
    const double y0 = qMin(startY, curContent);
    const double y1 = qMax(startY, curContent);
    const double y0v = L.list.top() + (y0 - m_win.ScrollTop());
    const double y1v = L.list.top() + (y1 - m_win.ScrollTop());
    m_win.SetMarqueeRect(QRectF(QPointF(qMin(startPt.x(), pt.x()), y0v),
                                QPointF(qMax(startPt.x(), pt.x()), y1v)).normalized(),
                         m_listGesture.MarqueeMoved());
    ApplyMarqueeSelection(y0, y1, qMin(startPt.x(), pt.x()), qMax(startPt.x(), pt.x()));
}

/* 选区按 span 下发（现有版 XjsApplyMarquee：清空 + 逐行加，每帧重放不做差集）。
   列表/详情按 y 选整行；网格按格子二维相交（每排一段 [排*cols+c1, 排*cols+c2]）。
   主选中项冻结（预览不逐帧重载 — 参照 XjsMarqueeMoved 闸），松开才补刷终态 */
void XjsHostWindow::ApplyMarqueeSelection(double y0c, double y1c, double rx1, double rx2) {
    const double rowH = m_win.RowHeight();
    const int n = m_win.RowCount();
    /* 网格档 = ViewMode>=3（与 Paint 的 gridView 同口径）。不能再用 !Layout.listView：
       详情档 vm=2 的 listView 也是 false，会被误判成网格，按 r*cols+c 合成行号，
       与列表真实行号错位——框选有计数但行不亮。详情/列表/紧凑都按整行选。 */
    const bool grid = m_win.ViewMode() >= 3;
    if (rowH <= 0 || n <= 0) { m_win.ApplyMarqueeSpans({}); RefreshStatus(); return; }
    QVector<QPair<int,int>> spans;
    if (grid) {
        const int cols = m_win.GridCols();
        const double itemW = dims::kGridItemW[qBound(3, m_win.ViewMode(), 4)];
        if (cols <= 0 || itemW <= 0) { m_win.ApplyMarqueeSpans({}); RefreshStatus(); return; }
        int r1 = int(std::floor(y0c / rowH));
        int r2 = int(std::floor((y1c - 0.001) / rowH));
        const double gx0 = rx1 - m_win.CurrentLayout().list.left() - 12;
        const double gx1 = rx2 - m_win.CurrentLayout().list.left() - 12;
        int c1 = int(std::floor(gx0 / itemW));
        int c2 = int(std::floor((gx1 - 0.001) / itemW));
        if (r1 < 0) r1 = 0;
        if (c1 < 0) c1 = 0;
        if (c2 >= cols) c2 = cols - 1;
        if (r2 < 0 || c2 < 0 || r1 > r2 || c1 > c2) { m_win.ApplyMarqueeSpans({}); RefreshStatus(); return; }
        for (int r = r1; r <= r2; ++r) {
            const int lo = r * cols + c1, hi = r * cols + c2;
            if (lo >= n) break;
            spans.push_back({ lo, qMin(hi, n - 1) });
        }
    } else {
        int r1 = int(std::floor(y0c / rowH));
        int r2 = int(std::floor((y1c - 0.001) / rowH));   /* 尾边贴行界时不含下一行 */
        if (r2 < 0 || r1 >= n || r1 > r2) { m_win.ApplyMarqueeSpans({}); RefreshStatus(); return; }
        if (r1 < 0) r1 = 0;
        if (r2 >= n) r2 = n - 1;
        spans.push_back({ r1, r2 });
    }
    m_win.ApplyMarqueeSpans(spans);   /* 组行（负合成 ID）不是文件，跳过 */
    RefreshStatus();
}

/* 触发带 + 等效离缘距离：视口上下各一行高为慢速带；越过视口边缘后每像素按 2 倍计。
   返回方向，dist 出参为距离。视口底缘取 ListViewHeight（横滚条带让位后，同渲染裁剪口径） */
bool XjsHostWindow::ListMarqueeAutoScrollStep(const QPointF& pt, qint64 nowMs) {
    if (!m_listGesture.MarqueeOn() || !m_listGesture.MarqueeMoved()) { ListMarqueeScrollStop(); return false; }
    const double rowH = m_win.RowHeight();
    if (rowH <= 0) { ListMarqueeScrollStop(); return false; }
    const Layout& L = m_win.CurrentLayout();
    const double viewH = m_win.ListViewHeight();
    const double top = L.list.top();
    const double bottom = top + viewH;
    double band = rowH;
    if (band > viewH / 4) band = viewH / 4;   /* 极矮视口不让上下两带重叠 */
    int dir = 0;
    double dist = 0;
    if (pt.y() < top + band) {
        dir = -1;
        dist = (top + band) - pt.y();
        const double out = top - pt.y();
        if (out > 0) dist += out * 2.0;
    } else if (pt.y() > bottom - band) {
        dir = 1;
        dist = pt.y() - (bottom - band);
        const double out = pt.y() - bottom;
        if (out > 0) dist += out * 2.0;
    }
    if (!m_mqAnim.SetDir(dir)) { ListMarqueeScrollStop(); return false; }   /* 回视口中部：摘表 */
    const double maxScroll = m_win.MaxScroll();
    if (dir > 0 ? m_win.ScrollTop() >= maxScroll - 0.001 : m_win.ScrollTop() <= 0.001) {
        ListMarqueeScrollStop();   /* 已到内容顶/底：不空转整窗重绘 */
        return false;
    }
    const qint64 last = m_mqLastMs;
    m_mqLastMs = nowMs;
    if (last && nowMs > last) {
        double dt = double(nowMs - last) / 1000.0;
        if (dt > 0.25) dt = 0.25;   /* 卡顿/切窗回来不补一大段 */
        double tickMs = QGuiApplication::styleHints()->mouseDoubleClickInterval() / 5.0;   /* 系统传统自动滚节拍 */
        tickMs = qBound(40.0, tickMs, 200.0);
        double rate = qBound(2.0, (dist / rowH) * (1000.0 / tickMs) * 2.0, 160.0);
        /* 滚动自带整窗重绘：多条 mousemove 攒到 ~60fps 再按累积行数一次性步进 */
        const int rows = m_mqAnim.Advance(nowMs, dt, rate);
        if (rows > 0) {
            m_win.SetScroll(int(m_win.ScrollTop() + dir * rows * rowH));   /* 整行步进 */
            ListMarqueeTrackTo(pt);   /* scrollTop 变了：选区向下/上续 */
        }
    }
    return true;
}

void XjsHostWindow::ListMarqueeScrollEnsureTimer() {
    if (m_mqTimerId) return;
    if (!m_mqClock.isValid()) m_mqClock.start();
    m_mqTimerId = startTimer(40);
}

void XjsHostWindow::ListMarqueeScrollStop() {
    m_mqAnim.Stop();
    m_mqLastMs = 0;
    if (m_mqTimerId) { killTimer(m_mqTimerId); m_mqTimerId = 0; }
}

/* 框选松开的终态补刷：停自动滚表 + 解除武装 + 主选中项落到最终选区 + 通知一次。
   拖动期主选中项与预览是冻结的（参照 XjsMarqueeMoved 闸），不补这一下预览就停在拖动前的行，
   插件也收不到选中事件。空白 / 未选行 / 组行三种起手的松开都走这里。 */
void XjsHostWindow::FinishMarqueeRelease() {
    ListMarqueeScrollStop();
    m_listGesture.EndMarquee();
    int first = -1;
    for (const int row : m_win.SelectedRows()) {
        if (m_win.IdAt(row) < 0) continue;
        if (first < 0 || row < first) first = row;
    }
    m_win.SetSelIndexKeepRows(first);
    m_win.SetMarqueeRect(QRectF(), false);
    update();
    NotifySelectionChanged();
}

/* ==================== 会话导航（参照 XjsHistoryNav/XjsRecallQuery） ==================== */

void XjsHostWindow::NavGo(int dir) {
    const QString word = m_win.NavPeek(dir);
    if (word.isEmpty()) return;   /* 到头/栈空：参照边界检查 = 点了没反应 */
    m_win.NavStep(dir);
    /* 回放抑制再入栈（参照 g_navJumping 闸） */
    m_win.SetNavJumping(true);
    /* 先清链再置入：栈里可能是整条胶囊链的人话形，不清就把新胶囊接在旧链后面
       （参照 XjsRecallQuery 注释："表象是'按后退结果反而多了一个条件'"）。SetText 自清链。 */
    m_win.SetText(word);
    m_win.CommitInlineTags();   /* 人话整串里的 `@档:值` 重新落成胶囊（参照 XjsSearchSetTextCommit） */
    StartSearch(true, false);   /* 程序回放：只查，不进历史/不推导航栈 */
    m_win.SetNavJumping(false);
    update();
}

/* ==================== 行内重命名触发收口 ==================== */

bool XjsHostWindow::StartRenameFor(int idx) {
    if (ChartListActive()) return StartRenameAskFor(idx);
    if (m_renBlinkTimerId) { killTimer(m_renBlinkTimerId); m_renBlinkTimerId = 0; }
    if (!m_win.RenameStart(idx)) return false;
    FocusSearch(false);   /* 键盘/光标归编辑框（参照 XjsRenameStart 内 XjsSearchFocus(false)） */
    /* 若触发时指针已落在新编辑框内（F2/慢速二击），当场换 I-beam；
       不在框内则按悬停判定回落箭头，避免沿用触发前搜索框的 I-beam。
       与参照 WM_SETCURSOR 同义，不等下一次 mouseMove。 */
    ApplyHoverCursorAt(ContentPos(mapFromGlobal(QCursor::pos())));
    m_renBlinkTimerId = startTimer(500);   /* 光标闪烁（参照 XjsCaretBlink 绑定主窗口径） */
    update();
    return true;
}

bool XjsHostWindow::StartRenameAskFor(int idx) {
    if (ModalOverlayActive()) return false;
    if (idx < 0 || idx >= m_win.RowCount()) return false;
    const int fileId = m_win.IdAt(idx);
    if (fileId < 0) return false;
    const RowInfo rd = m_win.Eng().Row(fileId);
    if (!rd.valid || rd.path.isEmpty() || rd.name.isEmpty() || rd.isDrive) return false;
    FocusSearch(false);
    m_win.SetCaretActive(false);
    SyncCaretBlink();
    if (m_alias.BlinkTimer()) killTimer(m_alias.BlinkTimer());
    m_alias.Open(2, Tr(QStringLiteral("右键菜单.重命名")), QString(), {fileId}, rd.name,
                 XjsBlurBackdrop(CaptureModalBackdrop()), m_win.WidthDip(), m_win.HeightDip());
    /* 与行内重命名一致：默认全选；文件把选区收到最后一个扩展名点之前（保留扩展名），
       目录/无扩展名保持全选。 */
    m_alias.Edit().selStart = 0;
    m_alias.Edit().selEnd = rd.name.size();
    m_alias.Edit().caret = rd.name.size();
    if (!rd.isDir) {
        const int dot = rd.name.lastIndexOf(QLatin1Char('.'));
        if (dot > 0) {
            m_alias.Edit().selEnd = dot;
            m_alias.Edit().caret = dot;
        }
    }
    AliasEnsureCaretVisible();
    m_alias.SetBlinkTimer(startTimer(500));
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImQueryAll);
    ApplyHoverCursorAt(ContentPos(mapFromGlobal(QCursor::pos())));
    update();
    return true;
}

void XjsHostWindow::timerEvent(QTimerEvent* ev) {
    if (ev->timerId() == m_mqTimerId) {
        /* 续滚基准 = 最近一次框选指针点（窗外拖行 mouseMove 仍持续投递并更新 m_mqPt，
           反映真实越界距离；也覆盖只注入事件、系统光标未动的场景） */
        const QPointF pt = m_mqPt;
        if (!ListMarqueeAutoScrollStep(pt, m_mqClock.elapsed())) ListMarqueeScrollStop();
        update();
        return;
    }
    if (ev->timerId() == m_hoverFadeTimerId) {
        if (!m_win.HoverFadeTick()) { killTimer(m_hoverFadeTimerId); m_hoverFadeTimerId = 0; }
        else update();
        return;
    }
    if (ev->timerId() == m_renBlinkTimerId) {
        if (!m_win.RenameActive()) { killTimer(m_renBlinkTimerId); m_renBlinkTimerId = 0; update(); return; }
        m_win.RenameBlinkTick();
        update();
        return;
    }
    if (m_modeDlg.BlinkTimer() && ev->timerId() == m_modeDlg.BlinkTimer()) {
        if (!m_modeDlg.Active()) { killTimer(m_modeDlg.BlinkTimer()); m_modeDlg.SetBlinkTimer(0); return; }
        if (isActiveWindow()) ModeDlgBlinkTick();   /* 失活即停闪（参照 XjsCaretBlink::SetWindowActive） */
        return;
    }
    if (m_alias.BlinkTimer() && ev->timerId() == m_alias.BlinkTimer()) {
        if (!m_alias.Active()) { killTimer(m_alias.BlinkTimer()); m_alias.SetBlinkTimer(0); return; }
        m_alias.Edit().caretOn = !m_alias.Edit().caretOn;
        update();
        return;
    }
    QWidget::timerEvent(ev);
}

/* 组行展开/折叠：行源 = 每组一行 + 展开组的所有成员（负数 ID 是组行，正数是成员）。
   展开态按组号记（组键可能重名）；换结果集在 FinishSearch 清空。 */
void XjsHostWindow::ToggleGroupRow(int row) {
    const int id = m_win.IdAt(row);
    if (id >= 0) return;
    /* 目录树：负数 ID = 节点号，展开态按完整路径记（同级同名目录是不同节点） */
    if (m_dir.Active()) {
        const int ni = -id - 1;
        if (ni < 0 || ni >= m_dir.Tree().Count()) return;
        const QString path = m_dir.Tree().Path(ni);
        const QString key = DirTree::Key(path);
        m_dir.ToggleExpanded(key);
        m_win.SetAggExpandedCount(m_dir.ExpandedCount());
        m_win.ClearCutRows();   /* 展开/折叠换行源：行号集合作废 */
        RebuildDirRows(path);
        return;
    }
    const int gi = -id - 1;
    if (gi < 0 || gi >= m_agg.GroupCount()) return;
    m_agg.ToggleExpanded(gi);
    m_win.SetAggExpandedCount(m_agg.ExpandedCount());
    m_win.ClearCutRows();   /* 组展开/折叠换行源：行号集合作废（参照 XjsAggClearCut） */
    RebuildAggList(gi);
}

void XjsHostWindow::RebuildAggList(int focusGroup) {
    if (!m_agg.HasGroups()) return;
    const int oldScroll = m_win.ScrollTop();
    QVector<int> ids;
    QHash<int, int> members;
    for (int oi = 0; oi < m_agg.Order().size(); ++oi) {
        const int gi = m_agg.Order()[oi];
        if (gi < 0 || gi >= m_agg.GroupCount()) continue;
        ids << -(gi + 1);
        if (!m_agg.IsExpanded(gi)) continue;
        const int n = m_win.Eng().SqlGroupAt(gi).members;
        for (int k = 0; k < n; ++k) {
            const int fid = m_win.Eng().SqlGroupMemberId(gi, k);
            if (fid < 0) break;
            ids << fid;
            members.insert(fid, 0);   /* 平铺聚合树：成员只缩进一档，深度恒 0 */
        }
    }
    QSet<int> openIds;
    openIds.reserve(m_agg.ExpandedCount());
    for (const int gi : m_agg.Expanded()) openIds.insert(-(gi + 1));
    m_win.Eng().SetTreeOpen(openIds);
    m_win.SetAggExpandedGroups(m_agg.Expanded());
    m_win.Eng().SetTreeMembers(members);
    /* rows 已由引擎与 m_agg 共享同一份，无需再次整表拷贝 */
    /* 展开/折叠/组排序让成员行整体位移：选中/主选中/焦点由 SetResults 按文件ID重映射，
       幸存成员行的多选不丢（参照 XjsAggRebuildPreservingSelection）；锚点同一口径 */
    const int anchorFileId = m_sel.AnchorId() >= 0 ? m_sel.AnchorId() : m_win.IdAt(m_sel.Anchor());
    m_win.SetResults(ids);
    m_win.SetTotalCount(m_agg.GroupCount());
    int focusRow = -1;
    if (focusGroup >= 0 && focusGroup < m_agg.GroupCount()) {
        const int gid = -(focusGroup + 1);
        for (int i = 0; i < ids.size(); ++i)
            if (ids[i] == gid) { focusRow = i; break; }
    }
    /* 组行不是文件：参考现有版聚合态只允许成员行进选中集，组行只保留焦点行号；
       展开/折叠不碰已有的成员行选中集 */
    if (focusRow >= 0) {
        m_win.SetFocusRow(focusRow);
        SetSelAnchor(focusRow);
    } else {
        m_sel.RemapAnchor(anchorFileId, m_win.RowOfFileId(anchorFileId), true);
    }
    /* 展开/折叠会让下方行整体位移，但组行本身的行号不变：恢复旧滚动量即可。
       SetResults 可能把滚动重置到 0，必须在它之后恢复；折叠让总行数变小时
       SetScroll 会自行夹取（与参照 XjsSqlAggToggleRow 尾段 XjsClampScroll 同口径）。
       不要再 EnsureRowVisible/把组行贴底：那会把整片列表带走。 */
    m_win.SetScroll(oldScroll);
    m_win.SetAggExpandedCount(m_agg.ExpandedCount());
    RefreshStatus();
    update();
}



/* ---------------- 目录树（按路径分组） ---------------- */

/* 本轮分组维度是不是「完整路径」。两条来路都要认：
   ① 链上 @分组 胶囊的说法（路径 / 完整路径 / 绝对路径 / 全路径）；
   ② 手写 @SQL: … GROUP BY ParentPath —— 没有分组胶囊，看投影第 0 列的字段名。
   父文件夹（ParentName）只给目录名、不含层级，不能当树。 */
bool XjsHostWindow::IsPathGroupSpec(const QString& spec) const {
    QString head = spec;
    const int comma = head.indexOf(QLatin1Char(','));
    if (comma >= 0) head = head.left(comma);   /* 逗号段 = 前N组/按份数/按总大小 */
    head = head.trimmed();
    static const char* const kWords[] = {"路径", "完整路径", "绝对路径", "全路径"};
    for (const char* w : kWords)
        if (head == QString::fromUtf8(w)) return true;
    return head.compare(QStringLiteral("ParentPath"), Qt::CaseInsensitive) == 0;
}

bool XjsHostWindow::IsPathGrouping(const QString& spec) const {
    if (IsPathGroupSpec(spec)) return true;
    QString field = m_win.Eng().SqlFieldName(0);
    field.remove(QLatin1Char(' ')).remove(QLatin1Char('\t'));
    field.remove(QLatin1Char('"')).remove(QLatin1Char('`'));
    return field.compare(QStringLiteral("ParentPath"), Qt::CaseInsensitive) == 0;
}

/* 按当前展开态把可见行排出来：节点行（负数 ID）+ 已展开节点下面的成员行。
   节点行在 m_agg.Rows() 里的下标 = 节点号，所以负数 ID 与 Engine::Row 的取值口径一致。 */
void XjsHostWindow::CollectDirRows(QVector<int>* ids, QHash<int, int>* members) {
    ids->clear();
    members->clear();
    if (!m_dir.Active() || m_dir.Tree().Empty()) return;
    const bool bySize = (m_dir.SortKey() == 2);
    const bool byTime = (m_dir.SortKey() == 3);
    struct MemKey { int fid; QString name; qlonglong v; };
    auto emitRow = [&](auto&& self, int ni) -> void {
        const DirNode& n = m_dir.Tree().At(ni);
        ids->push_back(-(ni + 1));
        if (!m_dir.IsExpanded(DirTree::Key(m_dir.Tree().Path(ni)))) return;
        /* 首屏建树只排了根；某一层真正要展开时才排它的直接子节点。 */
        m_dir.Tree().SortChildrenOf(ni, m_dir.SortKey(), m_dir.SortAsc());
        for (int c = m_dir.Tree().FirstChild(ni); c >= 0; c = m_dir.Tree().NextSibling(c))
            self(self, c);   /* 先子目录后本目录文件（资源管理器同序） */
        /* 本目录的成员行：组内成员 = 直属子项（文件 + 子目录）。已经是树节点的子目录上面的
           for 循环已经出过一行，这里不能再出第二遍（否则同一目录一行带 ▸、一行不带）。 */
        QSet<QString> childNames;
        const int childCount = m_dir.Tree().ChildCount(ni);
        childNames.reserve(childCount);
        for (int c = m_dir.Tree().FirstChild(ni); c >= 0; c = m_dir.Tree().NextSibling(c))
            childNames.insert(DirTree::Key(m_dir.Tree().Name(c)));
        /* 文件行也认同一套排序（名称自然序 / 大小 / 修改时间）：引擎给的是索引顺序，
           和按名称排好的子目录摆在一起会显得乱。统计列对文件没有意义，按名称排。 */
        QVector<MemKey> mk;
        const int memberCount = m_dir.Tree().MemberCount(ni);
        mk.reserve(memberCount);
        for (int k = 0; k < memberCount; ++k) {
            const int fid = m_dir.Tree().MemberId(ni, k);
            if (fid < 0) break;
            const RowInfo rd = m_win.Eng().Row(fid);
            if (!childNames.isEmpty() && rd.isDir && childNames.contains(DirTree::Key(rd.name)))
                continue;   /* 子目录已在节点行里，不重复 */
            mk.push_back({fid, rd.name, bySize ? rd.size : (byTime ? rd.mtime : 0)});
        }
        if (mk.size() > 1) {
            std::stable_sort(mk.begin(), mk.end(), [&](const MemKey& a, const MemKey& b) {
                int cmp = 0;
                if (bySize || byTime) cmp = (a.v < b.v) ? -1 : (a.v > b.v) ? 1 : 0;
                if (cmp == 0) cmp = DirTree::NaturalCompare(a.name, b.name);
                return m_dir.SortAsc() ? cmp < 0 : cmp > 0;
            });
        }
        for (const MemKey& m : mk) {
            ids->push_back(m.fid);
            members->insert(m.fid, n.depth);   /* 成员行缩进到父目录里面一档 */
        }
    };
    for (const int r : m_dir.Tree().Roots()) emitRow(emitRow, r);
}

/* 展开态 → 窗口：图表点片高亮只认「哪几组展开着」，节点行的 ▾/▸ 也只认这个集合。 */
void XjsHostWindow::SyncDirExpandedToWindow() {
    QSet<int> groups;
    QSet<int> openIds;
    openIds.reserve(m_dir.ExpandedCount());
    for (const QString& key : m_dir.Expanded()) {
        const int ni = m_dir.Tree().NodeOfPath(key);
        if (ni < 0) continue;
        openIds.insert(-(ni + 1));
        for (const int g : m_dir.Tree().GroupsOf(ni)) groups.insert(g);
    }
    m_win.Eng().SetTreeOpen(openIds);
    m_win.SetAggExpandedGroups(groups);
    m_win.SetAggExpandedCount(m_dir.ExpandedCount());
}

bool XjsHostWindow::BuildDirTreeByGroupIds() {
    Engine& eng = m_win.Eng();
    const int groups = eng.SqlGroupCount();
    if (groups <= 0) return false;
    auto toMs = [](qlonglong v) -> qlonglong {
        if (v <= 0 || v == 1099511627775LL) return 0;
        if (v > 100000000000LL) return v;
        if (v > 1000000000LL) return (v - 11644473600LL) * 1000LL;
        return v * 1000LL;
    };
    const int batchSize = 8192;
    QVector<xjs_sql_group_batch_row> batch(batchSize);

    /* 一趟同时建树 + 取父组 ID：每批 8192 组只留这批的行数组，不再为 58 万组
       挂 groupIds/parentIds 两份小数组，也不为父组闭包再排序一份副本。
       batchRow.parentKey 已由引擎在建组时并行取好，宿主不再逐组跑 ParentIds。
       重复组键由 AddGroupByIdUtf8 当场拒绝；父组缺失/索引环由 EndGroupBuild 拒绝，
       失败时 SQL 组仍完整，调用方照旧退回完整路径拆段。 */
    DirTree& tree = m_dir.Tree();
    /* 全盘路径树平均每组 8.6 个直属成员：组数上 40 万时直接用 groups*10 作父行号
       上界（AddGroupById 遇到超界会惰性扩一次），省掉首轮 58 万组扫描；小分组仍
       先扫真实最大键，避免为 6 万组白占 20MB。 */
    int maxGroupId = -1;
    if (groups >= 400000) {
        maxGroupId = int(qMin<qlonglong>(qlonglong(groups) * 10, 8LL * 1024 * 1024));
    } else {
        for (int start = 0; start < groups; start += batchSize) {
            const int got = eng.SqlGroupBatch(start, batchSize, batch.data());
            if (got <= 0) {
                tree.Clear();
                return false;
            }
            for (int j = 0; j < got; ++j) {
                const qlonglong key = batch.at(j).key;
                if (key >= 0 && key <= 2147483647LL && int(key) > maxGroupId)
                    maxGroupId = int(key);
            }
            if (got < batchSize) break;
        }
    }
    tree.BeginGroupBuild(groups, maxGroupId);
    /* 成员池按组数估容量：路径分组每组平均 8~9 个直属成员，9 倍足够覆盖全盘树；
       BeginGroupBuild 的 Clear 会清掉成员池，因此预留必须放在它之后。 */
    tree.ReserveMembers(int(qMin<qlonglong>(qlonglong(groups) * 9, 6000000LL)));
    bool 空键组 = false;
    for (int start = 0; start < groups; start += batchSize) {
        const int got = eng.SqlGroupBatch(start, batchSize, batch.data());
        if (got <= 0) {
            tree.Clear();
            return false;
        }
        for (int j = 0; j < got; ++j) {
            const xjs_sql_group_batch_row& row = batch.at(j);
            const int i = start + j;
            const int groupId = (row.key >= 0 && row.key <= 2147483647LL) ? int(row.key) : -1;
            /* 组键整数 = 直接父目录行号；空键是“无父目录”桶，旧路径建树也跳过。 */
            if (groupId < 0) continue;
            if (row.keyText == nullptr || *row.keyText == '\0') {
                空键组 = true;   /* 空键组会被跳过，不能当作可用父节点 */
                continue;
            }
            if (!tree.AddGroupByIdUtf8(groupId, row.parentKey, row.keyText, row.count, row.sum,
                                       toMs(row.max), i)) {
                tree.Clear();
                return false;
            }
            const int node = tree.NodeOfGroup(i);
            if (node >= 0 && row.memberIds != nullptr && row.memberCount > 0)
                tree.AppendMemberRange(node, row.memberIds, row.memberCount);
        }
        if (got < batchSize) break;
    }
    if (空键组) {
        tree.Clear();   /* 空路径组无法还原父链，统一走完整路径兜底 */
        return false;
    }

    /* EndGroupBuild 一次解父链并自底向上上卷；它同时拒绝父组缺失、重复键与索引环。 */
    if (!tree.EndGroupBuild()) return false;
    return true;
}

bool XjsHostWindow::BuildDirTreeRows(QVector<int>* ids) {
    if (!ids) return false;
    Engine& eng = m_win.Eng();
    const int groups = eng.SqlGroupCount();
    if (groups <= 0) return false;
    /* 直接按组号流式喂树：57 万组时不再先拼 paths/counts/sums/mtimes 四条数组
       （一份 QString 数组就是几十 MB，且会抬高建树期的私有内存高水位）。 */
    auto toMs = [](qlonglong v) -> qlonglong {
        if (v <= 0 || v == 1099511627775LL) return 0;
        if (v > 100000000000LL) return v;
        if (v > 1000000000LL) return (v - 11644473600LL) * 1000LL;
        return v * 1000LL;
    };
    DirTree& treeBuild = m_dir.Tree();
    if (!BuildDirTreeByGroupIds()) {
        /* 路径过滤只命中子树、祖先目录不在组里时退回完整路径拆段建树。 */
        treeBuild.BeginBuild(groups);
        treeBuild.ReserveMembers(int(qMin<qlonglong>(qlonglong(groups) * 9, 6000000LL)));
        for (int i = 0; i < groups; ++i) {
            const Engine::SqlGroupInfo g = eng.SqlGroupAt(i);
            QString path = g.keyText;
            if (path.isEmpty() && eng.SqlFieldCount() > 0 && eng.SqlRowCount() > i)
                path = eng.SqlTextValue(0, i);
            /* 无投影路径树把组键退化成叶名；极少数父组闭包不完整时，改用组键整数
               （父目录行号）取数据库完整路径，保证拆段兜底仍能重建整棵树。 */
            if (eng.SqlFieldCount() == 0 && g.key >= 0 &&
                !path.contains(QLatin1Char('/')) && !path.contains(QLatin1Char('\\')))
                path = eng.PathOf(int(g.key));
            if (!treeBuild.AddGroup(path, qMin<qlonglong>(g.count, 2147483647LL),
                                    g.sum, toMs(g.max), i))
                continue;
            /* 组内成员 ID 搬进节点：建树完成后宿主不再需要引擎的 SQL 分组数组，
               全盘 58 万组约 204MB 可以整块释放。引擎按组返回内部只读数组首地址，
               这里一次 memcpy 整段搬进成员池（5M 成员不再逐个跨 DLL 调用）。 */
            const int node = treeBuild.NodeOfGroup(i);
            if (node < 0) continue;
            int memberCount = 0;
            const int* memberIds = eng.SqlGroupMemberIds(i, &memberCount);
            if (memberIds != nullptr && memberCount > 0)
                treeBuild.AppendMemberRange(node, memberIds, memberCount);
        }
        if (!treeBuild.EndBuild()) return false;
        /* 兜底建树也成功：投影列/组键/成员已搬进树，和快路径一样等首帧后再整块归还 SQL 组。 */
    }
    m_dir.SetActive(true);
    /* 树内首排口径：窗口没在这扇窗里点过表头（key = -1）就跟引擎排序走 ——
       URL/MCP 的 sort=、档案默认排序在重搜后仍然成立，不会一律被打回名称升序。 */
    if (m_dir.SortKey() < 0) {
        const QString sf = m_win.Eng().SortField();
        m_dir.SetSortAsc(m_win.Eng().SortAsc());
        if (sf == QStringLiteral("文件大小")) m_dir.SetSortKey(2);
        else if (sf == QStringLiteral("修改时间")) m_dir.SetSortKey(3);
        else if (sf == QStringLiteral("文件名")) m_dir.SetSortKey(0);
        else { m_dir.SetSortKey(0); m_dir.SetSortAsc(true); }
    }
    m_dir.Tree().SortRoots(m_dir.SortKey(), m_dir.SortAsc());
    m_win.SetSortState(DirSortFieldName(), m_dir.SortAsc());
    /* 首屏：命中全落在一个根下（路径过滤、或链上只圈了一块盘）就顺着单链自动展开到第一
       个分叉，省掉一路点进去；命中跨多个盘就全收起 —— 首屏就是"哪个盘有多少"的分布表。 */
    const QVector<int>& roots = m_dir.Tree().Roots();
    if (roots.size() == 1) {
        int n = roots.first();
        while (n >= 0 && n < m_dir.Tree().Count()) {
            m_dir.Expand(DirTree::Key(m_dir.Tree().Path(n)));   /* 展开它：子目录与本层文件都露出来 */
            if (m_dir.Tree().ChildCount(n) != 1 || m_dir.Tree().HasGroups(n)) break;
            n = m_dir.Tree().FirstChild(n);
        }
    }

    qlonglong totalSum = 0;
    for (const int r : roots) totalSum += m_dir.Tree().At(r).sum;
    /* 状态栏计数：N 组与预览面板"共 N 组"同口径（进不了树的桶 = 没有父目录的那几个盘符项） */
    m_dir.SetGroupsTotal(m_win.Eng().SqlGroupCount());
    m_dir.SetMembersTotal(0);
    for (const int r : roots) m_dir.SetMembersTotal(m_dir.MembersTotal() + m_dir.Tree().At(r).count);
    /* 节点行不再整表物化：引擎按节点号现生成（负数 ID = 节点号），
       聚合视图只保留组号/顺序/展开态；57 万组时不再多挂一份 RowInfo 表。 */
    DirTree* tree = &m_dir.Tree();
    const int nodeCount = tree->Count();
    m_win.Eng().SetGroupRowProvider(
        [this, tree, totalSum](int i) -> RowInfo {
            if (i < 0 || i >= tree->Count()) return RowInfo();
            const DirNode& n = tree->At(i);
            RowInfo r;
            r.fileId = -(i + 1);
            r.valid = true;
            r.isDir = true;
            r.name = tree->Name(i);              /* 名称列只放本层段名，层级靠缩进 */
            r.folder = tree->Path(i);            /* 文件夹列给完整目录（详情档第二行走这一列） */
            r.childCount = int(qMin<qlonglong>(n.count, 2147483647LL));
            r.size = n.sum;
            r.mtime = n.mtime;            /* 子树最新修改时间：按「修改时间」排时列里有数可对 */
            r.treeKind = 1;
            r.treeDepth = n.depth;
            /* 与平铺组行同口径：份数只写「统计结果」列，别名列留空（不重复摆一份）。 */
            r.alias.clear();
            r.hasAlias = false;
            r.luaStats = Fmt(Tr(QStringLiteral("状态栏.共N项")), {WanText(n.count)});
            r.aggShare = (totalSum > 0 && n.sum > 0) ? double(n.sum) / double(totalSum) : 0;
            return r;
        },
        nodeCount);
    m_agg.ClearRows();
    SyncDirExpandedToWindow();
    CollectDirRows(ids, &m_dir.Members());
    m_win.Eng().SetTreeMembers(m_dir.Members());
    QueueSqlRelease(groups);
    return true;
}

void XjsHostWindow::QueueSqlRelease(int groups) {
    if (groups <= 0) return;
    m_sqlReleasePending = true;
    m_sqlReleaseSerial = m_searchSerial;
    m_sqlReleaseGroups = groups;
    /* 窗不可见/首帧迟迟不来时的兜底：最多再挂 250ms，不把 204MB 分组数组无限期留着。 */
    const quint64 serial = m_searchSerial;
    QTimer::singleShot(250, this, [this, serial]() {
        if (m_sqlReleasePending && m_sqlReleaseSerial == serial && m_searchSerial == serial)
            FlushSqlRelease();
    });
}

void XjsHostWindow::FlushSqlRelease() {
    /* 图表必须先算完再放分组：放完 SqlGroupBatch 就取不到组名/统计了。 */
    if (m_aggChartPending) {
        m_aggChartPending = false;
        m_win.Eng().BuildAggChart(false);
        update();
    }
    if (!m_sqlReleasePending) return;
    m_sqlReleasePending = false;
    if (m_sqlReleaseSerial != m_searchSerial) return;  /* 旧查询已被新查询换代 */
    Engine& eng = m_win.Eng();
    const int groups = m_sqlReleaseGroups;
    m_sqlReleaseGroups = 0;
    eng.ReleaseSQLFieldValues();
    eng.ReleaseSQLGroups(groups);
}

/* 展开/折叠/重排后的行源重建：焦点落回被点的那一行，滚动量不动（同 RebuildAggList 口径）。 */
void XjsHostWindow::RebuildDirRows(const QString& focusPath) {
    if (!m_dir.Active()) return;
    const int oldScroll = m_win.ScrollTop();
    QVector<int> ids;
    CollectDirRows(&ids, &m_dir.Members());
    m_win.Eng().SetTreeMembers(m_dir.Members());
    SyncDirExpandedToWindow();
    /* 展开/折叠让成员行整体位移：选中/主选中/焦点由 SetResults 按文件 ID 重映射 */
    const int anchorFileId = m_sel.AnchorId() >= 0 ? m_sel.AnchorId() : m_win.IdAt(m_sel.Anchor());
    m_win.SetResults(ids);
    int focusRow = -1;
    if (!focusPath.isEmpty()) {
        const int ni = m_dir.Tree().NodeOfPath(focusPath);
        if (ni >= 0) {
            const int nid = -(ni + 1);
            for (int i = 0; i < ids.size(); ++i)
                if (ids[i] == nid) { focusRow = i; break; }
        }
    }
    if (focusRow >= 0) {
        m_win.SetFocusRow(focusRow);   /* 节点行不是文件：只保留焦点行号（同平铺组行） */
        SetSelAnchor(focusRow);
    } else {
        m_sel.RemapAnchor(anchorFileId, m_win.RowOfFileId(anchorFileId), true);
    }
    m_win.SetScroll(oldScroll);
    RefreshStatus();
    update();
}

/* 树排序键 → 表头字段名（列定义里的 sortField 字符串，表头靠它画箭头）。 */
QString XjsHostWindow::DirSortFieldName() const {
    switch (m_dir.SortKey()) {
    case 1: return QStringLiteral("统计结果");
    case 2: return QStringLiteral("文件大小");
    case 3: return QStringLiteral("修改时间");
    default: return QStringLiteral("文件名");
    }
}

/* 树内排序唯一入口：设键 → 同级重排（不重跑 SQL）→ 表头箭头 → 焦点落回原节点。 */
void XjsHostWindow::ApplyDirSort(int key, bool asc) {
    if (!m_dir.Active()) return;
    /* 焦点节点先记路径：重排后行号全变，靠节点路径找回同一行 */
    QString focusPath;
    const int fid = m_win.IdAt(m_win.FocusRow());
    if (fid < 0) {
        const int ni = -fid - 1;
        if (ni >= 0 && ni < m_dir.Tree().Count()) focusPath = m_dir.Tree().Path(ni);
    }
    m_dir.SetSortKey(key);
    m_dir.SetSortAsc(asc);
    m_dir.Tree().SortChildren(key, asc);
    m_win.SetSortState(DirSortFieldName(), asc);
    RebuildDirRows(focusPath);   /* 内部自己保滚动与选中 */
}

/* URL / MCP（sort_view）的 sort=：不给新搜索、只改排序时调用（引擎 SetSortField 已原地重排当前结果）。
   目录树 = 树已建好就立刻重排本层兄弟（还没建树只记引擎排序，建树时接手）；
   平铺列表 = 同步表头排序态，并按文件ID把宿主选中/焦点/锚点/滚动归位（同评分落库那条路）。 */
void XjsHostWindow::ApplyUrlSortField(const QString& field, bool asc) {
    if (m_dir.Active()) {
        int key = -1;
        if (field == QStringLiteral("文件名")) key = 0;
        else if (field == QStringLiteral("统计结果")) key = 1;
        else if (field == QStringLiteral("文件大小")) key = 2;
        else if (field == QStringLiteral("修改时间")) key = 3;
        if (key >= 0) ApplyDirSort(key, asc);
        return;
    }
    RefreshSortState();
    RefreshAfterSync();
}


/* ---------------- 鼠标 ---------------- */

Qt::Edges XjsHostWindow::EdgesOf(Zone z) const {
    switch (z) {
    case Zone::Left:        return Qt::LeftEdge;
    case Zone::Right:       return Qt::RightEdge;
    case Zone::Top:         return Qt::TopEdge;
    case Zone::Bottom:      return Qt::BottomEdge;
    case Zone::TopLeft:     return Qt::LeftEdge | Qt::TopEdge;
    case Zone::TopRight:    return Qt::RightEdge | Qt::TopEdge;
    case Zone::BottomLeft:  return Qt::LeftEdge | Qt::BottomEdge;
    case Zone::BottomRight: return Qt::RightEdge | Qt::BottomEdge;
    default:                return {};
    }
}

/* 只判四边/四角热区；标题栏与客户区交给 XjsSearchWindow::HitTest（控件区不能当拖动区） */
XjsHostWindow::Zone XjsHostWindow::EdgeZoneAt(const QPointF& posDip) const {
    /* 最大化/贴靠态没有可缩放边缘：顶边鼠标必须落到标题栏拖动，而不是 resize
       （Windows 标准行为；对齐现有版靠系统标题栏的语义） */
    if (xjs::WindowZoomed(const_cast<XjsHostWindow*>(this))) return Zone::None;
    const qreal w = m_win.WidthDip();
    const qreal h = m_win.HeightDip();
    const qreal e = dims::kResizeEdge;

    const bool left = posDip.x() < e;
    const bool right = posDip.x() >= w - e;
    const bool top = posDip.y() < e;
    const bool bottom = posDip.y() >= h - e;

    if (top && left) return Zone::TopLeft;
    if (top && right) return Zone::TopRight;
    if (bottom && left) return Zone::BottomLeft;
    if (bottom && right) return Zone::BottomRight;
    if (left) return Zone::Left;
    if (right) return Zone::Right;
    if (top) return Zone::Top;
    if (bottom) return Zone::Bottom;
    return Zone::None;
}

void XjsHostWindow::ApplyCursorFor(Zone z) {
    switch (z) {
    case Zone::Left:
    case Zone::Right:       setCursor(Qt::SizeHorCursor); break;
    case Zone::Top:
    case Zone::Bottom:      setCursor(Qt::SizeVerCursor); break;
    case Zone::TopLeft:
    case Zone::BottomRight: setCursor(Qt::SizeFDiagCursor); break;
    case Zone::TopRight:
    case Zone::BottomLeft:  setCursor(Qt::SizeBDiagCursor); break;
    case Zone::Caption:
    case Zone::Client:      setCursor(Qt::ArrowCursor); break;
    default:                unsetCursor(); break;
    }
}

void XjsHostWindow::ApplyHoverCursorAt(const QPointF& posDip) {
    /* 属性窗模态：按钮/路径条/滚动条 = 手型，其余箭头 */
    if (m_props.Active()) {
        setCursor(m_props.HandAt(posDip) ? Qt::PointingHandCursor : Qt::ArrowCursor);
        return;
    }
    /* 模式对话框模态：字段 = I-beam，段/按钮 = 手型，其余箭头 */
    if (m_modeDlg.Active()) {
        if (ModeDlgFieldAt(posDip) >= 0) {
            setCursor(Qt::IBeamCursor);
        } else {
            bool hand = m_modeDlg.Ok().contains(posDip) || m_modeDlg.Cancel().contains(posDip) ||
                        (m_modeDlg.Editing() && m_modeDlg.Del().contains(posDip));
            for (int i = 0; !hand && i < 5; ++i) hand = m_modeDlg.TypeRect(i).contains(posDip);
            for (int i = 0; !hand && i < 2; ++i) hand = m_modeDlg.ScopeRect(i).contains(posDip);
            setCursor(hand ? Qt::PointingHandCursor : Qt::ArrowCursor);
        }
        return;
    }
    /* 别名卡是模态：输入框 = I-beam，按钮 = 手型，其余箭头 */
    if (m_alias.Active()) {
        if (m_alias.Input().contains(posDip)) setCursor(Qt::IBeamCursor);
        else if (m_alias.Ok().contains(posDip) || m_alias.Cancel().contains(posDip))
            setCursor(Qt::PointingHandCursor);
        else
            setCursor(Qt::ArrowCursor);
        return;
    }
    const Layout& L = m_win.CurrentLayout();
    /* 预览分隔条：命中带与绘制/拖动同源，悬停即给横向调整光标 */
    if (m_win.PreviewVisible() && m_win.PreviewResizerHit(posDip)) {
        setCursor(Qt::SizeHorCursor);
        return;
    }
    /* 搜索框路径面包屑：段与「...」可点给手型，其余空白给普通箭头 (不给工字, 点空白仍可聚焦编辑) */
    {
        const int bcHit = m_win.PathBarHitAt(posDip);
        if (bcHit != -3) {
            setCursor((bcHit >= 0 || bcHit == -2) ? Qt::PointingHandCursor : Qt::ArrowCursor);
            return;
        }
    }
    /* 分类栏：横条/按钮/箭头都是可点区，统一手型；空白处保持箭头 */
    if (L.filterBar.height() > 0 && L.filterBar.contains(posDip)) {
        bool hand = L.filterScrollable &&
            L.filterScrollTrack.adjusted(0, -dims::kScrollHitTol, 0, dims::kScrollHitTol).contains(posDip);
        for (int i = 0; !hand && i < L.filterChips.size(); ++i) {
            const FilterChip& chip = L.filterChips[i];
            hand = chip.rect.contains(posDip) || (chip.hasArrow && chip.arrowRect.contains(posDip));
        }
        setCursor(hand ? Qt::PointingHandCursor : Qt::ArrowCursor);
        return;
    }
    /* 侧栏右缘：与预览分隔条同一套命中带，悬停即给横向调整光标 */
    if (m_win.SidebarResizerHit(posDip)) {
        setCursor(Qt::SizeHorCursor);
        return;
    }
    /* 侧栏：✕/空态按钮 = 手型，分组标题 = 换序的十字光标，项保持箭头（与参照一致） */
    if (L.side.contains(posDip)) {
        if (m_win.SidebarCloseHit(posDip) || m_win.SidebarCtaHit(posDip))
            setCursor(Qt::PointingHandCursor);
        else if (m_win.PluginSidebarHeadAt(posDip) >= 0)
            setCursor(Qt::SizeAllCursor);
        else
            setCursor(Qt::ArrowCursor);
        return;
    }
    /* 表头调宽手柄优先：它与列表头同区，不能被 I-beam/箭头盖掉 */
    if (m_win.ColumnHover() >= 0 && L.listHead.contains(posDip)) {
        setCursor(Qt::SizeHorCursor);
        return;
    }
    /* 胶囊条横向滚动条：细条本身不换 I-beam，保持箭头（拖动靠按下跟踪）。 */
    if (m_win.Tags().ScrollHoverAt(posDip)) {
        setCursor(Qt::ArrowCursor);
        return;
    }
    /* 文本光标判定与参照 XjsAnyEditBoxHit 同口径：
       搜索框只认文本输入区；未聚焦时按住 = 拖窗（悬停仍是箭头），但设置里关掉
       拖窗后按住就是聚焦输入，悬停应提前给 I-beam。行内重命名只认自己的编辑框。 */
    const bool searchEditable =
        m_win.SearchFocused() || !m_win.Cfg().searchDragWindow;
    if ((m_win.RenameActive() && m_win.RenameRect().contains(posDip))
        || (searchEditable && L.editRect.contains(posDip))) {
        setCursor(Qt::IBeamCursor);
        return;
    }
    const Zone ez = EdgeZoneAt(posDip);
    ApplyCursorFor(ez == Zone::None ? Zone::Client : ez);
}

bool XjsHostWindow::ScrollbarPress(const QPointF& pt) {
    /* 预览分隔条优先于列表滚动条：分隔条命中带向左外扩后会压住纵轨右缘，
       若先走滚动条会把“左侧拖动”吞成翻页。HitTest 已把这条判为 PreviewResizer。 */
    if (m_win.PreviewVisible() && m_win.PreviewResizerHit(pt)) return false;
    StopScrollbarTrack();

    /* 横向先判、纵向后判：横轨带上下 kScrollHitTol 外扩，纵轨不外扩。 */
    XjsSearchWindow::ScrollGeom hg;
    XjsSearchWindow::ScrollGeom vg;
    const bool hVisible = m_win.HScrollGeom(&hg);
    const bool vVisible = m_win.VScrollGeom(&vg);
    ListScrollbarGesture::PressInput in;
    in.pt = pt;
    in.hTrackHit = hVisible
        && hg.track.adjusted(0, -dims::kScrollHitTol, 0, dims::kScrollHitTol).contains(pt);
    in.hThumbHit = hVisible && hg.thumb.contains(pt);
    if (in.hThumbHit) in.hGrabX = pt.x() - hg.thumb.left();
    if (hVisible) in.hDir = pt.x() < hg.thumb.center().x() ? -1 : 1;
    in.vTrackHit = vVisible && vg.track.contains(pt);
    in.vThumbHit = vVisible && vg.thumb.contains(pt);
    if (in.vThumbHit) in.vGrabY = pt.y() - vg.thumb.top();
    if (vVisible) in.vDir = pt.y() < vg.thumb.center().y() ? -1 : 1;

    const ListScrollbarGesture::PressAction act = m_scrollbar.Press(in);
    switch (act) {
    case ListScrollbarGesture::PressAction::DragH:
    case ListScrollbarGesture::PressAction::DragV:
        break;
    case ListScrollbarGesture::PressAction::TrackH:
        m_win.ScrollHBy(in.hDir * m_win.CurrentLayout().list.width());
        m_sbTrack.start(400);
        break;
    case ListScrollbarGesture::PressAction::TrackV:
        m_win.ScrollBy(in.vDir * int(m_win.ListViewHeight() + 0.5));
        m_sbTrack.start(400);
        break;
    default:
        return false;
    }
    m_win.SetScrollbarHover(act == ListScrollbarGesture::PressAction::DragH
        || act == ListScrollbarGesture::PressAction::TrackH ? 2 : 1);
    m_win.SetScrollbarDragging(m_scrollbar.DragH(), m_scrollbar.DragV());
    update();
    return true;
}

bool XjsHostWindow::ScrollbarMove(const QPointF& pt) {
    if (m_scrollbar.DragH()) {
        XjsSearchWindow::ScrollGeom hg;
        if (m_win.HScrollGeom(&hg)) {
            const qreal denom = hg.track.width() - hg.thumb.width();
            if (denom > 0)
                m_win.SetHScroll((pt.x() - m_scrollbar.GrabX() - hg.track.left()) / denom * hg.maxScroll);
            update();
        }
        return true;
    }
    if (m_scrollbar.DragV()) {
        XjsSearchWindow::ScrollGeom vg;
        if (m_win.VScrollGeom(&vg)) {
            const qreal denom = vg.track.height() - vg.thumb.height();
            if (denom > 0)
                m_win.SetScroll(qRound((pt.y() - m_scrollbar.GrabY() - vg.track.top()) / denom * vg.maxScroll));
            update();
        }
        return true;
    }
    return false;
}

/* 轨道按住连发：首拍在按下时已翻一屏，这里只处理 400ms 后的续翻。
   鼠标已松开 / thumb 行进到指针下方 / 已到尽头都立即停。 */
void XjsHostWindow::ScrollbarTrackTick() {
    if (!m_scrollbar.TrackActive()) { m_sbTrack.stop(); return; }
    if (!(QGuiApplication::mouseButtons() & Qt::LeftButton)) {
        StopScrollbarTrack();
        return;
    }
    if (m_scrollbar.TrackAxis() == ListScrollbarGesture::Axis::Horizontal) {
        XjsSearchWindow::ScrollGeom hg;
        if (!m_win.HScrollGeom(&hg) || hg.thumb.contains(m_scrollbar.TrackPt())) {
            StopScrollbarTrack();
            return;
        }
        m_win.ScrollHBy(m_scrollbar.TrackDir() * m_win.CurrentLayout().list.width());
    } else {
        XjsSearchWindow::ScrollGeom vg;
        if (!m_win.VScrollGeom(&vg) || vg.thumb.contains(m_scrollbar.TrackPt())) {
            StopScrollbarTrack();
            return;
        }
        m_win.ScrollBy(m_scrollbar.TrackDir() * int(m_win.ListViewHeight() + 0.5));
    }
    update();
    m_sbTrack.start(150);
}

void XjsHostWindow::StopScrollbarTrack() {
    if (!m_scrollbar.TrackActive() && !m_sbTrack.isActive()) return;
    m_scrollbar.StopTrack();
    m_sbTrack.stop();
}

/* 预览条轨道按住连发：首拍在按下时已翻一屏，这里处理 400ms 后的续翻。
   鼠标已松开 / thumb 行进到按下点下方 / 已到尽头都立即停；与列表条互不共用状态。 */
void XjsHostWindow::PreviewScrollbarTrackTick() {
    if (!m_pvTrack.Active()) { m_pvSbTrack.stop(); return; }
    if (!m_pvTrack.Held() || m_win.PreviewScrollbarKey() != m_pvTrack.Key()) {
        StopPreviewScrollbarTrack();
        return;
    }
    if (!m_win.PreviewScrollbarPageFromTrack(m_pvTrack.Dir(), m_pvTrack.Pt())) {
        StopPreviewScrollbarTrack();
        return;
    }
    update();
    m_pvSbTrack.start(150);
}

void XjsHostWindow::StopPreviewScrollbarTrack() {
    if (!m_pvTrack.Active() && !m_pvSbTrack.isActive()) return;
    m_pvTrack.Stop();
    m_pvSbTrack.stop();
}

void XjsHostWindow::ScrollbarRelease() {
    StopScrollbarTrack();
    if (!m_scrollbar.Release()) return;
    m_win.SetScrollbarDragging(false, false);
    update();
}

bool XjsHostWindow::FilterScrollPress(const QPointF& pt) {
    XjsSearchWindow::ScrollGeom g;
    if (!m_win.FilterScrollGeom(&g)) return false;
    if (!g.track.adjusted(0, -dims::kScrollHitTol, 0, dims::kScrollHitTol).contains(pt)) return false;
    if (g.thumb.contains(pt)) {
        m_filterScroll.Begin(pt.x() - g.thumb.left());
        m_win.SetFilterScrollDragging(true);
    } else {
        const int dir = pt.x() < g.thumb.center().x() ? -1 : 1;
        m_win.ScrollFilterBy(dir * m_win.CurrentLayout().filterBar.width() * 0.8);
    }
    update();
    return true;
}

bool XjsHostWindow::FilterScrollMove(const QPointF& pt) {
    if (!m_filterScroll.Active()) return false;
    XjsSearchWindow::ScrollGeom g;
    if (m_win.FilterScrollGeom(&g)) {
        const qreal denom = g.track.width() - g.thumb.width();
        if (denom > 0)
            m_win.SetFilterScroll((pt.x() - m_filterScroll.GrabX() - g.track.left()) / denom * g.maxScroll);
        update();
    }
    return true;
}

void XjsHostWindow::FilterScrollRelease() {
    if (!m_filterScroll.End()) return;
    m_win.SetFilterScrollDragging(false);
    update();
}

/* 这些拖动与待定全靠“松开”结账，而松开可能收不到（失焦 / 弹层抢走 / 窗口自己收起）。
   挂着不收口的后果：滚动条与分隔条继续跟手、框选自动滚表空转整窗重绘、
   行待定在下一次松开时误选旧行、组行折叠被上一轮的待定吞掉、标题栏按钮误触发。
   只在“左键已不在按下状态”时调用；没有任何挂起态时各分支早退，不产生重绘。 */
void XjsHostWindow::CancelDeadGestures() {
    bool changed = false;
    if (m_pathBarPressed != -99) { m_pathBarPressed = -99; changed = true; }

    /* 列表纵横滚动条：拖动 + 轨道连发 */
    if (m_scrollbar.Active() || m_sbTrack.isActive()) { ScrollbarRelease(); changed = true; }
    /* 分类栏横向滚动条 / 胶囊条滚动 */
    if (m_filterScroll.Active()) { FilterScrollRelease(); changed = true; }
    if (m_win.Tags().ScrollDragging()) { m_win.Tags().ScrollRelease(); changed = true; }
    /* 预览滚动条：拖动 + 轨道连发 */
    if (m_win.PreviewScrollbarDragging()) { m_win.PreviewScrollbarRelease(); changed = true; }
    StopPreviewScrollbarTrack();
    /* 侧栏滚动条 thumb */
    if (m_win.SidebarThumbDragging() && m_win.SidebarThumbRelease()) changed = true;
    /* 侧栏 / 预览分隔条：预览那条按下时抓了鼠标，要自己放掉；
       宽度在拖动中已经改过，照松开口径落盘，别让屏幕上的宽度下次启动丢掉 */
    if (m_splitter.Active()) {
        const bool preview = m_splitter.Preview();
        m_splitter.End();
        m_win.SetSidebarDragging(false);
        m_win.SetPreviewDragging(false);
        if (preview) releaseMouse();
        PersistConfig();
        changed = true;
    }

    /* 列表行手势 + 点击候选：框选还在就一并收掉橡皮筋；自动滚表无条件停（40ms 一拍） */
    const bool marqueeOn = m_listGesture.MarqueeOn();
    m_listGesture.Cancel();
    m_listClick.Cancel();
    ListMarqueeScrollStop();
    if (marqueeOn) {
        m_win.SetMarqueeRect(QRectF(), false);
        changed = true;
    }

    /* 标题栏按下态 / 搜索框按下待定 / 插件面板按下 / 胶囊按下：都会在下一次松开时误结账 */
    if (m_pressed != HitKind::None) { m_pressed = HitKind::None; changed = true; }
    if (m_win.SetPressedHit(HitKind::None)) changed = true;
    if (m_previewPressed) { m_previewPressed = false; m_previewPressButton = 0; }
    m_searchDragPending = false;
    m_pluginPanelPressed = false;
    if (m_tagPress.Tag() >= 0) { m_tagPress.Clear(); changed = true; }
    /* 灯箱平移拖动 / 工具条按下：不收口会图面跟手，工具条命令还会被旧拖动吞成"点击关闭" */
    if (m_lb.CancelGesture()) changed = true;

    if (changed) update();
}

static int TagBoundaryAt(const XjsSearchWindow& win, const Layout& L,
                         const QPointF& pt, bool includeUnder);

void XjsHostWindow::mousePressEvent(QMouseEvent* ev) {
    bool editClosedAtPress = false;   /* 点编辑中胶囊外收口：尾区拖动锚定链尾，不按旧边界 */
    if (m_win.GuideActive()) {
        if (ev->button() == Qt::LeftButton) m_win.GuideMousePress(ContentPos(ev->position()));
        update();            /* 按下态要即时可见 */
        ev->accept();
        return;
    }
    if (m_props.Active()) {
        if (ev->button() == Qt::LeftButton) PropertiesPress(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_modeDlg.Active()) {
        if (ev->button() == Qt::LeftButton) ModeDlgPress(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_alias.Active()) {
        if (ev->button() == Qt::LeftButton)
            AliasAskPress(ContentPos(ev->position()),
                          (ev->modifiers() & Qt::ShiftModifier) != 0);
        ev->accept();
        return;
    }
    if (m_confirm.Active()) {
        if (ev->button() == Qt::LeftButton) ConfirmAskPress(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_del.Active()) {
        DeleteAskPress(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_lb.Active()) { LightboxMousePress(ContentPos(ev->position())); ev->accept(); return; }
    /* 浮层只覆盖面板本身；本窗收到的按下 = 面板外，先收浮层 */
    if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
    /* Toast 卡片栈盖在面板/列表之上且吃左键（防穿透）；点它之前同口径收口编辑并让渡键盘 */
    if (ev->button() == Qt::LeftButton && ToastPressWidget(ev->position())) {
        setCursor(Qt::ArrowCursor);
        ev->accept();
        return;
    }
    /* list.paint: 整块图表视图把列表区指针事件交给插件；普通列表行旁路通知 (不消费宿主行为) */
    {
        const QPointF cp = ContentPos(ev->position());
        const QRectF lr = m_win.CurrentLayout().list;
        const bool inside = lr.contains(cp);
        if (ChartListActive()) {
            if (inside) {
                if (ev->button() == Qt::LeftButton && ChartScrollbarPress(cp)) {
                    ev->accept();
                    return;
                }
                const int btn = ev->button() == Qt::RightButton ? XJS_LIST_BUTTON_RIGHT
                              : ev->button() == Qt::MiddleButton ? XJS_LIST_BUTTON_MIDDLE
                                                                 : XJS_LIST_BUTTON_LEFT;
                /* 自绘页指针事件坐标: 视口点 (+ 滚动偏移, 仅传统内容坐标整页; 视口虚拟长页保持本地坐标) */
                const QPointF cpt = ChartBlockPoint(cp, lr);
                SendListInput(btn == XJS_LIST_BUTTON_RIGHT ? XJS_LIST_INPUT_RIGHT_DOWN : XJS_LIST_INPUT_DOWN,
                              XJS_PAINT_SCOPE_BLOCK, -1, -1, cpt, btn, 0, ev->modifiers());
                m_listPressedInList = true;
                m_listPressButton = btn;
                m_listPressRowMode = false;
                ev->accept();
                return;
            }
        } else if (inside && PluginHost::Instance().HasListInput()) {
            const int hr = m_win.RowAtPoint(cp);
            if (hr >= 0) {
                const QRectF rr = m_win.RowRectForIndex(hr);
                const int fid = m_win.RowFileIdAt(hr);
                const int btn = ev->button() == Qt::RightButton ? XJS_LIST_BUTTON_RIGHT : XJS_LIST_BUTTON_LEFT;
                SendListInput(btn == XJS_LIST_BUTTON_RIGHT ? XJS_LIST_INPUT_RIGHT_DOWN : XJS_LIST_INPUT_DOWN,
                              XJS_PAINT_SCOPE_ROW, hr, fid, cp - rr.topLeft(), btn, 0, ev->modifiers());
                m_listPressedInList = true;
                m_listPressButton = btn;
                m_listPressRowMode = true;
                m_listPressRow = hr;
            }
        }
    }
    {
        int px = 0, py = 0;
        const QPointF pp = ContentPos(ev->position());
        if (!m_win.PreviewResizerHit(pp) && PluginPanelPoint(pp, &px, &py)) {
            const int type = ev->button() == Qt::RightButton ? XJS_PANEL_RDOWN
                           : ev->button() == Qt::LeftButton ? XJS_PANEL_LDOWN : -1;
            if (type > 0) {
                if (type == XJS_PANEL_LDOWN) {
                    /* 左键点面板前先收口行内重命名/胶囊编辑（旧口径：点编辑框外任意处 = 提交，
                       不能因为面板分支提前 return 把编辑态留到面板输入之后）。 */
                    if (m_win.RenameActive()) {
                        if (!m_win.RenameFinish(true)) { ev->accept(); return; }
                        update();
                    }
                    if (m_win.IsEditingTag()) {
                        CommitTagEdit(false);
                        update();
                    }
                    if (m_win.SearchFocused()) {
                        FocusSearch(false);
                        FlushHistory();
                    }
                }
                m_pluginPanelPressed = true;
                PluginHost::Instance().PanelEvent(PluginToken(), type, px, py);
            }
            ev->accept();
            return;
        }
        if (m_win.PluginPanelActive()) PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_KEY_BLUR, 0, 0);
    }
    if (ev->button() == Qt::LeftButton) {
        const Layout& L = m_win.CurrentLayout();
        const QPointF p = ContentPos(ev->position());
        /* 命中以本帧实际画出的状态栏为准：设置/URL 只改 m_in 时 Cfg().showStatus 可能还没同步，
           用配置副本判断会出现“状态栏画着、插件槽点不动”。 */
        if (m_win.ShowStatusbar() && L.statusbar.contains(p)) {
            QString pluginId, cmd;
            if (StatusbarPluginAt(L, p, &pluginId, &cmd)) {
                if (m_win.IsEditingTag()) {
                    CommitTagEdit(false, false);   /* 插件命令前收口；值没改则不重搜 */
                }
                PluginHost::Instance().SidebarCommand(pluginId, cmd, PluginToken());
                update();
                ev->accept();
                return;
            }
        }
    }
    if (ev->button() == Qt::MiddleButton) {
        /* 中键 = 搜索此文件夹（参照：面板接管/灯箱/重命名框内/侧栏吞掉；编辑框外先提交重命名；
           命中行已选中则保留多选收集目录，未选中才单选）。 */
        const QPointF mp = ContentPos(ev->position());
        if (m_lb.Active()) { ev->accept(); return; }
        int mpx = 0, mpy = 0;
        if (PluginPanelPoint(mp, &mpx, &mpy)) { ev->accept(); return; }
        if (m_win.RenameActive()) {
            if (m_win.RenameRect().contains(mp)) { ev->accept(); return; }
            if (!m_win.RenameFinish(true)) { ev->accept(); return; }
            update();
        }
        const Layout& ML = m_win.CurrentLayout();
        if (m_win.SidebarResizerHit(mp) || ML.side.contains(mp)) { ev->accept(); return; }
        if (m_win.HitTest(mp) == HitKind::ListArea) {
            const int idx = m_win.RowAtPoint(mp);
            if (idx >= 0) {
                if (!m_win.SelectedRows().contains(idx)) SelectRow(idx, false);
                OnMenuAction(mid::CtxSearchHere);
            }
        }
        ev->accept();
        return;
    }
    if (ev->button() == Qt::BackButton || ev->button() == Qt::ForwardButton) {
        /* 侧键按下先接下，Qt 才会把 release 派回本控件（导航动作仍按参照走抬起） */
        ev->accept();
        return;
    }
    if (ev->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(ev);
        return;
    }
    setFocus(Qt::MouseFocusReason);
    /* 行内重命名编辑态：点编辑框外任意处 = 提交重命名（含标题栏/搜索框/滚动条）。
       参照 main.cpp 的 WM_LBUTTONDOWN 顶部口径——不能只让“点列表区”收尾，
       否则点搜索框后编辑框还在、键盘仍被重命名吃住，形成两个编辑态。
       校验失败留在编辑态并吞这一击，避免半截名字被无意丢弃。 */
    if (m_win.RenameActive()) {
        const QPointF rp = ContentPos(ev->position());
        if (!m_win.RenameRect().contains(rp)) {
            if (!m_win.RenameFinish(true)) { ev->accept(); return; }
            update();
        }
    }
    /* 胶囊就地编辑：点搜索框以外任意处 = 提交并收回胶囊（参照 main.cpp 的 WM_LBUTTONDOWN 顶部口径）。
       候选浮层在本窗覆盖区内先由自己的 mousePress 接走，落不到这里；点列表/侧栏/状态栏/标题栏
       都必须先收口，否则编辑态会残留并继续吃键盘。 */
    if (m_win.IsEditingTag() && !m_win.CurrentLayout().searchBox.contains(ContentPos(ev->position()))) {
        CommitTagEdit(false);
        update();
    }
    /* 点搜索框以外任意处 = 键盘路由交列表（搜索框光标不灭，仍可直接打字/退格编辑）。
       参照全局口径：不只列表/表头/状态栏，预览、侧栏、标题栏、筛选条等也走同一让渡，
       否则点完预览或侧栏后 F2/Delete/方向键仍被搜索框吃掉。 */
    if (m_win.SearchFocused() && !m_win.CurrentLayout().searchBox.contains(ContentPos(ev->position()))) {
        FocusSearch(false);
        FlushHistory();
    }
    const bool hadBlockSelAtPress = m_win.Tags().HasBlockSel();
    m_win.Tags().SelReset();   /* 任意按下 = 块选/标签光标让位（参照 XjsHostedSelReset + ExitCaret 无条件） */
    m_tagPress.Clear();
    m_searchDragPending = false;   /* 上一次按下的“未聚焦拖窗”待定：新按下先作废 */
    const Zone ez = EdgeZoneAt(ContentPos(ev->position()));
    if (ez != Zone::None) {
        if (auto* wh = windowHandle()) wh->startSystemResize(EdgesOf(ez));
        ev->accept();
        return;
    }
    {
        const Layout& L = m_win.CurrentLayout();
        const QPointF p = ContentPos(ev->position());
        /* 侧栏右缘拖宽：命中带跨在 side.right() 两侧，必须抢在侧栏区域派发之前；
           否则左半边会被当成侧栏空白吞掉。 */
        if (m_win.SidebarResizerHit(p)) {
            m_splitter.BeginSidebar();
            m_win.SetSidebarDragging(true);
            setCursor(Qt::SizeHorCursor);
            m_pressed = HitKind::None;
            ev->accept();
            return;
        }
        if (L.side.contains(p)) {
            /* 侧栏动作前先把正在编辑的胶囊收口（否则一句话档的实时重建会把
               插件/手打追加的条件当“生成物”清掉）。命中判定用收口前的布局，
               动作执行前再收口，避免收口导致行高变化把这一击打空。 */
            auto commitEdit = [&]() {
                if (!m_win.IsEditingTag()) return;
                CommitTagEdit(false, false);   /* 值没改只收口：同一查询重提会让列表闪一下 */
                update();
            };
            if (m_win.SidebarCloseHit(p)) {
                commitEdit();
                ApplySidebarVisible(false);
                ev->accept();
                return;
            }
            if (m_win.SidebarThumbPress(p)) {
                update();
                ev->accept();
                return;
            }
            for (int hi = L.sideHeads.size() - 1; hi >= 0; --hi) {
                const SidebarHeadHit& h = L.sideHeads[hi];
                if (!h.rect.contains(p)) continue;
                const QVector<PluginSidebarGroup>& groups = m_win.PluginSidebar();
                QString dragKey;
                if (h.group >= 0 && h.group < groups.size()) dragKey = groups[h.group].prefKey;
                commitEdit();
                if (!dragKey.isEmpty())
                    m_sideDrag.Begin(dragKey, p);   /* 松开才落：原地 = 折叠，拖过阈值 = 换序 */
                update();
                ev->accept();
                return;
            }
            int g = -1, it = -1;
            if (m_win.PluginSidebarItemHit(p, &g, &it)) {
                QString pluginId, itemKey;
                const QVector<PluginSidebarGroup>& groups = m_win.PluginSidebar();
                if (g >= 0 && g < groups.size() && it >= 0 && it < groups[g].items.size()) {
                    pluginId = groups[g].pluginId;
                    itemKey = groups[g].items[it].key;
                }
                commitEdit();
                if (!pluginId.isEmpty() && !itemKey.isEmpty())
                    PluginHost::Instance().SidebarCommand(pluginId, itemKey, PluginToken());
                update();
            }
            ev->accept();
            return;   /* 侧栏区域归侧栏，点空白不穿透到列表 */
        }
    }
    {
        /* 胶囊条横向滚动条先于胶囊命中：细条贴在输入区底缘，不与胶囊 20px 条带重叠。 */
        if (m_win.Tags().ScrollPress(ContentPos(ev->position()))) {
            m_win.RefreshTagsLayout();
            m_pressed = HitKind::None;
            update();
            ev->accept();
            return;
        }
        const QPointF p = ContentPos(ev->position());
        const int tag = m_win.TagIndexAt(p, nullptr);
        const int part = tag >= 0 ? m_win.Tags().PartAt(p) : -1;
        auto beginTagPress = [&](int idx, int sub) {
            m_tagPress.Begin(idx, sub, p);
            m_pressed = HitKind::None;
            ev->accept();
        };
        /* 正在编辑的这颗：值区 = 输入框地盘（参照 XjsHostedPartAt 的
           "展开中的值区...胶囊不抢"）。TagIndexAt 的视口闸偶有落空时，这颗卡体
           仍在 m_rects 里；按卡体矩形兜底，绝不让这一击落到"点胶囊外"的收口路。 */
        if (m_win.IsEditingTag()) {
            const int editIdx = m_win.Tags().editIndex;
            const QVector<QRectF> tagRects = m_win.Tags().Rects();
            const bool inEditCard = editIdx >= 0 && editIdx < tagRects.size()
                                    && tagRects[editIdx].contains(p);
            if (inEditCard) {
                /* × / ∨ 与卡体都只记按下待定，松开仍命中同一子目标才生效。 */
                if (m_win.Tags().CloseRect(editIdx).contains(p)) {
                    beginTagPress(editIdx, 3);
                    return;
                }
                if (m_win.Tags().MenuRect(editIdx).contains(p)) {
                    beginTagPress(editIdx, 2);
                    return;
                }
                FocusSearch(true);
                if (m_win.Tags().EditValueRect().contains(p)) {
                    m_win.EditMouseDown(p, (ev->modifiers() & Qt::ShiftModifier) != 0);
                    m_editPress = true;
                    m_pressed = HitKind::None;
                    update();
                    ev->accept();
                    return;
                }
                /* 点前缀/卡体 = 待定重进编辑（松开后光标回值末尾） */
                beginTagPress(editIdx, 0);
                return;
            }
            if (tag >= 0) {
                /* 编辑中点另一颗：同样松开才换编辑对象；卡体可拖选的判定留给松开。 */
                beginTagPress(tag, (part == 2 || part == 3) ? part : 0);
                return;
            }
        }
        if (tag >= 0 && (part == 2 || part == 3)) {
            /* ∨ / × = 命令类控件：按下只记待定，松开仍在同一子目标才触发。 */
            beginTagPress(tag, part);
            return;
        }
        if (m_win.IsEditingTag() && tag < 0) {
            /* 点胶囊外 = 收口当前编辑：值一个字没动就不重跑查询（否则列表清空再回填，闪一下） */
            editClosedAtPress = true;
            CommitTagEdit(false);
            update();
        } else if (tag >= 0) {
            /* 卡体按下 = 待定：原地点按开编辑，越过阈值拖动 = 块选那几颗 */
            beginTagPress(tag, 0);
            return;
        }
    }
    if (m_win.EmptyScopeHit(ContentPos(ev->position()))) {
        m_win.SetEmptyScopePress(true);
        m_pressed = HitKind::None;
        ev->accept();
        return;
    }
    const HitKind hit = m_win.HitTest(ContentPos(ev->position()));
    /* 路径面包屑：只在松开触发跳转，按下记待定值并吞掉事件（不落入搜索框聚焦/列表框选/拖窗） */
    if (hit == HitKind::PathBar) {
        if (ev->button() == Qt::LeftButton) m_pathBarPressed = m_win.PathBarHitAt(ContentPos(ev->position()));
        m_pressed = HitKind::None;
        ev->accept();
        return;
    }
    /* 滚动条先于列表行与标题栏：横轨压在行区底部，不能让它落到“打开待定” */
    if (FilterScrollPress(ContentPos(ev->position()))) {
        m_pressed = HitKind::None;
        ev->accept();
        return;
    }
    if (ScrollbarPress(ContentPos(ev->position()))) {
        m_pressed = HitKind::None;
        ev->accept();
        return;
    }
    if (hit == HitKind::Caption) {
        /* 最大化标题栏拖动：先还原到原尺寸并把指针位置换算进新窗，再交系统移动 */
        if (xjs::WindowZoomed(this)) {
            const qreal ratio = m_win.WidthDip() > 0
                                    ? ContentPos(ev->position()).x() / m_win.WidthDip()
                                    : 0;
            m_maxDrag.Arm(ev->globalPosition(), ratio, ContentPos(ev->position()).y());
            m_pressed = HitKind::None;
            ev->accept();
            return;
        }
        /* 交给系统/窗口管理器拖动：Linux 的 _NET_WM_MOVERESIZE、macOS 的原生拖动 */
        if (auto* wh = windowHandle()) wh->startSystemMove();
        m_pressed = HitKind::None;
        ev->accept();
        return;
    }
    /* 表头：手柄按下 = 拖宽；普通按下 = 换位待定（松开不动才排序，参照 XjsListMouseDown） */
    {
        const QPointF p = ContentPos(ev->position());
        const Layout& L = m_win.CurrentLayout();
        if (ev->button() == Qt::LeftButton && L.listHead.contains(p)) {
            if (ChartListActive()) {   /* 图表视图: 表头带归插件画布 (只展示), 不触发列拖宽/排序 */
                m_pressed = HitKind::None;
                ev->accept();
                return;
            }
            FocusSearch(false);
            FlushHistory();
            if (m_win.ColumnResizeStart(p)) {
                setCursor(Qt::SizeHorCursor);
                m_pressed = HitKind::None;
                update();
                ev->accept();
                return;
            }
            if (m_win.ColumnPressStart(p)) {
                m_pressed = HitKind::None;
                ev->accept();
                return;
            }
            ev->accept();
            return;
        }
    }
    if (hit == HitKind::SearchBox) {
        /* 右键/中键不抢焦点、不起选区：菜单由 contextMenuEvent 弹，焦点保持原样
           （否则右键会顺手清掉已选文字，并把 m_editPress 留成真，拖到下一次左键收尾）。 */
        if (ev->button() != Qt::LeftButton) {
            m_pressed = HitKind::None;
            ev->accept();
            return;
        }
        const QPointF tapPt = ContentPos(ev->position());
        /* 尾区/条带空白按住向左拖进胶囊 = 胶囊块选（参照 s_tailSelAnchor / s_tailSelPressX）：
           编辑刚收口时锚定链尾（-1），否则取按下那一刻的边界。 */
        if (editClosedAtPress) {
            m_tailSelAnchor = -1;
        } else {
            m_tailSelAnchor = TagBoundaryAt(m_win, m_win.CurrentLayout(), tapPt, false);
        }
        m_tailSelPressX = tapPt.x();
        /* 设置-窗口-窗口行为「按住搜索框拖动窗口」关掉 = 回到纯输入语义，不再兼作拖窗出口。 */
        if (!m_win.SearchFocused() && m_win.Cfg().searchDragWindow) {
            /* 参照口径（现有版 s_searchDragPending）：搜索框占了标题栏大半，未聚焦按住
               先记待定——原地松开 = 聚焦 + 光标落点；越过 6px = 拖整窗。已聚焦才是
               常规 I-beam 点定位/拖选。 */
            m_searchDragPending = true;
            m_searchDragPress = ContentPos(ev->position());
            m_pressed = HitKind::None;
            ev->accept();
            return;
        }
        FocusSearch(true);
        /* 点定位 + 起拖（现有版 XjsEditFieldMouseDown：按下不成选区，真拖才成选区） */
        m_win.EditMouseDown(tapPt, (ev->modifiers() & Qt::ShiftModifier) != 0);
        if (hadBlockSelAtPress) m_win.RefreshTagsLayout();   /* 块选已撤：视口回常规链尾锚点 */
        ApplyHoverCursorAt(tapPt);   /* 刚聚焦 = 文本区立刻 I-beam */
        m_editPress = true;
        m_pressed = HitKind::None;   /* 松开走编辑收尾，不进 Activate */
        ev->accept();
        return;
    } else if (hit == HitKind::PreviewResizer) {
        m_splitter.BeginPreview();
        m_win.SetPreviewDragging(true);
        grabMouse();   /* 捕获鼠标：拖入插件面板子控件或移出窗口仍由宿主收拖动与松开 */
        setCursor(Qt::SizeHorCursor);
    } else if (hit == HitKind::PreviewArea) {
        const QPointF pp = ContentPos(ev->position());
        /* 预览内容区被插件接管 (list.paint PREVIEW scope)：画布内所有指针事件归插件；
           标题栏仍由宿主处理，面板分隔条由 PreviewResizer 分支处理。 */
        const QRectF pvCanvas = PreviewPluginCanvasRect();
        if (!pvCanvas.isEmpty() && pvCanvas.contains(pp) &&
            (ev->button() == Qt::LeftButton || ev->button() == Qt::RightButton)) {
            const int btn = ev->button() == Qt::RightButton ? XJS_LIST_BUTTON_RIGHT : XJS_LIST_BUTTON_LEFT;
            const QPointF local = pp - pvCanvas.topLeft();
            if (!m_previewPointerIn) {
                m_previewPointerIn = true;
                SendListInput(XJS_LIST_INPUT_ENTER, XJS_PAINT_SCOPE_PREVIEW, -1, -1, local, 0, 0,
                              ev->modifiers());
            }
            SendListInput(btn == XJS_LIST_BUTTON_RIGHT ? XJS_LIST_INPUT_RIGHT_DOWN : XJS_LIST_INPUT_DOWN,
                          XJS_PAINT_SCOPE_PREVIEW, -1, -1, local, btn, 0, ev->modifiers());
            m_previewPressed = true;
            m_previewPressButton = btn;
            m_pressed = HitKind::None;
            ev->accept();
            return;
        }
        const int pvTrackDir = m_win.PreviewScrollbarTrackDir(pp);
        if (ev->button() == Qt::LeftButton && m_win.PreviewScrollbarPress(pp)) {
            if (pvTrackDir) {
                m_pvTrack.Begin(pvTrackDir, pp, m_win.PreviewScrollbarKey());
                m_pvSbTrack.start(400);
            }
            m_pressed = HitKind::None;
            update();
            ev->accept();
            return;
        }
        const int cmd = m_win.PreviewCommandAt(pp);
        if (cmd) HandlePreviewCommand(cmd);
        m_pressed = HitKind::None;
        ev->accept();
        return;
    } else if (hit == HitKind::ListArea) {
        /* 行内重命名编辑框：点击框内 = 定位光标/起拖选；框外 = 取消编辑（参照 XjsListMouseDown
           的 rename 分支——false 不提交，行为同 Explorer 失焦取消） */
        if (m_win.RenameActive()) {
            if (m_win.RenameRect().contains(ContentPos(ev->position())))
                m_win.RenameMouseDown(ContentPos(ev->position()), (ev->modifiers() & Qt::ShiftModifier) != 0);
            else
                m_win.RenameCancel();
            ev->accept();
            return;
        }
        const int idx = m_win.RowAtPoint(ContentPos(ev->position()));
        const QPointF pt = ContentPos(ev->position());
        const bool ctrl = (ev->modifiers() & Qt::ControlModifier) != 0;
        const bool shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
        const int fileId = idx >= 0 ? m_win.IdAt(idx) : -1;
        const qint64 nowTick = QDateTime::currentMSecsSinceEpoch();
        const int dblMs = QGuiApplication::styleHints()->mouseDoubleClickInterval();
        ListGestureController::PressInput gin;
        gin.row = idx;
        gin.fileId = fileId;
        gin.ctrl = ctrl;
        gin.shift = shift;
        gin.selected = idx >= 0 && m_win.SelectedRows().contains(idx);
        gin.groupRow = idx >= 0 && fileId < 0 && !ctrl && !shift;
        gin.pt = pt;
        gin.startContentY = pt.y() - m_win.CurrentLayout().list.top() + m_win.ScrollTop();
        /* 点击候选（慢速二击/单击打开/组行折叠）由控制器记账；这里只给按下快照。 */
        ListClickController::PressInput cin(m_win.ResultIds(), m_win.SelectedRows());
        cin.row = idx;
        cin.ctrl = ctrl;
        cin.shift = shift;
        cin.mouseOpen = m_win.Cfg().mouseOpen == 1;
        cin.groupRow = gin.groupRow;
        cin.pt = pt;
        cin.nowMs = nowTick;
        cin.dblMs = dblMs;
        m_listClick.Press(cin);
        const ListGestureController::PressAction gact = m_listGesture.Press(gin);
        if (gact == ListGestureController::PressAction::ToggleRow) {
            m_win.ToggleSelected(idx);
            SetSelAnchor(idx);
            RefreshStatus();
        } else if (gact == ListGestureController::PressAction::RangeToRow) {
            EnsureSelAnchor(idx);
            m_win.SelectRange(m_sel.Anchor(), idx);
            RefreshStatus();
        } else if (gact == ListGestureController::PressAction::ClearSelection) {
            m_win.ClearRowSelection();
            m_sel.ClearAnchor();
            RefreshStatus();
        }
        /* ArmDrag / PendRow 只改手势态，选谁留给松开（未选行）或拖出（已选行）。 */
        ListMarqueeScrollStop();
        m_win.SetMarqueeRect(QRectF(pt, pt), false);   /* 从鼠标处起，拖动才展开 */
        FocusSearch(false);   /* 先收 IME 预编辑，再落账（否则记进半截词） */
        FlushHistory();       /* 点列表 = 焦点让渡，输入结束 */
        update();             /* Ctrl/Shift 点击与空白清空都改了选中集，按下即重绘（原先只刷状态文字） */
        NotifySelectionChanged();
    } else if (hit == HitKind::StatusArea) {
        FocusSearch(false);
        FlushHistory();
    }
    m_pressed = hit;
    if (m_win.SetPressedHit(hit)) update();   /* Mac 风格：按住的那枚圆点压暗（松开在 mouseRelease 清） */
    ev->accept();
}

/* 胶囊块选边界（参照 XjsHostedBoundaryAt）：指针落在两颗之间 = 下界；
   includeUnder = 真时压在这颗上算进选区（向左拖的增量），假时算到它右缘为止（向右拖）。 */
static int TagBoundaryAt(const XjsSearchWindow& win, const Layout& L,
                         const QPointF& pt, bool includeUnder) {
    const int n = win.Tags().items.size();
    if (pt.x() >= L.editRect.left()) return n;
    if (pt.x() < win.Tags().Region().left()) return 0;
    const QVector<QRectF> rects = win.Tags().Rects();
    for (int i = 0; i < rects.size() && i < n; ++i) {
        if (pt.x() < rects[i].left()) return i;
        if (pt.x() <= rects[i].right()) return includeUnder ? i : i + 1;
    }
    return n;
}

void XjsHostWindow::mouseMoveEvent(QMouseEvent* ev) {
    m_hostHoverOnSelf = true;
    /* 左键不在按下状态 = 上一轮手势的松开可能丢了（失焦 / 弹层抢走）：先收口再往下走，
       否则滚动条与分隔条跟着指针走、行待定在下一次松开时误选旧行。
       侧栏拖拽 / 表头手势 / 最大化拖动各自在分支里判按键，这里统一收口其余的。 */
    if (!(ev->buttons() & Qt::LeftButton)) CancelDeadGestures();
    /* 分隔条悬停高亮统一跟随真实指针位置：放在所有提前 return 分支（引导/模态卡/@ 图表列表区/
       插件面板等）之前独立同步。原先只有走到函数后部 m_win.UpdateHover 才更新分隔条悬停，
       一旦中途 return（尤其 @图表 整块自绘页在列表区内直接 return，而分隔条命中带向列表区外扩
       3px），之前拖动/悬停留下的 PreviewResizerHover 就会残留常亮。分隔条拖动中由 dragging 标志保持高亮。 */
    if (!m_splitter.Active()) {
        const QPointF hp = ContentPos(ev->position());
        const bool pvH = m_win.PreviewVisible() && m_win.PreviewResizerHit(hp);
        const bool sbH = m_win.SidebarResizerHit(hp);
        if (pvH != m_win.PreviewResizerHover() || sbH != m_win.SidebarResizerHover()) {
            m_win.SetPreviewResizerHover(pvH);
            m_win.SetSidebarResizerHover(sbH);
            update();
        }
    }
    if (m_win.GuideActive()) {
        if (m_win.GuideMouseMove(ContentPos(ev->position()))) update();   /* 只有悬停目标变化才标脏 */
        setCursor(Qt::ArrowCursor);
        ev->accept();
        return;
    }
    /* 模态层/灯箱输入优先于插件面板与宿主其余控件（覆盖子控件把移动事件转回这里） */
    if (m_props.Active()) {
        const QPointF pt = ContentPos(ev->position());
        if (PropertiesMove(pt)) update();
        setCursor(m_props.HandAt(pt) ? Qt::PointingHandCursor : Qt::ArrowCursor);
        ev->accept();
        return;
    }
    /* 路径面包屑悬停跟随：条内段/「...」变化即刷新（放在列表手势与框选之前） */
    {
        const int bcHit = m_win.PathBarHitAt(ContentPos(ev->position()));
        if (bcHit != -3 || m_win.PathBarHover() != -1) {
            const int newHover = (bcHit == -3) ? -1 : bcHit;
            if (m_win.PathBarHover() != newHover) {
                m_win.SetPathBarHover(newHover);
                update();
            }
        }
    }
    if (m_modeDlg.Active()) {
        const QPointF pt = ContentPos(ev->position());
        ModeDlgMove(pt);
        ApplyHoverCursorAt(pt);
        ev->accept();
        return;
    }
    if (m_alias.Active()) {
        const QPointF pt = ContentPos(ev->position());
        AliasAskHoverAt(pt);
        if (m_alias.Press() == 3 && (ev->buttons() & Qt::LeftButton)) {
            /* 拖选：锚点 = 按下处，指针移动后落成选区（与输入框按下不成选区同语义） */
            const QFontMetricsF fm(App::Get().UiFont(13, QFont::Normal));
            const QRectF tr = m_alias.Input().adjusted(9, 2, -6, -2);
            const int idx = xjs::text::NearestBoundary(m_alias.Edit().text, fm,
                                             pt.x() - tr.left() + m_alias.Edit().scroll);
            AliasCaretTo(idx, true);
        }
        ApplyHoverCursorAt(pt);
        ev->accept();
        return;
    }
    if (m_confirm.Active()) {
        ConfirmAskHoverAt(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_del.Active()) {
        DeleteAskHoverAt(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_lb.Active()) {
        const QPointF pos = ContentPos(ev->position());
        if (m_lb.Dragging()) {
            m_lb.Drag(pos);
        } else {
            bool hoverChanged = false;
            const int hov = m_lb.HoverAt(pos, &hoverChanged);
            if (hoverChanged) update();
            if (hov) setCursor(Qt::PointingHandCursor);
            else if (m_lb.Pannable() && m_lb.ImageRect().contains(pos)) setCursor(Qt::OpenHandCursor);
            else setCursor(Qt::ArrowCursor);
        }
        ev->accept();
        return;
    }
    /* Toast 悬停（卡体/复制/关闭）优先于面板/列表；无按键才接管，避免拖动选择中被卡片挡住 */
    if (m_toast.Visible() && ev->buttons() == Qt::NoButton && ToastHoverWidget(ev->position())) {
        setCursor(Qt::ArrowCursor);
        ev->accept();
        return;
    }
    if (!m_splitter.Preview()) {
        int px = 0, py = 0;
        if (PluginPanelPoint(ContentPos(ev->position()), &px, &py)) {
            PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_MOUSE_MOVE, px, py);
            ev->accept();
            return;
        }
        if (m_pluginPanelPressed)
            PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_MOUSE_MOVE, -1, -1);
        /* 插件接管的预览内容区：指针进入/移动/离开按 PREVIEW scope 转发；
           画布内不再走宿主原生悬停（标题栏与分隔条在画布外，宿主照常处理）。 */
        const QPointF mp = ContentPos(ev->position());
        const QRectF pvCanvas = PreviewPluginCanvasRect();
        const bool inCanvas = !pvCanvas.isEmpty() && pvCanvas.contains(mp);
        if (inCanvas) {
            const QPointF local = mp - pvCanvas.topLeft();
            if (!m_previewPointerIn) {
                m_previewPointerIn = true;
                m_win.UpdateHover(QPointF(-10000.0, -10000.0));
                setCursor(Qt::ArrowCursor);
                SendListInput(XJS_LIST_INPUT_ENTER, XJS_PAINT_SCOPE_PREVIEW, -1, -1, local, 0, 0,
                              ev->modifiers());
                update();
            }
            SendListInput(XJS_LIST_INPUT_MOVE, XJS_PAINT_SCOPE_PREVIEW, -1, -1, local, 0, 0,
                          ev->modifiers());
            ev->accept();
            return;
        }
        if (m_previewPointerIn) {
            m_previewPointerIn = false;
            SendListInput(XJS_LIST_INPUT_LEAVE, XJS_PAINT_SCOPE_PREVIEW, -1, -1, QPointF());
        }
    }
    if (m_splitter.Sidebar()) {
        /* 侧栏宽 = 指针 x（客户区左缘起算），上下限由 SetSidebarWidth 统一钳制 */
        m_win.SetSidebarWidth(int(ContentPos(ev->position()).x() + 0.5));
        update();
        ev->accept();
        return;
    }
    if (m_sideDrag.Active()) {
        if (!(ev->buttons() & Qt::LeftButton)) {
            m_sideDrag.Clear();
        } else {
            const QPointF p = ContentPos(ev->position());
            if (m_sideDrag.UpdateDrag(p)) {
                /* 参照口径：拖动中只记落点，换序在松开时一次落定；
                   在 move 里实时换位会让组表/滚动位置跟着指针抖。 */
                setCursor(Qt::ClosedHandCursor);
                update();
                ev->accept();
                return;
            }
        }
    }
    if (m_win.SidebarThumbDragging()) {
        const QPointF pt = ContentPos(ev->position());
        m_win.SidebarThumbMove(pt);
        m_win.UpdateHover(pt);   /* 拖动改了偏移：行/标题悬停按新位置重算，不落在被拖走的旧行上 */
        update();
        setCursor(Qt::ArrowCursor);
        ev->accept();
        return;
    }
    if (m_splitter.Preview()) {
        /* 分隔条拖动：宽 = 客户右边 - 指针 x - 3（上限由列表最小宽导出） */
        const qreal wDip = width() - ContentPos(ev->position()).x() - dims::kPreviewResizerW;
        m_win.SetPreviewWidth(int(wDip + 0.5));
        update();
        ev->accept();
        return;
    }
    /* 表头列手势：拖宽/换位待定都吃掉移动，防误触下方列表 */
    if (m_win.ColumnGestureActive()) {
        if (!(ev->buttons() & Qt::LeftButton)) {
            const bool resized = m_win.ColumnResizing();
            m_win.ColumnCancelGesture();
            if (resized) PersistConfig();
            update();
            ev->accept();
            return;
        }
        if (m_win.ColumnResizing()) {
            if (m_win.ColumnResizeMove(ContentPos(ev->position()))) update();
            ev->accept();
            return;
        }
        if (m_win.ColumnPressMove(ContentPos(ev->position()))) {
            update();
            ev->accept();
            return;
        }
    }
    if (m_maxDrag.Pending()) {
        if (!(ev->buttons() & Qt::LeftButton)) {
            m_maxDrag.Cancel();
        } else if (m_maxDrag.Exceeded(ev->globalPosition())) {
            /* 还原尺寸取 normalGeometry；抓取点在“原最大化窗”的横向比例，
               换算成还原窗同比例位置，拖动时指针不跳。
               这里不用 startSystemMove：指针仍在屏幕顶缘，系统会再次把窗吸成最大化。 */
            QRect normal = normalGeometry();
            if (!normal.isValid() || normal.width() < 100 || normal.height() < 100)
                normal = QRect(QPoint(0, 0), QSize(1216, 836));
            const QPointF grab = m_maxDrag.Grab(normal.size());
            xjs::SetWindowZoomed(this, false);
            resize(normal.size());
            move(qRound(ev->globalPosition().x() - grab.x()),
                 qRound(ev->globalPosition().y() - grab.y()));
            m_maxDrag.BeginDragging();
            update();
            ev->accept();
            return;
        }
    }
    if (m_maxDrag.Dragging()) {
        if (ev->buttons() & Qt::LeftButton) {
            const QPointF pos = m_maxDrag.TopLeftFor(ev->globalPosition());
            move(qRound(pos.x()), qRound(pos.y()));
        } else {
            m_maxDrag.StopDragging();
        }
        ev->accept();
        return;
    }
    if (m_searchDragPending) {
        /* 未聚焦按住搜索框：越 6px = 拖整窗（与现有版 s_searchDragPending 同值）；
           原地未越阈值 = 等松开走“聚焦 + 光标落点”。 */
        if (!(ev->buttons() & Qt::LeftButton)) {
            m_searchDragPending = false;
        } else {
            const QPointF d = ContentPos(ev->position()) - m_searchDragPress;
            if (qAbs(d.x()) > dims::kSearchDragThreshold ||
                qAbs(d.y()) > dims::kSearchDragThreshold) {
                m_searchDragPending = false;
                auto* wh = windowHandle();
                if (wh && wh->startSystemMove()) {
                    /* 系统移动循环接管，松开由平台消费 */
                } else {
                    /* 平台不支持系统拖动（Qt 返回 false）：别让这一击变成“什么都没发生”，
                       退回常规按下语义——聚焦并把光标落在当前点。 */
                    FocusSearch(true);
                    m_win.EditMouseDown(ContentPos(ev->position()),
                                        (ev->modifiers() & Qt::ShiftModifier) != 0);
                    m_editPress = true;
                    ApplyHoverCursorAt(ContentPos(ev->position()));
                    update();
                }
            }
        }
        ev->accept();
        return;
    }
    if (FilterScrollMove(ContentPos(ev->position()))) {
        ev->accept();
        return;
    }
    if (m_win.Tags().ScrollDragging()) {
        m_win.Tags().ScrollDragTo(ContentPos(ev->position()));
        m_win.RefreshTagsLayout();
        update();
        ev->accept();
        return;
    }
    if (ScrollbarMove(ContentPos(ev->position()))) {
        ev->accept();
        return;
    }
    /* 行内重命名拖选（按下已成编辑手势；框内移动 = 拖选延续） */
    if (m_win.RenameActive() && m_win.RenameDragging() && (ev->buttons() & Qt::LeftButton)) {
        m_win.RenameMouseMove(ContentPos(ev->position()));
        update();
        ev->accept();
        return;
    }
    /* 列表手势：按住已选行 >5px = 拖出；框选 >4px 才启动；两者都由控制器判阈值 */
    {
        const QPointF mp = ContentPos(ev->position());
        const bool leftDown = (ev->buttons() & Qt::LeftButton) != 0;
        const ListGestureController::MoveResult gm = m_listGesture.Move(
            mp, leftDown, m_win.CurrentLayout().list.top(), m_win.ScrollTop());
        if (gm.action == ListGestureController::MoveResult::Action::DragOut) {
            DragOutSelected();   /* 模态拖放，返回即拖放结束 */
            ev->accept();
            return;
        }
        if (gm.action == ListGestureController::MoveResult::Action::Consume) {
            ev->accept();
            return;
        }
        if (gm.action == ListGestureController::MoveResult::Action::MarqueeCancel) {
            ListMarqueeScrollStop();
            update();
            ev->accept();
            return;
        }
        if (gm.action == ListGestureController::MoveResult::Action::MarqueeTrack) {
            if (!m_mqClock.isValid()) m_mqClock.start();
            ListMarqueeTrackTo(mp);
            /* 边缘自动滚动：与 timer 共用推进口（按真实 dt 累积整数行），timer 只在未挂时挂一次 */
            if (ListMarqueeAutoScrollStep(mp, m_mqClock.elapsed()))
                ListMarqueeScrollEnsureTimer();
            update();
            ev->accept();
            return;
        }
    }
    /* 搜索框拖选（现有版 XjsEditFieldMouseMove 转发）：
       拖过尾区左缘 = 拖进胶囊那一片转胶囊块选（参照 XjsSearchMouseMove）：
       起点锚 = 按下那一刻的边界（尾区按 = 链尾；条带空白按 = 那一处），指针压到哪颗选到哪颗；
       拖回尾区时锚在条带内 = 一直扩到链尾（向右拖不丢选区），锚在尾区 = 撤块选恢复文字拖选。 */
    if (m_editPress) {
        if (ev->buttons() & Qt::LeftButton) {
            const QPointF mp = ContentPos(ev->position());
            m_win.EditMouseMove(mp);
            const Layout& L = m_win.CurrentLayout();
            TagStrip& ts = m_win.Tags();
            const int n = ts.items.size();
            const bool inStrip = !m_win.IsEditingTag() && n > 0 && mp.x() < L.editRect.left();
            if (inStrip) {
                const int anchor = ts.HasBlockSel()
                                       ? ts.selAnchor
                                       : (m_tailSelAnchor >= 0 ? m_tailSelAnchor : n);
                ts.SelApply(anchor, TagBoundaryAt(m_win, L, mp, mp.x() < m_tailSelPressX));
                m_win.MoveCaretEdge(true, false);   /* 块选后落字接尾词后面，并撇掉文字选区 */
                m_win.RefreshTagsLayout();
            } else if (ts.HasBlockSel()) {
                if (ts.selAnchor < n) {
                    ts.SelApply(ts.selAnchor, n);
                    m_win.RefreshTagsLayout();
                } else {
                    ts.SelReset();
                    m_win.RefreshTagsLayout();
                    /* EditMouseMove 已按拖选起点更新文字选区 */
                }
            }
        } else {
            m_editPress = false;
        }
        update();
        ev->accept();
        return;
    }
    if (m_tagPress.Tag() >= 0) {
        if (!(ev->buttons() & Qt::LeftButton)) {
            m_tagPress.Clear();
        } else if (m_tagPress.Part() <= 1 && !m_win.IsEditingTag()) {
            const QPointF p = ContentPos(ev->position());
            const int tag = m_tagPress.Tag();
            if (!m_tagPress.DragOn() && m_tagPress.UpdateDrag(p)) {
                m_win.Tags().SelApply(tag, tag + 1);
                m_win.MoveCaretEdge(true, false);   /* 块选后落字接尾词后面 */
                QToolTip::hideText();
            }
            if (m_tagPress.DragOn()) {
                /* 框内横向拖动 = 块选；指针离开搜索框 = 改判拖出（参照
                   XjsHostedChipDragMove：先清块选，再只带人话形交系统拖放）。 */
                if (!m_win.CurrentLayout().searchBox.contains(p)) {
                    QString text;
                    if (m_win.Tags().HasBlockSel())
                        text = m_win.Tags().ChainTextRange(m_win.Tags().SelLo(),
                                                           m_win.Tags().SelHi());
                    else
                        text = m_win.Tags().ChainTextRange(tag, tag + 1);
                    m_tagPress.Clear();
                    m_win.Tags().SelReset();
                    m_win.RefreshTagsLayout();
                    update();
                    if (!text.trimmed().isEmpty()) DragOutTagText(text);
                    ev->accept();
                    return;
                }
                const bool left = (p.x() < m_tagPress.Point().x());
                m_win.Tags().SelApply(tag + (left ? 1 : 0),
                                      TagBoundaryAt(m_win, m_win.CurrentLayout(), p, left));
                /* 拖选期间不重排 = 视口冻结按下时的位置；松开后再按活动端跟视。 */
                update();
                ev->accept();
                return;
            }
        }
    }
    const QString pluginTip = StatusbarPluginTipAt(m_win.CurrentLayout(), ContentPos(ev->position()));
    if (!pluginTip.isEmpty())
        QToolTip::showText(ev->globalPosition().toPoint(), pluginTip, this);
    else
        QToolTip::hideText();

    const Zone ez = EdgeZoneAt(ContentPos(ev->position()));
    if (ez != m_hoverZone) {
        m_hoverZone = ez;
        ApplyCursorFor(ez == Zone::None ? Zone::Client : ez);
    }
    /* 表头调宽手柄：悬停高亮 + 横向调整光标（参照 g_hoverHandle）；
       光标统一交给 ApplyHoverCursorAt（手柄 / 重命名框 / 搜索框文本区 / 边角）。 */
    {
        const QPointF hp = ContentPos(ev->position());
        const int ch = (!ChartListActive() && m_win.CurrentLayout().listHead.contains(hp))
                           ? m_win.ColumnHandleAt(hp) : -1;
        if (ch != m_win.ColumnHover()) {
            m_win.SetColumnHover(ch);
            update();
        }
        ApplyHoverCursorAt(hp);
    }
    if (ChartListActive() && m_chartSbDrag) {
        ChartScrollbarMove(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (ChartListActive()) {
        const QPointF cp = ContentPos(ev->position());
        const QRectF lr = m_win.CurrentLayout().list;
        if (lr.contains(cp)) {
            UpdateChartScrollbarHover(cp);
            /* 自绘页指针事件：传统整页给内容坐标，视口虚拟长页给视口本地坐标 */
            const QPointF cpt = ChartBlockPoint(cp, lr);
            if (!m_listPointerInList) {
                m_listPointerInList = true;
                SendListInput(XJS_LIST_INPUT_ENTER, XJS_PAINT_SCOPE_BLOCK, -1, -1,
                              cpt, 0, 0, ev->modifiers());
            }
            SendListInput(XJS_LIST_INPUT_MOVE, XJS_PAINT_SCOPE_BLOCK, -1, -1,
                          cpt, 0, 0, ev->modifiers());
            /* 整块图表视图：列表区不做行悬停/表头手柄高亮 */
            if (m_win.HoverRow() >= 0 || m_win.ColumnHover() >= 0) {
                m_win.SetHoverRow(-1);
                m_win.SetColumnHover(-1);
                update();
            }
            setCursor(Qt::ArrowCursor);
            ev->accept();
            return;
        }
        if (m_listPointerInList) {
            m_listPointerInList = false;
            SendListInput(XJS_LIST_INPUT_LEAVE, XJS_PAINT_SCOPE_BLOCK, -1, -1, QPointF(),
                          0, 0, ev->modifiers());
        }
        if (m_win.SetChartScrollbarActive(false, m_chartSbDrag)) update();
    }
    const QPointF hoverPt = ContentPos(ev->position());
    if (m_win.PreviewScrollbarDragging()) {
        m_win.PreviewScrollbarDrag(hoverPt);
        update();
    }
    if (m_win.UpdateHover(hoverPt)) update();
    /* 普通列表行: 旁路通知插件 hover 进入/离开行与行内移动 (不消费宿主悬停/选择) */
    if (!ChartListActive() && PluginHost::Instance().HasListInput()) {
        const QRectF lr = m_win.CurrentLayout().list;
        const int hr = lr.contains(hoverPt) ? m_win.RowAtPoint(hoverPt) : -1;
        if (hr != m_listPointerRow) {
            if (m_listPointerRow >= 0)
                SendListInput(XJS_LIST_INPUT_LEAVE, XJS_PAINT_SCOPE_ROW, m_listPointerRow,
                              m_listPointerFileId, QPointF(), 0, 0, ev->modifiers());
            m_listPointerRow = hr;
            m_listPointerFileId = hr >= 0 ? m_win.RowFileIdAt(hr) : -1;
            if (hr >= 0) {
                const QRectF rr = m_win.RowRectForIndex(hr);
                SendListInput(XJS_LIST_INPUT_ENTER, XJS_PAINT_SCOPE_ROW, hr, m_listPointerFileId,
                              hoverPt - rr.topLeft(), 0, 0, ev->modifiers());
            }
        }
        if (hr >= 0) {
            const QRectF rr = m_win.RowRectForIndex(hr);
            SendListInput(XJS_LIST_INPUT_MOVE, XJS_PAINT_SCOPE_ROW, hr, m_listPointerFileId,
                          hoverPt - rr.topLeft(), 0, 0, ev->modifiers());
        }
    }
    UpdateModeSourceHoverTimer();
    if (m_hoverFadeTimerId == 0 && m_win.HoverFadeTick()) m_hoverFadeTimerId = startTimer(30);
    QWidget::mouseMoveEvent(ev);
}

bool XjsHostWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result) {
#ifdef Q_OS_WIN
    /* 鼠标侧键走原生 WM_XBUTTONUP：与参照同拍（Qt 对合成 XBUTTON 的 QMouseEvent 翻译
       在部分注入路径下不派发，这里按原生消息收口，避免侧键导航失效） */
    if (eventType == QByteArrayLiteral("windows_generic_MSG")) {
        MSG* msg = static_cast<MSG*>(message);
        if (msg && msg->message == WM_XBUTTONUP &&
            msg->hwnd == reinterpret_cast<HWND>(winId())) {
            if (m_win.GuideActive() || AskModal() || m_lb.Active()) {
                if (result) *result = TRUE;
                return true;
            }
            if (!m_win.RenameActive()) {
                const WORD btn = HIWORD(msg->wParam);
                NavGo(btn == XBUTTON1 ? -1 : 1);
            }
            if (result) *result = TRUE;
            return true;
        }
    }
#endif
    return QWidget::nativeEvent(eventType, message, result);
}

void XjsHostWindow::mouseReleaseEvent(QMouseEvent* ev) {
    /* 窗口按钮的按下态只活到这次松开（Mac 风格圆点按住压暗，松手立刻回彩色） */
    if (ev->button() == Qt::LeftButton && m_win.SetPressedHit(HitKind::None)) update();
    if (m_win.GuideActive()) {
        if (ev->button() == Qt::LeftButton) m_win.GuideMouseRelease(ContentPos(ev->position()));
        update();            /* 松开后的步进/关闭要即时可见 */
        ev->accept();
        return;
    }
    /* 模态层/灯箱松开优先于插件面板与宿主其余控件（覆盖子控件把松开事件转回这里） */
    if (m_props.Active()) {
        if (ev->button() == Qt::LeftButton) PropertiesRelease(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_modeDlg.Active()) {
        if (ev->button() == Qt::LeftButton) ModeDlgRelease(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_alias.Active()) {
        if (ev->button() == Qt::LeftButton) AliasAskRelease(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_confirm.Active()) {
        if (ev->button() == Qt::LeftButton) ConfirmAskRelease(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_del.Active()) {
        DeleteAskRelease(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_lb.Active()) {
        LightboxMouseRelease(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    /* Toast 按钮松开触发：重新命中原按钮才生效（复制 / 关闭），卡体只吃点击不穿透 */
    if (ev->button() == Qt::LeftButton && ToastReleaseWidget(ev->position())) {
        setCursor(Qt::ArrowCursor);
        ev->accept();
        return;
    }
    /* 预览插件画布：松开配对按下；仍在画布内才补 CLICK / RIGHT_CLICK */
    if (m_previewPressed) {
        const int btn = ev->button() == Qt::RightButton ? XJS_LIST_BUTTON_RIGHT
                      : ev->button() == Qt::LeftButton ? XJS_LIST_BUTTON_LEFT : -1;
        if (btn >= 0 && btn == m_previewPressButton) {
            const QPointF cp = ContentPos(ev->position());
            const QRectF pvCanvas = PreviewPluginCanvasRect();
            const bool inside = !pvCanvas.isEmpty() && pvCanvas.contains(cp);
            const QPointF local = inside ? cp - pvCanvas.topLeft() : QPointF();
            SendListInput(btn == XJS_LIST_BUTTON_RIGHT ? XJS_LIST_INPUT_RIGHT_UP : XJS_LIST_INPUT_UP,
                          XJS_PAINT_SCOPE_PREVIEW, -1, -1, inside ? local : QPointF(), btn, 0,
                          ev->modifiers());
            if (inside) {
                SendListInput(btn == XJS_LIST_BUTTON_RIGHT ? XJS_LIST_INPUT_RIGHT_CLICK : XJS_LIST_INPUT_CLICK,
                              XJS_PAINT_SCOPE_PREVIEW, -1, -1, local, btn, 0, ev->modifiers());
            } else {
                m_previewPointerIn = false;
            }
            m_previewPressed = false;
            m_previewPressButton = 0;
            ev->accept();
            return;
        }
    }
    /* 路径面包屑松开配对：先取走清零（不跨笔残留），同一目标才触发 */
    if (m_pathBarPressed != -99) {
        const int pressedVal = m_pathBarPressed;
        m_pathBarPressed = -99;
        if (ev->button() == Qt::LeftButton) {
            const int nowVal = m_win.PathBarHitAt(ContentPos(ev->position()));
            if (nowVal == pressedVal && (pressedVal == -2 || pressedVal >= 0)) {
                PathBarActivate(pressedVal, ev->globalPosition().toPoint());
            }
            setCursor(Qt::PointingHandCursor);
            ev->accept();
            return;
        }
    }
    {
        const QPointF cp = ContentPos(ev->position());
        const QRectF lr = m_win.CurrentLayout().list;
        const bool inside = lr.contains(cp);
        if (ChartListActive()) {
            if (m_chartSbDrag && ev->button() == Qt::LeftButton) {
                ChartScrollbarRelease();
                ev->accept();
                return;
            }
            if (inside) {
                const int btn = ev->button() == Qt::RightButton ? XJS_LIST_BUTTON_RIGHT
                              : ev->button() == Qt::MiddleButton ? XJS_LIST_BUTTON_MIDDLE
                                                                 : XJS_LIST_BUTTON_LEFT;
                const QPointF cpt = ChartBlockPoint(cp, lr);
                SendListInput(btn == XJS_LIST_BUTTON_RIGHT ? XJS_LIST_INPUT_RIGHT_UP : XJS_LIST_INPUT_UP,
                              XJS_PAINT_SCOPE_BLOCK, -1, -1, cpt, btn, 0, ev->modifiers());
                if (m_listPressedInList && !m_listPressRowMode && m_listPressButton == btn)
                    SendListInput(btn == XJS_LIST_BUTTON_RIGHT ? XJS_LIST_INPUT_RIGHT_CLICK : XJS_LIST_INPUT_CLICK,
                                  XJS_PAINT_SCOPE_BLOCK, -1, -1, cpt, btn, 0, ev->modifiers());
                m_listPressedInList = false;
                ev->accept();
                return;
            }
            m_listPressedInList = false;
        } else if (m_listPressedInList && m_listPressRowMode && PluginHost::Instance().HasListInput()) {
            if (inside) {
                const int hr = m_win.RowAtPoint(cp);
                if (hr >= 0 && hr == m_listPressRow) {
                    const QRectF rr = m_win.RowRectForIndex(hr);
                    const int fid = m_win.RowFileIdAt(hr);
                    const int btn = ev->button() == Qt::RightButton ? XJS_LIST_BUTTON_RIGHT : XJS_LIST_BUTTON_LEFT;
                    SendListInput(btn == XJS_LIST_BUTTON_RIGHT ? XJS_LIST_INPUT_RIGHT_UP : XJS_LIST_INPUT_UP,
                                  XJS_PAINT_SCOPE_ROW, hr, fid, cp - rr.topLeft(), btn, 0, ev->modifiers());
                    if (m_listPressButton == btn)
                        SendListInput(btn == XJS_LIST_BUTTON_RIGHT ? XJS_LIST_INPUT_RIGHT_CLICK : XJS_LIST_INPUT_CLICK,
                                      XJS_PAINT_SCOPE_ROW, hr, fid, cp - rr.topLeft(), btn, 0, ev->modifiers());
                }
            }
            m_listPressedInList = false;
            m_listPressRowMode = false;
        }
    }
    if (!m_splitter.Preview()) {
        int px = 0, py = 0;
        const bool inside = PluginPanelPoint(ContentPos(ev->position()), &px, &py);
        if (inside || m_pluginPanelPressed) {
            const int type = ev->button() == Qt::RightButton ? XJS_PANEL_RUP
                           : ev->button() == Qt::LeftButton ? XJS_PANEL_LUP : -1;
            if (type > 0) {
                if (!inside) { px = -1; py = -1; }
                PluginHost::Instance().PanelEvent(PluginToken(), type, px, py);
            }
            m_pluginPanelPressed = false;
            ev->accept();
            return;
        }
    }
    if (ev->button() == Qt::LeftButton && m_win.SidebarThumbRelease()) {
        update();
        ev->accept();
        return;
    }
    if (ev->button() == Qt::LeftButton && m_sideDrag.Active()) {
        const bool dragged = m_sideDrag.Dragging();
        const QString key = m_sideDrag.Key();
        /* 松开时按当前组表重算落点：拖动期间插件可能补推分组，不能拿旧槽号落。 */
        const int dropIndex = dragged
            ? SidebarGroupDropIndex(m_win.CurrentLayout(), m_win.PluginSidebar(),
                                    m_win.SidebarScroll(), ContentPos(ev->position()), key)
            : -1;
        m_sideDrag.Clear();
        if (dragged) {
            /* 松开才落定；目标槽含组间/末尾，和原槽相同 = 不换 */
            if (dropIndex >= 0) PluginHost::Instance().MoveSidebarGroupTo(key, dropIndex);
        } else {
            PluginHost::Instance().ToggleSidebarFold(key);   /* 原地松开 = 折叠 */
        }
        setCursor(Qt::ArrowCursor);
        update();
        ev->accept();
        return;
    }
    /* 鼠标侧键兜底（原生 WM_XBUTTONUP 已在 nativeEvent 收口；走到这里只可能是
       平台把侧键翻成了 QMouseEvent 而未给原生消息的平台） */
    if (!m_win.RenameActive()) {
        if (ev->button() == Qt::BackButton) { NavGo(-1); ev->accept(); return; }
        if (ev->button() == Qt::ForwardButton) { NavGo(1); ev->accept(); return; }
    }
    /* 表头列手势收尾：拖宽落盘；未拖动=点列排序；拖动换位=已就地重排 */
    if (ev->button() == Qt::LeftButton && m_win.ColumnResizing()) {
        m_win.ColumnResizeEnd();
        PersistConfig();
        update();
        ev->accept();
        return;
    }
    if (ev->button() == Qt::LeftButton && m_win.ColumnGestureActive()) {
        const int cr = m_win.ColumnPressEnd();
        if (cr >= 0) ApplySortColumn(cr);
        else if (cr == -1) PersistConfig();
        update();
        ev->accept();
        return;
    }
    if (m_win.EmptyScopePress()) {
        const bool hit = ev->button() == Qt::LeftButton && m_win.EmptyScopeHit(ContentPos(ev->position()));
        m_win.SetEmptyScopePress(false);
        if (hit) {
            QString exclRoot;
            const QString unindexed = m_win.UnindexedScopeDir(&exclRoot);
            if (!unindexed.isEmpty() && exclRoot.isEmpty()) {
                /* 一键增量纳入索引：只重扫该目录根，其它盘保留；WatchScan 接管进度并在扫描完成自动重搜 */
                QString err;
                if (m_win.Eng().ScanFolderRoot(unindexed, &err)) {
                    WatchScan();
                    m_win.SetStatusText(QStringLiteral("已开始将此目录加入索引，扫描完成后自动刷新…"));
                } else {
                    m_win.SetStatusText(QStringLiteral("加入索引失败：") + err);
                }
            } else if (!unindexed.isEmpty() &&
                       exclRoot.compare(unindexed, XjsPathCaseSensitivity()) == 0) {
                /* 目录自身被直接排除：先移出这条排除规则再增量扫描（上级排除不擅动，走设置页） */
                QString err;
                if (!m_win.Eng().RemoveExcludedDir(unindexed, &err)) {
                    m_win.SetStatusText(QStringLiteral("移出排除失败：") + err);
                } else if (!m_win.Eng().ScanFolderRoot(unindexed, &err)) {
                    m_win.SetStatusText(QStringLiteral("加入索引失败：") + err);
                    OpenSettingsWindow(8);   /* 移出排除成功但扫描失败：给索引设置页手动处理 */
                } else {
                    WatchScan();
                    m_win.SetStatusText(QStringLiteral("已移出排除并开始索引此目录，完成后自动刷新…"));
                }
            } else if (!unindexed.isEmpty()) {
                OpenSettingsWindow(8);   /* 上级排除目录命中：打开设置-索引页由用户决定排除规则 */
            } else {
                OpenSettingsWindow(5, true);   /* 设置-搜索匹配并滚到搜索范围卡 */
            }
        }
        update();
        ev->accept();
        return;
    }
    if (m_pvTrack.Active()) {
        StopPreviewScrollbarTrack();
        update();
        ev->accept();
        return;
    }
    if (m_win.PreviewScrollbarDragging()) {
        m_win.PreviewScrollbarRelease();
        update();
        ev->accept();
        return;
    }
    if (m_splitter.Sidebar()) {
        m_splitter.End();
        m_win.SetSidebarDragging(false);
        const QPointF p = ContentPos(ev->position());
        m_win.UpdateHover(p);
        ApplyHoverCursorAt(p);
        PersistConfig();   /* 拖完立即落盘，跨重启保留侧栏宽度 */
        update();
        ev->accept();
        return;
    }
    if (m_splitter.Preview()) {
        m_splitter.End();
        releaseMouse();
        m_win.SetPreviewDragging(false);
        if (m_win.PluginPanelActive())
            PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_RESIZE, 0, 0);
        PersistConfig();   /* 预览分隔条同理：拖完立即落盘 */
        const QPointF p = ContentPos(ev->position());
        if (PluginPanelPoint(p, nullptr, nullptr)) {
            ClearHostHover();
        } else {
            m_win.UpdateHover(p);
            ApplyHoverCursorAt(p);
            update();
        }
        ev->accept();
        return;
    }
    if (m_win.Tags().ScrollDragging()) {
        m_win.Tags().ScrollRelease();
        update();
        ev->accept();
        return;
    }
    if (m_filterScroll.Active()) {
        FilterScrollRelease();
        ev->accept();
        return;
    }
    if (m_scrollbar.Active()) {
        ScrollbarRelease();
        ev->accept();
        return;
    }
    if (m_maxDrag.Active()) {
        m_maxDrag.Cancel();
        ev->accept();
        return;
    }
    if (m_tagPress.Tag() >= 0) {
        const int idx = m_tagPress.Tag();
        const int part = m_tagPress.Part();
        const bool dragged = m_tagPress.DragOn();
        m_tagPress.Clear();
        const QPointF rp = ContentPos(ev->position());
        const TagStrip& strip = m_win.Tags();
        bool same = false;
        if (idx >= 0 && idx < strip.items.size()) {
            if (part == 3) same = strip.CloseRect(idx).contains(rp);
            else if (part == 2) same = strip.MenuRect(idx).contains(rp);
            else same = m_win.TagIndexAt(rp, nullptr) == idx && strip.PartAt(rp) == 0;
        }
        if (dragged) m_win.RefreshTagsLayout();   /* 拖选期间冻结视口，松手按活动端跟视 */
        if (!dragged && same) {
            if (part == 3) {
                /* × = 原地松开才摘掉这颗并重搜（按下拖离/换子目标 = 取消）。
                   候选浮层从属于“正在编的那颗”，摘之前必须先收（参照 XjsHostedEditClose 首行
                   XjsAtMenuClose）：否则删完菜单还绑在旧下标上，后面再点候选会改到下一颗/越界。 */
                if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
                if (m_win.IsEditingTag()) m_win.CloseTagEdit(false);
                m_win.RemoveTag(idx);
                TagsRemoved(idx, idx);
                StartSearch(true);
            } else if (part == 2) {
                /* ∨ = 先展开值区再取候选（参照 XjsHostedOpenOptions）：
                   可编辑的档先 EditOpen；已在编别的颗 = 先收口（值改过才重搜）。 */
                if (m_win.IsEditingTag() && m_win.Tags().editIndex != idx)
                    CommitTagEdit(false, true);
                if (!m_win.IsEditingTag()) {
                    m_win.OpenTagEdit(idx);   /* 自定义模式胶囊自己会拒（不可就地编辑） */
                    FocusSearch(true);
                }
                ShowTagCandidates(idx, true);   /* ∨ = 这一档的可选输入（同一个内嵌浮层） */
            } else if (TagCanEdit(strip.items[idx])) {
                /* 卡体原地点按 = 就地编辑这颗；编辑中换颗先收口再开。 */
                if (m_win.IsEditingTag() && m_win.Tags().editIndex != idx) {
                    if (m_atMenu && m_atMenu->isVisible() && m_at.Tag() >= 0) AtMenuClose();
                    m_win.CloseTagEdit(false);
                    OpenTagEditUi(idx);
                    RequeryIfChainChanged(true);
                } else {
                    OpenTagEditUi(idx);
                }
            } else if (m_win.IsEditingTag()) {
                /* 编辑中点不可编辑的胶囊（自定义模式等）= 点到了编辑框以外，先提交收回当前胶囊 */
                if (m_atMenu && m_atMenu->isVisible() && m_at.Tag() >= 0) AtMenuClose();
                m_win.CloseTagEdit(false);
                RequeryIfChainChanged(true);
            }
        }
        update();
        ev->accept();
        return;
    }
    /* 行内重命名拖选收尾（参照 XjsRenameFinish(false) 不涉及——这里只收拖选手势） */
    if (ev->button() == Qt::LeftButton && m_win.RenameActive() && m_win.RenameDragging()) {
        m_win.RenameMouseUp();
        update();
        ev->accept();
        return;
    }
    /* 已选行单击收尾：没拖动 = 收拢单选（拖出路径已在 Move 里清标志）；
       未选行单击收尾：松开不拖 = 选中这一行。行身份校验：按下与松开之间结果集
       可被换血，还指着同一个文件才收拢 — 旧行号会选中错行（参照 2026-10-27 审计） */
    ListGestureController::RowRelease rel;
    if (ev->button() == Qt::LeftButton) rel = m_listGesture.TakeRowGesture();
    if (ev->button() == Qt::LeftButton && rel.hadGesture) {
        const int pend = rel.pendingRow;
        const int pendId = rel.pendingId;
        const QPointF relPt = ContentPos(ev->position());
        const qint64 nowTick = QDateTime::currentMSecsSinceEpoch();
        const int dblMs = QGuiApplication::styleHints()->mouseDoubleClickInterval();
        ListMarqueeScrollStop();
        /* 未选行起手拖成了框选：这不是一次行点击（行待定不落选、打开候选也不结算），
           按框选松开补刷终态，否则主选中项与预览停在拖动前的行。 */
        if (rel.marqueeMoved) {
            FinishMarqueeRelease();
            ev->accept();
            return;
        }
        ListClickController::ReleaseInput rin(m_win.ResultIds(), m_win.SelectedRows());
        rin.pt = relPt;
        rin.rowAtPt = m_win.RowAtPoint(relPt);
        rin.ctrl = (ev->modifiers() & Qt::ControlModifier) != 0;
        rin.shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
        rin.marqueeMoved = rel.marqueeMoved;
        rin.mouseOpen = m_win.Cfg().mouseOpen == 1;
        rin.nowMs = nowTick;
        rin.dblMs = dblMs;
        /* 慢速二击已选行 = 行内重命名（Explorer 口径）：按下时已是唯一选中 +
           松开未拖（≤5px 曼哈顿）+ 无修饰键 + 松开仍命中同一行。命中即落地，
           不再收拢单选；驱动器行给状态提示（与 F2 同口径）。 */
        const ListClickController::RenameRelease rr = m_listClick.ResolveRename(rin);
        if (rr.active) {
            const int renIdx = rr.row;
            const int fid = m_win.IdAt(renIdx);
            const bool isDrive = (fid >= 0 && m_win.Eng().Row(fid).isDrive);
            if (!StartRenameFor(renIdx) && isDrive)
                m_win.SetStatusText(Tr(QStringLiteral("状态栏.驱动器不可重命名")));
            m_win.SetMarqueeRect(QRectF(), false);
            update();
            ev->accept();
            return;
        }
        if (pend >= 0 && !rel.marqueeMoved && pend < m_win.RowCount()
            && m_win.IdAt(pend) == pendId) {
            m_win.SetSelectedIndex(pend);
            SetSelAnchor(pend);
            RefreshStatus();
            NotifySelectionChanged();
        }
        /* 单击打开落地：待定项目 + 松开未拖（≤5px）+ 同一文件身份 → 打开。
           必须在未选行落选之后结算，保持原清理时序。 */
        const ListClickController::OpenRelease orr = m_listClick.ResolveOpen(rin);
        if (orr.active) OpenFileId(orr.id);
        m_win.SetMarqueeRect(QRectF(), false);
        update();
        ev->accept();
        return;
    }
    /* 聚合组行落地：松开仍在那一行、且没被当成框选 = 展开/折叠这一组（双击第二下吞掉） */
    if (ev->button() == Qt::LeftButton) {
        ListClickController::AggReleaseInput ain;
        ain.rowAtPt = m_win.RowAtPoint(ContentPos(ev->position()));
        ain.marqueeMoved = m_listGesture.MarqueeMoved();
        ain.nowMs = QDateTime::currentMSecsSinceEpoch();
        ain.dblMs = QGuiApplication::styleHints()->mouseDoubleClickInterval();
        const ListClickController::AggRelease ar = m_listClick.ResolveAgg(ain);
        if (ar.hadPending) {
            if (ain.marqueeMoved) {
                /* 组行起手拖成了框选：不折叠，按框选松开补刷终态 */
                FinishMarqueeRelease();
                ev->accept();
                return;
            }
            if (ar.toggle) ToggleGroupRow(ar.row);
            /* 组行原地松开：组行按下也武装框选，武装态与自动滚表在这里收口，
               不然松手后 40ms 一拍的自动滚表会一直跑到列表尽头。 */
            ListMarqueeScrollStop();
            m_listGesture.EndMarquee();
            m_win.SetMarqueeRect(QRectF(), false);
            update();
            ev->accept();
            return;
        }
    }
    /* 框选松开：解除武装 + 主选中项落到最终框选结果（拖动期预览被冻结，补刷终态） */
    if (ev->button() == Qt::LeftButton && m_listGesture.MarqueeOn()) {
        FinishMarqueeRelease();
        ev->accept();
        return;
    }
    /* 搜索框未聚焦的按下：原地松开 = 聚焦 + 光标落到按下点（现有版单击语义） */
    if (ev->button() == Qt::LeftButton && m_searchDragPending) {
        m_searchDragPending = false;
        FocusSearch(true);
        m_win.EditMouseDown(ContentPos(ev->position()), (ev->modifiers() & Qt::ShiftModifier) != 0);
        m_win.EditMouseUp();   /* 零长选区收拢 */
        ApplyHoverCursorAt(ContentPos(ev->position()));
        update();
        ev->accept();
        return;
    }
    /* 搜索框拖选收尾（现有版 XjsEditFieldMouseUp：零长选区收拢） */
    if (ev->button() == Qt::LeftButton && m_editPress) {
        m_editPress = false;
        m_win.EditMouseUp();
        update();
        ev->accept();
        return;
    }
    if (ev->button() == Qt::LeftButton && m_pressed != HitKind::None) {
        const HitKind hit = m_win.HitTest(ContentPos(ev->position()));
        if (hit == m_pressed) Activate(hit, ContentPos(ev->position()));
        m_pressed = HitKind::None;
        ev->accept();
        return;
    }
    QWidget::mouseReleaseEvent(ev);
}

void XjsHostWindow::mouseDoubleClickEvent(QMouseEvent* ev) {
    if (m_win.GuideActive()) { ev->accept(); return; }
    if (m_modeDlg.Active()) {
        if (ev->button() == Qt::LeftButton) ModeDlgDoubleClick(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (m_alias.Active()) {
        if (ev->button() == Qt::LeftButton
            && m_alias.Input().contains(ContentPos(ev->position())))
            AliasDoubleClick(ContentPos(ev->position()));
        ev->accept();
        return;
    }
    if (AskModal()) {
        ev->accept();
        return;
    }
    if (m_lb.Active()) { ev->accept(); return; }
    /* 灯箱单击关闭后的连击保护：首击按下已关层，同一次连击的第二击以 DblClick 到达；
       按双击时限 + 落点吞掉，防止穿透到底下列表误开文件（参照灯箱关闭连击保护）。 */
    if (ev->button() == Qt::LeftButton && m_lbCloseMs > 0) {
        const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - m_lbCloseMs;
        const QPointF cp = ContentPos(ev->position());
        const QPointF d = cp - m_lbClosePt;
        m_lbCloseMs = 0;   /* 只吞这一下，下一次双击照常 */
        if (elapsed < QGuiApplication::styleHints()->mouseDoubleClickInterval()
            && qAbs(d.x()) <= 12 && qAbs(d.y()) <= 12) {
            ev->accept();
            return;
        }
    }
    /* 首击已经点中候选并收起浮层：系统派来的第二击（DblClick）不能穿透到底下列表打开文件
       （参照 XjsAtMenuDblClick 的按时间+双击矩形吞第二击口径）。 */
    if (m_atMenu && m_atMenu->ConsumeDoubleClickGuard(ev->globalPosition().toPoint())) {
        ev->accept();
        return;
    }
    /* Toast 卡片吃双击第二击：首击已被卡片消费，第二击不能穿透到底下列表打开文件 */
    if (ev->button() == Qt::LeftButton && ToastDoubleWidget(ev->position())) {
        ev->accept();
        return;
    }
    /* 预览插件画布：双击转给插件 PREVIEW scope */
    if (ev->button() == Qt::LeftButton) {
        const QPointF cp = ContentPos(ev->position());
        const QRectF pvCanvas = PreviewPluginCanvasRect();
        if (!pvCanvas.isEmpty() && pvCanvas.contains(cp)) {
            SendListInput(XJS_LIST_INPUT_DBLCLICK, XJS_PAINT_SCOPE_PREVIEW, -1, -1,
                          cp - pvCanvas.topLeft(), XJS_LIST_BUTTON_LEFT, 0, ev->modifiers());
            ev->accept();
            return;
        }
    }
    {
        const QPointF cp = ContentPos(ev->position());
        const QRectF lr = m_win.CurrentLayout().list;
        if (lr.contains(cp)) {
            if (ChartListActive()) {
                const QPointF cpt = ChartBlockPoint(cp, lr);
                SendListInput(XJS_LIST_INPUT_DBLCLICK, XJS_PAINT_SCOPE_BLOCK, -1, -1,
                              cpt, 0, 0, ev->modifiers());
                ev->accept();
                return;
            }
            if (PluginHost::Instance().HasListInput()) {
                const int hr = m_win.RowAtPoint(cp);
                if (hr >= 0) {
                    const QRectF rr = m_win.RowRectForIndex(hr);
                    SendListInput(XJS_LIST_INPUT_DBLCLICK, XJS_PAINT_SCOPE_ROW, hr,
                                  m_win.RowFileIdAt(hr), cp - rr.topLeft(), 0, 0, ev->modifiers());
                }
            }
        }
    }
    if (ev->button() != Qt::LeftButton) {
        QWidget::mouseDoubleClickEvent(ev);
        return;
    }
    {
        int px = 0, py = 0;
        if (PluginPanelPoint(ContentPos(ev->position()), &px, &py)) {
            PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_DBLCLK, px, py);
            ev->accept();
            return;
        }
    }
    if (m_win.RenameActive() && m_win.RenameRect().contains(ContentPos(ev->position()))) {
        /* 编辑框内双击 = 选词（参照 XjsRenameDoubleClick；不能落到“双击打开”把文件开了） */
        m_win.RenameDoubleClick(ContentPos(ev->position()));
        update();
        ev->accept();
        return;
    }
    const QPointF dp = ContentPos(ev->position());
    const Layout& DL = m_win.CurrentLayout();
    /* 插件侧栏无双击手势：吞掉，防穿透到列表“双击打开文件”（参照侧栏双击吞掉口径） */
    if (DL.side.contains(dp) || m_win.SidebarResizerHit(dp)) {
        ev->accept();
        return;
    }
    /* 表头双击：手柄 = 按内容自适应列宽；普通列 = 第二击同单击“按下待定、松开翻转排序”
       （DblClick 不再走 mousePressEvent，不补一次按下表头连点两次只会翻转一次）。 */
    if (DL.listHead.contains(dp)) {
        if (ChartListActive()) { ev->accept(); return; }   /* 图表视图: 表头带归插件画布 */
        const int h = m_win.ColumnHandleAt(dp);
        m_win.ColumnCancelGesture();
        if (h >= 0) {
            if (m_win.ColumnAutoFit(h)) PersistConfig();
        } else if (m_win.ColumnPressStart(dp)) {
            m_pressed = HitKind::None;
            update();
            ev->accept();
            return;
        }
        update();
        ev->accept();
        return;
    }
    if (EdgeZoneAt(dp) != Zone::None) return;
    const HitKind hit = m_win.HitTest(dp);
    if (hit == HitKind::Caption) {
        /* 双击标题栏 = 最大化/还原（现有版 WM_NCLBUTTONDBLCLK 的同义行为） */
        xjs::SetWindowZoomed(this, !xjs::WindowZoomed(this));
        ev->accept();
        return;
    }
    if (hit == HitKind::ListArea) {
        /* 滚动条上双击 = 与单击同口径（thumb 抓取/轨道连翻），不落下方“双击打开文件” —
           双击的第二下以 DblClick 到达，不补走滚动条按下分支就没人接（参照滚动条双击口径）。 */
        if (ScrollbarPress(dp)) {
            m_pressed = HitKind::None;
            ev->accept();
            return;
        }
        /* 文件行 = Ctrl+双击定位 / Alt+双击属性 / 双击打开；组行不在这里处理：
           双击序列 = 下/上/下/上，第一对已经按待定口径折叠过一次，第二对由松开收尾的双击吞掉闸拦下。
           Ctrl/Alt 先于 mouseOpen 判定（单击打开模式也保留定位/属性手势，参照同序）。 */
        const int idx = m_win.RowAtPoint(dp);
        if (idx >= 0 && m_win.IdAt(idx) >= 0) {
            const int fid = m_win.IdAt(idx);
            if (ev->modifiers() & Qt::ControlModifier) {
                const QString path = m_win.Eng().PathOf(fid);
                if (!path.isEmpty()) xjs::RevealInFolder(path);
            } else if (ev->modifiers() & Qt::AltModifier) {
                const QString path = m_win.Eng().PathOf(fid);
                if (!path.isEmpty()) ShowProperties(QStringList{path});
            } else if (m_win.Cfg().mouseOpen == 0) {
                SelectRow(idx, false);
                OpenSelected();
            }
        }
        ev->accept();
        return;
    }
    if (hit == HitKind::SearchBox) {
        /* 双击选词（现有版 XjsEditFieldDoubleClick：词内字符集 = 字母数字/_/≥0x80） */
        m_win.EditDoubleClick(dp);
        update();
        ev->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(ev);
}

void XjsHostWindow::wheelEvent(QWheelEvent* ev) {
    if (m_win.GuideActive()) { ev->accept(); return; }
    /* 纵向滚轮增量：鼠标给 angleDelta，macOS 触控板常只给 pixelDelta；
       两者都按符号判方向，缺一回退另一个，横向滚轮（纵向为 0）交给后续分支忽略。 */
    const auto wheelY = [](const QWheelEvent* e) {
        const int a = e->angleDelta().y();
        return a != 0 ? a : e->pixelDelta().y();
    };
    /* 模态层/灯箱滚轮优先于插件面板（覆盖子控件把滚轮事件转回这里） */
    if (m_props.Active()) {
        if (PropertiesWheel(ContentPos(ev->position()), wheelY(ev))) update();
        ev->accept();
        return;
    }
    if (m_modeDlg.Active()) {
        /* 模板多行字段：滚轮滚内容（纵向 3 行/格，Shift 横向）；单行字段/其余区域吞掉 */
        const QPointF pt = ContentPos(ev->position());
        /* 优先聚焦字段，否则悬停字段（参照 XjsEditFieldWheel） */
        const bool horizontal = (ev->modifiers() & Qt::ShiftModifier) != 0;
        if (m_modeDlg.WheelAt(pt, ev->angleDelta().y(), horizontal)) update();
        ev->accept();
        return;
    }
    if (AskModal()) { ev->accept(); return; }
    if (m_lb.Active()) {
        const int dy = wheelY(ev);
        if (dy != 0) m_lb.Zoom(dy > 0);
        update();
        ev->accept();
        return;
    }
    /* 预览插件画布：滚轮事件交给插件（画布内不滚动宿主页面/不缩放列表） */
    {
        const QPointF cp = ContentPos(ev->position());
        const QRectF pvCanvas = PreviewPluginCanvasRect();
        if (!pvCanvas.isEmpty() && pvCanvas.contains(cp)) {
            SendListInput(XJS_LIST_INPUT_WHEEL, XJS_PAINT_SCOPE_PREVIEW, -1, -1,
                          cp - pvCanvas.topLeft(), 0, ev->angleDelta().y(), ev->modifiers());
            ev->accept();
            return;
        }
    }
    /* 整块图表视图：脚本声明了内容高且超出视口 → 滚轮滚动自绘页 (并通知插件 scroll 事件);
       不可滚动时照旧把 WHEEL 转给插件 (脚本自己处理)。行滚动/视图缩放都不作用到隐藏的行列。 */
    if (ChartListActive()) {
        const QPointF cp = ContentPos(ev->position());
        const QRectF lr = m_win.CurrentLayout().list;
        if (lr.contains(cp)) {
            const QPointF cpt = ChartBlockPoint(cp, lr);
            if (m_win.ChartScrollable()) {
                const int ay = ev->angleDelta().y();
                const int pd = ev->pixelDelta().y();
                const qreal dy = ay != 0 ? -qreal(ay) / 120.0 * 72.0
                                         : (pd != 0 ? -qreal(pd) : 0.0);
                if (dy != 0.0) {
                    ApplyChartScroll(m_win.ChartScrollY() + dy);
                    ev->accept();
                    return;
                }
            }
            SendListInput(XJS_LIST_INPUT_WHEEL, XJS_PAINT_SCOPE_BLOCK, -1, -1,
                          cpt, 0, ev->angleDelta().y(), ev->modifiers());
            ev->accept();
            return;
        }
    }
    {
        int px = 0, py = 0;
        if (PluginPanelPoint(ContentPos(ev->position()), &px, &py)) {
            unsigned flags = 0;
            if (ev->modifiers() & Qt::ControlModifier) flags |= 1;
            if (ev->modifiers() & Qt::ShiftModifier) flags |= 2;
            if (ev->modifiers() & Qt::AltModifier) flags |= 4;
            PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_WHEEL, px, py,
                                              ev->angleDelta().y(), flags);
            ev->accept();
            return;
        }
    }
    const Layout& L = m_win.CurrentLayout();
    /* 侧栏滚轮：每格 3 行；Ctrl+滚轮让给列表视图缩放，不抢。 */
    if (!(ev->modifiers() & Qt::ControlModifier) && L.side.contains(ContentPos(ev->position()))) {
        const QPointF pt = ContentPos(ev->position());
        m_win.SidebarWheel(ev->angleDelta().y());
        /* 滚动只改偏移不改指针：必须按同一指针位置重算悬停，否则高亮仍记着滚动前的行号，
           会跟着内容一起滚到别的位置（看似高亮留在鼠标上方那行）。 */
        m_win.UpdateHover(pt);
        update();
        ev->accept();
        return;
    }
    /* Ctrl+滚轮：视图档逐级放大/缩小（现有版 XjsCycleViewMode） */
    if ((ev->modifiers() & Qt::ControlModifier) && L.list.contains(ContentPos(ev->position()))) {
        const int dir = ev->angleDelta().y() > 0 ? 1 : -1;
        ApplyViewMode(qBound(0, m_win.ViewMode() + dir, 4));
        ev->accept();
        return;
    }
    /* 分类栏横向滚动：鼠标在整条分类栏上时，纵轮也转成横滚；横向滚轮/触控板直接横滚 */
    if (L.filterScrollable && L.filterBar.contains(ContentPos(ev->position()))) {
        const QPoint hd = ev->angleDelta().x() != 0 ? ev->angleDelta() : ev->pixelDelta();
        const qreal dx = hd.x() != 0
            ? qreal(hd.x()) * (ev->angleDelta().x() != 0 ? 0.5 : 1.0)
            : -qreal(ev->angleDelta().y());
        if (dx != 0) {
            const QPointF pt = ContentPos(ev->position());
            m_win.ScrollFilterBy(dx);
            m_win.UpdateHover(pt);
            update();
            ev->accept();
            return;
        }
    }
    /* 搜索框胶囊横向滚动：条带溢出时，横向滚轮/触控板直接横滚；普通纵轮也转成横滚
       （胶囊条只有一行，纵轮没有别的语义）。 */
    if (m_win.Tags().ScrollVisible() && L.searchBox.contains(ContentPos(ev->position()))) {
        const QPoint hd = ev->angleDelta().x() != 0 ? ev->angleDelta() : ev->pixelDelta();
        qreal dx = 0;
        if (hd.x() != 0) {
            dx = qreal(hd.x()) * (ev->angleDelta().x() != 0 ? 0.5 : 1.0);
        } else if (ev->angleDelta().y() != 0) {
            dx = -qreal(ev->angleDelta().y()) / 120.0 * 64.0;
        }
        if (dx != 0) {
            const QPointF pt = ContentPos(ev->position());
            m_win.Tags().ScrollBy(dx);
            m_win.RefreshTagsLayout();
            m_win.UpdateHover(pt);
            update();
            ev->accept();
            return;
        }
    }
    /* Shift+滚轮 = 横向滚动（现有版 WM_MOUSEWHEEL 的 Shift 分支，3×120 DIP/格） */
    if ((ev->modifiers() & Qt::ShiftModifier) && L.list.contains(ContentPos(ev->position()))) {
        const QPointF pt = ContentPos(ev->position());
        m_win.ScrollHBy(-qreal(ev->angleDelta().y()) * 3.0);
        m_win.UpdateHover(pt);
        update();
        ev->accept();
        return;
    }
    /* 横向滚轮/触控板 = 横向滚动（现有版 WM_MOUSEHWHEEL，60 DIP/格） */
    const QPoint hd = ev->angleDelta().x() != 0 ? ev->angleDelta() : ev->pixelDelta();
    if (hd.x() != 0 && L.list.contains(ContentPos(ev->position()))) {
        const QPointF pt = ContentPos(ev->position());
        m_win.ScrollHBy(qreal(hd.x()) * (ev->angleDelta().x() != 0 ? 0.5 : 1.0));
        m_win.UpdateHover(pt);
        update();
        ev->accept();
        return;
    }
    if (m_win.PreviewVisible() && L.preview.contains(ContentPos(ev->position()))) {
        /* 参照：图片预览上普通滚轮/Ctrl+滚轮都是缩放（适应态起步 ×1.25，5%~400%）；
           文本/Markdown 仍是滚动。纵向增量为 0（横向滚轮）时不动作。 */
        const int dy = wheelY(ev);
        if (dy != 0) {
            if (m_win.PreviewImageActive())
                m_win.PreviewZoomBy(dy > 0 ? 1 : -1);
            else
                m_win.PreviewScrollBy(dy > 0 ? -3 : 3);
        }
        update();
        ev->accept();
        return;
    }
    if (L.list.contains(ContentPos(ev->position()))) {
        const QPointF pt = ContentPos(ev->position());
        const int dy = (ev->angleDelta().y() > 0) ? -3 : 3;
        m_win.ScrollBy(dy * int(m_win.RowHeight()));
        m_win.UpdateHover(pt);   /* 行悬停跟滚动后的指针位置走，不留在旧行号上 */
        update();
        ev->accept();
        return;
    }
    QWidget::wheelEvent(ev);
}

/* 设置窗单例：菜单、托盘、设置页内跳转共用 */
void XjsHostWindow::OpenSettingsWindow(int cat, bool scrollScope) {
    /* 定位、owner 换绑与子窗置顶同步都在服务；这里只传当前窗的置顶档。 */
    SettingsWindowService::Instance().Open(this, cat, scrollScope, m_session.Cfg().topmost);
}

/* 托盘图标/菜单归 TrayService；这里只注入本窗的四个动作。 */
void XjsHostWindow::EnsureTrayService() {
    /* 关闭即销毁口径：托盘四条动作一律不捕获窗口实例，每次现取主窗（可能刚被重建）。
       捕获 this 的 lambda 在主窗销毁后就是悬垂指针，点托盘即崩。 */
    TrayService::Instance().EnsureStarted(this, TrayService::Actions{
        [] { if (auto* 窗 = ProfileWindowService::Instance().MainOrCreate()) 窗->ActivateFromExternal(); },
        [] { if (auto* 窗 = ProfileWindowService::Instance().MainOrCreate()) 窗->OpenSettingsWindow(); },
        [] { if (auto* 窗 = ProfileWindowService::Instance().MainOrCreate()) 窗->StartUpdateCheck(); },
        [] { QApplication::quit(); }
    });
}

/* 插件 app.quit 与托盘「退出程序」走同一条：先置退出标志 (失焦关闭/藏托盘逻辑全部让位),
   再停事件循环 —— aboutToQuit 里照常 SaveOnExit, 不是硬杀。 */
void XjsHostWindow::RequestQuit() {
    m_exitState.SetQuitRequested(true);
    QApplication::quit();
}

/* 检查更新：只在用户主动触发时联网；网络、版本比较、白名单都在 UpdateService，
   本窗只负责“开始”的提示与结果呈现（确认卡/Toast）。 */
void XjsHostWindow::StartUpdateCheck() {
    if (m_updates && m_updates->Check())
        ShowToast(Tr(QStringLiteral("更新.检查中")));
}

/* 路径面包屑跳转：目录胶囊链 = 先摘旧路径胶囊再设单目录新值（保留其它筛选胶囊与尾词）；
   裸路径文本链 = 直接替换尾词路径文本。最后统一重搜。 */
void XjsHostWindow::PathBarGoTo(const QString& targetDir) {
    const QString target = targetDir.trimmed();
    if (target.isEmpty()) return;
    bool hadPathTag = false;
    for (int i = m_win.Tags().items.size() - 1; i >= 0; --i) {
        if (m_win.Tags().items[i].dim == TD_PATH) {
            m_win.RemoveTagRange(i, i + 1);
            hadPathTag = true;
        }
    }
    if (hadPathTag) {
        TagsRemoved(0, INT_MAX);
        m_win.SetPathTags(QStringList{ target });
    } else {
        m_win.SetTailText(target);
    }
    StartSearch(true);
    update();
}

void XjsHostWindow::PathBarActivate(int hitVal, const QPoint& anchorGlobal) {
    if (hitVal >= 0) {
        const QString target = m_win.PathBarSegPathAt(hitVal);
        PathBarGoTo(target);
        return;
    }
    if (hitVal != -2 || m_win.PathBarHiddenPaths().isEmpty()) return;
    QVector<MenuItem> items;
    items.reserve(m_win.PathBarHiddenPaths().size());
    for (int i = 0; i < m_win.PathBarHiddenPaths().size(); ++i) {
        items.push_back({i + 1, m_win.PathBarHiddenLabels().value(i), QString(), false, false, false, false, MenuIcon::Folder});
    }
    const QVector<QString> paths = m_win.PathBarHiddenPaths();
    auto* m = XjsMenu::Show(this, anchorGlobal, items, 180);
    m_lastMenu = m;
    m->onActivate = [this, paths](int id) {
        const int idx = id - 1;
        if (idx >= 0 && idx < paths.size()) PathBarGoTo(paths.at(idx));
    };
}

/* 搜索口径变更后重跑当前词（现有版改设置后立即按新口径刷新结果） */
void XjsHostWindow::RequeryNow() {
    /* 空词也走 StartSearch：emptyShowsAll 开关双向切换都要当场清列表或跑全量；
       StartSearch 内部自判未启用空词显示全部时不发查询。 */
    const LangScope ls(m_session.Cfg().language);
    StartSearch(true, false);   /* 设置变更后的程序重跑，不进历史 */
    update();
}

void XjsHostWindow::ApplyViewMode(int mode) {
    if (mode < 0 || mode > 4) return;
    m_win.SetViewMode(mode);
    PersistConfig();
    update();
}

void XjsHostWindow::ApplySearchMode(int mode) {
    if (mode < 0 || mode > 4) return;
    m_win.SetMode(mode);
    m_session.Cfg().searchMode = mode;
    PersistConfig();
    update();
}

void XjsHostWindow::ApplyDefaultSort(const QString& field, bool asc) {
    /* 设置-列表的默认排序是**档案初始默认**，不是表头点击的实时排序：
       写入 owner 档案后立刻套到当前结果并重搜（参照 ACT_SORT 分支 XjsSetCommit + XjsSearchNow）。 */
    m_session.Cfg().sortField = field;
    m_session.Cfg().sortAsc = asc;
    m_win.SetSortState(field, asc);
    Engine& eng = m_win.Eng();
    if (m_run.Running() && m_run.Fingerprint() >= 0) eng.CancelSearch(m_run.Fingerprint());
    eng.SetSortField(field, asc);
    PersistConfig();
    StartSearch(true, false);
    update();
}

/* 置顶：窗口类状态 + 原生窗口标志（改标志要重新 show 才生效，保持几何与可见态） */
void XjsHostWindow::ApplyProfileName(const QString& name) {
    m_session.SetName(name);
    m_win.SetTitle(name);
    setWindowTitle(name);
    SettingsWindowService::Instance().SyncOwnerTitle(this);
    update();
}

void XjsHostWindow::PersistConfig() {
    m_session.PersistConfig(m_win.Text());   /* 参照 XjsCfgSaveProfiles：保存时采集当前输入词 */
    /* 进程默认种子/镜像始终跟主窗当前档案走；子窗档案落盘不碰 winCfg，互不串扰。 */
    if (m_session.ProfileId() == QLatin1String("main"))
        App::Get().winCfg = m_session.Cfg();
}

void XjsHostWindow::ApplySidebarVisible(bool on) {
    Cfg().showSidebar = on;
    if (m_session.ProfileId() == QLatin1String("main"))
        App::Get().winCfg.showSidebar = on;   /* 仅主窗镜像更新进程默认种子 */
    m_win.SetShowSidebar(on);
    PersistConfig();
    update();
}

void XjsHostWindow::ReloadFilterCategories() {
    m_win.SetFilterCategories(LoadFilterCategories());
    m_win.SetFilterDropdownCategories(LoadFilterDropdownCategories());
    update();
}

void XjsHostWindow::ApplyUiZoom(int tenths) {
    tenths = qBound(5, tenths, 20);
    if (m_session.Cfg().uiZoom == tenths) return;
    m_session.Cfg().uiZoom = tenths;
    setProperty("xjsUiZoom", m_session.Cfg().uiZoom / 10.0);
    /* 内容坐标空间变了：列表行数/列宽/滚动上限都要按新空间重算（参照 XjsApplyZoom 的
       XjsRecreateTextFormats + XjsClampScroll；Qt 侧由 RecomputeLayout 一次收口）。 */
    m_win.RelayoutForZoom();
    if (m_atMenu && m_atMenu->isVisible()) {
        m_atMenu->SetZoom(UiZoom());
        AtMenuPlace();
    }
    if (SettingsWindowService::Instance().IsOpen()) SettingsWindowService::Instance().SetPageZoom(this, UiZoom());
    if (QWidget* pop = QApplication::activePopupWidget()) pop->close();
    PersistConfig();
    if (m_toast.Visible()) SyncToastOverlay();
    update();
}

void XjsHostWindow::LoadProfileSkin() {
    const QString path = FindSkinFile(m_session.Cfg().skinName);
    Skin pal;
    QString err;
    if (!path.isEmpty() && LoadSkin(path, &pal, &err)) m_win.SetSkin(pal);
    QPalette qp = palette();
    qp.setColor(QPalette::Window, m_win.SkinColors().bg1);
    setPalette(qp);
    m_frameValid = false;
}

void XjsHostWindow::SyncGlobalSkinMirror() {
    App::Get().skin = m_win.SkinColors();
    App::Get().skinName = m_session.Cfg().skinName;
}

bool XjsHostWindow::ApplySkinByName(const QString& name) {
    const QString path = FindSkinFile(name);
    if (path.isEmpty()) return false;
    Skin pal;
    QString err;
    if (!LoadSkin(path, &pal, &err)) return false;   /* 解析失败 = 皮肤不动 */

    m_win.SetSkin(pal);
    m_session.Cfg().skinName = name;
    QPalette qp = palette();
    qp.setColor(QPalette::Window, pal.bg1);
    setPalette(qp);
    m_win.RefreshPreviewSkin();   /* 预览 Markdown 用本窗新皮肤色重排（不重读磁盘） */
    m_frameValid = false;         /* 作废背缓冲局部贴回快路径，下一帧整窗重画 */
    PersistConfig();              /* 只写本窗档案（qt_windows.json 对应条目） */

    /* 全局 App::skin 仅是“当前前台窗皮肤”的镜像（供顶层菜单等未自绑定弹层取色）：
       只有本窗或本窗的设置窗在前台时才更新它；其它窗口色板自持，永不受此影响。 */
    QWidget* active = QApplication::activeWindow();
    QWidget* sw = SettingsWindowService::Instance().VisibleWidget();
    if (isActiveWindow() || (sw && active == sw &&
                             SettingsWindowService::Instance().IsVisibleForOwner(this)))
        SyncGlobalSkinMirror();

    if (m_atMenu) m_atMenu->SetSkin(m_win.SkinColors());
    if (m_listInputs) m_listInputs->RefreshSkin();
    if (m_toast.Visible()) SyncToastOverlay();
    NotifyPluginSkinChanged();    /* EVT_SKIN 携带本窗令牌，插件按所属窗取色 */
    SettingsWindowService::Instance().RefreshIfOwner(this);
    update();
    return true;
}

bool XjsHostWindow::ApplyLanguageByName(const QString& lang) {
    QString err;
    /* 每窗语言只进共享语言包缓存，不替换进程默认表；语言包不可用 = 不改。 */
    if (!EnsureLanguagePack(lang, &err)) return false;
    const QString norm = lang.trimmed().isEmpty() ? QStringLiteral("auto") : lang.trimmed();
    m_session.Cfg().language = norm;
    setProperty("xjsLanguage", norm);
    PersistConfig();   /* 只写本窗档案（qt_windows.json 对应条目） */
    if (m_session.ProfileId() == QLatin1String("main")) {
        /* 主窗额外认领进程默认语言表与原生菜单栏，供未绑定窗口的进程级文案读取；
           子窗换语言不碰全局，别的窗口仍按各自档案解析。 */
        App::Get().winCfg.language = norm;
        const QString lp = FindLanguageFile(EffectiveLanguageCode(norm));
        QString lerr;
        if (!lp.isEmpty()) LoadLanguage(lp, &lerr);
        const LangScope ls(norm);
        RefreshNativeMenuBar();
    }
    RefreshStatusText();   /* 内部带本窗 LangScope，缓存文字按新语言重算 */
    if (m_atMenu) m_atMenu->update();
    update();
    return true;
}

void XjsHostWindow::NotifyPluginSkinChanged() {
    PluginHost::Instance().NotifySkinChanged(m_pluginToken);
}

QPointF XjsHostWindow::ContentPos(const QPointF& clientDip) const {
    const qreal z = UiZoom();
    return z > 0 ? clientDip / z : clientDip;
}

QPoint XjsHostWindow::ContentToGlobal(const QPointF& contentDip) const {
    return mapToGlobal((contentDip * UiZoom()).toPoint());
}

Engine& XjsHostWindow::Eng() {
    return m_win.Eng();
}

bool XjsHostWindow::Topmost() const {
    return m_win.Topmost();
}

void XjsHostWindow::ApplyTopmost(bool on) {
    m_session.Cfg().topmost = on;
    m_win.SetTopmost(on);
#ifdef Q_OS_WIN
    xjs::SetWindowTopmost(this, on);
#else
    /* Qt 语义兜底：Linux/macOS 由平台层改 _NET_WM_STATE / NSWindow level。
       窗口还在托盘（未建原生窗）时先 winId() 建出来，否则只落配置、唤起后没有置顶位。 */
    QWindow* wh = windowHandle();
    if (!wh) { winId(); wh = windowHandle(); }
    if (wh) wh->setFlag(Qt::WindowStaysOnTopHint, on);
#endif
    /* 子窗跟随：设置页里改置顶时，已打开的设置窗不能反过来被压住 */
    SettingsWindowService::Instance().SyncTopmost(this, on);
    PersistConfig();
    update();
}

/* 松开才触发的命令（现有版口径）：置顶 / 最小化 / 最大化 / 关闭 / 清空 */
void XjsHostWindow::Activate(HitKind hit, const QPointF& pos) {
    switch (hit) {
    case HitKind::WndPin: {
        ApplyTopmost(!m_win.Topmost());
        break;
    }
    case HitKind::WndMin:
        showMinimized();
        break;
    case HitKind::WndMax:
        xjs::SetWindowZoomed(this, !xjs::WindowZoomed(this));
        break;
    case HitKind::WndClose:
        close();
        break;
    case HitKind::ClearBtn:
        m_win.SetText(QString());
        
        StartSearch(true);
        update();
        break;
    case HitKind::Menu:
        ShowAppMenu();
        break;
    case HitKind::ModeBtn:
        ShowModeMenu();
        break;
    case HitKind::HistoryBtn:
        ShowHistoryMenu();
        break;
    case HitKind::Filter:
        ShowFilterMenu();
        break;
    case HitKind::FilterChip: {
        /* 左侧按钮本体：只按该分类筛选，不弹下拉。 */
        for (const FilterChip& chip : m_win.CurrentLayout().filterChips) {
            if (!chip.rect.contains(pos)) continue;
            OnMenuAction(mid::FilterBase + chip.index);
            break;
        }
        break;
    }
    case HitKind::FilterChipArrow: {
        /* 右侧下拉箭头：只开该分类的后缀菜单，不改当前筛选。 */
        for (const FilterChip& chip : m_win.CurrentLayout().filterChips) {
            if (!chip.hasArrow || !chip.arrowRect.contains(pos)) continue;
            QRectF anchorRect = chip.rect;
            anchorRect.setBottom(m_win.CurrentLayout().filterBar.bottom());
            const QString name = chip.name;
            ShowFilterExtensions(anchorRect, name);
            break;
        }
        break;
    }
    case HitKind::Overflow:
        ShowOverflowMenu();
        break;
    default:
        break;
    }
}

void XjsHostWindow::ClearHostHover() {
    m_hostHoverOnSelf = false;
    m_hoverZone = Zone::None;
    m_modeSrcTimer.stop();
    m_modeSrcHoverKey = -999;
    unsetCursor();
    m_win.SetColumnHover(-1);
    m_win.ClearHover();
    StopPreviewScrollbarTrack();
    ResetPreviewPointerState(true);
    if (m_modeDlg.Active()) m_modeDlg.ClearSbHover();
    if (m_props.Active()) m_props.ClearHover();
    update();
}

/* 插件面板是宿主内的子控件树：指针从宿主表面（如分隔条）移入其任一子控件后，
   Qt 不再把鼠标移动送给宿主，宿主侧悬停高亮/光标会残留。统一监听面板子树上的
   进入与移动事件，在指针落到子控件时清掉宿主悬停态，不依赖各插件自己回传。 */
bool XjsHostWindow::eventFilter(QObject* obj, QEvent* ev) {
    /* 模态覆盖层可见期间：插件面板内任何子控件 show/调层序，都把原生覆盖子窗重新 raise 回最顶 */
    if (m_pluginPanelWidget && obj && obj->isWidgetType()) {
        const QEvent::Type t = ev->type();
        if (t == QEvent::Show || t == QEvent::ZOrderChange) {
            for (QObject* p = obj; p && p != this; p = p->parent()) {
                if (p == m_pluginPanelWidget) {
                    QTimer::singleShot(0, this, [this]() {
                        if (m_dimOverlay && m_dimOverlay->isVisible()) RaiseHostOverlays();
                        else if (m_modalOverlay && m_modalOverlay->isVisible()) RaiseModalOverlay();
                    });
                    break;
                }
            }
        }
    }
    if (m_pluginPanelWidget && m_hostHoverOnSelf && obj && obj->isWidgetType()) {
        const QEvent::Type t = ev->type();
        if (t == QEvent::Enter || t == QEvent::MouseMove ||
            t == QEvent::HoverEnter || t == QEvent::HoverMove) {
            bool inPanel = false;
            for (QObject* p = obj; p && p != this; p = p->parent()) {
                if (p == m_pluginPanelWidget) { inPanel = true; break; }
            }
            if (inPanel) ClearHostHover();
        }
    }
    return QWidget::eventFilter(obj, ev);
}

void XjsHostWindow::leaveEvent(QEvent* ev) {
    if (m_win.PathBarHover() != -1) { m_win.SetPathBarHover(-1); update(); }
    if (m_toast.ClearHover() && m_toastOverlay && m_toastOverlay->isVisible())
        m_toastOverlay->update();
    ClearHostHover();
    QWidget::leaveEvent(ev);
}

void XjsHostWindow::resizeEvent(QResizeEvent* ev) {
    m_win.SetSizeDip(width(), height());
    m_win.SetMaximized(xjs::WindowZoomed(this));
    if (m_toast.Visible()) SyncToastOverlay();
    if (m_win.PluginPanelActive()) {
        SyncPluginPanelWidgetGeometry();
        PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_RESIZE, 0, 0);
    }
    SyncModalOverlay();   /* 覆盖层铺满整窗：几何跟着客户区走 */
    SyncDimOverlay();     /* 失焦暗化叠层同样铺满客户区 */
    AtMenuPlace();
    QWidget::resizeEvent(ev);
}

void XjsHostWindow::changeEvent(QEvent* ev) {
    /* 激活态一变（切程序/失焦）就作废“未聚焦拖窗”待定：松开事件可能落在别的程序里 */
    if (ev->type() == QEvent::ActivationChange) m_searchDragPending = false;
    /* 最大化/还原由窗口管理器改几何，状态栏箭头要跟着换（现有版 IsZoomed 同义） */
    m_win.SetMaximized(xjs::WindowZoomed(this));
#ifdef Q_OS_MACOS
    /* macOS 的圆角是自裁层（Windows 由 DWM 自动处理）：最大化/全屏收成直角，还原恢复圆角。 */
    if (ev->type() == QEvent::WindowStateChange) xjs::ApplyNativeShadowFrame(this);
#endif
    /* 最小化 = 用户暂时不用：纯展示型轮询全部停表。Qt 最小化只发 WindowStateChange、
       不触发 hideEvent，不显式停就会按 150ms/200ms/30ms/500ms 一直空转；双击 Ctrl
       热键轮询（m_ctrlPoll）与搜索进行中的状态闪保留——前者是全局唤起，后者是搜索
       收口入口。内存收口与收托盘同一套（同样等 3 秒，防抖）。 */
    if (ev->type() == QEvent::WindowStateChange) {
        if (isMinimized()) {
            m_fgWatch.stop();
            m_syncPoll.stop();
            m_previewPoll.stop();
            m_syncRefresh.stop();
            m_sbTrack.stop();
            m_pvSbTrack.stop();
            m_guideAnim.stop();
            m_caretBlink.stop();
            /* 最小化期间任何 update 都不再触发重绘（Qt 最小化窗口仍算 isVisible，
               update 会走 backing store flush，实测是空闲 CPU 的大头）。 */
            setUpdatesEnabled(false);
            QTimer::singleShot(3000, this, [this]() {
                if (isMinimized()) TrimMemoryNow();
            });
        } else {
            /* 还原：重新起表，恢复绘制，并当场补一拍收口最小化期间攒下的数量/脏标记 */
            setUpdatesEnabled(true);
            if (!m_syncPoll.isActive()) m_syncPoll.start();
            if (!m_fgWatch.isActive()) m_fgWatch.start();
            if (!m_syncRefresh.isActive()) m_syncRefresh.start();
            SyncPollTick();
            update();
        }
    }
    if (ev->type() == QEvent::ActivationChange) {
        const bool active = isActiveWindow();
        if (m_win.PluginPanelActive())
            PluginHost::Instance().PanelEvent(PluginToken(), XJS_PANEL_FOCUS, 0, 0, active ? 1 : 0);
        /* 别名卡是模态：窗口失活 = 参照输入对话框的 WA_INACTIVE 取消 */
        if (!active && m_alias.Active()) CloseAliasAsk();
        if (!active) m_modalOverlayDown = false;   /* 失焦可能收不到松开：点外取消的等待态作废 */
        if (m_modeDlg.Active()) {
            /* 模式对话框不随失活关闭（参照主窗 WA_INACTIVE 豁免），只停字段光标闪烁 */
            m_modeDlg.SetCaretOnAll(active);
            if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImQueryAll);
            update();
        }
        m_win.SetCaretActive(active && !m_alias.Active() && !m_modeDlg.Active() && !m_props.Active());
        m_win.SetTitlebarActive(active);
        SyncCaretBlink();
        /* D-452：后台期同步刷新被放宽（见 SyncPollTick），切回前台补一次收口，列表立刻是新的 */
        if (active) QTimer::singleShot(0, this, [this]() { if (isActiveWindow()) RefreshAfterSync(); });
        /* Mac 风格红黄绿随激活态在"彩色 ↔ 中性灰"之间换：这份状态只在标题栏，
           失活分支原本没有整窗重绘，不补这一帧会一直停在激活时的彩色 */
        if (m_session.Cfg().EffectiveCtrlStyle() == 2) update();
        /* 失活时鼠标松开可能收不到：所有拖动/待定统一收口，避免回到前台后继续跟手或误结账 */
        if (!active) CancelDeadGestures();
        if (active) {
            /* 本窗色板 m_win 自持，激活不重载本窗皮肤；只把当前激活窗的皮肤同步进全局镜像
               （供顶层菜单等未自绑定弹层取色），后台窗口颜色不变。 */
            SyncGlobalSkinMirror();
            m_win.SetCaretOn(true);
        }
        /* 设置窗是主窗的 owned 窗（参照口径）：主窗被点回来时 owned 窗仍要在上面。
           Windows 由 owned 关系自动保证；xcb 下 openbox 没替我们做，这里按 owner 激活
           补一次 raise（派生动作，不存第二份状态）。 */
        if (active) {
            SettingsWindowService::Instance().RaiseIfOwner(this);
        }
        SyncDimOverlay();
    }
#ifdef Q_OS_WIN
    /* Qt 在状态切换时会用自身 flags 重设原生窗口，补回的置顶位可能被清掉；
       用户选择“置顶”就保持，直到再次点图钉。 */
    if (m_session.Cfg().topmost && ev->type() == QEvent::WindowStateChange)
        xjs::SetWindowTopmost(this, true);
#endif
    update();
    if (ev->type() == QEvent::ActivationChange && !isActiveWindow() && !m_exitState.QuitRequested() &&
        m_session.Cfg().focusAction == 1 && !m_exitState.BlurClosing()) {
        /* 0ms 单发保留“等本次激活链走完再判”：激活链里常有先 off 后 on 的抖动，
           当场收窗会误杀。真正收窗动作统一在 FocusLostAction（前台兜底拍也走它）。 */
        QTimer::singleShot(0, this, [this] {
            if (isActiveWindow()) return;
            FocusLostAction();
        });
    }
    QWidget::changeEvent(ev);
}

/* 失焦即关的唯一执行体（参照旧宿主 WM_ACTIVATE(WA_INACTIVE) 分支）：
   豁免“本窗自己的设置窗 / 自有菜单 / 询问框还开着”后再收窗 —— 主窗藏托盘（配置里
   失焦行为=隐藏同理），子窗真关闭销毁（档案留启动器可重建）。
   两条触发路径共用这里：① changeEvent 的 ActivationChange(false)；② m_fgWatch 前台兜底
   （系统静默改前台、Qt 收不到 WA_INACTIVE 的情形）。BlurClosing 防 hide/close 再触发一次。 */
void XjsHostWindow::FocusLostAction() {
    if (m_exitState.QuitRequested() || m_exitState.BlurClosing()) return;
    if (SettingsWindowService::Instance().IsVisibleForOwner(this)) return;
    if (m_lastMenu && m_lastMenu->isVisible()) return;
    if (m_tagMenu && m_tagMenu->isVisible()) return;
    if (AskModal()) return;
    if (m_modeDlg.Active()) return;   /* 模式框按旧宿主 WA_INACTIVE 豁免：不随失活收窗 */
    m_exitState.SetBlurClosing(true);
    if (m_session.ProfileId() == QStringLiteral("main")) {
        hide();
        m_exitState.SetBlurClosing(false);
    } else {
        close();   /* 子窗 WA_DeleteOnClose：析构里回写 lastSearch/rect，档案保留 */
    }
}

/* 前台兜底拍：Windows 上窗口经“外部唤起 + 跨完整性级别激活”成为前台后，系统可能在
   几百毫秒~几秒内把前台静默还给原程序（实测提权实例 5 秒后被后台程序抢走），
   这次改前台不给本窗发 WM_ACTIVATE(WA_INACTIVE)，Qt 仍记 active —— 只靠激活事件
   的首轮“失焦即关”就永远不触发。这里以系统前台为准补判：
   - 只在窗口可见、失焦行为=关闭、且本轮已真拿到过前台（m_fgSeen）时判定，
     窗口刚 show 尚未激活的阶段交给 Qt 常规激活链，不抢判；
   - 前台落在本进程另一扇窗（设置窗/模式框/主窗/对话框）属应用内切换，
     Qt 的 ActivationChange 可靠送达，由 changeEvent 收口，这里不重复判。 */
void XjsHostWindow::ForegroundWatchTick() {
    /* 失焦暗化叠层兜底对拍：popup 菜单（含 WA_ShowWithoutActivating 不发焦点切换的）开关翻转
       DimInactiveNow() 判据时，保证最多一拍内收敛，整窗要么统一暗、要么统一不暗。 */
    if ((m_dimOverlay && m_dimOverlay->isVisible()) != DimInactiveNow()) SyncDimOverlay();
    if (isMinimized()) { m_fgWatch.stop(); return; }   /* 最小化自停：前台兜底拍没有意义 */
#ifdef Q_OS_WIN
    if (m_exitState.BlurClosing() || m_exitState.QuitRequested()) return;
    if (m_session.Cfg().focusAction != 1) return;
    const HWND me = reinterpret_cast<HWND>(winId());
    const HWND fg = GetForegroundWindow();
    if (fg == me) {
        const bool first = !m_fgSeen;
        m_fgSeen = true;
        /* 系统前台已是本窗、Qt 却记未激活（跨完整性级别唤起时 Qt 可能漏收 WA_ACTIVE）：
           本轮首次发现时补一次激活，让 Qt 的激活态与系统对上 —— 否则后续真正的
           WA_INACTIVE 被当成“本来就没激活”吞掉，首轮失焦即关照样失效。 */
        if (first && !isActiveWindow()) activateWindow();
        return;
    }
    if (!m_fgSeen) return;
    if (fg) {
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        if (pid == GetCurrentProcessId()) return;
    }
    FocusLostAction();
#endif
}

void XjsHostWindow::showEvent(QShowEvent* ev) {
    m_win.SetSizeDip(width(), height());
    /* 参照 WM_ACTIVATE：只在非最大化、非最小化时套“窗口出现的位置” */
    if (!ev->spontaneous() && m_session.Cfg().appearPos != 0 && !xjs::WindowZoomed(this) && !isMinimized())
        ApplyAppearPos();
    RefreshStatus();
    /* 光标只看窗口是否真的激活；后台 show 时先不亮，等 ActivationChange 再开 */
    m_win.SetCaretActive(isActiveWindow());
    m_win.SetTitlebarActive(isActiveWindow());
    m_win.SetCaretOn(true);
    SyncCaretBlink();
    setFocus(Qt::ActiveWindowFocusReason);
    if (!m_idleStarted) {
        m_idleStarted = true;
        m_idle.start();
    }
    if (!m_syncPoll.isActive()) m_syncPoll.start();
    /* 前台兜底拍随可见期起停；“这一轮有没有真拿到过前台”在 show 时清零重记 */
    m_fgSeen = false;
    if (!m_fgWatch.isActive()) m_fgWatch.start();
    SyncDimOverlay();
    QWidget::showEvent(ev);
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    /* 平台外观原语：Windows = DWM 圆角/投影，macOS = contentView 层圆角裁剪。 */
    xjs::ApplyNativeShadowFrame(this);
#endif
#ifdef Q_OS_WIN
    /* Qt 重建原生窗后按配置把 WS_EX_TOOLWINDOW 补回（幂等，不做可见性翻转、不闪） */
    xjs::SetWindowToolWindow(this, !m_session.Cfg().taskbarIcon);
    if (m_session.Cfg().topmost) xjs::SetWindowTopmost(this, true);
#endif
#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
    /* Linux：Qt::Tool 决定 xcb 的 _NET_WM_WINDOW_TYPE / skip-taskbar，show 后按配置补一次 */
    xjs::SetWindowToolWindow(this, !m_session.Cfg().taskbarIcon);
#endif
}

/* 隐藏/最小化后的内存收口：只在本进程没有其他可见顶层窗时执行
   （设置窗/菜单还开着就说明用户仍在用，丢掉页与缓存只会拖慢下一帧）。
   释放的是宿主侧可重建的大块：整窗背缓冲、图标缓存、预览内容；私有提交（索引库）
   不在这里动，那是引擎的账。工作集压到最小后，托盘常驻态在任务管理器里只剩几十 MB，
   唤回时按需缺页回读。 */
void XjsHostWindow::TrimMemoryNow() {
    if (m_exitState.QuitRequested()) return;
    for (QWidget* tw : QApplication::topLevelWidgets()) {
        if (tw != this && tw->isVisible()) return;
    }
    m_canvas.Release();
    m_frameValid = false;     /* 背缓冲已释放，下次 paint 必须整窗重画 */
    ClearIconCache();
    QPixmapCache::clear();   /* Qt 自带的 pixmap 缓存（默认上限 10MB） */
    m_win.PreviewReleaseBuffers();
#ifdef Q_OS_WIN
    SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);
#endif
}

void XjsHostWindow::hideEvent(QHideEvent* ev) {
    m_caretRect = QRect();   /* 光标随窗一起消失；再显示时由首帧现算 */
    m_modalOverlayDown = false;
    QWidget::hideEvent(ev);
    /* 隐藏/最小化后停止纯展示型轮询：同步数量比对、预览落地、状态闪、轨道连发。
       扫描进度与搜索完成轮询不能停（停了会错过扫描结束后的首搜）；
       重新显示时 showEvent 恢复同步，预览由 paintEvent 按 pending 自行重启。 */
    m_fgWatch.stop();
    m_syncPoll.stop();
    m_previewPoll.stop();
    m_syncRefresh.stop();
    m_sbTrack.stop();
    m_pvSbTrack.stop();
    /* 搜索状态闪不能停：它不只是红色呼吸，还是 200ms 后置 SearchMark、清旧行并补第一批
       增量行的唯一入口。搜索中收托盘后停掉它，PollSearch 会一直卡在 !SearchMark 分支，
       再唤起时列表只剩旧结果，直到整场查询结束才一次性换血。 */
    /* 延迟 3 秒再收：收起又马上唤起的连打（含设置里「失焦即隐藏」档）不来回抖页；
       3 秒内又显示出来就自动放弃（isVisible 复查） */
    QTimer::singleShot(3000, this, [this]() {
        if (!isVisible()) TrimMemoryNow();
    });
}

/* 关闭 = 收进托盘（现有版主窗同口径）；托盘「退出」置 QuitRequested 后才真正退出
   参照 XjsSearchWindow::CloseRequest：主窗/末窗关闭一律藏托盘，与托盘图标当前是否可见无关；
   子窗（m_independent）关闭走真销毁，档案保留。托盘宿主晚于进程可用时，这里补建一次图标。 */
void XjsHostWindow::closeEvent(QCloseEvent* ev) {
    FlushHistory();   /* 关窗/收托盘前把待落账词落盘，别指望 2s 定时器 */
    if (!m_exitState.QuitRequested() && !m_independent) {
        EnsureTrayService();
        SettingsWindowService::Instance().HideForOwner(this);
        /* 【回退 2026-12-15】关闭即销毁连续两次实测失败：点 X 后进程延时消失（销毁链路里还有
           别处持有主窗裸指针，或延迟 quit）。在把所有持有方清点干净前，恢复隐藏到托盘。 */
        hide();
        ev->ignore();
        return;
    }
    /* URL 临时窗（new=… / win=… 且 save≠1）：关窗即摘档案，不留在窗口管理里。
       只摘记录不删窗口 —— 本函数返回后 WA_DeleteOnClose 负责销毁。 */
    if (UrlTransient()) {
        const int pi = ProfileWindowService::Instance().IndexOfId(m_session.ProfileId());
        if (pi > 0) ProfileWindowService::Instance().RemoveRecord(pi);
    }
    ev->accept();
}

void XjsHostWindow::AskDeleteSelected(bool permanentDefault) {
    QVector<int> ids;
    if (m_win.SelCount() > 0) {
        for (int row : m_win.SelectedRows()) {
            const int id = m_win.IdAt(row);
            if (id > 0 && !m_win.Eng().IsDriveId(id) && !m_win.Eng().PathOf(id).isEmpty())
                ids.push_back(id);
        }
    } else {
        const int id = m_win.SelectedFileId();
        if (id > 0 && !m_win.Eng().IsDriveId(id) && !m_win.Eng().PathOf(id).isEmpty())
            ids.push_back(id);
    }
    if (ids.isEmpty()) return;
    WarnBulkSelection(ids.size());
    m_del.Open(ids, permanentDefault, XjsBlurBackdrop(CaptureModalBackdrop()));
    update();
}

/* 属性窗单项快照（索引侧 + 磁盘侧合并）：磁盘值优先（实时），磁盘不可读时回退索引值。
   多选封顶：超过 kPropsMaxItems 只抓前 N 项明细，总项数仍如实记在 totalCount。 */
static constexpr int kPropsMaxItems = 1000;

static PropsItem MakePropsItem(const Engine& eng, int fileId, const QString& path) {
    PropsItem it;
    it.fileId = fileId;
    it.path = path;
    const QFileInfo fi(path);
    it.exists = fi.exists();
    it.isDrive = (fileId >= 0 && eng.IsDriveId(fileId));
    it.isDir = (fileId >= 0 && eng.IsDirId(fileId));
    if (it.exists) it.isDir = fi.isDir();
    it.isSymLink = fi.isSymLink();
    QString name = fi.fileName();
    if (name.isEmpty() && fileId >= 0) name = eng.NameOf(fileId);
    if (name.isEmpty()) name = path;
    it.name = name;
    it.folder = fi.path();
    if (it.folder.isEmpty() && !it.isDrive) it.folder = QFileInfo(path).absolutePath();
    if (it.folder == QLatin1String(".")) it.folder.clear();

    const Engine::IndexMeta meta = fileId >= 0 ? eng.IndexMetaOf(fileId) : Engine::IndexMeta();
    it.rating = IsUnratedScore(meta.rating) ? 0 : meta.rating;   /* 32767 = 未评分哨兵，属性窗按未评分显示 */
    it.alias = meta.alias;
    it.size = meta.sizeKnown ? meta.size : 0;
    if (it.exists && !it.isDir && fi.isFile()) it.size = fi.size();
    if (meta.mtimeKnown) { it.hasMtime = true; it.mtimeMs = meta.mtimeMs; }
    if (meta.ctimeKnown) { it.hasCtime = true; it.ctimeMs = meta.ctimeMs; }
    if (meta.atimeKnown) { it.hasAtime = true; it.atimeMs = meta.atimeMs; }
    if (it.exists) {
        const QDateTime mt = fi.lastModified();
        const QDateTime ct = fi.birthTime();
        const QDateTime at = fi.lastRead();
        if (mt.isValid()) { it.hasMtime = true; it.mtimeMs = mt.toMSecsSinceEpoch(); }
        if (ct.isValid()) { it.hasCtime = true; it.ctimeMs = ct.toMSecsSinceEpoch(); }
        if (at.isValid()) { it.hasAtime = true; it.atimeMs = at.toMSecsSinceEpoch(); }
    }
    quint32 diskAttrs = 0;
    if (xjs::ReadDiskAttributes(path, &diskAttrs)) {
        it.attrsKnown = true;
        it.attrs = diskAttrs;
        if (it.isDir) it.attrs |= 0x10u;
    } else if (meta.attrsKnown) {
        it.attrsKnown = true;
        it.attrs = meta.attrs;
        if (it.isDir) it.attrs |= 0x10u;
    }
    return it;
}

/* 通用确认卡：卡片自身的显示/命中/绘制已收进 XjsConfirmDialog。
   这里只抓业务快照（FileId / URL / 路径 / 反馈句）与打开前的文案。 */
void XjsHostWindow::ShowConfirmAsk(ConfirmAskKind kind, const QVector<int>& ids,
                                   const QString& missingPath) {
    if (kind == ConfirmAskKind::None || m_del.Active()) return;
    m_ask.Begin(kind);
    m_ask.SetIds(ids);
    QString title, desc, okText;
    if (kind == ConfirmAskKind::OpenMulti) {
        title = Tr(QStringLiteral("通用词.打开"));
        desc = Fmt(Tr(QStringLiteral("对话框.打开确认")), {NumText(ids.size())});
        okText = Tr(QStringLiteral("通用词.打开"));
    } else if (kind == ConfirmAskKind::RevealMulti) {
        title = Tr(QStringLiteral("通用词.打开所在文件夹"));
        desc = Fmt(Tr(QStringLiteral("对话框.定位确认")), {NumText(ids.size())});
        okText = Tr(QStringLiteral("通用词.定位"));
    } else {
        title = Tr(QStringLiteral("对话框.无法打开"));
        desc = Fmt(Tr(QStringLiteral("对话框.文件不存在")), {missingPath});
        okText = Tr(QStringLiteral("通用词.确定"));
    }
    const bool hasCancel = (kind != ConfirmAskKind::Missing);
    m_confirm.Open(title, desc, okText,
                   hasCancel ? Tr(QStringLiteral("通用词.取消")) : QString(),
                   hasCancel, XjsConfirmDialog::WideAccentStyle(),
                   XjsBlurBackdrop(CaptureModalBackdrop()));
    update();
}

/* 属性窗：右键「属性」/ Alt+Enter / URL props= / MCP 属性统一入口。
   自己画一张信息卡（信息丰富 + 简约），卡内“系统属性”按钮才调原生属性面板。
   传入的是路径表（非选中集，调用方已保证规模很小）；选中集走 ShowPropertiesSelected（封顶）。 */
void XjsHostWindow::ShowProperties(const QStringList& paths) {
    if (paths.isEmpty()) return;
    PropsSnapshot snap;
    int total = 0;
    for (const QString& path : paths) {
        if (path.isEmpty()) continue;
        ++total;
        if (int(snap.items.size()) >= kPropsMaxItems) continue;
        const int id = m_win.Eng().FileIdByPath(path);
        snap.items.push_back(MakePropsItem(m_win.Eng(), id, path));
        snap.allPaths << path;
    }
    snap.totalCount = total;
    snap.truncated = total > int(snap.items.size());
    OpenPropertiesCard(snap);
}

/* 当前选中集：不复制整份选中路径表（Ctrl+A 几百万行只读前 kPropsMaxItems 项明细，
   总项数按选中行现数）；空选中集回落当前焦点项（与 SelectedPaths 同口径）。 */
void XjsHostWindow::ShowPropertiesSelected() {
    const QSet<int>& sel = m_win.SelectedRows();
    QVector<int> rows;
    int total = 0;
    if (!sel.isEmpty()) {
        rows.reserve(qMin(int(sel.size()), kPropsMaxItems));
        for (int row : sel) {
            if (m_win.IdAt(row) < 0) continue;
            ++total;
            if (int(rows.size()) < kPropsMaxItems) rows.push_back(row);
        }
        std::sort(rows.begin(), rows.end());
    } else {
        const int id = m_win.SelectedFileId();
        if (id < 0) return;
        rows.push_back(-1);
        total = 1;
    }
    if (total <= 0) return;
    PropsSnapshot snap;
    snap.totalCount = total;
    for (int row : rows) {
        const int id = row >= 0 ? m_win.IdAt(row) : m_win.SelectedFileId();
        if (id < 0) continue;
        const QString path = m_win.Eng().PathOf(id);
        if (path.isEmpty()) continue;
        snap.items.push_back(MakePropsItem(m_win.Eng(), id, path));
        snap.allPaths << path;
    }
    snap.truncated = total > int(snap.items.size());
    if (snap.items.isEmpty()) return;
    OpenPropertiesCard(snap);
}

void XjsHostWindow::OpenPropertiesCard(const PropsSnapshot& snap) {
    if (snap.items.isEmpty()) return;
    if (m_props.Active() || m_confirm.Active() || m_del.Active() || m_alias.Active() ||
        m_modeDlg.Active() || m_win.GuideActive() || m_lb.Active()) return;
    FocusSearch(false);
    m_win.SetCaretActive(false);
    SyncCaretBlink();
    m_props.Open(snap, XjsBlurBackdrop(CaptureModalBackdrop()),
                 m_win.WidthDip(), m_win.HeightDip());
    ApplyHoverCursorAt(ContentPos(mapFromGlobal(QCursor::pos())));
    update();
}

void XjsHostWindow::ClosePropertiesCard() {
    if (!m_props.Active()) return;
    m_props.Close();
    m_win.SetCaretActive(isActiveWindow());
    SyncCaretBlink();
    update();
}

bool XjsHostWindow::PropertiesPress(const QPointF& pt) {
    if (!m_props.Active()) return false;
    const bool handled = m_props.PressAt(pt);
    update();
    return handled;
}

bool XjsHostWindow::PropertiesRelease(const QPointF& pt) {
    if (!m_props.Active()) return false;
    PropsCard::Action action = PropsCard::Action::None;
    if (!m_props.ReleaseAt(pt, &action)) return false;
    if (action != PropsCard::Action::None) PropertiesRunAction(action);
    else update();
    return true;
}

bool XjsHostWindow::PropertiesMove(const QPointF& pt) {
    return m_props.Active() && m_props.MoveTo(pt);
}

bool XjsHostWindow::PropertiesWheel(const QPointF& pt, qreal angleDeltaY) {
    return m_props.Active() && m_props.WheelAt(pt, angleDeltaY);
}

void XjsHostWindow::PropertiesKey(QKeyEvent* ev) {
    if (!m_props.Active()) return;
    const PropsCard::Action action = m_props.Key(ev);
    if (action != PropsCard::Action::None) PropertiesRunAction(action);
    else update();
}

void XjsHostWindow::RenderPropertiesCard(QPainter& p) {
    m_props.Paint(p, m_win.WidthDip(), m_win.HeightDip(), m_win.SkinColors());
}

void XjsHostWindow::PropertiesRunAction(PropsCard::Action action) {
    if (!m_props.Active()) return;
    switch (action) {
    case PropsCard::Action::Close:
        ClosePropertiesCard();
        return;
    case PropsCard::Action::CopyPath: {
        const QStringList paths = m_props.Snapshot().allPaths;
        if (!paths.isEmpty()) {
            QGuiApplication::clipboard()->setText(paths.join(QLatin1Char('\n')));
            ShowToast(Tr(QStringLiteral("属性窗.已复制路径")), false);
        }
        break;
    }
    case PropsCard::Action::CopyInfo: {
        const QString text = m_props.PlainText();
        if (!text.isEmpty()) {
            QGuiApplication::clipboard()->setText(text);
            ShowToast(Tr(QStringLiteral("属性窗.已复制信息")), false);
        }
        break;
    }
    case PropsCard::Action::SystemProps: {
        const QStringList paths = m_props.Snapshot().allPaths;
        if (!xjs::ShowProperties(paths))
            ShowToast(Tr(QStringLiteral("属性窗.无系统属性面板")), true);
        break;
    }
    default:
        break;
    }
    update();
}

/* 检查更新：发现新版本先摆确认卡（打开下载页 / 下次再说），确认后才开浏览器。
   参照 xjs_net.cpp 的 XjsShowAskDialog("更新.发现标题") 分支。 */
void XjsHostWindow::ShowUpdateAsk(const QString& desc, const QString& url) {
    if (m_confirm.Active()) return;
    m_ask.Begin(ConfirmAskKind::Update);
    m_ask.SetUrl(url);
    m_confirm.Open(Tr(QStringLiteral("更新.发现标题")), desc,
                   Tr(QStringLiteral("更新.打开下载页")),
                   Tr(QStringLiteral("更新.下次再说")), true,
                   XjsConfirmDialog::WideAccentStyle(), XjsBlurBackdrop(CaptureModalBackdrop()));
    update();
}

/* 一句话反馈：确认卡亮出“将提交什么”，确定后才组包上传（参照 XjsNetPostTagFeedback） */
void XjsHostWindow::ShowFeedbackAsk(const QString& sentence, const QString& chain) {
    if (sentence.trimmed().isEmpty() || m_confirm.Active()) return;
    m_ask.Begin(ConfirmAskKind::Feedback);
    m_ask.SetFeedback(sentence, chain);
    m_confirm.Open(Tr(QStringLiteral("反馈.确认标题")),
                   Fmt(Tr(QStringLiteral("反馈.确认说明")), {AppVersionText(), sentence}),
                   Tr(QStringLiteral("通用词.确定")), Tr(QStringLiteral("通用词.取消")), true,
                   XjsConfirmDialog::WideAccentStyle(), XjsBlurBackdrop(CaptureModalBackdrop()));
    update();
}

void XjsHostWindow::PostFeedback(const QString& sentence, const QString& chain) {
    /* 组包、系统信息、上传都在 FeedbackService；本窗只带“界面语言”这一份 UI 状态。
       成功/失败提示由构造函数里挂的信号回来。 */
    if (m_feedback)
        m_feedback->Submit(sentence, chain, AppVersionText(),
                           EffectiveLanguageCode(m_session.Cfg().language));
}

void XjsHostWindow::CheckPendingCrashReports() {
    if (m_crashChecked) return;
    m_crashChecked = true;
    const QJsonObject cfg = App::Get().config.ReadAll();
    if (cfg.contains(QStringLiteral("崩溃诊断")) && !cfg.value(QStringLiteral("崩溃诊断")).toBool())
        return;
    const QStringList pending = CrashReportService::PendingReports();
    if (pending.isEmpty()) return;
    ShowCrashPrompt(pending.first());
}

void XjsHostWindow::ShowCrashPrompt(const QString& path) {
    if (path.isEmpty() || m_confirm.Active() || m_del.Active() || m_alias.Active() || m_modeDlg.Active())
        return;
    const QString text = CrashReportService::ReadReport(path);
    if (text.trimmed().isEmpty()) {
        /* 空文件/读失败也别每次启动弹一遍 */
        CrashReportService::MarkHandled(path, QStringLiteral("skipped"));
        return;
    }
    m_ask.Begin(ConfirmAskKind::CrashPrompt);
    m_ask.SetCrash(path);
    m_confirm.Open(Tr(QStringLiteral("崩溃.提示标题")),
                   Fmt(Tr(QStringLiteral("崩溃.提示说明")), {QFileInfo(path).fileName()}),
                   Tr(QStringLiteral("崩溃.发送")), Tr(QStringLiteral("崩溃.暂不发送")), true,
                   XjsConfirmDialog::WideAccentStyle(), XjsBlurBackdrop(CaptureModalBackdrop()));
    update();
}

void XjsHostWindow::SkipCrashReport(const QString& path) {
    if (!path.isEmpty()) CrashReportService::MarkHandled(path, QStringLiteral("skipped"));
}

void XjsHostWindow::SendCrashReport(const QString& path) {
    if (path.isEmpty() || !m_crash) return;
    if (m_crash->Busy()) {
        ShowToast(Tr(QStringLiteral("崩溃.正在发送")), false, true);
        return;
    }
    ShowToast(Tr(QStringLiteral("崩溃.发送中")), false);
    if (!m_crash->Submit(path, AppVersionText(),
                         EffectiveLanguageCode(m_session.Cfg().language))) {
        CrashReportService::MarkHandled(path, QStringLiteral("failed"));
        ShowToast(Tr(QStringLiteral("崩溃.发送失败")), true);
    }
}

void XjsHostWindow::CloseConfirmAsk() {
    m_confirm.Close();
    m_ask.Clear();
    update();
}

void XjsHostWindow::RenderConfirmAsk(QPainter& p) {
    m_confirm.Paint(p, m_win.WidthDip(), m_win.HeightDip(), m_win.SkinColors());
}

void XjsHostWindow::ConfirmAskHoverAt(const QPointF& pt) {
    bool changed = false;
    m_confirm.HoverAt(pt, &changed);
    if (changed) update();
}

bool XjsHostWindow::ConfirmAskPress(const QPointF& pt) {
    if (!m_confirm.Press(pt)) return false;
    update();
    return true;
}

bool XjsHostWindow::ConfirmAskRelease(const QPointF& pt) {
    if (!m_confirm.Active()) return false;
    const int action = m_confirm.Release(pt);
    if (action == 1) ConfirmAskCommit();
    else if (action == 2) {
        const ConfirmAskKind kind = m_ask.Kind();
        if (kind == ConfirmAskKind::CrashPrompt)
            SkipCrashReport(m_ask.CrashPath());
        CloseConfirmAsk();
    }
    else update();
    return true;
}

void XjsHostWindow::ConfirmAskCommit() {
    if (!m_confirm.Active()) return;
    const ConfirmAskKind kind = m_ask.Kind();
    const QVector<int> ids = m_ask.Ids();
    const QString url = m_ask.Url();   /* CloseConfirmAsk 会清字段，先取走 */
    const QString askPath = m_ask.Path();
    const QString fbkSentence = m_ask.Sentence();
    const QString fbkChain = m_ask.Chain();
    const QString crashPath = m_ask.CrashPath();
    CloseConfirmAsk();
    if (kind == ConfirmAskKind::OpenMulti) {
        for (int id : ids) OpenFileId(id);
    } else if (kind == ConfirmAskKind::RevealMulti) {
        for (int id : ids) {
            const QString path = m_win.Eng().PathOf(id);
            if (!path.isEmpty()) xjs::RevealInFolder(path);
        }
    } else if (kind == ConfirmAskKind::Update) {
        if (!url.isEmpty()) QDesktopServices::openUrl(QUrl(url));
    } else if (kind == ConfirmAskKind::Feedback) {
        PostFeedback(fbkSentence, fbkChain);
    } else if (kind == ConfirmAskKind::UrlRun) {
        if (!askPath.isEmpty()) OpenUrlRunTarget(askPath);
    } else if (kind == ConfirmAskKind::CrashPrompt) {
        SendCrashReport(crashPath);
    }
}

/* ==================== 设置别名卡 ==================== */

/* 编辑步进与点 → 插入点走共用文本原语（代理对整颗跳过 / 最近边界）。 */

void XjsHostWindow::DevAliasAsk(const QString& text) {
    ShowAliasAsk();
    if (!m_alias.Active() || text.isNull()) return;
    m_alias.Edit().text = text;
    m_alias.Edit().caret = text.size();
    m_alias.Edit().selStart = m_alias.Edit().selEnd = -1;
    m_alias.Edit().anchor = -1;
    AliasEnsureCaretVisible();
    update();
}

void XjsHostWindow::ShowAliasAsk() {
    if (m_alias.Active() || m_del.Active() || m_confirm.Active() || m_modeDlg.Active()) return;
    if (!m_win.Eng().AliasFieldEnabled()) {
        /* 参照 XjsShowAliasDialog：字段未开启 = 状态栏错误文案，不是 Toast */
        m_win.SetErrText(Tr(QStringLiteral("状态栏.别名字段未开启")));
        update();
        return;
    }
    const QVector<int> ids = SelectedFileIdsSorted();
    if (ids.isEmpty()) return;
    const bool one = ids.size() == 1;
    const RowInfo rd = one ? m_win.Eng().Row(ids.first()) : RowInfo();
    const QString desc = one
        ? Tr(rd.isDrive ? QStringLiteral("对话框.驱动器别名说明")
                        : QStringLiteral("对话框.文件别名说明"))
        : Fmt(Tr(QStringLiteral("对话框.批量别名说明")), {NumText(ids.size())});
    /* 参照输入对话框打开前先让搜索框失焦：键盘/光标只归这张卡，搜索框不再画自己的光标 */
    FocusSearch(false);
    m_win.SetCaretActive(false);
    SyncCaretBlink();
    if (m_alias.BlinkTimer()) killTimer(m_alias.BlinkTimer());
    m_alias.Open(0, Tr(QStringLiteral("右键菜单.设置别名")), desc, ids,
                 one ? m_win.Eng().AliasOf(ids.first()) : QString(),
                 XjsBlurBackdrop(CaptureModalBackdrop()), m_win.WidthDip(), m_win.HeightDip());
    AliasEnsureCaretVisible();
    m_alias.SetBlinkTimer(startTimer(500));
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImQueryAll);
    ApplyHoverCursorAt(ContentPos(mapFromGlobal(QCursor::pos())));
    update();
}

void XjsHostWindow::CloseAliasAsk() {
    if (!m_alias.Active()) return;
    if (m_alias.BlinkTimer()) killTimer(m_alias.BlinkTimer());
    m_alias.Close();
    m_win.SetCaretActive(isActiveWindow());   /* 卡关后光标回到搜索框；窗口失活时不亮 */
    SyncCaretBlink();
    if (QInputMethod* im = QGuiApplication::inputMethod())
        im->update(Qt::ImQueryAll);   /* 关窗后候选窗回到搜索框 caret */
    update();
}

void XjsHostWindow::ShowAiFavAsk(const QString& sentence) {
    if (m_alias.Active() || m_del.Active() || m_confirm.Active() || m_modeDlg.Active()) return;
    FocusSearch(false);
    m_win.SetCaretActive(false);
    SyncCaretBlink();
    if (m_alias.BlinkTimer()) killTimer(m_alias.BlinkTimer());
    m_alias.Open(1, Tr(QStringLiteral("收藏.添加标题")), Tr(QStringLiteral("收藏.添加说明")),
                 QVector<int>(), sentence.trimmed(), XjsBlurBackdrop(CaptureModalBackdrop()),
                 m_win.WidthDip(), m_win.HeightDip());
    AliasEnsureCaretVisible();
    m_alias.SetBlinkTimer(startTimer(500));
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImQueryAll);
    update();
}

void XjsHostWindow::AliasSelectAll() {
    TextEditOps::SelectAll(m_alias.Edit());
    m_alias.Edit().anchor = 0;
    m_alias.Edit().caretOn = true;
    AliasEnsureCaretVisible();
    update();
}

void XjsHostWindow::AliasDeleteSelection() {
    if (m_alias.Edit().selEnd <= m_alias.Edit().selStart) {
        m_alias.Edit().selStart = m_alias.Edit().selEnd = -1;
        return;
    }
    AliasClearError();
    TextEditOps::DeleteSelection(m_alias.Edit());
    AliasEnsureCaretVisible();
}

void XjsHostWindow::AliasClearError() {
    if (!m_alias.ErrorShowing()) return;
    m_alias.ClearError(m_win.WidthDip(), m_win.HeightDip());
}

void XjsHostWindow::AliasInputText(const QString& t) {
    AliasClearError();
    AliasDeleteSelection();
    TextEditOps::Insert(m_alias.Edit(), t, false);
    m_alias.Edit().preedit.clear();
    m_alias.Edit().caretOn = true;
    AliasEnsureCaretVisible();
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImCursorRectangle);
    update();
}

void XjsHostWindow::AliasSetPreedit(const QString& t) {
    TextEditOps::SetPreedit(m_alias.Edit(), t);
    m_alias.Edit().caretOn = true;
    AliasEnsureCaretVisible();
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImCursorRectangle);
    update();
}

/* 长别名时让 caret 留在输入框可视区内（参照 XjsLineEdit::EnsureCaretVisible）：
   先在左侧留 0、右侧留 2px 余量；滚动范围只到“文本全宽 - 可视宽”。 */
void XjsHostWindow::AliasEnsureCaretVisible() {
    if (!m_alias.Active()) return;
    const QFontMetricsF fm(App::Get().UiFont(13, QFont::Normal));
    const qreal viewW = qMax<qreal>(0, m_alias.Input().width() - 15);   /* 9 左 + 6 右内缩 */
    const qreal preeditW = m_alias.Edit().preedit.isEmpty() ? 0 : fm.horizontalAdvance(m_alias.Edit().preedit);
    const qreal caretX = fm.horizontalAdvance(m_alias.Edit().text.left(m_alias.Edit().caret)) + preeditW;
    const qreal totalW = fm.horizontalAdvance(m_alias.Edit().text) + preeditW;
    if (caretX < m_alias.Edit().scroll)
        m_alias.Edit().scroll = caretX;
    else if (caretX > m_alias.Edit().scroll + viewW)
        m_alias.Edit().scroll = caretX - viewW;
    m_alias.Edit().scroll = qBound<qreal>(0, m_alias.Edit().scroll, qMax<qreal>(0, totalW + 2 - viewW));
}

/* 双击选词：词内字符 = 字母/数字/_/≥0x80（与搜索框 XjsEditDoubleClick 同口径） */
void XjsHostWindow::AliasDoubleClick(const QPointF& pt) {
    if (!m_alias.Active()) return;
    const QFontMetricsF fm(App::Get().UiFont(13, QFont::Normal));
    const QRectF tr = m_alias.Input().adjusted(9, 2, -6, -2);
    const int idx = xjs::text::NearestBoundary(m_alias.Edit().text, fm, pt.x() - tr.left() + m_alias.Edit().scroll);
    int a = idx, b = idx;
    if (idx < m_alias.Edit().text.size() && xjs::text::IsWordChar(m_alias.Edit().text.at(idx))) {
        while (a > 0 && xjs::text::IsWordChar(m_alias.Edit().text.at(a - 1))) --a;
        while (b < m_alias.Edit().text.size() && xjs::text::IsWordChar(m_alias.Edit().text.at(b))) ++b;
    } else if (idx > 0 && xjs::text::IsWordChar(m_alias.Edit().text.at(idx - 1))) {
        while (a > 0 && xjs::text::IsWordChar(m_alias.Edit().text.at(a - 1))) --a;
        while (b < m_alias.Edit().text.size() && xjs::text::IsWordChar(m_alias.Edit().text.at(b))) ++b;
    }
    if (b > a) {
        TextEditOps::ExtendTo(m_alias.Edit(), b, a);
    } else {
        TextEditOps::CaretTo(m_alias.Edit(), idx, false);
    }
    m_alias.Edit().caretOn = true;
    AliasEnsureCaretVisible();
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImCursorRectangle);
    update();
}

/* 别名输入框右键 = 共享编辑菜单（参照输入对话框的 WM_RBUTTONDOWN → XjsEditMenuShow） */
void XjsHostWindow::ShowAliasEditMenu(const QPoint& globalPos) {
    if (!m_alias.Active()) return;
    const bool sel = m_alias.Edit().selEnd > m_alias.Edit().selStart;
    QVector<MenuItem> items;
    items.push_back({1, Tr(QStringLiteral("编辑菜单.剪切")), QStringLiteral("Ctrl+X"), false, !sel, false, false, MenuIcon::Cut});
    items.push_back({2, Tr(QStringLiteral("编辑菜单.复制")), QStringLiteral("Ctrl+C"), false, !sel, false, false, MenuIcon::Copy});
    items.push_back({3, Tr(QStringLiteral("编辑菜单.粘贴")), QStringLiteral("Ctrl+V"), false, false, false, false, MenuIcon::None});
    items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
    items.push_back({4, Tr(QStringLiteral("编辑菜单.全选")), QStringLiteral("Ctrl+A"), false, m_alias.Edit().text.isEmpty(), false, false, MenuIcon::None});
    items.push_back({5, Tr(QStringLiteral("通用词.删除")), QStringLiteral("Del"), false, !sel, false, false, MenuIcon::Delete});
    auto* m = XjsMenu::Show(this, globalPos, items, 190);
    m_lastMenu = m;
    m->onActivate = [this](int id) { AliasEditCmd(id); };
}

void XjsHostWindow::AliasEditCmd(int id) {
    if (!m_alias.Active()) return;
    switch (id) {
    case 1:
        if (m_alias.Edit().selEnd > m_alias.Edit().selStart) {
            QGuiApplication::clipboard()->setText(
                m_alias.Edit().text.mid(m_alias.Edit().selStart, m_alias.Edit().selEnd - m_alias.Edit().selStart));
            AliasDeleteSelection();
        }
        break;
    case 2:
        if (m_alias.Edit().selEnd > m_alias.Edit().selStart)
            QGuiApplication::clipboard()->setText(
                m_alias.Edit().text.mid(m_alias.Edit().selStart, m_alias.Edit().selEnd - m_alias.Edit().selStart));
        break;
    case 3:
        AliasInputText(QGuiApplication::clipboard()->text().remove(QLatin1Char('\n'))
                           .remove(QLatin1Char('\r')));
        return;
    case 4:
        AliasSelectAll();
        return;
    case 5:
        AliasDeleteSelection();
        break;
    default:
        return;
    }
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImCursorRectangle);
    update();
}

void XjsHostWindow::AliasCaretTo(int idx, bool keepSel) {
    TextEditOps::CaretTo(m_alias.Edit(), idx, keepSel);
    m_alias.Edit().caretOn = true;
    AliasEnsureCaretVisible();
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImCursorRectangle);
    update();
}

bool XjsHostWindow::AliasKey(QKeyEvent* ev) {
    if (!m_alias.Active()) return false;
    const int key = ev->key();
    const bool ctrl = (ev->modifiers() & Qt::ControlModifier) != 0;
    const bool shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
    if (key == Qt::Key_Escape) { CloseAliasAsk(); return true; }
    if (key == Qt::Key_Return || key == Qt::Key_Enter) { AliasAskCommit(); return true; }
    if (ctrl && key == Qt::Key_A) { AliasSelectAll(); return true; }
    if (ctrl && key == Qt::Key_C) {
        if (m_alias.Edit().selEnd > m_alias.Edit().selStart)
            QGuiApplication::clipboard()->setText(
                m_alias.Edit().text.mid(m_alias.Edit().selStart, m_alias.Edit().selEnd - m_alias.Edit().selStart));
        return true;
    }
    if (ctrl && key == Qt::Key_X) {
        if (m_alias.Edit().selEnd > m_alias.Edit().selStart) {
            QGuiApplication::clipboard()->setText(
                m_alias.Edit().text.mid(m_alias.Edit().selStart, m_alias.Edit().selEnd - m_alias.Edit().selStart));
            AliasDeleteSelection();
            update();
        }
        return true;
    }
    if (ctrl && key == Qt::Key_V) {
        AliasInputText(QGuiApplication::clipboard()->text().remove(QLatin1Char('\n'))
                           .remove(QLatin1Char('\r')));
        return true;
    }
    if (key == Qt::Key_Left) {
        const int to = (m_alias.Edit().selEnd > m_alias.Edit().selStart && !shift) ? m_alias.Edit().selStart
                       : xjs::text::Step(m_alias.Edit().text, m_alias.Edit().caret, -1);
        AliasCaretTo(to, shift);
        return true;
    }
    if (key == Qt::Key_Right) {
        const int to = (m_alias.Edit().selEnd > m_alias.Edit().selStart && !shift) ? m_alias.Edit().selEnd
                       : xjs::text::Step(m_alias.Edit().text, m_alias.Edit().caret, 1);
        AliasCaretTo(to, shift);
        return true;
    }
    if (key == Qt::Key_Home) { AliasCaretTo(0, shift); return true; }
    if (key == Qt::Key_End) { AliasCaretTo(m_alias.Edit().text.size(), shift); return true; }
    if (key == Qt::Key_Backspace) {
        AliasClearError();
        TextEditOps::DeleteBackward(m_alias.Edit());
        m_alias.Edit().preedit.clear();
        m_alias.Edit().caretOn = true;
        AliasEnsureCaretVisible();
        update();
        return true;
    }
    if (key == Qt::Key_Delete) {
        AliasClearError();
        TextEditOps::DeleteForward(m_alias.Edit());
        m_alias.Edit().preedit.clear();
        m_alias.Edit().caretOn = true;
        AliasEnsureCaretVisible();
        update();
        return true;
    }
    const QString t = ev->text();
    if (!t.isEmpty() && t.at(0).isPrint()) { AliasInputText(t); return true; }
    return true;   /* 模态期吞掉其余按键 */
}

void XjsHostWindow::AliasAskCommit() {
    if (!m_alias.Active()) return;
    if (m_alias.Purpose() == 2) {
        CommitRenameAsk();
        return;
    }
    if (m_alias.Purpose() == 1) {
        /* 添加到收藏的回执（参照 main.cpp 的 WM_INPUT_DONE + TAGCFG_FAV）：空内容与取消同义；
           同句已在收藏里也要有回声，不然用户以为收上了 */
        const QString text = m_alias.Edit().text.trimmed();
        CloseAliasAsk();
        if (!text.isEmpty()) {
            if (AiFavAdd(text)) ShowToastType(Tr(QStringLiteral("收藏.已添加")), 3);
            else ShowToast(Tr(QStringLiteral("收藏.已在收藏中")));
        }
        update();
        return;
    }
    const QVector<int> ids = m_alias.Ids();
    const QString alias = m_alias.Edit().text;   /* 参照输入对话框原样回传；空串才 = 清除别名 */
    CloseAliasAsk();
    int failed = 0;
    bool anyDone = false;
    for (int id : ids) {
        /* 写队列：库忙（搜索/扫描/保存）时排队，不阻塞 UI；排队项落库后由注册表广播清缓存 */
        const Engine::WriteResult w = m_win.Eng().SubmitAlias(id, alias);
        if (w == Engine::WriteResult::Failed) ++failed;
        else if (w == Engine::WriteResult::Done) anyDone = true;
    }
    if (anyDone) m_win.ClearRowCache();   /* 别名已写库，缓存行里的 alias 可能已过期 */
    if (failed > 0) {
        /* 字段未开启已在打开前拦下；这里只剩超长/库忙等写失败，统一按库保存失败回执 */
        m_win.SetErrText(Tr(QStringLiteral("状态栏.数据库保存失败")));
    } else {
        m_win.SetStatusText(Tr(alias.isEmpty() ? QStringLiteral("状态栏.已清除别名")
                                               : QStringLiteral("状态栏.已设置别名")));
    }
    update();
}

void XjsHostWindow::CommitRenameAsk() {
    if (!m_alias.Active() || m_alias.Purpose() != 2) return;
    const int fileId = m_alias.Ids().value(0, -1);
    QString why;
    if (fileId >= 0 && m_win.RenameApply(fileId, m_alias.Edit().text, &why)) {
        CloseAliasAsk();
        return;
    }
    if (why.isEmpty()) why = Fmt(Tr(QStringLiteral("状态栏.重命名失败")), { QStringLiteral("?") });
    m_alias.SetError(why, m_win.WidthDip(), m_win.HeightDip());
    m_alias.Edit().caretOn = true;
    AliasEnsureCaretVisible();
    update();
}

void XjsHostWindow::RenderAliasAsk(QPainter& p) {
    m_alias.Paint(p, m_win.WidthDip(), m_win.HeightDip(), m_win.SkinColors());
}

void XjsHostWindow::AliasAskHoverAt(const QPointF& pt) {
    if (m_alias.HoverAt(pt)) update();
}

bool XjsHostWindow::AliasAskPress(const QPointF& pt, bool shift) {
    if (!m_alias.Active()) return false;
    m_alias.SetPress(0);
    /* 点卡外 = 取消（参照输入对话框“点对话框以外 = 失焦取消”） */
    if (!m_alias.Card().contains(pt)) {
        CloseAliasAsk();
        return true;
    }
    if (m_alias.Input().contains(pt)) {
        const QFontMetricsF fm(App::Get().UiFont(13, QFont::Normal));
        const QRectF tr = m_alias.Input().adjusted(9, 2, -6, -2);
        const int idx = xjs::text::NearestBoundary(m_alias.Edit().text, fm,
                                         pt.x() - tr.left() + m_alias.Edit().scroll);
        if (shift) {
            AliasCaretTo(idx, true);
        } else {
            AliasCaretTo(idx, false);
            m_alias.Edit().anchor = idx;   /* 拖选起点；光标移动前不成立选区 */
        }
        m_alias.SetPress(3);
    } else if (m_alias.Ok().contains(pt)) {
        m_alias.SetPress(1);
    } else if (m_alias.Cancel().contains(pt)) {
        m_alias.SetPress(2);
    }
    update();
    return true;
}

bool XjsHostWindow::AliasAskRelease(const QPointF& pt) {
    if (!m_alias.Active()) return false;
    const int press = m_alias.Press();
    m_alias.SetPress(0);
    if (press == 1 && m_alias.Ok().contains(pt)) { AliasAskCommit(); return true; }
    if (press == 2 && m_alias.Cancel().contains(pt)) { CloseAliasAsk(); return true; }
    if (press == 3) {
        m_alias.Edit().anchor = -1;
        if (m_alias.Edit().selStart >= 0 && m_alias.Edit().selStart == m_alias.Edit().selEnd)
            m_alias.Edit().selStart = m_alias.Edit().selEnd = -1;
    }
    update();
    return true;
}

/* ==================== 搜索模式对话框（参照 xjs_modedlg.cpp） ==================== */

namespace {

/* 历史行右侧的匹配方式说明（参照 XjsMatchModeLabel）：只给钉过的通配/正则，
   跟随窗口模式（-1）不写。它同时进候选过滤串，打「正则」也能把这类历史筛出来。 */
QString TagMatchHint(int match) {
    if (match == 0) return Tr(QStringLiteral("搜索模式.通配符"));
    if (match == 1) return Tr(QStringLiteral("搜索模式.正则表达式"));
    return QString();
}

const char* const kModeTypes[5] = {"wildcard", "regex", "sql", "lua", "lua-exec"};

int ModeTypeIndex(const QString& t) {
    for (int i = 0; i < 5; ++i)
        if (t == QLatin1String(kModeTypes[i])) return i;
    return 0;
}

} // namespace

XjsHostWindow::ModeDlgField* XjsHostWindow::ActiveModeField() {
    return m_modeDlg.Focused();
}

const XjsHostWindow::ModeDlgField* XjsHostWindow::ActiveModeField() const {
    return m_modeDlg.Focused();
}

int XjsHostWindow::ModeDlgFieldAt(const QPointF& pt) const {
    return m_modeDlg.FieldAt(pt);
}

QRectF XjsHostWindow::ModeDlgTextArea(int field) const {
    return m_modeDlg.TextArea(field);
}

void XjsHostWindow::ModeDlgSbGeom(bool horizontal, QRectF* track, QRectF* thumb) const {
    m_modeDlg.SbGeom(horizontal, track, thumb);
}

void XjsHostWindow::ShowModeDlg(bool edit, const QString& id) {
    if (m_alias.Active() || m_del.Active() || m_confirm.Active()) return;
    QString name, desc, tpl;
    int type = 0, scope = 0;
    if (edit) {
        const CustomMode* cm = nullptr;
        for (const CustomMode& m : App::Get().customModes)
            if (m.id == id) { cm = &m; break; }
        if (cm) {
            name = cm->name;
            desc = cm->desc;
            tpl = cm->tpl;
            type = ModeTypeIndex(cm->type);
            scope = cm->scope == 1 ? 1 : 0;
        }
    }
    FocusSearch(false);   /* 模态接管键盘/光标 */
    m_win.SetCaretActive(false);
    SyncCaretBlink();
    if (m_modeDlg.BlinkTimer()) killTimer(m_modeDlg.BlinkTimer());
    m_modeDlg.Open(edit, id, m_session.Name(), name, desc, tpl, type, scope,
                   XjsBlurBackdrop(CaptureModalBackdrop()), m_win.WidthDip(), m_win.HeightDip());
    m_modeDlg.SetBlinkTimer(startTimer(500));
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImQueryAll);
    ApplyHoverCursorAt(ContentPos(mapFromGlobal(QCursor::pos())));
    update();
}

void XjsHostWindow::CloseModeDlg() {
    if (!m_modeDlg.Active()) return;
    if (m_modeDlg.BlinkTimer()) { killTimer(m_modeDlg.BlinkTimer()); m_modeDlg.SetBlinkTimer(0); }
    m_modeDlg.Close();
    m_win.SetCaretActive(isActiveWindow());   /* 关窗后光标回搜索框；窗口失活时不亮 */
    SyncCaretBlink();
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImQueryAll);
    update();
}

void XjsHostWindow::ModeDlgBlinkTick() {
    if (m_modeDlg.BlinkTick()) update();
}

void XjsHostWindow::ModeDlgSelectAll() {
    if (m_modeDlg.SelectAll()) update();
}

void XjsHostWindow::ModeDlgDeleteSelection() {
    m_modeDlg.DeleteSelection();
}

void XjsHostWindow::ModeDlgInputText(const QString& t) {
    if (!m_modeDlg.InputText(t)) return;
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImCursorRectangle);
    update();
}

void XjsHostWindow::ModeDlgSetPreedit(const QString& t) {
    if (!m_modeDlg.SetPreedit(t)) return;
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImCursorRectangle);
    update();
}

void XjsHostWindow::ModeDlgCaretTo(int idx, bool keepSel) {
    if (!m_modeDlg.CaretTo(idx, keepSel)) return;
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImCursorRectangle);
    update();
}

void XjsHostWindow::ModeDlgEnsureCaretVisible() {
    m_modeDlg.EnsureCaretVisible();
}

void XjsHostWindow::ModeDlgDoubleClick(const QPointF& pt) {
    if (m_modeDlg.DoubleClickAt(pt)) update();
}

void XjsHostWindow::ModeDlgEditMenu(const QPoint& globalPos) {
    if (!m_modeDlg.Active() || m_modeDlg.ActiveField() < 0) return;
    const ModeDlgField* f = ActiveModeField();
    const bool sel = f && f->edit.selEnd > f->edit.selStart;
    QVector<MenuItem> items;
    items.push_back({1, Tr(QStringLiteral("编辑菜单.剪切")), QStringLiteral("Ctrl+X"), false, !sel, false, false, MenuIcon::Cut});
    items.push_back({2, Tr(QStringLiteral("编辑菜单.复制")), QStringLiteral("Ctrl+C"), false, !sel, false, false, MenuIcon::Copy});
    items.push_back({3, Tr(QStringLiteral("编辑菜单.粘贴")), QStringLiteral("Ctrl+V"), false, false, false, false, MenuIcon::None});
    items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
    items.push_back({4, Tr(QStringLiteral("编辑菜单.全选")), QStringLiteral("Ctrl+A"), false, f && f->edit.text.isEmpty(), false, false, MenuIcon::None});
    items.push_back({5, Tr(QStringLiteral("通用词.删除")), QStringLiteral("Del"), false, !sel, false, false, MenuIcon::Delete});
    auto* m = XjsMenu::Show(this, globalPos, items, 190);
    m_lastMenu = m;
    m->onActivate = [this](int id) { ModeDlgEditCmd(id); };
}

void XjsHostWindow::ModeDlgEditCmd(int id) {
    if (!m_modeDlg.EditCmd(id)) return;
    if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImCursorRectangle);
    update();
}

bool XjsHostWindow::ModeDlgPress(const QPointF& pt) {
    if (!m_modeDlg.Active()) return false;
    bool close = false, fieldFocused = false;
    if (!m_modeDlg.PressAt(pt, &close, &fieldFocused)) return false;
    if (close) {   /* 点遮罩空白关闭（参照 XjsMdlgMouseDown） */
        CloseModeDlg();
        return true;
    }
    if (fieldFocused) {
        if (m_modeDlg.BlinkTimer()) killTimer(m_modeDlg.BlinkTimer());
        m_modeDlg.SetBlinkTimer(startTimer(500));
        if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImQueryAll);
    }
    update();
    return true;
}

bool XjsHostWindow::ModeDlgRelease(const QPointF& pt) {
    if (!m_modeDlg.Active()) return false;
    ModeDlgCard::Action action = ModeDlgCard::Action::None;
    if (!m_modeDlg.ReleaseAt(pt, &action)) return false;
    if (action == ModeDlgCard::Action::Close) { CloseModeDlg(); return true; }
    if (action == ModeDlgCard::Action::Save) { ModeDlgSave(); return true; }
    if (action == ModeDlgCard::Action::Delete) {
        const QString id = m_modeDlg.EditId();
        auto& list = App::Get().customModes;
        for (int i = 0; i < list.size(); ++i) {
            if (list[i].id != id) continue;
            list.remove(i);
            SaveCustomModes(&App::Get());
            const bool chainChanged = PurgeCustomModeTags(m_win, id);
            CloseModeDlg();
            if (chainChanged) StartSearch(true, false);
            ShowToastType(Tr(QStringLiteral("模式对话框.已删除")), 3);
            return true;
        }
    }
    update();
    return true;
}

void XjsHostWindow::ModeDlgMove(const QPointF& pt) {
    if (m_modeDlg.MoveTo(pt)) update();
}

bool XjsHostWindow::ModeDlgKey(QKeyEvent* ev) {
    const ModeDlgCard::KeyResult r = m_modeDlg.Key(ev);
    if (!r.handled) return false;
    if (r.action == ModeDlgCard::Action::Close) CloseModeDlg();
    else if (r.action == ModeDlgCard::Action::Save) ModeDlgSave();
    update();
    return true;
}

void XjsHostWindow::ModeDlgSave() {
    if (!m_modeDlg.Active()) return;
    const QString name = m_modeDlg.F(0).edit.text.trimmed();
    const QString desc = m_modeDlg.F(1).edit.text.trimmed();
    const QString tpl = m_modeDlg.F(2).edit.text.trimmed();
    if (name.isEmpty()) {
        ShowToast(Tr(QStringLiteral("模式对话框.请输入名称")), false, true);
        m_modeDlg.SetActiveField(0);
        m_modeDlg.F(0).edit.caret = m_modeDlg.F(0).edit.text.size();
        if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImQueryAll);
        update();
        return;
    }
    if (tpl.isEmpty()) {
        ShowToast(Tr(QStringLiteral("模式对话框.请输入模板")), false, true);
        m_modeDlg.SetActiveField(2);
        m_modeDlg.F(2).edit.caret = m_modeDlg.F(2).edit.text.size();
        ModeDlgEnsureCaretVisible();
        if (QInputMethod* im = QGuiApplication::inputMethod()) im->update(Qt::ImQueryAll);
        update();
        return;
    }
    if (m_modeDlg.Editing()) {
        for (CustomMode& cm : App::Get().customModes) {
            if (cm.id != m_modeDlg.EditId()) continue;
            cm.name = name;
            cm.desc = desc;
            cm.type = QLatin1String(kModeTypes[m_modeDlg.Type()]);
            cm.tpl = tpl;
            cm.scope = m_modeDlg.Scope();
            cm.ownerName = m_modeDlg.Scope() == 1 ? m_modeDlg.OwnerName() : QString();
            break;
        }
        CloseModeDlg();
        SaveCustomModes(&App::Get());   /* 原位更新：id 不变，不切换/不主动重搜 */
        /* 标签链里有同名标签：按新模板重搜整链（参照 XjsMdlgSave 的 inChain 分支） */
        for (const InputTag& t : m_win.Tags().items) {
            if (t.dim == TD_CMODE && t.value.compare(name, Qt::CaseInsensitive) == 0) {
                StartSearch(true, false);
                break;
            }
        }
        return;
    }
    /* 新增：头部插入，上限 100 淘汰最旧；id = "m" + 毫秒时间戳 36 进制（参照 XjsMdlgSave） */
    CustomMode cm;
    cm.name = name;
    cm.desc = desc;
    cm.type = QLatin1String(kModeTypes[m_modeDlg.Type()]);
    cm.tpl = tpl;
    cm.scope = m_modeDlg.Scope();
    cm.ownerName = m_modeDlg.Scope() == 1 ? m_modeDlg.OwnerName() : QString();
    {
        wchar_t buf[24];
        quint64 t = quint64(QDateTime::currentMSecsSinceEpoch());
        const wchar_t* digits = L"0123456789abcdefghijklmnopqrstuvwxyz";
        int n = 0;
        do { buf[n++] = digits[t % 36]; t /= 36; } while (t);
        cm.id = QStringLiteral("m") + QString::fromWCharArray(buf, n);
    }
    App::Get().customModes.prepend(cm);
    if (App::Get().customModes.size() > 100) {
        const int removed = App::Get().customModes.size() - 100;
        App::Get().customModes.resize(100);
        ShowToast(Fmt(Tr(QStringLiteral("模式对话框.超上限提示")), {QString::number(removed)}), false, true);
    }
    CloseModeDlg();
    SaveCustomModes(&App::Get());
    /* 添加后把模式名转为搜索框胶囊（不切换全局模式），框内词保留为链尾（参照 XjsMdlgSave 尾段）。
       Lua 执行是"脚本即程序"的单发路径，不进标签链：保存后直接跑一次脚本（与菜单选中同源）。 */
    if (cm.type == QStringLiteral("lua-exec")) {
        m_win.ClearTags();   /* 清链带布局重算（RelayoutForZoom 尺寸没变会早退，不能只靠它） */
        TagsRemoved(0, INT_MAX);
        m_win.RelayoutForZoom();
        StartCustomLuaExec(cm.tpl);
    } else {
        AddCustomModeTag(m_win, cm);
        StartSearch(true);
    }
}

void XjsHostWindow::RenderModeDlg(QPainter& p) {
    m_modeDlg.Paint(p, m_win.WidthDip(), m_win.HeightDip(), m_win.SkinColors());
}

void XjsHostWindow::DevDeleteAskKey(int key, bool shift) {
    if (!m_del.Active()) return;
    QKeyEvent ev(QEvent::KeyPress, key, shift ? Qt::ShiftModifier : Qt::NoModifier);
    keyPressEvent(&ev);
}

void XjsHostWindow::RenderDeleteAsk(QPainter& p) {
    m_del.Paint(p, m_win.WidthDip(), m_win.HeightDip(), m_win.SkinColors());
}
void XjsHostWindow::DeleteAskHoverAt(const QPointF& pt) {
    bool changed = false;
    m_del.HoverAt(pt, &changed);
    if (changed) update();
}

bool XjsHostWindow::DeleteAskPress(const QPointF& pt) {
    return m_del.Press(pt);
}

bool XjsHostWindow::DeleteAskRelease(const QPointF& pt) {
    int action = 0;
    if (!m_del.Release(pt, &action)) return false;
    if (action == 1) DeleteAskCommit();
    else update();
    return true;   /* 模态期间任何点击都吞掉 */
}

void XjsHostWindow::DeleteAskCommit() {
    if (!m_del.Active()) return;
    const bool permanent = m_del.Permanent();
    const QVector<int> ids = m_del.Ids();
    m_del.Close();
    /* 删除后选中落点：抓首个被删行在「当下结果」里的行号与旧行身份（参照 XjsDeleteSelected
       在 SHFileOperation 前记 anchor）。行号现按 FileId 反查，确认期结果集变化也不会指错文件。 */
    m_delLand.Clear();
    if (!ids.isEmpty()) {
        const int firstIdx = m_win.RowOfFileId(ids.first());
        if (firstIdx >= 0)
            m_delLand.Arm(firstIdx, m_win.RowCount(), ids.first(),
                          QDateTime::currentMSecsSinceEpoch());
    }
    int failed = 0;
    for (int id : ids) {
        const QString path = m_win.Eng().PathOf(id);
        if (path.isEmpty()) continue;
        bool ok = false;
        if (permanent) ok = m_win.Eng().IsDirId(id) ? QDir(path).removeRecursively() : QFile::remove(path);
        else ok = QFile::moveToTrash(path);
        if (!ok) ++failed;
    }
    /* 不重查：删除后结果收缩由引擎文件同步更新结果对象 → XJS_RESULT_EVENT_CHANGE →
       RefreshAfterSync 收行并消费删除落点（现有版删除动作本身不提交新查询，同口径）。
       选中集不在这里清：已删行由引擎移出结果，未删行（删除失败/混合选择）保持选中。 */
    if (failed > 0) m_win.SetStatusText(Tr(QStringLiteral("错误.删除失败")));
    update();
}

/* 新手引导：主窗显示 800ms 后自动播（参照 XjsGuideAutoStartTick：
   已"不再提示"/窗口不可见（托盘隐藏启动）不播）；手动菜单重开不改记忆。 */
void XjsHostWindow::StartGuideAutoTimer() {
    if (App::Get().guideDismissed) return;
    QTimer::singleShot(800, this, [this] {
        if (App::Get().guideDismissed || !isVisible() || isMinimized()) return;
        if (QApplication::activePopupWidget()) return;   /* 弹窗菜单开着不播（参照 XjsPopupMenuOpen 闸） */
        if (AskModal()) return;   /* 崩溃确认卡等模态层占着时不叠新手引导 */
        if (m_win.GuideActive()) return;
        GuideStart();
    });
}

void XjsHostWindow::GuideStart() {
    CaptureModalBackdrop();   /* 引导覆盖层的不透明底图（弹层打开前的整窗快照） */
    m_win.GuideStart();
    if (!m_win.GuideActive()) return;
    if (!m_guideAnim.isActive()) m_guideAnim.start();
    update();
}

/* 失焦暗化判据：设置开关开、窗口确实失去激活、且没有自绘菜单/弹层占着激活。
   菜单是独立的 Qt::Popup 顶层窗，部分平台会把 owner 标成失活；那不算"切到别的程序"，
   否则一拉菜单整窗就变暗。 */
bool XjsHostWindow::DimInactiveNow() const {
    if (m_dimPreviewMode > 0) return isVisible();
    if (m_dimPreviewMode < 0) return false;
    if (!m_session.Cfg().dimInactive) return false;
    if (isActiveWindow()) return false;
    if (QApplication::activePopupWidget()) return false;
    /* 焦点仍在本程序（设置窗/插件面板/另一个搜索窗在前台）不算“切到别的程序”：
       macOS 原生窗口在自家子窗激活时不会整体压暗，暗了反而像被禁用。 */
    if (QApplication::activeWindow()) return false;
    return isVisible();
}

/* D-461：把本帧画出来的视口行 ID 留一份快照。下一轮换血时拿它比对就知道“视口里
   有没有行换人”，纯尾部追加（空词全量列表最常见的形态）时不必整窗重画。 */
void XjsHostWindow::SnapshotVisibleRows() {
    const int vf = m_win.VisFirst();
    const int vl = m_win.VisLast();
    m_visFirst = vf;
    m_visLast = vl;
    m_visIds.clear();
    if (vf >= 0 && vl >= vf) {
        m_visIds.resize(vl - vf + 1);
        for (int r = vf; r <= vl; ++r) m_visIds[r - vf] = m_win.IdAt(r);
    }
}

/* 启动时窗口映射前先把首帧画进背缓冲：Windows 映射一个尚未绘制过的窗口会先露出
   默认白底，随后插件启动/首帧绘制还会阻塞事件循环，白屏就会持续到整帧真正画完。
   这里在插件已就绪、窗口未显示时把完整首帧预渲染好，show 后首次 paintEvent 只贴图。 */
void XjsHostWindow::PrepareFirstFrame() {
    if (m_frameValid) return;
    (void)winId();   /* 先落原生窗，确保 DPR/屏幕信息与真正显示时一致 */
    m_win.SetSizeDip(width(), height());
    RefreshStatus();
    m_canvas.Begin(width(), height(), devicePixelRatioF(), UiZoom());
    if (!m_canvas.P().isActive()) return;
    const bool caretWasOn = m_win.CaretOn();
    m_win.SetCaretOn(false);
    PluginHost::Instance().BeginListPaintFrame(m_pluginToken);
    m_win.Paint(m_canvas);
    PluginHost::Instance().EndListPaintFrame(m_pluginToken);
    m_win.SetCaretOn(caretWasOn);
    m_canvas.End();
    m_frameValid = true;
    m_warmFirstFrame = true;
    SnapshotVisibleRows();
}

void XjsHostWindow::ShowPrewarmed() {
    PrepareFirstFrame();
    if (m_frameValid) {
        /* 原生映射先让 DWM 藏着：show 到首次 paintEvent 之间系统还来不及把窗口内容
           合成上屏，不藏会在映射瞬间露出未绘制底色（闪一下）。 */
        xjs::SetWindowCloaked(this, true);
    }
    m_revealAfterFirstFrame = true;
    show();
}

void XjsHostWindow::SetAfterRevealCallback(std::function<void()> cb) {
    m_afterReveal = std::move(cb);
}

void XjsHostWindow::ScheduleRevealAfterFirstFrame() {
    if (!m_revealAfterFirstFrame) return;
    /* 排在本次 paintEvent 之后：Qt 把背缓冲刷新到原生窗再取消 cloak，避免揭出旧内容。 */
    QTimer::singleShot(0, this, [this] {
        if (!m_revealAfterFirstFrame) return;
        m_revealAfterFirstFrame = false;
        xjs::SetWindowCloaked(this, false);
        if (m_afterReveal) {
            auto cb = std::move(m_afterReveal);
            /* 让事件循环先处理新窗口的曝光/合成，再执行插件启动等延后工作。 */
            QTimer::singleShot(0, this, [cb = std::move(cb)]() { cb(); });
        }
    });
}

bool XjsHostWindow::event(QEvent* ev) {
    /* 事件内构建的菜单项/提示/状态文案统一按本窗语言解析；退出作用域自动恢复。 */
    const LangScope ls(m_session.Cfg().language);
    return QWidget::event(ev);
}

void XjsHostWindow::paintEvent(QPaintEvent* ev) {
    NotifyListAreaResizeIfNeeded();
    /* D-453：局部失效（光标相位、状态栏数字、Toast 等）不必整窗重画。
       背缓冲里已有同尺寸整帧时，直接把它按裁剪区贴回 —— 一次 blit 代替 7ms 全量重绘。 */
    const QRect dirty = ev->rect();
    const bool sameCanvas = m_frameValid && m_canvas.WidthDip() == width()
                          && m_canvas.HeightDip() == height();
    /* 预渲染的首帧直接用整图贴回，不再重跑一次 m_win.Paint（那正是首帧最贵的部分）。 */
    if (m_warmFirstFrame && sameCanvas) {
        m_warmFirstFrame = false;
        {
            QPainter fast(this);
            fast.drawImage(0, 0, m_canvas.Image());
            PaintSearchCaret(fast);
        }
        if (m_win.PreviewPending() && !m_previewPoll.isActive()) m_previewPoll.start();
        ScheduleRevealAfterFirstFrame();
        return;
    }
    m_warmFirstFrame = false;
    /* 背缓冲只含“画布内”内容：失焦暗化与灯箱 / 各模态卡 / Toast / 引导都在独立覆盖子控件上，
       不进背缓冲，因此任何局部 update（状态栏、滚动条窄带、光标等）都不会把暗化擦掉。 */
    if (sameCanvas && dirty != rect()) {
        QPainter fast(this);
        fast.setClipRect(dirty);
        fast.drawImage(0, 0, m_canvas.Image());
        PaintSearchCaret(fast);
        ScheduleRevealAfterFirstFrame();
        return;
    }
    m_frameValid = false;     /* 整窗重绘开始即作废旧帧：Begin 失败时局部贴回不能拿旧画面顶上 */
    m_canvas.Begin(width(), height(), devicePixelRatioF(), UiZoom());
    if (!m_canvas.P().isActive()) {
        ScheduleRevealAfterFirstFrame();
        return;
    }

    /* D-453：画布里永远不画搜索框光标（光标由 PaintSearchCaret 按相位补在本窗表面），
       否则背缓冲里会烫一条旧光标，闪烁时还得为它整窗重绘。 */
    const bool caretWasOn = m_win.CaretOn();
    m_win.SetCaretOn(false);
    PluginHost::Instance().BeginListPaintFrame(m_pluginToken);
    m_win.Paint(m_canvas);
    PluginHost::Instance().EndListPaintFrame(m_pluginToken);
    m_win.SetCaretOn(caretWasOn);
    if (m_sideDrag.Dragging() && m_sideDrag.Active()) {
        const int dropIndex = SidebarGroupDropIndex(
            m_win.CurrentLayout(), m_win.PluginSidebar(), m_win.SidebarScroll(),
            m_sideDrag.Point(), m_sideDrag.Key());
        SidebarGroupDragRender(m_canvas.P(), m_win.CurrentLayout(), m_win.SkinColors(),
                               m_win.PluginSidebar(), m_sideDrag.Key(), dropIndex,
                               m_win.SidebarScroll(), m_sideDrag.Point());
    }
    if (m_win.PreviewPending() && !m_previewPoll.isActive()) m_previewPoll.start();
    m_canvas.End();
    QPainter p(this);
    p.drawImage(0, 0, m_canvas.Image());
    m_frameValid = true;      /* 这一帧已完整落在背缓冲里，后续局部失效直接贴回 */
    SnapshotVisibleRows();
    /* 失焦暗化不在窗口表面上画：统一由铺满客户区的 m_dimOverlay 覆盖子控件承载（见 SyncDimOverlay）。 */
    PaintSearchCaret(p);      /* 光标按本帧现算几何补画；失活时 CaretRectInWindow 自回空 */
    /* 首帧已经画进窗口表面；SQL 分组数组（全盘 58 万组约 12–19ms 的释放）和
       路径树图表 12–16ms 都放到下一帧呈现之后，不再挡这一帧的呈现。 */
    if (m_sqlReleasePending || m_aggChartPending)
        QTimer::singleShot(16, this, [this]() { FlushSqlRelease(); });
    ScheduleRevealAfterFirstFrame();
}

namespace {

/* 整窗失焦暗化叠层：挂在主窗下（非 native 透明子控件），统一盖在画布与插件面板之上
   （Toast / 灯箱 / 模态层除外）。鼠标事件完全透传，失焦点击照常落到主窗完成激活。 */
class DimOverlayWidget : public QWidget {
public:
    explicit DimOverlayWidget(QWidget* parent) : QWidget(parent) {
        setObjectName(QStringLiteral("xjsDimOverlay"));
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setAttribute(Qt::WA_TranslucentBackground, true);
        setFocusPolicy(Qt::NoFocus);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(0, 0, 0, dims::kInactiveDimAlpha));
    }
};

} // namespace

void XjsHostWindow::SyncDimOverlay() {
    if (!DimInactiveNow()) {
        if (m_dimOverlay && m_dimOverlay->isVisible()) m_dimOverlay->hide();
        return;
    }
    if (!m_dimOverlay) m_dimOverlay = new DimOverlayWidget(this);
    if (m_dimOverlay->geometry() != rect()) m_dimOverlay->setGeometry(rect());
    if (!m_dimOverlay->isVisible()) m_dimOverlay->show();
    /* Z 序统一走 RaiseHostOverlays 收口：暗化层在插件面板/候选浮层之上、模态与 Toast 之下。
       只此一层：不要另加面板内叠层，否则同一区域叠两次 alpha=56 会明显比别处暗。 */
    RaiseHostOverlays();
}

void XjsHostWindow::DevSetDimMode(int mode) {
    m_dimPreviewMode = mode;
    SyncDimOverlay();
    update();
}

void XjsHostWindow::PluginPanelEnd() {
    /* 先销毁容器：插件 CLOSE 已先删自己的子树；若宿主直接关窗/关预览，
       QPointer 会让插件侧指针自动变空，避免二次 delete。 */
    DestroyPluginPanelWidget();
    m_win.PluginPanelEnd();
    update();
}

QWidget* XjsHostWindow::EnsurePluginPanelWidget() {
    if (!m_win.PluginPanelActive()) return nullptr;
    if (!m_pluginPanelWidget) {
        m_pluginPanelWidget = new QWidget(this);
        m_pluginPanelWidget->setObjectName(QStringLiteral("xjsPluginPanelHost"));
        m_pluginPanelWidget->setAttribute(Qt::WA_StyledBackground, true);
        m_pluginPanelWidget->setAutoFillBackground(false);
        m_pluginPanelWidget->setFocusPolicy(Qt::NoFocus);
        qApp->installEventFilter(this);
    }
    SyncPluginPanelWidgetGeometry();
    m_pluginPanelWidget->show();
    m_pluginPanelWidget->raise();
    SyncDimOverlay();
    RaiseModalOverlay();
    /* 面板打开常发生在布局刚被预览可见性改写的那一拍：此时 CurrentLayout 可能仍是
       旧宽度，直接摆会压在列表上。排队到事件返回后再对一次，保证容器贴住最终预览矩形。 */
    QTimer::singleShot(0, this, [this]() { SyncPluginPanelWidgetGeometry(); });
    return m_pluginPanelWidget;
}

void XjsHostWindow::DestroyPluginPanelWidget() {
    if (!m_pluginPanelWidget) return;
    if (qApp) qApp->removeEventFilter(this);
    m_pluginPanelWidget->hide();
    delete m_pluginPanelWidget;
    m_pluginPanelWidget = nullptr;
    SyncDimOverlay();
}

void XjsHostWindow::SyncPluginPanelWidgetGeometry() {
    if (!m_pluginPanelWidget) return;
    const Layout& L = m_win.CurrentLayout();
    if (!L.previewVisible || L.preview.isEmpty()) {
        m_pluginPanelWidget->hide();
        return;
    }
    /* Layout 是内容 DIP（已除以 UiZoom）；QWidget 子控件要客户区 DIP，乘回去。
       插件收到 RESIZE 时宿主已把容器摆好，插件不用自己 setGeometry。 */
    const qreal z = UiZoom();
    const QRectF body(L.preview.left() + dims::kPreviewResizerW, L.preview.top(),
                      qMax<qreal>(0, L.preview.width() - dims::kPreviewResizerW),
                      L.preview.height());
    if (body.isEmpty()) {
        m_pluginPanelWidget->hide();
        return;
    }
    m_pluginPanelWidget->setGeometry(QRect(qRound(body.left() * z), qRound(body.top() * z),
                                           qMax(1, qRound(body.width() * z)),
                                           qMax(1, qRound(body.height() * z))));
    m_pluginPanelWidget->show();
    SyncDimOverlay();
    RaiseModalOverlay();   /* 模态层若在显示，重新压回面板与暗化层之上 */
}

/* ==================== Toast 通知（右下角卡片栈） ====================
   布局/颜色/动画参数对齐参照实现：右 16 / 底 46 / 间距 10，卡宽夹 [220,360]，
   圆角 12 + 左/下一条 2px 类型色带（底边按剩余时长收缩），进场 .24s 右滑 28px+scale .96，
   离场 .18s 反向；复制/关闭按钮悬停 rowHover 底 + 图标提亮，点击复制后绿勾 1.2s。 */
namespace {

constexpr qreal kToastLineH = 19.4;

qreal ToastBezier(qreal t, qreal x1, qreal y1, qreal x2, qreal y2) {
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    auto bez = [](qreal u, qreal a, qreal b) {
        const qreal v = 1 - u;
        return 3 * v * v * u * a + 3 * v * u * u * b + u * u * u;
    };
    qreal lo = 0, hi = 1, u = t;
    for (int i = 24; i--;) {
        u = (lo + hi) / 2;
        if (bez(u, x1, x2) < t) lo = u;
        else hi = u;
    }
    return bez(u, y1, y2);
}

QColor ToastTypeColor(int type, const Skin& s) {
    switch (type) {
        case 1: return QColor(0xef, 0x44, 0x44);
        case 2: return QColor(0xf5, 0x9e, 0x0b);
        case 3: return QColor(0x10, 0xb9, 0x81);
        default: return s.accent;
    }
}

int ToastWrapLines(const QFont& f, const QString& text, qreal width) {
    if (text.isEmpty()) return 1;
    QTextLayout tl(text, f);
    QTextOption opt;
    opt.setWrapMode(QTextOption::WrapAnywhere);
    tl.setTextOption(opt);
    tl.beginLayout();
    int n = 0;
    for (;;) {
        QTextLine line = tl.createLine();
        if (!line.isValid()) break;
        line.setLineWidth(width);
        ++n;
    }
    tl.endLayout();
    return qMax(1, n);
}

void ToastDrawText(QPainter& p, const QFont& f, const QString& text, qreal x, qreal y, qreal width,
                   const QColor& color) {
    if (text.isEmpty()) return;
    p.save();
    p.setFont(f);
    p.setPen(color);
    const QFontMetricsF fm(f);
    if (fm.horizontalAdvance(text) <= width) {
        p.drawText(QPointF(x, y + 14.6), text);
    } else {
        QTextLayout tl(text, f);
        QTextOption opt;
        opt.setWrapMode(QTextOption::WrapAnywhere);
        tl.setTextOption(opt);
        tl.beginLayout();
        QVector<QPair<int, int>> spans;
        for (;;) {
            QTextLine line = tl.createLine();
            if (!line.isValid()) break;
            line.setLineWidth(width);
            spans.push_back({line.textStart(), line.textLength()});
        }
        tl.endLayout();
        for (int i = 0; i < spans.size(); ++i) {
            const QString seg = text.mid(spans[i].first, spans[i].second);
            p.drawText(QPointF(x, y + 14.6 + i * kToastLineH), seg);
        }
    }
    p.restore();
}

/* 类型图标 18px（16 单位 viewBox 逐路径描边） */
void ToastDrawIcon(QPainter& p, const QPointF& center, int type, const QColor& color) {
    auto P = [&](qreal vx, qreal vy) {
        return QPointF(center.x() + (vx - 8) * 18.0 / 16.0, center.y() + (vy - 8) * 18.0 / 16.0);
    };
    const qreal w = 1.4 * 18.0 / 16.0;
    const qreal wChk = 1.5 * 18.0 / 16.0;
    p.save();
    p.setBrush(Qt::NoBrush);
    auto seg = [&](qreal x1, qreal y1, qreal x2, qreal y2, qreal sw) {
        p.setPen(QPen(color, sw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(P(x1, y1), P(x2, y2));
    };
    switch (type) {
        case 1:
            p.setPen(QPen(color, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawEllipse(center, 6.5, 6.5);
            seg(5.8, 5.8, 10.2, 10.2, w);
            seg(10.2, 5.8, 5.8, 10.2, w);
            break;
        case 2:
            seg(8, 2, 1.8, 13, w);
            seg(1.8, 13, 14.2, 13, w);
            seg(14.2, 13, 8, 2, w);
            seg(8, 6.2, 8, 9.2, w);
            seg(8, 11.6, 8, 11.9, w);
            break;
        case 3:
            p.setPen(QPen(color, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawEllipse(center, 6.5, 6.5);
            seg(5, 8.3, 7.2, 10.5, wChk);
            seg(7.2, 10.5, 11, 6, wChk);
            break;
        default:
            p.setPen(QPen(color, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawEllipse(center, 6.5, 6.5);
            seg(8, 7.4, 8, 11, w);
            seg(8, 5.2, 8, 5.5, w);
            break;
    }
    p.restore();
}

/* 按钮小图标 11px（12 单位 viewBox）：kind 0=关闭 1=复制 2=已复制对勾 */
void ToastDrawBtnIcon(QPainter& p, const QPointF& center, int kind, const QColor& color) {
    auto P = [&](qreal vx, qreal vy) {
        return QPointF(center.x() + (vx - 6) * 11.0 / 12.0, center.y() + (vy - 6) * 11.0 / 12.0);
    };
    const qreal w = 1.3 * 11.0 / 12.0;
    const qreal wX = 1.5 * 11.0 / 12.0;
    const qreal wD = 1.8 * 11.0 / 12.0;
    p.save();
    p.setBrush(Qt::NoBrush);
    auto seg = [&](qreal x1, qreal y1, qreal x2, qreal y2, qreal sw) {
        p.setPen(QPen(color, sw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(P(x1, y1), P(x2, y2));
    };
    if (kind == 1) {
        p.setPen(QPen(color, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawRoundedRect(QRectF(P(3.6, 3.6), P(9.2, 9.2)), 1.0, 1.0);
        seg(8.6, 2, 3.1, 2, w);
        seg(3.1, 2, 2, 3.1, w);
        seg(2, 3.1, 2, 8.6, w);
    } else if (kind == 2) {
        seg(2.5, 6.5, 4.9, 8.9, wD);
        seg(4.9, 8.9, 9.5, 3.5, wD);
    } else {
        seg(3, 3, 9, 9, wX);
        seg(9, 3, 3, 9, wX);
    }
    p.restore();
}

}   // namespace

/* 一句话没读懂时给用户一句原文，不改变查询与结果集 */
void XjsHostWindow::ShowToast(const QString& text, bool err, bool warn) {
    ShowToastType(text, err ? 1 : (warn ? 2 : 0));
}

/* type 走本窗 ToastState 口径：0=info 1=error 2=warn 3=success */
void XjsHostWindow::ShowToastType(const QString& text, int type) {
    type = qBound(0, type, 3);
    /* 宿主不可见（收托盘/最小化）时，窗内 Toast 等于没提示；走系统托盘通知。
       参照 xjs_toast.cpp 的同一条可见性判据；托盘不可用则保持原窗内路径。 */
    if (!isVisible() && TrayService::Instance().IsVisible()) {
        const int trayType = (type == 1) ? 2 : (type == 2 ? 1 : 0);
        TrayService::Instance().ShowMessage(text, trayType, 2200);
        return;
    }
    const QRect oldR = ToastDirtyPx();
    m_toast.Show(text, type, QDateTime::currentMSecsSinceEpoch());
    if (!m_toastTimer.isActive()) m_toastTimer.start();
    SyncToastOverlay();
    if (isVisible() && !isMinimized()) update(oldR.united(ToastDirtyPx()));
}

/* 卡片栈几何：从左旧到右新，末尾（最新）贴右下锚点，向上叠；命中与绘制共用这一份 */
QVector<XjsHostWindow::ToastGeom> XjsHostWindow::ToastGeoms() const {
    QVector<ToastGeom> out;
    const int n = m_toast.Count();
    if (n <= 0) return out;
    out.resize(n);
    const QFont tf = App::Get().UiFont(12.5, QFont::Normal);
    const QFontMetricsF fm(tf);
    const qreal w = m_win.WidthDip(), h = m_win.HeightDip();
    qreal y = h - 46;
    for (int i = n - 1; i >= 0; --i) {
        const QString& text = m_toast.At(i).text;
        const qreal natural = fm.horizontalAdvance(text);
        const qreal cw = qBound<qreal>(220, 112 + natural, 360);
        const qreal textW = cw - 112;
        const int lines = (natural > textW) ? ToastWrapLines(tf, text, textW) : 1;
        const qreal ch = 11 + lines * kToastLineH + 14;
        const qreal x1 = w - 16 - cw;
        const qreal y1 = y - ch;
        out[i].card = QRectF(x1, y1, cw, ch);
        out[i].close = QRectF(x1 + cw - 10 - 20, y1 + 11, 20, 20);
        out[i].copy = QRectF(out[i].close.left() - 10 - 20, out[i].close.top(), 20, 20);
        y = y1 - 10;
    }
    return out;
}

int XjsHostWindow::ToastHitAt(const QPointF& pt, int* btn) const {
    if (btn) *btn = 0;
    if (!m_toast.Visible()) return -1;
    const QVector<ToastGeom> geoms = ToastGeoms();
    for (int i = 0; i < geoms.size(); ++i) {
        if (!geoms[i].card.contains(pt)) continue;
        if (btn) *btn = geoms[i].copy.contains(pt) ? 1 : (geoms[i].close.contains(pt) ? 2 : 0);
        return i;
    }
    return -1;
}

QRectF XjsHostWindow::ToastUnionDip() const {
    if (!m_toast.Visible()) return QRectF();
    const QVector<ToastGeom> geoms = ToastGeoms();
    if (geoms.isEmpty()) return QRectF();
    QRectF u = geoms[0].card;
    for (int i = 1; i < geoms.size(); ++i) u = u.united(geoms[i].card);
    /* 进场/离场向右扫 28 且缩到 .96，右缘留足余量；左/上/下略扩防抗锯齿残边 */
    return u.adjusted(-4, -4, 30, 4);
}

QRect XjsHostWindow::ToastDirtyPx() const {
    const QRectF u = ToastUnionDip();
    if (u.isEmpty()) return QRect();
    const qreal z = UiZoom();
    const QRect r = QRectF(u.left() * z, u.top() * z, u.width() * z, u.height() * z).toAlignedRect();
    return r.adjusted(-1, -1, 1, 1).intersected(rect());
}

void XjsHostWindow::ToastTick() {
    if (!m_toast.Visible()) {
        m_toastTimer.stop();
        if (m_toastOverlay) m_toastOverlay->hide();
        return;
    }
    const QRect oldR = ToastDirtyPx();
    const bool any = m_toast.Tick(QDateTime::currentMSecsSinceEpoch());
    const QRect newR = ToastDirtyPx();
    if (!any) m_toastTimer.stop();
    SyncToastOverlay();
    if (isVisible() && !isMinimized()) {
        const QRect u = oldR.united(newR);
        if (!u.isEmpty()) update(u);
    } else if (!any) {
        update();
    }
}

/* ==================== 全窗模态层覆盖子控件 ====================
   删除/确认/别名/模式卡、新手引导、灯箱原先画在宿主画布/窗表面里，右侧插件预览面板是
   宿主内真实子控件，永远压在宿主自绘内容之上。这里统一改由原生子控件承载：show+raise
   即压过任何插件面板（含自带原生子窗的第三方），绘制与鼠标事件回调宿主原有分支，
   键盘/IME/光标闪烁仍由宿主焦点处理（覆盖层 NoFocus，不抢焦点）。 */

bool XjsHostWindow::ModalOverlayActive() const {
    return m_win.GuideActive() || m_modeDlg.Active() || m_alias.Active() ||
           m_props.Active() || m_confirm.Active() || m_del.Active() || m_lb.Active();
}

void XjsHostWindow::RaiseModalOverlay() {
    if (m_modalOverlay && m_modalOverlay->isVisible()) m_modalOverlay->raise();
    if (m_toastOverlay && m_toastOverlay->isVisible()) m_toastOverlay->raise();
}

QPixmap XjsHostWindow::CaptureModalBackdrop() {
    m_modalBackdrop = grab();
    return m_modalBackdrop;
}

void XjsHostWindow::PaintModalOverlay(QPainter& p) {
    const LangScope ls(m_session.Cfg().language);
    /* 原生子窗不透明：先铺满打开前整窗快照（卡片自带模糊底，引导/灯箱叠在其上） */
    if (!m_modalBackdrop.isNull())
        p.drawPixmap(QRectF(0, 0, width(), height()), m_modalBackdrop,
                     QRectF(m_modalBackdrop.rect()));
    else
        p.fillRect(rect(), m_win.SkinColors().bg1);
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const qreal W = m_win.WidthDip(), H = m_win.HeightDip(), z = UiZoom();
    if (m_del.Active() || m_confirm.Active() || m_alias.Active() || m_modeDlg.Active()
        || m_props.Active() || m_win.GuideActive()) {
        p.save();
        p.scale(z, z);
        if (m_del.Active()) m_del.Paint(p, W, H, m_win.SkinColors());
        if (m_confirm.Active()) m_confirm.Paint(p, W, H, m_win.SkinColors());
        if (m_alias.Active()) m_alias.Paint(p, W, H, m_win.SkinColors());
        if (m_modeDlg.Active()) m_modeDlg.Paint(p, W, H, m_win.SkinColors());
        if (m_props.Active()) RenderPropertiesCard(p);
        if (m_win.GuideActive()) m_win.GuideRender(p);
        p.restore();
    }
    if (m_lb.Active()) PaintLightbox(p);
    /* Toast 原在独立透明子控件里（盖住插件面板）；覆盖层是原生子窗会压住它，这里补画同一份 */
    if (m_toast.Visible()) PaintToast(p);
    p.restore();
}

void XjsHostWindow::update() {
    SyncModalOverlay();
    QWidget::update();
}

void XjsHostWindow::update(const QRect& r) {
    SyncModalOverlay();
    QWidget::update(r);
}

void XjsHostWindow::SyncModalOverlay() {
    if (m_overlaySyncing) return;
    m_overlaySyncing = true;
    struct SyncGuard {
        bool& b;
        ~SyncGuard() { b = false; }
    } guard{m_overlaySyncing};
    const bool want = ModalOverlayActive() || m_modalOverlayDown;
    if (!want) {
        if (m_modalOverlay && m_modalOverlay->isVisible()) m_modalOverlay->hide();
        if (!m_modalBackdrop.isNull()) m_modalBackdrop = QPixmap();   /* 弹层收起即释放整窗快照 */
        return;
    }
    if (!m_modalOverlay) {
        auto* ov = new ModalOverlayWidget(this);
        m_modalOverlay = ov;
        ov->onPaint = [this](QPainter& p) { PaintModalOverlay(p); };
        ov->onPress = [this](QMouseEvent* e) {
            m_modalOverlayDown = true;
            setFocus(Qt::MouseFocusReason);   /* 覆盖层不抢焦点：键盘/IME 始终归宿主模态分支 */
            mousePressEvent(e);
            SyncModalOverlay();
        };
        ov->onMove = [this](QMouseEvent* e) {
            /* 点外取消已在按下时收掉模态：等待松开期间的移动/松开不能落到下层列表或插件面板 */
            if (!ModalOverlayActive()) { e->accept(); return; }
            mouseMoveEvent(e);
        };
        ov->onRelease = [this](QMouseEvent* e) {
            m_modalOverlayDown = false;
            if (ModalOverlayActive())
                mouseReleaseEvent(e);
            else
                e->accept();
            SyncModalOverlay();
        };
        ov->onDblClick = [this](QMouseEvent* e) {
            if (ModalOverlayActive()) mouseDoubleClickEvent(e);
            else e->accept();
            SyncModalOverlay();
        };
        ov->onWheel = [this](QWheelEvent* e) {
            if (ModalOverlayActive()) wheelEvent(e);
            else e->accept();
        };
        ov->onContextMenu = [this](QContextMenuEvent* e) {
            if (ModalOverlayActive()) contextMenuEvent(e);
            else e->accept();
            SyncModalOverlay();
        };
    }
    const QRect r = rect();
    if (m_modalOverlay->geometry() != r) m_modalOverlay->setGeometry(r);
    const bool wasVisible = m_modalOverlay->isVisible();
    if (!wasVisible) {
        m_modalOverlay->show();
        RaiseModalOverlay();
    }
    m_modalOverlay->update();
}

void XjsHostWindow::SyncToastOverlay() {
    if (!m_toastOverlay) {
        auto* ov = new ToastOverlayWidget(this);
        m_toastOverlay = ov;
        ov->onPaint = [this, ov](QPainter& p) {
            p.translate(-ov->x(), -ov->y());
            PaintToast(p);
        };
        ov->onPress = [this, ov](QMouseEvent* e) {
            const QPointF hp = QPointF(ov->x(), ov->y()) + e->position();
            if (e->button() == Qt::LeftButton && ToastPressWidget(hp)) {
                setCursor(Qt::ArrowCursor);
                e->accept();
            } else {
                e->ignore();
            }
        };
        ov->onMove = [this, ov](QMouseEvent* e) {
            const QPointF hp = QPointF(ov->x(), ov->y()) + e->position();
            if (e->buttons() != Qt::NoButton) {
                e->accept();
                return;
            }
            if (ToastHoverWidget(hp)) {
                setCursor(Qt::ArrowCursor);
                e->accept();
            } else {
                e->ignore();
            }
        };
        ov->onRelease = [this, ov](QMouseEvent* e) {
            const QPointF hp = QPointF(ov->x(), ov->y()) + e->position();
            if (e->button() == Qt::LeftButton && ToastReleaseWidget(hp)) {
                e->accept();
            } else {
                e->ignore();
            }
        };
        ov->onDblClick = [this, ov](QMouseEvent* e) {
            const QPointF hp = QPointF(ov->x(), ov->y()) + e->position();
            if (e->button() == Qt::LeftButton && ToastDoubleWidget(hp)) {
                e->accept();
            } else {
                e->ignore();
            }
        };
        ov->onLeave = [this] {
            if (m_toast.ClearHover() && m_toastOverlay && m_toastOverlay->isVisible())
                m_toastOverlay->update();
        };
    }
    if (!m_toast.Visible()) {
        if (m_toastOverlay->isVisible()) m_toastOverlay->hide();
        return;
    }
    const QRect g = ToastDirtyPx();
    if (g.isEmpty()) {
        if (m_toastOverlay->isVisible()) m_toastOverlay->hide();
        return;
    }
    if (m_toastOverlay->geometry() != g) m_toastOverlay->setGeometry(g);
    if (!m_toastOverlay->isVisible()) {
        m_toastOverlay->show();
        m_toastOverlay->raise();
    }
    m_toastOverlay->update();
}

bool XjsHostWindow::ToastPressWidget(const QPointF& hostPos) {
    int tb = 0;
    if (ToastHitAt(ContentPos(hostPos), &tb) < 0) return false;
    if (m_win.RenameActive()) {
        if (!m_win.RenameFinish(true)) return true;
        update();
    }
    if (m_win.IsEditingTag()) {
        CommitTagEdit(false);
        update();
    }
    if (m_win.SearchFocused()) {
        FocusSearch(false);
        FlushHistory();
    }
    m_toastPressed = true;
    return true;
}

bool XjsHostWindow::ToastHoverWidget(const QPointF& hostPos) {
    int tb = 0;
    const int hit = ToastHitAt(ContentPos(hostPos), &tb);
    const bool changed = (hit >= 0) ? m_toast.SetHover(hit, tb) : m_toast.ClearHover();
    if (changed) {
        if (m_toastOverlay && m_toastOverlay->isVisible()) m_toastOverlay->update();
        else if (isVisible()) update(ToastDirtyPx());
    }
    return hit >= 0;
}

bool XjsHostWindow::ToastReleaseWidget(const QPointF& hostPos) {
    if (!m_toastPressed) return false;
    m_toastPressed = false;
    int tb = 0;
    const int hit = ToastHitAt(ContentPos(hostPos), &tb);
    if (hit >= 0 && tb > 0) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (tb == 2) {
            m_toast.Dismiss(hit, now);
        } else if (tb == 1 && m_toast.MarkCopied(hit, now)) {
            QGuiApplication::clipboard()->setText(m_toast.At(hit).text);
        }
        if (m_toastOverlay && m_toastOverlay->isVisible()) m_toastOverlay->update();
        else update(ToastDirtyPx());
    }
    return true;
}

bool XjsHostWindow::ToastDoubleWidget(const QPointF& hostPos) {
    int tb = 0;
    if (ToastHitAt(ContentPos(hostPos), &tb) < 0) return false;
    m_toastPressed = true;
    return true;
}

/* 大批量文件操作温馨提示：与参照同阈值，非模态、不拦操作；纯文本复制名称/路径不经过这里。 */
void XjsHostWindow::WarnBulkSelection(int n) {
    if (n <= kXjsBulkWarnN) return;
    ShowToast(Fmt(Tr(QStringLiteral("提示.选中文件过多")), {NumText(n)}), false, true);
}

/* 文件剪贴板唯一写入口：复制/剪切都走这里；剪切额外登记当前选中行做灰显。
   写完记剪贴板令牌，自写期间的 changed/dataChanged 不据此误清。 */
void XjsHostWindow::SetFileClipboard(const QStringList& paths, bool cut) {
    if (paths.isEmpty()) return;   /* 参照 XjsCopyFilesToClipboard：无可复制路径直接返回 */
    WarnBulkSelection(paths.size());
    const QString clipText = paths.join(QLatin1Char('\n'));
    if (cut) m_win.SetCutRows(m_win.SelectedRows());
    QList<QUrl> urls;
    for (const QString& p : paths) urls << QUrl::fromLocalFile(p);
    auto* mime = new QMimeData;
    mime->setUrls(urls);
    mime->setText(clipText);
    /* 先立自写闸门：setMimeData 可能同步发 changed/dataChanged；令牌在写完后取，
       之后外部进程（哪怕写回同一串文本）令牌必变，监听器据此清剪切灰显。 */
    s_clipGate.selfWrite = true;
    s_clipGate.token = 0;
    QGuiApplication::clipboard()->setMimeData(mime);
    s_clipGate.token = ClipboardWriteToken();
    s_clipGate.selfWrite = false;
    update();
}

void XjsHostWindow::PaintToast(QPainter& p) {
    if (!m_toast.Visible()) return;
    const LangScope ls(m_session.Cfg().language);
    const Skin& s = m_win.SkinColors();
    const QFont tf = App::Get().UiFont(12.5, QFont::Normal);
    const QVector<ToastGeom> geoms = ToastGeoms();
    if (geoms.size() != m_toast.Count()) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    p.save();
    p.scale(UiZoom(), UiZoom());
    p.setRenderHint(QPainter::Antialiasing, true);
    for (int i = 0; i < geoms.size(); ++i) {
        const ToastItem& t = m_toast.At(i);
        const QRectF c = geoms[i].card;
        qreal e = 1, alpha = 1;
        if (t.leaving) {
            e = ToastBezier(qBound<qreal>(0, (now - t.leaveStartMs) / 180.0, 1), 0.25, 0.1, 0.25, 1);
            alpha = 1 - e;
        } else {
            e = ToastBezier(qBound<qreal>(0, (now - t.startMs) / 240.0, 1), 0.21, 1.02, 0.55, 1);
            alpha = e;
        }
        if (alpha <= 0.001) continue;
        const qreal dx = 28 * (1 - e);
        const qreal sc = 0.96 + 0.04 * e;
        const qreal cx = c.center().x(), cy = c.center().y();
        const QColor tc = ToastTypeColor(t.type, s);
        const qreal used = qreal((t.leaving ? t.leaveStartMs : now) - t.startMs);
        qreal frac = 1 - used / t.durationMs;
        frac = qBound<qreal>(0, frac, 1);

        p.save();
        p.setOpacity(qBound<qreal>(0, alpha, 1));
        p.translate(cx + dx, cy);
        p.scale(sc, sc);
        p.translate(-cx, -cy);

        QPainterPath cardPath;
        cardPath.addRoundedRect(c, 12, 12);
        p.setPen(QPen(s.border, 1));
        p.setBrush(s.panel);
        p.drawPath(cardPath);

        /* 等宽环带 ∖ 内缩同宽圆角 = 左+底一条连续色带；底边按剩余时长线性收缩 */
        const qreal band = 2;
        QPainterPath inner;
        inner.addRoundedRect(c.adjusted(band, band, -band, -band), 10, 10);
        QPainterPath ring = cardPath.subtracted(inner);
        qreal bandEnd = c.left() + c.width() * frac;
        if (bandEnd < c.left() + 12) bandEnd = c.left() + 12;
        QPainterPath clip;
        /* 三段裁剪矩形有重叠，默认奇偶填充会把重叠处（左上/左下转角）挖成空洞造成断点 */
        clip.setFillRule(Qt::WindingFill);
        clip.addRect(QRectF(c.left(), c.top(), band, c.height()));
        clip.addRect(QRectF(c.left(), c.top(), 12, 12));
        clip.addRect(QRectF(c.left(), c.bottom() - 12, qMax<qreal>(12, bandEnd - c.left()), 12));
        p.save();
        p.setClipPath(clip, Qt::IntersectClip);
        p.fillPath(ring, tc);
        p.restore();

        ToastDrawIcon(p, QPointF(c.left() + 14 + 9, c.top() + 12 + 9), t.type, tc);
        ToastDrawText(p, tf, t.text, c.left() + 42, c.top() + 11, c.width() - 112, s.text);

        const bool hovCopy = (m_toast.HoverIdx() == i && m_toast.HoverBtn() == 1);
        const bool hovClose = (m_toast.HoverIdx() == i && m_toast.HoverBtn() == 2);
        if (hovCopy) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.rowHover);
            p.drawRoundedRect(geoms[i].copy, 5, 5);
        }
        if (hovClose) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.rowHover);
            p.drawRoundedRect(geoms[i].close, 5, 5);
        }
        const QPointF copyCenter = geoms[i].copy.center();
        const QPointF closeCenter = geoms[i].close.center();
        if (t.copied && now - t.copiedAtMs < 1200) {
            ToastDrawBtnIcon(p, copyCenter, 2, QColor(0x10, 0xb9, 0x81));
        } else {
            ToastDrawBtnIcon(p, copyCenter, 1, hovCopy ? s.text : s.textFaint);
        }
        ToastDrawBtnIcon(p, closeCenter, 0, hovClose ? s.text : s.textFaint);
        p.restore();
    }
    p.restore();
}

/* ==================== 图片灯箱 ==================== */

void XjsHostWindow::OpenLightbox() {
    const XjsSearchWindow::PreviewData& d = m_win.PreviewCurrent();
    if (!d.isImage || d.isAudio || d.isVideo || d.image.isNull()) return;
    m_lbCloseMs = 0;
    CaptureModalBackdrop();   /* 灯箱覆盖层的不透明底图（打开前的整窗快照，含插件面板） */
    /* 先用面板图立即开灯箱；原图交给 PreviewService 工作线程解码，完成后再替换。
       大图/网络盘不会再同步读完才弹灯箱。 */
    m_lb.Open(d.image, m_win.PreviewRot());
    const quint64 owner = reinterpret_cast<quintptr>(this);
    /* 请求代号全局递增（不只每窗自增）：窗口析构后地址被新窗复用时，
       旧线程的结果不会因 owner 相同、key 又从 1 开始而误落到新窗。 */
    static quint64 s_lbKeySeq = 0;
    const quint64 key = ++s_lbKeySeq;
    m_lb.SetFullRequest(key);
    PreviewService::Instance().RequestFullImage(owner, key, d.rd.path);
    auto* timer = new QTimer(this);
    timer->setInterval(30);
    connect(timer, &QTimer::timeout, this, [this, timer, owner, key] {
        QImage full;
        if (PreviewService::Instance().TakeFullImage(owner, key, &full)) {
            timer->stop();
            timer->deleteLater();
            if (!full.isNull() && m_lb.Active() && key == m_lb.FullRequest())
                m_lb.ReplaceImage(full);
            SyncModalOverlay();    /* 真图替换后同步覆盖层内容 */
            repaint();
            return;
        }
        if (!m_lb.Active() || key != m_lb.FullRequest()) {
            timer->stop();
            timer->deleteLater();
        }
    });
    timer->start();
    SyncModalOverlay();                 /* 灯箱是模态层：先让覆盖子控件显出来 */
    repaint();                          /* 模态换层：一次同步整幅重画，避免只刷到工具条带 */
}

void XjsHostWindow::CloseLightbox() {
    if (!m_lb.Active()) return;
    PreviewService::Instance().CancelFullImage(reinterpret_cast<quintptr>(this));
    m_lb.Close();
    unsetCursor();
    update();
}

int XjsHostWindow::LightboxHit(const QPointF& pt) const {
    return m_lb.Hit(pt);
}

void XjsHostWindow::LightboxRun(int cmd) {
    const int rotate = m_lb.Run(cmd);
    if (rotate) {
        m_win.RotatePreview(rotate);       /* 左旋/右旋：预览面板同步跟随 */
        m_lb.SetRotation(m_win.PreviewRot());
    }
    update();
}

void XjsHostWindow::PaintLightbox(QPainter& p) {
    m_lb.Paint(p, UiZoom(), m_win.WidthDip(), m_win.HeightDip(), m_win.SkinColors());
}

bool XjsHostWindow::LightboxMousePress(const QPointF& pt) {
    bool close = false;
    if (!m_lb.Press(pt, &close)) return false;
    if (close) {
        m_lbCloseMs = QDateTime::currentMSecsSinceEpoch();   /* 记关闭时刻/落点供连击第二击吞掉 */
        m_lbClosePt = pt;
        CloseLightbox();                   /* 点工具条外任意处/图面外 = 关闭 */
    } else if (m_lb.Dragging()) {
        setCursor(Qt::ClosedHandCursor);
    }
    return true;
}

void XjsHostWindow::LightboxMouseRelease(const QPointF& pt) {
    const bool wasDrag = m_lb.Dragging();
    int cmd = 0;
    bool close = false;
    if (!m_lb.Release(pt, &cmd, &close)) {
        if (wasDrag) unsetCursor();
        return;
    }
    if (wasDrag) unsetCursor();
    if (cmd) LightboxRun(cmd);
    if (close) {
        m_lbCloseMs = QDateTime::currentMSecsSinceEpoch();   /* 图面原地点击关闭同样记连击落点 */
        m_lbClosePt = pt;
        CloseLightbox();
    } else update();
}

/* ==================== 菜单（现有版 xjs_menus.cpp 四套） ==================== */

void XjsHostWindow::RefreshSortState() {
    Engine& eng = m_win.Eng();
    const QString f = eng.SortField();
    /* 引擎新建结果对象未显式落排序时读回空 → 保留档案里的排序字段（首轮已在查询前下发） */
    if (!f.isEmpty() || m_win.SortField().isEmpty()) m_win.SetSortState(f, eng.SortAsc());
}

void XjsHostWindow::ApplySortColumn(int col) {
    const Layout& L = m_win.CurrentLayout();
    const ColumnGeom g = ColumnsGeometry(L, m_win.Columns(), m_win.VScrollVisible(),
                                         m_win.PreviewVisible(), m_win.HScroll());
    if (col < 0 || col >= g.n) return;
    const ColSpec* c = g.cols[col];
    if (!c->sortField) return;
    const QString field = QString::fromUtf8(c->sortField);

    /* 目录树：表头排序 = **同级兄弟重排**（名称/份数/合计大小/最近修改），不重跑 SQL、不动展开态。
       名称是可排的（目录树按字母/自然序看最顺手），平铺聚合树没有这一档。 */
    if (m_dir.Active()) {
        const bool nameSort = field == QStringLiteral("文件名");
        const bool countSort = c->dyn;
        const bool sizeSort = field == QStringLiteral("文件大小");
        const bool timeSort = field == QStringLiteral("修改时间");
        if (!nameSort && !countSort && !sizeSort && !timeSort) {
            m_win.SetErrText(Tr(QStringLiteral("列.聚合不可排序")));
            update();
            return;
        }
        const int key = nameSort ? 0 : (countSort ? 1 : (sizeSort ? 2 : 3));
        /* 换键：名称默认升序、其余三列默认降序（看最大的/最新的先）；同键再点翻转 */
        const bool asc = (key == m_dir.SortKey()) ? !m_dir.SortAsc() : (key == 0);
        ApplyDirSort(key, asc);
        return;
    }

    /* 聚合树：表头排序是**对本窗组行**重排（现有版 XjsSqlAggSortTree 同义），
       不重跑 SQL；组号顺序由 AggregationView 持有，展开态按组号继续成立。 */
    if (m_agg.HasGroups()) {
        /* 聚合结果只有“统计结果（组内项数）”和“大小（组合计）”两列可排；
           其余列给状态栏一句话，不做无声落空（参照 xjs_list.cpp:2666-2682）。 */
        const bool countSort = c->dyn;
        const bool sizeSort = field == QStringLiteral("文件大小");
        if (!countSort && !sizeSort) {
            m_win.SetErrText(Tr(QStringLiteral("列.聚合不可排序")));
            update();
            return;
        }
        const bool asc = (field == m_agg.SortField()) ? !m_agg.SortAsc() : false;
        if (countSort) m_agg.SortByCount(asc);
        else m_agg.SortBySize(asc);
        m_agg.SetSortState(field, asc);
        m_win.SetSortState(field, asc);
        const int oldScroll = m_win.ScrollTop();
        RebuildAggList(-1);
        m_win.SetScroll(oldScroll);
        update();
        return;
    }

    if (c->dyn) return;   /* 非聚合态统计列不参与引擎排序（现有版同口径） */
    Engine& eng = m_win.Eng();
    const QString cur = eng.SortField();
    bool asc;
    if (!cur.isEmpty() && cur == field) asc = !eng.SortAsc();       /* 同列再点翻转 */
    else asc = (field == QStringLiteral("文件名"));                  /* 换列：名称升序，其余降序 */
    if (m_run.Running() && m_run.Fingerprint() >= 0) eng.CancelSearch(m_run.Fingerprint());
    eng.SetSortField(field, asc);
    RefreshSortState();
    /* 排序只在下一次查询生效（引擎约定）：立刻重搜（程序重跑，不进历史） */
    StartSearch(true, false);
    update();
}

XjsHostWindow* XjsHostWindow::OpenNewWindow() {
    return DevNewWindow(true);
}

XjsHostWindow* XjsHostWindow::DevNewWindow(bool sharedEngine) {
    return ProfileWindowService::Instance().SpawnNew(this, sharedEngine);
}

void XjsHostWindow::ResetAfterIndexRebuild() {
    m_win.SetResults({});          /* 旧库 fileId 全部作废，先清列表行 */
    m_win.ClearRowSelection();
    NotifySelectionChanged();
    m_win.ClearCutRows();
    m_agg.ClearForRebuild();
    m_dir.ClearForRebuild();
    m_win.Eng().SetGroupRows(nullptr);
    m_win.Eng().ClearAggChart();
    m_win.SetTotalCount(0);
    update();
    /* 重建已提交：空态/状态栏立刻切到“正在扫描…已遍历 N 项”，结束后自动补首搜；
       数据库只在关机/重启/用户主动退出时保存，扫描结束不落盘。 */
    WatchScan();
}

void XjsHostWindow::ShowAppMenu() {
    const Layout& L = m_win.CurrentLayout();
    QVector<MenuItem> items;

    /* 创建新窗口（窗口启动器子菜单）：新建空白 + 已开窗口切换 */
    {
        MenuItem nw;
        nw.title = Tr(QStringLiteral("菜单.创建新窗口"));
        nw.sub = QStringLiteral("Ctrl+N");
        MenuItem blank;
        blank.id = mid::NewWindow;
        blank.title = Tr(QStringLiteral("菜单.新建空白窗口"));
        blank.sub = QStringLiteral("Ctrl+N");
        nw.children.push_back(blank);
        const QStringList names = ProfileWindowService::Instance().Names();
        for (int i = 1; i < names.size() && i < 64; ++i) {
            MenuItem it;
            it.id = mid::WinSwitchBase + (i - 1);
            it.title = names[i];
            it.checked = ProfileWindowService::Instance().IsOpen(i);   /* ✓ = 已打开；点击激活，未打开按档案重建 */
            nw.children.push_back(it);
        }
        items.push_back(nw);
    }
    /* 视图档位（五档收纳；当前档带 ✓） */
    {
        MenuItem vw;
        vw.title = Tr(QStringLiteral("菜单.视图"));
        const MenuItem defs[5] = {
            {mid::ViewDense,   Tr(QStringLiteral("菜单.严密模式")), QString(), m_win.ViewMode() == 0, false, false, false, MenuIcon::None},
            {mid::ViewList,    Tr(QStringLiteral("菜单.紧凑视图")), QString(), m_win.ViewMode() == 1, false, false, false, MenuIcon::None},
            {mid::ViewDetails, Tr(QStringLiteral("菜单.详情视图")), QString(), m_win.ViewMode() == 2, false, false, false, MenuIcon::None},
            {mid::ViewMedium,  Tr(QStringLiteral("菜单.中等图标")), QString(), m_win.ViewMode() == 3, false, false, false, MenuIcon::None},
            {mid::ViewLarge,   Tr(QStringLiteral("菜单.大图标")),   QString(), m_win.ViewMode() == 4, false, false, false, MenuIcon::None},
        };
        for (const auto& d : defs) vw.children.push_back(d);
        items.push_back(vw);
    }
    items.push_back({mid::Sidebar, Tr(QStringLiteral("菜单.显示侧栏")), QString(),
                     m_win.ShowSidebar(), false, false, false, MenuIcon::None});
    items.push_back({mid::PreviewPanel, Tr(QStringLiteral("菜单.预览面板")), QStringLiteral("F4"),
                     m_win.PreviewVisible(), false, false, false, MenuIcon::None});
    /* 整块图表视图：有 list.paint 插件注册回调才出现（插件禁用/卸载后自动消失）。
       子菜单列出全部可用脚本，点一项写 @图表:脚本名 胶囊（不落默认文件名，视图由胶囊同步） */
    if (PluginHost::Instance().HasListPaint()) {
        MenuItem cv;
        cv.title = Tr(QStringLiteral("菜单.图表视图"));
        const QStringList scripts = PluginHost::Instance().PluginScriptNames(QStringLiteral("lua-chart"));
        const QString cur = m_win.ChartView() ? ChartCapsuleScript() : QString();
        if (scripts.isEmpty()) {
            MenuItem none;
            none.title = Tr(QStringLiteral("菜单.暂无图表脚本"));
            none.disabled = true;
            cv.children.push_back(none);
        } else {
            for (int i = 0; i < scripts.size() && i < 100; ++i) {
                MenuItem si;
                si.id = mid::ChartScriptBase + i;
                si.title = scripts[i];
                si.checked = !cur.isEmpty() && cur == scripts[i];
                cv.children.push_back(si);
            }
        }
        items.push_back(cv);
    }
    items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
    items.push_back({mid::Settings, Tr(QStringLiteral("菜单.设置")), QString(), false, false, false, false, MenuIcon::None});
    items.push_back({mid::Market, Tr(QStringLiteral("菜单.插件商城")), QString(), false, false, false, false, MenuIcon::None});
    items.push_back({mid::Sponsor, Tr(QStringLiteral("赞助.菜单项")), QString(), false, false, false, false, MenuIcon::None});
    items.push_back({mid::UpdateCheck, Tr(QStringLiteral("菜单.检查更新")), QString(), false, false, false, false, MenuIcon::None});
    items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
    items.push_back({mid::Guide, Tr(QStringLiteral("引导.菜单项")), QString(), false, false, false, false, MenuIcon::None});

    const QPoint anchor = ContentToGlobal(QPointF(L.menuBtn.left(), L.menuBtn.bottom()));
    auto* m = XjsMenu::Show(this, anchor, items, 260);
    m_lastMenu = m;
    m->onActivate = [this](int id) { OnMenuAction(id); };
}

void XjsHostWindow::PurgeModeTags(const QString& modeId) {
    if (PurgeCustomModeTags(m_win, modeId)) StartSearch(true, false);
}

void XjsHostWindow::ShowModeMenu() {
    QVector<MenuItem> items;
    m_modeMenu.Reset();
    items.push_back({0, Tr(QStringLiteral("菜单.搜索模式")), QStringLiteral("F3"), false, false, false, true, MenuIcon::None});
    for (int i = 0; i < 5; ++i) {
        MenuItem it;
        it.id = mid::ModeBase + i;
        it.title = QtModeName(i);
        it.sub = QtModeDesc(i);
        it.checked = (m_win.Mode() == i);
        items.push_back(it);
    }
    items.push_back({0, Tr(QStringLiteral("菜单.搜索对象")), QString(), false, false, false, true, MenuIcon::None});
    items.push_back({mid::ModeFilename, Tr(QStringLiteral("菜单.搜索对象.文件名")), QString(),
                     !m_win.ContentSearch(), false, false, false, MenuIcon::None});
    MenuItem content;
    content.id = mid::ModeContent;
    content.title = Tr(QStringLiteral("菜单.搜索对象.文件内容"));
    content.sub = Tr(QStringLiteral("菜单.搜索对象.内容说明"));
    content.checked = m_win.ContentSearch();
    items.push_back(content);
    /* 用户自定义模式（参照 XjsShowSearchModeMenu）：点击 = 模式名转胶囊并与框内词相与；
       尾部 ✎ 编辑 / ✕ 删除（✕ 首击变红"确定删除"，再击真删）。作用范围只列全局 + 本窗专属。 */
    {
        QVector<MenuItem> cmItems;
        const QString winName = m_session.Name();
        for (const CustomMode& cm : App::Get().customModes) {
            if (cm.id.startsWith(QStringLiteral("p:"))) continue;   /* 插件 modes.add 的运行时模式走下面插件段 */
            if (!CustomModeApplies(cm, winName)) continue;
            const int idx = m_modeMenu.AddCustom(cm.id);   /* 上限 100 / Id 段宽一致 */
            if (idx < 0) break;
            MenuItem it;
            it.id = mid::CmodeBase + idx;
            it.title = cm.name;
            it.sub = cm.scope == 1 ? Tr(QStringLiteral("菜单.仅本窗口")) : cm.desc;
            it.editBtn = true;
            it.delBtn = true;
            it.editId = mid::CmodeEditBase + idx;
            it.delId = mid::CmodeDelBase + idx;
            cmItems.push_back(it);
        }
        if (!cmItems.isEmpty()) {
            items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
            items += cmItems;
        }
    }
    /* 插件搜索模式（清单 searchModes）：模板型 = 同用户模式转胶囊；
       接管型（无模板）= 点击通知 OnSearchMode，由插件自己驱动。 */
    {
        const QVector<PluginModeInfo> pmodes = PluginHost::Instance().SearchModes();
        if (!pmodes.isEmpty()) {
            QVector<MenuItem> pmItems;
            for (const PluginModeInfo& pm : pmodes) {
                const int idx = m_modeMenu.AddPlugin(pm);   /* 上限 100 / Id 段宽一致 */
                if (idx < 0) break;
                MenuItem it;
                it.id = mid::PluginModeBase + idx;
                it.title = pm.name;
                it.sub = pm.desc.isEmpty() ? pm.pluginId : pm.desc;
                for (const InputTag& t : m_win.Tags().items) {
                    if (t.dim == TD_CMODE &&
                        t.value.trimmed().compare(pm.name.trimmed(), Qt::CaseInsensitive) == 0) {
                        it.checked = true;
                        break;
                    }
                }
                pmItems.push_back(it);
            }
            if (!pmItems.isEmpty()) {
                items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
                items += pmItems;
            }
        }
    }
    items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
    items.push_back({mid::ModeAdd, Tr(QStringLiteral("菜单.添加搜索模式")), QString(), false, false, false, false, MenuIcon::None});

    const Layout& L = m_win.CurrentLayout();
    const QPoint anchor = ContentToGlobal(QPointF(L.modeBtn.left(), L.modeBtn.bottom()));
    auto* m = XjsMenu::Show(this, anchor, items, 300);
    m_lastMenu = m;
    m->onActivate = [this](int id) { OnMenuAction(id); };
}

void XjsHostWindow::ShowHistoryMenu() {
    static const char* kModeType[5] = {"通配符", "正则表达式", "SQL", "Lua 过滤", "Lua 执行"};
    QVector<MenuItem> items;
    items.push_back({0, QString::fromUtf8(kModeType[m_win.Mode()]), QString(), false, false, false, true, MenuIcon::None});
    const QStringList& h = m_win.History();
    const int n = qMin(h.size(), 14);
    if (n == 0) {
        items.push_back({0, Tr(QStringLiteral("菜单.暂无搜索历史")), QString(), false, false, false, true, MenuIcon::None});
    } else {
        for (int i = 0; i < n; ++i)
            items.push_back({mid::HistoryBase + i, h[i], QString(), false, false, false, false, MenuIcon::None});
        /* 历史条目右键 = 复制该条查询语句（参照 XjsPopupItem.rclickCopy）；清空项不复制 */
        for (int i = items.size() - n; i < items.size(); ++i) items[i].copyable = true;
    }
    items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
    items.push_back({mid::HistoryClearMode, Tr(QStringLiteral("菜单.清空当前模式历史")), QString(), false, false, false, false, MenuIcon::None});
    items.push_back({mid::HistoryClearAll, Tr(QStringLiteral("菜单.清空全部历史")), QString(), false, false, false, false, MenuIcon::None});

    const Layout& L = m_win.CurrentLayout();
    const QPoint anchor = ContentToGlobal(QPointF(L.historyBtn.left(), L.historyBtn.bottom()));
    auto* m = XjsMenu::Show(this, anchor, items, 340);
    m_lastMenu = m;
    m->onActivate = [this](int id) { OnMenuAction(id); };
    /* 行右键 = 复制该条查询语句，不执行搜索（参照 XjsPopupItem.rclickCopy 语义） */
    m->onItemCopy = [this](const QString& text) {
        QGuiApplication::clipboard()->setText(text);
        ShowToastType(Tr(QStringLiteral("状态栏.已复制")), 3);
    };
}

/* 筛选菜单内容：分类（第一层）→ 整类 / 扩展名单项（第二层）。
   扩展名子项写成 @扩展名 胶囊，分类父项本身只负责展开二级菜单。 */
static QVector<MenuItem> BuildFilterMenuItems(XjsSearchWindow& win, bool withExtensions) {
    QVector<MenuItem> items;
    const QVector<FilterCatInfo> cats = LoadFilterCatalog();
    const QString cur = win.FilterName().isEmpty() ? QStringLiteral("全部") : win.FilterName();

    QPixmap allIcon;
    for (const FilterCatInfo& info : cats) {
        if (info.name == QStringLiteral("全部")) { allIcon = CategoryIconPixmap(info.iconKey); break; }
    }
    if (allIcon.isNull()) allIcon = CategoryIconPixmap(QStringLiteral("内置:全部"));

    MenuItem all;
    all.id = mid::FilterBase;
    all.title = FilterDisplayName(QStringLiteral("全部"));
    all.checked = (cur == QStringLiteral("全部"));
    all.iconPix = allIcon;
    items.push_back(all);

    int extFlat = 0;
    int catIndex = 0;
    for (const FilterCatInfo& info : cats) {
        if (info.name == QStringLiteral("全部")) continue;
        const int catId = mid::FilterBase + 1 + catIndex++;
        MenuItem mi;
        mi.id = catId;
        mi.title = info.name;
        mi.checked = (cur == info.name);
        mi.iconPix = CategoryIconPixmap(info.iconKey);
        if (withExtensions && !info.exts.isEmpty()) {
            /* 父项带 children 时点击只会展开二级，所以先放“整类”入口 */
            MenuItem whole;
            whole.id = catId;
            whole.title = Tr(QStringLiteral("菜单.全部后缀"));
            whole.sub = info.name;
            whole.checked = (cur == info.name);
            whole.iconPix = mi.iconPix;
            mi.children.push_back(whole);
            for (const QString& ext : info.exts) {
                MenuItem sub;
                sub.id = mid::FilterExtBase + extFlat++;
                sub.title = ext.toUpper();
                sub.sub = Tr(QStringLiteral("菜单.扩展名"));
                for (const InputTag& t : win.Tags().items) {
                    if (t.dim == TD_EXT && t.value.trimmed().compare(ext, Qt::CaseInsensitive) == 0) {
                        sub.checked = true;
                        break;
                    }
                }
                sub.iconPix = CategoryIconPixmap(QStringLiteral("内置:") + ext.toUpper());
                if (sub.iconPix.isNull()) sub.iconPix = mi.iconPix;
                mi.children.push_back(sub);
            }
        }
        items.push_back(mi);
    }
    return items;
}

/* 筛选分类下拉（Filter.json 的分类名；“全部”在首项）。
   标题栏档保持原来的“点分类即筛选”；只有标题栏下方整条分类栏才展开扩展名二级菜单。 */
void XjsHostWindow::ShowFilterMenu() {
    QVector<MenuItem> items = BuildFilterMenuItems(m_win, m_win.FilterMode() == 2);
    const Layout& L = m_win.CurrentLayout();
    const QPoint anchor = ContentToGlobal(QPointF(L.filterBtn.left(), L.filterBtn.bottom()));
    auto* m = XjsMenu::Show(this, anchor, items, 220);
    m_lastMenu = m;
    m->onActivate = [this](int id) { OnMenuAction(id); };
}

/* 贴在某颗分类按钮下方：分类已经先筛上，这里只列该分类的扩展名；
   选中任一项走 OnMenuAction 的 FilterExtBase 段，生成 @扩展名:xxx 胶囊。 */
void XjsHostWindow::ShowFilterExtensions(const QRectF& anchorRect, const QString& categoryName) {
    QVector<MenuItem> items;
    int catIndex = 0;
    int extFlat = 0;
    for (const FilterCatInfo& info : LoadFilterCatalog()) {
        if (info.name == QStringLiteral("全部")) continue;
        if (info.name == categoryName && !info.exts.isEmpty()) {
            bool hasExtTag = false;
            for (const InputTag& t : m_win.Tags().items)
                if (t.dim == TD_EXT) { hasExtTag = true; break; }
            MenuItem whole;
            whole.id = mid::FilterBase + 1 + catIndex;
            whole.title = Tr(QStringLiteral("菜单.全部后缀"));
            whole.sub = info.name;
            /* 分类真选中且没有扩展名胶囊时才勾“整类”；否则会和下面某个后缀同时打勾 */
            whole.checked = !hasExtTag && m_win.FilterName() == info.name;
            whole.iconPix = CategoryIconPixmap(info.iconKey);
            items.push_back(whole);
        }
        for (const QString& ext : info.exts) {
            if (info.name == categoryName) {
                MenuItem sub;
                sub.id = mid::FilterExtBase + extFlat;
                sub.title = ext.toUpper();
                sub.sub = Tr(QStringLiteral("菜单.扩展名"));
                for (const InputTag& t : m_win.Tags().items) {
                    if (t.dim == TD_EXT && t.value.trimmed().compare(ext, Qt::CaseInsensitive) == 0) {
                        sub.checked = true;
                        break;
                    }
                }
                sub.iconPix = CategoryIconPixmap(QStringLiteral("内置:") + ext.toUpper());
                items.push_back(sub);
            }
            ++extFlat;
        }
        ++catIndex;
    }
    if (items.size() <= 1) return;   /* 没有扩展名就不弹只能点“整类”的空菜单 */
    const QPoint anchor = ContentToGlobal(QPointF(anchorRect.left(), anchorRect.bottom()));
    auto* m = XjsMenu::Show(this, anchor, items, 200);
    m_lastMenu = m;
    m->onActivate = [this](int id) { OnMenuAction(id); };
}

void XjsHostWindow::ShowOverflowMenu() {
    if (!m_win.CurrentLayout().overflowMode) return;
    QVector<MenuItem> items;
    if (m_win.ShowFilterBox()) {
        const QStringList cats = LoadFilterCategories();
        const QString cur = m_win.FilterName().isEmpty() ? QStringLiteral("全部") : m_win.FilterName();
        items.push_back({mid::FilterBase, FilterDisplayName(QStringLiteral("全部")), QString(), cur == QStringLiteral("全部"),
                         false, false, false, MenuIcon::None,
                         CategoryIconPixmap(QStringLiteral("内置:全部"))});
        for (int i = 0; i < cats.size(); ++i)
            items.push_back({mid::FilterBase + 1 + i, cats[i], QString(), cur == cats[i],
                             false, false, false, MenuIcon::None,
                             CategoryIconPixmap(CategoryIconKeyForName(cats[i]))});
        items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
    }
    if (m_win.ShowPin())
        items.push_back({mid::OverPin, Tr(QStringLiteral("通用词.置顶")), QString(), m_win.Topmost(),
                         false, false, false, MenuIcon::None});
    items.push_back({mid::OverMin, Tr(QStringLiteral("通用词.最小化")), QString(), false,
                     false, false, false, MenuIcon::None});
    items.push_back({mid::OverMax,
                     xjs::WindowZoomed(this) ? Tr(QStringLiteral("通用词.还原")) : Tr(QStringLiteral("通用词.最大化")),
                     QString(), false, false, false, false, MenuIcon::None});
    items.push_back({mid::OverClose, Tr(QStringLiteral("通用词.关闭窗口")), QString(), false,
                     false, false, false, MenuIcon::None});
    const Layout& L = m_win.CurrentLayout();
    const QPoint anchor = ContentToGlobal(QPointF(L.overflowBtn.left(), L.overflowBtn.bottom()));
    auto* m = XjsMenu::Show(this, anchor, items, 180);
    m_lastMenu = m;
    m->onActivate = [this](int id) { OnMenuAction(id); };
}

/* 表头右键：列显隐（参照 XjsShowColumnMenu/XjsColumnToggle）。
   动态统计列不进菜单；未开启字段的隐藏列置灰；至少保留一列（不含 dyn）。 */
void XjsHostWindow::ShowColumnMenu(const QPoint& globalPos) {
    const ColumnSet& set = m_win.Columns();
    QStringList enabled;
    for (const QJsonValue& v : QJsonDocument::fromJson(m_win.Eng().FieldsJson().toUtf8()).array())
        enabled << v.toString();
    int visCount = 0;
    for (int i = 0; i < set.n; ++i)
        if (set.arr[i].visible && !set.arr[i].dyn) ++visCount;

    QVector<MenuItem> items;
    MenuItem head;
    head.header = true;
    head.title = Tr(QStringLiteral("列.列显示菜单标题"));
    items.push_back(head);
    for (int i = 0; i < set.n; ++i) {
        const ColSpec& col = set.arr[i];
        if (col.dyn) continue;   /* 统计结果列的开关只由本轮脚本清单决定 */
        const QString field = col.sortField ? QString::fromUtf8(col.sortField) : QString();
        const bool structural = (field == QStringLiteral("文件名") || field == QStringLiteral("文件夹"));
        const bool fieldOn = structural || enabled.contains(field) ||
                             enabled.contains(Tr(col.labelKey));
        MenuItem it;
        it.id = mid::ColumnBase + i;
        it.title = Tr(col.labelKey);
        it.checked = col.visible;
        it.disabled = (!fieldOn && !col.visible) || (col.visible && visCount <= 1);
        items.push_back(it);
    }
    auto* m = XjsMenu::Show(this, globalPos, items, 170);
    m_lastMenu = m;
    m->onActivate = [this](int id) {
        const int full = id - mid::ColumnBase;
        ColumnSet& set = m_win.ColumnsMut();
        if (full < 0 || full >= set.n) return;
        int vis = 0;
        for (int i = 0; i < set.n; ++i)
            if (set.arr[i].visible && !set.arr[i].dyn) ++vis;
        if (set.arr[full].visible && vis <= 1) return;
        set.arr[full].visible = !set.arr[full].visible;
        m_win.SetHScroll(m_win.HScroll());   /* 显隐后横向偏移夹回上限 */
        PersistConfig();
        update();
    };
}

/* @ 维度候选：框内末尾打一个 @ 弹出（现有版 XjsAtPopup 的列表子集） */
void XjsHostWindow::ShowAtMenu() {
    if (m_atMenu && m_atMenu->isVisible()) {   /* 连按两次 @ = 收起 */
        AtMenuClose();
        return;
    }
    const QString text = m_win.Text();
    const int start = TagValueAtTrigger(text);
    if (start < 0) return;
    m_at.BeginOuter(text.left(start), start);

    QVector<AtMenuRow> rows;
    AtMenuRow head;
    head.header = true;
    head.label = Tr(QStringLiteral("搜索框.候选分组标签"));
    rows.push_back(head);
    for (int i = 0; i < TagDefCount(); ++i) {
        const TagDef& d = TagDefs()[i];
        /* 依赖可选索引字段的档此刻没开就整行不摆（参照 XjsAtCandidates 的 XjsDimAvailableV）：
           列出来点下去只会是红字“字段未开启”；字段开关随重建索引实时变化，这里现查不缓存 */
        const QString field = TagFieldName(d.dim, QString());
        if (!field.isEmpty() && !m_win.Eng().FieldEnabled(field)) continue;
        AtMenuRow r;
        r.label = Tr(QString::fromUtf8(d.labelKey));
        QStringList aliases;
        for (int a = 1; d.aliases && d.aliases[a]; ++a) aliases << QString::fromUtf8(d.aliases[a]);
        r.hint = aliases.join(QLatin1Char(' '));
        const QString first = d.aliases && d.aliases[0] ? QString::fromUtf8(d.aliases[0]) : r.label;
        r.word = QStringLiteral("@") + first + QLatin1Char(':');
        r.keys = QStringList{first, r.label};
        r.keys << aliases << AtKeyWords(d.dim);   /* 过滤比全部别名；hint 只负责显示，不参与命中 */
        r.dim = d.dim;
        for (const InputTag& t : m_win.Tags().items)
            if (t.dim == d.dim) { r.checked = true; break; }
        rows.push_back(r);
    }
    /* 插件托管标签（清单 hostedSearch）：与内置档同组按匹配分排序（参照 XjsAtCandidates
       的 tags 合并口径）；接受后走同一 TakeOpenTagAtEnd，别名识别由 TagStrip 回退 HostedTagByAlias。 */
    {
        const QVector<HostedTagInfo> hosted = PluginHost::Instance().HostedTags();
        for (const HostedTagInfo& ht : hosted) {
            /* 插件档声明的依赖字段此刻没开 = 与内置档同一条闸门（参照 XjsDimAvailableV 的 fieldKey） */
            if (!ht.fieldKey.isEmpty() && !m_win.Eng().FieldEnabled(ht.fieldKey)) continue;
            AtMenuRow r;
            r.label = ht.label;
            /* 参照 XjsAtCandidates：hint 是其余别名，跳过第 0 个（与 label/规范词重复） */
            r.hint = ht.aliases.size() > 1 ? ht.aliases.mid(1).join(QLatin1Char(' ')) : QString();
            r.word = QStringLiteral("@") + ht.aliases.value(0, ht.label) + QLatin1Char(':');
            r.def = ht.defaultValue;   /* 参照 c.def：插件默认值随规范词一并写回，直接收成完整胶囊 */
            r.keys = ht.aliases;
            r.keys << ht.label;
            r.dim = TD_PLUGIN;
            for (const InputTag& t : m_win.Tags().items) {
                if (t.dim == TD_PLUGIN && t.pluginId == ht.pluginId && t.tagId == ht.key) {
                    r.checked = true;
                    break;
                }
            }
            rows.push_back(r);
        }
    }
    AtMenuRow modeHead;
    modeHead.header = true;
    modeHead.label = Tr(QStringLiteral("菜单.搜索模式"));
    rows.push_back(modeHead);
    for (int i = 0; i < 5; ++i) {
        AtMenuRow r;
        r.label = QtModeName(i);
        r.hint = QtModeDesc(i);
        r.labelOnly = true;   /* 参照 XjsAtCandidates：内置模式只比模式名，简介不参与命中 */
        r.mode = i;
        r.checked = (m_win.Mode() == i);
        rows.push_back(r);
    }
    /* 用户自定义模式（参照 XjsAtCandidates 的 XJAT_MODE 段）：作用范围过滤，
       已在链上的同名模式带 ✓；接受后摘掉 `@片段` 并转胶囊（lua-exec 单发）。 */
    for (const CustomMode& cm : App::Get().customModes) {
        if (cm.id.startsWith(QStringLiteral("p:"))) continue;   /* 运行时插件模式只走下面插件段 */
        if (!CustomModeApplies(cm, m_session.Name())) continue;
        AtMenuRow r;
        r.label = cm.name;
        r.hint = cm.scope == 1 ? Tr(QStringLiteral("菜单.仅本窗口")) : cm.desc;
        r.labelOnly = true;   /* 参照 XjsAtCandidates：自定义模式只比模式名 */
        r.cmodeId = cm.id;
        r.modeExtra = true;
        for (const InputTag& t : m_win.Tags().items) {
            if (t.dim == TD_CMODE &&
                t.value.trimmed().compare(cm.name.trimmed(), Qt::CaseInsensitive) == 0) {
                r.checked = true;
                break;
            }
        }
        rows.push_back(r);
    }
    /* 插件搜索模式（清单 搜索模式 + searchModes 能力）：与用户模式共用同一个 12 条名额，
       同一组内与内置五档按分排序；只列模板型（参照 XjsAtCandidates 跳过 tplUtf8 为空的接管型）。 */
    {
        const QVector<PluginModeInfo> pmodes = PluginHost::Instance().SearchModes();
        for (const PluginModeInfo& pm : pmodes) {
            if (pm.takeover()) continue;
            AtMenuRow r;
            r.label = pm.name;
            r.hint = pm.desc.isEmpty()
                     ? (pm.pluginName.isEmpty() ? pm.pluginId : pm.pluginName)
                     : pm.desc;
            r.labelOnly = true;   /* 参照 XjsAtCandidates：插件模式只比模式名 */
            r.pluginId = pm.pluginId;
            r.pluginModeId = pm.modeId;
            r.modeExtra = true;
            for (const InputTag& t : m_win.Tags().items) {
                if (t.dim == TD_CMODE &&
                    t.value.trimmed().compare(pm.name.trimmed(), Qt::CaseInsensitive) == 0) {
                    r.checked = true;
                    break;
                }
            }
            rows.push_back(r);
        }
        AtMenuRow cap;
        cap.modeCapFooter = true;
        rows.push_back(cap);
    }

    if (!m_atMenu) {
        m_atMenu = new AtMenuOverlay(this);
        m_atMenu->SetSkin(m_win.SkinColors());
    }
    m_atMenu->onActivate = [this](const AtMenuRow& row) { OnAtMenuActivate(row); };
    m_atMenu->SetRows(rows);
    m_atMenu->SetFilter(QString());
    m_atMenu->show();
    AtMenuPlace();
    m_atMenu->raise();
    setFocus(Qt::OtherFocusReason);   /* 浮层不拿焦点；键盘与输入法候选窗留在本窗搜索框 */
    m_lastMenu = m_atMenu;
    update();
}

void XjsHostWindow::OnAtMenuActivate(const AtMenuRow& row) {
    if (row.header) return;
    if (m_at.Tag() >= 0) {
        const int idx = m_at.Tag();
        const TagStrip& strip = m_win.Tags();
        if (idx < 0 || idx >= strip.items.size()) { AtMenuClose(); return; }
        if (row.tagMatch >= 0) {
            InputTag& tg = m_win.Tags().items[idx];
            if (!TagAcceptsMatch(tg.dim)) { AtMenuClose(); return; }
            const int eff = tg.match >= 0 ? (tg.match == 1 ? 1 : 0)
                                          : (m_win.Mode() == 1 ? 1 : 0);
            if (eff == row.tagMatch) { AtMenuClose(); update(); return; }   /* 等效值没变 = 不重搜 */
            tg.match = row.tagMatch;
            TagClearDisplayOverride(tg);   /* 改了匹配方式 = 原句子的友好文案不再成立 */
            TagHistorySetMatch(tg, tg.value, row.tagMatch);   /* 历史同值那条跟着改档 */
            m_win.RefreshTagsLayout();   /* 匹配档在标签上有个 [正则] 记号，宽度会变 */
            m_win.UndoRecord();          /* 改档 = 一个形状，Ctrl+Z 要能撤回 */
            AtMenuClose();
            StartSearch(true, false);   /* 只改匹配档，不重新落账同一词 */
            update();
            return;
        }
        if (row.tagTarget >= 0) {
            InputTag& tg = m_win.Tags().items[idx];
            if (!TagAcceptsTarget(tg.dim)) { AtMenuClose(); return; }
            if (TagTargetEffective(tg) == row.tagTarget) { AtMenuClose(); update(); return; }
            tg.target = row.tagTarget;
            TagClearDisplayOverride(tg);
            m_win.RefreshTagsLayout();   /* 匹配目标带 [目标] 记号，宽度会变 */
            m_win.UndoRecord();
            AtMenuClose();
            StartSearch(true, false);   /* 只改匹配目标，不重新落账同一词 */
            update();
            return;
        }
        if (m_win.Tags().items[idx].dim == TD_STAT) {
            int newSort = -2;
            if (row.word == QStringLiteral("多到少")) newSort = 0;
            else if (row.word == QStringLiteral("少到多")) newSort = 1;
            else if (row.word == QStringLiteral("取消排序")) newSort = -1;
            if (newSort != -2) {
                /* 统计档排序钉：只改这一颗的解释档，值不动；撤销记一笔，重跑不重新落账。
                   点已经勾着的那一行 = 原样收回，不重复跑查询（参照 XjsHostedDimSetSort）。 */
                if (m_win.Tags().items[idx].sort == newSort) {
                    AtMenuClose();
                    update();
                    return;
                }
                m_win.Tags().items[idx].sort = newSort;
                m_win.UndoRecord();
                AtMenuClose();
                StartSearch(true, false);
                update();
                return;
            }
        }
        if (row.histMatch >= -1 && !row.word.isEmpty()) {
            /* 历史行：值 + 当初的匹配方式一起恢复。正在编辑这颗 = 框内文字就是它的值：
               整段写回该值（含需要的引号），**不收回编辑权**（参照 XjsHostedDimSetValue 的编辑分支：
               胶囊保持展开可接着改，实时同步后重搜，历史早就在了也不重复记）。 */
            const bool editedSame = m_win.IsEditingTag() && m_win.Tags().editIndex == idx;
            if (editedSame) {
                m_win.SetTailText(TagQuoteEditValue(m_win.Tags().items[idx].dim, row.word));
                if (row.histMatch >= 0) m_win.Tags().items[idx].match = row.histMatch;
                TagClearDisplayOverride(m_win.Tags().items[idx]);   /* Esc 取消时由编辑快照还原 */
                m_win.RefreshTagsLayout();
                m_win.UndoRecord();
                AtMenuClose();
                StartSearch(true, false);
                FocusSearch(true);
                update();
                return;
            }
            m_win.Tags().items[idx].value = row.word;
            if (row.histMatch >= 0) m_win.Tags().items[idx].match = row.histMatch;
            TagClearDisplayOverride(m_win.Tags().items[idx]);
            m_win.Tags().items[idx].bad = false;
            TagHistoryRemember(m_win.Tags().items[idx], row.word,
                               TagEffectiveMatch(m_win.Tags().items[idx], m_win.Mode()));
            if (m_win.Tags().items[idx].dim == TD_PLUGIN) SavePluginTagHistory(&App::Get());
            m_win.RefreshTagsLayout();   /* 值长度可能变 = 胶囊宽度变 */
            m_win.UndoRecord();
            AtMenuClose();
            StartSearch(true);
            FocusSearch(true);
            update();
            return;
        }
        if (!row.fieldTagId.isEmpty() && !row.fieldPluginId.isEmpty()) {
            /* 插件标签等价档切换：值不动，换这一颗的标识 / 标签名；旧解析结果作废，重搜时重新解析 */
            HostedTagInfo ht;
            if (!PluginHost::Instance().HostedTagById(row.fieldPluginId, row.fieldTagId, &ht)) {
                AtMenuClose();
                return;
            }
            InputTag& tg = m_win.Tags().items[idx];
            if (tg.pluginId == row.fieldPluginId && tg.tagId == row.fieldTagId) {
                AtMenuClose();
                return;
            }
            tg.pluginId = row.fieldPluginId;
            tg.tagId = row.fieldTagId;
            tg.label = ht.label;
            tg.callable = ht.callable;
            tg.historyDecl = ht.history;
            tg.cacheDecl = ht.cache;
            tg.hasPresets = ht.callable || !ht.options.isEmpty() || !ht.altKeys.isEmpty();
            tg.bad = false;
            TagClearDisplayOverride(tg);
            tg.resolvedValue.clear();
            tg.resolvedType.clear();
            tg.resolvedQuery.clear();
            m_win.RefreshTagsLayout();
            m_win.UndoRecord();
            AtMenuClose();
            StartSearch(true, false);
            update();
            return;
        }
        if (row.fieldDim > 0) {
            /* 等价档切换（时间三档）：值不动，换这一颗查哪一列；标签与执行词随之重算 */
            InputTag& tg = m_win.Tags().items[idx];
            if (tg.dim == row.fieldDim) { AtMenuClose(); update(); return; }
            const QString field = TagFieldName(row.fieldDim, QString());
            if (!field.isEmpty() && !m_win.Eng().FieldEnabled(field)) { AtMenuClose(); return; }
            tg.dim = row.fieldDim;
            TagClearDisplayOverride(tg);
            tg.bad = false;
            m_win.RefreshTagsLayout();   /* 换等价档 = 标签名变，胶囊宽度变 */
            m_win.UndoRecord();
            AtMenuClose();
            StartSearch(true, false);
            update();
            return;
        }
        if (row.word.isEmpty()) { AtMenuClose(); return; }
        /* 正在编辑这颗（含点 ∨ 展开后）：整段写回该值（含需要的引号），保留编辑权继续可改
           （参照 XjsHostedDimSetValue：编辑分支实时同步、胶囊留在原位仍展开）；
           不在编辑态：直接改值并登记输入历史（仅非编辑才记，编辑态等收口 CloseEdit 再记）。 */
        const bool editedSame = m_win.IsEditingTag() && m_win.Tags().editIndex == idx;
        if (editedSame) {
            m_win.SetTailText(TagQuoteEditValue(m_win.Tags().items[idx].dim, row.word));
            TagClearDisplayOverride(m_win.Tags().items[idx]);   /* Esc 取消时由编辑快照还原 */
            m_win.RefreshTagsLayout();
        } else {
            m_win.Tags().items[idx].value = row.word;
            TagClearDisplayOverride(m_win.Tags().items[idx]);
            m_win.Tags().items[idx].bad = false;
            TagHistoryRemember(m_win.Tags().items[idx], row.word,
                               TagEffectiveMatch(m_win.Tags().items[idx], m_win.Mode()));
            if (m_win.Tags().items[idx].dim == TD_PLUGIN) SavePluginTagHistory(&App::Get());
            m_win.RefreshTagsLayout();   /* 值长度可能变 = 胶囊宽度变 */
            m_win.UndoRecord();
        }
        AtMenuClose();
        StartSearch(true, !editedSame);
        FocusSearch(true);
        update();
        return;
    }
    const int start = m_at.Start();
    if (start < 0) return;
    const QString headText = m_win.Text().left(start);
    AtMenuClose();
    if (row.mode >= 0) {
        /* 切模式只摘掉 @ 片段/尾词，已有胶囊链保留（参照 XjsSearchSetTextQuiet(head + tail)） */
        m_win.SetTailText(headText);
        ApplySearchMode(row.mode);
        StartSearch(true, false);   /* 切模式重搜：程序重跑，不进历史 */
    } else if (row.dim >= 0) {
        /* 追加新胶囊而非重写整框：SetText 会清空旧胶囊链，已有 @路径 等前置条件会被一并抹掉 */
        if (!row.def.isEmpty() && row.dim == TD_PLUGIN) {
            /* 参照 XjsAtMenuAccept：插件档带默认值 → 写回 @别名:默认值 直接收成完整胶囊，不留在编辑态 */
            m_win.SetTailText(headText + row.word + TagQuoteEditValue(TD_PLUGIN, row.def));
            m_win.CommitInlineTags();
            StartSearch(true);
        } else {
            m_win.SetTailText(headText + row.word);
            const bool opened = m_win.TakeOpenTagAtEnd();
            StartSearch(true);
            /* 从 @ 菜单选「分组」等默认展开的档：胶囊一落地就摆候选，不用再点 ∨（见对齐矩阵 L63 约定） */
            if (opened && row.dim == TD_GROUP) {
                const int ei = m_win.Tags().editIndex;
                if (ei >= 0 && ei < m_win.Tags().items.size())
                    ShowTagCandidates(ei, false);
            } else if (opened) {
                const int ei = m_win.Tags().editIndex;
                if (ei >= 0 && ei < m_win.Tags().items.size()
                    && TagFlagOn(m_win.Tags().items[ei], kDimFlagAutoOpen))
                    ShowTagCandidates(ei, false);
            }
        }
    } else if (!row.cmodeId.isEmpty()) {
        /* 用户模式候选 = 摘掉 `@片段` 后走模式菜单同一入口转胶囊（参照 XJAT_MODE 分支） */
        CustomMode* cm = FindCustomMode(row.cmodeId);
        m_win.SetTailText(headText);
        if (cm) {
            if (cm->type == QStringLiteral("lua-exec")) {
                m_win.ClearTags();   /* 清链带布局重算（RelayoutForZoom 尺寸没变会早退，不能只靠它） */
                TagsRemoved(0, INT_MAX);
                m_win.RelayoutForZoom();
                StartCustomLuaExec(cm->tpl);
            } else {
                AddCustomModeTag(m_win, *cm);
                StartSearch(true);
            }
        }
    } else if (!row.pluginId.isEmpty() && !row.pluginModeId.isEmpty()) {
        /* 插件模式候选 = 摘掉 `@片段` 后走模式菜单同一入口：模板型转胶囊，接管型交插件。 */
        PluginModeInfo pm;
        bool found = false;
        for (const PluginModeInfo& it : PluginHost::Instance().SearchModes()) {
            if (it.pluginId == row.pluginId && it.modeId == row.pluginModeId) {
                pm = it;
                found = true;
                break;
            }
        }
        m_win.SetTailText(headText);
        if (!found) {
            ShowToast(QStringLiteral("插件搜索模式不可用"), true);
        } else if (pm.takeover()) {
            if (!PluginHost::Instance().SearchMode(pm.pluginId, pm.modeId, PluginToken(), m_win.Text()))
                ShowToast(QStringLiteral("插件搜索模式不可用"), true);
        } else {
            AddPluginModeTag(m_win, pm);
            StartSearch(true);
        }
    }
    FocusSearch(true);
    update();
}

void XjsHostWindow::AtMenuClose() {
    if (!m_atMenu) return;
    m_atMenu->Close();
    if (m_lastMenu == m_atMenu) m_lastMenu = nullptr;
    m_at.Close();
    update();
}

void XjsHostWindow::TagsRemoved(int lo, int hi) {
    if (!m_atMenu || !m_atMenu->isVisible() || m_at.Tag() < 0) return;
    /* 绑在胶囊上的候选层（∨ 值层）：那颗没了 / 下标越界 → 一起收；
       外层 `@` 标签层（m_at.Tag() < 0）与胶囊存亡无关，不收 */
    if (m_win.Tags().items.isEmpty() || m_at.Tag() >= m_win.Tags().items.size()
        || (m_at.Tag() >= lo && m_at.Tag() <= hi))
        AtMenuClose();
}

void XjsHostWindow::AtMenuPlace() {
    if (!m_atMenu || !m_atMenu->isVisible()) return;
    const Layout& L = m_win.CurrentLayout();
    qreal left = L.editRect.width() > 1 ? L.editRect.left() : L.searchBox.left();
    /* 源码：就地编辑某颗时左缘跟值区；未展开的 ∨ 绑在胶囊本体左缘 */
    if (m_at.Tag() >= 0 && m_at.Tag() < m_win.Tags().items.size()
        && (!m_win.IsEditingTag() || m_win.Tags().editIndex != m_at.Tag())) {
        const QVector<QRectF> rects = m_win.Tags().Rects();
        if (m_at.Tag() < rects.size()) left = rects[m_at.Tag()].left();
    }
    qreal top = L.titlebar.bottom() + 2;
    const qreal bottom = L.statusbar.top() > 0 ? L.statusbar.top() : m_win.HeightDip();
    m_atMenu->SetZoom(UiZoom());
    m_atMenu->Place(QPointF(left, top), m_win.WidthDip(), bottom);
}

/* 胶囊候选：内置预设 + 插件托管标签的运行时候选（OnTagRequest 请求=候选）。
   插件候选只取「输入值」行；空值跳过，同值去重。
   分组预设置里有依赖索引字段的维度（创建/访问日期等），字段没开就整行不摆——
   摆出来点下去只会是红字。 */
QVector<TagOption> XjsHostWindow::TagOptionsFor(const InputTag& t) const {
    QVector<TagOption> out = TagPresets(t.dim);
    if (t.dim == TD_TYPE && !m_win.FilterCategories().isEmpty()) {
        /* 分类候选跟 Filter.json 分类清单同源（含用户自定义分类，跳过“全部”） */
        out.clear();
        for (const QString& c : m_win.FilterCategories())
            out.push_back({c, c});
    }
    if (t.dim != TD_TYPE && t.dim != TD_PATH) {
        /* 值行只摆"真能落地"的（排序/时间三档/大小/评分/属性/分组/统计/包含 同一把尺子）：
           读不懂（TagValueBad —— 排序字段不在引擎可排序表里也走这条）或依赖的可选索引字段
           没开（TagFieldName → FieldEnabled，建索引时没勾的列）都整行不摆，点了只会是红字。
           统计"排序"三行是控制行不是值。TD_TYPE/TD_PATH 的行来自词典与系统文件夹，另走各路 */
        QVector<TagOption> keep;
        keep.reserve(out.size());
        for (const TagOption& o : out) {
            const bool statSort = t.dim == TD_STAT
                && (o.value == QStringLiteral("多到少") || o.value == QStringLiteral("少到多")
                    || o.value == QStringLiteral("取消排序"));
            if (!statSort) {
                if (TagValueBad(t.dim, o.value)) continue;
                const QString field = TagFieldName(t.dim, o.value);
                if (!field.isEmpty() && !m_win.Eng().FieldEnabled(field)) continue;
            }
            keep.push_back(o);
        }
        out = keep;
    } else if (t.dim == TD_PATH) {
        struct SysRow { const char* canon; const char* key; };
        static const SysRow kRows[] = {
            {"桌面", "搜索框.路径预设.桌面"},
            {"下载", "搜索框.路径预设.下载"},
            {"文档", "搜索框.路径预设.文档"},
            {"图片", "搜索框.路径预设.图片"},
            {"音乐", "搜索框.路径预设.音乐"},
            {"视频", "搜索框.路径预设.视频"},
            {"用户目录", "搜索框.路径预设.用户目录"},
            {"回收站", "搜索框.路径预设.回收站"},
        };
        const QString sec = Tr(QStringLiteral("搜索框.路径预设.常用位置"));
        for (const SysRow& r : kRows) {
            const QString path = QString::fromStdWString(
                XjsNlSysFolderUiPathW(QString::fromUtf8(r.canon).toStdWString()));
            if (path.isEmpty()) continue;
            bool dup = false;
            for (const TagOption& have : out)
                if (have.value.compare(path, Qt::CaseInsensitive) == 0) { dup = true; break; }
            if (!dup) out.push_back({path, Tr(QString::fromUtf8(r.key)), sec, path});
        }
    }
    if (t.dim == TD_CHART) {
        /* @图表 胶囊的脚本下拉：列出 lua-chart 插件 data/scripts/*.lua（未启用/空目录 = 无候选） */
        const QStringList scripts = PluginHost::Instance().PluginScriptNames(QStringLiteral("lua-chart"));
        for (const QString& name : scripts) out.push_back({name, name});
    }
    if (t.dim == TD_PLUGIN && !t.pluginId.isEmpty() && !t.tagId.isEmpty()) {
        const QVector<HostedTagOption> more =
            PluginHost::Instance().TagCandidates(t.pluginId, t.tagId);
        for (const HostedTagOption& o : more) {
            if (o.value.isEmpty()) continue;
            bool dup = false;
            for (const TagOption& have : out)
                if (have.value.compare(o.value, Qt::CaseInsensitive) == 0) { dup = true; break; }
            if (!dup) out.push_back({o.value, o.label.isEmpty() ? o.value : o.label});
        }
    }
    return out;
}

/* 展开一颗胶囊：分组直接摆候选（空值/已填值都摆，点卡就能看见能填什么），
   其余档维持原样。点卡体、换编辑对象、松开原地点按三处都走这里。 */
void XjsHostWindow::OpenTagEditUi(int idx) {
    if (idx < 0 || idx >= m_win.Tags().items.size()) return;
    const InputTag& t = m_win.Tags().items[idx];
    if (t.dim == TD_GROUP) {
        ShowTagCandidates(idx, true);   /* 已填值也摆全表（当前值打勾），点卡即可换 */
        return;
    }
    if (!TagCanEdit(t)) return;
    /* 换到/重开一颗胶囊 = 旧候选浮层先收（参照 XjsHostedEditOpen → XjsHostedEditClose 首行 AtMenuClose） */
    if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
    m_win.OpenTagEdit(idx);
    if (!m_win.IsEditingTag()) return;
    FocusSearch(true);
    /* 参照 XjsHostedEditOpen→XjsAtMenuStep：展开胶囊就按当前值/档开关问一次候选
       （空值只有 autoOpen 才摆；值非空照常按值过滤，命中才弹，没命中 ShowTagCandidates 自己收） */
    if (!t.value.isEmpty() || TagFlagOn(t, kDimFlagAutoOpen)) ShowTagCandidates(idx, false);
}

/* 胶囊 ∨ / 值区候选：复用 @ 浮层。源码 XjsHostedOpenOptions 先展开值区再取候选，
   键盘仍留搜索框；右键菜单 ShowTagMenu 不在此路。 */
void XjsHostWindow::ShowTagCandidates(int idx, bool forced) {
    if (idx < 0 || idx >= m_win.Tags().items.size()) return;
    const InputTag& t = m_win.Tags().items[idx];
    QVector<TagOption> opts = TagOptionsFor(t);
    const QVector<TagHistEntry> hist = TagHistoryOf(t);
    /* 控制行只认“值区里真打了字”（已在编辑这颗才谈得上值），展开那一刻的空值不算 */
    const QString typed = (m_win.IsEditingTag() && m_win.Tags().editIndex == idx) ? m_win.Text()
                                                                                 : QString();
    /* 「换字段 / 换匹配方式 / 换搜索目标」这几组是**不改值**的控制行：展开胶囊默认那层不摆
       （参照 XjsAtCandidates 的 showCtl，用户原话“默认不显示这个分类哦..鼠标点击，或者输入匹配时，就显示”），
       来路只有两条 = 点 ∨（明确要看全表）或 值区已经有字（用户正在找它） */
    const bool showCtl = forced || !typed.isEmpty();
    /* 统计档的排序三行是控制行不是值：默认展开那层不摆（参照 XjsAtCandidates 对 XJTO_SORT 的
       !showCtl 跳过）；点 ∨ 或值区打字过滤时才露出来 */
    if (!showCtl && t.dim == TD_STAT) {
        QVector<TagOption> keep;
        keep.reserve(opts.size());
        for (const TagOption& o : opts) {
            if (o.value == QStringLiteral("多到少") || o.value == QStringLiteral("少到多")
                || o.value == QStringLiteral("取消排序")) continue;
            keep.push_back(o);
        }
        opts = keep;
    }
    /* 没人话的档才按“真没东西可点”收；有人话 = 至少那一行提示可看（参照“点 ∨ 也不至于开个空面板”） */
    if (opts.isEmpty() && hist.isEmpty() && TagPlainHint(t.dim).isEmpty()
        && !(showCtl && (TagAcceptsMatch(t.dim) || TagAcceptsTarget(t.dim)))) {
        AtMenuClose();   /* 没有候选 = 收起；删掉最后一条历史后不能把旧浮层留在屏上 */
        return;
    }
    if (m_win.IsEditingTag() && m_win.Tags().editIndex != idx) m_win.CloseTagEdit(false);
    if (!m_win.IsEditingTag()) m_win.OpenTagEdit(idx);
    FocusSearch(true);

    QVector<AtMenuRow> rows;
    /* 等价档切换（时间三档）：摆最前，“先选查哪一列，再选哪一段”（参照 altDims）；同属控制行，跟着 showCtl */
    if (showCtl) {
        static const int kTimeDims[3] = {TD_CTIME, TD_MTIME, TD_ATIME};
        bool isTime = false;
        for (int d : kTimeDims) if (t.dim == d) { isTime = true; break; }
        if (isTime) {
            /* 参照 XjsTagOptions 的 altDims 组：只列本机字段已开启的兄弟档（含自己），
               只剩一行可选项时连「切换字段」标题一起撤 */
            QVector<int> alts;
            for (int d : kTimeDims) {
                const QString field = TagFieldName(d, QString());
                if (!field.isEmpty() && !m_win.Eng().FieldEnabled(field)) continue;
                alts.push_back(d);
            }
            if (alts.size() > 1) {
                AtMenuRow h; h.header = true; h.label = Tr(QStringLiteral("搜索框.候选分组字段"));
                rows.push_back(h);
                for (int d : alts) {
                    const TagDef* dd = TagDefOf(d);
                    AtMenuRow r;
                    r.label = dd ? Tr(QString::fromUtf8(dd->labelKey)) : QString();
                    r.fieldDim = d;
                    r.checked = (t.dim == d);
                    rows.push_back(r);
                }
            }
        }
        if (t.dim == TD_PLUGIN) {
            HostedTagInfo self;
            if (PluginHost::Instance().HostedTagById(t.pluginId, t.tagId, &self) &&
                self.altKeys.size() > 1) {
                QVector<HostedTagInfo> alts;
                for (const QString& key : self.altKeys) {
                    HostedTagInfo sib;
                    if (!PluginHost::Instance().HostedTagById(t.pluginId, key, &sib)) continue;
                    if (sib.key == self.key) continue;
                    if (!sib.fieldKey.isEmpty() && !m_win.Eng().FieldEnabled(sib.fieldKey)) continue;
                    bool dup = false;
                    for (const HostedTagInfo& have : alts)
                        if (have.key == sib.key) { dup = true; break; }
                    if (!dup) alts.push_back(sib);
                }
                /* 参照 XjsTagOptions：插件等价档列表**不含自己**，且至少有两个可用兄弟档才摆标题 */
                if (alts.size() > 1) {
                    AtMenuRow h; h.header = true; h.label = Tr(QStringLiteral("搜索框.候选分组字段"));
                    rows.push_back(h);
                    for (const HostedTagInfo& sib : alts) {
                        AtMenuRow r;
                        r.label = sib.label;
                        r.fieldPluginId = t.pluginId;
                        r.fieldTagId = sib.key;
                        r.checked = false;
                        rows.push_back(r);
                    }
                }
            }
        }
    }
    if (!opts.isEmpty()) {
        /* 预设置自带 section 时按段摆标题（分组 30+ 项不分段没法看），否则沿用「可选输入」一统 */
        bool sectioned = false;
        for (const TagOption& o : opts)
            if (!o.section.isEmpty()) { sectioned = true; break; }
        QString lastSection;
        if (!sectioned) {
            AtMenuRow h; h.header = true; h.label = QStringLiteral("可选输入");
            rows.push_back(h);
        }
        for (const TagOption& o : opts) {
            if (sectioned) {
                const QString sec = o.section.isEmpty() ? QStringLiteral("可选输入") : o.section;
                if (sec != lastSection) {
                    AtMenuRow h; h.header = true; h.label = sec;
                    rows.push_back(h);
                    lastSection = sec;
                }
            }
            AtMenuRow r;
            r.label = o.label;
            r.hint = o.hint;
            r.word = o.value;
            r.keys = QStringList{o.label, o.value};   /* 参照 XjsAtCandidates：值行只比显示名与值，不比 hint */
            r.checked = (t.value == o.value);
            /* 统计档“排序”段不是值：勾选看 t.sort，不看值 */
            if (t.dim == TD_STAT) {
                if (o.value == QStringLiteral("多到少")) r.checked = (t.sort == 0);
                else if (o.value == QStringLiteral("少到多")) r.checked = (t.sort == 1);
                else if (o.value == QStringLiteral("取消排序")) r.checked = (t.sort < 0);
            }
            rows.push_back(r);
        }
    }
    if (showCtl && TagAcceptsMatch(t.dim)) {
        AtMenuRow h; h.header = true; h.label = QStringLiteral("匹配方式");
        rows.push_back(h);
        /* 参照 XJS_MATCH_OPTS：只有通配符/正则两行；未显式钉过的胶囊按本窗模式折算生效档打勾
           （参照 XjsHostedDimMatchOf：当前窗口是正则则勾正则，其余一律勾通配符） */
        const int effMatch = t.match >= 0 ? (t.match == 1 ? 1 : 0)
                                          : (m_win.Mode() == 1 ? 1 : 0);
        const struct { int m; const char* key; } kRows[] = {
            {0, "搜索模式.通配符"}, {1, "搜索模式.正则表达式"}
        };
        for (const auto& k : kRows) {
            AtMenuRow r;
            r.label = Tr(QString::fromUtf8(k.key));
            r.tagMatch = k.m;
            r.checked = (effMatch == k.m);
            rows.push_back(r);
        }
    }
    if (showCtl && TagAcceptsTarget(t.dim)) {
        AtMenuRow h; h.header = true; h.label = Tr(QStringLiteral("搜索框.匹配目标"));
        rows.push_back(h);
        const int eff = TagTargetEffective(t);
        for (int tg = TT_AUTO; tg <= TT_EXT; ++tg) {
            AtMenuRow r;
            r.label = Tr(TagTargetLabelKey(tg));
            r.tagTarget = tg;
            r.checked = (eff == tg);
            rows.push_back(r);
        }
    }
    /* 最近输入（参照 XjsAtCandidates 的胶囊历史段）：与预设重复的值不再列；点它值 + 匹配方式一起落地。
       右侧 hint = 当初钉的匹配方式；行尾 ✕ = 删这一条（回调在下面 onDelete）。 */
    {
        if (!hist.isEmpty()) {
            bool head = false;
            for (const TagHistEntry& e : hist) {
                bool live = false;
                for (const TagOption& o : opts)
                    if (o.value.compare(e.value, Qt::CaseInsensitive) == 0) { live = true; break; }
                if (live) continue;
                if (!head) {
                    AtMenuRow h; h.header = true; h.label = Tr(QStringLiteral("搜索框.候选分组历史"));
                    rows.push_back(h);
                    head = true;
                }
                AtMenuRow r;
                r.label = e.value;
                r.word = e.value;
                r.keys = QStringList{e.value};
                r.histMatch = e.match;
                r.hint = TagMatchHint(e.match);
                /* 插件档历史行把当初缓存的执行数据（查询）也带在提示列（参照 XjsTagOptions：
                   `匹配方式 · 查询`），光看值不知道它按什么查的 */
                if (!e.query.isEmpty()) {
                    if (!r.hint.isEmpty()) r.hint += QStringLiteral(" · ");
                    r.hint += e.query;
                }
                r.checked = (t.value == e.value);
                r.deletable = true;   /* 历史行行尾 ✕ */
                rows.push_back(r);
            }
        }
    }
    /* 人话提示垫最后一行（参照 XjsHostedTagOptions 尾部的 SEP + XJTO_HINT）：不抢预设/历史的位子
       （那才是有用的行），但在清单末尾恒定留一句「还能怎么写」，翻到底的人一定看得到；该档没有人话
       = 整段不加，也不会开出个空标题。它不是值：AtMenuRow.hintOnly 让它不可点、不可选 */
    {
        const QString plain = TagPlainHint(t.dim);
        if (!plain.isEmpty()) {
            /* 标题用中性文案：参照那行取的是 `搜索框.人话.分组` 这个**例子串**当标题，
               遇到分组档就变成「例子」当标题、下面再摆一遍同一句，纯重复；这里不跟 */
            AtMenuRow h; h.header = true; h.label = QStringLiteral("还能怎么写");
            rows.push_back(h);
            AtMenuRow r; r.label = plain; r.hintOnly = true;
            rows.push_back(r);
        }
    }
    if (rows.isEmpty()) { AtMenuClose(); return; }

    if (!m_atMenu) {
        m_atMenu = new AtMenuOverlay(this);
        m_atMenu->SetSkin(m_win.SkinColors());
    }
    m_atMenu->onActivate = [this](const AtMenuRow& row) { OnAtMenuActivate(row); };
    /* 历史行 ✕：删该条并按当前值重建候选（删空 = 浮层自然收起） */
    m_atMenu->onDelete = [this](const AtMenuRow& row) {
        if (m_at.Tag() < 0 || m_at.Tag() >= m_win.Tags().items.size()) return;
        TagHistoryForget(m_win.Tags().items[m_at.Tag()], row.word);
        const int keep = m_at.Tag();
        const bool forced = m_at.Forced();
        const int oldSel = m_atMenu ? m_atMenu->SelectedRowIndex() : -1;
        const int oldHover = m_atMenu ? m_atMenu->HoverRowIndex() : -1;
        const int oldTop = m_atMenu ? m_atMenu->TopSlot() : 0;
        ShowTagCandidates(keep, forced);
        /* 删除后片段未变：保留原选中行号/游标/滚动位置（原行失效或不可选才回第一条），
           避免删一条就把选中与滚动都跳回首行（参照 XjsAtMenuStep 的 refilter=false 分支） */
        if (m_atMenu && m_atMenu->isVisible())
            m_atMenu->RestoreAfterRebuild(oldSel, oldHover, oldTop);
    };
    m_at.BeginTag(idx, forced, showCtl);
    m_atMenu->SetRows(rows);
    const QString cur = m_win.IsEditingTag() ? m_win.Text() : QString();
    /* 值区里打了 `@`：按 `@` 之后的片段过滤（参照 XjsAtTriggerAt 起点的那层候选）；
       点 ∨ 明确展开的那层（forced）整段都算过滤片段，不再按 `@` 切片（参照 autoPop 的 frag = text）。
       dropExact = 整词打满的那条（参照 build(true) 的 dropExact）：每次过滤现算，不永久删行。 */
    const int atk = forced ? -1 : TagValueAtTrigger(cur);
    const QString dropExact = atk < 0 ? cur : QString();
    const QString filt = atk >= 0 ? cur.mid(atk + 1) : cur;
    if (!m_atMenu->SetFilter(filt, dropExact)) {
        if (!forced) {                        /* 打字自动弹：匹配不上就不摆 */
            if (m_atMenu->isVisible()) AtMenuClose();
            return;
        }
        /* ∨ 层被过滤/摘行掏空 → 退回“不带片段、不摘行”的整张清单（参照 184-192 行口径） */
        m_atMenu->SetRows(rows);
        m_atMenu->SetFilter(QString());
    }
    m_atMenu->show();
    AtMenuPlace();
    m_atMenu->raise();
    setFocus(Qt::OtherFocusReason);
    m_lastMenu = m_atMenu;
    update();
}

/* 插件菜单项：文件右键/搜索框/胶囊共用。票号用 3000 起，避开侧栏的 2000 段。 */
namespace {
constexpr int kPluginMenuItemBase = 3000;
struct PluginMenuPick {
    QString pluginId;
    QString command;
    QString title;
    int order = 0;
    bool separator = false;
};
}

static QJsonObject PluginTagInfoJson(XjsHostWindow* w, const InputTag& t, const QString& chainText) {
    /* 与参照 TagInfoJson 同一个七键形状；胶囊右键菜单与拖放 payload 的 "标签" 共用，
       插件不必为拖放再写一份解析。 */
    QString dimName;
    if (t.dim == TD_PLUGIN) dimName = t.label;
    else if (t.dim == TD_CMODE) dimName = t.value;
    else {
        const TagDef* td = TagDefOf(t.dim);
        if (td && td->aliases) dimName = QString::fromUtf8(td->aliases[0]);
    }
    TagStrip one;
    one.items.push_back(t);
    QString query;
    QString qerr;
    const QString qjson = w ? one.QueryJson(w->Window().Mode(), QString(),
                                            w->Window().ContentSearchSetting(), &qerr)
                            : QString();
    if (!qjson.isEmpty()) {
        const QJsonArray stages = QJsonDocument::fromJson(qjson.toUtf8()).array();
        if (!stages.isEmpty())
            query = stages.first().toObject().value(QStringLiteral("搜索词")).toString();
    }
    QJsonObject info;
    info.insert(QStringLiteral("档"), dimName);
    QString modeSrcKey;
    if (t.dim == TD_CMODE && t.modeActive >= 0 && t.modeActive < t.modeSources.size()) {
        const TagModeSource& src = t.modeSources.at(t.modeActive);
        if (src.plugin) {
            modeSrcKey = src.modeId.startsWith(QStringLiteral("p:"))
                             ? src.modeId
                             : QStringLiteral("p:%1:%2").arg(src.pluginId, src.modeId);
        } else {
            modeSrcKey = src.customId;
        }
    }
    info.insert(QStringLiteral("标识"),
                t.dim == TD_PLUGIN ? t.tagId : (t.dim == TD_CMODE ? modeSrcKey : QString()));
    info.insert(QStringLiteral("插件"), t.dim == TD_PLUGIN ? t.pluginId : QString());
    info.insert(QStringLiteral("值"), t.value);
    info.insert(QStringLiteral("文本"), one.ChainText(QString()));
    info.insert(QStringLiteral("查询"), query);
    info.insert(QStringLiteral("链"), chainText);
    return info;
}

static QString ModeSourceTypeText(const QString& type) {
    if (type == QStringLiteral("regex")) return Tr(QStringLiteral("搜索模式.正则表达式"));
    if (type == QStringLiteral("sql")) return QStringLiteral("SQL");
    if (type == QStringLiteral("lua")) return Tr(QStringLiteral("搜索模式.Lua过滤"));
    if (type == QStringLiteral("lua-exec")) return Tr(QStringLiteral("搜索模式.Lua执行"));
    return Tr(QStringLiteral("搜索模式.通配符"));
}

void XjsHostWindow::UpdateModeSourceHoverTimer() {
    const TagStrip& ts = m_win.Tags();
    const int tag = ts.hoverIndex;
    const int part = ts.hoverPart;
    const bool eligible = tag >= 0 && tag < ts.items.size() && part == 0 &&
                          ts.items.at(tag).dim == TD_CMODE &&
                          ts.items.at(tag).modeSources.size() > 1;
    if (eligible && (QApplication::mouseButtons() & Qt::LeftButton)) return;
    const int key = eligible ? tag : -1;
    if (key == m_modeSrcHoverKey) return;
    m_modeSrcHoverKey = key;
    m_modeSrcTimer.stop();
    if (eligible) m_modeSrcTimer.start();
}

/* 多来源模式胶囊：悬停 180ms 打开“切换搜索来源”菜单（参照 XjsHostedHoverTimer）。
   菜单项文本 = 模式名 (类型[: 简介])，当前来源打勾；来源失效显示“已删除自定义模式”。 */
void XjsHostWindow::ShowModeSourceMenu(int idx) {
    if (idx < 0 || idx >= m_win.Tags().items.size()) return;
    const InputTag& t = m_win.Tags().items.at(idx);
    if (t.dim != TD_CMODE || t.modeSources.size() < 2) return;
    if (m_win.Tags().hoverIndex != idx) return;
    const QVector<TagModeSource> sources = t.modeSources;
    const int active = t.modeActive;
    QVector<MenuItem> items;
    items.push_back({0, Tr(QStringLiteral("菜单.切换搜索来源")), QString(), false, false, false, true,
                     MenuIcon::None});
    for (int s = 0; s < sources.size(); ++s) {
        const TagModeSourceInfo info = TagResolveModeSource(sources.at(s));
        QString label = info.ok ? info.name : Tr(QStringLiteral("菜单.已删除自定义模式"));
        label += QStringLiteral(" (") + ModeSourceTypeText(info.ok ? info.type : QString());
        const QString desc = info.ok ? info.desc.trimmed() : QString();
        label += desc.isEmpty() ? QStringLiteral(")") : (QStringLiteral(": ") + desc + QLatin1Char(')'));
        items.push_back({1 + s, label, QString(), s == active, false, false, false, MenuIcon::None});
    }
    const QVector<QRectF> rects = m_win.Tags().Rects();
    if (idx >= rects.size()) return;
    const QRectF r = rects.at(idx);
    const QPoint anchor = ContentToGlobal(QPointF(r.left(), r.bottom()));
    auto* m = XjsMenu::Show(this, anchor, items, 220);
    m_lastMenu = m;
    m->onActivate = [this, idx, sources](int id) {
        const int s = id - 1;
        if (s < 0 || s >= sources.size()) return;
        PickModeSource(idx, sources.at(s));
    };
}

void XjsHostWindow::PickModeSource(int idx, const TagModeSource& source) {
    if (idx < 0 || idx >= m_win.Tags().items.size()) return;
    InputTag& t = m_win.Tags().items[idx];
    if (t.dim != TD_CMODE) return;
    int found = -1;
    for (int s = 0; s < t.modeSources.size(); ++s) {
        if (t.modeSources.at(s) == source) { found = s; break; }
    }
    if (found < 0 || found == t.modeActive) return;
    t.modeActive = found;
    m_win.UndoRecord();
    m_win.RefreshTagsLayout();
    StartSearch(true);   /* 来源变化：按当前输入重搜整链 */
    update();
}

static void AppendPluginMenuPicks(QVector<MenuItem>& items, const QVector<PluginMenuPick>& picks);

/* 胶囊右键 = 这一档的持久设置 + 这颗的出口（参照 TAGCFG 清单）；值/匹配方式/候选归 ∨ 那层。
   右键只作用于“打开菜单时点中的那一颗”，链一变就整份菜单作废。 */
void XjsHostWindow::ShowTagMenu(int idx, bool optionsOnly) {
    if (idx < 0 || idx >= m_win.Tags().items.size()) return;
    if (m_tagMenu) { m_tagMenu->hide(); m_tagMenu = nullptr; }
    const InputTag& t = m_win.Tags().items[idx];
    QVector<MenuItem> items;
    /* 头部 = 动的是哪一颗：与胶囊显示同源（前缀标记、值显示形都走 TagStrip::TagText） */
    items.push_back({0, m_win.Tags().TagText(t, true), QString(), false, false, false, true,
                     MenuIcon::None});
    /* 参照胶囊右键 TAGCFG 清单：只摆“这一档的设置 + 这颗的出口”。
       顺序 = 允许搜索记录 → [允许缓存数据] → 默认展开待选项 → 清空 → 复制 → 删除 → 收藏/反馈 → 插件项。 */
    if (TagFlagDeclared(t, kDimFlagHistory)) {
        const int rec = TagHistoryOf(t).size();
        items.push_back({mid::TagHistToggle, Tr(QStringLiteral("胶囊.允许搜索记录")),
                         rec > 0 ? Fmt(Tr(QStringLiteral("胶囊.已记录N")), {NumText(rec)}) : QString(),
                         TagFlagOn(t, kDimFlagHistory), false, false, false, MenuIcon::None});
    }
    if (TagFlagDeclared(t, kDimFlagCache))
        items.push_back({mid::TagCacheToggle, Tr(QStringLiteral("胶囊.允许缓存数据")), QString(),
                         TagFlagOn(t, kDimFlagCache), false, false, false, MenuIcon::None});
    if (TagFlagDeclared(t, kDimFlagAutoOpen))
        items.push_back({mid::TagAutoOpenToggle, Tr(QStringLiteral("胶囊.默认展开待选项")), QString(),
                         TagFlagOn(t, kDimFlagAutoOpen), false, false, false, MenuIcon::None});
    /* 清空项跟着「文件里真记过」走，与上面的显示开关无关（参照 TAGCFG_CLEAR 只看 nHist>0） */
    if (!TagHistoryOf(t).isEmpty())
        items.push_back({mid::TagHistClear, Tr(QStringLiteral("胶囊.清空搜索记录")), QString(),
                         false, false, false, false, MenuIcon::None});
    QVector<PluginMenuPick> tagPicks;
    QString copyWord;
    if (!optionsOnly) {
        /* 这颗胶囊真正提交给引擎的查询词（参照 TAGCFG_COPY 的 litWord 口径）；
           没有可执行查询（空值/读不懂/模式失效）就不摆“复制查询语句”。 */
        TagStrip one;
        one.items.push_back(t);
        const QString qjson = one.QueryJson(m_win.Mode(), QString(),
                                            m_win.ContentSearchSetting(), nullptr);
        if (!qjson.isEmpty()) {
            const QJsonArray arr = QJsonDocument::fromJson(qjson.toUtf8()).array();
            if (!arr.isEmpty())
                copyWord = arr.first().toObject().value(QStringLiteral("搜索词")).toString();
        }
        items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
        if (!copyWord.isEmpty())
            items.push_back({mid::TagCopyQuery, Tr(QStringLiteral("胶囊.复制查询语句")), QString(), false,
                             false, false, false, MenuIcon::None});
        items.push_back({mid::TagDel, Tr(QStringLiteral("通用词.删除")), QString(), false,
                         false, false, false, MenuIcon::None});
        /* 一句话胶囊：添加到收藏（参照 TAGCFG_FAV，预填整句让用户改成 {路径} 模板）/ 反馈解析问题 */
        if (t.dim == TD_AI && !t.value.isEmpty()) {
            items.push_back({mid::TagFav, Tr(QStringLiteral("胶囊.添加到收藏")), QString(), false,
                             false, false, false, MenuIcon::None});
            items.push_back({mid::TagFeedback, Tr(QStringLiteral("胶囊.反馈读不懂")), QString(), false,
                             false, false, false, MenuIcon::None});
        }

        /* 胶囊右键的插件追加项：问所有声明 tagMenu 的插件（不限归属），
           把这颗的档/值/人话形按 SDK 的七键形状发过去。 */
        {
            const QJsonObject info = PluginTagInfoJson(this, t, m_win.Tags().ChainText(m_win.Text()));
            const QString input = QString::fromUtf8(
                QJsonDocument(info).toJson(QJsonDocument::Compact));
            PluginHost& host = PluginHost::Instance();
            for (const QString& pid : host.Ids()) {
                if (!host.IsEnabled(pid) || !host.IsLoaded(pid) ||
                    !host.HasCapability(pid, QStringLiteral("tagMenu")))
                    continue;
                const QJsonArray arr = host.BuildMenu(pid, QStringLiteral("tag"), PluginToken(), {}, input);
                for (const QJsonValue& v : arr) {
                    if (!v.isObject()) continue;
                    const QJsonObject o = v.toObject();
                    PluginMenuPick pick;
                    pick.pluginId = pid;
                    pick.command = o.value(QStringLiteral("标识")).toString(
                        o.value(QStringLiteral("cmd")).toString());
                    pick.title = o.value(QStringLiteral("文字")).toString(
                        o.value(QStringLiteral("title")).toString());
                    pick.order = o.value(QStringLiteral("顺序")).toInt(0);
                    pick.separator = o.value(QStringLiteral("分隔")).toBool(false);
                    if (pick.separator || !pick.title.isEmpty()) tagPicks.push_back(pick);
                }
            }
            std::stable_sort(tagPicks.begin(), tagPicks.end(),
                             [](const PluginMenuPick& a, const PluginMenuPick& b) { return a.order < b.order; });
            AppendPluginMenuPicks(items, tagPicks);
        }
    }
    if (items.size() <= 1) return;
    const QPoint anchor = ContentToGlobal(QPointF(m_win.Tags().Rects().value(idx).right(),
                                                 m_win.Tags().Rects().value(idx).bottom()));
    auto* m = XjsMenu::Show(this, anchor, items, 210);
    m_lastMenu = m;
    m_tagMenu = m;
    m->onActivate = [this, idx, tagPicks, copyWord](int id) {
        const TagStrip& strip = m_win.Tags();
        if (idx < 0 || idx >= strip.items.size()) return;
        if (id >= kPluginMenuItemBase && id < kPluginMenuItemBase + tagPicks.size()) {
            const PluginMenuPick& p = tagPicks[id - kPluginMenuItemBase];
            if (!p.separator) PluginHost::Instance().Command(p.pluginId, p.command, PluginToken(), {}, XJS_PLUGIN_CTX_NONE);
            update();
            return;
        }
        const int idx2 = idx;
        if (id >= mid::TagFieldBase && id < mid::TagFieldBase + 3) {
            static const int kTimeDims[3] = {TD_CTIME, TD_MTIME, TD_ATIME};
            m_win.Tags().items[idx2].dim = kTimeDims[id - mid::TagFieldBase];
            TagClearDisplayOverride(m_win.Tags().items[idx2]);
            m_win.Tags().items[idx2].bad = false;
            m_win.RefreshTagsLayout();   /* 换档 = 标签名变，胶囊宽度变 */
            m_win.UndoRecord();
            StartSearch(true, false);
        } else if (id == mid::TagMatchFollow || id == mid::TagMatchWild || id == mid::TagMatchRegex) {
            m_win.Tags().items[idx2].match = (id == mid::TagMatchWild) ? 0
                                          : (id == mid::TagMatchRegex) ? 1 : -1;
            TagClearDisplayOverride(m_win.Tags().items[idx2]);
            m_win.RefreshTagsLayout();   /* [正则] 记号改变胶囊宽度 */
            m_win.UndoRecord();
            StartSearch(true, false);   /* 只改匹配档，不重新落账同一词 */
        } else if (id >= mid::TagTargetBase && id < mid::TagTargetBase + 5) {
            m_win.Tags().items[idx2].target = id - mid::TagTargetBase;
            TagClearDisplayOverride(m_win.Tags().items[idx2]);
            m_win.RefreshTagsLayout();   /* [目标] 记号改变胶囊宽度 */
            m_win.UndoRecord();
            StartSearch(true, false);
        } else if (id == mid::TagHistClear) {
            TagHistoryClear(strip.items[idx2]);   /* 清空这一档历史 */
        } else if (id == mid::TagHistToggle) {
            /* 开关当场生效（参照切完立即 XjsAtMenuStep）：正编着这颗就按新状态重问一轮候选层。
               关 = 不记也不列；已记的条目留在文件里（再打开就回来）。 */
            TagFlagSet(strip.items[idx2], kDimFlagHistory,
                       !TagFlagOn(strip.items[idx2], kDimFlagHistory));
            if (m_win.IsEditingTag() && m_win.Tags().editIndex == idx2) ShowTagCandidates(idx2, false);
        } else if (id == mid::TagCacheToggle) {
            TagFlagSet(strip.items[idx2], kDimFlagCache,
                       !TagFlagOn(strip.items[idx2], kDimFlagCache));
        } else if (id == mid::TagAutoOpenToggle) {
            TagFlagSet(strip.items[idx2], kDimFlagAutoOpen,
                       !TagFlagOn(strip.items[idx2], kDimFlagAutoOpen));
            if (m_win.IsEditingTag() && m_win.Tags().editIndex == idx2) {
                if (TagFlagOn(strip.items[idx2], kDimFlagAutoOpen)) ShowTagCandidates(idx2, false);
                else if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
            }
        } else if (id >= mid::TagHistBase && id < mid::TagHistBase + 20) {
            const QVector<TagHistEntry> hist = TagHistoryOf(strip.items[idx2]);
            const int hi = id - mid::TagHistBase;
            if (hi >= 0 && hi < hist.size()) {
                m_win.Tags().items[idx2].value = hist[hi].value;
                m_win.Tags().items[idx2].match = hist[hi].match;
                TagClearDisplayOverride(m_win.Tags().items[idx2]);
                m_win.Tags().items[idx2].bad = false;
                m_win.RefreshTagsLayout();   /* 值长度可能变 = 胶囊宽度变 */
                m_win.UndoRecord();
                StartSearch(true);
            }
        } else if (id >= mid::TagPresetBase && id < mid::TagTargetBase) {
            /* 上限到匹配目标段：不封顶会把 Feedback/FieldBase 一起吞进预设分支（反馈点了没反应） */
            const QVector<TagOption> opts2 = TagOptionsFor(strip.items[idx2]);
            const int oi = id - mid::TagPresetBase;
            if (oi >= 0 && oi < opts2.size()) {
                m_win.Tags().items[idx2].value = opts2[oi].value;
                TagClearDisplayOverride(m_win.Tags().items[idx2]);
                m_win.Tags().items[idx2].bad = false;
                m_win.RefreshTagsLayout();   /* 预设值长度可能变 = 胶囊宽度变 */
                m_win.UndoRecord();
                TagHistoryRemember(strip.items[idx2], opts2[oi].value,
                                   TagEffectiveMatch(strip.items[idx2], m_win.Mode()));
                if (strip.items[idx2].dim == TD_PLUGIN) SavePluginTagHistory(&App::Get());
                StartSearch(true);
            }
        } else if (id == mid::TagFeedback) {
            ShowFeedbackAsk(strip.items[idx2].value, m_win.ChainText());
        } else if (id == mid::TagFav) {
            ShowAiFavAsk(strip.items[idx2].value);
        } else if (id == mid::TagDel) {
            m_win.RemoveTag(idx2);
            TagsRemoved(idx2, idx2);
            StartSearch(true);
        } else if (id == mid::TagCopyQuery) {
            if (!copyWord.isEmpty()) {
                QGuiApplication::clipboard()->setText(copyWord);
                ShowToastType(Tr(QStringLiteral("状态栏.已复制")), 3);
            }
        }
        update();
    };
    m->onClosed = [this] {
        m_tagMenu = nullptr;
    };
}

/* 预览面板内指令分发（现有版 PreviewCommandAt 的 1/2/3/7/8 段） */
void XjsHostWindow::HandlePreviewCommand(int cmd) {
    const int fid = m_win.PreviewFileId();
    const RowInfo rd = (fid >= 0) ? m_win.Eng().Row(fid) : RowInfo();
    switch (cmd) {
    case 1:
        m_win.SetPreviewVisible(false);
        update();
        break;
    case 2:
        m_win.TogglePreviewWidth();
        break;
    case 3:
        m_win.TogglePreviewLock();
        break;
    case 4: {
        /* 复制驱动器序列号（现有版命令 4） */
        const QString hex = QStringLiteral("%1-%2")
                                .arg(rd.driveSerial >> 16, 4, 16, QLatin1Char('0'))
                                .arg(rd.driveSerial & 0xffff, 4, 16, QLatin1Char('0'))
                                .toUpper();
        QGuiApplication::clipboard()->setText(hex);
        break;
    }
    case 5:
    case 6:
        if (rd.valid && rd.isDrive) {
            /* 卷根前缀按平台拼：Windows 卷名是 `D:`（不带分隔符），引擎 LIKE 的反斜杠是
               转义符，目录边界必须写 `\\%`；POSIX 卷根就是 `/` 本身，`/` 不是 LIKE 元字符，
               直接 `/%`。照搬 Windows 的 `\\%`，mac/Linux 的前缀会变成“斜杠后跟字面反斜杠”，
               一条也匹配不到（2026-12-07 用户实测）。 */
            QString likeBase = rd.name;
#ifdef Q_OS_WIN
            if (likeBase.size() == 2 && likeBase.at(1) == QLatin1Char(':'))
                likeBase += QLatin1Char('\\');
            likeBase.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
#else
            if (!likeBase.endsWith(QLatin1Char('/'))) likeBase += QLatin1Char('/');
#endif
            const QString esc = likeBase.replace(QLatin1Char('\''), QStringLiteral("''"))
                                + QLatin1Char('%');
            QString sql;
            if (cmd == 5)
                sql = QStringLiteral("SELECT ParentPath, COUNT(*) AS cnt FROM alltable WHERE ParentPath LIKE '%1' GROUP BY ParentPath ORDER BY cnt DESC;").arg(esc);
            else
                sql = QStringLiteral("SELECT * FROM alltable WHERE IsDir=0 AND ParentPath LIKE '%1' AND Size > '100M' ORDER BY Size DESC;").arg(esc);
            ApplySearchMode(2);
            DevSetQuery(sql);
        }
        break;
    case 7:
        if (rd.valid) xjs::RevealInFolder(rd.path);
        break;
    case 8:
        /* 预览“打开”与列表打开同一条链（参照 XjsOpenFile：存在性检查/评分/打开后隐藏都由它统一决定） */
        if (fid >= 0) OpenFileId(fid);
        break;
    case 9:
        OpenLightbox();
        break;
    case 13: {
        /* 点图例 / 饼图切片 → 展开对应组（现有版同口径）。
           目录树里组号 ≠ 节点号：先把祖先链全展开，再落焦点到该目录节点 ——
           只展开叶子而祖先收着，行根本不在场上。 */
        const int gi = m_win.AggChartPick();
        if (gi >= 0 && gi < m_agg.GroupCount()) {
            if (m_dir.Active()) {
                const int ni = m_dir.Tree().NodeOfGroup(gi);
                if (ni >= 0) {
                    const QVector<int> chain = m_dir.Tree().Ancestors(ni);
                    for (const int c : chain)
                        m_dir.Expand(DirTree::Key(m_dir.Tree().Path(c)));
                    m_win.SetAggExpandedCount(m_dir.ExpandedCount());
                    RebuildDirRows(m_dir.Tree().Path(ni));
                }
            } else {
                m_agg.ToggleExpanded(gi);
                m_win.SetAggExpandedCount(m_agg.ExpandedCount());
                RebuildAggList(gi);
            }
        }
        break;
    }
    case 21: case 22: case 23: case 24:
        m_win.SetAggChartMetric(cmd - 21);
        update();
        break;
    case 25:
        m_win.ToggleAggChartIncludeOther();
        update();
        break;
    case 26:
        break;
    default:
        break;
    }
}

/* 插件菜单项：文件右键/搜索框/胶囊共用。票号用 3000 起，避开侧栏的 2000 段。 */
static void AppendPluginMenuPicks(QVector<MenuItem>& items, const QVector<PluginMenuPick>& picks) {
    if (picks.isEmpty()) return;
    if (!items.isEmpty()) items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
    QStringList plugins;
    for (const PluginMenuPick& p : picks)
        if (!p.separator && !plugins.contains(p.pluginId)) plugins.append(p.pluginId);
    const bool grouped = plugins.size() > 1;
    QString last;
    for (int i = 0; i < picks.size(); ++i) {
        const PluginMenuPick& p = picks[i];
        if (p.separator) {
            if (i > 0) items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
            continue;
        }
        if (grouped && p.pluginId != last) {
            items.push_back({0, PluginHost::Instance().DisplayName(p.pluginId), QString(),
                             false, false, false, true, MenuIcon::None});
            last = p.pluginId;
        }
        MenuItem mi;
        mi.id = kPluginMenuItemBase + i;
        mi.title = p.title;
        items.push_back(mi);
    }
}

/* 原生右键菜单构建：QMenu + 系统风格（Windows 上即系统菜单观感）。
   与自绘菜单吃同一份 MenuItem：分隔线/禁用/勾选/快捷键保留，分组标题与图标不带
   （原生菜单没有这两样）；插件项 id 走 QAction::data 回传，分发与自绘同一套。 */
static void BuildNativeCtxMenu(QMenu* menu, const QVector<MenuItem>& items) {
    for (const MenuItem& it : items) {
        if (it.header) continue;
        if (it.sep) { menu->addSeparator(); continue; }
        if (!it.children.isEmpty()) {
            QMenu* sub = menu->addMenu(it.title);
            BuildNativeCtxMenu(sub, it.children);
            continue;
        }
        QAction* a = menu->addAction(it.title);
        a->setEnabled(!it.disabled);
        a->setData(it.id);
        if (it.checked) {
            a->setCheckable(true);
            a->setChecked(true);
        }
        if (!it.sub.isEmpty()) {
            /* 快捷键右对齐显示（Win 菜单习惯）；Del/Shift+Enter 用 Qt 键值写法定死。 */
            QKeySequence seq;
            if (it.sub == QLatin1String("Del") || it.sub == QLatin1String("Delete"))
                seq = QKeySequence(Qt::Key_Delete);
            else if (it.sub == QLatin1String("Shift+Enter"))
                seq = QKeySequence(Qt::SHIFT | Qt::Key_Return);
            else
                seq = QKeySequence(it.sub);
            if (!seq.isEmpty()) {
                a->setShortcut(seq);
                a->setShortcutContext(Qt::WidgetShortcut);   /* 只在菜单打开期间生效，不抢全局键 */
            }
        }
    }
}

void XjsHostWindow::PopupCtxMenu(const QPoint& globalPos, const QVector<MenuItem>& items,
                                 const QStringList& 系统路径, std::function<void(int)> onActivate) {
    if (!m_win.NativeCtxMenu()) {
        auto* m = XjsMenu::Show(this, globalPos, items, 230);
        m_lastMenu = m;
        m->onActivate = std::move(onActivate);
        return;
    }
    /* 有实体路径（单选 1 项或多选若干项）→ 系统原生 IContextMenu（资源管理器同款：
       系统绘制、图标、第三方右键扩展）。TrackPopupMenuEx 是同步菜单循环，返回时用户
       已选完/取消，动词由 shell 自己执行；返回 false（创建失败/跨文件夹）才回退 QMenu。 */
    if (!系统路径.isEmpty() &&
        xjs::ShowShellContextMenu(reinterpret_cast<void*>(winId()), globalPos.x(),
                                  globalPos.y(), 系统路径))
        return;
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose, true);
    BuildNativeCtxMenu(menu, items);
    connect(menu, &QMenu::triggered, this, [fn = std::move(onActivate)](QAction* a) {
        if (fn) fn(a->data().toInt());
    });
    menu->popup(globalPos);
}

void XjsHostWindow::ShowContextMenu(const QPoint& globalPos, int row) {
    const bool one = (m_win.SelCount() <= 1);
    const int idx = row >= 0 ? row : m_win.PrimaryRow();
    const int fileId = (idx >= 0) ? m_win.IdAt(idx) : -1;
    /* 目录树节点行：负数 ID = 节点号。菜单比平铺组行多一个维度 —— 复制的是完整路径，
       "选中本组全部"只给纯叶子目录（有子目录时子树没展开，全选会漏，宁可不出这项）。 */
    if (fileId < 0 && idx >= 0 && m_dir.Active()) {
        const int ni = -fileId - 1;
        if (ni >= 0 && ni < m_dir.Tree().Count()) {
            const DirNode& node = m_dir.Tree().At(ni);
            const QString path = m_dir.Tree().Path(ni);
            const bool open = m_dir.IsExpanded(DirTree::Key(path));
            const bool canSelectAll = m_dir.Tree().ChildCount(ni) == 0 && m_dir.Tree().HasGroups(ni);
            QVector<MenuItem> items;
            items.push_back({mid::CtxGroupToggle,
                             Tr(open ? QStringLiteral("右键菜单.收起本组") : QStringLiteral("右键菜单.展开本组")),
                             QString(), false, false, false, false, MenuIcon::None});
            if (canSelectAll)
                items.push_back({mid::CtxGroupSelect,
                                 Fmt(Tr(QStringLiteral("右键菜单.选中本组")),
                                     {QString::number(node.count)}),
                                 QString(), false, false, false, false, MenuIcon::None});
            items.push_back({mid::CtxGroupCopy, Tr(QStringLiteral("右键菜单.复制组键")), QString(),
                             false, false, false, false, MenuIcon::CopyPath});
            /* 目录树节点：目录本身有实体路径 → 系统原生菜单可用 */
            PopupCtxMenu(globalPos, items, QStringList{path}, [this, ni, idx, open, path](int id) {
                if (id == mid::CtxGroupToggle) {
                    ToggleGroupRow(idx);
                } else if (id == mid::CtxGroupSelect) {
                    if (!open) ToggleGroupRow(idx);
                    int gr = -1;
                    for (int i = 0; i < m_win.RowCount(); ++i)
                        if (m_win.IdAt(i) == -(ni + 1)) { gr = i; break; }
                    if (gr >= 0) {
                        m_win.SetSelectedIndex(-1);
                        for (int i = gr + 1; i < m_win.RowCount(); ++i) {
                            const int fid = m_win.IdAt(i);
                            if (fid < 0) break;   /* 叶子节点下面就是自己的成员，到下一个节点行止 */
                            m_win.ToggleSelected(i);
                        }
                        update();
                        NotifySelectionChanged();
                    }
                } else if (id == mid::CtxGroupCopy) {
                    QGuiApplication::clipboard()->setText(path);
                }
            });
            return;
        }
    }
    /* 聚合组行：文件菜单每项都要 ID，组行没有 —— 换成组动作（展开/收起、选中本组、复制组键） */
    if (fileId < 0 && idx >= 0) {
        const int gi = -fileId - 1;
        if (gi >= 0 && gi < m_agg.GroupCount()) {
            const bool open = m_agg.IsExpanded(gi);
            const RowInfo grow = m_win.Eng().Row(-(gi + 1));
            const QString name = grow.name;
            QVector<MenuItem> giItems;
            giItems.push_back({mid::CtxGroupToggle,
                               Tr(open ? QStringLiteral("右键菜单.收起本组") : QStringLiteral("右键菜单.展开本组")),
                               QString(), false, false, false, false, MenuIcon::None});
            giItems.push_back({mid::CtxGroupSelect,
                               Fmt(Tr(QStringLiteral("右键菜单.选中本组")),
                                   {QString::number(grow.childCount)}),
                               QString(), false, false, false, false, MenuIcon::None});
            giItems.push_back({mid::CtxGroupCopy, Tr(QStringLiteral("右键菜单.复制组键")), QString(),
                               false, false, false, false, MenuIcon::Copy});
            /* 聚合组行是虚拟分组（无实体路径）→ 始终自绘菜单 */
            PopupCtxMenu(globalPos, giItems, QStringList(), [this, gi, idx, open, grow](int id) {
                if (id == mid::CtxGroupToggle) {
                    ToggleGroupRow(idx);
                } else if (id == mid::CtxGroupSelect) {
                    if (!open) ToggleGroupRow(idx);
                    int gr = -1;
                    for (int i = 0; i < m_win.RowCount(); ++i)
                        if (m_win.IdAt(i) == -(gi + 1)) { gr = i; break; }
                    if (gr >= 0) {
                        m_win.SetSelectedIndex(-1);
                        for (int i = gr + 1; i < m_win.RowCount(); ++i) {
                            const int fid = m_win.IdAt(i);
                            if (fid < 0) break;
                            m_win.ToggleSelected(i);
                        }
                        update();
                        NotifySelectionChanged();
                    }
                } else if (id == mid::CtxGroupCopy) {
                    if (gi >= 0 && gi < m_agg.GroupCount())
                        QGuiApplication::clipboard()->setText(grow.name);
                }
            });
            return;
        }
    }

    RowInfo rd;
    if (fileId >= 0) rd = m_win.Eng().Row(fileId);
    const bool isDrive = rd.valid && rd.isDrive;
    /* 参照 XjsShowContextMenu：别名字段未开启时该项置灰（不是点了才提示） */
    const bool aliasOn = m_win.Eng().AliasFieldEnabled();

    QVector<MenuItem> items;
    if (one) {
        /* 项序/文案/图标 = 现有版 XjsShowContextMenu（打开/打开路径/搜索此文件夹/重命名/设置别名/
           剪切/复制/复制名称/复制路径/删除/属性） */
        items.push_back({mid::CtxOpen, Tr(QStringLiteral("通用词.打开")), QString(), false, false, false, false, MenuIcon::Open});
#ifdef Q_OS_WIN
        /* 打开方式：级联子菜单（位于“打开”之下、“打开路径”之上，参照资源管理器）。
           目录/驱动器没有该语义 → 置灰；文件一律可用：有推荐应用就列在前面（带应用图标），
           末尾固定给「选择其他应用」（系统选择器）；未知扩展名没有推荐应用也照常能点开
           子菜单选「选择其他应用」（参照资源管理器对未知类型的处理）。 */
        {
            MenuItem ow;
            ow.id = mid::CtxOpenWith;
            ow.title = Tr(QStringLiteral("右键菜单.打开方式"));
            ow.icon = MenuIcon::Open;
            ow.disabled = isDrive || rd.isDir;
            if (!ow.disabled) {
                const QVector<xjs::OpenWithEntry> apps = xjs::OpenWithApps(m_win.Eng().PathOf(fileId));
                for (int i = 0; i < apps.size() && i < 100; ++i) {
                    MenuItem a;
                    a.id = mid::CtxOpenWithAppBase + i;
                    a.title = apps.at(i).name;
                    a.iconPix = apps.at(i).icon;
                    ow.children.push_back(a);
                }
                if (!ow.children.isEmpty()) {
                    MenuItem sep;
                    sep.sep = true;
                    ow.children.push_back(sep);
                }
                MenuItem other;
                other.id = mid::CtxOpenWithChoose;
                other.title = Tr(QStringLiteral("右键菜单.选择其他应用"));
                ow.children.push_back(other);
            }
            items.push_back(ow);
        }
#endif
        items.push_back({mid::CtxOpenPath, Tr(QStringLiteral("右键菜单.打开路径")), QString(), false, false, false, false, MenuIcon::Folder});
        items.push_back({mid::CtxSearchHere, Tr(QStringLiteral("右键菜单.搜索此文件夹")), QStringLiteral("Shift+Enter"), false, false, false, false, MenuIcon::Search});
        items.push_back({mid::CtxRename, Tr(QStringLiteral("右键菜单.重命名")), QStringLiteral("F2"), false, isDrive, false, false, MenuIcon::Rename});
        items.push_back({mid::CtxAlias, Tr(QStringLiteral("右键菜单.设置别名")), QString(), false, !aliasOn, false, false, MenuIcon::Alias});
        items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
        items.push_back({mid::CtxCut, Tr(QStringLiteral("编辑菜单.剪切")), QStringLiteral("Ctrl+X"), false, isDrive, false, false, MenuIcon::Cut});
        items.push_back({mid::CtxCopy, Tr(QStringLiteral("通用词.复制")), QStringLiteral("Ctrl+C"), false, isDrive, false, false, MenuIcon::Copy});
        items.push_back({mid::CtxCopyName, Tr(QStringLiteral("右键菜单.复制名称")), QString(), false, false, false, false, MenuIcon::Rename});
        items.push_back({mid::CtxCopyPath, Tr(QStringLiteral("右键菜单.复制路径")), QString(), false, false, false, false, MenuIcon::CopyPath});
        items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
        items.push_back({mid::CtxDelete, Tr(QStringLiteral("通用词.删除")), QStringLiteral("Del"), false, isDrive, false, false, MenuIcon::Delete});
        items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
        items.push_back({mid::CtxProps, Tr(QStringLiteral("右键菜单.属性")), QString(), false, false, false, false, MenuIcon::Gear});
    } else {
        items.push_back({mid::CtxOpenMulti, Tr(QStringLiteral("通用词.打开")), QString(), false, false, false, false, MenuIcon::Open});
        items.push_back({mid::CtxOpenPathMulti, Tr(QStringLiteral("右键菜单.打开路径")), QString(), false, false, false, false, MenuIcon::Folder});
        items.push_back({mid::CtxSearchHere, Tr(QStringLiteral("右键菜单.搜索此文件夹")), QStringLiteral("Shift+Enter"), false, false, false, false, MenuIcon::Search});
        items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
        items.push_back({mid::CtxCut, Tr(QStringLiteral("编辑菜单.剪切")), QStringLiteral("Ctrl+X"), false, false, false, false, MenuIcon::Cut});
        items.push_back({mid::CtxCopy, Tr(QStringLiteral("通用词.复制")), QStringLiteral("Ctrl+C"), false, false, false, false, MenuIcon::Copy});
        items.push_back({mid::CtxCopyName, Tr(QStringLiteral("右键菜单.复制名称")), QString(), false, false, false, false, MenuIcon::Rename});
        items.push_back({mid::CtxCopyPath, Tr(QStringLiteral("右键菜单.复制路径")), QString(), false, false, false, false, MenuIcon::CopyPath});
        items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
        items.push_back({mid::CtxAlias, Tr(QStringLiteral("右键菜单.设置别名")), QString(), false, !aliasOn, false, false, MenuIcon::Alias});
        items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
        items.push_back({mid::CtxDelete, Tr(QStringLiteral("通用词.删除")), QStringLiteral("Del"), false, false, false, false, MenuIcon::Delete});
        items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
        /* 多选也保留“属性”（用户 2026-12-02 口径“多选时,属性不见了”）：走合并属性表，
           不是只弹主选中项；与单选菜单末项同 id、同图标。 */
        items.push_back({mid::CtxProps, Tr(QStringLiteral("右键菜单.属性")), QString(), false, false, false, false, MenuIcon::Gear});
    }
    const QVector<AiFav> favs = LoadAiFavs();
    if (!favs.isEmpty()) {
        FavCtx cx;
        const bool hasCtx = one && rd.valid && FavCtxOf(rd, &cx);
        QVector<MenuItem> children;
        for (int i = 0; i < favs.size() && i < 200; ++i) {
            const AiFav& f = favs[i];
            MenuItem it;
            it.id = mid::FavBase + i;
            it.title = f.name.isEmpty() ? f.text : f.name;
            const bool hasPh = f.text.contains(QLatin1Char('{'));
            if (!one && hasPh) {
                it.disabled = true;
                it.sub = Tr(QStringLiteral("收藏.仅单选"));
            } else if (one && !hasCtx && hasPh) {
                it.disabled = true;
                it.sub = Tr(QStringLiteral("收藏.不可用"));
            } else if (one && hasCtx && !f.target.isEmpty() &&
                       f.target == (cx.isDir ? QStringLiteral("文件") : QStringLiteral("文件夹"))) {
                it.disabled = true;
                it.sub = Tr(cx.isDir ? QStringLiteral("收藏.仅文件") : QStringLiteral("收藏.仅文件夹"));
            } else if (one && hasCtx && hasPh) {
                QString out, why;
                if (!FavSubstitute(f, cx, &out, &why)) {
                    it.disabled = true;
                    it.sub = why.isEmpty() ? Tr(QStringLiteral("收藏.不可用")) : Tr(why);
                }
            }
            children.push_back(it);
        }
        if (!items.isEmpty() && !items.back().sep)
            items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
        MenuItem parent;
        parent.title = Tr(QStringLiteral("右键菜单.一句话收藏"));
        parent.children = children;
        items.push_back(parent);
    }

    /* 插件文件右键菜单：清单「菜单」静态项 + BuildMenu("fileCtx") 动态项；
       选中集一起交给 OnCommand，插件按 FileId 自取路径/名称。 */
    QVector<PluginMenuPick> pluginPicks;
    QVector<int> ctxIds;
    if (m_win.SelCount() > 0) {
        for (int r : m_win.SelectedRows()) {
            const int fid = m_win.IdAt(r);
            if (fid >= 0 && !ctxIds.contains(fid)) ctxIds.append(fid);
        }
    }
    if (fileId >= 0 && !ctxIds.contains(fileId)) ctxIds.append(fileId);
    const int ctxKind = isDrive ? XJS_PLUGIN_CTX_DRIVE
                       : (rd.isDir ? XJS_PLUGIN_CTX_DIR : XJS_PLUGIN_CTX_FILE);
    if (!ctxIds.isEmpty()) {
        PluginHost& host = PluginHost::Instance();
        for (const QString& pid : host.Ids()) {
            if (!host.IsEnabled(pid) || !host.IsLoaded(pid) ||
                !host.HasCapability(pid, QStringLiteral("fileContextMenu")))
                continue;
            auto addItems = [&](const QJsonArray& arr, bool staticManifest) {
                for (const QJsonValue& v : arr) {
                    if (!v.isObject()) continue;
                    const QJsonObject o = v.toObject();
                    if (staticManifest) {
                        const QString when = o.value(QStringLiteral("时机")).toString();
                        if (!when.isEmpty() && when != QLatin1String("any")) {
                            if (when == QLatin1String("file") && ctxKind != XJS_PLUGIN_CTX_FILE) continue;
                            if (when == QLatin1String("dir") && ctxKind != XJS_PLUGIN_CTX_DIR) continue;
                            if (when == QLatin1String("drive") && ctxKind != XJS_PLUGIN_CTX_DRIVE) continue;
                        }
                        QStringList exts;
                        const QJsonValue ev = o.value(QStringLiteral("扩展名"));
                        if (ev.isArray()) for (const QJsonValue& x : ev.toArray()) exts << x.toString();
                        else if (ev.isString()) exts << ev.toString();
                        if (!exts.isEmpty() && !exts.contains(QStringLiteral("*"))) {
                            if (ctxKind != XJS_PLUGIN_CTX_FILE) continue;
                            bool allHit = true;
                            for (int fid : ctxIds) {
                                const RowInfo fr = m_win.Eng().Row(fid);
                                const QString ext = QFileInfo(fr.name).suffix().toLower();
                                if (!exts.contains(ext, Qt::CaseInsensitive)) { allHit = false; break; }
                            }
                            if (!allHit) continue;
                        }
                    }
                    PluginMenuPick pick;
                    pick.pluginId = pid;
                    pick.command = o.value(QStringLiteral("标识")).toString(
                        o.value(QStringLiteral("cmd")).toString());
                    pick.title = o.value(QStringLiteral("文字")).toString(
                        o.value(QStringLiteral("title")).toString());
                    pick.order = o.value(QStringLiteral("顺序")).toInt(0);
                    pick.separator = o.value(QStringLiteral("分隔")).toBool(false);
                    if (pick.separator || !pick.title.isEmpty()) pluginPicks.push_back(pick);
                }
            };
            addItems(host.StaticMenus(pid), true);
            addItems(host.BuildMenu(pid, QStringLiteral("fileCtx"), PluginToken(), ctxIds, QString()), false);
        }
        std::stable_sort(pluginPicks.begin(), pluginPicks.end(),
                         [](const PluginMenuPick& a, const PluginMenuPick& b) { return a.order < b.order; });
        AppendPluginMenuPicks(items, pluginPicks);
    }

    /* 系统原生 Shell 菜单：单选 = 该行路径；多选 = 全部选中项路径。
       单选取实际行文件 ID 的引擎路径（rd.path 对驱动器/组行可能为空，不能只靠它）；
       多选时若选中项跨文件夹，ShowShellContextMenu 返回 false 自动回退 QMenu。 */
    QStringList sysPaths;
    if (!one) {
        for (int r : m_win.SelectedRows()) {
            const int fid = m_win.IdAt(r);
            if (fid < 0) continue;
            const QString p = m_win.Eng().PathOf(fid);
            if (!p.isEmpty() && !sysPaths.contains(p)) sysPaths << p;
        }
    } else if (fileId >= 0) {
        const QString p = m_win.Eng().PathOf(fileId);
        if (!p.isEmpty()) sysPaths << p;
    }
    PopupCtxMenu(globalPos, items, sysPaths, [this, pluginPicks, ctxIds, ctxKind](int id) {
        if (id >= kPluginMenuItemBase && id < kPluginMenuItemBase + pluginPicks.size()) {
            const PluginMenuPick& p = pluginPicks[id - kPluginMenuItemBase];
            if (!p.separator)
                PluginHost::Instance().Command(p.pluginId, p.command, PluginToken(), ctxIds, ctxKind);
            update();
            return;
        }
        OnMenuAction(id);
    });
}
bool XjsHostWindow::ActivateIndexedMenuCommand(int id) {
    if (id >= mid::FavBase && id < mid::FavBase + 200) {   /* 一句话收藏：套到当前选中项 */
        const int fi = id - mid::FavBase;
        const QVector<AiFav> favs = LoadAiFavs();
        if (fi < 0 || fi >= favs.size()) return true;
        const int row = m_win.PrimaryRow();
        const int fid = (row >= 0) ? m_win.IdAt(row) : -1;
        RowInfo rd;
        if (fid >= 0) rd = m_win.Eng().Row(fid);
        const AiFav& f = favs[fi];
        FavCtx cx;
        QString text = f.text;
        QString why;
        if (!FavCtxOf(rd, &cx) || !FavSubstitute(f, cx, &text, &why)) {
            m_win.SetStatusText(why.isEmpty() ? Tr(QStringLiteral("收藏.不可用")) : Tr(why));
            update();
            return true;
        }
        if (!f.target.isEmpty() && f.target == (cx.isDir ? QStringLiteral("文件") : QStringLiteral("文件夹"))) {
            m_win.SetStatusText(Tr(cx.isDir ? QStringLiteral("收藏.仅文件") : QStringLiteral("收藏.仅文件夹")));
            update();
            return true;
        }
        FocusSearch(true);
        m_win.SetAiSentence(text);
        StartSearch(true);
        update();
        return true;
    }

    /* 自定义模式段（模式菜单）：下标 → 打开菜单时的 id 快照，不拿过滤器下标直索引全局表 */
    if (id >= mid::CmodeEditBase && id < mid::CmodeEditBase + 100) {
        const int idx = id - mid::CmodeEditBase;
        if (m_modeMenu.HasCustom(idx)) ShowModeDlg(true, m_modeMenu.CustomId(idx));
        return true;
    }
    if (id >= mid::CmodeDelBase && id < mid::CmodeDelBase + 100) {
        const int idx = id - mid::CmodeDelBase;
        if (!m_modeMenu.HasCustom(idx)) return true;
        const QString modeId = m_modeMenu.CustomId(idx);
        auto& list = App::Get().customModes;
        for (int i = 0; i < list.size(); ++i) {
            if (list[i].id != modeId) continue;
            list.remove(i);
            SaveCustomModes(&App::Get());
            const bool chainChanged = PurgeCustomModeTags(m_win, modeId);
            if (chainChanged) StartSearch(true, false);
            ShowToastType(Tr(QStringLiteral("模式对话框.已删除")), 3);
            update();
            return true;
        }
        return true;
    }
    if (id >= mid::PluginModeBase && id < mid::PluginModeBase + 100) {
        const int idx = id - mid::PluginModeBase;
        const PluginModeInfo* pm = m_modeMenu.Plugin(idx);
        if (pm) {
            if (pm->takeover()) {
                /* 接管型：模板为空，宿主不造标签；把当前框内文字交给插件驱动。 */
                if (PluginHost::Instance().SearchMode(pm->pluginId, pm->modeId, PluginToken(), m_win.Text())) {
                    FocusSearch(true);
                    update();
                    return true;
                }
                ShowToast(QStringLiteral("插件搜索模式不可用"), true);
                return true;
            }
            AddPluginModeTag(m_win, *pm);
            FocusSearch(true);
            StartSearch(true);
            update();
            return true;
        }
        return true;
    }
    if (id >= mid::CmodeBase && id < mid::CmodeBase + 100) {
        const int idx = id - mid::CmodeBase;
        if (!m_modeMenu.HasCustom(idx)) return true;
        CustomMode* cm = FindCustomMode(m_modeMenu.CustomId(idx));
        if (!cm) return true;
        if (cm->type == QStringLiteral("lua-exec")) {
            m_win.ClearTags();   /* 执行型：不进链（参照 WordAsTag 的清链分支；清链带布局重算） */
            TagsRemoved(0, INT_MAX);
            m_win.RelayoutForZoom();
            StartCustomLuaExec(cm->tpl);
            FocusSearch(true);
            update();
            return true;
        }
        AddCustomModeTag(m_win, *cm);
        FocusSearch(true);
        StartSearch(true);
        update();
        return true;
    }
    return false;
}

QStringList XjsHostWindow::SelectedPaths() {
    QStringList out;
    if (m_win.SelCount() > 0) {
        for (int row : m_win.SelectedRows()) {
            const QString path = m_win.Eng().PathOf(m_win.IdAt(row));
            if (!path.isEmpty()) out << path;
        }
    } else {
        const QString path = m_win.Eng().PathOf(m_win.SelectedFileId());
        if (!path.isEmpty()) out << path;
    }
    return out;
}

QStringList XjsHostWindow::SelectedNames() {
    QStringList out;
    for (int row : m_win.SelectedRows()) {
        const QString name = m_win.Eng().NameOf(m_win.IdAt(row));
        if (!name.isEmpty()) out << name;
    }
    return out;
}

bool XjsHostWindow::ActivateContextMenuCommand(int id) {
#ifdef Q_OS_WIN
    /* 打开方式子菜单第 i 个推荐应用（父项 CtxOpenWith 带 children，点它只展开子面板，
       不进这里）。存在性检查与“打开”同口径（OpenFileId）。 */
    if (id >= mid::CtxOpenWithAppBase && id < mid::CtxOpenWithAppBase + 100) {
        const QVector<int> ids = SelectedFileIdsSorted();
        if (ids.isEmpty()) return true;
        const QString path = m_win.Eng().PathOf(ids.first());
        if (path.isEmpty()) return true;
        if (!QFileInfo::exists(path)) {
            ShowConfirmAsk(ConfirmAskKind::Missing, {}, path);
            return true;
        }
        xjs::OpenWithApp(path, id - mid::CtxOpenWithAppBase);
        return true;
    }
    if (id == mid::CtxOpenWithChoose) {
        const QVector<int> ids = SelectedFileIdsSorted();
        if (ids.isEmpty()) return true;
        const QString path = m_win.Eng().PathOf(ids.first());
        if (path.isEmpty()) return true;
        if (!QFileInfo::exists(path)) {
            ShowConfirmAsk(ConfirmAskKind::Missing, {}, path);
            return true;
        }
        xjs::OpenWithChooseOther(path);
        return true;
    }
#endif
    switch (id) {
    case mid::CtxOpen:
        OpenSelected();
        return true;
    case mid::CtxOpenMulti:
        OpenMultiSelected();
        return true;
    case mid::CtxOpenPath:
        RevealSelected();
        return true;
    case mid::CtxOpenPathMulti:
        RevealMultiSelected();
        return true;
    case mid::CtxSearchHere: {
        /* 选中集 → 目录（目录=自身、文件=父目录、盘根补尾斜杠）去重，追加路径条件 */
        QStringList dirs;
        QStringList seen;
        for (int row : m_win.SelectedRows()) {
            const int fid = m_win.IdAt(row);
            const QString path = m_win.Eng().PathOf(fid);
            if (path.isEmpty()) continue;
            QString dir;
            if (m_win.Eng().IsDriveId(fid)) {
                dir = path;
                if (dir.size() == 2 && dir.at(1) == QLatin1Char(':')) dir += QLatin1Char('\\');
                if (!dir.endsWith(QLatin1Char('/')) && !dir.endsWith(QLatin1Char('\\')))
                    dir += QDir::separator();
            } else if (m_win.Eng().IsDirId(fid)) {
                dir = path;
            } else {
                dir = QFileInfo(path).path();
            }
            if (dir.isEmpty() || XjsPathListContains(seen, dir)) continue;
            seen << dir;
            dirs << dir;
            if (dirs.size() >= 32) break;
        }
        if (m_win.SetPathTags(dirs)) StartSearch(true);
        return true;
    }
    case mid::CtxProps:
        ShowPropertiesSelected();
        return true;
    case mid::CtxAlias:
        ShowAliasAsk();
        return true;
    case mid::CtxCopyName:
        QGuiApplication::clipboard()->setText(SelectedNames().join(QLatin1Char('\n')));
        return true;
    case mid::CtxCopyPath:
        QGuiApplication::clipboard()->setText(SelectedPaths().join(QLatin1Char('\n')));
        return true;
    case mid::CtxCopy:
    case mid::CtxCut:
        SetFileClipboard(SelectedPaths(), id == mid::CtxCut);
        return true;
    case mid::CtxDelete:
        AskDeleteSelected(false);
        return true;
    case mid::CtxRename: {
        /* 重命名（参照 main.cpp case 9：仅单选落地；驱动器给提示，组行自拒） */
        if (m_win.SelCount() == 1) {
            const int idx = m_win.SelectedIndex();
            const int fid = m_win.IdAt(idx);
            const bool isDrive = (fid >= 0 && m_win.Eng().Row(fid).isDrive);
            if (idx >= 0 && !StartRenameFor(idx) && isDrive)
                m_win.SetStatusText(Tr(QStringLiteral("状态栏.驱动器不可重命名")));
            update();
        }
        return true;
    }
    default:
        return false;
    }
}

/* 整块图表视图 (list.paint 插件)：列表区点击/导航短路的判据。
   插件被禁用/卸载 (HasListPaint 变假) 后自动回落正常列表，不会卡在空白页。 */
bool XjsHostWindow::ChartListActive() const {
    return m_win.ChartView() && PluginHost::Instance().HasListPaint();
}

/* ☰ 图表视图子菜单点脚本：写/改 @图表:脚本名 胶囊并重搜 —— 视图开关由 SyncChartCapsule 按胶囊同步，
   不再拿配置里的默认脚本直接开图（没有胶囊就不跑任何脚本）。 */
void XjsHostWindow::ApplyChartScript(const QString& script) {
    const QString name = script.trimmed();
    if (name.isEmpty()) return;
    if (m_win.IsEditingTag()) {
        const TagStrip& tse = m_win.Tags();
        const bool chartEdit = tse.editIndex >= 0 && tse.editIndex < tse.items.size()
                               && tse.items[tse.editIndex].dim == TD_CHART;
        m_win.CloseTagEdit(chartEdit);   /* 正在改 @图表 胶囊 = 半句作废由菜单值覆盖；别的胶囊照常收口提交 */
    }
    if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();
    TagStrip& ts = m_win.Tags();
    int at = -1;
    for (int i = 0; i < ts.items.size(); ++i)
        if (ts.items[i].dim == TD_CHART) { at = i; break; }
    if (at >= 0) {
        for (int i = ts.items.size() - 1; i > at; --i)
            if (ts.items[i].dim == TD_CHART) ts.Remove(i);   /* 历史数据/外部注入残留的多颗图表胶囊收敛成一颗 */
        InputTag& t = ts.items[at];
        t.value = name;
        t.bad = false;
        TagClearDisplayOverride(t);
        TagHistoryRemember(t, name, TagEffectiveMatch(t, m_win.Mode()));
        m_win.RefreshTagsLayout();
        m_win.UndoRecord();
    } else {
        m_win.AddTag(TD_CHART, name);   /* 链尾追加一颗 @图表:脚本名 */
        if (!m_win.Tags().items.isEmpty()) {
            InputTag& t = m_win.Tags().items.last();
            TagHistoryRemember(t, name, TagEffectiveMatch(t, m_win.Mode()));
        }
    }
    m_win.SetChartScrollY(0);
    m_chartCapsuleScript.clear();   /* 切视图/换页统一交给 SyncChartCapsule 按新胶囊判定 */
    StartSearch(true);
    FocusSearch(true);
    update();
}

/* @图表:<脚本> 胶囊：已收口且值非空才算数；正在就地编辑的那颗不生效（收口后才进页） */
QString XjsHostWindow::ChartCapsuleScript() const {
    const TagStrip& ts = m_win.Tags();
    for (int i = 0; i < ts.items.size(); ++i) {
        const InputTag& t = ts.items[i];
        if (t.dim != TD_CHART || i == ts.editIndex) continue;
        const QString v = t.value.trimmed();
        if (!v.isEmpty()) return v;
    }
    return QString();
}

bool XjsHostWindow::HasChartCapsule() const {
    for (const InputTag& t : m_win.Tags().items)
        if (t.dim == TD_CHART) return true;
    return false;
}

void XjsHostWindow::SyncChartCapsule() {
    const QString script = ChartCapsuleScript();
    if (script == m_chartCapsuleScript) return;
    const bool had = !m_chartCapsuleScript.isEmpty();
    m_chartCapsuleScript = script;
    if (!script.isEmpty()) {
        /* 胶囊进来 = 整块自绘页（插件没在位时 ChartListActive 自然回落普通列表） */
        if (PluginHost::Instance().HasListPaint() && !m_win.ChartView())
            SetPluginBlockMode(true);
    } else if (had && m_win.ChartView()) {
        /* 胶囊被摘掉 / 改成空 = 退出自绘页 */
        SetPluginBlockMode(false);
    }
}

void XjsHostWindow::RemoveChartCapsulesQuiet() {
    TagStrip& ts = m_win.Tags();
    bool any = false;
    for (const InputTag& t : ts.items)
        if (t.dim == TD_CHART) { any = true; break; }
    if (!any) {
        m_chartCapsuleScript.clear();
        return;
    }
    if (m_win.IsEditingTag() && ts.editIndex >= 0 && ts.editIndex < ts.items.size()
        && ts.items[ts.editIndex].dim == TD_CHART)
        m_win.CloseTagEdit(true);
    for (int i = ts.items.size() - 1; i >= 0; --i)
        if (i < ts.items.size() && ts.items[i].dim == TD_CHART) m_win.RemoveTag(i);
    TagsRemoved(0, INT_MAX);
    m_chartCapsuleScript.clear();
    /* 胶囊摘了但结果没换：给插件一次 SEARCH_COMPLETE，没有图表脚本就清掉旧图快照回到普通列表 */
    if (xjs_result* r = m_win.Eng().ResultHandle())
        PluginHost::Instance().DispatchEvent(XJS_PLUGIN_EVT_SEARCH_COMPLETE, PluginToken(), r);
}

void XjsHostWindow::SchedulePluginListInputs(const QVector<PluginListInputSpec>& specs) {
    if (!m_listInputs) return;
    QTimer::singleShot(0, this, [this, specs] {
        if (m_listInputs) m_listInputs->Sync(specs);
        RaiseHostOverlays();
    });
}

/* 通用层序: list.paint 控件只是宿主普通子控件, 不参与抢顶层; 在显示的宿主浮层按固定顺序
   re-raise 压在控件之上 (与创建先后无关, 每帧 Sync 后调一次即可保持)。 */
void XjsHostWindow::RaiseHostOverlays() {
    if (m_pluginPanelWidget && m_pluginPanelWidget->isVisible()) m_pluginPanelWidget->raise();
    if (m_atMenu && m_atMenu->isVisible()) m_atMenu->raise();
    /* 失焦暗化层在插件面板/@ 候选之上、模态层与 Toast 之下；每次 list.paint 控件同步后随本表复抬，
       防止面板 raise 后盖住失焦暗化。Windows 分层 HWND 同时在 native 同级 Z 序中随 raise 置顶。 */
    if (m_dimOverlay && m_dimOverlay->isVisible()) m_dimOverlay->raise();
    if (m_modalOverlay && m_modalOverlay->isVisible()) m_modalOverlay->raise();
    if (m_toastOverlay && m_toastOverlay->isVisible()) m_toastOverlay->raise();
}

void XjsHostWindow::SetPluginBlockMode(bool on) {
    if (on && !PluginHost::Instance().HasListPaint()) return;
    if (m_win.ChartView() == on) return;
    m_win.SetChartView(on);
    m_win.ClearHover();
    if (!on) ResetListPointerState(true);
    update();
}

bool XjsHostWindow::PluginBlockMode() const { return m_win.ChartView(); }

QPointF XjsHostWindow::ChartBlockPoint(const QPointF& cp, const QRectF& listRect) const {
    const QPointF local(cp.x() - listRect.left(), cp.y() - listRect.top());
    if (m_win.ChartViewportLocal()) return local;
    return QPointF(local.x(), local.y() + m_win.ChartScrollY());
}

void XjsHostWindow::SendListInput(int kind, int scope, int rowIndex, int rowFileId,
                                  const QPointF& canvasPt, int button, int wheelDelta,
                                  Qt::KeyboardModifiers mods) {
    if (!PluginHost::Instance().HasListInput()) return;
    XjsListInputEvent ev{};
    ev.kind = kind;
    ev.scope = scope;
    ev.rowIndex = rowIndex;
    ev.rowFileId = rowFileId;
    ev.x = float(canvasPt.x());
    ev.y = float(canvasPt.y());
    ev.button = button;
    ev.wheelDelta = wheelDelta;
    int m = 0;
    if (mods & Qt::ShiftModifier) m |= XJS_LIST_MOD_SHIFT;
    if (mods & Qt::ControlModifier) m |= XJS_LIST_MOD_CTRL;
    if (mods & Qt::AltModifier) m |= XJS_LIST_MOD_ALT;
    if (mods & Qt::MetaModifier) m |= XJS_LIST_MOD_META;
    ev.mods = m;
    ev.scrollY = float(m_win.ChartScrollY());
    ev.contentH = float(m_win.ChartContentH());
    ev.index = -1;
    ev.checked = -1;
    PluginHost::Instance().DispatchListInput(m_pluginToken, ev);
}

void XjsHostWindow::ResetListPointerState(bool sendLeave) {
    ResetPreviewPointerState(sendLeave);
    if (sendLeave) {
        if (m_listPointerInList)
            SendListInput(XJS_LIST_INPUT_LEAVE, XJS_PAINT_SCOPE_BLOCK, -1, -1, QPointF());
        if (m_listPointerRow >= 0)
            SendListInput(XJS_LIST_INPUT_LEAVE, XJS_PAINT_SCOPE_ROW, m_listPointerRow,
                          m_listPointerFileId, QPointF());
    }
    m_listPointerInList = false;
    m_listPointerRow = -1;
    m_listPointerFileId = -1;
    m_listPressedInList = false;
    m_listPressButton = 0;
    m_listPressRowMode = false;
    m_listPressRow = -1;
    m_chartSbDrag = false;
    m_chartSbGrabY = 0;
    m_win.SetChartScrollbarActive(false, false);
}

/* 插件接管预览内容区时的画布矩形：与 PreviewPanelView::Render 传入 PaintPluginScope 的
   bounds 完全一致 (面板左侧 3px 热区之外、标题栏下方 body)。 */
QRectF XjsHostWindow::PreviewPluginCanvasRect() const {
    if (!m_win.PreviewVisible() || m_win.PluginPanelActive() || !m_win.PluginPreviewPainted())
        return QRectF();
    const Layout& L = m_win.CurrentLayout();
    if (!L.previewVisible) return QRectF();
    const qreal w = L.preview.width() - dims::kPreviewResizerW;
    const qreal h = L.preview.height() - dims::kPreviewHeadH;
    if (w <= 0 || h <= 0) return QRectF();
    return QRectF(L.preview.left() + dims::kPreviewResizerW,
                  L.preview.top() + dims::kPreviewHeadH, w, h);
}

void XjsHostWindow::ResetPreviewPointerState(bool sendLeave) {
    if (sendLeave && m_previewPointerIn)
        SendListInput(XJS_LIST_INPUT_LEAVE, XJS_PAINT_SCOPE_PREVIEW, -1, -1, QPointF());
    m_previewPointerIn = false;
    m_previewPressed = false;
    m_previewPressButton = 0;
}

/* ---- 整块自绘页滚动条 / 滚动动作 (list.paint BLOCK, 脚本声明内容高时) ---- */
bool XjsHostWindow::ChartScrollbarPress(const QPointF& pt) {
    XjsSearchWindow::ScrollGeom g;
    if (!m_win.ChartScrollGeom(&g)) return false;
    if (g.thumb.contains(pt)) {
        m_chartSbDrag = true;
        m_chartSbGrabY = pt.y() - g.thumb.top();
        m_win.SetChartScrollbarActive(true, true);
        update();
        return true;
    }
    if (g.track.adjusted(-2, 0, 2, 0).contains(pt)) {
        const qreal page = m_win.CurrentLayout().list.height() * 0.9;
        ApplyChartScroll(m_win.ChartScrollY() + (pt.y() < g.thumb.center().y() ? -page : page));
        return true;
    }
    return false;
}

bool XjsHostWindow::ChartScrollbarMove(const QPointF& pt) {
    if (!m_chartSbDrag) return false;
    XjsSearchWindow::ScrollGeom g;
    if (!m_win.ChartScrollGeom(&g)) return false;
    const qreal denom = g.track.height() - g.thumb.height();
    if (denom <= 0) return false;
    const qreal frac = qBound<qreal>(0.0, (pt.y() - m_chartSbGrabY - g.track.top()) / denom, 1.0);
    ApplyChartScroll(frac * g.maxScroll);
    return true;
}

void XjsHostWindow::ChartScrollbarRelease() {
    if (!m_chartSbDrag) return;
    m_chartSbDrag = false;
    m_win.SetChartScrollbarActive(m_win.ChartScrollbarHover(), false);
    update();
}

void XjsHostWindow::ApplyChartScroll(qreal y) {
    const qreal old = m_win.ChartScrollY();
    m_win.SetChartScrollY(y);
    const qreal now = m_win.ChartScrollY();
    if (qAbs(now - old) < 0.01) return;
    SendListInput(XJS_LIST_INPUT_SCROLL, XJS_PAINT_SCOPE_BLOCK, -1, -1, QPointF(),
                  0, int(qRound(now - old)), {});
    update();
}

void XjsHostWindow::NotifyListAreaResizeIfNeeded() {
    const QRectF nowRect = m_win.CurrentLayout().list;
    if (m_listResizeNotifyPending || nowRect == m_lastNotifiedListRect) return;
    m_listResizeNotifyPending = true;
    /* 延后到本轮绘制结束后发送: 保证 CurrentLayout 已刷新且不在 Paint 回放栈内 (DispatchListInput 禁 Paint 内回调) */
    QTimer::singleShot(0, this, [this]() {
        m_listResizeNotifyPending = false;
        const QRectF r = m_win.CurrentLayout().list;
        if (r == m_lastNotifiedListRect || r.width() <= 0 || r.height() <= 0) return;
        m_lastNotifiedListRect = r;
        SendListInput(XJS_LIST_INPUT_RESIZE, XJS_PAINT_SCOPE_BLOCK, -1, -1, QPointF());
    });
}

void XjsHostWindow::UpdateChartScrollbarHover(const QPointF& pt) {
    XjsSearchWindow::ScrollGeom g;
    const bool over = m_win.ChartScrollGeom(&g) && g.track.adjusted(-2, 0, 2, 0).contains(pt);
    if (m_win.SetChartScrollbarActive(over, m_chartSbDrag)) update();
}

bool XjsHostWindow::ActivateNavigationMenuCommand(int id) {
    /* ☰ 图表视图子菜单：下标 → 当前脚本列表（与 ShowAppMenu 同源 PluginScriptNames） */
    if (id >= mid::ChartScriptBase && id < mid::ChartScriptBase + 100) {
        const int idx = id - mid::ChartScriptBase;
        const QStringList scripts = PluginHost::Instance().PluginScriptNames(QStringLiteral("lua-chart"));
        if (idx >= 0 && idx < scripts.size()) ApplyChartScript(scripts[idx]);
        return true;
    }
    switch (id) {
    case mid::NewWindow:
        OpenNewWindow();
        return true;
    case mid::ViewDense:   ApplyViewMode(0); return true;
    case mid::ViewList:    ApplyViewMode(1); return true;
    case mid::ViewDetails: ApplyViewMode(2); return true;
    case mid::ViewMedium:  ApplyViewMode(3); return true;
    case mid::ViewLarge:   ApplyViewMode(4); return true;
    case mid::Sidebar:
        ApplySidebarVisible(!m_win.ShowSidebar());
        return true;
    case mid::PreviewPanel:
        m_win.SetPreviewVisible(!m_win.PreviewVisible());
        PreparePreview();
        update();
        return true;
    case mid::Settings:
        OpenSettingsWindow();
        return true;
    case mid::Market:
        XjsMarketWindow::Open(this, Cfg().topmost, QString(), nullptr);
        return true;
    case mid::Sponsor:
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://www.xunjieso.com/sponsor.html")));
        return true;
    case mid::UpdateCheck:
        StartUpdateCheck();
        return true;
    case mid::Guide:
        GuideStart();
        return true;
    case mid::OverPin:
        ApplyTopmost(!m_win.Topmost());
        update();
        return true;
    case mid::OverMin:
        showMinimized();
        return true;
    case mid::OverMax:
        xjs::SetWindowZoomed(this, !xjs::WindowZoomed(this));
        return true;
    case mid::OverClose:
        close();
        return true;
    default:
        return false;
    }
}

bool XjsHostWindow::ActivateSearchModeMenuCommand(int id) {
    switch (id) {
    case mid::ModeBase + 0:
    case mid::ModeBase + 1:
    case mid::ModeBase + 2:
    case mid::ModeBase + 3:
    case mid::ModeBase + 4: {
        ApplySearchMode(id - mid::ModeBase);
        if (!m_win.Text().isEmpty()) StartSearch(true, false);
        update();
        return true;
    }
    case mid::ModeFilename:
        m_win.SetContentSearch(false);
        if (!m_win.Text().isEmpty()) StartSearch(true, false);
        update();
        return true;
    case mid::ModeContent:
        m_win.SetContentSearch(true);
        if (!m_win.Text().isEmpty()) StartSearch(true, false);
        update();
        return true;
    case mid::ModeAdd:
        ShowModeDlg(false, QString());
        return true;
    case mid::HistoryClearMode:
        m_win.ClearHistory();
        SyncHistoryToCfg();
        PersistConfig();   /* 清档立即落盘（参照 XjsSaveHistory 同口径） */
        update();
        return true;
    case mid::HistoryClearAll:
        m_win.ClearAllHistory();
        SyncHistoryToCfg();
        PersistConfig();
        update();
        return true;
    default:
        return false;
    }
}

bool XjsHostWindow::ActivateDynamicFilterMenuCommand(int id) {
    if (id >= mid::WinSwitchBase && id < mid::WinSwitchBase + 64) {
        ProfileWindowService::Instance().Open(id - mid::WinSwitchBase + 1);   /* 子项已排除主窗槽 0 */
        return true;
    }
    /* 扩展名子项：选中后落到搜索框胶囊 @扩展名:xxx，并立即重跑 */
    if (id >= mid::FilterExtBase && id < mid::FilterExtBase + 512) {
        const QStringList exts = FilterExtensionChoices();
        const int idx = id - mid::FilterExtBase;
        if (idx >= 0 && idx < exts.size()) {
            const QString ext = exts[idx].trimmed().toLower();
            if (!ext.isEmpty()) {
                /* 扩展名胶囊是唯一过滤条件：换一个扩展名 = 换掉旧的那颗，分类回到“全部”，
                   避免“文档 + png”这种互斥组合搜出空结果。 */
                for (int i = m_win.Tags().items.size() - 1; i >= 0; --i)
                    if (m_win.Tags().items[i].dim == TD_EXT) m_win.Tags().Remove(i);
                m_win.Tags().Add(TD_EXT, ext);
                if (!m_win.FilterName().isEmpty()) {
                    m_win.SetFilterName(QString());
                    m_win.Eng().SetFilter(QStringLiteral("全部"));
                }
                m_win.SetFilterScroll(0);   /* 扩展名是唯一条件，分类回“全部”后把整条栏带回起点 */
                m_win.RefreshTagsLayout();
                StartSearch(true, false);
                FocusSearch(true);
            }
        }
        return true;
    }
    /* 筛选分类（id 是动态下标；0=全部） */
    if (id >= mid::FilterBase) {
        const QStringList cats = LoadFilterCategories();
        const int idx = id - mid::FilterBase;
        const QString name = (idx <= 0 || idx > cats.size()) ? QStringLiteral("全部") : cats[idx - 1];
        m_win.SetFilterName(name);
        m_win.Eng().SetFilter(name);
        StartSearch(true, false);   /* 分类筛选重跑：同一查询词不重新落账 */
        return true;
    }
    return false;
}

void XjsHostWindow::OnMenuAction(int id) {
    if (ActivateIndexedMenuCommand(id)) return;
    if (ActivateContextMenuCommand(id)) { update(); return; }
    if (ActivateNavigationMenuCommand(id)) { update(); return; }
    if (ActivateSearchModeMenuCommand(id)) { update(); return; }
    if (ActivateDynamicFilterMenuCommand(id)) { update(); return; }

    /* 历史项在最后（id 是动态下标） */
    if (id >= mid::HistoryBase && id < mid::HistoryBase + 14) {
        const QString t = m_win.History().value(id - mid::HistoryBase);
        if (!t.isEmpty()) {
            m_win.SetText(t);
            m_win.CommitInlineTags();   /* 人话整串里的 `@档:值` 重新落成胶囊 */
            FocusSearch(true);
            StartSearch(true, false);   /* 历史回放：只查，不重新落账/不入导航栈 */
        }
    }
    update();
}

/* 右键：列表行（未选中先选中它）→ 文件菜单；空白处不弹（现有版同口径） */
void XjsHostWindow::ShowSearchBoxMenu(const QPoint& globalPos) {
    FocusSearch(true);
    TagStrip& ts = m_win.Tags();
    const bool chainSel = m_win.ChainSelected();
    const bool blockSel = ts.HasBlockSel();
    const bool textSel = m_win.HasSelection();
    const bool canEdit = chainSel || blockSel || textSel;
    const QString clip = QGuiApplication::clipboard()->text();
    QVector<MenuItem> items;
    items.push_back({1, Tr(QStringLiteral("编辑菜单.剪切")), QStringLiteral("Ctrl+X"),
                     false, !canEdit, false, false, MenuIcon::Cut});
    items.push_back({2, Tr(QStringLiteral("编辑菜单.复制")), QStringLiteral("Ctrl+C"),
                     false, !canEdit, false, false, MenuIcon::Copy});
    items.push_back({3, Tr(QStringLiteral("编辑菜单.粘贴")), QStringLiteral("Ctrl+V"),
                     false, clip.isEmpty(), false, false, MenuIcon::None});
    items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
    items.push_back({4, Tr(QStringLiteral("编辑菜单.全选")), QStringLiteral("Ctrl+A"),
                     false, false, false, false, MenuIcon::None});
    items.push_back({5, Tr(QStringLiteral("通用词.删除")), QStringLiteral("Del"),
                     false, !canEdit, false, false, MenuIcon::Delete});

    QVector<PluginMenuPick> pluginPicks;
    {
        PluginHost& host = PluginHost::Instance();
        const QString input = m_win.Text();
        for (const QString& pid : host.Ids()) {
            if (!host.IsEnabled(pid) || !host.IsLoaded(pid) ||
                !host.HasCapability(pid, QStringLiteral("searchBoxMenu")))
                continue;
            auto addSearchItems = [&](const QJsonArray& arr) {
                for (const QJsonValue& v : arr) {
                    if (!v.isObject()) continue;
                    const QJsonObject o = v.toObject();
                    PluginMenuPick pick;
                    pick.pluginId = pid;
                    pick.command = o.value(QStringLiteral("标识")).toString(
                        o.value(QStringLiteral("cmd")).toString());
                    pick.title = o.value(QStringLiteral("文字")).toString(
                        o.value(QStringLiteral("title")).toString());
                    pick.order = o.value(QStringLiteral("顺序")).toInt(0);
                    pick.separator = o.value(QStringLiteral("分隔")).toBool(false);
                    if (pick.separator || (!pick.command.isEmpty() && !pick.title.isEmpty()))
                        pluginPicks.push_back(pick);
                }
            };
            addSearchItems(host.StaticSearchBoxMenus(pid));
            addSearchItems(host.BuildMenu(pid, QStringLiteral("searchBox"), PluginToken(), {}, input));
        }
        std::stable_sort(pluginPicks.begin(), pluginPicks.end(),
                         [](const PluginMenuPick& a, const PluginMenuPick& b) { return a.order < b.order; });
        AppendPluginMenuPicks(items, pluginPicks);
    }

    auto* m = XjsMenu::Show(this, globalPos, items, 190);
    m_lastMenu = m;
    m->onActivate = [this, pluginPicks](int id) {
        if (id >= kPluginMenuItemBase && id < kPluginMenuItemBase + pluginPicks.size()) {
            const PluginMenuPick& p = pluginPicks[id - kPluginMenuItemBase];
            if (!p.separator) PluginHost::Instance().Command(p.pluginId, p.command, PluginToken(), {}, XJS_PLUGIN_CTX_NONE);
            update();
            return;
        }
        TagStrip& ts = m_win.Tags();
        if (id == 4) {
            SelectAllSearchContents();
            update();
            return;
        }
        if (id == 3) {
            /* 右键粘贴与键盘粘贴同一口径：单行折换行、整串收口后立即查 */
            QString clip = QGuiApplication::clipboard()->text();
            for (QChar& ch : clip) {
                if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) ch = QLatin1Char(' ');
            }
            if (!clip.isEmpty()) {
                m_win.InsertText(clip);
                if (!m_win.IsEditingTag() && HasTagMark(clip) && m_win.CommitInlineTags())
                    StartSearch(true);
                else
                    ScheduleSearch();
                update();
            }
            return;
        }
        if (id == 1 || id == 2) {
            if (m_win.ChainSelected()) {
                QGuiApplication::clipboard()->setText(m_win.ChainText());
                if (id == 1) {
                    m_win.TakeChain();
                    StartSearch(true);
                }
                update();
                return;
            }
            if (ts.HasBlockSel()) {
                TagStrip tmp;
                for (int i = ts.SelLo(); i < ts.SelHi(); ++i) tmp.items.append(ts.items[i]);
                QGuiApplication::clipboard()->setText(tmp.ChainText(QString()));
                if (id == 1) {
                    const int lo = ts.SelLo(), hi = ts.SelHi();
                    m_win.RemoveTagRange(lo, hi);   /* 带布局重算，别直调 RemoveRange */
                    TagsRemoved(lo, hi - 1);
                    StartSearch(true);
                }
                update();
            } else if (m_win.HasSelection()) {
                QGuiApplication::clipboard()->setText(m_win.SelectedText());
                if (id == 1) {
                    m_win.Backspace();
                    ScheduleSearch();
                }
                update();
            }
            return;
        }
        if (id == 5) {
            if (m_win.ChainSelected()) {
                m_win.TakeChain();
                StartSearch(true);
                update();
                return;
            }
            if (ts.HasBlockSel()) {
                const int lo = ts.SelLo(), hi = ts.SelHi();
                m_win.RemoveTagRange(lo, hi);   /* 带布局重算，别直调 RemoveRange */
                TagsRemoved(lo, hi - 1);
                StartSearch(true);
                update();
            } else if (m_win.HasSelection()) {
                m_win.Backspace();
                ScheduleSearch();
                update();
            }
        }
    };
}

/* 插件侧栏项右键：BuildMenu(kind="sidebar") 返回 [{"标识","文字","顺序","分隔"}...]；
   菜单项 id 用宿主局部段 2000+，不污染 mid:: 的数字段。 */
static void ShowPluginSidebarMenu(XjsHostWindow* owner, const QString& pluginId,
                                  const QString& key, const QPoint& globalPos) {
    if (!owner) return;
    const QJsonArray arr = PluginHost::Instance().BuildMenu(pluginId, QStringLiteral("sidebar"),
                                                            owner->PluginToken(), {}, key);
    if (arr.isEmpty()) return;
    QVector<MenuItem> items;
    QVector<QString> commands;
    int nextId = 2000;
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        const QString title = o.value(QStringLiteral("文字")).toString(
            o.value(QStringLiteral("title")).toString());
        if (title.isEmpty() && !o.value(QStringLiteral("分隔")).toBool(false)) continue;
        MenuItem mi;
        if (o.value(QStringLiteral("分隔")).toBool(false)) {
            mi.sep = true;
        } else {
            mi.id = nextId++;
            mi.title = title;
            mi.disabled = o.value(QStringLiteral("禁用")).toBool(false);
            mi.checked = o.value(QStringLiteral("勾选")).toBool(false);
            commands.push_back(o.value(QStringLiteral("标识")).toString(
                o.value(QStringLiteral("cmd")).toString()));
        }
        items.push_back(mi);
    }
    if (items.isEmpty()) return;
    QPointer<XjsHostWindow> guard(owner);
    auto* menu = XjsMenu::Show(owner, globalPos, items, 220);
    menu->onActivate = [guard, pluginId, commands](int id) {
        if (!guard) return;
        const int idx = id - 2000;
        if (idx < 0 || idx >= commands.size()) return;
        PluginHost::Instance().SidebarCommand(pluginId, commands[idx], guard->PluginToken());
    };
}

/* 侧栏拖放落点：插件项与分组标题都算（参照 XjsPluginSideDrop：压在标题上 = 分组标识）。
   插件项是实际命令目标，标题行给"整组收"的插件留口；没有 OnDrop 的插件由宿主闸门挡掉。 */
static bool PluginSidebarDropTargetAt(XjsHostWindow* owner, const QPointF& p,
                                      QString* pluginId, QString* target,
                                      int* groupIndex = nullptr, int* itemIndex = nullptr) {
    if (!owner) return false;
    const Layout& L = owner->Window().CurrentLayout();
    if (!L.side.contains(p)) return false;
    const QVector<PluginSidebarGroup>& groups = owner->Window().PluginSidebar();
    for (int hi = L.sideHeads.size() - 1; hi >= 0; --hi) {
        const SidebarHeadHit& h = L.sideHeads[hi];
        if (!h.rect.contains(p) || h.group < 0 || h.group >= groups.size()) continue;
        const PluginSidebarGroup& grp = groups[h.group];
        *pluginId = grp.pluginId;
        *target = grp.key.isEmpty() ? grp.title : grp.key;
        if (groupIndex) *groupIndex = h.group;
        if (itemIndex) *itemIndex = -1;   /* 标题行 = 整组落点 */
        return true;
    }
    int g = -1, it = -1;
    if (!owner->Window().PluginSidebarItemHit(p, &g, &it)) return false;
    if (g < 0 || g >= groups.size() || it < 0 || it >= groups[g].items.size()) return false;
    *pluginId = groups[g].pluginId;
    *target = groups[g].items[it].key;
    if (groupIndex) *groupIndex = g;
    if (itemIndex) *itemIndex = it;
    return true;
}

static QJsonObject PluginDragPayload(const QMimeData* mime, XjsHostWindow* owner) {
    QJsonObject payload;
    QJsonArray files;
    QStringList paths;
    if (mime->hasUrls()) {
        for (const QUrl& u : mime->urls()) {
            if (!u.isLocalFile()) continue;
            const QString p = u.toLocalFile();
            if (!p.isEmpty()) {
                paths << p;
                files.append(p);
            }
        }
    }
    const QString text = mime->hasText() ? mime->text() : QString();
    payload.insert(QStringLiteral("文件"), files);
    payload.insert(QStringLiteral("文本"), text);
    /* 与参照 XjsPluginSideDrop 同口径：宿主用打字时同一份切段判据把文本认成一颗胶囊；
       认不出（裸关键词/多颗/吃剩）= 空对象，插件不必自己解析 `@档:值`。 */
    QJsonObject tagInfo;
    InputTag ti;
    if (owner && TagStrip::ParseSingleText(text, &ti))
        tagInfo = PluginTagInfoJson(owner, ti, text);
    payload.insert(QStringLiteral("标签"), tagInfo);
    Q_UNUSED(paths);
    return payload;
}

static bool PluginDragPayloadEmpty(const QJsonObject& payload) {
    return payload.value(QStringLiteral("文件")).toArray().isEmpty() &&
           payload.value(QStringLiteral("文本")).toString().isEmpty();
}

void XjsHostWindow::dragEnterEvent(QDragEnterEvent* ev) {
    /* 拖入先按"整扇窗可收"放行：起点常在列表区（甚至从外部窗口斜着进侧栏），
       若在这里按"当前点是不是插件项"拒绝，Qt 就停止后续 dragMove/drop，
       等指针真挪到侧栏也不再有落点。真正能不能落仍由 dragMove/drop 判。 */
    if (PluginDragPayloadEmpty(PluginDragPayload(ev->mimeData(), this))) { ev->ignore(); return; }
    m_win.SetPluginSidebarDropState(true, -1, -1);
    update();
    ev->setDropAction(Qt::CopyAction);
    ev->accept();
}

void XjsHostWindow::dragMoveEvent(QDragMoveEvent* ev) {
    const QPointF p = ContentPos(ev->position());
    QString pluginId, target;
    int group = -1, item = -1;
    const QVector<PluginSidebarGroup>& groups = m_win.PluginSidebar();
    const bool hit = PluginSidebarDropTargetAt(this, p, &pluginId, &target, &group, &item);
    const bool accepts = hit && group >= 0 && group < groups.size() &&
                         groups[group].acceptsDrop &&
                         PluginHost::Instance().SidebarAcceptsDrop(pluginId);
    /* 指针在窗外/落在不可收组：仍保持 armed —— 所有可收组继续压淡底，
       用户能看见"哪些组收东西"；压住具体项/标题才升到深色。 */
    m_win.SetPluginSidebarDropState(true,
                                    accepts ? group : -1,
                                    accepts ? item : -1);
    update();
    if (!accepts) {
        ev->ignore();
        return;
    }
    ev->setDropAction(Qt::CopyAction);
    ev->accept();
}

void XjsHostWindow::dragLeaveEvent(QDragLeaveEvent* ev) {
    m_win.SetPluginSidebarDropState(false, -1, -1);
    update();
    ev->accept();
}

void XjsHostWindow::dropEvent(QDropEvent* ev) {
    const QPointF p = ContentPos(ev->position());
    m_win.SetPluginSidebarDropState(false, -1, -1);
    QString pluginId, target;
    int group = -1, item = -1;
    const QVector<PluginSidebarGroup>& groups = m_win.PluginSidebar();
    const bool hit = PluginSidebarDropTargetAt(this, p, &pluginId, &target, &group, &item);
    const bool accepts = hit && group >= 0 && group < groups.size() &&
                         groups[group].acceptsDrop &&
                         PluginHost::Instance().SidebarAcceptsDrop(pluginId);
    if (!accepts) {
        update();
        ev->ignore();
        return;
    }
    const QJsonObject payload = PluginDragPayload(ev->mimeData(), this);
    if (PluginDragPayloadEmpty(payload)) { update(); ev->ignore(); return; }
    PluginHost::Instance().SidebarDrop(
        pluginId, target, QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact)), PluginToken());
    ev->setDropAction(Qt::CopyAction);
    ev->accept();
    update();
}

/* 右键：搜索框（含编辑态胶囊值区）= 剪切/复制/粘贴/全选/删除；胶囊非值区 = 胶囊菜单；
   列表表头 = 列菜单；列表行（未选中先选中） = 文件菜单。空白处不弹。 */
void XjsHostWindow::contextMenuEvent(QContextMenuEvent* ev) {
    if (m_win.GuideActive()) { ev->accept(); return; }
    if (m_modeDlg.Active()) {
        /* 字段内右键 = 编辑菜单；卡外右键不落列表菜单 */
        if (m_modeDlg.ActiveField() >= 0 &&
            (ev->reason() == QContextMenuEvent::Keyboard ||
             ModeDlgTextArea(m_modeDlg.ActiveField()).contains(ContentPos(ev->pos())))) {
            QPoint gp = ev->globalPos();
            if (ev->reason() == QContextMenuEvent::Keyboard)
                gp = ContentToGlobal(ModeDlgTextArea(m_modeDlg.ActiveField()).center());
            ModeDlgEditMenu(gp);
        }
        ev->accept();
        return;
    }
    if (m_alias.Active()) {
        /* 别名输入框右键 = 编辑菜单；卡外右键不落列表菜单 */
        if (ev->reason() == QContextMenuEvent::Keyboard
            || m_alias.Input().contains(ContentPos(ev->pos()))) {
            QPoint gp = ev->globalPos();
            if (ev->reason() == QContextMenuEvent::Keyboard)
                gp = ContentToGlobal(m_alias.Input().center());
            ShowAliasEditMenu(gp);
        }
        ev->accept();
        return;
    }
    if (AskModal()) {
        ev->accept();
        return;
    }
    if (m_lb.Active()) {
        ev->accept();
        return;
    }
    /* 预览插件画布：右键事件已转发给插件 (RIGHT_CLICK)，宿主不再落原生文件菜单 */
    {
        const QPointF cp = ContentPos(ev->pos());
        const QRectF pvCanvas = PreviewPluginCanvasRect();
        if (!pvCanvas.isEmpty() && pvCanvas.contains(cp)) {
            ev->accept();
            return;
        }
    }
    /* 整块图表视图：列表区不弹文件菜单/列菜单 */
    if (ChartListActive() && m_win.CurrentLayout().list.contains(ContentPos(ev->pos()))) {
        ev->accept();
        return;
    }
    /* 键盘菜单键 / Shift+F10：Qt 在 QWidget::event 里已把这两种键合成 Keyboard 原因的上下文菜单事件，
       keyPressEvent 收不到——这里必须接，搜索框焦点走编辑菜单，列表焦点走行菜单。 */
    if (ev->reason() == QContextMenuEvent::Keyboard) {
        if (m_win.SearchFocused()) {
            const QPointF c = m_win.CurrentLayout().searchBox.center();
            ShowSearchBoxMenu(mapToGlobal(c.toPoint()));
        } else {
            ShowContextMenuAtFocusRow();
        }
        ev->accept();
        return;
    }
    const QPointF p = ContentPos(ev->pos());
    {
        const Layout& L = m_win.CurrentLayout();
        if (L.side.contains(p)) {
            int g = -1, it = -1;
            if (m_win.PluginSidebarItemHit(p, &g, &it)) {
                const QVector<PluginSidebarGroup>& groups = m_win.PluginSidebar();
                if (g >= 0 && g < groups.size() && it >= 0 && it < groups[g].items.size()) {
                    const PluginSidebarGroup& grp = groups[g];
                    ShowPluginSidebarMenu(this, grp.pluginId, grp.items[it].key,
                                          ev->globalPos());
                }
            }
            ev->accept();
            return;   /* 侧栏区域归侧栏，空白右键也不穿透到列表 */
        }
    }
    /* 行内重命名编辑框右键 = 编辑语义（参照 XjsShowRenameBoxMenu：
       剪切/复制/粘贴/分隔/全选/删除；不能落成列表右键菜单误删文件） */
    if (m_win.RenameActive() && m_win.RenameRect().contains(p)) {
        const bool sel = m_win.RenameHasSelection();
        QVector<MenuItem> items;
        items.push_back({1, Tr(QStringLiteral("编辑菜单.剪切")), QStringLiteral("Ctrl+X"), false, !sel, false, false, MenuIcon::Cut});
        items.push_back({2, Tr(QStringLiteral("编辑菜单.复制")), QStringLiteral("Ctrl+C"), false, !sel, false, false, MenuIcon::Copy});
        items.push_back({3, Tr(QStringLiteral("编辑菜单.粘贴")), QStringLiteral("Ctrl+V"), false, false, false, false, MenuIcon::None});
        items.push_back({0, QString(), QString(), false, false, true, false, MenuIcon::None});
        items.push_back({4, Tr(QStringLiteral("编辑菜单.全选")), QStringLiteral("Ctrl+A"), false, false, false, false, MenuIcon::None});
        items.push_back({5, Tr(QStringLiteral("通用词.删除")), QStringLiteral("Del"), false, !sel, false, false, MenuIcon::Delete});
        auto* m = XjsMenu::Show(this, ev->globalPos(), items, 190);
        m_lastMenu = m;
        m->onActivate = [this](int id) {
            switch (id) {
            case 1: m_win.RenameEditCut(); break;
            case 2: m_win.RenameEditCopy(); break;
            case 3: m_win.RenameEditPaste(); break;
            case 4: m_win.RenameEditSelectAll(); break;
            case 5: m_win.RenameEditDelete(); break;
            default: break;
            }
            update();
        };
        ev->accept();
        return;
    }
    /* 行内重命名编辑态：右键编辑框外同样先提交重命名（参照 main.cpp 右键
       `if (XjsRenameActive() && !renMenu) XjsRenameFinish(true)`），再走搜索框/
       列表菜单；否则菜单弹出后编辑框仍残留并继续吃键盘。 */
    if (m_win.RenameActive()) {
        if (!m_win.RenameFinish(true)) { ev->accept(); return; }
        update();
    }
    /* 展开中的胶囊值区 = 编辑语义，先于胶囊菜单（参照 XjsHostedContextMenu 值区让位） */
    if (m_win.IsEditingTag() && m_win.Tags().EditValueRect().contains(p)) {
        ShowSearchBoxMenu(ev->globalPos());
        ev->accept();
        return;
    }
    /* 胶囊右键 = 这一档的设置（复制查询/删除/匹配方式/可选输入），优先于列表 */
    const int tag = m_win.TagIndexAt(p, nullptr);
    if (tag >= 0) {
        if (m_atMenu && m_atMenu->isVisible()) AtMenuClose();   /* 浮层随编辑收口一起收（EditClose 首行口径） */
        if (m_win.IsEditingTag()) m_win.CloseTagEdit(false);
        ShowTagMenu(tag, false);
        ev->accept();
        return;
    }
    if (m_win.CurrentLayout().searchBox.contains(p)) {
        ShowSearchBoxMenu(ev->globalPos());
        ev->accept();
        return;
    }
    if (m_win.CurrentLayout().listHead.contains(p)) {
        if (!ChartListActive()) ShowColumnMenu(ev->globalPos());
        ev->accept();
        return;
    }
    /* 预览面板右键 = 当前文件菜单（打开/打开路径/复制路径/属性等）；
       插件面板接管预览区时归插件，不落宿主文件菜单。 */
    if (m_win.PreviewVisible() && !m_win.PluginPanelActive() &&
        m_win.CurrentLayout().preview.contains(p)) {
        const int idx = m_win.PrimaryRow();
        if (idx >= 0) ShowContextMenu(ev->globalPos(), idx);
        ev->accept();
        return;
    }
    if (m_win.CurrentLayout().list.contains(p)) {
        const int idx = m_win.RowAtPoint(p);
        if (idx >= 0) {
            if (!m_win.IsRowSelected(idx)) SelectRow(idx, false);
            ShowContextMenu(ev->globalPos(), idx);
            ev->accept();
            return;
        }
    }
    ev->ignore();
}

} // namespace xjs

/* ==================== 参照插件宿主桥接（追加段；不改变既有窗口行为） ==================== */
namespace xjs {

void XjsHostWindow::PluginActivate() {
    if (isMinimized()) showNormal();
    show();
    raise();
    activateWindow();
}

/* 物理像素窗口矩形 → Qt 逻辑坐标（参照 XjsApplyWindowRect / 插件 window.move 同一口径）：
   URL 的 pos=x,y / size=w,h 与插件坐标都是像素；Qt setGeometry 收 DIP，必须按本窗 DPR 折算。
   先还原最大化/最小化，否则 setGeometry 在最大化态只改还原矩形。 */
void XjsHostWindow::ApplyWindowRectPixels(int x, int y, int w, int h) {
    if (IsZoomed()) SetZoomed(false);
    if (isMinimized()) showNormal();
    const qreal dpr = devicePixelRatioF() > 0.01 ? devicePixelRatioF() : 1.0;
    QRect g(qRound(x / dpr), qRound(y / dpr),
            qMax(1, qRound(w / dpr)), qMax(1, qRound(h / dpr)));
    /* 参照 XjsApplyWindowRect：尺寸不超过虚拟桌面，位置至少留 120×80 物理像素可见。 */
    QRect vg;
    for (QScreen* s : QGuiApplication::screens()) {
        if (!vg.isValid()) vg = s->geometry();
        else vg = vg.united(s->geometry());
    }
    if (!vg.isValid() && screen()) vg = screen()->geometry();
    if (vg.isValid()) {
        g.setWidth(qMin(g.width(), vg.width()));
        g.setHeight(qMin(g.height(), vg.height()));
        const int mx = qMax(1, qRound(120.0 / dpr));
        const int my = qMax(1, qRound(80.0 / dpr));
        if (g.left() < vg.left() - g.width() + mx) g.moveLeft(vg.left() - g.width() + mx);
        if (g.top() < vg.top() - g.height() + my) g.moveTop(vg.top() - g.height() + my);
        if (g.left() > vg.left() + vg.width() - mx) g.moveLeft(vg.left() + vg.width() - mx);
        if (g.top() > vg.top() + vg.height() - my) g.moveTop(vg.top() + vg.height() - my);
    }
    setGeometry(g);
}

void XjsHostWindow::DismissWindow() {
    if (ProfileId() == QLatin1String("main"))
        hide();          /* 主窗统一策略 = 隐藏到托盘，不销毁 */
    else
        close();         /* 子窗统一策略 = 真关闭 */
}

void XjsHostWindow::PluginDismiss() { DismissWindow(); }

void XjsHostWindow::PluginHideOnly() { hide(); }

void XjsHostWindow::PluginRefreshSearch() { StartSearch(true); }

void XjsHostWindow::PluginOpenSettings(int cat) { OpenSettingsWindow(cat); }

bool XjsHostWindow::PluginSettingsOp(const QString& op, const QString& page) {
    return SettingsWindowService::Instance().Op(this, op, page, m_session.Cfg().topmost);
}

bool XjsHostWindow::PluginSettingsInput(const QString& payload, QString* err) {
    return SettingsWindowService::Instance().Input(payload, err);
}

QWidget* XjsHostWindow::PluginSettingsWidget() const {
    return SettingsWindowService::Instance().VisibleWidget();
}

QStringList XjsHostWindow::PluginSettingsPageNames() const {
    return SettingsWindowService::Instance().PageNames();
}

QString XjsHostWindow::PluginSettingsStateJson() const {
    return SettingsWindowService::Instance().StateJson();
}

QJsonObject XjsHostWindow::PluginSettingsLayoutJson() const {
    return SettingsWindowService::Instance().LayoutJson();
}

bool XjsHostWindow::PluginOpenFileId(int fileId, bool reveal) {
    if (fileId < 0) return false;
    if (reveal) {
        const char* p = xjs_db_GetPath(App::Get().engine.Handle(), fileId);
        if (!p || !*p) return false;
        RevealInFolder(QString::fromUtf8(p));
        return true;
    }
    OpenFileId(fileId);
    return true;
}

bool XjsHostWindow::PluginSetSearchText(const QString& text, const QString& mode, bool execute) {
    if (!mode.isEmpty()) {
        const int m = (mode == QLatin1String("wildcard") || mode == QStringLiteral("通配符")) ? 0
                    : (mode == QLatin1String("regex") || mode == QStringLiteral("正则")) ? 1
                    : (mode == QLatin1String("sql")) ? 2
                    : (mode == QLatin1String("lua")) ? 3
                    : (mode == QLatin1String("lua-exec")) ? 4 : -1;
        if (m < 0) return false;
        ApplySearchMode(m);
    }
    m_win.SetText(text);
    /* 与用户敲完回车同口径：`@档:值` 文本要先落成胶囊再搜，否则插件回落的
       SearchSetText("@一句话:昨天 ...") 会把整串原样留在框里，链上一颗胶囊都没有
       （quick-filters 点侧栏快捷条件实测，2026-11-30）。execute=0 只填不搜时保持原样。 */
    if (execute) {
        m_win.CommitInlineTags();
        StartSearch(true);
    } else {
        SyncChartCapsule();   /* SetText 清链后 @图表 胶囊没了：同步退出整块自绘页 */
        update();
    }
    return true;
}

bool XjsHostWindow::PluginSetChainText(const QString& chain, const QString& mode, bool execute) {
    if (!mode.isEmpty()) {
        const int m = (mode == QLatin1String("wildcard") || mode == QStringLiteral("通配符")) ? 0
                    : (mode == QLatin1String("regex") || mode == QStringLiteral("正则")) ? 1
                    : (mode == QLatin1String("sql")) ? 2
                    : (mode == QLatin1String("lua")) ? 3
                    : (mode == QLatin1String("lua-exec")) ? 4 : -1;
        if (m < 0) return false;
        ApplySearchMode(m);
    }
    m_win.ClearTags();   /* 清链带布局重算（后面 CommitInline/SetTailText 也会重算，这里只是统一入口） */
    TagsRemoved(0, INT_MAX);
    /* 整链 = 用户可读的 `@档:值` 文本：先走 TagStrip 的切段识别落成胶囊，再剩纯尾词。
       旧实现直接 SetText，MCP set_search 写进来的 @路径/@分类 会原样留在框里当普通词。 */
    QString body = chain;
    m_win.Tags().CommitInline(body);
    /* 用 SetTailText：SetText 会二次清空胶囊链（TagStrip 注释已写明），
       刚 CommitInline 落下的 @档 会在下一行被抹掉。 */
    m_win.SetTailText(body);
    SyncChartCapsule();   /* @图表 胶囊可能刚被置入/摘掉/换脚本：execute=0 也要同步自绘页开关 */
    if (execute) StartSearch(true);
    else update();
    return true;
}

QString XjsHostWindow::PluginChainText() const { return m_win.ChainText(); }

bool XjsHostWindow::PluginSetHostedFolders(const QStringList& dirs, bool execute) {
    if (dirs.isEmpty()) return PluginClearHostedFolders();
    /* 与用户右键「搜索此文件夹」/ Shift+Enter 同一落点：SetPathTags 把目录并进
       链上已有的 @路径 胶囊（多目录用 | 连写 = 或），保留分类/时间/文件名等条件，
       只让纯文字尾词让位。旧实现用 SetChainText 重拼整链，会把其它胶囊一并清掉。 */
    /* 目录全在链上且框里没词 = 链/尾词都没变，不重搜（参照 XjsHostedTagFolders）。 */
    if (m_win.SetPathTags(dirs)) {
        TagsRemoved(0, INT_MAX);
        if (execute) StartSearch(true);
        else update();
    }
    return true;
}

bool XjsHostWindow::PluginClearHostedFolders() {
    /* 只摘 @路径 胶囊，不碰纯文字、分类、时间、文件名等其它条件。
       从尾部往前删，避免下标在连续删除时失效；每颗都走带布局重算的唯一入口。
       TagStrip::Remove 会自己修正 editIndex，不在这里 CloseTagEdit ——
       否则用户正在编辑的非路径胶囊会被迫提交，属于清范围的越界副作用。 */
    bool 摘过 = false;
    for (int i = m_win.Tags().items.size() - 1; i >= 0; --i) {
        if (m_win.Tags().items[i].dim == TD_PATH) {
            m_win.RemoveTagRange(i, i + 1);
            摘过 = true;
        }
    }
    if (摘过) {
        TagsRemoved(0, INT_MAX);
        StartSearch(true);
        update();
    }
    return true;
}

namespace {

Qt::KeyboardModifiers ProbeMods(const QString& text)
{
    Qt::KeyboardModifiers m = Qt::NoModifier;
    const QStringList parts = text.split(QRegularExpression(QStringLiteral("[+,|\\s]+")), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        const QString k = part.trimmed().toLower();
        if (k == QStringLiteral("ctrl") || k == QStringLiteral("control") || k == QStringLiteral("控制"))
            m |= Qt::ControlModifier;
        else if (k == QStringLiteral("shift") || k == QStringLiteral("上档"))
            m |= Qt::ShiftModifier;
        else if (k == QStringLiteral("alt") || k == QStringLiteral("option") || k == QStringLiteral("换挡"))
            m |= Qt::AltModifier;
        else if (k == QStringLiteral("meta") || k == QStringLiteral("win") || k == QStringLiteral("cmd"))
            m |= Qt::MetaModifier;
    }
    return m;
}

int ProbeKeyCode(const QString& name, QString* text)
{
    const QString n = name.trimmed();
    if (n.isEmpty()) return 0;
    if (n == QLatin1String("Return") || n == QLatin1String("Enter") || n == QStringLiteral("回车")) {
        if (text) *text = QStringLiteral("\r");
        return Qt::Key_Return;
    }
    if (n == QLatin1String("Escape") || n == QLatin1String("Esc") || n == QStringLiteral("退出"))
        return Qt::Key_Escape;
    if (n == QLatin1String("Backspace") || n == QStringLiteral("退格")) return Qt::Key_Backspace;
    if (n == QLatin1String("Delete") || n == QStringLiteral("删除")) return Qt::Key_Delete;
    if (n == QLatin1String("Insert") || n == QStringLiteral("插入")) return Qt::Key_Insert;
    if (n == QLatin1String("Tab")) { if (text) *text = QStringLiteral("\t"); return Qt::Key_Tab; }
    if (n == QLatin1String("Space") || n == QStringLiteral("空格")) {
        if (text) *text = QStringLiteral(" ");
        return Qt::Key_Space;
    }
    if (n == QLatin1String("Left") || n == QStringLiteral("左")) return Qt::Key_Left;
    if (n == QLatin1String("Right") || n == QStringLiteral("右")) return Qt::Key_Right;
    if (n == QLatin1String("Up") || n == QStringLiteral("上")) return Qt::Key_Up;
    if (n == QLatin1String("Down") || n == QStringLiteral("下")) return Qt::Key_Down;
    if (n == QLatin1String("Home")) return Qt::Key_Home;
    if (n == QLatin1String("End")) return Qt::Key_End;
    if (n == QLatin1String("PageUp")) return Qt::Key_PageUp;
    if (n == QLatin1String("PageDown")) return Qt::Key_PageDown;
    if (n == QLatin1String("F4")) return Qt::Key_F4;
    if (n == QLatin1String("F5")) return Qt::Key_F5;
    /* F1–F12 全段：MCP 注入要验列表 F2 这类功能键，别只放 F4/F5 两个特例 */
    if (n.size() >= 2 && n.at(0) == QLatin1Char('F')) {
        bool ok = false;
        const int num = n.mid(1).toInt(&ok);
        if (ok && num >= 1 && num <= 12) return Qt::Key_F1 + (num - 1);
    }
    if (n.size() == 1) {
        const QChar ch = n.at(0);
        if (text) *text = n;
        return ch.toUpper().unicode();
    }
    return 0;
}

} // namespace

bool XjsHostWindow::UiProbe(const QJsonObject& p, QString* err)
{
    const QString op = p.value(QStringLiteral("op")).toString().trimmed().toLower();
    if (op.isEmpty()) { if (err) *err = QStringLiteral("window.input 缺 op (click|move|wheel|down|up|type|key)"); return false; }
    if (!isVisible() || isMinimized()) { if (err) *err = QStringLiteral("窗口不可见/已最小化，不能注入界面事件"); return false; }
    const QString space = p.value(QStringLiteral("space")).toString().trimmed().toLower();
    const bool winSpace = (space == QLatin1String("window") || space == QStringLiteral("窗口"));
    const qreal dpr = devicePixelRatioF() > 0.01 ? devicePixelRatioF() : 1.0;
    auto coord = [&](const QString& key, qreal limit, qreal* out) -> bool {
        const QJsonValue v = p.value(key);
        if (!v.isDouble()) return false;
        qreal n = v.toDouble();
        if (winSpace) n /= dpr;   /* window.layout 的物理窗口坐标 → 客户区逻辑像素 */
        *out = n;
        return n >= 0.0 && n <= limit + 1.0;
    };
    auto resolvePointer = [&](qreal x, qreal y, QWidget** target, QPointF* lp, QPointF* gp) {
        const QPointF hostPt(x, y);
        QPointF global = mapToGlobal(hostPt);
        /* 宿主弹的是独立顶层 QDialog（如插件面板的接口设置）；真机鼠标落在对话框上。
           MCP 仍以宿主客户区坐标调用，这里按全局点转投当前模态窗。 */
        QWidget* modal = QApplication::activeModalWidget();
        if (modal && modal != this && modal->isVisible()) {
            QWidget* hit = modal;
            QPoint local = modal->mapFromGlobal(global.toPoint());
            while (QWidget* deeper = hit->childAt(local)) {
                hit = deeper;
                local = hit->mapFromGlobal(global.toPoint());
            }
            *target = hit;
            *lp = QPointF(local);
            *gp = hit->mapToGlobal(local);
            return;
        }
        /* 自绘菜单/下拉是独立 Qt::Popup 顶层窗，真实鼠标会落到它而不是宿主；
           MCP 仍以宿主客户区坐标调用，这里按全局点转投活动 popup。 */
        QWidget* t = QApplication::activePopupWidget();
        if (t && t != this && t->isVisible()) {
            *target = t;
            *lp = t->mapFromGlobal(global.toPoint());
            *gp = t->mapToGlobal(lp->toPoint());
            return;
        }
        *target = this;
        *lp = hostPt;
        *gp = global;
        /* 真子窗口控件（`@` 候选浮层、第一方 Qt 面板按钮/输入框等）真实鼠标由 Qt 直接投递给
           最深子控件；MCP 若只 sendEvent(宿主) 会绕过它。这里递归 childAt 取最深控件
           （QApplication::widgetAt 在 Windows 上只回顶层窗，不能用来找插件面板按钮）。 */
        if (QWidget* child = childAt(hostPt.toPoint())) {
            QPointF local = child->mapFrom(this, hostPt.toPoint());
            while (QWidget* deeper = child->childAt(local.toPoint())) {
                child = deeper;
                local = child->mapFrom(this, hostPt.toPoint());
            }
            *target = child;
            *lp = local;
            *gp = child->mapToGlobal(local.toPoint());
            return;
        }
    };
    /* 真鼠标点击时 Qt 由平台事件分发路径按 focusPolicy 把焦点给控件；MCP 的合成
       press/release 走 QApplication::sendEvent，不经过那条路径，所以点进面板输入框后
       焦点还留在宿主，后续 type/key 全落进搜索框。这里按同一口径补一次：从命中的最深
       子控件往上找第一个可点击聚焦的控件（视口 NoFocus → 落到 QPlainTextEdit）。 */
    auto focusOnClick = [this](QWidget* target) {
        if (!target || target == this) return;
        QWidget* fw = target;
        while (fw && fw != this && fw->focusPolicy() == Qt::NoFocus) fw = fw->parentWidget();
        if (fw && fw != this && fw->isEnabled()) fw->setFocus(Qt::MouseFocusReason);
    };
    auto clickAt = [&](qreal x, qreal y) {
        QWidget* target = nullptr;
        QPointF pt, gp;
        resolvePointer(x, y, &target, &pt, &gp);
        const bool right = p.value(QStringLiteral("button")).toString().trimmed().toLower() == QLatin1String("right");
        const Qt::MouseButton btn = right ? Qt::RightButton : Qt::LeftButton;
        const bool dbl = p.value(QStringLiteral("double")).toBool(false);
        if (!right) focusOnClick(target);
        QMouseEvent press(QEvent::MouseButtonPress, pt, gp, btn, btn, Qt::NoModifier);
        QApplication::sendEvent(target, &press);
        QMouseEvent rel(QEvent::MouseButtonRelease, pt, gp, btn, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(target, &rel);
        if (right && target == this) {
            /* 合成右键事件只到 QWidget::mousePress/Release，Qt 不会像真实平台那样再合成
               QContextMenuEvent；MCP 的 right click 要能弹出列表/搜索框/胶囊菜单，这里补一发。
               MCP 右键菜单缺省不置顶，避免压住用户前台游戏/别的应用；需要置顶显式传 menu_topmost=true。 */
            XjsMenu::SetNextTopmost(p.value(QStringLiteral("menu_topmost")).toBool(
                p.value(QStringLiteral("菜单置顶")).toBool(false)));
            QContextMenuEvent ctx(QContextMenuEvent::Mouse, pt.toPoint(), gp.toPoint());
            QApplication::sendEvent(this, &ctx);
            XjsMenu::SetNextTopmost(true);
        }
        if (dbl) {
            QMouseEvent press2(QEvent::MouseButtonDblClick, pt, gp, btn, btn, Qt::NoModifier);
            QApplication::sendEvent(target, &press2);
            QMouseEvent rel2(QEvent::MouseButtonRelease, pt, gp, btn, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(target, &rel2);
        }
    };
    if (op == QLatin1String("down") || op == QLatin1String("up")) {
        qreal x = 0, y = 0;
        if (!coord(QStringLiteral("x"), width(), &x) || !coord(QStringLiteral("y"), height(), &y)) {
            if (err) *err = QStringLiteral("down/up 要合法的 x/y");
            return false;
        }
        const bool right = p.value(QStringLiteral("button")).toString().trimmed().toLower() == QLatin1String("right");
        const Qt::MouseButton btn = right ? Qt::RightButton : Qt::LeftButton;
        const bool down = (op == QLatin1String("down"));
        QWidget* target = nullptr;
        QPointF pt, gp;
        resolvePointer(x, y, &target, &pt, &gp);
        if (!right && down) focusOnClick(target);
        QMouseEvent ev(down ? QEvent::MouseButtonPress : QEvent::MouseButtonRelease, pt, gp, btn,
                       down ? btn : Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(target, &ev);
        update();
        return true;
    }
    if (op == QLatin1String("click")) {
        qreal x = 0, y = 0;
        if (!coord(QStringLiteral("x"), width(), &x) || !coord(QStringLiteral("y"), height(), &y)) {
            if (err) *err = QStringLiteral("click 要合法的 x/y (客户区逻辑像素; space=window 时给 window.layout 的物理坐标)");
            return false;
        }
        clickAt(x, y);
        update();
        return true;
    }
    if (op == QLatin1String("move")) {
        qreal x = 0, y = 0;
        if (!coord(QStringLiteral("x"), width(), &x) || !coord(QStringLiteral("y"), height(), &y)) {
            if (err) *err = QStringLiteral("move 要合法的 x/y");
            return false;
        }
        /* hold=left：带住左键的移动（MCP 注入"拖选"用；默认无按键 = 悬停语义） */
        const bool holdLeft = p.value(QStringLiteral("hold")).toString().trimmed().toLower()
                              == QLatin1String("left");
        QWidget* target = nullptr;
        QPointF pt, gp;
        resolvePointer(x, y, &target, &pt, &gp);
        QMouseEvent mv(QEvent::MouseMove, pt, gp,
                       Qt::NoButton, holdLeft ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(target, &mv);
        update();
        return true;
    }
    if (op == QLatin1String("wheel")) {
        qreal x = 0, y = 0;
        if (!coord(QStringLiteral("x"), width(), &x) || !coord(QStringLiteral("y"), height(), &y)) {
            if (err) *err = QStringLiteral("wheel 要合法的 x/y");
            return false;
        }
        int delta = p.value(QStringLiteral("delta")).toInt(-120);
        if (delta == 0) delta = -120;
        QWidget* target = nullptr;
        QPointF pt, gp;
        resolvePointer(x, y, &target, &pt, &gp);
        QWheelEvent ev(pt, gp, QPoint(), QPoint(0, delta),
                       Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(target, &ev);
        update();
        return true;
    }
    if (op == QLatin1String("type")) {
        const QString text = p.value(QStringLiteral("text")).toString();
        if (text.isEmpty()) { if (err) *err = QStringLiteral("type 要给 text"); return false; }
        /* 第一方 Qt 面板（AI 助手等）里的输入框是真子控件：焦点在子控件时必须投给它，
           否则 MCP 打字永远只进搜索框，面板输入无法自动化验收。 */
        QWidget* target = QApplication::focusWidget();
        if (!target || target == this) {
            FocusSearch(true);
            target = this;
        }
        for (const QChar ch : text) {
            if (ch.isNull() || ch.category() == QChar::Other_Control) continue;
            const int key = ch.toUpper().unicode();
            QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier, QString(ch));
            QApplication::sendEvent(target, &press);
            QKeyEvent rel(QEvent::KeyRelease, key, Qt::NoModifier, QString(ch));
            QApplication::sendEvent(target, &rel);
        }
        target->update();
        update();
        return true;
    }
    if (op == QLatin1String("key")) {
        QString text;
        const int key = ProbeKeyCode(p.value(QStringLiteral("key")).toString(), &text);
        if (key == 0) {
            if (err) *err = QStringLiteral("key 不认识 (Return/Enter/Escape/Backspace/Delete/Insert/Tab/Space/Left/Right/Up/Down/Home/End/PageUp/PageDown/F1–F12)");
            return false;
        }
        const Qt::KeyboardModifiers keyMods = ProbeMods(p.value(QStringLiteral("mods")).toString());
        QKeyEvent press(QEvent::KeyPress, key, keyMods, text);
        QKeyEvent rel(QEvent::KeyRelease, key, keyMods, text);
        /* 菜单/下拉是独立 popup；真实键盘落在它上面，Esc/回车/箭头才不会白发给宿主。
           第一方 Qt 面板的输入框是真子控件，焦点在子控件时也必须投给它。 */
        QWidget* target = QApplication::activePopupWidget();
        if (!target || target == this || !target->isVisible()) {
            target = QApplication::focusWidget();
            if (!target || target == this) target = this;
        }
        QApplication::sendEvent(target, &press);
        QApplication::sendEvent(target, &rel);
        target->update();
        update();
        return true;
    }
    if (err) *err = QStringLiteral("op 只认 click|move|wheel|type|key");
    return false;
}

void XjsHostWindow::PreparePreview() {
    if (!m_win.PreviewVisible()) {
        m_previewPoll.stop();
        m_win.PreviewPluginEnd();
        m_previewTakeover.Reset();
        m_win.PreviewPrepare();
        return;
    }
    const int fid = m_win.PreviewFileId();
    if (m_previewTakeover.BeginFile(fid)) {
        ++s_previewRequestSeq;
        const int req = s_previewRequestSeq;
        /* 先落世代再问插件：插件允许在 OnPreview 里同步交付（参照实现也接受这种写法），
           交付回调要能看到当前 requestId。插件拒绝接管再撤掉占位。 */
        m_previewTakeover.SetRequest(req);
        m_win.PreviewPluginBegin(req, fid);
        if (fid >= 0 && m_win.SelCount() == 1 &&
            PluginHost::Instance().PreviewTake(fid, req, PluginToken())) {
            /* 插件已接管，等异步交付。 */
        } else {
            m_previewTakeover.ClearRequest();
            m_win.PreviewPluginEnd();
        }
    }
    m_win.PreviewPrepare();
    if (m_win.PreviewPending()) {
        if (!m_previewPoll.isActive()) m_previewPoll.start();
    } else {
        m_previewPoll.stop();
    }
}

bool XjsHostWindow::PluginPreviewDeliverBitmap(int requestId, const QImage& img) {
    if (!m_win.PreviewVisible() || !m_win.PreviewPluginActive() ||
        !m_previewTakeover.Matches(requestId) || requestId != m_win.PreviewPluginRequest())
        return false;
    m_win.PreviewPluginSetImage(requestId, img);
    update();
    return true;
}

bool XjsHostWindow::PluginPreviewDeliverText(int requestId, const QString& text) {
    if (!m_win.PreviewVisible() || !m_win.PreviewPluginActive() ||
        !m_previewTakeover.Matches(requestId) || requestId != m_win.PreviewPluginRequest())
        return false;
    m_win.PreviewPluginSetText(requestId, text);
    update();
    return true;
}

QVector<int> XjsHostWindow::PluginSelectedFileIds() const {
    int ignored = 0;
    return PluginSelectedFileIds(-1, &ignored);
}

QVector<int> XjsHostWindow::PluginSelectedFileIds(int maxCount, int* total) const {
    QVector<int> out;
    int count = 0;
    const QSet<int>& rows = m_win.SelectedRows();
    /* 排序后的前 N 个用小顶堆筛：选中集本身已在 QSet 里，不额外复制整份 ID 表
       （Ctrl+A 全选几百万行时，旧实现会再分配一份等大的 QVector）。 */
    const auto 收一行 = [&](int row) {
        if (row < 0 || row >= m_win.RowCount()) return;
        const int id = m_win.IdAt(row);
        ++count;
        if (id < 0) return;
        if (maxCount < 0) {
            out << id;
        } else if (maxCount == 0 || out.size() >= maxCount) {
            if (out.isEmpty() || id >= out.front()) return;
            std::pop_heap(out.begin(), out.end());
            out.back() = id;
            std::push_heap(out.begin(), out.end());
        } else {
            out << id;
            std::push_heap(out.begin(), out.end());
        }
    };
    if (rows.isEmpty()) {
        收一行(m_win.SelectedIndex());
    } else {
        for (int row : rows) 收一行(row);
    }
    if (!out.isEmpty()) std::sort(out.begin(), out.end());
    if (total) *total = count;
    return out;
}

bool XjsHostWindow::PluginSelectIds(const QVector<int>& fileIds, const QString& op, int row,
                                    int rowTo, int step, int jump, int flags,
                                    QVector<int>* hitOut, int* missOut) {
    const ResultIdLookup ids = m_win.ResultIds();
    QString act = op;
    if (act.isEmpty() || act == QLatin1String("replace")) act = QStringLiteral("替换");
    else if (act == QLatin1String("add")) act = QStringLiteral("追加");
    else if (act == QLatin1String("remove")) act = QStringLiteral("移除");
    else if (act == QLatin1String("clear")) act = QStringLiteral("清空");
    else if (act == QLatin1String("all")) act = QStringLiteral("全选");
    else if (act == QLatin1String("range")) act = QStringLiteral("区间");
    else if (act == QLatin1String("move")) act = QStringLiteral("移动");
    else if (act == QLatin1String("toggle") || act == QStringLiteral("折叠")) act = QStringLiteral("展开");
    const bool extend = (flags & 2) != 0;          /* XJS_SELECT_EXTEND */
    const bool scroll = (flags & 1) == 0;          /* XJS_SELECT_NO_SCROLL 的反面 */
    const bool focusList = (flags & 4) == 0;       /* XJS_SELECT_NO_FOCUS 的反面 */

    int primary = -1;
    if (act == QStringLiteral("清空")) {
        m_win.ClearRowSelection();
        primary = -1;
    } else if (act == QStringLiteral("全选")) {
        m_win.SelectAllRows();
        primary = m_win.SelectedIndex();   /* 全选已定首行，不再逐行问引擎要 ID */
    } else if (act == QStringLiteral("区间")) {
        if (row < 0 || row >= ids.Size()) return false;
        const int to = rowTo < 0 ? row : rowTo;
        m_win.SelectRange(row, to);
        m_win.SetFocusRow(row);
        primary = row;
    } else if (act == QStringLiteral("移动")) {
        int target = m_win.FocusRow();
        if (jump == 1) target = 0;
        else if (jump == 2) target = ids.Size() - 1;
        else target += step;
        if (target < 0) target = 0;
        if (target >= ids.Size()) target = ids.Size() - 1;
        if (target < 0) return false;
        if (extend) MoveFocusRow(target, true, false);
        else m_win.SetSelectedIndex(target);
        m_win.SetFocusRow(target);
        primary = target;
    } else if (act == QStringLiteral("展开")) {
        if (row < 0 || row >= ids.Size()) return false;
        ToggleGroupRow(row);   /* 组行/目录节点行同一条入口（回车键同义） */
        primary = row;
    } else {
        if (act == QStringLiteral("替换")) m_win.ClearRowSelection();
        bool first = true;
        for (int fid : fileIds) {
            const int at = m_win.Eng().RowOfFileId(fid);
            if (at < 0 || at >= ids.Size()) {
                if (missOut) ++*missOut;
                continue;
            }
            if (act == QStringLiteral("移除")) {
                if (m_win.IsRowSelected(at)) m_win.ToggleSelected(at);
            } else {
                if (!m_win.IsRowSelected(at)) m_win.ToggleSelected(at);
                if (first) {
                    primary = at;
                    first = false;
                }
            }
        }
    }
    if (primary >= 0 && scroll) EnsureRowVisible(primary);
    if (focusList) FocusSearch(false);
    NotifySelectionChanged();
    update();
    if (hitOut && primary >= 0) *hitOut << primary;
    return true;
}

bool XjsHostWindow::PluginShowFileMenu(int fileId, float x, float y, int* rowOut, QString* err) {
    if (!ChartListActive()) {
        if (err) *err = QStringLiteral("当前不在插件自绘整页");
        return false;
    }
    const int row = m_win.RowOfFileId(fileId);
    if (row < 0) {
        if (err) *err = QStringLiteral("文件不在当前结果中");
        return false;
    }
    /* 与原生列表右键完全同形：点在未选中的行先单选该行，点已选中项保留现有选中集。 */
    if (!m_win.IsRowSelected(row)) SelectRow(row, false);
    /* 事件坐标 = 画布局部 DIP（draw.content 页含 scrollY，减回去得视口本地）。 */
    QPointF local(x, y);
    if (!m_win.ChartViewportLocal()) local.setY(local.y() - m_win.ChartScrollY());
    const Layout& L = m_win.CurrentLayout();
    const QPointF cp(L.list.left() + local.x(), L.list.top() + local.y());
    ShowContextMenu(ContentToGlobal(cp), row);
    if (rowOut) *rowOut = row;
    return true;
}

QString XjsHostWindow::PluginProfileSlotText() const {
    const int idx = ProfileWindowService::Instance().IndexOfId(m_session.ProfileId());
    return idx >= 0 ? QString::number(idx) : QStringLiteral("-1");
}

void XjsHostWindow::PluginToast(const QString& text, int type) {
    /* 插件 SDK：0=info 1=success 2=warn 3=error → 本窗：0=info 1=error 2=warn 3=success */
    const int t = (type < 0 || type > 3) ? 0 : type;
    ShowToastType(text, t == 1 ? 3 : (t == 3 ? 1 : t));
}

} // namespace xjs

