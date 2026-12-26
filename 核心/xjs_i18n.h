#pragma once
/*
 * xjs_i18n.h — 语言包（M1 只读 zh.json 的扁平键值）
 *
 * 【事实源】运行目录 languages/ 下的语言包 JSON（开发构建还可回退仓库
 *          资源/种子/languages）：一个扁平 JSON，键是 `域.名称`，值是文案。
 * 【口径】标签文本一律走 Tr()，不许在绘制代码里写中文（与现有版 XjsT 同义）。
 * 【不做】语言切换、缺键回落链、复数 —— 那些在 M8。
 */
#include <QHash>
#include <QString>

#include <memory>

namespace xjs {

/* 读一个语言包并设为进程默认表；失败返回 false 并给原因。 */
bool LoadLanguage(const QString& path, QString* err);

/* 把语言包载入缓存（不替换进程默认表）；每窗独立语言共用以语言代码为键的缓存表。 */
bool EnsureLanguagePack(const QString& code, QString* err = nullptr);

/* 作用域内 Tr() 取指定语言包（RAII，退出时恢复上一层；仅 UI 线程生效，线程局部覆盖）。 */
class LangScope {
public:
    explicit LangScope(const QString& languageCode);
    ~LangScope();
    LangScope(const LangScope&) = delete;
    LangScope& operator=(const LangScope&) = delete;
private:
    const QHash<QString, QString>* m_prev = nullptr;
    /* 持有一份共享引用：作用域期间即使 LoadLanguage 替换了缓存表，旧表也不会被释放。 */
    std::shared_ptr<const QHash<QString, QString>> m_keep;
};

/* 按"可执行同级 → 构建树相对路径"找 languages/<code>.json；找不到返回空串。 */
QString FindLanguageFile(const QString& code);

/* 语言相关的非 QWidget 文案刷新：macOS 原生菜单栏 + 动态侧栏（type-stats 等
   插件缓存的标题）。菜单动作在启动时按当前语言建一次，切换语言后由设置页/
   插件设置路径调用这里重设文案；其它平台只重建侧栏。 */
void RefreshNativeMenuBar();

/* 系统 UI 语言 → 语言包代码（参照 XjsI18nSystemLang：中文按台/港/澳分繁简，
   韩/泰/马来各自成档，其余英语）。 */
QString SystemLanguageCode();

/* 配置里的语言代码 → 实际语言包代码："auto"/空 = SystemLanguageCode()，其余原样。 */
QString EffectiveLanguageCode(const QString& code);


/* 取一条文案；键不存在时原样返回键（便于一眼看出漏翻）。 */
QString Tr(const QString& key);

/* 用中文原文反查 `设置.*` 键再翻译（设置窗文案原文即 zh 包的值）。 */
QString TrZh(const QString& zhText);

/* 设置窗行/卡片：先用中文标题反查 `设置.*` / `设置分类.*` 键（支持短标签与键尾同名），
   命中则标题走键；descAllow 时说明优先用同键 `.说明`，缺失才保留原说明。
   标题未命中时回落到 TrZh 的精确反查。 */
void TranslateSettingsText(QString* title, QString* desc, bool descAllow);

/* 把 `{0}` 占位替换成实参（现有版 XjsFmt 同义）。 */
QString Fmt(const QString& pattern, const QStringList& args);

/* 纯千分位计数（参照 XjsNumText）：13,789；不附万位简写。询问框等"精确项数"用这一条。 */
QString NumText(qlonglong n);

/* 状态栏/进度计数：千分位 + 万位简写（4,483,452 (448.3万)）；万位整除不带小数。 */
QString WanText(qlonglong n);

} // namespace xjs
