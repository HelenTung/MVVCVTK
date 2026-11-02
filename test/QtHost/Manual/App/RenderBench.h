// 测试用途：整卷交互渲染基准；按场景注入真实鼠标拖动并等待帧收口。
#pragma once

#include <QString>

namespace Manual {
class TestWindow;

// 顺序执行裁切 Box/Sphere/Cylinder/Plane 与 ROI Box 的拖动基准。
// 每个场景约 moveCount 个移动事件，证据（marker、截图、摘要）写入 outputDir。
// 仅当 MVVCVTK_INTERACTION_TIMING 置位时逐帧计时会额外落到 stdout。
void RunRenderBench(TestWindow& window, const QString& outputDir, int moveCount = 100,
    int previewRepeats = 1);

// 3D 相机交互基准：等值面/体渲染 × 左键旋转/右键缩放/中键平移。
// 逐次输出 RT_CAMERA（每次 Render 的 Start/End 耗时）与拖动窗口标记。
void RunCameraBench(TestWindow& window, const QString& outputDir, int moveCount = 100);
}
