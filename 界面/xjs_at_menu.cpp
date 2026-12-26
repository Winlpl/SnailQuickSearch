#include "xjs_at_menu.h"

#include <algorithm>

#include <QApplication>
#include <QCursor>
#include <QDateTime>
#include <QEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QHash>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>
#include <QtMath>

#include "xjs_app.h"
#include "xjs_dims.h"
#include "xjs_skin.h"
#include "xunjieso.h"

namespace xjs {
namespace {

using namespace dims;

constexpr qreal kAtPadX = 11;
constexpr qreal kAtPadY = 5;
constexpr qreal kAtRowH = 26;
constexpr qreal kAtMinW = 190;
constexpr qreal kAtRadius = 9;
constexpr qreal kAtCheckW = 20;
constexpr qreal kAtHintCap = 280;

/* 候选片段匹配：与参照 XjsCandMatch 同一口径——走引擎通配符高亮内核，支持
   全拼/首拼（`@tp` 命中「通配符」、`@zhengze` 命中「正则表达式」），不再只做字面子串。
   命中与否只看返回串是否为空（引擎未命中时返回空串）。 */
float RowMatchScore(const QString& hay, const QString& frag) {
    if (frag.isEmpty()) return 0.0f;
    const QByteArray text = hay.toUtf8();
    const QByteArray pattern = (QStringLiteral("*") + frag + QStringLiteral("*")).toUtf8();
    float score = 0.0f;
    const char* json = xjs_util_WildcardMatchEX(
        text.constData(), pattern.constData(),
        XJS_WILD_QUESTION | XJS_WILD_STAR | XJS_WILD_FULLWIDTH |
        XJS_WILD_PINYIN_FIRST | XJS_WILD_PINYIN_ALL, &score);
    return (json && *json) ? score : -1.0f;
}

QStringList MatchSegments(const QString& s, const QString& frag) {
    QStringList out;
    if (s.isEmpty() || frag.isEmpty()) return out;
    const QByteArray text = s.toUtf8();
    const QByteArray pattern = (QStringLiteral("*") + frag + QStringLiteral("*")).toUtf8();
    float score = 0.0f;
    const char* json = xjs_util_WildcardMatchEX(
        text.constData(), pattern.constData(),
        XJS_WILD_QUESTION | XJS_WILD_STAR | XJS_WILD_FULLWIDTH |
        XJS_WILD_PINYIN_FIRST | XJS_WILD_PINYIN_ALL, &score);
    if (!json || !*json) return out;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(json));
    if (!doc.isArray()) return out;
    for (const QJsonValue& v : doc.array()) {
        const QString seg = v.toString();
        if (!seg.isEmpty()) out.push_back(seg);
    }
    return out;
}

/* 这一行接不接受（参照 XJTO_SEP / XJTO_HINT 的区别）：分组标题与「人话提示」都只是给人看的，
   落到 Accept 里会被当值填进胶囊。选中/悬停/键盘走位/点击统一问这一处，别各写 condition。 */
inline bool RowSelectable(const AtMenuRow& r) {
    return !r.header && !r.hintOnly && !r.modeCapFooter;
}

/* 一行对当前过滤片段的匹配分：只比显示名与显式附加键（参照原版候选只打显示名/值/别名，
   提示列不参与命中；模式候选只看模式名，连别名也不比），取最高；未命中返回 -1。 */
float RowScore(const AtMenuRow& r, const QString& frag) {
    if (frag.isEmpty()) return 0.0f;
    float best = RowMatchScore(r.label, frag);
    if (r.labelOnly) return best;
    for (const QString& k : r.keys) {
        if (k.isEmpty()) continue;
        const float sc = RowMatchScore(k, frag);
        if (sc > best) best = sc;
    }
    return best;
}

/* 标签首拼：@sj 过滤后要把“创建时间”里的“时间”亮起来（现有版 XjsCandMatch
   返回 hlSegs，拼音命中也点得亮）。这里只做逐字首拼，长度与原文一一对应，
   命中段可直接落回标签字符下标；拉丁字母原样保留。 */
QString InitialsOf(const QString& s) {
    static const QHash<QChar, QChar> table = [] {
        QHash<QChar, QChar> m;
        const QString src = QStringLiteral(
            "一y 句j 话h 文w 件j 内n 容r 创c 建j 时s 间j 修x 改g 访f 问w "
            "大d 小x 分f 类l 属s 性x 评p 排p 序x 路l 径j 扩k 展z 包b 含h "
            "统t 计j 组z 层c 数s 目m 录l 搜s 索s 模m 式s 名m 日r 期q "
            "音y 视s 图t 办b 压y 缩s 空k 间j 文w 档d "
            "通t 配p 符f 正z 则z 表b 达d 式s 过g 滤l 执z 行x 用y 脚j 本b 自z 己j 遍b 历l 数s 据j 库k 列l");
        for (const QString& tok : src.split(QLatin1Char(' '))) {
            if (tok.size() >= 2) m.insert(tok.at(0), tok.at(1));
        }
        return m;
    }();
    QString out;
    out.reserve(s.size());
    for (QChar c : s) {
        const auto it = table.constFind(c);
        if (it != table.constEnd()) out.append(it.value());
        else out.append(c.toLower());
    }
    return out;
}

} // namespace

AtMenuOverlay::AtMenuOverlay(QWidget* owner) : QWidget(owner) {
    setObjectName(QStringLiteral("xjsAtMenu"));
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_NoMousePropagation, true);
    setFocusPolicy(Qt::NoFocus);
    setMouseTracking(true);
    if (owner) {
        const QVariant z = owner->property("xjsUiZoom");
        if (z.isValid()) m_zoom = qBound<qreal>(0.5, z.toDouble(), 2.0);
    }
    m_skin = App::Get().skin;   /* 初值兜底；宿主紧接着 SetSkin 注入本窗皮肤 */
    hide();
}

void AtMenuOverlay::SetZoom(qreal zoom) {
    m_zoom = qBound<qreal>(0.5, zoom, 2.0);
    update();
}

int AtMenuOverlay::SelectableCount() const {
    int n = 0;
    for (int vi : m_visible) if (RowSelectable(m_rows[vi])) ++n;
    return n;
}

QString AtMenuOverlay::SelectedLabel() const {
    if (m_sel < 0) return QString();
    return m_rows[m_sel].label;
}

void AtMenuOverlay::RestoreAfterRebuild(int selRow, int hoverRow, int topSlot) {
    const auto isVisible = [&](int ri) {
        return ri >= 0 && ri < m_rows.size() && m_visible.contains(ri);
    };
    if (isVisible(selRow) && RowSelectable(m_rows[selRow])) {
        m_sel = selRow;
    } else {
        m_sel = -1;
        for (int vi : m_visible) {
            if (RowSelectable(m_rows[vi])) { m_sel = vi; break; }
        }
    }
    m_hover = (isVisible(hoverRow) && RowSelectable(m_rows[hoverRow])) ? hoverRow : -1;
    const int maxTop = qMax(0, int(m_visible.size()) - m_shown);
    m_top = qBound(0, topSlot, maxTop);
    m_pressSlot = -1;
    m_pressDel = false;
    update();
}

void AtMenuOverlay::SetRows(const QVector<AtMenuRow>& rows) {
    m_rows = rows;
    m_frag.clear();
    m_dropExact.clear();
    m_top = 0;
    m_sel = -1;
    m_hover = -1;
    m_pressSlot = -1;
    m_pressDel = false;
    RebuildVisible();
    update();
}

bool AtMenuOverlay::SetFilter(const QString& fragment, const QString& dropExact) {
    m_frag = fragment;   /* 参照 XjsCandMatch：片段原样匹配，不裁首尾空白（编辑值里空格也是过滤串的一部分） */
    m_dropExact = dropExact;
    m_top = 0;
    RebuildVisible();
    update();
    return m_sel >= 0 && !m_visible.isEmpty();
}

void AtMenuOverlay::RebuildVisible() {
    m_visible.clear();
    m_sel = -1;
    /* m_hover 不在过滤时重置（参照 XjsAtMenuStep：指针停在那行不动，过滤/删行后一像素抖动
       也不能把刚用键盘选好的行抢回鼠标；整层新开时由 SetRows 归 -1） */
    m_pressSlot = -1;
    m_pressDel = false;
    auto dropped = [&](const AtMenuRow& r) {
        return !m_dropExact.isEmpty() && !r.header && !r.hintOnly && !r.modeCapFooter
            && r.label.compare(m_dropExact, Qt::CaseInsensitive) == 0;
    };
    auto scoreOf = [&](const AtMenuRow& r) -> float {
        return m_frag.isEmpty() ? 0.0f : RowScore(r, m_frag);
    };
    /* 分组逐段处理：命中行按匹配分从高到低稳定排序（同分保持原序），空组连标题一起不摆。
       用户/插件模式与内置五档同组排序；前者的命中先按分排序再截断 12 条（XJS_AT_MODE_MAX），
       被挤掉的命中在组末补一行“候选还有 N 个模式”。 */
    constexpr int kAtModeMax = 12;
    int pendingHeader = -1;
    int i = 0;
    while (i < m_rows.size()) {
        if (m_rows[i].header) { pendingHeader = i; ++i; continue; }
        QVector<QPair<int, float>> base, extra;
        int footerIdx = -1;
        while (i < m_rows.size() && !m_rows[i].header) {
            AtMenuRow& r = m_rows[i];
            if (r.modeCapFooter) { footerIdx = i; ++i; continue; }
            if (!dropped(r)) {
                const float sc = scoreOf(r);
                if (m_frag.isEmpty() || sc >= 0.0f) {
                    if (r.modeExtra) extra.push_back({i, sc});
                    else base.push_back({i, sc});
                }
            }
            ++i;
        }
        int droppedModes = 0;
        if (!extra.isEmpty()) {
            std::stable_sort(extra.begin(), extra.end(),
                             [](const QPair<int, float>& a, const QPair<int, float>& b) {
                                 return a.second > b.second;
                             });
            if (extra.size() > kAtModeMax) {
                droppedModes = extra.size() - kAtModeMax;
                extra.resize(kAtModeMax);
            }
            for (const auto& e : extra) base.push_back(e);
        }
        if (footerIdx >= 0) {
            m_rows[footerIdx].label = droppedModes > 0
                ? QStringLiteral("候选还有 %1 个模式").arg(droppedModes) : QString();
        }
        if (!base.isEmpty()) {
            if (pendingHeader >= 0) m_visible.push_back(pendingHeader);
            pendingHeader = -1;
            std::stable_sort(base.begin(), base.end(),
                             [](const QPair<int, float>& a, const QPair<int, float>& b) {
                                 return a.second > b.second;
                             });
            for (const auto& g : base) m_visible.push_back(g.first);
            if (droppedModes > 0 && footerIdx >= 0) m_visible.push_back(footerIdx);
        }
    }
    for (int slot = 0; slot < m_visible.size(); ++slot) {
        const int ri = m_visible[slot];
        if (RowSelectable(m_rows[ri])) { m_sel = ri; break; }
    }
}

void AtMenuOverlay::Place(const QPointF& topLeft, qreal hostWidth, qreal hostBottom) {
    m_panelW = ComputeWidth();
    if (hostWidth > 24) m_panelW = qMin(m_panelW, hostWidth - 16);
    if (m_panelW < 40) m_panelW = 40;

    qreal x = topLeft.x();
    if (x + m_panelW > hostWidth - 4) x = hostWidth - 4 - m_panelW;
    if (x < 4) x = 4;
    qreal y = topLeft.y();
    const qreal avail = hostBottom - y - 6;
    int maxShown = int((avail - kAtPadY * 2) / kAtRowH);
    if (maxShown < 1) maxShown = 1;
    m_shown = qMin(int(m_visible.size()), maxShown);
    if (m_shown < 0) m_shown = 0;
    m_panelH = kAtPadY * 2 + m_shown * kAtRowH;
    if (m_panelH > avail) m_panelH = qMax<qreal>(kAtRowH + kAtPadY * 2, avail);

    const int maxTop = qMax(0, int(m_visible.size()) - m_shown);
    if (m_top > maxTop) m_top = maxTop;
    if (m_top < 0) m_top = 0;

    m_rowRects.clear();
    m_rowRects.reserve(m_shown);
    for (int slot = 0; slot < m_shown; ++slot) {
        m_rowRects.push_back(QRectF(3, kAtPadY + slot * kAtRowH, m_panelW - 6, kAtRowH));
    }
    setGeometry(qRound(x * m_zoom), qRound(y * m_zoom),
                qCeil(m_panelW * m_zoom), qCeil(m_panelH * m_zoom));
    /* 面板刚出现/重摆时记下当前全局指针位置：停在原地的指针不会因为这次 show/布局变化
       收到同一坐标的合成 mouseMove 就把默认选中首行抢去悬停行（参照 g_atLastPt/HaveLast） */
    if (!m_haveLast) {
        m_lastPt = QCursor::pos();
        m_haveLast = true;
    }
    EnsureSelectionVisible();
}

void AtMenuOverlay::EnsureSelectionVisible() {
    if (m_sel < 0 || m_shown <= 0) return;
    int slot = -1;
    for (int i = 0; i < m_visible.size(); ++i)
        if (m_visible[i] == m_sel) { slot = i; break; }
    if (slot < 0) return;
    if (slot < m_top) m_top = slot;
    else if (slot >= m_top + m_shown) m_top = slot - m_shown + 1;
    const int maxTop = qMax(0, int(m_visible.size()) - m_shown);
    m_top = qBound(0, m_top, maxTop);
    for (int i = 0; i < m_shown; ++i)
        m_rowRects[i] = QRectF(3, kAtPadY + i * kAtRowH, m_panelW - 6, kAtRowH);
}

int AtMenuOverlay::SlotAt(const QPointF& pt) const {
    for (int slot = 0; slot < m_rowRects.size(); ++slot)
        if (m_rowRects[slot].contains(pt)) return slot;
    return -1;
}

QRectF AtMenuOverlay::DelRect(const QRectF& row) const {
    const qreal u = 22;   /* 参照 XjsAtDelRect：22×22，右缩 4 */
    const qreal cy = (row.top() + row.bottom()) / 2;
    return QRectF(row.right() - 4 - u, cy - u / 2, u, u);
}

int AtMenuOverlay::DelSlotAt(const QPointF& pt) const {
    for (int slot = 0; slot < m_shown && slot < m_rowRects.size(); ++slot) {
        const int vi = m_top + slot;
        if (vi < 0 || vi >= m_visible.size()) continue;
        if (!m_rows[m_visible[vi]].deletable) continue;
        if (DelRect(m_rowRects[slot]).contains(pt)) return slot;
    }
    return -1;
}

qreal AtMenuOverlay::ComputeWidth() const {
    const QFont ft = App::Get().UiFont(kFontMenu, QFont::Normal);
    const QFont fk = App::Get().UiFont(kFontTiny, QFont::Normal);
    const QFontMetricsF mt(ft), mk(fk);
    bool anyCheck = false;
    for (int vi : m_visible) {
        const AtMenuRow& r = m_rows[vi];
        if (RowSelectable(r) && r.checked) { anyCheck = true; break; }
    }
    qreal w = kAtMinW;
    for (int vi : m_visible) {
        const AtMenuRow& r = m_rows[vi];
        qreal need;
        if (r.hintOnly) {
            /* 说明行按整行宽参与算宽（参照同一条）：它右列没有提示位，不该被 kAtHintCap 截半句；
               整块宽度的上限由 Place() 的 hostWidth-16 一处收口 */
            need = kAtPadX * 2 + mk.horizontalAdvance(r.label) + 8;
        } else if (r.header || r.modeCapFooter) {
            /* 参照 XjsAtMenuRender 同一公式：分组/脚注也走“整行宽 + 16”，且勾选列占位同算
               （原版只对 XJAT_HINT 单独开分支，其它行含分组标题共用 ckW/16） */
            need = kAtPadX * 2 + (anyCheck ? kAtCheckW : 0) +
                   mt.horizontalAdvance(r.label) + 16;
        } else {
            const qreal hw = r.hint.isEmpty()
                           ? 0
                           : qMin(mk.horizontalAdvance(r.hint), kAtHintCap);
            /* 16 = 标签右缘到提示列之间的缝（10）+ 行右留白（6），与 paintEvent 里
               lr = rr.right() - 6 - (hw>0 ? hw+10 : 0) 同一份账；原版 XjsAtMenuRender
               同式。旧值 48 把面板白撑宽 32px，标签与提示之间空一大段 */
            need = kAtPadX * 2 + (anyCheck ? kAtCheckW : 0) + mt.horizontalAdvance(r.label)
                 + 16 + hw + (r.deletable ? 26 : 0);
        }
        if (need > w) w = need;
    }
    return qCeil(w);
}

void AtMenuOverlay::DrawLabel(QPainter& p, const QString& s, const QRectF& r, const QColor& plain,
                              const QColor& key, qreal maxW, const QFont& font, bool rightAlign) {
    const QFontMetricsF fm(font);
    QString shown = s;
    if (fm.horizontalAdvance(shown) > maxW) {
        shown = fm.elidedText(shown, Qt::ElideRight, maxW);
    }
    /* 命中段来自引擎高亮内核（xjs_util_WildcardMatchEX 返回的片段数组）：支持拼音/全拼/首拼，
       段是"文字里真实被吃掉的那几段"；两列各自找落点，标签与提示列都按同一口径高亮 */
    QVector<QPair<int, int>> ranges;
    for (const QString& seg : MatchSegments(shown, m_frag)) {
        int pos = shown.indexOf(seg, 0, Qt::CaseInsensitive);
        while (pos >= 0) {
            ranges.push_back({pos, int(seg.size())});
            pos = shown.indexOf(seg, pos + qMax(1, int(seg.size())), Qt::CaseInsensitive);
        }
    }
    if (ranges.isEmpty()) {
        p.setPen(plain);
        p.drawText(r, (rightAlign ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter, shown);
        return;
    }
    std::sort(ranges.begin(), ranges.end());
    qreal x = rightAlign ? r.right() - fm.horizontalAdvance(shown) : r.left();
    int cur = 0;
    auto piece = [&](int from, int len, const QColor& c) {
        if (len <= 0) return;
        const QString part = shown.mid(from, len);
        p.setPen(c);
        const qreal avail = rightAlign ? qMax<qreal>(0, r.right() - x)
                                       : qMax<qreal>(0, r.left() + maxW - x);
        p.drawText(QRectF(x, r.top(), avail, r.height()),
                   Qt::AlignLeft | Qt::AlignVCenter, part);
        x += fm.horizontalAdvance(part);
    };
    for (const auto& rg : ranges) {
        const int st = qMax(cur, rg.first);
        const int en = qMin(int(shown.size()), rg.first + rg.second);
        if (en <= st) continue;
        piece(cur, st - cur, plain);
        piece(st, en - st, key);
        cur = en;
    }
    piece(cur, int(shown.size()) - cur, plain);
}

bool AtMenuOverlay::SbGeom(qreal& ty, qreal& th, int& maxTop) const {
    if (m_shown <= 0 || m_visible.size() <= m_shown) return false;
    const qreal trackH = m_panelH - kAtPadY * 2;
    maxTop = int(m_visible.size()) - m_shown;
    th = qMax<qreal>(24, trackH * m_shown / qMax<qreal>(1, m_visible.size()));
    const qreal slide = trackH - th;
    ty = kAtPadY + (slide > 0 && maxTop > 0 ? slide * m_top / maxTop : 0);
    return true;
}

void AtMenuOverlay::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.scale(m_zoom, m_zoom);
    const Skin& s = m_skin;
    QColor bg = s.menuBg;
    bg.setAlphaF(1.0);
    p.setPen(QPen(s.borderStrong, 1.0));
    p.setBrush(bg);
    p.drawRoundedRect(QRectF(0.5, 0.5, m_panelW - 1, m_panelH - 1), kAtRadius, kAtRadius);

    const QFont ft = App::Get().UiFont(kFontMenu, QFont::Normal);
    const QFont fk = App::Get().UiFont(kFontTiny, QFont::Normal);
    const QFontMetricsF mt(ft), mk(fk);
    bool anyCheck = false;
    /* 与 ComputeWidth 同一口径：勾选列只在过滤后可见且可选的行里真有打勾时才占位
       （参照 XjsAtMenuRender 的 g_atCands 过滤后列表）；否则宽度预算与绘制缩进会错位 */
    for (int vi : m_visible) {
        const AtMenuRow& r = m_rows[vi];
        if (RowSelectable(r) && r.checked) { anyCheck = true; break; }
    }

    for (int slot = 0; slot < m_shown; ++slot) {
        const int vi = m_top + slot;
        if (vi < 0 || vi >= m_visible.size()) continue;
        const AtMenuRow& r = m_rows[m_visible[vi]];
        const QRectF rr = m_rowRects[slot];
        if (r.header || r.modeCapFooter) {
            if (r.label.isEmpty()) continue;
            p.setPen(s.textFaint);
            p.setFont(fk);
            p.drawText(QRectF(rr.left() + kAtPadX, rr.top(), rr.width() - kAtPadX - 6, rr.height()),
                       Qt::AlignLeft | Qt::AlignVCenter, r.label);
            continue;
        }
        if (r.hintOnly) {
            /* 「这档能怎么写」＝ 一整句人话，不是「显示名 + 右列提示」的两列结构：
               按整行宽排版、暗色小字（参照 XJAT_HINT 用 g_tfTiny），不参与命中/游标/打勾 */
            p.setPen(s.textFaint);
            p.setFont(fk);
            const qreal w = rr.width() - kAtPadX * 2;
            p.drawText(QRectF(rr.left() + kAtPadX, rr.top(), w, rr.height()),
                       Qt::AlignLeft | Qt::AlignVCenter,
                       mk.elidedText(r.label, Qt::ElideRight, w));
            continue;
        }
        if (m_visible[vi] == m_sel) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.rowHover);
            p.drawRoundedRect(rr, 6, 6);
        }
        if (anyCheck) {
            const qreal cx = rr.left() + kAtPadX + kAtCheckW / 2;
            const qreal cy = (rr.top() + rr.bottom()) / 2;
            if (r.checked) {
                const qreal u = 3.4;
                p.setPen(QPen(s.accent, 1.8));
                p.drawLine(QPointF(cx - u, cy), QPointF(cx - u * 0.2, cy + u * 0.8));
                p.drawLine(QPointF(cx - u * 0.2, cy + u * 0.8), QPointF(cx + u * 0.9, cy - u * 0.7));
            }
        }
        const qreal hw = r.hint.isEmpty() ? 0 : qMin(mk.horizontalAdvance(r.hint), kAtHintCap);
        const qreal delW = r.deletable ? 26 : 0;   /* 行尾 ✕ 让位（参照 4 + 22） */
        const qreal lx = rr.left() + kAtPadX + (anyCheck ? kAtCheckW : 0);
        const qreal lr = rr.right() - 6 - (hw > 0 ? hw + 10 : 0) - delW;
        p.setFont(ft);
        DrawLabel(p, r.label, QRectF(lx, rr.top(), qMax<qreal>(0, lr - lx), rr.height()),
                  s.accent, s.hl, qMax<qreal>(0, lr - lx), ft);
        if (hw > 0) {
            p.setFont(fk);
            DrawLabel(p, r.hint,
                      QRectF(rr.right() - kAtPadX - delW - hw, rr.top(), hw, rr.height()),
                      s.textFaint, s.hl, hw, fk, true);
        }
        if (r.deletable) {
            /* 历史行行尾 ✕：常态淡色，游标/悬停行提亮；按下待定落在它上面才染红 */
            const QRectF d = DelRect(rr);
            const qreal cx = d.center().x(), cy = d.center().y(), u = 3.2;
            QColor xc = (m_pressDel && m_pressSlot == slot) ? s.err
                      : (m_visible[vi] == m_sel ? s.text : s.textFaint);
            p.setPen(QPen(xc, 1.2, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(cx - u, cy - u), QPointF(cx + u, cy + u));
            p.drawLine(QPointF(cx + u, cy - u), QPointF(cx - u, cy + u));
        }
    }

    qreal ty, th; int maxTop;
    if (SbGeom(ty, th, maxTop)) {
        p.setPen(Qt::NoPen);
        p.setBrush(m_sbHover || m_sbDrag ? s.textFaint : s.borderStrong);
        p.drawRoundedRect(QRectF(m_panelW - 10, ty, 8, th), 4, 4);
    }
}

void AtMenuOverlay::mouseMoveEvent(QMouseEvent* ev) {
    const QPointF pt = m_zoom > 0 ? ev->position() / m_zoom : ev->position();
    /* 指针真动过才允许把选中项交给鼠标（参照 XjsAtMenuMouseMove）：记全局坐标，
       面板重摆/过滤改变局部坐标不算“动过” */
    const QPointF gp = ev->globalPosition();
    const bool moved = !m_haveLast || gp != m_lastPt;
    m_lastPt = gp;
    m_haveLast = true;
    if (!moved && !m_sbDrag) { ev->accept(); return; }
    qreal ty, th; int maxTop;
    const bool hasSb = SbGeom(ty, th, maxTop);
    if (m_sbDrag) {
        if (hasSb) {
            const qreal trackTop = kAtPadY;
            const qreal slide = m_panelH - kAtPadY * 2 - th;
            const qreal f = slide > 1 ? (pt.y() - m_sbGrabDy - trackTop) / slide : 0;
            const int top = qBound(0, int(f * maxTop + 0.5), maxTop);
            if (top != m_top) { m_top = top; update(); }
        }
        ev->accept();
        return;
    }
    if (hasSb && pt.x() >= m_panelW - 10
        && pt.y() >= ty && pt.y() <= ty + th) {
        if (!m_sbHover || m_hover != -1) { m_sbHover = true; m_hover = -1; update(); }
        setCursor(Qt::ArrowCursor);
        ev->accept();
        return;
    }
    if (m_sbHover) { m_sbHover = false; update(); }
    const int slot = SlotAt(pt);
    int hitRow = -1;
    if (slot >= 0) {
        const int vi = m_top + slot;
        if (vi >= 0 && vi < m_visible.size() && RowSelectable(m_rows[m_visible[vi]]))
            hitRow = m_visible[vi];
    }
    if (hitRow != m_hover) {
        m_hover = hitRow;
        if (hitRow >= 0) m_sel = hitRow;
        update();
    }
    setCursor(hitRow >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
    ev->accept();
}

void AtMenuOverlay::mousePressEvent(QMouseEvent* ev) {
    if (ev->button() == Qt::LeftButton) {
        m_lastPressMs = QDateTime::currentMSecsSinceEpoch();
        m_lastPressGlobal = ev->globalPosition().toPoint();
    }
    if (ev->button() != Qt::LeftButton) { ev->accept(); return; }
    const QPointF pt = m_zoom > 0 ? ev->position() / m_zoom : ev->position();
    qreal ty, th; int maxTop;
    if (SbGeom(ty, th, maxTop) && pt.x() >= m_panelW - 10) {
        if (pt.y() >= ty - 2 && pt.y() <= ty + th + 2) {
            m_sbDrag = true;
            m_sbGrabDy = pt.y() - ty;
            m_sbHover = true;
            update();
        }
        ev->accept();
        return;
    }
    /* 历史行行尾 ✕ 优先于“接受这一行”（✕ 在行矩形内，顺序反过来就永远删不掉） */
    const int delSlot = DelSlotAt(pt);
    if (delSlot >= 0) {
        const int vi = m_top + delSlot;
        if (vi >= 0 && vi < m_visible.size()) {
            m_pressSlot = delSlot;
            m_pressDel = true;
            m_sel = m_visible[vi];
            update();
        }
        ev->accept();
        return;
    }
    m_pressDel = false;
    const int slot = SlotAt(pt);
    if (slot >= 0) {
        const int vi = m_top + slot;
        if (vi >= 0 && vi < m_visible.size() && RowSelectable(m_rows[m_visible[vi]])) {
            m_pressSlot = slot;
            m_sel = m_visible[vi];
            update();
        }
    }
    ev->accept();
}

void AtMenuOverlay::mouseReleaseEvent(QMouseEvent* ev) {
    if (ev->button() == Qt::LeftButton) {
        if (m_sbDrag) {
            m_sbDrag = false;
            update();
            ev->accept();
            return;
        }
        const QPointF pt = m_zoom > 0 ? ev->position() / m_zoom : ev->position();
        if (m_pressDel) {
            /* 删一条输入历史：按下与松开都落在同一行的 ✕ 上才算（命令类松开触发口径） */
            const int delSlot = DelSlotAt(pt);
            const int slot = m_pressSlot;
            m_pressDel = false;
            m_pressSlot = -1;
            if (delSlot >= 0 && delSlot == slot) {
                const int vi = m_top + slot;
                if (vi >= 0 && vi < m_visible.size()) {
                    const AtMenuRow row = m_rows[m_visible[vi]];
                    if (onDelete) onDelete(row);
                }
            }
            update();
            ev->accept();
            return;
        }
        const int slot = SlotAt(pt);
        if (slot >= 0 && slot == m_pressSlot) {
            const int vi = m_top + slot;
            if (vi >= 0 && vi < m_visible.size() && RowSelectable(m_rows[m_visible[vi]])) {
                const AtMenuRow row = m_rows[m_visible[vi]];
                m_pressSlot = -1;
                if (onActivate) onActivate(row);
                ev->accept();
                return;
            }
        }
        m_pressSlot = -1;
    }
    ev->accept();
}

void AtMenuOverlay::mouseDoubleClickEvent(QMouseEvent* ev) {
    /* 面板还开着时双击命中 = 按下+松开接受那一行（参照 XjsAtMenuDblClick 开头分支） */
    if (ev->button() != Qt::LeftButton) { ev->accept(); return; }
    mousePressEvent(ev);
    if (isVisible()) mouseReleaseEvent(ev);
    ev->accept();
}

bool AtMenuOverlay::ConsumeDoubleClickGuard(const QPoint& globalPos) {
    if (m_lastPressMs <= 0) return false;
    const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - m_lastPressMs;
    m_lastPressMs = 0;   /* 只吞这一下，下一次双击照常 */
    if (elapsed >= QApplication::doubleClickInterval()) return false;
    const QPoint d = globalPos - m_lastPressGlobal;
    return qAbs(d.x()) <= 12 && qAbs(d.y()) <= 12;
}

void AtMenuOverlay::leaveEvent(QEvent*) {
    if (m_sbDrag) return;
    /* m_hover 不在离开时清 -1（参照 XjsAtMenuMouseMove / g_atHover：只在关层时复位）：
       指针移出去再回到同一行不算“换行”，否则用户键盘 ↓ 选中另一行后鼠标原地回来会抢回游标 */
    m_sbHover = false;
    update();
}

void AtMenuOverlay::wheelEvent(QWheelEvent* ev) {
    if (m_visible.size() <= m_shown) { ev->ignore(); return; }
    const int maxTop = qMax(0, int(m_visible.size()) - m_shown);
    m_top = qBound(0, m_top + (ev->angleDelta().y() > 0 ? -3 : 3), maxTop);
    update();
    ev->accept();
}

bool AtMenuOverlay::MoveSelection(int dir) {
    if (m_visible.isEmpty()) return false;
    int slot = -1;
    for (int i = 0; i < m_visible.size(); ++i)
        if (m_visible[i] == m_sel) { slot = i; break; }
    if (slot < 0) slot = (dir > 0) ? -1 : 0;
    for (int step = 0; step < m_visible.size(); ++step) {
        const int i = ((slot + dir * (step + 1)) % int(m_visible.size()) + int(m_visible.size()))
                      % int(m_visible.size());
        if (RowSelectable(m_rows[m_visible[i]])) {
            m_sel = m_visible[i];
            EnsureSelectionVisible();
            update();
            return true;
        }
    }
    return false;
}

bool AtMenuOverlay::AcceptSelection() {
    if (m_sel < 0 || m_sel >= m_rows.size()) return false;
    const AtMenuRow row = m_rows[m_sel];
    if (!RowSelectable(row)) return false;
    if (onActivate) onActivate(row);
    return true;
}

void AtMenuOverlay::Close() {
    m_hover = -1;
    m_pressSlot = -1;
    m_sbHover = false;
    m_sbDrag = false;
    m_haveLast = false;
    hide();
}

} // namespace xjs
