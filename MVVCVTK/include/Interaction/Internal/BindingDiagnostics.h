#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Source-only binding diagnostics; the public result keeps only final
// success/failure and a message.
namespace InteractionInternal {

enum class BindingStatus : std::uint8_t {
    Applied,
    Invalid,
    Conflict,
    Unsupported,
    Busy,
    Failed
};

struct BindingDiagnostic final {
    std::string bindingKey;
    std::string conflictingKey;
    std::string viewId;
    BindingStatus status = BindingStatus::Invalid;
};

struct BindingUpdateResult final {
    BindingStatus status = BindingStatus::Failed;
    std::vector<BindingDiagnostic> diagnostics;
};

} // namespace InteractionInternal
