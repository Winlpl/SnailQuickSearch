/*
 * ai_http.cpp — Qt Network 实现的跨平台 HTTP 客户端
 */
#include "ai_http.h"

#include <QByteArray>
#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkProxyFactory>
#include <QNetworkProxyQuery>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace {

QUrl MakeUrl(const std::string& u8) {
    QUrl u = QUrl::fromEncoded(QByteArray::fromStdString(u8));
    if (!u.isValid() || u.scheme().isEmpty())
        u = QUrl(QString::fromUtf8(u8.c_str(), (int)u8.size()));
    return u;
}

QNetworkProxy SystemProxyFor(const QUrl& url) {
    const QList<QNetworkProxy> list =
        QNetworkProxyFactory::systemProxyForQuery(QNetworkProxyQuery(url));
    for (const QNetworkProxy& p : list) {
        if (p.type() != QNetworkProxy::NoProxy && p.type() != QNetworkProxy::DefaultProxy)
            return p;
    }
    return QNetworkProxy(QNetworkProxy::NoProxy);
}

void ApplyRequest(const AiHttpRequestSpec& spec, const QUrl& url, QNetworkRequest* req) {
    req->setUrl(url);
    req->setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                      spec.allowRedirect ? QNetworkRequest::NoLessSafeRedirectPolicy
                                         : QNetworkRequest::ManualRedirectPolicy);
    req->setMaximumRedirectsAllowed(10);
    for (const auto& kv : spec.headers) {
        req->setRawHeader(QByteArray(kv.first.data(), (int)kv.first.size()),
                          QByteArray(kv.second.data(), (int)kv.second.size()));
    }
}

void AppendCapped(std::string* dst, const QByteArray& chunk, size_t cap, bool* truncated) {
    if (chunk.isEmpty()) return;
    if (dst->size() >= cap) {
        *truncated = true;
        return;
    }
    const size_t room = cap - dst->size();
    const size_t take = chunk.size() > (qsizetype)room ? room : (size_t)chunk.size();
    dst->append(chunk.constData(), take);
    if ((size_t)chunk.size() > take) *truncated = true;
}

AiHttpResponse PerformOnce(const AiHttpRequestSpec& spec, const QNetworkProxy& proxy,
                           const std::function<bool()>& cancelled) {
    AiHttpResponse out;
    const QUrl url = MakeUrl(spec.url);
    if (!url.isValid() || url.scheme().isEmpty()) {
        out.error = "invalid url";
        return out;
    }
    QNetworkAccessManager nam;
    nam.setProxy(proxy);
    QNetworkRequest req;
    ApplyRequest(spec, url, &req);
    QNetworkReply* reply = nullptr;
    if (spec.method == "POST")
        reply = nam.post(req, QByteArray(spec.body.data(), (int)spec.body.size()));
    else
        reply = nam.get(req);
    if (!reply) {
        out.error = "request create failed";
        return out;
    }

    QEventLoop loop;
    QTimer cancelTimer, connectTimer, activityTimer;
    cancelTimer.setInterval(50);
    connectTimer.setSingleShot(true);
    activityTimer.setSingleShot(true);
    bool cancelledFlag = false, timedOut = false, headersSeen = false;
    bool truncated = false;
    QByteArray body;
    const size_t cap = spec.maxBodyBytes;

    QObject::connect(&cancelTimer, &QTimer::timeout, &loop, [&]() {
        if (cancelled && cancelled()) {
            cancelledFlag = true;
            reply->abort();
        }
    });
    QObject::connect(&connectTimer, &QTimer::timeout, &loop, [&]() {
        if (!headersSeen) {
            timedOut = true;
            reply->abort();
        }
    });
    QObject::connect(&activityTimer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
    });
    auto onActivity = [&]() {
        if (!headersSeen) {
            headersSeen = true;
            connectTimer.stop();
        }
        if (spec.timeoutMs > 0) activityTimer.start(spec.timeoutMs);
    };
    QObject::connect(reply, &QNetworkReply::metaDataChanged, &loop, onActivity);
    QObject::connect(reply, &QNetworkReply::uploadProgress, &loop, [&](qint64, qint64) {
        if (!headersSeen && spec.connectTimeoutMs > 0) connectTimer.start(spec.connectTimeoutMs);
    });
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        onActivity();
        const QByteArray chunk = reply->readAll();
        if (body.size() < (int)cap) {
            const int room = (int)cap - body.size();
            const int take = chunk.size() > room ? room : chunk.size();
            body.append(chunk.constData(), take);
            if (chunk.size() > take) truncated = true;
        } else if (!chunk.isEmpty()) {
            truncated = true;
        }
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    if (spec.connectTimeoutMs > 0) connectTimer.start(spec.connectTimeoutMs);
    cancelTimer.start();
    loop.exec();

    cancelTimer.stop();
    connectTimer.stop();
    activityTimer.stop();

    const QVariant stv = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    const int st = stv.isValid() ? stv.toInt() : 0;
    if (st > 0) {
        out.gotResponse = true;
        out.status = (unsigned long)st;
    }
    if (!headersSeen && st > 0) headersSeen = true;
    const QByteArray rest = reply->readAll();
    if (!rest.isEmpty() && body.size() < (int)cap) {
        const int room = (int)cap - body.size();
        const int take = rest.size() > room ? room : rest.size();
        body.append(rest.constData(), take);
        if (rest.size() > take) truncated = true;
    }
    out.body.assign(body.constData(), (size_t)body.size());
    out.truncated = truncated;
    out.location = reply->rawHeader("Location").toStdString();
    out.retryAfter = reply->rawHeader("Retry-After").toStdString();
    if (cancelledFlag) {
        out.cancelled = true;
        out.error = "cancelled";
    } else if (timedOut) {
        out.error = headersSeen ? "receive timeout" : "connect timeout";
    } else if (st == 0 && reply->error() != QNetworkReply::NoError) {
        const QByteArray es = reply->errorString().toUtf8();
        out.error.assign(es.constData(), (size_t)es.size());
    }
    reply->deleteLater();
    return out;
}

AiHttpStreamResult StreamOnce(const AiHttpRequestSpec& spec, const QNetworkProxy& proxy,
                              const std::function<bool()>& cancelled, const AiHttpDataFn& onData) {
    AiHttpStreamResult out;
    const QUrl url = MakeUrl(spec.url);
    if (!url.isValid() || url.scheme().isEmpty()) {
        out.error = "invalid url";
        return out;
    }
    QNetworkAccessManager nam;
    nam.setProxy(proxy);
    QNetworkRequest req;
    ApplyRequest(spec, url, &req);
    QNetworkReply* reply = nam.post(req, QByteArray(spec.body.data(), (int)spec.body.size()));
    if (!reply) {
        out.error = "request create failed";
        return out;
    }

    QEventLoop loop;
    QTimer cancelTimer, connectTimer, activityTimer;
    cancelTimer.setInterval(50);
    connectTimer.setSingleShot(true);
    activityTimer.setSingleShot(true);
    bool cancelledFlag = false, timedOut = false, headersSeen = false;
    bool truncated = false;
    std::string errBodyStr;
    const size_t cap = spec.maxBodyBytes;
    int cbStop = 0;
    auto finishAbort = [&]() {
        reply->disconnect();
        reply->abort();
        loop.quit();
    };

    QObject::connect(&cancelTimer, &QTimer::timeout, &loop, [&]() {
        if (cancelled && cancelled()) {
            cancelledFlag = true;
            finishAbort();
        }
    });
    QObject::connect(&connectTimer, &QTimer::timeout, &loop, [&]() {
        if (!headersSeen) {
            timedOut = true;
            finishAbort();
        }
    });
    QObject::connect(&activityTimer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        finishAbort();
    });
    auto onActivity = [&]() {
        if (!headersSeen) {
            headersSeen = true;
            connectTimer.stop();
        }
        if (spec.timeoutMs > 0) activityTimer.start(spec.timeoutMs);
    };
    QObject::connect(reply, &QNetworkReply::metaDataChanged, &loop, onActivity);
    QObject::connect(reply, &QNetworkReply::uploadProgress, &loop, [&](qint64, qint64) {
        if (!headersSeen && spec.connectTimeoutMs > 0) connectTimer.start(spec.connectTimeoutMs);
    });
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        onActivity();
        const QVariant stv = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
        const int st = stv.isValid() ? stv.toInt() : 0;
        const QByteArray chunk = reply->readAll();
        if (st == 200) {
            if (cbStop || cancelledFlag || chunk.isEmpty()) return;
            const int r = onData ? onData(chunk.constData(), (size_t)chunk.size()) : 0;
            if (r != 0) {
                cbStop = r;
                finishAbort();
            }
        } else if (st > 0) {
            AppendCapped(&errBodyStr, chunk, cap, &truncated);
        }
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    if (spec.connectTimeoutMs > 0) connectTimer.start(spec.connectTimeoutMs);
    cancelTimer.start();
    loop.exec();

    cancelTimer.stop();
    connectTimer.stop();
    activityTimer.stop();

    const QVariant stv = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    const int st = stv.isValid() ? stv.toInt() : 0;
    if (st > 0) {
        out.gotResponse = true;
        out.status = (unsigned long)st;
    }
    out.location = reply->rawHeader("Location").toStdString();
    out.retryAfter = reply->rawHeader("Retry-After").toStdString();
    if (cbStop == 0 && !cancelledFlag && !timedOut) {
        const QByteArray rest = reply->readAll();
        if (st == 200) {
            if (!rest.isEmpty() && onData) {
                const int r = onData(rest.constData(), (size_t)rest.size());
                if (r != 0) cbStop = r;
            }
        } else if (st > 0) {
            AppendCapped(&errBodyStr, rest, cap, &truncated);
        }
    }
    out.callbackStop = cbStop;
    out.body = errBodyStr;
    out.truncated = truncated;
    if (cancelledFlag) {
        out.cancelled = true;
        out.error = "cancelled";
    } else if (timedOut) {
        out.error = headersSeen ? "receive timeout" : "connect timeout";
    } else if (st == 200) {
        if (cbStop == 1) out.finishedOk = true;
        else if (cbStop == 2) out.finishedOk = false;
        else if (reply->error() == QNetworkReply::NoError) out.finishedOk = true;
        else {
            const QByteArray es = reply->errorString().toUtf8();
            out.error.assign(es.constData(), (size_t)es.size());
        }
    } else if (st == 0 && reply->error() != QNetworkReply::NoError) {
        const QByteArray es = reply->errorString().toUtf8();
        out.error.assign(es.constData(), (size_t)es.size());
    } else if (st != 0) {
        /* 非 200 且已拿到响应头/体 = 正常 HTTP 错误响应 */
        out.error.clear();
    }
    reply->deleteLater();
    return out;
}

}  // namespace

bool AiHttpPerform(const AiHttpRequestSpec& spec, AiHttpResponse* resp,
                   const std::function<bool()>& cancelled) {
    if (!resp) return false;
    *resp = AiHttpResponse();
    const QUrl url = MakeUrl(spec.url);
    if (!url.isValid() || url.scheme().isEmpty()) {
        resp->error = "invalid url";
        return false;
    }
    std::vector<QNetworkProxy> tries;
    if (spec.trySystemProxy) {
        const QNetworkProxy sp = SystemProxyFor(url);
        if (sp.type() != QNetworkProxy::NoProxy) tries.push_back(sp);
    }
    tries.push_back(QNetworkProxy(QNetworkProxy::NoProxy));
    AiHttpResponse last;
    for (const QNetworkProxy& p : tries) {
        AiHttpResponse r = PerformOnce(spec, p, cancelled);
        last = r;
        if (r.cancelled || r.gotResponse) {
            *resp = r;
            return r.gotResponse && !r.cancelled;
        }
    }
    *resp = last;
    return false;
}

AiHttpStreamResult AiHttpPostStream(const AiHttpRequestSpec& spec,
                                    const std::function<bool()>& cancelled,
                                    const AiHttpDataFn& onData) {
    const QUrl url = MakeUrl(spec.url);
    AiHttpStreamResult last;
    if (!url.isValid() || url.scheme().isEmpty()) {
        last.error = "invalid url";
        return last;
    }
    std::vector<QNetworkProxy> tries;
    if (spec.trySystemProxy) {
        const QNetworkProxy sp = SystemProxyFor(url);
        if (sp.type() != QNetworkProxy::NoProxy) tries.push_back(sp);
    }
    tries.push_back(QNetworkProxy(QNetworkProxy::NoProxy));
    for (const QNetworkProxy& p : tries) {
        AiHttpStreamResult r = StreamOnce(spec, p, cancelled, onData);
        last = r;
        if (r.cancelled || r.gotResponse) return r;
    }
    return last;
}