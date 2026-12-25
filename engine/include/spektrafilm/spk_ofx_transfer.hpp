#pragma once

// Private static-link interface between the Windows OFX adapter and the
// Vulkan engine. No change to spk_image, spk_result or the public C ABI.
#include "spk_engine.h"
#include <cstdint>
#include <string>

namespace spk { namespace ofx {
struct DeviceFrame {
    const void* input;
    void* output;
    void* stream;
    uint32_t width, height;
    int input_pitch, output_pitch; // bytes from one OFX row to the next
};

struct DeviceStats {
    double acquire_ms = 0, prepare_ms = 0, render_ms = 0, release_ms = 0;
    uint32_t width = 0, height = 0;
    bool changed = true, cached_negative = false;
};

// Caller serializes frames on this engine. The image pointers and stream are
// borrowed only for this call. Session owns its top-down RGB, never CUDA data.
bool render_device(spk_engine* engine, spk_session*& session, const DeviceFrame& frame,
                   const char* params, bool same_time, const char* tier, bool floating,
                   DeviceStats& stats, std::string& error);
}}
