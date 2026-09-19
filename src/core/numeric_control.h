// Qt-free state machine behind Grain Studio's descriptor-driven NumericControl.
//
// It owns the control's exact current value and the gesture lifecycle; the
// widget (gui/numeric_control) only translates mouse/keyboard/text events
// into these calls and emits signals from the results. All arithmetic is
// integer ticks (core/numeric_edit); doubles appear only at the boundary.
//
// Rules it enforces:
//  * the editable range is the descriptor's UI domain (spec.min/spec.max) -
//    engine domains never clamp an edit;
//  * an imported value (even off the tick grid, even outside the UI range)
//    is held EXACTLY and shown unchanged; it is quantised only when the user
//    commits an edit that changes it;
//  * a gesture (mouse drag) yields many live changes but at most ONE commit,
//    and none if the value ended where it began;
//  * counts stay strictly integral.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "core/parameter_spec.h"

namespace grain {

class NumericController {
public:
    // Non-finite `value` falls back to the descriptor default.
    NumericController(const ParameterSpec& spec, double value);

    const ParameterSpec& spec() const { return spec_; }
    double value() const { return value_; }
    bool gestureActive() const { return active_; }

    // Result of an edit: whether the value changed, and the value now held.
    struct Result {
        bool changed = false;
        double value = 0.0;
    };

    // --- gesture lifecycle (mouse drag on the slider) ---
    void beginGesture();
    // Sets the value to `ticks` (clamped to the UI domain) during an active
    // gesture; true if the value changed (a live update). No-op otherwise.
    bool liveToTicks(int64_t ticks);
    // Ends the gesture; returns the committed value only if it differs from
    // the value at beginGesture().
    std::optional<double> endGesture();

    // --- discrete edits: one complete gesture each ---
    Result commitTicks(int64_t ticks);
    // Up (direction > 0) / Down (< 0) with Shift (x10) and Option/Alt (/10
    // where the descriptor's quantum permits; never for counts).
    Result nudge(int direction, bool shift, bool option);
    Result reset();

    enum class TextOutcome { Committed, Unchanged, Rejected };
    // Committed numeric text. Rejected leaves everything untouched. Text
    // identical to what is currently displayed is Unchanged (so confirming an
    // imported off-grid value without editing does not quantise it).
    TextOutcome commitText(std::string_view text, char decimalSep, Result* out);

    // Programmatic set: exact, no clamping, no snapping, no gesture.
    void setValueSilently(double value);

    // --- display / slider mapping ---
    std::string text(char decimalSep = '.') const; // exact, never re-rounded
    int64_t sliderRange() const;      // maxTicks - minTicks
    int64_t sliderPosition() const;   // nearest tick - minTicks, in [0, range]

    // Slider pixel position -> tick, in exact integer arithmetic (round half
    // up). `pos` in [0, span] pixels (clamped); span <= 0 gives the minimum.
    static int64_t ticksFromSliderPosition(int64_t pos, int64_t span,
                                           const ParameterSpec& spec);

private:
    Result apply(int64_t ticks);
    int64_t nearestTicks() const;

    ParameterSpec spec_;
    double value_;
    double startValue_;
    bool active_ = false;
};

} // namespace grain
