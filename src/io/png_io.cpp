#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include <png.h>

#include "io/image_io.h"
#include "io/writer_fault_injection.h"

namespace grain {

namespace {

// libpng's default error handling prints "filename: message" to stderr and
// longjmps. In a GUI app that output is nowhere, and on the CLI it lands
// between unrelated messages; the throw carries the cause instead. The
// default warning handler is kept, so recoverable or informational
// warnings still reach stderr.
struct PngErrorContext {
    char message[256];
};

void pngErrorToContext(png_structp png, png_const_charp text) {
    auto* ctx = static_cast<PngErrorContext*>(png_get_error_ptr(png));
    if (ctx && text) {
        std::snprintf(ctx->message, sizeof(ctx->message), "%s", text);
    }
    png_longjmp(png, 1);
}

[[noreturn]] void fail(const std::string& path, const std::string& msg) {
    throw std::runtime_error("PNG " + path + ": " + msg);
}

// After setjmp has caught libpng, fail with libpng's own reason when it
// recorded one, so "decode error" becomes "Not a PNG file".
[[noreturn]] void failDecode(const std::string& path, const char* fallback,
                             char* libpngMessage = nullptr) {
    if (libpngMessage && libpngMessage[0] != '\0')
        fail(path, libpngMessage);
    fail(path, fallback);
}

class PngReader final : public ImageReader {
public:
    explicit PngReader(const std::string& path) : path_(path) {
        try {
            fp_ = std::fopen(path.c_str(), "rb");
            if (!fp_) fail(path, "cannot open");
            err_.message[0] = '\0';
            png_ = png_create_read_struct(PNG_LIBPNG_VER_STRING, &err_,
                                          pngErrorToContext, nullptr);
            if (!png_) fail(path, "libpng init failed");
            pngInfo_ = png_create_info_struct(png_);
            if (!pngInfo_) fail(path, "libpng init failed");
            if (setjmp(png_jmpbuf(png_)))
                failDecode(path_, "decode error", err_.message);
            png_init_io(png_, fp_);
            png_read_info(png_, pngInfo_);

            png_uint_32 w, h;
            int bitDepth, colorType, interlaceType;
            png_get_IHDR(png_, pngInfo_, &w, &h, &bitDepth, &colorType,
                         &interlaceType, nullptr, nullptr);
            if (interlaceType != PNG_INTERLACE_NONE)
                fail(path_, "interlaced PNG is unsupported");
            // Normalize exotic layouts to 8/16-bit gray/RGB/RGBA.
            if (colorType == PNG_COLOR_TYPE_PALETTE)
                png_set_palette_to_rgb(png_);
            if (colorType == PNG_COLOR_TYPE_GRAY && bitDepth < 8)
                png_set_expand_gray_1_2_4_to_8(png_);
            const bool hasTransparency =
                png_get_valid(png_, pngInfo_, PNG_INFO_tRNS) != 0;
            if (hasTransparency) png_set_tRNS_to_alpha(png_);
            // Configure every transform before the one allowed update-info
            // call. Gray without alpha stays one channel; gray+alpha (native
            // or tRNS) becomes RGBA so the pipeline never sees two channels.
            const bool grayFamily = colorType == PNG_COLOR_TYPE_GRAY ||
                                    colorType == PNG_COLOR_TYPE_GRAY_ALPHA;
            const bool grayWillHaveAlpha =
                colorType == PNG_COLOR_TYPE_GRAY_ALPHA || hasTransparency;
            const bool promotesGrayAlpha = grayFamily && grayWillHaveAlpha;
            if (promotesGrayAlpha) png_set_gray_to_rgb(png_);

            png_charp name = nullptr;
            png_bytep profile = nullptr;
            png_uint_32 proflen = 0;
            int compression = 0;
            if (png_get_iCCP(png_, pngInfo_, &name, &compression, &profile,
                             &proflen) &&
                proflen > 0) {
                // ICC header bytes 16..19 are the data colour-space
                // signature. A Gray profile cannot describe promoted RGBA.
                const bool grayProfile =
                    proflen >= 20 && profile[16] == 'G' && profile[17] == 'R' &&
                    profile[18] == 'A' && profile[19] == 'Y';
                if (promotesGrayAlpha && grayProfile)
                    fail(path_,
                         "gray-alpha PNG with a Gray ICC profile is unsupported");
                info_.icc.assign(profile, profile + proflen);
            }

            if (bitDepth == 16) png_set_swap(png_); // PNG is big-endian
            png_read_update_info(png_, pngInfo_);

            info_.width = w;
            info_.height = h;
            info_.bitDepth = png_get_bit_depth(png_, pngInfo_);
            info_.channels = png_get_channels(png_, pngInfo_);
            if (info_.channels != 1 && info_.channels != 3 &&
                info_.channels != 4)
                fail(path_, "unsupported channel layout after normalization");

            rowBuf_.resize(png_get_rowbytes(png_, pngInfo_));
        } catch (...) {
            close();
            throw;
        }
    }

    ~PngReader() override { close(); }

    void close() noexcept {
        if (png_) png_destroy_read_struct(&png_, &pngInfo_, nullptr);
        if (fp_) {
            std::fclose(fp_);
            fp_ = nullptr;
        }
    }

    const ImageInfo& info() const override { return info_; }

    void readRows(int count, float* dst) override {
        if (setjmp(png_jmpbuf(png_)))
            failDecode(path_, "decode error", err_.message);
        const int64_t rowVals = info_.width * info_.channels;
        for (int i = 0; i < count; ++i) {
            png_read_row(png_, rowBuf_.data(), nullptr);
            float* out = dst + static_cast<int64_t>(i) * rowVals;
            if (info_.bitDepth == 8) {
                for (int64_t k = 0; k < rowVals; ++k)
                    out[k] = rowBuf_[k] * (1.0f / 255.0f);
            } else {
                const uint16_t* s = reinterpret_cast<const uint16_t*>(rowBuf_.data());
                for (int64_t k = 0; k < rowVals; ++k)
                    out[k] = s[k] * (1.0f / 65535.0f);
            }
        }
    }

private:
    std::string path_;
    PngErrorContext err_;
    FILE* fp_ = nullptr;
    png_structp png_ = nullptr;
    png_infop pngInfo_ = nullptr;
    ImageInfo info_;
    std::vector<uint8_t> rowBuf_;
};

class PngWriter final : public ImageWriter {
public:
    PngWriter(const std::string& path, int64_t w, int64_t h, int channels,
              const WriterOptions& opt)
        : path_(path), width_(w), channels_(channels), bitDepth_(opt.bitDepth) {
        try {
        fp_ = std::fopen(path.c_str(), "wb");
        if (!fp_) fail(path, "cannot open for writing");
        png_ = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        if (!png_) fail(path, "libpng init failed");
        pngInfo_ = png_create_info_struct(png_);
        if (!pngInfo_) fail(path, "libpng init failed");
        if (setjmp(png_jmpbuf(png_)))
            failDecode(path_, "encode error", err_.message);
        png_init_io(png_, fp_);

        int colorType = channels == 1 ? PNG_COLOR_TYPE_GRAY
                        : channels == 3 ? PNG_COLOR_TYPE_RGB
                                        : PNG_COLOR_TYPE_RGBA;
        png_set_IHDR(png_, pngInfo_, static_cast<png_uint_32>(w),
                     static_cast<png_uint_32>(h), bitDepth_, colorType,
                     PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
                     PNG_FILTER_TYPE_DEFAULT);
        if (!opt.icc.empty()) {
            png_set_iCCP(png_, pngInfo_, "embedded", PNG_COMPRESSION_TYPE_BASE,
                         opt.icc.data(), static_cast<png_uint_32>(opt.icc.size()));
        } else {
            png_set_sRGB_gAMA_and_cHRM(png_, pngInfo_, PNG_sRGB_INTENT_RELATIVE);
        }
        if (opt.dpi > 0.0f) {
            auto ppm = static_cast<png_uint_32>(opt.dpi / 0.0254f + 0.5f);
            png_set_pHYs(png_, pngInfo_, ppm, ppm, PNG_RESOLUTION_METER);
        }
        png_write_info(png_, pngInfo_);
        if (bitDepth_ == 16) png_set_swap(png_);
        rowBuf_.resize(static_cast<size_t>(w) * channels * (bitDepth_ / 8));
        } catch (...) {
            cleanupNoThrow();
            throw;
        }
    }

    ~PngWriter() override { cleanupNoThrow(); }

    void cleanupNoThrow() noexcept {
        if (png_) png_destroy_write_struct(&png_, &pngInfo_);
        if (fp_) {
            std::fclose(fp_);
            fp_ = nullptr;
        }
    }

    void writeRows(int count, const float* src) override {
        if (setjmp(png_jmpbuf(png_)))
            failDecode(path_, "encode error", err_.message);
        const int64_t rowVals = width_ * channels_;
        for (int i = 0; i < count; ++i) {
            const float* in = src + static_cast<int64_t>(i) * rowVals;
            if (bitDepth_ == 8) {
                for (int64_t k = 0; k < rowVals; ++k)
                    rowBuf_[k] = static_cast<uint8_t>(
                        std::clamp(in[k], 0.0f, 1.0f) * 255.0f + 0.5f);
            } else {
                uint16_t* s = reinterpret_cast<uint16_t*>(rowBuf_.data());
                for (int64_t k = 0; k < rowVals; ++k)
                    s[k] = static_cast<uint16_t>(
                        std::clamp(in[k], 0.0f, 1.0f) * 65535.0f + 0.5f);
            }
            png_write_row(png_, rowBuf_.data());
        }
    }

    void finish() override {
        if (png_) {
            if (setjmp(png_jmpbuf(png_))) {
                cleanupNoThrow();
                failDecode(path_, "encode error", err_.message);
            }
            png_write_end(png_, nullptr);
            png_destroy_write_struct(&png_, &pngInfo_);
            png_ = nullptr;
            pngInfo_ = nullptr;
        }
        if (fp_) {
            const bool flushed = std::fflush(fp_) == 0;
            const bool injectedFlush = testing::consumeWriterFault(
                testing::WriterFaultPoint::PngFlush);
            const int closeResult = std::fclose(fp_);
            fp_ = nullptr;
            const bool injectedClose = testing::consumeWriterFault(
                testing::WriterFaultPoint::PngClose);
            if (!flushed || closeResult != 0 || injectedFlush || injectedClose)
                fail(path_, "final flush or close failed");
        }
    }

private:
    std::string path_;
    PngErrorContext err_;
    FILE* fp_ = nullptr;
    png_structp png_ = nullptr;
    png_infop pngInfo_ = nullptr;
    int64_t width_;
    int channels_;
    int bitDepth_;
    std::vector<uint8_t> rowBuf_;
};

} // namespace

std::unique_ptr<ImageReader> openPngReader(const std::string& path) {
    return std::make_unique<PngReader>(path);
}
std::unique_ptr<ImageWriter> openPngWriter(const std::string& path, int64_t w,
                                           int64_t h, int channels,
                                           const WriterOptions& opt) {
    return std::make_unique<PngWriter>(path, w, h, channels, opt);
}

} // namespace grain
