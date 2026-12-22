#include "xjs_chrome.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

#include "xjs_app.h"
#include "xjs_dims.h"
#include "xjs_i18n.h"
#include "xjs_statusbar_plugin_source.h"

namespace xjs {
namespace {

StatusBarPluginSource* g_pluginSource = nullptr;

struct PluginBadge {
    QString pluginId;
    QString cmd;
    QString text;
    QString tip;
};

/* 清单「状态栏」声明 + 运行时启用态：禁用/加载失败的插件不出槽位。
   顺序沿用参照：按 顺序 升序，同序号按插件 id 逆序。 */
QVector<PluginBadge> PluginBadges() {
    QVector<PluginBadge> badges;
    if (!g_pluginSource) return badges;
    const QVector<PluginStatusBarItem> items = g_pluginSource->Items();
    for (const PluginStatusBarItem& it : items) {
        if (!it.enabled) continue;
        badges.push_back({it.pluginId, it.cmd, it.text, it.tip});
    }
    return badges;
}

/* 各槽位矩形（从右往左排，槽间 28、右内边距 10；与现有版参考帧同位移）。 */
QVector<QRectF> BadgeRects(const Layout& L, const QFont& f, qreal* leftEdge,
                           const QVector<PluginBadge>& badges) {
    QVector<QRectF> rects;
    const QFontMetricsF fm(f);
    qreal x = L.w - 10;
    for (int i = badges.size() - 1; i >= 0; --i) {
        const qreal w = fm.horizontalAdvance(badges[i].text);
        x -= w;
        rects.push_front(QRectF(x, L.statusbar.top(), w + 2, L.statusbar.height()));
        x -= 28;
    }
    if (leftEdge) *leftEdge = x + 28;   /* 最后一个槽的左缘（不含其间隔） */
    return rects;
}

} // namespace

void SetStatusBarPluginSource(StatusBarPluginSource* source) {
    g_pluginSource = source;
}

void StatusbarRender(QPainter& p, const Layout& L, const Skin& s, const QString& statusText,
                     int selCount, const QString& selBytes,
                     const QString& hint, bool hintErr, const QString& errText,
                     int hoverBadge) {
    p.fillRect(QRectF(0, L.statusbar.top(), L.w, 1), s.border);
    p.fillRect(QRectF(0, L.statusbar.top() + 1, L.w, L.statusbar.height() - 1), s.panel);

    const QFont fs = App::Get().UiFont(dims::kFontStatus, QFont::Normal);
    const QFontMetricsF fm(fs);
    qreal badgeLeft = L.w;
    const QVector<PluginBadge> badges = PluginBadges();
    const QVector<QRectF> badgeRects = BadgeRects(L, fs, &badgeLeft, badges);
    qreal textRight = L.w - dims::kStatusTextRightReserve;
    if (!badgeRects.isEmpty()) textRight = qMin(textRight, badgeLeft - 16);

    const QRectF tr(dims::kStatusTextLeft, L.statusbar.top(),
                    qMax(textRight - dims::kStatusTextLeft, qreal(0)), L.statusbar.height());
    /* 搜索失败态：errText 非空 = 替换状态文字并换 hl 色（现有版 g_errText 分支） */
    const QString& slotText = errText.isEmpty() ? statusText : errText;
    DrawEllText(p, slotText, tr, fs, errText.isEmpty() ? s.textFaint : s.hl);

    qreal usedRight = dims::kStatusTextLeft + fm.horizontalAdvance(slotText);
    if (selCount > 0) {
        /* 现有版：选中数 accent 段（前 16px 间隔），合计大小紧跟一段（数据串不进 i18n） */
        qreal x = qMin(usedRight, textRight);
        const QString sel = Fmt(Tr(QStringLiteral("状态栏.已选中N项")), {NumText(selCount)});
        const qreal sw = fm.horizontalAdvance(sel);
        DrawEllText(p, sel, QRectF(x + 16, L.statusbar.top(), sw + 4, L.statusbar.height()), fs, s.accent);
        x += 16 + sw + 4;
        usedRight = x;
        if (!selBytes.isEmpty()) {
            const qreal zw = fm.horizontalAdvance(selBytes);
            if (x + 6 + zw <= textRight) {
                DrawEllText(p, selBytes, QRectF(x + 6, L.statusbar.top(), zw + 4, L.statusbar.height()),
                            fs, s.accent);
                usedRight = x + 6 + zw;
            }
        }
    }

    /* 胶囊查询/错误提示：状态文字与选中统计之后、插件槽之前的一段；
       现有版只在悬停/就地编辑/标签光标停靠时摊开，这里由搜索窗传入同一判定结果。 */
    if (!hint.isEmpty() && textRight - usedRight > 60) {
        const QRectF hr(usedRight + 12, L.statusbar.top(),
                        qMax(textRight - usedRight - 16, qreal(0)), L.statusbar.height());
        DrawEllText(p, hint, hr, fs, hintErr ? s.err : s.textDim);
    }

    /* 右端插件槽（插件清单声明的状态栏项，按顺序横向排布）：
       槽间细分隔线；悬停槽画淡底胶囊并提亮文字，让可点入口区别于纯状态文字 */
    const qreal sbMid = L.statusbar.top() + L.statusbar.height() / 2.0;
    for (int i = 1; i < badges.size() && i < badgeRects.size(); ++i) {
        const qreal dx = (badgeRects[i - 1].right() + badgeRects[i].left()) / 2.0;
        p.fillRect(QRectF(dx, sbMid - 5, 1, 10), s.border);
    }
    for (int i = 0; i < badges.size() && i < badgeRects.size(); ++i) {
        const QRectF r = badgeRects[i];
        const bool hot = (i == hoverBadge);
        if (hot) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.rowHover);
            p.drawRoundedRect(r.adjusted(-8, 3, 8, -3), 6, 6);
        }
        DrawEllText(p, badges[i].text, r, fs, hot ? s.text : s.textDim);
    }
}

int StatusbarPluginIndexAt(const Layout& L, const QPointF& pos) {
    const QFont fs = App::Get().UiFont(dims::kFontStatus, QFont::Normal);
    const QVector<PluginBadge> badges = PluginBadges();
    const QVector<QRectF> rects = BadgeRects(L, fs, nullptr, badges);
    for (int i = 0; i < rects.size() && i < badges.size(); ++i)
        if (rects[i].adjusted(-8, 0, 8, 0).contains(pos)) return i;
    return -1;
}

QString StatusbarPluginTipAt(const Layout& L, const QPointF& pos) {
    const QFont fs = App::Get().UiFont(dims::kFontStatus, QFont::Normal);
    qreal leftEdge = L.w;
    const QVector<PluginBadge> badges = PluginBadges();
    const QVector<QRectF> rects = BadgeRects(L, fs, &leftEdge, badges);
    for (int i = 0; i < rects.size() && i < badges.size(); ++i)
        if (rects[i].contains(pos)) return badges[i].tip;
    return QString();
}

QVector<StatusSlot> StatusbarPluginSlots(const Layout& L)
{
    QVector<StatusSlot> out;   /* 变量不能叫 slots: Qt 把 slots 定义成宏 */
    const QFont fs = App::Get().UiFont(dims::kFontStatus, QFont::Normal);
    const QVector<PluginBadge> badges = PluginBadges();
    const QVector<QRectF> rects = BadgeRects(L, fs, nullptr, badges);
    for (int i = 0; i < badges.size() && i < rects.size(); ++i) {
        StatusSlot s;
        s.pluginId = badges[i].pluginId;
        s.cmd = badges[i].cmd;
        s.text = badges[i].text;
        s.tip = badges[i].tip;
        s.rect = rects[i];
        out.push_back(s);
    }
    return out;
}

bool StatusbarPluginAt(const Layout& L, const QPointF& pos, QString* pluginId, QString* cmd) {
    const QFont fs = App::Get().UiFont(dims::kFontStatus, QFont::Normal);
    qreal leftEdge = L.w;
    const QVector<PluginBadge> badges = PluginBadges();
    const QVector<QRectF> rects = BadgeRects(L, fs, &leftEdge, badges);
    for (int i = 0; i < rects.size() && i < badges.size(); ++i) {
        /* 命中区与悬停胶囊同宽（±8），看到高亮就能点中 */
        if (!rects[i].adjusted(-8, 0, 8, 0).contains(pos)) continue;
        if (pluginId) *pluginId = badges[i].pluginId;
        if (cmd) *cmd = badges[i].cmd;
        return true;
    }
    return false;
}

} // namespace xjs
