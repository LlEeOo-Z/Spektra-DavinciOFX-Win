// Keep 18 clip instances alive, as on a graded multi-shot timeline. Optional
// input is consecutive 960x540 RGB24 frames per file, clip-00.rgb ... 17,
// or 3840x2160 frames with --uhd. File lengths define the shot durations.
#include "effect_frame_cache.hpp"
#include "../../engine/src/core/json.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace spektralab { namespace ofx { std::string bridge_memory_report_for_probe(); }}
using namespace spektralab::ofx;

namespace {
void check(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }
using Clock = std::chrono::steady_clock;

uint64_t fingerprint(RenderView v) {
    const size_t bytes = size_t(v.width) * (v.rgb32 ? 3 * sizeof(float) : 4 * sizeof(uint16_t));
    uint64_t hash = 14695981039346656037ULL;
    for (uint32_t y = 0; y < v.height; ++y) {
        const size_t row = size_t(y) * v.row_stride_px;
        const void* start = v.rgb32 ? static_cast<const void*>(v.rgb32 + row * 3)
                                    : static_cast<const void*>(v.rgba16 + row * 4);
        auto data = static_cast<const unsigned char*>(start);
        for (size_t i = 0; i < bytes; ++i) hash = (hash ^ data[i]) * 1099511628211ULL;
    }
    return hash;
}

spk::Json memory() {
    spk::Json report;
    std::string error;
    check(spk::Json::parse(bridge_memory_report_for_probe(), report, error), "invalid memory report");
    check(report.path("persistent.sessions").is_array(), "missing session accounting");
    return report;
}
}

int main(int argc, char** argv) try {
    check(argc >= 2 && argc <= 4, "usage: clip_cache_probe <resources> [RGB24 directory [--uhd|--reference]]");
    const bool files = argc >= 3;
    const std::string mode = argc == 4 ? argv[3] : "";
    const bool uhd = mode == "--uhd";
    const bool reference = mode == "--reference";
    check(mode.empty() || uhd || reference, "unknown probe mode");
    const uint32_t w = uhd ? 3840 : (files ? 960 : 128);
    const uint32_t h = uhd ? 2160 : (files ? 540 : 72);
    std::array<EffectFrameCache, 18> clips;
    // The reference arm reproduces 0.13 ownership: one renderer and input
    // allocation per live clip until destruction. Both arms use the same engine.
    std::array<std::shared_ptr<EffectFrame>, 18> per_clip;
    std::array<std::weak_ptr<EffectFrame>, 18> observed;
    std::vector<unsigned char> rgb(size_t(w) * h * 3);
    std::vector<float> first_input;
    uint64_t first_hash = 0;
    RenderSettings settings;
    settings.auto_exposure = false;
    settings.halation_active = false;
    RenderStats stats;
    std::cout << "clip,frames,sessions,source_bytes,negative_bytes,live_output_bytes,input_bytes,render_ms,checksum\n";
    for (size_t shot = 0; shot < clips.size(); ++shot) {
        std::ifstream source;
        int frames = 6;
        if (files) {
            std::ostringstream path;
            path << argv[2] << "/clip-" << std::setfill('0') << std::setw(2) << shot << ".rgb";
            source.open(path.str(), std::ios::binary | std::ios::ate);
            check(bool(source), "missing source clip");
            const std::streamoff bytes = source.tellg();
            const auto frame_bytes = static_cast<std::streamoff>(rgb.size());
            check(bytes > 0 && bytes % frame_bytes == 0 &&
                  bytes / frame_bytes <= std::numeric_limits<int>::max(), "invalid raw clip length");
            frames = static_cast<int>(bytes / frame_bytes);
            source.seekg(0);
        }
        settings.float_output = shot % 2 != 0;
        settings.print_exposure = 1.0 + 0.01 * shot;
        double ms = 0;
        uint64_t clip_hash = 0;
        for (int t = 0; t < frames; ++t) {
            if (files) check(bool(source.read(reinterpret_cast<char*>(rgb.data()), rgb.size())), "short clip");
            else for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = uint8_t(i + 7 * shot + 13 * t);
            const auto start = Clock::now();
            if (reference && !per_clip[shot]) per_clip[shot] = std::make_shared<EffectFrame>();
            auto frame = reference ? per_clip[shot] : clips[shot].acquire(size_t(w) * h * 4);
            const auto acquired = Clock::now();
            observed[shot] = frame;
            frame->input.resize(size_t(w) * h * 4);
            for (size_t i = 0; i < size_t(w) * h; ++i) {
                for (int c = 0; c < 3; ++c) frame->input[4*i+c] = rgb[3*i+c] / 255.0f;
                frame->input[4*i+3] = 1;
            }
            const auto before = Clock::now();
            auto view = frame->renderer.render_view(frame->input.data(), w, h, t, argv[1], settings, &stats);
            ms += std::chrono::duration<double,std::milli>(acquired-start + (Clock::now()-before)).count();
            check(t == 0 ? stats.opened_new_session : stats.replaced_frame, "unexpected cross-frame cache use");
            const uint64_t hash = fingerprint(view);
            clip_hash = (clip_hash ^ hash) * 1099511628211ULL;
            if (!shot && !t) { first_input = frame->input; first_hash = hash; }
        }
        const auto report = memory();
        size_t scratch = 0;
        for (const auto& owner : observed) if (auto f = owner.lock()) scratch += sizeof(float)*f->input.capacity();
        std::cout << shot+1 << ',' << frames << ',' << report.path("persistent.sessions").items().size() << ','
                  << uint64_t(report.path("persistent.source_bytes").as_double()) << ','
                  << uint64_t(report.path("persistent.cached_negative_bytes").as_double()) << ','
                  << uint64_t(report.path("pool.cpu_result_live_bytes").as_double()) << ','
                  << scratch << ',' << ms << ',' << std::hex << clip_hash << std::dec << '\n';
    }
    if (reference) {
        check(memory().path("persistent.sessions").items().size() == clips.size(), "incomplete reference run");
        return 0;
    }
    check(memory().path("persistent.sessions").items().size() == 2, "idle clip sessions grew past two");
    check(observed.front().expired() && !observed[16].expired() && !observed[17].expired(), "wrong clips retained");
    settings.float_output = false;
    settings.print_exposure = 1.0;
    auto pinned = clips.front().acquire();
    auto view = pinned->renderer.render_view(first_input.data(), w, h, 0, argv[1], settings, &stats);
    check(stats.opened_new_session && fingerprint(view) == first_hash, "revisited clip did not rebuild exactly");
    pinned->renderer.render_view(first_input.data(), w, h, 0, argv[1], settings, &stats);
    check(stats.result_cache_hit, "repeated render missed warm clip");
    // The previous slot must be promoted on access. Alternating two effects
    // across a dissolve should keep both negatives.
    check(clips[17].acquire() == observed[17].lock(), "transition neighbour lost");
    check(clips.front().acquire() == pinned, "alternating owners lost the current frame");
    clips[17].purge();
    check(observed[17].expired(), "purging the neighbour retained its frame");
    // Other callbacks may evict an entry while its borrowed view is being
    // copied to Resolve. Pinning lasts through that copy, including a purge.
    std::async(std::launch::async, [&] {
        clips[4].acquire();
        clips[5].acquire();
    }).get();
    check(fingerprint(view) == first_hash, "eviction invalidated an active output view");
    pinned.reset();
    {
        EffectFrameCache temporary;
        auto f = temporary.acquire();
        const auto active = f->renderer.render_view(first_input.data(), w, h, 0, argv[1], settings, &stats);
        temporary.purge();
        check(stats.opened_new_session && fingerprint(active) == first_hash, "purge invalidated the active result");
        check(temporary.acquire() != f, "purged state reused by next render");
    }
    for (auto& clip : clips) clip.purge();
    check(memory().path("persistent.sessions").items().empty(), "purge retained an idle session");
    std::cout << "PASS: bounded sessions, deterministic revisit, cache hit, in-flight output and purge\n";
    return 0;
} catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
