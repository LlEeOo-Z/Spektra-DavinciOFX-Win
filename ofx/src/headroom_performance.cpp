// Opt-in 4K preview/full adapter measurement. Not a Resolve export benchmark.
#include "engine_bridge.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace spektralab::ofx;
int main(int argc,char** argv) try {
    if(argc!=3) throw std::runtime_error("usage: headroom_performance <resources> <4K_GBR32F_photo>");
    constexpr uint32_t w=3840,h=2160; const size_t n=size_t(w)*h;
    std::vector<float> planar(n*3),input(n*4),output(n*4);
    std::ifstream f(argv[2],std::ios::binary); f.read(reinterpret_cast<char*>(planar.data()),planar.size()*4);
    if(size_t(f.gcount())!=planar.size()*4) throw std::runtime_error("short 4K planar photo");
    for(size_t i=0;i<n;++i) {input[i*4]=planar[n*2+i];input[i*4+1]=planar[i];input[i*4+2]=planar[n+i];input[i*4+3]=1;}
    std::vector<float>().swap(planar);
    std::vector<const float*> inrows(h);std::vector<float*> outrows(h);
    for(uint32_t y=0;y<h;++y) {inrows[y]=input.data()+size_t(y)*w*4;outrows[y]=output.data()+size_t(y)*w*4;}
    Renderer renderer;RenderSettings settings;settings.auto_exposure=false;settings.halation_active=false;
    std::cout<<"iteration,quality,float,bridge_ms,engine_ms,output_ms,total_ms,engine_w,engine_h,cache_hit\n";
    for(int iteration=0;iteration<6;++iteration) for(auto quality:{RenderQuality::Full,RenderQuality::Preview}) for(bool floating:{false,true}) {
        settings.float_output=floating;
        // Change time so every sample computes its negative, as a fresh frame
        // does. Iteration zero contains startup and must be reported separately.
        const double time=iteration*4+(quality==RenderQuality::Preview?2:0)+(floating?1:0);
        RenderStats stats;
        auto begin=std::chrono::steady_clock::now();
        auto view=renderer.render_view(input.data(),w,h,time,argv[1],settings,&stats,nullptr,quality);
        auto convert=std::chrono::steady_clock::now();
        convert_ofx_output_view(outrows.data(),view,inrows.data(),w,h);
        auto end=std::chrono::steady_clock::now();
        auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
        std::cout<<iteration<<','<<(quality==RenderQuality::Full?"full":"preview")<<','<<floating<<','<<std::fixed<<std::setprecision(6)<<stats.total_ms<<','<<stats.elapsed_ms<<','<<ms(convert,end)<<','<<ms(begin,end)<<','<<view.width<<','<<view.height<<','<<stats.result_cache_hit<<'\n';
    }
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
