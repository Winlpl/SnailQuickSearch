#pragma once
#include <QString>
#include <QVector>
#include "xjs_tags.h"

namespace xjs {

/* 搜索框撤销栈：一格 = 一次改动前的“文字 + 光标 + 整条胶囊链”。
   60 帧上限、首帧垫底、同指纹去重、回放期不记账都在这里；
   还原后的 RecomputeLayout / 查询重跑仍归 XjsSearchWindow。 */
class SearchUndoState {
public:
    struct Frame {
        QString  text;
        int      caret = 0;
        TagStrip tags;
        QString  sig;
    };

    bool Record(const Frame& frame)
    {
        if (m_silent) return false;
        if (m_frames.isEmpty()) {
            /* 空栈先垫一帧“什么都没打”：否则第一笔改动只留下改完那一帧，Ctrl+Z 无处可回 */
            Frame blank;
            blank.sig = QString(QChar(1)) + QChar(1) + QLatin1Char('-');
            m_frames.push_back(blank);
        }
        if (m_frames.back().sig == frame.sig) return false;
        m_frames.push_back(frame);
        while (m_frames.size() > 60) m_frames.removeFirst();
        return true;
    }

    bool BeginUndo(Frame* out)
    {
        if (m_frames.size() < 2) return false;
        m_frames.removeLast();                /* 丢掉“此刻”这一帧 */
        if (out) *out = m_frames.back();      /* 保留：连续 Ctrl+Z 继续往前 */
        m_silent = true;                      /* 回放期不记帧，免得自己记自己 */
        return true;
    }

    void EndUndo() { m_silent = false; }
    bool Silent() const { return m_silent; }

private:
    QVector<Frame> m_frames;
    bool m_silent = false;
};

} // namespace xjs
