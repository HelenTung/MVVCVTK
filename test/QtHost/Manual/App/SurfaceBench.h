// 测试用途：表面测定工作台端到端基准；点击“生成表面”并记录业务/显示/UI 停顿。
#pragma once

#include <QString>

namespace Manual {
class TestWindow;

// 依次执行全局自动、固定 ISO、ISO+灰度范围三条路径，每条重复 repeats 次；
// modes 为 all/auto/iso/range，用于大数据的单路径测量。
// 输出 SURFACE_BENCH 行与输出目录下的 surface-bench.log。
// 另做一次“测定中取消”，记录取消响应时间。
void RunSurfaceBench(TestWindow& window, const QString& outputDir, int repeats = 3,
    const QString& modes = QStringLiteral("all"));

// 先完成一次自动表面测定，再对完整表面做旋转/缩放/平移帧时间测量（复用相机基准）。
void RunSurfaceInteractBench(TestWindow& window, const QString& outputDir, int moves = 400);
}
