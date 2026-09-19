// Immutable identity and ownership for a locked render prefix.
#pragma once

#include <QDir>
#include <QTemporaryFile>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/render_plan.h"
#include "gui/image_document.h"

namespace grain {

struct LockedBakeKey {
    uint64_t documentId = 0;
    uint64_t decoderRevision = 0;
    uint64_t snapshotId = 0;
    ReaderOptions readerOptions;
    std::string canonicalPrefix;
    std::vector<uint8_t> sourceIcc;
    int sourceChannels = 0;
    int sourceBitDepth = 0;
    int lookVersion = 0;

    friend bool operator==(const LockedBakeKey&, const LockedBakeKey&) = default;
};

inline LockedBakeKey lockedBakeKey(const ImageDocument& document,
                                   std::string canonicalPrefix,
                                   int lookVersion) {
    const auto snapshot = document.snapshot();
    const ImageInfo info = snapshot ? snapshot->info : ImageInfo{};
    return LockedBakeKey{document.documentId(),
                         document.revision(),
                         snapshot ? snapshot->snapshotId : 0,
                         document.readerOptions(),
                         std::move(canonicalPrefix),
                         info.icc,
                         info.channels,
                         info.bitDepth,
                         lookVersion};
}

// The compatibility TIFF is an exact cache boundary only when the complete
// plan would checkpoint immediately before the suffix and every suffix model
// reads the running composite. ICC input would add a profile round trip, and
// Original-context models need the immutable post-base source, so both cases
// deliberately bypass the cache and execute the original full plan.
inline bool canUseLockedCheckpoint(const GrainStack& prefix,
                                   const GrainStack& suffix,
                                   const ImageInfo& sourceInfo) {
    if (!sourceInfo.icc.empty()) return false;
    const RenderPlan prefixPlan = makeRenderPlan(prefix);
    const RenderPlan suffixPlan = makeRenderPlan(suffix);
    if (prefixPlan.stages.empty() || suffixPlan.stages.empty()) return false;
    const RenderPlanStage& first = suffixPlan.stages.front();
    if (first.kind != PlanStageKind::Model ||
        !suffix.layers[first.layerIndex].fromComposite)
        return false;
    for (const RenderPlanStage& stage : suffixPlan.stages) {
        if (stage.kind == PlanStageKind::Model &&
            !suffix.layers[stage.layerIndex].fromComposite)
            return false;
    }
    return true;
}

class LockedBakeArtifact {
public:
    explicit LockedBakeArtifact(const QString& directory) {
        if (!QDir().mkpath(directory))
            throw std::runtime_error("cannot create locked-bake scratch directory");
        file_.setFileTemplate(directory + QStringLiteral("/locked_bake_XXXXXX.tif"));
        file_.setAutoRemove(true);
        if (!file_.open())
            throw std::runtime_error("cannot create unique locked-bake artifact");
        file_.close();
    }

    QString path() const { return file_.fileName(); }

private:
    QTemporaryFile file_;
};

struct LockedBakeState {
    LockedBakeKey key;
    int layerIndex = -1;
    std::shared_ptr<ImageDocument> sourceDocument;
    // This immutable decoded source plus prefixStack->pointOps is the exact
    // post-base Original context. It stays paired with the stage output even
    // when cache policy chooses to execute the full plan from it.
    std::shared_ptr<const SourceImage> originalSnapshot;
    std::shared_ptr<ImageDocument> stageDocument;
    std::shared_ptr<const GrainStack> prefixStack;
    std::shared_ptr<const GrainStack> suffixStack;
    bool cacheUsable = false;
};

} // namespace grain
