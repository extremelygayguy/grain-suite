// Render plan: the execution graph of a GrainStack, separated from the
// pixel work that will later execute it.
//
// Two different images matter to a layer, and the legacy pass splitter
// (splitIntoPasses + processBand) conflates them:
//  - the ORIGINAL: the source after BasePointOps, immutable for the whole
//    render. A layer with fromComposite == false taps this as its image
//    context (luma/colour the model samples), wherever it sits in the stack.
//  - the RUNNING COMPOSITE: everything rendered so far. Every layer blends
//    its result onto this, and a layer with fromComposite == true also takes
//    its image context from it (serial chaining).
//
// The plan names those explicitly with ids, so an executor never has to
// infer "which image is this model's context" from pass history or model
// margin. It holds indices and ids only: no pixels, no buffers, and no RNG
// or seed state (seeds live inside the models and are functions of global
// coordinates, so any tile order renders the same result).
#pragma once
#include <vector>

#include "core/stack.h"

namespace grain {

// Id of the immutable post-BasePointOps source image.
constexpr int kPostBaseSourceId = 0;

struct PlannedLayer {
    int layerIndex;     // index into GrainStack::layers
    int modelContextId; // image the model samples: source or stage input
};

struct RenderStage {
    int sourceId;           // always kPostBaseSourceId
    int runningCompositeId; // composite this stage blends onto (its input)
    int outputId;           // composite this stage produces
    // True when the running composite is passed through the legacy UNORM16
    // working-space checkpoint (legacyWorkingCheckpoint) before this stage.
    // False only for the first stage, whose input is the source itself.
    bool legacyCheckpointBefore;
    std::vector<PlannedLayer> layers;
};

struct RenderPlan {
    // Empty when no layer is active: the output is the source unchanged.
    std::vector<RenderStage> stages;
};

// Builds the plan. Layers that are disabled, have opacity <= 0, or have
// neither a model nor an adjustment do nothing and are omitted before
// checkpoints are decided, so they can never introduce one. Adjustments
// always operate on the running composite; their fromComposite flag is
// retained on the layer but ignored here. A checkpoint (new stage) begins
// at each active model layer with fromComposite == true that is not the
// first active layer, matching the legacy pass grouping for active layers.
RenderPlan makeRenderPlan(const GrainStack& stack);

} // namespace grain
