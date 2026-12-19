#pragma once
/*
 * xjs_preview_service.h — 预览文件读盘/解码服务（进程级）
 *
 * 【职责】只做文件类型判定、图片解码缩放、文本读取与截断；不碰 QPainter、不碰窗口。
 * 【并发】固定 worker 线程池（4 条）+ 每 owner latest-wins 队列；旧请求在队列里被
 *         同 owner 的新请求替换，返回时再按 key 丢弃。被别的进程占用的文件最多占住
 *         一个 worker，不再每请求起一条线程，也不会把后续预览全部堵死。
 * 【交付】结果留在服务侧，由 PreviewPanelView 在 UI 线程按 key 取走，避免跨线程碰窗口。
 */
#include <map>
#include <memory>
#include <mutex>

#include <QtGlobal>

#include "xjs_preview_types.h"

namespace xjs {

struct PreviewLoadRequest {
    RowInfo rd;
    int     bodyW = 0;
    int     contentH = 0;
    quint64 key = 0;
    /* 文本续载：offset=起始字节；append=true 时只取从 offset 开始的新块，
       半行拼接由面板按 tailOpen 与首段合并，请求不携带已装载行。默认值 = 首块装载。 */
    qint64  offset = 0;
    bool    append = false;
};

struct PreviewLoadResult {
    PreviewData data;
    quint64     key = 0;
};

class PreviewService {
public:
    using OwnerKey = quint64;

    static PreviewService& Instance();
    static QImage LoadFullImage(const QString& path);

    PreviewService(const PreviewService&) = delete;
    PreviewService& operator=(const PreviewService&) = delete;

    void Request(OwnerKey owner, PreviewLoadRequest req);
    bool TakeResult(OwnerKey owner, quint64 key, PreviewLoadResult* out);

    /* 灯箱原图：每 owner 只保留最新 key，旧请求按 key 丢弃。
       与面板预览分开，避免原图解码挤占面板请求的“最新一份”槽位。 */
    void RequestFullImage(OwnerKey owner, quint64 key, const QString& path);
    bool TakeFullImage(OwnerKey owner, quint64 key, QImage* out);
    void CancelFullImage(OwnerKey owner);

    bool Pending(OwnerKey owner, quint64 key) const;
    void Cancel(OwnerKey owner);
    void Shutdown();

private:
    PreviewService();
    ~PreviewService();

    /* 结果与在途状态放在 shared_ptr 里：请求线程即使晚于服务析构返回，也只碰这块
       独立状态，不会解引用已销毁的 PreviewService。 */
    struct Core;

    static PreviewLoadResult Load(const PreviewLoadRequest& req);

    std::shared_ptr<Core> m_core;
};

} // namespace xjs
