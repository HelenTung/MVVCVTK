#pragma once

#include "Host/Types/HostRequestTypes.h"

namespace HostInternal {

// 对已接纳修订执行完整显示组事务，可在失败后重试。
struct HostLoadActivationRequest final : HostRequest {
    DataRevisionRef dataRevision;
    DataBindingRevision expectedBindingRevision = 0;
};

} // namespace HostInternal
