#include "core/render_plan.h"

namespace grain {

RenderPlan makeRenderPlan(const GrainStack& stack) {
    RenderPlan plan;
    plan.hasBasePointOps = !stack.pointOps.isIdentity();

    PlanImageId composite = plan.sourceId; // the composite starts as the source
    uint32_t nextId = 1;
    uint32_t pass = 0;

    for (size_t i = 0; i < stack.layers.size(); ++i) {
        const GrainLayer& layer = stack.layers[i];
        // The pipeline's own skip condition, applied before any checkpoint
        // decision.
        if (!layer.enabled || layer.opacity <= 0.0f) continue;

        RenderPlanStage st;
        st.layerIndex = static_cast<uint32_t>(i);
        st.kind = layer.adjustment ? PlanStageKind::Adjustment
                  : layer.model    ? PlanStageKind::Model
                                   : PlanStageKind::Inert;
        st.sourceId = plan.sourceId;
        st.runningCompositeId = composite;

        const bool readsComposite =
            st.kind == PlanStageKind::Model && layer.fromComposite;
        st.legacyCheckpointBefore = readsComposite && !plan.stages.empty();
        if (st.legacyCheckpointBefore) ++pass;
        st.pass = pass;

        st.modelContextId = (st.kind == PlanStageKind::Model && !layer.fromComposite)
                                ? plan.sourceId
                                : composite;
        if (st.modelContextId == plan.sourceId && composite != plan.sourceId)
            plan.requiresIndependentSource = true;

        st.outputId = PlanImageId{nextId++};
        composite = st.outputId;

        if (plan.passes.empty() || st.legacyCheckpointBefore)
            plan.passes.push_back({static_cast<uint32_t>(plan.stages.size()), 0});
        ++plan.passes.back().stageCount;
        plan.stages.push_back(st);
    }
    plan.finalId = composite;
    return plan;
}

} // namespace grain
