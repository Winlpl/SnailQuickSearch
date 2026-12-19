#pragma once
/*
 * xjs_category_icons.h — 文件分类图标（Qt 宿主）
 *
 * 数据流只有一条：Filter.json 的每个分类多一个 "图标" 主键（引擎原样存取），
 * 宿主负责把主键解析成图：
 *   内置:<后缀|文件夹|全部>   系统文件类型图标（QFileIconProvider，不打包资源）
 *   插件:<插件id>/<图标标识>  插件清单「分类图标」声明的图片
 *   自定义:<sha1>.png        用户在设置里选的图片；导入时归一成 256px PNG 存
 *                             Config/CategoryIcons，JSON 只存短主键，不存 base64/绝对路径
 * 设置-分类与别名的图标选择器列出 内置 + 全部清单有效的插件图标；
 * 插件侧栏项只写 "图标分类":<分类名>，由宿主按用户选择画，插件不碰路径。
 */
#include <QPixmap>
#include <QString>
#include <QVector>

namespace xjs {

struct CategoryIconChoice {
    QString key;    /* 写进 Filter.json 的稳定主键 */
    QString label;  /* 选择器显示名 */
    QString group;  /* 分组：内置图标 / 插件显示名 */
};

/* 插件清单「分类图标」的界面侧投影；由平台侧适配器填充，界面层不出现插件宿主类型。 */
struct CategoryPluginIcon {
    QString pluginId;
    QString pluginName;
    QString iconId;
    QString name;
};

/* 界面层向平台层索取插件分类图标；只回已归一、已校验的路径。 */
class CategoryIconPluginSource {
public:
    virtual ~CategoryIconPluginSource() = default;
    virtual QString IconPath(const QString& pluginId, const QString& iconId) const = 0;
    virtual QVector<CategoryPluginIcon> Icons() const = 0;
};

/* 由宿主启动期注入；未注入时插件分类图标为空，内置/自定义图标不受影响。 */
void SetCategoryIconPluginSource(CategoryIconPluginSource* source);

/* 内置候选：全部文件、文件夹、PNG、MP4…（固定短表，不随插件变化） */
QVector<CategoryIconChoice> BuiltinCategoryIcons();
/* 插件清单声明的图标（含未启用插件：先能选，启用/上侧栏后才可见） */
QVector<CategoryIconChoice> PluginCategoryIcons();
/* 两组拼一起，选择器直接用 */
QVector<CategoryIconChoice> AllCategoryIcons();

/* 主键 → 图（空/非法/文件缺失返回空图）。带 QPixmapCache，可每帧调用。 */
QPixmap CategoryIconPixmap(const QString& key);
/* 用户自选图片：读入后归一成 PNG 存到 Config/CategoryIcons，返回 自定义:<文件名>。
   失败返回空串，error 可带原因。JSON 只存这个短主键，不存 base64/绝对路径。 */
QString ImportCategoryIconFile(const QString& sourcePath, QString* error = nullptr);
/* 自定义主键 → Config/CategoryIcons 下的绝对路径；非法/缺失返回空。 */
QString CustomCategoryIconPath(const QString& key);
/* 分类名（Filter.json 的 "名称"）→ 主键；没有配置/未选返回空。 */
QString CategoryIconKeyForName(const QString& name);
/* 表格保存后调一次：下次查询重新读 Filter.json（图标本身仍走 QPixmapCache） */
void InvalidateCategoryIconCache();

} // namespace xjs
