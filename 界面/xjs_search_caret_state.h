#pragma once

namespace xjs {

/* 搜索框光标可见态：
   on     = 闪烁相位当前是否亮（输入/移动后强制点亮，定时器翻转）
   active = 窗口级编辑权；绘制时再与重命名态互斥
   定时器、窗口激活判断、重命名互斥仍归 XjsHostWindow / XjsSearchWindow。 */
class SearchCaretState {
public:
    bool On() const { return m_on; }
    void SetOn(bool on) { m_on = on; }

    bool Active() const { return m_active; }
    void SetActive(bool on) { m_active = on; }

private:
    bool m_on = true;
    bool m_active = false;
};

} // namespace xjs
