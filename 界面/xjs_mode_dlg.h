#pragma once
/*
 * xjs_mode_dlg.h — 添加/编辑搜索模式的窗内模态卡
 *
 * 【职责】卡片自己的会话态：开关、编辑身份、三个文本字段、类型/范围选择、
 *   背景抓图、全部几何、按下/滚动条/删除二次确认，以及布局、整卡绘制、
 *   字段命中、光标/选区/滚动与快捷键处理。
 * 【边界】不碰 QWidget、不开关定时器、不读引擎、不落配置；打开前的自定义
 *   模式查找、保存/删除的业务落盘与重搜仍由宿主执行。光标闪烁定时器由宿主
 *   start/killTimer，卡只记 id。
 */
#include <QPointF>
#include <QPixmap>
#include <QRectF>
#include <QString>

#include "xjs_text_edit_state.h"

class QKeyEvent;
class QPainter;

namespace xjs {

struct Skin;

class ModeDlgCard {
public:
    enum class Action { None, Close, Save, Delete };

    struct Field {
        TextEditState edit;      /* 文本/选区/光标/组字串/横向滚动（共用状态机） */
        qreal   scrollY = 0;     /* 模板多行纵向滚动 */
        int     vx = -1;         /* 连续 ↑↓ 的期望列（其它键复位） */
        int     dragAnchor = -1; /* 本手势拖选锚点（第一次真移动才落成选区） */
    };

    struct KeyResult {
        bool   handled = false;
        Action action = Action::None;
    };

    /* 打开即重置整卡会话；文本三字段由宿主先按编辑态取好再传入。 */
    void Open(bool edit, const QString& id, const QString& ownerName,
              const QString& name, const QString& desc, const QString& tpl,
              int type, int scope, const QPixmap& backdrop, qreal W, qreal H);
    void Close();

    bool Active() const { return m_open; }
    bool Editing() const { return m_edit; }
    const QString& EditId() const { return m_editId; }
    const QString& OwnerName() const { return m_ownerName; }
    int Type() const { return m_type; }
    int Scope() const { return m_scope; }
    int ActiveField() const { return m_active; }
    void SetActiveField(int field) { m_active = field; }
    Field& F(int i) { return m_f[i]; }
    const Field& F(int i) const { return m_f[i]; }
    Field* Focused() { return (m_active >= 0 && m_active < 3) ? &m_f[m_active] : nullptr; }
    const Field* Focused() const { return (m_active >= 0 && m_active < 3) ? &m_f[m_active] : nullptr; }

    QRectF Card() const { return m_card; }
    QRectF Ok() const { return m_ok; }
    QRectF Cancel() const { return m_cancel; }
    QRectF Del() const { return m_del; }
    QRectF TypeRect(int i) const { return (i >= 0 && i < 5) ? m_typeR[i] : QRectF(); }
    QRectF ScopeRect(int i) const { return (i >= 0 && i < 2) ? m_scopeR[i] : QRectF(); }

    /* 光标闪烁定时器 id 只随卡保存；start/killTimer 仍由宿主执行。 */
    int BlinkTimer() const { return m_blinkTimer; }
    void SetBlinkTimer(int id) { m_blinkTimer = id; }

    int FieldAt(const QPointF& pt) const;
    QRectF TextArea(int field) const;
    /* 模板区滚动条几何（渲染/命中共用；无溢出返回空矩形） */
    void SbGeom(bool horizontal, QRectF* track, QRectF* thumb) const;

    /* 返回是否消费；点卡外置 closeRequested，命中字段置 fieldFocused（宿主据此重启光标表）。 */
    bool PressAt(const QPointF& pt, bool* closeRequested, bool* fieldFocused);
    bool ReleaseAt(const QPointF& pt, Action* action);
    /* 返回是否需要重绘。 */
    bool MoveTo(const QPointF& pt);
    bool DoubleClickAt(const QPointF& pt);
    bool WheelAt(const QPointF& pt, qreal angleDeltaY, bool horizontal);
    KeyResult Key(QKeyEvent* ev);

    bool InputText(const QString& t);
    bool SetPreedit(const QString& t);
    bool CaretTo(int idx, bool keepSel);
    bool SelectAll();
    bool DeleteSelection();
    void EnsureCaretVisible();
    bool EditCmd(int id);
    bool BlinkTick();
    /* 窗口失活：整卡字段光标一起亮/灭（参照 XjsCaretBlink::SetWindowActive）。 */
    void SetCaretOnAll(bool on);
    void ClearSbHover() { m_sbHover = 0; }

    void Paint(QPainter& p, qreal W, qreal H, const Skin& skin);

private:
    void Layout(qreal W, qreal H);
    void DropField(int k);

    bool m_open = false;
    bool m_edit = false;
    QString m_editId;
    QString m_ownerName;
    int m_type = 0;       /* 0 通配符 / 1 正则 / 2 SQL / 3 Lua / 4 Lua 执行 */
    int m_scope = 0;      /* 0 全局共享 / 1 仅本窗口 */
    int m_active = -1;    /* 0 名称 / 1 简介 / 2 模板；-1 无字段聚焦 */
    Field m_f[3];
    bool m_delConfirm = false;
    QPixmap m_backdrop;
    QRectF m_card, m_nameR, m_descR, m_tplR, m_typeR[5], m_scopeR[2], m_ok, m_cancel, m_del;
    int m_press = 0;      /* 1..5 类型 / 6..7 范围 / 8 取消 / 9 保存 / 10 删除 */
    int m_sbHover = 0;    /* 模板滚动条悬停：1 纵 / 2 横 */
    bool m_sbDragV = false, m_sbDragH = false;
    qreal m_sbGrab = 0;
    int m_blinkTimer = 0;
};

}   // namespace xjs
