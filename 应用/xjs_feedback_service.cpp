#include "xjs_feedback_service.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSysInfo>
#include <QUrl>

namespace xjs {

FeedbackService::FeedbackService(QObject* parent) : QObject(parent) {}

bool FeedbackService::Submit(const QString& sentence, const QString& chain,
                             const QString& appVersion, const QString& languageCode) {
    if (sentence.isEmpty() || m_busy) return false;
    m_busy = true;

    QJsonObject o;
    o.insert(QStringLiteral("类型"), QStringLiteral("一句话"));
    o.insert(QStringLiteral("软件版本"), appVersion);
    o.insert(QStringLiteral("一句话"), sentence);
    o.insert(QStringLiteral("胶囊链"), chain);
    o.insert(QStringLiteral("错误片段"), QString());
    o.insert(QStringLiteral("错误类型"), -1);
    o.insert(QStringLiteral("系统版本"), QSysInfo::prettyProductName());
    o.insert(QStringLiteral("界面语言"), languageCode);

    auto* nam = new QNetworkAccessManager(this);
    QNetworkRequest req(QUrl(QStringLiteral("https://www.xunjieso.com/api/feedback")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("SnailQuickSearch/") + appVersion);
    req.setTransferTimeout(8000);   /* DNS/代理挂死时也要让 finished 到达，m_busy 才能复位 */
    auto* reply = nam->post(req, QJsonDocument(o).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, nam] {
        m_busy = false;
        const bool ok = reply->error() == QNetworkReply::NoError &&
                        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200;
        reply->deleteLater();
        nam->deleteLater();
        if (ok) emit submitted();
        else    emit failed();
    });
    return true;
}

} // namespace xjs
