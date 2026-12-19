#pragma once
/*
 * xjs_pdf_preview.h — PDF 首页预览的统一入口。
 *
 * 不把 PDF 渲染器绑进主程序：Linux 用 pdftoppm，macOS 用系统 qlmanage，
 * Windows 用 Shell 缩略图提供程序。任一后端不可用/渲染失败都返回空图，
 * 由预览服务落回普通文件信息卡，不伪造“已预览”。
 */
#include <QImage>
#include <QString>

namespace xjs {

bool IsPdfFile(const QString& path);

/* 渲染 PDF 第一页为位图；maxPx 是长边上限（0 = 后端默认 1600）。 */
QImage RenderPdfFirstPage(const QString& path, int maxPx = 1600);

} // namespace xjs
