// Opt-in OFX bridge benchmark. Set SPEKTRAFILM_NODE_TIMINGS=1 for per-node
// timings; that mode flushes after every node and is not a production speed gate.
#include "engine_bridge.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::vector<float> make_input(uint32_t width, uint32_t height) {
    std::vector<float> input(size_t(width) * height * 4);
    for (uint32_t y = 0; y < height; ++y) {
        const float v = float(y) / float(height - 1);
        for (uint32_t x = 0; x < width; ++x) {
            const float u = float(x) / float(width - 1);
            float* p = input.data() + (size_t(y) * width + x) * 4;
            p[0] = 0.03f + 0.90f * u * (1.0f - 0.45f * v);
            p[1] = 0.04f + 0.72f * u * (0.30f + 0.70f * v);
            p[2] = 0.05f + 0.82f * u * (0.15f + 0.85f * v);
            p[3] = 1.0f;
        }
    }
    return input;
}

uint64_t output_hash(const spektralab::ofx::RenderView& output) {
    uint64_t hash = 14695981039346656037ULL;
    for (uint32_t y = 0; y < output.height; ++y) {
        const uint16_t* row = output.rgba16 + size_t(y) * output.row_stride_px * 4;
        for (uint32_t x = 0; x < output.width * 4; ++x) {
            hash ^= row[x];
            hash *= 1099511628211ULL;
        }
    }
    return hash;
}

void print_row(const char* label, const spektralab::ofx::RenderStats& stats,
               const spektralab::ofx::RenderView& output) {
    std::cout << label << ": engine=" << std::fixed << std::setprecision(2) << stats.elapsed_ms
              << " ms, open=" << stats.open_ms << " ms, ABI=" << stats.engine_wall_ms
              << " ms, hash=" << stats.hash_ms << " ms, copy=" << stats.result_copy_ms
              << " ms, total=" << stats.total_ms << " ms, cached_negative="
              << stats.negative_was_cached << ", cache_hit=" << stats.result_cache_hit
              << ", output_hash=" << output_hash(output) << "\n";
    if (!stats.progress_json.empty()) {
        std::cout << label << " progress: " << stats.progress_json << "\n";
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 4) {
        std::cerr << "usage: spektralab_ofx_performance <resources> [width height]\n";
        return 2;
    }
    try {
        const uint32_t width = argc == 4 ? uint32_t(std::stoul(argv[2])) : 1920;
        const uint32_t height = argc == 4 ? uint32_t(std::stoul(argv[3])) : 1080;
        if (width < 2 || height < 2) throw std::runtime_error("dimensions must be at least 2x2");
        const std::vector<float> input = make_input(width, height);
        spektralab::ofx::Renderer renderer;
        spektralab::ofx::RenderSettings settings;
        spektralab::ofx::RenderStats stats;
        std::cout << width << "x" << height << " RGBA32F, Rec.2020 Linear, grain/glare off\n";

        const char* matched = std::getenv("SPEKTRALAB_PROBE_MATCH_RESOLVE");
        if (matched && *matched == '1') {
            settings.exposure_locked = true;
            settings.locked_exposure_ev = 0;
            settings.halation_active = false;
            std::cout << "Synthetic workload matching real-test controls: locked EV=0, halation off\n";
            uint64_t expected = 0;
            std::vector<double> times;
            for (int frame = 0; frame < 12; ++frame) {
                auto view = renderer.render_view(input.data(), width, height, frame, argv[1], settings, &stats);
                const uint64_t hash = output_hash(view);
                if (frame && hash != expected) throw std::runtime_error("matched-control output changed between frames");
                expected = hash;
                print_row("matched-control full", stats, view);
                if (frame >= 3) times.push_back(stats.total_ms);
            }
            std::sort(times.begin(), times.end());
            std::cout << "matched-control bridge median (9 frames)=" << times[times.size()/2]
                      << " ms; synthetic, excludes host fetch/float I/O/encoding\n";
            return 0;
        }

        const auto first = renderer.render_view(input.data(), width, height, 0.0, argv[1], settings, &stats);
        print_row("first full, auto exposure on", stats, first);
        const uint64_t first_hash = output_hash(first);
        const auto warm = renderer.render_view(input.data(), width, height, 1.0, argv[1], settings, &stats);
        print_row("warm full, auto exposure on", stats, warm);
        if (first_hash != output_hash(warm))
            throw std::runtime_error("auto-exposure output is not deterministic");

        settings.auto_exposure = false;
        const auto manual = renderer.render_view(input.data(), width, height, 2.0, argv[1], settings, &stats);
        print_row("warm full, auto exposure off", stats, manual);
        settings.print_exposure = 1.01;
        const auto reprint = renderer.render_view(input.data(), width, height, 2.0, argv[1], settings, &stats);
        print_row("cached reprint, auto exposure off", stats, reprint);
        const auto second = renderer.render_view(input.data(), width, height, 3.0, argv[1], settings, &stats);
        print_row("second warm full, auto exposure off", stats, second);

        // Mirror the OFX adapter through the same bounded parallel row helpers.
        // The serial output conversion remains here as an in-run comparison and
        // an exact RGB/alpha oracle; neither timing includes the other path.
        spektralab::ofx::Renderer adapter_renderer;
        spektralab::ofx::RenderSettings adapter_settings;
        std::vector<float> bottom_up(size_t(width) * height * 4);
        std::vector<float> top_down(bottom_up.size());
        std::vector<float> parallel_output(bottom_up.size());
        std::vector<float> serial_output(bottom_up.size());
        std::vector<const float*> rows(height);
        std::vector<float*> parallel_rows(height);
        std::vector<float*> serial_rows(height);
        std::vector<uint64_t> row_hashes;
        uint64_t expected_adapter_hash = 14695981039346656037ULL;
        for (uint32_t y = 0; y < height; ++y) {
            std::copy(input.data() + size_t(height - 1 - y) * width * 4,
                      input.data() + size_t(height - y) * width * 4,
                      bottom_up.data() + size_t(y) * width * 4);
            rows[y] = input.data() + size_t(y) * width * 4;
            parallel_rows[y] = parallel_output.data() + size_t(y) * width * 4;
            serial_rows[y] = serial_output.data() + size_t(y) * width * 4;
            expected_adapter_hash =
                (expected_adapter_hash ^ spektralab::ofx::input_row_hash(
                    rows[y], size_t(width) * 4)) * 1099511628211ULL;
        }
        expected_adapter_hash = (expected_adapter_hash ^ height) * 1099511628211ULL;
        uint64_t adapter_hash = 0;
        const auto prepare = [&]() {
            adapter_hash = spektralab::ofx::hash_ofx_rows(
                rows.data(), width, height, top_down.data(), row_hashes);
            if (adapter_hash != expected_adapter_hash)
                throw std::runtime_error("parallel flip/hash changed the input cache key");
        };
        const auto serial_convert = [&](const spektralab::ofx::RenderView& rendered) {
            for (uint32_t y = 0; y < height; ++y) {
                float* destination = serial_rows[y];
                const uint16_t* source = rendered.rgba16 +
                                         size_t(y) * rendered.row_stride_px * 4;
                const float* original = rows[y];
                for (uint32_t x = 0; x < width; ++x) {
                    destination[4 * x + 0] = source[4 * x + 0] / 65535.0f;
                    destination[4 * x + 1] = source[4 * x + 1] / 65535.0f;
                    destination[4 * x + 2] = source[4 * x + 2] / 65535.0f;
                    destination[4 * x + 3] = original[4 * x + 3];
                }
            }
        };
        const auto measure_output = [&](const spektralab::ofx::RenderView& rendered,
                                        double& parallel_ms, double& serial_ms) {
            auto begin = std::chrono::steady_clock::now();
            spektralab::ofx::convert_ofx_output_rows(
                parallel_rows.data(), rendered.rgba16, rendered.row_stride_px,
                rows.data(), width, height);
            parallel_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - begin).count();
            begin = std::chrono::steady_clock::now();
            serial_convert(rendered);
            serial_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - begin).count();
            if (!std::equal(parallel_output.begin(), parallel_output.end(), serial_output.begin()))
                throw std::runtime_error("parallel output conversion changed RGB or alpha");
        };
        for (int frame = 0; frame < 2; ++frame) {
            const auto prepare_begin = std::chrono::steady_clock::now();
            prepare();
            const double prepare_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - prepare_begin).count();
            const auto adapted = adapter_renderer.render_view(
                top_down.data(), width, height, 10.0 + frame, argv[1], adapter_settings, &stats,
                nullptr, spektralab::ofx::RenderQuality::Full, &adapter_hash);
            print_row("adapter flip+hash, auto exposure on", stats, adapted);
            double output_ms = 0.0, serial_output_ms = 0.0;
            measure_output(adapted, output_ms, serial_output_ms);
            std::cout << "  prepare=" << prepare_ms << " ms, prepare+bridge="
                      << prepare_ms + stats.total_ms << " ms, output_parallel=" << output_ms
                      << " ms, output_serial=" << serial_output_ms
                      << " ms, adapter_total=" << prepare_ms + stats.total_ms + output_ms << " ms\n";
            if (first_hash != output_hash(adapted))
                throw std::runtime_error("adapter-style render changed the full-tier pixels");
        }

        spektralab::ofx::Renderer direct_adapter;
        for (int frame = 0; frame < 2; ++frame) {
            const auto prepare_begin = std::chrono::steady_clock::now();
            adapter_hash = spektralab::ofx::hash_ofx_rows(
                rows.data(), width, height, nullptr, row_hashes);
            if (adapter_hash != expected_adapter_hash)
                throw std::runtime_error("parallel direct hash changed the input cache key");
            const double prepare_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - prepare_begin).count();
            const auto adapted = direct_adapter.render_view(
                bottom_up.data(), width, height, 20.0 + frame, argv[1], adapter_settings, &stats,
                nullptr, spektralab::ofx::RenderQuality::Full, &adapter_hash, true);
            print_row("adapter direct bottom-up+hash, auto exposure on", stats, adapted);
            double output_ms = 0.0, serial_output_ms = 0.0;
            measure_output(adapted, output_ms, serial_output_ms);
            std::cout << "  prepare=" << prepare_ms << " ms, prepare+bridge="
                      << prepare_ms + stats.total_ms << " ms, output_parallel=" << output_ms
                      << " ms, output_serial=" << serial_output_ms
                      << " ms, adapter_total=" << prepare_ms + stats.total_ms + output_ms << " ms\n";
            if (first_hash != output_hash(adapted))
                throw std::runtime_error("direct bottom-up render changed the full-tier pixels");
        }
        // Sustained same-size new frames: avoid drawing a conclusion from a
        // single warm frame. Hashing/float conversion match the real adapter.
        const auto median = [](std::vector<double> values) {
            std::sort(values.begin(), values.end());
            return values[values.size() / 2];
        };
        for (auto quality : {spektralab::ofx::RenderQuality::Full,
                             spektralab::ofx::RenderQuality::Preview}) {
            spektralab::ofx::Renderer steady;
            std::vector<double> bridges, outputs, totals, old_outputs;
            for (int frame = 0; frame < 9; ++frame) {
                const auto native = steady.render_view(input.data(), width, height,
                    100.0 + frame, argv[1], adapter_settings, &stats, nullptr, quality,
                    &expected_adapter_hash);
                const double bridge_ms = stats.total_ms;
                const auto start = std::chrono::steady_clock::now();
                spektralab::ofx::convert_ofx_output_view(
                    parallel_rows.data(), native, rows.data(), width, height);
                const double output_ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start).count();
                if (quality == spektralab::ofx::RenderQuality::Full) {
                    if (first_hash != output_hash(native))
                        throw std::runtime_error("steady full output changed");
                } else {
                    // The old bridge resample is kept for compatibility and is
                    // also the exact two-pass oracle for the fused preview.
                    const auto& legacy = steady.render_cached(input.data(), width, height,
                        100.0 + frame, argv[1], adapter_settings, &stats, nullptr, quality);
                    const double resize_ms = stats.result_copy_ms;
                    const auto old_start = std::chrono::steady_clock::now();
                    spektralab::ofx::convert_ofx_output_rows(serial_rows.data(), legacy.data(),
                        width, rows.data(), width, height);
                    const double old_ms = resize_ms + std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - old_start).count();
                    if (parallel_output != serial_output)
                        throw std::runtime_error("native preview conversion changed RGB or alpha");
                    if (frame > 1) old_outputs.push_back(old_ms);
                }
                if (frame > 1) {
                    bridges.push_back(bridge_ms);
                    outputs.push_back(output_ms);
                    totals.push_back(bridge_ms + output_ms);
                }
            }
            std::cout << "steady " << (quality == spektralab::ofx::RenderQuality::Full ? "full" : "live")
                      << " (7 frames): bridge_median=" << median(bridges)
                      << " ms, output_median=" << median(outputs)
                      << " ms, bridge+output_median=" << median(totals);
            if (!old_outputs.empty()) std::cout << " ms, legacy_output_median=" << median(old_outputs);
            std::cout << " ms (excludes input preparation and host fetch/encode)\n";
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "performance probe FAILED: " << e.what() << "\n";
        return 1;
    }
}
