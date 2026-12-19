#pragma once
/*
 * xjs_config_store.h — qt_settings.json 的唯一读写口
 *
 * 【职责】只做 JSON 文件存取：读全量、原子写全量、读改写一次完成。
 *        不解析任何业务键，不决定默认值，不持有 UI 状态。
 * 【单写者】当前所有调用都在 UI 线程；以后若出现后台写入，统一进这里排队的
 *          写队列，不要在调用点各开 QFile。
 * 【落盘】QSaveFile 原子替换：写完才改名，掉电/崩溃不会留下半截 JSON。
 */
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <functional>

namespace xjs {

class ConfigStore {
public:
    ConfigStore() = default;
    explicit ConfigStore(QString filePath) : m_filePath(filePath) {}

    /* 空 = 默认 data/qt_settings.json（DataDir 在首次访问时取，避免早于 QApplication） */
    QString FilePath() const;

    QJsonObject ReadAll() const;
    QJsonValue Value(const QString& key) const;

    /* 整份写回；失败时返回 false 并把原因写进 err（调用方负责日志/提示） */
    bool WriteAll(const QJsonObject& root, const QString& what, QString* err = nullptr) const;

    /* 读全量 → mutate → 整份写回；适合“只改自己那批键”的场景 */
    bool Update(const QString& what, const std::function<void(QJsonObject&)>& mutate,
                QString* err = nullptr) const;

private:
    /* 读全量；文件不存在视为空对象，存在但读不出/坏 JSON 返回 false。
       ReadAll 保留“坏 JSON = 空对象”的旧语义，Update 则必须拒绝覆盖原文件。 */
    bool ReadObject(QJsonObject* out, QString* err = nullptr) const;

    QString m_filePath;
};

} // namespace xjs
