#include "xjs_window_chrome.h"

#include <QApplication>
#include <QAbstractNativeEventFilter>
#include <QSet>
#include <QWidget>
#include <QWindow>

#include "xjs_dims.h"

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#endif

namespace xjs {

#ifdef Q_OS_WIN
namespace {

/*
 * Qt 的 FramelessWindowHint 会去掉 WS_THICKFRAME；补回后系统按标准非客户区把客户区
 * 缩进 8px 左右（实测 1000×700 外框只剩 987×687 客户区）。这里在 WM_NCCALCSIZE
 * 里把客户区扩回整窗，仅留 1px NC 边距给 DWM 圆角遮罩做 AA。
 *
 * 关键：不能补 WS_CAPTION。它虽然能让本机 DWM 出投影，但也会给系统一个真标题栏：
 * 失焦/获焦时系统会按 caption 重画；按住标题栏进入 startSystemMove 的系统移动循环时，
 * 系统还会把原生标题栏盖在客户区顶部。最终样式就是无 WS_CAPTION，靠
 * WS_THICKFRAME + DwmExtendFrameIntoClientArea 保留 DWM 投影与贴靠。
 */
class NativeShadowFrameFilter : public QAbstractNativeEventFilter {
public:
    QSet<HWND> frames;
    QSet<HWND> movingFrames;

    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override {
        if (eventType != QByteArrayLiteral("windows_generic_MSG")) return false;
        MSG* msg = static_cast<MSG*>(message);
        if (!msg || !frames.contains(msg->hwnd)) return false;
        switch (msg->message) {
        case WM_ENTERSIZEMOVE:
            /* 新一轮移动/缩放开始，先丢掉上一轮可能残留的“正在移动”标记。 */
            movingFrames.remove(msg->hwnd);
            return false;
        case WM_MOVING:
            /* 只有用户拖动窗口才会收到 WM_MOVING；拖边缩放走 WM_SIZING，不参与贴顶放大。 */
            movingFrames.insert(msg->hwnd);
            return false;
        case WM_EXITSIZEMOVE:
            if (movingFrames.remove(msg->hwnd) && !IsZoomed(msg->hwnd)) {
                /* 自绘无边框窗不能保证系统 Aero Snap：插件窗手动 move() 完全不进系统移动
                   循环；宿主窗即使走 startSystemMove，去掉 WS_CAPTION 后也可能不触发。
                   在系统移动循环结束时补一次“贴顶 = 最大化”：指针落在工作区顶边 2px
                   内才认，避免普通靠上摆放被误放大。 */
                POINT pt = {};
                MONITORINFO mi = {};
                mi.cbSize = sizeof(mi);
                if (GetCursorPos(&pt) &&
                    GetMonitorInfoW(MonitorFromWindow(msg->hwnd, MONITOR_DEFAULTTONEAREST), &mi) &&
                    pt.y <= mi.rcWork.top + 2 &&
                    pt.x >= mi.rcWork.left && pt.x < mi.rcWork.right) {
                    ShowWindow(msg->hwnd, SW_MAXIMIZE);
                    *result = 0;
                    return true;
                }
            }
            return false;
        case WM_GETMINMAXINFO: {
            DefWindowProcW(msg->hwnd, msg->message, msg->wParam, msg->lParam);
            MINMAXINFO* mmi = reinterpret_cast<MINMAXINFO*>(msg->lParam);
            /* WS_POPUP 最大化默认铺满整块显示器、盖住任务栏；钳到最近显示器工作区。 */
            MONITORINFO mi = {};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(MonitorFromWindow(msg->hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
                mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
                mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
                mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
                mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
            }
            *result = 0;
            return true;
        }
        case WM_NCCALCSIZE:
            if (msg->wParam) {
                NCCALCSIZE_PARAMS* p = reinterpret_cast<NCCALCSIZE_PARAMS*>(msg->lParam);
                RECT* r = &p->rgrc[0];
                if (!IsZoomed(msg->hwnd)) {
                    r->left += 1;
                    r->top += 1;
                    r->right -= 1;
                    r->bottom -= 1;
                }
                *result = 0;
                return true;
            }
            /*
             * wParam=FALSE 的简单形式同样要走我们的 1px 客户区口径。Qt 在
             * 激活态变化/首次显示时会走这一支；不能交回 DefWindowProc，否则
             * 系统会重新计算非客户区，失焦/获焦时露出原生边框和标题栏。
             */
            {
                RECT* r = reinterpret_cast<RECT*>(msg->lParam);
                if (!IsZoomed(msg->hwnd)) {
                    r->left += 1;
                    r->top += 1;
                    r->right -= 1;
                    r->bottom -= 1;
                }
                *result = 0;
                return true;
            }
        case WM_NCACTIVATE:
            *result = DefWindowProcW(msg->hwnd, msg->message, msg->wParam, -1);
            return true;
        case WM_NCPAINT:
            *result = 0;
            return true;
        default:
            return false;
        }
    }
};

NativeShadowFrameFilter* s_nativeShadowFilter = nullptr;

void EnsureFilter() {
    if (!s_nativeShadowFilter) {
        s_nativeShadowFilter = new NativeShadowFrameFilter;
        qApp->installNativeEventFilter(s_nativeShadowFilter);
    }
}

void ApplyNativeShadowFrameForHwnd(HWND hwnd) {
    if (!hwnd) return;
    EnsureFilter();
    s_nativeShadowFilter->frames.insert(hwnd);

    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    /*
     * 参照宿主最终样式：WS_POPUP + WS_THICKFRAME + WS_SYSMENU + MIN/MAXBOX，明确不要
     * WS_CAPTION。WS_THICKFRAME 保留 DWM 阴影、拖边调整与 Win+方向贴靠；caption 一旦
     * 存在，系统移动循环会把原生标题栏画出来。下面 native filter 再把 NC 压到 1px。
     */
    style &= ~WS_CAPTION;
    style |= WS_POPUP | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    SetWindowLongPtrW(hwnd, GWL_STYLE, style);

    /* 1px 玻璃边：把 DWM 投影和圆角 AA 引到窗口边缘。 */
    MARGINS margins = {1, 1, 1, 1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    /* DWMWA_WINDOW_CORNER_PREFERENCE=33, DWMWCP_ROUND=2：Win11 圆角；Win10 返回失败无碍 */
    const int corner = 2;
    DwmSetWindowAttribute(hwnd, 33, &corner, sizeof(corner));

    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

} // namespace
#endif

#ifdef Q_OS_MACOS
/* macOS 圆角实现住 平台/mac/xjs_window_chrome_mac.mm（ObjC++），这里只留 C++ 窄口。 */
void ApplyMacWindowCorners(void* nsView, double radius);
#endif

extern "C" Q_DECL_EXPORT void XjsQTPluginWindowShadow(void* hwndRaw) {
#ifdef Q_OS_WIN
    /* 插件 DLL 没有自己的 native event filter，借主程序的这份给插件窗口套同款
       DWM 阴影/圆角；插件只按 HWND 调这个导出函数，不复制一套 WndProc。 */
    ApplyNativeShadowFrameForHwnd(static_cast<HWND>(hwndRaw));
#else
    Q_UNUSED(hwndRaw);
#endif
}

extern "C" Q_DECL_EXPORT void XjsQTPluginWindowShadowRemove(void* hwndRaw) {
#ifdef Q_OS_WIN
    /* 插件窗口销毁后把 HWND 从过滤表摘掉，避免 Windows 复用同一 HWND 时
       把 1px NC 口径误套到非插件窗口。 */
    if (!s_nativeShadowFilter || !hwndRaw) return;
    s_nativeShadowFilter->frames.remove(static_cast<HWND>(hwndRaw));
    s_nativeShadowFilter->movingFrames.remove(static_cast<HWND>(hwndRaw));
#else
    Q_UNUSED(hwndRaw);
#endif
}

void ApplyNativeShadowFrame(QWidget* w) {
#ifdef Q_OS_WIN
    if (!w) return;
    EnsureFilter();
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    if (!hwnd) return;
    ApplyNativeShadowFrameForHwnd(hwnd);
#elif defined(Q_OS_MACOS)
    /* macOS 没有 DWM：无边框窗要自己按系统窗口的圆角半径裁层，四角才能透出桌面。
       最大化/全屏必须归零：窗口已贴满工作区/屏幕，留圆角等于在屏幕四角挖洞漏桌面。 */
    if (!w) return;
    const bool square = WindowZoomed(w) || (w->windowState() & Qt::WindowFullScreen);
    ApplyMacWindowCorners(reinterpret_cast<void*>(w->winId()),
                          square ? 0.0 : double(dims::kMacWindowCorner));
#else
    Q_UNUSED(w);
#endif
}

void SetWindowCloaked(QWidget* w, bool on) {
#ifdef Q_OS_WIN
    if (!w) return;
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    if (!hwnd) return;
    /* DWMWA_CLOAK=13（Win8+）：让 DWM 暂停合成该窗；窗口仍可正常映射/收曝光/绘制，
       只是首帧画完前不显示，等首帧落背缓冲后再取消隐藏即可整帧出现。 */
    const BOOL cloak = on ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 13, &cloak, sizeof(cloak));
#else
    Q_UNUSED(w);
    Q_UNUSED(on);
#endif
}

void SetWindowTopmost(QWidget* w, bool on) {
#ifdef Q_OS_WIN
    /* 置顶只改 z-order：setWindowFlag(Qt::WindowStaysOnTopHint) 会先 hide 再等 show，
       可见窗会闪一帧；SetWindowPos 加 SWP_NOACTIVATE 不重建窗口、不动前台。 */
    if (!w) return;
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    if (!hwnd) return;
    SetWindowPos(hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
#else
    if (!w) return;
    QWindow* wh = w->windowHandle();
    if (!wh) { w->winId(); wh = w->windowHandle(); }
    if (!wh) return;
    if (wh->flags().testFlag(Qt::WindowStaysOnTopHint) == on) return;
    const bool vis = wh->isVisible();
    wh->setFlag(Qt::WindowStaysOnTopHint, on);
    if (vis && !wh->isVisible()) wh->setVisible(true);
#endif
}

bool SetWindowToolWindow(QWidget* w, bool tool) {
#ifdef Q_OS_WIN
    /* 任务栏图标只改 GWL_EXSTYLE 的 WS_EX_TOOLWINDOW 位（参照 ApplyTaskbarIcon：
       宿主全程没动过窗口样式，只读写这一个扩展位）。Qt 的 setWindowFlag(Qt::Tool)
       在 Windows 上会销毁重建原生窗：DWM 圆角/投影、WS_EX_TOPMOST、native filter 登记的
       HWND 全要重装，show() 还会抢前台闪一帧。返回“是否真的改过”，供可见性翻转用。 */
    if (!w) return false;
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    if (!hwnd) return false;
    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const bool cur = (ex & WS_EX_TOOLWINDOW) != 0;
    if (cur == tool) return false;
    const LONG_PTR next = tool ? (ex | WS_EX_TOOLWINDOW) : (ex & ~WS_EX_TOOLWINDOW);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, next);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    return true;
#else
    /* 非 Windows：任务栏/Alt+Tab 归属由 Qt::Tool 决定（xcb 落成 _NET_WM_WINDOW_TYPE 与
       skip-taskbar），只能在 Qt 层改；改完若 Qt 把窗 UNMAP 了，按原可见状态补回，
       不新增可见性状态。 */
    if (!w) return false;
    QWindow* wh = w->windowHandle();
    if (!wh) return false;
    if (wh->flags().testFlag(Qt::Tool) == tool) return false;
    const bool vis = wh->isVisible();
    wh->setFlag(Qt::Tool, tool);
    if (vis && !wh->isVisible()) wh->setVisible(true);
    return true;
#endif
}

bool WindowZoomed(QWidget* w) {
#ifdef Q_OS_WIN
    /*
     * Qt 的自绘标题栏按钮不能直接用 showMaximized()：本机 Win11 实测它只把窗框
     * SetWindowPos 到工作区，style 仍是 0x96CF0000、IsZoomed=false，客户区被
     * WM_NCCALCSIZE 再缩 1px；第二次点击又走 showMaximized()，无法还原。
     * Windows 分支统一走原生 ShowWindow(SW_MAXIMIZE / SW_RESTORE)，状态判断走
     * IsZoomed；Linux/macOS 仍用 Qt 的窗口状态语义。
     */
    if (!w) return false;
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    return hwnd && IsZoomed(hwnd);
#else
    return w && w->isMaximized();
#endif
}

void SetWindowZoomed(QWidget* w, bool on) {
#ifdef Q_OS_WIN
    if (!w) return;
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    if (!hwnd) return;
    ShowWindow(hwnd, on ? SW_MAXIMIZE : SW_RESTORE);
#else
    if (!w) return;
    if (on) w->showMaximized();
    else w->showNormal();
#endif
}

void SyncChildTopmost(QWidget* child, bool on) {
    if (!child) return;
#ifdef Q_OS_WIN
    SetWindowTopmost(child, on);
#else
    QWindow* wh = child->windowHandle();
    if (!wh) { child->winId(); wh = child->windowHandle(); }
    if (!wh) return;
    if (wh->flags().testFlag(Qt::WindowStaysOnTopHint) == on) return;
    const bool vis = wh->isVisible();
    wh->setFlag(Qt::WindowStaysOnTopHint, on);
    if (vis && !wh->isVisible()) wh->setVisible(true);
#endif
}

} // namespace xjs
