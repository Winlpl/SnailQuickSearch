/*
 * xjs_plugin_window.h — Qt 版「窗口型插件」公共窗口基类（跨平台）
 *
 * 原 Windows 窗口型插件（manifest 类型 "app"）是自建 HWND + 自绘；
 * 本头把同一套窗口语义搬到 Qt：**系统原生标题栏**（三端自动跟平台风格，交通灯/
 * 标题栏按钮都由系统画）、插件自绘内容、以及一套"Win32 消息桥"——
 * 插件源码里原有的 WndProc 可以按消息名原样保留，事件由 QWidget 转成
 * WM_MOUSEMOVE / WM_LBUTTONDOWN / WM_KEYDOWN / WM_CHAR / WM_TIMER / WM_PAINT…
 *
 * 标题栏口径（2026-12-07 起）：
 *   窗口不再 frameless，最小化/最大化/关闭/拖动/边缘缩放全归系统装饰。
 *   插件源码里那份自绘标题栏仍在（它按"含标题栏的整窗坐标"排版），
 *   由 SetChromeHeight 报高度后，基类在绘制与输入两端整体偏移一条把它裁掉，
 *   插件布局与命中代码一行不用改。新插件直接写 SetChromeHeight 同样的值即可。
 *
 * 跨平台要点：
 *   - 坐标一律逻辑像素（Qt 的设备无关像素）。原源码里的 S(v) 在 Qt 版定义为
 *     v（不是 v*dpi）：高 DPI 下 Qt 自动按 devicePixelRatio 放大，视觉与 Windows
 *     物理像素口径一致。
 *   - 消息里的 POINT/RECT 是逻辑像素；KILL/SetTimer 映射到 QTimer。
 *   - 插件窗口构造时写动态属性 xjsPluginId / xjsPluginTitle，并由窗口基类
 *     自己签发 xjsPluginToken；宿主只按 token 找插件、转发控制消息，不直接抓帧/注入。
 */
#pragma once

/* Windows 上不能自定义 BOOL/HWND/RECT —— Qt 的 qwindowdefs_win.h 会拉进真 windows.h，
   两套类型重定义必炸。这里先拉真头，再只补"本插件需要但 windows.h 没有"的少量符号；
   Linux/macOS 才用下面的最小 Win32 类型脚手架。 */
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>   /* GET_X_LPARAM / GET_Y_LPARAM */
#endif

#include "xjs_plugin_sdk.h"

#include <QApplication>
#include <QStringList>
#include <QJsonArray>
#include <QImage>
#include <QBuffer>
#include <QAtomicInteger>
#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QEnterEvent>
#include <QGuiApplication>
#include <QHash>
#include <QIcon>
#include <QInputMethodEvent>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QResizeEvent>
#include <QScreen>
#include <QShowEvent>
#include <QStorageInfo>
#include <QTimer>
#include <QUrl>
#include <QWheelEvent>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

/* ==================== 最小 Win32 类型/常量（Linux/macOS 脚手架；Windows 用真 windows.h） ==================== */
#ifndef _WIN32
#ifndef XJSP_QT_WIN32_TYPES
#define XJSP_QT_WIN32_TYPES

typedef int BOOL;
typedef unsigned char BYTE;
typedef unsigned short WORD;
typedef unsigned int UINT;
typedef uint32_t DWORD;
typedef long LONG;   /* 与 xunjieso.h 的 LONG 一致 (Linux long = 64 位) */
typedef uintptr_t WPARAM;
typedef intptr_t LPARAM;
typedef intptr_t LRESULT;
typedef uintptr_t ULONG_PTR;
typedef uintptr_t UINT_PTR;
typedef unsigned long long ULONGLONG;
typedef void* HBITMAP;
typedef void* HWND;
typedef void* HDC;
typedef void* HANDLE;
typedef void* HGLOBAL;
typedef void* HIMC;

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif
#ifndef NULL
#define NULL nullptr
#endif
#define swprintf_s(buf, ...) swprintf((buf), sizeof(buf) / sizeof(wchar_t), __VA_ARGS__)
#define swscanf_s swscanf
#ifndef CALLBACK
#define CALLBACK
#endif
#ifndef WINAPI
#define WINAPI
#endif

struct POINT {
    LONG x = 0;
    LONG y = 0;
};
struct RECT {
    LONG left = 0, top = 0, right = 0, bottom = 0;
};
struct ULARGE_INTEGER {
    unsigned long long QuadPart = 0;
};

/* 跨线程资源锁：插件源码按 Win32 CRITICAL_SECTION 名调用；Linux 用 std::mutex 等价实现。 */
struct CRITICAL_SECTION {
    std::mutex m;
};
inline void InitializeCriticalSection(CRITICAL_SECTION* cs) { if (cs) { /* std::mutex 默认构造即可 */ } }
inline void EnterCriticalSection(CRITICAL_SECTION* cs) { if (cs) cs->m.lock(); }
inline void LeaveCriticalSection(CRITICAL_SECTION* cs) { if (cs) cs->m.unlock(); }
inline void DeleteCriticalSection(CRITICAL_SECTION* cs) { (void)cs; }
struct MINMAXINFO {
    POINT ptReserved;
    POINT ptMaxSize;
    POINT ptMaxPosition;
    POINT ptMinTrackSize;
    POINT ptMaxTrackSize;
};

#define LOWORD(v) ((WORD)((uintptr_t)(v) & 0xffffu))
#define HIWORD(v) ((WORD)(((uintptr_t)(v) >> 16) & 0xffffu))
#define MAKELONG(a, b) ((LONG)((WORD)(a) | ((DWORD)((WORD)(b)) << 16)))
#define MAKELPARAM(x, y) ((LPARAM)((LONG)(((WORD)(x)) | ((DWORD)((WORD)(y)) << 16))))
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#define GET_WHEEL_DELTA_WPARAM(wp) ((int)(short)HIWORD(wp))
#define MAKEWPARAM(lo, hi) ((WPARAM)((DWORD)(lo) | ((DWORD)(hi) << 16)))

#define WM_CREATE            0x0001
#define WM_DESTROY           0x0002
#define WM_SIZE              0x0005
#define WM_SETICON           0x0080
#define WM_NCCREATE          0x0081
#ifndef WM_IME_CHAR
#define WM_IME_CHAR 0x0286
#endif
#ifndef WM_IME_STARTCOMPOSITION
#define WM_IME_STARTCOMPOSITION 0x010D
#endif
#ifndef WM_IME_COMPOSITION
#define WM_IME_COMPOSITION 0x010F
#endif
#ifndef WM_SETCURSOR
#define WM_SETCURSOR 0x0020
#endif
#ifndef WM_ACTIVATE
#define WM_ACTIVATE 0x0006
#endif
#ifndef WA_INACTIVE
#define WA_INACTIVE 0
#endif
#ifndef WM_CLOSE
#define WM_CLOSE 0x0010
#endif
#ifndef CW_USEDEFAULT
#define CW_USEDEFAULT ((int)0x80000000)
#endif
#ifndef GCS_COMPSTR
#define GCS_COMPSTR 0x0008
#endif
#ifndef GCS_RESULTSTR
#define GCS_RESULTSTR 0x0800
#endif
#define WM_NCCALCSIZE        0x0083
#define WM_NCACTIVATE        0x0086
#define WM_NCPAINT           0x0085
#define WM_GETMINMAXINFO     0x0024
#define WM_NCHITTEST         0x0084
#define WM_SYSCOMMAND        0x0112
#define WM_KEYDOWN           0x0100
#define WM_KEYUP             0x0101
#define WM_CHAR              0x0102
#define WM_SYSKEYDOWN        0x0104
#define WM_TIMER             0x0113
#define WM_MOUSEMOVE         0x0200
#define WM_LBUTTONDOWN       0x0201
#define WM_LBUTTONUP         0x0202
#define WM_LBUTTONDBLCLK     0x0203
#define WM_RBUTTONDOWN       0x0204
#define WM_RBUTTONUP         0x0205
#define WM_MBUTTONDOWN       0x0207
#define WM_MBUTTONUP         0x0208
#define WM_MOUSEWHEEL        0x020A
#define WM_XBUTTONDOWN       0x020B
#define WM_XBUTTONUP         0x020C
#define WM_MOUSELEAVE        0x02A3
#define WM_ERASEBKGND        0x0014
#define WM_PAINT             0x000F
#define WM_CONTEXTMENU       0x007B
#define WM_CAPTURECHANGED    0x0215
#define WM_DPICHANGED        0x02E0
#define WM_APP               0x8000

#define SC_KEYMENU           0xF100
#define SW_SHOW              5
#define SW_RESTORE           9
#define SW_MINIMIZE          6
#define SW_MAXIMIZE          3
#define SW_HIDE              0
#define SW_SHOWNORMAL        1

typedef void* HMONITOR;
struct MONITORINFO {
    RECT rcMonitor;
    RECT rcWork;
    DWORD dwFlags = 0;
};
#define MONITOR_DEFAULTTONEAREST 2

#define HTCLIENT             1
#define HTCAPTION            2
#define HTLEFT               10
#define HTRIGHT              11
#define HTTOP                12
#define HTTOPLEFT            13
#define HTTOPRIGHT           14
#define HTBOTTOM             15
#define HTBOTTOMLEFT         16
#define HTBOTTOMRIGHT        17

#define GWL_EXSTYLE          (-20)
#define WS_EX_TOPMOST        0x00000008L
#define WS_EX_TOOLWINDOW     0x00000080L
#define SWP_NOSIZE           0x0001
#define SWP_NOMOVE           0x0002
#define SWP_NOZORDER         0x0004
#define SWP_NOACTIVATE       0x0010
#define HWND_TOPMOST         ((HWND)-1)
#define HWND_NOTOPMOST       ((HWND)-2)
#define HWND_TOP             ((HWND)0)

#define VK_BACK              0x08
#define VK_TAB               0x09
#define VK_RETURN            0x0D
#define VK_SHIFT             0x10
#define VK_CONTROL           0x11
#define VK_MENU              0x12
#define VK_ESCAPE            0x1B
#define VK_SPACE             0x20
#define VK_END               0x23
#define VK_HOME              0x24
#define VK_PRIOR             0x21
#define VK_NEXT              0x22
#define VK_LEFT              0x25
#define VK_UP                0x26
#define VK_RIGHT             0x27
#define VK_DOWN              0x28
#define VK_DELETE            0x2E
#define VK_F4                0x73
#define VK_F5                0x74
#define XBUTTON1             0x0001
#define XBUTTON2             0x0002

#define IDC_ARROW            1
#define IDC_IBEAM            2
#define IDC_SIZEWE           3
#define IDC_HAND             4

#define SPI_GETWORKAREA      0x0030
#define MB_OK                0
#define COLOR_WINDOW         5

typedef uint32_t COLORREF;
#define RGB(r, g, b) ((COLORREF)(((uint8_t)(r)) | (((COLORREF)(uint8_t)(g)) << 8) | (((COLORREF)(uint8_t)(b)) << 16)))
#define GetRValue(c) ((int)((c) & 0xff))
#define GetGValue(c) ((int)(((c) >> 8) & 0xff))
#define GetBValue(c) ((int)(((c) >> 16) & 0xff))

#endif   // XJSP_QT_WIN32_TYPES
#endif   // !_WIN32

namespace xjsp {

class Window;

/* 本插件进程内的窗口表：token -> Window。每个插件 DLL 各有一份；
   token 带插件 id 前缀，跨 DLL 不会撞。只由窗口构造/析构与控件消息使用，恒 UI 线程。 */
inline QHash<QString, Window*>& WindowRegistry()
{
    static QHash<QString, Window*> registry;
    return registry;
}

/* token 由插件窗口自己签发：插件 id + 指针 + 进程内序号。宿主只转抄，不另发 token。 */
inline QString MakeWindowToken(const QString& pluginId, const Window* w)
{
    static QAtomicInteger<quint64> seq{ 1 };
    const quint64 n = seq.fetchAndAddRelaxed(1);
    return QStringLiteral("%1-%2-%3")
        .arg(pluginId)
        .arg(reinterpret_cast<quintptr>(w), 0, 16)
        .arg(n, 0, 16);
}

/* 当前鼠标事件窗口 / 键盘修饰符：Win32 兼容小口（GetKeyState/SetCursor）用。 */
Window* CurrentWindow();
Window*& CurrentWindowRef();
Qt::KeyboardModifiers& ModifiersRef();

class Window : public QWidget {
public:
    typedef LRESULT (*Proc)(HWND, UINT, WPARAM, LPARAM);

    explicit Window(const QString& pluginId, const QString& title, QWidget* parent = nullptr);
    ~Window() override;

    QString Token() const { return property("xjsPluginToken").toString(); }
    void SetMessageProc(Proc p) { m_proc = p; }
    Proc MessageProc() const { return m_proc; }
    /* 文件拖入：插件不必自己实现 OLE IDropTarget，Qt 的 MIME 拖放统一转成路径列表。 */
    void SetFileDropHandler(std::function<void(const QStringList&)> f) { m_drop = std::move(f); }
    void SetPluginId(const QString& id) { setProperty("xjsPluginId", id); }
    QString PluginId() const { return property("xjsPluginId").toString(); }
    void SetPluginTitle(const QString& t) { setProperty("xjsPluginTitle", t); setWindowTitle(t); }
    /* 插件自绘标题栏的高度（DIP）。窗口已改系统原生标题栏，这段区域不再显示，
       但插件内部布局与命中计算仍按"含标题栏"的整窗坐标走 —— 基类用它在
       绘制/输入两端做同一偏移，插件源码一行不用改。 */
    void SetChromeHeight(int h) {
        m_chromeH = qMax(0, h);
#ifdef _WIN32
        /* 自绘标题栏插件（m_chromeH==0）：窗口本来就是无系统标题栏的样式，
           提前按 Qt 的 FramelessWindowHint 建原生窗，让 Qt 的 frame margins 保持 0；
           否则 Qt 仍按 WS_OVERLAPPEDWINDOW 的标题栏边距解释外框，任何移动/外部
           WM_WINDOWPOSCHANGED 都会把宽度改掉 12px（拖出屏幕再拖回的黑边根因）。
           系统投影/1px NC 口径由 showEvent 里向宿主申请的 shadow proc 补。 */
        if (m_chromeH == 0 && !isVisible() && !(windowFlags() & Qt::FramelessWindowHint))
            setWindowFlag(Qt::FramelessWindowHint, true);
#endif
    }
    int ChromeHeight() const { return m_chromeH; }

    QPainter* CurrentPainter() const { return m_painter; }

    void SetMessageTimer(int id, int ms);
    void KillMessageTimer(int id);
    void KillAllMessageTimers();
    bool PostMessageToWindow(UINT msg, WPARAM wp, LPARAM lp);

    void ShowCentered(int w, int h);
    void RestoreFrame(int x, int y, int w, int h);
    void SetTopmost(bool on);
    bool IsTopmostWindow() const { return (windowFlags() & Qt::WindowStaysOnTopHint) != 0; }

    void InvalidateClientRect(const RECT* rc = nullptr);
    void SetCursorById(int id);

    /* 供 Win32 兼容函数读取 */
    Qt::KeyboardModifiers LastModifiers() const { return m_mods; }

protected:
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void showEvent(QShowEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void inputMethodEvent(QInputMethodEvent* e) override;
    void leaveEvent(QEvent* e) override;
    void closeEvent(QCloseEvent* e) override;
    void changeEvent(QEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;
    void enterEvent(QEnterEvent* e) override;
    bool event(QEvent* e) override;

private:
    void ForwardMouse(UINT msg, const QPointF& local, Qt::MouseButton button,
                      Qt::MouseButtons buttons, Qt::KeyboardModifiers mods);
    int HitTest(const QPointF& global) const;
    void ApplySystemWindowAction();
    void ReapplyTopmost();

    Proc m_proc = nullptr;
    QPainter* m_painter = nullptr;
    Qt::KeyboardModifiers m_mods = Qt::NoModifier;
    QHash<int, QTimer*> m_timers;
    std::function<void(const QStringList&)> m_drop;
    bool m_inResize = false;
    int m_chromeH = 0;   /* 插件自绘标题栏高度；>0 = 原生标题栏模式（见 SetChromeHeight） */
    /* 标题栏拖动延迟到真正移动才启动：先让插件收到 WM_LBUTTONDOWN，
       否则标题栏里的自绘输入框/按钮永远点不到（原版 WM_NCHITTEST 把整条标题栏算 HTCAPTION）。 */
    bool m_titleDragPending = false;
    bool m_titleDragging = false;
    QPointF m_titleDragOrigin;
    QPoint m_titleDragWindowPos;
#ifdef _WIN32
    /* 原生整窗矩形（物理像素）+ 起拖时 DPR：标题栏拖动按整窗平移，不能走 QWidget::move()。
       QWidget::move() 会按 Qt 计算的 frame margins 反复修正位置，而插件窗的 1px NC 由宿主
       native filter 接管，实测整窗外框宽度会被撑大 12~14px（右边生出一条黑边，拖出屏幕再
       拖回也回不去）。这里直接 SetWindowPos(SWP_NOSIZE) 平移整窗，尺寸永不变。 */
    RECT m_titleDragNativeRect = {};
    qreal m_titleDragDpr = 1.0;
#endif
};

inline Window*& CurrentWindowRef()
{
    static Window* s_current = nullptr;
    return s_current;
}
inline Window* CurrentWindow() { return CurrentWindowRef(); }
inline Qt::KeyboardModifiers& ModifiersRef()
{
    static Qt::KeyboardModifiers s_mods = Qt::NoModifier;
    return s_mods;
}

/* ==================== Win32 兼容小口（只覆盖窗口型插件源码的实际调用面） ==================== */
inline Window* W(HWND h) { return reinterpret_cast<Window*>(h); }
inline HWND ToHWND(Window* w) { return reinterpret_cast<HWND>(w); }

inline BOOL GetClientRect(HWND h, RECT* rc)
{
    if (!rc) return FALSE;
    const Window* w = W(h);
    if (!w) return FALSE;
    rc->left = 0;
    rc->top = 0;
    rc->right = w->width();
    /* 虚拟客户区：加上插件自绘标题栏那一条，插件布局才与自绘时代同尺寸 */
    rc->bottom = w->height() + w->ChromeHeight();
    return TRUE;
}

inline BOOL GetWindowRect(HWND h, RECT* rc)
{
    if (!rc) return FALSE;
    const Window* w = W(h);
    if (!w) return FALSE;
    const QRect g = w->frameGeometry();
    rc->left = g.left();
    rc->top = g.top();
    rc->right = g.right() + 1;
    rc->bottom = g.bottom() + 1;
    return TRUE;
}

inline HWND GetDesktopWindow() { return nullptr; }

inline HMONITOR MonitorFromWindow(HWND h, DWORD)
{
    Window* w = W(h);
    QScreen* s = w ? w->screen() : QGuiApplication::primaryScreen();
    return reinterpret_cast<HMONITOR>(s);
}

inline BOOL GetMonitorInfoW(HMONITOR m, MONITORINFO* mi)
{
    QScreen* s = reinterpret_cast<QScreen*>(m);
    if (!s || !mi) return FALSE;
    const QRect g = s->geometry();
    const QRect a = s->availableGeometry();
    mi->rcMonitor.left = g.left(); mi->rcMonitor.top = g.top();
    mi->rcMonitor.right = g.right() + 1; mi->rcMonitor.bottom = g.bottom() + 1;
    mi->rcWork.left = a.left(); mi->rcWork.top = a.top();
    mi->rcWork.right = a.right() + 1; mi->rcWork.bottom = a.bottom() + 1;
    return TRUE;
}

inline BOOL IntersectRect(RECT* dst, const RECT* a, const RECT* b)
{
    if (!dst || !a || !b) return FALSE;
    RECT r;
    r.left = std::max(a->left, b->left);
    r.top = std::max(a->top, b->top);
    r.right = std::min(a->right, b->right);
    r.bottom = std::min(a->bottom, b->bottom);
    *dst = r;
    return r.left < r.right && r.top < r.bottom;
}

inline BOOL ScreenToClient(HWND h, POINT* pt)
{
    if (!pt) return FALSE;
    Window* w = W(h);
    if (!w) return FALSE;
    const QPoint p = w->mapFromGlobal(QPoint(int(pt->x), int(pt->y)));
    pt->x = p.x();
    pt->y = p.y() + w->ChromeHeight();   /* 设备 y → 插件"含标题栏"坐标 */
    return TRUE;
}

inline BOOL ClientToScreen(HWND h, POINT* pt)
{
    if (!pt) return FALSE;
    Window* w = W(h);
    if (!w) return FALSE;
    const QPoint p = w->mapToGlobal(QPoint(int(pt->x), int(pt->y) - w->ChromeHeight()));
    pt->x = p.x();
    pt->y = p.y();
    return TRUE;
}

inline HWND SetCapture(HWND h)
{
    Window* w = W(h);
    if (w) {
        CurrentWindowRef() = w;
        w->grabMouse();
    }
    return h;
}
inline BOOL ReleaseCapture()
{
    Window* w = CurrentWindowRef();
    if (w && w->isVisible()) w->releaseMouse();
    CurrentWindowRef() = nullptr;
    return TRUE;
}
inline HWND GetCapture() { return reinterpret_cast<HWND>(CurrentWindowRef()); }

inline void SetFocus(HWND h)
{
    Window* w = W(h);
    if (w) w->setFocus(Qt::OtherFocusReason);
}

inline void InvalidateRect(HWND h, const RECT* rc, BOOL)
{
    Window* w = W(h);
    if (w) w->InvalidateClientRect(rc);
}

inline UINT_PTR SetTimer(HWND h, UINT_PTR id, UINT ms, void*)
{
    Window* w = W(h);
    if (!w) return 0;
    w->SetMessageTimer(int(id), int(ms));
    return id;
}
inline BOOL KillTimer(HWND h, UINT_PTR id)
{
    Window* w = W(h);
    if (!w) return FALSE;
    w->KillMessageTimer(int(id));
    return TRUE;
}

inline BOOL PostMessageW(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    Window* w = W(h);
    return (w && w->PostMessageToWindow(msg, wp, lp)) ? TRUE : FALSE;
}
inline LRESULT SendMessageW(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    Window* w = W(h);
    return (w && w->MessageProc()) ? w->MessageProc()(h, msg, wp, lp) : 0;
}

inline short GetKeyState(int vk)
{
    const Qt::KeyboardModifiers m = ModifiersRef();
    bool on = false;
    if (vk == VK_SHIFT) on = (m & Qt::ShiftModifier) != 0;
    else if (vk == VK_CONTROL) on = (m & Qt::ControlModifier) != 0;
    else if (vk == VK_MENU) on = (m & Qt::AltModifier) != 0;
    return on ? short(-32768) : short(0);   /* 0x8000 高字位 = 按下; 直接写 0x8000 会触发常量截断告警 */
}

inline int LoadCursorW(void*, 
#ifdef _WIN32
                       const wchar_t* id
#else
                       int id
#endif
                       )
{
#ifdef _WIN32
    return int(reinterpret_cast<size_t>(id) & 0xFFFFu);   /* IDC_* 是 MAKEINTRESOURCE 指针, 资源号在低 16 位 */
#else
    return id;
#endif
}
inline int SetCursor(int id)
{
    if (Window* w = CurrentWindow()) w->SetCursorById(id);
    return id;
}

inline BOOL ShowWindow(HWND h, int cmd)
{
    Window* w = W(h);
    if (!w) return FALSE;
    if (cmd == SW_MINIMIZE) w->showMinimized();
    else if (cmd == SW_MAXIMIZE) w->showMaximized();
    else if (cmd == SW_RESTORE) w->showNormal();
    else if (cmd == SW_HIDE) w->hide();
    else w->show();
    return TRUE;
}
inline BOOL IsZoomed(HWND h) { Window* w = W(h); return (w && w->isMaximized()) ? TRUE : FALSE; }
inline BOOL IsIconic(HWND h) { Window* w = W(h); return (w && w->isMinimized()) ? TRUE : FALSE; }
inline BOOL DestroyWindow(HWND h) { Window* w = W(h); if (w) w->close(); return TRUE; }

inline LONG GetWindowLongW(HWND h, int which)
{
    Window* w = W(h);
    if (!w) return 0;
    if (which == GWL_EXSTYLE) return w->IsTopmostWindow() ? WS_EX_TOPMOST : 0;
    return 0;
}

inline BOOL SetWindowPos(HWND h, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    Window* w = W(h);
    if (!w) return FALSE;
    if (after == HWND_TOPMOST) w->SetTopmost(true);
    else if (after == HWND_NOTOPMOST) w->SetTopmost(false);
    if (!(flags & SWP_NOMOVE) || !(flags & SWP_NOSIZE)) {
        QRect g = w->geometry();
        if (!(flags & SWP_NOMOVE)) g.moveTo(x, y);
        if (!(flags & SWP_NOSIZE)) { g.setWidth(cx); g.setHeight(cy); }
        w->setGeometry(g);
    }
    if (!(flags & SWP_NOACTIVATE) && w->isVisible()) w->raise();
    return TRUE;
}

inline BOOL SystemParametersInfoW(UINT action, UINT, void* param, UINT)
{
    if (action != SPI_GETWORKAREA || !param) return FALSE;
    RECT* rc = static_cast<RECT*>(param);
    const QRect a = QGuiApplication::primaryScreen()->availableGeometry();
    rc->left = a.left(); rc->top = a.top(); rc->right = a.right() + 1; rc->bottom = a.bottom() + 1;
    return TRUE;
}

inline unsigned long long GetTickCount64()
{
    return (unsigned long long)QDateTime::currentMSecsSinceEpoch();
}

inline UINT GetDpiForWindow(HWND) { return 96; }

inline LRESULT DefWindowProcW(HWND, UINT, WPARAM, LPARAM) { return 0; }

/* 兼容面：系统光标与 IME 锚点在 Qt 版没有原生等价物，自绘光标由插件自己画。 */
inline HDC GetDC(HWND) { return reinterpret_cast<HDC>(1); }
inline int ReleaseDC(HWND, HDC) { return 1; }
inline BOOL CreateCaret(HWND, HBITMAP, int, int) { return TRUE; }
inline BOOL SetCaretPos(int, int) { return TRUE; }
inline BOOL ShowCaret(HWND) { return TRUE; }
inline BOOL HideCaret(HWND) { return TRUE; }
inline BOOL DestroyCaret() { return TRUE; }
inline HIMC ImmGetContext(HWND) { return nullptr; }
inline BOOL ImmSetCompositionWindow(HIMC, const void*) { return TRUE; }
inline BOOL ImmReleaseContext(HWND, HIMC) { return TRUE; }

inline BOOL ShellExecuteW(HWND, const wchar_t*, const wchar_t* file, const wchar_t*,
                          const wchar_t*, int)
{
    if (!file) return FALSE;
    return QDesktopServices::openUrl(QUrl::fromUserInput(QString::fromStdWString(file))) ? TRUE : FALSE;
}

inline BOOL GetDiskFreeSpaceExW(const wchar_t* root, void*, void* totalOut, void* freeOut)
{
    if (!root) return FALSE;
    const QStorageInfo si(QString::fromStdWString(root));
    if (!si.isValid() || si.bytesTotal() <= 0) return FALSE;
    if (totalOut) *static_cast<unsigned long long*>(totalOut) = (unsigned long long)si.bytesTotal();
    if (freeOut) *static_cast<unsigned long long*>(freeOut) = (unsigned long long)si.bytesAvailable();
    return TRUE;
}

inline int _wtoi(const wchar_t* s)
{
    return s ? int(wcstol(s, nullptr, 10)) : 0;
}
inline long long _wtoi64(const wchar_t* s)
{
    return s ? wcstoll(s, nullptr, 10) : 0;
}

inline QColor ColorFromRef(COLORREF c, int a = 255)
{
    return QColor(GetRValue(c), GetGValue(c), GetBValue(c), a);
}

}   // namespace xjsp

#ifdef _WIN32
namespace xjsp {
inline void CallHostShadowProc(const char* name, void* hwnd)
{
    using ShadowFn = void (*)(void*);
    ShadowFn fn = reinterpret_cast<ShadowFn>(GetProcAddress(
        GetModuleHandleW(nullptr), name));
    if (fn) fn(hwnd);
}
}   // namespace xjsp
#endif

#if defined(__APPLE__)
/* macOS：插件 dylib 默认拿不到宿主导出的外观入口（主程序不 -export_dynamic），
   所以插件自己用 Cocoa 运行时把 frameless 窗口裁成和宿主同口径的圆角
   （contentView 层裁圆 + 窗口底色清掉 + 按新形状重算阴影），不依赖宿主符号。
   这里不开 objc 头：本头非 Windows 分支已 typedef BOOL，objc/objc.h 会撞类型；
   只用 objc_msgSend 按调用点强转。 */
extern "C" {
void* objc_msgSend(void);
void* sel_registerName(const char*);
void* objc_getClass(const char*);
}

namespace xjsp {
inline void ApplyMacPluginCorners(void* nsViewRaw, double radius = 10.0)
{
    if (!nsViewRaw) return;
    using Id = void*;
    using Sel = void*;
    Id view = nsViewRaw;
    Id win = reinterpret_cast<Id (*)(Id, Sel)>(objc_msgSend)(
        view, sel_registerName("window"));
    if (!win) return;
    /* 最大化/全屏时不裁圆：否则贴满屏幕还留四个"洞"，与宿主口径一致。 */
    const unsigned long mask = reinterpret_cast<unsigned long (*)(Id, Sel)>(objc_msgSend)(
        win, sel_registerName("styleMask"));
    const signed char zoomed = reinterpret_cast<signed char (*)(Id, Sel)>(objc_msgSend)(
        win, sel_registerName("isZoomed"));
    const double r = (zoomed || (mask & (1UL << 14))) ? 0.0 : radius;
    reinterpret_cast<void (*)(Id, Sel, signed char)>(objc_msgSend)(
        win, sel_registerName("setOpaque:"), 0);
    Id colorCls = objc_getClass("NSColor");
    if (colorCls) {
        Id clear = reinterpret_cast<Id (*)(Id, Sel)>(objc_msgSend)(
            colorCls, sel_registerName("clearColor"));
        if (clear) {
            reinterpret_cast<void (*)(Id, Sel, Id)>(objc_msgSend)(
                win, sel_registerName("setBackgroundColor:"), clear);
        }
    }
    Id content = reinterpret_cast<Id (*)(Id, Sel)>(objc_msgSend)(
        win, sel_registerName("contentView"));
    if (!content) return;
    reinterpret_cast<void (*)(Id, Sel, signed char)>(objc_msgSend)(
        content, sel_registerName("setWantsLayer:"), 1);
    Id layer = reinterpret_cast<Id (*)(Id, Sel)>(objc_msgSend)(
        content, sel_registerName("layer"));
    if (layer) {
        reinterpret_cast<void (*)(Id, Sel, double)>(objc_msgSend)(
            layer, sel_registerName("setCornerRadius:"), r);
        reinterpret_cast<void (*)(Id, Sel, signed char)>(objc_msgSend)(
            layer, sel_registerName("setMasksToBounds:"), 1);
    }
    reinterpret_cast<void (*)(Id, Sel)>(objc_msgSend)(win, sel_registerName("invalidateShadow"));
}
}   // namespace xjsp
#endif

/* ==================== Window 实现（header-only） ==================== */
namespace xjsp {

/* 插件窗的设计尺寸（如空间地图 1150×800）按大屏定，在笔记本 / 虚拟机的小工作区里
   会超出屏幕：右边缘连同关闭钮落到屏外，用户只能靠键盘关窗。ShowCentered 按工作区
   收尺寸，FitWindowToScreen 兜住"按 Storage 记忆坐标恢复"那条路径。
   最小尺寸只"收"不放：批量重命名 780×540、SQL 生成器 780×520 是插件自己声明的下限，
   不能被这里的 820×560 抬回去。 */
inline QSize FitSizeToScreen(const QRect& avail, int w, int h)
{
    return QSize(qMin(w, avail.width()), qMin(h, avail.height()));
}

inline void FitWindowToScreen(QWidget* w)
{
    if (!w) return;
    QScreen* s = w->screen();
    if (!s) s = QGuiApplication::primaryScreen();
    if (!s) return;
    const QRect a = s->availableGeometry();
    if (a.isEmpty()) return;
    const QSize curMin = w->minimumSize();
    if (curMin.width() > a.width() || curMin.height() > a.height())
        w->setMinimumSize(FitSizeToScreen(a, curMin.width(), curMin.height()));
    const QRect g = w->frameGeometry();
    /* 原生标题栏：frame 比客户区多出装饰，setGeometry 设的是客户区，差值要补回去 */
    const QRect c = w->geometry();
    const int dx = c.width() - g.width();
    const int dy = c.height() - g.height();
    const QSize fit = FitSizeToScreen(a, g.width(), g.height());
    int x = g.x();
    int y = g.y();
    if (x + fit.width() > a.right() + 1) x = a.right() + 1 - fit.width();
    if (y + fit.height() > a.bottom() + 1) y = a.bottom() + 1 - fit.height();
    if (x < a.x()) x = a.x();
    if (y < a.y()) y = a.y();
    if (x != g.x() || y != g.y() || fit.width() != g.width() || fit.height() != g.height())
        w->setGeometry(x, y, fit.width() + dx, fit.height() + dy);
}

inline Window::Window(const QString& pluginId, const QString& title, QWidget* parent)
    : QWidget(parent)
{
    /* 原生标题栏：标题、最小化/最大化/关闭都交给系统，三端自动跟平台风格
       （macOS 交通灯、Windows 标题栏、Linux 由 WM 装饰），插件不再自绘、不再走
       WM_NCHITTEST 的拖动/缩放。插件那份自绘标题栏的高度由 SetChromeHeight 报上来，
       客户区按"虚拟高 = 实高 + 该值"喂给插件，绘制整体上移把它裁掉，插件布局零改动。 */
    setWindowFlags(Qt::Window);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAcceptDrops(true);
    setProperty("xjsPluginId", pluginId);
    setProperty("xjsPluginTitle", title);
    const QString token = MakeWindowToken(pluginId, this);
    setProperty("xjsPluginToken", token);
    WindowRegistry().insert(token, this);
    setWindowTitle(title);
    if (QApplication::instance()) setWindowIcon(QApplication::windowIcon());
}

inline Window::~Window()
{
    const QString token = Token();
    auto it = WindowRegistry().find(token);
    if (it != WindowRegistry().end() && it.value() == this) WindowRegistry().erase(it);
#ifdef _WIN32
    /* 宿主 filter 的 HWND 表只登记不自动清理：窗口销毁时显式摘掉，
       避免 Windows 复用同一 HWND 时误套 1px NC 口径。 */
    const quintptr id = internalWinId();
    if (id) CallHostShadowProc("XjsQTPluginWindowShadowRemove",
                               reinterpret_cast<void*>(id));
#endif
    KillAllMessageTimers();
    if (CurrentWindowRef() == this) CurrentWindowRef() = nullptr;
}

inline void Window::SetMessageTimer(int id, int ms)
{
    auto it = m_timers.find(id);
    if (it != m_timers.end()) {
        it.value()->start(ms > 0 ? ms : 1);
        return;
    }
    QTimer* t = new QTimer(this);
    t->setSingleShot(false);
    connect(t, &QTimer::timeout, this, [this, id]() {
        if (m_proc) m_proc(ToHWND(this), WM_TIMER, WPARAM(id), 0);
    });
    m_timers.insert(id, t);
    t->start(ms > 0 ? ms : 1);
}

inline void Window::KillMessageTimer(int id)
{
    auto it = m_timers.find(id);
    if (it == m_timers.end()) return;
    it.value()->stop();
    it.value()->deleteLater();
    m_timers.erase(it);
}

inline void Window::KillAllMessageTimers()
{
    for (QTimer* t : m_timers) {
        t->stop();
        t->deleteLater();
    }
    m_timers.clear();
}

inline bool Window::PostMessageToWindow(UINT msg, WPARAM wp, LPARAM lp)
{
    if (!m_proc) return false;
    QMetaObject::invokeMethod(this, [this, msg, wp, lp]() {
        if (m_proc) m_proc(ToHWND(this), msg, wp, lp);
    }, Qt::QueuedConnection);
    return true;
}

inline void Window::ShowCentered(int w, int h)
{    QScreen* screen = QGuiApplication::primaryScreen();
    if (screen) {
        const QRect a = screen->availableGeometry();
        /* 设计尺寸大于工作区时先收到工作区，再居中（见 FitSizeToScreen 注释）。
           w×h 是"含自绘标题栏"的整窗尺寸：客户区只给 h - 自绘标题栏高，
           系统标题栏再补回这一段，插件侧看到的虚拟客户区仍是 h×w。 */
        const QSize fit = FitSizeToScreen(a, w, qMax(200, h - m_chromeH));
        setMinimumSize(FitSizeToScreen(a, 820, qMax(200, 560 - m_chromeH)));
        setGeometry(a.x() + (a.width() - fit.width()) / 2,
                    a.y() + (a.height() - fit.height()) / 2,
                    fit.width(), fit.height());
    } else {
        setMinimumSize(820, qMax(200, 560 - m_chromeH));
        resize(w, qMax(200, h - m_chromeH));
    }
    show();
    /* 系统装饰加在客户区上方：按客户区居中会让整窗偏上一条标题栏，
       等系统把 frame 定下来（下一拍）再按 frameMargins 算出的整窗尺寸摆一次。
       不用 frameGeometry()：Windows 上窗口刚 show 时它还没算稳（实测宽度偏大），
       frameMargins 是系统给的装饰厚度，直接可用。 */
    if (m_chromeH > 0) {
        QTimer::singleShot(0, this, [this]() {
            if (!windowHandle()) return;
            QScreen* s2 = QGuiApplication::primaryScreen();
            if (!s2) return;
            const QRect a = s2->availableGeometry();
            if (a.isEmpty()) return;
            const QMargins m = windowHandle()->frameMargins();
            const QSize fs(width() + m.left() + m.right(), height() + m.top() + m.bottom());
            const int fx = qBound(a.x(), a.x() + (a.width() - fs.width()) / 2, a.right() + 1 - fs.width());
            const int fy = qBound(a.y(), a.y() + (a.height() - fs.height()) / 2, a.bottom() + 1 - fs.height());
            move(fx, fy);   /* 顶层窗口的 move 走 frame 左上角 */
        });
    }
    raise();
    activateWindow();
}

inline void Window::SetTopmost(bool on)
{
    if (IsTopmostWindow() == on) return;
    const bool wasVisible = isVisible();
    const QRect keep = geometry();
    setWindowFlag(Qt::WindowStaysOnTopHint, on);
    setGeometry(keep);
    if (wasVisible) show();
    ReapplyTopmost();
}

inline void Window::ReapplyTopmost()
{
    if (IsTopmostWindow() && isVisible()) raise();
}

/* 恢复"上次的窗口矩形"必须走这里：show() 之后再裸 setGeometry 会绕过 showEvent
   里的兜底，记忆坐标一旦来自更小的屏幕就整窗出屏。
   坐标按工作区纯算一遍再设（不读回 frameGeometry）：窗口刚设过几何时读回值不可信，
   macOS 实测"设完立刻读"拿到的是旧值。 */
inline void Window::RestoreFrame(int x, int y, int w, int h)
{
    QScreen* s = screen();
    if (!s) s = QGuiApplication::primaryScreen();
    const QRect a = s ? s->availableGeometry() : QRect();
    if (!a.isEmpty()) {
        const QSize fit = FitSizeToScreen(a, w, qMax(200, h - m_chromeH));
        x = qBound(a.x(), x, a.right() + 1 - fit.width());
        y = qBound(a.y(), y, a.bottom() + 1 - fit.height());
        w = fit.width();
        h = qMax(200, h - m_chromeH);
    } else {
        h = qMax(200, h - m_chromeH);
    }
    setGeometry(x, y, w, h);
    if (m_chromeH > 0) {
        /* 记忆的是整窗矩形；setGeometry 设的是客户区，系统装饰会把整窗推下一条标题栏。
           装饰厚度只有窗口真显示后才知道，下一拍用 setFramePosition 把整窗拉回记忆位置。 */
        QTimer::singleShot(0, this, [this, x, y]() {
            if (windowHandle()) windowHandle()->setFramePosition(QPoint(x, y));
        });
    }
}

inline void Window::InvalidateClientRect(const RECT* rc)
{
    if (!rc) {
        update();
        return;
    }
    update(QRect(int(rc->left), int(rc->top), int(rc->right - rc->left), int(rc->bottom - rc->top)));
}

inline void Window::SetCursorById(int id)
{
#ifdef _WIN32
    /* IDC_* 在 Windows 上是 MAKEINTRESOURCE 指针，LoadCursorW 已折成整数资源号 */
    const int ibeam = 32513, sizewe = 32644, hand = 32649;
#else
    const int ibeam = IDC_IBEAM, sizewe = IDC_SIZEWE, hand = IDC_HAND;
#endif
    if (id == ibeam) setCursor(Qt::IBeamCursor);
    else if (id == sizewe) setCursor(Qt::SizeHorCursor);
    else if (id == hand) setCursor(Qt::PointingHandCursor);
    else setCursor(Qt::ArrowCursor);
}

inline void Window::paintEvent(QPaintEvent*)
{
    if (!m_proc) return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    /* 原版 WM_PAINT 是整帧重绘；Qt 的 paintEvent 可能带"仅损坏区"裁剪。插件自绘代码
       在 Save/SetClip/Restore 之外还有整窗铺底，必须保证每帧从整窗矩形起笔。 */
    p.setClipRect(QRectF(0, 0, width(), height()), Qt::ReplaceClip);
    /* 原生标题栏模式下，插件仍按"含自绘标题栏"的整窗坐标画：整体上移一条，
       自绘标题栏落在裁剪区外，内容正好顶到客户区上沿。 */
    if (m_chromeH > 0) p.translate(0, -m_chromeH);
    m_painter = &p;
    m_proc(ToHWND(this), WM_PAINT, 0, 0);
    m_painter = nullptr;
#if defined(__APPLE__)
    /* 与宿主主窗同口径：macOS 失焦整窗压暗一层（Windows/Linux 宿主默认不暗化，这里也不做）。
       必须在插件画完之后叠，且把绘制原点移回客户区 —— 上面 translate 过 -chromeH。 */
    if (m_chromeH > 0 && !isActiveWindow()) {
        p.translate(0, m_chromeH);
        p.setClipRect(QRectF(0, 0, width(), height()), Qt::ReplaceClip);
        p.fillRect(QRectF(0, 0, width(), height()), QColor(0, 0, 0, 56));
    }
#endif
}

inline void Window::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    if (m_proc) m_proc(ToHWND(this), WM_SIZE, 0, 0);
#if defined(__APPLE__)
    /* 原生标题栏自带系统圆角，不再裁客户区（否则标题栏四角被切）。 */
    if (m_chromeH == 0) ApplyMacPluginCorners(reinterpret_cast<void*>(winId()));
#endif
}

inline void Window::showEvent(QShowEvent* e)
{
    QWidget::showEvent(e);
    /* 兜住"按 Storage 记忆坐标恢复"的路径：位置/尺寸出屏就拉回工作区。
       放在 show 之后是因为 show() 之前设的几何不可信（macOS 会按菜单栏与
       上次 frame 再改一次），与宿主窗口端口"外部搬动靠事件校正"同一口径。 */
    FitWindowToScreen(this);
    /* 原生标题栏（m_chromeH > 0）不再要宿主那套 1px 非客户区阴影/圆角：
       系统装饰自带，重复套会把标题栏挤歪。 */
    if (m_chromeH == 0) {
#ifdef _WIN32
        /* 插件 DLL 不复制宿主那份 NativeShadowFrameFilter；向主程序要同款
           DWM 阴影/圆角（WS_THICKFRAME + 1px NC 由宿主 filter 处理）。 */
        CallHostShadowProc("XjsQTPluginWindowShadow",
                           reinterpret_cast<void*>(winId()));
#elif defined(__APPLE__)
        /* 宿主不给插件导出外观入口，插件自己裁圆角（与宿主 10pt 同口径）。 */
        ApplyMacPluginCorners(reinterpret_cast<void*>(winId()));
#endif
    }
}

inline int Window::HitTest(const QPointF& global) const
{
    if (!m_proc) return HTCLIENT;
    const QPointF gp = global;
    return int(m_proc(ToHWND(const_cast<Window*>(this)), WM_NCHITTEST, 0,
                     MAKELPARAM(int(gp.x()), int(gp.y()))));
}

inline void Window::ApplySystemWindowAction()
{
    /* 由 HitTest 的返回值决定：边缘 = 系统缩放，标题栏 = 系统移动。 */
}

inline WPARAM MouseKeys(Qt::MouseButtons buttons, Qt::KeyboardModifiers mods)
{
    /* WM_*MOUSE* 的低字 wParam 状态位；与 Win32 一致，插件在 MOUSEMOVE 里判 MK_LBUTTON。 */
    WPARAM wp = 0;
    if (buttons & Qt::LeftButton) wp |= 0x0001;
    if (buttons & Qt::RightButton) wp |= 0x0002;
    if (buttons & Qt::MiddleButton) wp |= 0x0010;
    if (mods & Qt::ShiftModifier) wp |= 0x0004;
    if (mods & Qt::ControlModifier) wp |= 0x0008;
    return wp;
}

inline void Window::ForwardMouse(UINT msg, const QPointF& local, Qt::MouseButton button,
                                 Qt::MouseButtons buttons, Qt::KeyboardModifiers mods)
{
    Q_UNUSED(button);
    if (!m_proc) return;
    m_mods = mods;
    ModifiersRef() = mods;
    CurrentWindowRef() = this;
    m_proc(ToHWND(this), msg, MouseKeys(buttons, mods),
           MAKELPARAM(int(local.x()), int(local.y()) + m_chromeH));
}

inline void Window::mousePressEvent(QMouseEvent* e)
{
    if (!m_proc) {
        QWidget::mousePressEvent(e);
        return;
    }
    const QPointF local = e->position() + QPointF(0, m_chromeH);   /* 设备坐标 → 插件整窗坐标 */
    const bool noSystem = property("xjsNoSystemMove").toBool();
    /* 原生标题栏下已经没有"自绘标题栏"可拖：移动/缩放/双击最大化都归系统装饰 */
    if (!noSystem && m_chromeH == 0) {
        const int ht = HitTest(e->globalPosition());
        if (ht == HTCAPTION) {
            /* 不立刻 startSystemMove：先照常派 WM_LBUTTONDOWN，让标题栏内的
               自绘输入框/按钮拿到焦点；鼠标真移动超过阈值才转为拖窗。 */
            m_titleDragPending = true;
            m_titleDragging = false;
            m_titleDragOrigin = e->globalPosition();
            m_titleDragWindowPos = pos();
#ifdef _WIN32
            m_titleDragNativeRect = {};
            if (HWND hwnd = reinterpret_cast<HWND>(winId())) ::GetWindowRect(hwnd, &m_titleDragNativeRect);
            const QWindow* wh = windowHandle();
            m_titleDragDpr = wh ? wh->devicePixelRatio() : devicePixelRatioF();
            if (m_titleDragDpr <= 0.0) m_titleDragDpr = 1.0;
#endif
        } else {
            Qt::Edges edges;
            if (ht == HTLEFT) edges |= Qt::LeftEdge;
            if (ht == HTRIGHT) edges |= Qt::RightEdge;
            if (ht == HTTOP) edges |= Qt::TopEdge;
            if (ht == HTBOTTOM) edges |= Qt::BottomEdge;
            if (ht == HTTOPLEFT) edges |= Qt::LeftEdge | Qt::TopEdge;
            if (ht == HTTOPRIGHT) edges |= Qt::RightEdge | Qt::TopEdge;
            if (ht == HTBOTTOMLEFT) edges |= Qt::LeftEdge | Qt::BottomEdge;
            if (ht == HTBOTTOMRIGHT) edges |= Qt::RightEdge | Qt::BottomEdge;
            if (edges) {
                if (windowHandle()) windowHandle()->startSystemResize(edges);
                return;
            }
        }
    }
    setFocus(Qt::MouseFocusReason);
    m_mods = e->modifiers();
    ModifiersRef() = m_mods;
    CurrentWindowRef() = this;
    switch (e->button()) {
        case Qt::LeftButton: m_proc(ToHWND(this), WM_LBUTTONDOWN, MouseKeys(e->buttons() | e->button(), e->modifiers()), MAKELPARAM(int(local.x()), int(local.y()))); break;
        case Qt::RightButton: m_proc(ToHWND(this), WM_RBUTTONDOWN, MouseKeys(e->buttons() | e->button(), e->modifiers()), MAKELPARAM(int(local.x()), int(local.y()))); break;
        case Qt::MiddleButton: m_proc(ToHWND(this), WM_MBUTTONDOWN, MouseKeys(e->buttons() | e->button(), e->modifiers()), MAKELPARAM(int(local.x()), int(local.y()))); break;
        case Qt::XButton1: m_proc(ToHWND(this), WM_XBUTTONDOWN, MAKEWPARAM(MouseKeys(e->buttons() | e->button(), e->modifiers()), XBUTTON1), MAKELPARAM(int(local.x()), int(local.y()))); break;
        case Qt::XButton2: m_proc(ToHWND(this), WM_XBUTTONDOWN, MAKEWPARAM(MouseKeys(e->buttons() | e->button(), e->modifiers()), XBUTTON2), MAKELPARAM(int(local.x()), int(local.y()))); break;
        default: break;
    }
}

inline void Window::mouseReleaseEvent(QMouseEvent* e)
{
    if (!m_proc) return;
    const bool wasTitleDragging = m_titleDragging;
    const QPointer<Window> self(this);
    m_titleDragPending = false;
    m_titleDragging = false;
    const QPointF local = e->position() + QPointF(0, m_chromeH);
    m_mods = e->modifiers();
    ModifiersRef() = m_mods;
    CurrentWindowRef() = this;
    switch (e->button()) {
        case Qt::LeftButton: m_proc(ToHWND(this), WM_LBUTTONUP, MouseKeys(e->buttons(), e->modifiers()), MAKELPARAM(int(local.x()), int(local.y()))); break;
        case Qt::RightButton: {
            m_proc(ToHWND(this), WM_RBUTTONUP, MouseKeys(e->buttons(), e->modifiers()), MAKELPARAM(int(local.x()), int(local.y())));
            const QPoint g = mapToGlobal(e->position().toPoint());
            m_proc(ToHWND(this), WM_CONTEXTMENU, 0, MAKELPARAM(g.x(), g.y()));
            break;
        }
        case Qt::MiddleButton: m_proc(ToHWND(this), WM_MBUTTONUP, MouseKeys(e->buttons(), e->modifiers()), MAKELPARAM(int(local.x()), int(local.y()))); break;
        case Qt::XButton1: m_proc(ToHWND(this), WM_XBUTTONUP, MAKEWPARAM(MouseKeys(e->buttons(), e->modifiers()), XBUTTON1), MAKELPARAM(int(local.x()), int(local.y()))); break;
        case Qt::XButton2: m_proc(ToHWND(this), WM_XBUTTONUP, MAKEWPARAM(MouseKeys(e->buttons(), e->modifiers()), XBUTTON2), MAKELPARAM(int(local.x()), int(local.y()))); break;
        default: break;
    }
    /* 自绘标题栏拖动走 move()，没有系统 Aero Snap；松开时若指针贴到工作区顶边，
       按 Windows 的贴顶语义补一次最大化。只认“拖动中的左键释放”，避免普通点击
       标题栏或顶边缩放被误判。 */
    if (wasTitleDragging && e->button() == Qt::LeftButton) {
        if (!self) return;
        /* 拖出屏幕再拖回时强制整窗重画一帧，避免部分暴露区残留旧内容/黑边 */
        update();
        const QPointF global = e->globalPosition();
        QScreen* scr = QGuiApplication::screenAt(global.toPoint());
        if (!scr) scr = screen();
        if (!scr) scr = QGuiApplication::primaryScreen();
        if (scr) {
            const QRect work = scr->availableGeometry();
            if (global.y() <= work.top() + 2 &&
                global.x() >= work.left() && global.x() < work.right())
                showMaximized();
        }
    }
}

inline void Window::mouseMoveEvent(QMouseEvent* e)
{
    if (!m_proc) return;
    const QPointF local = e->position() + QPointF(0, m_chromeH);
    if (m_titleDragPending && (e->buttons() & Qt::LeftButton)) {
        const QPointF delta = e->globalPosition() - m_titleDragOrigin;
        if (delta.manhattanLength() >= QApplication::startDragDistance()) {
            m_titleDragPending = false;
            m_titleDragging = true;
        }
    }
    if (m_titleDragging) {
#ifdef _WIN32
        /* 平移整窗而不是 move()：保持外框与客户区尺寸严格不变（见 m_titleDragNativeRect 注释） */
        if (HWND hwnd = reinterpret_cast<HWND>(winId())) {
            const QPointF d = e->globalPosition() - m_titleDragOrigin;
            const int nx = m_titleDragNativeRect.left + qRound(d.x() * m_titleDragDpr);
            const int ny = m_titleDragNativeRect.top + qRound(d.y() * m_titleDragDpr);
            ::SetWindowPos(hwnd, nullptr, nx, ny, 0, 0,
                           SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            return;
        }
#endif
        move(m_titleDragWindowPos + (e->globalPosition() - m_titleDragOrigin).toPoint());
        return;
    }
    m_mods = e->modifiers();
    ModifiersRef() = m_mods;
    CurrentWindowRef() = this;
    m_proc(ToHWND(this), WM_MOUSEMOVE, MouseKeys(e->buttons(), e->modifiers()), MAKELPARAM(int(local.x()), int(local.y())));
}

inline void Window::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (!m_proc) return;
    const QPointF local = e->position() + QPointF(0, m_chromeH);
    const bool noSystem = property("xjsNoSystemMove").toBool();
    if (!noSystem && m_chromeH == 0 && e->button() == Qt::LeftButton && HitTest(e->globalPosition()) == HTCAPTION) {
        if (isMaximized()) showNormal();
        else showMaximized();
        return;
    }
    m_mods = e->modifiers();
    ModifiersRef() = m_mods;
    if (e->button() == Qt::LeftButton)
        m_proc(ToHWND(this), WM_LBUTTONDBLCLK, MouseKeys(e->buttons() | e->button(), e->modifiers()), MAKELPARAM(int(local.x()), int(local.y())));
}

inline void Window::wheelEvent(QWheelEvent* e)
{
    if (!m_proc) return;
    const QPointF global = e->globalPosition();
    const int delta = e->angleDelta().y();
    m_mods = e->modifiers();
    ModifiersRef() = m_mods;
    CurrentWindowRef() = this;
    m_proc(ToHWND(this), WM_MOUSEWHEEL, MAKEWPARAM(WORD(MouseKeys(e->buttons(), e->modifiers())), WORD(delta)),
           MAKELPARAM(int(global.x()), int(global.y())));
}

inline int VkFromQtKey(int key)
{
    if (key >= Qt::Key_A && key <= Qt::Key_Z) return key;   /* Qt::Key_A == 'A' */
    if (key >= Qt::Key_0 && key <= Qt::Key_9) return key;
    switch (key) {
        case Qt::Key_Return:
        case Qt::Key_Enter: return VK_RETURN;
        case Qt::Key_Escape: return VK_ESCAPE;
        case Qt::Key_Backspace: return VK_BACK;
        case Qt::Key_Tab: return VK_TAB;
        case Qt::Key_Space: return VK_SPACE;
        case Qt::Key_Delete: return VK_DELETE;
        case Qt::Key_Left: return VK_LEFT;
        case Qt::Key_Right: return VK_RIGHT;
        case Qt::Key_Up: return VK_UP;
        case Qt::Key_Down: return VK_DOWN;
        case Qt::Key_Home: return VK_HOME;
        case Qt::Key_End: return VK_END;
        case Qt::Key_F4: return VK_F4;
        case Qt::Key_F5: return VK_F5;
        default: return 0;
    }
}

inline void Window::keyPressEvent(QKeyEvent* e)
{
    if (!m_proc) {
        QWidget::keyPressEvent(e);
        return;
    }
    m_mods = e->modifiers();
    ModifiersRef() = m_mods;
    CurrentWindowRef() = this;
    const int vk = VkFromQtKey(int(e->key()));
    m_proc(ToHWND(this), WM_KEYDOWN, WPARAM(vk), 0);
    const QString text = e->text();
    if (!text.isEmpty() && text.at(0).unicode() >= 32 && text.at(0).unicode() != 127) {
        for (const QChar ch : text) m_proc(ToHWND(this), WM_CHAR, WPARAM(ch.unicode()), 0);
    }
}

inline void Window::keyReleaseEvent(QKeyEvent* e)
{
    m_mods = e->modifiers();
    ModifiersRef() = m_mods;
}

inline void Window::inputMethodEvent(QInputMethodEvent* e)
{
    const QString commit = e->commitString();
    if (m_proc && !commit.isEmpty()) {
        for (const QChar ch : commit) {
            if (ch.unicode() >= 32 && ch.unicode() != 127)
                m_proc(ToHWND(this), WM_CHAR, WPARAM(ch.unicode()), 0);
        }
    }
    if (m_proc) update();
    QWidget::inputMethodEvent(e);
}

inline void Window::changeEvent(QEvent* e)
{
    QWidget::changeEvent(e);
#if defined(__APPLE__)
    /* 失焦/激活切换要重画那层暗化（见 paintEvent 末尾） */
    if (m_chromeH > 0 && e->type() == QEvent::ActivationChange) update();
#endif
}

inline void Window::leaveEvent(QEvent* e)
{
    if (m_proc) m_proc(ToHWND(this), WM_MOUSELEAVE, 0, 0);
    QWidget::leaveEvent(e);
}

inline void Window::enterEvent(QEnterEvent* e)
{
    QWidget::enterEvent(e);
}

inline bool Window::event(QEvent* e)
{
    if (e->type() == QEvent::ContextMenu) return true;   /* 用 mousePress 的右键处理，不走默认菜单 */
    if (e->type() == QEvent::WindowDeactivate) {
        /* 原版窗口失焦不关窗（空间地图是独立工具窗，失焦保持） */
    }
    return QWidget::event(e);
}

inline void Window::dragEnterEvent(QDragEnterEvent* e)
{
    if (e->mimeData() && e->mimeData()->hasUrls()) e->acceptProposedAction();
}
inline void Window::dropEvent(QDropEvent* e)
{
    QStringList files;
    if (e->mimeData() && e->mimeData()->hasUrls()) {
        for (const QUrl& u : e->mimeData()->urls()) {
            if (u.isLocalFile()) files << u.toLocalFile();
        }
    }
    if (m_drop && !files.isEmpty()) m_drop(files);
    if (!files.isEmpty()) e->acceptProposedAction();
}
inline void Window::closeEvent(QCloseEvent* e)
{
    /* 关窗即摘 token：宿主 list 只扫顶层窗口，deleteLater 还没跑到时窗口仍在 topLevelWidgets；
       不先摘会让 pluginwindow.close 返回后列表里再出现一个已关窗口。 */
    const QString token = Token();
    if (!token.isEmpty()) {
        auto it = WindowRegistry().find(token);
        if (it != WindowRegistry().end() && it.value() == this) WindowRegistry().erase(it);
        setProperty("xjsPluginToken", QVariant());
    }
    KillAllMessageTimers();
    if (m_proc) m_proc(ToHWND(this), WM_DESTROY, 0, 0);
    m_proc = nullptr;
    QWidget::closeEvent(e);
    deleteLater();
}



/* ==================== 插件窗口控制 (插件自己处理自己的窗口) ====================
 * 宿主只做三件事: 认 token -> 找插件 id -> 把 JSON 交给插件的 XjsPlugin_OnPluginMessage。
 * 抓帧、送事件、关窗全在插件 DLL 里执行；宿主不 grab 目标 QWidget，也不 sendEvent。
 * 这是插件自己的窗口契约，不是 MCP 后门：任何走宿主消息总线的调用都同一条路。 */

inline bool IsWindowControlMessage(const char* jsonUtf8)
{
    if (!jsonUtf8 || !*jsonUtf8) return false;
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(jsonUtf8), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) return false;
    return doc.object().value(QStringLiteral("xjs.window")).toBool(false);
}

inline Window* FindWindowByToken(const QString& pluginId, const QString& token)
{
    if (pluginId.isEmpty() || token.isEmpty()) return nullptr;
    auto it = WindowRegistry().find(token);
    if (it == WindowRegistry().end()) return nullptr;
    Window* w = it.value();
    if (!w || w->property("xjsPluginId").toString() != pluginId) return nullptr;
    return w;
}

inline int WindowReply(char* buf, int cap, const QByteArray& bytes)
{
    if (!buf || cap <= 0) return (int)bytes.size();
    if (cap < (int)bytes.size() + 1) return XJS_PLUGIN_ERR_OVERFLOW;
    memcpy(buf, bytes.constData(), (size_t)bytes.size());
    buf[bytes.size()] = 0;
    return (int)bytes.size();
}

inline Qt::Key WindowKeyOf(const QString& name)
{
    const QString k = name.trimmed();
    if (k.isEmpty()) return Qt::Key_unknown;
    if (k.compare(QStringLiteral("Return"), Qt::CaseInsensitive) == 0 ||
        k == QStringLiteral("Enter") || k == QStringLiteral("回车"))
        return Qt::Key_Return;
    if (k.compare(QStringLiteral("Escape"), Qt::CaseInsensitive) == 0 || k == QStringLiteral("Esc")) return Qt::Key_Escape;
    if (k.compare(QStringLiteral("Backspace"), Qt::CaseInsensitive) == 0) return Qt::Key_Backspace;
    if (k.compare(QStringLiteral("Delete"), Qt::CaseInsensitive) == 0) return Qt::Key_Delete;
    if (k.compare(QStringLiteral("Tab"), Qt::CaseInsensitive) == 0) return Qt::Key_Tab;
    if (k.compare(QStringLiteral("Space"), Qt::CaseInsensitive) == 0) return Qt::Key_Space;
    if (k.compare(QStringLiteral("Left"), Qt::CaseInsensitive) == 0) return Qt::Key_Left;
    if (k.compare(QStringLiteral("Right"), Qt::CaseInsensitive) == 0) return Qt::Key_Right;
    if (k.compare(QStringLiteral("Up"), Qt::CaseInsensitive) == 0) return Qt::Key_Up;
    if (k.compare(QStringLiteral("Down"), Qt::CaseInsensitive) == 0) return Qt::Key_Down;
    if (k.compare(QStringLiteral("Home"), Qt::CaseInsensitive) == 0) return Qt::Key_Home;
    if (k.compare(QStringLiteral("End"), Qt::CaseInsensitive) == 0) return Qt::Key_End;
    if (k.compare(QStringLiteral("PageUp"), Qt::CaseInsensitive) == 0) return Qt::Key_PageUp;
    if (k.compare(QStringLiteral("PageDown"), Qt::CaseInsensitive) == 0) return Qt::Key_PageDown;
    if (k.size() >= 2 && k.at(0).toUpper() == QLatin1Char('F')) {
        bool ok = false;
        const int num = k.mid(1).toInt(&ok);
        if (ok && num >= 1 && num <= 12) return static_cast<Qt::Key>(Qt::Key_F1 + num - 1);
    }
    if (k.size() == 1) return static_cast<Qt::Key>(k.at(0).toUpper().unicode());
    return Qt::Key_unknown;
}

inline Qt::KeyboardModifiers WindowModsOf(const QString& text)
{
    Qt::KeyboardModifiers m = Qt::NoModifier;
    for (const QString& part : text.split(QRegularExpression(QStringLiteral("[+,|\\s]+")), Qt::SkipEmptyParts)) {
        const QString k = part.trimmed().toLower();
        if (k == QStringLiteral("ctrl") || k == QStringLiteral("control") || k == QStringLiteral("控制"))
            m |= Qt::ControlModifier;
        else if (k == QStringLiteral("shift") || k == QStringLiteral("上档"))
            m |= Qt::ShiftModifier;
        else if (k == QStringLiteral("alt") || k == QStringLiteral("option") || k == QStringLiteral("换挡"))
            m |= Qt::AltModifier;
        else if (k == QStringLiteral("meta") || k == QStringLiteral("win") || k == QStringLiteral("cmd"))
            m |= Qt::MetaModifier;
    }
    return m;
}

inline bool WindowParseKeyChord(const QString& text, Qt::Key* key, Qt::KeyboardModifiers* mods)
{
    if (!key) return false;
    const QString t = text.trimmed();
    if (t.isEmpty()) return false;
    QStringList parts = t.split(QRegularExpression(QStringLiteral("[+\\s]+")), Qt::SkipEmptyParts);
    if (parts.isEmpty()) return false;
    const QString keyName = parts.takeLast().trimmed();
    if (keyName.isEmpty()) return false;
    const Qt::Key k = WindowKeyOf(keyName);
    if (k == Qt::Key_unknown) return false;
    if (mods) *mods |= WindowModsOf(parts.join(QStringLiteral("+")));
    *key = k;
    return true;
}

/* 与宿主原 XjsPluginWindowBridge::Input 同一套事件语义；只是执行者换成了插件自己。 */
inline bool ApplyWindowInput(Window* w, const QJsonObject& req, QString* err)
{
    if (!w) {
        if (err) *err = QStringLiteral("窗口不存在");
        return false;
    }
    const QString op = req.value(QStringLiteral("op")).toString();
    if (op.isEmpty()) {
        if (err) *err = QStringLiteral("缺 op (click|dblclick|move|wheel|type|key|drop|down|up|drag)");
        return false;
    }
    const QString space = req.value(QStringLiteral("space")).toString().trimmed();
    const bool captureSpace = space.compare(QStringLiteral("capture"), Qt::CaseInsensitive) == 0 ||
                              space == QStringLiteral("screenshot") ||
                              space == QStringLiteral("截图") ||
                              space == QStringLiteral("物理");
    const qreal inputScale = captureSpace
                                 ? (w->width() > 0 ? qreal(w->grab().width()) / qreal(w->width()) : 1.0)
                                 : 1.0;
    const qreal rawX = req.value(QStringLiteral("x")).toDouble(0);
    const qreal rawY = req.value(QStringLiteral("y")).toDouble(0);
    const qreal x = inputScale > 0 ? rawX / inputScale : rawX;
    const qreal y = inputScale > 0 ? rawY / inputScale : rawY;
    const QString buttonText = req.value(QStringLiteral("button")).toString();
    const Qt::MouseButton button = (buttonText.compare(QStringLiteral("right"), Qt::CaseInsensitive) == 0 ||
                                   buttonText == QStringLiteral("右"))
                                       ? Qt::RightButton
                                       : Qt::LeftButton;
    const QPointF local(x, y);
    const QPointF global = w->mapToGlobal(local);
    const Qt::KeyboardModifiers mods = WindowModsOf(req.value(QStringLiteral("mods")).toString());

    if (op == QStringLiteral("click") || op == QStringLiteral("dblclick") ||
        op == QStringLiteral("点击") || op == QStringLiteral("双击")) {
        const bool dbl = op == QStringLiteral("dblclick") || op == QStringLiteral("双击") ||
                         req.value(QStringLiteral("double")).toBool(false);
        {
            QMouseEvent ev(QEvent::MouseButtonPress, local, global, button, button, mods);
            QApplication::sendEvent(w, &ev);
        }
        {
            QMouseEvent ev(QEvent::MouseButtonRelease, local, global, button, Qt::NoButton, mods);
            QApplication::sendEvent(w, &ev);
        }
        if (dbl) {
            /* 与真实 Qt 双击序列一致: 第二下先补发 MouseButtonPress, 再发 DblClick 与收尾 Release */
            {
                QMouseEvent ev(QEvent::MouseButtonPress, local, global, button, button, mods);
                QApplication::sendEvent(w, &ev);
            }
            QMouseEvent ev(QEvent::MouseButtonDblClick, local, global, button, button, mods);
            QApplication::sendEvent(w, &ev);
            QMouseEvent up(QEvent::MouseButtonRelease, local, global, button, Qt::NoButton, mods);
            QApplication::sendEvent(w, &up);
        }
        return true;
    }
    if (op == QStringLiteral("down") || op == QStringLiteral("press") || op == QStringLiteral("按下")) {
        QMouseEvent ev(QEvent::MouseButtonPress, local, global, button, button, mods);
        QApplication::sendEvent(w, &ev);
        return true;
    }
    if (op == QStringLiteral("up") || op == QStringLiteral("release") ||
        op == QStringLiteral("松开") || op == QStringLiteral("抬起")) {
        QMouseEvent ev(QEvent::MouseButtonRelease, local, global, button, Qt::NoButton, mods);
        QApplication::sendEvent(w, &ev);
        return true;
    }
    if (op == QStringLiteral("drag") || op == QStringLiteral("拖拽") || op == QStringLiteral("拖动")) {
        const qreal x2 = req.value(QStringLiteral("x2")).toDouble(rawX) / (inputScale > 0 ? inputScale : 1.0);
        const qreal y2 = req.value(QStringLiteral("y2")).toDouble(rawY) / (inputScale > 0 ? inputScale : 1.0);
        const int steps = qBound(1, req.value(QStringLiteral("steps")).toInt(12), 100);
        const QPointF local2(x2, y2);
        const QPointF global2 = w->mapToGlobal(local2);
        QMouseEvent down(QEvent::MouseButtonPress, local, global, button, button, mods);
        QApplication::sendEvent(w, &down);
        for (int i = 1; i <= steps; ++i) {
            const qreal t = qreal(i) / qreal(steps);
            const QPointF p = local + (local2 - local) * t;
            const QPointF gp = global + (global2 - global) * t;
            QMouseEvent mv(QEvent::MouseMove, p, gp, Qt::NoButton, button, mods);
            QApplication::sendEvent(w, &mv);
        }
        QMouseEvent up(QEvent::MouseButtonRelease, local2, global2, button, Qt::NoButton, mods);
        QApplication::sendEvent(w, &up);
        return true;
    }
    if (op == QStringLiteral("move") || op == QStringLiteral("移动")) {
        const bool held = req.value(QStringLiteral("held")).toBool(false);
        QMouseEvent ev(QEvent::MouseMove, local, global, Qt::NoButton, held ? button : Qt::NoButton, mods);
        QApplication::sendEvent(w, &ev);
        return true;
    }
    if (op == QStringLiteral("wheel") || op == QStringLiteral("滚轮")) {
        const int delta = req.value(QStringLiteral("delta")).toInt(-120);
        QWheelEvent ev(local, global, QPoint(0, 0), QPoint(0, delta), Qt::NoButton, mods,
                       Qt::ScrollUpdate, false);
        QApplication::sendEvent(w, &ev);
        return true;
    }
    if (op == QStringLiteral("type") || op == QStringLiteral("输入")) {
        const QString text = req.value(QStringLiteral("text")).toString();
        for (const QChar ch : text) {
            QKeyEvent ev(QEvent::KeyPress, Qt::Key_unknown, mods, QString(ch));
            QApplication::sendEvent(w, &ev);
        }
        return true;
    }
    if (op == QStringLiteral("drop") || op == QStringLiteral("files") ||
        op == QStringLiteral("拖入") || op == QStringLiteral("拖放") || op == QStringLiteral("文件")) {
        QStringList files;
        for (const QJsonValue& v : req.value(QStringLiteral("files")).toArray()) {
            const QString path = v.toString();
            if (!path.isEmpty()) files.push_back(path);
        }
        if (files.isEmpty()) {
            if (err) *err = QStringLiteral("drop 要给 文件 (路径数组)");
            return false;
        }
        QMimeData mime;
        QList<QUrl> urls;
        for (const QString& f : files) urls.push_back(QUrl::fromLocalFile(f));
        mime.setUrls(urls);
        const bool hasPoint = req.contains(QStringLiteral("x")) && req.contains(QStringLiteral("y"));
        const QPointF at = hasPoint ? local : QPointF(w->width() / 2.0, w->height() / 2.0);
        QDragEnterEvent enter(at.toPoint(), Qt::CopyAction, &mime, Qt::LeftButton, mods);
        QApplication::sendEvent(w, &enter);
        QDropEvent drop(at, Qt::CopyAction, &mime, Qt::LeftButton, mods);
        QApplication::sendEvent(w, &drop);
        return true;
    }
    if (op == QStringLiteral("key") || op == QStringLiteral("按键")) {
        QString keyText = req.value(QStringLiteral("key")).toString();
        if (keyText.trimmed().isEmpty()) keyText = req.value(QStringLiteral("text")).toString();
        Qt::Key key = Qt::Key_unknown;
        Qt::KeyboardModifiers keyMods = mods;
        if (!WindowParseKeyChord(keyText, &key, &keyMods)) {
            if (err) *err = QStringLiteral("不认识的键名: %1").arg(keyText);
            return false;
        }
        QKeyEvent down(QEvent::KeyPress, key, keyMods);
        QApplication::sendEvent(w, &down);
        QKeyEvent up(QEvent::KeyRelease, key, keyMods);
        QApplication::sendEvent(w, &up);
        return true;
    }
    if (err) *err = QStringLiteral("不认识的 op: %1").arg(op);
    return false;
}

inline int HandleWindowControlMessage(const QString& pluginId, const char* jsonUtf8, char* buf, int cap)
{
    if (!jsonUtf8) return XJS_PLUGIN_ERR_ARG;
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(jsonUtf8), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) return XJS_PLUGIN_ERR_ARG;
    const QJsonObject req = doc.object();
    if (!req.value(QStringLiteral("xjs.window")).toBool(false)) return XJS_PLUGIN_ERR_STATE;
    const QString token = req.value(QStringLiteral("token")).toString();
    const QString op = req.value(QStringLiteral("op")).toString();
    if (op.isEmpty()) return XJS_PLUGIN_ERR_IO;
    Window* w = FindWindowByToken(pluginId, token);
    if (!w) return XJS_PLUGIN_ERR_NOTFOUND;
    const bool sizeQuery = (!buf || cap <= 0);
    if (op == QStringLiteral("capture")) {
        const QImage img = w->grab().toImage();
        if (img.isNull()) return XJS_PLUGIN_ERR_FAIL;
        QByteArray png;
        QBuffer pbuf(&png);
        pbuf.open(QIODevice::WriteOnly);
        img.save(&pbuf, "PNG");
        QJsonObject o;
        o.insert(QStringLiteral("ok"), true);
        o.insert(QStringLiteral("宽"), img.width());
        o.insert(QStringLiteral("高"), img.height());
        o.insert(QStringLiteral("png_base64"), QString::fromLatin1(png.toBase64()));
        return WindowReply(buf, cap, QJsonDocument(o).toJson(QJsonDocument::Compact));
    }
    if (op == QStringLiteral("close")) {
        QJsonObject o;
        o.insert(QStringLiteral("ok"), true);
        o.insert(QStringLiteral("操作"), QStringLiteral("close"));
        o.insert(QStringLiteral("token"), token);
        o.insert(QStringLiteral("plugin"), pluginId);
        if (!sizeQuery) w->close();
        return WindowReply(buf, cap, QJsonDocument(o).toJson(QJsonDocument::Compact));
    }
    /* 其余 op (click/dblclick/move/wheel/type/key/drop/down/up/drag) 都是窗口事件。
       宿主不另包一层 "input" 命令，避免和事件自己的 op 撞名。 */
    {
        QJsonObject o;
        o.insert(QStringLiteral("ok"), true);
        o.insert(QStringLiteral("操作"), op);
        const QByteArray reply = QJsonDocument(o).toJson(QJsonDocument::Compact);
        if (sizeQuery) return WindowReply(buf, cap, reply);
        QString err;
        if (!ApplyWindowInput(w, req, &err)) return XJS_PLUGIN_ERR_FAIL;
        return WindowReply(buf, cap, reply);
    }
}

}   // namespace xjsp

/* 右键菜单：原 WndProc 用 WM_CONTEXTMENU；Qt 的 contextMenuEvent 由 event() 吞掉后，
   这里用 mousePress 的右键 + release 组合不好还原。为了保持原逻辑（右键按下再松开才弹菜单），
   基类把右键 press/up 都转成 WM_RBUTTONDOWN/UP；插件 WndProc 自己处理 WM_RBUTTONDOWN 时
   把屏幕坐标发给 OpenTileMenu 即可。 */

/* ==================== 未覆盖的 Win32 调用（打开路径/图标等）由插件源码改写 ==================== */

/* Windows 上插件源码仍按 Win32 名字调用，但 g_hwnd 是 Qt 窗口指针而不是系统 HWND；
   不重定向就会落到 user32 的导入桩（拿假句柄去调，轻则 0/错值，重则弹窗崩）。
   这些宏只在本插件 TU 内生效，且只覆盖本头真正实现的那批窗口相关函数。
   非 Windows 也必须重定向：这些函数实现在 xjsp 命名空间里，插件源码按裸 Win32 名调用。 */
#define GetClientRect        xjsp::GetClientRect
#define GetWindowRect        xjsp::GetWindowRect
#define ScreenToClient       xjsp::ScreenToClient
#define ClientToScreen       xjsp::ClientToScreen
#define SetCapture           xjsp::SetCapture
#define ReleaseCapture       xjsp::ReleaseCapture
#define GetCapture           xjsp::GetCapture
#define SetFocus             xjsp::SetFocus
#define InvalidateRect       xjsp::InvalidateRect
#define SetTimer             xjsp::SetTimer
#define KillTimer            xjsp::KillTimer
#define PostMessageW         xjsp::PostMessageW
#define SendMessageW         xjsp::SendMessageW
#define GetKeyState          xjsp::GetKeyState
#define LoadCursorW          xjsp::LoadCursorW
#define SetCursor            xjsp::SetCursor
#define ShowWindow           xjsp::ShowWindow
#define GetDC                xjsp::GetDC
#define CreateCaret          xjsp::CreateCaret
#define SetCaretPos          xjsp::SetCaretPos
#define ShowCaret            xjsp::ShowCaret
#define HideCaret            xjsp::HideCaret
#define DestroyCaret         xjsp::DestroyCaret
#define ReleaseDC            xjsp::ReleaseDC
#define IsZoomed             xjsp::IsZoomed
#define IsIconic             xjsp::IsIconic
#define DestroyWindow        xjsp::DestroyWindow
#define GetWindowLongW       xjsp::GetWindowLongW
#define SetWindowPos         xjsp::SetWindowPos
#define SystemParametersInfoW xjsp::SystemParametersInfoW
#define GetDpiForWindow      xjsp::GetDpiForWindow
#define DefWindowProcW       xjsp::DefWindowProcW
#define ShellExecuteW        xjsp::ShellExecuteW
#define GetTickCount64       xjsp::GetTickCount64
#define GetDesktopWindow    xjsp::GetDesktopWindow
#define MonitorFromWindow   xjsp::MonitorFromWindow
#define GetMonitorInfoW     xjsp::GetMonitorInfoW
#define IntersectRect       xjsp::IntersectRect
#define _wtoi                xjsp::_wtoi
#define _wtoi64              xjsp::_wtoi64
