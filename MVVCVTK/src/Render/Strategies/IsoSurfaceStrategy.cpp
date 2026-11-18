#include "IsoSurfaceStrategy.h"
#include "../Internal/IsoSurfaceShareWindowHook.h"
#include "Render/Contracts/SharedUploadContext.h"
#include "../Support/Primary3dDecompProbe.h"
#include <vtkImageData.h>
#include <vtkCallbackCommand.h>
#include <vtkCellArray.h>
#include <vtkCommand.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkObjectFactory.h>
#include <vtkOpenGLIndexBufferObject.h>
#include <vtkOpenGLHelper.h>
#include <vtkOpenGLPolyDataMapper.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkOpenGLVertexArrayObject.h>
#include <vtkOpenGLVertexBufferObject.h>
#include <vtkOpenGLVertexBufferObjectGroup.h>
#include <vtkDataArray.h>
#include <vtkPolyData.h>
#include <vtkPoints.h>
#include <vtkPointData.h>
#include <vtkProperty.h>
#include <vtkType.h>
#include <vtk_glad.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <exception>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif


// 仅用于共享上下文上传的 VBO：元数据由我们自己配置，VAO 重绑定时
// VTK 通过 vtkOpenGLVertexBufferObject 的公开重载读取这些值。
class IsoSurfaceUploadVbo final : public vtkOpenGLVertexBufferObject {
public:
    static IsoSurfaceUploadVbo* New();
    vtkTypeMacro(IsoSurfaceUploadVbo, vtkOpenGLVertexBufferObject);
    IsoSurfaceUploadVbo() = default;

    void Configure(
        unsigned int tuples,
        unsigned int components,
        unsigned int stride,
        int dataType)
    {
        this->NumberOfTuples = tuples;
        this->NumberOfComponents = components;
        this->Stride = stride;
        this->SetDataType(dataType);
    }
};
vtkStandardNewMacro(IsoSurfaceUploadVbo);

namespace {

// 跨阶段只读索引共享（owner 线程内、按窗口分表）。
// Load 与 Activate 命中同一产品缓存时拿到同一 IsoSurfaceProduct（索引不可变），
// 首个 mapper 上传的索引缓冲由本线程登记表持有，后续同窗口同上下文同产品的
// mapper 首帧直接换绑，避免同一几何二次 Upload。
//
// 生命周期：
// - 表只属于当前 owner 线程（thread_local），不扫描/读取其它线程或窗口的对象；
//   窗口只按地址比较，绝不通过缓存指针解引用非当前窗口。
// - 共享缓冲的释放有两条路径：mapper 普通归还只减引用；视图销毁时由
//   AbstractViewContext 在“可证明 current”时整窗释放。窗口对象销毁由本表
//   自己注册的 DeleteEvent 节点标记（不调 GL）：该事件不保证共享组内 GL
//   资源已释放，因此未证明释放的条目一律退役并继续计入 4 条/512 MiB 预算
//   （fail-closed），绝不因窗口销毁而退还配额。
// - 无法证明上下文的条目只退役、不析构 GL；退役字节计入同一 512 MiB 上限
//   （含窗口已销毁但未证明释放的包装）。容器故意常驻到线程结束，绝不在
//   静态/线程析构期执行 GL。
struct SharedIndexBufferEntry final {
    vtkOpenGLRenderWindow* window = nullptr; // 仅地址比较；不解引用非当前窗口
    vtkMTimeType contextCreationTime = 0;
    std::weak_ptr<const IsoSurfaceProduct> product;
    std::size_t indexCount = 0;
    std::size_t bytes = 0;
    vtkSmartPointer<vtkOpenGLIndexBufferObject> buffer;
    int mapperRefs = 0;             // 当前线程内绑定该条目的 mapper 数
    bool windowInvalidated = false; // 窗口已失效；待 mapper 归还后退役
    // 窗口对象已销毁：永不匹配；其 GL 包装未证明释放，仍计入预算（fail-closed）
    bool windowDestroyed = false;
};

struct SharedIndexBufferStore final {
    // 仅当前 owner 线程访问；无互斥量、无跨线程扫描。
    std::vector<std::unique_ptr<SharedIndexBufferEntry>> entries;
    // 退役：只保留包装对象与字节计数，绝不在无法确认的上下文析构 GL。
    // 窗口已销毁但未证明 GL 释放的包装也在这里继续计数（fail-closed），
    // 避免 Qt 共享组下真实显存突破 512 MiB 而配额被退还。
    std::vector<SharedIndexBufferEntry*> retired;
    std::size_t retiredCount = 0;
    std::size_t retiredBytes = 0;
    // 窗口 DeleteEvent 可能在任意线程触发：回调只把窗口地址入队，由 owner
    // 线程在维护点领取；回调内不碰条目、不做 GL。
    std::mutex deadMutex;
    std::vector<void*> deadWindows;
    struct WindowWatch final {
        void* window = nullptr;
        unsigned long tag = 0;
        vtkSmartPointer<vtkCallbackCommand> callback;
    };
    std::vector<WindowWatch> watches; // 仅 owner 线程访问
};

SharedIndexBufferStore& GetSharedIndexBufferStore()
{
    // 每个 owner 线程独立；容器故意常驻，避免线程/静态析构期执行 GL。
    // 堆对象永不销毁，因此窗口可能在 owner 线程退出后才销毁，回调里保存的
    // store 指针仍然有效。
    static thread_local SharedIndexBufferStore* store =
        new SharedIndexBufferStore();
    return *store;
}

// 窗口 DeleteEvent 回调：只把地址交给 owner 线程，不做任何 VTK/GL 操作。
void OnWindowDeleteEvent(
    vtkObject* caller, unsigned long, void* clientData, void*) noexcept
{
    try {
        auto* store = static_cast<SharedIndexBufferStore*>(clientData);
        if (!store || !caller) return;
        std::lock_guard<std::mutex> lock(store->deadMutex);
        store->deadWindows.push_back(static_cast<void*>(caller));
    }
    catch (...) {
        // 销毁通知只影响额度回收，失败时保留既有条目。
    }
}

// 为持有缓存条目的窗口注册独立销毁节点：生命周期与当前是否仍有等值面
// mapper 无关。返回 false 表示节点未建立，调用方必须中止本次缓存发布。
bool EnsureWindowWatch(
    SharedIndexBufferStore& store,
    vtkOpenGLRenderWindow* window) noexcept
{
    if (!window) return false;
    for (const auto& watch : store.watches) {
        if (watch.window == static_cast<void*>(window)) return true;
    }
    try {
        auto callback = vtkSmartPointer<vtkCallbackCommand>::New();
        callback->SetClientData(&store);
        callback->SetCallback(OnWindowDeleteEvent);
        store.watches.push_back(SharedIndexBufferStore::WindowWatch{});
        auto& watch = store.watches.back();
        watch.window = static_cast<void*>(window);
        watch.callback = std::move(callback);
        const unsigned long tag = window->AddObserver(
            vtkCommand::DeleteEvent, watch.callback.GetPointer());
        if (tag == 0) {
            // 未注册成功：不留 tag=0 占位（删除回调对象后失败闭合）。
            store.watches.pop_back();
            return false;
        }
        watch.tag = tag;
        return true;
    }
    catch (...) {
        // 注册状态不确定时保留回调对象（绝不让窗口持有已析构回调），但清除
        // 地址占位以允许后续重试；本次发布按失败闭合处理。
        if (!store.watches.empty()) {
            auto& watch = store.watches.back();
            if (watch.window == static_cast<void*>(window) && watch.tag == 0) {
                watch.window = nullptr;
            }
        }
        return false;
    }
}

void RetireSharedIndexEntry(
    SharedIndexBufferStore& store,
    std::unique_ptr<SharedIndexBufferEntry> entry) noexcept;

// owner 线程维护点：领取跨线程的窗口销毁通知，标记条目，并把无引用的
// 销毁窗条目退役。DeleteEvent 不保证共享组内 GL 资源已释放，因此这里
// 不清 GL、也不退还预算（fail-closed）：退役字节/条数继续占用 4 条/
// 512 MiB 配额，只有真正在可证 current 上下文释放的条目才离开预算表。
void CollectDeadWindowEntries(SharedIndexBufferStore& store) noexcept
{
    std::vector<void*> deadWindows;
    try {
        std::lock_guard<std::mutex> lock(store.deadMutex);
        if (!store.deadWindows.empty()) {
            deadWindows.swap(store.deadWindows);
        }
    }
    catch (...) {
        return;
    }
    if (!deadWindows.empty()) {
        // 窗口地址只按值比较；即使地址被新窗口复用，销毁标记也不会再匹配。
        for (const auto& entry : store.entries) {
            for (void* window : deadWindows) {
                if (static_cast<void*>(entry->window) == window) {
                    entry->windowDestroyed = true;
                    entry->windowInvalidated = true;
                    break;
                }
            }
        }
        // 已销毁窗口的观察者由 VTK 在 DeleteEvent 后清理；这里只解除
        // 监视表占位，允许同地址的新窗口重新注册自己的销毁节点。
        for (auto& watch : store.watches) {
            if (watch.window == nullptr) continue;
            for (void* window : deadWindows) {
                if (watch.window == window) {
                    watch.window = nullptr;
                    break;
                }
            }
        }
    }
    for (auto it = store.entries.begin(); it != store.entries.end();) {
        SharedIndexBufferEntry* entry = it->get();
        if (entry->windowDestroyed && entry->mapperRefs == 0) {
            std::unique_ptr<SharedIndexBufferEntry> owned = std::move(*it);
            it = store.entries.erase(it);
            RetireSharedIndexEntry(store, std::move(owned));
            continue;
        }
        ++it;
    }
}

// BuildIBO 内部归还共享指针时不应再置位“下一帧强制重建”：
// 该次 BuildIBO 正在重建索引，额外的一次整体重建纯属浪费。
struct ScopedBoolFlag final {
    bool& value;
    explicit ScopedBoolFlag(bool& flag) noexcept : value(flag) { value = true; }
    ~ScopedBoolFlag() { value = false; }
    ScopedBoolFlag(const ScopedBoolFlag&) = delete;
    ScopedBoolFlag& operator=(const ScopedBoolFlag&) = delete;
};

constexpr std::size_t kMaxSharedIndexEntries = 4;
constexpr std::size_t kMaxSharedIndexBytes =
    static_cast<std::size_t>(512) * 1024 * 1024;

std::size_t GetActiveSharedIndexBytes(
    const SharedIndexBufferStore& store) noexcept
{
    std::size_t total = 0;
    for (const auto& entry : store.entries) total += entry->bytes;
    return total;
}

// 无法确认上下文：只移出活动表并计入退役预算，不做任何 GL 调用。
void RetireSharedIndexEntry(
    SharedIndexBufferStore& store,
    std::unique_ptr<SharedIndexBufferEntry> entry) noexcept
{
    if (!entry) return;
    SharedIndexBufferEntry* raw = entry.release();
    store.retiredBytes += raw->bytes;
    ++store.retiredCount;
    try {
        store.retired.push_back(raw);
    }
    catch (...) {
        // 已计入预算；包装对象故意泄漏，绝不在此上下文析构 GL。
    }
}

// 上下文已确认 current：显式释放 GL 后析构包装；释放异常时转退役。
void ReleaseOrRetireSharedIndexEntry(
    SharedIndexBufferStore& store,
    std::unique_ptr<SharedIndexBufferEntry> entry) noexcept
{
    if (!entry) return;
    if (entry->buffer) {
        try {
            entry->buffer->ReleaseGraphicsResources();
            entry->buffer = nullptr;
        }
        catch (...) {
            RetireSharedIndexEntry(store, std::move(entry));
            return;
        }
    }
    entry.reset(); // 已释放或无 GL 对象；此处析构不再触发 GL。
}

void RetireInvalidatedSharedIndexEntries(
    SharedIndexBufferStore& store) noexcept
{
    for (auto it = store.entries.begin(); it != store.entries.end();) {
        SharedIndexBufferEntry* entry = it->get();
        if (entry->windowDestroyed
            || !entry->windowInvalidated || entry->mapperRefs != 0) {
            ++it;
            continue;
        }
        std::unique_ptr<SharedIndexBufferEntry> owned = std::move(*it);
        it = store.entries.erase(it);
        RetireSharedIndexEntry(store, std::move(owned));
    }
}

void RetireStaleSharedIndexEntries(
    SharedIndexBufferStore& store,
    vtkOpenGLRenderWindow* window,
    const vtkMTimeType contextCreationTime) noexcept
{
    for (auto it = store.entries.begin(); it != store.entries.end();) {
        SharedIndexBufferEntry* entry = it->get();
        if (entry->windowDestroyed) { ++it; continue; }
        if (entry->window != window) { ++it; continue; }
        if (entry->contextCreationTime == contextCreationTime) {
            ++it;
            continue;
        }
        if (entry->mapperRefs != 0) { ++it; continue; }
        std::unique_ptr<SharedIndexBufferEntry> owned = std::move(*it);
        it = store.entries.erase(it);
        RetireSharedIndexEntry(store, std::move(owned));
    }
}

SharedIndexBufferEntry* FindSharedIndexBuffer(
    SharedIndexBufferStore& store,
    vtkOpenGLRenderWindow* window,
    const vtkMTimeType contextCreationTime,
    const std::shared_ptr<const IsoSurfaceProduct>& product,
    const std::size_t indexCount)
{
    CollectDeadWindowEntries(store);
    for (const auto& entry : store.entries) {
        if (entry->window == window
            && entry->contextCreationTime == contextCreationTime
            && !entry->windowInvalidated && !entry->windowDestroyed
            && entry->product.lock() == product
            && entry->indexCount == indexCount
            && entry->buffer && entry->buffer->IsReady()
            && entry->buffer->GetHandle() != 0) {
            return entry.get();
        }
    }
    return nullptr;
}

// 上传前先判预算与可回收空间：只回收同窗口同代无引用的旧条目；
// 空间不足直接回退原生上传，绝不做“先大上传再失败回退”。
bool EnsureSharedIndexAdmission(
    SharedIndexBufferStore& store,
    vtkOpenGLRenderWindow* window,
    const vtkMTimeType contextCreationTime,
    const std::size_t bytes) noexcept
{
    CollectDeadWindowEntries(store);
    if (bytes == 0 || bytes > kMaxSharedIndexBytes) return false;
    const auto hasRoom = [&] {
        return store.entries.size() + store.retiredCount + 1
                <= kMaxSharedIndexEntries
            && store.retiredBytes + GetActiveSharedIndexBytes(store) + bytes
                <= kMaxSharedIndexBytes;
    };
    if (hasRoom()) return true;
    for (auto it = store.entries.begin(); it != store.entries.end();) {
        SharedIndexBufferEntry* entry = it->get();
        if (!entry->windowDestroyed
            && entry->window == window
            && entry->contextCreationTime == contextCreationTime
            && entry->mapperRefs == 0) {
            const bool canReleaseNow =
                mvvcvtk_share_detail::IsWindowContextCurrent(window);
            std::unique_ptr<SharedIndexBufferEntry> owned = std::move(*it);
            it = store.entries.erase(it);
            if (canReleaseNow) {
                ReleaseOrRetireSharedIndexEntry(store, std::move(owned));
            }
            else {
                RetireSharedIndexEntry(store, std::move(owned));
            }
            if (hasRoom()) return true;
            continue;
        }
        ++it;
    }
    return hasRoom();
}

bool AddSharedIndexBuffer(
    SharedIndexBufferStore& store,
    vtkOpenGLRenderWindow* window,
    const vtkMTimeType contextCreationTime,
    const std::shared_ptr<const IsoSurfaceProduct>& product,
    const std::shared_ptr<const std::vector<unsigned int>>& values,
    vtkSmartPointer<vtkOpenGLIndexBufferObject> buffer) noexcept
{
    if (!window || !product || !values || values->empty() || !buffer) {
        return false;
    }
    // 缓存条目一旦建立，就必须能独立感知该窗口的销毁（不依赖等值面 mapper）。
    // 节点注册失败时按 fail-closed 中止发布：buffer 仍归调用方，由调用方
    // 清理临时缓冲并回退原生上传。
    if (!EnsureWindowWatch(store, window)) return false;
    try {
        auto entry = std::make_unique<SharedIndexBufferEntry>();
        entry->window = window;
        entry->contextCreationTime = contextCreationTime;
        entry->product = product;
        entry->indexCount = values->size();
        entry->bytes = values->size() * sizeof(unsigned int);
        entry->buffer = std::move(buffer);
        store.entries.push_back(std::move(entry));
        return true;
    }
    catch (...) {
        return false;
    }
}

} // namespace

namespace mvvcvtk_share_detail {

bool IsWindowContextCurrent(vtkOpenGLRenderWindow* window) noexcept
{
    if (!window) return false;
    try {
        if (auto* generic =
                vtkGenericOpenGLRenderWindow::SafeDownCast(window)) {
            // Generic(Qt) 窗口的 IsCurrent() 把 &CurrentStatus 交给
            // WindowIsCurrentEvent 观察者刷新后原样返回，本身不查询驱动。
            // 不能依赖 HasObserver：VTK 的 HasObserver(event) 对
            // vtkCommand::AnyEvent 旁听者同样返回 true。这里先把状态置
            // false，只有本次事件中宿主回调（QVTK 适配器）主动写回 true
            // 才判 current；无答复/旁听/观察者已被移除一律保持 false
            // （fail-closed）。
            generic->SetIsCurrent(false);
            return generic->IsCurrent();
        }
        // 原生窗口（如 vtkWin32OpenGLRenderWindow）直接与驱动当前上下文比较。
        return window->IsCurrent();
    }
    catch (...) {
        return false;
    }
}

void InvalidateWindowForContext(
    vtkOpenGLRenderWindow* window, const bool isContextCurrent) noexcept
{
    if (!window) return;
    try {
        // 只有与当前代际匹配的条目才可能在 current 上下文释放；
        // 旧代际（窗口重建/换绑）一律只退役，绝不在新上下文调用 GL。
        const vtkMTimeType contextCreationTime =
            window->GetContextCreationTime();
        auto& store = GetSharedIndexBufferStore();
        CollectDeadWindowEntries(store);
        for (auto it = store.entries.begin(); it != store.entries.end();) {
            SharedIndexBufferEntry* entry = it->get();
            if (entry->windowDestroyed) { ++it; continue; }
            if (entry->window != window) { ++it; continue; }
            if (entry->mapperRefs > 0) {
                entry->windowInvalidated = true;
                ++it;
                continue;
            }
            const bool canReleaseNow = isContextCurrent
                && entry->contextCreationTime == contextCreationTime;
            std::unique_ptr<SharedIndexBufferEntry> owned = std::move(*it);
            it = store.entries.erase(it);
            if (canReleaseNow) {
                ReleaseOrRetireSharedIndexEntry(store, std::move(owned));
            }
            else {
                RetireSharedIndexEntry(store, std::move(owned));
            }
        }
    }
    catch (...) {
        // 内部接口不得抛出；最坏保留已计入预算的退役项。
    }
}

} // namespace mvvcvtk_share_detail

class IsoSurfaceStrategy::Mapper final : public vtkOpenGLPolyDataMapper {
public:
    static Mapper* New();
    vtkTypeMacro(Mapper, vtkOpenGLPolyDataMapper);

    ~Mapper() override
    {
        RestoreSharedIndexObject();
        ResetSharedUpload();
    }

    void SetEffectBinding(RenderEffectBinding* binding) { m_binding = binding; }
    void SetSharedUploadContext(std::shared_ptr<SharedUploadContext> context)
    {
        m_uploadContext = std::move(context);
    }
    void SetPreparedProduct(std::shared_ptr<const IsoSurfaceProduct> product)
    {
        if (m_preparedProduct == product) return;
        // 产品变更后旧共享索引不再对应当前几何；只归还指针，不做 GL 调用
        // （本函数可能不在渲染/上下文当前时执行）。
        RestoreSharedIndexObject();
        m_preparedProduct = std::move(product);
        m_uploadedProduct.reset();
        m_uploadedIndexCount = 0;
        if (!m_preparedProduct) {
            // 切换到无索引的快照/非等值面几何：丢弃尚未投递的旧产品，
            // 避免重投把旧索引重新绑定到新几何上。
            m_queuedProduct.reset();
            m_preparedUpload.reset();
        }
        // 几何内容变化由稳定输入对象的 MTime 驱动 VBO 更新；不在这里
        // Modified()，否则会触发 UpdateShaders 的无谓重建。
    }
    // 提交路径调用；返回 true 表示该产品由共享上传接管（已排队或已提交），
    // 调用方不要再依赖 VTK 主线程上传。返回 false 时该提交走原有路径。
    bool QueueSharedUpload(std::shared_ptr<const IsoSurfaceProduct> product)
    {
        if (!m_uploadContext || m_fallback) return false;
        if (!m_customInitialized) return false;
        bool isAvailable = false;
        try {
            isAvailable = m_uploadContext->IsAvailable();
        }
        catch (...) {
            MarkFallback("IsAvailable threw");
            return false;
        }
        if (!isAvailable) {
            MarkFallback("context unavailable");
            return false;
        }
        // 同一产品已在等待队列重投：保留已备好的上传与索引视图，
        // 重复提交不应把它替换掉后重新装配。
        if (m_preparedUpload && m_preparedUpload->product == product) {
            return true;
        }
        // 新提交取代尚未成功投递的旧 prepared；旧的索引视图随之释放。
        m_preparedUpload.reset();
        m_queuedProduct = std::move(product);
        return true;
    }
    void RenderPiece(vtkRenderer* renderer, vtkActor* actor) override
    {
        auto* decomp = Primary3dDecomp::Current;
        if (decomp) {
            ++decomp->renderPieceCalls;
            const auto product = m_preparedProduct;
            vtkPolyData* geometry = product && product->surface
                ? product->surface.GetPointer()
                : vtkPolyData::SafeDownCast(this->GetInputDataObject(0, 0));
            if (geometry) {
                decomp->polyCount = geometry->GetNumberOfPolys();
                decomp->pointCount = geometry->GetNumberOfPoints();
            }
        }
        CheckSharedUploadContext(renderer);
        // 上下文重建或窗口变化后，旧共享索引立即归还；只改指针，不做 GL 调用。
        if (m_sharedIndex) {
            auto* window = renderer && renderer->GetRenderWindow()
                ? vtkOpenGLRenderWindow::SafeDownCast(
                    renderer->GetRenderWindow())
                : nullptr;
            if (!window
                || m_sharedIndex->window != window
                || m_sharedIndex->windowInvalidated
                || m_sharedIndex->windowDestroyed
                || m_sharedIndex->contextCreationTime
                    != window->GetContextCreationTime()) {
                RestoreSharedIndexObject();
            }
        }
        ProcessSharedUploads();
        if (m_binding) {
            (void)m_binding->OnRenderStart(renderer);
        }
        const auto decompRenderStart = decomp ? Primary3dDecomp::NowUs() : 0;
        this->Superclass::RenderPiece(renderer, actor);
        if (decomp) decomp->renderPieceSumUs += Primary3dDecomp::NowUs() - decompRenderStart;
        if (!m_customInitialized && !m_fallback) {
            const auto decompInitStart = decomp ? Primary3dDecomp::NowUs() : 0;
            InitializeSharedUpload(renderer);
            if (decomp) decomp->initSharedUs += Primary3dDecomp::NowUs() - decompInitStart;
        }
        if (m_binding) {
            (void)m_binding->OnRenderStop();
        }
    }
    void ReleaseGraphicsResources(vtkWindow* window) override
    {
        // 先把 VTK 自己的 IBO 指针归还给基类，共享缓冲由登记表持有，
        // 不随本 mapper 的上下文释放而销毁。
        RestoreSharedIndexObject();
        // 上下文释放前有界等待在途 fence；超时则保留真正在途的那一组
        // （targetSet，可能是 A 组）直到析构，避免后台线程仍在写时主线程
        // 先释放同名 buffer。移动前必须先把 helper 的 IBO 裸指针归还
        // VTK 的 A 组，否则 Reset 找不到自有索引对象，基类会 Delete 仍在
        // 使用的裸指针。
        const int inFlightSet = m_pending ? m_pending->targetSet : -1;
        if (!WaitPendingFence(100)) {
            RestoreNativeIndexPointer();
            OrphanTargetSet(inFlightSet);
        }
        ResetSharedUpload();
        this->Superclass::ReleaseGraphicsResources(window);
        // 这里不再做整窗失效：VTK 的 renderer 换绑（RemoveRenderer）与窗口
        // 自身资源释放共用同一条 prop 释放链，mapper 级无法区分，硬传
        // “current”既可能无上下文执行 GL，也会把单个 renderer 换绑误判成
        // 整窗销毁。整窗释放改由两条独立路径承担：视图销毁时
        // AbstractViewContext 仅在可证明 current 时失效；窗口对象销毁由
        // 缓存自己注册的 DeleteEvent 节点标记（不调 GL）。
    }

protected:
    bool GetNeedToRebuildBufferObjects(
        vtkRenderer* renderer, vtkActor* actor) override
    {
        // 共享上传接管后，VTK 不再从输入数组重建/上传 VBO/IBO；
        // 几何更新由后台 fence 完成后再在主线程切换缓冲。
        if (m_customInitialized && !m_fallback) return false;
        const bool needsRebuild =
            this->Superclass::GetNeedToRebuildBufferObjects(
                renderer, actor);
        if (m_forceRebuildBufferObjects) {
            // 共享 IBO 归还后，原生 IBO 可能为空、属于旧上下文或仍保留
            // 旧几何索引；而 VTK 的 MTime 判据可能认为“无需重建”。
            // 这里只清索引构建状态并要求本次重建：下一帧必走 BuildIBO，
            // 不改 VBO 时间戳、不调 Modified，避免每帧整体/着色器重建。
            this->IBOBuildState.Clear();
            return true;
        }
        return needsRebuild;
    }
    void BuildBufferObjects(vtkRenderer* renderer, vtkActor* actor) override
    {
        auto* decomp = Primary3dDecomp::Current;
        if (decomp && (decomp->buildObjectsDepth > 0 || decomp->renderPieceCalls == 0)) decomp->nestingConflict = true;
        struct BuildDepthGuard final {
            Primary3dDecomp::Frame* frame;
            explicit BuildDepthGuard(Primary3dDecomp::Frame* value) : frame(value) { if (frame) ++frame->buildObjectsDepth; }
            ~BuildDepthGuard() { if (frame) --frame->buildObjectsDepth; }
        } buildDepth(decomp);
        const auto decompStart = decomp ? Primary3dDecomp::NowUs() : 0;
        const bool insideShaders = decomp && decomp->shaderDepth > 0;
        this->Superclass::BuildBufferObjects(renderer, actor);
        if (decomp) {
            const auto elapsed = Primary3dDecomp::NowUs() - decompStart;
            decomp->buildObjectsInclUs += elapsed;
            if (insideShaders) decomp->overlapBuildInShadersUs += elapsed;
        }
    }
    void UpdateShaders(
        vtkOpenGLHelper& cellBO,
        vtkRenderer* renderer,
        vtkActor* actor) override
    {
        auto* decomp = Primary3dDecomp::Current;
        if (decomp && (decomp->buildObjectsDepth > 0 || decomp->shaderDepth > 0 || decomp->renderPieceCalls == 0)) decomp->nestingConflict = true;
        struct ShaderDepthGuard final {
            Primary3dDecomp::Frame* frame;
            explicit ShaderDepthGuard(Primary3dDecomp::Frame* value) : frame(value) { if (frame) ++frame->shaderDepth; }
            ~ShaderDepthGuard() { if (frame) --frame->shaderDepth; }
        } shaderDepth(decomp);
        const auto decompStart = decomp ? Primary3dDecomp::NowUs() : 0;
        this->Superclass::UpdateShaders(cellBO, renderer, actor);
        if (decomp) decomp->shadersInclUs += Primary3dDecomp::NowUs() - decompStart;
        // 着色器重建会按 VTK 的 VBO 组重新装配 VAO；若当前显示的是
        // 共享上传接管的那一组（A 或 B），必须在同一次绘制前重新绑定。
        if (m_customInitialized && !m_fallback) {
            BindUploadSet(cellBO, m_activeSet);
        }
    }
    void BuildIBO(vtkRenderer* renderer, vtkActor* actor, vtkPolyData* surface) override
    {
        auto* decomp = Primary3dDecomp::Current;
        struct IboTimer final {
            Primary3dDecomp::Frame* frame;
            std::uint64_t start = 0;
            bool prepared = false;
            bool fallback = false;
            bool exceptionSeen = false;
            IboTimer(Primary3dDecomp::Frame* value, std::uint64_t startUs) : frame(value), start(startUs) {}
            ~IboTimer() {
                if (!frame) return;
                const auto elapsed = Primary3dDecomp::NowUs() - start;
                frame->buildIboInclUs += elapsed;
                if (exceptionSeen) {
                    frame->exceptionSeen = true;
                    frame->predicateBits |= 1u << 11;
                }
                if (fallback) {
                    frame->buildIboFallbackUs += elapsed;
                    frame->superFallbackExecuted = true;
                    ++frame->superFallback;
                } else if (prepared) {
                    frame->buildIboPreparedUs += elapsed;
                }
            }
        } iboTimer(decomp, decomp ? Primary3dDecomp::NowUs() : 0);
        // 已进入真正的索引重建：一次性强制标志到此消费完毕。
        m_forceRebuildBufferObjects = false;
        // BuildIBO 内部归还共享指针时属于正常换绑，不再重复要求下一帧重建。
        const ScopedBoolFlag buildingIndexBuffer(m_isBuildingIndexBuffer);
        auto* context = vtkOpenGLRenderWindow::SafeDownCast(renderer->GetRenderWindow());
        auto* property = actor->GetProperty();
        const auto product = m_preparedProduct;
        // 显示输入是稳定的浅拷贝对象，不能用 surface 指针判断产品身份；
        // m_preparedProduct 与拷贝到显示对象的数组在同一提交路径更新，
        // 索引时间按产品源表面校验。
        const bool isPrepared = product && context && product->surface
            && product->triangleIndicesTime != 0
            && product->triangleIndicesTime == product->surface->GetMeshMTime()
            && property->GetRepresentation() == VTK_SURFACE
            && !property->GetEdgeVisibility() && !property->GetVertexVisibility()
            && !renderer->GetSelector()
            && surface->GetNumberOfVerts() == 0 && surface->GetNumberOfLines() == 0
            && surface->GetNumberOfStrips() == 0;
        if (decomp) {
            std::uint32_t bits = 0;
            if (!product) bits |= 1u << 0;
            if (!product || !product->surface) bits |= 1u << 1;
            if (!context) bits |= 1u << 2;
            if (product && product->triangleIndicesTime == 0) bits |= 1u << 3;
            if (product && product->surface && product->triangleIndicesTime != product->surface->GetMeshMTime()) bits |= 1u << 4;
            if (property->GetRepresentation() != VTK_SURFACE) bits |= 1u << 5;
            if (property->GetEdgeVisibility()) bits |= 1u << 6;
            if (property->GetVertexVisibility()) bits |= 1u << 7;
            if (renderer->GetSelector()) bits |= 1u << 8;
            if (surface->GetNumberOfVerts() != 0 || surface->GetNumberOfLines() != 0 || surface->GetNumberOfStrips() != 0) bits |= 1u << 9;
            if (product && product->surface) {
                decomp->polyCount = product->surface->GetNumberOfPolys();
                decomp->pointCount = product->surface->GetNumberOfPoints();
            }
            decomp->predicateBits |= bits;
        }
        if (isPrepared) {
            try {
                auto* indices = this->Primitives[PrimitiveTris].IBO;
                bool hasUpload = m_uploadedProduct.lock() == product
                    && m_uploadedContext == context
                    && m_uploadedContextTime == context->GetContextCreationTime()
                    && indices->IndexCount == m_uploadedIndexCount
                    && (m_uploadedIndexCount == 0 || (indices->IsReady() && indices->GetHandle() != 0));
                if (decomp && hasUpload) ++decomp->cached;
                if (decomp && product && m_uploadedProduct.lock() == product
                    && (m_uploadedContext != context || m_uploadedContextTime != context->GetContextCreationTime()))
                    decomp->contextChanged = true;
                // 已绑定的旧共享条目不再对应当前产品时，先归还 VTK 自己的 IBO。
                if (!hasUpload && m_sharedIndex) {
                    RestoreSharedIndexObject();
                    indices = this->Primitives[PrimitiveTris].IBO;
                }
                auto values = hasUpload || !product->triangleIndices
                    ? std::shared_ptr<const std::vector<unsigned int>>{}
                    : product->triangleIndices->TakeIndices();
                if (decomp && !hasUpload && product->triangleIndices && !values)
                    decomp->indicesTakeUnknown = true;
                // 跨阶段只读共享：Load 与 Activate 命中同一产品缓存时拿到同一
                // 产品对象，第二个 mapper 首帧直接换绑已上传的索引缓冲，不再
                // 对同一几何二次 Upload。仅在产品、上下文与索引数一致时生效；
                // 注入了共享上传 provider 时保持原路径不动。
                if (!hasUpload && values && !values->empty()
                    && !m_uploadContext) {
                    const auto contextTime = context->GetContextCreationTime();
                    auto& store = GetSharedIndexBufferStore();
                    RetireInvalidatedSharedIndexEntries(store);
                    RetireStaleSharedIndexEntries(store, context, contextTime);
                    if (auto* shared = FindSharedIndexBuffer(
                            store, context, contextTime, product,
                            values->size())) {
                        RestoreSharedIndexObject();
                        m_nativeIndexObject =
                            this->Primitives[PrimitiveTris].IBO;
                        this->Primitives[PrimitiveTris].IBO =
                            shared->buffer.Get();
                        m_sharedIndex = shared;
                        ++shared->mapperRefs;
                        m_uploadedIndexCount = values->size();
                        hasUpload = true;
                        // 共享命中：本次没有上传，索引来自已上传缓存。
                        if (decomp) ++decomp->cached;
                    }
                    else {
                        const std::size_t indexBytes =
                            values->size() * sizeof(unsigned int);
                        // 先判预算与可回收空间，再创建/上传；不满足直接回退
                        // 原生上传，避免同一网格先大上传再失败重传。
                        if (EnsureSharedIndexAdmission(
                                store, context, contextTime, indexBytes)) {
                            // 清掉更早的 GL 错误，避免归因到本次上传。
                            for (int index = 0; index < 8
                                && glGetError() != GL_NO_ERROR; ++index) {
                            }
                            auto fresh = vtkSmartPointer<
                                vtkOpenGLIndexBufferObject>::New();
                            const bool isUploaded = fresh->GenerateBuffer(
                                    vtkOpenGLBufferObject::ElementArrayBuffer)
                                && fresh->Upload(*values,
                                    vtkOpenGLIndexBufferObject::ElementArrayBuffer)
                                && fresh->GetHandle() != 0
                                && fresh->IsReady()
                                && fresh->GetSize() >= indexBytes
                                && glGetError() == GL_NO_ERROR;
                            if (isUploaded
                                && AddSharedIndexBuffer(
                                    store, context, contextTime, product,
                                    values, fresh)) {
                                auto* entry = store.entries.back().get();
                                RestoreSharedIndexObject();
                                m_nativeIndexObject =
                                    this->Primitives[PrimitiveTris].IBO;
                                this->Primitives[PrimitiveTris].IBO =
                                    entry->buffer.Get();
                                m_sharedIndex = entry;
                                ++entry->mapperRefs;
                                m_uploadedIndexCount = values->size();
                                hasUpload = true;
                                // 新建共享条目：本次完成了真实上传。
                                if (decomp) ++decomp->uploadedNow;
                            }
                            else {
                                // 预算内失败或真实 GL 错误：只清本次临时对象，
                                // 下面回退原生上传；绝不把无效分配放入登记表。
                                fresh->ReleaseGraphicsResources();
                                for (int index = 0; index < 8
                                    && glGetError() != GL_NO_ERROR; ++index) {
                                }
                            }
                        }
                    }
                }
                if (!hasUpload && values && values->empty()) {
                    m_uploadedIndexCount = 0;
                    hasUpload = true;
                    if (decomp) ++decomp->emptySuccess;
                }
                if (!hasUpload && values && !values->empty()) {
                    // 共享不可用或未命中：沿用 VTK 自己的 IBO 主线程上传。
                    indices = this->Primitives[PrimitiveTris].IBO;
                    if (indices->Upload(*values,
                            vtkOpenGLIndexBufferObject::ElementArrayBuffer)) {
                        m_uploadedIndexCount = values->size();
                        hasUpload = true;
                        if (decomp) ++decomp->uploadedNow;
                    }
                    else if (decomp) {
                        decomp->predicateBits |= 1u << 10;
                    }
                }
                if (hasUpload) {
                    indices = this->Primitives[PrimitiveTris].IBO;
                    if (indices) indices->IndexCount = m_uploadedIndexCount;
                    // 此窄路径只有三角面；其他表示和辅助图元交还原 BuildIBO。
                    for (int primitive = PrimitiveStart; primitive < PrimitiveEnd; ++primitive)
                        if (primitive != PrimitiveTris) this->Primitives[primitive].IBO->IndexCount = 0;
                    this->EdgeValues.clear();
                    this->IBOBuildState.Clear();
                    m_uploadedProduct = product;
                    m_uploadedContext = context;
                    m_uploadedContextTime = context->GetContextCreationTime();
                    m_isUsingPreparedIndices = true;
                    iboTimer.prepared = true;
                    return;
                }
            }
            catch (...) {
                iboTimer.exceptionSeen = true;
                // 缓存或上传只是优化；恢复 VTK 原有装配/上传及错误处理。
                this->IBOBuildState.Clear();
            }
        }
        // 离开共享路径前必须把 VTK 自己的 IBO 指针归还给基类，避免基类
        // 释放/改写由登记表持有的共享缓冲。
        RestoreSharedIndexObject();
        if (m_isUsingPreparedIndices) this->IBOBuildState.Clear();
        m_isUsingPreparedIndices = false;
        m_uploadedProduct.reset();
        iboTimer.fallback = true;
        this->Superclass::BuildIBO(renderer, actor, surface);
    }

private:
    struct BufferSet final {
        std::uint32_t vertex = 0;
        std::uint32_t normal = 0;
        std::uint32_t index = 0;
        std::size_t vertexCapacity = 0;
        std::size_t normalCapacity = 0;
        std::size_t indexCapacity = 0;
        vtkOpenGLVertexBufferObject* vertexObject = nullptr;
        vtkOpenGLVertexBufferObject* normalObject = nullptr;
        vtkOpenGLIndexBufferObject* indexObject = nullptr;
        vtkSmartPointer<IsoSurfaceUploadVbo> ownedVertex;
        vtkSmartPointer<IsoSurfaceUploadVbo> ownedNormal;
        vtkSmartPointer<vtkOpenGLIndexBufferObject> ownedIndex;
    };
    struct PendingUpload final {
        std::shared_ptr<SharedUploadContext::Fence> fence;
        std::shared_ptr<const IsoSurfaceProduct> product;
        std::size_t indexCount = 0;
        int targetSet = 0;
        std::chrono::steady_clock::time_point start;
    };
    // 队列满时已备好的上传：上传描述持有索引共享视图，保留到提交成功或
    // 明确回退；重投不重新取得缓冲，也不改变缓存常驻内容。
    struct PreparedUpload final {
        std::shared_ptr<const IsoSurfaceProduct> product;
        std::vector<SharedUploadContext::BufferUpload> uploads;
        std::size_t indexCount = 0;
        int targetSet = 0;
    };
    enum class UploadResult {
        Submitted,
        Retry,
        Native,
    };

    static void ReleaseIndexResources(BufferSet& set)
    {
        if (set.ownedIndex) {
            set.ownedIndex->ReleaseGraphicsResources();
        }
        set.ownedIndex = nullptr;
        set.indexObject = nullptr;
    }

    void ResetSharedUpload()
    {
        RestoreSharedIndexObject();
        // helper 的 IBO 是裸指针且只在 ReleaseGraphicsResources/析构时 Delete；
        // 在交给基类前先把指针换回 VTK 自己的 A 组，避免双重释放。
        auto& ibo = this->Primitives[PrimitiveTris].IBO;
        for (const auto& set : m_sets) {
            if (set.ownedIndex && ibo == set.ownedIndex.Get()) {
                ibo = m_aIndex;
                break;
            }
        }
        m_pending.reset();
        m_preparedUpload.reset();
        m_queuedProduct.reset();
        for (auto& set : m_sets) {
            ReleaseIndexResources(set);
            set = BufferSet{};
        }
        m_aIndex = nullptr;
        m_customInitialized = false;
        m_activeSet = 0;
        m_pendingFrames = 0;
        // 缓冲已随上下文释放，旧的“已上传产品”状态不再成立。
        m_uploadedProduct.reset();
        m_uploadedIndexCount = 0;
        m_isUsingPreparedIndices = false;
        // 保留 m_uploadContextIdentity/CreationTime：资源释放可能来自上下文
        // 重建，下一次 RenderPiece 必须据此识别变化并永久回退，而不是把
        // 旧 provider 重新挂到新窗口上继续提交。
    }

    void MarkFallback(const char* reason)
    {
        (void)reason;
        RestoreSharedIndexObject();
        if (m_fallback) return;
        // 进入永久回退前有界等待在途 fence；超时说明后台可能仍在写目标组，
        // 该组必须保留到析构，不能随策略状态一起释放。
        const int inFlightSet = m_pending ? m_pending->targetSet : -1;
        const bool isDrained = WaitPendingFence(100);
        m_fallback = true;
        RestoreNativeIndexPointer();
        // 共享上传期间 VTK 自己的 VBO/IBO 未维护：回退后必须强制重建。
        m_forceRebuildBufferObjects = true;
        if (!isDrained) OrphanTargetSet(inFlightSet);
        m_customInitialized = false;
        m_pending.reset();
        m_pendingFrames = 0;
        m_preparedUpload.reset();
        m_queuedProduct.reset();
    }

    bool WaitPendingFence(int timeoutMs)
    {
        if (!m_pending || !m_pending->fence) return true;
        try {
            return m_pending->fence->Wait(timeoutMs);
        }
        catch (...) {
            return false;
        }
    }

    // 渲染窗口/上下文被重绑或重建：旧 A 组随旧上下文失效，在途目标组可能仍有
    // 后台写入。此处只做有界等待并永久回退，不再复用旧缓冲；若等待超时，
    // 目标组对象保留到策略析构，避免后台写入已被释放的 buffer 名称。
    // 注意：上下文一旦重建，该 mapper 就永久回退；要恢复共享上传必须重建
    // 策略（新 mapper）并由宿主重新注入 provider。
    void CheckSharedUploadContext(vtkRenderer* renderer)
    {
        // 只按已建立的上下文身份判断：m_customInitialized 可能已被
        // ReleaseGraphicsResources 复位，但身份仍记录着旧窗口，必须继续
        // 检测窗口/上下文变化并永久回退。
        if (m_fallback || !m_uploadContextIdentity) return;
        auto* window = renderer
            ? vtkOpenGLRenderWindow::SafeDownCast(renderer->GetRenderWindow())
            : nullptr;
        if (!window || window != m_uploadContextIdentity
            || window->GetContextCreationTime()
                != m_uploadContextCreationTime) {
            AbandonSharedUpload("render context changed");
        }
    }

    void AbandonSharedUpload(const char* reason)
    {
        (void)reason;
        RestoreSharedIndexObject();
        const int inFlightSet = m_pending ? m_pending->targetSet : -1;
        const bool isDrained = WaitPendingFence(100);
        m_fallback = true;
        RestoreNativeIndexPointer();
        // 上下文已变化：VTK 自有缓冲属于旧上下文，下一帧必须重建。
        m_forceRebuildBufferObjects = true;
        m_aIndex = nullptr;
        // 超时未能排空时只保留在途目标组；另一组没有后台写入，可立即释放。
        if (!isDrained) OrphanTargetSet(inFlightSet);
        m_sets[0] = BufferSet{};
        m_sets[1] = BufferSet{};
        m_customInitialized = false;
        m_pending.reset();
        m_pendingFrames = 0;
        m_preparedUpload.reset();
        m_queuedProduct.reset();
        m_uploadContextIdentity = nullptr;
        m_uploadContextCreationTime = 0;
    }

    // 归还 VTK 自己的 IBO 指针并释放本 mapper 对共享条目的引用。
    // 条目仍由当前 owner 线程的登记表持有；这里只改指针、不触发 GL。
    void RestoreSharedIndexObject()
    {
        if (!m_sharedIndex) return;
        SharedIndexBufferEntry* entry = m_sharedIndex;
        m_sharedIndex = nullptr;
        if (m_nativeIndexObject) {
            this->Primitives[PrimitiveTris].IBO = m_nativeIndexObject;
        }
        m_nativeIndexObject = nullptr;
        if (entry->mapperRefs > 0) --entry->mapperRefs;
        // 已上传产品/索引数是 VTK “无需重建”判据的一部分：共享 IBO 一旦
        // 归还，原生 IBO 的内容不再对应当前产品，必须同步失效，否则下一帧
        // 可能以“已上传”跳过后使用空/旧原生索引绘制。
        m_uploadedProduct.reset();
        m_uploadedIndexCount = 0;
        if (!m_isBuildingIndexBuffer) {
            // BuildIBO 之外的归还（窗口/代际变化、产品切换、回退）：
            // 下一帧强制走一次真实索引重建。
            m_forceRebuildBufferObjects = true;
        }
        // 窗口对象已销毁：无引用条目按 fail-closed 退役并继续计预算。
        // 本函数也会在析构/释放链上调用，内部接口不得向外抛异常。
        try {
            CollectDeadWindowEntries(GetSharedIndexBufferStore());
        }
        catch (...) {
        }
        // 失效条目不在这里退役：窗口释放链的 InvalidateWindowForContext 会在
        // 同代 current 上下文统一释放；普通路径由下一次 BuildIBO 维护退役。
    }

    void RestoreNativeIndexPointer()
    {
        if (m_aIndex) {
            this->Primitives[PrimitiveTris].IBO = m_aIndex;
        }
        m_activeSet = 0;
    }

    // 当前产品无法由共享上下文表达时，仅本次提交回退到 VTK 主线程上传。
    void UseNativeForCommit()
    {
        RestoreSharedIndexObject();
        RestoreNativeIndexPointer();
        m_customInitialized = false;
        // 本次提交交回 VTK 主线程上传：确保下一帧真实重建索引。
        m_forceRebuildBufferObjects = true;
        m_pending.reset();
        m_preparedUpload.reset();
    }

    bool EnsureCapacity(
        BufferSet& set,
        std::size_t vertexBytes,
        std::size_t normalBytes,
        std::size_t indexBytes)
    {
        const auto grow = [](vtkOpenGLBufferObject* object,
                              std::size_t& capacity,
                              std::size_t bytes,
                              vtkOpenGLBufferObject::ObjectType type) {
            if (!object || bytes <= capacity) return true;
            const std::size_t next = bytes + bytes / 2;
            if (!object->Allocate(
                    next, type, vtkOpenGLBufferObject::DynamicDraw)) {
                return false;
            }
            capacity = next;
            return true;
        };
        return grow(set.vertexObject, set.vertexCapacity, vertexBytes,
                   vtkOpenGLBufferObject::ArrayBuffer)
            && grow(set.normalObject, set.normalCapacity, normalBytes,
                   vtkOpenGLBufferObject::ArrayBuffer)
            && grow(set.indexObject, set.indexCapacity, indexBytes,
                   vtkOpenGLBufferObject::ElementArrayBuffer);
    }

    // fence 未排空时，把后台可能仍在写的这一组移到孤儿列表，策略其余状态
    // 照常清理。只有自有对象才需要（也才能）这样保留；VTK 自有的 A 组由
    // VTK 自己释放，不能在这里接管。
    void OrphanTargetSet(int setIndex)
    {
        if (setIndex < 0 || setIndex >= 2) return;
        BufferSet& set = m_sets[setIndex];
        if (!set.ownedVertex && !set.ownedNormal && !set.ownedIndex) return;
        m_orphanedSets.push_back(std::move(set));
        set = BufferSet{};
    }

    // 后台写入目标必须是自有 GL 对象：A 组初始是 VTK 的缓冲，上下文释放
    // 超时时无法单独保留它。首次把 A 组作为上传目标前换成自有对象；
    // 之后两组都由策略持有，可安全双缓冲切换。
    bool EnsureOwnedTarget(
        BufferSet& set,
        unsigned int tuples,
        std::size_t vertexBytes,
        std::size_t normalBytes,
        std::size_t indexBytes)
    {
        if (set.ownedVertex && set.ownedNormal && set.ownedIndex) {
            return EnsureCapacity(set, vertexBytes, normalBytes, indexBytes);
        }
        const std::size_t vertexCapacity =
            vertexBytes + vertexBytes / 2;
        const std::size_t normalCapacity =
            normalBytes + normalBytes / 2;
        const std::size_t indexCapacity =
            indexBytes + indexBytes / 2;
        auto ownedVertex = vtkSmartPointer<IsoSurfaceUploadVbo>::New();
        auto ownedNormal = vtkSmartPointer<IsoSurfaceUploadVbo>::New();
        auto ownedIndex = vtkSmartPointer<vtkOpenGLIndexBufferObject>::New();
        ownedVertex->Configure(tuples, 3, 12, VTK_FLOAT);
        ownedNormal->Configure(tuples, 3, 12, VTK_FLOAT);
        if (!ownedVertex->GenerateBuffer(
                vtkOpenGLBufferObject::ArrayBuffer)
            || !ownedVertex->Allocate(vertexCapacity,
                vtkOpenGLBufferObject::ArrayBuffer,
                vtkOpenGLBufferObject::DynamicDraw)
            || !ownedNormal->GenerateBuffer(
                vtkOpenGLBufferObject::ArrayBuffer)
            || !ownedNormal->Allocate(normalCapacity,
                vtkOpenGLBufferObject::ArrayBuffer,
                vtkOpenGLBufferObject::DynamicDraw)
            || !ownedIndex->GenerateBuffer(
                vtkOpenGLBufferObject::ElementArrayBuffer)
            || !ownedIndex->Allocate(indexCapacity,
                vtkOpenGLBufferObject::ElementArrayBuffer,
                vtkOpenGLBufferObject::DynamicDraw)) {
            return false;
        }
        set.ownedVertex = ownedVertex;
        set.ownedNormal = ownedNormal;
        set.ownedIndex = ownedIndex;
        set.vertexObject = ownedVertex.Get();
        set.normalObject = ownedNormal.Get();
        set.indexObject = ownedIndex.Get();
        set.vertex = static_cast<std::uint32_t>(ownedVertex->GetHandle());
        set.normal = static_cast<std::uint32_t>(ownedNormal->GetHandle());
        set.index = static_cast<std::uint32_t>(ownedIndex->GetHandle());
        set.vertexCapacity = vertexCapacity;
        set.normalCapacity = normalCapacity;
        set.indexCapacity = indexCapacity;
        return true;
    }

    std::optional<PreparedUpload> PrepareUpload(
        const std::shared_ptr<const IsoSurfaceProduct>& product)
    {
        if (!product || !product->surface
            || product->surface->GetNumberOfPolys() <= 0
            || !product->surface->GetPoints()
            || !product->surface->GetPointData()) {
            return std::nullopt;
        }
        vtkDataArray* points = product->surface->GetPoints()->GetData();
        vtkDataArray* normals = product->surface->GetPointData()->GetNormals();
        // 后台只做原样字节写入；VTK 的 VBO 存放 float。类型/分量/步长
        // 不匹配时交回 VTK 转换，避免显示错误数据。
        if (!points || !normals
            || points->GetDataType() != VTK_FLOAT
            || normals->GetDataType() != VTK_FLOAT
            || points->GetNumberOfComponents() != 3
            || normals->GetNumberOfComponents() != 3
            || points->GetNumberOfTuples() != normals->GetNumberOfTuples()) {
            return std::nullopt;
        }
        // 容量检查通过后取得索引共享视图；PreparedUpload 在上传完成前持有
        // 该视图，队列满重投时复用同一缓冲，缓存本身仍常驻该索引。
        const int setIndex = 1 - m_activeSet;
        BufferSet& set = m_sets[setIndex];
        const std::size_t vertexBytes =
            static_cast<std::size_t>(points->GetNumberOfTuples()) * 3u
            * sizeof(float);
        const std::size_t normalBytes =
            static_cast<std::size_t>(normals->GetNumberOfTuples()) * 3u
            * sizeof(float);
        const std::size_t indexBytes = product->triangleIndices
            ? product->triangleIndices->GetExpectedBytes() : 0;
        if (indexBytes == 0
            || !EnsureOwnedTarget(set,
                static_cast<unsigned int>(points->GetNumberOfTuples()),
                vertexBytes, normalBytes, indexBytes)) {
            return std::nullopt;
        }
        auto values = product->triangleIndices->TakeIndices();
        if (!values || values->empty()) return std::nullopt;

        const std::size_t indexCount = values->size();
        const std::shared_ptr<const void> pointKeep(product,
            static_cast<const void*>(points->GetVoidPointer(0)));
        const std::shared_ptr<const void> normalKeep(product,
            static_cast<const void*>(normals->GetVoidPointer(0)));
        const std::shared_ptr<const void> indexKeep(values,
            static_cast<const void*>(values->data()));
        std::vector<SharedUploadContext::BufferUpload> uploads;
        uploads.reserve(3);
        uploads.push_back({ SharedUploadContext::BufferKind::Vertex,
            set.vertex, 0, pointKeep.get(), vertexBytes, pointKeep });
        uploads.push_back({ SharedUploadContext::BufferKind::Vertex,
            set.normal, 0, normalKeep.get(), normalBytes, normalKeep });
        uploads.push_back({ SharedUploadContext::BufferKind::Index,
            set.index, 0, indexKeep.get(), indexCount * sizeof(unsigned int),
            indexKeep });

        PreparedUpload prepared;
        prepared.product = product;
        prepared.uploads = std::move(uploads);
        prepared.indexCount = indexCount;
        prepared.targetSet = setIndex;
        return prepared;
    }

    UploadResult SubmitPrepared(PreparedUpload& prepared)
    {
        // Submit 按值接收：复制一份尝试，队列满时保留 prepared 供下一帧重投。
        std::vector<SharedUploadContext::BufferUpload> attempt =
            prepared.uploads;
        std::shared_ptr<SharedUploadContext::Fence> fence;
        try {
            fence = m_uploadContext->Submit(std::move(attempt));
        }
        catch (...) {
            MarkFallback("Submit threw");
            return UploadResult::Native;
        }
        if (!fence) {
            bool isAvailable = false;
            try {
                isAvailable = m_uploadContext->IsAvailable();
            }
            catch (...) {
                isAvailable = false;
            }
            if (!isAvailable) {
                MarkFallback("Submit rejected");
                return UploadResult::Native;
            }
            // 队列满属于临时拒绝：保留已备好的上传（含索引 keepAlive）下一帧重投。
            return UploadResult::Retry;
        }
        m_pending = PendingUpload{ std::move(fence), prepared.product,
            prepared.indexCount, prepared.targetSet,
            std::chrono::steady_clock::now() };
        return UploadResult::Submitted;
    }

    void ProcessSharedUploads()
    {
        if (m_fallback || !m_customInitialized || !m_uploadContext) return;
        if (m_pending) {
            bool isSignaled = false;
            try {
                isSignaled = m_pending->fence->IsSignaled();
            }
            catch (...) {
                MarkFallback("fence check threw");
                return;
            }
            if (!isSignaled) {
                ++m_pendingFrames;
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - m_pending->start)
                        .count();
                if (m_pendingFrames > 120 || elapsed > 2000) {
                    MarkFallback("fence timed out");
                }
                return;
            }
            CommitPendingUpload();
            return;
        }
        // 队列满的保留项优先重投；不重新 take 索引。先移出成员再提交：
        // SubmitPrepared 内部的 MarkFallback 会清空成员，保留本地副本可避免
        // 悬空引用，并能在 Retry 时原样放回。
        if (m_preparedUpload) {
            PreparedUpload prepared = std::move(*m_preparedUpload);
            m_preparedUpload.reset();
            const UploadResult result = SubmitPrepared(prepared);
            if (result == UploadResult::Retry) {
                m_preparedUpload = std::move(prepared);
            }
            else if (result == UploadResult::Native) {
                UseNativeForCommit();
            }
            return;
        }
        if (!m_queuedProduct) return;
        auto product = std::move(m_queuedProduct);
        m_queuedProduct.reset();
        auto prepared = PrepareUpload(product);
        if (!prepared) {
            UseNativeForCommit();
            return;
        }
        const UploadResult result = SubmitPrepared(*prepared);
        if (result == UploadResult::Retry) {
            m_preparedUpload = std::move(prepared);
        }
        else if (result == UploadResult::Native) {
            UseNativeForCommit();
        }
    }

    void CommitPendingUpload()
    {
        if (!m_pending) return;
        if (m_preparedProduct != m_pending->product) {
            // 提交后输入已切换：旧产品的 fence 结果不得再改当前显示，
            // 下一份提交会覆盖同一目标组。
            m_pending.reset();
            m_pendingFrames = 0;
            return;
        }
        SetActiveSet(m_pending->targetSet, m_pending->indexCount);
        m_uploadedProduct = m_pending->product;
        m_uploadedIndexCount = m_pending->indexCount;
        m_isUsingPreparedIndices = true;
        m_pending.reset();
        m_pendingFrames = 0;
    }

    void SetActiveSet(int setIndex, std::size_t indexCount)
    {
        BufferSet& set = m_sets[setIndex];
        auto& cellBO = this->Primitives[PrimitiveTris];
        if (set.ownedIndex) {
            cellBO.IBO = set.ownedIndex.Get();
        }
        else if (m_aIndex) {
            cellBO.IBO = m_aIndex;
        }
        m_activeSet = setIndex;
        if (cellBO.IBO) cellBO.IBO->IndexCount = indexCount;
        for (int primitive = PrimitiveStart; primitive < PrimitiveEnd;
             ++primitive) {
            if (primitive != PrimitiveTris && this->Primitives[primitive].IBO) {
                this->Primitives[primitive].IBO->IndexCount = 0;
            }
        }
        if (!cellBO.Program || !cellBO.VAO) return;
        BindUploadSet(cellBO, setIndex);
    }

    void BindUploadSet(vtkOpenGLHelper& cellBO, int setIndex)
    {
        BufferSet& set = m_sets[setIndex];
        if (!cellBO.Program || !cellBO.VAO
            || !set.ownedVertex || !set.ownedNormal) {
            return;
        }
        cellBO.VAO->Bind();
        cellBO.VAO->AddAttributeArray(
            cellBO.Program, set.ownedVertex, "vertexMC", 0, false);
        cellBO.VAO->AddAttributeArray(
            cellBO.Program, set.ownedNormal, "normalMC", 0, false);
        cellBO.VAO->Release();
    }

    void InitializeSharedUpload(vtkRenderer* renderer)
    {
        if (!m_uploadContext || m_fallback) return;
        // 共享上传接管前恢复 VTK 自己的 IBO，Initialize 需要读取基类缓冲。
        RestoreSharedIndexObject();
        auto* window = renderer
            ? vtkOpenGLRenderWindow::SafeDownCast(renderer->GetRenderWindow())
            : nullptr;
        if (!window) return;
        bool isAvailable = false;
        try {
            isAvailable = m_uploadContext->IsAvailable();
        }
        catch (...) {
            MarkFallback("IsAvailable threw");
            return;
        }
        if (!isAvailable) return;
        auto* indices = this->Primitives[PrimitiveTris].IBO;
        auto* vertex = this->GetVBOs() ? this->GetVBOs()->GetVBO("vertexMC") : nullptr;
        auto* normal = this->GetVBOs() ? this->GetVBOs()->GetVBO("normalMC") : nullptr;
        if (!indices || !vertex || !normal
            || indices->GetHandle() == 0 || indices->IndexCount == 0
            || vertex->GetHandle() == 0 || normal->GetHandle() == 0
            || vertex->GetStride() != 12 || normal->GetStride() != 12
            || vertex->GetNumberOfComponents() != 3
            || normal->GetNumberOfComponents() != 3) {
            return;
        }

        m_aIndex = indices;
        m_sets[0] = BufferSet{};
        m_sets[0].vertex = static_cast<std::uint32_t>(vertex->GetHandle());
        m_sets[0].normal = static_cast<std::uint32_t>(normal->GetHandle());
        m_sets[0].index = static_cast<std::uint32_t>(indices->GetHandle());
        m_sets[0].vertexCapacity = vertex->GetSize();
        m_sets[0].normalCapacity = normal->GetSize();
        m_sets[0].indexCapacity = indices->GetSize();
        m_sets[0].vertexObject = vertex;
        m_sets[0].normalObject = normal;
        m_sets[0].indexObject = indices;

        const auto allocate = [](IsoSurfaceUploadVbo* object,
                                  std::size_t capacity,
                                  unsigned int tuples,
                                  unsigned int components,
                                  unsigned int stride,
                                  int dataType) {
            if (!object) return false;
            object->Configure(tuples, components, stride, dataType);
            return object->GenerateBuffer(
                       vtkOpenGLBufferObject::ArrayBuffer)
                && object->Allocate(capacity,
                    vtkOpenGLBufferObject::ArrayBuffer,
                    vtkOpenGLBufferObject::DynamicDraw);
        };
        const std::size_t vertexCapacity =
            std::max<std::size_t>(m_sets[0].vertexCapacity
                    + m_sets[0].vertexCapacity / 2,
                static_cast<std::size_t>(vertex->GetNumberOfTuples()) * 3u
                    * sizeof(float));
        const std::size_t normalCapacity =
            std::max<std::size_t>(m_sets[0].normalCapacity
                    + m_sets[0].normalCapacity / 2,
                static_cast<std::size_t>(normal->GetNumberOfTuples()) * 3u
                    * sizeof(float));
        auto ownedVertex = vtkSmartPointer<IsoSurfaceUploadVbo>::New();
        auto ownedNormal = vtkSmartPointer<IsoSurfaceUploadVbo>::New();
        auto ownedIndex = vtkSmartPointer<vtkOpenGLIndexBufferObject>::New();
        const std::size_t indexCapacity =
            std::max<std::size_t>(m_sets[0].indexCapacity
                    + m_sets[0].indexCapacity / 2,
                indices->IndexCount * sizeof(unsigned int));
        if (!allocate(ownedVertex, vertexCapacity,
                vertex->GetNumberOfTuples(), 3, 12, vertex->GetDataType())
            || !allocate(ownedNormal, normalCapacity,
                normal->GetNumberOfTuples(), 3, 12, normal->GetDataType())
            || !ownedIndex->GenerateBuffer(
                vtkOpenGLBufferObject::ElementArrayBuffer)
            || !ownedIndex->Allocate(indexCapacity,
                vtkOpenGLBufferObject::ElementArrayBuffer,
                vtkOpenGLBufferObject::DynamicDraw)) {
            return;
        }

        BufferSet& second = m_sets[1];
        second = BufferSet{};
        second.ownedVertex = ownedVertex;
        second.ownedNormal = ownedNormal;
        second.ownedIndex = ownedIndex;
        second.vertexObject = ownedVertex.Get();
        second.normalObject = ownedNormal.Get();
        second.indexObject = ownedIndex.Get();
        second.vertex = static_cast<std::uint32_t>(ownedVertex->GetHandle());
        second.normal = static_cast<std::uint32_t>(ownedNormal->GetHandle());
        second.index = static_cast<std::uint32_t>(ownedIndex->GetHandle());
        second.vertexCapacity = vertexCapacity;
        second.normalCapacity = normalCapacity;
        second.indexCapacity = indexCapacity;

        m_activeSet = 0;
        m_customInitialized = true;
        m_pendingFrames = 0;
        m_uploadContextIdentity = window;
        m_uploadContextCreationTime = window->GetContextCreationTime();
    }

    RenderEffectBinding* m_binding = nullptr;
    std::shared_ptr<const IsoSurfaceProduct> m_preparedProduct;
    std::weak_ptr<const IsoSurfaceProduct> m_uploadedProduct;
    std::size_t m_uploadedIndexCount = 0;
    const void* m_uploadedContext = nullptr;
    vtkMTimeType m_uploadedContextTime = 0;
    bool m_isUsingPreparedIndices = false;
    // 跨阶段只读索引共享：当前绑定的登记表条目与 VTK 自己的 IBO 指针。
    // 条目由当前 owner 线程的登记表持有；归还只减少引用，不销毁条目。
    SharedIndexBufferEntry* m_sharedIndex = nullptr;
    vtkOpenGLIndexBufferObject* m_nativeIndexObject = nullptr;
    // 共享 IBO 归还后的一次性强制重建：只清 IBO 构建状态，
    // 由 GetNeedToRebuildBufferObjects 返回 true，BuildIBO 消费后清除。
    bool m_forceRebuildBufferObjects = false;
    // BuildIBO 执行中：此时归还共享指针属于正常换绑，不再要求额外重建。
    bool m_isBuildingIndexBuffer = false;

    std::shared_ptr<SharedUploadContext> m_uploadContext;
    BufferSet m_sets[2];
    // 上下文重绑/释放时若 fence 未能排空，保留在途目标组直到析构。
    std::vector<BufferSet> m_orphanedSets;
    vtkOpenGLRenderWindow* m_uploadContextIdentity = nullptr;
    vtkMTimeType m_uploadContextCreationTime = 0;
    vtkOpenGLIndexBufferObject* m_aIndex = nullptr;
    std::shared_ptr<const IsoSurfaceProduct> m_queuedProduct;
    std::optional<PreparedUpload> m_preparedUpload;
    std::optional<PendingUpload> m_pending;
    int m_activeSet = 0;
    int m_pendingFrames = 0;
    bool m_customInitialized = false;
    bool m_fallback = false;
};

vtkStandardNewMacro(IsoSurfaceStrategy::Mapper);

struct IsoSurfaceStrategy::AsyncState final {
    struct Completion final {
        std::uint64_t requestRevision = 0;
        IsoSurfaceKey key;
        IsoSurfaceBuildResult result;
        std::uint64_t cpuPrepareUs = 0;
    };

    std::mutex mutex;
    std::optional<Completion> completion;
};

IsoSurfaceStrategy::IsoSurfaceStrategy()
    : IsoSurfaceStrategy(nullptr)
{
}

IsoSurfaceStrategy::IsoSurfaceStrategy(
    std::shared_ptr<RenderStrategyServices> services)
    : m_lodController(std::make_unique<IsoLodController>())
    , m_asyncState(std::make_shared<AsyncState>())
{
    if (services && services->resources) {
        m_resources = services->resources;
        m_taskChannel = m_resources->CreateTaskChannel(
            RenderProductKind::IsoSurface);
    }
    else {
        m_resources = std::make_shared<RenderResourceCoordinator>(
            [](RenderLaneWork work) {
                if (!work.valid()) return false;
                TaskStopSource stopSource;
                work(stopSource.GetToken());
                return true;
            });
        m_taskChannel = m_resources->CreateTaskChannel(
            RenderProductKind::IsoSurface);
    }
    if (services) {
        m_uploadContext = services->uploadContext;
    }
    m_actor = vtkSmartPointer<vtkActor>::New();
    m_mapper = vtkSmartPointer<Mapper>::New();
    m_mapper->SetSharedUploadContext(m_uploadContext);

    // predicate 直接读取 vertexMC；禁用 VBO Shift/Scale 才能保持 input-model 坐标。
    m_mapper->SetVBOShiftScaleMethod(
        vtkOpenGLPolyDataMapper::DISABLE_SHIFT_SCALE);
    m_mapper->ScalarVisibilityOff();
    m_actor->SetMapper(m_mapper);
    m_actor->GetProperty()->SetInterpolationToPhong();
    m_actor->SetPickable(false);

    AttachProp(m_actor);
}

IsoSurfaceStrategy::~IsoSurfaceStrategy()
{
    if (m_taskChannel) {
        (void)m_taskChannel->Stop();
    }
}

void IsoSurfaceStrategy::SetInputData(
    vtkSmartPointer<vtkDataObject> data)
{
    (void)SetIsoInput(std::move(data), nullptr);
}

bool IsoSurfaceStrategy::SetInputData(
    vtkSmartPointer<vtkDataObject> data,
    vtkSmartPointer<vtkImageData> validityMask)
{
    return SetIsoInput(
        std::move(data), std::move(validityMask));
}

void IsoSurfaceStrategy::SetInputMask(
    vtkSmartPointer<vtkImageData> validityMask)
{
    (void)SetIsoInput(
        m_lastInput, std::move(validityMask));
}

bool IsoSurfaceStrategy::SetIsoInput(
    vtkSmartPointer<vtkDataObject> data,
    vtkSmartPointer<vtkImageData> validityMask)
{
    if (!data || !m_mapper || !m_lodController || !m_taskChannel) {
        return false;
    }
    if (GetInputCurrent(data, validityMask)) return true;
    if (vtkPolyData::SafeDownCast(data)) {
        return SetPolyInput(std::move(data));
    }

    auto* image = vtkImageData::SafeDownCast(data);
    const int* dimensions = image ? image->GetDimensions() : nullptr;
    if (!image || !dimensions
        || m_requestRevision
            == (std::numeric_limits<std::uint64_t>::max)()) {
        return false;
    }

    IsoLodController nextController = *m_lodController;
    IsoLodController::Source source;
    source.dimensions = {
        dimensions[0], dimensions[1], dimensions[2]
    };
    source.nativeBytes = GetImageBytes(image);
    source.maskBytes = GetImageBytes(validityMask);
    source.systemMemoryBytes = GetSystemMemoryBytes();
    if (m_resources) {
        const auto resources = m_resources->GetResourceState();
        std::uint64_t usedBytes = resources.activeBytes;
        for (const auto bytes : {
                resources.runningBytes,
                resources.pendingBytes,
                resources.cacheBytes }) {
            if (bytes > (std::numeric_limits<std::uint64_t>::max)()
                    - usedBytes) {
                usedBytes =
                    (std::numeric_limits<std::uint64_t>::max)();
                break;
            }
            usedBytes += bytes;
        }
        if (resources.isCpuBudgetEnforced && resources.cpuBudgetBytes > usedBytes) {
            source.systemMemoryBytes =
                resources.cpuBudgetBytes - usedBytes;
        }
    }
    source.cpuThreadCount = GetCpuThreadCount();
    if (!nextController.SetSource(source)) return false;
    const std::uint64_t topologyRevision = m_resources
        ? m_resources->GetTopologyRevision() : 0;

    IsoSurfaceBuildRequest request;
    request.requestRevision = m_requestRevision + 1;
    request.requestedQuality = nextController.GetQuality();
    request.input = image;
    request.mask = validityMask;
    request.key.inputStamp = m_renderInputStamp;
    request.key.inputIdentity = image;
    request.key.maskIdentity = validityMask.GetPointer();
    request.key.inputMTime = image->GetMTime();
    request.key.inputScalarMTime = GetScalarTime(image);
    request.key.maskMTime = validityMask
        ? validityMask->GetMTime() : 0;
    request.key.maskScalarMTime = GetScalarTime(validityMask);
    request.key.outputDimensions =
        nextController.GetProfile().outputDimensions;
    request.key.isoValue = m_currentIsoValue == 0.0
        ? 0.0 : m_currentIsoValue;

    const auto oldController = *m_lodController;
    const auto oldInput = m_lastInput;
    const auto oldMask = m_lastMask;
    const auto oldTransition = m_transition;
    const auto oldRequestRevision = m_requestRevision;
    const auto oldInputMTime = m_inputMTime;
    const auto oldMaskMTime = m_maskMTime;
    const auto oldInputScalarMTime = m_inputScalarMTime;
    const auto oldMaskScalarMTime = m_maskScalarMTime;
    *m_lodController = std::move(nextController);
    m_requestRevision = request.requestRevision;
    m_lastInput = std::move(data);
    m_lastMask = std::move(validityMask);
    SetInputTimes(m_lastInput, m_lastMask);
    if (StartProduct(std::move(request))) {
        m_autoTopologyRevision = topologyRevision;
        return true;
    }

    *m_lodController = oldController;
    m_lastInput = oldInput;
    m_lastMask = oldMask;
    m_transition = oldTransition;
    m_requestRevision = oldRequestRevision;
    m_inputMTime = oldInputMTime;
    m_maskMTime = oldMaskMTime;
    m_inputScalarMTime = oldInputScalarMTime;
    m_maskScalarMTime = oldMaskScalarMTime;
    return false;
}

bool IsoSurfaceStrategy::SetPolyInput(
    vtkSmartPointer<vtkDataObject> data)
{
    auto* poly = vtkPolyData::SafeDownCast(data);
    if (!poly || !m_mapper || !m_lodController) return false;

    // 上游 mesh 没有可降采样的体数据输入；质量意图保留，但不改写几何。
    if (!m_displaySurface) {
        m_displaySurface = vtkSmartPointer<vtkPolyData>::New();
    }
    m_displaySurface->ShallowCopy(poly);
    m_displaySurface->Modified();
    m_mapper->SetPreparedProduct(nullptr);
    if (m_mapper->GetInputDataObject(0, 0) != m_displaySurface) {
        m_mapper->SetInputData(m_displaySurface);
    }
    m_mapper->ScalarVisibilityOff();
    m_activeProduct.reset();
    (void)m_lodController->Reset();
    m_lastInput = std::move(data);
    m_lastMask = nullptr;
    SetInputTimes(m_lastInput, nullptr);
    m_inputDimensions = {};
    m_maskDimensions = {};

    auto* property = m_actor->GetProperty();
    property->SetColor(0.75, 0.75, 0.75);
    property->SetAmbient(0.2);
    property->SetDiffuse(0.8);
    property->SetSpecular(0.15);
    property->SetSpecularPower(15.0);
    // 不在这里重置插值：构造已给出默认 Phong，显式 Material 设置（明暗开关）
    // 必须跨输入切换保留，不能被换一份 poly 覆盖。
    m_transition = {};
    return true;
}

std::optional<IsoSurfaceBuildRequest>
IsoSurfaceStrategy::BuildRequest(
    const std::uint64_t requestRevision,
    const VolumeQuality requestedQuality,
    const std::array<int, 3>& outputDimensions,
    const double isoValue,
    const bool isPreview) const
{
    auto* image = vtkImageData::SafeDownCast(m_lastInput);
    if (!image || requestRevision == 0 || !std::isfinite(isoValue)
        || std::any_of(
            outputDimensions.begin(), outputDimensions.end(),
            [](const int value) { return value <= 0; })) {
        return std::nullopt;
    }

    IsoSurfaceBuildRequest request;
    if (m_resources) {
        auto use = m_resources->StartDataUse(m_renderInputStamp);
        if (!use) return std::nullopt;
        request.inputUse = std::move(*use);
    }
    request.requestRevision = requestRevision;
    request.requestedQuality = requestedQuality;
    request.input = image;
    request.mask = m_lastMask;
    request.isPreview = isPreview;
    request.key.inputStamp = m_renderInputStamp;
    request.key.maskIdentity = m_lastMask.GetPointer();
    request.key.inputIdentity = image;
    request.key.inputMTime = image->GetMTime();
    request.key.inputScalarMTime = GetScalarTime(image);
    request.key.maskMTime = m_lastMask
        ? m_lastMask->GetMTime() : 0;
    request.key.maskScalarMTime = GetScalarTime(m_lastMask);
    request.key.outputDimensions = outputDimensions;
    request.key.isoValue = isoValue == 0.0 ? 0.0 : isoValue;
    return request;
}

bool IsoSurfaceStrategy::StartProduct(
    IsoSurfaceBuildRequest request)
{
    request.resources = m_resources;
    if (!m_asyncState || !request.input) return false;
    const auto discardOlderCompletion = [&] {
        std::lock_guard<std::mutex> lock(m_asyncState->mutex);
        if (m_asyncState->completion
            && m_asyncState->completion->requestRevision < request.requestRevision)
            m_asyncState->completion.reset();
    };
    const auto setPreparing = [&](const std::uint64_t estimatedBytes, const bool isCacheHit) {
        discardOlderCompletion();
        m_transition.status = RenderProductStatus::Preparing;
        m_transition.failureReason = RenderProductFailure::None;
        m_transition.inputStamp = request.key.inputStamp;
        m_transition.requestedQuality = request.requestedQuality;
        m_transition.appliedQuality = m_appliedQuality;
        m_transition.stats.requestRevision = request.requestRevision;
        m_transition.stats.cpuPrepareUs = 0;
        m_transition.stats.gpuReleaseUs = 0;
        m_transition.stats.gpuUploadUs = 0;
        m_transition.stats.firstRenderUs = 0;
        m_transition.stats.candidateBytes = estimatedBytes;
        m_transition.stats.resolvedDimensions = request.key.outputDimensions;
        m_transition.stats.isPreview = request.isPreview;
        m_transition.stats.isCacheHit = isCacheHit;
        m_transition.message.clear();
        return m_taskChannel->GetState().status == RenderProductStatus::Ready
            ? SetProductCommit() : true;
    };
    if (m_resources) {
        auto cached = m_resources->GetIsoSurfaceProduct(request.key);
        if (cached) {
            // 索引缓冲随产品缓存常驻，命中缓存即可直接提交；不再为已释放的
            // 索引另起后台重装配任务，避免新mapper首帧与任务完成竞速。
            IsoSurfaceBuildResult result;
            result.product = std::move(cached);
            m_transition.status = RenderProductStatus::Ready;
            m_transition.failureReason = RenderProductFailure::None;
            m_transition.inputStamp = request.key.inputStamp;
            m_transition.requestedQuality = request.requestedQuality;
            m_transition.appliedQuality = m_appliedQuality;
            m_transition.stats.requestRevision = request.requestRevision;
            m_transition.stats.cpuPrepareUs = 0;
            m_transition.stats.gpuReleaseUs = 0;
            m_transition.stats.gpuUploadUs = 0;
            m_transition.stats.firstRenderUs = 0;
            m_transition.stats.resolvedDimensions =
                request.key.outputDimensions;
            m_transition.stats.isCacheHit = true;
            m_transition.stats.isPreview = request.isPreview;
            const bool isCommitted = SetProduct(request.key, result, 0, false);
            if (isCommitted) discardOlderCompletion();
            return isCommitted;
        }
    }
    if (!m_taskChannel) return false;

    const auto estimate = IsoSurfaceProductBuilder::GetEstimatedBytes(request);
    if (!estimate && m_resources->GetResourceState().isCpuBudgetEnforced) {
        m_transition.status = RenderProductStatus::Failed;
        m_transition.failureReason = RenderProductFailure::ResourceRejected;
        m_transition.message = "The CPU working-set estimate overflowed.";
        return false;
    }
    const std::uint64_t estimatedBytes = estimate.value_or(0);
    const auto asyncState = m_asyncState;
    const auto admission = m_resources->StartIsoSurfaceProduct(m_taskChannel, request,
        [asyncState, request](IsoSurfaceBuildResult result, std::uint64_t prepareUs) {
        std::lock_guard<std::mutex> lock(asyncState->mutex);
        const bool isNewer = !asyncState->completion
            || asyncState->completion->requestRevision
                <= request.requestRevision;
        if (isNewer) {
            asyncState->completion = AsyncState::Completion{
                request.requestRevision,
                request.key,
                std::move(result),
                prepareUs
            };
        }
    });
    if (admission != RenderTaskAdmission::Accepted
        && admission != RenderTaskAdmission::Replaced) {
        m_transition.status = RenderProductStatus::Failed;
        m_transition.failureReason =
            admission == RenderTaskAdmission::ResourceRejected
            ? RenderProductFailure::ResourceRejected
            : admission == RenderTaskAdmission::Stopping
                ? RenderProductFailure::Stopping
                : RenderProductFailure::TaskRejected;
        m_transition.message = "The iso-surface task was not admitted.";
        return false;
    }

    return setPreparing(estimatedBytes, false);
}

bool IsoSurfaceStrategy::SetProduct(
    const IsoSurfaceKey& key,
    const IsoSurfaceBuildResult& result,
    const std::uint64_t cpuPrepareUs,
    const bool isChannelReady)
{
    const std::uint64_t requestRevision =
        m_transition.stats.requestRevision;
    const auto setReadyFailed = [&](
        const RenderProductFailure failure,
        const std::string& message) {
        if (isChannelReady && m_taskChannel && requestRevision != 0) {
            (void)m_taskChannel->SetReadyFailed(
                requestRevision, failure, message);
        }
    };
    if (result.failureReason != RenderProductFailure::None
        || !result.product || !result.product->surface) {
        m_transition.status =
            result.failureReason == RenderProductFailure::Cancelled
            || result.failureReason == RenderProductFailure::Stopping
            ? RenderProductStatus::Cancelled
            : RenderProductStatus::Failed;
        m_transition.failureReason = result.failureReason ==
            RenderProductFailure::None
            ? RenderProductFailure::BuildFailed
            : result.failureReason;
        m_transition.message = result.message;
        setReadyFailed(
            m_transition.failureReason, m_transition.message);
        return false;
    }
    const std::uint64_t activeRevision = requestRevision;
    if (!result.product->inputUse.GetIsPublished() || !GetKeyCurrent(key) || activeRevision == 0) {
        m_transition.status = RenderProductStatus::Failed;
        m_transition.failureReason = RenderProductFailure::StaleInput;
        m_transition.message =
            "The iso-surface product no longer matches its input.";
        setReadyFailed(
            m_transition.failureReason, m_transition.message);
        return false;
    }
    if (m_taskChannel
        && !(isChannelReady
            ? m_taskChannel->SetActiveBytes(
                activeRevision,
                result.product->GetActualBytes(),
                result.product.get())
            : m_taskChannel->SetCachedActive(
                activeRevision,
                result.product->GetActualBytes(),
                result.product.get()))) {
        m_transition.status = RenderProductStatus::Failed;
        m_transition.failureReason =
            RenderProductFailure::ResourceRejected;
        m_transition.message =
            "The iso-surface active lease was rejected.";
        setReadyFailed(
            m_transition.failureReason, m_transition.message);
        return false;
    }

    const auto gpuCommitStart = std::chrono::steady_clock::now();
    // 空等值面仍需要一次真实绘制：RenderEffect 的着色器事务（裁切预览等）
    // 只在映射器真正绘制时获得帧完成。用一个不可见的退化三角形作为锚点，
    // 让空表面继续参与渲染事务，画面保持不变。
    if (!m_emptySurfaceAnchor) {
        m_emptySurfaceAnchor = vtkSmartPointer<vtkPolyData>::New();
    }
    const bool isEmptySurface = !result.product->surface
        || result.product->surface->GetNumberOfPolys() <= 0;
    // 锚点只保持渲染事务；所有产品都浅拷贝进同一个稳定显示对象，
    // 几何变化由该对象（mapper 输入）的 MTime 驱动 VBO 更新，不替换
    // mapper 输入对象，避免每次 ISO 变化都把 mapper 标脏并触发
    // UpdateShaders 的 VAO 释放/重绑与驱动校验。
    vtkSmartPointer<vtkPolyData> surface;
    if (isEmptySurface) {
        // 三个共线点（体最小角、中心、最大角）组成零面积三角形：栅格化不产生
        // 任何像素，但 polydata 的 bounds 仍是输入体范围，ResetCamera 取景与
        // 非空表面一致；不会拾取（actor 已 PickableOff），也不参与数据统计。
        double bounds[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
        if (auto* image = vtkImageData::SafeDownCast(m_lastInput)) {
            image->GetBounds(bounds);
        }
        auto points = vtkSmartPointer<vtkPoints>::New();
        points->InsertNextPoint(bounds[0], bounds[2], bounds[4]);
        points->InsertNextPoint(
            0.5 * (bounds[0] + bounds[1]),
            0.5 * (bounds[2] + bounds[3]),
            0.5 * (bounds[4] + bounds[5]));
        points->InsertNextPoint(bounds[1], bounds[3], bounds[5]);
        auto triangles = vtkSmartPointer<vtkCellArray>::New();
        triangles->InsertNextCell(3);
        triangles->InsertCellPoint(0);
        triangles->InsertCellPoint(1);
        triangles->InsertCellPoint(2);
        m_emptySurfaceAnchor->SetPoints(points);
        m_emptySurfaceAnchor->SetPolys(triangles);
        m_emptySurfaceAnchor->Modified();
        surface = vtkSmartPointer<vtkPolyData>::New();
        surface->ShallowCopy(m_emptySurfaceAnchor);
    } else {
        surface = result.product->surface;
    }
    if (!m_displaySurface) {
        m_displaySurface = vtkSmartPointer<vtkPolyData>::New();
    }
    if (m_mapper->GetInputDataObject(0, 0) != m_displaySurface) {
        m_mapper->SetInputData(m_displaySurface);
    }
    m_displaySurface->ShallowCopy(surface);
    m_displaySurface->Modified();
    m_mapper->SetPreparedProduct(result.product);
    // 若宿主注入了共享上传上下文且第一帧已经建立 A/B 缓冲，本次几何更新
    // 交给后台 fence 完成；否则 Queue 返回 false，仍走上面的 VTK 主线程上传。
    (void)m_mapper->QueueSharedUpload(result.product);
    m_mapper->ScalarVisibilityOff();
    const auto gpuUploadUs = std::max(std::uint64_t{ 1 },
        static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - gpuCommitStart).count()));
    m_activeProduct = result.product;
    m_appliedIsoValue = result.product->isoValue;
    m_inputDimensions = result.product->inputDimensions;
    m_maskDimensions = m_lastMask
        ? result.product->inputDimensions
        : std::array<int, 3>{};
    const bool isPreview = m_transition.stats.isPreview;
    if (!isPreview) {
        m_appliedQuality = m_transition.requestedQuality;
        m_interactionPhase = RenderInteractionPhase::Still;
    }

    m_transition.status = RenderProductStatus::Active;
    m_transition.failureReason = RenderProductFailure::None;
    m_transition.inputStamp = key.inputStamp;
    m_transition.appliedQuality = m_appliedQuality;
    m_transition.stats.activeRevision =
        activeRevision;
    m_transition.stats.cpuPrepareUs = cpuPrepareUs;
    m_transition.stats.gpuReleaseUs = 0;
    m_transition.stats.cpuBindUs = gpuUploadUs;
    m_transition.stats.gpuUploadUs = 0;
    m_transition.stats.candidateBytes = 0;
    m_transition.stats.activeBytes = result.product->GetActualBytes();
    m_transition.stats.resolvedDimensions =
        result.product->inputDimensions;
    m_transition.stats.isPreview = isPreview;
    m_transition.message.clear();
    if (m_taskChannel) {
        (void)m_taskChannel->CompleteActiveBytes(activeRevision);
    }
    if (m_resources) {
        // mapper/active lease 已提交；cache 插入仅影响后续复用，不得把
        // 可选缓存压力伪装成当前产品提交失败。
        (void)m_resources->SetIsoSurfaceProduct(
            key, result.product);
        m_transition.stats.cacheBytes =
            m_resources->GetResourceState().cacheBytes;
    }
    return true;
}

bool IsoSurfaceStrategy::GetKeyCurrent(
    const IsoSurfaceKey& key) const
{
    auto* image = vtkImageData::SafeDownCast(m_lastInput);
    const bool hasCurrentStamp = key.inputStamp == m_renderInputStamp;
    return image
        && hasCurrentStamp && key.inputIdentity == image
        && key.maskIdentity == m_lastMask.GetPointer()
        && key.inputMTime == image->GetMTime()
        && key.inputScalarMTime == GetScalarTime(image)
        && key.maskMTime
            == (m_lastMask ? m_lastMask->GetMTime() : 0)
        && key.maskScalarMTime == GetScalarTime(m_lastMask);
}

bool IsoSurfaceStrategy::GetInputCurrent(
    vtkDataObject* data,
    vtkImageData* validityMask) const
{
    if (!data
        || m_lastInput != data
        || m_lastMask != validityMask
        || m_inputMTime != data->GetMTime()) {
        return false;
    }
    auto* image = vtkImageData::SafeDownCast(data);
    return (!image
            || m_inputScalarMTime == GetScalarTime(image))
        && (!validityMask
            || (m_maskMTime == validityMask->GetMTime()
                && m_maskScalarMTime
                    == GetScalarTime(validityMask)));
}

void IsoSurfaceStrategy::SetInputTimes(
    vtkDataObject* data,
    vtkImageData* validityMask)
{
    m_inputMTime = data ? data->GetMTime() : 0;
    m_maskMTime = validityMask ? validityMask->GetMTime() : 0;
    m_inputScalarMTime = GetScalarTime(
        vtkImageData::SafeDownCast(data));
    m_maskScalarMTime = GetScalarTime(validityMask);
}

vtkMTimeType IsoSurfaceStrategy::GetScalarTime(
    vtkImageData* image) const
{
    auto* pointData = image ? image->GetPointData() : nullptr;
    auto* scalars = pointData ? pointData->GetScalars() : nullptr;
    return scalars ? scalars->GetMTime() : 0;
}

std::uint64_t IsoSurfaceStrategy::GetImageBytes(
    vtkImageData* image) const
{
    if (!image) return 0;
    const std::uint64_t kibibytes = static_cast<std::uint64_t>(
        image->GetActualMemorySize());
    constexpr std::uint64_t bytesPerKib = 1024ULL;
    return kibibytes
        <= std::numeric_limits<std::uint64_t>::max() / bytesPerKib
        ? kibibytes * bytesPerKib : 0ULL;
}

std::uint64_t IsoSurfaceStrategy::GetSystemMemoryBytes() const
{
#if defined(_WIN32)
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status) != 0) {
        return static_cast<std::uint64_t>(status.ullAvailPhys);
    }
#endif
    return 0;
}

unsigned int IsoSurfaceStrategy::GetCpuThreadCount() const noexcept
{
    return std::max(1U, std::thread::hardware_concurrency());
}

void IsoSurfaceStrategy::AttachRenderer(
    vtkSmartPointer<vtkRenderer> renderer)
{
    auto* previous = m_renderer.GetPointer();
    auto* next = renderer.GetPointer();
    if (previous && previous != next) {
        // 换 renderer 前先按旧 renderer 的快照恢复，避免把交互档留在旧视图上。
        SetInteractionPeeling(false);
    }
    if (previous != next) {
        m_hasPeelingSnapshot = false;
    }
    m_renderer = renderer;
    BaseVisualStrategy::AttachRenderer(renderer);
}

void IsoSurfaceStrategy::SetInteractionPeeling(const bool isInteracting)
{
    auto* renderer = m_renderer.GetPointer();
    if (!renderer) return;
    // 半透明等值面每层剥离都要再栅格化整个网格；交互期降到两层，
    // 静止后恢复进入交互前的设置。只改剥离层数/占用率，不关闭深度剥离、
    // 不改几何或透明度。
    if (isInteracting) {
        // 未启用深度剥离时无需降层，也不建立快照。
        if (!renderer->GetUseDepthPeeling()) return;
        if (!m_hasPeelingSnapshot) {
            // 第一次降层前记下渲染器当前设置，静止/换绑时按原值恢复，
            // 不硬编码产品默认值（避免与视图初始化的 4/0 重复）。
            m_stillMaximumNumberOfPeels =
                renderer->GetMaximumNumberOfPeels();
            m_stillOcclusionRatio = renderer->GetOcclusionRatio();
            m_hasPeelingSnapshot = true;
        }
        renderer->SetMaximumNumberOfPeels(2);
        renderer->SetOcclusionRatio(0.5);
        return;
    }
    // 恢复不依赖当前 GetUseDepthPeeling()：交互期间可能被关闭，
    // 仍需把层数/占用率还原到交互前的值。
    if (!m_hasPeelingSnapshot) return;
    renderer->SetMaximumNumberOfPeels(m_stillMaximumNumberOfPeels);
    renderer->SetOcclusionRatio(m_stillOcclusionRatio);
    m_hasPeelingSnapshot = false;
}

void IsoSurfaceStrategy::DetachRenderer(
    vtkSmartPointer<vtkRenderer> renderer)
{
    // 切走时恢复进入交互前的设置，避免把交互档留在别的显示路径上。
    SetInteractionPeeling(false);
    m_renderer = nullptr;
    BaseVisualStrategy::DetachRenderer(std::move(renderer));
}

bool IsoSurfaceStrategy::SetVisualState(
    const RenderParams& params,
    const UpdateFlags flags)
{
    if (!m_actor || !m_lodController) return false;
    const bool hasQuality =
        (flags & UpdateFlags::Quality) != UpdateFlags::None;
    const bool hasIsoValue =
        (flags & UpdateFlags::IsoValue) != UpdateFlags::None;
    const bool hasRenderRate =
        (flags & UpdateFlags::RenderRate) != UpdateFlags::None;
    if (hasIsoValue && !std::isfinite(params.isoValue)) return false;

    if ((flags & UpdateFlags::Material) != UpdateFlags::None) {
        const auto isUnit = [](const double value) {
            return std::isfinite(value)
                && value >= 0.0 && value <= 1.0;
        };
        if (!isUnit(params.material.ambient)
            || !isUnit(params.material.diffuse)
            || !isUnit(params.material.specular)
            || !isUnit(params.material.opacity)
            || !std::isfinite(params.material.specularPower)
            || params.material.specularPower < 0.0) {
            return false;
        }
    }

    IsoLodController nextController = *m_lodController;
    if (hasQuality
        && !nextController.SetQuality(params.isoQuality)) {
        return false;
    }
    const bool hasQualityChanged = hasQuality
        && (nextController.GetQuality()
                != m_lodController->GetQuality()
            || params.isoQuality == VolumeQuality::Auto);
    const std::uint64_t topologyRevision = m_resources
        ? m_resources->GetTopologyRevision() : 0;
    const bool hasAutoRefresh =
        nextController.GetQuality() == VolumeQuality::Auto
        && ((hasQualityChanged
                && params.isoQuality == VolumeQuality::Auto)
            || topologyRevision != m_autoTopologyRevision);
    if (hasAutoRefresh) {
        auto* currentImage = vtkImageData::SafeDownCast(m_lastInput);
        if (currentImage) {
            const int* dimensions = currentImage->GetDimensions();
            IsoLodController::Source source;
            source.dimensions = {
                dimensions[0], dimensions[1], dimensions[2]
            };
            source.nativeBytes = GetImageBytes(currentImage);
            source.maskBytes = GetImageBytes(m_lastMask);
            source.systemMemoryBytes = GetSystemMemoryBytes();
            if (m_resources) {
                const auto resources = m_resources->GetResourceState();
                std::uint64_t usedBytes = resources.activeBytes;
                for (const auto bytes : {
                        resources.runningBytes,
                        resources.pendingBytes,
                        resources.cacheBytes }) {
                    if (bytes
                        > (std::numeric_limits<std::uint64_t>::max)()
                            - usedBytes) {
                        usedBytes =
                            (std::numeric_limits<std::uint64_t>::max)();
                        break;
                    }
                    usedBytes += bytes;
                }
                if (resources.isCpuBudgetEnforced && resources.cpuBudgetBytes > usedBytes) {
                    source.systemMemoryBytes =
                        resources.cpuBudgetBytes - usedBytes;
                }
            }
            source.cpuThreadCount = GetCpuThreadCount();
            if (!nextController.SetSource(source)) return false;
        }
    }
    const double nextIsoValue = hasIsoValue
        ? (params.isoValue == 0.0 ? 0.0 : params.isoValue)
        : m_currentIsoValue;
    const bool hasIsoChanged = hasIsoValue
        && nextIsoValue != m_currentIsoValue;

    RenderInteractionPhase nextPhase = m_interactionPhase;
    if (hasRenderRate) {
        nextPhase = params.isInteracting
            ? RenderInteractionPhase::Interactive
            : (m_activeProduct && m_activeProduct->isPreview)
                || m_transition.stats.isPreview
                ? RenderInteractionPhase::Settling
                : RenderInteractionPhase::Still;
    }
    if (hasRenderRate) {
        // 交互期只保留两层深度剥离，静止后恢复产品默认四层（静止画质不变）。
        SetInteractionPeeling(nextPhase == RenderInteractionPhase::Interactive);
    }
    const bool needsFinalProduct = hasRenderRate
        && !params.isInteracting
        && nextPhase == RenderInteractionPhase::Settling;
    auto* image = vtkImageData::SafeDownCast(m_lastInput);
    const bool needsProduct = image
        && (hasQualityChanged || hasIsoChanged || needsFinalProduct
            || (hasAutoRefresh
                && nextController.GetProfile().outputDimensions
                    != m_lodController->GetProfile().outputDimensions));
    if (needsProduct) {
        if (m_requestRevision
            == (std::numeric_limits<std::uint64_t>::max)()) {
            return false;
        }
        const bool isPreview =
            nextPhase == RenderInteractionPhase::Interactive;
        auto outputDimensions =
            nextController.GetProfile().outputDimensions;
        if (isPreview) {
            const auto highDimensions = nextController.GetProfile(
                VolumeQuality::High).outputDimensions;
            for (std::size_t axis = 0;
                axis < outputDimensions.size(); ++axis) {
                outputDimensions[axis] = std::min(
                    outputDimensions[axis], highDimensions[axis]);
            }
        }
        const std::uint64_t nextRevision = m_requestRevision + 1;
        auto request = BuildRequest(
            nextRevision,
            nextController.GetQuality(),
            outputDimensions,
            nextIsoValue,
            isPreview);
        if (!request) return false;

        const auto oldController = *m_lodController;
        const double oldIsoValue = m_currentIsoValue;
        const auto oldPhase = m_interactionPhase;
        m_requestRevision = nextRevision;
        *m_lodController = nextController;
        m_currentIsoValue = nextIsoValue;
        m_interactionPhase = nextPhase;
        if (!StartProduct(std::move(*request))) {
            *m_lodController = oldController;
            m_currentIsoValue = oldIsoValue;
            m_interactionPhase = oldPhase;
            return false;
        }
        if (hasAutoRefresh) {
            m_autoTopologyRevision = topologyRevision;
        }
    }
    else {
        *m_lodController = std::move(nextController);
        m_currentIsoValue = nextIsoValue;
        m_interactionPhase = nextPhase;
        if (hasAutoRefresh) {
            m_autoTopologyRevision = topologyRevision;
        }
    }

    auto* property = m_actor->GetProperty();
    if ((flags & UpdateFlags::Material) != UpdateFlags::None) {
        property->SetAmbient(params.material.ambient);
        property->SetDiffuse(params.material.diffuse);
        property->SetSpecular(params.material.specular);
        property->SetSpecularPower(params.material.specularPower);
        property->SetOpacity(params.material.opacity);
        // 零透明度几何仍可能消耗深度剥离层，遮掉独立的 Feature 网格。
        m_actor->SetVisibility(params.material.opacity > 0.0 ? 1 : 0);
        // 等值面默认使用平滑法线插值；显式关闭明暗（isShadeOn=false）时仍按要求
        // 退回 Flat，保留该开关原有的可见作用（几何与法线本身不变）。
        if (params.material.isShadeOn) {
            property->SetInterpolationToPhong();
        }
        else {
            property->SetInterpolationToFlat();
        }
    }

    if ((flags & UpdateFlags::Transform) != UpdateFlags::None) {
        Set3DPropsTransform(params.modelMatrix);
    }
    return true;
}

bool IsoSurfaceStrategy::SetProductCommit()
{
    if (!m_taskChannel || !m_asyncState) return true;
    const auto channelState = m_taskChannel->GetState();
    if (channelState.stats.requestRevision
            == m_transition.stats.requestRevision
        && (channelState.status == RenderProductStatus::Failed
            || channelState.status == RenderProductStatus::Cancelled)) {
        m_transition.status = channelState.status;
        m_transition.failureReason = channelState.failureReason;
        m_transition.message = channelState.message;
        {
            std::lock_guard<std::mutex> lock(m_asyncState->mutex);
            if (m_asyncState->completion && m_asyncState->completion->requestRevision
                <= m_transition.stats.requestRevision) m_asyncState->completion.reset();
        }
        return channelState.status != RenderProductStatus::Failed;
    }
    if (channelState.status != RenderProductStatus::Ready
        || channelState.stats.requestRevision
            != m_transition.stats.requestRevision) {
        return true;
    }

    std::optional<AsyncState::Completion> completion;
    {
        std::lock_guard<std::mutex> lock(m_asyncState->mutex);
        if (m_asyncState->completion
            && m_asyncState->completion->requestRevision
                == m_transition.stats.requestRevision) {
            completion = std::move(m_asyncState->completion);
            m_asyncState->completion.reset();
        }
        else if (m_asyncState->completion
            && m_asyncState->completion->requestRevision
                < m_transition.stats.requestRevision) {
            m_asyncState->completion.reset();
        }
    }
    return !completion
        || SetProduct(
            completion->key,
            completion->result,
            completion->cpuPrepareUs,
            true);
}

RenderTransitionState
IsoSurfaceStrategy::GetTransitionState() const
{
    auto state = m_transition;
    if (m_activeProduct) state.stats.activeBytes = m_activeProduct->GetActualBytes();
    if (m_taskChannel) {
        const auto channelState = m_taskChannel->GetState();
        if (channelState.stats.requestRevision
            == state.stats.requestRevision) {
            state.stats.candidateBytes =
                channelState.stats.candidateBytes;
            state.stats.cacheBytes =
                channelState.stats.cacheBytes;
            state.stats.activeBytes = channelState.stats.activeBytes;
        }
    }
    return state;
}

void IsoSurfaceStrategy::SetFirstRenderDuration(
    const std::uint64_t durationUs) noexcept
{
    if (m_transition.status == RenderProductStatus::Active
        && m_transition.stats.activeRevision != 0
        && m_transition.stats.firstRenderUs == 0) {
        m_transition.stats.firstRenderUs = std::max(
            durationUs, std::uint64_t{ 1 });
    }
}

vtkProp3D* IsoSurfaceStrategy::GetMainProp()
{
    return m_actor;
}

VolumeQuality IsoSurfaceStrategy::GetQuality() const noexcept
{
    return m_lodController
        ? m_lodController->GetQuality() : VolumeQuality::Low;
}

std::array<int, 3> IsoSurfaceStrategy::GetLodDimensions(
    const VolumeQuality quality) const noexcept
{
    return m_lodController
        ? m_lodController->GetProfile(quality).outputDimensions
        : std::array<int, 3>{};
}

std::array<int, 3>
IsoSurfaceStrategy::GetInputDimensions() const noexcept
{
    return m_inputDimensions;
}

std::array<int, 3>
IsoSurfaceStrategy::GetMaskDimensions() const noexcept
{
    return m_maskDimensions;
}

RenderEffectTarget IsoSurfaceStrategy::GetRenderEffectTarget() const
{
    RenderEffectTarget target;
    target.targetKind = RenderTargetKind::PolyData;
    target.mapper = m_mapper;
    target.shaderProperty = m_actor
        ? m_actor->GetShaderProperty() : nullptr;
    return target;
}

void IsoSurfaceStrategy::SetEffectBinding(
    RenderEffectBinding* binding)
{
    if (m_mapper) {
        m_mapper->SetEffectBinding(binding);
    }
}
