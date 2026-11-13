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

} // namespace HostInternal
