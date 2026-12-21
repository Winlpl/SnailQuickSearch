#pragma once
/*
 * xjs_rename_state.h — 行内重命名会话状态（每窗一份）
 *
 * 【为什么单独成类】active/目标行/拖选态/旧路径旧名/撤销栈原来散在
 *   XjsSearchWindow 的 7 个字段里；收进来后会话事实只有一个持有者。
 *
 * 【边界】不取行信息、不校验名称、不调 FileOps、不落盘、不重绘。
 *   文本编辑状态仍由窗口的 TextEditState 持有；几何、校验、改名动作留在窗口。
 */
#include <QPair>
#include <QString>
#include <QVector>

namespace xjs {

class RenameState {
public:
    bool Active() const { return m_active; }
    int  Index() const { return m_idx; }
    int  FileId() const { return m_fileId; }   /* 正在改名的文件ID（结果重排后按它找回新行号） */
    int  TargetIndex() const { return m_active ? m_idx : -1; }
    bool Dragging() const { return m_dragging; }
    const QString& OldPath() const { return m_oldPath; }
    const QString& OldName() const { return m_oldName; }
    bool IsDir() const { return m_isDir; }

    /* 进入编辑态：旧路径/旧名/目录标志定格；drag 复位。文本编辑状态由调用方初始化。 */
    void Begin(int idx, int fileId, const QString& oldPath, const QString& oldName, bool isDir) {
        m_active = true;
        m_idx = idx;
        m_fileId = fileId;
        m_oldPath = oldPath;
        m_oldName = oldName;
        m_isDir = isDir;
        m_dragging = false;
    }

    /* 结果换血后行号位移：按文件ID找回同一文件的新行号（编辑态不动）。 */
    void SetIndex(int idx) { m_idx = idx; }

    /* 退出编辑态：只清会话三态，旧路径/旧名按原实现保留。 */
    void EndEditing() {
        m_active = false;
        m_idx = -1;
        m_fileId = -1;
        m_dragging = false;
    }

    void SetDragging(bool on) { m_dragging = on; }

    bool UndoPending() const { return !m_undo.isEmpty(); }
    const QPair<QString, QString>& LastUndo() const { return m_undo.back(); }
    void PushUndo(const QString& oldPath, const QString& newPath) {
        m_undo.push_back({ oldPath, newPath });
    }
    void PopUndo() { m_undo.pop_back(); }   /* 调用方先查 UndoPending */

private:
    bool    m_active = false;
    int     m_idx = -1;
    int     m_fileId = -1;
    bool    m_dragging = false;
    QString m_oldPath;
    QString m_oldName;
    bool    m_isDir = false;
    QVector<QPair<QString, QString>> m_undo;
};

} // namespace xjs
