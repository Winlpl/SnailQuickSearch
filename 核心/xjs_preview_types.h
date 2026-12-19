#pragma once
/*
 * xjs_preview_types.h — 预览面板的数据快照（服务层产出、视图层消费）
 *
 * 【口径】只装数据，不带绘制/读盘/窗口状态；字段与旧 XjsSearchWindow::PreviewData 一一对应。
 * 【边界】PreviewService 填 rd/image/lines/tooBig/hasMore；Markdown 排版仍由 UI 侧在
 *         结果落地时调用 BuildMarkdown（字体/皮肤属于界面线程）。
 */
#include <QImage>
#include <QString>
#include <QStringList>
#include <QVector>

#include "xjs_markdown.h"
#include "xjs_row.h"

namespace xjs {

struct PreviewData {
    RowInfo rd;
    bool    hasFile = false;
    bool    isImage = false;
    bool    isText = false;
    /* 媒体类型：视频/音频只用于预览面板分支，不改变 isImage/isText 的旧语义。
       视频首帧、音频封面各自有独立的绘制路径；音频封面刻意不置 isImage，
       避免被灯箱/滚轮缩放当成普通图片。 */
    bool    isVideo = false;
    bool    isAudio = false;
    QString mediaTitle;
    QString mediaArtist;
    QString mediaAlbum;
    double  mediaDurationSec = -1.0;
    QImage  image;
    QStringList lines;
    bool    isMd = false;
    bool    tooBig = false;
    bool    hasMore = false;
    /* 文本已到 64MB 装载上限（文件本身更大）：底部显示“已到预览上限”，
       与“还有更多”互斥；文件恰好 64MB 不算截断。 */
    bool    capReached = false;
    /* 文本分块续载（“继续向下滚动加载”的落点）：下一块起始字节、上一块是否停在半行、
       本块是否还在装载。5MB 首块 / 每块 5MB，直到文件尾 hasMore 才置假。 */
    qint64  nextOffset = 0;
    bool    tailOpen = false;
    bool    loadingMore = false;
    QVector<MdLine>    mdLines;
    QVector<MdBlockBg> mdBgs;
    qreal   mdHeight = 0;
};

} // namespace xjs
