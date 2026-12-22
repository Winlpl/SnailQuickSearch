/*
 * xjs_plugin_api_preview.cpp — 宿主 API 表：预览交付 / 面板接管协议入口
 *
 * 这里只做 SDK 参数到 PluginRuntime 的转发；面板世代、焦点、光标、尺寸
 * 全部由 xjs_plugin_dispatch.cpp 的运行时方法维护，不出现第二份状态。
 */
#include "xjs_plugin_runtime.h"

#include <QString>

namespace xjs {
namespace {

int HostPreviewDeliverBitmap(XjsPluginCtx*, int requestId, int w, int h,
                             const void* bgra, int stride) {
    return Runtime().PreviewDeliverBitmap(requestId, w, h, bgra, stride);
}

int HostPreviewDeliverText(XjsPluginCtx*, int requestId, const char* utf8) {
    return Runtime().PreviewDeliverText(requestId, utf8);
}

int HostPanelOpen(XjsPluginCtx* ctx, XjsWindowToken window) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    return Runtime().PanelOpen(e, window);
}

int HostPanelClose(XjsPluginCtx* ctx, XjsWindowToken window) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    return Runtime().PanelClose(e, window);
}

int HostPanelGetInfo(XjsPluginCtx* ctx, XjsWindowToken window, long long* serial,
                     int* wOut, int* hOut, float* scaleOut) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    return Runtime().PanelGetInfo(e, window, serial, wOut, hOut, scaleOut);
}

int HostPanelDeliverBitmap(XjsPluginCtx* ctx, XjsWindowToken window, long long serial,
                           int w, int h, const void* bgra, int stride) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    return Runtime().PanelDeliverBitmap(e, window, serial, w, h, bgra, stride);
}

int HostPanelSetFocus(XjsPluginCtx* ctx, XjsWindowToken window, int want) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    return Runtime().PanelSetFocus(e, window, want);
}

int HostPanelSetCaret(XjsPluginCtx* ctx, XjsWindowToken window, int x, int y) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    return Runtime().PanelSetCaret(e, window, x, y);
}

int HostPanelGetRect(XjsPluginCtx* ctx, XjsWindowToken window, void** hwnd,
                     int* x, int* y, int* wOut, int* hOut) {
    const QSharedPointer<PluginEntry> pin = EntryOfCtx(ctx);
    PluginEntry* e = pin.data();
    if (!e) return XJS_PLUGIN_ERR_STATE;
    return Runtime().PanelGetRect(e, window, hwnd, x, y, wOut, hOut);
}

} // namespace

namespace pluginapi {

void FillPreviewApi(XjsPluginHost* h) {
    h->PreviewDeliverBitmap = &HostPreviewDeliverBitmap;
    h->PreviewDeliverText = &HostPreviewDeliverText;
    h->PanelOpen = &HostPanelOpen;
    h->PanelClose = &HostPanelClose;
    h->PanelGetInfo = &HostPanelGetInfo;
    h->PanelDeliverBitmap = &HostPanelDeliverBitmap;
    h->PanelSetFocus = &HostPanelSetFocus;
    h->PanelSetCaret = &HostPanelSetCaret;
    h->PanelGetRect = &HostPanelGetRect;
}

} // namespace pluginapi
} // namespace xjs
