// The standard evaluation target: smooth tonal ramp (upper half), stepped
// gray patches, and primary/secondary color bars. Used by the CLI `demo`
// command and as the GUI's optional launch image.
#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace grain {

// Writes the chart to any supported output format (PNG/TIFF), 16-bit.
void writeTestChart(
    const std::string& path, int64_t width, int64_t height,
    const std::function<bool(int64_t doneRows, int64_t totalRows)>& progress = {});

} // namespace grain
