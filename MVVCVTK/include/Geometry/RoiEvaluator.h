#pragma once

#include "Data/DataPayloads.h"
#include "Host/RoiReadTypes.h"

#include <functional>

// Host 私有带值查询；不扩展公开 RoiQuery/RoiReadView 的虚表。
class RoiLabelQuery {
public:
    virtual ~RoiLabelQuery() noexcept = default;
    virtual std::uint64_t GetLabel(const std::array<double,3>& point) const noexcept = 0;
};

// Host 私有实现；直接事务与服务入口共享同一校验，不能由 Feature 绕过。
class RoiEvaluator final {
public:
    using DataLookup = std::function<DataSnapshot(const DataRevisionRef&)>;
    static RoiError GetDefinitionError(const RoiDefinition& definition) noexcept;
    static RoiError GetRelationsError(const DataRevision& roi, const DataLookup& getData,bool checkProvenance=true);
    static RoiReadResult GetRoi(const DataGraphSnapshot& graph,
        const DataRevisionRef& roiRef, const DataRevisionRef& sourceRef);
    static RoiReadResult GetPreview(const DataGraphSnapshot& graph,const RoiDefinition& definition);
    static std::vector<DataInputRef> GetInputs(const RoiDefinition& definition);
    static std::unique_ptr<RoiLabelQuery> GetLabelQuery(const RoiReadSnapshot& read);
    static std::string GetDomainDigest(const RoiDomainConstraint& domain);
};
