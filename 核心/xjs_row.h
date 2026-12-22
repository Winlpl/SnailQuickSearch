#pragma once
/*
 * xjs_row.h — 一行的数据（对应现有版 `XjsRowData` 的文件/驱动器两类字段）
 *
 * 【口径】字段取值全部来自引擎 API，见 `平台/xjs_engine.cpp::Engine::Row`；
 *        这里只做数据容器，不带绘制、不带缓存（行缓存按"可见行"在窗口里另建）。
 * 【范围】列表视图字段 + 聚合组行 + 内容命中片段；统计列与插件字段按需再加。
 */
#include <QString>
#include <QVector>

namespace xjs {

/* 评分哨兵：引擎对未评分行与驱动器根写 int16 上限 32767，展示层一律当"未评分" */
inline constexpr int kUnratedScore = 32767;
inline bool IsUnratedScore(int rating) { return rating == kUnratedScore; }

struct RowInfo {
    int    fileId = -1;
    bool   valid  = false;

    QString name;
    QString alias;
    QString folder;
    QString path;
    /* 本轮 Lua 统计列组合串（"主键:值 主键2:值2"；仅统计结果列显示时由 Engine::Row 取） */
    QString luaStats;

    /* 内容搜索命中片段（引擎 SNIPPET 回调深拷贝）：行底 22px 通栏 */
    struct SnippetSeg { QString text; bool key = false; };
    QVector<SnippetSeg> snippetSegs;
    int snippetLine = 0;

    qlonglong size  = 0;
    qlonglong mtime = 0;
    int       rating = 0;

    bool hasAlias = false;
    bool isDir    = false;
    bool isDrive  = false;   /* 父目录 ID == -1（现有版同判据） */

    /* 驱动器专属（现有版 XjsFillDriveInfo 的 Qt 对应：QStorageInfo + 卷信息） */
    QString driveLabel;
    QString driveFs;
    quint32 driveSerial = 0;
    qlonglong driveTotal = 0;
    qlonglong driveFree  = 0;
    qlonglong driveUsed  = 0;
    int       drivePercent = 0;
    int       childCount = -1;   /* 目录子项数；-1 = 未查/非目录 */
    qlonglong aggBucket = 0;     /* 聚合组行：日期桶起点（ms），组键后画"多久之前"徽章 */
    double    aggShare = 0;      /* 聚合组行：本组合计 / 全组合计（大小列占比条） */
    int  treeKind = 0;           /* 0=普通文件 1=聚合组行 2=展开后的成员行 */
    bool treeOpen = false;       /* 组行展开态（画 ▾ / ▸） */
    int  treeDepth = 0;          /* 树层级：目录树节点行 = 节点深度；成员行 = 父目录深度+1 */
};

} // namespace xjs
