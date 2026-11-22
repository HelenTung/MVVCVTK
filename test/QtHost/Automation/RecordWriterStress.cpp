// 测试用途：并发压力验证 TestRecordWriter 的记录分发在多写者/读者下不丢记录、不产生悬空引用。
// 三次 0xC0000005 的根因是 onChanged 把 entry.value 的内部引用交给观察者：回调内处理事件/
// 重入 StartRecord 可触发 m_entries 重分配，跨线程并发读写也会与 SetReadTaskTimings 冲突。
// 本用例让 4 个写线程并发 StartRecord/SetProgress/SetComplete，同时有线程反复读 GetRecords/
// GetRecord/GetMeasurements/GetTimings，并在 onChanged 中读键校验传值快照。
#include "RecordWriterStress.h"
#include "Support/TestRecordWriter.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <atomic>
#include <iostream>
#include <thread>
#include <vector>

namespace Manual {
namespace {
constexpr int kWriterThreads = 4;
constexpr int kRecordsPerThread = 500;
}

int RunRecordWriterStress()
{
    TestRecordWriter writer;
    std::atomic<int> callbackCount{0};
    std::atomic<int> callbackFailures{0};
    writer.onChanged = [&](QJsonObject record) {
        // 只接触传值快照：操作号、终态标志、状态与完成计数都必须可解析。
        if (record["operationId"].toString().isEmpty() || !record["isTerminal"].isBool()
            || !record["status"].isString() || !record["completeCount"].isDouble()) {
            ++callbackFailures;
            return;
        }
        ++callbackCount;
    };

    std::atomic<bool> start{false};
    std::atomic<bool> stopReader{false};
    std::atomic<int> readerFailures{0};
    const int expected = kWriterThreads * kRecordsPerThread;

    std::thread reader([&] {
        while (!start.load()) std::this_thread::yield();
        while (!stopReader.load()) {
            const auto all = writer.GetRecords();
            if (!all["records"].isArray() || !all["performance"].isObject()
                || !all["measurements"].isObject()) {
                ++readerFailures;
                continue;
            }
            // 读路径不得把内部引用带出锁；下标越界/并发时返回空对象即可。
            const auto first = writer.GetRecord(1);
            if (!first.isEmpty() && first["operationId"].toString().isEmpty()) ++readerFailures;
            (void)writer.GetRecord(static_cast<std::uint64_t>(expected + 1000));
            (void)writer.GetMeasurements();
            (void)writer.GetTimings();
        }
    });

    std::vector<std::thread> writers;
    writers.reserve(kWriterThreads);
    for (int thread = 0; thread < kWriterThreads; ++thread) {
        writers.emplace_back([&, thread] {
            while (!start.load()) std::this_thread::yield();
            for (int index = 0; index < kRecordsPerThread; ++index) {
                const auto id = writer.StartRecord(QStringLiteral("Stress"),
                    QStringLiteral("Op%1").arg(thread),
                    QJsonObject{{"thread", thread}, {"index", index}},
                    QJsonObject{{"dataRevision", "1:0"}});
                writer.SetAdmission(id, QJsonObject{{"isAccepted", true}});
                writer.SetProgress(id, index % 100);
                writer.SetReadTaskTimings(id, QJsonObject{{"readMs", index}});
                writer.SetComplete(id, QStringLiteral("Succeeded"),
                    QJsonObject{{"value", index}}, QJsonObject{{"dataRevision", "1:0"}});
            }
        });
    }
    start.store(true);
    for (auto& writerThread : writers) writerThread.join();
    stopReader.store(true);
    reader.join();

    int failures = 0;
    const auto records = writer.GetRecords()["records"].toArray();
    if (records.size() != expected) {
        std::cerr << "record count mismatch: " << records.size() << " != " << expected << '\n';
        ++failures;
    }
    for (const auto& value : records) {
        const auto record = value.toObject();
        if (record["operationId"].toString().isEmpty() || !record["isTerminal"].toBool()
            || record["status"].toString() != QStringLiteral("Succeeded")
            || record["completeCount"].toInt() != 1 || !record.contains("result")
            || !record.contains("admission") || !record.contains("readTaskTimings")) {
            ++failures;
        }
    }
    if (callbackFailures.load() != 0) {
        std::cerr << "onChanged snapshot failures: " << callbackFailures.load() << '\n';
        ++failures;
    }
    if (readerFailures.load() != 0) {
        std::cerr << "concurrent read failures: " << readerFailures.load() << '\n';
        ++failures;
    }
    // 每条记录至少一次 StartRecord 回调 + 一次 SetComplete 回调；接纳/进度可能因相同值去重。
    if (callbackCount.load() < expected * 2) {
        std::cerr << "callback count too low: " << callbackCount.load() << '\n';
        ++failures;
    }
    std::cout << "RECORD_WRITER_STRESS writers=" << kWriterThreads
              << " records=" << records.size() << " callbacks=" << callbackCount.load()
              << " failures=" << failures << '\n';
    return failures == 0 ? 0 : 1;
}

int RunRecordWriterReentry()
{
    TestRecordWriter writer;
    int failures = 0;
    int callbacks = 0;
    int callbackDepth = 0;
    bool nestedActionsDone = false;
    std::uint64_t parentId = 0;
    std::uint64_t childId = 0;
    writer.onChanged = [&](QJsonObject record) {
        if (++callbackDepth > 16) { ++failures; --callbackDepth; return; }
        ++callbacks;
        // 查询：回调在锁外，Get* 不得死锁，且返回完整结构。
        const auto all = writer.GetRecords();
        if (!all["records"].isArray() || !all["performance"].isObject()
            || !all["measurements"].isObject()) ++failures;
        bool valid = false;
        const auto id = record["operationId"].toString().toULongLong(&valid);
        if (valid) {
            const auto single = writer.GetRecord(id);
            if (single.isEmpty() || single["operationId"].toString().isEmpty()) ++failures;
        }
        (void)writer.GetMeasurements();
        (void)writer.GetTimings();
        if (!nestedActionsDone) {
            nestedActionsDone = true;
            // 新增：回调内 StartRecord 不应死锁；终态身份仍由 writer 维护。
            childId = writer.StartRecord(QStringLiteral("Reentry"), QStringLiteral("Child"), {}, {});
            // 批量收口：回调内 StopPending 不应死锁；嵌套通知只允许增加计数，不允许改写已定终态。
            writer.StopPending({});
        }
        --callbackDepth;
    };
    parentId = writer.StartRecord(QStringLiteral("Reentry"), QStringLiteral("Parent"), {}, {});
    const auto parent = writer.GetRecord(parentId);
    const auto child = writer.GetRecord(childId);
    if (parent["status"].toString() != QStringLiteral("Stopped") || !parent["isTerminal"].toBool()) ++failures;
    if (child["status"].toString() != QStringLiteral("Stopped") || !child["isTerminal"].toBool()) ++failures;
    // 首终态稳定：迟到 completion 只增加 completeCount/duplicateCompletion，不改写首终态。
    writer.SetComplete(parentId, QStringLiteral("Failed"), {{"message", "late duplicate"}}, {});
    const auto parentAfterDuplicate = writer.GetRecord(parentId);
    if (parentAfterDuplicate["status"].toString() != QStringLiteral("Stopped")
        || !parentAfterDuplicate["isTerminal"].toBool()) ++failures;
    if (parentAfterDuplicate["completeCount"].toInt() != 2
        || !parentAfterDuplicate["duplicateCompletion"].toBool()) ++failures;
    // StopPending 的收集快照只含调用时已存在记录；之后新增的记录不在本次收口范围。
    const auto lateId = writer.StartRecord(QStringLiteral("Reentry"), QStringLiteral("Late"), {}, {});
    const auto late = writer.GetRecord(lateId);
    if (late["isTerminal"].toBool() || late["status"].toString() != QStringLiteral("Sending")) ++failures;
    const auto records = writer.GetRecords()["records"].toArray();
    if (records.size() != 3) {
        std::cerr << "reentry record count mismatch: " << records.size() << " != 3\n";
        ++failures;
    }
    std::cout << "RECORD_WRITER_REENTRY callbacks=" << callbacks
              << " records=" << records.size() << " failures=" << failures << '\n';
    return failures == 0 ? 0 : 1;
}

int RunRecordWriterSurfaceSync()
{
    // R2-4：渐进显示批次在业务终态之后完成；增量合并只允许命中同一 requestId 的
    // 成功 Surface 终态记录，不得改写 completeCount/isTerminal 或串写到旧/失败记录。
    TestRecordWriter writer;
    int failures = 0;
    int callbacks = 0;
    writer.onChanged = [&](QJsonObject record) {
        if (record["operationId"].toString().isEmpty() || !record["isTerminal"].isBool()
            || !record["completeCount"].isDouble()) ++failures;
        ++callbacks;
    };
    const auto displayResult = [](const QString& requestId) {
        return QJsonObject{{"requestId", requestId}, {"isDisplayComplete", false},
            {"hasDisplayFailure", false}, {"displayLoadedBatches", "0"},
            {"displayRequestedBatches", "0"}, {"displayMessage", ""},
            {"hasDisplayGeometry", false}};
    };
    const auto makeRecord = [&](const QString& module, const QString& action, const QString& status,
        const QString& requestId, bool terminal) {
        const auto id = writer.StartRecord(module, action, {{"probe", true}}, {{"dataRevision", "1:0"}});
        if (terminal) writer.SetComplete(id, status, displayResult(requestId), {});
        return id;
    };
    const auto automaticId = makeRecord("Surface", "GlobalAutomatic", "Succeeded", "42", true);
    const auto determineId = makeRecord("Surface", "Determine", "Succeeded", "42", true);
    const auto oldRequestId = makeRecord("Surface", "GlobalAutomatic", "Succeeded", "41", true);
    const auto failedId = makeRecord("Surface", "GlobalAutomatic", "Failed", "42", true);
    const auto otherModuleId = makeRecord("Gap", "Start", "Succeeded", "42", true);
    const auto pendingId = makeRecord("Surface", "GlobalAutomatic", "Succeeded", "42", false);
    const auto numericRequestId = [&] {
        const auto id = writer.StartRecord("Surface", "GlobalAutomatic", {}, {});
        writer.SetComplete(id, "Succeeded", QJsonObject{{"requestId", 42}}, {});
        return id;
    }();
    // 缺键/空键记录：toDouble() 的缺省 0 不能被当作请求号 "0"。
    const auto missingRequestId = [&] {
        const auto id = writer.StartRecord("Surface", "GlobalAutomatic", {}, {});
        writer.SetComplete(id, "Succeeded",
            QJsonObject{{"isDisplayComplete", false}, {"displayLoadedBatches", "0"},
                {"hasDisplayGeometry", false}}, {});
        return id;
    }();
    const auto nullRequestId = [&] {
        const auto id = writer.StartRecord("Surface", "GlobalAutomatic", {}, {});
        writer.SetComplete(id, "Succeeded", QJsonObject{{"requestId", QJsonValue()},
            {"isDisplayComplete", false}, {"displayLoadedBatches", "0"},
            {"hasDisplayGeometry", false}}, {});
        return id;
    }();

    const QJsonObject ready{{"isDisplayComplete", true}, {"hasDisplayFailure", false},
        {"displayLoadedBatches", "5"}, {"displayRequestedBatches", "5"},
        {"displayMessage", ""}, {"hasDisplayGeometry", true}};
    // 缺失/空 requestId 不得被缺省 0 误匹配：更新 "0" 不产生任何回调或字段改写。
    const int callbacksBeforeZero = callbacks;
    writer.UpdateSurfaceDisplayState("0", ready);
    if (callbacks != callbacksBeforeZero) ++failures;
    for (const auto id : {missingRequestId, nullRequestId}) {
        const auto record = writer.GetRecord(id);
        const auto result = record["result"].toObject();
        if (result["isDisplayComplete"].toBool() || result["hasDisplayGeometry"].toBool()
            || result["displayLoadedBatches"].toString() != QLatin1String("0")
            || record["completeCount"].toInt() != 1)
            ++failures;
    }
    // 不同请求号：任何记录都不应变化。
    writer.UpdateSurfaceDisplayState("43", ready);
    const auto unchanged = writer.GetRecord(automaticId)["result"].toObject();
    if (unchanged["isDisplayComplete"].toBool() != false
        || unchanged["displayLoadedBatches"].toString() != QLatin1String("0"))
        ++failures;
    // 同一请求号：仅两条成功 Surface 终态记录与数字形态请求号匹配的第三条被合并。
    const int callbacksBefore = callbacks;
    writer.UpdateSurfaceDisplayState("42", ready);
    if (callbacks - callbacksBefore != 3) {
        std::cerr << "surface sync callback count mismatch: " << (callbacks - callbacksBefore) << '\n';
        ++failures;
    }
    const auto expectMerged = [&](const std::uint64_t id, const bool merged) {
        const auto record = writer.GetRecord(id);
        const auto result = record["result"].toObject();
        if (record["completeCount"].toInt() != 1 || record.contains("duplicateCompletion")
            || result["isDisplayComplete"].toBool() != merged
            || result["hasDisplayGeometry"].toBool() != merged
            || result["displayLoadedBatches"].toString() != (merged ? "5" : "0")) {
            std::cerr << "surface sync record mismatch id=" << id << " merged=" << merged << '\n';
            ++failures;
        }
    };
    expectMerged(automaticId, true);
    expectMerged(determineId, true);
    expectMerged(numericRequestId, true);
    expectMerged(oldRequestId, false);
    expectMerged(failedId, false);
    expectMerged(otherModuleId, false);
    const auto pending = writer.GetRecord(pendingId);
    if (pending["isTerminal"].toBool() || pending["result"].toObject().contains("isDisplayComplete"))
        ++failures;
    // 重复同一状态不产生新回调，也不重复写入。
    const int callbacksAfterFirst = callbacks;
    writer.UpdateSurfaceDisplayState("42", ready);
    if (callbacks != callbacksAfterFirst || writer.GetRecord(automaticId)["completeCount"].toInt() != 1)
        ++failures;
    // 渐进中间态可以覆盖已合并字段，但终态身份保持。
    writer.UpdateSurfaceDisplayState("42", QJsonObject{{"displayLoadedBatches", "3"},
        {"isDisplayComplete", false}});
    const auto partial = writer.GetRecord(automaticId)["result"].toObject();
    if (partial["displayLoadedBatches"].toString() != QLatin1String("3")
        || partial["isDisplayComplete"].toBool()
        || writer.GetRecord(automaticId)["completeCount"].toInt() != 1)
        ++failures;
    std::cout << "RECORD_WRITER_SURFACE_SYNC callbacks=" << callbacks
              << " records=" << writer.GetRecords()["records"].toArray().size()
              << " failures=" << failures << '\n';
    return failures == 0 ? 0 : 1;
}
}
