#pragma once
/*
 * xjs_ext_groups.h — 扩展名档的格式分组词表
 *
 * 一颗 `@扩展名:` 胶囊里写 `视频` / `图片` / `音频` 这类“格式分组词”时，
 * 它不是一个叫“视频”的后缀；要展开成该组真实后缀（mp4/mkv/...）再进 SQL。
 * 这里只保存词表与查询原语，不依赖窗口，也不把任何具体组名写进查询分支。
 *
 * 口径与参照实现的格式分组表一致：先做大小写不敏感整词匹配，命中即取该组后缀；
 * 组表按出现顺序首命中，重复别名不覆盖前面的组。
 */
#include <QStringList>

namespace xjs {

/* 分组词 → 组内后缀（小写、无点）。不是格式分组词返回 false。
   word 两端的空白会被忽略；比较大小写不敏感。 */
bool ExtGroupExtensions(const QString& word, QStringList* extensions);

/* 是不是格式分组词（如 视频 / 图片 / 文档 / 代码）。 */
bool IsExtGroupWord(const QString& word);

/* 是不是组表里登记过的具体后缀（用于区分“mp4”与“报告”这种非格式词）。 */
bool IsKnownExtensionToken(const QString& token);

/* 规范化一颗具体后缀：去前导 `*` / `.`、尾部 `.`、折小写。
   复合写法 `tar.gz` 由调用方拆成各段；本函数只处理单段。空串 = 非法。 */
QString NormalizeExtensionToken(const QString& token);

/* 内置 `@扩展名` ∨ 预设用的格式分组词（保持参照实现的顺序，只列常用组）。 */
QStringList ExtensionGroupPresetWords();

} // namespace xjs
