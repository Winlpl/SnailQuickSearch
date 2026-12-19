#pragma once
/*
 * xjs_text_edit_state.h — 三处内嵌文本编辑框共用的状态与纯操作
 *
 * 【边界】只收“文本 + 选区 + 光标 + 组字串 + 横向滚动 + 闪烁相位”这组值，
 * 以及不依赖控件/几何的纯操作。光标闪烁定时器、重绘、IME 候选窗定位、
 * 控件矩形与 EnsureCaretVisible 的几何算式仍归各宿主。
 * 【为什么】行内重命名 / 别名卡 / 模式对话框三套状态机逐字重复；这里只做值搬运，
 * 不持有 QWidget/QPainter，不读引擎/配置，不落盘。
 */
#include <QString>
#include <QtGlobal>

namespace xjs {

struct TextEditState {
    QString text;
    QString preedit;
    int     caret = 0;
    int     selStart = -1;
    int     selEnd = -1;
    int     anchor = -1;
    bool    caretOn = true;
    qreal   scroll = 0;

    bool HasSelection() const { return selEnd > selStart; }
};

/* 纯函数：只改入参 state，不碰 IME/定时器/重绘/几何。
   下标一律先夹到 [0, text.size()]；caretOn/preedit 的清理时机仍由调用方决定。 */
struct TextEditOps {
    static void ClearSelection(TextEditState& s);
    static void DeleteSelection(TextEditState& s);
    static bool DeleteBackward(TextEditState& s);   /* 返回是否真删了文本 */
    static bool DeleteForward(TextEditState& s);
    /* 调用前选区已删；allowNewline=false 时只保留 >=0x20 的字符 */
    static void Insert(TextEditState& s, const QString& text, bool allowNewline);
    static void SetPreedit(TextEditState& s, const QString& text);
    /* 全选：sel=0..size、caret=size；anchor 不动，由调用方按各自口径补 */
    static void SelectAll(TextEditState& s);
    /* 别名卡/模式框语义：extend 时 anchor<0 才补锚点 */
    static void CaretTo(TextEditState& s, int index, bool extend);
    /* 重命名语义：有选区时按 caret 所在端取另一端的锚点 */
    static int  AnchorOf(const TextEditState& s);
    /* 显式锚点扩选：重命名/双击选词共用 */
    static void ExtendTo(TextEditState& s, int index, int anchor);
};

} // namespace xjs
