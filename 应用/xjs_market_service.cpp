#include "xjs_market_service.h"

#include "xjs_plugin_signature.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QSharedPointer>
#include <QStringList>
#include <QUrl>
#include <QUrlQuery>

namespace xjs {
namespace {

constexpr qint64 kMaxPluginPackageBytes = 64ll * 1024 * 1024;

QString BaseUrl() {
    QString base = qEnvironmentVariable("XJS_MARKET_BASE").trimmed();
    if (base.isEmpty()) base = QStringLiteral("https://www.xunjieso.com");
    while (base.endsWith(QLatin1Char('/'))) base.chop(1);
    return base;
}

QString PlatformIdText() {
#if defined(Q_OS_WIN)
    return QStringLiteral("windows");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("macos");
#elif defined(Q_OS_LINUX)
    return QStringLiteral("linux");
#else
    return QString();
#endif
}

bool SafeMarketId(const QString& id) {
    if (id.isEmpty() || id.size() > 64 || id.startsWith(QLatin1Char('.'))) return false;
    if (id.contains(QStringLiteral(".."))) return false;
    for (const QChar c : id) {
        const ushort u = c.unicode();
        const bool ok = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
                        (u >= '0' && u <= '9') || u == '.' || u == '_' || u == '-';
        if (!ok) return false;
    }
    return true;
}

// "SHA256 ABC..." → 64 位大写十六进制；缺失/格式不对返回空。
QString ParseSha256(const QString& raw) {
    QString s = raw.trimmed();
    if (s.startsWith(QStringLiteral("SHA256"), Qt::CaseInsensitive)) {
        s = s.mid(6).trimmed();
        if (s.startsWith(QLatin1Char(':')) || s.startsWith(QLatin1Char('='))) s = s.mid(1).trimmed();
    }
    if (s.size() != 64) return QString();
    for (const QChar c : s) {
        const ushort u = c.toUpper().unicode();
        const bool hex = (u >= '0' && u <= '9') || (u >= 'A' && u <= 'F');
        if (!hex) return QString();
    }
    return s.toUpper();
}

QString SafeMediaUrl(const QString& base, const QString& raw) {
    const QString s = raw.trimmed();
    if (s.isEmpty()) return QString();
    if (s.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive) ||
        s.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive))
        return s;
    if (s.startsWith(QLatin1Char('/')) && !s.startsWith(QStringLiteral("//")))
        return base + s;
    return QString();
}

// 详情里的 Markdown 配图地址与「截图」同一口径：/uploads/... 按当前商城基地址补全，
// 这样默认线上地址与 XJS_MARKET_BASE 本地联调都能直接加载。
QString ResolveDetailMedia(const QString& base, const QString& detail) {
    if (!detail.contains(QStringLiteral("!["))) return detail;
    static const QRegularExpression re(
        QStringLiteral("!\\[([^\\]\\r\\n]*)\\]\\(([^\\)\\s]+)\\)"));
    QString out;
    int last = 0;
    auto it = re.globalMatch(detail);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        out += detail.mid(last, m.capturedStart() - last);
        const QString raw = m.captured(2);
        const QString resolved = SafeMediaUrl(base, raw);
        out += QStringLiteral("![") + m.captured(1) + QStringLiteral("](") +
               (resolved.isEmpty() ? raw : resolved) + QLatin1Char(')');
        last = m.capturedEnd();
    }
    out += detail.mid(last);
    return out;
}

struct DownloadState {
    QFile* file = nullptr;
    QCryptographicHash* hash = nullptr;
    qint64 total = 0;
    bool ioFail = false;
    bool tooBig = false;
};

} // namespace

PluginMarketService& PluginMarketService::Instance() {
    static PluginMarketService inst;
    return inst;
}

PluginMarketService::PluginMarketService(QObject* parent) : QObject(parent) {}

QString PluginMarketService::PlatformId() const { return PlatformIdText(); }

void PluginMarketService::SetInstaller(Installer installer) {
    m_installer = std::move(installer);
}

void PluginMarketService::RefreshCatalog() {
    if (m_status == QLatin1String("loading")) return;
    const QString platform = PlatformId();
    if (platform.isEmpty()) {
        m_status = QStringLiteral("error");
        m_error = QStringLiteral("当前系统没有对应的插件平台标识");
        emit catalogChanged();
        return;
    }
    m_status = QStringLiteral("loading");
    m_error.clear();
    emit catalogChanged();

    const QString base = BaseUrl();
    QUrl url(base + QStringLiteral("/api/plugins"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("platform"), platform);
    const QString ver = QCoreApplication::applicationVersion().trimmed();
    if (!ver.isEmpty()) q.addQueryItem(QStringLiteral("version"), ver);
    url.setQuery(q);

    auto* nam = new QNetworkAccessManager(this);
    QNetworkRequest req(url);
    req.setTransferTimeout(8000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("SnailQuickSearch/") + ver);
    auto* reply = nam->get(req);

    connect(reply, &QNetworkReply::finished, this, [this, reply, nam, base, platform]() {
        const QNetworkReply::NetworkError ne = reply->error();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        const QString neText = reply->errorString();
        reply->deleteLater();
        nam->deleteLater();

        auto fail = [&](const QString& msg) {
            m_status = QStringLiteral("error");
            m_error = msg;
            emit catalogChanged();
        };
        if (ne != QNetworkReply::NoError || status != 200) {
            QString msg;
            if (status != 0 && status != 200) msg = QStringLiteral("HTTP %1").arg(status);
            if (!neText.isEmpty()) msg += (msg.isEmpty() ? QString() : QStringLiteral(" · ")) + neText;
            fail(QStringLiteral("插件商城请求失败: ") + (msg.isEmpty() ? QStringLiteral("未知错误") : msg));
            return;
        }

        QJsonParseError pe{};
        const QJsonDocument doc = QJsonDocument::fromJson(body, &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            fail(QStringLiteral("插件商城返回的不是有效 JSON"));
            return;
        }
        const QJsonObject o = doc.object();
        if (!o.value(QStringLiteral("ok")).toBool(false)) {
            const QString serverErr = o.value(QStringLiteral("error")).toString().trimmed();
            fail(QStringLiteral("插件商城拒绝请求") +
                 (serverErr.isEmpty() ? QString() : QStringLiteral(": ") + serverErr));
            return;
        }

        QVector<MarketPlugin> list;
        QSet<QString> seen;
        const QJsonArray arr = o.value(QStringLiteral("插件")).toArray();
        for (const QJsonValue& v : arr) {
            if (!v.isObject()) continue;
            const QJsonObject it = v.toObject();
            MarketPlugin p;
            p.id = it.value(QStringLiteral("标识")).toString().trimmed();
            if (!SafeMarketId(p.id) || seen.contains(p.id)) continue;
            p.name = it.value(QStringLiteral("名称")).toString().trimmed();
            if (p.name.isEmpty()) p.name = p.id;
            p.version = it.value(QStringLiteral("版本")).toString().trimmed();
            p.author = it.value(QStringLiteral("作者")).toString().trimmed();
            p.category = it.value(QStringLiteral("分类")).toString().trimmed();
            p.desc = it.value(QStringLiteral("简介")).toString().trimmed();
            p.detail = ResolveDetailMedia(base, it.value(QStringLiteral("详情")).toString().trimmed());
            const QJsonValue shotsValue = it.value(QStringLiteral("截图"));
            if (shotsValue.isArray()) {
                for (const QJsonValue& sv : shotsValue.toArray()) {
                    const QString url = SafeMediaUrl(base, sv.toString());
                    if (!url.isEmpty() && !p.shots.contains(url)) p.shots.append(url);
                }
            } else if (shotsValue.isString()) {
                const QString url = SafeMediaUrl(base, shotsValue.toString());
                if (!url.isEmpty()) p.shots.append(url);
            }
            p.videoUrl = SafeMediaUrl(base, it.value(QStringLiteral("视频")).toString());
            p.videoCover = SafeMediaUrl(base, it.value(QStringLiteral("视频封面")).toString());
            p.minHost = it.value(QStringLiteral("最低版本")).toString().trimmed();
            p.platform = it.value(QStringLiteral("平台")).toString().trimmed();
            if (p.platform.isEmpty()) p.platform = platform;
            p.sizeText = it.value(QStringLiteral("包大小")).toString().trimmed();
            p.sha256 = ParseSha256(it.value(QStringLiteral("校验")).toString());
            p.official = !p.sha256.isEmpty() &&
                         VerifyOfficialPackage(p.id, p.version, p.platform, p.sha256,
                                               it.value(QStringLiteral("签名")).toString());
            const QString relPath = it.value(QStringLiteral("下载路径")).toString().trimmed();
            p.downloadUrl = it.value(QStringLiteral("下载地址")).toString().trimmed();
            const bool localOverride = !qEnvironmentVariable("XJS_MARKET_BASE").trimmed().isEmpty();
            if (localOverride && relPath.startsWith(QLatin1Char('/'))) {
                p.downloadUrl = base + relPath;   // 本机联调：下载地址也跟随覆盖后的站点
            } else if (p.downloadUrl.isEmpty() && relPath.startsWith(QLatin1Char('/'))) {
                p.downloadUrl = base + relPath;
            }
            if (!p.downloadUrl.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive) &&
                !p.downloadUrl.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)) {
                continue;
            }
            seen.insert(p.id);
            list.push_back(p);
        }
        m_catalog = list;
        m_status = QStringLiteral("ready");
        m_error.clear();
        emit catalogChanged();
    });
}

bool PluginMarketService::Install(const QString& id, QString* err) {
    return StartInstall(id, false, err);
}

bool PluginMarketService::Update(const QString& id, QString* err) {
    return StartInstall(id, true, err);
}

bool PluginMarketService::StartInstall(const QString& id, bool replace, QString* err) {
    QString dummy;
    if (!err) err = &dummy;
    err->clear();
    if (!m_installingId.isEmpty()) {
        *err = QStringLiteral("正在处理“%1”，请等待完成").arg(m_installingId);
        return false;
    }
    MarketPlugin item;
    bool found = false;
    for (const MarketPlugin& p : m_catalog) {
        if (p.id == id) { item = p; found = true; break; }
    }
    if (!found) {
        *err = QStringLiteral("插件商城列表中没有该插件");
        return false;
    }
    if (item.sha256.isEmpty()) {
        *err = QStringLiteral("商城记录缺少有效的 SHA256 校验值，已拒绝%1")
                   .arg(replace ? QStringLiteral("更新") : QStringLiteral("安装"));
        return false;
    }

    const QString tmpPath = QDir(QDir::tempPath())
        .filePath(QStringLiteral("xjs-market-%1-%2.zip")
                      .arg(QCoreApplication::applicationPid()).arg(item.id));
    if (QFileInfo::exists(tmpPath) && !QFile::remove(tmpPath)) {
        *err = QStringLiteral("无法清理旧的下载临时文件");
        return false;
    }
    auto file = new QFile(tmpPath);
    if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        const QString why = file->errorString();
        delete file;
        *err = QStringLiteral("无法创建下载临时文件: %1").arg(why);
        return false;
    }

    m_installingId = item.id;
    m_installingSha = item.sha256;
    m_installingTmp = tmpPath;
    m_installingPhase = QStringLiteral("download");
    m_installingReplace = replace;
    m_installingPercent = -1;
    m_installingDone = 0;
    m_installingTotal = 0;
    m_lastProgressEmitMs = 0;
    emit catalogChanged();

    auto* nam = new QNetworkAccessManager(this);
    QNetworkRequest req(QUrl(item.downloadUrl));
    req.setTransferTimeout(60000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("SnailQuickSearch/") + QCoreApplication::applicationVersion().trimmed());
    auto* reply = nam->get(req);

    auto st = QSharedPointer<DownloadState>::create();
    st->file = file;
    st->hash = new QCryptographicHash(QCryptographicHash::Sha256);

    connect(reply, &QNetworkReply::downloadProgress, this,
            [this, id = item.id](qint64 received, qint64 total) {
        if (m_installingId != id) return;
        if (total > 0) {
            const int pct = int(qBound<qint64>(qint64(0), received * 100 / total, qint64(100)));
            SetInstallProgress(id, QStringLiteral("download"), pct, received, total);
        } else {
            SetInstallProgress(id, QStringLiteral("download"), -1, received, 0);
        }
    });

    connect(reply, &QNetworkReply::readyRead, this, [reply, st]() {
        if (st->ioFail || st->tooBig) return;
        const QByteArray chunk = reply->readAll();
        if (chunk.isEmpty()) return;
        st->total += chunk.size();
        if (st->total > kMaxPluginPackageBytes) {
            st->tooBig = true;
            reply->abort();
            return;
        }
        if (st->file->write(chunk) != chunk.size()) {
            st->ioFail = true;
            reply->abort();
            return;
        }
        st->hash->addData(chunk);
    });

    connect(reply, &QNetworkReply::finished, this,
            [this, reply, nam, st, item, tmpPath, replace]() {
        if (!st->ioFail && !st->tooBig) {
            const QByteArray rest = reply->readAll();
            if (!rest.isEmpty()) {
                st->total += rest.size();
                if (st->total > kMaxPluginPackageBytes) {
                    st->tooBig = true;
                } else if (st->file->write(rest) != rest.size()) {
                    st->ioFail = true;
                } else {
                    st->hash->addData(rest);
                }
            }
        }
        st->file->close();
        const QNetworkReply::NetworkError ne = reply->error();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString neText = reply->errorString();
        delete st->file;
        st->file = nullptr;
        const QString gotSha = QString::fromLatin1(st->hash->result().toHex()).toUpper();
        delete st->hash;
        st->hash = nullptr;
        reply->deleteLater();
        nam->deleteLater();

        QString failMsg;
        if (st->tooBig) failMsg = QStringLiteral("插件包超过 64MB 上限");
        else if (st->ioFail) failMsg = QStringLiteral("写入下载临时文件失败");
        else if (ne != QNetworkReply::NoError || status != 200) {
            QString msg;
            if (status != 0 && status != 200) msg = QStringLiteral("HTTP %1").arg(status);
            if (!neText.isEmpty()) msg += (msg.isEmpty() ? QString() : QStringLiteral(" · ")) + neText;
            failMsg = QStringLiteral("下载插件包失败: ") +
                      (msg.isEmpty() ? QStringLiteral("未知错误") : msg);
        } else if (st->total == 0) {
            failMsg = QStringLiteral("下载的插件包为空");
        } else if (gotSha != m_installingSha) {
            failMsg = QStringLiteral("SHA256 校验失败（下载文件与商城记录不一致）");
        }

        if (failMsg.isEmpty()) {
            if (!m_installer) {
                failMsg = QStringLiteral("本地插件安装端口未就绪");
            } else {
                SetInstallProgress(item.id, QStringLiteral("verify"), -1, st->total, st->total, true);
                QString ierr;
                InstallProgressFn onProgress =
                    [this, id = item.id](int percent, qint64 done, qint64 total) {
                        SetInstallProgress(id, QStringLiteral("extract"), percent, done, total,
                                           percent >= 100);
                    };
                InstallDoneFn onDone =
                    [this, id = item.id, tmpPath](bool ok, const QString& doneErr) {
                        const QString em = ok ? QString()
                                              : (doneErr.isEmpty() ? QStringLiteral("插件安装失败")
                                                                   : doneErr);
                        EndInstall(id, ok, em, tmpPath);
                    };
                if (!m_installer(item.id, tmpPath, replace, onProgress, onDone, &ierr)) {
                    failMsg = ierr.isEmpty() ? QStringLiteral("插件安装失败") : ierr;
                } else {
                    return;   /* 安装已异步启动；完成时由 onDone → EndInstall 收尾 */
                }
            }
        }
        EndInstall(item.id, failMsg.isEmpty(), failMsg, tmpPath);
    });
    return true;
}

void PluginMarketService::SetInstallProgress(const QString& id, const QString& phase, int percent,
                                             qint64 done, qint64 total, bool force) {
    if (m_installingId != id) return;
    const int p = percent < 0 ? -1 : qBound(0, percent, 100);
    const bool phaseChanged = (m_installingPhase != phase);
    const bool changed = phaseChanged || m_installingPercent != p || m_installingDone != done ||
                         m_installingTotal != total;
    if (!changed && !force) return;
    m_installingPhase = phase;
    m_installingPercent = p;
    m_installingDone = done;
    m_installingTotal = total;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!force && !phaseChanged && now - m_lastProgressEmitMs < 100) return;
    m_lastProgressEmitMs = now;
    emit installProgress(id, phase, p, done, total);
}

void PluginMarketService::EndInstall(const QString& id, bool ok, const QString& error,
                                     const QString& tmpPath) {
    m_installingId.clear();
    m_installingSha.clear();
    m_installingTmp.clear();
    m_installingPhase.clear();
    m_installingReplace = false;
    m_installingPercent = 0;
    m_installingDone = 0;
    m_installingTotal = 0;
    m_lastProgressEmitMs = 0;
    if (!tmpPath.isEmpty()) QFile::remove(tmpPath);
    emit installFinished(id, ok, error);
    emit catalogChanged();
}

} // namespace xjs