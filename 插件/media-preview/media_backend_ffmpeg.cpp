/*
 * media_backend_ffmpeg.cpp — Linux / macOS 媒体播放后端（系统 ffmpeg / ffplay / ffprobe）
 *
 * 不依赖 QtMultimedia：ffprobe 读时长与视频尺寸；ffmpeg 按实时速率解码成 BGRA
 * rawvideo 帧由界面自绘；ffplay 独立输出音频（-nodisp -autoexit）。
 * 暂停/拖动通过停掉并带 -ss 重启子进程实现，进度按墙钟估算，属于轻量预览级播放。
 */
#include "media_backend.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr int kFrameCapW = 1280;
constexpr int kFrameCapH = 720;

QString FindTool(const QString& name) {
    QString exe = QStandardPaths::findExecutable(name);
    if (!exe.isEmpty()) return exe;
    const QStringList extra = {
        QStringLiteral("/usr/bin/") + name,
        QStringLiteral("/usr/local/bin/") + name,
        QStringLiteral("/opt/homebrew/bin/") + name,
        QStringLiteral("/opt/local/bin/") + name,
    };
    for (const QString& p : extra) {
        if (QFileInfo::exists(p)) return p;
    }
    return QString();
}

void StopProc(QProcess*& p) {
    if (!p) return;
    p->disconnect();
    if (p->state() != QProcess::NotRunning) {
        p->kill();
        p->waitForFinished(300);
    }
    delete p;
    p = nullptr;
}

/* 宿主为加载引擎常带 LD_LIBRARY_PATH（如 TBB/Qt 目录）。这些目录对系统 ffmpeg /
   ffprobe / ffplay 毫无用处，但动态加载器要逐目录探测几十个 hwcaps 子路径，
   实测每次启动被拖慢 0.5~1 秒（海报/拖动/起播全部滞后）。子进程改用干净环境。 */
void PrepareToolProcess(QProcess* p) {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove(QStringLiteral("LD_LIBRARY_PATH"));
    env.remove(QStringLiteral("DYLD_LIBRARY_PATH"));
    env.remove(QStringLiteral("DYLD_FALLBACK_LIBRARY_PATH"));
    p->setProcessEnvironment(env);
}

QString FilterFor(int w, int h) {
    /* 输出帧按视频宽高比缩放到显示区能容纳的最大尺寸，不留黑边（FrameView 本来会
       按比例居中绘制）；避免把 440x621 整块黑边也每帧经管道搬 1MB。 */
    return QStringLiteral("scale=%1:%2").arg(w).arg(h);
}

class FfmpegMediaBackend : public MediaBackend {
public:
    ~FfmpegMediaBackend() override { closeFile(); }

    void openFile(const QString& path, bool isVideoHint) override {
        closeFile();
        m_state = MediaState();
        m_state.loading = true;
        m_isVideoHint = isVideoHint;
        m_path = path;

        m_ffmpeg = FindTool(QStringLiteral("ffmpeg"));
        m_ffplay = FindTool(QStringLiteral("ffplay"));
        m_ffprobe = FindTool(QStringLiteral("ffprobe"));
        if (m_ffmpeg.isEmpty() || m_ffplay.isEmpty() || m_ffprobe.isEmpty()) {
            m_state.loading = false;
            m_state.failed = true;
            m_state.error = QStringLiteral("未找到 FFmpeg 组件（需要 ffmpeg、ffplay、ffprobe）");
            return;
        }
        if (!QFileInfo::exists(path)) {
            m_state.loading = false;
            m_state.failed = true;
            m_state.error = QStringLiteral("文件不存在或已被移动");
            return;
        }

        QProcess probe;
        PrepareToolProcess(&probe);
        probe.start(m_ffprobe, {
            QStringLiteral("-v"), QStringLiteral("error"),
            QStringLiteral("-print_format"), QStringLiteral("default=noprint_wrappers=1"),
            QStringLiteral("-show_entries"), QStringLiteral("format=duration"),
            QStringLiteral("-show_entries"), QStringLiteral("stream=codec_type,width,height"),
            path
        });
        if (!probe.waitForFinished(2500)) {
            probe.kill();
            probe.waitForFinished(200);
            m_state.loading = false;
            m_state.failed = true;
            m_state.error = QStringLiteral("解析媒体信息超时");
            return;
        }
        if (probe.exitStatus() != QProcess::NormalExit || probe.exitCode() != 0) {
            m_state.loading = false;
            m_state.failed = true;
            m_state.error = QStringLiteral("无法解析媒体文件（格式不支持或文件损坏）");
            return;
        }
        const QString text = QString::fromUtf8(probe.readAllStandardOutput());
        int streamIndex = -1;
        int vw = 0, vh = 0;
        for (const QString& rawLine : text.split(QLatin1Char('\n'))) {
            const QString line = rawLine.trimmed();
            if (line.startsWith(QStringLiteral("codec_type="))) {
                ++streamIndex;
            } else if (line.startsWith(QStringLiteral("width="))) {
                vw = line.mid(6).toInt();
            } else if (line.startsWith(QStringLiteral("height="))) {
                vh = line.mid(7).toInt();
            } else if (line.startsWith(QStringLiteral("duration="))) {
                bool ok = false;
                const double d = line.mid(9).toDouble(&ok);
                if (ok && std::isfinite(d) && d > 0.0) m_state.duration = d;
            }
        }
        Q_UNUSED(streamIndex);
        m_state.videoW = vw;
        m_state.videoH = vh;
        m_state.hasVideo = (vw > 0 && vh > 0);
        m_state.loading = false;
        if (m_state.hasVideo) StartPoster(0.0);
    }

    void closeFile() override {
        StopProc(m_videoProc);
        StopProc(m_audioProc);
        StopProc(m_posterProc);
        StopProc(m_pcmProc);
        m_videoBuf.clear();
        m_posterBuf.clear();
        m_pcmBuf.clear();
        m_playClock.invalidate();
        m_state = MediaState();
    }

    void play() override {
        if (m_state.loading || m_state.failed) return;
        if (m_state.playing) return;
        if (m_state.ended) {
            m_state.position = 0.0;
            m_state.ended = false;
            ZeroSpec();
        }
        StartPlayback(m_state.position);
    }

    void pause() override {
        if (!m_state.playing) return;
        const double pos = CurrentPosition();
        StopProc(m_videoProc);
        StopProc(m_audioProc);
        StopProc(m_pcmProc);
        m_videoBuf.clear();
        m_pcmBuf.clear();
        m_state.playing = false;
        m_state.position = pos;
        if (m_state.hasVideo) StartPoster(pos);
    }

    void seekFraction(double frac) override {
        if (m_state.failed || m_state.loading || m_state.duration <= 0.0) return;
        frac = std::clamp(frac, 0.0, 1.0);
        const double target = frac * m_state.duration;
        m_state.ended = false;
        ZeroSpec();
        if (m_state.playing) {
            StartPlayback(target);
        } else {
            m_state.position = target;
            if (m_state.hasVideo) StartPoster(target);
            StartPcm(target, false);
        }
    }

    void setVolume(float volume) override {
        m_volume = std::clamp(static_cast<float>(volume), 0.0f, 1.0f);
        if (m_state.playing) MarkVolumeDirty();
    }

    void setMuted(bool muted) override {
        m_muted = muted;
        if (m_state.playing) MarkVolumeDirty();
    }

    void setDisplaySize(int w, int h) override {
        if (w <= 0 || h <= 0) return;
        if (w == m_dispW && h == m_dispH) return;
        m_dispW = w;
        m_dispH = h;
        if (m_state.hasVideo && !m_state.playing) {
            /* 已暂停时重抓一张当前尺寸海报；播放中不打断，窗口缩放由控件等比缩放显示 */
            StartPoster(m_state.position);
        }
    }

    void poll() override {
        PollPoster();
        PollPcm();
        if (m_state.failed || m_state.loading) return;
        if (!m_state.playing) return;

        double pos = CurrentPosition();
        if (m_state.duration > 0.0 && pos >= m_state.duration - 0.04) {
            FinishEnded();
            return;
        }

        if (m_videoProc) {
            AppendVideoData(m_videoProc->readAllStandardOutput());
            if (m_videoProc->state() == QProcess::NotRunning) {
                AppendVideoData(m_videoProc->readAllStandardOutput());
                const bool bad = (m_videoProc->exitStatus() == QProcess::CrashExit) ||
                                 m_videoProc->exitCode() != 0;
                if (bad && m_state.frameSerial == 0) {
                    m_state.playing = false;
                    m_state.failed = true;
                    m_state.error = QStringLiteral("视频解码失败（FFmpeg 无法输出画面）");
                    StopProc(m_videoProc);
                    StopProc(m_audioProc);
                    return;
                }
                StopProc(m_videoProc);
            }
        }
        if (m_audioProc) {
            if (m_audioProc->state() == QProcess::NotRunning) {
                const bool bad = (m_audioProc->exitStatus() == QProcess::CrashExit);
                StopProc(m_audioProc);
                if (bad && !m_state.hasVideo) {
                    m_state.playing = false;
                    m_state.failed = true;
                    m_state.error = QStringLiteral("音频播放失败（文件损坏或音频输出不可用）");
                    StopProc(m_videoProc);
                    return;
                }
            }
        }

        /* 音轨独立进程：两者都自然结束 = 播放结束；纯音频看音频进程结束 */
        if (!m_videoProc && !m_audioProc) {
            FinishEnded();
            return;
        }
        if (!m_state.hasVideo && m_audioProc &&
            m_audioProc->state() == QProcess::NotRunning) {
            FinishEnded();
            return;
        }

        if (m_volDirty && QDateTime::currentMSecsSinceEpoch() - m_volDirtyMs >= 120) {
            m_volDirty = false;
            const double now = CurrentPosition();
            StopProc(m_audioProc);
            StartAudio(now);
        }
        m_state.position = CurrentPosition();
    }

    const MediaState& state() const override { return m_state; }

private:
    double NowSeconds() const {
        return QDateTime::currentMSecsSinceEpoch() / 1000.0;
    }

    double CurrentPosition() const {
        double pos = m_state.position;
        if (m_state.playing && m_playClock.isValid()) {
            pos = m_playBase + static_cast<double>(m_playClock.elapsed()) / 1000.0;
        }
        if (m_state.duration > 0.0) pos = std::min(pos, m_state.duration);
        if (pos < 0.0) pos = 0.0;
        return pos;
    }

    void FinishEnded() {
        const double pos = m_state.duration > 0.0 ? m_state.duration : CurrentPosition();
        StopProc(m_videoProc);
        StopProc(m_audioProc);
        StopProc(m_pcmProc);
        m_videoBuf.clear();
        m_pcmBuf.clear();
        ZeroSpec();
        m_playClock.invalidate();
        m_state.playing = false;
        m_state.ended = true;
        m_state.position = pos;
    }

    void MarkVolumeDirty() {
        m_volDirty = true;
        m_volDirtyMs = QDateTime::currentMSecsSinceEpoch();
    }

    void TargetSize(int& w, int& h) const {
        const int maxW = m_dispW > 0 ? m_dispW : 640;
        const int maxH = m_dispH > 0 ? m_dispH : 360;
        if (m_state.videoW > 0 && m_state.videoH > 0) {
            const double ar = static_cast<double>(m_state.videoW) /
                              static_cast<double>(m_state.videoH);
            w = maxW;
            h = std::max(1, static_cast<int>(std::lround(maxW / ar)));
            if (h > maxH) {
                h = maxH;
                w = std::max(1, static_cast<int>(std::lround(maxH * ar)));
            }
        } else {
            w = maxW;
            h = maxH;
        }
        if (w > kFrameCapW) {
            h = std::max(1, h * kFrameCapW / w);
            w = kFrameCapW;
        }
        if (h > kFrameCapH) {
            w = std::max(1, w * kFrameCapH / h);
            h = kFrameCapH;
        }
        w = std::max(2, w & ~1);
        h = std::max(2, h & ~1);
    }

    void StartPoster(double pos) {
        StopProc(m_posterProc);
        m_posterBuf.clear();
        if (!m_state.hasVideo || m_ffmpeg.isEmpty()) return;
        int w = 0, h = 0;
        TargetSize(w, h);
        m_posterW = w;
        m_posterH = h;
        auto* p = new QProcess();
        PrepareToolProcess(p);
        p->setProcessChannelMode(QProcess::SeparateChannels);
        QObject::connect(p, &QProcess::readyReadStandardOutput, p, [this, p]() {
            if (p != m_posterProc) return;
            const QByteArray chunk = p->readAllStandardOutput();
            if (!chunk.isEmpty()) m_posterBuf.append(chunk);
        });
        p->start(m_ffmpeg, {
            QStringLiteral("-nostdin"),
            QStringLiteral("-v"), QStringLiteral("error"),
            QStringLiteral("-ss"), QString::number(pos, 'f', 3),
            QStringLiteral("-i"), m_path,
            QStringLiteral("-frames:v"), QStringLiteral("1"),
            QStringLiteral("-an"),
            QStringLiteral("-vf"), FilterFor(w, h),
            QStringLiteral("-f"), QStringLiteral("rawvideo"),
            QStringLiteral("-pix_fmt"), QStringLiteral("bgra"),
            QStringLiteral("-")
        });
        if (!p->waitForStarted(1200)) {
            delete p;
            return;
        }
        m_posterProc = p;
    }

    void PollPoster() {
        if (!m_posterProc) return;
        const QByteArray chunk = m_posterProc->readAllStandardOutput();
        if (!chunk.isEmpty()) m_posterBuf.append(chunk);
        const int frameBytes = m_posterW * m_posterH * 4;
        if (frameBytes > 0 && m_posterBuf.size() >= frameBytes) {
            QImage img(m_posterW, m_posterH, QImage::Format_RGB32);
            if (!img.isNull()) {
                for (int y = 0; y < m_posterH; ++y) {
                    std::memcpy(img.scanLine(y),
                                m_posterBuf.constData() + static_cast<size_t>(y) * m_posterW * 4,
                                static_cast<size_t>(m_posterW) * 4);
                }
                m_state.frame = img;
                ++m_state.frameSerial;
            }
            StopProc(m_posterProc);
            m_posterBuf.clear();
            return;
        }
        if (m_posterProc->state() == QProcess::NotRunning) {
            const QByteArray rest = m_posterProc->readAllStandardOutput();
            if (!rest.isEmpty()) m_posterBuf.append(rest);
            if (m_posterBuf.size() >= frameBytes && frameBytes > 0) {
                QImage img(m_posterW, m_posterH, QImage::Format_RGB32);
                if (!img.isNull()) {
                    for (int y = 0; y < m_posterH; ++y) {
                        std::memcpy(img.scanLine(y),
                                    m_posterBuf.constData() + static_cast<size_t>(y) * m_posterW * 4,
                                    static_cast<size_t>(m_posterW) * 4);
                    }
                    m_state.frame = img;
                    ++m_state.frameSerial;
                }
            }
            StopProc(m_posterProc);
            m_posterBuf.clear();
        }
    }

    void StartPlayback(double pos) {
        if (m_state.duration > 0.0) pos = std::clamp(pos, 0.0, m_state.duration);
        if (pos < 0.0) pos = 0.0;
        StopProc(m_posterProc);
        m_posterBuf.clear();
        StopProc(m_videoProc);
        StopProc(m_audioProc);
        m_videoBuf.clear();
        m_playBase = pos;
        m_playClock.restart();
        m_state.position = pos;
        m_state.ended = false;
        m_state.playing = true;
        m_state.failed = false;
        m_volDirty = false;

        if (m_state.hasVideo) {
            int w = 0, h = 0;
            TargetSize(w, h);
            m_frameW = w;
            m_frameH = h;
            auto* p = new QProcess();
            PrepareToolProcess(p);
            p->setProcessChannelMode(QProcess::SeparateChannels);
            QObject::connect(p, &QProcess::readyReadStandardOutput, p, [this, p]() {
                if (p != m_videoProc) return;
                AppendVideoData(p->readAllStandardOutput());
            });
            p->start(m_ffmpeg, {
                QStringLiteral("-nostdin"),
                QStringLiteral("-v"), QStringLiteral("error"),
                QStringLiteral("-re"),
                QStringLiteral("-ss"), QString::number(pos, 'f', 3),
                QStringLiteral("-i"), m_path,
                QStringLiteral("-an"),
                QStringLiteral("-vf"), FilterFor(w, h),
                QStringLiteral("-r"), QStringLiteral("25"),
                QStringLiteral("-f"), QStringLiteral("rawvideo"),
                QStringLiteral("-pix_fmt"), QStringLiteral("bgra"),
                QStringLiteral("-")
            });
            if (p->waitForStarted(1200)) {
                m_videoProc = p;
            } else {
                delete p;
                m_state.playing = false;
                m_state.failed = true;
                m_state.error = QStringLiteral("无法启动 FFmpeg 视频解码");
                return;
            }
        }
        StartAudio(pos);
        StartPcm(pos, true);
        if (!m_audioProc && !m_state.hasVideo) {
            m_state.playing = false;
            m_state.failed = true;
            if (m_state.error.isEmpty())
                m_state.error = QStringLiteral("无法启动 FFplay 音频播放");
        }
    }

    void StartAudio(double pos) {
        if (m_ffplay.isEmpty()) return;
        auto* p = new QProcess();
        PrepareToolProcess(p);
        p->setProcessChannelMode(QProcess::SeparateChannels);
        const int volume = static_cast<int>(std::lround((m_muted ? 0.0f : m_volume) * 100.0f));
        p->start(m_ffplay, {
            QStringLiteral("-nodisp"),
            QStringLiteral("-autoexit"),
            QStringLiteral("-loglevel"), QStringLiteral("error"),
            QStringLiteral("-volume"), QString::number(volume),
            QStringLiteral("-ss"), QString::number(pos, 'f', 3),
            m_path
        });
        if (!p->waitForStarted(1200)) {
            delete p;
            return;
        }
        m_audioProc = p;
    }

    void AppendVideoData(const QByteArray& chunk) {
        if (chunk.isEmpty()) return;
        if (m_frameW <= 0 || m_frameH <= 0) return;
        const int frameBytes = m_frameW * m_frameH * 4;
        m_videoBuf.append(chunk);
        /* 管道读取偶发落后时别让旧帧无限堆内存；只保留最近几帧。 */
        if (frameBytes > 0 && m_videoBuf.size() > frameBytes * 6) {
            const int dropFrames = m_videoBuf.size() / frameBytes - 2;
            if (dropFrames > 0) m_videoBuf.remove(0, dropFrames * frameBytes);
        }
        ConsumeVideoFrames();
    }

    void ConsumeVideoFrames() {
        if (m_frameW <= 0 || m_frameH <= 0) return;
        const int frameBytes = m_frameW * m_frameH * 4;
        if (frameBytes <= 0 || m_videoBuf.size() < frameBytes) return;
        const int count = m_videoBuf.size() / frameBytes;
        const int offset = (count - 1) * frameBytes;
        QImage img(m_frameW, m_frameH, QImage::Format_RGB32);
        if (!img.isNull()) {
            for (int y = 0; y < m_frameH; ++y) {
                std::memcpy(img.scanLine(y),
                            m_videoBuf.constData() + offset + static_cast<size_t>(y) * m_frameW * 4,
                            static_cast<size_t>(m_frameW) * 4);
            }
            m_state.frame = img;
            ++m_state.frameSerial;
        }
        m_videoBuf.remove(0, count * frameBytes);
    }

    void ZeroSpec() {
        m_pcmFill = 0;
        std::memset(m_state.spectrum, 0, sizeof(m_state.spectrum));
        ++m_state.spectrumSerial;
    }

    /* 频谱专用 PCM 子进程：ffmpeg 解音轨到 s16le 单声道 44.1kHz 管道。
       播放时带 -re 实时跟播；暂停拖动时无 -re 快速解一小段给静止频谱。 */
    void StartPcm(double pos, bool realtime) {
        StopProc(m_pcmProc);
        m_pcmBuf.clear();
        m_pcmGot = 0;
        if (m_ffmpeg.isEmpty()) return;
        auto* p = new QProcess();
        PrepareToolProcess(p);
        p->setProcessChannelMode(QProcess::SeparateChannels);
        QObject::connect(p, &QProcess::readyReadStandardOutput, p, [this, p]() {
            if (p != m_pcmProc) return;
            const QByteArray chunk = p->readAllStandardOutput();
            if (!chunk.isEmpty()) AppendPcm(chunk);
        });
        QStringList args;
        args << QStringLiteral("-nostdin") << QStringLiteral("-v") << QStringLiteral("error");
        if (realtime) args << QStringLiteral("-re");
        args << QStringLiteral("-ss") << QString::number(pos, 'f', 3)
             << QStringLiteral("-i") << m_path
             << QStringLiteral("-vn")
             << QStringLiteral("-ac") << QStringLiteral("1")
             << QStringLiteral("-ar") << QStringLiteral("44100")
             << QStringLiteral("-f") << QStringLiteral("s16le")
             << QStringLiteral("-");
        p->start(m_ffmpeg, args);
        if (!p->waitForStarted(1200)) {
            delete p;
            return;
        }
        m_pcmProc = p;
    }

    void PollPcm() {
        if (!m_pcmProc) return;
        const QByteArray chunk = m_pcmProc->readAllStandardOutput();
        if (!chunk.isEmpty()) AppendPcm(chunk);
        if (m_pcmProc->state() == QProcess::NotRunning) {
            const QByteArray rest = m_pcmProc->readAllStandardOutput();
            if (!rest.isEmpty()) AppendPcm(rest);
            StopProc(m_pcmProc);
            m_pcmBuf.clear();
            return;
        }
        if (!m_state.playing && m_pcmGot >= MediaState::kSpectrumSize) {
            StopProc(m_pcmProc);
            m_pcmBuf.clear();
        }
    }

    void AppendPcm(const QByteArray& chunk) {
        if (chunk.isEmpty()) return;
        m_pcmBuf.append(chunk);
        const int usable = m_pcmBuf.size() & ~1;
        if (usable <= 0) return;
        const auto* p = reinterpret_cast<const unsigned char*>(m_pcmBuf.constData());
        const int n = MediaState::kSpectrumSize;
        for (int off = 0; off < usable; off += 2) {
            const int16_t s = static_cast<int16_t>(
                static_cast<unsigned>(p[off]) | (static_cast<unsigned>(p[off + 1]) << 8));
            const float v = s / 32768.0f;
            if (m_pcmFill < n) {
                m_state.spectrum[m_pcmFill++] = v;
            } else {
                std::memmove(m_state.spectrum, m_state.spectrum + 1,
                             sizeof(float) * static_cast<size_t>(n - 1));
                m_state.spectrum[n - 1] = v;
            }
            ++m_pcmGot;
        }
        m_pcmBuf.remove(0, usable);
        ++m_state.spectrumSerial;
    }

    MediaState m_state;
    QString m_path;
    QString m_ffmpeg;
    QString m_ffplay;
    QString m_ffprobe;
    bool m_isVideoHint = false;
    QProcess* m_videoProc = nullptr;
    QProcess* m_audioProc = nullptr;
    QProcess* m_posterProc = nullptr;
    QProcess* m_pcmProc = nullptr;
    QByteArray m_videoBuf;
    QByteArray m_posterBuf;
    QByteArray m_pcmBuf;
    int m_pcmFill = 0;
    int m_pcmGot = 0;
    int m_frameW = 0;
    int m_frameH = 0;
    int m_posterW = 0;
    int m_posterH = 0;
    int m_dispW = 0;
    int m_dispH = 0;
    float m_volume = 1.0f;
    bool m_muted = false;
    bool m_volDirty = false;
    qint64 m_volDirtyMs = 0;
    QElapsedTimer m_playClock;
    double m_playBase = 0.0;
};

} // namespace

MediaBackend* CreateMediaBackend() { return new FfmpegMediaBackend(); }

void MediaBackendGlobalShutdown() {}