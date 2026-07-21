#include "tile/marks.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>

namespace grain::tile {

namespace {

// 5x7 font, one byte per row, low 5 bits used (MSB of the 5 = leftmost).
struct Glyph {
    char ch;
    uint8_t rows[7];
};
const Glyph kFont[] = {
    {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
    {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},
    {'3', {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
    {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
    {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}},
    {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
    {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},
    {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
    {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
    {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
    {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'J', {0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C}},
    {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
    {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
    {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
    {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}},
    {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
    {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
    {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
    {'/', {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}},
    {'-', {0x00, 0x00, 0x00, 0x0E, 0x00, 0x00, 0x00}},
    {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}},
    {'x', {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11}},
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
};

const Glyph* findGlyph(char c) {
    const char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (const Glyph& g : kFont)
        if (g.ch == u || g.ch == c) return &g;
    return nullptr;
}

void fillRect(int64_t x, int64_t y, int64_t w, int64_t h,
              const PixelSetter& set) {
    for (int64_t yy = y; yy < y + h; ++yy)
        for (int64_t xx = x; xx < x + w; ++xx) set(xx, yy);
}

// Dashed line along one axis. len in px, dash/gap in px.
void dashedV(int64_t x, int64_t y0, int64_t y1, int64_t width, int64_t dash,
             int64_t gap, const PixelSetter& set) {
    for (int64_t y = y0; y < y1; y += dash + gap)
        fillRect(x - width / 2, y, width, std::min(dash, y1 - y), set);
}
void dashedH(int64_t y, int64_t x0, int64_t x1, int64_t width, int64_t dash,
             int64_t gap, const PixelSetter& set) {
    for (int64_t x = x0; x < x1; x += dash + gap)
        fillRect(x, y - width / 2, std::min(dash, x1 - x), width, set);
}

void cross(int64_t cx, int64_t cy, int64_t arm, int64_t width,
           const PixelSetter& set) {
    fillRect(cx - arm, cy - width / 2, 2 * arm + 1, width, set);
    fillRect(cx - width / 2, cy - arm, width, 2 * arm + 1, set);
}

} // namespace

int64_t drawText(const char* text, int64_t x, int64_t y, int scale,
                 const PixelSetter& set) {
    int64_t cx = x;
    for (const char* p = text; *p; ++p) {
        const Glyph* g = findGlyph(*p);
        if (g && set) {
            for (int row = 0; row < 7; ++row)
                for (int col = 0; col < 5; ++col)
                    if (g->rows[row] & (0x10 >> col))
                        fillRect(cx + static_cast<int64_t>(col) * scale,
                                 y + static_cast<int64_t>(row) * scale, scale,
                                 scale, set);
        }
        cx += 6LL * scale; // 5 wide + 1 gap
    }
    return cx - x;
}

void drawSheetMarks(const PosterLayout& lo, const SheetTile& t,
                    const MarkOptions& opt, const PixelSetter& set) {
    const int dpi = lo.dpi;
    auto px = [dpi](double mm) {
        return static_cast<int64_t>(mmToPx(mm, dpi) + 0.5);
    };
    const int64_t w = lo.sheetPxW, h = lo.sheetPxH;
    const int64_t hair = std::max<int64_t>(1, px(0.08)); // hairline
    const int64_t dash = px(2.0), gap = px(2.0);

    if (opt.trim) {
        // Cut lines on the visible flaps (left/top zones of this sheet).
        if (t.ovLeft > 0) {
            const int64_t x = t.ovLeft / 2;
            dashedV(x, 0, h, hair, dash, gap, set);
            fillRect(x - hair, 0, hair * 2, px(4.0), set);      // end ticks
            fillRect(x - hair, h - px(4.0), hair * 2, px(4.0), set);
        }
        if (t.ovTop > 0) {
            const int64_t y = t.ovTop / 2;
            dashedH(y, 0, w, hair, dash, gap, set);
            fillRect(0, y - hair, px(4.0), hair * 2, set);
            fillRect(w - px(4.0), y - hair, px(4.0), hair * 2, set);
        }
    }

    if (opt.reg) {
        // Crosses in the covered zones only (hidden after assembly).
        const int64_t arm = px(2.0), lw = std::max<int64_t>(1, px(0.15));
        if (t.ovRight > 0) {
            const int64_t cx = w - t.ovRight / 2;
            for (int i = 1; i <= 3; ++i)
                cross(cx, h * i / 4, arm, lw, set);
        }
        if (t.ovBottom > 0) {
            const int64_t cy = h - t.ovBottom / 2;
            for (int i = 1; i <= 3; ++i)
                cross(w * i / 4, cy, arm, lw, set);
        }
    }

    if (opt.label) {
        // "R2C1 3/6" in a covered zone; ~2.5mm tall.
        const int scale =
            std::max(1, static_cast<int>(mmToPx(2.5, dpi) / 7.0));
        std::string text = t.label;
        if (opt.totalPages > 0)
            text += " " + std::to_string(t.pageIndex + 1) + "/" +
                    std::to_string(opt.totalPages);
        const int64_t textW = 6LL * scale * static_cast<int64_t>(text.size());
        const int64_t textH = 7LL * scale;
        if (t.ovBottom > 0 && t.ovBottom > textH + px(1.0)) {
            drawText(text.c_str(), px(6.0), h - t.ovBottom / 2 - textH / 2,
                     scale, set);
        } else if (t.ovRight > 0 && t.ovRight > textH + px(1.0)) {
            // Vertical stack in the right zone, one glyph per line.
            int64_t y = px(6.0);
            const int64_t x = w - t.ovRight / 2 - (5LL * scale) / 2;
            for (char c : text) {
                if (c != ' ') {
                    const char s[2] = {c, 0};
                    drawText(s, x, y, scale, set);
                }
                y += 8LL * scale;
            }
        }
        (void)textW;
    }
}

} // namespace grain::tile
