#include <algorithm>
#include <cstring>
#include <stdexcept>

#include <tiffio.h>

#include "io/image_io.h"
#include "io/writer_fault_injection.h"

namespace grain {

namespace {

[[noreturn]] void fail(const std::string& path, const std::string& msg) {
    throw std::runtime_error("TIFF " + path + ": " + msg);
}

class TiffReader final : public ImageReader {
public:
    explicit TiffReader(const std::string& path) : path_(path) {
        tif_ = TIFFOpen(path.c_str(), "r");
        if (!tif_) fail(path, "cannot open");
        try {
        if (TIFFIsTiled(tif_))
            fail(path, "tiled TIFF input is not supported yet; "
                       "re-save as strip-based TIFF");

        uint32_t w = 0, h = 0;
        uint16_t spp = 1, bps = 8, photometric = PHOTOMETRIC_MINISBLACK;
        uint16_t planar = PLANARCONFIG_CONTIG, sampleFormat = SAMPLEFORMAT_UINT;
        uint16_t orientation = ORIENTATION_TOPLEFT;
        TIFFGetField(tif_, TIFFTAG_IMAGEWIDTH, &w);
        TIFFGetField(tif_, TIFFTAG_IMAGELENGTH, &h);
        TIFFGetFieldDefaulted(tif_, TIFFTAG_SAMPLESPERPIXEL, &spp);
        TIFFGetFieldDefaulted(tif_, TIFFTAG_BITSPERSAMPLE, &bps);
        TIFFGetFieldDefaulted(tif_, TIFFTAG_PHOTOMETRIC, &photometric);
        TIFFGetFieldDefaulted(tif_, TIFFTAG_PLANARCONFIG, &planar);
        TIFFGetFieldDefaulted(tif_, TIFFTAG_SAMPLEFORMAT, &sampleFormat);
        TIFFGetFieldDefaulted(tif_, TIFFTAG_ORIENTATION, &orientation);

        if (planar != PLANARCONFIG_CONTIG) fail(path, "planar TIFF not supported");
        if (orientation != ORIENTATION_TOPLEFT)
            fail(path, "orientation requires rotation or mirroring; unsupported");
        if (sampleFormat != SAMPLEFORMAT_UINT) fail(path, "only unsigned integer samples supported");
        if (bps != 8 && bps != 16) fail(path, "only 8/16-bit supported");
        if (spp == 1) {
            if (photometric != PHOTOMETRIC_MINISBLACK &&
                photometric != PHOTOMETRIC_MINISWHITE)
                fail(path, "one sample requires gray photometric metadata");
        } else if (spp == 3) {
            if (photometric != PHOTOMETRIC_RGB)
                fail(path, "three samples require RGB photometric metadata");
        } else if (spp == 4) {
            if (photometric != PHOTOMETRIC_RGB)
                fail(path, "four samples require RGB photometric metadata");
            uint16_t extraCount = 0;
            uint16_t* extraTypes = nullptr;
            if (!TIFFGetField(tif_, TIFFTAG_EXTRASAMPLES,
                              &extraCount, &extraTypes) ||
                extraCount != 1 || !extraTypes)
                fail(path, "RGBA requires exactly one alpha extra sample");
            if (extraTypes[0] == EXTRASAMPLE_ASSOCALPHA)
                associatedAlpha_ = true;
            else if (extraTypes[0] != EXTRASAMPLE_UNASSALPHA)
                fail(path, "unsupported TIFF extra sample; alpha association required");
        } else {
            fail(path, "only gray/RGB/RGBA supported");
        }

        invert_ = photometric == PHOTOMETRIC_MINISWHITE;
        info_.width = w;
        info_.height = h;
        info_.channels = spp;
        info_.bitDepth = bps;
        info_.alphaAssociation = spp == 4
            ? AlphaAssociation::Unassociated : AlphaAssociation::None;

        uint32_t iccLen = 0;
        const void* iccData = nullptr;
        if (TIFFGetField(tif_, TIFFTAG_ICCPROFILE, &iccLen, &iccData) && iccLen > 0) {
            info_.icc.assign(static_cast<const uint8_t*>(iccData),
                             static_cast<const uint8_t*>(iccData) + iccLen);
        }
        scanline_.resize(TIFFScanlineSize64(tif_));
        } catch (...) {
            TIFFClose(tif_);
            tif_ = nullptr;
            throw;
        }
    }

    ~TiffReader() override { if (tif_) TIFFClose(tif_); }

    const ImageInfo& info() const override { return info_; }

    void readRows(int count, float* dst) override {
        const int64_t rowVals = info_.width * info_.channels;
        for (int i = 0; i < count; ++i) {
            if (TIFFReadScanline(tif_, scanline_.data(), static_cast<uint32_t>(row_)) < 0)
                fail(path_, "read error at row " + std::to_string(row_));
            float* out = dst + static_cast<int64_t>(i) * rowVals;
            if (info_.bitDepth == 8) {
                const uint8_t* s = scanline_.data();
                for (int64_t k = 0; k < rowVals; ++k)
                    out[k] = s[k] * (1.0f / 255.0f);
            } else {
                const uint16_t* s = reinterpret_cast<const uint16_t*>(scanline_.data());
                for (int64_t k = 0; k < rowVals; ++k)
                    out[k] = s[k] * (1.0f / 65535.0f);
            }
            if (invert_)
                for (int64_t k = 0; k < rowVals; ++k) out[k] = 1.0f - out[k];
            if (associatedAlpha_) {
                for (int64_t x = 0; x < info_.width; ++x) {
                    float* px = out + x * 4;
                    const float alpha = px[3];
                    if (alpha <= 0.0f) {
                        px[0] = px[1] = px[2] = 0.0f;
                    } else {
                        px[0] = std::clamp(px[0] / alpha, 0.0f, 1.0f);
                        px[1] = std::clamp(px[1] / alpha, 0.0f, 1.0f);
                        px[2] = std::clamp(px[2] / alpha, 0.0f, 1.0f);
                    }
                }
            }
            ++row_;
        }
    }

private:
    std::string path_;
    TIFF* tif_ = nullptr;
    ImageInfo info_;
    std::vector<uint8_t> scanline_;
    int64_t row_ = 0;
    bool invert_ = false;
    bool associatedAlpha_ = false;
};

class TiffWriter final : public ImageWriter {
public:
    TiffWriter(const std::string& path, int64_t w, int64_t h, int channels,
               const WriterOptions& opt)
        : path_(path), width_(w), channels_(channels), bitDepth_(opt.bitDepth) {
        // BigTIFF when the raster could exceed classic TIFF's 4GB limit.
        double bytes = static_cast<double>(w) * static_cast<double>(h) *
                       channels * (bitDepth_ / 8);
        tif_ = TIFFOpen(path.c_str(), bytes > 3.5e9 ? "w8" : "w");
        if (!tif_) fail(path, "cannot open for writing");
        try {

        TIFFSetField(tif_, TIFFTAG_IMAGEWIDTH, static_cast<uint32_t>(w));
        TIFFSetField(tif_, TIFFTAG_IMAGELENGTH, static_cast<uint32_t>(h));
        TIFFSetField(tif_, TIFFTAG_SAMPLESPERPIXEL, static_cast<uint16_t>(channels));
        TIFFSetField(tif_, TIFFTAG_BITSPERSAMPLE, static_cast<uint16_t>(bitDepth_));
        TIFFSetField(tif_, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_UINT);
        TIFFSetField(tif_, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif_, TIFFTAG_PHOTOMETRIC,
                     channels >= 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK);
        TIFFSetField(tif_, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
        if (channels == 4) {
            uint16_t extra = EXTRASAMPLE_UNASSALPHA;
            TIFFSetField(tif_, TIFFTAG_EXTRASAMPLES, 1, &extra);
        }
        uint16_t comp = COMPRESSION_ADOBE_DEFLATE;
        if (opt.compression == "none") comp = COMPRESSION_NONE;
        else if (opt.compression == "lzw") comp = COMPRESSION_LZW;
        TIFFSetField(tif_, TIFFTAG_COMPRESSION, comp);
        if (comp != COMPRESSION_NONE)
            TIFFSetField(tif_, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL);
        TIFFSetField(tif_, TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(tif_, 0));
        if (opt.dpi > 0.0f) {
            TIFFSetField(tif_, TIFFTAG_RESOLUTIONUNIT, RESUNIT_INCH);
            TIFFSetField(tif_, TIFFTAG_XRESOLUTION, opt.dpi);
            TIFFSetField(tif_, TIFFTAG_YRESOLUTION, opt.dpi);
        }
        if (!opt.icc.empty())
            TIFFSetField(tif_, TIFFTAG_ICCPROFILE,
                         static_cast<uint32_t>(opt.icc.size()), opt.icc.data());
        TIFFSetField(tif_, TIFFTAG_SOFTWARE, "GrainTextureGenerator 0.1");
        scanline_.resize(static_cast<size_t>(width_) * channels * (bitDepth_ / 8));
        } catch (...) {
            TIFFClose(tif_);
            tif_ = nullptr;
            throw;
        }
    }

    ~TiffWriter() override { if (tif_) TIFFClose(tif_); }

    void writeRows(int count, const float* src) override {
        const int64_t rowVals = width_ * channels_;
        for (int i = 0; i < count; ++i) {
            const float* in = src + static_cast<int64_t>(i) * rowVals;
            if (bitDepth_ == 8) {
                uint8_t* s = scanline_.data();
                for (int64_t k = 0; k < rowVals; ++k)
                    s[k] = static_cast<uint8_t>(
                        std::clamp(in[k], 0.0f, 1.0f) * 255.0f + 0.5f);
            } else {
                uint16_t* s = reinterpret_cast<uint16_t*>(scanline_.data());
                for (int64_t k = 0; k < rowVals; ++k)
                    s[k] = static_cast<uint16_t>(
                        std::clamp(in[k], 0.0f, 1.0f) * 65535.0f + 0.5f);
            }
            if (TIFFWriteScanline(tif_, scanline_.data(), static_cast<uint32_t>(row_)) < 0)
                fail(path_, "write error at row " + std::to_string(row_));
            ++row_;
        }
    }

    void finish() override {
        if (tif_) {
            const bool flushed = TIFFFlush(tif_) == 1;
            const bool injected = testing::consumeWriterFault(
                testing::WriterFaultPoint::TiffFlush);
            TIFFClose(tif_);
            tif_ = nullptr;
            if (!flushed || injected) fail(path_, "final flush failed");
        }
    }

private:
    std::string path_;
    TIFF* tif_ = nullptr;
    int64_t width_;
    int channels_;
    int bitDepth_;
    int64_t row_ = 0;
    std::vector<uint8_t> scanline_;
};

} // namespace

std::unique_ptr<ImageReader> openTiffReader(const std::string& path) {
    return std::make_unique<TiffReader>(path);
}
std::unique_ptr<ImageWriter> openTiffWriter(const std::string& path, int64_t w,
                                            int64_t h, int channels,
                                            const WriterOptions& opt) {
    return std::make_unique<TiffWriter>(path, w, h, channels, opt);
}

} // namespace grain
