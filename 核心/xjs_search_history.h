#pragma once
/*
 * xjs_search_history.h — 搜索历史的“待落账”状态
 *
 * 【为什么单独成类】历史不是每敲一个字就记：输入停稳、链没再变、且这一轮查询
 *   已经结束，才允许落账。原来这段判定和两个字段直接住在宿主里，任何一个
 *   StartSearch/Clear 分支都要记得同时清 pending 与停表，漏一处就会把半截词
 *   或程序恢复词写进历史。这里只收“待落账文本 + arm 时的模式”和判定，
 *   定时器、窗口历史桶、落盘仍由宿主执行。
 *
 * 【边界】不碰 QWidget、不碰引擎、不调 update()、不落配置。
 */
#include <QString>

namespace xjs {

class SearchHistoryRecorder {
public:
    enum class Decision {
        Drop,    /* 不再等待：文本已变/有错误/没有待落账词 */
        Wait,    /* 查询还在跑：宿主 300ms 后再试 */
        Write    /* 可以落账：宿主写入窗口历史桶并立即落盘 */
    };

    /* 输入停稳时记下待落账词与当时的模式；空文本由宿主走 Clear。 */
    void Arm(const QString& text, int mode);
    void Clear();

    bool Pending() const { return !m_text.isEmpty(); }
    const QString& Text() const { return m_text; }
    int Mode() const { return m_mode; }

    /* 当前框内文本 / 查询中 / 有错误 → 三态判定。 */
    Decision Decide(const QString& current, bool searching, bool hasError) const;

private:
    QString m_text;
    int     m_mode = 0;
};

}   // namespace xjs
