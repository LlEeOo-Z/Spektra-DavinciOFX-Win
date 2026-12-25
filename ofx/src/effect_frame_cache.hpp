#pragma once

#include "engine_bridge.hpp"
#ifdef SPK_OFX_CUDA
#include "cuda_adapter.hpp"
#endif
#include <array>
#include <mutex>

namespace spektralab { namespace ofx {

struct EffectFrame {
    Renderer renderer;
#ifdef SPK_OFX_CUDA
    CudaAdapter cuda;
#endif
    std::vector<float> input;
    std::vector<const float*> input_rows;
    std::vector<uint64_t> row_hashes;
    PackedInputKey input_key;
    std::vector<float*> output_rows;
};

class EffectFrameCache {
public:
    EffectFrameCache() = default;
    EffectFrameCache(const EffectFrameCache&) = delete;
    EffectFrameCache& operator=(const EffectFrameCache&) = delete;
    ~EffectFrameCache() { purge(); }

    // Keep the current shot and one neighbour (a transition or a return to
    // the previous shot). Active renders pin their own frame through the OFX
    // output copy; evicting an entry never waits for a host callback.
    std::shared_ptr<EffectFrame> acquire(size_t input_elements = 0) {
        auto& cache = recent();
        std::shared_ptr<EffectFrame> retired;
        std::lock_guard<std::mutex> lock(cache.mutex);
        auto& current = cache.entries[0];
        auto& previous = cache.entries[1];
        if (current.owner == this) return current.frame;
        if (previous.owner != this) {
            auto fresh = std::make_shared<EffectFrame>();
            // The adapter overwrites every input pixel before use. Recycle
            // this allocation only when no callback can still read it.
            if (previous.frame && previous.frame.unique() &&
                previous.frame->input.capacity() == input_elements)
                fresh->input.swap(previous.frame->input);
            retired = std::move(previous.frame);
            previous = {this, std::move(fresh)};
        }
        std::swap(current, previous);
        return current.frame;
    }

    void purge() {
        auto& cache = recent();
        // Destroy the renderer/session after unlocking. GPU cleanup can take
        // the engine mutex; it must never hold the recency mutex while doing so.
        std::shared_ptr<EffectFrame> retired;
        std::lock_guard<std::mutex> lock(cache.mutex);
        auto& current = cache.entries[0];
        auto& previous = cache.entries[1];
        if (current.owner == this) std::swap(current, previous);
        if (previous.owner == this) {
            retired = std::move(previous.frame);
            previous.owner = nullptr;
        }
    }
private:
    struct Entry {
        const EffectFrameCache* owner = nullptr;
        std::shared_ptr<EffectFrame> frame;
    };
    struct Recent {
        std::mutex mutex;
        std::array<Entry, 2> entries{};
    };
    static Recent& recent() {
        static Recent cache;
        return cache;
    }
};

}} // namespace spektralab::ofx
