#pragma once

#include "Data/ImageReadTypes.h"
#include "Data/RoiTypes.h"
#include "Host/HostFeatureEntry.h"
#include "Host/Types/HostRequestTypes.h"
#include "Host/Types/HostSessionTypes.h"
#include "Interaction/InteractionController.h"

#include <memory>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

// 一次 VTK 宿主会话的顶层 owner：惰性组装共享数据/状态服务、窗口拓扑、feature 注册、
// 命令路由和 standalone 输入适配。外部只通过 HostRequest/Endpoint 交互，不直接依赖 AppService。
// Endpoint 中的 VTK 裸指针由本会话内部窗口持有；会话移动、重建或析构后不得继续缓存使用。
class VtkAppHostSession final {
public:
    explicit VtkAppHostSession(HostSessionConfig config);
    ~VtkAppHostSession();

    VtkAppHostSession(const VtkAppHostSession&) = delete;
    VtkAppHostSession& operator=(const VtkAppHostSession&) = delete;
    VtkAppHostSession(VtkAppHostSession&&) noexcept;
    VtkAppHostSession& operator=(VtkAppHostSession&&) noexcept;

    // 幂等构建；首次成功后复用既有服务和窗口，空 renderViews 或任一构建步骤失败返回 false。
    bool BuildSession();
    std::shared_ptr<InteractionController> GetInteractionController();
    // HostDriven 的更新/绘制回调期间拒绝 Attach/Detach，避免改变正在遍历的拓扑。
    bool AttachFeature(const std::shared_ptr<HostFeatureEntry>& feature);
    bool DetachFeature(const HostFeatureEntry& feature);
    // owner thread 的有界等待：每次迭代泵送 SendUpdates，再检查完成/取消/超时。
    // isDone 只做无阻塞查询，不得调用会话或 Feature；timeout 必须有限。
    HostWaitStatus WaitUntil(
        const std::function<bool()>& isDone,
        const HostWaitParams& params = {});
    // owner thread 显式停止；幂等且失败后保留未完成阶段，可修复后重试。
    bool Stop() noexcept;
    bool GetIsStopped() const noexcept;

    // HostDriven owner thread only. True when the update completes.
    bool SendUpdates();
    // True when rendering completes or no view needs drawing. An empty list draws nothing.
    bool SendRender(const std::vector<std::string>& viewIds = {});

    // 仅 owner thread；拒绝不回调，Accepted 恰好一次 owner 回调。
    // 短命令可在返回前完成；回调可再次请求，更新/绘制中的拓扑变更仍拒绝。
    HostAdmission SendRequest(
        HostRequest&& request,
        HostResultCallback onComplete = {});

    // 返回会话内部 endpoint 集合的只读引用；引用和元素地址只在本会话拓扑不变且存活期间有效。
    const std::vector<HostRenderViewEndpoint>& GetRenderViewEndpoints();
    const HostRenderViewEndpoint* GetRenderViewEndpoint(const std::string& viewId);
    const HostRenderViewEndpoint* GetPrimaryEndpoint();
    // 返回 Session 拥有的值语义输入端点；Session move 后必须从目标对象重新获取。
    HostInputEndpoint* GetInputEndpoint() noexcept;
    // 返回指定视图的独立状态快照；查询失败返回空，不改变既有 SendRequest 流程。
    std::optional<HostRenderViewState> GetRenderViewState(
        const HostViewTarget& target);
    // 按会话拓扑顺序返回所有视图的独立状态快照。
    std::vector<HostRenderViewState> GetRenderViewStates();
    // 仅 owner thread 可读；精确 id 可返回 isAvailable=false 的已知 View，
    // role 仍选择首个可用 View；失败不回退，也不改变 View、Feature 或 VTK 状态。
    std::optional<HostSceneViewState> GetSceneViewState(
        const HostViewTarget& target);
    // 仅 owner thread 可读；按配置顺序返回全部 View，包括当前不可用的 View。
    std::vector<HostSceneViewState> GetSceneViewStates();
    // 深拷贝当前体素为不含 VTK identity 的只读值；无有效体数据时返回空。
    // metadata-only 查询不复制体素；几何为加载边界转换后的规范 RAS。
    std::optional<ImageDescriptor> GetImageDescriptor();
    // Running/owner thread 的纯值历史查询；未知或非图像修订返回空。
    std::optional<ImageDescriptor> GetImageDescriptor(const DataRevisionRef& revision);
    // 仅复制修订元信息，不持有 payload、VTK identity 或资源租约。
    std::optional<HostDataCatalog> GetDataCatalog(const DataQuery& query = {}) const;
    std::optional<ImageReadState> GetImageReadState();
    // 扩展接口：在分配前检查同步复制预算，并返回稳定失败原因与所需字节数。
    ImageReadResult GetImageReadResult(
        std::size_t maxReadBytes = 0);
    // region 使用相对源图像的半开区间；成功结果的 extent 从 0 开始。
    ImageReadResult GetImageReadResult(
        const ImageReadRequest& request);
    // 每次最多复制 8 MiB，并以 region 内 x-fast voxel offset 续读。
    ImageReadChunkResult GetImageReadChunk(
        const ImageReadRequest& request,
        std::size_t voxelOffset);
    // worker 只复制不可变快照；结果在 owner frame 回调。一次会话只接纳一个未回调读取。
    ImageReadAdmissionResult StartImageReadAdmission(
        ImageReadRequest request,
        ImageReadCallback onComplete);
    // Running/owner thread 的有界同步 ROI 事务；成功返回正式修订。
    RoiResult SetRoi(const RoiRequest& request);
    RoiOperationResult SetRoiOperation(const RoiOperationRequest& request);
    std::vector<RoiDescriptor> GetRoiDescriptors(bool includeArchived = false);
    std::optional<RoiDescriptor> GetRoiDescriptor(const DataRevisionRef& ref);
    // 只读来源查询：按 ROI 修订读取 definition.source 的数据图 provenance。
    // 缺失 ROI、无 source 或无 provenance 时返回 Unknown/空，不报错、不改变会话状态。
    RoiSourceInfo GetRoiSource(const DataRevisionRef& roiRef);
    // 纯值持久化契约；应用负责文件 I/O 和 sourceKey 到精确来源的可靠映射。
    // 元数据与分块载荷分离；恢复完成且未取消时一次发布。
    RoiArchiveReadResult GetRoiArchiveReader(const std::vector<RoiArchiveSelection>& selection);
    RoiArchiveRestoreResult LoadRoiArchiveReader(const RoiArchiveReader& reader,const std::vector<RoiSourceMapping>& mappings,const RoiArchiveRestoreOptions& options = {});

    // LabelMap 是 DataGraph 中的独立修订；普通读取只返回值副本。
    std::vector<LabelMapDescriptor> GetLabelMapDescriptors();
    std::optional<LabelMapDescriptor> GetLabelMapDescriptor(
        const std::string& id);
    LabelMapReadResult GetLabelMapReadResult(
        const LabelMapReadRequest& request);
    LabelMapReadChunkResult GetLabelMapReadChunk(
        const LabelMapReadRequest& request,
        std::size_t voxelOffset);

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
