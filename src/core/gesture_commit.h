// One pointer gesture over a value: any number of live updates while it is in
// progress, then at most ONE commit when it ends, and none if the value ended
// where it began. Qt-free so the rule is unit-testable; the drag-driven
// editors (Levels, Curves, Blend If) use it to separate "the value is moving"
// (cheap, repaint) from "the edit is done" (rebuild the stack once).
#pragma once

namespace grain {

template <class T>
class GestureCommit {
public:
    // Starts a gesture, remembering the value it began with.
    void begin(const T& start) {
        start_ = start;
        active_ = true;
    }
    bool active() const { return active_; }
    // Ends the gesture. True iff a gesture was active and `now` differs from
    // the value at begin() - i.e. exactly when a commit should be emitted.
    bool end(const T& now) {
        const bool commit = active_ && !(now == start_);
        active_ = false;
        return commit;
    }
    // Abandons the gesture without a commit (e.g. the channel tab changed).
    void cancel() { active_ = false; }

private:
    T start_{};
    bool active_ = false;
};

} // namespace grain
