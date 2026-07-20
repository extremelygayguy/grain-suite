// Metal compute implementation of the Voronoi stipple draft solve —
// relax AND adaptive (LBG) placements. See voronoi_gpu.h for the tier
// contract. One GPU thread owns one spacing cell and walks its slots in
// order, so adaptive split/remove slot claiming is deterministic.
#include "gpu/voronoi_gpu.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/rng.h"

namespace grain {

namespace {

// Must match the MSL VParams struct byte for byte.
struct VParamsPod {
    int64_t px0, py0, cx0, cy0;
    uint32_t pw, ph, cw, ch;
    uint32_t samples, iteration, slots, adaptive;
    uint32_t massOnly, pad0;
    uint64_t seed;
    float spacing, sampleReach, moveClamp, gamma;
    float invertTone, dotScale, minRadius, maxRadius;
    float hysteresis, hysteresisDelta, pad1, pad2;
};

const char* kShaderSrc = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct VParams {
    long  px0, py0, cx0, cy0;
    uint  pw, ph, cw, ch;
    uint  samples, iteration, slots, adaptive;
    uint  massOnly, pad0;
    ulong seed;
    float spacing, sampleReach, moveClamp, gamma;
    float invertTone, dotScale, minRadius, maxRadius;
    float hysteresis, hysteresisDelta, pad1, pad2;
};

static inline ulong splitmix64(ulong x) {
    x += 0x9E3779B97F4A7C15UL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9UL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBUL;
    return x ^ (x >> 31);
}
static inline ulong hashCoords(ulong seed, long a, long b, ulong stream) {
    ulong h = splitmix64(seed ^ 0xA0761D6478BD642FUL);
    h = splitmix64(h ^ (ulong)a);
    h = splitmix64(h ^ (ulong)b);
    h = splitmix64(h ^ stream);
    return h;
}
static inline float u01f(ulong h) {
    return (float)(h >> 40) * (1.0f / 16777216.0f);
}
static inline float srgb2lin(float v) {
    v = clamp(v, 0.0f, 1.0f);
    return v <= 0.04045f ? v / 12.92f
                         : pow((v + 0.055f) / 1.055f, 2.4f);
}
static inline float densityAt(constant VParams& P, const device float* lum,
                              float gx, float gy) {
    long ix = clamp((long)floor(gx) - P.px0, (long)0, (long)P.pw - 1);
    long iy = clamp((long)floor(gy) - P.py0, (long)0, (long)P.ph - 1);
    float d = 1.0f - srgb2lin(lum[iy * (long)P.pw + ix]);
    if (P.invertTone > 0.5f) d = 1.0f - d;
    return P.gamma == 1.0f ? d : pow(max(d, 0.0f), P.gamma);
}
static inline float2 clampMove(float2 from, float2 to, float lim) {
    float dx = to.x - from.x, dy = to.y - from.y;
    float len = sqrt(dx * dx + dy * dy);
    if (len > lim) {
        dx *= lim / len;
        dy *= lim / len;
    }
    return float2(from.x + dx, from.y + dy);
}

// One relaxation (or mass) pass for one CELL: its slots are processed in
// order, mirroring the CPU's deterministic split/remove slot claiming.
// Sample streams match the CPU exactly: (iteration*4 + slot)*1024 + k.
kernel void voronoiPass(constant VParams& P        [[buffer(0)]],
                        const device float* lum    [[buffer(1)]],
                        const device float2* posIn [[buffer(2)]],
                        device float2* posOut      [[buffer(3)]],
                        const device uchar* actIn  [[buffer(4)]],
                        device uchar* actOut       [[buffer(5)]],
                        device float* massOut      [[buffer(6)]],
                        uint gid [[thread_position_in_grid]]) {
    const uint nCells = P.cw * P.ch;
    if (gid >= nCells) return;
    const uint cxi = gid % P.cw;
    const uint cyi = gid / P.cw;
    const long gcx = P.cx0 + (long)cxi;
    const long gcy = P.cy0 + (long)cyi;
    const float s = P.spacing;
    const float sampleR = P.sampleReach * s;
    const float discArea = 3.14159265358979f * sampleR * sampleR;
    const uint base = gid * P.slots;

    float2 nextPos[4];
    bool nextAct[4] = {false, false, false, false};
    for (uint sl = 0; sl < P.slots; ++sl) nextPos[sl] = posIn[base + sl];

    for (uint sl = 0; sl < P.slots; ++sl) {
        const uint i = base + sl;
        if (actIn[i] == 0) {
            if (P.massOnly != 0) massOut[i] = 0.0f;
            continue;
        }
        const float2 self = posIn[i];
        float wsum = 0.0f, xsum = 0.0f, ysum = 0.0f;
        float xx = 0.0f, xy = 0.0f, yy = 0.0f;
        uint hits = 0;
        for (uint k = 0; k < P.samples; ++k) {
            const ulong h = hashCoords(
                P.seed, gcx, gcy,
                ((ulong)P.iteration * 4UL + (ulong)sl) * 1024UL + (ulong)k);
            const float rad = sampleR * sqrt(u01f(h));
            const float ang =
                6.28318530717958647692f * u01f(splitmix64(h));
            const float sx = self.x + rad * cos(ang);
            const float sy = self.y + rad * sin(ang);
            const long pcx = (long)floor(sx / s);
            const long pcy = (long)floor(sy / s);
            uint best = 0xFFFFFFFFu;
            float bestD = 3.4e38f;
            for (long cy = pcy - 2; cy <= pcy + 2; ++cy) {
                if (cy < P.cy0 || cy > P.cy0 + (long)P.ch - 1) continue;
                for (long cx = pcx - 2; cx <= pcx + 2; ++cx) {
                    if (cx < P.cx0 || cx > P.cx0 + (long)P.cw - 1)
                        continue;
                    const uint cbase =
                        ((uint)(cy - P.cy0) * P.cw + (uint)(cx - P.cx0)) *
                        P.slots;
                    for (uint t = 0; t < P.slots; ++t) {
                        const uint j = cbase + t;
                        if (actIn[j] == 0) continue;
                        const float2 q = posIn[j];
                        const float dx = q.x - sx, dy = q.y - sy;
                        const float d = dx * dx + dy * dy;
                        if (d < bestD || (d == bestD && j < best)) {
                            bestD = d;
                            best = j;
                        }
                    }
                }
            }
            if (best != i) continue;
            ++hits;
            const float d = densityAt(P, lum, sx, sy);
            wsum += d;
            xsum += d * sx;
            ysum += d * sy;
            xx += d * sx * sx;
            xy += d * sx * sy;
            yy += d * sy * sy;
        }
        const float mass = wsum / (float)P.samples * discArea;
        massOut[i] = mass;
        if (P.massOnly != 0) continue;

        float cx_ = self.x, cy_ = self.y;
        float mxx = 0.0f, mxy = 0.0f, myy = 0.0f;
        if (wsum > 1e-9f) {
            cx_ = xsum / wsum;
            cy_ = ysum / wsum;
            mxx = xx / wsum - cx_ * cx_;
            mxy = xy / wsum - cx_ * cy_;
            myy = yy / wsum - cy_ * cy_;
        }
        if (P.adaptive != 0) {
            const float area = (float)hits / (float)P.samples * discArea;
            float radl =
                P.dotScale * sqrt(max(mass, 0.0f) / 3.14159265358979f);
            radl = clamp(radl, P.minRadius, P.maxRadius);
            const float cap = 3.14159265358979f * radl * radl;
            const float band = P.hysteresis * 0.5f +
                               P.hysteresisDelta * (float)(P.iteration - 1);
            if (mass < (1.0f - band) * cap || area <= 0.0f)
                continue; // starved cell: the stipple dies
            if (mass > (1.0f + band) * cap) {
                int freeSl = -1;
                for (uint f = 0; f < P.slots; ++f)
                    if (actIn[base + f] == 0 && !nextAct[f]) {
                        freeSl = (int)f;
                        break;
                    }
                if (freeSl >= 0) {
                    const float theta =
                        0.5f * atan2(2.0f * mxy, mxx - myy);
                    const float off = min(
                        0.5f * sqrt(max(area, 0.0f) / 3.14159265358979f),
                        P.moveClamp * s * 0.9f);
                    const float ox = cos(theta) * off;
                    const float oy = sin(theta) * off;
                    nextAct[sl] = true;
                    nextPos[sl] = clampMove(
                        self, float2(cx_ + ox, cy_ + oy), P.moveClamp * s);
                    nextAct[freeSl] = true;
                    nextPos[freeSl] = clampMove(
                        self, float2(cx_ - ox, cy_ - oy), P.moveClamp * s);
                    continue;
                } // no free slot: fall through to a plain move
            }
        }
        nextAct[sl] = true;
        nextPos[sl] = (wsum > 1e-9f)
                          ? clampMove(self, float2(cx_, cy_),
                                      P.moveClamp * s)
                          : self;
    }
    if (P.massOnly == 0) {
        for (uint sl = 0; sl < P.slots; ++sl) {
            posOut[base + sl] = nextPos[sl];
            actOut[base + sl] = nextAct[sl] ? 1 : 0;
        }
    }
}
)MSL";

id<MTLDevice> gDevice = nil;
id<MTLCommandQueue> gQueue = nil;
id<MTLComputePipelineState> gPipe = nil;
bool gReady = false;

void initOnce() {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
      @autoreleasepool {
          gDevice = MTLCreateSystemDefaultDevice();
          if (!gDevice) return;
          NSError* err = nil;
          id<MTLLibrary> lib = [gDevice
              newLibraryWithSource:[NSString stringWithUTF8String:kShaderSrc]
                           options:nil
                             error:&err];
          if (!lib) {
              NSLog(@"voronoi_metal: shader compile failed: %@", err);
              return;
          }
          id<MTLFunction> fn = [lib newFunctionWithName:@"voronoiPass"];
          if (!fn) return;
          gPipe = [gDevice newComputePipelineStateWithFunction:fn
                                                         error:&err];
          if (!gPipe) {
              NSLog(@"voronoi_metal: pipeline failed: %@", err);
              return;
          }
          gQueue = [gDevice newCommandQueue];
          gReady = gPipe != nil && gQueue != nil;
      }
    });
}

} // namespace

bool gpuVoronoiAvailable() {
    initOnce();
    return gReady;
}

bool gpuVoronoiSolve(const GpuVoronoiDesc& d, const float* lumaEnc,
                     std::vector<double>& posX, std::vector<double>& posY,
                     std::vector<uint8_t>& act, std::vector<float>& radius) {
    initOnce();
    if (!gReady) return false;
    const size_t nCells = static_cast<size_t>(d.cw) * d.ch;
    const size_t nSites = nCells * d.slots;
    if (nSites == 0 || posX.size() < nSites || act.size() < nSites)
        return false;

    @autoreleasepool {
        id<MTLBuffer> lumBuf =
            [gDevice newBufferWithLength:sizeof(float) *
                                         static_cast<size_t>(d.pw) * d.ph
                                 options:MTLResourceStorageModeShared];
        id<MTLBuffer> posA =
            [gDevice newBufferWithLength:sizeof(float) * 2 * nSites
                                 options:MTLResourceStorageModeShared];
        id<MTLBuffer> posB =
            [gDevice newBufferWithLength:sizeof(float) * 2 * nSites
                                 options:MTLResourceStorageModeShared];
        id<MTLBuffer> actA =
            [gDevice newBufferWithLength:nSites
                                 options:MTLResourceStorageModeShared];
        id<MTLBuffer> actB =
            [gDevice newBufferWithLength:nSites
                                 options:MTLResourceStorageModeShared];
        id<MTLBuffer> massBuf =
            [gDevice newBufferWithLength:sizeof(float) * nSites
                                 options:MTLResourceStorageModeShared];
        if (!lumBuf || !posA || !posB || !actA || !actB || !massBuf)
            return false;

        float* dst = static_cast<float*>(lumBuf.contents);
        for (int y = 0; y < d.ph; ++y)
            std::memcpy(dst + static_cast<size_t>(y) * d.pw,
                        lumaEnc + static_cast<size_t>(y) * d.stride,
                        sizeof(float) * d.pw);
        // Initial state comes from the caller (slot 0 jittered, rest off).
        float* pa = static_cast<float*>(posA.contents);
        uint8_t* aa = static_cast<uint8_t*>(actA.contents);
        for (size_t i = 0; i < nSites; ++i) {
            pa[i * 2] = static_cast<float>(posX[i]);
            pa[i * 2 + 1] = static_cast<float>(posY[i]);
            aa[i] = act[i];
        }

        VParamsPod prm{};
        prm.px0 = d.px0;
        prm.py0 = d.py0;
        prm.cx0 = d.cx0;
        prm.cy0 = d.cy0;
        prm.pw = static_cast<uint32_t>(d.pw);
        prm.ph = static_cast<uint32_t>(d.ph);
        prm.cw = static_cast<uint32_t>(d.cw);
        prm.ch = static_cast<uint32_t>(d.ch);
        prm.samples = static_cast<uint32_t>(d.samples);
        prm.slots = static_cast<uint32_t>(d.slots);
        prm.adaptive = d.adaptive ? 1u : 0u;
        prm.seed = d.seed;
        prm.spacing = d.spacing;
        prm.sampleReach = d.sampleReach;
        prm.moveClamp = d.moveClamp;
        prm.gamma = d.gamma;
        prm.invertTone = d.invertTone ? 1.0f : 0.0f;
        prm.dotScale = d.dotScale;
        prm.minRadius = d.minRadius;
        prm.maxRadius = d.maxRadius;
        prm.hysteresis = d.hysteresis;
        prm.hysteresisDelta = d.hysteresisDelta;

        id<MTLCommandBuffer> cmd = [gQueue commandBuffer];
        id<MTLBuffer> curPos = posA, nxtPos = posB;
        id<MTLBuffer> curAct = actA, nxtAct = actB;
        const NSUInteger tg =
            std::min<NSUInteger>(256, gPipe.maxTotalThreadsPerThreadgroup);
        for (int it = 1; it <= d.iterations + 1; ++it) {
            prm.iteration = static_cast<uint32_t>(it);
            prm.massOnly = it > d.iterations ? 1u : 0u;
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            [enc setComputePipelineState:gPipe];
            [enc setBytes:&prm length:sizeof(prm) atIndex:0];
            [enc setBuffer:lumBuf offset:0 atIndex:1];
            [enc setBuffer:curPos offset:0 atIndex:2];
            [enc setBuffer:nxtPos offset:0 atIndex:3];
            [enc setBuffer:curAct offset:0 atIndex:4];
            [enc setBuffer:nxtAct offset:0 atIndex:5];
            [enc setBuffer:massBuf offset:0 atIndex:6];
            [enc dispatchThreads:MTLSizeMake(nCells, 1, 1)
                threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
            [enc endEncoding];
            if (it <= d.iterations) {
                std::swap(curPos, nxtPos);
                std::swap(curAct, nxtAct);
            }
        }
        [cmd commit];
        [cmd waitUntilCompleted];
        if (cmd.status == MTLCommandBufferStatusError) return false;

        const float* pos = static_cast<const float*>(curPos.contents);
        const uint8_t* ac = static_cast<const uint8_t*>(curAct.contents);
        const float* mass = static_cast<const float*>(massBuf.contents);
        const double kPi = 3.14159265358979323846;
        for (size_t i = 0; i < nSites; ++i) {
            posX[i] = pos[i * 2];
            posY[i] = pos[i * 2 + 1];
            act[i] = ac[i];
            double rad =
                d.dotScale * std::sqrt(std::max(0.0f, mass[i]) / kPi);
            if (rad < d.minRadius) rad = 0.0;
            radius[i] =
                ac[i] ? static_cast<float>(
                            std::min(rad, double(d.maxRadius)))
                      : 0.0f;
        }
    }
    return true;
}

} // namespace grain
