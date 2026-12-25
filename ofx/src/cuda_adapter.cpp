#include "cuda_adapter.hpp"
#include <cuda.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace spektralab { namespace ofx {
namespace {
void check(CUresult rc) {
    if (rc != CUDA_SUCCESS) {
        const char* name = nullptr;
        cuGetErrorName(rc, &name);
        throw std::runtime_error(std::string("CUDA staging failed: ") + (name ? name : "unknown error"));
    }
}

CUdeviceptr first(const void* ptr, int pitch, uint32_t height) {
    return reinterpret_cast<CUdeviceptr>(ptr) - (pitch < 0 ? uint64_t(-int64_t(pitch)) * (height - 1) : 0);
}
}

CudaAdapter::~CudaAdapter() { reset(); }

void CudaAdapter::reset() noexcept {
    if (!pinned_) return;
    CUcontext active = nullptr;
    if (cuCtxGetCurrent(&active) == CUDA_SUCCESS && active == context_) {
        cuMemFreeHost(pinned_);
    } else if (cuCtxPushCurrent(static_cast<CUcontext>(context_)) == CUDA_SUCCESS) {
        cuMemFreeHost(pinned_);
        cuCtxPopCurrent(&active);
    }
    pinned_ = context_ = nullptr;
    bytes_ = 0;
    retry_at_ = {};
}

void CudaAdapter::render(Renderer& renderer, const spk::ofx::DeviceFrame& frame, double time,
                         const std::string& resources, const RenderSettings& settings,
                         RenderQuality quality, RenderStats& stats, std::string& fallback) {
    fallback.clear();
    const uint32_t w = frame.width, h = frame.height;
    const size_t row = size_t(w) * 4 * sizeof(float);
    const auto in_pitch = size_t(std::abs(int64_t(frame.input_pitch)));
    const auto out_pitch = size_t(std::abs(int64_t(frame.output_pitch)));
    if (!w || !h || !frame.input || !frame.output || in_pitch < row || out_pitch < row ||
        h > std::numeric_limits<size_t>::max() / row) throw std::runtime_error("Invalid CUDA layout");
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    CUcontext active = nullptr;
    check(cuCtxGetCurrent(&active));
    if (!active) throw std::runtime_error("No current CUDA context");
    if (context_ != active || bytes_ != row * h) reset();
    const bool reverse = (frame.input_pitch < 0) != (frame.output_pitch < 0);
    static const bool force_staging = [] {
        const char* option = std::getenv("SPEKTRALAB_OFX_CUDA");
        return option && (!std::strcmp(option, "staged") || !std::strcmp(option, "0"));
    }();
    if (!reverse && !force_staging && Clock::now() >= retry_at_) {
        if (renderer.render_device(frame, time, resources, settings, quality, stats, fallback)) {
            reset();
            return;
        }
        retry_at_ = Clock::now() + std::chrono::seconds(5);
    }
    if (!pinned_) {
        check(cuMemAllocHost(&pinned_, row * h));
        context_ = active;
        bytes_ = row * h;
        if (reverse) fallback = "opposite image strides";
        if (force_staging) fallback = "host staging requested";
    }
    auto stream = static_cast<CUstream>(frame.stream);
    CUDA_MEMCPY2D copy{};
    copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.srcDevice = first(frame.input, frame.input_pitch, h);
    copy.srcPitch = in_pitch;
    copy.dstMemoryType = CU_MEMORYTYPE_HOST;
    copy.dstHost = pinned_;
    copy.dstPitch = copy.WidthInBytes = row;
    copy.Height = h;
    check(cuMemcpy2DAsync(&copy, stream));
    check(cuStreamSynchronize(stream));
    auto* data = static_cast<float*>(pinned_);
    src_.resize(h);
    dst_.resize(h);
    for (uint32_t y = 0; y < h; ++y) {
        dst_[y] = data + size_t(frame.input_pitch > 0 ? h-1-y : y) * w * 4;
        src_[y] = dst_[y];
    }
    const auto hash = staged_rgb_hash(src_.data(), w, h, hashes_);
    const auto prepared = Clock::now();
    const auto view = renderer.render_view(data, w, h, time, resources, settings, &stats, nullptr,
                                           quality, &hash, frame.input_pitch > 0, 4);
    const auto rendered = Clock::now();
    // Preserve alpha in-place. Flip once only for opposite stride signs.
    convert_ofx_output_view(dst_.data(), view, src_.data(), w, h);
    if (reverse) {
        for (uint32_t y = 0; y < h / 2; ++y)
            std::swap_ranges(dst_[y], dst_[y] + size_t(w)*4, dst_[h-1-y]);
    }
    copy = {};
    copy.srcMemoryType = CU_MEMORYTYPE_HOST;
    copy.srcHost = data;
    copy.srcPitch = copy.WidthInBytes = row;
    copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.dstDevice = first(frame.output, frame.output_pitch, h);
    copy.dstPitch = out_pitch;
    copy.Height = h;
    check(cuMemcpy2DAsync(&copy, stream));
    check(cuStreamSynchronize(stream));
    stats.transport = "cuda-staged";
    using Millis = std::chrono::duration<double, std::milli>;
    stats.staged_input_ms = Millis(prepared - start).count();
    stats.staged_output_ms = Millis(Clock::now() - rendered).count();
}
}}
