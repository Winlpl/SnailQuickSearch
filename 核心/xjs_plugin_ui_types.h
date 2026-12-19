#pragma once
/*
 * xjs_plugin_ui_types.h — 插件与界面共享的数据契约
 *
 * 这些结构只描述清单/运行时公开给界面的字段，不包含 DLL 句柄、宿主窗口指针
 * 或任何平台实现。平台插件宿主与界面插件端口都从这里取类型，避免界面层
 * 为了几个纯数据字段去 include 整个 xjs_plugin_host.h。
 */
#include <QString>
#include <QStringList>
#include <QVector>

namespace xjs {

/* 清单「托管标签」一项（托管搜索档）。label 是上屏前缀，aliases 含 label 本身；
   key 是回调里认的标识；callable = 插件导出了 OnTagRequest。 */
struct PluginModeInfo {
    QString pluginId;
    QString pluginName;  /* 插件显示名：模式简介为空时与原版 b.name 同口径兜底 */
    QString modeId;
    QString name;
    QString desc;
    QString type;        /* sql / wildcard / regex / lua */
    QString tpl;         /* 空 = 接管型（OnSearchMode），非空 = 模板型 */
    bool takeover() const { return tpl.isEmpty(); }
};

struct HostedTagOption {
    QString value;
    QString label;
    QString hint;
};

struct HostedTagInfo {
    QString pluginId;
    QString key;
    QString label;
    QString defaultValue;
    QStringList aliases;
    bool callable = false;
    bool editable = true;
    QString fieldKey;
    QVector<HostedTagOption> options;   /* 清单「可选输入」；回调「候选」可覆盖 */
    bool history = true;                /* 清单「历史输入」：允许这一档记输入历史 */
    bool cache = true;                  /* 清单「缓存数据」：插件答不上来时用记下的 类型/查询 兜底 */
    QStringList altKeys;                /* 清单「等价档」：同插件内可只换字段不换值的兄弟档标识（已双向补齐） */
};

/* 清单「分类图标」一项：插件自备的分类图标文件。
   设置-分类与别名的图标选择器把它列进「插件图标」组；Filter.json 里存
   的稳定主键是 插件:<插件id>/<标识>，不存绝对路径。 */
struct PluginIconInfo {
    QString pluginId;
    QString pluginName;
    QString iconId;
    QString name;
    QString filePath;   /* 已按插件目录归一并做目录逃逸校验的绝对路径 */
};

} // namespace xjs
