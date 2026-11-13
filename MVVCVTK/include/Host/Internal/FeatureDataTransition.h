#pragma once

#include "Data/DataGraphTypes.h"
#include "Host/HostFeature.h"
#include "Host/Internal/FeatureOperationState.h"

#include <cstdint>
#include <memory>
#include <vector>

// Source-only transition request/state; mirrors the public aggregate until the
// Phase 1 bridge moves call sites in B2.
namespace HostInternal {

struct FeatureRenderEffectChange final {
    std::string viewId;
    RenderEffectChange change;
};

struct FeatureDataTransitionRequest final {
    std::uint64_t requestId = 0;
    VtkImageGridSnapshot input;
    DataTransaction transaction;
    std::shared_ptr<FeatureDataCommit> commit;
    VtkRenderInputSnapshot renderInput;
    std::vector<FeatureRenderEffectChange> effects;
};

struct FeatureDataTransitionState final {
    HostInternal::FeatureRunStatus status = HostInternal::FeatureRunStatus::Failed;
    DataCommitFailure commitFailure = DataCommitFailure::InvalidTransaction;
    std::vector<DataLifetimeBlocker> blockers;
    RenderEffectFailure effectFailure = RenderEffectFailure::None;
};

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable:4996)
#endif
inline FeatureDataTransitionRequest ToInternal(const ::FeatureDataTransitionRequest& request)
{
    FeatureDataTransitionRequest result;
    result.requestId = request.requestId;
    result.input = request.input;
    result.transaction = request.transaction;
    result.commit = request.commit;
    result.renderInput = request.renderInput;
    for (const auto& effect : request.effects) result.effects.push_back({effect.viewId, effect.change});
    return result;
}
inline ::FeatureDataTransitionRequest ToPublic(const FeatureDataTransitionRequest& request)
{
    ::FeatureDataTransitionRequest result;
    result.requestId = request.requestId;
    result.input = request.input;
    result.transaction = request.transaction;
    result.commit = request.commit;
    result.renderInput = request.renderInput;
    for (const auto& effect : request.effects) result.effects.push_back({effect.viewId, effect.change});
    return result;
}
inline FeatureDataTransitionState ToInternal(const ::FeatureDataTransitionState& state)
{
    return { static_cast<HostInternal::FeatureRunStatus>(state.status),
        state.commitFailure, state.blockers, state.effectFailure };
}
inline ::FeatureDataTransitionState ToPublic(const FeatureDataTransitionState& state)
{
    return { static_cast<::FeatureRunStatus>(state.status),
        state.commitFailure, state.blockers, state.effectFailure };
}
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace HostInternal
