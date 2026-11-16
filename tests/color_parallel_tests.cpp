#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <lcms2.h>
#include "core/working_pixels.h"
using namespace grain;
static void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
static std::vector<uint8_t> profile(int channels, bool wide) {
    cmsHPROFILE p;
    cmsCIExyY white{0.3127, 0.3290, 1.0};
    cmsToneCurve* gamma = cmsBuildGamma(nullptr, 2.2);
    if (channels == 1) p = cmsCreateGrayProfile(&white, gamma);
    else if (wide) {
        cmsCIExyYTRIPLE primaries{{0.64,0.33,1},{0.21,0.71,1},{0.15,0.06,1}};
        cmsToneCurve* curves[]{gamma,gamma,gamma};
        p = cmsCreateRGBProfile(&white, &primaries, curves);
    } else p = cmsCreate_sRGBProfile();
    cmsFreeToneCurve(gamma);
    cmsUInt32Number size = 0;
    cmsSaveProfileToMem(p, nullptr, &size);
    std::vector<uint8_t> bytes(size);
    cmsSaveProfileToMem(p, bytes.data(), &size);
    cmsCloseProfile(p);
    return bytes;
}
static void serial(const ColorManager& cm, std::vector<float>& data,
                   int channels, bool forward) {
    if (!cm.usingIcc()) return;
    const int pixels = static_cast<int>(data.size()/channels);
    if (forward) cm.toLinear(data.data(), pixels);
    for (size_t i=0; i<data.size(); ++i) {
        if (channels == 4 && i%4 == 3) continue;
        data[i] = forward ? linearToSrgb(data[i]) : srgbToLinear(data[i]);
    }
    if (!forward) cm.fromLinear(data.data(), pixels);
}
class ThrowingColorManager final : public ColorManager {
public:
    using ColorManager::ColorManager;
    void toLinear(float*, int) const override { throw std::runtime_error("colour failure"); }
};
int main() { try {
    {
        ThrowingColorManager cm(profile(3,false),3);
        std::vector<float> data(34944*3,0.5f);
        bool caught=false;
        try { toWorkingEncoded(cm,data.data(),34944,3); }
        catch(const std::runtime_error& e) { caught=std::string(e.what())=="colour failure"; }
        check(caught,"worker exception did not reach caller");
    }

    for (int channels : {1,3,4}) for (int type : {0,1,2}) {
        auto icc = type == 0 ? std::vector<uint8_t>{} : profile(channels, type == 2);
        ColorManager cm(icc, channels);
        // Serial threshold, uneven slices, full-width image row, and many rows.
        for (int pixels : {1,32767,32768,34944,65539,262147}) {
            std::vector<float> input(static_cast<size_t>(pixels)*channels);
            for (size_t i=0; i<input.size(); ++i)
                input[i] = static_cast<float>((i*977+17)%65536)/65535.0f;
            for (bool forward : {true,false}) {
                auto want = input, got = input;
                serial(cm, want, channels, forward);
                if (forward) toWorkingEncoded(cm, got.data(), pixels, channels);
                else fromWorkingEncoded(cm, got.data(), pixels, channels);
                check(std::memcmp(want.data(),got.data(),got.size()*sizeof(float))==0,
                      "parallel colour conversion differs from serial calculation");
                if (channels == 4) for (size_t i=3; i<got.size(); i+=4)
                    check(got[i] == input[i], "alpha changed");
            }
        }
        // Preserve finite extended-range ICC behaviour, including clipped output.
        std::vector<float> input(34947*channels);
        for (size_t i=0; i<input.size(); ++i) input[i]=float(int(i%257)-128)/64.0f;
        for (bool forward : {true,false}) {
            auto want=input, got=input;
            serial(cm,want,channels,forward);
            if (forward) toWorkingEncoded(cm,got.data(),34947,channels);
            else fromWorkingEncoded(cm,got.data(),34947,channels);
            check(std::memcmp(want.data(),got.data(),got.size()*sizeof(float))==0,
                  "extended-range colour conversion changed");
        }
    }
    std::cout << "Parallel colour conversion matches serial output exactly\n";
} catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; } }
