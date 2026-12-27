#include "xjs_list_input_overlay.h"

#include "xjs_app.h"
#include "xjs_dims.h"
#include "xjs_host_window.h"
#include "xjs_host_window_registry.h"
#include "xjs_skin.h"

#include <QAbstractItemView>
#include <QBoxLayout>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFocusEvent>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPainter>
#include <QPalette>
#include <QPolygonF>
#include <QRadioButton>
#include <QSet>
#include <QSignalBlocker>
#include <QSlider>

namespace {

/* 浮层子控件沿父链找到所属搜索窗，取本窗皮肤（不再取全局镜像，避免别窗换肤串色）。
   宿主窗未挂 Q_OBJECT（全仓禁 RTTI），不能 qobject_cast，按实例表判祖先关系。 */
const xjs::XjsHostWindow* OverlayHost(const QWidget* w) {
    for (xjs::XjsHostWindow* hw : xjs::HostWindowRegistry::Instance().All()) {
        if (!hw) continue;
        if (static_cast<const QWidget*>(hw) == w || hw->isAncestorOf(w)) return hw;
    }
    return nullptr;
}
const xjs::Skin& OverlaySkin(const QWidget* w) {
    if (const xjs::XjsHostWindow* hw = OverlayHost(w)) return hw->SkinColors();
    return xjs::App::Get().skin;
}

QString CssRgb(const QColor& c) {
    return QStringLiteral("rgb(%1,%2,%3)").arg(c.red()).arg(c.green()).arg(c.blue());
}

bool Truthy(const QString& v) {
    const QString s = v.trimmed().toLower();
    return s == QStringLiteral("1") || s == QStringLiteral("true") || s == QStringLiteral("on") ||
           s == QStringLiteral("yes");
}

/* 复选框/开关/单选：仍是原生 QCheckBox/QRadioButton (键盘/无障碍/信号原生)，只重画外观跟随皮肤 */
void PaintControlText(QPainter& p, const QRectF& area, const QString& text, const QColor& color) {
    if (text.isEmpty() || area.width() <= 1) return;
    const QFont f = xjs::App::Get().UiFont(xjs::dims::kFontRow, QFont::Normal);
    const QFontMetricsF fm(f);
    p.setFont(f);
    p.setPen(color);
    p.drawText(area, Qt::AlignVCenter | Qt::AlignLeft, fm.elidedText(text, Qt::ElideRight, area.width()));
}

class SkinCheck : public QCheckBox {
public:
    explicit SkinCheck(QWidget* parent) : QCheckBox(parent) {}
protected:
    /* 自绘后命中区仍是整块控件 (默认按样式 indicator+text 算, 无文字时只有左边一小条能点) */
    bool hitButton(const QPoint& pos) const override { return rect().contains(pos); }
    void paintEvent(QPaintEvent*) override {
        const xjs::Skin& sk = OverlaySkin(this);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const qreal side = 16.0;
        const QRectF box(1.5, (height() - side) / 2.0 + 0.5, side - 2.0, side - 2.0);
        const QColor border = isEnabled() ? sk.border : sk.borderStrong;
        p.setPen(QPen(border, 1.0));
        p.setBrush(sk.panel2);
        p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
        if (isChecked()) {
            p.setPen(Qt::NoPen);
            p.setBrush(isEnabled() ? sk.accent : sk.borderStrong);
            p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
            QPen cp(sk.bg1, 1.8);
            cp.setCapStyle(Qt::RoundCap);
            cp.setJoinStyle(Qt::RoundJoin);
            p.setPen(cp);
            QPolygonF tick;
            tick << QPointF(box.left() + 3.6, box.top() + 7.4)
                 << QPointF(box.left() + 6.6, box.top() + 10.6)
                 << QPointF(box.left() + 11.4, box.top() + 4.6);
            p.drawPolyline(tick);
        }
        const QColor tc = isEnabled() ? sk.text : sk.textDim;
        PaintControlText(p, QRectF(box.right() + 8, 0, width() - box.right() - 8, height()), text(), tc);
    }
};

class SkinToggle : public QCheckBox {
public:
    explicit SkinToggle(QWidget* parent) : QCheckBox(parent) {}
protected:
    bool hitButton(const QPoint& pos) const override { return rect().contains(pos); }
    void paintEvent(QPaintEvent*) override {
        const xjs::Skin& sk = OverlaySkin(this);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const qreal trackH = qMin<qreal>(qMax<qreal>(16.0, height() - 4.0), 24.0);
        const QRectF track(1.0, (height() - trackH) / 2.0, qMax<qreal>(28.0, width() - 2.0), trackH);
        const qreal rad = trackH / 2.0;
        p.setPen(Qt::NoPen);
        p.setBrush(isChecked() ? (isEnabled() ? sk.accent : sk.borderStrong) : sk.border);
        p.drawRoundedRect(track, rad, rad);
        const qreal kd = trackH - 6.0;
        const qreal kx = isChecked() ? track.right() - 3.0 - kd : track.left() + 3.0;
        p.setBrush(isEnabled() ? sk.bg1 : sk.textDim);
        p.drawEllipse(QRectF(kx, track.top() + 3.0, kd, kd));
        if (!text().isEmpty()) {
            const QColor tc = isEnabled() ? sk.text : sk.textDim;
            PaintControlText(p, QRectF(track.right() + 8, 0, width() - track.right() - 8, height()), text(), tc);
        }
    }
};

class SkinRadio : public QRadioButton {
public:
    explicit SkinRadio(QWidget* parent) : QRadioButton(parent) {}
protected:
    bool hitButton(const QPoint& pos) const override { return rect().contains(pos); }
    void paintEvent(QPaintEvent*) override {
        const xjs::Skin& sk = OverlaySkin(this);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const qreal side = 16.0;
        const QRectF dot(1.5, (height() - side) / 2.0 + 0.5, side - 2.0, side - 2.0);
        const QColor border = isEnabled() ? sk.border : sk.borderStrong;
        p.setPen(QPen(border, 1.0));
        p.setBrush(sk.panel2);
        p.drawEllipse(dot.adjusted(0.5, 0.5, -0.5, -0.5));
        if (isChecked()) {
            p.setPen(Qt::NoPen);
            p.setBrush(isEnabled() ? sk.accent : sk.borderStrong);
            p.drawEllipse(dot.adjusted(0.5, 0.5, -0.5, -0.5));
            p.setBrush(sk.bg1);
            p.drawEllipse(dot.adjusted(4.5, 4.5, -4.5, -4.5));
        }
        const QColor tc = isEnabled() ? sk.text : sk.textDim;
        PaintControlText(p, QRectF(dot.right() + 8, 0, width() - dot.right() - 8, height()), text(), tc);
    }
};

/* 下拉框：仍用原生 QComboBox (弹层/键盘/无障碍原生)，只在右侧补画皮肤色下拉箭头
   (QSS 重画后默认箭头会消失)。 */
class SkinCombo : public QComboBox {
public:
    explicit SkinCombo(QWidget* parent) : QComboBox(parent) {}
protected:
    void paintEvent(QPaintEvent* e) override {
        QComboBox::paintEvent(e);
        const xjs::Skin& sk = OverlaySkin(this);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const qreal cx = width() - 11.0;
        const qreal cy = height() / 2.0;
        p.setPen(Qt::NoPen);
        p.setBrush(isEnabled() ? sk.textDim : sk.border);
        QPolygonF tri;
        tri << QPointF(cx - 4.2, cy - 2.0) << QPointF(cx + 4.2, cy - 2.0) << QPointF(cx, cy + 2.8);
        p.drawPolygon(tri);
    }
};

/* 数字框：原生 QDoubleSpinBox 的步进/输入/滚轮/无障碍照旧，右侧补画上下小三角
   (QSS 隐藏了默认按钮图)。 */
class SkinSpin : public QDoubleSpinBox {
public:
    explicit SkinSpin(QWidget* parent) : QDoubleSpinBox(parent) {}
    bool editBusy() const { const QLineEdit* le = lineEdit(); return hasFocus() || (le && le->hasFocus()); }
protected:
    void paintEvent(QPaintEvent* e) override {
        QDoubleSpinBox::paintEvent(e);
        const xjs::Skin& sk = OverlaySkin(this);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const qreal bx = width() - 16.0;
        const qreal cx = bx + 8.0;
        p.setPen(Qt::NoPen);
        p.setBrush(isEnabled() ? sk.textDim : sk.border);
        QPolygonF up;
        up << QPointF(cx, height() * 0.32 - 3.4) << QPointF(cx - 3.4, height() * 0.32 + 1.8)
           << QPointF(cx + 3.4, height() * 0.32 + 1.8);
        p.drawPolygon(up);
        QPolygonF dn;
        dn << QPointF(cx, height() * 0.68 + 3.4) << QPointF(cx - 3.4, height() * 0.68 - 1.8)
           << QPointF(cx + 3.4, height() * 0.68 - 1.8);
        p.drawPolygon(dn);
    }
};

QStringList ParseStringArray(const QString& json) {
    QStringList out;
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    for (const QJsonValue& v : doc.array())
        out << (v.isString() ? v.toString() : QString::number(v.toDouble()));
    return out;
}

QJsonObject ParseObject(const QString& json) {
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

} // namespace

/* 文本输入框 (旧 ops->Input)：native QLineEdit + 失焦信号 */
class OverlayLineEdit : public QLineEdit {
public:
    explicit OverlayLineEdit(QWidget* parent) : QLineEdit(parent) {}
    std::function<void()> onFocusOut;
protected:
    void focusOutEvent(QFocusEvent* e) override {
        QLineEdit::focusOutEvent(e);
        if (onFocusOut) onFocusOut();
    }
};

struct XjsListInputOverlay::Widgets {
    QWidget* w = nullptr;          /* 根控件: QLineEdit / QComboBox / QCheckBox / QWidget(radio 组) / QSlider / QDoubleSpinBox */
    int kind = 0;                  /* 0 = 文本输入框; 1.. = XJS_CONTROL_* */
    int flags = -1;
    QString optionsJson;
    QBoxLayout* radioLayout = nullptr;
    QVector<QRadioButton*> radios;
};

XjsListInputOverlay::XjsListInputOverlay(QWidget* parent) : m_parent(parent) {}

XjsListInputOverlay::~XjsListInputOverlay() {
    for (Widgets* it : m_items) Destroy(it);
    m_items.clear();
}

QString XjsListInputOverlay::KeyOf(const PluginListInputSpec& s) {
    return QStringLiteral("%1|%2|%3").arg(s.scope).arg(s.rowFileId).arg(s.id);
}

void XjsListInputOverlay::Emit(QWidget* root, int eventKind, const QString& value, int index, int checked) {
    if (!m_sink || !root) return;
    m_sink(eventKind, root->property("xjsScope").toInt(), root->property("xjsRowIndex").toInt(),
           root->property("xjsRowFileId").toInt(), root->property("xjsInputId").toString(),
           value, index, checked);
}

void XjsListInputOverlay::Destroy(Widgets* it) {
    if (!it) return;
    if (it->w) {
        it->w->hide();
        delete it->w;
        it->w = nullptr;
    }
    delete it;
}

XjsListInputOverlay::Widgets* XjsListInputOverlay::Create(const PluginListInputSpec& s) {
    Widgets* it = new Widgets;
    it->kind = s.kind;
    switch (s.kind) {
    case 0: {
        OverlayLineEdit* e = new OverlayLineEdit(m_parent);
        e->hide();
        QObject::connect(e, &QLineEdit::textEdited, m_parent, [this, e](const QString& t) {
            Emit(e, XJS_LIST_INPUT_EDIT, t, -1, -1);
        });
        QObject::connect(e, &QLineEdit::returnPressed, m_parent, [this, e]() {
            Emit(e, XJS_LIST_INPUT_SUBMIT, e->text(), -1, -1);
        });
        e->onFocusOut = [this, e]() { Emit(e, XJS_LIST_INPUT_BLUR, e->text(), -1, -1); };
        it->w = e;
        break;
    }
    case XJS_CONTROL_SELECT: {
        QComboBox* cb = new SkinCombo(m_parent);
        cb->hide();
        QObject::connect(cb, &QComboBox::currentTextChanged, m_parent, [this, cb](const QString& t) {
            /* 可编辑下拉框打了自定义文本时 index = -1 (findText 找得到才给下标) */
            Emit(cb, XJS_LIST_INPUT_CHANGE, t, cb->findText(t), -1);
        });
        it->w = cb;
        break;
    }
    case XJS_CONTROL_CHECKBOX:
    case XJS_CONTROL_TOGGLE: {
        QCheckBox* c = s.kind == XJS_CONTROL_CHECKBOX ? static_cast<QCheckBox*>(new SkinCheck(m_parent))
                                                      : static_cast<QCheckBox*>(new SkinToggle(m_parent));
        c->hide();
        QObject::connect(c, &QCheckBox::toggled, m_parent, [this, c](bool on) {
            Emit(c, XJS_LIST_INPUT_CHANGE, on ? QStringLiteral("1") : QStringLiteral("0"), -1, on ? 1 : 0);
        });
        it->w = c;
        break;
    }
    case XJS_CONTROL_RADIO: {
        QWidget* box = new QWidget(m_parent);
        box->hide();
        it->radioLayout = new QBoxLayout(QBoxLayout::TopToBottom, box);
        it->radioLayout->setContentsMargins(0, 0, 0, 0);
        it->w = box;
        break;
    }
    case XJS_CONTROL_SLIDER: {
        QSlider* sl = new QSlider(Qt::Horizontal, m_parent);
        sl->hide();
        QObject::connect(sl, &QSlider::valueChanged, m_parent, [this, sl](int v) {
            Emit(sl, XJS_LIST_INPUT_CHANGE, QString::number(v), -1, -1);
        });
        it->w = sl;
        break;
    }
    case XJS_CONTROL_SPIN: {
        QDoubleSpinBox* sp = new SkinSpin(m_parent);
        sp->hide();
        sp->setButtonSymbols(QAbstractSpinBox::UpDownArrows);
        sp->setKeyboardTracking(true);   /* 敲数字即派发 change, 不等回车/失焦 */
        QObject::connect(sp, &QDoubleSpinBox::valueChanged, m_parent, [this, sp](double v) {
            Emit(sp, XJS_LIST_INPUT_CHANGE, QString::number(v, 'f', sp->decimals()), -1, -1);
        });
        it->w = sp;
        break;
    }
    default: {
        OverlayLineEdit* e = new OverlayLineEdit(m_parent);
        e->hide();
        it->w = e;
        it->kind = 0;
        break;
    }
    }
    return it;
}

void XjsListInputOverlay::ApplyLook(Widgets* it) {
    const xjs::Skin& sk = OverlaySkin(it->w);
    const bool frameless = (it->flags & 2) != 0;
    QWidget* w = it->w;
    w->setFont(xjs::App::Get().UiFont(xjs::dims::kFontRow, QFont::Normal));
    switch (it->kind) {
    case 0: {
        QLineEdit* e = static_cast<QLineEdit*>(w);
        QPalette pal = e->palette();
        pal.setColor(QPalette::Text, sk.text);
        pal.setColor(QPalette::PlaceholderText, sk.textDim);
        pal.setColor(QPalette::Highlight, sk.accent);
        pal.setColor(QPalette::HighlightedText, sk.bg1);
        e->setPalette(pal);
        QString qss;
        if (frameless) {
            qss = QStringLiteral("QLineEdit { background: transparent; border: none; padding: 0 2px; color: %1; }"
                                 "QLineEdit:read-only { color: %1; }")
                      .arg(CssRgb(sk.text));
        } else {
            qss = QStringLiteral("QLineEdit { background: %1; border: 1px solid %2; border-radius: 6px; padding: 0 8px; color: %3; }"
                                 "QLineEdit:focus { border-color: %4; }"
                                 "QLineEdit:read-only { background: %5; color: %6; }"
                                 "QLineEdit:disabled { color: %6; }")
                      .arg(CssRgb(sk.panel2), CssRgb(sk.border), CssRgb(sk.text), CssRgb(sk.accent),
                           CssRgb(sk.panel), CssRgb(sk.textDim));
        }
        e->setStyleSheet(qss);
        break;
    }
    case XJS_CONTROL_SELECT: {
        QComboBox* cb = static_cast<QComboBox*>(w);
        const QString baseBg = frameless ? QStringLiteral("transparent") : CssRgb(sk.panel2);
        const QString border = frameless ? QStringLiteral("none") : QStringLiteral("1px solid ") + CssRgb(sk.border);
        cb->setStyleSheet(QStringLiteral(
            "QComboBox { background: %1; border: %2; border-radius: 6px; padding: 0 8px; color: %3; }"
            "QComboBox:focus { border-color: %4; }"
            "QComboBox:disabled { color: %5; }"
            "QComboBox::drop-down { border: none; width: 20px; background: transparent; }"
            "QComboBox QLineEdit { background: transparent; border: none; padding: 0; color: %3; }"
            "QComboBox QAbstractItemView { background: %6; color: %3; border: 1px solid %7;"
            "  selection-background-color: %4; selection-color: %8; outline: 0; }")
            .arg(baseBg, border, CssRgb(sk.text), CssRgb(sk.accent), CssRgb(sk.textDim),
                 CssRgb(sk.panel), CssRgb(sk.border), CssRgb(sk.bg1)));
        break;
    }
    case XJS_CONTROL_SLIDER: {
        QSlider* sl = static_cast<QSlider*>(w);
        sl->setStyleSheet(QStringLiteral(
            "QSlider { background: transparent; }"
            "QSlider::groove:horizontal { height: 4px; background: %1; border-radius: 2px; }"
            "QSlider::sub-page:horizontal { background: %2; border-radius: 2px; }"
            "QSlider::handle:horizontal { width: 12px; height: 12px; margin: -4px 0; border-radius: 6px; background: %2; }"
            "QSlider::handle:horizontal:hover { background: %3; }"
            "QSlider::handle:horizontal:disabled { background: %1; }")
            .arg(CssRgb(sk.border), CssRgb(sk.accent), CssRgb(sk.accent2)));
        break;
    }
    case XJS_CONTROL_SPIN: {
        QDoubleSpinBox* sp = static_cast<QDoubleSpinBox*>(w);
        const QString baseBg = frameless ? QStringLiteral("transparent") : CssRgb(sk.panel2);
        const QString border = frameless ? QStringLiteral("none") : QStringLiteral("1px solid ") + CssRgb(sk.border);
        sp->setStyleSheet(QStringLiteral(
            "QDoubleSpinBox { background: %1; border: %2; border-radius: 6px; padding: 0 6px; color: %3; }"
            "QDoubleSpinBox:focus { border-color: %4; }"
            "QDoubleSpinBox:disabled { color: %5; }"
            "QDoubleSpinBox::up-button, QDoubleSpinBox::down-button { width: 16px; background: transparent; border-left: 1px solid %6; }"
            "QDoubleSpinBox::up-button:hover, QDoubleSpinBox::down-button:hover { background: %7; }")
            .arg(baseBg, border, CssRgb(sk.text), CssRgb(sk.accent), CssRgb(sk.textDim),
                 CssRgb(sk.border), CssRgb(sk.panel)));
        break;
    }
    default:
        w->update();
        break;
    }
}

void XjsListInputOverlay::Configure(Widgets* it, const PluginListInputSpec& s, bool create) {
    QWidget* root = it->w;
    root->setProperty("xjsScope", s.scope);
    root->setProperty("xjsRowIndex", s.rowIndex);
    root->setProperty("xjsRowFileId", s.rowFileId);
    root->setProperty("xjsInputId", s.id);
    const bool flagsChanged = create || it->flags != s.flags;
    it->flags = s.flags;
    const bool readonly = (s.flags & 1) != 0;
    const bool disabled = (s.flags & 4) != 0;
    const bool editable = (s.flags & 8) != 0;
    const bool horizontal = (s.flags & 16) != 0;

    switch (it->kind) {
    case 0: {
        auto* e = static_cast<QLineEdit*>(root);
        e->setReadOnly(readonly);
        e->setEnabled(!disabled);
        if (e->placeholderText() != s.placeholder) e->setPlaceholderText(s.placeholder);
        /* 未传 value (hasValue=false) 只在首建保持默认; 显式传 value 时在非焦点态同步 (不打断输入/输入法) */
        if (s.hasValue && (create || !e->hasFocus()) && e->text() != s.value) {
            QSignalBlocker b(e);
            e->setText(s.value);
        }
        break;
    }
    case XJS_CONTROL_SELECT: {
        auto* cb = static_cast<QComboBox*>(root);
        const bool optsChanged = create || it->optionsJson != s.optionsJson;
        const bool cbBusy = cb->hasFocus() || (cb->lineEdit() && cb->lineEdit()->hasFocus()) ||
                            (cb->view() && cb->view()->isVisible());
        QSignalBlocker b(cb);
        if (cb->isEditable() != (editable && !readonly)) cb->setEditable(editable && !readonly);
        if (optsChanged) {
            QString keep = cb->currentText();
            if (create || (s.hasValue && !cbBusy)) keep = s.value;
            it->optionsJson = s.optionsJson;
            cb->clear();
            cb->addItems(ParseStringArray(s.optionsJson));
            int idx = cb->findText(keep);
            if (idx >= 0) {
                cb->setCurrentIndex(idx);
            } else if (cb->isEditable()) {
                cb->setCurrentIndex(-1);
                cb->setCurrentText(keep);
            } else {
                cb->setCurrentIndex(cb->count() > 0 ? 0 : -1);
            }
        } else if (s.hasValue && !cbBusy) {
            const int idx = cb->findText(s.value);
            if (idx >= 0) {
                if (cb->currentIndex() != idx) cb->setCurrentIndex(idx);
            } else if (cb->isEditable() && cb->currentText() != s.value) {
                cb->setCurrentText(s.value);
            }
        }
        cb->setEnabled(!disabled);
        break;
    }
    case XJS_CONTROL_CHECKBOX:
    case XJS_CONTROL_TOGGLE: {
        auto* c = static_cast<QCheckBox*>(root);
        if (create || (s.hasValue && !c->hasFocus())) {
            QSignalBlocker b(c);
            c->setChecked(Truthy(s.value));
        }
        if (c->text() != s.label) {
            c->setText(s.label);
        }
        c->setEnabled(!disabled);
        c->setAttribute(Qt::WA_TransparentForMouseEvents, readonly);
        c->setFocusPolicy(readonly ? Qt::NoFocus : Qt::StrongFocus);
        break;
    }
    case XJS_CONTROL_RADIO: {
        QStringList opts = ParseStringArray(s.optionsJson);
        const bool dirChanged = it->radioLayout &&
            ((it->radioLayout->direction() == QBoxLayout::LeftToRight) != horizontal);
        const bool rebuild = create || it->optionsJson != s.optionsJson || dirChanged;
        bool radioBusy = root->hasFocus();
        for (QRadioButton* rb : it->radios)
            if (rb->hasFocus()) radioBusy = true;
        if (rebuild) {
            QString keep = s.value;
            if (!create && !(s.hasValue && !radioBusy)) {
                for (QRadioButton* rb : it->radios)
                    if (rb->isChecked()) { keep = rb->text(); break; }
            }
            if (it->radioLayout) {
                it->radioLayout->setDirection(horizontal ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
                it->radioLayout->setSpacing(horizontal ? 10 : 0);
                QLayoutItem* li = nullptr;
                while ((li = it->radioLayout->takeAt(0)) != nullptr) {
                    if (QWidget* cw = li->widget()) delete cw;
                    delete li;
                }
            }
            it->radios.clear();
            it->optionsJson = s.optionsJson;
            for (int i = 0; i < opts.size(); ++i) {
                auto* rb = new SkinRadio(root);
                rb->setText(opts.at(i));
                QObject::connect(rb, &QRadioButton::toggled, root, [this, root, label = opts.at(i), i](bool on) {
                    if (on) Emit(root, XJS_LIST_INPUT_CHANGE, label, i, 1);
                });
                it->radioLayout->addWidget(rb);
                it->radios.push_back(rb);
            }
            int want = opts.indexOf(keep);
            if (want < 0 && create && !opts.isEmpty()) want = 0;
            if (want >= 0 && want < it->radios.size()) {
                QSignalBlocker b(it->radios.at(want));
                it->radios.at(want)->setChecked(true);
            }
        } else if (s.hasValue && !radioBusy) {
            const int want = opts.indexOf(s.value);
            if (want >= 0 && want < it->radios.size() && !it->radios.at(want)->isChecked()) {
                QSignalBlocker b(it->radios.at(want));
                it->radios.at(want)->setChecked(true);
            }
        }
        for (QRadioButton* rb : it->radios) {
            rb->setEnabled(!disabled);
            rb->setAttribute(Qt::WA_TransparentForMouseEvents, readonly);
            rb->setFocusPolicy(readonly ? Qt::NoFocus : Qt::StrongFocus);
        }
        break;
    }
    case XJS_CONTROL_SLIDER: {
        auto* sl = static_cast<QSlider*>(root);
        QSignalBlocker b(sl);
        const QJsonObject cfg = ParseObject(s.optionsJson);
        const int mn = int(cfg.value(QStringLiteral("min")).toDouble(0));
        const int mx = int(cfg.value(QStringLiteral("max")).toDouble(100));
        const int st = qMax(1, int(cfg.value(QStringLiteral("step")).toDouble(1)));
        const int lo = qMin(mn, mx), hi = qMax(mn, mx);
        sl->setRange(lo, hi);
        sl->setSingleStep(st);
        sl->setPageStep(qMax(st, (hi - lo) / 10));
        if (create || (s.hasValue && !sl->hasFocus()))
            sl->setValue(int(qBound<qreal>(lo, s.value.toDouble(), hi)));
        sl->setEnabled(!disabled && !readonly);
        break;
    }
    case XJS_CONTROL_SPIN: {
        auto* sp = static_cast<QDoubleSpinBox*>(root);
        QSignalBlocker b(sp);
        const QJsonObject cfg = ParseObject(s.optionsJson);
        const double mn = cfg.value(QStringLiteral("min")).toDouble(0);
        const double mx = cfg.value(QStringLiteral("max")).toDouble(100);
        const double st = cfg.value(QStringLiteral("step")).toDouble(1);
        const int dec = qBound(0, cfg.value(QStringLiteral("decimals")).toInt(0), 6);
        const double lo = qMin(mn, mx), hi = qMax(mn, mx);
        sp->setDecimals(dec);
        sp->setRange(lo, hi);
        sp->setSingleStep(st > 0 ? st : 1.0);
        if (create || (s.hasValue && !static_cast<SkinSpin*>(sp)->editBusy()))
            sp->setValue(qBound(lo, s.value.toDouble(), hi));
        sp->setReadOnly(readonly);
        sp->setEnabled(!disabled);
        break;
    }
    default:
        break;
    }
    if (flagsChanged) ApplyLook(it);
    root->update();
}

void XjsListInputOverlay::Sync(const QVector<PluginListInputSpec>& specs) {
    if (!m_parent) return;
    QSet<QString> seen;
    seen.reserve(specs.size());
    for (const PluginListInputSpec& s : specs) {
        const QString key = KeyOf(s);
        if (seen.contains(key)) continue;
        seen.insert(key);
        Widgets* it = m_items.value(key, nullptr);
        bool create = false;
        if (!it || it->kind != s.kind) {
            if (it) {
                m_items.remove(key);
                Destroy(it);
            }
            it = Create(s);
            create = true;
            m_items.insert(key, it);
        }
        Configure(it, s, create);
        const QRect r = s.rect.toAlignedRect();
        if (it->w->geometry() != r) it->w->setGeometry(r);
        if (!it->w->isVisible()) it->w->show();
        /* 不在这里 raise(): 控件是宿主子控件, 天然画在宿主自绘内容之上即可;
           宿主浮层 (@候选 / 插件面板 / 模态 / Toast) 的层序由宿主 Sync 后统一重 raise 保证,
           否则每帧 raise 会把控件顶到候选弹层上面 (2026-12-24 用户实锤被遮挡)。 */
    }
    for (auto iter = m_items.begin(); iter != m_items.end(); ++iter) {
        Widgets* it = iter.value();
        if (!seen.contains(iter.key()) && it->w && it->w->isVisible()) {
            if (it->w->hasFocus()) it->w->clearFocus();
            it->w->hide();
        }
    }
}

void XjsListInputOverlay::Clear() {
    for (Widgets* it : m_items) {
        if (it->w && it->w->isVisible()) {
            if (it->w->hasFocus()) it->w->clearFocus();
            it->w->hide();
        }
    }
}

void XjsListInputOverlay::RefreshSkin() {
    for (Widgets* it : m_items) {
        if (!it || !it->w) continue;
        ApplyLook(it);
        it->w->update();
    }
}
