#pragma once
/*
 * xjs_media_preview.h — 媒体预览（Qt 宿主，不依赖 QtMultimedia）
 *
 * 【口径】视频只负责“按文件产出一张首帧图”，不播放、不带音频、不做时间轴；
 *         音频只负责封面与标题/艺术家/专辑/时长，不播放。
 *         后端缺失或解码失败回空图/空字段；调用方回落普通文件信息卡。
 */
#include <QImage>
#include <QString>

namespace xjs {

struct AudioInfo {
    QImage  cover;
    QString title;
    QString artist;
    QString album;
    double  durationSec = -1.0;
};

bool IsVideoFile(const QString& name);
bool IsAudioFile(const QString& name);

/* 取视频首帧附近的一帧，最长边不超过 maxPx（<=0 用 1600）。 */
QImage RenderVideoFirstFrame(const QString& path, int maxPx = 1600);

/* 取音频封面与常见标签；没有封面/标签时对应字段为空，不伪造。 */
AudioInfo ReadAudioInfo(const QString& path, int maxPx = 1600);

} // namespace xjs
