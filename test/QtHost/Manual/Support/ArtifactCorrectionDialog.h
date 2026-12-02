// 测试用途：Stage-15.4 非模态校正弹窗骨架；Wave 2 接入完整参数镜像与候选闭环。
#pragma once
#include "VgmaxDialog.h"

namespace Manual {
class TestWindow;

class ArtifactCorrectionDialog final : public VgmaxDialog {
public:
    explicit ArtifactCorrectionDialog(QWidget* parent = nullptr);
};

QWidget* ShowArtifactCorrectionDialog(TestWindow& window);
}
