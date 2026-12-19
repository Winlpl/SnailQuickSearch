#include "xjs_emf_preview.h"

#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>

#if defined(Q_OS_WIN)
#include <windows.h>
#endif

namespace xjs {
namespace {

#if defined(Q_OS_WIN)
/* EMF 的 rclFrame 是 0.01mm 物理框；没有有效物理框时退回创建时参考 DC 的
   设备像素 rclBounds。两者都没有就判失败，避免给一个 0×0 的占位图。 */
bool EmfFrameSize(const ENHMETAHEADER& hdr, double* w, double* h) {
    if (!w || !h) return false;
    const double fw = double(hdr.rclFrame.right) - double(hdr.rclFrame.left);
    const double fh = double(hdr.rclFrame.bottom) - double(hdr.rclFrame.top);
    if (fw > 0 && fh > 0) {
        /* 96dpi 下的物理像素；这里只用比例，换算不影响长宽比与缩放。 */
        *w = fw * 96.0 / 2540.0;
        *h = fh * 96.0 / 2540.0;
        return *w > 0 && *h > 0;
    }
    const double bw = double(hdr.rclBounds.right) - double(hdr.rclBounds.left);
    const double bh = double(hdr.rclBounds.bottom) - double(hdr.rclBounds.top);
    if (bw > 0 && bh > 0) {
        *w = bw;
        *h = bh;
        return true;
    }
    return false;
}
#endif

#if defined(Q_OS_LINUX)
/* Linux 没有系统 EMF 播放器；LibreOffice 能把 EMF 先转成单页 PDF，
   pdftoppm 再按目标像素渲染，和 PDF 预览共用一条后端。两者缺一即回落
   文件卡，不把 LibreOffice 变成硬依赖。独立 UserInstallation 避免和
   用户正在用的 LibreOffice 实例抢锁。 */
QImage RenderWithLibreOffice(const QString& path, int maxPx) {
    QString office = QStandardPaths::findExecutable(QStringLiteral("libreoffice"));
    if (office.isEmpty())
        office = QStandardPaths::findExecutable(QStringLiteral("soffice"));
    QString pdftoppm = QStandardPaths::findExecutable(QStringLiteral("pdftoppm"));
    if (pdftoppm.isEmpty() && QFileInfo::exists(QStringLiteral("/usr/bin/pdftoppm")))
        pdftoppm = QStringLiteral("/usr/bin/pdftoppm");
    if (office.isEmpty() || pdftoppm.isEmpty()) return {};

    QTemporaryDir outDir;
    QTemporaryDir profileDir;
    if (!outDir.isValid() || !profileDir.isValid()) return {};

    QProcess convert;
    convert.setProcessChannelMode(QProcess::SeparateChannels);
    convert.setStandardOutputFile(QProcess::nullDevice());
    convert.setStandardErrorFile(QProcess::nullDevice());
    convert.start(office, {QStringLiteral("-env:UserInstallation=") +
                               QUrl::fromLocalFile(profileDir.path()).toString(),
                           QStringLiteral("--headless"), QStringLiteral("--norestore"),
                           QStringLiteral("--convert-to"), QStringLiteral("pdf"),
                           QStringLiteral("--outdir"), outDir.path(), path});
    if (!convert.waitForStarted(3000)) return {};
    if (!convert.waitForFinished(15000)) {
        convert.kill();
        convert.waitForFinished(1000);
        return {};
    }
    const QStringList pdfs = QDir(outDir.path()).entryList({QStringLiteral("*.pdf")},
                                                          QDir::Files, QDir::Name);
    if (pdfs.isEmpty()) return {};

    const QString prefix = outDir.filePath(QStringLiteral("page"));
    QProcess render;
    render.setProcessChannelMode(QProcess::SeparateChannels);
    render.setStandardOutputFile(QProcess::nullDevice());
    render.setStandardErrorFile(QProcess::nullDevice());
    render.start(pdftoppm, {QStringLiteral("-f"), QStringLiteral("1"),
                            QStringLiteral("-l"), QStringLiteral("1"),
                            QStringLiteral("-singlefile"), QStringLiteral("-scale-to"),
                            QString::number(qBound(64, maxPx > 0 ? maxPx : 1600, 4096)),
                            QStringLiteral("-png"),
                            outDir.filePath(pdfs.first()), prefix});
    if (!render.waitForStarted(2000)) return {};
    if (!render.waitForFinished(12000)) {
        render.kill();
        render.waitForFinished(1000);
        return {};
    }
    if (render.exitStatus() != QProcess::NormalExit || render.exitCode() != 0) return {};
    return QImageReader(prefix + QStringLiteral(".png")).read();
}
#endif

} // namespace

bool IsEmfFile(const QString& pathOrName) {
    return QFileInfo(pathOrName).suffix().compare(QStringLiteral("emf"), Qt::CaseInsensitive) == 0;
}

QImage RenderEmfFirstPage(const QString& path, int maxPx) {
#if defined(Q_OS_WIN)
    if (path.isEmpty() || !QFileInfo::exists(path)) return {};
    const int limit = qBound(64, maxPx > 0 ? maxPx : 1600, 4096);

    HENHMETAFILE hemf = GetEnhMetaFileW(reinterpret_cast<LPCWSTR>(path.utf16()));
    if (!hemf) return {};

    ENHMETAHEADER hdr = {};
    const bool gotHeader = GetEnhMetaFileHeader(hemf, sizeof(hdr), &hdr) != 0;
    double srcW = 0;
    double srcH = 0;
    if (!gotHeader || !EmfFrameSize(hdr, &srcW, &srcH)) {
        DeleteEnhMetaFile(hemf);
        return {};
    }

    const double k = qMin(double(limit) / srcW, double(limit) / srcH);
    const int dstW = qMax(1, qRound(srcW * k));
    const int dstH = qMax(1, qRound(srcH * k));

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dstW;
    bmi.bmiHeader.biHeight = -dstH;   /* top-down，和 QImage 行序一致 */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP bmp = screen
                      ? CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0)
                      : nullptr;
    if (screen) ReleaseDC(nullptr, screen);

    QImage out;
    if (bmp && bits) {
        HDC mem = CreateCompatibleDC(nullptr);
        if (mem) {
            HGDIOBJ old = SelectObject(mem, bmp);
            HBRUSH white = CreateSolidBrush(RGB(255, 255, 255));
            if (white) {
                RECT rc{0, 0, dstW, dstH};
                FillRect(mem, &rc, white);
                DeleteObject(white);
            }
            SetGraphicsMode(mem, GM_ADVANCED);   /* 精确映射，避免 GDI 粗映射 */
            RECT rc{0, 0, dstW, dstH};
            const BOOL played = PlayEnhMetaFile(mem, hemf, &rc);
            SelectObject(mem, old);
            DeleteDC(mem);
            GdiFlush();
            if (played) {
                /* 32bpp BI_RGB 的 alpha 字节未定义；EMF 预览按白底不透明图处理。 */
                auto* px = static_cast<uchar*>(bits);
                for (int i = 0; i < dstW * dstH; ++i) px[i * 4 + 3] = 0xFF;
                const QImage view(px, dstW, dstH, dstW * 4, QImage::Format_RGB32);
                out = view.copy();
            }
        }
        DeleteObject(bmp);
    }
    DeleteEnhMetaFile(hemf);
    return out;
#elif defined(Q_OS_LINUX)
    if (path.isEmpty() || !QFileInfo::exists(path)) return {};
    return RenderWithLibreOffice(path, maxPx);
#else
    Q_UNUSED(path);
    Q_UNUSED(maxPx);
    return {};
#endif
}

} // namespace xjs
