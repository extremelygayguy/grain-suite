// The render plan: what a grain stack means, independent of how (or whether)
// it is executed.
//
// A stack is an ordered list of layers, each of which reads an image
// *context* and blends into a *running composite*. Those are different
// things, and the pipeline's pass-splitting historically conflated them:
//
//   original / source   The post-base image: the input after the source
//                       colour boundary and BasePointOps. Immutable. A layer
//                       with fromComposite == false reads this.
//   running composite   The image as it stands after every earlier active
//                       layer. Every stage blends INTO it, and a layer with
//                       fromComposite == true reads it.
//
// makeRenderPlan() turns a GrainStack into a RenderPlan that names both
// explicitly for every active layer, and marks exactly where the legacy
// UNORM16 checkpoint (core/working_pixels.h: legacyWorkingCheckpoint) is
// applied to the running composite. It renders nothing, transforms no
// colour, and stores no image buffers, model pointers or RNG state: a plan
// is a small value that can outlive the stack it came from.
//
// Colour boundaries are properties of the plan as a whole, not of stages:
// the source image is produced ONCE by the input boundary
// (toWorkingEncoded with the real profile, then BasePointOps), and the
// final composite is consumed ONCE by the output boundary
// (fromWorkingEncoded with the real profile). No stage and no checkpoint
// performs a profile conversion.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/stack.h"

namespace grain {

// Identifies one image value in a plan. 0 is always the post-base source;
// stage k (0-based) produces image k + 1. Ids are dense and deterministic.
struct PlanImageId {
    uint32_t value = 0;
    friend constexpr bool operator==(PlanImageId, PlanImageId) = default;
};
inline constexpr PlanImageId kPostBaseSource{0};

enum class PlanStageKind : uint8_t {
    Model,      // a grain generator: reads its context, deltas blend in
    Adjustment, // a per-pixel transform of the running composite; its
                // `input` field is retained on the layer but ignored
    Inert,      // enabled, positive opacity, but neither model nor
                // adjustment: does nothing, kept so ordering is total
};

struct RenderPlanStage {
    // Index into GrainStack::layers. Inactive layers are skipped, so
    // indices are strictly increasing but need not be contiguous.
    uint32_t layerIndex = 0;
    PlanStageKind kind = PlanStageKind::Inert;
    // Number of checkpoints before this stage (0-based pass ordinal).
    uint32_t pass = 0;

    // The immutable post-base image. The same for every stage.
    PlanImageId sourceId = kPostBaseSource;
    // The composite this stage blends into: always the previous stage's
    // outputId (the source itself for the first stage).
    PlanImageId runningCompositeId = kPostBaseSource;
    // The image the generator reads its luma / colour context from:
    //   fromComposite == false  ->  sourceId          (the original)
    //   fromComposite == true   ->  runningCompositeId
    // Adjustments and inert stages always read runningCompositeId. A pure
    // coordinate model may ignore the context, but it is always named.
    PlanImageId modelContextId = kPostBaseSource;
    // The composite after this stage.
    PlanImageId outputId = kPostBaseSource;

    // True when the running composite makes the legacy UNORM16 round trip
    // (legacyWorkingCheckpoint, no ColorManager) immediately before this
    // stage. Equivalent to a pass boundary; a stage that reads
    // runningCompositeId sees the checkpointed value.
    bool legacyCheckpointBefore = false;

    friend bool operator==(const RenderPlanStage&,
                           const RenderPlanStage&) = default;
};

// A maximal run of stages with no checkpoint inside it.
struct RenderPlanPass {
    uint32_t firstStage = 0;
    uint32_t stageCount = 0;
    friend bool operator==(const RenderPlanPass&, const RenderPlanPass&) = default;
};

struct RenderPlan {
    PlanImageId sourceId = kPostBaseSource;
    // Output of the last stage; the source itself when nothing is active.
    PlanImageId finalId = kPostBaseSource;
    // Whether BasePointOps are non-identity, i.e. whether producing the
    // source involves more than the input colour boundary.
    bool hasBasePointOps = false;
    // True when some stage reads the ORIGINAL while the running composite
    // has already diverged from it, so an executor must be able to obtain
    // the post-base source again (re-derive or retain it) after earlier
    // stages have changed the composite.
    bool requiresIndependentSource = false;

    std::vector<RenderPlanStage> stages; // in layer order
    std::vector<RenderPlanPass> passes;  // empty iff stages is empty

    bool isPassthrough() const { return stages.empty(); }
    // Number of legacyWorkingCheckpoint applications: passes.size() - 1.
    size_t checkpointCount() const {
        return passes.empty() ? 0 : passes.size() - 1;
    }

    friend bool operator==(const RenderPlan&, const RenderPlan&) = default;
};

// Builds the plan for `stack`. Pure and deterministic: it inspects only
// each layer's enabled flag, opacity, fromComposite flag and whether it
// holds a model or adjustment, plus whether the base point ops are the
// identity. It never calls into a model, never touches a ColorManager and
// does not read seeds or parameters.
//
// Rules:
//  * Layers that are disabled or have opacity <= 0 are skipped *before*
//    checkpoints are decided, so they can neither add a checkpoint nor be
//    the "something earlier" that makes a later composite layer need one.
//  * A Model stage with fromComposite whose predecessor set is non-empty
//    gets legacyCheckpointBefore. Adjustment and Inert stages ignore their
//    input field entirely (no context selection, no checkpoint).
//  * Hidden base layers (clarity, halation) are ordinary stages in layer
//    order; they do not redefine the source.
RenderPlan makeRenderPlan(const GrainStack& stack);

} // namespace grain
