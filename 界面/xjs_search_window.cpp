#include "xjs_search_window.h"

#include <QClipboard>
#include <QDateTime>
#include <QFontMetricsF>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLocale>
#include <QPainter>
#include <QtMath>
#include <cstring>

#include "xjs_app.h"
#include "xjs_canvas.h"
#include "xjs_chrome.h"
#include "xjs_columns.h"
#include "xjs_dims.h"
#include "xjs_file_ops_port.h"
#include "xjs_i18n.h"
#include "xjs_path_rule.h"
#include "xjs_text_edit.h"

#include "自然语言/xjs_nl.h"   /* XJS_AIERR_*：一句话错误分岔只认这一份种类码 */

namespace xjs {

namespace {

/* 空态副文案的模式显示名（现有版 XjsModeTypeName；SQL 是字面短名，其余走语言包） */
QString EmptyModeTypeName(int mode) {
    if (mode == 2) return QStringLiteral("SQL");
    static const char* const keys[5] = {
        "搜索模式.通配符", "搜索模式.正则表达式", "", "搜索模式.Lua过滤", "搜索模式.Lua执行"};
    if (mode < 0 || mode >= 5 || keys[mode][0] == '\0')
        return Tr(QStringLiteral("搜索模式.通配符"));
    return Tr(QString::fromUtf8(keys[mode]));
}

/* 模板里的 {0}/{1} 切成混色段（占位段 accent=true），与现有版 XjsEmptySegs 同义 */
QVector<EmptySeg> EmptyTemplateSegs(const QString& tpl, const QStringList& vals) {
    QVector<EmptySeg> segs;
    QString cur;
    for (int i = 0; i < tpl.size();) {
        if (tpl[i] == QLatin1Char('{') && i + 2 < tpl.size() &&
            tpl[i + 2] == QLatin1Char('}') && tpl[i + 1] >= QLatin1Char('0') &&
            tpl[i + 1] < QLatin1Char('0' + vals.size())) {
            if (!cur.isEmpty()) { segs.push_back({cur, false}); cur.clear(); }
            segs.push_back({vals[tpl[i + 1].unicode() - '0'], true});
            i += 3;
        } else {
            cur += tpl[i];
            ++i;
        }
    }
    if (!cur.isEmpty()) segs.push_back({cur, false});
    return segs;
}

} // namespace

Engine& XjsSearchWindow::Eng() const {
    return m_eng ? *m_eng : App::Get().engine;
}

const AppWindowConfig& XjsSearchWindow::Cfg() const {
    return m_cfg ? *m_cfg : App::Get().winCfg;
}

const ColumnSet& XjsSearchWindow::Columns() const {
    return m_L.listView ? Cfg().columnsList : Cfg().columnsDetails;
}

ColumnSet& XjsSearchWindow::ColumnsMut() {
    return m_L.listView ? m_cfg->columnsList : m_cfg->columnsDetails;
}

void XjsSearchWindow::ApplyConfig(const AppWindowConfig& cfg) {
    m_in.viewMode = qBound(0, cfg.viewMode, 4);
    SetMode(cfg.searchMode);
    m_in.showSidebar = cfg.showSidebar;
    m_in.sidebarWidth = qBound(dims::kSidebarMinW, cfg.sidebarWidth, dims::kSidebarMaxW);
    m_in.showStatusbar = cfg.showStatus;
    m_in.filterMode = qBound(0, cfg.filterMode, 2);
    m_in.ctrlStyle = cfg.EffectiveCtrlStyle();
    m_in.showPin = cfg.showPin;
    m_in.minimalCtrlMenu = cfg.minimalCtrl;
    m_in.nativeCtxMenu = cfg.nativeCtxMenu;
    m_in.previewVisible = cfg.preview;
    m_preview.SetVisible(cfg.preview);
    m_preview.SetWidth(qBound(dims::kPreviewMinW, cfg.previewWidth, dims::kPreviewDefW * 3));
    /* 布局读 m_in.previewWidth，预览宽度读视图；两处必须由同一个值落下去。
       只写视图宽度会让冷启动停在构造默认 400（设置里明明写着 460）。 */
    m_in.previewWidth = m_preview.Width();
    m_results.SetSortField(cfg.sortField);
    m_results.SetSortAsc(cfg.sortAsc);
    m_frame.SetTopmost(cfg.topmost);
    RecomputeLayout();
}

void XjsSearchWindow::SetCtrlStyle(int cfgStyle) {
    m_in.ctrlStyle = AppWindowConfig::ResolveCtrlStyle(cfgStyle);
    RecomputeLayout();
}

XjsSearchWindow::XjsSearchWindow(const QString& title) : m_frame(title) {
    m_skin = App::Get().skin;
    ApplyConfig(App::Get().winCfg);
}

qreal XjsSearchWindow::UiZoom() const {
    /* 每窗字段唯一真值；构造函数/宿主注入前回落 100% */
    const int z = qBound(5, Cfg().uiZoom, 20);
    return z / 10.0;
}

void XjsSearchWindow::SetSizeDip(int w, int h) {
    if (!m_frame.SetSizeDip(w, h, UiZoom())) return;
    RecomputeLayout();
}

void XjsSearchWindow::RelayoutForZoom() {
    if (!m_frame.RelayoutForZoom(UiZoom())) return;   /* 同档重复应用零开销 */
    RecomputeLayout();
}

void XjsSearchWindow::SyncTagFields() {
    bool changed = false;
    for (InputTag& t : m_tags.items) {
        const QString field = TagFieldName(t.dim, t.value);
        const bool off = !field.isEmpty() && !Eng().FieldEnabled(field);
        if (t.fieldOff != off) {
            t.fieldOff = off;
            changed = true;
        }
        /* 排序档没有 fieldOff，它的“认不认”在 bad 上：引擎可排序表会随重建索引变
           （勾/去勾可排序列）。每轮执行前重判一次，胶囊红/绿才不会和 QueryJson
           的执行结果相反（绿字 + 0 条 / 红字却本可排）——参照 XjsSortFieldOf 每次现问表。 */
        if (t.dim == TD_SORT) {
            const bool nb = TagValueBad(TD_SORT, t.value);
            if (nb != t.bad) {
                t.bad = nb;
                changed = true;
            }
        }
        if (t.dim == TD_PLUGIN) {
            const QString v = t.value.trimmed();
            const bool oldBad = t.bad;
            QString ty, q;
            const bool ok = TagPluginResolve(t, &ty, &q);
            t.bad = !v.isEmpty() && !ok;
            t.resolvedValue = v;
            t.resolvedType = ty;
            t.resolvedQuery = q;
            if (t.bad != oldBad) changed = true;
            if (ok && !IsEditingTag())
                TagHistoryRemember(t, t.value, TagEffectiveMatch(t, Mode()));
        }
    }
    if (changed) RecomputeLayout();
}

/* 规范化面包屑目录串：Windows 斜杠归一 + 去尾反斜杠（盘根 X:\ 保留 3 字符）；POSIX 去尾斜杠保留根 "/" */
static QString NormScopeDir(QString p) {
    p = p.trimmed();
#ifdef Q_OS_WIN
    p.replace(QLatin1Char('/'), QLatin1Char('\\'));
    while (p.size() > 3 && p.endsWith(QLatin1Char('\\'))) p.chop(1);
#else
    while (p.size() > 1 && p.endsWith(QLatin1Char('/'))) p.chop(1);
#endif
    return p;
}

/* 纯文本是否为可直接当目录范围的绝对路径（不含通配符/多目录竖线/引号） */
static bool LooksLikeScopePath(const QString& raw) {
    const QString t = raw.trimmed();
    if (t.isEmpty()) return false;
    if (t.contains(QLatin1Char('|')) || t.contains(QLatin1Char('*')) || t.contains(QLatin1Char('?')) ||
        t.contains(QLatin1Char('"')) || t.contains(QLatin1Char('<')))
        return false;
#ifdef Q_OS_WIN
    if (t.size() >= 3 && t.at(1) == QLatin1Char(':') &&
        (t.at(2) == QLatin1Char('\\') || t.at(2) == QLatin1Char('/')) &&
        ((t.at(0) >= QLatin1Char('A') && t.at(0) <= QLatin1Char('Z')) ||
         (t.at(0) >= QLatin1Char('a') && t.at(0) <= QLatin1Char('z'))))
        return true;
    if (t.startsWith(QStringLiteral("\\\\"))) {
        const int s1 = t.indexOf(QLatin1Char('\\'), 2);
        const int s2 = s1 > 2 ? t.indexOf(QLatin1Char('\\'), s1 + 1) : -1;
        return s1 > 2 && s2 > s1 + 1 && s2 + 1 < t.size();
    }
    return false;
#else
    return t.size() >= 2 && t.startsWith(QLatin1Char('/'));
#endif
}

QString XjsSearchWindow::CurrentScopePath() const {
    for (const InputTag& t : m_tags.items) {
        if (t.dim != TD_PATH) continue;
        const QString v = t.value.trimmed();
        if (v.isEmpty() || v.contains(QLatin1Char('|'))) continue;   /* 多目录并集不画单一面包屑 */
        if (LooksLikeScopePath(v)) return NormScopeDir(v);
    }
    const QString normTail = XjsNormalizeAbsPath(m_textEdit.text);
    if (!normTail.isEmpty() && !normTail.contains(QLatin1Char('*')) && !normTail.contains(QLatin1Char('?')))
        return NormScopeDir(normTail);
    return QString();
}

QString XjsSearchWindow::UnindexedScopeDir(QString* excludedRoot) const {
    if (excludedRoot) excludedRoot->clear();
    QString dir = CurrentScopePath();
    if (dir.isEmpty() || Eng().Loading() || Eng().Scanning()) return QString();
    QString key = dir;
#ifdef Q_OS_WIN
    key.replace(QLatin1Char('/'), QLatin1Char('\\'));
#endif
    while (key.size() > 3 && key.endsWith(QLatin1Char('\\'))) key.chop(1);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (key == m_unindexedCacheKey && nowMs - m_unindexedCacheMs < 1000) {
        if (excludedRoot) *excludedRoot = m_unindexedCacheExcl;
        return m_unindexedCacheRet;
    }
    QString ret, excl;
    const QFileInfo fi(key);
    if (fi.exists() && fi.isDir() && Eng().FileIdByPath(key) < 0) {
        ret = key;
        const Qt::CaseSensitivity cs = XjsPathCaseSensitivity();
        for (QString ex : Eng().ExcludedDirs()) {
#ifdef Q_OS_WIN
            ex.replace(QLatin1Char('/'), QLatin1Char('\\'));
#endif
            while (ex.size() > 3 && ex.endsWith(QLatin1Char('\\'))) ex.chop(1);
            if (ex.isEmpty()) continue;
            QString prefBack = ex;
            if (!prefBack.endsWith(QLatin1Char('\\'))) prefBack += QLatin1Char('\\');
            QString prefSlash = ex;
            if (!prefSlash.endsWith(QLatin1Char('/'))) prefSlash += QLatin1Char('/');
            if (key.compare(ex, cs) == 0 || key.startsWith(prefBack, cs) ||
                key.startsWith(prefSlash, cs)) {
                excl = ex;
                break;
            }
        }
    }
    m_unindexedCacheKey = key;
    m_unindexedCacheRet = ret;
    m_unindexedCacheExcl = excl;
    m_unindexedCacheMs = nowMs;
    if (excludedRoot) *excludedRoot = excl;
    return ret;
}

int XjsSearchWindow::PathBarHitAt(const QPointF& pt) const {
    if (!ShowSearchBreadcrumb() || m_L.editRect.width() <= 1) return -3;
    for (int i = 0; i < m_bcItems.size(); ++i) {
        /* 垂直方向外扩容差: 点在文字上下沿也算在段上 (相邻段水平间隔 15px 不会串) */
        if (m_bcItems.at(i).rect.adjusted(-1, -4, 1, 4).contains(pt))
            return m_bcItems.at(i).ellipsis ? -2 : i;
    }
    return -1;
}

/* 面包屑几何与命中缓存：与绘制共用同一份 m_bcItems，RecomputeLayout 后立即有效（不依赖背缓冲重绘） */
void XjsSearchWindow::BuildSearchBreadcrumbLayout() {
    m_bcItems.clear();
    m_bcHiddenLabels.clear();
    m_bcHiddenPaths.clear();
    const QRectF bar = m_L.editRect;
    if (!ShowSearchBreadcrumb() || bar.height() <= 0 || bar.width() <= 8) return;
    const QString scope = CurrentScopePath();
    if (scope.isEmpty()) return;

    QVector<QPair<QString, QString>> all;
    const QString rest = scope;
    int pos = 0;
#ifdef Q_OS_WIN
    const QChar sepCh = QLatin1Char('\\');
    if (rest.size() >= 2 && rest.at(1) == QLatin1Char(':')) {
        const QString root = rest.left(2);
        /* 盘根路径真实形态必须是 `C:\`；少了尾 '\' 会被路径归一化判成非绝对路径，
           点击根段后面包屑与目录范围都会丢。 */
        all.append({root, root + QStringLiteral("\\")});
        pos = 2;
        while (pos < rest.size() && rest.at(pos) == sepCh) ++pos;
    } else {
        all.append({scope, scope});
        pos = rest.size();
    }
#else
    const QChar sepCh = QLatin1Char('/');
    if (rest.startsWith(sepCh)) {
        all.append({QStringLiteral("/"), QStringLiteral("/")});
        pos = 1;
    }
#endif
    while (pos < rest.size()) {
        int next = pos;
        while (next < rest.size() && rest.at(next) != sepCh) ++next;
        const QString part = rest.mid(pos, next - pos);
        pos = next + 1;
        if (part.isEmpty()) continue;
        const QString prevPath = all.isEmpty() ? QString() : all.last().second;
        QString fullPath = prevPath;
        if (!fullPath.endsWith(sepCh)) fullPath += sepCh;
        fullPath += part;
        all.append({part, NormScopeDir(fullPath)});
    }
    const int n = all.size();
    if (n <= 0) return;

    const qreal fontPx = dims::kFontRow;
    const qreal sepW = 15, chipH = 22;
    const qreal chipY = bar.top() + (bar.height() - chipH) / 2.0;
    const qreal ellW = MeasureText(QStringLiteral("..."), fontPx, QFont::Bold) + 12;
    const qreal availW = bar.width() - 4;

    QVector<qreal> segW(n, 0);
    for (int i = 0; i < n; ++i) {
        const qreal natural = MeasureText(all[i].first, fontPx);
        segW[i] = qMin(qreal(240), natural) + 12;
    }
    auto foldW = [&](int keepFrom) {
        qreal w = segW[0] + sepW + ellW;
        if (keepFrom < n) w += sepW;
        for (int j = keepFrom; j < n; ++j) { if (j > keepFrom) w += sepW; w += segW[j]; }
        return w;
    };
    bool collapsed = false;
    int keepFrom = n;
    if (n > 1) {
        qreal fullW = (n - 1) * sepW;
        for (int i = 0; i < n; ++i) fullW += segW[i];
        if (fullW > availW) {
            collapsed = true;
            keepFrom = n - 1;
            while (keepFrom > 1 && foldW(keepFrom - 1) <= availW) --keepFrom;
        }
    }

    qreal fx = bar.left() + 2;
    auto pushSeg = [&](int idx) {
        m_bcItems.push_back({QRectF(fx, chipY, segW[idx], chipH), all[idx].first, all[idx].second, false});
        fx += segW[idx];
    };
    pushSeg(0);
    int nextIdx = 1;
    if (collapsed) {
        fx += sepW;
        m_bcItems.push_back({QRectF(fx, chipY, ellW, chipH), QStringLiteral("..."), QString(), true});
        fx += ellW;
        for (int j = 1; j < keepFrom; ++j) {
            m_bcHiddenLabels.push_back(all[j].first);
            m_bcHiddenPaths.push_back(all[j].second);
        }
        nextIdx = keepFrom;
    }
    for (int j = nextIdx; j < n; ++j) { fx += sepW; pushSeg(j); }
}

/* 搜索框内路径面包屑：替代未聚焦时的纯路径文字，画在 editRect 文本区（点段跳转，点空白聚焦编辑） */
void XjsSearchWindow::PaintSearchBreadcrumb(QPainter& p) {
    BuildSearchBreadcrumbLayout();
    const QRectF& bar = m_L.editRect;
    const Skin& s = m_skin;
    p.save();
    p.fillRect(QRectF(bar.left(), bar.top(), bar.width(), bar.height()), SearchBoxBg(s, false));
    if (m_bcItems.isEmpty()) { p.restore(); return; }

    QFont f = p.font();
    f.setPixelSize(dims::kFontRow);
    p.setFont(f);
    QFontMetricsF fm(f);

    p.setClipRect(bar);
    /* 相邻项之间的间隙中点统一画 chevron 分隔箭头 */
    p.setPen(QPen(s.textFaint, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    for (int i = 1; i < m_bcItems.size(); ++i) {
        const qreal cx = (m_bcItems.at(i - 1).rect.right() + m_bcItems.at(i).rect.left()) * 0.5;
        const qreal cy = bar.top() + bar.height() * 0.5;
        p.drawPolyline(QPolygonF{ QPointF(cx - 2.0, cy - 3.5),
                                  QPointF(cx + 2.0, cy),
                                  QPointF(cx - 2.0, cy + 3.5) });
    }
    for (int i = 0; i < m_bcItems.size(); ++i) {
        const BcItem& it = m_bcItems.at(i);
        const bool isCur = (!it.ellipsis && i == m_bcItems.size() - 1);
        const bool isHot = it.ellipsis ? (m_pathBarHover == -2) : (i == m_pathBarHover);
        if (isHot || isCur || it.ellipsis) {
            p.setPen(Qt::NoPen);
            p.setBrush(isHot ? s.rowHover : (isCur ? s.accentSoft : s.panel));
            p.drawRoundedRect(it.rect, 4, 4);
        }
        p.setPen(isHot ? s.accent : (isCur ? s.text : (it.ellipsis ? s.text : s.textDim)));
        const QString elided = it.ellipsis ? it.label
                                           : fm.elidedText(it.label, Qt::ElideMiddle, it.rect.width() - 8);
        p.drawText(it.rect, Qt::AlignCenter | Qt::AlignVCenter, elided);
    }
    p.restore();
}

void XjsSearchWindow::RecomputeLayout() {
    m_in.filterScroll = m_scroll.FilterScroll();
    m_in.showClear = !m_textEdit.text.isEmpty() || !m_tags.items.isEmpty();
    /* 参照 XjsHostedLayout 开头 XjsHostedPrune：窗口专属模式改作用域/插件禁用后，
       按当前档案名修剪失效来源（全失效的空来源胶囊保留，交给 QueryJson 报来源失效）。 */
    m_tags.PruneModeSources(Title());
    m_L = ComputeLayout(m_frame.WidthDip(), m_frame.HeightDip(), m_in);
    m_scroll.SetFilterScroll(qBound<qreal>(0, m_scroll.FilterScroll(), m_L.filterScrollMax));
    /* 胶囊条会把输入框左缘右移（编辑期搬进值区），所有输入/绘制/命中都读这份布局 */
    m_tags.Arrange(m_L, m_textEdit.text);
    ClampScroll();
    ClampHScroll();
    BuildSearchBreadcrumbLayout();
    EnsureEditCaretVisible();   /* 文字/布局变化后光标跟视（编辑器滚动是状态，参照 EnsureCaretVisible 调用位次） */
}

qreal XjsSearchWindow::RowHeight() const {
    const int vm = qBound(0, m_in.viewMode, 4);
    /* 内容档：列表型三视图行底多一条片段带（网格档不占） */
    return dims::kRowH[vm] + ((ContentSearch() && vm <= 2) ? dims::kSnippetBandH : 0);
}

int XjsSearchWindow::GridCols() const {
    const int vm = qBound(3, m_in.viewMode, 4);
    const qreal itemW = dims::kGridItemW[vm];
    /* 参照 XjsGridCols：可用宽 = 纵向滚动条带左缘 - 12 - 6（排除右缘滚动条带），
       不是 list.width()；否则滚动条可见时会多算一列、末列压在条带下。 */
    const qreal availW = m_L.vtrack.left() - m_L.list.left() - 18;
    return qMax(1, int(qMax<qreal>(itemW, availW) / itemW));
}

void XjsSearchWindow::DevSelectRow(int idx) {
    InvalidateSelStats();
    m_selection.Rows().clear();
    if (idx >= 0 && idx < RowCount()) {
        m_selection.Rows().insert(idx);
        m_selection.SetSelIndex(idx);
    }
    CaptureSelectionIds();
}

void XjsSearchWindow::DevSelectRowNamed(const QString& name) {
    for (int i = 0; i < RowCount(); ++i) {
        const RowInfo rd = Eng().Row(m_results.IdAt(i));
        if (!rd.valid) continue;
        if (rd.name.compare(name, Qt::CaseInsensitive) == 0 ||
            rd.path.compare(name, Qt::CaseInsensitive) == 0) {
            DevSelectRow(i);
            return;
        }
    }
}

void XjsSearchWindow::SetViewMode(int m) {
    if (m < 0 || m > 4) return;
    if (m == m_in.viewMode) return;
    /* 参照 XjsSetViewMode：锚点 = 视口首项，换算到新视图的行/列索引，
       保持内容位置不跳变（列表 1 列、网格 k 列；行高也随档位变）。 */
    const bool oldGrid = m_in.viewMode >= 3;
    const int oldCols = oldGrid ? GridCols() : 1;
    const qreal oldRowH = RowHeight();
    const int anchorItem = oldRowH > 0.5
        ? int(m_scroll.ScrollTop() / oldRowH) * oldCols
        : 0;
    m_in.viewMode = m;
    if (m_cfg) m_cfg->viewMode = m;   /* 当前档即时写档案，菜单/Ctrl+滚轮/API 同一落点 */
    RecomputeLayout();
    const bool newGrid = m >= 3;
    const int newCols = newGrid ? GridCols() : 1;
    const qreal newRowH = RowHeight();
    if (newRowH > 0.5 && newCols > 0) {
        const int newRows = newGrid
            ? (RowCount() + newCols - 1) / newCols
            : RowCount();
        const int maxOff = newRows > 0 ? newRows - 1 : 0;
        const int newOff = qBound(0, anchorItem / newCols, maxOff);
        m_scroll.SetScrollTop(qRound(qreal(newOff) * newRowH));
    }
    ClampScroll();
}

void XjsSearchWindow::SetPreviewVisible(bool on) {
    if (m_preview.Visible() == on) return;
    m_preview.SetVisible(on);
    m_in.previewVisible = on;
    if (!on) m_pluginPreviewPainted = false;
    RecomputeLayout();
    ClampScroll();
    if (m_previewVisibleHook) m_previewVisibleHook(on);
}

void XjsSearchWindow::SetPreviewWidth(int w) {
    const int n = qMax(dims::kPreviewMinW, w);
    /* 早退只看“布局是否真不用动”：视图宽度相等但 m_in 仍是构造默认 400 时，
       这里必须补一次同步，否则设置页把 460 再写一次也纠正不了布局。 */
    const bool layoutChanged = (n != m_preview.Width()) || (m_in.previewWidth != n) ||
                               (m_cfg && m_cfg->previewWidth != n);
    m_preview.SetWidth(n);
    m_in.previewWidth = n;
    if (m_cfg) m_cfg->previewWidth = n;   /* 拖完 PersistConfig 读的是这份 */
    if (!layoutChanged) return;
    RecomputeLayout();
    ClampScroll();
    if (m_previewGeometryHook) m_previewGeometryHook();
}

void XjsSearchWindow::TogglePreviewWidth() {
    const int mx = PreviewWidthMaxDip(m_frame.WidthDip());
    SetPreviewWidth((m_preview.Width() < mx) ? mx : dims::kPreviewDefW);
}

void XjsSearchWindow::SetSidebarWidth(int w) {
    const int n = qBound(dims::kSidebarMinW, w, dims::kSidebarMaxW);
    if (n == m_in.sidebarWidth && (!m_cfg || m_cfg->sidebarWidth == n)) return;
    m_in.sidebarWidth = n;
    if (m_cfg) m_cfg->sidebarWidth = n;   /* 拖完 PersistConfig 读的是这份 */
    RecomputeLayout();
}

int XjsSearchWindow::PreviewFileId() const {
    return m_preview.FileId(*this);
}

void XjsSearchWindow::PreviewPrepare() {
    m_preview.Prepare(*this);
}

void XjsSearchWindow::PreviewScrollBy(int lines) {
    m_preview.ScrollBy(lines, *this);
}

bool XjsSearchWindow::PreviewResizerHit(const QPointF& pt) const {
    return m_preview.ResizerHit(pt, *this);
}

void XjsSearchWindow::PluginPanelBegin() {
    /* 预览原本关着时，必须走 SetPreviewVisible：只翻 m_preview.Visible 不会更新
       m_in/布局，PanelBodyPx 仍是空的，插件首帧拿到 0×0 就位图空白。 */
    m_pluginPanelWasVisible = m_preview.Visible();
    if (!m_preview.Visible()) SetPreviewVisible(true);
    m_pluginPanel.Begin();
    m_preview.SetVisible(true);
    m_preview.Invalidate();
}

void XjsSearchWindow::PluginPanelEnd() {
    m_pluginPanel.End();
    /* 关聊天时按打开前状态恢复：原本没开预览就一起收起 (SDK 契约)。 */
    if (!m_pluginPanelWasVisible) SetPreviewVisible(false);
    m_preview.Invalidate();
}

void XjsSearchWindow::PluginPanelSetImage(const QImage& img) {
    m_pluginPanel.SetImage(img);
}

int XjsSearchWindow::PreviewCommandAt(const QPointF& pt) const {
    return m_preview.CommandAt(pt, *this);
}

void XjsSearchWindow::PreviewPluginBegin(int requestId, int fileId) {
    m_preview.PluginBegin(*this, requestId, fileId);
}

void XjsSearchWindow::PreviewPluginEnd() {
    m_preview.PluginEnd();
}

void XjsSearchWindow::PreviewPluginSetImage(int requestId, const QImage& img) {
    m_preview.PluginSetImage(*this, requestId, img);
}

void XjsSearchWindow::PreviewPluginSetText(int requestId, const QString& text) {
    m_preview.PluginSetText(*this, requestId, text);
}


qreal XjsSearchWindow::ListContentHeight() const {
    const int vm = qBound(0, m_in.viewMode, 4);
    if (vm >= 3) {
        const int cols = GridCols();
        return ((RowCount() + cols - 1) / cols) * RowHeight();
    }
    return RowCount() * RowHeight();
}

qreal XjsSearchWindow::ListViewHeight() const {
    /* 横条可见时底部让出整条带（带顶 = 横轨上缘）；滚动范围/裁剪/命中同源 */
    if (HScrollVisible())
        return qMax<qreal>(0, m_L.list.height()
                                  - (dims::kScrollHTrackGapBottom + dims::kScrollHTrackH));
    return m_L.list.height();
}

qreal XjsSearchWindow::ColumnsContentWidth() const {
    /* 内容宽 = 可见列按可用宽收缩/撑开后的实际布局宽 + 左右 padding，与当前滚动量无关 */
    return ColumnsGeometry(m_L, Columns(), false, PreviewVisible(), 0).contentWidth;
}

bool XjsSearchWindow::HScrollVisible() const {
    /* 0.5px 容差：压缩到刚好贴合可用宽时不因浮点误差闪出横条 */
    return m_L.listView && m_L.list.width() > 0 &&
           ColumnsContentWidth() > m_L.list.width() + 0.5;
}

qreal XjsSearchWindow::MaxHScroll() const {
    if (!HScrollVisible()) return 0;
    return qMax<qreal>(0, ColumnsContentWidth() - m_L.list.width());
}

void XjsSearchWindow::ClampHScroll() {
    const qreal max = MaxHScroll();
    m_scroll.SetHScroll(qBound<qreal>(0, m_scroll.HScroll(), max));
}

void XjsSearchWindow::SetHScroll(qreal px) {
    m_scroll.SetHScroll(px);
    ClampHScroll();
}

void XjsSearchWindow::ScrollHBy(qreal dx) {
    SetHScroll(m_scroll.HScroll() + dx);
}

bool XjsSearchWindow::VScrollVisible() const {
    const qreal view = ListViewHeight();
    return view > 0 && ListContentHeight() > view;
}

bool XjsSearchWindow::VScrollGeom(ScrollGeom* g) const {
    if (!g || !VScrollVisible()) return false;
    const qreal content = ListContentHeight();
    const qreal view = ListViewHeight();
    /* 横条可见时纵轨下缘让到横轨上缘，两条滚动条不在右下角叠画/抢命中。
       横条几何同样按纵轨左缘收口（见 HScrollGeom），右边角留一块空白。 */
    QRectF track = m_L.vtrack;
    if (HScrollVisible()) {
        const qreal hTop = m_L.list.bottom() - dims::kScrollHTrackGapBottom - dims::kScrollHTrackH;
        if (hTop > track.top()) track.setBottom(hTop);
    }
    const qreal trackH = track.height();
    if (trackH <= 0) return false;
    const qreal thumbH = qMax<qreal>(dims::kScrollThumbMin, view / content * trackH);
    const qreal maxScroll = qMax<qreal>(0, content - view);
    const qreal thumbY = track.top() +
        (maxScroll > 0 ? (m_scroll.ScrollTop() / maxScroll) * (trackH - thumbH) : 0);
    g->track = track;
    /* 用户口径：纵条 thumb 居中于轨带，不再贴右缘。 */
    const qreal thumbX = track.left() + (track.width() - dims::kScrollThumbW) / 2.0;
    g->thumb = QRectF(thumbX, thumbY, dims::kScrollThumbW, thumbH);
    g->maxScroll = maxScroll;
    return true;
}

bool XjsSearchWindow::HScrollGeom(ScrollGeom* g) const {
    if (!g || !HScrollVisible()) return false;
    const qreal trackL = m_L.list.left();
    /* 纵条可见时横轨右缘让到纵轨左缘，避免右下角两条轨道/thumb 互相重叠。 */
    qreal trackR = m_L.list.right() - (PreviewVisible() ? 0 : dims::kScrollHTrackPadNoPreview);
    if (VScrollVisible()) trackR = qMin(trackR, m_L.vtrack.left());
    const qreal trackW = trackR - trackL;
    if (trackW <= 0) return false;
    const qreal trackY = m_L.list.bottom() - dims::kScrollHTrackGapBottom - dims::kScrollHTrackH;
    const qreal smax = MaxHScroll();
    const qreal v = m_L.list.width();
    const qreal thumbW = qMax<qreal>(dims::kScrollThumbMin, v / (v + smax) * trackW);
    const qreal thumbX = trackL + (m_scroll.HScroll() / smax) * (trackW - thumbW);
    g->track = QRectF(trackL, trackY, trackW, dims::kScrollHTrackH);
    g->thumb = QRectF(thumbX, trackY, thumbW, dims::kScrollHTrackH);
    g->maxScroll = smax;
    return true;
}

bool XjsSearchWindow::FilterScrollGeom(ScrollGeom* g) const {
    if (!g || !m_L.filterScrollable) return false;
    g->track = m_L.filterScrollTrack;
    g->thumb = m_L.filterScrollThumb;
    g->maxScroll = m_L.filterScrollMax;
    return true;
}

/* ---- 整块自绘页 (list.paint BLOCK) 滚动: 轨道复用列表右侧 vtrack, thumb 样式与列表滚动条同源 ---- */
qreal XjsSearchWindow::ChartMaxScroll() const {
    return qMax<qreal>(0, m_chartContentH - m_L.list.height());
}

bool XjsSearchWindow::ChartScrollable() const {
    return m_chartView && m_chartContentH > m_L.list.height() + 0.5;
}

bool XjsSearchWindow::ChartScrollGeom(ScrollGeom* g) const {
    if (!g || !ChartScrollable()) return false;
    const qreal trackH = m_L.vtrack.height();
    if (trackH <= 0) return false;
    const qreal content = m_chartContentH;
    const qreal view = m_L.list.height();
    const qreal maxScroll = qMax<qreal>(0, content - view);
    const qreal thumbH = qMax<qreal>(dims::kScrollThumbMin, view / content * trackH);
    const qreal thumbY = m_L.vtrack.top() +
        (maxScroll > 0 ? (m_chartScrollY / maxScroll) * (trackH - thumbH) : 0);
    const qreal thumbX = m_L.vtrack.left() + (m_L.vtrack.width() - dims::kScrollThumbW) / 2.0;
    g->track = m_L.vtrack;
    g->thumb = QRectF(thumbX, thumbY, dims::kScrollThumbW, thumbH);
    g->maxScroll = maxScroll;
    return true;
}

void XjsSearchWindow::SetChartScrollY(qreal y) {
    const qreal v = qBound<qreal>(0, y, ChartMaxScroll());
    if (v == m_chartScrollY) return;
    m_chartScrollY = v;
}

bool XjsSearchWindow::SetChartScrollbarActive(bool hover, bool drag) {
    if (m_chartSbHover == hover && m_chartSbDrag == drag) return false;
    m_chartSbHover = hover;
    m_chartSbDrag = drag;
    return true;
}

void XjsSearchWindow::SetFilterScroll(qreal px) {
    const qreal v = qBound<qreal>(0, px, m_L.filterScrollMax);
    if (qAbs(v - m_scroll.FilterScroll()) < 0.5) return;
    m_scroll.SetFilterScroll(v);
    RecomputeLayout();
}

void XjsSearchWindow::ScrollFilterBy(qreal dx) {
    SetFilterScroll(m_scroll.FilterScroll() + dx);
}

QRectF XjsSearchWindow::RowClipRect() const {
    QRectF r = m_L.list;
    ScrollGeom vg;
    if (VScrollGeom(&vg)) r.setRight(vg.track.left());
    ScrollGeom hg;
    if (HScrollGeom(&hg)) r.setBottom(hg.track.top());
    return r;
}

int XjsSearchWindow::ScrollbarHoverAt(const QPointF& pt) const {
    ScrollGeom vg;
    if (VScrollGeom(&vg) && vg.thumb.contains(pt)) return 1;
    ScrollGeom hg;
    if (HScrollGeom(&hg) && hg.thumb.contains(pt)) return 2;
    return 0;
}

int XjsSearchWindow::MaxScroll() const {
    const qreal content = ListContentHeight();
    const qreal view = ListViewHeight();
    return qMax(0, int(content - view + 0.5));
}

void XjsSearchWindow::ClampScroll() {
    const int max = MaxScroll();
    if (m_scroll.ScrollTop() > max) m_scroll.SetScrollTop(max);
    if (m_scroll.ScrollTop() < 0) m_scroll.SetScrollTop(0);
}

void XjsSearchWindow::SetScroll(int px) {
    /* 整行对齐（现有版 XjsScrollTo 同口径：滚轮/拖滚动条/翻页一律落到行高整数倍，
       首行永远完整显示，不出半截行；网格档 = 格行同表）。全部纵滚路径的唯一入口，
       量化在这一处即全对齐 */
    const qreal rowH = RowHeight();
    if (rowH > 0)
        px = qRound(qreal(px) / rowH) * int(rowH);
    m_scroll.SetScrollTop(px);
    ClampScroll();
}

void XjsSearchWindow::ScrollBy(int dy) {
    SetScroll(m_scroll.ScrollTop() + dy);
}

QRectF XjsSearchWindow::RowRectForIndex(int idx) const {
    if (idx < 0 || idx >= RowCount()) return {};
    if (m_in.viewMode >= 3) {
        const int vm = qBound(3, m_in.viewMode, 4);
        const qreal itemW = dims::kGridItemW[vm];
        const qreal itemH = dims::kRowH[vm];
        const int cols = GridCols();
        const int r = idx / cols, c = idx % cols;
        const qreal x = m_L.list.left() + 12 + c * itemW;
        const qreal y = m_L.list.top() - m_scroll.ScrollTop() + r * itemH;
        return QRectF(x, y, itemW, itemH);
    }
    const QRectF clip = RowClipRect();
    const ColumnGeom g = ColumnsGeometry(m_L, Columns(), VScrollVisible(), PreviewVisible(), m_scroll.HScroll());
    qreal rowL = clip.left(), rowR = clip.right();
    if (g.n > 0) {
        rowL = qMax(clip.left(), g.xs[0] - dims::kCellPadX);
        rowR = qMin(clip.right(), g.xs[g.n - 1] + g.ws[g.n - 1] + dims::kCellPadX);
    }
    const qreal rowH = RowHeight();
    const qreal y = m_L.list.top() + idx * rowH - m_scroll.ScrollTop();
    return QRectF(rowL, y, qMax<qreal>(0, rowR - rowL), qMax<qreal>(0, rowH - dims::kRowGap));
}

int XjsSearchWindow::RowFileIdAt(int idx) const {
    if (idx < 0 || idx >= RowCount()) return -1;
    const RowInfo rd = RowData(idx);
    return rd.valid ? rd.fileId : -1;
}

int XjsSearchWindow::RowAtPoint(const QPointF& pt) const {
    const QRectF clip = RowClipRect();
    if (!clip.contains(pt)) return -1;
    if (m_in.viewMode >= 3) {
        const int vm = qBound(3, m_in.viewMode, 4);
        const qreal itemW = dims::kGridItemW[vm];
        const int cols = GridCols();
        const qreal rx = pt.x() - (m_L.list.left() + 12);
        if (rx < 0) return -1;
        const int col = int(rx / itemW);
        if (col < 0 || col >= cols) return -1;
        const qreal ry = pt.y() - m_L.list.top() + m_scroll.ScrollTop();
        if (ry < 0) return -1;
        const int row = int(ry / RowHeight());
        const int idx = row * cols + col;
        if (idx < 0 || idx >= RowCount()) return -1;
        return idx;
    }
    /* 行命中横向范围与绘制同源：首末可见列 ±8，夹回行裁剪区；列几何含横向滚动偏移 */
    const ColumnGeom g = ColumnsGeometry(m_L, Columns(), VScrollVisible(), PreviewVisible(), m_scroll.HScroll());
    if (g.n <= 0) return -1;
    const qreal rowL = qMax(clip.left(), g.xs[0] - dims::kCellPadX);
    const qreal rowR = qMin(clip.right(), g.xs[g.n - 1] + g.ws[g.n - 1] + dims::kCellPadX);
    if (pt.x() < rowL || pt.x() > rowR) return -1;
    const int idx = int((pt.y() - m_L.list.top() + m_scroll.ScrollTop()) / RowHeight());
    if (idx < 0 || idx >= RowCount()) return -1;
    return idx;
}

void XjsSearchWindow::SetHoverRow(int idx) {
    m_listFeedback.SetHoverRow(idx);
}

void XjsSearchWindow::SetFocusRow(int idx) {
    if (idx < -1 || idx >= RowCount()) return;
    m_selection.SetFocusRow(idx);
    CaptureSelectionIds();
}

void XjsSearchWindow::SetSelIndexKeepRows(int idx) {
    m_selection.SetSelIndex(idx);
    m_selection.SetFocusRow(idx);
    CaptureSelectionIds();
}

void XjsSearchWindow::SetSelectedIndex(int idx) {
    if (idx < -1 || idx >= RowCount()) return;
    InvalidateSelStats();
    m_selection.SetSelIndex(idx);
    m_selection.SetFocusRow(idx);
    m_selection.Rows().clear();
    if (idx >= 0 && m_results.IdAt(idx) >= 0) m_selection.Rows().insert(idx);   /* 组行只作焦点，不进选中集 */
    CaptureSelectionIds();
}

void XjsSearchWindow::ToggleSelected(int idx) {
    if (idx < 0 || idx >= RowCount()) return;
    if (m_results.IdAt(idx) < 0) return;   /* 聚合组行不是文件，不参与选中集 */
    InvalidateSelStats();
    if (m_selection.Rows().contains(idx)) {
        m_selection.Rows().remove(idx);
        if (m_selection.SelIndex() == idx) m_selection.SetSelIndex(m_selection.Rows().isEmpty() ? -1 : *m_selection.Rows().constBegin());
    } else {
        m_selection.Rows().insert(idx);
        m_selection.SetSelIndex(idx);
    }
    m_selection.SetFocusRow(idx);
    CaptureSelectionIds();
}

void XjsSearchWindow::SelectRange(int from, int to) {
    if (RowCount() <= 0) return;
    InvalidateSelStats();
    if (from < 0) from = 0;
    if (to < 0) to = RowCount() - 1;
    if (from > to) std::swap(from, to);
    /* 参照 XjsSelectRange：扩选前先清旧集合，再按行型只收文件行（组行不参与） */
    m_selection.Rows().clear();
    if (m_results.EngineBacked()) {
        for (int i = from; i <= to && i < RowCount(); ++i) m_selection.Rows().insert(i);
    } else {
        for (int i = from; i <= to && i < RowCount(); ++i)
            if (m_results.IdAt(i) >= 0) m_selection.Rows().insert(i);
    }
    m_selection.SetSelIndex(to);
    m_selection.SetFocusRow(to);
    CaptureSelectionIds();
}

void XjsSearchWindow::SelectAllRows() {
    InvalidateSelStats();
    m_selection.Rows().clear();
    /* 宿主选中集按行号存是 Qt 多窗/每窗选中的既定口径，不改成引擎整集标记；
       这里只把哈希表一次预留到位，避免百万级全选反复 rehash。 */
    m_selection.Rows().reserve(RowCount());
    if (m_results.EngineBacked()) {
        /* 普通结果每行都是文件行：全选直接按下标建，别为 4.6M 行逐行问引擎要 ID。 */
        for (int i = 0; i < RowCount(); ++i) m_selection.Rows().insert(i);
    } else {
        for (int i = 0; i < RowCount(); ++i)
            if (m_results.IdAt(i) >= 0) m_selection.Rows().insert(i);
    }
    if (m_selection.FocusRow() < 0) {
        if (m_results.EngineBacked()) {
            if (RowCount() > 0) m_selection.SetFocusRow(0);
        } else {
            for (int i = 0; i < RowCount(); ++i)
                if (m_results.IdAt(i) >= 0) { m_selection.SetFocusRow(i); break; }
        }
    }
    m_selection.SetSelIndex(m_selection.Rows().isEmpty() ? -1 : *m_selection.Rows().constBegin());
    CaptureSelectionIds();
}

void XjsSearchWindow::ApplyMarqueeSpans(const QVector<QPair<int,int>>& spans) {
    InvalidateSelStats();
    m_selection.Rows().clear();
    const bool engineAllFiles = m_results.EngineBacked();
    for (const auto& sp : spans)
        for (int i = sp.first; i <= sp.second && i < RowCount(); ++i) {
            if (engineAllFiles || m_results.IdAt(i) >= 0)
                m_selection.Rows().insert(i);   /* 组行不是文件：不可选 */
        }
    CaptureSelectionIds();
}

void XjsSearchWindow::ClearRowSelection() {
    InvalidateSelStats();
    m_selection.Rows().clear();
    m_selection.SetSelIndex(-1);
    m_selection.SetFocusRow(-1);
    CaptureSelectionIds();
}

void XjsSearchWindow::PruneSelection() {
    InvalidateSelStats();
    const int n = RowCount();
    for (auto it = m_selection.Rows().begin(); it != m_selection.Rows().end();) {
        if (*it < 0 || *it >= n) it = m_selection.Rows().erase(it);
        else ++it;
    }
    if (m_selection.SelIndex() >= n) m_selection.SetSelIndex(n > 0 ? n - 1 : -1);
    if (m_selection.FocusRow() >= n) m_selection.SetFocusRow(n > 0 ? n - 1 : -1);
    CaptureSelectionIds();
}

int XjsSearchWindow::HeaderColumnAt(const QPointF& pt) const {
    if (m_L.listHead.height() <= 0 || !m_L.listHead.contains(pt)) return -1;
    const ColumnGeom g = ColumnsGeometry(m_L, Columns(), VScrollVisible(), PreviewVisible(), m_scroll.HScroll());
    for (int i = 0; i < g.n; ++i) {
        if (pt.x() >= g.xs[i] && pt.x() < g.xs[i] + g.ws[i]) return i;
    }
    return -1;
}

int XjsSearchWindow::ColumnHandleAt(const QPointF& pt) const {
    if (m_L.listHead.height() <= 0 || !m_L.listHead.contains(pt)) return -1;
    const ColumnGeom g = ColumnsGeometry(m_L, Columns(), VScrollVisible(), PreviewVisible(), m_scroll.HScroll());
    for (int i = 0; i < g.n; ++i) {
        const qreal bx = g.xs[i] + g.ws[i];
        if (pt.x() >= bx - 4 && pt.x() <= bx + 4) return i;   /* 全部边界，含最后一列右缘 */
    }
    return -1;
}

bool XjsSearchWindow::ColumnResizeStart(const QPointF& pt) {
    const int h = ColumnHandleAt(pt);
    if (h < 0) return false;
    /* 起拖先记渲染宽快照：存储宽 ≠ 渲染宽（弹性伸展 / 溢出压缩），
       第一次移动时据此冻结被拖列及其左侧列（见 ColumnResizeMove）。 */
    const ColumnGeom g = ColumnsGeometry(m_L, Columns(), VScrollVisible(), PreviewVisible(), m_scroll.HScroll());
    m_colResizeN = qMin(g.n, int(ColumnSet::MAX));
    for (int i = 0; i < m_colResizeN; ++i) m_colResizeW[i] = g.ws[i];
    m_colResizeFrozen = false;
    m_colHeader.BeginResize(h, pt.x());
    return true;
}

bool XjsSearchWindow::ColumnResizeMove(const QPointF& pt) {
    int add = 0;
    if (!m_colHeader.ResizeStep(pt.x(), &add)) return false;
    const int h = m_colHeader.ResizeIndex();
    const int full = ColumnVisibleToFull(Columns(), h);
    if (full < 0) return false;
    ColumnSet& set = ColumnsMut();
    bool changed = false;
    if (!m_colResizeFrozen) {
        /* 冻结：被拖列及其左侧可见列按起拖时的渲染宽转固定列。
           左侧列不再参与弹性伸展/溢出压缩 → 边界跟着光标走；被拖列也从眼前的位置起算，
           不会一动手就跳回存储宽。右侧列照旧自适应，吸收拖出来的差额。 */
        m_colResizeFrozen = true;
        changed = true;   /* 冻结本身也可能改动右侧列的分配，这一帧必须重画 */
        for (int i = 0; i <= h && i < m_colResizeN; ++i) {
            const int f = ColumnVisibleToFull(set, i);
            if (f < 0) continue;
            set.arr[f].width = qBound(50, qRound(m_colResizeW[i]), 800);
            set.arr[f].flex = false;
        }
    }
    const int oldW = set.arr[full].width;
    const int newW = qBound(50, oldW + add, 800);
    set.arr[full].flex = false;   /* 用户拖宽即接管为固定列（源样式 flex 清空） */
    if (newW == oldW) return changed;
    set.arr[full].width = newW;
    return true;   /* 拖动期不夹横向滚动量（夹了手柄会被拽离光标），松开再夹 */
}

void XjsSearchWindow::ColumnResizeEnd() {
    m_colHeader.EndResize();
    m_colResizeFrozen = false;
    ClampHScroll();
}

void XjsSearchWindow::ColumnCancelGesture() {
    m_colHeader.Cancel();
    m_colResizeFrozen = false;
    ClampHScroll();
}

bool XjsSearchWindow::ColumnPressStart(const QPointF& pt) {
    if (m_L.listHead.height() <= 0 || !m_L.listHead.contains(pt)) return false;
    const int idx = HeaderColumnAt(pt);
    if (idx < 0) return false;
    m_colHeader.BeginPress(idx, pt.x(), pt.y());
    return true;
}

bool XjsSearchWindow::ColumnPressMove(const QPointF& pt) {
    const ColumnHeaderGesture::Move move = m_colHeader.MovePress(pt.x(), pt.y());
    if (move == ColumnHeaderGesture::Move::None) return false;
    if (move == ColumnHeaderGesture::Move::Dragging) {
        const ColumnGeom g = ColumnsGeometry(m_L, Columns(), VScrollVisible(), PreviewVisible(), m_scroll.HScroll());
        int drop = g.n;
        for (int i = 0; i < g.n; ++i) {
            if (pt.x() < g.xs[i] + g.ws[i] / 2.0) { drop = i; break; }
        }
        m_colHeader.SetDropTo(drop);
    }
    return true;   /* 待定中也吃掉移动，按住不动不误触列表 */
}

int XjsSearchWindow::ColumnPressEnd() {
    const ColumnHeaderGesture::PressEnd end = m_colHeader.TakePress();
    const int from = end.from;
    if (from < 0) return -3;
    if (!end.moved) return from;   /* 单击表头 = 按该列排序（调用方用返回值） */

    int vn = 0;
    for (int i = 0; i < Columns().n; ++i)
        if (Columns().arr[i].visible) ++vn;
    if (end.dropTo < 0 || end.dropTo > vn || end.dropTo == from) return -2;
    ColumnMoveVisible(ColumnsMut(), from, end.dropTo);
    ClampHScroll();
    return -1;
}

bool XjsSearchWindow::ColumnAutoFit(int visIdx) {
    if (m_L.listHead.height() <= 0 || visIdx < 0 || RowCount() <= 0) return false;
    const int full = ColumnVisibleToFull(Columns(), visIdx);
    if (full < 0) return false;
    const ColSpec& col = Columns().arr[full];
    const QFont headFont = App::Get().UiFont(dims::kFontHead, QFont::Normal);
    const QFontMetricsF headFm(headFont);
    qreal maxW = headFm.horizontalAdvance(Tr(col.labelKey)) + 24;
    const QString field = col.sortField ? QString::fromUtf8(col.sortField) : QString();
    const qreal fontPx = (field == QStringLiteral("文件夹") || field == QStringLiteral("修改时间")
                          || field == QStringLiteral("创建时间") || field == QStringLiteral("访问时间"))
                             ? dims::kFontTiny
                             : ((field == QStringLiteral("别名") || field == QStringLiteral("文件属性"))
                                    ? dims::kFontDim : dims::kFontRow);
    const QFont cellFont = App::Get().UiFont(fontPx, QFont::Normal);
    const QFontMetricsF cellFm(cellFont);
    const qreal rowH = RowHeight();
    const int first = qMax(0, int(m_scroll.ScrollTop() / qMax<qreal>(1, rowH)));
    const int last = qMin(RowCount() - 1, int((m_scroll.ScrollTop() + m_L.list.height()) / qMax<qreal>(1, rowH)) + 1);
    for (int idx = first; idx <= last; ++idx) {
        const int id = m_results.IdAt(idx);
        if (id < 0) continue;
        const RowInfo rd = RowData(idx);
        if (!rd.valid) continue;
        const QString t = ColumnTextFor(col, rd, Eng());
        if (t.isEmpty()) continue;
        maxW = qMax(maxW, cellFm.horizontalAdvance(t) + 24);
    }
    const int logical = qBound(50, int(maxW + 0.5), 800);
    if (Columns().arr[full].width == logical && !Columns().arr[full].flex) return false;
    ColumnsMut().arr[full].width = logical;
    ColumnsMut().arr[full].flex = false;
    ClampHScroll();
    return true;
}

bool XjsSearchWindow::SidebarCloseHit(const QPointF& pt) const {
    /* 渲染帧回写的命中矩形（与 ✕ 绘制同源，不再各处手算偏移） */
    return m_L.sideClose.width() > 1 && m_L.sideClose.contains(pt);
}

bool XjsSearchWindow::PluginSidebarItemHit(const QPointF& pt, int* group, int* item) const {
    for (const SidebarHit& h : m_L.sideHits) {
        if (!h.rect.contains(pt)) continue;
        if (group) *group = h.group;
        if (item) *item = h.item;
        return true;
    }
    return false;
}

int XjsSearchWindow::PluginSidebarHeadAt(const QPointF& pt) const {
    /* 后画的标题盖前画的：与渲染顺序一致，倒序命中 */
    for (int i = m_L.sideHeads.size() - 1; i >= 0; --i)
        if (m_L.sideHeads[i].rect.contains(pt)) return m_L.sideHeads[i].group;
    return -1;
}

/* 侧栏几何与参照侧栏同一套常量：首留白 4 / 标题 24 / 项 30 + 隙 2 / 末尾 2。 */
qreal XjsSearchWindow::SidebarContentHeight() const {
    if (m_L.side.width() <= 1) return 0;
    qreal h = 4;
    for (const PluginSidebarGroup& g : m_sidebar.Groups()) {
        if (!g.title.isEmpty()) h += 24;
        if (!g.folded) h += g.items.size() * (30 + 2);
    }
    return h + 2;
}

qreal XjsSearchWindow::SidebarMaxScroll() const {
    if (m_L.side.width() <= 1) return 0;
    return qMax<qreal>(0, SidebarContentHeight() - m_L.side.height());
}

void XjsSearchWindow::ClampSidebarScroll() {
    m_sidebar.ClampScroll(SidebarMaxScroll());
}

void XjsSearchWindow::SidebarWheel(int delta) {
    const qreal step = qreal(delta) / 120.0 * 30.0 * 3.0;   /* 每格 3 行 */
    m_sidebar.SetScroll(qBound<qreal>(0, m_sidebar.Scroll() - step, SidebarMaxScroll()));
    /* 命中表立刻按新偏移重算：宿主随后 UpdateHover 用的就是滚动后的行位置，
       不会拿旧行号让高亮留在已经被滚走的另一行上。 */
    SidebarSyncHits(m_L, m_sidebar.Groups(), m_sidebar.Scroll());
}

bool XjsSearchWindow::SidebarThumbPress(const QPointF& pt) {
    if (m_L.sideThumb.width() <= 1 || !m_L.sideThumb.contains(pt)) return false;
    m_sidebar.BeginThumbDrag(pt.y() - m_L.sideThumb.top());
    return true;
}

bool XjsSearchWindow::SidebarThumbMove(const QPointF& pt) {
    if (!m_sidebar.ThumbDragging()) return false;
    /* 轨道与渲染同源（标题带下缘起），拖动/滚轮换算不各写一套偏移 */
    const qreal trackTop = m_L.sideThumbTrack.top();
    const qreal trackH = m_L.sideThumbTrack.height();
    const qreal thumbH = m_L.sideThumb.height();
    const qreal span = trackH - thumbH;
    const qreal mx = SidebarMaxScroll();
    if (mx > 0 && span > 1) {
        m_sidebar.SetScroll(qBound<qreal>(0, (pt.y() - m_sidebar.ThumbGrab() - trackTop) / span * mx, mx));
        SidebarSyncHits(m_L, m_sidebar.Groups(), m_sidebar.Scroll());
    }
    return true;
}

bool XjsSearchWindow::SidebarThumbRelease() {
    return m_sidebar.EndThumbDrag();
}

bool XjsSearchWindow::SidebarResizerHit(const QPointF& pt) const {
    if (!m_in.showSidebar || m_L.side.width() <= 1) return false;
    const qreal edge = m_L.side.right();
    return pt.x() >= edge - dims::kSidebarResizerHitPad &&
           pt.x() <= edge + dims::kSidebarResizerHitPad &&
           pt.y() >= m_L.side.top() && pt.y() <= m_L.side.bottom();
}

bool XjsSearchWindow::SidebarCtaHit(const QPointF& pt) const {
    return !m_L.sideCta.isEmpty() && m_L.sideCta.contains(pt);
}

int XjsSearchWindow::SelectedFileId() const {
    if (m_selection.SelIndex() < 0 || m_selection.SelIndex() >= m_results.Count()) return -1;
    return m_results.IdAt(m_selection.SelIndex());
}

/* FileId → 当前显示行号（参照 SDK 的「选中按文件ID存储, 与列表索引无关」）。
   普通结果直接问引擎（按当前排序二分，索引漂移后仍能定位）；聚合树的组行/成员行是
   宿主本地拼装的，引擎结果数组里没有，表小（组数+展开成员）时扫一遍兜底。
   超大普通结果不在本地 O(n) 兜底：引擎查不到就是该文件已不在结果集里。 */
int XjsSearchWindow::RowOfFileId(int fileId) const {
    if (fileId < 0) return -1;
    const int idx = Eng().IndexOfFileId(fileId);
    if (idx >= 0 && idx < m_results.Count() && m_results.IdAt(idx) == fileId) return idx;
    /* 只有本地拼装行（组行/展开成员）才值得扫表；普通引擎结果查不到就是不在结果集，
       再扫一遍等于白花几十万次按行取 ID。 */
    if (!m_results.EngineBacked() && m_results.Count() <= 200000) {
        for (int i = 0; i < m_results.Count(); ++i)
            if (m_results.IdAt(i) == fileId) return i;
    }
    return -1;
}

/* 参照现有版 XjsEnsureRowData：按显示行号缓存，fileId 变了即视为换血重取。
   缓存上限 4096 条（超限整体清空），只为可见行/小表服务，不做全结果镜像。
   内容片段每帧从引擎片段表回填，因此缓存不会把“稍后才到”的命中片段挡掉。 */
RowInfo XjsSearchWindow::RowData(int idx) const {
    if (idx < 0 || idx >= m_results.Count()) return RowInfo();
    const int id = m_results.IdAt(idx);
    if (id < 0) return Eng().Row(id);   /* 聚合组行：第一组为 -1，不能当空行 */
    RowInfo rd;
    if (m_rowCache.Get(idx, id, &rd)) {
        Eng().FillSnippet(rd);
        return rd;
    }
    rd = Eng().Row(id);
    if (!rd.valid) return rd;
    m_rowCache.Put(idx, id, rd);
    return rd;
}

void XjsSearchWindow::ClearRowCache() {
    m_rowCache.Clear();
}

void XjsSearchWindow::InvalidateRowCacheForIds(const QSet<int>& ids) {
    m_rowCache.InvalidateFileIds(ids);
}

/* 参照 XjsSelStatsGet：>10,000 条只报条数，不逐行取 size；≤10,000 条结果缓存。
   状态栏每次重绘都调它，但只有选中集变更（脏标志）或 80ms 节流到期才真正扫，选中集不动不扫。 */
void XjsSearchWindow::SelStatsNow(int* count, qint64* bytes, int* files, int* dirs) {
    *count = m_selection.Rows().size();
    if (bytes) *bytes = 0;
    if (files) *files = 0;
    if (dirs) *dirs = 0;
    if (*count <= 0) {
        m_selection.SetStatsBytes(0);
        m_selection.SetStatsFiles(0);
        m_selection.SetStatsDirs(0);
        m_selection.SetStatsCount(0);
        m_selection.SetStatsDirty(false);
        return;
    }
    if (*count != m_selection.StatsCount()) m_selection.MarkStatsDirty();
    /* 原版是“脏标志 + 80ms 节流”，不是每帧/每 80ms 定时重算：同一选中集不动就不扫。
       条数变了立即重算（避免状态栏条数和合计大小短暂不一致）；同条数切换选中时最多 80ms 一次。 */
    if (m_selection.StatsDirty()) {
        const bool sameCountThrottled = m_selection.StatsCount() == *count && m_selection.StatsCount() >= 0
                                        && m_selection.StatsClock().isValid()
                                        && m_selection.StatsClock().elapsed() < 80;
        if (!sameCountThrottled) {
            qint64 b = 0;
            int f = 0, d = 0;
            if (*count <= 10000) {
                for (int row : m_selection.Rows()) {
                    if (row < 0 || row >= m_results.Count()) continue;
                    const RowInfo rd = Eng().Row(m_results.IdAt(row));
                    if (!rd.valid) continue;
                    if (rd.isDir) { ++d; continue; }
                    if (rd.isDrive) continue;
                    b += rd.size;
                    ++f;
                }
            }
            m_selection.SetStatsBytes(b);
            m_selection.SetStatsFiles(f);
            m_selection.SetStatsDirs(d);
            m_selection.SetStatsCount(*count);
            m_selection.SetStatsDirty(false);
            m_selection.StatsClock().start();
        }
    }
    if (bytes) *bytes = m_selection.StatsBytes();
    if (files) *files = m_selection.StatsFiles();
    if (dirs) *dirs = m_selection.StatsDirs();
}

void XjsSearchWindow::CaptureSelectionIds() {
    /* 与行快照同步抓：此刻行号还和引擎结果对齐，IdAt 是唯一可信的“这一行是谁”。
       换血之后再抓就晚了 —— 引擎结果早已换过，旧行号问到的是新一行的人。 */
    static constexpr int kIdSnapshotCap = 500000;   /* 超过: Ctrl+A 全选档, 不复制第二份大表 */
    m_selection.SetSelId(-1);
    m_selection.SetFocusId(-1);
    const auto& rows = m_selection.Rows();
    if (rows.size() > kIdSnapshotCap) {
        m_selection.ClearFileIds();
        return;
    }
    QVector<int> ids;
    ids.reserve(rows.size());
    for (int row : rows) {
        const int id = (row >= 0 && row < m_results.Count()) ? m_results.IdAt(row) : -1;
        if (id >= 0) ids.push_back(id);   /* 组行不是文件，不进快照 */
    }
    m_selection.SetFileIds(std::move(ids));
    const int si = m_selection.SelIndex();
    m_selection.SetSelId((si >= 0 && si < m_results.Count()) ? m_results.IdAt(si) : -1);
    const int fi = m_selection.FocusRow();
    m_selection.SetFocusId((fi >= 0 && fi < m_results.Count()) ? m_results.IdAt(fi) : -1);
}

bool XjsSearchWindow::SelectionDrifted() const {
    if (m_selection.Rows().isEmpty()) return false;
    /* 超大选中集（Ctrl+A）不在每个同步拍逐 ID 查引擎：那是几百万次二分。
       数量变化的换血路径仍会按文件ID重映射，这里只守住普通多选场景。 */
    if (m_selection.Rows().size() > 4096) return false;
    if (!m_selection.IdsValid()) return false;   /* 没快照就不猜，交给换血路径 */
    /* 主选中行单独核对：多选里重排后主选中行可能落到另一个“仍在选中集里”的文件上 */
    const int selId = m_selection.SelId();
    const int si = m_selection.SelIndex();
    if (selId >= 0 && (si < 0 || si >= m_results.Count() || m_results.IdAt(si) != selId)) return true;
    /* 用“选中那一刻记下的 ID 表”核对：任何一行现在装的文件不在表里 = 行号已错位。
       这比逐行 IndexOfFileId 便宜得多（后者在空词直读 500 万行时是一次线性全扫）。 */
    QSet<int> ids;
    ids.reserve(m_selection.FileIds().size());
    for (int id : m_selection.FileIds()) ids.insert(id);
    for (int row : m_selection.Rows()) {
        if (row < 0 || row >= m_results.Count()) return true;
        const int id = m_results.IdAt(row);
        if (id < 0) continue;                 /* 组行不是文件，聚合态由组构建路径处理 */
        if (!ids.contains(id)) return true;   /* 位置变了或文件已不在结果集 */
    }
    return false;
}

void XjsSearchWindow::SetResults(const QVector<int>& ids) {
    ApplyResultSource(ids.size(), &ids, {}, true);
}

void XjsSearchWindow::SetEngineResults(int count, std::function<int(int)> idAt) {
    ApplyResultSource(qMax(0, count), nullptr, std::move(idAt), false);
}

void XjsSearchWindow::GrowEngineResults(int count) {
    if (!m_results.EngineBacked()) return;   /* 首次增量由调用方 SetEngineResults 建行源 */
    m_results.GrowEngineCount(count);
    ClampScroll();
}

void XjsSearchWindow::FreezeVisibleResults() {
    if (!m_results.EngineBacked() || RowCount() <= 0) return;
    const qreal rowH = qMax<qreal>(1.0, RowHeight());
    const int first = qBound(0, int(m_scroll.ScrollTop() / rowH), RowCount() - 1);
    const int last = qBound(first, int((m_scroll.ScrollTop() + m_L.list.height()) / rowH), RowCount() - 1);
    m_results.FreezeVisible(first, last);
}

void XjsSearchWindow::ApplyResultSource(int count, const QVector<int>* localIds,
                                        std::function<int(int)> idAt, bool comparePrefix) {
    /* 结果集换血：参照 SDK「选中按文件ID存储, 与列表索引无关」——先把选中/主选中/
       焦点/悬停折成文件ID，换血后按文件ID反查新行号。文件同步新增/删除/重排时，
       幸存文件仍保持选中，不会因行号整体位移而跑到别的行上或整段丢失。
       剪切灰显仍按行号记（参照 g_cutSet 口径，换血即作废）。 */
    m_selection.CutRows().clear();
    const int oldCount = m_results.Count();
    const int renameId = m_rename.Active() ? m_rename.FileId() : -1;   /* 换血前快照：行内重命名按ID找回行 */
    /* 选中/主选中/焦点的文件ID必须用“选中那一刻”的快照：调用这条时引擎结果往往已经
       先换血了（同步新增/删除、软重跑完成），再拿 rows/SelIndex 问 IdAt 得到的是
       新结果里同一行号上的另一个文件 —— 行号整体位移时选中就会甩到相邻文件上。 */
    const bool haveIds = m_selection.IdsValid();
    const int primaryId = haveIds ? m_selection.SelId()
        : ((m_selection.SelIndex() >= 0 && m_selection.SelIndex() < oldCount)
               ? m_results.IdAt(m_selection.SelIndex()) : -1);
    const int focusId = haveIds ? m_selection.FocusId()
        : ((m_selection.FocusRow() >= 0 && m_selection.FocusRow() < oldCount)
               ? m_results.IdAt(m_selection.FocusRow()) : -1);
    const int hoverRow = m_listFeedback.HoverRow();
    const int hoverId = (hoverRow >= 0 && hoverRow < oldCount) ? m_results.IdAt(hoverRow) : -1;
    /* 超大结果集全选（Ctrl+A）：别把几百万个ID再复制进一个 QSet（双份内存）；
       全选语义在换血后就是“新表所有文件行仍全选”，直接按下标重建。 */
    const bool allHuge = oldCount > 200000 && m_selection.Rows().size() >= oldCount;
    QSet<int> selIds;
    if (!allHuge) {
        if (haveIds) {
            selIds.reserve(m_selection.FileIds().size());
            for (int id : m_selection.FileIds()) selIds.insert(id);
        } else {
            selIds.reserve(m_selection.Rows().size());
            for (int row : m_selection.Rows()) {
                if (row >= 0 && row < oldCount && m_results.IdAt(row) >= 0) selIds.insert(m_results.IdAt(row));
            }
        }
    }
    /* 完成时本地 ids 是增量结果的超集：前缀相同就保留滚动，避免慢查询跑完跳回顶部。
       引擎结果不逐行比较：没有本地表可比，也不为比较再复制一份。 */
    bool samePrefix = false;
    if (comparePrefix && localIds && oldCount > 0 && localIds->size() >= oldCount) {
        samePrefix = true;
        for (int i = 0; i < oldCount; ++i) {
            if (localIds->at(i) != m_results.IdAt(i)) { samePrefix = false; break; }
        }
    }
    if (localIds) m_results.SetLocalIds(*localIds);
    else m_results.SetEngineIds(count, std::move(idAt));
    /* D-460：只有本地行源（组行/目录树/增量拼装）才需要整表清缓存 —— 那些行的行号语义
       会被整份重建。引擎行源的缓存本来就是「行号 + 文件ID」双键校验（RowData 里
       Get(idx, id) 比对当前 ID，不一致才算未命中），换血后没换人的行继续命中。
       此前不分行源一律清空，代价是空词全量列表每来一个文件就换血一次、下一次绘制要把
       视口 30 行全部重取重排（实测整帧 9ms、1 次/秒 ≈ 0.9% 单核），清缓存纯属自伤。 */
    if (localIds) m_rowCache.Clear();
    InvalidateSelStats();
    m_selection.Rows().clear();
    const int newCount = m_results.Count();
    /* 小结果集/聚合树直接扫一遍（组行与成员行都在本地表里，一视同仁）；
       超大普通结果 + 少量选中走引擎按FileId反查（几行选中别为一次换血扫全表）；
       超大结果 + 超大选中（Ctrl+A）只能扫一遍，用哈希查表把 O(n×m) 压成 O(n)。 */
    const bool scanAll = newCount <= 200000 || selIds.size() > 4096;
    QVector<int> foundIds;                    /* 本轮真正找回的选中ID（回填快照用） */
    int firstRow = -1, firstRowId = -1;       /* 主选中失效时落到的最前一行及其ID */
    if (!allHuge) foundIds.reserve(selIds.size());
    if (allHuge) {
        if (m_results.EngineBacked()) {
            /* 普通结果每行都是文件行：全选直接按下标建，别逐行问引擎要 ID。 */
            for (int i = 0; i < newCount; ++i) m_selection.Rows().insert(i);
        } else {
            for (int i = 0; i < newCount; ++i)
                if (m_results.IdAt(i) >= 0) m_selection.Rows().insert(i);
        }
    } else if (scanAll) {
        for (int i = 0; i < newCount; ++i) {
            const int id = m_results.IdAt(i);
            if (id >= 0 && selIds.contains(id)) {
                m_selection.Rows().insert(i);
                foundIds.push_back(id);
                if (firstRow < 0 || i < firstRow) { firstRow = i; firstRowId = id; }
            }
        }
    } else {
        for (int id : selIds) {
            const int row = RowOfFileId(id);
            if (row >= 0) {
                m_selection.Rows().insert(row);
                foundIds.push_back(id);
                if (firstRow < 0 || row < firstRow) { firstRow = row; firstRowId = id; }
            }
        }
    }
    int newSelIndex = primaryId >= 0 ? RowOfFileId(primaryId) : -1;
    int newSelId = -1;
    if (primaryId >= 0 && newSelIndex >= 0 && m_selection.Rows().contains(newSelIndex)) {
        newSelId = primaryId;
    } else if (!m_selection.Rows().isEmpty()) {
        newSelIndex = firstRow;               /* 主选中已不在结果里：落到最前的幸存选中行 */
        newSelId = firstRowId;
    } else {
        newSelIndex = -1;
    }
    const int newFocusRow = focusId >= 0 ? RowOfFileId(focusId) : -1;
    m_selection.SetSelIndex(newSelIndex);
    m_selection.SetFocusRow(newFocusRow);
    m_listFeedback.SetHoverRow(hoverId >= 0 ? RowOfFileId(hoverId) : -1);
    /* 快照用本轮找回的ID直接回填，不能再逐行 IdAt 现读：引擎归并随时可能在同一行上换人，
       读回来的邻居ID会把快照带错，下一拍就按错的ID继续漂。 */
    if (haveIds && !allHuge) {
        m_selection.SetFileIds(std::move(foundIds));
        m_selection.SetSelId(newSelId);
        m_selection.SetFocusId(newFocusRow >= 0 ? focusId : -1);
    } else {
        m_selection.ClearFileIds();   /* 没快照/全选档：保持旧的按行折叠口径 */
    }
    /* 正在行内改名的文件被重排顶开：编辑框跟文件走到新行；文件已不在结果里就收掉编辑态
       （提交按 OldPath 走，行号只影响编辑框画在哪一行）。 */
    if (renameId >= 0 && m_rename.Active()) {
        const int newRenameRow = RowOfFileId(renameId);
        if (newRenameRow >= 0) m_rename.SetIndex(newRenameRow);
        else m_rename.EndEditing();
    }
    if (!samePrefix) {
        m_scroll.ResetOffsets();
    }
    ClampScroll();
}

void XjsSearchWindow::SetSearchProgress(int scanned, int total, int found) {
    m_searchStatus.SetSearchProgress(scanned, total, found);
}

TitlebarState XjsSearchWindow::TitlebarNow() const {
    TitlebarState st;
    const SearchChromeHoverValues& hov = m_chromeHover.Values();
    st.active = m_titlebarActive;
    st.searchFocused = m_frame.SearchFocused();
    st.hoverMenu = hov.menu;
    st.hoverMode = hov.mode;
    st.hoverClear = hov.clear;
    st.hoverHistory = hov.history;
    st.hoverFilter = hov.filter;
    st.hoverFilterChip = hov.filterChip;
    st.hoverFilterChipArrow = hov.filterChipArrow;
    st.filterScrollHover = m_scroll.FilterScrollHover();
    st.filterScrollDragging = m_scroll.FilterScrollDragging();
    st.hoverOverflow = hov.overflow;
    st.hoverWndBtn = hov.wndBtn;
    st.hoverWndCluster = hov.wndCluster;
    st.pressedWndBtn = m_pressedWndBtn;
    st.topmost = m_frame.Topmost();
    st.maximized = m_frame.Maximized();
    st.hasTags = HasTags();
    st.mode = m_query.Mode();
    st.contentSearch = m_query.ContentSearchSetting();
    if (m_tags.editIndex >= 0 && m_tags.editIndex < m_tags.items.size())
        st.editDim = m_tags.items[m_tags.editIndex].dim;
    st.searchMark = m_searchStatus.SearchMark();
    st.progressScanned = m_searchStatus.ProgressScanned();
    st.progressCandidate = m_searchStatus.ProgressTotal();
    st.input = InputNow();
    return st;
}

SearchInputView XjsSearchWindow::InputNow() const {
    SearchInputView v;
    v.text = m_textEdit.text;
    v.preedit = m_textEdit.preedit;
    v.caret = m_textEdit.caret;
    v.selStart = m_textEdit.selStart;
    v.selEnd = m_textEdit.selEnd;
    v.chainSel = ChainSelected();
    v.caretOn = m_caretState.On();
    /* 搜索框空闲光标与行内重命名光标互斥：重命名编辑态下键盘/光标只归编辑框，
       搜索框不再画自己的光标（否则空占位左侧 + 行内编辑框会同时出现两个竖线）。 */
    v.caretAllowed = m_caretState.Active() && !m_rename.Active();
    v.focused = m_frame.SearchFocused();
    v.editScroll = m_editGesture.Scroll();
    v.error = EditValueError();
    return v;
}

bool XjsSearchWindow::EditValueError() const {
    if (m_tags.editIndex >= 0 && m_tags.editIndex < m_tags.items.size() &&
        !m_textEdit.text.trimmed().isEmpty()) {
        const InputTag& et = m_tags.items[m_tags.editIndex];
        return et.fieldOff || et.bad;
    }
    return false;
}

void XjsSearchWindow::Paint(Canvas& c) {
    if (m_frame.WidthDip() <= 0 || m_frame.HeightDip() <= 0) return;
    const LangScope ls(Cfg().language);   /* 本帧所有 Tr 按本窗档案语言解析，不受其它窗切换语言影响 */
    QPainter& p = c.P();
    const Skin& s = m_skin;

    ChromeRenderBackground(p, m_L, s);
    ClampSidebarScroll();
    /* 侧栏也能由 list.paint 插件接管绘制 (scope=4, 画布=侧栏整条): 有插件画了内容就整块跳过内置侧栏,
       没有插件画 (=0) 保持默认侧栏。 */
    const bool sidebarPainted = m_L.side.width() > 1 && PaintPluginScope(p, 4, m_L.side) > 0;
    if (!sidebarPainted)
        SidebarRender(p, m_L, s, m_sidebar.Groups(), m_sidebar.Scroll(),
                      m_sidebar.DropArmed(), m_sidebar.DropGroup(), m_sidebar.DropItem(),
                      m_sidebar.HoverGroup(), m_sidebar.HoverItem(), m_sidebar.HoverHead(),
                      m_sidebar.HoverClose(), m_sidebar.HoverCta(), m_sidebar.HoverThumb());
    /* 侧栏右缘拖宽：常态是 1px border，悬停/拖动时把最右侧 3px 画成 accent，
       与左侧分隔条同一套“亮线=可拖”提示；线完全落在侧栏内，不会盖住列表。 */
    if (m_L.side.width() > 1 && (m_sidebar.ResizerHover() || m_sidebar.Resizing()))
        p.fillRect(QRectF(m_L.side.right() - 3, m_L.side.top(), 3, m_L.side.height()), s.accent);
    ChromeRenderTitlebar(p, m_L, s, TitlebarNow(), &m_tags);
    if (ShowSearchBreadcrumb()) PaintSearchBreadcrumb(p);

    const int vm = qBound(0, m_in.viewMode, 4);
    const bool gridView = vm >= 3;
    const bool vscroll = VScrollVisible();
    const ColumnGeom geom = ColumnsGeometry(m_L, Columns(), vscroll, PreviewVisible(), m_scroll.HScroll());
    /* 插件整块图表视图 (list.paint, scope=BLOCK): 有插件画了内容就整块替代表头/行/空态;
       插件没画 (=0) 回落正常列表, 禁用/卸载插件时不会卡在空白页。
       自绘页滚动: 插件经 SetContentHeight 声明内容高 → 超过视口出右侧滚动条, 按 m_chartScrollY 平移绘制。 */
    bool chartPainted = false;
    if (m_chartView && m_listPaintHook && m_L.list.width() > 0 && m_L.list.height() > 0) {
        qreal contentH = 0;
        bool viewportLocal = false;
        chartPainted = m_listPaintHook(p, 0, -1, -1, m_L.list, m_chartScrollY, &contentH,
                                       &viewportLocal) > 0;
        m_chartContentH = contentH > 0 ? contentH : 0;
        m_chartViewportLocal = chartPainted && viewportLocal;
        const qreal maxScroll = ChartMaxScroll();
        if (m_chartScrollY > maxScroll) m_chartScrollY = maxScroll;
        if (m_chartScrollY < 0) m_chartScrollY = 0;
        if (chartPainted) {
            ScrollGeom cg;
            if (ChartScrollGeom(&cg)) {
                p.setPen(Qt::NoPen);
                p.setBrush((m_chartSbDrag || m_chartSbHover) ? s.textFaint : s.borderStrong);
                p.drawRoundedRect(cg.thumb, 4, 4);
            }
        }
        /* 整块视图顶部原表头带 (listHead): 宿主不画列头, 插件可用 scope=2 (XJS_PAINT_SCOPE_HEADER)
           在此画标题/摘要/提示; 没画就保持空白底色 */
        if (chartPainted && m_L.listHead.height() > 0)
            m_listPaintHook(p, 2, -1, -1, m_L.listHead, 0, nullptr, nullptr);
    }
    if (!chartPainted) {
    if (!gridView) {
        ColumnVisual cv;
        const ColumnHeaderGesture::Visual cg = m_colHeader.PaintState();
        cv.hoverHandle = cg.hover;
        cv.resizeIdx = cg.resizeIdx;
        cv.moveFrom = cg.moveFrom;
        cv.moveDragging = cg.moveDragging;
        cv.dropTo = cg.dropTo;
        cv.moveCurX = cg.moveCurX;
        cv.moveStartX = cg.moveStartX;
        ColumnsRenderHeader(p, m_L, s, geom, m_results.SortField(), m_results.SortAsc(), &cv);
    }

    if (RowCount() > 0) {
        RowViewState st;
        st.win = this;
        st.ids = m_results.Ids().constData();
        st.count = m_results.Count();
        st.scrollTop = m_scroll.ScrollTop();
        st.selIndex = m_selection.SelIndex();
        st.selected = &m_selection.Rows();
        st.cutRows = &m_selection.CutRows();
        st.hoverRow = m_listFeedback.HoverRow();
        st.viewMode = vm;
        st.driveBar = qBound(0, Cfg().driveBar, 2);
        st.vscrollVisible = vscroll;
        st.contentSearch = ContentSearch();
        if (m_listPaintHook) {
            const ListPaintHook& hook = m_listPaintHook;
            st.onRowPaint = [&hook](QPainter& qp, int rowIdx, int fileId, const QRectF& rowRect) {
                hook(qp, 1, rowIdx, fileId, rowRect, 0, nullptr, nullptr);
            };
        }
        if (gridView) GridRender(p, m_L, s, st);
        else RowsRender(p, m_L, s, geom, st);
        ScrollbarsRender(p, *this);
        RenameRender(p);   /* 行内重命名编辑框（参照 XjsRenameRender：列表渲染尾段、不进滚动条带区） */
    } else {
        /* 空态四分支（现有版 XjsRenderEmptyState）：无词=欢迎，搜索中=正在搜索，搜完无结果=未找到；
           无结果副文案按当前模式/分类给高亮段，并在下一行给“切换分类/换关键词”提示 */
        QString tip, sub, hint;
        QVector<EmptySeg> subSegs;
        const bool loadingDb = Eng().Loading();
        const bool scanning = !loadingDb && Eng().Scanning();
        const bool searching = !loadingDb && !scanning && m_searchStatus.Searching();
        bool searchProgress = false;
        qreal progressFrac = 0.18;
        if (loadingDb) {
            /* 加载库优先于扫描/搜索：参照 XjsRenderEmptyState 的 XjsEngineLoadingDb 分支 */
            tip = QStringLiteral("状态栏.正在加载数据库");
        } else if (scanning) {
            /* 遍历中（重建索引/首次建库）：与参照空态同键「正在扫描磁盘 {0}」，
               副文案给出已遍历项数 —— 标准权限的目录递归没有总数，只报分子 */
            const QString drive = Eng().ScanDrive().isNull()
                                      ? QStringLiteral("?")
                                      : QString(Eng().ScanDrive());
            tip = Fmt(Tr(QStringLiteral("列表.空态正在扫描")), {drive});
            const int done = Eng().ScanDone(), total = Eng().ScanTotal();
            const auto 数 = [](int n) {
                return QLocale(QLocale::English, QLocale::UnitedStates).toString(n);
            };
            if (total > 0) {
                const int pct = qBound(0, static_cast<int>(static_cast<qint64>(done) * 100 / total), 100);
                sub = QStringLiteral("已遍历 %1 / %2 项（%3%）")
                          .arg(数(done), 数(total))
                          .arg(pct);
                progressFrac = qreal(done) / qreal(total);
                searchProgress = true;
            } else if (done > 0) {
                sub = QStringLiteral("已遍历 %1 项").arg(数(done));
            }
        } else if (searching) {
            /* 参照 XjsRenderEmptyState/XjsSearchProgressText：内容判据 = 引擎在读正文
               或 内容搜索对象开着（开关+链上@内容: 胶囊），与状态栏同源同口径 */
            tip = (ContentSearch() || Eng().PartialReadsContent())
                      ? QStringLiteral("状态栏.正在搜索内容")
                      : QStringLiteral("状态栏.正在搜索");
            const int progressScanned = m_searchStatus.ProgressScanned();
            const int progressTotal = m_searchStatus.ProgressTotal();
            const int progressFound = m_searchStatus.ProgressFound();
            if (progressScanned > 0 && progressTotal > 0) {
                sub = Fmt(Tr(QStringLiteral("列表.空态搜索进度")),
                          {WanText(progressScanned), WanText(progressTotal),
                           WanText(progressFound)});
                progressFrac = qreal(progressScanned) / qreal(progressTotal);
            }
            searchProgress = m_searchStatus.SearchMark();
        } else if (!m_textEdit.text.isEmpty() || HasTags()) {
            tip = QStringLiteral("列表.空态未找到");
            const QString cat = FilterName() == QStringLiteral("全部") ? QString()
                                                                       : FilterName();
            const QString mode = EmptyModeTypeName(m_query.Mode());
            const bool hasScope = Eng().HasScope();
            if (!cat.isEmpty()) {
                const QString tpl = Tr(QStringLiteral("列表.空态无匹配模式分类"));
                sub = Fmt(tpl, {mode, cat});
                subSegs = EmptyTemplateSegs(tpl, {mode, cat});
                hint = hasScope ? QStringLiteral("列表.空态切换分类有范围")
                                : QStringLiteral("列表.空态切换分类");
            } else {
                const QString tpl = Tr(QStringLiteral("列表.空态无匹配模式"));
                sub = Fmt(tpl, {mode});
                subSegs = EmptyTemplateSegs(tpl, {mode});
                hint = hasScope ? QStringLiteral("列表.空态有搜索范围")
                                : QStringLiteral("列表.空态换个关键词");
            }
        } else {
            /* 无词欢迎态：参照 XjsRenderEmptyState 2103，SQL/Lua 三种模式说“输入语句”，
               其余模式说“输入关键词” */
            tip = (m_query.Mode() == 2 || m_query.Mode() == 3 || m_query.Mode() == 4)
                      ? QStringLiteral("列表.空态输入语句")
                      : QStringLiteral("列表.空态输入关键词");
        }
        /* 目录在磁盘上真实存在但未纳入引擎索引库: 明确告诉用户不是“没这个文件”，给一键纳入索引按钮 */
        QString exclRoot, unindexedDir;
        if (RowCount() <= 0 && !loadingDb && !scanning && !searching)
            unindexedDir = UnindexedScopeDir(&exclRoot);
        QString ctaOverride;
        if (!unindexedDir.isEmpty()) {
            sub = unindexedDir;
            subSegs.clear();
            if (!exclRoot.isEmpty() && exclRoot.compare(unindexedDir, XjsPathCaseSensitivity()) == 0) {
                tip = QStringLiteral("该目录已被加入索引排除");
                hint = QStringLiteral("该目录在排除规则内所以不入索引；点击下方按钮将其移出排除并纳入索引");
                ctaOverride = QStringLiteral("移出排除并加入索引");
            } else if (!exclRoot.isEmpty()) {
                tip = QStringLiteral("该目录位于索引排除范围内");
                hint = QStringLiteral("上级排除目录：") + exclRoot + QStringLiteral("（可在索引设置中调整排除规则）");
                ctaOverride = QStringLiteral("打开索引设置");
            } else {
                tip = QStringLiteral("该目录尚未纳入索引");
                hint = QStringLiteral("目录在磁盘上存在，但索引库尚未收录；点击下方按钮将此目录加入索引");
                ctaOverride = QStringLiteral("将此目录加入索引");
            }
        }
        const SearchChromeHoverValues& hov = m_chromeHover.Values();
        ColumnsRenderEmpty(p, m_L, s, tip, sub, hint,
                           subSegs.isEmpty() ? nullptr : &subSegs,
                           (!unindexedDir.isEmpty() || Eng().HasScope()) && !searching && !scanning && !loadingDb && !m_textEdit.text.isEmpty(),
                           hov.emptyScopeHover, m_chromeHover.EmptyScopePress(),
                           searchProgress, progressFrac,
                           loadingDb || searching || scanning, ctaOverride);
    }
    }   /* !chartPainted */

    /* 选中合计大小（现有版 XjsSelStatsSize：选中集为事实源；走 SelStatsNow 的上限/缓存） */
    if (PreviewVisible()) {
        PreviewPrepare();
        m_preview.Render(p, m_L, s, *this);
    }

    int selCount = 0;
    qint64 selBytes = 0;
    int selFiles = 0;
    SelStatsNow(&selCount, &selBytes, &selFiles, nullptr);
    QString selBytesText;
    if (selFiles > 0 && Eng().SizeFieldEnabled()) selBytesText = Eng().FormatSize(selBytes);

    QString tagHint;
    bool tagHintErr = false;
    {
        const int ti = m_tags.editIndex >= 0 ? m_tags.editIndex : m_tags.hoverIndex;
        if (ti >= 0 && ti < m_tags.items.size()) {
            InputTag t = m_tags.items[ti];
            const QString cur = ti == m_tags.editIndex ? m_textEdit.text.trimmed() : t.value.trimmed();
            if (t.dim == TD_AI) {
                if (cur.isEmpty()) {
                    tagHint = Tr(QStringLiteral("状态栏.一句话待输入"));
                } else if (!m_tags.aiError.isEmpty()) {
                    switch (m_tags.aiKind) {
                        case XJS_AIERR_FIELD:
                            tagHint = Fmt(Tr(QStringLiteral("状态栏.胶囊查询错误.一句话字段")),
                                          {m_tags.aiError});
                            break;
                        case XJS_AIERR_TIME_PENDING:
                            tagHint = Fmt(Tr(QStringLiteral("状态栏.胶囊查询错误.一句话时间还没到")),
                                          {m_tags.aiError});
                            break;
                        case XJS_AIERR_PATH_MISSING:
                            tagHint = Fmt(Tr(QStringLiteral("状态栏.胶囊查询错误.一句话路径不存在")),
                                          {m_tags.aiError});
                            break;
                        case XJS_AIERR_NO_DIM:
                        case XJS_AIERR_NO_DIM_OTHER:
                            tagHint = Fmt(Tr(QStringLiteral("状态栏.胶囊查询错误.一句话无此维其它")),
                                          {m_tags.aiError});
                            break;
                        default:
                            tagHint = Fmt(Tr(QStringLiteral("状态栏.胶囊查询错误.一句话")),
                                          {m_tags.aiError});
                            break;
                    }
                    tagHintErr = true;
                } else {
                    tagHint = Tr(QStringLiteral("状态栏.一句话待生成"));
                }
            } else if (cur.isEmpty()) {
                tagHint = Tr(QStringLiteral("状态栏.胶囊查询空值"));
            } else if (t.dim == TD_CHART) {
                /* @图表 胶囊不进查询链: 别落到下面 QueryJson 为空的“还没有值”兜底, 直接回显脚本名 */
                tagHint = Fmt(QStringLiteral("%1：%2"), {Tr(QStringLiteral("搜索框.维度图表")), cur});
            } else if (t.fieldOff) {
                /* 参照 XjsHostedTagBadText：值读得懂，但索引没建这一列 —— 用户要知道去哪里开 */
                tagHint = Fmt(Tr(QStringLiteral("搜索框.维度字段未开启")),
                              {TagFieldName(t.dim, cur)});
                tagHintErr = true;
            } else {
                /* 与执行链同一份 QueryJson：悬停/编辑时展示这一颗真正提交的那段；
                   SQL 剥掉引擎样板前缀，保留 WHERE/ORDER BY/GROUP BY 之后的条件。 */
                TagStrip one;
                t.value = cur;
                one.items.append(t);
                QString qerr;
                const QString q = one.QueryJson(m_query.Mode(), QString(), m_query.ContentSearchSetting(), &qerr);
                if (!q.isEmpty()) {
                    const QJsonArray arr = QJsonDocument::fromJson(q.toUtf8()).array();
                    if (!arr.isEmpty()) {
                        const QJsonObject o = arr.at(0).toObject();
                        QString shown = o.value(QStringLiteral("搜索词")).toString();
                        if (o.value(QStringLiteral("搜索模式")).toString() == QStringLiteral("SQL")) {
                            static const QString kW = QStringLiteral("SELECT * FROM alltable WHERE ");
                            static const QString kA = QStringLiteral("SELECT * FROM alltable ");
                            if (shown.startsWith(kW, Qt::CaseInsensitive)) shown = shown.mid(kW.size());
                            else if (shown.startsWith(kA, Qt::CaseInsensitive)) shown = shown.mid(kA.size());
                        }
                        if (!shown.trimmed().isEmpty())
                            tagHint = Fmt(Tr(QStringLiteral("状态栏.胶囊查询")), {shown.trimmed()});
                    }
                }
                /* QueryJson 已把“模式来源被删”翻成具体原因；没有查询可显示时要把它亮出来，
                   不能落成“空值”让用户以为这颗只是没填。 */
                if (q.isEmpty() && !qerr.isEmpty()) {
                    tagHint = qerr;
                    tagHintErr = true;
                } else if (tagHint.isEmpty()) {
                    tagHint = Tr(QStringLiteral("状态栏.胶囊查询空值"));
                }
            }
        }
    }
    if (m_L.statusbar.height() > 0) {
        /* 扫描态现算：与同一帧空态的计数读同一组原子快照，状态栏不会慢 400ms 显示旧数字 */
        const QString status = Eng().Scanning()
                                   ? ScanProgressText(Eng())
                                   : (m_searchStatus.StatusText().isEmpty()
                                          ? Tr(QStringLiteral("状态栏.就绪"))
                                          : m_searchStatus.StatusText());
        StatusbarRender(p, m_L, s, status,
                        selCount, selBytesText, tagHint, tagHintErr, m_searchStatus.ErrText(),
                        m_statusHover);
    }
}

bool XjsSearchWindow::EmptyScopeHit(const QPointF& pt) const {
    return m_L.emptyScopeBtn.width() > 1 && m_L.emptyScopeBtn.contains(pt);
}

bool XjsSearchWindow::SetPressedHit(HitKind hit) {
    int b = 0;
    switch (hit) {
    case HitKind::WndPin:   b = WBTN_PIN;   break;
    case HitKind::WndMin:   b = WBTN_MIN;   break;
    case HitKind::WndMax:   b = WBTN_MAX;   break;
    case HitKind::WndClose: b = WBTN_CLOSE; break;
    default: break;
    }
    if (b == m_pressedWndBtn) return false;
    m_pressedWndBtn = b;
    return true;
}

bool XjsSearchWindow::UpdateHover(const QPointF& pt) {
    bool menu = false, mode = false, clear = false, history = false, filter = false, overflow = false;
    int wnd = 0;
    bool wndCluster = false;
    int filterChip = -1;
    int filterChipArrow = -1;
    bool filterScrollbar = false;
    bool tagScrollbar = false;
    bool previewScrollbar = false;
    if (pt.y() < m_L.titlebar.bottom()) {
        for (int b = WBTN_PIN; b <= WBTN_CLOSE; ++b) {
            const QRectF& r = m_L.btnRects[b];
            if (r.width() > 1 && r.contains(pt)) { wnd = b; break; }
        }
        if (m_L.ctrlStyle == 2) {
            /* Mac 风格：符号按“整簇”显隐 —— 指针落在红黄绿之间（含圆点间距）也算在内，
               与 macOS 同语义；点击仍按各自矩形（HitTest 只认圆点，不受这里影响） */
            const QRectF cluster = m_L.btnRects[WBTN_CLOSE]
                                       .united(m_L.btnRects[WBTN_MIN])
                                       .united(m_L.btnRects[WBTN_MAX]);
            wndCluster = cluster.width() > 1 && cluster.contains(pt);
        }
        if (wnd == 0) {
            menu = m_L.menuBtn.contains(pt);
            mode = m_L.modeBtn.contains(pt);
            history = m_L.historyBtn.contains(pt);
            filter = m_L.filterBtn.width() > 0 && m_L.filterBtn.contains(pt);
            overflow = m_L.overflowMode && m_L.overflowBtn.contains(pt);
            clear = (!m_textEdit.text.isEmpty() || HasTags()) && m_L.clearBtn.contains(pt);
        }
    } else if (m_L.filterBar.height() > 0) {
        filter = m_L.filterBtn.width() > 0 && m_L.filterBtn.contains(pt);
        filterScrollbar = m_L.filterScrollable &&
            m_L.filterScrollTrack.adjusted(0, -dims::kScrollHitTol, 0, dims::kScrollHitTol).contains(pt);
        if (!filterScrollbar) {
            for (int i = 0; i < m_L.filterChips.size(); ++i) {
                const FilterChip& chip = m_L.filterChips[i];
                if (chip.hasArrow && chip.arrowRect.contains(pt)) {
                    filterChip = chip.index;
                    filterChipArrow = chip.index;
                    filter = true;
                    break;
                }
                if (chip.rect.contains(pt)) {
                    filterChip = chip.index;
                    filterChipArrow = -1;
                    filter = true;
                    break;
                }
            }
        }
    }
    bool tagClose = false;
    const int tag = m_tags.HitTest(pt, &tagClose);
    const int tagPart = (tag >= 0) ? m_tags.PartAt(pt) : -1;
    tagClose = (tagPart == 3);
    tagScrollbar = m_tags.ScrollHoverAt(pt);
    /* 行悬停（现有版 XjsListHoverAlpha 的静态档：命中哪行就亮哪行） */
    const int pvCmd = (PreviewVisible() && m_L.preview.contains(pt)) ? PreviewCommandAt(pt) : 0;
    previewScrollbar = PreviewVisible() && m_L.preview.contains(pt) &&
                       m_preview.ScrollbarHoverAt(pt, *this);
    /* 分隔条悬停：命中带与 ResizerHit 同源（视觉线两侧各外扩 3px），
       亮线让用户一眼看出这条能拖 */
    const bool pvResizer = PreviewVisible() && PreviewResizerHit(pt);
    const bool sideResizer = SidebarResizerHit(pt);
    const int chartHover = (pvCmd == 13) ? m_aggPreview.Pick() : -1;
    const int hoverRow = RowAtPoint(pt);
    const int sbHover = ScrollbarHoverAt(pt);
    const int statusBadge = StatusbarPluginIndexAt(m_L, pt);
    const bool emptyScope = EmptyScopeHit(pt);
    int sideGroup = -1, sideItem = -1, sideHead = -1;
    bool sideClose = false, sideCta = false, sideThumb = false;
    if (m_L.side.contains(pt)) {
        sideThumb = m_L.sideThumb.width() > 1 && m_L.sideThumb.contains(pt);
        sideClose = SidebarCloseHit(pt);
        sideCta = SidebarCtaHit(pt);
        if (!sideClose && !sideCta && !sideThumb) {
            sideHead = PluginSidebarHeadAt(pt);
            if (sideHead < 0) PluginSidebarItemHit(pt, &sideGroup, &sideItem);
        }
    }
    SearchChromeHoverValues chrome;
    chrome.menu = menu;
    chrome.mode = mode;
    chrome.clear = clear;
    chrome.history = history;
    chrome.filter = filter;
    chrome.filterChip = filterChip;
    chrome.filterChipArrow = filterChipArrow;
    chrome.overflow = overflow;
    chrome.wndBtn = wnd;
    chrome.wndCluster = wndCluster;
    chrome.emptyScopeHover = emptyScope;
    const bool chromeChanged = m_chromeHover.ApplyHover(chrome);
    const bool tagChanged = tag != m_tags.hoverIndex;
    const bool changed = chromeChanged || (hoverRow != m_listFeedback.HoverRow()) || (pvCmd != m_preview.Hover()) ||
        (pvResizer != m_preview.ResizerHover()) ||
        (sideResizer != m_sidebar.ResizerHover()) ||
        (previewScrollbar != m_preview.ScrollbarHover()) ||
        (chartHover != m_aggPreview.HoverGroup()) || (sbHover != m_scroll.ScrollbarHover()) ||
        (statusBadge != m_statusHover) ||
        (filterScrollbar != m_scroll.FilterScrollHover()) ||
        (sideGroup != m_sidebar.HoverGroup()) || (sideItem != m_sidebar.HoverItem()) ||
        (sideHead != m_sidebar.HoverHead()) || (sideClose != m_sidebar.HoverClose()) ||
        (sideCta != m_sidebar.HoverCta()) || (sideThumb != m_sidebar.HoverThumb()) ||
        tagChanged || (tagClose != m_tags.hoverClose) ||
        (tagPart != m_tags.hoverPart) ||
        (tagScrollbar != m_tags.scrollHover);
    if (!changed) return false;
    if (hoverRow != m_listFeedback.HoverRow() && m_listFeedback.HoverRow() >= 0) RecordHoverLeft(m_listFeedback.HoverRow());   /* 残影拖尾 */
    m_scroll.SetScrollbarHover(sbHover);
    m_preview.SetHover(pvCmd);
    m_preview.SetResizerHover(pvResizer);
    m_sidebar.SetResizerHover(sideResizer);
    m_preview.SetScrollbarHover(previewScrollbar);
    m_scroll.SetFilterScrollHover(filterScrollbar);
    m_aggPreview.SetHoverGroup(chartHover);
    m_statusHover = statusBadge;
    m_listFeedback.SetHoverRow(hoverRow);
    m_sidebar.SetHover(sideGroup, sideItem, sideHead, sideClose, sideCta, sideThumb);
    m_tags.hoverIndex = tag;
    m_tags.hoverClose = tagClose;
    m_tags.hoverPart = tagPart;
    m_tags.scrollHover = tagScrollbar;
    /* 进入/离开/换一颗都要重排：×/∨ 盒与悬停态匹配标记都会改变该颗宽度，离开不重排会留空位 */
    if (tagChanged) RecomputeLayout();
    return true;
}

void XjsSearchWindow::ClearHover() {
    m_chromeHover.ClearHover();
    m_scroll.ClearHover();
    m_listFeedback.ResetHoverRow();
    m_preview.SetHover(0);
    m_preview.SetResizerHover(false);
    m_sidebar.ClearHover();
    m_preview.SetScrollbarHover(false);
    m_aggPreview.SetHoverGroup(-1);
    m_statusHover = -1;
    m_tags.scrollHover = false;
    if (m_tags.hoverIndex >= 0) {
        m_tags.hoverIndex = -1;
        m_tags.hoverClose = false;
        m_tags.hoverPart = -1;
        RecomputeLayout();
    }
}

bool XjsSearchWindow::SetSearchFocused(bool on) {
    if (!m_frame.SetSearchFocused(on)) return false;
    if (on) m_caretState.SetOn(true);
    return true;
}

void XjsSearchWindow::AddHistory(const QString& text) {
    m_query.AddHistory(text);
}

void XjsSearchWindow::AddHistoryAt(int mode, const QString& text) {
    m_query.AddHistoryAt(mode, text);
}

void XjsSearchWindow::SetHistoryAll(const QStringList* h) {
    m_query.SetHistoryAll(h);
}

void XjsSearchWindow::ClearAllHistory() {
    m_query.ClearAllHistory();
}

/* ---------------- 输入 ---------------- */

/* 扩展起点：光标坐在选区哪端 = 另一端是锚（参照 XjsLineEdit.anchor 语义的现算版，
   键盘 Shift 与鼠标 Shift 共用；无选区 = 光标处） */
static int EditAnchorOf(int caret, int selStart, int selEnd) {
    if (selStart >= 0 && selEnd > selStart) return (caret == selEnd) ? selStart : selEnd;
    return caret;
}

void XjsSearchWindow::SetText(const QString& t, bool selectAll) {
    m_tags.Clear();   /* 外部落整串文字 = 旧胶囊链作废（历史/URL/清空同口径） */
    m_textEdit.text = t;
    m_textEdit.preedit.clear();
    m_textEdit.caret = m_textEdit.text.size();
    if (selectAll && !m_textEdit.text.isEmpty()) {
        m_textEdit.selStart = 0;
        m_textEdit.selEnd = m_textEdit.text.size();
    } else {
        m_textEdit.selStart = m_textEdit.selEnd = -1;
    }
    RecomputeLayout();
    UndoRecord();
}

void XjsSearchWindow::SetTailText(const QString& t) {
    m_textEdit.text = t;
    m_textEdit.preedit.clear();
    m_textEdit.caret = m_textEdit.text.size();
    m_textEdit.selStart = m_textEdit.selEnd = -1;
    RecomputeLayout();
    UndoRecord();
}

void XjsSearchWindow::InsertText(const QString& t) {
    if (t.isEmpty()) return;
    const bool chainSel = ChainSelected();   /* 先记后取：改字会把尾区选区收掉，派生判据随之失效 */
    const bool blockSel = m_tags.HasBlockSel();
    const int blockLo = blockSel ? m_tags.SelLo() : 0;
    const int blockHi = blockSel ? m_tags.SelHi() : 0;
    if (HasSelection()) {
        m_textEdit.text.remove(m_textEdit.selStart, m_textEdit.selEnd - m_textEdit.selStart);
        m_textEdit.caret = m_textEdit.selStart;
        m_textEdit.selStart = m_textEdit.selEnd = -1;
    } else if (blockSel) {
        m_textEdit.caret = m_textEdit.text.size();   /* 块选后落字 = 接在尾词后面 */
    }
    m_textEdit.text.insert(m_textEdit.caret, t);
    m_textEdit.caret += t.size();
    m_textEdit.selStart = m_textEdit.selEnd = -1;
    /* 整条链 / 块选后再落字 = 覆盖（打字、粘贴、IME 上屏、右键粘贴共用这一口） */
    if (chainSel) m_tags.Clear();
    else if (blockSel) m_tags.RemoveRange(blockLo, blockHi);
    m_caretState.SetOn(true);
    RecomputeLayout();   /* 编辑中的胶囊按值宽撑开 */
    UndoRecord();
}

void XjsSearchWindow::SetPreedit(const QString& p) {
    m_textEdit.preedit = p;
    m_caretState.SetOn(true);
}

void XjsSearchWindow::CommitPreedit() {
    const QString p = m_textEdit.preedit;
    m_textEdit.preedit.clear();
    if (!p.isEmpty()) InsertText(p);
}

void XjsSearchWindow::Backspace() {
    if (ChainSelected()) { TakeChain(); return; }
    if (HasSelection()) {
        m_textEdit.text.remove(m_textEdit.selStart, m_textEdit.selEnd - m_textEdit.selStart);
        m_textEdit.caret = m_textEdit.selStart;
        m_textEdit.selStart = m_textEdit.selEnd = -1;
        RecomputeLayout();
        UndoRecord();
        return;
    }
    if (m_textEdit.caret <= 0) return;
    m_textEdit.text.remove(m_textEdit.caret - 1, 1);
    --m_textEdit.caret;
    RecomputeLayout();
    UndoRecord();
}

void XjsSearchWindow::DeleteForward() {
    if (ChainSelected()) { TakeChain(); return; }
    if (HasSelection()) {
        m_textEdit.text.remove(m_textEdit.selStart, m_textEdit.selEnd - m_textEdit.selStart);
        m_textEdit.caret = m_textEdit.selStart;
        m_textEdit.selStart = m_textEdit.selEnd = -1;
        RecomputeLayout();
        UndoRecord();
        return;
    }
    if (m_textEdit.caret >= m_textEdit.text.size()) return;
    m_textEdit.text.remove(m_textEdit.caret, 1);
    RecomputeLayout();
    UndoRecord();
}

void XjsSearchWindow::MoveCaret(int delta, bool extend) {
    const int to = qBound(0, m_textEdit.caret + delta, m_textEdit.text.size());
    if (extend) {
        const int anchor = EditAnchorOf(m_textEdit.caret, m_textEdit.selStart, m_textEdit.selEnd);
        m_textEdit.caret = to;
        m_textEdit.selStart = qMin(anchor, to);
        m_textEdit.selEnd = qMax(anchor, to);
    } else {
        m_textEdit.selStart = m_textEdit.selEnd = -1;
        m_textEdit.caret = to;
    }
    m_caretState.SetOn(true);
    EnsureEditCaretVisible();
}

void XjsSearchWindow::MoveCaretEdge(bool toEnd, bool extend) {
    const int to = toEnd ? m_textEdit.text.size() : 0;
    if (extend) {
        const int anchor = EditAnchorOf(m_textEdit.caret, m_textEdit.selStart, m_textEdit.selEnd);
        m_textEdit.caret = to;
        m_textEdit.selStart = qMin(anchor, to);
        m_textEdit.selEnd = qMax(anchor, to);
    } else {
        m_textEdit.selStart = m_textEdit.selEnd = -1;
        m_textEdit.caret = to;
    }
    m_caretState.SetOn(true);
    EnsureEditCaretVisible();
}

void XjsSearchWindow::SelectAll() {
    m_textEdit.selStart = 0;
    m_textEdit.selEnd = m_textEdit.text.size();
    m_textEdit.caret = m_textEdit.text.size();
    m_tags.SelReset();   /* 尾区全选与标签光标互斥：进入尾区选区就收起标签光标 */
}

bool XjsSearchWindow::ChainSelected() const {
    if (m_tags.items.isEmpty() || IsEditingTag()) return false;
    return m_textEdit.selStart == 0 && m_textEdit.selEnd == m_textEdit.text.size() &&
           m_textEdit.caret == m_textEdit.text.size();
}

void XjsSearchWindow::ClearSelection() {
    m_textEdit.selStart = m_textEdit.selEnd = -1;
}

/* ---------------- 搜索框撤销（参照 XjsSearchUndoRecord / XjsSearchUndo） ----------------
   帧 = 框内文字 + 光标 + 整条胶囊链（编辑态/stash 都在 TagStrip 里）。所有改形状的入口在
   改完之后记一帧，指纹相同不重记（纯光标移动、重复收尾自然并掉）。Ctrl+Z 弹掉"此刻"、
   回到上一帧，还原后由宿主按那一帧重跑查询。 */

QString XjsSearchWindow::UndoSig() const {
    return m_tags.ChainText(m_textEdit.text) + QChar(1) + m_textEdit.text + QChar(1)
         + (IsEditingTag() ? QChar('E') : QChar('-'));
}

void XjsSearchWindow::UndoRecord() {
    if (m_undoState.Silent()) return;
    SearchUndoState::Frame f;
    f.text = m_textEdit.text;
    f.caret = m_textEdit.caret;
    f.tags = m_tags;
    f.sig = UndoSig();
    m_undoState.Record(f);
}

bool XjsSearchWindow::UndoOnce() {
    SearchUndoState::Frame f;
    if (!m_undoState.BeginUndo(&f)) return false;
    m_tags = f.tags;
    m_tags.SelReset();                  /* 还原的是"框内文字 + 整条链"的形状，块选不跟回退 */
    m_tags.hoverIndex = -1;
    m_tags.hoverClose = false;
    m_tags.hoverPart = -1;
    m_textEdit.text = f.text;
    m_textEdit.caret = qBound(0, f.caret, m_textEdit.text.size());
    m_textEdit.selStart = m_textEdit.selEnd = -1;
    m_textEdit.preedit.clear();
    RecomputeLayout();
    m_undoState.EndUndo();
    return true;
}

/* ==================== 编辑区鼠标手势（现有版 XjsLineEdit 同构） ==================== */

/* 词边界（共用词字符判据，本处保留先空白后词字符的搜索框手势） */
static int EditWordLeft(const QString& s, int i) {
    while (i > 0 && !xjs::text::IsWordChar(s[i - 1])) --i;
    while (i > 0 && xjs::text::IsWordChar(s[i - 1])) --i;
    return i;
}
static int EditWordRight(const QString& s, int i) {
    const int n = s.size();
    while (i < n && !xjs::text::IsWordChar(s[i])) ++i;
    while (i < n && xjs::text::IsWordChar(s[i])) ++i;
    return i;
}

/* Ctrl+←/→ = 按词跳（原生 EDIT 同义，与行内重命名 RenMoveCaret(word=true) 同一套词边界）：
   无 Shift 且有选区先收拢到选区端点；Shift = 从原锚点按词扩选。 */
void XjsSearchWindow::MoveCaretWord(bool left, bool extend) {
    if (!extend && HasSelection()) {
        m_textEdit.caret = left ? m_textEdit.selStart : m_textEdit.selEnd;
        m_textEdit.selStart = m_textEdit.selEnd = -1;
        m_caretState.SetOn(true);
        EnsureEditCaretVisible();
        return;
    }
    const int to = left ? EditWordLeft(m_textEdit.text, m_textEdit.caret) : EditWordRight(m_textEdit.text, m_textEdit.caret);
    if (extend) {
        const int anchor = EditAnchorOf(m_textEdit.caret, m_textEdit.selStart, m_textEdit.selEnd);
        m_textEdit.caret = to;
        m_textEdit.selStart = qMin(anchor, to);
        m_textEdit.selEnd = qMax(anchor, to);
    } else {
        m_textEdit.caret = to;
        m_textEdit.selStart = m_textEdit.selEnd = -1;
    }
    m_caretState.SetOn(true);
    EnsureEditCaretVisible();
}

/* Ctrl+Backspace / Ctrl+Delete = 删到词边界（有选区先删选区）。 */
void XjsSearchWindow::DeleteWord(bool forward) {
    if (HasSelection()) {
        m_textEdit.text.remove(m_textEdit.selStart, m_textEdit.selEnd - m_textEdit.selStart);
        m_textEdit.caret = m_textEdit.selStart;
        m_textEdit.selStart = m_textEdit.selEnd = -1;
        RecomputeLayout();
        UndoRecord();
        return;
    }
    if (forward) {
        const int to = EditWordRight(m_textEdit.text, m_textEdit.caret);
        if (to <= m_textEdit.caret) return;
        m_textEdit.text.remove(m_textEdit.caret, to - m_textEdit.caret);
    } else {
        const int to = EditWordLeft(m_textEdit.text, m_textEdit.caret);
        if (to >= m_textEdit.caret) return;
        m_textEdit.text.remove(to, m_textEdit.caret - to);
        m_textEdit.caret = to;
    }
    m_textEdit.selStart = m_textEdit.selEnd = -1;
    m_caretState.SetOn(true);
    RecomputeLayout();
    UndoRecord();
}

/* 点 → 插入点下标（参照 XjsEdHitIdx：点落在哪字符的更近边界 = 那个边界；文末超出 = 尾）。
   与绘制同一份横向滚动状态（m_editGesture.Scroll()），文字被卷出视口时命中不漂。 */
int XjsSearchWindow::EditIndexAt(const QPointF& pt) const {
    const QString all = m_textEdit.text;
    if (all.isEmpty()) return 0;
    const QRectF er = m_L.editRect;
    const QFontMetricsF fm(App::Get().UiFont(dims::kFontRow, QFont::Normal));
    const qreal x = pt.x() - (er.left() + 2) + m_editGesture.Scroll();
    return xjs::text::NearestBoundary(all, fm, x);
}

void XjsSearchWindow::EditMouseDown(const QPointF& pt, bool shift) {
    const int idx = EditIndexAt(pt);
    if (shift) {
        /* Shift=从现有锚点扩展（参照 MouseDown Shift 分支：anchor 没有才取光标处） */
        m_editGesture.SetDragAnchor(EditAnchorOf(m_textEdit.caret, m_textEdit.selStart, m_textEdit.selEnd));
        m_textEdit.selStart = qMin(m_editGesture.DragAnchor(), idx);
        m_textEdit.selEnd = qMax(m_editGesture.DragAnchor(), idx);
    } else {
        /* 按下不成选区（原生输入框口径）：锚点先记在按下点，拖动才落成选区；
           曾在按下时直接落锚 = “点一下空尾区”形状与全选一样，派生判据误读（参照 2026-10-19 实锤） */
        m_textEdit.selStart = m_textEdit.selEnd = -1;
        m_editGesture.SetDragAnchor(idx);
    }
    m_textEdit.caret = idx;
    m_editGesture.SetDragging(true);
    m_caretState.SetOn(true);
    EnsureEditCaretVisible();
}

void XjsSearchWindow::EditMouseMove(const QPointF& pt) {
    if (!m_editGesture.Dragging()) return;
    const int idx = EditIndexAt(pt);
    m_textEdit.caret = idx;
    /* 第一次真的移动 = 拖选成立 → 落锚（拖回起点仍算无选区，参照同口径） */
    const int anchor = m_editGesture.DragAnchor();
    if (anchor >= 0 && idx != anchor) {
        m_textEdit.selStart = qMin(anchor, idx);
        m_textEdit.selEnd = qMax(anchor, idx);
    }
    EnsureEditCaretVisible();
}

void XjsSearchWindow::EditMouseUp() {
    if (!m_editGesture.Dragging()) return;
    m_editGesture.SetDragging(false);
    m_editGesture.SetDragAnchor(-1);
    if (m_textEdit.selStart >= 0 && m_textEdit.selStart == m_textEdit.selEnd) m_textEdit.selStart = m_textEdit.selEnd = -1;   /* 单击零长选区收拢 */
}

void XjsSearchWindow::EditDoubleClick(const QPointF& pt) {
    const int i = EditIndexAt(pt);
    const int a = EditWordLeft(m_textEdit.text, i);
    const int b = EditWordRight(m_textEdit.text, i);
    if (b <= a) return;
    m_textEdit.selStart = a;
    m_textEdit.selEnd = b;
    m_textEdit.caret = b;
    m_editGesture.SetDragging(false);
    m_editGesture.SetDragAnchor(-1);
    m_caretState.SetOn(true);
    EnsureEditCaretVisible();
}

/* 光标跟视：右缘留 6、左缘留 2、尾部留 4（参照 EnsureCaretVisible 单行分支同式）。
   滚动是编辑器状态（m_editGesture.Scroll()），绘制与命中读同一份。 */
void XjsSearchWindow::EnsureEditCaretVisible() {
    const QRectF er = m_L.editRect;
    const qreal areaW = er.width() - 4;   /* 绘制左右各 2 内距 */
    if (areaW <= 16) return;
    const QFontMetricsF fm(App::Get().UiFont(dims::kFontRow, QFont::Normal));
    const int caret = qBound(0, m_textEdit.caret, m_textEdit.text.size());
    const qreal caretRel = fm.horizontalAdvance(m_textEdit.text.left(caret)) + fm.horizontalAdvance(m_textEdit.preedit);
    qreal scroll = m_editGesture.Scroll();
    if (caretRel - scroll > areaW - 6) scroll = caretRel - areaW + 6;
    if (caretRel - scroll < 2) scroll = caretRel - 2;
    const qreal textW = fm.horizontalAdvance(m_textEdit.text) + fm.horizontalAdvance(m_textEdit.preedit);
    scroll = qBound<qreal>(0.0, scroll, qMax<qreal>(0.0, textW - areaW + 4));
    m_editGesture.SetScroll(scroll);
}

/* 插入点几何：文字原点 = editRect.left + 2（ChromeRenderTitlebar 的 padL），
   横向滚动与绘制同源（减去 m_editGesture.Scroll()）。宿主光标补画 / IME 候选窗 /
   EditIndexAt 都按这一份算，否则光标会压在末字（曾实测停在 “s” 中间）。 */
QRectF XjsSearchWindow::EditCaretRect() const {
    if (ShowSearchBreadcrumb()) return QRectF();
    const QRectF er = m_L.editRect;
    if (er.width() <= 1) return QRectF();
    const qreal textL = er.left() + 2;
    const QFontMetricsF fm(App::Get().UiFont(dims::kFontRow, QFont::Normal));
    const int caret = qBound(0, m_textEdit.caret, m_textEdit.text.size());
    qreal x = textL + fm.horizontalAdvance(m_textEdit.text.left(caret))
              + fm.horizontalAdvance(m_textEdit.preedit) - m_editGesture.Scroll();
    x = qBound(textL, x, qMax<qreal>(textL, er.right() - 2));
    return SearchCaretRect(er, x);
}

/* ==================== 行悬停拖尾（现有版 XjsListHoverChanged/Alpha） ==================== */

void XjsSearchWindow::RecordHoverLeft(int oldRow) {
    if (!m_cfg || !m_cfg->rowHover || !m_cfg->rowHoverFade) return;   /* 残影不可用：不录拖尾不起动画 */
    m_listFeedback.RecordLeft(oldRow, QDateTime::currentMSecsSinceEpoch());
}

qreal XjsSearchWindow::HoverAlpha(int idx) const {
    if (!m_cfg || !m_cfg->rowHover) return 0;   /* 悬停高亮关 = 悬停系全灭（残影依赖它） */
    if (idx != m_listFeedback.HoverRow() && !m_cfg->rowHoverFade) return 0;   /* 残影关 = 只保留停留行满亮 */
    return m_listFeedback.HoverAlpha(idx, QDateTime::currentMSecsSinceEpoch());
}

bool XjsSearchWindow::HoverFadeTick() {
    return m_listFeedback.Tick(QDateTime::currentMSecsSinceEpoch());
}

/* ==================== 行内重命名（参照 xjs_util.cpp 925-1240 全套） ==================== */

/* 编辑框内容区（外框内缩：左 3px 右 4px）—— 绘制文本与鼠标命中必须同一矩形，
   否则命中 x 与文本 x 差一个内边距，选中位置就会偏移（参照 XjsRenameTextRect 注释原文） */
static QRectF RenameTextRectOf(const QRectF& r) {
    return QRectF(r.left() + 3, r.top(), r.width() - 7, r.height());
}

/* Windows 文件名非法字符 + 结尾点/空格（参照 XjsRenameValid，提交前校验同款） */
static bool RenameNameValid(const QString& n, QString* why) {
    if (n.isEmpty()) { *why = Tr(QStringLiteral("错误.文件名为空")); return false; }
    if (n == QLatin1String(".") || n == QLatin1String("..")) { *why = Tr(QStringLiteral("错误.文件名点")); return false; }
    static const QString kBad = QStringLiteral("<>:\"/\\|?*");
    for (const QChar c : n) {
        if (kBad.contains(c)) { *why = Tr(QStringLiteral("错误.文件名含非法字符")); return false; }
        if (c.unicode() < 0x20) { *why = Tr(QStringLiteral("错误.文件名非法字符")); return false; }
    }
    if (n.endsWith(QLatin1Char('.')) || n.endsWith(QLatin1Char(' '))) { *why = Tr(QStringLiteral("错误.文件名结尾")); return false; }
    return true;
}

/* 改名失败分类（参照 XjsRenameErrText）：平台层已经把错误码折成
   同名/拒绝访问/占用/其它四档，UI 只做文案映射，不碰 Win32 错误码 */
static QString RenameErrFrom(const RenameResult& r) {
    switch (r.failure) {
    case RenameFailure::Exists:
        return Tr(QStringLiteral("状态栏.重命名失败同名"));
    case RenameFailure::AccessDenied:
        return Tr(QStringLiteral("状态栏.重命名失败拒绝访问"));
    case RenameFailure::Busy:
        return Tr(QStringLiteral("状态栏.重命名失败占用"));
    default:
        return Fmt(Tr(QStringLiteral("状态栏.重命名失败")), { QString::number(r.code) });
    }
}

/* 逐字符窄化走共用 UTF-16 步进（普通字符 ±1，代理对整颗跳过，不拆半）。 */

bool XjsSearchWindow::RenameStart(int idx) {
    if (m_rename.Active() || idx < 0 || idx >= RowCount()) return false;
    const int fileId = IdAt(idx);   /* 普通结果来自引擎、本地行源来自 Ids()；统一走 IdAt */
    if (fileId < 0) return false;                    /* 组行/截断行不是文件 */
    const RowInfo rd = Eng().Row(fileId);
    if (!rd.valid || rd.path.isEmpty() || rd.name.isEmpty()) return false;
    if (rd.isDrive) return false;                    /* 驱动器不可重命名（调用方负责提示，参照同口径） */
    const QString oldPath = rd.path;
    const QString oldName = rd.name;
    m_renEdit.text = oldName;
    m_renEdit.caret = m_renEdit.text.size();
    m_renEdit.selStart = 0;
    m_renEdit.selEnd = m_renEdit.text.size();
    m_renEdit.scroll = 0;
    m_renEdit.preedit.clear();
    m_renEdit.anchor = -1;
    m_renEdit.caretOn = true;
    m_renUndoText.clear();
    m_renUndoCaret = 0;
    m_renUndoValid = false;
    /* 主体名不含扩展名（同源样式）：选区收到扩展名点之前（anchor=0、caret=点号），
       打字只替换主体、扩展名保留；目录/无扩展名 = 全选不动 */
    if (!rd.isDir) {
        const int dot = m_renEdit.text.lastIndexOf(QLatin1Char('.'));
        if (dot > 0) {
            m_renEdit.caret = dot;
            m_renEdit.selEnd = dot;
        }
    }
    m_rename.Begin(idx, fileId, oldPath, oldName, rd.isDir);
    RenameEnsureCaretVisible();
    return true;
}

bool XjsSearchWindow::RenameCommitPath(const QString& oldPath, const QString& oldName,
                                       const QString& newName, QString* why) {
    QString reason;
    if (!RenameNameValid(newName, &reason)) {
        if (why) *why = reason;
        return false;
    }
    const QString newPath = oldPath.left(oldPath.length() - oldName.length()) + newName;
    /* 同卷改名走平台层：同名/拒绝访问/占用由平台错误码折档（参照 MoveFileW + GetLastError）。
       纯大小写改名 = 同一路径，Windows MoveFileW 可改大小写，这里不再预判目标存在。 */
    const RenameResult rr = RenamePathViaPort(oldPath, newPath);
    if (!rr.ok()) {
        if (why) *why = RenameErrFrom(rr);
        return false;
    }
    SetStatusText(Fmt(Tr(QStringLiteral("状态栏.已重命名")), { newName }));
    ClearErrText();
    ClearRowCache();   /* 行缓存持旧名；改名成功后必须重取，不能等下一次文件同步 */
    /* 提交成功压栈 {旧路径, 新路径}：平台改名不进 shell 撤销队列，Ctrl+Z 自己回退 */
    m_rename.PushUndo(oldPath, newPath);
    return true;
}

bool XjsSearchWindow::RenameApply(int fileId, const QString& newName, QString* why) {
    if (why) why->clear();
    const RowInfo rd = Eng().Row(fileId);
    if (!rd.valid || rd.path.isEmpty() || rd.name.isEmpty()) {
        if (why) *why = Fmt(Tr(QStringLiteral("状态栏.重命名失败")), { QStringLiteral("?") });
        return false;
    }
    if (rd.isDrive) {
        if (why) *why = Tr(QStringLiteral("状态栏.驱动器不可重命名"));
        return false;
    }
    if (newName == rd.name) return true;
    return RenameCommitPath(rd.path, rd.name, newName, why);
}

bool XjsSearchWindow::RenameFinish(bool commit) {
    if (!m_rename.Active()) return true;
    const QString oldPath = m_rename.OldPath();
    const QString oldName = m_rename.OldName();
    const QString nn = m_renEdit.text;
    if (commit && nn != oldName) {
        QString why;
        if (!RenameCommitPath(oldPath, oldName, nn, &why)) {
            SetErrText(why);
            return false;   /* 校验/改名失败留在编辑态（参照同口径），下次按键清错误 */
        }
    }
    m_rename.EndEditing();
    m_renEdit.anchor = -1;
    m_renUndoValid = false;
    return true;
}

void XjsSearchWindow::RenameUndo() {
    if (!m_rename.UndoPending()) return;
    const auto rec = m_rename.LastUndo();
    const RenameResult rr = RenamePathViaPort(rec.second, rec.first);
    if (!rr.ok()) {
        SetErrText(RenameErrFrom(rr));   /* 不弹栈、不跳过这条去撤更早的（停止回退），修好冲突可重试 */
        return;
    }
    m_rename.PopUndo();
    ClearRowCache();   /* 撤销改名后同样不能显示旧缓存里的名字 */
    SetStatusText(Tr(QStringLiteral("状态栏.已撤销重命名")));
    ClearErrText();
}

/* 编辑框矩形（参照 XjsRenameEditRect：紧贴名称文字的紧凑框 —— 图标照常露出、
   框不顶行边框；文字左缘 = 名称文字左缘同源算式，进编辑态文字不横跳） */
QRectF XjsSearchWindow::RenameRect() const {
    if (!m_rename.Active() || m_rename.Index() < 0 || RowCount() <= 0) return QRectF();
    const int vm = qBound(0, m_in.viewMode, 4);
    const qreal rowH = RowHeight();
    const qreal lineH = dims::kFontRow * 1.5;   /* 参照 XjsEdLineH = 字号 × 1.5 */
    const QRectF listR = m_L.list;
    if (vm >= 3) {   /* 网格：名称区在图标盒下方两行 */
        const int cols = GridCols();
        const qreal itemW = dims::kGridItemW[vm];
        const qreal iconBox = (vm == 4) ? 80.0 : 56.0;
        const qreal x = listR.left() + 12 + (m_rename.Index() % cols) * itemW;
        const qreal y = listR.top() + (m_rename.Index() / cols) * rowH - m_scroll.ScrollTop();
        const qreal nameT = y + 10 + iconBox + 6, nameB = y + rowH - 4;   /* GridRender 跳绘旧名的同一段名称区 */
        const qreal cy = (nameT + nameB) / 2;
        qreal bt = cy - lineH / 2 - 2, bb = cy + lineH / 2 + 2;
        bt = qMax(bt, nameT);
        bb = qMin(bb, nameB);
        return QRectF(x + 6, bt, itemW - 12, bb - bt);
    }
    /* 列表/详情：锚名称列矩形；名称列隐藏时锚第一可见列（改的仍是文件名） */
    const ColumnGeom g = ColumnsGeometry(m_L, Columns(), VScrollVisible(), PreviewVisible(), m_scroll.HScroll());
    if (g.n <= 0) return QRectF();
    int nameVi = 0;
    for (int i = 0; i < g.n; ++i) {
        if (g.cols[i]->sortField && std::strcmp(g.cols[i]->sortField, "文件名") == 0) { nameVi = i; break; }
    }
    const bool listView = m_L.listView;
    const qreal y = listR.top() + m_rename.Index() * rowH - m_scroll.ScrollTop();
    const qreal bandH = (ContentSearch() && vm <= 2) ? dims::kSnippetBandH : 0;
    const qreal cellT = y, cellB = y + rowH - bandH - 2;
    const qreal iconSize = dims::kIconPx[vm];
    const qreal indent = (Eng().SqlAggregate() && IdAt(m_rename.Index()) >= 0) ? 12.0 : 0.0;   /* SQL 成员行缩进 */
    const qreal nameL = g.xs[nameVi] + indent + iconSize + (listView ? 8 : 11);
    const qreal nameCy = listView ? (cellT + cellB) / 2
                                  : (cellT + 3 + (cellT + cellB) / 2 + 4) / 2;   /* 详情两行: 上半名称行 */
    qreal bt = nameCy - lineH / 2 - 2, bb = nameCy + lineH / 2 + 2;
    if (bt < cellT + 1) bt = cellT + 1;   /* 严密档行矮于行盒: 夹进可见行 */
    if (bb > cellB - 1) bb = cellB - 1;
    return QRectF(nameL - 3, bt, g.xs[nameVi] + g.ws[nameVi] - 4 - (nameL - 3), bb - bt);
}

void XjsSearchWindow::RenameEnsureCaretVisible() {
    const QRectF r = RenameRect();
    const qreal areaW = r.width() - 7;   /* 内缩 3/4 后的内容宽 */
    if (areaW <= 16) return;
    const QFontMetricsF fm(App::Get().UiFont(dims::kFontRow, QFont::Normal));
    const int caret = qBound(0, m_renEdit.caret, m_renEdit.text.size());
    const qreal caretRel = fm.horizontalAdvance(m_renEdit.text.left(caret)) + fm.horizontalAdvance(m_renEdit.preedit);
    if (caretRel - m_renEdit.scroll > areaW - 6) m_renEdit.scroll = caretRel - areaW + 6;
    if (caretRel - m_renEdit.scroll < 2) m_renEdit.scroll = caretRel - 2;
    const qreal textW = fm.horizontalAdvance(m_renEdit.text) + fm.horizontalAdvance(m_renEdit.preedit);
    m_renEdit.scroll = qBound<qreal>(0.0, m_renEdit.scroll, qMax<qreal>(0.0, textW - areaW + 4));
}

void XjsSearchWindow::RenameRender(QPainter& p) const {
    if (!m_rename.Active()) return;
    const QRectF r = RenameRect();
    if (r.width() <= 0 || r.height() <= 0) return;
    if (r.bottom() <= m_L.list.top() || r.top() >= m_L.list.bottom()) return;   /* 滚出视口不画 */
    const Skin& s = m_skin;
    p.save();
    p.setClipRect(m_L.list);
    p.setPen(Qt::NoPen);
    p.setBrush(s.panel2);
    p.drawRoundedRect(r, 5, 5);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(s.accent, 1.2));
    p.drawRoundedRect(r, 5, 5);

    const QRectF inner = RenameTextRectOf(r);
    /* 文本/选区/光标裁进内容区：长文件名滚动后不能盖到右侧列（参照组件 Render 的 area 裁剪） */
    p.setClipRect(inner, Qt::IntersectClip);
    const QFont f = App::Get().UiFont(dims::kFontRow, QFont::Normal);
    const QFontMetricsF fm(f);
    const qreal off = qMax<qreal>(0, m_renEdit.scroll);
    const qreal cy = (r.top() + r.bottom()) / 2;
    const qreal lineH = dims::kFontRow * 1.5;
    /* 选区药丸（参照 XjsRenameRender：蓝 0.22/0.48/0.95/0.80；组件画法 = 框高-2px） */
    if (m_renEdit.selStart >= 0 && m_renEdit.selEnd > m_renEdit.selStart) {
        const qreal sx1 = inner.left() - off + fm.horizontalAdvance(m_renEdit.text.left(qBound(0, m_renEdit.selStart, m_renEdit.text.size())));
        const qreal sx2 = inner.left() - off + fm.horizontalAdvance(m_renEdit.text.left(qBound(0, m_renEdit.selEnd, m_renEdit.text.size())));
        QColor sel;
        sel.setRgbF(0.22f, 0.48f, 0.95f);
        sel.setAlphaF(0.80f);
        p.fillRect(QRectF(sx1, cy - lineH / 2 + 1, sx2 - sx1, lineH - 2), sel);
    }
    p.setFont(f);
    const qreal baseY = cy + (fm.ascent() - fm.descent()) / 2.0;
    const bool empty = m_renEdit.text.isEmpty() && m_renEdit.preedit.isEmpty();
    if (empty) {
        /* 占位符（"输入新名称"）与光标由组件统一画：空文本也显示光标（参照同口径） */
        p.setPen(s.textFaint);
        p.drawText(QRectF(inner.left() - off, r.top(), inner.width(), r.height()),
                   Qt::AlignLeft | Qt::AlignVCenter, Tr(QStringLiteral("对话框.重命名占位符")));
    } else {
        p.setPen(s.text);
        p.drawText(QPointF(inner.left() - off, baseY), m_renEdit.text);
    }
    if (!m_renEdit.preedit.isEmpty()) {
        const qreal px0 = inner.left() - off + fm.horizontalAdvance(m_renEdit.text.left(qBound(0, m_renEdit.caret, m_renEdit.text.size())));
        const qreal pw = fm.horizontalAdvance(m_renEdit.preedit);
        p.setPen(s.accent);
        p.drawText(QPointF(px0, baseY), m_renEdit.preedit);
        p.setPen(QPen(s.accent, 1.0));
        p.drawLine(QPointF(px0, baseY + fm.descent() + 1), QPointF(px0 + pw, baseY + fm.descent() + 1));
    }
    /* 光标用文字色：选中底色是蓝的，强调色/白光标会同色看不见（参照注释原文） */
    if (m_renEdit.caretOn) {
        const qreal cx = inner.left() - off
                       + fm.horizontalAdvance(m_renEdit.text.left(qBound(0, m_renEdit.caret, m_renEdit.text.size())))
                       + fm.horizontalAdvance(m_renEdit.preedit);
        p.fillRect(QRectF(cx, cy - lineH / 2 + 1, 1.0, lineH - 2), s.text);
    }
    p.restore();
}

/* 编辑态文本操作（私有辅件集中一处，纯操作走 TextEditOps） */
void XjsSearchWindow::RenDeleteSelection() {
    TextEditOps::DeleteSelection(m_renEdit);
}

void XjsSearchWindow::RenMoveCaret(int delta, bool extend, bool word) {
    /* 无 Shift 且已有选区：←/→ 先收拢到选区端点（原生 EDIT 语义）；
       Ctrl+词跳按参照分支优先，从当前光标跳词 */
    if (!extend && !word && m_renEdit.HasSelection()) {
        TextEditOps::CaretTo(m_renEdit, (delta > 0) ? m_renEdit.selEnd : m_renEdit.selStart, false);
        m_renEdit.caretOn = true;
        RenameEnsureCaretVisible();
        return;
    }
    int to = m_renEdit.caret;
    if (word) to = (delta > 0) ? EditWordRight(m_renEdit.text, m_renEdit.caret) : EditWordLeft(m_renEdit.text, m_renEdit.caret);
    else to = qBound(0, xjs::text::Step(m_renEdit.text, m_renEdit.caret, delta), m_renEdit.text.size());
    if (extend) TextEditOps::ExtendTo(m_renEdit, to, TextEditOps::AnchorOf(m_renEdit));
    else TextEditOps::CaretTo(m_renEdit, to, false);
    m_renEdit.caretOn = true;
    RenameEnsureCaretVisible();
}

void XjsSearchWindow::RenMoveEdge(bool toEnd, bool extend) {
    const int to = toEnd ? m_renEdit.text.size() : 0;
    if (extend) TextEditOps::ExtendTo(m_renEdit, to, TextEditOps::AnchorOf(m_renEdit));
    else TextEditOps::CaretTo(m_renEdit, to, false);
    m_renEdit.caretOn = true;
    RenameEnsureCaretVisible();
}

void XjsSearchWindow::RenameSnapshotUndo() {
    m_renUndoText = m_renEdit.text;
    m_renUndoCaret = m_renEdit.caret;
    m_renUndoValid = true;
    m_rename.SetDragging(false);
}

void XjsSearchWindow::RenameUndoText() {
    if (!m_renUndoValid) return;
    m_renUndoValid = false;
    m_renEdit.text = m_renUndoText;
    m_renEdit.caret = qBound(0, m_renUndoCaret, m_renEdit.text.size());
    m_renEdit.selStart = -1;
    m_renEdit.selEnd = -1;
    m_renEdit.anchor = -1;
    m_renEdit.preedit.clear();
    m_renEdit.caretOn = true;
    ClearErrText();
    RenameEnsureCaretVisible();
}

void XjsSearchWindow::RenameInputText(const QString& t) {
    if (t.isEmpty()) return;
    RenameSnapshotUndo();
    RenDeleteSelection();
    TextEditOps::Insert(m_renEdit, t, false);
    m_renEdit.caretOn = true;
    ClearErrText();   /* 按键即清错误（参照：校验失败留在编辑态，下次按键清错误） */
    RenameEnsureCaretVisible();
}

/* 编辑态键路由（参照 XjsRenameKey；Tab 跳行由宿主拦——需要滚动） */
bool XjsSearchWindow::RenameKey(QKeyEvent* ev) {
    if (!m_rename.Active()) return false;
    const int key = ev->key();
    const bool ctrl = (ev->modifiers() & Qt::ControlModifier) != 0;
    const bool shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
    if (key == Qt::Key_Escape) { RenameFinish(false); return true; }
    if (key == Qt::Key_Return || key == Qt::Key_Enter) { RenameFinish(true); return true; }
    if (ctrl && key == Qt::Key_Z) {
        /* 参照 XjsLineEdit::Key：编辑态 Ctrl+Z 只撤销最近一次文字改动（单级），栈空也吞键 */
        RenameUndoText();
        return true;
    }
    if (ctrl && key == Qt::Key_A) {
        TextEditOps::SelectAll(m_renEdit);
        m_renEdit.caretOn = true;
        RenameEnsureCaretVisible();
        return true;
    }
    if (ctrl && key == Qt::Key_C) {
        RenameEditCopy();
        return true;
    }
    if (ctrl && key == Qt::Key_X) {
        RenameEditCut();
        return true;
    }
    if (ctrl && key == Qt::Key_V) {
        RenameEditPaste();
        return true;
    }
    if (ctrl && key == Qt::Key_Insert) { RenameEditCopy(); return true; }
    if (shift && key == Qt::Key_Insert) { RenameEditPaste(); return true; }
    if (key == Qt::Key_Left) { RenMoveCaret(-1, shift, ctrl); return true; }
    if (key == Qt::Key_Right) { RenMoveCaret(1, shift, ctrl); return true; }
    if (key == Qt::Key_Home) { RenMoveEdge(false, shift); return true; }
    if (key == Qt::Key_End) { RenMoveEdge(true, shift); return true; }
    if (key == Qt::Key_Backspace) {
        RenameSnapshotUndo();
        TextEditOps::DeleteBackward(m_renEdit);
        m_renEdit.caretOn = true;
        ClearErrText();
        RenameEnsureCaretVisible();
        return true;
    }
    if (key == Qt::Key_Delete) {
        RenameSnapshotUndo();
        TextEditOps::DeleteForward(m_renEdit);
        m_renEdit.caretOn = true;
        ClearErrText();
        RenameEnsureCaretVisible();
        return true;
    }
    const QString t = ev->text();
    if (!t.isEmpty() && t.at(0).isPrint()) { RenameInputText(t); return true; }
    return true;   /* 编辑态吞掉其余按键（方向之外的不漏给列表，参照同口径） */
}

void XjsSearchWindow::RenameEditCopy() {
    if (m_renEdit.selEnd > m_renEdit.selStart)
        QGuiApplication::clipboard()->setText(m_renEdit.text.mid(m_renEdit.selStart, m_renEdit.selEnd - m_renEdit.selStart));
    m_renEdit.caretOn = true;
}

void XjsSearchWindow::RenameEditCut() {
    if (m_renEdit.selEnd <= m_renEdit.selStart) return;
    RenameEditCopy();
    RenameSnapshotUndo();
    RenDeleteSelection();
    m_renEdit.caretOn = true;
    ClearErrText();
    RenameEnsureCaretVisible();
}

void XjsSearchWindow::RenameEditPaste() {
    /* 参照 XjsLineEdit::Paste（multiline=false）：单行框里换行折成空格，不直接丢掉 */
    QString s = QGuiApplication::clipboard()->text();
    for (QChar& ch : s) {
        if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) ch = QLatin1Char(' ');
    }
    RenameInputText(s);
}

void XjsSearchWindow::RenameEditSelectAll() {
    TextEditOps::SelectAll(m_renEdit);
    m_renEdit.caretOn = true;
    RenameEnsureCaretVisible();
}

void XjsSearchWindow::RenameEditDelete() {
    /* 参照 XjsEditMenuApplyCmd：菜单「删除」= DeleteSel，只删当前选区（无选区不动） */
    if (m_renEdit.selEnd <= m_renEdit.selStart) return;
    RenameSnapshotUndo();
    RenDeleteSelection();
    m_renEdit.caretOn = true;
    ClearErrText();
    RenameEnsureCaretVisible();
}

void XjsSearchWindow::RenameMouseDown(const QPointF& pt, bool shift) {
    const QRectF r = RenameRect();
    const QRectF inner = RenameTextRectOf(r);
    const QFontMetricsF fm(App::Get().UiFont(dims::kFontRow, QFont::Normal));
    const qreal x = pt.x() - inner.left() + m_renEdit.scroll;
    const QString& all = m_renEdit.text;
    const int idx = xjs::text::NearestBoundary(all, fm, x);
    if (shift) {
        TextEditOps::ExtendTo(m_renEdit, idx, TextEditOps::AnchorOf(m_renEdit));
    } else {
        /* 按下不成选区（参照 XjsLineEdit.MouseDown）：锚点挂起，拖动才落成选区 */
        TextEditOps::CaretTo(m_renEdit, idx, false);
        m_renEdit.anchor = idx;
    }
    m_rename.SetDragging(true);
    m_renEdit.caretOn = true;
    RenameEnsureCaretVisible();
}

void XjsSearchWindow::RenameMouseMove(const QPointF& pt) {
    if (!m_rename.Dragging()) return;
    const QRectF r = RenameRect();
    const QRectF inner = RenameTextRectOf(r);
    const QFontMetricsF fm(App::Get().UiFont(dims::kFontRow, QFont::Normal));
    const qreal x = pt.x() - inner.left() + m_renEdit.scroll;
    const int idx = xjs::text::NearestBoundary(m_renEdit.text, fm, x);
    m_renEdit.caret = idx;
    if (m_renEdit.anchor >= 0 && idx != m_renEdit.anchor) {   /* 第一次真的移动 = 拖选成立 → 落锚 */
        m_renEdit.selStart = qMin(m_renEdit.anchor, idx);
        m_renEdit.selEnd = qMax(m_renEdit.anchor, idx);
    }
    m_renEdit.caretOn = true;
    RenameEnsureCaretVisible();
}

void XjsSearchWindow::RenameMouseUp() {
    if (!m_rename.Dragging()) return;
    m_rename.SetDragging(false);
    m_renEdit.anchor = -1;
    if (m_renEdit.selStart >= 0 && m_renEdit.selStart == m_renEdit.selEnd) m_renEdit.selStart = m_renEdit.selEnd = -1;   /* 零长收拢 */
}

void XjsSearchWindow::RenameDoubleClick(const QPointF& pt) {
    const QRectF r = RenameRect();
    const QRectF inner = RenameTextRectOf(r);
    const QFontMetricsF fm(App::Get().UiFont(dims::kFontRow, QFont::Normal));
    const qreal x = pt.x() - inner.left() + m_renEdit.scroll;
    const int i = xjs::text::NearestBoundary(m_renEdit.text, fm, x);
    const int a = EditWordLeft(m_renEdit.text, i);
    const int b = EditWordRight(m_renEdit.text, i);
    if (b <= a) return;
    TextEditOps::ExtendTo(m_renEdit, b, a);
    m_renEdit.anchor = -1;
    m_rename.SetDragging(false);
    m_renEdit.caretOn = true;
    RenameEnsureCaretVisible();
}


QString XjsSearchWindow::SelectedText() const {
    if (!HasSelection()) return QString();
    return m_textEdit.text.mid(m_textEdit.selStart, m_textEdit.selEnd - m_textEdit.selStart);
}

bool XjsSearchWindow::TakeOpenTagAtEnd() {
    QString t = m_textEdit.text;
    if (!m_tags.TakeTrailingOpen(t)) return false;
    m_textEdit.text.clear();          /* 展开胶囊后框内文字 = 那颗的值（空） */
    m_textEdit.caret = 0;
    m_textEdit.selStart = m_textEdit.selEnd = -1;
    m_caretState.SetOn(true);
    RecomputeLayout();
    UndoRecord();
    return true;
}

bool XjsSearchWindow::CloseTagEdit(bool cancel) {
    if (!IsEditingTag()) return false;
    const QString val = m_textEdit.text;
    const bool changed = m_tags.CloseEdit(val, cancel);
    /* 空值 / 读不懂的值都留在链上，只是不参与查询（参照 XjsHostedEditClose）。用户口径
       "胶囊为空, 即使我点到别处, 你也不应该删除胶囊哦, 顶多就是不执行它"；删除只由 × /
       右键删除 / 退格这类用户主动动作触发。 */
    m_textEdit.text = m_tags.stash;
    m_tags.stash.clear();
    m_textEdit.caret = m_textEdit.text.size();
    m_textEdit.selStart = m_textEdit.selEnd = -1;
    RecomputeLayout();
    UndoRecord();   /* 收口 = 一个形状（值写回链/编辑权还给尾区），Ctrl+Z 要能撤回点开之前 */
    return changed;
}

bool XjsSearchWindow::CommitInlineTags() {
    const bool changed = m_tags.CommitInline(m_textEdit.text);
    if (changed) {
        m_textEdit.caret = m_textEdit.text.size();
        m_textEdit.selStart = m_textEdit.selEnd = -1;
        RecomputeLayout();
        UndoRecord();
    }
    return changed;
}

bool XjsSearchWindow::SyncLiveEdit() {
    if (!IsEditingTag()) return false;
    const int idx = m_tags.editIndex;
    if (idx < 0 || idx >= m_tags.items.size()) return false;
    bool changed = false;
    const QString oldVal = m_tags.items[idx].value;
    const bool oldBad = m_tags.items[idx].bad;
    QString tail;
    if (m_tags.StepValueEdit(m_textEdit.text, &tail)) {
        /* 值区收口 + 尾区另起条件：编辑权交回尾区，按新尾词重搜 */
        m_textEdit.text = tail;
        m_textEdit.caret = tail.size();
        m_textEdit.selStart = m_textEdit.selEnd = -1;
        RecomputeLayout();
        return true;
    }
    changed = (m_tags.items[idx].value != oldVal || m_tags.items[idx].bad != oldBad);
    if (m_tags.items[idx].dim == TD_AI) {
        /* 一句话档不产出谓词，只负责实时生成后面的条件（现有版 XjsHostedAiRegenAt 同义：
           不要等回车才生成，半句话也先按已认出的部分搜；旧句子生成物先清掉，别叠在链上）。 */
        const bool any = ExpandSentenceTag(m_tags, idx);
        m_tags.items[idx].bad = !any && !m_textEdit.text.trimmed().isEmpty();
        changed = true;
        if (m_tags.hoverIndex >= m_tags.items.size()) m_tags.hoverIndex = -1;
    }
    if (changed) RecomputeLayout();
    return changed;
}

QString XjsSearchWindow::QueryJson(QString* error) const {
    if (!IsEditingTag()) return m_tags.QueryJson(m_query.Mode(), m_textEdit.text, m_query.ContentSearchSetting(), error);
    /* 编辑中的值由 SyncLiveEdit 实时写进 items；收口前 editIndex 那颗仍按当前值参与查询，
       尾区条件在 stash 里。不能拿框内原始文字覆盖 —— 含引号/空格的值会被写成坏值。 */
    TagStrip snap = m_tags;
    snap.editIndex = -1;
    return snap.QueryJson(m_query.Mode(), m_tags.stash, m_query.ContentSearchSetting(), error);
}

QString XjsSearchWindow::ChainText() const {
    if (!IsEditingTag()) return m_tags.ChainText(m_textEdit.text);
    TagStrip snap = m_tags;
    snap.editIndex = -1;
    return snap.ChainText(m_tags.stash);
}

int XjsSearchWindow::TagIndexAt(const QPointF& pt, bool* closeHit) const {
    return m_tags.HitTest(pt, closeHit);
}

void XjsSearchWindow::SetTagHover(int index, bool closeHit) {
    const int part = index < 0 ? -1 : (closeHit ? 3 : 0);
    if (m_tags.hoverIndex == index && m_tags.hoverClose == closeHit &&
        m_tags.hoverPart == part) return;
    m_tags.hoverIndex = index;
    m_tags.hoverClose = closeHit;
    m_tags.hoverPart = part;
    RecomputeLayout();
}

void XjsSearchWindow::RemoveTag(int index) {
    if (index < 0 || index >= m_tags.items.size()) return;
    m_tags.Remove(index);
    RecomputeLayout();
    UndoRecord();
}

/* 成段摘胶囊 / 清整链的唯一入口：TagStrip 的增删只改 items 与各自矩形，而 `Arrange` 会把
   `m_L.editRect` 就地改写成 tail 矩形（有空链时 = 全框）。删完不重算布局，占位提示和尾词
   就会停在被删胶囊之后（用户实测：全选删除，胶囊没了但文字区右移不还原）。宿主禁止绕过
   这里直接调 `Tags().RemoveRange/Clear`。 */
void XjsSearchWindow::RemoveTagRange(int lo, int hi) {
    lo = qBound(0, lo, (int)m_tags.items.size());
    hi = qBound(lo, hi, (int)m_tags.items.size());
    if (lo >= hi) return;
    m_tags.RemoveRange(lo, hi);
    RecomputeLayout();
    UndoRecord();
}

void XjsSearchWindow::ClearTags() {
    if (m_tags.items.isEmpty()) return;
    m_tags.Clear();
    RecomputeLayout();
    UndoRecord();
}

void XjsSearchWindow::TakeChain() {
    m_tags.Clear();
    m_textEdit.text.clear();
    m_textEdit.preedit.clear();
    m_textEdit.caret = 0;
    m_textEdit.selStart = m_textEdit.selEnd = -1;
    m_caretState.SetOn(true);
    RecomputeLayout();
    UndoRecord();
}

void XjsSearchWindow::OpenTagEdit(int index) {
    if (index < 0 || index >= m_tags.items.size()) return;
    /* 自定义模式 / 字面量 / 无档胶囊不可就地编辑（参照 dim=NONE 的托管标签：点卡体不展开，×/删除键摘除） */
    const InputTag& target = m_tags.items[index];
    if (!TagCanEdit(target)) return;
    if (IsEditingTag()) CloseTagEdit(false);
    m_tags.OpenEdit(index, m_textEdit.text);
    m_textEdit.text = TagQuoteEditValue(m_tags.items[index].dim, m_tags.items[index].value);
    m_textEdit.caret = m_textEdit.text.size();
    m_textEdit.selStart = m_textEdit.selEnd = -1;
    m_caretState.SetOn(true);
    RecomputeLayout();
    UndoRecord();   /* 展开不改链，但框内文字从尾区搬进值区 = 一个形状 */
}

void XjsSearchWindow::AddTag(int dim, const QString& value) {
    m_tags.Add(dim, value);
    RecomputeLayout();
    UndoRecord();
}

bool XjsSearchWindow::SetPathTags(const QStringList& dirs) {
    /* 就地编辑中的胶囊先把当前值收口，别让 SetTailText 把编辑框清空、
       留下“标签值变了但编辑缓冲还是旧的”半状态。 */
    if (IsEditingTag()) CloseTagEdit(false);
    const auto norm = [](QString p) {
#ifdef Q_OS_WIN
        p.replace(QLatin1Char('/'), QLatin1Char('\\'));
        while (p.size() > 3 && p.endsWith(QLatin1Char('\\'))) p.chop(1);
#else
        /* POSIX 下反斜杠是合法文件名字符，不能当 Windows 分隔符替换掉；
           只收敛尾部斜杠。 */
        while (p.size() > 1 && p.endsWith(QLatin1Char('/'))) p.chop(1);
#endif
        return p;
    };
    QStringList all;
    int at = -1;
    for (int i = 0; i < m_tags.items.size(); ++i) {
        if (m_tags.items.at(i).dim != TD_PATH) continue;
        if (at < 0) at = i;
        for (const QString& p : m_tags.items.at(i).value.split(QLatin1Char('|'), Qt::SkipEmptyParts))
            all << norm(p.trimmed());
    }
    for (const QString& p : dirs)
        if (!p.trimmed().isEmpty()) all << norm(p.trimmed());
    QStringList kept;
    for (const QString& p : all) {
        if (p.isEmpty() || XjsPathListContains(kept, p)) continue;
        kept << p;
        if (kept.size() >= 32) break;
    }
    if (kept.isEmpty()) return false;
    const QString value = kept.join(QLatin1Char('|'));
    bool chainChanged = false;
    if (at >= 0) {
        /* 同档只保留一颗：旧版 set_scope 曾把多目录拼成多颗 @路径，
           这里把第一颗之后的路径胶囊一并收掉，避免遗留 AND 恒空。 */
        for (int i = m_tags.items.size() - 1; i > at; --i) {
            if (m_tags.items.at(i).dim != TD_PATH) continue;
            m_tags.Remove(i);
            chainChanged = true;
        }
        InputTag& tag = m_tags.items[at];
        if (tag.value != value) {
            tag.value = value;
            tag.bad = TagValueBad(TD_PATH, value);
            TagClearDisplayOverride(tag);
            chainChanged = true;
        }
    } else if (!TagValueBad(TD_PATH, value)) {
        /* 归一后仍编不出查询（如相对路径 `.`）= 不建，与手打 `@路径:.` 同一判据；
           否则会出现一颗永远不生效的红字路径胶囊。 */
        m_tags.Add(TD_PATH, value);
        chainChanged = true;
    }
    const bool hadText = !m_textEdit.text.isEmpty();
    if (!chainChanged && !hadText) return false;   /* 目录全在链上且框本就空: 不动链不重搜 */
    if (hadText) {
        SetTailText(QString());   /* 链尾纯文字让位给路径条件（与按住 Shift 回车同一语义） */
    } else {
        RecomputeLayout();
        UndoRecord();
    }
    return true;
}

void XjsSearchWindow::DevAddTag(int dim, const QString& value) {
    AddTag(dim, value);
}

void XjsSearchWindow::SetAiSentence(const QString& sentence) {
    m_tags.Clear();
    m_textEdit.text.clear();
    m_textEdit.preedit.clear();
    m_textEdit.caret = 0;
    m_textEdit.selStart = m_textEdit.selEnd = -1;
    m_tags.Add(TD_AI, sentence);
    ExpandSentenceTag(m_tags, m_tags.items.size() - 1);
    RecomputeLayout();
    UndoRecord();
}

void XjsSearchWindow::DevExpandAiLast() {
    for (int i = m_tags.items.size() - 1; i >= 0; --i) {
        if (m_tags.items[i].dim == TD_AI) {
            ExpandSentenceTag(m_tags, i);
            RecomputeLayout();
            break;
        }
    }
}

HitKind XjsSearchWindow::HitTest(const QPointF& pt) const {    if (pt.y() < m_L.titlebar.bottom()) {
        for (int b = WBTN_PIN; b <= WBTN_CLOSE; ++b) {
            const QRectF& r = m_L.btnRects[b];
            if (r.width() > 1 && r.contains(pt)) {
                switch (b) {
                case WBTN_PIN: return HitKind::WndPin;
                case WBTN_MIN: return HitKind::WndMin;
                case WBTN_MAX: return HitKind::WndMax;
                case WBTN_CLOSE: return HitKind::WndClose;
                default: break;
                }
            }
        }
        if (m_L.overflowMode && m_L.overflowBtn.contains(pt)) return HitKind::Overflow;
        if (m_L.menuBtn.contains(pt)) return HitKind::Menu;
        if (m_L.filterBtn.width() > 0 && m_L.filterBtn.contains(pt)) return HitKind::Filter;
        if (m_L.searchBox.contains(pt)) {
            if (m_L.modeBtn.contains(pt)) return HitKind::ModeBtn;
            if (m_L.historyBtn.contains(pt)) return HitKind::HistoryBtn;
            if ((!m_textEdit.text.isEmpty() || HasTags()) && m_L.clearBtn.contains(pt)) return HitKind::ClearBtn;
            /* 面包屑态: 命中可见段或「...」走面包屑跳转; 其余空白落普通 SearchBox 走聚焦编辑 */
            if (ShowSearchBreadcrumb()) {
                const int bcHit = PathBarHitAt(pt);
                if (bcHit >= 0 || bcHit == -2) return HitKind::PathBar;
            }
            if (m_L.editRect.contains(pt) && !m_tags.EditValueRect().isEmpty() &&
                m_tags.EditValueRect().contains(pt))
                return HitKind::SearchBox;   /* 编辑中的胶囊值区 = 输入框地盘 */
            bool close = false;
            if (m_tags.HitTest(pt, &close) >= 0) return HitKind::Tag;
            return HitKind::SearchBox;
        }
        return HitKind::Caption;
    }
    if (m_L.filterBar.height() > 0 && m_L.filterBar.contains(pt)) {
        if (m_L.filterBtn.width() > 0 && m_L.filterBtn.contains(pt)) return HitKind::Filter;
        if (m_L.filterScrollable &&
            m_L.filterScrollTrack.adjusted(0, -dims::kScrollHitTol, 0, dims::kScrollHitTol).contains(pt))
            return HitKind::FilterScrollbar;
        for (const FilterChip& chip : m_L.filterChips) {
            if (chip.hasArrow && chip.arrowRect.contains(pt)) return HitKind::FilterChipArrow;
            if (chip.rect.contains(pt)) return HitKind::FilterChip;
        }
        return HitKind::Caption;
    }
    if (m_L.statusbar.height() > 0 && pt.y() >= m_L.statusbar.top()) return HitKind::StatusArea;
    if (PreviewVisible() && PreviewResizerHit(pt)) return HitKind::PreviewResizer;
    if (PreviewVisible() && m_L.preview.contains(pt)) return HitKind::PreviewArea;
    if (m_L.list.contains(pt)) return HitKind::ListArea;
    return HitKind::Client;
}

} // namespace xjs

