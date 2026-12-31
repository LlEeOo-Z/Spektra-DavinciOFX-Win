#include "engine_bridge.hpp"
#include "ofx_timing.hpp"
#include "../../engine/src/core/json.hpp"

#include <spektrafilm/spk_engine.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <emmintrin.h>
#include <future>
#include <iomanip>
#include <limits>
#include <locale>
#include <mutex>
#include <sstream>
#include <stdexcept>

namespace spektralab { namespace ofx {

const StockOption kFilmStockOptions[] = {
    {"fujifilm_c200", "Fujifilm C200", "fujifilm_crystal_archive_typeii"},
    {"fujifilm_pro_400h", "Fujifilm Pro 400H", "fujifilm_crystal_archive_typeii"},
    {"fujifilm_xtra_400", "Fujifilm X-Tra 400", "fujifilm_crystal_archive_typeii"},
    {"kodak_ektar_100", "Kodak Ektar 100", "kodak_portra_endura"},
    {"kodak_gold_200", "Kodak Gold 200", "kodak_portra_endura"},
    {"kodak_portra_160", "Kodak Portra 160", "kodak_portra_endura"},
    {"kodak_portra_400", "Kodak Portra 400", "kodak_portra_endura"},
    {"kodak_portra_800", "Kodak Portra 800", "kodak_portra_endura"},
    {"kodak_portra_800_push1", "Kodak Portra 800 (Push 1)", "kodak_portra_endura"},
    {"kodak_portra_800_push2", "Kodak Portra 800 (Push 2)", "kodak_portra_endura"},
    {"kodak_ultramax_400", "Kodak Ultramax 400", "kodak_portra_endura"},
    {"kodak_verita_200d", "Kodak Verita 200D", "kodak_2383"},
    {"kodak_vision3_200t", "Kodak Vision3 200T", "kodak_2383"},
    {"kodak_vision3_250d", "Kodak Vision3 250D", "kodak_2383"},
    {"kodak_vision3_50d", "Kodak Vision3 50D", "kodak_2383"},
    {"kodak_vision3_500t", "Kodak Vision3 500T", "kodak_2383"},
};
const size_t kFilmStockOptionCount = sizeof(kFilmStockOptions) / sizeof(kFilmStockOptions[0]);

const StockOption kPrintStockOptions[] = {
    {"fujifilm_crystal_archive_typeii", "Fujifilm Crystal Archive Type II"},
    {"kodak_2383", "Kodak 2383"},
    {"kodak_2393", "Kodak 2393"},
    {"kodak_ektacolor_edge", "Kodak Ektacolor Edge"},
    {"kodak_endura_premier", "Kodak Endura Premier"},
    {"kodak_portra_endura", "Kodak Portra Endura"},
    {"kodak_supra_endura", "Kodak Supra Endura"},
    {"kodak_ultra_endura", "Kodak Ultra Endura"},
};
const size_t kPrintStockOptionCount = sizeof(kPrintStockOptions) / sizeof(kPrintStockOptions[0]);

const StockOption& print_stock_for_choice(int film_index, int print_index) {
    if (print_index >= 0 && size_t(print_index) < kPrintStockOptionCount)
        return kPrintStockOptions[print_index];
    if (size_t(print_index) == kPrintStockOptionCount &&
        film_index >= 0 && size_t(film_index) < kFilmStockOptionCount) {
        const char* target = kFilmStockOptions[film_index].target_print;
        for (const auto& paper : kPrintStockOptions)
            if (std::strcmp(paper.value, target) == 0) return paper;
    }
    throw std::runtime_error("FilmWeave print stock choice is out of range");
}

namespace {

std::mutex g_engine_mutex;
spk_engine* g_engine = nullptr;
size_t g_renderers = 0;
std::string g_engine_resources;

// Called under the OFX engine mutex, after the render and result ownership
// updates. All instances share one engine and one sampling interval.
void publish_render_stats(RenderStats* output, RenderStats& stats) {
    if (!output) return;
    if (diagnostics::memory_logging_enabled()) {
        static auto next_sample = diagnostics::Clock::time_point::min();
        const auto now = diagnostics::Clock::now();
        if (now >= next_sample) {
            next_sample = now + std::chrono::seconds(1);
            stats.memory_json = spk_memory_report(g_engine);
        }
    }
    *output = std::move(stats);
}

std::string engine_error(spk_engine* engine, const char* operation) {
    const char* detail = spk_last_error(engine);
    std::string message(operation);
    if (detail && *detail) {
        message += ": ";
        message += detail;
    }
    return message;
}

void ensure_engine(const std::string& resources_dir) {
    if (g_engine) {
        if (g_engine_resources != resources_dir) {
            throw std::runtime_error(
                "SpektraLab engine is already initialised with a different resources directory");
        }
        return;
    }
    if (resources_dir.empty()) {
        throw std::runtime_error("SpektraLab engine resources directory is empty");
    }
    g_engine = spk_engine_create(resources_dir.c_str(), nullptr);
    if (!g_engine) {
        throw std::runtime_error(engine_error(g_engine, "spk_engine_create failed"));
    }
    g_engine_resources = resources_dir;
}

struct SessionGuard {
    spk_session* session = nullptr;
    ~SessionGuard() {
        if (session) spk_session_release(session);
    }
};

struct ResultGuard {
    spk_result result{};
    spk_float_result floating{};
    spk_status run(spk_session* session, const char* tier, bool reprint, bool use_float) {
        if (!use_float) return reprint ? spk_reprint(session, tier, &result) : spk_render(session, tier, &result);
        const auto status = reprint ? spk_reprint_float(session, tier, &floating) : spk_render_float(session, tier, &floating);
        result.width = floating.width; result.height = floating.height;
        result.row_stride_px = floating.row_stride_px; result.elapsed_ms = floating.elapsed_ms;
        result.reprint = floating.reprint; result.negative_was_cached = floating.negative_was_cached;
        std::memcpy(result.progress_id, floating.progress_id, sizeof result.progress_id);
        return status;
    }
    ~ResultGuard() { spk_result_free(&result); spk_float_result_free(&floating); }
};

struct StringGuard {
    char* value = nullptr;
    ~StringGuard() { spk_string_free(value); }
};

std::string json_string(const std::string& value) {
    std::string out = "\"";
    const char* hex = "0123456789abcdef";
    for (unsigned char c : value) {
        switch (c) {
            case '\"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out += hex[(c >> 4) & 0xf];
                    out += hex[c & 0xf];
                } else {
                    out += char(c);
                }
        }
    }
    out += '\"';
    return out;
}

std::string json_number(double value) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << value;
    return out.str();
}

double effective_boost(const RenderSettings& s) { return s.halation_active ? s.halation_boost_ev : 0.0; }

void validate_settings(const RenderSettings& settings) {
    const auto range = [](double v, double lo, double hi) {
        if (!std::isfinite(v) || v < lo || v > hi)
            throw std::runtime_error("OFX control outside supported range");
    };
    range(settings.highlight_extension_ev, 0, 3);
    range(settings.y_filter_shift, -1, 1);
    range(settings.m_filter_shift, -1, 1);
    range(settings.halation_amount, 0, 4);
    range(settings.halation_boost_ev, 0, 8);
    range(settings.halation_scatter_amount, 0, 1);
    if (settings.film_stock.empty() || settings.print_stock.empty()) {
        throw std::runtime_error("film and print stock must not be empty");
    }
    if (settings.working_color_space != "ITU-R BT.2020" &&
        settings.working_color_space != "sRGB" && !settings.intermediate()) {
        throw std::runtime_error("Unsupported OFX working space");
    }
    if (settings.scan != ScanMode::FollowWorking && settings.scan != ScanMode::DesktopSRGB &&
        settings.scan != ScanMode::Grading) {
        throw std::runtime_error("Unsupported OFX scan mode");
    }
    if (!std::isfinite(settings.exposure_compensation_ev) ||
        settings.exposure_compensation_ev < -8.0 || settings.exposure_compensation_ev > 8.0) {
        throw std::runtime_error("exposure compensation is outside the engine's -8..8 EV range");
    }
    if (!std::isfinite(settings.print_exposure) ||
        settings.print_exposure < 0.05 || settings.print_exposure > 20.0) {
        throw std::runtime_error("print exposure is outside the engine's 0.05..20 range");
    }
}

bool settings_equal(const RenderSettings& a, const RenderSettings& b) {
    return a.film_stock == b.film_stock && a.print_stock == b.print_stock &&
           a.working_color_space == b.working_color_space &&
           a.scan == b.scan &&
           a.exposure_compensation_ev == b.exposure_compensation_ev &&
           a.print_exposure == b.print_exposure &&
           a.highlight_extension_ev == b.highlight_extension_ev &&
           a.halation_active == b.halation_active &&
           a.y_filter_shift == b.y_filter_shift && a.m_filter_shift == b.m_filter_shift &&
           a.halation_amount == b.halation_amount && a.halation_boost_ev == b.halation_boost_ev &&
           a.halation_scatter_amount == b.halation_scatter_amount && a.uses_float_output() == b.uses_float_output();
}

std::string full_params_json(const RenderSettings& settings) {
    return std::string("{\n") +
           "  \"film_stock\": " + json_string(settings.film_stock) + ",\n" +
           "  \"print_stock\": " + json_string(settings.print_stock) + ",\n" +
           "  \"exposure_compensation_ev\": " + json_number(settings.exposure_compensation_ev) + ",\n" +
           "  \"highlight_extension_ev\": " + json_number(settings.highlight_extension_ev) + ",\n" +
           "  \"print_exposure\": " + json_number(settings.print_exposure) + ",\n" +
           "  \"y_filter_shift\": " + json_number(settings.y_filter_shift) + ",\n" +
           "  \"m_filter_shift\": " + json_number(settings.m_filter_shift) + ",\n" +
           "  \"halation_amount\": " + json_number(settings.halation_amount) + ",\n" +
           "  \"halation_boost_ev\": " + json_number(effective_boost(settings)) + ",\n" +
           "  \"halation_scatter_amount\": " + json_number(settings.halation_scatter_amount) + ",\n" +
           "  \"filter_shift_scale\": 40,\n" +
           "  \"preview_long_edge\": 960,\n" +
           "  \"auto_exposure\": false,\n" +
           "  \"halation_active\": " + (settings.halation_active ? "true" : "false") + ",\n" +
           "  \"input_color_space\": " + json_string(settings.working_color_space) + ",\n" +
           "  \"input_cctf_decoding\": " + (settings.intermediate() ? "true" : "false") + ",\n" +
           "  \"output_color_space\": " + json_string(settings.working_color_space) + ",\n" +
           "  \"scan_color_space\": " + json_string(settings.scan_space()) + ",\n" +
           "  \"output_gamut_compression\": " + json_string(settings.mapping()) + ",\n" +
           "  \"output_cctf_encoding\": " + (settings.intermediate() ? "true" : "false") + ",\n" +
           "  \"grain_active\": false,\n" +
           "  \"grain_sublayers_active\": false,\n" +
           "  \"glare_active\": false\n" +
           "}";
}

// Presence in a SHOOT delta can invalidate the negative even when the value is
// unchanged. Emit only actual edits, never the whole parameter tree.
std::string settings_delta_json(const RenderSettings& before, const RenderSettings& after) {
    std::string delta = "{";
    bool any = false;
    const auto add = [&delta, &any](const char* name, const std::string& value) {
        if (any) delta += ", ";
        delta += json_string(name) + ": " + value;
        any = true;
    };
    if (before.film_stock != after.film_stock) add("film_stock", json_string(after.film_stock));
    if (before.print_stock != after.print_stock) add("print_stock", json_string(after.print_stock));
    if (before.working_color_space != after.working_color_space) {
        add("input_color_space", json_string(after.working_color_space));
        add("output_color_space", json_string(after.working_color_space));
    }
    if (before.intermediate() != after.intermediate()) {
        add("input_cctf_decoding", after.intermediate() ? "true" : "false");
        add("output_cctf_encoding", after.intermediate() ? "true" : "false");
    }
    if (before.scan != after.scan) {
        add("scan_color_space", json_string(after.scan_space()));
        add("output_gamut_compression", json_string(after.mapping()));
    }
    if (before.exposure_compensation_ev != after.exposure_compensation_ev) {
        add("exposure_compensation_ev", json_number(after.exposure_compensation_ev));
    }
    if (before.highlight_extension_ev != after.highlight_extension_ev) {
        add("highlight_extension_ev", json_number(after.highlight_extension_ev));
    }
    if (before.print_exposure != after.print_exposure) {
        add("print_exposure", json_number(after.print_exposure));
    }
    if (before.halation_active != after.halation_active) {
        add("halation_active", after.halation_active ? "true" : "false");
    }
    if (before.y_filter_shift != after.y_filter_shift) add("y_filter_shift", json_number(after.y_filter_shift));
    if (before.m_filter_shift != after.m_filter_shift) add("m_filter_shift", json_number(after.m_filter_shift));
    if (before.halation_amount != after.halation_amount) add("halation_amount", json_number(after.halation_amount));
    if (effective_boost(before) != effective_boost(after)) add("halation_boost_ev", json_number(effective_boost(after)));
    if (before.halation_scatter_amount != after.halation_scatter_amount) add("halation_scatter_amount", json_number(after.halation_scatter_amount));
    delta += "}";
    return any ? delta : std::string();
}

std::string invalidated_from_reply(const std::string& reply) {
    if (reply.find("\"invalidated\": \"shoot\"") != std::string::npos ||
        reply.find("\"invalidated\":\"shoot\"") != std::string::npos) return "shoot";
    if (reply.find("\"invalidated\": \"print\"") != std::string::npos ||
        reply.find("\"invalidated\":\"print\"") != std::string::npos) return "print";
    throw std::runtime_error("spk_set_params returned no recognised invalidation layer");
}

template<bool rgb_only = false>
uint64_t input_hash(const float* rgba, size_t elements) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(rgba);
    const size_t byte_count = elements * sizeof(float);
    constexpr uint64_t prime = 1099511628211ULL;
    const auto mix = [prime](uint64_t hash, uint64_t word) { return (hash ^ word) * prime; };
    // Four independent lanes break the serial multiply dependency of FNV-1a.
    // This is only an in-process content key, so its value need not be stable
    // across builds; every pixel still contributes and collision behaviour is
    // unchanged in kind. memcpy avoids unaligned/strict-aliasing loads.
    uint64_t h0 = 14695981039346656037ULL;
    uint64_t h1 = h0 ^ 0x9e3779b97f4a7c15ULL;
    uint64_t h2 = h0 ^ 0xbf58476d1ce4e5b9ULL;
    uint64_t h3 = h0 ^ 0x94d049bb133111ebULL;
    size_t offset = 0;
    for (; offset + 4 * sizeof(uint64_t) <= byte_count; offset += 4 * sizeof(uint64_t)) {
        uint64_t w0, w1, w2, w3;
        std::memcpy(&w0, bytes + offset, sizeof(uint64_t));
        std::memcpy(&w1, bytes + offset + sizeof(uint64_t), sizeof(uint64_t));
        std::memcpy(&w2, bytes + offset + 2 * sizeof(uint64_t), sizeof(uint64_t));
        std::memcpy(&w3, bytes + offset + 3 * sizeof(uint64_t), sizeof(uint64_t));
        // Windows x64 is little-endian. Each second word contains B and
        // alpha, including the final pixel of an odd-width staged row.
        if (rgb_only) { w1 &= 0xffffffffULL; w3 &= 0xffffffffULL; }
        h0 = mix(h0, w0); h1 = mix(h1, w1); h2 = mix(h2, w2); h3 = mix(h3, w3);
    }
    for (; offset + sizeof(uint64_t) <= byte_count; offset += sizeof(uint64_t)) {
        uint64_t word = 0;
        std::memcpy(&word, bytes + offset, sizeof(word));
        if (rgb_only && (offset & 8u)) word &= 0xffffffffULL;
        h0 = mix(h0, word);
    }
    for (; offset < byte_count; ++offset) h0 = mix(h0, bytes[offset]);
    uint64_t hash = h0 ^ (h1 + 0x9e3779b97f4a7c15ULL + (h0 << 6) + (h0 >> 2));
    hash ^= h2 + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
    hash ^= h3 + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
    return mix(hash ^ byte_count, byte_count);
}

struct AxisSample {
    uint32_t lower = 0;
    uint32_t upper = 0;
    float weight = 0.0f;
};

std::vector<AxisSample> resample_axis(uint32_t source_size, uint32_t output_size) {
    std::vector<AxisSample> samples(output_size);
    for (uint32_t i = 0; i < output_size; ++i) {
        const double source = (double(i) + 0.5) * source_size / output_size - 0.5;
        const double clamped = std::max(0.0, std::min(source, double(source_size - 1)));
        AxisSample& sample = samples[i];
        sample.lower = uint32_t(clamped);
        sample.upper = std::min(sample.lower + 1, source_size - 1);
        sample.weight = float(clamped - sample.lower);
    }
    return samples;
}

std::vector<uint16_t> copy_result(const spk_result& result, uint32_t width, uint32_t height,
                                  const char* operation, bool allow_upscale) {
    if (!result.rgba16 || result.width == 0 || result.height == 0 ||
        result.row_stride_px < result.width || (!allow_upscale &&
        (result.width != width || result.height != height))) {
        throw std::runtime_error(std::string(operation) + " returned an unexpected RGBA16 layout");
    }
    std::vector<uint16_t> output(size_t(width) * height * 4);
    if (result.width == width && result.height == height) {
        for (uint32_t y = 0; y < height; ++y) {
            const uint16_t* src = result.rgba16 + size_t(y) * result.row_stride_px * 4;
            uint16_t* dst = output.data() + size_t(y) * width * 4;
            std::memcpy(dst, src, size_t(width) * 4 * sizeof(uint16_t));
        }
        return output;
    }
    if (!allow_upscale) {
        throw std::runtime_error(std::string(operation) + " cannot resize a full-tier result");
    }

    // Precompute the two sampling axes once. The inner loop is float-only and
    // performs no coordinate arithmetic; final renders never take this path.
    const std::vector<AxisSample> xs = resample_axis(result.width, width);
    const std::vector<AxisSample> ys = resample_axis(result.height, height);
    for (uint32_t y = 0; y < height; ++y) {
        const AxisSample& sy = ys[y];
        const uint16_t* row0 = result.rgba16 + size_t(sy.lower) * result.row_stride_px * 4;
        const uint16_t* row1 = result.rgba16 + size_t(sy.upper) * result.row_stride_px * 4;
        uint16_t* dst = output.data() + size_t(y) * width * 4;
        for (uint32_t x = 0; x < width; ++x) {
            const AxisSample& sx = xs[x];
            const float wx = sx.weight;
            for (uint32_t c = 0; c < 4; ++c) {
                const float top = row0[sx.lower * 4 + c] +
                    wx * (float(row0[sx.upper * 4 + c]) - float(row0[sx.lower * 4 + c]));
                const float bottom = row1[sx.lower * 4 + c] +
                    wx * (float(row1[sx.upper * 4 + c]) - float(row1[sx.lower * 4 + c]));
                const float value = top + sy.weight * (bottom - top);
                dst[x * 4 + c] = uint16_t(value + 0.5f);
            }
        }
    }
    return output;
}

std::string diagnostic_progress(spk_session* session, const spk_result& result) {
    const char* enabled = std::getenv("SPEKTRAFILM_NODE_TIMINGS");
    if (!enabled || !*enabled || std::strcmp(enabled, "0") == 0) return {};
    StringGuard reply;
    if (spk_progress(session, result.progress_id, &reply.value) != SPK_OK) {
        throw std::runtime_error(engine_error(nullptr, "spk_progress failed"));
    }
    return reply.value ? reply.value : "";
}

}  // namespace

uint64_t input_row_hash(const float* rgba, size_t elements) {
    return input_hash(rgba, elements);
}

static uint64_t hash_rows(const float* const* rows_top_down,
                       uint32_t width, uint32_t height,
                       float* flipped_top_down,
                       std::vector<uint64_t>& row_hash_scratch,
                       bool pack_rgb, bool* opaque, PackedInputKey* previous, double time,
                       bool rgb_only) {
    const size_t row_elements = size_t(width) * 4;
    row_hash_scratch.resize(height);
    // Same-time edits normally change only parameters. Compare every RGB
    // bit against the retained allocation and require exact opaque alpha.
    // Never assume that the host's row pointers identify frame content.
    const bool packed = opaque && pack_rgb && flipped_top_down;
    const bool compare = packed && previous && previous->opaque && previous->time == time &&
                         previous->width == width && previous->height == height;
    if (previous) previous->opaque = false;
    std::atomic<bool> all_opaque{opaque && pack_rgb && flipped_top_down};
    auto process = [&](uint32_t begin, uint32_t end) {
        // Check alpha while the four RGBA pixels are in registers. A single
        // differing bit keeps the original alpha path for the entire frame.
        __m128i mismatch = _mm_setzero_si128();
        const __m128i one = _mm_castps_si128(_mm_set1_ps(1.0f));
        for (uint32_t y = begin; y < end; ++y) {
            const float* source = rows_top_down[y];
            if (!source) throw std::runtime_error("hash_ofx_rows: null input row");
            const float* hashed = source;
            if (flipped_top_down && pack_rgb) {
                float* dst = flipped_top_down + size_t(y) * width * 3;
                const __m128i first_channel = _mm_set_epi32(0, 0, 0, -1);
                const __m128i first_three = _mm_set_epi32(0, -1, -1, -1);
                size_t x = 0;
                for (; x + 4 <= width; x += 4) {
                    const __m128 a = _mm_loadu_ps(source + x * 4);
                    const __m128 b = _mm_loadu_ps(source + x * 4 + 4);
                    const __m128 c = _mm_loadu_ps(source + x * 4 + 8);
                    const __m128 d = _mm_loadu_ps(source + x * 4 + 12);
                    if (opaque) {
                        const auto ab = _mm_unpackhi_ps(a, b);
                        const auto cd = _mm_unpackhi_ps(c, d);
                        const auto alpha = _mm_castps_si128(_mm_movehl_ps(cd, ab));
                        mismatch = _mm_or_si128(mismatch, _mm_xor_si128(alpha, one));
                    }
                    // RGB channels of four pixels occupy exactly three vectors.
                    const __m128i abc = _mm_or_si128(_mm_and_si128(_mm_castps_si128(a), first_three),
                                                     _mm_slli_si128(_mm_castps_si128(b), 12));
                    const __m128 bcd = _mm_shuffle_ps(b, c, _MM_SHUFFLE(1, 0, 2, 1));
                    const __m128i def = _mm_or_si128(
                        _mm_and_si128(_mm_srli_si128(_mm_castps_si128(c), 8), first_channel),
                        _mm_slli_si128(_mm_castps_si128(d), 4));
                    if (compare) {
                        auto difference = [&](size_t offset, __m128i rgb) {
                            const auto prior = _mm_loadu_ps(dst + x * 3 + offset);
                            return _mm_xor_si128(rgb, _mm_castps_si128(prior));
                        };
                        mismatch = _mm_or_si128(mismatch, difference(0, abc));
                        mismatch = _mm_or_si128(mismatch, difference(4, _mm_castps_si128(bcd)));
                        mismatch = _mm_or_si128(mismatch, difference(8, def));
                    } else {
                        _mm_storeu_ps(dst + x * 3, _mm_castsi128_ps(abc));
                        _mm_storeu_ps(dst + x * 3 + 4, bcd);
                        _mm_storeu_ps(dst + x * 3 + 8, _mm_castsi128_ps(def));
                    }
                }
                for (; x < width; ++x) {
                    if (compare) {
                        if (std::memcmp(dst + x * 3, source + x * 4, 3 * sizeof(float))) mismatch = one;
                    } else std::memcpy(dst + x * 3, source + x * 4, 3 * sizeof(float));
                    if (opaque && source[x * 4 + 3] != 1.0f) mismatch = one;
                }
            } else if (flipped_top_down) {
                float* destination = flipped_top_down + size_t(y) * row_elements;
                std::copy(source, source + row_elements, destination);
                hashed = destination;
            }
            if (!compare) row_hash_scratch[y] = rgb_only ? input_hash<true>(hashed, row_elements)
                                                         : input_hash(hashed, row_elements);
        }
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(mismatch, _mm_setzero_si128())) != 0xffff)
            all_opaque.store(false, std::memory_order_relaxed);
    };

    // Small frames do not amortise thread creation. Large frames use disjoint
    // row ranges and at most eight tasks, including the calling thread.
    const uint64_t elements = uint64_t(row_elements) * height;
    const uint32_t workers = elements >= 1000000 ? std::min(height, 8u) : 1u;
    if (workers == 1) {
        process(0, height);
    } else {
        const uint32_t chunk = (height + workers - 1) / workers;
        std::vector<std::future<void>> tasks;
        tasks.reserve(workers - 1);
        for (uint32_t begin = 0; begin < height;) {
            const uint32_t end = std::min(height, begin + chunk);
            if (end == height) process(begin, end);
            else tasks.emplace_back(std::async(std::launch::async, process, begin, end));
            begin = end;
        }
        for (auto& task : tasks) task.get();
    }

    if (opaque) *opaque = all_opaque.load(std::memory_order_relaxed);
    if (compare) {
        if (*opaque) {
            previous->opaque = true;
            return previous->hash;
        }
        // Upstream edit. The key is already invalid, so repack once.
        return hash_ofx_rows(rows_top_down, width, height, flipped_top_down,
                             row_hash_scratch, pack_rgb, opaque, previous, time);
    }
    // This is deliberately the original serial combination order: parallelism
    // must not change cache identity or which completed frame can be reused.
    uint64_t hash = 14695981039346656037ULL;
    for (uint32_t y = 0; y < height; ++y)
        hash = (hash ^ row_hash_scratch[y]) * 1099511628211ULL;
    hash = (hash ^ height) * 1099511628211ULL;
    if (previous && packed) *previous = {width, height, time, hash, *opaque};
    return hash;
}

uint64_t hash_ofx_rows(const float* const* rows, uint32_t w, uint32_t h, float* flipped,
                       std::vector<uint64_t>& scratch, bool pack, bool* opaque,
                       PackedInputKey* previous, double time) {
    return hash_rows(rows, w, h, flipped, scratch, pack, opaque, previous, time, false);
}

uint64_t staged_rgb_hash(const float* const* rows, uint32_t w, uint32_t h,
                         std::vector<uint64_t>& scratch) {
    return hash_rows(rows, w, h, nullptr, scratch, false, nullptr, nullptr, 0, true);
}

namespace {

template<class Process>
void for_output_rows(float* const* output, const float* const* original,
                     uint32_t width, uint32_t height, Process process) {
    for (uint32_t y = 0; y < height; ++y) {
        if (!output[y] || !original[y]) throw std::runtime_error("null OFX output or source row");
    }
    const uint32_t workers = uint64_t(width) * height >= 250000 ? std::min(height, 8u) : 1u;
    if (workers == 1) {
        process(0, height);
        return;
    }
    const uint32_t chunk = (height + workers - 1) / workers;
    std::vector<std::future<void>> tasks;
    tasks.reserve(workers - 1);
    for (uint32_t begin = 0; begin < height;) {
        const uint32_t end = std::min(height, begin + chunk);
        if (end == height) process(begin, end);
        else tasks.emplace_back(std::async(std::launch::async, process, begin, end));
        begin = end;
    }
    for (auto& task : tasks) task.get();
}

float finite_rgb(float v) { return std::isfinite(v) ? v : 0.0f; }
// Interpolate all three legacy channels in parallel. Round only after
// the vertical pass, then replace the unused fourth lane with host alpha.
struct Preview16 { __m128 rgb; };
Preview16 horizontal_sample(const uint16_t* a, const uint16_t* b, float w) {
    auto load = [](const uint16_t* p) {
        const auto codes = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(p));
        return _mm_cvtepi32_ps(_mm_unpacklo_epi16(codes, _mm_setzero_si128()));
    };
    const auto left = load(a);
    return {_mm_add_ps(left, _mm_mul_ps(_mm_set1_ps(w), _mm_sub_ps(load(b), left)))};
}
__m128 vertical_sample(Preview16 a, Preview16 b, float w, float alpha) {
    const auto v = _mm_add_ps(a.rgb, _mm_mul_ps(_mm_set1_ps(w), _mm_sub_ps(b.rgb, a.rgb)));
    const auto rounded = _mm_cvttps_epi32(_mm_add_ps(v, _mm_set1_ps(0.5f)));
    const auto rgb = _mm_div_ps(_mm_cvtepi32_ps(rounded), _mm_set1_ps(65535.0f));
    const auto mask = _mm_castsi128_ps(_mm_set_epi32(-1, 0, 0, 0));
    return _mm_or_ps(_mm_andnot_ps(mask, rgb), _mm_setr_ps(0, 0, 0, alpha));
}

// Floating output retains double precision through both interpolation passes.
using PreviewFloat = std::array<double, 3>;
double interpolate(double a, double b, float w) { return a * (1.0 - w) + b * w; }
PreviewFloat horizontal_sample(const float* a, const float* b, float w) {
    PreviewFloat pixel;
    for (unsigned c = 0; c < 3; ++c)
        pixel[c] = interpolate(finite_rgb(a[c]), finite_rgb(b[c]), w);
    return pixel;
}
__m128 vertical_sample(const PreviewFloat& a, const PreviewFloat& b, float w, float alpha) {
    return _mm_setr_ps(float(interpolate(a[0], b[0], w)), float(interpolate(a[1], b[1], w)),
                       float(interpolate(a[2], b[2], w)), alpha);
}

// A full UHD output writes 126 MiB. Bypass cache allocation on aligned,
// disjoint rows. In-place and unaligned host images use regular stores.
bool stream_row(float* dst, const float* src, uint32_t width, uint32_t height) {
    const uintptr_t d = reinterpret_cast<uintptr_t>(dst);
    const uintptr_t s = reinterpret_cast<uintptr_t>(src);
    return uint64_t(width) * height >= 1920u * 1080u && (d & 15u) == 0 &&
           (d > s ? d - s : s - d) >= size_t(width) * 4 * sizeof(float);
}

void store_pixel(float* dst, __m128 pixel, bool stream) {
    if (stream) _mm_stream_ps(dst, pixel);
    else _mm_storeu_ps(dst, pixel);
}

template<unsigned Channels, typename Source>
void resize_output(const Source* pixels, const RenderView& view, float* const* output,
                   const float* const* original, uint32_t width, uint32_t height, bool opaque) {
    using Row = std::vector<decltype(horizontal_sample(pixels, pixels, 0.f))>;
    const auto xs = resample_axis(view.width, width);
    const auto ys = resample_axis(view.height, height);
    auto horizontal = [&](Row& row, uint32_t y) {
        const Source* src = pixels + size_t(y) * view.row_stride_px * Channels;
        for (uint32_t x = 0; x < width; ++x) {
            const auto& sx = xs[x];
            row[x] = horizontal_sample(src + size_t(sx.lower)*Channels,
                                       src + size_t(sx.upper)*Channels, sx.weight);
        }
    };
    for_output_rows(output, original, width, height, [&](uint32_t begin, uint32_t end) {
        Row top(width), bottom(width);
        bool streamed = false;
        uint32_t top_y = view.height, bottom_y = view.height;
        for (uint32_t y = begin; y < end; ++y) {
            const auto& sy = ys[y];
            if (sy.lower != top_y) {
                if (sy.lower == bottom_y) top.swap(bottom);
                else horizontal(top, sy.lower);
                if (sy.upper != sy.lower) horizontal(bottom, sy.upper);
                top_y = sy.lower;
                bottom_y = sy.upper;
            }
            const Row& next = top_y == bottom_y ? top : bottom;
            float* dst = output[y];
            const float* alpha = original[y];
            const bool stream = stream_row(dst, alpha, width, height);
            streamed |= stream;
            for (uint32_t x = 0; x < width; ++x) {
                const float a = opaque ? 1.0f : alpha[4*x+3];
                store_pixel(dst + 4*x, vertical_sample(top[x], next[x], sy.weight, a), stream);
            }
        }
        if (streamed) _mm_sfence();
    });
}

} // namespace

void convert_ofx_output_rows(float* const* output_rows_top_down,
                             const uint16_t* rendered_rgba16,
                             size_t rendered_row_stride_px,
                             const float* const* original_rows_top_down,
                             uint32_t width, uint32_t height, bool opaque) {
    for_output_rows(output_rows_top_down, original_rows_top_down, width, height, [&](uint32_t begin, uint32_t end) {
        bool streamed = false;
        const auto alpha_mask = _mm_castsi128_ps(_mm_set_epi32(-1, 0, 0, 0));
        for (uint32_t y = begin; y < end; ++y) {
            float* destination = output_rows_top_down[y];
            const float* original = original_rows_top_down[y];
            const uint16_t* source = rendered_rgba16 +
                                     size_t(y) * rendered_row_stride_px * 4;
            const bool stream = stream_row(destination, original, width, height);
            streamed |= stream;
            for (uint32_t x = 0; x < width; ++x) {
                const auto codes = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(source + 4*x));
                const auto values = _mm_cvtepi32_ps(_mm_unpacklo_epi16(codes, _mm_setzero_si128()));
                const auto rgb = _mm_div_ps(values, _mm_set1_ps(65535.0f));
                const auto alpha = opaque ? _mm_setr_ps(0, 0, 0, 1)
                                          : _mm_and_ps(alpha_mask, _mm_loadu_ps(original + 4*x));
                store_pixel(destination + 4*x, _mm_or_ps(_mm_andnot_ps(alpha_mask, rgb), alpha), stream);
            }
        }
        if (streamed) _mm_sfence();
    });
}

void convert_ofx_output_view(float* const* output_rows_top_down,
                             const RenderView& rendered,
                             const float* const* original_rows_top_down,
                             uint32_t width, uint32_t height, bool opaque) {
    if ((!rendered.rgba16 && !rendered.rgb32) || !rendered.width || !rendered.height || !width || !height ||
        rendered.row_stride_px < rendered.width)
        throw std::runtime_error("convert_ofx_output_view: invalid layout");
    if (rendered.width != width || rendered.height != height) {
        if (rendered.rgb32)
            resize_output<3>(rendered.rgb32, rendered, output_rows_top_down, original_rows_top_down, width, height, opaque);
        else
            resize_output<4>(rendered.rgba16, rendered, output_rows_top_down, original_rows_top_down, width, height, opaque);
        return;
    }
    if (!rendered.rgb32) {
        convert_ofx_output_rows(output_rows_top_down, rendered.rgba16, rendered.row_stride_px,
                                original_rows_top_down, width, height, opaque);
        return;
    }
    for_output_rows(output_rows_top_down, original_rows_top_down, width, height, [&](uint32_t begin, uint32_t end) {
        bool streamed = false;
        for (uint32_t y = begin; y < end; ++y) {
            const float* src = rendered.rgb32 + size_t(y) * rendered.row_stride_px * 3;
            float* dst = output_rows_top_down[y];
            const float* original = original_rows_top_down[y];
            const bool stream = stream_row(dst, original, width, height);
            streamed |= stream;
            for (uint32_t x = 0; x < width; ++x) {
                const auto pixel = _mm_setr_ps(finite_rgb(src[3*x]), finite_rgb(src[3*x+1]),
                                               finite_rgb(src[3*x+2]), opaque ? 1.0f : original[4*x+3]);
                store_pixel(dst + 4*x, pixel, stream);
            }
        }
        if (streamed) _mm_sfence();
    });
}

struct Renderer::Impl {
    struct CachedResult {
        bool valid = false;
        double time = 0.0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t engine_width = 0;
        uint32_t engine_height = 0;
        uint64_t hash = 0;
        RenderSettings settings;
        // Both tiers keep native engine results. Only legacy callers
        // materialise a host-sized contiguous copy on demand.
        spk_result result{};
        spk_float_result floating{};
        std::vector<uint16_t> pixels;
        ~CachedResult() { spk_result_free(&result); spk_float_result_free(&floating); }
    };

    spk_session* session = nullptr;
    bool has_frame = false;
    bool device_source = false;
    double time = 0.0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t hash = 0;
    RenderSettings settings;
    // At most one completed OFX-size result per tier. This removes redundant
    // host requests without pretending to accelerate first-time playback.
    std::array<CachedResult, 2> completed;
};

const char* const kW1ParamsJson = R"json({
  "film_stock": "kodak_portra_400",
  "auto_exposure": false,
  "print_stock": "kodak_portra_endura",
  "input_color_space": "sRGB",
  "input_cctf_decoding": false,
  "output_color_space": "sRGB",
  "output_cctf_encoding": false,
  "grain_active": false,
  "grain_sublayers_active": false,
  "glare_active": false
})json";

void shutdown_engine() {
    std::lock_guard<std::mutex> lock(g_engine_mutex);
    if (!g_engine || g_renderers) return;
    spk_engine_destroy(g_engine);
    g_engine = nullptr;
    g_engine_resources.clear();
}

Renderer::Renderer() : impl_(new Impl()) {
    std::lock_guard<std::mutex> lock(g_engine_mutex);
    ++g_renderers;
}

#ifdef SPK_OFX_CUDA
bool Renderer::render_device(const spk::ofx::DeviceFrame& frame, double time, const std::string& resources,
                             const RenderSettings& settings, RenderQuality quality,
                             RenderStats& stats, std::string& error) {
    const auto start = diagnostics::Clock::now();
    std::lock_guard<std::mutex> lock(g_engine_mutex);
    RenderStats local;
    local.engine_lock_wait_ms = diagnostics::milliseconds(start);
    ensure_engine(resources);
    validate_settings(settings);
    auto& state = *impl_;
    const bool fresh = !state.session || !state.device_source || !state.has_frame ||
                       state.width != frame.width || state.height != frame.height;
    if (fresh && state.session) {
        spk_session_release(state.session);
        state.session = nullptr;
    }
    state.has_frame = false;
    const auto params = fresh ? full_params_json(settings) : settings_delta_json(state.settings, settings);
    const auto tier = quality == RenderQuality::Preview ? "live" : "full";
    spk::ofx::DeviceStats device;
    if (!spk::ofx::render_device(g_engine, state.session, frame, params.c_str(), !fresh && state.time == time,
                                 tier, settings.uses_float_output(), device, error)) {
        if (state.session) spk_session_release(state.session);
        state.session = nullptr;
        return false;
    }
    state.time = time;
    state.width = frame.width;
    state.height = frame.height;
    state.settings = settings;
    state.device_source = state.has_frame = true;
    local.transport = "cuda-vulkan";
    local.opened_new_session = fresh;
    local.replaced_frame = !fresh && device.changed;
    local.tier = tier;
    local.engine_width = device.width;
    local.engine_height = device.height;
    local.negative_was_cached = local.reprint = device.cached_negative;
    local.open_ms = device.acquire_ms + device.prepare_ms;
    local.engine_wall_ms = local.elapsed_ms = device.render_ms;
    local.result_copy_ms = device.release_ms;
    local.total_ms = diagnostics::milliseconds(start);
    publish_render_stats(&stats, local);
    return true;
}
#endif

#ifdef SPEKTRALAB_CLIP_CACHE_PROBE
std::string bridge_memory_report_for_probe() {
    std::lock_guard<std::mutex> lock(g_engine_mutex);
    return spk_memory_report(g_engine);
}
#endif

Renderer::~Renderer() {
    std::lock_guard<std::mutex> lock(g_engine_mutex);
    --g_renderers;
    if (impl_->session) spk_session_release(impl_->session);
    impl_->session = nullptr;
}

std::vector<uint16_t> Renderer::render(const float* rgba_top,
                                       uint32_t width,
                                       uint32_t height,
                                       double time,
                                       const std::string& resources_dir,
                                       const RenderSettings& settings,
                                       RenderStats* stats,
                                       std::string* open_json,
                                       RenderQuality quality) {
    return render_cached(rgba_top, width, height, time, resources_dir, settings, stats,
                         open_json, quality);
}

const std::vector<uint16_t>& Renderer::render_cached(const float* rgba_top,
                                                     uint32_t width,
                                                     uint32_t height,
                                                     double time,
                                                     const std::string& resources_dir,
                                                     const RenderSettings& settings,
                                                     RenderStats* stats,
                                                     std::string* open_json,
                                                     RenderQuality quality) {
    if (settings.uses_float_output())
        throw std::runtime_error("float output requires render_view; the legacy vector API is RGBA16");
    const auto total_begin = std::chrono::steady_clock::now();
    const RenderView view = render_view(rgba_top, width, height, time, resources_dir, settings,
                                        stats, open_json, quality);
    Impl::CachedResult& cached = impl_->completed[quality == RenderQuality::Preview ? 1 : 0];
    const size_t elements = size_t(width) * height * 4;
    if (cached.pixels.size() != elements) {
        const auto copy_begin = std::chrono::steady_clock::now();
        cached.pixels = copy_result(cached.result, width, height, "legacy render",
                                    quality == RenderQuality::Preview);
        if (stats) {
            stats->result_copy_ms += std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - copy_begin).count();
            stats->total_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - total_begin).count();
        }
    }
    return cached.pixels;
}

RenderView Renderer::render_view(const float* pixels,
                                 uint32_t width,
                                 uint32_t height,
                                 double time,
                                 const std::string& resources_dir,
                                 const RenderSettings& settings,
                                 RenderStats* stats,
                                 std::string* open_json,
                                 RenderQuality quality,
                                 const uint64_t* precomputed_hash,
                                 bool input_bottom_up,
                                 uint32_t input_channels) {
    using Clock = std::chrono::steady_clock;
    const auto elapsed = [](Clock::time_point begin, Clock::time_point end) {
        return std::chrono::duration<double, std::milli>(end - begin).count();
    };
    const Clock::time_point total_begin = Clock::now();
    if (!pixels || width == 0 || height == 0) {
        throw std::runtime_error("Renderer::render_view: empty input frame");
    }
    if (input_channels != 3 && input_channels != 4)
        throw std::runtime_error("Renderer::render_view: expected RGB or RGBA input");
    validate_settings(settings);
    const uint64_t pixel_count = uint64_t(width) * height;
    if (pixel_count > std::numeric_limits<size_t>::max() / sizeof(float) / input_channels) {
        throw std::runtime_error("Renderer::render_view: frame is too large for this process");
    }
    const size_t row_elements = size_t(width) * input_channels;
    const Clock::time_point hash_begin = Clock::now();
    uint64_t hash = 0;
    if (precomputed_hash) {
        hash = *precomputed_hash;
    } else if (input_bottom_up) {
        hash = 14695981039346656037ULL;
        for (uint32_t y = 0; y < height; ++y) {
            const float* row = pixels + size_t(height - 1 - y) * row_elements;
            hash = (hash ^ input_hash(row, row_elements)) * 1099511628211ULL;
        }
        hash = (hash ^ height) * 1099511628211ULL;
    } else {
        hash = input_hash(pixels, row_elements * height);
    }
    const double hash_ms = precomputed_hash ? 0.0 : elapsed(hash_begin, Clock::now());
    if (open_json) open_json->clear();

    const auto lock_begin = Clock::now();
    std::lock_guard<std::mutex> lock(g_engine_mutex);
    const double lock_wait_ms = elapsed(lock_begin, Clock::now());
    ensure_engine(resources_dir);

    const bool preview = quality == RenderQuality::Preview;
    const size_t tier_index = preview ? 1 : 0;
    const char* tier_name = preview ? "live" : "full";
    RenderStats local_stats;
    local_stats.engine_lock_wait_ms = lock_wait_ms;
    local_stats.input_hash = hash;
    local_stats.hash_ms = hash_ms;
    local_stats.tier = tier_name;

    Impl::CachedResult& cached = impl_->completed[tier_index];
    const auto cached_view = [&cached]() -> RenderView {
        RenderView view;
        view.rgba16 = cached.result.rgba16;
        view.rgb32 = cached.floating.rgb;
        view.width = cached.result.width;
        view.height = cached.result.height;
        view.row_stride_px = cached.result.row_stride_px;
        return view;
    };
    if (cached.valid && cached.time == time && cached.width == width &&
        cached.height == height && cached.hash == hash &&
        settings_equal(cached.settings, settings)) {
        local_stats.result_cache_hit = true;
        local_stats.invalidated = "none";
        local_stats.engine_width = cached.engine_width;
        local_stats.engine_height = cached.engine_height;
        local_stats.total_ms = elapsed(total_begin, Clock::now());
        publish_render_stats(stats, local_stats);
        return cached_view();
    }

    const bool new_session = !impl_->has_frame || !impl_->session || impl_->device_source ||
                             impl_->width != width || impl_->height != height;
    const bool new_frame = new_session || impl_->time != time || impl_->hash != hash;
    local_stats.opened_new_session = new_session;
    local_stats.replaced_frame = new_frame && !new_session;
    local_stats.invalidated = new_frame ? "shoot" : "none";

    spk_image input{};
    input.data = pixels;
    input.width = width;
    input.height = height;
    input.channels = input_channels;

    ResultGuard rendered;
    if (new_frame) {
        const Clock::time_point open_begin = Clock::now();
        StringGuard open_reply;
        char** reply = open_json ? &open_reply.value : nullptr;
        SessionGuard opened;
        spk_session* render_session = impl_->session;
        if (new_session) {
            if (impl_->session) spk_session_release(impl_->session);
            impl_->session = nullptr;
            impl_->has_frame = false;
            const std::string params = full_params_json(settings);
            opened.session = input_bottom_up
                ? spk_open_bottom_up(g_engine, &input, params.c_str(), reply)
                : spk_open(g_engine, &input, params.c_str(), reply);
            render_session = opened.session;
        } else {
            const spk_status status = input_bottom_up
                ? spk_replace_frame_bottom_up(impl_->session, &input, reply)
                : spk_replace_frame(impl_->session, &input, reply);
            if (status != SPK_OK) {
                throw std::runtime_error(engine_error(g_engine, "spk_replace_frame failed"));
            }
            // A new time/content does not imply unchanged controls. Animated
            // parameters and edits during playback must reach the retained
            // session before rendering this replacement frame.
            const std::string delta = settings_delta_json(impl_->settings, settings);
            if (!delta.empty()) {
                StringGuard reply;
                if (spk_set_params(render_session, delta.c_str(), &reply.value) != SPK_OK)
                    throw std::runtime_error(engine_error(g_engine, "spk_set_params failed"));
            }
        }
        local_stats.open_ms = elapsed(open_begin, Clock::now());
        if (!render_session) {
            throw std::runtime_error(engine_error(g_engine, "spk_open failed"));
        }
        if (open_json) *open_json = open_reply.value ? open_reply.value : "";

        const Clock::time_point engine_begin = Clock::now();
        if (rendered.run(render_session, tier_name, false, settings.uses_float_output()) != SPK_OK) {
            throw std::runtime_error(engine_error(
                g_engine, preview ? "spk_render(live) failed" : "spk_render(full) failed"));
        }
        local_stats.engine_wall_ms = elapsed(engine_begin, Clock::now());
        local_stats.progress_json = diagnostic_progress(render_session, rendered.result);
        if (opened.session) {
            impl_->session = opened.session;
            opened.session = nullptr;
        }
    } else {
        const std::string delta = settings_delta_json(impl_->settings, settings);
        if (!delta.empty()) {
            StringGuard reply;
            if (spk_set_params(impl_->session, delta.c_str(), &reply.value) != SPK_OK) {
                throw std::runtime_error(engine_error(g_engine, "spk_set_params failed"));
            }
            local_stats.invalidated = invalidated_from_reply(reply.value ? reply.value : "");
        }

        const Clock::time_point engine_begin = Clock::now();
        if (rendered.run(impl_->session, tier_name, true, settings.uses_float_output()) != SPK_OK) {
            throw std::runtime_error(engine_error(
                g_engine, preview ? "spk_reprint(live) failed" : "spk_reprint(full) failed"));
        }
        local_stats.engine_wall_ms = elapsed(engine_begin, Clock::now());
        local_stats.progress_json = diagnostic_progress(impl_->session, rendered.result);
    }
    local_stats.engine_width = rendered.result.width;
    local_stats.engine_height = rendered.result.height;
    local_stats.elapsed_ms = rendered.result.elapsed_ms;
    local_stats.reprint = rendered.result.reprint != 0;
    local_stats.negative_was_cached = rendered.result.negative_was_cached != 0;
    if ((!rendered.result.rgba16 && !rendered.floating.rgb) || !rendered.result.width || !rendered.result.height ||
        rendered.result.row_stride_px < rendered.result.width ||
        (!preview && (rendered.result.width != width || rendered.result.height != height)))
        throw std::runtime_error("render returned an unexpected RGBA16 layout");

    impl_->time = time;
    impl_->device_source = false;
    impl_->width = width;
    impl_->height = height;
    impl_->hash = hash;
    impl_->settings = settings;
    impl_->has_frame = true;
    cached.time = time;
    cached.width = width;
    cached.height = height;
    cached.engine_width = local_stats.engine_width;
    cached.engine_height = local_stats.engine_height;
    cached.hash = hash;
    cached.settings = settings;
    std::vector<uint16_t>().swap(cached.pixels);
    spk_result_free(&cached.result);
    spk_float_result_free(&cached.floating);
    cached.result = rendered.result;
    cached.floating = rendered.floating;
    rendered.result = spk_result{};
    rendered.floating = spk_float_result{};
    cached.valid = true;
    local_stats.total_ms = elapsed(total_begin, Clock::now());
    publish_render_stats(stats, local_stats);
    const RenderView view = cached_view();
    if ((!view.rgba16 && !view.rgb32) || view.row_stride_px < view.width) {
        throw std::runtime_error("completed render has an invalid RGBA16 view");
    }
    return view;
}

std::vector<uint16_t> render_w1(const float* rgba_top,
                                uint32_t width,
                                uint32_t height,
                                const std::string& resources_dir,
                                double* elapsed_ms,
                                std::string* open_json) {
    Renderer renderer;
    RenderSettings settings;
    settings.working_color_space = "sRGB";
    RenderStats stats;
    std::vector<uint16_t> output = renderer.render(rgba_top, width, height, 0.0, resources_dir,
                                                   settings, &stats, open_json);
    if (elapsed_ms) *elapsed_ms = stats.elapsed_ms;
    return output;
}

}}  // namespace spektralab::ofx
