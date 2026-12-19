#pragma once
/*
 * xjs_plugin_dialog_port.h — 插件宿主对“对话框”的窄口
 *
 * 插件宿主只负责判断插件请求要哪种对话框；真正弹原生窗的实现放在界面/平台侧，
 * 由 main 组装时注入。这样 xjs_plugin_host.cpp 不再直接 include QFileDialog /
 * QInputDialog / QMessageBox，也不会自己持有 QWidget。
 */
#include <QJsonArray>
#include <QString>
#include <QStringList>

#include "xjs_plugin_sdk.h"

namespace xjs {

class IPluginDialogPort {
public:
    virtual ~IPluginDialogPort() = default;

    virtual QString SaveFile(XjsWindowToken parent, const QString& title,
                             const QString& initialPath, const QString& filter) = 0;
    virtual QString OpenFile(XjsWindowToken parent, const QString& title,
                             const QString& initialDir, const QString& filter) = 0;
    virtual QStringList OpenFiles(XjsWindowToken parent, const QString& title,
                                  const QString& initialDir, const QString& filter) = 0;
    virtual QString SelectFolder(XjsWindowToken parent, const QString& title,
                                 const QString& initialDir) = 0;

    /* ok=false 表示用户取消；返回值只在 ok=true 时有效。 */
    virtual QString InputText(XjsWindowToken parent, const QString& title, const QString& desc,
                              const QString& initial, bool* ok) = 0;

    /* buttons 的每项是 { "text": "按钮文案" }；返回 1 = 有选择，pick 为下标。 */
    virtual int Confirm(XjsWindowToken parent, const QString& title, const QString& desc,
                        const QJsonArray& buttons, int* pick) = 0;
};

} // namespace xjs
