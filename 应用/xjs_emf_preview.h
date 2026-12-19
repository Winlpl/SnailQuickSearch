#pragma once

#include <QImage>
#include <QString>

namespace xjs {

/* 增强元文件（EMF）第一页。Windows 用 GDI 播放；Linux 在装有
   LibreOffice + pdftoppm 时转 PDF 再渲染，缺失即返回空图让预览落文件卡；
   其他平台没有对应后端，同样返回空图。WMF 不在这里处理：头部没有可靠 bbox。 */
bool IsEmfFile(const QString& pathOrName);
QImage RenderEmfFirstPage(const QString& path, int maxPx);

} // namespace xjs
