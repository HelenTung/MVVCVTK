#pragma once
#include "Data/DataGraphTypes.h"
#include "Data/GridGeometryTypes.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

using CropDocumentId = std::uint64_t;
using CropNodeId = std::uint64_t;
using CropRequestId = std::uint64_t;
using CropResultId = std::uint64_t;

// 三维点或向量，布局固定为 [x, y, z]；具体坐标系由字段名或接口注释限定。
using CropVectorDouble3Array = std::array<double, 3>;
using CropMatrixDouble16Array = std::array<double, 16>; // 4x4 仿射变换矩阵，按 VTK DeepCopy 约定展开。

// 裁切几何的 Inside 由几何轴决定：Box 是标准盒 [-1,1]^3 内部，
// Plane 是 active input model 中法线指向的正半空间。
enum class CropRemovalMode {
    // 当前 widget 只允许定位，不生成或改写裁切历史。
    None,
    // mapper shader 保留 Box 的 6 个朝内半空间交集，或 Plane 的法线正半空间。
    KeepInside,
    // shader/物化移除上述 Inside，保留其余区域。
    RemoveInside
};

struct CropHistoryState final {
    CropDocumentId documentId = 0;
    std::uint64_t stateRevision = 0;
    CropNodeId requestedHead = 0;
    CropNodeId appliedHead = 0;
    CropNodeId renderedHead = 0;
    std::size_t nodeCount = 0;
    std::size_t operationCount = 0;
    CropRemovalMode editMode = CropRemovalMode::None;
    bool hasEditableOp = false;
    bool isEditing = false;
    bool isDragging = false;
    bool hasPendingEdits = false;
};

enum class CropShape {
    Box = 0,
    // 法线指向的正半空间。
    Plane = 1,
    Cylinder = 2,
    Sphere = 3
};

enum class CropFailure {
    // 没有失败，当前请求可以视作正常完成。
    None,
    // image 路径需要 vtkImageData，但当前没有绑定输入图像。
    NoImage,
    // polydata 路径需要 vtkPolyData，但当前没有绑定输入网格。
    NoPolyData,
    // 请求里的 bounds 自身就不合法，例如 min >= max。
    BadBounds,
    // bounds 虽合法，但超出了输入数据允许的范围。
    OutOfBounds,
    // 请求三元组没有可执行路径，或与当前算法输入不匹配。
    NoBackend,
    // image 物化的保留语义无法由当前后端执行。
    BadBuildMode,
    // 预估或执行时发现内存不足，无法安全完成裁切。
    LowRam,
    // image 物化需要输出与输入体数据对齐的三维 mask 时，生成 mask 失败。
    MaskFailed,
    // image 物化需要输出主数据 image 时，生成输出 image 失败。
    ImageFailed,
    // Box 几何需要生成 outlinePolyData 时，轮廓 artifact 生成失败。
    ClipFailed,
    // 公式节点、输入快照或导出参数不满足稳定契约。
    BadInput,
    // 有效前缀计算后没有任何点被保留。
    EmptyResult,
    // 已有裁切构建请求正在执行。
    Busy,
    // 导出请求与捕获输入的版本或数据源不一致。
    VersionMismatch,
    // 无法启动后台任务。
    WorkerStartFailed,
    // 后台任务异常终止。
    WorkerFailed,
    NodeNotFound,
    StateVersionMismatch,
    PublishedResultDependency,
    ReturnToSourceRequired,
    ResultInUse,
    ResultReleasing,
    PreviewNotReady,
    SourceMismatch,
    ResourceLimit,
    ResultRetired,
    PrecisionNotMet,
    NoCropOperations,
    Cancelled,
    InvalidRequest,
    RequestExpired,
    ParentFailed
};

// history 的唯一节点类型；只保存可序列化数学参数，不保存 VTK 对象或 GPU 资源。
struct CropOpItem final {
    std::uint64_t operationIndex = 0;
    CropShape geometryType = CropShape::Box;
    CropRemovalMode removalMode = CropRemovalMode::KeepInside;
    CropMatrixDouble16Array boxToInputModelMatrix = {
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0
    };
    CropVectorDouble3Array planeCenterInInputModel = { 0.0, 0.0, 0.0 };
    CropVectorDouble3Array planeNormalInInputModel = { 0.0, 0.0, 1.0 };
    CropVectorDouble3Array centerInInputModel = { 0.0, 0.0, 0.0 };
    CropVectorDouble3Array axisInInputModel = { 0.0, 0.0, 1.0 };
    double radius = 1.0;
    double height = 1.0;
    std::uint32_t recipeVersion = 1;
    std::uint32_t boundaryPolicyVersion = 1;
};

struct CropBuildOptions final {
    // 0 selects available system RAM when the worker starts; nonzero is an explicit work budget.
    std::size_t availableRamBytes = 0;
    double meshTolerance = 0.05;
    // 0 不启用单元数量预算；误差容差与数值终止条件仍有效。
    std::size_t maxCells = 0;
    std::uint32_t maxDepth = 64;
    bool operator==(const CropBuildOptions& other) const noexcept {
        return availableRamBytes==other.availableRamBytes && meshTolerance==other.meshTolerance
            && maxCells==other.maxCells && maxDepth==other.maxDepth;
    }
};

struct CropBuildResult final {
    CropRequestId requestId = 0;
    std::uint64_t stateRevision = 0;
    CropDocumentId documentId = 0;
    CropNodeId nodeId = 0;
    CropResultId resultId = 0;
    DataEntityId scopeId;
    std::vector<DataLifetimeBlocker> blockers;
    bool isSucceeded = false;
    CropFailure failureReason = CropFailure::None;
    std::uint64_t failureOperationIndex = 0;
    std::size_t nodeCount = 0;
    DataCommitId commitId = 0;
    DataRevisionRef sourceRevision;
    DataRevisionRef recipeRevision;
    DataRevisionRef outputRevision;
    std::string message;
    double meshErrorBound = 0;
    double meshAreaErrorBound = 0;
    std::size_t meshTriangleCount = 0;
};

enum class CropDocumentStatus : std::uint8_t {
    Ready, Building, Returning, Releasing, Closing, Closed
};

enum class CropResultStatus : std::uint8_t {
    Building, Published, Releasing
};

struct CropResultRecord final {
    CropResultId resultId = 0;
    CropNodeId nodeId = 0;
    CropResultStatus status = CropResultStatus::Building;
    DataEntityId scopeId;
    DataRevisionRef sourceRevision;
    DataRevisionRef recipeRevision;
    DataRevisionRef outputRevision;
    std::uint64_t publicationGeneration = 0;
    CropBuildOptions options;
    std::optional<DataRevisionRef> inputRoi;
    double meshErrorBound=0,meshAreaErrorBound=0;
    std::size_t meshTriangleCount=0;
};

struct CropNodeSnapshot final {
    CropNodeId nodeId = 0;
    CropNodeId parentNodeId = 0;
    // Root 没有操作；正式节点的几何/父关系从不原位改写。
    std::optional<CropOpItem> operation;
};

// Values describe one target view at the owner-thread query instant. A committed
// node may still await its first presented frame; 0 means no known rendered node.
enum class CropPointClassification { Kept, Removed, BoundaryBand, PrecisionNotMet };
struct CropCoordinatePrecision final {
    bool isAvailable=false;
    CropVectorDouble3Array inputError{};
};
struct CropPreviewPrecision final {
    CropFailure failureReason=CropFailure::PreviewNotReady;
    CropDocumentId documentId=0;
    CropNodeId renderedHead=0;
    std::uint64_t stateRevision=0;
    std::string viewId;
    CropCoordinatePrecision coordinates;
    std::vector<CropPointClassification> samples;
    std::size_t keptCount=0,removedCount=0,boundaryBandCount=0,precisionNotMetCount=0;
};

struct CropHistorySnapshot final {
    CropDocumentId documentId = 0;
    CropNodeId rootNodeId = 0;
    DataRevisionRef sourceRevision;
    std::uint64_t stateRevision = 0;
    CropNodeId requestedHead = 0;
    CropNodeId appliedHead = 0;
    CropNodeId renderedHead = 0;
    std::size_t totalNodeCount = 0;
    std::vector<CropNodeSnapshot> nodes;
    std::vector<CropResultRecord> results;
    CropNodeId nextPageAfter = 0;
};

enum class CropPruneScope : std::uint8_t { Subtrees, Descendants, OutsidePaths };
enum class CropPruneFallback : std::uint8_t { Reject, NearestSurvivingAncestor, ExplicitNode };

struct CropPruneRequest final {
    CropPruneScope scope = CropPruneScope::Subtrees;
    std::vector<CropNodeId> nodeIds;
    CropPruneFallback fallback = CropPruneFallback::Reject;
    CropNodeId explicitFallbackNode = 0;
};

struct CropPruneBlocker final {
    CropResultId resultId = 0;
    CropNodeId nodeId = 0;
};

struct CropPruneImpact final {
    CropFailure failureReason = CropFailure::None;
    std::uint64_t stateRevision = 0;
    std::size_t deletedCount = 0;
    std::vector<CropNodeId> subtreeRoots;
    std::vector<CropPruneBlocker> blockers;
    CropNodeId fallbackNode = 0;
};

struct CropNodeMapping final {
    CropNodeId archivedNodeId=0;
    CropNodeId nodeId=0;
};
struct CropDocumentArchive final {
    std::uint32_t schemaVersion = 1;
    DataRevisionRef sourceRevision;
    std::optional<GridGeometry3D> imageGeometry;
    std::vector<CropNodeSnapshot> nodes;
    CropNodeId rootNodeId = 0;
    CropNodeId requestedHead = 0;
    CropNodeId appliedHead = 0;
    std::optional<CropResultRecord> result;
    DataTypeId sourceType;
    std::string coordinateFrame;
    // A mask belongs to its immutable formal source revision, never a mutable
    // VTK allocation address. Empty means the Root has no validity mask.
    std::optional<DataRevisionRef> maskSourceRevision;
};

enum class CropEditKind : std::uint8_t { Append, Replace, Select, Prune };
enum class CropEditStatus : std::uint8_t { Queued, Succeeded, Failed, Cancelled };

struct CropEditRequest final {
    CropDocumentId documentId = 0;
    CropRequestId requestId = 0;
    std::uint64_t expectedRevision = 0;
    CropEditKind kind = CropEditKind::Select;
    // Append 是明确父节点；Replace/Select 是明确目标，不把数量作为身份。
    CropNodeId nodeId = 0;
    CropOpItem operation;
    CropPruneRequest prune;
};
struct CropEditOutcome final {
    CropRequestId requestId = 0;
    CropNodeId nodeId = 0;
    std::uint64_t stateRevision = 0;
    CropEditStatus status = CropEditStatus::Queued;
    CropFailure failureReason = CropFailure::None;
    CropPruneImpact prune;
};
struct CropEditAdmission final {
    explicit operator bool() const noexcept { return isAccepted; }
    bool isAccepted = false;
    bool isReplay = false;
    CropFailure failureReason = CropFailure::None;
    CropRequestId requestId = 0;
    CropNodeId nodeId = 0;
    std::uint64_t stateRevision = 0;
};
