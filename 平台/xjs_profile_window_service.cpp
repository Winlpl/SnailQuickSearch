#include "xjs_profile_window_service.h"

#include <QApplication>
#include <QScreen>

#include "xjs_app.h"
#include "xjs_config.h"
#include "xjs_hotkey_service.h"
#include "xjs_host_window.h"
#include "xjs_host_window_registry.h"
#include "xjs_i18n.h"
#include "xjs_settings_window_service.h"

namespace xjs {

namespace {

/* 新档案的“上一次搜索词”种子 = 主窗当前词（现有版新窗无档案时按 Main 的当前词填入） */
QString MainWindowSearchText() {
    if (XjsHostWindow* w = HostWindowRegistry::Instance().Main()) return w->Window().Text();
    return QString();
}

const AppWindowConfig* MainWindowConfig() {
    XjsHostWindow* w = HostWindowRegistry::Instance().Main();
    return w ? &w->Cfg() : nullptr;
}

const QString kQuickLaunchName = QStringLiteral("快速搜索");

} // namespace

ProfileWindowService& ProfileWindowService::Instance() {
    static ProfileWindowService service;
    return service;
}

QString ProfileWindowService::NewProfileId() {
    ProfileStore& store = App::Get().profiles;
    store.EnsureLoaded();
    int n = 1;
    while (store.IndexOfId(QStringLiteral("w%1").arg(n)) >= 0) ++n;
    const int slot = store.Items().size();
    const QString id = QStringLiteral("w%1").arg(n);
    QString name;
    int nameNo = qMax(2, slot + 1);
    do {
        name = QStringLiteral("窗口 %1").arg(nameNo);
        bool used = false;
        for (const WindowProfile& p : store.Items()) if (p.name == name) used = true;
        if (used) ++nameNo;
        else break;
    } while (true);
    WindowProfile p;
    p.id = id;
    p.name = name;
    const AppWindowConfig* mainCfg = MainWindowConfig();
    p.cfg = mainCfg ? *mainCfg : App::Get().winCfg;
    /* 搜索范围是每窗字段：新档案不继承主窗的 scope（否则主窗限定会静默复制到新窗口）。 */
    p.cfg.scopeDefined = false;
    p.cfg.scopeOn = false;
    p.cfg.scope = QJsonArray();
    p.cfg.hotkeyMod = 0;   /* 新窗口不继承上一窗口的全局快捷键（现有版无内置默认热键） */
    p.cfg.hotkeyVk = 0;
    p.cfg.topmost = false; /* 新窗不因主窗图钉而压顶（现有版无档案新窗同口径） */
    p.cfg.lastSearch = MainWindowSearchText();
    p.cfgValid = true;
    store.Items().push_back(p);
    store.Save();
    return id;
}

XjsHostWindow* ProfileWindowService::SpawnNew(QWidget* anchor, bool sharedEngine) {
    return Spawn(NewProfileId(), anchor, true, sharedEngine);
}

/* 按档案建窗：有上次矩形就还原，没有就相对 anchor 错开一档 */
XjsHostWindow* ProfileWindowService::Spawn(const QString& id, QWidget* anchor, bool fresh,
                                           bool sharedEngine) {
    ProfileStore& store = App::Get().profiles;
    const int pi = store.IndexOfId(id);
    auto* w = new XjsHostWindow(nullptr, true, id, fresh, sharedEngine);
    w->setAttribute(Qt::WA_DeleteOnClose, true);
    if (pi >= 0) w->SetQuickLaunch(store.Items()[pi].quickLaunch);
    const QRect rc = pi >= 0 ? FitProfileRect(store.Items()[pi].rect) : QRect();
    if (!rc.isNull()) {
        w->setGeometry(rc);
    } else if (anchor) {
        const QRect g = anchor->geometry();
        w->move(g.x() + 28, g.y() + 28);
    }
    w->show();
    w->ActivateFromExternal();
    return w;
}

/* 主窗唯一入口：主窗还活着就返回它；已被销毁（关闭即销毁口径）就按主档案重建一扇。
   调用方一律“每次现取”，不得把返回指针长期存起来 —— 主窗随时可能被销毁。 */
XjsHostWindow* ProfileWindowService::MainOrCreate() {
    ProfileStore& store = App::Get().profiles;
    store.EnsureLoaded();
    const QString 主档案 = store.Items().isEmpty() ? QString() : store.Items().front().id;
    if (主档案.isEmpty()) return nullptr;
    for (XjsHostWindow* 窗 : HostWindowRegistry::Instance().All())
        if (窗 != nullptr && 窗->ProfileId() == 主档案) return 窗;
    return Spawn(主档案, nullptr, false, true);
}

/* 快速启动窗（参照 UrlResolveWindow 的 ql 分支）：按"快速启动"标记三态 —
   存活标记窗复用 → 未打开标记档案按槽重建 → 都没有才新建并在档案上打标记。
   新建的窗定名"快速搜索"（被占用则保留默认名，识别按标记不按名），初始样式只在
   全新创建时落：失焦即关、主屏居中、详情视图。 */
XjsHostWindow* ProfileWindowService::ResolveQuickLaunch(XjsHostWindow* self, bool* existed) {
    if (existed) *existed = false;
    ProfileStore& store = App::Get().profiles;
    store.EnsureLoaded();
    for (XjsHostWindow* w : HostWindowRegistry::Instance().All())
        if (w->QuickLaunch()) { if (existed) *existed = true; return w; }
    int idx = -1;
    for (int i = 1; i < store.Items().size(); ++i)
        if (store.Items()[i].quickLaunch) { idx = i; break; }
    if (idx > 0) {
        XjsHostWindow* w = Spawn(store.Items()[idx].id, self);
        if (w) { w->SetQuickLaunch(true); if (existed) *existed = true; return w; }
    }
    XjsHostWindow* w = Spawn(NewProfileId(), self, true);
    if (!w) return nullptr;
    const int pi = store.IndexOfId(w->ProfileId());
    if (pi > 0) {
        store.Items()[pi].quickLaunch = true;
        bool taken = false;
        for (int i = 0; i < store.Items().size(); ++i)
            if (i != pi && store.Items()[i].name == kQuickLaunchName) taken = true;
        for (XjsHostWindow* o : HostWindowRegistry::Instance().All())
            if (o != w && o->ProfileName() == kQuickLaunchName) taken = true;
        if (!taken) {
            QString err;
            Rename(pi, kQuickLaunchName, &err);
        }
        w->Cfg().focusAction = 1;   /* 失焦即关（快速启动器样式） */
        w->Cfg().appearPos = 2;     /* 主屏居中 */
        w->Cfg().viewMode = 2;      /* 详情视图 */
        w->Window().SetViewMode(2);
        w->PersistConfig();
        store.Save();
    }
    w->SetQuickLaunch(true);
    return w;
}

bool ProfileWindowService::IsOpen(int idx) const {
    ProfileStore& store = App::Get().profiles;
    store.EnsureLoaded();
    if (idx < 0 || idx >= store.Items().size()) return false;
    return HostWindowRegistry::Instance().ByProfileId(store.Items()[idx].id) != nullptr;
}

void ProfileWindowService::Open(int idx) {
    ProfileStore& store = App::Get().profiles;
    store.EnsureLoaded();
    if (idx < 0 || idx >= store.Items().size()) return;
    const QString id = store.Items()[idx].id;
    if (XjsHostWindow* open = HostWindowRegistry::Instance().ByProfileId(id)) {
        open->ActivateFromExternal();
        return;
    }
    Spawn(id, QApplication::activeWindow());
}

bool ProfileWindowService::Rename(int idx, const QString& rawName, QString* err) {
    ProfileStore& store = App::Get().profiles;
    store.EnsureLoaded();
    if (idx <= 0 || idx >= store.Items().size()) {
        if (err) *err = Tr(QStringLiteral("错误.保留名称"));
        return false;
    }
    const QString oldName = store.Items()[idx].name;
    ProfileRenameError why = ProfileRenameError::None;
    if (!store.RenameAt(idx, rawName, &why)) {
        if (err) {
            switch (why) {
            case ProfileRenameError::EmptyName:
                *err = Tr(QStringLiteral("错误.窗口名称为空"));
                break;
            case ProfileRenameError::ReservedName:
            case ProfileRenameError::ReservedSlot:
                *err = Tr(QStringLiteral("错误.保留名称"));
                break;
            case ProfileRenameError::TooLong:
                *err = Tr(QStringLiteral("错误.名称过长"));
                break;
            case ProfileRenameError::Duplicate:
                *err = Tr(QStringLiteral("错误.名称重复"));
                break;
            default:
                *err = Tr(QStringLiteral("错误.保留名称"));
                break;
            }
        }
        return false;
    }
    const QString name = store.Items()[idx].name;
    if (XjsHostWindow* w = HostWindowRegistry::Instance().ByProfileId(store.Items()[idx].id))
        w->ApplyProfileName(name);
    /* 专属搜索模式按档案名绑定：改名随迁（参照 XjsCmRenameWindow） */
    bool modesMoved = false;
    for (CustomMode& m : App::Get().customModes) {
        if (m.scope == 1 && m.ownerName == oldName) { m.ownerName = name; modesMoved = true; }
    }
    if (modesMoved) SaveCustomModes(&App::Get());
    store.Save();
    return true;
}

bool ProfileWindowService::RemoveRecord(int idx) {
    ProfileStore& store = App::Get().profiles;
    store.EnsureLoaded();
    if (idx <= 0 || idx >= store.Items().size()) return false;
    const QString deletedId = store.Items()[idx].id;
    const QString deletedName = store.Items()[idx].name;
    HotkeyService::Instance().Apply(deletedId, 0, 0);   /* 先卸热键：档案槽被删后不能再响应 */
    store.Items().removeAt(idx);
    /* 专属搜索模式按档案名绑定：删档连带删（参照 XjsCmPurgeWindow） */
    bool modesPurged = false;
    auto& modes = App::Get().customModes;
    for (int i = modes.size() - 1; i >= 0; --i) {
        if (modes[i].scope == 1 && modes[i].ownerName == deletedName) {
            modes.remove(i);
            modesPurged = true;
        }
    }
    if (modesPurged) SaveCustomModes(&App::Get());
    store.Save();
    return true;
}

bool ProfileWindowService::Remove(int idx) {
    ProfileStore& store = App::Get().profiles;
    store.EnsureLoaded();
    if (idx <= 0 || idx >= store.Items().size()) return false;
    XjsHostWindow* open = HostWindowRegistry::Instance().ByProfileId(store.Items()[idx].id);
    if (!RemoveRecord(idx)) return false;
    if (open) {
        /* 参照 3566：删的是设置窗 owner 时，设置窗不跟着销毁，回落主窗并重读主窗设置。 */
        XjsHostWindow* main = HostWindowRegistry::Instance().ByProfileId(QStringLiteral("main"));
        if (main && main != open)
            SettingsWindowService::Instance().RebindIfOwner(open, main);
        /* 档案先摘除再销毁：析构按 profileId 回写时已查不到条目，不会把刚删的档案写回来 */
        open->hide();
        open->deleteLater();
    }
    return true;
}

/* 档案矩形校验（参照 XjsProfileRectToCreate）：屏幕校验 + 工作区夹取。
   宽度<400 或高度<300 视为损坏；完全不在任何显示器上（外接屏拔掉）也视为无效，
   由调用方回落默认/级联落点；只是右/下溢出的，夹进该屏工作区而不是丢掉记忆。 */
QRect ProfileWindowService::FitProfileRect(const QRect& rc) {
    if (!rc.isValid() || rc.width() < 400 || rc.height() < 300) return QRect();
    QScreen* scr = QGuiApplication::screenAt(rc.center());
    if (!scr) {
        /* 中心不在任何屏：取相交面积最大的屏（只接受真正有交集的，面积 0 视为完全离屏） */
        qreal best = 0;
        for (QScreen* s : QGuiApplication::screens()) {
            const QRect inter = s->geometry().intersected(rc);
            const qreal area = qreal(inter.width()) * qreal(inter.height());
            if (area > best) { best = area; scr = s; }
        }
    }
    if (!scr) return QRect();
    const QRect wk = scr->availableGeometry();
    const int w = qMin(rc.width(), wk.width());
    const int h = qMin(rc.height(), wk.height());
    const int x = qBound(wk.left(), rc.x(), wk.right() + 1 - w);
    const int y = qBound(wk.top(), rc.y(), wk.bottom() + 1 - h);
    return QRect(x, y, w, h);
}

QStringList ProfileWindowService::Names() const {
    return App::Get().profiles.Names();
}

int ProfileWindowService::IndexOfId(const QString& id) const {
    return App::Get().profiles.IndexOfId(id);
}

int ProfileWindowService::HotkeyMod(int idx) const {
    return App::Get().profiles.HotkeyModAt(idx);
}

int ProfileWindowService::HotkeyVk(int idx) const {
    return App::Get().profiles.HotkeyVkAt(idx);
}

int ProfileWindowService::PrivateModeCount(const QString& winName) const {
    int n = 0;
    for (const CustomMode& m : App::Get().customModes)
        if (m.scope == 1 && m.ownerName == winName) ++n;
    return n;
}

} // namespace xjs
