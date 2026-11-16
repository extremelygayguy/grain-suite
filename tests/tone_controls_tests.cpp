#include <cmath>
#include <iostream>
#include <stdexcept>
#include "core/base_adjust.h"
#include "core/preset_validation.h"

using namespace grain;
static void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
int main() {
    try {
        // Signed controls must never invert a gradient, escape the display
        // range, alter alpha, or differ between legacy and staged execution.
        for (float hi : {-1.f,-0.5f,0.f,0.5f,1.f})
        for (float sh : {-1.f,-0.5f,0.f,0.5f,1.f})
        for (float white : {-1.f,0.f,1.f})
        for (float black : {-1.f,0.f,1.f}) {
            BasePointOps a; a.hdrHighlight=hi; a.hdrShadow=sh;
            a.hdrWhite=white; a.hdrBlack=black; a.lookVersion=1;
            BasePointOps b=a; b.lookVersion=2;
            float prev=-1;
            for (int i=0; i<=1000; ++i) {
                const float v=i/1000.f;
                float rgb[4]={v,v,v,0.37f}, staged[4]={v,v,v,0.37f}, gray[1]={v};
                a.apply(rgb,1,4); b.apply(staged,1,4); a.apply(gray,1,1);
                check(std::isfinite(rgb[0]) && rgb[0]>=0 && rgb[0]<=1, "HDR stays finite and bounded");
                check(rgb[0]>=prev-1e-6f, "HDR preserves tonal ordering"); prev=rgb[0];
                for (int c=0;c<4;++c) check(rgb[c]==staged[c], "HDR matches across look versions");
                check(rgb[0]==gray[0] && rgb[0]==rgb[1] && rgb[1]==rgb[2], "neutral HDR preserves neutral colour");
                check(rgb[3]==0.37f, "HDR preserves alpha");
            }
        }
        BasePointOps brighten; brighten.hdrHighlight=-1;
        BasePointOps darken; darken.hdrShadow=-1;
        float high[1]={0.8f}, low[1]={0.2f}, white[1]={1}, black[1]={0};
        brighten.apply(high,1,1); darken.apply(low,1,1);
        brighten.apply(white,1,1); darken.apply(black,1,1);
        check(high[0]>0.8f && low[0]<0.2f, "new directions brighten highlights and darken shadows");
        check(white[0]==1 && black[0]==0, "new directions preserve outer endpoints");
        const auto preset=canonicalizePreset(nlohmann::json::parse(
            R"({"base":{"hdr":{"highlight":-0.7,"shadow":-0.4}},"grainLayers":[]})"));
        check(std::abs(preset.json["base"]["hdr"]["highlight"].get<double>()+0.7)<1e-6,
              "negative HDR settings survive preset validation");
        bool rejected=false;
        try { canonicalizePreset(nlohmann::json::parse(R"({"base":{"hdr":{"shadow":-1.1}}})")); }
        catch (const PresetValidationError&) { rejected=true; }
        check(rejected,"out-of-range HDR still rejected");
        std::cout << "Signed HDR tone and preset checks passed\n";
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
}
