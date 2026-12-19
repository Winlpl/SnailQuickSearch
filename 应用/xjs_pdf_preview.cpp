#include "xjs_pdf_preview.h"

#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>

#if defined(Q_OS_WIN)
#include <windows.h>
#include <objbase.h>

#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.UI.h>
#include <winrt/base.h>

#include <memory>
#include <vector>
#endif

namespace xjs {
namespace {

QImage LoadPng(const QString& path) {
    QImageReader reader(path);
    return reader.read();
}

#if defined(Q_OS_LINUX)
QImage RenderWithPdftoppm(const QString& path, int maxPx) {
    QString exe = QStandardPaths::findExecutable(QStringLiteral("pdftoppm"));
    if (exe.isEmpty() && QFileInfo::exists(QStringLiteral("/usr/bin/pdftoppm")))
        exe = QStringLiteral("/usr/bin/pdftoppm");
    if (exe.isEmpty()) return {};
    QTemporaryDir tmp;
    if (!tmp.isValid()) return {};
    const QString prefix = tmp.filePath(QStringLiteral("page"));
    QProcess p;
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start(exe, {QStringLiteral("-f"), QStringLiteral("1"),
                  QStringLiteral("-l"), QStringLiteral("1"),
                  QStringLiteral("-singlefile"), QStringLiteral("-scale-to"),
                  QString::number(maxPx > 0 ? maxPx : 1600),
                  QStringLiteral("-png"), path, prefix});
    if (!p.waitForStarted(2000)) return {};
    if (!p.waitForFinished(12000)) {
        p.kill();
        p.waitForFinished(1000);
        return {};
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) return {};
    return LoadPng(prefix + QStringLiteral(".png"));
}
#endif

#if defined(Q_OS_MACOS)
QImage RenderWithQuickLook(const QString& path, int maxPx) {
    const QString exe = QStringLiteral("/usr/bin/qlmanage");
    if (!QFileInfo::exists(exe)) return {};
    QTemporaryDir tmp;
    if (!tmp.isValid()) return {};
    QProcess p;
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start(exe, {QStringLiteral("-t"), QStringLiteral("-s"),
                  QString::number(maxPx > 0 ? maxPx : 1600),
                  QStringLiteral("-o"), tmp.path(), path});
    if (!p.waitForStarted(2000)) return {};
    if (!p.waitForFinished(12000)) {
        p.kill();
        p.waitForFinished(1000);
        return {};
    }
    /* qlmanage 的退出码在部分系统上即使已生成缩略图也会非 0，按产物判断。 */
    const QStringList pngs = QDir(tmp.path()).entryList({QStringLiteral("*.png")},
                                                       QDir::Files, QDir::Name);
    return pngs.isEmpty() ? QImage() : LoadPng(QDir(tmp.path()).filePath(pngs.first()));
}
#endif

#if defined(Q_OS_WIN)
/* WinRT 异步等待：Completed 回调置事件 + 限时等待，超时取消；不裸 get()，
   否则损坏/超大 PDF 可能把预览工作线程永久挂住（参照原生后端 8 秒总超时）。
   事件用 shared_ptr 持有，回调即使晚于超时返回也不会碰到已关闭的 HANDLE。 */
template <typename T>
bool WaitWinRtOp(winrt::Windows::Foundation::IAsyncOperation<T> op, DWORD timeoutMs, T* out) {
    if (!out) return false;
    std::shared_ptr<void> ev(CreateEventW(nullptr, TRUE, FALSE, nullptr),
                             [](void* h) { if (h) CloseHandle(static_cast<HANDLE>(h)); });
    if (!ev.get()) return false;
    try {
        op.Completed([ev](const winrt::Windows::Foundation::IAsyncOperation<T>&,
                          winrt::Windows::Foundation::AsyncStatus) {
            SetEvent(static_cast<HANDLE>(ev.get()));
        });
    } catch (...) {
        return false;
    }
    const DWORD wait = WaitForSingleObject(static_cast<HANDLE>(ev.get()), timeoutMs);
    if (wait != WAIT_OBJECT_0) {
        if (wait == WAIT_TIMEOUT) {
            try { op.Cancel(); } catch (...) {}
        }
        return false;
    }
    try {
        if (op.Status() == winrt::Windows::Foundation::AsyncStatus::Completed) {
            *out = op.GetResults();
            return true;
        }
    } catch (...) {}
    return false;
}

bool WaitWinRtAction(winrt::Windows::Foundation::IAsyncAction op, DWORD timeoutMs) {
    std::shared_ptr<void> ev(CreateEventW(nullptr, TRUE, FALSE, nullptr),
                             [](void* h) { if (h) CloseHandle(static_cast<HANDLE>(h)); });
    if (!ev.get()) return false;
    try {
        op.Completed([ev](const winrt::Windows::Foundation::IAsyncAction&,
                          winrt::Windows::Foundation::AsyncStatus) {
            SetEvent(static_cast<HANDLE>(ev.get()));
        });
    } catch (...) {
        return false;
    }
    const DWORD wait = WaitForSingleObject(static_cast<HANDLE>(ev.get()), timeoutMs);
    if (wait != WAIT_OBJECT_0) {
        if (wait == WAIT_TIMEOUT) {
            try { op.Cancel(); } catch (...) {}
        }
        return false;
    }
    try {
        return op.Status() == winrt::Windows::Foundation::AsyncStatus::Completed;
    } catch (...) {
        return false;
    }
}

/*
 * Windows 10/11 自带 Windows.Data.Pdf 渲染器；比 Shell 缩略图可靠 ——
 * 后者在未安装 PDF 缩略图处理程序时只会回一个通用图标，不能当预览。
 * 该函数跑在预览工作线程：先初始化 MTA，调用 WinRT 异步接口并同步等待
 * （打开/渲染/读流共享 8 秒总预算，超时取消并回落文件卡）。
 */
QImage RenderWithWinRt(const QString& path, int maxPx) {
    bool apartment = false;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        apartment = true;
    } catch (...) {
        /* 已由外层初始化过 COM（同线程）时继续用现有 apartment。 */
    }

    QImage out;
    try {
        using namespace winrt::Windows::Data::Pdf;
        using namespace winrt::Windows::Storage;
        using namespace winrt::Windows::Storage::Streams;

        const ULONGLONG deadline = GetTickCount64() + 8000;
        const auto remaining = [deadline]() -> DWORD {
            const ULONGLONG now = GetTickCount64();
            return now < deadline ? static_cast<DWORD>(deadline - now) : 0;
        };

        StorageFile file{nullptr};
        if (!WaitWinRtOp(StorageFile::GetFileFromPathAsync(
                             winrt::hstring(path.toStdWString())), remaining(), &file))
            throw winrt::hresult_error(E_ABORT);
        PdfDocument doc{nullptr};
        if (!WaitWinRtOp(PdfDocument::LoadFromFileAsync(file), remaining(), &doc))
            throw winrt::hresult_error(E_ABORT);
        if (doc.PageCount() > 0) {
            const auto page = doc.GetPage(0);
            PdfPageRenderOptions options;
            if (maxPx > 0) options.DestinationWidth(static_cast<uint32_t>(maxPx));
            /* PDF 无背景区默认透明，面板是暗底；和原生后端一样铺白底。 */
            options.BackgroundColor(winrt::Windows::UI::Color{255, 255, 255, 255});
            InMemoryRandomAccessStream stream;
            if (!WaitWinRtAction(page.RenderToStreamAsync(stream, options), remaining()))
                throw winrt::hresult_error(E_ABORT);

            const uint64_t size = stream.Size();
            if (size > 0 && size <= (32u << 20)) {
                DataReader reader(stream.GetInputStreamAt(0));
                uint32_t loaded = 0;
                if (!WaitWinRtOp(reader.LoadAsync(static_cast<uint32_t>(size)),
                                 remaining(), &loaded))
                    throw winrt::hresult_error(E_ABORT);
                std::vector<uint8_t> bytes(static_cast<size_t>(size));
                reader.ReadBytes(winrt::array_view<uint8_t>(bytes));
                out = QImage::fromData(bytes.data(), static_cast<int>(bytes.size()),
                                       "PNG");
            }
        }
    } catch (...) {
        out = QImage();
    }

    if (apartment) {
        try { winrt::uninit_apartment(); } catch (...) {}
    }
    return out;
}
#endif

} // namespace

bool IsPdfFile(const QString& path) {
    return QFileInfo(path).suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0;
}

QImage RenderPdfFirstPage(const QString& path, int maxPx) {
    if (!IsPdfFile(path)) return {};
#if defined(Q_OS_LINUX)
    return RenderWithPdftoppm(path, maxPx);
#elif defined(Q_OS_MACOS)
    return RenderWithQuickLook(path, maxPx);
#elif defined(Q_OS_WIN)
    return RenderWithWinRt(path, maxPx);
#else
    return {};
#endif
}

} // namespace xjs
