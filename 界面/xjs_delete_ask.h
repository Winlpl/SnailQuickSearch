#pragma once
/*
 * xjs_delete_ask.h — 删除确认模态卡
 *
 * 【边界】只拥有确认卡自身的显示状态（打开/永久删除勾选/焦点/悬停/按下/模糊底图/
 * 四个命中矩形）与绘制；FileId 快照由宿主在打开前抓取，真正的删除动作仍归宿主。
 */
#include <QPixmap>
#include <QPointF>
#include <QRectF>
#include <QVector>

class QPainter;

namespace xjs {

struct Skin;

class XjsDeleteAsk {
public:
    void Open(const QVector<int>& ids, bool permanentDefault, const QPixmap& backdrop);
    void Close();
    bool Active() const { return m_open; }

    bool Permanent() const { return m_permanent; }
    void SetPermanent(bool on) { m_permanent = on; }
    void TogglePermanent() { m_permanent = !m_permanent; }
    const QVector<int>& Ids() const { return m_ids; }

    int Focus() const { return m_focus; }
    void SetFocus(int focus) { m_focus = focus; }

    void Paint(QPainter& p, qreal widthDip, qreal heightDip, const Skin& skin);
    int HoverAt(const QPointF& pt, bool* changed);
    bool Press(const QPointF& pt);
    /* action: 0 = 无动作，1 = 确认删除，2 = 取消，3 = 切换永久删除。 */
    bool Release(const QPointF& pt, int* action);

private:
    int Hit(const QPointF& pt) const;

    bool         m_open = false;
    bool         m_permanent = false;
    QVector<int> m_ids;
    int          m_hover = 0;
    int          m_focus = 0;
    int          m_press = 0;
    QPixmap      m_backdrop;
    QRectF       m_card, m_ok, m_cancel, m_check;
};

} // namespace xjs
