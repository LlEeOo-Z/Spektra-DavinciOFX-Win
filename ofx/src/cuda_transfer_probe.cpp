// Windows hardware gate for the OFX adapter. Requires a CUDA context on the
// same physical device selected by Vulkan. No Resolve installation is needed.
#include "cuda_adapter.hpp"
#include <cuda.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace spektralab::ofx;
using Clock = std::chrono::steady_clock;
using Floats = std::vector<float>;

// Optional same-device baseline. Compare the entire CPU-adapted frame as
// well as the CUDA output so a shader change shared by both cannot hide.
std::ifstream baseline;
std::ofstream capture;

void check_reference(const Floats& expected) {
    const auto bytes = std::streamsize(expected.size() * sizeof(float));
    if (capture.is_open() && !capture.write(reinterpret_cast<const char*>(expected.data()), bytes))
        throw std::runtime_error("cannot write frame baseline");
    if (baseline.is_open()) {
        std::vector<char> block(1 << 20);
        for (std::streamsize offset = 0; offset < bytes;) {
            const auto count = std::min<std::streamsize>(bytes-offset, block.size());
            if (!baseline.read(block.data(), count) ||
                std::memcmp(block.data(), reinterpret_cast<const char*>(expected.data()) + offset, count))
                throw std::runtime_error("baseline RGBA mismatch at block " + std::to_string(offset));
            offset += count;
        }
    }
}

void check(CUresult ret) {
    if (ret == CUDA_SUCCESS) return;
    const char* name = nullptr;
    cuGetErrorName(ret, &name);
    throw std::runtime_error(name ? name : "CUDA API error");
}

struct Device {
    CUdeviceptr address = 0;
    size_t pitch = 0;
    Device(uint32_t w, uint32_t h) { check(cuMemAllocPitch(&address, &pitch, w * 16 + 32, h, 16)); }
    ~Device() { if (address) cuMemFree(address); }
    Device(const Device&) = delete;
    void* first(uint32_t h, bool negative) const {
        return reinterpret_cast<void*>(address + (negative ? pitch * (h - 1) : 0));
    }
};

struct Case {
    std::string resources;
    uint32_t w, h;
    Device input, output;
    CUstream streams[2]{};
    CUevent fixture_ready = nullptr;
    Renderer cpu, gpu;
    CudaAdapter adapter;
    std::vector<const float*> sources;
    std::vector<float*> targets;
    std::vector<uint64_t> scratch;
    PackedInputKey key;
    Floats host, rgb, expected, actual;
    RenderStats stats;
    int runs = 0;

    Case(const std::string& res, uint32_t width, uint32_t height, const char* photo)
        : resources(res), w(width), h(height), input(w,h), output(w+64,h),
          sources(h), targets(h), host(size_t(w)*h*4), rgb(size_t(w)*h*3), expected(host.size()),
          actual(output.pitch*h/4) {
        for (auto& stream : streams) check(cuStreamCreate(&stream, CU_STREAM_NON_BLOCKING));
        check(cuEventCreate(&fixture_ready, CU_EVENT_DISABLE_TIMING));
        const size_t n = size_t(w)*h;
        if (photo) {
            std::ifstream file(photo, std::ios::binary);
            if (!file.read(reinterpret_cast<char*>(rgb.data()), rgb.size()*4) ||
                file.peek() != EOF) throw std::runtime_error("Expected 3840x2160 planar GBR float32");
        }
        for (size_t i = 0; i < n; ++i) {
            host[4*i]   = photo ? rgb[2*n+i] : float(i%w)/w * 1.32f;
            host[4*i+1] = photo ? rgb[i] : float(i/w)/h - 0.012f;
            host[4*i+2] = photo ? rgb[n+i] : float((i*491)%389)/327.f;
            host[4*i+3] = i % 21 ? float(i%523)/522.f : -0.f;
        }
        for (uint32_t y=0; y<h; ++y) {
            sources[y] = host.data() + y*size_t(w)*4;
            targets[y] = expected.data() + y*size_t(w)*4;
        }
    }
    ~Case() {
        if (fixture_ready) cuEventDestroy(fixture_ready);
        for (auto stream : streams) if (stream) cuStreamDestroy(stream);
    }

    void upload(bool negative) {
        // The logical top row is the last OFX row for positive pitch.
        for (uint32_t y=0; y<h; ++y)
            std::memcpy(actual.data()+(negative ? y : h-1-y)*input.pitch/4, sources[y], w*16);
        check(cuMemcpyHtoD(input.address, actual.data(), h*input.pitch));
    }

    void verify(const char* name, bool negative) {
        check(cuMemcpyDtoH(actual.data(), output.address, h*output.pitch));
        size_t differences = 0;
        for (uint32_t y=0; y<h; ++y) {
            auto* row = actual.data()+(negative ? y : h-1-y)*output.pitch/4;
            for (size_t c=0; c<output.pitch/4; ++c) {
                uint32_t a = 0, b = 0xcdcdcdcd;
                std::memcpy(&a, row+c, 4);
                if (c < w*4) std::memcpy(&b, targets[y]+c, 4);
                if (a != b && differences++ == 0)
                    std::cerr << name << " mismatch y=" << y << " x=" << c/4 << " ch=" << c%4
                              << " got=" << std::hex << a << " expected=" << b << std::dec << '\n';
            }
        }
        if (differences) throw std::runtime_error(std::to_string(differences) + " different components");
        check_reference(expected);
    }

    double reference(double t, RenderSettings s, RenderQuality q) {
        auto begin = Clock::now();
        bool opaque = false;
        auto hash = hash_ofx_rows(sources.data(), w, h, rgb.data(), scratch, true, &opaque, &key, t);
        RenderStats ref;
        auto view = cpu.render_view(rgb.data(), w, h, t, resources, s, &ref, nullptr, q, &hash, false, 3);
        convert_ofx_output_view(targets.data(), view, sources.data(), w, h, opaque);
        return std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
    }

    double device(double t, RenderSettings s, RenderQuality q, bool neg, bool reverse, CUstream stream) {
        const spk::ofx::DeviceFrame frame{input.first(h,neg),output.first(h,neg!=reverse),stream,w,h,
            int(input.pitch)*(neg ? -1 : 1), int(output.pitch)*(neg!=reverse ? -1 : 1)};
        std::string error;
        auto begin = Clock::now();
        adapter.render(gpu, frame, t, resources, s, q, stats, error);
        const char* mode = std::getenv("SPEKTRALAB_OFX_CUDA");
        const bool staged = reverse || (mode && (!std::strcmp(mode, "staged") || !std::strcmp(mode, "0")));
        if (std::strcmp(stats.transport, staged ? "cuda-staged" : "cuda-vulkan"))
            throw std::runtime_error("unexpected transfer: " + error);
        check(cuStreamSynchronize(stream));
        return std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
    }

    void run(const char* name, double t, const RenderSettings& settings, RenderQuality q, bool neg=false,
             bool reverse=false, bool sync=false, bool compare=true) {
        const bool reference_first = (runs++ & 1) == 0;
        const CUstream stream = sync ? nullptr : streams[runs % 2];
        if (compare) {
            upload(neg);
            check(cuMemsetD8(output.address, 0xcd, output.pitch*h));
            // The fixture uploads pageable data and fills the padding on
            // the default stream. Neither operation orders a non-blocking
            // consumer. Model Resolve's ready-on-delivered-stream contract.
            if (stream) {
                check(cuEventRecord(fixture_ready, nullptr));
                check(cuStreamWaitEvent(stream, fixture_ready, 0));
            }
        }
        double ref, direct;
        if (reference_first) {
            ref = reference(t, settings, q);
            direct = device(t, settings, q, neg, reverse, stream);
        } else {
            direct = device(t, settings, q, neg, reverse, stream);
            ref = reference(t, settings, q);
        }
        if (compare) verify(name, neg!=reverse);
        std::cout << name << ',' << w << ',' << h << ',' << stats.engine_width << ',' << stats.engine_height
                  << ',' << stats.transport << ',' << stats.negative_was_cached << ',' << int(compare)
                  << ',' << std::fixed << std::setprecision(3) << ref << ',' << direct << std::endl;
    }

    void exercise() {
        constexpr auto full = RenderQuality::Full, live = RenderQuality::Preview;
        RenderSettings s;
        run("manual", 0, s, full);
        s.print_exposure = 1.13;
        run("print", 0, s, full);
        s.y_filter_shift = 0.19;
        s.m_filter_shift = -0.24;
        run("filter", 0, s, full, true);
        if (!stats.negative_was_cached) throw std::runtime_error("lost negative on print edit");
        s.exposure_compensation_ev = -0.43;
        run("exposure", 0, s, full);
        s.scan = ScanMode::DesktopSRGB;
        run("scan", 0, s, live);
        s.film_stock = "kodak_ektar_100";
        run("stock", 0, s, live, true);
        s.exposure_compensation_ev = -0.57;
        s.halation_amount = 1.22;
        s.halation_scatter_amount = 0.72;
        run("halo", 0, s, live);
        s.float_output = true;
        run("float-live", 0, s, live);
        run("float-full", 0, s, full, true, false, true);
        host[host.size()/8*4+3] = 1.25f;
        run("alpha-only", 0, s, full);
        if (!stats.negative_was_cached && !stats.result_cache_hit)
            throw std::runtime_error("lost negative on alpha edit");
        host[host.size()-4] = 3.4f;
        run("same-time-source", 0, s, full);
        if (stats.negative_was_cached || stats.result_cache_hit) throw std::runtime_error("stale negative");
        s.halation_active = false;
        run("new-frame", 1, s, full);
        run("stage", 1, s, live, true, true);
        s.float_output = false;
        run("stage-16", 2, s, full, false, true);
        run("recover", 3, s, full);
        s.scan = ScanMode::Grading;
        run("grading", 3, s, full);
        if (!stats.negative_was_cached) throw std::runtime_error("grading lost negative");
        s.working_color_space = kDwg;
        run("dwg-grading", 3, s, full, true);
        if (stats.negative_was_cached) throw std::runtime_error("DWG reused a linear negative");
        run("dwg-live-staged", 3, s, live, false, true);
        s.scan = ScanMode::FollowWorking;
        run("dwg-follow", 3, s, full);
        s.scan = ScanMode::DesktopSRGB;
        run("dwg-desktop", 3, s, full, true);
        // Keep the historical capture/compare sequence unchanged.
        if (!baseline.is_open() && !capture.is_open()) {
            s.highlight_extension_ev = 1.5;
            run("dwg-highlights", 3, s, full, true);
            if (!stats.negative_was_cached) throw std::runtime_error("highlight edit lost negative");
            run("dwg-highlights-staged", 3, s, live, false, true);
            s.highlight_extension_ev = 0.0;
            run("dwg-highlights-reset", 3, s, full);
        }
        s.working_color_space = "ITU-R BT.2020";
        run("back-to-linear", 3, s, full);
        s = RenderSettings{};
        s.float_output = true;
        s.working_color_space = "sRGB";
        s.film_stock = "kodak_vision3_500t";
        s.print_stock = "kodak_2383";
        s.halation_boost_ev = 1.1;
        s.halation_amount = 2;
        for (size_t i=3; i<host.size(); i+=4) host[i] = 1.0f;
        run("opaque", 3, s, live);
        run("opaque-full", 3, s, full);
        host[4*(size_t(w)*h/2)+1] = -0.1f;
        run("opaque-mutation", 3, s, full);
    }

    void preview_scale(uint32_t scale) {
        RenderSettings s;
        s.halation_active = false;
        for (bool floating : {false, true}) {
            s.float_output = floating;
            run(floating ? "scale-float" : "scale-16", 0, s, RenderQuality::Preview, floating);
            if (stats.engine_width != 960 || stats.engine_height != h / scale)
                throw std::runtime_error("unexpected live tier dimensions");
        }
    }

    void stress_upload(int count) {
        RenderSettings settings;
        settings.float_output = true;
        // Exercise both non-blocking streams in both orientations. The
        // bottom-up frame immediately following a default-stream, top-down
        // frame caught a race in the test's own input upload.
        for (int i = 0; i < count; ++i) {
            host[(size_t(i) * 137 % (size_t(w) * h)) * 4 + 3] = 1.25f + float(i);
            const bool top_down = (i % 4 == 0 || i % 4 == 3);
            run("order", 0, settings, RenderQuality::Full, top_down, false, i % 8 == 0);
            if (i && !stats.negative_was_cached && !stats.result_cache_hit)
                throw std::runtime_error("negative lost during alpha and stride changes");
        }
    }

    void require_fresh_full() const {
        if (stats.negative_was_cached || stats.result_cache_hit ||
            stats.engine_width != w || stats.engine_height != h)
            throw std::runtime_error("expected a fresh full-resolution render");
    }

    // Four callbacks per cycle keep the device first on each entry. Move
    // time to invalidate both tiers, then edit the film and the print at
    // that same time. Every callback is compared, including row padding.
    void preview_cycles(int count) {
        RenderSettings s;
        run("warm", 5, s, RenderQuality::Full);
        auto live = [&](const char* name, double t, bool cached) {
            run(name, t, s, RenderQuality::Preview);
            if (stats.engine_width != 960 || stats.engine_height != 540 ||
                stats.negative_was_cached != cached || stats.result_cache_hit)
                throw std::runtime_error(std::string("unexpected preview state: ") + name);
        };
        for (int i=0; i<count; ++i) {
            const double t = i+6;
            live("enter", t, false);
            s.exposure_compensation_ev = (i&1) ? 0.25 : -0.25;
            live("edit", t, false);
            s.y_filter_shift = (i&1) ? 0.14 : -0.14;
            live("print", t, true);
            run("restore", t, s, RenderQuality::Full);
            require_fresh_full();
        }
    }

    void bench(int count, bool recovery) {
        constexpr auto full = RenderQuality::Full, live = RenderQuality::Preview;
        RenderSettings s;
        run("warm", 5, s, full);
        for (int i=0; i<count; ++i) run("motion", i+6, s, full, false,false,false,false);
        run("warm-live", 10, s, live);
        for (int i=0; i<count; ++i) {
            s.exposure_compensation_ev = (i%10-4)*.16;
            run("drag-ev", 10, s, live, false,false,false,false);
        }
        for (int i=0; i<count; ++i) {
            s.y_filter_shift = (i%10-4)*.05;
            s.m_filter_shift = (i%9-4)*.04;
            run("drag-filter", 10, s, live, false,false,false,false);
        }
        for (int i=0; i<count; ++i) {
            s.film_stock = (i&1) ? "kodak_portra_400" : "kodak_ektar_100";
            run("switch", 10, s, live, false,false,false,false);
        }
        run("end", 10, s, full);
        require_fresh_full();
        // The first returned frame alone can miss a delayed stall. Advance
        // time to force fresh negatives without changing pixels or settings.
        if (recovery) {
            for (int i=0; i<20; ++i) {
                run("after", i+50, s, full, false, false, false, i == 19);
                require_fresh_full();
            }
        }
    }

    // Repeat the transition that occurs only once at the end of bench().
    // Each switch invalidates the full negative, even at a fixed timestamp.
    void settle(int count) {
        RenderSettings s;
        s.exposure_compensation_ev = -0.48;
        s.y_filter_shift = -0.15;
        s.m_filter_shift = -0.04;
        run("warm", 10, s, RenderQuality::Full);
        for (int i = 0; i < count; ++i) {
            s.film_stock = (i & 1) ? "kodak_portra_400" : "kodak_ektar_100";
            run("switch", 10, s, RenderQuality::Preview);
            run("settle", 10, s, RenderQuality::Full);
            require_fresh_full();
        }
    }
};
}

int main(int argc, char** argv) {
    if (argc<2 || argc>5) {
        std::cerr << "Usage: cuda_transfer_probe resources [--preview-scales | --stress-upload count | 4k.gbrpf32 [benchmark-pairs | --recovery count | --settle count | --preview-cycles count | --capture file | --compare file]]\n";
        return 2;
    }
    try {
        const bool settle = argc == 5 && std::string(argv[3]) == "--settle";
        const bool recovery = argc == 5 && std::string(argv[3]) == "--recovery";
        const bool cycles = argc == 5 && std::string(argv[3]) == "--preview-cycles";
        const bool timed = argc == 4 || settle || recovery || cycles;
        if (argc == 5 && !timed) {
            if (std::string(argv[3]) == "--compare") {
                baseline.open(argv[4], std::ios::binary);
                if (!baseline) throw std::runtime_error("cannot open frame baseline");
            } else if (std::string(argv[3]) == "--capture" && !std::filesystem::exists(argv[4])) {
                capture.open(argv[4], std::ios::binary);
                if (!capture) throw std::runtime_error("cannot create frame baseline");
            } else throw std::runtime_error("invalid arguments or capture already exists");
        }
        check(cuInit(0));
        CUdevice gpu;
        CUcontext context;
        check(cuDeviceGet(&gpu, 0));
        check(cuDevicePrimaryCtxRetain(&context, gpu));
        check(cuCtxPushCurrent(context));
        std::cout << "case,width,height,engine_width,engine_height,transport,negative_cached,verified,cpu_ms,device_ms" << std::endl;
        const bool stress = argc == 4 && std::string(argv[2]) == "--stress-upload";
        const bool scales = argc == 3 && std::string(argv[2]) == "--preview-scales";
        if (scales) {
            // Include the rounded short edge of a near-UHD image. A ratio
            // inferred from width alone would select the wrong mapping.
            Case(argv[1], 1920, 1080, nullptr).preview_scale(2);
            Case(argv[1], 3840, 2160, nullptr).preview_scale(4);
            Case(argv[1], 7680, 432, nullptr).preview_scale(8);
            Case(argv[1], 3840, 2159, nullptr).preview_scale(4);
        } else if (stress) {
            const int count = std::stoi(argv[3]);
            if (count < 1 || count > 10000) throw std::runtime_error("invalid stress count");
            Case(argv[1], 257, 131, nullptr).stress_upload(count);
        } else if (!timed) {
            Case(argv[1], 257, 131, nullptr).exercise();
            Case(argv[1], 1931, 1081, nullptr).exercise();
        }
        if (!stress && !scales && argc >= 3) {
            Case photo(argv[1], 3840, 2160, argv[2]);
            if (timed) {
                const int n = std::stoi(argv[argc-1]);
                if (n < 1 || n > 10000) throw std::runtime_error("invalid benchmark count");
                if (settle) photo.settle(n);
                else if (cycles) photo.preview_cycles(n);
                else photo.bench(n, recovery);
            }
            else photo.exercise();
        }
        spektralab::ofx::shutdown_engine();
        check(cuCtxPopCurrent(&context));
        check(cuDevicePrimaryCtxRelease(gpu));
        if (baseline.is_open() && baseline.peek() != EOF) throw std::runtime_error("trailing baseline bytes");
        if (capture.is_open() && !capture.flush()) throw std::runtime_error("baseline write failed");
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << std::endl;
        spektralab::ofx::shutdown_engine();
        return 1;
    }
}
