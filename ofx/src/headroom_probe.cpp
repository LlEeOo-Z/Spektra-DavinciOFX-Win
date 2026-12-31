#include "engine_bridge.hpp"
#include "spektrafilm/spk_engine.h"
#include "core/json.hpp"
#include "gpu/gpu.hpp"
#include "pipeline/float_result.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>
using namespace spektralab::ofx;
void require(bool b, const char* message) { if(!b) throw std::runtime_error(message); }
std::vector<float> pixels(const RenderView& v) {
    std::vector<float> p(size_t(v.width)*v.height*3);
    for(uint32_t y=0;y<v.height;++y) for(uint32_t x=0;x<v.width;++x) for(uint32_t c=0;c<3;++c)
        p[(size_t(y)*v.width+x)*3+c]=v.rgb32?v.rgb32[(size_t(y)*v.row_stride_px+x)*3+c]:v.rgba16[(size_t(y)*v.row_stride_px+x)*4+c]/65535.0f;
    return p;
}
int main(int argc,char** argv) try {
    require(argc==2,"usage: spektralab_ofx_headroom_probe <resources>");
    std::string error;
    // Exercise the actual output storage interface with IEEE exceptional and
    // out-of-range values, independently of what the measured paper can emit.
    const float injected[]={-16,-1e-8f,0,1e-8f,0.5f,1,1.001f,16,
        std::numeric_limits<float>::max(),std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),-std::numeric_limits<float>::infinity()};
    spk_float_result held{};
    {
        std::unique_ptr<spk::gpu::Gpu> gpu(spk::gpu::Gpu::create_vulkan(std::string(argv[1])+"/vulkan",error));
        require(bool(gpu),error.c_str());
        auto source=gpu->upload(injected,sizeof injected,error); require(bool(source),error.c_str());
        spk::Image image; image.buf=source;image.w=4;image.h=1;
        require(spk::materialise_float(gpu.get(),image,&held,error),error.c_str());
        for(int i=0;i<8;++i) { spk_float_result other{};require(spk::materialise_float(gpu.get(),image,&other,error)&&other.owner!=held.owner,"active host result reused");spk_float_result_free(&other); }
        require(std::memcmp(held.rgb,injected,sizeof injected)==0,"float storage lost IEEE values");
    }
    require(std::memcmp(held.rgb,injected,sizeof injected)==0,"result changed after GPU destruction");
    spk_float_result_free(&held);

    constexpr uint32_t w=4096,h=64;
    std::vector<float> input(size_t(w)*h*4);
    for(uint32_t y=0;y<h;++y) for(uint32_t x=0;x<w;++x) {
        uint32_t patch=x/64;
        float value=patch<45?0.18f*std::exp2(float(int(patch)-24)):patch<53?float(patch-45)*1e-7f:std::exp2(float(int(patch)-56));
        for(uint32_t c=0;c<3;++c) input[(size_t(y)*w+x)*4+c]=patch>=53&&c!=patch%3?value*0.03f:value;
        input[(size_t(y)*w+x)*4+3]=float((x+y)%13)/7;
    }
    Renderer renderer; RenderSettings settings; settings.halation_active=false;
    RenderStats stats;
    auto old=pixels(renderer.render_view(input.data(),w,h,0,argv[1],settings,&stats));
    settings.float_output=std::getenv("SPK_HEADROOM_EXPECT_LEGACY")==nullptr;
    auto view=renderer.render_view(input.data(),w,h,0,argv[1],settings,&stats);
    auto now=pixels(view);
    require(*std::min_element(now.begin(),now.end())<0,"regression: output still clips negative RGB");
    require(stats.negative_was_cached&&stats.reprint&&!stats.result_cache_hit,"precision change must reuse negative but invalidate completed result");
    double max_error=0; size_t clipped=0;
    for(size_t i=0;i<now.size();++i) {
        if(now[i]<0||now[i]>1) { ++clipped;continue; }
        max_error=std::max(max_error,std::abs(double(now[i])-old[i]));
    }
    require(max_error<=0.5/65535.0+std::numeric_limits<float>::epsilon(),"in-range legacy/float mismatch exceeds quantisation plus float32 rounding");
    auto sample=[&](const std::vector<float>& p,int ev,int c) { return p[(size_t(h/2)*w+(ev+24)*64+32)*3+c]; };
    bool lost=false,preserved=false;
    for(int ev=-9;ev<11;++ev) {
        bool same_old=true,same_new=true;
        for(int c=0;c<3;++c) {same_old &=sample(old,ev,c)==sample(old,ev+1,c);same_new &=sample(now,ev,c)==sample(now,ev+1,c);}
        lost|=same_old&&!same_new; preserved|=!same_new;
    }
    require(lost&&preserved,"no complete-pipeline adjacent gray step improved");
    renderer.render_view(input.data(),w,h,0,argv[1],settings,&stats);
    require(stats.result_cache_hit,"float completed cache missed");
    settings.float_output=false;
    settings.highlight_extension_ev=1.5;
    auto extended=renderer.render_view(input.data(),w,h,0,argv[1],settings,&stats);
    require(extended.rgb32&&stats.negative_was_cached&&stats.invalidated=="print",
            "highlight edit must reuse the negative and preserve float output");
    auto lifted=pixels(extended);
    for(size_t i=0;i<now.size();i+=3) {
        double y=0.262700212*now[i]+0.677998072*now[i+1]+0.059301716*now[i+2];
        double t=std::clamp((y-0.36)/0.54,0.0,1.0);
        double gain=std::exp2(1.5*t*t*(3-2*t));
        for(size_t c=0;c<3;++c) {
            if(y<0.35) require(now[i+c]==lifted[i+c],"low tones changed");
            require(std::abs(lifted[i+c]-now[i+c]*gain)<1e-5,"incorrect highlight gain or colour shift");
        }
    }
    require(sample(lifted,4,1)>1 && sample(lifted,4,1)>sample(lifted,3,1),
            "bright grey steps clipped or merged");
    settings.highlight_extension_ev=0;
    settings.float_output=true;
    require(pixels(renderer.render_view(input.data(),w,h,0,argv[1],settings,&stats))==now,
            "highlight reset did not restore the original scan");
    settings.print_exposure=1.1;
    renderer.render_view(input.data(),w,h,0,argv[1],settings,&stats);
    require(stats.negative_was_cached&&stats.invalidated=="print","float print edit lost negative cache");
    settings.exposure_compensation_ev=0.1;
    renderer.render_view(input.data(),w,h,0,argv[1],settings,&stats);
    require(!stats.negative_was_cached&&stats.invalidated=="shoot","float camera edit retained stale negative");
    input[0]+=0.001f;
    renderer.render_view(input.data(),w,h,1,argv[1],settings,&stats);
    require(stats.replaced_frame&&!stats.result_cache_hit,"float replacement frame reused stale result");
    Renderer reversed; std::vector<float> bottom(input.size());
    for(uint32_t y=0;y<h;++y) std::copy_n(input.data()+size_t(y)*w*4,w*4,bottom.data()+size_t(h-1-y)*w*4);
    auto top=pixels(renderer.render_view(input.data(),w,h,1,argv[1],settings,&stats));
    auto flip=pixels(reversed.render_view(bottom.data(),w,h,1,argv[1],settings,&stats,nullptr,RenderQuality::Full,nullptr,true));
    require(top==flip,"float bottom-up input differs");
    auto preview=renderer.render_view(input.data(),w,h,1,argv[1],settings,&stats,nullptr,RenderQuality::Preview);
    require(preview.rgb32&&preview.width==960&&preview.height>0,"float native preview did not use live tier");

    // C result remains valid across subsequent renders, session destruction,
    // and engine destruction, then supports an idempotent free.
    auto* engine=spk_engine_create(argv[1],nullptr); require(engine,"C engine create failed");
    spk_image image{};image.data=input.data();image.width=w;image.height=h;image.channels=4;
    const std::string params=R"({"input_color_space":"ITU-R BT.2020","output_color_space":"ITU-R BT.2020","output_cctf_encoding":false,"auto_exposure":false,"grain_active":false,"grain_sublayers_active":false,"glare_active":false,"halation_active":false})";
    auto* session=spk_open(engine,&image,params.c_str(),nullptr);
    require(session,"C session create failed");
    spk_float_result first{},second{};
    require(spk_render_float(session,"full",&first)==SPK_OK,"C float render failed");
    std::vector<float> snapshot(first.rgb,first.rgb+size_t(w)*h*3);
    require(spk_reprint_float(session,"full",&second)==SPK_OK&&second.negative_was_cached,"C float reprint failed");
    require(first.owner!=second.owner&&std::equal(snapshot.begin(),snapshot.end(),first.rgb),"C output reused active storage");
    spk_float_result_free(&second);

    // A manual EV edit must invalidate both negatives without rebuilding the
    // stock tables. Compare each tier to a fresh pipeline, including return to 0.
    auto allocations = [&]() {
        spk::Json report;
        require(spk::Json::parse(spk_memory_report(engine), report, error), "invalid memory report");
        double count = report.path("pool.audit.persistent_allocations").as_double(-1);
        require(count > 0, "missing persistent allocation counter");
        return count;
    };
    require(spk_render_float(session,"live",&second)==SPK_OK,"live priming failed");
    spk_float_result_free(&second);
    // Count after both tiers are primed. The first downscale can allocate
    // persistent storage for its image or negative, independently of printing.
    const auto initial_tables = allocations();
    require(spk_reprint_float(session,"full",&second)==SPK_OK && second.negative_was_cached,
            "full tier missing after live render");
    spk_float_result_free(&second);
    require(allocations()==initial_tables, "unchanged print reallocated persistent tables");
    for (const char* ev : {"-1.25", "0.75", "0"}) {
        std::string field = std::string(R"("exposure_compensation_ev":)") + ev;
        auto before = allocations();
        char* reply = nullptr;
        const bool ask_for_reply = std::strcmp(ev, "0.75") == 0;
        require(spk_set_params(session, ("{" + field + "}").c_str(),
                               ask_for_reply ? &reply : nullptr)==SPK_OK, "EV edit failed");
        if (ask_for_reply) {
            spk::Json parsed;
            const bool valid = reply && spk::Json::parse(reply, parsed, error);
            spk_string_free(reply);
            require(valid && parsed.at("invalidated").as_string()=="shoot" &&
                    parsed.path("params.exposure_compensation_ev").as_double()==0.75,
                    "manual EV reply lost invalidation layer or value");
        }
        require(allocations()==before, "manual EV rebuilt persistent pipeline tables");
        auto fresh = params.substr(0,params.size()-1) + "," + field + "}";
        auto* reference = spk_open(engine,&image,fresh.c_str(),nullptr);
        require(reference, "EV reference open failed");
        for (const char* tier : {"live", "full"}) {
            spk_float_result edited{}, expected{};
            require(spk_reprint_float(session,tier,&edited)==SPK_OK && !edited.negative_was_cached,
                    "EV reused stale negative");
            require(spk_render_float(reference,tier,&expected)==SPK_OK, "EV reference failed");
            require(edited.width==expected.width && edited.height==expected.height &&
                    !std::memcmp(edited.rgb,expected.rgb,size_t(edited.width)*edited.height*3*sizeof(float)),
                    "EV edit differs from fresh pipeline");
            spk_float_result_free(&edited);
            spk_float_result_free(&expected);
        }
        spk_session_release(reference);
    }
    spk_session_release(session);spk_engine_destroy(engine);
    require(std::equal(snapshot.begin(),snapshot.end(),first.rgb),"C float result depends on engine lifetime");
    spk_float_result_free(&first);spk_float_result_free(&first);
    require(!first.rgb&&!first.owner&&!first.width,"float free left stale fields");
    std::cout<<"HEADROOM OK: unclipped values="<<clipped<<", in-range max error="<<max_error
        <<"; gray-step distinction, cache/params/frame/orientation/preview/lifetime passed\n";
    return 0;
} catch(const std::exception& e) {std::cerr<<"HEADROOM FAILED: "<<e.what()<<'\n';return 1;}
