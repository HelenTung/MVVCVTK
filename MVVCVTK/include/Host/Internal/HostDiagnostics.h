#pragma once

#include <string_view>

// Optional source-only diagnostic sink; never installed or exposed publicly.
namespace HostInternal {

class DiagnosticSink {
public:
    virtual ~DiagnosticSink() = default;
    virtual void OnDiagnostic(std::string_view message) = 0;
};

} // namespace HostInternal
