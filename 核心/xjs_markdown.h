#pragma once
/*
 * xjs_markdown.h — Markdown 预览排版（对应现有版 `绘图/xjs_md.cpp` 的对外排版结果）
 *
 * 【范围】H1~H6 / 段落 / 列表 / 引用 / 代码块 / 分隔线 / 行内粗体与代码 / 链接。
 *        表格按等宽文本垫显（完整网格排版待 M5c）。
 * 【口径】字号与间距取自现有版 xjs_md.cpp：H1 20/1.45、H2 16/1.5、H3 14/1.5、
 *        正文 13/1.6、代码 12/1.5（Consolas 缺失回退系统等宽）、段落间距 9、列表间距 4。
 */
#include <QColor>
#include <QFont>
#include <QString>
#include <QStringList>
#include <QVector>

namespace xjs {

struct MdLine {
    QString  text;
    QFont    font;
    QColor   color;
    qreal    x = 0;       /* 相对内容左缘 */
    qreal    y = 0;
    qreal    h = 20;
    QString  marker;      /* 列表标记（"•" / "3."），空 = 无 */
    qreal    markerX = 0;
    bool     codeBg = false;   /* 行内代码底：本段是代码 run，绘制时垫 panel2 圆角底 */
    qreal    w = 0;           /* 本段自然宽（富文本分段；0 = 旧单段行走 clipW 路径） */
    qreal    clipW = 0;       /* >0 = 单元格文本裁剪宽 */
};

struct MdBlockBg {
    qreal y = 0;
    qreal h = 0;
    bool  code = false;   /* true = 代码块（panel2 + 描边），false = 表格 */
    qreal w = 0;          /* 表格总宽（code 时忽略） */
    bool  table = false;  /* true = 表格网格：header 底 + 全部分隔线 */
    QVector<qreal> colX;  /* 表格列左界（相对内容左缘，含首 0） */
    QVector<qreal> rowY;  /* 表格行顶（相对块顶，含首 0） */
};

struct Skin;

/* 输入源文本行，输出排版行（y 从 0 起）与总高；skin 为所属窗口的皮肤（每窗独立，不读全局镜像） */
qreal BuildMarkdown(const QStringList& src, qreal contentW, QVector<MdLine>& out,
                    QVector<MdBlockBg>& bgs, const Skin& skin);

} // namespace xjs
