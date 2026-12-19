#pragma once
/*
 * xjs_search_chrome_hover.h — 标题栏/搜索框/空态按钮的悬停与按下状态
 *
 * 【为什么单独成类】菜单、模式、历史、过滤、清空、溢出、窗口按钮与空态按钮的
 *   hover/press 原来散在 XjsSearchWindow 里，UpdateHover 用一大段布尔比较判断
 *   是否变化，ClearHover 再逐字段清零。收进一个值模型后，比较与清零只有一份，
 *   窗口只负责“指针落到了哪个矩形”。
 *
 * 【边界】不持 QWidget/QPainter，不做几何命中，不重绘、不读引擎/配置；
 *   矩形由窗口算好，本类只接收结果并保存。
 */
#include <QtGlobal>

namespace xjs {

struct SearchChromeHoverValues {
    bool menu = false;
    bool mode = false;
    bool clear = false;
    bool history = false;
    bool filter = false;
    int  filterChip = -1;
    int  filterChipArrow = -1;
    bool overflow = false;
    int  wndBtn = 0;
    bool wndCluster = false;   /* Mac 风格：指针在红黄绿整簇（含圆点之间的间距）内 */
    bool emptyScopeHover = false;

    bool operator==(const SearchChromeHoverValues&) const = default;
};

class SearchChromeHoverState {
public:
    /* 整组比较；有变化才整体赋值并返回 true。对应现有 UpdateHover 的 changed 判定。 */
    bool ApplyHover(const SearchChromeHoverValues& next) {
        if (m_values == next) return false;
        m_values = next;
        return true;
    }

    /* 只清悬停，不清空态按钮 press：现有 ClearHover 移出空态按钮时按下视觉仍保留。 */
    void ClearHover() { m_values = SearchChromeHoverValues(); }

    const SearchChromeHoverValues& Values() const { return m_values; }

    bool EmptyScopePress() const { return m_emptyScopePress; }
    void SetEmptyScopePress(bool on) { m_emptyScopePress = on; }

private:
    SearchChromeHoverValues m_values;
    bool m_emptyScopePress = false;
};

}   // namespace xjs
