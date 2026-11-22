// 测试用途：记录功能操作的提交、接纳、真实进度与终态，保留精确修订和单次完成诊断。
#include "TestRecordWriter.h"
#include "ProcessMeasurements.h"
#include <QDateTime>
#include <QJsonArray>

namespace Manual {
// 约定：entry/timing 的每次读写都在 m_mutex 内完成；onChanged 只在锁外调用，
// 且传锁内复制出的值快照。旧实现把 entry.value 的引用交给观察者：回调内处理事件/
// 重入 StartRecord 会触发 m_entries 重分配使该引用悬空，跨线程并发读还会与
// SetReadTaskTimings 的 QJsonObject 写冲突；值快照同时消除这两类失效。
std::uint64_t TestRecordWriter::StartRecord(const QString& module, const QString& action,
    const QJsonObject& params, const QJsonObject& source)
{
    std::uint64_t id = 0;
    QJsonObject snapshot;
    std::function<void(QJsonObject)> callback;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        id = m_entries.size() + 1;
        Entry entry;
        entry.clock.start();
        entry.value = {{"operationId", QString::number(id)}, {"session", "1"},
            {"module", module}, {"action", action}, {"parameters", params}, {"source", source},
            {"startedUtc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {"hostUpdatesAtStart", static_cast<double>(m_timings["Host.Update"].count)},
            {"status", "Sending"}, {"completeCount", 0}, {"isTerminal", false}, {"memoryAtStart", GetProcessMeasurements()}};
        m_entries.push_back(std::move(entry));
        snapshot = m_entries.back().value;
        callback = onChanged;
    }
    if (callback) callback(std::move(snapshot));
    return id;
}
void TestRecordWriter::SetAdmission(std::uint64_t id, const QJsonObject& admission)
{
    QJsonObject snapshot;
    std::function<void(QJsonObject)> callback;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        if (id == 0 || id > m_entries.size()) return;
        auto& entry = m_entries[id - 1];
        auto& value = entry.value;
        auto merged = value["admission"].toObject();
        const auto previous = merged;
        for (auto it = admission.begin(); it != admission.end(); ++it) merged[it.key()] = it.value();
        value["admission"] = merged;
        // 同步完成后仍保存接纳详情，但不再追加“等待结果”或重复终态日志。
        if (!value["isTerminal"].toBool() && merged["isAccepted"].toBool()) {
            value["status"] = "AcceptedPending";
            value["elapsedMs"] = QString::number(entry.clock.elapsed());
            if (merged != previous) {
                snapshot = value;
                callback = onChanged;
            }
        }
    }
    if (callback) callback(std::move(snapshot));
}
void TestRecordWriter::SetProgress(std::uint64_t id, int percent)
{
    QJsonObject snapshot;
    std::function<void(QJsonObject)> callback;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        if (id == 0 || id > m_entries.size() || percent < 0 || percent > 100) return;
        auto& entry = m_entries[id - 1];
        if (entry.value["isTerminal"].toBool()) return;
        const QJsonObject progress{{"percent", percent}};
        if (entry.value["progress"].toObject() == progress) return;
        entry.value["progress"] = progress;
        entry.value["elapsedMs"] = QString::number(entry.clock.elapsed());
        snapshot = entry.value;
        callback = onChanged;
    }
    if (callback) callback(std::move(snapshot));
}
void TestRecordWriter::SetReadTaskTimings(std::uint64_t id, const QJsonObject& timings)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    if(id==0 || id>m_entries.size())return;
    // 所属线程在交付终态前补齐诊断，由随后 SetComplete 一次性通知观察者。
    m_entries[id-1].value["readTaskTimings"]=timings;
}
void TestRecordWriter::SetComplete(std::uint64_t id, const QString& status,
    const QJsonObject& result, const QJsonObject& current)
{
    QJsonObject snapshot;
    std::function<void(QJsonObject)> callback;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        if (id == 0 || id > m_entries.size()) return;
        auto& entry = m_entries[id - 1];
        const int count = entry.value["completeCount"].toInt() + 1;
        entry.value["completeCount"] = count;
        if (count == 1) {
            entry.value["status"] = status;
            entry.value["result"] = result;
            entry.value["isTerminal"] = true;
            entry.value["elapsedMs"] = QString::number(entry.clock.elapsed());
            entry.value["hostUpdatesAtComplete"] = static_cast<double>(m_timings["Host.Update"].count);
            entry.value["current"] = current;
            entry.value["memoryAtComplete"] = GetProcessMeasurements();
            const auto source = entry.value["source"].toObject();
            entry.value["isSourceChanged"] = source["dataRevision"] != current["dataRevision"];
            BindLoadRenders(entry);
        } else entry.value["duplicateCompletion"] = true;
        snapshot = entry.value;
        callback = onChanged;
    }
    if (callback) callback(std::move(snapshot));
}
void TestRecordWriter::UpdateSurfaceDisplayState(const QString& requestId, const QJsonObject& display)
{
    if (requestId.isEmpty() || display.isEmpty()) return;
    // 只看本模块定义过的显示字段，不让调用方的任意键覆盖记录结果。
    static const char* const allowedKeys[] = {"isDisplayComplete", "hasDisplayFailure",
        "displayLoadedBatches", "displayRequestedBatches", "displayMessage", "hasDisplayGeometry"};
    std::vector<QJsonObject> snapshots;
    std::function<void(QJsonObject)> callback;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& entry : m_entries) {
            auto& value = entry.value;
            if (value["module"].toString() != QLatin1String("Surface")) continue;
            const auto action = value["action"].toString();
            if (action != QLatin1String("GlobalAutomatic") && action != QLatin1String("Determine"))
                continue;
            // 只更新成功终态记录：失败/取消/未终态记录保持原样，避免新任务显示状态串写。
            if (!value["isTerminal"].toBool()) continue;
            const auto status = value["status"].toString();
            if (status != QLatin1String("Succeeded")
                && status != QLatin1String("SucceededWithDisplayFailure")) continue;
            auto result = value["result"].toObject();
            const auto recordRequest = result["requestId"];
            // 缺失/空请求号绝不参与匹配：toDouble() 的缺省 0 不能把无键记录误并到 "0"。
            if (recordRequest.isUndefined() || recordRequest.isNull()) continue;
            const auto recordRequestText = recordRequest.isString()
                ? recordRequest.toString()
                : QString::number(static_cast<qulonglong>(recordRequest.toDouble()));
            if (recordRequestText != requestId) continue;
            bool changed = false;
            for (const auto* key : allowedKeys) {
                if (!display.contains(key)) continue;
                const auto next = display.value(key);
                if (result.value(key) == next) continue;
                result[key] = next;
                changed = true;
            }
            if (!changed) continue;
            value["result"] = result;
            // completeCount/isTerminal 不动：增量合并不得触发 duplicateCompletion。
            snapshots.push_back(value);
            callback = onChanged;
        }
    }
    if (callback)
        for (const auto& snapshot : snapshots) callback(snapshot);
}
QJsonObject TestRecordWriter::GetRecord(std::uint64_t id) const
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    return id > 0 && id <= m_entries.size() ? m_entries[id - 1].value : QJsonObject{};
}
QJsonObject TestRecordWriter::GetRecords() const
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    QJsonArray values;
    for (const auto& entry : m_entries) values.append(entry.value);
    return {{"schema", "qt-feature-test-1"}, {"codeHead", MANUAL_CODE_HEAD},
        {"buildConfig", MANUAL_BUILD_CONFIG}, {"sourceFingerprint", MANUAL_SOURCE_FINGERPRINT}, {"records", values},
        {"performance", GetTimingsLocked()}, {"measurements", GetMeasurementsLocked()}};
}
void TestRecordWriter::SetRendered(const QString& viewId, const QString& dataRevision, qint64 frameDurationUs)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    for (auto it = m_entries.rbegin(); it != m_entries.rend(); ++it) {
        auto& value = it->value;
        if (value["module"] != "Data" || value["action"] != "Load") continue;
        if (dataRevision.isEmpty()) return;
        if (value["isTerminal"].toBool() && (value["status"] != "Succeeded"
            || value["current"].toObject()["dataRevision"] != dataRevision)) continue;
        // 每个视窗仅保存当前修订的首次事件。先绘制、后收到加载终态也保留真实顺序。
        const auto previous = it->rendered[viewId].toObject();
        if (previous["dataRevision"] != dataRevision)
            it->rendered[viewId] = QJsonObject{{"dataRevision", dataRevision},
                {"requestToRenderReturnMs", QString::number(it->clock.elapsed())},
                {"renderMeasurementScope", "frame"},
                {"frameRenderCallMs", frameDurationUs / 1000.0}};
        BindLoadRenders(*it);
        return;
    }
}
void TestRecordWriter::AddViewRender(const QString& viewId)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ++m_viewRenderCounts[viewId];
}
void TestRecordWriter::BindLoadRenders(Entry& entry)
{
    const auto& value = entry.value;
    if (value["module"] != "Data" || value["action"] != "Load" || value["status"] != "Succeeded") return;
    QJsonObject views;
    const auto current = value["current"].toObject();
    const auto revision = current["dataRevision"];
    for (auto it = entry.rendered.begin(); it != entry.rendered.end(); ++it) {
        auto measured = it.value().toObject();
        if (measured["dataRevision"] != revision) continue;
        const auto difference = measured["requestToRenderReturnMs"].toString().toLongLong() - value["elapsedMs"].toString().toLongLong();
        measured["completeToRenderReturnMs"] = QString::number(difference);
        measured["renderBeforeCompleteNotification"] = difference < 0;
        views[it.key()] = measured;
    }
    entry.value["firstRenderedViews"] = views;
}
QJsonObject TestRecordWriter::GetMeasurements() const
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    return GetMeasurementsLocked();
}
QJsonObject TestRecordWriter::GetMeasurementsLocked() const
{
    QJsonObject result{{"memory", GetProcessMeasurements()}, {"renderBoundary", "Host/VTK Render call return; GPU completion and screen presentation are not measured"}};
    QJsonObject viewRenders;
    for (const auto& item : m_viewRenderCounts)
        viewRenders[item.first] = static_cast<double>(item.second);
    result["viewRenders"] = viewRenders;
    for (auto it = m_entries.rbegin(); it != m_entries.rend(); ++it)
        if (it->value["module"] == "Data" && it->value["action"] == "Load"
            && (!it->value["isTerminal"].toBool() || it->value["status"] == "Succeeded")) {
            result["load"] = QJsonObject{{"operationId", it->value["operationId"]}, {"status", it->value["status"]},
                {"requestToCompleteMs", it->value["elapsedMs"]}, {"firstRenderedViews", it->value["firstRenderedViews"]}};
            break;
        }
    return result;
}
void TestRecordWriter::AddTiming(const QString& name, qint64 nanoseconds)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_isTiming) return;
    auto& timing = m_timings[name]; const auto elapsed = static_cast<std::uint64_t>(qMax(qint64(0), nanoseconds));
    ++timing.count; timing.total += elapsed; timing.maximum = qMax(timing.maximum, elapsed);
    if (elapsed > 16000000) ++timing.over16ms;
}
QJsonObject TestRecordWriter::GetTimings() const
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    return GetTimingsLocked();
}
QJsonObject TestRecordWriter::GetTimingsLocked() const
{
    QJsonObject result;
    for (const auto& entry : m_timings) {
        const auto& t = entry.second;
        result[entry.first] = QJsonObject{{"count", static_cast<double>(t.count)}, {"totalMs", t.total / 1e6},
            {"meanMs", t.count ? t.total / 1e6 / t.count : 0.0}, {"maxMs", t.maximum / 1e6}, {"over16ms", static_cast<double>(t.over16ms)}};
    }
    return result;
}
void TestRecordWriter::StopPending(const QJsonObject& current)
{
    std::vector<std::uint64_t> pending;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        for (std::size_t index = 0; index < m_entries.size(); ++index)
            if (!m_entries[index].value["isTerminal"].toBool()) pending.push_back(index + 1);
    }
    // 锁外逐个收口；SetComplete 自身加锁，且不持有锁调用观察者。
    for (const auto id : pending)
        SetComplete(id, "Stopped", {{"message", "会话已停止；此操作未在停止前观察到正常终态"}}, current);
}
}
