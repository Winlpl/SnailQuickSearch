#pragma once
/*
 * xjs_virtual_mouse.h — 宿主通用虚拟鼠标（进程级覆盖窗）
 *
 * 【定位】
 *   这是宿主 EXE 自己维护的一块置顶透明、点击穿透的小窗口，画一枚虚拟鼠标指针；
 *   它不移动系统真实指针、不抢前台焦点，显示在虚拟桌面全局坐标系上，因此可以覆盖
 *   宿主窗口和其他程序窗口。插件经 SDK `ui.virtualMouse` 调用开关/移动/点击/查询，
 *   移动默认走三次贝塞尔曲线并带缓动；点击只做视觉脉冲，不注入真实输入。
 *
 * 【线程】
 *   开启/关闭/移动/点击只在 UI 线程执行；`state` / `snapshot` 走互斥快照，任意线程可读
 *   （MCP 的 GIF 录制线程按帧读 snapshot 合成指针）。覆盖窗的绘制、定时器与所有几何
 *   变化只发生在 UI 线程。
 */
#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QPixmap>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QString>

class QElapsedTimer;
class QMutex;
class QPainter;
class QTimer;
class QWidget;

namespace xjs {

class VirtualMouseOverlay;

class VirtualMouse final : public QObject {
public:
    static VirtualMouse& Instance();

    /* 协议入口：req 的坐标均为全局屏幕逻辑像素 (DIP)；返回 JSON 对象。 */
    QJsonObject HandleApi(const QJsonObject& req, const QString& ownerId, bool onUiThread);

    /* 插件被禁用/卸载/宿主退出时清理它开启的覆盖层（仅 UI 线程）。 */
    void ReleaseOwner(const QString& ownerId);

    /* 把当前虚拟鼠标按全局位置叠画到目标控件的截图上（GrabPng 共用，仅 UI 线程）。
       宿主各 capture 接口因此自带虚拟鼠标；POSIX 的 GIF 录制经宿主 capture 也自动带上。 */
    void PaintOntoPixmap(QPixmap* pm, const QWidget* target);

    /* 退出前先停定时器、销毁覆盖窗（必须在 QApplication 析构前调用）。 */
    void Shutdown();

    bool IsEnabled() const;

private:
    friend class VirtualMouseOverlay;

    struct MoveAnim {
        bool active = false;
        QPointF from;
        QPointF to;
        QPointF c1;
        QPointF c2;
        qint64 startMs = 0;
        int durationMs = 0;
    };
    struct Snapshot {
        bool enabled = false;
        bool visible = false;
        bool moving = false;
        bool clicking = false;
        QPointF pos;
        QPointF from;
        QPointF to;
        QPointF c1;
        QPointF c2;
        int durationMs = 0;
        qint64 remainingMs = 0;
        QString button;
        QString curve;
        int imageW = 0;
        int imageH = 0;
        QByteArray pixels;
        QRect pxRect;
        QRectF logicalRect;
        qreal dpr = 1.0;
    };

    VirtualMouse();
    ~VirtualMouse() override;
    VirtualMouse(const VirtualMouse&) = delete;
    VirtualMouse& operator=(const VirtualMouse&) = delete;

    void EnsureOverlay();
    void ApplyNativeStyle();
    void UpdateGeometry();
    void RefreshSnapshot();
    void DrawOverlay(QPainter& p) const;
    void Tick();
    void StartTimer();
    void EnableInternal(const QString& ownerId, bool hasX, double x, bool hasY, double y);
    void DisableInternal();
    QJsonObject StateJson(const Snapshot& s) const;
    static double EaseInOutCubic(double t);

    QMutex* m_mu = nullptr;
    Snapshot m_snap;
    QTimer* m_timer = nullptr;
    QElapsedTimer* m_clock = nullptr;
    VirtualMouseOverlay* m_overlay = nullptr;
    bool m_enabled = false;
    QString m_ownerId;
    QPointF m_pos;
    bool m_hasPos = false;
    MoveAnim m_move;
    bool m_clicking = false;
    qint64 m_clickStartMs = 0;
    QString m_clickButton;
    int m_moveSerial = 0;
};

} // namespace xjs