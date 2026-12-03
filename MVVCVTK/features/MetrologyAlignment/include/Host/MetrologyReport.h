#pragma once
#include "Host/MetrologyAlignmentHostTypes.h"
#include "Data/DataGraphTypes.h"
#include "Data/GridGeometryTypes.h"
#include "Data/ImageReadTypes.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// 纯值残差表：列类型、行数与有效性契约与 SPI RecordTablePayload/RecordColumn
// 同构，但不依赖数据图载荷、分配存储或任何 Host 内部机制。
using MetrologyRecordValue = std::variant<
    std::vector<std::int64_t>,
    std::vector<std::uint64_t>,
    std::vector<double>,
    std::vector<std::string>,
    std::vector<std::array<std::int64_t, 3>>,
    std::vector<std::array<std::int64_t, 6>>,
    std::vector<std::array<double, 3>>,
    std::vector<std::array<double, 6>>,
    std::vector<std::uint8_t>>;

struct MetrologyRecordColumn final {
    std::string name;
    MetrologyRecordValue values;
};

inline std::size_t GetMetrologyRecordColumnSize(
    const MetrologyRecordColumn& column) noexcept
{
    return std::visit(
        [](const auto& values) { return values.size(); }, column.values);
}

struct MetrologyRecordTable final {
    DataTypeId type;
    std::string schemaName;
    std::vector<MetrologyRecordColumn> columns;

    std::size_t GetRowCount() const noexcept
    {
        return columns.empty() ? 0 : GetMetrologyRecordColumnSize(columns.front());
    }

    bool GetValid() const noexcept
    {
        if (!GetDataTypeIdValid(type)
            || schemaName.empty() || columns.empty()) {
            return false;
        }
        const auto rowCount = GetRowCount();
        std::vector<std::string> names;
        names.reserve(columns.size());
        for (const auto& column : columns) {
            if (column.name.empty()
                || GetMetrologyRecordColumnSize(column) != rowCount
                || std::find(names.begin(), names.end(), column.name)
                    != names.end()) {
                return false;
            }
            names.push_back(column.name);
        }
        return true;
    }
};

struct MetrologyReportRequest final {
    std::string id, title;
    // 每组内不允许重复修订。评价隐含的对齐自动加入，也可显式保留未通过质量门限的对齐。
    std::vector<DataRevisionRef> alignments, inspections, deviations, voxelVolumes;
    // 显式展示配置引用的结果自动加入报告；同一偏差只允许一套色标。
    std::vector<AlignmentDeviationDisplay> deviationDisplays;
    std::optional<AlignmentSceneDisplay> sceneDisplay;
    // 与显式配置互斥。只冻结当前 Feature 配置，不捕获屏幕像素、相机或 VTK 对象。
    bool captureCurrentDisplay=false;
};
struct MetrologyReportAlignment final {
    DataRevisionRef result, recipeRevision, transform;
    AlignmentInput input;
    AlignmentMatrix sourceToTarget=alignmentIdentity;
    std::string algorithmVersion;
    // 共享已冻结结果，组合报告不复制配准选区、配对点、拟合几何或残差表。
    std::shared_ptr<const AlignmentRecipe> recipe;
    std::shared_ptr<const std::vector<AlignmentGeometry>> geometries;
    std::shared_ptr<const MetrologyRecordTable> residuals;
    std::shared_ptr<const AlignmentDiagnostics> diagnostics;
    std::shared_ptr<const std::vector<AlignmentMatrix>> initialPoses;
    std::shared_ptr<const AlignmentReferenceSnapshot> reference;
    bool wasCurrentAtCapture=false;
};
struct MetrologyReportImage final {
    GridGeometry3D geometry;
    ImageMetadata metadata;
    ImageValueType valueType=ImageValueType::Unknown;
    std::size_t components=0, valueBytes=0;
    std::array<double,2> scalarRange{};
    bool hasValidityMask=false;
};
struct MetrologyReportMesh final {
    std::size_t vertices=0, triangles=0;
    std::string coordinateFrame;
};
struct MetrologyReportInput final {
    DataRevisionRef revision;
    DataTypeId type;
    std::vector<DataInputRef> inputs;
    std::optional<DataProvenance> provenance;
    // 只复制几何/来源元信息，不持有源体素、三角网格或整个 DataGraph 快照。
    std::optional<MetrologyReportImage> image;
    std::optional<MetrologyReportMesh> mesh;
    bool wasCurrentAtCapture=false;
};
enum class MetrologyReportDisplaySource : std::uint8_t { None, ExplicitConfiguration, CurrentFeatureState };
struct MetrologyReportDeviationDisplay final {
    AlignmentDeviationDisplay parameters;
    std::optional<std::array<double,2>> mappingRange;
    std::string colorMapVersion="deviation-mapping-4";
    // 257 个均匀取值的实际色标 RGB；逐点颜色按同版本分段规则计算，显示截断不修改统计。
    std::array<std::array<std::uint8_t,3>,257> legendRgb{};
    std::array<std::uint8_t,3> invalidRgb{128,128,128},selectedRgb{255,255,0};
    std::optional<AlignmentDeviationSelection> selection;
};
struct MetrologyReportSceneDisplay final {
    std::shared_ptr<const AlignmentSceneDisplay> parameters;
    AlignmentMatrix targetToModel=alignmentIdentity;
    double glyphLength=10;
    std::string glyphVersion="inspection-glyphs-1";
    bool wasCurrentAtCapture=true;
};
struct MetrologyReportPresentation final {
    MetrologyReportDisplaySource source=MetrologyReportDisplaySource::None;
    std::vector<MetrologyReportDeviationDisplay> deviations;
    std::optional<MetrologyReportSceneDisplay> scene;
};
struct MetrologyReport final {
    std::uint32_t schemaVersion=4;
    std::string id, title;
    DataCommitId capturedCommit=0;
    std::int64_t capturedUnixMilliseconds=0;
    std::vector<MetrologyReportAlignment> alignments;
    std::vector<InspectionSnapshot> inspections;
    std::vector<AlignmentDeviationSnapshot> deviations;
    std::vector<MetrologyReportInput> inputs;
    // 所有 current 标志仅描述 capturedCommit，不会随宿主后续修改而变化。
    bool wereInputsCurrentAtCapture=true;
    // 保守的新增元信息预算估计；不含共享结果本体，也不是进程工作集上限。
    std::size_t estimatedMetadataBytes=0;
    // 原生网格上的单元体积评价，不依赖对齐；共享参数，不持有源体素。
    std::vector<VoxelVolumeSnapshot> voxelVolumes;
    MetrologyReportPresentation presentation;
};
struct MetrologyReportResult final {
    // FullyDetermined 仅表示捕获成功，不代表报告中所有尺寸合格或输入仍为当前版本。
    AlignmentStatus status=AlignmentStatus::Unavailable;
    std::shared_ptr<const MetrologyReport> report;
    std::string message;
};
enum class MetrologyReportFormat : std::uint8_t { Json, Csv };
enum class MetrologyReportWriteStatus : std::uint8_t { Succeeded, InvalidInput, BudgetExceeded, Cancelled, IoError, InternalError, AlreadyExists, ResourceExhausted };
struct MetrologyReportWriteOptions final {
    MetrologyReportFormat format=MetrologyReportFormat::Json;
    bool includeDeviationSamples=false;
    std::function<bool()> isCancelled;
};
struct MetrologyReportWriteResult final {
    MetrologyReportWriteStatus status=MetrologyReportWriteStatus::InvalidInput;
    // 输出已确认写入的字节数。
    std::size_t bytesWritten=0;
    std::string message;
};
// 在任意线程写出 GetReport 返回的冻结对象。
// UTF-8 JSON 保留完整上下文；非有限浮点数用 {"numericState":"NaN|PositiveInfinity|NegativeInfinity"} 表达。
// CSV 的 configuration_json 列包含完整显示配置。
// 体素行无对齐归属，空矩阵不代表单位矩阵；显示配置行不产生测量值或公差判定。
// CSV 是尺寸/偏差/体素统计视图（偏差行 verdict 属于整个评价）；以空白、公式前缀或单引号起始的文本前加单引号，JSON 保留原文。
// 逐点偏差默认省略并明确标记；CSV 明细的非 Valid 测量值留空。失败可能留下前缀，调用方负责丢弃/原子提交。
MetrologyReportWriteResult WriteMetrologyReport(const MetrologyReport &report,std::ostream &output,
                                               const MetrologyReportWriteOptions &options={});
struct MetrologyReportFileResult final {
    MetrologyReportWriteResult write;
    bool isCommitted=false;
};
// 接收 UTF-8 常规文件路径。父目录必须存在，已有目标不会被覆盖。
// 可在后台调用。isCommitted 表示目标文件已提交，之后到达的取消不回滚文件。
MetrologyReportFileResult WriteMetrologyReportFile(const MetrologyReport &report,const std::string &utf8Path,
                                                  const MetrologyReportWriteOptions &options={});
