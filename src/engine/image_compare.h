// Two images' likeness, on the CPU: the best alignment within a few pixels, the brightness ratio, the median of 16 x 16
// cells' ratios, the pixels that differ, and (for gamma-encoded 8-bit images) the bytes themselves. Pure maths, no
// Direct3D: LMU's multi-view samples (games/lmu/mvr_pass.h mvr_compare, its gate C) and the mods' compare_regions service
// (mod_api/compare_regions.h) both measure with it. Moved here from games/lmu/mvr_pass_samples.cpp unchanged (2026-12-06;
// tests/image_compare_test.cpp holds LMU's numbers from before the move).
#pragma once

#include <cstdint>
#include <vector>

namespace simqvfr {

struct ImageComparison {
    bool ok = false;
    int shiftX = 0, shiftY = 0;  // b's offset that matches a best (b(x + dx, y + dy) ~ a(x, y)); 0, 0: aligned
    double meanDiff = 0;         // mean |luminance a - b| at that offset, over mean luminance a
    double brightness = 0;       // mean luminance b / a
    double cellMedian = 0;       // median over 16 x 16 cells of b / a
    double differingPct = 0;     // pixels whose luminance differs by more than 10%
    // compare_bgra8 only, at that offset: the largest and mean colour-channel difference (of 255), and the pixels with a
    // channel more than 4 off.
    int maxByte = 0;
    double meanByte = 0, bytesOverPct = 0;
};

// One IEEE half as a float (NaN as 0, infinity as the largest half).
float compare_half_to_float(uint16_t v);
// Rec. 709 luminance of RGBA16F halves (w x h x 4), negatives as 0.
std::vector<float> luminance_rgba16f(const std::vector<uint16_t>& px, unsigned w, unsigned h);
// The measures on two luminance images of w x h; b searched +-range pixels for the best alignment (on every 4th pixel).
// The caller makes sure w and h leave room for the border (range + 8 each side).
ImageComparison compare_luminance(const std::vector<float>& la, const std::vector<float>& lb, unsigned w, unsigned h,
                                  int range);
// a and b: RGBA16F as halves, w x h each (at least 64 x 64; else not ok).
ImageComparison compare_rgba16f(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b, unsigned w, unsigned h,
                                int range = 4);
// The same for two gamma-encoded 8-bit BGRA images (luminance after sRGB decoding), with the bytes' measures.
ImageComparison compare_bgra8(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, unsigned w, unsigned h,
                              int range = 4);

// The cells that differ once the brightness is divided out: the image (less compare_luminance's border) in kCells x
// kCells cells at the comparison's offset, a cell differing when its b / a ratio, over the whole images' brightness
// ratio, is off 1 by more than `tolerance` (0.10: 10%). Cells dark in both (mean luminance under `dark`) aren't counted;
// a cell dark in a only differs when b's isn't.
struct CellDiffering {
    int cells = 0;      // cells counted
    int differing = 0;  // of them over the tolerance
    double pct = 0;     // differing / cells, percent
};
inline constexpr int kCompareCells = 16;
CellDiffering cell_differing(const std::vector<float>& la, const std::vector<float>& lb, unsigned w, unsigned h,
                             int range, const ImageComparison& c, double tolerance, double dark = 1e-4);

// compare_regions' measures (mod_api/compare_regions.h): the alignment searched with b scaled to a's mean luminance first
// (compare_luminance alone takes a brightness change for a shift: a 25% brighter b "aligned" at -1,0), then the
// brightness and the cell median as b / a of the images as they are, and the cells off that brightness by more than
// `tolerance`. `cells` out.
ImageComparison compare_luminance_levelled(const std::vector<float>& la, const std::vector<float>& lb, unsigned w,
                                           unsigned h, int range, double tolerance, CellDiffering& cells);

}  // namespace simqvfr
