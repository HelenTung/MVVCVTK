// 测试用途：Stage-15.4 Wave 3 全专项回归、42 帧截图与真瓶闭环入口声明。
#pragma once
#include <QString>

namespace Manual {
class TestWindow;
// 全专项：相机/灯光/裁切/ROI 工具/校正与姿态弹窗/对齐 2×2/全页无勾选。
void RunStage15_4VgmaxTests(TestWindow& window, const QString& workDir);
// 42 帧具名截图；highDpi=true 时按 1280×800@125% 采集 02/16/31。
void RunStage15_4VgmaxScreenshots(TestWindow& window, const QString& outputDir, bool highDpi);
// 真瓶 raw 闭环：导入、相机、灯光、裁切、ROI、校正/姿态与 VTK 零诊断。
void RunStage15_4VgmaxRealBottle(TestWindow& window, const QString& outputDir,
    const QString& rawPath);
}
