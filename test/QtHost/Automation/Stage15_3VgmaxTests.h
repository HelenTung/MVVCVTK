// 测试用途：Stage-15.3 VGMAX UI 回归入口与各 Lane 测试声明。
#pragma once
#include <QString>

namespace Manual {
class TestWindow;
struct Stage15_3Result {
    int checked = 0;
    int failed = 0;
};
// 异步启动：轮询窗口就绪后依次运行 Lane A 与 B/C/D（当前为占位），完成后退出进程。
void RunStage15_3VgmaxTests(TestWindow& window, const QString& workDir);
int RunStage15_3LaneATests(TestWindow& window, const QString& workDir, Stage15_3Result& result);
int RunStage15_3LaneBTests(TestWindow& window, const QString& workDir, Stage15_3Result& result);
int RunStage15_3LaneCTests(TestWindow& window, const QString& workDir, Stage15_3Result& result);
int RunStage15_3LaneDTests(TestWindow& window, const QString& workDir, Stage15_3Result& result);
int RunStage15_3LaneETests(TestWindow& window, const QString& workDir, Stage15_3Result& result);
}
