// The studio design system, shared by Grain Studio and Tile Studio.
//
// Achromatic chrome: every surface is a pure grey (R=G=B) so the UI never
// biases color judgment next to the image. Hue is reserved for accents —
// section headers and the signal-flow accent (#f5811f), selection blue
// (#3a5f8a), and the status-light trio (green #58b368, amber #f5811f,
// red #e05252).
#pragma once
#include <QColor>
#include <QString>
#include <functional>

class QApplication;
class QLabel;
class QWidget;

namespace grain {

// Fusion style + dark achromatic palette + the shared QSS. Call once
// before any window is created.
void applyStudioTheme(QApplication& app);

// label + slider + spinbox + reset row, kept in sync, calling back on
// change. `def` is the neutral value the reset button restores.
QWidget* sliderRow(double min, double max, int decimals, double value,
                   double def, const std::function<void(double)>& onChange);

// The single accent hue — section headers, signal-flow marks, engaged
// toggles. Painter code should call this rather than hardcode the value.
QColor accent();

// Status traffic light colors.
enum class StatusLight { Green, Amber, Red };
QColor statusColor(StatusLight light);
// Styles a status-bar label as "● text" in the light's color.
void setStatusLight(QLabel* label, StatusLight light, const QString& text);

} // namespace grain
