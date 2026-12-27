#pragma once
/*
 * xjs_confirm_dialog.h — 通用确认卡
 *
 * 【边界】只拥有确认卡自身的显示状态（打开/标题/正文/按钮文案/焦点/悬停/按下/
 * 模糊底图/三个命中矩形）与绘制；FileId、模式标识、URL、目标档案等业务快照
 * 仍由宿主在打开前抓取，真正的动作由宿主按回传 int 执行。
 * 【为什么】主窗确认卡与设置窗确认卡各维护一套 m_ask*，几何/命中/绘制逐行重复；
 * 这里只做卡片自身的值搬运，不读引擎/配置，不落盘。
 */
#include <QPixmap>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QtGlobal>

class QPainter;

namespace xjs {

struct Skin;

/* 两套现有视觉，数值只在这里出现一次。
   WideAccent：460 宽 / accent 主色按钮 / 单行标题 / 底部 20。
   NarrowDanger：380 宽 / errSoft+err 危险按钮 / 多行标题 / 底部 24。 */
struct ConfirmDialogStyle {
    qreal cardWidth = 460;
    qreal titleTop = 16;
    qreal buttonBase = 20;
    qreal bottomPad = 20;
    bool  wrapTitle = false;
    bool  dangerOk = false;
    bool  clampEachButton = false;
};

class XjsConfirmDialog {
public:
    static ConfirmDialogStyle WideAccentStyle();
    static ConfirmDialogStyle NarrowDangerStyle();

    void Open(const QString& title, const QString& desc,
              const QString& okText, const QString& cancelText,
              bool hasCancel, const ConfirmDialogStyle& style,
              const QPixmap& backdrop);
    void Close();
    bool Active() const { return m_open; }

    const QString& Title() const { return m_title; }
    const QString& Desc() const { return m_desc; }
    bool HasCancel() const { return m_hasCancel; }
    int  Focus() const { return m_focus; }
    void SetFocus(int focus) { m_focus = focus; }

    const QRectF& CardRect() const { return m_card; }
    const QRectF& OkRect() const { return m_ok; }
    const QRectF& CancelRect() const { return m_cancel; }

    void Paint(QPainter& p, qreal widthDip, qreal heightDip, const Skin& skin);
    /* 只重算三个命中矩形，不画。设置窗点击前按当前页尺寸重算，
       保留原 AskClick 每次现算的时序（窗口刚被拖动缩放、尚未重绘时也命中正确）。 */
    void Layout(qreal widthDip, qreal heightDip);
    int  HoverAt(const QPointF& pt, bool* changed);
    bool Press(const QPointF& pt);
    /* 0 = 无动作 / 1 = 主动作 / 2 = 取消（点卡外空白也回 2，并关闭） */
    int  Release(const QPointF& pt);

private:
    int Hit(const QPointF& pt) const;

    bool    m_open = false;
    bool    m_hasCancel = false;
    QString m_title, m_desc, m_okText, m_cancelText;
    int     m_hover = 0, m_focus = 0, m_press = 0;
    QPixmap m_backdrop;
    QRectF  m_card, m_ok, m_cancel;
    ConfirmDialogStyle m_style;
};

} // namespace xjs
