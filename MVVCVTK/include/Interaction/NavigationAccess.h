#pragma once
#include "Interaction/ViewNavigation.h"
#include <cstddef>
#include <functional>
#include <thread>

// 私有执行关联；鼠标与直接调用共用相同执行函数。
struct NavigationEndpoint final {
    std::thread::id owner=std::this_thread::get_id();
    std::function<bool()> isValid;
    std::function<bool()> hasCapture;
    std::function<std::optional<NavigationState>()> state;
    std::function<NavigationStatus(const ZoomRequest&)> zoom;
    std::function<NavigationStatus(const PanRequest&)> pan;
    std::function<NavigationStatus(const RotateRequest&)> rotate;
    std::function<NavigationStatus(double)> scroll;
    std::function<NavigationStatus(const WindowLevelRequest&)> windowLevel;
    std::function<NavigationStatus()> fit;
    bool isCalculating=false;
};
class NavigationAccess final {
public:
    static NavigationStatus Bind(ViewNavigation&,const std::shared_ptr<NavigationEndpoint>&);
    static void Unbind(ViewNavigation&);
    static void SetCalculating(ViewNavigation&,bool);
    // 仅供单测观察注册一致性；不是运行时契约。
    static std::size_t GetRegisteredCount() noexcept;
};
