#include "screen/gray_space.h"

#include <lcms2.h>

#include <algorithm>
#include <stdexcept>

#include "core/parallel.h"

namespace grain::screen {

namespace {

cmsHPROFILE makeGrayProfile(double gamma) {
    cmsToneCurve* curve = cmsBuildGamma(nullptr, gamma);
    cmsHPROFILE p = cmsCreateGrayProfile(cmsD50_xyY(), curve);
    cmsFreeToneCurve(curve);
    return p;
}

} // namespace

GrayConverter::GrayConverter(const std::vector<uint8_t>& srcIcc, int channels,
                             const GraySpace& gs)
    : ch_(channels) {
    cmsHPROFILE src = nullptr;
    if (!srcIcc.empty()) {
        src = cmsOpenProfileFromMem(
            srcIcc.data(), static_cast<cmsUInt32Number>(srcIcc.size()));
        if (src) {
            const cmsColorSpaceSignature sig = cmsGetColorSpace(src);
            const bool ok = (channels >= 3 && sig == cmsSigRgbData) ||
                            (channels == 1 && sig == cmsSigGrayData);
            if (!ok) {
                cmsCloseProfile(src);
                src = nullptr;
            }
        }
    }
    if (!src) {
        if (channels == 1) return; // untagged gray IS working gray
        src = cmsCreate_sRGBProfile(); // untagged color: assume sRGB
    }

    cmsHPROFILE work = makeGrayProfile(gs.gamma);
    cmsUInt32Number flags = cmsFLAGS_NOCACHE | cmsFLAGS_HIGHRESPRECALC;
    if (gs.blackPointComp) flags |= cmsFLAGS_BLACKPOINTCOMPENSATION;
    const cmsUInt32Number inFmt =
        channels == 1 ? TYPE_GRAY_FLT : TYPE_RGB_FLT;
    xform_ = cmsCreateTransform(src, inFmt, work, TYPE_GRAY_FLT,
                                std::clamp(gs.intent, 0, 3), flags);
    cmsCloseProfile(src);
    cmsCloseProfile(work);
    if (!xform_)
        throw std::runtime_error("gray working-space transform failed");
}

GrayConverter::~GrayConverter() {
    if (xform_) cmsDeleteTransform(static_cast<cmsHTRANSFORM>(xform_));
}

void GrayConverter::toGray(const float* src, float* dst,
                           int64_t pixelCount) const {
    if (!xform_) { // gray pass-through
        std::copy(src, src + pixelCount, dst);
        return;
    }
    if (ch_ == 4) {
        // Strip alpha; LCMS transforms 3-channel runs.
        std::vector<float> rgb(static_cast<size_t>(pixelCount) * 3);
        for (int64_t i = 0; i < pixelCount; ++i) {
            rgb[static_cast<size_t>(i) * 3] = src[i * 4];
            rgb[static_cast<size_t>(i) * 3 + 1] = src[i * 4 + 1];
            rgb[static_cast<size_t>(i) * 3 + 2] = src[i * 4 + 2];
        }
        cmsDoTransform(static_cast<cmsHTRANSFORM>(xform_), rgb.data(), dst,
                       static_cast<cmsUInt32Number>(pixelCount));
        return;
    }
    cmsDoTransform(static_cast<cmsHTRANSFORM>(xform_), src, dst,
                   static_cast<cmsUInt32Number>(pixelCount));
}

GrayReader::GrayReader(std::unique_ptr<ImageReader> src, const GraySpace& gs,
                       int threads)
    : src_(std::move(src)),
      conv_(src_->info().icc, src_->info().channels, gs),
      info_(src_->info()), srcCh_(src_->info().channels),
      threads_(threads) {
    info_.channels = 1;
    info_.icc.clear(); // downstream is working gray by construction
}

void GrayReader::readRows(int count, float* dst) {
    buf_.resize(static_cast<size_t>(count) * info_.width * srcCh_);
    src_->readRows(count, buf_.data());
    const int64_t px = static_cast<int64_t>(count) * info_.width;
    parallelFor(px, threads_, [this, dst](int64_t b, int64_t e) {
        conv_.toGray(buf_.data() + b * srcCh_, dst + b, e - b);
    });
}

std::vector<uint8_t> grayProfileIcc(double gamma) {
    cmsHPROFILE p = makeGrayProfile(gamma);
    cmsUInt32Number n = 0;
    if (!cmsSaveProfileToMem(p, nullptr, &n) || n == 0) {
        cmsCloseProfile(p);
        return {};
    }
    std::vector<uint8_t> bytes(n);
    cmsSaveProfileToMem(p, bytes.data(), &n);
    cmsCloseProfile(p);
    bytes.resize(n);
    return bytes;
}

namespace {
class GrayWriter final : public ImageWriter {
public:
    GrayWriter(std::unique_ptr<ImageWriter> inner, int width,
               const std::vector<uint8_t>& srcIcc, int channels,
               const GraySpace& gs)
        : inner_(std::move(inner)), width_(width),
          conv_(srcIcc, channels, gs) {}
    void writeRows(int count, const float* src) override {
        const int64_t px = static_cast<int64_t>(count) * width_;
        gray_.resize(static_cast<size_t>(px));
        conv_.toGray(src, gray_.data(), px);
        inner_->writeRows(count, gray_.data());
    }
    void finish() override { inner_->finish(); }

private:
    std::unique_ptr<ImageWriter> inner_;
    int width_;
    GrayConverter conv_;
    std::vector<float> gray_;
};
} // namespace

std::unique_ptr<ImageWriter> makeGrayWriter(std::unique_ptr<ImageWriter> inner,
                                            int width,
                                            const std::vector<uint8_t>& srcIcc,
                                            int channels, const GraySpace& gs) {
    return std::make_unique<GrayWriter>(std::move(inner), width, srcIcc,
                                        channels, gs);
}

} // namespace grain::screen
