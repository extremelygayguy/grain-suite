// Thin bridge to the system print stack (CUPS) for the TileRIP output
// path. These printers are driverless IPP queues, so the "driver" is the
// printer's own option set. Queue discovery and capabilities come from the
// CUPS tools; GUI submission uses libcups directly so a Finder-launched app
// never needs to execute /usr/bin/lp. print-scaling=none keeps pre-screened
// pages at 1:1.
#pragma once
#include <string>
#include <utility>
#include <vector>

namespace grain {

struct PrinterInfo {
    std::string name;    // CUPS queue name
    std::string state;   // "idle" / "printing" / "stopped"
    std::string reasons; // e.g. "toner-low-warning,offline-report"; may be ""
    bool isDefault = false;
};

// One controllable option and its allowed values, as CUPS reports it
// (from `lpoptions -p <q> -l`), e.g. key="cupsPrintQuality",
// label="Quality", choices={Draft,Normal,High}, dflt="Normal".
struct PrintOption {
    std::string key;
    std::string label;
    std::vector<std::string> choices;
    std::string dflt;
};

struct PrinterCaps {
    std::vector<PrintOption> options;
    const PrintOption* find(const std::string& key) const;
};

// Enumerate installed queues (lpstat). Empty on failure.
std::vector<PrinterInfo> listPrinters();

// Live capabilities of one queue. Empty options on failure.
PrinterCaps queryPrinterCaps(const std::string& queue);

// Submit a file to a queue with key=value options. Returns true if the job
// was accepted; outMsg gets the job id or the CUPS error text.
bool submitPrintJob(const std::string& queue, const std::string& filePath,
                    const std::vector<std::pair<std::string, std::string>>& opts,
                    std::string& outMsg);

} // namespace grain
