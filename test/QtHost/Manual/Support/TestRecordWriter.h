// 测试用途：记录功能操作的提交、接纳、真实进度与终态，保留精确修订和单次完成诊断。
#pragma once
#include <QElapsedTimer>
#include <QJsonObject>
#include <QString>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

namespace Manual {
// 记录可由多个线程写入（提交在 owner 线程，进度/终态可能在 worker 线程），
// 所有 entry/timing 读写受 m_mutex 保护；回调只拿锁内快照，在锁外以值调用。
// onChanged 的线程亲和性：在调用 StartRecord/SetAdmission/SetProgress/SetComplete 的线程执行，
// 不保证是 owner 线程；需要 UI 的观察者必须自行投递到 owner 队列（TestWindow 的观察者已按此投递）。
// 重入契约（onChanged 在锁外调用，以下调用不会与 writer 互斥锁死锁）：
// - 查询：GetRecord/GetRecords/GetMeasurements/GetTimings；
// - 新增/更新：StartRecord/SetAdmission/SetProgress/SetReadTaskTimings/SetComplete/SetRendered/AddTiming/StartTiming/StopTiming；
// - 批量收口：StopPending。
// 注意：同一 operation 的自引用更新或 StopPending 会在回调内触发嵌套通知/可能 duplicateCompletion；
// 回调拿到的值快照在返回后仍可安全持有；StopPending 只收口收集时已在 m_entries 的未终态记录，
// 收集后新增的记录不在本次收口范围。观察者需自行去重并避免无限递归。
class TestRecordWriter final {
public:
    std::uint64_t StartRecord(const QString& module, const QString& action,
        const QJsonObject& params, const QJsonObject& source);
    void SetAdmission(std::uint64_t id, const QJsonObject& admission);
    void SetProgress(std::uint64_t id, int percent);
    void SetReadTaskTimings(std::uint64_t id, const QJsonObject& timings);
    void SetComplete(std::uint64_t id, const QString& status,
        const QJsonObject& result, const QJsonObject& current);
    // 渐进显示批次在业务终态之后才完成：只把显示字段合并进同一 requestId 的
    // 成功 Surface 终态记录；不改写 completeCount/isTerminal/首终态，不跨请求/失败记录串写。
    void UpdateSurfaceDisplayState(const QString& requestId, const QJsonObject& display);
    QJsonObject GetRecord(std::uint64_t id) const;
    QJsonObject GetRecords() const;
    QJsonObject GetMeasurements() const;
    // frameDurationUs is the whole-frame render call wall time; it is not a
    // per-view measurement and must not be summed across views.
    void SetRendered(const QString& viewId, const QString& dataRevision, qint64 frameDurationUs);
    // Counts actual rendered callbacks per view; independent of frame timing.
    void AddViewRender(const QString& viewId);
    void AddTiming(const QString& name, qint64 nanoseconds);
    QJsonObject GetTimings() const;
    void StartTiming()
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_timings.clear();
        m_isTiming = true;
    }
    void StopTiming()
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_isTiming = false;
    }
    void StopPending(const QJsonObject& current);
    // 调用方若可能跨线程，必须自行保证回调内不直接触碰仅限 owner 线程的对象。
    std::function<void(QJsonObject)> onChanged;
private:
    struct Entry { QJsonObject value, rendered; QElapsedTimer clock; };
    struct Timing { std::uint64_t count = 0, total = 0, maximum = 0, over16ms = 0; };
    // 以下两个 helper 要求调用方已持有 m_mutex，避免 GetRecords 组装时自锁。
    QJsonObject GetTimingsLocked() const;
    QJsonObject GetMeasurementsLocked() const;
    static void BindLoadRenders(Entry& entry);
    mutable std::mutex m_mutex;
    std::vector<Entry> m_entries;
    std::map<QString, Timing> m_timings;
    std::map<QString, std::uint64_t> m_viewRenderCounts;
    bool m_isTiming = true;
};
// 只在已发生的事件中计时；固定大小累计统计，不投递事件、不写逐帧日志。
class TestTiming final {
public:
    TestTiming(TestRecordWriter& records, QString name) : m_records(records), m_name(std::move(name)) { m_clock.start(); }
    ~TestTiming() { m_records.AddTiming(m_name, m_clock.nsecsElapsed()); }
private:
    TestRecordWriter& m_records;
    QString m_name;
    QElapsedTimer m_clock;
};
}
