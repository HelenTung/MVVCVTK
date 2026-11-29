// 测试用途：构建功能操作表单并分派实际请求，保持中文显示与内部用例标识分离。
#pragma once
#include "App/TestSession.h"
#include "Data/RoiTypes.h"
#include "App/TestWorkflow.h"
#include "Support/TestRecordWriter.h"
#include "Support/JsonInput.h"
#include <QComboBox>
#include <QFormLayout>
#include <QPlainTextEdit>
#include <QLabel>
#include <QWidget>
#include <QMap>
#include <QSet>
#include <QPointer>
#include <functional>
#include <chrono>
#include <optional>
#include <map>
#include <set>
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
class QGridLayout;
class QGroupBox;
class QScrollArea;
class QVBoxLayout;
class QSplitter;
class QLineEdit;
class QTabWidget;
class QToolButton;
class QMenu;

namespace Manual {
class ParameterEditor;
class ColorLegendEditor;
struct TestContext { TestSession& runtime; TestWorkflow& workflow; TestRecordWriter& records; };
struct ReadTaskConfig final {
    // 工作台私有默认值沿用 business-measurement 场景的一小时长测期限，可按任务覆盖。
    std::chrono::milliseconds timeout{std::chrono::hours(1)};
    std::optional<std::chrono::nanoseconds> preparationTime;
    // 只供私有确定性回归替换时钟，须线程安全；正式任务使用 steady_clock。
    std::function<std::chrono::steady_clock::time_point()> getNow;
    // 所属线程在成功、失败或取消释放读槽后调用，先于终态发布。仅用于清理本地状态。
    std::function<void()> onFinished;
};
struct ReadTaskContext final {
    ReportCheckpoint checkpoint;
    // 线程安全；取消与期限共享任务仲裁状态，提交开始后均不再接纳。
    std::function<bool()> getCancelled;
    // 工作线程内同步调用 publish；取消/期限先胜出时不调用它，提交先开始时不再撤回。
    // publish 仅提交线程私有文件，不访问 Host 或界面；接纳提交不保证替换一定成功。
    std::function<void(const std::function<void()>&)> commit;
};
struct AlgorithmActivity final {
    std::uint64_t operationId = 0;
    QString message;
    QString action;
    QString requestId;
    QString cancelAction;
    QJsonObject cancelParameters;
    std::optional<double> progress01;
};

class ModulePanel : public QWidget {
public:
    using Action = std::function<void(std::uint64_t, const QJsonObject&)>;
    ModulePanel(TestContext context, QString name, QWidget* parent = nullptr);
    ~ModulePanel() override;
    QWidget* GetBrowser() const;
    QTreeWidget* GetCatalogTree() const { return m_nodes; }
    QTreeWidget* GetSceneTree() const { return m_scene; }
    QJsonArray GetObjectNodes(const QString& partSearch = {}, const QSet<QString>& retainedParts = {}) const;
    void AttachAction(const QString& name, const QJsonObject& defaults, Action action,
        TestPolicy policy = TestPolicy::Change, bool exitTools = false);
    using Completion = std::function<void(const QString&, const QJsonObject&)>;
    std::uint64_t SendAction(const QString& name, const QJsonObject& params, Completion onComplete = {});
    // 测试侧读取动作记录（含 admission 的 requestId），用于取消失败/在途预览。
    QJsonObject GetRecord(std::uint64_t id) const { return m_context.records.GetRecord(id); }
    // 参数清单导出：json 保持既有结构，csv 由前端把参数对象扁平化为表格。
    bool ExportParameters(const QString& action, const QString& path, const QString& format);
    void SetComplete(std::uint64_t id, const QString& status, QJsonObject result = {});
    void SetAdmission(std::uint64_t id, bool accepted, QJsonObject raw = {});
    // 同步启动；忙或配置非法时抛异常，不调用 onSucceeded。任务期限在此冻结。
    // onSucceeded 仅成功时由所属线程定时器调用，不会在本函数返回前执行，随后发布终态记录。
    // 回调内可查询/请求 Stop；当前任务仍占用读槽，新读会拒绝，Stop 可返回待重试。
    void StartReadTask(std::uint64_t id, QString status,
        std::function<QJsonObject(const ReadTaskContext&)> work,
        std::function<void()> onSucceeded = {}, ReadTaskConfig config = {});
    std::size_t CancelReadTasks();
    // 页面级后台只读任务：不写动作记录、不占用业务动作读槽；新任务会安全取消旧任务。
    // 完成回调在所属线程执行，只有仍是当前任务时才会调用；被取代/取消的任务不再回调。
    using BackgroundReadCompletion = std::function<void(bool isSucceeded, const QJsonObject& result)>;
    void StartBackgroundReadTask(std::function<QJsonObject(const ReadTaskContext&)> work,
        BackgroundReadCompletion onFinished, ReadTaskConfig config = {});
    void CancelBackgroundReadTask();
    bool GetHasBackgroundReadTask() const { return !m_backgroundTasks.empty(); }
    void SetState(const QJsonObject& value);
    void SetNotice(const QString& text);
    void SetFeedback(const QString& text, const char* tone = "neutral");
    QString GetFeedback() const;
    QString GetNotice() const { return m_notice; }
    // admissionTarget 只写测试记录诊断字段，供证据链精确绑定本次真实激活目标；
    // 不改变 Host 请求/产品契约。
    void SendHost(std::uint64_t id, HostRequest&& request, const QString& admissionTarget = {});
    void SetInput(std::uint64_t id, const DataRevisionRef& revision);
    void SetParameters(const QString& action, const QJsonObject& values);
    void SetParameterPatch(const QString& action, const QJsonObject& patch);
    // 只写参数编辑器草稿：不改当前动作/参数页，不观察、不刷新、不抢焦点。
    // GetActionParameters/Collect 直接读 form 值，供页面的默认值投影使用。
    void UpdateActionDraftSilently(const QString& action, const QJsonObject& patch);
    QJsonObject GetParameters() const;
    ParameterEditor* GetParameterEditor(const QString& action) const;
    QJsonObject GetObservedState() const { return m_observed; }
    QJsonObject GetActionParameters(const QString& action) const;
    void SendBusinessAction(const QString& action, bool usesOutput = false, Completion onComplete = {});
    BusinessStatistics* GetStatisticsWidget() const { return m_statistics; }
    BusinessStatistics* GetGrayStatisticsWidget() const { return m_grayStatistics; }
    void RefreshStatistics();
    void RefreshGrayStatistics();
    std::optional<std::array<float, 2>> GetGapScalarRange(const ImageDescriptor& input) const;
    // 直方图“显示 ISO”标线的统一提交点；只有显示页持有对应的 Set 链。
    void ApplyDisplayIso(double value);
    void ShowSources(DataRevisionRef root);
    QString GetName() const { return m_name; }
    QString GetDisplayName() const;
    QString GetUiActionDisabledReason(const QString& action, bool checkRequirements = true) const;
    // 执行失败对用户可见的唯一中文说明：原始英文/技术串留在记录与诊断，页面只显示
    // 可操作引导；失败横幅与业务回执共用同一份判定，避免两处话术漂移。
    static QString GetExecutionFailureText(const QString& moduleName, const QString& status,
        const QJsonObject& result);
    void ShowColorEditor(const QPoint& position,const QString& viewId={});
    std::function<QJsonObject()> getColorParameters;
    std::function<QString()> getColorDescription;
    std::function<QPointF(const QString&)> getColorPosition;
    std::function<QString()> getColorSurface;
    std::function<void(bool)> setColorVisible;
    std::function<void(const QString&,bool,int)> setViewLegend;
    void SelectAction(const QString& action);
    void SetInitialAction(const QString& action);
    bool SelectNodeGroup(const QString& id);
    bool SelectPartTarget(const QJsonObject& binding);
    void RefreshWorkflow();
    void Observe(bool refresh = true);
    // 后台模块只在状态修订号变化时观察；结果对象很多时避免每帧重建大投影。
    void ObserveIfChanged();
    std::optional<AlgorithmActivity> GetAlgorithmActivity() const;
    std::function<void()> onAlgorithmActivityChanged;
    std::function<std::optional<double>(const QString& requestId)> getAlgorithmProgress;
    // ROI 参数更新与取种预览也可从 Host 输入启动，未必有工作台动作记录。
    std::function<QString()> getRunningRoiAction;
    bool GetHasPending() const { return !m_pending.empty(); }
    bool observeInBackground = false;
    void SetDroppedPath(const QString& path);
    QString GetCurrentAction() const { return m_currentAction; }
    QString GetParameterAction() const { return m_parameterAction; }
    QStringList GetActions() const;
    std::shared_ptr<VtkAppHostSession> GetSession() const { return m_context.runtime.GetSession(); }
    TestContext GetContext() const { return m_context; }
    std::function<void()> onObserve;
    std::function<QJsonObject()> getRoiDraftGeometry;
    std::function<void(bool)> setRoiPageActive;
    std::function<RoiError(const QJsonObject&)> applyRoiDraftParameters;
    // 观测摘要变化：原型页据此同步只读选择器/标签与控件启停（I-16 阶段 A）。
    std::function<void(const QJsonObject&)> onStateChanged;
    std::function<void(const QString&,const QJsonObject&)> onParametersEdited;
    std::function<bool()> onStatistics;
    std::function<bool()> onGrayStatistics;
    std::function<GrayStatisticsScope()> getGrayScope;
    // 体渲染节点模式：直方图标线选择/拖动转发给传输函数窗口。
    std::function<bool(const QString&, double)> onTransferMarker;
    void SetTransferMode(bool enabled) { m_transferMode = enabled; }
    bool IsTransferMode() const { return m_transferMode; }
    void SetTransferSelection(const QString& key) { m_transferSelection = key; }
    QString GetTransferSelection() const { return m_transferSelection; }
    std::function<void()> onStop;
    // 关闭会话时释放分页快照；页面和业务完成回调仍保留到 Host 停止完成。
    std::function<void()> onSessionClosing;
    // On the owner thread, invalidate page intent before closing or returning
    // a crop document. The page callback updates UI state without sending actions.
    std::function<void()> onCropDocumentStopping;
    std::function<void(const QString&)> onCropDocumentStopped;
    std::function<void()> onCropToolsExited;
    QString stopDescription;
    std::function<void(const QString&)> onMessage;
    // 直方图标线等非表单途径改了草稿后，通知当前原型页把草稿值回填到可见字段。
    std::function<void()> onDraftChanged;
    void NotifyDraftChanged() { if (onDraftChanged) onDraftChanged(); }
    // 孔隙直方图拖动（背景/材料/检出阈值）：同步通知原型页标记用户手改并回填字段，
    // 只用于 onMarker 交互；参数表单/导航的 SetParameterPatch 不触发。
    std::function<void(const QString& key, double value)> onGapHistogramMarkerEdit;
    // 最后一个在途请求结束时通知一次；接收方走既有观察队列合并，不在此同步刷新。
    std::function<void()> onPendingDrained;
    std::function<QString(const QString&, const QJsonObject&)> validateAction;
protected:
    TestContext m_context;
    void showEvent(QShowEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
private:
    void QueueFocusOrder();
    bool m_focusOrderQueued=false;
    class ReadTask;
    std::map<std::uint64_t, std::unique_ptr<ReadTask>> m_readTasks;
    // 页面级后台只读任务按代次保存；被取代的任务先取消，待 worker 退出后由定时器回收。
    std::map<std::uint64_t, std::unique_ptr<ReadTask>> m_backgroundTasks;
    std::uint64_t m_backgroundSerial = 0;
    struct Entry { QJsonObject defaults; Action action; TestPolicy policy; bool exitTools = false; };
    QString m_name;
    QString m_notice;
    QPointer<ColorLegendEditor> m_colorEditor;
    std::map<QString, Entry> m_entries;
    QString m_currentAction;
    std::set<std::uint64_t> m_pending;
    std::uint64_t m_algorithmId = 0;
    std::map<std::uint64_t, Completion> m_completions;
    QJsonObject m_observed;
    // 每次模块状态更新递增；后台观察据此跳过无变化帧。
    std::uint64_t m_observeRevision = 1;
    std::uint64_t m_lastObservedRevision = 0;
    QTreeWidget* m_nodes = nullptr;
    QTreeWidget* m_scene = nullptr;
    QTreeWidget* m_sources = nullptr;
    QLabel* m_businessStage = nullptr;
    QLabel* m_businessNext = nullptr;
    QLabel* m_businessSource = nullptr;
    QLabel* m_businessDisplay = nullptr;
    QLabel* m_executionMessage = nullptr;
    QPushButton* m_primary = nullptr;
    QPushButton* m_viewReport = nullptr;
    BusinessStatistics* m_statistics = nullptr;
    BusinessStatistics* m_grayStatistics = nullptr;
    QWidget* m_nextActions = nullptr;
    QGridLayout* m_nextLayout = nullptr;
    QStringList m_nextActionIds;
    QTabWidget* m_browser = nullptr;
    QComboBox* m_parameterTabs = nullptr;
    QComboBox* m_taskTabs = nullptr;
    QString m_taskGroup;
    QMap<QString,QString> m_taskSelections;
    QString m_parameterAction;
    bool m_transferMode = false;
    QString m_transferSelection;
    QLabel* m_noticeLabel = nullptr;
    QLabel* m_operationTitle = nullptr;
    QLabel* m_operationDescription = nullptr;
    QToolButton* m_help = nullptr;
    QToolButton* m_moreOperations = nullptr;
    QMenu* m_operationMenu = nullptr;
    QWidget* m_commandArea = nullptr;
    QVBoxLayout* m_commandLayout = nullptr;
    QWidget* m_currentCommands = nullptr;
    QLabel* m_feedback = nullptr;
    QString m_feedbackText;
    QString m_feedbackTone="neutral";
    bool m_commandHeightQueued=false;
    std::map<QString, QWidget*> m_commandRows;
    std::map<QString, QLabel*> m_requirements;
    QWidget* m_requirementArea = nullptr;
    QToolButton* m_requirementToggle = nullptr;
    QGridLayout* m_requirementCommands=nullptr;
    QLabel* m_currentRequirement = nullptr;
    QLineEdit* m_nodeSearch = nullptr;
    QSet<QString> m_searchExpanded;
    bool m_isSearching = false;
    QVBoxLayout* m_actionLayout = nullptr;
    QGridLayout* m_quickLayout = nullptr;
    QWidget* m_quickActions = nullptr;
    QScrollArea* m_parameterScroll = nullptr;
    std::map<QString, QWidget*> m_cards;
    std::map<QString, ParameterEditor*> m_forms;
    std::map<QString, QPushButton*> m_buttons;
    QStringList m_actionOrder;
    QJsonObject m_node;
    QJsonObject m_lastResult;
    QString m_sourceRoot;
    QJsonArray m_sceneNodes;
    QJsonArray m_catalogNodes;
    QJsonArray m_displayNodes;
    // 分别保留 Qt 隐式共享值，避免每次把大型目录嵌入一个新 JSON 对象后再比较。
    struct RefreshState {
        QJsonObject state, input, node, result, graph;
        QStringList actions;
        QString action;
        std::uint64_t busy = 0;
        bool closing = false;
        QString partSearch;
    };
    RefreshState m_refreshState;
    bool m_hasRefreshed = false;
    QStringList m_visibleActions;
    bool m_isObserving = false;
    bool m_parameterFocusQueued = false;
    void QueueParameterFocus();
    void SetCommandHeight();
    void SetRequirementLayout();
    void SetNode(QTreeWidgetItem* item);
    void SelectSceneItem(QTreeWidgetItem* item);
    QJsonArray ProjectParts(const QString& search, const QSet<QString>& retained) const;
    void FilterNodes();
    void SendButton(const QString& action, const QJsonObject& context = {});
    QString GetActionGroup(const QString& action) const;
    void RefreshBusinessStep(const QJsonObject& state, const QJsonObject& input);
    void RefreshSources(const QJsonObject& graph, const QJsonObject& input);
};
HostViewTargets GetAllViews();
HostViewTargets GetMainViews();
HostViewTargets GetPartViews();
}
