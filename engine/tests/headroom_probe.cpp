// Numerical loss localisation, not a speed benchmark or a Python parity gate.
#include "pipeline/pipeline.hpp"
#include "pipeline/headroom_diagnostic.hpp"
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
using namespace spk;
int main(int argc, char** argv) try {
    if (argc != 2 && argc != 5) throw std::runtime_error("usage: spk_headroom_probe <resources> [width height sRGB.rgb24]");
    const std::string res = argv[1]; std::string error;
    auto check = [&](bool ok) { if (!ok) throw std::runtime_error(error); };
    Blob blob; check(blob.open(res + "/spektrafilm_constants.bin", error));
    Colour colour; check(colour.init(blob, error));
    std::ifstream filters(res + "/neutral_print_filters.json"); std::stringstream text; text << filters.rdbuf();
    Json neutral; check(Json::parse(text.str(), neutral, error));
    std::unique_ptr<gpu::Gpu> gpu(gpu::Gpu::create_vulkan(res + "/vulkan", error)); check(bool(gpu));
    const uint32_t w = argc == 5 ? uint32_t(std::stoul(argv[2])) : 64 * 64;
    const uint32_t h = argc == 5 ? uint32_t(std::stoul(argv[3])) : 64;
    if (!w || !h || uint64_t(w)*h > 100000000) throw std::runtime_error("invalid chart/photo dimensions");
    std::vector<float> input(size_t(w) * h * 3);
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
        const uint32_t patch = x / 64;
        float v = patch < 45 ? 0.18f * std::exp2(float(int(patch) - 24)) :
                  patch < 53 ? float(patch - 45) * 1e-7f : std::exp2(float(int(patch) - 56));
        for (uint32_t c = 0; c < 3; ++c)
            input[(size_t(y) * w + x) * 3 + c] = patch >= 53 && c != patch % 3 ? v * 0.03f : v;
    }
    if (argc == 5) {
        std::vector<unsigned char> encoded(input.size());
        std::ifstream photo(argv[4], std::ios::binary);
        photo.read(reinterpret_cast<char*>(encoded.data()), encoded.size());
        if (size_t(photo.gcount()) != encoded.size()) throw std::runtime_error("short photo RGB24 input");
        Mat3 matrix; check(colour.matrix_RGB_to_RGB("sRGB", "ITU-R BT.2020", "CAT02", matrix, error));
        for (size_t i=0;i<input.size();i+=3) {
            double rgb[3], transformed[3];
            for(size_t c=0;c<3;++c) rgb[c]=colour.cctf_decode(encoded[i+c]/255.0,"sRGB");
            matrix.apply(rgb,transformed);
            for(size_t c=0;c<3;++c) input[i+c]=float(transformed[c]);
        }
    }
    SetupCache cache;
    for (int mode = 0; mode < 3; ++mode) {
        std::cout << "mode " << mode << "\n";
        Params p; check(init_params(res, "kodak_portra_400", "kodak_portra_endura", neutral, p, error));
        p.io.input_color_space = p.io.output_color_space = "ITU-R BT.2020";
        p.io.input_cctf_decoding = p.io.output_cctf_encoding = false;
        p.camera.auto_exposure = false;
        p.film_render.grain.active = p.film_render.grain.sublayers_active = false;
        p.film_render.halation.active = false; p.print_render.glare.active = false;
        if (mode == 1) p.io.output_gamut_compress.lightness_compression_active = false;
        if (mode == 2) p.io.output_gamut_compress.algorithm = "off";
        check(digest(p, neutral, error));
        Pipeline pipeline(gpu.get(), &colour, &blob, &cache); check(pipeline.build(p, error));
        pipeline.set_source_long_edge(w, w);
        gpu->begin_frame();
        Image source, negative, output; source.w = w; source.h = h;
        source.buf = gpu->upload(input.data(), input.size() * sizeof(float), error); check(bool(source.buf));
        check(headroom_diagnostic(gpu.get(), source, "input", "linear_RGB", error));
        check(pipeline.run_film(source, negative, nullptr, error));
        check(headroom_diagnostic(gpu.get(), negative, "negative", "CMY_density", error));
        check(pipeline.run_print(negative, output, nullptr, error));
        check(headroom_diagnostic(gpu.get(), output, "before_materialise", "linear_RGB", error));
        std::vector<float> before(output.elements());
        check(gpu->read(output.buf.get(), 0, before.data(), output.bytes(), error));
        // The current OFX path: real shader, then RGB16 -> float32.
        auto rgba = gpu->alloc(size_t(w) * h * 8, error); check(bool(rgba));
        const uint32_t meta[3] = {w*h, w, w};
        check(gpu->dispatch("spk_to_rgba16", {gpu::Arg::buf(output.buf),
            gpu::Arg::inline_bytes(meta, 3), gpu::Arg::buf(rgba)}, size_t(w)*h, error));
        std::vector<uint16_t> old(size_t(w)*h*4);
        check(gpu->read(rgba.get(), 0, old.data(), old.size()*2, error));
        for (size_t i=0; i<size_t(w)*h; ++i) for(size_t c=0;c<3;++c) before[i*3+c]=old[i*4+c]/65535.0f;
        Image legacy; legacy.w=w; legacy.h=h;
        legacy.buf=gpu->upload(before.data(), before.size()*sizeof(float), error); check(bool(legacy.buf));
        check(headroom_diagnostic(gpu.get(), legacy, "legacy_ofx", "linear_RGB", error));
        gpu->end_frame();
    }
    return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
