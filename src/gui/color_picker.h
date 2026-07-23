// A compact in-app colour picker: saturation/value field + hue bar + exact
// R/G/B (0-255) and hex entry, styled by the shared studio theme. Replaces
// the native OS colour dialog. Returns the chosen colour, or an invalid
// QColor if the user cancels.
#pragma once
#include <QColor>

class QWidget;

namespace grain {

QColor pickColor(const QColor& initial, QWidget* parent = nullptr);

} // namespace grain
