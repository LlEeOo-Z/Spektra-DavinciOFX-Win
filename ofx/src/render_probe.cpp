// Standalone W2/W2.1 probe. It exercises the exact bridge used by Resolve,
// checks controls and negative caching, and pins the live/full render split.
#include "engine_bridge.hpp"
#include "../../engine/src/core/profile.hpp"

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <limits>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using spektralab::ofx::Renderer;
using spektralab::ofx::ScanMode;
using spektralab::ofx::RenderQuality;
using spektralab::ofx::RenderSettings;
using spektralab::ofx::RenderStats;

constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 40;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<float> make_input(float alteration = 0.0f, uint32_t width = kWidth,
                              uint32_t height = kHeight) {
    std::vector<float> input(size_t(width) * height * 4);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const float u = float(x) / float(width - 1);
            const float v = float(y) / float(height - 1);
            float* p = input.data() + (size_t(y) * width + x) * 4;
            p[0] = 0.04f + 0.85f * u * (1.0f - 0.55f * v) + alteration;
            p[1] = 0.04f + 0.70f * u * (0.35f + 0.65f * v);
            p[2] = 0.04f + 0.80f * u * (0.20f + 0.80f * v);
            if (x >= width * 45 / 64 && x < width * 57 / 64 &&
                y >= height * 5 / 40 && y < height * 17 / 40) {
                p[0] = p[1] = p[2] = 1.0f + alteration;
            }
            p[3] = 1.0f;
        }
    }
    return input;
}

uint64_t frame_hash(const float* input, uint32_t width, uint32_t height) {
    uint64_t hash = 14695981039346656037ULL;
    for (uint32_t y = 0; y < height; ++y) {
        hash = (hash ^ spektralab::ofx::input_row_hash(
                           input + size_t(y) * width * 4, size_t(width) * 4)) *
               1099511628211ULL;
    }
    return (hash ^ height) * 1099511628211ULL;
}

void require_view_matches(const spektralab::ofx::RenderView& view,
                          const std::vector<uint16_t>& expected,
                          uint32_t width, uint32_t height, const std::string& where) {
    require(view.rgba16 && view.width == width && view.height == height &&
                view.row_stride_px >= width,
            where + ": invalid direct view layout");
    for (uint32_t y = 0; y < height; ++y) {
        const uint16_t* actual_row = view.rgba16 + size_t(y) * view.row_stride_px * 4;
        const uint16_t* expected_row = expected.data() + size_t(y) * width * 4;
        require(std::equal(actual_row, actual_row + size_t(width) * 4, expected_row),
                where + ": direct view differs from contiguous output");
    }
}

void require_print_reprint(const RenderStats& stats, const std::string& where) {
    require(!stats.result_cache_hit, where + ": completed-frame cache masked the engine call");
    require(!stats.opened_new_session, where + ": unexpectedly reopened the session");
    require(stats.invalidated == "print" || stats.invalidated == "none",
            where + ": invalidation was " + stats.invalidated);
    require(stats.reprint && stats.negative_was_cached, where + ": negative cache was not reused");
}

void require_result_cache(const RenderStats& stats, const std::string& where) {
    require(stats.result_cache_hit && !stats.opened_new_session && !stats.reprint,
            where + ": exact repeated request did not use the completed-frame cache");
    require(stats.invalidated == "none" && stats.elapsed_ms == 0.0,
            where + ": cache hit unexpectedly called the engine");
}

void write_ppm(const std::string& path, const std::vector<uint16_t>& output) {
    std::ofstream ppm(path, std::ios::binary);
    ppm << "P6\n" << kWidth << " " << kHeight << "\n255\n";
    for (size_t i = 0; i < output.size(); i += 4) {
        for (int c = 0; c < 3; ++c) {
            const char value = static_cast<char>(output[i + c] >> 8);
            ppm.write(&value, 1);
        }
    }
    require(bool(ppm), "cannot write " + path);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        std::cerr << "usage: spektralab_ofx_probe <engine-resources-dir> [output.ppm]\n";
        return 2;
    }
    const std::string resources = argv[1];
    const std::string output_path = argc == 3 ? argv[2] : "w2_probe.ppm";

    try {
        const std::vector<float> input = make_input();
        Renderer renderer;
        RenderSettings settings;
        RenderStats stats;
        int checks = 0;

        std::string baseline_open;
        const std::vector<uint16_t> baseline = renderer.render(
            input.data(), kWidth, kHeight, 0.0, resources, settings, &stats, &baseline_open);
        require(stats.opened_new_session && !stats.negative_was_cached && stats.tier == "full",
                "baseline: first render did not open a fresh full-tier negative");
        require(!baseline.empty(), "baseline: empty output");
        require(baseline_open.find("ITU-R BT.2020") != std::string::npos,
                "baseline: Rec.2020 was not sent to the engine");
        ++checks;
        const double baseline_ms = stats.elapsed_ms;

        // Playback/animated controls can change both the frame and settings in
        // one callback. Frame replacement must not skip the parameter delta.
        Renderer changing_renderer;
        RenderSettings changing_settings;
        changing_renderer.render(input.data(), kWidth, kHeight, 0.0, resources,
                                  changing_settings, &stats);
        changing_settings.exposure_compensation_ev = 1.0;
        changing_settings.print_exposure = 0.7;
        changing_settings.halation_active = false;
        changing_settings.working_color_space = "sRGB";
        changing_settings.film_stock = spektralab::ofx::kFilmStockOptions[0].value;
        const auto changed_input = make_input(0.1f);
        const auto changed_frame = changing_renderer.render(changed_input.data(), kWidth, kHeight,
            1.0, resources, changing_settings, &stats);
        require(stats.replaced_frame && !stats.opened_new_session,
                "frame + parameters: replacement reopened the session");
        Renderer fresh_changed;
        const auto fresh_frame = fresh_changed.render(changed_input.data(), kWidth, kHeight,
            1.0, resources, changing_settings, &stats);
        require(changed_frame == fresh_frame, "frame + parameters: replacement ignored new settings");
        ++checks;

        settings.print_exposure = 0.5;
        const std::vector<uint16_t> print_half = renderer.render(
            input.data(), kWidth, kHeight, 0.0, resources, settings, &stats);
        require_print_reprint(stats, "print exposure 0.5");
        require(print_half != baseline, "print exposure 0.5 did not change pixels");
        ++checks;
        const double print_ms = stats.elapsed_ms;

        settings.print_exposure = 2.0;
        const std::vector<uint16_t> print_two = renderer.render(
            input.data(), kWidth, kHeight, 0.0, resources, settings, &stats);
        require_print_reprint(stats, "print exposure 2.0");
        require(print_two != print_half, "consecutive print adjustment did not change pixels");
        ++checks;

        const std::vector<uint16_t> repeated = renderer.render(
            input.data(), kWidth, kHeight, 0.0, resources, settings, &stats);
        require_result_cache(stats, "unchanged render");
        require(repeated == print_two, "unchanged cached render is not byte-identical");
        ++checks;

        Renderer fresh;
        RenderStats fresh_stats;
        const std::vector<uint16_t> fresh_full = fresh.render(
            input.data(), kWidth, kHeight, 0.0, resources, settings, &fresh_stats);
        require(fresh_stats.opened_new_session && !fresh_stats.negative_was_cached,
                "fresh comparison: did not take the full-render path");
        require(fresh_full == print_two, "cached reprint differs from fresh full render");
        ++checks;

        settings.halation_active = false;
        const std::vector<uint16_t> no_halation = renderer.render(
            input.data(), kWidth, kHeight, 0.0, resources, settings, &stats);
        require(!stats.opened_new_session && stats.invalidated == "shoot" &&
                    !stats.negative_was_cached,
                "halation: did not invalidate the negative in the existing session");
        require(no_halation != print_two, "halation switch did not change pixels");
        ++checks;

        settings.exposure_compensation_ev = 0.7;
        const std::vector<uint16_t> camera_ev = renderer.render(
            input.data(), kWidth, kHeight, 0.0, resources, settings, &stats);
        require(!stats.opened_new_session && stats.invalidated == "shoot" &&
                    !stats.negative_was_cached,
                "camera EV: did not invalidate the negative");
        require(camera_ev != no_halation, "camera EV did not change pixels");
        ++checks;

        Renderer manual_control;
        require(manual_control.render(input.data(), kWidth, kHeight, 0.0, resources, settings, &stats)
                == camera_ev, "manual EV differs on a fresh session");
        ++checks;

        settings.film_stock = "kodak_gold_200";
        const std::vector<uint16_t> gold = renderer.render(
            input.data(), kWidth, kHeight, 0.0, resources, settings, &stats);
        require(stats.invalidated == "shoot" && !stats.negative_was_cached,
                "film stock: did not invalidate the negative");
        require(gold != camera_ev, "film stock did not change pixels");
        ++checks;

        settings.print_stock = "kodak_2383";
        const std::vector<uint16_t> paper_2383 = renderer.render(
            input.data(), kWidth, kHeight, 0.0, resources, settings, &stats);
        require_print_reprint(stats, "print stock");
        require(paper_2383 != gold, "print stock did not change pixels");
        ++checks;

        const std::vector<float> altered = make_input(0.075f);
        const std::vector<uint16_t> altered_output = renderer.render(
            altered.data(), kWidth, kHeight, 0.0, resources, settings, &stats);
        require(!stats.opened_new_session && stats.replaced_frame && !stats.negative_was_cached,
                "input hash: same-time upstream edit reused the stale negative or reopened the session");
        require(altered_output != paper_2383, "input hash: altered input did not change pixels");
        ++checks;

        const std::vector<uint16_t> next_time = renderer.render(
            altered.data(), kWidth, kHeight, 1.0, resources, settings, &stats);
        require(!stats.opened_new_session && stats.replaced_frame && !stats.negative_was_cached,
                "time key: a new time did not replace the frame in the existing session");
        require(next_time == altered_output, "time-only replacement changed deterministic pixels");
        ++checks;

        // A 1920x1080 canvas runs its interactive negative at 960 px, upscales
        // to the original canvas, and keeps live/full tier caches apart.
        constexpr uint32_t large_width = 1920;
        constexpr uint32_t large_height = 1080;
        const std::vector<float> large = make_input(0.0f, large_width, large_height);
        Renderer quality_renderer;
        RenderSettings quality_settings;
        const std::vector<uint16_t> live = quality_renderer.render(
            large.data(), large_width, large_height, 2.0, resources, quality_settings, &stats,
            nullptr, RenderQuality::Preview);
        require(stats.opened_new_session && stats.tier == "live" &&
                    stats.engine_width == 960 && stats.engine_height < large_height,
                "live preview: engine did not render the configured reduced tier");
        require(live.size() == size_t(large_width) * large_height * 4,
                "live preview: result was not resampled to the OFX canvas");
        ++checks;
        const double live_ms = stats.elapsed_ms;

        const std::vector<uint16_t> live_repeat = quality_renderer.render(
            large.data(), large_width, large_height, 2.0, resources, quality_settings, &stats,
            nullptr, RenderQuality::Preview);
        require_result_cache(stats, "unchanged live preview");
        require(live_repeat == live, "unchanged live preview is not byte-identical");
        quality_settings.print_exposure = 0.8;
        const std::vector<uint16_t> live_print = quality_renderer.render(
            large.data(), large_width, large_height, 2.0, resources, quality_settings, &stats,
            nullptr, RenderQuality::Preview);
        require_print_reprint(stats, "live print adjustment");
        require(live_print != live, "live print adjustment did not change pixels");
        ++checks;

        const std::vector<uint16_t> large_full = quality_renderer.render(
            large.data(), large_width, large_height, 2.0, resources, quality_settings, &stats,
            nullptr, RenderQuality::Full);
        require(!stats.opened_new_session && stats.tier == "full" &&
                    stats.engine_width == large_width && stats.engine_height == large_height &&
                    !stats.negative_was_cached,
                "full switch: reused the live negative or returned the wrong resolution");
        require(large_full.size() == live.size(), "full switch: wrong OFX output size");
        ++checks;
        const double large_full_ms = stats.elapsed_ms;

        const std::vector<uint16_t> large_full_repeat = quality_renderer.render(
            large.data(), large_width, large_height, 2.0, resources, quality_settings, &stats,
            nullptr, RenderQuality::Full);
        require_result_cache(stats, "unchanged full render");
        require(large_full_repeat == large_full, "unchanged full render is not byte-identical");
        const RenderStats result_cache_stats = stats;
        quality_settings.print_exposure = 1.0;
        const std::vector<uint16_t> live_again = quality_renderer.render(
            large.data(), large_width, large_height, 2.0, resources, quality_settings, &stats,
            nullptr, RenderQuality::Preview);
        require_print_reprint(stats, "return to live preview");
        require(live_again == live, "live/full tier caches contaminated each other");
        ++checks;

        // A fairer diagnostic: both arms have warmed the engine. The first
        // reuses its session through frame replacement; the second is a fresh
        // full-session control for the same input and time. No speed assertion.
        quality_renderer.render(large.data(), large_width, large_height, 3.0, resources,
                                quality_settings, &stats, nullptr, RenderQuality::Preview);
        require(!stats.opened_new_session && stats.replaced_frame && stats.tier == "live",
                "warm live diagnostic: did not replace the frame in the existing session");
        const RenderStats warm_live_stats = stats;
        const auto native_live = quality_renderer.render_view(
            large.data(), large_width, large_height, 3.0, resources,
            quality_settings, &stats, nullptr, RenderQuality::Preview);
        require(native_live.width == 960 && native_live.height == 540 &&
                    stats.result_cache_hit && stats.result_copy_ms == 0.0,
                "native live: adapter still materialises a host-sized preview");
        ++checks;
        Renderer warm_full_renderer;
        warm_full_renderer.render(large.data(), large_width, large_height, 3.0, resources,
                                  quality_settings, &stats, nullptr, RenderQuality::Full);
        require(stats.opened_new_session && stats.tier == "full",
                "warm full diagnostic: did not open a new full session");
        const RenderStats warm_full_stats = stats;
        ++checks;

        // Every option exposed by the OFX panel must be accepted by the engine,
        // not just the two stocks used for the pixel-difference checks above.
        Renderer catalogue_renderer;
        RenderSettings catalogue;
        for (size_t i = 0; i < spektralab::ofx::kFilmStockOptionCount; ++i) {
            catalogue.film_stock = spektralab::ofx::kFilmStockOptions[i].value;
            catalogue.print_stock = "kodak_portra_endura";
            const auto out = catalogue_renderer.render(
                input.data(), kWidth, kHeight, 7.0, resources, catalogue, &stats);
            require(out.size() == baseline.size(),
                    std::string("film catalogue render failed for ") + catalogue.film_stock);
            spk::Profile profile;
            std::string error;
            require(spk::load_profile(resources, catalogue.film_stock, profile, error),
                    "cannot read film metadata for " + catalogue.film_stock);
            require(profile.info.target_print == spektralab::ofx::print_stock_for_choice(
                        int(i), int(spektralab::ofx::kPrintStockOptionCount)).value,
                    "matching print option differs from target_print for " + catalogue.film_stock);
        }
        ++checks;
        catalogue.film_stock = "kodak_portra_400";
        for (size_t i = 0; i < spektralab::ofx::kPrintStockOptionCount; ++i) {
            catalogue.print_stock = spektralab::ofx::kPrintStockOptions[i].value;
            require(catalogue.print_stock == spektralab::ofx::print_stock_for_choice(1, int(i)).value,
                    "explicit print option became dependent on film");
            const auto out = catalogue_renderer.render(
                input.data(), kWidth, kHeight, 7.0, resources, catalogue, &stats);
            require(out.size() == baseline.size(),
                    std::string("print catalogue render failed for ") + catalogue.print_stock);
            if (i > 0) require_print_reprint(stats, "print catalogue");
        }
        ++checks;

        Renderer matching_renderer;
        RenderSettings matching;
        matching.film_stock = "fujifilm_pro_400h";
        const auto endura = matching_renderer.render(input.data(), kWidth, kHeight, 8.0,
                                                     resources, matching, &stats);
        const int match_film_print = int(spektralab::ofx::kPrintStockOptionCount);
        matching.print_stock = spektralab::ofx::print_stock_for_choice(1, match_film_print).value;
        const auto fuji = matching_renderer.render(input.data(), kWidth, kHeight, 8.0,
                                                   resources, matching, &stats);
        require_print_reprint(stats, "match film print");
        require(fuji != endura, "matching print did not replace the old Endura look");
        Renderer explicit_renderer;
        auto explicit_pair = matching;
        explicit_pair.print_stock = "fujifilm_crystal_archive_typeii";
        require(explicit_renderer.render(input.data(), kWidth, kHeight, 8.0,
                                         resources, explicit_pair, nullptr) == fuji,
                "matching 400H print differs from a fresh explicit Crystal Archive print");
        matching.film_stock = "kodak_vision3_500t";
        matching.print_stock = spektralab::ofx::print_stock_for_choice(15, match_film_print).value;
        const auto film_change = matching_renderer.render(input.data(), kWidth, kHeight, 8.0,
                                                          resources, matching, &stats);
        require(stats.invalidated == "shoot" && !stats.negative_was_cached,
                "matching print reused the previous film's negative");
        explicit_pair.film_stock = "kodak_vision3_500t";
        explicit_pair.print_stock = "kodak_2383";
        Renderer explicit_vision;
        require(explicit_vision.render(input.data(), kWidth, kHeight, 8.0,
                                       resources, explicit_pair, nullptr) == film_change,
                "matching option did not follow the film to the fresh 2383 look");
        ++checks;

        Renderer color_renderer;
        RenderSettings color_settings;
        const std::vector<uint16_t> rec2020 = color_renderer.render(
            input.data(), kWidth, kHeight, 9.0, resources, color_settings, &stats);
        require(rec2020 == baseline, "Rec.2020 fresh render is not deterministic");
        color_settings.working_color_space = "sRGB";
        const std::vector<uint16_t> legacy = color_renderer.render(
            input.data(), kWidth, kHeight, 9.0, resources, color_settings, &stats);
        require(!stats.result_cache_hit && !stats.opened_new_session &&
                    stats.invalidated == "shoot" && !stats.negative_was_cached,
                "working space: switching to sRGB did not invalidate the negative");
        require(legacy != rec2020, "working space: Rec.2020 and sRGB outputs are identical");
        ++checks;

        color_settings.scan = ScanMode::DesktopSRGB;
        require(color_renderer.render(input.data(), kWidth, kHeight, 9.0, resources,
                                      color_settings, &stats) == legacy,
                "sRGB scan should be a no-op when working in linear Rec.709");
        require_print_reprint(stats, "sRGB scan in linear Rec.709");
        color_settings.working_color_space = "ITU-R BT.2020";
        const auto desktop_look = color_renderer.render(input.data(), kWidth, kHeight, 9.0, resources,
                                                        color_settings, &stats);
        require(desktop_look != rec2020, "sRGB scan did not affect the wide-gamut render");
        color_settings.scan = ScanMode::FollowWorking;
        require(color_renderer.render(input.data(), kWidth, kHeight, 9.0, resources,
                                      color_settings, &stats) == rec2020,
                "switching back to follow working space did not restore the original output");
        require_print_reprint(stats, "return to working gamut");
        color_settings.scan = ScanMode::DesktopSRGB;
        const auto desktop_next = color_renderer.render(input.data(), kWidth, kHeight, 10.0, resources,
                                                        color_settings, &stats);
        require(stats.replaced_frame && desktop_next == desktop_look,
                "frame replacement lost the scan gamut edit");
        color_renderer.render(input.data(), kWidth, kHeight, 10.0, resources, color_settings, &stats);
        require_result_cache(stats, "sRGB scan repeated frame");
        ++checks;

        Renderer direct_renderer;
        RenderSettings direct_settings;
        const spektralab::ofx::RenderView direct = direct_renderer.render_view(
            input.data(), kWidth, kHeight, 0.0, resources, direct_settings, &stats);
        require(!stats.result_cache_hit && stats.result_copy_ms == 0.0,
                "direct full: unexpected copy or cache hit on a new render");
        require_view_matches(direct, baseline, kWidth, kHeight, "direct full new render");
        ++checks;
        const spektralab::ofx::RenderView direct_cached = direct_renderer.render_view(
            input.data(), kWidth, kHeight, 0.0, resources, direct_settings, &stats);
        require(stats.result_cache_hit && stats.result_copy_ms == 0.0,
                "direct full: exact repeat was not a zero-copy cache hit");
        require_view_matches(direct_cached, baseline, kWidth, kHeight, "direct full cache hit");
        ++checks;

        Renderer keyed_renderer;
        RenderSettings keyed_settings;
        uint64_t keyed_hash = frame_hash(input.data(), kWidth, kHeight);
        const spektralab::ofx::RenderView keyed_a = keyed_renderer.render_view(
            input.data(), kWidth, kHeight, 11.0, resources, keyed_settings, &stats, nullptr,
            RenderQuality::Full, &keyed_hash);
        require(stats.opened_new_session && stats.hash_ms == 0.0,
                "precomputed hash: first frame took the wrong path");
        require_view_matches(keyed_a, baseline, kWidth, kHeight, "precomputed hash A");
        const spektralab::ofx::RenderView keyed_hit = keyed_renderer.render_view(
            input.data(), kWidth, kHeight, 11.0, resources, keyed_settings, &stats, nullptr,
            RenderQuality::Full, &keyed_hash);
        require_result_cache(stats, "precomputed hash same-time hit");
        require(stats.hash_ms == 0.0, "precomputed hash: bridge rescanned the input");
        require_view_matches(keyed_hit, baseline, kWidth, kHeight, "precomputed hash cache hit");
        ++checks;

        std::vector<float> keyed_altered = input;
        keyed_altered[0] += 0.125f;
        keyed_hash = frame_hash(keyed_altered.data(), kWidth, kHeight);
        const spektralab::ofx::RenderView keyed_b = keyed_renderer.render_view(
            keyed_altered.data(), kWidth, kHeight, 11.0, resources, keyed_settings, &stats,
            nullptr, RenderQuality::Full, &keyed_hash);
        require(stats.replaced_frame && !stats.result_cache_hit && stats.hash_ms == 0.0,
                "precomputed hash: one-pixel edit did not invalidate the frame");
        ++checks;
        keyed_hash = frame_hash(input.data(), kWidth, kHeight);
        const spektralab::ofx::RenderView keyed_a_again = keyed_renderer.render_view(
            input.data(), kWidth, kHeight, 11.0, resources, keyed_settings, &stats, nullptr,
            RenderQuality::Full, &keyed_hash);
        require(stats.replaced_frame && !stats.result_cache_hit,
                "precomputed hash A/B/A: reused the intermediate frame");
        require_view_matches(keyed_a_again, baseline, kWidth, kHeight, "precomputed hash A/B/A");
        ++checks;

        std::vector<float> bottom_up(input.size());
        for (uint32_t y = 0; y < kHeight; ++y) {
            std::copy(input.begin() + size_t(kHeight - 1 - y) * kWidth * 4,
                      input.begin() + size_t(kHeight - y) * kWidth * 4,
                      bottom_up.begin() + size_t(y) * kWidth * 4);
        }
        Renderer bottom_renderer;
        RenderSettings bottom_settings;
        const spektralab::ofx::RenderView bottom_view = bottom_renderer.render_view(
            bottom_up.data(), kWidth, kHeight, 0.0, resources, bottom_settings, &stats, nullptr,
            RenderQuality::Full, nullptr, true);
        require(stats.opened_new_session && stats.input_hash == frame_hash(
                    input.data(), kWidth, kHeight),
                "bottom-up bridge: content key depends on storage orientation");
        require_view_matches(bottom_view, baseline, kWidth, kHeight, "bottom-up bridge");
        ++checks;

        double w1_ms = 0.0;
        const std::vector<uint16_t> w1 = spektralab::ofx::render_w1(
            input.data(), kWidth, kHeight, resources, &w1_ms, nullptr);
        require(w1 == legacy, "explicit sRGB compatibility path changed the W1 default render");
        ++checks;

        // An upstream linear gain must survive the OFX. Hold the centre patch
        // constant while changing the surround to catch hidden frame metering.
        RenderSettings grading;
        grading.halation_active = false;
        grading.scan = ScanMode::Grading;
        Renderer grade_renderer;
        const auto grade = [&](Renderer& active, const std::vector<float>& source, double time) {
            auto view = active.render_view(source.data(), kWidth, kHeight, time, resources, grading, &stats);
            require(view.rgb32 && !view.rgba16 && view.width == kWidth && view.height == kHeight,
                    "grading or DWG was quantised");
            std::vector<float> rgb(view.rgb32, view.rgb32 + 3 * kWidth * kHeight);
            for (auto x : rgb) require(std::isfinite(x), "non-finite grading output");
            return rgb;
        };
        const size_t mid = (kHeight / 2) * kWidth + kWidth / 2;
        auto surround = [&](float background, float grey) {
            std::vector<float> pixels(4 * kWidth * kHeight, background);
            for (size_t i = 0; i < kWidth * kHeight; ++i) {
                if (i % kWidth >= 20 && i % kWidth < 44 && i / kWidth >= 8 && i / kWidth < 32)
                    for (int c = 0; c < 3; ++c) pixels[4*i + c] = grey;
                pixels[4*i + 3] = 1;
            }
            return pixels;
        };
        const auto dark = grade(grade_renderer, surround(0.01f, 0.18f), 0);
        const auto bright = grade(grade_renderer, surround(0.95f, 0.18f), 1);
        const auto plus = grade(grade_renderer, surround(0.95f, 0.36f), 2);
        const auto minus = grade(grade_renderer, surround(0.95f, 0.09f), 3);
        for (int c = 0; c < 3; ++c) {
            const auto k = 3*mid + c;
            require(std::abs(dark[k] - bright[k]) < 1e-6, "unchanged patch followed the background");
            require(plus[k] > dark[k] && dark[k] > minus[k], "film did not respond to upstream EV");
        }
        ++checks;

        const auto uncompressed = grade(grade_renderer, input, 4);
        grading.float_output = true;
        grading.scan = ScanMode::FollowWorking;
        const auto mapped = grade(grade_renderer, input, 4);
        require_print_reprint(stats, "enable CAM16");
        require(mapped != uncompressed, "print mapping did not change pixels");
        grading.scan = ScanMode::Grading;
        require(grade(grade_renderer, input, 4) == uncompressed, "CAM16 toggle changed grading result");
        require_print_reprint(stats, "disable CAM16");
        grading.float_output = false;
        grading.working_color_space = spektralab::ofx::kDwg;
        for (auto scan : {ScanMode::Grading, ScanMode::DesktopSRGB, ScanMode::FollowWorking}) {
            grading.scan = scan;
            const auto switched = grade(grade_renderer, input, 4);
            if (scan == ScanMode::Grading)
                require(!stats.negative_was_cached && stats.invalidated == "shoot", "DWG needs a new negative");
            else require_print_reprint(stats, "DWG scan toggle");
            Renderer fresh;
            require(grade(fresh, input, 4) == switched, "DWG scan delta differs from new session");
            ++checks;
        }
        grading.working_color_space = "ITU-R BT.2020";
        grading.scan = ScanMode::Grading;
        require(grade(grade_renderer, input, 4) == uncompressed, "Intermediate leaked into linear scan");
        ++checks;

        Renderer filters;
        RenderSettings filter_settings;
        filters.render(input.data(), kWidth, kHeight, 0, resources, filter_settings, &stats);
        for (int axis = 0; axis < 2; ++axis) for (double value : {-0.6, 0.6}) {
            if (axis == 0) filter_settings.y_filter_shift = value;
            else filter_settings.m_filter_shift = value;
            const auto filtered = filters.render(input.data(), kWidth, kHeight, 0,
                resources, filter_settings, &stats);
            require_print_reprint(stats, "print filtration");
            Renderer fresh;
            require(filtered == fresh.render(input.data(), kWidth, kHeight, 0,
                resources, filter_settings, &stats), "filter reprint differs from fresh");
            require(filtered != baseline, "filter control has no visible numerical effect");
            ++checks;
        }
        // Isolate the model's two halation components and boost on a bright edge.
        for (int control = 0; control < 3; ++control) {
            Renderer halo;
            RenderSettings hs;
            const auto original_halo = halo.render(large.data(), large_width, large_height, 0, resources, hs, &stats);
            if (control == 0) hs.halation_amount = 3;
            if (control == 1) hs.halation_boost_ev = 1;
            if (control == 2) hs.halation_scatter_amount = 0;
            const auto modified = halo.render(large.data(), large_width, large_height, 0,
                resources, hs, &stats);
            require(!stats.result_cache_hit && !stats.negative_was_cached && stats.invalidated == "shoot",
                "halation control failed to invalidate SHOOT");
            require(modified != original_halo, "halation control has no numerical effect");
            Renderer fresh;
            require(modified == fresh.render(large.data(), large_width, large_height, 0,
                resources, hs, &stats), "halation control differs from fresh");
            ++checks;
        }
        {
            Renderer bypass;
            RenderSettings off;
            off.halation_boost_ev = 2;
            bypass.render(input.data(), kWidth, kHeight, 0, resources, off, &stats);
            off.halation_active = false;
            const auto disabled = bypass.render(input.data(), kWidth, kHeight, 0, resources, off, &stats);
            off.halation_boost_ev = 0;
            Renderer fresh_off;
            require(disabled == fresh_off.render(input.data(), kWidth, kHeight, 0, resources, off, &stats),
                "OFX Halation switch did not bypass highlight boost");
            ++checks;
        }
        RenderSettings invalid;
        invalid.y_filter_shift = std::numeric_limits<double>::quiet_NaN();
        bool rejected = false;
        try { Renderer r; r.render(input.data(), kWidth, kHeight, 0, resources, invalid, &stats); }
        catch (const std::exception&) { rejected = true; }
        require(rejected, "invalid filter value was accepted");
        ++checks;

        uint16_t lo = 65535, hi = 0;
        uint64_t sum = 0;
        for (size_t i = 0; i < baseline.size(); i += 4) {
            for (int c = 0; c < 3; ++c) {
                lo = std::min(lo, baseline[i + c]);
                hi = std::max(hi, baseline[i + c]);
                sum += baseline[i + c];
            }
        }
        const double mean = double(sum) / (kWidth * kHeight * 3);
        require(hi > lo && mean > 100.0, "baseline output failed the non-black sanity check");
        write_ppm(output_path, baseline);

        std::cout << "W2.2 probe OK: " << checks << " groups, "
                  << spektralab::ofx::kFilmStockOptionCount << " films, "
                  << spektralab::ofx::kPrintStockOptionCount << " papers\n"
                  << "64x40 engine timings (diagnostic only): full " << std::fixed
                  << std::setprecision(2) << baseline_ms << " ms, cached print " << print_ms
                  << " ms\n"
                  << "1920x1080 first-use: live " << live_ms << " ms, subsequent full "
                  << large_full_ms << " ms (not a like-for-like comparison)\n"
                  << "1920x1080 warm live 960x540: engine " << warm_live_stats.elapsed_ms
                  << " ms, open " << warm_live_stats.open_ms << " ms, ABI/render "
                  << warm_live_stats.engine_wall_ms << " ms, hash " << warm_live_stats.hash_ms
                  << " ms, upscale " << warm_live_stats.result_copy_ms << " ms, bridge total "
                  << warm_live_stats.total_ms << " ms\n"
                  << "1920x1080 warm full: engine " << warm_full_stats.elapsed_ms
                  << " ms, open " << warm_full_stats.open_ms << " ms, ABI/render "
                  << warm_full_stats.engine_wall_ms << " ms, hash " << warm_full_stats.hash_ms
                  << " ms, copy " << warm_full_stats.result_copy_ms << " ms, bridge total "
                  << warm_full_stats.total_ms << " ms\n"
                  << "1920x1080 exact-result cache: total " << result_cache_stats.total_ms
                  << " ms (hash " << result_cache_stats.hash_ms << " ms, copy "
                  << result_cache_stats.result_copy_ms << " ms)\n"
                  << "baseline Rec.2020 RGB16 min=" << lo << " max=" << hi << " mean="
                  << std::setprecision(1) << mean << "\n"
                  << "wrote " << output_path << "\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "W2.2 probe FAILED: " << e.what() << "\n";
        return 1;
    }
}
