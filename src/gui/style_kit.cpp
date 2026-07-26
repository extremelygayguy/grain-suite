#include "gui/style_kit.h"

#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFont>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPalette>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyleFactory>
#include <QToolButton>
#include <QWheelEvent>
#include <cmath>

namespace grain {

namespace {

// A trackpad/mouse wheel must never change a control's value — it should
// only scroll the panel. Qt's combo boxes, spin boxes, and sliders grab
// the wheel by default, so scrolling over one cycles it. This app-wide
// filter consumes wheel events on those widgets and forwards them to the
// enclosing scroll area instead, so the value is untouchable by scroll.
class WheelGuard : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* obj, QEvent* ev) override {
        if (ev->type() != QEvent::Wheel) return false;
        // QSlider (not QAbstractSlider — that would also catch scroll
        // bars, which SHOULD scroll on wheel).
        const bool guarded = qobject_cast<QComboBox*>(obj) ||
                             qobject_cast<QAbstractSpinBox*>(obj) ||
                             qobject_cast<QSlider*>(obj);
        if (!guarded) return false;
        auto* w = static_cast<QWidget*>(obj);
        for (QWidget* a = w->parentWidget(); a; a = a->parentWidget()) {
            if (auto* area = qobject_cast<QAbstractScrollArea*>(a)) {
                QCoreApplication::sendEvent(area->viewport(), ev);
                break;
            }
        }
        return true; // never let the control itself act on the wheel
    }
};

// A slider that snaps back to its neutral default when double-clicked — the
// same action as the row's ↺ button, without travelling to it. Plain virtual
// override, so no Q_OBJECT and no moc pass is needed.
class ResetSlider : public QSlider {
public:
    explicit ResetSlider(Qt::Orientation o) : QSlider(o) {}
    std::function<void()> onReset;

protected:
    void mouseDoubleClickEvent(QMouseEvent* e) override {
        if (onReset) {
            onReset();
            e->accept();
            return;
        }
        QSlider::mouseDoubleClickEvent(e);
    }
};

const char* kAppQss = R"(
QGroupBox {
    border: none;
    border-bottom: 1px solid #333333;
    margin-top: 15px;
    padding: 4px 0 10px 0;
}
QGroupBox::title {
    subcontrol-origin: margin;
    subcontrol-position: top left;
    left: 0;
    top: 0;
    color: #f5811f;
    font-family: "DIN Engschrift Std";
    font-size: 15px;
}
QSlider::groove:horizontal { height: 3px; background: #303030; border-radius: 1px; }
QSlider::sub-page:horizontal { background: #7d7d7d; border-radius: 1px; }
QSlider::add-page:horizontal { background: #303030; border-radius: 1px; }
QSlider::handle:horizontal {
    width: 11px; margin: -4px 0; border-radius: 5px; background: #e7e7e7;
}
QSlider::handle:horizontal:hover { background: #ffffff; }
QDoubleSpinBox, QSpinBox, QLineEdit {
    background: #1f1f1f; border: 1px solid #383838; border-radius: 4px;
    padding: 1px 4px;
}
QComboBox {
    background: #2b2b2b; border: 1px solid #383838; border-radius: 4px;
    padding: 2px 8px;
}
QPushButton {
    background: #2b2b2b; border: 1px solid #3a3a3a; border-radius: 5px;
    padding: 4px 12px;
}
QPushButton:hover { background: #333333; }
QPushButton:pressed { background: #262626; }
QToolButton { border: none; border-radius: 4px; padding: 3px 6px; color: #b9b9c0; }
QToolButton:hover { background: #333333; color: #e4e4e9; }

/* Toolbar: one consistent instrument rail. Flat charcoal, a hairline to
   part it from the canvas, evenly padded buttons, thin rule separators. */
QToolBar {
    background: #202020;
    border: none;
    border-bottom: 1px solid #111111;
    padding: 4px 6px;
    spacing: 3px;
}
QToolBar QToolButton {
    background: transparent;
    border: 1px solid transparent;
    border-radius: 5px;
    padding: 5px 11px;
    color: #cfcfd4;
}
QToolBar QToolButton:hover { background: #2f2f31; color: #ffffff; }
QToolBar QToolButton:pressed { background: #262626; }
QToolBar QToolButton:checked {
    background: #2b2b2b;
    border: 1px solid #3a3a3a;
    color: #f5811f;              /* an engaged toggle lights up orange */
}
QToolBar::separator {
    width: 1px;
    background: #333333;
    margin: 5px 8px;
}

/* Document tabs: flat, DIN, the active image marked by an orange top rail. */
QTabBar::tab {
    background: #242424;
    color: #9a9a9f;
    border: none;
    border-top: 2px solid transparent;
    padding: 6px 15px;
    margin-right: 1px;
}
QTabBar::tab:hover { background: #2a2a2a; color: #d8d8dd; }
QTabBar::tab:selected {
    background: #2e2e2e;
    color: #f0f0f2;
    border-top: 2px solid #f5811f;
}
QStatusBar { background: #232323; }
QMenu { background: #252525; border: 1px solid #3a3a3a; }
QMenu::item:selected { background: #3a5f8a; }
QScrollBar:vertical { background: transparent; width: 10px; margin: 0; }
QScrollBar::handle:vertical { background: #3d3d3d; border-radius: 4px; min-height: 24px; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 0; }
QScrollBar::handle:horizontal { background: #3d3d3d; border-radius: 4px; min-width: 24px; }
QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; }
QSplitter::handle { background: #1e1e1e; }
QScrollArea { border: none; }
)";

} // namespace

void applyStudioTheme(QApplication& app) {
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    // DIN 1451 (bundled): Mittelschrift for the general UI, Engschrift
    // (condensed) reserved for the uppercase section headers via QSS.
    // Falls back to the system font if the resource is missing.
    QFontDatabase::addApplicationFont(
        QStringLiteral(":/fonts/DINMittelschriftStd.otf"));
    QFontDatabase::addApplicationFont(
        QStringLiteral(":/fonts/DINEngschriftStd.otf"));
    if (QFontDatabase::families().contains(
            QStringLiteral("DIN Mittelschrift Std"))) {
        QFont ui(QStringLiteral("DIN Mittelschrift Std"));
        ui.setPointSize(12); // DIN runs a touch small; nudge up
        QApplication::setFont(ui);
    }
    QPalette pal;
    pal.setColor(QPalette::Window, QColor(37, 37, 37));
    pal.setColor(QPalette::WindowText, QColor(228, 228, 233));
    pal.setColor(QPalette::Base, QColor(31, 31, 31));
    pal.setColor(QPalette::AlternateBase, QColor(41, 41, 41));
    pal.setColor(QPalette::Text, QColor(228, 228, 233));
    pal.setColor(QPalette::Button, QColor(43, 43, 43));
    pal.setColor(QPalette::ButtonText, QColor(228, 228, 233));
    pal.setColor(QPalette::BrightText, Qt::white);
    pal.setColor(QPalette::Highlight, QColor(58, 95, 138));
    pal.setColor(QPalette::HighlightedText, Qt::white);
    pal.setColor(QPalette::ToolTipBase, QColor(28, 28, 28));
    pal.setColor(QPalette::ToolTipText, QColor(228, 228, 233));
    pal.setColor(QPalette::PlaceholderText, QColor(120, 120, 120));
    pal.setColor(QPalette::Disabled, QPalette::Text, QColor(110, 110, 110));
    pal.setColor(QPalette::Disabled, QPalette::WindowText, QColor(110, 110, 110));
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(110, 110, 110));
    QApplication::setPalette(pal);
    app.setStyleSheet(QString::fromLatin1(kAppQss));

    // Wheel scrolling never edits a control (see WheelGuard).
    app.installEventFilter(new WheelGuard(&app));
}

QWidget* sliderRow(double min, double max, int decimals, double value,
                   double def, const std::function<void(double)>& onChange) {
    auto* host = new QWidget;
    auto* lay = new QHBoxLayout(host);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(4);
    auto* slider = new ResetSlider(Qt::Horizontal);
    slider->setRange(0, 1000);
    auto* spin = new QDoubleSpinBox;
    spin->setRange(min, max);
    int shownDecimals = decimals == 0 ? 0 : std::max(decimals, 2);
    spin->setDecimals(shownDecimals);
    // Arrow keys nudge by exactly one unit of the last displayed decimal.
    spin->setSingleStep(decimals == 0 ? 1.0 : std::pow(0.1, shownDecimals));
    spin->setValue(value);
    auto toSlider = [min, max](double v) {
        return static_cast<int>((v - min) / (max - min) * 1000.0 + 0.5);
    };
    slider->setValue(toSlider(value));
    QObject::connect(slider, &QSlider::valueChanged, spin, [=](int s) {
        double v = min + (max - min) * s / 1000.0;
        if (std::abs(v - spin->value()) > 1e-9) spin->setValue(v);
    });
    QObject::connect(spin, &QDoubleSpinBox::valueChanged, slider, [=](double v) {
        QSignalBlocker block(slider);
        slider->setValue(toSlider(v));
        onChange(v);
    });
    auto* reset = new QToolButton;
    reset->setText(QStringLiteral("↺"));
    reset->setToolTip(QStringLiteral("Reset to %1").arg(def));
    reset->setAutoRaise(true);
    QObject::connect(reset, &QToolButton::clicked, spin,
                     [spin, def] { spin->setValue(def); });
    // Double-clicking the slider is the same reset, closer to hand.
    slider->onReset = [spin, def] { spin->setValue(def); };
    slider->setToolTip(QStringLiteral("Double-click to reset to %1").arg(def));
    lay->addWidget(slider, 1);
    lay->addWidget(spin);
    lay->addWidget(reset);
    return host;
}

QColor accent() { return QColor(0xf5, 0x81, 0x1f); }

QColor statusColor(StatusLight light) {
    switch (light) {
    case StatusLight::Green: return QColor(0x58, 0xb3, 0x68);
    case StatusLight::Amber: return QColor(0xf5, 0x81, 0x1f);
    case StatusLight::Red: return QColor(0xe0, 0x52, 0x52);
    }
    return QColor(0xf5, 0x81, 0x1f);
}

void setStatusLight(QLabel* label, StatusLight light, const QString& text) {
    label->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;")
                             .arg(statusColor(light).name()));
    label->setText(QStringLiteral("● %1").arg(text));
}

} // namespace grain
