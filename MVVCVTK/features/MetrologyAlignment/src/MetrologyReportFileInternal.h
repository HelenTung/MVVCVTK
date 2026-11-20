#pragma once

#include "Host/MetrologyReport.h"

namespace MetrologyInternal {
// Only populated when cleanup of the file created by this write fails.
MetrologyReportFileResult WriteReportFile(const MetrologyReport& report, const std::string& utf8Path,
    const MetrologyReportWriteOptions& options, std::string* remainingTemporaryPath);
}
