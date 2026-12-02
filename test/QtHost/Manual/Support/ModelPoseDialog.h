// 测试用途：Stage-15.4 非模态模型姿态弹窗骨架；Wave 2 接入平移/旋转/矩阵镜像。
#pragma once
#include "VgmaxDialog.h"

namespace Manual {
class TestWindow;

class ModelPoseDialog final : public VgmaxDialog {
public:
    explicit ModelPoseDialog(QWidget* parent = nullptr);
};

QWidget* ShowModelPoseDialog(TestWindow& window);
}
