// =====================================================================
// Path: MVVCVTK/features/OrthogonalCrop/src/Interaction/CropPlaneWidget.cpp
// 分类: Service / Widget Controller Implementation
// 说明: 封装 vtkImplicitPlaneWidget2 的构造、启停、observer 绑定与平面回调翻译。
// =====================================================================

#include "Interaction/CropPlaneWidget.h"
#include "Interaction/Internal/InteractionPalette.h"
#include "Interaction/CropWidgetTarget.h"
#include "FeatureSupport/WidgetBindings.h"
#include "FeatureSupport/RoutedWidgets.h"
#include <vtkTransform.h>

#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkImplicitPlaneRepresentation.h>
#include "Render/CropWidgetXray.h"
#include <vtkImplicitPlaneWidget2.h>
#include <vtkMath.h>
#include <vtkProperty.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkRenderWindow.h>
#include <vtkRendererCollection.h>
#include <vtkWeakPointer.h>
#include <vtkSmartPointer.h>
#include "Data/RoiTypes.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

static constexpr double kPlaneWidgetNormalEpsilon = 1e-8;
static constexpr double kPlaneColorRed = InteractionTheme::unselected[0];
static constexpr double kPlaneColorGreen = InteractionTheme::unselected[1];
static constexpr double kPlaneColorBlue = InteractionTheme::unselected[2];
static constexpr double kPlaneSelectedRed = InteractionTheme::selected[0];
static constexpr double kPlaneSelectedGreen = InteractionTheme::selected[1];
static constexpr double kPlaneSelectedBlue = InteractionTheme::selected[2];
static constexpr double kPlaneOpacity = 0.28;
static constexpr double kPlaneSelectedOpacity = 0.36;
static constexpr double kPlaneLineWidth = 2.0;

class CropPlaneWidget::Impl final {
public:
    using PlaneCallback = CropPlaneWidget::PlaneCallback;

    Impl();
    ~Impl();

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    bool SetInteractor(vtkRenderWindowInteractor* interactor, vtkRenderer* renderer);
    void SetReferenceWorldBounds(const std::array<double, 6>& worldBounds);
    void SetWidgetWorldPlane(
        const CropVectorDouble3Array& worldOrigin,
        const CropVectorDouble3Array& worldNormal,
        const std::array<double, 2>& worldHalfExtents);
    bool GetCurrentWorldPlane(
        CropVectorDouble3Array& worldOrigin,
        CropVectorDouble3Array& worldNormal) const;
    void SetPlaneCallback(PlaneCallback callback);
    bool SetEnabled(bool isEnabled);
    bool GetEnabled() const;

public:
    vtkSmartPointer<vtkTransform> inputTransform;
    std::array<double,3> inputOrigin{},inputNormal{};
    friend class CropPlaneWidget;
private:
    static void SendWidgetEvent(
        vtkObject* caller,
        unsigned long eventId,
        void* clientData,
        void* callData);
    static bool GetBoundsAreValid(const std::array<double, 6>& bounds);
    static bool SetUnitNormal(CropVectorDouble3Array& worldNormal);
    static CropInteractionPhase GetEventPhase(unsigned long eventId);

    void AttachObservers();
    void SetPlaneRep();
    void OnWidgetEvent(unsigned long eventId);

    // 非拥有事件源；SetInteractor 注入，启用期间必须有效，Impl 不负责删除。
    vtkWeakPointer<vtkRenderWindowInteractor> m_interactor;
    vtkWeakPointer<vtkRenderer> m_targetRenderer;
    bool m_preparing = false;
    // Impl 持有 widget/representation 的 VTK 引用；widget 同时引用 representation。
    vtkSmartPointer<vtkImplicitPlaneWidget2> m_widget;
    vtkSmartPointer<vtkImplicitPlaneRepresentation> m_representation;
    // Impl 持有 VTK 回调命令；clientData 指回 this，析构时先清空以切断悬空回调入口。
    vtkSmartPointer<vtkCallbackCommand> m_callbackCommand;
    // 上层回调值副本；VTK 事件线程同步消费，SetPlaneCallback 替换。
    PlaneCallback m_planeCallback;
    // 最近一次成功 On/Off 后的逻辑状态；启用前置校验失败时不改写。
    bool m_isEnabled = false;
    bool m_retryEnable = false;
    // observer 只懒绑定一次；tag 由 AddObserver 生产，Impl 析构逐项 RemoveObserver。
    bool m_hasObservers = false;
    std::array<unsigned long, 3> m_observerTags = { 0, 0, 0 };
    // 调用方提供的 world AABB；setter 用其中心重置 origin，启用/放置时只检查其合法性。
    std::array<double, 6> m_referenceWorldBounds = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
    // 当前 world 平面真源；origin 由 setter/交互更新，normal 始终在写入时归一化。
    CropVectorDouble3Array m_currentWorldOrigin = { 0.0, 0.0, 0.0 };
    CropVectorDouble3Array m_currentWorldNormal = { 0.0, 0.0, 1.0 };
    // widget 可视半尺寸 [halfWidth, halfHeight]；只决定 PlaceWidget 范围，不限制无限平面裁切。
    std::array<double, 2> m_currentWorldHalfExtents = { 1.0, 1.0 };
};

CropPlaneWidget::Impl::Impl()
{
    // 平面 widget 外观固定在控制器内，上层 bridge 只消费 world 中心点/法线。
    m_widget = vtkSmartPointer<FeatureSupport::RoutedPlaneWidget>::New();
    m_representation = vtkSmartPointer<CropWidgetXray::PlaneRepresentation>::New();
    m_representation->SetPlaceFactor(1.0);
    m_representation->DrawPlaneOn();
    m_representation->SetCropPlaneToBoundingBox(false);
    m_representation->DrawOutlineOff();
    m_representation->OutlineTranslationOff();
    m_representation->ScaleEnabledOff();
    m_representation->ConstrainToWidgetBoundsOff();
    m_representation->TubingOff();
    m_representation->GetPlaneProperty()->SetColor(
        kPlaneColorRed,
        kPlaneColorGreen,
        kPlaneColorBlue);
    m_representation->GetPlaneProperty()->SetOpacity(kPlaneOpacity);
    m_representation->GetOutlineProperty()->SetColor(
        kPlaneColorRed,
        kPlaneColorGreen,
        kPlaneColorBlue);
    m_representation->GetOutlineProperty()->SetLineWidth(kPlaneLineWidth);
    m_representation->GetSelectedPlaneProperty()->SetColor(
        kPlaneSelectedRed,
        kPlaneSelectedGreen,
        kPlaneSelectedBlue);
    m_representation->GetSelectedPlaneProperty()->SetOpacity(kPlaneSelectedOpacity);
    m_widget->SetRepresentation(m_representation);

    m_callbackCommand = vtkSmartPointer<vtkCallbackCommand>::New();
    m_callbackCommand->SetClientData(this);
    m_callbackCommand->SetCallback(&CropPlaneWidget::Impl::SendWidgetEvent);
}

CropPlaneWidget::Impl::~Impl()
{
    (void)SetInteractor(nullptr, nullptr);
    if (m_widget && m_hasObservers) {
        for (const auto observerTag : m_observerTags) {
            if (observerTag != 0) {
                m_widget->RemoveObserver(observerTag);
            }
        }
    }

    if (m_callbackCommand) {
        m_callbackCommand->SetClientData(nullptr);
    }
}

bool CropPlaneWidget::Impl::SetInteractor(vtkRenderWindowInteractor* interactor, vtkRenderer* renderer)
{
    const bool valid = IsCropWidgetTarget(interactor, renderer);
    const bool isSameContext = valid && m_interactor.GetPointer() == interactor
        && m_targetRenderer.GetPointer() == renderer
        && (!m_isEnabled || m_representation->GetRenderer() == renderer);
    if (isSameContext && !m_retryEnable) return true;

    const bool shouldEnable = m_isEnabled || m_retryEnable;
    (void)SetEnabled(false);
    m_interactor = interactor;
    m_targetRenderer = renderer;
    if (!interactor && !renderer) return true;
    const bool success = valid && (!shouldEnable || SetEnabled(true));
    m_retryEnable = shouldEnable && !success;
    return success;
}

void CropPlaneWidget::Impl::SetReferenceWorldBounds(const std::array<double, 6>& worldBounds)
{
    if (!GetBoundsAreValid(worldBounds)) {
        return;
    }

    m_referenceWorldBounds = worldBounds;
    m_currentWorldOrigin = {
        (worldBounds[0] + worldBounds[1]) * 0.5,
        (worldBounds[2] + worldBounds[3]) * 0.5,
        (worldBounds[4] + worldBounds[5]) * 0.5
    };
    SetPlaneRep();
}

void CropPlaneWidget::Impl::SetWidgetWorldPlane(
    const CropVectorDouble3Array& worldOrigin,
    const CropVectorDouble3Array& worldNormal,
    const std::array<double, 2>& worldHalfExtents)
{
    auto normalizedNormal = worldNormal;
    if (!SetUnitNormal(normalizedNormal)) {
        return;
    }

    m_currentWorldOrigin = worldOrigin;
    m_currentWorldNormal = normalizedNormal;
    m_currentWorldHalfExtents = {
        std::max(worldHalfExtents[0], kPlaneWidgetNormalEpsilon),
        std::max(worldHalfExtents[1], kPlaneWidgetNormalEpsilon)
    };
    SetPlaneRep();
}

bool CropPlaneWidget::Impl::GetCurrentWorldPlane(
    CropVectorDouble3Array& worldOrigin,
    CropVectorDouble3Array& worldNormal) const
{
    worldOrigin = m_currentWorldOrigin;
    worldNormal = m_currentWorldNormal;
    return vtkMath::Norm(worldNormal.data()) > kPlaneWidgetNormalEpsilon;
}

void CropPlaneWidget::Impl::SetPlaneCallback(PlaneCallback callback)
{
    m_planeCallback = std::move(callback);
}

bool CropPlaneWidget::Impl::SetEnabled(bool isEnabled)
{
    auto* interactor = m_interactor.GetPointer();
    auto* target = m_targetRenderer.GetPointer();
    if (isEnabled && !IsCropWidgetTarget(interactor, target)) {
        return false;
    }

    AttachObservers();

    if (isEnabled) {
        if (!GetBoundsAreValid(m_referenceWorldBounds)) {
            return false;
        }

        SetPlaneRep();
        m_widget->SetInteractor(interactor);
        m_widget->SetDefaultRenderer(target);
        m_widget->SetCurrentRenderer(target);
        m_widget->On();
        if (!m_widget->GetEnabled() || !IsCropWidgetTarget(interactor, target)
            || m_representation->GetRenderer() != target || !target->HasViewProp(m_representation)) {
            (void)SetEnabled(false);
            return false;
        }
    }
    else {
        // vtkAbstractWidget removes the representation, but its renderer can
        // still own the X-ray actors attached independently by SetRenderer.
        vtkSmartPointer<vtkRenderer> renderer = m_representation->GetRenderer();
        m_widget->Off();
        if (renderer) renderer->RemoveViewProp(m_representation);
        m_representation->SetRenderer(nullptr);
    }

    m_retryEnable = false;
    m_isEnabled = isEnabled;
    if (!isEnabled) {
        if (!m_preparing && m_widget->GetInteractor()) {
            static_cast<FeatureSupport::RoutedPlaneWidget*>(m_widget.GetPointer())->ReleaseInputFocus();
        }
        m_widget->SetInteractor(nullptr);
        m_widget->SetCurrentRenderer(nullptr);
        m_widget->SetDefaultRenderer(nullptr);
    }
    return true;
}

bool CropPlaneWidget::Impl::GetEnabled() const
{
    return m_isEnabled;
}

void CropPlaneWidget::Impl::SendWidgetEvent(
    vtkObject* caller,
    unsigned long eventId,
    void* clientData,
    void* callData)
{
    (void)caller;
    (void)callData;

    auto* widget = static_cast<CropPlaneWidget::Impl*>(clientData);
    if (widget) {
        widget->OnWidgetEvent(eventId);
    }
}

bool CropPlaneWidget::Impl::GetBoundsAreValid(const std::array<double, 6>& bounds)
{
    return std::all_of(bounds.begin(), bounds.end(), [](double value) { return std::isfinite(value); })
        && bounds[0] < bounds[1]
        && bounds[2] < bounds[3]
        && bounds[4] < bounds[5];
}

bool CropPlaneWidget::Impl::SetUnitNormal(CropVectorDouble3Array& worldNormal)
{
    const double length = vtkMath::Norm(worldNormal.data());
    if (!std::isfinite(length) || length <= kPlaneWidgetNormalEpsilon) {
        return false;
    }

    for (double& component : worldNormal) {
        component /= length;
    }
    return true;
}

CropInteractionPhase CropPlaneWidget::Impl::GetEventPhase(unsigned long eventId)
{
    switch (eventId) {
    case vtkCommand::StartInteractionEvent:
        // 按下选中尚未改变平面；只有后续 Interaction 才算有效拖拽。
        return CropInteractionPhase::Hover;
    case vtkCommand::InteractionEvent:
        return CropInteractionPhase::Dragging;
    case vtkCommand::EndInteractionEvent:
        return CropInteractionPhase::Released;
    default:
        return CropInteractionPhase::Idle;
    }
}

void CropPlaneWidget::Impl::AttachObservers()
{
    if (m_hasObservers) {
        return;
    }

    m_observerTags = {
        m_widget->AddObserver(vtkCommand::StartInteractionEvent, m_callbackCommand),
        m_widget->AddObserver(vtkCommand::InteractionEvent, m_callbackCommand),
        m_widget->AddObserver(vtkCommand::EndInteractionEvent, m_callbackCommand)
    };
    m_hasObservers = true;
}

void CropPlaneWidget::Impl::SetPlaneRep()
{
    if (!m_representation || !GetBoundsAreValid(m_referenceWorldBounds)) {
        return;
    }

    // VTK 平面控件通过 PlaceWidget bounds 推导显示面大小；这里取两个 halfExtent 的较大值，
    // 围绕当前 origin 构造轴对齐立方体作为可视范围，不保证是有向平面矩形的最小或精确包络。
    const double visualHalfExtent = std::max(
        m_currentWorldHalfExtents[0],
        m_currentWorldHalfExtents[1]);
    std::array<double, 6> visualWorldBounds = {
        m_currentWorldOrigin[0] - visualHalfExtent,
        m_currentWorldOrigin[0] + visualHalfExtent,
        m_currentWorldOrigin[1] - visualHalfExtent,
        m_currentWorldOrigin[1] + visualHalfExtent,
        m_currentWorldOrigin[2] - visualHalfExtent,
        m_currentWorldOrigin[2] + visualHalfExtent
    };
    m_representation->PlaceWidget(visualWorldBounds.data());
    m_representation->SetOrigin(m_currentWorldOrigin.data());
    m_representation->SetNormal(m_currentWorldNormal.data());
}

void CropPlaneWidget::Impl::OnWidgetEvent(unsigned long eventId)
{
    if(eventId==vtkCommand::StartInteractionEvent)static_cast<FeatureSupport::RoutedPlaneWidget*>(m_widget.GetPointer())->ReleaseInputFocus();
    if (!m_representation) {
        return;
    }

    double rawOrigin[3] = { 0.0, 0.0, 0.0 };
    double rawNormal[3] = { 0.0, 0.0, 1.0 };
    m_representation->GetOrigin(rawOrigin);
    m_representation->GetNormal(rawNormal);

    CropVectorDouble3Array worldOrigin = { rawOrigin[0], rawOrigin[1], rawOrigin[2] };
    CropVectorDouble3Array worldNormal = { rawNormal[0], rawNormal[1], rawNormal[2] };
    if (!SetUnitNormal(worldNormal)) {
        return;
    }

    m_currentWorldOrigin = worldOrigin;
    m_currentWorldNormal = worldNormal;
    if (m_planeCallback) {
        m_planeCallback(
            m_currentWorldOrigin,
            m_currentWorldNormal,
            GetEventPhase(eventId));
    }
}

CropPlaneWidget::CropPlaneWidget()
    : m_impl(std::make_unique<CropPlaneWidget::Impl>())
{
}

CropPlaneWidget::~CropPlaneWidget() = default;

CropPlaneWidget::CropPlaneWidget(CropPlaneWidget&&) noexcept = default;

CropPlaneWidget& CropPlaneWidget::operator=(CropPlaneWidget&&) noexcept = default;

bool CropPlaneWidget::SetInteractor(vtkRenderWindowInteractor* interactor, vtkRenderer* renderer)
{
    return m_impl->SetInteractor(interactor, renderer);
}

bool CropPlaneWidget::PrepareContext(CropPlaneWidget& staged, vtkRenderWindowInteractor* interactor, vtkRenderer* renderer) const
{
    auto& next = *staged.m_impl;
    next.m_preparing = true;
    next.m_widget->ManagesCursorOff();
    next.m_widget->ProcessEventsOff();
    next.m_referenceWorldBounds = m_impl->m_referenceWorldBounds;
    next.m_currentWorldHalfExtents = m_impl->m_currentWorldHalfExtents;
    next.m_currentWorldOrigin = m_impl->m_currentWorldOrigin;
    next.m_currentWorldNormal = m_impl->m_currentWorldNormal;
    if (GetEnabled()) {
        m_impl->m_representation->GetOrigin(next.m_currentWorldOrigin.data());
        m_impl->m_representation->GetNormal(next.m_currentWorldNormal.data());
    }
    if (!staged.SetInteractor(interactor, renderer)
        || (GetEnabled() && !staged.SetEnabled(true))) return false;
    next.m_planeCallback = m_impl->m_planeCallback;
    return true;
}

void CropPlaneWidget::CommitContext(CropPlaneWidget& staged) noexcept
{
    const bool managesCursor = m_impl->m_widget->GetManagesCursor();
    const bool processEvents = m_impl->m_widget->GetProcessEvents();
    m_impl.swap(staged.m_impl);
    staged.m_impl->m_planeCallback = nullptr;
    m_impl->m_preparing = false;
    m_impl->m_widget->SetManagesCursor(managesCursor);
    m_impl->m_widget->SetProcessEvents(processEvents);
}

void CropPlaneWidget::SetReferenceWorldBounds(const std::array<double, 6>& worldBounds)
{
    m_impl->SetReferenceWorldBounds(worldBounds);
}

void CropPlaneWidget::SetWidgetWorldPlane(
    const CropVectorDouble3Array& worldOrigin,
    const CropVectorDouble3Array& worldNormal,
    const std::array<double, 2>& worldHalfExtents)
{
    m_impl->SetWidgetWorldPlane(worldOrigin, worldNormal, worldHalfExtents);
}

bool CropPlaneWidget::GetCurrentWorldPlane(
    CropVectorDouble3Array& worldOrigin,
    CropVectorDouble3Array& worldNormal) const
{
    return m_impl->GetCurrentWorldPlane(worldOrigin, worldNormal);
}

void CropPlaneWidget::SetPlaneCallback(PlaneCallback callback)
{
    m_impl->SetPlaneCallback(std::move(callback));
}

bool CropPlaneWidget::SetEnabled(bool isEnabled)
{
    return m_impl->SetEnabled(isEnabled);
}

bool CropPlaneWidget::GetEnabled() const
{
    return m_impl->GetEnabled();
}

bool CropPlaneWidget::GetInputAccepted(int x,int y) const {
    if(!m_impl->m_isEnabled)return false;
    const auto interaction=m_impl->m_representation->GetInteractionState();
    m_impl->m_representation->SetInteractionState(vtkImplicitPlaneRepresentation::Moving);
    const bool hit=m_impl->m_representation->ComputeInteractionState(x,y)!=vtkImplicitPlaneRepresentation::Outside;
    m_impl->m_representation->SetInteractionState(interaction);return hit;
}
void CropPlaneWidget::StartGesture(){std::copy_n(m_impl->m_representation->GetOrigin(),3,m_impl->inputOrigin.begin());std::copy_n(m_impl->m_representation->GetNormal(),3,m_impl->inputNormal.begin());}
void CropPlaneWidget::CancelGesture(){m_impl->m_representation->SetOrigin(m_impl->inputOrigin.data());m_impl->m_representation->SetNormal(m_impl->inputNormal.data());static_cast<FeatureSupport::RoutedPlaneWidget*>(m_impl->m_widget.GetPointer())->StopGesture();}

void CropPlaneWidget::SetInputBindings(const std::vector<EffectiveBinding>& values){
    FeatureSupport::SetWidgetBindings(m_impl->m_widget,values,{
        {"crop.widget.select.drag",vtkWidgetEvent::Select},{"crop.widget.translate.drag",vtkWidgetEvent::Translate},
        {"crop.widget.translate.shift",vtkWidgetEvent::Translate},{"crop.widget.scale.drag",vtkWidgetEvent::Scale},
        {"crop.widget.translate.ctrl",vtkWidgetEvent::Translate}});
}
