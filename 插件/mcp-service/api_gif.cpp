/*
 * api_gif.cpp — GIF 录屏: GIF89a 流式编码器 + 单会话录制线程
 * ============================================================================
 * 两个工具 (record_gif_start / record_gif_stop) 的实现。**GIF 恒回文件路径,
 * 不做 base64 内嵌** —— 几 MB 的录像塞进文字里会烧穿上下文。
 *
 * 抓帧复用截图的 PrintWindow 后台路径 (api_common.h 的 GrabWindowBgra):
 *   AppendShotJson → GrabWindowPng 那条走宿主 window.capture, 一帧要编组到 UI
 *   线程、回的是 PNG、宿主对隐藏窗还会 SW_SHOWNOACTIVATE 临时亮一下。录制线程
 *   按帧率自己抓, 这三条都不能要; 于是复用它底下那条
 *   PrintWindow(PW_RENDERFULLCONTENT) → 32bpp DIB 的取帧配方, 跨线程安全、
 *   不激活窗口、不抢前台焦点、不临时亮窗 (截图降级直抓与宿主截帧同款)。
 *
 * 内存红线: **不攒帧**。每帧抓完当场缩放到目标宽、量化成 ≤256 色局部调色板、
 * LZW 编码成该帧的字节块; 与上一帧缩放后 RGB 逐像素比对, 相同就不写新帧,
 * 只把本帧间隔累加到待落帧的延迟上。内存里始终只有「当前帧 + 上一帧 +
 * 调色板/编码工作缓冲」, 峰值与录制时长无关。
 *
 * 单趟流式的关键 = **逐帧局部调色板**: median-cut 只看当前这一帧, 不需要先
 * 攒齐全段帧求全局调色板。不许"优化"回全局调色板。
 *
 * 落盘文件始终有效: 建文件时先写好文件头 + Netscape2.0 循环扩展 + trailer;
 * 每写一帧就覆盖掉旧 trailer 再补一个新的。任何时刻 (包括插件被禁用/宿主
 * 退出时强制收尾) 文件都是一个结构完整的 GIF, 不是半截流。
 *
 * 到点自动收尾由录制线程自己做 (QueryPerformanceCounter 稳态节拍), 不依赖
 * 调用方守约来喊 record_gif_stop; stop 只是"提前结束并取件"。
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "api_common.h"
#include "api_gif.h"
#include "api_mask.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

/* 画质 → 输出最大宽 (固定映射, 按窗口纵横比等比缩小, 禁止放大) */
const int kQualityWidth[10] = { 320, 480, 560, 640, 720, 800, 960, 1080, 1280, 1600 };

std::string J(const std::string& s) { return JStr(s); }
std::string Num(long long v) { return std::to_string(v); }

void Put16(std::vector<uint8_t>* b, int v)
{
    b->push_back((uint8_t)(v & 0xFF));
    b->push_back((uint8_t)((v >> 8) & 0xFF));
}

/* ---- GIF 文件: 单一句柄流式追加, 末尾恒有 0x3B ---- */
struct GifFile {
    HANDLE h = INVALID_HANDLE_VALUE;
    uint64_t end = 0;
    uint64_t trailerOff = 0;

    bool Open(const std::wstring& path, std::string* err)
    {
        h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            *err = (e == ERROR_FILE_EXISTS || e == ERROR_ALREADY_EXISTS)
                 ? "保存路径 已存在, 绝不覆盖别人的文件 (换个文件名)"
                 : "保存路径 无法创建 (路径/权限?): " + W2Utf8(path);
            return false;
        }
        return true;
    }

    bool WriteAt(uint64_t off, const void* p, DWORD n)
    {
        if (n == 0) return true;
        if (h == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER li;
        li.QuadPart = (LONGLONG)off;
        if (!SetFilePointerEx(h, li, NULL, FILE_BEGIN)) return false;
        DWORD put = 0;
        return WriteFile(h, p, n, &put, NULL) != FALSE && put == n;
    }

    bool WriteHeader(int w, int hh)
    {
        std::vector<uint8_t> b;
        const char sig[6] = { 'G', 'I', 'F', '8', '9', 'a' };
        for (int i = 0; i < 6; i++) b.push_back((uint8_t)sig[i]);
        Put16(&b, w);
        Put16(&b, hh);
        b.push_back(0xF0);   /* 2 色占位全局表 + 8bit 色分辨率; 真正颜色全在各帧局部表里 */
        b.push_back(0);      /* 背景色索引 */
        b.push_back(0);      /* 像素宽高比 */
        const uint8_t gct[6] = { 0, 0, 0, 255, 255, 255 };
        b.insert(b.end(), gct, gct + 6);
        /* Netscape2.0 Application Extension: 循环次数 0 = 无限循环 */
        const uint8_t ns[19] = {
            0x21, 0xFF, 0x0B, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0',
            0x03, 0x01, 0x00, 0x00, 0x00
        };
        b.insert(b.end(), ns, ns + 19);
        b.push_back(0x3B);   /* 空 GIF 也合法; 每写一帧会覆盖它再补新的 */
        if (!WriteAt(0, b.data(), (DWORD)b.size())) return false;
        end = b.size();
        trailerOff = end - 1;
        return true;
    }

    /* bytes = 一帧的完整字节 (GCE + 图像描述符 + 局部调色板 + LZW 数据), 不含 trailer。
       delayOffOut = 该帧 GCE 里 2 字节延迟字段的绝对文件偏移, 供后续去重帧回改延迟。
       既往帧的字节不会被挪动, 所以回改是安全的; 文件末尾恒有 0x3B。 */
    bool WriteFrame(const std::vector<uint8_t>& bytes, uint64_t* delayOffOut)
    {
        if (bytes.size() < 8 || !WriteAt(trailerOff, bytes.data(), (DWORD)bytes.size())) return false;
        const uint8_t tr = 0x3B;
        if (!WriteAt(trailerOff + bytes.size(), &tr, 1)) return false;
        if (delayOffOut) *delayOffOut = trailerOff + 4;
        end = trailerOff + bytes.size() + 1;
        trailerOff = end - 1;
        return true;
    }

    /* 静态画面期间不写新帧, 只把本帧间隔累加到上一帧的延迟上 */
    bool PatchDelay(uint64_t off, int units)
    {
        const uint8_t b[2] = { (uint8_t)(units & 0xFF), (uint8_t)((units >> 8) & 0xFF) };
        return WriteAt(off, b, 2);
    }

    void Close(long long* sizeOut)
    {
        if (sizeOut) *sizeOut = (long long)end;
        if (h != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz;
            if (sizeOut && GetFileSizeEx(h, &sz)) *sizeOut = (long long)sz.QuadPart;
            FlushFileBuffers(h);
            CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
        }
    }
};

/* ---- GIF 变体 LZW: min code size 8, 码长 9~12 位, clear/EOI, 255 字节子块 ----
 * 时序要点 (解码器比编码器慢一个词条): 增码长发生在「以当前码长写完最后一个
 * 码之后、插入新词条之前」; 字典满时先按当前码长发 clear 再复位。 */
struct LzwEncoder {
    std::vector<uint8_t> out;      /* 已打包好的 image data (子块 + 0x00 终止) */
    std::vector<uint8_t> pending;  /* 当前子块, 最多 255 字节 */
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
        acc |= code << accBits;      /* code ≤ 4095, accBits ≤ 7 → 19 位, uint32 装得下 */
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
        out.push_back(0x00);         /* 子块终止符 */
    }
    void Encode(const uint8_t* idx, size_t n)
    {
        dict.clear();
        dict.reserve(4096);
        Emit(256);                   /* clear */
        if (n == 0) { Emit(257); FinishBits(); return; }
        int ib = idx[0];
        for (size_t i = 1; i < n; ++i) {
            const int k = idx[i];
            const uint32_t key = ((uint32_t)ib << 8) | (uint32_t)k;
            auto it = dict.find(key);
            if (it != dict.end()) { ib = it->second; continue; }
            Emit((uint32_t)ib);
            if (nextCode == 4096) {
                Emit(256);           /* 字典满: 按当前码长发 clear */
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
        Emit(257);                   /* EOI */
        FinishBits();
    }
};

/* ---- median-cut 量化: 5bit/通道直方图 → ≤256 个盒子 → 帧级局部调色板 ----
 * 直方图固定 32768 桶, 与帧像素数无关; 每桶累加真实 RGB 之和, 盒子取加权平均色,
 * 桶 → 调色板下标做成 32768 项 LUT, 逐像素映射是 O(1)。 */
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

/* 一帧的 GIF 字节: GCE(disposal=1, 全帧不透明) + 描述符 + 256 色局部调色板 + LZW。
   GCE 的 2 字节延迟在 [4]/[5], 落帧时按累计毫秒改, 最少 1 个单位。 */
std::vector<uint8_t> BuildFrame(const std::vector<uint8_t>& rgb, int w, int hh)
{
    std::vector<uint8_t> b;
    const uint8_t gce[8] = { 0x21, 0xF9, 0x04, 0x04, 0x01, 0x00, 0x00, 0x00 };
    b.insert(b.end(), gce, gce + 8);
    b.push_back(0x2C);
    Put16(&b, 0); Put16(&b, 0);
    Put16(&b, w); Put16(&b, hh);
    b.push_back(0x87);           /* 局部调色板 256 色, 不隔行 */

    uint8_t pal[768];
    std::vector<uint8_t> idx;
    QuantizeRgb(rgb, &idx, pal);
    b.insert(b.end(), pal, pal + 768);
    b.push_back(0x08);           /* LZW min code size 8 */
    LzwEncoder lzw;
    lzw.Encode(idx.empty() ? nullptr : idx.data(), idx.size());
    b.insert(b.end(), lzw.out.begin(), lzw.out.end());
    return b;
}

int DelayUnits(long long ms)
{
    long long u = (ms + 5) / 10;   /* 累计毫秒换算成 1/100 秒, 四舍五入 */
    if (u < 1) u = 1;             /* 延迟不得为 0 */
    if (u > 65535) u = 65535;
    return (int)u;
}

/* ---- 缩放: StretchBlt HALFTONE 进内存 DC, 保持窗口纵横比 (调用方已定好目标宽高) ----
   32bpp bottom-up DIB section 两只, 源按行倒序灌入、目标按行倒序读出, 避免
   top-down DIB 在 HALFTONE 拉伸下的取向差异。BGRA → RGB 只取 B/G/R, 忽略 alpha。 */
bool ScaleBgraToRgb(const std::vector<uint8_t>& src, int sw, int sh,
                    int dw, int dh, std::vector<uint8_t>* rgb)
{
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return false;
    HDC screen = GetDC(NULL);
    if (!screen) return false;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    bi.bmiHeader.biWidth = sw;
    bi.bmiHeader.biHeight = sh;
    void* sbits = NULL;
    HBITMAP sbmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &sbits, NULL, 0);
    bi.bmiHeader.biWidth = dw;
    bi.bmiHeader.biHeight = dh;
    void* dbits = NULL;
    HBITMAP dbmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &dbits, NULL, 0);
    HDC sdc = CreateCompatibleDC(screen);
    HDC ddc = CreateCompatibleDC(screen);
    ReleaseDC(NULL, screen);

    bool ok = false;
    if (sbmp && dbmp && sdc && ddc && sbits && dbits &&
        src.size() >= (size_t)sw * (size_t)sh * 4) {
        uint8_t* sp = (uint8_t*)sbits;
        const size_t srow = (size_t)sw * 4;
        for (int y = 0; y < sh; ++y)
            std::memcpy(sp + (size_t)(sh - 1 - y) * srow, src.data() + (size_t)y * srow, srow);
        HGDIOBJ so = SelectObject(sdc, sbmp);
        HGDIOBJ doo = SelectObject(ddc, dbmp);
        SetStretchBltMode(ddc, HALFTONE);
        SetBrushOrgEx(ddc, 0, 0, NULL);
        ok = StretchBlt(ddc, 0, 0, dw, dh, sdc, 0, 0, sw, sh, SRCCOPY) != FALSE;
        GdiFlush();
        if (ok) {
            rgb->assign((size_t)dw * (size_t)dh * 3, 0);
            const uint8_t* dp = (const uint8_t*)dbits;
            const size_t drow = (size_t)dw * 4;
            for (int y = 0; y < dh; ++y) {
                const uint8_t* row = dp + (size_t)(dh - 1 - y) * drow;
                uint8_t* out = rgb->data() + (size_t)y * (size_t)dw * 3;
                for (int x = 0; x < dw; ++x) {
                    out[x * 3 + 0] = row[x * 4 + 2];   /* R */
                    out[x * 3 + 1] = row[x * 4 + 1];   /* G */
                    out[x * 3 + 2] = row[x * 4 + 0];   /* B */
                }
            }
        }
        SelectObject(sdc, so);
        SelectObject(ddc, doo);
    }
    if (sdc) DeleteDC(sdc);
    if (ddc) DeleteDC(ddc);
    if (sbmp) DeleteObject(sbmp);
    if (dbmp) DeleteObject(dbmp);
    return ok;
}

/* ---- 虚拟鼠标叠层 (宿主 ui.virtualMouse 快照; 任意线程可读) ----
   覆盖窗是独立置顶窗, PrintWindow 抓目标窗时不会带进它; 每帧向宿主读一次当前光标 RGBA 快照,
   按覆盖窗物理屏幕矩形与目标窗 GetWindowRect 换算到输出帧并做 alpha 混合。
   顺序固定: 抓帧缩放 → 打码 → 叠虚拟鼠标 → 去重/量化 —— 光标不会破坏打码, 也不会让去重误判画面没变。 */
bool DecodeBase64(const std::string& in, std::vector<uint8_t>* out)
{
    out->clear();
    out->reserve(in.size() * 3 / 4 + 3);
    uint32_t acc = 0;
    int bits = 0;
    for (unsigned char c : in) {
        if (c == '=') break;
        if (c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
        int v = -1;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        if (v < 0) return false;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out->push_back((uint8_t)((acc >> bits) & 0xFF));
        }
    }
    return true;
}

bool JArr4(const picojson::object& o, const char* key, double* v)
{
    auto it = o.find(key);
    if (it == o.end() || !it->second.is<picojson::array>()) return false;
    const auto& a = it->second.get<picojson::array>();
    if (a.size() < 4) return false;
    for (int i = 0; i < 4; ++i) {
        if (!a[(size_t)i].is<double>()) return false;
        v[i] = a[(size_t)i].get<double>();
    }
    return true;
}

void CompositeVirtualMouse(std::vector<uint8_t>& rgb, int outW, int outH,
                           int sw, int sh, HWND hwnd)
{
    if (!g_fnVirtMouse || !g_ctx || rgb.empty() || sw <= 0 || sh <= 0 || !IsWindow(hwnd)) return;
    thread_local std::vector<char> buf(1u << 20, 0);
    buf[0] = '\0';
    const int code = g_fnVirtMouse(g_ctx, "{\"op\":\"snapshot\"}", buf.data(), (int)buf.size());
    if (code <= 0) return;
    picojson::value v;
    const std::string text(buf.data(), (size_t)code);
    if (!picojson::parse(v, text).empty() || !v.is<picojson::object>()) return;
    const auto& o = v.get<picojson::object>();
    auto vis = o.find("可见");
    if (vis == o.end() || !vis->second.is<bool>() || !vis->second.get<bool>()) return;
    double rect[4] = {0, 0, 0, 0};
    if (!JArr4(o, "物理矩形", rect) || rect[2] <= 0.0 || rect[3] <= 0.0) return;
    auto iwIt = o.find("宽");
    auto ihIt = o.find("高");
    auto pxIt = o.find("像素");
    if (iwIt == o.end() || ihIt == o.end() || pxIt == o.end() ||
        !iwIt->second.is<double>() || !ihIt->second.is<double>() || !pxIt->second.is<std::string>())
        return;
    const int iw = (int)iwIt->second.get<double>();
    const int ih = (int)ihIt->second.get<double>();
    if (iw <= 0 || ih <= 0) return;
    thread_local std::vector<uint8_t> pix;
    if (!DecodeBase64(pxIt->second.get<std::string>(), &pix) ||
        pix.size() < (size_t)iw * (size_t)ih * 4)
        return;

    RECT tgt;
    if (!GetWindowRect(hwnd, &tgt)) return;
    const double sx = (double)outW / (double)sw;
    const double sy = (double)outH / (double)sh;
    const double ox = (rect[0] - (double)tgt.left) * sx;
    const double oy = (rect[1] - (double)tgt.top) * sy;
    const double dw = rect[2] * sx;
    const double dh = rect[3] * sy;
    if (dw <= 0.5 || dh <= 0.5) return;
    const int x0 = std::max(0, (int)std::floor(ox));
    const int y0 = std::max(0, (int)std::floor(oy));
    const int x1 = std::min(outW, (int)std::ceil(ox + dw));
    const int y1 = std::min(outH, (int)std::ceil(oy + dh));
    if (x1 <= x0 || y1 <= y0) return;

    for (int y = y0; y < y1; ++y) {
        const double vv = ((double)y + 0.5 - oy) / dh * (double)ih - 0.5;
        const int v0 = (int)std::floor(vv);
        const double fv = vv - (double)v0;
        const int r0 = std::clamp(v0, 0, ih - 1);
        const int r1 = std::clamp(v0 + 1, 0, ih - 1);
        for (int x = x0; x < x1; ++x) {
            const double uu = ((double)x + 0.5 - ox) / dw * (double)iw - 0.5;
            const int u0 = (int)std::floor(uu);
            const double fu = uu - (double)u0;
            const int c0 = std::clamp(u0, 0, iw - 1);
            const int c1 = std::clamp(u0 + 1, 0, iw - 1);
            const double w00 = (1.0 - fu) * (1.0 - fv);
            const double w10 = fu * (1.0 - fv);
            const double w01 = (1.0 - fu) * fv;
            const double w11 = fu * fv;
            const uint8_t* p00 = pix.data() + ((size_t)r0 * (size_t)iw + (size_t)c0) * 4;
            const uint8_t* p10 = pix.data() + ((size_t)r0 * (size_t)iw + (size_t)c1) * 4;
            const uint8_t* p01 = pix.data() + ((size_t)r1 * (size_t)iw + (size_t)c0) * 4;
            const uint8_t* p11 = pix.data() + ((size_t)r1 * (size_t)iw + (size_t)c1) * 4;
            const double a00 = (double)p00[3] / 255.0;
            const double a10 = (double)p10[3] / 255.0;
            const double a01 = (double)p01[3] / 255.0;
            const double a11 = (double)p11[3] / 255.0;
            const double a = w00 * a00 + w10 * a10 + w01 * a01 + w11 * a11;
            if (a <= 0.001) continue;
            /* 直通 alpha 图像先按 alpha 预乘再插值 (避免透明边缘发黑/发白), 最后与目标帧混合。 */
            const double pr = (w00 * ((double)p00[0] / 255.0) * a00 +
                               w10 * ((double)p10[0] / 255.0) * a10 +
                               w01 * ((double)p01[0] / 255.0) * a01 +
                               w11 * ((double)p11[0] / 255.0) * a11);
            const double pg = (w00 * ((double)p00[1] / 255.0) * a00 +
                               w10 * ((double)p10[1] / 255.0) * a10 +
                               w01 * ((double)p01[1] / 255.0) * a01 +
                               w11 * ((double)p11[1] / 255.0) * a11);
            const double pb = (w00 * ((double)p00[2] / 255.0) * a00 +
                               w10 * ((double)p10[2] / 255.0) * a10 +
                               w01 * ((double)p01[2] / 255.0) * a01 +
                               w11 * ((double)p11[2] / 255.0) * a11);
            uint8_t* dst = rgb.data() + ((size_t)y * (size_t)outW + (size_t)x) * 3;
            const double keep = 1.0 - a;
            const double rr = pr + ((double)dst[0] / 255.0) * keep;
            const double gg = pg + ((double)dst[1] / 255.0) * keep;
            const double bb = pb + ((double)dst[2] / 255.0) * keep;
            dst[0] = (uint8_t)std::clamp((int)std::lround(rr * 255.0), 0, 255);
            dst[1] = (uint8_t)std::clamp((int)std::lround(gg * 255.0), 0, 255);
            dst[2] = (uint8_t)std::clamp((int)std::lround(bb * 255.0), 0, 255);
        }
    }
}

/* ---- 会话状态 ---- */
struct GifResult {
    bool valid = false;
    bool autoEnded = false;
    std::string endReason;
    std::string skipReason;
    std::string pathUtf8;
    std::string targetName;
    double durationSec = 0;
    long long captured = 0;      /* 采集帧数 (成功抓到并缩放的帧, 含被去重的) */
    long long dupSkipped = 0;    /* 去重跳过数 */
    long long hiddenSkipped = 0; /* 因窗口隐藏/最小化跳过的帧数 */
    long long written = 0;       /* 实际写入帧数 */
    long long fileSize = 0;
    bool maskAny = false;        /* 本次要求了打码 */
    bool maskApprox = false;     /* 录制中窗口尺寸变了 → 已改为整窗打码 (画面不可读) */
    std::string maskNote;        /* 打码说明 (遮了哪些列 / 为什么是整窗) */
    int outW = 0, fps = 0, maxSec = 0, quality = 0;
};

struct GifSession {
    std::thread th;
    HANDLE hStop = NULL;
    std::atomic<bool> stopReq{ false };
    std::atomic<int> stopKind{ 0 };      /* 0=未停 1=提前取件 2=插件停用强制收尾 */
    std::atomic<bool> done{ false };
    std::atomic<long long> liveMs{ 0 };  /* 供"已有会话"现状查询, 免锁 */

    HWND hwnd = NULL;
    int outW = 0, outH = 0, fps = 0, maxSec = 0, quality = 0;
    XjsWindowToken windowToken = 0, targetKind = 0;
    std::wstring pathW;
    std::string pathUtf8, targetName;
    MaskLayout mask;                    /* 打码快照 (start 时取一次, 之后录制线程只读) */
    GifFile file;
    GifResult result;                   /* 录制线程收尾时写, join 之后才有人读 */
};

/* 只有一把锁: 护 g_active / g_last / g_hasLast / g_closing, 同时串行化
   start 与 stop/强制收尾的会话切换。录制线程**完全不碰这把锁** (它只写自己
   session 里的 result 和原子量), 所以在持锁期间 join 录制线程不会自锁。 */
std::mutex g_mu;
std::unique_ptr<GifSession> g_active;
GifResult g_last;
bool g_hasLast = false;
bool g_closing = false;   /* 插件停用/宿主退出后不再接受新会话 */

void RecorderMain(GifSession* s)
{
    LARGE_INTEGER qf;
    QueryPerformanceFrequency(&qf);
    const long long freq = qf.QuadPart > 0 ? qf.QuadPart : 1;
    LARGE_INTEGER q0;
    QueryPerformanceCounter(&q0);
    const long long startTick = q0.QuadPart;
    long long frameTicks = freq / (s->fps > 0 ? s->fps : 1);
    if (frameTicks < 1) frameTicks = 1;
    const long long maxTicks = (long long)s->maxSec * freq;

    GifResult& r = s->result;
    r.valid = true;
    r.pathUtf8 = s->pathUtf8;
    r.targetName = s->targetName;
    r.outW = s->outW; r.fps = s->fps; r.maxSec = s->maxSec; r.quality = s->quality;
    r.maskAny = s->mask.ok && !s->mask.rects.empty();
    r.maskNote = s->mask.note;

    std::vector<uint8_t> bgra, cur, prev, frameBytes;
    long long pendingMs = 0;      /* 自上一张已写帧起累计的毫秒 */
    long long lastTick = startTick;
    uint64_t lastDelayOff = 0;
    bool haveFrame = false;
    bool autoEnd = false;
    bool earlyGone = false;
    std::string skipReason;

    try {
        for (uint64_t i = 0; ; ++i) {
            /* i=0 不等待, 首帧当场抓; 之后按 QPC 稳态节拍走, 不累加漂移 */
            const long long target = startTick + (long long)(i * (uint64_t)frameTicks);
            LARGE_INTEGER qn;
            QueryPerformanceCounter(&qn);
            long long now = qn.QuadPart;
            if (target > now) {
                const DWORD ms = (DWORD)((target - now) * 1000 / freq);
                if (ms > 0) WaitForSingleObject(s->hStop, ms);
            }
            if (s->stopReq.load()) break;
            QueryPerformanceCounter(&qn);
            now = qn.QuadPart;
            const long long elapsedMs = (now - startTick) * 1000 / freq;
            s->liveMs.store(elapsedMs);
            if (now - startTick >= maxTicks) { autoEnd = true; break; }

            if (!IsWindow(s->hwnd)) { earlyGone = true; break; }
            if (!IsWindowVisible(s->hwnd) || IsIconic(s->hwnd)) {
                r.hiddenSkipped++;
                skipReason = "录制中目标窗被隐藏/最小化, 这些帧跳过 (不临时亮窗, 画面不抽搐)";
                pendingMs += (now - lastTick) * 1000 / freq;
                lastTick = now;
                if (haveFrame) s->file.PatchDelay(lastDelayOff, DelayUnits(pendingMs));
                continue;
            }

            int sw = 0, sh = 0;
            std::string capErr;
            bool grabbed = GrabWindowBgra(s->hwnd, &bgra, &sw, &sh, &capErr) &&
                           ScaleBgraToRgb(bgra, sw, sh, s->outW, s->outH, &cur);
            if (!grabbed && !haveFrame) {
                /* 首帧必写: 一次都没抓到也交一张纯黑帧, 保证输出仍是合法单帧 GIF */
                cur.assign((size_t)s->outW * (size_t)s->outH * 3, 0);
                grabbed = true;
                r.hiddenSkipped++;
                skipReason = "录制中有帧抓不到 (窗口正在重绘/被遮挡), 已跳过";
            }
            if (!grabbed) {
                r.hiddenSkipped++;
                skipReason = "录制中有帧抓不到 (窗口正在重绘/被遮挡), 已跳过";
                pendingMs += (now - lastTick) * 1000 / freq;
                lastTick = now;
                if (haveFrame) s->file.PatchDelay(lastDelayOff, DelayUnits(pendingMs));
                continue;
            }
            r.captured++;
            pendingMs += (now - lastTick) * 1000 / freq;
            lastTick = now;

            /* 打码: 必须在"逐像素比对去重 / 量化编码"之前做完 —— 写进文件的就是这时的像素。
               矩形来自 start 时的一次几何快照 (与渲染同源), 录制线程不编组 UI 线程。
               窗口尺寸变了 (用户拖窗/最大化) 时列位置按比例会失准: 宁可**整窗遮死**并如实
               回报, 也不让文件名顺着遮罩边缘漏出去 —— 漏隐私比画面难看严重得多。 */
            if (s->mask.ok && !s->mask.rects.empty()) {
                if (sw != s->mask.winW || sh != s->mask.winH) {
                    r.maskApprox = true;
                    MaskLayout all;
                    all.winW = s->mask.winW;
                    all.winH = s->mask.winH;
                    MaskRect full;
                    full.l = 0; full.t = 0;
                    full.r = (float)s->mask.winW;
                    full.b = (float)s->mask.winH;
                    all.rects.push_back(full);
                    MaskApplyPixels(cur.data(), s->outW, s->outH, 3, all);
                } else {
                    MaskApplyPixels(cur.data(), s->outW, s->outH, 3, s->mask);
                }
            }

            /* 虚拟鼠标: 独立覆盖窗不在目标窗的 PrintWindow 帧里, 每帧单独合成 (排在打码之后、去重之前)。 */
            CompositeVirtualMouse(cur, s->outW, s->outH, sw, sh, s->hwnd);

            /* 与上一帧缩放后 RGB 逐像素比对: 完全一致 = 不写新帧,
               把本帧间隔累加到上一帧的延迟上 (文件不增长, 大小跟着变化次数走) */
            const bool same = !prev.empty() && prev.size() == cur.size() &&
                              std::memcmp(prev.data(), cur.data(), cur.size()) == 0;
            if (same) {
                r.dupSkipped++;
                if (haveFrame) s->file.PatchDelay(lastDelayOff, DelayUnits(pendingMs));
                continue;
            }

            /* 画面变了: 先把上一帧的延迟定稿, 再当场量化/编码/追加这一帧 */
            if (haveFrame) s->file.PatchDelay(lastDelayOff, DelayUnits(pendingMs));
            frameBytes = BuildFrame(cur, s->outW, s->outH);
            uint64_t off = 0;
            if (!s->file.WriteFrame(frameBytes, &off)) { earlyGone = true; break; }
            lastDelayOff = off;
            haveFrame = true;             /* 首帧必写 */
            r.written++;
            pendingMs = 0;
            prev.swap(cur);
        }
    } catch (...) {
        r.endReason = "录制线程遇到异常, 已把已采到的帧收尾";
    }

    /* 收尾: 最后一帧的延迟补上尾段; 整段画面从未变过 = 合法单帧 GIF, 不算错误 */
    LARGE_INTEGER qe;
    QueryPerformanceCounter(&qe);
    const long long endTick = qe.QuadPart;
    pendingMs += (endTick - lastTick) * 1000 / freq;
    if (haveFrame) s->file.PatchDelay(lastDelayOff, DelayUnits(pendingMs));
    r.durationSec = (double)(endTick - startTick) / (double)freq;
    s->file.Close(&r.fileSize);
    r.autoEnded = autoEnd;
    r.skipReason = skipReason;
    if (r.endReason.empty()) {
        if (earlyGone) r.endReason = "窗口句柄失效, 已提前收尾";
        else if (autoEnd) r.endReason = "到点自动收尾";
        else if (s->stopKind.load() == 2) r.endReason = "插件停用/宿主退出, 已强制收尾";
        else r.endReason = "record_gif_stop 提前取件";
    }
    s->done.store(true);
}

/* 摘走会话、等录制线程把最后一帧写完并关文件、把结果记成「最近一次会话」。
   等 join 时不持锁 —— 录制线程不碰 g_mu, 也不会编组回 UI 线程。 */
/* 收尾一个会话: 请求停采集 → 等录制线程把最后一帧写完并关文件 → 结果记成
   「最近一次会话」(只留最近一次, 再往前的不追)。调用方持有 g_mu; 录制线程
   不碰 g_mu 也不编组回 UI 线程, 所以这里 join 既不自锁也不会卡界面线程。 */
void FinalizeLocked(std::unique_ptr<GifSession> mine, int stopKind, GifResult* out)
{
    g_closing = g_closing || (stopKind == 2);
    if (!mine) { if (out && g_hasLast) *out = g_last; return; }
    mine->stopKind.store(stopKind);
    mine->stopReq.store(true);
    if (mine->hStop) SetEvent(mine->hStop);
    if (mine->th.joinable()) mine->th.join();
    if (mine->hStop) { CloseHandle(mine->hStop); mine->hStop = NULL; }
    if (mine->result.valid) { g_last = mine->result; g_hasLast = true; }
    if (out) *out = g_last;
}

/* ---- 目标窗句柄解析 (UI 线程作业, 只调一次) ----
   三类窗统一口径: 宿主 state 给窗口矩形/可见/最小化/名称, 再在同进程 EnumWindows
   里按矩形认回 HWND。Qt 原生类名随版本变化, 一律不参与匹配。全程只读,
   绝不 ShowWindow/SetForegroundWindow。 */
struct HwndPick { RECT want; HWND found; DWORD pid; };

BOOL CALLBACK EnumByRect(HWND h, LPARAM lp)
{
    HwndPick* p = (HwndPick*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != p->pid) return TRUE;
    RECT r;
    if (!GetWindowRect(h, &r)) return TRUE;
    if (std::abs((long long)r.left - p->want.left) <= 16 &&
        std::abs((long long)r.top - p->want.top) <= 16 &&
        std::abs((long long)r.right - p->want.right) <= 16 &&
        std::abs((long long)r.bottom - p->want.bottom) <= 16) {
        p->found = h;
        return FALSE;
    }
    return TRUE;
}

/* 托盘/最小化/隐藏 的统一拒绝措辞 (start 就要把丑话说完, 绝不逐帧亮窗) */
const char* kHiddenHint =
    "目标窗现在在托盘/最小化/隐藏, 录不了: 先用 window_command 的 show 唤起它 "
    "(设置窗用 settings_window 打开、商城窗用 market_window 打开), 再调 record_gif_start; "
    "录制过程不会逐帧临时亮窗 (截图能闪一下, 录像里就是画面抽搐)";

/* 非主窗令牌: window.state 是 UI-only 宿主 API, 只在 UI 线程编组**一次**拿窗口矩形,
   再按矩形 + 类名认回 HWND。out = "<hwnd 十进制>\n<目标窗名>"。
   er = 人话失败原因; 返回 0 = 成功。 */
int ResolveTokenJob(XjsWindowToken windowToken, std::string* out, std::string* er)
{
    if (!g_fnWinState) {
        *er = "窗口 令牌不是 0 时需要宿主的 window.state 扩展 API, 当前宿主太旧; 录像请用 窗口=0 (主窗)";
        return -1;
    }
    std::string st;
    const int code = HostBufCall([windowToken](char* b, int c) {
        return g_fnWinState(g_ctx, (XjsWindowToken)windowToken, b, c);
    }, &st);
    if (code < 0) { *er = std::string("window.state 取窗口失败: ") + HostErrText(code); return -1; }
    picojson::value v;
    if (picojson::parse(v, st).empty() && v.is<picojson::object>()) {
        const picojson::object& o = v.get<picojson::object>();
        std::string name;
        auto nit = o.find("名称");
        if (nit == o.end()) nit = o.find("name");
        if (nit != o.end() && nit->second.is<std::string>()) name = nit->second.get<std::string>();
        auto rit = o.find("窗口矩形");
        if (rit == o.end()) rit = o.find("window_rect");
        if (rit != o.end() && rit->second.is<picojson::array>() &&
            rit->second.get<picojson::array>().size() >= 4) {
            const picojson::array& a = rit->second.get<picojson::array>();
            RECT want;
            want.left = a[0].is<double>() ? (LONG)a[0].get<double>() : 0;
            want.top = a[1].is<double>() ? (LONG)a[1].get<double>() : 0;
            want.right = a[2].is<double>() ? (LONG)a[2].get<double>() : 0;
            want.bottom = a[3].is<double>() ? (LONG)a[3].get<double>() : 0;
            HwndPick pick = { want, NULL, GetCurrentProcessId() };
            EnumWindows(EnumByRect, (LPARAM)&pick);
            if (pick.found && IsWindowVisible(pick.found) && !IsIconic(pick.found)) {
                if (name.empty()) name = "搜索窗";
                *out = std::to_string((unsigned long long)(UINT_PTR)pick.found) + "\n" + name;
                return 0;
            }
        }
    }
    *er = kHiddenHint;
    return -1;
}

/* 设置窗 / 商城窗: 宿主 state 回给窗口矩形, 本进程内按矩形认回 HWND。
   Qt 宿主两个单例的类名也是 Qt683QWindowIcon, 不能再按旧原生类名找。 */
int ResolveAuxJob(int targetKind, std::string* out, std::string* er)
{
    const XjsApiSettingsWindow setFn = g_fnSetWin;
    const XjsApiMarketWindow mkFn = g_fnMkWin;
    if (targetKind == 1 && !setFn) { *er = "设置窗操作要宿主的 settings.window API"; return -1; }
    if (targetKind == 2 && !mkFn) { *er = "商城窗操作要宿主的 market.window API"; return -1; }
    std::string st;
    const int code = HostBufCall([targetKind, setFn, mkFn](char* b, int c) {
        return targetKind == 1 ? setFn(g_ctx, "state", nullptr, b, c)
                               : mkFn(g_ctx, "state", nullptr, b, c);
    }, &st);
    if (code < 0) { *er = std::string("辅助窗 state 失败: ") + HostErrText(code); return -1; }
    picojson::value v;
    if (picojson::parse(v, st).empty() && v.is<picojson::object>()) {
        const picojson::object& o = v.get<picojson::object>();
        auto oit = o.find("打开");
        if (oit == o.end() || !oit->second.is<bool>() || !oit->second.get<bool>()) {
            *er = targetKind == 1 ? "设置窗还没打开" : "插件商城窗还没打开";
            return -1;
        }
        auto rit = o.find("窗口矩形");
        if (rit != o.end() && rit->second.is<picojson::array>() &&
            rit->second.get<picojson::array>().size() >= 4) {
            const picojson::array& a = rit->second.get<picojson::array>();
            RECT want;
            want.left = a[0].is<double>() ? (LONG)a[0].get<double>() : 0;
            want.top = a[1].is<double>() ? (LONG)a[1].get<double>() : 0;
            want.right = a[2].is<double>() ? (LONG)a[2].get<double>() : 0;
            want.bottom = a[3].is<double>() ? (LONG)a[3].get<double>() : 0;
            HwndPick pick = { want, NULL, GetCurrentProcessId() };
            EnumWindows(EnumByRect, (LPARAM)&pick);
            if (pick.found && IsWindowVisible(pick.found) && !IsIconic(pick.found)) {
                *out = std::to_string((unsigned long long)(UINT_PTR)pick.found) + "\n" +
                       (targetKind == 1 ? "设置窗" : "商城窗");
                return 0;
            }
        }
    }
    *er = kHiddenHint;
    return -1;
}

/* ---- 回执 ---- */
std::string Sec(double v)
{
    char b[40];
    sprintf_s(b, sizeof(b), "%.2f", v);
    return std::string(b);
}

std::string ResultJson(const GifResult& r, const std::string& note)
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
    if (r.maskAny || r.maskApprox) {
        j += ",\"打码\":" + J(r.maskNote);
        if (r.maskApprox)
            j += ",\"打码整窗兜底\":true"
                 ",\"打码兜底说明\":" + J("录制期间窗口尺寸变了 (宽高与开录时不同), 列位置按比例会失准 —— "
                                          "已从那一刻起整窗打码: 画面不可读, 但绝不漏文件名。要能看清画面请按原窗口尺寸重录");
    }
    j += ",\"说明\":" + J(note) + "}";
    return j;
}

}   /* namespace */

/* ==================== 对外入口 ==================== */
int GifStart(const Args& a, std::string* out, std::string* err)
{
    /* 闸门: 与「允许截图落盘」「允许改磁盘」分开的一道独立闸, 默认关 */
    if (!g_gifSaveAllow) {
        *err = "GIF 录屏落盘要在 设置-插件-MCP 服务 打开「允许 GIF 录屏落盘」(默认关; "
               "录像是一段时间的连续画面, 比单帧截图敏感, 所以与「允许截图落盘」"
               "「允许改磁盘」各自独立), 关着不写任何文件";
        return 403;
    }

    const std::string rawPath = ArgAnyStr(a, "保存路径", "save_path", "");
    if (rawPath.empty()) { *err = "保存路径 必填 (GIF 恒回文件路径, 不内嵌 base64)"; return 400; }

    /* 参数: 负数/零直接拒绝; 越界钳到合法区间并在回执明说 */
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

    /* 路径: 照截图规矩强制 .gif; 已存在 / 父目录不存在 = 拒绝 (不代建目录) */
    std::wstring fx = NormalizePath(Utf8ToW(rawPath));
    if (fx.empty() || fx.back() == L'\\' || fx.back() == L'/') {
        *err = "保存路径 要给完整文件名, 不是目录: " + rawPath;
        return 400;
    }
    const size_t slash = fx.find_last_of(L"\\/");
    const size_t dot = fx.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) fx += L".gif";
    else if (_wcsicmp(fx.c_str() + dot + 1, L"gif") != 0) fx = fx.substr(0, dot + 1) + L"gif";
    if (slash != std::wstring::npos && slash > 0) {
        const std::wstring parent = fx.substr(0, slash);
        const DWORD attr = GetFileAttributesW(parent.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            *err = "保存路径 的父目录不存在: " + W2Utf8(parent) + " (先把目录建好, 本工具不代建)";
            return 400;
        }
    }
    if (GetFileAttributesW(fx.c_str()) != INVALID_FILE_ATTRIBUTES) {
        *err = "保存路径 已存在, 绝不覆盖: " + W2Utf8(fx) + " (换个文件名)";
        return 400;
    }

    /* 目标窗解析: 搜索窗（含窗口=0 的主窗）走 window.state；设置窗/商城窗走各自 state。
       Qt 宿主的原生类名随 Qt 版本变化（Qt683QWindowIcon），不能写死类名；一律由宿主给
       窗口矩形，再按矩形 + 同进程认回 HWND。 */
    HWND hw = NULL;
    std::string targetName;
    {
        std::string resolved, resolveErr;
        const bool ok = UiPost("gif.resolve",
            [targetKind, windowToken](std::string* o, std::string* er) -> int {
                return targetKind == 0 ? ResolveTokenJob(windowToken, o, er)
                                       : ResolveAuxJob(targetKind, o, er);
            }, 4000, &resolved, &resolveErr);
        if (!ok) {
            *err = resolveErr.empty() ? "定位目标窗超时 (界面线程忙), 稍后重试" : resolveErr;
            return 400;
        }
        const size_t nl = resolved.find('\n');
        if (nl == std::string::npos) { *err = "定位目标窗失败"; return 400; }
        hw = (HWND)(UINT_PTR)strtoull(resolved.substr(0, nl).c_str(), NULL, 10);
        targetName = resolved.substr(nl + 1);
    }
    if (!hw || !IsWindow(hw) || !IsWindowVisible(hw) || IsIconic(hw)) {
        *err = kHiddenHint;   /* 托盘/最小化/隐藏: 直接拒绝, 不逐帧 SW_SHOWNOACTIVATE 闪现 */
        return 400;
    }

    /* 打码 (2026-11-12): 与截图同一口径 —— 参数写错宁可不开录, 也不录一段
       "以为遮了、其实文件名还在"的像。几何在这里取一次 (HTTP 工作线程编组 UI 线程),
       录制线程此后只读这份快照, 不碰 UI。 */
    MaskSpec mask;
    MaskLayout lay;
    if (!MaskParse(a, &mask, err)) return 400;
    if (mask.any && !MaskBuild(mask, windowToken, targetKind, &lay, err)) return 400;

    RECT rc;
    if (!GetWindowRect(hw, &rc) || rc.right <= rc.left || rc.bottom <= rc.top) {
        *err = "目标窗尺寸异常, 先用 window_command 的 show 唤起后再录";
        return 400;
    }
    /* 打码几何必须来自"真正要录的那一扇窗": 窗口=0 在这两条路径上的含义不一样 —— 截图/宿主
       capture 用令牌 0 = 主窗, 录像用的是"可见且未最小化的搜索窗里面积最大者"。多开时可能是
       两扇不同的窗, 拿错几何就是遮在别处 (文件名照样漏出去), 所以宁可当场拒绝也不含糊开录。 */
    if (mask.any && !lay.rects.empty() && lay.scrR > lay.scrL &&
        (std::abs((long long)rc.left - lay.scrL) > 2 ||
         std::abs((long long)rc.top - lay.scrT) > 2 ||
         std::abs((long long)rc.right - lay.scrR) > 2 ||
         std::abs((long long)rc.bottom - lay.scrB) > 2)) {
        *err = "打码几何取到的是另一扇窗 (多开时 窗口=0 在录像选窗与 layout 取窗的规则不同); "
               "改用 list_windows 里的具体 窗口 令牌重试, 或明确去掉 打码 (那样录像里会有真实文件名)";
        return 400;
    }
    const int sw = rc.right - rc.left, sh = rc.bottom - rc.top;
    int outW = kQualityWidth[quality - 1];
    if (outW > sw) outW = sw;                       /* 禁止放大 */
    if (outW < 1) outW = 1;
    int outH = (int)((long long)sh * outW / sw + 0.5);
    if (outH < 1) outH = 1;

    /* 会话安置只在这一把锁里做: 已有会话 = 拒绝并给出现状; 刚自己到点结束的
       旧会话顺手收进最近会话 (再往前的不追); 校验全过才建文件并起线程。 */
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_closing) { *err = "插件正在停用, 不再接受新的录制会话"; return 403; }
    if (g_active) {
        if (!g_active->done.load()) {
            GifSession* c = g_active.get();
            const double el = (double)c->liveMs.load() / 1000.0;
            double left = (double)c->maxSec - el;
            if (left < 0) left = 0;
            char eb[64], lb[64];
            sprintf_s(eb, sizeof(eb), "%.1f", el);
            sprintf_s(lb, sizeof(lb), "%.1f", left);
            *err = "已有一段 GIF 正在录 (同一时刻只让一个客户端录): 目标窗=" + c->targetName +
                   ", 画质=" + Num(c->quality) + " (输出宽 " + Num(c->outW) + ")" +
                   ", 帧率=" + Num(c->fps) + ", 已录 " + eb + " 秒, 还剩 " + lb +
                   " 秒自动收尾; 先调 record_gif_stop 取件, 或等它到点自己收尾";
            return 403;
        }
        std::unique_ptr<GifSession> old = std::move(g_active);
        if (old->th.joinable()) old->th.join();
        if (old->hStop) CloseHandle(old->hStop);
        if (old->result.valid) { g_last = old->result; g_hasLast = true; }
    }

    /* 校验全过 → 直接以最终路径建文件流式写入; CREATE_NEW 是绝不覆盖的原子保证 */
    auto s = std::make_unique<GifSession>();
    std::string fileErr;
    if (!s->file.Open(fx, &fileErr)) { *err = fileErr; return 400; }
    if (!s->file.WriteHeader(outW, outH)) {
        s->file.Close(nullptr);
        DeleteFileW(fx.c_str());
        *err = "GIF 文件头写入失败";
        return 500;
    }
    s->hwnd = hw;
    s->outW = outW; s->outH = outH; s->fps = fps; s->maxSec = maxSec; s->quality = quality;
    s->windowToken = windowToken; s->targetKind = targetKind;
    s->pathW = fx; s->pathUtf8 = W2Utf8(fx); s->targetName = targetName;
    s->mask = lay;
    s->hStop = CreateEventW(NULL, TRUE, FALSE, NULL);

    GifSession* raw = s.get();
    try {
        s->th = std::thread(RecorderMain, raw);
    } catch (...) {
        s->file.Close(nullptr);
        DeleteFileW(fx.c_str());
        *err = "录制线程启动失败";
        return 500;
    }
    g_active = std::move(s);

    /* 会话成立: start 立即回执, 不阻塞; 调用方把这次 start 本身取消也不影响会话
       (会话是进程级的, 不挂在请求上; RunTool 的 CancelScope 管的是长查询轮询) */
    std::string j = "{\"会话成立\":true,\"目标窗\":" + J(targetName) +
        ",\"画质\":" + Num(quality) +
        ",\"输出宽\":" + Num(outW) +
        ",\"帧率\":" + Num(fps) +
        ",\"最大秒数\":" + Num(maxSec) +
        ",\"保存路径\":" + J(W2Utf8(fx));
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
    GifResult r;
    bool hadActive = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_active) hadActive = true;
        else if (!g_hasLast) {
            *err = "现在没有正在录制的 GIF, 也没有最近一次结束的录制 —— 先调 record_gif_start 开录";
            return 404;
        }
        FinalizeLocked(std::move(g_active), 1, &r);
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
        note += "; 录制期间窗口被隐藏导致的跳帧数已在 跳帧数/跳帧原因 里注明";
    if (r.endReason.find("句柄失效") != std::string::npos)
        note += "; 窗口句柄失效, 已提前收尾 (能收多少收多少)";
    *out = ResultJson(r, note);
    return 200;
}

void GifForceFinish()
{
    /* 禁用/卸载/宿主退出: 能收多少收多少, 落盘文件必须始终有效。
       录制线程不碰 g_mu 也不编组回 UI 线程, 这里 join 不会与界面线程互相等。 */
    std::lock_guard<std::mutex> lk(g_mu);
    FinalizeLocked(std::move(g_active), 2, nullptr);
}

void GifAllowStart()
{
    /* Init/重新启用: 上一轮强制收尾留下的停用标记清掉 (录制会话本身不跨轮存活) */
    std::lock_guard<std::mutex> lk(g_mu);
    g_closing = false;
}
