// 测试用途：组合场景、一个三维与三个切片视窗和功能参数，管理测试会话生命周期。
#pragma once
#include "TestSession.h"
#include "TestWorkflow.h"
#include "QtHostPump.h"
#include "Support/TestRecordWriter.h"
#include "Support/HostFieldSync.h"
#include "Modules/ModulePanel.h"
#include <QMainWindow>
#include <QLabel>
#include <QHash>
#include <QStackedWidget>
#include <QFile>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QVector>
#include <condition_variable>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>
#include <vtkGenericOpenGLRenderWindow.h>
class QVTKOpenGLNativeWidget;
class QTimer;
class QAction;
class QActionGroup;
class QComboBox;
class QDialog;
class QDockWidget;
class QGridLayout;
class QFrame;
class QVBoxLayout;
class QSplitter;
class QMenu;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTimer;
class QToolBar;
class QToolButton;
namespace Manual {
class ResultReport;
class ObjectBrowser;
class InputIdentityLabel;
class PrototypePage;
class TransferEditor;
class TestWindow final : public QMainWindow {
public:
    explicit TestWindow(std::uint64_t budgetMiB = 0);
    ~TestWindow() override;
    void BuildSession();
    ModulePanel* GetModule(const QString& name) const;
    // 截图/脚本钩子：按原型页 id 或内部模块 id 切换参数页。
    void ShowPage(const QString& pageId);
    // 当前可见页对应的后端模块；报告页没有模块。
    ModulePanel* ActivePanel() const;
    TestRecordWriter& GetRecords() { return m_records; }
    TestWorkflow& GetWorkflow() { return m_workflow; }
    std::shared_ptr<VtkAppHostSession> GetSession() const { return m_runtime.GetSession(); }
    std::shared_ptr<HostFeature> GetTestFeature(std::string_view id) const { return m_runtime.GetTestFeature(id); }
    bool GetIsReady() const { return m_isReady; }
    QString GetFailure() const { return m_failure; }
    QString GetLogPath() const { return m_log.fileName(); }
    QString GetFeedback() const;
    void SetViewsVisible(bool visible);
    void SetInputFile(const QString& path);
    // 测试钩子：启动即按既有 Data.Load/ActivateAccepted 协议加载 RAW。
    // 几何参数缺省时沿用原有行为（立方体推断、1 mm、零原点、单位方向）。
    void OpenRaw(const QString& path, const QJsonArray& dimensions = {}, const QJsonArray& spacing = {},
        const QJsonArray& origin = {}, const QJsonArray& direction = {}, const QString& valueType = {});
    bool HasActiveData() const;
    bool IsGrayHistogramReady() const;
    // 测试钩子：把界面切到图册状态；只改现有界面的显隐/几何，不复制模型。
    bool ApplyState(const QString& state);
    // 测试侧模态自动应答：仅测试代码调用；产品 QMessageBox 保持无条件弹出。
    // 3 秒未出现打印 MODAL_MISSING 并转为 200 ms 轮询至 10 秒；期间出现则 MODAL_LATE 并应答。
    // 10 秒仍无模态停止；设置 stateReady 前用 Finalize 再查一次未应答模态。
    void ArmModalAutoAnswer(const QString& context);
    bool WaitModalAutoAnswerResolved(int timeoutMs = 10500);
    bool FinalizeModalAutoAnswer(const QString& context);
    bool GetModalAutoAnswerResult(QString& title, QString& answer) const;
    QString GetModalText() const { return m_modalText; }
    // 测试钩子：在已加载数据上顺序执行显示开关，记录每次提交与稳定耗时并写出 JSON。
    // 动作格式见 ApplyPerfAction：state:/page:/layout:/view:/check:/text:/mode:/button:/action:/slice:。
    void RunPerfSweep(const QString& outputPath, const QStringList& actions);
    // 测试钩子：三个切片视图各连续滚轮 50 次，记录帧间隔与切片号连续性。
    void RunSliceWheelBench(const QString& outputPath);
    // 测试钩子：进入裁切页并等直方图就绪后，输出按钮/直方图/停靠几何与命中关系。
    void ProbeCropLayout(const QString& outputPath);
    // 测试钩子：以进程内注入的鼠标事件顺序走通 12 页业务链，逐步落 PNG/LOG 并导出结果报告。
    void RunClickChain(const QString& outputDir);
    // 测试钩子：第二轮调查（孔隙目录/ROI 编辑目标/零件目标）并验证测厚与表面报告修复。
    void RunClickChain2(const QString& outputDir);
    // 测试钩子：10 条业务组合链（整卷、点击驱动、形状轮换、重复稳定性）。
    void RunChainCombo(const QString& outputDir, const QString& chainId);
    // 测试钩子：裁切勾选进入/取消/切换/重复/切页与圆柱 KeepInside/RemoveInside 取证。
    void RunCropCheckMatrix(const QString& outputDir);
    // 真实数据表面结果删除：测定→删除→等待 Released，输出目录/内存/修订状态与截图。
    void RunSurfaceDeleteProbe(const QString& outputDir);
    // 反向探针：先真实生成壁厚派生，再删除表面，断言被阻止且节点保留；alignment 需夹具，未启用。
    void RunSurfaceDeleteProbeNegative(const QString& outputDir,const QString& mode);
    // 探针只读计数：VTK 场景对象与 ObjectBrowser 树项，用于删除前后对比。
    QJsonObject GetSceneObjectCounts() const;
    int GetObjectBrowserItemCount() const;
    // 测试钩子：逐形状保存 ROI（含特殊形状修复验证）。
    void RunRoiShapes(const QString& outputDir);
    // 测试钩子：真实数据 ROI 来源查询（手动 ROI 与裁切产出后 ROI）与树文本取证。
    void RunRoiSourceMatrix(const QString& outputDir);
    // 测试钩子：零件/孔隙批次收纳证据（分割、两次拆分、显隐耗时、重命名、截图）。
    void RunPartBatches(const QString& outputDir);    void RunRoiColorStates(const QString& outputDir);
    // 测试钩子：ROI 编辑与运算页签的点击闭环（编辑/并交差/形态学）。
    void RunRoiEditOp(const QString& outputDir);
    // 测试钩子：ROI 页面布局矩阵截图（面板宽度 × 窗口尺寸 × 四个页签）。
    void RunRoiLayoutSweep(const QString& outputDir);
    // 测试钩子：ROI 三档逐模式截图、切档自动切换与 HalfSpace 通用操作隐藏证据。
    void RunRoiTierModeShots(const QString& outputDir);
    // 测试钩子：每个创建/运算模式连同参数区一起入镜（等直方图就绪后截图）。
    void RunRoiParamsShots(const QString& outputDir);
    // 测试钩子：核实对象适用性只按当前任务/运算输入解析，且档位不改写编辑目标形状。
    void RunRoiShapeResolution(const QString& outputDir);
    // 测试钩子：统一联动探针（控件→Host→关联控件）。
    void RunSyncProbe(const QString& outputDir);
    // 测试钩子：ROI 遮挡证据；内部/包裹盒 + 相机方位 + 三维呈现方式截图。
    void RunOcclusionEvidence(const QString& outputDir);
    bool IsStateReady() const { return m_stateReady; }
    // 浮出/悬浮的 dock 与菜单是独立顶层窗口，截图时按屏幕位置合成。
    QList<QWidget*> GetOverlayWidgets() const;
    bool StopSession();
    void SaveLayout();
    void RestoreLayout();
    void ResetLayout();
    // 视图布局：0 默认四宫格、1 仅3D、2 左大、3 右大、4 上大、5 下大。
    void SetViewLayout(int layout);
    void SetActiveView(int index);
    // 测试钩子：按“屏幕像素/体素”设置三个切片视图的平行投影缩放并立即绘制。
    void SetSliceZoomPixelsPerVoxel(double pixelsPerVoxel);
    // 测试钩子：切换三个切片视图的重采样插值（linear/cubic/nearest），用于放大画质评估。
    void SetSliceInterpolation(const QString& mode);
    // 表面结果就绪后的默认显示：3D 只显示表面网格，2D 保留灰度与截线。
    void ApplySurfaceDisplayDefault();
    // 测试钩子：逐个切换显示图层并输出提交到完成的耗时。
    void MeasureDisplayModeToggles();
    // 测试钩子：按灰度/轮廓/体/表面的组合各截一张四视图。
    void CaptureDisplayModeShots(const QString& directory);
    // 测试钩子：进入/离开/切页/快速改阈值的表面模式时序与 2D 截线颜色取证。
    void VerifySurfaceMode(const QString& directory);
    // 测试钩子：跨页矩阵、预览/正式优先级、相机接口三态帧时间与 actor 稳定性。
    void RunSurfaceLifecycleBench(const QString& directory);
    // 47 提供的相机接口拖拽钩子：逐帧 Azimuth/Elevation + Render，EndEvent 统计帧间隔。
    void RunCameraDragBench(const QString& outputDir, const QString& mode, int frames,
        const QString& label = QString());
    QString GetObjectTreeDump() const;
    bool IsSurfacePreviewShown() const { return m_surfacePreviewDisplayed; }
    // 测试钩子：直接对切片视图下发灰度显隐，用于定位链路问题。
    void ProbeGrayVisibility();
    // 测试钩子：在 3D 视图注入旋转拖动并统计帧间隔 P95。
    void StartRotationMeasurement(int durationMs);
    // 测试钩子：依次截 1:1、4:1 与切换切片后的窗口图，供表面显示样式取证。
    // interp 非空时先切换切片插值（linear/cubic/nearest）。
    void CaptureSliceZoomShots(const QString& directory,const QString& interp=QString());
    int GetActiveView() const { return m_activeView; }
    void UpdateActiveLines();
    // 测试钩子：向所有可见分隔条发送真实鼠标拖动事件（非 setSizes）。
    void DragViewSplitters();
    QString GetLayoutPath() const;
    std::uint64_t GetUpdateCount() const { return m_pump.GetUpdateCount(); }
    std::uint64_t GetRenderCount() const { return m_pump.GetRenderCount(); }
    QJsonObject GetDiagnostics() const;
    void SetSynchronousSpan(const QString& phase,qint64 ns);
    // 测试钩子：固定参数停靠面板宽度，用于窄面板布局取证。
    void SetParameterDockWidth(int width);
protected:
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
private:
    void AppendLog(const QString& message, const QString& module = "工作台");
    void WriteLogBatch(std::vector<QByteArray> batch);
    void WriteLayoutNow(const QString& path,const QByteArray& state,const QByteArray& geometry,const QString& module,int locked,bool first);
    void WriteExportNow(const QString& path,const QString& format,QJsonObject records);
    void FinishExport(bool ok,const QString& path,const QString& error);
    void StartLogWriter();
    void StopLogWriter(bool waitForever = false);
    void ShowMessage(const QString& message, const char* tone = "neutral");
    void SetColumnVisible(int column, bool visible);
    void ShowHistogram();
    void ToggleGrayCollapsed(bool collapsed);
    // 仅测试用：经既有 EditRoiBox/SetMetadata 协议造两三个 ROI，覆盖分组计数等状态。
    void SeedRoiDemo(std::function<void()> done);
    QDockWidget* CreateDock(const QString& name, const QString& title, QWidget* content, Qt::DockWidgetArea area);
    // 原生 dock 按钮在构造时可能尚未创建，显示后再按原型统一图标与显隐。
    void ConfigureDockTitleButtons(QDockWidget* dock);
    void UpdateMeasurements();
    void QueueObserve();
    void NavigateTo(const QString& pageId);
    void SyncNavigation();
    // 表面测定模式：进入异步预览当前阈值，离开停止在途预览并清理显示。
    void EnterSurfaceMode();
    void LeaveSurfaceMode();
    // 页面退出只结束该页的控件/候选会话，不删除正式算法结果。
    void LeaveModeSession(const QString& pageId);
    void ConnectSurfacePreviewInputs();
    void RequestSurfacePreview();
    void SendSurfacePreview();
    void StopSurfacePreview(std::function<void()> onStopped = {});
    void ClearSurfacePreviewDisplay();
    // 正式表面计算在途时不得补发自动预览，否则正式结果落地后会被排队预览覆盖。
    bool SurfaceFormalBusy() const;
    // 正式结果显示已启用（有正式网格且总显隐/图层至少一层可见）时，预览不得覆盖正式。
    bool SurfaceFormalDisplayEnabled() const;
    // 测试钩子：进入/离开/切页/快速改阈值的表面模式时序与 2D 截线颜色取证。
    // 声明在 public 区，供 main.cpp 的交互入口调用。
    PrototypePage* ActivePage() const;
    QWidget* GetPageWidget(const QString& pageId) const;
    void BuildTopBar();
    void BuildViewGrid();
    void BuildReportWorkspace();
    void BuildSceneDock();
    void BuildParameterDock();
    void BuildHistogramDock();
    void BuildReportWindows();
    void BuildResultsPage();
    void ShowReportWindow();
    void ShowStatisticsWindow();
    // 体渲染传输函数窗口：单实例、非模态，关闭只隐藏。
    void OpenTransferEditor();
    void SetTransferSelection(const QString& key);
    // 把统一节点列表推给直方图折线覆盖层；绑定直方图的拖动/增删/改色回调。
    void SyncTransferNodes();
    void BindTransferHistogram();
    void UpdateStopCommand();
    void UpdateInputIdentity();
    void RefreshObjects();
    // 表面结果删除：预检依赖后依次取消长期保留、停止使用并兜底图级卸载；失败保留结果。
    void DeleteSurfaceResult(ModulePanel* page,const QJsonObject& values,const QString& objectId,bool isConfirmed);
    void LogSurfaceDeleteSettled(const QString& mesh,const QString& scope);
    // 预览节点右键“创建 ROI（包围盒）”：按预览点集包围盒走 Begin/SetDraft/Commit。
    void CreateRoiFromSurfacePreview(const QJsonObject& values);
    // 视图显隐：隐藏时把窗口收缩到 0 尺寸而不是 hide，避免 QOpenGLWidget 释放 GL 上下文后
    // 重新显示时重传整卷纹理（整卷实测单次可达 9 s/视窗）。
    void SetViewFrameDisplayed(int index, bool displayed);
    // 性能普查辅助：推进事件循环直到 Host 更新/绘制计数连续 400 ms 不变。
    // 返回进入静默所耗毫秒；达到 timeoutMs 仍未静默返回 -1。
    qint64 WaitForPumpQuiet(int timeoutMs);
    bool ApplyPerfAction(const QString& action);
    void StartResponseProbe();
    void SampleResponse();
    struct Mode {
        QString title;
        QStringList pages;
        QToolButton* button = nullptr;
        QMenu* menu = nullptr;
        QActionGroup* group = nullptr;
    };
    struct View { QString id; QVTKOpenGLNativeWidget* widget; vtkSmartPointer<vtkGenericOpenGLRenderWindow> window; QWidget* frame; };
    TestSession m_runtime;
    TestWorkflow m_workflow;
    TestRecordWriter m_records;
    // 统一联动刷新口：一次快照/一次签名，按页面映射回填 Host 原始值。
    HostFieldSync m_hostSync;
    QtHostPump m_pump;
    std::vector<View> m_views;
    // ROI 视图工具拖动时的实际帧时间戳（ms），用于 P50/P95 帧间隔统计。
    bool m_dragCapture = false;
    std::vector<qint64> m_dragFrames;
    // 表面结果默认显示只对新正式网格应用一次；用户之后的开关改动优先。
    QString m_lastSurfaceDefaultMesh;
    bool m_surfaceDefaultApplying = false;
    // 旋转帧间隔采样（仅测试钩子）。
    bool m_isMeasuringRotation = false;
    QElapsedTimer m_rotationClock;
    std::vector<qint64> m_rotationTimes;
    // 最近一次工作输入修订；变化时关闭旧裁剪文档（产品退役路径修好前的临时处理）。
    QString m_cropInputRevision;
    std::vector<ModulePanel*> m_modules;
    std::vector<Mode> m_modes;
    QString m_colorModule;QJsonObject m_colorParameters;
    QStackedWidget* m_pages = nullptr;
    QStackedWidget* m_browsers = nullptr;
    QStackedWidget* m_statisticsPages = nullptr;
    QStackedWidget* m_grayPages = nullptr;
    ObjectBrowser* m_objects = nullptr;
    QToolButton* m_showStatistics = nullptr;
    QComboBox* m_renderMode = nullptr;
    QToolButton* m_openVolume = nullptr;
    QPushButton* m_stop = nullptr;
    QDockWidget* m_objectDock = nullptr;
    QDockWidget* m_parameterDock = nullptr;
    QDockWidget* m_grayDock = nullptr;
    TransferEditor* m_transferEditor = nullptr;
    QString m_histogramMode = "iso";
    QAction* m_brandAction = nullptr;
    QToolBar* m_topBar = nullptr;
    QToolButton* m_settingsButton = nullptr;
    QToolButton* m_windowButton = nullptr;
    QToolButton* m_appearanceButton = nullptr;
    QMenu* m_settingsMenu = nullptr;
    QMenu* m_toolsMenu = nullptr;
    QMenu* m_appearanceMenu = nullptr;
    QMenu* m_stateSubmenu = nullptr;
    QMenu* m_windowMenu = nullptr;
    QToolButton* m_histogramButton = nullptr;
    QMenu* m_histogramMenu = nullptr;
    QAction* m_histogramAction = nullptr;
    QToolButton* m_testTools = nullptr;
    QWidget* m_viewGrid = nullptr;
    QSplitter* m_viewRoot = nullptr;
    QVBoxLayout* m_viewHostLayout = nullptr;
    int m_viewLayout = 0;
    int m_activeView = 0;
    QActionGroup* m_viewLayoutGroup = nullptr;
    QStackedWidget* m_center = nullptr;
    QWidget* m_reportWorkspace = nullptr;
    QLabel* m_reportResult = nullptr;
    QLabel* m_reportSummary = nullptr;
    QTableWidget* m_reportTable = nullptr;
    QDialog* m_reportWindow = nullptr;
    QDialog* m_statisticsWindow = nullptr;
    QTabWidget* m_statisticsTabs = nullptr;
    PrototypePage* m_resultsPage = nullptr;
    // 报告页：从真实操作记录中选结果，生成 HTML 并写入选定路径。
    QString m_reportSelection;
    // 导入页“导入并使用”：Load 成功后自动激活，使数据进入已加载态。
    bool m_importAutoActivate = false;
    void RefreshReportEntries();
    QJsonObject SelectedReportRecord() const;
    void UpdateReportWorkspace();
    void UpdateReportExportState();
    bool ExportSelectedReport(const QString& path, const QString& format, QString& error);
    bool ExportTestRecords(const QString& path, const QString& format, QString& error);
    QString BuildReportHtml(const QJsonObject& record) const;
    QString BuildReportCsv(const QJsonObject& record) const;
    void WireReportPage();
    QHash<QString,QWidget*> m_pageById;
    QTimer m_layoutTimer;
    QTimer m_responseTimer;
    QElapsedTimer m_responseClock;
    qint64 m_lastResponseMs=0,m_maxResponseMs=0,m_longestSpanNs=0;
    qint64 m_readyAtMs=-1;
    QString m_responseStep=QStringLiteral("初始化"),m_longestPhase;
    QString m_responseOperation="0";
    std::vector<qint64> m_responseDelays;
    std::vector<qint64> m_businessResponseDelays;
    QJsonObject m_startupTimings;
    std::uint64_t m_over100Ms=0,m_over1000Ms=0,m_droppedSamples=0,m_droppedStalls=0;
    QJsonArray m_responseStalls,m_synchronousSpans;
    bool m_restoringLayout = true;
    bool m_reportMode = false;
    bool m_grayDockWasVisible = true;
    bool m_grayCollapsed = false;
    int m_graySavedHeight = 0;
    bool m_rawActivating = false;
    bool m_stateReady = true;
    // F1 钩子：Part Remove 自动提交成功的时间戳，用于测 Commit 回调→树刷新时延。
    qint64 m_f1CommitMs = 0;
    QMenu* m_statePopup = nullptr;
    bool m_layoutReady = false;
    int m_panelWidth = 0;
    bool m_firstShow = false;
    bool m_hadSavedLayout = false;
    bool m_reportOpened = false;
    bool m_viewsVisible = true;
    QString m_savedModule;
    QAction* m_lockAction = nullptr;
    InputIdentityLabel* m_inputIdentity = nullptr;
    QLabel* m_inputGeometry = nullptr;
    QAction* m_sourceAction = nullptr;
    QAction* m_originalInputAction = nullptr;
    QString m_originalRevision;
    QString m_inputSummary;
    QJsonObject m_objectGraph;
    QJsonArray m_objectRegions;
    std::vector<QJsonArray> m_objectModules;
    QString m_objectInput;
    std::optional<double> m_objectOpacity;
    QLabel* m_measurements = nullptr;
    QLabel* m_operationState = nullptr;
    QFile m_log;
    QString m_logFailure;
    std::mutex m_logMutex;
    std::condition_variable m_logCondition;
    std::vector<QByteArray> m_logQueue;
    std::thread m_logWriter;
    bool m_logWriterRunning = false;
    bool m_logWriterStop = false;
    bool m_logWriterDone = false;
    std::condition_variable m_logDoneCondition;
    bool m_logFailureReported = false;
    // 关闭路径的布局写盘：并入日志写线程，StopLogWriter 退出前 join，保证落盘。
    bool m_layoutWritePending = false;
    QString m_layoutWritePath;
    QByteArray m_layoutWriteState;
    QByteArray m_layoutWriteGeometry;
    QString m_layoutWriteModule;
    int m_layoutWriteLocked = -1;
    bool m_layoutWriteFirst = false;
    // 测试记录导出：界面线程只做快照，写盘在日志写线程，完成后排队回界面线程。
    bool m_exportInProgress = false;
    bool m_exportPending = false;
    QString m_exportPath;
    QString m_exportFormat;
    QJsonObject m_exportRecords;
    // 布局缓存：只在值变化时写盘；关闭路径不做同步 sync。
    QByteArray m_savedLayoutState;
    QByteArray m_savedLayoutGeometry;
    QString m_savedLayoutModule;
    int m_savedLayoutLocked = -1;
    bool m_hasSavedLayout = false;
    QString m_feedbackText;
    QString m_lastOutcome;
    QLabel* m_startupFeedback = nullptr;
    bool m_settingsFailureReported = false;
    ResultReport* m_report = nullptr;
    bool m_observeQueued = false;
    bool m_observeFollowUp = false;
    bool m_visibilityQueued = false;
    bool m_closeRetryQueued = false;
    bool m_isReady = false;
    // 测试侧模态自动应答状态；未武装时产品弹窗照常阻塞真实 UI。
    QTimer* m_modalWatchdog = nullptr;
    QString m_modalContext;
    QString m_modalTitle;
    QString m_modalText;
    QString m_modalAnswer;
    bool m_modalSeen = false;
    bool m_modalAnswered = false;
    bool m_modalLate = false;
    int m_buildPhase=0;
    bool m_isClosing = false;
    QString m_failure;
    // 表面测定模式与预览生命周期。
    QString m_lastPageId;
    bool m_surfaceModeActive = false;
    bool m_surfacePreviewBusy = false;
    bool m_surfacePreviewStopping = false;
    bool m_surfacePreviewRestart = false;
    // 预览显示是否可能仍在场景中：成功完成置真，ClearPreview 发出后置假。
    // 页面退出只据此清理预览，不得因控件退出触碰正式结果。
    bool m_surfacePreviewDisplayed = false;
    bool m_surfacePreviewInputsConnected = false;
    std::uint64_t m_surfacePreviewRequestId = 0;
    int m_surfacePreviewSendCount = 0;
    QTimer* m_surfacePreviewDebounce = nullptr;
    // 当前预览平面：只保留一个切片的轮廓；平面/位置变化时丢弃旧轮廓并重算。
    QString m_surfaceContourViewId;
    std::array<double, 3> m_surfaceContourCursor{ 0.0, 0.0, 0.0 };
    bool m_surfaceContourCursorValid = false;
    // 预览请求→首帧可见的端到端计时（仅测试取证）。
    bool m_surfaceContourFramePending = false;
    QElapsedTimer m_surfaceContourFrameClock;
    // contour worker 完成后主动轮询 owner tick，避免 Host 空闲时挂接延迟到下一次被动更新。
    QTimer* m_surfaceContourPoll = nullptr;
    QElapsedTimer m_surfaceContourPollClock;
    void MaybeRequestContourForSliceChange();
    void UpdateSurfacePreviewRoiButton();
};
}
