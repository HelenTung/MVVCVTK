#pragma once

#include "Host/Internal/SharedUploadContext.h"

#include <memory>
#include <string>

class VtkAppHostSession;

// Source-only session accessor used to avoid new friends in the public
// VtkAppHostSession header. Concrete registration is wired in B3.
namespace HostInternal {

class HostSessionAccess {
public:
    virtual ~HostSessionAccess() = default;
    virtual bool AttachSharedUploadContext(const std::string& viewId,
        const std::shared_ptr<SharedUploadContext>& context) = 0;
};

HostSessionAccess* GetHostSessionAccess(VtkAppHostSession& session);

} // namespace HostInternal
