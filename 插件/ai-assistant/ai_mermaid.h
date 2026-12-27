/*
 * ai_mermaid.h — 原生 mermaid 图表渲染（Qt 面板用）
 *
 * Qt 面板没有 WebView / mermaid.js，这里用 QPainter 直接绘制常见 mermaid 图表。
 * 支持：xychart-beta / pie / treemap-beta / timeline / flowchart(graph) /
 *       stateDiagram-v2 / sequenceDiagram / gantt / mindmap / quadrantChart。
 * 解析失败或未支持的类型返回 nullptr，调用方回落现有代码卡（源码不丢）。
 */
#pragma once

#include <QColor>
#include <QFont>
#include <QString>
#include <QWidget>

/* 首行识别的图表类型名（用于图表卡头部标签，如 XYCHART-BETA）；认不出回空串。 */
QString MermaidKindName(const QString& code);

/* 构建图表控件（固定尺寸 width × 自动高度，背景透明，自带圆角卡片底）。
   解析失败/类型未支持返回 nullptr。line 为细描边色（一般取主题 text 低透明度）。 */
QWidget* BuildMermaidChart(const QString& code, int width, const QColor& bg, const QColor& text,
                           const QColor& secondary, const QColor& tertiary, const QColor& accent,
                           const QColor& cyan, const QColor& emerald, const QColor& amber,
                           const QColor& pink, const QColor& line, const QFont& font,
                           QWidget* parent);
