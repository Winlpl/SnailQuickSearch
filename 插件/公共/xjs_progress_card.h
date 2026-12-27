#ifndef XJS_PLUGIN_PROGRESS_CARD_H
#define XJS_PLUGIN_PROGRESS_CARD_H
/*
 * xjs_progress_card.h — 通用插件进度/等待卡片绘制（所有插件共用，不属于某个插件或某个脚本）
 *
 * 适用：任何插件在 list.paint 整块视图里跑耗时任务时，用同一套居中等待卡片显示反馈：
 *   - 有确定进度（total > 0 且 done > 0）→ 标题 + "已处理 done / total 项 · 百分比" + 进度条；
 *   - 纯计算/暂未上报进度 → 标题 + "任务正在运行，已等待 X.X 秒" + 滑动等待条；
 *   - 文案保持通用（“任务”而不是“脚本”），不绑定 lua-chart / 任何具体脚本。
 *
 * 用法（任意插件，持有 XjsPaintOps 时）：
 *   #include "xjs_progress_card.h"   // 插件目标已包含 插件/公共 目录
 *   xjs_plugin::DrawProgressCard(ops, paint, title, done, total, elapsedMs);
 * 标题可空（默认“正在处理…”）；elapsedMs 由调用方计时，等待模式据此刷新已等待时间与滑动条位置。
 */
#include "../../核心/xjs_plugin_sdk.h"

#include <string>

namespace xjs_plugin {

inline std::string FormatProgressCount(long long v) {
    const std::string s = std::to_string(v < 0 ? -v : v);
    std::string out;
    if (v < 0) out.push_back('-');
    const int n = int(s.size());
    for (int i = 0; i < n; ++i) {
        if (i > 0 && (n - i) % 3 == 0) out.push_back(',');
        out.push_back(s[size_t(i)]);
    }
    return out;
}

/* 在整块画布上画居中进度/等待卡片；返回 true 表示已画（Bounds 不可用/空间太小返回 false）。
   ops/paint 与 list.paint 回调拿到的同一套 XjsPaintOps / paint token。 */
inline bool DrawProgressCard(const XjsPaintOps* ops, void* paint,
                             const std::string& titleUtf8,
                             long long done, long long total, long long elapsedMs) {
    if (!ops || !paint) return false;
    float w = 0, h = 0;
    if (ops->Bounds) ops->Bounds(paint, &w, &h);
    if (w <= 0 || h <= 0) return false;
    auto col = [&](int slot, unsigned int fallback) -> unsigned int {
        return ops->ThemeColor ? ops->ThemeColor(paint, slot) : fallback;
    };
    const unsigned int cBg = col(XJS_PAINT_COLOR_BG1, 0xFF111827u);
    const unsigned int cPanel = col(XJS_PAINT_COLOR_PANEL, 0xFF1F2937u);
    const unsigned int cPanel2 = col(XJS_PAINT_COLOR_PANEL2, 0xFF374151u);
    const unsigned int cText = col(XJS_PAINT_COLOR_TEXT, 0xFFF3F4F6u);
    const unsigned int cDim = col(XJS_PAINT_COLOR_TEXT_DIM, 0xFF9CA3AFu);
    const unsigned int cAccent = col(XJS_PAINT_COLOR_ACCENT, 0xFF3B82F6u);
    const unsigned int cBorder = col(XJS_PAINT_COLOR_BORDER_STRONG, 0xFF4B5563u);
    if (ops->Rect) ops->Rect(paint, 0, 0, w, h, cBg, 0, 0);
    const float cw = w < 440.0f ? w - 32.0f : 420.0f;
    const float ch = 118.0f;
    const float cx = (w - cw) / 2.0f;
    float cy = (h - ch) / 2.0f - 12.0f;
    if (cy < 12.0f) cy = 12.0f;
    if (cx < 8.0f) return false;
    if (ops->Rect) {
        ops->Rect(paint, cx, cy, cw, ch, cPanel, 10.0f, 0.0f);
        ops->Rect(paint, cx + 0.5f, cy + 0.5f, cw - 1.0f, ch - 1.0f, cBorder, 10.0f, 1.0f);
    }
    const std::string title = titleUtf8.empty() ? std::string("正在处理…") : titleUtf8;
    const long long safeTotal = total > 0 ? total : 0;
    long long safeDone = done < 0 ? 0 : done;
    if (safeDone > safeTotal) safeDone = safeTotal;
    const bool measurable = safeTotal > 0 && safeDone > 0;
    const int pct = safeTotal > 0 ? int(safeDone * 100 / safeTotal) : 0;
    const long long secTenths = elapsedMs > 0 ? (elapsedMs + 50) / 100 : 0;
    const std::string line = measurable
        ? ("已处理 " + FormatProgressCount(safeDone) + " / " + FormatProgressCount(safeTotal) +
           " 项 · " + std::to_string(pct) + "%")
        : ("任务正在运行，已等待 " + std::to_string(secTenths / 10) + "." +
           std::to_string(secTenths % 10) + " 秒");
    if (ops->Text) {
        ops->Text(paint, cx + 18.0f, cy + 16.0f, title.c_str(), XJS_PAINT_FONT_ROW, cText,
                  XJS_PAINT_ALIGN_LEFT);
        ops->Text(paint, cx + 18.0f, cy + 46.0f, line.c_str(), XJS_PAINT_FONT_DIM, cDim,
                  XJS_PAINT_ALIGN_LEFT);
    }
    const float barX = cx + 18.0f, barW = cw - 36.0f, barY = cy + 78.0f, barH = 10.0f;
    if (ops->Rect) {
        ops->Rect(paint, barX, barY, barW, barH, cPanel2, 5.0f, 0.0f);
        if (measurable) {
            const float frac = float(double(safeDone) / double(safeTotal));
            const float fillW = barW * (frac < 0.0f ? 0.0f : (frac > 1.0f ? 1.0f : frac));
            if (fillW > 1.0f) ops->Rect(paint, barX, barY, fillW, barH, cAccent, 5.0f, 0.0f);
        } else {
            /* 未上报确定进度：滑动光条表示任务仍在运行，不伪装成 0% */
            const float segW = barW < 120.0f ? barW * 0.30f : 64.0f;
            const float travel = barW + segW;
            const long long phase = elapsedMs % 1200;
            const float t = float(phase < 0 ? 0 : phase) / 1200.0f;
            const float sx = barX - segW + travel * t;
            const float x0 = sx < barX ? barX : sx;
            const float sx1 = sx + segW;
            const float x1 = sx1 > barX + barW ? barX + barW : sx1;
            if (x1 - x0 > 1.0f)
                ops->Rect(paint, x0, barY, x1 - x0, barH, cAccent, 5.0f, 0.0f);
        }
    }
    if (ops->Text)
        ops->Text(paint, cx + 18.0f, cy + 96.0f, "任务在后台运行，界面可继续操作",
                  XJS_PAINT_FONT_TINY, cDim, XJS_PAINT_ALIGN_LEFT);
    return true;
}

} // namespace xjs_plugin

#endif /* XJS_PLUGIN_PROGRESS_CARD_H */