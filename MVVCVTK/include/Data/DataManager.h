#pragma once

#include "Data/DataService.h"
#include "Data/Internal/RoiPreparedCandidate.h"
#include "Data/Internal/VtkPreparedDataView.h"

#include <array>
#include <memory>
#include <string>

class ImageGrid3DPayload;

class BaseDataManager
    : public AbstractDataManager
    , public FeatureInternal::RoiOperationPort
    , public FeatureInternal::PreparedDataViewPort {
protected:
    class Impl;
    std::unique_ptr<Impl> m_impl;

    bool SetOwnedImage(vtkSmartPointer<vtkImageData> image, ImageMetadata metadata = {});
    bool SetOwnedLoadImage(vtkSmartPointer<vtkImageData> image, ImageMetadata metadata);
    bool SetLoadImage(
        vtkSmartPointer<vtkImageData> image,
        vtkSmartPointer<vtkImageData> validityMask = {},
        DataProvenance provenance = {},
        ImageMetadata metadata = {});

    bool SetLoadPayload(std::shared_ptr<const ImageGrid3DPayload> payload,
        DataProvenance provenance = {});

public:
    BaseDataManager();
    ~BaseDataManager() noexcept override;

    RoiReadResult GetRoi(const DataGraphSnapshot& graph,
        const DataRevisionRef& roiRef, const DataRevisionRef& sourceRef) const override;
    RoiResult SetRoi(const RoiRequest& request) override;
    RoiOperationResult GetRoiOperation(const DataGraphSnapshot& graph,const RoiOperationRequest& request) const override;
    RoiReadResult GetRoiPreview(const DataGraphSnapshot& graph,const RoiDefinition& definition) const override;
    RoiOperationResult SetRoiOperation(const RoiOperationRequest& request) override;
    FeatureInternal::RoiPrepareResult PrepareRoiOperation(
        const DataGraphSnapshot& graph, const RoiOperationRequest& request) const override;
    RoiOperationResult CommitRoiOperation(
        const RoiOperationRequest& request,
        const std::shared_ptr<const RoiPreparedCandidate>& candidate) override;
    RoiArchiveRestoreResult LoadRoiArchiveReader(const RoiArchiveReader&,const std::vector<RoiSourceMapping>&,const RoiArchiveRestoreOptions& options) override;
    DataGraphSnapshot GetDataGraph() const override;
    DataSnapshot GetData(
        const DataGraphSnapshot& graph,
        const DataRevisionRef& ref) const override;
    DataQueryResult GetDataQuery(
        const DataGraphSnapshot& graph,
        const DataQuery& query) const override;
    std::optional<DataBinding> GetDataBinding(
        const DataGraphSnapshot& graph,
        std::string_view name) const override;
    ProjectDataSnapshot GetProjectData() const override;
    DataRelationStatus GetDataRelation(
        const DataGraphSnapshot& graph,
        const DataRevisionRef& data,
        std::string_view inputRole,
        std::string_view binding) const override;
    VtkImageGridSnapshot GetImageGrid(
        const DataGraphSnapshot& graph,
        const DataRevisionRef& ref) const override;
    VtkImageGridSnapshot GetPrimaryImage() const override;
    VtkLabelMapSnapshot GetLabelMap(
        const DataGraphSnapshot& graph,
        const DataRevisionRef& ref) const override;
    VtkSurfaceMeshSnapshot GetSurfaceMesh(
        const DataGraphSnapshot& graph,
        const DataRevisionRef& ref) const override;
    // B3 Phase 1 deprecated; removal in B5. ReleaseData is the new command.
    DataLifetimeState GetDataLifetime(const DataEntityId& scopeId) const override;
    DataLifetimeState SetDataRelease(const DataEntityId& scopeId) override;
    DataReleaseResult ReleaseData(const DataEntityId& scopeId) override;
    // Source-only internal lifetime access for FeatureInternal::DataLifetimePort.
    std::weak_ptr<DataLifetimeAccess> GetLifetimeAccess(
        const DataEntityId& scopeId) const;
    std::unique_ptr<DataChangeBatch> StartDataChanges() override;
    // Source-only prepared view registration; the public TrustedDataWritePort
    // method was removed in B4.
    std::shared_ptr<const DataInternal::VtkPreparedDataView> SetPreparedDataView(
        const DataRevisionRef& ref,
        std::shared_ptr<const DataInternal::VtkPreparedDataView> prepared) override;
    bool AttachPreparedResource(const DataEntityId& outputEntity,
        DataInternal::PreparedResource resource) override;
    DataEntityId CreateDataEntityId() override;
    bool SetDataType(DataTypeDescriptor descriptor) override;
    DataCommitResult SetDataCommit(DataTransaction transaction, DataCommitReceipt* receipt = nullptr) override;
    DataObserverId AttachDataChange(DataChangeCallback callback) override;
    bool DetachDataChange(DataObserverId observerId) override;

    vtkSmartPointer<vtkImageData> GetVtkImage() const override;
    std::optional<ImageDescriptor> GetImageDescriptor() const override;
    std::array<double, 2> GetScalarRange() const override;
    std::array<double, 3> GetSpacing() const override;
    bool SetSpacing(const std::array<double, 3>& spacing) override;
    DataBindingRevision GetPrimaryBindingRevision() const override;
    std::optional<ImageReadState> GetImageReadState() const override;
    ImageReadResult GetImageReadResult(
        std::size_t maxReadBytes = 0) const override;
    ImageReadResult GetImageReadResult(
        const ImageReadRequest& request,
        const TaskStopToken& stopToken) const override;
    // 后台任务只能读取 admission 时固定的快照。
    ImageReadResult GetImageReadResult(
        const VtkImageGridSnapshot& imageSnapshot,
        const ImageReadRequest& request,
        const TaskStopToken& stopToken) const override;
    ImageReadChunkResult GetImageReadChunk(
        const ImageReadRequest& request,
        std::size_t voxelOffset,
        const TaskStopToken& stopToken) const override;

    bool SetFromBuffer(const VolumeBuffer& buffer) override;
    DataLoadStageSnapshot GetLoadStage() const override;
    // 接纳正式修订；此步骤不切换 primary binding 或视图。
    DataLoadState GetLoadState() const override;
    bool SetLoadActivation(const DataRevisionRef&, DataBindingRevision) override;
    void SetLoadStatus(const DataRevisionRef&, DataLoadStatus) override;
    bool SetLoadAccepted(const DataLoadStageSnapshot& stage) override;
    bool SetLoadCommit(
        const DataLoadStageSnapshot& expectedStage,
        VtkImageGridSnapshot& published) override;
    bool ClearLoadStage() override;
    void ClearRetiredLoad(const DataEntityId&) override;

    bool ExportData(
        const VtkImageGridSnapshot& imageSnapshot,
        const std::string& outputDir,
        const DataExportParams& params) override;
    bool ExportData(
        const VtkImageGridSnapshot& imageSnapshot,
        const std::string& outputDir,
        const DataExportParams& params,
        const TaskStopToken& stopToken) override;
    bool ExportSlices(
        const VtkImageGridSnapshot& imageSnapshot,
        const std::string& dirPath,
        Orientation orientation,
        const WindowLevelParams& windowLevel,
        const std::array<double, 16>& modelToWorldMatrix,
        const TaskStopToken& stopToken) override;
    bool ExportSlices(
        const std::string& dirPath,
        Orientation orientation,
        const WindowLevelParams& windowLevel,
        const std::array<double, 16>& modelToWorldMatrix) override;
    bool ExportSlices(
        const std::string& dirPath,
        Orientation orientation,
        const WindowLevelParams& windowLevel,
        const std::array<double, 16>& modelToWorldMatrix,
        const TaskStopToken& stopToken) override;
};

class RawVolumeDataManager : public BaseDataManager {
public:
    RawVolumeDataManager();
    ~RawVolumeDataManager() noexcept override;
    bool SetDataLoaded(
        const std::string& filePath,
        const VolumeLayout& layout) override;
    bool SetDataLoaded(
        const std::string& filePath,
        const VolumeLayout& layout,
        const TaskStopToken& stopToken) override;
    bool SetFromBuffer(const VolumeBuffer& buffer) override;
    bool SetFromBuffer(
        const VolumeBuffer& buffer,
        const TaskStopToken& stopToken) override;
    bool SetImageSnapshot(vtkSmartPointer<vtkImageData> image, ImageMetadata metadata);
};

class TiffVolumeDataManager : public BaseDataManager {
public:
    TiffVolumeDataManager();
    ~TiffVolumeDataManager() noexcept override;
    bool SetDataLoaded(
        const std::string& filePath,
        const VolumeLayout& layout) override;
    bool SetDataLoaded(
        const std::string& filePath,
        const VolumeLayout& layout,
        const TaskStopToken& stopToken) override;

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
