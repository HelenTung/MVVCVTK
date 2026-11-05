// 测试用途：每数据集一份运行时，集中持有该会话的宿主、泵、工作流、记录与渲染窗口。
// 阶段 2 由 DatasetSessionManager 按 key 持有多份；当前只启用一个活动运行时。
#pragma once
#include "TestSession.h"
#include "TestWorkflow.h"
#include "QtHostPump.h"
#include "Support/TestRecordWriter.h"
#include "Support/HostFieldSync.h"

#include <QString>
#include <vector>

#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkSmartPointer.h>

class QVTKOpenGLNativeWidget;
class QWidget;

namespace Manual {
// 视图槽由 TestWindow 拥有（QVTK 控件与布局 frame 只有一套）；window 每运行时一份。
struct ViewSlot final {
    QString id;
    QVTKOpenGLNativeWidget* widget = nullptr;
    QWidget* frame = nullptr;
};

struct SessionView final {
    QString id;
    QVTKOpenGLNativeWidget* widget = nullptr;
    vtkSmartPointer<vtkGenericOpenGLRenderWindow> window;
    QWidget* frame = nullptr;
};

class SessionRuntime final {
public:
    // 每个运行时按视图槽创建独立的 4 个通用渲染窗口；不在这里绑定 QVTK 控件。
    bool BuildViews(const std::vector<ViewSlot>& viewSlots);

    TestSession runtime;
    TestWorkflow workflow;
    TestRecordWriter records;
    HostFieldSync hostSync;
    QtHostPump pump;
    std::vector<SessionView> views;
};
}
