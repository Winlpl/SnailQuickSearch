/*
 * api_gif_posix.cpp — Linux/macOS 的 GIF 录屏实现
 * ============================================================================
 * 与 Windows 的 api_gif.cpp 同一套对外入口；差异只在抓帧与文件写入：
 *   - 抓帧统一走宿主 window.capture / settings.capture / market.capture（GrabWindowPng），
 *     不再依赖 Win32 PrintWindow/GDI+；每帧由 HTTP 工作线程编组到 UI 线程取 PNG。
 *   - PNG 解码、打码复用 libpng 与 api_mask 的像素实现；打码几何在 start 时取一次快照。
 *   - 文件用 std::fstream 流式追加，GIF89a 头与逐帧局部调色板编码器照搬 Windows 侧。
 * 仍然保持：不攒帧、逐帧局部调色板、文件末尾恒有 0x3B（录制中取件也是完整 GIF）。
 */
#include "api_common.h"
#include "api_gif.h"
#include "api_mask.h"
#include "xjs_png_io.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

const int kQualityWidth[10] = { 320, 480, 560, 640, 720, 800, 960, 1080, 1280, 1600 };

std::string Num(long long v) { return std::to_string(v); }
std::string J(const std::string& s) { return JStr(s); }

void Put16(std::vector<uint8_t>* b, int v)
{
    b->push_back((uint8_t)(v & 0xFF));
    b->push_back((uint8_t)((v >> 8) & 0xFF));
}

/* ---- GIF 文件：单一句柄流式追加，末尾恒有 0x3B ---- */
struct GifFile {
    std::fstream f;
    uint64_t end = 0;
    uint64_t trailerOff = 0;

    bool Open(const std::filesystem::path& path, std::string* err)
    {
        f.open(path, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
        if (!f.is_open()) {
            *err = "保存路径 无法创建 (路径/权限?): " + path.string();
            return false;
        }
        return true;
    }

    bool WriteAt(uint64_t off, const void* p, size_t n)
    {
        if (n == 0) return true;
        if (!f.is_open()) return false;
        f.clear();
        f.seekp((std::streamoff)off, std::ios::beg);
        f.write((const char*)p, (std::streamsize)n);
        return f.good();
    }

    bool WriteHeader(int w, int hh)
    {
        std::vector<uint8_t> b;
        const char sig[6] = { 'G', 'I', 'F', '8', '9', 'a' };
        for (int i = 0; i < 6; i++) b.push_back((uint8_t)sig[i]);
        Put16(&b, w);
        Put16(&b, hh);
        b.push_back(0xF0);   /* 2 色占位全局表 + 8bit 色分辨率；真正颜色全在各帧局部表里 */
        b.push_back(0);
        b.push_back(0);
        const uint8_t gct[6] = { 0, 0, 0, 255, 255, 255 };
        b.insert(b.end(), gct, gct + 6);
        const uint8_t ns[19] = {
            0x21, 0xFF, 0x0B, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0',
            0x03, 0x01, 0x00, 0x00, 0x00
        };
        b.insert(b.end(), ns, ns + 19);
        b.push_back(0x3B);
        if (!WriteAt(0, b.data(), b.size())) return false;
        end = b.size();
        trailerOff = end - 1;
        return true;
    }

    bool WriteFrame(const std::vector<uint8_t>& bytes, uint64_t* delayOffOut)
    {
        if (bytes.size() < 8 || !WriteAt(trailerOff, bytes.data(), bytes.size())) return false;
        const uint8_t tr = 0x3B;
        if (!WriteAt(trailerOff + bytes.size(), &tr, 1)) return false;
        if (delayOffOut) *delayOffOut = trailerOff + 4;
        end = trailerOff + bytes.size() + 1;
        trailerOff = end - 1;
        f.flush();
        return true;
    }

    bool PatchDelay(uint64_t off, int units)
    {
        const uint8_t b[2] = { (uint8_t)(units & 0xFF), (uint8_t)((units >> 8) & 0xFF) };
        return WriteAt(off, b, 2);
    }

    void Close(long long* sizeOut)
    {
        if (!f.is_open()) {
            if (sizeOut) *sizeOut = (long long)end;
            return;
        }
        f.flush();
        if (sizeOut) {
            f.clear();
            f.seekp(0, std::ios::end);
            const std::streamoff sz = f.tellp();
            *sizeOut = (long long)sz;
        }
        f.close();
    }
};

/* ---- GIF 变体 LZW：min code size 8，码长 9~12 位，clear/EOI，255 字节子块 ---- */
struct LzwEncoder {
    std::vector<uint8_t> out;
    std::vector<uint8_t> pending;
    uint32_t acc = 0;
    int accBits = 0;
    int codeSize = 9;
    int nextCode = 258;
    std::unordered_map<uint32_t, int> dict;

    void EmitByte(uint8_t b)
    {
        pending.push_back(b);
        if (pending.size() == 255) FlushBlock();
    }
    void FlushBlock()
    {
        if (pending.empty()) return;
        out.push_back((uint8_t)pending.size());
        out.insert(out.end(), pending.begin(), pending.end());
        pending.clear();
    }
    void Emit(uint32_t code)
    {
        acc |= code << accBits;
        accBits += codeSize;
        while (accBits >= 8) {
            EmitByte((uint8_t)(acc & 0xFF));
            acc >>= 8;
            accBits -= 8;
        }
    }
    void FinishBits()
    {
        if (accBits > 0) { EmitByte((uint8_t)(acc & 0xFF)); acc = 0; accBits = 0; }
        FlushBlock();
        out.push_back(0x00);
    }
    void Encode(const uint8_t* idx, size_t n)
    {
        dict.clear();
        dict.reserve(4096);
        Emit(256);
        if (n == 0) { Emit(257); FinishBits(); return; }
        int ib = idx[0];
        for (size_t i = 1; i < n; ++i) {
            const int k = idx[i];
            const uint32_t key = ((uint32_t)ib << 8) | (uint32_t)k;
            auto it = dict.find(key);
            if (it != dict.end()) { ib = it->second; continue; }
            Emit((uint32_t)ib);
            if (nextCode == 4096) {
                Emit(256);
                dict.clear();
                codeSize = 9;
                nextCode = 258;
            } else {
                if (nextCode >= (1 << codeSize)) ++codeSize;
                dict[key] = nextCode++;
            }
            ib = k;
        }
        Emit((uint32_t)ib);
        Emit(257);
        FinishBits();
    }
};

/* ---- median-cut 量化：5bit/通道直方图 → ≤256 个盒子 → 帧级局部调色板 ---- */
struct Voxel {
    uint8_t r5, g5, b5;
    uint32_t bin;
    uint32_t cnt;
    uint64_t sr, sg, sb;
};
struct MBox { size_t lo, hi; };

uint8_t VoxCh(const Voxel& v, int c) { return c == 0 ? v.r5 : (c == 1 ? v.g5 : v.b5); }

void QuantizeRgb(const std::vector<uint8_t>& rgb, std::vector<uint8_t>* idx, uint8_t* pal)
{
    const size_t pixels = rgb.size() / 3;
    idx->assign(pixels, 0);
    std::memset(pal, 0, 768);

    std::vector<uint32_t> cnt(32768, 0);
    std::vector<uint64_t> sr(32768, 0), sg(32768, 0), sb(32768, 0);
    for (size_t i = 0; i < pixels; ++i) {
        const uint8_t r = rgb[i * 3], g = rgb[i * 3 + 1], b = rgb[i * 3 + 2];
        const uint32_t bin = ((uint32_t)(r >> 3) << 10) | ((uint32_t)(g >> 3) << 5) | (uint32_t)(b >> 3);
        cnt[bin]++;
        sr[bin] += r; sg[bin] += g; sb[bin] += b;
    }
    std::vector<Voxel> vox;
    vox.reserve(4096);
    for (uint32_t bin = 0; bin < 32768; ++bin) {
        if (!cnt[bin]) continue;
        Voxel v;
        v.bin = bin;
        v.r5 = (uint8_t)((bin >> 10) & 31);
        v.g5 = (uint8_t)((bin >> 5) & 31);
        v.b5 = (uint8_t)(bin & 31);
        v.cnt = cnt[bin];
        v.sr = sr[bin]; v.sg = sg[bin]; v.sb = sb[bin];
        vox.push_back(v);
    }
    std::vector<MBox> boxes;
    if (!vox.empty()) boxes.push_back(MBox{ 0, vox.size() });

    while (boxes.size() < 256) {
        size_t pick = boxes.size();
        uint64_t bestScore = 0;
        int pickAxis = 0;
        for (size_t bi = 0; bi < boxes.size(); ++bi) {
            const MBox& mb = boxes[bi];
            if (mb.hi - mb.lo < 2) continue;
            uint8_t mn[3] = { 31, 31, 31 }, mx[3] = { 0, 0, 0 };
            uint64_t total = 0;
            for (size_t i = mb.lo; i < mb.hi; ++i) {
                const Voxel& v = vox[i];
                const uint8_t c[3] = { v.r5, v.g5, v.b5 };
                for (int k = 0; k < 3; ++k) {
                    if (c[k] < mn[k]) mn[k] = c[k];
                    if (c[k] > mx[k]) mx[k] = c[k];
                }
                total += v.cnt;
            }
            int axis = 0, bestRange = -1;
            for (int k = 0; k < 3; ++k) {
                const int rg = (int)mx[k] - (int)mn[k];
                if (rg > bestRange) { bestRange = rg; axis = k; }
            }
            if (bestRange <= 0) continue;
            const uint64_t score = total * (uint64_t)(bestRange + 1);
            if (score > bestScore) { bestScore = score; pick = bi; pickAxis = axis; }
        }
        if (pick == boxes.size()) break;
        const MBox mb = boxes[pick];
        const size_t mid = mb.lo + (mb.hi - mb.lo) / 2;
        if (mid <= mb.lo || mid >= mb.hi) break;
        std::nth_element(vox.begin() + (ptrdiff_t)mb.lo, vox.begin() + (ptrdiff_t)mid,
                         vox.begin() + (ptrdiff_t)mb.hi,
                         [pickAxis](const Voxel& a, const Voxel& b) {
                             return VoxCh(a, pickAxis) < VoxCh(b, pickAxis);
                         });
        boxes[pick] = MBox{ mb.lo, mid };
        boxes.push_back(MBox{ mid, mb.hi });
    }

    std::vector<uint8_t> lut(32768, 0);
    for (size_t bi = 0; bi < boxes.size() && bi < 256; ++bi) {
        const MBox& mb = boxes[bi];
        uint64_t asr = 0, asg = 0, asb = 0, ac = 0;
        for (size_t i = mb.lo; i < mb.hi; ++i) {
            const Voxel& v = vox[i];
            asr += v.sr; asg += v.sg; asb += v.sb; ac += v.cnt;
            lut[v.bin] = (uint8_t)bi;
        }
        if (ac) {
            pal[bi * 3 + 0] = (uint8_t)(asr / ac);
            pal[bi * 3 + 1] = (uint8_t)(asg / ac);
            pal[bi * 3 + 2] = (uint8_t)(asb / ac);
        }
    }
    for (size_t i = 0; i < pixels; ++i) {
        const uint8_t r = rgb[i * 3], g = rgb[i * 3 + 1], b = rgb[i * 3 + 2];
        const uint32_t bin = ((uint32_t)(r >> 3) << 10) | ((uint32_t)(g >> 3) << 5) | (uint32_t)(b >> 3);
        (*idx)[i] = lut[bin];
    }
}

std::vector<uint8_t> BuildFrame(const std::vector<uint8_t>& rgb, int w, int hh)
{
    std::vector<uint8_t> b;
    const uint8_t gce[8] = { 0x21, 0xF9, 0x04, 0x04, 0x01, 0x00, 0x00, 0x00 };
    b.insert(b.end(), gce, gce + 8);
    b.push_back(0x2C);
    Put16(&b, 0); Put16(&b, 0);
    Put16(&b, w); Put16(&b, hh);
    b.push_back(0x87);

    uint8_t pal[768];
    std::vector<uint8_t> idx;
    QuantizeRgb(rgb, &idx, pal);
    b.insert(b.end(), pal, pal + 768);
    b.push_back(0x08);
    LzwEncoder lzw;
    lzw.Encode(idx.empty() ? nullptr : idx.data(), idx.size());
    b.insert(b.end(), lzw.out.begin(), lzw.out.end());
    return b;
}

int DelayUnits(long long ms)
{
    long long u = (ms + 5) / 10;
    if (u < 1) u = 1;
    if (u > 65535) u = 65535;
    return (int)u;
}

/* ---- 录制会话 ---- */
struct Session {
    std::unique_ptr<GifFile> file;
    std::thread th;
    std::mutex mu;
    std::atomic<bool> stop{false};
    std::atomic<bool> done{false};
    std::atomic<long long> liveMs{0};

    XjsWindowToken windowToken = 0;
    int targetKind = 0;
    std::string targetName;
    int quality = 6;
    int fps = 10;
    int maxSec = 30;
    int outW = 1, outH = 1;
    std::string pathUtf8;

    MaskLayout mask;
    bool maskAny = false;
    std::string maskNote;

    long long captured = 0;
    long long dupSkipped = 0;
    long long hiddenSkipped = 0;
    long long written = 0;
    std::string skipReason;
    std::string endReason;
    bool autoEnded = false;
    double durationSec = 0;
    long long fileSize = 0;
};

std::mutex g_mu;
std::unique_ptr<Session> g_active;
bool g_hasLast = false;
struct LastResult {
    std::string endReason;
    bool autoEnded = false;
    double durationSec = 0;
    long long captured = 0, dupSkipped = 0, hiddenSkipped = 0, written = 0;
    std::string skipReason, pathUtf8, maskNote;
    int outW = 0, fps = 0, quality = 0, maxSec = 0;
    long long fileSize = 0;
};
LastResult g_last;

bool DecodeRgba(const std::string& png, std::vector<uint8_t>* rgba, int* w, int* h, std::string* err)
{
    if (!PngDecodeRgba(png, w, h, rgba, err)) return false;
    return true;
}

bool RgbaToRgb(const std::vector<uint8_t>& rgba, int w, int h, std::vector<uint8_t>* rgb)
{
    if (w <= 0 || h <= 0 || rgba.size() < (size_t)w * (size_t)h * 4) return false;
    rgb->assign((size_t)w * (size_t)h * 3, 0);
    for (size_t i = 0, n = (size_t)w * (size_t)h; i < n; ++i) {
        (*rgb)[i * 3 + 0] = rgba[i * 4 + 0];
        (*rgb)[i * 3 + 1] = rgba[i * 4 + 1];
        (*rgb)[i * 3 + 2] = rgba[i * 4 + 2];
    }
    return true;
}

void ScaleRgb(const std::vector<uint8_t>& src, int sw, int sh,
              std::vector<uint8_t>* dst, int dw, int dh)
{
    dst->assign((size_t)dw * (size_t)dh * 3, 0);
    for (int y = 0; y < dh; ++y) {
        const int sy = (int)((long long)y * sh / dh);
        const uint8_t* srow = src.data() + (size_t)sy * sw * 3;
        uint8_t* drow = dst->data() + (size_t)y * dw * 3;
        for (int x = 0; x < dw; ++x) {
            const int sx = (int)((long long)x * sw / dw);
            drow[x * 3 + 0] = srow[sx * 3 + 0];
            drow[x * 3 + 1] = srow[sx * 3 + 1];
            drow[x * 3 + 2] = srow[sx * 3 + 2];
        }
    }
}

void RecorderMain(Session* s)
{
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    const auto frameGap = std::chrono::microseconds((long long)1000000 / (s->fps > 0 ? s->fps : 10));
    auto next = t0;
    std::vector<uint8_t> lastRgb;
    uint64_t lastDelayOff = 0;
    int pendingUnits = DelayUnits((long long)(frameGap.count() / 1000));
    s->endReason = "到点自动收尾";
    s->autoEnded = true;

    while (!s->stop.load(std::memory_order_relaxed)) {
        const auto now = Clock::now();
        const long long elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - t0).count();
        s->liveMs.store(elapsedMs, std::memory_order_relaxed);
        if (elapsedMs >= (long long)s->maxSec * 1000) break;

        std::string png, capErr;
        int cw = 0, ch = 0;
        if (!GrabWindowPng(s->windowToken, s->targetKind, &png, &cw, &ch, &capErr)) {
            ++s->hiddenSkipped;
            s->skipReason = capErr;
            next += frameGap;
            const auto sleepTo = Clock::now();
            if (next > sleepTo) std::this_thread::sleep_for(next - sleepTo);
            continue;
        }
        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        if (!DecodeRgba(png, &rgba, &w, &h, &capErr)) {
            ++s->hiddenSkipped;
            s->skipReason = capErr;
        } else {
            std::vector<uint8_t> src;
            if (!RgbaToRgb(rgba, w, h, &src)) {
                ++s->hiddenSkipped;
                s->skipReason = "PNG 转 RGB 失败";
            } else {
                if (s->maskAny) MaskApplyPixels(src.data(), w, h, 3, s->mask);
                std::vector<uint8_t> scaled;
                ScaleRgb(src, w, h, &scaled, s->outW, s->outH);
                ++s->captured;

                const int units = DelayUnits((long long)(frameGap.count() / 1000));
                if (!lastRgb.empty() && lastRgb == scaled) {
                    ++s->dupSkipped;
                    pendingUnits += units;
                    if (lastDelayOff) s->file->PatchDelay(lastDelayOff, pendingUnits);
                } else {
                    std::vector<uint8_t> frame = BuildFrame(scaled, s->outW, s->outH);
                    frame[4] = (uint8_t)(pendingUnits & 0xFF);
                    frame[5] = (uint8_t)((pendingUnits >> 8) & 0xFF);
                    uint64_t delayOff = 0;
                    if (s->file->WriteFrame(frame, &delayOff)) {
                        lastDelayOff = delayOff;
                        pendingUnits = units;
                        ++s->written;
                    } else {
                        s->endReason = "GIF 写入失败";
                        s->autoEnded = false;
                        break;
                    }
                    lastRgb.swap(scaled);
                }
            }
        }

        next += frameGap;
        const auto sleepTo = Clock::now();
        if (next > sleepTo) std::this_thread::sleep_for(next - sleepTo);
    }

    const auto end = Clock::now();
    s->durationSec = std::chrono::duration<double>(end - t0).count();
    s->liveMs.store((long long)(s->durationSec * 1000), std::memory_order_relaxed);
    s->file->Close(&s->fileSize);
    s->done.store(true, std::memory_order_release);
}

void Finalize(std::unique_ptr<Session> s, LastResult* out)
{
    if (!s) return;
    if (s->th.joinable()) s->th.join();
    LastResult r;
    r.endReason = s->endReason;
    r.autoEnded = s->autoEnded;
    r.durationSec = s->durationSec;
    r.captured = s->captured;
    r.dupSkipped = s->dupSkipped;
    r.hiddenSkipped = s->hiddenSkipped;
    r.written = s->written;
    r.skipReason = s->skipReason;
    r.pathUtf8 = s->pathUtf8;
    r.maskNote = s->maskNote;
    r.outW = s->outW;
    r.fps = s->fps;
    r.quality = s->quality;
    r.maxSec = s->maxSec;
    r.fileSize = s->fileSize;
    if (out) *out = r;
    g_last = r;
    g_hasLast = true;
}

std::string Sec(double v)
{
    char b[40];
    std::snprintf(b, sizeof(b), "%.2f", v);
    return std::string(b);
}

std::string ResultJson(const LastResult& r, const std::string& note)
{
    std::string j = "{\"结束方式\":" + J(r.endReason) +
        ",\"自动结束\":" + (r.autoEnded ? "true" : "false") +
        ",\"实际时长\":" + Sec(r.durationSec) +
        ",\"采集帧数\":" + Num(r.captured) +
        ",\"去重跳过数\":" + Num(r.dupSkipped) +
        ",\"跳帧数\":" + Num(r.hiddenSkipped) +
        ",\"跳帧原因\":" + J(r.skipReason) +
        ",\"实际写入帧数\":" + Num(r.written) +
        ",\"输出宽\":" + Num(r.outW) +
        ",\"帧率\":" + Num(r.fps) +
        ",\"文件大小\":" + Num(r.fileSize) +
        ",\"保存路径\":" + J(r.pathUtf8);
    if (!r.maskNote.empty()) j += ",\"打码\":" + J(r.maskNote);
    j += ",\"说明\":" + J(note) + "}";
    return j;
}

std::string U8(const std::filesystem::path& p)
{
    return p.string();
}

} // namespace

int GifStart(const Args& a, std::string* out, std::string* err)
{
    if (!g_gifSaveAllow) {
        *err = "GIF 录屏落盘要在 设置-插件-MCP 服务 打开「允许 GIF 录屏落盘」(默认关; "
               "录像是一段时间的连续画面, 比单帧截图敏感, 所以与「允许截图落盘」"
               "「允许改磁盘」各自独立), 关着不写任何文件";
        return 403;
    }

    const std::string rawPath = ArgAnyStr(a, "保存路径", "save_path", "");
    if (rawPath.empty()) { *err = "保存路径 必填 (GIF 恒回文件路径, 不内嵌 base64)"; return 400; }

    const long long qRaw = ArgAnyNum(a, "画质", "quality", 6);
    const long long fRaw = ArgAnyNum(a, "帧率", "fps", 10);
    const long long sRaw = ArgAnyNum(a, "最大秒数", "max_seconds", g_gifMaxSec);
    if (qRaw <= 0) { *err = "画质 要给 1~10 的正整数 (0/负数不接受)"; return 400; }
    if (fRaw <= 0) { *err = "帧率 要给 1~15 的正整数 (0/负数不接受)"; return 400; }
    if (sRaw <= 0) { *err = "最大秒数 要给正数 (0/负数不接受; 下限 2 秒)"; return 400; }

    std::vector<std::string> clampNotes;
    int quality = (int)qRaw, fps = (int)fRaw, maxSec = (int)sRaw;
    bool secClamped = false;
    long long secAsked = sRaw;
    if (qRaw > 10) { quality = 10; clampNotes.push_back("画质 " + Num(qRaw) + " → 10 (合法上限 10)"); }
    if (fRaw > 15) { fps = 15; clampNotes.push_back("帧率 " + Num(fRaw) + " → 15 (合法上限 15)"); }
    if (sRaw > g_gifMaxSec) {
        secClamped = true;
        maxSec = g_gifMaxSec;
        clampNotes.push_back("最大秒数 " + Num(sRaw) + " → " + Num(maxSec) + " (插件配置上限)");
    }
    if (sRaw < 2) {
        maxSec = 2;
        clampNotes.push_back("最大秒数 " + Num(sRaw) + " → 2 (下限 2 秒)");
    }

    const std::string target = ArgAnyStr(a, "目标", "target", "");
    int targetKind = 0;
    if (target == "设置窗" || target == "settings") targetKind = 1;
    else if (target == "商城窗" || target == "market") targetKind = 2;
    else if (!target.empty() && target != "搜索窗" && target != "search") {
        *err = "目标 只认 搜索窗 / 设置窗 / 商城窗 (缺省 搜索窗)";
        return 400;
    }
    const XjsWindowToken windowToken = (XjsWindowToken)ArgAnyNum(a, "窗口", "window", 0);

    std::filesystem::path path;
    try {
        path = std::filesystem::path(
            std::u8string(reinterpret_cast<const char8_t*>(rawPath.data()),
                          reinterpret_cast<const char8_t*>(rawPath.data() + rawPath.size())));
    } catch (...) {
        *err = "保存路径 不是合法路径: " + rawPath;
        return 400;
    }
    if (path.filename().empty()) { *err = "保存路径 要给完整文件名, 不是目录: " + rawPath; return 400; }
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (ext != ".gif") path.replace_extension(".gif");
    if (path.has_parent_path()) {
        const std::filesystem::path parent = path.parent_path();
        if (!std::filesystem::exists(parent) || !std::filesystem::is_directory(parent)) {
            *err = "保存路径 的父目录不存在: " + parent.string() + " (先把目录建好, 本工具不代建)";
            return 400;
        }
    }
    if (std::filesystem::exists(path)) {
        *err = "保存路径 已存在, 绝不覆盖: " + path.string() + " (换个文件名)";
        return 400;
    }

    MaskSpec mask;
    MaskLayout lay;
    if (!MaskParse(a, &mask, err)) return 400;
    if (mask.any && !MaskBuild(mask, windowToken, targetKind, &lay, err)) return 400;

    std::string targetName = targetKind == 1 ? "设置窗" : (targetKind == 2 ? "商城窗" : "搜索窗");
    std::string probePng, probeErr;
    int pw = 0, ph = 0;
    if (!GrabWindowPng(windowToken, targetKind, &probePng, &pw, &ph, &probeErr)) {
        *err = probeErr.empty() ? "目标窗当前不可抓取, 先用 window_command 的 show 唤起后再录" : probeErr;
        return 400;
    }
    std::vector<uint8_t> probeRgba;
    int probeW = 0, probeH = 0;
    if (!DecodeRgba(probePng, &probeRgba, &probeW, &probeH, &probeErr)) {
        *err = probeErr.empty() ? "目标窗首帧解码失败" : probeErr;
        return 400;
    }
    if (probeW <= 0 || probeH <= 0) { *err = "目标窗尺寸异常, 先用 window_command 的 show 唤起后再录"; return 400; }
    pw = probeW;
    ph = probeH;

    int outW = kQualityWidth[quality - 1];
    if (outW > pw) outW = pw;
    if (outW < 1) outW = 1;
    int outH = (int)((long long)ph * outW / pw + 0.5);
    if (outH < 1) outH = 1;

    std::lock_guard<std::mutex> lk(g_mu);
    if (g_active) {
        if (!g_active->done.load()) {
            *err = "已有一段 GIF 正在录 (同一时刻只让一个客户端录), 先调 record_gif_stop 取件, 或等它到点自己收尾";
            return 403;
        }
        Finalize(std::move(g_active), nullptr);
    }

    auto s = std::make_unique<Session>();
    s->file = std::make_unique<GifFile>();
    std::string fileErr;
    if (!s->file->Open(path, &fileErr)) { *err = fileErr; return 400; }
    if (!s->file->WriteHeader(outW, outH)) {
        s->file->Close(nullptr);
        std::filesystem::remove(path);
        *err = "GIF 文件头写入失败";
        return 500;
    }
    s->windowToken = windowToken;
    s->targetKind = targetKind;
    s->targetName = targetName;
    s->quality = quality;
    s->fps = fps;
    s->maxSec = maxSec;
    s->outW = outW;
    s->outH = outH;
    s->pathUtf8 = U8(path);
    s->mask = lay;
    s->maskAny = mask.any;
    s->maskNote = lay.note;

    Session* raw = s.get();
    try {
        s->th = std::thread(RecorderMain, raw);
    } catch (...) {
        s->file->Close(nullptr);
        std::filesystem::remove(path);
        *err = "录制线程启动失败";
        return 500;
    }
    g_active = std::move(s);

    std::string j = "{\"会话成立\":true,\"目标窗\":" + J(targetName) +
        ",\"画质\":" + Num(quality) +
        ",\"输出宽\":" + Num(outW) +
        ",\"帧率\":" + Num(fps) +
        ",\"最大秒数\":" + Num(maxSec) +
        ",\"保存路径\":" + J(U8(path));
    if (mask.any) j += ",\"打码\":" + J(lay.note);
    if (!clampNotes.empty()) {
        j += ",\"钳位说明\":[";
        for (size_t i = 0; i < clampNotes.size(); ++i) {
            if (i) j += ",";
            j += J(clampNotes[i]);
        }
        j += "]";
    }
    if (secClamped) {
        j += ",\"秒数钳位\":{\"requested\":" + Num(secAsked) + ",\"applied\":" + Num(maxSec) +
             ",\"max\":" + Num(g_gifMaxSec) +
             ",\"说明\":" + J("最大秒数 超过插件配置「最大录制秒数」上限, 已就地钳到 " + Num(maxSec) +
                            " 秒; 到点自动收尾落盘, 不是只有这么多秒可录") + "}";
    }
    j += ",\"说明\":" + J("录制期间该文件已在逐步写入, 提前取件调 record_gif_stop; 到 " +
                         Num(maxSec) + " 秒会自动收尾, 不依赖你记得喊停") + "}";
    *out = j;
    return 200;
}

int GifStop(const Args& a, std::string* out, std::string* err)
{
    (void)a;
    LastResult r;
    bool hadActive = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_active) hadActive = true;
        else if (!g_hasLast) {
            *err = "现在没有正在录制的 GIF, 也没有最近一次结束的录制 —— 先调 record_gif_start 开录";
            return 404;
        }
        if (g_active) {
            g_active->stop.store(true);
            Finalize(std::move(g_active), &r);
        } else {
            r = g_last;
        }
    }
    std::string note;
    if (r.autoEnded) {
        note = "录制已在 " + Num(r.maxSec) + " 秒自动结束 (AI 没喊停, 到点已自己收尾落盘), "
               "这是那次录制的文件信息";
    } else if (!hadActive) {
        note = "上一次录制已经结束并收好尾, 这是那次录制的文件信息";
    } else {
        note = "已按 record_gif_stop 提前结束并取件, 文件已收尾";
    }
    if (r.hiddenSkipped > 0)
        note += "; 录制期间窗口被隐藏/抓帧失败导致的跳帧数已在 跳帧数/跳帧原因 里注明";
    *out = ResultJson(r, note);
    return 200;
}

void GifForceFinish()
{
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_active) {
        g_active->stop.store(true);
        Finalize(std::move(g_active), nullptr);
    }
}

void GifAllowStart()
{
    std::lock_guard<std::mutex> lk(g_mu);
    g_hasLast = false;
}
