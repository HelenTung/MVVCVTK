#pragma once
#include "Host/Types/HostViewTypes.h"
#include <array>
#include <cstddef>
#include <optional>
#include <functional>
#include <cstdint>

struct ModelRotationConfig final {
    HostViewTargets targetViews{ {}, { HostRenderViewRole::Primary3D,
        HostRenderViewRole::Composite3D, HostRenderViewRole::TopDownSlice,
        HostRenderViewRole::FrontBackSlice, HostRenderViewRole::LeftRightSlice } };
};

enum class ModelRotationAction { SetEnabled, Rotate, Cancel, Undo, SetMatrix };
struct ModelRotationRequest final {
    ModelRotationAction action = ModelRotationAction::Rotate;
    bool isEnabled = true;
    std::array<double, 3> worldAxis{ 0,0,1 };
    double angleDeg = 0;
    std::optional<std::array<double, 3>> worldCenter;
    // SetMatrix：绝对 modelToWorld（行主序，线性 0..2/4..6/8..10，平移 3/7/11，末行 0,0,0,1）。
    // 该入口直接写入姿态端口，用于平移或任意刚体变换；Undo 沿同一历史回退。
    std::optional<std::array<double, 16>> modelToWorld;
};

enum class ModelRotationStatus { Detached, Idle, Dragging, Pending, Succeeded, Cancelled, Invalidated };
enum class ModelRotationAdmissionStatus { Accepted, InvalidRequest, Unavailable };
struct ModelRotationAdmission final {
    ModelRotationAdmissionStatus status = ModelRotationAdmissionStatus::InvalidRequest;
    std::uint64_t requestId = 0;
};
struct ModelRotationResult final {
    std::uint64_t requestId = 0;
    ModelRotationStatus status = ModelRotationStatus::Invalidated;
};
using ModelRotationCallback = std::function<void(ModelRotationResult)>;
struct ModelRotationState final {
    ModelRotationStatus status = ModelRotationStatus::Detached;
    bool isEnabled = false;
    std::size_t undoCount = 0;
};
