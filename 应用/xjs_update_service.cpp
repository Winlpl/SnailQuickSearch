#include "xjs_update_service.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

namespace xjs {

namespace {
const char* const kUpdateUrl = "https://www.xunjieso.com/api/update.json";
const char* const kUpdateHome = "https://www.xunjieso.com/";
}

UpdateService::UpdateService(QString currentVersion, QObject* parent)
    : QObject(parent), m_currentVersion(std::move(currentVersion)) {}

int UpdateService::CompareVersions(const QString& a, const QString& b) {
    auto parse = [](const QString& s, unsigned int* out) -> bool {
        int seg = 0;
        for (const QString& part : s.split(QLatin1Char('.'))) {
            if (seg >= 4 || part.isEmpty()) return false;
            bool ok = false;
            const unsigned int v = part.toUInt(&ok);
            if (!ok) return false;
            out[seg++] = v;
        }
        return seg > 0;
    };
    unsigned int pa[4] = {0, 0, 0, 0}, pb[4] = {0, 0, 0, 0};
    if (!parse(a, pa) || !parse(b, pb)) return -2;
    for (int i = 0; i < 4; ++i) {
        if (pa[i] != pb[i]) return pa[i] > pb[i] ? 1 : -1;
    }
    return 0;
}

bool UpdateService::Check() {
    if (m_busy) return false;
    m_busy = true;

    auto* nam = new QNetworkAccessManager(this);
    QNetworkRequest req(QUrl(QString::fromLatin1(kUpdateUrl)));
    /* 无超时：DNS/代理挂死时 m_busy 永远不复位，设置页“检查更新”按钮只能等进程重启。 */
    req.setTransferTimeout(8000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("SnailQuickSearch/") + m_currentVersion);
    auto* reply = nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, nam] {
        m_busy = false;
        const QNetworkReply::NetworkError ne = reply->error();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        reply->deleteLater();
        nam->deleteLater();

        if (ne != QNetworkReply::NoError || status != 200) {
            emit checkFailed();
            return;
        }
        QJsonParseError pe{};
        const QJsonObject o = QJsonDocument::fromJson(body, &pe).object();
        const QString latest = o.value(QStringLiteral("最新版本")).toString().trimmed();
        if (pe.error != QJsonParseError::NoError || latest.isEmpty()) {
            emit checkFailed();
            return;
        }
        const int cmp = CompareVersions(latest, m_currentVersion);
        if (cmp == -2) {
            /* 清单版本号非法：不能当成“已是最新”掩盖过去 */
            emit checkFailed();
            return;
        }
        if (cmp <= 0) {
            emit upToDate();
            return;
        }
        QString url = o.value(QStringLiteral("下载地址")).toString().trimmed();
        if (!url.startsWith(QString::fromLatin1(kUpdateHome)))
            url = QString::fromLatin1(kUpdateHome);   /* 缺失/越界 = 官网兜底 */
        emit updateAvailable(latest,
                             o.value(QStringLiteral("更新说明")).toString().trimmed(), url);
    });
    return true;
}

} // namespace xjs
