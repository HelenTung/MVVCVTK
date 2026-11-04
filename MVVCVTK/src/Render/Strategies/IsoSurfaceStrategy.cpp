#include "IsoSurfaceStrategy.h"
#include "Render/Contracts/SharedUploadContext.h"
#include <vtkImageData.h>
#include <vtkCellArray.h>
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

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <exception>
#include <iostream>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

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

class IsoSurfaceStrategy::Mapper final : public vtkOpenGLPolyDataMapper {
public:
    static Mapper* New();
    vtkTypeMacro(Mapper, vtkOpenGLPolyDataMapper);

    ~Mapper() override
    {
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
        m_preparedProduct = std::move(product);
        m_uploadedProduct.reset();
        m_uploadedIndexCount = 0;
        // 几何内容变化由稳定输入对象的 MTime 驱动 VBO 更新；不在这里
        // Modified()，否则会触发 UpdateShaders 的无谓重建。
    }
    bool GetHasUploadedProduct(const std::shared_ptr<const IsoSurfaceProduct>& product) const
    {
        const auto* indices = this->Primitives[PrimitiveTris].IBO;
        return product && m_preparedProduct == product
            && m_uploadedProduct.lock() == product && indices
            && indices->IndexCount == m_uploadedIndexCount
            && (m_uploadedIndexCount == 0 || (indices->IsReady() && indices->GetHandle() != 0));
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
        m_queuedProduct = std::move(product);
        return true;
    }
    void RenderPiece(vtkRenderer* renderer, vtkActor* actor) override
    {
        CheckSharedUploadContext(renderer);
        ProcessSharedUploads();
        if (m_binding) {
            (void)m_binding->OnRenderStart(renderer);
        }
        this->Superclass::RenderPiece(renderer, actor);
        if (!m_customInitialized && !m_fallback) {
            InitializeSharedUpload(renderer);
        }
        if (m_binding) {
            (void)m_binding->OnRenderStop();
        }
    }
    void ReleaseGraphicsResources(vtkWindow* window) override
    {
        // 上下文释放前有界等待在途 fence；超时则保留 B 组 GL 对象直到析构，
        // 避免后台线程仍在写时主线程先释放同名 buffer。
        if (!WaitPendingFence(100)) {
            m_orphanedSets.push_back(std::move(m_sets[1]));
            m_sets[1] = BufferSet{};
        }
        ResetSharedUpload();
        this->Superclass::ReleaseGraphicsResources(window);
    }

protected:
    bool GetNeedToRebuildBufferObjects(
        vtkRenderer* renderer, vtkActor* actor) override
    {
        // 共享上传接管后，VTK 不再从输入数组重建/上传 VBO/IBO；
        // 几何更新由后台 fence 完成后再在主线程切换缓冲。
        if (m_customInitialized && !m_fallback) return false;
        return this->Superclass::GetNeedToRebuildBufferObjects(
            renderer, actor);
    }
    void UpdateShaders(
        vtkOpenGLHelper& cellBO,
        vtkRenderer* renderer,
        vtkActor* actor) override
    {
        this->Superclass::UpdateShaders(cellBO, renderer, actor);
        // 着色器重建会按 VTK 的 VBO 组重新装配 VAO；若当前显示的是
        // 第二组缓冲，必须在同一次绘制前重新绑定。
        if (m_customInitialized && !m_fallback && m_activeSet == 1) {
            BindUploadSet(cellBO);
        }
    }
    void BuildIBO(vtkRenderer* renderer, vtkActor* actor, vtkPolyData* surface) override
    {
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
        if (isPrepared) {
            try {
                auto* indices = this->Primitives[PrimitiveTris].IBO;
                bool hasUpload = m_uploadedProduct.lock() == product
                    && m_uploadedContext == context
                    && m_uploadedContextTime == context->GetContextCreationTime()
                    && indices->IndexCount == m_uploadedIndexCount
                    && (m_uploadedIndexCount == 0 || (indices->IsReady() && indices->GetHandle() != 0));
                if (!hasUpload) {
                    auto values = product->triangleIndices ? product->triangleIndices->TakeIndices() : nullptr;
                    // 缓存已被其他读者消耗，或上下文需要重传：原生路径仍成功显示。
                    if (values && (values->empty()
                        || indices->Upload(*values, vtkOpenGLIndexBufferObject::ElementArrayBuffer))) {
                        m_uploadedIndexCount = values->size();
                        hasUpload = true;
                    }
                    // 只读上传读者在此退出：先释放CPU存储，再同步归还同产品预算。
                }
                if (hasUpload) {
                    indices->IndexCount = m_uploadedIndexCount;
                    // 此窄路径只有三角面；其他表示和辅助图元交还原 BuildIBO。
                    for (int primitive = PrimitiveStart; primitive < PrimitiveEnd; ++primitive)
                        if (primitive != PrimitiveTris) this->Primitives[primitive].IBO->IndexCount = 0;
                    this->EdgeValues.clear();
                    this->IBOBuildState.Clear();
                    m_uploadedProduct = product;
                    m_uploadedContext = context;
                    m_uploadedContextTime = context->GetContextCreationTime();
                    m_isUsingPreparedIndices = true;
                    return;
                }
            }
            catch (...) {
                // 缓存或上传只是优化；恢复 VTK 原有装配/上传及错误处理。
                this->IBOBuildState.Clear();
            }
        }
        if (m_isUsingPreparedIndices) this->IBOBuildState.Clear();
        m_isUsingPreparedIndices = false;
        m_uploadedProduct.reset();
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
        std::chrono::steady_clock::time_point start;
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
        // helper 的 IBO 是裸指针且只在 ReleaseGraphicsResources/析构时 Delete；
        // 在交给基类前先把指针换回 VTK 自己的 A 组，避免双重释放。
        if (m_sets[1].ownedIndex
            && this->Primitives[PrimitiveTris].IBO == m_sets[1].ownedIndex.Get()) {
            this->Primitives[PrimitiveTris].IBO = m_aIndex;
        }
        m_pending.reset();
        m_queuedProduct.reset();
        for (auto& set : m_sets) {
            ReleaseIndexResources(set);
            set = BufferSet{};
        }
        m_aIndex = nullptr;
        m_customInitialized = false;
        m_activeSet = 0;
        m_uploadContextIdentity = nullptr;
        m_uploadContextCreationTime = 0;
    }

    void MarkFallback(const char* reason)
    {
        if (m_fallback) return;
        m_fallback = true;
        RestoreNativeIndexPointer();
        m_customInitialized = false;
        m_pending.reset();
        m_queuedProduct.reset();
        std::cerr << "[IsoSurfaceStrategy] shared upload disabled: "
            << reason << '\n';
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

    // 渲染窗口/上下文被重绑或重建：旧 A 组随旧上下文失效，B 组可能仍有
    // 后台写入。此处只做有界等待并永久回退，不再复用旧缓冲；若等待超时，
    // B 组对象保留到策略析构，避免后台写入已被释放的 buffer 名称。
    void CheckSharedUploadContext(vtkRenderer* renderer)
    {
        if (!m_customInitialized || m_fallback) return;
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
        const bool isDrained = WaitPendingFence(100);
        m_fallback = true;
        RestoreNativeIndexPointer();
        m_aIndex = nullptr;
        m_sets[0] = BufferSet{};
        if (isDrained) {
            // 后台已结束，可安全丢弃 B 组；否则保留到析构（见上）。
            m_sets[1] = BufferSet{};
        }
        m_customInitialized = false;
        m_pending.reset();
        m_queuedProduct.reset();
        m_uploadContextIdentity = nullptr;
        m_uploadContextCreationTime = 0;
        std::cerr << "[IsoSurfaceStrategy] shared upload disabled: "
            << reason << (isDrained ? "" : " (fence not drained)")
            << '\n';
    }

    void RestoreNativeIndexPointer()
    {
        if (m_activeSet == 1 && m_aIndex) {
            this->Primitives[PrimitiveTris].IBO = m_aIndex;
            m_activeSet = 0;
        }
    }

    // 当前产品无法由共享上下文表达时，仅本次提交回退到 VTK 主线程上传。
    void UseNativeForCommit()
    {
        RestoreNativeIndexPointer();
        m_customInitialized = false;
        m_pending.reset();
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

    UploadResult SubmitProduct(
        const std::shared_ptr<const IsoSurfaceProduct>& product)
    {
        if (!product || !product->surface
            || product->surface->GetNumberOfPolys() <= 0
            || !product->surface->GetPoints()
            || !product->surface->GetPointData()) {
            return UploadResult::Native;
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
            return UploadResult::Native;
        }
        auto values = product->triangleIndices
            ? product->triangleIndices->TakeIndices()
            : nullptr;
        if (!values || values->empty()) return UploadResult::Native;

        const std::size_t indexCount = values->size();
        const std::size_t vertexBytes =
            static_cast<std::size_t>(points->GetNumberOfTuples()) * 3u
            * sizeof(float);
        const std::size_t normalBytes =
            static_cast<std::size_t>(normals->GetNumberOfTuples()) * 3u
            * sizeof(float);
        const std::size_t indexBytes =
            indexCount * sizeof(unsigned int);

        const int setIndex = 1 - m_activeSet;
        BufferSet& set = m_sets[setIndex];
        if (!set.vertexObject || !set.normalObject || !set.indexObject
            || !EnsureCapacity(set, vertexBytes, normalBytes, indexBytes)) {
            return UploadResult::Native;
        }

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
            set.index, 0, indexKeep.get(), indexBytes, indexKeep });

        std::shared_ptr<SharedUploadContext::Fence> fence;
        try {
            fence = m_uploadContext->Submit(std::move(uploads));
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
            // 队列满属于临时拒绝：保留最新产品，下一帧重投。
            return UploadResult::Retry;
        }
        m_pending = PendingUpload{ std::move(fence), product,
            indexCount, std::chrono::steady_clock::now() };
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
        if (!m_queuedProduct) return;
        auto product = std::move(m_queuedProduct);
        m_queuedProduct.reset();
        const UploadResult result = SubmitProduct(product);
        if (result == UploadResult::Retry) {
            m_queuedProduct = std::move(product);
        }
        else if (result == UploadResult::Native) {
            UseNativeForCommit();
        }
    }

    void CommitPendingUpload()
    {
        if (!m_pending) return;
        const int setIndex = 1 - m_activeSet;
        SetActiveSet(setIndex, m_pending->indexCount);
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
        if (setIndex == 0) {
            if (m_aIndex) cellBO.IBO = m_aIndex;
            m_activeSet = 0;
        }
        else {
            if (set.ownedIndex) cellBO.IBO = set.ownedIndex.Get();
            m_activeSet = 1;
        }
        if (cellBO.IBO) cellBO.IBO->IndexCount = indexCount;
        for (int primitive = PrimitiveStart; primitive < PrimitiveEnd;
             ++primitive) {
            if (primitive != PrimitiveTris && this->Primitives[primitive].IBO) {
                this->Primitives[primitive].IBO->IndexCount = 0;
            }
        }
        if (!cellBO.Program || !cellBO.VAO || !this->GetVBOs()) return;
        if (setIndex == 0) {
            cellBO.VAO->Bind();
            this->GetVBOs()->AddAllAttributesToVAO(cellBO.Program, cellBO.VAO);
            cellBO.VAO->Release();
        }
        else {
            BindUploadSet(cellBO);
        }
    }

    void BindUploadSet(vtkOpenGLHelper& cellBO)
    {
        BufferSet& set = m_sets[1];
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

    std::shared_ptr<SharedUploadContext> m_uploadContext;
    BufferSet m_sets[2];
    // 上下文重绑/释放时若 fence 未能排空，保留旧 B 组直到析构。
    std::vector<BufferSet> m_orphanedSets;
    vtkOpenGLRenderWindow* m_uploadContextIdentity = nullptr;
    vtkMTimeType m_uploadContextCreationTime = 0;
    vtkOpenGLIndexBufferObject* m_aIndex = nullptr;
    std::shared_ptr<const IsoSurfaceProduct> m_queuedProduct;
    PendingUpload m_pending;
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
            const auto estimate = IsoSurfaceProductBuilder::GetIndexEstimatedBytes(cached);
            const bool needsIndices = m_taskChannel && estimate && cached->surface && cached->triangleIndices
                && cached->triangleIndicesTime != 0
                && cached->triangleIndicesTime == cached->surface->GetMeshMTime()
                && !cached->triangleIndices->GetHasIndices()
                && !m_mapper->GetHasUploadedProduct(cached);
            if (needsIndices) {
                RenderTaskRequest task;
                task.requestRevision = request.requestRevision;
                task.estimatedBytes = *estimate;
                const auto asyncState = m_asyncState;
                // 复用同一channel/worker/取代取消。后台只生成私有索引候选，
                // 不改缓存几何、缓存对象或mapper；owner提交前保留当前已显示产品。
                task.work = [asyncState, request, cached](const RenderTaskToken token) {
                    const auto started = std::chrono::steady_clock::now();
                    IsoSurfaceBuildResult result;
                    result.preparedIndices = IsoSurfaceProductBuilder().BuildIndexCandidate(cached, token);
                    if (token.GetIsStopped()) {
                        result.preparedIndices.reset();
                        result.failureReason = RenderProductFailure::Cancelled;
                        result.message = "The iso index candidate was cancelled.";
                    }
                    else if (!cached->inputUse.GetIsPublished()) {
                        result.preparedIndices.reset();
                        result.failureReason = RenderProductFailure::StaleInput;
                        result.message = "The iso index source retired while preparing.";
                    }
                    else {
                        // 可选候选不可用时仍提交原几何，沿原VTK路径成功绘制。
                        result.product = cached;
                    }
                    const auto prepareUs = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - started).count());
                    std::lock_guard<std::mutex> lock(asyncState->mutex);
                    if (!token.GetIsStopped() && (!asyncState->completion
                        || asyncState->completion->requestRevision <= request.requestRevision)) {
                        asyncState->completion = AsyncState::Completion{
                            request.requestRevision, request.key, std::move(result), prepareUs};
                    }
                };
                const auto admission = m_taskChannel->StartTask(std::move(task));
                if (admission == RenderTaskAdmission::Accepted || admission == RenderTaskAdmission::Replaced)
                    return setPreparing(*estimate, true);
                // 软优化未准入仍走既有缓存成功路径，不新增显示门槛。
            }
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

    if (result.preparedIndices && result.product->triangleIndices
        && result.product->triangleIndicesTime == result.product->surface->GetMeshMTime()) {
        result.product->triangleIndices->SetPreparedIndices(result.preparedIndices);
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
        && !nextController.SetQuality(params.volumeQuality)) {
        return false;
    }
    const bool hasQualityChanged = hasQuality
        && (nextController.GetQuality()
                != m_lodController->GetQuality()
            || params.volumeQuality == VolumeQuality::Auto);
    const std::uint64_t topologyRevision = m_resources
        ? m_resources->GetTopologyRevision() : 0;
    const bool hasAutoRefresh =
        nextController.GetQuality() == VolumeQuality::Auto
        && ((hasQualityChanged
                && params.volumeQuality == VolumeQuality::Auto)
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
