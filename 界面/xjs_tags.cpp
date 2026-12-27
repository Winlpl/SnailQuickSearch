#include "xjs_tags.h"

#include <algorithm>
#include <cmath>

#include <QDate>
#include <QDateTime>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainterPath>
#include <QRegularExpression>
#include <QTime>

#include "xjs_app.h"
#include "xjs_config.h"
#include "xjs_dims.h"
#include "xjs_ext_groups.h"
#include "xjs_i18n.h"
#include "xjs_nl_host.h"
#include "xjs_path.h"
#include "xjs_path_rule.h"
#include "xjs_tags_plugin_source.h"

#include "自然语言/xjs_nl.h"   /* 只取 XMODE_* 常量：语法本身不许在界面层再写一份 */

namespace xjs {
namespace {

TagsPluginSource* g_tagsPluginSource = nullptr;

constexpr qreal kTagH = 20;
constexpr qreal kTagGap = 4;
constexpr qreal kTagPad = 8;
constexpr qreal kTagRadius = 10;
constexpr qreal kTagCtlW = 18;      /* × 盒（14 圆 + 4 缝） */
constexpr qreal kTagMenuW = 15;     /* ∨ 盒（11 宽 + 4 缝，贴 × 左侧） */

bool DimHasOptions(int dim) {
    /* 插件托管标签的候选是运行时问 OnTagRequest，静态表不知道有没有；
       一律给 ∨，点开为空时菜单自然收起。@图表 的候选是插件脚本目录现列（TagOptionsFor 注入）。 */
    return dim == TD_PLUGIN || dim == TD_CHART || TagAcceptsMatch(dim) || !TagPresets(dim).isEmpty();
}
bool TagHasMenu(const InputTag& t) {
    /* 多来源模式胶囊的 ▾ = 切来源菜单；点击路仍只认有可选输入的档（见 PartAt）。 */
    return DimHasOptions(t.dim) || (t.dim == TD_CMODE && t.modeSources.size() > 1);
}
constexpr qreal kTagMinTextW = 28;
constexpr qreal kTagStripShare = 0.75;

QFont TagFont() { return App::Get().UiFont(11.5, QFont::Medium); }

QString ColonFor(const QString& label) {
    /* 现有版 XjsCharWantsWideColon：汉字/假名用全角冒号，拉丁用半角 */
    if (label.isEmpty()) return QStringLiteral("：");
    const QChar c = label.at(label.size() - 1);
    const ushort u = c.unicode();
    return (u >= 0x2E80 && u <= 0x9FFF) || (u >= 0xF900 && u <= 0xFAFF)
               ? QStringLiteral("：") : QStringLiteral(":");
}

QString SqlQuote(const QString& s) {
    QString v = s;
    v.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + v + QLatin1Char('\'');
}

QString SqlLikeEscape(const QString& s) {
    QString v = s;
    v.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    v.replace(QLatin1Char('%'), QStringLiteral("\\%"));
    v.replace(QLatin1Char('_'), QStringLiteral("\\_"));
    v.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + QStringLiteral("%") + v + QStringLiteral("%") + QLatin1Char('\'');
}

/* 一句话里的中文数字（最近三天 / 五百兆）：参照原版 XjsNlCnNum 的常用段，
   只处理 千以内 + 万（"一万二"在下一次用到时再补尾数口径，别在这里猜）。 */
int CnDigitOf(QChar c) {
    switch (c.unicode()) {
    case 0x96F6: case 0x3007: return 0;   /* 零 / 〇 */
    case 0x4E00: return 1;                /* 一 */
    case 0x4E8C: case 0x4E24: return 2;   /* 二 / 两 */
    case 0x4E09: return 3;
    case 0x56DB: return 4;
    case 0x4E94: return 5;
    case 0x516D: return 6;
    case 0x4E03: return 7;
    case 0x516B: return 8;
    case 0x4E5D: return 9;
    default: return -1;
    }
}

bool CnNumToInt(const QString& s, int* out) {
    if (!out) return false;
    int total = 0, section = 0, num = 0;
    bool any = false;
    for (const QChar c : s) {
        const int d = CnDigitOf(c);
        if (d >= 0) {
            num = num * 10 + d;
            any = true;
            continue;
        }
        int unit = 0;
        if (c == QChar(0x5341)) unit = 10;          /* 十 */
        else if (c == QChar(0x767E)) unit = 100;    /* 百 */
        else if (c == QChar(0x5343)) unit = 1000;   /* 千 */
        else if (c == QChar(0x4E07)) {              /* 万 */
            section += num;
            total += section * 10000;
            section = 0;
            num = 0;
            any = true;
            continue;
        } else {
            return false;
        }
        if (num == 0) num = 1;
        section += num * unit;
        num = 0;
    }
    if (!any) return false;
    *out = total + section + num;
    return true;
}

/* 中文数字串 → ASCII 串；本来就是阿拉伯数字则原样返回。 */
QString CnNumAscii(const QString& s) {
    bool ok = false;
    const int ascii = s.toInt(&ok);
    if (ok) return QString::number(ascii);
    int v = 0;
    return CnNumToInt(s, &v) ? QString::number(v) : s;
}

QString JsonStr(const QString& s) {
    QJsonArray a;
    a.append(s);
    const QString dumped = QString::fromUtf8(QJsonDocument(a).toJson(QJsonDocument::Compact));
    return dumped.mid(1, dumped.size() - 2);
}

QString StageModeName(int windowMode) {
    switch (windowMode) {
    case 1: return QStringLiteral("正则");
    case 2: return QStringLiteral("SQL");
    case 3: return QStringLiteral("Lua");
    default: return QStringLiteral("通配符");
    }
}

/* 自定义模式类型串 → 多重搜索阶段名（参照 XjsCmStageMode；lua-exec 不进链） */
QString CustomStageMode(const QString& type) {
    if (type == QStringLiteral("regex")) return QStringLiteral("正则");
    if (type == QStringLiteral("sql")) return QStringLiteral("SQL");
    if (type == QStringLiteral("lua")) return QStringLiteral("Lua");
    return QStringLiteral("通配符");
}

const CustomMode* CustomModeById(const QString& id) {
    if (id.isEmpty()) return nullptr;
    for (const CustomMode& m : App::Get().customModes)
        if (m.id == id) return &m;
    return nullptr;
}

/* 输入 `@模式名` → 模式（作用范围过滤；同名多条取第一条，参照 WordAsTag） */
const CustomMode* CustomModeByName(const QString& name, const QString& winName) {
    const QString key = name.trimmed();
    if (key.isEmpty()) return nullptr;
    for (const CustomMode& m : App::Get().customModes) {
        if (!CustomModeApplies(m, winName)) continue;
        if (m.name.compare(key, Qt::CaseInsensitive) == 0) return &m;
    }
    return nullptr;
}

/* 分组值的收尾参数：排序 / 取前 N 组 / 份数阈值。
   参照 XjsNlGroupSql 与 XjsAiGroupSortOf / XjsAiGroupLimitOf / XjsAiGroupThrOf：
   组行没有“大小”这一格，能排的只有份数、总大小、平均大小、最近时间、组键本身。 */
enum GroupSortTarget { GS_COUNT = 0, GS_SUM, GS_AVG, GS_MTIME, GS_KEY, GS_NAMELEN };

static bool GroupSortOf(const QString& raw, int* target, bool* asc) {
    static const char* const kAsc[] = {
        "升序", "正序", "从小到大", "从旧到新", "从少到多",
        "从低到高", "由低到高", "由少到多", "升"
    };
    static const char* const kDesc[] = {
        "降序", "倒序", "逆序", "从大到小", "从新到旧",
        "从多到少", "由多到少", "从高到低", "由高到低", "降"
    };
    static const struct { const char* word; int target; } kSorts[] = {
        {"按平均大小", GS_AVG}, {"按均值", GS_AVG}, {"按平均", GS_AVG},
        {"按总大小", GS_SUM}, {"按大小", GS_SUM}, {"按体积", GS_SUM}, {"按占用", GS_SUM},
        {"按份数", GS_COUNT}, {"按数量", GS_COUNT}, {"按个数", GS_COUNT}, {"按组数", GS_COUNT},
        {"按修改时间", GS_MTIME}, {"按时间", GS_MTIME}, {"按日期", GS_MTIME},
        {"按名称", GS_KEY}, {"按名字", GS_KEY}, {"按组名", GS_KEY},
        {"按文件名长度", GS_NAMELEN}, {"按名称长度", GS_NAMELEN}, {"按名字长度", GS_NAMELEN},
        {"按扩展名", GS_KEY}, {"按后缀", GS_KEY}, {"按格式", GS_KEY},
    };
    const QString seg = raw.trimmed();
    for (const char* w : kAsc) {
        if (seg.compare(QString::fromUtf8(w), Qt::CaseInsensitive) == 0) {
            *target = GS_COUNT;
            *asc = true;
            return true;
        }
    }
    for (const char* w : kDesc) {
        if (seg.compare(QString::fromUtf8(w), Qt::CaseInsensitive) == 0) {
            *target = GS_COUNT;
            *asc = false;
            return true;
        }
    }
    for (const auto& s : kSorts) {
        const QString word = QString::fromUtf8(s.word);
        if (!seg.startsWith(word, Qt::CaseInsensitive)) continue;
        QString rest = seg.mid(word.size()).trimmed();
        if (rest.startsWith(QChar(0x7684))) rest = rest.mid(1).trimmed();   /* 的 */
        if (rest.isEmpty()) {
            *target = s.target;
            *asc = (s.target == GS_KEY);
            return true;
        }
        for (const char* w : kAsc) {
            if (rest.compare(QString::fromUtf8(w), Qt::CaseInsensitive) == 0) {
                *target = s.target;
                *asc = true;
                return true;
            }
        }
        for (const char* w : kDesc) {
            if (rest.compare(QString::fromUtf8(w), Qt::CaseInsensitive) == 0) {
                *target = s.target;
                *asc = false;
                return true;
            }
        }
        return false;   /* `按大小取前5` 这类挂别的话 = 读不懂，不猜 */
    }
    return false;
}

static bool GroupLimitOf(const QString& raw, int* limit) {
    static const QRegularExpression re(
        QStringLiteral("^(?:只要|只取|只需|取|拿|给|排|最大的|最多的|最小的|最少的)?\\s*"
                       "(?:前|头|最)\\s*([0-9零〇一二两三四五六七八九十百千万]+)\\s*"
                       "(?:组|个|名|条|行|位)?$"));
    const QRegularExpressionMatch m = re.match(raw.trimmed());
    if (!m.hasMatch()) return false;
    bool ok = false;
    const int n = CnNumAscii(m.captured(1)).toInt(&ok);
    if (!ok || n <= 0) return false;
    *limit = n;
    return true;
}

static bool GroupThrOf(const QString& raw, QString* op, QString* num) {
    static const QRegularExpression one(QStringLiteral("^(?:唯一|只有一份|孤本|独一份)$"));
    static const QRegularExpression pre(QStringLiteral(
        "^(至少|不少于|不低于|超过|多于|大于|高于|不足|不到|少于|低于|只有|仅有|正好|恰好|等于)\\s*"
        "([0-9零〇一二两三四五六七八九十百千万]+)\\s*(份|个|次|遍|回)(?:的)?$"));
    static const QRegularExpression suf(QStringLiteral(
        "^([0-9零〇一二两三四五六七八九十百千万]+)\\s*(份|个|次|遍|回)\\s*"
        "(以上|及以上|之上|以内|以下|之内)$"));
    static const QRegularExpression bare(QStringLiteral(
        "^([0-9零〇一二两三四五六七八九十百千万]+)\\s*份(?:的)?$"));
    static const struct { const char* word; const char* op; } kPre[] = {
        {"至少", ">="}, {"不少于", ">="}, {"不低于", ">="},
        {"超过", ">"}, {"多于", ">"}, {"大于", ">"}, {"高于", ">"},
        {"不足", "<"}, {"不到", "<"}, {"少于", "<"}, {"低于", "<"},
        {"只有", "="}, {"仅有", "="}, {"正好", "="}, {"恰好", "="}, {"等于", "="},
    };
    static const struct { const char* word; const char* op; } kSuf[] = {
        {"以上", ">"}, {"及以上", ">="}, {"之上", ">"},
        {"以内", "<="}, {"以下", "<="}, {"之内", "<="},
    };
    const QString seg = raw.trimmed();
    if (one.match(seg).hasMatch()) {
        *op = QStringLiteral("=");
        *num = QStringLiteral("1");
        return true;
    }
    QRegularExpressionMatch m = pre.match(seg);
    if (m.hasMatch()) {
        const QString word = m.captured(1);
        for (const auto& p : kPre) {
            if (word == QString::fromUtf8(p.word)) {
                *op = QString::fromUtf8(p.op);
                *num = CnNumAscii(m.captured(2));
                return true;
            }
        }
        return false;
    }
    m = suf.match(seg);
    if (m.hasMatch()) {
        const QString word = m.captured(3);
        for (const auto& p : kSuf) {
            if (word == QString::fromUtf8(p.word)) {
                *op = QString::fromUtf8(p.op);
                *num = CnNumAscii(m.captured(1));
                return true;
            }
        }
        return false;
    }
    m = bare.match(seg);
    if (m.hasMatch()) {
        *op = QStringLiteral("=");
        *num = CnNumAscii(m.captured(1));
        return true;
    }
    return false;
}

/* 分组档：值 = 维度[=单位][,排序][,前N组][,份数阈值] → 一条 GROUP BY SQL。
   逗号段按参照 XjsNlGroupSql 的同一套说法解析；读不懂的段整颗红字，不猜。
   SQL 必须是链尾最后一段：引擎多重搜索的最终结果取最后阶段的输出，聚合才不会被成员行覆盖。 */
bool GroupSql(const QString& raw, QString* sql) {
    if (!sql) return false;
    const QString spec = raw.trimmed();
    if (spec.isEmpty()) return false;

    const QStringList parts = spec.split(QRegularExpression(QStringLiteral("[,，]")), Qt::SkipEmptyParts);
    if (parts.isEmpty()) return false;

    QString head = parts.first().trimmed();
    QString unit;
    const int eq = head.indexOf(QLatin1Char('='));
    if (eq >= 0) { unit = head.mid(eq + 1).trimmed(); head = head.left(eq).trimmed(); }
    if (head.isEmpty()) return false;

    QString cols, key, order, having;
    bool dateDim = false;
    bool minFile = false, maxFile = false, minSize = false, maxSize = false;
    bool latestFile = false;
    bool maxNameLen = false, minNameLen = false;
    QString dateCol;
    const QString low = head.toLower();

    if (low == QStringLiteral("时间") || low == QStringLiteral("修改日期") ||
        low == QStringLiteral("修改时间") || low == QStringLiteral("日期") ||
        low == QStringLiteral("创建时间") || low == QStringLiteral("创建日期") ||
        low == QStringLiteral("访问时间") || low == QStringLiteral("访问日期")) {
        dateDim = true;
        if (low.startsWith(QStringLiteral("创建"))) dateCol = QStringLiteral("CreateTime");
        else if (low.startsWith(QStringLiteral("访问"))) dateCol = QStringLiteral("AccessTime");
        else dateCol = QStringLiteral("ModTime");

        QString u = QStringLiteral("day");
        if (!unit.isEmpty()) {
            if (unit == QStringLiteral("年") || unit == QStringLiteral("年份") || unit == QStringLiteral("年度")) u = QStringLiteral("year");
            else if (unit == QStringLiteral("月") || unit == QStringLiteral("月份")) u = QStringLiteral("month");
            else if (unit == QStringLiteral("周几") || unit == QStringLiteral("星期几") || unit == QStringLiteral("礼拜几")) u = QStringLiteral("weekday");
            else if (unit == QStringLiteral("周") || unit == QStringLiteral("星期")) u = QStringLiteral("week");
            else if (unit == QStringLiteral("日") || unit == QStringLiteral("天") || unit == QStringLiteral("天数")) u = QStringLiteral("day");
            else if (unit == QStringLiteral("小时")) u = QStringLiteral("hour");
            else if (unit == QStringLiteral("季度") || unit == QStringLiteral("季")) u = QStringLiteral("quarter");
            else if (unit == QStringLiteral("半年") || unit == QStringLiteral("半年度")) u = QStringLiteral("half");
            else return false;
        }
        key = QStringLiteral("DATE_TRUNC('%1', %2)").arg(u, dateCol);
        cols = key + QStringLiteral(", COUNT(*), SUM(Size), MIN(") + dateCol + QLatin1Char(')');
    } else if (!unit.isEmpty()) {
        return false;   /* 单位只对日期维有意义，`扩展名=月` 是写错不是忽略 */
    } else if (low == QStringLiteral("大小区间")) {
        static const char* const kCase =
            "CASE WHEN Size < '1K' THEN '<1K' WHEN Size < '1M' THEN '1K-1M' WHEN Size < '100M' THEN '1M-100M' "
            "WHEN Size < '1G' THEN '100M-1G' ELSE '>1G' END";
        cols = QString::fromUtf8(kCase) + QStringLiteral(", COUNT(*), SUM(Size)");
        key = QString::fromUtf8(kCase);
        order = QStringLiteral("MIN(Size) ASC");
    } else {
        struct Dim { const char* word; const char* cols; const char* key; const char* order; const char* having; };
        static const Dim dims[] = {
            {"重复", "MD5(FileContent), COUNT(*)", "MD5(FileContent)", "COUNT(*) DESC", "COUNT(*) > 1"},
            {"内容", "MD5(FileContent), COUNT(*)", "MD5(FileContent)", "COUNT(*) DESC", nullptr},
            {"重名", "FName, COUNT(*), SUM(Size)", "FName", "COUNT(*) DESC", "COUNT(*) > 1"},
            {"同大小", "Size, COUNT(*), SUM(Size)", "Size", "COUNT(*) DESC", "COUNT(*) > 1"},
            {"扩展名", "Ext, COUNT(*), SUM(Size)", "Ext", "COUNT(*) DESC", nullptr},
            {"后缀", "Ext, COUNT(*), SUM(Size)", "Ext", "COUNT(*) DESC", nullptr},
            {"类型", "FileType, COUNT(*), SUM(Size)", "FileType", "COUNT(*) DESC", nullptr},
            {"文件名", "FName, COUNT(*), SUM(Size)", "FName", "COUNT(*) DESC", nullptr},
            {"名称", "FName, COUNT(*), SUM(Size)", "FName", "COUNT(*) DESC", nullptr},
            {"大小", "Size, COUNT(*)", "Size", "COUNT(*) DESC", nullptr},
            {"评分", "Score, COUNT(*)", "Score", "Score DESC", nullptr},
            {"别名", "Alias, COUNT(*), SUM(Size)", "Alias", "COUNT(*) DESC", nullptr},
            {"父文件夹", "ParentName, COUNT(*), SUM(Size)", "ParentName", "SUM(Size) DESC", nullptr},
            {"文件夹", "ParentName, COUNT(*), SUM(Size)", "ParentName", "SUM(Size) DESC", nullptr},
            {"路径", "ParentPath, COUNT(*), SUM(Size)", "ParentPath", "SUM(Size) DESC", nullptr},
            {"盘符", "RootDir, COUNT(*), SUM(Size)", "RootDir", "SUM(Size) DESC", nullptr},
            {"首字母", "UPPER(SUBSTRING(FName,1,1)), COUNT(*)", "UPPER(SUBSTRING(FName,1,1))",
             "UPPER(SUBSTRING(FName,1,1)) ASC", nullptr},
        };
        const Dim* hit = nullptr;
        for (const Dim& d : dims) {
            if (low == QString::fromUtf8(d.word)) { hit = &d; break; }
        }
        if (!hit) return false;
        cols = QString::fromUtf8(hit->cols);
        key = QString::fromUtf8(hit->key);
        order = QString::fromUtf8(hit->order);
        if (hit->having) having = QString::fromUtf8(hit->having);
    }

    int sortTarget = -1;
    bool sortAsc = false;
    bool sortSeen = false;
    int limit = 0;
    QString thrOp, thrNum;
    for (int i = 1; i < parts.size(); ++i) {
        const QString seg = parts[i].trimmed();
        if (seg.isEmpty()) continue;
        /* 组行的“每组最小/最大文件（大小）”是投影参数，不是排序/阈值。
           最长词先判，避免 `最小文件大小` 被 `最小文件` 截走。 */
        if (seg == QStringLiteral("最小文件大小") || seg == QStringLiteral("最小大小")) { minSize = true; continue; }
        if (seg == QStringLiteral("最大文件大小") || seg == QStringLiteral("最大大小")) { maxSize = true; continue; }
        if (seg == QStringLiteral("最小文件")) { minFile = true; continue; }
        if (seg == QStringLiteral("最大文件")) { maxFile = true; continue; }
        /* b178：`最新文件` 只切排序，不新增投影。 */
        if (seg == QStringLiteral("最新文件")) { latestFile = true; continue; }
        /* b180：组内文件名长度极值；投影两列，长度列与文件名列都交给统计列。 */
        if (seg == QStringLiteral("最长文件名") || seg == QStringLiteral("文件名最长")) { maxNameLen = true; continue; }
        if (seg == QStringLiteral("最短文件名") || seg == QStringLiteral("文件名最短")) { minNameLen = true; continue; }
        int st = -1;
        bool sa = false;
        if (GroupSortOf(seg, &st, &sa)) {
            if (sortSeen) return false;   /* 两段排序 = 冲突，不按最后一句静默裁决 */
            sortSeen = true;
            sortTarget = st;
            sortAsc = sa;
            continue;
        }
        int lim = 0;
        if (GroupLimitOf(seg, &lim)) { limit = lim; continue; }
        QString op, num;
        if (GroupThrOf(seg, &op, &num)) { thrOp = op; thrNum = num; continue; }
        return false;
    }

    if (!dateDim && !cols.contains(QStringLiteral("MAX(ModTime)")))
        cols += QStringLiteral(", MAX(ModTime)");
    /* 父文件夹组行没有上限时引擎回 0 行（b164 实测：`按文件夹分组` 0、`前10组` 10）。
       与裸聚合统一截 1000 组同口径，补一个默认组数，避免「每个文件夹的最小文件」这类
       合法问法被无界父文件夹分组吞成 0。 */
    if (limit <= 0 && (low == QStringLiteral("父文件夹") || low == QStringLiteral("文件夹") ||
                       low == QStringLiteral("大小") || low == QStringLiteral("文件名") ||
                       low == QStringLiteral("名称")))
        limit = 1000;
    /* 组行统计列要显示的“每组最小/最大文件”和“最小/最大文件大小”。
       全部带 ASCII 别名，宿主按字段名取，不依赖投影顺序。 */
    if (minFile) cols += QStringLiteral(", MIN(FName) AS minfile");
    if (maxFile) cols += QStringLiteral(", MAX(FName) AS maxfile");
    if (minSize) cols += QStringLiteral(", MIN(Size) AS minsize");
    if (maxSize) cols += QStringLiteral(", MAX(Size) AS maxsize");
    if (maxNameLen && minNameLen) return false;
    if (maxNameLen) {
        cols += QStringLiteral(", MAXLEN(FName) AS maxnamelen, MAXLENFILE(FName) AS maxnamefile");
        if (!sortSeen) { sortSeen = true; sortTarget = GS_NAMELEN; sortAsc = false; }
    }
    if (minNameLen) {
        cols += QStringLiteral(", MINLEN(FName) AS minnamelen, MINLENFILE(FName) AS minnamefile");
        if (!sortSeen) { sortSeen = true; sortTarget = GS_NAMELEN; sortAsc = true; }
    }
    /* `最新文件` 只切排序；非日期维的 MAX(ModTime) 已在上面补过，日期维按组键倒序。
       日期维的组行统计列仍要显示最新修改，因此这里补投影（不新增排序语义）。 */
    if (latestFile) {
        if (sortSeen) return false;
        if (dateDim && !cols.contains(QStringLiteral("MAX(ModTime)")))
            cols += QStringLiteral(", MAX(ModTime)");
        if (!dateDim) {
            sortSeen = true;
            sortTarget = GS_MTIME;
            sortAsc = false;
        }
    }

    if (sortSeen) {
        QString expr;
        switch (sortTarget) {
        case GS_COUNT: expr = QStringLiteral("COUNT(*)"); break;
        case GS_SUM:
            if (!cols.contains(QStringLiteral("SUM(Size)"))) cols += QStringLiteral(", SUM(Size)");
            expr = QStringLiteral("SUM(Size)");
            break;
        case GS_AVG:
            if (!cols.contains(QStringLiteral("AVG(Size)"))) cols += QStringLiteral(", AVG(Size)");
            expr = QStringLiteral("AVG(Size)");
            break;
        case GS_MTIME: {
            const QString col = dateDim ? dateCol : QStringLiteral("ModTime");
            const QString maxCol = QStringLiteral("MAX(%1)").arg(col);
            if (!cols.contains(maxCol)) cols += QStringLiteral(", ") + maxCol;
            expr = maxCol;
            break;
        }
        case GS_NAMELEN:
            expr = minNameLen ? QStringLiteral("MINLEN(FName)") : QStringLiteral("MAXLEN(FName)");
            break;
        default:
            /* 大小区间维的组键是 CASE 表达式：引擎能 GROUP BY，但 ORDER BY 同一串
               CASE 会整段回 0 行（2026-12-07 macOS 实测）。档位按 MIN(Size) 排就是
               用户要的“从小到大”/反向，语义不变。 */
            expr = (low == QStringLiteral("大小区间")) ? QStringLiteral("MIN(Size)") : key;
            break;
        }
        order = expr + (sortAsc ? QStringLiteral(" ASC") : QStringLiteral(" DESC"));
    } else if (dateDim) {
        order = key + QStringLiteral(" DESC");
    }

    if (!thrOp.isEmpty())
        having = QStringLiteral("COUNT(*) %1 %2").arg(thrOp, thrNum);

    QString out = QStringLiteral("SELECT %1 FROM alltable GROUP BY %2").arg(cols, key);
    if (!having.isEmpty()) out += QStringLiteral(" HAVING ") + having;
    out += QStringLiteral(" ORDER BY ") + order;
    if (limit > 0) out += QStringLiteral(" LIMIT %1").arg(limit);
    *sql = out;
    return true;
}

/* 大小: `>10M` / `10兆` / `100KB` / `1.5G` → SQL `Size > 字节` */
bool SizeSql(const QString& raw, QString* sql) {
    static const QRegularExpression re(
        QStringLiteral("^(>=|≤|<=|>=|≥|>|<|大于|超过|至少|小于|不到)?\\s*"
                       "(\\d+(?:\\.\\d+)?)\\s*(kb|k|mb|m|兆|gb|g|吉|字节|b)?$"),
        QRegularExpression::CaseInsensitiveOption);
    const QString s = raw.trimmed();
    const QRegularExpressionMatch m = re.match(s);
    if (!m.hasMatch()) return false;
    const QString op = m.captured(1);
    const double n = m.captured(2).toDouble();
    const QString unit = m.captured(3).toLower();
    double mul = 1;
    if (unit == QStringLiteral("kb") || unit == QStringLiteral("k")) mul = 1024.0;
    else if (unit == QStringLiteral("mb") || unit == QStringLiteral("m") || unit == QStringLiteral("兆")) mul = 1024.0 * 1024;
    else if (unit == QStringLiteral("gb") || unit == QStringLiteral("g") || unit == QStringLiteral("吉")) mul = 1024.0 * 1024 * 1024;
    const qlonglong bytes = qlonglong(n * mul + 0.5);
    QString cmp = QStringLiteral(">=");   /* 裸数值 = 以上（现有版口径） */
    if (op == QStringLiteral(">") || op == QStringLiteral("大于") || op == QStringLiteral("超过")) cmp = QStringLiteral(">");
    else if (op == QStringLiteral("<") || op == QStringLiteral("小于") || op == QStringLiteral("不到")) cmp = QStringLiteral("<");
    else if (op == QStringLiteral("<=") || op == QStringLiteral("≤")) cmp = QStringLiteral("<=");
    else if (op == QStringLiteral("至少")) cmp = QStringLiteral(">=");
    *sql = QStringLiteral("SELECT * FROM alltable WHERE Size %1 %2").arg(cmp).arg(bytes);
    return true;
}

/* 目录计数: `子文件数大于100` / `子树目录数=0` → 现算列比较（文件行恒 0，必须带 IsDir=1） */
bool DocCountSql(const QString& raw, QString* sql) {
    static const QRegularExpression re(
        QStringLiteral("^(子树文件夹数|子树目录数|子树文件数|子树条目数|递归文件夹数|递归目录数|递归文件数|"
                       "直接子文件夹数|直接子目录数|直接子文件数|直接文件数|子文件夹数|子目录数|子文件数|"
                       "文件数|文件夹数|目录数|总条目数)(?:量|数)?\\s*(大于等于|小于等于|大于|超过|至少|"
                       "小于|不到|>=|<=|>|<|=)?\\s*(\\d+)$"));
    const QRegularExpressionMatch m = re.match(raw.trimmed());
    if (!m.hasMatch()) return false;
    const QString head = m.captured(1);
    QString col;
    if (head.contains(QStringLiteral("子树")) || head.contains(QStringLiteral("递归"))) {
        col = head.contains(QStringLiteral("文件")) ? QStringLiteral("TreeFileCount")
                                                    : QStringLiteral("TreeDirCount");
        if (head.contains(QStringLiteral("条目"))) col = QStringLiteral("TreeItemCount");
    } else if (head.contains(QStringLiteral("文件夹")) || head.contains(QStringLiteral("目录"))) {
        col = QStringLiteral("ChildDirCount");
    } else if (head.contains(QStringLiteral("文件"))) {
        col = QStringLiteral("ChildFileCount");
    }
    if (col.isEmpty()) return false;
    const QString opRaw = m.captured(2);
    QString op = QStringLiteral(">=");   /* 裸数字 = 至少（与大小同口径） */
    if (opRaw == QStringLiteral(">") || opRaw == QStringLiteral("大于") || opRaw == QStringLiteral("超过"))
        op = QStringLiteral(">");
    else if (opRaw == QStringLiteral("<") || opRaw == QStringLiteral("小于") || opRaw == QStringLiteral("不到"))
        op = QStringLiteral("<");
    else if (opRaw == QStringLiteral("<=") || opRaw == QStringLiteral("小于等于")) op = QStringLiteral("<=");
    else if (opRaw == QStringLiteral("大于等于")) op = QStringLiteral(">=");
    else if (opRaw == QStringLiteral("=")) op = QStringLiteral("=");
    *sql = QStringLiteral("SELECT * FROM alltable WHERE %1 %2 %3 AND IsDir = 1")
               .arg(col, op, m.captured(3));
    return true;
}

QString tmSql(const QDate& d) {
    return d.toString(QStringLiteral("yyyy-MM-dd")) + QStringLiteral(" 00:00:00");
}

/* 时间: 今天/昨天/前天/本周/上周/本月/上月/今年/去年/最近N天/近N天/日期 */
bool TimeSql(const QString& raw, const QString& col, QString* sql) {
    const QString s = raw.trimmed();
    const QDate today = QDate::currentDate();
    QDate lo, hi;
    bool hasLo = false, hasHi = false;
    if (s == QStringLiteral("今天")) { lo = today; hi = today.addDays(1); hasLo = hasHi = true; }
    else if (s == QStringLiteral("昨天")) { lo = today.addDays(-1); hi = today; hasLo = hasHi = true; }
    else if (s == QStringLiteral("前天")) { lo = today.addDays(-2); hi = today.addDays(-1); hasLo = hasHi = true; }
    else if (s == QStringLiteral("本周")) {
        lo = today.addDays(1 - today.dayOfWeek());
        hi = lo.addDays(7);
        hasLo = hasHi = true;
    } else if (s == QStringLiteral("上周")) {
        lo = today.addDays(1 - today.dayOfWeek()).addDays(-7);
        hi = lo.addDays(7);
        hasLo = hasHi = true;
    } else if (s == QStringLiteral("本月")) {
        lo = QDate(today.year(), today.month(), 1);
        hi = lo.addMonths(1);
        hasLo = hasHi = true;
    } else if (s == QStringLiteral("上月")) {
        lo = QDate(today.year(), today.month(), 1).addMonths(-1);
        hi = lo.addMonths(1);
        hasLo = hasHi = true;
    } else if (s == QStringLiteral("今年")) {
        lo = QDate(today.year(), 1, 1); hi = lo.addYears(1); hasLo = hasHi = true;
    } else if (s == QStringLiteral("去年")) {
        lo = QDate(today.year() - 1, 1, 1); hi = lo.addYears(1); hasLo = hasHi = true;
    } else {
        static const QRegularExpression recent(
            QStringLiteral("^(?:最近|近|过去)\\s*(\\d+|[零〇一二两三四五六七八九十百千]+)\\s*"
                           "(天|日|周|星期|个月|月|年)(?:内|以内)?$"));
        const QRegularExpressionMatch rm = recent.match(s);
        if (rm.hasMatch()) {
            const int n = CnNumAscii(rm.captured(1)).toInt();
            const QString unit = rm.captured(2);
            if (unit == QStringLiteral("天") || unit == QStringLiteral("日")) {
                const int days = qBound(1, n, 3650);
                lo = today.addDays(-(days - 1)); hi = today.addDays(1);
            } else if (unit == QStringLiteral("周") || unit == QStringLiteral("星期")) {
                const int weeks = qBound(1, n, 520);
                lo = today.addDays(-(weeks * 7 - 1)); hi = today.addDays(1);
            } else if (unit == QStringLiteral("月") || unit == QStringLiteral("个月")) {
                const int months = qBound(1, n, 120);
                lo = QDate(today.year(), today.month(), 1).addMonths(-(months - 1));
                hi = today.addDays(1);
            } else {
                const int years = qBound(1, n, 20);
                /* 最近 N 年 = 含今年在内往前 N 个自然年 */
                lo = QDate(today.year(), 1, 1).addYears(-(years - 1));
                hi = today.addDays(1);
            }
            hasLo = hasHi = true;
        } else {
            static const QRegularExpression dateOp(
                QStringLiteral("^(>=|<=|>|<)?\\s*(\\d{4}-\\d{1,2}-\\d{1,2})$"));
            const QRegularExpressionMatch dm = dateOp.match(s);
            if (!dm.hasMatch()) return false;
            const QDate d = QDate::fromString(dm.captured(2), QStringLiteral("yyyy-M-d"));
            if (!d.isValid()) return false;
            const QString op = dm.captured(1);
            if (op == QStringLiteral(">")) { lo = d.addDays(1); hasLo = true; }
            else if (op == QStringLiteral("<")) { hi = d; hasHi = true; }
            else if (op == QStringLiteral(">=") || op.isEmpty()) { lo = d; hasLo = true; }
            else { hi = d.addDays(1); hasHi = true; }
        }
    }
    QString cond;
    if (hasLo) cond = col + QStringLiteral(" >= '") + tmSql(lo) + QLatin1Char('\'');
    if (hasHi) {
        if (!cond.isEmpty()) cond += QStringLiteral(" AND ");
        cond += col + QStringLiteral(" < '") + tmSql(hi) + QLatin1Char('\'');
    }
    if (cond.isEmpty()) return false;
    *sql = QStringLiteral("SELECT * FROM alltable WHERE ") + cond;
    return true;
}

QString SortColumn(const QString& field) {
    if (field == QStringLiteral("文件名") || field == QStringLiteral("名称")) return QStringLiteral("FName");
    if (field == QStringLiteral("文件夹") || field == QStringLiteral("路径")) return QStringLiteral("ParentPath");
    if (field == QStringLiteral("文件大小") || field == QStringLiteral("大小")) return QStringLiteral("Size");
    if (field == QStringLiteral("修改时间") || field == QStringLiteral("时间")) return QStringLiteral("ModTime");
    if (field == QStringLiteral("创建时间")) return QStringLiteral("CreateTime");
    if (field == QStringLiteral("访问时间")) return QStringLiteral("AccessTime");
    if (field == QStringLiteral("文件类型") || field == QStringLiteral("类型")) return QStringLiteral("FileType");
    if (field == QStringLiteral("文件评分") || field == QStringLiteral("评分")) return QStringLiteral("Score");
    return field;
}

QStringList SplitValues(const QString& v) {
    QStringList out;
    for (const QString& p : v.split(QRegularExpression(QStringLiteral("[、,;|\\s]+")),
                                     Qt::SkipEmptyParts))
        out << p.trimmed();
    return out;
}

/* 分类名 → 后缀清单（Filter.json 的“后缀”列；索引库 FileType 可能未落值，
   分类筛选按后缀走最稳，且与现有版筛选器同一份口径）。 */
QStringList TypeExtsOf(const QString& name) {
    if (name == QStringLiteral("快捷方式")) {
#if defined(Q_OS_WIN)
        return {QStringLiteral("LNK")};
#elif defined(Q_OS_MACOS)
        return {QStringLiteral("WEBLOC")};
#else
        return {QStringLiteral("DESKTOP")};
#endif
    }
    if (name == QStringLiteral("程序")) {
#if defined(Q_OS_WIN)
        return {QStringLiteral("EXE"), QStringLiteral("BAT"), QStringLiteral("MSI")};
#elif defined(Q_OS_MACOS)
        return {QStringLiteral("APP"), QStringLiteral("DMG"), QStringLiteral("PKG"),
                QStringLiteral("COMMAND"), QStringLiteral("SH"), QStringLiteral("BIN")};
#else
        return {QStringLiteral("ELF"), QStringLiteral("SH"), QStringLiteral("APPIMAGE"),
                QStringLiteral("DEB"), QStringLiteral("RPM"), QStringLiteral("BIN"),
                QStringLiteral("RUN")};
#endif
    }
    if (name == QStringLiteral("音频"))
        return {QStringLiteral("AAC"), QStringLiteral("APE"), QStringLiteral("CDA"), QStringLiteral("CUE"),
                QStringLiteral("FLAC"), QStringLiteral("M4A"), QStringLiteral("MP3"), QStringLiteral("NCM"),
                QStringLiteral("OGG"), QStringLiteral("WAV"), QStringLiteral("WMA")};
    if (name == QStringLiteral("视频"))
        return {QStringLiteral("AVI"), QStringLiteral("MP4"), QStringLiteral("MOV"), QStringLiteral("WMV"),
                QStringLiteral("FLV"), QStringLiteral("MKV"), QStringLiteral("RMVB"), QStringLiteral("3GP"),
                QStringLiteral("ASF"), QStringLiteral("M4V"), QStringLiteral("VOB"), QStringLiteral("M2TS"),
                QStringLiteral("WEBM"), QStringLiteral("F4V"), QStringLiteral("M4P"),
                QStringLiteral("MPEG"), QStringLiteral("MPG"), QStringLiteral("DIVX"), QStringLiteral("XVID"),
                QStringLiteral("M2T"), QStringLiteral("M2V"), QStringLiteral("MTS"), QStringLiteral("MPV"),
                QStringLiteral("OGV"), QStringLiteral("RM"), QStringLiteral("QT"), QStringLiteral("H3D"),
                QStringLiteral("NSV")};
    if (name == QStringLiteral("图片"))
        return {QStringLiteral("BMP"), QStringLiteral("GIF"), QStringLiteral("JPG"), QStringLiteral("JPEG"),
                QStringLiteral("PNG"), QStringLiteral("ICO"), QStringLiteral("TIFF"), QStringLiteral("PSD"),
                QStringLiteral("SVG"), QStringLiteral("WEBP"), QStringLiteral("PCX"), QStringLiteral("TGA"),
                QStringLiteral("EXIF"), QStringLiteral("FPX"), QStringLiteral("CDR"), QStringLiteral("PCD"),
                QStringLiteral("DXF"), QStringLiteral("UFO"), QStringLiteral("EPS"), QStringLiteral("AI"),
                QStringLiteral("HDRI"), QStringLiteral("RAW"), QStringLiteral("WMF"), QStringLiteral("FLIC"),
                QStringLiteral("EMF")};
    if (name == QStringLiteral("文档"))
        return {QStringLiteral("txt"), QStringLiteral("html"), QStringLiteral("cpp"), QStringLiteral("ini"),
                QStringLiteral("xml"), QStringLiteral("csc"), QStringLiteral("md"),
                QStringLiteral("markdown"), QStringLiteral("ts"), QStringLiteral("tsx")};
    if (name == QStringLiteral("办公"))
        return {QStringLiteral("doc"), QStringLiteral("csv"), QStringLiteral("pdf"), QStringLiteral("pptx"),
                QStringLiteral("ppt"), QStringLiteral("docx"), QStringLiteral("xlsx"), QStringLiteral("xls"),
                QStringLiteral("et"), QStringLiteral("ett"), QStringLiteral("xlt"), QStringLiteral("xlsm"),
                QStringLiteral("dbf"), QStringLiteral("prn")};
    if (name == QStringLiteral("压缩包")) {
        QStringList out = {QStringLiteral("RAR"), QStringLiteral("ZIP"), QStringLiteral("ZIPX"),
                QStringLiteral("7Z"), QStringLiteral("ISO"), QStringLiteral("IMG"),
                QStringLiteral("ISZ"), QStringLiteral("CAB"), QStringLiteral("ARJ"),
                QStringLiteral("ACE"), QStringLiteral("ALZ"), QStringLiteral("UUE"),
                QStringLiteral("TAR"), QStringLiteral("GZ"), QStringLiteral("GZIP"),
                QStringLiteral("TGZ"), QStringLiteral("TPZ"), QStringLiteral("BZIP2"),
                QStringLiteral("BZ2"), QStringLiteral("TBZ"), QStringLiteral("XPI"),
                QStringLiteral("WIM"), QStringLiteral("SWM"), QStringLiteral("XAR"),
                QStringLiteral("DEB"), QStringLiteral("DMG"), QStringLiteral("HFS"),
                QStringLiteral("CPIO"), QStringLiteral("LZMA"), QStringLiteral("LZMA86"),
                QStringLiteral("SPLIT"), QStringLiteral("001")};
#if defined(Q_OS_MACOS)
        out.removeAll(QStringLiteral("DMG"));
#elif !defined(Q_OS_WIN)
        out.removeAll(QStringLiteral("DEB"));
#endif
        return out;
    }
    return {};
}

/* 扩展名档：把 `@扩展名:` 的值翻成真正的 SQL 条件。
 *
 * 不能把“视频/图片/文档”当扩展名原样塞进 `Ext IN (...)` —— 磁盘上没有叫
 * `视频` 的后缀。这里先按格式分组词表展开成真实后缀，再按参照实现的口径：
 *   正选后缀 -> `Ext = 'e'` 或 `Ext IN (...)`，并跟 `IsDir = 0`；
 *   排除后缀 -> `Ext != 'e'` / `Ext NOT IN (...)`，不跟 IsDir（目录本来没有后缀）；
 *   `文件` / `文件夹` / `目录` -> IsDir；
 *   正选和排除同一个后缀 -> 正选集减掉它；正选集被减空 = 读不懂。
 * 支持逗号/顿号/空格/和/或等列举分隔、前导 `.` / `*.`、复合 `tar.gz`、
 * `!视频` / `非图片` / `不含exe` 这类常见排除前缀。
 */
QString ExtTagSql(const QString& raw, bool* ok) {
    if (ok) *ok = true;
    const QStringList tokens = raw.split(QRegularExpression(
        QStringLiteral("[、,，;；|/\\s]+|或者|或是|还是|以及|和|与|及|或")), Qt::SkipEmptyParts);
    if (tokens.isEmpty()) return QString();

    static const QStringList kNegWords = {
        QStringLiteral("不想要"), QStringLiteral("不需要"), QStringLiteral("不包括"),
        QStringLiteral("不包含"), QStringLiteral("不是"), QStringLiteral("不要"),
        QStringLiteral("别要"), QStringLiteral("不含"), QStringLiteral("排除掉"),
        QStringLiteral("排除"), QStringLiteral("剔除"), QStringLiteral("去掉"),
        QStringLiteral("去除"), QStringLiteral("除了"), QStringLiteral("非"),
        QStringLiteral("!"), QStringLiteral("！")
    };
    static const QStringList kAllWords = {
        QStringLiteral("全部"), QStringLiteral("所有"), QStringLiteral("任意"),
        QStringLiteral("任何"), QStringLiteral("随便"), QStringLiteral("不限"),
        QStringLiteral("都要"), QStringLiteral("都行")
    };

    QStringList pos, neg;
    bool wantFiles = false, wantDirs = false, negFiles = false, negDirs = false;
    bool all = false;
    bool invalid = false;

    auto addExt = [&](const QString& token, bool negative) -> bool {
        QStringList group;
        if (ExtGroupExtensions(token, &group)) {
            for (const QString& e : group) {
                if (negative) neg << e; else pos << e;
            }
            return true;
        }
        QString t = token;
        /* `mp4文件` = 已知后缀 + 名词尾；组表里的 `视频文件` 已优先整词命中。 */
        if (t.endsWith(QStringLiteral("文件")) && t.size() > 2) {
            const QString pre = t.chopped(2);
            if (ExtGroupExtensions(pre, &group)) {
                for (const QString& e : group) {
                    if (negative) neg << e; else pos << e;
                }
                return true;
            }
            if (IsKnownExtensionToken(pre)) t = pre;
        }
        /* 中文格式词必须整词命中组表；未命中就不再把中文原样塞进 Ext。 */
        for (const QChar ch : t)
            if (ch.unicode() > 0x7F) return false;
        /* `tar.gz` / `pdf.doc`：扩展名列只存最后一段，按参照口径把各段都作为候选。 */
        if (t.contains(QLatin1Char('.'))) {
            QStringList parts;
            for (const QString& part : t.split(QLatin1Char('.'), Qt::SkipEmptyParts))
                parts << part;
            bool any = false;
            for (const QString& part : parts) {
                const QString n = NormalizeExtensionToken(part);
                if (n.isEmpty()) continue;
                any = true;
                if (negative) neg << n; else pos << n;
            }
            if (any) return true;
            return false;
        }
        const QString n = NormalizeExtensionToken(t);
        if (n.isEmpty() || (!IsKnownExtensionToken(n) && !IsExtGroupWord(n) && n.size() > 12))
            return false;
        if (negative) neg << n; else pos << n;
        return true;
    };

    for (QString token : tokens) {
        token = token.trimmed();
        if (token.isEmpty()) continue;
        QString lower = token.toLower();
        if (kAllWords.contains(lower)) { all = true; continue; }

        bool negative = false;
        for (const QString& w : kNegWords) {
            if (token.startsWith(w)) {
                token = token.mid(w.size()).trimmed();
                negative = true;
                break;
            }
        }
        if (token.isEmpty()) { invalid = true; break; }

        /* 纯类型词：文件 / 文件夹 / 目录（也接受 `文件|文件夹|目录` 被上面拆开后的每一项）。 */
        if (token == QStringLiteral("文件")) {
            if (negative) negFiles = true; else wantFiles = true;
            continue;
        }
        if (token == QStringLiteral("文件夹") || token == QStringLiteral("目录")) {
            if (negative) negDirs = true; else wantDirs = true;
            continue;
        }
        if (!addExt(token, negative)) { invalid = true; break; }
    }
    if (invalid) {
        if (ok) *ok = false;
        return QString();
    }
    if (all && pos.isEmpty() && neg.isEmpty() && !wantDirs && !wantFiles) {
        return QStringLiteral("SELECT * FROM alltable WHERE 1=1");
    }
    if (!all && pos.isEmpty() && neg.isEmpty() && !wantDirs && !wantFiles) {
        if (ok) *ok = false;
        return QString();
    }

    /* 正选集减排除集：`图片 不要 jpg` 是图片组去掉 jpg，不是“相交即空”。 */
    QStringList posEff;
    for (const QString& e : pos)
        if (!neg.contains(e) && !posEff.contains(e)) posEff << e;
    const bool hadPositive = !pos.isEmpty();
    if (hadPositive && posEff.isEmpty()) {
        if (ok) *ok = false;
        return QString();
    }

    /* 只写“不要文件” = 只剩目录；只写“不要文件夹” = 只剩文件。 */
    if (negFiles && !wantFiles && !wantDirs) wantDirs = true;
    if (negDirs && !wantDirs && !wantFiles) wantFiles = true;

    auto extIn = [](const QStringList& list, bool negative) -> QString {
        if (list.isEmpty()) return QString();
        QStringList quoted;
        for (const QString& e : list) quoted << SqlQuote(e);
        if (list.size() == 1)
            return QStringLiteral("Ext ") + (negative ? QStringLiteral("!= ") : QStringLiteral("= ")) +
                   quoted.first();
        return QStringLiteral("Ext ") + (negative ? QStringLiteral("NOT IN (") : QStringLiteral("IN (")) +
               quoted.join(QStringLiteral(", ")) + QLatin1Char(')');
    };

    QStringList extConds;
    if (!posEff.isEmpty()) {
        extConds << extIn(posEff, false) << QStringLiteral("IsDir = 0");
    }
    if (!neg.isEmpty()) extConds << extIn(neg, true);

    QStringList typeConds;
    if (wantFiles && wantDirs) {
        /* 两种都要 = 不额外限定类型 */
    } else if (wantDirs) {
        typeConds << QStringLiteral("IsDir = 1");
    } else if (wantFiles) {
        typeConds << QStringLiteral("IsDir = 0");
    }

    QString extCond = extConds.join(QStringLiteral(" AND "));
    QString typeCond = typeConds.join(QStringLiteral(" AND "));
    /* 扩展名 + 类型词 = 参照实现的显式并集（`视频或文件夹` / `图片、文件夹`）：
       两侧各自为自己的条件，不能按 AND 拼成“既是视频又是文件夹”。 */
    QString where;
    if (!extCond.isEmpty() && !typeCond.isEmpty()) {
        where = QStringLiteral("((") + extCond + QStringLiteral(") OR (") + typeCond +
                QStringLiteral("))");
    } else if (!extCond.isEmpty()) {
        where = extCond;
    } else if (!typeCond.isEmpty()) {
        where = typeCond;
    } else {
        where = QStringLiteral("1=1");
    }
    return QStringLiteral("SELECT * FROM alltable WHERE ") + where;
}


/* 各档别名（数据串，不进 i18n；显示名走 labelKey）
   与参照 XJS_DIM_ALIAS_* 对齐：@ 候选过滤与输入识别都吃这一份，缺一个别名就少一种照原版打出来的写法 */
const char* const kAliasAi[] = {"一句话", "自然语言", "人话", "ai", nullptr};
const char* const kAliasName[] = {"文件名", "名称", "名字", "file", "filename", "name", nullptr};
const char* const kAliasContent[] = {"文件内容", "内容", "正文", "content", nullptr};
const char* const kAliasCtime[] = {"创建时间", "建立时间", "创建日期", "ctime", "created", "creation", nullptr};
const char* const kAliasMtime[] = {"修改时间", "改动时间", "更新时间", "修改日期", "mtime", "modified", "时间", "date", nullptr};
const char* const kAliasAtime[] = {"访问时间", "读取时间", "访问日期", "使用时间", "atime", "accessed", "access", nullptr};
const char* const kAliasSize[] = {"大小", "体积", "容量", "文件大小", "size", "filesize", nullptr};
const char* const kAliasType[] = {"分类", "类型", "类别", "文件类型", "filetype", "type", "category", nullptr};
const char* const kAliasAttr[] = {"属性", "文件属性", "attr", "attribute", "attributes", nullptr};
const char* const kAliasScore[] = {"评分", "打分", "分数", "星级", "score", "rating", nullptr};
const char* const kAliasSort[] = {"排序", "排序方式", "按", "顺序", "sort", "order", "sortby", nullptr};
const char* const kAliasPath[] = {"路径", "所在", "绝对路径", "path", "location", nullptr};
const char* const kAliasExt[] = {"扩展名", "后缀", "后缀名", "文件格式", "格式", "ext", "extension", nullptr};
const char* const kAliasSql[] = {"SQL", "sql", "语句", "查询语句", "select", nullptr};
const char* const kAliasContain[] = {"包含", "里面有", "里有", "内有", "下面有", "子项", "contain", "contains", "has", nullptr};
const char* const kAliasStat[] = {"统计", "计数", "数量", "数一下", "stat", "count", nullptr};
const char* const kAliasGroup[] = {"分组", "归类", "group", nullptr};
const char* const kAliasDepth[] = {"层数", "深度", "层级", "目录深度", "depth", nullptr};
const char* const kAliasDocCount[] = {"目录计数", "子项计数", "目录规模", "doccount", nullptr};
const char* const kAliasChart[] = {"图表", "自绘", "chart", nullptr};

const TagDef kDefs[] = {
    {TD_AI, kAliasAi, "搜索框.维度一句话", "自然语言拆成条件", true, true},
    {TD_NAME, kAliasName, "搜索框.维度文件名", "名称含…", true, true},
    {TD_CONTENT, kAliasContent, "搜索框.维度文件内容", "正文含…", true, true},
    {TD_CTIME, kAliasCtime, "搜索框.维度创建时间", "今天 / 最近3天", true, true},
    {TD_MTIME, kAliasMtime, "搜索框.维度修改时间", "今天 / 最近3天", true, true},
    {TD_ATIME, kAliasAtime, "搜索框.维度访问时间", "今天 / 最近3天", true, true},
    {TD_SIZE, kAliasSize, "搜索框.维度大小", ">10M", false, true},
    {TD_TYPE, kAliasType, "搜索框.维度分类", "图片 / 视频", false, true},
    {TD_ATTR, kAliasAttr, "搜索框.维度属性", "隐藏 / 只读", false, true},
    {TD_SCORE, kAliasScore, "搜索框.维度评分", ">50", false, true},
    {TD_SORT, kAliasSort, "搜索框.维度排序", "大小 降序", true, true},
    {TD_PATH, kAliasPath, "搜索框.维度路径", "D:\\目录", true, true},
    {TD_EXT, kAliasExt, "搜索框.维度扩展名", "cpp、h", false, true},
    {TD_SQL, kAliasSql, "搜索框.维度SQL", "SELECT …", true, true},
    {TD_CONTAIN, kAliasContain, "搜索框.维度包含", "子项条件", true, true},
    {TD_STAT, kAliasStat, "搜索框.维度统计", "数数量", true, true},
    {TD_GROUP, kAliasGroup, "搜索框.维度分组", "扩展名 / 重复", false, true},
    {TD_DEPTH, kAliasDepth, "搜索框.维度层数", "第三层", false, true},
    {TD_DOCCOUNT, kAliasDocCount, "搜索框.维度目录计数", "子文件数>100", false, true},
    {TD_CHART, kAliasChart, "搜索框.维度图表", "脚本名", false, true},
};

} // namespace

void SetTagsPluginSource(TagsPluginSource* source) {
    g_tagsPluginSource = source;
}

TagModeSourceInfo TagResolveModeSource(const TagModeSource& src) {
    TagModeSourceInfo out;
    if (src.plugin) {
        if (!g_tagsPluginSource) return out;
        for (const PluginModeInfo& pm : g_tagsPluginSource->SearchModes()) {
            if (pm.pluginId != src.pluginId || pm.modeId != src.modeId) continue;
            out.ok = true;
            out.name = pm.name;
            out.type = pm.type;
            out.desc = pm.desc;
            out.tpl = pm.tpl;
            return out;
        }
        return out;
    }
    const CustomMode* cm = CustomModeById(src.customId);
    if (!cm) return out;
    out.ok = true;
    out.name = cm->name;
    out.type = cm->type;
    out.desc = cm->desc;
    out.tpl = cm->tpl;
    return out;
}

bool TagModeSourceApplies(const TagModeSource& src, const QString& winName) {
    TagModeSourceInfo info = TagResolveModeSource(src);
    if (!info.ok) return false;
    if (src.plugin) return true;
    const CustomMode* cm = CustomModeById(src.customId);
    return cm && CustomModeApplies(*cm, winName);
}

const TagDef* TagDefs() { return kDefs; }
int TagDefCount() { return int(sizeof(kDefs) / sizeof(kDefs[0])); }

const TagDef* TagDefOf(int dim) {
    for (const TagDef& d : kDefs)
        if (d.dim == dim) return &d;
    return nullptr;
}

const TagDef* TagDefByAlias(const QString& alias) {
    const QString a = alias.trimmed();
    for (const TagDef& d : kDefs) {
        for (const char* const* p = d.aliases; *p; ++p) {
            if (a.compare(QString::fromUtf8(*p), Qt::CaseInsensitive) == 0) return &d;
        }
    }
    return nullptr;
}

QString TagPlainHint(int dim) {
    /* 档 → 语言键的一张表（与参照 XJS_DIMS 的 plainKey 列一一对应：只有真有人话解析器的档才给）。
       文件名/内容/分类/属性/排序/扩展名/SQL 只认字面量或枚举词，**给不出就不给** ——
       让用户以为 `@分类:视频文件` 这种人话能听懂是更坏的体验。 */
    const char* key = nullptr;
    switch (dim) {
    case TD_AI:      key = "搜索框.人话.一句话"; break;
    case TD_CTIME:
    case TD_MTIME:
    case TD_ATIME:   key = "搜索框.人话.时间"; break;
    case TD_SIZE:    key = "搜索框.人话.大小"; break;
    case TD_SCORE:   key = "搜索框.人话.评分"; break;
    case TD_PATH:    key = "搜索框.人话.路径"; break;
    case TD_CONTAIN: key = "搜索框.人话.包含"; break;
    case TD_STAT:    key = "搜索框.人话.统计"; break;
    case TD_GROUP:   key = "搜索框.人话.分组"; break;
    case TD_DEPTH:   key = "搜索框.人话.层数"; break;
    case TD_DOCCOUNT: key = "搜索框.人话.目录计数"; break;
    default: return QString();
    }
    const QString t = Tr(QString::fromUtf8(key));
    /* 译文缺了这一条 = Tr 兜底回主键本身（屏幕上就是 `搜索框.人话.大小` 这种点分字）；
       那种情况宁可不给提示，也不许把主键当人话摆给用户看（参照同一条判据：例子必带空格） */
    if (t.isEmpty() || !t.contains(QLatin1Char(' '))) return QString();
    return t;
}

QString TagFieldName(int dim, const QString& value) {    /* 与参照 XjsHostedTagMake 的 fieldKey 同口径：这些档要索引里对应的可选列才查得动。
       fieldOff ≠ bad：值本身可能完全合法，只是当前数据库没建这列。 */
    switch (dim) {
    case TD_CTIME: return QStringLiteral("创建时间");
    case TD_MTIME: return QStringLiteral("修改时间");
    case TD_ATIME: return QStringLiteral("访问时间");
    case TD_SIZE:  return QStringLiteral("文件大小");
    case TD_ATTR:  return QStringLiteral("文件属性");
    case TD_SCORE: return QStringLiteral("文件评分");
    case TD_GROUP: {
        QString head = value.trimmed();
        const int comma = head.indexOf(QRegularExpression(QStringLiteral("[,，]")));
        if (comma >= 0) head = head.left(comma).trimmed();
        const int eq = head.indexOf(QLatin1Char('='));
        if (eq >= 0) head = head.left(eq).trimmed();
        const QString low = head.toLower();
        if (low == QStringLiteral("时间") || low == QStringLiteral("修改日期") ||
            low == QStringLiteral("修改时间") || low == QStringLiteral("日期"))
            return QStringLiteral("修改时间");
        if (low == QStringLiteral("创建时间") || low == QStringLiteral("创建日期"))
            return QStringLiteral("创建时间");
        if (low == QStringLiteral("访问时间") || low == QStringLiteral("访问日期"))
            return QStringLiteral("访问时间");
        if (low == QStringLiteral("大小") || low == QStringLiteral("大小区间") ||
            low == QStringLiteral("同大小"))
            return QStringLiteral("文件大小");
        if (low == QStringLiteral("评分")) return QStringLiteral("文件评分");
        if (low == QStringLiteral("别名")) return QStringLiteral("别名");
        return QString();
    }
    case TD_CONTAIN:
    case TD_STAT: {
        /* 编出来的 Lua 读哪个可选列（db.size/db.rating/db.attr/时间三列）就依赖哪个字段：
           总大小/大文件/评分高于3/隐藏文件/昨天下载的 一族靠这里与时间三档同一口径——没开就是红字 */
        const std::wstring lua = dim == TD_STAT ? XjsNlStatLua(value.toStdWString())
                                                : XjsNlContainLua(value.toStdWString());
        if (const wchar_t* dep = XjsNlLuaFieldDep(lua)) return QString::fromStdWString(dep);
        return QString();
    }
    default: return QString();
    }
}

bool TagValueBad(int dim, const QString& value) {
    const TagDef* d = TagDefOf(dim);
    if (!d || !d->supported) return true;
    const QString v = value.trimmed();
    if (v.isEmpty()) return false;   /* 空值 = 还没写完，不是"读不懂" */
    const int xqd = XjsNlXqdOfTagDim(dim);
    if (!xqd) return false;          /* 自定义模式/插件标签各走各的回包校验 */
    XjsNlTagSpec spec;
    XjsNlTagMake(spec, xqd, v.toStdWString());
    /* 字段没开由 fieldOff 单独说（TagStrip::Add 里分开置位），这里只判"值本身编不编得出" */
    return !spec.fieldOff && spec.litWord.empty();
}

static bool TagPathHasPatternMark(const QString& v) {
    static const QString kMarks = QStringLiteral("*?^$[](){}+");
    for (const QChar c : v)
        if (kMarks.contains(c)) return true;
    return false;
}

static bool TagHasSplitSpace(const QString& v) {
    for (const QChar c : v)
        if (c.isSpace()) return true;
    return false;
}

static bool TagPathListExists(const QString& v) {
    if (v.isEmpty()) return false;
    const QStringList parts = v.split(QLatin1Char('|'));
    for (const QString& raw : parts) {
        const QString one = raw.trimmed();
        if (one.isEmpty() || TagValueBad(TD_PATH, one)) return false;
#ifdef Q_OS_WIN
        if (one.compare(QStringLiteral("?:\\$RECYCLE.BIN"), Qt::CaseInsensitive) == 0)
            continue;
#endif
        if (!QFileInfo(one).isDir()) return false;
    }
    return true;
}

static QString TagTakePathValue(const QString& s, int from, int stop, int* endPos) {
    int i = from;
    while (i < stop && s.at(i).isSpace()) ++i;
    const int j = stop;
    QString v = s.mid(i, j - i).trimmed();
    int e = j;
    if (!TagPathHasPatternMark(v) && TagHasSplitSpace(v) && !TagPathListExists(v)) {
        for (int p = j; p > i;) {
            --p;
            if (!s.at(p).isSpace()) continue;
            int q = p;
            while (q > i && s.at(q - 1).isSpace()) --q;
            if (q == i) break;
            const QString cand = s.mid(i, q - i);
            if (TagPathListExists(cand)) { v = cand; e = q; break; }
        }
    }
    if (endPos) *endPos = e;
    return v;
}

bool TagSplitPathTail(const QString& raw, QString* value, QString* tail) {
    int endPos = raw.size();
    const QString v = TagTakePathValue(raw, 0, raw.size(), &endPos);
    if (value) *value = v;
    const QString rest = raw.mid(endPos).trimmed();
    if (tail) *tail = rest;
    return !rest.isEmpty();
}

bool TagSpaceInValue(int dim) {
    const TagDef* d = TagDefOf(dim);
    return d ? d->spaceInValue : true;   /* 插件/未知档：值恒吃空格（与旧实现同口径） */
}

bool TagCanEdit(const InputTag& t) {
    return !t.literal && t.dim != TD_CMODE && t.dim != TD_NONE;
}

static bool TagQuotePair(const QChar c, QChar* close) {
    if (c == QLatin1Char('"')) { *close = QLatin1Char('"'); return true; }
    if (c == QChar(0x201C)) { *close = QChar(0x201D); return true; }
    return false;
}

QString TagQuoteEditValue(int dim, const QString& value) {
    if (value.isEmpty() || TagSpaceInValue(dim) || !TagHasSplitSpace(value)) return value;
    return QStringLiteral("\"") + value + QStringLiteral("\"");
}

QString TagTakeInlineValue(int dim, const QString& text, int from, int stop, int* end) {
    from = qBound(0, from, text.size());
    stop = qBound(from, stop, text.size());
    const bool swallow = TagSpaceInValue(dim);
    int i = from;
    while (i < stop && text.at(i).isSpace()) ++i;
    int j = i;
    QChar close;
    if (swallow) {
        j = stop;                                   /* 吃空格的档：整段都是值 */
    } else if (i < stop && TagQuotePair(text.at(i), &close)) {
        const int at = text.indexOf(close, i + 1);
        j = (at < 0 || at >= stop) ? stop : at + 1;  /* 没闭合 = 还在打字，整段算值 */
    } else {
        while (j < stop && !text.at(j).isSpace()) ++j;
    }
    QString v = text.mid(i, j - i);
    if (!swallow && v.size() >= 2 && TagQuotePair(v.at(0), &close) && v.endsWith(close))
        v = v.mid(1, v.size() - 2);                  /* 入链的值不带引号 */
    v = v.trimmed();
    int e = j;
    if (dim == TD_PATH) {
        /* 路径档：整段不存在且含空格时回退到最长存在目录前缀；含模式记号不回退 */
        if (!TagPathHasPatternMark(v) && TagHasSplitSpace(v) && !TagPathListExists(v)) {
            const QString pv = TagTakePathValue(text, i, j, &e);
            v = pv;
        }
    }
    if (end) *end = e;
    return v;
}

/* 读不懂的胶囊值 → 状态栏/悬停同一句人话。与 QueryJson 里的 fieldOff 同一出口：
   有值但编不出条件不能静默跳过，否则单颗非法胶囊会退化成空链并回落全库。 */
static QString TagValueErrorText(int dim, const QString& value) {
    QString key;
    switch (dim) {
    case TD_CTIME:
    case TD_MTIME:
    case TD_ATIME: key = QStringLiteral("状态栏.胶囊查询错误.时间"); break;
    case TD_SIZE: key = QStringLiteral("状态栏.胶囊查询错误.大小"); break;
    case TD_SCORE: key = QStringLiteral("状态栏.胶囊查询错误.评分"); break;
    case TD_ATTR: key = QStringLiteral("状态栏.胶囊查询错误.属性"); break;
    case TD_TYPE: key = QStringLiteral("状态栏.胶囊查询错误.分类"); break;
    case TD_EXT: key = QStringLiteral("状态栏.胶囊查询错误.扩展名"); break;
    case TD_SORT: key = QStringLiteral("状态栏.胶囊查询错误.排序"); break;
    case TD_PATH: key = QStringLiteral("状态栏.胶囊查询错误.路径"); break;
    case TD_SQL: key = QStringLiteral("状态栏.胶囊查询错误.SQL"); break;
    case TD_CONTAIN: key = QStringLiteral("状态栏.胶囊查询错误.包含"); break;
    case TD_GROUP: key = QStringLiteral("状态栏.胶囊查询错误.分组"); break;
    default: key = QStringLiteral("状态栏.胶囊查询错误.通用"); break;
    }
    return Fmt(Tr(key), {value});
}

bool TagAcceptsMatch(int dim) { return dim == TD_NAME || dim == TD_CONTENT || dim == TD_PATH; }

/* ==================== 每档持久开关 + 历史记账唯一入口 ====================
   参照 XjsDimFlagDeclared/XjsDimFlagOn/XjsDimFlagSet 三层口径：
   声明 = 上限（不声明连菜单项都不摆），用户覆盖只存真改过的那几项，On = 声明 ∧ 没被关。
   放在标签层是因为「值收口」与「候选点选」两条记账路都要过这里，宿主只做第二个消费者。 */
bool TagDimFlagDeclared(int dim, int flag) {
    if (flag == TAG_DIM_CACHE) return false;   /* 内置档解析不依赖外部状态，不走缓存 */
    if (flag == TAG_DIM_AUTOOPEN) {
        /* 参照 XjsDimHasPresets：这一档展得出东西才有“默认展开待选项”——
           静态可选输入，或（历史开着且）已经记过输入；两条都不占 = 菜单里不摆该项。
           @图表 的候选是脚本目录现列（不在静态表里），空值也默认展开给用户选。 */
        if (dim == TD_CHART) return true;
        if (!TagPresets(dim).isEmpty()) return true;
        if (App::Get().tagHistory.value(dim).isEmpty()) return false;
        return TagDimFlagOn(dim, TAG_DIM_HISTORY);
    }
    /* 自定义模式胶囊没有“值输入” */
    return dim > 0 && dim != TD_CMODE && dim != TD_PLUGIN;
}

bool TagDimFlagOn(int dim, int flag) {
    if (!TagDimFlagDeclared(dim, flag)) return false;
    const auto it = App::Get().dimUser.constFind(dim);
    if (it == App::Get().dimUser.constEnd()) return true;   /* 没覆盖 = 跟声明走（声明即开） */
    const int v = flag == TAG_DIM_AUTOOPEN ? it->autoOpen : it->history;
    return v < 0 ? true : v != 0;
}

void TagDimFlagSet(int dim, int flag, bool on) {
    if (!TagDimFlagDeclared(dim, flag)) return;
    App::TagDimUserOpt& u = App::Get().dimUser[dim];
    int& v = flag == TAG_DIM_AUTOOPEN ? u.autoOpen : u.history;
    if (v == (on ? 1 : 0)) return;
    v = on ? 1 : 0;
    SaveTagDimUser(&App::Get());   /* 设置类改动即时落盘（参照 XjsHostedPrefsCommit） */
}

bool TagFlagDeclared(const InputTag& t, int flag) {
    if (t.dim != TD_PLUGIN) return TagDimFlagDeclared(t.dim, flag);
    if (t.pluginId.isEmpty() || t.tagId.isEmpty()) return false;
    if (flag == TAG_DIM_HISTORY) return t.historyDecl;
    if (flag == TAG_DIM_CACHE) return t.cacheDecl;
    if (flag == TAG_DIM_AUTOOPEN) {
        if (t.hasPresets) return true;
        if (!t.historyDecl) return false;
        return TagFlagOn(t, TAG_DIM_HISTORY) && !TagHistoryOf(t).isEmpty();
    }
    return false;
}

bool TagFlagOn(const InputTag& t, int flag) {
    if (!TagFlagDeclared(t, flag)) return false;
    if (t.dim != TD_PLUGIN) return TagDimFlagOn(t.dim, flag);
    const auto it = App::Get().pluginTagUser.constFind(PluginTagStoreKey(t.pluginId, t.tagId));
    if (it == App::Get().pluginTagUser.constEnd()) return true;
    const int v = flag == TAG_DIM_HISTORY ? it->history
               : flag == TAG_DIM_AUTOOPEN ? it->autoOpen : it->cache;
    return v < 0 ? true : v != 0;
}

void TagFlagSet(const InputTag& t, int flag, bool on) {
    if (!TagFlagDeclared(t, flag)) return;
    if (t.dim != TD_PLUGIN) { TagDimFlagSet(t.dim, flag, on); return; }
    App::TagDimUserOpt& u = App::Get().pluginTagUser[PluginTagStoreKey(t.pluginId, t.tagId)];
    int& v = flag == TAG_DIM_HISTORY ? u.history
           : flag == TAG_DIM_AUTOOPEN ? u.autoOpen : u.cache;
    if (v == (on ? 1 : 0)) return;
    v = on ? 1 : 0;
    SavePluginTagUser(&App::Get());
}

static QString NormalizePluginType(const QString& raw) {
    const QString s = raw.trimmed().toLower();
    if (s.isEmpty()) return QStringLiteral("wildcard");
    if (s == QStringLiteral("wildcard") || s == QStringLiteral("regex") || s == QStringLiteral("sql"))
        return s;
    return QString();
}

/* 插件答上来 = 记进这一档历史/缓存（同一张表，参照 XjsTagCacheRemember）。
   打字路径会每键调用，只改内存不落盘；收口/选定值路径统一 SavePluginTagHistory。 */
static void TagCacheRemember(const InputTag& t, const QString& value,
                             const QString& type, const QString& query) {
    if (t.dim != TD_PLUGIN || !TagFlagOn(t, TAG_DIM_CACHE) ||
        value.isEmpty() || query.isEmpty()) return;
    auto& list = App::Get().pluginTagHistory[PluginTagStoreKey(t.pluginId, t.tagId)];
    TagHistEntry row;
    for (int i = 0; i < list.size(); ++i) {
        if (list.at(i).value.compare(value, Qt::CaseInsensitive) == 0) {
            row = list.at(i);
            list.remove(i);
            break;
        }
    }
    row.value = value;
    row.type = type;
    row.query = query;
    list.prepend(row);
    if (list.size() > 20) list.resize(20);
}

static bool TagCacheLook(const InputTag& t, const QString& value, QString* type, QString* query) {
    if (!TagFlagOn(t, TAG_DIM_CACHE) || value.isEmpty()) return false;
    const auto it = App::Get().pluginTagHistory.constFind(PluginTagStoreKey(t.pluginId, t.tagId));
    if (it == App::Get().pluginTagHistory.constEnd()) return false;
    for (const TagHistEntry& e : it.value()) {
        if (e.value.compare(value, Qt::CaseInsensitive) != 0) continue;
        if (e.query.isEmpty()) return false;
        if (type) *type = e.type;
        if (query) *query = e.query;
        return true;
    }
    return false;
}

bool TagPluginResolve(const InputTag& t, QString* type, QString* query) {
    if (type) type->clear();
    if (query) query->clear();
    if (t.dim != TD_PLUGIN || t.pluginId.isEmpty() || t.tagId.isEmpty()) return false;
    const QString value = t.value.trimmed();
    if (value.isEmpty()) return false;
    if (t.callable && g_tagsPluginSource) {
        QJsonObject req;
        req.insert(QStringLiteral("请求"), QStringLiteral("取值"));
        req.insert(QStringLiteral("标识"), t.tagId);
        req.insert(QStringLiteral("值"), value);
        QString answer;
        if (g_tagsPluginSource->TagRequest(
                t.pluginId,
                QString::fromUtf8(QJsonDocument(req).toJson(QJsonDocument::Compact)), &answer)) {
            const QJsonObject o = QJsonDocument::fromJson(answer.toUtf8()).object();
            const QString ty = NormalizePluginType(o.value(QStringLiteral("类型")).toString());
            const QString q = o.value(QStringLiteral("查询")).toString().trimmed();
            if (!ty.isEmpty() && !q.isEmpty()) {
                TagCacheRemember(t, value, ty, q);
                if (type) *type = ty;
                if (query) *query = q;
                return true;
            }
        }
    }
    QString ty, q;
    if (!TagCacheLook(t, value, &ty, &q)) return false;
    ty = NormalizePluginType(ty);
    if (ty.isEmpty() || q.isEmpty()) return false;
    if (type) *type = ty;
    if (query) *query = q;
    return true;
}

QVector<TagHistEntry> TagHistoryOf(const InputTag& t) {
    if (t.dim != TD_PLUGIN)
        return TagDimFlagOn(t.dim, TAG_DIM_HISTORY)
                   ? App::Get().tagHistory.value(t.dim) : QVector<TagHistEntry>();
    if (!TagFlagOn(t, TAG_DIM_HISTORY)) return {};
    return App::Get().pluginTagHistory.value(PluginTagStoreKey(t.pluginId, t.tagId));
}

int TagEffectiveMatch(const InputTag& t, int windowMode) {
    if (!TagAcceptsMatch(t.dim)) return -1;
    if (t.match == 0 || t.match == 1) return t.match;
    return windowMode == 1 ? 1 : 0;
}

void TagHistoryRemember(int dim, const QString& value, int match) {
    if (dim <= 0 || dim == TD_AI || dim == TD_CMODE || dim == TD_PLUGIN || value.isEmpty()) return;
    if (!TagDimFlagOn(dim, TAG_DIM_HISTORY)) return;   /* 关了 = 不记；已记的留在文件里 */
    auto& hist = App::Get().tagHistory[dim];
    if (!hist.isEmpty() && hist.first().value.compare(value, Qt::CaseInsensitive) == 0 &&
        hist.first().match == match) return;
    for (int i = hist.size() - 1; i >= 0; --i)
        if (hist[i].value.compare(value, Qt::CaseInsensitive) == 0) hist.remove(i);
    hist.prepend({value, match});
    if (hist.size() > 20) hist.resize(20);
    SaveTagHistory(&App::Get());
}

void TagHistoryRemember(const InputTag& t, const QString& value, int match) {
    if (t.dim != TD_PLUGIN) { TagHistoryRemember(t.dim, value, match); return; }
    if (value.isEmpty() || !TagFlagOn(t, TAG_DIM_HISTORY)) return;
    auto& hist = App::Get().pluginTagHistory[PluginTagStoreKey(t.pluginId, t.tagId)];
    TagHistEntry row;
    int oldIdx = -1;
    for (int i = 0; i < hist.size(); ++i)
        if (hist.at(i).value.compare(value, Qt::CaseInsensitive) == 0) { oldIdx = i; break; }
    if (oldIdx == 0 && hist.at(0).match == match) {
        SavePluginTagHistory(&App::Get());   /* 缓存刚在内存里刷新过类型/查询，落盘带走 */
        return;
    }
    if (oldIdx >= 0) {
        row = hist.at(oldIdx);
        hist.remove(oldIdx);
    }
    row.value = value;
    row.match = match;
    hist.prepend(row);
    if (hist.size() > 20) hist.resize(20);
    SavePluginTagHistory(&App::Get());
}

void TagHistorySetMatch(const InputTag& t, const QString& value, int match) {
    if (value.isEmpty() || !TagAcceptsMatch(t.dim)) return;
    if (t.dim != TD_PLUGIN) {
        auto it = App::Get().tagHistory.find(t.dim);
        if (it == App::Get().tagHistory.end()) return;
        for (TagHistEntry& e : it.value()) {
            if (e.value.compare(value, Qt::CaseInsensitive) != 0) continue;
            if (e.match == match) return;
            e.match = match;
            SaveTagHistory(&App::Get());
            return;
        }
        return;
    }
    auto it = App::Get().pluginTagHistory.find(PluginTagStoreKey(t.pluginId, t.tagId));
    if (it == App::Get().pluginTagHistory.end()) return;
    for (TagHistEntry& e : it.value()) {
        if (e.value.compare(value, Qt::CaseInsensitive) != 0) continue;
        if (e.match == match) return;
        e.match = match;
        SavePluginTagHistory(&App::Get());
        return;
    }
}

void TagHistoryForget(const InputTag& t, const QString& value) {
    if (value.isEmpty()) return;
    if (t.dim != TD_PLUGIN) {
        auto it = App::Get().tagHistory.find(t.dim);
        if (it == App::Get().tagHistory.end()) return;
        for (int i = it.value().size() - 1; i >= 0; --i)
            if (it.value()[i].value.compare(value, Qt::CaseInsensitive) == 0)
                it.value().remove(i);
        if (it.value().isEmpty()) App::Get().tagHistory.erase(it);
        SaveTagHistory(&App::Get());
        return;
    }
    const QString key = PluginTagStoreKey(t.pluginId, t.tagId);
    auto it = App::Get().pluginTagHistory.find(key);
    if (it == App::Get().pluginTagHistory.end()) return;
    for (int i = it.value().size() - 1; i >= 0; --i)
        if (it.value()[i].value.compare(value, Qt::CaseInsensitive) == 0)
            it.value().remove(i);
    if (it.value().isEmpty()) App::Get().pluginTagHistory.erase(it);
    SavePluginTagHistory(&App::Get());
}

void TagHistoryClear(const InputTag& t) {
    if (t.dim != TD_PLUGIN) {
        App::Get().tagHistory.remove(t.dim);
        SaveTagHistory(&App::Get());
        return;
    }
    App::Get().pluginTagHistory.remove(PluginTagStoreKey(t.pluginId, t.tagId));
    SavePluginTagHistory(&App::Get());
}

bool TagAcceptsTarget(int dim) { return dim == TD_NAME || dim == TD_PATH; }

int TagTargetDefault(int dim, int match) {
    /* 路径档显式钉了通配/正则 = 值是一条路径模式，默认比路径；其余不写键由引擎自判 */
    return (dim == TD_PATH && match >= 0) ? TT_PATH : TT_AUTO;
}

int TagTargetEffective(const InputTag& t) {
    return t.target >= 0 ? t.target : TagTargetDefault(t.dim, t.match);
}

QString TagTargetWord(int target) {
    switch (target) {
    case TT_PATH: return QStringLiteral("路径");
    case TT_FULLNAME: return QStringLiteral("完整文件名");
    case TT_STEM: return QStringLiteral("主文件名");
    case TT_EXT: return QStringLiteral("扩展名");
    default: return QStringLiteral("自动");
    }
}

QString TagTargetLabelKey(int target) {
    switch (target) {
    case TT_PATH: return QStringLiteral("搜索框.匹配目标.路径");
    case TT_FULLNAME: return QStringLiteral("搜索框.匹配目标.完整文件名");
    case TT_STEM: return QStringLiteral("搜索框.匹配目标.主文件名");
    case TT_EXT: return QStringLiteral("搜索框.匹配目标.扩展名");
    default: return QStringLiteral("搜索框.匹配目标.自动");
    }
}

QVector<TagOption> TagPresets(int dim) {
    QVector<TagOption> out;
    auto add = [&](const QString& v, const QString& label = QString(),
                   const QString& section = QString(), const QString& hint = QString()) {
        out.push_back({v, label.isEmpty() ? v : label, section, hint});
    };
    auto trKey = [](const char* key) { return Tr(QString::fromUtf8(key)); };
    switch (dim) {
    case TD_CTIME:
    case TD_MTIME:
    case TD_ATIME: {
        const QString secCommon = trKey("搜索框.时间预设.常用");
        const QString hintRecent = trKey("搜索框.时间预设.提示最近");
        add(QStringLiteral("今天"), trKey("通用词.今天"), secCommon);
        add(QStringLiteral("昨天"), trKey("通用词.昨天"), secCommon);
        add(QStringLiteral("前天"), trKey("通用词.前天"), secCommon);
        add(QStringLiteral("本周"), trKey("通用词.本周"), secCommon);
        add(QStringLiteral("本月"), trKey("通用词.本月"), secCommon);
        add(QStringLiteral("今年"), trKey("通用词.今年"), secCommon);
        add(QStringLiteral("最近7天"), trKey("搜索框.时间预设.最近7天"), secCommon, hintRecent);
        add(QStringLiteral("最近30天"), trKey("搜索框.时间预设.最近30天"), secCommon, hintRecent);
        add(QStringLiteral("最近3个月"), trKey("搜索框.时间预设.最近3个月"), secCommon, hintRecent);
        add(QStringLiteral("最近1年"), trKey("搜索框.时间预设.最近1年"), secCommon, hintRecent);
        const QString secEarly = trKey("搜索框.时间预设.早于");
        const QString secLate = trKey("搜索框.时间预设.晚于");
        const QString hintEarly = trKey("搜索框.时间预设.提示早于");
        const QString hintLate = trKey("搜索框.时间预设.提示晚于");
        add(QStringLiteral("<今天"), trKey("通用词.今天"), secEarly, hintEarly);
        add(QStringLiteral("<本周"), trKey("通用词.本周"), secEarly, hintEarly);
        add(QStringLiteral("<本月"), trKey("通用词.本月"), secEarly, hintEarly);
        add(QStringLiteral("<今年"), trKey("通用词.今年"), secEarly, hintEarly);
        add(QStringLiteral(">今天"), trKey("通用词.今天"), secLate, hintLate);
        add(QStringLiteral(">本周"), trKey("通用词.本周"), secLate, hintLate);
        add(QStringLiteral(">本月"), trKey("通用词.本月"), secLate, hintLate);
        add(QStringLiteral(">今年"), trKey("通用词.今年"), secLate, hintLate);
        break;
    }
    case TD_SIZE: {
        const QString secGt = trKey("搜索框.大小预设.大于");
        const QString secLt = trKey("搜索框.大小预设.小于");
        for (const char* v : {">1GB", ">500MB", ">100MB", ">10MB"}) add(QString::fromUtf8(v), QString(), secGt);
        for (const char* v : {"<1MB", "<10KB"}) add(QString::fromUtf8(v), QString(), secLt);
        break;
    }
    case TD_TYPE:
        for (const char* v : {"图片", "视频", "音频", "文档", "办公", "压缩包", "程序", "快捷方式", "文件夹"})
            add(QString::fromUtf8(v));
        break;
    case TD_ATTR: {
        const QString secInc = trKey("搜索框.属性预设.包含");
        const QString secExc = trKey("搜索框.属性预设.排除");
        add(QStringLiteral("隐藏"), trKey("搜索框.属性预设.隐藏"), secInc);
        add(QStringLiteral("只读"), trKey("搜索框.属性预设.只读"), secInc);
        add(QStringLiteral("系统"), trKey("搜索框.属性预设.系统"), secInc);
        add(QStringLiteral("目录"), trKey("搜索框.属性预设.目录"), secInc);
        add(QStringLiteral("!隐藏"), trKey("搜索框.属性预设.非隐藏"), secExc);
        add(QStringLiteral("!系统、!隐藏"), trKey("搜索框.属性预设.非系统隐藏"), secExc);
        break;
    }
    case TD_SCORE:
        add(QStringLiteral(">=1"), QString(), QString(), trKey("搜索框.评分预设.评过分"));
        add(QStringLiteral(">=4"));
        add(QStringLiteral(">=10"));
        add(QStringLiteral("=0"), QString(), QString(), trKey("搜索框.评分预设.没评分"));
        break;
    case TD_SORT: {
        /* 参照的 ∨ = 引擎可排序表逐项列裸字段名；本宿主钉「按X升序/降序」的说法（方向可点）。
           字段一栏只列本宿主链尾 SQL 认的列（SortSqlCol 的映射面），升/降各一行；
           索引里没开的那几列由宿主 TagOptionsFor 按 TagValueBad 整行滤掉——
           一张表管全部可选字段（大小/评分/修改时间/创建时间/访问时间/属性/别名…），
           不按字段名逐条写死（2026-12-18 用户口径：很多字段都可能没建） */
        struct SortPresetRow { const char* field; const char* section; };
        static const SortPresetRow kRows[] = {
            {"名称",     "基础字段"}, {"大小",   "基础字段"}, {"文件类型", "基础字段"},
            {"扩展名",   "基础字段"}, {"层数",   "基础字段"}, {"路径",   "基础字段"},
            {"属性",     "基础字段"}, {"评分",   "基础字段"}, {"别名",   "基础字段"},
            {"修改时间", "时间字段"}, {"创建时间", "时间字段"}, {"访问时间", "时间字段"},
        };
        for (const SortPresetRow& r : kRows) {
            const QString f = QString::fromUtf8(r.field);
            const QString sec = QString::fromUtf8(r.section);
            add(QStringLiteral("按") + f + QStringLiteral("升序"), QString(), sec);
            add(QStringLiteral("按") + f + QStringLiteral("降序"), QString(), sec);
        }
        break;
    }
    case TD_SQL:
        add(QStringLiteral("SELECT * FROM alltable ORDER BY Size DESC"),
            trKey("搜索框.SQL预设.按大小"));
        add(QStringLiteral("SELECT * FROM alltable WHERE Size > '500M'"),
            trKey("搜索框.SQL预设.大于500兆"));
        add(QStringLiteral("SELECT Path, FName, Size FROM alltable WHERE IsDir = 0 ORDER BY ModTime DESC LIMIT 50"),
            trKey("搜索框.SQL预设.最近50个"));
        break;
    case TD_CONTAIN: {
        const QString secFmt = trKey("搜索框.包含预设.格式");
        const QString secCond = trKey("搜索框.包含预设.条件");
        const QString secCnt = trKey("搜索框.包含预设.个数");
        const QString secHas = trKey("搜索框.包含预设.有无");
        for (const char* v : {"视频", "图片", "文档", "压缩包", "音乐", "程序",
                              "电子书", "字体", "字幕", "种子", "临时文件"})
            add(QString::fromUtf8(v), QString(), secFmt);
        for (const char* v : {"大文件", "小文件", "大于100M", "评分高于3", "隐藏文件",
                              "昨天下载的", "名字含中文", "数字开头"})
            add(QString::fromUtf8(v), QString(), secCond);
        for (const char* v : {"3个视频", "5个文件以上", "正好1个文件", "2到5个文档", "很多文件"})
            add(QString::fromUtf8(v), QString(), secCnt);
        for (const char* v : {"没有视频", "没有子文件夹", "没有文件和子文件夹",
                              "有文件和子文件夹", "文件夹"})
            add(QString::fromUtf8(v), QString(), secHas);
        break;
    }
    case TD_STAT: {
        const QString secFmt = trKey("搜索框.统计预设.格式");
        const QString secCond = trKey("搜索框.统计预设.条件");
        const QString secSum = trKey("搜索框.统计预设.求和");
        const QString secSort = trKey("搜索框.统计预设.排序");
        add(QStringLiteral("文件"), QString(), secFmt);
        for (const char* v : {"视频", "图片", "文档", "压缩包", "音乐", "程序",
                              "电子书", "字体", "字幕", "种子", "临时文件", "文件夹"})
            add(QString::fromUtf8(v), QString(), secFmt);
        for (const char* v : {"大文件", "小文件", "大于100M", "评分高于3", "隐藏文件",
                              "昨天下载的", "名字含中文", "数字开头"})
            add(QString::fromUtf8(v), QString(), secCond);
        for (const char* v : {"文件总大小", "视频总大小", "图片总大小", "文档总大小"})
            add(QString::fromUtf8(v), QString(), secSum);
        /* 排序钉：值仍是旧口径的命令词，落地时由宿主改 InputTag.sort，不改值 */
        add(QStringLiteral("多到少"), trKey("搜索框.统计排序.多到少"), secSort,
            trKey("搜索框.统计排序.提示"));
        add(QStringLiteral("少到多"), trKey("搜索框.统计排序.少到多"), secSort,
            trKey("搜索框.统计排序.提示"));
        add(QStringLiteral("取消排序"), trKey("搜索框.统计排序.取消"), secSort);
        break;
    }
    case TD_EXT:
        for (const QString& v : ExtensionGroupPresetWords()) add(v);
        for (const char* v : {"jpg", "mp4", "pdf", "docx", "txt"}) add(QString::fromUtf8(v));
        for (const char* v : {"文件", "文件夹", "目录"}) add(QString::fromUtf8(v));
        break;
    case TD_GROUP: {
        /* 参照 XJS_GROUP_OPTS 的规范说法；逗号段 = 组行排序/前N组/份数阈值。
           每行带分组标题与右侧说明，用户不用背语法。加行前先确认 GroupSql 编得出。 */
        struct GroupRow { const char* value; const char* section; const char* hint; };
        static const GroupRow kRows[] = {
            {"重复",     "按内容 / 名字", "读文件内容，较慢"},
            {"重名",     "按内容 / 名字", "同名不同路径，快"},
            {"扩展名",   "基础维度", "按后缀归类"},
            {"类型",     "基础维度", "图片/视频/文档…"},
            {"文件名",   "基础维度", "同名文件归一组"},
            {"父文件夹", "基础维度", "按所在目录名"},
            {"路径",     "基础维度", "按完整目录"},
            {"大小",     "基础维度", "按精确字节数"},
            {"同大小",   "基础维度", "只看大小相同的"},
            {"评分",     "基础维度", "按评分值"},
            {"别名",     "基础维度", "按用户别名"},
            {"盘符",     "基础维度", "C: / D: / E: …"},
            {"首字母",   "基础维度", "A-Z、数字、中文"},
            {"大小区间", "基础维度", "<1K / 1K-1M / …"},
            {"修改日期=天", "日期维度", "按天看修改时间"},
            {"修改日期=周", "日期维度", "按周看修改时间"},
            {"修改日期=月", "日期维度", "按月看修改时间"},
            {"修改日期=年", "日期维度", "按年看修改时间"},
            {"创建日期=月", "日期维度", "按月看创建时间"},
            {"访问日期=月", "日期维度", "按月看访问时间"},
            {"重复,至少3份",   "数量 / 阈值", "同内容 ≥3 个"},
            {"重复,只有一份",   "数量 / 阈值", "内容唯一"},
            {"父文件夹,前10组", "数量 / 阈值", "占空间最大的 10 组"},
            {"扩展名,前10组",   "数量 / 阈值", "文件数最多的 10 组"},
            {"类型,前10组",     "数量 / 阈值", "文件数最多的 10 组"},
            {"评分,前10组",     "数量 / 阈值", "评分最高的 10 组"},
            {"首字母,按份数,前10组", "数量 / 阈值", "文件最多的 10 组"},
            {"大小区间,前5组",  "数量 / 阈值", "五档全看"},
            {"修改日期=月,前12组", "数量 / 阈值", "最近 12 个月"},
            {"父文件夹,按总大小",   "组行排序", "组行按总大小排"},
            {"父文件夹,按平均大小", "组行排序", "组行按平均大小排"},
            {"修改日期=月,按时间",  "组行排序", "组行按最近修改排"},
            {"扩展名,按总大小",     "组行排序", "组行按总大小排"},
            {"盘符,按总大小",       "组行排序", "组行按总大小排"},
        };
        for (const GroupRow& r : kRows) {
            const QString v = QString::fromUtf8(r.value);
            out.push_back({v, v, QString::fromUtf8(r.section), QString::fromUtf8(r.hint)});
        }
        break;
    }
    default:
        break;
    }
    return out;
}

/* 路径显示反查的比较形：Windows 归一斜杠并不分大小写；POSIX 只去尾斜杠（反斜杠是合法文件名字符） */
static QString TagDisplayPathKey(const QString& raw) {
    QString p = raw.trimmed();
#ifdef Q_OS_WIN
    p.replace(QLatin1Char('/'), QLatin1Char('\\'));
    while (p.size() > 3 && p.endsWith(QLatin1Char('\\'))) p.chop(1);
#else
    while (p.size() > 1 && p.endsWith(QLatin1Char('/'))) p.chop(1);
#endif
    return p;
}

/* 系统常用文件夹反显名（参照 XjsSysFolderNameOf / XjsSysFolders 同一张表）：
   从 ∨ 常用位置点“桌面”后胶囊显示“桌面”而不是本机目录末段 Desktop；执行值仍是本机真实路径 */
static QString TagSysFolderNameOf(const QString& raw) {
    struct Row { const char* canon; const char* key; };
    static const Row kRows[] = {
        {"桌面", "搜索框.路径预设.桌面"},
        {"下载", "搜索框.路径预设.下载"},
        {"文档", "搜索框.路径预设.文档"},
        {"图片", "搜索框.路径预设.图片"},
        {"音乐", "搜索框.路径预设.音乐"},
        {"视频", "搜索框.路径预设.视频"},
        {"用户目录", "搜索框.路径预设.用户目录"},
        {"回收站", "搜索框.路径预设.回收站"},
    };
    const QString key = TagDisplayPathKey(raw);
    if (key.isEmpty()) return QString();
    for (const Row& r : kRows) {
        const QString path = QString::fromStdWString(
            XjsNlSysFolderUiPathW(QString::fromUtf8(r.canon).toStdWString()));
        if (path.isEmpty()) continue;
        const QString pk = TagDisplayPathKey(path);
#ifdef Q_OS_WIN
        if (pk.compare(key, Qt::CaseInsensitive) == 0) return Tr(QString::fromUtf8(r.key));
#else
        if (pk == key) return Tr(QString::fromUtf8(r.key));
#endif
    }
    return QString();
}

QString TagStrip::LabelText(const InputTag& t, bool withMark) const {
    if (t.dim == TD_CMODE) return QString();   /* 模式胶囊只显示模式名（参照 dim=NONE 的托管标签） */
    if (t.literal) return QString();           /* URL ms= 字面量段：裸值上屏，无维度前缀 */
    if (!t.displayLabel.isEmpty()) return t.displayLabel + ColonFor(t.displayLabel);
    if (t.dim == TD_PLUGIN) {
        const QString label = t.label.isEmpty() ? QStringLiteral("条件") : t.label;
        return label + ColonFor(label);
    }
    const TagDef* d = TagDefOf(t.dim);
    const QString label = d ? Tr(QString::fromUtf8(d->labelKey)) : QStringLiteral("条件");
    QString head = label;
    QStringList marks;
    /* 匹配方式/匹配目标/统计排序统一在悬停或就地编辑时摆（参照 XjsHostedTagLabel withMark）：
       静止态省搜索框宽度，悬停/编辑态显示可打出来的完整前缀 `文件名[正则]:值` */
    if (withMark) {
        if (TagAcceptsMatch(t.dim)) {
            const int effMode = TagEffectiveMatch(t, hostMode);
            marks << Tr(effMode == 1 ? QStringLiteral("搜索模式.正则")
                                     : QStringLiteral("搜索模式.通配"));
        }
        if (TagAcceptsTarget(t.dim)) {
            const int eff = TagTargetEffective(t);
            if (eff != TT_AUTO) marks << Tr(TagTargetLabelKey(eff));
        }
        if (t.dim == TD_STAT && t.sort >= 0)
            marks << (t.sort ? QStringLiteral("升") : QStringLiteral("降"));
    }
    if (!marks.isEmpty()) head += QStringLiteral("[") + marks.join(QStringLiteral(",")) + QStringLiteral("]");
    return head + ColonFor(label);
}

QString TagStrip::TagText(const InputTag& t, bool withMark) const {
    return LabelText(t, withMark) + DisplayText(t);
}

QString TagStrip::DisplayText(const InputTag& t) const {
    if (!t.display.isEmpty()) return t.display;
    QString shown = t.value;
    /* 分类档多值 (`A|B|C` = 或) 显示成 `A、B、C`（值与执行仍保留竖线，只换显示） */
    if (t.dim == TD_TYPE && t.value.contains(QLatin1Char('|'))) {
        QStringList parts;
        for (const QString& one : t.value.split(QLatin1Char('|'), Qt::SkipEmptyParts))
            parts << one;
        if (!parts.isEmpty()) shown = parts.join(QStringLiteral("、"));
    }
    if (t.dim == TD_PATH) {
        /* 路径胶囊只在默认（未钉匹配方式、未钉非自动目标）的目录形态下换算显示名：
           先用系统文件夹名反显（桌面/下载/文档…），否则取末段目录名；钉过匹配方式的模式值原样显示 */
        if (t.match < 0 && t.target <= TT_AUTO) {
            QStringList parts;
            for (const QString& one : t.value.split(QLatin1Char('|'), Qt::SkipEmptyParts)) {
                QString v = one;
#ifdef Q_OS_WIN
                while (v.size() > 1 && (v.endsWith(QLatin1Char('\\')) || v.endsWith(QLatin1Char('/'))))
                    v.chop(1);
#else
                /* POSIX 下反斜杠是合法文件名字符，只有 '/' 是分隔符。 */
                while (v.size() > 1 && v.endsWith(QLatin1Char('/'))) v.chop(1);
#endif
                QString nm = TagSysFolderNameOf(v);
                if (nm.isEmpty()) {
                    const QString base = xjs::XjsPathBaseName(v);
                    nm = base.isEmpty() ? v : base;
                }
                parts << nm;
            }
            if (!parts.isEmpty()) shown = parts.join(QStringLiteral("、"));
        }
    }
    /* 按正则解释的胶囊值收口态显示它的友好名（词典条目名或内置口语外形名），
       执行/编辑/复制仍用原正则值（参照 XjsHostedTagText 的 XjsNlAiRegexNameOf 分支） */
    if (TagEffectiveMatch(t, hostMode) == 1) {
        std::wstring nm;
        if (XjsNlAiRegexNameOfHost(t.dim, t.value.toStdWString(), &nm) && !nm.empty())
            shown = QString::fromStdWString(nm);
    }
    return shown;
}

qreal TagStrip::NaturalWidth(int i, const QString& editText) const {
    const InputTag& t = items[i];
    const QFontMetricsF fm(TagFont());
    const bool ctl = CtlShown(i);
    const qreal labW = fm.horizontalAdvance(LabelText(t, ctl));
    qreal valW = 0;
    if (i == editIndex) {
        valW = qMax<qreal>(kTagMinTextW, fm.horizontalAdvance(editText) + 6);
        if (editText.isEmpty()) {
            /* 空值 = 还没打字: 值区按「这一档的人话例子」实测宽撑开 —— xjs_chrome 的占位①态正要把
               这串画在光标处。**不撑开的后果**: 值区只有 28px, 二十来字的例子在里面被裁成头两三个字
               (用户实锤 `@修改时间:` 只露「最近」)。上限仍由 perMax/avail 管, 撑不下就整体滚 */
            const QString hint = TagPlainHint(t.dim);
            if (!hint.isEmpty()) valW = qMax<qreal>(valW, fm.horizontalAdvance(hint) + 8);
        }
    } else {
        valW = fm.horizontalAdvance(DisplayText(t));
    }
    /* 编辑态多算值区左右各 3px 缝（与 Arrange 里 vx/vw 同一份口径, 否则算出的宽比值区窄 6px） */
    return kTagPad * 2 + labW + valW + (i == editIndex ? 6 : 0) +
           (ctl ? (kTagCtlW + (TagHasMenu(t) ? kTagMenuW : 0)) : 0);
}

void TagStrip::Arrange(Layout& L, const QString& editText) {
    m_rects.clear();
    m_closeRects.clear();
    m_menuRects.clear();
    m_region = QRectF();
    m_editValueRect = QRectF();
    m_caretRect = QRectF();
    m_tailRect = QRectF();
    if (items.isEmpty()) {
        m_tailRect = L.editRect;
        return;
    }
    const qreal top = L.editRect.center().y() - kTagH / 2;
    const qreal boxW = L.editRect.width();
    const qreal keep = qMax<qreal>(36, boxW * (1.0 - kTagStripShare));
    qreal avail = boxW - kTagGap - keep;
    if (avail < 24) avail = 24;
    const qreal perMax = qMax<qreal>(120, avail * 0.6);

    QVector<qreal> widths(items.size());
    const bool caretOn = InCaretMode() && editIndex < 0 && !HasBlockSel();
    qreal total = 0;
    const QFontMetricsF fm(TagFont());
    for (int i = 0; i < items.size(); ++i) {
        /* 参照 XjsHostedLayout：perMax 只夹“前缀+值”文字段，壳（内边距 + 控制件）恒在预算里；
           收口态下限 = 前缀整块 + 14px（短值自然宽小于 14 时取自然宽，不凭空撑宽），
           就地编辑下限 = 前缀 + 28px 值区。 */
        const bool ctl = CtlShown(i);
        const qreal ctlW = ctl ? kTagCtlW + (TagHasMenu(items[i]) ? kTagMenuW : 0) : 0;
        const qreal labW = fm.horizontalAdvance(LabelText(items[i], ctl));
        const qreal shell = kTagPad * 2 + ctlW;
        const qreal combinedNat = NaturalWidth(i, editText) + 2 - shell;
        const qreal combinedMin = (i == editIndex)
                                      ? labW + kTagMinTextW
                                      : qMin<qreal>(combinedNat, labW + 14);
        widths[i] = shell + qMax<qreal>(combinedMin, qMin<qreal>(combinedNat, perMax));
        if (i) total += kTagGap;
        if (caretOn && caretIndex == i) total += 2 + kTagGap;
        total += widths[i];
    }
    /* 锚点右缘：编辑颗 / 标签光标所在颗 / 否则链尾；必须和上面同一份加宽公式 */
    QVector<qreal> relEnds(items.size());
    {
        qreal rel = 0;
        for (int i = 0; i < items.size(); ++i) {
            if (i) rel += kTagGap;
            if (caretOn && caretIndex == i) rel += 2 + kTagGap;
            rel += widths[i];
            relEnds[i] = rel;
        }
    }
    const qreal used = qMin(total, avail);
    m_contentW = total;
    m_viewW = used;
    m_scrollMax = qMax<qreal>(0, total - used);
    qreal off = 0;
    if (m_scrollMax > 0.5) {
        if (m_scrollAuto) {
            int anchor = items.size() - 1;
            if (editIndex >= 0) anchor = editIndex;
            else if (caretOn) anchor = caretIndex;
            else if (HasBlockSel())   /* 块选活动端（参照 XjsHostedLayout 的 anchor） */
                anchor = (selCaret == SelLo()) ? SelLo() : SelHi() - 1;
            const qreal right = relEnds.value(anchor, total);
            m_scroll = qMin(qMax<qreal>(right - used, 0), m_scrollMax);
        }
        m_scroll = qBound<qreal>(0, m_scroll, m_scrollMax);
        off = m_scroll;
    } else {
        m_scroll = 0;
    }

    const qreal left0 = L.editRect.left();
    qreal x = left0 - off;
    for (int i = 0; i < items.size(); ++i) {
        if (caretOn && caretIndex == i) {
            m_caretRect = QRectF(x, top + 2, 2, kTagH - 4);
            x += 2 + kTagGap;
        }
        QRectF r(x, top, widths[i], kTagH);
        m_rects.append(r);
        const bool ctl = CtlShown(i);
        const bool hasMenu = ctl && TagHasMenu(items[i]);
        const qreal ctlW = kTagCtlW + (hasMenu ? kTagMenuW : 0);
        const QRectF closeR = ctl ? QRectF(r.right() - kTagPad - 14, r.center().y() - 7, 14, 14)
                                  : QRectF();
        m_closeRects.append(closeR);
        m_menuRects.append(hasMenu ? QRectF(closeR.left() - kTagMenuW - 1, r.top() + 3,
                                            kTagMenuW, r.height() - 6)
                                   : QRectF());
        if (i == editIndex) {
            const qreal labW = fm.horizontalAdvance(LabelText(items[i], ctl));
            const qreal vx = r.left() + kTagPad + labW + 3;
            const qreal vw = qMax<qreal>(kTagMinTextW, r.right() - kTagPad - ctlW -
                                                          3 - vx);
            m_editValueRect = QRectF(vx, r.top() + 2, vw, r.height() - 4);
        }
        x += widths[i] + kTagGap;
    }
    /* 裁剪视口固定在输入区左缘：off 只把越界胶囊滚出去，不能把视口一起左移，
       否则窄窗会把胶囊画到菜单/标题栏上（参照现有版 g_hostedRegion）。 */
    m_region = QRectF(left0, top - 2, used, kTagH + 4);
    m_tailRect = QRectF(left0 + used + kTagGap, L.editRect.top(),
                        qMax<qreal>(0, L.editRect.right() - (left0 + used + kTagGap)),
                        L.editRect.height());
    L.editRect = Editing() ? m_editValueRect : m_tailRect;

    /* 溢出时在搜索框底缘画 4px 横条（比胶囊低 1px，不抢胶囊命中）。
       内容/视口/偏移都在本函数现算，滚动条只是同一份布局的读数。
       轨道铺满搜索框整个底宽（含两端圆角段）；绘制侧按搜索框圆角轮廓裁剪，
       两端沿圆角弧线收口 —— 既不内缩留空，也不画出圆角外。 */
    m_scrollTrack = QRectF();
    m_scrollThumb = QRectF();
    if (ScrollVisible()) {
        const qreal trackL = L.searchBox.left();
        const qreal trackR = L.searchBox.right();
        const qreal trackW = qMax<qreal>(1, trackR - trackL);
        m_scrollTrack = QRectF(trackL, L.searchBox.bottom() - 4, trackW, 4);
        const qreal thumbW = qMin<qreal>(trackW, qMax<qreal>(18, trackW * m_viewW / m_contentW));
        m_scrollThumb = QRectF(trackL + (trackW - thumbW) * (m_scroll / m_scrollMax),
                               m_scrollTrack.top(), thumbW, m_scrollTrack.height());
    }
}

void TagStrip::Render(QPainter& p, const Layout& L, const Skin& s, const QString& editText,
                      bool chainSel, bool caretOn) const {
    if (items.isEmpty() || m_region.width() <= 0) return;
    QFont f = TagFont();
    const QFontMetricsF fm(f);
    p.save();
    /* 参照 XjsHostedRender：只按整条视口裁剪，不对单颗再削 1px —— 内层裁剪会把圆角两端
       连带切成直边（用户截图：胶囊左端首字与右端 × 都像压在切边上）。 */
    p.setClipRect(m_region.adjusted(-1, -1, 1, 1));
    for (int i = 0; i < items.size() && i < m_rects.size(); ++i) {
        const InputTag& t = items[i];
        const QRectF r = m_rects[i];
        if (r.right() < m_region.left() || r.left() > m_region.right()) continue;
        /* 像素对齐再画：参照 XjsHostedRender 的 floor/ceil，圆角与 1px 描边才不会落在半像素列上。
           底色、描边、文字、控制件共用这一份对齐矩形。 */
        const QRectF a(std::floor(r.left()), std::floor(r.top()),
                       std::ceil(r.right()) - std::floor(r.left()),
                       std::ceil(r.bottom()) - std::floor(r.top()));
        p.save();
        p.setPen(Qt::NoPen);
        p.setBrush(s.accentSoft);
        p.drawRoundedRect(a, kTagRadius, kTagRadius);
        const bool selected = chainSel || (HasBlockSel() && i >= SelLo() && i < SelHi());
        if (selected) {
            QColor sb = s.accent;
            sb.setAlphaF(0.30f);
            p.setBrush(sb);
            p.drawRoundedRect(a, kTagRadius, kTagRadius);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(s.accent, 1));
            p.drawRoundedRect(a.adjusted(0.5, 0.5, -0.5, -0.5), kTagRadius, kTagRadius);
        }
        const bool itemHov = (i == hoverIndex);
        if (itemHov || i == editIndex) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(s.accent, 1));
            p.drawRoundedRect(a.adjusted(0.5, 0.5, -0.5, -0.5), kTagRadius, kTagRadius);
        }
        const bool ctlOn = CtlShown(i);
        const qreal ctlW = ctlOn
                               ? kTagCtlW + (!m_menuRects.value(i).isEmpty() ? kTagMenuW : 0)
                               : 0;
        const QString label = LabelText(t, ctlOn);
        const qreal labW = fm.horizontalAdvance(label);
        const qreal tx = a.left() + kTagPad;
        /* 前缀文字右界 = 控制件左缘 / 编辑值区左缘（与参照 XjsHostedRender 的 txtBox 同口径），
           超长前缀在界内裁切，不压 ∨/×，也不画出胶囊。 */
        qreal txtR = a.right() - kTagPad;
        if (i == editIndex) {
            if (!m_editValueRect.isEmpty()) txtR = m_editValueRect.left() - 2;
        } else if (!m_menuRects.value(i).isEmpty()) {
            txtR = m_menuRects[i].left() - 2;
        } else if (!m_closeRects.value(i).isEmpty()) {
            txtR = m_closeRects[i].left() - 2;
        }
        const qreal labMax = qMax<qreal>(0, txtR - tx);
        p.setFont(f);
        if (!label.isEmpty() && labMax > 0) {
            p.setPen(s.accent);
            p.save();
            p.setClipRect(QRectF(tx, a.top(), labMax, a.height()), Qt::IntersectClip);
            p.drawText(QRectF(tx, a.top(), labW + 1, a.height()),
                       Qt::AlignLeft | Qt::AlignVCenter, label);
            p.restore();
        }
        if (i == editIndex) {
            /* 值区淡底 + 值由输入框画（光标/选区/IME 都在那一套里） */
            QColor fb = s.accent;
            fb.setAlphaF(0.15f);
            p.fillRect(QRectF(m_editValueRect.left() - 2, a.top() + 2,
                              m_editValueRect.width() + 4, a.height() - 4), fb);
        } else {
            const QString val = DisplayText(t);
            /* 模式/字面量胶囊无前缀，整颗走强调色（参照 XjsHostedRender 的 accent 分支）；
               有前缀的档值段用正文色，读不懂/字段未开才红字。 */
            const QRectF vr(tx + labW + (labW > 0 ? 2 : 0), a.top(),
                            a.right() - kTagPad - ctlW - (tx + labW + 2), a.height());
            if (vr.width() > 0) {
                const QString shown = fm.elidedText(val, Qt::ElideRight, vr.width());
                p.setPen((t.bad || t.fieldOff) ? s.err : (labW > 0 ? s.text : s.accent));
                p.drawText(vr, Qt::AlignLeft | Qt::AlignVCenter, shown);
            }
        }
        const QRectF mb = m_menuRects.value(i);
        if (!mb.isEmpty()) {
            /* ∨：尾部“这里有清单”的折角，悬停/编辑才摆出来（悬停 ∨ 给一档圆底） */
            const QPointF c(mb.center().x(), a.center().y());
            if (itemHov && hoverPart == 2) {
                QColor hb(0, 0, 0);
                hb.setAlphaF(0.14f);
                p.setPen(Qt::NoPen);
                p.setBrush(hb);
                p.drawEllipse(c, 7.0, 7.0);
            }
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(s.accent, 1.24));
            p.drawLine(QPointF(c.x() - 2.75, c.y() - 1.4), QPointF(c.x(), c.y() + 1.4));
            p.drawLine(QPointF(c.x(), c.y() + 1.4), QPointF(c.x() + 2.75, c.y() - 1.4));
        }
        const QRectF cb = m_closeRects.value(i);
        if (!cb.isEmpty()) {
            const QPointF c(cb.center().x(), a.center().y());
            const bool xHov = itemHov && hoverPart == 3;
            if (xHov) {
                QColor rf = s.err;
                rf.setAlphaF(0.18f);
                p.setPen(Qt::NoPen);
                p.setBrush(rf);
                p.drawEllipse(c, 7.0, 7.0);
            }
            QColor xc = xHov ? s.err : s.accent;
            if (!xHov) xc.setAlphaF(xc.alphaF() * 0.65f);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(xc, 1.1));
            p.drawLine(QPointF(c.x() - 2.5, c.y() - 2.5), QPointF(c.x() + 2.5, c.y() + 2.5));
            p.drawLine(QPointF(c.x() + 2.5, c.y() - 2.5), QPointF(c.x() - 2.5, c.y() + 2.5));
        }
        p.restore();
    }
    if (InCaretMode() && caretOn && !m_caretRect.isEmpty()) {
        const QRectF cr(std::floor(m_caretRect.left()), std::floor(m_caretRect.top()),
                        qMax<qreal>(2, m_caretRect.width()),
                        std::ceil(m_caretRect.bottom()) - std::floor(m_caretRect.top()));
        p.fillRect(cr, s.accent);
    }
    p.restore();
    if (ScrollVisible()) {
        /* 底部细横条：轨道低对比，thumb 常态 textFaint，悬停/拖动提亮。
           4px 高，与分类栏/侧栏的细条同一套皮肤色，不额外造色。
           搜索框是圆角框：横条按圆角内缘（与外框同心、半径减半个描边）求交后填充，
           轨道/thumb 铺满整宽、两端顺着圆角弧线收口，圆角处不留空也不越界。 */
        QPainterPath boxPath;
        const qreal innerR = dims::kSearchRadius - 0.5;
        boxPath.addRoundedRect(L.searchBox.adjusted(0.5, 0.5, -0.5, -0.5), innerR, innerR);
        QPainterPath trackPath;
        trackPath.addRoundedRect(m_scrollTrack, 2.0, 2.0);
        p.setPen(Qt::NoPen);
        p.fillPath(trackPath.intersected(boxPath), s.border);
        QPainterPath thumbPath;
        thumbPath.addRoundedRect(m_scrollThumb, 2.0, 2.0);
        p.fillPath(thumbPath.intersected(boxPath),
                   (scrollHover || m_scrollDrag) ? s.textDim : s.textFaint);
    }
    (void)editText;
}

bool TagStrip::ScrollHoverAt(const QPointF& pt) const {
    return ScrollVisible() && m_scrollTrack.adjusted(0, 0, 0, 1).contains(pt);
}

bool TagStrip::ScrollPress(const QPointF& pt) {
    if (!ScrollHoverAt(pt)) return false;
    scrollHover = true;
    m_scrollAuto = false;
    if (m_scrollThumb.contains(pt)) {
        m_scrollDrag = true;
        m_scrollGrabX = pt.x() - m_scrollThumb.left();
    } else {
        const int dir = pt.x() < m_scrollThumb.center().x() ? -1 : 1;
        ScrollBy(dir * m_viewW * 0.8);
    }
    return true;
}

void TagStrip::ScrollDragTo(const QPointF& pt) {
    if (!m_scrollDrag) return;
    const qreal denom = m_scrollTrack.width() - m_scrollThumb.width();
    if (denom <= 0) return;
    m_scrollAuto = false;
    m_scroll = qBound<qreal>(0, (pt.x() - m_scrollGrabX - m_scrollTrack.left()) /
                                    denom * m_scrollMax,
                             m_scrollMax);
}

void TagStrip::ScrollRelease() {
    m_scrollDrag = false;
}

void TagStrip::ScrollBy(qreal dx) {
    if (!ScrollVisible()) return;
    m_scrollAuto = false;
    m_scroll = qBound<qreal>(0, m_scroll + dx, m_scrollMax);
}

int TagStrip::HitTest(const QPointF& pt, bool* closeHit) const {
    if (closeHit) *closeHit = false;
    if (!m_region.contains(pt)) return -1;
    for (int i = 0; i < m_rects.size(); ++i) {
        if (!m_rects[i].contains(pt)) continue;
        if (closeHit && !m_closeRects.value(i).isEmpty() && m_closeRects[i].contains(pt)) {
            *closeHit = true;
        }
        return i;
    }
    return -1;
}

int TagStrip::PartAt(const QPointF& pt) const {
    if (!m_region.contains(pt)) return -1;
    for (int i = 0; i < m_rects.size(); ++i) {
        if (!m_rects[i].contains(pt)) continue;
        if (!m_menuRects.value(i).isEmpty() && m_menuRects[i].contains(pt))
            return DimHasOptions(items[i].dim) ? 2 : 0;   /* 多来源模式 ▾ 只走悬停菜单，点击不算 ∨ */
        if (!m_closeRects.value(i).isEmpty() && m_closeRects[i].contains(pt)) return 3;
        return 0;
    }
    return -1;
}

bool TagStrip::TakeTrailingOpen(QString& text) {
    /* 输入侧 `@` 与全角 `＠` 同样认（参照 XjsIsTagMark / XjsAtTriggerAt） */
    auto tagMark = [](QChar c) { return c == QLatin1Char('@') || c == QChar(0xFF20); };
    int at = -1;
    for (int i = text.size() - 1; i >= 0; --i)
        if (tagMark(text.at(i))) { at = i; break; }
    if (at < 0) return false;
    if (at > 0 && !text.at(at - 1).isSpace()) return false;
    QString spec = text.mid(at + 1);
    if (spec.endsWith(QLatin1Char(':')) || spec.endsWith(QChar(0xFF1A))) spec.chop(1);
    bool hasMark = false;
    for (const QChar c : spec)
        if (tagMark(c)) { hasMark = true; break; }
    if (spec.isEmpty() || hasMark || spec.contains(QLatin1Char(':')) ||
        spec.contains(QChar(0xFF1A)))
        return false;
    const TagDef* d = TagDefByAlias(spec);
    if (d) {
        text = text.left(at);
        if (d->dim == TD_CHART) {
            /* `@图表:` 就地展开成新胶囊时也替换旧图表胶囊，保持全局唯一 */
            for (int i = items.size() - 1; i >= 0; --i)
                if (items[i].dim == TD_CHART) Remove(i);
        }
        Add(d->dim, QString());
        OpenEdit(items.size() - 1, text);
        return true;
    }
    HostedTagInfo ht;
    if (!g_tagsPluginSource || !g_tagsPluginSource->HostedTagByAlias(spec, &ht)) return false;
    text = text.left(at);
    AddPluginTag(ht.pluginId, ht.key, ht.label, ht.defaultValue, ht.callable, false,
                 ht.history, ht.cache,
                 ht.callable || !ht.options.isEmpty() || !ht.altKeys.isEmpty());
    OpenEdit(items.size() - 1, text);
    return true;
}

bool TagStrip::CommitInline(QString& text, bool expandAi) {
    bool changed = false;
    int scan = 0;
    /* 链尾普通词按参照 `XjsJoinWords(cuts.pre, cuts.gap, cuts.post)` 收：切掉的 `@档:值` 两侧
       散落的空白逐段 trim、单空格拼回。旧写法只 `remove(at, used-at)`，`@分类:视频 @扩展名:图片`
       会剩一个纯空格当尾词 —— 框看着是空的，占位提示却被判成"有字"不显示，全选删链后空格还在。 */
    QStringList tailParts;
    int aiAt = -1;   /* 整串 `@一句话:…` 落成胶囊后要立刻拆条件（与收口编辑同口径） */
    auto tagMark = [](QChar c) { return c == QLatin1Char('@') || c == QChar(0xFF20); };
    while (scan < text.size()) {
        int at = -1;
        for (int i = scan; i < text.size(); ++i)
            if (tagMark(text.at(i))) { at = i; break; }
        if (at < 0) break;
        if (at > 0 && !text.at(at - 1).isSpace()) { scan = at + 1; continue; }
        const int colon = [&] {
            for (int i = at + 1; i < text.size(); ++i) {
                if (text.at(i) == QLatin1Char(':') || text.at(i) == QChar(0xFF1A)) return i;
                if (text.at(i).isSpace() || tagMark(text.at(i))) return -1;
            }
            return -1;
        }();
        if (colon < 0) { scan = at + 1; continue; }
        const QString rawAlias = text.mid(at + 1, colon - at - 1);
        int pin = -1, tgt = -1, sortPin = -2;
        QString alias = rawAlias;
        /* 方括号节 = `[通配|正则(,目标)]`（人话形写回的同一形）；节里一个词都认不出就原样当别名 */
        if (alias.endsWith(QLatin1Char(']'))) {
            const int ob = alias.lastIndexOf(QLatin1Char('['));
            if (ob >= 0) {
                const QString inside = alias.mid(ob + 1, alias.size() - ob - 2);
                const QStringList parts = inside.split(QRegularExpression(QStringLiteral("[,，]")),
                                                       Qt::SkipEmptyParts);
                bool any = false;
                for (const QString& raw : parts) {
                    const QString w = raw.trimmed();
                    if (w == QStringLiteral("正则")) { pin = 1; any = true; }
                    else if (w == QStringLiteral("通配")) { pin = 0; any = true; }
                    else if (w == QStringLiteral("自动")) { tgt = TT_AUTO; any = true; }
                    else if (w == QStringLiteral("路径")) { tgt = TT_PATH; any = true; }
                    else if (w == QStringLiteral("完整文件名")) { tgt = TT_FULLNAME; any = true; }
                    else if (w == QStringLiteral("主文件名")) { tgt = TT_STEM; any = true; }
                    else if (w == QStringLiteral("扩展名")) { tgt = TT_EXT; any = true; }
                    else if (w == QStringLiteral("数量")) { sortPin = 0; any = true; }
                    else if (w == QStringLiteral("数量升")) { sortPin = 1; any = true; }
                }
                if (any) alias = alias.left(ob);
            }
        }
        const TagDef* d = TagDefByAlias(alias);
        HostedTagInfo ht;
        if (!d && (!g_tagsPluginSource || !g_tagsPluginSource->HostedTagByAlias(alias, &ht))) { scan = colon + 1; continue; }
        const bool pluginTag = (d == nullptr);
        int end = text.size();
        for (int i = colon + 1; i < text.size(); ++i) {
            if (tagMark(text.at(i)) && (i == 0 || text.at(i - 1).isSpace())) { end = i; break; }
        }
        QString val;
        int used = end;
        bool quotedVal = false;
        if (d && !d->spaceInValue) {
            /* 不吃空格的档：一颗只吃一个词，余下退回链尾（引号可把空格留在值里） */
            int i = colon + 1;
            while (i < end && text.at(i).isSpace()) ++i;
            if (i < end && (text.at(i) == QLatin1Char('"') || text.at(i) == QChar(0x201C))) {
                const QChar close = text.at(i) == QLatin1Char('"') ? QLatin1Char('"') : QChar(0x201D);
                int j = text.indexOf(close, i + 1);
                if (j > i && j < end) { val = text.mid(i + 1, j - i - 1); used = j + 1; quotedVal = true; }
            }
            if (val.isEmpty()) {
                int j = i;
                while (j < end && !text.at(j).isSpace()) ++j;
                val = text.mid(i, j - i);
                used = j;
            }
        } else {
            val = text.mid(colon + 1, end - colon - 1);
        }
        val = val.trimmed();
        /* 吃空格的档（时间/路径/SQL/文件名…）在链尾没有下一颗 `@` 时会把整段尾词都吞进值里：
           `@修改时间:昨天 报告` 变成值“昨天 报告”、搜索词空。这里只在“整段值读不懂、第一个词
           读得懂”时把后面的词退回链尾；路径这类整段合法的值保持原样，引号值也不拆。 */
        if (!quotedVal && d && val.contains(QLatin1Char(' '))) {
            int w = colon + 1;
            while (w < used && !text.at(w).isSpace()) ++w;
            const QString first = text.mid(colon + 1, w - colon - 1).trimmed();
            if (!first.isEmpty() && TagValueBad(d->dim, val) && !TagValueBad(d->dim, first)) {
                val = first;
                used = w;
            }
        }
        if (d && d->dim == TD_PATH && !quotedVal) {
            int pathEnd = end;
            const QString pathVal = TagTakePathValue(text, colon + 1, end, &pathEnd);
            if (pathEnd < end) { val = pathVal; used = pathEnd; }
        }
        /* 引号只在不吃空格的档里是语法引用；吃空格的档（文件名正则/路径/时间…）引号是值本身 */
        if (d && !d->spaceInValue && val.size() >= 2 &&
            ((val.startsWith(QLatin1Char('"')) && val.endsWith(QLatin1Char('"'))) ||
             (val.startsWith(QChar(0x201C)) && val.endsWith(QChar(0x201D)))))
            val = val.mid(1, val.size() - 2);
        /* 这一颗之前的文字 = 链尾词（参照 cuts.pre / cuts.gap）：先收进 tailParts，再连这一颗一起
           从框内文字里删掉，删段就不留下拼接空隙 */
        const QString pre = text.left(at);
        if (!pre.trimmed().isEmpty()) tailParts << pre.trimmed();
        if (pluginTag) {
            AddPluginTag(ht.pluginId, ht.key, ht.label, val, ht.callable, false,
                         ht.history, ht.cache,
                         ht.callable || !ht.options.isEmpty() || !ht.altKeys.isEmpty());
        } else {
            if (d->dim == TD_CHART) {
                /* 图表胶囊只保留一颗：新输入的 @图表:脚本 覆盖旧胶囊，避免多颗时宿主只认第一颗 */
                for (int i = items.size() - 1; i >= 0; --i)
                    if (items[i].dim == TD_CHART) Remove(i);
            }
            Add(d->dim, val);
            if (d->dim == TD_AI && aiAt < 0) aiAt = items.size() - 1;
            if (pin >= 0 && TagAcceptsMatch(d->dim)) items.last().match = pin;
            if (tgt >= 0 && TagAcceptsTarget(d->dim)) items.last().target = tgt;
            if (sortPin >= 0 && d->dim == TD_STAT) items.last().sort = sortPin;
        }
        text.remove(0, used);   /* used 是绝对下标：前缀已经进了 tailParts */
        changed = true;
        scan = 0;
    }
    if (changed) {
        if (!text.trimmed().isEmpty()) tailParts << text.trimmed();   /* 最后一颗之后 = cuts.post */
        text = tailParts.join(QLatin1Char(' '));
    }
    if (aiAt >= 0 && expandAi) {
        const bool any = ExpandSentenceTag(*this, aiAt);
        items[aiAt].bad = !any && !items[aiAt].value.isEmpty();
        changed = true;
    }
    return changed;
}

void TagStrip::OpenEdit(int index, const QString& tailText) {
    if (index < 0 || index >= items.size()) return;
    stash = tailText;
    editOriginal = items[index].value;
    editDisplay = items[index].display;
    editDisplayLabel = items[index].displayLabel;
    editIndex = index;
    aiToastPending = false;   /* 新一轮编辑不继承上一轮收口的提示 */
    selAnchor = selCaret = -1;
    caretIndex = -1;
    m_scrollAuto = true;      /* 编辑权落到哪颗，条带就回到哪颗 */
}

/* 链指纹：只收**参与查询**的字段（档/值/匹配方式/目标/排序钉/插件寻址），用来在收口
   时判断“这条链到底变没变”。参照 XjsHostedEditClose 的 same 早退：值没变就不重建链，
   调用方也不会把同一条查询再提交一次（引擎会清结果再回填，列表会闪一下）。 */
static QString ChainKeyOf(const QVector<InputTag>& items) {
    QString k;
    k.reserve(items.size() * 32);
    for (const InputTag& t : items) {
        k += QString::number(t.dim);
        k += QLatin1Char('\x1f');
        k += t.value;
        k += QLatin1Char('\x1f');
        k += QString::number(t.match);
        k += QLatin1Char('\x1f');
        k += QString::number(t.target);
        k += QLatin1Char('\x1f');
        k += QString::number(t.sort);
        k += QLatin1Char('\x1f');
        k += QString::number(t.modeActive);
        k += QLatin1Char('\x1f');
        for (const TagModeSource& src : t.modeSources) {
            k += src.plugin ? QStringLiteral("p") : QStringLiteral("c");
            k += src.customId;
            k += QLatin1Char('\x1d');
            k += src.pluginId;
            k += QLatin1Char('\x1d');
            k += src.modeId;
            k += QLatin1Char('\x1c');
        }
        k += QLatin1Char('\x1f');
        k += t.pluginId;
        k += QLatin1Char('\x1f');
        k += t.tagId;
        k += QLatin1Char('\x1f');
        k += t.literal ? QStringLiteral("1") : QStringLiteral("0");
        k += QLatin1Char('\x1f');
        k += QString::number(t.litMode);
        k += QLatin1Char('\x1f');
        k += t.litWord;
        k += QLatin1Char('\x1e');
    }
    return k;
}

bool TagStrip::CloseEdit(const QString& editedText, bool cancel) {
    if (!Editing()) return false;
    const int idx = editIndex;
    const bool wasAi = items[idx].dim == TD_AI;
    const QString beforeKey = ChainKeyOf(items);
    if (cancel) {
        items[idx].value = editOriginal;
        items[idx].display = editDisplay;
        items[idx].displayLabel = editDisplayLabel;
    } else {
        int end = 0;
        items[idx].value = TagTakeInlineValue(items[idx].dim, editedText, 0, editedText.size(), &end);
        if (items[idx].value == editOriginal) {
            items[idx].display = editDisplay;
            items[idx].displayLabel = editDisplayLabel;
        } else {
            TagClearDisplayOverride(items[idx]);
        }
        const QString rest = editedText.mid(end).trimmed();
        if (!rest.isEmpty()) {
            const QString st = stash.trimmed();
            stash = st.isEmpty() ? rest : (st + QLatin1Char(' ') + rest);
        }
    }
    if (items[idx].dim == TD_PLUGIN) {
        const QString v = items[idx].value.trimmed();
        QString ty, q;
        const bool ok = TagPluginResolve(items[idx], &ty, &q);
        items[idx].bad = !v.isEmpty() && !ok;
        items[idx].resolvedValue = v;
        items[idx].resolvedType = ty;
        items[idx].resolvedQuery = q;
    } else if (items[idx].dim != TD_AI) {
        items[idx].bad = TagValueBad(items[idx].dim, items[idx].value);
    }
    editIndex = -1;
    editOriginal.clear();
    editDisplay.clear();
    editDisplayLabel.clear();
    aiToastPending = false;
    m_scrollAuto = true;   /* 收口后值宽可能变了，回到刚编的那颗 */
    /* 值收口 = 记一条该档输入历史（参照 XjsTagHistRemember；AI 句、自定义模式与读不懂的值不入档） */
    if (!cancel && !wasAi && items[idx].dim != TD_CMODE &&
        !items[idx].value.isEmpty() && !items[idx].bad)
        TagHistoryRemember(items[idx], items[idx].value,
                           TagEffectiveMatch(items[idx], hostMode));
    if (!cancel && items[idx].dim == TD_PLUGIN) SavePluginTagHistory(&App::Get());
    if (wasAi) {
        /* 一句话档：确认与取消都要按**当前（恢复后的）句子**重建生成物。
           实时打字期链上已经是新句子的条件，Esc 若不重建，屏幕上会留下被放弃的那版。 */
        if (!items[idx].value.isEmpty()) {
            if (!ExpandSentenceTag(*this, idx)) {
                items[idx].bad = true;
                aiToastPending = true;
            } else {
                items[idx].bad = false;
            }
        } else {
            /* 一句话值被清空 = 它生成的条件不再成立，必须一起撤掉；
               否则 AI 胶囊已空，后面的旧生成物还在继续过滤。 */
            while (items.size() > idx + 1) Remove(items.size() - 1);
            aiGenText.clear();
            aiGenOk = true;
            aiError.clear();
            aiKind = 0;
            items[idx].bad = false;
        }
    }
    /* 链指纹比对收口：值没变（含 Cancel 回到原值、一句话同句早退）就是“没变”，
       调用方据此跳过重搜 —— 同一条查询重提一次会让引擎清结果再回填，列表闪一下。 */
    return beforeKey != ChainKeyOf(items);
}

bool TagStrip::StepValueEdit(const QString& editedText, QString* outTail) {
    if (!Editing()) return false;
    const int idx = editIndex;
    const int dim = items[idx].dim;
    int end = 0;
    const QString val = TagTakeInlineValue(dim, editedText, 0, editedText.size(), &end);
    const QString rest = editedText.mid(end).trimmed();
    items[idx].value = val;
    if (val == editOriginal) {
        items[idx].display = editDisplay;
        items[idx].displayLabel = editDisplayLabel;
    } else {
        TagClearDisplayOverride(items[idx]);
    }
    if (dim == TD_PLUGIN) {
        const QString v = val.trimmed();
        QString ty, q;
        const bool ok = TagPluginResolve(items[idx], &ty, &q);
        items[idx].bad = !v.isEmpty() && !ok;
        items[idx].resolvedValue = v;
        items[idx].resolvedType = ty;
        items[idx].resolvedQuery = q;
    } else if (dim != TD_AI) {
        items[idx].bad = TagValueBad(dim, val);
    }
    if (rest.isEmpty()) return false;
    const QString st = stash.trimmed();
    const QString tail = st.isEmpty() ? rest : (st + QLatin1Char(' ') + rest);
    stash = tail;
    if (dim == TD_PLUGIN) {
        if (!val.isEmpty() && !items[idx].bad) {
            TagHistoryRemember(items[idx], val, TagEffectiveMatch(items[idx], hostMode));
            SavePluginTagHistory(&App::Get());
        }
    } else if (dim != TD_AI && dim != TD_CMODE && !val.isEmpty() && !items[idx].bad) {
        TagHistoryRemember(dim, val, TagEffectiveMatch(items[idx], hostMode));
    }
    editIndex = -1;
    editOriginal.clear();
    editDisplay.clear();
    editDisplayLabel.clear();
    aiToastPending = false;
    m_scrollAuto = true;
    if (outTail) *outTail = tail;
    return true;
}

void TagStrip::Add(int dim, const QString& value, bool generated) {
    InputTag t;
    t.dim = dim;
    t.value = value;
    t.generated = generated;
    t.bad = dim != TD_AI && TagValueBad(dim, t.value);    if (dim == TD_AI) {
        aiGenText.clear();   /* 新的一句话没有“已生成”缓存，下一次 Expand 必须重建 */
        aiGenOk = true;
    }
    items.append(t);
    SelReset();
    m_scrollAuto = true;   /* 新胶囊 = 条带回链尾 */
}

bool TagStrip::AddModeByName(const QString& rawName, const QString& winName) {
    const QString word = rawName.trimmed();
    if (word.isEmpty()) return false;
    SelReset();   /* 建/刷新标签 = 链形状变了，块选作废（参照 XjsHostedWordAsTag） */
    QVector<TagModeSource> sources;
    for (const CustomMode& cm : App::Get().customModes) {
        if (cm.id.startsWith(QStringLiteral("p:"))) continue;   /* 运行时插件模式由插件视图覆盖 */
        if (!CustomModeApplies(cm, winName)) continue;
        if (cm.type == QStringLiteral("lua-exec")) continue;
        if (cm.name.trimmed().compare(word, Qt::CaseInsensitive) != 0) continue;
        TagModeSource src;
        src.plugin = false;
        src.customId = cm.id;
        if (!sources.contains(src)) sources.append(src);
    }
    if (g_tagsPluginSource) {
        for (const PluginModeInfo& pm : g_tagsPluginSource->SearchModes()) {
            if (pm.takeover()) continue;   /* 接管型不进多重链（参照 XjsHostedWordAsTag） */
            if (pm.type == QStringLiteral("lua-exec")) continue;
            if (pm.name.trimmed().compare(word, Qt::CaseInsensitive) != 0) continue;
            TagModeSource src;
            src.plugin = true;
            src.pluginId = pm.pluginId;
            src.modeId = pm.modeId;
            if (!sources.contains(src)) sources.append(src);
        }
    }
    if (sources.isEmpty()) return false;
    int at = -1;
    for (int i = 0; i < items.size(); ++i) {
        if (items[i].dim == TD_CMODE &&
            items[i].value.trimmed().compare(word, Qt::CaseInsensitive) == 0) {
            at = i;
            break;
        }
    }
    if (at < 0) {
        InputTag t;
        t.dim = TD_CMODE;
        t.value = word;
        t.modeSources = sources;
        t.modeActive = 0;
        items.append(t);
    } else {
        InputTag& t = items[at];
        TagModeSource prev;
        bool hasPrev = t.modeActive >= 0 && t.modeActive < t.modeSources.size();
        if (hasPrev) prev = t.modeSources.at(t.modeActive);
        t.modeSources = sources;
        t.modeActive = 0;
        if (hasPrev) {
            for (int s = 0; s < sources.size(); ++s) {
                if (sources[s] == prev) { t.modeActive = s; break; }
            }
        }
    }
    m_scrollAuto = true;
    return true;
}

bool TagStrip::PruneModeSources(const QString& winName) {
    bool changed = false;
    for (InputTag& t : items) {
        if (t.dim != TD_CMODE) continue;
        TagModeSource active;
        const bool hasActive = t.modeActive >= 0 && t.modeActive < t.modeSources.size();
        if (hasActive) active = t.modeSources.at(t.modeActive);
        bool itemChanged = false;
        for (int s = t.modeSources.size() - 1; s >= 0; --s) {
            if (TagModeSourceApplies(t.modeSources.at(s), winName)) continue;
            t.modeSources.remove(s);
            itemChanged = true;
        }
        if (!itemChanged) continue;
        changed = true;
        t.modeActive = 0;
        if (hasActive) {
            for (int s = 0; s < t.modeSources.size(); ++s) {
                if (t.modeSources[s] == active) { t.modeActive = s; break; }
            }
        }
    }
    return changed;
}

void TagStrip::AddPluginTag(const QString& pluginId, const QString& tagId, const QString& label,
                            const QString& value, bool callable, bool generated,
                            bool historyDecl, bool cacheDecl, bool hasPresets) {
    InputTag t;
    t.dim = TD_PLUGIN;
    t.pluginId = pluginId;
    t.tagId = tagId;
    t.label = label;
    t.value = value;
    t.generated = generated;
    t.callable = callable;
    t.historyDecl = historyDecl;
    t.cacheDecl = cacheDecl;
    t.hasPresets = hasPresets;
    t.bad = !callable;   /* 没导出 OnTagRequest = 只能显示前缀；值无法翻成查询 */
    items.append(t);
    SelReset();
    m_scrollAuto = true;
}

void TagStrip::Remove(int index) {
    if (index < 0 || index >= items.size()) return;
    if (items[index].dim == TD_AI) {
        aiError.clear();
        aiKind = 0;
        aiToastPending = false;
        aiGenText.clear();
        aiGenOk = true;
    }
    items.remove(index);
    if (editIndex == index) {
        editIndex = -1;
        editOriginal.clear();
        editDisplay.clear();
        editDisplayLabel.clear();
    } else if (editIndex > index) --editIndex;
    if (hoverIndex == index) { hoverIndex = -1; hoverClose = false; hoverPart = -1; }
    else if (hoverIndex > index) --hoverIndex;
    SelReset();
    m_scrollAuto = true;
}

void TagStrip::Clear() {
    items.clear();
    editIndex = -1;
    hoverIndex = -1;
    hoverClose = false;
    hoverPart = -1;
    scrollHover = false;
    selAnchor = selCaret = -1;
    caretIndex = -1;
    stash.clear();
    editOriginal.clear();
    editDisplay.clear();
    editDisplayLabel.clear();
    aiError.clear();
    aiKind = 0;
    aiToastPending = false;
    aiGenText.clear();
    aiGenOk = true;
    m_rects.clear();
    m_closeRects.clear();
    m_region = QRectF();
    m_editValueRect = QRectF();
    m_caretRect = QRectF();
    m_tailRect = QRectF();
    m_contentW = 0;
    m_viewW = 0;
    m_scrollMax = 0;
    m_scroll = 0;
    m_scrollAuto = true;
    m_scrollDrag = false;
    m_scrollGrabX = 0;
    m_scrollTrack = QRectF();
    m_scrollThumb = QRectF();
}

bool TagStrip::HasBlockSel() const {
    return selAnchor >= 0 && selCaret >= 0 && SelLo() < SelHi();
}
int TagStrip::SelLo() const { return qMin(selAnchor, selCaret); }
int TagStrip::SelHi() const { return qMax(selAnchor, selCaret); }
void TagStrip::SelReset() { selAnchor = selCaret = -1; caretIndex = -1; }
void TagStrip::SelApply(int anchor, int caret) {
    const int n = items.size();
    selAnchor = qBound(0, anchor, n);
    selCaret = qBound(0, caret, n);
    caretIndex = -1;
    m_scrollAuto = true;   /* 块选活动端要跟到可见处（拖选期间不重排 = 视口冻结） */
}
void TagStrip::EnterCaret(int index) {
    if (items.isEmpty()) { caretIndex = -1; return; }
    selAnchor = selCaret = -1;
    editIndex = -1;
    caretIndex = qBound(0, index, items.size() - 1);
    m_scrollAuto = true;
}

void TagStrip::RemoveRange(int lo, int hi) {
    lo = qBound(0, lo, items.size());
    hi = qBound(lo, hi, items.size());
    if (lo >= hi) return;
    for (int i = hi - 1; i >= lo; --i) Remove(i);
    SelReset();
}

QString TagStrip::ChainTextRange(int lo, int hi) const {
    lo = qBound(0, lo, items.size());
    hi = qBound(lo, hi, items.size());
    QStringList parts;
    for (int i = lo; i < hi; ++i) {
        const InputTag& t = items[i];
        if (t.literal) {   /* URL ms= 字面量段：记账文本就是裸值，回填时按当前模式再建胶囊 */
            parts << t.value;
            continue;
        }
        if (t.dim == TD_CMODE) {   /* 模式胶囊的人话形 = `@模式名`（回填时再转回胶囊） */
            parts << QStringLiteral("@") + t.value;
            continue;
        }
        const TagDef* d = TagDefOf(t.dim);
        const QString alias = (t.dim == TD_PLUGIN && !t.label.isEmpty())
                                  ? t.label
                                  : (d && d->aliases ? QString::fromUtf8(d->aliases[0]) : QStringLiteral("条件"));
        QString pin;
        {
            QStringList marks;
            if (t.match >= 0 && TagAcceptsMatch(t.dim))
                marks << (t.match == 1 ? QStringLiteral("正则") : QStringLiteral("通配"));
            /* 记账文本只写**用户钉过且与默认不同**的目标（没钉 = 跟随档默认，不替用户写死） */
            if (TagAcceptsTarget(t.dim) && t.target >= 0 &&
                t.target != TagTargetDefault(t.dim, t.match))
                marks << TagTargetWord(t.target);
            /* 统计排序钉用数据串记账：`数量` = 多到少，`数量升` = 少到多 */
            if (t.dim == TD_STAT && t.sort >= 0)
                marks << (t.sort ? QStringLiteral("数量升") : QStringLiteral("数量"));
            if (!marks.isEmpty()) pin = QStringLiteral("[") + marks.join(QStringLiteral(",")) + QStringLiteral("]");
        }
        QString val = t.value;
        if (d && !d->spaceInValue && val.contains(QLatin1Char(' ')))
            val = QLatin1Char('"') + val + QLatin1Char('"');
        parts << QStringLiteral("@") + alias + pin + QStringLiteral(":") + val;
    }
    return parts.join(QLatin1Char(' '));
}

QString TagStrip::ChainText(const QString& tail) const {
    const QString tags = ChainTextRange(0, items.size());
    /* 尾词排在胶囊之前：吃空格的档一颗值到链尾，尾词摆最后会被下一颗吞掉 */
    const QString t = tail.trimmed();
    if (t.isEmpty()) return tags;
    return tags.isEmpty() ? t : (t + QLatin1Char(' ') + tags);
}

bool TagStrip::ParseSingleText(const QString& raw, InputTag* out) {
    if (!out) return false;
    TagStrip tmp;                 /* 只在临时对象上建标签，绝不碰链 */
    QString text = raw;
    tmp.CommitInline(text, false);   /* @一句话 只落一颗，不在这里拆条件 */
    if (tmp.items.size() != 1 || !text.trimmed().isEmpty()) return false;
    const InputTag& t = tmp.items.first();
    if (t.value.trimmed().isEmpty()) return false;
    *out = t;
    return true;
}

QString TagStrip::QueryJson(int windowMode, const QString& tail, bool contentMode, QString* error) const {
    if (error) error->clear();
    QJsonArray stages;
    QString groupSql;
    /* 分组段必须吃“成员行”，不能排在排序段之前：`@分组:扩展名 @排序:大小 降序` 若按显示序先分组，
       后一段 `ORDER BY Size` 看到的是聚合表（只有 Ext/COUNT/SUM…），没有 Size 列，整链 0 组。
       所以分组恒排所有排序段之后；排序段之间仍按胶囊显示序，读正文仍恒排最后。 */
    QVector<QPair<int, QString>> lateSqls;
    QStringList contentSqls;   /* 读正文权重最低，恒排链尾 */
    auto addStage = [&](const QString& mode, const QString& word, const QString& target = QString()) {
        QJsonObject o;
        o.insert(QStringLiteral("搜索模式"), mode);
        o.insert(QStringLiteral("搜索词"), word);
        if (!target.isEmpty()) o.insert(QStringLiteral("匹配目标"), target);
        stages.append(o);
    };
    auto addSql = [&](const QString& sql) { addStage(QStringLiteral("SQL"), sql); };
    for (int ti = 0; ti < items.size(); ++ti) {
        const InputTag& t = items[ti];
        if (t.value.isEmpty() && t.dim != TD_TYPE) continue;
        /* 一句话只是容器（参照 XjsHostedTagChainWord：XDV_AI 段 lit=false 且无来源 = 不入链）：
           条件由它后面的生成物承担，它自己没有执行词 —— 走到下面的 TagMake 会拿着一颗空 litWord
           报“无法解析这个值「整句」”，把真正读不懂的那颗（比如排序段）说错 */
        if (t.dim == TD_AI) continue;
        if (t.fieldOff) {
            /* 参照 XjsHostedTagMake：字段没开 = 这条件不可执行，不参与查询；
               若整条链只剩它，宿主应报“索引未开启”而不是回落全量。 */
            if (error && error->isEmpty()) {
                const QString field = TagFieldName(t.dim, t.value);
                if (!field.isEmpty())
                    *error = Fmt(Tr(QStringLiteral("状态栏.胶囊查询错误.一句话字段")), {field});
            }
            continue;
        }
        const QString v = t.value.trimmed();
        if (v.isEmpty()) continue;
        if (t.dim == TD_CMODE) {
            if (t.modeActive < 0 || t.modeActive >= t.modeSources.size()) {
                if (error && error->isEmpty())
                    *error = Tr(QStringLiteral("状态栏.胶囊查询来源失效"));
                continue;
            }
            const TagModeSource& src = t.modeSources.at(t.modeActive);
            const TagModeSourceInfo info = TagResolveModeSource(src);
            if (!info.ok) {
                /* 来源被删/插件禁用：参照 XjsHostedTagQueryHint 报“来源失效”，不要静默变成空查询 */
                if (error && error->isEmpty())
                    *error = Tr(QStringLiteral("状态栏.胶囊查询来源失效"));
                continue;
            }
            if (info.type == QStringLiteral("lua-exec")) continue;   /* 执行型不进多重链 */
            if (src.plugin && info.tpl.isEmpty()) continue;          /* 接管型：这颗不进多重链 */
            const QString& type = info.type;
            const QString& tpl = info.tpl;
            /* SQL 模板自带 ORDER BY = 排序阶段，按显示序参与收尾段排序 */
            if (type == QStringLiteral("sql") &&
                tpl.contains(QStringLiteral("order by"), Qt::CaseInsensitive))
                lateSqls.append({ti, tpl});
            else
                addStage(CustomStageMode(type), tpl);
            continue;
        }
        if (t.dim == TD_PLUGIN) {
            /* 托管标签：常规路径已由 SyncTagFields 问过一轮；直接调用 QueryJson 的出口
               （复制查询语句等）没同步过就现问一次。 */
            if (t.pluginId.isEmpty() || t.tagId.isEmpty()) continue;
            QString type, query;
            if (t.resolvedValue == v) {
                type = t.resolvedType;
                query = t.resolvedQuery;
            } else if (!TagPluginResolve(t, &type, &query)) {
                continue;
            }
            if (query.isEmpty()) continue;
            if (type == QStringLiteral("sql")) addSql(query);
            else addStage(CustomStageMode(type), query);
            continue;
        }
        if (t.literal) {
            /* URL ms= 字面量段：执行词在 litWord，value 只负责显示名。
               SQL 单独走 addSql（ORDER BY 归收尾段）；Lua 过滤/执行都按 Lua 阶段；
               其余按该段模式名成独立阶段。litMode=-1 才跟随本窗模式。 */
            const QString word = t.litWord.isEmpty() ? v : t.litWord;
            if (word.isEmpty()) continue;
            int mode = t.litMode >= 0 ? t.litMode : windowMode;
            if (mode == 2) {
                if (word.contains(QStringLiteral("order by"), Qt::CaseInsensitive))
                    lateSqls.append({ti, word});
                else
                    addSql(word);
            } else if (mode == 3 || mode == 4) {
                addStage(CustomStageMode(QStringLiteral("lua")), word);
            } else {
                addStage(CustomStageMode(mode == 1 ? QStringLiteral("regex")
                                                   : QStringLiteral("wildcard")), word);
            }
            continue;
        }
        /* 其余档**只有一套语法**：值 → 执行词一律走自然语言模块的宿主适配
           （XjsNlTagMake）。界面层不再自己拼 TimeSql/SizeSql/GroupSql，手动胶囊与
           @一句话 生成的条件因此同形、同校验、同报错。 */
        const int xqd = XjsNlXqdOfTagDim(t.dim);
        if (!xqd) continue;
        XjsNlTagSpec spec;
        spec.match = t.match;
        spec.target = t.target;
        spec.sort = t.sort;
        if (t.dim == TD_NAME) {
            if (spec.match < 0) spec.match = windowMode;   /* 未钉 = 跟随本窗模式 */
            spec.target = TagTargetEffective(t);
        }
        XjsNlTagMake(spec, xqd, v.toStdWString());
        if (spec.fieldOff) continue;   /* 上面统一报过一次，这里只保证不进链 */
        const QString word = QString::fromStdWString(spec.litWord);
        if (word.isEmpty()) {
            /* 值读不懂 = 胶囊红字，不静默拼 SQL；同时把原因带出去给状态栏/悬停，
               避免空链被 StartSearch 当成“没有条件”回落全库。 */
            if (error && error->isEmpty()) *error = TagValueErrorText(t.dim, v);
            continue;
        }
        if (spec.litMode == XMODE_LUA) {
            QJsonObject o;
            o.insert(QStringLiteral("搜索模式"), QStringLiteral("Lua"));
            o.insert(QStringLiteral("搜索词"), word);
            std::wstring col;
            int asc = -1;
            if (XjsNlTagSortColumn(spec, &col, &asc) && !col.empty()) {
                o.insert(QStringLiteral("排序字段"), QString::fromStdWString(col));
                o.insert(QStringLiteral("排序升序"), asc == 1);
            }
            stages.append(o);
            continue;
        }
        if (t.dim == TD_GROUP) { groupSql = word; continue; }   /* 分组恒收链尾 */
        if (t.dim == TD_CONTENT) { contentSqls << word; continue; }
        if (t.dim == TD_SORT) { lateSqls.append({ti, word}); continue; }
        if (t.dim == TD_SQL || spec.litMode == XMODE_SQL) {
            if (word.contains(QStringLiteral("order by"), Qt::CaseInsensitive))
                lateSqls.append({ti, word});   /* ORDER BY = 只重排不过滤，收尾段按显示序 */
            else
                addSql(word);
            continue;
        }
        QString target;
        if (t.dim == TD_NAME || t.dim == TD_PATH) {
            const int eff = TagTargetEffective(t);
            if (eff != TT_AUTO) target = TagTargetWord(eff);
        }
        addStage(spec.litMode == XMODE_REGEX ? QStringLiteral("正则") : QStringLiteral("通配符"),
                 word, target);
    }
    if (!tail.trimmed().isEmpty()) {
        if (contentMode) {
            contentSqls << QStringLiteral("SELECT * FROM alltable WHERE FileContent LIKE ") + SqlLikeEscape(tail.trimmed());
        } else {
            /* 裸路径尾词统一收口: 多分隔符/正斜杠/~/ %VAR% 先归一化, 纯目录严格按子树通配 "目录\*" 执行
               (与 @路径: 胶囊同一语义, 不再按空格拆成普通关键词), 自带 * ? 的通配路径原样走通配符模式 */
            const QString normPath = XjsNormalizeAbsPath(tail);
            if (!normPath.isEmpty())
                addStage(QStringLiteral("通配符"), XjsPathFolderWord(normPath));
            else
                addStage(StageModeName(windowMode), tail.trimmed());
        }
    }
    std::stable_sort(lateSqls.begin(), lateSqls.end(),
                     [](const QPair<int, QString>& a, const QPair<int, QString>& b) {
                         return a.first < b.first;
                     });
    for (const auto& s : lateSqls) addSql(s.second);
    if (!groupSql.isEmpty()) addSql(groupSql);   /* 排序段全部跑完再分组，避免聚合表上再按文件列排序 */
    for (const QString& s : contentSqls) addSql(s);
    if (stages.isEmpty()) return QString();
    return QString::fromUtf8(QJsonDocument(stages).toJson(QJsonDocument::Compact));
}

/* ==================== @一句话：整句拆句（薄适配层） ==================== */
/* 界面层只做映射：自然语言模块给 XjsNlTagSpec{档,值,匹配方式,目标,排序钉}，
   这里翻成 InputTag 上链；语法、校验、最长前缀错误全在 核心/自然语言/ 与 xjs_nl_host.cpp。
   参照 XjsHostedAiRegenAt：一句话胶囊保留，生成物插在它后面；句子变了删掉它后面的所有胶囊，
   但不动搜索框内的文字（尾词/暂存 stash 由调用方持有，这里只改 items）。 */
bool ExpandSentenceTag(TagStrip& strip, int at) {
    if (at < 0 || at >= strip.items.size()) return false;
    const QString sentence = strip.items[at].value.trimmed();
    /* 同句不重建：值没变就不动链（每键都会走到这里，参照 g_aiGenText 缓存） */
    if (!sentence.isEmpty() && strip.aiGenText == sentence) return strip.aiGenOk;
    strip.aiError.clear();
    strip.aiKind = 0;
    while (strip.items.size() > at + 1) strip.Remove(strip.items.size() - 1);
    strip.aiGenText = sentence;
    if (sentence.isEmpty()) {
        if (at < strip.items.size()) strip.items[at].bad = false;
        strip.aiGenOk = true;
        return true;
    }

    XjsNlSentenceInfo si;
    XjsNlSentenceParse(sentence.toStdWString(), &si);

    QVector<InputTag> added;
    const auto sameValue = [](const InputTag& e, const InputTag& t) {
        const Qt::CaseSensitivity cs =
            t.dim == TD_PATH ? XjsPathCaseSensitivity() : Qt::CaseInsensitive;
        return e.dim == t.dim && e.target == t.target && e.value.compare(t.value, cs) == 0;
    };
    auto dupOf = [&](const InputTag& t) {
        for (int i = 0; i < at; ++i)
            if (sameValue(strip.items[i], t)) return true;
        for (const InputTag& e : added)
            if (sameValue(e, t)) return true;
        return false;
    };

    bool anySpec = false;
    for (const XjsNlTagSpec& spec : si.tags) {
        const int dim = XjsNlTagDimOfXqd(spec.dim);
        if (!dim || dim == TD_AI) continue;
        anySpec = true;
        InputTag t;
        t.dim = dim;
        t.value = QString::fromStdWString(spec.value);
        t.generated = true;
        t.match = spec.match;
        t.target = spec.target;
        t.sort = spec.sort;
        t.fieldOff = spec.fieldOff;
        t.display = QString::fromStdWString(spec.display);
        t.displayLabel = QString::fromStdWString(spec.displayLabel);
        t.bad = !spec.fieldOff && spec.litWord.empty();
        if (dupOf(t)) continue;
        t.bad = t.bad || TagValueBad(t.dim, t.value);
        strip.items.append(t);
        added.append(t);
    }
    /* 整句一个字都没认出来 = 这一颗自己红; 部分成立只红尾段提示, 不把已成立的条件一起标红 */
    if (at < strip.items.size()) strip.items[at].bad = !si.parseOk && added.isEmpty();
    strip.SelReset();
    /* 全部条件都被既有胶囊去重 = 句子本身成立，不是没读懂 */
    strip.aiGenOk = si.parseOk && anySpec;
    if (!si.parseOk) {
        strip.aiKind = si.errKind;
        strip.aiError = QString::fromStdWString(si.errText);
    } else if (!si.fieldErr.empty()) {
        strip.aiKind = XJS_AIERR_FIELD;
        strip.aiError = QString::fromStdWString(si.fieldErr);
    } else if (!anySpec) {
        strip.aiKind = XJS_AIERR_PARSE;
        strip.aiError = sentence;
    }
    return strip.aiGenOk;
}
} // namespace xjs
