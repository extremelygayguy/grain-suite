// Metal compute implementation of the Voronoi stipple draft solve.
// See voronoi_gpu.h for the tier contract.
#include "gpu/voronoi_gpu.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <cmath>
#include <cstring>

#include "core/rng.h"

namespace grain {

namespace {

// Must match the MSL VParams struct byte for byte.
struct VParamsPod {
    int64_t px0, py0, cx0, cy0;
    uint32_t pw, ph, cw, ch;
    uint32_t samples, iteration;
    uint64_t seed;
    float spacing, sampleReach, moveClamp, gamma;
    float invertTone, dotScale, minRadius, maxRadius;
};

const char* kShaderSrc = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct VParams {
    long  px0, py0, cx0, cy0;
    uint  pw, ph, cw, ch;
    uint  samples, iteration;
    ulong seed;
    float spacing, sampleReach, moveClamp, gamma;
    float invertTone, dotScale, minRadius, maxRadius;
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

// One relaxation (or mass) pass for one site. Sample streams match the
// CPU exactly: (iteration * kMaxSlots + slot0) * 1024 + k.
kernel void voronoiPass(constant VParams& P        [[buffer(0)]],
                        const device float* lum    [[buffer(1)]],
                        const device float2* posIn [[buffer(2)]],
                        device float2* posOut      [[buffer(3)]],
                        device float* massOut      [[buffer(4)]],
                        uint gid [[thread_position_in_grid]]) {
    const uint nSites = P.cw * P.ch;
    if (gid >= nSites) return;
    const uint cxi = gid % P.cw;
    const uint cyi = gid / P.cw;
    const long gcx = P.cx0 + (long)cxi;
    const long gcy = P.cy0 + (long)cyi;
    const float2 self = posIn[gid];
    const float s = P.spacing;
    const float sampleR = P.sampleReach * s;
    float wsum = 0.0f, xsum = 0.0f, ysum = 0.0f;
    for (uint k = 0; k < P.samples; ++k) {
        const ulong h = hashCoords(
            P.seed, gcx, gcy,
            ((ulong)P.iteration * 4UL) * 1024UL + (ulong)k);
        const float rad = sampleR * sqrt(u01f(h));
        const float ang = 6.28318530717958647692f * u01f(splitmix64(h));
        const float sx = self.x + rad * cos(ang);
        const float sy = self.y + rad * sin(ang);
        const long pcx = (long)floor(sx / s);
        const long pcy = (long)floor(sy / s);
        uint best = 0xFFFFFFFFu;
        float bestD = 3.4e38f;
        for (long cy = pcy - 2; cy <= pcy + 2; ++cy) {
            if (cy < P.cy0 || cy > P.cy0 + (long)P.ch - 1) continue;
            for (long cx = pcx - 2; cx <= pcx + 2; ++cx) {
                if (cx < P.cx0 || cx > P.cx0 + (long)P.cw - 1) continue;
                const uint j =
                    (uint)(cy - P.cy0) * P.cw + (uint)(cx - P.cx0);
                const float2 q = posIn[j];
                const float dx = q.x - sx, dy = q.y - sy;
                const float d = dx * dx + dy * dy;
                if (d < bestD || (d == bestD && j < best)) {
                    bestD = d;
                    best = j;
                }
            }
        }
        if (best != gid) continue;
        const float d = densityAt(P, lum, sx, sy);
        wsum += d;
        xsum += d * sx;
        ysum += d * sy;
    }
    const float discArea = 3.14159265358979f * sampleR * sampleR;
    massOut[gid] = wsum / (float)P.samples * discArea;
    float2 next = self;
    if (wsum > 1e-9f) {
        float dx = xsum / wsum - self.x;
        float dy = ysum / wsum - self.y;
        const float len = sqrt(dx * dx + dy * dy);
        const float lim = P.moveClamp * s;
        if (len > lim) {
            dx *= lim / len;
            dy *= lim / len;
        }
        next = float2(self.x + dx, self.y + dy);
    }
    posOut[gid] = next;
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

bool gpuVoronoiRelaxAvailable() {
    initOnce();
    return gReady;
}

bool gpuVoronoiRelaxSolve(const GpuVoronoiDesc& d, const float* lumaEnc,
                          std::vector<double>& posX,
                          std::vector<double>& posY,
                          std::vector<float>& radius) {
    initOnce();
    if (!gReady) return false;
    const size_t nSites = static_cast<size_t>(d.cw) * d.ch;
    if (nSites == 0 || posX.size() < nSites) return false;

    @autoreleasepool {
        // Packed density plane.
        id<MTLBuffer> lumBuf =
            [gDevice newBufferWithLength:sizeof(float) *
                                         static_cast<size_t>(d.pw) * d.ph
                                 options:MTLResourceStorageModeShared];
        if (!lumBuf) return false;
        float* dst = static_cast<float*>(lumBuf.contents);
        for (int y = 0; y < d.ph; ++y)
            std::memcpy(dst + static_cast<size_t>(y) * d.pw,
                        lumaEnc + static_cast<size_t>(y) * d.stride,
                        sizeof(float) * d.pw);

        // Initial hashed-jitter positions (same formula as the CPU).
        id<MTLBuffer> posA =
            [gDevice newBufferWithLength:sizeof(float) * 2 * nSites
                                 options:MTLResourceStorageModeShared];
        id<MTLBuffer> posB =
            [gDevice newBufferWithLength:sizeof(float) * 2 * nSites
                                 options:MTLResourceStorageModeShared];
        id<MTLBuffer> massBuf =
            [gDevice newBufferWithLength:sizeof(float) * nSites
                                 options:MTLResourceStorageModeShared];
        if (!posA || !posB || !massBuf) return false;
        float* pa = static_cast<float*>(posA.contents);
        for (int cy = 0; cy < d.ch; ++cy)
            for (int cx = 0; cx < d.cw; ++cx) {
                const int64_t gcx = d.cx0 + cx, gcy = d.cy0 + cy;
                const size_t i = static_cast<size_t>(cy) * d.cw + cx;
                const double jx =
                    (u01(hashCoords(d.seed, gcx, gcy, 900)) - 0.5) *
                    d.jitter;
                const double jy =
                    (u01(hashCoords(d.seed, gcx, gcy, 901)) - 0.5) *
                    d.jitter;
                pa[i * 2] = static_cast<float>(
                    (static_cast<double>(gcx) + 0.5 + jx) * d.spacing);
                pa[i * 2 + 1] = static_cast<float>(
                    (static_cast<double>(gcy) + 0.5 + jy) * d.spacing);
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
        prm.seed = d.seed;
        prm.spacing = d.spacing;
        prm.sampleReach = d.sampleReach;
        prm.moveClamp = d.moveClamp;
        prm.gamma = d.gamma;
        prm.invertTone = d.invertTone ? 1.0f : 0.0f;
        prm.dotScale = d.dotScale;
        prm.minRadius = d.minRadius;
        prm.maxRadius = d.maxRadius;

        id<MTLCommandBuffer> cmd = [gQueue commandBuffer];
        id<MTLBuffer> cur = posA, nxt = posB;
        const NSUInteger tg =
            std::min<NSUInteger>(256, gPipe.maxTotalThreadsPerThreadgroup);
        // Relaxation passes 1..iterations, then the mass pass.
        for (int it = 1; it <= d.iterations + 1; ++it) {
            prm.iteration = static_cast<uint32_t>(it);
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            [enc setComputePipelineState:gPipe];
            [enc setBytes:&prm length:sizeof(prm) atIndex:0];
            [enc setBuffer:lumBuf offset:0 atIndex:1];
            [enc setBuffer:cur offset:0 atIndex:2];
            [enc setBuffer:nxt offset:0 atIndex:3];
            [enc setBuffer:massBuf offset:0 atIndex:4];
            [enc dispatchThreads:MTLSizeMake(nSites, 1, 1)
                threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
            [enc endEncoding];
            if (it <= d.iterations) std::swap(cur, nxt);
            // The final (mass) pass reads `cur` and its position writes to
            // `nxt` are discarded — positions stay at the settled state.
        }
        [cmd commit];
        [cmd waitUntilCompleted];
        if (cmd.status == MTLCommandBufferStatusError) return false;

        const float* pos = static_cast<const float*>(cur.contents);
        const float* mass = static_cast<const float*>(massBuf.contents);
        const double kPi = 3.14159265358979323846;
        for (size_t i = 0; i < nSites; ++i) {
            posX[i] = pos[i * 2];
            posY[i] = pos[i * 2 + 1];
            double rad = d.dotScale * std::sqrt(std::max(0.0f, mass[i]) / kPi);
            if (rad < d.minRadius) rad = 0.0;
            radius[i] =
                static_cast<float>(std::min(rad, double(d.maxRadius)));
        }
    }
    return true;
}

} // namespace grain
