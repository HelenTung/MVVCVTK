// 测试用途：扩展接线调度；各 Wire* 的实现分别位于 Lane A-D 的独占源文件。
#include "VgmaxWorkbenchExtensions.h"
#include "TestWindow.h"
#include <QVector>

namespace Manual {
namespace {
QVector<ExtensionStateHandler>& StateHandlers()
{
    static QVector<ExtensionStateHandler> handlers;
    return handlers;
}
}

void RegisterExtensionStateHandler(ExtensionStateHandler handler)
{
    if (handler) StateHandlers().append(std::move(handler));
}

void WireWorkbenchExtensions(TestWindow& window)
{
    WireImportDialog(window);
    WireSceneDevices(window);
    WireColorDialogs(window);
    WireRoiTools(window);
}

bool HandleExtensionState(TestWindow& window, const QString& state)
{
    for (const auto& handler : StateHandlers())
        if (handler && handler(window, state)) return true;
    return false;
}
}
