#pragma once
/*
 * xjs_delete_landing.h — 删除后选中落点的一次性锚点
 *
 * 【为什么单独成类】删除确认前记下“首个被删行”的行号/旧行身份/当时总行数，
 *   等同步收缩那一拍再补选；期间结果换血要作废，超过 15 秒也要作废，命中即消费。
 *   原来五个字段散在宿主，三处清/记容易漏；收进来后宿主只做行数判断与选中。
 *
 * 【边界】不碰窗口、引擎、选中集；时间由调用方传入。
 */
#include <QtGlobal>

namespace xjs {

class DeleteLandingState {
public:
    /* 确认删除时抓拍：row = 首个被删行当前行号，oldCount = 当时结果行数，
       oldFileId = 该行 FileId。 */
    void Arm(int row, int oldCount, int oldFileId, qint64 nowMs);

    /* 只清待定标志；其余快照字段保留（与原实现一致，下次 Arm 会覆盖）。 */
    void Clear() { m_pending = false; }

    bool Pending() const { return m_pending; }
    bool Expired(qint64 nowMs) const { return m_pending && nowMs - m_tick > 15000; }

    int Row() const { return m_row; }
    int OldCount() const { return m_oldCount; }
    int OldFileId() const { return m_oldFileId; }

private:
    bool    m_pending = false;
    int     m_row = -1;
    int     m_oldCount = 0;
    int     m_oldFileId = -1;
    qint64  m_tick = 0;
};

}   // namespace xjs
