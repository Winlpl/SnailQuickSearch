#pragma once
/*
 * xjs_alias_ask.h — 设置别名 / 添加一句话收藏共用的窗内输入卡
 *
 * 【职责】卡片自己的会话态：开关、用途、标题/说明、FileId 快照、文本编辑值、
 *   背景抓图、几何、悬停与按下颗号，以及布局与整卡绘制。
 * 【边界】不碰 QWidget、不开关定时器、不读引擎、不落盘；点卡外取消、确定/取消
 *   的业务回执仍由宿主执行。光标闪烁定时器由宿主 start/killTimer，卡只记 id。
 */
#include <QPointF>
#include <QPixmap>
#include <QRectF>
#include <QString>
#include <QVector>

#include "xjs_text_edit_state.h"

class QPainter;

namespace xjs {

struct Skin;

class AliasAskCard {
public:
    /* 打开即重置整卡会话：purpose 0=设置别名 / 1=收藏标题 / 2=整块自绘页重命名；
       text 为初始文本。 */
    void Open(int purpose, const QString& title, const QString& desc,
              const QVector<int>& ids, const QString& text,
              const QPixmap& backdrop, qreal W, qreal H);
    void Close();

    bool Active() const { return m_open; }
    int Purpose() const { return m_purpose; }
    /* 重命名卡校验/落盘失败时把说明区当错误行（红字），并按新行数重排卡片。 */
    void SetError(const QString& error, qreal W, qreal H);
    void ClearError(qreal W, qreal H);
    bool ErrorShowing() const { return m_descIsError; }
    const QString& Title() const { return m_title; }
    const QString& Desc() const { return m_desc; }
    const QVector<int>& Ids() const { return m_ids; }
    TextEditState& Edit() { return m_edit; }
    const TextEditState& Edit() const { return m_edit; }

    QRectF Card() const { return m_card; }
    QRectF Input() const { return m_input; }
    QRectF Ok() const { return m_ok; }
    QRectF Cancel() const { return m_cancel; }

    int Hover() const { return m_hover; }
    void SetHover(int hover) { m_hover = hover; }
    int Press() const { return m_press; }
    void SetPress(int press) { m_press = press; }
    /* 光标闪烁定时器 id 只随卡保存；start/killTimer 仍由宿主执行。 */
    int BlinkTimer() const { return m_blinkTimer; }
    void SetBlinkTimer(int id) { m_blinkTimer = id; }
    /* 返回悬停颗号是否变化（宿主据此重绘）。 */
    bool HoverAt(const QPointF& pt);

    void Paint(QPainter& p, qreal W, qreal H, const Skin& skin);

private:
    void Layout(qreal W, qreal H);

    bool m_open = false;
    int m_purpose = 0;          /* 0 = 设置别名 / 1 = 添加到一句话收藏 / 2 = 整块自绘页重命名 */
    QString m_title;
    QString m_desc;
    bool m_descIsError = false; /* true = m_desc 是校验/落盘失败提示（红字） */
    QVector<int> m_ids;         /* 打开前抓的 FileId 快照 */
    TextEditState m_edit;
    QPixmap m_backdrop;
    QRectF m_card, m_input, m_ok, m_cancel;
    int m_hover = 0;            /* 0 无 / 1 确定 / 2 取消 */
    int m_press = 0;
    int m_blinkTimer = 0;       /* 卡打开期间的光标闪烁定时器 id */
};

}   // namespace xjs
