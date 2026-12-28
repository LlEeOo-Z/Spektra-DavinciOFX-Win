// Direct GPU comparisons for the Windows OFX paths. Test optimized kernels
// against the originals on the same device, including rounding and guards.
#include "gpu/ofx_exchange.hpp"
#include "pipeline/blur.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
using spk::gpu::Arg;
using spk::gpu::Gpu;

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

void check_preview_pool(Gpu* gpu) {
    gpu->trim_pool(0);
    const auto before = gpu->pool_stats();
    std::string error;
    auto plane = [&](size_t bytes) {
        auto image = spk::gpu::ofx_cached_plane(gpu, bytes, error);
        require(image && gpu->size_bytes(image.get()) == bytes, "expected exact preview storage");
        return image;
    };
    // A large scratch allocation must remain available to the next full frame.
    auto scratch = gpu->alloc(65536, error);
    require(bool(scratch), error);
    scratch.reset();
    auto first = plane(4096);
    require(gpu->pool_stats().free_bytes == 65536, "pinned oversized scratch");
    first.reset();
    const char* pool = std::getenv("SPEKTRALAB_OFX_PREVIEW_POOL");
    if (pool && !std::strcmp(pool, "0")) {
        require(gpu->pool_stats().free_bytes == 65536, "disabled pool kept preview storage");
        gpu->trim_pool(0);
        return;
    }
    const auto reuse = gpu->pool_stats().audit.reuses;
    auto same = plane(4096);
    require(gpu->pool_stats().audit.reuses == reuse+1, "preview storage was not reused");
    gpu->trim_pool(0);
    auto second = plane(4096), third = plane(4096), fourth = plane(4096);
    { auto overflow = plane(4096); }
    require(gpu->pool_stats().free_buffers == 0, "retained a fifth plane");
    // A released plane can still be referenced by a pending GPU copy.
    uint32_t marker = 0x12345678, copied = 0;
    auto source = gpu->upload_persistent(&marker, sizeof marker, error);
    auto result = gpu->alloc_persistent(sizeof copied, error);
    require(source && result && gpu->copy(same.get(), 0, source.get(), 0, sizeof marker, error) &&
            gpu->copy(result.get(), 0, same.get(), 0, sizeof marker, error), error);
    same.reset();
    { auto different = plane(8192); }
    require(gpu->read(result.get(), 0, &copied, sizeof copied, error) && copied == marker,
            "preview slot recycled while queued");
    source.reset(); result.reset(); second.reset(); third.reset(); fourth.reset();
    for (size_t n=2; n<=32; ++n) {
        { auto resized = plane(4096*n); }
        require(gpu->pool_stats().free_buffers == 4, "unbounded preview pool");
    }
    { auto large = plane(960*960*12+4); }
    require(gpu->pool_stats().free_bytes <= 4*4096*32, "cached an oversized plane");
    gpu->trim_pool(0);
    const auto after = gpu->pool_stats();
    require(!after.free_bytes && after.persistent_bytes == before.persistent_bytes &&
            after.audit.over_releases == before.audit.over_releases, "preview trim leaked storage");
    std::puts("OFX preview: exact reuse, overflow, queued copies, resizing and trim passed");
}

void check_spectral(Gpu* gpu) {
    constexpr uint32_t wavelengths = 81;
    std::vector<float> density(3 * wavelengths), base(wavelengths), light(3 * wavelengths);
    for (size_t i = 0; i < density.size(); ++i) {
        density[i] = float(int((i * 37) % 127) - 10) / 113.f;
        light[i] = i < 12 || i >= 237 ? 0.f : float((i * 31) % 73) / 2920.f;
    }
    for (uint32_t i = 0; i < wavelengths; ++i) base[i] = float((i * 47) % 89) / 99.f;
    std::string error;
    auto chd = gpu->upload(density.data(), density.size()*4, error);
    auto bg = gpu->upload(base.data(), base.size()*4, error);
    auto ixs = gpu->upload(light.data(), light.size()*4, error);
    require(chd && bg && ixs, error);
    const float gain[] = {0.85f, 1.5f, 0.13f, 0.0f, -0.015f, 0.001f};
    for (uint32_t n : {1u, 17u, 255u, 256u, 257u, 65539u}) {
        std::vector<float> input(n*3), guard(n*3+32, -123.f);
        for (size_t i = 0; i < input.size(); ++i)
            input[i] = float(int((i * 733) % 65521) - 8329) / 11573.f;
        auto src = gpu->upload(input.data(), input.size()*4, error);
        require(bool(src), error);
        for (uint32_t linear : {0u, 1u}) {
            const uint32_t meta[] = {n, wavelengths, linear};
            auto run = [&](const char* kernel) {
                auto result = gpu->upload(guard.data(), guard.size()*4, error);
                require(result && gpu->dispatch(kernel, {Arg::buf(src), Arg::buf(chd), Arg::buf(bg),
                        Arg::buf(ixs), Arg::inline_bytes(gain,6), Arg::inline_bytes(meta,3),
                        Arg::buf(result)}, n, error), error);
                std::vector<float> values(guard.size());
                require(gpu->read(result.get(), 0, values.data(), values.size()*4, error), error);
                for (size_t i = 0; i < values.size(); ++i)
                    require(i < input.size() ? std::isfinite(values[i]) && values[i] != guard[i]
                                              : values[i] == guard[i], "spectral output or guard");
                return values;
            };
            auto original = run("spk_spectral_epilogue");
            auto tiled = run("spk_spectral_tile");
            require(!std::memcmp(original.data(), tiled.data(), original.size()*4),
                    "shared spectral coefficients changed float bits");
        }
    }
    std::puts("OFX spectral: 81 wavelengths, 6 sizes, log and linear matched bit for bit");
}

void check_fir(Gpu* gpu) {
    std::string error;
    const float mix[] = {0.713f, -0.3125f, 1.05f};
    unsigned cases = 0;
    for (uint32_t r = 0; r <= 9; ++r) {
        const uint32_t span = 128 - 2 * r;
        const uint32_t taps = 2 * r + 1;
        std::vector<float> weights(3 * taps);
        for (uint32_t i = 0; i < taps; ++i) {
            weights[i] = float(i + 1) / float(taps * taps + 1);
            weights[taps+i] = i == r ? 1.f : 0.f;
            weights[2*taps+i] = float(taps - i) / float(taps * taps + 3);
        }
        const uint32_t shapes[][2] = {{1,1}, {1,7}, {5,1}, {7,11}, {2,span-1}, {4,span},
                                      {3,span+1}, {5,2*span+1}, {33,1931}};
        for (const auto& shape : shapes) {
            const uint32_t h = shape[0], w = shape[1];
            const size_t n = size_t(h) * w * 3;
            std::vector<float> image(n), prior(n), guard(n+32, -123.f);
            for (size_t i=0; i<n; ++i) {
                image[i] = float(int((i * 1307) % 991) - 453) / 103.f;
                prior[i] = float(int((i * 19) % 953) - 137) / 919.f;
            }
            auto src = gpu->upload(image.data(), n*4, error);
            auto acc = gpu->upload(prior.data(), n*4, error);
            auto zero = gpu->alloc_zeroed(n*4, error);
            auto tmp = gpu->alloc(n*4, error);
            require(src && acc && zero && tmp, error);
            const auto filter = Arg::inline_bytes(weights.data(), weights.size());
            const auto amount = Arg::inline_bytes(mix, 3);
            for (uint32_t add : {0u,1u,2u}) {
                const uint32_t v[] = {h,w,r,0,0,0};
                const uint32_t hpass[] = {h,w,r,1,add ? 1u : 0u,0};
                const uint32_t tile[] = {h,w,r,add};
                auto ref = gpu->upload(guard.data(), guard.size()*4, error);
                auto out = gpu->upload(guard.data(), guard.size()*4, error);
                require(ref && out, error);
                require(gpu->dispatch("spk_sep_fir_acc",
                    {Arg::buf(src), filter, Arg::buf(acc), amount, Arg::inline_bytes(v,6), Arg::buf(tmp)},
                    size_t(h)*w, error), error);
                require(gpu->dispatch("spk_sep_fir_acc",
                    {Arg::buf(tmp), filter, Arg::buf(add == 2 ? zero : acc), amount, Arg::inline_bytes(hpass,6), Arg::buf(ref)},
                    size_t(h)*w, error), error);
                const size_t groups = ((w+span-1)/span) * ((h+1)/2);
                require(gpu->dispatch("spk_fir_tile",
                    {Arg::buf(src), filter, Arg::buf(acc), amount, Arg::inline_bytes(tile,4), Arg::buf(out)},
                    groups*256, error), error);
                std::vector<float> a(guard.size()), b(guard.size());
                require(gpu->read(ref.get(), 0, a.data(), a.size()*4, error) &&
                        gpu->read(out.get(), 0, b.data(), b.size()*4, error), error);
                if (std::memcmp(a.data(), b.data(), n*4) ||
                    std::memcmp(b.data()+n, guard.data()+n, 32*4)) {
                    std::fprintf(stderr, "FIR mismatch %ux%u radius=%u add=%u\n", w,h,r,add);
                    throw std::runtime_error("tiled FIR differs from separate passes");
                }
                ++cases;
            }
        }
    }
    std::printf("FIR: %u exact cases, including edges, tails and guard words\n", cases);
}

void check_mixtures(Gpu* gpu) {
    std::string error;
    spk::Blur blur(gpu);
    unsigned cases = 0;
    for (const uint32_t w : {1u, 7u, 109u, 110u, 111u, 251u, 1931u}) {
        spk::Image src;
        src.w = w;
        src.h = w == 1 ? 1 : 7;
        std::vector<float> pixels(src.elements());
        for (size_t i = 0; i < pixels.size(); ++i)
            pixels[i] = float(int(i * 937 % 1009) - 531) / 191.f;
        src.buf = gpu->upload(pixels.data(), src.bytes(), error);
        require(bool(src.buf), error);
        const std::vector<spk::Blur::Component> mixture = {
            {{0.731,0.0,-0.4}, {0.05,0.01,0.14}},
            {{0.0,0.29,0.3}, {2.98,1.59,0.49}},
            {{0.115,-1.0,0.3}, {0.64,0.51,0.31}},
            {{0.15,0.292,1.0}, {0.32,1.73,1.19}}
        };
        auto compare = [&](const std::vector<spk::Blur::Component>& parts, double truncate) {
            spk::Image merged, ref;
            require(blur.mixture(src, parts, merged, error, truncate), error);
            ref = src;
            ref.buf = gpu->alloc_zeroed(src.bytes(), error);
            require(bool(ref.buf), error);
            for (const auto& part : parts) {
                spk::Image next;
                require(blur.gaussian(src, part.sigma, next, error, truncate, &ref, part.weight), error);
                ref = next;
            }
            std::vector<float> a(src.elements()), b(src.elements());
            require(gpu->read(ref.buf.get(), 0, a.data(), src.bytes(), error) &&
                    gpu->read(merged.buf.get(), 0, b.data(), src.bytes(), error), error);
            require(std::memcmp(a.data(), b.data(), src.bytes()) == 0, "mixture rounding changed");
            ++cases;
        };
        for (size_t count = 2; count <= mixture.size(); ++count)
            compare({mixture.begin(), mixture.begin() + count}, 3.0);
        // The first weighted pass may use an implicit zero. Later passes
        // must always read the result of the preceding component.
        auto fallback = mixture;
        std::swap(fallback[0], fallback[1]);
        compare(fallback, 4.0);  // Radius 12 exceeds the shared tile.
        fallback[0].sigma[0] = 0.0;
        compare(fallback, 3.0);  // One inactive channel.
        fallback[2].sigma[1] = 3.0;
        compare(fallback, 3.0);  // Mixed FIR and IIR.
        fallback[0].sigma[1] = 3.25;
        compare(fallback, 3.0);  // The initial accumulator needs a real plane.
        fallback = mixture;
        fallback.push_back(mixture[0]);
        compare(fallback, 3.0);  // A longer chain must preserve the sum order.
    }
    std::printf("Blur mixtures: %u exact cases, including separate and mixed paths\n", cases);
}

void check_quantization(Gpu* gpu) {
    constexpr uint32_t w=257, h=256, n=w*h;
    const float extreme[] = {-2.f, -0.f, 0.f, 1.f, 2.f, std::numeric_limits<float>::infinity(),
                             -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()};
    std::vector<float> rgb(n*3);
    std::vector<uint32_t> rgba(n*4, 0xdeadbeefu);
    for (uint32_t i=0; i<n; ++i) {
        if (i < 65535) {
            const float half = float((double(i)+0.5) / 65535.0);
            rgb[3*i] = std::nextafter(half, 0.f);
            rgb[3*i+1] = half;
            rgb[3*i+2] = std::nextafter(half, 1.f);
        } else {
            for (uint32_t c=0; c<3; ++c) rgb[3*i+c] = extreme[(i+c)%8];
        }
        rgba[4*i+3] = 0x7fc00000u + i;
    }
    std::string error;
    auto input = gpu->upload(rgb.data(), rgb.size()*4, error);
    auto packed = gpu->alloc(size_t(n)*8, error);
    auto* codes = spk::gpu::ofx_code_table(gpu,error);
    require(input && packed && codes, error);
    const uint32_t layout[] = {n,w,w};
    require(gpu->dispatch("spk_to_rgba16", {Arg::buf(input), Arg::inline_bytes(layout,3),
            Arg::buf(packed)}, n, error), error);
    for (uint32_t flip : {0u,1u}) {
        std::vector<uint32_t> a(rgba.size()), b(rgba.size());
        for (uint32_t mode : {0u,2u}) {
            auto result = gpu->upload(rgba.data(), rgba.size()*4, error);
            const uint32_t meta[] = {w,h,w,w,h,flip,mode};
            require(result && gpu->dispatch("spk_ofx_present", {Arg::buf(mode ? input : packed),
                    Arg::inline_bytes(meta,7), Arg::buf(codes), Arg::buf(result)}, n, error), error);
            require(gpu->read(result.get(), 0, mode ? b.data() : a.data(), rgba.size()*4, error), error);
        }
        require(a==b, "fused quantization changed float output bits");
        for (uint32_t i=0; i<n; ++i) require(b[4*i+3]==rgba[4*i+3], "alpha bits changed");
    }
    std::printf("OFX output: 65535 rounding thresholds, both orientations, extreme values and alpha passed\n");
}
}  // namespace

int main(int argc, char** argv) try {
    require(argc == 2, "expected resource directory");
    std::string error;
    std::unique_ptr<Gpu> gpu(Gpu::create_vulkan(std::string(argv[1])+"/vulkan",error));
    require(bool(gpu),error);
    if (!spk::gpu::ofx_tiled_fir(gpu.get())) {
        std::puts("Requires the enabled CUDA-Vulkan path");
        return 77;
    }
    check_preview_pool(gpu.get());
    check_spectral(gpu.get());
    check_fir(gpu.get());
    check_mixtures(gpu.get());
    check_quantization(gpu.get());
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "OFX GPU regression: %s\n", e.what());
    return 1;
}
