#pragma once
#include "FeatureSupport/SpatialMeshCache.h"
#include "Render/Contracts/FeatureOverlay.h"
#include "Render/Support/SliceContourPlane.h"
#include "Render/Support/SpatialMeshMapper.h"
#include <vtkActor.h>
#include <vtkCallbackCommand.h>
#include <vtkCamera.h>
#include <vtkCellPicker.h>
#include <vtkCompositePolyDataMapper.h>
#include <vtkCutter.h>
#include <vtkPlaneCutter.h>
#include <vtkMultiBlockDataSet.h>
#include <vtkPlane.h>
#include <vtkProperty.h>
#include <vtkRenderer.h>
#include <vtkWeakPointer.h>
#include <algorithm>
#include <functional>
#include <array>
#include <atomic>
#include <mutex>
#include <set>
#include <climits>
#include <cmath>
#include <cstdint>
#include <optional>
#include <thread>
#include <cassert>

namespace FeatureInternal {

// 一个视图一个批量 actor；查询/缓存操作在 worker 完成，UI 只做 SetBlock 与 VTK 挂接。
// 本类没有后台线程，也不认识对象编号；Feature 通过正式面范围设置选择。
class SpatialMeshView final {
public:
    struct Progress final {
        std::size_t requested=0,loaded=0;
        bool isComplete=true,hasFailure=false;
        std::string message;
    };
    SpatialMeshView()
        :m_actor(vtkSmartPointer<vtkActor>::New()),m_mapper(vtkSmartPointer<SpatialMeshMapper>::New()),
        m_blocks(vtkSmartPointer<vtkMultiBlockDataSet>::New()),
        m_observer(vtkSmartPointer<vtkCallbackCommand>::New())
    {
        m_mapper->SetInputDataObject(m_blocks);
        m_actor->SetMapper(m_mapper);m_actor->PickableOff();m_mapper->ScalarVisibilityOff();
        m_mapper->SetResolveCoincidentTopologyToPolygonOffset();
        m_observer->SetClientData(this);
        m_observer->SetCallback([](vtkObject*,unsigned long,void* client,void*){
            auto* view=static_cast<SpatialMeshView*>(client);try{view->Refresh();}catch(...){view->SetFailure("Display view update failed.");}
        });
    }
    ~SpatialMeshView(){DetachRenderer();}
    SpatialMeshView(const SpatialMeshView&)=delete;
    SpatialMeshView& operator=(const SpatialMeshView&)=delete;
    SpatialMeshView(SpatialMeshView&&)=delete;
    SpatialMeshView& operator=(SpatialMeshView&&)=delete;
    vtkActor* GetActor() const noexcept {return m_actor;}
    vtkCompositePolyDataMapper* GetMapper() const noexcept {return m_mapper;}
    // detach/Stop 前收集本视图与 selection 持有的显示缓存（去重/清理由调用方统一处理）。
    void CollectCaches(std::set<SpatialMeshCache*>& out) const
    {
        if(m_selection)m_selection->CollectCaches(out);
        if(m_cache)out.insert(m_cache.get());
    }
    Progress GetProgress() const
    {
        auto progress=m_progress;
        if(m_selection){const auto selected=m_selection->GetProgress();progress.requested+=selected.requested;progress.loaded+=selected.loaded;
            progress.isComplete=progress.isComplete&&selected.isComplete;progress.hasFailure=progress.hasFailure||selected.hasFailure;
            if(!selected.message.empty())progress.message=selected.message;}
        return progress;
    }
    const vtkSmartPointer<vtkMultiBlockDataSet>& GetBlocks() const noexcept {return m_blocks;}
    std::optional<std::uint64_t> GetPickedFace(int x,int y,vtkRenderer* renderer)
    {
        if(!renderer||renderer!=m_renderer.GetPointer()||!m_actor->GetVisibility())return {};
        if (!renderer->GetRenderWindow()) return {};
        const auto* size = renderer->GetSize();
        if (size[0] <= 0 || size[1] <= 0) return {};
        vtkNew<vtkActor> candidate;candidate->ShallowCopy(m_actor);candidate->PickableOn();
        vtkNew<vtkCellPicker> picker;picker->PickFromListOn();picker->AddPickList(candidate);
        if(!picker->Pick(x,y,0,renderer))return {};
        auto* data=picker->GetDataSet();const auto cell=picker->GetCellId();
        auto* ids=data?vtkIdTypeArray::SafeDownCast(data->GetCellData()->GetArray(SpatialMeshSource::faceIds)):nullptr;
        if(!ids||cell<0||cell>=ids->GetNumberOfValues()||ids->GetValue(cell)<0)return {};
        return static_cast<std::uint64_t>(ids->GetValue(cell));
    }
    void SetInputData(vtkDataObject* data){m_cache.reset();m_mapper->SetInputDataObject(data);ResetSnapshotState();}
    void SetCache(std::shared_ptr<SpatialMeshCache> cache,std::size_t cacheTarget,
        std::function<void()> requestFrame={},std::optional<std::array<double,3>> sliceNormal={})
    {
        if(!cache||!cacheTarget)throw std::invalid_argument("Invalid display cache target.");
        SetObjectRange({});m_firstFace=0;m_endFace=UINT64_MAX;
        m_cache=std::move(cache);m_cacheTarget=cacheTarget;m_requestFrame=std::move(requestFrame);m_sliceNormal=std::move(sliceNormal);
        if(m_sliceNormal)m_cache=std::make_shared<SpatialMeshCache>(m_cache->GetSourceOwner(),m_cache->GetQueue(),m_cacheTarget,SpatialMeshCache::Decorate{},true);
        m_mapper->SetInputDataObject(m_blocks);m_dirty=true;m_planeDirty=true;m_cameraTime=0;m_cacheRevision=0;m_sectionTag=0;m_section={};
        m_blocks->Initialize();m_current.clear();m_styles.clear();m_tickets.clear();m_visible.clear();m_progress={};m_progress.isComplete=false;
        ResetSnapshotState();
    }
    void SetRange(std::uint64_t firstFace=0,std::uint64_t endFace=UINT64_MAX)
    {
        if(firstFace!=m_firstFace||endFace!=m_endFace){m_firstFace=firstFace;m_endFace=endFace;m_dirty=true;m_blocks->Initialize();m_current.clear();m_styles.clear();m_tickets.clear();m_visible.clear();
            if(m_snapshotState){++m_snapshotState->generation;m_snapshotState->inFlightToken.store(0,std::memory_order_release);
                const std::lock_guard<std::mutex> lock(m_snapshotState->mutex);m_snapshotState->latest.reset();}
            m_adoptCursor=0;m_adoptedRevision=0;m_needRequery=true;}
    }
    void SetState(const FeatureOverlayState& state)
    {
        if(state.modelToWorld!=m_state.modelToWorld||state.cursor!=m_state.cursor){m_dirty=true;m_planeDirty=true;
            if(m_snapshotState){++m_snapshotState->generation;m_snapshotState->inFlightToken.store(0,std::memory_order_release);
                const std::lock_guard<std::mutex> lock(m_snapshotState->mutex);m_snapshotState->latest.reset();}
            m_needRequery=true;}
        if(state.modelToWorld!=m_state.modelToWorld) {
            vtkNew<vtkMatrix4x4> matrix;matrix->DeepCopy(state.modelToWorld.data());m_actor->SetUserMatrix(matrix);
        }
        m_state=state;
        if(m_selection)m_selection->SetState(state);
    }
    // range 来自所属 Feature 的正式对象目录；这里只管理有限的高亮几何。
    void SetObjectRange(std::optional<std::pair<std::uint64_t,std::uint64_t>> range,bool isolate=false)
    {
        if(!range) {
            if(m_selection){if(m_renderer)m_renderer->RemoveActor(m_selection->GetActor());m_selection->DetachRenderer();m_selection.reset();}
            if(m_isIsolated)SetRange();m_isIsolated=false;return;
        }
        if(!m_cache||range->first>range->second||range->second>m_cache->GetSource().GetFaceCount())throw std::invalid_argument("Object geometry range is unavailable.");
        auto selected=std::make_unique<SpatialMeshView>();
        selected->SetCache(m_cache,m_cacheTarget,m_requestFrame,m_sliceNormal);selected->SetRange(range->first,range->second);selected->SetState(m_state);
        auto* actor=selected->GetActor();actor->GetProperty()->SetColor(1,.75,.1);actor->GetProperty()->LightingOff();
        actor->GetProperty()->SetLineWidth(2.5F);if(!m_sliceNormal)actor->GetProperty()->SetRepresentationToWireframe();
        if(m_renderer){try{m_renderer->AddActor(actor);selected->AttachRenderer(m_renderer);}catch(...){m_renderer->RemoveActor(actor);throw;}}
        if(m_selection){if(m_renderer)m_renderer->RemoveActor(m_selection->GetActor());m_selection->DetachRenderer();}
        m_selection=std::move(selected);SetRange(isolate?range->first:0,isolate?range->second:UINT64_MAX);m_isIsolated=isolate;
    }
    const SpatialMeshView* GetSelection() const noexcept {return m_selection.get();}
    bool GetIsRenderer(const vtkRenderer* renderer) const noexcept {return renderer&&m_renderer.GetPointer()==renderer;}
    void AttachRenderer(vtkRenderer* renderer)
    {
        assert(std::this_thread::get_id()==m_ownerThread);
        if(renderer==m_renderer.GetPointer())return;
        DetachRenderer();m_renderer=renderer;
        if(renderer)m_observerTag=renderer->AddObserver(vtkCommand::StartEvent,m_observer,1.0F);
        if(renderer&&m_selection){renderer->AddActor(m_selection->GetActor());m_selection->AttachRenderer(renderer);}
        m_dirty=true;m_needRequery=true;
    }
    void DetachRenderer() noexcept
    {
        assert(!m_renderer||std::this_thread::get_id()==m_ownerThread);
        if(m_renderer&&m_observerTag)m_renderer->RemoveObserver(m_observerTag);
        if(m_selection){if(m_renderer)m_renderer->RemoveActor(m_selection->GetActor());m_selection->DetachRenderer();}
        m_observerTag=0;m_renderer=nullptr;ResetSnapshotState();
    }

    bool Refresh() noexcept
    {
        try {
            bool changed=RefreshImpl();
            if(m_selection)changed=m_selection->Refresh()||changed;
            return changed;
        }
        catch(const std::exception& error){try{SetFailure(error.what());}catch(...){m_progress.isComplete=false;m_progress.hasFailure=true;}}
        catch(...){try{SetFailure("Display view update failed.");}catch(...){m_progress.isComplete=false;m_progress.hasFailure=true;}}
        m_failedRefresh=true;m_dirty=false;
        try{if(m_renderer){if(auto* camera=m_renderer->GetActiveCamera())m_cameraTime=camera->GetMTime();m_aspect=m_renderer->GetTiledAspectRatio();}}catch(...){}
        m_cacheRevision=m_cache?m_cache->GetRevision():0;return true;
    }
    // 轻量门控：是否需要本 tick 推进（不取 cache 锁，仅原子/短快照锁）。
    bool NeedsRefresh()
    {
        if(m_dirty||m_needRequery)return true;
        if(m_snapshotState&&m_snapshotState->inFlightToken.load(std::memory_order_acquire)!=0)return true;
        if(m_renderer){
            if(auto* camera=m_renderer->GetActiveCamera()){
                if(camera->GetMTime()!=m_lastQueryCameraTime||m_renderer->GetTiledAspectRatio()!=m_lastQueryAspect)return true;
            }
        }
        std::shared_ptr<const Snapshot> snapshot;
        {const std::lock_guard<std::mutex> lock(m_snapshotState->mutex);snapshot=m_snapshotState->latest;}
        if(!snapshot||snapshot->generation!=m_snapshotState->generation.load(std::memory_order_acquire))return m_cache!=nullptr;
        if(snapshot->revision!=m_adoptedRevision)return true;
        if(!snapshot->progress.isComplete||snapshot->hasDeferredReads)return true;
        if(m_cache&&snapshot->cacheRevision!=m_cache->GetRevision())return true;
        return false;
    }
private:
    static constexpr std::size_t adoptBlockLimit=128;
    static constexpr std::size_t requestLimit=128;
    // worker 产出的不可变帧；meshes/tickets 只读，UI 在锁外挂接。
    struct Snapshot final {
        std::uint64_t revision=0,styleVersion=0,generation=0;
        std::uint64_t firstFace=0,endFace=UINT64_MAX;
        std::vector<std::uint64_t> visible;
        std::vector<vtkSmartPointer<vtkPolyData>> meshes;
        std::vector<std::shared_ptr<const void>> tickets;
        Progress progress;
        std::array<double,4> section{};
        std::uint64_t sectionTag=0,cacheRevision=0;
        bool hasDeferredReads=false;
    };
    struct SnapshotState final {
        std::mutex mutex;
        std::shared_ptr<const Snapshot> latest;
        std::atomic<std::uint64_t> generation{1};
        // 每次准入唯一 token；旧 job 的 Lifetime 只清自己的 token，不清新 job。
        std::atomic<std::uint64_t> inFlightToken{0};
        std::atomic<std::uint64_t> nextToken{1};
        std::atomic<std::uint64_t> nextRevision{1};
    };
    // job 未执行即被队列销毁时也要清 inFlight；仅清自己这一代的。
    struct QueryLifetime final {
        QueryLifetime(std::shared_ptr<SnapshotState> snapshotState,const std::uint64_t queryToken)
            :state(std::move(snapshotState)),token(queryToken){}
        std::shared_ptr<SnapshotState> state;std::uint64_t token=0;
        ~QueryLifetime()
        {
            if(!state)return;
            std::uint64_t expected=token;
            (void)state->inFlightToken.compare_exchange_strong(expected,0,
                std::memory_order_acq_rel,std::memory_order_acquire);
        }
    };
    void ResetSnapshotState()
    {
        m_snapshotState=std::make_shared<SnapshotState>();
        m_adoptedRevision=0;m_adoptCursor=0;m_needRequery=true;m_displayStyleVersion=0;
        m_lastQueryCameraTime=0;m_lastQueryAspect=0;m_lastQueryCacheRevision=0;
    }
    bool RefreshImpl()
    {
        if(!m_cache||!m_renderer)return false;
        assert(std::this_thread::get_id()==m_ownerThread);
        auto* camera=m_renderer->GetActiveCamera();if(!camera)return false;
        const auto cameraTime=camera->GetMTime();
        const auto aspect=m_renderer->GetTiledAspectRatio();
        const auto cacheRevision=m_cache->GetRevision();
        // 未变化的失败显示不连续重提交；与旧的同步实现保持同一门控。
        if(m_failedRefresh&&!m_dirty&&cameraTime==m_cameraTime&&aspect==m_aspect&&cacheRevision==m_cacheRevision)return false;
        m_failedRefresh=false;
        bool changed=AdoptSnapshot();
        // 装饰版本变化后，旧快照的 complete 不再代表当前样式；保持未完成直到新样式被接纳。
        if(m_progress.isComplete&&m_cache&&m_displayStyleVersion!=m_cache->GetStyleVersion()) {
            m_progress.isComplete=false;m_needRequery=true;changed=true;
        }
        MaybeStartQuery();
        return changed;
    }
    // UI：锁内取快照引用，锁外做 VTK SetBlock；每 tick 至多 adoptBlockLimit 次。
    bool AdoptSnapshot()
    {
        std::shared_ptr<const Snapshot> snapshot;
        {const std::lock_guard<std::mutex> lock(m_snapshotState->mutex);snapshot=m_snapshotState->latest;}
        const auto generation=m_snapshotState->generation.load(std::memory_order_acquire);
        if(!snapshot||snapshot->generation!=generation
            ||snapshot->revision==m_adoptedRevision)return false;
        bool changed=false;
        if(snapshot->visible!=m_visible) {
            m_blocks->SetNumberOfBlocks(static_cast<unsigned>(snapshot->visible.size()));
            m_visible=snapshot->visible;
            m_current.assign(m_visible.size(),nullptr);
            m_styles.assign(m_visible.size(),0);
            m_tickets.assign(m_visible.size(),{});
            m_adoptCursor=0;changed=true;
        }
        else if(snapshot->revision!=m_adoptedRevision)m_adoptCursor=0;
        std::size_t adopted=0;
        while(m_adoptCursor<snapshot->visible.size()&&adopted<adoptBlockLimit) {
            const auto index=m_adoptCursor++;
            if(index>=snapshot->meshes.size()||!snapshot->meshes[index])continue;
            if(index<m_tickets.size()&&index<snapshot->tickets.size())m_tickets[index]=snapshot->tickets[index];
            if(index<m_current.size()&&m_current[index]==snapshot->meshes[index])continue;
            m_blocks->SetBlock(static_cast<unsigned>(index),snapshot->meshes[index]);
            if(index<m_current.size())m_current[index]=snapshot->meshes[index];
            if(index<m_styles.size())m_styles[index]=snapshot->styleVersion;
            if(index<m_tickets.size())m_tickets[index]=snapshot->tickets[index];
            changed=true;++adopted;
        }
        m_progress=snapshot->progress;
        if(m_adoptCursor<snapshot->visible.size())m_progress.isComplete=false;
        m_section=snapshot->section;m_sectionTag=snapshot->sectionTag;
        if(m_adoptCursor>=snapshot->visible.size()){m_adoptedRevision=snapshot->revision;m_displayStyleVersion=snapshot->styleVersion;}
        if((!snapshot->progress.isComplete&&!snapshot->progress.hasFailure)||snapshot->hasDeferredReads) {
            m_needRequery=true;
            if(m_requestFrame)m_requestFrame();
        }
        return changed;
    }
    // UI：只采集值并入队；Find/Get/LRU/锁全部在 RunQuery（worker）。
    void MaybeStartQuery()
    {
        if(!m_cache||!m_renderer)return;
        auto* camera=m_renderer->GetActiveCamera();if(!camera)return;
        const auto cameraTime=camera->GetMTime();
        const auto aspect=m_renderer->GetTiledAspectRatio();
        const auto cacheRevision=m_cache->GetRevision();
        if(!m_dirty&&!m_needRequery&&cameraTime==m_lastQueryCameraTime
            &&aspect==m_lastQueryAspect&&cacheRevision==m_lastQueryCacheRevision)return;
        if(m_snapshotState->inFlightToken.load(std::memory_order_acquire)!=0)return;
        double world[24];camera->GetFrustumPlanes(aspect,world);
        SpatialMeshSource::Planes model{};
        for(unsigned p=0;p<6;++p)for(unsigned col=0;col<4;++col)for(unsigned row=0;row<4;++row)
            model[p][col]+=world[4*p+row]*m_state.modelToWorld[4*row+col];
        std::optional<std::array<double,4>> section;std::uint64_t sectionTag=0;
        if(m_sliceNormal) {
            vtkNew<vtkPlane> plane;
            if(!SliceContourPlane::SetPlane(*plane,m_state.cursor,*m_sliceNormal,m_state.modelToWorld))throw std::invalid_argument("Display transform is singular.");
            const std::array<double,3> origin{plane->GetOrigin()[0],plane->GetOrigin()[1],plane->GetOrigin()[2]};
            const std::array<double,3> normal{plane->GetNormal()[0],plane->GetNormal()[1],plane->GetNormal()[2]};
            section=std::array<double,4>{normal[0],normal[1],normal[2],-(normal[0]*origin[0]+normal[1]*origin[1]+normal[2]*origin[2])};
            sectionTag=SectionTag(*section);
        }
        m_cameraTime=cameraTime;m_aspect=aspect;m_cacheRevision=cacheRevision;
        m_lastQueryCameraTime=cameraTime;m_lastQueryAspect=aspect;m_lastQueryCacheRevision=cacheRevision;
        m_dirty=false;m_planeDirty=false;m_needRequery=false;
        const auto state=m_snapshotState;
        const auto generation=state->generation.load(std::memory_order_acquire);
        const auto token=state->nextToken.fetch_add(1,std::memory_order_acq_rel);
        const auto lifetime=std::make_shared<QueryLifetime>(state,token);
        state->inFlightToken.store(token,std::memory_order_release);
        const auto cache=m_cache;const auto queue=cache->GetQueue();
        const auto firstFace=m_firstFace;const auto endFace=m_endFace;
        // 视图当前挂接的页随查询一并交给 worker；装饰变化时按批次号复用这些几何，不重读源。
        auto heldMeshes=m_current;auto heldVisible=m_visible;
        const auto admitted=queue->SubmitQuery([cache,state,lifetime,generation,model,firstFace,endFace,section,sectionTag,heldMeshes=std::move(heldMeshes),heldVisible=std::move(heldVisible)](const ReadTaskQueue::Cancel& cancel){
            RunQuery(cache,state,generation,model,firstFace,endFace,section,sectionTag,heldMeshes,heldVisible,cancel);
        },false);
        if(!admitted) {
            // 被拒：lifetime 在函数作用域结束析构并按 token 清标记；下一 tick 重试。
            m_needRequery=true;
        }
    }
    // worker：Find + Get（锁/LRU/Submit）→ 不可变快照；不触碰任何 VTK 渲染对象。
    // inFlight 只由任务寿命 QueryLifetime 按唯一 token 收口，本函数不提前清。
    static void RunQuery(const std::shared_ptr<SpatialMeshCache>& cache,
        const std::shared_ptr<SnapshotState>& state,const std::uint64_t generation,
        const SpatialMeshSource::Planes& model,const std::uint64_t firstFace,
        const std::uint64_t endFace,const std::optional<std::array<double,4>>& section,
        const std::uint64_t sectionTag,const std::vector<vtkSmartPointer<vtkPolyData>>& heldMeshes,
        const std::vector<std::uint64_t>& heldVisible,const ReadTaskQueue::Cancel& cancel)
    {
        try {
            if(cancel&&cancel())return;
            // 复用同一 query identity 的已发布快照，累计已就绪页；只对缺页限 requestLimit。
            std::shared_ptr<const Snapshot> previous;
            {
                const std::lock_guard<std::mutex> lock(state->mutex);
                previous=state->latest;
            }
            auto snapshot=std::make_shared<Snapshot>();
            snapshot->generation=generation;
            snapshot->firstFace=firstFace;snapshot->endFace=endFace;
            snapshot->sectionTag=sectionTag;if(section)snapshot->section=*section;
            snapshot->styleVersion=cache->GetStyleVersion();
            snapshot->cacheRevision=cache->GetRevision();
            const auto query=cache->GetSource().Find(model,cache->GetSource().GetBatchCount(),firstFace,endFace,{},section);
            snapshot->visible=query.batches;
            const auto count=snapshot->visible.size();
            const bool canReuse=previous&&previous->generation==generation
                &&previous->firstFace==firstFace&&previous->endFace==endFace
                &&previous->sectionTag==sectionTag&&previous->visible==snapshot->visible
                // 装饰版本变化必须重新 Get/装饰，不能把旧颜色复用为新 style。
                &&previous->styleVersion==snapshot->styleVersion;
            if(canReuse) {
                snapshot->meshes=previous->meshes;
                snapshot->tickets=previous->tickets;
                snapshot->progress=previous->progress;
                snapshot->progress.hasFailure=false;snapshot->progress.message.clear();
                // ready 页不得继续 pin 缓存 Entry/ticket；只有 pending 页保留票据。
                for(std::size_t i=0;i<snapshot->tickets.size();++i)
                    if(i<snapshot->meshes.size()&&snapshot->meshes[i])snapshot->tickets[i].reset();
            } else {
                snapshot->meshes.clear();snapshot->meshes.resize(count);
                snapshot->tickets.clear();snapshot->tickets.resize(count);
            }
            if(snapshot->meshes.size()!=count)snapshot->meshes.resize(count);
            if(snapshot->tickets.size()!=count)snapshot->tickets.resize(count);
            snapshot->progress.requested=count;
            std::size_t loaded=0,requests=0;
            for(std::size_t i=0;i<count;++i)if(snapshot->meshes[i])++loaded;
            for(std::size_t i=0;i<count;++i) {
                if(snapshot->meshes[i])continue;
                if(requests>=requestLimit){snapshot->hasDeferredReads=true;continue;}
                if(cancel&&cancel())return;
                ++requests;
                const SpatialMeshCache::Key key{snapshot->visible[i],firstFace,endFace};
                // 视图持有的同批次页作为装饰变化时的几何来源；按批次号映射，不假定可见序列相同。
                vtkSmartPointer<vtkPolyData> held;
                if(!sectionTag&&heldMeshes.size()==heldVisible.size()) {
                    const auto old=std::lower_bound(heldVisible.begin(),heldVisible.end(),key.batch);
                    if(old!=heldVisible.end()&&*old==key.batch) {
                        const auto oldIndex=static_cast<std::size_t>(old-heldVisible.begin());
                        if(oldIndex<heldMeshes.size())held=heldMeshes[oldIndex];
                    }
                }
                const auto read=sectionTag
                    ?cache->Get(key,sectionTag,*section,{})
                    :cache->Get(key,held);
                // ready 后立即释放 Entry 票据；仅 pending 页保留。
                snapshot->tickets[i]=read.mesh?std::shared_ptr<const void>{}:read.ticket;
                if(!read.error.empty()){snapshot->progress.hasFailure=true;snapshot->progress.message=read.error;}
                if(read.isThrottled)snapshot->hasDeferredReads=true;
                if(read.mesh){snapshot->meshes[i]=read.mesh;++loaded;}
            }
            snapshot->progress.loaded=loaded;
            if(loaded<count)snapshot->hasDeferredReads=true;
            snapshot->progress.isComplete=loaded==count&&!snapshot->progress.hasFailure;
            {
                const std::lock_guard<std::mutex> lock(state->mutex);
                if(state->generation.load(std::memory_order_acquire)==generation) {
                    snapshot->revision=state->nextRevision.fetch_add(1,std::memory_order_acq_rel);
                    state->latest=snapshot;
                }
            }
        } catch(...) {
        }
    }
    // 切面 -> 稳定键：模型坐标量化到 1e-6（远小于体素），同一层号每次得到同一键。
    static std::uint64_t SectionTag(const std::array<double,4>& section)
    {
        std::uint64_t hash=1469598103934665603ull;
        for(const double value:section) {
            const auto quantized=static_cast<std::int64_t>(std::llround(value*1e6));
            hash=(hash^static_cast<std::uint64_t>(quantized))*1099511628211ull;
        }
        return hash?hash:1;
    }
    void SetFailure(const std::string& error){m_blocks->Initialize();m_current.clear();m_styles.clear();m_tickets.clear();m_visible.clear();m_progress.isComplete=false;m_progress.hasFailure=true;m_progress.message=error;}
    vtkSmartPointer<vtkActor> m_actor;
    vtkSmartPointer<vtkCompositePolyDataMapper> m_mapper;
    vtkSmartPointer<vtkMultiBlockDataSet> m_blocks;
    vtkSmartPointer<vtkCallbackCommand> m_observer;
    vtkWeakPointer<vtkRenderer> m_renderer;
    unsigned long m_observerTag=0;
    vtkMTimeType m_cameraTime=0;
    double m_aspect=0;
    const std::thread::id m_ownerThread=std::this_thread::get_id();
    std::shared_ptr<SpatialMeshCache> m_cache;
    std::unique_ptr<SpatialMeshView> m_selection;
    std::optional<std::array<double,3>> m_sliceNormal;
    std::function<void()> m_requestFrame;
    FeatureOverlayState m_state;
    std::vector<std::uint64_t> m_visible;
    std::vector<vtkSmartPointer<vtkPolyData>> m_current;
    std::vector<std::uint64_t> m_styles;
    std::vector<std::shared_ptr<const void>> m_tickets;
    std::uint64_t m_cacheRevision=0,m_firstFace=0,m_endFace=UINT64_MAX;
    std::uint64_t m_sectionTag=0;
    std::array<double,4> m_section{};
    std::size_t m_cacheTarget=128;
    bool m_dirty=true,m_planeDirty=true,m_failedRefresh=false,m_isIsolated=false;
    Progress m_progress;
    // worker 查询/快照：UI 只持共享引用；旧代不得覆盖新快照。
    std::shared_ptr<SnapshotState> m_snapshotState=std::make_shared<SnapshotState>();
    std::uint64_t m_adoptedRevision=0;
    // 已完整挂接的快照所带装饰版本；与缓存当前版本不同则显示未完成。
    std::uint64_t m_displayStyleVersion=0;
    std::size_t m_adoptCursor=0;
    std::uint64_t m_lastQueryCameraTime=0;
    double m_lastQueryAspect=0;
    std::uint64_t m_lastQueryCacheRevision=0;
    bool m_needRequery=true;
};
} // namespace FeatureInternal
