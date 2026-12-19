#include "xjs_columns.h"

#include <QJsonArray>

namespace xjs {

const ColumnSet& DefaultColumns(bool listView) {
    static const ColumnSet details = [] {
        ColumnSet s;
        s.n = 9;
        s.arr[0] = { QStringLiteral("列.统计结果"), 150, false, "统计结果", false, 0, false, true };
        s.arr[1] = { QStringLiteral("列.名称"), 100, false, "文件名", true, 1.0, true, false };
        s.arr[2] = { QStringLiteral("列.别名"), 140, false, "别名", false, 0, true, false };
        s.arr[3] = { QStringLiteral("列.评分"), 60, false, "文件评分", false, 0, true, false };
        s.arr[4] = { QStringLiteral("列.大小"), 110, false, "文件大小", false, 0, true, false };
        s.arr[5] = { QStringLiteral("列.修改时间"), 150, false, "修改时间", false, 0, true, false };
        s.arr[6] = { QStringLiteral("列.创建时间"), 150, false, "创建时间", false, 0, false, false };
        s.arr[7] = { QStringLiteral("列.访问时间"), 150, false, "访问时间", false, 0, false, false };
        s.arr[8] = { QStringLiteral("列.文件属性"), 110, false, "文件属性", false, 0, false, false };
        return s;
    }();
    static const ColumnSet list = [] {
        ColumnSet s;
        s.n = 10;
        /* 名称列的字面是 "名称"（不是 i18n 键）—— 与现有版 s_colsListDef 一致 */
        s.arr[0] = { QStringLiteral("列.统计结果"), 150, false, "统计结果", false, 0, false, true };
        s.arr[1] = { QStringLiteral("名称"), 120, false, "文件名", true, 1.2, true, false };
        s.arr[2] = { QStringLiteral("列.别名"), 140, false, "别名", false, 0, true, false };
        s.arr[3] = { QStringLiteral("列.文件夹"), 130, false, "文件夹", true, 1.3, true, false };
        s.arr[4] = { QStringLiteral("列.评分"), 60, false, "文件评分", false, 0, true, false };
        s.arr[5] = { QStringLiteral("列.大小"), 100, false, "文件大小", false, 0, true, false };
        s.arr[6] = { QStringLiteral("列.修改时间"), 140, false, "修改时间", false, 0, true, false };
        s.arr[7] = { QStringLiteral("列.创建时间"), 140, false, "创建时间", false, 0, false, false };
        s.arr[8] = { QStringLiteral("列.访问时间"), 140, false, "访问时间", false, 0, false, false };
        s.arr[9] = { QStringLiteral("列.文件属性"), 100, false, "文件属性", false, 0, false, false };
        return s;
    }();
    return listView ? list : details;
}

int ColumnVisibleToFull(const ColumnSet& set, int visIdx) {
    int v = 0;
    for (int i = 0; i < set.n; ++i) {
        if (!set.arr[i].visible) continue;
        if (v == visIdx) return i;
        ++v;
    }
    return -1;
}

void ColumnMoveVisible(ColumnSet& set, int fromVis, int toVis) {
    ColSpec vis[ColumnSet::MAX];
    int vn = 0;
    for (int i = 0; i < set.n; ++i)
        if (set.arr[i].visible) vis[vn++] = set.arr[i];
    if (fromVis == toVis || fromVis < 0 || toVis < 0 || fromVis >= vn || toVis > vn) return;
    const ColSpec tmp = vis[fromVis];
    if (fromVis < toVis) {
        for (int j = fromVis; j < toVis - 1; ++j) vis[j] = vis[j + 1];
        vis[toVis - 1] = tmp;
    } else {
        for (int j = fromVis; j > toVis; --j) vis[j] = vis[j - 1];
        vis[toVis] = tmp;
    }
    int vi = 0;
    for (int i = 0; i < set.n; ++i)
        if (set.arr[i].visible) set.arr[i] = vis[vi++];
}

void ColumnsApplyJson(ColumnSet& set, const QJsonObject& obj) {
    if (obj.contains(QStringLiteral("顺序"))) {
        const QJsonArray order = obj.value(QStringLiteral("顺序")).toArray();
        bool used[ColumnSet::MAX] = {};
        ColSpec tmp[ColumnSet::MAX];
        int m = 0;
        /* 动态列没被配置点名 = 落回内置默认槽（老配置升级）；点了名按配置顺序排 */
        for (int i = 0; i < set.n; ++i) {
            if (!set.arr[i].dyn) continue;
            bool named = false;
            for (const QJsonValue& v : order) {
                if (v.isString() && v.toString() == QString::fromUtf8(set.arr[i].sortField)) {
                    named = true;
                    break;
                }
            }
            if (named) continue;
            tmp[m++] = set.arr[i];
            used[i] = true;
        }
        for (const QJsonValue& v : order) {
            if (!v.isString() || m >= set.n) continue;
            const QString key = v.toString();
            for (int i = 0; i < set.n; ++i) {
                if (!used[i] && key == QString::fromUtf8(set.arr[i].sortField)) {
                    tmp[m++] = set.arr[i];
                    used[i] = true;
                    break;
                }
            }
        }
        for (int i = 0; i < set.n && m < set.n; ++i)
            if (!used[i]) tmp[m++] = set.arr[i];
        for (int i = 0; i < set.n; ++i) set.arr[i] = tmp[i];
    }
    const QJsonObject widths = obj.value(QStringLiteral("宽度")).toObject();
    if (!widths.isEmpty()) {
        for (int i = 0; i < set.n; ++i) {
            const QJsonValue v = widths.value(QString::fromUtf8(set.arr[i].sortField));
            if (!v.isDouble()) continue;
            const int w = int(v.toDouble());
            if (w >= 50 && w <= 800) set.arr[i].width = w;
        }
    }
    const QJsonObject flex = obj.value(QStringLiteral("弹性")).toObject();
    if (!flex.isEmpty()) {
        for (int i = 0; i < set.n; ++i) {
            const QJsonValue v = flex.value(QString::fromUtf8(set.arr[i].sortField));
            if (v.isBool()) set.arr[i].flex = v.toBool();
        }
    }
    const QJsonObject shown = obj.value(QStringLiteral("显隐")).toObject();
    if (!shown.isEmpty()) {
        for (int i = 0; i < set.n; ++i) {
            if (set.arr[i].dyn) continue;
            const QJsonValue v = shown.value(QString::fromUtf8(set.arr[i].sortField));
            if (v.isBool()) set.arr[i].visible = v.toBool();
        }
    }
}

QJsonObject ColumnsToJson(const ColumnSet& set) {
    QJsonArray order;
    QJsonObject widths, flex, shown;
    for (int i = 0; i < set.n; ++i) {
        const QString key = QString::fromUtf8(set.arr[i].sortField);
        order.append(key);
        widths.insert(key, set.arr[i].width);
        if (set.arr[i].dyn) continue;
        flex.insert(key, set.arr[i].flex);
        shown.insert(key, set.arr[i].visible);
    }
    QJsonObject out;
    out.insert(QStringLiteral("顺序"), order);
    out.insert(QStringLiteral("宽度"), widths);
    out.insert(QStringLiteral("弹性"), flex);
    out.insert(QStringLiteral("显隐"), shown);
    return out;
}

} // namespace xjs
