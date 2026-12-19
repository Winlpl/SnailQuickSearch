#include "xjs_mac_reopen.h"

#import <AppKit/AppKit.h>
#include <objc/runtime.h>

namespace {

void (*g_reopenCallback)() = nullptr;
BOOL (*g_originalReopen)(id, SEL, NSApplication*, BOOL) = nullptr;

/* 先调原实现再让宿主还原主窗：Qt 的 delegate 可能还要更新自己的窗口列表；
   如果原实现已经显示了某个窗口，本次回调只会成为一次多余的 show/raise。 */
BOOL XjsApplicationShouldHandleReopen(id self, SEL cmd, NSApplication* sender,
                                      BOOL hasVisibleWindows) {
    if (!hasVisibleWindows && g_reopenCallback) g_reopenCallback();
    if (g_originalReopen) return g_originalReopen(self, cmd, sender, hasVisibleWindows);
    return YES;
}

} // namespace

void InstallMacReopenHandler(void (*callback)()) {
    g_reopenCallback = callback;
    NSApplication* app = [NSApplication sharedApplication];
    id delegate = [app delegate];
    if (!delegate) return;

    Class cls = object_getClass(delegate);
    SEL sel = @selector(applicationShouldHandleReopen:hasVisibleWindows:);
    Method method = class_getInstanceMethod(cls, sel);
    if (method) {
        g_originalReopen = reinterpret_cast<BOOL (*)(id, SEL, NSApplication*, BOOL)>(
            method_getImplementation(method));
        method_setImplementation(method, reinterpret_cast<IMP>(XjsApplicationShouldHandleReopen));
    } else {
        class_addMethod(cls, sel, reinterpret_cast<IMP>(XjsApplicationShouldHandleReopen),
                        "c@:@c");
    }
}
