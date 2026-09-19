// Camera RAW input via LibRaw (CR2/CR3, NEF, ARW, DNG, RAF, ORF, RW2, ...).
//
// The file is demosaiced once up front with a neutral development: as-shot
// (camera) white balance, sRGB primaries and gamma, 16 bits per sample.
// That matches the engine's working-space assumption for profile-free
// sources, so RAW files drop straight into the base-characteristics ->
// grain pipeline like any TIFF. Rows are then streamed from the decoded
// buffer. RAW sensors top out around 60-100MP, so holding one decoded
// frame is well within the app's memory envelope (out-of-core streaming
// still applies to everything downstream).
#include <cstring>
#include <memory>
#include <stdexcept>
#include <mutex>
#include <string>

#include <libraw/libraw.h>

#include "io/image_io.h"

namespace grain {

namespace {

[[noreturn]] void fail(const std::string& path, const std::string& msg) {
    throw std::runtime_error("RAW " + path + ": " + msg);
}

RawDevelopOptions g_dev;
std::mutex g_devMutex;

class RawReader final : public ImageReader {
public:
    RawReader(const std::string& path, const RawDevelopOptions& options) {
        // Heap-allocated: the LibRaw object embeds its full decoder state
        // (~0.5MB) by value, which overflows the 512KB default stack of
        // macOS worker threads (the GUI export path runs on one).
        auto rawPtr = std::make_unique<LibRaw>();
        LibRaw& raw = *rawPtr;
        // Neutral development into our working space.
        raw.imgdata.params.use_camera_wb = 1;  // as-shot white balance
        raw.imgdata.params.output_color = 1;   // sRGB primaries
        raw.imgdata.params.output_bps = 16;    // 16-bit output
        raw.imgdata.params.gamm[0] = 1.0 / 2.4; // sRGB transfer curve
        raw.imgdata.params.gamm[1] = 12.92;
        raw.imgdata.params.user_qual = 3;      // AHD demosaic
        // Highlight recovery: 0 clip, 2 blend (recover), 3 rebuild.
        raw.imgdata.params.highlight = options.highlightMode;

        int rc = raw.open_file(path.c_str());
        if (rc != LIBRAW_SUCCESS) fail(path, libraw_strerror(rc));
        rc = raw.unpack();
        if (rc != LIBRAW_SUCCESS) fail(path, libraw_strerror(rc));
        rc = raw.dcraw_process();
        if (rc != LIBRAW_SUCCESS) fail(path, libraw_strerror(rc));

        libraw_processed_image_t* img = raw.dcraw_make_mem_image(&rc);
        if (!img) fail(path, libraw_strerror(rc));
        if (img->type != LIBRAW_IMAGE_BITMAP || img->bits != 16 ||
            img->colors != 3) {
            LibRaw::dcraw_clear_mem(img);
            fail(path, "unexpected decoded format");
        }

        info_.width = img->width;
        info_.height = img->height;
        info_.channels = 3;
        info_.bitDepth = 16;
        pixels_.resize(static_cast<size_t>(img->width) * img->height * 3);
        std::memcpy(pixels_.data(), img->data,
                    pixels_.size() * sizeof(uint16_t));
        LibRaw::dcraw_clear_mem(img);
    }

    const ImageInfo& info() const override { return info_; }

    void readRows(int count, float* dst) override {
        const size_t rowVals = static_cast<size_t>(info_.width) * 3;
        const uint16_t* src = pixels_.data() + pos_ * rowVals;
        size_t n = static_cast<size_t>(count) * rowVals;
        for (size_t i = 0; i < n; ++i)
            dst[i] = src[i] * (1.0f / 65535.0f);
        pos_ += static_cast<size_t>(count);
    }

private:
    ImageInfo info_;
    std::vector<uint16_t> pixels_;
    size_t pos_ = 0;
};

} // namespace

void setRawDevelopOptions(const RawDevelopOptions& o) {
    std::lock_guard<std::mutex> lk(g_devMutex);
    g_dev = o;
}

RawDevelopOptions rawDevelopOptions() {
    std::lock_guard<std::mutex> lk(g_devMutex);
    return g_dev;
}

std::unique_ptr<ImageReader> openRawReader(
    const std::string& path, const RawDevelopOptions& options) {
    return std::make_unique<RawReader>(path, options);
}

bool isRawExtension(const std::string& extLower) {
    static const char* kExts[] = {"dng", "cr2", "cr3", "crw", "nef", "nrw",
                                  "arw", "srf", "sr2", "raf", "orf", "rw2",
                                  "pef", "srw", "x3f", "3fr", "fff", "iiq",
                                  "mrw", "raw", "rwl", "erf", "mos", "kdc",
                                  "dcr"};
    for (const char* e : kExts)
        if (extLower == e) return true;
    return false;
}

} // namespace grain
