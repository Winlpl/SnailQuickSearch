/*
 * xjs_window_chrome_mac.mm — macOS 无边框窗的原生外观补丁
 *
 * 【职责】Qt::FramelessWindowHint 在 macOS 上落成无标题栏 NSWindow，系统不给圆角、
 *         也不裁内容；这里按系统窗口的圆角半径把 contentView 的层裁圆，并清掉窗口
 *         底色/不透明位，让四角真正透出桌面（窗口阴影按新形状重算）。
 * 【边界】只碰 NSWindow 的外观属性，不碰 Qt 的绘制、布局与事件。
 */
#include <AppKit/AppKit.h>
#include <QuartzCore/QuartzCore.h>

namespace xjs {

/* nsViewRaw = QWidget::winId()（macOS 上就是内容 NSView）；radius 单位 pt。 */
void ApplyMacWindowCorners(void* nsViewRaw, double radius) {
    if (!nsViewRaw) return;
    NSView* view = (__bridge NSView*)nsViewRaw;
    NSWindow* window = [view window];
    if (!window) return;

    window.opaque = NO;
    window.backgroundColor = [NSColor clearColor];

    NSView* content = window.contentView;
    if (!content) return;
    content.wantsLayer = YES;
    content.layer.cornerRadius = radius;
    content.layer.masksToBounds = YES;

    [window invalidateShadow];
}

} // namespace xjs
