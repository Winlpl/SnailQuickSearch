#include <memory>
#include "xjs_menu.h"

#include <QAction>
#include <QApplication>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QScreen>
#include <QTimer>
#include <QWheelEvent>
#include <QtMath>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "xjs_app.h"
#include "xjs_chrome.h"
#include "xjs_dims.h"
#include "xjs_i18n.h"
#include "xjs_layout.h"
#include "xjs_skin.h"

namespace xjs {
namespace {

/* 活动弹层只记"最新打开且未收起"的一只；ProbeJson 只读快照，不延长生命周期。 */
XjsMenu* g_activeMenu = nullptr;

using namespace dims;

qreal RowH(const MenuItem& it) { return it.sep ? kMenuSepH : kMenuRowH; }

bool RowHasIcon(const MenuItem& it) {
    return it.icon != MenuIcon::None || !it.iconPix.isNull();
}

bool PanelHasIcon(const QVector<MenuItem>& v) {
    for (const auto& it : v)
        if (!it.sep && !it.header && RowHasIcon(it)) return true;
    return false;
}

qreal RowIndent(const MenuItem& it, bool panelHasIcon) {
    return (RowHasIcon(it) || panelHasIcon) ? kMenuIndentIcon : kMenuIndentCheck;
}

/* 有图标的行左槽被图标占用，勾选标记改放右侧尾槽；无图标行仍走左槽 */
bool CheckAtTail(const MenuItem& it) {
    return it.checked && RowHasIcon(it);
}

qreal RowTail(const MenuItem& it) {
    /* 尾部让位同参照 XjsPopupRowTail：✎✕ 双按钮 62 / 仅 ✕ 34 / 子菜单 ▸ 22 / 无尾部 10 */
    qreal tail = it.editBtn ? 62 : it.delBtn ? 34
               : it.children.isEmpty() ? kMenuTailPlain : kMenuTailArrow;
    if (CheckAtTail(it)) tail += kMenuCheckTail;
    return tail;
}

/* 参照 XjsPopupChecked：菜单打开时键盘游标起点 = 当前 ✓ 项（无 ✓ 时 -1，首次 ↑↓ 从面板头/尾进） */
int FirstCheckedRow(const QVector<MenuItem>& items) {
    for (int i = 0; i < items.size(); ++i)
        if (items[i].checked) return i;
    return -1;
}

/* 自定义模式行尾部按钮几何（渲染/命中共用；参照 XjsPopupTailGeom）：
   常态 ✎ 中心 -44 槽 / ✕ 中心 -17 槽；确认态 ✕ 原地变宽成"确定删除"药丸，✎ 左移让位。 */
void TailGeom(qreal w, bool confirm, qreal* editCx, qreal* delCx, QRectF* pill) {
    const qreal pad = kMenuPad;
    *editCx = w - pad - 44;
    *delCx = w - pad - 17;
    *pill = QRectF();
    if (confirm) {
        *editCx = w - pad - 96;
        *pill = QRectF(w - pad - 84, 0, 80, 0);
    }
}

/* 行内容按实测定面板宽（现有版 XjsPopupItemsWidth 同义） */
qreal ItemsWidth(const QVector<MenuItem>& items, bool hasIcon) {
    const QFont ft = App::Get().UiFont(kFontMenu, QFont::Normal);
    const QFont fk = App::Get().UiFont(kFontTiny, QFont::Normal);
    const QFontMetricsF mt(ft), mk(fk);
    qreal tw = 0;
    for (const auto& it : items) {
        if (it.title.isEmpty()) continue;
        qreal need = kMenuPad * 2 + RowIndent(it, hasIcon) + mt.horizontalAdvance(it.title) + RowTail(it);
        if (!it.sub.isEmpty() && it.children.isEmpty())
            need += qMin(mk.horizontalAdvance(it.sub), qreal(kMenuSubMaxW)) + 12;
        tw = qMax(tw, need);
    }
    return tw;
}

/* 行内省略（文本级截断后补 "…"，与现有版 XjsPopupSubFit 同义） */
QString FitText(const QFontMetricsF& fm, const QString& s, qreal maxW) {
    if (s.isEmpty() || fm.horizontalAdvance(s) <= maxW) return s;
    QString t = s;
    while (!t.isEmpty()) {
        const QString probe = t + QStringLiteral("…");
        if (fm.horizontalAdvance(probe) <= maxW) return probe;
        t.chop(1);
    }
    return QStringLiteral("…");
}

/* 16px 线性图标（形状照现有版 XjsMenuIconDraw 的语义，圆头描边） */
void DrawIcon(QPainter& p, MenuIcon kind, qreal cx, qreal cy, const QColor& col) {
    if (kind == MenuIcon::None) return;
    p.save();
    p.setPen(QPen(col, 1.2));
    p.setBrush(Qt::NoBrush);
    const qreal r = 6.0;
    auto line = [&](qreal x1, qreal y1, qreal x2, qreal y2) {
        p.drawLine(QPointF(cx + x1, cy + y1), QPointF(cx + x2, cy + y2));
    };
    switch (kind) {
    case MenuIcon::Open:      /* 方框 + 右上出箭头 */
        p.drawRoundedRect(QRectF(cx - r, cy - r + 1, 9, 9), 1.5, 1.5);
        line(1, -1, r, -r - 1);
        line(r - 3.5, -r - 1, r, -r - 1);
        line(r, -r - 1, r, -r + 2.5);
        break;
    case MenuIcon::Folder:
        p.drawLine(QPointF(cx - r, cy - 3), QPointF(cx - 1.5, cy - 3));
        p.drawLine(QPointF(cx - 1.5, cy - 3), QPointF(cx + 0.5, cy - 5));
        p.drawLine(QPointF(cx + 0.5, cy - 5), QPointF(cx + r, cy - 5));
        p.drawRoundedRect(QRectF(cx - r, cy - 3, r * 2, 8.5), 1.5, 1.5);
        break;
    case MenuIcon::Search:
        p.drawEllipse(QPointF(cx - 1.2, cy - 1.2), 4.2, 4.2);
        line(2.2, 2.2, r, r);
        break;
    case MenuIcon::Rename: {  /* 铅笔轮廓（源样式 edit-2） */
        QPolygonF poly;
        poly << QPointF(cx + 2.5, cy - r) << QPointF(cx + r, cy - 3.5)
             << QPointF(cx - 2.2, cy + 2.8) << QPointF(cx - r, cy + r)
             << QPointF(cx - 4.2, cy + 2.0) << QPointF(cx + 2.5, cy - r);
        p.drawPolygon(poly);
        break;
    }
    case MenuIcon::Alias:     /* 标签 */
        p.drawLine(QPointF(cx - r, cy - 4.5), QPointF(cx - 1, cy - 4.5));
        p.drawLine(QPointF(cx - 1, cy - 4.5), QPointF(cx + r, cy - 1));
        p.drawLine(QPointF(cx + r, cy - 1), QPointF(cx - 1, cy + 4.5));
        p.drawLine(QPointF(cx - 1, cy + 4.5), QPointF(cx - r, cy + 1));
        p.drawEllipse(QPointF(cx - r + 1.8, cy - 2.6), 1.1, 1.1);
        break;
    case MenuIcon::Cut:       /* 剪刀：两圆 + 交叉刃 */
        p.drawEllipse(QPointF(cx - 2.6, cy + 3.2), 2.0, 2.0);
        p.drawEllipse(QPointF(cx + 2.6, cy + 3.2), 2.0, 2.0);
        line(-2.6, 3.2, 3.6, -5.0);
        line(2.6, 3.2, -3.6, -5.0);
        break;
    case MenuIcon::Copy:
        p.drawRoundedRect(QRectF(cx - 5.5, cy - 5.5, 8, 8), 1.2, 1.2);
        p.drawRoundedRect(QRectF(cx - 1.5, cy - 1.5, 8, 8), 1.2, 1.2);
        break;
    case MenuIcon::CopyPath:  /* 路径：折线 */
        line(-r, 3, -3, 3);
        line(-3, 3, 2, -3);
        line(2, -3, r, -3);
        break;
    case MenuIcon::Delete:
        line(-r + 1, -3.5, r - 1, -3.5);
        line(-1.6, -3.5, -1.6, -5.4);
        line(-1.6, -5.4, 1.6, -5.4);
        line(1.6, -5.4, 1.6, -3.5);
        p.drawRoundedRect(QRectF(cx - 4, cy - 3.5, 8, 9.5), 1.2, 1.2);
        break;
    case MenuIcon::Gear:
        p.drawEllipse(QPointF(cx, cy), 3.4, 3.4);
        for (int i = 0; i < 8; ++i) {
            const qreal a = i * M_PI / 4.0;
            line(qCos(a) * 4.2, qSin(a) * 4.2, qCos(a) * r, qSin(a) * r);
        }
        break;
    case MenuIcon::Restore:   /* 托盘-恢复窗口：窗口框+顶栏（参照 XMI_RESTORE） */
        p.drawRoundedRect(QRectF(cx - 5.5, cy - 5.5, 11, 11), 1.5, 1.5);
        line(-5.5, -2.5, 5.5, -2.5);
        break;
    case MenuIcon::Update:    /* 托盘-检查更新：向下箭头落进盒（参照 XMI_UPDATE） */
        p.drawRoundedRect(QRectF(cx - 4.5, cy + 2.0, 9.0, 3.5), 1.0, 1.0);
        line(0, -5.5, 0, -1.5);
        line(-2.5, -3.0, 0, -1.5);
        line(0, -1.5, 2.5, -3.0);
        break;
    case MenuIcon::Exit:      /* 托盘-退出程序：左侧门+右向箭头（参照 XMI_EXIT） */
        line(2.0, -4.5, -4.0, -4.5);
        line(-4.0, -4.5, -5.0, -3.5);
        line(-5.0, -3.5, -5.0, 3.5);
        line(-5.0, 3.5, -4.0, 4.5);
        line(-4.0, 4.5, 2.0, 4.5);
        line(-1.0, 0.0, 5.0, 0.0);
        line(2.5, -2.5, 5.0, 0.0);
        line(5.0, 0.0, 2.5, 2.5);
        break;
    default:
        break;
    }
    p.restore();
}

/* 点外按下收菜单后把这一击交还给落点控件（参照 LL 鼠标钩子放行：点空白既收菜单又打到元素上，
   不能逼用户点两次）。Qt::Popup 会把点外按下消费在弹层上，这里按全局点找落点顶层窗/最深子控件，
   补发一按一松（命令类控件均按松开触发，合成顺序与真实点击一致）。 */
void ForwardOutsideClick(QWidget* owner, const QPointF& g, Qt::MouseButton btn,
                         Qt::KeyboardModifiers mods) {
    const QPoint gp = g.toPoint();
    QWidget* top = nullptr;
    /* 优先认菜单 owner：close() 的隐藏是延迟落地的，此刻 topLevelAt 还可能命中正在关闭的弹层本身 */
    if (owner && owner->isVisible()) {
        const QPoint op = owner->mapFromGlobal(gp);
        if (owner->rect().contains(op)) top = owner;
    }
    if (!top) top = QApplication::topLevelAt(gp);
    if (!top || !top->isVisible()) return;
    if (top->windowType() == Qt::Popup) return;
    QWidget* target = top;
    QPoint local = target->mapFromGlobal(gp);
    while (QWidget* deeper = target->childAt(local)) {
        target = deeper;
        local = target->mapFromGlobal(gp);
    }
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(local), g, btn, btn, mods);
    QApplication::sendEvent(target, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(local), g, btn, Qt::NoButton, mods);
    QApplication::sendEvent(target, &release);
}

/* ==================== MCP 菜单探针 / 操作共用助手 ==================== */

/* 子菜单的完整语义树：不依赖是否展开、不带宽高（几何只对当前可见面板有意义）。
   带深度与节点上限，防止将来出现超大菜单把 MCP 回包撑爆。 */
QJsonArray MenuSemanticItems(const QVector<MenuItem>& items, int depth, int* budget) {
    QJsonArray a;
    if (!budget || depth > 8) return a;
    for (const MenuItem& it : items) {
        if (*budget <= 0) break;
        --*budget;
        QJsonObject e;
        e.insert(QStringLiteral("标题"), it.title);
        e.insert(QStringLiteral("快捷键"), it.sub);
        e.insert(QStringLiteral("选中"), it.checked);
        e.insert(QStringLiteral("禁用"), it.disabled);
        e.insert(QStringLiteral("分隔"), it.sep);
        e.insert(QStringLiteral("标题行"), it.header);
        e.insert(QStringLiteral("可点"), !it.sep && !it.header && !it.disabled &&
                                             (!it.children.isEmpty() || it.id != 0 || it.editBtn || it.delBtn));
        if (it.id != 0) e.insert(QStringLiteral("命令"), it.id);
        if (it.editBtn || it.delBtn) {
            QJsonObject b;
            b.insert(QStringLiteral("编辑"), it.editBtn);
            b.insert(QStringLiteral("删除"), it.delBtn);
            e.insert(QStringLiteral("行内按钮"), b);
        }
        if (!it.children.isEmpty()) {
            e.insert(QStringLiteral("子菜单"), true);
            e.insert(QStringLiteral("子项数量"), it.children.size());
            e.insert(QStringLiteral("子菜单项"), MenuSemanticItems(it.children, depth + 1, budget));
        }
        a.append(e);
    }
    return a;
}

/* Qt QMenu 的原生菜单项文本：去掉助记符 & 与 "\t快捷键" 后缀。 */
QString QMenuActionTitle(const QAction* a, QString* shortcut = nullptr) {
    QString t = a ? a->text() : QString();
    QString sc;
    const int tab = t.indexOf(QLatin1Char('\t'));
    if (tab >= 0) {
        sc = t.mid(tab + 1).trimmed();
        t.truncate(tab);
    }
    t.remove(QLatin1Char('&'));
    if (shortcut) {
        if (sc.isEmpty() && a && !a->shortcut().isEmpty())
            sc = a->shortcut().toString(QKeySequence::NativeText);
        *shortcut = sc;
    }
    return t.trimmed();
}

QMenu* QMenuRootOf(QMenu* m) {
    while (m) {
        QMenu* pm = qobject_cast<QMenu*>(m->parentWidget());
        if (!pm) break;
        m = pm;
    }
    return m;
}

QMenu* ActiveQMenu() {
    QWidget* w = QApplication::activePopupWidget();
    while (w && !qobject_cast<QMenu*>(w)) w = w->parentWidget();
    QMenu* m = qobject_cast<QMenu*>(w);
    if (!m) return nullptr;
    m = QMenuRootOf(m);
    return (m && m->isVisible()) ? m : nullptr;
}

QJsonArray QMenuSemanticItems(QMenu* menu, int depth, int* budget) {
    QJsonArray a;
    if (!menu || !budget || depth > 8) return a;
    const QList<QAction*> acts = menu->actions();
    for (QAction* act : acts) {
        if (!act || *budget <= 0) break;
        --*budget;
        QJsonObject e;
        QString sc;
        const QString title = QMenuActionTitle(act, &sc);
        e.insert(QStringLiteral("标题"), title);
        e.insert(QStringLiteral("快捷键"), sc);
        e.insert(QStringLiteral("选中"), act->isCheckable() && act->isChecked());
        e.insert(QStringLiteral("禁用"), !act->isEnabled());
        e.insert(QStringLiteral("分隔"), act->isSeparator());
        e.insert(QStringLiteral("标题行"), false);
        e.insert(QStringLiteral("可点"), !act->isSeparator() && act->isEnabled());
        QVariant d = act->data();
        bool isInt = false;
        const int cmd = d.toInt(&isInt);
        if (isInt && cmd != 0) e.insert(QStringLiteral("命令"), cmd);
        if (act->menu()) {
            e.insert(QStringLiteral("子菜单"), true);
            e.insert(QStringLiteral("子项数量"), act->menu()->actions().size());
            e.insert(QStringLiteral("子菜单项"), QMenuSemanticItems(act->menu(), depth + 1, budget));
        }
        a.append(e);
    }
    return a;
}

QJsonObject QMenuProbeJson(QMenu* root) {
    QJsonObject o;
    if (!root) return o;
    const QPoint origin = root->mapToGlobal(QPoint(0, 0));
    const qreal dpr = root->devicePixelRatioF();
    o.insert(QStringLiteral("类型"), QStringLiteral("Qt菜单"));
    o.insert(QStringLiteral("打开"), root->isVisible());
    o.insert(QStringLiteral("面板"), QJsonArray{root->width(), root->height()});
    o.insert(QStringLiteral("屏幕矩形"),
             QJsonArray{qRound(origin.x() * dpr), qRound(origin.y() * dpr),
                        qRound((origin.x() + root->width()) * dpr),
                        qRound((origin.y() + root->height()) * dpr)});
    const QList<QAction*> acts = root->actions();
    QJsonObject filter;
    filter.insert(QStringLiteral("开"), false);
    filter.insert(QStringLiteral("词"), QString());
    filter.insert(QStringLiteral("可见行"), acts.size());
    filter.insert(QStringLiteral("全部行"), acts.size());
    o.insert(QStringLiteral("过滤"), filter);
    QJsonArray rows;
    int semBudget = 600;
    for (int i = 0; i < acts.size(); ++i) {
        QAction* act = acts.at(i);
        if (!act) continue;
        QString sc;
        const QString title = QMenuActionTitle(act, &sc);
        const QRect ag = root->actionGeometry(act);
        QJsonObject e;
        e.insert(QStringLiteral("下标"), i);
        e.insert(QStringLiteral("标题"), title);
        e.insert(QStringLiteral("快捷键"), sc);
        e.insert(QStringLiteral("选中"), act->isCheckable() && act->isChecked());
        e.insert(QStringLiteral("禁用"), !act->isEnabled());
        e.insert(QStringLiteral("分隔"), act->isSeparator());
        e.insert(QStringLiteral("标题行"), false);
        e.insert(QStringLiteral("子菜单"), act->menu() != nullptr);
        e.insert(QStringLiteral("子项数量"), act->menu() ? act->menu()->actions().size() : 0);
        e.insert(QStringLiteral("悬停"), root->activeAction() == act);
        e.insert(QStringLiteral("可点"), !act->isSeparator() && act->isEnabled());
        QVariant d = act->data();
        bool isInt = false;
        const int cmd = d.toInt(&isInt);
        if (isInt && cmd != 0) e.insert(QStringLiteral("命令"), cmd);
        e.insert(QStringLiteral("矩形"), QJsonArray{ag.x(), ag.y(), ag.width(), ag.height()});
        const QPoint g = root->mapToGlobal(ag.topLeft());
        e.insert(QStringLiteral("屏幕矩形"),
                 QJsonArray{qRound(g.x() * dpr), qRound(g.y() * dpr),
                            qRound((g.x() + ag.width()) * dpr),
                            qRound((g.y() + ag.height()) * dpr)});
        e.insert(QStringLiteral("可见"), ag.isValid() && ag.height() > 0);
        if (act->menu()) {
            e.insert(QStringLiteral("子菜单项"), QMenuSemanticItems(act->menu(), 1, &semBudget));
        }
        rows.append(e);
    }
    o.insert(QStringLiteral("项"), rows);
    return o;
}

struct MenuPathElem {
    bool index = false;
    int idx = 0;
    QString title;
};

/* 路径接受：JSON 数组（数字=行下标，字符串=标题）、JSON 数字、字符串
   （"3" / "3/1" / "[3,1]" / "打开方式/记事本"）。 */
bool ParseMenuPathArg(const QJsonValue& v, QVector<MenuPathElem>* out, QString* err) {
    out->clear();
    std::function<bool(const QJsonValue&, bool)> pushScalar;
    pushScalar = [&](const QJsonValue& e, bool fromScalarString) -> bool {
        if (e.isDouble()) {
            const double d = e.toDouble();
            const int i = qRound(d);
            if (qAbs(d - i) > 1e-6 || i < 0) {
                *err = QStringLiteral("路径里的下标必须是非负整数");
                return false;
            }
            MenuPathElem pe;
            pe.index = true;
            pe.idx = i;
            out->append(pe);
            return true;
        }
        if (e.isString()) {
            QString s = e.toString().trimmed();
            if (s.isEmpty()) return true;
            if (s.startsWith(QLatin1Char('[')) && s.endsWith(QLatin1Char(']'))) {
                const QJsonDocument jd = QJsonDocument::fromJson(s.toUtf8());
                if (!jd.isArray()) { *err = QStringLiteral("路径 JSON 不是数组"); return false; }
                for (const QJsonValue& jv : jd.array()) {
                    if (!pushScalar(jv, false)) return false;
                }
                return true;
            }
            if (fromScalarString) {
                QStringList parts;
                if (s.contains(QLatin1Char('/'))) parts = s.split(QLatin1Char('/'), Qt::KeepEmptyParts);
                else if (s.contains(QStringLiteral("›"))) parts = s.split(QStringLiteral("›"), Qt::KeepEmptyParts);
                else parts = QStringList{s};
                for (QString p : parts) {
                    p = p.trimmed();
                    if (p.isEmpty()) continue;
                    bool numOk = false;
                    const int ni = p.toInt(&numOk);
                    MenuPathElem pe;
                    if (numOk && ni >= 0) {
                        pe.index = true;
                        pe.idx = ni;
                    } else {
                        pe.title = p;
                    }
                    out->append(pe);
                }
                return true;
            }
            bool numOk = false;
            const int ni = s.toInt(&numOk);
            MenuPathElem pe;
            if (numOk && ni >= 0) { pe.index = true; pe.idx = ni; }
            else pe.title = s;
            out->append(pe);
            return true;
        }
        if (e.isNull() || e.isUndefined()) return true;
        *err = QStringLiteral("路径元素只认行下标(整数)或标题(字符串)");
        return false;
    };
    if (v.isArray()) {
        for (const QJsonValue& e : v.toArray())
            if (!pushScalar(e, false)) return false;
        return true;
    }
    if (v.isUndefined() || v.isNull()) return true;
    if (v.isString() || v.isDouble()) return pushScalar(v, v.isString());
    *err = QStringLiteral("path 必须是数组/数字/字符串");
    return false;
}

QJsonObject MenuOperateErr(const QString& why) {
    QJsonObject o;
    o.insert(QStringLiteral("ok"), false);
    o.insert(QStringLiteral("说明"), why);
    return o;
}

QString QMenuCandidateLabel(QMenu* menu, const QVector<int>& idxs) {
    QStringList parts;
    for (int i : idxs) {
        QAction* a = (i >= 0 && i < menu->actions().size()) ? menu->actions().at(i) : nullptr;
        parts << QStringLiteral("%1:%2").arg(i).arg(QMenuActionTitle(a));
    }
    return parts.join(QStringLiteral("、"));
}

/* 标题 → Qt QMenu 动作下标（与自绘菜单同口径：精确 → 忽略大小写精确 → 唯一子串，可用项优先）。 */
int ResolveQMenuRow(QMenu* menu, const MenuPathElem& pe, QAction** actOut, QString* err) {
    if (actOut) *actOut = nullptr;
    if (!menu) { *err = QStringLiteral("当前没有活动菜单"); return -1; }
    const QList<QAction*> acts = menu->actions();
    if (pe.index) {
        if (pe.idx < 0 || pe.idx >= acts.size()) {
            *err = QStringLiteral("下标 %1 越界（当前 %2 项）").arg(pe.idx).arg(acts.size());
            return -1;
        }
        if (actOut) *actOut = acts.at(pe.idx);
        return pe.idx;
    }
    QVector<int> exact, icase, substr;
    for (int i = 0; i < acts.size(); ++i) {
        QAction* a = acts.at(i);
        if (!a || a->isSeparator()) continue;
        const QString t = QMenuActionTitle(a);
        if (t == pe.title) exact.append(i);
        else if (t.compare(pe.title, Qt::CaseInsensitive) == 0) icase.append(i);
        else if (!pe.title.isEmpty() && t.contains(pe.title, Qt::CaseInsensitive)) substr.append(i);
    }
    auto pick = [&](const QVector<int>& cands, bool* ambiguous) -> int {
        *ambiguous = false;
        if (cands.isEmpty()) return -1;
        QVector<int> enabled;
        for (int i : cands) if (acts.at(i) && acts.at(i)->isEnabled()) enabled.append(i);
        const QVector<int>& use = enabled.isEmpty() ? cands : enabled;
        if (use.size() == 1) return use.first();
        *ambiguous = true;
        return -1;
    };
    if (!exact.isEmpty()) {
        bool amb = false;
        const int hit = pick(exact, &amb);
        if (amb) { *err = QStringLiteral("标题「%1」匹配多行（%2），请改用下标").arg(pe.title, QMenuCandidateLabel(menu, exact)); return -1; }
        if (hit >= 0) { if (actOut) *actOut = acts.at(hit); return hit; }
    }
    if (!icase.isEmpty()) {
        bool amb = false;
        const int hit = pick(icase, &amb);
        if (amb) { *err = QStringLiteral("标题「%1」匹配多行（%2），请改用下标").arg(pe.title, QMenuCandidateLabel(menu, icase)); return -1; }
        if (hit >= 0) { if (actOut) *actOut = acts.at(hit); return hit; }
    }
    if (!substr.isEmpty()) {
        bool amb = false;
        const int hit = pick(substr, &amb);
        if (amb) { *err = QStringLiteral("标题片段「%1」匹配多行（%2），请用更完整的标题或下标").arg(pe.title, QMenuCandidateLabel(menu, substr)); return -1; }
        if (hit >= 0) { if (actOut) *actOut = acts.at(hit); return hit; }
    }
    bool numOk = false;
    const int ni = pe.title.toInt(&numOk);
    if (numOk && ni >= 0 && ni < acts.size()) {
        if (actOut) *actOut = acts.at(ni);
        return ni;
    }
    *err = QStringLiteral("找不到标题「%1」").arg(pe.title);
    return -1;
}

} // namespace

bool XjsMenu::s_nextTopmost = true;

void XjsMenu::SetNextTopmost(bool on) { s_nextTopmost = on; }

XjsMenu::XjsMenu(QWidget* owner, const QVector<MenuItem>& items, qreal widthDip)
    : QWidget(nullptr, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint),
      m_owner(owner), m_items(items), m_allItems(items), m_rootW(widthDip) {
    m_root = this;
    setAttribute(Qt::WA_DeleteOnClose, true);
    /* 圆角面板外的四角必须透明：窗口本身是矩形，若不透明就会在四个圆角外侧
       露出直角底色（用户截图实锤）。Qt 侧有逐像素 alpha，和旧 HwndRT 不同，
       这里可以安全开透明底。paintEvent 只画 drawRoundedRect，四角留空。 */
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAutoFillBackground(false);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    /* 高 DPI：Qt 自动按 devicePixelRatio 缩放；这里的几何一律逻辑 DIP。
       页面缩放由 owner 的 xjsUiZoom 属性带进来，面板整体按它放大。 */
    if (owner) {
        const QVariant z = owner->property("xjsUiZoom");
        if (z.isValid()) m_zoom = qBound<qreal>(0.5, z.toDouble(), 2.0);
    }
    BuildLayout();
}

XjsMenu::XjsMenu(XjsMenu* parentPanel, const QVector<MenuItem>& items)
    : QWidget(parentPanel, Qt::Tool | Qt::FramelessWindowHint |
                           Qt::NoDropShadowWindowHint | Qt::WindowDoesNotAcceptFocus),
      m_root(parentPanel ? parentPanel->Root() : nullptr), m_parentPanel(parentPanel),
      m_items(items), m_allItems(items) {
    /* 子菜单是独立弹层窗口，但不是 Qt::Popup：鼠标抓取与键盘都留在根面板上，
       由根面板按全局坐标把事件分发给链上命中的那一级面板。 */
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAutoFillBackground(false);
    setMouseTracking(true);
    setFocusPolicy(Qt::NoFocus);
    if (parentPanel) m_zoom = parentPanel->m_zoom;
    m_hasIcon = PanelHasIcon(m_items);
    const qreal fit = ItemsWidth(m_items, m_hasIcon);
    qreal tw = qMax<qreal>(kMenuSubMinW, fit);
    m_rootW = qCeil(qMin(tw, qreal(kMenuSubMaxPanelW)));
    BuildLayout();
}

XjsMenu::~XjsMenu() {
    if (g_activeMenu == this) g_activeMenu = nullptr;
}

XjsMenu* XjsMenu::Active() { return g_activeMenu; }

QWidget* XjsMenu::Owner() const { return Root()->m_owner; }

QVector<XjsMenu*> XjsMenu::Chain() const {
    QVector<XjsMenu*> v;
    XjsMenu* p = const_cast<XjsMenu*>(Root());
    while (p) {
        v.push_back(p);
        XjsMenu* n = p->m_child.data();
        if (!n || !n->isVisible()) break;
        p = n;
    }
    return v;
}

XjsMenu* XjsMenu::Deepest() const {
    const QVector<XjsMenu*> ch = Chain();
    return ch.isEmpty() ? const_cast<XjsMenu*>(this) : ch.back();
}

QRectF XjsMenu::PanelGlobalRect() const {
    const QPoint org = mapToGlobal(QPoint(0, 0));
    return QRectF(org.x(), org.y(), width(), height());
}

XjsMenu* XjsMenu::PanelAtGlobal(const QPointF& g) const {
    const QVector<XjsMenu*> ch = Root()->Chain();
    for (int i = ch.size() - 1; i >= 0; --i) {
        XjsMenu* p = ch.at(i);
        if (!p || !p->isVisible()) continue;
        if (p->PanelGlobalRect().contains(g)) return p;
    }
    return nullptr;
}

QPointF XjsMenu::LocalLogical(const QPointF& g) const {
    const QPoint org = mapToGlobal(QPoint(0, 0));
    const qreal z = m_zoom > 0 ? m_zoom : 1.0;
    return QPointF((g.x() - org.x()) / z, (g.y() - org.y()) / z);
}

QJsonObject XjsMenu::ProbeJson() const {
    const QPoint origin = mapToGlobal(QPoint(0, 0));
    const qreal dpr = devicePixelRatioF();
    QJsonObject o;
    o.insert(QStringLiteral("类型"), QStringLiteral("自绘"));
    o.insert(QStringLiteral("打开"), isVisible());
    o.insert(QStringLiteral("不激活"), testAttribute(Qt::WA_ShowWithoutActivating));
    o.insert(QStringLiteral("活动"), isActiveWindow());
    o.insert(QStringLiteral("面板"), QJsonArray{width(), height()});
    o.insert(QStringLiteral("屏幕矩形"),
             QJsonArray{qRound(origin.x() * dpr), qRound(origin.y() * dpr),
                        qRound((origin.x() + width()) * dpr), qRound((origin.y() + height()) * dpr)});
    o.insert(QStringLiteral("根宽"), qRound(m_rootW * m_zoom));
    /* 弹层内部的 y 与滚动量都是逻辑坐标；探针对外统一报实际窗口坐标（× m_zoom），
       否则非 100% 页面缩放下屏幕矩形会短于真实面板，MCP 按它点击会落到别的行。 */
    o.insert(QStringLiteral("滚动"), qRound(m_scroll * m_zoom));
    o.insert(QStringLiteral("最大滚动"), qRound(MaxScroll() * m_zoom));
    o.insert(QStringLiteral("视口高"), qRound(m_viewH * m_zoom));
    QJsonObject filter;
    filter.insert(QStringLiteral("开"), m_filterOn);
    filter.insert(QStringLiteral("词"), m_filter);
    filter.insert(QStringLiteral("可见行"), m_items.size());
    filter.insert(QStringLiteral("全部行"), m_allItems.size());
    o.insert(QStringLiteral("过滤"), filter);

    auto rectJson = [&](qreal x, qreal y, qreal w, qreal h) -> QJsonArray {
        return QJsonArray{qRound(x), qRound(y), qRound(w), qRound(h)};
    };
    int semBudget = 600;
    auto rowsJson = [&](const XjsMenu* panel, qreal w) -> QJsonArray {
        QJsonArray rows;
        if (!panel) return rows;
        const qreal pdpr = panel->devicePixelRatioF();
        const qreal pz = panel->m_zoom;
        auto screenJson = [&](qreal x, qreal y, qreal rw, qreal rh) -> QJsonArray {
            const QPoint g = panel->mapToGlobal(QPoint(qRound(x), qRound(y)));
            return QJsonArray{qRound(g.x() * pdpr), qRound(g.y() * pdpr),
                              qRound((g.x() + rw) * pdpr), qRound((g.y() + rh) * pdpr)};
        };
        for (int i = 0; i < panel->m_items.size(); ++i) {
            const MenuItem& it = panel->m_items.at(i);
            const qreal top = ((i < panel->m_y.size() ? panel->m_y.at(i) : 0) - panel->m_scroll) * pz;
            const qreal h = ((i + 1 < panel->m_y.size()) ? (panel->m_y.at(i + 1) - panel->m_y.at(i)) : RowH(it)) * pz;
            QJsonObject e;
            e.insert(QStringLiteral("下标"), i);
            e.insert(QStringLiteral("标题"), it.title);
            e.insert(QStringLiteral("快捷键"), it.sub);
            e.insert(QStringLiteral("选中"), it.checked);
            e.insert(QStringLiteral("禁用"), it.disabled);
            e.insert(QStringLiteral("分隔"), it.sep);
            e.insert(QStringLiteral("标题行"), it.header);
            e.insert(QStringLiteral("子菜单"), !it.children.isEmpty());
            e.insert(QStringLiteral("子项数量"), it.children.size());
            e.insert(QStringLiteral("悬停"), i == panel->m_hover);
            e.insert(QStringLiteral("可点"), !it.sep && !it.header && !it.disabled &&
                                                 (!it.children.isEmpty() || it.id != 0 || it.editBtn || it.delBtn));
            if (it.id != 0) e.insert(QStringLiteral("命令"), it.id);
            if (it.editBtn || it.delBtn) {
                QJsonObject b;
                b.insert(QStringLiteral("编辑"), it.editBtn);
                b.insert(QStringLiteral("删除"), it.delBtn);
                e.insert(QStringLiteral("行内按钮"), b);
                if (it.delBtn && panel->m_delConfirmRow == i)
                    e.insert(QStringLiteral("删除待确认"), true);
            }
            if (!it.children.isEmpty())
                e.insert(QStringLiteral("子菜单项"), MenuSemanticItems(it.children, 1, &semBudget));
            e.insert(QStringLiteral("矩形"), rectJson(0, top, w, h));
            e.insert(QStringLiteral("屏幕矩形"), screenJson(0, top, w, h));
            e.insert(QStringLiteral("可见"), top + h > 0 && top < panel->height());
            rows.append(e);
        }
        return rows;
    };

    const qreal rootW = m_rootW * m_zoom;
    o.insert(QStringLiteral("项"), rowsJson(this, rootW));
    const XjsMenu* c = m_child.data();
    const bool subOpen = (m_openSub >= 0 && c && c->isVisible());
    o.insert(QStringLiteral("子打开"), subOpen);
    if (subOpen) {
        o.insert(QStringLiteral("子父"), m_openSub);
        o.insert(QStringLiteral("子面板"),
                 QJsonArray{qRound(c->m_rootW * c->m_zoom), c->height()});
        o.insert(QStringLiteral("子悬停"), c->m_hover);
        o.insert(QStringLiteral("子滚动"), qRound(c->m_scroll * c->m_zoom));
        o.insert(QStringLiteral("子最大滚动"), qRound(c->MaxScroll() * c->m_zoom));
        o.insert(QStringLiteral("子项"), rowsJson(c, c->m_rootW * c->m_zoom));
        /* 递归子级（多级菜单验证用）：每级给出面板矩形与自身行。 */
        std::function<QJsonObject(const XjsMenu*)> subJson = [&](const XjsMenu* p) -> QJsonObject {
            QJsonObject j;
            const QPoint po = p->mapToGlobal(QPoint(0, 0));
            const qreal pdpr = p->devicePixelRatioF();
            j.insert(QStringLiteral("面板"), QJsonArray{p->width(), p->height()});
            j.insert(QStringLiteral("屏幕矩形"),
                     QJsonArray{qRound(po.x() * pdpr), qRound(po.y() * pdpr),
                                qRound((po.x() + p->width()) * pdpr),
                                qRound((po.y() + p->height()) * pdpr)});
            j.insert(QStringLiteral("悬停"), p->m_hover);
            j.insert(QStringLiteral("滚动"), qRound(p->m_scroll * p->m_zoom));
            j.insert(QStringLiteral("最大滚动"), qRound(p->MaxScroll() * p->m_zoom));
            j.insert(QStringLiteral("项"), rowsJson(p, p->m_rootW * p->m_zoom));
            const XjsMenu* gc = p->m_child.data();
            if (gc && gc->isVisible()) j.insert(QStringLiteral("下级"), subJson(gc));
            return j;
        };
        o.insert(QStringLiteral("下级"), subJson(c));
    }
    return o;
}

QJsonObject XjsMenu::ActiveProbeJson() {
    XjsMenu* m = Active();
    if (m && m->isVisible()) return m->ProbeJson();
    if (QMenu* qm = ActiveQMenu()) return QMenuProbeJson(qm);
    return QJsonObject();
}

QJsonObject XjsMenu::ActiveOperate(const QJsonObject& req) {
    QString opRaw = req.value(QStringLiteral("op")).toString().trimmed().toLower();
    if (opRaw.isEmpty() && req.contains(QStringLiteral("操作")))
        opRaw = req.value(QStringLiteral("操作")).toString().trimmed().toLower();
    QString op;
    if (opRaw.isEmpty() || opRaw == QStringLiteral("get") || opRaw == QStringLiteral("list") ||
        opRaw == QStringLiteral("查") || opRaw == QStringLiteral("查询")) {
        op = QStringLiteral("get");
    } else if (opRaw == QStringLiteral("click") || opRaw == QStringLiteral("点击") ||
               opRaw == QStringLiteral("激活")) {
        op = QStringLiteral("click");
    } else if (opRaw == QStringLiteral("open") || opRaw == QStringLiteral("expand") ||
               opRaw == QStringLiteral("展开")) {
        op = QStringLiteral("open");
    } else if (opRaw == QStringLiteral("hover") || opRaw == QStringLiteral("move") ||
               opRaw == QStringLiteral("悬停") || opRaw == QStringLiteral("移入")) {
        op = QStringLiteral("hover");
    } else if (opRaw == QStringLiteral("close") || opRaw == QStringLiteral("关闭") ||
               opRaw == QStringLiteral("收起")) {
        op = QStringLiteral("close");
    } else {
        return MenuOperateErr(QStringLiteral("不认识的菜单操作「%1」（可用: get / click / open / hover / close）").arg(opRaw));
    }
    if (op == QStringLiteral("get")) {
        QJsonObject r;
        r.insert(QStringLiteral("ok"), true);
        const QJsonObject menu = ActiveProbeJson();
        r.insert(QStringLiteral("菜单"), menu.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(menu));
        return r;
    }
    if (op == QStringLiteral("close")) {
        if (XjsMenu* m = Active(); m && m->isVisible()) {
            QPointer<XjsMenu> guard(m);
            if (guard) guard->close();
            QJsonObject r;
            r.insert(QStringLiteral("ok"), true);
            r.insert(QStringLiteral("已关闭"), true);
            return r;
        }
        if (QMenu* qm = ActiveQMenu()) {
            QPointer<QMenu> guard(qm);
            if (guard) guard->close();
            QJsonObject r;
            r.insert(QStringLiteral("ok"), true);
            r.insert(QStringLiteral("已关闭"), true);
            return r;
        }
        return MenuOperateErr(QStringLiteral("当前没有打开的菜单"));
    }

    const QJsonValue pathV = req.contains(QStringLiteral("path"))
                                 ? req.value(QStringLiteral("path"))
                                 : req.value(QStringLiteral("路径"));
    QVector<MenuPathElem> path;
    QString perr;
    if (!ParseMenuPathArg(pathV, &path, &perr)) return MenuOperateErr(perr);
    if (path.isEmpty())
        return MenuOperateErr(QStringLiteral("操作「%1」需要 path（从根菜单到目标的路径，如下标数组 [3] 或标题数组 [\"打开方式\",\"记事本\"]）").arg(op));
    QString buttonRaw = req.value(QStringLiteral("button")).toString().trimmed().toLower();
    if (buttonRaw.isEmpty() && req.contains(QStringLiteral("按钮")))
        buttonRaw = req.value(QStringLiteral("按钮")).toString().trimmed().toLower();

    /* ---------- 自绘菜单：按当前可见行（含过滤后的下标）走真实展开/激活语义 ---------- */
    if (XjsMenu* root = Active(); root && root->isVisible()) {
        XjsMenu* p = root;
        XjsMenu* targetPanel = nullptr;
        int row = -1;
        for (int level = 0; level < path.size(); ++level) {
            const MenuPathElem& pe = path.at(level);
            int hit = -1;
            if (pe.index) {
                if (pe.idx < 0 || pe.idx >= p->m_items.size()) {
                    return MenuOperateErr(QStringLiteral("路径第 %1 级下标 %2 越界（当前这一级共 %3 项）")
                                              .arg(level + 1).arg(pe.idx).arg(p->m_items.size()));
                }
                hit = pe.idx;
            } else {
                QVector<int> exact, icase, substr;
                for (int i = 0; i < p->m_items.size(); ++i) {
                    const MenuItem& it = p->m_items.at(i);
                    if (it.sep || it.header) continue;
                    if (it.title == pe.title) exact.append(i);
                    else if (it.title.compare(pe.title, Qt::CaseInsensitive) == 0) icase.append(i);
                    else if (!pe.title.isEmpty() && it.title.contains(pe.title, Qt::CaseInsensitive)) substr.append(i);
                }
                auto decide = [&](const QVector<int>& cands, bool* ambiguous) -> int {
                    *ambiguous = false;
                    if (cands.isEmpty()) return -1;
                    QVector<int> enabled;
                    for (int i : cands) if (!p->m_items.at(i).disabled) enabled.append(i);
                    const QVector<int>& use = enabled.isEmpty() ? cands : enabled;
                    if (use.size() == 1) return use.first();
                    *ambiguous = true;
                    return -1;
                };
                auto describe = [&](const QVector<int>& cands) -> QString {
                    QStringList parts;
                    for (int i : cands)
                        if (i >= 0 && i < p->m_items.size())
                            parts << QStringLiteral("%1:%2").arg(i).arg(p->m_items.at(i).title);
                    return parts.join(QStringLiteral("、"));
                };
                auto tryCands = [&](const QVector<int>& cands, const QString& what) -> std::pair<int, QString> {
                    bool amb = false;
                    const int got = decide(cands, &amb);
                    if (amb)
                        return {-1, QStringLiteral("第 %1 级标题%2「%3」匹配多行（%4），请改用下标")
                                         .arg(level + 1).arg(what, pe.title, describe(cands))};
                    return {got, QString()};
                };
                auto [h1, e1] = tryCands(exact, QStringLiteral(""));
                if (h1 < 0 && !e1.isEmpty()) return MenuOperateErr(e1);
                hit = h1;
                if (hit < 0) {
                    auto [h2, e2] = tryCands(icase, QStringLiteral("(忽略大小写)"));
                    if (h2 < 0 && !e2.isEmpty()) return MenuOperateErr(e2);
                    hit = h2;
                }
                if (hit < 0) {
                    auto [h3, e3] = tryCands(substr, QStringLiteral("片段"));
                    if (h3 < 0 && !e3.isEmpty()) return MenuOperateErr(e3);
                    hit = h3;
                }
                bool numOk = false;
                const int ni = pe.title.toInt(&numOk);
                if (hit < 0 && numOk && ni >= 0 && ni < p->m_items.size()) hit = ni;
                if (hit < 0)
                    return MenuOperateErr(QStringLiteral("第 %1 级找不到标题「%2」").arg(level + 1).arg(pe.title));
            }

            if (level == path.size() - 1) {
                targetPanel = p;
                row = hit;
                break;
            }
            const MenuItem& it = p->m_items.at(hit);
            if (it.sep || it.header)
                return MenuOperateErr(QStringLiteral("路径第 %1 级是分隔线或标题行，不能展开子菜单").arg(level + 1));
            if (it.disabled)
                return MenuOperateErr(QStringLiteral("路径第 %1 级「%2」已禁用，不能展开子菜单").arg(level + 1).arg(it.title));
            if (it.children.isEmpty())
                return MenuOperateErr(QStringLiteral("路径第 %1 级「%2」不是子菜单").arg(level + 1).arg(it.title));
            if (!(p->m_openSub == hit && p->m_child && p->m_child->isVisible())) {
                p->m_hover = hit;
                p->OpenSub(hit);
            }
            if (!p->m_child || !p->m_child->isVisible())
                return MenuOperateErr(QStringLiteral("路径第 %1 级「%2」的子菜单打开失败").arg(level + 1).arg(it.title));
            p = p->m_child.data();
        }
        if (!targetPanel || row < 0 || row >= targetPanel->m_items.size())
            return MenuOperateErr(QStringLiteral("内部错误：菜单目标行定位失败"));
        const MenuItem it = targetPanel->m_items.at(row);   /* 拷一份：关菜单会走 deleteLater/回调 */
        if (op == QStringLiteral("hover")) {
            if (it.sep || it.header)
                return MenuOperateErr(QStringLiteral("第 %1 行是分隔线或标题行，不能悬停").arg(row));
            targetPanel->m_hover = row;
            targetPanel->m_mouseRow = row;
            targetPanel->m_kbSel = -1;
            if (!it.disabled && !it.children.isEmpty()) targetPanel->OpenSub(row);
            else if (targetPanel->m_child) targetPanel->CloseSub();
            targetPanel->update();
            QJsonObject r;
            r.insert(QStringLiteral("ok"), true);
            r.insert(QStringLiteral("悬停"), row);
            r.insert(QStringLiteral("标题"), it.title);
            r.insert(QStringLiteral("菜单"), ActiveProbeJson());
            return r;
        }
        if (it.sep || it.header)
            return MenuOperateErr(QStringLiteral("第 %1 行是分隔线或标题行，不能%2").arg(row).arg(op == QStringLiteral("click") ? QStringLiteral("点击") : QStringLiteral("展开")));
        if (it.disabled)
            return MenuOperateErr(QStringLiteral("菜单项「%1」已禁用").arg(it.title));
        if (op == QStringLiteral("open") || (op == QStringLiteral("click") && !it.children.isEmpty())) {
            if (it.children.isEmpty())
                return MenuOperateErr(QStringLiteral("菜单项「%1」不是子菜单").arg(it.title));
            if (op == QStringLiteral("click") && buttonRaw != QStringLiteral("row") && buttonRaw != QStringLiteral("行") && buttonRaw != QStringLiteral("行体") && !buttonRaw.isEmpty())
                return MenuOperateErr(QStringLiteral("子菜单项没有行内编辑/删除按钮"));
            targetPanel->m_hover = row;
            targetPanel->OpenSub(row);
            targetPanel->update();
            QJsonObject r;
            r.insert(QStringLiteral("ok"), true);
            r.insert(QStringLiteral("已展开"), true);
            r.insert(QStringLiteral("标题"), it.title);
            if (op == QStringLiteral("click"))
                r.insert(QStringLiteral("说明"), QStringLiteral("目标是子菜单，已展开；请带完整子项路径继续点击"));
            r.insert(QStringLiteral("菜单"), ActiveProbeJson());
            return r;
        }
        /* op == click：行体 / 行内编辑 / 行内删除（删除首击进确认态，再击真删） */
        int kind = 0;   /* 0=行体 1=编辑 2=删除 */
        if (buttonRaw.isEmpty() || buttonRaw == QStringLiteral("row") || buttonRaw == QStringLiteral("行") ||
            buttonRaw == QStringLiteral("行体")) {
            kind = 0;
        } else if (buttonRaw == QStringLiteral("edit") || buttonRaw == QStringLiteral("编辑")) {
            kind = 1;
        } else if (buttonRaw == QStringLiteral("delete") || buttonRaw == QStringLiteral("del") ||
                   buttonRaw == QStringLiteral("删除")) {
            kind = 2;
        } else {
            return MenuOperateErr(QStringLiteral("不认识的按钮「%1」（可用: row / edit / delete）").arg(buttonRaw));
        }
        QString btnName = QStringLiteral("row");
        int cmd = it.id;
        if (kind == 1) {
            if (!it.editBtn)
                return MenuOperateErr(QStringLiteral("菜单项「%1」没有行内编辑按钮").arg(it.title));
            btnName = QStringLiteral("edit");
            cmd = it.editId;
        } else if (kind == 2) {
            if (!it.delBtn)
                return MenuOperateErr(QStringLiteral("菜单项「%1」没有行内删除按钮").arg(it.title));
            if (targetPanel->m_delConfirmRow != row) {
                targetPanel->m_delConfirmRow = row;
                targetPanel->update();
                QJsonObject r;
                r.insert(QStringLiteral("ok"), true);
                r.insert(QStringLiteral("确认中"), true);
                r.insert(QStringLiteral("标题"), it.title);
                r.insert(QStringLiteral("说明"), QStringLiteral("删除保护：再对同一行执行一次 button=delete 才会真正删除"));
                r.insert(QStringLiteral("菜单"), ActiveProbeJson());
                return r;
            }
            btnName = QStringLiteral("delete");
            cmd = it.delId;
        }
        const auto cb = root->onActivate;   /* std::function 拷贝：close 后 root 可能已投递 deleteLater */
        QPointer<XjsMenu> guard(root);
        if (guard) guard->close();
        if (cb) cb(cmd);
        QJsonObject r;
        r.insert(QStringLiteral("ok"), true);
        r.insert(QStringLiteral("已点击"), true);
        r.insert(QStringLiteral("标题"), it.title);
        r.insert(QStringLiteral("按钮"), btnName);
        r.insert(QStringLiteral("命令"), cmd);
        return r;
    }

    /* ---------- Qt QMenu 原生弹层（「原生右键菜单」回退菜单、插件自己的 QMenu） ---------- */
    if (QMenu* root = ActiveQMenu()) {
        QPointer<QMenu> guard(root);
        QMenu* cur = root;
        QAction* act = nullptr;
        QMenu* targetMenu = nullptr;
        for (int level = 0; level < path.size(); ++level) {
            const MenuPathElem& pe = path.at(level);
            QString rerr;
            QAction* a = nullptr;
            const int hit = ResolveQMenuRow(cur, pe, &a, &rerr);
            if (hit < 0 || !a)
                return MenuOperateErr(QStringLiteral("第 %1 级：%2").arg(level + 1).arg(rerr.isEmpty() ? QStringLiteral("找不到菜单项") : rerr));
            if (level == path.size() - 1) {
                act = a;
                targetMenu = cur;
                break;
            }
            if (a->isSeparator())
                return MenuOperateErr(QStringLiteral("第 %1 级是分隔线，不能展开子菜单").arg(level + 1));
            if (!a->isEnabled())
                return MenuOperateErr(QStringLiteral("路径第 %1 级「%2」已禁用，不能展开子菜单").arg(level + 1).arg(QMenuActionTitle(a)));
            if (!a->menu())
                return MenuOperateErr(QStringLiteral("路径第 %1 级「%2」不是子菜单").arg(level + 1).arg(QMenuActionTitle(a)));
            cur = a->menu();
        }
        if (!act || !targetMenu || !guard)
            return MenuOperateErr(QStringLiteral("内部错误：Qt 菜单目标项定位失败"));
        const QString title = QMenuActionTitle(act);
        if (act->isSeparator())
            return MenuOperateErr(QStringLiteral("该行是分隔线，不能操作"));
        if (!act->isEnabled())
            return MenuOperateErr(QStringLiteral("菜单项「%1」已禁用").arg(title));
        auto openSub = [&]() -> bool {
            if (!act->menu()) return false;
            if (!targetMenu->isVisible()) return false;
            targetMenu->setActiveAction(act);
            QMenu* sub = act->menu();
            if (!sub->isVisible()) {
                const QRect ar = targetMenu->actionGeometry(act);
                const QPoint pos = targetMenu->mapToGlobal(QPoint(targetMenu->width(), ar.top()));
                sub->popup(pos);
            }
            return true;
        };
        if (op == QStringLiteral("hover")) {
            if (targetMenu->isVisible()) targetMenu->setActiveAction(act);
            QJsonObject r;
            r.insert(QStringLiteral("ok"), true);
            r.insert(QStringLiteral("标题"), title);
            r.insert(QStringLiteral("菜单"), ActiveProbeJson());
            return r;
        }
        if (op == QStringLiteral("open") || (op == QStringLiteral("click") && act->menu())) {
            if (!act->menu())
                return MenuOperateErr(QStringLiteral("菜单项「%1」不是子菜单").arg(title));
            if (!openSub())
                return MenuOperateErr(QStringLiteral("子菜单「%1」当前未展开，无法操作；Qt 菜单可直接用完整叶子路径点击").arg(title));
            QJsonObject r;
            r.insert(QStringLiteral("ok"), true);
            r.insert(QStringLiteral("已展开"), true);
            r.insert(QStringLiteral("标题"), title);
            r.insert(QStringLiteral("菜单"), ActiveProbeJson());
            return r;
        }
        if (!buttonRaw.isEmpty() && buttonRaw != QStringLiteral("row") && buttonRaw != QStringLiteral("行") &&
            buttonRaw != QStringLiteral("行体"))
            return MenuOperateErr(QStringLiteral("Qt 菜单没有行内编辑/删除按钮"));
        if (act->menu()) {
            /* 叶子点击落到这里时 act->menu() 不可能是真，上面分支已处理；保持防御不再处理 */
            return MenuOperateErr(QStringLiteral("菜单项「%1」是子菜单，请指定子项路径").arg(title));
        }
        bool isInt = false;
        const int cmd = act->data().toInt(&isInt);
        guard->close();
        act->trigger();
        QJsonObject r;
        r.insert(QStringLiteral("ok"), true);
        r.insert(QStringLiteral("已点击"), true);
        r.insert(QStringLiteral("标题"), title);
        r.insert(QStringLiteral("按钮"), QStringLiteral("row"));
        if (isInt && cmd != 0) r.insert(QStringLiteral("命令"), cmd);
        return r;
    }
    return MenuOperateErr(QStringLiteral("当前没有打开的菜单"));
}

void XjsMenu::EnableFilter(bool on) {
    XjsMenu* r = Root();
    r->m_filterOn = on;
    r->m_filter.clear();
    if (on) r->setAttribute(Qt::WA_InputMethodEnabled, true);
    r->ApplyFilter();
    r->BuildLayout();
}

void XjsMenu::SetFilterText(const QString& text) {
    XjsMenu* r = Root();
    r->m_filter = text;
    r->ApplyFilter();
    r->BuildLayout();
    r->PlaceAtAnchor();
    r->update();
}

void XjsMenu::ApplyFilter() {
    CloseSub();
    m_items.clear();
    m_hover = -1;
    m_kbSel = -1;
    m_mouseRow = -1;
    const QString f = m_filter.trimmed().toLower();
    if (!m_filterOn || f.isEmpty()) {
        m_items = m_allItems;
        return;
    }
    for (const auto& it : m_allItems) {
        if (it.sep) continue;
        if (it.header) continue;   /* 过滤时不摆分组标题 */
        const QString hay = it.title + QLatin1Char('\n') + it.sub + QLatin1Char('\n') + it.keys;
        if (hay.toLower().contains(f)) m_items.push_back(it);
    }
    if (m_items.isEmpty()) {
        MenuItem none;
        none.title = QStringLiteral("没有匹配的条件");
        none.header = true;
        m_items.push_back(none);
    }
    for (int i = 0; i < m_items.size(); ++i) {
        if (!m_items[i].sep && !m_items[i].header && !m_items[i].disabled) { m_hover = i; break; }
    }
}

void XjsMenu::PlaceAtAnchor() {
    /* 根面板定位：只按自身内容与工作区夹紧；子菜单展开/收起不参与、不重排。 */
    qreal totalH = m_contentH;
    QPoint pos = m_anchor;
    if (const QScreen* sc = QGuiApplication::screenAt(m_anchor)) {
        const QRect avail = sc->availableGeometry();
        const qreal maxH = qMax<qreal>(kMenuRowH, avail.height() - 8);
        totalH = qMin(totalH, maxH);
        m_viewH = qMax<qreal>(kMenuRowH, totalH);
        m_rootH = qCeil(m_viewH);
        ScrollPane(m_scroll);
        resize(qCeil(m_rootW * m_zoom), qCeil(m_viewH * m_zoom));
        if (pos.y() + height() > avail.bottom()) pos.setY(avail.bottom() - height());
        if (pos.x() + width() > avail.right()) pos.setX(avail.right() - width());
        pos.setX(qMax(avail.left(), pos.x()));
        pos.setY(qMax(avail.top(), pos.y()));
    } else {
        m_viewH = qMax<qreal>(kMenuRowH, totalH);
        m_rootH = qCeil(m_viewH);
        ScrollPane(m_scroll);
        resize(qCeil(m_rootW * m_zoom), qCeil(m_viewH * m_zoom));
    }
    move(pos);
}

void XjsMenu::FitPlaceChild(XjsMenu* child, int row) {
    if (!child) return;
    const qreal z = child->m_zoom > 0 ? child->m_zoom : 1.0;
    const QPoint po = mapToGlobal(QPoint(0, 0));
    const QPointF rowTopGlobal(po.x(), po.y() + (m_y[row] - m_scroll) * m_zoom);
    qreal cw = qCeil(child->m_rootW * z);
    qreal availH = 100000.0;
    QRect avail;
    const QScreen* sc = QGuiApplication::screenAt(rowTopGlobal.toPoint());
    if (!sc) sc = QGuiApplication::primaryScreen();
    if (sc) avail = sc->availableGeometry();
    if (sc) availH = qMax<qreal>(kMenuRowH, avail.height() - 8);
    child->m_viewH = qMax<qreal>(kMenuRowH, qMin(child->m_contentH, availH));
    child->m_rootH = qCeil(child->m_viewH);
    child->ScrollPane(0);
    child->resize(qCeil(cw), qCeil(child->m_viewH * z));
    const qreal ch = child->height();
    qreal x = po.x() + width();   /* 默认贴父面板右侧 */
    if (sc) {
        if (x + cw > avail.right()) {
            const qreal leftX = po.x() - cw;   /* 右侧不够 → 翻到父面板左侧 */
            if (leftX >= avail.left()) x = leftX;
            else x = qMax<qreal>(avail.left(), qMin(x, avail.right() - cw));
        }
        x = qMax<qreal>(avail.left(), x);
    }
    qreal y = rowTopGlobal.y();   /* 顶端对齐父项行 */
    if (sc) {
        if (y + ch > avail.bottom()) y = avail.bottom() - ch;
        if (y < avail.top()) y = avail.top();
    }
    child->move(qRound(x), qRound(y));
}

qreal XjsMenu::MaxScroll() const {
    return qMax<qreal>(0, m_contentH - m_viewH);
}

void XjsMenu::ScrollPane(qreal v) {
    m_scroll = qBound<qreal>(0, v, MaxScroll());
}

void XjsMenu::SbGeom(QRectF* track, QRectF* thumb) const {
    const qreal sbW = 8;
    *track = QRectF(m_rootW - sbW - 4, 4, sbW, qMax<qreal>(0, m_viewH - 8));
    *thumb = QRectF();
    const qreal maxS = MaxScroll();
    if (maxS <= 0) return;
    const qreal trackH = track->height();
    const qreal thumbH = qMax<qreal>(24, trackH * (m_viewH / qMax<qreal>(1, m_contentH)));
    const qreal travel = qMax<qreal>(0, trackH - thumbH);
    const qreal ty = track->top() + travel * (m_scroll / maxS);
    *thumb = QRectF(track->left(), ty, track->width(), qMin(thumbH, trackH));
}

int XjsMenu::SbHit(const QPointF& pt) const {
    if (MaxScroll() <= 0) return 0;
    QRectF tr, th;
    SbGeom(&tr, &th);
    if (th.contains(pt)) return 1;          /* thumb */
    if (tr.contains(pt)) return 2;          /* 轨道空白（吞掉，不翻页） */
    return 0;
}

void XjsMenu::EnsureVisible(int row) {
    if (row < 0 || row + 1 >= m_y.size()) return;
    const qreal top = m_y[row] - m_scroll;
    const qreal bot = m_y[row + 1] - m_scroll;
    if (top < 0) ScrollPane(m_y[row]);
    else if (bot > m_viewH) ScrollPane(m_y[row + 1] - m_viewH);
}

void XjsMenu::BuildLayout() {
    m_hasIcon = PanelHasIcon(m_items);
    m_delConfirmRow = -1;   /* 重开/过滤后不残留上一次的删除确认态（参照 XjsPopup 打开复位） */
    m_y.clear();
    m_y.append(kMenuPad);
    for (const auto& it : m_items) m_y.append(m_y.back() + RowH(it));
    m_contentH = m_y.back() + kMenuPad;
    m_scroll = 0;
    m_viewH = m_contentH;
    m_rootH = qCeil(m_viewH);
    /* 根面板：内容比拍板宽更宽的（超长标题）→ 按内容放宽（现有版根宽由调用方拍板）；
       子面板宽已在构造时按内容夹进 [kMenuSubMinW, kMenuSubMaxPanelW]。 */
    if (Root() == this) {
        const qreal fit = ItemsWidth(m_items, m_hasIcon);
        if (fit > m_rootW) m_rootW = fit;
        m_rootW = qCeil(m_rootW);
    }
    resize(qCeil(m_rootW * m_zoom), qCeil(m_viewH * m_zoom));
}

int XjsMenu::RowAt(qreal y) const {
    if (y < 0 || y >= m_viewH) return -1;
    if (m_y.size() < 2) return -1;
    const qreal yc = y + m_scroll;
    for (int i = 0; i + 1 < m_y.size(); ++i) {
        if (yc >= m_y[i] && yc < m_y[i + 1]) {
            const MenuItem& it = m_items[i];
            if (it.sep || it.header) return -1;
            return i;
        }
    }
    return -1;
}

void XjsMenu::ClearTopmost() {
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(winId());
    if (hwnd) SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                           SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
#endif
}

void XjsMenu::OpenSub(int row) {
    if (row < 0 || row >= m_items.size() || m_items[row].children.isEmpty()) return;
    if (m_items[row].disabled) return;
    if (m_openSub == row && m_child && m_child->isVisible()) return;
    CloseSub();
    m_openSub = row;
    XjsMenu* child = new XjsMenu(this, m_items[row].children);
    m_child = child;
    child->m_topmost = Root()->m_topmost;
    child->m_hover = -1;
    child->m_kbSel = FirstCheckedRow(child->m_items);   /* 子面板游标从 ✓ 当前项起走 */
    child->m_mouseRow = -1;
    FitPlaceChild(child, row);
    if (child->m_kbSel >= 0) child->EnsureVisible(child->m_kbSel);
    child->show();
    child->raise();
    if (!Root()->m_topmost) child->ClearTopmost();
    update();
}

void XjsMenu::CloseSub() {
    if (!m_child) {
        m_openSub = -1;
        return;
    }
    XjsMenu* c = m_child.data();
    m_child = nullptr;
    m_openSub = -1;
    /* 正在拖拽的面板若在被关闭的子树里，清掉拖拽态 */
    XjsMenu* r = Root();
    for (XjsMenu* d = c; d; d = d->m_child.data()) {
        if (r->m_sbDragPanel == d) {
            d->m_sbDrag = false;
            r->m_sbDragPanel = nullptr;
        }
    }
    c->CloseSub();
    c->hide();
    c->deleteLater();
    update();
}

void XjsMenu::CloseAll() {
    XjsMenu* r = Root();
    r->CloseSub();
    r->close();
}

int XjsMenu::Step(int from, int d) const {
    int i = (from < 0) ? (d > 0 ? 0 : m_items.size() - 1) : from + d;
    for (; i >= 0 && i < m_items.size(); i += d)
        if (!m_items[i].sep && !m_items[i].header && !m_items[i].disabled) return i;
    return -1;
}

XjsMenu* XjsMenu::Show(QWidget* owner, const QPoint& anchorGlobal,
                       const QVector<MenuItem>& items, qreal widthDip) {
    const bool topmost = s_nextTopmost;
    s_nextTopmost = true;
    auto* m = new XjsMenu(owner, items, widthDip);
    m->m_anchor = anchorGlobal;
    m->m_topmost = topmost;
    m->m_kbSel = FirstCheckedRow(m->m_items);   /* 键盘游标开局落在 ✓ 当前项（hover 仍 -1 不亮） */
    m->PlaceAtAnchor();
    g_activeMenu = m;
    if (!topmost) m->setAttribute(Qt::WA_ShowWithoutActivating, true);
    m->show();
    if (topmost) {
        m->raise();
        m->activateWindow();
        m->setFocus(Qt::PopupFocusReason);
    }
#ifdef Q_OS_WIN
    else {
        /* Qt::Popup 在 Windows 原生带 WS_EX_TOPMOST；只去掉 Qt flag 不够，
           这里直接清原生置顶位，MCP 右键菜单不再压前台游戏/别的应用。 */
        m->ClearTopmost();
    }
#endif
    return m;
}

void XjsMenu::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.scale(m_zoom, m_zoom);   /* 面板内部逻辑坐标；实际窗口尺寸 = 逻辑 × zoom */
    /* 菜单文案按所属窗口语言解析（owner 由宿主/设置窗写入 xjsLanguage 属性）。 */
    std::unique_ptr<LangScope> langScope;
    const QString lang = m_owner ? m_owner->property("xjsLanguage").toString() : QString();
    if (!lang.isEmpty()) langScope = std::make_unique<LangScope>(lang);
    const Skin& s = App::Get().skin;

    /* 面板底：现有版 HwndRT 无逐像素 alpha，menu-bg 强制不透明 */
    QColor bg = s.menuBg;
    bg.setAlphaF(1.0);
    const qreal panelW = m_rootW;
    const qreal panelH = m_viewH;
    p.setPen(QPen(s.borderStrong, 1.0));
    p.setBrush(bg);
    p.drawRoundedRect(QRectF(0.5, 0.5, panelW - 1, panelH - 1), kMenuPanelRadius, kMenuPanelRadius);

    const QFont ft = App::Get().UiFont(kFontMenu, QFont::Normal);
    const QFont fs = App::Get().UiFont(kFontTiny, QFont::Normal);
    const QFontMetricsF ms(fs);

    auto drawRow = [&](const MenuItem& it, qreal x0, qreal x1, qreal y0, qreal y1,
                       bool hovered, bool panelHasIcon, bool confirming) {
        if (it.sep) {
            p.setPen(QPen(s.border, 1.0));
            p.drawLine(QPointF(x0 + 6, (y0 + y1) / 2), QPointF(x1 - 6, (y0 + y1) / 2));
            return;
        }
        if (hovered && !it.disabled && !it.header) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.rowHover);
            p.drawRoundedRect(QRectF(x0, y0 + 2, x1 - x0, y1 - y0 - 4), kMenuRowRadius, kMenuRowRadius);
        }
        if (it.header) {
            qreal trRight = x1 - 10;
            if (!it.sub.isEmpty()) {
                const qreal kw = qMin(ms.horizontalAdvance(it.sub), qreal(kMenuSubMaxW));
                DrawEllText(p, it.sub, QRectF(x0 + 12, y0, trRight - kw - 4, y1 - y0), fs,
                            s.textFaint, Qt::AlignRight | Qt::AlignVCenter);
                trRight -= kw + 12;
            }
            DrawEllText(p, it.title, QRectF(x0 + 12, y0, trRight - (x0 + 12), y1 - y0), fs,
                        s.textFaint, Qt::AlignLeft);
            return;
        }

        const qreal tx = x0 + RowIndent(it, panelHasIcon);
        if (it.checked) {
            p.setPen(QPen(s.accent, 1.8));
            const qreal cy = (y0 + y1) / 2, r = 3.4;
            const qreal cx = CheckAtTail(it)
                ? x1 - (RowTail(it) - kMenuCheckTail) - kMenuCheckTail / 2.0
                : x0 + kMenuCheckX;
            p.drawLine(QPointF(cx - r, cy), QPointF(cx - r * 0.2, cy + r * 0.8));
            p.drawLine(QPointF(cx - r * 0.2, cy + r * 0.8), QPointF(cx + r * 0.9, cy - r * 0.7));
        }
        if (!it.iconPix.isNull()) {
            const qreal isz = 16, cy = (y0 + y1) / 2;
            p.save();
            /* 32px 缓存缩到 16 DIP 槽位：开平滑缩放，否则小图标边缘发锯齿 */
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            if (it.disabled) p.setOpacity(0.45);
            p.drawPixmap(QRectF(x0 + kMenuIconX - isz / 2, cy - isz / 2, isz, isz),
                         it.iconPix, QRectF(it.iconPix.rect()));
            p.restore();
        } else if (it.icon != MenuIcon::None) {
            QColor ic = s.text;
            ic.setAlphaF(ic.alphaF() * 0.7f);
            DrawIcon(p, it.icon, x0 + kMenuIconX, (y0 + y1) / 2, it.disabled ? s.textDim : ic);
        }
        const bool hasChildren = !it.children.isEmpty();
        const bool hasKb = !it.sub.isEmpty() && !hasChildren;
        const QColor tc = it.disabled ? s.textDim : s.text;
        qreal trRight = x1 - RowTail(it);
        qreal kbW = 0;
        if (hasKb) {
            kbW = qMin(ms.horizontalAdvance(it.sub), qreal(kMenuSubMaxW));
            const qreal rowW = trRight - tx;
            if (kbW > rowW * 0.6) kbW = rowW * 0.6;
        }
        const qreal titleW = qMax<qreal>(0, trRight - tx - (hasKb ? kbW + 12 : 0));
        DrawEllText(p, it.title, QRectF(tx, y0, titleW, y1 - y0), ft, tc, Qt::AlignLeft);
        if (hasKb) {
            const QString fit = FitText(ms, it.sub, kbW);
            DrawEllText(p, fit, QRectF(tx, y0, trRight - tx, y1 - y0), fs, s.textDim, Qt::AlignRight);
        }
        if (hasChildren) {
            const qreal cx = x1 - 12, cy = (y0 + y1) / 2;
            p.setPen(QPen(hovered && !it.disabled ? s.text : s.textFaint, 1.4));
            p.drawLine(QPointF(cx - 2.5, cy - 4), QPointF(cx + 2, cy));
            p.drawLine(QPointF(cx + 2, cy), QPointF(cx - 2.5, cy + 4));
        }
        if (it.editBtn || it.delBtn) {
            /* 自定义模式尾部 ✎/✕（渲染与命中共用 TailGeom；行悬停染色，确认态换成红药丸） */
            qreal eCx = 0, dCx = 0;
            QRectF pill;
            TailGeom(panelW, confirming, &eCx, &dCx, &pill);
            const qreal cy = (y0 + y1) / 2;
            if (it.editBtn) {
                /* 照参照 .mode-edit 的 24 单位铅笔轮廓 ×0.5（顶部圆弧用两段弦近似） */
                p.save();
                p.setPen(QPen(hovered ? s.accent : s.textDim, 1.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.setBrush(Qt::NoBrush);
                auto P24 = [&](qreal x, qreal y) {
                    return QPointF(eCx + (x - 12) * 0.5, cy + (y - 12) * 0.5);
                };
                const QPointF pp[] = {P24(17, 3), P24(21, 3), P24(21, 7), P24(7.5, 20.5),
                                      P24(2, 22), P24(3.5, 16.5), P24(17, 3)};
                for (int k = 0; k < 6; ++k) p.drawLine(pp[k], pp[k + 1]);
                p.restore();
            }
            if (it.delBtn && confirming) {
                /* 确认态：红色"确定删除"药丸（同参照 .mode-del.confirm） */
                const QRectF pr(pill.left(), cy - 11, pill.width(), 22);
                p.setPen(Qt::NoPen);
                p.setBrush(s.err);
                p.drawRoundedRect(pr, 6, 6);
                DrawEllText(p, Tr(QStringLiteral("模式对话框.确定删除")), pr,
                            App::Get().UiFont(kFontTiny, QFont::Normal), QColor(255, 255, 255),
                            Qt::AlignHCenter);
            } else if (it.delBtn) {
                const qreal u = 3.0;
                p.save();
                p.setPen(QPen(hovered ? s.err : s.textDim, 1.25, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(QPointF(dCx - u, cy - u), QPointF(dCx + u, cy + u));
                p.drawLine(QPointF(dCx + u, cy - u), QPointF(dCx - u, cy + u));
                p.restore();
            }
        }
    };

    p.save();
    p.setClipRect(QRectF(0, 0, panelW, panelH));
    for (int i = 0; i < m_items.size(); ++i) {
        drawRow(m_items[i], kMenuPad, panelW - kMenuPad,
                m_y[i] - m_scroll, m_y[i + 1] - m_scroll,
                i == m_hover, m_hasIcon, m_delConfirmRow == i);
    }
    p.restore();
    /* 滚动条（内容高于视口才有；thumb 悬停/拖拽提亮一档） */
    QRectF tr, th;
    SbGeom(&tr, &th);
    if (th.width() > 0 && th.height() > 0) {
        const bool lit = m_sbDrag || m_sbHover == 1;
        p.setPen(Qt::NoPen);
        p.setBrush(lit ? s.textDim : s.borderStrong);
        p.drawRoundedRect(th, 4, 4);
    }
}

void XjsMenu::HandleMouseMove(const QPointF& g) {
    XjsMenu* root = Root();
    /* 拖 thumb：按下点相对 thumb 顶缘的偏移保持不变，跟手滚（松开才触发命令的既定例外） */
    if (root->m_sbDragPanel) {
        XjsMenu* dp = root->m_sbDragPanel.data();
        if (dp && dp->m_sbDrag && dp->isVisible()) {
            const QPointF pt = dp->LocalLogical(g);
            QRectF tr, th;
            dp->SbGeom(&tr, &th);
            const qreal travel = qMax<qreal>(1, tr.height() - th.height());
            const qreal r = (pt.y() - dp->m_sbGrab - tr.top()) / travel;
            dp->ScrollPane(r * dp->MaxScroll());
            dp->update();
            return;
        }
        if (dp) dp->m_sbDrag = false;
        root->m_sbDragPanel = nullptr;
    }
    XjsMenu* p = PanelAtGlobal(g);
    if (!p) {
        const QVector<XjsMenu*> ch = root->Chain();
        for (XjsMenu* q : ch) {
            bool chg = false;
            if (q->m_hover != -1) { q->m_hover = -1; chg = true; }
            if (q->m_sbHover) { q->m_sbHover = 0; chg = true; }
            if (chg) q->update();
        }
        return;
    }
    const QPointF pt = p->LocalLogical(g);
    const QVector<XjsMenu*> ch = root->Chain();
    const int pi = ch.indexOf(p);
    /* 非当前面板清掉悬停/滚动条热态（祖先保持父项高亮，指向更深的面板清行悬停） */
    for (int i = 0; i < ch.size(); ++i) {
        XjsMenu* q = ch.at(i);
        if (q == p) continue;
        bool chg = false;
        if (q->m_sbHover) { q->m_sbHover = 0; chg = true; }
        if (i > pi && q->m_hover != -1) { q->m_hover = -1; chg = true; }
        if (chg) q->update();
    }
    const int sb = p->SbHit(pt);
    const int lit = (sb == 1) ? 1 : 0;
    if (lit != p->m_sbHover) { p->m_sbHover = lit; p->update(); }
    if (sb) return;   /* 指针在条上：不抢行悬停、不联动子菜单 */
    const int h = p->RowAt(pt.y());
    /* 指针换行才交还导航权（同一行内抖动/重发不抢键盘游标，参照 mouseRow 口径） */
    if (h != p->m_mouseRow) {
        p->m_mouseRow = h;
        p->m_kbSel = -1;
    }
    if (h != p->m_hover) { p->m_hover = h; p->update(); }
    /* 标准级联：移到带 children 的项=展开子面板，移到别的可点行=收起；与当前展开同项则保持 */
    if (h >= 0) {
        const MenuItem& it = p->m_items.at(h);
        if (!it.disabled && !it.children.isEmpty()) {
            if (p->m_openSub != h || !p->m_child || !p->m_child->isVisible()) p->OpenSub(h);
        } else if (p->m_child) {
            p->CloseSub();
        }
    }
}

void XjsMenu::HandleMousePress(Qt::MouseButton btn, const QPointF& g, Qt::KeyboardModifiers mods) {
    (void)mods;
    XjsMenu* root = Root();
    XjsMenu* p = PanelAtGlobal(g);
    if (!p) {
        /* 点外按下 = 收菜单（参照 LL 钩子点外关闭）。
           左键这一击由 ForwardOutsideClick 补发，必须压住 Qt 自己的补投：Qt 关弹层时按
           ReplayMousePressOutsidePopup（Windows/Linux 默认开）会再把同一个按下投递给落点窗口，
           两次按下让列表把第二下当成“已选行的慢速二击”，一松手就落进行内重命名。
           notify 在派发每条鼠标事件前都会清 WA_NoMouseReplay，所以只能在 close 前现设。 */
        if (btn == Qt::LeftButton) root->setAttribute(Qt::WA_NoMouseReplay, true);
        root->close();
        if (btn == Qt::LeftButton) ForwardOutsideClick(root->m_owner, g, btn, mods);
        return;
    }
    const QPointF pt = p->LocalLogical(g);
    if (btn == Qt::RightButton) {
        /* 右键按下只高亮落点行（参照 WM_RBUTTONDOWN）：复制命令等松开才触发 */
        if (root->m_child && root->m_child->isVisible()) return;
        const int h = p->RowAt(pt.y());
        if (h != p->m_mouseRow) {
            p->m_mouseRow = h;
            p->m_kbSel = -1;
            if (h != p->m_hover) { p->m_hover = h; p->update(); }
        }
        return;
    }
    if (btn != Qt::LeftButton) return;
    /* 松开才触发口径（参照 WM_LBUTTONUP）：按下只负责滚动条取捕获，行命令在松开落点执行；
       滚轮/滚动条 thumb 拖动是"按下即跟手"的既定例外。 */
    const int sb = p->SbHit(pt);
    if (sb) {
        /* thumb：取捕获跟手；轨道空白：整条吞掉（菜单里不做翻页） */
        if (sb == 1) {
            p->m_sbDrag = true;
            root->m_sbDragPanel = p;
            QRectF tr, th;
            p->SbGeom(&tr, &th);
            p->m_sbGrab = pt.y() - th.top();
            p->update();
        }
        return;
    }
}

void XjsMenu::HandleMouseRelease(Qt::MouseButton btn, const QPointF& g) {
    XjsMenu* root = Root();
    if (btn == Qt::LeftButton && root->m_sbDragPanel) {
        XjsMenu* dp = root->m_sbDragPanel.data();
        if (dp) { dp->m_sbDrag = false; dp->update(); }
        root->m_sbDragPanel = nullptr;
        return;
    }
    XjsMenu* p = PanelAtGlobal(g);
    if (!p) return;
    const QPointF pt = p->LocalLogical(g);
    if (p->SbHit(pt)) return;
    const int row = p->RowAt(pt.y());
    if (row < 0) return;   /* 点面板空白/分隔线/标题：菜单保持（参照 WM_LBUTTONUP 行不命中不关） */
    const MenuItem& it = p->m_items.at(row);
    if (it.disabled) return;
    if (btn == Qt::RightButton) {
        /* 右键松开 = 复制型条目（参照 WM_RBUTTONUP：子面板展开期无动作；非复制行菜单保持） */
        if (root->m_child && root->m_child->isVisible()) return;
        const auto cb = root->onItemCopy;
        if (!cb) return;
        if (!it.copyable || it.title.isEmpty() || it.sep || it.header) return;
        const QString text = it.title;
        root->close();
        cb(text);
        return;
    }
    if (btn != Qt::LeftButton) return;
    if (!it.children.isEmpty()) { p->OpenSub(row); return; }   /* 父项：只展开子菜单，不关闭 */
    const auto cb = root->onActivate;
    if (it.editBtn || it.delBtn) {
        /* 尾部按钮命中 = 与渲染同源的 TailGeom 派生 22px 方框（参照 XjsPopup 命中口径）。
           ✕ 首击原地进确认态且菜单保持；再击同一行 ✕ 才真删并关菜单。 */
        const bool confirming = (p->m_delConfirmRow == row);
        qreal eCx = 0, dCx = 0;
        QRectF pill;
        TailGeom(p->m_rootW, confirming, &eCx, &dCx, &pill);
        const bool hitDel = it.delBtn &&
            ((confirming && pt.x() >= pill.left() && pt.x() < pill.right()) ||
             (!confirming && pt.x() >= dCx - 11 && pt.x() < dCx + 11));
        if (hitDel) {
            if (confirming) {
                const int id = it.delId;
                root->close();
                if (cb) cb(id);
            } else {
                p->m_delConfirmRow = row;   /* 首击：变红确认，菜单不关 */
                p->update();
            }
            return;
        }
        if (it.editBtn && pt.x() >= eCx - 11 && pt.x() < eCx + 11) {
            const int id = it.editId;
            root->close();
            if (cb) cb(id);
            return;
        }
    }
    const int id = it.id;
    root->close();
    if (cb) cb(id);
}

void XjsMenu::HandleWheel(int deltaY, const QPointF& g) {
    XjsMenu* p = PanelAtGlobal(g);
    if (!p) p = Root();
    const qreal step = kMenuRowH * 3.0 * (deltaY > 0 ? -1.0 : 1.0);
    p->ScrollPane(p->m_scroll + step);
    p->update();
}

void XjsMenu::HandleKeyPress(QKeyEvent* ev) {
    XjsMenu* root = Root();
    XjsMenu* active = root->Deepest();
    const int key = ev->key();
    /* F3 再按一次 = 收起菜单（与搜索框 F3 互开互关）；收起落在松开那一下（参照 XjsPopupOnKey） */
    if (key == Qt::Key_F3) { ev->accept(); return; }
    if (key == Qt::Key_Escape) {
        /* 子面板展开期 Esc 先收当前这级子菜单、菜单保持（参照 XjsPopupOnKey 的 ESC 分支） */
        if (active != root && active->m_parentPanel) active->m_parentPanel->CloseSub();
        else root->close();
        ev->accept();
        return;
    }
    if (active == root && root->m_filterOn &&
        !(ev->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        if (key == Qt::Key_Backspace) {
            if (!root->m_filter.isEmpty()) {
                root->m_filter.chop(1);
                root->ApplyFilter();
                root->BuildLayout();
                root->PlaceAtAnchor();
                root->update();
                if (const auto cb = root->onFilterChanged) cb(root->m_filter);
            }
            ev->accept();
            return;
        }
        const QString txt = ev->text();
        if (!txt.isEmpty() && txt.at(0).isPrint()) {
            if (txt == QStringLiteral("@")) { root->close(); ev->accept(); return; }
            root->m_filter += txt;
            root->ApplyFilter();
            root->BuildLayout();
            root->PlaceAtAnchor();
            root->update();
            if (const auto cb = root->onFilterChanged) cb(root->m_filter);
            ev->accept();
            return;
        }
    }
    if (key == Qt::Key_Left) {
        if (active != root && active->m_parentPanel) {
            active->m_parentPanel->CloseSub();
            ev->accept();
            return;
        }
    }
    if (key == Qt::Key_Right) {
        if (active->m_hover >= 0 && active->m_hover < active->m_items.size() &&
            !active->m_items.at(active->m_hover).children.isEmpty() &&
            !active->m_items.at(active->m_hover).disabled) {
            active->OpenSub(active->m_hover);
            /* 游标跟着进子面板第一项（参照 XjsPopupOnKey 的 VK_RIGHT 分支） */
            if (XjsMenu* c = active->m_child.data()) {
                for (int j = 0; j < c->m_items.size(); ++j) {
                    const MenuItem& ci = c->m_items.at(j);
                    if (!ci.sep && !ci.header && !ci.disabled) {
                        c->m_mouseRow = -1;
                        c->m_hover = j;
                        c->m_kbSel = j;
                        c->EnsureVisible(j);
                        break;
                    }
                }
                c->update();
            }
            ev->accept();
            return;
        }
    }
    if (key == Qt::Key_Up || key == Qt::Key_Down) {
        const int d = (key == Qt::Key_Down) ? 1 : -1;
        /* 起点 = 键盘游标（未启用时才落到指针那一行；参照 XjsPopupOnKey 的 VK_UP/DOWN 分支） */
        const int from = active->m_kbSel >= 0 ? active->m_kbSel : active->m_hover;
        const int i = active->Step(from, d);
        active->m_kbSel = active->m_hover = i;
        if (i >= 0) { active->EnsureVisible(i); }
        active->update();
        ev->accept();
        return;
    }
    if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
        if (active->m_hover >= 0 && active->m_hover < active->m_items.size()) {
            const MenuItem it = active->m_items.at(active->m_hover);
            if (it.disabled) { ev->accept(); return; }
            if (!it.children.isEmpty()) {
                active->OpenSub(active->m_hover);
                ev->accept();
                return;
            }
            const auto cb = root->onActivate;
            const int id = it.id;
            root->close();
            if (cb) cb(id);
        }
        ev->accept();
        return;
    }
    QWidget::keyPressEvent(ev);
}

void XjsMenu::HandleKeyRelease(QKeyEvent* ev) {
    /* 命令键松开才触发：F3 收起（按下分支只吞掉，参照 XjsPopupTakeKey 的 up 分支） */
    if (ev->key() == Qt::Key_F3) { Root()->close(); ev->accept(); return; }
    QWidget::keyReleaseEvent(ev);
}

void XjsMenu::mouseMoveEvent(QMouseEvent* ev) {
    const QPointF g = ev->globalPosition();
    Root()->HandleMouseMove(g);
    ev->accept();
}

void XjsMenu::mousePressEvent(QMouseEvent* ev) {
    Root()->HandleMousePress(ev->button(), ev->globalPosition(), ev->modifiers());
    ev->accept();
}

void XjsMenu::mouseReleaseEvent(QMouseEvent* ev) {
    Root()->HandleMouseRelease(ev->button(), ev->globalPosition());
    ev->accept();
}

void XjsMenu::wheelEvent(QWheelEvent* ev) {
    Root()->HandleWheel(ev->angleDelta().y(), ev->globalPosition());
    ev->accept();
}

void XjsMenu::keyPressEvent(QKeyEvent* ev) {
    Root()->HandleKeyPress(ev);
}

void XjsMenu::keyReleaseEvent(QKeyEvent* ev) {
    Root()->HandleKeyRelease(ev);
}

void XjsMenu::inputMethodEvent(QInputMethodEvent* ev) {
    XjsMenu* r = Root();
    if (r != this || !r->m_filterOn || ev->commitString().isEmpty()) {
        QWidget::inputMethodEvent(ev);
        return;
    }
    r->m_filter += ev->commitString();
    r->ApplyFilter();
    r->BuildLayout();
    r->PlaceAtAnchor();
    r->update();
    if (const auto cb = r->onFilterChanged) cb(r->m_filter);
    ev->accept();
}

void XjsMenu::hideEvent(QHideEvent* ev) {
    if (Root() == this) {
        CloseSub();
        if (g_activeMenu == this) g_activeMenu = nullptr;
        if (const auto cb = onClosed) cb();
        /* 键盘唤起的菜单关掉后把焦点交回宿主（现有版菜单收起后按键继续打输入框） */
        if (m_owner) m_owner->setFocus(Qt::PopupFocusReason);
    }
    QWidget::hideEvent(ev);
}

} // namespace xjs