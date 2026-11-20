// 测试用途：验证裁剪桥接层的视图启动、数据切换、阻塞恢复、重复请求和结果提交。
#include "CropBridgeTests.h"
#include "../TestDataPort.h"

#include "Algorithms/CropAlgorithm.h"
#include "Host/Internal/FeatureViewLease.h"
#include "Interaction/CropBridge.h"
#include "../RenderEffectTestAccess.h"
#include "Render/CropShaderController.h"
#include "Render/Strategies/IsoSurfaceStrategy.h"
#include "Render/Support/RenderFrameLifetime.h"
#include "Render/Contracts/OverlayService.h"

#include <vtkCamera.h>
#include <vtkCubeSource.h>
#include <vtkPointHandleRepresentation3D.h>
#include <vtkTextActor.h>
#include <vtkBoxRepresentation.h>
#include <vtkImplicitPlaneRepresentation.h>
#include <vtkMatrix4x4.h>
#include <vtkPropCollection.h>
#include <vtkTransform.h>
#include <vtkImageData.h>
#include <vtkCommand.h>
#include <vtkCallbackCommand.h>
#include <vtkRenderer.h>
#include <vtkPropCollection.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkSmartPointer.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <future>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <memory>
#include <thread>
#include <stdexcept>
#include <vector>

namespace {
CropInputSnapshot BuildGraphInput(
    TestDataPort& data,
    vtkImageData* image,
    const CropBoundsDouble6Array& bounds)
{
    const auto view = data.SetPrimaryImage(image);
    CropInputSnapshot input;
    if (!view) return input;
    input.graph = view->graph;
    input.binding = view->binding;
    input.data = view->data;
    input.inputModelBounds = bounds;
    input.image = view;
    return input;
}

class CropServiceStub final : public FeatureViewService {
public:
    CropServiceStub(
        const RenderInputStamp inputStamp,
        vtkSmartPointer<vtkRenderer> renderer)
        : m_inputStamp(inputStamp)
        , m_renderer(std::move(renderer))
        , m_strategy(std::make_shared<IsoSurfaceStrategy>())
    {
        auto cube = vtkSmartPointer<vtkCubeSource>::New();
        cube->Update();
        m_strategy->SetInputData(cube->GetOutput());
        (void)m_strategy->SetRenderInputStamp(m_inputStamp);
        m_strategy->AttachRenderer(m_renderer);
    }

    ~CropServiceStub() override
    {
        if (m_strategy && m_renderer) {
            m_strategy->DetachRenderer(m_renderer);
        }
    }

    bool SetInteracting(
        const InteractionSource& source,
        const bool isInteracting) override
    {
        if(!isInteracting&&isCleanupFailing)return false;
        const auto sourceIt = std::find(
            m_sources.begin(), m_sources.end(), source);
        if (isInteracting && sourceIt == m_sources.end()) {
            m_sources.push_back(source);
        }
        else if (!isInteracting && sourceIt != m_sources.end()) {
            m_sources.erase(sourceIt);
        }
        return true;
    }
    bool isCleanupFailing=false;
    bool GetIsInteracting() const { return !m_sources.empty(); }
    std::optional<std::array<double, 16>>
        GetModelToWorld() const override
    {
        return std::array<double, 16>{
            1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0,
            0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0 };
    }
    std::optional<std::array<double, 3>> GetWorldPosition(
        const std::array<double, 3>& modelPosition) const override
    {
        return modelPosition;
    }
    std::optional<RenderInputStamp>
        GetRenderInputStamp() const override
    {
        return m_inputStamp;
    }

    bool AttachRenderEffect(std::shared_ptr<RenderEffect> effect) override
    {
        if (!effect || !m_effect.expired() || !m_strategy) {
            return false;
        }
        if (!m_strategy->SetRenderInputStamp(m_inputStamp)
            || !m_strategy->AttachRenderEffect(
                effect, RenderBindingUse::Current)) {
            return false;
        }
        m_effect = std::dynamic_pointer_cast<CropShaderEffect>(effect);
        ++attachCount;
        return !m_effect.expired();
    }

    bool DetachRenderEffect(const RenderEffect* effect) override
    {
        auto current = m_effect.lock();
        if (!current || current.get() != effect || !m_strategy
            || !m_strategy->DetachRenderEffect(effect)) {
            return false;
        }
        m_effect.reset();
        ++detachCount;
        return true;
    }

    bool SetRenderInputStamp(const RenderInputStamp inputStamp)
    {
        m_inputStamp = inputStamp;
        return m_strategy
            && m_strategy->SetRenderInputStamp(inputStamp);
    }

    RenderInternal::EffectState GetEffectStateInternal() const
    {
        const auto effect = m_effect.lock();
        return effect ? effect->GetState() : RenderInternal::EffectState{};
    }
    bool GetPointVisible(const std::array<double,3>& point) const {
        const auto effect=m_effect.lock();return !effect||effect->GetPointVisible(m_inputStamp,point);
    }
    bool SetRenderNeeded() override
    {
        ++dirtyCount;
        if(isDirtyFailing)throw std::runtime_error("Injected repaint failure.");
        return true;
    }

    bool StartCandidate(RenderInputStamp stamp) {
        const auto effect=m_effect.lock();if(!effect||m_candidate)return false;
        auto cube=vtkSmartPointer<vtkCubeSource>::New();cube->Update();
        auto candidate=std::make_shared<IsoSurfaceStrategy>();
        candidate->SetInputData(cube->GetOutput());
        if(!candidate->SetRenderInputStamp(stamp)
            ||!candidate->AttachRenderEffect(effect,RenderBindingUse::Candidate))return false;
        candidate->AttachRenderer(m_renderer);m_candidate=std::move(candidate);return true;
    }
    RenderInternal::EffectState GetCandidateState() const {return GetInternalEffectState(m_candidate.get());}
    RenderInternal::EffectState GetCurrentState() const {return GetInternalEffectState(m_strategy);}
    bool SetCandidateView() {
        if(!m_candidate||GetInternalEffectState(m_candidate.get()).status!=RenderInternal::EffectStatus::Committed
            ||!m_candidate->SetRenderEffectUse(RenderBindingUse::Current))return false;
        m_strategy->DetachRenderer(m_renderer);m_retiring=std::move(m_strategy);m_strategy=std::move(m_candidate);
        m_inputStamp=m_strategy->GetRenderInputStamp();return true;
    }
    void ClearCandidate() {if(m_candidate)m_candidate->DetachRenderer(m_renderer);m_candidate.reset();}
    void CompleteCandidate() {m_retiring.reset();}

    int attachCount = 0;
    int detachCount = 0;
    int dirtyCount = 0;
    bool isDirtyFailing=false;

private:
    RenderInputStamp m_inputStamp;
    vtkSmartPointer<vtkRenderer> m_renderer;
    std::shared_ptr<IsoSurfaceStrategy> m_strategy;
    std::shared_ptr<IsoSurfaceStrategy> m_candidate,m_retiring;
    std::weak_ptr<CropShaderEffect> m_effect;
    std::vector<InteractionSource> m_sources;
};

bool SendWidgetInput(
    vtkRenderer* renderer,
    vtkRenderWindowInteractor* interactor,
    const int moveOffset = 8,
    const bool isReleased = true,
    const bool isMoveSent = true,
    const double faceX = 3.0)
{
    if (!renderer || !interactor) {
        return false;
    }
    renderer->SetWorldPoint(faceX, 1.5, 1.5, 1.0);
    renderer->WorldToDisplay();
    const auto* displayPoint = renderer->GetDisplayPoint();
    const int x = static_cast<int>(displayPoint[0]);
    const int y = static_cast<int>(displayPoint[1]);
    interactor->SetEventPosition(x, y);
    interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent);
    if (isMoveSent) {
        interactor->SetEventPosition(x + moveOffset, y);
        interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
    }
    if (isReleased) {
        interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
    }
    return true;
}

bool SendPlaneInput(
    vtkRenderer* renderer,
    vtkRenderWindowInteractor* interactor,
    const int moveOffset)
{
    if (!renderer || !interactor) {
        return false;
    }
    renderer->SetWorldPoint(1.5, 1.5, 1.5, 1.0);
    renderer->WorldToDisplay();
    const auto* displayPoint = renderer->GetDisplayPoint();
    const int x = static_cast<int>(displayPoint[0]);
    const int y = static_cast<int>(displayPoint[1]);
    interactor->SetEventPosition(x, y);
    interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent);
    interactor->SetEventPosition(x + moveOffset, y);
    interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
    interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
    return true;
}

bool SendShaderCommit(
    CropBridge& bridge,
    vtkRenderWindow* renderWindow)
{
    if (!renderWindow) {
        return false;
    }
    renderWindow->Render();
    return bridge.SendShaderCommit();
}
}

namespace {
class FocusInteractor final : public vtkRenderWindowInteractor {
public:
    static FocusInteractor* New()
    {
        auto* interactor = new FocusInteractor;
        interactor->InitializeObjectBase();
        return interactor;
    }
    vtkTypeMacro(FocusInteractor, vtkRenderWindowInteractor);
    using vtkRenderWindowInteractor::GrabFocus;
    using vtkRenderWindowInteractor::ReleaseFocus;
};

struct Fixture final {
    TestDataPort data;
    vtkSmartPointer<vtkImageData> image=vtkSmartPointer<vtkImageData>::New();
    vtkSmartPointer<vtkRenderer> renderer=vtkSmartPointer<vtkRenderer>::New();
    vtkSmartPointer<vtkRenderWindow> window=vtkSmartPointer<vtkRenderWindow>::New();
    vtkSmartPointer<FocusInteractor> interactor=vtkSmartPointer<FocusInteractor>::New();
    enum class LeaseMode { None, Internal, RequiredEmpty, RequiredExpired };
    CropInputSnapshot input;
    std::shared_ptr<CropServiceStub> service;
    CropViewRequest view;
    CropBridge bridge;
    bool ready=false;
    explicit Fixture(LeaseMode mode=LeaseMode::None,
        std::shared_ptr<HostInternal::FeatureViewLease> internal={}) {
        image->SetDimensions(4,4,4);image->AllocateScalars(VTK_FLOAT,1);
        std::fill_n(static_cast<float*>(image->GetScalarPointer()),64,1.0f);
        input=BuildGraphInput(data,image,{0,3,0,3,0,3});
        window->SetOffScreenRendering(1);window->SetSize(200,200);window->AddRenderer(renderer);
        interactor->SetRenderWindow(window);
        service=std::make_shared<CropServiceStub>(RenderInputStamp{input.data->self},renderer);
        view={interactor,renderer,service,{service}};
        if(mode==LeaseMode::Internal){
            view.requiresInternalLease=true;
            view.internalLease=internal;
        }else if(mode==LeaseMode::RequiredEmpty){
            view.requiresInternalLease=true;
        }else if(mode==LeaseMode::RequiredExpired){
            view.requiresInternalLease=true;
            std::weak_ptr<const HostInternal::FeatureViewLease> expired;
            {
                auto temporary=std::make_shared<HostInternal::FeatureViewLease>(std::this_thread::get_id());
                expired=temporary;
            }
            view.internalLease=expired;
        }
        ready=bridge.StartView(view)&&bridge.SetCropInput(input);
        renderer->ResetCamera(input.inputModelBounds.data());window->Render();
    }
    ~Fixture() {bridge.CancelPending();bridge.ClearBindings();service.reset();window->Finalize();}
};
bool Check(bool value,const char* message) {if(!value)std::cerr<<"Bridge: "<<message<<'\n';return value;}
bool Flush(CropBridge& bridge,vtkRenderWindow* window) {
    for(int frame=0;frame<40&&bridge.GetShaderTickNeeded();++frame) {window->Render();bridge.SendShaderCommit();}
    return !bridge.GetShaderTickNeeded();
}
bool Deliver(CropBridge& bridge) {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    do {
        if(bridge.SendBuildResult())return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while(std::chrono::steady_clock::now()<deadline);
    return false;
}
CropEditRequest Request(CropBridge& bridge,CropEditKind kind,CropNodeId node) {
    const auto history=bridge.GetHistory();CropEditRequest request;
    request.documentId=history.documentId;request.requestId=CropHistory::CreateNodeId();
    request.expectedRevision=history.stateRevision;request.kind=kind;request.nodeId=node;
    request.operation.boxToInputModelMatrix={3,0,0,1.5,0,3,0,1.5,0,0,3,1.5,0,0,0,1};
    return request;
}
CropEditAdmission Append(CropBridge& bridge,CropNodeId parent) {return bridge.SendRequest(Request(bridge,CropEditKind::Append,parent));}

bool GetInputCancelRetry() {
    Fixture f;if(!f.ready||!f.bridge.SwitchCropBox())return false;
    const auto nodes=f.bridge.GetHistory().totalNodeCount;
    InteractionEvent event;event.eventKind=InteractionEventKind::PrimaryPress;
    if(!f.bridge.SendWidgetInput(event).isSucceeded||!f.bridge.GetInputGestureActive())return false;
    f.service->isCleanupFailing=true;event.eventKind=InteractionEventKind::Cancel;
    const auto failed=f.bridge.SendWidgetInput(event);
    f.service->isCleanupFailing=false;
    if(!Check(!failed.isSucceeded&&failed.isHandled&&failed.isPropagationStopped
        &&f.bridge.GetInputGestureActive(),"失败取消丢失原生控件捕获"))return false;
    f.service->isCleanupFailing=false;
    return Check(f.bridge.SendWidgetInput(event).isSucceeded&&!f.bridge.GetInputGestureActive()
        &&f.bridge.GetHistory().totalNodeCount==nodes,"重试取消未完成或产生裁剪历史");
}
bool GetWidgetAndSiblingEdits() {
    Fixture f;if(!f.ready||!f.bridge.SwitchCropBox())return false;
    if(!Check(SendWidgetInput(f.renderer,f.interactor)&&!f.bridge.GetShaderTickNeeded()
        &&f.bridge.GetHistory().totalNodeCount==1,"None release created a node"))return false;
    if(!f.bridge.SetCropMode(CropRemovalMode::KeepInside))return false;
    if(!Check(SendWidgetInput(f.renderer,f.interactor,0)&&!f.bridge.GetShaderTickNeeded()
        &&!f.service->GetIsInteracting(),"zero-distance box drag created history or retained interaction"))return false;
    if(!SendWidgetInput(f.renderer,f.interactor))return false;
    const auto a=f.bridge.GetHistory().requestedHead;
    if(!Check(f.bridge.GetHistory().totalNodeCount==1&&f.bridge.GetShaderTickNeeded()&&f.service->GetIsInteracting(),
        "Released published a node before shader preparation"))return false;
    if(!Flush(f.bridge,f.window))return false;
    if(!Check(f.bridge.GetHistory().appliedHead==a&&!f.service->GetIsInteracting(),"first release failed"))return false;
    if(!f.bridge.SetCropMode(CropRemovalMode::None)||f.bridge.GetShaderTickNeeded())return false;
    if(!f.bridge.SetCropMode(CropRemovalMode::RemoveInside)||!Flush(f.bridge,f.window))return false;
    const auto b=f.bridge.GetHistory().appliedHead;const auto root=f.bridge.GetHistory().rootNodeId;
    if(!Check(a!=b&&f.bridge.GetNode(a)->parentNodeId==root&&f.bridge.GetNode(b)->parentNodeId==root
        &&f.bridge.GetNode(a)->operation->removalMode==CropRemovalMode::KeepInside
        &&f.bridge.GetHistory().totalNodeCount==3,"mode change overwrote original operation"))return false;
    if(!f.bridge.SetCropNode(root)||!Flush(f.bridge,f.window))return false;
    if(!Check(f.bridge.GetHistory().appliedHead==root&&f.bridge.GetCropHistory().nodeCount==0,
        "empty Root table was not applied"))return false;
    if(!Check(!f.bridge.NextCrop(),"ambiguous redo silently chose a branch"))return false;
    if(!f.bridge.SetCropNode(b)||!Flush(f.bridge,f.window))return false;
    const auto shaderRevision=f.service->GetEffectStateInternal().activeRevision;
    if(!Check(f.bridge.SetCropNode(b)&&!f.bridge.GetShaderTickNeeded()
        &&f.service->GetEffectStateInternal().activeRevision==shaderRevision&&!f.bridge.SetCropNode(0),"node selection identity/no-op"))return false;
    if(!f.bridge.PreviousCrop()||!Flush(f.bridge,f.window))return false;
    const auto zeroRevision=f.service->GetEffectStateInternal().activeRevision;const auto attaches=f.service->attachCount;
    if(!Check(f.bridge.ExitCrop()&&f.bridge.StartView(f.view)&&f.service->attachCount==attaches
        &&f.service->GetEffectStateInternal().activeRevision==zeroRevision,"Root reentry lost the zero-operation binding"))return false;
    return true;
}

bool GetWidgetInputSource()
{
    Fixture f;
    if (!f.ready || !f.bridge.SetCropMode(CropRemovalMode::KeepInside)) return false;
    const auto root = f.bridge.GetHistory().rootNodeId;
    const auto drag = [&](int pixels) -> CropNodeId {
        if (!f.bridge.SwitchCropBox()) return 0;
        f.window->Render();
        const auto before = f.bridge.GetHistory().appliedHead;
        if (!SendWidgetInput(f.renderer, f.interactor, pixels) || !Flush(f.bridge, f.window)) return 0;
        const auto after = f.bridge.GetHistory().appliedHead;
        return after == before ? 0 : after;
    };
    const auto getKept = [&](CropNodeId head) -> std::optional<bool> {
        std::vector<CropOpItem> path;
        for (auto node = f.bridge.GetNode(head); node && node->operation; node = f.bridge.GetNode(node->parentNodeId))
            path.insert(path.begin(), *node->operation);
        const auto table = CropAlgorithm::BuildPredicateTable(path, path.size());
        if (!table.isSucceeded || !table.predicateTable) return {};
        return CropAlgorithm::GetPointKept(*table.predicateTable, path.size(), {2.9f, 1.5f, 1.5f});
    };
    const auto narrow = drag(-24);
    const auto wide = drag(8);
    if (!Check(narrow && wide && getKept(narrow) == false && getKept(wide) == true
        && f.bridge.GetNode(wide)->parentNodeId == root,
        "widening the box did not recover a point removed by the previous preview")) return false;

    CropResultRecord published;
    published.resultId = CropHistory::CreateNodeId();
    published.status = CropResultStatus::Published;
    published.nodeId = narrow;
    published.sourceRevision = f.input.data->self;
    published.scopeId = f.data.CreateDataEntityId();
    published.outputRevision = {f.data.CreateDataEntityId(), 1};
    published.recipeRevision = {f.data.CreateDataEntityId(), 1};
    if (!Check(!f.bridge.SetInputSource(published.outputRevision) && f.bridge.GetInputSourceNode() == root,
        "an unpublished crop output became the input")) return false;
    auto second = published;
    second.resultId = CropHistory::CreateNodeId();
    second.outputRevision.generation = 2;
    f.bridge.SetResults({published, second});

    const auto unpinned = f.bridge.SendRequest(Request(f.bridge, CropEditKind::Append, narrow));
    if (!unpinned || !Flush(f.bridge, f.window)) return false;
    if (!Check(!f.bridge.GetParentOutput(unpinned.nodeId), "an ambiguous history parent chose a catalog output")) return false;

    if (!f.bridge.SetInputSource(second.outputRevision)) return false;
    const auto child = drag(12);
    if (!f.bridge.SetInputSource(published.outputRevision)) return false;
    const auto sibling = drag(16);
    if (!Check(child && sibling && f.bridge.GetNode(child)->parentNodeId == narrow
        && f.bridge.GetNode(sibling)->parentNodeId == narrow && getKept(sibling) == false,
        "the explicit crop input was lost or the previous child was applied twice")) return false;
    if (!Check(f.bridge.GetParentOutput(child) == second.outputRevision
        && f.bridge.GetParentOutput(sibling) == published.outputRevision,
        "siblings from the same parent node lost their exact selected output revisions")) return false;
    auto replacement = Request(f.bridge, CropEditKind::Replace, child);
    replacement.operation = *f.bridge.GetNode(child)->operation;
    replacement.operation.boxToInputModelMatrix[3] += .1;
    const auto replaced = f.bridge.SendRequest(replacement);
    if (!replaced || !Flush(f.bridge, f.window)) return false;
    if (!Check(replaced.nodeId != child && f.bridge.GetParentOutput(replaced.nodeId) == second.outputRevision,
        "replacing a child rebound it to the current output selection")) return false;

    f.bridge.SetResults({published});
    if (!Check(!f.bridge.GetParentOutput(child) && !f.bridge.GetParentOutput(replaced.nodeId)
        && f.bridge.GetParentOutput(unpinned.nodeId) == published.outputRevision,
        "releasing the pinned output rebound the child to a different revision")) return false;
    if (!f.bridge.SetInputSource(std::nullopt)) return false;
    const auto reset = drag(20);
    return Check(reset && f.bridge.GetNode(reset)->parentNodeId == root && getKept(reset) == true,
        "restoring the original input did not restore its full available range");
}

bool GetPageBoxGeometryAfterDrag()
{
    Fixture f;
    if (!f.ready || !f.bridge.SwitchCropBox() || !f.bridge.SetCropMode(CropRemovalMode::KeepInside)) return false;
    auto request = Request(f.bridge, CropEditKind::Append, f.bridge.GetHistory().rootNodeId);
    request.operation.boxToInputModelMatrix = {1,0,0,1.5,0,.8,0,1.5,0,0,.7,1.5,0,0,0,1};
    const auto page = f.bridge.SendRequest(request, false, true);
    if (!page.isAccepted || !Flush(f.bridge, f.window)) return false;
    const double oldRightFace = request.operation.boxToInputModelMatrix[3] + request.operation.boxToInputModelMatrix[0];
    if (!SendWidgetInput(f.renderer, f.interactor, 14, true, true, oldRightFace) || !Flush(f.bridge, f.window)) return false;
    const auto head = f.bridge.GetHistory().appliedHead;
    const auto edited = f.bridge.GetNode(head);
    if (!Check(head != page.nodeId && edited && edited->operation, "page box drag did not commit an edit")) return false;
    const auto& matrix = edited->operation->boxToInputModelMatrix;
    return Check(f.bridge.GetAppliedPageDraftAnchor() == page.nodeId
        && std::abs(matrix[0] - 1.) > 1e-4 && std::abs(matrix[3] - matrix[0] - .5) < 1e-6
        && std::abs(matrix[5] - .8) < 1e-6 && std::abs(matrix[10] - .7) < 1e-6,
        "box drag must retain the exact page dimensions on untouched axes and anchor the opposite face");
}

bool GetPlaneAfterRoiPublication()
{
    Fixture f;
    if (!f.ready || !f.bridge.SwitchCropBox() || !f.bridge.SetCropMode(CropRemovalMode::KeepInside)) return false;
    const auto root = f.bridge.GetHistory().rootNodeId;
    const auto box = f.bridge.SendRequest(Request(f.bridge, CropEditKind::Append, root), false, true);
    if (!box || !Flush(f.bridge, f.window) || !f.bridge.ExitCrop()) return false;

    CropResultRecord roiResult;
    roiResult.resultId = CropHistory::CreateNodeId();
    roiResult.nodeId = root;
    roiResult.sourceRevision = f.input.data->self;
    roiResult.inputRoi = DataRevisionRef{f.data.CreateDataEntityId(), 1};
    roiResult.scopeId = f.data.CreateDataEntityId();
    f.bridge.SetResults({roiResult});
    if (!Check(f.bridge.GetAppliedPageDraftAnchor() == box.nodeId, "pending publication released the page draft")) return false;
    roiResult.status = CropResultStatus::Published;
    roiResult.outputRevision = {f.data.CreateDataEntityId(), 1};
    roiResult.recipeRevision = {f.data.CreateDataEntityId(), 1};
    f.bridge.SetResults({roiResult});
    if (!Check(f.bridge.GetAppliedPageDraftAnchor() == 0 && f.bridge.GetNode(box.nodeId).has_value(),
        "ROI publication did not settle the page draft while keeping history")) return false;

    if (!f.bridge.StartView(f.view) || !f.bridge.SwitchCropPlane()
        || !f.bridge.SetCropMode(CropRemovalMode::KeepInside)) return false;
    auto plane = Request(f.bridge, CropEditKind::Append, root);
    plane.operation.geometryType = CropShape::Plane;
    plane.operation.planeCenterInInputModel = {1., 1.5, 1.5};
    plane.operation.planeNormalInInputModel = {1., 0., 0.};
    const auto exact = f.bridge.SendRequest(plane, false, true);
    if (!Check(exact.isAccepted && Flush(f.bridge, f.window), "plane preview rejected after ROI publication")) return false;
    f.bridge.SetResults({roiResult});
    const auto history = f.bridge.GetHistory();
    auto* props = f.renderer->GetViewProps();
    props->InitTraversal();
    while (auto* prop = props->GetNextProp()) {
        if (auto* rep = vtkImplicitPlaneRepresentation::SafeDownCast(prop)) {
            const auto* origin = rep->GetOrigin();
            const auto* normal = rep->GetNormal();
            return Check(history.appliedHead == exact.nodeId && history.results.size() == 1
                && f.bridge.GetAppliedPageDraftAnchor() == exact.nodeId
                && std::abs(origin[0] - 1.) < 1e-8 && std::abs(origin[1] - 1.5) < 1e-8
                && std::abs(origin[2] - 1.5) < 1e-8
                && std::abs(normal[0] - 1.) < 1e-8 && std::abs(normal[1]) < 1e-8 && std::abs(normal[2]) < 1e-8,
                "plane preview did not keep its draft or apply the exact pose to the widget");
        }
    }
    return Check(false, "exact plane widget missing");
}

bool GetCurvedWidgetHistory() {
    for(const auto shape:{CropShape::Sphere,CropShape::Cylinder}) {
        Fixture f;if(!f.ready)return false;
        const bool switched=shape==CropShape::Sphere?f.bridge.SwitchCropSphere():f.bridge.SwitchCropCylinder();
        if(!switched||!f.bridge.SetCropMode(CropRemovalMode::KeepInside))return false;
        f.window->Render();
        f.renderer->SetWorldPoint(1.5,shape==CropShape::Sphere?1.5:3.0,1.5,1);f.renderer->WorldToDisplay();
        const auto* point=f.renderer->GetDisplayPoint();const int x=static_cast<int>(point[0]),y=static_cast<int>(point[1]);
        f.interactor->SetEventPosition(x,y);f.interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent);
        f.interactor->SetEventPosition(x+10,y);f.interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
        f.interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
        if(!Flush(f.bridge,f.window))return false;
        const auto history=f.bridge.GetHistory();const auto node=f.bridge.GetNode(history.appliedHead);
        if(!Check(node&&node->operation&&node->operation->geometryType==shape&&history.totalNodeCount==2
            &&!f.service->GetIsInteracting(),"curve mouse release did not enter the common immutable history pipeline"))return false;
        if(!f.bridge.SetCropMode(CropRemovalMode::RemoveInside)||!Flush(f.bridge,f.window))return false;
        const auto sibling=f.bridge.GetNode(f.bridge.GetHistory().appliedHead);
        if(!Check(sibling&&sibling->parentNodeId==history.rootNodeId&&sibling->nodeId!=node->nodeId
            &&node->operation->removalMode==CropRemovalMode::KeepInside&&f.bridge.ExitCrop(),"curve mode replacement overwrote its original branch"))return false;
    }
    return true;
}

bool GetBuildNotificationDoesNotBlockOwner()
{
    Fixture f;
    if(!f.ready)return false;
    const auto edit=Append(f.bridge,f.bridge.GetHistory().rootNodeId);
    if(!edit.isAccepted || !Flush(f.bridge,f.window))return false;
    std::promise<void> entered, release;
    const auto enteredFuture=entered.get_future();
    const auto released=release.get_future().share();
    f.bridge.SetWorkAvailable([&]{entered.set_value();released.wait();});
    int callbacks=0;
    bool succeeded=false;
    if(!f.bridge.BuildCropResult(edit.nodeId,[&](CropMaterializationCandidate result){
        ++callbacks;
        succeeded=result.isSucceeded;
    }))return false;
    const bool notified=enteredFuture.wait_for(std::chrono::seconds(3))==std::future_status::ready;
    std::promise<void> ownerReturned;
    auto ownerDone=ownerReturned.get_future();
    auto watchdog=std::async(std::launch::async,[&]{
        (void)ownerDone.wait_for(std::chrono::seconds(1));
        release.set_value();
    });
    const bool premature=f.bridge.SendBuildResult();
    const bool pending=callbacks==0;
    ownerReturned.set_value();
    watchdog.get();
    return Check(notified && !premature && pending && Deliver(f.bridge) && succeeded && callbacks==1,
        "B23-04: owner must defer publication while the worker notification is blocked");
}

bool GetBranchesAndFrozenBuilds() {
    Fixture f;if(!f.ready)return false;const auto root=f.bridge.GetHistory().rootNodeId;
    const auto a=Append(f.bridge,root),b=Append(f.bridge,a.nodeId),c=Append(f.bridge,b.nodeId),d=Append(f.bridge,a.nodeId);
    if(!Check(a.isAccepted&&b.isAccepted&&c.isAccepted&&d.isAccepted&&Flush(f.bridge,f.window),"queued branches failed"))return false;
    if(!Check(f.bridge.GetHistory().totalNodeCount==5&&f.bridge.GetNode(c.nodeId)->parentNodeId==b.nodeId
        &&f.bridge.GetNode(d.nodeId)->parentNodeId==a.nodeId,"GPU queue truncated a branch"))return false;
    bool captured=false;
    if(!f.bridge.BuildCropResult(c.nodeId,[&](CropMaterializationCandidate result) {
        captured=result.isSucceeded&&result.sourceRevision==f.input.data->self&&result.operations.size()==3
            &&result.operations[0].operationIndex==a.nodeId&&result.operations[1].operationIndex==b.nodeId
            &&result.operations[2].operationIndex==c.nodeId;
    }))return false;
    const auto busy=Append(f.bridge,d.nodeId);
    if(!Check(!busy.isAccepted&&busy.failureReason==CropFailure::Busy&&Deliver(f.bridge)&&captured
        &&f.bridge.GetHistory().appliedHead==d.nodeId,"explicit build freezes branch C while editing branch D is locked"))return false;
    const auto e=Append(f.bridge,d.nodeId);
    if(!Check(e.isAccepted&&Flush(f.bridge,f.window)&&f.bridge.GetHistory().appliedHead==e.nodeId,
        "branch editing resumes after build completion"))return false;
    bool noOperations=false;
    if(!Check(!f.bridge.BuildCropResult(root,[&](CropMaterializationCandidate result) {noOperations=result.failureReason==CropFailure::NoCropOperations;})
        &&noOperations,"Root build did not distinguish NoCropOperations"))return false;
    const auto count=f.bridge.GetHistory().totalNodeCount;
    auto other=BuildGraphInput(f.data,f.image,f.input.inputModelBounds);
    if(!Check(!f.bridge.SetCropInput(other)&&f.bridge.GetSource().data->self==f.input.data->self
        &&f.bridge.GetHistory().totalNodeCount==count,"document Root changed to a later binding"))return false;
    bool cancelled=false;
    if(!f.bridge.BuildCropResult(c.nodeId,[&](CropMaterializationCandidate result) {cancelled=result.isCancelled&&!result.isSucceeded;})
        ||!f.bridge.CancelPending()||!Deliver(f.bridge))return false;
    return Check(cancelled&&f.bridge.GetHistory().totalNodeCount==count,"build cancellation destroyed history");
}

bool GetExitWithSourcePreview()
{
    Fixture f;
    if (!f.ready) return false;
    const auto baseline = f.renderer->GetViewProps()->GetNumberOfItems();
    if (!f.bridge.SwitchCropBox()) return false;
    f.window->Render();
    const auto count = f.renderer->GetViewProps()->GetNumberOfItems();
    if (!Check(count > baseline, "box ink never attached to the reference renderer")) return false;
    auto prepared = f.bridge.BuildSourceCommit(f.bridge.GetHistory().rootNodeId, false);
    if (!prepared || !f.bridge.GetSourceCommitReady(*prepared)) return false;
    const auto dirty = f.service->dirtyCount;
    const bool bindingsReleased = f.bridge.ClearBindings();
    if (!Check(!bindingsReleased && f.bridge.ExitCrop() && !f.bridge.GetCropActive()
        && f.renderer->GetViewProps()->GetNumberOfItems() == baseline && f.service->dirtyCount > dirty
        && f.bridge.GetSourceCommitReady(*prepared),
        "a staged source commit blocked removal of the box and all its renderer props")) return false;
    prepared.reset();
    if (!f.bridge.StartView(f.view) || !f.bridge.SwitchCropPlane()) return false;
    f.window->Render();
    return Check(f.renderer->GetViewProps()->GetNumberOfItems() > baseline && f.bridge.ExitCrop()
        && f.renderer->GetViewProps()->GetNumberOfItems() == baseline,
        "plane X-ray props survived Exit after reentry");
}

bool GetExitAndRebind() {
    Fixture f;if(!f.ready||!f.bridge.SwitchCropBox()||!f.bridge.SetCropMode(CropRemovalMode::KeepInside))return false;
    if(!SendWidgetInput(f.renderer,f.interactor))return false;
    const auto requested=f.bridge.GetHistory().requestedHead;
    if(!Check(f.bridge.ExitCrop()&&f.bridge.GetShaderTickNeeded()&&Flush(f.bridge,f.window)
        &&f.bridge.GetHistory().appliedHead==requested&&!f.bridge.GetCropActive(),"Exit discarded an accepted release"))return false;
    const auto oldRevision=f.service->GetEffectStateInternal().activeRevision;const auto oldDetach=f.service->detachCount;
    if(!Check(f.bridge.StartView(f.view)&&!f.bridge.GetShaderTickNeeded()&&f.service->GetEffectStateInternal().activeRevision==oldRevision,
        "same-view reentry rebuilt committed history"))return false;
    auto occupied=std::make_shared<CropServiceStub>(RenderInputStamp{f.input.data->self},f.renderer);
    auto blockedView=f.view;blockedView.referenceService=occupied;blockedView.targetServices={occupied};
    CropBridge blocker;
    if(!blocker.StartView(blockedView)||!Check(!f.bridge.StartView(blockedView)&&f.service->detachCount==oldDetach
        &&f.bridge.GetHistory().appliedHead==requested,"failed target attachment changed current history"))return false;
    blocker.ClearBindings();
    if(!Check(f.bridge.StartView(blockedView)&&f.service->detachCount==oldDetach&&f.bridge.GetShaderTickNeeded(),
        "rebind retired old target before readiness"))return false;
    if(!Check(f.bridge.CancelPending()&&occupied->detachCount==2&&f.service->detachCount==oldDetach
        &&f.service->GetEffectStateInternal().activeRevision==oldRevision,"explicit rebind cancellation did not restore old target"))return false;
    if(!f.bridge.StartView(blockedView)||!Flush(f.bridge,f.window))return false;
    if(!Check(f.service->detachCount==oldDetach+1&&occupied->GetEffectStateInternal().status==RenderInternal::EffectStatus::Committed,
        "rebind did not atomically hand over targets"))return false;
    const auto history=f.bridge.GetHistory();
    if(!f.bridge.ClearBindings())return false;
    if(!Check(f.bridge.GetHistory().appliedHead==history.appliedHead&&f.bridge.GetHistory().totalNodeCount==history.totalNodeCount,
        "view detach destroyed the document"))return false;
    return Check(f.bridge.StartView(blockedView)&&Flush(f.bridge,f.window),"detached document did not replay history");
}

bool GetWidgetRebindTransaction(bool shaderRebind)
{
    Fixture f;
    if (!f.ready || !f.bridge.SwitchCropBox() || !f.bridge.SetCropMode(CropRemovalMode::KeepInside)) return false;
    if (shaderRebind) {
        const auto initial = Append(f.bridge, f.bridge.GetHistory().rootNodeId);
        if (!initial || !Flush(f.bridge, f.window)) return false;
    }
    const auto effect = f.bridge.GetViewEffect(f.service.get());
    const auto revision = f.service->GetEffectStateInternal().activeRevision;
    const auto applied = f.bridge.GetHistory().appliedHead;

    vtkNew<vtkRenderer> nextRenderer;
    const auto service = shaderRebind
        ? std::make_shared<CropServiceStub>(RenderInputStamp{f.input.data->self}, nextRenderer)
        : f.service;
    auto next = f.view;
    next.renderer = nextRenderer;
    next.referenceService = service;
    next.targetServices = {service};

    InteractionEvent press;
    press.eventKind = InteractionEventKind::PrimaryPress;
    f.bridge.SendWidgetInput(press);
    if (!SendWidgetInput(f.renderer, f.interactor, 12, false)
        || !f.bridge.GetInputGestureActive() || !f.service->GetIsInteracting()) return false;

    std::vector<vtkProp*> originalProps;
    vtkSmartPointer<vtkBoxRepresentation> box;
    auto* props = f.renderer->GetViewProps();
    props->InitTraversal();
    while (auto* prop = props->GetNextProp()) {
        originalProps.push_back(prop);
        if (auto* candidate = vtkBoxRepresentation::SafeDownCast(prop)) box = candidate;
    }
    if (!box) return false;
    vtkNew<vtkTransform> pose;
    box->GetTransform(pose);
    std::array<double, 16> oldPose;
    vtkMatrix4x4::DeepCopy(oldPose.data(), pose->GetMatrix());

    int focused = 0, ordinary = 0;
    vtkNew<vtkCallbackCommand> focus, observer;
    focus->SetClientData(&focused);
    observer->SetClientData(&ordinary);
    const auto count = [](vtkObject*, unsigned long, void* data, void*) { ++*static_cast<int*>(data); };
    focus->SetCallback(count);
    observer->SetCallback(count);
    const auto focusTag = f.interactor->AddObserver(vtkCommand::UserEvent, focus);
    const auto ordinaryTag = f.interactor->AddObserver(vtkCommand::UserEvent, observer);
    f.interactor->GrabFocus(focus);
    const auto checkOld = [&] {
        f.interactor->InvokeEvent(vtkCommand::UserEvent);
        vtkNew<vtkTransform> current;
        box->GetTransform(current);
        return ordinary == 0 && focused > 0 && f.bridge.GetInputGestureActive()
            && f.service->GetIsInteracting() && f.bridge.GetHistory().appliedHead == applied
            && f.bridge.GetViewEffect(f.service.get()) == effect
            && f.service->GetEffectStateInternal().activeRevision == revision
            && props->GetNumberOfItems() == static_cast<int>(originalProps.size())
            && std::all_of(originalProps.begin(), originalProps.end(),
                [&](vtkProp* prop) {return f.renderer->HasViewProp(prop);})
            && std::equal(oldPose.begin(), oldPose.end(), current->GetMatrix()->GetData());
    };

    const bool preflight = !f.bridge.StartView(next) && checkOld();
    f.window->AddRenderer(nextRenderer);
    f.renderer->SetViewport(0, 0, 0.5, 1);
    nextRenderer->SetViewport(0.5, 0, 1, 1);
    bool accepted = !shaderRebind || f.bridge.StartView(next);
    if (shaderRebind && accepted) {
        for (int frame = 0; frame < 40 && service->GetEffectStateInternal().status != RenderInternal::EffectStatus::Ready; ++frame)
            f.window->Render();
        accepted = service->GetEffectStateInternal().status == RenderInternal::EffectStatus::Ready;
    }

    // Fail after the renderer has accepted at least one candidate prop. The
    // candidate used a valid explicit renderer when preparation began.
    struct Injection {
        vtkRenderer* renderer;
        int baseline;
        bool fired = false;
    } injection{nextRenderer, nextRenderer->GetViewProps()->GetNumberOfItems()};
    vtkNew<vtkCallbackCommand> reject;
    reject->SetClientData(&injection);
    reject->SetCallback([](vtkObject* caller, unsigned long, void* data, void*) {
        auto& state = *static_cast<Injection*>(data);
        auto* props = vtkPropCollection::SafeDownCast(caller);
        const int count = props->GetNumberOfItems();
        if (!state.fired && count > state.baseline
            && vtkBoxRepresentation::SafeDownCast(props->GetItemAsObject(count - 1))) {
            state.fired = true;
            state.renderer->InteractiveOff();
        }
    });
    const auto rejectTag = nextRenderer->GetViewProps()->AddObserver(vtkCommand::ModifiedEvent, reject);
    const bool rejected = accepted && !(shaderRebind ? f.bridge.SendShaderCommit() : f.bridge.StartView(next));
    nextRenderer->GetViewProps()->RemoveObserver(rejectTag);
    const bool rolledBack = rejected && injection.fired && checkOld()
        && nextRenderer->GetViewProps()->GetNumberOfItems() == injection.baseline
        && !f.bridge.GetShaderTickNeeded() && (!shaderRebind || !f.bridge.GetViewEffect(service.get()));

    f.interactor->ReleaseFocus();
    nextRenderer->InteractiveOn();
    // The original native gesture must still complete through the same observers.
    f.interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
    const bool continued = f.bridge.GetShaderTickNeeded() && Flush(f.bridge, f.window)
        && f.bridge.GetHistory().appliedHead != applied && !f.bridge.GetInputGestureActive();
    f.bridge.SendWidgetInput(press);
    ordinary = 0;
    f.interactor->GrabFocus(focus);
    const bool retried = f.bridge.StartView(next) && (!shaderRebind || Flush(f.bridge, f.window))
        && f.renderer->GetViewProps()->GetNumberOfItems() < static_cast<int>(originalProps.size())
        && nextRenderer->GetViewProps()->GetNumberOfItems() > injection.baseline;
    f.interactor->InvokeEvent(vtkCommand::UserEvent);
    const bool releasedFocus = ordinary == 1 && !f.bridge.GetInputGestureActive();
    f.interactor->ReleaseFocus();
    f.interactor->RemoveObserver(focusTag);
    f.interactor->RemoveObserver(ordinaryTag);
    return Check(preflight, "preflight rejection changed active gesture or focus")
        && Check(releasedFocus, "successful handoff retained old gesture capture")
        && Check(rolledBack, "partially mounted candidate changed the live renderer, pose, focus, gesture or effect")
        && Check(continued, "old gesture could not finish after rollback")
        && Check(retried, "candidate did not move to the explicitly requested renderer on retry");
}

bool GetQueuedModesAndLag() {
    Fixture f;if(!f.ready||!f.bridge.SwitchCropBox()||!f.bridge.SetCropMode(CropRemovalMode::KeepInside))return false;
    auto foreign=f.input.data->self;++foreign.generation;f.service->SetRenderInputStamp({foreign});
    if(!SendWidgetInput(f.renderer,f.interactor))return false;
    const auto original=f.bridge.GetHistory().requestedHead;
    if(!Check(f.bridge.GetHistory().totalNodeCount==1&&f.bridge.GetShaderTickNeeded()&&f.service->GetIsInteracting(),
        "lagging render input dropped a release"))return false;
    if(!f.bridge.SetCropMode(CropRemovalMode::RemoveInside))return false;
    const auto removed=f.bridge.GetHistory().requestedHead;
    if(!f.bridge.SetCropMode(CropRemovalMode::KeepInside))return false;
    const auto kept=f.bridge.GetHistory().requestedHead;
    if(!f.service->SetRenderInputStamp({f.input.data->self})||!Flush(f.bridge,f.window))return false;
    if(!Check(f.bridge.GetHistory().totalNodeCount==4&&f.bridge.GetHistory().appliedHead==kept
        &&f.bridge.GetNode(removed)->operation->removalMode==CropRemovalMode::RemoveInside
        &&f.bridge.GetNode(original)->operation->removalMode==CropRemovalMode::KeepInside&&!f.service->GetIsInteracting(),
        "queued modes were collapsed or mutated"))return false;
    if(!SendWidgetInput(f.renderer,f.interactor)||!Flush(f.bridge,f.window))return false;
    return Check(f.bridge.GetNode(f.bridge.GetHistory().appliedHead)->parentNodeId==f.bridge.GetHistory().rootNodeId,
        "next release used the last mode preview as its input");
}

bool GetShapeSequenceAndRoot() {
    Fixture f;if(!f.ready||!f.bridge.SetCropMode(CropRemovalMode::KeepInside))return false;
    const std::array<bool,8> planes={true,true,false,false,true,false,true,false};
    std::vector<CropNodeId> nodes;
    const auto root=f.bridge.GetHistory().rootNodeId;
    for(std::size_t index=0;index<planes.size();++index) {
        if(!(planes[index]?f.bridge.SwitchCropPlane():f.bridge.SwitchCropBox()))return false;
        f.window->Render();
        if(!(planes[index]?SendPlaneInput(f.renderer,f.interactor,8+static_cast<int>(index)):
            SendWidgetInput(f.renderer,f.interactor,8+static_cast<int>(index)))||!Flush(f.bridge,f.window))return false;
        nodes.push_back(f.bridge.GetHistory().appliedHead);
        if(f.bridge.GetHistory().totalNodeCount!=index+2) {
            std::cerr<<"Mixed sequence index="<<index<<" nodes="<<f.bridge.GetHistory().totalNodeCount
                <<" requested="<<f.bridge.GetHistory().requestedHead<<" applied="<<f.bridge.GetHistory().appliedHead<<'\n';
            return false;
        }
        const auto node=f.bridge.GetNode(nodes.back());
        if(!Check(node && node->parentNodeId == root && node->operation->geometryType==(planes[index]?CropShape::Plane:CropShape::Box),
            "mixed widget sequence changed the shape or chained a preview implicitly"))return false;
    }
    if (!f.bridge.PreviousCrop() || !Flush(f.bridge,f.window) || f.bridge.GetHistory().appliedHead != root)
        return Check(false, "undo did not return to the common input");
    const auto zeroRevision=f.service->GetEffectStateInternal().activeRevision;
    if(!f.bridge.ExitCrop()||!f.bridge.StartView(f.view)||!f.bridge.SwitchCropPlane()
        ||!f.bridge.SetCropMode(CropRemovalMode::KeepInside))return false;
    f.window->Render();
    if(!SendPlaneInput(f.renderer,f.interactor,18)||!Flush(f.bridge,f.window))return false;
    if(!Check(f.bridge.GetHistory().totalNodeCount==10&&f.bridge.GetNode(nodes.back()).has_value()
        &&f.bridge.GetNode(f.bridge.GetHistory().appliedHead)->parentNodeId==root
        &&f.service->GetEffectStateInternal().activeRevision>zeroRevision,"Root append deleted prior sibling branches"))return false;
    // 无有效移动、尚未 Released 的拖拽在 Exit 时不能进入命令队列。
    if(!f.bridge.SwitchCropBox())return false;f.window->Render();
    const auto count=f.bridge.GetHistory().totalNodeCount;
    if(!SendWidgetInput(f.renderer,f.interactor,8,false)||!f.bridge.ExitCrop())return false;
    f.interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
    return Check(!f.bridge.GetShaderTickNeeded()&&f.bridge.GetHistory().totalNodeCount==count&&!f.service->GetIsInteracting(),
        "Exit during an unfinished drag created history");
}

bool GetPruneAndMultiviewFailure() {
    Fixture f;if(!f.ready)return false;
    auto second=std::make_shared<CropServiceStub>(RenderInputStamp{f.input.data->self},f.renderer);
    auto multi=f.view;multi.targetServices.push_back(second);
    if(!f.bridge.StartView(multi))return false;
    const auto root=f.bridge.GetHistory().rootNodeId;
    const auto a=Append(f.bridge,root);if(!Flush(f.bridge,f.window))return false;
    const auto aRevision=f.service->GetEffectStateInternal().activeRevision;
    const auto b=Append(f.bridge,a.nodeId);
    auto prune=Request(f.bridge,CropEditKind::Prune,0);prune.prune.nodeIds={a.nodeId};
    prune.prune.fallback=CropPruneFallback::NearestSurvivingAncestor;
    if(!Check(!f.bridge.SendRequest(prune).isAccepted,"prune bypassed an accepted preview"))return false;
    // 一个目标在 prepare 期间失去输入；其它目标必须保持此前已应用版本。
    auto foreign=f.input.data->self;++foreign.generation;second->SetRenderInputStamp({foreign});
    f.window->Render();f.bridge.SendShaderCommit();
    if(!Check(f.bridge.GetOutcome(b.requestId)->status==CropEditStatus::Failed&&!f.bridge.GetNode(b.nodeId)
        &&f.bridge.GetHistory().appliedHead==a.nodeId&&f.service->GetEffectStateInternal().activeRevision==aRevision,
        "failed required View partially committed history"))return false;
    second->SetRenderInputStamp({f.input.data->self});
    // 换一组干净 binding 重放，保留失败前树；再检查 Root 零 uniform 同步提交。
    if(!f.bridge.ClearBindings()||!f.bridge.StartView(multi)||!Flush(f.bridge,f.window))return false;
    CropResultRecord result;result.resultId=CropHistory::CreateNodeId();result.nodeId=a.nodeId;
    result.status=CropResultStatus::Building;result.sourceRevision=f.input.data->self;
    f.bridge.SetResults({result});
    prune=Request(f.bridge,CropEditKind::Prune,0);prune.prune.nodeIds={a.nodeId};prune.prune.fallback=CropPruneFallback::NearestSurvivingAncestor;
    if(!Check(f.bridge.GetPruneImpact(prune.prune).failureReason==CropFailure::Busy
        &&!f.bridge.SendRequest(prune).isAccepted,"Building path allowed prune"))return false;
    f.bridge.SetResults({});
    prune.expectedRevision=f.bridge.GetHistory().stateRevision;prune.requestId=CropHistory::CreateNodeId();
    const auto accepted=f.bridge.SendRequest(prune);if(!accepted.isAccepted)return false;
    if(!Check(f.bridge.GetNode(a.nodeId).has_value(),"prune deleted before fallback preview"))return false;
    f.window->Render();const auto dirty1=f.service->dirtyCount,dirty2=second->dirtyCount;
    if(!f.bridge.SendShaderCommit())return false;
    return Check(!f.bridge.GetNode(a.nodeId)&&f.bridge.GetHistory().appliedHead==root
        &&f.service->dirtyCount==dirty1+1&&second->dirtyCount==dirty2+1
        &&f.bridge.GetOutcome(accepted.requestId)->prune.deletedCount==1,
        "all-View Root fallback/prune commit failed");
}

bool GetDiscardPublishedRootDraft()
{
    Fixture f;
    if (!f.ready) return false;
    const auto root = f.bridge.GetHistory().rootNodeId;
    const auto published = Append(f.bridge, root);
    if (!published || !Flush(f.bridge, f.window)) return false;
    CropResultRecord result;
    result.resultId = CropHistory::CreateNodeId();
    result.status = CropResultStatus::Published;
    result.nodeId = published.nodeId;
    result.sourceRevision = f.input.data->self;
    result.scopeId = f.data.CreateDataEntityId();
    result.outputRevision = {f.data.CreateDataEntityId(), 1};
    result.recipeRevision = {f.data.CreateDataEntityId(), 1};
    f.bridge.SetResults({result});
    auto edit = Request(f.bridge, CropEditKind::Append, root);
    edit.operation.geometryType = CropShape::Plane;
    edit.operation.planeNormalInInputModel = {1,0,0};
    edit.operation.planeCenterInInputModel = {0.3,0,0};
    const auto draft = f.bridge.SendRequest(edit, false, true);
    if (!draft || !Flush(f.bridge, f.window)) return false;
    const auto renderUntil = [&](CropNodeId node) {
        f.window->Render();
        for (int poll = 0; poll < 1000; ++poll) {
            RenderFrameLifetime::PollAll();
            if (f.bridge.GetHistory().renderedHead == node) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };
    const std::array<double,3> sample{0.25,0,0};
    if (!Check(renderUntil(draft.nodeId) && !f.service->GetPointVisible(sample),
        "the draft never clipped the witness point")) return false;
    if (!f.bridge.SwitchCropBox() || !f.bridge.SetCropMode(CropRemovalMode::KeepInside)
        || !SendWidgetInput(f.renderer, f.interactor)) return false;
    const auto widget = f.bridge.GetHistory().requestedHead;
    if (!Check(widget && widget != draft.nodeId && f.bridge.GetShaderTickNeeded(),
        "the VTK widget release did not queue a sibling draft")) return false;
    if (!f.bridge.ExitCrop() || !Flush(f.bridge, f.window)) return false;
    auto discard = Request(f.bridge, CropEditKind::Prune, 0);
    discard.prune.nodeIds = f.bridge.GetDraftNodes(draft.nodeId);
    if (!Check(discard.prune.nodeIds == std::vector<CropNodeId>{draft.nodeId, widget},
        "queued widget draft lost page ownership after Exit")) return false;
    discard.prune.fallback = CropPruneFallback::NearestSurvivingAncestor;
    if (!Check(f.bridge.SendRequest(discard).failureReason == CropFailure::ReturnToSourceRequired,
        "ordinary bridge prune allowed a silent Root fallback")) return false;
    const auto admitted = f.bridge.SendRequest(discard, true);
    if (!admitted || !Flush(f.bridge, f.window) || !renderUntil(root)) return false;
    const auto history = f.bridge.GetHistory();
    return Check(history.appliedHead == root && history.renderedHead == root
        && f.service->GetPointVisible(sample) && !f.bridge.GetCropActive()
        && !f.bridge.GetNode(draft.nodeId) && !f.bridge.GetNode(widget) && f.bridge.GetNode(published.nodeId).has_value()
        && history.results.size() == 1 && history.results.front().outputRevision == result.outputRevision,
        "discard failed to present uncropped input while retaining the published result");
}

bool GetActualRenderedHead() {
    Fixture f;if(!f.ready)return false;
    const auto wait=[&](const std::function<bool()>& done) {
        for(int poll=0;poll<1000;++poll) {
            RenderFrameLifetime::PollAll();if(done())return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done();
    };
    const auto root=f.bridge.GetHistory().rootNodeId;const auto a=Append(f.bridge,root);
    if(!Flush(f.bridge,f.window))return false;
    if(!Check(f.bridge.GetHistory().appliedHead==a.nodeId&&f.bridge.GetHistory().renderedHead!=a.nodeId,
        "shader commit was mistaken for a rendered frame"))return false;
    const auto pending=f.bridge.GetViewStateInternal(f.service.get());
    if(!Check(pending&&pending->appliedHead==a.nodeId&&pending->requestedHead==a.nodeId
        &&pending->renderedHead!=a.nodeId&&pending->isRenderPending&&!f.bridge.GetViewStateInternal(nullptr),
        "per-view state reported a committed node as already presented"))return false;
    f.window->Render();
    // A completed fence can certify the node while an older queued frame is
    // still outstanding. The completed-frame assertion below requires
    // pending==0, so wait for that same observable state instead of
    // renderedHead alone (pre-existing intermittent failure on 2026-11-14).
    if(!Check(wait([&]{
            const auto state=f.bridge.GetViewStateInternal(f.service.get());
            return f.bridge.GetHistory().renderedHead==a.nodeId
                &&state&&state->renderedHead==a.nodeId&&!state->isRenderPending;
        }),"presented GPU frame did not map back to its node"))return false;
    const auto presented=f.bridge.GetViewStateInternal(f.service.get());
    if(!Check(presented&&presented->renderedHead==a.nodeId&&!presented->isRenderPending,
        "per-view state did not observe its completed frame"))return false;
    auto editB=Request(f.bridge,CropEditKind::Append,a.nodeId);editB.operation.geometryType=CropShape::Plane;
    editB.operation.planeNormalInInputModel={1,0,0};editB.operation.planeCenterInInputModel={0.3,0,0};
    const auto b=f.bridge.SendRequest(editB);if(!b||!Flush(f.bridge,f.window))return false;
    if(!Check(f.bridge.GetHistory().appliedHead==b.nodeId&&f.bridge.GetHistory().renderedHead==a.nodeId,
        "applied head did not remain separate from the last rendered head"))return false;
    if(!Check(f.service->GetPointVisible({0.25,0,0}),"unpresented edit changed business picking before its frame"))return false;
    const std::vector<CropVectorDouble3Array> samples{{0.2,0,0},{0.3,0,0},{0.4,0,0}};
    const auto oldPrecision=f.bridge.GetPreviewPrecision(f.service.get(),samples);
    if(!Check(oldPrecision.failureReason==CropFailure::None&&oldPrecision.renderedHead==a.nodeId
        &&oldPrecision.keptCount==3,"precision query adopted an unpresented node"))return false;
    f.window->SwapBuffersOff();f.window->Render();
    if(!wait([&]{return !f.service->GetEffectStateInternal().isRenderPending;}))return false;
    if(!Check(f.bridge.GetHistory().renderedHead==a.nodeId,"back-buffer validation was reported as presented"))return false;
    if(!Check(f.service->GetPointVisible({0.25,0,0}),"candidate/back-buffer frame changed picking"))return false;
    f.window->SwapBuffersOn();f.window->Render();
    if(!wait([&]{return f.bridge.GetHistory().renderedHead==b.nodeId;}))return false;
    if(!Check(!f.service->GetPointVisible({0.25,0,0})&&f.service->GetPointVisible({0.4,0,0}),
        "presented crop did not reject its hidden side for business picking"))return false;
    const auto precision=f.bridge.GetPreviewPrecision(f.service.get(),samples);
    if(!Check(precision.failureReason==CropFailure::None&&precision.renderedHead==b.nodeId
        &&precision.coordinates.isAvailable&&precision.keptCount==1&&precision.removedCount==1
        &&precision.boundaryBandCount==1&&precision.precisionNotMetCount==0
        &&f.bridge.GetPreviewPrecision(f.service.get(),std::vector<CropVectorDouble3Array>(257)).failureReason==CropFailure::ResourceLimit,
        "presented precision query failed kept/removed/band or sample budget"))return false;
    auto tiny=Request(f.bridge,CropEditKind::Append,b.nodeId);tiny.operation.geometryType=CropShape::Sphere;
    tiny.operation.centerInInputModel={0.4,0,0};tiny.operation.radius=1e-10;
    const auto rejected=f.bridge.SendRequest(tiny);if(!rejected)return false;
    f.window->Render();(void)f.bridge.SendShaderCommit();
    const auto outcome=f.bridge.GetOutcome(rejected.requestId);
    if(!Check(outcome&&outcome->failureReason==CropFailure::PrecisionNotMet
        &&!f.bridge.GetNode(rejected.nodeId)&&f.bridge.GetHistory().appliedHead==b.nodeId,
        "unresolvable preview advanced history or lost PrecisionNotMet"))return false;
    auto failFrame=vtkSmartPointer<vtkCallbackCommand>::New();
    failFrame->SetCallback([](vtkObject* source,unsigned long,void*,void*){source->InvokeEvent(vtkCommand::ErrorEvent);});
    const auto failedTag=f.window->AddObserver(vtkCommand::EndEvent,failFrame,1.0);
    f.window->Render();f.window->RemoveObserver(failedTag);
    if(!Check(wait([&]{return f.bridge.GetHistory().renderedHead==0;})&&!f.service->GetPointVisible({0.4,0,0}),
        "failed presented frame retained a stale known predicate for picking"))return false;
    f.window->Render();if(!wait([&]{return f.bridge.GetHistory().renderedHead==b.nodeId;}))return false;
    auto different=f.input.data->self;++different.generation;
    if(!f.service->SetRenderInputStamp({different}))return false;
    auto prepared=f.bridge.BuildSourceCommit(root,false);
    if(!prepared||!f.service->StartCandidate({f.input.data->self}))return false;
    f.window->SwapBuffersOff();f.window->Render();f.window->SwapBuffersOn();
    RenderFrameLifetime::PollAll();
    if(!f.service->SetCandidateView()||!f.bridge.GetSourceCommitReady(*prepared))return false;
    f.bridge.SetSourceCommit(std::move(*prepared));f.service->CompleteCandidate();
    if(!Check(f.bridge.GetHistory().appliedHead==root&&f.bridge.GetHistory().renderedHead!=root,
        "candidate replay incorrectly became a rendered Root on adoption"))return false;
    if(!Check(!f.service->GetPointVisible({0.25,0,0}),"Root adoption opened picking before a Root frame was presented"))return false;
    f.window->Render();
    return Check(wait([&]{return f.bridge.GetHistory().renderedHead==root;})&&f.service->GetPointVisible({0.25,0,0}),"zero-node Root uniform did not produce a completed Root frame");
}

bool GetArchiveSourceValidation() {
    Fixture f;if(!f.ready)return false;
    const auto originalRoot=f.bridge.GetHistory().rootNodeId;
    const auto a=Append(f.bridge,originalRoot);if(!a||!Flush(f.bridge,f.window))return false;
    const auto archive=f.bridge.GetArchive();
    if(!archive.imageGeometry||archive.sourceType!=f.input.data->type||archive.coordinateFrame.empty()||archive.maskSourceRevision)return false;
    const auto rejected=[&](CropDocumentArchive bad,CropFailure expected) {
        CropBridge candidate;if(!candidate.SetCropInput(f.input))return false;const auto before=candidate.GetHistory();
        std::vector<CropNodeMapping> mappings;
        return candidate.SetArchive(bad,mappings)==expected&&candidate.GetHistory().documentId==before.documentId
            &&candidate.GetHistory().rootNodeId==before.rootNodeId&&candidate.GetHistory().totalNodeCount==1&&mappings.empty();
    };
    auto bad=archive;bad.imageGeometry->spacing[0]*=2;
    if(!Check(rejected(bad,CropFailure::SourceMismatch),"archive with changed Root geometry was accepted"))return false;
    bad=archive;bad.maskSourceRevision=archive.sourceRevision;
    if(!Check(rejected(bad,CropFailure::SourceMismatch),"archive with changed Root mask identity was accepted"))return false;
    bad=archive;bad.coordinateFrame="LPS";
    if(!Check(rejected(bad,CropFailure::SourceMismatch),"archive with changed coordinate frame was accepted"))return false;
    bad=archive;bad.nodes.back().operation->geometryType=static_cast<CropShape>(99);
    if(!Check(rejected(bad,CropFailure::BadInput),"archive with unknown geometry was accepted"))return false;
    CropBridge restored;if(!restored.SetCropInput(f.input))return false;std::vector<CropNodeMapping> mappings;
    if(restored.SetArchive(archive,mappings)!=CropFailure::None)return false;
    const auto history=restored.GetHistory();
    const auto mapped=std::find_if(mappings.begin(),mappings.end(),[&](const auto& item){return item.archivedNodeId==a.nodeId;});
    if(!Check(history.documentId!=f.bridge.GetHistory().documentId&&history.rootNodeId!=originalRoot
        &&mappings.size()==archive.nodes.size()&&mapped!=mappings.end()&&mapped->nodeId==history.appliedHead
        &&restored.GetNode(mapped->nodeId)->parentNodeId==history.rootNodeId&&history.results.empty(),
        "archive did not allocate fresh runtime identities and preserve its parent relation"))return false;
    auto same=archive;
    if(!CropHistory::GetArchivesSame(archive,same))return false;
    same.nodes.back().operation->height+=1;
    if(!Check(!CropHistory::GetArchivesSame(archive,same),"archive request equality ignored a serialized geometry field"))return false;
    auto mask=vtkSmartPointer<vtkImageData>::New();mask->CopyStructure(f.input.image->image);mask->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    const auto count=static_cast<std::size_t>(mask->GetNumberOfPoints());auto* bytes=static_cast<unsigned char*>(mask->GetScalarPointer());
    std::fill(bytes,bytes+count,255);bytes[0]=0;
    TestDataPort maskedData;const auto maskedView=maskedData.SetPrimaryImage(f.input.image->image,mask);
    if(!maskedView)return false;
    auto maskedInput=f.input;maskedInput.graph=maskedView->graph;maskedInput.binding=maskedView->binding;
    maskedInput.data=maskedView->data;maskedInput.image=maskedView;
    CropBridge maskedSource,maskedRestored;
    if(!maskedSource.SetCropInput(maskedInput)||!maskedRestored.SetCropInput(maskedInput))return false;
    const auto maskedArchive=maskedSource.GetArchive();
    std::vector<CropNodeMapping> maskedMappings;
    return Check(maskedArchive.maskSourceRevision==maskedArchive.sourceRevision
        &&maskedRestored.SetArchive(maskedArchive,maskedMappings)==CropFailure::None
        &&maskedRestored.GetArchive().maskSourceRevision==maskedArchive.maskSourceRevision
        &&maskedRestored.GetSource().image->validityMask->GetScalarComponentAsDouble(0,0,0,0)==0,
        "masked Root archive failed to preserve its exact mask identity and domain");
}

bool GetSourcePreviewCommit() {
    auto lease=std::make_shared<HostInternal::FeatureViewLease>(std::this_thread::get_id());
    Fixture f(Fixture::LeaseMode::Internal,lease);if(!f.ready)return false;
    const auto root=f.bridge.GetHistory().rootNodeId;
    const auto a=Append(f.bridge,root);if(!Flush(f.bridge,f.window))return false;
    auto other=f.input.data->self;++other.generation;
    if(!f.service->SetRenderInputStamp({other}))return false;
    const auto oldState=f.service->GetCurrentState();const auto oldHead=f.bridge.GetHistory().appliedHead;
    auto abandoned=f.bridge.BuildSourceCommit(root,false);
    if(!Check(abandoned&&f.bridge.GetSourceCommitReady(*abandoned)&&f.service->StartCandidate({f.input.data->self}),
        "Root candidate preparation"))return false;
    f.window->Render();
    if(!Check(f.service->GetCandidateState().status==RenderInternal::EffectStatus::Committed
        &&f.service->GetCurrentState().activeRevision==oldState.activeRevision
        &&f.bridge.GetHistory().appliedHead==oldHead,"candidate preview changed current source/head"))return false;
    f.service->ClearCandidate();abandoned.reset();
    if(!Check(f.bridge.GetHistory().appliedHead==a.nodeId&&f.service->GetCurrentState().activeRevision==oldState.activeRevision,
        "abandoned source candidate changed applied state"))return false;
    auto prepared=f.bridge.BuildSourceCommit(root,false);
    if(!prepared||!f.service->StartCandidate({f.input.data->self}))return false;
    f.window->Render();
    if(!f.service->SetCandidateView()||!f.bridge.GetSourceCommitReady(*prepared))return false;
    // Host 的数据提交线性化点之后，即使业务 lease 刚停也必须完成无失败接管。
    if(!lease->StopLease())return false;
    f.bridge.SetSourceCommit(std::move(*prepared));f.service->CompleteCandidate();
    return Check(f.bridge.GetHistory().appliedHead==root&&f.bridge.GetHistory().totalNodeCount==2
        &&f.service->GetEffectStateInternal().activeRevision==f.service->GetCurrentState().activeRevision,
        "source commit did not adopt prepared Root without discarding history");
}

bool GetStoppedLeaseCleanup() {
    auto lease=std::make_shared<HostInternal::FeatureViewLease>(std::this_thread::get_id());
    Fixture f(Fixture::LeaseMode::Internal,lease);if(!f.ready)return false;
    const auto a=Append(f.bridge,f.bridge.GetHistory().rootNodeId);if(!Flush(f.bridge,f.window))return false;
    const auto b=Append(f.bridge,a.nodeId);
    if(!lease->StopLease()||!f.bridge.ClearBindings())return false;
    if(!Check(f.bridge.GetOutcome(b.requestId)->status==CropEditStatus::Cancelled&&f.bridge.GetHistory().appliedHead==a.nodeId,
        "stopped lease could not finalize accepted request cancellation"))return false;
    return Check(f.bridge.ClearDocument()&&f.bridge.GetHistory().documentId==0,"empty closed document retained Root");
}

class GeometryPort final : public OverlayService {
public:
    bool isFailing=false;
    std::function<void()> onFailure;
    int attachCount=0;
    vtkRenderer* renderer = nullptr;
    std::vector<std::shared_ptr<FeatureOverlay>> attached;
    bool AttachOverlay(std::shared_ptr<FeatureOverlay> overlay) override {
        ++attachCount;
        if (renderer) {
            overlay->AttachRenderer(renderer);
            FeatureOverlayState projection;
            projection.cursor = {1.5, 1.5, 1.5};
            overlay->SetOverlayState(projection);
        }
        attached.push_back(std::move(overlay));
        if(isFailing && onFailure)onFailure();
        return !isFailing;
    }
    void RemoveOverlay(std::shared_ptr<FeatureOverlay> overlay) noexcept override {
        if (renderer) overlay->DetachRenderer(renderer);
        attached.erase(std::remove(attached.begin(),attached.end(),overlay),attached.end());
    }
    void ClearOverlays() noexcept override {
        if (renderer) for (const auto& overlay : attached) overlay->DetachRenderer(renderer);
        attached.clear();
    }
};
bool GetPageCurveGeometryAfterDrag(CropShape shape)
{
    Fixture f;
    if (!f.ready) return false;
    vtkNew<vtkRenderer> slice;
    f.renderer->SetViewport(0, 0, 0.5, 1);
    slice->SetViewport(0.5, 0, 1, 1);
    f.window->SetSize(400, 200);
    f.window->AddRenderer(slice);
    for (auto* renderer : {f.renderer.GetPointer(), slice.GetPointer()}) {
        renderer->GetActiveCamera()->ParallelProjectionOn();
        renderer->ResetCamera(f.input.inputModelBounds.data());
    }
    auto primaryOverlay = std::make_shared<GeometryPort>();
    auto sliceOverlay = std::make_shared<GeometryPort>();
    primaryOverlay->renderer = f.renderer;
    sliceOverlay->renderer = slice;
    f.view.geometryTargets = {{HostRenderViewRole::Primary3D, f.service, primaryOverlay, "primary"},
        {HostRenderViewRole::TopDownSlice, f.service, sliceOverlay, "slice"}};
    const bool sphere = shape == CropShape::Sphere;
    if (!f.bridge.StartView(f.view)
        || !(sphere ? f.bridge.SwitchCropSphere() : f.bridge.SwitchCropCylinder())
        || !f.bridge.SetCropMode(CropRemovalMode::KeepInside)) return false;

    const auto hud = [](vtkRenderer* renderer) {
        auto* props = renderer->GetViewProps();
        for (props->InitTraversal(); auto* prop = props->GetNextProp();) {
            auto* text = vtkTextActor::SafeDownCast(prop);
            if (text && text->GetVisibility() && text->GetInput()
                && std::string_view{text->GetInput()}.find(u8"半径：") == 0) return std::string{text->GetInput()};
        }
        return std::string{};
    };
    constexpr double cylinderHeight = 0.8;
    const auto hudMatches = [&](double radius, double height) {
        std::ostringstream expected;
        expected << std::fixed << std::setprecision(2) << u8"半径：" << radius << " mm";
        if (!sphere) expected << u8"  长度：" << height << u8" mm\n轴向：(0.00, 0.60, 0.80)";
        return hud(f.renderer) == expected.str() && hud(slice) == expected.str();
    };
    const std::string defaults = sphere ? u8"半径：1.50 mm"
        : u8"半径：1.50 mm  长度：3.00 mm\n轴向：(0.00, 0.00, 1.00)";
    if (!Check(hud(f.renderer) == defaults && hud(slice) == defaults,
        "curve defaults differ between the reference and slice")) return false;

    const auto root = f.bridge.GetHistory().rootNodeId;
    auto request = Request(f.bridge, CropEditKind::Append, root);
    request.operation.geometryType = shape;
    request.operation.centerInInputModel = {1.5, 1.5, 1.5};
    request.operation.radius = 0.85;
    request.operation.height = cylinderHeight;
    request.operation.axisInInputModel = {0.0, 3.0, 4.0};
    const auto exact = f.bridge.SendRequest(std::move(request), false, true);
    if (!Check(exact && Flush(f.bridge, f.window) && hudMatches(0.85, cylinderHeight),
        "exact curve dimensions did not reach both HUDs")) return false;
    f.window->Render();

    const auto toPixel = [](vtkRenderer* renderer, const CropVectorDouble3Array& p) {
        renderer->SetWorldPoint(p[0], p[1], p[2], 1.0);
        renderer->WorldToDisplay();
        const auto* display = renderer->GetDisplayPoint();
        return std::array<int, 2>{static_cast<int>(std::lround(display[0])), static_cast<int>(std::lround(display[1]))};
    };
    // Pick the sphere's rim away from its existing VTK handle. For the cylinder
    // locate the actual radial handle, after the exact radius and axis changed.
    CropVectorDouble3Array radiusPoint{0.65, 1.5, 1.5};
    if (!sphere) {
        bool found = false;
        auto* props = f.renderer->GetViewProps();
        for (props->InitTraversal(); auto* prop = props->GetNextProp();) {
            auto* handle = vtkPointHandleRepresentation3D::SafeDownCast(prop);
            if (!handle || !handle->GetVisibility()) continue;
            CropVectorDouble3Array point{};
            handle->GetWorldPosition(point.data());
            const double dx = point[0] - 1.5, dy = point[1] - 1.5, dz = point[2] - 1.5;
            if (std::abs(std::hypot(dx, dy, dz) - 0.85) < 1e-6 && std::abs(0.6 * dy + 0.8 * dz) < 1e-6) {
                radiusPoint = point;
                found = true;
                break;
            }
        }
        if (!Check(found, "exact cylinder radial handle was missing")) return false;
    }
    const auto pixel = toPixel(f.renderer, radiusPoint);
    InteractionEvent event;
    event.viewId = "primary";
    event.eventKind = InteractionEventKind::PrimaryPress;
    event.x = pixel[0];
    event.y = pixel[1];
    if (!Check(f.bridge.GetInputAccepted(event) && f.bridge.SendWidgetInput(event).isSucceeded,
        "3D curve pick was not routed")) return false;
    f.interactor->SetEventPosition(pixel[0], pixel[1]);
    f.interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent);
    const auto center = toPixel(f.renderer, {1.5, 1.5, 1.5});
    f.interactor->SetEventPosition(pixel[0] + (pixel[0] >= center[0] ? 12 : -12), pixel[1]);
    f.interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
    f.interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
    if (!Flush(f.bridge, f.window)) return false;
    const auto after3D = f.bridge.GetNode(f.bridge.GetHistory().appliedHead);
    if (!Check(after3D && after3D->operation && after3D->nodeId != exact.nodeId
        && std::abs(after3D->operation->radius - 0.85) > 1e-4, "3D radius gesture did not commit")) return false;

    event.viewId = "slice";
    const auto radius = after3D->operation->radius;
    const auto edge = toPixel(slice, {1.5 + radius, 1.5, 1.5});
    event.x = edge[0];
    event.y = edge[1];
    if (!Check(f.bridge.GetSliceInputAccepted(event) && f.bridge.SendWidgetInput(event).isSucceeded,
        "cut curve edge was not accepted in XY")) return false;
    event.eventKind = InteractionEventKind::PointerMove;
    // Enlarge the cylinder before the cap test so the 4^3 sample grid
    // contains retained voxels while the short, oblique cap is visible.
    event.x += sphere ? -10 : 10;
    if (!f.bridge.SendWidgetInput(event).isSucceeded) return false;
    event.eventKind = InteractionEventKind::PrimaryRelease;
    if (!f.bridge.SendWidgetInput(event).isSucceeded || !Flush(f.bridge, f.window)) return false;
    const auto afterSlice = f.bridge.GetNode(f.bridge.GetHistory().appliedHead);
    if (!Check(afterSlice && afterSlice->operation && afterSlice->nodeId != after3D->nodeId
        && (sphere ? afterSlice->operation->radius < radius : afterSlice->operation->radius > radius)
        && hudMatches(afterSlice->operation->radius, cylinderHeight)
        && f.bridge.GetAppliedPageDraftAnchor() == exact.nodeId && !f.service->GetIsInteracting(),
        "XY radius gesture did not update the docked draft and HUDs")) return false;

    auto applied = afterSlice;
    if (!sphere) {
        const auto cap = toPixel(slice, {1.5, 1.5 + cylinderHeight * 0.5 / 0.6, 1.5});
        event.eventKind = InteractionEventKind::PrimaryPress;
        event.x = cap[0];
        event.y = cap[1];
        if (!Check(f.bridge.GetSliceInputAccepted(event) && f.bridge.SendWidgetInput(event).isSucceeded,
            "visible cylinder cap was not accepted in XY")) return false;
        event.eventKind = InteractionEventKind::PrimaryRelease;
        event.y += 10;
        if (!f.bridge.SendWidgetInput(event).isSucceeded || !Flush(f.bridge, f.window)) return false;
        applied = f.bridge.GetNode(f.bridge.GetHistory().appliedHead);
        if (!Check(applied && applied->operation && applied->nodeId != afterSlice->nodeId,
            "cap drag did not commit")) return false;
        const auto& op = *applied->operation;
        if (!Check(op.height > cylinderHeight && op.radius == afterSlice->operation->radius
            && std::abs(op.centerInInputModel[1] - 0.6 * op.height * 0.5
                - (1.5 - 0.6 * cylinderHeight * 0.5)) < 1e-6
            && hudMatches(op.radius, op.height),
            "cap drag must change height and keep the opposite cap fixed")) {
            std::cerr << "Cap drag: radius " << afterSlice->operation->radius << " -> " << op.radius
                << ", height " << cylinderHeight << " -> " << op.height
                << ", center y " << op.centerInInputModel[1] << ", HUD " << hud(slice) << '\n';
            return false;
        }
    }

    bool built = false;
    return Check(f.bridge.BuildCropResult(applied->nodeId, [&](CropMaterializationCandidate result) {
        if (!result.isSucceeded) std::cerr << "Curve materialization failure: " << static_cast<int>(result.failureReason) << '\n';
        built = result.isSucceeded && result.failureReason == CropFailure::None
            && result.sourceRevision == f.input.data->self && result.operations.size() == 1
            && result.operations.front().radius == applied->operation->radius
            && (sphere || result.operations.front().height == applied->operation->height);
    }) && Deliver(f.bridge) && built, "edited curve could not materialize its source");
}

bool GetGeometryProjectionLifecycle() {
    Fixture f;if(!f.ready)return false;
    auto firstLease=std::make_shared<HostInternal::FeatureViewLease>(std::this_thread::get_id());
    auto first=std::make_shared<GeometryPort>();
    f.view.geometryTargets={{HostRenderViewRole::TopDownSlice,f.service,first,"slice",firstLease,true}};
    if(!f.bridge.StartView(f.view)||!f.bridge.SwitchCropSphere())return false;
    const auto nodes=f.bridge.GetHistory().totalNodeCount;
    const int attached=first->attachCount;
    if(!Check(first->attached.size()==1 && f.bridge.StartView(f.view)
        && f.bridge.SetCropMode(CropRemovalMode::None) && first->attached.size()==1
        && first->attachCount==attached && f.bridge.GetHistory().totalNodeCount==nodes,
        "None-mode reentry lost geometry or changed business history"))return false;
    auto second=std::make_shared<GeometryPort>();
    auto newLease=std::make_shared<HostInternal::FeatureViewLease>(std::this_thread::get_id());
    f.view.geometryTargets={{HostRenderViewRole::TopDownSlice,f.service,second,"slice",newLease,true}};
    if(!f.bridge.StartView(f.view)||!f.bridge.SwitchCropCylinder())return false;
    if(!Check(first->attached.empty() && second->attached.size()==1,
        "same view ID with a new lease retained the old geometry port"))return false;
    auto failing=std::make_shared<GeometryPort>();failing->isFailing=true;
    failing->onFailure=[&]{f.service->isDirtyFailing=true;};
    f.view.geometryTargets.push_back({HostRenderViewRole::FrontBackSlice,f.service,failing,"other",newLease,true});
    const auto dirty=f.service->dirtyCount;
    if(!f.bridge.StartView(f.view))return false;
    try { (void)f.bridge.SwitchCropSphere(); } catch(const std::runtime_error&) {}
    f.service->isDirtyFailing=false;
    if(!Check(second->attached.empty() && failing->attached.empty() && f.service->dirtyCount>dirty,
        "partial geometry attachment was not removed and redrawn"))return false;
    f.view.geometryTargets.resize(1);
    if(!f.bridge.StartView(f.view)||!f.bridge.SwitchCropCylinder()||second->attached.empty())return false;
    if(!Check(f.bridge.ExitCrop() && second->attached.empty()
        && f.bridge.GetHistory().totalNodeCount==nodes,
        "Exit retained geometry annotations or changed business history"))return false;
    if(!f.bridge.StartView(f.view)||!f.bridge.SwitchCropCylinder()||second->attached.empty())return false;
    if(!newLease->StopLease())return false;
    f.bridge.RefreshWidgetTransform();
    return Check(second->attached.empty() && f.bridge.ClearBindings(),
        "stopped geometry lease retained its overlay");
}
bool GetInternalLeasePreference() {
    auto internal=std::make_shared<HostInternal::FeatureViewLease>(std::this_thread::get_id());
    Fixture f(Fixture::LeaseMode::Internal,internal);
    if(!Check(f.ready&&f.bridge.GetCropActive()&&f.bridge.SwitchCropBox(),
        "active internal lease was not accepted"))return false;
    if(!internal->StopLease())return false;
    if(!Check(!f.bridge.GetCropActive()&&!f.bridge.SwitchCropBox(),
        "stopped internal lease did not close business entry"))return false;
    // Owner-thread cleanup stays possible after the lease stops.
    if(!Check(f.bridge.ClearBindings(),"stopped internal lease blocked owner cleanup"))return false;
    auto foreign=std::make_shared<HostInternal::FeatureViewLease>(std::thread::id{});
    Fixture rejected(Fixture::LeaseMode::Internal,foreign);
    return Check(!rejected.ready,
        "foreign internal lease was accepted");
}
bool GetGeometryInternalLeasePreference() {
    Fixture f;
    auto port=std::make_shared<GeometryPort>();
    auto internal=std::make_shared<HostInternal::FeatureViewLease>(std::this_thread::get_id());
    f.view.geometryTargets={{HostRenderViewRole::TopDownSlice,f.service,port,"slice",internal,true}};
    if(!f.bridge.StartView(f.view)||!f.bridge.SwitchCropSphere())return false;
    if(!Check(port->attached.size()==1,
        "active internal geometry lease did not attach its overlay"))return false;
    if(!internal->StopLease())return false;
    f.bridge.RefreshWidgetTransform();
    return Check(port->attached.empty(),
        "stopped internal geometry lease retained its overlay");
}
bool GetRequiredInternalLeaseFailClosed() {
    // A Host-owned request whose internal lease is empty or expired must be
    // rejected even when no other lease is available.
    Fixture empty(Fixture::LeaseMode::RequiredEmpty);
    Fixture expired(Fixture::LeaseMode::RequiredExpired);
    if(!Check(!empty.ready && !expired.ready,
        "required internal lease with empty/expired weak was accepted"))return false;

    Fixture f;
    auto emptyPort=std::make_shared<GeometryPort>();
    auto expiredPort=std::make_shared<GeometryPort>();
    std::weak_ptr<const HostInternal::FeatureViewLease> expiredWeak;
    {
        auto temporary=std::make_shared<HostInternal::FeatureViewLease>(std::this_thread::get_id());
        expiredWeak=temporary;
    }
    f.view.geometryTargets={
        {HostRenderViewRole::TopDownSlice,f.service,emptyPort,"slice",
            std::weak_ptr<const HostInternal::FeatureViewLease>{},true},
        {HostRenderViewRole::FrontBackSlice,f.service,expiredPort,"front",
            expiredWeak,true}};
    if(!f.bridge.StartView(f.view)||!f.bridge.SwitchCropSphere())return false;
    return Check(emptyPort->attached.empty()&&expiredPort->attached.empty(),
        "empty/expired required internal geometry lease attached an overlay");
}
}

int CropBridgeSuite::GetFailCount() const
{
    int failures=0;
    const auto run=[&](bool result,const char* name){if(!result){std::cerr<<"Bridge scenario failed: "<<name<<'\n';++failures;}};
    run(GetInputCancelRetry(),"原生输入取消重试");
    run(GetWidgetAndSiblingEdits(),"widget edits and sibling replacement");
    run(GetWidgetInputSource(),"widened box and explicitly selected crop input");
    run(GetPageBoxGeometryAfterDrag(),"exact page crop box remains the starting geometry for widget edits");
    run(GetPlaneAfterRoiPublication(),"ROI publication settles page ownership and allows an exact plane preview");
    run(GetExitWithSourcePreview(),"renderer cleanup while source preview owns the effects");
    run(GetCurvedWidgetHistory(),"curved widgets and immutable history");
    run(GetPageCurveGeometryAfterDrag(CropShape::Sphere), "exact sphere, rim drag, slice resize and materialization");
    run(GetPageCurveGeometryAfterDrag(CropShape::Cylinder), "exact cylinder, radial drag, slice resize and materialization");
    run(GetBranchesAndFrozenBuilds(),"branches and fixed Root materialization");
    run(GetBuildNotificationDoesNotBlockOwner(),"B23-04 nonblocking worker notification");
    run(GetExitAndRebind(),"Exit, reentry and transactional target replacement");
    run(GetWidgetRebindTransaction(false), "direct renderer rebind preserves the live handoff on partial failure");
    run(GetWidgetRebindTransaction(true), "shader renderer rebind preserves the live handoff on partial failure");
    run(GetQueuedModesAndLag(),"pending release and every queued mode");
    run(GetShapeSequenceAndRoot(),"mixed shape sequence and Root redo preservation");
    run(GetPruneAndMultiviewFailure(),"protected prune and required View failure");
    run(GetDiscardPublishedRootDraft(),"published Root sibling discard and uncropped frame");
    run(GetActualRenderedHead(),"applied, back-buffer and GPU-rendered node identities");
    run(GetArchiveSourceValidation(),"archive source validation and runtime node mapping");
    run(GetSourcePreviewCommit(),"candidate source replay and no-fail adoption");
    run(GetStoppedLeaseCleanup(),"stopped lease cancellation and document cleanup");
    run(GetGeometryProjectionLifecycle(),"geometry projection lease, rollback and None reentry");
    run(GetInternalLeasePreference(),"D-14 internal lease owner/active preference");
    run(GetGeometryInternalLeasePreference(),"D-14 internal geometry lease liveness");
    run(GetRequiredInternalLeaseFailClosed(),"D-14 required internal lease fail-closed");
    return failures;
}
