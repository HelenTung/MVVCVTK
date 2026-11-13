#pragma once

#include "Host/Internal/SharedUploadContext.h"

#include <memory>
#include <string>

class VtkAppHostSession;

// Source-only replacement for the public AttachSharedUploadContext friend.
namespace HostInternal {

bool AttachSharedUploadContext(VtkAppHostSession& session, const std::string& viewId,
    std::shared_ptr<SharedUploadContext> context);

} // namespace HostInternal
