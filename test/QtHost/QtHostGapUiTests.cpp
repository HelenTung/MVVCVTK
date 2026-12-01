// 测试用途：在真实 Host 会话上验证孔隙页 ROI 契约、动态滚动、异步峰估状态机
// 与取消终态记录映射；全部断言走页面/模块的实际提交链，不放宽既有探针。
#include "../TestDataPort.h"
#include "../TestTimer.h"
#include "Host/Internal/HostSessionAccess.h"
#include "../VtkTestDiagnostics.h"

#include "App/FeatureSetup.h"
#include "App/PrototypePages.h"
#include "App/TestSession.h"
#include "App/TestWorkflow.h"
#include "Host/GapHostFeature.h"
#if defined(MANUAL_PART)
#include "Host/PartSegmentationHostFeature.h"
#endif
#include "Host/Internal/HostTimerControl.h"
#include "Host/Types/HostRequestTypes.h"
#include "Host/VtkAppHostSession.h"
#include "Modules/ModuleFactories.h"
#include "Modules/ModulePanel.h"
#include "GapHostDiagnostics.h"
#include "Support/BusinessStatistics.h"
#include "Support/CatalogNodes.h"
#include "Support/JsonInput.h"
#include "Support/ObjectBrowser.h"
#include "Support/PrototypePage.h"
#include "Support/ReferenceDataSource.h"
#include "Support/ResultRetention.h"
#include "Support/TestRecordWriter.h"
#include "Support/WorkbenchStyle.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QSurfaceFormat>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVTKOpenGLNativeWidget.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <vtkCommand.h>
#include <vtkImageData.h>
#include <vtkNew.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkSmartPointer.h>

namespace {

using namespace Manual;

void Require(const bool value, const char* message)
{
    if (!value) throw std::runtime_error(message);
}

QString RefOf(const std::optional<ImageDescriptor>& input)
{
    return input ? GetRefText(input->dataRevision) : QString();
}

struct ActionLog final {
    std::atomic<int> startCount{0};
    std::atomic<int> evaluateCount{0};
    std::mutex mutex;
    QJsonObject lastStart;
    QJsonObject lastEvaluate;
};

struct PeakGate final {
    std::mutex mutex;
    int calls = 0;
    int releaseCount = 0;
    bool cancelSeen = false;
    std::map<int, QJsonObject> results;

    int GetCalls()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        return calls;
    }
    void SetResult(const int index, QJsonObject result)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        results[index] = std::move(result);
    }
    void ReleaseThrough(const int count)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        releaseCount = std::max(releaseCount, count);
    }
};

std::function<QJsonObject(const ReadTaskContext&)> MakeGateWork(std::shared_ptr<PeakGate> gate)
{
    return [gate](const ReadTaskContext& context) {
        int index = 0;
        {
            const std::lock_guard<std::mutex> lock(gate->mutex);
            index = gate->calls++;
        }
        for (;;) {
            {
                const std::lock_guard<std::mutex> lock(gate->mutex);
                if (gate->releaseCount > index) {
                    const auto found = gate->results.find(index);
                    return found != gate->results.end()
                        ? found->second : QJsonObject{{"isAvailable", false}};
                }
            }
            if (context.getCancelled && context.getCancelled()) {
                const std::lock_guard<std::mutex> lock(gate->mutex);
                gate->cancelSeen = true;
                return QJsonObject{{"isAvailable", false}};
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
    };
}

QJsonObject PeakResult(const double background, const double material)
{
    return {{"isAvailable", true}, {"backgroundMean", background},
        {"materialMean", material}, {"isoValue", 0.5 * background + 0.5 * material},
        {"reason", "succeeded"}};
}

GapHostConfig BuildGapConfig()
{
    GapHostConfig config;
    config.defaultStart.targetViews = GetAllViews();
    config.inputViews = GetAllViews();
    config.keys.switchOverlay.keyCode = 'j';
    config.keys.exit.keySym = "Escape";
    return config;
}

class Fixture final {
public:
    Fixture()
    {
        HostSessionConfig config;
        struct ViewSpec final {
            const char* id;
            HostRenderViewRole role;
            HostRenderMode mode;
        };
        const std::array<ViewSpec, 4> views{{
            {"primary-3d", HostRenderViewRole::Primary3D, HostRenderMode::CompositeIsoSurface},
            {"slice-top-down", HostRenderViewRole::TopDownSlice, HostRenderMode::SliceTopDown},
            {"slice-front-back", HostRenderViewRole::FrontBackSlice, HostRenderMode::SliceFrontBack},
            {"slice-left-right", HostRenderViewRole::LeftRightSlice, HostRenderMode::SliceLeftRight}}};
        for (const auto& spec : views) {
            HostRenderViewConfig view;
            view.id = spec.id;
            view.role = spec.role;
            view.window.title = spec.id;
            // 无可见窗口：测试只走宿主事件与 VTK 计时器，不弹原生窗。
            view.window.width = 32;
            view.window.height = 32;
            view.window.posX = -4000;
            view.window.posY = -4000;
            view.window.viewInit.viewMode = spec.mode;
            if (spec.role == HostRenderViewRole::Primary3D) {
                view.window.viewInit.hasIso = true;
                view.window.viewInit.isoThreshold = 0.5;
            }
            config.renderViews.push_back(std::move(view));
        }
        config.sendOwnerTask = [](std::function<void()> task) {
            if (!task || !QCoreApplication::instance()) return false;
            QTimer::singleShot(0, QCoreApplication::instance(),
                [task = std::move(task)]() mutable { task(); });
            return true;
        };
        m_session = std::make_shared<VtkAppHostSession>(std::move(config));
        Require(m_session->BuildSession(), "Host session builds");
        for (const auto& endpoint : m_session->GetRenderViewEndpoints())
            if (endpoint.renderWindow) endpoint.renderWindow->SetOffScreenRendering(1);
        Require(m_runtime.AdoptSession(m_session), "session is adopted by the test runtime");
        m_reference = std::make_shared<ReferenceDataSource>();
        Require(m_runtime.AttachFeature(m_reference), "reference data source attaches");
        m_retention = std::make_shared<ResultRetention>();
        Require(m_runtime.AttachFeature(m_retention), "result retention attaches");
        m_gap = std::make_shared<GapHostFeature>(BuildGapConfig());
        Require(m_runtime.AttachFeature(m_gap), "Gap feature attaches");
        // 场景树回归走与工作台相同的只读查询与整组保留/卸载入口。
        m_workflow.getPublishedGraph = [session = std::weak_ptr<VtkAppHostSession>(m_session),
            &workflow = m_workflow] {
            const auto host = session.lock();
            return host ? workflow.GetPublishedGraph(*host) : QJsonObject{};
        };
        m_workflow.getResultRetained = [retention = m_retention](DataRevisionRef ref) {
            return retention->GetRetained(ref);
        };
        m_workflow.setResultRetained = [retention = m_retention](DataRevisionRef ref, bool retained) {
            return retention->SetRetained(ref, retained);
        };
        m_workflow.unloadResult = [retention = m_retention](DataRevisionRef ref, bool releaseRetained) {
            return retention->UnloadResult(ref, releaseRetained);
        };
        HostInternal::TimerConfig timer;
        timer.isTimerEnabled = true;
        timer.targetView.viewId = "primary-3d";
        Require(HostInternal::SetSessionTimer(*m_session, timer), "session timer attaches");
        Require(HostInternal::ActivateSession(*m_session), "session starts");
        Pump(50);
    }
    ~Fixture()
    {
        if (m_session) {
            (void)m_session->Stop();
            for (int attempt = 0; attempt < 500 && !m_session->GetIsStopped(); ++attempt) Pump(10);
        }
        (void)m_runtime.Stop();
    }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    TestContext Context() { return TestContext{m_runtime, m_workflow, m_records}; }
    std::shared_ptr<GapHostFeature> Gap() const { return m_gap; }
    std::shared_ptr<VtkAppHostSession> Session() const { return m_session; }

    void Pump(const int milliseconds)
    {
        QElapsedTimer clock;
        clock.start();
        do {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            if (m_session) {
                for (const auto& endpoint : m_session->GetRenderViewEndpoints()) {
                    if (!endpoint.interactor) continue;
                    int timerId = GetTestTimerId(endpoint.interactor);
                    if (timerId) endpoint.interactor->InvokeEvent(vtkCommand::TimerEvent, &timerId);
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (clock.elapsed() < milliseconds);
    }

    template <class Predicate>
    bool WaitUntil(Predicate predicate, const int timeoutMs)
    {
        QElapsedTimer clock;
        clock.start();
        do {
            if (predicate()) return true;
            Pump(10);
        } while (clock.elapsed() < timeoutMs);
        return predicate();
    }

    DataRevisionRef Publish(const std::string& datasetId, std::vector<float> voxels, const int side)
    {
        Require(voxels.size() == static_cast<std::size_t>(side) * side * side,
            "published voxel count matches geometry");
        const auto before = RefOf(m_session->GetImageDescriptor());
        HostReloadRequest reload;
        reload.voxels = std::move(voxels);
        reload.geometry.dimensions = {side, side, side};
        reload.geometry.spacing = {1.0, 1.0, 1.0};
        reload.geometry.origin = {0.0, 0.0, 0.0};
        reload.metadata.identity.datasetId = datasetId;
        reload.metadata.source.kind = ImageSourceKind::Memory;
        reload.metadata.source.uri = "memory://" + datasetId;
        bool isDone = false;
        bool isSucceeded = false;
        const auto admission = m_session->SendRequest(std::move(reload), [&](HostResult result) {
            isDone = true;
            isSucceeded = result.isSucceeded && result.errorCode == HostErrorCode::None;
        });
        Require(admission.status == HostAdmissionStatus::Accepted, "Reload is admitted");
        Require(WaitUntil([&] { return isDone; }, 30000), "Reload completes");
        Require(isSucceeded, "Reload succeeds");
        Require(WaitUntil([&] { return RefOf(m_session->GetImageDescriptor()) != before; }, 30000),
            "descriptor follows the new revision");
        return m_session->GetImageDescriptor()->dataRevision;
    }

private:
    std::shared_ptr<VtkAppHostSession> m_session;
    TestSession m_runtime;
    TestWorkflow m_workflow;
    TestRecordWriter m_records;
    std::shared_ptr<ReferenceDataSource> m_reference;
    std::shared_ptr<ResultRetention> m_retention;
    std::shared_ptr<GapHostFeature> m_gap;
};

// 典型双峰体：10/200 两个峰，另有少量 0/1000 极值被峰估的健壮裁剪丢弃，
// 因此标量范围是 [0,1000]，而双峰均值应回填 10/200。
std::vector<float> BimodalVolume(const int side, const float background = 10.0f,
    const float material = 200.0f)
{
    const auto count = static_cast<std::size_t>(side) * side * side;
    std::vector<float> values(count, material);
    const std::size_t backgroundCount = count * 3 / 10;
    for (std::size_t index = 0; index < backgroundCount; ++index) values[index] = background;
    const std::array<float, 4> specks{0.0f, 0.0f, 1000.0f, 1000.0f};
    for (std::size_t index = 0; index < specks.size(); ++index) values[count - 1 - index] = specks[index];
    return values;
}

void AttachStubActions(ModulePanel* panel, const std::shared_ptr<ActionLog>& log)
{
    const auto defaults = GetJson(R"({"isoMode":"DataRangeRatio","dataRangeRatio":0.5,"absoluteIsoValue":null,
        "backgroundMean":null,"materialMean":null,"filter":false,"minVolumeMM3":0,"parentResult":"",
        "evaluationRoi":"","detectionRoi":"","roiPolicy":"WholeIfIntersects"})");
    for (const auto& action : {QStringLiteral("Start"), QStringLiteral("Evaluate")}) {
        panel->AttachAction(action, defaults,
            [panel, log, action](std::uint64_t id, const QJsonObject& params) {
                {
                    const std::lock_guard<std::mutex> lock(log->mutex);
                    if (action == QLatin1String("Start")) log->lastStart = params;
                    else log->lastEvaluate = params;
                }
                if (action == QLatin1String("Start")) ++log->startCount;
                else ++log->evaluateCount;
                panel->SetComplete(id, "Succeeded", {});
            }, TestPolicy::Compute, true);
    }
}

struct PageRig final {
    QWidget window;
    ModulePanel* panel = nullptr;
    PrototypePage* page = nullptr;
    std::shared_ptr<ActionLog> log = std::make_shared<ActionLog>();

    PageRig(Fixture& fixture, const bool isShown = true, const QSize& size = QSize(420, 420))
    {
        window.setAttribute(Qt::WA_DontShowOnScreen, true);
        window.resize(size);
        panel = new ModulePanel(fixture.Context(), "Gap", &window);
        AttachStubActions(panel, log);
        page = BuildPrototypePage("gap", panel, &window);
        page->resize(size);
        page->move(0, 0);
        if (isShown) {
            window.show();
            page->show();
            fixture.Pump(80);
        }
    }
    void Show(Fixture& fixture)
    {
        window.show();
        if (page) page->show();
        fixture.Pump(80);
    }
    QJsonObject LastStart()
    {
        const std::lock_guard<std::mutex> lock(log->mutex);
        return log->lastStart;
    }
};

int CountRecords(TestRecordWriter& records, const QString& action)
{
    int count = 0;
    for (const auto& value : records.GetRecords()["records"].toArray())
        if (value.toObject()["module"].toString() == QLatin1String("Gap")
            && value.toObject()["action"].toString() == action)
            ++count;
    return count;
}

void CheckRoiContracts(Fixture& fixture)
{
    const auto revision = fixture.Publish("gap-ui-roi", BimodalVolume(32), 32);
    (void)revision;
    PageRig rig(fixture);
    auto* page = rig.page;
    auto* panel = rig.panel;
    Require(page->isVisible(), "gap page is visible for parameter collection");
    // 手改任一阈值即可立即发送；本用例只验证 ROI 契约，不等待峰估。
    Require(page->SetFieldText("gap-ratio", "0.5"), "gap ratio is editable");

    // Start：未勾选必须显式清掉面板草稿里遗留的 ROI，不能沿用历史选择。
    panel->SetParameterPatch("Start", {{"detectionRoi", "stale-detection"}});
    bool isValid = false;
    auto params = page->CollectForTest("Start", &isValid);
    Require(isValid && params.value("detectionRoi").toString().isEmpty(),
        "unchecked detection ROI is explicitly cleared");

    // 勾选但为空：本地拦截，不能静默退化为全卷检测。
    Require(page->SetFieldChecked("gap-use-detection-region", true), "detection ROI checkbox toggles");
    fixture.Pump(40);
    const int startsBefore = rig.log->startCount.load();
    auto* start = page->findChild<QPushButton*>("gap-start");
    auto* status = page->findChild<QLabel*>("prototypeStatus");
    Require(start && status, "gap footer and status exist");
    start->click();
    fixture.Pump(80);
    Require(rig.log->startCount.load() == startsBefore, "empty detection ROI blocks Start submission");
    Require(status->text().contains(QStringLiteral("孔隙筛选 ROI")), "blocked Start explains the detection ROI");

    // 选择有效 ROI 后放行。
    Require(page->SetFieldText("gap-detection-roi", "roi-current"), "detection ROI accepts a reference");
    params = page->CollectForTest("Start", &isValid);
    Require(isValid && params.value("detectionRoi").toString() == QLatin1String("roi-current"),
        "selected detection ROI is submitted");

    // 取消勾选再次清零，覆盖历史选中。
    Require(page->SetFieldChecked("gap-use-detection-region", false), "detection ROI checkbox clears");
    fixture.Pump(30);
    params = page->CollectForTest("Start", &isValid);
    Require(isValid && params.value("detectionRoi").toString().isEmpty(),
        "unchecking clears the previously selected detection ROI");

    // 导航只传参数：Start 不得清掉 evaluationRoi。
    panel->SetParameterPatch("Start", {{"evaluationRoi", "roi-nav"}});
    params = page->CollectForTest("Start", &isValid);
    Require(isValid && params.value("evaluationRoi").toString() == QLatin1String("roi-nav"),
        "Start keeps an evaluation ROI delivered by navigation");

    // Evaluate：全部范围显式清零，指定 ROI 为空则拦截。
    panel->SetParameterPatch("Evaluate", {{"evaluationRoi", "stale-evaluation"}});
    params = page->CollectForTest("Evaluate", &isValid);
    Require(isValid && params.value("evaluationRoi").toString().isEmpty(),
        "scope all explicitly clears the evaluation ROI");

    auto* resultsTab = page->findChild<QAbstractButton*>("gap-tabs-results");
    auto* scopeRoi = page->findChild<QAbstractButton*>("gap-scope-roi");
    auto* evaluate = page->findChild<QPushButton*>("gap-evaluate");
    Require(resultsTab && scopeRoi && evaluate, "results tab, scope and Evaluate exist");
    resultsTab->click();
    scopeRoi->click();
    fixture.Pump(60);
    const int evaluationsBefore = rig.log->evaluateCount.load();
    evaluate->click();
    fixture.Pump(80);
    Require(rig.log->evaluateCount.load() == evaluationsBefore,
        "empty evaluation ROI blocks Evaluate submission");
    Require(status->text().contains(QStringLiteral("统计范围")),
        "blocked Evaluate explains the evaluation ROI");
    Require(page->SetFieldText("gap-evaluation-roi", "roi-eval"), "evaluation ROI accepts a reference");
    params = page->CollectForTest("Evaluate", &isValid);
    Require(isValid && params.value("evaluationRoi").toString() == QLatin1String("roi-eval"),
        "selected evaluation ROI is submitted");
    std::cout << "PASS GapUi.RoiContracts" << '\n';
}

// 真实缺陷 #3 的分派链回归：结果页 Evaluate 的阈值必须经 SetParameters +
// SendBusinessAction 实际送达 Gap::Evaluate，而不能被参数编辑器洗回 schema 默认。
void CheckEvaluateDispatchInheritsThresholds(Fixture& fixture)
{
    (void)fixture.Publish("gap-ui-evaluate-dispatch", BimodalVolume(32), 32);
    PageRig rig(fixture);
    auto* page = rig.page;
    auto* panel = rig.panel;
    Require(page && panel, "gap page builds for Evaluate dispatch regression");
    auto* resultsTab = page->findChild<QAbstractButton*>(QStringLiteral("gap-tabs-results"));
    auto* evaluate = page->findChild<QPushButton*>(QStringLiteral("gap-evaluate"));
    Require(resultsTab && evaluate, "results tab and Evaluate button exist");
    const auto dispatchedEvaluate = [&] {
        const std::lock_guard<std::mutex> lock(rig.log->mutex);
        return rig.log->lastEvaluate;
    };
    panel->SetParameterPatch(QStringLiteral("Start"),
        {{QStringLiteral("isoMode"), QStringLiteral("DataRangeRatio")},
            {QStringLiteral("dataRangeRatio"), 0.42},
            {QStringLiteral("backgroundMean"), 11.0},
            {QStringLiteral("materialMean"), 222.0}});
    resultsTab->click();
    fixture.Pump(60);
    int before = rig.log->evaluateCount.load();
    evaluate->click();
    fixture.Pump(120);
    Require(rig.log->evaluateCount.load() == before + 1, "results-tab Evaluate is dispatched once");
    auto dispatched = dispatchedEvaluate();
    Require(dispatched.value(QStringLiteral("isoMode")).toString() == QLatin1String("DataRangeRatio")
            && std::abs(dispatched.value(QStringLiteral("dataRangeRatio")).toDouble() - 0.42) < 1e-12,
        "Gap.Evaluate dispatch inherits the Start ratio instead of the schema default 0.5");
    Require(dispatched.value(QStringLiteral("backgroundMean")).toDouble() == 11.0
            && dispatched.value(QStringLiteral("materialMean")).toDouble() == 222.0,
        "Gap.Evaluate dispatch inherits Start background/material means");
    Require(dispatched.value(QStringLiteral("dataRangeRatio")).isDouble()
            && std::isfinite(dispatched.value(QStringLiteral("dataRangeRatio")).toDouble()),
        "Gap.Evaluate dispatch keeps a finite ratio key for the strict action parser");
    Require(!dispatched.value(QStringLiteral("absoluteIsoValue")).isDouble(),
        "ratio mode keeps the Evaluate absolute threshold empty");
    // 用户改了 Start 阈值但未重跑：Evaluate 继承新草稿，后端一致校验才能拒绝过时统计。
    panel->SetParameterPatch(QStringLiteral("Start"), {{QStringLiteral("dataRangeRatio"), 0.55}});
    before = rig.log->evaluateCount.load();
    evaluate->click();
    fixture.Pump(120);
    Require(rig.log->evaluateCount.load() == before + 1, "second Evaluate is dispatched");
    dispatched = dispatchedEvaluate();
    Require(std::abs(dispatched.value(QStringLiteral("dataRangeRatio")).toDouble() - 0.55) < 1e-12,
        "Gap.Evaluate dispatch follows the live Start draft before a rerun");
    panel->SetParameterPatch(QStringLiteral("Start"),
        {{QStringLiteral("isoMode"), QStringLiteral("AbsoluteValue")},
            {QStringLiteral("absoluteIsoValue"), 321.5},
            {QStringLiteral("backgroundMean"), 33.0},
            {QStringLiteral("materialMean"), 444.0}});
    before = rig.log->evaluateCount.load();
    evaluate->click();
    fixture.Pump(120);
    Require(rig.log->evaluateCount.load() == before + 1, "absolute Evaluate is dispatched");
    dispatched = dispatchedEvaluate();
    Require(dispatched.value(QStringLiteral("isoMode")).toString() == QLatin1String("AbsoluteValue")
            && dispatched.value(QStringLiteral("absoluteIsoValue")).toDouble() == 321.5,
        "Gap.Evaluate dispatch inherits the Start absolute threshold");
    // 互斥的比例键仍须保留 schema 的有限默认，否则 GapTest 的严格 GetNumber 会抛
    // “需要有限数字: dataRangeRatio”，动作无法分发。
    Require(dispatched.value(QStringLiteral("dataRangeRatio")).isDouble()
            && dispatched.value(QStringLiteral("dataRangeRatio")).toDouble() == 0.5,
        "absolute mode keeps the finite ratio default for the strict action parser");
    Require(dispatched.value(QStringLiteral("backgroundMean")).toDouble() == 33.0
            && dispatched.value(QStringLiteral("materialMean")).toDouble() == 444.0,
        "Gap.Evaluate dispatch keeps the Start means in absolute mode");
    std::cout << "PASS GapUi.EvaluateDispatchInheritsStart" << '\n';
}

void CheckDynamicScroll(Fixture& fixture)
{
    (void)fixture.Publish("gap-ui-scroll", BimodalVolume(32), 32);
    // 滚动探针用较矮的视口：96 DPI 下 420 高的窗口里“检测”页内容会整页放下，
    // 原断言会把“内容刚好装得下”误判为滚动失效。视口高度与字体 DPI 解耦后，
    // 后续滚动/焦点断言仍按同一真实页面执行。
    PageRig rig(fixture, true, QSize(420, 300));
    auto* page = rig.page;
    Require(page->isVisible(), "gap page is visible for scroll probes");
    Require(page->SetFieldText("gap-ratio", "0.5"), "gap ratio is editable");
    auto* scroll = page->findChild<QScrollArea*>("prototypeScroll_gap");
    Require(scroll && scroll->verticalScrollBar() && scroll->verticalScrollBar()->maximum() > 0,
        "gap page is tall enough to scroll");

    // 勾选“按 ROI 筛选孔隙”后焦点滚到 ROI 字段。
    Require(page->SetFieldChecked("gap-use-detection-region", true), "detection ROI toggles on");
    fixture.Pump(120);
    Require(page->GetScrollHistoryForTest().contains(QStringLiteral("gap-detection-roi")),
        "detection ROI checkbox scrolls to its field");

    // 勾选“按最小体积过滤”后焦点滚到最小体积字段。
    Require(page->SetFieldChecked("gap-filter", true), "minimum filter toggles on");
    fixture.Pump(120);
    Require(page->GetScrollHistoryForTest().contains(QStringLiteral("gap-minimum")),
        "minimum filter checkbox scrolls to its field");
    Require(scroll->verticalScrollBar()->value() > 0, "minimum filter really moves the viewport");
    Require(!scroll->horizontalScrollBar() || scroll->horizontalScrollBar()->value() == 0,
        "vertical scroll does not leave a horizontal offset");

    // 切到结果页与指定 ROI 范围时，把统计范围/ROI 字段带入可视区。
    auto* resultsTab = page->findChild<QAbstractButton*>("gap-tabs-results");
    Require(resultsTab, "results tab button exists");
    resultsTab->click();
    fixture.Pump(120);
    Require(page->GetScrollHistoryForTest().contains(QStringLiteral("gap-scope")),
        "results tab scrolls to the statistics scope");
    auto* scopeRoi = page->findChild<QAbstractButton*>("gap-scope-roi");
    Require(scopeRoi, "scope ROI button exists");
    scopeRoi->click();
    fixture.Pump(120);
    Require(page->GetScrollHistoryForTest().contains(QStringLiteral("gap-evaluation-roi")),
        "scope ROI scrolls to the evaluation ROI field");
    Require(scroll->verticalScrollBar()->value() > 0, "results scope really moves the viewport");
    const int resultsMaximum = scroll->verticalScrollBar()->maximum();
    // 动态回缩：切回“检测”页后内容变短，滚动范围必须随之收缩，而不是保留旧页最大值。
    auto* detectTab = page->findChild<QAbstractButton*>("gap-tabs-detect");
    Require(detectTab, "detect tab button exists");
    detectTab->click();
    fixture.Pump(120);
    const int detectMaximum = scroll->verticalScrollBar()->maximum();
    Require(detectMaximum > 0 && detectMaximum < resultsMaximum,
        "switching back to detect shrinks the scroll range");
    std::cout << "PASS GapUi.DynamicScroll" << '\n';
}

void ReleasePeakDefaults(Fixture& fixture, PageRig& rig, const std::shared_ptr<PeakGate>& gate,
    const int callIndex, const double background, const double material)
{
    gate->SetResult(callIndex, PeakResult(background, material));
    gate->ReleaseThrough(callIndex + 1);
    Require(fixture.WaitUntil([&] {
        const auto state = rig.page->GetGapPeakStateForTest();
        return !state.value("isRunning").toBool() && state.value("isCompleted").toBool();
    }, 15000), "peak estimate completes");
}

void CheckAsyncPeakDefaults(Fixture& fixture)
{
    (void)fixture.Publish("gap-ui-async", BimodalVolume(32), 32);

    // 1) 在途等待：后台峰估未完成时点击开始检测不能带未定默认值发请求。
    {
        auto gate = std::make_shared<PeakGate>();
        PageRig rig(fixture, false);
        rig.page->SetGapPeakWorkForTest(MakeGateWork(gate));
        rig.Show(fixture);
        Require(fixture.WaitUntil([&] { return gate->GetCalls() == 1; }, 15000),
            "page requests a non-blocking peak estimate");
        const auto state = rig.page->GetGapPeakStateForTest();
        Require(state.value("isRunning").toBool(), "peak estimate is running off the UI thread");
        const int startsBefore = CountRecords(fixture.Context().records, "Start");
        auto* start = rig.page->findChild<QPushButton*>("gap-start");
        Require(start && start->isEnabled(), "Start stays clickable while estimating");
        start->click();
        fixture.Pump(80);
        // 重入点击：仍停在等待态，不重复排队也不重复发请求。
        start->click();
        fixture.Pump(80);
        Require(CountRecords(fixture.Context().records, "Start") == startsBefore,
            "Start does not fire with undetermined defaults");
        Require(rig.page->GetGapPeakStateForTest().value("isAwaitingStart").toBool(),
            "Start is queued behind the estimate");
        Require(rig.panel->GetFeedback().contains(QStringLiteral("估算")),
            "queued Start explains the estimate in progress");
        // 页面在估算期间保持响应：再取一次参数应立即返回。
        QElapsedTimer responsive;
        responsive.start();
        bool isValid = false;
        (void)rig.page->CollectForTest("Start", &isValid);
        Require(isValid && responsive.elapsed() < 500,
            "parameter collection stays responsive during estimation");
        ReleasePeakDefaults(fixture, rig, gate, 0, 10.0, 200.0);
        Require(fixture.WaitUntil([&] {
            return CountRecords(fixture.Context().records, "Start") == startsBefore + 1;
        }, 15000), "Start fires automatically after the estimate completes");
        const auto params = rig.LastStart();
        Require(std::abs(params.value("backgroundMean").toDouble() - 10.0) < 1e-9
            && std::abs(params.value("materialMean").toDouble() - 200.0) < 1e-9,
            "auto Start carries the estimated means");
        const auto* background = rig.page->findChild<QLineEdit*>("gap-background");
        const auto* material = rig.page->findChild<QLineEdit*>("gap-material");
        Require(background && material && background->text() == QLatin1String("10")
            && material->text() == QLatin1String("200"),
            "estimated means are projected into the form before Start");
    }

    // 2) 手改优先：后台结果不得覆盖用户已编辑的字段。
    {
        auto gate = std::make_shared<PeakGate>();
        PageRig rig(fixture, false);
        rig.page->SetGapPeakWorkForTest(MakeGateWork(gate));
        rig.Show(fixture);
        Require(fixture.WaitUntil([&] { return gate->GetCalls() == 1; }, 15000),
            "manual-edit fixture requests the estimate");
        Require(rig.page->SetFieldText("gap-material", "777"), "material mean is edited by the user");
        // 手改后立即发送：不等仍在运行的后台估算。
        const int startsBefore = CountRecords(fixture.Context().records, "Start");
        rig.page->findChild<QPushButton*>("gap-start")->click();
        fixture.Pump(80);
        Require(CountRecords(fixture.Context().records, "Start") == startsBefore + 1,
            "manual edit is sent immediately without waiting for the estimate");
        Require(std::abs(rig.LastStart().value("materialMean").toDouble() - 777.0) < 1e-9,
            "manual material mean reaches the request");
        ReleasePeakDefaults(fixture, rig, gate, 0, 10.0, 200.0);
        const auto* background = rig.page->findChild<QLineEdit*>("gap-background");
        const auto* material = rig.page->findChild<QLineEdit*>("gap-material");
        Require(background && material && background->text() == QLatin1String("10")
            && material->text() == QLatin1String("777"),
            "background fills but the manually edited material is preserved");
    }

    // 3) 单峰失败：沿用既有范围默认值，不伪造双峰均值，也不卡住开始检测。
    {
        auto gate = std::make_shared<PeakGate>();
        PageRig rig(fixture, false);
        rig.page->SetGapPeakWorkForTest(MakeGateWork(gate));
        rig.Show(fixture);
        Require(fixture.WaitUntil([&] { return gate->GetCalls() == 1; }, 15000),
            "single-peak fixture requests the estimate");
        gate->SetResult(0, QJsonObject{{"isAvailable", false},
            {"reason", "too-few-peaks"}, {"message", "could not identify two reliable peaks"}});
        gate->ReleaseThrough(1);
        Require(fixture.WaitUntil([&] {
            const auto state = rig.page->GetGapPeakStateForTest();
            return !state.value("isRunning").toBool() && state.value("isCompleted").toBool();
        }, 15000), "single-peak estimate completes");
        const auto* background = rig.page->findChild<QLineEdit*>("gap-background");
        const auto* material = rig.page->findChild<QLineEdit*>("gap-material");
        Require(background && material && background->text() == QLatin1String("0")
            && material->text() == QLatin1String("1000"),
            "single-peak fallback keeps the existing scalar-range defaults");
        auto* status = rig.page->findChild<QLabel*>("prototypeStatus");
        Require(status && status->text().contains(QStringLiteral("手动调整")),
            "single-peak fallback explains why manual adjustment may be needed");
        const int startsBefore = CountRecords(fixture.Context().records, "Start");
        rig.page->findChild<QPushButton*>("gap-start")->click();
        fixture.Pump(80);
        Require(CountRecords(fixture.Context().records, "Start") == startsBefore + 1,
            "Start is not blocked by an unreliable estimate");
    }

    // 4) 切源取消：旧源的在途估算被取消，排队的开始检测作废，新源结果才生效。
    {
        auto gate = std::make_shared<PeakGate>();
        PageRig rig(fixture, false);
        rig.page->SetGapPeakWorkForTest(MakeGateWork(gate));
        rig.Show(fixture);
        Require(fixture.WaitUntil([&] { return gate->GetCalls() == 1; }, 15000),
            "source-switch fixture requests the first estimate");
        const int startsBefore = CountRecords(fixture.Context().records, "Start");
        rig.page->findChild<QPushButton*>("gap-start")->click();
        fixture.Pump(120);
        Require(rig.page->GetGapPeakStateForTest().value("isAwaitingStart").toBool(),
            "first source queues Start behind its estimate");

        (void)fixture.Publish("gap-ui-async-two", BimodalVolume(32, 20.0f, 300.0f), 32);
        rig.page->Refresh();
        Require(fixture.WaitUntil([&] { return gate->GetCalls() >= 2; }, 15000),
            "source switch starts a second estimate");
        Require(fixture.WaitUntil([&] {
            const std::lock_guard<std::mutex> lock(gate->mutex);
            return gate->cancelSeen;
        }, 15000), "source switch cancels the old estimate");
        const auto switched = rig.page->GetGapPeakStateForTest();
        Require(!switched.value("isAwaitingStart").toBool(),
            "source switch drops the queued Start");
        Require(!rig.panel->GetFeedback().contains(QStringLiteral("估算")),
            "source switch clears the estimate feedback");
        gate->SetResult(0, PeakResult(10.0, 200.0));
        gate->SetResult(1, PeakResult(20.0, 300.0));
        gate->ReleaseThrough(2);
        Require(fixture.WaitUntil([&] {
            const auto state = rig.page->GetGapPeakStateForTest();
            return !state.value("isRunning").toBool() && state.value("isCompleted").toBool();
        }, 15000), "second estimate completes");
        const auto* background = rig.page->findChild<QLineEdit*>("gap-background");
        const auto* material = rig.page->findChild<QLineEdit*>("gap-material");
        Require(background && material && background->text() == QLatin1String("20")
            && material->text() == QLatin1String("300"),
            "only the current source defaults are applied");
        Require(CountRecords(fixture.Context().records, "Start") == startsBefore,
            "cancelled queued Start is never sent");
    }

    // 5) 缓存：同一修订第二次取任务直接复用结果，不再扫描直方图。
    {
        auto data = std::make_shared<TestDataPort>();
        auto image = vtkSmartPointer<vtkImageData>::New();
        constexpr int side = 24;
        image->SetDimensions(side, side, side);
        image->SetSpacing(1.0, 1.0, 1.0);
        image->AllocateScalars(VTK_FLOAT, 1);
        const auto volume = BimodalVolume(side);
        std::copy(volume.begin(), volume.end(), static_cast<float*>(image->GetScalarPointer()));
        const auto snapshot = data->SetPrimaryImage(image);
        Require(bool(snapshot), "peak cache fixture publishes an image");
        auto reference = std::make_shared<ReferenceDataSource>();
        HostFeatureContext context;
        context.data = data;
        Require(reference->AttachHost(context), "peak cache reference attaches");
        const auto source = snapshot->data->self;
        ReadTaskContext taskContext;
        taskContext.getCancelled = [] { return false; };
        taskContext.checkpoint = [] {};
        taskContext.commit = [](const std::function<void()>&) {};
        const auto first = reference->CreateGapPeakEstimateTask(source)(taskContext);
        Require(first.value("isAvailable").toBool() && !first.value("isCached").toBool(),
            "first peak estimate scans and succeeds");
        Require(std::abs(first.value("backgroundMean").toDouble() - 10.0) < 1e-6
            && std::abs(first.value("materialMean").toDouble() - 200.0) < 1e-6,
            "peak estimate reuses the estimator's bimodal means");
        const auto second = reference->CreateGapPeakEstimateTask(source)(taskContext);
        Require(second.value("isCached").toBool()
            && second.value("backgroundMean").toDouble() == first.value("backgroundMean").toDouble()
            && second.value("materialMean").toDouble() == first.value("materialMean").toDouble(),
            "second request for the same revision is served from the cache");

        // 真实单峰：ImagePeakEstimator 返回不可用，页面据此回退而非伪造双峰均值。
        auto flat = std::make_shared<TestDataPort>();
        auto flatImage = vtkSmartPointer<vtkImageData>::New();
        flatImage->SetDimensions(side, side, side);
        flatImage->SetSpacing(1.0, 1.0, 1.0);
        flatImage->AllocateScalars(VTK_FLOAT, 1);
        std::fill_n(static_cast<float*>(flatImage->GetScalarPointer()),
            static_cast<std::size_t>(side) * side * side, 100.0f);
        const auto flatSnapshot = flat->SetPrimaryImage(flatImage);
        Require(bool(flatSnapshot), "single-peak fixture publishes an image");
        auto flatReference = std::make_shared<ReferenceDataSource>();
        HostFeatureContext flatContext;
        flatContext.data = flat;
        Require(flatReference->AttachHost(flatContext), "single-peak reference attaches");
        const auto single = flatReference->CreateGapPeakEstimateTask(
            flatSnapshot->data->self)(taskContext);
        Require(!single.value("isAvailable").toBool(),
            "uniform volumes are reported as unreliable instead of two peaks");
        (void)reference->DetachHost();
        (void)flatReference->DetachHost();
    }
    std::cout << "PASS GapUi.AsyncPeakDefaults" << '\n';
}

void CheckPeakPrecision(Fixture& fixture)
{
    (void)fixture.Publish("gap-ui-precision", BimodalVolume(32), 32);
    auto gate = std::make_shared<PeakGate>();
    PageRig rig(fixture, false);
    rig.page->SetGapPeakWorkForTest(MakeGateWork(gate));
    rig.Show(fixture);
    Require(fixture.WaitUntil([&] { return gate->GetCalls() == 1; }, 15000),
        "precision fixture requests the estimate");
    constexpr double backgroundValue = 12.3456789;
    constexpr double materialValue = 180.1234567;
    ReleasePeakDefaults(fixture, rig, gate, 0, backgroundValue, materialValue);
    auto* background = rig.page->findChild<QLineEdit*>("gap-background");
    auto* material = rig.page->findChild<QLineEdit*>("gap-material");
    Require(background && material, "precision mean fields exist");
    Require(background->text() == QString::number(backgroundValue, 'g', 6)
        && material->text() == QString::number(materialValue, 'g', 6),
        "estimated means keep the 6-digit display projection");
    bool isValid = false;
    auto params = rig.page->CollectForTest("Start", &isValid);
    Require(isValid
        && std::abs(params.value("backgroundMean").toDouble() - backgroundValue) < 1e-15
        && std::abs(params.value("materialMean").toDouble() - materialValue) < 1e-15,
        "auto peak means submit the full precision double");

    // 只手改背景：材料仍须保留自动写入的完整 double，不能被背景显示文本量化。
    Require(rig.page->SetFieldText("gap-background", "50"), "background mean is edited by the user");
    params = rig.page->CollectForTest("Start", &isValid);
    Require(isValid && params.value("backgroundMean").toDouble() == 50.0
        && std::abs(params.value("materialMean").toDouble() - materialValue) < 1e-15,
        "editing background keeps the other auto mean at full precision");

    // 宿主回填材料：旧 auto fullNumericValue 必须被清理，不能覆盖新值。
    rig.page->ApplyHostModelValue("gap-material", QJsonValue(210.25));
    params = rig.page->CollectForTest("Start", &isValid);
    Require(isValid && params.value("backgroundMean").toDouble() == 50.0
        && params.value("materialMean").toDouble() == 210.25,
        "host backfill replaces the stale auto mean");
    const auto full = material->property("fullNumericValue");
    Require(!full.isValid() || full.toDouble() != materialValue,
        "host backfill clears the stale fullNumericValue");
    std::cout << "PASS GapUi.PeakPrecision" << '\n';
}

double MarkerValue(BusinessStatistics* statistics, const QString& key)
{
    if (!statistics) return std::numeric_limits<double>::quiet_NaN();
    const auto markers = statistics->GetHistogram()["markers"].toArray();
    for (const auto& value : markers) {
        const auto marker = value.toObject();
        if (marker["key"].toString() == key) return marker["value"].toDouble();
    }
    return std::numeric_limits<double>::quiet_NaN();
}

void CheckThresholdDefaults(Fixture& fixture)
{
    (void)fixture.Publish("gap-ui-threshold", BimodalVolume(32), 32);
    auto gate = std::make_shared<PeakGate>();
    PageRig rig(fixture, false);
    rig.page->SetGapPeakWorkForTest(MakeGateWork(gate));
    rig.Show(fixture);
    Require(fixture.WaitUntil([&] { return gate->GetCalls() == 1; }, 15000),
        "threshold fixture requests the estimate");
    auto* statistics = rig.panel->GetGrayStatisticsWidget();
    Require(statistics != nullptr, "gap histogram statistics exist");
    // 直方图刷新需要可读样本入口；本用例只验证标线来源，不依赖分布内容。
    fixture.Context().workflow.readGraySamples = [](
        DataRevisionRef, DataRevisionRef, std::size_t, GrayPointFilter) {
        StatisticsSamples samples;
        return samples;
    };
    // 陈旧标线先占位；峰估完成后三条线必须换成真实值。
    statistics->SetMarkers(QJsonArray{
        QJsonObject{{"label", "背景"}, {"key", "backgroundMean"}, {"value", 0.0}},
        QJsonObject{{"label", "材料"}, {"key", "materialMean"}, {"value", 0.0}},
        QJsonObject{{"label", "检出阈值"}, {"key", "iso"}, {"value", 0.0}}});
    constexpr double background = 12.3456789;
    constexpr double material = 180.1234567;
    ReleasePeakDefaults(fixture, rig, gate, 0, background, material);
    const double peakIso = 0.5 * (background + material);
    const auto range = rig.panel->GetGapScalarRange(*rig.panel->GetSession()->GetImageDescriptor());
    Require(range.has_value(), "gap scalar range is readable");
    const double low = (*range)[0], high = (*range)[1];
    const double peakRatio = (peakIso - low) / (high - low);
    bool isValid = false;
    auto params = rig.page->CollectForTest("Start", &isValid);
    Require(isValid, "threshold defaults collect valid Start parameters");
    Require(params.value("isoMode").toString() == QLatin1String("DataRangeRatio"),
        "in-range bimodal default keeps the range-ratio mode");
    Require(std::abs(params.value("dataRangeRatio").toDouble(-1.0) - peakRatio) <= 1e-15,
        "default ratio is the full-precision bimodal midpoint");
    // 比例模式只提交比例口径；真实阈值在 feature 内按 min + ratio*(max-min) 还原。
    Require(!params.contains("absoluteIsoValue")
        && std::abs(low + params.value("dataRangeRatio").toDouble() * (high - low) - peakIso) <= 1e-12,
        "default Start resolves to the bimodal midpoint threshold");
    auto* ratio = rig.page->findChild<QLineEdit*>("gap-ratio");
    auto* absolute = rig.page->findChild<QLineEdit*>("gap-absolute");
    auto* slider = rig.page->findChild<QSlider*>("gap-threshold-slider-slider");
    Require(ratio && absolute && slider, "threshold controls exist");
    Require(std::abs(ratio->property("fullNumericValue").toDouble() - peakRatio) <= 1e-15
        && std::abs(absolute->property("fullNumericValue").toDouble() - peakIso) <= 1e-15,
        "threshold fields keep the full double behind the display text");
    Require(std::abs(slider->value() - qRound(peakRatio * 10000.0)) <= 1,
        "threshold slider follows the default ratio");
    Require(std::abs(MarkerValue(statistics, "backgroundMean") - background) <= 1e-15
        && std::abs(MarkerValue(statistics, "materialMean") - material) <= 1e-15
        && std::abs(MarkerValue(statistics, "iso") - peakIso) <= 1e-15,
        "histogram markers follow the estimated means and default threshold");
    // 切换打开/草稿回填不得把未改默认值退回全量程 0.5 中点。
    rig.page->ReloadFromPanel(true);
    params = rig.page->CollectForTest("Start", &isValid);
    Require(isValid && std::abs(params.value("dataRangeRatio").toDouble(-1.0) - peakRatio) <= 1e-15
        && std::abs(absolute->property("fullNumericValue").toDouble() - peakIso) <= 1e-15,
        "panel reload keeps the unimodified default threshold at full precision");
    // 切页回来触发 RefreshGrayStatistics 时，标线必须仍取 Start 草稿里的双峰均值。
    statistics->show();
    rig.panel->RefreshGrayStatistics();
    Require(std::abs(MarkerValue(statistics, "backgroundMean") - background) <= 1e-12
        && std::abs(MarkerValue(statistics, "materialMean") - material) <= 1e-12
        && std::abs(MarkerValue(statistics, "iso") - peakIso) <= 1e-12,
        "histogram markers keep the bimodal values after a panel reload");
    // 用户手改比例：后台回调已结束，回填也不得改写用户输入。
    Require(rig.page->SetFieldText("gap-ratio", "0.3"), "ratio edit is accepted");
    rig.page->ReloadFromPanel(true);
    params = rig.page->CollectForTest("Start", &isValid);
    Require(isValid && std::abs(params.value("dataRangeRatio").toDouble() - 0.3) <= 1e-15,
        "user-edited ratio survives the panel reload");

    // 单峰/新源：旧的双峰默认阈值必须干净回退到新范围中点，用户手改仍优先。
    (void)fixture.Publish("gap-ui-threshold-two", BimodalVolume(32, 20.0f, 300.0f), 32);
    rig.page->Refresh();
    Require(fixture.WaitUntil([&] { return gate->GetCalls() >= 2; }, 15000),
        "source switch requests a second estimate");
    Require(rig.page->SetFieldText("gap-ratio", "0.3"), "ratio stays user-edited across the switch");
    gate->SetResult(1, QJsonObject{{"isAvailable", false}, {"reason", "too-few-peaks"}});
    gate->ReleaseThrough(2);
    Require(fixture.WaitUntil([&] {
        const auto state = rig.page->GetGapPeakStateForTest();
        return !state.value("isRunning").toBool() && state.value("isCompleted").toBool();
    }, 15000), "single-peak estimate completes after the switch");
    params = rig.page->CollectForTest("Start", &isValid);
    Require(isValid && std::abs(params.value("dataRangeRatio").toDouble() - 0.3) <= 1e-15,
        "single-peak fallback never overwrites a user-edited threshold");

    // 越界双峰：绝对值模式保真，不把比例夹到端点后失真。
    (void)fixture.Publish("gap-ui-threshold-out", BimodalVolume(32), 32);
    auto gateOut = std::make_shared<PeakGate>();
    PageRig outRig(fixture, false);
    outRig.page->SetGapPeakWorkForTest(MakeGateWork(gateOut));
    outRig.Show(fixture);
    Require(fixture.WaitUntil([&] { return gateOut->GetCalls() == 1; }, 15000),
        "out-of-range fixture requests the estimate");
    ReleasePeakDefaults(fixture, outRig, gateOut, 0, 3000.0, 4000.0);
    params = outRig.page->CollectForTest("Start", &isValid);
    Require(isValid && params.value("isoMode").toString() == QLatin1String("AbsoluteValue")
        && std::abs(params.value("absoluteIsoValue").toDouble() - 3500.0) <= 1e-12
        && !params.contains("dataRangeRatio"),
        "out-of-range bimodal midpoint falls back to the absolute mode");
    auto* outRatio = outRig.page->findChild<QLineEdit*>("gap-ratio");
    Require(outRatio && std::abs(outRatio->text().toDouble() - 1.0) <= 1e-15,
        "out-of-range ratio display stays clamped inside the valid domain");

    // 用户停在 Evaluate 页签时峰估完成：Start 草稿静默更新，动作/焦点不得被抢回。
    auto gateEval = std::make_shared<PeakGate>();
    PageRig evalRig(fixture, false);
    evalRig.page->SetGapPeakWorkForTest(MakeGateWork(gateEval));
    evalRig.Show(fixture);
    Require(fixture.WaitUntil([&] { return gateEval->GetCalls() == 1; }, 15000),
        "evaluate fixture requests the estimate");
    evalRig.panel->SelectAction(QStringLiteral("Evaluate"));
    Require(evalRig.panel->GetCurrentAction() == QLatin1String("Evaluate")
        && evalRig.panel->GetParameterAction() == QLatin1String("Evaluate"),
        "evaluate action is active before the estimate completes");
    ReleasePeakDefaults(fixture, evalRig, gateEval, 0, background, material);
    Require(evalRig.panel->GetCurrentAction() == QLatin1String("Evaluate")
        && evalRig.panel->GetParameterAction() == QLatin1String("Evaluate"),
        "late gap defaults never steal the Start action or focus");
    const auto evalRange = evalRig.panel->GetGapScalarRange(
        *evalRig.panel->GetSession()->GetImageDescriptor());
    Require(evalRange.has_value() && (*evalRange)[1] > (*evalRange)[0],
        "evaluate fixture range is readable");
    const double evalRatio = (peakIso - (*evalRange)[0]) / ((*evalRange)[1] - (*evalRange)[0]);
    const auto evalStart = evalRig.panel->GetActionParameters("Start");
    Require(std::abs(evalStart.value("dataRangeRatio").toDouble(-1.0) - evalRatio) <= 1e-15
        && std::abs(evalStart.value("backgroundMean").toDouble(-1.0) - background) <= 1e-15
        && std::abs(evalStart.value("materialMean").toDouble(-1.0) - material) <= 1e-15,
        "late gap defaults are written silently into the Start draft");

    // 峰估在途时拖动直方图背景：完成后的后台结果不得覆盖用户拖动。
    auto gateDrag = std::make_shared<PeakGate>();
    PageRig dragRig(fixture, false);
    dragRig.page->SetGapPeakWorkForTest(MakeGateWork(gateDrag));
    dragRig.Show(fixture);
    Require(fixture.WaitUntil([&] { return gateDrag->GetCalls() == 1; }, 15000),
        "drag fixture requests the estimate");
    auto* dragStatistics = dragRig.panel->GetGrayStatisticsWidget();
    Require(dragStatistics != nullptr, "drag histogram statistics exist");
    dragStatistics->show();
    dragRig.panel->RefreshGrayStatistics();
    Require(dragStatistics->onMarker != nullptr, "gap histogram marker editing is wired");
    dragStatistics->onMarker(QStringLiteral("backgroundMean"), 123.0);
    ReleasePeakDefaults(fixture, dragRig, gateDrag, 0, background, material);
    auto* dragBackground = dragRig.page->findChild<QLineEdit*>("gap-background");
    Require(dragBackground && std::abs(dragBackground->text().toDouble() - 123.0) <= 1e-12,
        "histogram drag survives the late peak estimate");
    const auto dragStart = dragRig.panel->GetActionParameters("Start");
    Require(std::abs(dragStart.value("backgroundMean").toDouble(-1.0) - 123.0) <= 1e-12
        && std::abs(dragStart.value("materialMean").toDouble(-1.0) - material) <= 1e-12,
        "dragged background mean is kept in the Start draft");

    // 峰估在途点击开始：恢复后实际提交的比例必须等于双峰中点。
    auto gateDefer = std::make_shared<PeakGate>();
    PageRig deferRig(fixture, false);
    deferRig.page->SetGapPeakWorkForTest(MakeGateWork(gateDefer));
    deferRig.Show(fixture);
    Require(fixture.WaitUntil([&] { return gateDefer->GetCalls() == 1; }, 15000),
        "deferred fixture requests the estimate");
    const int startsBefore = CountRecords(fixture.Context().records, "Start");
    deferRig.page->findChild<QPushButton*>("gap-start")->click();
    fixture.Pump(80);
    Require(deferRig.page->GetGapPeakStateForTest().value("isAwaitingStart").toBool(),
        "deferred Start waits for the estimate");
    ReleasePeakDefaults(fixture, deferRig, gateDefer, 0, background, material);
    Require(fixture.WaitUntil([&] {
        return CountRecords(fixture.Context().records, "Start") == startsBefore + 1;
    }, 15000), "deferred Start fires after the estimate");
    const auto deferredParams = deferRig.LastStart();
    const auto deferredRange = deferRig.panel->GetGapScalarRange(
        *deferRig.panel->GetSession()->GetImageDescriptor());
    Require(deferredRange.has_value() && (*deferredRange)[1] > (*deferredRange)[0],
        "deferred fixture range is readable");
    const double deferredRatio = (peakIso - (*deferredRange)[0])
        / ((*deferredRange)[1] - (*deferredRange)[0]);
    Require(std::abs(deferredParams.value("dataRangeRatio").toDouble(-1.0) - deferredRatio) <= 1e-12
        && std::abs(deferredParams.value("backgroundMean").toDouble(-1.0) - background) <= 1e-12
        && std::abs(deferredParams.value("materialMean").toDouble(-1.0) - material) <= 1e-12,
        "deferred Start submits the bimodal midpoint threshold");

    // 未手改的单峰回退：先有双峰默认，再切到单峰结果，比例必须干净回到 0.5。
    auto gateFallback = std::make_shared<PeakGate>();
    PageRig fallbackRig(fixture, false);
    fallbackRig.page->SetGapPeakWorkForTest(MakeGateWork(gateFallback));
    fallbackRig.Show(fixture);
    Require(fixture.WaitUntil([&] { return gateFallback->GetCalls() == 1; }, 15000),
        "fallback fixture requests the estimate");
    ReleasePeakDefaults(fixture, fallbackRig, gateFallback, 0, 10.0, 200.0);
    auto* fallbackRatio = fallbackRig.page->findChild<QLineEdit*>("gap-ratio");
    Require(fallbackRatio && std::abs(fallbackRatio->text().toDouble() - 0.105) <= 1e-12,
        "bimodal default is applied before the single-peak source");
    (void)fixture.Publish("gap-ui-threshold-fallback", BimodalVolume(32, 20.0f, 300.0f), 32);
    fallbackRig.page->Refresh();
    Require(fixture.WaitUntil([&] { return gateFallback->GetCalls() >= 2; }, 15000),
        "fallback source switch requests a new estimate");
    gateFallback->SetResult(1, QJsonObject{{"isAvailable", false}, {"reason", "too-few-peaks"}});
    gateFallback->ReleaseThrough(2);
    Require(fixture.WaitUntil([&] {
        const auto state = fallbackRig.page->GetGapPeakStateForTest();
        return !state.value("isRunning").toBool() && state.value("isCompleted").toBool();
    }, 15000), "single-peak fallback completes");
    fallbackRatio = fallbackRig.page->findChild<QLineEdit*>("gap-ratio");
    Require(fallbackRatio && std::abs(fallbackRatio->text().toDouble() - 0.5) <= 1e-15,
        "unedited single-peak fallback resets the ratio display to 0.5");
    bool fallbackValid = false;
    const auto fallbackParams = fallbackRig.page->CollectForTest("Start", &fallbackValid);
    const auto fallbackRange = fallbackRig.panel->GetGapScalarRange(
        *fallbackRig.panel->GetSession()->GetImageDescriptor());
    Require(fallbackValid && fallbackRange.has_value()
        && std::abs(fallbackParams.value("dataRangeRatio").toDouble(-1.0) - 0.5) <= 1e-15,
        "unedited single-peak fallback submits the range midpoint ratio");
    auto* fallbackAbsolute = fallbackRig.page->findChild<QLineEdit*>("gap-absolute");
    const double fallbackMid = (*fallbackRange)[0]
        + 0.5 * ((*fallbackRange)[1] - (*fallbackRange)[0]);
    Require(fallbackAbsolute
        && std::abs(fallbackAbsolute->property("fullNumericValue").toDouble() - fallbackMid)
            <= 1e-15 * std::max(std::abs(fallbackMid), 1e-12),
        "unedited single-peak fallback keeps the midpoint absolute threshold");
    const auto fallbackStart = fallbackRig.panel->GetActionParameters("Start");
    Require(std::abs(fallbackStart.value("backgroundMean").toDouble(-1.0) - (*fallbackRange)[0])
            <= 1e-15
        && std::abs(fallbackStart.value("materialMean").toDouble(-1.0) - (*fallbackRange)[1])
            <= 1e-15,
        "single-peak fallback backfills range means into the Start draft");
    std::cout << "PASS GapUi.ThresholdDefaults" << '\n';
}

void CheckThresholdTinyRange(Fixture& fixture)
{
    // 极小 float32 区间（1e-4 ~ 1e-2）：默认阈值必须保留完整 double，不能被显示量化。
    constexpr int side = 16;
    const auto count = static_cast<std::size_t>(side) * side * side;
    std::vector<float> voxels(count, 9.1234567e-3f);
    const std::size_t backgroundCount = count / 3;
    for (std::size_t index = 0; index < backgroundCount; ++index) voxels[index] = 2.3456789e-4f;
    voxels[count - 1] = 1.0e-4f;
    voxels[count - 2] = 1.0e-2f;
    (void)fixture.Publish("gap-ui-threshold-tiny", std::move(voxels), side);
    auto gate = std::make_shared<PeakGate>();
    PageRig rig(fixture, false);
    rig.page->SetGapPeakWorkForTest(MakeGateWork(gate));
    rig.Show(fixture);
    Require(fixture.WaitUntil([&] { return gate->GetCalls() == 1; }, 15000),
        "tiny-range fixture requests the estimate");
    constexpr double background = 2.3456789e-4;
    constexpr double material = 9.1234567e-3;
    ReleasePeakDefaults(fixture, rig, gate, 0, background, material);
    const double peakIso = 0.5 * (background + material);
    const auto range = rig.panel->GetGapScalarRange(*rig.panel->GetSession()->GetImageDescriptor());
    Require(range.has_value() && (*range)[1] > (*range)[0], "tiny scalar range is readable");
    const double low = (*range)[0], high = (*range)[1];
    const double expectedRatio = (peakIso - low) / (high - low);
    bool isValid = false;
    const auto params = rig.page->CollectForTest("Start", &isValid);
    Require(isValid, "tiny-range defaults collect valid Start parameters");
    const double submittedRatio = params.value("dataRangeRatio").toDouble(-1.0);
    Require(!params.contains("absoluteIsoValue")
        && std::abs(submittedRatio - expectedRatio)
            <= 1e-15 * std::max(1.0, std::abs(expectedRatio))
        && std::abs(low + submittedRatio * (high - low) - peakIso)
            <= 1e-15 * std::max(std::abs(peakIso), 1e-12),
        "tiny-range default threshold keeps the full double instead of the 5-digit display");
    auto* absolute = rig.page->findChild<QLineEdit*>("gap-absolute");
    Require(absolute
        && std::abs(absolute->property("fullNumericValue").toDouble() - peakIso)
            <= 1e-15 * std::max(std::abs(peakIso), 1e-12),
        "tiny-range absolute field keeps the full double");

    // 负数跨 0 的极小 float32 区间：比例/绝对值仍须保留完整 double。
    const auto signedCount = static_cast<std::size_t>(side) * side * side;
    std::vector<float> signedVoxels(signedCount, 4.0e-3f);
    const std::size_t signedBackgroundCount = signedCount / 3;
    for (std::size_t index = 0; index < signedBackgroundCount; ++index)
        signedVoxels[index] = -3.0e-3f;
    signedVoxels[signedCount - 1] = -3.45e-3f;
    signedVoxels[signedCount - 2] = 4.56e-3f;
    (void)fixture.Publish("gap-ui-threshold-tiny-signed", std::move(signedVoxels), side);
    auto signedGate = std::make_shared<PeakGate>();
    PageRig signedRig(fixture, false);
    signedRig.page->SetGapPeakWorkForTest(MakeGateWork(signedGate));
    signedRig.Show(fixture);
    Require(fixture.WaitUntil([&] { return signedGate->GetCalls() == 1; }, 15000),
        "signed tiny-range fixture requests the estimate");
    constexpr double signedBackground = -3.0e-3;
    constexpr double signedMaterial = 4.0e-3;
    ReleasePeakDefaults(fixture, signedRig, signedGate, 0, signedBackground, signedMaterial);
    const double signedPeakIso = 0.5 * (signedBackground + signedMaterial);
    const auto signedRange = signedRig.panel->GetGapScalarRange(
        *signedRig.panel->GetSession()->GetImageDescriptor());
    Require(signedRange.has_value() && (*signedRange)[1] > (*signedRange)[0],
        "signed tiny scalar range is readable");
    const double signedLow = (*signedRange)[0], signedHigh = (*signedRange)[1];
    const double signedRatio = (signedPeakIso - signedLow) / (signedHigh - signedLow);
    bool signedValid = false;
    const auto signedParams = signedRig.page->CollectForTest("Start", &signedValid);
    const double signedSubmitted = signedParams.value("dataRangeRatio").toDouble(-1.0);
    Require(signedValid && !signedParams.contains("absoluteIsoValue")
        && std::abs(signedSubmitted - signedRatio)
            <= 1e-15 * std::max(1.0, std::abs(signedRatio))
        && std::abs(signedLow + signedSubmitted * (signedHigh - signedLow) - signedPeakIso)
            <= 1e-15 * std::max(std::abs(signedPeakIso), 1e-12),
        "signed tiny-range default threshold keeps the full double");
    auto* signedAbsolute = signedRig.page->findChild<QLineEdit*>("gap-absolute");
    Require(signedAbsolute
        && std::abs(signedAbsolute->property("fullNumericValue").toDouble() - signedPeakIso)
            <= 1e-15 * std::max(std::abs(signedPeakIso), 1e-12),
        "signed tiny-range absolute field keeps the full double");
    std::cout << "PASS GapUi.ThresholdTinyRange" << '\n';
}

void CheckExecutionFailureBanner(Fixture& fixture)
{
    (void)fixture.Publish("gap-ui-banner", BimodalVolume(16), 16);
    QWidget window;
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    window.resize(560, 720);
    auto* panel = new ModulePanel(fixture.Context(), "Surface", &window);
    panel->resize(560, 720);
    auto* footer = panel->findChild<QWidget*>("businessCommandFooter");
    auto* message = panel->findChild<QLabel*>("businessRecovery");
    Require(footer && message, "execution banner and footer exist");
    panel->AttachAction("Fail", {}, [panel](std::uint64_t id, const QJsonObject&) {
        panel->SetComplete(id, "Failed",
            {{"message", "Surface material range estimation could not identify two reliable peaks."},
             {"failureReason", 6}});
    }, TestPolicy::Compute, true);
    panel->AttachAction("Ok", {}, [panel](std::uint64_t id, const QJsonObject&) {
        panel->SetComplete(id, "Succeeded", {});
    }, TestPolicy::Compute, true);
    window.show();
    fixture.Pump(120);
    panel->SendAction("Fail", {});
    fixture.Pump(200);
    Require(message->isVisible(), "failure banner becomes visible");
    Require(message->height() > 0, "failure banner gets a real height");
    Require(message->text().contains(QStringLiteral("手动设置"))
            && message->text().contains(QStringLiteral("双峰")),
        "failure banner gives actionable Chinese guidance instead of the generic fallback");
    Require(footer->height() >= message->geometry().bottom(),
        "failure banner is not clipped by the footer height");
    const int visibleMaximum = footer->maximumHeight();
    panel->SendAction("Ok", {});
    fixture.Pump(200);
    Require(!message->isVisible(), "success hides the failure banner");
    Require(footer->maximumHeight() < visibleMaximum,
        "success shrinks the footer height back");
    std::cout << "PASS GapUi.ExecutionFailureBanner" << '\n';
}

QTreeWidgetItem* FindTreeItem(QTreeWidget* tree, const std::function<bool(QTreeWidgetItem*)>& match)
{
    if (!tree) return nullptr;
    std::function<QTreeWidgetItem*(QTreeWidgetItem*)> visit = [&](QTreeWidgetItem* item) -> QTreeWidgetItem* {
        if (!item) return nullptr;
        if (match(item)) return item;
        for (int index = 0; index < item->childCount(); ++index)
            if (auto* found = visit(item->child(index))) return found;
        return nullptr;
    };
    for (int index = 0; index < tree->topLevelItemCount(); ++index)
        if (auto* found = visit(tree->topLevelItem(index))) return found;
    return nullptr;
}
QTreeWidgetItem* FindTreeItemByTitle(QTreeWidget* tree, const QString& title)
{
    return FindTreeItem(tree, [&title](QTreeWidgetItem* item) { return item->text(0) == title; });
}
QTreeWidgetItem* FindTreeItemByRef(QTreeWidget* tree, const QString& ref)
{
    return FindTreeItem(tree, [&ref](QTreeWidgetItem* item) {
        return item->data(0, Qt::UserRole).toJsonObject()["ref"].toString() == ref;
    });
}
void CountTreeKinds(QTreeWidgetItem* item, QHash<QString, int>& counts)
{
    if (!item) return;
    ++counts[item->data(0, Qt::UserRole).toJsonObject()["kind"].toString()];
    for (int index = 0; index < item->childCount(); ++index)
        CountTreeKinds(item->child(index), counts);
}
QHash<QString, int> TreeKinds(QTreeWidget* tree)
{
    QHash<QString, int> counts;
    if (tree)
        for (int index = 0; index < tree->topLevelItemCount(); ++index)
            CountTreeKinds(tree->topLevelItem(index), counts);
    return counts;
}
QJsonArray FlattenModuleNodes(const QJsonArray& values, const QString& module)
{
    QJsonArray flat;
    std::function<void(const QJsonArray&)> append = [&](const QJsonArray& list) {
        for (const auto& value : list) {
            auto node = value.toObject();
            const auto children = node.take("children").toArray();
            if (node["module"].toString().isEmpty()) node["module"] = module;
            flat.append(node);
            append(children);
        }
    };
    append(values);
    return flat;
}

// R3-1：真实 PrototypePage 表面测定页的失败横幅必须可见、常驻、可操作且不遮挡生成按钮。
void CheckPrototypePageSurfaceFailure(Fixture& fixture)
{
    (void)fixture.Publish("r3-surface-failure", BimodalVolume(16), 16);
    QWidget window;
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    window.resize(520, 760);
    auto* panel = new ModulePanel(fixture.Context(), "Surface", &window);
    const auto defaults = GetJson(R"({"componentSelection":"All","initialIsoValue":null,
        "materialRange":null,"seedModelPoint":null,"analysisRoi":"","parentGeneration":"",
        "minimumObjectVoxels":"0"})");
    auto attempts = std::make_shared<int>(0);
    auto statusAtSubmit = std::make_shared<QVector<bool>>();
    auto statusPointer = std::make_shared<QPointer<QLabel>>();
    panel->AttachAction("GlobalAutomatic", defaults,
        [panel, attempts, statusAtSubmit, statusPointer](std::uint64_t id, const QJsonObject& params) {
            ++*attempts;
            statusAtSubmit->append(*statusPointer && (*statusPointer)->isVisible());
            const bool hasRoi = !params.value("analysisRoi").toString().isEmpty();
            if (hasRoi || *attempts == 1) {
                panel->SetComplete(id, "Failed",
                    {{"message", "Surface material range estimation could not identify two reliable peaks."},
                     {"failureReason", 6}});
            } else {
                panel->SetComplete(id, "Succeeded", {});
            }
        }, TestPolicy::Compute, true);
    auto* page = BuildPrototypePage("surface", panel, &window);
    Require(page, "surface prototype page builds");
    page->resize(520, 760);
    *statusPointer = page->findChild<QLabel*>("prototypeStatus");
    auto* run = page->findChild<QPushButton*>("surface-run");
    auto* status = page->findChild<QLabel*>("prototypeStatus");
    auto* footer = page->findChild<QWidget*>("prototypePageFooter");
    Require(run && status && footer, "surface-run, status label and footer exist");
    window.show();
    page->show();
    fixture.Pump(150);
    Require(run->isEnabled(), "surface-run is enabled with an input");

    const auto checkBanner = [&](const char* stage) {
        Require(status->isVisible(), stage);
        Require(status->height() > 0 && status->width() > 0, "banner has a real size");
        const auto text = status->text();
        Require(text.contains(QStringLiteral("双峰"))
            && text.contains(QStringLiteral("手动设置"))
            && text.contains(QStringLiteral("初始 ISO")),
            "banner gives actionable Chinese guidance");
        Require(!text.contains(QStringLiteral("操作未完成")), "banner is not the generic fallback");
        Require(!text.contains(QStringLiteral("bytes="))
            && !text.contains(QStringLiteral("could not identify")),
            "banner has no raw technical string");
        Require(run->isVisible() && run->height() > 0, "surface-run stays visible");
        const QRect statusRect(status->mapTo(footer, QPoint(0, 0)), status->size());
        const QRect runRect(run->mapTo(footer, QPoint(0, 0)), run->size());
        Require(statusRect.bottom() < runRect.top(), "banner does not overlap surface-run");
        Require(statusRect.left() >= 0 && statusRect.right() <= footer->width(),
            "banner is not horizontally clipped");
        Require(runRect.bottom() <= footer->height() && footer->isVisible(),
            "surface-run is not clipped by the footer");
        Require(footer->height() <= page->height(), "footer fits inside the page");
    };

    // 无 ROI：走页脚真实“生成表面”按钮，失败必须落在真实页面状态区。
    run->click();
    Require(fixture.WaitUntil([&] { return status->isVisible() && !status->text().isEmpty(); }, 10000),
        "no-ROI failure banner becomes visible");
    checkBanner("no-ROI failure banner is visible");
    // 错误态不得 6 秒自动消失；这里真实等待超过原定时器。
    fixture.Pump(6500);
    Require(status->isVisible() && status->text().contains(QStringLiteral("双峰")),
        "error banner survives past the old 6s auto-hide window");

    // 下一次提交开始即清除旧错误，成功完成保持清除。
    run->click();
    Require(fixture.WaitUntil([&] { return !status->isVisible(); }, 5000),
        "success clears the error banner");
    Require(statusAtSubmit->size() >= 2 && !statusAtSubmit->at(1),
        "a new submission clears the previous banner before sending");

    // 有 ROI：同页另一条真实提交路径也必须显示同样的中文引导。
    Require(page->SetFieldText("surface-region", GetRefText(GetTestDataRef(777))),
        "surface region reference can be set");
    fixture.Pump(80);
    run->click();
    Require(fixture.WaitUntil([&] { return status->isVisible() && !status->text().isEmpty(); }, 10000),
        "ROI failure banner becomes visible");
    checkBanner("ROI failure banner is visible");
    std::cout << "PASS PrototypePage.SurfaceFailureBanner" << '\n';
}

// 非 business 动作与校正发布/丢弃的失败终态也必须落到真实 PrototypePage 状态区。
void CheckPrototypePageTerminalFailures(Fixture& fixture)
{
    (void)fixture.Publish("r3-artifact-terminal", BimodalVolume(16), 16);
    QWidget window;
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    window.resize(520, 760);
    auto* panel = new ModulePanel(fixture.Context(), "Artifact", &window);
    auto shouldFail = std::make_shared<bool>(true);
    const auto terminal = [panel, shouldFail](std::uint64_t id, const QJsonObject&) {
        if (*shouldFail)
            panel->SetComplete(id, "Failed",
                {{"message", "Artifact candidate publish could not complete."}});
        else
            panel->SetComplete(id, "Succeeded", {});
    };
    const auto artifactDefaults = GetJson(R"({"source":"current","processingRoi":"",
        "protectionRoi":"","qualityRoi":"","timeoutMs":null,
        "ring":{"axis":2,"centerIndex":null,"threshMin":0,"threshMax":1,"threshold":1,
            "angularMin":30,"ringWidth":3,"mode":"Wrap","strength":1,"maxCorrection":1},
        "diffusion":{"iterations":4,"threshold":1,"factor":0.25,"slabDepth":8}})");
    panel->AttachAction("Ring", artifactDefaults, terminal, TestPolicy::Compute, true);
    panel->AttachAction("Commit", {{"requestId", ""}}, terminal, TestPolicy::Compute, true);
    // 丢弃走同一终态映射；与发布共用 terminal 桩，单独覆盖失败横幅。
    panel->AttachAction("Discard", {}, terminal, TestPolicy::Compute, true);
    auto* page = BuildPrototypePage("artifact", panel, &window);
    Require(page, "artifact prototype page builds");
    page->resize(520, 760);
    window.show();
    page->show();
    fixture.Pump(150);
    auto* status = page->findChild<QLabel*>("prototypeStatus");
    auto* generate = page->findChild<QPushButton*>("artifact-generate");
    Require(status && generate, "artifact generate button and status exist");
    Require(generate->isEnabled(), "artifact generate is enabled without a candidate");

    // business=false 分支：参数/输入失败显示中文终态，成功清除。
    generate->click();
    Require(fixture.WaitUntil([&] { return status->isVisible() && !status->text().isEmpty(); }, 10000),
        "non-business failure banner becomes visible");
    Require(!status->text().contains(QStringLiteral("could not")),
        "non-business failure is localized");
    *shouldFail = false;
    generate->click();
    Require(fixture.WaitUntil([&] { return !status->isVisible(); }, 5000),
        "non-business success clears the banner");

    // 发布/丢弃专用分支：有当前候选时发布失败同样可见，成功清除。
    *shouldFail = true;
    panel->SetState({{"hasCandidate", true}, {"isCandidateCurrent", true}, {"requestId", "1"}});
    page->Refresh();
    fixture.Pump(120);
    auto* publish = page->findChild<QPushButton*>("artifact-publish");
    Require(publish && publish->isVisible() && publish->isEnabled(),
        "artifact publish is visible and enabled with a current candidate");
    publish->click();
    Require(fixture.WaitUntil([&] { return status->isVisible() && !status->text().isEmpty(); }, 10000),
        "artifact publish failure banner becomes visible");
    Require(!status->text().contains(QStringLiteral("could not")),
        "artifact publish failure is localized");
    *shouldFail = false;
    publish->click();
    Require(fixture.WaitUntil([&] { return !status->isVisible(); }, 5000),
        "artifact publish success clears the banner");

    // 丢弃候选与发布共用同一终态映射：失败必须显示本地化横幅，成功清除。
    *shouldFail = true;
    auto* discard = page->findChild<QPushButton*>("artifact-discard");
    Require(discard && discard->isVisible() && discard->isEnabled(),
        "artifact discard is visible and enabled with a current candidate");
    discard->click();
    Require(fixture.WaitUntil([&] { return status->isVisible() && !status->text().isEmpty(); }, 10000),
        "artifact discard failure banner becomes visible");
    Require(!status->text().contains(QStringLiteral("could not")),
        "artifact discard failure is localized");
    *shouldFail = false;
    discard->click();
    Require(fixture.WaitUntil([&] { return !status->isVisible(); }, 5000),
        "artifact discard success clears the banner");
    // 丢弃成功后候选消失；桩面板没有真实业务状态，这里显式同步后生成按钮才恢复。
    panel->SetState({{"hasCandidate", false}, {"isCandidateCurrent", false}, {"requestId", ""}});
    page->Refresh();
    fixture.Pump(120);
    Require(generate->isEnabled(), "artifact generate is enabled again after the discard");

    // SetStatus 契约：错误常驻到切换数据源。同源刷新不得清除，真实换源必须清除。
    *shouldFail = true;
    generate->click();
    Require(fixture.WaitUntil([&] { return status->isVisible() && !status->text().isEmpty(); }, 10000),
        "error banner is visible before the refresh checks");
    page->Refresh();
    fixture.Pump(150);
    Require(status->isVisible() && !status->text().isEmpty(),
        "same-source refresh keeps the error banner");
    (void)fixture.Publish("r3-artifact-switch", BimodalVolume(24), 24);
    page->Refresh();
    fixture.Pump(150);
    Require(!status->isVisible(), "real data-source switch clears the stale error banner");
    std::cout << "PASS PrototypePage.TerminalFailures" << '\n';
}

struct SyntheticSceneGraph final {
    QJsonObject graph;
    QString base;
    QString gapLabel;
    QString gapParentLabel;
    QString gapVoidSurface;
    QString gapResult;
    QString partLabel;
    // 交互编辑操作名 -> 该次编辑提交的 labelMap3D 修订；全部应识别为 part-labels。
    QJsonObject partEditLabels;
    QString partResult;
    QString alignmentReference;
    QString alignmentMesh;
    QString cropMesh;
    QString cropVolume;
    QString surfaceGeneration;
    QString surfaceMesh;
};

SyntheticSceneGraph BuildSyntheticSceneGraph(TestWorkflow& workflow)
{
    const auto base = GetTestDataRef(9001);
    const auto gapLabel = GetTestDataRef(9002);
    const auto gapParentLabel = GetTestDataRef(9003);
    const auto gapVoidSurface = GetTestDataRef(9004);
    const auto gapVoids = GetTestDataRef(9005);
    const auto gapResult = GetTestDataRef(9006);
    const auto partLabel = GetTestDataRef(9007);
    const auto partResult = GetTestDataRef(9008);
    const auto alignmentReference = GetTestDataRef(9009);
    const auto alignmentMesh = GetTestDataRef(9010);
    const auto cropMesh = GetTestDataRef(9011);
    const auto cropVolume = GetTestDataRef(9012);
    const auto surfaceGeneration = GetTestDataRef(9013);
    const auto surfaceMesh = GetTestDataRef(9014);
    HostDataCatalog catalog;
    const auto add = [&catalog](const DataRevisionRef& revision, const DataTypeId& type,
        std::vector<DataInputRef> inputs, const std::string& producer, const std::string& operation) {
        catalog.data.push_back(HostDataDescriptor{revision, type, std::move(inputs),
            DataProvenance{producer, operation, "1", {}}});
    };
    add(base, DataTypes::imageGrid3D, {}, "org.mvvcvtk.host", "load");
    add(gapLabel, DataTypes::labelMap3D, {{"source-volume", base}}, "GapAnalysis", "analyze-labels");
    add(gapParentLabel, DataTypes::labelMap3D, {{"source-volume", base}}, "GapAnalysis", "retain-parent-labels");
    add(gapVoidSurface, DataTypes::surfaceMesh,
        {{"source-volume", base}, {"labels", gapLabel}}, "GapAnalysis", "extract-void-surface");
    add(gapVoids, DataTypeId{"org.mvvcvtk.gap-analysis.void-table", 1},
        {{"source-volume", base}, {"labels", gapLabel}}, "GapAnalysis", "project-void-regions");
    add(gapResult, DataTypeId{"org.mvvcvtk.gap-analysis.result-set", 1},
        {{"source-volume", base}, {"labels", gapLabel}, {"void-regions", gapVoids}, {"void-surface", gapVoidSurface}},
        "GapAnalysis", "collect-results");
    add(partLabel, DataTypes::labelMap3D, {{"source-volume", base}}, "part-segmentation", "segment:1:2");
    // 交互编辑提交的标签修订用操作名作为 provenance，而不是 segment: 前缀；
    // 操作名与上游 PartSegmentationHostFeature 的提交白名单一一对应。
    const QStringList partEditOperations{"brush", "erase", "fill", "remove-islands",
        "grow", "split", "merge", "remove", "undo", "redo"};
    for (int index = 0; index < partEditOperations.size(); ++index)
        add(GetTestDataRef(9020 + index), DataTypes::labelMap3D, {{"source-volume", base}},
            "part-segmentation", partEditOperations.at(index).toStdString());
    add(partResult, DataTypeId{"org.mvvcvtk.part-segmentation.result-set", 1},
        {{"source-volume", base}, {"labels", partLabel}}, "part-segmentation", "segment:1:2");
    add(alignmentReference, DataTypeId{"org.mvvcvtk.metrology-alignment.reference", 1},
        {}, "metrology-alignment", "import-stl");
    add(alignmentMesh, DataTypes::surfaceMesh,
        {{"reference-source", alignmentReference}}, "metrology-alignment", "import-stl");
    add(cropMesh, DataTypes::surfaceMesh, {}, "OrthogonalCrop", "register-mesh-input");
    add(cropVolume, DataTypes::imageGrid3D, {{"source-data", base}}, "OrthogonalCrop", "materialize-crop");
    add(surfaceMesh, DataTypes::surfaceMesh, {{"source-volume", base}},
        "surface-determination", "global-automatic-surface:1");
    add(surfaceGeneration, DataTypeId{"org.mvvcvtk.surface-determination.generation", 1},
        {{"source-volume", base}, {"mesh", surfaceMesh}},
        "surface-determination", "global-automatic-surface:1");
    workflow.getSurfaceOrdinal = [generation = GetRefText(surfaceGeneration)](
        const QString& ref) -> std::optional<std::uint64_t> {
        return ref == generation ? std::optional<std::uint64_t>(1) : std::nullopt;
    };
    workflow.getResultRetained = [](DataRevisionRef) { return false; };
    SyntheticSceneGraph result;
    result.graph = workflow.BuildPublishedGraph(catalog);
    result.base = GetRefText(base);
    result.gapLabel = GetRefText(gapLabel);
    result.gapParentLabel = GetRefText(gapParentLabel);
    result.gapVoidSurface = GetRefText(gapVoidSurface);
    result.gapResult = GetRefText(gapResult);
    result.partLabel = GetRefText(partLabel);
    for (int index = 0; index < partEditOperations.size(); ++index)
        result.partEditLabels.insert(partEditOperations.at(index),
            GetRefText(GetTestDataRef(9020 + index)));
    result.partResult = GetRefText(partResult);
    result.alignmentReference = GetRefText(alignmentReference);
    result.alignmentMesh = GetRefText(alignmentMesh);
    result.cropMesh = GetRefText(cropMesh);
    result.cropVolume = GetRefText(cropVolume);
    result.surfaceGeneration = GetRefText(surfaceGeneration);
    result.surfaceMesh = GetRefText(surfaceMesh);
    return result;
}

// R3-2：四类内部辅助子产物都必须收编到结果集节点，不再平铺成标签/表面网格。
void CheckSceneTreeAuxiliaryProjection()
{
    TestWorkflow workflow;
    const auto synthetic = BuildSyntheticSceneGraph(workflow);
    const auto graphNode = [&](const QString& ref) {
        for (const auto& value : synthetic.graph["nodes"].toArray())
            if (value.toObject()["ref"].toString() == ref) return value.toObject();
        return QJsonObject{};
    };
    Require(graphNode(synthetic.gapVoidSurface)["auxiliaryKind"].toString() == "gap-void-surface",
        "gap void surface is marked internal auxiliary");
    Require(graphNode(synthetic.gapLabel)["auxiliaryKind"].toString() == "gap-labels",
        "gap labels are marked internal auxiliary");
    Require(graphNode(synthetic.gapParentLabel)["auxiliaryKind"].toString() == "gap-parent-labels",
        "gap parent labels are marked internal auxiliary");
    Require(graphNode(synthetic.partLabel)["auxiliaryKind"].toString() == "part-labels",
        "part labels are marked internal auxiliary");
    // R3-2 阻断项：交互编辑（brush/erase/fill/remove-islands/grow/split/merge/remove/
    // undo/redo）提交的 labelMap3D 与 segment: 结果同属结果集，必须整体收编。
    for (auto it = synthetic.partEditLabels.begin(); it != synthetic.partEditLabels.end(); ++it) {
        const auto node = graphNode(it.value().toString());
        if (!(node["isInternalAuxiliary"].toBool()
            && node["auxiliaryKind"].toString() == QStringLiteral("part-labels")))
            throw std::runtime_error(QStringLiteral("part edit operation %1 is not part-labels")
                .arg(it.key()).toStdString());
    }
    Require(graphNode(synthetic.alignmentMesh)["auxiliaryKind"].toString() == "alignment-reference-mesh",
        "alignment reference mesh is marked internal auxiliary");
    Require(graphNode(synthetic.cropMesh)["auxiliaryKind"].toString() == "crop-mesh-input",
        "crop mesh input is marked internal auxiliary");
    Require(!graphNode(synthetic.gapResult)["isInternalAuxiliary"].toBool()
        && !graphNode(synthetic.partResult)["isInternalAuxiliary"].toBool()
        && !graphNode(synthetic.surfaceMesh)["isInternalAuxiliary"].toBool()
        && !graphNode(synthetic.cropVolume)["isInternalAuxiliary"].toBool(),
        "result sets, formal surface and crop output stay first class");

    QJsonArray moduleNodes{
        QJsonObject{{"id","gap-result:"+synthetic.gapResult},{"title","孔隙分析结果1"},
            {"status","孔隙率 5%"},{"module","Gap"},
            {"actions",QJsonArray{"Overlay","SetDisplay","Exit","Start"}},
            {"patches",QJsonObject{}},{"children",QJsonArray{}}},
        QJsonObject{{"id","alignment-reference:"+synthetic.alignmentReference},{"title","名义参考"},
            {"status","当前输入"},{"module","Alignment"},
            {"actions",QJsonArray{"ImportReference","SaveRecipe","Restore"}},
            {"patches",QJsonObject{}},{"children",QJsonArray{}}},
        QJsonObject{{"id","part-batch:seg|1:1|1|1|1"},{"title","零件分割结果1"},{"status","2 件"},
            {"module","Part"},{"kind","part-batch"},{"actions",QJsonArray{"SetBatchVisible"}},
            {"patches",QJsonObject{}},{"childCount",2},{"children",QJsonArray{
                QJsonObject{{"id","part:p1"},{"title","零件 1"},{"status","1 mm³"},
                    {"actions",QJsonArray{"Highlight"}},{"children",QJsonArray{}}},
                QJsonObject{{"id","part:p2"},{"title","零件 2"},{"status","1 mm³"},
                    {"actions",QJsonArray{"Highlight"}},{"children",QJsonArray{}}}}}}};
    QJsonObject graph = synthetic.graph;
    graph["sources"] = QJsonArray{QJsonObject{{"datasetId","fixture-source"},
        {"displayName","fixture-source"},{"isCurrent",true},
        {"volume",QJsonObject{{"ref",synthetic.base},{"status","当前输入"}}}}};
    ObjectBrowser browser;
    browser.resize(480, 700);
    browser.SetObjects(graph, {}, moduleNodes, synthetic.base, {});
    auto* tree = browser.findChild<QTreeWidget*>("workbenchObjects");
    Require(tree, "scene tree exists");
    const auto kinds = TreeKinds(tree);
    Require(kinds.value(QStringLiteral("labels")) == 0, "no label directory nodes are projected");
    Require(kinds.value(QStringLiteral("surface")) == 1,
        "only the formal surface is projected; auxiliary meshes are hidden");
    // 全部交互编辑标签既不能带 labels kind，也不能以“标签 N”标题泄漏到任意层级。
    const std::function<bool(QTreeWidgetItem*)> leaksLabelNode = [&](QTreeWidgetItem* item) {
        if (!item) return false;
        const auto node = item->data(0, Qt::UserRole).toJsonObject();
        if (node["kind"].toString() == QStringLiteral("labels")
            || item->text(0).startsWith(QStringLiteral("标签"))) return true;
        for (int index = 0; index < item->childCount(); ++index)
            if (leaksLabelNode(item->child(index))) return true;
        return false;
    };
    bool labelLeaked = false;
    for (int index = 0; index < tree->topLevelItemCount(); ++index)
        labelLeaked = labelLeaked || leaksLabelNode(tree->topLevelItem(index));
    Require(!labelLeaked, "no auxiliary part edit label leaks as a top-level 标签 node");

    auto* gapCategory = FindTreeItemByTitle(tree, QStringLiteral("孔隙"));
    Require(gapCategory && gapCategory->childCount() == 1,
        "孔隙 category shows exactly one result entry");
    Require(gapCategory->text(1) == QStringLiteral("1"), "孔隙 category count is 1");
    auto* gapItem = gapCategory->child(0);
    Require(gapItem->text(0) == QStringLiteral("孔隙分析结果1"), "gap batch title is preserved");
    const auto gapNodeJson = gapItem->data(0, Qt::UserRole).toJsonObject();
    const auto gapActions = gapNodeJson["actions"].toArray();
    Require(gapActions.contains(QStringLiteral("UnloadResult"))
        && !gapActions.contains(QStringLiteral("GraphInfo"))
        && !gapActions.contains(QStringLiteral("KeepResult"))
        && !gapActions.contains(QStringLiteral("ReleaseResult")),
        "gap result exposes only the safe delete entry");
    Require(!gapActions.contains(QStringLiteral("ActivateResult")),
        "gap result never gets Part-only ActivateResult");
    const auto gapUnload = gapNodeJson["patches"].toObject()
        .value("UnloadResult").toObject();
    Require(gapUnload["graphRevision"].toString() == synthetic.gapResult,
        "gap result unload targets the whole result-set revision");
    // 与 TestWindow 的“删除结果”分支同构：缺 isResult 会绕过确认与原子释放。
    Require(gapUnload["isResult"].toBool() && gapUnload.contains("isRetained")
        && !gapUnload["isRetained"].toBool() && gapUnload["releaseRetained"].toBool(),
        "gap result unload patch is a deletable result with the retention state");
    Require(gapNodeJson["kind"].toString() == QStringLiteral("result"),
        "gap result node kind selects the 删除结果 menu text");
    Require(gapNodeJson["dataActions"].toArray().contains(QStringLiteral("UnloadResult")),
        "gap result unload is delivered through the Data module");
    Require(!gapNodeJson["patches"].toObject().contains(QStringLiteral("KeepResult"))
        && !gapNodeJson["patches"].toObject().contains(QStringLiteral("ReleaseResult")),
        "gap result no longer carries retention menu patches");

    // 用户裁决（2026-11-29）：对象树只保留当前零件目录，历史零件分割结果集
    // （真实提交与目录修订快照）都不再投影，也不再出现“历史分割结果”容器。
    const std::function<bool(QTreeWidgetItem*)> leaksPartHistory = [&](QTreeWidgetItem* item) {
        if (!item) return false;
        const auto node = item->data(0, Qt::UserRole).toJsonObject();
        if (node["kind"].toString() == QStringLiteral("part-history")
            || item->text(0).startsWith(QStringLiteral("历史分割结果"))) return true;
        for (int index = 0; index < item->childCount(); ++index)
            if (leaksPartHistory(item->child(index))) return true;
        return false;
    };
    bool partHistoryLeaked = false;
    for (int index = 0; index < tree->topLevelItemCount(); ++index)
        partHistoryLeaked = partHistoryLeaked || leaksPartHistory(tree->topLevelItem(index));
    Require(!partHistoryLeaked && FindTreeItemByRef(tree, synthetic.partResult) == nullptr,
        "historical part result-sets are no longer projected in the object tree");
    Require(FindTreeItemByTitle(tree, QStringLiteral("分析结果")) == nullptr,
        "an empty 分析结果 category is recycled after history removal");
    auto* partBatch = FindTreeItemByTitle(tree, QStringLiteral("零件分割结果1"));
    Require(partBatch && partBatch->data(0, Qt::UserRole).toJsonObject()["kind"].toString()
            == QStringLiteral("part-batch") && partBatch->childCount() == 2
            && !partBatch->text(0).contains(QStringLiteral("·")),
        "零件分割结果1 batch and its members project directly under the part category");
    Require(FindTreeItemByTitle(tree, QStringLiteral("全部零件 · 2")) == nullptr,
        "no 全部零件 intermediate directory is projected");
    Require(FindTreeItemByTitle(tree, QStringLiteral("名义参考")) != nullptr,
        "alignment nominal reference stays visible");
    auto* cropItem = FindTreeItemByRef(tree, synthetic.cropVolume);
    Require(cropItem && cropItem->data(0, Qt::UserRole).toJsonObject()["baseTitle"].toString()
            == QStringLiteral("裁切体"),
        "materialize-crop output is still projected as 裁切体");
    auto* surfaceItem = FindTreeItemByRef(tree, synthetic.surfaceMesh);
    Require(surfaceItem && surfaceItem->text(0) == QStringLiteral("表面1"),
        "formal surface keeps its ordinal title");
    std::cout << "PASS SceneTree.InternalAuxiliaryProjection" << '\n';
}

// R3-2 集成：真实 Gap 事务提交后，场景树只保留一个孔隙结果，整组保留/释放/卸载可执行。
void CheckGapSceneTreeRealCatalog(Fixture& fixture)
{
    const auto inputRef = fixture.Publish("r3-gap-tree", BimodalVolume(16), 16);
    QWidget host;
    host.setAttribute(Qt::WA_DontShowOnScreen, true);
    auto* panel = CreateGapTest(fixture.Context(), fixture.Gap(), &host);
    Require(panel, "Gap test module builds");
    panel->Observe();
    panel->SetParameterPatch("Start", {{"isoMode","DataRangeRatio"},{"dataRangeRatio",0.1},
        {"absoluteIsoValue",QJsonValue()},{"backgroundMean",0.0},{"materialMean",200.0}});
    const auto startId = panel->SendAction("Start", panel->GetActionParameters("Start"));
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(startId)["isTerminal"].toBool();
    }, 30000), "Gap Start reaches a terminal state");
    const auto startRecord = fixture.Context().records.GetRecord(startId);
    Require(startRecord["status"].toString() == "Succeeded",
        "Gap Start succeeds on the synthetic bimodal volume");
    const auto resultSet = startRecord["result"].toObject()["resultSet"].toString();
    Require(!resultSet.isEmpty(), "Gap result-set is published");

    panel->Observe();
    auto& workflow = fixture.Context().workflow;
    auto graph = workflow.GetPublishedGraph(*fixture.Session());
    graph["sources"] = QJsonArray{QJsonObject{{"datasetId","fixture-source"},
        {"displayName","fixture-source"},{"isCurrent",true},
        {"volume",QJsonObject{{"ref",GetRefText(inputRef)},{"status","当前输入"}}}}};
    const auto flatNodes = FlattenModuleNodes(panel->GetObjectNodes(), "Gap");
    bool hasGapNode = false;
    for (const auto& value : flatNodes)
        if (value.toObject()["id"].toString().startsWith(QStringLiteral("gap-result:")))
            hasGapNode = true;
    Require(hasGapNode, "Gap module projects its result node");
    ObjectBrowser browser;
    browser.resize(480, 700);
    browser.SetObjects(graph, {}, flatNodes, GetRefText(inputRef), {});
    auto* tree = browser.findChild<QTreeWidget*>("workbenchObjects");
    Require(tree, "scene tree exists");
    const auto kinds = TreeKinds(tree);
    Require(kinds.value(QStringLiteral("labels")) == 0
        && kinds.value(QStringLiteral("surface")) == 0,
        "real gap transaction leaks no label or surface mesh nodes");
    auto* gapCategory = FindTreeItemByTitle(tree, QStringLiteral("孔隙"));
    Require(gapCategory && gapCategory->childCount() == 1 && gapCategory->text(1) == QStringLiteral("1"),
        "real gap transaction shows exactly one 孔隙 result");
    auto* gapItem = gapCategory->child(0);
    Require(gapItem->text(0) == QStringLiteral("孔隙分析结果1"),
        "real gap batch name is preserved");
    const auto gapNodeJson = gapItem->data(0, Qt::UserRole).toJsonObject();
    Require(gapNodeJson["ref"].toString() == resultSet, "tree node targets the result-set revision");
    const auto gapActions = gapNodeJson["actions"].toArray();
    Require(gapActions.contains(QStringLiteral("UnloadResult"))
        && !gapActions.contains(QStringLiteral("GraphInfo"))
        && !gapActions.contains(QStringLiteral("KeepResult"))
        && !gapActions.contains(QStringLiteral("ReleaseResult"))
        && !gapActions.contains(QStringLiteral("ActivateResult")),
        "real gap result exposes only safe actions and no ActivateResult");
    Require(gapActions.contains(QStringLiteral("Visibility")) && gapActions.contains(QStringLiteral("Clear"))
        && gapNodeJson["isVisible"].isBool(),
        "real gap result exposes its actual visibility and a clear entry");
    // 真实节点的卸载补丁必须带 isResult/isRetained，测试宿主才会进入“删除结果”确认
    // 并在同一事务释放保留绑定；kind 决定右键文案为“删除结果”。
    const auto realUnload = gapNodeJson["patches"].toObject()
        .value("UnloadResult").toObject();
    Require(realUnload["graphRevision"].toString() == resultSet
        && realUnload["isResult"].toBool() && realUnload.contains("isRetained")
        && !realUnload["isRetained"].toBool() && realUnload["releaseRetained"].toBool()
        && gapNodeJson["kind"].toString() == QStringLiteral("result"),
        "real gap result unload patch is a deletable, non-retained result");

    // 保留/释放：真实绑定切换，场景节点的 isRetained 依据同一查询。
    const auto keepId = panel->SendAction("KeepResult", {{"graphRevision", resultSet}});
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(keepId)["isTerminal"].toBool();
    }, 10000), "KeepResult reaches a terminal state");
    Require(fixture.Context().records.GetRecord(keepId)["status"].toString() == "Succeeded",
        "KeepResult succeeds");
    Require(workflow.getResultRetained(GetRef(resultSet)), "result-set is retained after KeepResult");
    const auto releaseId = panel->SendAction("ReleaseResult", {{"graphRevision", resultSet}});
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(releaseId)["isTerminal"].toBool();
    }, 10000), "ReleaseResult reaches a terminal state");
    Require(fixture.Context().records.GetRecord(releaseId)["status"].toString() == "Succeeded",
        "ReleaseResult succeeds");
    Require(!workflow.getResultRetained(GetRef(resultSet)), "result-set is released after ReleaseResult");

    // 退出当前结果显示后卸载整组：作用域退役应删除全部孔隙修订且不留辅助节点。
    const auto exitId = panel->SendAction("Exit", {});
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(exitId)["isTerminal"].toBool()
            && !fixture.Gap()->GetState().isViewActive
            && !GapInternal::GetHostDiagnostics(*fixture.Gap()).isExitPending;
    }, 20000), "Gap Exit completes");
    const auto unloadId = panel->SendAction("UnloadResult", {{"graphRevision", resultSet}});
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(unloadId)["isTerminal"].toBool();
    }, 15000), "UnloadResult reaches a terminal state");
    Require(fixture.Context().records.GetRecord(unloadId)["status"].toString() == "Succeeded",
        "UnloadResult succeeds and retires the whole group");
    const auto catalog = fixture.Session()->GetDataCatalog();
    Require(catalog.has_value(), "catalog remains readable after unload");
    bool groupSurvives = false;
    for (const auto& data : catalog->data)
        if (data.provenance && data.provenance->producerId == "GapAnalysis") groupSurvives = true;
    Require(!groupSurvives, "all GapAnalysis revisions are retired as one group");

    // —— 长期保留结果的一次性删除：模拟 TestWindow “删除结果”的 releaseRetained 语义。
    // 不带 releaseRetained 时保留绑定必须阻断退役；带上则退役与解绑同一事务原子完成。
    panel->SetParameterPatch("Start", {{"isoMode","DataRangeRatio"},{"dataRangeRatio",0.1},
        {"absoluteIsoValue",QJsonValue()},{"backgroundMean",0.0},{"materialMean",200.0}});
    const auto restartId = panel->SendAction("Start", panel->GetActionParameters("Start"));
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(restartId)["isTerminal"].toBool();
    }, 30000), "second Gap Start reaches a terminal state");
    const auto restartRecord = fixture.Context().records.GetRecord(restartId);
    Require(restartRecord["status"].toString() == "Succeeded",
        "second Gap Start succeeds after the first group was retired");
    const auto retainedSet = restartRecord["result"].toObject()["resultSet"].toString();
    Require(!retainedSet.isEmpty(), "second Gap result-set is published");
    const auto keepRetainedId = panel->SendAction("KeepResult", {{"graphRevision", retainedSet}});
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(keepRetainedId)["isTerminal"].toBool();
    }, 10000), "KeepResult on the second result reaches a terminal state");
    Require(fixture.Context().records.GetRecord(keepRetainedId)["status"].toString() == "Succeeded"
        && workflow.getResultRetained(GetRef(retainedSet)), "second result-set is retained");
    // 场景图按最新保留态下发 isRetained，卸载补丁随图刷新拿到 true。
    const auto retainedGraph = workflow.GetPublishedGraph(*fixture.Session());
    bool retainedNodeFound = false;
    for (const auto& value : retainedGraph["nodes"].toArray()) {
        const auto node = value.toObject();
        if (node["ref"].toString() != retainedSet) continue;
        retainedNodeFound = node["isRetained"].toBool();
    }
    Require(retainedNodeFound, "published graph reflects the retained binding");
    const auto exitRetainedId = panel->SendAction("Exit", {});
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(exitRetainedId)["isTerminal"].toBool()
            && !fixture.Gap()->GetState().isViewActive
            && !GapInternal::GetHostDiagnostics(*fixture.Gap()).isExitPending;
    }, 20000), "second Gap Exit completes");
    const auto blockedUnloadId = panel->SendAction("UnloadResult",
        {{"graphRevision", retainedSet}, {"releaseRetained", false}});
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(blockedUnloadId)["isTerminal"].toBool();
    }, 15000), "retained unload without release reaches a terminal state");
    const auto blockedRecord = fixture.Context().records.GetRecord(blockedUnloadId);
    bool retentionBlocker = false;
    for (const auto& value : blockedRecord["result"].toObject()["blockers"].toArray())
        if (value.toString().startsWith(QStringLiteral("manual.retained."))) retentionBlocker = true;
    Require(blockedRecord["status"].toString() != "Succeeded" && retentionBlocker,
        "retained result unload is blocked by its retention binding");
    Require(workflow.getResultRetained(GetRef(retainedSet)),
        "blocked unload keeps the retention binding and the result");
    const auto atomicUnloadId = panel->SendAction("UnloadResult",
        {{"graphRevision", retainedSet}, {"releaseRetained", true}});
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(atomicUnloadId)["isTerminal"].toBool();
    }, 15000), "retained unload with release reaches a terminal state");
    Require(fixture.Context().records.GetRecord(atomicUnloadId)["status"].toString() == "Succeeded",
        "releaseRetained unload retires the result and its binding atomically");
    Require(!workflow.getResultRetained(GetRef(retainedSet)),
        "atomic unload clears the retention binding in the same transaction");
    const auto retainedCatalog = fixture.Session()->GetDataCatalog();
    Require(retainedCatalog.has_value(), "catalog remains readable after retained unload");
    for (const auto& data : retainedCatalog->data)
        Require(!(data.provenance && data.provenance->producerId == "GapAnalysis"),
            "retained unload retires every GapAnalysis revision");

    // —— “清除孔隙结果”端到端：结束显示 → 卸载整组 → Host 自清业务状态与树节点。
    panel->SetParameterPatch("Start", {{"isoMode","DataRangeRatio"},{"dataRangeRatio",0.1},
        {"absoluteIsoValue",QJsonValue()},{"backgroundMean",0.0},{"materialMean",200.0}});
    const auto clearStartId = panel->SendAction("Start", panel->GetActionParameters("Start"));
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(clearStartId)["isTerminal"].toBool();
    }, 30000), "third Gap Start for clear reaches a terminal state");
    const auto clearStartRecord = fixture.Context().records.GetRecord(clearStartId);
    Require(clearStartRecord["status"].toString() == "Succeeded",
        "third Gap Start succeeds before clear");
    const auto clearSet = clearStartRecord["result"].toObject()["resultSet"].toString();
    Require(!clearSet.isEmpty(), "third Gap result-set is published");
    const auto clearId = panel->SendAction("Clear", {{"result", clearSet}, {"confirm", false}});
    Require(fixture.WaitUntil([&] {
        return fixture.Context().records.GetRecord(clearId)["isTerminal"].toBool();
    }, 30000), "Gap Clear reaches a terminal state");
    Require(fixture.Context().records.GetRecord(clearId)["status"].toString() == "Succeeded",
        "Gap Clear succeeds and resets the display session");
    Require(!GetDataRevisionRefValid(fixture.Gap()->GetState().resultSet),
        "Gap Clear resets the feature result state after the group is retired");
    const auto clearedCatalog = fixture.Session()->GetDataCatalog();
    Require(clearedCatalog.has_value(), "catalog remains readable after clear");
    for (const auto& data : clearedCatalog->data)
        Require(!(data.provenance && data.provenance->producerId == "GapAnalysis"),
            "clear retires every GapAnalysis revision");
    panel->Observe();
    for (const auto& value : FlattenModuleNodes(panel->GetObjectNodes(), "Gap"))
        Require(!value.toObject()["id"].toString().startsWith(QStringLiteral("gap-result:")),
            "cleared gap result leaves no object-tree node behind");
    std::cout << "PASS SceneTree.RealGapGroup" << '\n';
}

void CheckCancelledTerminalMapping(Fixture& fixture)
{
    // 用大一点的体让分析在 Exit 到达前仍在运行；取消终态必须映射成 Cancelled。
    constexpr int side = 128;
    std::vector<float> voxels(static_cast<std::size_t>(side) * side * side, 200.0f);
    const std::size_t hole = static_cast<std::size_t>(side) * side * (side / 2)
        + static_cast<std::size_t>(side) * (side / 2) + side / 2;
    voxels[hole - 1] = 0.0f;
    voxels[hole] = 0.0f;
    (void)fixture.Publish("gap-ui-cancel", std::move(voxels), side);

    QWidget host;
    host.setAttribute(Qt::WA_DontShowOnScreen, true);
    auto* panel = CreateGapTest(fixture.Context(), fixture.Gap(), &host);
    Require(panel, "Gap test module builds");
    panel->Observe();
    // ISO 必须低于材料灰度，否则 128^3 体没有对象体素，成功路径无从验证。
    const auto prepareStart = [&] {
        panel->SetParameterPatch("Start", {{"isoMode", "DataRangeRatio"},
            {"dataRangeRatio", 0.1}, {"absoluteIsoValue", QJsonValue()},
            {"backgroundMean", 0.0}, {"materialMean", 200.0}});
        return panel->GetActionParameters("Start");
    };
    const auto startRecord = panel->SendAction("Start", prepareStart());
    GapHostRequest exit;
    exit.action = GapHostAction::Exit;
    Require(fixture.Gap()->SendRequest(std::move(exit)).status == GapAdmissionStatus::Accepted,
        "Exit is admitted while Start is in flight");
    Require(fixture.WaitUntil([&] {
        const auto record = fixture.Context().records.GetRecord(startRecord);
        return record.value("isTerminal").toBool();
    }, 30000), "cancelled Start record reaches a terminal state");
    const auto cancelled = fixture.Context().records.GetRecord(startRecord);
    Require(cancelled.value("status").toString() == QLatin1String("Cancelled"),
        "a cancelled analysis is recorded as Cancelled, not Failed");
    std::cout << "GAPUI_CANCELLED status=" << cancelled.value("status").toString().toStdString()
        << " message=" << cancelled.value("result").toObject().value("message").toString().toStdString()
        << '\n';

    // 真正的非取消失败仍映射为 Failed；正常完成仍映射为成功，不被误标取消。
    Require(fixture.WaitUntil([&] {
        return !fixture.Gap()->GetState().isViewActive
            && fixture.Gap()->GetState().analysisState != GapAnalysisState::Running
            && !GapInternal::GetHostDiagnostics(*fixture.Gap()).isExitPending;
    }, 30000), "cancelled host state settles before the next Start");
    QJsonObject normal;
    QElapsedTimer retryClock;
    retryClock.start();
    for (;;) {
        const auto normalRecord = panel->SendAction("Start", prepareStart());
        Require(fixture.WaitUntil([&] {
            const auto record = fixture.Context().records.GetRecord(normalRecord);
            return record.value("isTerminal").toBool();
        }, 60000), "normal Start record reaches a terminal state");
        normal = fixture.Context().records.GetRecord(normalRecord);
        // 显示读取可能仍占用共享 worker；只重试 Busy/会话占用的明确拒绝。
        if (normal.value("status").toString() != QLatin1String("Rejected")
            || retryClock.elapsed() >= 30000)
            break;
        fixture.Pump(200);
    }
    const auto normalStatus = normal.value("status").toString();
    Require(normalStatus == QLatin1String("Succeeded")
        || normalStatus == QLatin1String("SucceededWithDisplayFailure"),
        "a non-cancelled Start is never recorded as Cancelled");
    std::cout << "PASS GapUi.CancelledTerminal status=" << normalStatus.toStdString() << '\n';
}

// Wave R4：弹框美化不变量——深色标题栏 helper、消息框类型/角色、样式覆盖与灰度一致。
void CheckWaveR4DialogCompatibility()
{
    // 空指针与非顶级窗口必须安全忽略；Windows 下真实顶级 QDialog 可执行不崩溃。
    ApplyDarkTitleBar(nullptr);
    QWidget plain;
    ApplyDarkTitleBar(&plain);
    QDialog dialog;
    dialog.setWindowTitle(QStringLiteral("wave-r4-titlebar"));
    ApplyDarkTitleBar(&dialog);
    Require(dialog.windowTitle() == QStringLiteral("wave-r4-titlebar"),
        "dark titlebar helper keeps the window title");
    // 未显示的 dialog 不得被 helper 强造原生句柄（避免拉升非原生兄弟控件）。
    Require(dialog.internalWinId() == 0,
        "dark titlebar helper does not force a native handle");
    // 第二次调用幂等，且不改变对象类型。
    ApplyDarkTitleBar(&dialog);
    Require(qobject_cast<QDialog*>(&dialog) != nullptr, "dark titlebar helper keeps the dialog type");
    Require(dialog.internalWinId() == 0,
        "repeated dark titlebar calls still do not force a native handle");
    // 真实显示路径：Show/WinIdChange 过滤器下拿到非零顶层句柄且安全套用。
    InstallWorkbenchWindowTheme();
    dialog.resize(320, 160);
    dialog.show();
    QCoreApplication::processEvents();
    Require(dialog.internalWinId() != 0, "shown dialog receives a native top-level handle");
    ApplyDarkTitleBar(&dialog);
    dialog.hide();

    // QMessageBox 保持真实类型与标准按钮角色；套用工作台样式后几何不退化。
    QMessageBox box(QMessageBox::Warning, QStringLiteral("标题"), QStringLiteral("内容"),
        QMessageBox::Yes | QMessageBox::No);
    Require(qobject_cast<QMessageBox*>(&box) != nullptr, "message box keeps its concrete type");
    auto* yes = box.button(QMessageBox::Yes);
    auto* no = box.button(QMessageBox::No);
    Require(yes && no && qobject_cast<QPushButton*>(yes) && qobject_cast<QPushButton*>(no),
        "message box keeps standard push-button roles");
    Require(box.standardButton(yes) == QMessageBox::Yes
            && box.standardButton(no) == QMessageBox::No,
        "message box keeps standard button identity");
    box.setStyleSheet(GetWorkbenchStyle());
    const auto boxHint = box.sizeHint();
    Require(boxHint.width() > 0 && boxHint.height() > 0,
        "styled message box keeps a non-zero size hint");
    Require(box.windowTitle() == QStringLiteral("标题"), "styled message box keeps its window title");
    // 消息框真实显示后同样拿到非零顶层句柄，过滤器安全生效。
    box.show();
    QCoreApplication::processEvents();
    Require(box.internalWinId() != 0, "shown message box receives a native top-level handle");
    ApplyDarkTitleBar(&box);
    box.hide();

    // 全局样式集中覆盖消息框/按钮盒/进度条/报告表格；不再依赖各弹窗分散硬编码。
    const auto globalStyle = GetWorkbenchStyle();
    Require(globalStyle.contains(QStringLiteral("QMessageBox")),
        "workbench style covers message boxes");
    Require(globalStyle.contains(QStringLiteral("QDialogButtonBox QPushButton")),
        "workbench style covers dialog button boxes");
    Require(globalStyle.contains(QStringLiteral("QProgressBar::chunk")),
        "workbench style covers progress bars");
    Require(globalStyle.contains(QStringLiteral("QTableWidget#reportWorkspaceTable")),
        "workbench style covers the report workspace table");
    // Wave R4.1：表角按钮与摘要滚动卡片样式必须存在，且颜色仍只经 token/audit 派生。
    Require(globalStyle.contains(QStringLiteral("QTableCornerButton::section")),
        "workbench style paints the table corner button");
    Require(globalStyle.contains(QStringLiteral("QScrollArea#reportWorkspaceSummaryScroll")),
        "workbench style bounds the report summary card");

    // 弹框专用样式覆盖进度/加载浮窗，且灰度审计下只输出灰阶颜色。
    const auto dialogStyle = GetWorkbenchDialogStyle();
    for (const auto& selector : {QStringLiteral("QDialog#algoBusyDialog"),
             QStringLiteral("QDialog#loadStageDialog"),
             QStringLiteral("QLabel#algoBusyLabel"),
             QStringLiteral("QLabel#loadStageLabel"),
             QStringLiteral("QPushButton#algoBusyCancel")}) {
        Require(dialogStyle.contains(selector),
            "dialog style covers the Wave R4 busy/load selectors");
    }
    const auto previousAudit = qApp->property("uiAuditGrayscale");
    qApp->setProperty("uiAuditGrayscale", true);
    const auto auditStyle = GetWorkbenchDialogStyle();
    qApp->setProperty("uiAuditGrayscale", previousAudit);
    const QRegularExpression colorValue(QStringLiteral("#([0-9a-fA-F]{6})"));
    auto matches = colorValue.globalMatch(auditStyle);
    int colorCount = 0;
    while (matches.hasNext()) {
        const auto hex = matches.next().captured(1);
        ++colorCount;
        Require(hex.mid(0, 2) == hex.mid(2, 2) && hex.mid(2, 2) == hex.mid(4, 2),
            "audit grayscale dialog style emits gray colors only");
    }
    Require(colorCount > 0, "dialog style derives colors from theme tokens");
    // Wave R4.1：全局样式（含表角按钮与摘要卡片）在 audit 灰度下同样只输出灰阶。
    qApp->setProperty("uiAuditGrayscale", true);
    const auto auditGlobalStyle = GetWorkbenchStyle();
    qApp->setProperty("uiAuditGrayscale", previousAudit);
    auto globalMatches = colorValue.globalMatch(auditGlobalStyle);
    int globalColorCount = 0;
    while (globalMatches.hasNext()) {
        const auto hex = globalMatches.next().captured(1);
        ++globalColorCount;
        Require(hex.mid(0, 2) == hex.mid(2, 2) && hex.mid(2, 2) == hex.mid(4, 2),
            "audit grayscale workbench style emits gray colors only");
    }
    Require(globalColorCount > 0, "workbench style derives colors from theme tokens");
    std::cout << "PASS WaveR4.DialogCompatibility styles=" << colorCount
              << " globalColors=" << globalColorCount << '\n';
}

// ---- Batch 16 Track B：宿主工作流/UI 回归 -------------------------------
// 注入极简 vtkRenderWindow（Render 为空），避免 vtkWin32OpenGLRenderWindow 在
// QT_QPA_PLATFORM=offscreen 下创建 WGL 上下文；本段可独立用
// `QtHostGapUiTests.exe --batch16-host-ui` 离屏实跑，不进入后段 WGL 显示用例。
class Batch16HostRenderWindow final : public vtkRenderWindow {
public:
    static Batch16HostRenderWindow* New() { return new Batch16HostRenderWindow; }
    vtkTypeMacro(Batch16HostRenderWindow, vtkRenderWindow);
    // Host 用 Start/End 事件判定一次绘制完成；不建 GL 上下文，只发事件。
    void Render() override
    {
        this->InvokeEvent(vtkCommand::StartEvent);
        this->InvokeEvent(vtkCommand::EndEvent);
    }
};

// 无原生窗口的交互器：HostDriven 只借用它的速率/状态字段，不创建 Win32 句柄。
class Batch16HostInteractor final : public vtkRenderWindowInteractor {
public:
    static Batch16HostInteractor* New() { return new Batch16HostInteractor; }
    vtkTypeMacro(Batch16HostInteractor, vtkRenderWindowInteractor);
    void Initialize() override
    {
        this->Initialized = 1;
        this->Enabled = 1;
    }
};

struct Batch16PageContext final {
    TestSession runtime;
    TestWorkflow workflow;
    TestRecordWriter records;
    TestContext Context() { return TestContext{runtime, workflow, records}; }
};

struct Batch16HostUiSession final {
    std::shared_ptr<VtkAppHostSession> session;
    TestSession runtime;
    TestWorkflow workflow;
    TestRecordWriter records;
    std::string viewId = "batch16-primary";

    Batch16HostUiSession()
    {
        HostSessionConfig config;
        HostRenderViewConfig view;
        view.id = viewId;
        view.role = HostRenderViewRole::Primary3D;
        view.window.title = viewId;
        view.window.width = 32;
        view.window.height = 32;
        view.window.posX = -4000;
        view.window.posY = -4000;
        view.window.viewInit.viewMode = HostRenderMode::CompositeIsoSurface;
        view.window.viewInit.hasIso = true;
        view.window.viewInit.isoThreshold = 0.5;
        view.inputMode = HostInputMode::HostInjected;
        auto renderWindow = vtkSmartPointer<Batch16HostRenderWindow>::New();
        auto interactor = vtkSmartPointer<Batch16HostInteractor>::New();
        renderWindow->SetInteractor(interactor);
        interactor->SetRenderWindow(renderWindow);
        view.renderWindow = renderWindow;
        config.renderViews.push_back(std::move(view));
        // HostDriven：只由测试循环泵送 SendUpdates，不安装 VTK 计时器/原生窗口。
        config.driveMode = HostDriveMode::HostDriven;
        config.sendOwnerTask = [](std::function<void()> task) {
            if (!task || !QCoreApplication::instance()) return false;
            QTimer::singleShot(0, QCoreApplication::instance(),
                [task = std::move(task)]() mutable { task(); });
            return true;
        };
        session = std::make_shared<VtkAppHostSession>(std::move(config));
        Require(session->BuildSession(), "batch16 host session builds without WGL");
        Require(runtime.AdoptSession(session), "batch16 session is adopted");
    }
    ~Batch16HostUiSession()
    {
        if (!session) return;
        (void)session->Stop();
        for (int attempt = 0; attempt < 500 && !session->GetIsStopped(); ++attempt) Pump(10);
    }
    Batch16HostUiSession(const Batch16HostUiSession&) = delete;
    Batch16HostUiSession& operator=(const Batch16HostUiSession&) = delete;

    TestContext Context() { return TestContext{runtime, workflow, records}; }

    void Pump(const int milliseconds)
    {
        QElapsedTimer clock;
        clock.start();
        do {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            if (session) {
                // HostDriven：更新与绘制都由测试循环显式驱动；绘制窗口 Render 为空。
                (void)session->SendUpdates();
                (void)session->SendRender({viewId});
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (clock.elapsed() < milliseconds);
    }
    template <class Predicate>
    bool WaitUntil(Predicate predicate, const int timeoutMs)
    {
        QElapsedTimer clock;
        clock.start();
        do {
            if (predicate()) return true;
            Pump(10);
        } while (clock.elapsed() < timeoutMs);
        return predicate();
    }
    DataRevisionRef Publish(const std::string& datasetId, const std::vector<float>& voxels, const int side)
    {
        Require(voxels.size() == static_cast<std::size_t>(side) * side * side,
            "batch16 voxel count matches geometry");
        HostReloadRequest reload;
        reload.voxels = voxels;
        reload.geometry.dimensions = {side, side, side};
        reload.geometry.spacing = {1.0, 1.0, 1.0};
        reload.geometry.origin = {0.0, 0.0, 0.0};
        reload.metadata.identity.datasetId = datasetId;
        reload.metadata.source.kind = ImageSourceKind::Memory;
        reload.metadata.source.uri = "memory://" + datasetId;
        bool isDone = false;
        bool isSucceeded = false;
        const auto admission = session->SendRequest(std::move(reload), [&](HostResult result) {
            isDone = true;
            isSucceeded = result.isSucceeded && result.errorCode == HostErrorCode::None;
        });
        Require(admission.status == HostAdmissionStatus::Accepted, "batch16 reload is admitted");
        Require(WaitUntil([&] { return isDone; }, 60000), "batch16 reload completes");
        Require(isSucceeded, "batch16 reload succeeds");
        const auto descriptor = session->GetImageDescriptor();
        Require(descriptor.has_value(), "batch16 image descriptor is readable");
        return descriptor->dataRevision;
    }
};

// Item 1：s7c Part.Erase 的 pointList 必须以 [[x, y, z]] 双层数组提交。
bool PointIs(const QJsonArray& point, const double x, const double y, const double z)
{
    return point.size() == 3 && point.at(0).isDouble() && point.at(0).toDouble() == x
        && point.at(1).isDouble() && point.at(1).toDouble() == y
        && point.at(2).isDouble() && point.at(2).toDouble() == z;
}

void CheckBatch16PartErasePointList()
{
    Batch16PageContext ui;
    QWidget window;
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    window.resize(420, 420);
    auto* panel = new ModulePanel(ui.Context(), "Part", &window);
    panel->AttachAction("Erase",
        GetJson(R"({"target":null,"radiusMM":1.0,"sourcePointsMM":null,"editRoi":"",
            "protectionRoi":"","protectedParts":[]})"),
        [panel](std::uint64_t id, const QJsonObject&) { panel->SetComplete(id, "Succeeded", {}); },
        TestPolicy::Compute, true);
    auto* page = BuildPrototypePage("part", panel, &window);
    Require(page, "part page builds for pointList regression");
    window.show();
    page->show();
    QCoreApplication::processEvents();
    auto* tabsEdit = page->findChild<QAbstractButton*>(QStringLiteral("part-tabs-edit"));
    auto* toolsErase = page->findChild<QAbstractButton*>(QStringLiteral("part-tools-erase"));
    Require(tabsEdit && toolsErase, "part edit tab and erase tool exist");
    tabsEdit->click();
    toolsErase->click();
    QCoreApplication::processEvents();
    for (int axis = 0; axis < 3; ++axis) {
        auto* edit = page->findChild<QLineEdit*>(QStringLiteral("part-brush-point-%1").arg(axis));
        Require(edit, "part brush point axis input exists");
        edit->setText(QString::number(10.5 + axis, 'g', 12));
    }
    bool isValid = false;
    const auto params = page->CollectForTest("Erase", &isValid);
    Require(isValid, "Part.Erase parameter collection is locally valid");
    const auto points = params.value("sourcePointsMM").toArray();
    Require(points.size() == 1, "Part.Erase submits exactly one outer point entry");
    const auto point = points.at(0).toArray();
    Require(point.size() == 3 && PointIs(point, 10.5, 11.5, 12.5),
        "Part.Erase sourcePointsMM keeps the [[x, y, z]] nested shape");
    std::cout << "PASS Batch16.PartErasePointList" << std::endl;
}

// 前端 Split 种子契约：子序号必须按 uint64 十进制字符串提交；0/越界本地拦截。
void CheckBatch16PartSplitSeedIds()
{
    Batch16PageContext ui;
    QWidget window;
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    window.resize(420, 420);
    auto* panel = new ModulePanel(ui.Context(), "Part", &window);
    panel->AttachAction("Split",
        GetJson(R"({"target":"selected","expectedLabelMap":"current",
            "expectedCatalogRevision":"current","editRoi":"","protectionRoi":"","protectedParts":[],
            "seeds":[{"imageIndex":[0,0,0],"target":"1"},{"imageIndex":[1,1,1],"target":"2"}],
            "barriers":[]})"),
        [panel](std::uint64_t id, const QJsonObject&) { panel->SetComplete(id, "Succeeded", {}); },
        TestPolicy::Compute, true);
    auto* page = BuildPrototypePage("part", panel, &window);
    Require(page, "part page builds for split seed regression");
    window.show();
    page->show();
    QCoreApplication::processEvents();
    auto* tabsEdit = page->findChild<QAbstractButton*>(QStringLiteral("part-tabs-edit"));
    auto* toolsSplit = page->findChild<QAbstractButton*>(QStringLiteral("part-tools-split"));
    Require(tabsEdit && toolsSplit, "part edit tab and split tool exist");
    tabsEdit->click();
    toolsSplit->click();
    QCoreApplication::processEvents();
    Require(page->SetFieldText(QStringLiteral("part-split-seeds"),
        QStringLiteral("10,20,30,1;40,50,60,2")), "split seed rows accept two entries");
    bool isValid = false;
    auto params = page->CollectForTest(QStringLiteral("Split"), &isValid);
    Require(isValid, "Part.Split parameter collection is locally valid");
    const auto seeds = params.value(QStringLiteral("seeds")).toArray();
    Require(seeds.size() == 2, "Part.Split submits both seed rows");
    for (int index = 0; index < seeds.size(); ++index) {
        const auto seed = seeds.at(index).toObject();
        Require(seed.value(QStringLiteral("target")).isString(),
            "Part.Split seed target is a decimal string, not a JSON double");
        Require(seed.value(QStringLiteral("target")).toString() == QString::number(index + 1),
            "Part.Split seed target keeps the 1..N sub-index");
        Require(seed.value(QStringLiteral("imageIndex")).toArray().size() == 3,
            "Part.Split seed keeps its image index");
    }
    // 0 与超过 uint32 上界都不是合法子序号，必须在本地拦下，不能进入动作记录。
    for (const auto& invalid : {QStringLiteral("10,20,30,0"),
             QStringLiteral("10,20,30,4294967296")}) {
        Require(page->SetFieldText(QStringLiteral("part-split-seeds"), invalid),
            "split seed rows accept invalid text for the gate probe");
        (void)page->CollectForTest(QStringLiteral("Split"), &isValid);
        Require(!isValid, "invalid split sub-index is rejected locally");
    }
    std::cout << "PASS Batch16.PartSplitSeedIds" << std::endl;
}

// Item 2a：Gap.Evaluate 必须带出阈值口径与背景/材料均值。
void CheckBatch16GapEvaluateThresholds()
{
    Batch16PageContext ui;
    QWidget window;
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    window.resize(420, 420);
    auto* panel = new ModulePanel(ui.Context(), "Gap", &window);
    const auto defaults = GetJson(R"({"isoMode":"DataRangeRatio","dataRangeRatio":0.5,
        "absoluteIsoValue":null,"backgroundMean":null,"materialMean":null,"filter":false,
        "minVolumeMM3":0,"parentResult":"","evaluationRoi":"","detectionRoi":"",
        "roiPolicy":"WholeIfIntersects"})");
    for (const auto& action : {QStringLiteral("Start"), QStringLiteral("Evaluate")})
        panel->AttachAction(action, defaults,
            [panel](std::uint64_t id, const QJsonObject&) { panel->SetComplete(id, "Succeeded", {}); },
            TestPolicy::Compute, true);
    auto* page = BuildPrototypePage("gap", panel, &window);
    Require(page, "gap page builds for Evaluate regression");
    window.show();
    page->show();
    QCoreApplication::processEvents();
    Require(page->SetFieldText(QStringLiteral("gap-ratio"), QStringLiteral("0.5")),
        "gap ratio input is settable");
    Require(page->SetFieldText(QStringLiteral("gap-background"), QStringLiteral("10")),
        "gap background input is settable");
    Require(page->SetFieldText(QStringLiteral("gap-material"), QStringLiteral("200")),
        "gap material input is settable");
    bool isValid = false;
    auto params = page->CollectForTest(QStringLiteral("Evaluate"), &isValid);
    Require(isValid, "Gap.Evaluate parameter collection is locally valid");
    Require(params.value(QStringLiteral("dataRangeRatio")).toDouble() == 0.5,
        "Gap.Evaluate carries dataRangeRatio");
    Require(params.value(QStringLiteral("backgroundMean")).toDouble() == 10.0,
        "Gap.Evaluate carries backgroundMean");
    Require(params.value(QStringLiteral("materialMean")).toDouble() == 200.0,
        "Gap.Evaluate carries materialMean");
    Require(!params.contains(QStringLiteral("absoluteIsoValue")),
        "Gap.Evaluate submits one threshold representation");
    // 切到绝对值口径：同一收集链带出完整绝对值而不是回退默认。
    panel->SetParameterPatch(QStringLiteral("Start"),
        {{QStringLiteral("isoMode"), QStringLiteral("AbsoluteValue")},
            {QStringLiteral("absoluteIsoValue"), 123.5}});
    page->ReloadFromPanel(true);
    params = page->CollectForTest(QStringLiteral("Evaluate"), &isValid);
    Require(isValid, "Gap.Evaluate absolute collection is locally valid");
    Require(params.value(QStringLiteral("absoluteIsoValue")).toDouble() == 123.5,
        "Gap.Evaluate carries the full absolute ISO value");
    Require(!params.contains(QStringLiteral("dataRangeRatio")),
        "absolute ISO mode drops the ratio representation");
    Require(params.value(QStringLiteral("backgroundMean")).toDouble() == 10.0
            && params.value(QStringLiteral("materialMean")).toDouble() == 200.0,
        "Gap.Evaluate keeps background/material means in absolute mode");
    // 真实缺陷 #3：切到“统计”页签后 detect 阈值控件不可见，Collect(visibleOnly)
    // 会漏掉它们；Evaluate 必须继承 Start 当前生效的整套阈值，而不是默认 0.5/null。
    auto* resultsTab = page->findChild<QAbstractButton*>(QStringLiteral("gap-tabs-results"));
    Require(resultsTab, "gap results tab exists for Evaluate inheritance");
    resultsTab->click();
    QCoreApplication::processEvents();
    panel->SetParameterPatch(QStringLiteral("Start"),
        {{QStringLiteral("isoMode"), QStringLiteral("DataRangeRatio")},
            {QStringLiteral("dataRangeRatio"), 0.42},
            {QStringLiteral("backgroundMean"), 11.0},
            {QStringLiteral("materialMean"), 222.0}});
    params = page->CollectForTest(QStringLiteral("Evaluate"), &isValid);
    Require(isValid, "Gap.Evaluate on the results tab is locally valid");
    Require(params.value(QStringLiteral("isoMode")).toString() == QLatin1String("DataRangeRatio")
            && std::abs(params.value(QStringLiteral("dataRangeRatio")).toDouble() - 0.42) < 1e-12,
        "Gap.Evaluate inherits the Start ratio threshold while its controls are hidden");
    Require(params.value(QStringLiteral("backgroundMean")).toDouble() == 11.0
            && params.value(QStringLiteral("materialMean")).toDouble() == 222.0,
        "Gap.Evaluate inherits Start background/material means on the results tab");
    Require(!params.contains(QStringLiteral("absoluteIsoValue")),
        "ratio inheritance keeps one threshold representation");
    panel->SetParameterPatch(QStringLiteral("Start"),
        {{QStringLiteral("isoMode"), QStringLiteral("AbsoluteValue")},
            {QStringLiteral("absoluteIsoValue"), 321.5},
            {QStringLiteral("backgroundMean"), 33.0},
            {QStringLiteral("materialMean"), 444.0}});
    params = page->CollectForTest(QStringLiteral("Evaluate"), &isValid);
    Require(isValid, "Gap.Evaluate absolute inheritance is locally valid");
    Require(params.value(QStringLiteral("isoMode")).toString() == QLatin1String("AbsoluteValue")
            && params.value(QStringLiteral("absoluteIsoValue")).toDouble() == 321.5
            && !params.contains(QStringLiteral("dataRangeRatio")),
        "Gap.Evaluate inherits the Start absolute threshold on the results tab");
    Require(params.value(QStringLiteral("backgroundMean")).toDouble() == 33.0
            && params.value(QStringLiteral("materialMean")).toDouble() == 444.0,
        "absolute inheritance keeps the Start means");
    std::cout << "PASS Batch16.GapEvaluateThresholds" << std::endl;
}

#if defined(MANUAL_PART)
std::vector<float> Batch16PartVolume(const int side)
{
    std::vector<float> values(static_cast<std::size_t>(side) * side * side, 0.0f);
    for (int z = 1; z <= 2; ++z)
        for (int y = 1; y <= 2; ++y)
            for (int x = 1; x <= 2; ++x)
                values[static_cast<std::size_t>(x + side * (y + side * z))] = 1.0f;
    for (int z = 5; z <= 6; ++z)
        for (int y = 5; y <= 6; ++y)
            for (int x = 5; x <= 6; ++x)
                values[static_cast<std::size_t>(x + side * (y + side * z))] = 1.0f;
    return values;
}

// Item 3：getPartLabels 必须拦截跨源旧标签，同时不误杀同源快照。
void CheckBatch16PartLabelsCrossSource()
{
    Batch16HostUiSession rig;
    PartSegmentationConfig config;
    config.defaultStart.targetViews.viewIds = {rig.viewId};
    config.defaultStart.threshold = 0.5;
    config.defaultStart.minPartVoxels = 1;
    auto part = std::make_shared<PartSegmentationHostFeature>(config);
    Require(rig.runtime.AttachFeature(part), "batch16 part feature attaches");
    (void)rig.Publish("batch16-part-a", Batch16PartVolume(8), 8);
    const auto result = std::make_shared<std::optional<PartSegmentationResult>>();
    PartSegmentationRequest request;
    request.action = PartSegmentationAction::Start;
    const auto admission = part->SendRequest(std::move(request),
        [result](PartSegmentationResult value) { *result = std::move(value); });
    Require(admission.status == PartAdmissionStatus::Accepted, "batch16 part Start is admitted");
    Require(rig.WaitUntil([&] { return result->has_value(); }, 60000),
        "batch16 part Start completes");
    Require(result->has_value()
            && (result->value().status == PartResultStatus::Succeeded
                || result->value().status == PartResultStatus::SucceededWithDisplayFailure),
        "batch16 part Start succeeds");
    const auto snapshot = part->GetPartSetSnapshot();
    const auto labelMap = part->GetState().labelMap;
    const auto imageA = rig.session->GetImageDescriptor();
    Require(snapshot && !snapshot->isStale && GetDataRevisionRefValid(labelMap) && imageA,
        "batch16 part publishes a fresh same-source label map");
    const std::weak_ptr<VtkAppHostSession> weakSession = rig.session;
    Require(GetCurrentPartLabels(part, weakSession) == labelMap,
        "getPartLabels returns the same-source label map");
    // 换到体数据 B：快照来源 A 与当前输入 B 不同，旧标签不得下发。
    (void)rig.Publish("batch16-part-b", Batch16PartVolume(8), 8);
    const auto imageB = rig.session->GetImageDescriptor();
    Require(imageB && imageB->dataRevision != imageA->dataRevision,
        "batch16 source B becomes current");
    Require(GetCurrentPartLabels(part, weakSession) == DataRevisionRef{},
        "getPartLabels blocks the label map after a source switch");
    Require(ResolvePartLabels(snapshot, labelMap, imageB,
                rig.session->GetLabelMapDescriptors(), rig.session->GetDataCatalog())
            == DataRevisionRef{},
        "the saved label map is rejected against source B");
    // 切回 A 同一快照按同源放行；真实特征在换源后保持 Stale，需重新分割，
    // 此断言只验证判定本身不会把同源历史标签误判为跨源。
    Require(ResolvePartLabels(snapshot, labelMap, imageA,
                rig.session->GetLabelMapDescriptors(), rig.session->GetDataCatalog())
            == labelMap,
        "the same label map is accepted again for its own source");
    auto stale = std::make_shared<PartSetSnapshot>(*snapshot);
    stale->isStale = true;
    Require(ResolvePartLabels(stale, labelMap, imageA, {}, std::nullopt) == DataRevisionRef{},
        "stale part snapshots never provide labels");
    std::cout << "PASS Batch16.PartLabelsCrossSource" << std::endl;
}
#endif

// 缺陷 #4：程序化改 wall-mesh 必须自动跟随所选表面的阈值并写回 Start 草稿/红线，
// 不依赖测试手工补调 ApplyWallDefaultThreshold，也不能被 DraftChanged/Reload 回洗。
void CheckBatch16WallMeshAutoThreshold()
{
    Batch16HostUiSession rig;
    std::vector<float> voxels(512, 100.0f);
    std::fill(voxels.begin() + 256, voxels.end(), 900.0f);
    (void)rig.Publish("batch16-wall-auto", voxels, 8);
    const auto image = rig.session->GetImageDescriptor();
    Require(image.has_value(), "batch16 wall auto input descriptor is readable");
    const auto dataRevision = image->dataRevision;
    const double midpoint = GetScalarMidpoint(*image);
    const auto activeMesh = GetRef(QStringLiteral("22222222222222222222222222222222:1"));
    const auto historicalMesh = GetRef(QStringLiteral("33333333333333333333333333333333:1"));
    const auto externalMesh = GetRef(QStringLiteral("44444444444444444444444444444444:1"));
    rig.workflow.getMeasurementSurface = [&](std::optional<DataRevisionRef> mesh,
        std::optional<DataRevisionRef> source) -> std::optional<MeasurementSurface> {
        if (source && *source != dataRevision) return std::nullopt;
        if (!mesh || *mesh == activeMesh)
            return MeasurementSurface{dataRevision, activeMesh, 20000.0};
        if (*mesh == historicalMesh)
            return MeasurementSurface{dataRevision, historicalMesh, 14647.0};
        return std::nullopt;
    };
    rig.workflow.readGraySamples = [](DataRevisionRef, DataRevisionRef, std::size_t offset,
        GrayPointFilter) {
        StatisticsSamples samples;
        samples.total = 2;
        if (offset == 0) samples.values = {100.0, 900.0};
        return samples;
    };
    QWidget window;
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    window.resize(520, 520);
    auto* panel = new ModulePanel(rig.Context(), "Wall", &window);
    panel->AttachAction("Start", GetJson(R"({"source":"current","labels":"parts",
        "mesh":"surface","materialLabels":[],"unit":"Millimeter","maxDistance":null,
        "sampleSpacing":null,"materialThreshold":null,"coneAngleDegrees":30,
        "directionCount":9,"boundaryPolicy":"SourceExtentLocal","maxBoundaryError":null,
        "evaluationRoi":""})"),
        [panel](std::uint64_t id, const QJsonObject&) { panel->SetComplete(id, "Succeeded", {}); },
        TestPolicy::Compute, true);
    auto* page = BuildPrototypePage("wall", panel, &window);
    Require(page, "wall page builds for mesh auto threshold regression");
    window.show();
    page->show();
    panel->show();
    panel->GetGrayStatisticsWidget()->show();
    QCoreApplication::processEvents();
    if (auto* thresholdEdit = page->findChild<QLineEdit*>(QStringLiteral("wall-threshold")))
        thresholdEdit->clearFocus();
    // 与真实工作台一致：面板草稿变化会以 preserveDraft 回填页面。
    panel->onDraftChanged = [page] { page->ReloadFromPanel(true); };

    const auto thresholdText = [page]() -> std::optional<double> {
        auto* edit = page->findChild<QLineEdit*>(QStringLiteral("wall-threshold"));
        if (!edit) return std::nullopt;
        bool ok = false;
        const double value = edit->text().trimmed().toDouble(&ok);
        return ok ? std::optional<double>(value) : std::nullopt;
    };
    const auto startThreshold = [panel]() -> std::optional<double> {
        const auto value = panel->GetActionParameters(QStringLiteral("Start"))
            .value(QStringLiteral("materialThreshold"));
        return value.isDouble() ? std::optional<double>(value.toDouble()) : std::nullopt;
    };
    const auto markerValue = [panel]() -> std::optional<double> {
        for (const auto& value : panel->GetGrayStatisticsWidget()
                 ->GetHistogram().value(QStringLiteral("markers")).toArray()) {
            const auto marker = value.toObject();
            if (marker.value(QStringLiteral("key")).toString() == QLatin1String("materialThreshold")
                && marker.value(QStringLiteral("value")).isDouble())
                return marker.value(QStringLiteral("value")).toDouble();
        }
        return std::nullopt;
    };
    const auto meshRef = [page]() -> QString {
        auto* edit = page->findChild<QLineEdit*>(QStringLiteral("wall-mesh"));
        return edit ? edit->property("refId").toString() : QString();
    };

    // 仅通过 SetFieldText 切到活动表面：阈值、Start 草稿与红线都自动到 20000。
    Require(page->SetFieldText(QStringLiteral("wall-mesh"), QStringLiteral("surface")),
        "wall mesh accepts the active surface without the test helper");
    panel->RefreshGrayStatistics();
    Require(thresholdText() && *thresholdText() == 20000.0,
        "SetFieldText(wall-mesh) follows the active surface threshold");
    Require(startThreshold() && *startThreshold() == 20000.0,
        "SetFieldText(wall-mesh) writes the active threshold into Start");
    Require(markerValue() && *markerValue() == 20000.0,
        "SetFieldText(wall-mesh) updates the histogram marker");
    Require(meshRef() == QLatin1String("surface"),
        "active surface selection is not reverted by DraftChanged reload");

    // 历史同源正式表面：自动切到 14647，且不被内部 Reload 回洗。
    Require(page->SetFieldText(QStringLiteral("wall-mesh"), GetRefText(historicalMesh)),
        "wall mesh accepts the historical surface without the test helper");
    Require(thresholdText() && *thresholdText() == 14647.0,
        "historical mesh auto-switches the threshold");
    Require(startThreshold() && *startThreshold() == 14647.0,
        "historical mesh auto-switches the Start draft");
    panel->RefreshGrayStatistics();
    Require(markerValue() && *markerValue() == 14647.0,
        "historical mesh auto-switches the histogram marker");
    Require(meshRef() == GetRefText(historicalMesh),
        "historical mesh selection survives DraftChanged reload");
    // SetParameterPatch 自身不通知 DraftChanged；显式触发一次工作台回填，证明
    // 旧 Start 草稿不会把刚选网格回洗（此前 onDraftChanged 直到拖线才真正执行）。
    panel->NotifyDraftChanged();
    QCoreApplication::processEvents();
    Require(meshRef() == GetRefText(historicalMesh),
        "historical mesh survives an explicit DraftChanged reload");
    Require(thresholdText() && *thresholdText() == 14647.0,
        "historical threshold survives an explicit DraftChanged reload");
    // 外部/非正式网格：回退输入灰度中值。
    Require(page->SetFieldText(QStringLiteral("wall-mesh"), GetRefText(externalMesh)),
        "wall mesh accepts the external mesh without the test helper");
    Require(thresholdText() && *thresholdText() == midpoint,
        "external mesh falls back to the scalar midpoint");
    Require(startThreshold() && *startThreshold() == midpoint,
        "external mesh writes the midpoint into Start");
    panel->NotifyDraftChanged();
    QCoreApplication::processEvents();
    Require(meshRef() == GetRefText(externalMesh),
        "external mesh survives an explicit DraftChanged reload");
    Require(thresholdText() && *thresholdText() == midpoint,
        "external threshold survives an explicit DraftChanged reload");
    // 切回历史表面：自动值仍继续跟随。
    Require(page->SetFieldText(QStringLiteral("wall-mesh"), GetRefText(historicalMesh)),
        "wall mesh switches back to the historical surface");
    Require(thresholdText() && *thresholdText() == 14647.0,
        "automatic threshold follows the mesh again before any manual edit");
    // 模拟一次 Start 提交 + Observe/Refresh：mesh 不回弹，阈值/草稿保持一致。
    bool valid = false;
    const auto startParams = page->CollectForTest(QStringLiteral("Start"), &valid);
    Require(valid, "wall Start collection is valid after mesh switching");
    Require(startParams.value(QStringLiteral("mesh")).toString() == GetRefText(historicalMesh),
        "wall Start collection carries the selected historical mesh");
    panel->SetParameters(QStringLiteral("Start"), startParams);
    panel->Observe();
    page->Refresh();
    QCoreApplication::processEvents();
    Require(meshRef() == GetRefText(historicalMesh),
        "wall mesh survives a Start submission/Observe/Refresh cycle");
    Require(thresholdText() && *thresholdText() == 14647.0,
        "wall threshold survives a Start submission/Observe/Refresh cycle");
    Require(startThreshold() && *startThreshold() == 14647.0,
        "wall Start draft keeps the surface threshold after submission");

    // 手改阈值后永久锁定，切换表面不得覆盖；提交时 Collect 仍按页面值进入 Start。
    Require(page->SetFieldText(QStringLiteral("wall-threshold"), QStringLiteral("12345")),
        "wall threshold accepts manual input");
    Require(page->SetFieldText(QStringLiteral("wall-mesh"), GetRefText(externalMesh)),
        "wall mesh can change after manual threshold input");
    Require(thresholdText() && *thresholdText() == 12345.0,
        "SetFieldText(wall-mesh) does not overwrite manual threshold input");
    bool manualValid = false;
    const auto manualParams = page->CollectForTest(QStringLiteral("Start"), &manualValid);
    Require(manualValid
            && manualParams.value(QStringLiteral("materialThreshold")).toDouble() == 12345.0,
        "manual threshold reaches the Start collection on submission");
    // 拖拽直方图红线同样锁定，后续切面不覆盖。
    const auto dragMarker = panel->GetGrayStatisticsWidget()->onMarker;
    Require(static_cast<bool>(dragMarker), "wall histogram exposes an editable threshold marker");
    dragMarker(QStringLiteral("materialThreshold"), 13000.0);
    Require(thresholdText() && *thresholdText() == 13000.0,
        "dragging the marker writes the page threshold field");
    panel->NotifyDraftChanged();
    QCoreApplication::processEvents();
    Require(meshRef() == GetRefText(externalMesh),
        "dragging the marker keeps the selected external mesh");
    Require(page->SetFieldText(QStringLiteral("wall-mesh"), GetRefText(historicalMesh)),
        "wall mesh can change after a marker drag");
    Require(meshRef() == GetRefText(historicalMesh),
        "post-drag mesh switch is not reverted by DraftChanged reload");
    Require(thresholdText() && *thresholdText() == 13000.0,
        "SetFieldText(wall-mesh) does not overwrite a dragged threshold");
    Require(startThreshold() && *startThreshold() == 13000.0,
        "a dragged threshold stays in the Start draft");
    Require(markerValue() && *markerValue() == 13000.0,
        "a dragged threshold stays on the histogram marker");
    std::cout << "PASS Batch16.WallMeshAutoThreshold" << std::endl;
}

// Item 7：历史同源正式表面阈值查表 + 直方图 materialThreshold 红线同步。
void CheckBatch16WallHistoricalThreshold()
{
    Batch16HostUiSession rig;
    std::vector<float> voxels(512, 100.0f);
    std::fill(voxels.begin() + 256, voxels.end(), 900.0f);
    (void)rig.Publish("batch16-wall", voxels, 8);
    const auto image = rig.session->GetImageDescriptor();
    Require(image.has_value(), "batch16 wall input descriptor is readable");
    const auto dataRevision = image->dataRevision;
    const double midpoint = GetScalarMidpoint(*image);
    const auto activeMesh = GetRef(QStringLiteral("22222222222222222222222222222222:1"));
    const auto historicalMesh = GetRef(QStringLiteral("33333333333333333333333333333333:1"));
    const auto externalMesh = GetRef(QStringLiteral("44444444444444444444444444444444:1"));
    std::optional<DataRevisionRef> lastMesh, lastSource;
    rig.workflow.getMeasurementSurface = [&](std::optional<DataRevisionRef> mesh,
        std::optional<DataRevisionRef> source) -> std::optional<MeasurementSurface> {
        lastMesh = mesh;
        lastSource = source;
        if (source && *source != dataRevision) return std::nullopt;
        if (!mesh) return MeasurementSurface{dataRevision, activeMesh, 20000.0};
        if (*mesh == historicalMesh)
            return MeasurementSurface{dataRevision, historicalMesh, 14647.0};
        return std::nullopt;
    };
    rig.workflow.readGraySamples = [](DataRevisionRef, DataRevisionRef, std::size_t offset,
        GrayPointFilter) {
        StatisticsSamples samples;
        samples.total = 2;
        if (offset == 0) samples.values = {100.0, 900.0};
        return samples;
    };
    QWidget window;
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    window.resize(520, 520);
    auto* panel = new ModulePanel(rig.Context(), "Wall", &window);
    panel->AttachAction("Start", GetJson(R"({"source":"current","labels":"parts",
        "mesh":"surface","materialLabels":[],"unit":"Millimeter","maxDistance":null,
        "sampleSpacing":null,"materialThreshold":null,"coneAngleDegrees":30,
        "directionCount":9,"boundaryPolicy":"SourceExtentLocal","maxBoundaryError":null,
        "evaluationRoi":""})"),
        [panel](std::uint64_t id, const QJsonObject&) { panel->SetComplete(id, "Succeeded", {}); },
        TestPolicy::Compute, true);
    auto* page = BuildPrototypePage("wall", panel, &window);
    Require(page, "wall page builds for threshold regression");
    window.show();
    page->show();
    panel->show();
    panel->GetGrayStatisticsWidget()->show();
    QCoreApplication::processEvents();
    // 自动默认值守卫会跳过有焦点的阈值输入；离屏窗口不抢焦点，显式清一次保证可测。
    if (auto* thresholdEdit = page->findChild<QLineEdit*>(QStringLiteral("wall-threshold")))
        thresholdEdit->clearFocus();

    const auto thresholdText = [page]() -> std::optional<double> {
        auto* edit = page->findChild<QLineEdit*>(QStringLiteral("wall-threshold"));
        if (!edit) return std::nullopt;
        bool ok = false;
        const double value = edit->text().trimmed().toDouble(&ok);
        return ok ? std::optional<double>(value) : std::nullopt;
    };
    const auto startThreshold = [panel]() -> std::optional<double> {
        const auto value = panel->GetActionParameters(QStringLiteral("Start"))
            .value(QStringLiteral("materialThreshold"));
        return value.isDouble() ? std::optional<double>(value.toDouble()) : std::nullopt;
    };
    const auto markerValue = [panel]() -> std::optional<double> {
        for (const auto& value : panel->GetGrayStatisticsWidget()
                 ->GetHistogram().value(QStringLiteral("markers")).toArray()) {
            const auto marker = value.toObject();
            if (marker.value(QStringLiteral("key")).toString() == QLatin1String("materialThreshold")
                && marker.value(QStringLiteral("value")).isDouble())
                return marker.value(QStringLiteral("value")).toDouble();
        }
        return std::nullopt;
    };

    // 活跃正式表面：文本框、Start 草稿、直方图红线同步为 20000。
    page->ApplyWallDefaultThreshold();
    Require(thresholdText() && *thresholdText() == 20000.0,
        "wall threshold follows the active formal surface");
    Require(startThreshold() && *startThreshold() == 20000.0,
        "wall Start draft receives the active surface threshold");
    panel->RefreshGrayStatistics();
    Require(markerValue() && *markerValue() == 20000.0,
        "wall histogram material threshold marker follows the active surface");
    // 历史同源正式表面：只调用默认值 helper 就应同步三处（含红色标线）。
    Require(page->SetFieldText(QStringLiteral("wall-mesh"), GetRefText(historicalMesh)),
        "wall mesh accepts the historical formal surface");
    page->ApplyWallDefaultThreshold();
    Require(thresholdText() && *thresholdText() == 14647.0,
        "wall threshold looks up the historical formal surface");
    Require(startThreshold() && *startThreshold() == 14647.0,
        "wall Start draft follows the historical formal surface");
    Require(markerValue() && *markerValue() == 14647.0,
        "wall histogram marker follows the historical formal surface");
    // 默认值查表以 (所选网格, 当前体数据) 为键，不会跨源借用别的正式表面。
    Require(lastMesh && *lastMesh == historicalMesh && lastSource && *lastSource == dataRevision,
        "wall threshold lookup passes the selected mesh and the exact source revision");
    // 外部/非正式网格：回退输入灰度中值，并同步 Start 草稿与红线。
    Require(page->SetFieldText(QStringLiteral("wall-mesh"), GetRefText(externalMesh)),
        "wall mesh accepts an external mesh reference");
    page->ApplyWallDefaultThreshold();
    Require(thresholdText() && *thresholdText() == midpoint,
        "wall threshold falls back to the scalar midpoint for an external mesh");
    Require(startThreshold() && *startThreshold() == midpoint,
        "wall Start draft falls back to the scalar midpoint");
    Require(markerValue() && *markerValue() == midpoint,
        "wall histogram marker falls back to the scalar midpoint");
    // 切回历史表面：自动值仍可跟随（用户尚未手改）。
    Require(page->SetFieldText(QStringLiteral("wall-mesh"), GetRefText(historicalMesh)),
        "wall mesh switches back to the historical surface");
    page->ApplyWallDefaultThreshold();
    Require(thresholdText() && *thresholdText() == 14647.0,
        "wall threshold returns to the historical surface value");
    // 拖拽直方图红线：等效用户手改，之后切换表面不得覆盖。
    panel->onDraftChanged = [page] { page->ReloadFromPanel(true); };
    const auto dragMarker = panel->GetGrayStatisticsWidget()->onMarker;
    Require(static_cast<bool>(dragMarker), "wall histogram exposes an editable threshold marker");
    dragMarker(QStringLiteral("materialThreshold"), 13000.0);
    Require(thresholdText() && *thresholdText() == 13000.0,
        "dragging the marker writes the page threshold field");
    Require(startThreshold() && *startThreshold() == 13000.0,
        "dragging the marker writes the Start draft");
    Require(markerValue() && *markerValue() == 13000.0,
        "dragging the marker keeps the marker value");
    Require(page->SetFieldText(QStringLiteral("wall-mesh"), GetRefText(historicalMesh)),
        "wall mesh can change after a marker drag");
    page->ApplyWallDefaultThreshold();
    Require(thresholdText() && *thresholdText() == 13000.0,
        "automatic default does not overwrite a dragged threshold");
    Require(startThreshold() && *startThreshold() == 13000.0,
        "a dragged threshold stays in the Start draft");
    Require(markerValue() && *markerValue() == 13000.0,
        "a dragged threshold stays on the histogram marker");
    // 手改文本框同样优先。
    Require(page->SetFieldText(QStringLiteral("wall-threshold"), QStringLiteral("12345")),
        "wall threshold accepts manual input");
    Require(page->SetFieldText(QStringLiteral("wall-mesh"), GetRefText(externalMesh)),
        "wall mesh can change after manual input");
    page->ApplyWallDefaultThreshold();
    Require(thresholdText() && *thresholdText() == 12345.0,
        "automatic default does not overwrite manual threshold input");
    std::cout << "PASS Batch16.WallHistoricalThreshold" << std::endl;
}

void CheckBatch16HostUi()
{
    CheckBatch16PartErasePointList();
    CheckBatch16PartSplitSeedIds();
    CheckBatch16GapEvaluateThresholds();
#if defined(MANUAL_PART)
    CheckBatch16PartLabelsCrossSource();
#endif
    CheckBatch16WallMeshAutoThreshold();
    CheckBatch16WallHistoricalThreshold();
    std::cout << "PASS Batch16.HostUi" << std::endl;
}

int Run()
{
    CheckBatch16HostUi();
    Fixture fixture;
    CheckRoiContracts(fixture);
    CheckEvaluateDispatchInheritsThresholds(fixture);
    CheckDynamicScroll(fixture);
    CheckAsyncPeakDefaults(fixture);
    CheckPeakPrecision(fixture);
    CheckThresholdDefaults(fixture);
    CheckThresholdTinyRange(fixture);
    CheckExecutionFailureBanner(fixture);
    CheckPrototypePageSurfaceFailure(fixture);
    CheckPrototypePageTerminalFailures(fixture);
    CheckSceneTreeAuxiliaryProjection();
    CheckGapSceneTreeRealCatalog(fixture);
    CheckCancelledTerminalMapping(fixture);
    CheckWaveR4DialogCompatibility();
    std::cout << "PASS: Gap UI ROI contracts, dynamic scroll, async defaults, threshold defaults,"
        " failure banner and cancellation mapping" << std::endl;
    return 0;
}

} // namespace

int main(int argc, char* argv[])
{
    return TestSupport::RunWithVtkDiagnostics([&] {
        QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        auto format = QVTKOpenGLNativeWidget::defaultFormat();
        format.setSamples(0);
        format.setAlphaBufferSize(8);
        QSurfaceFormat::setDefaultFormat(format);
        QApplication app(argc, argv);
        try {
            // 离屏可独立实跑：只创建轻量 Host 会话/页面，不进入后段 WGL 显示用例。
            if (QCoreApplication::arguments().contains(QStringLiteral("--batch16-host-ui"))) {
                CheckBatch16HostUi();
                return 0;
            }
            return Run();
        } catch (const std::exception& error) {
            // 受控回归的 Require 失败必须带出具体断言文本；否则 MSVC 下只有 abort 退出码。
            std::cerr << "FAIL: " << error.what() << std::endl;
            return 1;
        }
    });
}
