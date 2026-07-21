#include "gui/style_kit.h"

#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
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
    color: #e8a33d;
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
QToolBar { background: #252525; border: none; spacing: 2px; }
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
    auto* slider = new QSlider(Qt::Horizontal);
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
    lay->addWidget(slider, 1);
    lay->addWidget(spin);
    lay->addWidget(reset);
    return host;
}

QColor statusColor(StatusLight light) {
    switch (light) {
    case StatusLight::Green: return QColor(0x58, 0xb3, 0x68);
    case StatusLight::Amber: return QColor(0xe8, 0xa3, 0x3d);
    case StatusLight::Red: return QColor(0xe0, 0x52, 0x52);
    }
    return QColor(0xe8, 0xa3, 0x3d);
}

void setStatusLight(QLabel* label, StatusLight light, const QString& text) {
    label->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;")
                             .arg(statusColor(light).name()));
    label->setText(QStringLiteral("● %1").arg(text));
}

} // namespace grain
