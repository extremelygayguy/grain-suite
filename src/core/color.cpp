#include "core/color.h"

#include <lcms2.h>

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
    // ICC transforms only for color images; gray sources use the sRGB curve,
    // which matches typical gamma-2.2 gray profiles closely enough for grain.
    if (iccProfile.empty() || channels < 3) return;

    cmsHPROFILE src = cmsOpenProfileFromMem(
        iccProfile.data(), static_cast<cmsUInt32Number>(iccProfile.size()));
    if (!src) return;
    if (cmsGetColorSpace(src) != cmsSigRgbData) {
        cmsCloseProfile(src);
        return;
    }
    cmsHPROFILE work = makeLinearSrgbProfile();

    // RGBA rows use the *_FLT alpha-preserving layouts.
    cmsUInt32Number fmt = channels == 4 ? TYPE_RGBA_FLT : TYPE_RGB_FLT;
    cmsUInt32Number flags = cmsFLAGS_NOCACHE | cmsFLAGS_HIGHRESPRECALC;
    if (channels == 4) flags |= cmsFLAGS_COPY_ALPHA;

    fwd_ = cmsCreateTransform(src, fmt, work, fmt,
                              INTENT_RELATIVE_COLORIMETRIC, flags);
    inv_ = cmsCreateTransform(work, fmt, src, fmt,
                              INTENT_RELATIVE_COLORIMETRIC, flags);
    cmsCloseProfile(src);
    cmsCloseProfile(work);
    if (!fwd_ || !inv_) {
        if (fwd_) cmsDeleteTransform(static_cast<cmsHTRANSFORM>(fwd_));
        if (inv_) cmsDeleteTransform(static_cast<cmsHTRANSFORM>(inv_));
        fwd_ = inv_ = nullptr;
    }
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
