#include "xjs_media_preview.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QProcess>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QXmlStreamReader>

#if defined(Q_OS_WIN)
#include <windows.h>
#include <objbase.h>
#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>
#include <shobjidl.h>
#endif

namespace xjs {
namespace {

QImage LoadPng(const QString& path) {
    QImageReader reader(path);
    return reader.read();
}

#if defined(Q_OS_LINUX)
QString FindTool(const QString& name, const QString& fallback) {
    QString exe = QStandardPaths::findExecutable(name);
    if (exe.isEmpty() && QFileInfo::exists(fallback)) exe = fallback;
    return exe;
}

QImage RenderWithFfmpeg(const QString& path, int maxPx) {
    QString exe = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (exe.isEmpty() && QFileInfo::exists(QStringLiteral("/usr/bin/ffmpeg")))
        exe = QStringLiteral("/usr/bin/ffmpeg");
    if (exe.isEmpty()) return {};

    QTemporaryDir tmp;
    if (!tmp.isValid()) return {};
    const QString out = tmp.filePath(QStringLiteral("frame.png"));
    /* 边长同时收敛、只缩不放：小视频保持原尺寸，4K/竖屏不会生成超大位图。 */
    const QString filter = QStringLiteral(
        "scale='min(%1,iw)':'min(%1,ih)':force_original_aspect_ratio=decrease")
                               .arg(maxPx > 0 ? maxPx : 1600);

    auto run = [&](const QString& seek) {
        QProcess p;
        p.setProcessChannelMode(QProcess::SeparateChannels);
        p.setStandardOutputFile(QProcess::nullDevice());
        p.setStandardErrorFile(QProcess::nullDevice());
        p.start(exe, {QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"),
                      QStringLiteral("error"), QStringLiteral("-ss"), seek,
                      QStringLiteral("-i"), path, QStringLiteral("-an"),
                      QStringLiteral("-sn"), QStringLiteral("-frames:v"), QStringLiteral("1"),
                      QStringLiteral("-vf"), filter, QStringLiteral("-y"), out});
        if (!p.waitForStarted(2000)) return false;
        if (!p.waitForFinished(12000)) {
            p.kill();
            p.waitForFinished(1000);
            return false;
        }
        return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0 &&
               QFileInfo(out).size() > 0;
    };

    /* 半秒处通常已过黑场/片头；短片段则从头再取一次。 */
    if (!run(QStringLiteral("0.3")) && !run(QStringLiteral("0"))) return {};
    return LoadPng(out);
}
#endif

#if defined(Q_OS_LINUX)
QString JsonTagText(const QJsonValue& v) {
    if (v.isString()) return v.toString().trimmed();
    if (v.isArray()) {
        QStringList parts;
        for (const QJsonValue& e : v.toArray()) {
            const QString s = e.toString().trimmed();
            if (!s.isEmpty()) parts << s;
        }
        return parts.join(QStringLiteral(", "));
    }
    return {};
}

AudioInfo ReadWithFfprobe(const QString& path, int maxPx) {
    AudioInfo info;

    /* 标签/时长：ffprobe JSON；stdout 必须读走，否则大标签会把子进程堵死。 */
    const QString probe = FindTool(QStringLiteral("ffprobe"), QStringLiteral("/usr/bin/ffprobe"));
    if (!probe.isEmpty()) {
        QProcess p;
        p.setProcessChannelMode(QProcess::SeparateChannels);
        p.setStandardErrorFile(QProcess::nullDevice());
        p.start(probe, {QStringLiteral("-v"), QStringLiteral("error"),
                        QStringLiteral("-show_entries"), QStringLiteral("format=duration:format_tags"),
                        QStringLiteral("-of"), QStringLiteral("json"), path});
        if (p.waitForStarted(2000) && p.waitForFinished(6000) &&
            p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
            const QJsonDocument doc = QJsonDocument::fromJson(p.readAllStandardOutput());
            if (doc.isObject()) {
                const QJsonObject format = doc.object().value(QStringLiteral("format")).toObject();
                const QJsonObject tags = format.value(QStringLiteral("tags")).toObject();
                for (auto it = tags.begin(); it != tags.end(); ++it) {
                    const QString key = it.key().toLower();
                    if (key == QLatin1String("title"))
                        info.title = JsonTagText(it.value());
                    else if (key == QLatin1String("artist"))
                        info.artist = JsonTagText(it.value());
                    else if (key == QLatin1String("album"))
                        info.album = JsonTagText(it.value());
                }
                const QJsonValue dur = format.value(QStringLiteral("duration"));
                info.durationSec = dur.isString() ? dur.toString().toDouble()
                                                  : dur.toDouble(-1.0);
                if (info.durationSec <= 0) info.durationSec = -1.0;
            }
        }
    }

    /* 封面：音频文件里的 attached picture 在 ffmpeg 里是视频流 0:v:0。 */
    const QString ffmpeg = FindTool(QStringLiteral("ffmpeg"), QStringLiteral("/usr/bin/ffmpeg"));
    if (!ffmpeg.isEmpty()) {
        QTemporaryDir tmp;
        if (tmp.isValid()) {
            const QString out = tmp.filePath(QStringLiteral("cover.png"));
            const QString filter = QStringLiteral(
                "scale='min(%1,iw)':'min(%1,ih)':force_original_aspect_ratio=decrease")
                                       .arg(maxPx > 0 ? maxPx : 1600);
            QProcess p;
            p.setProcessChannelMode(QProcess::SeparateChannels);
            p.setStandardOutputFile(QProcess::nullDevice());
            p.setStandardErrorFile(QProcess::nullDevice());
            p.start(ffmpeg, {QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"),
                             QStringLiteral("error"), QStringLiteral("-i"), path,
                             QStringLiteral("-map"), QStringLiteral("0:v:0"),
                             QStringLiteral("-frames:v"), QStringLiteral("1"),
                             QStringLiteral("-vf"), filter, QStringLiteral("-an"),
                             QStringLiteral("-sn"), QStringLiteral("-y"), out});
            if (p.waitForStarted(2000) && p.waitForFinished(10000) &&
                p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0 &&
                QFileInfo(out).size() > 0)
                info.cover = LoadPng(out);
        }
    }
    return info;
}
#endif

#if defined(Q_OS_MACOS)
QImage RenderWithQuickLook(const QString& path, int maxPx) {
    const QString exe = QStringLiteral("/usr/bin/qlmanage");
    if (!QFileInfo::exists(exe)) return {};

    QTemporaryDir tmp;
    if (!tmp.isValid()) return {};
    QProcess p;
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start(exe, {QStringLiteral("-t"), QStringLiteral("-s"),
                  QString::number(maxPx > 0 ? maxPx : 1600),
                  QStringLiteral("-o"), tmp.path(), path});
    if (!p.waitForStarted(2000)) return {};
    if (!p.waitForFinished(12000)) {
        p.kill();
        p.waitForFinished(1000);
        return {};
    }
    /* qlmanage 的退出码不可靠；按产物判断。 */
    const QStringList pngs = QDir(tmp.path()).entryList({QStringLiteral("*.png")},
                                                        QDir::Files, QDir::Name);
    return pngs.isEmpty() ? QImage() : LoadPng(tmp.filePath(pngs.first()));
}

AudioInfo ReadWithSpotlight(const QString& path, int maxPx) {
    AudioInfo info;
    const QString mdls = QStringLiteral("/usr/bin/mdls");
    if (QFileInfo::exists(mdls)) {
        QProcess p;
        p.setProcessChannelMode(QProcess::SeparateChannels);
        p.setStandardErrorFile(QProcess::nullDevice());
        p.start(mdls, {QStringLiteral("-plist"), QStringLiteral("-"),
                       QStringLiteral("-name"), QStringLiteral("kMDItemTitle"),
                       QStringLiteral("-name"), QStringLiteral("kMDItemAuthors"),
                       QStringLiteral("-name"), QStringLiteral("kMDItemAlbum"),
                       QStringLiteral("-name"), QStringLiteral("kMDItemDurationSeconds"),
                       path});
        if (p.waitForStarted(2000) && p.waitForFinished(5000) &&
            p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
            /* macOS 14 的 mdls 没有 -json；-plist 输出同一份属性表。 */
            QHash<QString, QString> values;
            QXmlStreamReader xml(p.readAllStandardOutput());
            QString key;
            while (!xml.atEnd()) {
                xml.readNext();
                if (xml.isStartElement()) {
                    if (xml.name() == QLatin1String("key")) {
                        key = xml.readElementText();
                    } else if (xml.name() == QLatin1String("string") ||
                               xml.name() == QLatin1String("real") ||
                               xml.name() == QLatin1String("integer")) {
                        if (!key.isEmpty()) values.insert(key, xml.readElementText());
                    } else if (xml.name() == QLatin1String("array")) {
                        QStringList parts;
                        while (!xml.atEnd()) {
                            xml.readNext();
                            if (xml.isEndElement() && xml.name() == QLatin1String("array")) break;
                            if (xml.isStartElement() && xml.name() == QLatin1String("string"))
                                parts << xml.readElementText().trimmed();
                        }
                        if (!key.isEmpty()) values.insert(key, parts.join(QStringLiteral(", ")));
                    }
                }
            }
            info.title = values.value(QStringLiteral("kMDItemTitle")).trimmed();
            info.artist = values.value(QStringLiteral("kMDItemAuthors")).trimmed();
            info.album = values.value(QStringLiteral("kMDItemAlbum")).trimmed();
            info.durationSec = values.value(QStringLiteral("kMDItemDurationSeconds")).toDouble();
            if (info.durationSec <= 0) info.durationSec = -1.0;
        }
    }
    /* Quick Look 对带封面标签的音频通常直接给封面；没有封面时可能给音频图标，
       这里仍按“可视缩略图”显示，不额外伪造文件图。 */
    info.cover = RenderWithQuickLook(path, maxPx);
    return info;
}
#endif

#if defined(Q_OS_WIN)
QImage ShellThumbnail(const QString& path, int maxPx, bool allowIconFallback) {
    const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninit = (hrInit == S_OK);

    IShellItemImageFactory* factory = nullptr;
    HRESULT hr = SHCreateItemFromParsingName(
        reinterpret_cast<PCWSTR>(path.utf16()), nullptr, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) {
        if (uninit) CoUninitialize();
        return {};
    }

    SIZE size{maxPx > 0 ? maxPx : 1600, maxPx > 0 ? maxPx : 1600};
    HBITMAP hbmp = nullptr;
    hr = factory->GetImage(size,
                           static_cast<SIIGBF>(SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK),
                           &hbmp);
    /* 视频允许退一步拿缩放图；音频只认真正的缩略图（封面），避免把通用图标当封面。 */
    if ((FAILED(hr) || !hbmp) && allowIconFallback)
        hr = factory->GetImage(size, SIIGBF_BIGGERSIZEOK, &hbmp);
    factory->Release();

    QImage out;
    if (SUCCEEDED(hr) && hbmp) {
        out = QImage::fromHBITMAP(hbmp);
        DeleteObject(hbmp);
    }
    if (uninit) CoUninitialize();

    if (out.width() < 32 || out.height() < 32) return {};
    return out;
}

/*
 * 视频缩略图交给 Shell（资源管理器同源）。SIIGBF_THUMBNAILONLY 拿不到时
 * 退一步允许缩放；仍失败就回空图，让预览面板显示普通文件卡。
 *
 * 注意：Shell 在缩略图处理器缺失时可能返回一个通用图标而不是失败，
 * 所以尺寸过小的结果按失败处理，避免把图标当首帧。
 */
QImage RenderWithShell(const QString& path, int maxPx) {
    return ShellThumbnail(path, maxPx, true);
}

QString PropText(IPropertyStore* store, REFPROPERTYKEY key) {
    if (!store) return {};
    PROPVARIANT pv;
    PropVariantInit(&pv);
    QString out;
    if (SUCCEEDED(store->GetValue(key, &pv))) {
        if (pv.vt == VT_LPWSTR && pv.pwszVal) {
            out = QString::fromWCharArray(pv.pwszVal);
        } else if (pv.vt == VT_BSTR && pv.bstrVal) {
            out = QString::fromWCharArray(pv.bstrVal);
        } else if (pv.vt == (VT_VECTOR | VT_LPWSTR)) {
            for (ULONG i = 0; i < pv.calpwstr.cElems; ++i) {
                if (i) out += QStringLiteral(", ");
                if (pv.calpwstr.pElems[i]) out += QString::fromWCharArray(pv.calpwstr.pElems[i]);
            }
        } else if (pv.vt == (VT_VECTOR | VT_BSTR)) {
            for (ULONG i = 0; i < pv.cabstr.cElems; ++i) {
                if (i) out += QStringLiteral(", ");
                if (pv.cabstr.pElems[i]) out += QString::fromWCharArray(pv.cabstr.pElems[i]);
            }
        }
    }
    PropVariantClear(&pv);
    return out.trimmed();
}

double PropDuration(IPropertyStore* store) {
    if (!store) return -1.0;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    double seconds = -1.0;
    if (SUCCEEDED(store->GetValue(PKEY_Media_Duration, &pv))) {
        if (pv.vt == VT_UI8)
            seconds = double(pv.uhVal.QuadPart) / 10000000.0;
        else if (pv.vt == VT_UI4)
            seconds = double(pv.ulVal);
        else if (pv.vt == VT_FILETIME) {
            ULARGE_INTEGER u;
            u.LowPart = pv.filetime.dwLowDateTime;
            u.HighPart = pv.filetime.dwHighDateTime;
            seconds = double(u.QuadPart) / 10000000.0;
        }
    }
    PropVariantClear(&pv);
    return seconds > 0 ? seconds : -1.0;
}

AudioInfo ReadWithShell(const QString& path, int maxPx) {
    AudioInfo info;
    const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninit = (hrInit == S_OK);

    IShellItem2* item = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(
            reinterpret_cast<PCWSTR>(path.utf16()), nullptr, IID_PPV_ARGS(&item))) &&
        item) {
        IPropertyStore* store = nullptr;
        if (SUCCEEDED(item->GetPropertyStore(GPS_DEFAULT, IID_PPV_ARGS(&store))) && store) {
            info.title = PropText(store, PKEY_Title);
            info.artist = PropText(store, PKEY_Music_Artist);
            info.album = PropText(store, PKEY_Music_AlbumTitle);
            info.durationSec = PropDuration(store);
            store->Release();
        }
        item->Release();
    }
    if (uninit) CoUninitialize();

    info.cover = ShellThumbnail(path, maxPx, false);
    return info;
}
#endif

} // namespace

bool IsVideoFile(const QString& name) {
    static const char* kExt[] = {"mp4", "m4v",  "mkv", "mov", "avi", "wmv", "webm",
                                 "flv", "mpg",  "mpeg", "ts",  "m2ts", "3gp", "ogv",
                                 "rmvb"};
    const QString e = QFileInfo(name).suffix().toLower();
    for (const char* x : kExt) {
        if (e == QLatin1String(x)) return true;
    }
    return false;
}

bool IsAudioFile(const QString& name) {
    static const char* kExt[] = {"mp3",  "wav", "flac", "m4a",  "m4b", "aac", "ogg",
                                 "opus", "wma", "ape",  "aiff", "aif", "alac", "amr",
                                 "ac3",  "dts", "mka",  "caf",  "au",  "mid",  "midi"};
    const QString e = QFileInfo(name).suffix().toLower();
    for (const char* x : kExt) {
        if (e == QLatin1String(x)) return true;
    }
    return false;
}

QImage RenderVideoFirstFrame(const QString& path, int maxPx) {
    if (path.isEmpty() || !QFileInfo::exists(path)) return {};
#if defined(Q_OS_LINUX)
    return RenderWithFfmpeg(path, maxPx);
#elif defined(Q_OS_MACOS)
    return RenderWithQuickLook(path, maxPx);
#elif defined(Q_OS_WIN)
    return RenderWithShell(path, maxPx);
#else
    return {};
#endif
}

AudioInfo ReadAudioInfo(const QString& path, int maxPx) {
    if (path.isEmpty() || !QFileInfo::exists(path)) return {};
#if defined(Q_OS_LINUX)
    return ReadWithFfprobe(path, maxPx);
#elif defined(Q_OS_MACOS)
    return ReadWithSpotlight(path, maxPx);
#elif defined(Q_OS_WIN)
    return ReadWithShell(path, maxPx);
#else
    return {};
#endif
}

} // namespace xjs
