#include "xjs_png_io.h"

#include <png.h>

#include <cstring>

bool PngDecodeRgba(const std::string& png, int* w, int* h,
                   std::vector<uint8_t>* rgba, std::string* err)
{
    if (!w || !h || !rgba) return false;
    if (png.empty()) {
        if (err) *err = "PNG 为空";
        return false;
    }

    png_image image;
    std::memset(&image, 0, sizeof(image));
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&image, png.data(), png.size())) {
        if (err) *err = std::string("PNG 解码失败: ") + (image.message[0] ? image.message : "未知格式");
        return false;
    }
    image.format = PNG_FORMAT_RGBA;
    std::vector<uint8_t> pixels(PNG_IMAGE_SIZE(image));
    if (!png_image_finish_read(&image, nullptr, pixels.data(), 0, nullptr)) {
        if (err) *err = std::string("PNG 解码失败: ") + (image.message[0] ? image.message : "数据不完整");
        png_image_free(&image);
        return false;
    }
    *w = (int)image.width;
    *h = (int)image.height;
    rgba->swap(pixels);
    png_image_free(&image);
    return true;
}

bool PngEncodeRgba(int w, int h, const std::vector<uint8_t>& rgba,
                   std::string* png, std::string* err)
{
    if (!png || w <= 0 || h <= 0) return false;
    if (rgba.size() < (size_t)w * (size_t)h * 4) {
        if (err) *err = "PNG 编码: RGBA 缓冲区不足";
        return false;
    }

    png_image image;
    std::memset(&image, 0, sizeof(image));
    image.version = PNG_IMAGE_VERSION;
    image.width = (png_uint_32)w;
    image.height = (png_uint_32)h;
    image.format = PNG_FORMAT_RGBA;

    size_t size = 0;
    if (!png_image_write_to_memory(&image, nullptr, &size, 0, rgba.data(), 0, nullptr)) {
        if (err) *err = std::string("PNG 编码失败: ") + (image.message[0] ? image.message : "无法估算大小");
        return false;
    }
    png->resize(size);
    if (!png_image_write_to_memory(&image, png->empty() ? nullptr : &(*png)[0], &size, 0,
                                   rgba.data(), 0, nullptr)) {
        if (err) *err = std::string("PNG 编码失败: ") + (image.message[0] ? image.message : "写入失败");
        png->clear();
        return false;
    }
    png->resize(size);
    return true;
}
