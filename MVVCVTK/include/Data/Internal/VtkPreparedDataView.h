#pragma once

#include "Data/Internal/DataTransactionResources.h"
#include "Host/TrustedDataPort.h"

#include <memory>
#include <string>

// Source-only prepared view. B4 removes the public projection; features build
// and publish this internal type only.
namespace DataInternal {

struct VtkPreparedDataView final {
    static std::shared_ptr<const VtkPreparedDataView> BuildDataView(
        std::shared_ptr<const IDataPayload> payload, VtkImageGridSnapshot source = {});
    static std::shared_ptr<const VtkPreparedDataView> BuildDataView(
        vtkPolyData* mesh, std::string coordinateFrame = "RAS");
    static std::shared_ptr<const SurfaceMeshPayload> BuildMeshPayload(
        vtkPolyData* mesh, std::string coordinateFrame = "RAS");
    static PreparedResource BuildResourceUse(vtkImageData* image, vtkPolyData* mesh,
        std::shared_ptr<const void> backingOwner = {});

    std::shared_ptr<const IDataPayload> payload;
    VtkImageGridSnapshot image;
    VtkSurfaceMeshSnapshot mesh;
    PreparedResource resourceUse;
};

} // namespace DataInternal

namespace FeatureInternal {

class PreparedDataViewPort {
public:
    virtual ~PreparedDataViewPort() = default;
    // 仅 owner thread；注册后视图可直接用于该修订的显示读取。
    virtual std::shared_ptr<const DataInternal::VtkPreparedDataView> SetPreparedDataView(
        const DataRevisionRef& revision,
        std::shared_ptr<const DataInternal::VtkPreparedDataView> view) = 0;
    // 输出正式提交前绑定预备资源；对应实体提交成功后由数据管理器消耗。
    virtual bool AttachPreparedResource(const DataEntityId& outputEntity,
        DataInternal::PreparedResource resource) = 0;
};

PreparedDataViewPort* GetPreparedDataViewPort(TrustedDataWritePort& port);

} // namespace FeatureInternal
