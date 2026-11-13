#pragma once

#include "Host/TrustedDataPort.h"

// Source-only alias while the trusted prepared-view type is physically moved in
// B2. No public declaration is changed in B1.
namespace DataInternal {

using VtkPreparedDataView = ::VtkPreparedDataView;

} // namespace DataInternal
