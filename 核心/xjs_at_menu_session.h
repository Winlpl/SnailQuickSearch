#pragma once
/*
 * xjs_at_menu_session.h — `@` 候选浮层绑定的输入位置与会话态
 *
 * 【为什么单独成类】外层 `@`（还没成胶囊）与胶囊值层共用同一个浮层：
 *   触发位置、绑定的胶囊下标、是否 ∨ 强制、是否摆控制行必须一起切。
 *   原来五份字段在打开/关闭/换层三处各清一部分，漏一个就会把外层当胶囊层收。
 *   浮层对象本身仍留宿主，这里只记“这一层是谁、从哪来、摆不摆控制行”。
 *
 * 【边界】不碰浮层、不碰输入框、不重绘。
 */
#include <QString>

namespace xjs {

class AtMenuSession {
public:
    /* 框内末尾打 `@`：head = `@` 之前的文字，start = `@` 下标；未绑定胶囊。 */
    void BeginOuter(const QString& head, int start);
    /* 胶囊 ∨/右键或值区 `@`：绑定胶囊下标；清掉外层触发头。 */
    void BeginTag(int tag, bool forced, bool ctl);
    /* 收起：触发位置/胶囊/强制/控制行全清；head 保留（原实现如此）。 */
    void Close();

    const QString& Head() const { return m_head; }
    int Start() const { return m_start; }
    int Tag() const { return m_tag; }
    bool Forced() const { return m_forced; }
    bool Ctl() const { return m_ctl; }

private:
    QString m_head;
    int     m_start = -1;
    int     m_tag = -1;
    bool    m_forced = false;
    bool    m_ctl = false;
};

}   // namespace xjs
