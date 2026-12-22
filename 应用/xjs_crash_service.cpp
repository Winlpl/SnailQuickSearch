#include "xjs_crash_service.h"

#include "xjs_app.h"
#include "xjs_crash.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>
#include <utility>

namespace xjs {
namespace {

struct ReportMeta {
    QString phase;
    QString exception;
};

QString FieldFromReport(const QString& text, const QString& key) {
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (line.startsWith(key)) {
            const QString rest = line.mid(key.size()).trimmed();
            if (rest.startsWith(QLatin1Char(':')) || rest.startsWith(QChar(0xFF1A)))
                return rest.mid(1).trimmed();
        }
    }
    return {};
}

ReportMeta ParseMeta(const QString& text) {
    ReportMeta m;
    m.phase = FieldFromReport(text, QStringLiteral("阶段"));
    m.exception = FieldFromReport(text, QStringLiteral("异常"));
    if (m.exception.isEmpty()) m.exception = FieldFromReport(text, QStringLiteral("信号"));
    return m;
}

QString CleanText(QString s) {
    s.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    s.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QString home = QDir::homePath();
    if (home.size() > 2) {
        QString native = QDir::toNativeSeparators(home);
        QString slash = QDir::fromNativeSeparators(home);
        if (!native.isEmpty()) s.replace(native, QStringLiteral("<用户目录>"), Qt::CaseInsensitive);
        if (!slash.isEmpty() && slash != native)
            s.replace(slash, QStringLiteral("<用户目录>"), Qt::CaseInsensitive);
    }
    return s;
}

} // namespace

CrashReportService::CrashReportService(QObject* parent) : QObject(parent) {}

QString CrashReportService::CrashDirectory() {
    const std::string dir = CrashDirectoryUtf8();
    return dir.empty() ? QString() : QString::fromUtf8(dir.c_str(), qsizetype(dir.size()));
}

QStringList CrashReportService::PendingReports() {
    const QString dirPath = CrashDirectory();
    if (dirPath.isEmpty()) return {};
    QDir dir(dirPath);
    const QStringList names = dir.entryList({QStringLiteral("snailqt_crash_*.txt")},
                                            QDir::Files | QDir::Readable,
                                            QDir::Name | QDir::Reversed);
    QStringList out;
    out.reserve(names.size());
    for (const QString& n : names) out.append(dir.absoluteFilePath(n));
    return out;
}

QString CrashReportService::ReadReport(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    const QByteArray bytes = f.read(128 * 1024);
    if (bytes.isEmpty()) return QString();
    QString text;
    if (bytes.size() >= 2 && quint8(bytes.at(0)) == 0xFF && quint8(bytes.at(1)) == 0xFE) {
        text = QString::fromUtf16(reinterpret_cast<const char16_t*>(bytes.constData() + 2),
                                  (bytes.size() - 2) / 2);
    } else if (bytes.size() >= 2 && quint8(bytes.at(0)) == 0xFE && quint8(bytes.at(1)) == 0xFF) {
        QByteArray be = bytes.mid(2);
        for (qsizetype i = 0; i + 1 < be.size(); i += 2) std::swap(be[i], be[i + 1]);
        text = QString::fromUtf16(reinterpret_cast<const char16_t*>(be.constData()), be.size() / 2);
    } else {
        QByteArray utf8 = bytes;
        if (utf8.startsWith("\xEF\xBB\xBF")) utf8.remove(0, 3);
        text = QString::fromUtf8(utf8);
    }
    if (!text.isEmpty() && text.at(0) == QChar(0xFEFF)) text.remove(0, 1);
    return CleanText(text).trimmed();
}

void CrashReportService::MarkHandled(const QString& path, const QString& bucket) {
    if (path.isEmpty() || !QFileInfo::exists(path)) return;
    const QFileInfo fi(path);
    const QString dirPath = fi.absolutePath();
    const QString safeBucket = bucket.trimmed().isEmpty() ? QStringLiteral("skipped") : bucket.trimmed();
    const QString targetDir = QDir(dirPath).absoluteFilePath(safeBucket);
    QString target = QDir(targetDir).absoluteFilePath(fi.fileName());
    if (QDir().mkpath(targetDir)) {
        if (QFileInfo::exists(target)) {
            const QString base = fi.completeBaseName();
            const int dot = base.lastIndexOf(QLatin1Char('_'));
            const QString prefix = dot > 0 ? base.left(dot) : base;
            target = QDir(targetDir).absoluteFilePath(
                QStringLiteral("%1_%2.txt").arg(prefix).arg(QDateTime::currentMSecsSinceEpoch()));
        }
        if (QFile::rename(path, target)) return;
    }
    /* 移目录失败（权限/占用）：原地加后缀，PendingReports 只认 .txt，不再重复提示。 */
    QFile::rename(path, path + QLatin1Char('.') + safeBucket);
}

QString CrashReportService::FormatReportForDisplay(const QString& report, int maxChars) {
    if (maxChars <= 0 || report.size() <= maxChars) return report;
    return report.left(maxChars) + QStringLiteral("\n…（仅展示前 %1 字，发送时附带完整报告）").arg(maxChars);
}

bool CrashReportService::Submit(const QString& reportPath, const QString& appVersion,
                                const QString& languageCode) {
    if (m_busy) return false;
    const QString report = ReadReport(reportPath);
    if (report.isEmpty()) return false;
    m_busy = true;

    const ReportMeta meta = ParseMeta(report);
    QJsonObject o;
    o.insert(QStringLiteral("类型"), QStringLiteral("崩溃报告"));
    o.insert(QStringLiteral("软件版本"), appVersion);
    o.insert(QStringLiteral("编译时间"), AppBuildTimeText());
    o.insert(QStringLiteral("阶段"), meta.phase);
    o.insert(QStringLiteral("异常"), meta.exception);
    o.insert(QStringLiteral("界面语言"), languageCode);
    o.insert(QStringLiteral("报告"), report.left(50000));

    QNetworkAccessManager* nam = new QNetworkAccessManager(this);
    QNetworkRequest req(QUrl(QStringLiteral("https://www.xunjieso.com/api/crash")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json; charset=utf-8"));
    req.setRawHeader("User-Agent", ("SnailQuickSearch/" + appVersion).toUtf8());
    req.setTransferTimeout(12000);
    QNetworkReply* reply = nam->post(req, QJsonDocument(o).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, nam, reportPath] {
        const bool ok = reply->error() == QNetworkReply::NoError
                     && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200;
        reply->deleteLater();
        nam->deleteLater();
        m_busy = false;
        if (ok) emit submitted(reportPath);
        else emit failed(reportPath);
    });
    return true;
}

} // namespace xjs