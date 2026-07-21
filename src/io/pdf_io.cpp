#include "io/pdf_io.h"

#include <zlib.h>

#include <cstdarg>
#include <cstring>
#include <stdexcept>

namespace grain {

namespace {

constexpr double kPtPerMm = 72.0 / 25.4;

std::vector<uint8_t> deflate(const uint8_t* data, size_t n) {
    uLongf cap = compressBound(static_cast<uLong>(n));
    std::vector<uint8_t> out(cap);
    if (compress2(out.data(), &cap, data, static_cast<uLong>(n), 6) != Z_OK)
        throw std::runtime_error("PDF: deflate failed");
    out.resize(cap);
    return out;
}

std::string fmt(const char* f, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

} // namespace

PdfWriter::PdfWriter(const std::string& path) {
    f_ = std::fopen(path.c_str(), "wb");
    if (!f_) throw std::runtime_error("cannot create " + path);
    offsets_.push_back(0); // object 0 is the free-list head
    write("%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");
}

PdfWriter::~PdfWriter() {
    if (f_) std::fclose(f_);
}

void PdfWriter::write(const std::string& s) { writeRaw(s.data(), s.size()); }

void PdfWriter::writeRaw(const void* data, size_t n) {
    if (std::fwrite(data, 1, n, f_) != n)
        throw std::runtime_error("PDF: write failed");
}

int PdfWriter::beginObj() {
    const int num = static_cast<int>(offsets_.size());
    offsets_.push_back(std::ftell(f_));
    write(fmt("%d 0 obj\n", num));
    return num;
}

void PdfWriter::endObj() { write("endobj\n"); }

void PdfWriter::addImagePage(const PdfImagePage& p) {
    if (!p.data || p.w <= 0 || p.h <= 0)
        throw std::runtime_error("PDF: empty image page");
    if (p.bitsPerComponent != 1 && p.bitsPerComponent != 8)
        throw std::runtime_error("PDF: bitsPerComponent must be 1 or 8");
    const int64_t rowBytes =
        p.bitsPerComponent == 1 ? (p.w + 7) / 8 : p.w;
    const int64_t stride = p.strideBytes ? p.strideBytes : rowBytes;

    // Pack rows contiguously (drop stride padding) before compressing.
    std::vector<uint8_t> raw(static_cast<size_t>(rowBytes) * p.h);
    for (int64_t y = 0; y < p.h; ++y)
        std::memcpy(raw.data() + static_cast<size_t>(y) * rowBytes,
                    p.data + static_cast<size_t>(y) * stride,
                    static_cast<size_t>(rowBytes));
    const std::vector<uint8_t> z = deflate(raw.data(), raw.size());

    // Image XObject.
    const int imgObj = beginObj();
    std::string colorspace = "/DeviceGray";
    if (p.bitsPerComponent == 8 && p.calGrayGamma > 0.0)
        colorspace = fmt("[/CalGray << /WhitePoint [0.9505 1 1.089] "
                         "/Gamma %.4f >>]",
                         p.calGrayGamma);
    std::string dict = fmt(
        "<< /Type /XObject /Subtype /Image /Width %lld /Height %lld "
        "/ColorSpace %s /BitsPerComponent %d /Filter /FlateDecode "
        "/Length %zu",
        static_cast<long long>(p.w), static_cast<long long>(p.h),
        colorspace.c_str(), p.bitsPerComponent, z.size());
    if (p.bitsPerComponent == 1 && p.invertOneBit)
        dict += " /Decode [1 0]";
    dict += " >>\nstream\n";
    write(dict);
    writeRaw(z.data(), z.size());
    write("\nendstream\n");
    endObj();

    // Content stream: place the image at exact physical coordinates.
    const double pageWpt = p.pageWmm * kPtPerMm;
    const double pageHpt = p.pageHmm * kPtPerMm;
    const double wPt = p.imgWmm * kPtPerMm;
    const double hPt = p.imgHmm * kPtPerMm;
    const double xPt = p.imgXmm * kPtPerMm;
    const double yPt = pageHpt - (p.imgYmm * kPtPerMm) - hPt; // top-left in
    const std::string content =
        fmt("q\n%.4f 0 0 %.4f %.4f %.4f cm\n/Im0 Do\nQ\n", wPt, hPt, xPt, yPt);
    const int contentObj = beginObj();
    write(fmt("<< /Length %zu >>\nstream\n", content.size()));
    write(content);
    write("endstream\n");
    endObj();

    pageObjs_.push_back(imgObj);
    pageObjs_.push_back(contentObj);
    pageDims_.push_back(pageWpt);
    pageDims_.push_back(pageHpt);
}

void PdfWriter::finish() {
    if (finished_) throw std::runtime_error("PDF: finish() called twice");
    finished_ = true;

    const size_t nPages = pageObjs_.size() / 2;
    // Object numbers: page objects come next, then Pages, then Catalog.
    const int firstPageObj = static_cast<int>(offsets_.size());
    const int pagesObj = firstPageObj + static_cast<int>(nPages);
    const int catalogObj = pagesObj + 1;

    for (size_t i = 0; i < nPages; ++i) {
        const int obj = beginObj();
        (void)obj;
        write(fmt("<< /Type /Page /Parent %d 0 R /MediaBox [0 0 %.4f %.4f] "
                  "/Resources << /XObject << /Im0 %d 0 R >> >> "
                  "/Contents %d 0 R >>\n",
                  pagesObj, pageDims_[i * 2], pageDims_[i * 2 + 1],
                  pageObjs_[i * 2], pageObjs_[i * 2 + 1]));
        endObj();
    }

    {
        const int obj = beginObj();
        if (obj != pagesObj) throw std::runtime_error("PDF: object drift");
        std::string kids = "[";
        for (size_t i = 0; i < nPages; ++i)
            kids += fmt("%d 0 R ", firstPageObj + static_cast<int>(i));
        kids += "]";
        write(fmt("<< /Type /Pages /Count %zu /Kids %s >>\n", nPages,
                  kids.c_str()));
        endObj();
    }
    {
        const int obj = beginObj();
        if (obj != catalogObj) throw std::runtime_error("PDF: object drift");
        write(fmt("<< /Type /Catalog /Pages %d 0 R >>\n", pagesObj));
        endObj();
    }

    const long xrefPos = std::ftell(f_);
    write(fmt("xref\n0 %zu\n", offsets_.size()));
    write("0000000000 65535 f \n");
    for (size_t i = 1; i < offsets_.size(); ++i)
        write(fmt("%010ld 00000 n \n", offsets_[i]));
    write(fmt("trailer\n<< /Size %zu /Root %d 0 R >>\nstartxref\n%ld\n%%%%EOF\n",
              offsets_.size(), catalogObj, xrefPos));
    std::fclose(f_);
    f_ = nullptr;
}

} // namespace grain
