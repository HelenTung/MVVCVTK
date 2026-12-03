// 测试用途：Stage-15.5 用户修复外置自动化入口声明。
#pragma once
#include <QString>
namespace Manual {
class TestWindow;
class Stage15_5Recorder;
void RunStage15_5UserFixTests(TestWindow& window, const QString& outputDir,
    const QString& rawPath, bool highDpi);
void RunStage15_5UiChecks(TestWindow& window, Stage15_5Recorder& recorder,
    const QString& outputDir, bool highDpi);
}
