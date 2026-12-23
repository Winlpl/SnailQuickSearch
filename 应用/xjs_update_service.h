#pragma once
/*
 * xjs_update_service.h — 检查更新的唯一网络入口
 *
 * 【职责】请求更新清单、校验版本、决定“有新版本/已是最新/失败”，并把结果发成信号。
 *        不认识窗口、Toast、按钮，也不弹任何确认卡。
 * 【边界】属于应用层：只依赖 QtCore/QtNetwork；UI 订阅信号后自行呈现。
 * 【策略】单飞：上一次未结束时不重复发请求；下载地址只认官网白名单，越界回落官网。
 *        直接读官网统一配置 downloads.json：按 平台[].标识 取本平台的 版本/更新说明/更新日志
 *        （三端构建时刻/发版进度可不同），条目缺失则回落顶层字段。
 */
#include <QObject>
#include <QString>

namespace xjs {

class UpdateService : public QObject {
    Q_OBJECT
public:
    explicit UpdateService(QString currentVersion, QObject* parent = nullptr);

    bool Busy() const { return m_busy; }

    /* 用户主动触发才调用；返回 false = 已有请求在途 */
    bool Check();

    /* 1.2.3.4 四段数值比较；格式非法返回 -2（不把坏清单当“已是最新”） */
    static int CompareVersions(const QString& a, const QString& b);

signals:
    void checkFailed();
    void upToDate();
    /* latest/notes/url 已过版本与白名单校验，可直接展示 */
    void updateAvailable(const QString& latest, const QString& notes, const QString& url);

private:
    QString m_currentVersion;
    bool    m_busy = false;
};

} // namespace xjs
