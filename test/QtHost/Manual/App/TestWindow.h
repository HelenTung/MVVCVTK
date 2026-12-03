// 测试用途：组合场景、一个三维与三个切片视窗和功能参数，管理测试会话生命周期。
#pragma once
#include "TestSession.h"
#include "DatasetSessionManager.h"
#include "SessionRuntime.h"
#include "TestWorkflow.h"
#include "QtHostPump.h"
#include "Support/TestRecordWriter.h"
#include "Support/HostFieldSync.h"
#include "Modules/ModulePanel.h"
#include <QMainWindow>
#include <QLabel>
#include <QHash>
#include <QPointer>
#include <QStackedWidget>
#include <QFile>
#include <QElapsedTimer>
#include <QTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QVector>
#include <condition_variable>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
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
class QScrollArea;
class QOpenGLWidget;
class QTabWidget;
class QTableWidget;
class QToolBar;
class QToolButton;
class vtkRenderer;
namespace Manual {
class AlgorithmBusyDialog;
class ResultReport;
class ObjectBrowser;
class InputIdentityLabel;
class PrototypePage;
class SceneDeviceModel;
class TransferEditor;
class TopBarLayout;
class VolumeLayerSync;
class TestWindow final : public QMainWindow {
    using View = SessionView;
    SessionRuntime& GetRuntime() const { return *m_activeRuntime; }
public:
    explicit TestWindow(std::uint64_t budgetMiB = 0);
    ~TestWindow() override;
    void BuildSession();
    // C2-3b：创建/激活第二个数据集运行时；失败返回 nullptr/false 并保留现有结果。
    SessionRuntime* CreateRuntime(const QString& key, QString* error = nullptr);
    bool ActivateRuntime(const QString& key, QString* error = nullptr);
    bool RunWorkbenchWindowRebind(int rounds);
    // 测试钩子：A/B 真实数据切换、姿态隔离与切换耗时矩阵。
    void RunDatasetSessionMatrix(const QString& dir, const QString& bRaw,
        const QJsonArray& bDims, const QJsonArray& bSpacing, const QString& bType);
    // 测试钩子：双 runtime 源根/归属、选择镜像、未知/空源拒绝与跨源动作路由证据。
    void RunTreeSourcesMatrix(const QString& dir, const QString& bRaw,
        const QJsonArray& bDims, const QJsonArray& bSpacing, const QString& bType);
    // 测试钩子：多次表面测定的“表面”父节点定位端到端证据（全量/ROI/Clear 重测、
    // 裁切采用与切回、双运行时各自测定）。
    bool RunSurfaceParentProbe(const QString& dir, const QString& rawPath,
        const QJsonArray& rawDims, const QJsonArray& rawSpacing, const QJsonArray& rawOrigin,
        const QJsonArray& rawDirection, const QString& rawType);
    ModulePanel* GetModule(const QString& name) const;
    // 树端动作按 $sourceDatasetId 精确路由；空 ID 才走活动运行时。
    SessionRuntime* RuntimeForSource(const QString& sourceDatasetId) const;
    // 多源树 sourceDatasetId：dataset 身份 + 会话内唯一 runtime key，避免同一文件
    // 被两个 runtime 加载时 source 冲突；displayName 仍用 datasetId。
    static QString MakeSourceId(const QString& datasetId, const QString& runtimeKey);
    QString SourceIdForRuntime(SessionRuntime* runtime) const;
    ModulePanel* GetModuleForRuntime(SessionRuntime* runtime, const QString& name) const;
    PrototypePage* GetPageForRuntime(SessionRuntime* runtime, const QString& pageId) const;
    // 截图/脚本钩子：按原型页 id 或内部模块 id 切换参数页。
    void ShowPage(const QString& pageId);
    // 唯一用户导入入口：非模态弹窗；不切换到隐藏导入表单模型。
    void OpenImportDialog();
    // 当前可见页对应的后端模块；报告页没有模块。
    ModulePanel* ActivePanel() const;
    // 测试专用窄入口：按现有稳定页映射返回请求的原型页；不改变 GetPageWidget/ActivePage 的可见性。
    PrototypePage* GetPageWidgetForTest(const QString& pageId) const;
    TestRecordWriter& GetRecords() { return GetRuntime().records; }
    TestWorkflow& GetWorkflow() { return GetRuntime().workflow; }
    std::shared_ptr<VtkAppHostSession> GetSession() const { return GetRuntime().runtime.GetSession(); }
    // 页脚按钮移除后，测试与树端共用页面动作入口。
    bool InvokePageAction(const QString& pageId, const QString& actionId);
    bool IsPageActionEnabled(const QString& pageId, const QString& actionId) const;
    std::shared_ptr<HostFeatureEntry> GetTestFeature(std::string_view id) const { return GetRuntime().runtime.GetTestFeature(id); }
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
    // 取证链入口：本次加载/激活已到真实终态且 descriptor 与该激活匹配、工作流空闲。
    bool GetIsDataEvidenceReady(QString* reason = nullptr) const;
    // 本次意图的 Load/Activate 已明确失败/被拒；用于链入口快速失败，不盲等超时。
    bool GetIsDataEvidenceFailed(QString* reason = nullptr) const;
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
    void RunCropCheckMatrix(const QString& outputDir, bool checkSourceSwitchPublication = false);
    // Stage-15.2 模块A：裁切预览树、勾选显隐、任意节点续裁切与输入源选择器实拍取证。
    void RunCropTreeUxProbe(const QString& outputDir);
    // Stage-14 路 D：真实大体积数据上建立两个大尺寸裁切 ROI，走对象树复选框
    // 同时显示 → 截图 → 单独隐藏其一 → 截图，并记录 3D 完成耗时。
    void RunMultiRoiShowProbe(const QString& outputDir);
    // Stage-15 线 1：分析页 ROI 选择器直接选取活动裁切文档（选中时才零烘焙生成解析 ROI）。
    void RunCropRoiDirectProbe(const QString& outputDir);
    bool RunAlignmentUiProbe(const QString& outputDir, const QString& referencePath);
    // 真实数据表面结果删除：测定→删除→等待 Released，输出目录/内存/修订状态与截图。
    void RunSurfaceDeleteProbe(const QString& outputDir);
    // 反向探针：先真实生成壁厚派生，再删除表面，断言被阻止且节点保留；alignment 需夹具，未启用。
    void RunSurfaceDeleteProbeNegative(const QString& outputDir,const QString& mode);
    // I-16：两次正式结果 + 真实 combo 选择，断言历史只读/切回恢复；返回 false 表示 VERDICT=FAIL。
    bool RunSurfaceHistoryProbe(const QString& outputDir);
    bool RunAlgorithmBusyProbe();
    // Wave R4：按真实构造路径创建进度/加载浮窗，供 UI 不变量探针检查标题/对象名/几何。
    static QDialog* CreateAlgorithmBusyDialogForTest(TestWindow* owner);
    static bool ConfigureAlgorithmBusyDialogForTest(QDialog* dialog, const QString& message,
        std::optional<double> progress01, bool cancelable);
    static QDialog* CreateLoadStageDialogForTest(QWidget* owner);
    // 业务期 UI 卡顿测试专用六步总链：monitor-ready 后由 main 调用，六步+一致性+最终截图后退出。
    bool RunBusinessStallChain(const QString& outputDir, const QString& runNonce,
        const QString& consistencyDir, const QString& screenshotPath, const QString& rawPath,
        const QJsonArray& rawDims, const QJsonArray& rawSpacing, const QString& rawType,
        qint64 deadlineElapsedMs, QElapsedTimer* sharedClock, qint64* sharedSeq,
        const QString& processStartFileTimeUtc, QString* error);
    // I-16：场景树表面节点（surface:<mesh> / published:<ref>）切换读取目标；不激活/不重算。
    // 返回 true 表示已受理下发；blocked（busy/stale/歧义/跨源）返回 false 以便调用方重试。
    bool ActivateSurfaceTreeSelection(const QString& nodeId,const QString& ref);
    // 探针只读计数：VTK 场景对象与 ObjectBrowser 树项，用于删除前后对比。
    QJsonObject GetSceneObjectCounts() const;
    int GetObjectBrowserItemCount() const;
    // 测试钩子：逐形状保存 ROI（含特殊形状修复验证）。
    void RunRoiShapes(const QString& outputDir);
    // 测试钩子：真实数据 ROI 来源查询（手动 ROI 与裁切产出后 ROI）与树文本取证。
    void RunRoiSourceMatrix(const QString& outputDir);
    // 测试钩子：零件/孔隙批次收纳证据（分割、两次拆分、显隐耗时、重命名、截图）。
    void RunPartBatches(const QString& outputDir);    void RunRoiColorStates(const QString& outputDir);
    void RunRoiInputSummaryShot(const QString& outputDir);
    // 测试钩子：ROI 编辑与运算页签的点击闭环（编辑/并交差/形态学）。
    void RunRoiEditOp(const QString& outputDir);
    // Stage-14：真实体数据孔隙全卷/ROI 端到端探针（分阶段耗时日志由 feature 输出）。
    bool RunGapBottleProbe(const QString& outputDir, bool useRoi);
    // Stage-15 线 2：孔隙结果 3D 相机拖拽逐帧耗时、网格规模、显隐对照与拖拽/静止截图。
    bool RunGapDragBench(const QString& outputDir, bool useRoi);
    // 测试钩子：ROI 三维控制点逐形状真实拖动、截图与断言；cancelOnly 只跑可见 Cancel 专项。
    bool RunRoiBottleDragPerf();
    void RunRoiControl3D(const QString& outputDir, bool cancelOnly = false);
    int GetAutomationExitCode() const noexcept { return m_automationExitCode; }
    // 测试钩子：ROI 页面布局矩阵截图（面板宽度 × 窗口尺寸 × 四个页签）。
    void RunRoiLayoutSweep(const QString& outputDir);
    // 测试钩子：ROI 三档逐模式截图、切档自动切换与 HalfSpace 通用操作隐藏证据。
    void RunRoiTierModeShots(const QString& outputDir);
    // 测试钩子：每个创建/运算模式连同参数区一起入镜（等直方图就绪后截图）。
    void RunRoiParamsShots(const QString& outputDir);
    // 测试钩子：输出参数页真实 QScrollArea/控件矩形与横向滚动范围，供溢出验收。
    void DumpParamsGeometry(const QString& tag);
    // 测试钩子：核实对象适用性只按当前任务/运算输入解析，且档位不改写编辑目标形状。
    void RunRoiShapeResolution(const QString& outputDir);
    // 测试钩子：统一联动探针（控件→Host→关联控件）。
    void RunSyncProbe(const QString& outputDir);
    // 测试钩子：ROI 遮挡证据；内部/包裹盒 + 相机方位 + 三维呈现方式截图。
    void RunOcclusionEvidence(const QString& outputDir);
    bool IsStateReady() const { return m_stateReady; }
    // 浮出/悬浮的 dock 与菜单是独立顶层窗口，截图时按屏幕位置合成。
    QList<QWidget*> GetOverlayWidgets() const;
    // Stage-15.3：弹窗注册到截图合成清单；VgmaxDialog 显示/隐藏时自动调用。
    void RegisterOverlayWidget(QWidget* widget);
    void UnregisterOverlayWidget(QWidget* widget);
    // Stage-15.3 受控访问接口：Lane B/C/D 不再修改 TestWindow。
    std::shared_ptr<VtkAppHostSession> GetHostSession() const { return GetSession(); }
    ModulePanel* PanelForPage(const QString& pageId) const;
    vtkRenderWindow* GetRenderWindow(const QString& viewId = QStringLiteral("primary-3d")) const;
    vtkRenderer* GetRenderer(const QString& viewId = QStringLiteral("primary-3d")) const;
    QJsonObject GetObjects() const { return m_objectGraph; }
    ObjectBrowser* GetObjectBrowser() const { return m_objects; }
    QDialog* GetReportWindow() const { return m_reportWindow; }
    QDialog* GetStatisticsWindow() const { return m_statisticsWindow; }
    std::uint64_t InvokeHostAction(const QString& pageId, const QString& actionName,
        const QJsonObject& params = {}, ModulePanel::Completion onComplete = {});
    void SetStatusMessage(const QString& text, const char* tone = "neutral");
    // 右栏辅助属性页（相机/灯光等）：不进入 m_pages，不触发 SyncNavigation 的页面退出。
    void RegisterAuxiliaryPage(const QString& id, QWidget* page, const QString& title = {});
    void ShowAuxiliaryPage(const QString& id);
    void HideAuxiliaryPage();
    bool IsAuxiliaryPageVisible() const;
    // 页面/对象刷新入口（原私有实现公开，供扩展使用）。
    void RefreshObjects();
    QWidget* GetPageWidget(const QString& pageId) const;
    bool StopSession();
    // 关闭控制器只读状态（测试宿主，不进入 SDK）：链按关闭归属决定最终退出。
    bool IsShutdownRequested() const noexcept { return m_closeRequested; }
    bool IsShutdownSettled() const noexcept { return m_closeSettled || m_closeTimedOut; }
    int GetShutdownExitCode() const noexcept { return m_closeSettled && !m_closeTimedOut ? 0 : 1; }
    void SaveLayout();
    void RestoreLayout();
    void ResetLayout();
    // 测试钩子：按原型逻辑画布（1924x1061；左树 240、右栏 384、直方图 244）设置客户区与 Dock 几何。
    void ApplyPrototypeGeometry();
    // 视图布局：0 默认四宫格、1 仅3D、2 左大、3 右大、4 上大、5 下大。
    void SetViewLayout(int layout);
    void SetActiveView(int index);
    // 测试钩子：按“屏幕像素/体素”设置三个切片视图的平行投影缩放并立即绘制。
    void SetSliceZoomPixelsPerVoxel(double pixelsPerVoxel);
    // 测试钩子：切换三个切片视图的重采样插值（linear/cubic/nearest），用于放大画质评估。
    void SetSliceInterpolation(const QString& mode);
    // 表面结果就绪后的默认显示：3D 只显示表面网格，2D 保留灰度与截线。
    void ApplySurfaceDisplayDefault(bool replay = false);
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
    // 测试钩子：Batch 17 UI 链模拟需要与手工操作相同的场景树选中/显隐/右键动作路径。
    // 只暴露既有唯一 ObjectBrowser 指针，不复制目录模型，也不改变树行为。
    ObjectBrowser* GetObjectBrowserForTest() const { return m_objects; }
    bool IsSurfacePreviewShown() const { return GetRuntime().surfacePreviewDisplayed; }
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
    std::uint64_t GetUpdateCount() const { return GetRuntime().pump.GetUpdateCount(); }
    std::uint64_t GetRenderCount() const { return GetRuntime().pump.GetRenderCount(); }
    QJsonObject GetDiagnostics() const;
    void SetSynchronousSpan(const QString& phase,qint64 ns);
    // 测试记录导出为同步原子写盘：返回 true 时文件已提交，可直接读取。
    bool ExportTestRecords(const QString& path, const QString& format, QString& error);
    // 最近一次成功表面偏差记录的 HTML/CSV 导出；path 为空时由调用方打开非模态文件选择。
    bool ExportLatestDeviationReport(const QString& path, QString& error);
    // REMED-3H Stage 2C 的 UI/报告/导入低成本回归；不依赖真实 CT 数据。
    bool RunRemediationUiProbe(const QString& outputDir);
    // 测试钩子：固定参数停靠面板宽度，用于窄面板布局取证。
    void SetParameterDockWidth(int width);
protected:
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void moveEvent(QMoveEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
private:
    // 关闭控制器：一次关闭请求对应单一在途尝试，失败按 100 ms 节奏重试，
    // 直到 Host 停止（Closed）或达到内部上限（TimedOut）。仅测试宿主。
    void AttemptClose();
    void ArmCloseRetry();
    void OnCloseRetryTick();
    void HandleCloseTimeout();
    void FinishClose(QCloseEvent* event);
    bool IsCloseTimedOut() const;
    // 关闭控制器的阶段化 StopSession：每次只推进一个有界步骤，未完成返回 false，
    // 由既有 100 ms 重试继续；不改变其它调用方的同步 StopSession 语义。
    bool StopSessionPhased();
    std::vector<SessionRuntime*> GetOwnedRuntimes() const;
    void ResetPhasedStop();
    // 关闭或切换 runtime 时作废已排队的 deferred 内容显隐回调并清零计数。
    void ResetDeferredContentViewSync();
    void AppendLog(const QString& message, const QString& module = "工作台");
    void WriteLogBatch(std::vector<QByteArray> batch);
    void WriteLayoutNow(const QString& path,const QByteArray& state,const QByteArray& geometry,const QString& module,int locked,bool first,const QByteArray& centralLayout);
    bool WriteExportNow(const QString& path,const QString& format,QJsonObject records,QString& error);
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
    void SyncRoiDraftForm();
    // 每运行时记录/泵/工作流回调；非活动运行时只写自身状态并置脏。
    void WireRuntimeCallbacks(SessionRuntime& runtime);
    void RefreshAlgorithmBusyDialog();
    void HideAlgorithmBusyDialog();
    void CenterAlgorithmBusyDialog();
    // 把外层堆栈与活动指针重绑到当前运行时；C2-3b 切换时复用。
    void BindActiveRuntimeUi();
    // 为当前活动运行时建模块页面与工作流 UI 回调；供首次启动和第二个运行时复用。
    void BuildRuntimePages();
    void WireRuntimeWorkflowUi();
    void RefreshActiveRuntimeUi();
    void ImportDataset(SessionRuntime* owner, const QJsonObject& params,
        std::function<void(const QString&, const QJsonObject&)> complete);
    bool CreateEmptyDatasetRuntime(QString* error);
    void CloseAdoptedDataset(const QString& key, const QString& original);
    void RetireDatasetRuntime(const QString& key, std::function<void()> onRetired = {});
    void FinishRetiringDatasetRuntime();
    void DestroyRuntimePages(SessionRuntime& runtime);
    void PumpBackgroundRuntimes();
    void NavigateTo(const QString& pageId);
    void RefreshTopBarAvailability();
    // 立即刷新活动运行时导入页页脚：数据集上限/占用变化不等待 200 ms 观察周期。
    void RefreshImportFooterState();
    void SyncNavigation();
    // 表面测定模式：进入异步预览当前阈值，离开停止在途预览并清理显示。
    void EnterSurfaceMode();
    void LeaveSurfaceMode();
    // 页面退出只结束该页的控件/候选会话，不删除正式算法结果。
    void LeaveModeSession(const QString& pageId, bool changingPage = false);
    // 当前切片平面/游标变化时重算 contour 预览。
    void MaybeRequestContourForSliceChange();
    // 预览是否可用时同步页脚 ROI 按钮显隐。
    void ConnectSurfacePreviewInputs();
    void RequestSurfacePreview();
    void SendSurfacePreview();
    // 自动估计完成后用成熟 ISO 重新请求轻量轮廓；手动阈值不覆盖用户输入。
    void SyncSurfacePreviewIso();
    bool IsCurrentSurfacePreview(const SessionRuntime* runtime, std::uint64_t epoch) const;
    void PollSurfaceContour(SessionRuntime* runtime, std::uint64_t epoch, int expected);
    void ClearSurfacePreviewDisplay();
    // 正式表面计算在途时不得补发自动预览，否则正式结果落地后会被排队预览覆盖。
    bool SurfaceFormalBusy() const;
    // 正式结果显示已启用（有正式网格且总显隐/图层至少一层可见）时，预览不得覆盖正式。
    bool CanAutoPreviewSurface() const;
    // 测试钩子：进入/离开/切页/快速改阈值的表面模式时序与 2D 截线颜色取证。
    // 声明在 public 区，供 main.cpp 的交互入口调用。
    PrototypePage* ActivePage() const;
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
    void SyncTransferContext(bool reopening = false);
    void SetTransferSelection(const QString& key);
    // 把统一节点列表推给直方图折线覆盖层；绑定直方图的拖动/增删/改色回调。
    void SyncTransferNodes();
    void BindTransferHistogram();
    void UpdateStopCommand();
    void UpdateInputIdentity();
    // 统一报告导出入口：报告页控件一律从 m_resultsPage 取，文件名强制转绝对路径。
    QPushButton* PrepareReportExport(const QString& path);
    // 表面结果删除：预检依赖后依次取消长期保留、停止使用并兜底图级卸载；失败保留结果。
    void DeleteSurfaceResult(ModulePanel* page,const QJsonObject& values,const QString& objectId,bool isConfirmed);
    // SEC-214：历史表面按唯一 generation 整代删除；只解除目标 A 自身显示/保留，外部依赖阻止。
    bool DeleteSurfaceGeneration(ModulePanel* page, const QJsonObject& values,
        const QString& objectId, bool isConfirmed = false);
    // 所有测试侧 SetDisplayedGeneration 调用共用：成功记录实际显示代/source，失败或不可读清 known。
    bool ApplySurfaceDisplayedGeneration(const QString& generation,const QString& active,
        const QString& purpose,QString* error);
    void CommitSurfaceDisplayTracking(const QString& generation,const QString& source,
        const QString& active,const QString& purpose);
    void InvalidateSurfaceDisplayTracking(const QString& reason);
    void SyncSurfaceDisplayTracking(const QJsonObject& state);
    // 只读：当前显示被历史表面代覆盖（已知显示代 != 当时的活跃正式代）。
    bool IsHistoricalSurfaceDisplayed() const
    {
        return m_surfaceDisplayedKnown && m_surfaceDisplayedGeneration != m_surfaceTrackingActive;
    }
    void LogSurfaceDeleteSettled(const QString& mesh,const QString& scope);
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
        // 本模式的页面/弹窗动作全集；菜单可只展示部分（高级工具只露出弹窗入口）。
        QVector<QAction*> navActions;
    };
    // 本次 OpenRaw 的证据意图：只认本次 Load/Activate 记录，不靠全局最新记录。
    struct DataEvidenceIntent final {
        bool isValid = false;
        SessionRuntime* runtime = nullptr;
        QString datasetId;
        QString sourceId;
        QString acceptedRevision;
        // 本次意图的确定性失败原因（如有），供证据门禁有界失败；不参与 ready 判定。
        QString failureReason;
        std::uint64_t loadOperationId = 0;
        std::uint64_t activationOperationId = 0;
    };
    DataEvidenceIntent m_dataEvidence;
    // 当前活动数据集运行时；阶段 2 由管理器按 key 持有多份并切换活动指针。
    DatasetSessionManager m_sessionManager;
    // 首次启动的运行时在 BuildSession 时移交给管理器；禁用管理器时由本对象持有。
    std::unique_ptr<SessionRuntime> m_bootstrapRuntime;
    SessionRuntime* m_activeRuntime = nullptr;
    // 测试侧 runtime key（default/B），供 sourceDatasetId 无碰撞组合；不扩 Manager。
    QHash<SessionRuntime*, QString> m_runtimeKeys;
    quint64 m_nextUiDatasetId = 0;
    bool m_datasetImportPending = false;
    QString m_closingAdoptedDatasetKey;
    QString m_retiringDatasetKey;
    std::function<void()> m_onDatasetRetired;
    // QVTK 控件与布局 frame 只有一套；每个运行时的 window 独立。
    std::vector<ViewSlot> m_viewSlots;
    // ROI 视图工具拖动时的实际帧时间戳（ms），用于 P50/P95 帧间隔统计。
    bool m_dragCapture = false;
    std::vector<qint64> m_dragFrames;
    // 旋转帧间隔采样（仅测试钩子）。
    bool m_isMeasuringRotation = false;
    QElapsedTimer m_rotationClock;
    std::vector<qint64> m_rotationTimes;
    std::vector<Mode> m_modes;
    // 场景设备前端模型：按运行时隔离；运行时销毁时清理，避免悬空指针。
    std::unique_ptr<SceneDeviceModel> m_sceneDevices;
    // 外层只承载每运行时容器；m_pages 等指针始终指向活动运行时。
    QStackedWidget* m_pageOuter = nullptr;
    // Stage-15.3：右栏辅助属性页堆栈（相机/灯光等），与模块页互斥显示。
    QStackedWidget* m_auxPages = nullptr;
    QHash<QString, QWidget*> m_auxPageById;
    QHash<QString, QString> m_auxPageTitles;
    QVector<QPointer<QWidget>> m_overlayWidgets;
    QStackedWidget* m_browserOuter = nullptr;
    QStackedWidget* m_statisticsOuter = nullptr;
    QStackedWidget* m_grayOuter = nullptr;
    QStackedWidget* m_pages = nullptr;
    QStackedWidget* m_browsers = nullptr;
    QStackedWidget* m_statisticsPages = nullptr;
    QStackedWidget* m_grayPages = nullptr;
    QMetaObject::Connection m_pageCurrentConnection;
    ObjectBrowser* m_objects = nullptr;
    // 唯一场景树右键“设置为 ROI 输入”的显式快照（Host 侧仅用于失效事件与日志；
    // 页面 m_roiInputRefs 仍是执行数据源）。普通选择不写这里。
    QStringList m_boundRoiInputNames;
    QStringList m_boundRoiInputRefs;
    QString m_boundRoiInputPrimary;
    QString m_boundRoiInputSource;
    QString m_boundRoiInputRevision;
    // 对象树取消勾选裁切结果会回到该文档自己的原始体；这一次工作输入切换
    // 不应触发“旧裁剪文档关闭”的临时保护（文档源与新输入一致）。
    QString m_cropKeepDocumentInput;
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
    // Wave R4.1：摘要卡片限高滚动容器；表格不再被多行摘要挤成矮盒。
    QScrollArea* m_reportSummaryScroll = nullptr;
    QTableWidget* m_reportTable = nullptr;
    // Wave R4.1：报告页可见 1x1 GL 保活控件，防止 Qt 退回报废的 GDI 刷新路径。
    QOpenGLWidget* m_reportKeeper = nullptr;
    QDialog* m_reportWindow = nullptr;
    QDialog* m_statisticsWindow = nullptr;
    QTabWidget* m_statisticsTabs = nullptr;
    PrototypePage* m_resultsPage = nullptr;
    // 报告页：从真实操作记录中选结果，生成 HTML 并写入选定路径。
    QString m_reportSelection;
    void RefreshReportEntries();
    QJsonObject SelectedReportRecord() const;
    void UpdateReportWorkspace();
    void UpdateReportExportState();
    bool ExportSelectedReport(const QString& path, const QString& format, QString& error);
    // 界面表、HTML 与 CSV 共用的导出路径：调用方传入已选/已定位的测量记录。
    bool ExportReportRecord(const QJsonObject& record, const QString& path, const QString& format, QString& error);
    QJsonObject FindLatestDeviationRecord() const;
    void ShowDeviationExportDialog();
    QString BuildReportHtml(const QJsonObject& record) const;
    QString BuildReportCsv(const QJsonObject& record) const;
    // 报告引用参数（ROI/表面/父结果）转可读名称；无法解析时给类别占位，绝不回显修订哈希。
    QString ReportReferenceText(const QString& key, const QString& text) const;
    void WireReportPage();
    QTimer m_layoutTimer;
    QTimer m_responseTimer;
    // 非活动数据集每 100 ms 推进一次 Host.Update；只更新不绘制，避免后台任务停摆。
    QTimer m_backgroundTick;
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
    int m_graySavedHeight = 240;
    bool m_grayRestoreHeightOnShow = false;
    void RestoreGrayExpandedHeight();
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
    // 场景树与模块结果目录双向镜像选择时的重入保护；不写业务状态。
    bool m_syncingTreeSelection = false;
    QString m_objectInput;
    std::optional<double> m_objectOpacity;
    // 场景设备前端状态不在后端目录缓存判据内；用模型修订号触发对象树重投影。
    quint64 m_objectSceneDevicesRevision = 0;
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
    QByteArray m_layoutWriteCentral;
    QString m_layoutWriteModule;
    int m_layoutWriteLocked = -1;
    bool m_layoutWriteFirst = false;
    // 测试记录导出：调用线程同步快照并 QSaveFile 原子写盘，返回时文件已提交。
    bool m_exportInProgress = false;
    // 布局缓存：只在值变化时写盘；关闭路径不做同步 sync。
    QByteArray m_savedLayoutState;
    QByteArray m_savedLayoutGeometry;
    QByteArray m_savedLayoutCentral;
    QString m_savedLayoutModule;
    int m_savedLayoutLocked = -1;
    bool m_hasSavedLayout = false;
    QString m_feedbackText;
    QString m_lastOutcome;
    // 上一次已处理的表面树节点 id，避免观测回填/重复选中反复下发选择。
    QString m_lastSurfaceTreeSelection;
    // SEC-214：最后成功显示代/源；只在 SetDisplayedGeneration 成功后提交，known=false 时删除拒绝。
    QString m_surfaceDisplayedGeneration;
    QString m_surfaceDisplayedSource;
    QString m_surfaceTrackingActive;
    std::uint64_t m_surfacePreviewEpoch = 0;
    std::uint64_t m_discardedSurfacePreviewCompletions = 0;
    // 最近一次轻量轮廓请求实际使用的 ISO；0 表示尚无有效请求。
    double m_surfacePreviewRequestedIso = 0.0;
    // 自动估计成熟后，下一次轻量轮廓请求优先使用的 ISO；>0 时消费一次。
    double m_surfacePreviewIsoOverride = 0.0;
    bool m_surfaceDisplayedKnown = false;
    QLabel* m_startupFeedback = nullptr;
    bool m_settingsFailureReported = false;
    ResultReport* m_report = nullptr;
    bool m_observeQueued = false;
    bool m_measurementsPending = false;
    QElapsedTimer m_observeClock;
    QElapsedTimer m_roiDraftFormClock;
    bool m_visibilityQueued = false;
    // 关闭控制器状态（测试宿主）：Requested→RetryPending→Closed/TimedOut。
    QTimer m_closeRetryTimer;
    bool m_closeRequested = false;
    bool m_closeSettled = false;
    bool m_closeTimedOut = false;
    // 关闭被接受后已由关闭控制器隐藏主窗口；超时会恢复显示，避免不可见进程。
    bool m_closeHidden = false;
    int m_closeAttempts = 0;
    std::chrono::steady_clock::time_point m_closeRequestedAt{};
    std::chrono::steady_clock::time_point m_closeDeadline{};
    // 仅测试 trace/单飞断言用；不改变关闭语义。
    bool m_closeAttemptInFlight = false;
    // 阶段化停止状态（仅关闭控制器使用）。
    int m_stopPhase = 0;
    std::size_t m_stopReportIndex = 0;
    std::vector<QString> m_stopReportIds;
    std::size_t m_stopModuleIndex = 0;
    bool m_stopModulesBusy = false;
    std::vector<ModulePanel*> m_stopModules;
    std::vector<SessionRuntime*> m_stopRuntimes;
    std::size_t m_stopRuntimeIndex = 0;
    QJsonObject m_stopCurrentDescriptor;
    std::size_t m_stopViewIndex = 0;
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
    QPointer<AlgorithmBusyDialog> m_algorithmBusyDialog;
    QPointer<ModulePanel> m_algorithmBusyPanel;
    bool m_isClosing = false;
    // 切离“表面默认隐藏体内容”的源后，内容显隐恢复走 deferred singleShot 下发
    // View.SetContentVisible；受脚本驱动的显示命令必须等它落地，否则会与随后的
    // View.Set 撞同一 App 视图事务修订，被 Host 完成门禁误判为失败。
    // 计数覆盖每个已排队的 deferred 回调，代次在关闭/切 runtime 时作废旧回调；
    // 等待方只看计数，回调仅在代次一致时递减，杜绝下溢和旧回调误清新计数。
    int m_deferredContentViewSyncPending = 0;
    quint64 m_deferredContentViewSyncGeneration = 0;
    std::unique_ptr<TopBarLayout> m_topBarLayout;
    std::unique_ptr<VolumeLayerSync> m_volumeLayerSync;
    QString m_failure;
    int m_automationExitCode=0;
    // OpenRaw 在窗口未就绪/Data 模块未建时等待重试；避免静默 return 导致启动加载丢失。
    int m_openRawPendingAttempts = 0;
};
}
