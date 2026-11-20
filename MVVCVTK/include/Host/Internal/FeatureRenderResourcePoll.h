#pragma once

#include "App/Services/FeatureViewService.h"

namespace HostInternal {

class RenderResourcePollPort {
public:
    virtual ~RenderResourcePollPort() = default;
    // Owner-thread cleanup; returns without waiting for GPU completion.
    virtual bool PollRenderResources() = 0;
};

inline bool PollFeatureRenderResources(FeatureViewService& view)
{
    auto* port = dynamic_cast<RenderResourcePollPort*>(&view);
    return port && port->PollRenderResources();
}

} // namespace HostInternal
