// Minimal dependency-free multi-page PDF writer: one raster image per
// page, placed at an exact physical position — the print resolution is
// implied by the image-pixels-to-physical-size mapping, so what lands on
// the page is exactly the raster we screened, no resampling ambiguity in
// the file itself. Images are DeviceGray, 1-bit (packed MSB-first, set
// bit = ink via Decode [1 0]) or 8-bit, Flate-compressed.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace grain {

struct PdfImagePage {
    double pageWmm = 210, pageHmm = 297;
    // Image placement, mm from the TOP-LEFT of the page (converted to
    // PDF's bottom-left space internally).
    double imgXmm = 0, imgYmm = 0;
    double imgWmm = 0, imgHmm = 0;
    const uint8_t* data = nullptr; // rows top-to-bottom
    int64_t w = 0, h = 0;
    int64_t strideBytes = 0;
    int bitsPerComponent = 8; // 1 or 8
    bool invertOneBit = true; // 1-bit: set bit = ink (Decode [1 0])
    // 8-bit pages: tag the samples as CalGray with this gamma (the RIP's
    // gray working space) so viewers/printers interpret tone correctly.
    // 0 = plain DeviceGray.
    double calGrayGamma = 0.0;
};

class PdfWriter {
public:
    explicit PdfWriter(const std::string& path);
    ~PdfWriter();
    PdfWriter(const PdfWriter&) = delete;
    PdfWriter& operator=(const PdfWriter&) = delete;

    void addImagePage(const PdfImagePage& page);
    void finish(); // writes trailer and closes; must be called once

private:
    int beginObj();               // starts object, returns its number
    void endObj();
    void write(const std::string& s);
    void writeRaw(const void* data, size_t n);

    std::FILE* f_ = nullptr;
    std::vector<long> offsets_;   // xref byte offsets, index = obj number
    // Per page: image + content object numbers, page size in points. The
    // page dictionaries themselves are emitted in finish(), once the
    // /Parent (Pages) object number is known.
    std::vector<int> pageObjs_;
    std::vector<double> pageDims_;
    bool finished_ = false;
};

} // namespace grain
