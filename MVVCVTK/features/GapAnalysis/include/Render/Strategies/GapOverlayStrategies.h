#pragma once

#include "Render/Contracts/SlicePlaneState.h"
#include "App/ViewTypes.h"
#include "Render/Support/FeatureOverlayBase.h"
#include "Render/Support/AnalysisLegend.h"
#include "Render/GapDisplayData.h"
#include "Render/Support/SliceContourPlane.h"
#include "Render/Support/SpatialMeshView.h"
#include <vtkCutter.h>
#include <vtkActor.h>
#include <vtkCellPicker.h>
#include <vtkDataArray.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkImageSlice.h>
#include <vtkImageResliceMapper.h>
#include <vtkLookupTable.h>
#include <vtkPlane.h>
#include <vtkImageProperty.h>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>

// =====================================================================
// GapMeshOverlayStrategy — 3D孔隙网格叠加策略 (适用于 Volume/IsoSurface 模式)
// =====================================================================
class GapMeshOverlayStrategy : public FeatureOverlayBase {
private:
    // 3D 孔隙主体使用单一合并静态 VBO（StaticOn）；stream 仅保留单孔精确高亮。
    // 只有一个可见 vtkActor：完整静态态与单孔隔离态通过切换 mapper 复用同一 actor。
    FeatureInternal::SpatialMeshView m_stream;
    vtkSmartPointer<vtkActor> m_streamActor;
    vtkSmartPointer<vtkCompositePolyDataMapper> m_streamMapper;
    vtkSmartPointer<vtkPolyDataMapper> m_staticMapper;
    vtkMTimeType m_syncedStreamMapperTime=0;
    vtkSmartPointer<AnalysisLegend> m_legend;
    vtkSmartPointer<vtkCallbackCommand> m_lodObserver;
    vtkWeakPointer<vtkRenderer> m_lodRenderer;
    unsigned long m_lodTag=0;
    bool m_hasStatic=false,m_isIsolated=false,m_isInteracting=false;
    vtkMTimeType m_lastCameraTime=0;
    std::chrono::steady_clock::time_point m_lastCameraChange{};
    int m_savedPeels=4;
    int m_savedUsePeeling=1;
    bool m_hasPeelSnapshot=false;
    // 150ms 静止唤醒：有界 owner 线程只调用宿主 work signal，不触碰 VTK。
    std::thread m_wakeThread;
    std::mutex m_wakeMutex;
    std::condition_variable m_wakeCv;
    bool m_wakeStop=false,m_wakePending=false;
    std::function<void()> m_requestFrame;
public:
    explicit GapMeshOverlayStrategy(std::shared_ptr<const GapDisplayData> display = {}) {
        m_streamActor=m_stream.GetActor();
        m_streamMapper=m_stream.GetMapper();
        m_streamActor->SetMapper(m_streamMapper);
        SetActorStyle(m_streamActor);
        m_streamActor->VisibilityOff();
        AttachProp(m_streamActor);

        // 静态合并网格的唯一 mapper；完整展示时把它接到同一个 actor 上，
        // 单孔隔离时切回 stream mapper。二者不同时挂 actor，契约里只有一个 3D 孔隙 prop。
        m_staticMapper=vtkSmartPointer<vtkPolyDataMapper>::New();
        // 多边形偏移设置，防止在极少数重合表面发生 Z-Fighting
        m_staticMapper->SetResolveCoincidentTopologyToPolygonOffset();

        m_lodObserver=vtkSmartPointer<vtkCallbackCommand>::New();
        m_lodObserver->SetClientData(this);
        m_lodObserver->SetCallback([](vtkObject*,unsigned long,void* client,void*){
            auto* self=static_cast<GapMeshOverlayStrategy*>(client);
            try{self->UpdateInteractionLod();}catch(...){}
        });

        if (display) ApplyDisplay(*display);
        StartWakeThread();
    }
    ~GapMeshOverlayStrategy() override {
        StopWakeThread();
        // 静态 mapper 可能持有正式几何及其 DataResourceLease；析构前显式断开。
        if(m_staticMapper)m_staticMapper->SetInputData(static_cast<vtkPolyData*>(nullptr));
    }

    void SetPresentation(const GapDisplayParams& params) {
        m_streamActor->GetProperty()->SetOpacity(params.opacity);
        if(m_legend){m_legend->SetVisibility(params.hasLegend);m_legend->SetPosition(params.legendPosition[0],params.legendPosition[1]);}
    }
    // 3D 主体：完整展示壳（巨型区域已自适应降采样）一次性提交并 StaticOn。
    void SetStaticInput(vtkSmartPointer<vtkPolyData> mesh) {
        if(!mesh)return;
        m_staticMapper->SetInputData(mesh);
        m_staticMapper->StaticOn();
        m_hasStatic=true;
        SyncStaticMapper();
        UpdateStaticVisibility();
    }
    // 只接受 vtkPolyData；类型不匹配时保留静态输入。
    void SetInputData(vtkSmartPointer<vtkDataObject> data) override {
        if(auto poly=vtkPolyData::SafeDownCast(data))SetStaticInput(poly);
    }
    void SetDisplayCache(std::shared_ptr<FeatureInternal::SpatialMeshCache> cache,std::size_t capacity,std::function<void()> notify) {
        {const std::lock_guard<std::mutex> lock(m_wakeMutex);m_requestFrame=notify;}
        m_stream.SetCache(std::move(cache),capacity,std::move(notify));
        // stream 缓存只服务单孔精确高亮；完整静态态的可视性由静态输入决定，
        // 不能在这里永久隐藏唯一 actor，否则合成/呈现接口全部作用在不可见对象上。
        UpdateStaticVisibility();
    }
    void SetObjectRange(std::optional<std::pair<std::uint64_t,std::uint64_t>> range,bool isolated) {
        m_stream.SetObjectRange(range,isolated);
        m_isIsolated=isolated&&range.has_value();
        UpdateStaticVisibility();
    }
    // 3D 拾取直接命中静态合并网格；返回的 cell 编号即正式面序号。
    std::optional<std::uint64_t> GetPickedFace(int x,int y,vtkRenderer* renderer) {
        if(!renderer||!m_hasStatic||renderer!=m_lodRenderer.GetPointer()||!m_streamActor->GetVisibility())return {};
        auto* data=vtkPolyData::SafeDownCast(m_staticMapper->GetInput());
        auto* ids=data&&data->GetCellData()?vtkDataArray::SafeDownCast(data->GetCellData()->GetArray("gap.display.id")):nullptr;
        if(!ids)return {};
        vtkNew<vtkActor> candidate;candidate->ShallowCopy(m_streamActor);candidate->PickableOn();
        vtkNew<vtkCellPicker> picker;picker->PickFromListOn();picker->AddPickList(candidate);
        if(!picker->Pick(x,y,0,renderer))return {};
        const auto cell=picker->GetCellId();
        if(cell<0||cell>=ids->GetNumberOfTuples())return {};
        const auto value=ids->GetComponent(cell,0);
        return std::isfinite(value)&&value>0?std::optional<std::uint64_t>{static_cast<std::uint64_t>(value)}:std::nullopt;
    }
    FeatureInternal::SpatialMeshView& GetDisplay() noexcept {return m_stream;}
    // 视图 tick 调用：相机静止超过 150ms 时恢复静止画质并请求一次宿主重绘。
    bool RefreshLod() {
        if(!m_isInteracting)return false;
        if(std::chrono::steady_clock::now()-m_lastCameraChange<=std::chrono::milliseconds(150))return false;
        m_isInteracting=false;ApplyInteractionLod(false);return true;
    }
    void SetOverlayState(const FeatureOverlayState& state) override {
        // 自动跟随主视图的模型变换（鼠标拖拽旋转平移）。
        Set3DPropsTransform(state.modelToWorld);
        m_stream.SetState(state);
    }
    void AttachRenderer(vtkSmartPointer<vtkRenderer> renderer) override {
        FeatureOverlayBase::AttachRenderer(renderer);
        m_stream.AttachRenderer(renderer);
        m_lodRenderer=renderer;
        // 新 renderer 的相机时间基线在首个静止帧建立。
        m_lastCameraTime=0;
        if(renderer&&!m_lodTag)m_lodTag=renderer->AddObserver(vtkCommand::StartEvent,m_lodObserver,1.0F);
    }
    void DetachRenderer(vtkSmartPointer<vtkRenderer> renderer) override {
        ApplyInteractionLod(false);
        // 卸载后不再允许唤醒线程触发宿主帧回调。
        {const std::lock_guard<std::mutex> lock(m_wakeMutex);m_requestFrame=nullptr;m_wakePending=false;}
        StopWakeThread();
        m_isInteracting=false;m_lastCameraTime=0;
        if(m_lodRenderer&&m_lodTag)m_lodRenderer->RemoveObserver(m_lodTag);
        m_lodTag=0;m_lodRenderer=nullptr;
        m_stream.DetachRenderer();
        // 不残留对正式网格及其 DataResourceLease 的引用；重新挂接前必须重新 SetStaticInput。
        if(m_staticMapper)m_staticMapper->SetInputData(static_cast<vtkPolyData*>(nullptr));
        m_hasStatic=false;
        m_streamActor->SetMapper(m_streamMapper);
        m_streamActor->VisibilityOff();
        FeatureOverlayBase::DetachRenderer(renderer);
    }
private:
    static void SetActorStyle(const vtkSmartPointer<vtkActor>& actor) {
        actor->GetProperty()->SetColor(1.0,0.0,0.0); // 红色标出孔隙，和主模型材质色区分开
        actor->GetProperty()->SetOpacity(1.0);         // 保持不透明，避免小孔隙在等值面后被背景吞掉
        actor->GetProperty()->SetLighting(false);      // 关闭光照，避免红色标签被场景光照改色
        actor->SetPickable(false);
    }
    void ApplyDisplay(const GapDisplayData& display) {
        ApplyScalarMapping(m_streamMapper, display.labels);
        m_syncedStreamMapperTime=m_streamMapper->GetMTime();
        ApplyScalarMapping(m_staticMapper, display.labels);
        m_streamActor->GetProperty()->SetOpacity(display.params.opacity);
        m_legend=vtkSmartPointer<AnalysisLegend>::New();auto& legend=m_legend;
        legend->SetLookupTable(display.volumes);
        AnalysisColorStyle::SetLegend(*legend, u8"孔隙体积 [mm³]");
        legend->SetMapping(display.mappingRange,GapDisplayData::GetColorRamp(display.params),display.hasRegions);
        legend->SetPosition(display.params.legendPosition[0],display.params.legendPosition[1]);
        legend->SetVisibility(display.params.hasLegend);
        AttachProp(legend);
    }
    // stream mapper 是呈现/合成接口（GetDisplay().GetMapper()）的入口；静态 mapper 的
    // 标量配置必须随它更新，否则完整静态网格不按正式编号着色（合成测试直接改 stream）。
    void SyncStaticMapper() {
        if(!m_staticMapper||!m_streamMapper)return;
        const auto stamp=m_streamMapper->GetMTime();
        if(stamp==m_syncedStreamMapperTime)return;
        m_syncedStreamMapperTime=stamp;
        m_staticMapper->SetScalarVisibility(m_streamMapper->GetScalarVisibility());
        m_staticMapper->SetScalarMode(m_streamMapper->GetScalarMode());
        m_staticMapper->SetLookupTable(m_streamMapper->GetLookupTable());
        m_staticMapper->SetUseLookupTableScalarRange(m_streamMapper->GetUseLookupTableScalarRange());
        const double* range=m_streamMapper->GetScalarRange();
        m_staticMapper->SetScalarRange(range[0],range[1]);
    }
    static void ApplyScalarMapping(vtkMapper* mapper,const vtkSmartPointer<vtkLookupTable>& labels) {
        if(!mapper)return;
        mapper->ScalarVisibilityOn();
        mapper->SetScalarModeToUseCellData();
        mapper->SetLookupTable(labels);
        mapper->UseLookupTableScalarRangeOn();
    }
    void UpdateStaticVisibility() {
        // 完整静态态：同一 actor 接静态合并 mapper；单孔隔离态：切回 stream mapper
        // 并隐藏主 actor，由 SpatialMeshView 的 selection actor 承担精确高亮。
        const bool showStatic=m_hasStatic&&!m_isIsolated;
        m_streamActor->SetMapper(showStatic
            ? static_cast<vtkMapper*>(m_staticMapper.Get())
            : static_cast<vtkMapper*>(m_streamMapper.Get()));
        m_streamActor->SetVisibility(showStatic?1:0);
        if(showStatic)SyncStaticMapper();
    }
    void UpdateInteractionLod() {
        auto* renderer=m_lodRenderer.GetPointer();if(!renderer)return;
        SyncStaticMapper();
        auto* camera=renderer->GetActiveCamera();if(!camera)return;
        const auto now=std::chrono::steady_clock::now();
        const auto cameraTime=camera->GetMTime();
        // 挂载后的静止首帧只建立基线，不得误入拖拽态或关闭 OIT。
        if(m_lastCameraTime==0) {
            m_lastCameraTime=cameraTime;m_lastCameraChange=now;return;
        }
        if(cameraTime!=m_lastCameraTime) {
            m_lastCameraTime=cameraTime;m_lastCameraChange=now;
            if(!m_isInteracting){m_isInteracting=true;ApplyInteractionLod(true);}
            // 每次相机变更都刷新 160 ms 防抖；持续拖拽时只在最后一次变更后恢复。
            NotifyWake();
        } else if(m_isInteracting&&now-m_lastCameraChange>std::chrono::milliseconds(150)) {
            m_isInteracting=false;ApplyInteractionLod(false);
        }
    }
    void ApplyInteractionLod(const bool interacting) {
        auto* renderer=m_lodRenderer.GetPointer();if(!renderer)return;
        if(interacting) {
            // 拖拽期临时关闭深度剥离并压到 1 层；静止后按快照恢复，宿主已恢复时不覆盖。
            if(!m_hasPeelSnapshot) {
                m_savedPeels=renderer->GetMaximumNumberOfPeels();
                m_savedUsePeeling=renderer->GetUseDepthPeeling();
                m_hasPeelSnapshot=true;
                renderer->SetUseDepthPeeling(0);
                renderer->SetMaximumNumberOfPeels(1);
            }
        } else if(m_hasPeelSnapshot) {
            if(renderer->GetUseDepthPeeling()==0)renderer->SetUseDepthPeeling(m_savedUsePeeling);
            if(renderer->GetMaximumNumberOfPeels()<=1)renderer->SetMaximumNumberOfPeels(m_savedPeels);
            m_hasPeelSnapshot=false;
        }
    }
    void NotifyWake() {
        {const std::lock_guard<std::mutex> lock(m_wakeMutex);m_wakePending=true;}
        m_wakeCv.notify_one();
    }
    void StartWakeThread() {
        if(m_wakeThread.joinable())return;
        m_wakeThread=std::thread([this]{
            std::unique_lock<std::mutex> lock(m_wakeMutex);
            for(;;) {
                m_wakeCv.wait(lock,[&]{return m_wakeStop||m_wakePending;});
                if(m_wakeStop)break;
                m_wakePending=false;
                if(m_wakeCv.wait_for(lock,std::chrono::milliseconds(160),[&]{return m_wakeStop||m_wakePending;}))continue;
                if(m_wakeStop)break;
                const auto request=m_requestFrame;
                lock.unlock();
                if(request){try{request();}catch(...){}}
                lock.lock();
            }
        });
    }
    void StopWakeThread() {
        {const std::lock_guard<std::mutex> lock(m_wakeMutex);m_wakeStop=true;}
        m_wakeCv.notify_all();
        if(m_wakeThread.joinable())m_wakeThread.join();
    }
};

// =====================================================================
// GapSliceOverlayStrategy — 2D标签图叠加策略 (适用于 Slice 模式)
// =====================================================================
class GapSliceOverlayStrategy : public FeatureOverlayBase {
private:
    FeatureInternal::SpatialMeshView m_stream;
    // 构造期创建的 2D label prop；策略基类与 VTK renderer 共同保留引用。
    vtkSmartPointer<vtkImageSlice> m_slice;
    vtkSmartPointer<AnalysisLegend> m_legend;
    // label image reslice mapper；持有最新输入和 SetInputData 创建的 slice plane。
    vtkSmartPointer<vtkImageResliceMapper> m_mapper;
    // 生命周期覆盖整个策略的标签 LUT：0 透明，所有正标签统一为不透明红色。
    vtkSmartPointer<vtkLookupTable> m_lut;
    vtkSmartPointer<vtkLookupTable> m_baseLut;
    std::optional<std::int32_t> m_onlyRegion;
    // 当前窗口固定轴向；构造后不变，用于选择 plane normal。
    Orientation m_orientation;
    vtkSmartPointer<vtkCutter> m_contour;
    vtkSmartPointer<vtkActor> m_contourActor;
    vtkSmartPointer<vtkPlane> m_contourPlane=vtkSmartPointer<vtkPlane>::New();
public:
    explicit GapSliceOverlayStrategy(Orientation orient,
        std::shared_ptr<const GapDisplayData> display = {}) : m_orientation(orient) {
        m_slice = vtkSmartPointer<vtkImageSlice>::New();
        m_mapper = vtkSmartPointer<vtkImageResliceMapper>::New();
        m_slice->SetMapper(m_mapper);
        m_slice->VisibilityOff();
        AttachProp(m_slice);

        // 设置红色的透明 LUT 映射
        m_lut = vtkSmartPointer<vtkLookupTable>::New();
        m_lut->SetNumberOfTableValues(256);
        m_lut->SetTableRange(0, 255);
        m_lut->SetTableValue(0, 0.0, 0.0, 0.0, 0.0); // 0 为完全透明
        for (int i = 1; i < 256; ++i) {
            m_lut->SetTableValue(i, 1.0, 0.0, 0.0, 1.0); // 非 0 标签统一显示为红色孔隙
        }
        m_lut->Build(); // 生效
        if (display) {
            // 图像切片的 VTK 映射走标准表纹理，不调用 GapLabelLookupTable 的 MapValue 覆盖；
            // 有可表化的 sliceLabels 时优先用它，保证 2D 与 3D/图例颜色逐项一致。
            m_lut = display->sliceLabels ? display->sliceLabels : display->labels;
            m_slice->GetProperty()->SetOpacity(0.35*display->params.opacity);
            m_legend=vtkSmartPointer<AnalysisLegend>::New();auto& legend=m_legend;
            legend->SetLookupTable(display->volumes);
            AnalysisColorStyle::SetLegend(*legend, u8"孔隙体积 [mm³]");
            legend->SetMapping(display->mappingRange,GapDisplayData::GetColorRamp(display->params),display->hasRegions);
            legend->SetPosition(display->params.legendPosition[0],display->params.legendPosition[1]);
            legend->SetVisibility(display->params.hasLegend);
            AttachProp(legend);
            m_contour = vtkSmartPointer<vtkCutter>::New();
            m_contour->SetInputData(display->mesh ? display->mesh : vtkSmartPointer<vtkPolyData>::New());
            m_contourPlane->SetNormal(SlicePlaneState::Build(m_orientation, {}).worldNormal.data());
            m_contour->SetCutFunction(m_contourPlane);
            m_contour->GenerateTrianglesOff();
            auto contourMapper = vtkSmartPointer<vtkPolyDataMapper>::New();
            contourMapper->SetInputConnection(m_contour->GetOutputPort());
            contourMapper->ScalarVisibilityOff();
            m_contourActor = m_stream.GetActor();
            m_contourActor->SetMapper(contourMapper);
            m_contourActor->GetProperty()->SetColor(.92, .96, 1.0);
            m_contourActor->GetProperty()->LightingOff();
            // 细小孔隙密集时白框不能盖死填色：单像素细线、略透明轮廓。
            m_contourActor->GetProperty()->SetLineWidth(1.0);
            m_contourActor->GetProperty()->SetOpacity(0.85);
            m_contourActor->PickableOff();
            m_contourActor->VisibilityOff();
            AttachProp(m_contourActor);
        }

        m_baseLut=m_lut;
        m_slice->GetProperty()->SetLookupTable(m_lut);
        m_slice->GetProperty()->SetUseLookupTableScalarRange(1);
        m_slice->GetProperty()->SetLayerNumber(1); // 提高层级防止 Z-fighting
		m_slice->GetProperty()->SetInterpolationTypeToNearest(); // 最近邻插值，保持标签边界清晰
    }

    // 输入 label image 后建立固定轴向切片平面；LUT 把 0 当背景、所有正标签统一显示为红色。
    void SetPresentation(const GapDisplayParams& params) {
        m_slice->GetProperty()->SetOpacity(.35*params.opacity);if(m_legend){m_legend->SetVisibility(params.hasLegend);m_legend->SetPosition(params.legendPosition[0],params.legendPosition[1]);}
    }
    void SetDisplayCache(std::shared_ptr<FeatureInternal::SpatialMeshCache> cache,std::size_t capacity,std::function<void()> notify) {
        m_contour=nullptr;
        m_stream.SetCache(std::move(cache),capacity,std::move(notify),SlicePlaneState::Build(m_orientation,{}).worldNormal);
        m_contourActor->SetMapper(m_stream.GetMapper());
    }
    FeatureInternal::SpatialMeshView& GetDisplay() noexcept {return m_stream;}
    void SetObjectSelection(std::optional<std::pair<std::uint64_t,std::uint64_t>> range,std::optional<std::int32_t> id,bool isolated) {
        vtkSmartPointer<vtkLookupTable> labels=m_baseLut;
        if(isolated&&id){
            if(auto* custom=GapLabelLookupTable::SafeDownCast(m_baseLut)){
                auto selected=vtkSmartPointer<GapLabelLookupTable>::New();selected->DeepCopy(custom);selected->SetOnlyRegion(id);labels=selected;
            }else if(auto* base=vtkLookupTable::SafeDownCast(m_baseLut)){
                // 标准表按值域直接索引目标条目，其余条目透明，隔离语义与稀疏 LUT 相同。
                auto selected=vtkSmartPointer<GapSliceLookupTable>::New();selected->DeepCopy(base);
                const auto* tableRange=selected->GetTableRange();
                const auto index=static_cast<vtkIdType>(static_cast<std::int64_t>(*id)
                    -static_cast<std::int64_t>(std::llround(tableRange[0]+0.5)));
                for(vtkIdType entry=0;entry<selected->GetNumberOfTableValues();++entry)
                    if(entry!=index)selected->SetTableValue(entry,0,0,0,0);
                selected->Build();labels=selected;
            }
        }
        m_stream.SetObjectRange(range,isolated);m_onlyRegion=isolated?id:std::nullopt;m_lut=labels;m_slice->GetProperty()->SetLookupTable(labels);
    }
    std::optional<std::int32_t> GetPickedRegion(int x,int y,vtkRenderer* renderer) {
        if(!m_stream.GetIsRenderer(renderer)||!m_slice->GetVisibility())return {};
        auto* image=m_mapper->GetInput();auto* values=image?vtkIntArray::SafeDownCast(image->GetPointData()->GetScalars()):nullptr;
        if(!values)return {};
        vtkNew<vtkImageSlice> candidate;candidate->ShallowCopy(m_slice);candidate->PickableOn();
        vtkNew<vtkCellPicker> picker;picker->PickFromListOn();picker->AddPickList(candidate);
        if(!picker->Pick(x,y,0,renderer))return {};
        const auto point=picker->GetPointId();if(point<0||point>=values->GetNumberOfValues())return {};
        const auto id=values->GetValue(point);return id>0&&(!m_onlyRegion||id==*m_onlyRegion)&&m_lut->GetOpacity(id)>0?std::optional<std::int32_t>{id}:std::nullopt;
    }
    void AttachRenderer(vtkSmartPointer<vtkRenderer> renderer) override {FeatureOverlayBase::AttachRenderer(renderer);m_stream.AttachRenderer(renderer);}
    void DetachRenderer(vtkSmartPointer<vtkRenderer> renderer) override {m_stream.DetachRenderer();FeatureOverlayBase::DetachRenderer(renderer);}
    void SetInputData(vtkSmartPointer<vtkDataObject> data) override {
        auto img = vtkImageData::SafeDownCast(data);
        if (!img || img->GetNumberOfPoints() == 0 || !img->GetPointData()->GetScalars()) {
            m_slice->VisibilityOff();
            if (m_contourActor) m_contourActor->VisibilityOff();
            m_mapper->SetInputData(static_cast<vtkImageData*>(nullptr));
            return;
        }
        m_slice->VisibilityOn();
        if (m_contourActor) m_contourActor->VisibilityOn();

        m_mapper->SetInputData(img);
        m_mapper->SliceFacesCameraOff();
        m_mapper->SliceAtFocalPointOff();

        auto plane = vtkSmartPointer<vtkPlane>::New();
        double center[3]; img->GetCenter(center);
        plane->SetOrigin(center);
        const auto planeState = SlicePlaneState::Build(m_orientation, {});
        plane->SetNormal(planeState.worldNormal.data());
        m_mapper->SetSlicePlane(plane);
    }

    // Transform 同步 overlay 的 modelToWorld；Cursor 把 plane origin 移到当前十字线并沿法线微偏移。
    void SetOverlayState(
        const FeatureOverlayState& state) override {
        // 自动跟随主视图的切片滚动和模型变换。
        Set3DPropsTransform(state.modelToWorld);

        auto plane = m_mapper->GetSlicePlane();
        if (plane) {
            constexpr double sliceOffset = 0.001; // VTK world 坐标偏移，避免标签与原切片共面。
            const auto planeState = SlicePlaneState::Build(m_orientation, state.cursor, sliceOffset);
            plane->SetOrigin(planeState.worldOrigin.data());
            plane->SetNormal(planeState.worldNormal.data());
            if (m_contour) (void)SliceContourPlane::SetPlane(*m_contourPlane,
                planeState.worldOrigin,planeState.worldNormal,state.modelToWorld);
            auto contourState=state;contourState.cursor=planeState.worldOrigin;m_stream.SetState(contourState);
        }
    }
};
