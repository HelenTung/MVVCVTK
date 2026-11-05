// 测试用途：每数据集运行时的视图窗口创建；不触碰 QVTK 控件绑定与 Host 状态。
#include "SessionRuntime.h"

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
        views.push_back({ slot.id, slot.widget, window, slot.frame });
    }
    return views.size() == viewSlots.size();
}
}
