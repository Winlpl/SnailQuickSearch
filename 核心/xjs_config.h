#pragma once
/*
 * xjs_config.h — 现有版用户配置（Config/xjs_config.json）的读取与列规格落地
 *
 * 【事实源】运行目录 Config/xjs_config.json（三平台同一口径，只认本机运行目录）：
 *          `窗口` 数组每项 = 一个窗口档案；
 *          本进程主窗取"窗口名称 == 默认窗口"的那一项（没有则取第 0 项）。
 * 【口径】只读不改：现有版运行目录里的配置是用户资产，Qt 侧写入只落在自己的 data/。
 */
#include <QString>
#include <QStringList>

namespace xjs {

struct App;

/* 打开文件增加评分：值 = 每次打开给该项加的分，0 = 禁用。
   档序与参照 XJS_OPEN_RATES 一致；配置/URL 递来的表外值走 SnapOpenScore
   落到“不超过它的最大档”，设置页下拉与 URL cfg 共用这一张表。 */
inline constexpr int kOpenScoreRates[] = {0, 1, 2, 4, 6, 8, 10, 12, 16, 20, 30, 50};
inline constexpr int kOpenScoreRateCount =
    int(sizeof(kOpenScoreRates) / sizeof(kOpenScoreRates[0]));

inline int SnapOpenScore(int v)
{
    if (v <= 0) return 0;
    int best = kOpenScoreRates[0];
    for (int i = 1; i < kOpenScoreRateCount; ++i) {
        if (kOpenScoreRates[i] > v) break;
        best = kOpenScoreRates[i];
    }
    return best;
}

/* 在 App::Load 最开始调用：选皮肤/语言/主窗档案/列规格 */
void LoadUserConfig(App* app);

/* 自定义搜索模式（App::customModes）的落盘读写：
   LoadCustomModes 在 App::Load 载入；SaveCustomModes 由宿主/设置窗在增删改后立即调用。
   存储位置 = data/qt_settings.json 顶层 "自定义搜索模式"（作用范围/窗口名称随条目存）。 */
void LoadCustomModes(App* app);
void SaveCustomModes(App* app);

/* 胶囊值输入历史（App::tagHistory）：同一份 qt_settings.json 顶层 "胶囊输入历史"，
   键 = 档号，值 = [{值, 匹配}]；每档上限 20、最近在前（读侧也不信任手改文件）。 */
void LoadTagHistory(App* app);
void SaveTagHistory(App* app);

/* 胶囊每档用户开关（App::dimUser）：同一份 qt_settings.json 顶层 "胶囊档位设置"，
   键 = 档号，值 = {允许搜索记录?, 默认展开待选项?}（只存用户真改过的那几项；
   参照 g_dimUser 的「声明 = 上限、用户覆盖只在声明允许时关/开」）。 */
void LoadTagDimUser(App* app);
void SaveTagDimUser(App* app);

/* 插件托管标签的历史/缓存与每档开关（App::pluginTagHistory / pluginTagUser）：
   qt_settings.json 顶层 "插件标签历史" / "插件标签档位设置"，键 = PluginTagStoreKey。 */
void LoadPluginTagHistory(App* app);
void SavePluginTagHistory(App* app);
void LoadPluginTagUser(App* app);
void SavePluginTagUser(App* app);

/* 新手引导"不再提示"（App::guideDismissed）：qt_settings.json 顶层
   "新手引导不再提示"；参照 K_GUIDE 进程共享语义，完成第一步/点不再提示才置位。 */
void LoadGuideDismissed(App* app);
void SaveGuideDismissed(bool v);

/* 插件侧栏分组偏好（App::pluginSidebarOrder/Folded）：qt_settings.json 顶层
   "侧栏分组顺序"/"侧栏分组折叠"（字符串数组，键 = 插件 id + \x1f + 分组标识）；
   载入在插件扫描前，保存由侧栏折叠/拖动即时触发。 */
void LoadPluginSidebarPrefs(App* app);
void SavePluginSidebarPrefs(const QStringList& order, const QStringList& folded);

/* 商城详情页配置分组折叠（App::pluginMarketFolded）：qt_settings.json 顶层
   "商城配置分组折叠"（字符串数组，键 = 插件 id + \x1f + 分组名）；折叠即时落盘。 */
void LoadPluginMarketPrefs(App* app);
void SavePluginMarketPrefs(const QStringList& folded);

/* 运行期 Config 目录（exe 同级或其上级的 Config/Filter.json 定位）；找不到返回空 */
QString ConfigDirPath();
QString ConfigFilePath(const QString& name);

} // namespace xjs
