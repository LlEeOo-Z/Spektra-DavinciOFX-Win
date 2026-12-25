#pragma once

#include "engine_bridge.hpp"
#include <chrono>

namespace spektralab { namespace ofx {

// The host owns both CUDA images. Stage only when sharing isn't possible.
// Lifetime follows the two-entry effect cache. No pinned storage in the
// normal direct path. A transient failure must not disable sharing forever.
class CudaAdapter {
public:
    CudaAdapter() = default;
    CudaAdapter(const CudaAdapter&) = delete;
    CudaAdapter& operator=(const CudaAdapter&) = delete;
    ~CudaAdapter();

    void render(Renderer&, const spk::ofx::DeviceFrame&, double time, const std::string& resources,
                const RenderSettings&, RenderQuality, RenderStats&, std::string& fallback);
private:
    void reset() noexcept;
    void* pinned_ = nullptr;
    void* context_ = nullptr;
    size_t bytes_ = 0;
    std::chrono::steady_clock::time_point retry_at_{};
    std::vector<const float*> src_;
    std::vector<float*> dst_;
    std::vector<uint64_t> hashes_;
};
}}
