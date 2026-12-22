#pragma once
/*
 * xjs_confirm_request.h — 确认卡打开前的业务快照
 *
 * 【职责】只装“确认对象是谁”：种类、FileId 快照、更新下载地址、URL 待打开路径、
 *   一句话反馈的句子与整链。卡片显示/命中/绘制在 XjsConfirmDialog。
 * 【边界】不碰 QWidget/引擎/网络/配置；Begin/Clear 只做值归零与赋值。
 */
#include <QString>
#include <QVector>

namespace xjs {

enum class ConfirmAskKind { None, OpenMulti, RevealMulti, Missing, Update, Feedback, UrlRun, Properties, CrashPrompt, CrashReview };

class ConfirmRequest {
public:
    /* 换一种确认 = 整份快照重来；旧种类残留的 URL/路径/反馈句不会串到新卡。 */
    void Begin(ConfirmAskKind kind) {
        m_kind = kind;
        m_ids.clear();
        m_url.clear();
        m_path.clear();
        m_sentence.clear();
        m_chain.clear();
        m_crashPath.clear();
        m_crashText.clear();
    }
    void Clear() { Begin(ConfirmAskKind::None); }

    void SetIds(const QVector<int>& ids) { m_ids = ids; }
    void SetUrl(const QString& url) { m_url = url; }
    void SetPath(const QString& path) { m_path = path; }
    void SetFeedback(const QString& sentence, const QString& chain) {
        m_sentence = sentence;
        m_chain = chain;
    }
    void SetCrash(const QString& path, const QString& text) {
        m_crashPath = path;
        m_crashText = text;
    }

    ConfirmAskKind Kind() const { return m_kind; }
    const QVector<int>& Ids() const { return m_ids; }
    const QString& Url() const { return m_url; }
    const QString& Path() const { return m_path; }
    const QString& Sentence() const { return m_sentence; }
    const QString& Chain() const { return m_chain; }
    const QString& CrashPath() const { return m_crashPath; }
    const QString& CrashText() const { return m_crashText; }

private:
    ConfirmAskKind m_kind = ConfirmAskKind::None;
    QVector<int> m_ids;     /* 打开前抓的 FileId 快照（结果集变化不影响对象） */
    QString m_url;          /* 更新确认：下载地址 */
    QString m_path;         /* URL run= 确认：待打开的目标路径 */
    QString m_sentence;     /* 反馈确认：待提交的句子 */
    QString m_chain;        /* 反馈确认：整链 */
    QString m_crashPath;    /* 崩溃报告确认：待处理报告路径 / 展示文本 */
    QString m_crashText;
};

}   // namespace xjs
