#pragma once
/*
 * xjs_plugin_dialog_port.h — IPluginDialogPort 的 Qt 实现
 *
 * 这是“界面实现”，只由 main 组装时注入给插件宿主；插件宿主本体不 include 它。
 */
#include "xjs_plugin_dialog_port.h"

namespace xjs {

class QtPluginDialogPort final : public IPluginDialogPort {
public:
    QString SaveFile(XjsWindowToken parent, const QString& title,
                     const QString& initialPath, const QString& filter) override;
    QString OpenFile(XjsWindowToken parent, const QString& title,
                     const QString& initialDir, const QString& filter) override;
    QStringList OpenFiles(XjsWindowToken parent, const QString& title,
                          const QString& initialDir, const QString& filter) override;
    QString SelectFolder(XjsWindowToken parent, const QString& title,
                         const QString& initialDir) override;
    QString InputText(XjsWindowToken parent, const QString& title, const QString& desc,
                      const QString& initial, bool* ok) override;
    int Confirm(XjsWindowToken parent, const QString& title, const QString& desc,
                const QJsonArray& buttons, int* pick) override;
};

} // namespace xjs
