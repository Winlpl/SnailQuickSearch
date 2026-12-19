#pragma once
/*
 * xjs_toast_state.h — 窗内右下角 Toast 卡片栈的状态与计时
 *
 * 【为什么单独成类】Toast 是“多条并存 + 各自计时 + 悬停/复制/关闭/进出场动画”的组件，
 *   文本/类型/序号四份平铺状态无法表达。条目顺序 = 从旧到新（末尾最新=贴栈底），上限 4 条。
 *   时间戳由宿主传入，状态类不读系统时钟，方便单元测试与确定性推进。
 *
 * 【边界】不碰窗口、不调 update、不弹托盘；布局几何、绘制、鼠标命中和重绘仍由宿主执行。
 */
#include <QString>
#include <QVector>

namespace xjs {

struct ToastItem {
    QString text;
    int     type = 0;          /* 0=info 1=error 2=warn 3=success（同旧宿主枚举） */
    qint64  startMs = 0;
    int     durationMs = 4000; /* 普通/成功/警告 4s，错误 6s */
    bool    leaving = false;
    qint64  leaveStartMs = 0;
    bool    copied = false;    /* 点过复制：图标变绿对勾 1.2s */
    qint64  copiedAtMs = 0;
};

class ToastState {
public:
    /* 追加一条并领新下标；超过上限（4 条）移除最旧并修正悬停下标。 */
    int Show(const QString& text, int type, qint64 nowMs);

    /* 推进计时：到期标离场；离场动画 190ms 后移除。返回是否仍有条目。 */
    bool Tick(qint64 nowMs);

    /* 点击关闭：立即进入离场（不等待自然到期）；非法下标或已离场无动作。 */
    void Dismiss(int idx, qint64 nowMs);
    /* 点击复制：首次点击返回 true 并由调用方写剪贴板；之后 1.2s 内显示绿勾，再次点击不重复。 */
    bool MarkCopied(int idx, qint64 nowMs);

    /* 悬停卡片下标（-1=无）与按钮（0=卡体 1=复制 2=关闭）；返回是否变化。 */
    bool SetHover(int idx, int btn);
    bool ClearHover();

    bool Visible() const { return !m_items.isEmpty(); }
    int  Count() const { return m_items.size(); }
    const ToastItem& At(int idx) const { return m_items.at(idx); }
    int  HoverIdx() const { return m_hoverIdx; }
    int  HoverBtn() const { return m_hoverBtn; }

private:
    QVector<ToastItem> m_items;
    int m_hoverIdx = -1;
    int m_hoverBtn = 0;
};

}   // namespace xjs