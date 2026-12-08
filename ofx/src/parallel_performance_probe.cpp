// P0 independent-engine throughput probe. It does not use the OFX bridge's
// process-wide engine/mutex: every worker owns a separate C ABI engine.
#include <spektrafilm/spk_engine.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

struct EngineGuard {
    spk_engine* value = nullptr;
    ~EngineGuard() { if (value) spk_engine_destroy(value); }
};
struct SessionGuard {
    spk_session* value = nullptr;
    ~SessionGuard() { if (value) spk_session_release(value); }
};
struct ResultGuard {
    spk_result value{};
    ~ResultGuard() { spk_result_free(&value); }
};
struct StringGuard {
    char* value = nullptr;
    ~StringGuard() { spk_string_free(value); }
};

std::string error_message(spk_engine* engine, const char* operation) {
    const char* detail = spk_last_error(engine);
    return std::string(operation) + ": " + (detail ? detail : "unknown error");
}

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

std::string params_json(bool auto_exposure) {
    return std::string(R"json({
  "film_stock": "kodak_portra_400",
  "print_stock": "kodak_portra_endura",
  "exposure_compensation_ev": 0,
  "print_exposure": 1,
  "preview_long_edge": 960,
  "halation_active": true,
  "input_color_space": "ITU-R BT.2020",
  "input_cctf_decoding": false,
  "output_color_space": "ITU-R BT.2020",
  "output_cctf_encoding": false,
  "grain_active": false,
  "grain_sublayers_active": false,
  "glare_active": false
}
)json").insert(2, "\"auto_exposure\": " + std::string(auto_exposure ? "true," : "false,"));
}

uint64_t result_hash(const spk_result& result) {
    uint64_t hash = 14695981039346656037ULL;
    for (uint32_t y = 0; y < result.height; ++y) {
        const uint16_t* row = result.rgba16 + size_t(y) * result.row_stride_px * 4;
        for (uint32_t x = 0; x < result.width * 4; ++x) {
            hash ^= row[x];
            hash *= 1099511628211ULL;
        }
    }
    return hash;
}

struct Sample {
    uint64_t hash = 0;
    double open_ms = 0.0;
    double render_ms = 0.0;
};

Sample render_one(spk_engine* engine, spk_session*& session,
                  const std::vector<float>& pixels, uint32_t width, uint32_t height,
                  bool auto_exposure) {
    spk_image image{};
    image.data = pixels.data();
    image.width = width;
    image.height = height;
    image.channels = 4;
    Sample sample;
    auto begin = Clock::now();
    StringGuard open_reply;
    if (session) {
        if (spk_replace_frame(session, &image, &open_reply.value) != SPK_OK)
            throw std::runtime_error(error_message(engine, "spk_replace_frame"));
    } else {
        const std::string params = params_json(auto_exposure);
        session = spk_open(engine, &image, params.c_str(), &open_reply.value);
    }
    sample.open_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    if (!session) throw std::runtime_error(error_message(engine, "spk_open"));
    ResultGuard result;
    begin = Clock::now();
    if (spk_render(session, "full", &result.value) != SPK_OK)
        throw std::runtime_error(error_message(engine, "spk_render(full)"));
    sample.render_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    if (!result.value.rgba16) throw std::runtime_error("render returned no RGBA16 pixels");
    sample.hash = result_hash(result.value);
    return sample;
}

struct ArmResult {
    int workers = 0;
    double wall_ms = 0.0;
    std::vector<Sample> samples;
    std::vector<std::string> memory_reports;
};

ArmResult run_arm_with_resources(const std::string& resources, int workers, int frames_per_worker,
                                 uint32_t width, uint32_t height, bool auto_exposure) {
    ArmResult arm;
    arm.workers = workers;
    arm.samples.resize(size_t(workers) * frames_per_worker);
    arm.memory_reports.resize(workers);
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<bool> failed{false};
    std::mutex error_mutex;
    std::string error;
    std::vector<std::thread> threads;
    for (int worker = 0; worker < workers; ++worker) {
        threads.emplace_back([&, worker]() {
            try {
                EngineGuard engine;
                engine.value = spk_engine_create(resources.c_str(), nullptr);
                if (!engine.value) throw std::runtime_error(error_message(nullptr, "spk_engine_create"));
                std::vector<float> input = make_input(width, height);
                SessionGuard session;
                render_one(engine.value, session.value, input, width, height,
                           auto_exposure);  // warm-up
                ++ready;
                while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
                if (failed.load()) return;
                for (int frame = 0; frame < frames_per_worker; ++frame) {
                    const int index = worker * frames_per_worker + frame;
                    input[0] = 0.03f + 0.00001f * index;
                    arm.samples[index] = render_one(
                        engine.value, session.value, input, width, height, auto_exposure);
                }
                const char* report = spk_memory_report(engine.value);
                arm.memory_reports[worker] = report ? report : "";
            } catch (const std::exception& e) {
                std::lock_guard<std::mutex> lock(error_mutex);
                if (error.empty()) error = e.what();
                failed = true;
                start = true;
                ++ready;
            }
        });
    }
    while (ready.load() < workers && !failed.load()) std::this_thread::yield();
    start = true;
    const auto begin = Clock::now();
    for (auto& thread : threads) thread.join();
    arm.wall_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    if (!error.empty()) throw std::runtime_error(error);
    return arm;
}

void print_arm(const ArmResult& arm) {
    double open_ms = 0.0, render_ms = 0.0;
    for (const Sample& sample : arm.samples) {
        open_ms += sample.open_ms;
        render_ms += sample.render_ms;
    }
    const double count = double(arm.samples.size());
    std::cout << "workers=" << arm.workers << ", frames=" << arm.samples.size()
              << ", wall=" << std::fixed << std::setprecision(2) << arm.wall_ms
              << " ms, throughput=" << arm.wall_ms / count
              << " ms/frame, mean open=" << open_ms / count
              << " ms, mean render=" << render_ms / count << " ms\n";
    for (size_t i = 0; i < arm.memory_reports.size(); ++i)
        std::cout << "worker " << i << " memory: " << arm.memory_reports[i] << "\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2 && argc != 6) {
        std::cerr << "usage: spektralab_ofx_parallel_performance <resources> "
                     "[width height frames_per_worker max_workers]\n";
        return 2;
    }
    try {
        const uint32_t width = argc == 6 ? uint32_t(std::stoul(argv[2])) : 1920;
        const uint32_t height = argc == 6 ? uint32_t(std::stoul(argv[3])) : 1080;
        const int frames = argc == 6 ? std::stoi(argv[4]) : 3;
        const int max_workers = argc == 6 ? std::stoi(argv[5]) : 2;
        const char* manual = std::getenv("SPEKTRALAB_PROBE_MANUAL_EXPOSURE");
        const bool auto_exposure = !manual || std::string(manual) == "0";
        if (width < 2 || height < 2 || frames < 1 || max_workers < 1 || max_workers > 4)
            throw std::runtime_error("invalid dimensions, frame count or worker count");
        std::cout << width << 'x' << height << ", auto_exposure=" << auto_exposure
                  << ", warm-up excluded, identical frame set per arm\n";
        const ArmResult baseline = run_arm_with_resources(
            argv[1], 1, frames * max_workers, width, height, auto_exposure);
        print_arm(baseline);
        ArmResult previous = baseline;
        for (int workers = 2; workers <= max_workers; ++workers) {
            const ArmResult parallel = run_arm_with_resources(
                argv[1], workers, frames, width, height, auto_exposure);
            print_arm(parallel);
            if (parallel.samples.size() != baseline.samples.size())
                throw std::runtime_error("arm frame counts differ");
            for (size_t i = 0; i < baseline.samples.size(); ++i)
                if (parallel.samples[i].hash != baseline.samples[i].hash)
                    throw std::runtime_error("parallel output hash differs at frame " + std::to_string(i));
            std::cout << "workers=" << workers << " speedup=" << std::setprecision(3)
                      << baseline.wall_ms / parallel.wall_ms
                      << "x, incremental=" << previous.wall_ms / parallel.wall_ms
                      << "x, output hashes identical\n";
            previous = parallel;
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "parallel performance probe FAILED: " << e.what() << "\n";
        return 1;
    }
}
