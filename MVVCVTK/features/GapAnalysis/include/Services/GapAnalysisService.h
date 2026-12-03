#pragma once
// =====================================================================
// Path: MVVCVTK/features/GapAnalysis/include/Services/GapAnalysisService.h
// GapAnalysisService.h - GapAnalysis 插件编排服务
// =====================================================================

#include "App/ViewTypes.h"
#include "GapAnalysisTypes.h"
#include "Host/TrustedDataPort.h"
#include "Host/Types/HostViewTypes.h"
#include "Host/Internal/FeatureOperationState.h"

#include <functional>
#include <memory>
#include <map>
#include <string>
#include <utility>
#include <vector>

class OverlayService;
class vtkRenderer;
namespace FeatureInternal {class ReadTaskQueue;}
struct GapDisplayLoadState final {
    bool isComplete=true,hasFailure=false;
    std::uint64_t requested=0,loaded=0;
    std::string message;
};
// 显示缓存计数器：只用于性能诊断与测试钩子，不参与显示判定。
struct GapDisplayCacheStats final {
    std::uint64_t batchesRead=0,facesRead=0,cacheHits=0,entries=0;
};

struct GapViewRequest final {
    // GapHost 从 DataGraph 取得的不可变 typed view；存在时只共享 scalar，不复制整卷。
    VtkImageGridSnapshot graphInput;
    // 低层直接调用使用的可变输入；StartView 同步 DeepCopy image/mask 后才接纳 worker。
    vtkSmartPointer<vtkImageData> inputImage;
    // 非零表示有效体素；内核不接收掩膜，worker 会在私有 float 副本中以有效体素最小值填充无效域。
    vtkSmartPointer<vtkImageData> validityMask;
    std::map<OverlayService*,std::string> viewIds;
    GapSurfaceConfig surface;
    GapVoidParams voidParams;
    RoiReadSnapshot evaluationRoi, detectionRoi;
    GapRoiPolicy roiPolicy = GapRoiPolicy::WholeIfIntersects;
    bool isEvaluationOnly = false;
    std::shared_ptr<const GapAnalysisResult> savedParent;
    // Host 只移交不可变目录 owner；全量候选复制在 worker 的后备存储中完成。
    std::shared_ptr<const DataArray<VoidRegion>> savedParentVoids;
    std::vector<std::shared_ptr<OverlayService>> meshTargets; // 接收 3D void mesh overlay 的目标服务。
    std::vector<std::pair<Orientation, std::shared_ptr<OverlayService>>> sliceTargets; // 轴向与 2D label overlay 目标配对。
};

// 孔隙分析的异步 worker 与主线程 overlay 会话编排器；算法只在快照上运行，VTK 挂接集中在 display tick。
class GapAnalysisService {
public:
    GapAnalysisService();
    void SetWorkAvailable(std::function<void()> onWorkAvailable);
    // 活动显示会话必须先在绑定宿主线程调用 ExitView；退出后可在任意线程释放最后 owner。
    ~GapAnalysisService();

    GapAnalysisService(const GapAnalysisService&) = delete;
    GapAnalysisService& operator=(const GapAnalysisService&) = delete;
    GapAnalysisService(GapAnalysisService&&) = delete;
    GapAnalysisService& operator=(GapAnalysisService&&) = delete;

    // 外部可变输入先 DeepCopy，调用返回后修改 metadata/scalars 不会污染分析快照。
    bool SetGapInput(vtkSmartPointer<vtkImageData> image);
    void SetSurface(const GapSurfaceParams& params);
    void SetVoid(const GapVoidParams& params);

    // 领取当前只读输入快照与参数副本后启动 worker；返回值表示请求是否被真实接纳。
    // 完成链发布执行状态、成功结果和可选 pending callback，调用方通过 GetDoneEvent/SendCallback 消费回调。
    bool StartAsync(std::function<void(bool isSuccess)> onComplete = nullptr);
    // 只发布停止请求，不等待线程退出；已结束的 worker 线程槽由下一次真正启动或析构时 join。
    void StopAsync();

    // 原子领取一次 callback 门铃；返回 true 后应在宿主期望的线程调用 SendCallback。
    bool GetDoneEvent();
    // 取走 pending callback 后在锁外执行；本函数不负责切换线程。
    void SendCallback();

    GapAnalysisState GetAnalysisState() const;
    HostInternal::FeatureOperationState GetExecutionState() const;
    bool GetDisplayOn() const;
    std::vector<VoidRegion> GetVoidRegions() const;
    GapStatistics GetStatistics() const;
    // 同步导出调用时领取的成功结果；文件 I/O 在结果锁外执行，失败保留原结果。
    bool ExportResults(const std::string& filePath) const;

    vtkSmartPointer<vtkPolyData> BuildVoidMesh() const;
    vtkSmartPointer<vtkImageData> BuildLabelImage() const;
    // 私有诊断：持久标签是否直接持有 kernel owner，而不是复制第二份整卷。
    bool GetLabelStorageTransferred() const;

    // GapAnalysis 显示模式由 feature 持有状态；host 只注入已降级的 overlay 目标和主线程 tick。
    // 本入口先冻结 image/mask、校验有效域、参数和 target；返回 true 时 worker 已被接纳。
    // 任一准备步骤失败时，既有 overlay、callback 和 owner-thread binding 保持不变。
    // 首次成功调用绑定当前宿主线程；本组显示会话接口必须继续由该线程调用。
    bool StartView(
        GapViewRequest request,
        std::function<void(bool isSuccess)> onComplete = nullptr);
    bool SwitchOverlay();
    bool SetDisplay(const GapDisplayParams& params, std::function<bool()> acceptDisplay = {});
    GapDisplayParams GetDisplayParams() const;
    std::optional<std::array<double,2>> GetDisplayRange() const;
    // 清除显示会话与已挂载 overlay；若 worker 正在执行，仅发布停止请求。
    bool ExitView();
    bool ClearView();
    bool GetWorkerExited();
    bool GetViewOn() const;
    bool GetDisplayTickNeeded() const;
    std::shared_ptr<FeatureInternal::ReadTaskQueue> GetReadQueue() const;
    GapDisplayLoadState GetDisplayLoadState() const;
    GapDisplayCacheStats GetDisplayCacheStats() const;
    bool SetObjectSelection(std::optional<std::pair<std::uint64_t,std::uint64_t>> range,
        std::optional<std::int32_t> regionId,bool isIsolated,std::function<bool()> accept={});
    std::optional<std::int32_t> GetPickedRegion(const std::string& viewId,int x,int y,vtkRenderer* renderer);
    // 宿主主线程 tick 只消费已接纳 worker 的终态；inputImage 保留为兼容形参，不再延迟启动任务。
    // 非绑定线程调用会被拒绝，不读取或修改 VTK/overlay 会话状态。
    // 返回 true 表示本次 tick 已挂接新的可见 overlay；Host 据此提交
    // coordinated scene delta。失败/隐藏结果仍会消费终态 callback。
    bool OnDisplayTick(vtkSmartPointer<vtkImageData> inputImage);

    // owner thread 在 worker 到达成功终态后领取候选；候选尚未成为正式数据。
    bool GetCompletedResult(GapAnalysisResult& result);
    // 仅接纳从已提交 revision 重新解析出的 view；显示失败不改变正式数据。
    bool SetCommittedView(
        VtkLabelMapSnapshot labels,
        VtkSurfaceMeshSnapshot mesh,const DataRevisionRef& result,const std::optional<GapDisplayParams>& inherited={});
    // 数据事务失败时关闭本轮显示消费，但保留历史 revision 的可查询性。
    void SetViewCommitFailed();

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
