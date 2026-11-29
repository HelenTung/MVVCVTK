// 测试用途：协调功能测试中的计算占用、输入选择和交互结束，避免互斥操作并发。
#pragma once
#include "Host/VtkAppHostSession.h"
#include "Support/TestResources.h"
#include "Support/BusinessStatistics.h"
#include <functional>
#include <optional>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <QString>
#include <QJsonObject>
#include <vector>
#include <map>
#include "Support/ReportDocument.h"
#include <QSet>
#if defined(MANUAL_WALL)
#include "Host/WallThicknessHostTypes.h"
#endif

namespace Manual {
enum class TestPolicy { Read, View, Stop, Change, Compute, Input, Interaction };
struct MeasurementSurface final {
    DataRevisionRef source;
    DataRevisionRef mesh;
    std::optional<double> threshold;
};
// 测量表面查询入口。显式网格用于按历史同源正式表面查表；零参调用保持原契约。
// 兼容只接管零参函数的既有自动化探针（赋一个无参 lambda 即同时屏蔽两种调用），
// 因此用可赋值包装而非直接换成双参 std::function。
class MeasurementSurfaceQuery final {
public:
    using Selector = std::function<std::optional<MeasurementSurface>(
        std::optional<DataRevisionRef>, std::optional<DataRevisionRef>)>;
    MeasurementSurfaceQuery() = default;
    MeasurementSurfaceQuery(std::nullptr_t) {}
    MeasurementSurfaceQuery(const MeasurementSurfaceQuery&) = default;
    MeasurementSurfaceQuery(MeasurementSurfaceQuery&&) noexcept = default;
    MeasurementSurfaceQuery& operator=(const MeasurementSurfaceQuery&) = default;
    MeasurementSurfaceQuery& operator=(MeasurementSurfaceQuery&&) noexcept = default;
    template <class Fn,
        std::enable_if_t<!std::is_same_v<std::decay_t<Fn>, MeasurementSurfaceQuery>, int> = 0>
    MeasurementSurfaceQuery& operator=(Fn&& fn)
    {
        if constexpr (std::is_invocable_r_v<std::optional<MeasurementSurface>, std::decay_t<Fn>&,
            std::optional<DataRevisionRef>, std::optional<DataRevisionRef>>)
            m_selector = std::forward<Fn>(fn);
        else
            m_selector = [function = std::forward<Fn>(fn)](auto, auto) mutable { return function(); };
        return *this;
    }
    explicit operator bool() const { return static_cast<bool>(m_selector); }
    std::optional<MeasurementSurface> operator()(
        std::optional<DataRevisionRef> preferredMesh = std::nullopt,
        std::optional<DataRevisionRef> preferredSource = std::nullopt) const
    {
        return m_selector
            ? m_selector(std::move(preferredMesh), std::move(preferredSource))
            : std::nullopt;
    }
private:
    Selector m_selector;
};
#if defined(MANUAL_WALL)
struct ThicknessInputSelection final {
    std::optional<DataRevisionRef> source, labels, mesh;
    std::vector<std::uint64_t> materialLabels;
    ThicknessUnit unit = ThicknessUnit::Millimeter;
};
#endif
class TestWorkflow final {
public:
    TestResources resources;
    QJsonObject partEditContext;
    // 仅识别用户的展示命令；不把 Host 内部展示提交误认成用户改动。
    std::uint64_t primaryPresentationCommand = 0;
    struct OpacityIntent {
        std::uint64_t operation = 0;
        DataRevisionRef source;
    };
    OpacityIntent primaryOpacityIntent;
    std::map<std::uint64_t, OpacityIntent> pendingOpacityIntents;
    bool StartOperation(std::uint64_t id, TestPolicy policy, bool exitTools, const QString& module = {});
    void SetComplete(std::uint64_t id);
    void Stop() { m_isClosing = true; }
    bool GetIsClosing() const { return m_isClosing; }
    std::uint64_t GetBusyOperation() const { return m_busyId; }
    void AttachExit(QString module, std::function<bool()> exit) { m_exits.emplace_back(std::move(module), std::move(exit)); }
    std::optional<MeasurementSurface> GetMeasurementSurface(
        std::optional<DataRevisionRef> preferredMesh = std::nullopt,
        std::optional<DataRevisionRef> preferredSource = std::nullopt) const
    { return getMeasurementSurface(preferredMesh, preferredSource); }
    QJsonObject GetPublishedGraph(VtkAppHostSession& session);
    // 纯投影入口：测试可直接用合成目录验证内部辅助子产物收编，不依赖会话。
    QJsonObject BuildPublishedGraph(const HostDataCatalog& catalog);
#if defined(MANUAL_WALL)
    ThicknessStartRequest BuildThicknessRequest(VtkAppHostSession& session,
        const ThicknessInputSelection& selection, ThicknessParams params) const;
#endif
    std::function<void(const QString&, const QString&, const QJsonObject&)> onCopyParameters;
    std::function<void(const QString&, const QString&, const QJsonObject&)> onNavigate;
    // 仅记录编辑工具的返回位置；区域仍由 Host 目录拥有。
    QJsonObject roiConsumer;
    std::function<void(const QString&)> onShowStatistics;
    // 所属线程同步导航；无业务接纳/完成回调，调用后可查询界面，不能跨线程调用。
    std::function<void(const QString&)> onShowHistogram;
    std::function<bool(DataRevisionRef,std::uint32_t)> highlightSurfaceObject;
    std::map<QString,std::function<QVector<ReportDocument>(const QJsonObject&,const QSet<QString>&)>> readReports;
    // owner thread 只冻结输入；返回的纯只读准备任务可在后台建立文件索引。
    std::map<QString,std::function<ReportPreparation(const QJsonObject&,const QSet<QString>&)>> prepareReports;
    std::function<void(const QString&,const QString&)> onShowReports;
    std::function<void(const QString&,const QString&)> onShowBusinessReport;
    std::function<bool(const QString&,const QString&)> getReportAvailable;
    std::function<void()> ensureCropViews;
    // 进入裁切文档前，工作台暂停占用 3D RenderEffect 槽的区域独立体渲染，
    // 并只回显 ROI 页勾选态；返回实际暂停的 ROI 个数，0 表示无需协调。
    std::function<int()> pauseRoiVolumeForCrop;
    std::function<bool()> getIsCropPageActive;
    std::function<bool(const QString&, const QString&)> getActionAvailable;
    std::function<bool(const std::string&)> getRenderPending;
    std::function<bool(const std::string&)> getViewRenderPending;
    std::function<QJsonObject()> getPublishedGraph;
    // I-04：产品表面序号查询（发布节点标题用）；空表示未启用。
    std::function<std::optional<std::uint64_t>(const QString&)> getSurfaceOrdinal;
    // 只读：当前显示是否被“历史表面代”覆盖（显示代 != 活跃正式代）。供 R2-4 记录同步守门。
    std::function<bool()> isHistoricalSurfaceDisplayed;
    std::function<bool(DataRevisionRef)> getResultRetained;
    std::function<DataCommitResult(DataRevisionRef,bool)> setResultRetained;
    std::function<DataCommitResult(DataRevisionRef, bool)> unloadResult;
    // 仅删除失败补偿：恢复表面结果绑定；正常删除路径不得调用。
    std::function<DataCommitResult(const std::string&,DataRevisionRef)> restoreResultBinding;
    // 只读诊断：用于删除前后断言修订与作用域的 lifetime 状态，不改变业务状态。
    std::function<QJsonObject(DataRevisionRef)> getResultLifetime;
    std::function<QJsonObject(const QString&)> getScopeLifetime;
    std::function<std::optional<ImageDescriptor>(DataRevisionRef)> getImageInput;
    std::function<QJsonObject()> getViewTransforms;
    // 当前视图相机矩阵：sourceToView/viewToClip（行主序 16 个数），供投影轮廓 ROI 使用。
    std::function<QJsonObject(const QString&)> getViewProjection;
    std::function<DataRevisionRef()> getPartLabels;
    // 直方图“显示 ISO”跨页标线：读显示页当前视图的已应用阈值，提交仍走显示页的 Set 链。
    std::function<std::optional<double>()> getDisplayIso;
    std::function<void(double)> applyDisplayIso;
    std::function<StatisticsSamples(DataRevisionRef,DataRevisionRef,std::size_t,GrayPointFilter)> readGraySamples;
    std::function<StatisticsSamples(DataRevisionRef,const std::string&,std::size_t)> readRecordSamples;
    std::function<QJsonObject(DataRevisionRef,std::size_t,std::size_t,std::optional<std::array<double,2>>)> readRecordPage;
    std::function<std::array<double,3>(DataRevisionRef,std::size_t,DataRevisionRef)> getRecordLocation;
    std::function<std::array<double,3>(DataRevisionRef,const std::array<double,3>&)> getModelWorldPosition;
    MeasurementSurfaceQuery getMeasurementSurface;
    std::function<std::vector<std::uint64_t>(DataRevisionRef,DataRevisionRef,DataRevisionRef)> getRoiVertices;
private:
    bool m_isClosing = false;
    std::uint64_t m_busyId = 0;
    std::vector<std::pair<QString, std::function<bool()>>> m_exits;
    std::map<QString, std::uint64_t> m_catalogOrder;
};
}
