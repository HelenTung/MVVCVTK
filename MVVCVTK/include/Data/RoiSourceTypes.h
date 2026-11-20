#pragma once

#include "Data/DataGraphTypes.h"

#include <string>

struct RoiSourceInfo final {
    // Source revision referenced by the ROI definition, if available.
    DataRevisionRef sourceRevision{};
    // Source provenance; empty when unavailable.
    std::string producerId;
    std::string operationId;
};
