// Renders the Tile Studio app icon with the RIP's own screening engine:
// a charcoal squircle holding a 2x3 tiled poster whose tonal gradient is
// turned into real clustered-dot halftone dots, divided by the signature
// amber sheet seams with registration ticks at the corners. Sibling to
// the Grain Studio icon (same squircle + charcoal), distinguished by the
// grid-of-dots motif and the UI amber.
//
//   make_tile_icon [out.png]   (1024x1024 RGBA)
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "io/image_io.h"
#include "screen/screen.h"

using namespace grain;

namespace {

constexpr int N = 1024;

float clampf(float v, float lo, float hi) { return std::clamp(v, lo, hi); }

float sdRoundRect(float x, float y, float hx, float hy, float r) {
    float qx = std::abs(x) - (hx - r);
    float qy = std::abs(y) - (hy - r);
    float ax = std::max(qx, 0.0f), ay = std::max(qy, 0.0f);
    return std::sqrt(ax * ax + ay * ay) + std::min(std::max(qx, qy), 0.0f) - r;
}

} // namespace

int main(int argc, char** argv) {
    std::string out = argc > 1 ? argv[1] : "tile_icon_1024.png";

    // Poster area: 2 columns x 3 rows, centered in the squircle.
    const int cols = 2, rows = 3;
    const int px0 = 232, py0 = 150, px1 = 792, py1 = 874;
    const int pw = px1 - px0, ph = py1 - py0;

    // 1) Poster gradient -> 8-bit gray, then screen it to clustered-dot
    //    halftone with the real engine (the icon is literally RIP output).
    std::vector<uint8_t> pg(static_cast<size_t>(pw) * ph);
    for (int y = 0; y < ph; ++y)
        for (int x = 0; x < pw; ++x) {
            // Diagonal sweep: dark low-left -> light top-right.
            float u = (static_cast<float>(x) / pw + (1.0f - float(y) / ph));
            float g = clampf(0.08f + 0.46f * u, 0.0f, 1.0f);
            pg[static_cast<size_t>(y) * pw + x] =
                static_cast<uint8_t>(g * 255.0f + 0.5f);
        }
    screen::ScreenParams sp;
    sp.type = screen::ScreenType::ClusteredDot;
    sp.dpi = 600;
    sp.lpi = 34.0f; // ~17.6px cell — visibly a halftone at icon scale
    sp.angleDeg = 45.0f;
    screen::BitPlane bp;
    screen::PlaneScreener sc(pw, ph, sp, bp);
    sc.pushRows(pg.data(), ph);

    std::vector<float> rgb(static_cast<size_t>(N) * N * 3);
    std::vector<float> alpha(static_cast<size_t>(N) * N);

    // Amber accent (design-kit #e8a33d) and paper/ink tones.
    const float amber[3] = {0.91f, 0.64f, 0.24f};
    const float paper[3] = {0.92f, 0.91f, 0.87f};
    const float ink[3] = {0.10f, 0.10f, 0.11f};

    const int seamX = px0 + pw / cols;
    const int seamY0 = py0 + ph / rows, seamY1 = py0 + 2 * ph / rows;
    const float seamHalf = 3.0f;

    for (int y = 0; y < N; ++y) {
        for (int x = 0; x < N; ++x) {
            const float cx = x - 511.5f, cy = y - 511.5f;
            const float d = sdRoundRect(cx, cy, 470.0f, 470.0f, 215.0f);
            const float a = clampf(0.5f - d, 0.0f, 1.0f);

            // Charcoal background with a gentle vertical falloff (matches
            // the Grain Studio icon so the two read as a set).
            const float t = static_cast<float>(y) / (N - 1);
            float base = 0.165f - 0.095f * t;
            float r = base, g = base, b = base * 1.04f;

            // Poster: soft-edged paper carrying the halftone dots.
            const float bx =
                clampf(std::min(x - px0, px1 - x) * 0.5f, 0.0f, 1.0f);
            const float by =
                clampf(std::min(y - py0, py1 - y) * 0.5f, 0.0f, 1.0f);
            const float cov = bx * by;
            if (cov > 0.0f) {
                const bool isInk = bp.ink(std::clamp(x - px0, 0, pw - 1),
                                          std::clamp(y - py0, 0, ph - 1));
                const float* c = isInk ? ink : paper;
                r += (c[0] - r) * cov;
                g += (c[1] - g) * cov;
                b += (c[2] - b) * cov;
            }

            // Amber sheet seams — bounded to the poster rect (one
            // interior vertical, two interior horizontal, plus the frame).
            float seam = 0.0f;
            const bool inX = x >= px0 - seamHalf && x <= px1 + seamHalf;
            const bool inY = y >= py0 - seamHalf && y <= py1 + seamHalf;
            if (inY && std::abs(x - seamX) <= seamHalf) seam = 1.0f;
            if (inX && (std::abs(y - seamY0) <= seamHalf ||
                        std::abs(y - seamY1) <= seamHalf))
                seam = 1.0f;
            if (inY && (std::abs(x - px0) <= seamHalf ||
                        std::abs(x - px1) <= seamHalf))
                seam = 1.0f;
            if (inX && (std::abs(y - py0) <= seamHalf ||
                        std::abs(y - py1) <= seamHalf))
                seam = 1.0f;
            if (seam > 0.0f) {
                r = amber[0];
                g = amber[1];
                b = amber[2];
            }

            const size_t i = (static_cast<size_t>(y) * N + x) * 3;
            rgb[i + 0] = r;
            rgb[i + 1] = g;
            rgb[i + 2] = b;
            alpha[static_cast<size_t>(y) * N + x] = a;
        }
    }

    // Compose RGBA (premultiplied) with a soft vignette + squircle mask.
    std::vector<float> rgba(static_cast<size_t>(N) * N * 4);
    for (int y = 0; y < N; ++y)
        for (int x = 0; x < N; ++x) {
            const size_t i = static_cast<size_t>(y) * N + x;
            const float cx = (x - 511.5f) / 512.0f, cy = (y - 511.5f) / 512.0f;
            const float vig =
                1.0f - 0.22f * clampf(
                                   (std::sqrt(cx * cx + cy * cy) - 0.55f) / 0.45f,
                                   0.0f, 1.0f);
            const float a = alpha[i];
            rgba[i * 4 + 0] = rgb[i * 3 + 0] * vig * a;
            rgba[i * 4 + 1] = rgb[i * 3 + 1] * vig * a;
            rgba[i * 4 + 2] = rgb[i * 3 + 2] * vig * a;
            rgba[i * 4 + 3] = a;
        }

    WriterOptions wopt;
    wopt.bitDepth = 8;
    auto writer = openWriter(out, N, N, 4, wopt);
    writer->writeRows(N, rgba.data());
    writer->finish();
    std::printf("wrote %s\n", out.c_str());
    return 0;
}
