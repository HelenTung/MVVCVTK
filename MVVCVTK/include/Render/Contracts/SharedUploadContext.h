#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// 平台无关的共享 GL 上下文后台上传契约。
// 宿主实现并通过 AttachSharedUploadContext 注入；核心库不依赖 Qt/平台 API。
// 本头文件自包含，只使用 std 类型，不包含 GL/Qt 或私有头。
// B3 Phase 1 deprecated public surface; host-only sources use
// Host/Internal/SharedUploadContext.h. Public header/mapping removal in B5.
class SharedUploadContext {
public:
    // 抽象缓冲用途；宿主负责映射到自己的图形 API（OpenGL 为
    // Vertex→GL_ARRAY_BUFFER、Index→GL_ELEMENT_ARRAY_BUFFER）。
    enum class BufferKind : std::uint32_t {
        Vertex = 0,
        Index = 1,
    };

    struct BufferUpload final {
        BufferKind kind = BufferKind::Vertex;
        std::uint32_t handle = 0;
        std::size_t offset = 0;
        const void* data = nullptr;
        std::size_t size = 0;
        // 必须精确持有 data 指向的底层存储，至少到本次上传完成；Submit 后调用方
        // 不得再读取 data。实现必须在任务内保存该 shared_ptr，直到 fence 完成。
        std::shared_ptr<const void> keepAlive;
    };

    class Fence {
    public:
        virtual ~Fence() = default;
        // true 表示后台写入完成，可在主上下文安全绘制新数据。
        virtual bool IsSignaled() const = 0;
        // 严格不超过 timeoutMs；timeoutMs < 0 视为 0/无效参数（立即返回当前状态）。
        // false 表示超时。调用方必须继续把目标缓冲视为占用，可稍后再次 Wait，
        // 或在 Stop/回收时统一释放。
        virtual bool Wait(int timeoutMs) = 0;
    };

    virtual ~SharedUploadContext() = default;

    // const 且线程安全（实现使用原子标志）。
    // Start 成功前必须返回 false；Start 失败、永久回退或 Stop 返回后恒为 false。
    virtual bool IsAvailable() const = 0;

    // 只在宿主 GL owner 线程、目标上下文已创建且 current 时由宿主调用一次；
    // 核心不调用、不切上下文。实现内部必须先验证共享关系（如 areSharing：provider
    // 上下文与目标视图上下文），失败返回 false 且 IsAvailable 保持 false。
    // 幂等：重复调用返回当前可用状态。实现不得抛异常。
    virtual bool Start() = 0;

    // 线程安全、非阻塞；Start 未成功时返回 nullptr。
    // 实现负责在共享上下文 current 的后台线程执行 buffer 写入与 flush，
    // 并生成 fence。队列应有界；队列满时返回 nullptr（**临时拒绝**，调用方跳过
    // 本次更新并继续画旧数据，不触发永久回退）。永久不可用通过 IsAvailable()=false
    // 或 Start 失败表达。实现不得抛异常。
    virtual std::shared_ptr<Fence> Submit(
        std::vector<BufferUpload> uploads) = 0;

    // 只在宿主 GL owner 线程调用；必须有界、不得死锁，并排空所有已提交任务
    // （含已超时放弃的 fence）。返回后不得再有后台线程触碰 session 或产品数据；
    // 之后宿主才能销毁共享上下文/线程。这是宿主实现的责任。实现不得抛异常。
    // 可重复调用：重复 Stop 不得死锁或抛异常；Stop 返回后 IsAvailable() 恒为 false。
    virtual void Stop() = 0;
};

class VtkAppHostSession;

// 注入入口：必须在 VtkAppHostSession::BuildSession 之前调用。
// viewId：公共稳定视图标识，取值必须是 HostRenderViewConfig::id（与
// HostViewTarget::viewId 一致），不得使用测试 UI 名。provider 必须与目标视图的
// GL 上下文处于同一 share group；多 3D 视图需各自 Attach，或由宿主显式把它们的
// 上下文放入同一 share group 后共享同一 provider。
// - BuildSession 之后调用返回 false；
// - 同一 viewId 重复调用返回 false（会话成功 Stop 后允许重新注入）；
// - 会话成功 Stop 或构建回滚完成后清空 provider，重试需重新 Attach；
// - 失败不改变会话现状（核心保持当前主线程上传路径）。
bool AttachSharedUploadContext(
    VtkAppHostSession& session,
    const std::string& viewId,
    std::shared_ptr<SharedUploadContext> context);
