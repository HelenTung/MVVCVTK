// 测试用途：不经过旧工作台，直接用孔隙 Feature、原生结果读取器和报告窗口验证
// 边界/混合合成场景的统计、历史结果页身份、过滤后正式编号和 CSV 单元格语义。
#include "GapReportTests.h"

#include "../../TestDataPort.h"
#include "Support/BusinessReport.h"
#include "Support/JsonInput.h"
#include "Support/ReferenceDataSource.h"
#include "Support/ReportDocument.h"
#include "Support/ResultReport.h"

#include "Host/GapHostFeature.h"
#include "Host/Internal/SdkFeatureTestAccess.h"
#include "Render/Contracts/FeatureOverlay.h"
#include "Render/Contracts/OverlayService.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QTemporaryDir>

#include <vtkImageData.h>
#include <vtkSmartPointer.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Manual {
namespace {

constexpr int kSide = 11;
constexpr std::size_t kVoxelCount = std::size_t(kSide) * kSide * kSide;

void Require(const bool value, const char* message)
{
    if (!value) throw std::runtime_error(message);
}

class ReportOverlay final : public OverlayService {
public:
    bool AttachOverlay(std::shared_ptr<FeatureOverlay> overlay) override
    {
        if (!overlay) return false;
        overlays.push_back(std::move(overlay));
        return true;
    }
    void RemoveOverlay(std::shared_ptr<FeatureOverlay> overlay) noexcept override
    {
        overlays.erase(std::remove(overlays.begin(), overlays.end(), overlay), overlays.end());
    }
    void ClearOverlays() noexcept override { overlays.clear(); }

private:
    std::vector<std::shared_ptr<FeatureOverlay>> overlays;
};

class ReportViews final : public FeatureViewDirectory {
public:
    std::shared_ptr<ReportOverlay> overlay = std::make_shared<ReportOverlay>();
    std::vector<HostFeatureView> GetViews(const HostViewTargets&) const override
    {
        return {{"gap-report", HostRenderViewRole::Primary3D}};
    }
    std::shared_ptr<FeatureViewService> GetFeaturePort(const std::string&) const override { return {}; }
    std::shared_ptr<OverlayService> GetOverlayPort(const std::string&) const override { return overlay; }
    std::optional<HostInputView> GetInputView(const HostViewTarget&) const override { return {}; }
};

class ReportControl final : public FeatureHostControl {
public:
    std::uint64_t GetAttachmentId() const noexcept override { return 1; }
    bool AttachInput(HostInputBinding) override { return true; }
    bool DetachInput(std::string_view) override { return true; }
    bool SetActiveViews(const std::vector<std::string>&) override { return true; }
    bool SetViewStatus(const std::vector<std::string>&, const std::string&) override { return true; }
    bool SendSceneDelta(FeatureSceneDelta) override { return true; }
    bool SendOwnerComplete(std::function<void()> complete) override
    {
        // Gap 的完成投递可能来自分析 worker，不能无锁写 owner 侧容器。
        const std::lock_guard<std::mutex> lock(m_mutex);
        pending.push_back(std::move(complete));
        return true;
    }
    void Drain()
    {
        std::vector<std::function<void()>> ready;
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            ready.swap(pending);
        }
        for (auto& complete : ready) complete();
    }

private:
    std::mutex m_mutex;
    std::vector<std::function<void()>> pending;
};

GapHostStartParams GetStartParams(const bool filter, const double minVolumeMM3)
{
    GapHostStartParams start;
    start.targetViews.viewIds = {"gap-report"};
    start.surface.isoMode = GapIsoMode::AbsoluteValue;
    start.surface.absoluteIsoValue = 50.0;
    start.surface.backgroundMean = 0.0f;
    start.surface.materialMean = 100.0f;
    start.voidParams.isFilterEnabled = filter;
    start.voidParams.minVolumeMM3 = minVolumeMM3;
    return start;
}

GapHostConfig GetConfig(const bool filter)
{
    GapHostConfig config;
    config.defaultStart = GetStartParams(filter, filter ? 9.0 : 0.0);
    config.inputViews.viewIds = {"gap-report"};
    config.keys.switchOverlay.keyCode = 'j';
    config.keys.exit.keySym = "Escape";
    return config;
}

// 返回与旧工作台完成记录相同的统计 JSON 形状，供报告提供者读取。
QJsonObject GetStatisticsJson(const GapStatistics& value)
{
    return {{"objectVoxels", QString::number(value.objectVoxelCount)}, {"voidVoxels", QString::number(value.voidVoxelCount)},
        {"objectVolumeMM3", value.objectVolumeMM3}, {"voidVolumeMM3", value.voidVolumeMM3},
        {"porosityRatio", value.isPorosityAvailable ? QJsonValue(value.porosityRatio) : QJsonValue()},
        {"porosityAvailable", value.isPorosityAvailable}, {"evaluationVoxels", QString::number(value.evaluationVoxelCount)},
        {"actualSupportVoxels", QString::number(value.actualSupportVoxelCount)},
        {"voidCount", QString::number(value.voidCount)}, {"boundaryUncertainCount", QString::number(value.boundaryUncertainCount)},
        {"boundaryUncertainVoxels", QString::number(value.boundaryUncertainVoxelCount)},
        {"boundaryUncertainVolumeMM3", value.boundaryUncertainVolumeMM3}};
}

QJsonObject GetRecord(const std::uint64_t operationId, const GapHostResult& result)
{
    auto summary = GetStatisticsJson(result.statistics);
    summary["source"] = GetRefText(result.sourceRevision);
    summary["voidTable"] = GetRefText(result.voidTable);
    summary["resultSet"] = GetRefText(result.resultSet);
    summary["commitId"] = QString::number(result.commitId);
    const bool committed = result.status == GapResultStatus::Succeeded
        || result.status == GapResultStatus::SucceededWithDisplayFailure;
    return {{"module", "Gap"}, {"action", "Start"}, {"operationId", QString::number(operationId)},
        {"status", committed ? (result.status == GapResultStatus::Succeeded ? "Succeeded" : "SucceededWithDisplayFailure")
                             : "Failed"},
        {"isTerminal", true}, {"completeCount", 1}, {"result", summary}};
}

bool RunGap(const std::shared_ptr<GapHostFeature>& feature, const GapHostStartParams& start,
    ReportControl& control, GapHostResult& completed)
{
    GapHostRequest request;
    request.action = GapHostAction::Start;
    request.start = start;
    int callbacks = 0;
    const auto admission = feature->SendRequest(std::move(request), [&](GapHostResult result) {
        completed = std::move(result);
        ++callbacks;
    });
    if (admission.status != GapAdmissionStatus::Accepted) return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (callbacks == 0 && std::chrono::steady_clock::now() < deadline) {
        HostTestSupport::Tick(feature);
        control.Drain();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return callbacks == 1
        && (completed.status == GapResultStatus::Succeeded
            || completed.status == GapResultStatus::SucceededWithDisplayFailure);
}

// 合成 11^3 体：100 为材料、0 为孔；原点 0、间距 1 mm，体素体积 1 mm^3。
// 精确裁切移除中心 (6,5,5)、半径 1.25 的球域；体素中心落在球内记为无效。
void PublishSynthetic(TestDataPort& data, const bool mixed)
{
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(kSide, kSide, kSide);
    image->SetSpacing(1.0, 1.0, 1.0);
    image->SetOrigin(0.0, 0.0, 0.0);
    image->AllocateScalars(VTK_FLOAT, 1);
    auto* values = static_cast<float*>(image->GetScalarPointer());
    std::fill_n(values, kVoxelCount, 100.0f);
    const auto index = [](const int x, const int y, const int z) {
        return x + kSide * (y + kSide * z);
    };
    const auto hole = [&](const int x0, const int x1, const int y0, const int y1, const int z0, const int z1) {
        for (int z = z0; z <= z1; ++z) for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) values[index(x, y, z)] = 0.0f;
    };
    // 27 体素孔与无效球域的 (5,5,5) 体素面接触，因此整体边界不确定。
    hole(2, 4, 4, 6, 4, 6);
    // 两个 2^3 确定孔在扫描顺序中夹住边界孔，过滤后正式编号不连续。
    if (mixed) {
        hole(1, 2, 1, 2, 1, 2);
        hole(7, 8, 7, 8, 7, 8);
    }
    auto mask = vtkSmartPointer<vtkImageData>::New();
    mask->CopyStructure(image);
    mask->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    auto* validity = static_cast<unsigned char*>(mask->GetScalarPointer());
    std::fill_n(validity, kVoxelCount, static_cast<unsigned char>(255));
    for (int z = 0; z < kSide; ++z) for (int y = 0; y < kSide; ++y) for (int x = 0; x < kSide; ++x) {
        const double dx = x - 6.0, dy = y - 5.0, dz = z - 5.0;
        if (dx * dx + dy * dy + dz * dz <= 1.25 * 1.25) validity[index(x, y, z)] = 0;
    }
    image->Modified();
    mask->Modified();
    Require(bool(data.SetPrimaryImage(image, mask)), "synthetic input publication failed");
}

void WaitRows(ResultReport& view, const int timeoutMs = 120000)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (view.property("reportRowsBusy").toBool() && elapsed.elapsed() < timeoutMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    Require(!view.property("reportRowsBusy").toBool(), "report row processing did not finish");
    if (!view.property("reportRowsError").toString().isEmpty())
        throw std::runtime_error(view.property("reportRowsError").toString().toStdString());
}

void WaitTasks(ResultReport& view, const int timeoutMs = 120000)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (view.property("reportTaskBusy").toBool() && elapsed.elapsed() < timeoutMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    Require(!view.property("reportTaskBusy").toBool(), "report task did not finish");
    if (!view.property("reportTaskError").toString().isEmpty())
        throw std::runtime_error(view.property("reportTaskError").toString().toStdString());
}

struct ReportExpectation final {
    int visible = 0;
    int formal = 0;
    double formalVolume = 0.0;
    int boundary = 0;
    double boundaryVolume = 0.0;
    // 合成场景每个正式/边界对象量值已知；真实输入只核对逐行状态与汇总和。
    bool exactObjects = false;
    double formalObjectVolume = 0.0;
    double boundaryObjectVolume = 0.0;
};

// 直接校验原生孔隙报告文档：汇总、列、逐行正式/可见量值与 CSV 往返。
void CheckDocument(const QJsonObject& record, const ReportDocument& document,
    const ReportExpectation& expected)
{
    Require(document.module == "Gap" && document.id.startsWith("gap:"), "Gap report identity is missing");
    Require(document.table->GetCount() == expected.visible, "Gap report does not retain every visible object");
    const auto summary = document.conditions["汇总"].toObject();
    Require(summary["孔隙体积 mm3"].toDouble(-1.0) == expected.formalVolume
        && summary["正式孔数"].toString() == QString::number(expected.formal),
        "Gap report summary uses core formal volume and count");
    Require(summary["边界不确定对象数"].toString() == QString::number(expected.boundary)
        && summary["边界不确定可见体积 mm3"].toDouble(-1.0) == expected.boundaryVolume,
        "Gap report summary separates boundary objects from formal statistics");
    const auto column = [&](const QString& name) {
        for (int i = 0; i < document.columns.size(); ++i) if (document.columns[i].name == name) return i;
        return -1;
    };
    const int statistics = column("gap_statistics_volume_mm3");
    const int shown = column("visible_volume_mm3");
    const int status = column("boundary_status");
    const int parent = column("parent_volume_mm3");
    const int diameter = column("equivalent_diameter_mm");
    Require(statistics >= 0 && shown >= 0 && status >= 0 && parent >= 0 && diameter >= 0,
        "Gap report lacks formal/visible volume and boundary status columns");
    int uncertain = 0, included = 0;
    double formalSum = 0.0, boundarySum = 0.0;
    std::vector<std::uint64_t> formalIds;
    for (ReportRowId row = 0; row < document.table->GetCount(); ++row) {
        const auto cells = document.table->Read(row);
        double volume = 0.0;
        const bool numeric = GetReportNumber(GetReportCell(cells, shown), volume);
        Require(numeric, "Gap report row has no numeric visible volume");
        if (GetReportCell(cells, status) == "BoundaryUncertain") {
            ++uncertain;
            boundarySum += volume;
            Require(GetReportCell(cells, statistics).isEmpty(),
                "boundary object formal statistics cell must be empty, not 27 or measured zero");
            Require(GetReportCell(cells, parent).isEmpty() && GetReportCell(cells, diameter).isEmpty(),
                "unknown complete pore quantities remain empty");
            if (expected.exactObjects) Require(volume == expected.boundaryObjectVolume,
                "boundary row preserves the visible fragment volume");
        } else {
            ++included;
            double measured = 0.0;
            Require(GetReportCell(cells, status) == "Interior", "included row is marked interior");
            Require(GetReportNumber(GetReportCell(cells, statistics), measured),
                "included object has a formal statistics volume");
            formalSum += measured;
            if (expected.exactObjects) Require(volume == expected.formalObjectVolume
                    && measured == expected.formalObjectVolume,
                "formal row preserves its visible and statistics volume");
            bool idValid = false;
            const auto id = cells[0].toULongLong(&idValid);
            Require(idValid, "formal report row has a malformed object ID");
            formalIds.push_back(id);
        }
    }
    // 合成场景用精确和；真实数据的行值经 17 位有效数字序列化往返，逐行值仍精确，
    // 仅求和顺序与产品统计可能不同，因此按 ulp 量级的舍入上界核对，而不是放宽业务值。
    const auto getSumEqual = [&](const double actual, const double wanted) {
        if (expected.exactObjects) return actual == wanted;
        const double scale = std::max({1.0, std::abs(actual), std::abs(wanted)});
        const double items = std::max(1, expected.formal + expected.boundary);
        return std::abs(actual - wanted)
            <= 64.0 * std::numeric_limits<double>::epsilon() * scale * items;
    };
    Require(uncertain == expected.boundary && included == expected.formal
        && getSumEqual(formalSum, expected.formalVolume)
        && getSumEqual(boundarySum, expected.boundaryVolume),
        "Gap report population and formal sum follow independently derived geometry");
    for (ReportRowId row = 0; row < document.table->GetCount(); ++row) {
        const auto cells = document.table->Read(row);
        std::cout << "GAP_REPORT_CSV row=" << row << " cells=";
        for (const auto& cell : cells) std::cout << "[" << cell.toStdString() << "]";
        std::cout << '\n';
    }
    if (expected.exactObjects && expected.formal > 1) {
        std::sort(formalIds.begin(), formalIds.end());
        Require(formalIds.size() == std::size_t(expected.formal)
            && formalIds[1] > formalIds[0] + 1,
            "filtered formal object IDs preserve original non-contiguous identities");
    }
    {
        // 任意输入只要求对象编号合法且唯一；连续/不连续由具体几何决定。
        auto sortedIds = formalIds;
        std::sort(sortedIds.begin(), sortedIds.end());
        Require(std::adjacent_find(sortedIds.begin(), sortedIds.end()) == sortedIds.end(),
            "formal report object IDs are unique");
    }
    // CSV 导出/导入必须保留每个原生单元格；使用实际报告窗口而非另建格式化路径。
    ResultReport view;
    view.AddReport(document);
    view.show();
    WaitRows(view);
    Require(view.SelectReport(document.id), "native report selection failed");
    WaitRows(view);
    // 临时文件不得写入用户临时目录；与测试可执行文件同目录，仍在实验树内。
    QTemporaryDir directory(QDir(QCoreApplication::applicationDirPath())
        .filePath("gap-report-contract-XXXXXX"));
    Require(directory.isValid(), "temporary report directory is unavailable");
    const auto csv = directory.filePath("gap-report.csv");
    view.ExportReportFile(csv);
    WaitTasks(view);
    Require(QFileInfo::exists(csv), "Gap report CSV export did not produce a file");
    view.ImportReport(csv);
    WaitTasks(view);
    const auto copy = view.GetSelectedReport();
    Require(copy.table->GetCount() == expected.visible
        && copy.table->GetContentHash() == document.table->GetContentHash(),
        "Gap CSV import preserves every native cell");
}

void CheckSyntheticScenario(const bool mixed)
{
    const QString label = mixed ? "mixed" : "boundary";
    auto data = std::make_shared<TestDataPort>();
    PublishSynthetic(*data, mixed);
    auto views = std::make_shared<ReportViews>();
    auto control = std::make_shared<ReportControl>();
    auto feature = std::make_shared<GapHostFeature>(GetConfig(false));
    HostFeatureContext context;
    context.data = data;
    // 报告只用到数据端口；视图和控制桩用于满足 HostFeature 挂载契约。
    context.views = views;
    context.host = control;
    Require(HostTestSupport::Attach(feature, context), "Gap feature attaches through existing SPI");

    auto reference = std::make_shared<ReferenceDataSource>();
    HostFeatureContext referenceContext;
    referenceContext.data = context.data;
    Require(reference->AttachHost(referenceContext), "report record reader attaches");
    const auto read = [reference](DataRevisionRef ref, std::size_t offset, std::size_t count,
        std::optional<std::array<double, 2>> range) {
        return reference->ReadRecordPage(ref, offset, count, range);
    };

    GapHostResult first;
    Require(RunGap(feature, GetStartParams(false, 0.0), *control, first),
        "synthetic Gap Start completes exactly once");
    const auto& stats = first.statistics;
    std::cout << "GAP_REPORT_ACTION scenario=" << label.toStdString()
        << " formal=" << stats.voidCount << "/" << stats.voidVoxelCount
        << " boundary=" << stats.boundaryUncertainCount << "/" << stats.boundaryUncertainVoxelCount
        << " volume=" << stats.voidVolumeMM3 << "/" << stats.boundaryUncertainVolumeMM3 << '\n';
    ReportExpectation expected;
    if (mixed) {
        expected = {3, 2, 16.0, 1, 27.0, true, 8.0, 27.0};
        Require(stats.voidCount == 2 && stats.voidVoxelCount == 16
            && stats.boundaryUncertainCount == 1 && stats.boundaryUncertainVoxelCount == 27
            && stats.voidVolumeMM3 == 16.0 && stats.boundaryUncertainVolumeMM3 == 27.0,
            "mixed source has independently expected formal 2/16 and boundary 1/27");
    } else {
        expected = {1, 0, 0.0, 1, 27.0, true, 0.0, 27.0};
        Require(stats.voidCount == 0 && stats.voidVoxelCount == 0
            && stats.boundaryUncertainCount == 1 && stats.boundaryUncertainVoxelCount == 27
            && stats.boundaryUncertainVolumeMM3 == 27.0,
            "boundary source keeps 27 uncertain voxels out of formal statistics");
    }
    const auto record = GetRecord(1, first);
    const auto documents = BuildGapReportDocuments(feature, record, {}, read);
    Require(documents.size() == 1, "Gap provider exposes exactly one document");
    CheckDocument(record, documents.front(), expected);
    std::cout << "GAP_REPORT_AUDIT scenario=" << label.toStdString()
        << " formal_volume=" << stats.voidVolumeMM3 << " visible=" << expected.visible << '\n';

    if (mixed) {
        const auto oldReader = feature->GetResultReader(first.resultSet);
        Require(bool(oldReader), "formal result reader is available before refiltering");
        GapHostResult filtered;
        Require(RunGap(feature, GetStartParams(true, 9.0), *control, filtered),
            "filtered Gap Start completes exactly once");
        Require(filtered.statistics.voidCount == 0 && filtered.statistics.voidVoxelCount == 0
            && filtered.statistics.boundaryUncertainCount == 1
            && filtered.statistics.boundaryUncertainVoxelCount == 27,
            "filtered B has independently expected formal 0/0 and boundary 1/27");
        Require(filtered.sourceRevision == first.sourceRevision
            && filtered.voidTable != first.voidTable && filtered.resultSet != first.resultSet,
            "new Gap computation publishes distinct table/resultSet on the same source");
        const auto state = feature->GetState();
        Require(state.resultSet == filtered.resultSet && state.voidTable == filtered.voidTable
            && state.statistics.voidCount == 0 && state.statistics.voidVoxelCount == 0,
            "historical query does not replace current B");
        // 后续页沿用 A 的既有列表读者；B 发布后旧修订和旧目录仍可读。
        const auto historical = oldReader->GetObjects(1, 128);
        Require(historical.error == GapReadError::None && historical.result == first.resultSet
            && historical.total == 3 && historical.objects.size() == 2,
            "historical Defects page keeps A resultSet and original row identities");
        const auto oldPage = read(first.voidTable, 0, 8, std::nullopt);
        Require(GetId(oldPage["total"]) == 3, "historical Defects page keeps A table revision");
        const auto filteredRecord = GetRecord(2, filtered);
        const auto filteredDocuments = BuildGapReportDocuments(feature, filteredRecord, {}, read);
        Require(filteredDocuments.size() == 1, "filtered Gap provider exposes exactly one document");
        CheckDocument(filteredRecord, filteredDocuments.front(), {1, 0, 0.0, 1, 27.0, true, 0.0, 27.0});
        std::cout << "GAP_REPORT_IDENTITY old_result=" << GetRefText(first.resultSet).toStdString()
            << " new_result=" << GetRefText(filtered.resultSet).toStdString()
            << " old_table=" << GetRefText(first.voidTable).toStdString()
            << " new_table=" << GetRefText(filtered.voidTable).toStdString() << '\n';
    }

    GapHostRequest exit;
    exit.action = GapHostAction::Exit;
    int exitCallbacks = 0;
    GapResultStatus exitStatus = GapResultStatus::Failed;
    const bool exitAccepted = feature->SendRequest(std::move(exit), [&](GapHostResult result) {
        ++exitCallbacks;
        exitStatus = result.status;
    }).status == GapAdmissionStatus::Accepted;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (exitAccepted && exitCallbacks == 0 && std::chrono::steady_clock::now() < deadline) {
        HostTestSupport::Tick(feature);
        control->Drain();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(exitAccepted && exitCallbacks == 1 && exitStatus == GapResultStatus::Succeeded
        && !feature->GetState().isViewActive,
        "Gap Exit clears the view exactly once");
    Require(HostTestSupport::Detach(feature), "Gap feature detaches after completion");
    reference->DetachHost();
}

// 可选真实 32^3 输入：只验证统计、原生对象和报告行数互相一致，以及 CSV 往返。
// 间距与 ISO/背景/材料均值必须由调用方显式给出；没有数据契约就不猜默认值。
void CheckRealInput(const GapRealReportInput& params)
{
    constexpr int side = 32, count = side * side * side;
    std::vector<float> values(count);
    std::ifstream input(params.path.toStdString(), std::ios::binary);
    Require(bool(input.read(reinterpret_cast<char*>(values.data()), count * sizeof(float)))
        && input.peek() == std::char_traits<char>::eof(), "real ROI must be exactly 32^3 float32 values");
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(side, side, side);
    image->SetSpacing(params.spacingMM, params.spacingMM, params.spacingMM);
    // 世界原点不进入本用例的统计/报告断言；只消费调用方给出的物理间距与灰度参数。
    image->SetOrigin(0.0, 0.0, 0.0);
    image->AllocateScalars(VTK_FLOAT, 1);
    std::copy(values.begin(), values.end(), static_cast<float*>(image->GetScalarPointer()));
    auto data = std::make_shared<TestDataPort>();
    Require(bool(data->SetPrimaryImage(image)), "real ROI publication failed");
    auto views = std::make_shared<ReportViews>();
    auto control = std::make_shared<ReportControl>();
    auto feature = std::make_shared<GapHostFeature>(GetConfig(false));
    HostFeatureContext context;
    context.data = data;
    context.views = views;
    context.host = control;
    Require(HostTestSupport::Attach(feature, context), "real ROI feature attaches through existing SPI");
    auto reference = std::make_shared<ReferenceDataSource>();
    HostFeatureContext referenceContext;
    referenceContext.data = context.data;
    Require(reference->AttachHost(referenceContext), "real ROI record reader attaches");
    const auto read = [reference](DataRevisionRef ref, std::size_t offset, std::size_t count,
        std::optional<std::array<double, 2>> range) {
        return reference->ReadRecordPage(ref, offset, count, range);
    };
    auto start = GetStartParams(false, 0.0);
    start.surface.absoluteIsoValue = params.isoValue;
    start.surface.backgroundMean = static_cast<float>(params.backgroundMean);
    start.surface.materialMean = static_cast<float>(params.materialMean);
    GapHostResult completed;
    Require(RunGap(feature, start, *control, completed), "real ROI Gap Start completes exactly once");
    const auto& stats = completed.statistics;
    const auto reader = feature->GetResultReader(completed.resultSet);
    Require(bool(reader), "real ROI object reader is available");
    Require(reader->GetMetadata().objectCount == stats.voidCount + stats.boundaryUncertainCount,
        "real ROI object page population agrees with formal and boundary statistics");
    // 报告行必须与原生读取器逐对象一致，不能只核总数。
    std::vector<std::uint64_t> readerIds;
    for (std::uint64_t offset = 0; readerIds.size() < reader->GetMetadata().objectCount;) {
        const auto page = reader->GetObjects(offset, 4096);
        Require(page.error == GapReadError::None && page.next > offset,
            "real ROI object page is readable");
        for (const auto& object : page.objects) readerIds.push_back(object.id);
        offset = page.next;
    }
    const auto record = GetRecord(3, completed);
    const auto documents = BuildGapReportDocuments(feature, record, {}, read);
    Require(documents.size() == 1, "real ROI Gap provider exposes exactly one document");
    CheckDocument(record, documents.front(), {int(reader->GetMetadata().objectCount), int(stats.voidCount),
        stats.voidVolumeMM3, int(stats.boundaryUncertainCount), stats.boundaryUncertainVolumeMM3});
    std::vector<std::uint64_t> reportIds;
    for (ReportRowId row = 0; row < documents.front().table->GetCount(); ++row) {
        bool idValid = false;
        const auto id = documents.front().table->Read(row)[0].toULongLong(&idValid);
        Require(idValid, "real ROI report object ID is malformed");
        reportIds.push_back(id);
    }
    std::sort(readerIds.begin(), readerIds.end());
    std::sort(reportIds.begin(), reportIds.end());
    Require(reportIds == readerIds, "real ROI report rows match the native reader object identities exactly");
    std::cout << "GAP_REPORT_REAL formal=" << stats.voidCount << " boundary=" << stats.boundaryUncertainCount
        << " visible=" << reader->GetMetadata().objectCount << '\n';
    GapHostRequest exit;
    exit.action = GapHostAction::Exit;
    int callbacks = 0;
    feature->SendRequest(std::move(exit), [&](GapHostResult) { ++callbacks; });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (callbacks == 0 && std::chrono::steady_clock::now() < deadline) {
        HostTestSupport::Tick(feature);
        control->Drain();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(callbacks == 1, "real ROI Gap Exit completes exactly once");
    HostTestSupport::Detach(feature);
    reference->DetachHost();
}

} // namespace

void CheckGapBoundaryReport(const GapRealReportInput& realInput)
{
    CheckSyntheticScenario(false);
    CheckSyntheticScenario(true);
    if (!realInput.path.isEmpty()) {
        if (!realInput.GetProvided()) {
            throw std::runtime_error("real ROI report input is missing one of "
                "spacing/iso/background/material parameters");
        }
        if (!realInput.GetValid()) {
            throw std::runtime_error("real ROI report input parameters are invalid: "
                "spacing must be positive and finite; gray means must be finite");
        }
        CheckRealInput(realInput);
    } else {
        std::cout << "SKIP: real ROI report input not provided; synthetic scenarios only"
            << std::endl;
    }
    std::cout << "PASS: Gap boundary report, historical paging identity and CSV cells" << std::endl;
}

} // namespace Manual
