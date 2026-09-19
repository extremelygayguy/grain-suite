// Exact unsigned 64-bit seed editor: a decimal text field (Up/Down = +/-1,
// Shift+Up/Down = +/-10, saturating at 0 and 2^64-1) plus a Randomize
// button. Invalid, negative, fractional or overflowing text restores the
// previous seed instead of being coerced. Built on core/seed_util.h so the
// value never passes through double or int.
#pragma once
#include <cstdint>
#include <functional>

class QWidget;

namespace grain {

// `onCommit` runs only when the seed actually changes.
QWidget* seedEditRow(uint64_t value,
                     const std::function<void(uint64_t)>& onCommit);

} // namespace grain
