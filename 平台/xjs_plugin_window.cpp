#include "xjs_plugin_window.h"

#include <QApplication>
#include <QJsonArray>
#include <QWidget>

namespace XjsPluginWindowBridge {
namespace {

QString TokenOf(QWidget* w)
{
    /* token 由插件公共窗口基类 xjsp::Window 在构造时签发并写进动态属性；
       宿主只转抄，不生成、不补发。老窗口没有该属性就不认，避免 token 权威回到宿主。 */
    const QVariant cached = w->property("xjsPluginToken");
    return cached.isValid() ? cached.toString() : QString();
}

QString TitleOf(QWidget* w)
{
    const QVariant t = w->property("xjsPluginTitle");
    if (t.isValid() && !t.toString().isEmpty()) return t.toString();
    return w->windowTitle();
}

/* 只认插件公共窗口基类登记的顶层窗口（普通输入框/菜单等 QWidget 也被 topLevelWidgets 收录）。 */
bool IsPluginWindow(QWidget* w)
{
    if (!w) return false;
    const QVariant id = w->property("xjsPluginId");
    const QVariant token = w->property("xjsPluginToken");
    return id.isValid() && !id.toString().isEmpty() &&
           token.isValid() && !token.toString().isEmpty();
}

}   // namespace

QWidget* Find(const QString& token)
{
    if (token.isEmpty()) return nullptr;
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (!IsPluginWindow(w)) continue;
        if (TokenOf(w).compare(token, Qt::CaseInsensitive) == 0) return w;
    }
    return nullptr;
}

QJsonArray ListJson(bool visibleOnly)
{
    QJsonArray a;
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (!IsPluginWindow(w)) continue;
        if (visibleOnly && !w->isVisible()) continue;
        QJsonObject o;
        o.insert(QStringLiteral("token"), TokenOf(w));
        o.insert(QStringLiteral("plugin"), w->property("xjsPluginId").toString());
        o.insert(QStringLiteral("title"), TitleOf(w));
        o.insert(QStringLiteral("visible"), w->isVisible());
        o.insert(QStringLiteral("minimized"), w->isMinimized());
        o.insert(QStringLiteral("maximized"), w->isMaximized());
        o.insert(QStringLiteral("topmost"), (w->windowFlags() & Qt::WindowStaysOnTopHint) != 0);
        const QRect r = w->frameGeometry();
        o.insert(QStringLiteral("x"), r.x());
        o.insert(QStringLiteral("y"), r.y());
        o.insert(QStringLiteral("w"), r.width());
        o.insert(QStringLiteral("h"), r.height());
        a.append(o);
    }
    return a;
}

}   // namespace XjsPluginWindowBridge
