// 测试用途：Stage-15.3 工作台扩展统一接线点；四个 Lane 只实现各自独占文件。
#pragma once
#include <QString>
#include <functional>

namespace Manual {
class TestWindow;
void WireWorkbenchExtensions(TestWindow& window);
// 扩展状态（截图验收状态）分派；各 Lane 通过 RegisterExtensionStateHandler 注册，
// 无需再修改本文件或 TestWindow.cpp。
bool HandleExtensionState(TestWindow& window, const QString& state);
using ExtensionStateHandler = std::function<bool(TestWindow&, const QString&)>;
void RegisterExtensionStateHandler(ExtensionStateHandler handler);

// 各 Lane 独占实现（占位文件在 Lane A 一次性创建并登记 CMake）。
void WireImportDialog(TestWindow& window);
void WireSceneDevices(TestWindow& window);
void WireColorDialogs(TestWindow& window);
void WireRoiTools(TestWindow& window);
}
