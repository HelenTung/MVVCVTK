// 测试用途：为 Qt 功能测试合并工作通知，在所属线程推进更新并按需绘制可见视图。
#include "QtHostPump.h"
#include "Host/Internal/HostSessionAccess.h"
#include "Support/JsonInput.h"
#include "Support/QtOwnerTaskQueue.h"
#include <QCoreApplication>
#include <QMetaObject>
#include <QElapsedTimer>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iostream>

namespace Manual {
namespace {
// 交互计时以环境变量开关；关闭时不进入任何字符串/时钟路径。
bool GetInteractionTimingOn()
{
#if defined(_MSC_VER)
    char* value = nullptr;
    std::size_t size = 0;
    const bool isOn = _dupenv_s(&value, &size, "MVVCVTK_INTERACTION_TIMING") == 0
        && value != nullptr && *value != '\0';
    std::free(value);
    return isOn;
#else
    return std::getenv("MVVCVTK_INTERACTION_TIMING") != nullptr;
#endif
}
std::uint64_t GetSteadyNowUs()
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}
}
QtHostPump::QtHostPump(QObject* parent) : QObject(parent), m_signal(std::make_shared<Signal>())
{
    m_signal->receiver = QCoreApplication::instance();
    m_signal->owner = this;
    m_renderTimer.setSingleShot(true);
    m_renderTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_renderTimer, &QTimer::timeout, this, [this] { SendRender(); });
}
QtHostPump::~QtHostPump() { Stop(); }
void QtHostPump::SetConfig(HostSessionConfig& config)
{
    config.driveMode = HostDriveMode::HostDriven;
    // QApplication 比 Session 活得更久；最终停止投递不依赖算法页面。
    auto* receiver = QCoreApplication::instance();
    auto* tasks=new QtOwnerTaskQueue(receiver);
    const auto post=tasks->GetPoster();
    const auto isStopped=tasks->GetStopChecker();
    // 契约是“回调在 owner 线程执行”。本树 sendOwnerTask 的实际消费者是
    // VtkAppHostSession::SendOwnerStop/SendStopRetry：返回 true 表示任务已排队，
    // Stop 重试不再重发；因此 stopped/队列销毁必须返回 false，不能改投 QMetaObject
    // 假装已派发。仅当队列仍存活且非 stopped（典型是 SetEvent 唤醒失败）才用 owner
    // queued meta 调用兜底；两种投递都失败则返回 false，绝不内联执行。
    // 停止语义：stopped 只由队列析构置位（应用收尾）；正常会话 Stop 不停队列（Host
    // 收尾仍需投递）。post 成功后在队列析构时被清空、或 post 失败→isStopped→meta
    // 兜底与析构 Stop 的窄窗口，都属应用收尾；调用方不应在会话已停止后继续投递，
    // 当前正常路径不会并发进入该窗口，不为窄窗口扩大产品语义。
    config.sendOwnerTask=[receiver,post,isStopped](std::function<void()> task) {
        if(!task)return false;
        if(post(task))return true;
        if(isStopped && isStopped()){
            std::fputs("Qt owner task rejected: owner task queue stopped\n",stderr);
            return false;
        }
        if(!receiver)return false;
        std::fputs("Qt owner task queue post failed; using owner meta fallback\n",stderr);
        const bool queued=QMetaObject::invokeMethod(receiver,[task=std::move(task)]{
            try {task();}
            catch (...) {std::fputs("Qt owner task failed\n",stderr);}
        },Qt::QueuedConnection);
        if(!queued) std::fputs("Qt owner task delivery failed\n",stderr);
        return queued;
    };
    const std::weak_ptr<Signal> weak = m_signal;
    m_queueUpdates = [weak,post] {
        const auto signal = weak.lock();
        if (!signal || signal->isStopped.load() || signal->isQueued.exchange(true)) return;
        const bool posted = post([weak] {
            const auto signal = weak.lock();
            if (!signal || signal->isStopped.load()) return;
            // 在消费前清门铃；本轮更新期间的新通知可再次排队。
            signal->isQueued.store(false);
            signal->owner->SendUpdates();
        });
        if (!posted) {
            signal->isQueued.store(false);
            std::fputs("Qt Host work event delivery failed\n", stderr);
        }
    };
    config.onWorkAvailable = m_queueUpdates;
}
void QtHostPump::SetSession(const std::shared_ptr<VtkAppHostSession>& session) { m_session = session; }
void QtHostPump::SendUpdates()
{
    const auto session = m_session.lock();
    if (!session || m_signal->isStopped.load()) return;
    if(onPhaseStarting)onPhaseStarting("Host.Update");
    const bool isTimingOn = GetInteractionTimingOn();
    const std::uint64_t updateStartUs = isTimingOn ? GetSteadyNowUs() : 0;
    QElapsedTimer clock; clock.start();
    const auto update = HostInternal::UpdateFrame(*session);
    if (onTiming) onTiming("Host.Update", clock.nsecsElapsed());
    if (isTimingOn) {
        const std::uint64_t updateEndUs = GetSteadyNowUs();
        int interactingMask = 0;
        int bit = 1;
        for (const auto& view : session->GetRenderViewStates()) {
            const auto scene = session->GetSceneViewState({view.id});
            if (scene && scene->presentation && scene->presentation->isInteracting) {
                interactingMask |= bit;
            }
            bit <<= 1;
        }
        std::cout << "RT_UPDATE t_start_us=" << updateStartUs
                  << " t_end_us=" << updateEndUs
                  << " wall_us=" << (updateEndUs - updateStartUs)
                  << " status=" << static_cast<int>(update.status)
                  << " dirty_views=" << update.renderViewIds.size()
                  << " interacting=" << interactingMask << '\n';
    }
    ++m_updateCount;
    if (update.status == HostInternal::UpdateStatus::Failed) {
        ++m_updateFailures; ++m_pendingUpdateFailures;
        QJsonArray views; QString first; bool different = false;
        for (const auto& view : session->GetRenderViewStates()) {
            const auto binding = GetRefText(view.dataRevision) + ":" + QString::number(view.bindingRevision);
            if (first.isEmpty()) first = binding; else different = different || first != binding;
            views.append(QJsonObject{{"id", QString::fromStdString(view.id)}, {"dataRevision", GetRefText(view.dataRevision)}, {"bindingRevision", QString::number(view.bindingRevision)}});
        }
        const QJsonObject sample{{"sceneEpoch", QString::number(update.sceneEpoch)}, {"differentViewInputs", different}, {"views", views}};
        if (m_failureSamples.isEmpty() || m_failureSamples.last() != sample) {
            if (m_failureSamples.size() == 8) m_failureSamples.removeFirst();
            m_failureSamples.append(sample);
        }
        if (m_pendingUpdateFailures == 1 && onError) onError(different ? "Host 更新失败：视图输入版本尚未一致，等待后续工作事件。" : "Host 更新失败；诊断已记录，等待后续工作或窗口事件。");
    } else if (update.status == HostInternal::UpdateStatus::Completed && m_pendingUpdateFailures) {
        if (onError) onError(QString("Host 更新已恢复；此前连续 %1 次未提交，诊断保留在测试记录中。").arg(m_pendingUpdateFailures));
        m_pendingUpdateFailures = 0;
    }
    for (const auto& id : update.renderViewIds) m_pending.insert(id);
    if (onUpdated) onUpdated();
    SetVisible();
}
void QtHostPump::SetVisible()
{
    if (m_signal->isStopped.load() || m_renderTimer.isActive() || m_renderQueued) return;
    for (const auto& id : m_pending) if (getVisible && getVisible(id)) {
        m_renderQueued = true;
        QMetaObject::invokeMethod(this, [this] { m_renderQueued = false; SendRender(); }, Qt::QueuedConnection);
        break;
    }
}
void QtHostPump::SendRender()
{
    const auto session = m_session.lock();
    if (!session || m_signal->isStopped.load()) return;
    const auto now = std::chrono::steady_clock::now();
    // 相机/控件交互期间不额外压帧：静止 33 ms 节流会把有效帧率压到约 21 fps，
    // 即使用户输入更快也看不到更流畅的画面。交互结束后恢复静止节流。
    const auto getIsViewInteracting = [this, &session] {
        for (const auto& id : m_pending) {
            const auto scene = session->GetSceneViewState({id});
            if (scene && scene->presentation && scene->presentation->isInteracting) return true;
        }
        return false;
    };
    const bool isViewInteracting = getIsViewInteracting();
    if (!isViewInteracting && now < m_nextFrame) {
        m_renderTimer.start(static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(m_nextFrame - now).count()) + 1);
        return;
    }
    // 上一帧被 Host 判为 Deferred 时，先把最新标脏并入帧阶段再绘制，避免连续输入下
    // 永远赶在阶段提交之后、画面长时间不刷新。正常帧不额外收口，避免每帧重复做
    // 一次可能很重的 SendUpdates（整卷交互开始时可到数百毫秒）。
    if (m_isRenderDeferred) SendUpdates();
    HostInternal::RenderRequest request;
    for (const auto& id : m_pending) if (getVisible && getVisible(id)) request.viewIds.push_back(id);
    if (request.viewIds.empty()) return;
    if(onPhaseStarting)onPhaseStarting("Host.Render");
    const bool isTimingOn = GetInteractionTimingOn();
    static std::uint64_t s_lastFrameEndUs = 0;
    const std::uint64_t frameStartUs = isTimingOn ? GetSteadyNowUs() : 0;
    QElapsedTimer clock; clock.start();
    const auto result = HostInternal::RenderFrame(*session, request);
    const auto renderDurationUs = static_cast<std::uint64_t>(clock.nsecsElapsed() / 1000);
    m_lastRenderDurationUs = renderDurationUs;
    if (onTiming) onTiming("Host.Render", clock.nsecsElapsed());
    if (isTimingOn) {
        const std::uint64_t frameEndUs = GetSteadyNowUs();
        std::cout << "RT_FRAME t_start_us=" << frameStartUs
                  << " t_end_us=" << frameEndUs
                  << " wall_us=" << (frameEndUs - frameStartUs)
                  << " gap_us=" << (s_lastFrameEndUs ? frameStartUs - s_lastFrameEndUs : 0);
        for (const auto& view : result.views) {
            std::cout << " " << view.viewId << ':' << static_cast<int>(view.status);
        }
        std::cout << '\n';
        s_lastFrameEndUs = frameEndUs;
    }
    ++m_renderCount;
    m_isRenderDeferred = result.status == HostInternal::RenderStatus::Deferred;
    // 交互期不排下一帧间隔；静止期从绘制返回时刻重新计 33 ms，避免长帧后连续无间隔重绘。
    m_nextFrame = std::chrono::steady_clock::now()
        + (isViewInteracting ? std::chrono::milliseconds(0) : std::chrono::milliseconds(33));
    bool wasRendered = false;
    // One frame-level metric; per-view duplication would multiply the same
    // wall time by the number of visible views.
    if (onTiming && std::any_of(result.views.begin(), result.views.end(),
            [](const auto& view) { return view.status == HostInternal::RenderStatus::Rendered; }))
        onTiming("Render.frame", static_cast<qint64>(renderDurationUs) * 1000);
    for (const auto& view : result.views) {
        if (view.status == HostInternal::RenderStatus::Rendered && onViewRendered) onViewRendered(view);
        wasRendered = wasRendered || view.status == HostInternal::RenderStatus::Rendered;
        if (view.status == HostInternal::RenderStatus::Rendered || view.status == HostInternal::RenderStatus::Unchanged)
            m_pending.erase(view.viewId);
        else if (view.status == HostInternal::RenderStatus::Failed && onError) onError("视图绘制失败：" + QString::fromStdString(view.viewId) + "，保留绘制需求等待后续事件。");
    }
    // GPU effect 在绘制结束后才可提交；由本次真实绘制事件安排一次 owner 更新，空闲不续约。
    if (wasRendered && m_queueUpdates) m_queueUpdates();
    if (onRendered) onRendered();
    // Deferred 等待后续工作/窗口恢复通知，避免持续重试造成空闲自激。
}
void QtHostPump::Stop()
{
    m_signal->isStopped.store(true);
    m_renderTimer.stop();
    m_session.reset();
}
QJsonObject QtHostPump::GetDiagnostics() const
{
    return {{"updateFailures", QString::number(m_updateFailures)}, {"pendingUpdateFailures", QString::number(m_pendingUpdateFailures)}, {"samples", m_failureSamples}};
}
}
