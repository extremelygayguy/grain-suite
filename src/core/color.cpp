#include "core/color.h"

#include <lcms2.h>

#include <memory>
#include <stdexcept>
#include <string>

namespace grain {

namespace {

cmsHPROFILE makeLinearSrgbProfile() {
    cmsCIExyY d65 = {0.3127, 0.3290, 1.0};
    cmsCIExyYTRIPLE primaries = {
        {0.6400, 0.3300, 1.0},
        {0.3000, 0.6000, 1.0},
        {0.1500, 0.0600, 1.0},
    };
    cmsToneCurve* linear = cmsBuildGamma(nullptr, 1.0);
    cmsToneCurve* curves[3] = {linear, linear, linear};
    cmsHPROFILE p = cmsCreateRGBProfile(&d65, &primaries, curves);
    cmsFreeToneCurve(linear);
    return p;
}

// The gray counterpart of makeLinearSrgbProfile(): a linear (gamma 1.0)
// working profile so the ICC transform lands directly in the same linear
// working space toLinear()/fromLinear() use for RGB, instead of a
// Photoshop-style encoded gray gamma.
cmsHPROFILE makeLinearGrayProfile() {
    cmsCIExyY d65 = {0.3127, 0.3290, 1.0};
    cmsToneCurve* linear = cmsBuildGamma(nullptr, 1.0);
    cmsHPROFILE p = cmsCreateGrayProfile(&d65, linear);
    cmsFreeToneCurve(linear);
    return p;
}

// RAII so a thrown validation error can't leak a partially-built profile or
// transform (the manual close/delete-on-every-branch pattern this replaces
// gets that wrong the moment a new early-exit is added).
struct CmsProfileDeleter {
    void operator()(void* p) const {
        if (p) cmsCloseProfile(static_cast<cmsHPROFILE>(p));
    }
};
using CmsProfilePtr = std::unique_ptr<void, CmsProfileDeleter>;

struct CmsTransformDeleter {
    void operator()(void* p) const {
        if (p) cmsDeleteTransform(static_cast<cmsHTRANSFORM>(p));
    }
};
using CmsTransformPtr = std::unique_ptr<void, CmsTransformDeleter>;

// What an embedded ICC profile (if any) actually is, established once by
// inspecting it — never inferred from the request or silently assumed.
enum class ProfileDisposition { Untagged, RGB, Gray };

} // namespace

const float* srgbToLinearLut() {
    static const std::vector<float> lut = [] {
        std::vector<float> t(65536);
        for (int i = 0; i < 65536; ++i)
            t[static_cast<size_t>(i)] = srgbToLinear(i / 65535.0f);
        return t;
    }();
    return lut.data();
}

const float* linearToSrgbLut() {
    static const std::vector<float> lut = [] {
        std::vector<float> t(65536);
        for (int i = 0; i < 65536; ++i)
            t[static_cast<size_t>(i)] = linearToSrgb(i / 65535.0f);
        return t;
    }();
    return lut.data();
}

ColorManager::ColorManager(const std::vector<uint8_t>& iccProfile, int channels)
    : channels_(channels) {
    // What this image's ICC handling must be, from the request alone —
    // established before a single byte of `iccProfile` is inspected.
    // Untagged: no embedded profile; both RGB and gray fall back to the
    // built-in sRGB transfer curve in toLinear()/fromLinear() (the
    // documented convention for an unlabeled source in this pipeline).
    const ProfileDisposition disp = iccProfile.empty() ? ProfileDisposition::Untagged
                                    : channels < 3      ? ProfileDisposition::Gray
                                                        : ProfileDisposition::RGB;
    if (disp == ProfileDisposition::Untagged) return;

    CmsProfilePtr src(cmsOpenProfileFromMem(
        iccProfile.data(), static_cast<cmsUInt32Number>(iccProfile.size())));
    if (!src)
        throw std::runtime_error(
            "embedded ICC profile is malformed (" +
            std::to_string(iccProfile.size()) + " byte(s), unreadable by LCMS)");

    const cmsColorSpaceSignature sig = cmsGetColorSpace(src.get());
    const cmsColorSpaceSignature wantSig =
        disp == ProfileDisposition::Gray ? cmsSigGrayData : cmsSigRgbData;
    if (sig != wantSig)
        throw std::runtime_error(
            std::string("embedded ICC profile's color space does not match "
                        "the image (expected ") +
            (disp == ProfileDisposition::Gray ? "Gray" : "RGB") + ", " +
            std::to_string(channels) + " channel(s)) — the source bytes are "
            "unchanged; pick a different profile before re-importing");

    CmsProfilePtr work(disp == ProfileDisposition::Gray
                            ? makeLinearGrayProfile()
                            : makeLinearSrgbProfile());

    // RGBA rows use the *_FLT alpha-preserving layout; gray uses the
    // correct 1-channel LCMS format instead of RGB format over gray data.
    cmsUInt32Number fmt = disp == ProfileDisposition::Gray ? TYPE_GRAY_FLT
                          : channels == 4                  ? TYPE_RGBA_FLT
                                                            : TYPE_RGB_FLT;
    cmsUInt32Number flags = cmsFLAGS_NOCACHE | cmsFLAGS_HIGHRESPRECALC;
    if (channels == 4) flags |= cmsFLAGS_COPY_ALPHA; // alpha is never colour

    CmsTransformPtr fwd(cmsCreateTransform(src.get(), fmt, work.get(), fmt,
                                           INTENT_RELATIVE_COLORIMETRIC, flags));
    CmsTransformPtr inv(cmsCreateTransform(work.get(), fmt, src.get(), fmt,
                                           INTENT_RELATIVE_COLORIMETRIC, flags));
    if (!fwd || !inv)
        throw std::runtime_error(
            "failed to create the ICC transform for the embedded profile");

    fwd_ = fwd.release();
    inv_ = inv.release();
}

ColorManager::~ColorManager() {
    if (fwd_) cmsDeleteTransform(static_cast<cmsHTRANSFORM>(fwd_));
    if (inv_) cmsDeleteTransform(static_cast<cmsHTRANSFORM>(inv_));
}

void ColorManager::toLinear(float* row, int pixelCount) const {
    if (fwd_) {
        cmsDoTransform(static_cast<cmsHTRANSFORM>(fwd_), row, row,
                       static_cast<cmsUInt32Number>(pixelCount));
        return;
    }
    int n = pixelCount * channels_;
    for (int i = 0; i < n; ++i) {
        if (channels_ == 4 && (i & 3) == 3) continue; // skip alpha
        row[i] = srgbToLinear(row[i]);
    }
}

void ColorManager::fromLinear(float* row, int pixelCount) const {
    if (inv_) {
        cmsDoTransform(static_cast<cmsHTRANSFORM>(inv_), row, row,
                       static_cast<cmsUInt32Number>(pixelCount));
        return;
    }
    int n = pixelCount * channels_;
    for (int i = 0; i < n; ++i) {
        if (channels_ == 4 && (i & 3) == 3) continue;
        row[i] = linearToSrgb(row[i]);
    }
}

} // namespace grain
