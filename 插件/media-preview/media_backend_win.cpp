/*
 * media_backend_win.cpp — Windows 媒体播放后端（系统 Media Foundation Media Engine）
 *
 * 纯帧服务器模式：不建播放窗口，引擎软解并把 BGRA 帧交给 WIC 位图，
 * 本后端做像素拷贝到 QImage；放大显示时引擎只按原生分辨率 1:1 出帧，再由本后端的
 * Lanczos-3 重采样到显示尺寸（引擎自带的 TransferVideoFrame 缩放只有双线性级，略放大
 * 时录屏小字会明显发虚）。界面层用普通 QWidget 绘制；音频由引擎直接输出。
 * 该路径沿用旧宿主验证过的零 D3D 方案，避免驱动线程/显存常驻。
 */
#undef WINVER
#undef _WIN32_WINNT
#define WINVER 0x0602
#define _WIN32_WINNT 0x0602
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objbase.h>
#include <shlwapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <mfreadwrite.h>
#include <wincodec.h>
#include <dxgi.h>
#include <oleauto.h>

#include "media_backend.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <vector>

namespace {
constexpr int kFrameCapW = 1920;
constexpr int kFrameCapH = 1080;
constexpr ULONGLONG kLoadTimeoutMs = 15000;

enum : unsigned {
    kEvMetadata = 1u << 0,
    kEvFrameData = 1u << 1,
    kEvPlay = 1u << 2,
    kEvPause = 1u << 3,
    kEvEnded = 1u << 4,
    kEvError = 1u << 5,
};

class MediaNotify : public IMFMediaEngineNotify {
    std::atomic<unsigned long> m_refs{1};
public:
    std::atomic<unsigned> flags{0};
    std::atomic<unsigned> errCode{0};
    std::atomic<unsigned> errHr{0};

    HRESULT STDMETHODCALLTYPE EventNotify(DWORD ev, DWORD_PTR p1, DWORD p2) override {
        switch (ev) {
        case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA: flags.fetch_or(kEvMetadata); break;
        case MF_MEDIA_ENGINE_EVENT_LOADEDDATA:
        case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY: flags.fetch_or(kEvFrameData); break;
        case MF_MEDIA_ENGINE_EVENT_PLAY: flags.fetch_or(kEvPlay); break;
        case MF_MEDIA_ENGINE_EVENT_PAUSE: flags.fetch_or(kEvPause); break;
        case MF_MEDIA_ENGINE_EVENT_ENDED: flags.fetch_or(kEvEnded); break;
        case MF_MEDIA_ENGINE_EVENT_ERROR:
            errCode.store(static_cast<unsigned>(p1));
            errHr.store(static_cast<unsigned>(p2));
            flags.fetch_or(kEvError);
            break;
        default: break;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IMFMediaEngineNotify) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
};

int g_mfRefs = 0;
bool g_mfUp = false;

bool AcquireMf() {
    if (g_mfRefs == 0) {
        /* 宿主 GUI 线程可能已初始化/未初始化 COM：忽略切换模式失败，只尝试一次 */
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        (void)hr;
        if (!g_mfUp) {
            /* 频谱解码走 SourceReader，需要完整 MF 栈（LITE 只加载核心） */
            if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_FULL))) return false;
            g_mfUp = true;
        }
    }
    ++g_mfRefs;
    return true;
}

void ReleaseMf() {
    if (g_mfRefs <= 0) return;
    if (--g_mfRefs == 0 && g_mfUp) {
        MFShutdown();
        g_mfUp = false;
    }
}

/* 高质上采样（Lanczos-3，可分离 6 抽头）。MF 的 TransferVideoFrame 缩放只有双线性级：
   960×600 的录屏小字放大到最大化/全屏尺寸时明显发虚（比第三方播放器糊）。
   放大路径改为 MF 按原生分辨率 1:1 取帧，再由这里重采样到显示尺寸。 */
class LanczosUpscaler {
public:
    /* 把 src 放大到 dw×dh 写进 dst；尺寸不变时直接拷贝。返回是否成功。 */
    bool upscaleInto(const QImage& src, int dw, int dh, QImage& dst) {
        if (src.isNull() || dw <= 0 || dh <= 0) return false;
        const int sw = src.width(), sh = src.height();
        if (sw == dw && sh == dh) { dst = src; return true; }
        if (sw != m_sw || sh != m_sh || dw != m_dw || dh != m_dh) build(sw, sh, dw, dh);
        if (dst.width() != dw || dst.height() != dh) dst = QImage(dw, dh, QImage::Format_ARGB32);
        if (dst.isNull() || m_x.empty() || m_y.empty()) return false;

        for (int y = 0; y < sh; ++y) {
            const uchar* srow = src.constScanLine(y);
            uchar* trow = m_tmp.data() + static_cast<size_t>(y) * dw * 4;
            for (int x = 0; x < dw; ++x) {
                const Tap& t = m_x[static_cast<size_t>(x)];
                const uchar* p0 = srow + t.off[0];
                const uchar* p1 = srow + t.off[1];
                const uchar* p2 = srow + t.off[2];
                const uchar* p3 = srow + t.off[3];
                const uchar* p4 = srow + t.off[4];
                const uchar* p5 = srow + t.off[5];
                const float w0 = t.w[0], w1 = t.w[1], w2 = t.w[2];
                const float w3 = t.w[3], w4 = t.w[4], w5 = t.w[5];
                uchar* d = trow + static_cast<size_t>(x) * 4;
                d[0] = ToByte(p0[0] * w0 + p1[0] * w1 + p2[0] * w2 +
                              p3[0] * w3 + p4[0] * w4 + p5[0] * w5);
                d[1] = ToByte(p0[1] * w0 + p1[1] * w1 + p2[1] * w2 +
                              p3[1] * w3 + p4[1] * w4 + p5[1] * w5);
                d[2] = ToByte(p0[2] * w0 + p1[2] * w1 + p2[2] * w2 +
                              p3[2] * w3 + p4[2] * w4 + p5[2] * w5);
                d[3] = 255;
            }
        }
        for (int y = 0; y < dh; ++y) {
            const Tap& t = m_y[static_cast<size_t>(y)];
            const uchar* r0 = m_tmp.data() + t.off[0];
            const uchar* r1 = m_tmp.data() + t.off[1];
            const uchar* r2 = m_tmp.data() + t.off[2];
            const uchar* r3 = m_tmp.data() + t.off[3];
            const uchar* r4 = m_tmp.data() + t.off[4];
            const uchar* r5 = m_tmp.data() + t.off[5];
            const float w0 = t.w[0], w1 = t.w[1], w2 = t.w[2];
            const float w3 = t.w[3], w4 = t.w[4], w5 = t.w[5];
            uchar* orow = dst.scanLine(y);
            for (int x = 0; x < dw; ++x) {
                const size_t o = static_cast<size_t>(x) * 4;
                uchar* d = orow + o;
                d[0] = ToByte(r0[o] * w0 + r1[o] * w1 + r2[o] * w2 +
                              r3[o] * w3 + r4[o] * w4 + r5[o] * w5);
                d[1] = ToByte(r0[o + 1] * w0 + r1[o + 1] * w1 + r2[o + 1] * w2 +
                              r3[o + 1] * w3 + r4[o + 1] * w4 + r5[o + 1] * w5);
                d[2] = ToByte(r0[o + 2] * w0 + r1[o + 2] * w1 + r2[o + 2] * w2 +
                              r3[o + 2] * w3 + r4[o + 2] * w4 + r5[o + 2] * w5);
                d[3] = 255;
            }
        }
        return true;
    }

private:
    struct Tap { int off[6]; float w[6]; };
    static double Kernel(double x) {
        constexpr double kPi = 3.14159265358979323846;
        constexpr double kA = 3.0;
        if (x <= -kA || x >= kA) return 0.0;
        if (std::abs(x) < 1e-9) return 1.0;
        const double p = kPi * x;
        return (std::sin(p) / p) * (std::sin(p / kA) / (p / kA));
    }
    static uchar ToByte(float v) {
        const int i = static_cast<int>(v + 0.5f);
        return static_cast<uchar>(i < 0 ? 0 : (i > 255 ? 255 : i));
    }
    void build(int sw, int sh, int dw, int dh) {
        m_sw = sw; m_sh = sh; m_dw = dw; m_dh = dh;
        m_x.assign(static_cast<size_t>(dw), Tap{});
        m_y.assign(static_cast<size_t>(dh), Tap{});
        const double sx = static_cast<double>(sw) / dw;
        const double sy = static_cast<double>(sh) / dh;
        for (int i = 0; i < dw; ++i) {
            const double c = (i + 0.5) * sx - 0.5;
            const int base = static_cast<int>(std::floor(c)) - 2;
            double sum = 0.0, w[6];
            for (int k = 0; k < 6; ++k) { w[k] = Kernel(c - (base + k)); sum += w[k]; }
            if (std::abs(sum) < 1e-12) sum = 1.0;
            Tap& t = m_x[static_cast<size_t>(i)];
            for (int k = 0; k < 6; ++k) {
                t.off[k] = std::clamp(base + k, 0, sw - 1) * 4;
                t.w[k] = static_cast<float>(w[k] / sum);
            }
        }
        for (int i = 0; i < dh; ++i) {
            const double c = (i + 0.5) * sy - 0.5;
            const int base = static_cast<int>(std::floor(c)) - 2;
            double sum = 0.0, w[6];
            for (int k = 0; k < 6; ++k) { w[k] = Kernel(c - (base + k)); sum += w[k]; }
            if (std::abs(sum) < 1e-12) sum = 1.0;
            Tap& t = m_y[static_cast<size_t>(i)];
            for (int k = 0; k < 6; ++k) {
                t.off[k] = std::clamp(base + k, 0, sh - 1) * dw * 4;
                t.w[k] = static_cast<float>(w[k] / sum);
            }
        }
        m_tmp.resize(static_cast<size_t>(sh) * dw * 4);
    }

    int m_sw = 0, m_sh = 0, m_dw = 0, m_dh = 0;
    std::vector<Tap> m_x;
    std::vector<Tap> m_y;
    std::vector<uchar> m_tmp;
};

class WinMediaBackend : public MediaBackend {
public:
    ~WinMediaBackend() override {
        closeFile();
        if (m_wic) { m_wic->Release(); m_wic = nullptr; }
    }

    void openFile(const QString& path, bool) override {
        /* 切文件只重置源与频谱/帧目标，复用已建好的 MediaEngine：
           旧实现每次 closeFile() 都 Shutdown + Release 再重建引擎，主线程实测每次
           选中切换阻塞约 230ms（界面卡顿一下）；复用引擎后 SetSource 异步装载即可。 */
        m_state = MediaState();
        m_path = path;
        m_state.loading = true;
        m_loadTick = GetTickCount64();
        m_wantPoster = false;
        m_posterTries = 0;
        m_frameW = m_frameH = 0;
        DropFrameTarget();
        ReleaseSpecReader();
        m_specTried = false;
        ZeroSpec();
        if (!EnsureEngine()) {
            m_state.loading = false;
            m_state.failed = true;
            m_state.error = QStringLiteral("无法初始化系统媒体引擎");
            return;
        }
        m_state.loading = true;
        if (m_notify) {
            m_notify->flags.store(0);
            m_notify->errCode.store(0);
            m_notify->errHr.store(0);
        }
        m_eng->SetVolume(m_volume);
        m_eng->SetMuted(m_muted ? TRUE : FALSE);
        m_eng->Pause();
        HRESULT hr = E_FAIL;
        IStream* st = nullptr;
        const std::wstring wpath = path.toStdWString();
        if (SUCCEEDED(SHCreateStreamOnFileEx(wpath.c_str(), STGM_READ | STGM_SHARE_DENY_NONE,
                                             FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &st))) {
            IMFByteStream* bs = nullptr;
            hr = MFCreateMFByteStreamOnStream(st, &bs);
            st->Release();
            if (SUCCEEDED(hr)) {
                BSTR url = SysAllocString(wpath.c_str());
                hr = m_engEx ? m_engEx->SetSourceFromByteStream(bs, url) : E_NOINTERFACE;
                if (url) SysFreeString(url);
                bs->Release();
            }
        } else {
            hr = HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION);
        }
        if (FAILED(hr)) {
            m_state.loading = false;
            m_state.failed = true;
            m_state.error = QStringLiteral("无法打开媒体文件（格式不支持或文件不可读）");
            return;
        }
    }

    void closeFile() override {
        if (m_eng) {
            m_eng->Shutdown();
            m_eng->Release();
            m_eng = nullptr;
        }
        if (m_engEx) { m_engEx->Release(); m_engEx = nullptr; }
        if (m_notify) { m_notify->Release(); m_notify = nullptr; }
        DropFrameTarget();
        ReleaseSpecReader();
        m_specTried = false;
        if (m_holdingMf) {
            m_holdingMf = false;
            ReleaseMf();
        }
        m_path.clear();
        m_state = MediaState();
        m_wantPoster = false;
        m_posterTries = 0;
    }

    void play() override {
        if (!m_eng || m_state.failed || m_state.loading) return;
        if (m_state.ended) {
            m_eng->SetCurrentTime(0.0);
            m_state.position = 0.0;
            m_state.ended = false;
        }
        m_eng->Play();
        m_state.playing = true;
        m_wantPoster = false;
        if (!m_specTried) {
            m_specTried = true;
            EnsureSpecReader();
        }
        if (m_specReader && !m_specNoAudio) {
            SeekSpec(m_state.position);
            DecodeSpec(m_state.position + 0.35, 3);
            FillSpecWindow(m_state.position);
        }
    }

    void pause() override {
        if (!m_eng) return;
        m_eng->Pause();
        m_state.playing = false;
        if (m_state.hasVideo) { m_wantPoster = true; m_posterTries = 0; }
    }

    void seekFraction(double frac) override {
        if (!m_eng || m_state.failed || m_state.duration <= 0.0) return;
        frac = std::clamp(frac, 0.0, 1.0);
        const double pos = frac * m_state.duration;
        m_state.position = pos;
        m_state.ended = false;
        m_eng->SetCurrentTime(pos);
        if (m_state.hasVideo) { m_wantPoster = true; m_posterTries = 0; }
        if (m_specReader && !m_specNoAudio) {
            SeekSpec(pos);
            DecodeSpec(pos + 0.35, 3);
            FillSpecWindow(pos);
        }
    }

    void setVolume(float volume) override {
        m_volume = std::clamp(static_cast<double>(volume), 0.0, 1.0);
        if (m_eng) m_eng->SetVolume(m_volume);
    }

    void setMuted(bool muted) override {
        m_muted = muted;
        if (m_eng) m_eng->SetMuted(muted ? TRUE : FALSE);
    }

    void setDisplaySize(int w, int h) override {
        if (w <= 0 || h <= 0) return;
        if (w == m_dispW && h == m_dispH) return;
        m_dispW = w;
        m_dispH = h;
        if (m_state.hasVideo && !m_state.playing) {
            m_wantPoster = true;
            m_posterTries = 0;
        }
    }

    void poll() override {
        if (!m_eng || m_state.failed) return;
        unsigned f = m_notify ? m_notify->flags.exchange(0) : 0;

        if (m_state.loading) {
            if (f & kEvError) {
                m_state.loading = false;
                m_state.failed = true;
                m_state.error = QStringLiteral("媒体解码失败（文件损坏或系统缺少解码器）");
                return;
            }
            const DWORD ready = m_eng->GetReadyState();
            if ((f & kEvMetadata) || ready >= MF_MEDIA_ENGINE_READY_HAVE_METADATA) {
                DWORD vw = 0, vh = 0;
                m_eng->GetNativeVideoSize(&vw, &vh);
                m_state.videoW = static_cast<int>(vw);
                m_state.videoH = static_cast<int>(vh);
                m_state.hasVideo = m_eng->HasVideo() && m_state.videoW > 0 && m_state.videoH > 0;
                const double d = m_eng->GetDuration();
                if (std::isfinite(d) && d > 0.0) m_state.duration = d;
                if (ready >= MF_MEDIA_ENGINE_READY_HAVE_CURRENT_DATA) {
                    m_state.loading = false;
                    m_state.position = 0.0;
                    m_wantPoster = m_state.hasVideo;
                    m_posterTries = 0;
                }
            }
            if (m_state.loading && GetTickCount64() - m_loadTick > kLoadTimeoutMs) {
                m_state.loading = false;
                m_state.failed = true;
                m_state.error = QStringLiteral("媒体加载超时（文件过大或系统解码器无响应）");
                return;
            }
            return;
        }

        if (f & kEvError) {
            m_state.failed = true;
            m_state.playing = false;
            m_state.error = QStringLiteral("媒体解码失败（文件损坏或系统缺少解码器）");
            ZeroSpec();
            return;
        }
        if (f & kEvEnded) {
            m_state.playing = false;
            m_state.ended = true;
            ZeroSpec();
        }
        if (f & kEvPlay) { m_state.ended = false; }
        /* 播放/暂停以引擎实际状态为准：快速暂停→播放（双击全屏会瞬间切两次）时两个事件
           会合并进同一次 poll，按事件位逐个覆盖会把播放误判成暂停；直接问 GetPaused。 */
        if (m_eng && !m_state.ended) {
            m_state.playing = !m_eng->IsPaused();
        }

        const double p = m_eng->GetCurrentTime();
        if (std::isfinite(p) && p >= 0.0) m_state.position = p;
        const double d = m_eng->GetDuration();
        if (std::isfinite(d) && d > 0.0) m_state.duration = d;
        if (m_state.playing && m_specReader && !m_specNoAudio) {
            if (m_specNewestT < m_state.position + 0.15) DecodeSpec(m_state.position + 0.45, 4);
            FillSpecWindow(m_state.position);
        }

        if (m_state.hasVideo) {
            int cw = m_dispW > 0 ? m_dispW : 640;
            int ch = m_dispH > 0 ? m_dispH : 360;
            CapFrameSize(cw, ch);
            const FramePlan plan = PlanFrame(cw, ch);
            if (!m_state.playing &&
                (std::abs(m_frameW - plan.mfW) > 3 || std::abs(m_frameH - plan.mfH) > 3)) {
                m_wantPoster = true;
                m_posterTries = 0;
            }
            LONGLONG pts = 0;
            bool pulled = false;
            const HRESULT hr = m_eng->OnVideoStreamTick(&pts);
            if (hr == S_OK) pulled = PullFrame(plan);
            if (!pulled && m_wantPoster &&
                m_eng->GetReadyState() >= MF_MEDIA_ENGINE_READY_HAVE_CURRENT_DATA &&
                m_posterTries < 250) {
                ++m_posterTries;
                pulled = PullFrame(plan);
                if (pulled) m_wantPoster = false;
            } else if (pulled) {
                m_wantPoster = false;
                m_posterTries = 0;
            } else if (m_wantPoster && m_posterTries >= 250) {
                m_wantPoster = false;
            }
        }
    }

    const MediaState& state() const override { return m_state; }

private:
    bool EnsureEngine() {
        if (m_eng) return true;
        if (!AcquireMf()) return false;
        m_holdingMf = true;
        if (!m_notify) m_notify = new MediaNotify();
        m_notify->flags.store(0);
        m_notify->errCode.store(0);
        m_notify->errHr.store(0);
        if (!m_wic) {
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                             IID_PPV_ARGS(&m_wic));
        }
        IMFAttributes* at = nullptr;
        if (FAILED(MFCreateAttributes(&at, 4))) {
            ReleaseMf(); m_holdingMf = false;
            return false;
        }
        at->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, m_notify);
        at->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT,
                      static_cast<UINT32>(DXGI_FORMAT_B8G8R8A8_UNORM));
        IMFMediaEngineClassFactory* factory = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr,
                                      CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        if (SUCCEEDED(hr)) {
            hr = factory->CreateInstance(0, at, &m_eng);
            factory->Release();
        }
        at->Release();
        if (FAILED(hr) || !m_eng) {
            if (m_eng) { m_eng->Release(); m_eng = nullptr; }
            if (m_notify) { m_notify->Release(); m_notify = nullptr; }
            ReleaseMf(); m_holdingMf = false;
            return false;
        }
        m_eng->QueryInterface(IID_PPV_ARGS(&m_engEx));
        m_eng->SetAutoPlay(FALSE);
        return true;
    }

    void DropFrameTarget() {
        if (m_frameBmp) { m_frameBmp->Release(); m_frameBmp = nullptr; }
        m_frameW = m_frameH = 0;
    }

    static void CapFrameSize(int& w, int& h) {
        if (w > kFrameCapW) {
            h = std::max(1, h * kFrameCapW / w);
            w = kFrameCapW;
        }
        if (h > kFrameCapH) {
            w = std::max(1, w * kFrameCapH / h);
            h = kFrameCapH;
        }
    }

    bool EnsureFrameTarget(int w, int h) {
        if (m_frameBmp && m_frameW == w && m_frameH == h) return true;
        DropFrameTarget();
        if (!m_wic) return false;
        const GUID& fmt = m_pbgra ? GUID_WICPixelFormat32bppPBGRA
                                  : GUID_WICPixelFormat32bppBGRA;
        if (FAILED(m_wic->CreateBitmap(static_cast<UINT>(w), static_cast<UINT>(h), fmt,
                                       WICBitmapCacheOnDemand, &m_frameBmp))) {
            return false;
        }
        m_frameW = w;
        m_frameH = h;
        return true;
    }

    struct FramePlan { int mfW = 0, mfH = 0, outW = 0, outH = 0; bool upscale = false; };

    /* 决定这一帧怎么出：需要放大时让 MF 按原生分辨率 1:1 取帧（mf = 原生，避免它自带的
       双线性缩放把字放大糊），再由 LanczosUpscaler 重采样到按原片比例 fit 后的显示尺寸
       （out）；不放大时沿用 MF 按显示尺寸信箱出帧（缩小质量够用，也省一次重采样）。 */
    FramePlan PlanFrame(int cw, int ch) const {
        FramePlan p;
        p.mfW = p.outW = cw;
        p.mfH = p.outH = ch;
        if (m_state.videoW <= 0 || m_state.videoH <= 0 || cw <= 0 || ch <= 0) return p;
        int tw = cw, th = ch;
        if (1LL * cw * m_state.videoH <= 1LL * ch * m_state.videoW) {
            th = std::max(1, static_cast<int>(std::llround(
                                 static_cast<double>(cw) * m_state.videoH / m_state.videoW)));
        } else {
            tw = std::max(1, static_cast<int>(std::llround(
                                 static_cast<double>(ch) * m_state.videoW / m_state.videoH)));
        }
        if (tw > m_state.videoW || th > m_state.videoH) {
            int sw = m_state.videoW, sh = m_state.videoH;
            CapFrameSize(sw, sh);
            p.mfW = sw;
            p.mfH = sh;
            p.outW = tw;
            p.outH = th;
            p.upscale = (tw > sw || th > sh);
        }
        return p;
    }

    bool PullFrame(const FramePlan& plan) {
        const int w = plan.mfW, h = plan.mfH;
        if (!m_eng || w <= 0 || h <= 0) return false;
        if (!EnsureFrameTarget(w, h) || !m_frameBmp) return false;
        MFVideoNormalizedRect src = {0, 0, 1, 1};
        RECT dst = {0, 0, m_frameW, m_frameH};
        MFARGB border = {0, 0, 0, 0};
        HRESULT hr = m_eng->TransferVideoFrame(m_frameBmp, &src, &dst, &border);
        if (FAILED(hr) && !m_pbgra) {
            m_pbgra = true;
            DropFrameTarget();
            if (!EnsureFrameTarget(w, h)) return false;
            dst = {0, 0, m_frameW, m_frameH};
            hr = m_eng->TransferVideoFrame(m_frameBmp, &src, &dst, &border);
        }
        if (FAILED(hr)) return false;
        IWICBitmapLock* lock = nullptr;
        WICRect full = {0, 0, m_frameW, m_frameH};
        if (FAILED(m_frameBmp->Lock(&full, WICBitmapLockRead, &lock)) || !lock) return false;
        UINT stride = 0;
        BYTE* ptr = nullptr;
        UINT size = 0;
        bool ok = false;
        if (SUCCEEDED(lock->GetStride(&stride)) &&
            SUCCEEDED(lock->GetDataPointer(&size, &ptr)) && ptr &&
            stride >= static_cast<UINT>(m_frameW) * 4) {
            QImage img(m_frameW, m_frameH, QImage::Format_ARGB32);
            if (!img.isNull()) {
                const int rowBytes = m_frameW * 4;
                for (int y = 0; y < m_frameH; ++y) {
                    std::memcpy(img.scanLine(y), ptr + static_cast<size_t>(y) * stride,
                                static_cast<size_t>(rowBytes));
                }
                if (plan.upscale) {
                    if (!m_scaler.upscaleInto(img, plan.outW, plan.outH, m_scaled)) {
                        m_scaled = img;
                    }
                    m_state.frame = m_scaled;
                } else {
                    m_state.frame = img;
                }
                ++m_state.frameSerial;
                ok = true;
            }
        }
        lock->Release();
        return ok;
    }

    void ReleaseSpecReader() {
        if (m_specReader) { m_specReader->Release(); m_specReader = nullptr; }
        m_specNoAudio = true;
        m_specEof = false;
        m_specFifo.clear();
        m_specFrontT = 0.0;
        m_specNewestT = 0.0;
    }

    void ZeroSpec() {
        m_specFifo.clear();
        m_specFrontT = 0.0;
        m_specNewestT = 0.0;
        std::memset(m_state.spectrum, 0, sizeof(m_state.spectrum));
        ++m_state.spectrumSerial;
    }

    void RefreshSpecFormat() {
        if (!m_specReader) return;
        IMFMediaType* actual = nullptr;
        if (SUCCEEDED(m_specReader->GetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &actual)) && actual) {
            GUID sub = {};
            if (SUCCEEDED(actual->GetGUID(MF_MT_SUBTYPE, &sub))) {
                m_specFloat = (sub == MFAudioFormat_Float);
            }
            UINT32 ch = 0, bits = 0, rate = 0;
            if (SUCCEEDED(actual->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch)) && ch > 0) m_specChannels = ch;
            if (SUCCEEDED(actual->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits)) && bits > 0) m_specBits = bits;
            if (SUCCEEDED(actual->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate)) && rate > 0) m_specRate = rate;
            actual->Release();
        }
    }

    /* 独立 SourceReader 只解音频 PCM 供频谱分析：与 Media Engine 并行读同一文件，
       不抢引擎的音频输出；失败（无音轨/不支持）静默退化为无频谱。 */
    void EnsureSpecReader() {
        ReleaseSpecReader();
        if (m_path.isEmpty()) return;
        const std::wstring wpath = m_path.toStdWString();
        IMFSourceReader* reader = nullptr;
        if (FAILED(MFCreateSourceReaderFromURL(wpath.c_str(), nullptr, &reader)) || !reader) {
            if (reader) reader->Release();
            return;
        }
        IMFMediaType* want = nullptr;
        if (FAILED(MFCreateMediaType(&want)) || !want) {
            if (want) want->Release();
            reader->Release();
            return;
        }
        want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        const HRESULT hr = reader->SetCurrentMediaType(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, want);
        want->Release();
        if (FAILED(hr)) {
            reader->Release();
            return;
        }
        m_specReader = reader;
        m_specChannels = 2;
        m_specBits = 16;
        m_specFloat = false;
        m_specRate = 44100.0;
        RefreshSpecFormat();
        m_specNoAudio = false;
        m_specEof = false;
    }

    void SeekSpec(double pos) {
        if (!m_specReader || m_specNoAudio) return;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        pv.vt = VT_I8;
        pv.hVal.QuadPart = static_cast<LONGLONG>(std::max(0.0, pos) * 10000000.0);
        m_specReader->SetCurrentPosition(GUID_NULL, pv);
        PropVariantClear(&pv);
        m_specEof = false;
        ZeroSpec();
    }

    /* 解码出的 PCM 按采样时间进入 FIFO；FillSpecWindow 以引擎当前播放位置为锚，
       从 FIFO 取该时刻之前的最近 128 个采样。这样频谱严格跟随进度条（不是解码批次尾巴）。 */
    void AppendSpecPcm(const BYTE* data, DWORD len, LONGLONG ts) {
        if (!data || m_specChannels == 0 || m_specRate <= 0.0) return;
        const UINT32 ch = m_specChannels;
        const double frameDur = 1.0 / m_specRate;
        size_t frameBytes = 0;
        if (m_specFloat) {
            if (m_specBits == 32) frameBytes = static_cast<size_t>(ch) * 4;
        } else {
            switch (m_specBits) {
            case 8: frameBytes = ch; break;
            case 16: frameBytes = static_cast<size_t>(ch) * 2; break;
            case 24: frameBytes = static_cast<size_t>(ch) * 3; break;
            case 32: frameBytes = static_cast<size_t>(ch) * 4; break;
            default: break;
            }
        }
        if (frameBytes == 0) return;
        const size_t frames = len / frameBytes;
        if (frames == 0) return;
        const double t0 = static_cast<double>(ts) / 10000000.0;
        if (m_specFifo.empty() || std::abs(t0 - m_specNewestT) > 0.1) {
            m_specFifo.clear();
            m_specFrontT = t0;
        }
        for (size_t f = 0; f < frames; ++f) {
            const BYTE* p = data + f * frameBytes;
            float sum = 0.0f;
            for (UINT32 c = 0; c < ch; ++c) {
                float v = 0.0f;
                if (m_specFloat) {
                    float fv = 0.0f;
                    std::memcpy(&fv, p + static_cast<size_t>(c) * 4, 4);
                    v = fv;
                } else if (m_specBits == 8) {
                    v = (static_cast<int>(p[c]) - 128) / 128.0f;
                } else if (m_specBits == 16) {
                    const int16_t s = static_cast<int16_t>(
                        static_cast<unsigned>(p[c * 2]) |
                        (static_cast<unsigned>(p[c * 2 + 1]) << 8));
                    v = s / 32768.0f;
                } else if (m_specBits == 24) {
                    int32_t s = static_cast<int32_t>(p[c * 3]) |
                                (static_cast<int32_t>(p[c * 3 + 1]) << 8) |
                                (static_cast<int32_t>(p[c * 3 + 2]) << 16);
                    if (s & 0x800000) s |= ~0xFFFFFF;
                    v = s / 8388608.0f;
                } else if (m_specBits == 32) {
                    int32_t s = 0;
                    std::memcpy(&s, p + static_cast<size_t>(c) * 4, 4);
                    v = static_cast<float>(static_cast<double>(s) / 2147483648.0);
                }
                sum += v;
            }
            float mono = sum / static_cast<float>(ch);
            if (mono > 1.0f) mono = 1.0f;
            else if (mono < -1.0f) mono = -1.0f;
            m_specFifo.push_back(mono);
        }
        m_specNewestT = t0 + static_cast<double>(frames) * frameDur;
        ++m_state.spectrumSerial;
    }

    void FillSpecWindow(double pos) {
        const int n = MediaState::kSpectrumSize;
        if (m_specFifo.empty() || m_specRate <= 0.0) return;
        const double frameDur = 1.0 / m_specRate;
        /* 只保留播放位置附近一小段历史，避免长音频常驻大缓冲 */
        while (m_specFifo.size() > static_cast<size_t>(n) * 2 &&
               m_specFrontT + static_cast<double>(n) * frameDur < pos - 0.05) {
            m_specFifo.pop_front();
            m_specFrontT += frameDur;
        }
        const long long sz = static_cast<long long>(m_specFifo.size());
        long long endIdx = std::llround((pos - m_specFrontT) * m_specRate);
        if (endIdx < 0) endIdx = 0;
        if (endIdx >= sz) endIdx = sz - 1;
        const long long startIdx = endIdx - (n - 1);
        for (int i = 0; i < n; ++i) {
            const long long idx = startIdx + i;
            m_state.spectrum[i] = (idx >= 0 && idx < sz) ? m_specFifo[static_cast<size_t>(idx)] : 0.0f;
        }
        ++m_state.spectrumSerial;
    }

    void AppendSpecSample(IMFSample* sample, LONGLONG ts) {
        IMFMediaBuffer* buf = nullptr;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) return;
        BYTE* data = nullptr;
        DWORD maxLen = 0, curLen = 0;
        if (SUCCEEDED(buf->Lock(&data, &maxLen, &curLen)) && data && curLen > 0) {
            AppendSpecPcm(data, curLen, ts);
            buf->Unlock();
        }
        buf->Release();
    }

    void DecodeSpec(double targetPos, int maxReads) {
        if (!m_specReader || m_specNoAudio || m_specEof) return;
        for (int n = 0; n < maxReads; ++n) {
            DWORD actualStream = 0, flags = 0;
            LONGLONG ts = 0;
            IMFSample* sample = nullptr;
            const HRESULT hr = m_specReader->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0,
                &actualStream, &flags, &ts, &sample);
            if (FAILED(hr)) {
                if (sample) sample->Release();
                m_specNoAudio = true;
                return;
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (sample) sample->Release();
                m_specEof = true;
                return;
            }
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) RefreshSpecFormat();
            if (sample) {
                if (!(flags & MF_SOURCE_READERF_STREAMTICK)) AppendSpecSample(sample, ts);
                sample->Release();
            } else if (flags & MF_SOURCE_READERF_STREAMTICK) {
                continue;
            }
            const double t = static_cast<double>(ts) / 10000000.0;
            if (t >= targetPos) break;
        }
    }

    MediaState m_state;
    QString m_path;
    MediaNotify* m_notify = nullptr;
    IMFMediaEngine* m_eng = nullptr;
    IMFMediaEngineEx* m_engEx = nullptr;
    IMFSourceReader* m_specReader = nullptr;
    UINT32 m_specChannels = 0;
    UINT32 m_specBits = 16;
    bool m_specFloat = false;
    bool m_specNoAudio = true;
    bool m_specTried = false;
    bool m_specEof = false;
    double m_specRate = 44100.0;
    std::deque<float> m_specFifo;   /* 已解码单声道 PCM（按采样时间顺序） */
    double m_specFrontT = 0.0;      /* FIFO 首采样的文件时间（秒） */
    double m_specNewestT = 0.0;     /* FIFO 尾之后的文件时间（秒） */
    IWICImagingFactory* m_wic = nullptr;
    IWICBitmap* m_frameBmp = nullptr;
    LanczosUpscaler m_scaler;
    QImage m_scaled;
    bool m_pbgra = false;
    bool m_holdingMf = false;
    bool m_muted = false;
    double m_volume = 1.0;
    int m_frameW = 0;
    int m_frameH = 0;
    int m_dispW = 0;
    int m_dispH = 0;
    ULONGLONG m_loadTick = 0;
    bool m_wantPoster = false;
    int m_posterTries = 0;
};

} // namespace

MediaBackend* CreateMediaBackend() { return new WinMediaBackend(); }

void MediaBackendGlobalShutdown() {
    while (g_mfRefs > 0) ReleaseMf();
}