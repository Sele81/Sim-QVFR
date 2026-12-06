// The image comparison's maths (engine/image_compare.h), moved out of LMU's multi-view sample code: LMU's measures on
// fixed inputs exactly as before the move (the values below were printed by lmu::mvr_compare and mvr_compare_bgra8 as
// they were in LMU's own sources, feature/ac-sdk-additions 7d8b9c14), and the cell measure compare_regions logs.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "games/lmu/mvr_pass.h"
#include "test_util.h"

namespace {

// RGBA16F halves of a value (positive, normal range; exact for the test's values).
uint16_t to_half(float f) {
    if (!(f > 0))
        return 0;
    int e = 0;
    const float m = std::frexp(f, &e);  // f = m * 2^e, m in [0.5, 1)
    const int exponent = e - 1 + 15;
    if (exponent <= 0)
        return 0;
    const auto mantissa = static_cast<uint32_t>(std::lround((m * 2 - 1) * 1024)) & 0x3ff;
    return static_cast<uint16_t>((exponent << 10) | mantissa);
}

std::vector<uint16_t> halves(unsigned w, unsigned h, int shiftX, int shiftY, float scale) {
    std::vector<uint16_t> px(static_cast<size_t>(w) * h * 4);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
            const double sx = static_cast<double>(x) - shiftX, sy = static_cast<double>(y) - shiftY;
            const double v = 0.5 + 0.3 * std::sin(sx * 0.19) * std::cos(sy * 0.23) + 0.15 * std::sin((sx - sy) * 0.07);
            for (int c = 0; c < 3; ++c)
                px[(static_cast<size_t>(y) * w + x) * 4 + c] = to_half(static_cast<float>(v * scale * (1.0 - 0.1 * c)));
            px[(static_cast<size_t>(y) * w + x) * 4 + 3] = to_half(1.0f);
        }
    return px;
}

std::vector<uint8_t> bytes(unsigned w, unsigned h, int shiftX, int shiftY, int add) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
            const double sx = static_cast<double>(x) - shiftX, sy = static_cast<double>(y) - shiftY;
            const double v = 128 + 60 * std::sin(sx * 0.21) * std::cos(sy * 0.17) + 30 * std::sin((sx + sy) * 0.05);
            for (int c = 0; c < 3; ++c)
                px[(static_cast<size_t>(y) * w + x) * 4 + c] =
                    static_cast<uint8_t>(std::lround(std::fmin(255.0, std::fmax(0.0, v - 10 * c + add))));
            px[(static_cast<size_t>(y) * w + x) * 4 + 3] = 255;
        }
    return px;
}

// LMU's numbers on these inputs before the move (printed by lmu::mvr_compare / mvr_compare_bgra8 at 7d8b9c14 with
// %.17g): every field, exactly.
struct Golden {
    const char* name;
    int shiftX, shiftY;
    double meanDiff, brightness, cellMedian, differingPct;
    int maxByte;
    double meanByte, bytesOverPct;
};
constexpr Golden kGolden[] = {
    {"halves_same", 0, 0, 0, 1, 1, 0, 0, 0, 0},
    {"halves_moved", 3, -2, 0, 1, 1, 0, 0, 0, 0},
    {"halves_bright", -1, 0, 0.24968996863572299, 1.2496663646053832, 1.2497208511156555, 93.645833333333329, 0, 0, 0},
    {"halves_moved_dim", 0, 1, 0.19989926610515987, 0.80024677228946062, 0.80005288818132914, 93.697405329593266, 0, 0, 0},
    {"bytes_same", 0, 0, 0, 1, 1, 0, 0, 0, 0},
    {"bytes_moved", -3, 2, 0, 1, 1, 0, 0, 0, 0},
    {"bytes_added", 0, 0, 0.11988045854259842, 1.1198152794116458, 1.1313197490417397, 73.873106060606062, 7, 7, 100},
    {"bytes_moved_added", 2, 1, 0.08072685910580911, 0.91940917922510845, 0.91297973166256607, 36.23861566484517, 5, 5,
     100},
};

void expect(const Golden& g, const lmu::MvrComparison& c, const char* who) {
    char what[256];
    std::snprintf(what, sizeof(what), "%s %s: every measure exactly as LMU's before the move (shift %+d,%+d brightness %.17g)",
                  who, g.name, c.shiftX, c.shiftY, c.brightness);
    check(c.ok && c.shiftX == g.shiftX && c.shiftY == g.shiftY && c.meanDiff == g.meanDiff &&
              c.brightness == g.brightness && c.cellMedian == g.cellMedian && c.differingPct == g.differingPct &&
              c.maxByte == g.maxByte && c.meanByte == g.meanByte && c.bytesOverPct == g.bytesOverPct,
          what);
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    const unsigned w = 144, h = 112;
    const std::vector<uint16_t> a = halves(w, h, 0, 0, 1.0f);
    const std::vector<uint16_t> halvesB[4] = {a, halves(w, h, 3, -2, 1.0f), halves(w, h, 0, 0, 1.25f),
                                             halves(w, h, -1, 1, 0.8f)};
    const int halvesRange[4] = {4, 4, 4, 2};
    const std::vector<uint8_t> b = bytes(w, h, 0, 0, 0);
    const std::vector<uint8_t> bytesB[4] = {b, bytes(w, h, -3, 2, 0), bytes(w, h, 0, 0, 7), bytes(w, h, 2, 1, -5)};
    const int bytesRange[4] = {4, 4, 4, 3};
    for (int i = 0; i < 4; ++i) {
        expect(kGolden[i], lmu::mvr_compare(a, halvesB[i], w, h, halvesRange[i]), "lmu::mvr_compare");
        expect(kGolden[i], simqvfr::compare_rgba16f(a, halvesB[i], w, h, halvesRange[i]), "engine compare_rgba16f");
        expect(kGolden[4 + i], lmu::mvr_compare_bgra8(b, bytesB[i], w, h, bytesRange[i]), "lmu::mvr_compare_bgra8");
        expect(kGolden[4 + i], simqvfr::compare_bgra8(b, bytesB[i], w, h, bytesRange[i]), "engine compare_bgra8");
    }
    check(!simqvfr::compare_rgba16f(a, a, 63, h).ok && !simqvfr::compare_bgra8(b, b, w, h - 1).ok,
          "sizes too small or not the images': not ok, as before");

    // The cell measure compare_regions logs: brightness divided out first.
    const std::vector<float> la = simqvfr::luminance_rgba16f(a, w, h);
    {
        const simqvfr::ImageComparison c = simqvfr::compare_luminance(la, la, w, h, 4);
        const simqvfr::CellDiffering d = simqvfr::cell_differing(la, la, w, h, 4, c, 0.10);
        check(d.cells > 150 && d.differing == 0 && d.pct == 0, "cells: an image with itself, none differ");
    }
    {
        const std::vector<float> lb = simqvfr::luminance_rgba16f(halves(w, h, 0, 0, 0.7f), w, h);
        simqvfr::CellDiffering d;
        const simqvfr::ImageComparison c = simqvfr::compare_luminance_levelled(la, lb, w, h, 4, 0.10, d);
        char what[160];
        std::snprintf(what, sizeof(what),
                      "levelled: 30%% darker everywhere: aligned at %+d,%+d, brightness %.3f, cell median %.3f, %d of %d "
                      "cells differ",
                      c.shiftX, c.shiftY, c.brightness, c.cellMedian, d.differing, d.cells);
        check(c.shiftX == 0 && c.shiftY == 0 && close_to(c.brightness, 0.7, 0.01) && close_to(c.cellMedian, 0.7, 0.01) &&
                  d.differing == 0,
              what);
    }
    {
        const std::vector<float> lb = simqvfr::luminance_rgba16f(halves(w, h, 2, 0, 1.0f), w, h);
        simqvfr::CellDiffering d;
        const simqvfr::ImageComparison c = simqvfr::compare_luminance_levelled(la, lb, w, h, 4, 0.10, d);
        char what[160];
        std::snprintf(what, sizeof(what), "levelled: moved 2 px: aligned at %+d,%+d, brightness %.4f, %d cells differ",
                      c.shiftX, c.shiftY, c.brightness, d.differing);
        check(c.shiftX == 2 && c.shiftY == 0 && close_to(c.brightness, 1.0, 0.01) && d.differing == 0, what);
    }
    {
        // A sixteenth of the image (a quarter each way) dimmed by half: the brightness drops ~3%, which the other cells
        // stay within once it is divided out; the dimmed cells differ.
        std::vector<float> lb = la;
        for (unsigned y = 0; y < h / 4; ++y)
            for (unsigned x = 0; x < w / 4; ++x)
                lb[static_cast<size_t>(y) * w + x] *= 0.5f;
        simqvfr::ImageComparison c = simqvfr::compare_luminance(la, lb, w, h, 4);
        c.shiftX = c.shiftY = 0;
        const simqvfr::CellDiffering d = simqvfr::cell_differing(la, lb, w, h, 4, c, 0.10);
        char what[160];
        std::snprintf(what, sizeof(what), "cells: a sixteenth dimmed by half: %.1f%% of the cells differ (brightness %.3f)",
                      d.pct, c.brightness);
        check(d.pct > 3 && d.pct < 10 && c.brightness < 0.99, what);
    }
    return test_result();
}
