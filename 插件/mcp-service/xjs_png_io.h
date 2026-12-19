/*
 * xjs_png_io.h — 非 Windows 构建的 PNG 解码/编码小接缝
 *
 * Linux 上的 Qt 运行时可能没有部署 imageformats/libqpng.so，QImage 无法读写 PNG。
 * 本接缝直接使用 libpng 的 simplified API，只做 RGBA8888 的往返：
 *   - 宿主 window.capture / settings.capture / market.capture 回的是 PNG；
 *   - 打码与 GIF 录制都需要先拿到像素，再重新编码 PNG 或写 GIF。
 * Windows 走 GDI+，不经过这里。
 */
#ifndef XJS_PNG_IO_H
#define XJS_PNG_IO_H

#include <cstdint>
#include <string>
#include <vector>

/* PNG 字节 → RGBA8888（行优先，alpha 恒有）。失败 = false + err（不返回半张图）。 */
bool PngDecodeRgba(const std::string& png, int* w, int* h,
                   std::vector<uint8_t>* rgba, std::string* err);

/* RGBA8888 → PNG 字节。失败 = false + err。 */
bool PngEncodeRgba(int w, int h, const std::vector<uint8_t>& rgba,
                   std::string* png, std::string* err);

#endif /* XJS_PNG_IO_H */
