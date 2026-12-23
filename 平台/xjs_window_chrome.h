#pragma once
/*
 * xjs_window_chrome.h — 宿主窗口的平台外观/原生状态原语
 *
 * 【职责】无边框窗的 DWM 圆角/投影/1px NC、置顶 z-order、任务栏归属与最大化状态。
 * 【边界】只碰顶层窗句柄，不碰搜索窗内容/布局；宿主与插件窗共用同一份。
 */
class QWidget;

namespace xjs {

/* 套 DWM 投影/圆角 + 1px 客户区；首次调用安装 native event filter。 */
void ApplyNativeShadowFrame(QWidget* w);

/* 只改 z-order，不重建原生窗、不抢前台。 */
void SetWindowTopmost(QWidget* w, bool on);

/* 设置窗等 owned 窗跟随 owner 的置顶状态。 */
void SyncChildTopmost(QWidget* child, bool on);

/* 任务栏图标开关；返回是否真的改了原生样式。 */
bool SetWindowToolWindow(QWidget* w, bool tool);

/* 最大化状态：Windows 走 IsZoomed/ShowWindow，其余平台走 Qt 状态。 */
bool WindowZoomed(QWidget* w);
void SetWindowZoomed(QWidget* w, bool on);

/* Windows DWM 隐藏/显示顶层窗（cloak）：用于首帧落屏前挡住原生映射，
   避免出现未绘制的空白帧。其余平台为空操作。 */
void SetWindowCloaked(QWidget* w, bool on);

} // namespace xjs
