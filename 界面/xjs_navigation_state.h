#pragma once
/*
 * xjs_navigation_state.h — 会话导航栈（每窗一份）
 *
 * 【职责】提交型搜索记账、前后目标查询、游标推进、回放闸门。
 * 【边界】不读搜索框文字、不触发搜索、不改历史菜单、不重绘、不落盘。
 *   词条规范化、回放动作、UI 刷新仍由 XjsSearchWindow / XjsHostWindow 负责。
 */
#include <QString>
#include <QStringList>

namespace xjs {

class NavigationState {
public:
    /* 提交型搜索记账：空词不记；回放中不记；回退位发起新搜索时截断前进分支；
       相邻去重；上限 200；游标落到栈尾。 */
    void Commit(const QString& word);

    /* dir 方向的目标词；越界/栈空返回空串。游标不在这里推进。 */
    QString Peek(int dir) const;

    /* 游标推进：qBound(-1, pos + dir, stack.size() - 1)。 */
    void Step(int dir);

    int  Pos() const { return m_pos; }
    bool Jumping() const { return m_jumping; }
    void SetJumping(bool on) { m_jumping = on; }

private:
    QStringList m_stack;
    int  m_pos = -1;
    bool m_jumping = false;
};

} // namespace xjs
