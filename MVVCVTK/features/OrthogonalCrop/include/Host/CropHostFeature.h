#pragma once

#include "Data/RoiTypes.h"
#include "Host/HostFeatureEntry.h"
#include "Host/Types/HostViewTypes.h"
#include "OrthogonalCropTypes.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct CropHostTarget {
    // 应用选择输入角色和视图；空绑定、空 selector 或空目标集合均拒绝。
    std::string inputBinding;
    HostViewTarget referenceView;
    HostViewTargets targetViews;
};

using CropBuildCallback =
    std::function<void(CropBuildResult)>;

struct CropBuildRequest final {
    CropDocumentId documentId = 0;
    CropNodeId nodeId = 0;
    CropRequestId requestId = 0;
    std::uint64_t expectedRevision = 0;
    CropBuildOptions options;
    // 显式 ROI 从文档 Root 构建，不消费交互历史；结果仍归该文档的独立 scope 所有。
    std::optional<DataRevisionRef> inputRoi;
    bool operator==(const CropBuildRequest& other) const noexcept {
        return documentId==other.documentId && nodeId==other.nodeId && requestId==other.requestId
            && expectedRevision==other.expectedRevision && options==other.options && inputRoi==other.inputRoi;
    }
};
struct CropBuildAdmission final {
    explicit operator bool() const noexcept { return isAccepted; }
    bool isAccepted = false;
    bool isReplay = false;
    CropRequestId requestId = 0;
    CropResultId resultId = 0;
    std::uint64_t stateRevision = 0;
    CropFailure failureReason = CropFailure::None;
};
struct CropBuildOutcome final {
    CropEditStatus status = CropEditStatus::Queued;
    CropBuildResult result;
};

enum class CropDocumentAction : std::uint8_t { ReturnToSource, CloseDocument, CreateDocument, ActivateDocument, RestoreDocument, SaveRoi };
struct CropDocumentRequest final {
    CropDocumentAction action=CropDocumentAction::ReturnToSource;
    CropDocumentId documentId=0;
    CropRequestId requestId=0;
    std::uint64_t expectedRevision=0;
    // Create: documentId/expectedRevision are 0 and sourceRevision pins target's
    // binding. Activate: explicit existing document/version; source stays fixed.
    std::optional<CropHostTarget> target;
    std::optional<DataRevisionRef> sourceRevision;
    std::optional<CropDocumentArchive> archive;
    bool restoreResult=true;
    // Restore only: 0 selects current available system RAM; nonzero limits restore work.
    std::size_t availableRamBytes=0;
    // SaveRoi 独占字段：只把当前裁切历史保存为公共 ROI，不物化、不改主绑定。
    // 其它动作必须保持 roiMetadata 为空且 expectedCatalogRevision 为 0。
    std::optional<RoiMetadata> roiMetadata;
    DataBindingRevision expectedCatalogRevision=0;
};
enum class CropRestoreStatus : std::uint8_t { None, HistoryOnly, ResultRestored };
struct CropDocumentOutcome final {
    CropDocumentId documentId=0;
    CropNodeId rootNodeId=0;
    CropRequestId requestId=0;
    std::uint64_t stateRevision=0;
    CropEditStatus status=CropEditStatus::Queued;
    CropDocumentStatus documentStatus=CropDocumentStatus::Ready;
    CropFailure failureReason=CropFailure::None;
    std::vector<DataLifetimeBlocker> blockers;
    CropRestoreStatus restoreStatus=CropRestoreStatus::None;
    std::vector<CropNodeMapping> nodeMappings;
    // SaveRoi 保存结果；其它动作保持空修订/0 提交。
    DataRevisionRef sourceRevision;
    DataRevisionRef recipeRevision;
    DataRevisionRef roiRevision;
    DataCommitId commitId=0;
    std::size_t nodeCount=0;
    std::string message;
};
struct CropDocumentAdmission final {
    explicit operator bool() const noexcept { return isAccepted; }
    bool isAccepted=false;
    bool isReplay=false;
    CropRequestId requestId=0;
    std::uint64_t stateRevision=0;
    CropFailure failureReason=CropFailure::None;
    CropDocumentId documentId=0;
    CropNodeId rootNodeId=0;
};
using CropEditCallback=std::function<void(CropEditOutcome)>;
using CropDocumentCallback=std::function<void(CropDocumentOutcome)>;

struct CropHostState final {
    CropDocumentStatus documentStatus = CropDocumentStatus::Ready;
    CropFailure failureReason = CropFailure::None;
    std::vector<DataLifetimeBlocker> blockers;
    CropHistoryState history;
    DataCommitId commitId = 0;
    DataRevisionRef sourceRevision;
    DataRevisionRef recipeRevision;
    DataRevisionRef outputRevision;
    bool isActive = false;
    bool isPublishing = false;
};

// SDK 公开面只暴露身份基类；宿主行为由 .cpp 内私有 Impl 的 SPI 适配器承接。
class CropHostFeature final
    : public HostFeatureEntry
    , public std::enable_shared_from_this<CropHostFeature> {
public:
    CropHostFeature();
    ~CropHostFeature() noexcept override;

    CropHostFeature(const CropHostFeature&) = delete;
    CropHostFeature& operator=(const CropHostFeature&) = delete;
    CropHostFeature(CropHostFeature&&) = delete;
    CropHostFeature& operator=(CropHostFeature&&) = delete;

    std::string_view GetFeatureId() const noexcept override;

    CropBuildAdmission SendRequest(CropBuildRequest request,CropBuildCallback onComplete={});
    std::optional<CropBuildOutcome> GetBuildOutcome(CropDocumentId documentId,CropRequestId requestId) const;
    CropDocumentAdmission SendRequest(CropDocumentRequest request,CropDocumentCallback onComplete={});
    std::optional<CropDocumentOutcome> GetDocumentOutcome(CropDocumentId documentId,CropRequestId requestId) const;
    CropHostState GetState() const;
    CropHostState GetState(CropDocumentId documentId) const;
    // At most 32 live documents; closed documents are not included.
    std::vector<CropDocumentId> GetDocuments() const;
    // Empty while the requested document has an uncommitted edit/build/return.
    std::optional<CropDocumentArchive> GetArchive(CropDocumentId documentId) const;
    // At most 256 input-model sample points; classification uses the last
    // presented predicate and the coordinate-conversion bound from actual input data.
    CropPreviewPrecision GetPreviewPrecision(CropDocumentId documentId,const std::string& viewId,
        const std::vector<CropVectorDouble3Array>& points) const;
    static CropRequestId CreateRequestId() noexcept;
    CropEditAdmission SendRequest(CropEditRequest request,CropEditCallback onComplete={});
    CropHistorySnapshot GetHistory(CropDocumentId documentId = 0,CropNodeId after = 0,std::size_t limit = 1000) const;
    std::optional<CropEditOutcome> GetOutcome(CropDocumentId documentId,CropRequestId requestId) const;
    CropPruneImpact GetPruneImpact(CropDocumentId documentId,const CropPruneRequest& request) const;

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
