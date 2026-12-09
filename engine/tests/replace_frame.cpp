// Same-size frame replacement: pixel equivalence, cache invalidation and
// allocation stability. This uses only the public C ABI.
#include <spektrafilm/spk_engine.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 40;
constexpr int kStressFrames = 2400;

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

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::string error(spk_engine* engine, const char* operation) {
    const char* detail = spk_last_error(engine);
    return std::string(operation) + ": " + (detail ? detail : "unknown error");
}

std::vector<float> frame(float alteration, uint32_t channels = 4,
                         uint32_t width = kWidth, uint32_t height = kHeight) {
    std::vector<float> pixels(size_t(width) * height * channels);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const float u = float(x) / float(width - 1);
            const float v = float(y) / float(height - 1);
            float* p = pixels.data() + (size_t(y) * width + x) * channels;
            p[0] = 0.04f + 0.82f * u * (1.0f - 0.4f * v) + alteration;
            p[1] = 0.03f + 0.67f * u * (0.25f + 0.75f * v) + alteration * 0.4f;
            p[2] = 0.05f + 0.72f * u * (0.2f + 0.8f * v) - alteration * 0.2f;
            if (channels == 4) p[3] = 0.25f + 0.75f * v;
        }
    }
    return pixels;
}

spk_image view(const std::vector<float>& pixels, uint32_t channels,
               uint32_t width = kWidth, uint32_t height = kHeight) {
    spk_image image{};
    image.data = pixels.data();
    image.width = width;
    image.height = height;
    image.channels = channels;
    return image;
}

std::string params_json(bool automatic, float exposure = 0.0f, float print = 1.0f) {
    return std::string(R"json({
  "film_stock": "kodak_portra_400",
  "print_stock": "kodak_portra_endura",
  "input_color_space": "ITU-R BT.2020",
  "input_cctf_decoding": false,
  "output_color_space": "ITU-R BT.2020",
  "output_cctf_encoding": false,
  "preview_long_edge": 800,
  "grain_active": false,
  "grain_sublayers_active": false,
  "glare_active": false,
  "halation_active": true,
  "exposure_compensation_ev": )json") + std::to_string(exposure) +
           ",\n  \"print_exposure\": " + std::to_string(print) +
           ",\n  \"auto_exposure\": " + (automatic ? "true" : "false") + "\n}";
}

SessionGuard open(spk_engine* engine, const std::vector<float>& pixels, uint32_t channels,
                  const std::string& params) {
    const spk_image image = view(pixels, channels);
    SessionGuard session;
    session.value = spk_open(engine, &image, params.c_str(), nullptr);
    if (!session.value) throw std::runtime_error(error(engine, "spk_open"));
    return session;
}

std::vector<uint16_t> copy_pixels(const spk_result& result) {
    require(result.rgba16 && result.row_stride_px >= result.width,
            "render returned an invalid layout");
    std::vector<uint16_t> pixels(size_t(result.width) * result.height * 4);
    for (uint32_t y = 0; y < result.height; ++y) {
        std::memcpy(pixels.data() + size_t(y) * result.width * 4,
                    result.rgba16 + size_t(y) * result.row_stride_px * 4,
                    size_t(result.width) * 4 * sizeof(uint16_t));
    }
    return pixels;
}

std::vector<uint16_t> render(spk_session* session, const char* tier, bool reprint = false) {
    ResultGuard result;
    const spk_status status = reprint ? spk_reprint(session, tier, &result.value)
                                      : spk_render(session, tier, &result.value);
    if (status != SPK_OK) throw std::runtime_error(error(nullptr, reprint ? "spk_reprint" : "spk_render"));
    return copy_pixels(result.value);
}

std::string get_params(spk_session* session) {
    StringGuard reply;
    if (spk_get_params(session, &reply.value) != SPK_OK)
        throw std::runtime_error(error(nullptr, "spk_get_params"));
    return reply.value ? reply.value : "";
}

std::vector<uint16_t> replace_and_compare(spk_engine* engine, spk_session* session,
                                          std::vector<float> pixels, uint32_t channels,
                                          const std::string& params, const char* tier,
                                          const std::string& expected_params) {
    const spk_image image = view(pixels, channels);
    StringGuard replaced;
    if (spk_replace_frame(session, &image, &replaced.value) != SPK_OK)
        throw std::runtime_error(error(engine, "spk_replace_frame"));
    require(replaced.value && std::string(replaced.value).find("\"invalidated\":\"shoot\"") != std::string::npos,
            "replacement reply did not invalidate SHOOT");
    require(get_params(session) == expected_params, "replacement changed resolved parameters");
    SessionGuard fresh = open(engine, pixels, channels, params);
    // The ABI borrows pixels only for the call. Destroying the caller's copy
    // before rendering catches an accidentally retained input pointer; the
    // fresh session has already taken its own copy too.
    std::fill(pixels.begin(), pixels.end(), -12345.0f);
    const std::vector<uint16_t> actual = render(session, tier);
    const std::vector<uint16_t> expected = render(fresh.value, tier);
    require(actual == expected, std::string("replacement differs from fresh open at tier ") + tier);
    return actual;
}

uint64_t reported_total_bytes(spk_engine* engine) {
    const char* report = spk_memory_report(engine);
    require(report != nullptr, "memory report is null");
    const std::string text = report;
    const size_t position = text.rfind("\"total_bytes\":");
    require(position != std::string::npos, "memory report has no total_bytes");
    return std::stoull(text.substr(position + std::strlen("\"total_bytes\":")));
}

uint64_t reported_cpu_result_value(spk_engine* engine, const char* field) {
    const std::string text = spk_memory_report(engine);
    const std::string key = std::string("\"") + field + "\":";
    const size_t at = text.find(key);
    require(at != std::string::npos, "CPU result counters missing from memory report");
    return std::stoull(text.substr(at + key.size()));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: spk_replace_frame_test <engine-resources-dir>\n";
        return 2;
    }
    try {
        EngineGuard engine;
        engine.value = spk_engine_create(argv[1], nullptr);
        if (!engine.value) throw std::runtime_error(error(nullptr, "spk_engine_create"));
        const std::vector<float> a = frame(0.0f);
        const std::vector<float> b = frame(0.075f);
        const std::vector<float> rgb = frame(0.025f, 3);
        const std::string automatic = params_json(true);
        SessionGuard session = open(engine.value, a, 4, automatic);

        ResultGuard old_result;
        if (spk_render(session.value, "full", &old_result.value) != SPK_OK)
            throw std::runtime_error(error(engine.value, "initial spk_render"));
        const std::vector<uint16_t> old_pixels = copy_pixels(old_result.value);
        const std::string original_params = get_params(session.value);

        const auto solve_exposure = [](spk_session* value) {
            StringGuard reply;
            if (spk_solve(value, "exposure", &reply.value) != SPK_OK)
                throw std::runtime_error(error(nullptr, "spk_solve(exposure)"));
            return std::string(reply.value ? reply.value : "");
        };
        const std::string solved = solve_exposure(session.value);
        for (int i = 0; i < 20; ++i) {
            require(solve_exposure(session.value) == solved,
                    "parallel meter changed one of the seven reported EVs");
        }
        {
            SessionGuard solve_fresh = open(engine.value, a, 4, automatic);
            require(solve_exposure(solve_fresh.value) == solved,
                    "parallel meter differs from a fresh session's seven EVs");
        }
        std::cout << "all seven exposure EVs are deterministic across repeated and fresh solves\n";

        // A render can calculate only the active EV. Solving first populates
        // the complete meter, giving an independent path to the same pixels.
        for (const char* method : {"center_weighted", "average", "median", "balanced",
                                   "center", "protect_highlights", "protect_shadows"}) {
            std::string params = automatic;
            params.pop_back();
            params += ",\"auto_exposure_method\":\"" + std::string(method) + "\"}";
            SessionGuard from_render = open(engine.value, a, 4, params);
            SessionGuard from_solve = open(engine.value, a, 4, params);
            const auto complete = solve_exposure(from_solve.value);
            require(render(from_render.value, "full") == render(from_solve.value, "full"),
                    std::string("render-only meter changed the pixels for ") + method);
            require(solve_exposure(from_render.value) == complete,
                    std::string("solve after render returned an incomplete meter for ") + method);
        }
        std::cout << "render-only and solve-first pixels match for every exposure method\n";

        replace_and_compare(engine.value, session.value, b, 4, automatic, "full", original_params);
        require(copy_pixels(old_result.value) == old_pixels,
                "replacement overwrote an already-returned result");
        replace_and_compare(engine.value, session.value, a, 4, automatic, "full", original_params);
        replace_and_compare(engine.value, session.value, b, 4, automatic, "full", original_params);
        std::cout << "A/B/A automatic full replacement matches fresh open; old result survives\n";

        replace_and_compare(engine.value, session.value, b, 4, automatic, "live", original_params);
        replace_and_compare(engine.value, session.value, b, 4, automatic, "full", original_params);
        std::cout << "live/full tiers replace and invalidate independently\n";

        StringGuard set_reply;
        const std::string manual_delta =
            "{\"auto_exposure\":false,\"exposure_compensation_ev\":0.7,\"print_exposure\":1.3}";
        if (spk_set_params(session.value, manual_delta.c_str(), &set_reply.value) != SPK_OK)
            throw std::runtime_error(error(engine.value, "spk_set_params(manual)"));
        const std::string manual_open = params_json(false, 0.7f, 1.3f);
        const std::string manual_params = get_params(session.value);
        replace_and_compare(engine.value, session.value, a, 4, manual_open, "full", manual_params);

        const std::string print_delta = "{\"print_exposure\":1.7}";
        if (spk_set_params(session.value, print_delta.c_str(), nullptr) != SPK_OK)
            throw std::runtime_error(error(engine.value, "spk_set_params(print)"));
        const std::vector<uint16_t> reprinted = render(session.value, "full", true);
        SessionGuard fresh_print = open(engine.value, a, 4, params_json(false, 0.7f, 1.7f));
        require(reprinted == render(fresh_print.value, "full"),
                "print reprint after replacement differs from fresh open");
        std::cout << "manual exposure and print reprint match fresh open\n";

        const std::string restore =
            "{\"auto_exposure\":true,\"exposure_compensation_ev\":0,\"print_exposure\":1}";
        if (spk_set_params(session.value, restore.c_str(), nullptr) != SPK_OK)
            throw std::runtime_error(error(engine.value, "spk_set_params(restore)"));
        const std::vector<uint16_t> last = replace_and_compare(
            engine.value, session.value, b, 4, automatic, "full", original_params);

        spk_image wrong = view(a, 4, kWidth + 1, kHeight);
        require(spk_replace_frame(session.value, &wrong, nullptr) == SPK_ERR_INVALID_ARG,
                "dimension change was not rejected");
        require(render(session.value, "full", true) == last,
                "rejected replacement damaged the old frame/cache");
        std::cout << "invalid size leaves the old frame usable\n";

        require(spk_set_params(session.value,
            "{\"output_color_space\":\"nonexistent test colour space\"}", nullptr) != SPK_OK,
                "pipeline rebuild accepted an unknown output colour space");
        require(get_params(session.value) == original_params && render(session.value, "full", true) == last,
                "failed rebuild changed the original parameters or cached negative");
        std::cout << "failed rebuild preserves the parameters and the previous render\n";

        replace_and_compare(engine.value, session.value, rgb, 3, automatic, "full", original_params);
        std::cout << "RGB/RGBA replacement matches fresh open\n";

        const auto flipped = [](const std::vector<float>& pixels, uint32_t channels) {
            std::vector<float> out(pixels.size());
            const size_t row = size_t(kWidth) * channels;
            for (uint32_t y = 0; y < kHeight; ++y) {
                std::copy(pixels.begin() + size_t(kHeight - 1 - y) * row,
                          pixels.begin() + size_t(kHeight - y) * row,
                          out.begin() + size_t(y) * row);
            }
            return out;
        };
        const std::vector<float> rgb_bottom = flipped(rgb, 3);
        const spk_image rgb_bottom_image = view(rgb_bottom, 3);
        SessionGuard bottom_session;
        bottom_session.value = spk_open_bottom_up(
            engine.value, &rgb_bottom_image, automatic.c_str(), nullptr);
        require(bottom_session.value != nullptr, error(engine.value, "spk_open_bottom_up"));
        require(render(bottom_session.value, "full") == render(session.value, "full"),
                "bottom-up RGB open differs from top-down RGB open");
        const std::vector<float> b_bottom = flipped(b, 4);
        const spk_image b_bottom_image = view(b_bottom, 4);
        require(spk_replace_frame_bottom_up(bottom_session.value, &b_bottom_image, nullptr) == SPK_OK,
                error(engine.value, "spk_replace_frame_bottom_up"));
        SessionGuard fresh_b = open(engine.value, b, 4, automatic);
        require(render(bottom_session.value, "full") == render(fresh_b.value, "full"),
                "bottom-up RGBA replacement differs from top-down replacement");
        std::cout << "bottom-up RGB open and RGBA replacement match top-down pixels\n";
        spk_session_release(bottom_session.value);
        bottom_session.value = nullptr;
        spk_session_release(fresh_b.value);
        fresh_b.value = nullptr;

        {
            std::string fixed = automatic;
            fixed.pop_back();
            fixed += ",\"auto_exposure_locked\":true,\"auto_exposure_locked_ev\":0.75}";
            SessionGuard shot = open(engine.value, a, 4, fixed);
            const std::string fixed_params = get_params(shot.value);
            replace_and_compare(engine.value, shot.value, b, 4, fixed, "live", fixed_params);
            replace_and_compare(engine.value, shot.value, a, 4, fixed, "full", fixed_params);
            StringGuard unlock;
            require(spk_set_params(shot.value, "{\"auto_exposure_locked\":false}", &unlock.value) == SPK_OK,
                "unlock delta rejected");
            SessionGuard fresh_auto = open(engine.value, a, 4, automatic);
            require(render(shot.value, "full") == render(fresh_auto.value, "full"),
                "unlock did not restore automatic exposure");
            std::cout << "locked exposure survives replace/live/full and unlock restores auto\n";
        }

        // Warm both inputs, then hold the engine through the same number of
        // replacements as the planned 40-second 60 fps delivery.
        replace_and_compare(engine.value, session.value, a, 4, automatic, "full", original_params);
        render(session.value, "full");
        const uint64_t before = reported_total_bytes(engine.value);
        const uint64_t cpu_before = reported_cpu_result_value(engine.value, "cpu_result_allocations");
        for (int i = 0; i < kStressFrames; ++i) {
            const std::vector<float>& pixels = (i & 1) ? a : b;
            const spk_image image = view(pixels, 4);
            if (spk_replace_frame(session.value, &image, nullptr) != SPK_OK)
                throw std::runtime_error(error(engine.value, "stress spk_replace_frame"));
            ResultGuard result;
            if (spk_render(session.value, "full", &result.value) != SPK_OK)
                throw std::runtime_error(error(engine.value, "stress spk_render"));
        }
        const uint64_t after = reported_total_bytes(engine.value);
        const uint64_t cpu_after = reported_cpu_result_value(engine.value, "cpu_result_allocations");
        const char* host_pool_mode = std::getenv("SPEKTRAFILM_VULKAN_HOST_RESULT_POOL");
        if (!host_pool_mode || std::strcmp(host_pool_mode, "0") != 0)
            require(cpu_after == cpu_before, "CPU result allocations kept growing during same-size stress");
        require(reported_cpu_result_value(engine.value, "cpu_result_cached_bytes") <= 256ull * 1024 * 1024,
                "CPU result cache exceeded its fixed budget");
        std::cout << "CPU result allocations " << cpu_before << " -> " << cpu_after << '\n';
        require(after <= before, "engine holding grew over 2400 same-size replacements");
        std::cout << kStressFrames << " replacements: engine total " << before << " -> " << after
                  << " bytes (no growth)\n";

        spk_session* released = session.value;
        session.value = nullptr;
        spk_session_release(released);
        require(copy_pixels(old_result.value) == old_pixels,
                "old result did not survive session destruction");
        std::cout << "spk_replace_frame_test OK\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "spk_replace_frame_test FAILED: " << e.what() << "\n";
        return 1;
    }
}
