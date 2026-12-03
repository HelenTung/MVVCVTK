// 测试用途：验证 VTK 对象与数据图之间的冻结快照、桥接和类型转换。
#include "Data/DataGraphStore.h"
#include "Data/DataManager.h"
#include "Data/DataPayloads.h"
#include "Data/Internal/PayloadFactories.h"
#include "Data/VtkDataBridge.h"
#include "BackedVtkArray.h"
#include "MappedArrayStorage.h"

#include <vtkCellArray.h>
#include <vtkCellData.h>
#include <vtkDoubleArray.h>
#include <vtkFloatArray.h>
#include <vtkUnsignedLongLongArray.h>
#include <vtkPointData.h>
#include <limits>
#include <cmath>
#include <vtkImageData.h>
#include <vtkInformation.h>
#include <vtkInformationVector.h>
#include <vtkPointData.h>
#include <vtkDataArray.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkUnsignedIntArray.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>

namespace {

bool Check(const bool condition, const char* message)
{
    if (condition) return true;
    std::cerr << "[VtkDataBridge] " << message << '\n';
    return false;
}

DataSnapshot SetPayload(
    DataGraphStore& store,
    std::shared_ptr<const IDataPayload> payload)
{
    const auto entity = store.CreateDataEntityId();
    DataTransaction transaction;
    transaction.outputs.push_back(DataRevisionDraft{
        entity,
        0,
        payload ? payload->GetDataType() : DataTypeId{},
        {},
        std::move(payload),
        std::nullopt });
    const auto result = store.SetDataCommit(std::move(transaction));
    return result.published.empty() ? DataSnapshot{} : result.published.front();
}

bool GetImageRoundTripValid()
{
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(2, 2, 1);
    image->SetSpacing(0.5, 0.75, 2.0);
    image->SetOrigin(3.0, 4.0, 5.0);
    image->AllocateScalars(VTK_FLOAT, 1);
    auto* values = static_cast<float*>(image->GetScalarPointer());
    values[0] = 1.0f;
    values[1] = 2.0f;
    values[2] = 3.0f;
    values[3] = 4.0f;

    auto mask = vtkSmartPointer<vtkImageData>::New();
    mask->CopyStructure(image);
    mask->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    auto* maskValues = static_cast<unsigned char*>(mask->GetScalarPointer());
    maskValues[0] = 1;
    maskValues[1] = 0;
    maskValues[2] = 1;
    maskValues[3] = 1;

    VtkDataBridge bridge;
    auto invalidMask = vtkSmartPointer<vtkImageData>::New();
    invalidMask->SetDimensions(1, 1, 1);
    invalidMask->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    const auto rejectedMask = bridge.CreateImagePayload(image, invalidMask);
    const auto payload = bridge.CreateImagePayload(image, mask);
    values[0] = 99.0f;
    maskValues[0] = 0;
    DataGraphStore store;
    const auto snapshot = SetPayload(store, payload);
    const auto first = bridge.GetImageGrid(snapshot);
    const auto second = bridge.GetImageGrid(snapshot);
    const auto* resultValues = first
        ? static_cast<const float*>(first->image->GetScalarPointer()) : nullptr;
    const auto* resultMask = first && first->validityMask
        ? static_cast<const unsigned char*>(
            first->validityMask->GetScalarPointer()) : nullptr;
    return Check(
        !rejectedMask && payload && snapshot
            && first && second && first == second
            && resultValues && reinterpret_cast<const void*>(resultValues) == payload->GetValues()->data()
            && resultValues[0] == 1.0f
            && resultValues[3] == 4.0f
            && resultMask && resultMask[0] == 1
            && first->image->GetSpacing()[1] == 0.75,
        "image/mask isolation, geometry, or cache failed");
}

bool GetRangeCachePresent(vtkDataArray* scalars)
{
    auto* ranges = scalars->GetInformation()->Get(vtkAbstractArray::PER_COMPONENT());
    return ranges && ranges->GetNumberOfInformationObjects() > 0
        && ranges->GetInformationObject(0)->Has(vtkDataArray::COMPONENT_RANGE());
}

bool GetScalarRangeReuseValid()
{
    VtkDataBridge bridge;
    DataGraphStore store;
    for (const auto type : {VTK_FLOAT, VTK_DOUBLE, VTK_INT}) {
        auto image = vtkSmartPointer<vtkImageData>::New();
        image->SetDimensions(4, 1, 1);
        image->AllocateScalars(type, 1);
        auto* source = image->GetPointData()->GetScalars();
        for (int i = 0; i < 4; ++i) source->SetComponent(i, 0, i);
        double obsolete[2];
        source->GetRange(obsolete);
        // 外部写者未发 Modified 也不能把旧范围带入新的正式快照。
        source->SetComponent(0, 0, -3);
        source->SetComponent(3, 0, 9);
        const auto payload = bridge.CreateImagePayload(image);
        const auto data = SetPayload(store, payload);
        const auto first = bridge.GetImageGrid(data);
        VtkDataBridge otherBridge;
        const auto other = otherBridge.GetImageGrid(data);
        if (!Check(first && other && payload->GetScalarRange() == std::array<double, 2>{-3, 9},
            "import trusted stale external scalar range")) return false;
        auto* a = first->image->GetPointData()->GetScalars();
        auto* b = other->image->GetPointData()->GetScalars();
        if (!Check(a != b && a->GetVoidPointer(0) == b->GetVoidPointer(0)
            && GetRangeCachePresent(a) && GetRangeCachePresent(b),
            "new independent scalar shells did not inherit verified range before first query")) return false;
        const auto time = a->GetMTime();
        double range[2];
        first->image->GetScalarRange(range);
        if (!Check(range[0] == -3 && range[1] == 9 && a->GetMTime() == time,
            "range reuse changed scalar values or MTime")) return false;
        a->Modified();
        if (!Check(!GetRangeCachePresent(a) && GetRangeCachePresent(b),
            "Modified failed to invalidate only its own shell range")) return false;
        a->GetRange(range);
        if (!Check(range[0] == -3 && range[1] == 9, "range after invalidation changed")) return false;

        const auto geometryCopy = DataInternal::ImageGridPayloadFactory::CreateGeometrySnapshot(
            *payload, payload->GetGeometry());
        const auto maskCopy = DataInternal::ImageGridPayloadFactory::CreateMaskSnapshot(
            *geometryCopy, std::vector<std::uint8_t>(4, 255));
        const auto copied = bridge.GetImageGrid(SetPayload(store, maskCopy));
        if (!Check(copied && GetRangeCachePresent(copied->image->GetPointData()->GetScalars()),
            "geometry or mask snapshot lost verified scalar range")) return false;

        if (type == VTK_FLOAT) {
            const auto checkUntrusted = [&](std::shared_ptr<const ImageGrid3DPayload> candidate) {
                const auto view = bridge.GetImageGrid(SetPayload(store, candidate));
                if (!view) return false;
                auto* scalars = view->image->GetPointData()->GetScalars();
                if (GetRangeCachePresent(scalars)) return false;
                scalars->GetRange(range);
                return range[0] != 100 && range[1] != 200;
            };
            auto bytes = std::make_shared<std::vector<std::uint8_t>>(payload->GetValues()->begin(), payload->GetValues()->end());
            if (!Check(checkUntrusted(std::make_shared<const ImageGrid3DPayload>(payload->GetGeometry(),
                ImageValueType::Float32, 1, bytes, DataBytes{}, std::array<double,2>{100,200})),
                "caller-declared range was installed as verified cache")) return false;
            if (!Check(checkUntrusted(ImageGrid3DPayload::CreateFromFrozen(payload->GetGeometry(),
                ImageValueType::Int32, 1, payload->GetValues(), DataBytes{}, std::array<double,2>{100,200})),
                "range survived scalar type reinterpretation")) return false;
            auto geometry = payload->GetGeometry();
            geometry.dimensions[0] = 2; geometry.extent[1] = 1;
            if (!Check(checkUntrusted(ImageGrid3DPayload::CreateFromFrozen(geometry,
                ImageValueType::Float32, 2, payload->GetValues(), DataBytes{}, std::array<double,2>{100,200})),
                "range survived component layout reinterpretation")) return false;
        }
    }

    // RAW 内部独占移交路径在发布前已计算范围，重新建壳不能再次遍历标量。
    RawVolumeDataManager loader;
    ImageMetadata metadata;
    metadata.identity.datasetId = "range-cache-test";
    metadata.source.kind = ImageSourceKind::Memory;
    metadata.source.uri = "memory://range-cache-test";
    const auto layout = VolumeLayout::Create({2,2,2}, {1,1,1}, {}, {1,0,0,0,1,0,0,0,1}, metadata);
    const auto buffer = layout ? VolumeBuffer::Create({-3,1,2,3,4,5,6,9}, *layout) : std::optional<VolumeBuffer>{};
    if (!Check(buffer && loader.SetFromBuffer(*buffer), "owned scalar load failed")) return false;
    const auto stage = loader.GetLoadStage();
    const auto owned = stage ? bridge.GetImageGrid(SetPayload(store, stage->output.payload)) : VtkImageGridSnapshot{};
    if (!Check(owned && GetRangeCachePresent(owned->image->GetPointData()->GetScalars()),
        "owned load lost its computed range at the scalar handoff")) return false;
    double range[2]; owned->image->GetScalarRange(range);
    return Check(range[0] == -3 && range[1] == 9, "owned range values changed");
}

bool GetScalarRangeNonfiniteValid()
{
    VtkDataBridge bridge;
    DataGraphStore store;
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(3,1,1); image->AllocateScalars(VTK_DOUBLE, 2);
    auto* input = image->GetPointData()->GetScalars();
    const double values[] = {1, -std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::quiet_NaN(), 7, 3, std::numeric_limits<double>::infinity()};
    std::memcpy(input->GetVoidPointer(0), values, sizeof(values));
    const auto payload = bridge.CreateImagePayload(image);
    const auto view = bridge.GetImageGrid(SetPayload(store, payload));
    if (!Check(view && GetRangeCachePresent(view->image->GetPointData()->GetScalars()),
        "NaN or multi-component import lost valid first-component range")) return false;
    auto* output = view->image->GetPointData()->GetScalars();
    if (!Check(!output->GetInformation()->Has(vtkAbstractArray::PER_FINITE_COMPONENT()),
        "ordinary range was incorrectly reused as finite-only range")) return false;
    for (int component = 0; component < 2; ++component) {
        double expected[2], actual[2];
        input->GetRange(expected, component); output->GetRange(actual, component);
        if (!Check(expected[0] == actual[0] && expected[1] == actual[1],
            "ordinary multi-component range differs from VTK")) return false;
        input->GetFiniteRange(expected, component); output->GetFiniteRange(actual, component);
        if (!Check(expected[0] == actual[0] && expected[1] == actual[1],
            "finite-only range differs from VTK")) return false;
    }
    image->SetDimensions(1,1,1); image->AllocateScalars(VTK_DOUBLE, 1);
    *static_cast<double*>(image->GetScalarPointer()) = std::numeric_limits<double>::infinity();
    if (!Check(!bridge.CreateImagePayload(image), "nonfinite formal range was accepted")) return false;
    *static_cast<double*>(image->GetScalarPointer()) = std::numeric_limits<double>::quiet_NaN();
    return Check(!bridge.CreateImagePayload(image), "all-NaN formal range was accepted");
}

bool GetLabelRoundTripValid()
{
    auto labels = vtkSmartPointer<vtkImageData>::New();
    labels->SetDimensions(2, 1, 1);
    labels->AllocateScalars(VTK_INT, 1);
    auto* values = static_cast<int*>(labels->GetScalarPointer());
    values[0] = -7;
    values[1] = 42;
    VtkDataBridge bridge;
    const auto payload = bridge.CreateLabelPayload(labels);
    // 导入必须隔离外部 VTK；内部移交不能把仍可写的原数组借给正式载荷。
    values[0]=99;values[1]=100;
    const auto definedPayload = payload
        ? std::make_shared<const LabelMap3DPayload>(
            payload->GetGeometry(),
            payload->GetValues(),
            std::vector<LabelDefinition>{
                LabelDefinition{
                    42, "part", { 0.1, 0.2, 0.3, 0.4 } } })
        : std::shared_ptr<const LabelMap3DPayload>{};
    DataGraphStore store;
    const auto snapshot = SetPayload(store, definedPayload);
    const auto view = bridge.GetLabelMap(snapshot);
    const auto* stored = snapshot
        ? dynamic_cast<const LabelMap3DPayload*>(snapshot->payload.get())
        : nullptr;
    const auto* output = view
        ? static_cast<const std::int32_t*>(view->labels->GetScalarPointer())
        : nullptr;
    return Check(
        payload && definedPayload && stored
            && stored->GetGeometry().dimensions
                == std::array<int, 3>{ 2, 1, 1 }
            && stored->GetDefinitions().size() == 1
            && stored->GetDefinitions().front().value == 42
            && stored->GetDefinitions().front().name == "part"
            && payload->GetValueType() == ImageValueType::Int32
            && static_cast<const std::int32_t*>(payload->GetValueData())[1] == 42
            && view && output && output[0] == -7 && output[1] == 42,
        "label geometry, definitions, or round trip failed");
}

bool GetMeshRoundTripValid()
{
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->InsertNextPoint(0.0, 0.0, 0.0);
    points->InsertNextPoint(1.0, 0.0, 0.0);
    points->InsertNextPoint(0.0, 1.0, 0.0);
    auto polys = vtkSmartPointer<vtkCellArray>::New();
    const vtkIdType ids[3] = { 0, 1, 2 };
    polys->InsertNextCell(3, ids);
    auto mesh = vtkSmartPointer<vtkPolyData>::New();
    mesh->SetPoints(points);
    mesh->SetPolys(polys);
    auto normals=vtkSmartPointer<vtkDoubleArray>::New();normals->SetName("Normals");
    normals->SetNumberOfComponents(3);normals->SetNumberOfTuples(3);
    normals->FillComponent(0,0);normals->FillComponent(1,0);normals->FillComponent(2,1);
    mesh->GetPointData()->SetNormals(normals);
    auto temperatures=vtkSmartPointer<vtkFloatArray>::New();temperatures->SetName("Temperature");
    temperatures->InsertNextValue(0.5f);temperatures->InsertNextValue(1.5f);temperatures->InsertNextValue(2.5f);
    mesh->GetPointData()->SetScalars(temperatures);
    auto materials=vtkSmartPointer<vtkUnsignedIntArray>::New();materials->SetName("Material");materials->InsertNextValue(17);
    mesh->GetCellData()->SetScalars(materials);

    VtkDataBridge bridge;
    const auto payload = bridge.CreateMeshPayload(mesh);
    points->SetPoint(0, 9.0, 9.0, 9.0);
    normals->SetComponent(0,2,-1);temperatures->SetValue(2,100);materials->SetValue(0,99);
    DataGraphStore store;
    const auto snapshot = SetPayload(store, payload);
    const auto view = bridge.GetSurfaceMesh(snapshot);
    auto emptyMesh = vtkSmartPointer<vtkPolyData>::New();
    const auto emptyPayload = bridge.CreateMeshPayload(emptyMesh);
    const auto emptySnapshot = SetPayload(store, emptyPayload);
    const auto emptyView = bridge.GetSurfaceMesh(emptySnapshot);
    double first[3] = {};
    if (view && view->mesh && view->mesh->GetPoints()) {
        view->mesh->GetPoint(0, first);
    }
    auto wide=vtkSmartPointer<vtkUnsignedLongLongArray>::New();wide->SetName("WideId");wide->SetNumberOfTuples(3);
    for(vtkIdType i=0;i<3;++i)wide->SetValue(i,9007199254740993ULL);
    mesh->GetPointData()->AddArray(wide);
    const bool rejectsLoss=!bridge.CreateMeshPayload(mesh);mesh->GetPointData()->RemoveArray("WideId");
    auto duplicate=payload?payload->GetPointFields():std::vector<MeshField>{};
    if(!duplicate.empty())duplicate.push_back(duplicate.front());
    const SurfaceMeshPayload invalidAttributes(payload->GetPointValues(),payload->GetTriangleIndices(),std::move(duplicate),payload->GetCoordinateFrame());
    return Check(rejectsLoss&&!invalidAttributes.GetValid(),"mesh integer precision loss or ambiguous attributes were accepted")
        &&Check(payload&&payload->GetPointFields().size()==2&&payload->GetCellFields().size()==1
            &&view&&view->mesh->GetPointData()->GetNormals()&&view->mesh->GetPointData()->GetScalars()
            &&view->mesh->GetCellData()->GetScalars()
            &&view->mesh->GetPointData()->GetNormals()->GetComponent(0,2)==1
            &&view->mesh->GetPointData()->GetScalars()->GetComponent(2,0)==2.5
            &&view->mesh->GetCellData()->GetScalars()->GetComponent(0,0)==17,
            "mesh point/cell values or active normal/scalar roles were not isolated and restored")
        && Check(
        payload && view && view->mesh->GetNumberOfPolys() == 1
            && first[0] == 0.0 && first[1] == 0.0 && first[2] == 0.0,
        "surface mesh isolation or round trip failed")
        && Check(
            emptyPayload && emptySnapshot && emptyView
                && emptyView->mesh
                && emptyView->mesh->GetNumberOfPoints() == 0
                && emptyView->mesh->GetNumberOfCells() == 0,
            "empty formal surface mesh did not round trip");
}

bool GetCacheIdentityValid()
{
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(1, 1, 1);
    image->AllocateScalars(VTK_FLOAT, 1);
    *static_cast<float*>(image->GetScalarPointer()) = 1.0f;

    VtkDataBridge bridge;
    DataGraphStore store;
    const auto entity = store.CreateDataEntityId();
    DataTransaction firstCommit;
    firstCommit.outputs.push_back(DataRevisionDraft{
        entity, 0, DataTypes::imageGrid3D, {},
        bridge.CreateImagePayload(image), std::nullopt });
    const auto firstResult = store.SetDataCommit(std::move(firstCommit));
    const auto firstSnapshot = firstResult.published.empty()
        ? DataSnapshot{} : firstResult.published.front();
    const auto first = bridge.GetImageGrid(firstSnapshot);
    const auto firstAgain = bridge.GetImageGrid(firstSnapshot);

    *static_cast<float*>(image->GetScalarPointer()) = 2.0f;
    DataTransaction secondCommit;
    secondCommit.outputs.push_back(DataRevisionDraft{
        entity, 1, DataTypes::imageGrid3D, {},
        bridge.CreateImagePayload(image), std::nullopt });
    const auto secondResult = store.SetDataCommit(std::move(secondCommit));
    const auto secondSnapshot = secondResult.published.empty()
        ? DataSnapshot{} : secondResult.published.front();
    const auto second = bridge.GetImageGrid(secondSnapshot);
    const auto* firstValue = first
        ? static_cast<const float*>(first->image->GetScalarPointer())
        : nullptr;
    const auto* secondValue = second
        ? static_cast<const float*>(second->image->GetScalarPointer())
        : nullptr;
    return Check(
        first && firstAgain && second
            && first == firstAgain
            && first != second
            && firstSnapshot->self.generation == 1
            && secondSnapshot->self.generation == 2
            && firstValue && *firstValue == 1.0f
            && secondValue && *secondValue == 2.0f,
        "VTK view cache did not use the complete revision identity");
}

bool GetRecordTableValidationValid()
{
    RecordTablePayload invalid(
        DataTypes::recordTable,
        "test",
        { RecordColumn{ "id", std::vector<std::uint64_t>{ 1, 2 } },
          RecordColumn{ "value", std::vector<double>{ 3.0 } } });
    RecordTablePayload valid(
        DataTypes::recordTable,
        "test",
        { RecordColumn{ "id", std::vector<std::uint64_t>{ 1, 2 } },
          RecordColumn{ "value", std::vector<double>{ 3.0, 4.0 } } });
    return Check(
        !invalid.GetValid() && valid.GetValid() && valid.GetRowCount() == 2,
        "record table did not enforce equal strongly typed columns");
}

bool GetArrayLeaseValid()
{
    DataGraphStore store;
    VtkDataBridge bridge;
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(2, 1, 1);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    auto* values = static_cast<unsigned char*>(image->GetScalarPointer());
    values[0] = 1; values[1] = 2;
    const auto scope = store.CreateDataEntityId();
    const auto id = store.CreateDataEntityId();
    const DataRevisionRef ref{id, 1};
    DataTransaction create;
    create.outputs.push_back({id, 0, DataTypes::imageGrid3D, {}, bridge.CreateImagePayload(image), {}, scope});
    auto commit = store.SetDataCommit(std::move(create));
    auto snapshot = commit.published.at(0);
    auto view = bridge.GetImageGrid(snapshot);
    if (!Check(view != nullptr, "scoped VTK image")) return false;
    vtkSmartPointer<vtkDataArray> heldArray = view->image->GetPointData()->GetScalars();
    view.reset();
    commit = {};
    DataTransaction retire;
    retire.retireScopes.push_back({scope, DataLifetimeStatus::Published, {ref}});
    const auto blocked = store.SetDataCommit(retire);
    if (!Check(blocked.failureReason == DataCommitFailure::ResultInUse,
        "array-only VTK owner escaped retirement check")) return false;
    retire.retireScopes.front().isResourceTransition = true;
    if (!Check(store.SetDataCommit(std::move(retire)).status == DataCommitStatus::Succeeded,
        "prepared resource transition could not retire the result")) return false;
    if (!Check(!bridge.GetImageGrid(snapshot), "old DataSnapshot recreated retired VTK resources")) return false;
    snapshot.reset();
    if (!Check(store.ReleaseData(scope).outcome == DataReleaseOutcome::StillInUse,
        "resource transition ignored its live VTK array")) return false;
    heldArray = nullptr;
    return Check(store.ReleaseData(scope).outcome == DataReleaseOutcome::Released,
        "scoped VTK payload did not release");
}

bool GetBorrowedRenderResourceReleased()
{
    DataGraphStore store;
    GridGeometry3D geometry; geometry.dimensions={2,1,1}; geometry.extent={0,1,0,0,0,0};
    auto payload=std::make_shared<const LabelMap3DPayload>(geometry,
        LabelMapValues{std::make_shared<const std::vector<std::uint32_t>>(std::vector<std::uint32_t>{7,42})});
    auto backing=payload->GetLabels();
    if(!payload->GetValid()||!backing)return false;
    std::weak_ptr<const std::vector<std::uint32_t>> probe=backing;
    auto image=vtkSmartPointer<vtkImageData>::New();image->SetDimensions(2,1,1);
    auto array=vtkSmartPointer<vtkUnsignedIntArray>::New();
    array->SetArray(const_cast<std::uint32_t*>(backing->data()),2,1);
    image->GetPointData()->SetScalars(array);
    auto resource=DataInternal::VtkPreparedDataView::BuildResourceUse(image,nullptr,backing);
    const auto scope=store.CreateDataEntityId(),id=store.CreateDataEntityId();const DataRevisionRef ref{id,1};
    DataTransaction transaction;
    transaction.outputs.push_back({id,0,DataTypes::labelMap3D,{},payload,{},scope});
    std::map<DataEntityId,DataInternal::TransactionResources> preparedResources;
    preparedResources[id].preparedResources.push_back(resource);
    auto committed=store.SetDataCommit(std::move(transaction),nullptr,nullptr,&preparedResources);
    preparedResources.clear();
    if(committed.status!=DataCommitStatus::Succeeded)return false;
    DataTransaction retirement;retirement.retireScopes.push_back({scope,DataLifetimeStatus::Published,{ref},true});
    if(store.SetDataCommit(std::move(retirement)).status!=DataCommitStatus::Succeeded)return false;
    committed={};payload.reset();backing.reset();image=nullptr;resource={};
    if(!Check(store.ReleaseData(scope).outcome==DataReleaseOutcome::StillInUse
        &&!probe.expired()&&array->GetValue(1)==42,"borrowed bare array lost its backing allocation or release probe"))return false;
    array=nullptr;
    return Check(probe.expired()&&store.ReleaseData(scope).outcome==DataReleaseOutcome::Released,
        "borrowed array backing remained pinned after its last VTK owner ended");
}

bool GetPreparedResultReleased()
{
    DataGraphStore store;
    VtkDataBridge bridge;
    auto image=vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(2,1,1);image->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    auto* values=static_cast<unsigned char*>(image->GetScalarPointer());values[0]=3;values[1]=8;
    const auto source=SetPayload(store,bridge.CreateImagePayload(image));
    const auto root=bridge.GetImageGrid(source);
    const auto rootPayload=std::dynamic_pointer_cast<const ImageGrid3DPayload>(source->payload);
    auto output=DataInternal::ImageGridPayloadFactory::CreateMaskSnapshot(*rootPayload,
        std::vector<std::uint8_t>{255,0});
    auto prepared=DataInternal::VtkPreparedDataView::BuildDataView(output,root);
    if (!Check(prepared && prepared->image
        && prepared->image->image->GetScalarPointer()==root->image->GetScalarPointer()
        && prepared->image->validityMask->GetScalarPointer()!=output->GetValidityMask()->data(),
        "prepared result copied Root scalars or exposed mutable formal mask bytes")) return false;
    const auto scope=store.CreateDataEntityId(),id=store.CreateDataEntityId();
    const DataRevisionRef ref{id,1};
    prepared=bridge.SetPreparedDataView(ref,std::move(prepared));
    if(!prepared)return false;
    DataTransaction transaction;
    transaction.outputs.push_back({id,0,DataTypes::imageGrid3D,{{"root",source->self}},output,{},scope});
    std::map<DataEntityId,DataInternal::TransactionResources> preparedResources;
    preparedResources[id].preparedResources.push_back(prepared->resourceUse);
    auto committed=store.SetDataCommit(std::move(transaction),nullptr,nullptr,&preparedResources);
    preparedResources.clear();
    if(!Check(committed.status==DataCommitStatus::Succeeded,"prepared result publication"))return false;
    auto view=bridge.GetImageGrid(committed.published.at(0));
    if(!Check(view&&view->data.get()==committed.published.at(0).get()
        &&view->image==prepared->image->image&&view->validityMask==prepared->image->validityMask,
        "prepared cache rebuilt the image or leaked provisional identity"))return false;
    vtkSmartPointer<vtkDataArray> heldMask=view->validityMask->GetPointData()->GetScalars();
    DataTransaction retire;
    retire.retireScopes.push_back({scope,DataLifetimeStatus::Published,{ref}});
    if(!Check(store.SetDataCommit(retire).failureReason==DataCommitFailure::ResultInUse,
        "prepared array lease was not registered at publication"))return false;
    retire.retireScopes.front().isResourceTransition=true;
    if(!Check(store.SetDataCommit(std::move(retire)).status==DataCommitStatus::Succeeded,"prepared retirement"))return false;
    if(!Check(!bridge.GetImageGrid(committed.published.at(0)),"retired prepared cache remained readable"))return false;
    view.reset();prepared.reset();output.reset();committed={};
    if(!Check(store.ReleaseData(scope).outcome==DataReleaseOutcome::StillInUse,"bare prepared mask did not retain scope"))return false;
    heldMask=nullptr;
    return Check(store.ReleaseData(scope).outcome==DataReleaseOutcome::Released
        &&static_cast<unsigned char*>(root->image->GetScalarPointer())[1]==8,
        "Root scalar incorrectly retained the prepared result scope");
}

bool GetMeasurementRoundTripValid()
{
    VtkDataBridge bridge;
    DataGraphStore store;
    const auto payload = std::make_shared<const SurfaceMeshPayload>(
        std::vector<double>{1e8, 0, 0, 1e8 + 0.001, 0, 0, 1e8, 0.002, 0},
        std::vector<std::uint64_t>{0, 1, 2},
        std::vector<MeshAttribute>{
            {"measurement.valid", 1, {1, 0, 1}},
            {"measurement.normal", 3, {0,0,1, 0,0,1, 0,0,1}},
            {"measurement.fit-residual", 1, {0.01, 0, 0.02}}});
    const auto data = SetPayload(store, payload);
    const auto view = bridge.GetSurfaceMesh(data);
    const auto roundTrip = view ? bridge.CreateMeshPayload(view->mesh) : nullptr;
    bool valid = Check(view && view->mesh->GetPoints()->GetDataType() == VTK_DOUBLE
        && roundTrip && roundTrip->GetPointValues() == payload->GetPointValues()
        && roundTrip->GetPointFields().size() == 3,
        "measurement coordinates and named arrays survive VTK round trip");
    if (roundTrip) {
        const auto& attributes = roundTrip->GetPointFields();
        for (std::size_t i = 0; i < attributes.size(); ++i) {
            valid = Check(attributes[i].name == payload->GetPointFields()[i].name
                && attributes[i].componentCount == payload->GetPointFields()[i].componentCount
                && attributes[i].values == payload->GetPointFields()[i].values,
                "measurement values and component shape remain exact") && valid;
        }
    }
    if (view) {
        auto modified=vtkSmartPointer<vtkPolyData>::New();modified->DeepCopy(view->mesh);
        auto array=vtkSmartPointer<vtkDoubleArray>::New();array->SetName("measurement.fit-residual");
        array->SetNumberOfTuples(3);array->FillValue(0);
        array->SetComponent(0, 0, std::numeric_limits<double>::quiet_NaN());
        modified->GetPointData()->RemoveArray("measurement.fit-residual");modified->GetPointData()->AddArray(array);
        valid = Check(!bridge.CreateMeshPayload(modified),
            "nonfinite measurement attributes fail instead of being silently discarded") && valid;
        array->SetNumberOfTuples(1);
        valid = Check(!bridge.CreateMeshPayload(modified),
            "malformed point attributes fail") && valid;
    }
    return valid;
}

bool GetBackedArrayShallowCopyValid()
{
    std::weak_ptr<DataArrayStorage> owner;
    auto alias=vtkSmartPointer<vtkIntArray>::New();
    {
        ResultArrayStorage scope(0);
        DataArray<std::int32_t> values(scope.GetStorage());
        values.assign({33554433,17,INT32_MAX});
        owner=values.get_allocator().storage;
        auto original=vtkSmartPointer<BackedVtkArray<std::int32_t,vtkIntArray>>::New();
        original->SetValues(std::move(values));alias->ShallowCopy(original);
        scope.Finish();
    }
    bool valid=Check(!owner.expired()&&alias->GetValue(0)==33554433&&alias->GetValue(2)==INT32_MAX,
        "array-level VTK shallow copy lost its backing owner when original shell was released");
    alias->InsertNextValue(29);
    valid=Check(alias->GetValue(3)==29,"mutable VTK resize did not detach safely from an external backing buffer")&&valid;
    alias=nullptr;
    return Check(owner.expired(),"shared VTK buffer leaked its backing owner")&&valid;
}
bool GetBackedCellsValid()
{
    std::weak_ptr<DataArrayStorage> owner;
    auto cells=vtkSmartPointer<vtkCellArray>::New();
    {
        ResultArrayStorage scope(0);
        DataArray<std::uint64_t> faces(scope.GetStorage()),offsets(scope.GetStorage());
        faces.assign({0,1,2});offsets.assign({0,3});owner=faces.get_allocator().storage;
        auto vertices=vtkSmartPointer<BackedVtkArray<std::uint64_t,vtkTypeInt64Array>>::New();
        auto ends=vtkSmartPointer<BackedVtkArray<std::uint64_t,vtkTypeInt64Array>>::New();
        vertices->SetValues(std::move(faces));ends->SetValues(std::move(offsets));
        cells->SetData(ends,vertices);scope.Finish();
        if(!Check(cells->GetConnectivityArray()==vertices.GetPointer()
            &&vertices->GetValues()&&vertices->GetValues()->data()==reinterpret_cast<const void*>(cells->GetConnectivityArray()->GetVoidPointer(0)),
            "cell-array input replaced its backed array shell or lost direct formal-array adoption"))return false;
    }
    vtkIdType count=0;const vtkIdType* ids=nullptr;cells->GetCellAtId(0,count,ids);
    if(!Check(!owner.expired()&&count==3&&ids[0]==0&&ids[1]==1&&ids[2]==2,
        "cell array lost its immutable storage owner"))return false;
    cells=nullptr;return Check(owner.expired(),"cell array kept a released backing file alive");
}
} // namespace

int main()
{
    return GetBackedCellsValid() && GetBackedArrayShallowCopyValid() && GetBorrowedRenderResourceReleased() && GetPreparedResultReleased() && GetArrayLeaseValid()
        && GetImageRoundTripValid()
        && GetScalarRangeReuseValid()
        && GetScalarRangeNonfiniteValid()
        && GetLabelRoundTripValid()
        && GetMeshRoundTripValid()
        && GetCacheIdentityValid()
        && GetRecordTableValidationValid()
        && GetMeasurementRoundTripValid()
        ? 0 : 1;
}
