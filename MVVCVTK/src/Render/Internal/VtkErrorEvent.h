#pragma once

#include <vtkOutputWindow.h>

namespace RenderInternal {

// ErrorEvent without text is a frame-failure signal. A producer that emits
// both a signal and a diagnostic supplies text only on the diagnostic event.
inline void ForwardVtkErrorEvent(const void* callData)
{
    const auto* message = static_cast<const char*>(callData);
    if (message && *message) vtkOutputWindow::GetInstance()->DisplayErrorText(message);
}
}
