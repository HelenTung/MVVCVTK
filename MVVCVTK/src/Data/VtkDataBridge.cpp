#include "Data/VtkDataBridge.h"
#include "Data/Internal/ImageScalarStorageImpl.h"
#include "Data/Internal/PayloadFactories.h"
#include "Data/Internal/RoiPreparedCandidate.h"
#include "Data/Internal/VtkPreparedDataView.h"

#include "Support/VtkDataResourceLease.h"
#include "Support/BackedVtkArray.h"

namespace {
std::shared_ptr<const DataInternal::VtkPreparedDataView>
BuildInternalPreparedDataView(std::shared_ptr<const IDataPayload> payload,
    VtkImageGridSnapshot source);
DataInternal::PreparedResource BuildInternalPreparedResourceUse(
    vtkImageData* image, vtkPolyData* mesh, std::shared_ptr<const void> backingOwner)
{
    if (!image && !mesh) return {};
    struct ResourceLease final : DataResourceLease {
        explicit ResourceLease(std::shared_ptr<const void> owner) : backing(std::move(owner)) {}
        std::shared_ptr<const void> backing;
    };
    DataInternal::PreparedResource resource{
        std::make_shared<const ResourceLease>(std::move(backingOwner)),
        "prepared-render-arrays", DataResourceKind::RenderObject};
    VtkDataResourceLease::AttachImage(image, resource.lease);
    VtkDataResourceLease::AttachMesh(mesh, resource.lease);
    return resource;
}
}
#include "Support/MappedArrayStorage.h"
#include "Support/LabelMapBuilder.h"
#include "Support/MeshVtkStorage.h"

#include <vtkCellArray.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkDataArray.h>
#include <vtkCellData.h>
#include <vtkDataSetAttributes.h>
#include <vtkVariant.h>
#include <vtkDoubleArray.h>
#include <vtkIdList.h>
#include <vtkImageData.h>
#include <vtkInformation.h>
#include <vtkInformationVector.h>
#include <vtkMatrix3x3.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkTriangleFilter.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <set>
#include <utility>

bool VtkRenderInputView::GetValid() const noexcept {
    if(!data||bool(image)==bool(mesh))return false;
    const auto sameData=[this](const DataSnapshot& typed) {
        return typed&&typed->self==data->self&&typed->payload==data->payload;
    };
    if(image) {
        if(meshView||!imageView||!sameData(imageView->data)||imageView->image!=image
            ||imageView->validityMask!=validityMask||imageView->binding.has_value()!=binding.has_value())return false;
        return !binding||(imageView->binding->name==binding->name&&imageView->binding->revision==binding->revision
            &&imageView->binding->target==binding->target);
    }
    return !imageView&&!validityMask&&meshView&&sameData(meshView->data)&&meshView->mesh==mesh;
}

VtkRenderInputSnapshot VtkRenderInputView::FromImage(VtkImageGridSnapshot image) {
    if(!image)return {};
    auto value=std::make_shared<VtkRenderInputView>();value->graph=image->graph;value->binding=image->binding;
    value->data=image->data;value->image=image->image;value->validityMask=image->validityMask;
    value->imageView=std::move(image);return value;
}
VtkRenderInputSnapshot VtkRenderInputView::FromMesh(DataGraphSnapshot graph,std::optional<DataBinding> binding,VtkSurfaceMeshSnapshot mesh) {
    if(!mesh)return {};
    auto value=std::make_shared<VtkRenderInputView>();value->graph=std::move(graph);value->binding=std::move(binding);
    value->data=mesh->data;value->mesh=mesh->mesh;value->meshView=std::move(mesh);return value;
}

namespace {

std::optional<std::vector<MeshField>> BuildMeshAttributes(vtkDataSetAttributes* fields,vtkIdType tuples)
{
    if(!fields||tuples<0)return {};
    std::vector<MeshField> result;result.reserve(fields->GetNumberOfArrays());
    for(int index=0;index<fields->GetNumberOfArrays();++index) {
        auto* array=vtkDataArray::SafeDownCast(fields->GetAbstractArray(index));
        if(!array||!array->GetName()||array->GetNumberOfTuples()!=tuples||array->GetNumberOfComponents()<=0)return {};
        MeshField attribute;attribute.name=array->GetName();attribute.componentCount=array->GetNumberOfComponents();
        PagedArray<double> values;
        if(static_cast<std::uint64_t>(tuples)>std::numeric_limits<std::size_t>::max()/attribute.componentCount)return {};
        values.reserve(static_cast<std::size_t>(tuples)*attribute.componentCount);
        for(vtkIdType tuple=0;tuple<tuples;++tuple)for(int component=0;component<array->GetNumberOfComponents();++component) {
            const auto value=array->GetComponent(tuple,component);
            if(!std::isfinite(value))return {};
            // The formal mesh attribute representation is double. Reject integer precision loss.
            const auto type=array->GetDataType();
            if(type==VTK_UNSIGNED_LONG_LONG) {
                const auto integer=array->GetVariantValue(tuple*array->GetNumberOfComponents()+component).ToUnsignedLongLong();
                if(value<0||value>=18446744073709551616.0||static_cast<unsigned long long>(value)!=integer)return {};
            } else if(type==VTK_LONG_LONG||type==VTK_ID_TYPE) {
                const auto integer=array->GetVariantValue(tuple*array->GetNumberOfComponents()+component).ToLongLong();
                if(value< -9223372036854775808.0||value>=9223372036854775808.0||static_cast<long long>(value)!=integer)return {};
            }
            values.push_back(value);
        }
        if(fields->GetScalars()==array)attribute.activeRoles|=MeshAttributeRoles::scalars;
        if(fields->GetVectors()==array)attribute.activeRoles|=MeshAttributeRoles::vectors;
        if(fields->GetNormals()==array)attribute.activeRoles|=MeshAttributeRoles::normals;
        if(fields->GetTCoords()==array)attribute.activeRoles|=MeshAttributeRoles::textureCoordinates;
        if(fields->GetTensors()==array)attribute.activeRoles|=MeshAttributeRoles::tensors;
        attribute.values=values.Finish();result.push_back(std::move(attribute));
    }
    return result;
}


std::shared_ptr<const DataResourceLease> StartDataUse(const DataSnapshot& data)
{
    const auto lifetime = data->lifetime.lock();
    return lifetime ? lifetime->StartResourceUse(data->self, "VtkDataBridge", DataResourceKind::RenderObject) : nullptr;
}

ImageValueType GetImageValueType(const int vtkType) noexcept
{
    switch (vtkType) {
    case VTK_CHAR:
        return std::numeric_limits<char>::is_signed
            ? ImageValueType::Int8 : ImageValueType::UInt8;
    case VTK_SIGNED_CHAR:
        return ImageValueType::Int8;
    case VTK_UNSIGNED_CHAR:
        return ImageValueType::UInt8;
    case VTK_SHORT:
        return ImageValueType::Int16;
    case VTK_UNSIGNED_SHORT:
        return ImageValueType::UInt16;
    case VTK_INT:
        return ImageValueType::Int32;
    case VTK_UNSIGNED_INT:
        return ImageValueType::UInt32;
    case VTK_LONG:
        return sizeof(long) == sizeof(std::int64_t)
            ? ImageValueType::Int64 : ImageValueType::Int32;
    case VTK_UNSIGNED_LONG:
        return sizeof(unsigned long) == sizeof(std::uint64_t)
            ? ImageValueType::UInt64 : ImageValueType::UInt32;
    case VTK_LONG_LONG:
        return ImageValueType::Int64;
    case VTK_UNSIGNED_LONG_LONG:
        return ImageValueType::UInt64;
    case VTK_FLOAT:
        return ImageValueType::Float32;
    case VTK_DOUBLE:
        return ImageValueType::Float64;
    default:
        return ImageValueType::Unknown;
    }
}

int GetVtkValueType(const ImageValueType valueType) noexcept
{
    switch (valueType) {
    case ImageValueType::Int8: return VTK_SIGNED_CHAR;
    case ImageValueType::UInt8: return VTK_UNSIGNED_CHAR;
    case ImageValueType::Int16: return VTK_SHORT;
    case ImageValueType::UInt16: return VTK_UNSIGNED_SHORT;
    case ImageValueType::Int32: return VTK_INT;
    case ImageValueType::UInt32: return VTK_UNSIGNED_INT;
    case ImageValueType::Int64: return VTK_LONG_LONG;
    case ImageValueType::UInt64: return VTK_UNSIGNED_LONG_LONG;
    case ImageValueType::Float32: return VTK_FLOAT;
    case ImageValueType::Float64: return VTK_DOUBLE;
    case ImageValueType::Unknown:
    default:
        return VTK_VOID;
    }
}

bool GetByteCount(
    vtkDataArray* values,
    std::size_t& byteCount) noexcept
{
    byteCount = 0;
    if (!values || values->GetDataSize() < 0
        || values->GetDataTypeSize() <= 0) {
        return false;
    }
    const auto count = static_cast<std::uint64_t>(values->GetDataSize());
    const auto bytes = static_cast<std::size_t>(values->GetDataTypeSize());
    if (count > std::numeric_limits<std::size_t>::max() / bytes) {
        return false;
    }
    byteCount = static_cast<std::size_t>(count) * bytes;
    return true;
}

std::optional<GridGeometry3D> GetGridGeometry(vtkImageData* image)
{
    if (!image) return std::nullopt;
    GridGeometry3D geometry;
    image->GetExtent(geometry.extent.data());
    image->GetDimensions(geometry.dimensions.data());
    image->GetSpacing(geometry.spacing.data());
    image->GetOrigin(geometry.origin.data());
    const auto* direction = image->GetDirectionMatrix();
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 3; ++column) {
            geometry.direction[row * 3 + column] = direction
                ? direction->GetElement(
                    static_cast<int>(row), static_cast<int>(column))
                : (row == column ? 1.0 : 0.0);
        }
    }
    return GetGridGeometryValid(geometry)
        ? std::optional<GridGeometry3D>{ geometry }
        : std::optional<GridGeometry3D>{};
}

bool GetGeometrySame(
    const GridGeometry3D& left,
    const GridGeometry3D& right) noexcept
{
    return left.extent == right.extent
        && left.dimensions == right.dimensions
        && left.spacing == right.spacing
        && left.origin == right.origin
        && left.direction == right.direction
        && left.coordinateFrame == right.coordinateFrame;
}

vtkSmartPointer<vtkImageData> BuildImageShell(
    const GridGeometry3D& geometry,
    const int vtkType,
    const std::size_t componentCount,
    const std::uint8_t* values,
    const std::size_t valueBytes)
{
    if (!values || vtkType == VTK_VOID || componentCount == 0
        || componentCount > static_cast<std::size_t>(
            std::numeric_limits<int>::max())) {
        return {};
    }
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetExtent(
        geometry.extent[0], geometry.extent[1],
        geometry.extent[2], geometry.extent[3],
        geometry.extent[4], geometry.extent[5]);
    image->SetSpacing(geometry.spacing.data());
    image->SetOrigin(geometry.origin.data());
    auto direction = vtkSmartPointer<vtkMatrix3x3>::New();
    direction->DeepCopy(geometry.direction.data());
    image->SetDirectionMatrix(direction);
    image->AllocateScalars(vtkType, static_cast<int>(componentCount));
    void* const target = image->GetScalarPointer();
    vtkDataArray* const scalars = image->GetPointData()
        ? image->GetPointData()->GetScalars() : nullptr;
    std::size_t targetBytes = 0;
    if (!target || !GetByteCount(scalars, targetBytes)
        || targetBytes != valueBytes) {
        return {};
    }
    std::memcpy(target, values, valueBytes);
    return image;
}

bool GetPayloadSame(const IDataPayload* left, const IDataPayload* right)
{
    if (left == right) return true;
    if (const auto* image = dynamic_cast<const ImageGrid3DPayload*>(left)) {
        const auto* other = dynamic_cast<const ImageGrid3DPayload*>(right);
        return other && image->GetValues() == other->GetValues()
            && image->GetValidityMask() == other->GetValidityMask()
            && image->GetValueType() == other->GetValueType()
            && image->GetComponentCount() == other->GetComponentCount()
            && GetGeometrySame(image->GetGeometry(), other->GetGeometry());
    }
    if (const auto* mesh = dynamic_cast<const SurfaceMeshPayload*>(left)) {
        const auto* other = dynamic_cast<const SurfaceMeshPayload*>(right);
        return other && &mesh->GetPointValues() == &other->GetPointValues()
            && &mesh->GetTriangleIndices() == &other->GetTriangleIndices()
            && &mesh->GetPointFields() == &other->GetPointFields();
    }
    return false;
}

template<class View>
std::shared_ptr<const View> GetCanonicalView(std::shared_ptr<const View> cached, DataSnapshot data)
{
    if (!cached || !cached->data || !GetPayloadSame(cached->data->payload.get(), data->payload.get())) return {};
    if (cached->data == data) return cached;
    auto view = std::make_shared<View>(*cached);
    auto retained = std::make_shared<std::pair<DataSnapshot, std::shared_ptr<const View>>>(std::move(data), std::move(cached));
    view->data = DataSnapshot(retained, retained->first.get());
    return view;
}
} // namespace

class VtkDataBridge::Impl final {
public:
    mutable std::mutex mutex;
    mutable std::map<
        DataRevisionRef,
        std::weak_ptr<const VtkImageGridView>> images;
    mutable std::map<
        DataRevisionRef,
        std::weak_ptr<const VtkLabelMapView>> labels;
    mutable std::map<
        DataRevisionRef,
        std::weak_ptr<const VtkSurfaceMeshView>> meshes;
};

VtkDataBridge::VtkDataBridge()
    : m_impl(std::make_unique<Impl>())
{
}

VtkDataBridge::~VtkDataBridge() = default;

std::shared_ptr<const ImageGrid3DPayload>
VtkDataBridge::CreateImagePayload(
    vtkImageData* image,
    vtkImageData* validityMask,
    ImageMetadata metadata) const
{
    try {
        const auto geometry = GetGridGeometry(image);
        vtkDataArray* const scalars = image && image->GetPointData()
            ? image->GetPointData()->GetScalars() : nullptr;
        std::size_t byteCount = 0;
        const auto valueType = scalars
            ? GetImageValueType(scalars->GetDataType())
            : ImageValueType::Unknown;
        if (!geometry || !scalars
            || valueType == ImageValueType::Unknown
            || scalars->GetNumberOfComponents() <= 0
            || !GetByteCount(scalars, byteCount)
            || (byteCount != 0 && !scalars->GetVoidPointer(0))) {
            return {};
        }
        auto values = std::make_shared<std::vector<std::uint8_t>>(byteCount);
        if (byteCount != 0) {
            std::memcpy(values->data(), scalars->GetVoidPointer(0), byteCount);
        }

        DataBytes maskBytes;
        if (validityMask) {
            const auto maskGeometry = GetGridGeometry(validityMask);
            vtkDataArray* const mask = validityMask->GetPointData()
                ? validityMask->GetPointData()->GetScalars() : nullptr;
            std::size_t maskByteCount = 0;
            if (!maskGeometry || !GetGeometrySame(*geometry, *maskGeometry)
                || !mask || mask->GetDataType() != VTK_UNSIGNED_CHAR
                || mask->GetNumberOfComponents() != 1
                || !GetByteCount(mask, maskByteCount)
                || maskByteCount != *GetGridVoxelCount(*geometry)
                || !mask->GetVoidPointer(0)) {
                return {};
            }
            auto bytes = std::make_shared<std::vector<std::uint8_t>>(
                maskByteCount);
            std::memcpy(bytes->data(), mask->GetVoidPointer(0), maskByteCount);
            maskBytes = std::move(bytes);
        }
        // 外部 VTK 对象可能带有过期范围缓存；只验证已隔离的冻结副本。
        auto frozenScalars = vtkSmartPointer<vtkDataArray>::Take(
            vtkDataArray::CreateDataArray(scalars->GetDataType()));
        frozenScalars->SetNumberOfComponents(scalars->GetNumberOfComponents());
        frozenScalars->SetVoidArray(values->data(), scalars->GetNumberOfValues(), 1);
        std::array<double, 2> range{};
        frozenScalars->GetRange(range.data(), 0);
        auto storage = std::shared_ptr<ImageScalarStorage>(
            new ImageScalarStorage(values, values->data(), values->size()));
        // The frozen storage keeps its ctor inline for data-only consumers;
        // the verified-range cache is created here on first publication.
        storage->m_impl = std::make_shared<DataInternal::ImageScalarStorageImpl>();
        storage->m_impl->verifiedRange = DataInternal::ImageScalarStorageImpl::ScalarRange{
            valueType, std::vector<std::array<double, 2>>(scalars->GetNumberOfComponents()) };
        // 第一次 GetRange 已计算所有组件，后续读取只复制 VTK 缓存。
        for (int component = 0; component < scalars->GetNumberOfComponents(); ++component) {
            frozenScalars->GetRange(storage->m_impl->verifiedRange->components[component].data(), component);
        }
        auto payload = std::shared_ptr<const ImageGrid3DPayload>(new ImageGrid3DPayload(
            *geometry,
            valueType,
            static_cast<std::size_t>(scalars->GetNumberOfComponents()),
            std::move(storage),
            std::move(maskBytes),
            range,
            std::move(metadata), ImageGrid3DPayload::SnapshotUse{}));
        return payload->GetValid() ? payload : nullptr;
    }
    catch (...) {
        return {};
    }
}

std::shared_ptr<const ImageGrid3DPayload> VtkDataBridge::BuildImagePayload(
    vtkSmartPointer<vtkImageData> image, ImageMetadata metadata) const
{
    if (!image || image->GetReferenceCount() != 1 || !image->GetPointData()) return {};
    const auto geometry = GetGridGeometry(image);
    auto* values = image->GetPointData()->GetScalars();
    std::size_t bytes = 0;
    if (!geometry || !values || values->GetReferenceCount() != 1 || !GetByteCount(values, bytes)) return {};
    const auto type = GetImageValueType(values->GetDataType());
    const auto components = values->GetNumberOfComponents();
    std::array<double, 2> range{};
    // 内部生产者已计算的范围仍在原数组上；移交时保留各组件可信结果。
    values->GetRange(range.data(), 0);
    auto owner = std::make_shared<vtkSmartPointer<vtkDataArray>>(values);
    auto storage = std::shared_ptr<ImageScalarStorage>(new ImageScalarStorage(owner, values->GetVoidPointer(0), bytes));
    storage->m_impl = std::make_shared<DataInternal::ImageScalarStorageImpl>();
    storage->m_impl->verifiedRange = DataInternal::ImageScalarStorageImpl::ScalarRange{
        type, std::vector<std::array<double, 2>>(components) };
    for (int component = 0; component < components; ++component) {
        values->GetRange(storage->m_impl->verifiedRange->components[component].data(), component);
    }
    image->GetPointData()->SetScalars(nullptr);
    auto payload = std::shared_ptr<const ImageGrid3DPayload>(new ImageGrid3DPayload(
        *geometry, type, static_cast<std::size_t>(components), std::move(storage), {},
        range, std::move(metadata), ImageGrid3DPayload::SnapshotUse{}));
    return payload->GetValid() ? payload : nullptr;
}

std::shared_ptr<const LabelMap3DPayload>
VtkDataBridge::CreateLabelPayload(vtkImageData* labels) const
{
    try {
        const auto geometry = GetGridGeometry(labels);
        vtkDataArray* const scalars = labels && labels->GetPointData()
            ? labels->GetPointData()->GetScalars() : nullptr;
        const auto voxelCount = geometry
            ? GetGridVoxelCount(*geometry) : std::optional<std::size_t>{};
        if (!geometry || !voxelCount || !scalars
            || scalars->GetNumberOfComponents() != 1
            || scalars->GetNumberOfTuples()
                != static_cast<vtkIdType>(*voxelCount)) {
            return {};
        }
        const auto* source = scalars->GetVoidPointer(0);
        if (!source) return {};
        // 按原始整数类型复制，保留负标签和超出 double 精确范围的 64 位值。
        const auto create = [&](auto value) -> std::shared_ptr<const LabelMap3DPayload> {
            using Integer = decltype(value);
            if (*voxelCount > std::numeric_limits<std::size_t>::max() / sizeof(Integer)) return {};
            auto values = std::make_unique<std::vector<Integer>>(*voxelCount);
            std::memcpy(values->data(), source, values->size() * sizeof(Integer));
            // 外部 VTK 只复制一次；内部独占候选直接冻结，公开共享构造仍隔离可写别名。
            return LabelMapBuilder::Build(*geometry, std::move(values));
        };
        switch (GetImageValueType(scalars->GetDataType())) {
        case ImageValueType::Int8: return create(std::int8_t{});
        case ImageValueType::UInt8: return create(std::uint8_t{});
        case ImageValueType::Int16: return create(std::int16_t{});
        case ImageValueType::UInt16: return create(std::uint16_t{});
        case ImageValueType::Int32: return create(std::int32_t{});
        case ImageValueType::UInt32: return create(std::uint32_t{});
        case ImageValueType::Int64: return create(std::int64_t{});
        case ImageValueType::UInt64: return create(std::uint64_t{});
        default: return {};
        }
    }
    catch (...) {
        return {};
    }
}

std::shared_ptr<const SurfaceMeshPayload>
VtkDataBridge::CreateMeshPayload(vtkPolyData* mesh, std::string coordinateFrame) const
{
    if (!mesh) return {};
    try {
        // 三角化可能丢弃不匹配的数组；先拒绝源 schema 错误，不能把丢失属性当作成功。
        const auto schema=[](vtkDataSetAttributes* fields,vtkIdType count){
            for(int i=0;i<fields->GetNumberOfArrays();++i){auto* value=vtkDataArray::SafeDownCast(fields->GetAbstractArray(i));
                if(!value || !value->GetName() || value->GetNumberOfComponents()<=0 || value->GetNumberOfTuples()!=count)return false;}
            return true;
        };
        if(!schema(mesh->GetPointData(),mesh->GetNumberOfPoints()) || !schema(mesh->GetCellData(),mesh->GetNumberOfCells()))return {};
        auto triangles = vtkSmartPointer<vtkTriangleFilter>::New();
        triangles->SetInputData(mesh);
        triangles->PassLinesOff();
        triangles->PassVertsOff();
        triangles->Update();
        vtkPolyData* const output = triangles->GetOutput();
        vtkPoints* const points = output ? output->GetPoints() : nullptr;
        vtkCellArray* const polys = output ? output->GetPolys() : nullptr;
        if (!output) return {};
        if (!points || !polys) {
            if (output->GetNumberOfPoints() != 0
                || output->GetNumberOfCells() != 0) {
                return {};
            }
            auto payload = std::make_shared<const SurfaceMeshPayload>(
                std::vector<double>{}, std::vector<std::uint64_t>{},std::vector<MeshAttribute>{},std::move(coordinateFrame));
            return payload->GetValid() ? payload : nullptr;
        }

        PagedArray<double> vertices;
        if (points->GetNumberOfPoints() < 0
            || static_cast<std::uint64_t>(points->GetNumberOfPoints())
                > std::numeric_limits<std::size_t>::max() / 3U) return {};
        vertices.reserve(static_cast<std::size_t>(points->GetNumberOfPoints())*3);
        for(vtkIdType index=0;index<points->GetNumberOfPoints();++index){
            double value[3];points->GetPoint(index,value);vertices.insert(vertices.end(),value,value+3);
        }
        PagedArray<std::uint64_t> cells;
        auto ids = vtkSmartPointer<vtkIdList>::New();
        polys->InitTraversal();
        while (polys->GetNextCell(ids)) {
            if (ids->GetNumberOfIds() != 3) return {};
            for (vtkIdType index = 0; index < 3; ++index) {
                const auto value = ids->GetId(index);
                if (value < 0) return {};
                cells.push_back(static_cast<std::uint64_t>(value));
            }
        }
        auto pointAttributes=BuildMeshAttributes(output->GetPointData(),output->GetNumberOfPoints());
        auto cellAttributes=BuildMeshAttributes(output->GetCellData(),output->GetNumberOfCells());
        if(!pointAttributes||!cellAttributes)return {};
        return MeshPayloadBuilder::Build(vertices.Finish(),cells.Finish(),std::move(*pointAttributes),std::move(coordinateFrame),std::move(*cellAttributes));
    }
    catch (...) {
        return {};
    }
}

std::shared_ptr<const VtkPreparedDataView> VtkPreparedDataView::BuildDataView(
    std::shared_ptr<const IDataPayload> payload, VtkImageGridSnapshot source)
{
    return DataInternal::ToPublic(BuildInternalPreparedDataView(
        std::move(payload), std::move(source)));
}

std::shared_ptr<const VtkPreparedDataView> VtkPreparedDataView::BuildDataView(vtkPolyData* mesh, std::string coordinateFrame)
{
    return DataInternal::ToPublic(
        BuildInternalPreparedDataView(
            BuildMeshPayload(mesh,std::move(coordinateFrame)), VtkImageGridSnapshot{}));
}

std::shared_ptr<const SurfaceMeshPayload> VtkPreparedDataView::BuildMeshPayload(vtkPolyData* mesh, std::string coordinateFrame)
{
    return VtkDataBridge{}.CreateMeshPayload(mesh,std::move(coordinateFrame));
}

DataPreparedResource VtkPreparedDataView::BuildResourceUse(
    vtkImageData* image, vtkPolyData* mesh, std::shared_ptr<const void> backingOwner)
{
    return DataInternal::ToPublic(
        BuildInternalPreparedResourceUse(image, mesh, std::move(backingOwner)));
}

std::shared_ptr<const DataInternal::VtkPreparedDataView>
DataInternal::VtkPreparedDataView::BuildDataView(
    std::shared_ptr<const IDataPayload> payload, VtkImageGridSnapshot source)
{
    return BuildInternalPreparedDataView(std::move(payload), std::move(source));
}

std::shared_ptr<const DataInternal::VtkPreparedDataView>
DataInternal::VtkPreparedDataView::BuildDataView(
    vtkPolyData* mesh, std::string coordinateFrame)
{
    return BuildInternalPreparedDataView(
        DataInternal::VtkPreparedDataView::BuildMeshPayload(mesh, std::move(coordinateFrame)),
        VtkImageGridSnapshot{});
}

std::shared_ptr<const SurfaceMeshPayload>
DataInternal::VtkPreparedDataView::BuildMeshPayload(
    vtkPolyData* mesh, std::string coordinateFrame)
{
    return VtkDataBridge{}.CreateMeshPayload(mesh, std::move(coordinateFrame));
}

DataInternal::PreparedResource DataInternal::VtkPreparedDataView::BuildResourceUse(
    vtkImageData* image, vtkPolyData* mesh, std::shared_ptr<const void> backingOwner)
{
    return BuildInternalPreparedResourceUse(image, mesh, std::move(backingOwner));
}

namespace {
std::shared_ptr<const DataInternal::VtkPreparedDataView>
BuildInternalPreparedDataView(
    std::shared_ptr<const IDataPayload> payload, VtkImageGridSnapshot source)
{
    if (!payload) return {};
    auto result = std::make_shared<DataInternal::VtkPreparedDataView>();
    result->payload = std::move(payload);
    result->resourceUse = {std::make_shared<const DataResourceLease>(), "prepared-vtk-view", DataResourceKind::RenderObject};
    auto draft = std::make_shared<const DataRevision>(DataRevision{{}, result->payload->GetDataType(), {}, result->payload});
    VtkDataBridge worker;
    if (const auto* image = dynamic_cast<const ImageGrid3DPayload*>(result->payload.get())) {
        if (!image->GetValid()) return {};
        const auto* root = source && source->data
            ? dynamic_cast<const ImageGrid3DPayload*>(source->data->payload.get()) : nullptr;
        if (root && source->image && source->image->GetPointData() && source->image->GetPointData()->GetScalars()
            && root->GetValues() == image->GetValues()
            && GetGeometrySame(root->GetGeometry(), image->GetGeometry())) {
            auto view = std::make_shared<VtkImageGridView>();
            view->data = draft;
            view->image = vtkSmartPointer<vtkImageData>::New();
            const auto& geometry=image->GetGeometry();
            view->image->SetExtent(geometry.extent[0],geometry.extent[1],geometry.extent[2],geometry.extent[3],geometry.extent[4],geometry.extent[5]);view->image->SetOrigin(geometry.origin.data());
            view->image->SetSpacing(geometry.spacing.data());view->image->SetDirectionMatrix(geometry.direction.data());
            view->image->GetPointData()->SetScalars(source->image->GetPointData()->GetScalars());
            // The scalar allocation belongs to Root. Only this result's shell and mask carry its lease.
            VtkDataResourceLease::Attach(view->image, result->resourceUse.lease);
            VtkDataResourceLease::Attach(view->image->GetPointData(), result->resourceUse.lease);
            if (image->GetValidityMask()) {
                view->validityMask = BuildImageShell(image->GetGeometry(), VTK_UNSIGNED_CHAR, 1,
                    image->GetValidityMask()->data(), image->GetValidityMask()->size());
                if (!view->validityMask) return {};
                VtkDataResourceLease::AttachImage(view->validityMask, result->resourceUse.lease);
            }
            result->image = std::move(view);
        } else {
            result->image = worker.GetImageGrid(draft);
            if (!result->image) return {};
            VtkDataResourceLease::AttachImage(result->image->image, result->resourceUse.lease);
            VtkDataResourceLease::AttachImage(result->image->validityMask, result->resourceUse.lease);
        }
    } else if (dynamic_cast<const SurfaceMeshPayload*>(result->payload.get())) {
        result->mesh = worker.GetSurfaceMesh(draft);
        if (!result->mesh) return {};
        VtkDataResourceLease::AttachMesh(result->mesh->mesh, result->resourceUse.lease);
    } else return {};
    return result;
}
} // namespace

std::shared_ptr<const VtkPreparedDataView> VtkDataBridge::BuildDataView(
    std::shared_ptr<const IDataPayload> payload, VtkImageGridSnapshot source)
{
    return DataInternal::ToPublic(BuildInternalPreparedDataView(
        std::move(payload), std::move(source)));
}

std::shared_ptr<const VtkPreparedDataView> VtkDataBridge::SetPreparedDataView(
    const DataRevisionRef& ref, std::shared_ptr<const VtkPreparedDataView> prepared)
{
    if (!GetDataRevisionRefValid(ref) || !prepared || !prepared->payload || !prepared->resourceUse.lease
        || static_cast<bool>(prepared->image) == static_cast<bool>(prepared->mesh)) return {};
    auto result = std::make_shared<VtkPreparedDataView>(*prepared);
    auto data = std::make_shared<const DataRevision>(DataRevision{ref, prepared->payload->GetDataType(), {}, prepared->payload});
    if (prepared->image) {
        auto view = std::make_shared<VtkImageGridView>(*prepared->image);
        view->data = data;
        result->image = view;
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->images[ref] = std::move(view);
    } else {
        auto view = std::make_shared<VtkSurfaceMeshView>(*prepared->mesh);
        view->data = data;
        result->mesh = view;
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->meshes[ref] = std::move(view);
    }
    return result;
}

VtkImageGridSnapshot VtkDataBridge::GetImageGrid(DataSnapshot data) const
{
    if (!data || data->type != DataTypes::imageGrid3D) return {};
    const auto lease = StartDataUse(data);
    if (GetDataEntityIdValid(data->lifetimeScope) && !lease) return {};
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->images.find(data->self);
        if (found != m_impl->images.end()) {
            if (auto cached = found->second.lock()) {
                if (auto canonical = GetCanonicalView(std::move(cached), data)) return canonical;
            }
        }
    }
    const auto* payload = dynamic_cast<const ImageGrid3DPayload*>(
        data->payload.get());
    if (!payload || !payload->GetValid() || !payload->GetValues()) return {};
    const auto& geometry = payload->GetGeometry();
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetExtent(geometry.extent[0], geometry.extent[1], geometry.extent[2],
        geometry.extent[3], geometry.extent[4], geometry.extent[5]);
    image->SetSpacing(geometry.spacing.data());
    image->SetOrigin(geometry.origin.data());
    image->SetDirectionMatrix(geometry.direction.data());
    auto scalars = vtkSmartPointer<vtkDataArray>::Take(
        vtkDataArray::CreateDataArray(GetVtkValueType(payload->GetValueType())));
    const auto scalarSize = GetImageValueBytes(payload->GetValueType());
    const auto count = payload->GetValues()->size() / scalarSize;
    if (!scalars || count > static_cast<std::size_t>(std::numeric_limits<vtkIdType>::max())) return {};
    scalars->SetNumberOfComponents(static_cast<int>(payload->GetComponentCount()));
    // 可信只读壳不共享管线对象；写标量的算法必须创建独立输出。
    // save=1 不让 VTK 释放借用数组，真实存储 owner 负责释放。
    scalars->SetVoidArray(payload->GetValues()->m_data, static_cast<vtkIdType>(count), 1);
    const auto& frozenValues = payload->GetValues();
    const auto verified = frozenValues && frozenValues->m_impl
        ? frozenValues->m_impl->verifiedRange
        : std::optional<DataInternal::ImageScalarStorageImpl::ScalarRange>{};
    if (verified && verified->valueType == payload->GetValueType()
        && verified->components.size() == payload->GetComponentCount()) {
        // VTK 9.4 的普通分量范围缓存；不冒充 finite-only 或向量模长范围。
        // 每个壳拥有独立 information，Modified() 仍按 VTK 原生规则清除此缓存。
        auto ranges = vtkSmartPointer<vtkInformationVector>::New();
        ranges->SetNumberOfInformationObjects(scalars->GetNumberOfComponents());
        // PER_COMPONENT 存在即表示整组有效，不能只填首组件。
        for (int component = 0; component < scalars->GetNumberOfComponents(); ++component) {
            ranges->GetInformationObject(component)->Set(
                vtkDataArray::COMPONENT_RANGE(), verified->components[component].data(), 2);
        }
        scalars->GetInformation()->Set(vtkAbstractArray::PER_COMPONENT(), ranges);
    }
    auto owner = new ImageScalarBytes(payload->GetValues());
    auto keepAlive = vtkSmartPointer<vtkCallbackCommand>::New();
    keepAlive->SetClientData(owner);
    keepAlive->SetClientDataDeleteCallback([](void* p) { delete static_cast<ImageScalarBytes*>(p); });
    keepAlive->SetCallback([](vtkObject*, unsigned long, void*, void*) {});
    scalars->AddObserver(vtkCommand::DeleteEvent, keepAlive);
    image->GetPointData()->SetScalars(scalars);
    if (!image) return {};
    vtkSmartPointer<vtkImageData> mask;
    if (payload->GetValidityMask()) {
        mask = BuildImageShell(
            payload->GetGeometry(),
            VTK_UNSIGNED_CHAR,
            1,
            payload->GetValidityMask()->data(),
            payload->GetValidityMask()->size());
        if (!mask) return {};
    }
    VtkDataResourceLease::AttachImage(image, lease);
    VtkDataResourceLease::AttachImage(mask, lease);
    auto view = std::make_shared<const VtkImageGridView>(VtkImageGridView{
        {}, {}, std::move(data), image, mask });
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        auto& cached = m_impl->images[view->data->self];
        if (auto existing = cached.lock()) {
            if (auto canonical = GetCanonicalView(std::move(existing), view->data)) return canonical;
        }
        cached = view;
    }
    return view;
}

VtkLabelMapSnapshot VtkDataBridge::GetLabelMap(DataSnapshot data) const
{
    if (!data || data->type != DataTypes::labelMap3D) return {};
    const auto lease = StartDataUse(data);
    if (GetDataEntityIdValid(data->lifetimeScope) && !lease) return {};
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->labels.find(data->self);
        if (found != m_impl->labels.end()) {
            if (auto cached = found->second.lock()) {
                if (auto canonical = GetCanonicalView(std::move(cached), data)) return canonical;
            }
        }
    }
    const auto* payload = dynamic_cast<const LabelMap3DPayload*>(
        data->payload.get());
    if (!payload || !payload->GetValid()) return {};
    const auto valueBytes = GetImageValueBytes(payload->GetValueType());
    if (valueBytes == 0 || payload->GetValueCount() > std::numeric_limits<std::size_t>::max() / valueBytes) return {};
    const auto byteCount = payload->GetValueCount() * valueBytes;
    const auto labels = BuildImageShell(
        payload->GetGeometry(),
        GetVtkValueType(payload->GetValueType()),
        1,
        static_cast<const std::uint8_t*>(payload->GetValueData()),
        byteCount);
    if (!labels) return {};
    VtkDataResourceLease::AttachImage(labels, lease);
    auto view = std::make_shared<const VtkLabelMapView>(VtkLabelMapView{
        std::move(data), labels });
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        auto& cached = m_impl->labels[view->data->self];
        if (auto existing = cached.lock()) {
            if (auto canonical = GetCanonicalView(std::move(existing), view->data)) return canonical;
        }
        cached = view;
    }
    return view;
}

VtkSurfaceMeshSnapshot VtkDataBridge::GetSurfaceMesh(DataSnapshot data) const
{
    if (!data || data->type != DataTypes::surfaceMesh) return {};
    const auto lease = StartDataUse(data);
    if (GetDataEntityIdValid(data->lifetimeScope) && !lease) return {};
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->meshes.find(data->self);
        if (found != m_impl->meshes.end()) {
            if (auto cached = found->second.lock()) {
                if (auto canonical = GetCanonicalView(std::move(cached), data)) return canonical;
            }
        }
    }
    const auto* payload = dynamic_cast<const SurfaceMeshPayload*>(
        data->payload.get());
    if (!payload || !payload->GetValid()) return {};

    const auto& vertices = payload->GetPointValues();
    if (vertices.size() / 3U > static_cast<std::size_t>(
            std::numeric_limits<vtkIdType>::max())) return {};
    for (const auto& attribute : payload->GetPointFields()) {
        if (attribute.componentCount > static_cast<std::size_t>(
                std::numeric_limits<int>::max())) return {};
    }
    auto mesh=MeshVtkStorage::Build(*payload);
    if(!mesh)return {};
    VtkDataResourceLease::AttachMesh(mesh, lease);
    auto view = std::make_shared<const VtkSurfaceMeshView>(
        VtkSurfaceMeshView{ std::move(data), mesh });
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        auto& cached = m_impl->meshes[view->data->self];
        if (auto existing = cached.lock()) {
            if (auto canonical = GetCanonicalView(std::move(existing), view->data)) return canonical;
        }
        cached = view;
    }
    return view;
}

std::shared_ptr<const ImageGrid3DPayload>
DataInternal::ImageGridPayloadFactory::CreateMaskSnapshot(
    const ImageGrid3DPayload& source, std::vector<std::uint8_t>&& validityMask)
{
    auto mask = std::make_shared<const std::vector<std::uint8_t>>(std::move(validityMask));
    return std::shared_ptr<const ImageGrid3DPayload>(new ImageGrid3DPayload(
        source.m_geometry, source.m_valueType, source.m_componentCount, source.m_values,
        std::move(mask), source.m_scalarRange, source.m_metadata,
        ImageGrid3DPayload::SnapshotUse{}));
}

std::shared_ptr<const ImageGrid3DPayload>
DataInternal::ImageGridPayloadFactory::CreateFloatSnapshot(
    const ImageGrid3DPayload& source, std::unique_ptr<std::vector<float>> values,
    std::array<double, 2> scalarRange, ImageMetadata metadata)
{
    if (!values || values->size() > std::numeric_limits<std::size_t>::max() / sizeof(float)) return {};
    auto owner = std::shared_ptr<std::vector<float>>(std::move(values));
    auto storage = ImageScalarBytes(new ImageScalarStorage(
        owner, owner->data(), owner->size() * sizeof(float)));
    auto result = std::shared_ptr<const ImageGrid3DPayload>(new ImageGrid3DPayload(
        source.m_geometry, ImageValueType::Float32, 1, std::move(storage),
        source.m_validityMask, scalarRange, std::move(metadata),
        ImageGrid3DPayload::SnapshotUse{}));
    return result->GetValid() ? result : nullptr;
}

std::shared_ptr<const ImageGrid3DPayload>
DataInternal::ImageGridPayloadFactory::CreateGeometrySnapshot(
    const ImageGrid3DPayload& source, GridGeometry3D geometry)
{
    try {
        return std::shared_ptr<const ImageGrid3DPayload>(new ImageGrid3DPayload(
            std::move(geometry), source.m_valueType, source.m_componentCount,
            source.m_values, source.m_validityMask, source.m_scalarRange,
            source.m_metadata, ImageGrid3DPayload::SnapshotUse{}));
    }
    catch (...) {
        return {};
    }
}

std::shared_ptr<const ImageGrid3DPayload>
DataInternal::ImageGridPayloadFactory::CreateMaskSnapshot(
    const ImageGrid3DPayload& source, DataBytes validityMask)
{
    try {
        return std::shared_ptr<const ImageGrid3DPayload>(new ImageGrid3DPayload(
            source.m_geometry, source.m_valueType, source.m_componentCount,
            source.m_values, GetDataBytesSnapshot(validityMask), source.m_scalarRange,
            source.m_metadata, ImageGrid3DPayload::SnapshotUse{}));
    }
    catch (...) {
        return {};
    }
}

FeatureInternal::RoiOperationPort* FeatureInternal::GetRoiOperationPort(
    TrustedDataPort& port)
{
    return dynamic_cast<FeatureInternal::RoiOperationPort*>(&port);
}
