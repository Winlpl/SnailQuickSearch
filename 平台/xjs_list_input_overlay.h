#pragma once
/*
 * xjs_list_input_overlay.h — list.paint 宿主控件浮层 (输入框 / 下拉框 / 复选 / 单选 / 开关 / 滑块 / 数字框)
 *
 * 插件在绘制帧里经 ops->Input / ops->Control 声明控件 (kind + id + 画布矩形 + 初值/选项/标志)，
 * 宿主用真实子控件叠在列表上方：输入法、光标、选区、复制粘贴、键盘、无障碍全部原生；
 * 控件自己吃鼠标/键盘，值变化以 EDIT/SUBMIT/BLUR/CHANGE 经 Sink 回给宿主再转插件。
 *
 * 控件按 (scope, rowFileId, id) 池化：本帧未声明的隐藏但保留状态；同 key 换控件类型则重建；
 * value 只在首次创建/重建时作初值，之后以用户操作为准 (与 QLineEdit 同口径)。
 */
#include <QHash>
#include <QString>
#include <QVector>

#include <functional>

#include "xjs_plugin_window_port.h"

using xjs::PluginListInputSpec;

class QWidget;

class XjsListInputOverlay {
public:
    /* kind = XJS_LIST_INPUT_EDIT / SUBMIT / BLUR / CHANGE; index/checked = Control 附带 (-1 不适用) */
    using Sink = std::function<void(int kind, int scope, int rowIndex, int rowFileId,
                                    const QString& id, const QString& value, int index, int checked)>;
    explicit XjsListInputOverlay(QWidget* parent);
    ~XjsListInputOverlay();

    void SetSink(Sink sink) { m_sink = std::move(sink); }
    /* 同步本帧控件表 (空 = 隐藏全部)；由宿主窗口在绘制帧末排队到事件循环调用 */
    void Sync(const QVector<PluginListInputSpec>& specs);
    void Clear();
    /* 所属搜索窗换肤后重设全部池化控件外观（只刷本窗的浮层控件） */
    void RefreshSkin();

private:
    struct Widgets;
    QWidget* m_parent = nullptr;
    Sink m_sink;
    QHash<QString, Widgets*> m_items;

    void Emit(QWidget* root, int eventKind, const QString& value, int index, int checked);
    void ApplyLook(Widgets* it);
    void Configure(Widgets* it, const PluginListInputSpec& s, bool create);
    Widgets* Create(const PluginListInputSpec& s);
    void Destroy(Widgets* it);
    static QString KeyOf(const PluginListInputSpec& s);
};
