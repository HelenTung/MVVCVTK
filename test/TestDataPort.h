// 测试用途：为功能测试提供基于真实数据图与 VTK 桥接的数据端口，验证冻结数据与修订事务。
#pragma once

#include "Data/DataGraphStore.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Data/Internal/RoiPreparedCandidate.h"
#include "Data/RoiService.h"
#include "Geometry/RoiEvaluator.h"
#include "Data/VtkDataBridge.h"
#include "Host/TrustedDataPort.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// 仓内 Feature 测试使用真实 DataGraphStore 与 VTK bridge；不再仿造第二套 current/pending 状态机。
inline DataRevisionRef GetTestDataRef(
    const std::uint64_t identity, const DataGeneration generation = 1)
{
    DataEntityId entity;
    for (std::size_t index = 0; index < 8; ++index) {
        entity.bytes[index] = static_cast<std::uint8_t>(identity >> (index * 8));
    }
    return { entity, generation };
}

// Opaque payload used by the test port's prepare/commit pair. The type is
// shared across every test translation unit that includes this header.
struct TestPreparedRoiOperation final : RoiPreparedPayload {
    RoiOperationResult result;
    std::string signature;
};

class TestDataPortBase
    : public TrustedDataPort
    , public FeatureInternal::DataLifetimePort
    , public FeatureInternal::PreparedDataViewPort {
public:
    RoiReadResult GetRoi(const DataGraphSnapshot& graph,
        const DataRevisionRef& roiRef, const DataRevisionRef& sourceRef) const override
    {
        return RoiEvaluator::GetRoi(graph, roiRef, sourceRef);
    }
    RoiResult SetRoi(const RoiRequest& request) override
    {
        return RoiService(m_store).SetRoi(request);
    }
    RoiReadResult GetRoiPreview(const DataGraphSnapshot& graph,const RoiDefinition& definition) const override
    { return RoiEvaluator::GetPreview(graph,definition); }
    RoiOperationResult GetRoiOperation(const DataGraphSnapshot& graph,const RoiOperationRequest& request) const override
    { return RoiService::GetOperation(graph,request); }
    RoiOperationResult SetRoiOperation(const RoiOperationRequest& request) override
    { return RoiService(m_store).SetOperation(request); }
    DataGraphSnapshot GetDataGraph() const override
    {
        return m_store.GetDataGraph();
    }

    DataSnapshot GetData(
        const DataGraphSnapshot& graph,
        const DataRevisionRef& ref) const override
    {
        return graph.view ? graph.view->GetData(ref) : DataSnapshot{};
    }

    DataQueryResult GetDataQuery(
        const DataGraphSnapshot& graph,
        const DataQuery& query) const override
    {
        return graph.view
            ? graph.view->GetDataQuery(query) : DataQueryResult{};
    }

    std::optional<DataBinding> GetDataBinding(
        const DataGraphSnapshot& graph,
        const std::string_view name) const override
    {
        return graph.view
            ? graph.view->GetDataBinding(name)
            : std::optional<DataBinding>{};
    }

    ProjectDataSnapshot GetProjectData() const override
    {
        return m_store.GetProjectData();
    }

    DataRelationStatus GetDataRelation(
        const DataGraphSnapshot& graph,
        const DataRevisionRef& data,
        const std::string_view inputRole,
        const std::string_view binding) const override
    {
        return graph.view
            ? graph.view->GetDataRelation(data, inputRole, binding)
            : DataRelationStatus::Unknown;
    }

    VtkImageGridSnapshot GetImageGrid(
        const DataGraphSnapshot& graph,
        const DataRevisionRef& ref) const override
    {
        auto view = m_bridge.GetImageGrid(GetData(graph, ref));
        if (!view) return {};
        return std::make_shared<const VtkImageGridView>(VtkImageGridView{
            graph, {}, DataSnapshot(view, view->data.get()), view->image, view->validityMask });
    }

    VtkImageGridSnapshot GetPrimaryImage() const override
    {
        const auto graph = GetDataGraph();
        const auto binding = GetDataBinding(graph, primaryVolumeBinding);
        if (!binding || !binding->target) return {};
        auto view = m_bridge.GetImageGrid(GetData(graph, *binding->target));
        if (!view) return {};
        return std::make_shared<const VtkImageGridView>(VtkImageGridView{
            graph, binding, DataSnapshot(view, view->data.get()), view->image, view->validityMask });
    }

    VtkLabelMapSnapshot GetLabelMap(
        const DataGraphSnapshot& graph,
        const DataRevisionRef& ref) const override
    {
        return m_bridge.GetLabelMap(GetData(graph, ref));
    }

    VtkSurfaceMeshSnapshot GetSurfaceMesh(
        const DataGraphSnapshot& graph,
        const DataRevisionRef& ref) const override
    {
        return m_bridge.GetSurfaceMesh(GetData(graph, ref));
    }

    DataLifetimeState GetDataLifetime(const DataEntityId& scopeId) const override
    {
        return m_store.GetDataLifetime(scopeId);
    }
    DataLifetimeState SetDataRelease(const DataEntityId& scopeId) override
    {
        return m_store.SetDataRelease(scopeId);
    }
    DataReleaseResult ReleaseData(const DataEntityId& scopeId) override
    {
        return m_store.ReleaseData(scopeId);
    }
    std::weak_ptr<DataInternal::DataLifetimeAccess> GetLifetimeAccess(
        const DataEntityId& scopeId) const override
    {
        return m_store.GetLifetimeAccess(scopeId);
    }
    DataInternal::ReleaseOutcome Release(const DataEntityId& scopeId) override
    {
        return static_cast<DataInternal::ReleaseOutcome>(
            static_cast<std::uint8_t>(m_store.ReleaseData(scopeId).outcome));
    }
    std::unique_ptr<DataChangeBatch> StartDataChanges() override
    {
        return m_store.StartDataChanges();
    }

    std::shared_ptr<const DataInternal::VtkPreparedDataView> SetPreparedDataView(
        const DataRevisionRef& ref,
        std::shared_ptr<const DataInternal::VtkPreparedDataView> prepared) override
    {
        auto view = m_bridge.SetPreparedDataView(ref, std::move(prepared));
        if (view && GetDataEntityIdValid(ref.entityId))
            m_preparedResources[ref.entityId].push_back(view->resourceUse);
        return view;
    }

    bool AttachPreparedResource(const DataEntityId& outputEntity,
        DataInternal::PreparedResource resource) override
    {
        if (!GetDataEntityIdValid(outputEntity) || !resource.lease
            || resource.owner.empty()) return false;
        m_preparedResources[outputEntity].push_back(std::move(resource));
        return true;
    }

    DataEntityId CreateDataEntityId() override
    {
        return m_store.CreateDataEntityId();
    }

    bool SetDataType(DataTypeDescriptor descriptor) override
    {
        return m_store.SetDataType(std::move(descriptor));
    }

    DataCommitResult SetDataCommit(DataTransaction transaction, DataCommitReceipt* receipt = nullptr) override
    {
        const auto receiveCommitted = receipt
            ? +[](void* context, const DataCommitResult& committed) noexcept {
                static_cast<DataCommitReceipt*>(context)->SetDataCommitted(committed);
            } : nullptr;
        std::map<DataEntityId, DataInternal::TransactionResources> prepared;
        std::vector<DataEntityId> outputs;
        outputs.reserve(transaction.outputs.size());
        for (const auto& output : transaction.outputs) {
            outputs.push_back(output.entityId);
            const auto found = m_preparedResources.find(output.entityId);
            if (found == m_preparedResources.end()) continue;
            prepared[output.entityId].preparedResources = found->second;
        }
        const auto result = m_store.SetDataCommit(
            std::move(transaction), receipt, receiveCommitted, &prepared);
        if (result.status == DataCommitStatus::Succeeded
            || result.status == DataCommitStatus::SucceededHistorical) {
            for (const auto& entity : outputs) m_preparedResources.erase(entity);
        }
        return result;
    }

    DataObserverId AttachDataChange(DataChangeCallback callback) override
    {
        return m_store.AttachDataChange(std::move(callback));
    }

    bool DetachDataChange(const DataObserverId observerId) override
    {
        return m_store.DetachDataChange(observerId);
    }

    VtkImageGridSnapshot SetPrimaryImage(
        vtkImageData* image,
        vtkImageData* validityMask = nullptr)
    {
        auto payload = m_bridge.CreateImagePayload(image, validityMask);
        if (!payload) return {};
        const auto graph = GetDataGraph();
        DataBinding binding;
        binding.name = std::string(primaryVolumeBinding);
        if (const auto current = GetDataBinding(
                graph, primaryVolumeBinding)) {
            binding = *current;
        }
        const auto entity = CreateDataEntityId();
        const DataRevisionRef ref{ entity, 1 };
        DataTransaction transaction;
        transaction.outputs.push_back(DataRevisionDraft{
            entity, 0, DataTypes::imageGrid3D, {}, std::move(payload),
            DataProvenance{ "TestDataPort", "set-primary", "1", "{}" } });
        transaction.bindings.push_back(DataBindingUpdate{
            std::string(primaryVolumeBinding),
            binding.revision,
            true,
            binding.target,
            ref });
        if (SetDataCommit(std::move(transaction)).status
            != DataCommitStatus::Succeeded) {
            return {};
        }
        return GetPrimaryImage();
    }

    std::pair<VtkLabelMapSnapshot, VtkSurfaceMeshSnapshot>
    SetLabelAndMesh(std::shared_ptr<const LabelMap3DPayload> labelPayload,
        std::shared_ptr<const SurfaceMeshPayload> meshPayload)
    {
        if (!labelPayload || !meshPayload) return {};
        const auto labelEntity = CreateDataEntityId();
        const auto meshEntity = CreateDataEntityId();
        const DataRevisionRef labelRef{ labelEntity, 1 };
        const DataRevisionRef meshRef{ meshEntity, 1 };
        DataTransaction transaction;
        transaction.outputs = {
            DataRevisionDraft{
                labelEntity, 0, DataTypes::labelMap3D, {},
                std::move(labelPayload), {} },
            DataRevisionDraft{
                meshEntity, 0, DataTypes::surfaceMesh, {},
                std::move(meshPayload), {} }
        };
        if (SetDataCommit(std::move(transaction)).status
            != DataCommitStatus::Succeeded) {
            return {};
        }
        const auto graph = GetDataGraph();
        return {
            GetLabelMap(graph, labelRef),
            GetSurfaceMesh(graph, meshRef) };
    }

protected:
    DataGraphStore m_store;
    VtkDataBridge m_bridge;
    std::map<DataEntityId, std::vector<DataInternal::PreparedResource>> m_preparedResources;
};

// Real data graph plus the source-only ROI prepare/commit capability. All
// Feature-facing tests use this port; the base-only variant below covers a Host
// that did not install the capability.
class TestDataPort
    : public TestDataPortBase
    , public FeatureInternal::RoiOperationPort {
public:
    FeatureInternal::RoiPrepareResult PrepareRoiOperation(
        const DataGraphSnapshot& graph,const RoiOperationRequest& request) const override
    {
        FeatureInternal::RoiPrepareResult prepared;
        try {
            auto result=RoiService::GetOperation(graph,request);
            prepared.error=result.error;prepared.message=result.message;
            prepared.prepared=result;
            if(result.error!=RoiError::None)return prepared;
            auto payload=std::make_shared<TestPreparedRoiOperation>();
            payload->result=std::move(result);
            payload->signature=FeatureInternal::ComputeRoiPreparedSignature(
                request,payload->result);
            prepared.candidate=RoiPreparedCandidateFactory::Create(std::move(payload));
            if(!prepared.candidate){prepared.error=RoiError::Unavailable;prepared.message="ROI candidate allocation failed.";prepared.prepared={};prepared.prepared.error=prepared.error;}
        }
        catch(const std::bad_alloc&){prepared.error=RoiError::TooLarge;prepared.message="ROI preparation allocation failed.";prepared.prepared={};prepared.prepared.error=prepared.error;}
        catch(...){prepared.error=RoiError::InvalidRequest;prepared.message="ROI preparation failed.";prepared.prepared={};prepared.prepared.error=prepared.error;}
        return prepared;
    }
    RoiOperationResult CommitRoiOperation(
        const RoiOperationRequest& request,
        const std::shared_ptr<const RoiPreparedCandidate>& candidate) override
    {
        RoiOperationResult result;
        if(!candidate){result.error=RoiError::Unavailable;result.message="ROI commit requires a prepared candidate.";return result;}
        const auto payload=std::dynamic_pointer_cast<const TestPreparedRoiOperation>(
            RoiPreparedCandidateFactory::GetPayload(*candidate));
        if(!payload){result.error=RoiError::Unavailable;result.message="ROI candidate does not belong to this data port.";return result;}
        auto prepared=payload->result;
        ApplyPreparedMetadata(prepared,request);
        return RoiService(m_store).SetOperationCommit(request,std::move(prepared),payload->signature);
    }
};

// Same data graph without the internal capability: the Feature must fail closed
// with RoiError::Unavailable instead of replaying a public RoiOperationResult.
class TestDataPortWithoutRoiOperation final : public TestDataPortBase {};
