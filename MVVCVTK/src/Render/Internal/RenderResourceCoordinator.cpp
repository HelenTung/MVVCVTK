#include "Render/Internal/RenderResourceCoordinator.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "Data/DataService.h"
#include "Data/Internal/DataResourceUse.h"
#include "Render/Internal/IsoSurfaceProductBuilder.h"
#include "Render/Internal/VolumeLodProductBuilder.h"

#include <atomic>
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>
#include <variant>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

struct RenderChannelState;

std::uint64_t GetDefaultCpuBudgetBytes() noexcept
{
#if defined(_WIN32)
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status) != 0) {
        constexpr long double sessionMemoryFraction = 0.25L;
        const long double bytes =
            static_cast<long double>(status.ullAvailPhys)
            * sessionMemoryFraction;
        if (bytes >= 1.0L
            && bytes < static_cast<long double>(
                (std::numeric_limits<std::uint64_t>::max)())) {
            return static_cast<std::uint64_t>(bytes);
        }
    }
#endif
    return (std::numeric_limits<std::uint64_t>::max)();
}

struct VolumeCacheEntry final {
    VolumeLodKey key;
    std::shared_ptr<const VolumeLodProduct> product;
    std::uint64_t bytes = 0;
    std::uint64_t lastUse = 0;
};

struct IsoCacheEntry final {
    IsoSurfaceKey key;
    std::shared_ptr<const IsoSurfaceProduct> product;
    std::uint64_t bytes = 0;
    std::uint64_t lastUse = 0;
};

struct GpuReservation final {
    const void* ownerIdentity = nullptr;
    std::uint64_t bytes = 0;
};

struct GpuContextEntry final {
    const void* contextIdentity = nullptr;
    std::uint64_t budgetBytes = 0;
    std::vector<GpuReservation> reservations;
};

struct RenderProductLease final {
    std::weak_ptr<const void> owner;
    const void* identity = nullptr;
    std::uint64_t bytes = 0;
    std::weak_ptr<const IsoSurfaceProduct> isoProduct;
};

struct RenderRunningTask final {
    std::shared_ptr<RenderChannelState> channel;
    std::shared_ptr<std::atomic<bool>> isCancelled;
    std::uint64_t requestRevision = 0;
    std::uint64_t accountedBytes = 0;
    std::uint64_t retainedBytes = 0;
    const void* productIdentity = nullptr;
};

struct SharedProductWaiter final {
    std::weak_ptr<RenderChannelState> channel;
    std::uint64_t revision = 0;
    std::function<void(std::shared_ptr<const void>, RenderProductFailure, const std::string&, std::uint64_t)> onComplete;
    bool GetIsCurrent() const;
};
struct SharedProductBuild final {
    std::variant<VolumeLodKey, IsoSurfaceKey> key;
    std::shared_ptr<RenderTaskChannel> execution;
    std::vector<SharedProductWaiter> waiters;
};

struct RenderCoordinatorState final {
    explicit RenderCoordinatorState(RenderLaneStart start)
        : onTaskStart(std::move(start))
    {
    }

    mutable std::mutex mutex;
    std::condition_variable stopped;
    RenderLaneStart onTaskStart;
    std::weak_ptr<AbstractDataManager> data;
    bool hasDataSource = false;
    DataObserverId dataObserver = 0;
    std::vector<std::weak_ptr<RenderChannelState>> channels;
    std::deque<std::weak_ptr<RenderChannelState>> readyChannels;
    std::optional<RenderRunningTask> running;
    std::vector<VolumeCacheEntry> volumeCache;
    std::vector<IsoCacheEntry> isoCache;
    std::vector<RenderProductLease> productLeases;
    std::vector<GpuContextEntry> gpuContexts;
    std::uint64_t cacheUseStamp = 0;
    std::uint64_t productBuildCount = 0;
    std::uint64_t joinedBuildCount = 0;
    std::uint64_t scalarResampleBuildCount = 0;
    std::vector<std::shared_ptr<SharedProductBuild>> builds;
    std::uint64_t topologyRevision = 0;
    std::uint64_t cpuBudgetBytes = GetDefaultCpuBudgetBytes();
    bool isCpuBudgetEnforced = false;
    bool isAccepting = true;
    bool isStopping = false;
};

std::uint64_t GetDoubleBits(const double value) noexcept
{
    static_assert(sizeof(double) == sizeof(std::uint64_t));
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

std::uint64_t GetProductBytes(const VolumeLodProduct& product) noexcept
{ return product.actualBytes; }

std::uint64_t GetProductBytes(const IsoSurfaceProduct& product) noexcept
{ return product.GetActualBytes(); }

bool GetVolumeKeyEqual(
    const VolumeLodKey& left,
    const VolumeLodKey& right) noexcept
{
    return left.inputStamp == right.inputStamp
        && left.inputIdentity == right.inputIdentity
        && left.maskIdentity == right.maskIdentity
        && left.inputMTime == right.inputMTime
        && left.inputScalarMTime == right.inputScalarMTime
        && left.maskMTime == right.maskMTime
        && left.maskScalarMTime == right.maskScalarMTime
        && left.outputDimensions == right.outputDimensions
        && GetDoubleBits(left.denoiseThreshold)
            == GetDoubleBits(right.denoiseThreshold)
        && left.isDenoiseOn == right.isDenoiseOn;
}

bool GetIsoKeyEqual(
    const IsoSurfaceKey& left,
    const IsoSurfaceKey& right) noexcept
{
    return left.inputStamp == right.inputStamp
        && left.inputIdentity == right.inputIdentity
        && left.maskIdentity == right.maskIdentity
        && left.inputMTime == right.inputMTime
        && left.inputScalarMTime == right.inputScalarMTime
        && left.maskMTime == right.maskMTime
        && left.maskScalarMTime == right.maskScalarMTime
        && left.outputDimensions == right.outputDimensions
        && GetDoubleBits(left.isoValue) == GetDoubleBits(right.isoValue);
}

struct RenderChannelState final {
    RenderProductKind productKind = RenderProductKind::VolumeLod;
    RenderTransitionState transition;
    std::optional<RenderTaskRequest> pending;
    std::uint64_t activeBytes = 0;
    const void* activeProductIdentity = nullptr;
    std::uint64_t retiringRevision = 0;
    std::uint64_t retiringBytes = 0;
    const void* retiringProductIdentity = nullptr;
    std::uint64_t runningRevision = 0;
    const void* candidateIdentity = nullptr;
    bool isQueued = false;
    bool isStopped = false;
};

std::uint64_t GetRegisteredProductBytesLocked(const RenderCoordinatorState& state,
    const void* identity, const std::uint64_t requestedBytes)
{
    const auto lease = std::find_if(state.productLeases.begin(), state.productLeases.end(),
        [identity](const auto& item) {return item.identity == identity && !item.owner.expired();});
    if (lease != state.productLeases.end()) {
        auto bytes = std::min(requestedBytes, lease->bytes);
        if (const auto isoProduct = lease->isoProduct.lock()) {
            bytes = std::min(bytes, isoProduct->GetActualBytes());
        }
        return bytes;
    }
    const auto cachedIso = std::find_if(state.isoCache.begin(), state.isoCache.end(),
        [identity](const auto& entry) {
            return entry.product && entry.product.get() == identity;
        });
    return cachedIso == state.isoCache.end()
        ? requestedBytes
        : std::min(requestedBytes, cachedIso->product->GetActualBytes());
}

std::uint64_t GetCacheBytesLocked(const RenderCoordinatorState& state) noexcept
{
    std::uint64_t total = 0;
    const auto add = [&total](const std::uint64_t bytes) {
        const auto maximum = (std::numeric_limits<std::uint64_t>::max)();
        total = bytes > maximum - total ? maximum : total + bytes;
    };
    for (const auto& entry : state.volumeCache) add(entry.bytes);
    for (const auto& entry : state.isoCache) {
        if (entry.product) add(entry.product->GetActualBytes());
    }
    return total;
}

bool GetSumValid(
    const std::uint64_t left,
    const std::uint64_t right,
    std::uint64_t& result) noexcept
{
    if (right > (std::numeric_limits<std::uint64_t>::max)() - left) {
        return false;
    }
    result = left + right;
    return true;
}

RenderResourceState GetResourceStateLocked(
    const RenderCoordinatorState& state)
{
    RenderResourceState result;
    result.cpuBudgetBytes = state.cpuBudgetBytes;
    result.isCpuBudgetEnforced = state.isCpuBudgetEnforced;
    result.productBuildCount = state.productBuildCount;
    result.joinedBuildCount = state.joinedBuildCount;
    result.scalarResampleBuildCount = state.scalarResampleBuildCount;
    struct ActiveAllocation final {
        const void* identity = nullptr;
        std::uint64_t bytes = 0;
    };
    std::vector<ActiveAllocation> activeAllocations;
    const auto addBytes = [](std::uint64_t& total, const std::uint64_t bytes) {
        if (bytes
            <= (std::numeric_limits<std::uint64_t>::max)() - total) {
            total += bytes;
        }
        else {
            total = (std::numeric_limits<std::uint64_t>::max)();
        }
    };
    const auto addActive = [&state, &result, &activeAllocations, &addBytes](
        const void* identity,
        const std::uint64_t bytes) {
        const auto resolvedBytes = GetRegisteredProductBytesLocked(
            state, identity, bytes);
        if (resolvedBytes == 0) return;
        if (!identity) {
            addBytes(result.activeBytes, resolvedBytes);
            return;
        }
        const auto existing = std::find_if(
            activeAllocations.begin(), activeAllocations.end(),
            [identity](const ActiveAllocation& allocation) {
                return allocation.identity == identity;
            });
        if (existing == activeAllocations.end()) {
            activeAllocations.push_back({ identity, resolvedBytes });
            addBytes(result.activeBytes, resolvedBytes);
            return;
        }
        if (resolvedBytes > existing->bytes) {
            addBytes(result.activeBytes, resolvedBytes - existing->bytes);
            existing->bytes = resolvedBytes;
        }
    };
    for (const auto& weakChannel : state.channels) {
        const auto channel = weakChannel.lock();
        if (!channel) continue;
        addActive(channel->activeProductIdentity, channel->activeBytes);
        addActive(
            channel->retiringProductIdentity, channel->retiringBytes);
    }
    const auto addCacheBytes = [&result](const std::uint64_t bytes) {
        if (bytes
            <= (std::numeric_limits<std::uint64_t>::max)()
                - result.cacheBytes) {
            result.cacheBytes += bytes;
        }
        else {
            result.cacheBytes =
                (std::numeric_limits<std::uint64_t>::max)();
        }
    };
    for (const auto& entry : state.volumeCache) {
        const bool isActive = entry.product
            && std::any_of(
                activeAllocations.begin(), activeAllocations.end(),
                [&entry](const ActiveAllocation& allocation) {
                    return allocation.identity == entry.product.get();
                });
        if (entry.product && !isActive) {
            addCacheBytes(entry.bytes);
        }
    }
    for (const auto& entry : state.isoCache) {
        const bool isActive = entry.product
            && std::any_of(
                activeAllocations.begin(), activeAllocations.end(),
                [&entry](const ActiveAllocation& allocation) {
                    return allocation.identity == entry.product.get();
                });
        if (entry.product && !isActive) {
            addCacheBytes(entry.product->GetActualBytes());
        }
    }
    // 迟到/取消的 mailbox 仍可能持有完整产品；弱 allocation 记录只在最后读者退出后失效。
    for (const auto& lease : state.productLeases) {
        if (lease.owner.expired()) continue;
        const auto* identity = lease.identity;
        const bool isKnown = (state.running && state.running->productIdentity == identity)
            || std::any_of(activeAllocations.begin(), activeAllocations.end(),
                [identity](const auto& item) { return item.identity == identity; })
            || std::any_of(state.volumeCache.begin(), state.volumeCache.end(),
                [identity](const auto& item) { return item.product.get() == identity; })
            || std::any_of(state.isoCache.begin(), state.isoCache.end(),
                [identity](const auto& item) { return item.product.get() == identity; });
        if (!isKnown) {
            addBytes(result.pendingBytes,
                GetRegisteredProductBytesLocked(state, identity, lease.bytes));
        }
    }
    if (state.running) {
        result.runningBytes = state.running->accountedBytes;
    }
    for (const auto& weakChannel : state.channels) {
        const auto channel = weakChannel.lock();
        if (!channel) continue;
        const std::uint64_t readyBytes =
            channel->transition.status == RenderProductStatus::Ready
                && !channel->candidateIdentity
            ? channel->transition.stats.candidateBytes : 0;
        if (readyBytes
            <= (std::numeric_limits<std::uint64_t>::max)()
                - result.pendingBytes) {
            result.pendingBytes += readyBytes;
        }
        else {
            result.pendingBytes =
                (std::numeric_limits<std::uint64_t>::max)();
        }
    }
    return result;
}

bool GetProductActiveLocked(
    const RenderCoordinatorState& state,
    const void* productIdentity)
{
    if (!productIdentity) return false;
    return std::any_of(
        state.channels.begin(), state.channels.end(),
        [productIdentity](const auto& weakChannel) {
            const auto channel = weakChannel.lock();
            return channel
                && ((channel->activeBytes != 0
                        && channel->activeProductIdentity == productIdentity)
                    || (channel->retiringBytes != 0
                        && channel->retiringProductIdentity
                            == productIdentity));
        });
}

bool GetAdmissionValidLocked(
    const RenderCoordinatorState& state,
    const RenderChannelState* replacedChannel,
    const std::uint64_t candidateBytes) noexcept
{
    if (!state.isCpuBudgetEnforced) return true;
    const auto resources = GetResourceStateLocked(state);
    std::uint64_t total = 0;
    if (!GetSumValid(resources.activeBytes, resources.runningBytes, total)
        || !GetSumValid(total, resources.pendingBytes, total)
        || !GetSumValid(total, resources.cacheBytes, total)) {
        return false;
    }
    if (replacedChannel && !replacedChannel->candidateIdentity
        && replacedChannel->transition.status
            == RenderProductStatus::Ready) {
        const auto replacedBytes =
            replacedChannel->transition.stats.candidateBytes;
        if (replacedBytes > total) return false;
        total -= replacedBytes;
    }
    return candidateBytes <= state.cpuBudgetBytes
        && total <= state.cpuBudgetBytes - candidateBytes;
}

bool GetCpuTotalLocked(
    const RenderCoordinatorState& state,
    std::uint64_t& total) noexcept
{
    const auto resources = GetResourceStateLocked(state);
    total = 0;
    return GetSumValid(resources.activeBytes, resources.runningBytes, total)
        && GetSumValid(total, resources.pendingBytes, total)
        && GetSumValid(total, resources.cacheBytes, total);
}

bool TryMakeCacheSpaceLocked(
    RenderCoordinatorState& state,
    const std::uint64_t addedBytes)
{
    std::uint64_t total = 0;
    if (!GetCpuTotalLocked(state, total)
        || addedBytes > state.cpuBudgetBytes) {
        return false;
    }
    const auto getFits = [&]() {
        return total <= state.cpuBudgetBytes - addedBytes;
    };
    while (!getFits()) {
        bool isVolume = false;
        std::size_t victimIndex = 0;
        std::uint64_t victimStamp =
            (std::numeric_limits<std::uint64_t>::max)();
        bool hasVictim = false;
        // 只有 cache 是唯一 strong owner 时，erase 才会真实释放这笔
        // 已核算内存；active/retiring 另由 product identity 去重，临时
        // caller handle 仍必须阻止“账面驱逐、物理内存未释放”。
        for (std::size_t index = 0;
            index < state.volumeCache.size(); ++index) {
            const auto& entry = state.volumeCache[index];
            if (!entry.product || entry.product.use_count() != 1) continue;
            if (!hasVictim || entry.lastUse < victimStamp) {
                hasVictim = true;
                isVolume = true;
                victimIndex = index;
                victimStamp = entry.lastUse;
            }
        }
        for (std::size_t index = 0;
            index < state.isoCache.size(); ++index) {
            const auto& entry = state.isoCache[index];
            if (!entry.product || entry.product.use_count() != 1) continue;
            if (!hasVictim || entry.lastUse < victimStamp) {
                hasVictim = true;
                isVolume = false;
                victimIndex = index;
                victimStamp = entry.lastUse;
            }
        }
        if (!hasVictim) return false;
        const std::uint64_t removedBytes = isVolume
            ? state.volumeCache[victimIndex].bytes
            : state.isoCache[victimIndex].product->GetActualBytes();
        if (removedBytes > GetCacheBytesLocked(state) || removedBytes > total) {
            return false;
        }
        total -= removedBytes;
        if (isVolume) {
            state.volumeCache.erase(
                state.volumeCache.begin()
                    + static_cast<std::ptrdiff_t>(victimIndex));
        }
        else {
            state.isoCache.erase(
                state.isoCache.begin()
                    + static_cast<std::ptrdiff_t>(victimIndex));
        }
    }
    return true;
}

bool TryEvictOldestVolumeLocked(RenderCoordinatorState& state)
{
    auto victim = state.volumeCache.end();
    for (auto iterator = state.volumeCache.begin();
        iterator != state.volumeCache.end(); ++iterator) {
        // 外部 strong owner 存在时，移除 cache 不会释放产品内存。
        if (!iterator->product || iterator->product.use_count() != 1) {
            continue;
        }
        if (victim == state.volumeCache.end()
            || iterator->lastUse < victim->lastUse) {
            victim = iterator;
        }
    }
    if (victim == state.volumeCache.end()
        || victim->bytes > GetCacheBytesLocked(state)) {
        return false;
    }
    state.volumeCache.erase(victim);
    return true;
}

void SetRequestFailureLocked(
    RenderChannelState& channel,
    const std::uint64_t requestRevision,
    const RenderProductFailure failure,
    const char* message)
{
    if (channel.transition.stats.requestRevision
        != requestRevision) {
        return;
    }
    channel.transition.status = failure == RenderProductFailure::Cancelled
        || failure == RenderProductFailure::Stopping
        ? RenderProductStatus::Cancelled
        : RenderProductStatus::Failed;
    channel.transition.failureReason = failure;
    channel.transition.message = message ? message : "";
    channel.transition.stats.candidateBytes = 0;
}

void SetTaskComplete(
    const std::shared_ptr<RenderCoordinatorState>& state,
    const std::shared_ptr<RenderChannelState>& channel,
    const std::shared_ptr<std::atomic<bool>>& isCancelled,
    const std::uint64_t requestRevision,
    const bool isSucceeded)
{
    std::lock_guard<std::mutex> lock(state->mutex);
    const bool isCurrentRunning = state->running
        && state->running->channel == channel
        && state->running->requestRevision == requestRevision
        && state->running->isCancelled == isCancelled;
    if (!isCurrentRunning) return;

    const bool isStopped = state->isStopping
        || channel->isStopped
        || isCancelled->load(std::memory_order_acquire);
    if (channel->transition.stats.requestRevision
        == requestRevision) {
        if (isStopped) {
            if (channel->transition.failureReason
                != RenderProductFailure::ResourceRejected) {
                SetRequestFailureLocked(
                    *channel,
                    requestRevision,
                    state->isStopping
                        ? RenderProductFailure::Stopping
                        : RenderProductFailure::Cancelled,
                    state->isStopping
                        ? "The render coordinator is stopping."
                        : "The render product request was replaced.");
            }
        }
        else if (!isSucceeded) {
            SetRequestFailureLocked(
                *channel,
                requestRevision,
                RenderProductFailure::BuildFailed,
                "The render product task failed.");
        }
        else {
            channel->transition.status = RenderProductStatus::Ready;
            channel->transition.failureReason = RenderProductFailure::None;
            channel->transition.message.clear();
            channel->transition.stats.candidateBytes =
                state->running->retainedBytes;
        }
    }
    channel->runningRevision = 0;
    state->running.reset();
    state->stopped.notify_all();
}

} // namespace

class RenderTaskToken::Impl final {
public:
    bool SetActualBytes(std::uint64_t actualBytes, bool isRequired) const;
    std::shared_ptr<RenderCoordinatorState> state;
    std::shared_ptr<RenderChannelState> channel;
    std::shared_ptr<std::atomic<bool>> isCancelled;
    TaskStopToken laneToken;
    std::function<bool()> onNeeded;
    std::uint64_t requestRevision = 0;
};

class RenderTaskChannel::Impl final {
public:
    Impl(
        std::shared_ptr<RenderCoordinatorState> coordinator,
        std::shared_ptr<RenderChannelState> taskChannel)
        : state(std::move(coordinator))
        , channel(std::move(taskChannel))
    {
    }

    std::shared_ptr<RenderCoordinatorState> state;
    std::shared_ptr<RenderChannelState> channel;
};

class RenderResourceCoordinator::Impl final {
public:
    template<class Request, class Result, class Builder, class Equal, class Cache>
    static RenderTaskAdmission StartProduct(const std::shared_ptr<RenderCoordinatorState>& state,
        const std::shared_ptr<RenderChannelState>& channel,
        const std::shared_ptr<RenderTaskChannel>& execution, Request request,
        std::function<void(Result, std::uint64_t)> onComplete, Equal onEqual, Cache onCache);

    explicit Impl(RenderLaneStart onTaskStart)
        : state(std::make_shared<RenderCoordinatorState>(
            std::move(onTaskStart)))
    {
    }

    static bool SendTasks(
        const std::shared_ptr<RenderCoordinatorState>& state)
    {
        std::shared_ptr<RenderChannelState> channel;
        RenderTaskRequest request;
        auto isCancelled = std::make_shared<std::atomic<bool>>(false);
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->isStopping || state->running) return true;
            while (!state->readyChannels.empty()) {
                channel = state->readyChannels.front().lock();
                state->readyChannels.pop_front();
                if (!channel) continue;
                channel->isQueued = false;
                if (channel->isStopped || !channel->pending) {
                    channel.reset();
                    continue;
                }
                request = std::move(*channel->pending);
                channel->pending.reset();
                break;
            }
            if (!channel) return true;

            channel->runningRevision = request.requestRevision;
            state->running = RenderRunningTask{
                channel,
                isCancelled,
                request.requestRevision,
                state->isCpuBudgetEnforced ? request.estimatedBytes : 0,
                0
            };
        }

        const std::uint64_t requestRevision = request.requestRevision;
        RenderLaneWork laneWork(
            [coordinator = state,
                taskChannel = channel,
                cancel = isCancelled,
                request = std::move(request)](
                    const TaskStopToken laneToken) mutable {
                auto tokenImpl = std::make_shared<RenderTaskToken::Impl>();
                tokenImpl->state = coordinator;
                tokenImpl->channel = taskChannel;
                tokenImpl->isCancelled = cancel;
                tokenImpl->laneToken = laneToken;
                tokenImpl->onNeeded = request.onNeeded;
                tokenImpl->requestRevision = request.requestRevision;
                RenderTaskToken token(std::move(tokenImpl));

                bool isSucceeded = false;
                if (!token.GetIsStopped()) {
                    try {
                        request.work(token);
                        isSucceeded = !token.GetIsStopped();
                    }
                    catch (...) {
                        isSucceeded = false;
                    }
                }
                // 未释放的 callable 捕获可能含输入或临时 owner；先在锁外销毁，再退役预留。
                if (request.onFinished) request.onFinished();
                request.onFinished = {};
                request.work = {};
                SetTaskComplete(
                    coordinator,
                    taskChannel,
                    cancel,
                    request.requestRevision,
                    isSucceeded);
                return isSucceeded;
            });

        bool isStarted = false;
        try {
            isStarted = state->onTaskStart
                && state->onTaskStart(std::move(laneWork));
        }
        catch (...) {
            isStarted = false;
        }
        if (isStarted) return true;

        {
            std::lock_guard<std::mutex> lock(state->mutex);
            const bool isCurrentRunning = state->running
                && state->running->channel == channel
                && state->running->requestRevision == requestRevision;
            if (isCurrentRunning) {
                channel->runningRevision = 0;
                SetRequestFailureLocked(
                    *channel,
                    requestRevision,
                    RenderProductFailure::TaskRejected,
                    "The render task lane rejected the request.");
                state->running.reset();
                state->stopped.notify_all();
            }
        }
        return false;
    }

    bool SendTasks()
    {
        return SendTasks(state);
    }

    std::shared_ptr<RenderCoordinatorState> state;
};

RenderTaskToken::RenderTaskToken(std::shared_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}

bool RenderTaskToken::GetIsStopped() const noexcept
{
    if (!m_impl) return false;
    if (!m_impl->state || !m_impl->isCancelled) return true;
    if (m_impl->onNeeded && !m_impl->onNeeded()) {
        m_impl->isCancelled->store(true, std::memory_order_release);
        return true;
    }
    if (m_impl->laneToken.GetIsStopped()
        || m_impl->isCancelled->load(std::memory_order_acquire)) {
        return true;
    }
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    return m_impl->state->isStopping
        || !m_impl->channel
        || m_impl->channel->isStopped;
}

bool RenderTaskToken::GetIsBudgetEnforced() const
{
    if (!m_impl || !m_impl->state) return false;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    return m_impl->state->isCpuBudgetEnforced;
}

bool RenderTaskToken::SetEstimatedBytes(const std::uint64_t bytes) const
{
    if (!m_impl) return true;
    if (GetIsBudgetEnforced() && !SetActualBytes(bytes)) return false;
    if (GetIsStopped()) return false;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    const auto& running = m_impl->state->running;
    if (!running || running->channel != m_impl->channel || running->requestRevision != m_impl->requestRevision)
        return false;
    auto& stats = m_impl->channel->transition.stats;
    stats.estimatedPeakBytes = std::max(stats.estimatedPeakBytes, bytes);
    return true;
}

bool RenderTaskToken::SetActualBytes(
    const std::uint64_t actualBytes) const
{
    return !m_impl || m_impl->SetActualBytes(actualBytes, true);
}

bool RenderTaskToken::TrySetActualBytes(
    const std::uint64_t actualBytes) const
{
    return !m_impl || m_impl->SetActualBytes(actualBytes, false);
}

bool RenderTaskToken::Impl::SetActualBytes(
    const std::uint64_t actualBytes, const bool isRequired) const
{
    if (!this->state || !channel || !isCancelled) {
        return false;
    }

    std::lock_guard<std::mutex> lock(this->state->mutex);
    auto& coordinator = *this->state;
    const bool isCurrentRunning = coordinator.running
        && coordinator.running->channel == channel
        && coordinator.running->requestRevision == requestRevision
        && coordinator.running->isCancelled == isCancelled;
    if (!isCurrentRunning || coordinator.isStopping
        || channel->isStopped
        || isCancelled->load(std::memory_order_acquire)) {
        return false;
    }

    const auto reject = [&] {
        if (isRequired) {
            isCancelled->store(true, std::memory_order_release);
            SetRequestFailureLocked(*channel, requestRevision,
                RenderProductFailure::ResourceRejected,
                "The actual render product size exceeds the CPU budget.");
        }
        return false;
    };
    const std::uint64_t previousBytes =
        coordinator.running->accountedBytes;
    const std::uint64_t addedBytes = actualBytes > previousBytes
        ? actualBytes - previousBytes : 0;
    if (coordinator.isCpuBudgetEnforced && !TryMakeCacheSpaceLocked(coordinator, addedBytes)) {
        return reject();
    }

    const auto resources = GetResourceStateLocked(coordinator);
    std::uint64_t committedBytes = 0;
    const bool hasCommittedSum = GetSumValid(
        resources.activeBytes,
        resources.pendingBytes,
        committedBytes)
        && GetSumValid(
            committedBytes,
            resources.cacheBytes,
            committedBytes);
    if (coordinator.isCpuBudgetEnforced && (!hasCommittedSum
        || actualBytes > coordinator.cpuBudgetBytes
        || committedBytes > coordinator.cpuBudgetBytes - actualBytes)) {
        return reject();
    }
    coordinator.running->accountedBytes = std::max(previousBytes, actualBytes);
    coordinator.running->retainedBytes = actualBytes;
    channel->transition.stats.candidateBytes = actualBytes;
    return true;
}

bool RenderTaskToken::SetProductOwner(
    const std::shared_ptr<const void>& product, const std::uint64_t actualBytes) const
{
    if (!product || !SetActualBytes(actualBytes)) return false;
    if (!m_impl) return true;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& state = *m_impl->state;
    if (!state.running || state.running->requestRevision != m_impl->requestRevision
        || state.running->channel != m_impl->channel
        || state.isStopping || m_impl->channel->isStopped
        || m_impl->isCancelled->load(std::memory_order_acquire)) return false;
    state.productLeases.erase(std::remove_if(state.productLeases.begin(),
        state.productLeases.end(), [](const auto& lease) { return lease.owner.expired(); }),
        state.productLeases.end());
    const auto lease = std::find_if(state.productLeases.begin(), state.productLeases.end(),
        [&product](const auto& entry) { return entry.identity == product.get(); });
    if (lease == state.productLeases.end()) state.productLeases.push_back({product, product.get(), actualBytes, {}});
    else lease->bytes = std::max(lease->bytes, actualBytes);
    state.running->productIdentity = product.get();
    m_impl->channel->candidateIdentity = product.get();
    return true;
}

std::function<void()> RenderTaskToken::GetProductBytesRelease(
    const std::shared_ptr<const void>& product, const std::uint64_t retainedBytes) const
{
    if (!m_impl || !m_impl->state || !product) return {};
    return [weakState = std::weak_ptr<RenderCoordinatorState>(m_impl->state),
        weakOwner = std::weak_ptr<const void>(product), retainedBytes] {
        const auto state = weakState.lock(); const auto owner = weakOwner.lock();
        if (!state || !owner) return;
        std::lock_guard<std::mutex> lock(state->mutex);
        const auto identity = owner.get();
        const auto lease = std::find_if(state->productLeases.begin(), state->productLeases.end(),
            [identity](const auto& item) {return item.identity == identity && !item.owner.expired();});
        if (lease == state->productLeases.end()) return;
        const auto bytes = std::min(lease->bytes, retainedBytes);
        lease->bytes = bytes;
        // 1. 产品只缩减实际常驻量；running高水位仍覆盖尚未结束的工作区。
        if (state->running && state->running->productIdentity == identity)
            state->running->retainedBytes = std::min(state->running->retainedBytes, bytes);
        // 2. 同产品多个active/retiring读者和cache条目同时更新，继续按原identity去重。
        for (const auto& weak : state->channels) {
            const auto channel = weak.lock(); if (!channel) continue;
            if (channel->activeProductIdentity == identity) {
                channel->activeBytes = std::min(channel->activeBytes, bytes);
                channel->transition.stats.activeBytes = channel->activeBytes;
            }
            if (channel->retiringProductIdentity == identity)
                channel->retiringBytes = std::min(channel->retiringBytes, bytes);
            if (channel->candidateIdentity == identity)
                channel->transition.stats.candidateBytes = std::min(channel->transition.stats.candidateBytes, bytes);
        }
        const auto shrinkCache = [identity, bytes](auto& entries) {
            for (auto& entry : entries) if (entry.product.get() == identity) {
                const auto next = std::min(entry.bytes, bytes);
                entry.bytes = next;
            }
        };
        shrinkCache(state->volumeCache); shrinkCache(state->isoCache);
    };
}

RenderTaskChannel::RenderTaskChannel(std::shared_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}

RenderTaskChannel::~RenderTaskChannel() noexcept
{
    (void)Stop();
}

RenderTaskAdmission RenderTaskChannel::StartTask(
    RenderTaskRequest request)
{
    if (!m_impl || !m_impl->state || !m_impl->channel) {
        return RenderTaskAdmission::Unavailable;
    }
    auto& state = *m_impl->state;
    auto& channel = *m_impl->channel;
    RenderTaskAdmission admission = RenderTaskAdmission::Accepted;
    std::optional<RenderTaskRequest> replacedRequest;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        if (state.isStopping || channel.isStopped) {
            return RenderTaskAdmission::Stopping;
        }
        if (request.requestRevision == 0 || !request.work) {
            channel.transition.status = RenderProductStatus::Failed;
            channel.transition.failureReason =
                RenderProductFailure::InvalidInput;
            channel.transition.message =
                "The render task request is invalid.";
            return RenderTaskAdmission::Unavailable;
        }
        if (!GetAdmissionValidLocked(
                state, &channel, request.estimatedBytes)
            && (!TryMakeCacheSpaceLocked(
                    state, request.estimatedBytes)
                || !GetAdmissionValidLocked(
                    state, &channel, request.estimatedBytes))) {
            channel.transition.status = RenderProductStatus::Failed;
            channel.transition.failureReason =
                RenderProductFailure::ResourceRejected;
            channel.transition.message =
                "The render task estimate exceeds the CPU budget.";
            return RenderTaskAdmission::ResourceRejected;
        }

        if (channel.pending) {
            admission = RenderTaskAdmission::Replaced;
            replacedRequest = std::move(channel.pending);
        }
        if (state.running
            && state.running->channel == m_impl->channel) {
            state.running->isCancelled->store(
                true, std::memory_order_release);
        }
        channel.pending = std::move(request);
        channel.candidateIdentity = nullptr;
        channel.transition.status = RenderProductStatus::Preparing;
        channel.transition.failureReason = RenderProductFailure::None;
        channel.transition.message.clear();
        channel.transition.stats.requestRevision =
            channel.pending->requestRevision;
        channel.transition.stats.candidateBytes =
            channel.pending->estimatedBytes;
        if (!channel.isQueued) {
            state.readyChannels.push_back(m_impl->channel);
            channel.isQueued = true;
        }
    }

    if (!RenderResourceCoordinator::Impl::SendTasks(m_impl->state)) {
        return RenderTaskAdmission::Unavailable;
    }
    return admission;
}

RenderTransitionState RenderTaskChannel::GetState() const
{
    if (!m_impl || !m_impl->state || !m_impl->channel) {
        RenderTransitionState state;
        state.status = RenderProductStatus::Failed;
        state.failureReason = RenderProductFailure::Stopping;
        state.message = "The render task channel is unavailable.";
        return state;
    }
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto transition = m_impl->channel->transition;
    transition.stats.activeBytes = GetRegisteredProductBytesLocked(
        *m_impl->state,
        m_impl->channel->activeProductIdentity,
        m_impl->channel->activeBytes);
    return transition;
}

bool RenderTaskChannel::SetActiveBytes(
    const std::uint64_t requestRevision,
    const std::uint64_t activeBytes,
    const void* productIdentity)
{
    if (!m_impl || !m_impl->state || !m_impl->channel) return false;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& state = *m_impl->state;
    auto& channel = *m_impl->channel;
    if (state.isStopping || channel.isStopped
        || channel.transition.status != RenderProductStatus::Ready
        || channel.transition.stats.requestRevision != requestRevision
        || channel.retiringBytes != 0
        || channel.retiringProductIdentity) {
        return false;
    }

    const auto previousTransition = channel.transition;
    const std::uint64_t previousActiveBytes = channel.activeBytes;
    const void* previousActiveIdentity = channel.activeProductIdentity;
    channel.retiringRevision = channel.transition.stats.activeRevision;
    channel.retiringBytes = channel.activeBytes;
    channel.retiringProductIdentity = channel.activeProductIdentity;
    const auto resolvedActiveBytes = GetRegisteredProductBytesLocked(state, productIdentity, activeBytes);
    channel.activeBytes = resolvedActiveBytes;
    channel.activeProductIdentity = productIdentity;
    channel.transition.status = RenderProductStatus::Active;
    channel.transition.failureReason = RenderProductFailure::None;
    channel.transition.stats.activeRevision = requestRevision;
    channel.transition.stats.activeBytes = resolvedActiveBytes;
    channel.transition.stats.candidateBytes = 0;
    channel.transition.message.clear();
    std::uint64_t total = 0;
    if (state.isCpuBudgetEnforced && (!GetCpuTotalLocked(state, total)
        || total > state.cpuBudgetBytes)) {
        channel.transition = previousTransition;
        channel.activeBytes = previousActiveBytes;
        channel.activeProductIdentity = previousActiveIdentity;
        channel.retiringRevision = 0;
        channel.retiringBytes = 0;
        channel.retiringProductIdentity = nullptr;
        return false;
    }
    return true;
}

bool RenderTaskChannel::SetCachedActive(
    const std::uint64_t requestRevision,
    const std::uint64_t activeBytes,
    const void* productIdentity)
{
    if (!m_impl || !m_impl->state || !m_impl->channel
        || requestRevision == 0 || activeBytes == 0) {
        return false;
    }
    std::optional<RenderTaskRequest> discardedRequest;
    {
        std::lock_guard<std::mutex> lock(m_impl->state->mutex);
        auto& state = *m_impl->state;
        auto& channel = *m_impl->channel;
        if (state.isStopping || channel.isStopped
            || channel.retiringBytes != 0
            || channel.retiringProductIdentity) {
            return false;
        }

        const auto previousTransition = channel.transition;
        const std::uint64_t previousActiveBytes = channel.activeBytes;
        const void* previousActiveIdentity = channel.activeProductIdentity;
        const bool wasQueued = channel.isQueued;
        discardedRequest = std::move(channel.pending);
        channel.pending.reset();
        channel.retiringRevision = channel.transition.stats.activeRevision;
        channel.retiringBytes = channel.activeBytes;
        channel.retiringProductIdentity = channel.activeProductIdentity;
        const auto resolvedActiveBytes = GetRegisteredProductBytesLocked(state, productIdentity, activeBytes);
        channel.activeBytes = resolvedActiveBytes;
        channel.activeProductIdentity = productIdentity;
        channel.transition.status = RenderProductStatus::Active;
        channel.transition.failureReason = RenderProductFailure::None;
        channel.transition.stats.requestRevision = requestRevision;
        channel.transition.stats.activeRevision = requestRevision;
        channel.transition.stats.activeBytes = resolvedActiveBytes;
        channel.transition.stats.candidateBytes = 0;
        channel.transition.message.clear();
        std::uint64_t total = 0;
        if (state.isCpuBudgetEnforced && (!GetCpuTotalLocked(state, total)
            || total > state.cpuBudgetBytes)) {
            channel.pending = std::move(discardedRequest);
            channel.transition = previousTransition;
            channel.activeBytes = previousActiveBytes;
            channel.activeProductIdentity = previousActiveIdentity;
            channel.retiringRevision = 0;
            channel.retiringBytes = 0;
            channel.retiringProductIdentity = nullptr;
            channel.isQueued = wasQueued;
            return false;
        }
        channel.isQueued = false;
        if (state.running
            && state.running->channel == m_impl->channel) {
            state.running->isCancelled->store(
                true, std::memory_order_release);
        }
    }
    return true;
}

bool RenderTaskChannel::CompleteActiveBytes(
    const std::uint64_t requestRevision)
{
    if (!m_impl || !m_impl->state || !m_impl->channel) return false;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& channel = *m_impl->channel;
    if (channel.isStopped
        || channel.transition.status != RenderProductStatus::Active
        || channel.transition.stats.activeRevision != requestRevision) {
        return false;
    }
    channel.retiringRevision = 0;
    channel.retiringBytes = 0;
    channel.retiringProductIdentity = nullptr;
    return true;
}

bool RenderTaskChannel::RestoreActiveBytes(
    const std::uint64_t requestRevision)
{
    if (!m_impl || !m_impl->state || !m_impl->channel) return false;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& channel = *m_impl->channel;
    if (channel.isStopped
        || channel.transition.status != RenderProductStatus::Active
        || channel.transition.stats.activeRevision != requestRevision) {
        return false;
    }
    channel.activeBytes = channel.retiringBytes;
    channel.activeProductIdentity = channel.retiringProductIdentity;
    channel.transition.status = channel.retiringRevision != 0
        ? RenderProductStatus::Active : RenderProductStatus::Failed;
    channel.transition.failureReason = channel.retiringRevision != 0
        ? RenderProductFailure::None
        : RenderProductFailure::CommitFailed;
    channel.transition.stats.activeRevision = channel.retiringRevision;
    channel.transition.stats.activeBytes = channel.retiringBytes;
    channel.transition.stats.candidateBytes = 0;
    channel.transition.message = channel.retiringRevision != 0
        ? "" : "The render product commit failed.";
    channel.retiringRevision = 0;
    channel.retiringBytes = 0;
    channel.retiringProductIdentity = nullptr;
    return true;
}

bool RenderTaskChannel::SetReadyFailed(
    const std::uint64_t requestRevision,
    const RenderProductFailure failureReason,
    std::string message)
{
    if (!m_impl || !m_impl->state || !m_impl->channel
        || failureReason == RenderProductFailure::None) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& channel = *m_impl->channel;
    if (channel.isStopped
        || channel.transition.status != RenderProductStatus::Ready
        || channel.transition.stats.requestRevision != requestRevision) {
        return false;
    }
    SetRequestFailureLocked(
        channel, requestRevision, failureReason, message.c_str());
    return true;
}

bool RenderTaskChannel::Stop()
{
    if (!m_impl || !m_impl->state || !m_impl->channel) return true;
    std::optional<RenderTaskRequest> discardedRequest;
    {
        std::lock_guard<std::mutex> lock(m_impl->state->mutex);
        auto& state = *m_impl->state;
        auto& channel = *m_impl->channel;
        if (channel.isStopped) return true;
        channel.isStopped = true;
        state.readyChannels.erase(std::remove_if(state.readyChannels.begin(), state.readyChannels.end(),
            [&](const auto& weak) { return weak.expired() || weak.lock() == m_impl->channel; }), state.readyChannels.end());
        discardedRequest = std::move(channel.pending);
        channel.pending.reset();
        channel.isQueued = false;
        if (state.running && state.running->channel == m_impl->channel) {
            state.running->isCancelled->store(
                true, std::memory_order_release);
        }
        if (channel.transition.status == RenderProductStatus::Preparing
            || channel.transition.status == RenderProductStatus::Ready) {
            SetRequestFailureLocked(
                channel,
                channel.transition.stats.requestRevision,
                RenderProductFailure::Stopping,
                "The render task channel is stopping.");
        }
    }
    return true;
}

RenderResourceCoordinator::RenderResourceCoordinator(
    RenderLaneStart onTaskStart, std::weak_ptr<AbstractDataManager> data)
    : m_impl(std::make_unique<Impl>(std::move(onTaskStart)))
{
    const auto source = data.lock();
    auto& state = *m_impl->state;
    state.data = std::move(data);
    state.hasDataSource = source != nullptr;
    if (!source) return;
    const std::weak_ptr<RenderCoordinatorState> weak = m_impl->state;
    state.dataObserver = source->AttachDataChange([weak](const DataChangeSet& change) {
        if (change.retiredScopes.empty()) return;
        const auto current = weak.lock();
        const auto source = current ? current->data.lock() : nullptr;
        if (!source) return;
        std::vector<DataRevisionRef> retired;
        for (const auto& scope : change.retiredScopes) {
            const auto state = FeatureInternal::GetLifetimeState(*source, scope);
            retired.insert(retired.end(), state.ownedRevisions.begin(), state.ownedRevisions.end());
        }
        // 将强所有权移出锁后释放，VTK DeleteEvent 不得在协调器锁内回调。
        std::vector<std::shared_ptr<const VolumeLodProduct>> volumes;
        std::vector<std::shared_ptr<const IsoSurfaceProduct>> surfaces;
        {
            std::lock_guard<std::mutex> lock(current->mutex);
            volumes.reserve(current->volumeCache.size());
            surfaces.reserve(current->isoCache.size());
            const auto remove = [&](auto& entries, auto& owners) {
                for (auto it = entries.begin(); it != entries.end();) {
                    if (std::find(retired.begin(), retired.end(), it->key.inputStamp.dataRevision) == retired.end()) {
                        ++it; continue;
                    }
                    owners.push_back(std::move(it->product));
                    it = entries.erase(it);
                }
            };
            remove(current->volumeCache, volumes);
            remove(current->isoCache, surfaces);
        }
    });
    if (!state.dataObserver) throw std::runtime_error("Render data lifetime observer unavailable.");
}

std::optional<RenderInputUse> RenderResourceCoordinator::StartDataUse(const RenderInputStamp& input) const
{
    if (!m_impl || !m_impl->state) return std::nullopt;
    const auto& state = *m_impl->state;
    if (!state.hasDataSource) return RenderInputUse{};
    const auto source = state.data.lock();
    if (!source) return std::nullopt;
    // 无图身份的私有策略输入不属于可撤销数据；正式输入必须解析确定的修订。
    if (!GetDataRevisionRefValid(input.dataRevision)) return RenderInputUse{};
    auto data = source->GetData(source->GetDataGraph(), input.dataRevision);
    if (!data) {
        const auto pending = source->GetLoadStage();
        if (pending && pending->image && pending->image->data
            && pending->image->data->self == input.dataRevision) data = pending->image->data;
    }
    auto lease = StartDataResourceUse(data, "render-product", DataInternal::DataResourceKind::RenderObject);
    if (!lease) return std::nullopt;
    return RenderInputUse{DataInternal::RevisionLifetime::Get(data), std::move(*lease)};
}

RenderResourceCoordinator::~RenderResourceCoordinator() noexcept
{
    if (m_impl) {
        const auto source = m_impl->state->data.lock();
        if (source && m_impl->state->dataObserver) source->DetachDataChange(m_impl->state->dataObserver);
        (void)Stop(
            std::chrono::steady_clock::time_point::max());
    }
}

std::shared_ptr<RenderTaskChannel>
RenderResourceCoordinator::CreateTaskChannel(
    const RenderProductKind productKind)
{
    if (!m_impl || !m_impl->state) return nullptr;
    auto channel = std::make_shared<RenderChannelState>();
    channel->productKind = productKind;
    {
        std::lock_guard<std::mutex> lock(m_impl->state->mutex);
        if (m_impl->state->isStopping) return nullptr;
        auto& channels = m_impl->state->channels;
        channels.erase(std::remove_if(channels.begin(), channels.end(),
            [](const auto& weak) { return weak.expired(); }), channels.end());
        channels.push_back(channel);
    }
    auto channelImpl = std::make_shared<RenderTaskChannel::Impl>(
        m_impl->state, channel);
    return std::shared_ptr<RenderTaskChannel>(
        new RenderTaskChannel(std::move(channelImpl)));
}

bool SharedProductWaiter::GetIsCurrent() const
{
    const auto current = channel.lock();
    return current && !current->isStopped
        && current->transition.status == RenderProductStatus::Preparing
        && current->transition.stats.requestRevision == revision;
}

template<class Request, class Result, class Builder, class Equal, class Cache>
RenderTaskAdmission RenderResourceCoordinator::Impl::StartProduct(const std::shared_ptr<RenderCoordinatorState>& state,
    const std::shared_ptr<RenderChannelState>& channel,
    const std::shared_ptr<RenderTaskChannel>& execution, Request request,
    std::function<void(Result, std::uint64_t)> onComplete, Equal onEqual, Cache onCache)
{
    if (!channel || !execution || !onComplete || request.requestRevision == 0 || !request.input
        || !request.inputUse.GetIsPublished()) return RenderTaskAdmission::Unavailable;
    std::shared_ptr<SharedProductBuild> build;
    bool isJoined = false;
    std::vector<std::shared_ptr<RenderTaskChannel>> obsoleteExecutions;
    struct StopObsolete final {
        std::vector<std::shared_ptr<RenderTaskChannel>>& channels;
        ~StopObsolete() { for (const auto& channel : channels) if (channel) channel->Stop(); }
    } stopObsolete{obsoleteExecutions};
    std::optional<RenderTaskRequest> discarded;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->isStopping || channel->isStopped) return RenderTaskAdmission::Stopping;
        // 替换消费请求时，立即移除没有其他 View 等待的构建。
        for (auto it = state->builds.begin(); it != state->builds.end();) {
            auto& waiters = (*it)->waiters;
            waiters.erase(std::remove_if(waiters.begin(), waiters.end(), [&](const auto& waiter) {
                return !waiter.GetIsCurrent() || waiter.channel.lock() == channel;
            }), waiters.end());
            if (waiters.empty()) {
                obsoleteExecutions.push_back((*it)->execution);
                it = state->builds.erase(it);
            }
            else ++it;
        }
        for (const auto& existing : state->builds) {
            const auto key = std::get_if<decltype(request.key)>(&existing->key);
            if (key && onEqual(*key, request.key)
                && std::any_of(existing->waiters.begin(), existing->waiters.end(), [](const auto& waiter) { return waiter.GetIsCurrent(); })) {
                build = existing; isJoined = true; break;
            }
        }
        if (!build) {
            if (state->builds.size() >= 64) return RenderTaskAdmission::Unavailable;
            build = std::make_shared<SharedProductBuild>();
            build->key = request.key; build->execution = execution;
            state->builds.push_back(build);
        } else ++state->joinedBuildCount;
        discarded = std::move(channel->pending); channel->pending.reset();
        channel->isQueued = false;
        if (state->running && state->running->channel == channel) state->running->isCancelled->store(true);
        channel->candidateIdentity = nullptr;
        channel->transition.status = RenderProductStatus::Preparing;
        channel->transition.failureReason = RenderProductFailure::None;
        channel->transition.stats.requestRevision = request.requestRevision;
        channel->transition.stats.candidateBytes = 0;
        build->waiters.erase(std::remove_if(build->waiters.begin(), build->waiters.end(),
            [](const auto& waiter) { return !waiter.GetIsCurrent(); }), build->waiters.end());
        build->waiters.push_back({channel, request.requestRevision,
            [onComplete = std::move(onComplete)](std::shared_ptr<const void> product, RenderProductFailure failure,
                const std::string& message, std::uint64_t elapsed) {
                Result result; result.failureReason = failure; result.message = message;
                result.product = std::static_pointer_cast<typename decltype(result.product)::element_type>(product);
                onComplete(std::move(result), elapsed);
            }});
    }
    for (const auto& obsolete : obsoleteExecutions) if (obsolete) obsolete->Stop();
    if (isJoined) return RenderTaskAdmission::Replaced;
    RenderTaskRequest task;
    task.requestRevision = request.requestRevision;
    task.estimatedBytes = Builder::GetEstimatedBytes(request).value_or(0);
    task.onNeeded = [weak = std::weak_ptr<SharedProductBuild>(build), state] {
        const auto current = weak.lock(); if (!current) return false;
        std::lock_guard<std::mutex> lock(state->mutex);
        return !state->isStopping && std::any_of(current->waiters.begin(), current->waiters.end(), [](const auto& waiter) { return waiter.GetIsCurrent(); });
    };
    task.work = [build, state, request = std::move(request), onCache](RenderTaskToken token) {
        { std::lock_guard<std::mutex> lock(state->mutex); ++state->productBuildCount; }
        const auto start = std::chrono::steady_clock::now();
        auto result = Builder().BuildProduct(request, token);
        const auto elapsed = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count());
        if (result.product && !token.GetIsStopped()) onCache(request.key, result.product);
        std::vector<SharedProductWaiter> waiters;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            for (auto& waiter : build->waiters) {
                if (!waiter.GetIsCurrent() || state->isStopping) continue;
                auto channel = waiter.channel.lock();
                channel->candidateIdentity = result.product.get();
                channel->transition.status = RenderProductStatus::Ready;
                channel->transition.stats.candidateBytes = result.product ? GetProductBytes(*result.product) : 0;
                waiters.push_back(std::move(waiter));
            }
            state->builds.erase(std::remove(state->builds.begin(), state->builds.end(), build), state->builds.end());
        }
        for (auto& waiter : waiters) {
            try { waiter.onComplete(result.product, result.failureReason, result.message, elapsed); } catch (...) {}
        }
    };
    task.onFinished = [build, state] {
        std::lock_guard<std::mutex> lock(state->mutex);
        for (const auto& waiter : build->waiters) if (waiter.GetIsCurrent()) {
            const auto target = waiter.channel.lock();
            SetRequestFailureLocked(*target, waiter.revision, RenderProductFailure::Cancelled,
                "The shared build was cancelled before completion.");
        }
        state->builds.erase(std::remove(state->builds.begin(), state->builds.end(), build), state->builds.end());
    };
    const auto admission = execution->StartTask(std::move(task));
    if (admission != RenderTaskAdmission::Accepted && admission != RenderTaskAdmission::Replaced) {
        std::lock_guard<std::mutex> lock(state->mutex);
        for (const auto& waiter : build->waiters) if (waiter.GetIsCurrent()) {
            const auto target = waiter.channel.lock();
            SetRequestFailureLocked(*target, waiter.revision,
                admission == RenderTaskAdmission::ResourceRejected ? RenderProductFailure::ResourceRejected
                    : RenderProductFailure::TaskRejected, "The shared build could not start.");
        }
        state->builds.erase(std::remove(state->builds.begin(), state->builds.end(), build), state->builds.end());
    }
    return admission;
}

RenderTaskAdmission RenderResourceCoordinator::StartVolumeProduct(
    const std::shared_ptr<RenderTaskChannel>& channel, VolumeLodBuildRequest request,
    std::function<void(VolumeLodBuildResult, std::uint64_t)> onComplete)
{
    if (!channel || !channel->m_impl || channel->m_impl->state != m_impl->state) return RenderTaskAdmission::Unavailable;
    return Impl::StartProduct<VolumeLodBuildRequest, VolumeLodBuildResult, VolumeLodProductBuilder>(
        m_impl->state, channel->m_impl->channel, CreateTaskChannel(RenderProductKind::VolumeLod),
        std::move(request), std::move(onComplete), GetVolumeKeyEqual,
        [this](const auto& key, const auto& product) { (void)SetVolumeProduct(key, product); });
}
RenderTaskAdmission RenderResourceCoordinator::StartIsoSurfaceProduct(
    const std::shared_ptr<RenderTaskChannel>& channel, IsoSurfaceBuildRequest request,
    std::function<void(IsoSurfaceBuildResult, std::uint64_t)> onComplete)
{
    if (!channel || !channel->m_impl || channel->m_impl->state != m_impl->state) return RenderTaskAdmission::Unavailable;
    return Impl::StartProduct<IsoSurfaceBuildRequest, IsoSurfaceBuildResult, IsoSurfaceProductBuilder>(
        m_impl->state, channel->m_impl->channel, CreateTaskChannel(RenderProductKind::IsoSurface),
        std::move(request), std::move(onComplete), GetIsoKeyEqual,
        [this](const auto& key, const auto& product) { (void)SetIsoSurfaceProduct(key, product); });
}

bool RenderResourceCoordinator::SendTasks()
{
    return m_impl && m_impl->SendTasks();
}

bool RenderResourceCoordinator::StartStop()
{
    if (!m_impl || !m_impl->state) return true;
    std::vector<RenderTaskRequest> discardedRequests;
    std::vector<VolumeCacheEntry> discardedVolumeCache;
    std::vector<IsoCacheEntry> discardedIsoCache;
    std::vector<GpuContextEntry> discardedGpuContexts;
    std::vector<std::shared_ptr<SharedProductBuild>> discardedBuilds;
    {
        std::lock_guard<std::mutex> lock(m_impl->state->mutex);
        auto& state = *m_impl->state;
        if (state.isStopping) return true;
        state.isAccepting = false;
        state.isStopping = true;
        if (state.running) {
            state.running->isCancelled->store(
                true, std::memory_order_release);
        }
        discardedRequests.reserve(state.channels.size());
        for (const auto& weakChannel : state.channels) {
            const auto channel = weakChannel.lock();
            if (!channel) continue;
            if (channel->pending) {
                discardedRequests.push_back(
                    std::move(*channel->pending));
                channel->pending.reset();
            }
            channel->isQueued = false;
            if (channel->transition.status == RenderProductStatus::Preparing
                || channel->transition.status == RenderProductStatus::Ready) {
                SetRequestFailureLocked(
                    *channel,
                    channel->transition.stats.requestRevision,
                    RenderProductFailure::Stopping,
                    "The render coordinator is stopping.");
            }
        }
        state.readyChannels.clear();
        discardedVolumeCache = std::move(state.volumeCache);
        discardedIsoCache = std::move(state.isoCache);
        discardedGpuContexts = std::move(state.gpuContexts);
        discardedBuilds = std::move(state.builds);
        state.stopped.notify_all();
    }
    return true;
}

bool RenderResourceCoordinator::Stop(
    const std::chrono::steady_clock::time_point deadline)
{
    if (!StartStop() || !m_impl || !m_impl->state) return false;
    std::unique_lock<std::mutex> lock(m_impl->state->mutex);
    const auto isStopped = [this] {
        return !m_impl->state->running.has_value();
    };
    if (deadline == std::chrono::steady_clock::time_point::max()) {
        m_impl->state->stopped.wait(lock, isStopped);
        return true;
    }
    return m_impl->state->stopped.wait_until(
        lock, deadline, isStopped);
}

RenderResourceState
RenderResourceCoordinator::GetResourceState() const
{
    if (!m_impl || !m_impl->state) return {};
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    return GetResourceStateLocked(*m_impl->state);
}

void RenderResourceCoordinator::SetScalarBuildCount()
{
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    ++m_impl->state->scalarResampleBuildCount;
}

bool RenderResourceCoordinator::SetCpuBudgetBytes(
    const std::uint64_t budgetBytes)
{
    if (!m_impl || !m_impl->state || budgetBytes == 0) return false;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    std::uint64_t total = 0;
    if (!GetCpuTotalLocked(*m_impl->state, total)
        || total > budgetBytes) {
        return false;
    }
    m_impl->state->cpuBudgetBytes = budgetBytes;
    m_impl->state->isCpuBudgetEnforced = true;
    return true;
}

std::shared_ptr<const VolumeLodProduct>
RenderResourceCoordinator::GetVolumeProduct(
    const VolumeLodKey& key)
{
    if (!m_impl || !m_impl->state) return nullptr;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& state = *m_impl->state;
    const auto entry = std::find_if(
        state.volumeCache.begin(), state.volumeCache.end(),
        [&key](const VolumeCacheEntry& candidate) {
            return candidate.product
                && candidate.product->inputUse.GetIsPublished()
                && GetVolumeKeyEqual(candidate.key, key);
        });
    if (entry == state.volumeCache.end()) return nullptr;
    entry->lastUse = ++state.cacheUseStamp;
    return entry->product;
}

bool RenderResourceCoordinator::SetVolumeProduct(
    const VolumeLodKey& key,
    std::shared_ptr<const VolumeLodProduct> product)
{
    if (!m_impl || !m_impl->state || !product || !product->volume
        || product->actualBytes == 0 || !product->inputUse.GetIsPublished()
        || product->inputStamp != key.inputStamp) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& state = *m_impl->state;
    // A worker may finish after StartStop has drained the caches. Keep
    // publication and the stop gate under the same lock.
    if (state.isStopping || !product->inputUse.GetIsPublished()) return false;
    const auto existing = std::find_if(
        state.volumeCache.begin(), state.volumeCache.end(),
        [&key](const VolumeCacheEntry& candidate) {
            return candidate.product
                && candidate.product->inputUse.GetIsPublished()
                && GetVolumeKeyEqual(candidate.key, key);
        });
    if (existing != state.volumeCache.end()) {
        existing->lastUse = ++state.cacheUseStamp;
        return true;
    }
    constexpr std::size_t maxVolumeCacheEntries = 3;
    while (state.volumeCache.size() >= maxVolumeCacheEntries) {
        if (!TryEvictOldestVolumeLocked(state)) return false;
    }
    const bool hasLease = std::any_of(state.productLeases.begin(), state.productLeases.end(),
        [&product](const auto& lease) {
            return !lease.owner.expired() && lease.identity == product.get();
        });
    const std::uint64_t addedBytes = GetProductActiveLocked(
        state, product.get()) || hasLease ? 0 : product->actualBytes;
    if (!TryMakeCacheSpaceLocked(state, addedBytes)
        || product->actualBytes
            > (std::numeric_limits<std::uint64_t>::max)()
                - GetCacheBytesLocked(state)) {
        return false;
    }
    const std::uint64_t bytes = product->actualBytes;
    try {
        state.volumeCache.push_back(VolumeCacheEntry{
            key,
            std::move(product),
            bytes,
            ++state.cacheUseStamp
        });
    }
    catch (...) {
        return false;
    }
    return true;
}

std::shared_ptr<const IsoSurfaceProduct>
RenderResourceCoordinator::GetIsoSurfaceProduct(
    const IsoSurfaceKey& key)
{
    if (!m_impl || !m_impl->state) return nullptr;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& state = *m_impl->state;
    const auto entry = std::find_if(
        state.isoCache.begin(), state.isoCache.end(),
        [&key](const IsoCacheEntry& candidate) {
            return candidate.product
                && candidate.product->inputUse.GetIsPublished()
                && GetIsoKeyEqual(candidate.key, key);
        });
    if (entry == state.isoCache.end()) return nullptr;
    entry->lastUse = ++state.cacheUseStamp;
    return entry->product;
}

bool RenderResourceCoordinator::SetIsoSurfaceProduct(
    const IsoSurfaceKey& key,
    std::shared_ptr<const IsoSurfaceProduct> product)
{
    if (!m_impl || !m_impl->state || !product || !product->surface
        || product->GetActualBytes() == 0 || !product->inputUse.GetIsPublished()
        || product->inputStamp != key.inputStamp) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& state = *m_impl->state;
    // A worker may finish after StartStop has drained the caches. Keep
    // publication and the stop gate under the same lock.
    if (state.isStopping || !product->inputUse.GetIsPublished()) return false;
    const void* const productIdentity = product.get();
    const std::weak_ptr<const void> productOwner = product;
    const std::weak_ptr<const IsoSurfaceProduct> isoProduct = product;
    const auto lease = std::find_if(state.productLeases.begin(), state.productLeases.end(),
        [productIdentity](const auto& candidate) {
            return candidate.identity == productIdentity && !candidate.owner.expired();
        });
    const bool hasLease = lease != state.productLeases.end();
    if (hasLease) lease->isoProduct = isoProduct;
    const auto bytes = GetRegisteredProductBytesLocked(
        state, productIdentity, product->GetActualBytes());
    const auto existing = std::find_if(
        state.isoCache.begin(), state.isoCache.end(),
        [&key](const IsoCacheEntry& candidate) {
            return candidate.product
                && candidate.product->inputUse.GetIsPublished()
                && GetIsoKeyEqual(candidate.key, key);
        });
    if (existing != state.isoCache.end()) {
        existing->lastUse = ++state.cacheUseStamp;
        return true;
    }
    const std::uint64_t addedBytes = GetProductActiveLocked(
        state, productIdentity) || hasLease ? 0 : bytes;
    if (!TryMakeCacheSpaceLocked(state, addedBytes)
        || bytes
            > (std::numeric_limits<std::uint64_t>::max)()
                - GetCacheBytesLocked(state)) {
        return false;
    }
    try {
        state.isoCache.push_back(IsoCacheEntry{
            key,
            std::move(product),
            bytes,
            ++state.cacheUseStamp
        });
    }
    catch (...) {
        return false;
    }
    if (!hasLease) {
        try {
            state.productLeases.push_back({
                productOwner, productIdentity, bytes, isoProduct
            });
        }
        catch (...) {
            // 缓存仍由产品当前字节数计量，不因可选租约记录分配失败拒绝显示。
        }
    }
    return true;
}

bool RenderResourceCoordinator::SetGpuContextBudget(
    const void* contextIdentity,
    const std::uint64_t budgetBytes)
{
    if (!m_impl || !m_impl->state || !contextIdentity
        || budgetBytes == 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& contexts = m_impl->state->gpuContexts;
    auto context = std::find_if(
        contexts.begin(), contexts.end(),
        [contextIdentity](const GpuContextEntry& entry) {
            return entry.contextIdentity == contextIdentity;
        });
    if (context == contexts.end()) {
        contexts.push_back(GpuContextEntry{
            contextIdentity, budgetBytes, {}
        });
        return true;
    }
    std::uint64_t reservedBytes = 0;
    for (const auto& reservation : context->reservations) {
        if (!GetSumValid(
                reservedBytes, reservation.bytes, reservedBytes)) {
            return false;
        }
    }
    if (reservedBytes > budgetBytes) return false;
    context->budgetBytes = budgetBytes;
    return true;
}

bool RenderResourceCoordinator::SetGpuReservation(
    const void* contextIdentity,
    const void* ownerIdentity,
    const std::uint64_t reservedBytes)
{
    if (!m_impl || !m_impl->state || !contextIdentity
        || !ownerIdentity || reservedBytes == 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& contexts = m_impl->state->gpuContexts;
    auto context = std::find_if(
        contexts.begin(), contexts.end(),
        [contextIdentity](const GpuContextEntry& entry) {
            return entry.contextIdentity == contextIdentity;
        });
    if (context == contexts.end()) return false;
    auto reservation = std::find_if(
        context->reservations.begin(), context->reservations.end(),
        [ownerIdentity](const GpuReservation& entry) {
            return entry.ownerIdentity == ownerIdentity;
        });
    std::uint64_t otherBytes = 0;
    for (const auto& entry : context->reservations) {
        if (&entry == (reservation != context->reservations.end()
                ? &*reservation : nullptr)) {
            continue;
        }
        if (!GetSumValid(otherBytes, entry.bytes, otherBytes)) {
            return false;
        }
    }
    if (reservedBytes > context->budgetBytes
        || otherBytes > context->budgetBytes - reservedBytes) {
        return false;
    }
    if (reservation == context->reservations.end()) {
        context->reservations.push_back(
            GpuReservation{ ownerIdentity, reservedBytes });
    }
    else {
        reservation->bytes = reservedBytes;
    }
    return true;
}

bool RenderResourceCoordinator::ClearGpuReservation(
    const void* contextIdentity,
    const void* ownerIdentity)
{
    if (!m_impl || !m_impl->state || !contextIdentity
        || !ownerIdentity) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& contexts = m_impl->state->gpuContexts;
    const auto context = std::find_if(
        contexts.begin(), contexts.end(),
        [contextIdentity](const GpuContextEntry& entry) {
            return entry.contextIdentity == contextIdentity;
        });
    if (context == contexts.end()) return true;
    context->reservations.erase(
        std::remove_if(
            context->reservations.begin(), context->reservations.end(),
            [ownerIdentity](const GpuReservation& entry) {
                return entry.ownerIdentity == ownerIdentity;
            }),
        context->reservations.end());
    return true;
}

bool RenderResourceCoordinator::ClearGpuContext(
    const void* contextIdentity)
{
    if (!m_impl || !m_impl->state || !contextIdentity) return false;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    auto& contexts = m_impl->state->gpuContexts;
    contexts.erase(
        std::remove_if(
            contexts.begin(), contexts.end(),
            [contextIdentity](const GpuContextEntry& entry) {
                return entry.contextIdentity == contextIdentity;
            }),
        contexts.end());
    return true;
}

RenderGpuResourceState
RenderResourceCoordinator::GetGpuResourceState(
    const void* contextIdentity) const
{
    if (!m_impl || !m_impl->state || !contextIdentity) return {};
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    const auto& contexts = m_impl->state->gpuContexts;
    const auto context = std::find_if(
        contexts.begin(), contexts.end(),
        [contextIdentity](const GpuContextEntry& entry) {
            return entry.contextIdentity == contextIdentity;
        });
    if (context == contexts.end()) return {};
    RenderGpuResourceState result;
    result.budgetBytes = context->budgetBytes;
    result.reservationCount = context->reservations.size();
    for (const auto& reservation : context->reservations) {
        if (!GetSumValid(
                result.reservedBytes,
                reservation.bytes,
                result.reservedBytes)) {
            result.reservedBytes =
                (std::numeric_limits<std::uint64_t>::max)();
            break;
        }
    }
    return result;
}

std::uint64_t RenderResourceCoordinator::AdvanceTopologyRevision()
{
    if (!m_impl || !m_impl->state) return 0;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    if (m_impl->state->topologyRevision
        != (std::numeric_limits<std::uint64_t>::max)()) {
        ++m_impl->state->topologyRevision;
    }
    return m_impl->state->topologyRevision;
}

std::uint64_t RenderResourceCoordinator::GetTopologyRevision() const
{
    if (!m_impl || !m_impl->state) return 0;
    std::lock_guard<std::mutex> lock(m_impl->state->mutex);
    return m_impl->state->topologyRevision;
}
