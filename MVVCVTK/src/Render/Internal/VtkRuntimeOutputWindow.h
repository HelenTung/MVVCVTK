#pragma once

#ifdef _WIN32
#include <vtkNew.h>
#include <vtkOutputWindow.h>

#include <mutex>
#endif

namespace RenderInternal {

#ifdef _WIN32
class StderrVtkOutputWindow final : public vtkOutputWindow {
public:
    static StderrVtkOutputWindow* New()
    {
        auto* window = new StderrVtkOutputWindow;
        window->InitializeObjectBase();
        return window;
    }
    vtkTypeMacro(StderrVtkOutputWindow, vtkOutputWindow);

private:
    StderrVtkOutputWindow()
    {
        SetDisplayModeToAlwaysStdErr();
    }
};
#endif

inline void InstallVtkStderrForWin32Default()
{
#ifdef _WIN32
    // Serialize SDK startup on different session owner threads. VTK still
    // owns the singleton, and hosts may install their sink before startup.
    static std::mutex mutex;
    const std::lock_guard<std::mutex> lock(mutex);
    auto* current = vtkOutputWindow::GetInstance();
    if (current && current->IsA("vtkWin32OutputWindow")) {
        vtkNew<StderrVtkOutputWindow> replacement;
        vtkOutputWindow::SetInstance(replacement);
    }
#endif
}

} // namespace RenderInternal
