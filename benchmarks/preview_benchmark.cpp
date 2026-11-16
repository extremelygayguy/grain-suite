// Manual real-file benchmark. Writes only the small preview and histogram,
// never the source; fixed stack/seed and step make runs directly comparable.
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include "core/pipeline.h"
#include "core/source_document.h"
#include "core/working_pixels.h"
using namespace grain;
using Clock = std::chrono::steady_clock;
static double elapsed(Clock::time_point t) {
    return std::chrono::duration<double>(Clock::now()-t).count();
}
static std::vector<float> legacyHistogram(const SourceImage& snap) {
    const auto& i=snap.info;
    const int64_t total=i.width*i.height, step=std::max<int64_t>(1,total/500000);
    std::vector<float> out; out.reserve(((total+step-1)/step)*i.channels);
    std::vector<uint16_t> row(i.width*i.channels);
    for(int64_t y=0;y<i.height;++y) {
        snap.store->readRect({0,y,i.width,1},EdgePolicy::Clamp,row.data());
        for(int64_t x=(step-(y*i.width)%step)%step;x<i.width;x+=step)
            for(int c=0;c<i.channels;++c) out.push_back(row[x*i.channels+c]/65535.0f);
    }
    ColorManager cm(i.icc,i.channels);
    toWorkingEncoded(cm,out.data(),out.size()/i.channels,i.channels);
    return out;
}
static std::vector<float> legacyPreview(std::shared_ptr<const SourceImage> snap,
        const GrainStack& stack,int step) {
    const auto& i=snap->info; const int C=i.channels;
    auto exact=renderSnapshotRegion(snap,makeRenderPlan(stack),stack,{0,0,i.width,i.height});
    ColorManager cm(i.icc,C);
    toWorkingEncoded(cm,exact.data(),i.width*i.height,C);
    int ow=(i.width+step-1)/step, oh=(i.height+step-1)/step;
    std::vector<float> out(size_t(ow)*oh*C);
    for(int oy=0;oy<oh;++oy) for(int ox=0;ox<ow;++ox) {
        int64_t y0=int64_t(oy)*step,yn=std::min<int64_t>(y0+step,i.height);
        int64_t x0=int64_t(ox)*step,xn=std::min<int64_t>(x0+step,i.width);
        float inv=1.0f/(float(yn-y0)*float(xn-x0));
        for(int c=0;c<C;++c) {
            float acc=0;
            for(int64_t y=y0;y<yn;++y) for(int64_t x=x0;x<xn;++x)
                acc+=exact[(y*i.width+x)*C+c];
            out[(size_t(oy)*ow+ox)*C+c]=acc*inv;
        }
    }
    return out;
}
static void save(const std::string& path,const std::vector<float>& data) {
    std::ofstream f(path,std::ios::binary); f.write(reinterpret_cast<const char*>(data.data()),data.size()*sizeof(float));
    if(!f) throw std::runtime_error("cannot write benchmark output");
}
int main(int argc,char** argv) {
    if(argc!=4) {std::cerr<<"usage: grain_preview_benchmark IMAGE OUTPUT_PREFIX legacy|stream\n";return 2;}
    try {
        const bool legacy=std::string(argv[3])=="legacy";
        auto all=Clock::now(), t=all;
        SourceDocument doc; std::string err;
        if(!doc.load(argv[1],&err)) throw std::runtime_error(err);
        std::cout<<"load_seconds "<<elapsed(t)<<std::endl;
        auto snap=doc.snapshot(); t=Clock::now();
#ifdef STREAM_PREVIEW
        auto hist=legacy ? legacyHistogram(*snap) : sourceHistogramProxy(*snap);
#else
        auto hist=legacyHistogram(*snap);
#endif
        std::cout<<"histogram_seconds "<<elapsed(t)<<std::endl;
        save(std::string(argv[2])+".hist.f32",hist);
        const auto stack=loadStackFromJson(R"({"lookVersion":2,"grainLayers":[{"type":"filmGrain","blendMode":"add","input":"original","opacity":1,"parameters":{"stockProfile":"kodakPortra400","iso":400,"grainSize":2.2,"colorSaturation":0.45,"amplitude":1,"seed":712727}}]})");
        t=Clock::now();
#ifdef STREAM_PREVIEW
        auto preview=legacy ? legacyPreview(snap,stack,32) : renderSnapshotPreview(snap,makeRenderPlan(stack),stack,{0,0,snap->info.width,snap->info.height},32);
#else
        auto preview=legacyPreview(snap,stack,32);
#endif
        std::cout<<"exact_preview_seconds "<<elapsed(t)<<std::endl;
        save(std::string(argv[2])+".preview.f32",preview);
        std::cout<<"total_seconds "<<elapsed(all)<<std::endl;
    } catch(const std::exception& e) {std::cerr<<e.what()<<std::endl;return 1;}
}
