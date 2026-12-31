// FilmWeave OFX W2: five stock/shoot/print controls and per-effect negative
// caching through the in-process Vulkan engine. Grain is deliberately absent.
#include "effect_frame_cache.hpp"
#include "ofx_timing.hpp"
#include "ui_language.hpp"
#ifdef SPK_OFX_CUDA
#include "cuda_adapter.hpp"
#endif

#include <ofxsImageEffect.h>
#include <ofxsParam.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

const char* const kWorkingColorSpaceParam = "working_color_space";
const char* const kScanGamutParam = "scan_gamut";
const char* const kFilmStockParam = "film_stock";
const char* const kPrintStockParam = "print_stock";
const char* const kResolvedPrintStockParam = "resolved_print_stock";
const char* const kExposureParam = "exposure_compensation_ev";
const char* const kPrintExposureParam = "print_exposure";
const char* const kHalationParam = "halation_active";

bool chinese_ui() {
    const auto* host = OFX::getImageEffectHostDescription();
    return host && spektralab::ofx::ui::resolve_chinese(host->hostName);
}

std::wstring module_resources() {
    if (const auto* override_dir = _wgetenv(L"SPEKTRALAB_OFX_RESOURCES")) {
        if (*override_dir) return override_dir;
    }
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&module_resources), &module)) {
        throw std::runtime_error("cannot locate the FilmWeave OFX module");
    }
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, &path[0], DWORD(path.size()));
    if (length == 0 || length >= path.size()) {
        throw std::runtime_error("cannot read the FilmWeave OFX module path");
    }
    path.resize(length);
    // .../SpektraLab.ofx.bundle/Contents/Win64/SpektraLab.ofx
    const size_t win64_separator = path.find_last_of(L"\\/");
    if (win64_separator == std::wstring::npos || win64_separator == 0) {
        throw std::runtime_error("unexpected FilmWeave OFX module path");
    }
    const size_t contents_separator = path.find_last_of(L"\\/", win64_separator - 1);
    if (contents_separator == std::wstring::npos) {
        throw std::runtime_error("cannot locate the OFX bundle Contents directory");
    }
    path.resize(contents_separator);
    path += L"\\Resources\\engine";
    return path;
}

std::string resource_path_utf8(const std::wstring& path) {
    // The engine opens UTF-8 paths. An ANSI conversion loses user names
    // and directory names outside the system code page.
    const int byte_count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(), int(path.size()),
                                               nullptr, 0, nullptr, nullptr);
    if (byte_count <= 0) {
        throw std::runtime_error("cannot convert the engine resource path");
    }
    std::string result(size_t(byte_count), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(), int(path.size()), &result[0],
                            byte_count, nullptr, nullptr) != byte_count) {
        throw std::runtime_error("cannot convert the engine resource path");
    }
    return result;
}

const std::string& resource_directory() {
    static const auto path = resource_path_utf8(module_resources());
    return path;
}

std::string stock_value(const spektralab::ofx::StockOption* options, size_t count, int index) {
    if (index < 0 || size_t(index) >= count) {
        throw std::runtime_error("FilmWeave stock choice is out of range");
    }
    return options[index].value;
}

class SpektraLabEffect final : public OFX::ImageEffect {
public:
    explicit SpektraLabEffect(OfxImageEffectHandle handle) : OFX::ImageEffect(handle) {
        source_ = fetchClip(kOfxImageEffectSimpleSourceClipName);
        output_ = fetchClip(kOfxImageEffectOutputClipName);
        working_color_space_ = fetchChoiceParam(kWorkingColorSpaceParam);
        scan_gamut_ = fetchChoiceParam(kScanGamutParam);
        output_precision_ = fetchChoiceParam("output_precision");
        film_stock_ = fetchChoiceParam(kFilmStockParam);
        print_stock_ = fetchChoiceParam(kPrintStockParam);
        resolved_print_stock_ = fetchStringParam(kResolvedPrintStockParam);
        exposure_ = fetchDoubleParam(kExposureParam);
        highlights_ = fetchDoubleParam("highlight_extension_ev");
        print_exposure_ = fetchDoubleParam(kPrintExposureParam);
        halation_ = fetchBooleanParam(kHalationParam);
        yellow_ = fetchDoubleParam("y_filter_shift");
        magenta_ = fetchDoubleParam("m_filter_shift");
        halo_area_ = fetchDoubleParam("halation_amount");
        halo_boost_ = fetchDoubleParam("halation_boost_ev");
        scatter_ = fetchDoubleParam("halation_scatter_amount");
        // Refresh every instance as Resolve may retain descriptor labels in
        // its OFX cache across a language change and restart.
        const bool zh = chinese_ui();
        size_t count = 0; const auto* text = spektralab::ofx::ui::texts(count);
        for (size_t i = 0; i < count; ++i) {
            const auto& row = text[i];
            auto* param = getParam(row.id);
            if (!param) continue;
            param->setLabels(zh ? row.zh : row.en, zh ? row.zh : row.en, zh ? row.zh : row.en);
            param->setHint(zh ? row.hint_zh : row.hint_en);
        }
        for (int i = 0; i < 2; ++i)
            output_precision_->setOption(i, spektralab::ofx::ui::precision_label(i, zh));
        for (int i = 0; i < 3; ++i) {
            working_color_space_->setOption(i, spektralab::ofx::ui::working_label(i, zh));
            scan_gamut_->setOption(i, spektralab::ofx::ui::scan_gamut_label(i, zh));
        }
        print_stock_->setOption(int(spektralab::ofx::kPrintStockOptionCount),
                                spektralab::ofx::ui::matching_print_label(zh));
        fetchStringParam("color_wiring_guide")->setValue(spektralab::ofx::ui::guide(zh));
        int film = 0, paper = 0;
        film_stock_->getValue(film);
        print_stock_->getValue(paper);
        refresh_print_label(film, paper);
    }

    void render(const OFX::RenderArguments& args) override {
        spektralab::ofx::diagnostics::CallbackTiming timing(args.time);
        // P0 host-concurrency probe: callbacks may overlap, but this effect's
        // renderer remains serial until the worker-pool regression gate passes.
        std::lock_guard<std::mutex> render_lock(render_mutex_);
        timing.effect_lock_acquired();
        const auto fetch_begin = spektralab::ofx::diagnostics::Clock::now();
        std::unique_ptr<OFX::Image> source(source_->fetchImage(args.time));
        std::unique_ptr<OFX::Image> output(output_->fetchImage(args.time));
        const double fetch_ms = spektralab::ofx::diagnostics::milliseconds(fetch_begin);
        if (!source || !output) {
            OFX::throwSuiteStatusException(kOfxStatErrMemory);
        }
        if (source->getPixelDepth() != OFX::eBitDepthFloat ||
            output->getPixelDepth() != OFX::eBitDepthFloat ||
            source->getPixelComponents() != OFX::ePixelComponentRGBA ||
            output->getPixelComponents() != OFX::ePixelComponentRGBA) {
            OFX::throwSuiteStatusException(kOfxStatErrUnsupported);
        }

        const OfxRectI sb = source->getBounds();
        const OfxRectI db = output->getBounds();
        const uint32_t width = uint32_t(sb.x2 - sb.x1);
        const uint32_t height = uint32_t(sb.y2 - sb.y1);
        if (sb.x2 <= sb.x1 || sb.y2 <= sb.y1 || db.x2 - db.x1 != int(width) ||
            db.y2 - db.y1 != int(height)) {
            OFX::throwSuiteStatusException(kOfxStatErrUnsupported);
        }

        const auto settings = read_settings(args.time);

        const auto quality = (args.interactiveRenderStatus || args.renderQualityDraft)
                                 ? spektralab::ofx::RenderQuality::Preview
                                 : spektralab::ofx::RenderQuality::Full;
        if (args.cudaEnabled) {
#ifdef SPK_OFX_CUDA
            const spk::ofx::DeviceFrame device{source->getPixelData(), output->getPixelData(),
                args.cudaStream, width, height, source->getRowBytes(), output->getRowBytes()};
            auto frame = frame_cache_.acquire();
            spektralab::ofx::RenderStats stats;
            std::string error;
            const auto& resources = resource_directory();
            frame->cuda.render(frame->renderer, device, args.time, resources, settings, quality, stats, error);
            if (!error.empty()) {
                if (const auto* log = spektralab::ofx::diagnostics::timing_log_path()) {
                    std::lock_guard<std::mutex> lock(spektralab::ofx::diagnostics::timing_log_mutex());
                    std::ofstream((std::wstring(log) + L".fallback.txt").c_str(), std::ios::app)
                        << args.time << " " << error << '\n';
                }
            }
            last_transport_ = stats.transport;
            timing.finish(width, height, quality, stats.staged_input_ms, stats.staged_output_ms,
                          stats, reinterpret_cast<uintptr_t>(this),
                          fetch_ms, args.interactiveRenderStatus, args.renderQualityDraft,
                          args.sequentialRenderStatus, args.renderScale.x, args.renderScale.y);
            return;
#else
            OFX::throwSuiteStatusException(kOfxStatErrUnsupported);
#endif
        }
        // OFX pixel coordinates start at the lower-left. Resolve row pointers
        // on the callback thread. CPU workers pack and hash disjoint rows,
        // preserving the host's original alpha for output.
        const auto input_begin = spektralab::ofx::diagnostics::Clock::now();
        const auto* bottom = static_cast<const float*>(source->getPixelAddress(sb.x1, sb.y1));
        if (!bottom) OFX::throwSuiteStatusException(kOfxStatFailed);
        const char* gpu_flip = std::getenv("SPEKTRALAB_OFX_GPU_FLIP");
        const char* pack_setting = std::getenv("SPEKTRALAB_OFX_PACK_RGB");
        const bool pack_rgb = !pack_setting || std::strcmp(pack_setting, "0") != 0;
        bool input_bottom_up = gpu_flip && *gpu_flip && std::strcmp(gpu_flip, "0") != 0;
        const size_t input_elements = size_t(width) * height * (pack_rgb ? 3u : 4u);
        const auto frame = frame_cache_.acquire(input_elements);
        frame->input_rows.resize(height);
        for (uint32_t y = 0; y < height; ++y) {
            const auto* row = static_cast<const float*>(
                source->getPixelAddress(sb.x1, sb.y2 - 1 - int(y)));
            if (!row) OFX::throwSuiteStatusException(kOfxStatFailed);
            frame->input_rows[y] = row;
            if (input_bottom_up && reinterpret_cast<uintptr_t>(row) !=
                    reinterpret_cast<uintptr_t>(bottom) + size_t(height - 1 - y) * width * 4 * sizeof(float))
                input_bottom_up = false;
        }
        if (!input_bottom_up) frame->input.resize(input_elements);
        bool opaque = false;
        const uint64_t frame_hash = spektralab::ofx::hash_ofx_rows(
            frame->input_rows.data(), width, height,
            input_bottom_up ? nullptr : frame->input.data(), frame->row_hashes, pack_rgb, &opaque,
            &frame->input_key, args.time);
        const float* engine_input = input_bottom_up ? bottom : frame->input.data();
        const double input_ms = spektralab::ofx::diagnostics::milliseconds(input_begin);

        spektralab::ofx::RenderStats stats;
        const spektralab::ofx::RenderView rendered = frame->renderer.render_view(
            engine_input, width, height, args.time, resource_directory(), settings, &stats,
            nullptr, quality, &frame_hash, input_bottom_up, !input_bottom_up && pack_rgb ? 3u : 4u);

        const auto output_begin = spektralab::ofx::diagnostics::Clock::now();
        frame->output_rows.resize(height);
        for (uint32_t y = 0; y < height; ++y) {
            auto* row = static_cast<float*>(
                output->getPixelAddress(db.x1, db.y2 - 1 - int(y)));
            if (!row) OFX::throwSuiteStatusException(kOfxStatFailed);
            frame->output_rows[y] = row;
        }
        spektralab::ofx::convert_ofx_output_view(
            frame->output_rows.data(), rendered,
            frame->input_rows.data(), width, height, opaque);
        last_transport_ = stats.transport;
        timing.finish(width, height, quality, input_ms,
                      spektralab::ofx::diagnostics::milliseconds(output_begin), stats,
                      reinterpret_cast<uintptr_t>(this), fetch_ms,
                      args.interactiveRenderStatus, args.renderQualityDraft,
                      args.sequentialRenderStatus, args.renderScale.x, args.renderScale.y);
    }

    void purgeCaches() override { frame_cache_.purge(); }

    bool getRegionOfDefinition(const OFX::RegionOfDefinitionArguments& args,
                               OfxRectD& rod) override {
        rod = source_->getRegionOfDefinition(args.time);
        return true;
    }

    void getRegionsOfInterest(const OFX::RegionsOfInterestArguments& args,
                              OFX::RegionOfInterestSetter& rois) override {
        rois.setRegionOfInterest(*source_, args.regionOfInterest);
    }

    void changedParam(const OFX::InstanceChangedArgs& args, const std::string& name) override {
        if (name == kFilmStockParam || name == kPrintStockParam) {
            int film = 0, paper = 0;
            film_stock_->getValueAtTime(args.time, film);
            print_stock_->getValueAtTime(args.time, paper);
            refresh_print_label(film, paper);
            return;
        }
        if (args.reason != OFX::eChangeUserEdit) return;
        if (name == "check_color_wiring") {
            try {
                const auto settings = read_settings(args.time);
                std::unique_ptr<OFX::Image> image(source_->fetchImage(args.time));
                if (!image || image->getPixelDepth() != OFX::eBitDepthFloat ||
                    image->getPixelComponents() != OFX::ePixelComponentRGBA)
                    throw std::runtime_error("Expected accessible 32-bit float RGBA input");
                const auto b = image->getBounds();
                if (b.x2 <= b.x1 || b.y2 <= b.y1) throw std::runtime_error("Input is empty");
                for (int j = 0; j < 9; ++j) for (int i = 0; i < 9; ++i) {
                    const auto* px = static_cast<const float*>(image->getPixelAddress(
                        b.x1 + (b.x2 - b.x1 - 1) * i / 8, b.y1 + (b.y2 - b.y1 - 1) * j / 8));
                    if (!px) throw std::runtime_error("Cannot access input sample");
                    for (int c = 0; c < 4; ++c) if (!std::isfinite(px[c]))
                        throw std::runtime_error("Input sample contains NaN/Infinity. Check upstream nodes.");
                }
                const bool zh = chinese_ui();
                const auto info = spektralab::ofx::ui::render_info(last_transport_.load(), zh);
                const auto space = settings.working_color_space +
                    (settings.intermediate() ? " / DaVinci Intermediate" : " / Linear");
                const auto scan = spektralab::ofx::ui::scan_gamut_label(int(settings.scan), zh);
                sendMessage(OFX::Message::eMessageMessage, "wiring_check",
                    info + (zh ? u8"输入／输出应为 " : "Expected input and output in ") + space +
                    "\n" + scan + (settings.uses_float_output() ? " / Float32" : " / 16-bit (0-1)") +
                    (zh ? u8"\n输入为浮点 RGBA，81 个采样点均为有限值。无法从像素判定实际色域、伽马或上游 CST。\n" :
                          "\nFloat RGBA input, 81 finite samples. The actual primaries, gamma and upstream CST cannot be identified from pixels.\n") +
                    spektralab::ofx::ui::guide(zh));
            } catch (const std::exception& e) { sendMessage(OFX::Message::eMessageError, "wiring_failed", chinese_ui() ? std::string(u8"输入／接线检查失败：\n") + e.what() : e.what()); }
            return;
        }
    }

private:
    void refresh_print_label(int film, int paper) {
        const char* label = spektralab::ofx::print_stock_for_choice(film, paper).label;
        std::string current;
        resolved_print_stock_->getValue(current);
        if (current != label) resolved_print_stock_->setValue(label);
    }

    spektralab::ofx::RenderSettings read_settings(double time) {
        spektralab::ofx::RenderSettings settings;
        int working_space_index = 0;
        int film_index = 0;
        int print_index = 0;
        working_color_space_->getValueAtTime(time, working_space_index);
        film_stock_->getValueAtTime(time, film_index);
        print_stock_->getValueAtTime(time, print_index);
        if (working_space_index < 0 || working_space_index > 2) {
            OFX::throwSuiteStatusException(kOfxStatErrValue);
        }
        settings.working_color_space = working_space_index == 0 ? "ITU-R BT.2020" :
                                       working_space_index == 1 ? "sRGB" : spektralab::ofx::kDwg;
        int scan_gamut = 0;
        scan_gamut_->getValueAtTime(time, scan_gamut);
        if (scan_gamut < 0 || scan_gamut > 2) OFX::throwSuiteStatusException(kOfxStatErrValue);
        settings.scan = static_cast<spektralab::ofx::ScanMode>(scan_gamut);
        int precision = 0; output_precision_->getValueAtTime(time, precision);
        if (precision < 0 || precision > 1) OFX::throwSuiteStatusException(kOfxStatErrValue);
        settings.float_output = precision == 1;
        settings.film_stock = stock_value(spektralab::ofx::kFilmStockOptions,
                                          spektralab::ofx::kFilmStockOptionCount, film_index);
        settings.print_stock = spektralab::ofx::print_stock_for_choice(film_index, print_index).value;
        settings.exposure_compensation_ev = exposure_->getValueAtTime(time);
        settings.highlight_extension_ev = highlights_->getValueAtTime(time);
        settings.print_exposure = print_exposure_->getValueAtTime(time);
        settings.halation_active = halation_->getValueAtTime(time);

        yellow_->getValueAtTime(time, settings.y_filter_shift);
        magenta_->getValueAtTime(time, settings.m_filter_shift);
        halo_area_->getValueAtTime(time, settings.halation_amount);
        halo_boost_->getValueAtTime(time, settings.halation_boost_ev);
        scatter_->getValueAtTime(time, settings.halation_scatter_amount);
        return settings;
    }
    OFX::DoubleParam *yellow_ = nullptr, *magenta_ = nullptr;
    OFX::DoubleParam *halo_area_ = nullptr, *halo_boost_ = nullptr, *scatter_ = nullptr;
    OFX::Clip* source_ = nullptr;
    OFX::Clip* output_ = nullptr;
    OFX::ChoiceParam* working_color_space_ = nullptr;
    OFX::ChoiceParam* scan_gamut_ = nullptr;
    OFX::ChoiceParam* output_precision_ = nullptr;
    OFX::ChoiceParam* film_stock_ = nullptr;
    OFX::ChoiceParam* print_stock_ = nullptr;
    OFX::StringParam* resolved_print_stock_ = nullptr;
    OFX::DoubleParam* exposure_ = nullptr;
    OFX::DoubleParam* highlights_ = nullptr;
    OFX::DoubleParam* print_exposure_ = nullptr;
    OFX::BooleanParam* halation_ = nullptr;
    std::mutex render_mutex_;
    std::atomic<const char*> last_transport_{nullptr}; // string literals only
    spektralab::ofx::EffectFrameCache frame_cache_;
};

mDeclarePluginFactory(SpektraLabPluginFactory, {}, { spektralab::ofx::shutdown_engine(); });

void SpektraLabPluginFactory::describe(OFX::ImageEffectDescriptor& desc) {
#ifdef SPEKTRALAB_OFX_TEST_ID
    const char* label = "FilmWeave Test";
#else
    const char* label = "FilmWeave";
#endif
#ifdef SPK_OFX_CUDA
    const char* cuda = std::getenv("SPEKTRALAB_OFX_CUDA");
    if ((!cuda || std::strcmp(cuda, "0") != 0) && GetModuleHandleW(L"nvcuda.dll")) {
        desc.getPropertySet().propSetString("OfxImageEffectPropCudaRenderSupported", "true", false);
        desc.getPropertySet().propSetString("OfxImageEffectPropCudaStreamSupported", "true", false);
    }
#endif
    desc.setLabels(label, label, label);
    desc.setPluginGrouping("FilmWeave");
    desc.addSupportedContext(OFX::eContextFilter);
    desc.addSupportedBitDepth(OFX::eBitDepthFloat);
    desc.setSingleInstance(true);
    desc.setHostFrameThreading(true);
    // Each effect has a render mutex in P0. This permits overlapped host
    // callbacks for the concurrency probe without parallelising its session.
    desc.setRenderThreadSafety(OFX::eRenderFullySafe);
    desc.setSupportsMultiResolution(false);
    desc.setSupportsTiles(false);
    desc.setTemporalClipAccess(false);
    desc.setRenderTwiceAlways(false);
    desc.setSupportsMultipleClipPARs(false);
}

OFX::DoubleParamDescriptor* numeric_control(OFX::ImageEffectDescriptor& desc,
        const char* name, const char* label, const char* hint, OFX::GroupParamDescriptor* parent,
        double value, double lo, double hi, bool animate = true) {
    auto* param = desc.defineDoubleParam(name);
    param->setLabel(label); param->setHint(hint); param->setParent(*parent);
    param->setDefault(value); param->setRange(lo, hi); param->setDisplayRange(lo, hi);
    param->setDigits(3); param->setIncrement(0.01); param->setAnimates(animate);
    return param;
}

void SpektraLabPluginFactory::describeInContext(OFX::ImageEffectDescriptor& desc,
                                                 OFX::ContextEnum) {
    const bool zh = chinese_ui();
    OFX::ClipDescriptor* source = desc.defineClip(kOfxImageEffectSimpleSourceClipName);
    source->addSupportedComponent(OFX::ePixelComponentRGBA);
    source->setTemporalClipAccess(false);
    source->setSupportsTiles(false);
    source->setIsMask(false);

    OFX::ClipDescriptor* output = desc.defineClip(kOfxImageEffectOutputClipName);
    output->addSupportedComponent(OFX::ePixelComponentRGBA);
    output->setSupportsTiles(false);

    OFX::ChoiceParamDescriptor* working_space = desc.defineChoiceParam(kWorkingColorSpaceParam);
    working_space->appendOption("ITU-R BT.2020", spektralab::ofx::ui::working_label(0, zh));
    working_space->appendOption("sRGB", spektralab::ofx::ui::working_label(1, zh));
    working_space->appendOption("dwg_intermediate", spektralab::ofx::ui::working_label(2, zh));
    working_space->setDefault(0);
    working_space->setEvaluateOnChange(true);
    auto* scan = desc.defineChoiceParam(kScanGamutParam);
    scan->appendOption("follow_working", spektralab::ofx::ui::scan_gamut_label(0, zh));
    scan->appendOption("desktop_srgb", spektralab::ofx::ui::scan_gamut_label(1, zh));
    scan->appendOption("grading", spektralab::ofx::ui::scan_gamut_label(2, zh));
    scan->setDefault(0);
    scan->setEvaluateOnChange(true);
    auto* precision = desc.defineChoiceParam("output_precision");
    precision->appendOption("legacy16", spektralab::ofx::ui::precision_label(0, zh));
    precision->appendOption("float32", spektralab::ofx::ui::precision_label(1, zh));
    precision->setDefault(0);
    auto* wiring = desc.defineStringParam("color_wiring_guide");
    wiring->setLabel("CST / Color Management Guide");
    wiring->setStringType(OFX::eStringTypeMultiLine);
    wiring->setDefault(spektralab::ofx::ui::guide(zh));
    auto* check = desc.definePushButtonParam("check_color_wiring");
    check->setLabel("Check Input / CST Guide");
    check->setHint("Checks current input format and a sparse finite-pixel sample, then shows the selected working space and gamma. Cannot inspect CST nodes or identify gamma/gamut from pixels.");
    wiring->setEnabled(false); wiring->setAnimates(false);
    wiring->setIsPersistant(false); wiring->setEvaluateOnChange(false);

    OFX::GroupParamDescriptor* shoot = desc.defineGroupParam("shoot_group");
    shoot->setLabel("Shoot / Negative");
    shoot->setHint("These controls change the negative and require a new film render.");
    shoot->setOpen(true);

    OFX::ChoiceParamDescriptor* film = desc.defineChoiceParam(kFilmStockParam);
    film->setLabel("Film Stock");
    film->setHint("Measured negative profile. Changing it re-renders the negative.");
    film->setParent(*shoot);
    for (size_t i = 0; i < spektralab::ofx::kFilmStockOptionCount; ++i) {
        film->appendOption(spektralab::ofx::kFilmStockOptions[i].value,
                           spektralab::ofx::kFilmStockOptions[i].label);
    }
    film->setDefault(6);  // Kodak Portra 400
    auto* actual_print = desc.defineStringParam(kResolvedPrintStockParam);
    actual_print->setParent(*shoot);
    actual_print->setStringType(OFX::eStringTypeLabel);
    actual_print->setDefault(spektralab::ofx::kPrintStockOptions[5].label);
    actual_print->setAnimates(false);
    actual_print->setIsPersistant(false);
    actual_print->setEvaluateOnChange(false);

    OFX::DoubleParamDescriptor* exposure = desc.defineDoubleParam(kExposureParam);
    exposure->setParent(*shoot);
    exposure->setDefault(0.0);
    exposure->setRange(-8.0, 8.0);
    exposure->setDisplayRange(-4.0, 4.0);
    exposure->setDigits(2);
    exposure->setIncrement(0.05);

    OFX::BooleanParamDescriptor* halation = desc.defineBooleanParam(kHalationParam);
    halation->setLabel("Halation");
    halation->setHint("Film halation. Changing it re-renders the negative.");
    halation->setParent(*shoot);
    halation->setDefault(true);
    numeric_control(desc, "halation_amount", "Halo Area / Range (x)",
        "Back-reflection area multiplier: 1 preserves the stock default. Radius scales with sqrt(value); energy changes with area. 0 removes the back-reflection halo, not emulsion scatter.", shoot, 1, 0, 4);
    numeric_control(desc, "halation_boost_ev", "Highlight Boost (EV)",
        "Engine highlight-boost stage before halation; boosts highlights and can also change their cores. 0 preserves existing rendering. This is not an isolated halo-opacity control.", shoot, 0, 0, 8);
    numeric_control(desc, "halation_scatter_amount", "Emulsion Scatter Amount",
        "Mix amount of emulsion scatter: 1 is the original model, 0 removes scatter. Separate from back-reflection halo area. Halation switch disables both.", shoot, 1, 0, 1);

    OFX::GroupParamDescriptor* print = desc.defineGroupParam("print_group");
    print->setLabel("Print");
    print->setHint("These controls reuse the cached negative and only reprint it.");
    print->setOpen(true);

    OFX::ChoiceParamDescriptor* paper = desc.defineChoiceParam(kPrintStockParam);
    paper->setLabel("Print Stock");
    paper->setHint("Measured paper profile. Changing it reuses the cached negative. "
                   "Film and paper are independent choices.");
    paper->setParent(*print);
    for (size_t i = 0; i < spektralab::ofx::kPrintStockOptionCount; ++i) {
        paper->appendOption(spektralab::ofx::kPrintStockOptions[i].value,
                            spektralab::ofx::kPrintStockOptions[i].label);
    }
    paper->appendOption(spektralab::ofx::ui::matching_print_label(zh));
    paper->setDefault(5);  // Kodak Portra Endura

    OFX::DoubleParamDescriptor* print_exposure = desc.defineDoubleParam(kPrintExposureParam);
    print_exposure->setLabel("Print Exposure");
    print_exposure->setHint("Paper exposure: SMALLER values are BRIGHTER; LARGER values are DARKER. "
                            "This control reuses the cached negative.");
    print_exposure->setParent(*print);
    print_exposure->setDefault(1.0);
    print_exposure->setRange(0.05, 20.0);
    print_exposure->setDisplayRange(0.25, 4.0);
    print_exposure->setDigits(3);
    print_exposure->setIncrement(0.01);
    numeric_control(desc, "highlight_extension_ev", "Highlight Extension (EV)",
        "Lift bright print tones before output encoding. Positive values force float32.", print, 0, 0, 3);
    numeric_control(desc, "y_filter_shift", "Yellow Filter (Blue / Warm)",
        "Physical enlarger yellow filter offset, +/-40 CC. Positive prints bluer/cooler; negative warmer. Neutral is 0. Reuses the negative; not a display white balance.", print, 0, -1, 1);
    numeric_control(desc, "m_filter_shift", "Magenta Filter (Green / Magenta)",
        "Physical enlarger magenta filter offset, +/-40 CC. Positive prints greener; negative more magenta. Neutral is 0. Can also change print brightness.", print, 0, -1, 1);
    size_t count = 0; const auto* text = spektralab::ofx::ui::texts(count);
    for (size_t i = 0; i < count; ++i) {
        const auto& row = text[i];
        auto* param = desc.getParamDescriptor(row.id);
        if (!param) continue;
        param->setLabels(zh ? row.zh : row.en, zh ? row.zh : row.en, zh ? row.zh : row.en);
        param->setHint(zh ? row.hint_zh : row.hint_en);
    }
    for (int i = 0; i < 2; ++i)
        precision->getPropertySet().propSetString(kOfxParamPropChoiceOption,
            spektralab::ofx::ui::precision_label(i, zh), i);
    for (int i = 0; i < 3; ++i) {
        working_space->getPropertySet().propSetString(kOfxParamPropChoiceOption,
            spektralab::ofx::ui::working_label(i, zh), i);
        scan->getPropertySet().propSetString(kOfxParamPropChoiceOption,
            spektralab::ofx::ui::scan_gamut_label(i, zh), i);
    }
}

OFX::ImageEffect* SpektraLabPluginFactory::createInstance(OfxImageEffectHandle handle,
                                                           OFX::ContextEnum) {
    return new SpektraLabEffect(handle);
}

}  // namespace

namespace OFX { namespace Plugin {
void getPluginIDs(OFX::PluginFactoryArray& ids) {
#ifdef SPEKTRALAB_OFX_TEST_ID
    constexpr auto id = "com.spektralab.test.film";
#else
    constexpr auto id = "com.spektralab.ofx.film";
#endif
    static SpektraLabPluginFactory factory(id, SPK_OFX_VERSION_MAJOR, SPK_OFX_VERSION_MINOR);
    ids.push_back(&factory);
}
}}  // namespace OFX::Plugin
