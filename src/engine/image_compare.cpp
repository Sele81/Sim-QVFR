// Two images' likeness (image_compare.h). The measures are LMU's from games/lmu/mvr_pass_samples.cpp, moved as they were.
#include "image_compare.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace simqvfr {

namespace {

float srgb_to_linear(uint8_t v) {
    const float x = static_cast<float>(v) / 255.0f;
    return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
}

}  // namespace

float compare_half_to_float(uint16_t v) {
    const uint32_t sign = (v >> 15) & 1, exponent = (v >> 10) & 0x1f, mantissa = v & 0x3ff;
    float f;
    if (exponent == 0)
        f = std::ldexp(static_cast<float>(mantissa), -24);
    else if (exponent == 31)
        f = mantissa ? 0.0f : 65504.0f;  // NaN as 0, infinity as the largest half
    else
        f = std::ldexp(static_cast<float>(mantissa | 0x400), static_cast<int>(exponent) - 25);
    return sign ? -f : f;
}

std::vector<float> luminance_rgba16f(const std::vector<uint16_t>& px, unsigned w, unsigned h) {
    std::vector<float> l(static_cast<size_t>(w) * h);
    for (size_t i = 0; i < l.size(); ++i)
        l[i] = std::max(0.0f, 0.2126f * compare_half_to_float(px[i * 4]) + 0.7152f * compare_half_to_float(px[i * 4 + 1]) +
                                  0.0722f * compare_half_to_float(px[i * 4 + 2]));
    return l;
}

ImageComparison compare_luminance(const std::vector<float>& la, const std::vector<float>& lb, unsigned w, unsigned h,
                                  int range) {
    ImageComparison c;
    const int border = range + 8;
    double best = -1, bestMeanA = 0;
    for (int dy = -range; dy <= range; ++dy)
        for (int dx = -range; dx <= range; ++dx) {
            double diff = 0, sumA = 0;
            for (int y = border; y < static_cast<int>(h) - border; y += 4)
                for (int x = border; x < static_cast<int>(w) - border; x += 4) {
                    const float va = la[static_cast<size_t>(y) * w + x];
                    const float vb = lb[static_cast<size_t>(y + dy) * w + (x + dx)];
                    diff += std::fabs(va - vb);
                    sumA += va;
                }
            if (best < 0 || diff < best) {
                best = diff;
                bestMeanA = sumA;
                c.shiftX = dx;
                c.shiftY = dy;
            }
        }
    c.meanDiff = bestMeanA > 0 ? best / bestMeanA : 0;
    double sumA = 0, sumB = 0;
    size_t differing = 0, counted = 0;
    constexpr int kCells = kCompareCells;
    std::vector<double> cellA(kCells * kCells, 0), cellB(kCells * kCells, 0);
    for (int y = border; y < static_cast<int>(h) - border; ++y)
        for (int x = border; x < static_cast<int>(w) - border; ++x) {
            const float va = la[static_cast<size_t>(y) * w + x];
            const float vb = lb[static_cast<size_t>(y + c.shiftY) * w + (x + c.shiftX)];
            sumA += va;
            sumB += vb;
            ++counted;
            if (std::fabs(va - vb) > 0.1f * std::max(va, vb) && std::max(va, vb) > 1e-4f)
                ++differing;
            const int cell = (y * kCells / static_cast<int>(h)) * kCells + x * kCells / static_cast<int>(w);
            cellA[cell] += va;
            cellB[cell] += vb;
        }
    c.brightness = sumA > 0 ? sumB / sumA : 0;
    std::vector<double> ratios;
    for (int i = 0; i < kCells * kCells; ++i)
        if (cellA[i] > 1e-6)
            ratios.push_back(cellB[i] / cellA[i]);
    std::sort(ratios.begin(), ratios.end());
    c.cellMedian = ratios.empty() ? 0 : ratios[ratios.size() / 2];
    c.differingPct = counted ? 100.0 * static_cast<double>(differing) / static_cast<double>(counted) : 0;
    c.ok = true;
    return c;
}

ImageComparison compare_rgba16f(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b, unsigned w, unsigned h,
                                int range) {
    if (a.size() != static_cast<size_t>(w) * h * 4 || b.size() != a.size() || w < 64 || h < 64)
        return {};
    return compare_luminance(luminance_rgba16f(a, w, h), luminance_rgba16f(b, w, h), w, h, range);
}

ImageComparison compare_bgra8(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, unsigned w, unsigned h,
                              int range) {
    if (a.size() != static_cast<size_t>(w) * h * 4 || b.size() != a.size() || w < 64 || h < 64)
        return {};
    float table[256];
    for (int i = 0; i < 256; ++i)
        table[i] = srgb_to_linear(static_cast<uint8_t>(i));
    const auto lum = [&](const std::vector<uint8_t>& px) {
        std::vector<float> l(static_cast<size_t>(w) * h);
        for (size_t i = 0; i < l.size(); ++i)
            l[i] = 0.0722f * table[px[i * 4]] + 0.7152f * table[px[i * 4 + 1]] + 0.2126f * table[px[i * 4 + 2]];
        return l;
    };
    ImageComparison c = compare_luminance(lum(a), lum(b), w, h, range);
    // The bytes themselves at that offset (colour channels; alpha left out).
    const int border = range + 8;
    double sum = 0;
    size_t counted = 0, over = 0;
    for (int y = border; y < static_cast<int>(h) - border; ++y)
        for (int x = border; x < static_cast<int>(w) - border; ++x) {
            const size_t ia = (static_cast<size_t>(y) * w + x) * 4;
            const size_t ib = (static_cast<size_t>(y + c.shiftY) * w + (x + c.shiftX)) * 4;
            int most = 0;
            for (int k = 0; k < 3; ++k) {
                const int d = std::abs(static_cast<int>(a[ia + k]) - static_cast<int>(b[ib + k]));
                most = std::max(most, d);
                sum += d;
            }
            c.maxByte = std::max(c.maxByte, most);
            over += most > 4 ? 1 : 0;
            ++counted;
        }
    c.meanByte = counted ? sum / (3.0 * static_cast<double>(counted)) : 0;
    c.bytesOverPct = counted ? 100.0 * static_cast<double>(over) / static_cast<double>(counted) : 0;
    return c;
}

CellDiffering cell_differing(const std::vector<float>& la, const std::vector<float>& lb, unsigned w, unsigned h,
                             int range, const ImageComparison& c, double tolerance, double dark) {
    CellDiffering out;
    if (!c.ok || la.size() != static_cast<size_t>(w) * h || lb.size() != la.size())
        return out;
    const int border = range + 8;
    constexpr int kCells = kCompareCells;
    std::vector<double> cellA(kCells * kCells, 0), cellB(kCells * kCells, 0);
    std::vector<int> count(kCells * kCells, 0);
    for (int y = border; y < static_cast<int>(h) - border; ++y)
        for (int x = border; x < static_cast<int>(w) - border; ++x) {
            const int cell = (y * kCells / static_cast<int>(h)) * kCells + x * kCells / static_cast<int>(w);
            cellA[cell] += la[static_cast<size_t>(y) * w + x];
            cellB[cell] += lb[static_cast<size_t>(y + c.shiftY) * w + (x + c.shiftX)];
            ++count[cell];
        }
    const double brightness = c.brightness > 0 ? c.brightness : 1.0;
    for (int i = 0; i < kCells * kCells; ++i) {
        if (!count[i])
            continue;
        const double a = cellA[i] / count[i], b = cellB[i] / count[i];
        if (a < dark && b < dark)
            continue;
        ++out.cells;
        const bool off = a < dark ? true : std::fabs(b / a / brightness - 1.0) > tolerance;
        out.differing += off ? 1 : 0;
    }
    out.pct = out.cells ? 100.0 * out.differing / out.cells : 0;
    return out;
}

ImageComparison compare_luminance_levelled(const std::vector<float>& la, const std::vector<float>& lb, unsigned w,
                                           unsigned h, int range, double tolerance, CellDiffering& cells) {
    cells = {};
    if (la.size() != static_cast<size_t>(w) * h || lb.size() != la.size() || w < 64 || h < 64)
        return {};
    double sumA = 0, sumB = 0;
    for (size_t i = 0; i < la.size(); ++i) {
        sumA += la[i];
        sumB += lb[i];
    }
    const double level = sumA > 0 && sumB > 0 ? sumA / sumB : 1.0;
    std::vector<float> levelled(lb.size());
    for (size_t i = 0; i < lb.size(); ++i)
        levelled[i] = static_cast<float>(lb[i] * level);
    ImageComparison c = compare_luminance(la, levelled, w, h, range);
    cells = cell_differing(la, levelled, w, h, range, c, tolerance);
    c.brightness /= level;
    c.cellMedian /= level;
    return c;
}

}  // namespace simqvfr
