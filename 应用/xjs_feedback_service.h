#pragma once
/*
 * xjs_feedback_service.h — 一句话胶囊反馈的唯一上传入口
 *
 * 【职责】组包（类型/版本/句子/链/系统/语言）并 POST；只回报成功/失败。
 *        展示确认卡、收集输入、Toast 都属于 UI，不在这里。
 * 【边界】应用层；只依赖 QtCore/QtNetwork。
 * 【策略】单飞：上一次上传未完成时直接拒绝，不排队、不重试。
 */
#include <QObject>
#include <QString>

namespace xjs {

class FeedbackService : public QObject {
    Q_OBJECT
public:
    explicit FeedbackService(QObject* parent = nullptr);

    bool Busy() const { return m_busy; }

    /* 返回 false = 空句子或上一次仍未结束 */
    bool Submit(const QString& sentence, const QString& chain, const QString& appVersion,
                const QString& languageCode);

signals:
    void submitted();
    void failed();

private:
    bool m_busy = false;
};

} // namespace xjs
