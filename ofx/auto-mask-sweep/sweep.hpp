#pragma once
#include <algorithm>
#include <cmath>

namespace sweep {
inline double progress(double frame, double start, int offsetFrames, int durationFrames) {
    const double t = (frame - start - offsetFrames) / durationFrames;
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    const double s = 1.0 - t;
    const double forward = t * t * t;
    return forward / (forward + s * s * s);
}

inline float mask(double x, double progress, double feather, bool fromRight, bool invert) {
    if (fromRight) x = 1.0 - x;
    double keep;
    if (progress <= 0.0) keep = 1.0;
    else if (progress >= 1.0) keep = 0.0;
    else if (feather == 0.0) keep = x >= progress ? 1.0 : 0.0;
    else {
        // The trailing edge finishes beyond the last pixel even at maximum feather.
        double trailing = progress * (1.0 + feather) - feather;
        // Raised cosine coverage has a flat tangent where it joins each solid region.
        double u = (x - trailing) / feather;
        if (u <= 0) keep = 0;
        else if (u >= 1) keep = 1;
        else keep = 0.5 - 0.5 * std::cos(3.14159265358979323846 * u);
    }
    return static_cast<float>(invert ? 1.0 - keep : keep);
}

enum class Alpha { opaque, straight, premultiplied };

inline void pixel(const float* src, float* dst, float keep, Alpha input, bool premultipliedOutput) {
    const float alpha = input == Alpha::opaque ? 1.0f : src[3];
    const float maskedAlpha = alpha * keep;
    float rgbScale = 1.0f;
    if (premultipliedOutput)
        rgbScale = input == Alpha::premultiplied ? keep : maskedAlpha;
    else if (input == Alpha::premultiplied)
        rgbScale = alpha != 0 ? 1.0f / alpha : 0.0f;
    dst[0] = src[0] * rgbScale;
    dst[1] = src[1] * rgbScale;
    dst[2] = src[2] * rgbScale;
    dst[3] = maskedAlpha;
}
}
