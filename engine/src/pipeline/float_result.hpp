#pragma once
#include "image.hpp"
#include "spektrafilm/spk_engine.h"
namespace spk {
// The same materialisation boundary is exercised by direct injected-value
// tests and by the complete render/reprint C API. It does not run a shader.
inline bool materialise_float(gpu::Gpu* gpu, const Image& rgb,
                              spk_float_result* out, std::string& error) {
    if (!out || !rgb.valid() || rgb.c != 3) { error = "invalid float result image"; return false; }
    out->owner = gpu->host_result(rgb.buf.get(), rgb.bytes(), error);
    if (!out->owner) return false;
    out->rgb = static_cast<const float*>(out->owner);
    out->width = rgb.w; out->height = rgb.h; out->row_stride_px = rgb.w;
    return true;
}
}
