#include "xjs_chrome.h"
#include "xjs_path.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QPixmap>
#include <QPixmapCache>
#include <QPainterPath>
#include <QFontMetricsF>
#include <QImage>
#include <QTextLayout>
#include <QTextOption>
#include <QIcon>
#include <QLinearGradient>
#include <QRadialGradient>
#include <QTransform>
#include <cmath>
#include <vector>

#include "xjs_app.h"
#include "xjs_category_icons.h"
#include "xjs_dims.h"
#include "xjs_i18n.h"
#include "xjs_tags.h"

namespace xjs {
namespace {

using namespace dims;

/* 侧栏内容流几何：渲染、拖动落点、插入线三处同源（参照 XjsSideGroupBlockH）。 */
constexpr qreal kSidePinPad  = 4;
constexpr qreal kSideBandH   = 28;
constexpr qreal kSideHeadH   = 24;
constexpr qreal kSideItemH   = 30;
constexpr qreal kSideItemGap = 2;
/* 侧栏内容左右内边距：高亮带/条目/拖入线同源，且左右对称（右 10 同时避开右缘滚动条 4px 槽） */
constexpr qreal kSidePadL    = 10;
constexpr qreal kSidePadR    = 10;
/* 标题高亮带内左右留白：▾ 左缘与 ✕ 右缘到带子边缘等距（各留 8px），不再贴边 */
constexpr qreal kHeadPadX    = 8;

constexpr int kDangerRgb = 0xe0442e;   /* 现有版 XJS_DANGER_RGB（非皮肤变量） */
constexpr qreal kFilterChipIconSize = 16.0;
constexpr qreal kFilterChipIconGap  = 5.0;

/* 分类胶囊图标：与侧栏同一套 Filter.json "图标" 主键，缓存可每帧取 */
QPixmap FilterChipPixmap(const QString& name) {
    return CategoryIconPixmap(CategoryIconKeyForName(name));
}

/* 应用图标：资源/ 里一份 ico（与现有版 RCDATA 205 同源文件） */
const QIcon& AppIcon() {
    static QIcon icon;
    if (icon.isNull()) {
        const QString appDir = QCoreApplication::applicationDirPath();
        /* 发布包把图标直接放在 exe 同目录（与 main.cpp 设 QApplication::windowIcon 同口径），
           优先取这里；否则脱离源码树运行会找不到资源/ 下的 ico。 */
        const QStringList direct = { QStringLiteral("snailsearch.ico"), QStringLiteral("snailsearch.png") };
        for (const QString& fn : direct) {
            const QString cand = XjsPathJoin(appDir, fn);
            if (QFile::exists(cand)) { icon = QIcon(cand); break; }
        }
        QDir dir(appDir);
        for (int i = 0; i < 6; ++i) {
            const QString cand = dir.absoluteFilePath(QStringLiteral("SnailQuickSearch/资源/snailsearch.ico"));
            if (QFile::exists(cand)) { icon = QIcon(cand); break; }
            if (!dir.cdUp()) break;
        }
        if (icon.isNull()) {
            const QString beside = XjsPathJoin(appDir, QStringLiteral("资源/snailsearch.ico"));
            if (QFile::exists(beside)) icon = QIcon(beside);
        }
    }
    return icon;
}

QFont FontOf(qreal px, int weight) { return App::Get().UiFont(px, weight); }

/* 圆头/方头统一用 Painter 的 pen；现有版 DrawLine 用的圆头描边样式 */
QPen LinePen(const QColor& c, qreal w) {
    QPen pen(c, w);
    pen.setCapStyle(Qt::RoundCap);
    return pen;
}

} // namespace

QString FilterDisplayName(const QString& name) {
    /* “全部”是筛选器的内置哨兵，不是用户分类名；英文等界面要显示 All，但内部
       过滤仍必须继续用“全部”。旧语言包没有 通用词.全部 时回落到商城分类的
       同名键（六份包都已存在），再缺才保留中文。 */
    if (!name.isEmpty() && name != QStringLiteral("全部")) return name;
    const QString key = QStringLiteral("通用词.全部");
    const QString all = Tr(key);
    if (all != key) return all;
    const QString legacyKey = QStringLiteral("商城.分类.全部");
    const QString legacy = Tr(legacyKey);
    return legacy != legacyKey ? legacy : QStringLiteral("全部");
}

Layout ComputeLayout(qreal w, qreal h, const LayoutInput& in) {
    Layout L;
    L.w = w;
    L.h = h;
    L.titlebar = QRectF(0, 0, w, kTitlebar);
    L.filterName = in.filterName;
    L.filterMode = qBound(0, in.filterMode, 2);
    L.listView = (in.viewMode <= 1);   /* VM_DENSE / VM_LIST 共用列表列；详情档 VM_DETAILS=2 用详情列 */

    const qreal sbH = in.showStatusbar ? kStatusbarH : 0;
    const qreal headH = (in.viewMode <= 2) ? kListHeadH : 0;
    const bool titleFilter = (L.filterMode == 1);

    /* ---- 标题栏下方分类栏（filterMode=2） ----
       先算分类总宽：不需要横向滚动条时，把条带高度收回去，
       高度按“上留白 + 按钮 + 下留白”算，上下留白相等（同为 ChipTop）；
       listHead/list 随 contentTop 上移，不留下一条空白槽。 */
    if (L.filterMode == 2) {
        L.filterBar = QRectF(0, kTitlebar, w, kFilterBarH);
        const QStringList names = QStringList{QStringLiteral("全部")} + in.filterCategories;
        const qreal avail = qMax<qreal>(0, w - kFilterBarPadX * 2);
        qreal total = kFilterBarChipGap * qMax(0, names.size() - 1);
        QVector<qreal> widths;
        for (const QString& n : names) {
            const QPixmap icon = FilterChipPixmap(n);
            const qreal iconW = icon.isNull() ? 0.0 : kFilterChipIconSize + kFilterChipIconGap;
            const bool hasArrow = in.filterDropdownCategories.contains(n);
            const qreal cw = MeasureText(FilterDisplayName(n), kFontMenu) + kFilterBarChipPadX * 2 + iconW +
                             (hasArrow ? kFilterChipArrowW : 0.0);
            widths.push_back(cw);
            total += cw;
        }
        L.filterContentW = total;
        L.filterViewW = avail;
        L.filterScrollMax = qMax<qreal>(0, total - avail);
        L.filterScroll = qBound<qreal>(0, in.filterScroll, L.filterScrollMax);
        qreal x = kFilterBarPadX - L.filterScroll;
        for (int i = 0; i < names.size(); ++i) {
            const QRectF r(x, kTitlebar + kFilterBarChipTop, widths[i], kFilterBarChipH);
            FilterChip chip;
            chip.rect = r;
            chip.name = names[i];
            chip.index = i;
            chip.hasArrow = in.filterDropdownCategories.contains(names[i]);
            if (chip.hasArrow)
                chip.arrowRect = QRectF(r.right() - kFilterChipArrowW, r.top(),
                                        kFilterChipArrowW, r.height());
            L.filterChips.push_back(chip);
            x += widths[i] + kFilterBarChipGap;
        }
        if (L.filterScrollMax > 0) {
            /* 窄窗不再塌成单一下拉：整排分类保持原样，底部给一条横向滚动条 */
            L.filterScrollable = true;
            L.filterScrollTrack = QRectF(kFilterBarPadX,
                                         L.filterBar.bottom() - kFilterScrollGapBottom - kFilterScrollH,
                                         avail, kFilterScrollH);
            const qreal thumbW = qMin<qreal>(avail,
                qMax<qreal>(kScrollThumbMin, avail * avail / qMax<qreal>(1.0, total)));
            L.filterScrollThumb = QRectF(
                L.filterScrollTrack.left() + (avail - thumbW) * (L.filterScroll / L.filterScrollMax),
                L.filterScrollTrack.top(), thumbW, L.filterScrollTrack.height());
        } else {
            L.filterBar.setHeight(kFilterBarChipTop * 2 + kFilterBarChipH);
        }
    }
    const qreal contentTop = L.filterMode == 2 ? L.filterBar.bottom() : kTitlebar;

    /* ---- 插件侧栏（标题栏以下、状态栏以上；列表区左界随之右移） ---- */
    qreal listLeft = 0;
    if (in.showSidebar) {
        const qreal sw = qMin<qreal>(qMax<qreal>(in.sidebarWidth, kSidebarMinW), kSidebarMaxW);
        /* 窗口过窄、列表剩余不足最小宽时整条隐藏（参照 XjsChromeLayout 的 XJS_LIST_MIN_W 闸） */
        if (w - sw >= kListMinW) {
            L.side = QRectF(0, contentTop, sw, h - sbH - contentTop);
            listLeft = sw;
        } else {
            L.side = QRectF();
        }
    } else {
        L.side = QRectF();
    }

    /* ---- 预览面板（右缘 3px 分隔条 + 面板；列表区右界随之收） ---- */
    qreal listRight = w;
    L.previewVisible = in.previewVisible;
    if (in.previewVisible) {
        /* 上限从"扣掉侧栏后的列表可用宽"导出；传整窗宽会把侧栏重复算一遍，窄窗把列表挤到 0 */
        const qreal pvW = qMin<qreal>(in.previewWidth, PreviewWidthMaxDip(w - listLeft));
        L.preview = QRectF(w - pvW - kPreviewResizerW, contentTop, pvW + kPreviewResizerW, h - sbH - contentTop);
        /* 参照 xjs_chrome.cpp:61：列表右缘 = 预览左缘 - 分隔条宽，分隔条前留独立槽；
           只收到 preview.left 会让列表比参照宽出 3px（L40）。 */
        listRight = L.preview.left() - kPreviewResizerW;
    } else {
        L.preview = QRectF(w, contentTop, 0, h - sbH - contentTop);
    }

    L.statusbar = QRectF(0, h - sbH, w, sbH);
    L.listHead = QRectF(listLeft, contentTop, qMax<qreal>(0, listRight - listLeft), headH);
    L.list = QRectF(listLeft, L.listHead.bottom(), qMax<qreal>(0, listRight - listLeft),
                    L.statusbar.top() - L.listHead.bottom());
    L.vtrack = QRectF(listRight - (in.previewVisible ? kScrollBandW : kScrollBandW + kScrollThumbInsetR),
                      L.list.top() + kScrollBandGapTop,
                      kScrollBandW - (in.previewVisible ? 0 : 0),
                      L.list.height() - kScrollBandGapTop - kScrollBandGapBottom);

    /* ---- 窗口按钮 ----
       Win 风格：右起 置顶 ─ □ ✕；Mac 风格：左起 红黄绿，置顶留在右缘；
       不显示：收起最小化/最大化/关闭，置顶图钉按「显示置顶」开关决定是否保留；
       图钉关掉时整颗按钮不占位，Win 风格的其余按钮照常贴右缘。 */
    L.ctrlStyle = qBound(0, in.ctrlStyle, 2);
    const bool showPin = in.showPin;
    const qreal bw = kWinBtnW, bh = kWinBtnH;
    const qreal menuLeft = (L.ctrlStyle == 2)
                               ? kMacLightLeft + 3 * kMacLightD + 2 * kMacLightGap + 16.0
                               : qreal(kMenuLeft);
    qreal btnLeft = w - kWinBtnMarginR;
    if (L.ctrlStyle == 2) {
        qreal lx = kMacLightLeft;
        const qreal ly = (kTitlebar - kMacLightD) / 2.0;
        for (int b : {WBTN_CLOSE, WBTN_MIN, WBTN_MAX}) {
            L.btnRects[b] = QRectF(lx, ly, kMacLightD, kMacLightD);
            lx += kMacLightD + kMacLightGap;
        }
        if (showPin) {
            L.btnRects[WBTN_PIN] =
                QRectF(w - kWinBtnMarginR - bw, (kTitlebar - bh) / 2.0, bw, bh);
            btnLeft = L.btnRects[WBTN_PIN].left();
        } else {
            L.btnRects[WBTN_PIN] = QRectF();
            btnLeft = w - kWinBtnMarginR;
        }
    } else if (L.ctrlStyle == 1) {
        qreal bx = w - kWinBtnMarginR;
        for (int b = WBTN_CLOSE; b >= WBTN_MIN; --b) {
            bx -= bw;
            L.btnRects[b] = QRectF(bx, (kTitlebar - bh) / 2.0, bw, bh);
            bx -= kWinBtnGap;
        }
        if (showPin) {
            bx -= bw;
            L.btnRects[WBTN_PIN] = QRectF(bx, (kTitlebar - bh) / 2.0, bw, bh);
            btnLeft = L.btnRects[WBTN_PIN].left();
        } else {
            L.btnRects[WBTN_PIN] = QRectF();
            btnLeft = L.btnRects[WBTN_MIN].left();
        }
    } else {
        for (int b = WBTN_PIN; b <= WBTN_CLOSE; ++b) L.btnRects[b] = QRectF();
        if (showPin) {
            L.btnRects[WBTN_PIN] =
                QRectF(w - kWinBtnMarginR - bw, (kTitlebar - bh) / 2.0, bw, bh);
            btnLeft = L.btnRects[WBTN_PIN].left();
        }
    }

    /* ---- ☰ 菜单 / 筛选下拉 ---- */
    const QString menuText = Tr(QStringLiteral("菜单.菜单按钮"));
    const qreal menuWFull = kMenuPadLeft + MeasureText(menuText, kFontMenu) + kMenuPadRight;
    qreal menuW = menuWFull;
    const QString filterName = FilterDisplayName(in.filterName);
    const qreal filterWFull = MeasureText(filterName, kFontMenu) + kFilterPadW;
    qreal filterW = titleFilter ? filterWFull : 0.0;
    L.menuCompact = false;
    L.filterCompact = false;

    auto searchAvail = [&](qreal rightEdge, qreal fW) {
        const qreal sLeft = menuLeft + menuW + kMenuGapToSearch;
        const qreal sRight = rightEdge - kSearchRightGap - (titleFilter ? (fW + kFilterGapToSearch) : 0.0);
        return sRight - sLeft;
    };
    if (searchAvail(btnLeft, filterW) < kSearchMinW) { L.menuCompact = true; menuW = kMenuIconW; }
    if (titleFilter && searchAvail(btnLeft, filterW) < kSearchMinW) { L.filterCompact = true; filterW = kFilterIconW; }

    L.menuBtn = QRectF(menuLeft, kMenuTop, menuW, kMenuBottom - kMenuTop);

    L.overflowMode = false;
    L.overflowBtn = QRectF();
    if (in.minimalCtrlMenu ||
        (searchAvail(btnLeft, filterW) < kSearchMinW && (titleFilter || L.ctrlStyle != 0))) {
        L.overflowMode = true;
        const qreal ox = w - kWinBtnMarginR - kOverflowW;
        L.overflowBtn = QRectF(ox, (kTitlebar - bh) / 2.0, kOverflowW, bh);
        if (L.ctrlStyle == 2) {
            /* Mac 红黄绿始终在左缘（系统语义），只把右缘图钉收进 `...` */
            L.btnRects[WBTN_PIN] = QRectF();
        } else {
            for (int b = WBTN_CLOSE; b >= WBTN_PIN; --b) L.btnRects[b] = QRectF();
        }
        btnLeft = ox;
    }

    qreal searchRight = 0;
    if (titleFilter && !L.overflowMode) {
        L.filterBtn = QRectF(btnLeft - kFilterGapToBtn - filterW, kFilterTop, filterW, kFilterBottom - kFilterTop);
        searchRight = L.filterBtn.left() - kFilterGapToSearch;
    } else {
        L.filterBtn = QRectF();
        searchRight = btnLeft - kSearchRightGap;
    }

    /* ---- 搜索框 ---- */
    const qreal searchLeft = L.menuBtn.right() + kMenuGapToSearch;
    qreal sbRight = qMax(searchRight, searchLeft + qreal(kSearchMinW));
    if (L.overflowMode) sbRight = qMax(searchLeft, searchRight);
    L.searchBox = QRectF(searchLeft, kSearchTop, sbRight - searchLeft, kSearchBottom - kSearchTop);
    L.modeBtn = QRectF(L.searchBox.left() + kModeBtnInsetL, kModeBtnTop,
                       (kModeBtnInsetR - kModeBtnInsetL), kModeBtnBottom - kModeBtnTop);
    L.historyBtn = QRectF(L.searchBox.right() - kHistoryInsetL, kModeBtnTop,
                          (kHistoryInsetL - kHistoryInsetR), kModeBtnBottom - kModeBtnTop);
    L.clearBtn = QRectF(L.historyBtn.left() - kClearW, kModeBtnTop, kClearW, kModeBtnBottom - kModeBtnTop);
    /* 空框不画清空钮，旧布局把 clearBtn 让到 historyBtn，输入区右缘随之扩到历史按钮前 2px；
       有文字/胶囊才让出 clearBtn.left - 2 的槽（占位符宽度、点选范围、I-beam 区域同源） */
    const qreal editRight = (in.showClear ? L.clearBtn.left() : L.historyBtn.left()) - 2;
    L.editRect = QRectF(L.modeBtn.right() + 4, L.searchBox.top() + kEditInset,
                        editRight - (L.modeBtn.right() + 4),
                        L.searchBox.height() - kEditInset * 2);
    return L;
}

int PreviewWidthMaxDip(qreal winW) {
    /* 现有版 XjsPreviewWidthMaxDip：winW 为扣掉侧栏后的客户宽（ComputeLayout 传 w - listLeft）。 */
    const qreal avail = winW - kPreviewResizerW - kListMinW;
    return qMax(kPreviewMinW, int(avail + 0.5));
}

qreal MeasureText(const QString& text, qreal px, int weight) {
    QFontMetricsF fm(FontOf(px, weight));
    return fm.horizontalAdvance(text);
}

void DrawEllText(QPainter& p, const QString& text, const QRectF& rect,
                 const QFont& font, const QColor& color, int align) {
    p.setFont(font);
    p.setPen(color);
    const qreal avail = rect.width();
    const QString shown = QFontMetricsF(font).elidedText(text, Qt::ElideRight, avail);
    p.drawText(rect, align | Qt::AlignVCenter, shown);
}

QColor SearchBoxBg(const Skin& s, bool focused) {
    QColor bg = s.panel;
    if (focused)
        bg = QColor(int(bg.red() * 0.87), int(bg.green() * 0.87),
                    int(bg.blue() * 0.87), bg.alpha());
    return bg;
}

QRectF SearchCaretRect(const QRectF& editRect, qreal x) {
    return QRectF(x, editRect.center().y() - 8.0, 2.0, 16.0);
}

namespace {

/* QTextLayout 是“单段落”排版器，换行符不会自己变成新行；确认卡正文/说明里有
   手工 \n，必须先按段切开再各自成行，否则 English/多语言卡片会把字段挤成一行。 */
template <typename AfterLayout>
int LayoutWrappedParagraphs(const QString& text, const QFont& font, qreal width,
                            AfterLayout&& after) {
    int lineIndex = 0;
    const QStringList paragraphs = text.split(QLatin1Char('\n'));
    for (const QString& paragraph : paragraphs) {
        const int firstLine = lineIndex;
        if (paragraph.isEmpty()) {
            ++lineIndex;   /* 空段占一行，保留手工空行的间距 */
            continue;
        }
        QTextLayout layout(paragraph, font);
        QTextOption opt;
        opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);   /* CJK 断行，避免标点落行首 */
        layout.setTextOption(opt);
        layout.beginLayout();
        while (true) {
            QTextLine line = layout.createLine();
            if (!line.isValid()) break;
            line.setLineWidth(width);
            ++lineIndex;
        }
        layout.endLayout();
        after(layout, firstLine);
    }
    return qMax(1, lineIndex);
}

} // namespace

int XjsWrapTextLines(const QString& text, const QFont& font, qreal width) {
    if (text.isEmpty() || width <= 0) return 1;
    return LayoutWrappedParagraphs(text, font, width,
                                   [](QTextLayout&, int) {});
}

qreal XjsDrawWrapText(QPainter& p, const QString& text, const QRectF& rect,
                      const QFont& font, const QColor& color, qreal lineH) {
    p.setFont(font);
    p.setPen(color);
    /* 逐行用同一 layout 画：行距按参照 22 / 18.8，drawText 会按 Qt 默认行高叠行 */
    const int lines = LayoutWrappedParagraphs(
        text, font, rect.width(), [&](QTextLayout& layout, int firstLine) {
            for (int n = 0; n < layout.lineCount(); ++n) {
                QTextLine line = layout.lineAt(n);
                line.setPosition(QPointF(rect.left(), rect.top() + (firstLine + n) * lineH));
                line.draw(&p, QPointF(0, 0));
            }
        });
    return lines * lineH;
}

QPixmap XjsBlurBackdrop(const QPixmap& src) {
    if (src.isNull()) return QPixmap();
    QImage img = src.toImage().convertToFormat(QImage::Format_ARGB32);
    const int w = img.width(), h = img.height();
    const int sw = w / 2, sh = h / 2;
    if (sw < 8 || sh < 8) return QPixmap();

    /* 1/2 均值降采样：2×2 块取平均，alpha 固定 255（参照 xjs_backdrop 同配方） */
    QImage small(sw, sh, QImage::Format_ARGB32);
    for (int y = 0; y < sh; ++y) {
        const uchar* r0 = img.constScanLine(y * 2);
        const uchar* r1 = img.constScanLine(y * 2 + 1);
        uchar* o = small.scanLine(y);
        for (int x = 0; x < sw; ++x) {
            int b = 0, g = 0, r = 0;
            for (int j = 0; j < 2; ++j) {
                const uchar* row = j ? r1 : r0;
                for (int i = 0; i < 2; ++i) {
                    const uchar* p = row + (x * 2 + i) * 4;
                    b += p[0]; g += p[1]; r += p[2];
                }
            }
            uchar* q = o + x * 4;
            q[0] = uchar(b >> 2); q[1] = uchar(g >> 2); q[2] = uchar(r >> 2); q[3] = 255;
        }
    }

    /* 单趟盒模糊 r=2（1/2 尺度） */
    std::vector<uchar> tmp(size_t(sw) * size_t(sh) * 4);
    for (int y = 0; y < sh; ++y) {
        const uchar* row = small.constScanLine(y);
        for (int x = 0; x < sw; ++x) {
            for (int c = 0; c < 3; ++c) {
                int sum = 0, n = 0;
                for (int i = x - 2; i <= x + 2; ++i) {
                    if (i < 0 || i >= sw) continue;
                    sum += row[i * 4 + c]; ++n;
                }
                tmp[(size_t(y) * sw + x) * 4 + c] = uchar(sum / n);
            }
        }
    }
    for (int y = 0; y < sh; ++y) {
        uchar* row = small.scanLine(y);
        for (int x = 0; x < sw; ++x) {
            for (int c = 0; c < 3; ++c) {
                int sum = 0, n = 0;
                for (int j = y - 2; j <= y + 2; ++j) {
                    if (j < 0 || j >= sh) continue;
                    sum += tmp[(size_t(j) * sw + x) * 4 + c]; ++n;
                }
                row[x * 4 + c] = uchar(sum / n);
            }
            row[x * 4 + 3] = 255;
        }
    }
    /* 放大回原尺寸用平滑采样（参照平滑线性插值） */
    return QPixmap::fromImage(small.scaled(w, h, Qt::IgnoreAspectRatio,
                                           Qt::SmoothTransformation));
}

void ChromeRenderBackground(QPainter& p, const Layout& L, const Skin& s) {
    const qreal w = L.w, h = L.h;
    /* 硬清屏：无条件用不透明底色刷掉整屏旧内容 */
    p.fillRect(QRectF(0, 0, w, h), s.bg1);

    /* 暗色渐变跨度只有十几个色阶，8 位栅格直出会按整行跳色形成明显横线；
       按设备像素预生成带有序抖动的渐变并缓存，混色打散横线（平均色不变）。 */
    const qreal dpr = qMax<qreal>(1.0, p.device() ? p.device()->devicePixelRatioF() : 1.0);
    const int pw = qMax(1, qRound(w * dpr));
    const int ph = qMax(1, qRound(h * dpr));
    struct BackgroundGradientCache {
        QImage img;
        int w = 0, h = 0;
        qreal dpr = 0;
        QRgb c1 = 0, c2 = 0;
    };
    /* 线程局部 + QImage：避免多线程/退出阶段析构静态 QPixmap 访问已销毁的 QGuiApplication。 */
    thread_local BackgroundGradientCache cache;
    const QRgb c1 = s.bg1.rgba(), c2 = s.bg2.rgba();
    if (cache.w != pw || cache.h != ph || cache.dpr != dpr || cache.c1 != c1 || cache.c2 != c2) {
        QImage img(pw, ph, QImage::Format_RGB32);
        const float r1 = s.bg1.red(), g1 = s.bg1.green(), b1 = s.bg1.blue();
        const float r2 = s.bg2.red(), g2 = s.bg2.green(), b2 = s.bg2.blue();
        for (int y = 0; y < ph; ++y) {
            const float t = ph > 1 ? (float(y) + 0.5f) / float(ph) : 0.f;
            const float rf = r1 + (r2 - r1) * t;
            const float gf = g1 + (g2 - g1) * t;
            const float bf = b1 + (b2 - b1) * t;
            QRgb* line = reinterpret_cast<QRgb*>(img.scanLine(y));
            for (int x = 0; x < pw; ++x) {
                /* 交错梯度噪声：确定性、无周期，只做 ±1 色阶的量化抖动，不产生闪动。 */
                float n = 0.06711056f * float(x) + 0.00583715f * float(y);
                n -= std::floor(n);
                n *= 52.9829189f;
                n -= std::floor(n);
                const int r = qBound(0, int(rf + n), 255);
                const int g = qBound(0, int(gf + n), 255);
                const int b = qBound(0, int(bf + n), 255);
                line[x] = qRgb(r, g, b);
            }
        }
        img.setDevicePixelRatio(dpr);
        cache.img = std::move(img);
        cache.w = pw;
        cache.h = ph;
        cache.dpr = dpr;
        cache.c1 = c1;
        cache.c2 = c2;
    }
    p.drawImage(QPointF(0, 0), cache.img);

    /* 右上角径向辉光：圆心 (0.88w, -80)，椭圆半径 450×170（现有版 CreateRadialGradientBrush） */
    const QPointF c(w * 0.88, -80.0);
    const qreal rx = 450.0, ry = 170.0;
    QRadialGradient rad(c, rx);
    rad.setColorAt(0.0, s.accentSoft);
    QColor none = s.accentSoft;
    none.setAlpha(0);
    rad.setColorAt(1.0, none);
    QBrush brush(rad);
    brush.setTransform(QTransform()
                           .translate(c.x(), c.y())
                           .scale(1.0, ry / rx)
                           .translate(-c.x(), -c.y()));
    p.fillRect(QRectF(w * 0.4, 0, w * 0.6, 180), brush);
}

/* 各模式的空框引导语：键在六份语言包，缺键回落中文原文（旧包兼容）。
   原文与现有版 g_modeHint[5] 同义；不再写死中文，韩/英等界面下提示也跟随语言。 */
static QString ModeHintText(int mode) {
    auto hint = [](const char* key, const char* zh) {
        const QString k = QString::fromUtf8(key);
        const QString t = Tr(k);
        return t == k ? QString::fromUtf8(zh) : t;
    };
    switch (mode) {
    case 1: return hint("搜索框.引导.正则", "输入正则表达式");
    case 2: return hint("搜索框.引导.SQL", "输入 SQL 语句 (SELECT ... FROM alltable WHERE ...)");
    case 3: return hint("搜索框.引导.Lua", "输入 Lua 过滤表达式 (f 为文件信息)");
    case 4: return hint("搜索框.引导.LuaExec", "输入完整 Lua 程序 (可遍历 db 表)，return ID 数组即结果");
    default: return hint("搜索框.引导.通配符", "输入文件名关键词，支持 * 和 ? 通配符");
    }
}

/* 搜索框空框占位引导语：五档语义与现有版 `g_modeHint[]` 一脉相承，但文案已接入
   语言包（`搜索框.引导.*`，缺键回落中文原文）；`搜索对象=文件内容` 且模式有内容维度
   （通配/正则）时换内容口径 —— 那是该切换在菜单外唯一的可见反馈；
   尾部统一接一句 `@` 用法（参照 XjsSearchPlaceholder 第③态：只说用途、不列标签清单）。 */
static QString SearchPlaceholderText(const TitlebarState& st) {
    QString s;
    if (st.contentSearch && (st.mode == 0 || st.mode == 1))
        s = Tr(QStringLiteral("搜索框.提示内容"));
    else
        s = ModeHintText(st.mode);
    s += Tr(QStringLiteral("搜索框.提示用法"));
    return s;
}

void ChromeRenderTitlebar(QPainter& p, const Layout& L, const Skin& s, const TitlebarState& st,
                          const TagStrip* tags) {

    /* 底部分隔线 */
    p.fillRect(QRectF(0, L.titlebar.bottom() - 1, L.w, 1), s.border);

    /* 标题栏下方分类栏底（filterMode=2） */
    if (L.filterBar.height() > 0) {
        p.fillRect(L.filterBar, s.panel);
        p.fillRect(QRectF(0, L.filterBar.bottom() - 1, L.w, 1), s.border);
    }

    /* 应用图标 18×18，x=12 垂直居中。
       Mac 风格下左缘是红黄绿（系统语义占位 x=16..60），再画 18px 图标会与之叠在一起，
       故该风格只留红黄绿、不画应用图标 */
    if (L.ctrlStyle != 2 && !AppIcon().isNull()) {
        const qreal dpr = p.device() ? p.device()->devicePixelRatioF() : 1.0;
        const int px = qRound(kTitleIconSize * dpr);
        QPixmap pm = AppIcon().pixmap(QSize(px, px));
        if (!pm.isNull()) {
            pm.setDevicePixelRatio(dpr);
            p.drawPixmap(QRectF(kTitleIconLeft, (kTitlebar - kTitleIconSize) / 2.0,
                                kTitleIconSize, kTitleIconSize), pm, QRectF(pm.rect()));
        }
    }

    /* ☰ 菜单按钮 */
    {
        const QRectF r = L.menuBtn;
        if (st.hoverMenu || st.menuOpen) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.rowHover);
            p.drawRoundedRect(r, 6, 6);
        }
        const qreal cx = L.menuCompact ? (r.left() + r.right()) / 2.0 : r.left() + 14.0;
        const qreal cy = (r.top() + r.bottom()) / 2.0;
        p.setPen(LinePen(st.menuOpen ? s.accent : s.textDim, 1.4));
        for (int k = -1; k <= 1; ++k)
            p.drawLine(QPointF(cx - 4.5, cy + k * 3.0), QPointF(cx + 4.5, cy + k * 3.0));
        if (!L.menuCompact) {
            DrawEllText(p, Tr(QStringLiteral("菜单.菜单按钮")),
                        QRectF(r.left() + 24, r.top(), r.width() - 24, r.height()),
                        FontOf(kFontMenu, QFont::Normal), st.menuOpen ? s.accent : s.textDim);
        }
    }

    /* 搜索框：聚焦 = 背景在 panel 上加深一档；不画焦点外圈（现有版口径） */
    {
        const QColor sbBg = SearchBoxBg(s, st.searchFocused);
        p.setPen(Qt::NoPen);
        p.setBrush(sbBg);
        p.drawRoundedRect(L.searchBox, kSearchRadius, kSearchRadius);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(s.border, 1.0));
        p.drawRoundedRect(L.searchBox, kSearchRadius, kSearchRadius);

        /* 慢查询进度条：只在状态栏关闭时贴搜索框底缘画（状态栏那句进度已说了同一件事） */
        if (st.searchMark && L.statusbar.height() <= 0) {
            qreal f = st.progressCandidate > 0 && st.progressScanned > 0
                          ? qreal(st.progressScanned) / qreal(st.progressCandidate)
                          : 0.18;
            f = qMin<qreal>(1.0, f);
            const qreal bx = L.searchBox.left() + 9;
            const qreal bw = L.searchBox.width() - 18;
            p.setPen(Qt::NoPen);
            p.setBrush(s.accent);
            p.drawRect(QRectF(bx, L.searchBox.bottom() - 3, bw * f, 2));
        }

        /* 托管标签链：胶囊条先铺底，编辑中的那颗值区由下面的输入框画 */
        if (tags) tags->Render(p, L, s, st.input.text, st.input.chainSel,
                              st.input.caretOn && st.input.caretAllowed);

        /* 模式按钮（放大镜） */
        {
            const QRectF mb = L.modeBtn;
            if (st.modeMenuOpen || st.hoverMode) {
                p.setPen(Qt::NoPen);
                p.setBrush(st.modeMenuOpen ? s.accentSoft : s.rowHover);
                p.drawRoundedRect(mb, 6, 6);
            }
            const QColor bc = st.modeMenuOpen ? s.accent : s.textFaint;
            const QPointF c((mb.left() + mb.right()) / 2.0, (mb.top() + mb.bottom()) / 2.0);
            p.setPen(LinePen(bc, 1.6));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(QPointF(c.x() - 6 * 0.2, c.y() - 6 * 0.2), 6 * 0.8, 6 * 0.8);
            p.drawLine(QPointF(c.x() + 6 * 0.35, c.y() + 6 * 0.35), QPointF(c.x() + 6, c.y() + 6));
        }

        /* 清空 ×（有文字或胶囊才显；现有版 XjsSearchClearVisible 同义） */
        if (!st.input.text.isEmpty() || st.hasTags) {
            const QRectF cb = L.clearBtn;
            const QPointF c((cb.left() + cb.right()) / 2.0, (cb.top() + cb.bottom()) / 2.0);
            p.setPen(LinePen(st.hoverClear ? s.text : s.textFaint, 1.8));
            p.drawLine(QPointF(c.x() - 5, c.y() - 5), QPointF(c.x() + 5, c.y() + 5));
            p.drawLine(QPointF(c.x() + 5, c.y() - 5), QPointF(c.x() - 5, c.y() + 5));
        }
        /* 历史（时钟） */
        {
            const QRectF hb = L.historyBtn;
            const QPointF c((hb.left() + hb.right()) / 2.0, (hb.top() + hb.bottom()) / 2.0);
            const QColor hc = st.hoverHistory ? s.text : s.textFaint;
            p.setPen(LinePen(hc, 1.4));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(c, 6.5, 6.5);
            p.drawLine(QPointF(c.x(), c.y() - 3.6), QPointF(c.x(), c.y()));
            p.drawLine(QPointF(c.x(), c.y()), QPointF(c.x() + 2.8, c.y() + 1.8));
        }
        /* 输入文本 / 选区 / 光标 / IME 组合串 / 占位提示（现有版 XjsLineEdit 同义，无原生 EDIT） */
        {
            const QRectF er = L.editRect;
            const QFont f = FontOf(kFontRow, QFont::Normal);
            const QFontMetricsF fm(f);
            const qreal padL = 2, padR = 2;
            const qreal textL = er.left() + padL;
            const qreal textR = er.right() - padR;
            const qreal cyMid = (er.top() + er.bottom()) / 2.0;

            p.save();
            p.setClipRect(QRectF(er.left(), er.top(), er.width(), er.height()));
            p.setFont(f);

            const bool empty = st.input.text.isEmpty() && st.input.preedit.isEmpty();
            if (empty) {
                /* 占位三态（参照 XjsSearchPlaceholder）：
                   ① 胶囊就地编辑、值还空着 → 只给这一档的人话例子（该档没有 = 什么都不画）；
                      值区一有字就落到 else 分支，提示自然撤掉，不会盖住用户自己打的字；
                   ② 有胶囊但不在编辑 → 短提示「继续输入…」（长文案会被胶囊挤没）；
                   ③ 空框 → 本模式引导语 + 一句 @ 用法（SearchPlaceholderText）。 */
                QString ph;
                if (st.editDim >= 0)
                    ph = TagPlainHint(st.editDim);
                else if (st.hasTags)
                    ph = Tr(QStringLiteral("搜索框.提示继续输入"));
                else
                    ph = SearchPlaceholderText(st);
                if (st.input.focused)
                    p.setPen(QColor(s.textFaint.red(), s.textFaint.green(), s.textFaint.blue(), 150));
                else
                    p.setPen(s.textFaint);
                if (!ph.isEmpty()) {
                    const QRectF tr(textL, er.top(), textR - textL, er.height());
                    const QString shown = p.fontMetrics().elidedText(
                        ph, Qt::ElideRight, qMax(0, int(tr.width())));
                    p.drawText(tr, Qt::AlignLeft | Qt::AlignVCenter, shown);
                }
                /* 空输入也有光标（现有版 XjsLineEdit：光标跟随编辑权，不随“有没有字”开关） */
                if (st.input.caretAllowed && st.input.caretOn) {
                    p.fillRect(SearchCaretRect(er, textL), s.text);
                }
            } else {
                const QString all = st.input.text;
                const int caret = qBound(0, st.input.caret, all.size());
                const qreal caretX = textL + fm.horizontalAdvance(all.left(caret))
                                   + fm.horizontalAdvance(st.input.preedit);
                /* 编辑器横向滚动 = 编辑视口状态（SearchEditGestureState::Scroll，EnsureEditCaretVisible 维护），
                   绘制与点选命中读同一份（参照 XjsLineEdit.scroll 口径，不再绘制派生） */
                const qreal off = qMax<qreal>(0, st.input.editScroll);

                /* 选区底：整块铺到 editRect 上下各缩 2px（现有版 XjsLineEdit 单行分支同式），
                   不用固定行高，否则正常输入区比旧版矮一截、胶囊编辑槽又偏高 */
                if (st.input.selStart >= 0 && st.input.selEnd > st.input.selStart) {
                    const qreal sx1 = textL - off + fm.horizontalAdvance(all.left(st.input.selStart));
                    const qreal sx2 = textL - off + fm.horizontalAdvance(all.left(st.input.selEnd));
                    QColor sel = s.accentSoft;
                    sel.setAlphaF(qMin(1.0f, sel.alphaF() * 1.6f));
                    p.fillRect(QRectF(sx1, er.top() + 2, sx2 - sx1, qMax<qreal>(1, er.height() - 4)), sel);
                }

                const qreal baseY = cyMid + (fm.ascent() - fm.descent()) / 2.0;
                const qreal drawX = textL - off;
                if (!all.isEmpty()) {
                    p.setPen(st.input.error ? s.err : s.text);
                    p.drawText(QPointF(drawX, baseY), all);
                }
                if (!st.input.preedit.isEmpty()) {
                    const qreal px0 = drawX + fm.horizontalAdvance(all.left(caret));
                    const qreal pw = fm.horizontalAdvance(st.input.preedit);
                    p.setPen(st.input.error ? s.err : s.accent);
                    p.drawText(QPointF(px0, baseY), st.input.preedit);
                    p.setPen(QPen(s.accent, 1.0));
                    p.drawLine(QPointF(px0, baseY + fm.descent() + 1), QPointF(px0 + pw, baseY + fm.descent() + 1));
                }
                /* 光标：2×16 竖线（与宿主补画/IME 锚点共用 SearchCaretRect） */
                if (st.input.caretAllowed && st.input.caretOn) {
                    p.fillRect(SearchCaretRect(er, caretX - off),
                               st.input.error ? s.err : s.text);
                }
            }
            p.restore();

            /* 胶囊就地编辑期：输入框本体已搬进那颗胶囊的值区，尾区文字只是暂存 —— 按只读淡色
               画回尾区，否则用户会看见自己打的尾词/路径"凭空消失"（参照现有版 XjsSearchRender
               的 hostedEditStash 回画）。点尾区本身 = 收口这颗并把光标落回尾词，走宿主鼠标分支。 */
            if (tags && tags->editIndex >= 0 && tags->editIndex < tags->items.size() &&
                !tags->stash.isEmpty() && tags->TailRect().width() > 1) {
                const QRectF tr = tags->TailRect();
                const QFont tailFont = FontOf(kFontRow, QFont::Normal);
                const QFontMetricsF tailFm(tailFont);
                p.save();
                p.setClipRect(QRectF(tr.left(), tr.top(), tr.width(), tr.height()));
                p.setFont(tailFont);
                p.setPen(s.textFaint);
                const qreal tailBaseY = tr.center().y() + (tailFm.ascent() - tailFm.descent()) / 2.0;
                p.drawText(QPointF(tr.left() + 2, tailBaseY), tags->stash);
                p.restore();
            }
        }
    }

    /* 筛选下拉 */
    if (L.filterBtn.right() > L.filterBtn.left()) {
        const QRectF fb = L.filterBtn;
        p.setPen(Qt::NoPen);
        p.setBrush(s.panel);
        p.drawRoundedRect(fb, 8, 8);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(st.hoverFilter ? s.borderStrong : s.border, 1.0));
        p.drawRoundedRect(fb, 8, 8);

        const qreal ix = fb.left() + 12.0, iy = (fb.top() + fb.bottom()) / 2.0;
        p.setPen(LinePen(s.textDim, 1.3));
        for (int k = -1; k <= 1; ++k)
            p.drawLine(QPointF(ix - 4, iy + k * 4.0), QPointF(ix + 4, iy + k * 4.0));
        if (!L.filterCompact) {
            const QString filterText = FilterDisplayName(L.filterName);
            DrawEllText(p, filterText,
                        QRectF(fb.left() + 22, fb.top(), fb.width() - 40, fb.height()),
                        FontOf(kFontMenu, QFont::Normal), s.text);
        }
        const qreal cx = fb.right() - 12.0, cy = (fb.top() + fb.bottom()) / 2.0;
        p.setPen(LinePen(s.textDim, 1.3));
        p.drawLine(QPointF(cx - 3, cy - 1.5), QPointF(cx, cy + 1.5));
        p.drawLine(QPointF(cx, cy + 1.5), QPointF(cx + 3, cy - 1.5));
    }

    /* 分类栏按钮（filterMode=2）：左侧 body 只筛选；右侧箭头独立，点箭头才弹后缀菜单。
       超出可视宽时整排横向滚动，底部画横条，不再塌成单一下拉。 */
    const bool filterScroll = L.filterScrollable;
    if (filterScroll) {
        p.save();
        p.setClipRect(QRectF(0, L.filterBar.top(), L.w,
                             L.filterBar.height() - kFilterScrollH - kFilterScrollGapBottom));
    }
    for (const FilterChip& chip : L.filterChips) {
        const bool sel = chip.name == (L.filterName.isEmpty() ? QStringLiteral("全部") : L.filterName);
        const bool hotArrow = chip.hasArrow && st.hoverFilterChipArrow == chip.index;
        const bool hotBody = st.hoverFilterChip == chip.index && !hotArrow;
        const bool hot = hotBody || hotArrow;
        p.setPen(Qt::NoPen);
        p.setBrush(sel ? s.accentSoft : (hot ? s.rowHover : s.panel2));
        p.drawRoundedRect(chip.rect, 7, 7);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(sel ? s.accent : (hotArrow ? s.borderStrong : s.border), sel ? 1.5 : 1.0));
        p.drawRoundedRect(chip.rect, 7, 7);

        const QPixmap icon = FilterChipPixmap(chip.name);
        qreal textLeft = chip.rect.left() + kFilterBarChipPadX;
        if (!icon.isNull()) {
            const QRectF ir(chip.rect.left() + kFilterBarChipPadX,
                            chip.rect.center().y() - kFilterChipIconSize / 2.0,
                            kFilterChipIconSize, kFilterChipIconSize);
            p.drawPixmap(ir, icon, QRectF(icon.rect()));
            textLeft += kFilterChipIconSize + kFilterChipIconGap;
        }
        const qreal textRight = chip.hasArrow ? chip.arrowRect.left() - 4.0
                                              : chip.rect.right() - kFilterBarChipPadX;
        DrawEllText(p, FilterDisplayName(chip.name), QRectF(textLeft, chip.rect.top(),
                                        textRight - textLeft, chip.rect.height()),
                    FontOf(kFontMenu, sel ? QFont::DemiBold : QFont::Normal),
                    sel ? s.accent : s.text, Qt::AlignCenter);
        if (chip.hasArrow) {
            const qreal ax = chip.arrowRect.center().x();
            const qreal ay = chip.arrowRect.center().y();
            p.setPen(LinePen(hotArrow || sel ? s.accent : s.textDim, 1.3));
            p.drawLine(QPointF(ax - 3, ay - 1.5), QPointF(ax, ay + 1.5));
            p.drawLine(QPointF(ax, ay + 1.5), QPointF(ax + 3, ay - 1.5));
        }
    }
    if (filterScroll) {
        p.restore();
        p.setPen(Qt::NoPen);
        p.setBrush(s.driveTrack);
        p.drawRoundedRect(L.filterScrollTrack, 3, 3);
        p.setBrush((st.filterScrollDragging || st.filterScrollHover) ? s.textFaint : s.borderStrong);
        p.drawRoundedRect(L.filterScrollThumb, 4, 4);
    }

    /* 窗口按钮：图标按 12×12 viewBox 逐点还原；Mac 风格画左缘红黄绿。 */
    if (L.ctrlStyle == 2) {
        /* 失焦窗口按 macOS 语义退成中性灰：三圆同色、不显符号。
           指针一旦落进整簇（窗口是不是 key 都一样）立刻恢复彩色并显符号 —— Sonoma 实测：
           失焦窗悬停的三枚与激活态完全一致，指针移开又退回灰点。
           灰值由标题栏底色反推 —— 深色主题偏亮一档、浅色主题偏暗一档，两个主题都不刺眼 */
        QColor idleFill;
        if (!st.active) {
            const int lum = (s.panel.red() * 299 + s.panel.green() * 587 + s.panel.blue() * 114) / 1000;
            idleFill = (lum < 128) ? QColor(255, 255, 255, 46) : QColor(0, 0, 0, 40);
        }
        for (int b : {WBTN_CLOSE, WBTN_MIN, WBTN_MAX}) {
            const QRectF r = L.btnRects[b];
            if (r.width() < 1) continue;
            /* macOS：指针落在整簇内三枚一起显符号（不是只显悬停的那一枚），
               点击命中仍按各自圆点；按住压暗只在窗口为 key 时成立（失焦首击先激活窗口） */
            const bool pressed = st.active && st.pressedWndBtn == b;
            const bool hov = st.hoverWndBtn == b || st.hoverWndCluster || pressed;
            const QColor base = (b == WBTN_CLOSE) ? QColor(255, 95, 87)
                              : (b == WBTN_MIN)   ? QColor(254, 188, 46)
                                                  : QColor(40, 200, 64);
            QColor fill = (st.active || hov) ? base : idleFill;
            if (pressed) fill = fill.darker(118);
            p.setPen(Qt::NoPen);
            p.setBrush(fill);
            p.drawEllipse(r.center(), r.width() / 2.0, r.height() / 2.0);
            if (hov) {
                const qreal cx = r.center().x(), cy = r.center().y();
                /* 符号按 macOS 的 1px 实心描边画：关掉抗锯齿，让 ×/−/箭头落成像素台阶，
                   墨色取原生取样的填充暗调（红 #A10707 / 黄 #B3710C / 绿 #006200），
                   而不是半透明黑压出来的灰边 —— 放大对照时原生就是这种"细而脆"的笔画 */
                p.save();
                p.setRenderHint(QPainter::Antialiasing, false);
                p.setBrush(Qt::NoBrush);
                if (b == WBTN_CLOSE) {
                    p.setPen(QPen(QColor(161, 7, 7), 1.0));
                    p.drawLine(QPointF(cx - 2.5, cy - 2.5), QPointF(cx + 2.5, cy + 2.5));
                    p.drawLine(QPointF(cx + 2.5, cy - 2.5), QPointF(cx - 2.5, cy + 2.5));
                } else if (b == WBTN_MIN) {
                    p.setPen(QPen(QColor(179, 113, 12), 1.5));
                    p.drawLine(QPointF(cx - 3, cy), QPointF(cx + 3, cy));
                } else {
                    p.setPen(Qt::NoPen);
                    QPainterPath a, c;
                    a.moveTo(cx - 0.3, cy - 4.0);
                    a.lineTo(cx - 4.0, cy - 4.0);
                    a.lineTo(cx - 4.0, cy - 0.3);
                    a.closeSubpath();
                    c.moveTo(cx + 0.3, cy + 4.0);
                    c.lineTo(cx + 4.0, cy + 4.0);
                    c.lineTo(cx + 4.0, cy + 0.3);
                    c.closeSubpath();
                    p.fillPath(a, QColor(0, 98, 0));
                    p.fillPath(c, QColor(0, 98, 0));
                }
                p.restore();
            }
        }
    }
    for (int b = WBTN_PIN; b <= WBTN_CLOSE; ++b) {
        if (L.ctrlStyle == 2 && b != WBTN_PIN) continue;   /* 左缘已画红黄绿 */
        const QRectF r = L.btnRects[b];
        if (r.width() < 1) continue;
        const bool hov = (st.hoverWndBtn == b);
        p.setPen(Qt::NoPen);
        if (hov) {
            p.setBrush(b == WBTN_CLOSE ? QColor(kDangerRgb) : s.rowHover);
            p.drawRoundedRect(r, kWinBtnRadius, kWinBtnRadius);
        }
        const bool pinActive = (b == WBTN_PIN && st.topmost);
        const QColor bc = (b == WBTN_CLOSE && hov) ? QColor(Qt::white)
                          : pinActive ? s.accent
                          : s.textDim;
        const qreal cx = (r.left() + r.right()) / 2.0, cy = (r.top() + r.bottom()) / 2.0;
        auto PX = [&](qreal v) { return cx + (v - 6.0); };
        auto PY = [&](qreal v) { return cy + (v - 6.0); };
        p.setPen(LinePen(bc, 1.5));
        p.setBrush(Qt::NoBrush);
        auto Line = [&](qreal x1, qreal y1, qreal x2, qreal y2) {
            p.drawLine(QPointF(PX(x1), PY(y1)), QPointF(PX(x2), PY(y2)));
        };
        if (b == WBTN_MIN) {
            Line(2.5, 6.0, 9.5, 6.0);
        } else if (b == WBTN_MAX) {
            if (st.maximized) {
                p.drawRoundedRect(QRectF(PX(2.5), PY(4.0), PX(8.0) - PX(2.5), PY(9.5) - PY(4.0)), 1, 1);
                Line(4.5, 4.0, 4.5, 2.5);
                Line(4.5, 2.5, 10.0, 2.5);
                Line(10.0, 2.5, 10.0, 8.0);
                Line(10.0, 8.0, 8.0, 8.0);
            } else {
                p.drawRoundedRect(QRectF(PX(2.5), PY(2.5), PX(9.5) - PX(2.5), PY(9.5) - PY(2.5)), 1, 1);
            }
        } else if (b == WBTN_CLOSE) {
            Line(3.0, 3.0, 9.0, 9.0);
            Line(9.0, 3.0, 3.0, 9.0);
        } else if (b == WBTN_PIN) {
            p.save();
            if (pinActive) {
                p.translate(cx, cy);
                p.rotate(45);
                p.translate(-cx, -cy);
            }
            Line(6.0, 10.5, 6.0, 5.0);
            Line(3.2, 1.5, 8.8, 1.5);
            Line(8.8, 1.5, 8.3, 4.2);
            Line(8.3, 4.2, 10.2, 6.0);
            Line(10.2, 6.0, 10.2, 7.2);
            Line(10.2, 7.2, 1.8, 7.2);
            Line(1.8, 7.2, 1.8, 6.0);
            Line(1.8, 6.0, 3.7, 4.2);
            Line(3.7, 4.2, 3.2, 1.5);
            p.restore();
        }
    }

    /* `...` 溢出按钮 */
    if (L.overflowMode) {
        const QRectF r = L.overflowBtn;
        if (st.hoverOverflow) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.rowHover);
            p.drawRoundedRect(r, kWinBtnRadius, kWinBtnRadius);
        }
        const qreal cx = (r.left() + r.right()) / 2.0, cy = (r.top() + r.bottom()) / 2.0;
        p.setPen(Qt::NoPen);
        p.setBrush(s.textDim);
        for (int k = -1; k <= 1; ++k) p.drawEllipse(QPointF(cx + k * 6.0, cy), 1.6, 1.6);
    }
}

/* ==================== 插件侧栏 ==================== */
/* 侧栏内容流几何唯一入口：滚动偏移 → 可见行/标题命中表 + 带头 ✕ + 右缘 thumb。
   渲染（SidebarRender）与滚轮后的悬停重算（SidebarSyncHits）共用这一份，两处不各算一套 y。 */
static void SidebarFlowGeometry(const Layout& L, const QVector<PluginSidebarGroup>& groups,
                                qreal sideScroll, QRectF* close, QVector<SidebarHit>* hits,
                                QVector<SidebarHeadHit>* heads, qreal* maxScroll,
                                QRectF* thumbTrack, QRectF* thumb) {
    constexpr qreal kClose = 20;
    const QRectF side = L.side;
    if (close) *close = QRectF();
    if (hits) hits->clear();
    if (heads) heads->clear();
    if (maxScroll) *maxScroll = 0;
    if (thumbTrack) *thumbTrack = QRectF();
    if (thumb) *thumb = QRectF();
    if (side.width() <= 1) return;

    const qreal bandW = side.width() - kSidePadL - kSidePadR;
    const qreal bandRight = side.left() + kSidePadL + bandW;
    /* 带头右端 ✕（关掉整条侧栏）：✕ 字形（钮内左右各缩 6px）右缘距高亮带右缘 kHeadPadX（8px），
       与左侧 ▾ 的留白对称；20px 命中框仍完整落在侧栏内。 */
    if (close) {
        *close = QRectF(bandRight - kHeadPadX - 14,
                        side.top() + (kSideBandH - kClose) / 2, kClose, kClose);
    }
    if (groups.isEmpty()) return;

    const qreal top = side.top() + kSideBandH;   /* 项的裁剪顶 = 带头下缘 */
    const qreal pin = side.top() + kSidePinPad;  /* 标题吸顶槽位 = 内容流起点 */
    /* 内容高/可滚量/thumb 与命中表同源；滚轮/拖 thumb 的钳制另在窗口类里做。 */
    qreal contentH = kSidePinPad;
    for (const PluginSidebarGroup& grp : groups) {
        if (!grp.title.isEmpty()) contentH += kSideHeadH;
        if (!grp.folded) contentH += grp.items.size() * (kSideItemH + kSideItemGap);
    }
    contentH += 2;
    const qreal maxS = qMax<qreal>(0, contentH - side.height());
    if (maxScroll) *maxScroll = maxS;
    if (maxS > 0.5) {
        /* 滚动条最高只能顶到标题带下缘（top）：不进入 ✕ 所在行，也不压在标题带上；
           拖动换算共用这条轨道 */
        const QRectF track(side.right() - 6, top, 4, qMax<qreal>(0, side.bottom() - top));
        const qreal trackH = track.height();
        const qreal th = qMax<qreal>(24, trackH * trackH / contentH);
        const qreal ty = track.top() +
                         (qBound<qreal>(0, sideScroll, maxS) / maxS) * qMax<qreal>(0, trackH - th);
        if (thumbTrack) *thumbTrack = track;
        if (thumb) *thumb = QRectF(side.right() - 6, ty, 4, th);
    }

    /* 内容流：项只登记视口内的；标题行按吸顶后的位置登记（下一组会把上一组顶开）。 */
    qreal y = pin - qBound<qreal>(0, sideScroll, maxS);
    for (int g = 0; g < groups.size(); ++g) {
        const PluginSidebarGroup& grp = groups[g];
        const qreal blockTop = y;
        const qreal blockH = (grp.title.isEmpty() ? 0 : kSideHeadH) +
                             (grp.folded ? 0 : grp.items.size() * (kSideItemH + kSideItemGap));
        if (!grp.title.isEmpty()) {
            const qreal hy = qMax(blockTop, pin);
            if (blockTop + blockH > pin && hy < side.bottom() && heads)
                heads->push_back({QRectF(side.left() + kSidePadL, hy, bandW, kSideHeadH), g});
            y += kSideHeadH;
        } else if (y < top) {
            y = top;   /* 无标题组没有吸顶槽位，项从带头下缘起排 */
        }
        if (grp.folded) continue;
        for (int i = 0; i < grp.items.size(); ++i) {
            const QRectF r(side.left() + kSidePadL, y, bandW, kSideItemH);
            y += kSideItemH + kSideItemGap;
            if (r.bottom() < top || r.top() > side.bottom()) continue;   /* 视口外不画也不记行 */
            if (hits) hits->push_back({r, g, i});
        }
    }
}

void SidebarSyncHits(Layout& L, const QVector<PluginSidebarGroup>& groups, qreal sideScroll) {
    SidebarFlowGeometry(L, groups, sideScroll, &L.sideClose, &L.sideHits, &L.sideHeads,
                        &L.sideMaxScroll, &L.sideThumbTrack, &L.sideThumb);
}

void SidebarRender(QPainter& p, Layout& L, const Skin& s,
                   const QVector<PluginSidebarGroup>& groups, qreal sideScroll,
                   bool dropArmed, int dropGroup, int dropItem,
                   int hoverGroup, int hoverItem, int hoverHead,
                   bool hoverClose, bool hoverCta, bool hoverThumb) {
    const QRectF side = L.side;
    L.sideCta = QRectF();
    SidebarSyncHits(L, groups, sideScroll);   /* 命中表/✕/thumb 由同一份几何回写 */
    if (side.width() <= 1) return;

    p.fillRect(side, s.panel);
    p.fillRect(QRectF(side.right() - 1, side.top(), 1, side.height()), s.border);

    const QRectF close = L.sideClose;
    const QColor closeColor = hoverClose ? s.textDim : s.textFaint;
    p.setPen(QPen(closeColor, 1.3));
    p.drawLine(QPointF(close.left() + 6, close.top() + 6), QPointF(close.right() - 6, close.bottom() - 6));
    p.drawLine(QPointF(close.left() + 6, close.bottom() - 6), QPointF(close.right() - 6, close.top() + 6));

    const qreal top = side.top() + kSideBandH;   /* 项的裁剪顶 = 带头下缘 */
    const qreal pin = side.top() + kSidePinPad;  /* 标题吸顶槽位 = 内容流起点 */

    if (groups.isEmpty()) {
        /* 空态：一条提醒 + 去插件商城的按钮 */
        const QFont fTitle = App::Get().UiFont(12, QFont::Normal);
        const QFont fSub = App::Get().UiFont(11, QFont::Normal);
        const QFont fBtn = App::Get().UiFont(12, QFont::Normal);
        const QString tip = Tr(QStringLiteral("侧栏.空态标题"));
        const QString sub = Tr(QStringLiteral("侧栏.空态说明"));
        const QString cta = Tr(QStringLiteral("侧栏.空态按钮"));
        constexpr qreal lineH = 20, gapSub = 4, gapBtn = 12, btnH = 26;
        const qreal blockH = lineH * 2 + gapSub + gapBtn + btnH;
        qreal y = top + qMax<qreal>((side.height() - kSideBandH - blockH) / 2, 6);
        if (y + blockH > side.bottom() - 6) y = qMax<qreal>(top + 6, side.bottom() - 6 - blockH);

        const QRectF r1(side.left() + 10, y, side.width() - 20, lineH);
        DrawEllText(p, tip, r1, fTitle, s.textDim, Qt::AlignHCenter);
        const QRectF r2(side.left() + 10, y + lineH + gapSub, side.width() - 20, lineH);
        DrawEllText(p, sub, r2, fSub, s.textFaint, Qt::AlignHCenter);

        const qreal bw = qMin(MeasureText(cta, 12) + 24, side.width() - 20);
        const QRectF b(side.left() + (side.width() - bw) / 2, y + blockH - btnH, bw, btnH);
        L.sideCta = b;
        p.setPen(QPen(hoverCta ? s.borderStrong : s.border, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(b, 7, 7);
        DrawEllText(p, cta, b, fBtn, hoverCta ? s.text : s.textDim, Qt::AlignHCenter);
        return;
    }

    const QFont fHead = App::Get().UiFont(12, QFont::DemiBold);
    const QFont fMark = App::Get().UiFont(18, QFont::DemiBold);
    const QFont fItem = App::Get().UiFont(12, QFont::Normal);
    const QFont fBadge = App::Get().UiFont(11, QFont::Normal);

    /* 第一遍：项裁在带头下缘以下；滚出的行从吸顶标题底下穿过去。 */
    p.save();
    p.setClipRect(QRectF(side.left(), top, side.width(), side.bottom() - top));
    for (const SidebarHit& hit : L.sideHits) {
        const int g = hit.group;
        const int i = hit.item;
        if (g < 0 || g >= groups.size() || i < 0 || i >= groups[g].items.size()) continue;
        const PluginSidebarGroup& grp = groups[g];
        const PluginSidebarItem& it = grp.items[i];
        const QRectF& r = hit.rect;
            if (it.selected) {
                p.setPen(Qt::NoPen);
                p.setBrush(s.accentSoft);
                p.drawRoundedRect(r, 6, 6);
            } else if (hoverGroup == g && hoverItem == i) {
                p.setPen(Qt::NoPen);
                p.setBrush(s.rowHover);
                p.drawRoundedRect(r, 6, 6);
            }
            /* 拖入反馈（参照 XjsSideRender）：可收组整片压淡 accent，指针压住的项再深一档。
               只换底色，不描边；组身份用 (g,i) 而不是行表槽位。 */
            if (dropArmed && grp.acceptsDrop) {
                QColor tint = s.accent;
                tint.setAlphaF((dropGroup == g && dropItem == i) ? 0.26f : 0.10f);
                p.setPen(Qt::NoPen);
                p.setBrush(tint);
                p.drawRoundedRect(r, 6, 6);
            }
            qreal tx = r.left() + 8;
            if (!it.iconFile.isEmpty() || !it.iconPath.isEmpty() || !it.icon.isEmpty() ||
                !it.category.isEmpty()) {
                QPixmap pix;
                /* 图标分类优先：用户在 设置-分类与别名 里给这个分类选的图标。
                   未选/找不到才顺延到插件自备图片、真实路径图标、字形。 */
                if (!it.category.isEmpty())
                    pix = CategoryIconPixmap(CategoryIconKeyForName(it.category));
                if (pix.isNull() && (!it.iconFile.isEmpty() || !it.iconPath.isEmpty())) {
                    const QString cacheKey = it.iconFile.isEmpty()
                        ? QStringLiteral("xjs/side/shell/") + it.iconPath
                        : QStringLiteral("xjs/side/file/") + it.iconFile;
                    if (!QPixmapCache::find(cacheKey, &pix)) {
                        if (!it.iconFile.isEmpty()) pix.load(it.iconFile);
                        if (pix.isNull() && !it.iconPath.isEmpty()) {
                            const QFileInfo fi(it.iconPath);
                            if (fi.exists()) pix = QFileIconProvider().icon(fi).pixmap(16, 16);
                        }
                        if (!pix.isNull()) QPixmapCache::insert(cacheKey, pix);
                    }
                }
                if (!pix.isNull()) {
                    const qreal isz = 16;
                    qreal bw = isz, bh = isz;
                    if (pix.width() > 0 && pix.height() > 0) {
                        const qreal ar = qreal(pix.width()) / qreal(pix.height());
                        if (ar >= 1) bh = isz / ar; else bw = isz * ar;
                    }
                    p.drawPixmap(QRectF(tx + (20 - bw) / 2, r.center().y() - bh / 2, bw, bh),
                                 pix, QRectF(pix.rect()));
                    tx += 22;
                } else if (!it.icon.isEmpty()) {
                    QColor icol(it.iconColor);
                    DrawEllText(p, it.icon, QRectF(tx, r.top(), 20, r.height()),
                                fItem, icol.isValid() ? icol : s.textFaint,
                                Qt::AlignLeft | Qt::AlignVCenter);
                    tx += 22;
                } else if (it.category.isEmpty()) {
                    tx += 22;   /* 非分类项沿用旧行为：路径图标失败也保留图标槽 */
                }
            }
            qreal rightW = 8;
            if (it.capacity >= 0) {
                rightW = 12 + 44 + 8;
            } else if (!it.badge.isEmpty()) {
                rightW = qMin<qreal>(MeasureText(it.badge, 11) + 2, 70) + 8 + 8;
            }
            DrawEllText(p, it.title,
                        QRectF(tx, r.top(), r.right() - tx - rightW, r.height()),
                        fItem, it.selected ? s.accent : s.text,
                        Qt::AlignLeft | Qt::AlignVCenter);
            if (it.capacity >= 0) {
                const qreal bw = 44, bh = 4;
                const qreal bx = r.right() - 12 - bw, by = r.center().y() - bh / 2;
                p.setPen(Qt::NoPen);
                p.setBrush(s.border);
                p.drawRoundedRect(QRectF(bx, by, bw, bh), bh / 2, bh / 2);
                QColor bc(it.capacityColor);
                if (!bc.isValid()) bc = s.accent;
                const qreal fw = bw * qBound(0, it.capacity, 100) / 100.0;
                if (fw >= 2) {
                    p.setBrush(bc);
                    p.drawRoundedRect(QRectF(bx, by, fw, bh), bh / 2, bh / 2);
                }
            } else if (!it.badge.isEmpty()) {
                const qreal bw = qMin<qreal>(MeasureText(it.badge, 11) + 2, 70);
                DrawEllText(p, it.badge,
                            QRectF(r.right() - 8 - bw, r.top(), bw, r.height()),
                            fBadge, s.textFaint, Qt::AlignRight | Qt::AlignVCenter);
            }
    }
    p.restore();

    /* 第二遍：标题行画在项之上；后画的盖住前画的 = 吸顶标题被下一组顶开。 */
    p.save();
    p.setClipRect(QRectF(side.left(), pin, side.width(), side.bottom() - pin));
    for (const SidebarHeadHit& h : L.sideHeads) {
        const PluginSidebarGroup& grp = groups[h.group];
        const bool headHot = (hoverHead == h.group);
        p.fillRect(h.rect, s.panel);
        if (headHot) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.rowHover);
            p.drawRoundedRect(QRectF(h.rect.left(), h.rect.top() + 1,
                                     h.rect.width(), h.rect.height() - 2), 6, 6);
        }
        /* 拖入反馈：可收组标题整条淡压；指针压住标题再深一档（落在整组，不是某一项）。 */
        if (dropArmed && grp.acceptsDrop) {
            QColor tint = s.accent;
            tint.setAlphaF((dropGroup == h.group && dropItem < 0) ? 0.26f : 0.10f);
            p.setPen(Qt::NoPen);
            p.setBrush(tint);
            p.drawRoundedRect(QRectF(h.rect.left(), h.rect.top() + 1,
                                     h.rect.width(), h.rect.height() - 2), 6, 6);
        }
        const QString mark = grp.folded ? QStringLiteral("▸") : QStringLiteral("▾");
        /* 折叠箭头字形左缘距高亮带左缘≈kHeadPadX（8px），与右侧 ✕ 的留白对称 */
        DrawEllText(p, mark, QRectF(h.rect.left() + kHeadPadX - 5, h.rect.top(), 18, h.rect.height()),
                    fMark, headHot ? s.text : s.textDim, Qt::AlignHCenter);
        qreal tr = h.rect.right() - kHeadPadX;
        if (h.rect.top() <= pin + 0.5) tr = qMin(tr, close.left() - 4);
        const qreal titleX = h.rect.left() + kHeadPadX + 12;   /* 箭头字形后留约 6px，与旧版间距一致 */
        DrawEllText(p, grp.title,
                    QRectF(titleX, h.rect.top(), tr - titleX, h.rect.height()),
                    fHead, headHot ? s.textDim : s.textFaint, Qt::AlignLeft | Qt::AlignVCenter);
        /* “可拖入”跟着标题走（与参照同口径）：放不下就不画，不挤标题主区；
           拖拽已武装时变 accent，告诉用户这一组现在就能收。 */
        if (grp.acceptsDrop) {
            const QString hint = Tr(QStringLiteral("侧栏.可拖入"));
            const qreal sx = titleX + MeasureText(grp.title, 12, QFont::DemiBold) + 6;
            const qreal hw = MeasureText(hint, 11);
            if (sx + hw <= tr)
                DrawEllText(p, hint, QRectF(sx, h.rect.top(), tr - sx, h.rect.height()),
                            fBadge, dropArmed ? s.accent : s.textFaint,
                            Qt::AlignLeft | Qt::AlignVCenter);
        }
    }
    p.restore();

    if (L.sideThumb.width() > 1) {
        p.setPen(Qt::NoPen);
        p.setBrush(hoverThumb ? s.textFaint : s.borderStrong);
        p.drawRoundedRect(L.sideThumb, 2, 2);
    }
    /* 带头 ✕ 最后画：吸顶标题的整行底会盖住带头，✕ 必须留在最上层（命中仍先撞 ✕）。 */
    p.setPen(QPen(closeColor, 1.3));
    p.drawLine(QPointF(close.left() + 6, close.top() + 6), QPointF(close.right() - 6, close.bottom() - 6));
    p.drawLine(QPointF(close.left() + 6, close.bottom() - 6), QPointF(close.right() - 6, close.top() + 6));
}

static qreal SidebarBlockH(const PluginSidebarGroup& grp) {
    qreal h = grp.title.isEmpty() ? 0 : kSideHeadH;
    if (!grp.folded) h += grp.items.size() * (kSideItemH + kSideItemGap);
    return h;
}

int SidebarGroupDropIndex(const Layout& L, const QVector<PluginSidebarGroup>& groups,
                          qreal sideScroll, const QPointF& pt, const QString& dragKey) {
    const int n = groups.size();
    if (L.side.width() <= 1 || n <= 0) return -1;
    int from = -1;
    for (int i = 0; i < n; ++i)
        if (groups[i].prefKey == dragKey) { from = i; break; }
    if (from < 0) return -1;

    /* 与参照 XjsSideDropGroupIndex 同算法：内容流坐标里数“组块中点落在指针上方”
       的非拖动组；结果 0..N-1（最上 / 最下），组间与末尾都自然覆盖。 */
    const qreal contentY = pt.y() - (L.side.top() + kSidePinPad) + sideScroll;
    qreal y = 0;
    int idx = 0;
    for (int g = 0; g < n; ++g) {
        if (g == from) continue;
        const qreal h = SidebarBlockH(groups[g]);
        if (contentY < y + h / 2) break;
        y += h;
        ++idx;
    }
    return qBound(0, idx, n - 1);
}

static qreal SidebarDropLineY(const Layout& L, const QVector<PluginSidebarGroup>& groups,
                              qreal sideScroll, int from, int dropIndex) {
    qreal y = L.side.top() + kSidePinPad - sideScroll;
    int shown = 0;
    for (int g = 0; g < groups.size() && shown < dropIndex; ++g) {
        if (g == from) continue;
        y += SidebarBlockH(groups[g]);
        ++shown;
    }
    return y;
}

void SidebarGroupDragRender(QPainter& p, const Layout& L, const Skin& s,
                            const QVector<PluginSidebarGroup>& groups,
                            const QString& dragKey, int dropIndex, qreal sideScroll,
                            const QPointF& pt) {
    const QRectF side = L.side;
    if (side.width() <= 1 || dragKey.isEmpty()) return;
    int dragIdx = -1;
    for (int i = 0; i < groups.size(); ++i)
        if (groups[i].prefKey == dragKey) { dragIdx = i; break; }
    if (dragIdx < 0) return;

    if (dropIndex >= 0 && dropIndex < groups.size()) {
        const qreal iy = qBound(side.top() + 2,
                                SidebarDropLineY(L, groups, sideScroll, dragIdx, dropIndex),
                                side.bottom() - 2);
        QColor ac = s.accent;
        ac.setAlphaF(0.85f);
        p.setPen(Qt::NoPen);
        p.fillRect(QRectF(side.left() + kSidePadL, iy - 1, side.width() - kSidePadL - kSidePadR, 2), ac);
    }

    const PluginSidebarGroup& grp = groups[dragIdx];
    if (grp.title.isEmpty()) return;
    constexpr qreal kGhostH = 24;
    const qreal gh = kGhostH;
    const qreal gx = side.left() + kSidePadL;
    const qreal gw = side.width() - kSidePadL - kSidePadR;
    const qreal gy = qBound(side.top() + 2, pt.y() - gh / 2,
                           qMax(side.top() + 2, side.bottom() - gh - 2));
    const QRectF gr(gx, gy, gw, gh);

    QColor base = s.panel;
    base.setAlphaF(0.94f);
    QColor ac = s.accent;
    ac.setAlphaF(0.9f);
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(ac, 1.2));
    p.setBrush(base);
    p.drawRoundedRect(gr, 6, 6);
    const QFont fHead = App::Get().UiFont(12, QFont::DemiBold);
    const QString mark = grp.folded ? QStringLiteral("▸") : QStringLiteral("▾");
    DrawEllText(p, mark, QRectF(gr.left() + 2, gr.top(), 16, gr.height()),
                fHead, s.textDim, Qt::AlignLeft | Qt::AlignVCenter);
    DrawEllText(p, grp.title, QRectF(gr.left() + 18, gr.top(), gr.width() - 24, gr.height()),
                fHead, s.text, Qt::AlignLeft | Qt::AlignVCenter);
    p.restore();
}

void DrawAskLabel(QPainter& p, const QString& text, const QRectF& rect,
                  const QFont& font, const QColor& color, int align) {
    p.setFont(font);
    p.setPen(color);
    const QFontMetricsF fm(font);
    QString shown = text;
    if (fm.horizontalAdvance(shown) > rect.width())
        shown = fm.elidedText(shown, Qt::ElideRight, int(rect.width()));
    p.drawText(rect, align | Qt::AlignVCenter, shown);
}

} // namespace xjs

