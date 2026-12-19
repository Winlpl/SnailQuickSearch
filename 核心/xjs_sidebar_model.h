#pragma once
/*
 * xjs_sidebar_model.h — 插件侧栏的最小视图模型（Qt 宿主）
 *
 * 数据语义归插件：宿主只保存标题/徽标/选中态并负责画出来；
 * 点击项回 OnCommand(标识)，与参照侧栏同一条派发口径。
 */
#include <QString>
#include <QVector>

namespace xjs {

struct PluginSidebarItem {
    QString key;       /* 点击回传的 cmdId（缺省 = 标题） */
    QString title;
    QString icon;      /* 可选字形图标（emoji 按单色轮廓画） */
    QString iconColor; /* 可选 #RRGGBB 字形色；空/非法 = 主题文字淡色 */
    QString iconPath;  /* 可选：画该路径在文件管理器里的真实图标 */
    QString iconFile;  /* 可选：插件自备图片（相对路径按插件目录归一；优先于 iconPath/字形） */
    QString category;  /* 可选：分类名；宿主按 设置-分类与别名 里选的图标画，优先级最高 */
    QString badge;     /* 徽标文本；与容量条同显时容量条优先 */
    int capacity = -1; /* 0..100 = 已用百分比容量条；<0 = 不画 */
    QString capacityColor; /* 可选 #RRGGBB 容量条填充色；空/非法 = 主题 accent */
    bool selected = false;
};

struct PluginSidebarGroup {
    QString pluginId;  /* 归属插件；命令派发用 */
    QString key;       /* 分组标识（清单缺省 = 标题） */
    QString prefKey;   /* 折叠/顺序偏好的稳定键：pluginId + \x1f + 分组标识（无标识用 #组内序号） */
    QString title;     /* 空 = 不画标题行，项直接排 */
    bool folded = false;
    bool acceptsDrop = false;  /* 归属插件有 OnDrop：拖入时整组压淡 accent，标题行画「可拖入」 */
    QVector<PluginSidebarItem> items;
};

struct PluginStatusBarItem {
    QString pluginId;  /* 归属插件；命令派发用 */
    QString cmd;       /* 点击回 OnCommand(cmdId) */
    QString text;
    QString tip;
    int order = 10;
    bool enabled = false;
};

} // namespace xjs
