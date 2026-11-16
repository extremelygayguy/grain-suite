#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <lcms2.h>
#include "core/pipeline.h"
#include "core/source_document.h"
#include "core/working_pixels.h"
using namespace grain;
static void check(bool ok,const char* text) {if(!ok) throw std::runtime_error(text);}
static std::vector<uint8_t> rgbProfile() {
    auto p=cmsCreate_sRGBProfile(); cmsUInt32Number n=0;
    cmsSaveProfileToMem(p,nullptr,&n); std::vector<uint8_t> data(n);
    cmsSaveProfileToMem(p,data.data(),&n); cmsCloseProfile(p);return data;
}
class PatternReader final:public ImageReader {
    ImageInfo i_; int64_t y_=0;
public:
    PatternReader(int w,int h,int c,bool tagged=false) {
        i_.width=w;i_.height=h;i_.channels=c;i_.bitDepth=16;
        if(tagged)i_.icc=rgbProfile();
    }
    const ImageInfo& info()const override{return i_;}
    void readRows(int count,float* dst)override{
        for(int r=0;r<count;++r,++y_)for(int64_t x=0;x<i_.width;++x)for(int c=0;c<i_.channels;++c)
            *dst++=float((x*977+y_*4099+c*20011)&65535)/65535.0f;
    }
};
static std::vector<float> referencePreview(std::shared_ptr<const SourceImage> s,
        const GrainStack& stack,const Rect64& region,int step) {
    auto exact=renderSnapshotRegion(s,makeRenderPlan(stack),stack,region);
    const int c=s->info.channels; ColorManager cm(s->info.icc,c);
    toWorkingEncoded(cm,exact.data(),region.width*region.height,c);
    const int ow=(region.width+step-1)/step,oh=(region.height+step-1)/step;
    std::vector<float> out(size_t(ow)*oh*c);
    for(int oy=0;oy<oh;++oy)for(int ox=0;ox<ow;++ox){
        int64_t y0=int64_t(oy)*step,yn=std::min<int64_t>(y0+step,region.height);
        int64_t x0=int64_t(ox)*step,xn=std::min<int64_t>(x0+step,region.width);
        float inv=1.0f/(float(yn-y0)*float(xn-x0));
        for(int k=0;k<c;++k){float acc=0;
            for(int64_t y=y0;y<yn;++y)for(int64_t x=x0;x<xn;++x)acc+=exact[(y*region.width+x)*c+k];
            out[(size_t(oy)*ow+ox)*c+k]=acc*inv;
        }
    }
    return out;
}
int main(){try{
    const std::vector<std::string> presets={
        R"({"grainLayers":[]})",
        R"({"grainLayers":[{"type":"filmGrain","parameters":{"seed":42}}]})",
        R"({"grainLayers":[{"type":"halation","parameters":{"radius":3}},{"type":"filmGrain","input":"composite","parameters":{"seed":42}}]})"};
    for(int ch:{1,3,4}){
        PatternReader reader(139,131,ch,ch!=1);auto snap=decodeSourceImage(reader);
        for(const auto& preset:presets){const auto stack=loadStackFromJson(preset);
            for(auto region:{Rect64{0,0,139,131},Rect64{5,7,23,19}})for(int step:{1,7,32,256}){
                auto want=referencePreview(snap,stack,region,step);
                auto got=renderSnapshotPreview(snap,makeRenderPlan(stack),stack,region,step);
                check(got==want,"streamed preview differs from legacy box average");
            }
        }
        bool cancelled=false;int calls=0;
        try{GrainStack stack;streamSnapshotRegion(snap,makeRenderPlan(stack),stack,{0,0,139,131},
            [&](int n,const float*){check(n<=64,"identity band unbounded");++calls;throw std::runtime_error("cancelled");});}
        catch(const std::runtime_error& e){cancelled=std::string(e.what())=="cancelled";}
        check(cancelled&&calls==1,"sink cancellation not propagated");
    }
    {
        PatternReader reader(139,131,3);auto snap=decodeSourceImage(reader);
        auto stack=loadStackFromJson(R"({"grainLayers":[{"type":"voronoiStipple","parameters":{"spacing":24,"seed":3}}]})");
        RenderExecutionStats stats;Rect64 region{7,5,31,27};
        auto got=renderSnapshotPreview(snap,makeRenderPlan(stack),stack,region,7,{},&stats);
        check(stats.globalSolvesExecuted==1,"global model solved more than once");
        check(got==referencePreview(snap,stack,region,7),"global model preview differs");
    }
    {
        PatternReader reader(139,131,3);auto snap=decodeSourceImage(reader);
        GrainStack stack;
        for(auto region:{Rect64{-1,0,1,1},Rect64{0,0,0,1},Rect64{138,0,2,1}}){
            bool rejected=false;
            try{renderSnapshotPreview(snap,makeRenderPlan(stack),stack,region,7);}
            catch(const std::invalid_argument&){rejected=true;}
            check(rejected,"invalid preview region accepted");
        }
        bool rejected=false;
        try{renderSnapshotPreview(snap,makeRenderPlan(stack),stack,{0,0,139,131},0);}
        catch(const std::invalid_argument&){rejected=true;}
        check(rejected,"zero preview step accepted");
        stack=loadStackFromJson(R"({"grainLayers":[{"type":"filmGrain","parameters":{"seed":42}}]})");
        bool cancelled=false;int calls=0;
        try{streamSnapshotRegion(snap,makeRenderPlan(stack),stack,{0,0,139,131},
            [&](int,const float*){++calls;throw std::runtime_error("cancelled");});}
        catch(const std::runtime_error& e){cancelled=std::string(e.what())=="cancelled";}
        check(cancelled&&calls==1,"rendered-band cancellation not propagated");
    }
    // Sampling stride does not divide width or decode-band length.
    for(int ch:{1,3,4}){
        PatternReader reader(2049,601,ch,ch!=1);auto snap=decodeSourceImage(reader);
        const int64_t total=2049*601,stride=std::max<int64_t>(1,total/500000);
        std::vector<uint16_t> row(2049*ch),expected;
        for(int64_t y=0;y<601;++y){snap->store->readRect({0,y,2049,1},EdgePolicy::Clamp,row.data());
            for(int64_t x=(stride-(y*2049)%stride)%stride;x<2049;x+=stride)
                expected.insert(expected.end(),row.data()+x*ch,row.data()+(x+1)*ch);
        }
        check(expected==snap->histogramSamples,"cached histogram sample positions changed");
        std::vector<float> want(expected.size());
        for(size_t i=0;i<want.size();++i)want[i]=expected[i]/65535.0f;
        ColorManager cm(snap->info.icc,ch);toWorkingEncoded(cm,want.data(),want.size()/ch,ch);
        check(sourceHistogramProxy(*snap)==want,"histogram colour conversion changed");
    }
    std::cout<<"Preview streaming and histogram equivalence passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
