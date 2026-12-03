// 测试用途：零件/孔隙批次收纳的验收证据；只读业务目录，截图写指定证据目录。
#include "TestWindow.h"
#include "Modules/ModulePanel.h"
#include "Modules/PartInput.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QTextStream>
#include <QThread>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <algorithm>
#include <cmath>
#include <iostream>
namespace Manual {
namespace {
void PumpFor(int ms)
{
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
}
bool WaitFor(const std::function<bool()>& predicate, int timeoutMs)
{
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (predicate()) return true;
        PumpFor(50);
    }
    return predicate();
}
QJsonArray SortedParts(const QJsonObject& state)
{
    std::vector<QJsonObject> values;
    for (const auto value : state["parts"].toArray()) values.push_back(value.toObject());
    std::sort(values.begin(), values.end(), [](const QJsonObject& a, const QJsonObject& b) {
        return a["volumeMM3"].toDouble() > b["volumeMM3"].toDouble(); });
    QJsonArray parts; for (const auto& value : values) parts.append(value);
    return parts;
}
}
void TestWindow::RunPartBatches(const QString& outputDir)
{
    QDir().mkpath(outputDir);
    QDir dir(outputDir);
    QFile file(dir.filePath("part-batches.log"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) { std::cout << "PARTBATCH no-log" << '\n'; return; }
    QTextStream log(&file); log.setCodec("UTF-8");
    const auto note = [&](const QString& text) {
        log << text << '\n'; log.flush();
        std::cout << text.toStdString() << '\n';
    };
    const auto shot = [&](const QString& name) {
        QCoreApplication::processEvents();
        const auto pixmap = grab();
        const auto path = dir.filePath(name + ".png");
        const bool saved = pixmap.save(path);
        note(QString("SHOT %1 saved=%2 %3x%4").arg(path).arg(saved ? 1 : 0).arg(pixmap.width()).arg(pixmap.height()));
    };
    auto* tree = findChild<QTreeWidget*>("workbenchObjects");
    const auto dumpTree = [&](const QString& tag) {
        if (!tree) { note("TREE missing"); return; }
        std::function<void(QTreeWidgetItem*, int)> walk = [&](QTreeWidgetItem* item, int depth) {
            const auto node = item->data(0, Qt::UserRole).toJsonObject();
            if (depth <= 3)
                note(QString("TREE %1 depth=%2 kind=%3 id=%4 title=%5 check=%6")
                    .arg(tag).arg(depth).arg(node["kind"].toString()).arg(node["id"].toString())
                    .arg(item->text(0)).arg(static_cast<int>(item->checkState(0))));
            // 零件数可能很多，只展开批次层以下的少量样本。
            const int limit = node["kind"] == "part-batch" ? 5 : item->childCount();
            for (int index = 0; index < item->childCount() && index < limit; ++index) walk(item->child(index), depth + 1);
        };
        for (int index = 0; index < tree->topLevelItemCount(); ++index) walk(tree->topLevelItem(index), 0);
    };
    const auto batchItems = [&]() {
        QList<QTreeWidgetItem*> values;
        if (!tree) return values;
        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            const auto node = (*it)->data(0, Qt::UserRole).toJsonObject();
            if (node["kind"] == "part-batch" && node["actions"].toArray().contains("RenameBatch")) values.append(*it);
        }
        return values;
    };
    auto* part = GetModule("Part");
    if (!part) { note("PART page missing"); return; }
    ShowPage("part"); PumpFor(300);
    const auto input = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!part->GetObservedState()["hasCurrentParts"].toBool() || part->GetObservedState()["parts"].toArray().isEmpty()) {
        const auto startWith = [&](const QJsonValue& threshold) {
            auto startParams = part->GetActionParameters("Start");
            startParams["minPartVoxels"] = "1";
            if (!threshold.isNull()) startParams["threshold"] = threshold;
            part->SendAction("Start", startParams);
            WaitFor([&] { return !part->GetHasPending(); }, 600000);
            part->Observe();
            return part->GetObservedState()["parts"].toArray().size();
        };
        int count = startWith(QJsonValue(QJsonValue::Null));
        if (count == 0 && input) {
            // 默认阈值可能高于数据实体；证据数据按灰度分位逐档下调，仍使用同一分割接口。
            const double low = input->scalarRange[0], high = input->scalarRange[1];
            for (const double fraction : {0.15, 0.05, 0.02}) {
                count = startWith(low + (high - low) * fraction);
                if (count > 0) break;
                note(QString("START retry threshold_ratio=%1 parts=0").arg(fraction));
            }
        }
        note(QString("START parts=%1").arg(count));
    }
    // Stage-14：逐件复选框必须齐全，对象树不得再出现历史分割结果容器。
    const auto notePartTree = [&](const QString& tag) {
        if (!tree) { note(tag + " TREE missing"); return; }
        int partRows = 0, checkable = 0, historyRows = 0;
        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            const auto node = (*it)->data(0, Qt::UserRole).toJsonObject();
            if (node["kind"] == QStringLiteral("part-history")
                || (*it)->text(0).startsWith(QStringLiteral("历史分割结果"))) ++historyRows;
            if (node["kind"] == QStringLiteral("part")) {
                ++partRows;
                if ((*it)->flags() & Qt::ItemIsUserCheckable) ++checkable;
            }
        }
        note(QString("%1 PART_TREE parts=%2 checkable=%3 history=%4")
            .arg(tag).arg(partRows).arg(checkable).arg(historyRows));
    };
    PumpFor(600);
    dumpTree("start");
    notePartTree("start");
    shot("01-after-start");

    const auto splitOnce = [&](int attempt) {
        const auto state = part->GetObservedState();
        const auto parts = SortedParts(state);
        if (parts.size() <= attempt || !input) return false;
        const auto source = parts[attempt].toObject();
        const auto extent = source["extent"].toArray();
        const auto centroid = source["centroidSourceMM"].toArray();
        if (extent.size() < 6 || centroid.size() < 3) return false;
        std::array<int, 3> lo{extent[0].toInt(), extent[2].toInt(), extent[4].toInt()};
        std::array<int, 3> hi{extent[1].toInt(), extent[3].toInt(), extent[5].toInt()};
        std::array<int, 3> center{};
        for (int axis = 0; axis < 3; ++axis) {
            const double index = input->spacing[axis] != 0.0 ? (centroid[axis].toDouble() - input->origin[axis]) / input->spacing[axis] : 0.0;
            center[axis] = std::clamp(static_cast<int>(std::lround(index)), lo[axis], hi[axis]);
        }
        int axis = 0; for (int i = 1; i < 3; ++i) if (hi[i] - lo[i] > hi[axis] - lo[axis]) axis = i;
        (void)axis;
        // 质心不一定在实体内（空腔/薄壁）；按包围盒分位点展开候选，逐组尝试直到预览接纳。
        std::vector<std::array<int, 3>> bases{center};
        for (int fx : {1, 2, 3}) for (int fy : {1, 2, 3}) for (int fz : {1, 2, 3}) {
            bases.push_back({lo[0] + (hi[0] - lo[0]) * fx / 4,
                lo[1] + (hi[1] - lo[1]) * fy / 4, lo[2] + (hi[2] - lo[2]) * fz / 4});
        }
        const auto trySplit = [&](const std::array<int, 3>& first, const std::array<int, 3>& second) {
            QJsonArray seeds;
            seeds.append(QJsonObject{{"imageIndex", QJsonArray{first[0], first[1], first[2]}}, {"target", "1"}});
            seeds.append(QJsonObject{{"imageIndex", QJsonArray{second[0], second[1], second[2]}}, {"target", "2"}});
            auto params = part->GetActionParameters("Split");
            params["target"] = source["binding"];
            params["expectedLabelMap"] = "current";
            params["expectedCatalogRevision"] = "current";
            params["seeds"] = seeds;
            params["barriers"] = QJsonArray{};
            QString status, message;
            try {
                part->SendAction("Split", params, [&status, &message](const QString& value, const QJsonObject& result) {
                    status = value; message = result["message"].toString(); });
            } catch (const std::exception& error) {
                note(QString("SPLIT throw %1").arg(QString::fromUtf8(error.what()))); return false;
            }
            WaitFor([&] { return !status.isEmpty() && !part->GetHasPending(); }, 120000);
            if (status != "PreviewReady") return false;
            QString commit;
            part->SendAction("Commit", {{"previewId", "current"}}, [&commit](const QString& value, const QJsonObject&) { commit = value; });
            WaitFor([&] { return !commit.isEmpty() && !part->GetHasPending(); }, 300000);
            note(QString("COMMIT status=%1").arg(commit));
            return commit == "Succeeded" || commit == "SucceededWithDisplayFailure";
        };
        int tried = 0;
        for (const auto& base : bases) {
            if (tried >= 24) break;
            for (int shift = 0; shift < 3; ++shift) {
                if (tried >= 24) break;
                auto neighbor = base;
                if (hi[shift] <= lo[shift]) continue;
                neighbor[shift] = base[shift] < hi[shift] ? base[shift] + 1 : base[shift] - 1;
                if (neighbor == base) continue;
                ++tried;
                if (trySplit(base, neighbor)) return true;
            }
        }
        note(QString("SPLIT exhausted attempts=%1").arg(tried));
        return false;
    };

    int splitRuns = 0;
    for (int attempt = 0; attempt < 6 && splitRuns < 2; ++attempt) {
        if (!splitOnce(attempt)) continue;
        ++splitRuns;
        PumpFor(300);
        note(QString("SPLIT_DONE run=%1 batches=%2").arg(splitRuns).arg(batchItems().size()));
        dumpTree(QString("split%1").arg(splitRuns));
        shot(QString("02-split-%1").arg(splitRuns));
    }
    if (splitRuns < 2) note("SPLIT count short");
    notePartTree("split");

    auto batches = batchItems();
    if (!batches.isEmpty()) {
        // 取成员最多的批次，作为整批显隐的真实上限测量。
        QTreeWidgetItem* largest = nullptr;
        for (auto* item : batches) if (!largest || item->childCount() > largest->childCount()) largest = item;
        const auto first = largest;
        if (first->checkState(0) != Qt::Checked) {
            // 先确保批次为全显示，再测一次隐藏的完整耗时。
            first->setCheckState(0, Qt::Checked);
            WaitFor([&] { return !part->GetHasPending(); }, 10000);
            PumpFor(300);
        }
        const auto current = [&]() -> QTreeWidgetItem* {
            QTreeWidgetItem* pick = nullptr;
            for (auto* item : batchItems()) if (!pick || item->childCount() > pick->childCount()) pick = item;
            return pick;
        };
        auto* measured = current();
        if (!measured) { note("BATCH missing"); return; }
        int flagged = 0, visibleCount = 0;
        for (int index = 0; index < measured->childCount(); ++index) {
            const auto leaf = measured->child(index)->data(0, Qt::UserRole).toJsonObject();
            if (leaf["partVisible"].isBool()) ++flagged;
            if (leaf["partVisible"].toBool(true)) ++visibleCount;
        }
        note(QString("BATCH_STATE check=%1 children=%2 flagged=%3 visible=%4 isVisible=%5")
            .arg(static_cast<int>(measured->checkState(0))).arg(measured->childCount()).arg(flagged).arg(visibleCount)
            .arg(measured->data(0, Qt::UserRole).toJsonObject()["isVisible"].toBool()));
        const auto measuredId = measured->data(0, Qt::UserRole).toJsonObject()["batchId"].toString();
        const auto memberKeys = [&]() {
            QStringList values;
            for (int index = 0; index < measured->childCount(); ++index)
                values.append(GetPartStableKey(measured->child(index)->data(0, Qt::UserRole).toJsonObject()["binding"].toObject()));
            return values;
        }();
        QElapsedTimer timer; timer.start();
        measured->setCheckState(0, Qt::Unchecked);
        const qint64 applyMs = timer.elapsed();
        part->Observe();
        WaitFor([&] {
            const auto parts = part->GetObservedState()["parts"].toArray();
            for (const auto value : parts) {
                const auto partJson = value.toObject();
                const auto key = GetPartStableKey(partJson["binding"].toObject());
                if (memberKeys.contains(key) && partJson["visible"].toBool(true)) return false;
            }
            return true;
        }, 10000);
        const qint64 totalMs = timer.elapsed();
        note(QString("BATCH_HIDE members=%1 apply_ms=%2 total_ms=%3").arg(memberKeys.size()).arg(applyMs).arg(totalMs));
        shot("03-batch-hidden");
        // 每次零件状态提交都会推进目录修订，树项身份随之重建；之后一律重新查找。
        auto findLastBatch = [&]() -> QTreeWidgetItem* {
            const auto items = batchItems();
            return items.isEmpty() ? nullptr : items.last();
        };
        auto findByBatchId = [&](const QString& id) -> QTreeWidgetItem* {
            for (auto* item : batchItems())
                if (item->data(0, Qt::UserRole).toJsonObject()["batchId"].toString() == id) return item;
            return nullptr;
        };
        // 恢复被测批次本身，而不是排序最后的那个批次；同时测一次显示方向耗时。
        if (auto* restore = findByBatchId(measuredId)) {
            QElapsedTimer showTimer; showTimer.start();
            restore->setCheckState(0, Qt::Checked);
            const qint64 showApply = showTimer.elapsed();
            part->Observe();
            WaitFor([&] {
                const auto parts = part->GetObservedState()["parts"].toArray();
                for (const auto value : parts) {
                    const auto partJson = value.toObject();
                    if (memberKeys.contains(GetPartStableKey(partJson["binding"].toObject()))
                        && !partJson["visible"].toBool(true)) return false;
                }
                return true;
            }, 10000);
            note(QString("BATCH_SHOW members=%1 apply_ms=%2 total_ms=%3")
                .arg(memberKeys.size()).arg(showApply).arg(showTimer.elapsed()));
        }
        WaitFor([&] { return !part->GetHasPending(); }, 10000);
        PumpFor(300);
        const auto renamed = QString("零件拆分结果（改名）");
        if (auto* renameTarget = findLastBatch()) renameTarget->setText(0, renamed);
        WaitFor([&] { return !part->GetHasPending(); }, 10000);
        PumpFor(300);
        bool found = false;
        for (auto* item : batchItems()) found = found || item->text(0).startsWith(renamed);
        note(QString("BATCH_RENAME ok=%1").arg(found ? 1 : 0));
        dumpTree("rename");
        shot("04-renamed");
    }

    auto* gap = GetModule("Gap");
    if (gap) {
        ShowPage("gap"); PumpFor(300);
        // 数据没有闭合孔隙时结果集为空；依次尝试更低的材料阈值后再判定。
        for (const double ratio : {0.5, 0.25, 0.12}) {
            auto params = gap->GetActionParameters("Start");
            params["isoMode"] = "DataRangeRatio";
            params["dataRangeRatio"] = ratio;
            QString gapStatus;
            gap->SendAction("Start", params, [&gapStatus](const QString& value, const QJsonObject&) { gapStatus = value; });
            const bool finished = WaitFor([&] { return !gapStatus.isEmpty() && !gap->GetHasPending(); }, 180000);
            gap->Observe();
            const auto state = gap->GetObservedState();
            note(QString("GAP ratio=%1 status=%2 finished=%3 result=%4 name=%5")
                .arg(ratio).arg(gapStatus).arg(finished ? 1 : 0).arg(state["resultSet"].toString())
                .arg(state["gapBatchName"].toString()));
            if (state["hasResult"].toBool()) break;
        }
        PumpFor(500);
        dumpTree("gap");
        shot("05-gap-batch");
    }
    note("PARTBATCH done");
}
}
