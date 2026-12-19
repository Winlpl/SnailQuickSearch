/*
 * xjs_guide.cpp — 新手引导动画（参照 S/界面/xjs_guide.cpp：模态遮罩 + accent 呼吸环 +
 * 说明卡 + 演示光标；状态归每窗 XjsSearchWindow::m_guide，"不再提示"归进程 App::guideDismissed）。
 *
 * 【时序】主窗显示 800ms 后未"不再提示"自动播（宿主 StartGuideAutoTimer）；☰菜单"引导动画"
 *        随时重开且不改记忆；走完最后一步或点"不再提示"记入配置，跳过/Esc 不记。
 * 【输入】引导期宿主把所有键鼠/滚轮/右键/IME 先转给本文件，只有卡片按钮与 Esc/←/→/Enter/Space 生效。
 * 【绘制】整帧最后盖在全部层上：遮罩 0.45 + 洞外再叠 0.55；洞为直角矩形，靠 accent 圆角环压住洞缘
 *        （与参照同一套抽象渲染口径，不做挖洞几何）。
 */
#include "xjs_app.h"
#include "xjs_config.h"
#include "xjs_i18n.h"
#include "xjs_search_window.h"

#include <QDateTime>
#include <QFontMetricsF>
#include <QImage>
#include <QKeyEvent>
#include <QPainter>
#include <QStringList>
#include <QVector>
#include <cmath>

namespace xjs {
namespace {

/* 步骤表（参照 kGuideSteps 同序；target = 一帧布局矩形，text/title = i18n 点分主键现取） */
enum { GT_SEARCHBOX = 0, GT_MODEBTN, GT_HISTBTN, GT_LIST, GT_PREVIEW, GT_MENUBTN, GT_FILTERBTN, GT_STATUSBAR };
enum { GC_NONE = 0, GC_INPUT, GC_CLICK };

struct GuideStep {
    int target;
    const char* title;
    const char* text;
    int cursor;
};

const GuideStep kGuideSteps[] = {
    {GT_SEARCHBOX, "引导.搜索框标题", "引导.搜索框文本", GC_INPUT},
    {GT_MODEBTN, "引导.搜索模式标题", "引导.搜索模式文本", GC_CLICK},
    {GT_HISTBTN, "引导.搜索历史标题", "引导.搜索历史文本", GC_CLICK},
    {GT_SEARCHBOX, "引导.右键菜单标题", "引导.右键菜单文本", GC_CLICK},
    {GT_LIST, "引导.文件列表标题", "引导.文件列表文本", GC_CLICK},
    {GT_PREVIEW, "引导.预览面板标题", "引导.预览面板文本", GC_NONE},
    {GT_SEARCHBOX, "引导.历史导航标题", "引导.历史导航文本", GC_NONE},
    {GT_MENUBTN, "引导.主菜单标题", "引导.主菜单文本", GC_NONE},
    {GT_FILTERBTN, "引导.分类筛选标题", "引导.分类筛选文本", GC_NONE},
    {GT_STATUSBAR, "引导.状态栏标题", "引导.状态栏文本", GC_NONE},
};
const int kGuideStepN = int(sizeof(kGuideSteps) / sizeof(kGuideSteps[0]));

/* 卡内命令控件编码（按下待定/悬停共用；松开仍命中同一控件才触发） */
enum { GBTN_NONE = 0, GBTN_NOMORE = 1, GBTN_SKIP = 2, GBTN_PREV = 3, GBTN_NEXT = 4 };

/* 点击演示时序（参照 400ms 后按压，650ms 回弹，600ms 涟漪） */
const qreal kClickAt = 400.0, kClickMs = 650.0, kRippleMs = 600.0;
const qreal kTextLineH = 20.4;   /* 12px × 1.7，参照 DWrite 行距 */

QString GuideT(const char* key) { return Tr(QString::fromUtf8(key)); }

QRectF GuideTargetRect(const Layout& L, int t) {
    switch (t) {
        case GT_SEARCHBOX: return L.searchBox;
        case GT_MODEBTN: return L.modeBtn;
        case GT_HISTBTN: return L.historyBtn;
        case GT_LIST: return L.list;
        case GT_PREVIEW: return L.preview;
        case GT_MENUBTN: return L.menuBtn;
        case GT_FILTERBTN: return L.filterBtn;
        case GT_STATUSBAR: return L.statusbar;
        default: return QRectF();
    }
}

bool GuideRectVisible(const QRectF& r) { return r.width() >= 1 && r.height() >= 1; }

qreal GuideClamp(qreal v, qreal lo, qreal hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* 段内按字符换行（CJK 无空格；Latin 优先回退到最近空格，等价 WrapAtWordBoundaryOrAnywhere）。
   段间以 \n 分条（语言包静态受控换行）；空段占一行，与参照空行推进 20.4 同义。 */
/* 避头尾：中文收尾标点不落行首（超宽一字符也收在本行，等价 DWrite 的 CJK 断行规则） */
bool GuideClosingPunct(QChar ch) {
    static const QString kSet = QStringLiteral("。，、；：！？）》」』】〕〗〙〛…·％");
    return kSet.contains(ch);
}

QStringList GuideWrapSegment(const QString& seg, const QFontMetricsF& fm, qreal maxW) {
    QStringList lines;
    if (seg.isEmpty()) { lines.append(QString()); return lines; }
    QString cur;
    for (const QChar ch : seg) {
        const QString next = cur + ch;
        if (!cur.isEmpty() && fm.horizontalAdvance(next) > maxW) {
            if (GuideClosingPunct(ch)) {
                lines.append(next);
                cur.clear();
                continue;
            }
            /* 只有正在断一个 ASCII 单词时才回退到最近空格；CJK 按字断行，
               否则 "2. 支持 * ? 通配符…" 会被空格回退成 "2. 支持 * ?" 单行。 */
            const int sp = (ch.unicode() < 0x80 && ch.isLetterOrNumber())
                               ? cur.lastIndexOf(QLatin1Char(' ')) : -1;
            if (sp > 0) {
                lines.append(cur.left(sp));
                cur = cur.mid(sp + 1);
            } else {
                lines.append(cur);
                cur.clear();
            }
        }
        cur += ch;
    }
    lines.append(cur);
    return lines;
}

/* 卡片几何（渲染/命中同源；正文按 \n 分段并逐段换行量高） */
struct GuideRects {
    QRectF spot;
    QRectF card;
    QRectF noMore, skip, prev, next;
    qreal textTop = 0, actY = 0, navY = 0, btnH = 0;
};

qreal GuideTextParas(const char* key, qreal maxW, QVector<QStringList>* paras) {
    const QFontMetricsF fm(App::Get().UiFont(12));
    const QString s = GuideT(key);
    qreal total = 0;
    const QStringList segs = s.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
    for (const QString& seg : segs) {
        const QStringList lines = GuideWrapSegment(seg, fm, maxW);
        total += qreal(lines.size()) * kTextLineH;
        paras->append(lines);
    }
    return total;
}

GuideRects GuideLayout(const Layout& L, int rawStep, int idx, int count,
                       QVector<QStringList>* paras) {
    const GuideStep& st = kGuideSteps[rawStep];
    const qreal W = L.w, H = L.h;
    GuideRects R;
    R.spot = GuideTargetRect(L, st.target);
    const qreal pad = 16, padV = 14, cardW = 320, titleH = 20, btnH = 26;
    R.btnH = btnH;
    const qreal textH = GuideTextParas(st.text, cardW - pad * 2, paras);
    const qreal cardH = padV + titleH + 8 + textH + 12 + btnH + 10 + btnH + padV;
    const qreal cx = GuideClamp(R.spot.left(), 8, qMax<qreal>(8, W - cardW - 8));
    qreal cy = R.spot.bottom() + 14;
    if (cy + cardH > H - 8) cy = qMax<qreal>(8, R.spot.top() - cardH - 14);
    cy = GuideClamp(cy, 8, qMax<qreal>(8, H - cardH - 8));
    R.card = QRectF(cx, cy, cardW, cardH);
    R.textTop = cy + padV + titleH + 8;
    R.actY = cy + cardH - padV - btnH;
    R.navY = R.actY - 10 - btnH;
    const QFontMetricsF fm(App::Get().UiFont(12));
    qreal x = cx + pad;
    const qreal nw = fm.horizontalAdvance(GuideT("引导.不再提示")) + 12;
    R.noMore = QRectF(x, R.actY, nw, btnH);
    x = R.noMore.right() + 8;
    const qreal sw = fm.horizontalAdvance(GuideT("引导.跳过引导")) + 24;
    R.skip = QRectF(x, R.actY, sw, btnH);
    const qreal pw = fm.horizontalAdvance(GuideT("引导.上一步")) + 24;
    const qreal tx = fm.horizontalAdvance(GuideT(idx < count - 1 ? "引导.下一步" : "引导.完成")) + 24;
    R.next = QRectF(cx + cardW - pad - tx, R.navY, tx, btnH);
    R.prev = QRectF(R.next.left() - 8 - pw, R.navY, pw, btnH);
    return R;
}

int GuideHit(const GuideRects& R, const QPointF& pt, int idx) {
    auto in = [&](const QRectF& r) { return r.contains(pt); };
    if (in(R.noMore)) return GBTN_NOMORE;
    if (in(R.skip)) return GBTN_SKIP;
    if (idx > 0 && in(R.prev)) return GBTN_PREV;   /* 首步上一步隐藏（保位不接点） */
    if (in(R.next)) return GBTN_NEXT;
    return GBTN_NONE;
}

/* 演示光标 PNG（参照内嵌 26×32 位图；8x 超采样） */
QImage GuideCursorImage() {
    static QImage img;
    if (img.isNull()) {
        /* 参照 kGuideCursorPng 的 RGB 轮廓重建成不透明位图：参照 PNG 的 alpha 通道实测只有 1/255
           （旧实现按 BGR 解码不读 alpha），Qt 必须把有 RGB 覆盖的像素补成不透明，否则整颗光标
           透明不可见。轮廓/配色不变（黑填充 + 白描边）。 */
        static const char kCursorB64[] =
            "iVBORw0KGgoAAAANSUhEUgAAABoAAAAgCAYAAAAMq2gFAAAAAXNSR0IArs4c6QAAAARnQU1BAACxjwv8YQUAAAAJcEhZcwAADsMAAA7DAcdvqGQAAAGnSURBVEhL7ZUtr8IwFIYRE4gJBAKBQCAQSCQ/ADGBmJhEIhCTE3NIBAIxiUAgJhD8gAnExARiYhKBQEwiEefmPUlvmvI56G5yb+6TkJC167O+bU8rlZ9msVjQcrkk0zRJbdPK4XAgsNvtqFarlScTIpBlGTWbzXJkEOHneR7LTqcTdbtd/TIhwv/RaESXy4XO5zP1+329MlkEBoMBiyC0bVufTBWBXq/HEQLXdfXIbolAp9PhzQHm8/lVe2HuiUCj0aA4jlm2Xq/JMIyb/V7ikQjgIG+3W5ZFUfT+wX4mApgJqgdI05QwU7XPU14RCabTKcvQH2uotj+kiAhgF4I8z4udtWei4XDIsaEWHo9Hlgj2+/3d966QRSg9avlJkoQHxSHG+mw2G97uk8nkqu9DhAgvYTB8tdzu+z6LMDP5eWEgQd5yLHL27Xabn61Wq89FArGF1UqAtcBsq9Xq+zIhms1mPAhmVkp84ioX5QWzKS0+GQhKi0+ltPhU/nZ8rVaLHMehIAi+b13LsvSJRHwyEIVhSPV6XZ8IJQlRYeuPx+Pi18I/v4Yv/TUqdyyXFHcAAAAASUVORK5CYII=";
        img = QImage::fromData(QByteArray::fromBase64(QByteArray::fromRawData(
            kCursorB64, int(sizeof(kCursorB64) - 1))));
    }
    return img;
}

} // namespace

void XjsSearchWindow::GuideStart() {
    QVector<int> visible;
    visible.reserve(kGuideStepN);
    for (int i = 0; i < kGuideStepN; ++i) {
        if (GuideRectVisible(GuideTargetRect(m_L, kGuideSteps[i].target)))
            visible.push_back(i);
    }
    if (!m_guide.Start(visible, QDateTime::currentMSecsSinceEpoch())) return;
    SetSearchFocused(false);       /* 模态接管输入：搜索框失焦（参照 XjsSearchFocus(false)） */
}

void XjsSearchWindow::GuideStop() {
    m_guide.Stop();
}

bool XjsSearchWindow::GuideKey(QKeyEvent* ev) {
    if (!m_guide.Active()) return false;
    const int key = ev->key();
    if (key == Qt::Key_Escape) {          /* Esc = 跳过，不记"不再提示" */
        GuideStop();
        return true;
    }
    if (key == Qt::Key_Left) {
        m_guide.Prev(QDateTime::currentMSecsSinceEpoch());
        return true;
    }
    if (key == Qt::Key_Right || key == Qt::Key_Return || key == Qt::Key_Enter ||
        key == Qt::Key_Space) {
        if (!m_guide.Next(QDateTime::currentMSecsSinceEpoch())) {
            App::Get().guideDismissed = true;
            SaveGuideDismissed(true);
            GuideStop();
        }
    }
    return true;   /* 其余按键一律吞掉 */
}

void XjsSearchWindow::GuideMousePress(const QPointF& pt) {
    if (!m_guide.Active()) return;
    QVector<QStringList> paras;
    const GuideRects R = GuideLayout(m_L, m_guide.RawStep(), m_guide.Index(),
                                     m_guide.Count(), &paras);
    m_guide.SetPress(GuideHit(R, pt, m_guide.Index()));
}

bool XjsSearchWindow::GuideMouseMove(const QPointF& pt) {
    if (!m_guide.Active()) return false;
    QVector<QStringList> paras;
    const GuideRects R = GuideLayout(m_L, m_guide.RawStep(), m_guide.Index(),
                                     m_guide.Count(), &paras);
    const int hover = GuideHit(R, pt, m_guide.Index());
    if (hover == m_guide.Hover()) return false;
    m_guide.SetHover(hover);
    return true;
}

void XjsSearchWindow::GuideMouseRelease(const QPointF& pt) {
    if (!m_guide.Active()) return;
    const int cmd = m_guide.Press();
    m_guide.SetPress(GBTN_NONE);
    QVector<QStringList> paras;
    const GuideRects R = GuideLayout(m_L, m_guide.RawStep(), m_guide.Index(),
                                     m_guide.Count(), &paras);
    const bool still = cmd != GBTN_NONE && GuideHit(R, pt, m_guide.Index()) == cmd;
    if (!still) return;
    switch (cmd) {
        case GBTN_NOMORE:
            App::Get().guideDismissed = true;
            SaveGuideDismissed(true);
            GuideStop();
            break;
        case GBTN_SKIP:
            GuideStop();
            break;
        case GBTN_PREV:
            m_guide.Prev(QDateTime::currentMSecsSinceEpoch());
            break;
        case GBTN_NEXT:
            if (!m_guide.Next(QDateTime::currentMSecsSinceEpoch())) {
                App::Get().guideDismissed = true;
                SaveGuideDismissed(true);
                GuideStop();
            }
            break;
        default:
            break;
    }
}

void XjsSearchWindow::GuideRender(QPainter& p) {
    if (!m_guide.Active()) return;
    const Layout& L = m_L;
    const qreal W = L.w, H = L.h;
    const int raw = m_guide.RawStep();
    const GuideStep& st = kGuideSteps[raw];
    QVector<QStringList> paras;
    const GuideRects R = GuideLayout(L, raw, m_guide.Index(), m_guide.Count(), &paras);
    const Skin& sk = App::Get().skin;
    const qint64 el = QDateTime::currentMSecsSinceEpoch() - m_guide.StepStart();
    const qreal pad = 16;

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    /* 遮罩：全窗 0.45，洞外再叠 0.55（参照 .guide-mask + .guide-spot 巨影合成观感） */
    p.fillRect(QRectF(0, 0, W, H), QColor(0, 0, 0, 115));
    const QColor outer(0, 0, 0, 140);
    const QRectF& s = R.spot;
    if (s.top() > 0) p.fillRect(QRectF(0, 0, W, s.top()), outer);
    if (s.bottom() < H) p.fillRect(QRectF(0, s.bottom(), W, H - s.bottom()), outer);
    if (s.left() > 0) p.fillRect(QRectF(0, s.top(), s.left(), s.height()), outer);
    if (s.right() < W) p.fillRect(QRectF(s.right(), s.top(), W - s.right(), s.height()), outer);

    /* 呼吸高亮环：accent 2↔6px，1.8s 余弦半周期 */
    const qreal ph = 0.5 - 0.5 * std::cos(double(el) * 3.14159265358979323 / 900.0);
    const qreal ring = 2 + 4 * ph;
    const qreal ringR = 8 + ring * 0.5;
    p.setPen(QPen(sk.accent, ring));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(s.adjusted(-ring * 0.5, -ring * 0.5, ring * 0.5, ring * 0.5), ringR, ringR);

    /* 说明卡：panel 底 + border + 10px 圆角 */
    p.setPen(QPen(sk.border, 1));
    p.setBrush(sk.panel);
    p.drawRoundedRect(R.card, 10, 10);

    /* 标题：accent 竖条 3×12 + 14px 中字重文本 */
    p.fillRect(QRectF(R.card.left() + pad, R.card.top() + 16, 3, 12), sk.accent);
    p.setPen(sk.text);
    p.setFont(App::Get().UiFont(14, QFont::DemiBold));
    p.drawText(QRectF(R.card.left() + pad + 11, R.card.top() + 14,
                      R.card.width() - pad - 11, 20),
               Qt::AlignLeft | Qt::AlignVCenter, GuideT(st.title));

    /* 正文：12px，逐段换行、固定 20.4px 行距 */
    p.setFont(App::Get().UiFont(12));
    p.setPen(sk.textDim);
    const QFontMetricsF fmText(App::Get().UiFont(12));
    qreal ty = R.textTop;
    for (const QStringList& lines : paras) {
        for (const QString& line : lines) {
            p.drawText(QPointF(R.card.left() + pad, ty + fmText.ascent()), line);
            ty += kTextLineH;
        }
    }

    /* actions 行：不再提示（透明文字钮，悬停红）+ 跳过引导（描边钮）+ 步数 */
    p.setFont(App::Get().UiFont(12));
    const QFontMetricsF fmChip(App::Get().UiFont(12));
    auto btnText = [&](const QRectF& b, const QString& t, const QColor& col) {
        p.setPen(col);
        p.drawText(b, Qt::AlignHCenter | Qt::AlignVCenter, t);
    };
    const bool h1 = m_guide.Hover() == GBTN_NOMORE || m_guide.Press() == GBTN_NOMORE;
    btnText(R.noMore, GuideT("引导.不再提示"), h1 ? QColor(0xe0442e) : sk.textFaint);

    const bool h2 = m_guide.Hover() == GBTN_SKIP || m_guide.Press() == GBTN_SKIP;
    p.setPen(QPen(h2 ? sk.borderStrong : sk.border, 1));
    p.setBrush(sk.panel2);
    p.drawRoundedRect(R.skip, 7, 7);
    btnText(R.skip, GuideT("引导.跳过引导"), h2 ? sk.text : sk.textDim);

    const QString step = Fmt(GuideT("引导.第N步"),
                             {QString::number(m_guide.Index() + 1), QString::number(m_guide.Count())});
    p.setFont(App::Get().UiFont(11));
    p.setPen(sk.textFaint);
    const qreal stw = fmChip.horizontalAdvance(step);
    p.drawText(QRectF(R.card.right() - pad - stw - 4, R.actY, stw + 8, R.btnH),
               Qt::AlignLeft | Qt::AlignVCenter, step);

    /* nav 行：上一步（首步隐藏）+ 下一步/完成（accent 填充） */
    p.setFont(App::Get().UiFont(12));
    const bool h4 = m_guide.Hover() == GBTN_NEXT || m_guide.Press() == GBTN_NEXT;
    QColor nextBg = sk.accent;
    if (h4) nextBg.setAlphaF(0.9f);
    p.setPen(Qt::NoPen);
    p.setBrush(nextBg);
    p.drawRoundedRect(R.next, 7, 7);
    btnText(R.next, GuideT(m_guide.Index() < m_guide.Count() - 1 ? "引导.下一步" : "引导.完成"),
            QColor(Qt::white));
    if (m_guide.Index() > 0) {
        const bool h3 = m_guide.Hover() == GBTN_PREV || m_guide.Press() == GBTN_PREV;
        p.setPen(QPen(h3 ? sk.borderStrong : sk.border, 1));
        p.setBrush(sk.panel2);
        p.drawRoundedRect(R.prev, 7, 7);
        btnText(R.prev, GuideT("引导.上一步"), h3 ? sk.text : sk.textDim);
    }

    /* 演示光标：26×32 缩放 0.85→1（400ms 后按压）+ accent 涟漪 */
    if (st.cursor != GC_NONE) {
        qreal tipX, tipY;
        if (st.cursor == GC_INPUT) {
            tipX = s.left() + qMin(s.width() * 0.6, 90.0);
            tipY = s.center().y();
        } else {
            tipX = s.center().x();
            tipY = s.center().y();
        }
        qreal scale = 1.0;
        if (el >= kClickAt) {
            const double span = double(el - kClickAt);
            const double e = (span < kClickMs ? span : kClickMs) / kClickMs;
            scale = (e < 0.6) ? 0.85 : 0.85 + 0.15 * ((e - 0.6) / 0.4);
        }
        const QImage img = GuideCursorImage();
        if (!img.isNull()) {
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            p.drawImage(QRectF(tipX - 2, tipY - 2, 26 * scale, 32 * scale), img);
        }
        if (el >= kClickAt && el < kClickAt + kRippleMs) {
            const double u = double(el - kClickAt) / kRippleMs;
            QColor rc = sk.accent;
            rc.setAlphaF(0.9 * (1.0 - u));
            const qreal rr = 11 * (0.4 + 1.8 * u);
            p.setPen(QPen(rc, 2));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(QPointF(tipX + 12, tipY + 12), rr, rr);
        }
    }
    p.restore();
}

} // namespace xjs
