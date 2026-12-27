// CPU-only pixel/layout regression and A/B for the real OFX output helpers.
#include "engine_bridge.hpp"
#include "ui_language.hpp"
#include <cmath>
#include <limits>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace spektralab::ofx;
using Clock = std::chrono::steady_clock;

// Frozen two-pass preview path: bilinear into RGBA16, then float conversion.
// This also resamples alpha, which the final conversion must ignore.
std::vector<uint16_t> legacy_resize(const RenderView& src, uint32_t w, uint32_t h) {
    std::vector<uint16_t> result(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y) {
        const double py = std::max(0.0, std::min((y + 0.5) * src.height / h - 0.5,
                                              double(src.height - 1)));
        const uint32_t y0 = uint32_t(py), y1 = std::min(y0 + 1, src.height - 1);
        const float wy = float(py - y0);
        for (uint32_t x = 0; x < w; ++x) {
            const double px = std::max(0.0, std::min((x + 0.5) * src.width / w - 0.5,
                                                  double(src.width - 1)));
            const uint32_t x0 = uint32_t(px), x1 = std::min(x0 + 1, src.width - 1);
            const float wx = float(px - x0);
            for (uint32_t c = 0; c < 4; ++c) {
                auto at = [&](uint32_t xx, uint32_t yy) {
                    return float(src.rgba16[(size_t(yy) * src.row_stride_px + xx) * 4 + c]);
                };
                const float a = at(x0, y0) + wx * (at(x1, y0) - at(x0, y0));
                const float b = at(x0, y1) + wx * (at(x1, y1) - at(x0, y1));
                result[(size_t(y) * w + x) * 4 + c] = uint16_t(a + wy * (b - a) + 0.5f);
            }
        }
    }
    return result;
}

void check(uint32_t sw, uint32_t sh, uint32_t w, uint32_t h, bool opaque = false) {
    const uint32_t source_stride = sw + 3;
    const size_t host_stride = size_t(w) * 4 + 11;
    std::vector<uint16_t> source(size_t(source_stride) * sh * 4, 54321);
    for (uint32_t y = 0; y < sh; ++y) for (uint32_t x = 0; x < sw; ++x)
        for (uint32_t c = 0; c < 4; ++c)
            source[(size_t(y) * source_stride + x) * 4 + c] =
                uint16_t((x * 7919u + y * 173u + c * 32749u) & 65535u);
    RenderView view{source.data(), sw, sh, source_stride};
    std::vector<float> original(host_stride * h, -99.0f);
    std::vector<float> actual(host_stride * h, -77.0f), expected = actual;
    std::vector<const float*> inputs(h);
    std::vector<float*> outputs(h), references(h);
    for (uint32_t y = 0; y < h; ++y) {
        // Input and output have opposite physical orientation and padded rows.
        inputs[y] = original.data() + size_t(y) * host_stride;
        outputs[y] = actual.data() + size_t(h - 1 - y) * host_stride;
        references[y] = expected.data() + size_t(h - 1 - y) * host_stride;
        for (uint32_t x = 0; x < w; ++x)
            original[size_t(y) * host_stride + x * 4 + 3] = opaque ? 1.0f : float((x + 3 * y) % 23) / 7.0f - 0.5f;
    }
    const auto resized = legacy_resize(view, w, h);
    // Independent scalar reference, including the original division/rounding.
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
        for (unsigned c = 0; c < 3; ++c)
            references[y][4*x+c] = resized[(size_t(y)*w+x)*4+c] / 65535.0f;
        references[y][4*x+3] = inputs[y][4*x+3];
    }
    convert_ofx_output_view(outputs.data(), view, inputs.data(), w, h, opaque);
    if (std::memcmp(actual.data(), expected.data(), expected.size() * sizeof(float)))
        throw std::runtime_error("fused preview changed RGB/alpha or row padding");
}

void check_full_output(bool floating) {
    constexpr uint32_t width = 1920, height = 1080;
    const size_t pixels = size_t(width) * height;
    std::vector<uint16_t> codes(pixels * 4);
    std::vector<float> rgb(pixels * 3), original(pixels * 4), output(pixels * 4);
    std::vector<const float*> input_rows(height);
    std::vector<float*> output_rows(height);
    const uint32_t bits[] = {0x80000000u, 0x00000001u, 0xbf000000u, 0x40000000u,
                             0x7f7fffffu, 0x7fc05abcu, 0x7f800000u, 0xff800000u};
    for (size_t i = 0; i < pixels; ++i) {
        for (unsigned c = 0; c < 3; ++c) {
            codes[4*i+c] = uint16_t(i + 997*c);
            std::memcpy(&rgb[3*i+c], &bits[(i+c)%8], sizeof(float));
        }
        std::memcpy(&original[4*i+3], &bits[i%8], sizeof(float));
    }
    for (uint32_t y = 0; y < height; ++y) {
        const size_t row = size_t(y) * width * 4;
        input_rows[y] = original.data() + row;
        output_rows[y] = (y % 2 ? original.data() : output.data()) + row;
    }
    RenderView view{floating ? nullptr : codes.data(), width, height, width};
    if (floating) view.rgb32 = rgb.data();
    convert_ofx_output_view(output_rows.data(), view, input_rows.data(), width, height);
    for (size_t i = 0; i < pixels; ++i) {
        const float* dst = output_rows[i/width] + 4*(i%width);
        for (unsigned c = 0; c < 3; ++c) {
            const float src = rgb[3*i+c];
            const float expected = floating ? (std::isfinite(src) ? src : 0.0f) : codes[4*i+c] / 65535.0f;
            if (std::memcmp(dst+c, &expected, sizeof(float)))
                throw std::runtime_error("full output RGB bit mismatch");
        }
        if (std::memcmp(dst+3, &bits[i%8], sizeof(float)))
            throw std::runtime_error("full output changed alpha bits");
    }
}

int main() {
    try {
        // Odd-width, reversed rows exercise all vector lanes and the scalar
        // tail. The RGBA hash still includes the source alpha.
        const float low[] = {-0.0f, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
        const float high[] = {21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40};
        const float* rows[] = {high, low};
        std::vector<uint64_t> hashes;
        float packed[32] = {};
        packed[0] = packed[31] = 91.f;
        const auto original_hash = hash_ofx_rows(rows, 5, 2, nullptr, hashes);
        if (hash_ofx_rows(rows, 5, 2, packed + 1, hashes, true) != original_hash ||
            packed[0] != 91.f || packed[31] != 91.f)
            throw std::runtime_error("packed input changed the source key or wrote past RGB storage");
        for (size_t row = 0; row < 2; ++row)
            for (size_t x = 0; x < 5; ++x)
                if (std::memcmp(packed + 1 + row * 15 + x * 3, rows[row] + x * 4, 3 * sizeof(float)))
                    throw std::runtime_error("packed input changed RGB bits");
        // A single non-opaque alpha in any SIMD lane or scalar tail must
        // keep the original alpha, including values one ULP below 1.
        float rgba[40];
        std::fill_n(rgba, 40, 1.0f);
        const float* alpha_rows[] = {rgba + 20, rgba};
        const auto staged = spektralab::ofx::staged_rgb_hash(alpha_rows, 5, 2, hashes);
        for (int k=0; k<40; ++k) {
            rgba[k] = -0.0f;
            const auto key = spektralab::ofx::staged_rgb_hash(alpha_rows, 5, 2, hashes);
            if ((key == staged) != (k%4 == 3))
                throw std::runtime_error("staged RGB key ignored colour or included alpha");
            rgba[k] = 1.0f;
        }
        for (int pixel = -1; pixel < 10; ++pixel) {
            if (pixel >= 0) rgba[4*pixel+3] = std::nextafter(1.0f, 0.0f);
            bool opaque = false;
            hash_ofx_rows(alpha_rows, 5, 2, packed + 1, hashes, true, &opaque);
            if (opaque != (pixel < 0)) throw std::runtime_error("incorrect packed alpha classification");
            if (pixel >= 0) rgba[4*pixel+3] = 1.0f;
        }
        // Reuse must not hide edits upstream of the OFX at the same time.
        PackedInputKey key;
        auto check_repack = [&]() {
            bool opaque = false, expected_opaque = false;
            float expected[30];
            const auto reference = hash_ofx_rows(alpha_rows, 5, 2, expected, hashes, true, &expected_opaque);
            const auto actual = hash_ofx_rows(alpha_rows, 5, 2, packed + 1, hashes, true, &opaque, &key, 42);
            if (reference != actual || opaque != expected_opaque ||
                std::memcmp(expected, packed + 1, sizeof(expected)))
                throw std::runtime_error("stale same-time RGB or alpha");
        };
        check_repack();
        check_repack();
        for (auto& component : rgba) {
            component = -0.0f;
            check_repack();
            component = 1.0f;
            check_repack();
        }
        using namespace spektralab::ofx::ui;
        if (render_info("cuda-vulkan", true).find("SpektraLab OFX 0.27\n") != 0 ||
            render_info("cpu", false).find("SpektraLab OFX 0.27\n") != 0 ||
            render_info("cuda-vulkan", true).find(u8"显存直传") == std::string::npos ||
            render_info("cuda-staged", false).find("host memory") == std::string::npos ||
            render_info("cpu", true).find(u8"主存") == std::string::npos ||
            render_info(nullptr, false).find("No completed") == std::string::npos)
            throw std::runtime_error("missing render diagnostics");
        if (!chinese_preferences("<Language>zh_CN</Language>", false) ||
            !chinese_preferences("<Language>Chinese (Traditional)</Language>", false) ||
            !chinese_preferences("<Language>auto</Language>", true) ||
            chinese_preferences("<Language>auto</Language>", false) ||
            chinese_preferences("<Language>en</Language>", true) ||
            chinese_preferences("<Language>ja</Language>", true) ||
            chinese_preferences("<Language>unknown</Language>", true) ||
            chinese_preferences("<Language>zh", true))
            throw std::runtime_error("Resolve UI language selection failed");
        check(1, 1, 1, 1);
        check(1, 1, 13, 9);
        check(1, 7, 9, 23);
        check(7, 1, 23, 9);
        check(5, 3, 17, 11);
        check(17, 11, 17, 11);
        check(43, 31, 17, 9);
        check(960, 540, 1920, 1080);
        check(960, 540, 3840, 2160, true);
        check(960, 506, 5120, 2700);
        check_full_output(false);
        check_full_output(true);
        struct Size { uint32_t width, height; };
        for (const Size size : {Size{4,3}, Size{11,7}, Size{2,1}, Size{1,601}, Size{1921,1080}}) {
            const uint32_t sw = 4, sh = 3, w = size.width, h = size.height;
            const size_t stride = 7, host = w*4+5;
            std::vector<float> src(stride*sh*3, -777), input(host*h, -333), out(host*h, -888);
            const float values[] = {-2, -1e-7f, 0, 1e-8f, 0.18f, 1, 1.001f, 16, 4096,
                std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
            for (uint32_t y=0;y<sh;++y) for(uint32_t x=0;x<sw;++x) for(uint32_t c=0;c<3;++c)
                src[(size_t(y)*stride+x)*3+c] = values[(y*sw+x+c)%(sizeof values/sizeof *values)];
            RenderView view; view.rgb32=src.data(); view.width=sw; view.height=sh; view.row_stride_px=uint32_t(stride);
            std::vector<const float*> inrows(h); std::vector<float*> outrows(h);
            for(uint32_t y=0;y<h;++y) {
                inrows[y]=input.data()+size_t(y)*host; outrows[y]=out.data()+size_t(h-1-y)*host;
                for(uint32_t x=0;x<w;++x) input[size_t(y)*host+x*4+3]=float(x+y)/3-2;
            }
            convert_ofx_output_view(outrows.data(),view,inrows.data(),w,h);
            for(uint32_t y=0;y<h;++y) for(uint32_t x=0;x<w;++x) {
                double py=std::max(0.0,std::min((y+0.5)*sh/h-0.5,double(sh-1)));
                double px=std::max(0.0,std::min((x+0.5)*sw/w-0.5,double(sw-1)));
                uint32_t x0=uint32_t(px),y0=uint32_t(py),x1=std::min(x0+1,sw-1),y1=std::min(y0+1,sh-1);
                float wx=float(px-x0),wy=float(py-y0);
                for(uint32_t c=0;c<3;++c) {
                    auto v=[&](uint32_t xx,uint32_t yy) {float a=src[(size_t(yy)*stride+xx)*3+c];return std::isfinite(a)?double(a):0.0;};
                    const double expected=(v(x0,y0)*(1.0-wx)+v(x1,y0)*wx)*(1.0-wy)+(v(x0,y1)*(1.0-wx)+v(x1,y1)*wx)*wy;
                    if(outrows[y][x*4+c]!=float(expected)) throw std::runtime_error("float output clipped/rounded/interpolated incorrectly");
                }
                if(outrows[y][x*4+3]!=inrows[y][x*4+3]) throw std::runtime_error("float alpha changed");
            }
            for(uint32_t y=0;y<h;++y) for(size_t i=w*4;i<host;++i)
                if(out[size_t(y)*host+i]!=-888) throw std::runtime_error("float output wrote row padding");
        }
        std::cout << "OFX output probe OK: 10 layouts, exact RGB/alpha, padded/reversed rows\n";
        std::cout << "Float output OK: negative/near-black/superwhite/nonfinite, full/preview, alpha/padding/orientation; UI language cases OK\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "OFX output probe FAILED: " << e.what() << '\n';
        return 1;
    }
}
