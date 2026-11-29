// 测试用途：验证宿主驱动的更新与渲染调度、隐藏视图恢复和延迟绘制。
#include "../VtkTestDiagnostics.h"
#include "Host/Internal/HostSessionAccess.h"
#include "Host/Internal/HostTimerControl.h"
#include "Host/VtkAppHostSession.h"
#include "Host/HostFeature.h"
#include "Manual/Support/QtOwnerTaskQueue.h"
#if defined(MVVCVTK_TEST_GAP)
#include "Host/GapHostFeature.h"
#include "Host/Internal/FeatureRuntimePort.h"
#include "Host/Internal/SdkFeatureTestAccess.h"
#include "FeatureSupport/ReadTaskQueue.h"
#include "../../MVVCVTK/features/GapAnalysis/src/Host/GapHostDiagnostics.h"
#endif
#if defined(MVVCVTK_TEST_CROP)
#include "Host/CropHostFeature.h"
#include "Interaction/CropPreviewInternal.h"
#endif
#if defined(MVVCVTK_TEST_PART)
#include "Host/PartSegmentationHostFeature.h"
#endif
#if defined(MVVCVTK_TEST_SURFACE)
#include "Host/SurfaceDeterminationHostFeature.h"
#endif

#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QMetaObject>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTimer>
#include <QVTKOpenGLNativeWidget.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkInteractorStyle.h>
#include <vtkNew.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkRenderer.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace {
bool Wait(const std::function<bool()>& isDone, const int timeoutMs = 15000)
{
    if (isDone()) return true;
    QEventLoop loop;
    QTimer check;
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&check, &QTimer::timeout, &loop, [&] {
        if (isDone()) loop.quit();
    });
    QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
    check.start(5); // 只观察断言，不泵 SDK 更新或绘制。
    deadline.start(timeoutMs);
    loop.exec();
    return isDone();
}

struct ScheduleState final {
    QObject* receiver = nullptr;
    std::weak_ptr<VtkAppHostSession> session;
    std::atomic<int> notifications{0};
    int updates = 0;
    int deferredUpdates = 0;
    bool isRunning = true;
    bool hasUnexpectedRender = false;
    std::array<int, 2> frames{};
    HostInternal::UpdateResult lastUpdate;
    QTimer* renderTimer = nullptr;
    bool isAutomaticDrawing = false;
    std::chrono::steady_clock::time_point nextFrame{};
    std::vector<std::chrono::steady_clock::time_point> renderStarts;
    std::vector<std::string> pendingDrawIds;
    // 最近一次自动绘制的返回状态，仅用于失败诊断。
    HostInternal::RenderStatus lastRenderStatus = HostInternal::RenderStatus::Failed;
    std::vector<HostInternal::ViewRenderResult> lastRenderViews;
};

class WorkFeature final : public HostFeature {
public:
    std::string_view GetFeatureId() const noexcept override { return "test.work"; }
    bool AttachHost(const HostFeatureContext& context) override
    {
        host = context.host;
        return static_cast<bool>(host);
    }
    bool DetachHost() override
    {
        if (onDetach) onDetach();
        host.reset();
        return true;
    }
    bool OnHostTick() override
    {
        if (hasResult.exchange(false)) ++completions;
        return true;
    }
    std::shared_ptr<FeatureHostControl> host;
    std::function<void()> onDetach;
    std::atomic<bool> hasResult{false};
    int completions = 0;
};

bool Check(bool value, const char* message)
{
    if (!value) std::cerr << "FAIL: " << message << '\n';
    return value;
}

void DumpSchedulingState(
    const char* tag,
    ScheduleState& state,
    vtkGenericOpenGLRenderWindow* windowA,
    vtkGenericOpenGLRenderWindow* windowB,
    const QVTKOpenGLNativeWidget& widgetA,
    const QVTKOpenGLNativeWidget& widgetB,
    const HostInternal::RenderResult* render)
{
    std::cerr << "[SchedulingDiag] " << tag << '\n';
    if (render) {
        std::cerr << "  render.status=" << static_cast<int>(render->status)
                  << " views=" << render->views.size() << '\n';
        for (const auto& view : render->views) {
            std::cerr << "  render.view=" << view.viewId
                      << " status=" << static_cast<int>(view.status)
                      << " sceneEpoch=" << view.sceneEpoch << '\n';
        }
    } else {
        std::cerr << "  render=<none>\n";
    }
    std::cerr << "  frames=" << state.frames[0] << ',' << state.frames[1]
              << " updates=" << state.updates
              << " deferredUpdates=" << state.deferredUpdates
              << " notifications=" << state.notifications.load()
              << " hasUnexpectedRender=" << state.hasUnexpectedRender << '\n';
    std::cerr << "  renderStarts=" << state.renderStarts.size();
    for (std::size_t index = state.renderStarts.size() > 5
             ? state.renderStarts.size() - 5 : 0;
         index < state.renderStarts.size(); ++index) {
        std::cerr << " [" << index << "]"
                  << std::chrono::duration_cast<std::chrono::milliseconds>(
                         state.renderStarts[index] - state.renderStarts.front()).count()
                  << "ms";
    }
    std::cerr << '\n';
    std::cerr << "  pendingDrawIds=" << state.pendingDrawIds.size();
    for (const auto& id : state.pendingDrawIds) std::cerr << ' ' << id;
    std::cerr << " lastRender.status=" << static_cast<int>(state.lastRenderStatus)
              << " lastRender.views=" << state.lastRenderViews.size() << '\n';
    std::cerr << "  windowA.ready=" << windowA->GetReadyForRendering()
              << " windowA.visible=" << widgetA.isVisible()
              << " windowB.ready=" << windowB->GetReadyForRendering()
              << " windowB.visible=" << widgetB.isVisible() << '\n';
    if (const auto session = state.session.lock()) {
        const auto scenes = HostInternal::GetFrameScenes(*session);
        std::cerr << "  scenes=" << scenes.size() << '\n';
        for (const auto& scene : scenes) {
            std::cerr << "  scene=" << scene.scene.id
                      << " available=" << scene.scene.isAvailable
                      << " sceneEpoch=" << scene.sceneEpoch
                      << " renderedEpoch=" << scene.renderedEpoch
                      << " presentationRevision=" << scene.scene.presentationRevision
                      << '\n';
        }
    } else {
        std::cerr << "  session=<expired>\n";
    }
}

#if defined(MVVCVTK_TEST_GAP)
GapHostConfig GetSchedulingGapConfig()
{
    GapHostConfig config;
    config.defaultStart.targetViews.viewIds = {"a"};
    config.defaultStart.surface.isoMode = GapIsoMode::AbsoluteValue;
    config.defaultStart.surface.absoluteIsoValue = 50.0;
    config.defaultStart.surface.backgroundMean = 0.0f;
    config.defaultStart.surface.materialMean = 100.0f;
    config.inputViews.viewIds = {"a"};
    config.keys.switchOverlay.keyCode = 'j';
    config.keys.exit.keySym = "Escape";
    return config;
}

class GapOwnerTasks final {
public:
    void Post(std::function<void()> task)
    {
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            m_tasks.push_back(std::move(task));
        }
        m_ready.notify_one();
    }

    bool RunUntil(const std::function<bool()>& done)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                if (!m_ready.wait_until(lock, deadline, [&] { return !m_tasks.empty(); })) break;
                task = std::move(m_tasks.front());
                m_tasks.pop_front();
            }
            task();
        }
        return done();
    }

    bool Drain()
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            std::function<void()> task;
            {
                const std::lock_guard<std::mutex> lock(m_mutex);
                if (m_tasks.empty()) return true;
                task = std::move(m_tasks.front());
                m_tasks.pop_front();
            }
            task();
        }
        return false;
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_ready;
    std::deque<std::function<void()>> m_tasks;
};

enum class GapExitAction { Stop, Detach, Read };

bool TestGapHostDrivenExit(GapExitAction action,
    const GapInternal::WorkerExitArmFailure* armFailure = nullptr)
{
    const bool stopSession = action == GapExitAction::Stop;
    const bool resumeReads = action == GapExitAction::Read;
    struct State {
        std::weak_ptr<VtkAppHostSession> session;
        std::shared_ptr<GapHostFeature> gap = std::make_shared<GapHostFeature>(GetSchedulingGapConfig());
        bool loaded = false;
        bool published = false;
        bool nativeExitHeld = false;
        bool retryDetach = false;
        bool detached = false;
        std::atomic<int> completedReads{0};
    };
    struct ExitGate {
        unsigned workerNotices = 0;
        std::promise<void> consumedFirst, release;
        std::future<void> firstConsumed = consumedFirst.get_future();
        std::future<void> released = release.get_future();
    };
    static thread_local ExitGate* notifyingWorker = nullptr;

    auto state = std::make_shared<State>();
    auto gate = std::make_shared<ExitGate>();
    auto tasks = std::make_shared<GapOwnerTasks>();
    const auto post = [weak = std::weak_ptr<GapOwnerTasks>(tasks)](std::function<void()> work) {
        const auto owner = weak.lock();
        if (!owner) return false;
        owner->Post(std::move(work));
        return true;
    };
    HostSessionConfig config;
    config.driveMode = HostDriveMode::HostDriven;
    HostRenderViewConfig view;
    view.id = "a";
    view.role = HostRenderViewRole::Primary3D;
    config.renderViews.push_back(std::move(view));
    config.sendOwnerTask = [post, stopSession](std::function<void()> work) {
        // Stop clears render inputs before checking the Gap worker. Reject
        // those early retries so their coalescing cannot mask the Arm failure.
        if (stopSession && GapInternal::workerExitArmFailureForTest) return false;
        return post(std::move(work));
    };
    config.onWorkAvailable = [post, gate, weak = std::weak_ptr<State>(state)] {
        post([weak] {
            const auto current = weak.lock();
            const auto session = current ? current->session.lock() : nullptr;
            if (!session) return;
            HostInternal::UpdateFrame(*session);
            if (current->retryDetach && !current->detached)
                current->detached = session->DetachFeature(*current->gap);
        });
        if (notifyingWorker != gate.get()) return;
        if (++gate->workerNotices == 1) {
            // Let the owner consume this notification so the next one is
            // admitted by the real HostWorkSignal coalescing gate.
            post([gate] { gate->consumedFirst.set_value(); });
            (void)gate->firstConsumed.wait_for(std::chrono::seconds(5));
        } else if (gate->workerNotices == 2) {
            // The final notification is queued, while the worker is still
            // executing it and cannot yet signal its native handle.
            post([weak] { if (const auto current = weak.lock()) current->nativeExitHeld = true; });
            (void)gate->released.wait_for(std::chrono::seconds(15));
        }
    };
    auto session = std::make_shared<VtkAppHostSession>(std::move(config));
    state->session = session;
    if (!Check(session->BuildSession() && session->AttachFeature(state->gap), "Gap exit host fixture")) return false;
    HostReloadRequest reload;
    reload.geometry.dimensions = {5, 5, 5};
    reload.geometry.spacing = {1.0f, 1.0f, 1.0f};
    reload.metadata.identity.datasetId = "gap-host-driven-exit";
    reload.metadata.source.uri = "memory://gap-host-driven-exit";
    reload.voxels.assign(125, 100.0f);
    if (!Check(session->SendRequest(std::move(reload), [state](HostResult result) {
            state->loaded = result.isSucceeded;
        }).status == HostAdmissionStatus::Accepted && tasks->RunUntil([&] { return state->loaded; }),
        "Gap exit input loaded from owner events")) return false;

    GapHostRequest start;
    start.action = GapHostAction::Start;
    start.start = GetSchedulingGapConfig().defaultStart;
    if (!Check(state->gap->SendRequest(std::move(start), [state](GapHostResult result) {
            state->published = result.status == GapResultStatus::Succeeded
                || result.status == GapResultStatus::SucceededWithDisplayFailure;
        }).status == GapAdmissionStatus::Accepted && tasks->RunUntil([&] { return state->published; }),
        "Gap exit display committed from owner events")) return false;

    const auto diagnostics = GapInternal::GetHostDiagnostics(*state->gap);
    const auto reads = diagnostics.readQueue.lock();
    if (!Check(bool(reads), "Gap exit read lane available")) return false;
    const auto job = reads->Submit([gate](const auto&) {
        notifyingWorker = gate.get();
    }, true);
    reads->SendPending();
    bool held = job && tasks->RunUntil([&] { return state->nativeExitHeld; });
    if (held && armFailure && action == GapExitAction::Detach) {
        // Consume the view dirty notifications before closing so they cannot
        // accidentally supply the retry that the failure path must post.
        const auto host = diagnostics.host.lock();
        held = host && host->SetActiveViews({});
    }
    held = held && tasks->Drain();
    bool pending = false;
    bool failureConsumed = !armFailure;
    if (held) {
        if (resumeReads) {
            const auto read = [state](const auto& cancelled) {
                if (!cancelled()) ++state->completedReads;
            };
            const auto first = reads->Submit(read, true);
            const auto second = reads->Submit(read);
            GapInternal::workerExitArmFailureForTest = armFailure;
            HostInternal::UpdateFrame(*session);
            failureConsumed = GapInternal::workerExitArmFailureForTest == nullptr;
            GapInternal::workerExitArmFailureForTest = nullptr;
            pending = first && second && tasks->Drain() && state->completedReads == 0;
        } else {
            // Exercise replacing an installed read wait with a closing wait.
            std::shared_ptr<std::atomic<bool>> cancelledRead;
            if (armFailure && action == GapExitAction::Detach) {
                cancelledRead = reads->Submit([state](const auto&) { ++state->completedReads; });
                HostInternal::UpdateFrame(*session);
            }
            GapInternal::workerExitArmFailureForTest = armFailure;
            const auto isClosing = [&] { return GapInternal::GetHostDiagnostics(*state->gap).isClosing; };
            bool enteredClosing = false;
            if (stopSession) {
                const bool pendingStop = !session->Stop()
                    && HostInternal::GetHostSessionAccess(*session)->GetSessionStopState()
                        == HostInternal::StopState::StopPending;
                // Stop can return first at the render-lane shutdown gate.
                // Retry only to reach Gap's first closing attempt, while the worker is held.
                enteredClosing = pendingStop && Wait([&] {
                    return isClosing() || (!session->Stop() && isClosing());
                }, 1000);
            } else {
                enteredClosing = !session->DetachFeature(*state->gap) && isClosing();
            }
            failureConsumed = GapInternal::workerExitArmFailureForTest == nullptr;
            GapInternal::workerExitArmFailureForTest = nullptr;
            pending = enteredClosing;
            {
                const std::lock_guard<std::mutex> lock(reads->mutex);
                pending = pending && !reads->GetHasPendingLocked();
            }
            if (armFailure && action == GapExitAction::Detach)
                pending = pending && cancelledRead && cancelledRead->load() && state->completedReads == 0;
            pending = tasks->Drain() && pending;
            state->retryDetach = !stopSession;
        }
    }
    // All queued owner tasks have been consumed with the native handle still held.
    gate->release.set_value();
    const auto done = [&] {
        if (resumeReads) return state->completedReads == 2;
        return stopSession ? session->GetIsStopped() : state->detached;
    };
    const bool finishedByWake = pending && failureConsumed && tasks->RunUntil(done);
    const bool completed = finishedByWake && !GapInternal::GetHostDiagnostics(*state->gap).isClosing;
    if (!session->GetIsStopped() && !session->Stop())
        (void)tasks->RunUntil([&] { return session->GetIsStopped(); });
    if (!completed)
        std::cerr << "Gap exit: held=" << held << " pending=" << pending
                  << " failureConsumed=" << failureConsumed << " finishedByWake=" << finishedByWake << '\n';
    std::cout << (completed ? "PASS" : "FAIL")
              << (armFailure ? " Gap.HostDrivenArmFailure." : " Gap.HostDrivenWorkerExit.")
              << (resumeReads ? "PendingReads" : stopSession ? "Stop" : "DetachFeature") << '\n';
    return completed;
}
#endif

bool TestScheduling()
{
    QObject receiver;
    Manual::QtOwnerTaskQueue ownerTasks(&receiver);
    const auto post=ownerTasks.GetPoster();
    QTimer renderTimer(&receiver);
    renderTimer.setSingleShot(true);
    renderTimer.setTimerType(Qt::PreciseTimer);
    QVTKOpenGLNativeWidget widgetA;
    QVTKOpenGLNativeWidget widgetB;
    vtkNew<vtkGenericOpenGLRenderWindow> windowA;
    vtkNew<vtkGenericOpenGLRenderWindow> windowB;
    widgetA.setRenderWindow(windowA);
    widgetB.setRenderWindow(windowB);
    widgetA.resize(240, 180);
    widgetB.resize(240, 180);
    widgetA.show();
    widgetB.show();
    if (!Wait([&] { return windowA->GetReadyForRendering()
        && windowB->GetReadyForRendering(); })) return false;
    windowA->SetWindowName("external-title");
    const std::array<int, 2> sizeA{windowA->GetSize()[0], windowA->GetSize()[1]};

    auto state = std::make_shared<ScheduleState>();
    state->receiver = &receiver;
    state->renderTimer = &renderTimer;
    const std::weak_ptr<ScheduleState> weakState = state;
    std::array<vtkSmartPointer<vtkCallbackCommand>, 2> observers;
    for (std::size_t index = 0; index < observers.size(); ++index) {
        observers[index] = vtkSmartPointer<vtkCallbackCommand>::New();
        observers[index]->SetClientData(&state->frames[index]);
        observers[index]->SetCallback([](vtkObject*, unsigned long, void* data, void*) {
            ++*static_cast<int*>(data);
        });
    }
    const auto tagA = windowA->AddObserver(vtkCommand::EndEvent, observers[0]);
    const auto tagB = windowB->AddObserver(vtkCommand::EndEvent, observers[1]);
    HostSessionConfig config;
    config.driveMode = HostDriveMode::HostDriven;
    for (int index = 0; index < 2; ++index) {
        HostRenderViewConfig view;
        view.id = index == 0 ? "a" : "b";
        view.role = index == 0 ? HostRenderViewRole::Primary3D : HostRenderViewRole::Auxiliary;
        view.renderWindow = index == 0 ? windowA.GetPointer() : windowB.GetPointer();
        view.window.title = "SDK-title-must-not-apply";
        view.window.viewInit.hasIso = true;
        view.window.viewInit.viewMode = HostRenderMode::CompositeIsoSurface;
        view.window.viewInit.isoThreshold = 50.0;
        config.renderViews.push_back(std::move(view));
    }
    config.sendOwnerTask=post;
    config.onWorkAvailable = [weakState,post] {
        const auto current = weakState.lock();
        if (!current) return;
        ++current->notifications;
        const auto queued=post([weakState] {
            const auto current = weakState.lock();
            if (!current || !current->isRunning) return;
            const auto session = current->session.lock();
            if (!session) return;
            const auto before = current->frames;
            current->lastUpdate = HostInternal::UpdateFrame(*session);
            if(current->lastUpdate.status==HostInternal::UpdateStatus::Deferred)++current->deferredUpdates;
            ++current->updates;
            current->hasUnexpectedRender |= current->frames != before;
            if (current->isAutomaticDrawing) {
                current->pendingDrawIds = current->lastUpdate.renderViewIds;
                if (!current->pendingDrawIds.empty() && !current->renderTimer->isActive())
                    current->renderTimer->start(0);
            }
        });
        if(!queued)std::cerr<<"Host owner work event rejected\n";
    };
    auto session = std::make_shared<VtkAppHostSession>(std::move(config));
    state->session = session;
    QObject::connect(&renderTimer, &QTimer::timeout, &receiver, [&] {
        if (!state->isRunning || !state->isAutomaticDrawing) return;
        const auto now = std::chrono::steady_clock::now();
        if (now < state->nextFrame) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                state->nextFrame - now).count();
            renderTimer.start(static_cast<int>(remaining + 1));
            return;
        }
        HostInternal::RenderRequest request;
        for (const auto& id : state->pendingDrawIds) {
            if ((id == "a" && widgetA.isVisible()) || (id == "b" && widgetB.isVisible()))
                request.viewIds.push_back(id);
        }
        if (request.viewIds.empty()) return;
        state->nextFrame = now + std::chrono::milliseconds(20);
        const auto result = HostInternal::RenderFrame(*session, request);
        state->lastRenderStatus = result.status;
        state->lastRenderViews = result.views;
        if (result.status == HostInternal::RenderStatus::Rendered)
            state->renderStarts.push_back(now);
        // Deferred 留待窗口恢复/新工作通知；不以立即重试制造忙循环。
        state->pendingDrawIds.clear();
    });
    bool valid = Check(session->BuildSession(), "BuildSession");
    auto* endpointA = session->GetRenderViewEndpoint("a");
    auto* endpointB = session->GetRenderViewEndpoint("b");
    valid &= Check(endpointA && endpointB, "endpoints");
    if (!valid) return false;
    valid &= Check(!endpointA->interactor->GetEnableRender(), "style render disabled");
    valid &= Check(windowA->GetSize()[0] == sizeA[0]
        && windowA->GetSize()[1] == sizeA[1]
        && std::string(windowA->GetWindowName()) == "external-title", "external layout retained");
    HostInternal::TimerConfig timer;
    timer.isTimerEnabled = true;
    valid &= Check(!HostInternal::SetSessionTimer(*session, timer), "native timer rejected on HostDriven");

    int reloads = 0;
    auto sendReload = [&] {
        HostReloadRequest request;
        request.geometry.dimensions = {5, 5, 5};
        request.geometry.spacing = {1.0f, 1.0f, 1.0f};
        request.geometry.origin = {0.0f, 0.0f, 0.0f};
        request.metadata.identity.datasetId = "host-scheduling";
        request.metadata.source.uri = "memory://host-scheduling";
        request.voxels.assign(125, 100.0f);
        for (int z = 1; z <= 3; ++z)
            for (int y = 1; y <= 3; ++y)
                for (int x = 1; x <= 3; ++x)
                    request.voxels[x + 5 * (y + 5 * z)] = 0.0f;
        return (session->SendRequest(std::move(request), [&](HostResult result) {
            if (result.isSucceeded) ++reloads;
        }).status == HostAdmissionStatus::Accepted);
    };
    valid &= Check(sendReload() && Wait([&] { return reloads == 1; }),
        "load completes without render");
    valid &= Check(!state->hasUnexpectedRender, "updates never render");
    const auto beforeA = state->frames[0];
    auto renderA = HostInternal::RenderFrame(*session, {{"a"}, 42.0});
    auto hasSelectedRender = renderA.status == HostInternal::RenderStatus::Rendered
        && state->frames[0] == beforeA + 1;
    // 契约允许 Deferred；有界泵送更新并重试，最终仍要求 Rendered 且帧计数增加。
    const auto renderDeadline = std::chrono::steady_clock::now()
        + std::chrono::seconds(15);
    int renderRetries = 0;
    while (!hasSelectedRender && renderA.status == HostInternal::RenderStatus::Deferred
        && std::chrono::steady_clock::now() < renderDeadline) {
        ++renderRetries;
        (void)Wait([] { return false; }, 20); // 驱动 owner 任务与事件循环。
        (void)HostInternal::UpdateFrame(*session);
        renderA = HostInternal::RenderFrame(*session, {{"a"}, 42.0});
        hasSelectedRender = renderA.status == HostInternal::RenderStatus::Rendered
            && state->frames[0] == beforeA + 1;
    }
    if (renderRetries > 0) {
        std::cerr << "[SchedulingDiag] selected render recovered after retries="
                  << renderRetries << '\n';
    }
    if (!hasSelectedRender) {
        DumpSchedulingState("selected view renders", *state, windowA, windowB,
            widgetA, widgetB, &renderA);
    }
    valid &= Check(hasSelectedRender, "selected view renders");
    auto scenes = HostInternal::GetFrameScenes(*session);
    valid &= Check(scenes.size() == 2 && scenes[1].renderedEpoch < scenes[1].sceneEpoch,
        "unselected view remains pending");
    const auto firstEpoch = scenes.empty() ? 0 : scenes[0].sceneEpoch;
    widgetB.hide();
    windowB->SetReadyForRendering(false);
    valid &= Check(sendReload() && Wait([&] { return reloads == 2; }),
        "hidden view does not block next commit");
    scenes = HostInternal::GetFrameScenes(*session);
    valid &= Check(scenes.size() == 2 && scenes[1].sceneEpoch > firstEpoch
        && scenes[1].renderedEpoch < scenes[1].sceneEpoch, "pending inherits latest epoch");
    valid &= Check(HostInternal::RenderFrame(*session, {{"b"}, 8.0}).status == HostInternal::RenderStatus::Deferred,
        "not ready does not complete render");
    const int beforeReadyUpdate = state->updates;
    widgetB.show();
    windowB->SetReadyForRendering(true);
    valid &= Check(Wait([&] { return state->updates > beforeReadyUpdate; }),
        "window recovery wakes update");
    const auto restored = HostInternal::RenderFrame(*session, {{"b"}, 8.0});
    valid &= Check(restored.status == HostInternal::RenderStatus::Rendered, "ready draws latest");
    valid &= Check(HostInternal::RenderFrame(*session, {{}, 8.0}).status == HostInternal::RenderStatus::Unchanged,
        "empty selection never renders");
    const auto beforeInvalid = state->frames;
    valid &= Check(HostInternal::RenderFrame(*session, {{"a", "missing"}, 8.0}).status == HostInternal::RenderStatus::Failed
        && HostInternal::RenderFrame(*session, {{"a", "a"}, 8.0}).status == HostInternal::RenderStatus::Failed
        && HostInternal::RenderFrame(*session, {{"a"}, std::numeric_limits<double>::quiet_NaN()}).status
            == HostInternal::RenderStatus::Failed
        && state->frames == beforeInvalid, "invalid batch rejected before render");

    const int beforeInput = state->frames[0];
    const int beforeUpdates = state->updates;
    endpointA->interactor->Render();
    valid &= Check(state->frames[0] == beforeInput, "interactor cannot bypass schedule");
    valid &= Check(Wait([&] { return state->updates > beforeUpdates; }), "input wakes update");
    valid &= Check(HostInternal::RenderFrame(*session, {{"a"}, 37.0}).status == HostInternal::RenderStatus::Rendered
        && windowA->GetDesiredUpdateRate() == 37.0, "host render budget");

    widgetA.hide();
    widgetB.hide();
    windowA->SetReadyForRendering(false);
    windowB->SetReadyForRendering(false);
    const auto hiddenFrames = state->frames;
    int imageReads = 0;
    valid &= Check(session->StartImageReadAdmission({}, [&](ImageReadResult result) {
        if (result.error == ImageReadError::None) ++imageReads;
    }).status == ImageReadAdmissionStatus::Accepted
        && Wait([&] { return imageReads == 1; }),
        "image read wakes with all windows hidden");
    QTemporaryDir exportDirectory;
    HostDataExportRequest exportRequest;
    exportRequest.sourceView.viewId = "a";
    exportRequest.outputPath = exportDirectory.path().toUtf8().toStdString();
    exportRequest.format = HostDataExportFormat::Raw;
    int exports = 0;
    valid &= Check(exportDirectory.isValid()
        && (session->SendRequest(std::move(exportRequest), [&](HostResult result) {
            if (result.isSucceeded) ++exports;
        }).status == HostAdmissionStatus::Accepted) && Wait([&] { return exports == 1; })
        && !QDir(exportDirectory.path()).entryList(QDir::Files).isEmpty()
        && state->frames == hiddenFrames,
        "export wakes and writes data with all windows hidden and no drawing");
    const int beforeShowUpdate = state->updates;
    widgetA.show();
    widgetB.show();
    windowA->SetReadyForRendering(true);
    windowB->SetReadyForRendering(true);
    valid &= Check(Wait([&] { return state->updates > beforeShowUpdate; }),
        "all windows restored wake update");
    const int beforeResizeUpdate = state->updates;
    widgetA.resize(260, 190);
    valid &= Check(Wait([&] { return state->updates > beforeResizeUpdate; }),
        "Qt resize wakes update");

#if defined(MVVCVTK_TEST_GAP)
    const auto gapConfig = GetSchedulingGapConfig();
    auto gap = std::make_shared<GapHostFeature>(gapConfig);
    int gapCompletions = 0;
    int gapCallbacks = 0;
    GapHostRequest gapRequest;
    gapRequest.action = GapHostAction::Start;
    gapRequest.start = gapConfig.defaultStart;
    valid &= Check(session->AttachFeature(gap)
        && (gap->SendRequest(std::move(gapRequest), [&](GapHostResult result) {
            ++gapCallbacks;
            if (result.status == GapResultStatus::Succeeded
                || result.status == GapResultStatus::SucceededWithDisplayFailure)
                ++gapCompletions;
            else std::cerr << "Gap result: " << result.message << '\n';
        }).status == GapAdmissionStatus::Accepted) && Wait([&] { return gapCallbacks != 0; }) && gapCompletions==1,
        "Gap worker completes without rendering");
    if(gapCallbacks==0) {
        std::cerr<<"Gap timeout: notifications="<<state->notifications<<", updates="<<state->updates
            <<", hostStatus="<<int(state->lastUpdate.status)<<", deferred="<<state->deferredUpdates<<'\n';
        for(const auto& operation:FeatureInternal::GetOperationStates(HostTestSupport::GetAdapter(gap)))
            std::cerr<<"Gap operation status="<<int(operation.status)<<", revision="<<operation.stateRevision<<'\n';
    }
    bool gapDetached = false;
    valid &= Check(Wait([&] {
        if (!gapDetached) gapDetached = session->DetachFeature(*gap);
        return gapDetached;
    }), "Gap detach");
#endif
#if defined(MVVCVTK_TEST_PART)
    auto part = std::make_shared<PartSegmentationHostFeature>();
    PartSegmentationRequest partRequest;
    partRequest.action = PartSegmentationAction::Start;
    PartSegmentationStartParams partStart;
    partStart.targetViews.viewIds = {"a"};
    partStart.threshold = 50.0;
    partRequest.start = partStart;
    int partCompletions = 0;
    valid &= Check(session->AttachFeature(part)
        && part->SendRequest(std::move(partRequest), [&](PartSegmentationResult result) {
            if (result.status == PartResultStatus::Succeeded) ++partCompletions;
        }).status == PartAdmissionStatus::Accepted
        && Wait([&] { return partCompletions == 1; }),
        "Part worker completes without rendering");
    valid &= Check(session->DetachFeature(*part), "Part detach");
#endif
#if defined(MVVCVTK_TEST_SURFACE)
    auto surface = std::make_shared<SurfaceDeterminationHostFeature>();
    SurfaceDeterminationRequest surfaceRequest;
    surfaceRequest = SurfaceStartRequest{};
    SurfaceDeterminationStartParams surfaceStart;
    surfaceStart.targetViews.viewIds = {"a"};
    surfaceStart.method = SurfaceDeterminationMethod::GlobalAutomatic;
    surfaceStart.initialIsoValue = 50.0;
    std::get<SurfaceStartRequest>(surfaceRequest).start = surfaceStart;
    int surfaceCompletions = 0;
    valid &= Check(session->AttachFeature(surface)
        && surface->SendRequest(std::move(surfaceRequest), [&](SurfaceDeterminationResult result) {
            if (result.status == SurfaceResultStatus::Succeeded) ++surfaceCompletions;
            else std::cerr << "Surface result: " << result.message << '\n';
        }).status == SurfaceAdmissionStatus::Accepted
        && Wait([&] { return surfaceCompletions == 1; }),
        "Surface worker completes without rendering");
    valid &= Check(session->DetachFeature(*surface), "Surface detach");
#endif
#if defined(MVVCVTK_TEST_CROP)
    CropHostTarget cropTarget;
    cropTarget.inputBinding = std::string(primaryVolumeBinding);
    cropTarget.referenceView.viewId = "a";
    cropTarget.targetViews.viewIds = {"a"};
    auto crop = std::make_shared<CropHostFeature>();
    valid &= Check(session->AttachFeature(crop)
        && CropHostTestAccess::StartWidget(*crop, cropTarget, CropShape::Box), "Crop box");
    valid &= Check(CropHostTestAccess::StartWidget(*crop, cropTarget, std::nullopt,
        CropRemovalMode::KeepInside), "Crop mode");
    // 先建立真实 widget 操作；本测试只通过公开输入制造候选，后台等待不画帧。
    vtkSmartPointer<vtkInteractorObserver> previousStyle = endpointA->interactor->GetInteractorStyle();
    endpointA->interactor->SetInteractorStyle(nullptr);
    const double bounds[6] = {0.0, 4.0, 0.0, 4.0, 0.0, 4.0};
    const std::array<std::array<double, 3>, 10> points{{
        {4.0, 2.0, 2.0}, {0.0, 2.0, 2.0}, {2.0, 4.0, 2.0},
        {2.0, 0.0, 2.0}, {2.0, 2.0, 4.0}, {2.0, 2.0, 0.0},
        {4.0, 4.0, 4.0}, {0.0, 0.0, 0.0}, {4.0, 0.0, 4.0}, {0.0, 4.0, 0.0}
    }};
    for (const auto& point : points) {
        endpointA->renderer->ResetCamera(bounds);
        const auto prior = state->updates;
        endpointA->interactor->Render();
        (void)Wait([&] { return state->updates > prior; });
        (void)HostInternal::RenderFrame(*session, {{"a"}, 0.001});
        endpointA->renderer->SetWorldPoint(point[0], point[1], point[2], 1.0);
        endpointA->renderer->WorldToDisplay();
        const auto* display = endpointA->renderer->GetDisplayPoint();
        const auto x = static_cast<int>(display[0]);
        const auto y = static_cast<int>(display[1]);
        endpointA->interactor->SetEventPosition(x, y);
        endpointA->interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent);
        endpointA->interactor->SetEventPosition(x + 8, y);
        endpointA->interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
        endpointA->interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
        if (Wait([&] { return crop->GetState().history.nodeCount > 0; }, 150)) break;
    }
    endpointA->interactor->SetInteractorStyle(previousStyle);
    valid &= Check(crop->GetState().history.nodeCount > 0, "Crop input commits shader");
    const auto cropHistory = crop->GetHistory();
    CropBuildRequest materialize;
    materialize.documentId = cropHistory.documentId;
    materialize.nodeId = cropHistory.appliedHead;
    materialize.requestId = CropHostFeature::CreateRequestId();
    materialize.expectedRevision = crop->GetState().history.stateRevision;
    int cropCompletions = 0;
    valid &= Check(crop->SendRequest(std::move(materialize), [&](CropBuildResult result) {
        if (result.isSucceeded) ++cropCompletions;
    }) && Wait([&] { return cropCompletions == 1; }),
        "Crop worker completes without rendering");
    bool cropDetached=false;
    valid &= Check(Wait([&] {
        if(!cropDetached)cropDetached=session->DetachFeature(*crop);
        return cropDetached;
    }), "Crop detach waits for asynchronous document release");
#endif

    auto feature = std::make_shared<WorkFeature>();
    valid &= Check(session->AttachFeature(feature), "work feature attach");
    auto oldHost = feature->host;
    std::thread worker([feature, oldHost] {
        feature->hasResult.store(true);
        (void)oldHost->SendWorkAvailable();
    });
    worker.join();
    valid &= Check(Wait([&] { return feature->completions == 1; }), "worker wakes feature tick");
    valid &= Check(session->DetachFeature(*feature) && !oldHost->SendWorkAvailable(),
        "detached feature wake rejected");
    HostInternal::UpdateResult wrongThread;
    std::thread wrong([&] { wrongThread = HostInternal::UpdateFrame(*session); });
    wrong.join();
    valid &= Check(wrongThread.status == HostInternal::UpdateStatus::Failed, "wrong thread rejected");
    state->isAutomaticDrawing = true;
    QTimer inputTimer(&receiver);
    QObject::connect(&inputTimer, &QTimer::timeout, &receiver, [&] {
        endpointA->interactor->Render();
    });
    inputTimer.start(1);
    const bool isContinuousDrawn = Wait([&] { return state->renderStarts.size() >= 4; });
    if (!isContinuousDrawn) {
        DumpSchedulingState("Qt single-shot scheduler draws continuous input", *state,
            windowA, windowB, widgetA, widgetB, nullptr);
    }
    valid &= Check(isContinuousDrawn,
        "Qt single-shot scheduler draws continuous input");
    inputTimer.stop();
    bool hasSettled = false;
    QTimer::singleShot(100, &receiver, [&] { hasSettled = true; });
    (void)Wait([&] { return hasSettled; });
    for (std::size_t index = 1; index < state->renderStarts.size(); ++index)
        valid &= Check(state->renderStarts[index] - state->renderStarts[index - 1]
            >= std::chrono::milliseconds(20), "Qt enforces start-to-start frame interval");
    const auto idleFrames = state->frames;
    const auto idleUpdates = state->updates;
    hasSettled = false;
    QTimer::singleShot(100, &receiver, [&] { hasSettled = true; });
    (void)Wait([&] { return hasSettled; });
    valid &= Check(state->frames == idleFrames && state->updates == idleUpdates,
        "idle does not self-trigger updates or render");
    state->isAutomaticDrawing = false;

    // Both wheel targets share interaction state. The next operation can come
    // from a toolbar while neither viewport receives another pointer event.
    const auto requestMode = std::make_shared<std::optional<HostResult>>();
    HostViewSetRequest modeRequest;
    modeRequest.targetView.viewId = "a";
    modeRequest.mode = HostRenderMode::CompositeVolume;
    valid &= Check(session->SendRequest(std::move(modeRequest), [requestMode](HostResult result) {
        *requestMode = std::move(result);
    }).status == HostAdmissionStatus::Accepted
        && Wait([&] { return requestMode->has_value(); }) && requestMode->value().isSucceeded,
        "volume mode is ready before wheel navigation");
    const auto sendWheel = [](const HostRenderViewEndpoint& endpoint) {
        const auto* size = endpoint.renderWindow->GetSize();
        endpoint.interactor->SetEventInformation(size[0] / 2, size[1] / 2);
        return endpoint.interactor->InvokeEvent(vtkCommand::MouseWheelForwardEvent) != 0;
    };
    const bool aWheelHandled = sendWheel(*endpointA);
    const bool bWheelHandled = sendWheel(*endpointB);
    valid &= Check(aWheelHandled && bWheelHandled, "discrete wheel input applies in both views");
    const auto opacityReceipt = std::make_shared<std::vector<bool>>();
    HostViewSetRequest opacity;
    opacity.targetView.viewId = "a";
    opacity.opacity = 0.5;
    valid &= Check(session->SendRequest(std::move(opacity), [opacityReceipt](HostResult result) {
        opacityReceipt->push_back(result.isSucceeded);
    }).status == HostAdmissionStatus::Accepted
        && Wait([&] { return !opacityReceipt->empty(); }, 3000)
        && *opacityReceipt == std::vector<bool>{true},
        "F-15: opacity settles after discrete wheels without follow-up pointer input");
    const auto aAfterWheel = session->GetRenderViewState({"a"});
    const auto bAfterWheel = session->GetRenderViewState({"b"});
    const bool viewsSettled = aAfterWheel && bAfterWheel && aAfterWheel->material.opacity == 0.5
        && !aAfterWheel->isInteracting && !bAfterWheel->isInteracting;
    valid &= Check(viewsSettled, "F-15: both views settle after discrete wheels");
    if (!viewsSettled) {
        for (const auto* id : {"a", "b"}) {
            HostInputEvent cancel;
            cancel.viewId = id;
            cancel.kind = HostInputKind::Cancel;
            (void)session->GetInputEndpoint()->SendInput(cancel);
        }
    }

    struct StopProbe final {
        bool isAccepted = false;
        bool isNestedRejected = false;
        bool isStopReentryDeferred = false;
        int completions = 0;
    };
    const auto stopProbe = std::make_shared<StopProbe>();
    auto stopFeature = std::make_shared<WorkFeature>();
    valid &= Check(session->AttachFeature(stopFeature), "stop feature attach");
    const auto stopHost = stopFeature->host;
    stopFeature->onDetach = [stopHost, stopProbe, weakSession = std::weak_ptr<VtkAppHostSession>(session)] {
        stopProbe->isAccepted = stopHost->SendOwnerComplete([stopHost, stopProbe, weakSession] {
            ++stopProbe->completions;
            stopProbe->isNestedRejected = !stopHost->SendOwnerComplete([stopProbe] {
                ++stopProbe->completions;
            });
            if (const auto current = weakSession.lock())
                stopProbe->isStopReentryDeferred = !current->Stop();
        });
    };
    const int beforeFinalUpdate = state->updates;
    endpointA->interactor->Render();
    valid &= Check(Wait([&] { return state->updates > beforeFinalUpdate; }), "final update");
    bool hasDeferredReentry = false;
    std::function<void()> onRender = [&] {
        hasDeferredReentry = HostInternal::UpdateFrame(*session).status == HostInternal::UpdateStatus::Deferred
            && HostInternal::RenderFrame(*session, {{"a"}, 1.0}).status == HostInternal::RenderStatus::Deferred
            && !session->Stop();
    };
    vtkNew<vtkCallbackCommand> stopObserver;
    stopObserver->SetClientData(&onRender);
    stopObserver->SetCallback([](vtkObject*, unsigned long, void* data, void*) {
        (*static_cast<std::function<void()>*>(data))();
    });
    const auto stopTag = windowA->AddObserver(vtkCommand::EndEvent, stopObserver);
    const int beforeStopB = state->frames[1];
    const auto stoppedRender = HostInternal::RenderFrame(*session, {{"a", "b"}, 10.0});
    windowA->RemoveObserver(stopTag);
    state->isRunning = false;
    // 会话配置了 sendOwnerTask：render lane 未收口时 Stop 按契约返回
    // StopPending，必须由宿主按关闭节奏重发；这里以有界事件循环等待
    // 真正的 Stopped 终态，再做原有断言。
    const bool isStopped = Wait([&] {
        if (session->GetIsStopped()) return true;
        (void)session->Stop();
        return session->GetIsStopped();
    });
    valid &= Check(hasDeferredReentry && stoppedRender.status == HostInternal::RenderStatus::Stopped
        && isStopped && state->frames[1] == beforeStopB,
        "render reentry deferred; Stop prevents remaining views");
    valid &= Check(stopProbe->isAccepted && stopProbe->isNestedRejected
        && stopProbe->isStopReentryDeferred
        && stopProbe->completions == 1,
        "Stop drains admitted completion once and rejects new completion admission");
    valid &= Check(HostInternal::UpdateFrame(*session).status == HostInternal::UpdateStatus::Stopped
        && !oldHost->SendWorkAvailable(), "stopped work rejected");
    windowA->RemoveObserver(tagA);
    windowB->RemoveObserver(tagB);
    return valid;
}
} // namespace

static int Run(int argc, char* argv[])
{
    QSurfaceFormat::setDefaultFormat(QVTKOpenGLNativeWidget::defaultFormat());
    QApplication app(argc, argv);
    bool valid = TestScheduling();
#if defined(MVVCVTK_TEST_GAP)
    using Failure = GapInternal::WorkerExitArmFailure;
    constexpr auto stopFailure = Failure::CreateWait;
    constexpr auto detachFailure = Failure::DuplicateHandle;
    constexpr auto readFailure = Failure::CreateWork;
    valid &= TestGapHostDrivenExit(GapExitAction::Detach);
    valid &= TestGapHostDrivenExit(GapExitAction::Stop);
    valid &= TestGapHostDrivenExit(GapExitAction::Stop, &stopFailure);
    valid &= TestGapHostDrivenExit(GapExitAction::Detach, &detachFailure);
    valid &= TestGapHostDrivenExit(GapExitAction::Read, &readFailure);
#endif
    std::cout << (valid ? "PASS" : "FAIL") << ": Qt HostDriven scheduling\n";
    return valid ? 0 : 1;
}

int main(int argc, char* argv[])
{
    return TestSupport::RunWithVtkDiagnostics([&] { return Run(argc, argv); });
}
