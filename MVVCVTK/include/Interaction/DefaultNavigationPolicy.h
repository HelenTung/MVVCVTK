#pragma once

#include "IInteractionHandler.h"
#include "Interaction/InteractionPorts.h"
#include "Interaction/NavigationBindings.h"
#include "Viewer2DHandler.h"
#include "Viewer3DHandler.h"

class vtkPropPicker;
class vtkRenderer;

// Host 私有的默认导航阶段；普通事件 FirstMatch，Cancel 广播。
class DefaultNavigationPolicy final : public IInteractionHandler
{
public:
    DefaultNavigationPolicy(
        InteractionStatePort* statePort,
        SliceInputPort* slicePort,
        ModelInputPort* modelPort,
        RenderUpdatePort* updatePort,
        vtkPropPicker* picker,
        vtkRenderer* renderer,
        const NavigationBindings* bindings = nullptr);

    InteractionInternal::RouterInteractionResult Send(const InteractionInternal::RouterEvent& event) override;
    InteractionInternal::RouterInteractionResult Send(const InteractionEvent& event)
    {
        return Send(InteractionInternal::RouterEvent{event, std::nullopt});
    }
    InteractionDispatch Route(const InteractionInternal::RouterEvent& event) override;

private:
    NavigationBindings m_defaultBindings;
    const NavigationBindings* m_bindings = nullptr;
    Viewer2DHandler m_viewer2D;
    Viewer3DHandler m_viewer3D;
};
