// 测试用途：每数据集运行时的视图窗口创建；不触碰 QVTK 控件绑定与 Host 状态。
#include "SessionRuntime.h"

#include <QVTKInteractor.h>
#include <vtkCallbackCommand.h>
#include <vtkNew.h>
#include <vtkOpenGLFramebufferObject.h>
#include <vtkOpenGLState.h>

namespace Manual {
bool SessionRuntime::BuildViews(const std::vector<ViewSlot>& viewSlots)
{
    views.clear();
    if (viewSlots.empty()) return false;
    for (const auto& slot : viewSlots) {
        if (slot.id.isEmpty() || !slot.widget) return false;
        auto window = vtkSmartPointer<vtkGenericOpenGLRenderWindow>::New();
        window->SetAlphaBitPlanes(1);
        window->SetMultiSamples(0);
        // A parked session can start before QVTK binds its window. A native
        // interactor would initialize framebuffers without a Qt GL context.
        window->SetReadyForRendering(false);
        vtkNew<QVTKInteractor> interactor;
        window->SetInteractor(interactor);
        vtkNew<vtkCallbackCommand> prepareDisplayFramebuffer;
        prepareDisplayFramebuffer->SetCallback([](vtkObject* caller, unsigned long, void*, void*) {
            auto* window = static_cast<vtkGenericOpenGLRenderWindow*>(caller);
            auto* display = window->GetDisplayFramebuffer();
            if (!display->GetFBOIndex() || !window->IsCurrent()) return;
            auto* state = window->GetState();
            state->PushFramebufferBindings();
            display->Bind();
            const char* reason = nullptr;
            const bool complete = vtkOpenGLFramebufferObject::GetFrameBufferStatus(
                vtkOpenGLFramebufferObject::GetBothMode(), reason);
            state->PopFramebufferBindings();
            if (!complete) {
                // Let VTK allocate the missing attachments in this context
                // before Frame() and the Qt adapter blit the result.
                display->ReleaseGraphicsResources(window);
            }
        });
        window->AddObserver(vtkCommand::StartEvent, prepareDisplayFramebuffer);
        views.push_back({ slot.id, slot.widget, window, slot.frame });
    }
    return views.size() == viewSlots.size();
}
}
