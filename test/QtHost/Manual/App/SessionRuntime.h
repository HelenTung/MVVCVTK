// 测试用途：每数据集一份运行时，集中持有该会话的宿主、泵、工作流、记录与渲染窗口。
// 阶段 2 由 DatasetSessionManager 按 key 持有多份；当前只启用一个活动运行时。
#pragma once
#include "TestSession.h"
#include "TestWorkflow.h"
#include "QtHostPump.h"
#include "Support/TestRecordWriter.h"
#include "Support/HostFieldSync.h"

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QElapsedTimer>
#include <array>
#include <cstdint>
#include <vector>

#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkSmartPointer.h>

class QVTKOpenGLNativeWidget;
class QWidget;
class QStackedWidget;
class QTimer;

namespace Manual {
class ModulePanel;
class PrototypePage;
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
    // 每运行时的模块、页面与参数/浏览器/统计容器；外层 QStackedWidget 只负责按活动项切换。
    std::vector<ModulePanel*> modules;
    QStackedWidget* pages = nullptr;
    QStackedWidget* browsers = nullptr;
    QStackedWidget* statisticsPages = nullptr;
    QStackedWidget* grayPages = nullptr;
    QHash<QString, QWidget*> pageById;
    bool pendingUiRefresh = false;

    // 显示/预览/裁切状态按运行时隔离；页面字段与姿态草稿在各自 PrototypePage 内。
    QString lastPageId;
    QJsonObject lastUiImportParameters;
    bool surfaceModeActive = false;
    bool surfaceVisibilityExplicitlyHidden = false;
    bool surfaceSliceExplicitlyHidden = false;
    bool surfacePreviewBusy = false;
    bool surfacePreviewRestart = false;
    // 预览显示是否可能仍在场景中：成功完成置真，ClearPreview 发出后置假。
    // 页面退出只据此清理预览，不得因控件退出触碰正式结果。
    bool surfacePreviewDisplayed = false;
    bool surfacePreviewInputsConnected = false;
    std::uint64_t surfacePreviewEpoch = 0;
    DataRevisionRef surfacePreviewSource;
    DataBindingRevision surfacePreviewSourceBinding = 0;
    bool surfaceContourRequested = false;
    int surfacePreviewSendCount = 0;
    QTimer* surfacePreviewDebounce = nullptr;
    // 当前预览平面：只保留一个切片的轮廓；平面/位置变化时丢弃旧轮廓并重算。
    QString surfaceContourViewId;
    std::array<double, 3> surfaceContourCursor{ 0.0, 0.0, 0.0 };
    bool surfaceContourCursorValid = false;
    // 预览请求→首帧可见的端到端计时（仅测试取证）。
    bool surfaceContourFramePending = false;
    QElapsedTimer surfaceContourFrameClock;
    QString lastSurfaceDefaultMesh;
    bool surfaceDefaultApplying = false;
    // 表面完成自动把 3D 体内容压到 0 时记录的源修订；工作输入切离该源时恢复 layer-content。
    QString surfaceDefaultHiddenSource;
    QString cropInputRevision;
    QString closingCropOriginalRevision;
    bool retirementCancellationSent = false;
    QElapsedTimer retirementClock;
    QString colorModule;
    QJsonObject colorParameters;
};
}
