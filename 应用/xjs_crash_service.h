#pragma once
/*
 * xjs_crash_service.h — 崩溃报告扫描 / 读取 / 上传 / 归档（启动后 UI 线程用）
 *
 * 崩溃处理器只负责落盘；本服务在正常启动后扫描未处理报告、交给宿主提示用户确认，
 * 确认后才 POST 到官网 /api/crash。发送成功移到 sent/，跳过移到 skipped/，发送失败
 * 保留在 failed/（文件内容不丢，但下次启动不再重复骚扰）。
 */
#include <QObject>
#include <QString>
#include <QStringList>

namespace xjs {

class CrashReportService : public QObject {
    Q_OBJECT
public:
    explicit CrashReportService(QObject* parent = nullptr);

    /* 崩溃报告目录（与 xjs::CrashInstall 同源，UTF-8 → QString）；安装前为空串。 */
    static QString CrashDirectory();

    /* 尚未处理（待询问）的报告路径，最新在前；只扫目录顶层 snailqt_crash_*.txt。 */
    static QStringList PendingReports();

    /* 读取并解码报告（UTF-16 BOM / UTF-8），去掉用户主目录路径；最多读 128KB。 */
    static QString ReadReport(const QString& path);

    /* 处理完一份报告：移到 <bucket>/ 子目录（sent / skipped / failed）；失败则原地加后缀。 */
    static void MarkHandled(const QString& path, const QString& bucket);

    /* 给确认卡展示用：最多 maxChars 字符，超出加截断提示。 */
    static QString FormatReportForDisplay(const QString& report, int maxChars);

    bool Busy() const { return m_busy; }

    /* 上传一份报告（JSON POST /api/crash）；单飞，不排队不重试。 */
    bool Submit(const QString& reportPath, const QString& appVersion, const QString& languageCode);

signals:
    void submitted(const QString& path);
    void failed(const QString& path);

private:
    bool m_busy = false;
};

} // namespace xjs