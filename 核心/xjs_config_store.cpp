#include "xjs_config_store.h"
#include "xjs_path.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>
#include <QtDebug>

#include "xjs_app.h"

namespace xjs {

QString ConfigStore::FilePath() const {
    if (!m_filePath.isEmpty()) return m_filePath;
    return XjsPathJoin(DataDir(), QStringLiteral("qt_settings.json"));
}

QJsonObject ConfigStore::ReadAll() const {
    QJsonObject out;
    ReadObject(&out, nullptr);
    return out;
}

bool ConfigStore::ReadObject(QJsonObject* out, QString* err) const {
    *out = QJsonObject();
    const QString path = FilePath();
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (!QFileInfo::exists(path)) return true;   /* 首次运行：按空对象处理。 */
        if (err) *err = QStringLiteral("配置读取失败：%1").arg(path);
        qWarning().noquote() << "配置读取失败:" << path;
        return false;
    }
    const QByteArray 原始 = f.readAll();
    f.close();
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(原始, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (err) *err = QStringLiteral("配置解析失败：%1（%2）").arg(path, pe.errorString());
        qWarning().noquote() << "配置解析失败:" << path << pe.errorString();
        return false;
    }
    *out = doc.object();
    return true;
}

QJsonValue ConfigStore::Value(const QString& key) const {
    return ReadAll().value(key);
}

bool ConfigStore::WriteAll(const QJsonObject& root, const QString& what, QString* err) const {
    const QString path = FilePath();
    const QString dir = QFileInfo(path).absolutePath();
    if (!dir.isEmpty() && !QDir().mkpath(dir)) {
        if (err) *err = QStringLiteral("%1：配置目录创建失败 %2").arg(what, dir);
        return false;
    }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (err) *err = QStringLiteral("%1：配置打开失败 %2").arg(what, path);
        return false;
    }
    const QByteArray 内容 = QJsonDocument(root).toJson(QJsonDocument::Indented);
    const qint64 写入 = f.write(内容);
    if (写入 != 内容.size()) {
        if (err) *err = QStringLiteral("%1：配置写入不完整 %2").arg(what, path);
        f.cancelWriting();
        return false;
    }
    if (!f.commit()) {
        if (err) *err = QStringLiteral("%1：配置写入失败 %2").arg(what, path);
        return false;
    }
    return true;
}

bool ConfigStore::Update(const QString& what, const std::function<void(QJsonObject&)>& mutate,
                         QString* err) const {
    QJsonObject root;
    if (!ReadObject(&root, err)) return false;   /* 坏配置不覆盖：保留原文件，等用户/工具修复。 */
    mutate(root);
    return WriteAll(root, what, err);
}

} // namespace xjs
