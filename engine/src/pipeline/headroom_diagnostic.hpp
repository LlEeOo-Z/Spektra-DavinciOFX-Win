// Explicit, expensive diagnostic taps. Disabled runs do no readbacks or scans.
#pragma once
#include "image.hpp"
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <limits>
#include <mutex>
#include <vector>

namespace spk {
inline bool headroom_diagnostic(gpu::Gpu* gpu, const Image& image,
                                const char* stage, const char* units, std::string& error) {
    const char* path = std::getenv("SPEKTRAFILM_HEADROOM_LOG");
    if (!path || !*path) return true;
    std::vector<float> pixels(image.elements());
    if (!gpu->read(image.buf.get(), 0, pixels.data(), image.bytes(), error)) return false;
    double lo = std::numeric_limits<double>::infinity(), hi = -lo;
    size_t below = 0, above = 0, nonfinite = 0;
    for (float v : pixels) {
        if (!std::isfinite(v)) { ++nonfinite; continue; }
        lo = std::min(lo, double(v)); hi = std::max(hi, double(v));
        below += v < 0; above += v > 1;
    }
    static std::mutex lock;
    std::lock_guard<std::mutex> guard(lock);
    std::ofstream out(path, std::ios::app);
    if (!out) { error = "cannot open headroom diagnostic log"; return false; }
    out << std::setprecision(10) << "{\"stage\":\"" << stage << "\",\"units\":\"" << units
        << "\",\"width\":" << image.w << ",\"height\":" << image.h
        << ",\"elements\":" << pixels.size() << ",\"min\":";
    if (std::isfinite(lo)) out << lo; else out << "null";
    out << ",\"max\":"; if (std::isfinite(hi)) out << hi; else out << "null";
    out << ",\"below_zero\":" << below << ",\"above_one\":" << above
        << ",\"nonfinite\":" << nonfinite << ",\"samples\":[";
    // The diagnostic chart uses 64 px patches. For real images these are
    // merely sparse centre-row samples, not exposure-labelled patches.
    bool first = true;
    for (uint32_t x = 32; x < image.w; x += 64) {
        if (!first) out << ','; first = false;
        out << '[';
        for (uint32_t c = 0; c < image.c; ++c) {
            if (c) out << ',';
            const float v = pixels[(size_t(image.h / 2) * image.w + x) * image.c + c];
            if (std::isfinite(v)) out << v; else out << "null";
        }
        out << ']';
    }
    out << "]}\n";
    if (!out) { error = "cannot write headroom diagnostic log"; return false; }
    return true;
}
} // namespace spk
