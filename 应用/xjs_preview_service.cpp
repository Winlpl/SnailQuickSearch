#include "xjs_preview_service.h"

#include "xjs_emf_preview.h"
#include "xjs_media_preview.h"
#include "xjs_pdf_preview.h"

#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QSize>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <thread>
#include <utility>
#include <vector>

namespace xjs {

struct PreviewService::Core {
    struct Task {
        enum Kind { Preview, Full };
        Kind kind = Preview;
        OwnerKey owner = 0;
        quint64 key = 0;
        PreviewLoadRequest req;
        QString path;
    };

    mutable std::mutex m;
    std::condition_variable cv;
    std::once_flag startOnce;
    std::deque<Task> queue;
    std::vector<std::thread> workers;
    std::map<OwnerKey, quint64> latest;
    std::map<OwnerKey, PreviewLoadResult> results;
    std::map<OwnerKey, quint64> inflight;
    /* 灯箱原图：每窗一份最新 key + 一份结果；旧 key 的结果不落槽。 */
    std::map<OwnerKey, quint64> fullLatest;
    std::map<OwnerKey, quint64> fullInflight;
    std::map<OwnerKey, std::pair<quint64, QImage>> fullResults;
    bool stop = false;

    void StartWorkers(const std::shared_ptr<Core>& self, int count);
    void Enqueue(Task task);
    void Loop();
};

namespace {

/* 参照 XjsPreview 文本装载口径：单文件最多读 64MB；Markdown 整篇排版只在 1MB 内，
   超出回落纯文本行视图（整篇排版是 UI 线程一次性开销）。 */
constexpr qint64 kPreviewTextMax = 64LL * 1024 * 1024;
constexpr qint64 kPreviewMdMax = 1LL * 1024 * 1024;
/* 有界执行：被独占/慢盘文件最多占住 4 条中的一条，不再按请求无限起线程。 */
constexpr int kPreviewWorkers = 4;

bool IsImageExt(const QString& name) {
    static const char* kExt[] = {"png", "jpg", "jpeg", "bmp", "gif", "webp", "tif", "tiff", "ico", "wmf"};
    const QString e = QFileInfo(name).suffix().toLower();
    for (const char* x : kExt) if (e == QLatin1String(x)) return true;
    return false;
}

bool IsTextExt(const QString& name) {
    static const char* kExt[] = {"txt", "md", "markdown", "ini", "cfg", "conf", "json", "xml", "yaml", "yml",
                                 "log", "csv", "tsv", "c", "h", "cpp", "hpp", "cc", "cs", "java", "py", "js",
                                 "ts", "css", "html", "htm", "sql", "lua", "bat", "cmd", "ps1", "sh", "rs", "go"};
    const QString e = QFileInfo(name).suffix().toLower();
    for (const char* x : kExt) if (e == QLatin1String(x)) return true;
    return false;
}

bool IsMdExt(const QString& name) {
    const QString e = QFileInfo(name).suffix().toLower();
    return e == QLatin1String("md") || e == QLatin1String("markdown");
}

} // namespace

PreviewService& PreviewService::Instance() {
    static PreviewService s;
    return s;
}

QImage PreviewService::LoadFullImage(const QString& path) {
    if (IsEmfFile(path)) return RenderEmfFirstPage(path, 4096);
    QImageReader reader(path);
    return reader.read();
}

void PreviewService::Core::StartWorkers(const std::shared_ptr<Core>& self, int count) {
    workers.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i)
        workers.emplace_back([self] { self->Loop(); });
}

void PreviewService::Core::Enqueue(Task task) {
    std::lock_guard<std::mutex> lk(m);
    if (stop) return;
    /* 同一 owner/同一类请求只保留最新一份：快速切文件时旧任务不必再读盘。 */
    for (auto it = queue.begin(); it != queue.end();) {
        if (it->kind == task.kind && it->owner == task.owner) it = queue.erase(it);
        else ++it;
    }
    queue.push_back(std::move(task));
    cv.notify_one();
}

void PreviewService::Core::Loop() {
    while (true) {
        Task task;
        {
            std::unique_lock<std::mutex> lk(m);
            cv.wait(lk, [this] { return stop || !queue.empty(); });
            if (stop) return;
            task = std::move(queue.front());
            queue.pop_front();
            /* 出队时再核一次最新 key：排队期间被替换的旧任务直接丢弃。 */
            if (task.kind == Task::Preview) {
                auto it = latest.find(task.owner);
                if (it == latest.end() || it->second != task.key) continue;
            } else {
                auto it = fullLatest.find(task.owner);
                if (it == fullLatest.end() || it->second != task.key) continue;
            }
        }

        if (task.kind == Task::Preview) {
            PreviewLoadResult res = PreviewService::Load(task.req);
            std::lock_guard<std::mutex> lk(m);
            if (stop) return;
            auto latestIt = latest.find(task.owner);
            if (latestIt != latest.end() && latestIt->second == task.key)
                results[task.owner] = std::move(res);
            auto inflightIt = inflight.find(task.owner);
            if (inflightIt != inflight.end() && inflightIt->second == task.key)
                inflight.erase(inflightIt);
        } else {
            QImage img = PreviewService::LoadFullImage(task.path);
            std::lock_guard<std::mutex> lk(m);
            if (stop) return;
            auto latestIt = fullLatest.find(task.owner);
            if (latestIt != fullLatest.end() && latestIt->second == task.key)
                fullResults[task.owner] = {task.key, std::move(img)};
            auto inflightIt = fullInflight.find(task.owner);
            if (inflightIt != fullInflight.end() && inflightIt->second == task.key)
                fullInflight.erase(inflightIt);
        }
    }
}

PreviewService::PreviewService() : m_core(std::make_shared<Core>()) {}

PreviewService::~PreviewService() {
    Shutdown();
}

void PreviewService::Shutdown() {
    {
        std::lock_guard<std::mutex> lk(m_core->m);
        m_core->stop = true;
        m_core->queue.clear();
        m_core->latest.clear();
        m_core->inflight.clear();
        m_core->results.clear();
        m_core->fullLatest.clear();
        m_core->fullInflight.clear();
        m_core->fullResults.clear();
    }
    m_core->cv.notify_all();
    /* 不 join：慢盘读盘可能长时间不返回，退出时不能把进程一起堵住。
       worker 持有 Core 的 shared_ptr，detach 后自行看到 stop 退出。 */
    for (auto& t : m_core->workers)
        if (t.joinable()) t.detach();
    m_core->workers.clear();
}

void PreviewService::Request(OwnerKey owner, PreviewLoadRequest req) {
    const quint64 key = req.key;
    {
        std::lock_guard<std::mutex> lk(m_core->m);
        if (m_core->stop) return;
        m_core->latest[owner] = key;
        m_core->inflight[owner] = key;
        m_core->results.erase(owner);
    }
    m_core->Enqueue(Core::Task{Core::Task::Preview, owner, key, std::move(req), QString()});
    std::call_once(m_core->startOnce, [this] { m_core->StartWorkers(m_core, kPreviewWorkers); });
}

bool PreviewService::TakeResult(OwnerKey owner, quint64 key, PreviewLoadResult* out) {
    std::lock_guard<std::mutex> lk(m_core->m);
    auto it = m_core->results.find(owner);
    if (it == m_core->results.end() || it->second.key != key) return false;
    if (out) *out = std::move(it->second);
    m_core->results.erase(it);
    return true;
}

void PreviewService::RequestFullImage(OwnerKey owner, quint64 key, const QString& path) {
    {
        std::lock_guard<std::mutex> lk(m_core->m);
        if (m_core->stop) return;
        m_core->fullLatest[owner] = key;
        m_core->fullInflight[owner] = key;
        m_core->fullResults.erase(owner);
    }
    m_core->Enqueue(Core::Task{Core::Task::Full, owner, key, PreviewLoadRequest{}, path});
    std::call_once(m_core->startOnce, [this] { m_core->StartWorkers(m_core, kPreviewWorkers); });
}

bool PreviewService::TakeFullImage(OwnerKey owner, quint64 key, QImage* out) {
    std::lock_guard<std::mutex> lk(m_core->m);
    auto it = m_core->fullResults.find(owner);
    if (it == m_core->fullResults.end() || it->second.first != key) return false;
    if (out) *out = std::move(it->second.second);
    m_core->fullResults.erase(it);
    return true;
}

void PreviewService::CancelFullImage(OwnerKey owner) {
    std::lock_guard<std::mutex> lk(m_core->m);
    m_core->fullLatest.erase(owner);
    m_core->fullInflight.erase(owner);
    m_core->fullResults.erase(owner);
}

bool PreviewService::Pending(OwnerKey owner, quint64 key) const {
    std::lock_guard<std::mutex> lk(m_core->m);
    auto it = m_core->results.find(owner);
    if (it != m_core->results.end() && it->second.key == key) return true;
    auto inflight = m_core->inflight.find(owner);
    return inflight != m_core->inflight.end() && inflight->second == key;
}

void PreviewService::Cancel(OwnerKey owner) {
    std::lock_guard<std::mutex> lk(m_core->m);
    m_core->latest.erase(owner);
    m_core->inflight.erase(owner);
    m_core->results.erase(owner);
}

PreviewLoadResult PreviewService::Load(const PreviewLoadRequest& req) {
    PreviewLoadResult res;
    res.key = req.key;
    if (!req.rd.valid) return res;

    PreviewData& d = res.data;
    d.rd = req.rd;
    d.hasFile = true;
    if (d.rd.isDrive) return res;

    if (IsEmfFile(d.rd.name)) {
        /* EMF 第一页：Windows GDI 播放；Linux 可选 LibreOffice+pdftoppm；
           macOS 无后端，保持文件卡。 */
        d.image = RenderEmfFirstPage(d.rd.path, 1600);
        d.isImage = !d.image.isNull();
    } else if (IsImageExt(d.rd.name)) {
        d.isImage = true;
        QImageReader reader(d.rd.path);
        if (reader.canRead()) {
            const QSize src = reader.size();
            if (src.isValid()) {
                const qreal areaW = req.bodyW - 30;
                const qreal availH = qMax<qreal>(120, req.contentH - 14 - (24 * 5 + 12));
                /* 大图按面板宽高缩小；小图不在装载期放大 —— 保持原尺寸交给绘制层
                   （参照 xjs_preview.cpp:1614 的 4× 上限在绘制层生效，且装载期几何未定稿时
                   不会把图标锁死在错误的小尺寸上） */
                const qreal k = qMin(areaW / src.width(), availH / src.height());
                if (k < 1.0) {
                    const QSize target(qMax(1, int(src.width() * k)), qMax(1, int(src.height() * k)));
                    reader.setScaledSize(target);
                }
            }
            d.image = reader.read();
        }
    } else if (IsAudioFile(d.rd.name)) {
        /* 音频只做封面与常见标签，不做播放；没有封面时仍保留标签。 */
        const AudioInfo ai = ReadAudioInfo(d.rd.path, 1600);
        d.isAudio = true;
        d.image = ai.cover;
        d.mediaTitle = ai.title;
        d.mediaArtist = ai.artist;
        d.mediaAlbum = ai.album;
        d.mediaDurationSec = ai.durationSec;
    } else if (IsVideoFile(d.rd.name)) {
        /* 视频只取首帧；不依赖 QtMultimedia。后端缺失/解码失败回普通文件卡。 */
        d.isVideo = true;
        d.image = RenderVideoFirstFrame(d.rd.path, 1600);
        d.isImage = !d.image.isNull();
    } else if (IsPdfFile(d.rd.name)) {
        /* PDF 首页预览：优先用平台自带/系统缩略图后端；后端缺失时保持
           isImage=false，下面仍按普通文件卡显示，不伪装成已渲染。 */
        d.image = RenderPdfFirstPage(d.rd.path, 1600);
        d.isImage = !d.image.isNull();
    } else if (IsTextExt(d.rd.name)) {
        d.isText = true;
        d.isMd = IsMdExt(d.rd.name);
        QFile f(d.rd.path);
        if (f.open(QIODevice::ReadOnly)) {
            const qint64 kChunk = 5LL * 1024 * 1024;
            const qint64 size = f.size();
            const bool overCap = size > kPreviewTextMax;
            if (d.isMd && size > kPreviewMdMax) d.isMd = false;
            const qint64 off = qBound<qint64>(0, req.offset, qMin(size, kPreviewTextMax));
            const qint64 want = qMin(kChunk, kPreviewTextMax - off);
            if (off >= kPreviewTextMax) {
                /* 已到 64MB 装载上限：续载请求只回收“没有更多”状态，
                   不能再落到下面的文件卡分支把提示卡死。 */
                d.lines.clear();
                d.tailOpen = false;
                d.nextOffset = off;
                d.hasMore = false;
                d.capReached = overCap;
                d.loadingMore = false;
            } else if ((off == 0 || req.append) && (want > 0 || size == 0) && f.seek(off)) {
                QByteArray all = f.read(want);
                if (all.isEmpty() && off == 0 && size > 0) {
                    /* 打开成功但读不到字节 (占用/权限/设备抖动): 落回文件信息卡,
                       不留一个无内容、无提示的空面板。 */
                    d.isText = false;
                    d.isMd = false;
                } else if (all.isEmpty() && off > 0) {
                    /* 续载读到空块 (EOF/文件缩短/I/O 抖动)：收口为“没有更多”，
                       不能回一个 nextOffset 原地不动却仍 hasMore=true 的块让面板反复请求。 */
                    d.lines.clear();
                    d.tailOpen = false;
                    d.nextOffset = off;
                    d.hasMore = false;
                    d.capReached = overCap;
                    d.loadingMore = false;
                } else {
                    /* 单块 20 万行上限：只截在换行处，保证下一块从整行开头接 */
                    int nl = 0;
                    int cut = -1;
                    for (int i = 0; i < all.size(); ++i) {
                        if (all.at(i) == '\n' && ++nl == 200000) { cut = i + 1; break; }
                    }
                    if (cut >= 0) all.truncate(cut);
                    /* 5MB 边界劈开多字节字符时回退到完整序列，余下字节留给下一块。
                       k == 0 时不回退：只剩 1~3 字节（64MB 上限正好落在字符里）时截空会让
                       nextOffset 原地不动却仍 hasMore=true，面板反复请求同一偏移。 */
                    if (off + all.size() < size) {
                        int n = all.size();
                        int k = n - 1;
                        while (k >= 0 && (uchar(all.at(k)) & 0xC0) == 0x80) --k;
                        if (k > 0) {
                            const uchar lead = uchar(all.at(k));
                            const int need = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2
                                            : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 1;
                            if (k + need > n) all.truncate(k);
                        }
                    }
                    QString t = QString::fromUtf8(all);
                    if (t.contains(QChar(0xFFFD))) t = QString::fromLocal8Bit(all);
                    QStringList parts = t.split(QLatin1Char('\n'));
                    /* 续载只回传本块；上一块末行是否半行由面板按 tailOpen 合并。
                       不复制整份已装载行，避免大文本续载越滚越慢。 */
                    d.lines = parts;
                    d.tailOpen = !t.endsWith(QLatin1Char('\n'));
                    d.nextOffset = off + all.size();
                    d.hasMore = d.nextOffset < size && d.nextOffset < kPreviewTextMax;
                    d.capReached = overCap;
                    d.loadingMore = false;
                }
            } else {
                /* 文本被别的进程独占/无权限: 与图片读头失败同口径, 干净落文件信息卡。 */
                d.isText = false;
                d.isMd = false;
            }
        } else {
            d.isText = false;
            d.isMd = false;
        }
    }
    return res;
}

} // namespace xjs
