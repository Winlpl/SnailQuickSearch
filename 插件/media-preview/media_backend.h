/*
 * media_backend.h — 媒体预览插件的跨平台播放后端接口
 *
 * 宿主 Qt 套件不带 QtMultimedia，因此这里只暴露与 Qt 无关的最小播放后端：
 *   Windows : 系统 Media Foundation Media Engine（帧服务器模式，软解，无 D3D 常驻）
 *   Linux/macOS : 调用系统 ffmpeg/ffplay/ffprobe（跨平台同一份实现）
 * 后端全部在 UI 线程调用：poll() 由面板 40ms 定时器驱动，所有状态保存在 state()。
 */
#pragma once

#include <QImage>
#include <QString>

struct MediaState {
    bool loading = false;      /* 装载/探测中 */
    bool playing = false;      /* 正在播放 */
    bool ended = false;        /* 自然播完停在结尾 */
    bool failed = false;       /* 失败，error 为说明 */
    bool hasVideo = false;     /* 有视频画面（纯音频为 false） */
    double duration = 0.0;     /* 秒，未知为 0 */
    double position = 0.0;     /* 秒 */
    int videoW = 0;            /* 原始视频宽 */
    int videoH = 0;            /* 原始视频高 */
    QString error;             /* 失败原因 */
    QImage frame;              /* 当前视频帧（音频为空） */
    quint64 frameSerial = 0;   /* 每产出/更新一帧递增，供界面判断是否重绘 */

    /* 实时频谱时域采样：从实际音轨解码出的最近 128 个单声道采样（-1..1），
       与参照 Web Audio 的 AnalyserNode fftSize=128 同口径。暂停时冻结上一窗
       （与参照一致：分析器停在最后一帧）；播完/关闭/无音轨时归零。 */
    static constexpr int kSpectrumSize = 128;
    float spectrum[kSpectrumSize] = {};
    quint64 spectrumSerial = 0;   /* 每追加新采样递增 */
};

class MediaBackend {
public:
    virtual ~MediaBackend() {}

    /* 打开媒体文件；isVideoHint 仅作扩展名提示，实际是否含视频以探测为准 */
    virtual void openFile(const QString& path, bool isVideoHint) = 0;
    virtual void closeFile() = 0;

    virtual void play() = 0;
    virtual void pause() = 0;
    virtual void seekFraction(double frac) = 0;

    virtual void setVolume(float volume) = 0;   /* 0..1 */
    virtual void setMuted(bool muted) = 0;
    virtual void setDisplaySize(int w, int h) = 0;  /* 物理像素，用于视频帧目标尺寸 */

    /* 推进播放/抓帧/事件消费（UI 线程，约 40ms 一次） */
    virtual void poll() = 0;
    virtual const MediaState& state() const = 0;
};

/* 由平台对应的 media_backend_*.cpp 提供 */
MediaBackend* CreateMediaBackend();

/* 插件卸载前的全局清理（Windows: MFShutdown 平衡；其他平台无操作） */
void MediaBackendGlobalShutdown();