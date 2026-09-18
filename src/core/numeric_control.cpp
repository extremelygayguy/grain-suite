#include "core/numeric_control.h"

#include <algorithm>
#include <cmath>

#include "core/numeric_edit.h"

namespace grain {

NumericController::NumericController(const ParameterSpec& spec, double value)
    : spec_(spec),
      value_(std::isfinite(value) ? value : spec.def),
      startValue_(value_) {}

int64_t NumericController::nearestTicks() const {
    // snapToTicks clamps to the UI domain, which is what the slider handle
    // and nudging need; the held value itself is never altered.
    return snapToTicks(value_, spec_).value_or(spec_.defaultTicks());
}

NumericController::Result NumericController::apply(int64_t ticks) {
    const int64_t t = std::clamp(ticks, spec_.minTicks(), spec_.maxTicks());
    const double v = ticksToValue(t, spec_);
    Result r;
    r.changed = v != value_;
    if (r.changed) value_ = v;
    r.value = value_;
    return r;
}

void NumericController::beginGesture() {
    if (active_) return;
    active_ = true;
    startValue_ = value_;
}

bool NumericController::liveToTicks(int64_t ticks) {
    if (!active_) return false;
    return apply(ticks).changed;
}

std::optional<double> NumericController::endGesture() {
    if (!active_) return std::nullopt;
    active_ = false;
    if (value_ != startValue_) return value_;
    return std::nullopt;
}

NumericController::Result NumericController::commitTicks(int64_t ticks) {
    // One complete gesture: begin, live change, end.
    beginGesture();
    liveToTicks(ticks);
    Result r;
    auto committed = endGesture();
    r.changed = committed.has_value();
    r.value = value_;
    return r;
}

NumericController::Result NumericController::nudge(int direction, bool shift,
                                                    bool option) {
    // Nudge from the exact held value: Up lands on the first step multiple
    // strictly above it, Down on the first strictly below it - so an
    // off-grid import 0.123456 with a 0.01 step goes to 0.13 / 0.12, never
    // skipping a step because of nearest-tick rounding.
    int64_t cur = nearestTicks();
    if (direction != 0 && value_ >= spec_.min && value_ <= spec_.max) {
        const double atCur = ticksToValue(cur, spec_);
        if (direction > 0 && atCur > value_) --cur;
        if (direction < 0 && atCur < value_) ++cur;
    }
    return commitTicks(nudgeTicks(cur, direction, shift, option, spec_));
}

NumericController::Result NumericController::reset() {
    return commitTicks(spec_.defaultTicks());
}

NumericController::TextOutcome NumericController::commitText(std::string_view text,
                                                             char decimalSep,
                                                             Result* out) {
    auto trim = [](std::string_view s) {
        while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
        while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
        return s;
    };
    if (trim(text) == this->text(decimalSep)) {
        if (out) *out = Result{false, value_};
        return TextOutcome::Unchanged; // confirming the display is not an edit
    }
    auto ticks = parseCommittedNumber(text, spec_, decimalSep);
    if (!ticks) return TextOutcome::Rejected;
    Result r = commitTicks(*ticks);
    if (out) *out = r;
    return r.changed ? TextOutcome::Committed : TextOutcome::Unchanged;
}

void NumericController::setValueSilently(double value) {
    if (!std::isfinite(value)) return;
    value_ = value;
    startValue_ = value;
    active_ = false;
}

std::string NumericController::text(char decimalSep) const {
    return formatValue(value_, spec_, decimalSep);
}

int64_t NumericController::sliderRange() const {
    return spec_.maxTicks() - spec_.minTicks();
}

int64_t NumericController::sliderPosition() const {
    return std::clamp(nearestTicks() - spec_.minTicks(), int64_t{0}, sliderRange());
}

int64_t NumericController::ticksFromSliderPosition(int64_t pos, int64_t span,
                                                   const ParameterSpec& spec) {
    const int64_t lo = spec.minTicks();
    const int64_t range = spec.maxTicks() - lo;
    if (span <= 0 || range <= 0) return lo;
    pos = std::clamp(pos, int64_t{0}, span);
    // floor((2*pos*range + span) / (2*span)) == round-half-up(pos*range/span).
    return lo + (2 * pos * range + span) / (2 * span);
}

} // namespace grain
