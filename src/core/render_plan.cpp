#include "core/render_plan.h"

namespace grain {

RenderPlan makeRenderPlan(const GrainStack& stack) {
    RenderPlan plan;
    for (size_t i = 0; i < stack.layers.size(); ++i) {
        const GrainLayer& layer = stack.layers[i];
        if (!layer.enabled || layer.opacity <= 0.0f) continue;
        if (!layer.model && !layer.adjustment) continue;

        const bool isAdjustment = layer.adjustment != nullptr;
        const bool startsStage =
            plan.stages.empty() ||
            (!isAdjustment && layer.fromComposite && !plan.stages.back().layers.empty());
        if (startsStage) {
            RenderStage stage;
            stage.sourceId = kPostBaseSourceId;
            if (plan.stages.empty()) {
                stage.runningCompositeId = kPostBaseSourceId;
                stage.legacyCheckpointBefore = false;
            } else {
                stage.runningCompositeId = plan.stages.back().outputId;
                stage.legacyCheckpointBefore = true;
            }
            stage.outputId = static_cast<int>(plan.stages.size()) + 1;
            plan.stages.push_back(std::move(stage));
        }

        RenderStage& stage = plan.stages.back();
        const bool tapsComposite = isAdjustment || layer.fromComposite;
        stage.layers.push_back(
            {static_cast<int>(i),
             tapsComposite ? stage.runningCompositeId : kPostBaseSourceId});
    }
    return plan;
}

} // namespace grain
