#pragma once
/*
 * xjs_tick_anim.h — 两个纯 Tick 状态机
 *
 * 【边界】只依赖 QtCore 的值类型，不碰 QWidget/QPainter/配置/引擎；
 * 时间一律由调用方传入 `nowMs` 或 `dtSeconds`，便于宿主保留原有定时器与时间基。
 * 【为什么】悬停拖尾与框选边缘滚动的状态都混在窗口类里，窗口越大越难单独读；
 * 这里只搬“表/余量/上次步进”这些值，不改变任何现有节拍。
 */
#include <QVector>
#include <QtGlobal>

namespace xjs {

/* 行悬停拖尾：快速扫过的行在 280ms 内逐帧衰减，最多保留 16 条。
   透明度量化 1/12，与现有临时画刷缓存键口径一致。 */
class HoverFadeModel {
public:
    static constexpr qint64 kFadeMs = 280;
    static constexpr int kMaxTraces = 16;

    void RecordLeft(int row, qint64 nowMs);
    qreal AlphaOf(int row, qint64 nowMs) const;
    bool Tick(qint64 nowMs);

private:
    struct Trace {
        int row;
        qint64 startMs;
    };
    QVector<Trace> m_traces;
};

/* 框选边缘自动滚动：只保存方向、不足一行的余量与上次整行步进时刻。
   时间基仍由宿主持有（`m_mqLastMs` 写回真实推进时刻），避免抽类时顺手改掉滚动速度。 */
class SmoothScrollAnimator {
public:
    /* 返回是否仍在滚动。dir=0 会连同余量/步进时刻一起停掉。 */
    bool SetDir(int dir);
    void Stop();
    /* 返回本次应步进的正行数；0 = 未到 1 行或未满 16ms。 */
    int Advance(qint64 nowMs, double dtSeconds, double rate);

private:
    int    m_dir = 0;
    double m_rowRem = 0.0;
    qint64 m_lastFireMs = 0;
};

} // namespace xjs
