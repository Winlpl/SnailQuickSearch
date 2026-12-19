/*
 * xjs_plugin_dialog_port.cpp — 插件对话框的 Qt 实现
 *
 * 只做“把端口请求翻译成 QFileDialog / QInputDialog / QMessageBox”，
 * 不参与插件生命周期、不解析插件清单。父窗由窗口令牌反查宿主窗。
 */
#include "xjs_qt_plugin_dialog_port.h"

#include "xjs_window_token_registry.h"

#include <QAbstractButton>
#include <QFileDialog>
#include <QInputDialog>
#include <QJsonObject>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QWidget>

namespace xjs {
namespace {

QWidget* ParentOf(XjsWindowToken token) {
    if (token == 0) return nullptr;
    return static_cast<QWidget*>(WindowTokenRegistry::Instance().Find(token));
}

} // namespace

QString QtPluginDialogPort::SaveFile(XjsWindowToken parent, const QString& title,
                                    const QString& initialPath, const QString& filter) {
    return QFileDialog::getSaveFileName(ParentOf(parent), title, initialPath, filter);
}

QString QtPluginDialogPort::OpenFile(XjsWindowToken parent, const QString& title,
                                     const QString& initialDir, const QString& filter) {
    return QFileDialog::getOpenFileName(ParentOf(parent), title, initialDir, filter);
}

QStringList QtPluginDialogPort::OpenFiles(XjsWindowToken parent, const QString& title,
                                          const QString& initialDir, const QString& filter) {
    return QFileDialog::getOpenFileNames(ParentOf(parent), title, initialDir, filter);
}

QString QtPluginDialogPort::SelectFolder(XjsWindowToken parent, const QString& title,
                                         const QString& initialDir) {
    return QFileDialog::getExistingDirectory(ParentOf(parent), title, initialDir);
}

QString QtPluginDialogPort::InputText(XjsWindowToken parent, const QString& title,
                                      const QString& desc, const QString& initial,
                                      bool* ok) {
    return QInputDialog::getText(ParentOf(parent), title, desc, QLineEdit::Normal, initial, ok);
}

int QtPluginDialogPort::Confirm(XjsWindowToken parent, const QString& title,
                                const QString& desc, const QJsonArray& buttons, int* pick) {
    QMessageBox box(ParentOf(parent));
    box.setWindowTitle(title);
    box.setText(desc);
    QVector<QAbstractButton*> created;
    for (const QJsonValue& v : buttons) {
        const QJsonObject b = v.toObject();
        QAbstractButton* btn =
            box.addButton(b.value(QStringLiteral("text")).toString(), QMessageBox::ActionRole);
        created << btn;
    }
    box.exec();
    const int idx = created.indexOf(box.clickedButton());
    if (idx < 0) {
        if (pick) *pick = -1;
        return 0;
    }
    if (pick) *pick = idx;
    return 1;
}

} // namespace xjs
