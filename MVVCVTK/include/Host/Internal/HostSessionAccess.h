#pragma once

#include "Host/Internal/HostStateSnapshot.h"
#include "Host/Internal/SharedUploadContext.h"

#include <memory>
#include <optional>
#include <string>

class VtkAppHostSession;

// Source-only session accessor used to avoid new friends in the public
// VtkAppHostSession header. The owner-thread snapshot keeps the full internal
// aggregate after B4 removed public HostStateSnapshot::operations.
namespace HostInternal {

class HostSessionAccess {
public:
    virtual ~HostSessionAccess() = default;
    virtual bool AttachSharedUploadContext(const std::string& viewId,
        const std::shared_ptr<SharedUploadContext>& context) { return false; }
    virtual std::optional<StateSnapshot> GetInternalSnapshot() const = 0;
};

HostSessionAccess* GetHostSessionAccess(VtkAppHostSession& session);

} // namespace HostInternal
