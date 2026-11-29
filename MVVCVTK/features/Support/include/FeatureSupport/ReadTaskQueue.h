#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

namespace FeatureInternal {
// 被现有 Feature worker 消费；自身不创建线程。与算法队列共用锁和唤醒条件。
class ReadTaskQueue final {
public:
    using Cancel=std::function<bool()>;
    // 任务自行提交成功、失败或取消终态；worker 的异常隔离不负责调用方状态。
    using Task=std::function<void(const Cancel&)>;
    struct Job final {Task task;std::shared_ptr<std::atomic<bool>> cancelled;};
    std::mutex mutex;
    std::condition_variable ready;
    std::function<void()> onPending;
    // 在途上限：显示读取单个任务只解码一个批次；上限过小时，切片视窗每帧可推进的
    // 批次被卡住，整卷表面在切片切换时需要多帧才能追平。上限按已核定的线程预算设定。
    static constexpr std::size_t maxInFlight=16;
    // 查询任务与读取任务共用同一队列；查询准入上限为 maxInFlight-queryReserve，
    // 始终给读取留至少 1 个名额，避免多视图查询占满后读取永远被拒。
    static constexpr std::size_t queryReserve=1;
    // 切片截线读取优先于整卷三维表面块读取：忙期两维切片仍要即时响应。
    std::shared_ptr<std::atomic<bool>> Submit(Task task,bool highPriority=false)
    {
        auto token=std::make_shared<std::atomic<bool>>(false);
        {const std::lock_guard<std::mutex> lock(mutex);
            if(m_stopping||TotalLocked()>=maxInFlight)return {};
            (highPriority?m_pendingHigh:m_pendingLow).push_back({std::move(task),token});
        }
        ready.notify_one();
        return token;
    }
    // 查询任务同构于 Submit，但准入更严（保留读取名额）；被拒返回空 token。
    std::shared_ptr<std::atomic<bool>> SubmitQuery(Task task,bool highPriority=false)
    {
        auto token=std::make_shared<std::atomic<bool>>(false);
        {const std::lock_guard<std::mutex> lock(mutex);
            if(m_stopping||TotalLocked()>=maxInFlight-queryReserve)return {};
            (highPriority?m_pendingHigh:m_pendingLow).push_back({std::move(task),token});
        }
        ready.notify_one();
        return token;
    }
    // Submit 返回后先提交调用方状态、释放调用方锁，再通知可能同步重入的宿主。
    void SendPending() noexcept { NotifyPending(false); }
    void SendPendingIfNeeded() noexcept { NotifyPending(true); }
    bool GetIsStopping() {const std::lock_guard<std::mutex> lock(mutex);return m_stopping;}
    // 以下方法由拥有 mutex 的 worker/接管点调用。
    bool GetHasPendingLocked() const noexcept {return !m_pendingHigh.empty()||!m_pendingLow.empty();}
    std::optional<Job> TakeLocked()
    {
        if(m_stopping)return {};
        auto& pending=!m_pendingHigh.empty()?m_pendingHigh:m_pendingLow;
        if(pending.empty())return {};
        auto job=std::move(pending.front());pending.pop_front();
        // 多个只读 worker 可并发消费；按线程登记活动票据，取消与在途计数覆盖全部并发读取。
        m_active[std::this_thread::get_id()]=job.cancelled;return job;
    }
    void FinishLocked() noexcept {m_active.erase(std::this_thread::get_id());}
    void CancelLocked() noexcept
    {
        for(auto& active:m_active)if(active.second)active.second->store(true,std::memory_order_release);
        for(auto* queue:{&m_pendingHigh,&m_pendingLow})for(auto& job:*queue)job.cancelled->store(true,std::memory_order_release);
        m_pendingHigh.clear();m_pendingLow.clear();
    }
    void StopLocked() noexcept {m_stopping=true;CancelLocked();onPending={};}
private:
    void NotifyPending(bool requirePending) noexcept
    {
        try {
            std::function<void()> notify;
            {
                const std::lock_guard<std::mutex> lock(mutex);
                if (m_stopping || (requirePending && !GetHasPendingLocked())) return;
                notify = onPending;
            }
            if (notify) notify();
        } catch (...) {}
    }

    std::size_t TotalLocked() const noexcept {return m_pendingHigh.size()+m_pendingLow.size()+m_active.size();}
    std::deque<Job> m_pendingHigh,m_pendingLow;
    // 键是当前消费线程；TakeLocked/FinishLocked 由同一 worker 线程成对调用。
    std::unordered_map<std::thread::id,std::shared_ptr<std::atomic<bool>>> m_active;
    bool m_stopping=false;
};
} // namespace FeatureInternal
