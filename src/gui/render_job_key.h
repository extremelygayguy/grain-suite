#pragma once

#include <cstdint>

namespace grain {

enum class RenderQuality { Draft, Exact };

struct RenderViewKey {
    int64_t x0 = 0;
    int64_t y0 = 0;
    int64_t srcW = 0;
    int64_t srcH = 0;
    int step = 1;
    int outW = 0;
    int outH = 0;
    bool operator==(const RenderViewKey&) const = default;
};

// Complete immutable identity of one preview request.  A callback may mutate
// neither the cache nor viewport unless its submitted key still equals the
// current key.  requestEpoch closes the debounce window between accepting an
// edit/view change and submitting its replacement render.
struct RenderJobKey {
    uint64_t documentId = 0;
    uint64_t editRevision = 0;
    RenderViewKey view;
    RenderQuality quality = RenderQuality::Draft;
    uint64_t decoderRevision = 0;
    uint64_t requestEpoch = 0;
    bool operator==(const RenderJobKey&) const = default;
};

inline bool renderResultIsCurrent(const RenderJobKey& submitted,
                                  const RenderJobKey& current) {
    return submitted == current;
}

// Epoch is a publication token, not pixel content.  A completed cached image
// remains reusable after a no-op request/view round trip when every immutable
// content field still matches.
inline bool sameRenderCacheIdentity(const RenderJobKey& a,
                                    const RenderJobKey& b) {
    return a.documentId == b.documentId &&
           a.editRevision == b.editRevision && a.view == b.view &&
           a.quality == b.quality &&
           a.decoderRevision == b.decoderRevision;
}

} // namespace grain
