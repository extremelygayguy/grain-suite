// Descriptor-driven numeric control for Grain Studio: slider + numeric field
// + reset button, all driven by a ParameterSpec (core/parameter_spec.h) and
// the exact integer-tick arithmetic of core/numeric_edit.h. It is additive:
// style_kit's sliderRow() is unchanged and still serves Tile Studio/LRE.
//
// Signals distinguish gesture phases:
//   valueLive(v)      every intermediate value while a gesture is in progress
//                     (a slider drag emits many);
//   valueCommitted(v) exactly once when a gesture completes with a changed
//                     value (drag release; or one discrete edit - key nudge,
//                     committed text, reset - which emits live then commit).
// Nothing here touches the layer stack: a consumer decides what to do with
// each signal.
//
// Interaction: clicking the slider track jumps there, dragging is continuous,
// and everything clamps to the descriptor's UI range. Up/Down (slider or
// field) and the visible up/down stepper buttons nudge by the base step;
// Shift = x10; Option/Alt = /10 where the quantum permits (never for
// counts). Typed/pasted text is parsed exactly; invalid text is rejected and
// the display restored. An imported off-grid value is displayed unchanged and
// only snapped when the user edits it (including by clicking a stepper).
#pragma once
#include <QWidget>

#include <memory>

#include "core/parameter_spec.h"

class QLineEdit;
class QSlider;
class QToolButton;

namespace grain {

class NumericController;

class NumericControl : public QWidget {
    Q_OBJECT
public:
    NumericControl(const ParameterSpec& spec, double value,
                   QWidget* parent = nullptr);
    ~NumericControl() override;

    const ParameterSpec& spec() const;
    // Exact current value (an imported off-grid value is returned as-is).
    double value() const;
    // Programmatic update: exact and silent (no signals, no snapping).
    void setValue(double value);

signals:
    void valueLive(double value);
    void valueCommitted(double value);

private:
    void sync();                          // controller -> slider/field text
    void announce(double value);          // live + commit for a discrete edit
    // The one nudge operation shared by slider keys, field keys and the
    // stepper buttons: exact integer ticks, live-then-commit, and nothing
    // at all when the value would not change (e.g. at a bound).
    void nudgeBy(int direction, bool shift, bool option);

    std::unique_ptr<NumericController> ctl_;
    QSlider* slider_ = nullptr;
    QLineEdit* edit_ = nullptr;
    QToolButton* stepUp_ = nullptr;
    QToolButton* stepDown_ = nullptr;
    QToolButton* reset_ = nullptr;
};

} // namespace grain
