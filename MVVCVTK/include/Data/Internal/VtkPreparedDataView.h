#pragma once

#include "Data/Internal/DataTransactionResources.h"
#include "Host/TrustedDataPort.h"

#include <memory>
#include <string>

// Source-only prepared view. B2b makes this the internal truth; the public
// VtkPreparedDataView remains a Phase 1 boundary projection with the same
// public signature until B4.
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

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable:4996)
#endif
inline std::shared_ptr<const ::VtkPreparedDataView> ToPublic(
    const std::shared_ptr<const VtkPreparedDataView>& view)
{
    if (!view) return {};
    auto result = std::make_shared<::VtkPreparedDataView>();
    result->payload = view->payload;
    result->image = view->image;
    result->mesh = view->mesh;
    result->resourceUse = ToPublic(view->resourceUse);
    return result;
}

inline std::shared_ptr<const VtkPreparedDataView> ToInternal(
    const std::shared_ptr<const ::VtkPreparedDataView>& view)
{
    if (!view) return {};
    auto result = std::make_shared<VtkPreparedDataView>();
    result->payload = view->payload;
    result->image = view->image;
    result->mesh = view->mesh;
    result->resourceUse = ToInternal(view->resourceUse);
    return result;
}
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace DataInternal

namespace FeatureInternal {

class PreparedDataViewPort {
public:
    virtual ~PreparedDataViewPort() = default;
    virtual std::shared_ptr<const DataInternal::VtkPreparedDataView> SetPreparedDataView(
        const DataRevisionRef& revision,
        std::shared_ptr<const DataInternal::VtkPreparedDataView> view) = 0;
};

PreparedDataViewPort* GetPreparedDataViewPort(TrustedDataWritePort& port);

} // namespace FeatureInternal
