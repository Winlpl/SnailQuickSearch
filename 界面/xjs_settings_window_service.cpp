#include "xjs_settings_window_service.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>

#include "xjs_settings_window.h"

namespace xjs {

SettingsWindowService& SettingsWindowService::Instance() {
    static SettingsWindowService s;
    return s;
}

bool SettingsWindowService::IsOpen() const {
    return m_window != nullptr;
}

XjsSettingsWindow* SettingsWindowService::Open(SettingsHostPort* owner, int cat, bool scrollScope,
                                               bool topmost) {
    /* 参照 XjsSettingsShow：设置窗只有一个 s_set.hwnd；已开窗只重绑 owner 并重读设置，
       不再按每个搜索窗各建一个设置窗。 */
    const bool fresh = !m_window;
    if (fresh) {
        m_window = new XjsSettingsWindow(owner);
        m_window->setAttribute(Qt::WA_DeleteOnClose, true);
    } else if (m_window->Owner() != owner) {
        m_window->RebindOwner(owner);
    }
    /* 参照 XjsSettingsShow：已开窗只重写 rowsDirty/标题/可选切页并原位 ShowWindow，
       不按新 owner 重定位；首次创建才走 OpenAt 的居中与夹屏。 */
    m_window->OpenAt(cat, !fresh, scrollScope);
    if (m_topmost) m_topmost(m_window, topmost);
    return m_window;
}

void SettingsWindowService::Close() {
    if (m_window) m_window->close();
}

bool SettingsWindowService::RebindIfOwner(SettingsHostPort* oldOwner, SettingsHostPort* newOwner) {
    if (!m_window || m_window->Owner() != oldOwner || !newOwner) return false;
    m_window->RebindOwner(newOwner);
    return true;
}

void SettingsWindowService::SetTopmostApplier(TopmostApplier applier) {
    m_topmost = std::move(applier);
}

void SettingsWindowService::SyncTopmost(SettingsHostPort* owner, bool on) {
    if (!m_window || m_window->Owner() != owner) return;
    if (m_topmost) m_topmost(m_window, on);
}

void SettingsWindowService::SyncOwnerTitle(SettingsHostPort* owner) {
    if (m_window && m_window->Owner() == owner) m_window->SyncOwnerTitle();
}

void SettingsWindowService::SetPageZoom(SettingsHostPort* owner, int tenths) {
    if (m_window && m_window->Owner() == owner) m_window->SetPageZoom(tenths);
}

void SettingsWindowService::RefreshIfOwner(SettingsHostPort* owner) {
    /* 皮肤/语言等由 owner 变更后：同步设置窗显示字段、清 Markdown 配色缓存并重绘。 */
    if (m_window && m_window->Owner() == owner) m_window->RefreshFromOwner();
}

void SettingsWindowService::RaiseIfOwner(SettingsHostPort* owner) {
    if (m_window && m_window->Owner() == owner && m_window->isVisible()) m_window->raise();
}

bool SettingsWindowService::IsVisibleForOwner(SettingsHostPort* owner) const {
    return m_window && owner && m_window->Owner() == owner && m_window->isVisible();
}

void SettingsWindowService::HideForOwner(SettingsHostPort* owner) {
    if (m_window && m_window->Owner() == owner) m_window->hide();
}

QWidget* SettingsWindowService::VisibleWidget() const {
    return (m_window && m_window->isVisible()) ? m_window.data() : nullptr;
}

QStringList SettingsWindowService::PageNames() const {
    return XjsSettingsWindow::CategoryLabels();
}

QString SettingsWindowService::StateJson() const {
    QJsonObject o;
    if (!m_window || !m_window->isVisible()) {
        o.insert(QStringLiteral("打开"), false);
    } else {
        o.insert(QStringLiteral("打开"), true);
        o.insert(QStringLiteral("页"), m_window->CategoryName());
        o.insert(QStringLiteral("下标"), m_window->Category());
        o.insert(QStringLiteral("滚动"), m_window->ScrollOffset());
        o.insert(QStringLiteral("最大滚动"), m_window->MaxScrollValue());
        const QRect r = m_window->frameGeometry();
        o.insert(QStringLiteral("窗口矩形"), QJsonArray{r.left(), r.top(), r.right(), r.bottom()});
    }
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QJsonObject SettingsWindowService::LayoutJson() const {
    if (!m_window || !m_window->isVisible()) return QJsonObject();
    return m_window->UiLayout();
}

bool SettingsWindowService::Input(const QString& payload, QString* err) {
    if (!m_window || !m_window->isVisible()) {
        if (err) *err = QStringLiteral("设置窗没有打开");
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(payload.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (err) *err = QStringLiteral("输入载荷不是 JSON 对象");
        return false;
    }
    return m_window->UiProbe(doc.object(), err);
}

bool SettingsWindowService::Op(SettingsHostPort* owner, const QString& op, const QString& page,
                               bool topmost) {
    if (op == QLatin1String("close") || op == QStringLiteral("关闭")) {
        Close();
        return true;
    }
    if (op == QLatin1String("state") || op == QStringLiteral("查")) return true;
    int cat = -1;
    if (!page.isEmpty()) {
        cat = XjsSettingsWindow::CategoryFromLabel(page);
        if (cat < 0) return false;   /* 未知名 = 调参错，不静默开首页 */
    }
    if (!owner) return false;
    Open(owner, cat, false, topmost);
    return IsOpen();
}

} // namespace xjs
