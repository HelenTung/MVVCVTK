// 测试用途：为功能测试受控发布名义参考和二值掩码，保持真实数据图修订链。
#pragma once
#include "Host/HostFeature.h"
#include "Data/ImageReadTypes.h"
#include "BusinessStatistics.h"
#include "../../../../MVVCVTK/features/common/FeatureResultScopes.h"
#include <QJsonObject>
#include <QString>
#include <functional>
#include <map>
#include <optional>
class VtkAppHostSession;
namespace Manual {
struct ReadTaskContext;
struct GapPeakCache;
struct ReferenceInput {
    DataRevisionRef source;
    DataRevisionRef mesh;
    DataRevisionRef nominal;
    DataRevisionRef scope;
    QString coordinateFrame;
    QJsonObject document;
};
class ReferenceDataSource final : public HostFeature {
public:
    ~ReferenceDataSource() override;
    std::string_view GetFeatureId() const noexcept override { return "manual.reference-input"; }
    bool AttachHost(const HostFeatureContext& context) override;
    bool DetachHost() override;
    bool OnHostTick() override { return true; }
    QString GetMeshCoordinateFrame(DataRevisionRef mesh) const;
    std::function<ReferenceInput(const ReadTaskContext&)> CreateMeshReferenceTask(
        DataRevisionRef source, DataRevisionRef mesh, DataRevisionRef nominal,
        const QString& targetFrame, double voxelSpacing) const;
    bool GetMeshReferenceCurrent(const ReferenceInput& reference) const;
    ReferenceInput LoadReference(const QString& path, DataRevisionRef source, DataRevisionRef mesh);
    DataRevisionRef CreateMask(DataRevisionRef source, const QJsonObject& params);
    QJsonObject GetViewTransforms();
    QJsonObject GetResultEvidence();
    // 在所属线程冻结读取视图；返回的工作只访问不可变数据和线程私有的文件/哈希。
    std::function<QJsonObject(const ReadTaskContext&)> CreateRoiReadTask(
        DataRevisionRef roi, DataRevisionRef source, const QString& maskPath = {});
    // 孔隙默认阈值：冻结源修订后在后台只读估算双峰；结果按修订和值缓冲缓存。
    // 工作函数只访问调用时冻结的不可变数据，不访问 Host 或界面。
    std::function<QJsonObject(const ReadTaskContext&)> CreateGapPeakEstimateTask(DataRevisionRef source);
    QJsonObject ReadImageEvidence(DataRevisionRef source, const QString& maskPath, bool compareScalars);
    std::optional<std::array<float, 2>> ReadGapScalarRange(DataRevisionRef source);
#ifdef MANUAL_GAP
    DataRevisionRef PublishGapMaskedFixture(DataRevisionRef source);
    std::optional<float> ReadGapDetectionIso(DataRevisionRef result) const;
#endif
    QJsonObject ReadWallInputs(DataRevisionRef labels, DataRevisionRef mesh) const;
    std::vector<std::uint64_t> GetRoiVertices(DataRevisionRef roi, DataRevisionRef source, DataRevisionRef mesh) const;
    QJsonObject ReadTransform();
    static std::size_t GetGraySampleStride(std::size_t total, const std::array<int,3>& dimensions);
    StatisticsSamples ReadGraySamples(DataRevisionRef source, DataRevisionRef roi, std::size_t offset, GrayPointFilter filter = {});
    StatisticsSamples ReadRecordSamples(DataRevisionRef table, const std::string& column, std::size_t offset);
    QJsonObject ReadRecordPage(DataRevisionRef table, std::size_t offset, std::size_t count,
        std::optional<std::array<double,2>> volumeRange = {});
    std::array<double,3> GetRecordLocation(DataRevisionRef table, std::size_t row, DataRevisionRef source);
    std::array<double,3> GetModelWorldPosition(DataRevisionRef source,const std::array<double,3>& model);
private:
    std::shared_ptr<TrustedDataPort> m_data;
    DataRevisionRef m_gapRangeSource;
    std::optional<std::array<float, 2>> m_gapRange;
    std::shared_ptr<GapPeakCache> m_gapPeakCache;
    FeatureInternal::ResultScopes m_resultScopes;
    std::shared_ptr<FeatureViewDirectory> m_views;
};
}
