// Direct GPU comparisons for the Windows OFX paths. Test both kernels against
// the original separate passes on the same device, including rounding and guards.
#include "gpu/ofx_exchange.hpp"
#include "pipeline/blur.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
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
    check_fir(gpu.get());
    check_mixtures(gpu.get());
    check_quantization(gpu.get());
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "OFX GPU regression: %s\n", e.what());
    return 1;
}
