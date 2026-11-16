#include "core/base_adjust.h"

#include <algorithm>
#include <cmath>

#include "core/color.h"

namespace grain {

float ChannelLevels::apply(float e) const {
    e = std::clamp((e - inBlack) / std::max(inWhite - inBlack, 1e-3f), 0.0f,
                   1.0f);
    if (gamma != 1.0f)
        e = std::pow(e, 1.0f / std::clamp(gamma, 0.1f, 10.0f));
    return outBlack + e * (outWhite - outBlack);
}

bool BasePointOps::isIdentity() const {
    bool chIdentity = levelsCh[0].isIdentity() && levelsCh[1].isIdentity() &&
                      levelsCh[2].isIdentity() && curveCh[0].empty() &&
                      curveCh[1].empty() && curveCh[2].empty();
    return temp == 0.0f && tint == 0.0f && gamma == 1.0f &&
           levels.isIdentity() && chIdentity && brightness == 0.0f &&
           contrast == 0.0f && highlights == 0.0f && shadows == 0.0f &&
           hdrHighlight == 0.0f && hdrShadow == 0.0f && hdrWhite == 0.0f &&
           hdrBlack == 0.0f && saturation == 0.0f && vibrancy == 0.0f &&
           curve.empty() && curveLuma.empty();
}

void BasePointOps::apply(float* rows, int pixelCount, int channels) const {
    if (isIdentity()) return;
    // lookVersion >= 2 runs the reordered contiguous stages; 1 keeps the
    // legacy interleaved order below so existing presets render identically.
    if (lookVersion >= 2) {
        applyStage(rows, pixelCount, channels, BaseStage::All);
        return;
    }
    const bool color = channels >= 3;

    // White balance gains, luma-normalized so overall brightness holds.
    float rG = 1.0f, gG = 1.0f, bG = 1.0f;
    bool wb = color && (temp != 0.0f || tint != 0.0f);
    if (wb) {
        rG = 1.0f + 0.30f * temp + 0.10f * tint;
        gG = 1.0f - 0.20f * tint;
        bG = 1.0f - 0.30f * temp + 0.10f * tint;
        float lumaGain = 0.2126f * rG + 0.7152f * gG + 0.0722f * bG;
        rG /= lumaGain;
        gG /= lumaGain;
        bG /= lumaGain;
    }

    float invGamma = 1.0f / std::clamp(gamma, 0.2f, 3.0f);
    float bright = std::clamp(brightness, -1.0f, 1.0f);
    float brightK = std::exp2(std::abs(bright));
    float con = std::clamp(contrast, -1.0f, 1.0f);
    float sat = std::clamp(saturation, -1.0f, 1.0f);
    float vib = std::clamp(vibrancy, -1.0f, 1.0f);
    // Recovery bells: e^3(1-e)^2 peaks in the highlights (~0.6), e^2(1-e)^3
    // in the shadows (~0.4); both are flat-zero at 0 and 1 so endpoints
    // stay pinned. The 7.235 gain is the largest that keeps the mapping
    // monotone across the full -1..1 slider range.
    float hi = std::clamp(highlights, -1.0f, 1.0f);
    float sh = std::clamp(shadows, -1.0f, 1.0f);
    // Capture One-style HDR toning. Strong "C1" geometry (kH=0.32, kS=0.68,
    // gain 0.66 ≈ 0.94x the monotone cap → min slope ~0.10, safely below
    // inversion). White is a gain about 0 with a soft shoulder; Black an
    // offset with a soft toe. Because the soft-clips are not identity at
    // unity, White/Black are blended toward the input by |slider| so the
    // neutral position is bit-exact and there is no jump leaving zero.
    float hHi = std::clamp(hdrHighlight, -1.0f, 1.0f);
    float hSh = std::clamp(hdrShadow, -1.0f, 1.0f);
    float hW = std::clamp(hdrWhite, -1.0f, 1.0f), hWA = std::abs(hW);
    float hBk = std::clamp(hdrBlack, -1.0f, 1.0f), hBA = std::abs(hBk);
    float gW = hW != 0.0f ? 1.0f / (1.0f - 0.375f * hW) : 1.0f;
    float blk = 0.15f * hBk;
    bool doLevels = !levels.isIdentity();
    bool anyChLevels = !levelsCh[0].isIdentity() || !levelsCh[1].isIdentity() ||
                       !levelsCh[2].isIdentity();
    bool anyChCurve = !curveCh[0].empty() || !curveCh[1].empty() ||
                      !curveCh[2].empty();

    auto tone = [&](float e) {
        e = std::clamp(e, 0.0f, 1.0f);
        if (gamma != 1.0f) e = std::pow(e, invGamma);
        if (doLevels) e = levels.apply(e);
        if (bright > 0.0f)
            e = 1.0f - std::pow(1.0f - e, brightK);
        else if (bright < 0.0f)
            e = std::pow(e, brightK);
        if (con > 0.0f)
            e = e + (e * e * (3.0f - 2.0f * e) - e) * con;
        else if (con < 0.0f)
            e = e + (0.5f + (e - 0.5f) * 0.6f - e) * -con;
        if (hi != 0.0f) {
            float o = 1.0f - e;
            e += hi * 7.235f * e * e * e * o * o;
        }
        if (sh != 0.0f) {
            float o = 1.0f - e;
            e += sh * 7.235f * e * e * o * o * o;
        }
        if (hi != 0.0f || sh != 0.0f) e = std::clamp(e, 0.0f, 1.0f);
        // HDR toning: recover highlights, lift shadows, then set endpoints.
        if (hHi != 0.0f) {
            float d = e - 0.32f;
            if (d > 0.0f) {
                if (hHi > 0.0f) e -= 0.66f * hHi * d * d;
                else e -= 0.66f * hHi * d * d * (1.0f - e) / 0.68f;
            }
        }
        if (hSh != 0.0f) {
            float d = 0.68f - e;
            if (d > 0.0f) {
                if (hSh > 0.0f) e += 0.66f * hSh * d * d;
                else e += 0.66f * hSh * d * d * e / 0.68f;
            }
        }
        if (hBk != 0.0f) { // black point: offset + soft toe, blended to identity
            float y = (e - blk) / (1.0f - blk);
            float fb = y >= 0.15f ? y : 0.15f * std::exp((y - 0.15f) / 0.15f);
            e += hBA * (fb - e);
        }
        if (hW != 0.0f) { // white point: gain + soft shoulder, blended
            float y = gW * e;
            float fw =
                y <= 0.75f ? y : 1.0f - 0.25f * std::exp(-(y - 0.75f) / 0.25f);
            e += hWA * (fw - e);
        }
        if (!curve.empty()) e = std::clamp(curve.eval(e), 0.0f, 1.0f);
        return e;
    };

    for (int i = 0; i < pixelCount; ++i) {
        float* px = rows + static_cast<int64_t>(i) * channels;
        if (wb) {
            // Multiplicative gains belong in linear light.
            float r = srgbToLinear(std::clamp(px[0], 0.0f, 1.0f)) * rG;
            float g = srgbToLinear(std::clamp(px[1], 0.0f, 1.0f)) * gG;
            float b = srgbToLinear(std::clamp(px[2], 0.0f, 1.0f)) * bG;
            px[0] = linearToSrgb(r);
            px[1] = linearToSrgb(g);
            px[2] = linearToSrgb(b);
        }
        int nc = color ? 3 : 1;
        for (int c = 0; c < nc; ++c) px[c] = tone(px[c]);
        if (color) {
            if (anyChLevels)
                for (int c = 0; c < 3; ++c)
                    if (!levelsCh[c].isIdentity())
                        px[c] = levelsCh[c].apply(px[c]);
            if (anyChCurve)
                for (int c = 0; c < 3; ++c)
                    if (!curveCh[c].empty())
                        px[c] = std::clamp(curveCh[c].eval(px[c]), 0.0f, 1.0f);
            if (!curveLuma.empty()) {
                float y = 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
                float dy = std::clamp(curveLuma.eval(y), 0.0f, 1.0f) - y;
                for (int c = 0; c < 3; ++c)
                    px[c] = std::clamp(px[c] + dy, 0.0f, 1.0f);
            }
        } else if (!curveLuma.empty()) {
            px[0] = std::clamp(curveLuma.eval(px[0]), 0.0f, 1.0f);
        }
        if (color && (sat != 0.0f || vib != 0.0f)) {
            float y = 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
            float mx = std::max({px[0], px[1], px[2]});
            float mn = std::min({px[0], px[1], px[2]});
            float satNow = mx > 1e-4f ? (mx - mn) / mx : 0.0f;
            // Vibrancy boosts muted colors hardest; saturation is uniform.
            float f = (1.0f + sat) * (1.0f + vib * (1.0f - satNow));
            for (int c = 0; c < 3; ++c)
                px[c] = std::clamp(y + (px[c] - y) * f, 0.0f, 1.0f);
        }
    }
}

void BasePointOps::applyStage(float* rows, int pixelCount, int channels,
                              BaseStage stage) const {
    const bool color = channels >= 3;
    const int nc = color ? 3 : 1;

    // Same coefficients as apply(); the only difference is the order in
    // which the stages run (master levels and the RGB curve move to their
    // own contiguous stages instead of being welded inside the tone chain).
    float rG = 1.0f, gG = 1.0f, bG = 1.0f;
    bool wb = color && (temp != 0.0f || tint != 0.0f);
    if (wb) {
        rG = 1.0f + 0.30f * temp + 0.10f * tint;
        gG = 1.0f - 0.20f * tint;
        bG = 1.0f - 0.30f * temp + 0.10f * tint;
        float lumaGain = 0.2126f * rG + 0.7152f * gG + 0.0722f * bG;
        rG /= lumaGain;
        gG /= lumaGain;
        bG /= lumaGain;
    }
    float invGamma = 1.0f / std::clamp(gamma, 0.2f, 3.0f);
    float bright = std::clamp(brightness, -1.0f, 1.0f);
    float brightK = std::exp2(std::abs(bright));
    float con = std::clamp(contrast, -1.0f, 1.0f);
    float sat = std::clamp(saturation, -1.0f, 1.0f);
    float vib = std::clamp(vibrancy, -1.0f, 1.0f);
    float hi = std::clamp(highlights, -1.0f, 1.0f);
    float sh = std::clamp(shadows, -1.0f, 1.0f);
    float hHi = std::clamp(hdrHighlight, -1.0f, 1.0f);
    float hSh = std::clamp(hdrShadow, -1.0f, 1.0f);
    float hW = std::clamp(hdrWhite, -1.0f, 1.0f), hWA = std::abs(hW);
    float hBk = std::clamp(hdrBlack, -1.0f, 1.0f), hBA = std::abs(hBk);
    float gW = hW != 0.0f ? 1.0f / (1.0f - 0.375f * hW) : 1.0f;
    float blk = 0.15f * hBk;
    bool doLevels = !levels.isIdentity();
    bool anyChLevels = !levelsCh[0].isIdentity() || !levelsCh[1].isIdentity() ||
                       !levelsCh[2].isIdentity();
    bool anyChCurve = !curveCh[0].empty() || !curveCh[1].empty() ||
                      !curveCh[2].empty();

    // The scalar tone chain WITHOUT master levels or the RGB curve — those
    // now live in the Levels and Curves stages respectively.
    auto toneScalar = [&](float e) {
        e = std::clamp(e, 0.0f, 1.0f);
        if (gamma != 1.0f) e = std::pow(e, invGamma);
        if (bright > 0.0f)
            e = 1.0f - std::pow(1.0f - e, brightK);
        else if (bright < 0.0f)
            e = std::pow(e, brightK);
        if (con > 0.0f)
            e = e + (e * e * (3.0f - 2.0f * e) - e) * con;
        else if (con < 0.0f)
            e = e + (0.5f + (e - 0.5f) * 0.6f - e) * -con;
        if (hi != 0.0f) {
            float o = 1.0f - e;
            e += hi * 7.235f * e * e * e * o * o;
        }
        if (sh != 0.0f) {
            float o = 1.0f - e;
            e += sh * 7.235f * e * e * o * o * o;
        }
        if (hi != 0.0f || sh != 0.0f) e = std::clamp(e, 0.0f, 1.0f);
        if (hHi != 0.0f) {
            float d = e - 0.32f;
            if (d > 0.0f) {
                if (hHi > 0.0f) e -= 0.66f * hHi * d * d;
                else e -= 0.66f * hHi * d * d * (1.0f - e) / 0.68f;
            }
        }
        if (hSh != 0.0f) {
            float d = 0.68f - e;
            if (d > 0.0f) {
                if (hSh > 0.0f) e += 0.66f * hSh * d * d;
                else e += 0.66f * hSh * d * d * e / 0.68f;
            }
        }
        if (hBk != 0.0f) {
            float y = (e - blk) / (1.0f - blk);
            float fb = y >= 0.15f ? y : 0.15f * std::exp((y - 0.15f) / 0.15f);
            e += hBA * (fb - e);
        }
        if (hW != 0.0f) {
            float y = gW * e;
            float fw =
                y <= 0.75f ? y : 1.0f - 0.25f * std::exp(-(y - 0.75f) / 0.25f);
            e += hWA * (fw - e);
        }
        return e;
    };

    const bool doTone = stage == BaseStage::Tone || stage == BaseStage::All;
    const bool doLevelsStage =
        stage == BaseStage::Levels || stage == BaseStage::All;
    const bool doCurves = stage == BaseStage::Curves || stage == BaseStage::All;
    const bool doFinish = stage == BaseStage::Finish || stage == BaseStage::All;

    for (int i = 0; i < pixelCount; ++i) {
        float* px = rows + static_cast<int64_t>(i) * channels;
        if (doTone) {
            if (wb) {
                float r = srgbToLinear(std::clamp(px[0], 0.0f, 1.0f)) * rG;
                float g = srgbToLinear(std::clamp(px[1], 0.0f, 1.0f)) * gG;
                float b = srgbToLinear(std::clamp(px[2], 0.0f, 1.0f)) * bG;
                px[0] = linearToSrgb(r);
                px[1] = linearToSrgb(g);
                px[2] = linearToSrgb(b);
            }
            for (int c = 0; c < nc; ++c) px[c] = toneScalar(px[c]);
        }
        if (doLevelsStage) {
            if (doLevels)
                for (int c = 0; c < nc; ++c) px[c] = levels.apply(px[c]);
            if (color && anyChLevels)
                for (int c = 0; c < 3; ++c)
                    if (!levelsCh[c].isIdentity())
                        px[c] = levelsCh[c].apply(px[c]);
        }
        if (doCurves) {
            if (!curve.empty())
                for (int c = 0; c < nc; ++c)
                    px[c] = std::clamp(curve.eval(px[c]), 0.0f, 1.0f);
            if (color && anyChCurve)
                for (int c = 0; c < 3; ++c)
                    if (!curveCh[c].empty())
                        px[c] = std::clamp(curveCh[c].eval(px[c]), 0.0f, 1.0f);
            if (!curveLuma.empty()) {
                if (color) {
                    float y =
                        0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
                    float dy = std::clamp(curveLuma.eval(y), 0.0f, 1.0f) - y;
                    for (int c = 0; c < 3; ++c)
                        px[c] = std::clamp(px[c] + dy, 0.0f, 1.0f);
                } else {
                    px[0] = std::clamp(curveLuma.eval(px[0]), 0.0f, 1.0f);
                }
            }
        }
        if (doFinish && color && (sat != 0.0f || vib != 0.0f)) {
            float y = 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
            float mx = std::max({px[0], px[1], px[2]});
            float mn = std::min({px[0], px[1], px[2]});
            float satNow = mx > 1e-4f ? (mx - mn) / mx : 0.0f;
            float f = (1.0f + sat) * (1.0f + vib * (1.0f - satNow));
            for (int c = 0; c < 3; ++c)
                px[c] = std::clamp(y + (px[c] - y) * f, 0.0f, 1.0f);
        }
    }
}

} // namespace grain
