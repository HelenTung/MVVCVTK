#include "Host/HostFrameCoordinator.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <limits>
#include <utility>

namespace {

// 诊断计时：MVVCVTK_INTERACTION_TIMING 置位时输出 STAGE_APP，未置位零开销。
class StageTiming final {
public:
    explicit StageTiming(const char* name) : m_name(name)
    {
        static const bool enabled = [] {
            char* value = nullptr;
            std::size_t size = 0;
            const bool isSet = _dupenv_s(&value, &size, "MVVCVTK_INTERACTION_TIMING") == 0 && value != nullptr;
            std::free(value);
            return isSet;
        }();
        m_enabled = enabled;
        if (m_enabled) m_start = std::chrono::steady_clock::now();
    }
    ~StageTiming()
    {
        if (!m_enabled) return;
        const auto elapsed = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - m_start).count();
        std::cout << "STAGE_APP name=" << m_name << " ms=" << elapsed << std::endl;
    }
    StageTiming(const StageTiming&) = delete;
    StageTiming& operator=(const StageTiming&) = delete;
private:
    const char* m_name;
    bool m_enabled = false;
    std::chrono::steady_clock::time_point m_start{};
};

bool GetPriorityValid(const FeatureScenePriority priority) noexcept
{
    switch (priority) {
    case FeatureScenePriority::Scene:
    case FeatureScenePriority::Overlay:
    case FeatureScenePriority::Refinement:
        return true;
    }
    return false;
}

bool GetScopeValid(const FeatureSceneScope scope) noexcept
{
    switch (scope) {
    case FeatureSceneScope::RequiredAllViews:
    case FeatureSceneScope::TargetViewOnly:
    case FeatureSceneScope::BestEffort:
        return true;
    }
    return false;
}

bool GetIntentSame(
    const HostFrameIntent& left,
    const HostFrameIntent& right) noexcept
{
    return left.featureId == right.featureId
        && left.attachmentId == right.attachmentId
        && left.delta.hasDisplayUpdate == right.delta.hasDisplayUpdate
        && left.delta.priority == right.delta.priority
        && left.delta.scope == right.delta.scope
        && left.delta.viewIds == right.delta.viewIds;
}

// inbox 已经被 swap 到 owner-thread vector 后，不能再通过临时容器合并；
// 否则分配失败会析构已移出的 intent。这里用稳定、原地的小规模排序与压缩，
// 保证 freeze 后的所有权始终留在调用方，直到 commit/unchanged 明确消费。
void NormalizeIntents(std::vector<HostFrameIntent>& intents) noexcept
{
    for (std::size_t index = 1; index < intents.size(); ++index) {
        auto value = std::move(intents[index]);
        std::size_t insert = index;
        while (insert > 0
            && static_cast<std::uint8_t>(
                intents[insert - 1].delta.priority)
                > static_cast<std::uint8_t>(value.delta.priority)) {
            intents[insert] = std::move(intents[insert - 1]);
            --insert;
        }
        intents[insert] = std::move(value);
    }

    std::size_t mergedSize = 0;
    for (std::size_t input = 0; input < intents.size(); ++input) {
        std::size_t current = 0;
        while (current < mergedSize
            && !GetIntentSame(intents[current], intents[input])) {
            ++current;
        }
        if (current == mergedSize) {
            if (mergedSize != input) {
                intents[mergedSize] = std::move(intents[input]);
            }
            ++mergedSize;
        }
        else if (intents[input].delta.requestId
            >= intents[current].delta.requestId) {
            intents[current] = std::move(intents[input]);
        }
    }
    intents.resize(mergedSize);
}

class FlushGuard final {
public:
    FlushGuard(bool& isFlushing,
        const std::function<void()>& sendReady) noexcept
        : m_isFlushing(isFlushing)
        , m_sendReady(sendReady)
    {
        m_isFlushing = true;
    }

    ~FlushGuard()
    {
        try { if (m_sendReady) m_sendReady(); }
        catch (...) {}
        m_isFlushing = false;
    }

    FlushGuard(const FlushGuard&) = delete;
    FlushGuard& operator=(const FlushGuard&) = delete;

private:
    bool& m_isFlushing;
    const std::function<void()>& m_sendReady;
};

} // namespace

HostFrameCoordinator::HostFrameCoordinator(
    const std::uint64_t sessionGeneration,
    Callbacks callbacks)
    : m_sessionGeneration(sessionGeneration)
    , m_ownerThread(std::this_thread::get_id())
    , m_callbacks(std::move(callbacks))
{
}

bool HostFrameCoordinator::Enqueue(
    std::string featureId,
    FeatureSceneDelta delta,
    const std::uint64_t attachmentId,
    std::shared_ptr<const std::atomic<bool>> attachment)
{
    const bool hasStampIdentity = GetDataEntityIdValid(
        delta.inputStamp.dataRevision.entityId);
    const bool hasStampVersion = delta.inputStamp.dataRevision.generation != 0;
    if (featureId.empty() || delta.requestId == 0
        || delta.viewIds.empty()
        || hasStampIdentity != hasStampVersion
        || !GetPriorityValid(delta.priority)
        || !GetScopeValid(delta.scope)
        || (delta.scope == FeatureSceneScope::TargetViewOnly
            && delta.viewIds.size() != 1)) {
        return false;
    }
    for (std::size_t index = 0; index < delta.viewIds.size(); ++index) {
        if (delta.viewIds[index].empty()
            || std::find(
                delta.viewIds.begin(),
                delta.viewIds.begin() + static_cast<std::ptrdiff_t>(index),
                delta.viewIds[index])
                != delta.viewIds.begin()
                    + static_cast<std::ptrdiff_t>(index)) {
            return false;
        }
    }
    // target 是集合语义；先规范化顺序，避免同一组 View 因排列不同绕过
    // latest-request 合并并在同一 epoch 重复置脏。
    std::sort(delta.viewIds.begin(), delta.viewIds.end());

    std::vector<std::string> roles;
    for (const auto& input : delta.inputs) {
        if (input.role.empty() || !GetDataRevisionRefValid(input.source)
            || std::find(roles.begin(), roles.end(), input.role) != roles.end())
            return false;
        roles.push_back(input.role);
    }
    for (const auto& expected : delta.expectations) {
        if (expected.use != DataExpectationUse::Required
            && expected.use != DataExpectationUse::Activation) return false;
        if (expected.expectedTarget && !GetDataRevisionRefValid(*expected.expectedTarget)) return false;
        if (expected.kind == DataExpectationKind::Binding) {
            if (expected.binding.empty()) return false;
        }
        else if (expected.kind == DataExpectationKind::EntityHead) {
            if (!GetDataEntityIdValid(expected.entityId)) return false;
        }
        else return false;
    }
    if (!delta.hasDisplayUpdate && !delta.displays.empty()) return false;
    for (std::size_t index = 0; index < delta.displays.size(); ++index) {
        const auto& display = delta.displays[index];
        if (display.featureId != featureId || display.localId.empty()
            || display.operation.featureId != featureId
            || display.operation.attachmentId != attachmentId
            || display.operation.requestId == 0
            || !GetDataRevisionRefValid(display.data)
            || !std::binary_search(delta.viewIds.begin(), delta.viewIds.end(), display.viewId))
            return false;
        for (std::size_t previous = 0; previous < index; ++previous) {
            if (delta.displays[previous].viewId == display.viewId
                && delta.displays[previous].localId == display.localId) return false;
        }
    }

    HostFrameIntent intent;
    intent.featureId = std::move(featureId);
    intent.delta = std::move(delta);
    intent.sessionGeneration = m_sessionGeneration;
    intent.attachmentId = attachmentId;
    intent.attachment = std::move(attachment);

    try {
        const std::lock_guard<std::mutex> lock(m_intentMutex);
        if (m_isStopped.load(std::memory_order_acquire)
            || (intent.attachment && !intent.attachment->load())) return false;
        // 与 commit 后的 pending epoch 晋级使用同一把锁，消除“先读旧 epoch、
        // commit 晋级完成后才入队”的 TOCTOU 窗口。
        intent.baseSceneEpoch =
            m_sceneEpoch.load(std::memory_order_acquire);
        m_pendingIntents.push_back(std::move(intent));
    }
    catch (...) {
        return false;
    }
    return true;
}

void HostFrameCoordinator::FreezeIntents(
    std::vector<HostFrameIntent>& intents)
{
    {
        const std::lock_guard<std::mutex> lock(m_intentMutex);
        if (!m_retryIntents.empty()) {
            // 只用较新的同目标请求纠正旧依赖；无关新请求仍留给下一个 batch。
            std::size_t retained = 0;
            for (std::size_t index = 0; index < m_pendingIntents.size(); ++index) {
                auto& pending = m_pendingIntents[index];
                const auto previous = std::find_if(m_retryIntents.begin(), m_retryIntents.end(),
                    [&](const auto& retry) { return GetIntentSame(retry, pending); });
                if (previous != m_retryIntents.end()) {
                    if (pending.delta.requestId >= previous->delta.requestId) *previous = std::move(pending);
                }
                else {
                    if (retained != index) m_pendingIntents[retained] = std::move(pending);
                    ++retained;
                }
            }
            m_pendingIntents.resize(retained);
            intents.swap(m_retryIntents);
        }
        else {
            intents.swap(m_pendingIntents);
        }
    }
    NormalizeIntents(intents);
}

HostFrameCoordinator::FlushStatus
HostFrameCoordinator::FlushOnOwnerTick(const bool isFeatureTick)
{
    return SendFrame(isFeatureTick, true);
}

HostFrameCoordinator::FlushStatus HostFrameCoordinator::SendUpdates()
{
    return SendFrame(true, false);
}

HostFrameCoordinator::FlushStatus HostFrameCoordinator::SendFrame(
    const bool isFeatureTick, const bool isRenderEnabled)
{
    if (m_isStopped.load(std::memory_order_acquire)) {
        return FlushStatus::Stopped;
    }
    if (m_ownerThread != std::this_thread::get_id()
        || !GetCallbacksValid()) {
        return FlushStatus::Failed;
    }
    if (m_isFlushing) return FlushStatus::Deferred;
    FlushGuard guard(m_isFlushing, m_callbacks.sendReadyCompletions);
    std::vector<HostFrameIntent> intents;
    bool restoreIntents = false;
    bool committedThisFrame = false;

    try {
        // 业务更新持续消费；旧展示回调仍等待全部相关 View 的绘制完成。
        m_frameCompletes.splice(m_frameCompletes.end(), m_pendingCompletes);
        bool isCollected = false;
        { StageTiming timing("SendFrame.collectUpdates"); isCollected = m_callbacks.collectUpdates(); }
        if (!isCollected) {
            ClearStage();
            SendDisplayCompletions(false);
            return FlushStatus::Failed;
        }
        if (m_isStopped.load(std::memory_order_acquire))
            return FlushStatus::Stopped;
        if (isFeatureTick) { StageTiming timing("SendFrame.sendFeatureTicks"); m_callbacks.sendFeatureTicks(); }
        if (m_isStopped.load(std::memory_order_acquire))
            return FlushStatus::Stopped;
        // 从这一点起，任一 commit 前失败都必须把同一批 intent 放回 inbox。
        // restoreIntents 在 freeze 前置位，因此 mutex 获取异常也走同一恢复出口。
        restoreIntents = true;
        { StageTiming timing("SendFrame.FreezeIntents"); FreezeIntents(intents); }
        bool isIntentsSet = false;
        { StageTiming timing("SendFrame.setIntents"); isIntentsSet = m_callbacks.setIntents(intents); }
        if (!isIntentsSet) {
            RestoreIntents(std::move(intents));
            restoreIntents = false;
            ClearStage();
            SendDisplayCompletions(false);
            return FlushStatus::Failed;
        }
        if (m_isStopped.load(std::memory_order_acquire))
            return FlushStatus::Stopped;
        bool areFeatureUpdatesApplied = true;
        if (isFeatureTick) {
            StageTiming timing("SendFrame.applyFeatureUpdates");
            areFeatureUpdatesApplied = m_callbacks.applyFeatureUpdates();
        }
        if (!areFeatureUpdatesApplied) {
            RestoreIntents(std::move(intents));
            restoreIntents = false;
            ClearStage();
            SendDisplayCompletions(false);
            return FlushStatus::Failed;
        }

        if (m_isStopped.load(std::memory_order_acquire))
            return FlushStatus::Stopped;
        const auto currentEpoch =
            m_sceneEpoch.load(std::memory_order_acquire);
        if (currentEpoch == std::numeric_limits<std::uint64_t>::max()) {
            RestoreIntents(std::move(intents));
            restoreIntents = false;
            ClearStage();
            return FlushStatus::Failed;
        }
        const auto nextEpoch = currentEpoch + 1;
        HostFrameStageStatus stageStatus = HostFrameStageStatus::Failed;
        { StageTiming timing("SendFrame.buildStage"); stageStatus = m_callbacks.buildStage(nextEpoch); }
        if (m_isStopped.load(std::memory_order_acquire)) {
            ClearStage();
            return FlushStatus::Stopped;
        }
        if (stageStatus == HostFrameStageStatus::Failed
            || stageStatus == HostFrameStageStatus::Deferred) {
            RestoreIntents(std::move(intents));
            restoreIntents = false;
            ClearStage();
            SendDisplayCompletions(false);
            return stageStatus == HostFrameStageStatus::Deferred
                ? FlushStatus::Deferred : FlushStatus::Failed;
        }
        if (stageStatus == HostFrameStageStatus::Unchanged) {
            restoreIntents = false;
            bool isRenderPending = false;
            if (isRenderEnabled) {
                StageTiming timing("SendFrame.getRenderPending");
                isRenderPending = m_hasPendingCompletion || m_callbacks.getRenderPending();
            }
            if (isRenderEnabled && isRenderPending) {
                bool isSent = false;
                { StageTiming timing("SendFrame.sendRender"); isSent = m_callbacks.sendRender(currentEpoch); }
                if (!isSent) {
                    SendDisplayCompletions(false);
                    return FlushStatus::RenderPending;
                }
            }
            m_hasPendingCompletion = false;
            { StageTiming timing("SendFrame.completions"); SendCompletions(); }
            return m_isStopped.load(std::memory_order_acquire)
                ? FlushStatus::Stopped : FlushStatus::Completed;
        }

        // setCommit 的目标实现必须 noexcept；全量 stage 已完成，之后不再回滚。
        { StageTiming timing("SendFrame.commit"); m_callbacks.setCommit(nextEpoch); }
        committedThisFrame = true;
        restoreIntents = false;
        m_sceneEpoch.store(nextEpoch, std::memory_order_release);
        AdvancePendingBaseEpoch(currentEpoch, nextEpoch);
        if (!isRenderEnabled) {
            { StageTiming timing("SendFrame.completions"); SendCompletions(); }
            return m_isStopped.load(std::memory_order_acquire)
                ? FlushStatus::Stopped : FlushStatus::Completed;
        }
        m_hasPendingCompletion = true;
        bool isRendered = false;
        { StageTiming timing("SendFrame.sendRender"); isRendered = m_callbacks.sendRender(nextEpoch); }
        if (m_isStopped.load(std::memory_order_acquire)) return FlushStatus::Stopped;
        if (!isRendered) {
            SendDisplayCompletions(false);
            return FlushStatus::RenderPending;
        }
        { StageTiming timing("SendFrame.completions"); SendCompletions(); }
        m_hasPendingCompletion = false;
        return FlushStatus::Completed;
    }
    catch (...) {
        if (m_isStopped.load(std::memory_order_acquire)) return FlushStatus::Stopped;
        SendDisplayCompletions(false);
        // 若 epoch 已发布，异常属于 Render/notification 之后的失败，不能回滚。
        if (committedThisFrame) return FlushStatus::RenderPending;
        if (restoreIntents) RestoreIntents(std::move(intents));
        ClearStage();
        return FlushStatus::Failed;
    }
}

void HostFrameCoordinator::AdvancePendingBaseEpoch(
    const std::uint64_t currentEpoch,
    const std::uint64_t nextEpoch) noexcept
{
    try {
        const std::lock_guard<std::mutex> lock(m_intentMutex);
        for (auto& intent : m_pendingIntents) {
            if (intent.sessionGeneration == m_sessionGeneration
                && intent.baseSceneEpoch == currentEpoch) {
                intent.baseSceneEpoch = nextEpoch;
            }
        }
    }
    catch (...) {
    }
}

void HostFrameCoordinator::RestoreIntents(
    std::vector<HostFrameIntent> intents) noexcept
{
    if (intents.empty()
        || m_isStopped.load(std::memory_order_acquire)) {
        return;
    }
    try {
        const std::lock_guard<std::mutex> lock(m_intentMutex);
        if (m_isStopped.load(std::memory_order_acquire)) return;
        if (m_retryIntents.empty()) {
            m_retryIntents.swap(intents);
        }
        else {
            // 只有同一 flush 重复恢复才可能到达这里。保留已经登记的
            // retry batch；调用方本轮不会触发该分支。
            m_pendingIntents.insert(
                m_pendingIntents.begin(),
                std::make_move_iterator(intents.begin()),
                std::make_move_iterator(intents.end()));
        }
    }
    catch (...) {
    }
}

void HostFrameCoordinator::Stop() noexcept
{
    m_isStopped.store(true, std::memory_order_release);
    try {
        const std::lock_guard<std::mutex> lock(m_intentMutex);
        m_retryIntents.clear();
        m_pendingIntents.clear();
    }
    catch (...) {
    }
    if (m_ownerThread == std::this_thread::get_id()) {
        m_hasPendingCompletion = false;
        ClearStage();
        m_frameCompletes.splice(m_frameCompletes.end(), m_pendingCompletes);
        SendDisplayCompletions();
    }
}

std::uint64_t HostFrameCoordinator::GetCommittedEpoch() const noexcept
{
    return m_sceneEpoch.load(std::memory_order_acquire);
}

std::uint64_t HostFrameCoordinator::GetSessionGeneration() const noexcept
{
    return m_sessionGeneration;
}

void HostFrameCoordinator::SendCompletions() noexcept
{
    // Unchanged 只复用已有场景证据：原生模式完成绘制，HostDriven 完成提交。
    // 从未提交的初始状态不能完成展示请求；明确失败的条目仍独立收口.
    SendDisplayCompletions(m_sceneEpoch.load(std::memory_order_acquire) != 0);
    try {
        m_callbacks.sendCompletions();
    }
    catch (...) {
    }
}

bool HostFrameCoordinator::SendDisplayComplete(
    std::function<std::optional<bool>()> getApplied,
    std::function<void(bool)> onComplete)
{
    constexpr std::size_t completionLimit = 1024;
    if (m_ownerThread != std::this_thread::get_id()
        || m_isStopped.load(std::memory_order_acquire)
        || !getApplied || !onComplete
        || m_completeCount >= completionLimit) {
        return false;
    }
    try {
        m_pendingCompletes.push_back({
            std::move(getApplied), std::move(onComplete), std::nullopt });
        ++m_completeCount;
        return true;
    }
    catch (...) { return false; }
}

void HostFrameCoordinator::SendDisplayCompletions(const bool isRendered) noexcept
{
    std::list<CompleteEntry> completes;
    completes.splice(completes.end(), m_frameCompletes);
    // 先冻结本帧全部判定，再调用用户代码；前一个 callback 改变 View
    // 不能反向改变后一个请求已经取得的完成证据。
    for (auto& entry : completes) {
        try {
            entry.result = m_isStopped.load(std::memory_order_acquire)
                ? std::optional<bool>{ false } : entry.getApplied();
        }
        catch (...) { entry.result = false; }
    }
    while (!completes.empty()) {
        auto current = completes.begin();
        const bool isStopped = m_isStopped.load(std::memory_order_acquire);
        if (!isStopped && (!current->result.has_value()
            || (!isRendered && *current->result))) {
            auto& pending = isRendered ? m_pendingCompletes : m_frameCompletes;
            pending.splice(pending.end(), completes, current);
            continue;
        }
        auto callback = std::move(current->onComplete);
        const bool isSucceeded = !isStopped && current->result.value_or(false);
        completes.erase(current);
        --m_completeCount;
        try { callback(isSucceeded); }
        catch (...) {}
    }
}

void HostFrameCoordinator::ClearStage() noexcept
{
    try {
        if (m_callbacks.clearStage) m_callbacks.clearStage();
    }
    catch (...) {
    }
}

bool HostFrameCoordinator::GetCallbacksValid() const noexcept
{
    return m_sessionGeneration != 0
        && static_cast<bool>(m_callbacks.collectUpdates)
        && static_cast<bool>(m_callbacks.sendFeatureTicks)
        && static_cast<bool>(m_callbacks.setIntents)
        && static_cast<bool>(m_callbacks.applyFeatureUpdates)
        && static_cast<bool>(m_callbacks.buildStage)
        && static_cast<bool>(m_callbacks.setCommit)
        && static_cast<bool>(m_callbacks.sendRender)
        && static_cast<bool>(m_callbacks.getRenderPending)
        && static_cast<bool>(m_callbacks.sendCompletions);
}
