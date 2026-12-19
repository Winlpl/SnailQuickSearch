#pragma once

/* 文本编辑共用原语：UTF-16 插入步进、词字符、点 → 插入点。
   只收各输入框逐字重复的纯计算，不持有编辑态（各编辑框仍自持字段）。 */

#include <QChar>
#include <QString>
#include <QtGlobal>

class QFontMetricsF;

namespace xjs::text {

/* 普通字符 ±1；UTF-16 代理对整颗跳过（与重命名 / 别名卡 / 模式对话框同一语义）。
   越界下标先夹到 [0, size]，不读越界字符。 */
int Step(const QString& text, int index, int direction);

/* 词字符：字母或数字、下划线、非 ASCII（各编辑框 Ctrl+方向 / 双击选词的共同判据） */
bool IsWordChar(QChar c);

/* 点 → 最近的字符边界下标；文本为空或超出末端回尾。 */
int NearestBoundary(const QString& text, const QFontMetricsF& fm, qreal x);

/* 按 UTF-16 单元截断，但不把代理对切成半个字符：
   截断点落在高代理之后时丢掉该高代理；末尾只剩孤立高代理时也丢弃。 */
QString TruncateUtf16(const QString& text, int maxUnits);

} // namespace xjs::text
