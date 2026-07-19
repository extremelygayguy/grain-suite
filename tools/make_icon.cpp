// Renders the Grain Studio app icon with the engine itself: a film-strip
// squircle carrying a tonal ramp, textured by the crystal + film grain
// models, with a halation glow on the bright end.
//
//   make_icon [out.png]   (1024x1024 RGBA)
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "core/pipeline.h"
#include "core/stack.h"
#include "io/image_io.h"

using namespace grain;

namespace {

constexpr int N = 1024;

float clampf(float v, float lo, float hi) { return std::clamp(v, lo, hi); }

// Signed distance to a rounded rectangle centered at the origin.
float sdRoundRect(float x, float y, float hx, float hy, float r) {
    float qx = std::abs(x) - (hx - r);
    float qy = std::abs(y) - (hy - r);
    float ax = std::max(qx, 0.0f), ay = std::max(qy, 0.0f);
    return std::sqrt(ax * ax + ay * ay) + std::min(std::max(qx, qy), 0.0f) - r;
}

const char* kStackJson = R"({
  "grainLayers": [
    {"type": "crystal",
     "parameters": {"grainSize": 3.5, "layers": 5, "filling": 0.5,
                    "variability": 0.3, "seed": 77},
     "opacity": 0.45, "shadows": 0.6},
    {"type": "filmGrain",
     "parameters": {"grainSizePx": 4.0, "iso": 1600, "colorSaturation": 35,
                    "amplitude": 1.0, "seed": 7},
     "opacity": 0.7},
    {"type": "halation",
     "parameters": {"threshold": 0.72, "radiusPx": 55, "strength": 1.5,
                    "tint": [1.0, 0.3, 0.12]},
     "opacity": 0.95}
  ]
})";

} // namespace

int main(int argc, char** argv) {
    std::string out = argc > 1 ? argv[1] : "icon_1024.png";

    std::vector<float> rgb(static_cast<size_t>(N) * N * 3);
    std::vector<float> alpha(static_cast<size_t>(N) * N);

    const float bandY0 = 330.0f, bandY1 = 694.0f; // film image area
    const float bandX0 = 92.0f, bandX1 = 932.0f;

    for (int y = 0; y < N; ++y) {
        for (int x = 0; x < N; ++x) {
            float cx = x - 511.5f, cy = y - 511.5f;
            float d = sdRoundRect(cx, cy, 470.0f, 470.0f, 215.0f);
            float a = clampf(0.5f - d, 0.0f, 1.0f); // squircle coverage

            // Charcoal background, gentle vertical falloff.
            float t = static_cast<float>(y) / (N - 1);
            float base = 0.165f - 0.095f * t;
            float r = base, g = base, b = base * 1.04f;

            // Film image band: warm tonal ramp, soft 2px edges.
            float bx = clampf(std::min(x - bandX0, bandX1 - x) * 0.5f, 0.0f, 1.0f);
            float by = clampf(std::min(y - bandY0, bandY1 - y) * 0.5f, 0.0f, 1.0f);
            float bandCov = bx * by;
            if (bandCov > 0.0f) {
                float u = clampf((x - bandX0) / (bandX1 - bandX0), 0.0f, 1.0f);
                float v = 0.05f + 0.95f * std::pow(u, 0.85f);
                r += (v - r) * bandCov;
                g += (v * 0.96f - g) * bandCov;
                b += (v * 0.90f - b) * bandCov;
            }

            // 35mm perforations, two rows of eight.
            for (float yc : {235.0f, 789.0f}) {
                float ly = y - yc;
                if (std::abs(ly) > 34.0f) continue;
                float lx = std::fmod(static_cast<float>(x) - 144.0f, 105.0f);
                if (lx < 0.0f) lx += 105.0f;
                lx -= 52.5f;
                float hd = sdRoundRect(lx, ly, 31.0f, 23.0f, 12.0f);
                // Only the 8 holes inside the strip width.
                if (x < 113 || x > 953) continue;
                float hole = clampf(0.5f - hd, 0.0f, 1.0f);
                float dark = 0.028f;
                r += (dark - r) * hole;
                g += (dark - g) * hole;
                b += (dark * 1.1f - b) * hole;
            }

            size_t i = (static_cast<size_t>(y) * N + x) * 3;
            rgb[i + 0] = r;
            rgb[i + 1] = g;
            rgb[i + 2] = b;
            alpha[static_cast<size_t>(y) * N + x] = a;
        }
    }

    // Texture it with the real engine.
    GrainStack stack = loadStackFromJson(kStackJson);
    int margin = stackLumaMargin(stack, N);
    std::vector<float> paddedLuma;
    if (margin > 0) {
        int pw = N + 2 * margin;
        paddedLuma.resize(static_cast<size_t>(pw) * pw);
        for (int y = 0; y < pw; ++y) {
            int sy = std::clamp(y - margin, 0, N - 1);
            for (int x = 0; x < pw; ++x) {
                int sx = std::clamp(x - margin, 0, N - 1);
                const float* px = rgb.data() + (static_cast<size_t>(sy) * N + sx) * 3;
                paddedLuma[static_cast<size_t>(y) * pw + x] =
                    0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
            }
        }
    }
    RenderRegion region{0, 0, N, N, N, N};
    applyGrainToRegion(rgb.data(), region, 3, stack, 512, 0,
                       margin > 0 ? paddedLuma.data() : nullptr, margin);

    // Compose RGBA with a soft vignette and the squircle mask.
    std::vector<float> rgba(static_cast<size_t>(N) * N * 4);
    for (int y = 0; y < N; ++y) {
        for (int x = 0; x < N; ++x) {
            size_t i = static_cast<size_t>(y) * N + x;
            float cx = (x - 511.5f) / 512.0f, cy = (y - 511.5f) / 512.0f;
            float vig = 1.0f - 0.22f * clampf((std::sqrt(cx * cx + cy * cy) - 0.55f) / 0.45f,
                                              0.0f, 1.0f);
            float a = alpha[i];
            rgba[i * 4 + 0] = rgb[i * 3 + 0] * vig * a;
            rgba[i * 4 + 1] = rgb[i * 3 + 1] * vig * a;
            rgba[i * 4 + 2] = rgb[i * 3 + 2] * vig * a;
            rgba[i * 4 + 3] = a;
        }
    }

    WriterOptions wopt;
    wopt.bitDepth = 8;
    auto writer = openWriter(out, N, N, 4, wopt);
    writer->writeRows(N, rgba.data());
    writer->finish();
    std::printf("wrote %s\n", out.c_str());
    return 0;
}
