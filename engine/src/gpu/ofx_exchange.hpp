#pragma once

#include "gpu.hpp"
#include "spektrafilm/spk_ofx_transfer.hpp"

namespace spk::gpu {
// Acquire returns a borrowed, tightly packed RGBA buffer. The Vulkan queue
// owns it until release. Pass back the same frame to release or abort.
Buffer* acquire_ofx(Gpu*, const ofx::DeviceFrame&, std::string&);
Buffer* ofx_code_table(Gpu*, std::string&);
bool ofx_tiled_fir(Gpu*);
bool release_ofx(Gpu*, const ofx::DeviceFrame&, std::string&);
void abort_ofx(Gpu*, const ofx::DeviceFrame&) noexcept;
}
