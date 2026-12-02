// 测试用途：自动执行实际页面入口的合成回归或指定用例，验证中文分派、业务日志和生命周期。
#pragma once
#include <QString>
#include <cstdint>
#include <functional>
namespace Manual {
class TestWindow;
class ModulePanel;
// 导航和参数已固定后，只等待真实入口并派发一次；等待中不主动刷新业务状态。
std::uint64_t ClickPreparedAction(ModulePanel* panel,const QString& action,int timeoutMs=2000);
// 只驱动测试进程中的同步 popup/modal 入口；两个回调都在 GUI 所属线程调用。
// complete 返回 false 时仅重试就绪检查，true 表示已完成一次真实交互；异常在退出弹窗后重抛。
void DrivePopupInteraction(const std::function<void()>& open,const std::function<bool()>& complete,
    const char* failureMessage,int timeoutMs=5000);
int StartTestCase(TestWindow& window, const QString& path, const QString& recordPath);
int StartCaptureConsistencyTest(TestWindow& window,const QString& output,const QString& recordPath);
// SEC-216 控件级回归：导入页空路径禁用，真实“浏览…”回填后页脚立即恢复可用；
// 不补填体素数量/间距等其它字段，也不走 textEdited/统一提交链的捷径。
void CheckImportFooterGate();
int CheckUiDatasetSessions(TestWindow& window);
int CheckStage15_4Wave1(TestWindow& window);
// Stage-15.4 Wave 3：全专项、42 帧截图与真瓶闭环（定义在 Stage15_4VgmaxTests.cpp）。
void RunStage15_4VgmaxTests(TestWindow& window, const QString& workDir);
void RunStage15_4VgmaxScreenshots(TestWindow& window, const QString& outputDir, bool highDpi);
void RunStage15_4VgmaxRealBottle(TestWindow& window, const QString& outputDir,
    const QString& rawPath);
// REMED-3H Stage 2C：报告明细/认证口径、导入限流解耦、TIFF 序列、裁切恢复、
// 表面显示完成态与同步记录导出的低成本 UI 回归；使用合成小数据，不冒充真实数据验收。
int CheckRemediation3hUi(TestWindow& window, const QString& outputDir);
int CheckVolumeModePixels(TestWindow& window);
int CheckPartOpacityIntent(TestWindow& window, const QString& pedalRaw = {});
int CheckPedalWall(TestWindow& window, const QString& raw);
#if defined(MANUAL_WALL)
// 壁厚样本定位回归：派发页面 LocateMinimum/SelectSample 动作，校验三向切片游标实际跳转。
int RunWallWorkflow(TestWindow& window, const QString& directory);
#endif
}
