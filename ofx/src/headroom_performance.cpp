// Opt-in 4K preview/full adapter measurement. Not a Resolve export benchmark.
#include "engine_bridge.hpp"
#include "ofx_timing.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace spektralab::ofx;
int main(int argc,char** argv) try {
    if (argc < 3) throw std::runtime_error(
        "usage: headroom_performance <resources> <4K_GBR32F_photo> [--stock-defaults] "
        "[--dwg] [--grading] [--prepared-rgba|--prepared-rgb] [--verify] [--iterations COUNT] [--full-only] "
        "[--edit exposure|print|filter|film] [--desktop-srgb]");
    std::string edit;
    bool desktop_scan = false;
    bool defaults = false, verify = false, dwg = false, grading = false, full_only = false;
    unsigned iterations = 6;
    uint32_t channels = 0;
    for (int i = 3; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--edit" && i + 1 < argc) {
            edit = argv[++i];
            if (edit != "exposure" && edit != "print" && edit != "filter" && edit != "film")
                throw std::runtime_error("unknown edit");
        }
        else if (option == "--desktop-srgb") desktop_scan = true;
        else if (option == "--stock-defaults") defaults = true;
        else if (option == "--dwg") dwg = true; // supply DI-encoded samples
        else if (option == "--grading") grading = true;
        else if (option == "--full-only") full_only = true;
        else if (option == "--iterations" && i + 1 < argc) {
            const std::string count = argv[++i];
            size_t parsed = 0;
            const auto value = std::stoul(count, &parsed);
            if (parsed != count.size() || value == 0 || value > 10000)
                throw std::runtime_error("iterations must be an integer from 1 to 10000");
            iterations = unsigned(value);
        }
        else if (option == "--prepared-rgba") channels = 4;
        else if (option == "--prepared-rgb") channels = 3;
        else if (option == "--verify") verify = true;
        else throw std::runtime_error("unknown benchmark option: " + option);
    }
    constexpr uint32_t w=3840,h=2160; const size_t n=size_t(w)*h;
    std::vector<float> planar(n*3),input(n*4),output(n*4);
    std::ifstream f(argv[2],std::ios::binary); f.read(reinterpret_cast<char*>(planar.data()),planar.size()*4);
    if(size_t(f.gcount())!=planar.size()*4) throw std::runtime_error("short 4K planar photo");
    for(size_t i=0;i<n;++i) {input[i*4]=planar[n*2+i];input[i*4+1]=planar[i];input[i*4+2]=planar[n+i];input[i*4+3]=1;}
    std::vector<float>().swap(planar);
    std::vector<const float*> inrows(h);std::vector<float*> outrows(h);
    for(uint32_t y=0;y<h;++y) {inrows[y]=input.data()+size_t(y)*w*4;outrows[y]=output.data()+size_t(y)*w*4;}
    Renderer renderer;RenderSettings settings;
    if (desktop_scan && grading) throw std::runtime_error("select one scan mode");
    settings.scan = grading ? ScanMode::Grading : desktop_scan ? ScanMode::DesktopSRGB : ScanMode::FollowWorking;
    if (dwg) settings.working_color_space = kDwg;
    settings.halation_active = defaults;
    std::vector<float> prepared;
    std::vector<uint64_t> row_hashes;
    PackedInputKey input_key;
    std::cout<<"iteration,quality,float,bridge_ms,engine_ms,output_ms,total_ms,engine_w,engine_h,cache_hit,input_ms,open_ms,fingerprint";
    if (!edit.empty()) std::cout << ",edit,negative_cached";
    std::cout << '\n';
    for(unsigned iteration=0;iteration<iterations;++iteration) for(auto quality:{RenderQuality::Full,RenderQuality::Preview}) for(bool floating:{false,true}) {
        if (full_only && quality == RenderQuality::Preview) continue;
        if (floating && (dwg || grading)) continue;
        settings.float_output=floating;
        // Edits stay on one frame and one precision. Render a single full
        // frame after the drag to check that preview cannot leak into it.
        if (!edit.empty()) {
            if (floating || (!full_only && (quality == RenderQuality::Full) != (iteration + 1 == iterations)))
                continue;
            const unsigned step = !full_only && iteration && iteration + 1 == iterations
                                ? iteration - 1 : iteration;
            const double value = double(step % 21) / 20.0;
            if (edit == "exposure") settings.exposure_compensation_ev = value;
            if (edit == "print") settings.print_exposure = 1.0 + value;
            if (edit == "filter") settings.y_filter_shift = value;
            if (edit == "film") settings.film_stock = step % 2 ? "kodak_ektar_100" : "kodak_portra_400";
        }
        const double time = edit.empty() ? iteration*(full_only?2:4)+(quality==RenderQuality::Preview?2:0)+(floating?1:0) : 0;
        RenderStats stats;
        diagnostics::CallbackTiming timing(time);
        timing.effect_lock_acquired();
        auto begin=std::chrono::steady_clock::now();
        uint64_t hash = 0;
        bool opaque = false;
        if (channels) {
            prepared.resize(n * channels);
            hash = hash_ofx_rows(inrows.data(), w, h, prepared.data(), row_hashes, channels == 3,
                                 &opaque, &input_key, time);
        }
        auto submit = std::chrono::steady_clock::now();
        auto view=renderer.render_view(channels ? prepared.data() : input.data(),w,h,time,argv[1],settings,
                                      &stats,nullptr,quality,channels ? &hash : nullptr,false,channels ? channels : 4);
        auto convert=std::chrono::steady_clock::now();
        convert_ofx_output_view(outrows.data(),view,inrows.data(),w,h,opaque);
        auto end=std::chrono::steady_clock::now();
        auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
        timing.finish(w, h, quality, ms(begin,submit), ms(convert,end), stats,
                      1, 0, quality==RenderQuality::Preview, false, true, 1, 1);
        uint64_t fingerprint = 0;
        if (verify) {
            const auto* data = reinterpret_cast<const unsigned char*>(output.data());
            fingerprint = 14695981039346656037ULL;
            for (size_t i = 0; i < output.size() * sizeof(float); ++i)
                fingerprint = (fingerprint ^ data[i]) * 1099511628211ULL;
        }
        std::cout<<iteration<<','<<(quality==RenderQuality::Full?"full":"preview")<<','<<settings.uses_float_output()<<','<<std::fixed<<std::setprecision(6)<<stats.total_ms<<','<<stats.elapsed_ms<<','<<ms(convert,end)<<','<<ms(begin,end)<<','<<view.width<<','<<view.height<<','<<stats.result_cache_hit<<','<<ms(begin,submit)<<','<<stats.open_ms<<','<<fingerprint;
        if (!edit.empty()) std::cout << ',' << edit << ',' << stats.negative_was_cached;
        std::cout << '\n';
    }
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
