#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace spektralab { namespace ofx {

// Hash one contiguous RGBA32F row while it is already hot from the OFX flip.
// The caller combines row hashes in top-down order; this is a process-local
// content key, not a persistent hash format.
uint64_t input_row_hash(const float* rgba, size_t elements);

// Hash logical top-down OFX rows. When `flipped_top_down` is non-null, copy
// each row there first and hash the hot destination. Large frames use at most
// eight bounded tasks; row hashes are always combined in the original order.
// `row_hash_scratch` is caller-owned retained storage, one entry per row.
// With pack_rgb the destination is tightly packed RGB. The hash still uses
// the original RGBA rows.
uint64_t hash_ofx_rows(const float* const* rows_top_down,
                       uint32_t width, uint32_t height,
                       float* flipped_top_down,
                       std::vector<uint64_t>& row_hash_scratch,
                       bool pack_rgb = false);

// Convert a rendered RGBA16 view into logical top-down OFX RGBA32F rows,
// preserving alpha from the corresponding original input rows. Row pointers
// are resolved by the caller on the host callback thread. Large frames use at
// most eight bounded tasks; each output element keeps the original arithmetic.
void convert_ofx_output_rows(float* const* output_rows_top_down,
                             const uint16_t* rendered_rgba16,
                             size_t rendered_row_stride_px,
                             const float* const* original_rows_top_down,
                             uint32_t width, uint32_t height);

struct StockOption {
    const char* value;
    const char* label;
    const char* target_print = nullptr;
};

// The negative profiles with an explicit target_print, and the eight papers in
// the engine's print_luts.json.
extern const StockOption kFilmStockOptions[];
extern const size_t kFilmStockOptionCount;
extern const StockOption kPrintStockOptions[];
extern const size_t kPrintStockOptionCount;

// The appended choice at kPrintStockOptionCount follows the selected film.
// Explicit print choices keep their existing indices and IDs.
const StockOption& print_stock_for_choice(int film_index, int print_index);

// Kept as the W1 wire fixture. W2 adds only the five controls whose defaults
// reproduce this render; grain and glare stay disabled.
extern const char* const kW1ParamsJson;

struct RenderSettings {
    std::string film_stock = "kodak_portra_400";
    std::string print_stock = "kodak_portra_endura";
    // Linear working space at both ends of the engine. Rec.2020 avoids the
    // narrower sRGB output gamut clipping saturated print colours.
    std::string working_color_space = "ITU-R BT.2020";
    bool desktop_srgb_scan = false;
    double exposure_compensation_ev = 0.0;
    double print_exposure = 1.0;
    bool auto_exposure = true;
    bool halation_active = true;
    bool exposure_locked = false;
    double locked_exposure_ev = 0.0;
    double y_filter_shift = 0.0;
    double m_filter_shift = 0.0;
    double halation_amount = 1.0;
    double halation_boost_ev = 0.0;
    double halation_scatter_amount = 1.0;
    bool float_output = false; // opt-in; old projects retain RGBA16 output
};

// Measures only this explicit reference frame. Does not retain pixels or
// modify a Renderer. Store the returned EV in persistent OFX parameters.
double measure_exposure(const float* rgba_top, uint32_t width, uint32_t height,
                        const std::string& resources_dir, const RenderSettings& settings);

enum class RenderQuality {
    Full,
    Preview,
};

struct RenderStats {
    double elapsed_ms = 0.0;       // engine-reported GPU/render time
    double hash_ms = 0.0;
    double engine_lock_wait_ms = 0.0;
    double open_ms = 0.0;
    double engine_wall_ms = 0.0;  // synchronous C ABI call, including readback
    double result_copy_ms = 0.0;  // RGBA16 copy or preview resample
    double total_ms = 0.0;        // bridge wall time, excluding OFX float conversion
    bool opened_new_session = false;
    bool replaced_frame = false;
    bool reprint = false;
    bool negative_was_cached = false;
    bool result_cache_hit = false;
    std::string invalidated;
    std::string tier;
    uint32_t engine_width = 0;
    uint32_t engine_height = 0;
    uint64_t input_hash = 0;
    std::string progress_json;  // populated only with SPEKTRAFILM_NODE_TIMINGS=1
    std::string memory_json;    // sampled only when OFX memory logging is enabled
};

// A borrowed native-tier frame backed by an independently owned spk_result.
// Preview dimensions may be smaller than the host canvas.
struct RenderView {
    const uint16_t* rgba16 = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t row_stride_px = 0;
    const float* rgb32 = nullptr; // tightly packed RGB float32 when selected
};

// Resize a native preview directly into host float rows. Preserves legacy
// bilinear RGB16 rounding and original alpha without a host-sized RGB16 copy.
void convert_ofx_output_view(float* const* output_rows_top_down,
                             const RenderView& rendered,
                             const float* const* original_rows_top_down,
                             uint32_t width, uint32_t height);

// One renderer belongs to one OFX effect instance. Its session is retained so
// print-only edits reuse the negative. The process-wide engine and its Vulkan
// dispatch remain serialized inside the bridge.
class Renderer {
public:
    Renderer();
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    std::vector<uint16_t> render(const float* rgba_top,
                                 uint32_t width,
                                 uint32_t height,
                                 double time,
                                 const std::string& resources_dir,
                                 const RenderSettings& settings,
                                 RenderStats* stats,
                                 std::string* open_json = nullptr,
                                 RenderQuality quality = RenderQuality::Full);

    // Zero-copy adapter for the OFX effect. The view stays valid until the next
    // render on this Renderer; consume it before making another call.
    RenderView render_view(const float* pixels,
                           uint32_t width,
                           uint32_t height,
                           double time,
                           const std::string& resources_dir,
                           const RenderSettings& settings,
                           RenderStats* stats,
                           std::string* open_json = nullptr,
                           RenderQuality quality = RenderQuality::Full,
                           const uint64_t* precomputed_hash = nullptr,
                           bool input_bottom_up = false,
                           uint32_t input_channels = 4);

    // Host-sized contiguous cache for existing probe clients. Native preview
    // views are resized here; the OFX adapter does not take this path.
    const std::vector<uint16_t>& render_cached(const float* rgba_top,
                                               uint32_t width,
                                               uint32_t height,
                                               double time,
                                               const std::string& resources_dir,
                                               const RenderSettings& settings,
                                               RenderStats* stats,
                                               std::string* open_json = nullptr,
                                               RenderQuality quality = RenderQuality::Full);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// W1 regression wrapper: a fresh session with the W2 defaults.
std::vector<uint16_t> render_w1(const float* rgba_top,
                                uint32_t width,
                                uint32_t height,
                                const std::string& resources_dir,
                                double* elapsed_ms,
                                std::string* open_json);

}}  // namespace spektralab::ofx
