#include "App/AppState.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <thread>
#include <utility>
#include <vtkMatrix4x4.h>

// SharedInteractionState 的线程安全存储体：setter 在锁内比较并提交值，随后在锁外仅发布 UpdateFlags。
// 因而观察者拿到的是“哪些维度变化”的通知，实际值仍需通过本类 getter 读取一致快照。
class SharedInteractionState::Impl {
public:
    struct TransformCandidate final {
        std::array<double, 16> matrix;
        std::array<double, 16> inverse;
        ModelTransformStatus boundary = ModelTransformStatus::None;
    };

    static std::optional<std::array<double, 16>> GetTransformInverse(
        const std::array<double, 16>& matrix)
    {
        if (!std::all_of(matrix.begin(), matrix.end(),
                [](double value) { return std::isfinite(value); })
            || matrix[12] != 0.0 || matrix[13] != 0.0
            || matrix[14] != 0.0 || matrix[15] != 1.0) return {};
        const double determinant = vtkMatrix4x4::Determinant(matrix.data());
        if (!std::isfinite(determinant) || determinant == 0.0) return {};
        std::array<double, 16> inverse{};
        vtkMatrix4x4::Invert(matrix.data(), inverse.data());
        if (!std::all_of(inverse.begin(), inverse.end(),
                [](double value) { return std::isfinite(value); })) return {};
        return inverse;
    }

    void ClearTransformEdit(ModelTransformStatus status)
    {
        if (m_editToken != 0) {
            m_completedToken = m_editToken;
            m_completion = status;
        }
        m_editToken = 0;
        m_editOwner.clear();
        m_editSequence = 0;
        m_transformPending.reset();
        m_isEditClosing = false;
    }

    // Caller holds m_mutex; both file loads and generic primary selection retire old edits.
    bool ClearTransformForData(const DataReadyState& state)
    {
        if (m_dataRevision == state.dataRevision && m_bindingRevision == state.bindingRevision)
            return false;
        ClearTransformEdit(ModelTransformStatus::Invalidated);
        const bool changed = m_modelMatrix != m_committedMatrix;
        if (changed) {
            m_modelMatrix = m_committedMatrix;
            m_modelInverse = m_committedInverse;
            ++m_transformRevision;
        }
        if (m_transformFrozen) m_isTransformFrameValid = false;
        return changed;
    }

    struct ViewValues final {
        std::array<double, 3> spacing = { 1.0, 1.0, 1.0 };
        VolumeTransferFunction volumeTransferFunction;
        bool isTransferAuto = true;
        double isoValue = 0.0;
        MaterialParams material;
        BackgroundColor background;
        WindowLevelParams windowLevel;
        WindowLevelMode windowLevelMode = WindowLevelMode::Auto;
        // 与窗宽窗位同处 shadow/commit 事务：失败更新不会留下来源偏差。
        WindowFieldSource windowWidthSource = WindowFieldSource::Auto;
        WindowFieldSource windowCenterSource = WindowFieldSource::Auto;
        uint32_t visibilityMask = VisFlags::Planes3D
            | VisFlags::Crosshair
            | VisFlags::GrayImage;
        std::array<double, 3> cursorWorld = { 0.0, 0.0, 0.0 };
        std::array<double, 3> cursorRawWorld = { 0.0, 0.0, 0.0 };
        int cursorAxis = -1;
    };

    class SpacingDataWriteGuard final {
    public:
        explicit SpacingDataWriteGuard(std::atomic_flag& active) noexcept
            : m_active(active)
            , m_isAcquired(
                !m_active.test_and_set(std::memory_order_acquire))
        {
        }

        ~SpacingDataWriteGuard()
        {
            if (m_isAcquired) {
                m_active.clear(std::memory_order_release);
            }
        }

        SpacingDataWriteGuard(const SpacingDataWriteGuard&) = delete;
        SpacingDataWriteGuard& operator=(
            const SpacingDataWriteGuard&) = delete;

        explicit operator bool() const noexcept { return m_isAcquired; }

    private:
        std::atomic_flag& m_active;
        bool m_isAcquired = false;
    };

    explicit Impl(std::shared_ptr<IStateEventSink> eventSink)
        : m_eventSink(std::move(eventSink))
    {
    }

    bool GetIsViewOwner() const noexcept
    {
        return m_isViewUpdateStarted
            && m_viewUpdateThread == std::this_thread::get_id();
    }

    ViewValues& GetViewValues() noexcept
    {
        return GetIsViewOwner() ? m_viewShadow : m_viewValues;
    }

    const ViewValues& GetViewValues() const noexcept
    {
        return GetIsViewOwner() ? m_viewShadow : m_viewValues;
    }

    void SetViewChanged(
        const UpdateFlags flag,
        const bool hasChanged) noexcept
    {
        if (!hasChanged || GetIsViewOwner()) return;
        SetRealViewChanged(flag, true);
    }

    void SetRealViewChanged(
        const UpdateFlags flag,
        const bool hasChanged) noexcept
    {
        if (!hasChanged) return;
        ++m_viewRevision;
        if (m_isViewUpdateStarted) {
            m_externalValueFlags |= flag;
        }
    }

    static bool SetScalar(double& current, double next, double epsilon = 1e-6)
    {
        if (std::abs(current - next) <= epsilon) return false;
        current = next;
        return true;
    }

    template <typename T>
    static bool SetValue(T& current, const T& next)
    {
        if (current == next) return false;
        current = next;
        return true;
    }

    template <std::size_t Count>
    static bool SetArray(
        std::array<double, Count>& current,
        const std::array<double, Count>& next,
        double epsilon = 1e-6)
    {
        for (std::size_t index = 0; index < Count; ++index) {
            if (std::abs(current[index] - next[index]) > epsilon) {
                current = next;
                return true;
            }
        }
        return false;
    }

    static UpdateFlags SetVolumeTransferFunction(
        VolumeTransferFunction& current,
        const VolumeTransferFunction& next)
    {
        const auto hasColorChanged = [&]() {
            if (current.colorNodes.size() != next.colorNodes.size()) {
                return true;
            }
            return !std::equal(
                current.colorNodes.begin(), current.colorNodes.end(),
                next.colorNodes.begin(),
                [](const VolumeTransferFunction::ColorNode& left,
                    const VolumeTransferFunction::ColorNode& right) {
                    return std::abs(left.scalar - right.scalar) <= 1e-6
                        && std::abs(left.r - right.r) <= 1e-6
                        && std::abs(left.g - right.g) <= 1e-6
                        && std::abs(left.b - right.b) <= 1e-6;
                });
        }();
        const auto hasOpacityChanged = [&]() {
            if (current.opacityNodes.size() != next.opacityNodes.size()) {
                return true;
            }
            return !std::equal(
                current.opacityNodes.begin(), current.opacityNodes.end(),
                next.opacityNodes.begin(),
                [](const VolumeTransferFunction::OpacityNode& left,
                    const VolumeTransferFunction::OpacityNode& right) {
                    return std::abs(left.scalar - right.scalar) <= 1e-6
                        && std::abs(left.opacity - right.opacity) <= 1e-6;
                });
        }();
        if (!hasColorChanged && !hasOpacityChanged) {
            return UpdateFlags::None;
        }
        current = next;
        return UpdateFlags::VolumeTransfer;
    }

    static UpdateFlags SetTransfer(
        ViewValues& view,
        const VolumeTransferFunction& function,
        const bool isAuto)
    {
        UpdateFlags flags = SetVolumeTransferFunction(
            view.volumeTransferFunction, function);
        if (view.isTransferAuto != isAuto) {
            view.isTransferAuto = isAuto;
            flags |= UpdateFlags::VolumeTransfer;
        }
        return flags;
    }

    static bool SetMaterial(MaterialParams& current, const MaterialParams& next)
    {
        if (std::abs(current.ambient - next.ambient) <= 1e-6
            && std::abs(current.diffuse - next.diffuse) <= 1e-6
            && std::abs(current.specular - next.specular) <= 1e-6
            && std::abs(current.specularPower - next.specularPower) <= 1e-6
            && std::abs(current.opacity - next.opacity) <= 1e-6
            && current.isShadeOn == next.isShadeOn) {
            return false;
        }
        current = next;
        return true;
    }

    static bool SetBackground(BackgroundColor& current, const BackgroundColor& next)
    {
        if (std::abs(current.r - next.r) <= 1e-6
            && std::abs(current.g - next.g) <= 1e-6
            && std::abs(current.b - next.b) <= 1e-6) {
            return false;
        }
        current = next;
        return true;
    }

    static bool SetWindowLevel(
        WindowLevelParams& current,
        const WindowLevelParams& next)
    {
        if (std::abs(current.windowWidth - next.windowWidth) <= 1e-6
            && std::abs(current.windowCenter - next.windowCenter) <= 1e-6) {
            return false;
        }
        current = next;
        return true;
    }

    static bool SetVisibilityMask(
        uint32_t& current,
        uint32_t flagBit,
        bool isVisible)
    {
        const uint32_t next = isVisible ? current | flagBit : current & ~flagBit;
        if (next == current) return false;
        current = next;
        return true;
    }

    void SendDirect(UpdateFlags flags) noexcept
    {
        std::shared_ptr<IStateEventSink> eventSink;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            eventSink = m_eventSink;
        }
        if (!eventSink || flags == UpdateFlags::None) return;
        try { eventSink->SendFlags(flags); }
        catch (...) {
            // 状态提交与 observer 通知是两个结果；外部异常不得反向改变提交语义。
        }
    }

    void SendFlags(UpdateFlags flags) noexcept
    {
        std::shared_ptr<IStateEventSink> eventSink;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_isViewUpdateStarted) {
                if (m_viewUpdateThread == std::this_thread::get_id()) {
                    m_ownerUpdateFlags |= flags;
                }
                else {
                    m_externalUpdateFlags |= flags;
                }
                return;
            }
            eventSink = m_eventSink;
        }
        // 外部观察者可能回读状态，因此必须在状态锁外广播。
        if (!eventSink || flags == UpdateFlags::None) return;
        try { eventSink->SendFlags(flags); }
        catch (...) {
            // 非事务 setter 同样隔离 observer；已提交的值不能被伪装成失败。
        }
    }

    mutable std::mutex m_mutex;
    // Data callback 不在锁内执行；同一时刻只准一个不可回滚的数据写入在途。
    std::atomic_flag m_spacingDataWriteActive = ATOMIC_FLAG_INIT;
    std::shared_ptr<IStateEventSink> m_eventSink;
    LoadState m_dataTrustedState = LoadState::Idle; // 当前可供渲染的数据是否可信；Reload 期间可继续为 Succeeded。
    LoadState m_fileLoadState = LoadState::Idle;    // 文件加载通道的最近状态。
    LoadState m_reloadLoadState = LoadState::Idle;  // 内存重载通道的最近状态。
    LoadEventKind m_activeLoadKind = LoadEventKind::None; // 全局 admission：File/Reload 同时最多一个在途事务。
    bool m_isLoadPublished = false;  // 终态广播已完成，owner 可以 ResetLoad 释放 admission。
    bool m_isLoadPublishing = false; // 广播窗口保护；防止回调重入提前重置当前事务。
    bool m_isViewUpdateStarted = false; // owner-thread View 补偿期间阻止中间 flags 外泄。
    std::thread::id m_viewUpdateThread; // 仅屏障创建线程可关闭本次事务。
    UpdateFlags m_ownerUpdateFlags = UpdateFlags::None; // owner flags 随事务成败提交或丢弃。
    UpdateFlags m_externalUpdateFlags = UpdateFlags::None; // 并发 writer flags 在事务结束后发布。
    UpdateFlags m_externalValueFlags = UpdateFlags::None; // 并发 writer 已改 committed 值；用于 CAS 与副作用补偿。
    std::uint64_t m_viewRevision = 0; // committed ViewValues 的单调版本。
    std::uint64_t m_viewBaseRevision = 0; // owner shadow 创建时对应的 committed 版本。
    ViewValues m_viewValues; // worker 与非事务调用只写 committed。
    ViewValues m_viewShadow; // owner View 事务只写 shadow，失败时直接丢弃。
    DataRevisionRef m_dataRevision; // 当前 primary Binding 指向的确定数据修订。
    DataBindingRevision m_bindingRevision = 0; // 当前 primary Binding 的 ABA-safe 时钟。
    std::array<double, 2> m_dataRange = { 0.0, 255.0 }; // 当前标量 min/max，供 TF、ISO 与默认窗宽窗位使用。
    std::vector<InteractionSource> m_activeSources; // 非空时使用交互刷新率；来源独立退出互不覆盖。
    std::array<double, 16> m_modelMatrix = { // 行主序 4x4 modelToWorld affine。
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    std::array<double, 16> m_modelInverse = m_modelMatrix;
    std::array<double, 16> m_committedMatrix = m_modelMatrix;
    std::array<double, 16> m_committedInverse = m_modelMatrix;
    std::uint64_t m_transformRevision = 0;
    std::uint64_t m_transformGeneration = 0;
    std::uint64_t m_nextEditToken = 1;
    std::uint64_t m_editToken = 0;
    std::uint64_t m_editSequence = 0;
    std::uint64_t m_completedToken = 0;
    ModelTransformStatus m_completion = ModelTransformStatus::None;
    std::string m_editOwner;
    bool m_isEditClosing = false;
    std::optional<TransformCandidate> m_transformPending;
    std::optional<TransformCandidate> m_transformFrozen;
    std::thread::id m_transformThread;
    bool m_isTransformFrameValid = true;
    // 提交帧产生的 Transform 刷新延后到下一帧 collect 之前广播。
    bool m_transformRefreshPending = false;
};

// 展示状态复用同一套值比较与 shadow/revision 事务实现，但持有独立存储和独立事件出口。
// 该组合只暴露 ViewPresentationState 的展示 API，Session 调用方无法取得其数据联动能力。
class ViewPresentationState::Impl {
public:
    explicit Impl(std::shared_ptr<IStateEventSink> eventSink)
        : storage(std::move(eventSink))
    {
    }

    SharedInteractionState storage;
};

SharedInteractionState::SharedInteractionState(
    std::shared_ptr<IStateEventSink> eventSink)
    : m_impl(std::make_unique<Impl>(std::move(eventSink)))
{
}

SharedInteractionState::~SharedInteractionState() = default;

void SharedInteractionState::SetEventSink(std::shared_ptr<IStateEventSink> eventSink)
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    m_impl->m_eventSink = std::move(eventSink);
}

bool SharedInteractionState::StartViewUpdate()
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    if (m_impl->m_isViewUpdateStarted) return false;
    try {
        m_impl->m_viewShadow = m_impl->m_viewValues;
    }
    catch (...) {
        return false;
    }
    m_impl->m_isViewUpdateStarted = true;
    m_impl->m_viewUpdateThread = std::this_thread::get_id();
    m_impl->m_ownerUpdateFlags = UpdateFlags::None;
    m_impl->m_externalUpdateFlags = UpdateFlags::None;
    m_impl->m_externalValueFlags = UpdateFlags::None;
    m_impl->m_viewBaseRevision = m_impl->m_viewRevision;
    return true;
}

bool SharedInteractionState::SetViewUpdateCommit(const bool isCommitted)
{
    UpdateFlags flags = UpdateFlags::None;
    if (!SetViewUpdateCommit(isCommitted, flags)) return false;
    SendViewUpdateFlags(flags);
    return true;
}

bool SharedInteractionState::SetViewUpdateCommit(
    const bool isCommitted,
    UpdateFlags& pendingFlags)
{
    pendingFlags = UpdateFlags::None;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (!m_impl->m_isViewUpdateStarted
            || m_impl->m_viewUpdateThread
                != std::this_thread::get_id()) {
            return false;
        }
        if (isCommitted
            && m_impl->m_viewRevision
                != m_impl->m_viewBaseRevision) {
            // committed 在事务期间已被 worker 改写；保持事务打开，
            // 由 adapter 补偿本地副作用后再以 rollback 关闭。
            return false;
        }
        pendingFlags = m_impl->m_externalUpdateFlags
            | m_impl->m_externalValueFlags;
        if (isCommitted) {
            m_impl->m_viewValues = std::move(m_impl->m_viewShadow);
            ++m_impl->m_viewRevision;
            pendingFlags |= m_impl->m_ownerUpdateFlags;
        }
        m_impl->m_isViewUpdateStarted = false;
        m_impl->m_viewUpdateThread = {};
        m_impl->m_ownerUpdateFlags = UpdateFlags::None;
        m_impl->m_externalUpdateFlags = UpdateFlags::None;
        m_impl->m_externalValueFlags = UpdateFlags::None;
        m_impl->m_viewBaseRevision = m_impl->m_viewRevision;
    }
    return true;
}

void SharedInteractionState::SendViewUpdateFlags(
    const UpdateFlags flags) noexcept
{
    m_impl->SendDirect(flags);
}

LoadState SharedInteractionState::GetFileLoadState() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->m_fileLoadState;
}

LoadState SharedInteractionState::GetReloadLoadState() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->m_reloadLoadState;
}

LoadState SharedInteractionState::GetDataTrustedState() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->m_dataTrustedState;
}

bool SharedInteractionState::GetIsLoadActive() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->m_activeLoadKind != LoadEventKind::None;
}

bool SharedInteractionState::StartLoad(LoadEventKind loadEventKind)
{
    // A. 非 File/Reload 或已有事务时拒绝，确保两个加载通道共享一个串行 admission。
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    if ((loadEventKind != LoadEventKind::File
        && loadEventKind != LoadEventKind::Reload)
        || m_impl->m_activeLoadKind != LoadEventKind::None) {
        return false;
    }

    m_impl->m_activeLoadKind = loadEventKind;
    m_impl->m_isLoadPublished = false;
    m_impl->m_isLoadPublishing = false;
    if (loadEventKind == LoadEventKind::File) {
        // 加载新文件期间，当前 active 修订仍然有效。
        m_impl->m_fileLoadState = LoadState::Loading;
        if (m_impl->m_dataTrustedState != LoadState::Succeeded)
            m_impl->m_dataTrustedState = LoadState::Loading;
    }
    else {
        // C. Reload 采用 pending 提交；加载期间仍允许旧 current 保持可信并继续显示。
        m_impl->m_reloadLoadState = LoadState::Loading;
    }
    return true;
}

bool SharedInteractionState::ResetLoad(LoadEventKind loadEventKind)
{
    // 只有匹配事务且终态已完整广播后才能释放 admission；广播回调重入会被 publishing 拦截。
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    if (loadEventKind == LoadEventKind::None
        || m_impl->m_activeLoadKind != loadEventKind) {
        return false;
    }
    if (m_impl->m_isLoadPublishing || !m_impl->m_isLoadPublished) {
        return false;
    }
    m_impl->m_activeLoadKind = LoadEventKind::None;
    m_impl->m_isLoadPublished = false;
    m_impl->m_isLoadPublishing = false;
    return true;
}

bool SharedInteractionState::SetFileDataReady(
    double rangeMin,
    double rangeMax,
    const std::array<double, 3>& spacing)
{
    // 终态发布分三段：1. 锁内提交数据派生状态并标记 publishing；
    // 2. 锁外广播，允许观察者安全回读；3. 再次加锁标记 published，等待 owner ResetLoad。
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_activeLoadKind != LoadEventKind::File
            || m_impl->m_isLoadPublishing
            || m_impl->m_fileLoadState != LoadState::Loading) return false;
        m_impl->m_isLoadPublishing = true;
        m_impl->m_dataRange = { rangeMin, rangeMax };
        auto& view = m_impl->m_viewValues;
        const bool hasSpacingChanged = Impl::SetArray(
            view.spacing, spacing);
        m_impl->m_fileLoadState = LoadState::Succeeded;
        m_impl->m_dataTrustedState = LoadState::Succeeded;
        m_impl->SetRealViewChanged(
            UpdateFlags::Spacing, hasSpacingChanged);
    }
    try { m_impl->SendFlags(UpdateFlags::DataReady | UpdateFlags::FileLoad); }
    catch (...) {}
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_activeLoadKind == LoadEventKind::File) {
            m_impl->m_isLoadPublished = true;
        }
        m_impl->m_isLoadPublishing = false;
    }
    return true;
}

bool SharedInteractionState::SetReloadDataReady(
    double rangeMin,
    double rangeMax,
    const std::array<double, 3>& spacing)
{
    // 与 File 成功路径使用同一发布协议；差异是 Reload 直到成功提交才替换 dataTrustedState。
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_activeLoadKind != LoadEventKind::Reload
            || m_impl->m_isLoadPublishing
            || m_impl->m_reloadLoadState != LoadState::Loading) return false;
        m_impl->m_isLoadPublishing = true;
        m_impl->m_dataRange = { rangeMin, rangeMax };
        auto& view = m_impl->m_viewValues;
        const bool hasSpacingChanged = Impl::SetArray(
            view.spacing, spacing);
        m_impl->m_reloadLoadState = LoadState::Succeeded;
        m_impl->m_dataTrustedState = LoadState::Succeeded;
        m_impl->SetRealViewChanged(
            UpdateFlags::Spacing, hasSpacingChanged);
    }
    try { m_impl->SendFlags(UpdateFlags::DataReady | UpdateFlags::ReloadLoad); }
    catch (...) {}
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_activeLoadKind == LoadEventKind::Reload) {
            m_impl->m_isLoadPublished = true;
        }
        m_impl->m_isLoadPublishing = false;
    }
    return true;
}

bool SharedInteractionState::SetImageDataReady(
    double rangeMin,
    double rangeMax,
    const std::array<double, 3>& spacing)
{
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        m_impl->m_dataRange = { rangeMin, rangeMax };
        const bool hasSpacingChanged = Impl::SetArray(
            m_impl->m_viewValues.spacing, spacing);
        m_impl->SetRealViewChanged(
            UpdateFlags::Spacing, hasSpacingChanged);
        m_impl->m_dataTrustedState = LoadState::Succeeded;
    }
    try {
        m_impl->SendFlags(UpdateFlags::DataReady);
    }
    catch (...) {
        // current 快照已发布；observer 异常不能把成功的 CAS 伪装成失败，
        // 否则调用方会回滚自己的状态机而 DataManager 已无法回滚。
    }
    return true;
}

void SharedInteractionState::SetDataReady(
    const DataReadyState& state) noexcept
{
    LoadEventKind loadKind = LoadEventKind::None;
    bool hasTransformChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        loadKind = m_impl->m_activeLoadKind;
        m_impl->m_isLoadPublishing =
            loadKind == LoadEventKind::File
            || loadKind == LoadEventKind::Reload;
        hasTransformChanged = m_impl->ClearTransformForData(state);
        m_impl->m_dataRevision = state.dataRevision;
        m_impl->m_bindingRevision = state.bindingRevision;
        m_impl->m_dataRange = state.scalarRange;
        auto& view = m_impl->m_viewValues;
        const bool hasSpacingChanged = Impl::SetArray(
            view.spacing, state.spacing);
        const bool hasRawCursorChanged = Impl::SetArray(
            view.cursorRawWorld, state.cursorWorld, 1e-9);
        const bool hasCursorChanged = Impl::SetArray(
            view.cursorWorld, state.cursorWorld, 1e-9);
        const bool hasAxisChanged = view.cursorAxis != -1;
        view.cursorAxis = -1;
        m_impl->m_dataTrustedState = LoadState::Succeeded;
        m_impl->SetRealViewChanged(
            UpdateFlags::Spacing, hasSpacingChanged);
        m_impl->SetRealViewChanged(
            UpdateFlags::Cursor,
            hasRawCursorChanged || hasCursorChanged || hasAxisChanged);
        if (loadKind == LoadEventKind::File) {
            m_impl->m_fileLoadState = LoadState::Succeeded;
        }
        else if (loadKind == LoadEventKind::Reload) {
            m_impl->m_reloadLoadState = LoadState::Succeeded;
        }
    }

    UpdateFlags flags = UpdateFlags::DataReady
        | UpdateFlags::Cursor | UpdateFlags::Spacing;
    if (hasTransformChanged) flags |= UpdateFlags::Transform;
    if (loadKind == LoadEventKind::File) {
        flags |= UpdateFlags::FileLoad;
    }
    else if (loadKind == LoadEventKind::Reload) {
        flags |= UpdateFlags::ReloadLoad;
    }
    m_impl->SendFlags(flags);

    if (loadKind != LoadEventKind::None) {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_activeLoadKind == loadKind) {
            m_impl->m_isLoadPublished = true;
        }
        m_impl->m_isLoadPublishing = false;
    }
}

void SharedInteractionState::SetImageDataReady(const DataReadyState& state) noexcept {
    SetRenderDataReady(state);
}

void SharedInteractionState::SetRenderDataReady(
    const DataReadyState& state) noexcept
{
    bool hasTransformChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (state.bindingRevision <= m_impl->m_bindingRevision) return;
        hasTransformChanged = m_impl->ClearTransformForData(state);
        m_impl->m_dataRevision = state.dataRevision;
        m_impl->m_bindingRevision = state.bindingRevision;
        m_impl->m_dataRange = state.hasImageGeometry?state.scalarRange:std::array<double,2>{0,0};
        auto& view = m_impl->m_viewValues;
        const bool hasSpacingChanged = state.hasImageGeometry && Impl::SetArray(view.spacing, state.spacing);
        const bool hasRawCursorChanged = Impl::SetArray(
            view.cursorRawWorld, state.cursorWorld, 1e-9);
        const bool hasCursorChanged = Impl::SetArray(
            view.cursorWorld, state.cursorWorld, 1e-9);
        const bool hasAxisChanged = view.cursorAxis != -1;
        view.cursorAxis = -1;
        if (m_impl->m_activeLoadKind == LoadEventKind::None) {
            m_impl->m_dataTrustedState = LoadState::Succeeded;
        }
        m_impl->SetRealViewChanged(UpdateFlags::Spacing, hasSpacingChanged);
        m_impl->SetRealViewChanged(UpdateFlags::Cursor,
            hasRawCursorChanged || hasCursorChanged || hasAxisChanged);
    }
    auto flags = UpdateFlags::DataReady | UpdateFlags::Cursor;
    if(state.hasImageGeometry)flags|=UpdateFlags::Spacing;
    if (hasTransformChanged) flags |= UpdateFlags::Transform;
    m_impl->SendFlags(flags);
}

DataRevisionRef SharedInteractionState::GetDataRevision() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->m_dataRevision;
}

DataBindingRevision SharedInteractionState::GetDataBindingRevision() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->m_bindingRevision;
}

bool SharedInteractionState::SetFileLoadFailed()
{
    // File 失败意味着没有可信的新真源，因此 file 与 dataTrusted 同时进入 Failed。
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_activeLoadKind != LoadEventKind::File
            || m_impl->m_isLoadPublishing
            || m_impl->m_fileLoadState != LoadState::Loading) return false;
        m_impl->m_isLoadPublishing = true;
        m_impl->m_fileLoadState = LoadState::Failed;
        if (m_impl->m_dataTrustedState != LoadState::Succeeded)
            m_impl->m_dataTrustedState = LoadState::Failed;
    }
    try { m_impl->SendFlags(UpdateFlags::LoadFailed | UpdateFlags::FileLoad); }
    catch (...) {}
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_activeLoadKind == LoadEventKind::File) {
            m_impl->m_isLoadPublished = true;
        }
        m_impl->m_isLoadPublishing = false;
    }
    return true;
}

bool SharedInteractionState::SetReloadLoadFailed()
{
    // Reload 失败只结束 reload 通道；若旧 current 仍可信，必须保留 dataTrustedState=Succeeded。
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_activeLoadKind != LoadEventKind::Reload
            || m_impl->m_isLoadPublishing
            || m_impl->m_reloadLoadState != LoadState::Loading) return false;
        m_impl->m_isLoadPublishing = true;
        m_impl->m_reloadLoadState = LoadState::Failed;
        if (m_impl->m_dataTrustedState != LoadState::Succeeded) {
            m_impl->m_dataTrustedState = LoadState::Failed;
        }
    }
    try { m_impl->SendFlags(UpdateFlags::LoadFailed | UpdateFlags::ReloadLoad); }
    catch (...) {}
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_activeLoadKind == LoadEventKind::Reload) {
            m_impl->m_isLoadPublished = true;
        }
        m_impl->m_isLoadPublishing = false;
    }
    return true;
}

void SharedInteractionState::SetPreInitConfig(const PreInitConfig& config)
{
    UpdateFlags flags = UpdateFlags::None;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        auto& view = m_impl->GetViewValues();
        if (Impl::SetMaterial(view.material, config.material)) {
            flags |= UpdateFlags::Material;
            m_impl->SetViewChanged(UpdateFlags::Material, true);
        }
        if (config.hasVolumeTransferFunction) {
            const UpdateFlags transferFlags =
                Impl::SetTransfer(
                    view, config.volumeTransferFunction, false);
            flags |= transferFlags;
            m_impl->SetViewChanged(
                transferFlags,
                transferFlags != UpdateFlags::None);
        }
        if (config.hasIso
            && Impl::SetScalar(view.isoValue, config.isoThreshold)) {
            flags |= UpdateFlags::IsoValue;
            m_impl->SetViewChanged(UpdateFlags::IsoValue, true);
        }
        if (config.hasBgColor
            && Impl::SetBackground(view.background, config.bgColor)) {
            flags |= UpdateFlags::Background;
            m_impl->SetViewChanged(UpdateFlags::Background, true);
        }
        if (config.hasSpacing
            && Impl::SetArray(view.spacing, config.spacing)) {
            flags |= UpdateFlags::Spacing;
            m_impl->SetViewChanged(UpdateFlags::Spacing, true);
        }
        if (config.hasWindowLevel) {
            const bool hasModeChanged =
                view.windowLevelMode != WindowLevelMode::Manual;
            view.windowLevelMode = WindowLevelMode::Manual;
            view.windowWidthSource = WindowFieldSource::Manual;
            view.windowCenterSource = WindowFieldSource::Manual;
            const bool hasValueChanged = Impl::SetWindowLevel(
                view.windowLevel, config.windowLevel);
            if (hasModeChanged || hasValueChanged) {
                flags |= UpdateFlags::WindowLevel;
                m_impl->SetViewChanged(
                    UpdateFlags::WindowLevel, true);
            }
        }
    }
    if (flags != UpdateFlags::None) m_impl->SendFlags(flags);
}

bool SharedInteractionState::SetModelMatrix(
    const std::array<double, 16>& modelToWorldMatrix)
{
    const auto inverse = Impl::GetTransformInverse(modelToWorldMatrix);
    if (!inverse) return false;
    bool hasChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_editToken || m_impl->m_transformFrozen) return false;
        hasChanged = Impl::SetArray(m_impl->m_modelMatrix, modelToWorldMatrix, 1e-9);
        if (hasChanged) {
            m_impl->m_modelInverse = *inverse;
            m_impl->m_committedMatrix = modelToWorldMatrix;
            m_impl->m_committedInverse = *inverse;
            ++m_impl->m_transformRevision;
        }
    }
    if (hasChanged) m_impl->SendFlags(UpdateFlags::Transform);
    return true;
}

std::array<double, 16> SharedInteractionState::GetModelMatrix() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    if (m_impl->m_transformFrozen && m_impl->m_isTransformFrameValid
        && m_impl->m_transformThread == std::this_thread::get_id())
        return m_impl->m_transformFrozen->matrix;
    return m_impl->m_modelMatrix;
}

ModelTransformSnapshot SharedInteractionState::GetTransformState() const
{
    const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    ModelTransformSnapshot state;
    state.sessionGeneration = m_impl->m_transformGeneration;
    state.dataRevision = m_impl->m_dataRevision;
    state.bindingRevision = m_impl->m_bindingRevision;
    state.transformRevision = m_impl->m_transformRevision;
    state.modelToWorld = m_impl->m_modelMatrix;
    state.worldToModel = m_impl->m_modelInverse;
    state.editToken = m_impl->m_editToken;
    state.hasPending = m_impl->m_transformPending.has_value();
    state.completedToken = m_impl->m_completedToken;
    state.completion = m_impl->m_completion;
    return state;
}

void SharedInteractionState::SetTransformGeneration(std::uint64_t generation)
{
    const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    m_impl->ClearTransformEdit(ModelTransformStatus::Invalidated);
    m_impl->m_transformFrozen.reset();
    m_impl->m_modelMatrix = m_impl->m_committedMatrix;
    m_impl->m_modelInverse = m_impl->m_committedInverse;
    m_impl->m_transformGeneration = generation;
    m_impl->m_transformThread = std::this_thread::get_id();
}

std::optional<std::uint64_t> SharedInteractionState::StartTransform(
    const std::string& owner, const ModelTransformSnapshot& expected)
{
    const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    if (owner.empty() || m_impl->m_transformGeneration == 0
        || m_impl->m_transformThread != std::this_thread::get_id()
        || m_impl->m_editToken || m_impl->m_transformFrozen
        || !GetDataRevisionRefValid(m_impl->m_dataRevision)
        || expected.sessionGeneration != m_impl->m_transformGeneration
        || expected.dataRevision != m_impl->m_dataRevision
        || expected.bindingRevision != m_impl->m_bindingRevision
        || expected.transformRevision != m_impl->m_transformRevision
        || std::any_of(m_impl->m_activeSources.begin(), m_impl->m_activeSources.end(),
            [&owner](const InteractionSource& source) { return source.ownerId != owner; })
        || m_impl->m_nextEditToken == 0) return {};
    m_impl->m_editOwner = owner;
    m_impl->m_editToken = m_impl->m_nextEditToken++;
    m_impl->m_editSequence = 0;
    return m_impl->m_editToken;
}

bool SharedInteractionState::SetTransformPreview(
    const std::string& owner, std::uint64_t token, std::uint64_t sequence,
    const std::array<double, 16>& matrix, bool isCommit)
{
    const auto inverse = Impl::GetTransformInverse(matrix);
    if (!inverse) return false;
    const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    if (!token || token != m_impl->m_editToken || owner != m_impl->m_editOwner
        || m_impl->m_transformThread != std::this_thread::get_id()
        || m_impl->m_transformFrozen || m_impl->m_isEditClosing
        || sequence <= m_impl->m_editSequence) return false;
    m_impl->m_transformPending = Impl::TransformCandidate{
        matrix, *inverse, isCommit ? ModelTransformStatus::Committed
                                 : ModelTransformStatus::None };
    m_impl->m_editSequence = sequence;
    m_impl->m_isEditClosing = isCommit;
    return true;
}

bool SharedInteractionState::StopTransform(
    const std::string& owner, std::uint64_t token)
{
    const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    if (!token || token != m_impl->m_editToken || owner != m_impl->m_editOwner
        || m_impl->m_transformThread != std::this_thread::get_id()
        || m_impl->m_transformFrozen) return false;
    // Cancel 可在未冻结前撤回排队 Commit；普通 Preview 永远不能覆盖控制边界。
    m_impl->m_transformPending = Impl::TransformCandidate{
        m_impl->m_committedMatrix, m_impl->m_committedInverse,
        ModelTransformStatus::Cancelled };
    m_impl->m_isEditClosing = true;
    return true;
}

bool SharedInteractionState::StartTransformFrame()
{
    {
        const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_transformFrozen) return false;
        if (!m_impl->m_transformPending) return true;
        if (m_impl->m_transformThread != std::this_thread::get_id()) return false;
        m_impl->m_transformFrozen = m_impl->m_transformPending;
        m_impl->m_isTransformFrameValid = true;
    }
    m_impl->SendFlags(UpdateFlags::Transform);
    return true;
}

bool SharedInteractionState::GetTransformFrameValid() const
{
    const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return !m_impl->m_transformFrozen || m_impl->m_isTransformFrameValid;
}

bool SharedInteractionState::SetTransformFrameCommit() noexcept
{
    {
        const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (!m_impl->m_transformFrozen) return true;
        if (!m_impl->m_isTransformFrameValid) return false;
        const auto candidate = *m_impl->m_transformFrozen;
        if (m_impl->m_modelMatrix != candidate.matrix) ++m_impl->m_transformRevision;
        m_impl->m_modelMatrix = candidate.matrix;
        m_impl->m_modelInverse = candidate.inverse;
        m_impl->m_transformFrozen.reset();
        m_impl->m_transformPending.reset();
        if (candidate.boundary == ModelTransformStatus::Committed) {
            m_impl->m_committedMatrix = candidate.matrix;
            m_impl->m_committedInverse = candidate.inverse;
            m_impl->m_transformRefreshPending = true;
        }
        if (candidate.boundary != ModelTransformStatus::None)
            m_impl->ClearTransformEdit(candidate.boundary);
    }
    // 提交帧之后 modelToWorld 才成为 committed；刷新不能在本帧末尾直接广播，
    // 否则调用方紧随的 SendRender 会先看到未消费的 dirty 而 Deferred。
    // 改由宿主在下一帧 collect 之前 ConsumeTransformRefresh() 发出：
    // 策略仍会在下一帧用新快照重建 actor，最终画面不变。
    return true;
}

bool SharedInteractionState::ConsumeTransformRefresh()
{
    bool isPending = false;
    {
        const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        isPending = std::exchange(m_impl->m_transformRefreshPending, false);
    }
    // 观察者可能回读状态，刷新事件必须在状态锁外广播。
    if (isPending) m_impl->SendFlags(UpdateFlags::Transform);
    return isPending;
}

bool SharedInteractionState::HasTransformRefreshPending() const
{
    const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->m_transformRefreshPending;
}

bool SharedInteractionState::ClearTransformFrame() noexcept
{
    bool hasFrozen = false;
    {
        const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        hasFrozen = m_impl->m_transformFrozen.has_value();
        m_impl->m_transformFrozen.reset();
    }
    if (hasFrozen) m_impl->SendFlags(UpdateFlags::Transform);
    return hasFrozen;
}

bool SharedInteractionState::GetTransformBusy() const
{
    const std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->m_editToken != 0 || m_impl->m_transformFrozen.has_value();
}

void SharedInteractionState::SetScalarRange(double rangeMin, double rangeMax)
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    (void)Impl::SetArray(
        m_impl->m_dataRange, { rangeMin, rangeMax });
}

std::array<double, 2> SharedInteractionState::GetScalarRange() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->m_dataRange;
}

std::array<double, 2> SharedInteractionState::GetDataRange() const
{
    return GetScalarRange();
}

bool SharedInteractionState::SetVolumeTransferFunction(
    const VolumeTransferFunction& function)
{
    UpdateFlags flags = UpdateFlags::None;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        auto& view = m_impl->GetViewValues();
        flags = Impl::SetTransfer(view, function, false);
        m_impl->SetViewChanged(
            flags,
            flags != UpdateFlags::None);
    }
    if (flags != UpdateFlags::None) m_impl->SendFlags(flags);
    return true;
}

bool SharedInteractionState::SetAutoTransfer(
    const VolumeTransferFunction& function)
{
    UpdateFlags flags = UpdateFlags::None;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        auto& view = m_impl->GetViewValues();
        if (!view.isTransferAuto) return false;
        flags = Impl::SetTransfer(view, function, true);
        m_impl->SetViewChanged(
            flags,
            flags != UpdateFlags::None);
    }
    if (flags != UpdateFlags::None) m_impl->SendFlags(flags);
    return true;
}

bool SharedInteractionState::ResetTransfer(
    const VolumeTransferFunction& function)
{
    UpdateFlags flags = UpdateFlags::None;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        auto& view = m_impl->GetViewValues();
        flags = Impl::SetTransfer(view, function, true);
        m_impl->SetViewChanged(
            flags,
            flags != UpdateFlags::None);
    }
    if (flags != UpdateFlags::None) m_impl->SendFlags(flags);
    return true;
}

VolumeTransferFunction
SharedInteractionState::GetVolumeTransferFunction() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().volumeTransferFunction;
}

bool SharedInteractionState::GetTransferAuto() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().isTransferAuto;
}

void SharedInteractionState::SetIsoValue(double value)
{
    bool hasChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        hasChanged = Impl::SetScalar(
            m_impl->GetViewValues().isoValue, value);
        m_impl->SetViewChanged(
            UpdateFlags::IsoValue, hasChanged);
    }
    if (hasChanged) m_impl->SendFlags(UpdateFlags::IsoValue);
}

double SharedInteractionState::GetIsoValue() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().isoValue;
}

void SharedInteractionState::SetMaterial(const MaterialParams& material)
{
    bool hasChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        hasChanged = Impl::SetMaterial(
            m_impl->GetViewValues().material, material);
        m_impl->SetViewChanged(
            UpdateFlags::Material, hasChanged);
    }
    if (hasChanged) m_impl->SendFlags(UpdateFlags::Material);
}

MaterialParams SharedInteractionState::GetMaterial() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().material;
}

void SharedInteractionState::SetBackground(const BackgroundColor& background)
{
    bool hasChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        hasChanged = Impl::SetBackground(
            m_impl->GetViewValues().background, background);
        m_impl->SetViewChanged(
            UpdateFlags::Background, hasChanged);
    }
    if (hasChanged) m_impl->SendFlags(UpdateFlags::Background);
}

BackgroundColor SharedInteractionState::GetBackground() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().background;
}

void SharedInteractionState::SetSpacing(
    double spacingX,
    double spacingY,
    double spacingZ)
{
    bool hasChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        hasChanged = Impl::SetArray(
            m_impl->GetViewValues().spacing,
            { spacingX, spacingY, spacingZ });
        m_impl->SetViewChanged(
            UpdateFlags::Spacing, hasChanged);
    }
    if (hasChanged) m_impl->SendFlags(UpdateFlags::Spacing);
}

bool SharedInteractionState::SetSpacingData(
    const std::array<double, 3>& spacing,
    const std::function<std::optional<DataReadyState>(
        const std::array<double, 3>&)>& setData)
{
    Impl::SpacingDataWriteGuard dataWrite(
        m_impl->m_spacingDataWriteActive);
    if (!dataWrite) return false;

    bool hasChanged = false;
    bool hasExternalSpacing = false;
    DataRevisionRef expectedDataRevision;
    DataBindingRevision expectedBindingRevision = 0;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        const auto& view = m_impl->GetViewValues();
        hasChanged = !std::equal(
            view.spacing.begin(), view.spacing.end(),
            spacing.begin(),
            [](const double current, const double next) {
                return std::abs(current - next) <= 1e-6;
            });
        if (!hasChanged) return true;
        hasExternalSpacing = m_impl->GetIsViewOwner()
            && (m_impl->m_externalValueFlags & UpdateFlags::Spacing)
                != UpdateFlags::None;
        expectedDataRevision = m_impl->m_dataRevision;
        expectedBindingRevision = m_impl->m_bindingRevision;
    }

    std::optional<DataReadyState> committedData;
    bool hasCommittedDataIdentity = false;
    if (!hasExternalSpacing && setData) {
        committedData = setData(spacing);
        const bool hasExpectedSpacing = committedData
            && std::equal(
                committedData->spacing.begin(), committedData->spacing.end(),
                spacing.begin(),
                [](const double current, const double expected) {
                    return std::abs(current - expected) <= 1e-6;
                });
        hasCommittedDataIdentity = committedData
            && GetDataRevisionRefValid(committedData->dataRevision)
            && committedData->bindingRevision != 0;
        const bool hasNoDataIdentity = committedData
            && !GetDataRevisionRefValid(committedData->dataRevision)
            && committedData->bindingRevision == 0;
        if (!committedData
            || (!hasCommittedDataIdentity && !hasNoDataIdentity)
            || !hasExpectedSpacing) {
            return false;
        }
    }

    bool hasDataIdentityChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        if (m_impl->m_dataRevision != expectedDataRevision
            || m_impl->m_bindingRevision != expectedBindingRevision) {
            return false;
        }
        if (hasCommittedDataIdentity) {
            hasDataIdentityChanged =
                m_impl->m_dataRevision != committedData->dataRevision
                || m_impl->m_bindingRevision
                    != committedData->bindingRevision;
            m_impl->m_dataRevision = committedData->dataRevision;
            m_impl->m_bindingRevision = committedData->bindingRevision;
            m_impl->m_dataRange = committedData->scalarRange;
        }
        auto& view = m_impl->GetViewValues();
        hasChanged = Impl::SetArray(view.spacing, spacing);
        if (!hasChanged && !hasDataIdentityChanged) return true;
        m_impl->SetViewChanged(UpdateFlags::Spacing, hasChanged);
    }
    UpdateFlags flags = UpdateFlags::Spacing;
    if (hasDataIdentityChanged) flags |= UpdateFlags::DataReady;
    m_impl->SendFlags(flags);
    return true;
}

std::array<double, 3> SharedInteractionState::GetSpacing() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().spacing;
}

void SharedInteractionState::SetWindowLevel(double windowWidth, double windowCenter)
{
    bool hasChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        auto& view = m_impl->GetViewValues();
        const bool hasModeChanged =
            view.windowLevelMode != WindowLevelMode::Manual;
        view.windowLevelMode = WindowLevelMode::Manual;
        view.windowWidthSource = WindowFieldSource::Manual;
        view.windowCenterSource = WindowFieldSource::Manual;
        const bool hasValueChanged = Impl::SetWindowLevel(
            view.windowLevel,
            { windowWidth, windowCenter });
        hasChanged = hasModeChanged || hasValueChanged;
        m_impl->SetViewChanged(
            UpdateFlags::WindowLevel, hasChanged);
    }
    if (hasChanged) m_impl->SendFlags(UpdateFlags::WindowLevel);
}

bool SharedInteractionState::SetAutoWindowLevel(
    const WindowLevelParams& windowLevel)
{
    bool hasChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        auto& view = m_impl->GetViewValues();
        if (view.windowLevelMode != WindowLevelMode::Auto) {
            return false;
        }
        hasChanged = Impl::SetWindowLevel(
            view.windowLevel, windowLevel);
        m_impl->SetViewChanged(
            UpdateFlags::WindowLevel, hasChanged);
    }
    if (hasChanged) m_impl->SendFlags(UpdateFlags::WindowLevel);
    return true;
}

bool SharedInteractionState::ResetWindowLevel(
    const WindowLevelParams& windowLevel,
    const WindowFieldSource windowWidthSource,
    const WindowFieldSource windowCenterSource)
{
    bool hasChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        auto& view = m_impl->GetViewValues();
        const bool hasModeChanged =
            view.windowLevelMode != WindowLevelMode::Auto;
        view.windowLevelMode = WindowLevelMode::Auto;
        // 来源与值同事务写入；失败事务丢弃整个 shadow，不会留下偏差。
        const bool hasSourceChanged =
            view.windowWidthSource != windowWidthSource
            || view.windowCenterSource != windowCenterSource;
        view.windowWidthSource = windowWidthSource;
        view.windowCenterSource = windowCenterSource;
        const bool hasValueChanged = Impl::SetWindowLevel(
            view.windowLevel, windowLevel);
        hasChanged = hasModeChanged || hasSourceChanged || hasValueChanged;
        m_impl->SetViewChanged(
            UpdateFlags::WindowLevel, hasChanged);
    }
    if (hasChanged) m_impl->SendFlags(UpdateFlags::WindowLevel);
    return true;
}

void SharedInteractionState::SetWindowFieldSources(
    const WindowFieldSource windowWidthSource,
    const WindowFieldSource windowCenterSource)
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    auto& view = m_impl->GetViewValues();
    view.windowWidthSource = windowWidthSource;
    view.windowCenterSource = windowCenterSource;
}

WindowFieldSource SharedInteractionState::GetWindowWidthSource() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().windowWidthSource;
}

WindowFieldSource SharedInteractionState::GetWindowCenterSource() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().windowCenterSource;
}

WindowLevelParams SharedInteractionState::GetWindowLevel() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().windowLevel;
}

WindowLevelMode SharedInteractionState::GetWindowLevelMode() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().windowLevelMode;
}

bool SharedInteractionState::SetInteracting(
    const InteractionSource& source,
    bool isInteracting)
{
    if (source.ownerId.empty() || source.channelId.empty()) {
        return false;
    }

    bool hasBoundaryChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        const bool wasInteracting = !m_impl->m_activeSources.empty();
        if (isInteracting && m_impl->m_editToken
            && source.ownerId != m_impl->m_editOwner) return false;
        const auto sourceIt = std::find(
            m_impl->m_activeSources.begin(),
            m_impl->m_activeSources.end(),
            source);
        if (isInteracting && sourceIt == m_impl->m_activeSources.end()) {
            m_impl->m_activeSources.push_back(source);
        }
        else if (!isInteracting && sourceIt != m_impl->m_activeSources.end()) {
            m_impl->m_activeSources.erase(sourceIt);
        }
        hasBoundaryChanged =
            wasInteracting != !m_impl->m_activeSources.empty();
    }
    if (hasBoundaryChanged) {
        m_impl->SendFlags(UpdateFlags::RenderRate);
    }
    return true;
}

bool SharedInteractionState::GetIsInteracting() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return !m_impl->m_activeSources.empty();
}

void SharedInteractionState::SetCursorWorld(double worldX, double worldY, double worldZ)
{
    bool hasChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        hasChanged = Impl::SetArray(
            m_impl->GetViewValues().cursorWorld,
            { worldX, worldY, worldZ }, 1e-9);
        m_impl->SetViewChanged(
            UpdateFlags::Cursor, hasChanged);
    }
    if (hasChanged) m_impl->SendFlags(UpdateFlags::Cursor);
}

void SharedInteractionState::SetCursorRawWorld(
    double worldX,
    double worldY,
    double worldZ)
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    auto& view = m_impl->GetViewValues();
    const bool hasChanged = Impl::SetArray(
        view.cursorRawWorld,
        { worldX, worldY, worldZ }, 1e-9);
    m_impl->SetViewChanged(UpdateFlags::Cursor, hasChanged);
}

std::array<double, 3> SharedInteractionState::GetCursorRawWorld() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().cursorRawWorld;
}

void SharedInteractionState::SetCursorAxis(int axis)
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    auto& view = m_impl->GetViewValues();
    const bool hasChanged = view.cursorAxis != axis;
    view.cursorAxis = axis;
    m_impl->SetViewChanged(UpdateFlags::Cursor, hasChanged);
}

int SharedInteractionState::GetCursorAxis() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().cursorAxis;
}

std::array<double, 3> SharedInteractionState::GetCursorWorld() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().cursorWorld;
}

void SharedInteractionState::SetElementVisible(uint32_t flagBit, bool isVisible)
{
    bool hasChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_mutex);
        hasChanged = Impl::SetVisibilityMask(
            m_impl->GetViewValues().visibilityMask,
            flagBit, isVisible);
        m_impl->SetViewChanged(
            UpdateFlags::Visibility, hasChanged);
    }
    if (hasChanged) m_impl->SendFlags(UpdateFlags::Visibility);
}

uint32_t SharedInteractionState::GetVisibilityMask() const
{
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    return m_impl->GetViewValues().visibilityMask;
}

ViewPresentationState::ViewPresentationState(
    std::shared_ptr<IStateEventSink> eventSink)
    : m_impl(std::make_unique<Impl>(std::move(eventSink)))
{
}

ViewPresentationState::~ViewPresentationState() = default;

bool ViewPresentationState::StartUpdate()
{
    return m_impl->storage.StartViewUpdate();
}

bool ViewPresentationState::SetUpdateCommit(
    const bool isCommitted,
    UpdateFlags& pendingFlags)
{
    return m_impl->storage.SetViewUpdateCommit(
        isCommitted, pendingFlags);
}

void ViewPresentationState::SendUpdateFlags(
    const UpdateFlags flags) noexcept
{
    m_impl->storage.SendViewUpdateFlags(flags);
}

void ViewPresentationState::SetPreInitConfig(
    const PreInitConfig& config)
{
    PreInitConfig viewConfig = config;
    viewConfig.hasSpacing = false;
    m_impl->storage.SetPreInitConfig(viewConfig);
}

bool ViewPresentationState::SetVolumeTransferFunction(
    const VolumeTransferFunction& function)
{
    return m_impl->storage.SetVolumeTransferFunction(function);
}

bool ViewPresentationState::SetAutoTransfer(
    const VolumeTransferFunction& function)
{
    return m_impl->storage.SetAutoTransfer(function);
}

bool ViewPresentationState::ResetTransfer(
    const VolumeTransferFunction& function)
{
    return m_impl->storage.ResetTransfer(function);
}

VolumeTransferFunction
ViewPresentationState::GetVolumeTransferFunction() const
{
    return m_impl->storage.GetVolumeTransferFunction();
}

bool ViewPresentationState::GetTransferAuto() const
{
    return m_impl->storage.GetTransferAuto();
}

void ViewPresentationState::SetIsoValue(const double value)
{
    m_impl->storage.SetIsoValue(value);
}

double ViewPresentationState::GetIsoValue() const
{
    return m_impl->storage.GetIsoValue();
}

void ViewPresentationState::SetMaterial(
    const MaterialParams& material)
{
    m_impl->storage.SetMaterial(material);
}

MaterialParams ViewPresentationState::GetMaterial() const
{
    return m_impl->storage.GetMaterial();
}

void ViewPresentationState::SetBackground(
    const BackgroundColor& background)
{
    m_impl->storage.SetBackground(background);
}

BackgroundColor ViewPresentationState::GetBackground() const
{
    return m_impl->storage.GetBackground();
}

void ViewPresentationState::SetWindowLevel(
    const double windowWidth,
    const double windowCenter)
{
    m_impl->storage.SetWindowLevel(windowWidth, windowCenter);
}

bool ViewPresentationState::SetAutoWindowLevel(
    const WindowLevelParams& windowLevel)
{
    return m_impl->storage.SetAutoWindowLevel(windowLevel);
}

bool ViewPresentationState::ResetWindowLevel(
    const WindowLevelParams& windowLevel,
    const WindowFieldSource windowWidthSource,
    const WindowFieldSource windowCenterSource)
{
    return m_impl->storage.ResetWindowLevel(
        windowLevel, windowWidthSource, windowCenterSource);
}

void ViewPresentationState::SetWindowFieldSources(
    const WindowFieldSource windowWidthSource,
    const WindowFieldSource windowCenterSource)
{
    m_impl->storage.SetWindowFieldSources(
        windowWidthSource, windowCenterSource);
}

WindowFieldSource ViewPresentationState::GetWindowWidthSource() const
{
    return m_impl->storage.GetWindowWidthSource();
}

WindowFieldSource ViewPresentationState::GetWindowCenterSource() const
{
    return m_impl->storage.GetWindowCenterSource();
}

WindowLevelParams ViewPresentationState::GetWindowLevel() const
{
    return m_impl->storage.GetWindowLevel();
}

WindowLevelMode ViewPresentationState::GetWindowLevelMode() const
{
    return m_impl->storage.GetWindowLevelMode();
}

void ViewPresentationState::SetElementVisible(
    const uint32_t flagBit,
    const bool isVisible)
{
    m_impl->storage.SetElementVisible(flagBit, isVisible);
}

uint32_t ViewPresentationState::GetVisibilityMask() const
{
    return m_impl->storage.GetVisibilityMask();
}
