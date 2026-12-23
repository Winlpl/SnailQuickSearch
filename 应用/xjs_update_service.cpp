#include "xjs_update_service.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

namespace xjs {

namespace {
/* 检查更新直接读官网统一配置 downloads.json(与下载页同源, 发布接口写回), 不再走独立 update.json */
const char* const kUpdateUrl = "https://www.xunjieso.com/api/downloads.json";
const char* const kUpdateHome = "https://www.xunjieso.com/";
/* 平台[].标识 对照: 与官网 downloads.json 的 平台[].标识 一致 */
#if defined(Q_OS_WIN)
const char* const kPlatformId = "windows";
#elif defined(Q_OS_MACOS)
const char* const kPlatformId = "macos";
#elif defined(Q_OS_LINUX)
const char* const kPlatformId = "linux";
#else
const char* const kPlatformId = "";
#endif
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
        /* 统一配置 downloads.json: 平台[] 里按标识找本平台条目, 取它的 版本/更新说明/更新日志
           (三端版本号 = 各自编译时刻, 可能不同步发版); 该平台条目缺失时回落顶层字段。 */
        QJsonObject mine;
        const QJsonArray plats = o.value(QStringLiteral("平台")).toArray();
        for (const QJsonValue& v : plats) {
            const QJsonObject p = v.toObject();
            if (p.value(QStringLiteral("标识")).toString() == QString::fromLatin1(kPlatformId)) {
                mine = p;
                break;
            }
        }
        QString latest = mine.value(QStringLiteral("版本")).toString().trimmed();
        if (latest.isEmpty()) latest = o.value(QStringLiteral("最新版本")).toString().trimmed();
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
        QString url = o.value(QStringLiteral("下载页地址")).toString().trimmed();
        if (!url.startsWith(QString::fromLatin1(kUpdateHome)))
            url = QString::fromLatin1(kUpdateHome);   /* 缺失/越界 = 官网兜底 */
        QString notes = mine.value(QStringLiteral("更新说明")).toString().trimmed();
        if (notes.isEmpty()) notes = o.value(QStringLiteral("更新说明")).toString().trimmed();
        /* 更新日志[]：官网后台「版本发布」录入的改动条目，接在更新说明后面逐条列出。
           确认卡没有滚动条、按行数长高（每行约 33 个汉字），所以最多列 6 条、单条截到 60 字；
           完整日志在官网 /changelog，弹窗按钮就是去下载页。平台条目/配置没有该字段时这里什么都不加。 */
        QJsonArray log = mine.value(QStringLiteral("更新日志")).toArray();
        if (log.isEmpty()) log = o.value(QStringLiteral("更新日志")).toArray();
        int shown = 0;
        for (const QJsonValue& v : log) {
            if (shown >= 6) break;
            QString line = v.toString().trimmed();
            if (line.isEmpty()) continue;
            if (line.size() > 60) line = line.left(60) + QStringLiteral("…");
            notes += (notes.isEmpty() ? QStringLiteral("• ") : QStringLiteral("\n• ")) + line;
            ++shown;
        }
        emit updateAvailable(latest, notes, url);
    });
    return true;
}

} // namespace xjs
