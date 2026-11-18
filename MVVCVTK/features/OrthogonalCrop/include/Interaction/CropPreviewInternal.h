#pragma once

#include "OrthogonalCropTypes.h"
#include "Render/Internal/RenderEffectStateInternal.h"

#include <string>
#include <vector>

class CropHostFeature;

// Source-only preview state used by in-tree tests/Manual. This header is not
// part of the installed/SDK header closure; CropBridge.h may include it for
// the optional<CropViewPreviewInternal> return type.
struct CropViewPreviewInternal final {
    std::string viewId;
    CropNodeId requestedHead = 0;
    CropNodeId appliedHead = 0;
    CropNodeId renderedHead = 0;
    RenderInternal::EffectState effect;
    CropCoordinatePrecision precision;
    bool isRenderPending = false;
};

class CropHostTestAccess final {
public:
    static std::vector<CropViewPreviewInternal> GetViewPreviews(
        const CropHostFeature& feature);
    // Source-only test seam: reactivate two non-current documents on the same
    // view and drop the current document's match so the defensive ambiguity
    // branch can be exercised through the real controller/Host path. It only
    // rewrites test-constructed document state and never runs in production.
    static bool ForceAmbiguousViewForTest(
        CropHostFeature& feature, const std::string& viewId);
};
