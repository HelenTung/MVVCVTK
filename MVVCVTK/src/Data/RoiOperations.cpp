#include "Support/PagedArray.h"
#include "Support/RoiOperationDiagnostics.h"
#include "Support/RoiGridRoundTrip.h"
#include "Data/RoiService.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Data/Internal/RoiPreparedCandidate.h"
#include "Geometry/RoiEvaluator.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <sstream>
#include <iomanip>
#include <locale>
#include <cmath>
#include <cstring>
#include <climits>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <unordered_map>
#include <set>
#include <stdexcept>
#include <mutex>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#include <atomic>
#include <thread>
#include <numeric>

RoiPreparedCandidate::~RoiPreparedCandidate() = default;
RoiPreparedCandidate::RoiPreparedCandidate() = default;

std::shared_ptr<RoiPreparedCandidate> RoiPreparedCandidateFactory::Create(
    std::shared_ptr<const RoiPreparedPayload> payload)
{
    if (!payload) return {};
    try {
        auto candidate =
            std::shared_ptr<RoiPreparedCandidate>(new RoiPreparedCandidate());
        candidate->m_payload = std::move(payload);
        return candidate;
    }
    catch (...) {
        return {};
    }
}

std::shared_ptr<const RoiPreparedPayload>
RoiPreparedCandidateFactory::GetPayload(const RoiPreparedCandidate& candidate)
{
    return candidate.m_payload;
}

namespace {
// 邻域及形态学中间 halo 可越过 int 端点；只有最终域内载荷才收窄。
using Index=std::array<std::int64_t,3>;
using Point=std::array<double,3>;
using Matrix=std::array<double,16>;
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
static std::atomic<bool> refineForceScan{false};
// 关闭 mesh 行扫描快路：验证与逐体素路径逐位一致。
static std::atomic<bool> meshRowSweepDisabled{false};
// 关闭距离查询的 4 叉 QBVH：验证与二分 BVH 逐位一致。
static std::atomic<bool> meshQuadTreeDisabled{false};
// 关闭生长/Mesh 目标的包围盒裁剪：只用于围盒前后对拍。
static std::atomic<bool> growBoxDisabled{false};
static std::atomic<bool> meshTargetBoxDisabled{false};
// 注入工作线程创建失败：验证等待计数与失败路径不会无限忙等/漏轮询。
// site<0 表示所有并行段；0=RunParallelIndexed、1=精修阶段1、2=精修查询、3=mesh、4=裂纹行、5=裂纹分块 CCL。
static std::atomic<bool> parallelThreadCreateFailure{false};
static std::atomic<int> parallelThreadCreateFailureSite{-1};
// 强制并行工作线程数（0=不强制），使注入/探针不依赖机器的核数。
static std::atomic<std::size_t> parallelWorkerOverride{0};
// 只供直接包含本实现的门控验证使用；生产构建不保留计数。
thread_local std::size_t thresholdIdentityTargets=0,thresholdCornerQueries=0,thresholdScanQueries=0,thresholdFallbackTargets=0;
thread_local std::size_t thresholdRunTargets=0;
thread_local std::size_t thresholdBlockTargets=0,thresholdBlockFallbackTargets=0,thresholdBlockBuilds=0,thresholdBlockReuses=0,thresholdBlockBytes=0;
thread_local std::size_t thresholdBlockRejects=0,thresholdBlockAccepts=0,thresholdBlockMixed=0,thresholdBlockReadValues=0;
thread_local long long thresholdBlockBuildNs=0;
thread_local std::size_t transformIdentityTargets=0,transformBoundedTargets=0,transformFallbackTargets=0,transformScanQueries=0;
thread_local std::size_t smoothStreamingTargets=0,smoothDenseTargets=0,smoothWorkBytes=0;
thread_local std::size_t refineSurfaceTargets=0,refineFallbackTargets=0,refineOriginalMembers=0,refineSurfaceMembers=0;
thread_local std::size_t refineHashTargets=0,refineTreeTargets=0,refineHashRehashes=0,refineHashReservedBytes=0;
#endif
#if defined(MVVCVTK_ROI_SMOOTH_VALUES)
thread_local std::vector<std::pair<Index,double>> smoothDiagnosticValues;
#endif
#if defined(MVVCVTK_ROI_DIAGNOSTICS) || defined(MVVCVTK_ROI_CELLS_DIAGNOSTICS)
thread_local std::size_t getCellsFullTargets=0,getCellsVoxelTargets=0,getCellsFallbackTargets=0,getCellsScanQueries=0;
#endif
void CheckCancel(const RoiOperationRequest& request);
// X 连续区间按行保存；稠密选区不再为每个体素分配一个哈希节点。
class Cells final {
public:
    using Runs=std::vector<std::pair<std::int64_t,std::int64_t>>;
    using Rows=std::map<std::array<std::int64_t,2>,Runs>;
    struct Span {Index first;std::int64_t last;};
    const Rows& GetRows()const noexcept{return m_rows;}
    Rows ReleaseRows() && {m_count=0;return std::move(m_rows);}
    const Runs& GetRow(const std::array<std::int64_t,2>& row)const{
        static const Runs empty;const auto found=m_rows.find(row);return found==m_rows.end()?empty:found->second;
    }
    void InsertRun(const Index& first,std::int64_t last){
        auto& runs=m_rows[{first[1],first[2]}];std::int64_t low=first[0],high=last;
        auto begin=std::lower_bound(runs.begin(),runs.end(),low,[](const auto& run,std::int64_t x){return run.second+1<x;});
        auto end=begin;std::size_t removed=0;
        while(end!=runs.end() && std::int64_t(end->first)<=std::int64_t(high)+1){
            low=std::min(low,end->first);high=std::max(high,end->second);removed+=std::size_t(std::int64_t(end->second)-end->first+1);++end;}
        const auto added=std::size_t(std::int64_t(high)-low+1);
        if(added>std::numeric_limits<std::size_t>::max()-(m_count-removed))throw std::length_error("ROI member count overflows.");
        begin=runs.erase(begin,end);runs.insert(begin,{low,high});m_count=m_count-removed+added;
    }
    // 局部重建用：移除整行并同步成员计数（行不存在时无操作）。
    void EraseRow(const std::array<std::int64_t,2>& row){
        const auto found=m_rows.find(row);if(found==m_rows.end())return;
        for(const auto& run:found->second)m_count-=std::size_t(std::int64_t(run.second)-run.first+1);
        m_rows.erase(found);
    }
    // span 路径专用：接收已排序、互不重叠、已合并的整行 run；不逐 run 排序插入。
    void AdoptRow(const std::array<std::int64_t,2>& row,Runs&& runs){
        std::size_t count=0;for(const auto& run:runs)count+=std::size_t(run.second-run.first+1);
        if(count>std::numeric_limits<std::size_t>::max()-m_count)throw std::length_error("ROI member count overflows.");
        m_count+=count;m_rows[row]=std::move(runs);
    }
    class Iterator final {
    public:
        using iterator_category=std::input_iterator_tag;
        using value_type=Index;using difference_type=std::ptrdiff_t;using pointer=void;using reference=Index;
        Iterator(Rows::const_iterator row,Rows::const_iterator end):m_row(row),m_end(end)
        {if(m_row!=m_end)m_x=m_row->second.front().first;}
        Index operator*()const{return {m_x,m_row->first[0],m_row->first[1]};}
        Iterator& operator++(){const auto& run=m_row->second[m_run];if(m_x<run.second)++m_x;
            else if(++m_run<m_row->second.size())m_x=m_row->second[m_run].first;
            else{++m_row;m_run=0;if(m_row!=m_end)m_x=m_row->second.front().first;}return *this;}
        bool operator!=(const Iterator& other)const{return m_row!=other.m_row || (m_row!=m_end && (m_run!=other.m_run || m_x!=other.m_x));}
    private:Rows::const_iterator m_row,m_end;std::size_t m_run=0;std::int64_t m_x=0;
    };
    Iterator begin()const{return {m_rows.begin(),m_rows.end()};}
    Iterator end()const{return {m_rows.end(),m_rows.end()};}
    std::size_t size()const noexcept{return m_count;}
    bool empty()const noexcept{return !m_count;}
    bool count(const Index& i)const{
        const auto row=m_rows.find({i[1],i[2]});if(row==m_rows.end())return false;
        const auto& runs=row->second;auto next=std::upper_bound(runs.begin(),runs.end(),i[0],[](std::int64_t x,const auto& run){return x<run.first;});
        return next!=runs.begin() && std::prev(next)->second>=i[0];
    }
    bool insert(const Index& i){
        auto& runs=m_rows[{i[1],i[2]}];auto next=std::upper_bound(runs.begin(),runs.end(),i[0],[](std::int64_t x,const auto& run){return x<run.first;});
        if(next!=runs.begin()){
            auto previous=std::prev(next);if(previous->second>=i[0])return false;
            if(std::int64_t(previous->second)+1==i[0]){previous->second=i[0];
                if(next!=runs.end() && std::int64_t(i[0])+1==next->first){previous->second=next->second;runs.erase(next);}++m_count;return true;}
        }
        if(next!=runs.end() && std::int64_t(i[0])+1==next->first)next->first=i[0];
        else runs.insert(next,{i[0],i[0]});++m_count;return true;
    }
    bool erase(const Index& i){
        const auto row=m_rows.find({i[1],i[2]});if(row==m_rows.end())return false;auto& runs=row->second;
        auto next=std::upper_bound(runs.begin(),runs.end(),i[0],[](std::int64_t x,const auto& run){return x<run.first;});
        if(next==runs.begin())return false;auto run=std::prev(next);if(run->second<i[0])return false;
        if(run->first==run->second)runs.erase(run);
        else if(run->first==i[0])++run->first;
        else if(run->second==i[0])--run->second;
        else{const auto high=run->second;run->second=i[0]-1;runs.insert(next,{i[0]+1,high});}
        if(runs.empty())m_rows.erase(row);--m_count;return true;
    }
private:Rows m_rows;std::size_t m_count=0;
};
struct Failure final { RoiError error; const char* message; };
void Require(bool condition,RoiError error,const char* message) {if (!condition) throw Failure{error,message};}
void CheckCancel(const RoiOperationRequest& request) {
    if(std::chrono::steady_clock::now()>=request.deadline)throw Failure{RoiError::DeadlineExceeded,"ROI operation deadline exceeded."};
    try {if (request.getCancelled && request.getCancelled()) throw Failure{RoiError::Cancelled,"ROI operation cancelled."};}
    catch (const Failure&) {throw;} catch (...) {throw Failure{RoiError::Cancelled,"ROI cancellation callback failed."};}
}
// 独立采样/切片并行：每个工作槽由单线程独占（可保存查询实例），
// 结果按下标写回，输出顺序与原串行扫描一致。工作线程只查 deadline，
// 取消回调始终由主线程查询；错误码取第一次失败并与原语义同样上抛。
std::size_t GetParallelWorkers(std::size_t limit){
    std::size_t workers=std::min<std::size_t>({std::max(1u,std::thread::hardware_concurrency()),limit});
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
    const auto forced=parallelWorkerOverride.load(std::memory_order_relaxed);
    if(forced)workers=std::min(forced,limit);
#endif
    return workers;
}
// 注入开关只在诊断构建中读取；正式构建为恒假并由编译器折叠。
bool InjectParallelThreadCreateFailure(int site){
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
    if(!parallelThreadCreateFailure.load(std::memory_order_relaxed))return false;
    const int target=parallelThreadCreateFailureSite.load(std::memory_order_relaxed);
    return target<0 || target==site;
#else
    (void)site;return false;
#endif
}
// 高频树遍历里的取消/截止轮询：每 1024 次节点访问检查一次，保持微秒级响应，
// 避免大网格逐体素路径里每个节点一次 steady_clock 成为主要成本。
thread_local unsigned cancelCheckTick=0;
inline void CheckCancelThrottled(const RoiOperationRequest& request){
    if((++cancelCheckTick&0x3FF)==0)CheckCancel(request);
}
// 主线程在等待工作线程时轮询取消回调/截止时间；工作线程按项检查共享 stop。
// 期望值必须等于“会自增 finished 的参与者数”（主线程自增时含主线程）；
// 线程创建失败时由 failure 立即结束等待，避免不可达的期望值造成无限忙等。
// 返回 1=取消、2=截止，0=参与者全部结束或失败已记录（失败由 failure 槽汇报）。
int WaitWorkersWithCancel(std::vector<std::thread>& pool,std::atomic<std::size_t>& finished,std::size_t expected,
    const RoiOperationRequest& request,std::atomic<bool>& stop,const std::atomic<int>& failure){
    while(finished.load(std::memory_order_relaxed)<expected){
        if(failure.load(std::memory_order_relaxed))break;
        bool cancelled=false;
        try{cancelled=request.getCancelled && request.getCancelled();}catch(...){cancelled=true;}
        if(cancelled){stop.store(true,std::memory_order_relaxed);return 1;}
        if(std::chrono::steady_clock::now()>=request.deadline){stop.store(true,std::memory_order_relaxed);return 2;}
        std::this_thread::yield();
    }
    (void)pool;return 0;
}
void ThrowParallelFailure(int code,const char* fallback){
    throw Failure{static_cast<RoiError>(code),code==int(RoiError::Cancelled)?"ROI operation cancelled.":
        code==int(RoiError::DeadlineExceeded)?"ROI operation deadline exceeded.":
        code==int(RoiError::TooLarge)?"ROI allocation failed.":fallback};
}
template<class Body>
void RunParallelIndexed(const RoiOperationRequest& request,std::size_t count,std::size_t maxWorkers,Body&& body){
    std::atomic<std::size_t> next{0};std::atomic<int> failure{0};std::atomic<bool> stop{false};std::atomic<std::size_t> finished{0};
    RoiOperationRequest threaded=request;threaded.getCancelled={};
    std::mutex messageMutex;std::string failureMessage;
    // 首次失败的错误码与具体消息一起保留：并行体里的 Require 消息不因并行为
    // 统一文案（复核 F5），错误码与原串行路径一致。
    const auto recordFailure=[&](RoiError error,const char* message){
        int expected=0;
        if(failure.compare_exchange_strong(expected,int(error)) && message){
            std::lock_guard<std::mutex> lock(messageMutex);failureMessage=message;}
        stop.store(true,std::memory_order_relaxed);};
    const auto record=[&](RoiError error){recordFailure(error,nullptr);};
    const std::size_t workers=GetParallelWorkers(maxWorkers);
    const std::size_t expectedThreads=workers>1?workers-1:0;
    const auto worker=[&](std::size_t slot,bool mainThread){
        try{
            for(;;){
                if(stop.load(std::memory_order_relaxed))break;
                const auto index=next.fetch_add(1,std::memory_order_relaxed);if(index>=count)break;
                if(mainThread){CheckCancel(request);body(index,request,slot);}
                else{if(std::chrono::steady_clock::now()>=threaded.deadline)throw Failure{RoiError::DeadlineExceeded,"ROI operation deadline exceeded."};body(index,threaded,slot);}
            }
        }catch(const Failure& e){recordFailure(e.error,e.message);}
        catch(const std::bad_alloc&){record(RoiError::TooLarge);}
        catch(...){record(RoiError::InvalidRequest);}
        finished.fetch_add(1,std::memory_order_relaxed);
    };
    std::vector<std::thread> pool;pool.reserve(expectedThreads);
    for(std::size_t w=1;w<workers;++w){
        if(InjectParallelThreadCreateFailure(0)){record(RoiError::InvalidRequest);break;}
        try{pool.emplace_back(worker,w,false);}catch(...){record(RoiError::InvalidRequest);break;}}
    worker(0,true);
    // 主线程也自增 finished，期望值 = 实际创建的池线程数 + 1。
    const int cancelled=WaitWorkersWithCancel(pool,finished,pool.size()+1,request,stop,failure);
    for(auto& thread:pool)thread.join();
    if(cancelled)ThrowParallelFailure(cancelled==1?int(RoiError::Cancelled):int(RoiError::DeadlineExceeded),"ROI operation failed.");
    if(failure.load()){
        std::string message;
        {std::lock_guard<std::mutex> lock(messageMutex);message=failureMessage;}
        ThrowParallelFailure(failure.load(),message.empty()?"ROI operation failed.":message.c_str());
    }
}
template<class Body>
void RunParallelSlices(const RoiOperationRequest& request,std::int64_t firstZ,std::int64_t lastZ,std::size_t maxWorkers,Body&& body){
    if(lastZ<firstZ)return;
    const auto count=std::size_t(lastZ-firstZ+1);
    RunParallelIndexed(request,count,maxWorkers,[&](std::size_t index,const RoiOperationRequest& check,std::size_t slot){
        body(firstZ+std::int64_t(index),check,slot);});
}
bool Insert(Cells& cells,const Index& index,const RoiOperationRequest&){return cells.insert(index);}
Point GetPoint(const GridGeometry3D& g,const Index& i) {
    Point p=g.origin;for (int r=0;r<3;++r) for (int a=0;a<3;++a) p[r]+=g.direction[r*3+a]*g.spacing[a]*i[a];return p;
}
double GetBoundsDistance(const std::array<double,6>& bounds,const Point& p){
    double sum=0;for(int a=0;a<3;++a){const double delta=std::max({bounds[a*2]-p[a],0.,p[a]-bounds[a*2+1]});sum+=delta*delta;}return std::sqrt(sum);
}
bool GetThresholdTargetCoversGrid(const ImageGrid3DPayload& image,const DataRevisionRef& source,
    const RoiReadSnapshot& target,const RoiQuery& query) {
    if(!target || target->GetSource()!=source || image.GetValidityMask())return false;
    const auto& grid=image.GetGeometry();const auto& definition=target->GetDefinition();
    if(std::any_of(definition.nodes.begin(),definition.nodes.end(),[](const auto& node){return !node.domainConstraints.empty();}))return false;
    if(grid.direction!=std::array<double,9>{1,0,0,0,1,0,0,0,1} || definition.source!=source || definition.nodes.size()!=1)return false;
    const auto& node=definition.nodes.front();const auto& box=node.primitive;
    const bool sourceDomain=node.kind==RoiNodeKind::SourceDomain;
    if(!sourceDomain && (node.kind!=RoiNodeKind::Primitive || box.shape!=RoiShape::Box || box.boundaryPolicy!=RoiBoundaryPolicy::Closed || box.mask || box.voxels || !box.labels.empty()))return false;
    const auto& matrix=sourceDomain?roiIdentityMatrix:box.localToSource;
    if(matrix[12]!=0 || matrix[13]!=0 || matrix[14]!=0 || matrix[15]!=1)return false;
    for(int a=0;a<3;++a){
        // 极端/次正规比例不进入证明，避免把不受控的浮点尺度也纳入快路。
        if(!(matrix[a*4+a]>0) || !(grid.spacing[a]>std::numeric_limits<double>::min()) || !std::isnormal(matrix[a*4+a]) || !std::isnormal(grid.spacing[a])
            || !std::isnormal(1./matrix[a*4+a]) || !std::isnormal(1./grid.spacing[a]) || !std::isnormal(grid.spacing[a]/matrix[a*4+a]))return false;
        for(int b=0;b<3;++b)if(a!=b && matrix[a*4+b]!=0)return false;
    }
    // 正对角使 GetPoint、源逆变换、Box 逆变换各轴独立。有限浮点仿射
    // 非严格单调，故各轴两端均在原 Query 的闭区间内，就足以保证所有
    // 中间合法索引也在区间内（舍入造成的平台不影响包含关系）。同源且无
    // mask，单 SourceDomain 或 Closed Box 无其他谓词；SourceDomain 在源域
    // 外仍为 false，不能省掉以下原 Query 的八角源域核验。核验同时覆盖源域
    // 的 1e-9 容差和 Box 的 1e-12 容差。CropV1/一般仿射一律走原查询。
    for(unsigned corner=0;corner<8;++corner){Index i{};for(int a=0;a<3;++a)i[a]=grid.extent[a*2+((corner>>a)&1)];
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
        ++thresholdCornerQueries;
#endif
        if(!query.GetContains(GetPoint(grid,i)))return false;
    }
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
    ++thresholdIdentityTargets;
#endif
    return true;
}
Point Transform(const Matrix& m,const Point& p) {
    return {m[0]*p[0]+m[1]*p[1]+m[2]*p[2]+m[3],m[4]*p[0]+m[5]*p[1]+m[6]*p[2]+m[7],m[8]*p[0]+m[9]*p[1]+m[10]*p[2]+m[11]};
}
Matrix Invert(const Matrix& m) {
    Require(std::all_of(m.begin(),m.end(),[](double x){return std::isfinite(x);}) && m[12]==0 && m[13]==0 && m[14]==0 && m[15]==1,RoiError::InvalidGeometry,"ROI transform must be affine.");
    Matrix result=roiIdentityMatrix; double a[3][6]{};
    for (int r=0;r<3;++r) {for (int c=0;c<3;++c) a[r][c]=m[r*4+c];a[r][r+3]=1;}
    for (int c=0;c<3;++c) {
        int pivot=c;for (int r=c+1;r<3;++r) if (std::abs(a[r][c])>std::abs(a[pivot][c])) pivot=r;
        Require(std::abs(a[pivot][c])>std::numeric_limits<double>::min(),RoiError::InvalidGeometry,"ROI transform is singular.");
        for (int j=0;j<6;++j) std::swap(a[pivot][j],a[c][j]);
        const double d=a[c][c];for (int j=0;j<6;++j) a[c][j]/=d;
        for (int r=0;r<3;++r) if (r!=c) {const double f=a[r][c];for (int j=0;j<6;++j) a[r][j]-=f*a[c][j];}
    }
    for (int r=0;r<3;++r) {for (int c=0;c<3;++c) result[r*4+c]=a[r][c+3];result[r*4+3]=-(result[r*4]*m[3]+result[r*4+1]*m[7]+result[r*4+2]*m[11]);}
    return result;
}
Matrix Multiply(const Matrix& a,const Matrix& b){Matrix result{};for(int r=0;r<4;++r)for(int c=0;c<4;++c)for(int k=0;k<4;++k)result[r*4+c]+=a[r*4+k]*b[k*4+c];return result;}
double Dot(const Point& a,const Point& b);
Point Subtract(Point a,const Point& b);
Point Linear(const Matrix& m,const Point& p){return {m[0]*p[0]+m[1]*p[1]+m[2]*p[2],m[4]*p[0]+m[5]*p[1]+m[6]*p[2],m[8]*p[0]+m[9]*p[1]+m[10]*p[2]};}
// 单位轴的稳定正交基，保留完整 M（含镜像和剪切），不提取世界轴缩放。
Matrix CylinderFrame(const Point& centre,Point axis,double radius,double height)
{
    const double length=std::hypot(axis[0],axis[1],axis[2]);for(auto& value:axis)value/=length;
    const int least=std::abs(axis[0])<std::abs(axis[1])?(std::abs(axis[0])<std::abs(axis[2])?0:2):(std::abs(axis[1])<std::abs(axis[2])?1:2);
    Point u{};u[least]=1;const double projection=Dot(u,axis);for(int a=0;a<3;++a)u[a]-=projection*axis[a];
    const double ul=std::hypot(u[0],u[1],u[2]);for(auto& value:u)value/=ul;
    const Point v{axis[1]*u[2]-axis[2]*u[1],axis[2]*u[0]-axis[0]*u[2],axis[0]*u[1]-axis[1]*u[0]};
    Matrix b=roiIdentityMatrix;for(int r=0;r<3;++r){b[r*4]=radius*u[r];b[r*4+1]=radius*v[r];b[r*4+2]=height*.5*axis[r];b[r*4+3]=centre[r];}return b;
}

RoiDefinition ExpandBrushes(const RoiDefinition& definition,const RoiOperationRequest& request)
{
    RoiDefinition expanded{definition.source,{}};std::vector<std::uint32_t> mapping;
    const auto append=[&](RoiNode node){Require(expanded.nodes.size()<roiNodeLimit,RoiError::TooLarge,"Brush node indices overflow.");expanded.nodes.push_back(std::move(node));return static_cast<std::uint32_t>(expanded.nodes.size()-1);};
    for(auto node:definition.nodes){
        CheckCancel(request);
        if(node.kind==RoiNodeKind::Primitive && node.primitive.shape==RoiShape::Brush){
            const auto& p=node.primitive;
            Require(p.path.size()<=roiNodeLimit/4,RoiError::TooLarge,"Brush expansion exceeds node index range.");
            const bool planar=p.height>0;const Matrix inverse=planar?Invert(p.localToSource):roiIdentityMatrix;
            std::optional<std::uint32_t> root;
            const auto leaf=[&](RoiPrimitive primitive){const auto index=append({RoiNodeKind::Primitive,std::move(primitive)});root=root?append({RoiNodeKind::Union,{},*root,index}):index;};
            for(std::size_t k=0;k<p.path.size();++k){
                CheckCancel(request);const Point point=planar?Transform(inverse,p.path[k]):p.path[k];RoiPrimitive end;
                if(planar){end.shape=RoiShape::EllipticCylinder;Matrix frame=roiIdentityMatrix;frame[0]=frame[5]=p.radius;frame[3]=point[0];frame[7]=point[1];end.localToSource=Multiply(p.localToSource,frame);end.depth=p.depth;}
                else{end.shape=RoiShape::Sphere;end.origin=point;end.radius=p.radius;}
                leaf(std::move(end));if(!k)continue;
                const auto previous=planar?Transform(inverse,p.path[k-1]):p.path[k-1];auto delta=Subtract(point,previous);if(planar)delta[2]=0;
                const double length=std::hypot(delta[0],delta[1],delta[2]);if(length==0)continue;
                RoiPrimitive segment;Point centre{};for(int a=0;a<3;++a)centre[a]=(point[a]+previous[a])*.5;
                if(planar){segment.shape=RoiShape::Box;Matrix frame=roiIdentityMatrix;
                    frame[0]=delta[0]*.5;frame[4]=delta[1]*.5;frame[1]=-delta[1]/length*p.radius;frame[5]=delta[0]/length*p.radius;
                    frame[10]=(p.depth[1]-p.depth[0])*.5;frame[3]=centre[0];frame[7]=centre[1];frame[11]=(p.depth[0]+p.depth[1])*.5;
                    segment.localToSource=Multiply(p.localToSource,frame);
                }else{segment.shape=RoiShape::EllipticCylinder;segment.localToSource=CylinderFrame(centre,delta,p.radius,length);segment.depth={-1,1};}
                leaf(std::move(segment));
            }
            expanded.nodes[*root].domainConstraints=std::move(node.domainConstraints);mapping.push_back(*root);
        }else{
            if(node.kind==RoiNodeKind::Union || node.kind==RoiNodeKind::Intersection || node.kind==RoiNodeKind::Difference){node.left=mapping[node.left];node.right=mapping[node.right];}
            mapping.push_back(append(std::move(node)));
        }
    }
    return expanded;
}

RoiDefinition TransformAnalytic(const RoiDefinition& input,const ImageGrid3DPayload& image,DataRevisionRef target,const Matrix& matrix,const RoiTransformParams& params,const RoiOperationRequest& request)
{
    const bool unified=params.domainPolicy==RoiTransformDomainPolicy::InverseMappedSourceV1;
    const bool reencode=params.geometryPolicy==RoiTransformGeometryPolicy::ReencodeRepresentableV1;
    const auto definition=reencode?ExpandBrushes(input,request):input;
    if(!unified && target!=definition.source && image.GetValidityMask())Require(std::all_of(image.GetValidityMask()->begin(),image.GetValidityMask()->end(),[](auto value){return value!=0;}),RoiError::UnsupportedRoi,"DomainRequiresResampling: non-rectangular legacy source domain.");
    const auto inverse=Invert(matrix);const auto& grid=image.GetGeometry();
    Matrix index=roiIdentityMatrix;for(int r=0;r<3;++r){for(int a=0;a<3;++a)index[r*4+a]=grid.direction[r*3+a]*grid.spacing[a];index[r*4+3]=grid.origin[r];}
    const auto toIndex=Invert(index);RoiDefinition domain{definition.source,{}};
    for(int a=0;a<3;++a)for(int side=0;side<2;++side){
        RoiNode node;node.primitive.shape=RoiShape::HalfSpace;Point p{};p[a]=grid.extent[a*2+side];node.primitive.origin=Transform(index,p);
        for(int r=0;r<3;++r)node.primitive.normal[r]=(side?-1.:1.)*toIndex[a*4+r];
        const auto left=static_cast<std::uint32_t>(domain.nodes.size()-1);domain.nodes.push_back(node);
        if(domain.nodes.size()>1)domain.nodes.push_back({RoiNodeKind::Intersection,{},left,static_cast<std::uint32_t>(domain.nodes.size()-1)});
    }
    RoiDefinition transformed{target,{}};std::vector<std::uint32_t> mapping;
    const auto append=[&](const RoiDefinition& d){const auto base=static_cast<std::uint32_t>(transformed.nodes.size());for(auto node:d.nodes){if(node.kind==RoiNodeKind::Union || node.kind==RoiNodeKind::Intersection || node.kind==RoiNodeKind::Difference){node.left+=base;node.right+=base;}transformed.nodes.push_back(std::move(node));}return static_cast<std::uint32_t>(transformed.nodes.size()-1);};
    for(auto node:definition.nodes){
        if(!unified && node.kind==RoiNodeKind::SourceDomain && target!=definition.source){
            const auto root=append(domain);transformed.nodes[root].domainConstraints=std::move(node.domainConstraints);mapping.push_back(root);continue;}
        if(node.kind==RoiNodeKind::Union || node.kind==RoiNodeKind::Intersection || node.kind==RoiNodeKind::Difference){node.left=mapping[node.left];node.right=mapping[node.right];}
        transformed.nodes.push_back(std::move(node));mapping.push_back(static_cast<std::uint32_t>(transformed.nodes.size()-1));
    }
    if(!unified && target!=definition.source){const auto root=static_cast<std::uint32_t>(transformed.nodes.size()-1),domainRoot=append(domain);transformed.nodes.push_back({RoiNodeKind::Intersection,{},root,domainRoot});}
    double scale=0;for(int r=0;r<3;++r)scale+=matrix[r*4]*matrix[r*4];scale=std::sqrt(scale);bool uniform=scale>0;
    for(int a=0;a<3;++a)for(int b=0;b<3;++b){double dot=0;for(int r=0;r<3;++r)dot+=matrix[r*4+a]*matrix[r*4+b];if(std::abs(dot-(a==b?scale*scale:0))>1e-9*std::max(1.,scale*scale))uniform=false;}
    for(auto& node:transformed.nodes){CheckCancel(request);
        for(auto& constraint:node.domainConstraints){constraint.sourceToIndex=Multiply(constraint.sourceToIndex,inverse);constraint.contentDigest=RoiEvaluator::GetDomainDigest(constraint);}
        if(node.kind!=RoiNodeKind::Primitive)continue;auto& p=node.primitive;
        Require(p.shape!=RoiShape::MaskReference && p.shape!=RoiShape::VoxelSet,RoiError::UnsupportedRoi,"Voxel ROI transforms require explicit resampling.");
        if(p.shape==RoiShape::Sphere){Matrix sphere=roiIdentityMatrix;for(int a=0;a<3;++a){sphere[a*4+a]=p.radius;sphere[a*4+3]=p.origin[a];}p={};p.shape=RoiShape::Ellipsoid;p.localToSource=Multiply(matrix,sphere);}
        else if(p.shape==RoiShape::EllipticCylinder){
            p.localToSource=Multiply(matrix,p.localToSource);
            if(p.height>0. && p.radius>0.){
                const auto& frame=p.localToSource;
                Point x{frame[0],frame[4],frame[8]},y{frame[1],frame[5],frame[9]};
                const auto rx=std::hypot(x[0],x[1],x[2]),ry=std::hypot(y[0],y[1],y[2]);
                constexpr double tolerance=1e-9;
                p.radius=0.;
                if(std::isfinite(rx) && std::isfinite(ry) && rx>0. && ry>0.
                    && std::abs(rx-ry)<=tolerance*std::max(rx,ry)){
                    for(int a=0;a<3;++a){x[a]/=rx;y[a]/=ry;}
                    if(std::abs(Dot(x,y))<=tolerance)p.radius=rx+(ry-rx)*.5;
                }
            }
        }
        else if(p.shape==RoiShape::Box || p.shape==RoiShape::Ellipsoid || p.shape==RoiShape::RoundedRectangle || p.shape==RoiShape::Contour)p.localToSource=Multiply(matrix,p.localToSource);
        else if(p.shape==RoiShape::HalfSpace){const auto normal=p.normal;p.origin=Transform(matrix,p.origin);for(int r=0;r<3;++r)p.normal[r]=inverse[r]*normal[0]+inverse[4+r]*normal[1]+inverse[8+r]*normal[2];}
        else if(p.shape==RoiShape::ProjectedContour){const double before=std::hypot(p.sourceToView[8],p.sourceToView[9],p.sourceToView[10]);p.sourceToView=Multiply(p.sourceToView,inverse);const double after=std::hypot(p.sourceToView[8],p.sourceToView[9],p.sourceToView[10]);p.depth[0]*=before/after;p.depth[1]*=before/after;}
        else if(reencode && p.shape==RoiShape::Cylinder){const auto frame=CylinderFrame(p.origin,p.normal,p.radius,p.height);p={};p.shape=RoiShape::EllipticCylinder;p.localToSource=Multiply(matrix,frame);p.depth={-1,1};}
        else if(reencode && p.shape==RoiShape::Cone){
            const auto frame=CylinderFrame(p.origin,p.normal,1,2);
            const auto u=Linear(matrix,{frame[0],frame[4],frame[8]}),v=Linear(matrix,{frame[1],frame[5],frame[9]}),axis=Linear(matrix,{frame[2],frame[6],frame[10]});
            const double ur=std::hypot(u[0],u[1],u[2]),vr=std::hypot(v[0],v[1],v[2]),ax=std::hypot(axis[0],axis[1],axis[2]);
            // 规范化 Gram 容差沿用几何验证 1e-9；仅接受圆截面且轴垂直的特例。
            Require(std::isfinite(ur) && std::isfinite(vr) && std::isfinite(ax) && ur>0 && vr>0 && ax>0
                && std::abs(ur-vr)<=1e-9*std::max(ur,vr) && std::abs(Dot(u,v)/(ur*vr))<=1e-9
                && std::abs(Dot(u,axis)/(ur*ax))<=1e-9 && std::abs(Dot(v,axis)/(vr*ax))<=1e-9,
                RoiError::UnsupportedRoi,"ConeRequiresResampling: transformed cone is elliptic or oblique; set rasterize=true.");
            p.origin=Transform(matrix,p.origin);for(int a=0;a<3;++a)p.normal[a]=axis[a]/ax;p.radius*=ur;p.height*=ax;
        }
        else if(p.shape==RoiShape::Cylinder || p.shape==RoiShape::Cone || p.shape==RoiShape::Brush){Require(uniform,RoiError::UnsupportedRoi,"Non-uniform cylinder/brush transforms require explicit resampling.");
            p.radius*=scale;if(p.shape==RoiShape::Cylinder || p.shape==RoiShape::Cone){p.height*=scale;p.origin=Transform(matrix,p.origin);const auto normal=p.normal;for(int r=0;r<3;++r)p.normal[r]=matrix[r*4]*normal[0]+matrix[r*4+1]*normal[1]+matrix[r*4+2]*normal[2];}
            else{for(auto& point:p.path)point=Transform(matrix,point);if(p.height>0){p.localToSource=Multiply(matrix,p.localToSource);for(int r=0;r<3;++r)for(int a=0;a<3;++a)p.localToSource[r*4+a]/=scale;p.depth[0]*=scale;p.depth[1]*=scale;}}
        }
    }
    if(unified){
        RoiDomainConstraint constraint;constraint.extent=grid.extent;constraint.sourceToIndex=Multiply(toIndex,inverse);
        if(image.GetValidityMask())constraint.validity=*image.GetValidityMask();
        constraint.contentDigest=RoiEvaluator::GetDomainDigest(constraint);
        transformed.nodes.back().domainConstraints.push_back(std::move(constraint));
    }
    return transformed;
}
double GetVoxelVolume(const GridGeometry3D& g) {
    const auto& d=g.direction;
    return std::abs(d[0]*(d[4]*d[8]-d[5]*d[7])-d[1]*(d[3]*d[8]-d[5]*d[6])+d[2]*(d[3]*d[7]-d[4]*d[6]))*g.spacing[0]*g.spacing[1]*g.spacing[2];
}
bool GetInGrid(const GridGeometry3D& g,const Index& i) {
    for (int a=0;a<3;++a) if (i[a]<g.extent[a*2] || i[a]>g.extent[a*2+1]) return false;return true;
}
std::size_t GetOffset(const GridGeometry3D& g,const Index& i) {
    return static_cast<std::size_t>(i[0]-g.extent[0])+static_cast<std::size_t>(g.dimensions[0])*(static_cast<std::size_t>(i[1]-g.extent[2])+static_cast<std::size_t>(g.dimensions[1])*static_cast<std::size_t>(i[2]-g.extent[4]));
}
bool GetValidCell(const ImageGrid3DPayload& image,const Index& i) {
    return GetInGrid(image.GetGeometry(),i) && (!image.GetValidityMask() || (*image.GetValidityMask())[GetOffset(image.GetGeometry(),i)]!=0);
}
std::optional<std::array<int,6>> GetCellExtent(const GridGeometry3D& g,const std::optional<std::array<double,6>>& bounds) {
    auto extent=g.extent;
    if(bounds){
        for(int a=0;a<3;++a)if((*bounds)[a*2]>(*bounds)[a*2+1])return {};
        Matrix matrix=roiIdentityMatrix;for(int r=0;r<3;++r){for(int a=0;a<3;++a)matrix[r*4+a]=g.direction[r*3+a]*g.spacing[a];matrix[r*4+3]=g.origin[r];}
        const auto inverse=Invert(matrix);std::array<double,6> indexed{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
        for(unsigned k=0;k<8;++k){const auto p=Transform(inverse,{(*bounds)[(k&1)?1:0],(*bounds)[(k&2)?3:2],(*bounds)[(k&4)?5:4]});for(int a=0;a<3;++a){indexed[a*2]=std::min(indexed[a*2],p[a]);indexed[a*2+1]=std::max(indexed[a*2+1],p[a]);}}
        for(int a=0;a<3;++a){const double low=std::max(double(extent[a*2]),std::ceil(indexed[a*2]-1e-9)),high=std::min(double(extent[a*2+1]),std::floor(indexed[a*2+1]+1e-9));if(low>high)return {};extent[a*2]=static_cast<int>(low);extent[a*2+1]=static_cast<int>(high);}
    }
    return extent;
}
template<class F> void ForCells(const ImageGrid3DPayload& image,const RoiOperationRequest& request,F visit,
    std::optional<std::array<double,6>> bounds={}) {
    const auto range=GetCellExtent(image.GetGeometry(),bounds);if(!range)return;const auto& extent=*range;
    for (std::int64_t z=extent[4];z<=extent[5];++z) for (std::int64_t y=extent[2];y<=extent[3];++y) {
        CheckCancel(request);
        for (std::int64_t x=extent[0];x<=extent[1];++x) {if(!((x-extent[0])%1024))CheckCancel(request);Index i{static_cast<int>(x),static_cast<int>(y),static_cast<int>(z)};if (GetValidCell(image,i)) visit(i);}
    }
}
// 变换重采样的逐体素谓词路径：按 z 切片并行，每个工作槽独占查询实例。
// 访问顺序、有效格过滤与 run 合并规则同原 ForCells + TransformRunSink。
Cells GetTransformRasterBinary(const ImageGrid3DPayload& image,const RoiReadSnapshot& input,
    const Matrix& inverse,const std::optional<std::array<double,6>>& bounds,const RoiOperationRequest& request){
    Cells cells;const auto range=GetCellExtent(image.GetGeometry(),bounds);if(!range)return cells;
    const auto& extent=*range;const auto& grid=image.GetGeometry();
    const std::size_t zCount=std::size_t(extent[5]-extent[4]+1);
    std::vector<Cells> slices(zCount);
    std::vector<RoiQueryResult> queries(GetParallelWorkers(16));
    const auto makeQuery=[&](std::size_t slot)->RoiQuery&{
        auto& prepared=queries[slot];if(prepared.query)return *prepared.query;
        auto result=input->GetQuery();
        Require(result.error==RoiError::None && result.query,result.error==RoiError::None?RoiError::Unavailable:result.error,"ROI transform query is unavailable.");
        prepared=std::move(result);return *prepared.query;};
    RunParallelSlices(request,extent[4],extent[5],16,[&](std::int64_t z,const RoiOperationRequest&,std::size_t slot){
        auto& query=makeQuery(slot);auto& local=slices[std::size_t(z-extent[4])];
        for(std::int64_t y=extent[2];y<=extent[3];++y){
            std::int64_t first=1,last=0;
            const auto flush=[&](){if(last>=first)local.InsertRun({first,y,z},last);first=1;last=0;};
            for(std::int64_t x=extent[0];x<=extent[1];++x){
                const Index index{x,y,z};
                if(!GetValidCell(image,index))continue;
                if(!query.GetContains(Transform(inverse,GetPoint(grid,index)))){flush();continue;}
                if(last+1==x)last=x;else{flush();first=x;last=x;}
            }
            flush();
        }
    });
    for(auto& slice:slices)for(auto& row:std::move(slice).ReleaseRows())cells.AdoptRow(row.first,std::move(row.second));
    return cells;
}
// 保标签重采样：逐体素取标签并按 x 行合并；按 z 切片并行后按下标顺序拼接。
std::vector<RoiVoxelRun> GetTransformRasterLabels(const ImageGrid3DPayload& image,const RoiReadSnapshot& input,
    const Matrix& inverse,const RoiOperationRequest& request){
    std::vector<RoiVoxelRun> runs;const auto range=GetCellExtent(image.GetGeometry(),std::nullopt);if(!range)return runs;
    const auto& extent=*range;const auto& grid=image.GetGeometry();
    std::vector<std::vector<RoiVoxelRun>> slices(std::size_t(extent[5]-extent[4]+1));
    std::vector<std::unique_ptr<RoiLabelQuery>> queries(GetParallelWorkers(16));
    const auto makeQuery=[&](std::size_t slot)->RoiLabelQuery&{
        if(!queries[slot]){queries[slot]=RoiEvaluator::GetLabelQuery(input);
            Require(queries[slot]!=nullptr,RoiError::Unavailable,"ROI label query preparation failed.");}
        return *queries[slot];};
    RunParallelSlices(request,extent[4],extent[5],16,[&](std::int64_t z,const RoiOperationRequest&,std::size_t slot){
        auto& query=makeQuery(slot);auto& local=slices[std::size_t(z-extent[4])];
        for(std::int64_t y=extent[2];y<=extent[3];++y)for(std::int64_t x=extent[0];x<=extent[1];++x){
            const Index i{x,y,z};if(!GetValidCell(image,i))continue;
            const auto label=query.GetLabel(Transform(inverse,GetPoint(grid,i)));if(!label)continue;
            Require(label<=std::numeric_limits<std::uint32_t>::max(),RoiError::UnsupportedRoi,"SourceLabelWidth: sampled label exceeds UINT32_MAX.");
            if(!local.empty() && local.back().first[1]==i[1] && local.back().first[2]==i[2] && std::int64_t(local.back().last)+1==i[0] && local.back().label==label)local.back().last=static_cast<int>(i[0]);
            else local.push_back({{static_cast<int>(i[0]),static_cast<int>(i[1]),static_cast<int>(i[2])},static_cast<int>(i[0]),static_cast<std::uint32_t>(label)});
        }
    });
    // 按 z 顺序拼接并立即释放该片，避免"全部片 + 拼接结果"同时驻留；
    // 容量按 4M run 分块增长，峰值约为单个完整结果加一块余量。
    for(auto& slice:slices){
        const auto needed=runs.size()+slice.size();
        if(needed>runs.capacity())runs.reserve(needed+(1u<<22));
        runs.insert(runs.end(),std::make_move_iterator(slice.begin()),std::make_move_iterator(slice.end()));
        std::vector<RoiVoxelRun>().swap(slice);
    }
    return runs;
}
RoiReadSnapshot GetRead(const DataGraphSnapshot& graph,const DataRevisionRef& ref,const DataRevisionRef& source) {
    auto read=RoiEvaluator::GetRoi(graph,ref,source);Require(read.error==RoiError::None && read.roi,read.error,"ROI input cannot be read.");return read.roi;
}
RoiDefinition GetDefinition(const DataGraphSnapshot& graph,const DataRevisionRef& ref,const DataRevisionRef& source) {
    return GetRead(graph,ref,source)->GetDefinition();
}
RoiDefinition Combine(RoiDefinition a,const RoiDefinition& b,RoiNodeKind kind) {
    Require(a.source==b.source,RoiError::SourceMismatch,"ROI operands use different sources.");
    Require(!a.nodes.empty() && !b.nodes.empty() && a.nodes.size()+b.nodes.size()<roiNodeLimit,RoiError::TooLarge,"ROI node indices overflow.");
    const auto left=static_cast<std::uint32_t>(a.nodes.size()-1),base=static_cast<std::uint32_t>(a.nodes.size());
    for (auto node:b.nodes) {
        if (node.kind==RoiNodeKind::Union || node.kind==RoiNodeKind::Intersection || node.kind==RoiNodeKind::Difference) {node.left+=base;node.right+=base;}
        a.nodes.push_back(std::move(node));
    }
    a.nodes.push_back({kind,{},left,static_cast<std::uint32_t>(a.nodes.size()-1)});return a;
}
RoiDefinition GetVoxelDefinition(DataRevisionRef source,std::shared_ptr<const RoiVoxelSet> voxels,std::vector<std::uint64_t> labels={}) {
    RoiNode node;node.primitive.shape=RoiShape::VoxelSet;node.primitive.voxels=std::move(voxels);node.primitive.labels=std::move(labels);return {source,{std::move(node)}};
}
RoiVoxelRun GetVoxelRun(const Cells::Span& span,std::uint32_t label) {
    for(const auto value:span.first)Require(value>=INT_MIN && value<=INT_MAX,RoiError::TooLarge,"ROI output index overflow.");
    Require(span.last>=span.first[0] && span.last<=INT_MAX,RoiError::TooLarge,"ROI output run overflow.");
    return {{int(span.first[0]),int(span.first[1]),int(span.first[2])},int(span.last),label};
}
RoiDefinition GetVoxelDefinition(DataRevisionRef source,const Cells& cells) {
    std::vector<RoiVoxelRun> values;
    for(const auto& row:cells.GetRows())for(const auto& run:row.second)values.push_back(GetVoxelRun({{run.first,row.first[0],row.first[1]},run.second},1));
    return GetVoxelDefinition(source,std::make_shared<const RoiVoxelSet>(std::move(values)));
}
bool GetVoxelIndexRoundTrip(const GridGeometry3D& grid) {
    Matrix matrix=roiIdentityMatrix;
    for(int a=0;a<3;++a){matrix[a*4+a]=grid.spacing[a];matrix[a*4+3]=grid.origin[a];}
    return RoiGridRoundTrip::GetProven(grid,matrix,Invert(matrix));
}
bool GetCellsFromRuns(const ImageGrid3DPayload& image,const RoiReadSnapshot& read,const RoiQuery& query,
    const RoiOperationRequest& request,Cells& cells) {
    const auto& grid=image.GetGeometry();const auto& definition=read->GetDefinition();
    if(std::any_of(definition.nodes.begin(),definition.nodes.end(),[](const auto& node){return !node.domainConstraints.empty();}))return false;
    if(read->GetSource()!=request.source || definition.source!=request.source || image.GetValidityMask()
        || grid.direction!=std::array<double,9>{1,0,0,0,1,0,0,0,1} || definition.nodes.size()!=1)return false;
    // 本地 Invert 拒绝恰为 min() 的主元；先回退，让原 GetCellExtent
    // 决定空 bounds（无错误）与非空 bounds（原几何错误）的先后语义。
    for(int a=0;a<3;++a)if(!(grid.spacing[a]>std::numeric_limits<double>::min()) || !std::isnormal(grid.spacing[a]) || !std::isnormal(1./grid.spacing[a]))return false;
    const auto& node=definition.nodes.front();
    const bool voxel=node.kind==RoiNodeKind::Primitive && node.primitive.shape==RoiShape::VoxelSet && node.primitive.voxels;
    if(voxel){if(!GetVoxelIndexRoundTrip(grid))return false;}
    else if(!GetThresholdTargetCoversGrid(image,request.source,read,query))return false;
    const auto range=GetCellExtent(grid,read->GetBounds());if(!range)return true;const auto& extent=*range;
#if defined(MVVCVTK_ROI_DIAGNOSTICS) || defined(MVVCVTK_ROI_CELLS_DIAGNOSTICS)
    if(voxel)++getCellsVoxelTargets;else ++getCellsFullTargets;
#endif
    const auto* runs=voxel?&node.primitive.voxels->GetRuns():nullptr;
    for(std::int64_t z=extent[4];z<=extent[5];++z)for(std::int64_t y=extent[2];y<=extent[3];++y){
        // 与 ForCells 同一行序、同一行检查及每1024格检查；空行/空块也检查。
        CheckCancel(request);
        auto next=runs?std::lower_bound(runs->begin(),runs->end(),std::array<std::int64_t,2>{y,z},
            [](const auto& run,const auto& row){return std::array<std::int64_t,2>{run.first[1],run.first[2]}<row;}):std::vector<RoiVoxelRun>::const_iterator{};
        for(std::int64_t first=extent[0];first<=extent[1];first+=1024){
            CheckCancel(request);const auto last=std::min<std::int64_t>(extent[1],first+1023);
            if(!runs){cells.InsertRun({first,y,z},last);continue;}
            while(next!=runs->end() && next->first[1]==y && next->first[2]==z && next->last<first)++next;
            for(auto run=next;run!=runs->end() && run->first[1]==y && run->first[2]==z && run->first[0]<=last;++run){
                // GetCells 只保留二值成员；先按输入 label 选择，再由 InsertRun
                // 合并已选的相邻区间，输出仍由 GetVoxelDefinition 统一为 label 1。
                const auto& labels=node.primitive.labels;
                if(!labels.empty() && std::find(labels.begin(),labels.end(),run->label)==labels.end())continue;
                cells.InsertRun({std::max<std::int64_t>(first,run->first[0]),y,z},std::min<std::int64_t>(last,run->last));
            }
        }
    }
    return true;
}
Cells GetCells(const ImageGrid3DPayload& image,const RoiReadSnapshot& read,const RoiOperationRequest& request) {
    const auto query=read->GetQuery();Require(query.error==RoiError::None && query.query,query.error,"ROI query preparation failed.");
    Cells cells;if(GetCellsFromRuns(image,read,*query.query,request,cells))return cells;
#if defined(MVVCVTK_ROI_DIAGNOSTICS) || defined(MVVCVTK_ROI_CELLS_DIAGNOSTICS)
    ++getCellsFallbackTargets;
#endif
    ForCells(image,request,[&](const Index& i){
#if defined(MVVCVTK_ROI_DIAGNOSTICS) || defined(MVVCVTK_ROI_CELLS_DIAGNOSTICS)
        ++getCellsScanQueries;
#endif
        if (query.query->GetContains(GetPoint(image.GetGeometry(),i))) Insert(cells,i,request);},read->GetBounds());return cells;
}
bool GetTransformIdentityCells(const ImageGrid3DPayload& source,const ImageGrid3DPayload& destination,
    const RoiReadSnapshot& read,const RoiQuery& query,const RoiTransformParams& params,const RoiOperationRequest& request,Cells& cells) {
    const auto& a=source.GetGeometry();const auto& b=destination.GetGeometry();
    if(params.sourceToTarget!=roiIdentityMatrix || a.extent!=b.extent || a.dimensions!=b.dimensions
        || a.origin!=b.origin || a.spacing!=b.spacing || a.direction!=b.direction || destination.GetValidityMask())return false;
    // 同网格时原逆变换不改变采样点；复用逐轴往返证明、源 mask 和谓词门控。
    return GetCellsFromRuns(source,read,query,request,cells);
}
std::optional<std::array<double,6>> GetTransformRunBounds(const ImageGrid3DPayload& source,const ImageGrid3DPayload& destination,
    const RoiReadSnapshot& read,const RoiTransformParams& params) {
    const auto& definition=read->GetDefinition();
    if(definition.nodes.size()!=1 || definition.nodes.front().kind!=RoiNodeKind::Primitive
        || definition.nodes.front().primitive.shape!=RoiShape::VoxelSet)return {};
    // 整数中心/单位网格和整数平移的逆采样可精确表示。仅在此子域裁剪，
    // 不把一般仿射的浮点误差或解析形状容差假定成固定 epsilon。
    for(const auto* image:{&source,&destination}){const auto& grid=image->GetGeometry();
        if(grid.origin!=Point{0,0,0} || grid.spacing!=Point{1,1,1}
            || grid.direction!=std::array<double,9>{1,0,0,0,1,0,0,0,1})return {};}
    auto linear=params.sourceToTarget;for(int a=0;a<3;++a){const auto t=linear[a*4+3];
        if(!std::isfinite(t) || std::floor(t)!=t || std::abs(t)>double(INT_MAX))return {};linear[a*4+3]=0;}
    if(linear!=roiIdentityMatrix)return {};
    auto bounds=definition.nodes.front().primitive.voxels->GetIndexBounds(definition.nodes.front().primitive.labels);
    for(int a=0;a<3;++a){bounds[a*2]+=params.sourceToTarget[a*4+3]-1;bounds[a*2+1]+=params.sourceToTarget[a*4+3]+1;}
    return bounds;
}
std::vector<Index> GetNeighbours(RoiConnectivity connectivity) {
    Require(connectivity==RoiConnectivity::Faces || connectivity==RoiConnectivity::Full,RoiError::InvalidRequest,"Invalid ROI connectivity.");
    std::vector<Index> offsets;for (int z=-1;z<=1;++z) for (int y=-1;y<=1;++y) for (int x=-1;x<=1;++x)
        if ((x||y||z) && (connectivity==RoiConnectivity::Full || std::abs(x)+std::abs(y)+std::abs(z)==1)) offsets.push_back({x,y,z});return offsets;
}
Index Add(const Index& a,const Index& b) {
    // 输入 int 网格加最多两步 int 半径，临时索引始终在 int64_t 内。
    return {a[0]+b[0],a[1]+b[1],a[2]+b[2]};
}
std::vector<Cells::Span> GetKernel(const GridGeometry3D& grid,const RoiMorphologyParams& params,const RoiOperationRequest& request) {
    Require(std::isfinite(params.radius) && params.radius>=0,RoiError::InvalidRequest,"ROI radius must be nonnegative.");
    Require(params.unit==RoiRadiusUnit::Millimetres || params.unit==RoiRadiusUnit::Voxels,RoiError::InvalidRequest,"Invalid ROI radius unit.");
    const auto shape=params.kernel.value_or(RoiMorphologyKernel::Sphere);
    Require(shape==RoiMorphologyKernel::Sphere || shape==RoiMorphologyKernel::Box,RoiError::InvalidRequest,"Invalid ROI kernel shape.");
    Matrix j=roiIdentityMatrix;for (int r=0;r<3;++r) for (int c=0;c<3;++c) j[r*4+c]=params.unit==RoiRadiusUnit::Voxels ? (r==c ? 1.0:0.0):grid.direction[r*3+c]*grid.spacing[c];
    const auto inverse=Invert(j);Index halo{};
    for (int a=0;a<3;++a) {const double size=std::ceil(params.radius*(shape==RoiMorphologyKernel::Box?std::abs(inverse[a*4])+std::abs(inverse[a*4+1])+std::abs(inverse[a*4+2]):std::hypot(inverse[a*4],inverse[a*4+1],inverse[a*4+2])));Require(std::isfinite(size) && size<INT_MAX,RoiError::TooLarge,"ROI neighbourhood exceeds index range.");halo[a]=static_cast<int>(size);}
    std::vector<Cells::Span> kernel;
    // 固定 Y/Z 后，物理球沿 X 的交集是一个区间；在离散最小值两侧二分，完全沿用 hypot 包含规则。
    const long double a=j[0]*j[0]+j[4]*j[4]+j[8]*j[8];
    for(std::int64_t z=-halo[2];z<=halo[2];++z)for(std::int64_t y=-halo[1];y<=halo[1];++y) {
        CheckCancel(request);const auto p=Transform(j,{0.,double(y),double(z)});
        if(shape==RoiMorphologyKernel::Box){
            // 三个线性闭区间求交，一行仍只输出一个X run，不展开立方核。
            long double first=-static_cast<long double>(halo[0]),last=static_cast<long double>(halo[0]);bool possible=true;
            for(int axis=0;axis<3;++axis){const long double coefficient=j[axis*4],offset=p[axis];
                if(coefficient==0){if(std::abs(offset)>params.radius)possible=false;continue;}
                auto low=(-static_cast<long double>(params.radius)-offset)/coefficient,high=(static_cast<long double>(params.radius)-offset)/coefficient;
                if(low>high)std::swap(low,high);first=std::max(first,low);last=std::min(last,high);}
            if(!possible || first>last)continue;
            auto low=std::max<std::int64_t>(-halo[0],static_cast<std::int64_t>(std::ceil(first))-1),high=std::min<std::int64_t>(halo[0],static_cast<std::int64_t>(std::floor(last))+1);
            const auto inside=[&](std::int64_t x){const auto q=Transform(j,{double(x),double(y),double(z)});return std::max({std::abs(q[0]),std::abs(q[1]),std::abs(q[2])})<=params.radius;};
            std::size_t probes=0;while(low<=high && !inside(low)){if(!(probes++%1024))CheckCancel(request);++low;}while(low<=high && !inside(high)){if(!(probes++%1024))CheckCancel(request);--high;}
            if(low<=high)kernel.push_back({{low,y,z},high});continue;
        }
        const long double b=j[0]*p[0]+j[4]*p[1]+j[8]*p[2];
        const auto inside=[&](std::int64_t x){const auto q=Transform(j,{double(x),double(y),double(z)});return std::hypot(q[0],q[1],q[2])<=params.radius;};
        const double center=static_cast<double>(-b/a);
        if(!std::isfinite(center)) {
            // 极端尺度使二次系数溢出/下溢时，按原度量扫描这一行，仍只保存连续区间。
            std::optional<int> first;
            for(std::int64_t x=-halo[0];x<=halo[0];++x) {
                if(!((x+halo[0])%1024))CheckCancel(request);
                if(inside(x)){if(!first)first=static_cast<int>(x);}
                else if(first){kernel.push_back({{*first,y,z},static_cast<int>(x-1)});first.reset();}
            }
            if(first)kernel.push_back({{*first,y,z},halo[0]});
            continue;
        }
        auto seed=static_cast<std::int64_t>(std::floor(std::clamp(center,-double(halo[0]),double(halo[0]))));
        if(!inside(seed)){if(seed==halo[0]||!inside(seed+1))continue;++seed;}
        std::int64_t low=-halo[0],high=seed;
        while(low<high){const auto mid=low+(high-low)/2;if(inside(mid))high=mid;else low=mid+1;}const auto first=low;
        low=seed;high=halo[0];
        while(low<high){const auto mid=low+(high-low+1)/2;if(inside(mid))low=mid;else high=mid-1;}
        kernel.push_back({{static_cast<int>(first),y,z},static_cast<int>(low)});
    }
    return kernel;
}
Cells Morph(const Cells& cells,const std::vector<Cells::Span>& kernel,bool dilate,const RoiOperationRequest& request) {
    Cells out;std::size_t visited=0;
    // 核仍按原物理度量生成；每个 X 区间整体平移/求交，不展开成员与核的笛卡尔积。
    if(dilate){for(const auto& row:cells.GetRows())for(const auto& run:row.second)for(const auto& d:kernel){
        if(!(visited++%1024))CheckCancel(request);
        const auto low=Add({run.first,row.first[0],row.first[1]},d.first),high=Add({run.second,row.first[0],row.first[1]},{d.last,d.first[1],d.first[2]});
        out.InsertRun(low,high[0]);}return out;}
    // 腐蚀按行独立：每次核区间只与原始 cells 的平移行求交，输出行坐标不变。
    // 逐行累积全部核区间后再一次性写入结果，省去“每个核区间重建整张 Cells”；
    // 区间运算与合并规则（相邻即并）与原 InsertRun 完全相同，结果集合逐位一致。
    Cells result;Cells::Runs current,next;
    for(const auto& row:cells.GetRows()){
        CheckCancel(request);current=row.second;
        for(const auto& d:kernel){
            if(current.empty())break;
            const auto& shifted=cells.GetRow({row.first[0]+d.first[1],row.first[1]+d.first[2]});
            next.clear();
            for(const auto& run:current){
                if(!(visited++%1024))CheckCancel(request);
                const auto low=run.first+d.first[0],high=run.second+d.last;
                auto other=std::lower_bound(shifted.begin(),shifted.end(),low,[](const auto& r,std::int64_t x){return r.second<x;});
                for(;other!=shifted.end() && other->first<=high;++other){
                    if(!(visited++%1024))CheckCancel(request);
                    const auto first=std::max(std::int64_t(run.first),std::int64_t(other->first)-d.first[0]);
                    const auto last=std::min(std::int64_t(run.second),std::int64_t(other->second)-d.last);
                    if(first>last)continue;
                    if(!next.empty() && next.back().second+1>=first)next.back().second=std::max(next.back().second,last);
                    else next.push_back({first,last});
                }
            }
            current.swap(next);
        }
        if(!current.empty())result.AdoptRow(row.first,Cells::Runs(current.begin(),current.end()));
    }return result;
}
// ---- 球核精确整数距离变换快路 ----
// 原实现把核展开成行区间，对每个输入行与每个核区间求平移/交集。球核是
// 整数偏移集 K={k: hypot(J k) <= radius}；当 K 恰为整数索引球
// {k: kx^2+ky^2+kz^2 <= D} 时，集合运算等价于精确整数平方距离阈值：
//   膨胀 p∈M⊕K ⇔ min_{q∈M} d2(p−q) <= D
//   腐蚀 p∈M⊖K ⇔ min_{q∉M} d2(p−q) >  D
// （K 关于原点对称，腐蚀的 p+k 与 p−k 等价。）全部为整数比较，无浮点
// 舍入；K 是索引球这一前提在计划阶段对 halo 盒内全部偏移逐项核验，
// 核验失败或规模超出上限时回退原逐核平移。
struct MorphEdtPlan final {
    bool valid=false;std::int64_t halo[3]{};std::uint32_t maximum=0,cap=0;
};
MorphEdtPlan GetMorphEdtPlan(const GridGeometry3D& grid,const RoiMorphologyParams& params,const RoiOperationRequest& request){
    MorphEdtPlan plan;
    if(params.kernel.value_or(RoiMorphologyKernel::Sphere)!=RoiMorphologyKernel::Sphere)return plan;
    if(!(params.radius>0))return plan;
    Matrix j=roiIdentityMatrix;
    for(int r=0;r<3;++r)for(int c=0;c<3;++c)j[r*4+c]=params.unit==RoiRadiusUnit::Voxels?(r==c?1.0:0.0):grid.direction[r*3+c]*grid.spacing[c];
    Matrix inverse;try{inverse=Invert(j);}catch(...){return plan;}
    std::int64_t halo[3]{};
    for(int a=0;a<3;++a){
        const double size=std::ceil(params.radius*std::hypot(inverse[a*4],inverse[a*4+1],inverse[a*4+2]));
        if(!std::isfinite(size) || size<1 || size>160)return plan;
        halo[a]=static_cast<std::int64_t>(size);
    }
    // 小核在原逐核平移下已很快，不额外占用整卷距离数组。
    if(std::max({halo[0],halo[1],halo[2]})<8)return plan;
    const std::uint64_t cube=std::uint64_t(2*halo[0]+1)*std::uint64_t(2*halo[1]+1)*std::uint64_t(2*halo[2]+1);
    if(cube>20000000ULL)return plan;
    const auto offsetSquared=[](std::int64_t x,std::int64_t y,std::int64_t z){
        return std::uint64_t(x)*std::uint64_t(x)+std::uint64_t(y)*std::uint64_t(y)+std::uint64_t(z)*std::uint64_t(z);};
    const auto inside=[&](std::int64_t x,std::int64_t y,std::int64_t z){
        const auto q=Transform(j,{double(x),double(y),double(z)});
        return std::hypot(q[0],q[1],q[2])<=params.radius;};
    std::uint64_t maximum=0;bool any=false;
    for(std::int64_t z=-halo[2];z<=halo[2];++z){CheckCancel(request);
        for(std::int64_t y=-halo[1];y<=halo[1];++y)for(std::int64_t x=-halo[0];x<=halo[0];++x){
            if(!inside(x,y,z))continue;maximum=std::max(maximum,offsetSquared(x,y,z));any=true;}}
    if(!any || maximum>65534ULL)return plan;
    // 索引球内偏移必须全部落在核枚举盒内，否则 K 不能由该球表示。
    for(int a=0;a<3;++a)if(maximum>std::uint64_t(halo[a])*std::uint64_t(halo[a]))return plan;
    for(std::int64_t z=-halo[2];z<=halo[2];++z){CheckCancel(request);
        for(std::int64_t y=-halo[1];y<=halo[1];++y)for(std::int64_t x=-halo[0];x<=halo[0];++x){
            if(inside(x,y,z)!=(offsetSquared(x,y,z)<=maximum))return plan;}}
    plan.valid=true;for(int a=0;a<3;++a)plan.halo[a]=halo[a];
    plan.maximum=static_cast<std::uint32_t>(maximum);plan.cap=plan.maximum+1;return plan;
}
std::int64_t CeilDivide(std::int64_t a,std::int64_t b){const std::int64_t quotient=a/b,remainder=a%b;return remainder>0?quotient+1:quotient;}
// 裂纹 run 可达数千万条：分块存储避免 vector 几何扩容时的瞬时双份内存，
// 并允许最终输出时逐块释放。索引按 2^20 对齐，块内偏移用位运算。
template<class T> class ChunkedArray final {
public:
    static constexpr std::size_t ChunkShift=20,ChunkSize=std::size_t(1)<<ChunkShift;
    T& operator[](std::size_t i){return m_chunks[i>>ChunkShift][i&(ChunkSize-1)];}
    const T& operator[](std::size_t i)const{return m_chunks[i>>ChunkShift][i&(ChunkSize-1)];}
    void push_back(const T& value){
        if(!(m_size&(ChunkSize-1)))m_chunks.emplace_back(new T[ChunkSize]);
        (*this)[m_size]=value;++m_size;}
    std::size_t size()const noexcept{return m_size;}
    // 仅在对应块的内容已全部消费后调用（裂纹最终输出逐块释放）。
    void Release(std::size_t chunk)noexcept{m_chunks[chunk].reset();}
private:
    std::vector<std::unique_ptr<T[]>> m_chunks;std::size_t m_size=0;
};
// 单轴下包络：data[i*stride] 为输入平方距离（已截断到 cap），
// 写回 min_q(data[q*stride]+(i−q)^2)，同样截断到 cap。
void TransformDistanceLine(std::uint16_t* data,std::size_t count,std::size_t stride,
    std::int64_t* positions,std::int64_t* starts,std::uint16_t* output,std::uint32_t cap){
    const std::int64_t infinite=std::numeric_limits<std::int64_t>::max()/4;
    std::size_t k=0;positions[0]=0;starts[0]=-infinite;starts[1]=infinite;
    for(std::size_t q=1;q<count;++q){
        const std::int64_t value=std::int64_t(data[q*stride])+std::int64_t(q)*std::int64_t(q);
        std::int64_t start;
        for(;;){
            const std::int64_t previous=std::int64_t(data[std::size_t(positions[k])*stride])+positions[k]*positions[k];
            start=CeilDivide(value-previous,2*(std::int64_t(q)-positions[k]));
            if(start>starts[k])break;
            --k;
        }
        ++k;positions[k]=std::int64_t(q);starts[k]=start;starts[k+1]=infinite;
    }
    std::size_t segment=0;
    for(std::size_t i=0;i<count;++i){
        while(starts[segment+1]<=std::int64_t(i))++segment;
        const std::int64_t delta=std::int64_t(i)-positions[segment];
        const std::int64_t value=std::int64_t(data[std::size_t(positions[segment])*stride])+delta*delta;
        output[i]=static_cast<std::uint16_t>(value<std::int64_t(cap)?value:std::int64_t(cap));
    }
    for(std::size_t i=0;i<count;++i)data[i*stride]=output[i];
}
// 开/闭两次 EDT 共用的工作区：窗口缓冲与逐线程临时量可复用，避免重复分配/清零。
struct MorphEdtScratch final {
    // 裸数组：窗口内容总会先被 fillSlice 写满，不需要 vector 的零初始化。
    std::unique_ptr<std::uint16_t[]> xy;std::size_t xySize=0;
    std::vector<std::vector<std::int64_t>> positions,starts,firstScratch,lastScratch;
    std::vector<std::vector<std::uint16_t>> output,lineScratch;
    std::vector<std::vector<Cells>> workerSlices;
    std::size_t bufLo=0,bufHi=0;bool haveBuffer=false;
};
bool MorphEdt(const Cells& cells,const MorphEdtPlan& plan,bool dilate,bool clipDilate,const GridGeometry3D& grid,const RoiOperationRequest& request,Cells& result,MorphEdtScratch* scratch=nullptr){
    result=Cells{};if(cells.empty())return true;
    // low 以 (min,max) 成对保存 x/y/z。
    std::array<std::int64_t,6> low{INT64_MAX,INT64_MIN,INT64_MAX,INT64_MIN,INT64_MAX,INT64_MIN};
    for(const auto& row:cells.GetRows()){
        if(row.first[0]<low[2])low[2]=row.first[0];if(row.first[0]>low[3])low[3]=row.first[0];
        if(row.first[1]<low[4])low[4]=row.first[1];if(row.first[1]>low[5])low[5]=row.first[1];
        if(!row.second.empty()){
            if(row.second.front().first<low[0])low[0]=row.second.front().first;
            if(row.second.back().second>low[1])low[1]=row.second.back().second;
        }
    }
    if(low[0]==INT64_MAX)return true; // 只有空行：结果为空。
    std::array<std::int64_t,3> boxLow{},boxHigh{};std::size_t dimensions[3]{};std::size_t volume=1;
    for(int a=0;a<3;++a){
        // 最终膨胀随后会被裁到源域，只需域内结果；腐蚀与中间膨胀仍需域外 halo。
        const bool clipped=dilate && clipDilate;
        const std::int64_t margin=clipped?0:plan.halo[a];
        boxLow[a]=std::max(low[a*2]-plan.halo[a],std::int64_t(grid.extent[a*2])-margin);
        boxHigh[a]=std::min(low[a*2+1]+plan.halo[a],std::int64_t(grid.extent[a*2+1])+margin);
        if(boxHigh[a]<boxLow[a])return true;
        const auto span=std::uint64_t(boxHigh[a]-boxLow[a])+1;
        if(volume>std::numeric_limits<std::size_t>::max()/span)return false;
        dimensions[a]=std::size_t(span);volume*=dimensions[a];
    }
    // 盒体积兜底上限（进一步的资源保护，避免极端尺寸）；距离数组已改为按 z 条带
    // 的有界窗口，不再随盒体积整块分配。
    if(volume>2500000000ULL)return false;
    const std::size_t nx=dimensions[0],ny=dimensions[1],nz=dimensions[2];
    const std::uint16_t seed=dilate?std::uint16_t(0):std::uint16_t(plan.cap);
    const std::uint16_t other=dilate?std::uint16_t(plan.cap):std::uint16_t(0);
    const std::size_t sliceCells=nx*ny;
    const std::size_t workers=GetParallelWorkers(16);
    MorphEdtScratch localScratch;MorphEdtScratch& scratchState=scratch?*scratch:localScratch;
    auto& positions=scratchState.positions;auto& starts=scratchState.starts;auto& output=scratchState.output;
    if(positions.size()<workers){positions.resize(workers);starts.resize(workers);output.resize(workers);}
    const auto prepare=[&](std::size_t slot,std::size_t length){
        auto& p=positions[slot];auto& s=starts[slot];auto& o=output[slot];
        if(p.size()<length+2){p.resize(length+2);s.resize(length+2);o.resize(length);}
    };
    // 有界内存：按 z 条带处理，只在内存里保留“条带 + 两侧 z 外扩”的 X/Y 距离。
    // z 方向精确性只需 floor(sqrt(maximum)) 的外扩：更远源的平方距离 > maximum，
    // 截断到 cap=maximum+1 后与整卷结果相同。
    const std::size_t zMargin=std::size_t(std::floor(std::sqrt(double(plan.maximum))));
    constexpr std::size_t xyBudgetBytes=std::size_t(1)<<30;
    const std::size_t perSliceBytes=sliceCells*sizeof(std::uint16_t);
    const std::size_t budgetSlices=perSliceBytes?xyBudgetBytes/perSliceBytes:0;
    const std::size_t windowSlices=std::min<std::size_t>(nz,std::max<std::size_t>(2*zMargin+1,budgetSlices));
    // 窗口已覆盖整个盒子时一次处理（含 nz≤2*zMargin+1 的退化情形），避免条带高为 1
    // 时每条带都重做整窗 z 变换；结果与条带切分无关。
    const std::size_t stripHeight=windowSlices==nz?nz:(windowSlices>2*zMargin?windowSlices-2*zMargin:1);
    const std::size_t xyNeed=windowSlices*sliceCells;
    if(scratchState.xySize<xyNeed){scratchState.xy.reset(new std::uint16_t[xyNeed]);scratchState.xySize=xyNeed;}
    auto* const xyBase=scratchState.xy.get();scratchState.haveBuffer=false;
    // 源行按 z 分桶，条带只取窗口内的行（Cells 行键为 (y,z)，不能按 z 连续迭代）。
    struct SourceRow final {std::int64_t y;const Cells::Runs* runs;};
    std::vector<std::vector<SourceRow>> rowsByZ(nz);
    for(const auto& row:cells.GetRows()){
        const std::int64_t zi=row.first[1]-boxLow[2];
        if(zi<0 || zi>=std::int64_t(nz))continue;
        rowsByZ[std::size_t(zi)].push_back({row.first[0],&row.second});
    }
    const auto fillSlice=[&](std::size_t zIndex,std::uint16_t* dst){
        std::fill(dst,dst+sliceCells,other);
        for(const auto& source:rowsByZ[zIndex]){
            const std::int64_t y=source.y;
            if(y<boxLow[1] || y>boxHigh[1])continue;
            auto* line=dst+nx*std::size_t(y-boxLow[1]);
            for(const auto& run:*source.runs){
                const auto first=std::max<std::int64_t>(run.first,boxLow[0]),last=std::min<std::int64_t>(run.second,boxHigh[0]);
                if(first>last)continue;
                std::fill(line+std::size_t(first-boxLow[0]),line+std::size_t(last-boxLow[0])+1,seed);
            }
        }
    };
    std::size_t& bufLo=scratchState.bufLo;std::size_t& bufHi=scratchState.bufHi;bool& haveBuffer=scratchState.haveBuffer;
    const auto ensureWindow=[&](std::size_t lo,std::size_t hi){
        std::size_t firstZ=lo;
        if(haveBuffer && lo>=bufLo && lo<=bufHi && hi-lo+1<=windowSlices){
            const std::size_t shift=lo-bufLo;
            if(shift){
                const std::size_t count=bufHi-bufLo+1;
                std::memmove(xyBase,xyBase+shift*sliceCells,(count-shift)*sliceCells*sizeof(std::uint16_t));
                bufHi=lo+(count-shift)-1;bufLo=lo;
            }
            if(hi<=bufHi)return;
            firstZ=bufHi+1;
        }else{bufLo=lo;bufHi=lo;haveBuffer=false;}
        for(std::size_t z=firstZ;z<=hi;++z)fillSlice(z,xyBase+sliceCells*(z-bufLo));
        const std::size_t count=hi-firstZ+1;
        // X 轴只需两遍最近种子扫描（一维平方距离就是索引距离的平方）。
        RunParallelIndexed(request,count*ny,16,[&](std::size_t line,const RoiOperationRequest&,std::size_t){
            const std::size_t z=firstZ+line/ny,y=line%ny;auto* row=xyBase+sliceCells*(z-bufLo)+nx*y;
            std::uint32_t d=plan.cap;
            for(std::size_t x=0;x<nx;++x){if(row[x]==0)d=0;else d=std::min(d+1,plan.cap);row[x]=static_cast<std::uint16_t>(d);}
            d=plan.cap;
            for(std::size_t i=nx;i-->0;){const std::uint32_t forward=row[i];d=(forward==0)?0:std::min(d+1,plan.cap);
                const std::uint32_t value=std::min(forward,d);const std::uint64_t squared=std::uint64_t(value)*value;
                row[i]=static_cast<std::uint16_t>(squared<plan.cap?squared:plan.cap);}
        });
        if(ny>1)RunParallelIndexed(request,count*nx,16,[&](std::size_t line,const RoiOperationRequest&,std::size_t slot){
            const std::size_t z=firstZ+line/nx,x=line%nx;prepare(slot,ny);
            TransformDistanceLine(xyBase+sliceCells*(z-bufLo)+x,ny,nx,positions[slot].data(),starts[slot].data(),output[slot].data(),plan.cap);
        });
        bufHi=hi;haveBuffer=true;
    };
    const std::int64_t maximum=std::int64_t(plan.maximum);
    auto& lineScratch=scratchState.lineScratch;auto& firstScratch=scratchState.firstScratch;auto& lastScratch=scratchState.lastScratch;auto& workerSlices=scratchState.workerSlices;
    if(lineScratch.size()<workers){lineScratch.resize(workers);firstScratch.resize(workers);lastScratch.resize(workers);workerSlices.resize(workers);}
    for(std::size_t s0=0;s0<nz;s0+=stripHeight){
        const std::size_t s1=std::min(nz,s0+stripHeight)-1;
        const std::size_t lo=s0>zMargin?s0-zMargin:0;
        const std::size_t hi=std::min(nz-1,s1+zMargin);
        ensureWindow(lo,hi);
        const std::size_t outCount=s1-s0+1,window=hi-lo+1,firstOut=s0-lo;
        std::vector<char> sliceActive(outCount,1);
        if(!dilate)for(std::size_t i=0;i<outCount;++i){const std::int64_t worldZ=boxLow[2]+std::int64_t(s0+i);
            sliceActive[i]=(worldZ>=grid.extent[4] && worldZ<=grid.extent[5])?1:0;}
        for(auto& slices:workerSlices)slices.resize(outCount);
        RunParallelIndexed(request,ny,16,[&](std::size_t yIndex,const RoiOperationRequest&,std::size_t slot){
            const std::int64_t worldY=boxLow[1]+std::int64_t(yIndex);
            if(!dilate && (worldY<grid.extent[2] || worldY>grid.extent[3]))return;
            std::size_t x0=0,x1=nx;
            if(!dilate){
                if(boxHigh[0]<grid.extent[0] || boxLow[0]>grid.extent[1])return;
                x0=std::size_t(std::max<std::int64_t>(boxLow[0],grid.extent[0])-boxLow[0]);
                x1=std::size_t(std::min<std::int64_t>(boxHigh[0],grid.extent[1])-boxLow[0])+1;
            }
            auto& line=lineScratch[slot];line.resize(window);
            auto& first=firstScratch[slot];auto& last=lastScratch[slot];
            first.assign(outCount,1);last.assign(outCount,0);
            auto& slices=workerSlices[slot];prepare(slot,window);
            const auto flush=[&](std::size_t i){
                if(last[i]>=first[i]){slices[i].InsertRun({first[i],worldY,boxLow[2]+std::int64_t(s0+i)},last[i]);first[i]=1;last[i]=0;}};
            for(std::size_t x=x0;x<x1;++x){
                const auto* src=xyBase+sliceCells*(lo-bufLo)+nx*yIndex+x;
                for(std::size_t k=0;k<window;++k)line[k]=src[k*sliceCells];
                TransformDistanceLine(line.data(),window,1,positions[slot].data(),starts[slot].data(),output[slot].data(),plan.cap);
                const std::int64_t worldX=boxLow[0]+std::int64_t(x);
                for(std::size_t i=0;i<outCount;++i){
                    if(!sliceActive[i])continue;
                    const std::int64_t value=std::int64_t(line[firstOut+i]);
                    const bool keep=dilate?value<=maximum:value>maximum;
                    if(!keep){flush(i);continue;}
                    if(last[i]+1==worldX)last[i]=worldX;else{flush(i);first[i]=worldX;last[i]=worldX;}
                }
            }
            for(std::size_t i=0;i<outCount;++i)flush(i);
        });
        for(auto& perWorker:workerSlices)for(std::size_t i=0;i<outCount;++i)
            for(auto& row:std::move(perWorker[i]).ReleaseRows())result.AdoptRow(row.first,std::move(row.second));
    }
    return true;
}
Cells ApplyMorph(const Cells& cells,const std::vector<Cells::Span>& kernel,const MorphEdtPlan& plan,bool dilate,bool clipDilate,
    const GridGeometry3D& grid,const RoiOperationRequest& request,MorphEdtScratch* scratch=nullptr){
    if(plan.valid){Cells output;if(MorphEdt(cells,plan,dilate,clipDilate,grid,request,output,scratch))return output;}
    return Morph(cells,kernel,dilate,request);
}
Cells ClipSourceDomain(const Cells& cells,const ImageGrid3DPayload& image,const RoiOperationRequest& request) {
    Cells result;const auto& grid=image.GetGeometry();const auto mask=image.GetValidityMask();
    const auto check=[&]{MVVCVTK_ROI_COUNT(clipCheckpoints,1);CheckCancel(request);};
    check();std::array<std::uint8_t,64*1024> buffer{};
    for(const auto& row:cells.GetRows()) {
        check();MVVCVTK_ROI_COUNT(clipRows,1);
        if(row.first[0]<grid.extent[2] || row.first[0]>grid.extent[3] || row.first[1]<grid.extent[4] || row.first[1]>grid.extent[5])continue;
        for(const auto& run:row.second) {
            check();MVVCVTK_ROI_COUNT(clipRuns,1);
            const auto first=std::max<std::int64_t>(run.first,grid.extent[0]),last=std::min<std::int64_t>(run.second,grid.extent[1]);
            if(first>last)continue;
            if(!mask){result.InsertRun({first,row.first[0],row.first[1]},last);continue;}
            std::optional<std::int64_t> start;
            for(auto x=first;x<=last;) {
                check();const auto count=static_cast<std::size_t>(std::min<std::int64_t>(buffer.size(),last-x+1));
                const auto offset=GetOffset(grid,{x,row.first[0],row.first[1]});
                std::copy_n(mask->data()+offset,count,buffer.data());MVVCVTK_ROI_COUNT(clipMaskValues,count);
                for(std::size_t i=0;i<count;++i){const auto at=x+static_cast<std::int64_t>(i);
                    if(buffer[i]){if(!start)start=at;}
                    else if(start){result.InsertRun({*start,row.first[0],row.first[1]},at-1);start.reset();}}
                x+=static_cast<std::int64_t>(count);
            }
            if(start)result.InsertRun({*start,row.first[0],row.first[1]},last);
        }
    }
    check();return result;
}
struct Component final {Index first;Cells cells;};
std::vector<Component> GetComponents(Cells cells,RoiConnectivity connectivity,const RoiOperationRequest& request) {
    Require(connectivity==RoiConnectivity::Faces || connectivity==RoiConnectivity::Full,RoiError::InvalidRequest,"Invalid ROI connectivity.");
    struct ComponentRow final {std::int64_t y=0,z=0;std::uint32_t runBase=0;Cells::Runs runs;};
    auto input=std::move(cells).ReleaseRows();
    std::vector<ComponentRow> rows;rows.reserve(input.size());
    for(auto& entry:input)rows.push_back({entry.first[0],entry.first[1],0,std::move(entry.second)});
    std::map<std::array<std::int64_t,2>,std::uint32_t> rowIndex;
    std::size_t runCount=0;
    for(std::uint32_t i=0;i<rows.size();++i){
        rows[i].runBase=static_cast<std::uint32_t>(runCount);runCount+=rows[i].runs.size();
        rowIndex[{rows[i].y,rows[i].z}]=i;}
    Require(runCount<=std::size_t(std::numeric_limits<std::uint32_t>::max()),RoiError::TooLarge,"ROI component run count exceeds parallel index range.");
    const auto totalRuns=static_cast<std::uint32_t>(runCount);
    if(totalRuns){
        std::vector<std::atomic<std::uint32_t>> parent(totalRuns),rank(totalRuns);
        for(std::uint32_t i=0;i<totalRuns;++i){parent[i].store(i,std::memory_order_relaxed);rank[i].store(1,std::memory_order_relaxed);}
        const auto findRoot=[&](std::uint32_t i){
            for(;;){
                std::uint32_t p=parent[i].load(std::memory_order_relaxed);
                if(p==i)return i;
                const std::uint32_t gp=parent[p].load(std::memory_order_relaxed);
                if(gp==p)return p;
                parent[i].compare_exchange_weak(p,gp,std::memory_order_relaxed);}};
        const auto unite=[&](std::uint32_t a,std::uint32_t b){
            for(;;){
                a=findRoot(a);b=findRoot(b);if(a==b)return;
                std::uint32_t ra=rank[a].load(std::memory_order_relaxed),rb=rank[b].load(std::memory_order_relaxed);
                if(ra<rb || (ra==rb && a>b)){std::swap(a,b);std::swap(ra,rb);}
                std::uint32_t expected=b;
                if(parent[b].compare_exchange_weak(expected,a,std::memory_order_relaxed)){
                    rank[a].fetch_add(rb,std::memory_order_relaxed);return;}}};
        const auto margin=connectivity==RoiConnectivity::Full?std::int64_t(1):std::int64_t(0);
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
        std::atomic<std::size_t> comparisons{0};
#endif
        const auto uniteRows=[&](const ComponentRow& a,const ComponentRow& b){
            std::size_t i=0,j=0;
            while(i<a.runs.size() && j<b.runs.size()){
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                comparisons.fetch_add(1,std::memory_order_relaxed);
#endif
                const auto& ra=a.runs[i];const auto& rb=b.runs[j];
                if(ra.second+margin<rb.first){++i;continue;}
                if(rb.second+margin<ra.first){++j;continue;}
                unite(a.runBase+std::uint32_t(i),b.runBase+std::uint32_t(j));
                if(ra.second<rb.second)++i;else if(rb.second<ra.second)++j;else{++i;++j;}}};
        RunParallelIndexed(request,rows.size(),16,[&](std::size_t index,const RoiOperationRequest& check,std::size_t){
            const auto& row=rows[index];CheckCancelThrottled(check);
            const auto sameZ=rowIndex.find({row.y+1,row.z});
            if(sameZ!=rowIndex.end())uniteRows(row,rows[sameZ->second]);
            for(int dy=-1;dy<=1;++dy){
                if(connectivity==RoiConnectivity::Faces && dy!=0)continue;
                const auto next=rowIndex.find({row.y+dy,row.z+1});
                if(next!=rowIndex.end())uniteRows(row,rows[next->second]);}});
        std::unordered_map<std::uint32_t,Component> groups;
        for(const auto& row:rows)for(std::uint32_t j=0;j<row.runs.size();++j){
            const auto root=findRoot(row.runBase+j);
            auto [entry,inserted]=groups.try_emplace(root);
            if(inserted)entry->second.first={INT64_MAX,INT64_MAX,INT64_MAX};
            const auto& run=row.runs[j];const Index first{run.first,row.y,row.z};
            entry->second.first=std::min(entry->second.first,first);
            entry->second.cells.InsertRun(first,run.second);}
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
        MVVCVTK_ROI_COUNT(componentComparisons,comparisons.load(std::memory_order_relaxed));
        MVVCVTK_ROI_COUNT(componentConsumedRuns,totalRuns);
#endif
        std::vector<Component> components;components.reserve(groups.size());
        for(auto& entry:groups)components.push_back(std::move(entry.second));
        std::sort(components.begin(),components.end(),[](const auto& a,const auto& b){return a.first<b.first;});
        CheckCancel(request);return components;
    }
    return {};
}
template<class T> T ReadInteger(const std::uint8_t* bytes) {T value;std::memcpy(&value,bytes,sizeof(T));return value;}
template<class T> double ReadValue(const std::uint8_t* bytes) {return static_cast<double>(ReadInteger<T>(bytes));}
double GetGray(const ImageGrid3DPayload& image,const Index& i) {
    const auto* bytes=image.GetValues()->data()+GetOffset(image.GetGeometry(),i)*GetImageValueBytes(image.GetValueType());
    switch (image.GetValueType()) {
    case ImageValueType::Int8:return ReadValue<std::int8_t>(bytes);case ImageValueType::UInt8:return ReadValue<std::uint8_t>(bytes);
    case ImageValueType::Int16:return ReadValue<std::int16_t>(bytes);case ImageValueType::UInt16:return ReadValue<std::uint16_t>(bytes);
    case ImageValueType::Int32:return ReadValue<std::int32_t>(bytes);case ImageValueType::UInt32:return ReadValue<std::uint32_t>(bytes);
    case ImageValueType::Int64:return ReadValue<std::int64_t>(bytes);case ImageValueType::UInt64:return ReadValue<std::uint64_t>(bytes);
    case ImageValueType::Float32:return ReadValue<float>(bytes);case ImageValueType::Float64:return ReadValue<double>(bytes);
    default:throw Failure{RoiError::UnsupportedRoi,"Unsupported ROI gray scalar type."};
    }
}
template<class T> std::function<bool(const Index&)> IntegerGrayRange(const ImageGrid3DPayload& image,const std::array<double,2>& range) {
    const auto low=std::ceil(range[0]),high=std::floor(range[1]);
    // 2^digits 是精确可表示的排他上界；不把 int64/uint64 最大值先舍入成 double。
    const auto upperExclusive=std::ldexp(1.,std::numeric_limits<T>::digits);
    const auto minimum=std::is_signed_v<T> ? -upperExclusive:0.;
    if(low>high || high<minimum || low>=upperExclusive)return [](const Index&){return false;};
    const T first=low<=minimum?std::numeric_limits<T>::lowest():static_cast<T>(low);
    const T last=high>=upperExclusive?std::numeric_limits<T>::max():static_cast<T>(high);
    return [&image,first,last](const Index& index){const auto value=ReadInteger<T>(image.GetValues()->data()+GetOffset(image.GetGeometry(),index)*sizeof(T));return value>=first && value<=last;};
}
std::function<bool(const Index&)> GrayRange(const ImageGrid3DPayload& image,const std::array<double,2>& range) {
    switch(image.GetValueType()) {
    case ImageValueType::Int8:return IntegerGrayRange<std::int8_t>(image,range);case ImageValueType::UInt8:return IntegerGrayRange<std::uint8_t>(image,range);
    case ImageValueType::Int16:return IntegerGrayRange<std::int16_t>(image,range);case ImageValueType::UInt16:return IntegerGrayRange<std::uint16_t>(image,range);
    case ImageValueType::Int32:return IntegerGrayRange<std::int32_t>(image,range);case ImageValueType::UInt32:return IntegerGrayRange<std::uint32_t>(image,range);
    case ImageValueType::Int64:return IntegerGrayRange<std::int64_t>(image,range);case ImageValueType::UInt64:return IntegerGrayRange<std::uint64_t>(image,range);
    default:return [&image,range](const Index& index){const auto value=GetGray(image,index);return value>=range[0] && value<=range[1];};
    }
}
struct ThresholdBlock final {double minimum=INFINITY,maximum=-INFINITY;std::uint32_t count=0,flags=0;};
struct ThresholdBlockSummary final {
    GridGeometry3D geometry;DataRevisionRef source;std::weak_ptr<const ImageScalarStorage> values;
    std::array<std::size_t,3> dimensions{};std::vector<ThresholdBlock> blocks;
};
bool SameThresholdGeometry(const GridGeometry3D& a,const GridGeometry3D& b){return a.extent==b.extent && a.dimensions==b.dimensions
    && a.spacing==b.spacing && a.origin==b.origin && a.direction==b.direction && a.coordinateFrame==b.coordinateFrame;}
std::shared_ptr<const ThresholdBlockSummary> GetThresholdBlockSummary(const ImageGrid3DPayload& image,
    DataRevisionRef source,const RoiOperationRequest& request){
    // Derived from one frozen storage/revision/layout. Never reuse across revisions.
    // Each caller thread retains at most its current binding, with no source owner pin.
    static thread_local std::shared_ptr<const ThresholdBlockSummary> bound;
    const auto& grid=image.GetGeometry();
    if(bound && bound->source==source && bound->values.lock()==image.GetValues() && SameThresholdGeometry(bound->geometry,grid)){
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
        ++thresholdBlockReuses;
#endif
        return bound;
    }
    const auto start=std::chrono::steady_clock::now();auto summary=std::make_shared<ThresholdBlockSummary>();summary->geometry=grid;summary->source=source;summary->values=image.GetValues();
    std::size_t count=1;for(int a=0;a<3;++a){summary->dimensions[a]=(std::size_t(grid.dimensions[a])+15)/16;
        Require(summary->dimensions[a]<=std::numeric_limits<std::size_t>::max()/count,RoiError::TooLarge,"Threshold block index cannot be represented.");count*=summary->dimensions[a];}
    summary->blocks.resize(count);const auto nx=std::size_t(grid.dimensions[0]),ny=std::size_t(grid.dimensions[1]);const auto* bytes=image.GetValues()->data();
    // 16 层 z 条块彼此独立，每个块只写自己的 ThresholdBlock；按条块并行扫描，min/max/count/flags 与串行逐位相同。
    const std::size_t zLayers=std::size_t(grid.dimensions[2]),zBlocks=(zLayers+15)/16;
    RunParallelSlices(request,0,std::int64_t(zBlocks)-1,16,[&](std::int64_t zb,const RoiOperationRequest& check,std::size_t){
        const std::size_t z0=std::size_t(zb)*16,z1=std::min(zLayers,z0+16);
        for(std::size_t z=z0;z<z1;++z)for(std::size_t y=0;y<ny;++y){CheckCancelThrottled(check);
            for(std::size_t bx=0;bx<summary->dimensions[0];++bx){const auto first=bx*16,last=std::min(nx,first+16);
                auto& block=summary->blocks[bx+summary->dimensions[0]*(y/16+summary->dimensions[1]*(z/16))];auto low=block.minimum,high=block.maximum;
                for(auto x=first;x<last;++x){const double value=ReadInteger<float>(bytes+(x+nx*(y+ny*z))*sizeof(float));
                    if(!std::isfinite(value)){block.flags|=1;continue;}low=std::min(low,value);high=std::max(high,value);}
                block.minimum=low;block.maximum=high;block.count+=static_cast<std::uint32_t>(last-first);
            }
        }
    });
    // Publish only a complete derived structure. Cancel/allocation failure leaves
    // the former binding intact; the operation reports its error, never a fallback.
    CheckCancel(request);bound=summary;
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
    ++thresholdBlockBuilds;thresholdBlockBuildNs+=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-start).count();
    thresholdBlockBytes=summary->blocks.size()*sizeof(ThresholdBlock);
#else
    (void)start;
#endif
    return summary;
}
Cells GetThresholdBlockCells(const ImageGrid3DPayload& image,DataRevisionRef source,const std::array<double,2>& range,const RoiOperationRequest& request){
    const auto summary=GetThresholdBlockSummary(image,source,request);std::vector<std::uint8_t> states;states.reserve(summary->blocks.size());
    for(const auto& block:summary->blocks){if(!(states.size()%1024))CheckCancel(request);std::uint8_t state=0;
        if(!block.flags && block.count){if(block.maximum<range[0] || block.minimum>range[1])state=1;
            else if(block.minimum>=range[0] && block.maximum<=range[1])state=2;}
        states.push_back(state);
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
        if(state==1)++thresholdBlockRejects;else if(state==2)++thresholdBlockAccepts;else ++thresholdBlockMixed;
#endif
    }
    const auto& g=image.GetGeometry();const auto nx=std::size_t(g.dimensions[0]),ny=std::size_t(g.dimensions[1]);const auto* bytes=image.GetValues()->data();
    // 每个 z 切片独立成行；按切片并行填充每线程局部 Cells，再按行合并，集合内容与串行扫描一致。
    const std::size_t workers=GetParallelWorkers(16);
    std::vector<Cells> locals(workers);
    RunParallelSlices(request,0,std::int64_t(g.dimensions[2])-1,16,[&](std::int64_t zIndex,const RoiOperationRequest& check,std::size_t slot){
        auto& local=locals[slot];const auto z=std::size_t(zIndex);
        for(std::size_t y=0;y<ny;++y){CheckCancelThrottled(check);auto first=std::int64_t(g.extent[1])+1;
            const auto close=[&](std::int64_t last){if(first<=last)local.InsertRun({first,std::int64_t(y)+g.extent[2],std::int64_t(z)+g.extent[4]},last);first=std::int64_t(g.extent[1])+1;};
            for(std::size_t bx=0;bx<summary->dimensions[0];++bx){const auto low=bx*16,high=std::min(nx,low+16);
                const auto state=states[bx+summary->dimensions[0]*(y/16+summary->dimensions[1]*(z/16))];const auto index=std::int64_t(low)+g.extent[0];
                if(state==1){close(index-1);continue;}if(state==2){if(first>g.extent[1])first=index;continue;}
                for(auto x=low;x<high;++x){const double value=ReadInteger<float>(bytes+(x+nx*(y+ny*z))*sizeof(float));
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                    ++thresholdBlockReadValues;
#endif
                    Require(std::isfinite(value),RoiError::InvalidGeometry,"ROI gray domain contains undefined scalar values.");
                    const auto i=std::int64_t(x)+g.extent[0];if(value>=range[0] && value<=range[1]){if(first>g.extent[1])first=i;}else close(i-1);
                }
            }
            close(g.extent[1]);
        }
    });
    Cells result;
    for(auto& local:locals)for(auto& entry:std::move(local).ReleaseRows())result.AdoptRow(entry.first,std::move(entry.second));
    return result;
}

template<class T> std::function<long double(const Index&)> GetIntegerOffsets(const ImageGrid3DPayload& image,const Index& origin) {
    using U=std::make_unsigned_t<T>;
    const auto rank=[](T value){U result=static_cast<U>(value);if constexpr(std::is_signed_v<T>)result^=U(1)<<(std::numeric_limits<U>::digits-1);return result;};
    const auto first=rank(ReadInteger<T>(image.GetValues()->data()+GetOffset(image.GetGeometry(),origin)*sizeof(T)));
    return [&image,rank,first](const Index& i){const auto value=rank(ReadInteger<T>(image.GetValues()->data()+GetOffset(image.GetGeometry(),i)*sizeof(T)));
        return value>=first?static_cast<long double>(value-first):-static_cast<long double>(first-value);};
}
std::function<long double(const Index&)> GetGrayOffsets(const ImageGrid3DPayload& image,const Index& origin) {
    // 先在整数域作差，再转浮点；MSVC的long double也是64位，不能先舍入uint64灰度。
    switch(image.GetValueType()){
    case ImageValueType::Int8:return GetIntegerOffsets<std::int8_t>(image,origin);case ImageValueType::UInt8:return GetIntegerOffsets<std::uint8_t>(image,origin);
    case ImageValueType::Int16:return GetIntegerOffsets<std::int16_t>(image,origin);case ImageValueType::UInt16:return GetIntegerOffsets<std::uint16_t>(image,origin);
    case ImageValueType::Int32:return GetIntegerOffsets<std::int32_t>(image,origin);case ImageValueType::UInt32:return GetIntegerOffsets<std::uint32_t>(image,origin);
    case ImageValueType::Int64:return GetIntegerOffsets<std::int64_t>(image,origin);case ImageValueType::UInt64:return GetIntegerOffsets<std::uint64_t>(image,origin);
    default:{const auto first=GetGray(image,origin);return [&image,first](const Index& i){return static_cast<long double>(GetGray(image,i))-first;};}
    }
}
// 整卷灰度摘要按源修订/存储/几何缓存：同一来源的 Grow/Crack 只扫描一次。
// 只缓存成功结果；源或修订变化（或存储已释放）时自动失效并重算。
struct GrayRangeSummary final {
    DataRevisionRef source;GridGeometry3D geometry;
    std::weak_ptr<const ImageScalarStorage> values;DataBytes validity;
    Index first{};long double minimum=INFINITY,maximum=-INFINITY;
};
// 有效数据集的灰度 min/max：与 ForCells 逐格扫描相同的集合（min/max 与顺序无关）。
// 浮点类型的偏移访问器以 x→y→z 第一个有效格为零点，与串行实现一致；非有限值同样报错。
void GetGrayRange(const ImageGrid3DPayload& image,const RoiOperationRequest& request,
    std::function<long double(const Index&)>& gray,long double& minimum,long double& maximum,const char* message){
    static thread_local std::shared_ptr<const GrayRangeSummary> bound;
    const auto& grid=image.GetGeometry();
    if(bound && bound->source==request.source && bound->values.lock()==image.GetValues()
        && bound->validity==image.GetValidityMask() && SameThresholdGeometry(bound->geometry,grid)){
        gray=GetGrayOffsets(image,bound->first);minimum=bound->minimum;maximum=bound->maximum;return;
    }
    minimum=INFINITY;maximum=-INFINITY;
    Index first{};bool found=false;
    for(std::int64_t z=image.GetGeometry().extent[4];z<=image.GetGeometry().extent[5] && !found;++z)
    for(std::int64_t y=image.GetGeometry().extent[2];y<=image.GetGeometry().extent[3] && !found;++y)
    for(std::int64_t x=image.GetGeometry().extent[0];x<=image.GetGeometry().extent[1];++x){
        const Index i{static_cast<int>(x),static_cast<int>(y),static_cast<int>(z)};
        if(GetValidCell(image,i)){first=i;found=true;break;}}
    if(!found)return;
    gray=GetGrayOffsets(image,first);
    const auto& extent=image.GetGeometry().extent;
    const std::size_t zCount=std::size_t(extent[5]-extent[4]+1);
    std::vector<long double> minima(zCount,INFINITY),maxima(zCount,-INFINITY);
    RunParallelIndexed(request,zCount,16,[&](std::size_t k,const RoiOperationRequest&,std::size_t){
        const auto z=std::int64_t(extent[4])+std::int64_t(k);long double lo=INFINITY,hi=-INFINITY;
        for(std::int64_t y=extent[2];y<=extent[3];++y)for(std::int64_t x=extent[0];x<=extent[1];++x){
            const Index i{static_cast<int>(x),static_cast<int>(y),static_cast<int>(z)};if(!GetValidCell(image,i))continue;
            const auto value=gray(i);Require(std::isfinite(value),RoiError::InvalidGeometry,message);
            lo=std::min(lo,value);hi=std::max(hi,value);}
        minima[k]=lo;maxima[k]=hi;});
    for(std::size_t k=0;k<zCount;++k){minimum=std::min(minimum,minima[k]);maximum=std::max(maximum,maxima[k]);}
    auto summary=std::make_shared<GrayRangeSummary>();summary->source=request.source;summary->geometry=grid;
    summary->values=image.GetValues();summary->validity=image.GetValidityMask();
    summary->first=first;summary->minimum=minimum;summary->maximum=maximum;bound=summary;
}
std::vector<DataRevisionRef> GetThresholdInputs(const RoiThresholdParams& params) {    std::vector<DataRevisionRef> refs;
    if(params.grow){if(params.grow->domain)refs.push_back(*params.grow->domain);
        refs.insert(refs.end(),params.grow->excludedRois.begin(),params.grow->excludedRois.end());}
    if(params.crack && params.crack->seedRoi)refs.push_back(*params.crack->seedRoi);
    return refs;
}
// ---- Static grow: row/run path ------------------------------------------------
// Only inputs that can be reproduced exactly as index-space row runs take this
// path. Anything else (composites, other primitives, rotated boxes, domain
// constraints, non-identity grids) keeps the original per-voxel BFS unchanged.
using GrowRuns=std::vector<std::pair<std::int64_t,std::int64_t>>;
struct GrowRowSource final {
    enum class Kind : std::uint8_t { Whole, Voxel, Box } kind=Kind::Whole;
    std::shared_ptr<const RoiVoxelSet> voxels;
    std::vector<std::uint64_t> labels;
    std::array<std::int64_t,6> range{};
};
struct GrowSpanSources final {
    GrowRowSource target,domain;
    std::vector<GrowRowSource> excluded;
};
void SetWholeRange(GrowRowSource& source,const GridGeometry3D& grid){
    source.kind=GrowRowSource::Kind::Whole;
    for(int a=0;a<3;++a){source.range[a*2]=grid.extent[a*2];source.range[a*2+1]=grid.extent[a*2+1];}
}
bool GetGrowBoxRange(const GridGeometry3D& grid,const RoiPrimitive& primitive,std::array<std::int64_t,6>& range){
    if(primitive.shape!=RoiShape::Box || primitive.boundaryPolicy!=RoiBoundaryPolicy::Closed || primitive.mask || primitive.voxels || !primitive.labels.empty())return false;
    const auto& m=primitive.localToSource;
    if(m[12]!=0 || m[13]!=0 || m[14]!=0 || m[15]!=1)return false;
    for(int a=0;a<3;++a){
        if(!(m[a*4+a]>0) || !std::isnormal(m[a*4+a]) || !std::isnormal(1./m[a*4+a]))return false;
        if(!(grid.spacing[a]>0) || !std::isnormal(grid.spacing[a]) || !std::isnormal(1./grid.spacing[a]))return false;
        for(int b=0;b<3;++b)if(a!=b && m[a*4+b]!=0)return false;
    }
    Matrix inverse;if(!std::all_of(m.begin(),m.end(),[](double value){return std::isfinite(value);}))return false;
    inverse=Invert(m);
    for(auto value:inverse)if(!std::isfinite(value))return false;
    const double edge=1+1e-12;
    for(int a=0;a<3;++a){
        const auto lo=std::int64_t(grid.extent[a*2]),hi=std::int64_t(grid.extent[a*2+1]);
        const auto local=[&](std::int64_t x){Index i{};i[a]=x;for(int b=0;b<3;++b)if(b!=a)i[b]=grid.extent[b*2];
            return Transform(inverse,GetPoint(grid,i))[a];};
        const auto l0=local(lo),l1=local(hi);
        if(!std::isfinite(l0) || !std::isfinite(l1) || l1<l0)return false;
        // local() is the same expression the evaluator uses (diagonal matrix):
        // monotone in the index, so the accepted band is one exact interval.
        if(l1<-edge || l0>edge){range[a*2]=1;range[a*2+1]=0;continue;}
        std::int64_t first=lo,last=hi,left=lo,right=hi;
        while(left<right){const auto mid=left+(right-left)/2;if(local(mid)>=-edge)right=mid;else left=mid+1;}
        first=left;left=first;right=hi;
        while(left<right){const auto mid=left+(right-left+1)/2;if(local(mid)<=edge)left=mid;else right=mid-1;}
        last=left;range[a*2]=first;range[a*2+1]=last;
    }
    return true;
}
bool GetGrowRowSource(const ImageGrid3DPayload& image,const DataRevisionRef& source,const RoiReadSnapshot& read,GrowRowSource& out){
    const auto& grid=image.GetGeometry();
    if(!read){SetWholeRange(out,grid);return true;}
    if(read->GetSource()!=source)return false;
    const auto& definition=read->GetDefinition();
    if(definition.source!=source || definition.nodes.size()!=1)return false;
    if(std::any_of(definition.nodes.begin(),definition.nodes.end(),[](const auto& node){return !node.domainConstraints.empty();}))return false;
    const auto& node=definition.nodes.front();
    if(node.kind==RoiNodeKind::SourceDomain){SetWholeRange(out,grid);return true;}
    if(node.kind!=RoiNodeKind::Primitive)return false;
    const auto& primitive=node.primitive;
    if(primitive.shape==RoiShape::VoxelSet && primitive.voxels && !primitive.mask){out.kind=GrowRowSource::Kind::Voxel;out.voxels=primitive.voxels;out.labels=primitive.labels;return true;}
    if(primitive.shape==RoiShape::Box && GetGrowBoxRange(grid,primitive,out.range)){out.kind=GrowRowSource::Kind::Box;return true;}
    return false;
}
bool CanGrowByRows(const ImageGrid3DPayload& image){
    const auto& grid=image.GetGeometry();
    if(grid.direction!=std::array<double,9>{1,0,0,0,1,0,0,0,1})return false;
    for(int a=0;a<3;++a)if(!(grid.spacing[a]>0) || !std::isnormal(grid.spacing[a]) || !std::isnormal(1./grid.spacing[a]))return false;
    return GetVoxelIndexRoundTrip(grid);
}
bool GetGrowSpanSources(const DataGraphSnapshot& graph,const ImageGrid3DPayload& image,const DataRevisionRef& source,
    const RoiReadSnapshot& target,const RoiGrowParams& p,GrowSpanSources& out){
    if(!CanGrowByRows(image))return false;
    if(!GetGrowRowSource(image,source,target,out.target))return false;
    if(p.domain){const auto read=GetRead(graph,*p.domain,source);if(!read || !GetGrowRowSource(image,source,read,out.domain))return false;}
    else SetWholeRange(out.domain,image.GetGeometry());
    out.excluded.clear();
    for(const auto& ref:p.excludedRois){
        const auto read=GetRead(graph,ref,source);
        GrowRowSource row;if(!read || !GetGrowRowSource(image,source,read,row))return false;
        out.excluded.push_back(std::move(row));
    }
    return true;
}
GrowRuns IntersectRuns(const GrowRuns& a,const GrowRuns& b){
    GrowRuns result;std::size_t i=0,j=0;
    while(i<a.size()&&j<b.size()){
        const auto lo=std::max(a[i].first,b[j].first),hi=std::min(a[i].second,b[j].second);
        if(lo<=hi){if(!result.empty()&&lo<=result.back().second+1)result.back().second=std::max(result.back().second,hi);else result.push_back({lo,hi});}
        if(a[i].second<b[j].second)++i;else ++j;}
    return result;
}
GrowRuns SubtractRuns(const GrowRuns& a,const GrowRuns& b){
    GrowRuns result;std::size_t j=0;
    for(const auto& span:a){
        std::int64_t current=span.first;
        while(j<b.size()&&b[j].second<current)++j;
        for(std::size_t k=j;k<b.size()&&b[k].first<=span.second;++k){
            if(b[k].first>current)result.push_back({current,b[k].first-1});
            current=std::max(current,b[k].second+1);
            if(current>span.second)break;}
        if(current<=span.second)result.push_back({current,span.second});}
    return result;
}
GrowRuns GetVoxelRowRuns(const GrowRowSource& source,std::int64_t y,std::int64_t z,std::int64_t low,std::int64_t high){
    GrowRuns result;const auto& runs=source.voxels->GetRuns();
    auto next=std::lower_bound(runs.begin(),runs.end(),std::array<std::int64_t,2>{y,z},
        [](const RoiVoxelRun& run,const std::array<std::int64_t,2>& row){return std::array<std::int64_t,2>{run.first[1],run.first[2]}<row;});
    for(;next!=runs.end() && next->first[1]==y && next->first[2]==z;++next){
        if(!source.labels.empty() && std::find(source.labels.begin(),source.labels.end(),std::uint64_t(next->label))==source.labels.end())continue;
        const auto first=std::max<std::int64_t>(std::int64_t(next->first[0]),low);
        const auto last=std::min<std::int64_t>(std::int64_t(next->last),high);
        if(first>last)continue;
        if(!result.empty() && first<=result.back().second+1)result.back().second=std::max(result.back().second,last);
        else result.push_back({first,last});}
    return result;
}
GrowRuns GetSourceRowRuns(const GrowRowSource& source,std::int64_t y,std::int64_t z,std::int64_t low,std::int64_t high){
    if(source.kind==GrowRowSource::Kind::Whole)return low<=high?GrowRuns{{low,high}}:GrowRuns{};
    if(source.kind==GrowRowSource::Kind::Box){
        if(y<source.range[2] || y>source.range[3] || z<source.range[4] || z>source.range[5])return {};
        const auto first=std::max(low,source.range[0]),last=std::min(high,source.range[1]);
        return first<=last?GrowRuns{{first,last}}:GrowRuns{};}
    return GetVoxelRowRuns(source,y,z,low,high);
}
struct GrowRow final {
    std::int64_t y=0,z=0;bool built=false;
    std::uint32_t runBase=0;
    GrowRuns accepted;
};
void GrowByRows(const ImageGrid3DPayload& image,const RoiOperationRequest& request,const RoiThresholdParams& params,
    const GrowSpanSources& sources,const Index& start,const std::array<double,3>& seed,long double tolerance,Cells& result){
    const auto& grow=*params.grow;
    const auto& grid=image.GetGeometry();
    const auto gx0=std::int64_t(grid.extent[0]),gx1=std::int64_t(grid.extent[1]);
    const auto gy0=std::int64_t(grid.extent[2]),gy1=std::int64_t(grid.extent[3]);
    const auto gz0=std::int64_t(grid.extent[4]),gz1=std::int64_t(grid.extent[5]);
    const auto grayOffset=GetGrayOffsets(image,start);
    const bool float32=image.GetValueType()==ImageValueType::Float32;
    const auto* raw=image.GetValues()->data();
    const long double firstGray=float32?static_cast<long double>(ReadInteger<float>(raw+std::size_t(GetOffset(grid,start))*sizeof(float))):0.L;
    const bool full=params.connectivity==RoiConnectivity::Full;
    const auto rowIntervals=[&](std::int64_t y,std::int64_t z){
        auto runs=GetSourceRowRuns(sources.target,y,z,gx0,gx1);
        runs=IntersectRuns(runs,GetSourceRowRuns(sources.domain,y,z,gx0,gx1));
        for(const auto& excluded:sources.excluded)runs=SubtractRuns(runs,GetSourceRowRuns(excluded,y,z,gx0,gx1));
        return runs;};
    // 行扫描与行内灰度判定彼此独立：先把 target∩domain 包围盒内的行并行预计算，
    // 再在 run 级 BFS 中以平铺下标访问（不再每次 std::map 查找）。
    std::int64_t ay0=gy0,ay1=gy1,az0=gz0,az1=gz1;
    const auto limit=[&](const GrowRowSource& source){
        if(source.kind==GrowRowSource::Kind::Whole)return;
        if(source.kind==GrowRowSource::Kind::Box){
            ay0=std::max(ay0,source.range[2]);ay1=std::min(ay1,source.range[3]);
            az0=std::max(az0,source.range[4]);az1=std::min(az1,source.range[5]);return;}
        std::int64_t y0=INT64_MAX,y1=INT64_MIN,z0=INT64_MAX,z1=INT64_MIN;
        for(const auto& run:source.voxels->GetRuns()){
            y0=std::min(y0,std::int64_t(run.first[1]));y1=std::max(y1,std::int64_t(run.first[1]));
            z0=std::min(z0,std::int64_t(run.first[2]));z1=std::max(z1,std::int64_t(run.first[2]));}
        if(y0>y1){ay1=ay0-1;return;}
        ay0=std::max(ay0,y0);ay1=std::min(ay1,y1);az0=std::max(az0,z0);az1=std::min(az1,z1);};
    limit(sources.target);limit(sources.domain);
    const std::int64_t bboxY=ay1>=ay0?ay1-ay0+1:0,bboxZ=az1>=az0?az1-az0+1:0;
    // 按 z 条块（16 层）惰性预计算：只有 BFS 实际访问到某条块时才并行扫描该条块的行。
    // 小生长区 + 大包围盒时只扫种子附近的条块；整卷/2× 情形每条块只扫一次，与全量
    // 预计算同量级。行内容与串行逐位相同。
    constexpr std::int64_t slabLayers=16;
    const std::size_t rowStride=bboxY>0?std::size_t(bboxY):0;
    const std::size_t slabCount=bboxY>0&&bboxZ>0?std::size_t((bboxZ+slabLayers-1)/slabLayers):0;
    std::vector<std::vector<GrowRow>> slabs(slabCount);
    std::vector<char> slabBuilt(slabCount,0);
    const auto buildSlab=[&](std::size_t slabIndex){
        if(slabBuilt[slabIndex])return;
        const std::int64_t z0=az0+std::int64_t(slabIndex)*slabLayers,z1=std::min(az1,z0+slabLayers-1);
        auto& slab=slabs[slabIndex];slab.resize(rowStride*std::size_t(z1-z0+1));
        RunParallelSlices(request,z0,z1,16,[&](std::int64_t z,const RoiOperationRequest& check,std::size_t){
            for(std::int64_t y=ay0;y<=ay1;++y){
                CheckCancel(check);
                auto& row=slab[std::size_t(y-ay0)+rowStride*std::size_t(z-z0)];row.y=y;row.z=z;row.built=true;
                const auto intervals=rowIntervals(y,z);
                const auto scan=[&](std::int64_t x)->bool{
                    const Index i{x,y,z};
                    if(!GetValidCell(image,i))return false;
                    if(grow.slice && i[grow.slice->axis]!=grow.slice->index)return false;
                    if(grow.maximumRadiusMm){const auto point=GetPoint(grid,i);
                        if(std::hypot(point[0]-seed[0],point[1]-seed[1],point[2]-seed[2])>*grow.maximumRadiusMm)return false;}
                    const long double gray=float32?static_cast<long double>(ReadInteger<float>(raw+std::size_t(GetOffset(grid,i))*sizeof(float)))-firstGray:grayOffset(i);
                    return std::abs(gray)<=tolerance;};
                for(const auto& span:intervals){
                    std::int64_t currentFirst=1,currentLast=0;
                    for(std::int64_t x=span.first;x<=span.second;++x){
                        if(!scan(x))continue;
                        if(currentLast+1==x)currentLast=x;
                        else{if(currentLast>=currentFirst)row.accepted.push_back({currentFirst,currentLast});currentFirst=x;currentLast=x;}}
                    if(currentLast>=currentFirst)row.accepted.push_back({currentFirst,currentLast});}
            }
        });
        slabBuilt[slabIndex]=1;
    };
    const auto rowAt=[&](std::int64_t y,std::int64_t z)->GrowRow*{
        if(y<ay0||y>ay1||z<az0||z>az1)return nullptr;
        const std::size_t slabIndex=std::size_t((z-az0)/slabLayers);
        if(!slabBuilt[slabIndex])buildSlab(slabIndex);
        return &slabs[slabIndex][std::size_t((z-az0)%slabLayers)*rowStride+std::size_t(y-ay0)];};
    // 全量构建行条块：后续并查集只读 accepted run；行扫描本身已按 z 并行。
    for(std::size_t slabIndex=0;slabIndex<slabCount;++slabIndex)buildSlab(slabIndex);
    std::size_t runCount=0;
    for(std::int64_t z=az0;z<=az1;++z)for(std::int64_t y=ay0;y<=ay1;++y){
        auto* row=rowAt(y,z);if(!row)continue;
        row->runBase=static_cast<std::uint32_t>(runCount);
        runCount+=row->accepted.size();
    }
    Require(runCount<=std::size_t(std::numeric_limits<std::uint32_t>::max()),RoiError::TooLarge,"ROI grow run count exceeds parallel index range.");
    const auto totalRuns=static_cast<std::uint32_t>(runCount);
    // 每个 accepted run 是一个节点；相邻行/相邻 z 层的 run 只要区间相交（26 邻接再加 1 体素裕量）
    // 就属于同一连通分量。并查集只做集合合并，最终取种子邻居所在分量，与串行 BFS 的可达集合一致。
    if(totalRuns>0){
        std::vector<std::atomic<std::uint32_t>> parent(totalRuns),rank(totalRuns);
        for(std::uint32_t i=0;i<totalRuns;++i){parent[i].store(i,std::memory_order_relaxed);rank[i].store(1,std::memory_order_relaxed);}
        const auto findRoot=[&](std::uint32_t i){
            for(;;){
                std::uint32_t p=parent[i].load(std::memory_order_relaxed);
                if(p==i)return i;
                const std::uint32_t gp=parent[p].load(std::memory_order_relaxed);
                if(gp==p)return p;
                parent[i].compare_exchange_weak(p,gp,std::memory_order_relaxed);}};
        const auto unite=[&](std::uint32_t a,std::uint32_t b){
            for(;;){
                a=findRoot(a);b=findRoot(b);if(a==b)return;
                std::uint32_t ra=rank[a].load(std::memory_order_relaxed),rb=rank[b].load(std::memory_order_relaxed);
                if(ra<rb || (ra==rb && a>b)){std::swap(a,b);std::swap(ra,rb);}
                std::uint32_t expected=b;
                if(parent[b].compare_exchange_weak(expected,a,std::memory_order_relaxed)){
                    rank[a].fetch_add(rb,std::memory_order_relaxed);return;}}};
        const auto margin=full?std::int64_t(1):std::int64_t(0);
        const auto uniteRows=[&](const GrowRow& a,const GrowRow& b){
            std::size_t i=0,j=0;
            while(i<a.accepted.size() && j<b.accepted.size()){
                const auto& ra=a.accepted[i];const auto& rb=b.accepted[j];
                if(ra.second+margin<rb.first){++i;continue;}
                if(rb.second+margin<ra.first){++j;continue;}
                unite(a.runBase+std::uint32_t(i),b.runBase+std::uint32_t(j));
                if(ra.second<rb.second)++i;else if(rb.second<ra.second)++j;else{++i;++j;}}};
        // 同一 z 内相邻 y 行。
        RunParallelSlices(request,az0,az1,16,[&](std::int64_t z,const RoiOperationRequest& check,std::size_t){
            for(std::int64_t y=ay0;y<ay1;++y){CheckCancelThrottled(check);
                auto* a=rowAt(y,z);auto* b=rowAt(y+1,z);if(a&&b)uniteRows(*a,*b);}});
        // z 与 z+1 之间：Faces 只允许 dy=0，Full 允许 dy=-1/0/1。
        if(az1>az0)RunParallelSlices(request,az0,az1-1,16,[&](std::int64_t z,const RoiOperationRequest& check,std::size_t){
            for(std::int64_t y=ay0;y<=ay1;++y)for(int dy=-1;dy<=1;++dy){
                if(!full && dy!=0)continue;
                const auto ny=y+dy;if(ny<ay0||ny>ay1)continue;CheckCancelThrottled(check);
                auto* a=rowAt(y,z);auto* b=rowAt(ny,z+1);if(a&&b)uniteRows(*a,*b);}});
        // 种子邻居的 run 所在分量与串行 BFS 的初始 frontier 完全相同。
        std::vector<std::uint32_t> seedRoots;
        const auto seedRun=[&](std::int64_t y,std::int64_t z,std::int64_t x){
            if(y<gy0||y>gy1||z<gz0||z>gz1)return;
            auto* row=rowAt(y,z);if(!row)return;
            const auto it=std::upper_bound(row->accepted.begin(),row->accepted.end(),x,
                [](std::int64_t value,const auto& run){return value<run.first;});
            if(it==row->accepted.begin())return;
            const auto run=std::prev(it);
            if(x<run->first||x>run->second)return;
            const auto root=findRoot(row->runBase+std::uint32_t(std::distance(row->accepted.begin(),run)));
            if(std::find(seedRoots.begin(),seedRoots.end(),root)==seedRoots.end())seedRoots.push_back(root);};
        for(int dz=-1;dz<=1;++dz)for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){
            if(!dx&&!dy&&!dz)continue;
            if(!full && std::abs(dx)+std::abs(dy)+std::abs(dz)!=1)continue;
            seedRun(start[1]+dy,start[2]+dz,start[0]+dx);}
        if(!seedRoots.empty()){
            const auto inSeed=[&](std::uint32_t root){
                return std::find(seedRoots.begin(),seedRoots.end(),root)!=seedRoots.end();};
            std::size_t rows=0;
            for(std::int64_t z=az0;z<=az1;++z)for(std::int64_t y=ay0;y<=ay1;++y){
                if(!(rows++&1023))CheckCancel(request);
                auto* row=rowAt(y,z);if(!row)continue;
                for(std::uint32_t j=0;j<row->accepted.size();++j){
                    if(!inSeed(findRoot(row->runBase+j)))continue;
                    const auto& run=row->accepted[j];result.InsertRun({run.first,row->y,row->z},run.second);}}}
    }
    // The seed is always a member once allowed(start) passed, even when its own
    // gray is outside the band; inserting it also merges it with adjacent runs.
    result.InsertRun(start,start[0]);
}
Cells GetGrayGrowth(const DataGraphSnapshot& graph,const ImageGrid3DPayload& image,
    const RoiReadSnapshot& target,const RoiThresholdParams& params,const RoiOperationRequest& request)
{
    const auto& p=*params.grow;const auto& grid=image.GetGeometry();
    Require(p.mode==RoiGrowMode::Static || p.mode==RoiGrowMode::Dynamic || p.mode==RoiGrowMode::Adaptive,RoiError::InvalidRequest,"Invalid ROI grow mode.");
    Require(std::isfinite(p.tolerancePercent) && p.tolerancePercent>=0 && p.tolerancePercent<=100,RoiError::InvalidRequest,"ROI grow tolerance must be a percentage in [0,100].");
    Require(!p.maximumRadiusMm || (std::isfinite(*p.maximumRadiusMm) && *p.maximumRadiusMm>=0),RoiError::InvalidRequest,"ROI grow radius must be finite and nonnegative.");
    Require(!p.slice || (p.slice->axis<3 && p.slice->index>=grid.extent[p.slice->axis*2] && p.slice->index<=grid.extent[p.slice->axis*2+1]),RoiError::InvalidRequest,"ROI grow slice is outside the source grid.");
    Require(p.mode!=RoiGrowMode::Adaptive || (p.localRadiusVoxels>0 && p.localRadiusVoxels<=unsigned(INT_MAX)),RoiError::InvalidRequest,"Adaptive grow needs a positive local radius.");
    const auto query=[&](const RoiReadSnapshot& read){if(!read)return std::shared_ptr<const RoiQuery>{};auto result=read->GetQuery();Require(result.error==RoiError::None && bool(result.query),result.error==RoiError::None?RoiError::Unavailable:result.error,"ROI grow query is unavailable.");return std::shared_ptr<const RoiQuery>(std::move(result.query));};
    const auto input=query(target);
    const auto domain=p.domain?query(GetRead(graph,*p.domain,request.source)):std::shared_ptr<const RoiQuery>{};
    std::vector<std::shared_ptr<const RoiQuery>> excluded;
    for(const auto& ref:p.excludedRois){CheckCancel(request);excluded.push_back(query(GetRead(graph,ref,request.source)));}
    long double minimum=INFINITY,maximum=-INFINITY;std::function<long double(const Index&)> dataOffsets;
    // 百分比基于整个有效数据集，不随允许ROI或本次选中成员改变。
    GetGrayRange(image,request,dataOffsets,minimum,maximum,"ROI grow data set has undefined gray values.");
    Require(std::isfinite(minimum) && std::isfinite(maximum),RoiError::InvalidGeometry,"ROI grow data set is empty.");
    const long double tolerance=maximum*(p.tolerancePercent/100.)-minimum*(p.tolerancePercent/100.);
    Require(std::isfinite(tolerance),RoiError::InvalidGeometry,"ROI grow tolerance overflows.");
    Matrix matrix=roiIdentityMatrix;for(int r=0;r<3;++r){for(int a=0;a<3;++a)matrix[r*4+a]=grid.direction[r*3+a]*grid.spacing[a];matrix[r*4+3]=grid.origin[r];}
    const auto inverse=Invert(matrix);const auto neighbours=GetNeighbours(params.connectivity);Cells result;
    GrowSpanSources spanSources;
    const bool span=p.mode==RoiGrowMode::Static && GetGrowSpanSources(graph,image,request.source,target,p,spanSources);
    if(span)MVVCVTK_ROI_COUNT(growSpanRuns,1);else MVVCVTK_ROI_COUNT(growFallbackRuns,1);
    GrowRowSource targetRow,domainRow;
    const auto wholeRange=[&](const GrowRowSource& s){if(s.kind==GrowRowSource::Kind::Whole)return true;if(s.kind!=GrowRowSource::Kind::Box)return false;for(int a=0;a<3;++a)if(s.range[a*2]>grid.extent[a*2] || s.range[a*2+1]<grid.extent[a*2+1])return false;return true;};
    const bool targetWhole=GetGrowRowSource(image,request.source,target,targetRow) && wholeRange(targetRow);
    const bool domainWhole=!p.domain || (GetGrowRowSource(image,request.source,GetRead(graph,*p.domain,request.source),domainRow) && wholeRange(domainRow));
    const bool simpleAllowed=!image.GetValidityMask() && !p.slice && !p.maximumRadiusMm && targetWhole && domainWhole && excluded.empty();
    // 位图范围：约束源可表示为盒时只在 target∩domain（及 slice 平面）内分配与扫描；
    // 不可界定（VoxelSet/复合等）时退回整卷，与原实现一致。半径/排除只收缩可达集。
    std::array<std::int64_t,6> growBox{};
    for(int a=0;a<6;++a)growBox[a]=grid.extent[a];
    {
        bool known=true;
        const auto limitTo=[&](const GrowRowSource& source){
            if(source.kind==GrowRowSource::Kind::Whole)return;
            if(source.kind!=GrowRowSource::Kind::Box){known=false;return;}
            for(int a=0;a<3;++a){growBox[a*2]=std::max(growBox[a*2],source.range[a*2]);growBox[a*2+1]=std::min(growBox[a*2+1],source.range[a*2+1]);}
        };
        if(target)limitTo(targetRow);
        if(p.domain)limitTo(domainRow);
        if(p.slice)growBox[p.slice->axis*2]=growBox[p.slice->axis*2+1]=p.slice->index;
        if(!known)for(int a=0;a<6;++a)growBox[a]=grid.extent[a];
    }
    // 空盒只会让种子校验失败并报错，先把跨度收成 1 避免无符号下溢。
    for(int a=0;a<3;++a)if(growBox[a*2+1]<growBox[a*2])growBox[a*2+1]=growBox[a*2];
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
    if(growBoxDisabled.load(std::memory_order_relaxed))for(int a=0;a<6;++a)growBox[a]=grid.extent[a];
#endif
    const std::size_t growDx=std::size_t(growBox[1]-growBox[0]+1),growDy=std::size_t(growBox[3]-growBox[2]+1),growDz=std::size_t(growBox[5]-growBox[4]+1);
    const std::size_t growVolume=growDx*growDy*growDz;
    const auto growOffset=[&](const Index& i){return std::size_t(i[0]-growBox[0])+growDx*(std::size_t(i[1]-growBox[2])+growDy*std::size_t(i[2]-growBox[4]));};
    const std::size_t growWords=(growVolume+63)/64;
    std::vector<std::uint64_t> growMember,growPending,growPendingOrdered,growPendingOrderedSummary;
    // 基线 pending 是 std::set<Index>，按 x→y→z 字典序重试；Index 的 x 是主序。
    // 另存一份 x 主序位图 ord=z'+dz*(y'+dy*x')，线性升序扫描即基线顺序；
    // x 快序位图保留作 O(1) 位测（pendingBit）。
    const auto orderedFromLinear=[&](std::int64_t off){
        const auto nx=std::int64_t(growDx),ny=std::int64_t(growDy);
        const std::int64_t x=off%nx;off/=nx;const std::int64_t y=off%ny;const std::int64_t z=off/ny;
        return std::size_t(z)+growDz*(std::size_t(y)+growDy*std::size_t(x));};
    const bool fastGrow=!span;
    std::vector<std::uint64_t> interiorBits;
    std::vector<std::uint64_t> allowedBits;
    if(fastGrow){
        interiorBits.assign(growWords,0);
        const std::int64_t idxDx=std::int64_t(growDx),idxDy=std::int64_t(growDy),idxDz=std::int64_t(growDz);
        if(idxDx>2 && idxDy>2 && idxDz>2){
            for(std::int64_t z=1;z+1<idxDz;++z)for(std::int64_t y=1;y+1<idxDy;++y){
                auto off=std::size_t(1+idxDx*(y+idxDy*z));const auto end=off+std::size_t(idxDx-2);
                while(off<end){const auto w=off>>6;const auto bit=unsigned(off&63);const auto take=std::min<std::size_t>(64-bit,end-off);
                    interiorBits[w]|=((take==64?~std::uint64_t(0):((std::uint64_t(1)<<take)-1))<<bit);off+=take;}
            }
        }
    }
    for(const auto& seed:params.seeds){
        CheckCancel(request);const auto position=Transform(inverse,seed);Index start{};
        for(int a=0;a<3;++a){const auto value=std::floor(position[a]+.5);Require(std::isfinite(value) && value>=INT_MIN && value<=INT_MAX,RoiError::InvalidGeometry,"ROI seed is invalid.");start[a]=static_cast<std::int64_t>(value);}
        const bool needPoint=bool(p.maximumRadiusMm) || (input && !targetWhole) || (domain && !domainWhole) || !excluded.empty();
        const auto allowed=[&](const Index& i){
            if(!GetValidCell(image,i) || (p.slice && i[p.slice->axis]!=p.slice->index))return false;
            if(!needPoint)return true;
            const auto point=GetPoint(grid,i);
            if(p.maximumRadiusMm && std::hypot(point[0]-seed[0],point[1]-seed[1],point[2]-seed[2])>*p.maximumRadiusMm)return false;
            if((input && !targetWhole && !input->GetContains(point)) || (domain && !domainWhole && !domain->GetContains(point)))return false;
            for(const auto& other:excluded)if(other->GetContains(point))return false;
            return true;
        };
        Require(allowed(start),RoiError::InvalidRequest,"ROI seed is outside the grow domain.");
        if(span){GrowByRows(image,request,params,spanSources,start,seed,tolerance,result);continue;}
        const auto inGrowBox=[&](const Index& i){return i[0]>=growBox[0] && i[0]<=growBox[1] && i[1]>=growBox[2] && i[1]<=growBox[3] && i[2]>=growBox[4] && i[2]<=growBox[5];};
        const auto memberContains=[&](const Index& i){if(!inGrowBox(i))return false;const auto o=growOffset(i);return ((growMember[o>>6]>>(o&63))&1ULL)!=0;};
        const auto grayOffset=GetGrayOffsets(image,start);const long double seedGray=0;
        // ---- 线性偏移快路：无 mask/slice/半径/查询限制时，用线性偏移、位图与直接灰度读取 ----
        if(fastGrow){
            if(growMember.size()!=growWords){growMember.assign(growWords,0);growPending.assign(growWords,0);growPendingOrdered.assign(growWords,0);growPendingOrderedSummary.assign((growWords+63)/64,0);}
            else{std::fill(growMember.begin(),growMember.end(),0);std::fill(growPending.begin(),growPending.end(),0);std::fill(growPendingOrdered.begin(),growPendingOrdered.end(),0);std::fill(growPendingOrderedSummary.begin(),growPendingOrderedSummary.end(),0);}
            if(!simpleAllowed){
                if(allowedBits.size()!=growWords)allowedBits.assign(growWords,0);else std::fill(allowedBits.begin(),allowedBits.end(),0);
                // 只在约束源包围盒的交集内逐体素判定；盒外必被 target/domain/半径排除。
                std::array<std::int64_t,6> buildExtent{};for(int a=0;a<6;++a)buildExtent[a]=grid.extent[a];bool known=true;
                const auto limitTo=[&](const GrowRowSource& source){
                    if(source.kind==GrowRowSource::Kind::Whole)return;
                    if(source.kind!=GrowRowSource::Kind::Box){known=false;return;}
                    for(int a=0;a<3;++a){buildExtent[a*2]=std::max(buildExtent[a*2],source.range[a*2]);buildExtent[a*2+1]=std::min(buildExtent[a*2+1],source.range[a*2+1]);}
                };
                limitTo(targetRow);
                if(p.domain)limitTo(domainRow);
                if(p.maximumRadiusMm){
                    for(int a=0;a<3;++a){const auto half=std::int64_t(std::ceil(*p.maximumRadiusMm*std::hypot(inverse[a*4],inverse[a*4+1],inverse[a*4+2])))+1;
                        buildExtent[a*2]=std::max(buildExtent[a*2],start[a]-half);buildExtent[a*2+1]=std::min(buildExtent[a*2+1],start[a]+half);}
                }
                if(!known){for(int a=0;a<6;++a)buildExtent[a]=grid.extent[a];}
                for(int a=0;a<3;++a){buildExtent[a*2]=std::max(buildExtent[a*2],growBox[a*2]);buildExtent[a*2+1]=std::min(buildExtent[a*2+1],growBox[a*2+1]);}
                std::size_t allowedChecked=0;
                for(std::int64_t z=buildExtent[4];z<=buildExtent[5];++z)for(std::int64_t y=buildExtent[2];y<=buildExtent[3];++y)for(std::int64_t x=buildExtent[0];x<=buildExtent[1];++x){
                    if(!(allowedChecked++&1023))CheckCancel(request);
                    if(!allowed({x,y,z}))continue;const auto o=growOffset({x,y,z});allowedBits[std::size_t(o)>>6]|=1ULL<<(o&63);}
            }
            const auto startOff=growOffset(start);
            const auto memberBit=[&](std::int64_t off){return ((growMember[std::size_t(off)>>6]>>(off&63))&1ULL)!=0;};
            const auto memberSet=[&](std::int64_t off){growMember[std::size_t(off)>>6]|=1ULL<<(off&63);};
            const auto pendingBit=[&](std::int64_t off){return ((growPending[std::size_t(off)>>6]>>(off&63))&1ULL)!=0;};
            const auto pendingSetOff=[&](std::int64_t off){growPending[std::size_t(off)>>6]|=1ULL<<(off&63);
                const auto ord=orderedFromLinear(off);const auto ow=ord>>6;growPendingOrdered[ow]|=1ULL<<(ord&63);growPendingOrderedSummary[ow>>6]|=1ULL<<(ow&63);};
            const auto pendingClearOff=[&](std::int64_t off){if(!pendingBit(off))return;
                growPending[std::size_t(off)>>6]&=~(1ULL<<(off&63));
                const auto ord=orderedFromLinear(off);const auto ow=ord>>6;growPendingOrdered[ow]&=~(1ULL<<(ord&63));if(!growPendingOrdered[ow])growPendingOrderedSummary[ow>>6]&=~(1ULL<<(ow&63));};
            const auto interiorBit=[&](std::int64_t off){return ((interiorBits[std::size_t(off)>>6]>>(off&63))&1ULL)!=0;};
            const auto allowedAt=[&](std::int64_t off){return simpleAllowed?true:(((allowedBits[std::size_t(off)>>6]>>(off&63))&1ULL)!=0);};
            const auto decodeOff=[&](std::int64_t off){Index i{};std::int64_t t=off;i[0]=t%std::int64_t(growDx)+growBox[0];t/=std::int64_t(growDx);i[1]=t%std::int64_t(growDy)+growBox[2];i[2]=t/std::int64_t(growDy)+growBox[4];return i;};
            const auto* raw=image.GetValues()->data();const bool float32=image.GetValueType()==ImageValueType::Float32;
            // float32 与 GetGray 一样用 memcpy 读取，避免严格别名/对齐假设。
            // 位图偏移是约束盒内的局部偏移，读图像前要换回整卷偏移。
            const auto imageOffsetOf=[&](std::int64_t off){return GetOffset(grid,decodeOff(off));};
            const auto floatAtImage=[&](std::int64_t imageOff){return static_cast<long double>(ReadInteger<float>(raw+std::size_t(imageOff)*sizeof(float)));};
            long double firstGray=0;if(float32)firstGray=floatAtImage(GetOffset(grid,start));
            const auto grayAtImage=[&](std::int64_t imageOff){return floatAtImage(imageOff)-firstGray;};
            const auto floatAt=[&](std::int64_t off){return floatAtImage(imageOffsetOf(off));};
            const auto grayAt=[&](std::int64_t off)->long double{
                if(float32)return floatAt(off)-firstGray;
                return grayOffset(decodeOff(off));};
            // 邻居偏移同时准备“局部位图偏移”和“整卷图像偏移”两份增量，
            // 热循环里不再逐次 decode/GetOffset（位图局部化后灰度读取不再多付一次解码）。
            const std::int64_t imageDx=std::int64_t(grid.dimensions[0]),imageDy=std::int64_t(grid.dimensions[1]);
            std::vector<std::pair<std::int64_t,std::int64_t>> fastOffsets;fastOffsets.reserve(neighbours.size());
            for(const auto& o:neighbours)fastOffsets.push_back({o[0]+std::int64_t(growDx)*(o[1]+std::int64_t(growDy)*o[2]),o[0]+imageDx*(o[1]+imageDy*o[2])});
            std::vector<std::pair<std::int64_t,std::int64_t>> windowOffsets;
            if(p.mode==RoiGrowMode::Adaptive && p.localRadiusVoxels==1){const auto dx=std::int64_t(growDx),dy=std::int64_t(growDy);
                for(int dz=-1;dz<=1;++dz)for(int dyi=-1;dyi<=1;++dyi)for(int dxi=-1;dxi<=1;++dxi)
                    windowOffsets.push_back({dxi+dyi*dx+dz*dx*dy,dxi+dyi*imageDx+dz*imageDx*imageDy});}
            const auto localInterior=[&](std::int64_t off,std::int64_t imageOff)->std::optional<long double>{
                if(!interiorBit(off))return std::nullopt;
                long double sum=0;std::size_t localCount=0;
                for(const auto& d:windowOffsets){const auto n=off+d.first;if(!memberBit(n))continue;
                    ++localCount;sum+=float32?grayAtImage(imageOff+d.second):grayOffset(decodeOff(n));}
                if(!localCount)return std::nullopt;return sum/localCount;};
            const auto localSlow=[&](std::int64_t off)->std::optional<long double>{
                const auto candidate=decodeOff(off);long double sum=0;std::size_t localCount=0;const auto radius=std::int64_t(p.localRadiusVoxels);
                for(auto z=std::max<std::int64_t>(growBox[4],candidate[2]-radius);z<=std::min<std::int64_t>(growBox[5],candidate[2]+radius);++z)
                for(auto y=std::max<std::int64_t>(growBox[2],candidate[1]-radius);y<=std::min<std::int64_t>(growBox[3],candidate[1]+radius);++y)
                for(auto x=std::max<std::int64_t>(growBox[0],candidate[0]-radius);x<=std::min<std::int64_t>(growBox[1],candidate[0]+radius);++x){
                    const auto o=growOffset({x,y,z});if(!memberBit(o))continue;
                    ++localCount;sum+=float32?grayAtImage(GetOffset(grid,{x,y,z})):grayOffset({x,y,z});}
                if(!localCount)return std::nullopt;return sum/localCount;};
            long double fastMean=seedGray;std::size_t fastCount=1;
            const auto referenceAt=[&](std::int64_t off,std::int64_t imageOff)->std::optional<long double>{
                if(p.mode==RoiGrowMode::Static)return seedGray;
                if(p.mode!=RoiGrowMode::Adaptive)return fastMean;
                if(p.localRadiusVoxels==1){const auto fast=localInterior(off,imageOff);if(fast)return fast;}
                return localSlow(off);};
            memberSet(startOff);std::vector<std::pair<std::int64_t,std::int64_t>> fastQueue;fastQueue.reserve(4096);
            fastQueue.push_back({startOff,GetOffset(grid,start)});
            std::size_t fastHead=0,fastConsidered=0;
            const auto acceptFast=[&](std::int64_t off,std::int64_t imageOff,long double gray)->bool{
                if(memberBit(off) || !allowedAt(off))return false;
                const auto reference=referenceAt(off,imageOff);if(!reference)return false;
                if(std::abs(gray-*reference)>tolerance){if(p.mode!=RoiGrowMode::Static)pendingSetOff(off);return false;}
                pendingClearOff(off);memberSet(off);fastQueue.push_back({off,imageOff});++fastCount;fastMean+=(gray-fastMean)/fastCount;return true;};
            for(;;){
                while(fastHead<fastQueue.size()){
                    if(fastHead>=1048576 && (fastHead&0xFFFFF)==0 && fastHead*2>=fastQueue.size()){
                        fastQueue.erase(fastQueue.begin(),fastQueue.begin()+std::ptrdiff_t(fastHead));fastHead=0;}
                    const auto current=fastQueue[fastHead++];
                    if(!(fastConsidered++&1023))CheckCancel(request);
                    if(interiorBit(current.first)){
                        for(const auto& d:fastOffsets){const auto n=current.first+d.first;if(memberBit(n) || !allowedAt(n))continue;
                            const auto imageOff=current.second+d.second;
                            const auto gray=float32?grayAtImage(imageOff):grayOffset(decodeOff(n));
                            (void)acceptFast(n,imageOff,gray);}
                    }else{
                        const auto center=decodeOff(current.first);
                        const auto centerImage=GetOffset(grid,center);
                        for(std::size_t ni=0;ni<neighbours.size();++ni){const auto candidate=Add(center,neighbours[ni]);
                            if(!GetValidCell(image,candidate) || !inGrowBox(candidate) || memberContains(candidate))continue;
                            const auto o=growOffset(candidate);if(!allowedAt(o))continue;
                            const auto imageOff=centerImage+fastOffsets[ni].second;
                            const auto gray=float32?grayAtImage(imageOff):grayOffset(candidate);
                            (void)acceptFast(o,imageOff,gray);}
                    }
                }
                bool changed=false;std::size_t swept=0;
                // 按基线 x→y→z 字典序重试 pending；长 sweep 周期检查取消。
                for(std::size_t sw=0;sw<growPendingOrderedSummary.size();++sw){
                    std::uint64_t summary=growPendingOrderedSummary[sw];
                    while(summary){
                        unsigned sb=0;while(!((summary>>sb)&1ULL))++sb;summary&=~(1ULL<<sb);
                        const std::size_t w=(sw<<6)+sb;std::uint64_t bits=growPendingOrdered[w];
                        while(bits){
                            unsigned bit=0;while(!((bits>>bit)&1ULL))++bit;bits&=~(1ULL<<bit);
                            const auto ord=std::size_t((w<<6)+bit);if(ord>=growVolume)continue;
                            const std::size_t z=ord%growDz;const auto rest=ord/growDz;
                            const std::size_t y=rest%growDy;const std::size_t x=rest/growDy;
                            const auto off=std::int64_t(x)+std::int64_t(growDx)*(std::int64_t(y)+std::int64_t(growDy)*std::int64_t(z));
                            if(!(swept++&1023))CheckCancel(request);
                            const auto imageOff=imageOffsetOf(off);
                            const auto gray=float32?grayAtImage(imageOff):grayAt(off);
                            if(acceptFast(off,imageOff,gray))changed=true;
                        }
                    }
                }
                if(!changed)break;
            }
            std::size_t merged=0;
            for(std::int64_t z=growBox[4];z<=growBox[5];++z)for(std::int64_t y=growBox[2];y<=growBox[3];++y){
                if(!(merged++&1023))CheckCancel(request);const auto base=std::int64_t(growDx)*(std::int64_t(y-growBox[2])+std::int64_t(growDy)*std::int64_t(z-growBox[4]));
                std::int64_t first=1,last=0;
                for(std::int64_t x=growBox[0];x<=growBox[1];++x){const auto off=base+std::int64_t(x-growBox[0]);if(!memberBit(off))continue;
                    if(last+1==x)last=x;else{if(last>=first)result.InsertRun({first,y,z},last);first=x;last=x;}}
                if(last>=first)result.InsertRun({first,y,z},last);}
            continue;
        }
    }
    return result;
}
Point Subtract(Point a,const Point& b) {for (int i=0;i<3;++i) a[i]-=b[i];return a;}
double Dot(const Point& a,const Point& b) {return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
Point Cross(const Point& a,const Point& b) {return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};}
Matrix GetSourceMatrix(const GridGeometry3D& grid){
    Matrix matrix=roiIdentityMatrix;for(int r=0;r<3;++r){for(int a=0;a<3;++a)matrix[r*4+a]=grid.direction[r*3+a]*grid.spacing[a];matrix[r*4+3]=grid.origin[r];}return matrix;
}
// 与 GetGrayOffsets 相同语义的逐点偏移，但按值类型直接读取，避免每次采样
// 构造 std::function 的开销。整数类型先在无符号秩域作差，浮点先减原点值。
template<class T>
std::array<long double,3> GetGrayDerivativesTyped(const ImageGrid3DPayload& image,const Index& i){
    using U=std::make_unsigned_t<T>;
    const auto rank=[](T value){U result=static_cast<U>(value);if constexpr(std::is_signed_v<T>)result^=U(1)<<(std::numeric_limits<U>::digits-1);return result;};
    const auto* bytes=image.GetValues()->data();const auto& grid=image.GetGeometry();
    const auto first=rank(ReadInteger<T>(bytes+GetOffset(grid,i)*sizeof(T)));
    const auto valueAt=[&](const Index& index){const auto value=rank(ReadInteger<T>(bytes+GetOffset(grid,index)*sizeof(T)));
        return value>=first?static_cast<long double>(value-first):-static_cast<long double>(first-value);};
    std::array<long double,3> derivatives{};
    for(int axis=0;axis<3;++axis){Index low=i,high=i;--low[axis];++high[axis];const bool l=GetValidCell(image,low),h=GetValidCell(image,high);
        derivatives[axis]=l&&h?(valueAt(high)-valueAt(low))*.5:h?valueAt(high):l?-valueAt(low):0.L;}
    return derivatives;
}
template<class F>
std::array<long double,3> GetGrayDerivativesFloat(const ImageGrid3DPayload& image,const Index& i){
    const auto first=static_cast<long double>(GetGray(image,i));
    const auto valueAt=[&](const Index& index){return static_cast<long double>(GetGray(image,index))-first;};
    std::array<long double,3> derivatives{};
    for(int axis=0;axis<3;++axis){Index low=i,high=i;--low[axis];++high[axis];const bool l=GetValidCell(image,low),h=GetValidCell(image,high);
        derivatives[axis]=l&&h?(valueAt(high)-valueAt(low))*.5:h?valueAt(high):l?-valueAt(low):0.L;}
    return derivatives;
}
Point GetGrayGradient(const ImageGrid3DPayload& image,const Matrix& sourceToIndex,const Index& i){
    std::array<long double,3> offsets{};
    switch(image.GetValueType()){
    case ImageValueType::Int8:offsets=GetGrayDerivativesTyped<std::int8_t>(image,i);break;
    case ImageValueType::UInt8:offsets=GetGrayDerivativesTyped<std::uint8_t>(image,i);break;
    case ImageValueType::Int16:offsets=GetGrayDerivativesTyped<std::int16_t>(image,i);break;
    case ImageValueType::UInt16:offsets=GetGrayDerivativesTyped<std::uint16_t>(image,i);break;
    case ImageValueType::Int32:offsets=GetGrayDerivativesTyped<std::int32_t>(image,i);break;
    case ImageValueType::UInt32:offsets=GetGrayDerivativesTyped<std::uint32_t>(image,i);break;
    case ImageValueType::Int64:offsets=GetGrayDerivativesTyped<std::int64_t>(image,i);break;
    case ImageValueType::UInt64:offsets=GetGrayDerivativesTyped<std::uint64_t>(image,i);break;
    case ImageValueType::Float32:offsets=GetGrayDerivativesFloat<float>(image,i);break;
    case ImageValueType::Float64:offsets=GetGrayDerivativesFloat<double>(image,i);break;
    default:throw Failure{RoiError::UnsupportedRoi,"Unsupported ROI gray scalar type."};
    }
    Point derivatives{},gradient{};
    for(int axis=0;axis<3;++axis){derivatives[axis]=static_cast<double>(offsets[axis]);
        Require(std::isfinite(derivatives[axis]),RoiError::InvalidGeometry,"Gradient has undefined gray values.");}
    for(int r=0;r<3;++r)for(int a=0;a<3;++a)gradient[r]+=sourceToIndex[a*4+r]*derivatives[a];
    Require(std::all_of(gradient.begin(),gradient.end(),[](double value){return std::isfinite(value);}),RoiError::InvalidGeometry,"Physical gradient overflows.");return gradient;
}
RoiPrimitive GetAdaptiveInitial(const RoiReadSnapshot& input,const RoiAdaptiveParams& params){
    if(params.initialPrimitive)return *params.initialPrimitive;
    Require(input && input->GetDefinition().nodes.size()==1 && input->GetDefinition().nodes.front().kind==RoiNodeKind::Primitive,RoiError::MissingInput,"Adaptive tools need one explicit initial primitive.");
    return input->GetDefinition().nodes.front().primitive;
}
// 矩形分类：每点只读一次；按 isoValue 切连续前景子 run，Cells::InsertRun 批量插入。
// 判据与 GrayRange 的整数 ceil/floor 语义、浮点比较完全一致。
template<class T> void ClassifyRectangleCellsTyped(const ImageGrid3DPayload& image,const Cells& cells,double isoValue,Cells& protectedCells,std::size_t& visited,const RoiOperationRequest& request){
    const auto low=std::ceil(isoValue),high=std::floor(std::numeric_limits<double>::max());
    const auto upperExclusive=std::ldexp(1.,std::numeric_limits<T>::digits);
    const auto minimum=std::is_signed_v<T>?-upperExclusive:0.;
    if(low>high || high<minimum || low>=upperExclusive)return;
    const T first=low<=minimum?std::numeric_limits<T>::lowest():static_cast<T>(low);
    const T last=high>=upperExclusive?std::numeric_limits<T>::max():static_cast<T>(high);
    const auto& grid=image.GetGeometry();
    for(const auto& row:cells.GetRows())for(const auto& run:row.second){
        std::optional<std::int64_t> start;
        for(std::int64_t x=run.first;x<=run.second;++x){
            if(!(visited++%1024))CheckCancel(request);
            Index index{};index[0]=x;index[1]=row.first[0];index[2]=row.first[1];
            const auto value=ReadInteger<T>(image.GetValues()->data()+GetOffset(grid,index)*sizeof(T));
            Require(std::isfinite(static_cast<double>(value)),RoiError::InvalidGeometry,"Adaptive domain has undefined gray values.");
            const bool selected=value>=first && value<=last;
            if(selected){if(!start)start=x;}else if(start){protectedCells.InsertRun({*start,row.first[0],row.first[1]},x-1);start.reset();}
        }
        if(start)protectedCells.InsertRun({*start,row.first[0],row.first[1]},run.second);
    }
}
void ClassifyRectangleCellsFloat(const ImageGrid3DPayload& image,const Cells& cells,double isoValue,Cells& protectedCells,std::size_t& visited,const RoiOperationRequest& request){
    const auto& grid=image.GetGeometry();
    for(const auto& row:cells.GetRows())for(const auto& run:row.second){
        std::optional<std::int64_t> start;
        for(std::int64_t x=run.first;x<=run.second;++x){
            if(!(visited++%1024))CheckCancel(request);
            Index index{};index[0]=x;index[1]=row.first[0];index[2]=row.first[1];
            const auto gray=GetGray(image,index);
            Require(std::isfinite(gray),RoiError::InvalidGeometry,"Adaptive domain has undefined gray values.");
            const bool selected=gray>=isoValue && gray<=std::numeric_limits<double>::max();
            if(selected){if(!start)start=x;}else if(start){protectedCells.InsertRun({*start,row.first[0],row.first[1]},x-1);start.reset();}
        }
        if(start)protectedCells.InsertRun({*start,row.first[0],row.first[1]},run.second);
    }
}
void ClassifyRectangleCells(const ImageGrid3DPayload& image,const Cells& cells,double isoValue,Cells& protectedCells,std::size_t& visited,const RoiOperationRequest& request){
    switch(image.GetValueType()){
    case ImageValueType::Int8:ClassifyRectangleCellsTyped<std::int8_t>(image,cells,isoValue,protectedCells,visited,request);break;
    case ImageValueType::UInt8:ClassifyRectangleCellsTyped<std::uint8_t>(image,cells,isoValue,protectedCells,visited,request);break;
    case ImageValueType::Int16:ClassifyRectangleCellsTyped<std::int16_t>(image,cells,isoValue,protectedCells,visited,request);break;
    case ImageValueType::UInt16:ClassifyRectangleCellsTyped<std::uint16_t>(image,cells,isoValue,protectedCells,visited,request);break;
    case ImageValueType::Int32:ClassifyRectangleCellsTyped<std::int32_t>(image,cells,isoValue,protectedCells,visited,request);break;
    case ImageValueType::UInt32:ClassifyRectangleCellsTyped<std::uint32_t>(image,cells,isoValue,protectedCells,visited,request);break;
    case ImageValueType::Int64:ClassifyRectangleCellsTyped<std::int64_t>(image,cells,isoValue,protectedCells,visited,request);break;
    case ImageValueType::UInt64:ClassifyRectangleCellsTyped<std::uint64_t>(image,cells,isoValue,protectedCells,visited,request);break;
    default:ClassifyRectangleCellsFloat(image,cells,isoValue,protectedCells,visited,request);break;
    }
}
Cells GetAdaptiveRectangleStep(const Cells& cells,const Cells& protectedCells,const RoiOperationRequest& request){
    Cells next;std::size_t visited=0;
    for(const auto& row:cells.GetRows()){
        CheckCancel(request);const auto y=row.first[0],z=row.first[1];Cells::Runs interior;
        // 原枚举只追加 removed，整轮结束才删除；这里也只读本轮 cells。
        // any_of(!contains) 的取反是六邻居全部存在，当前只消费布尔结果。
        // 若以后需要邻居方向信息，必须另保留各方向区间，不能从交集反推。
        for(const auto& run:row.second){
            if(!(visited++%1024))CheckCancel(request);
            if(run.second-run.first>=2)interior.push_back({run.first+1,run.second-1});
        }
        const std::array<const Cells::Runs*,4> adjacent{&cells.GetRow({y-1,z}),&cells.GetRow({y+1,z}),&cells.GetRow({y,z-1}),&cells.GetRow({y,z+1})};
        for(const auto* neighbour:adjacent){
            if(interior.empty())break;Cells::Runs intersection;std::size_t a=0,b=0;
            while(a<interior.size() && b<neighbour->size()){
                if(!(visited++%1024))CheckCancel(request);
                const auto low=std::max(interior[a].first,(*neighbour)[b].first),high=std::min(interior[a].second,(*neighbour)[b].second);
                if(low<=high)intersection.push_back({low,high});
                if(interior[a].second<(*neighbour)[b].second)++a;else ++b;
            }
            interior=std::move(intersection);
        }
        // 分类/桥接后 P⊆S，且每轮只删除非保护点，故本行保护集始终可直接并回。
        const auto& protectedRuns=protectedCells.GetRow(row.first);std::size_t a=0,b=0;
        while(a<interior.size() || b<protectedRuns.size()){
            if(!(visited++%1024))CheckCancel(request);
            const auto& run=b==protectedRuns.size() || (a<interior.size() && interior[a].first<protectedRuns[b].first)?interior[a++]:protectedRuns[b++];
            next.InsertRun({run.first,y,z},run.second);
        }
    }
    return next;
}
Cells GetAdaptiveRectangle(const DataGraphSnapshot& graph,const ImageGrid3DPayload& image,const RoiReadSnapshot& input,
    const RoiAdaptiveParams& params,const RoiOperationRequest& request){
    Require(std::isfinite(params.isoValue) && std::isfinite(params.voidSizeVoxels) && params.voidSizeVoxels>=0,RoiError::InvalidRequest,"Invalid adaptive rectangle parameters.");
    const auto primitive=GetAdaptiveInitial(input,params);Require(primitive.shape==RoiShape::Box,RoiError::UnsupportedRoi,"Adaptive rectangle needs a Box.");
    const auto preview=RoiEvaluator::GetPreview(graph,{request.source,{{RoiNodeKind::Primitive,primitive}}});
    Require(preview.error==RoiError::None && preview.roi,preview.error==RoiError::None?RoiError::InvalidGeometry:preview.error,"Initial rectangle is invalid.");
    const auto inverse=Invert(GetSourceMatrix(image.GetGeometry()));std::array<bool,3> used{};
    for(int c=0;c<3;++c){Point column{};for(int r=0;r<3;++r)for(int k=0;k<3;++k)column[r]+=inverse[r*4+k]*primitive.localToSource[k*4+c];
        const auto axis=std::size_t(std::max_element(column.begin(),column.end(),[](double a,double b){return std::abs(a)<std::abs(b);})-column.begin());
        const double scale=std::abs(column[axis]);Require(scale>0 && !used[axis],RoiError::UnsupportedRoi,"Rectangle must be parallel to the source grid.");used[axis]=true;
        for(int r=0;r<3;++r)if(std::size_t(r)!=axis)Require(std::abs(column[r])<=scale*1e-10,RoiError::UnsupportedRoi,"Rectangle must be parallel to the source grid.");}
    auto cells=GetCells(image,preview.roi,request);Cells protectedCells;std::size_t visited=0;
    ClassifyRectangleCells(image,cells,params.isoValue,protectedCells,visited,request);
    if(params.voidSizeVoxels>=1){
        // 同步桥接两端均为材料的暗游程；缺失体素数须<=Void。只读原前景，
        // 不让本轮新桥接点连锁封闭更大的开口，也不将Void量化为核半径。
        Cells bridges;const auto& grid=image.GetGeometry();
        const double limit=std::floor(params.voidSizeVoxels);
        for(const auto& i:protectedCells)for(int axis=0;axis<3;++axis){
            Index candidate=i;++candidate[axis];std::vector<Index> gap;
            while(candidate[axis]<=grid.extent[axis*2+1] && cells.count(candidate) && !protectedCells.count(candidate)){
                if(!(visited++%1024))CheckCancel(request);gap.push_back(candidate);
                if(double(gap.size())>limit)break;++candidate[axis];}
            if(!gap.empty() && double(gap.size())<=limit && protectedCells.count(candidate))for(const auto& point:gap)bridges.insert(point);
        }
        for(const auto& i:bridges){if(!(visited++%1024))CheckCancel(request);protectedCells.insert(i);}
    }
    for(unsigned step=0;step<params.iterations;++step){
        CheckCancel(request);auto next=GetAdaptiveRectangleStep(cells,protectedCells,request);
        if(next.size()==cells.size())break;cells=std::move(next);
    }
    return cells;
}
RoiDefinition GetAdaptiveCurve(const DataGraphSnapshot& graph,const ImageGrid3DPayload& image,const RoiReadSnapshot& input,
    const RoiAdaptiveParams& params,bool line,const RoiOperationRequest& request){
    Require(std::isfinite(params.searchDistanceMm) && params.searchDistanceMm>=0 && std::isfinite(params.edgeThreshold) && params.edgeThreshold>=0
        && std::isfinite(params.smoothing) && params.smoothing>=0 && params.smoothing<=1,RoiError::InvalidRequest,"Invalid adaptive edge controls.");
    if(line)Require(std::isfinite(params.lineRadiusMm) && params.lineRadiusMm>0,RoiError::InvalidRequest,"Adaptive line radius must be positive.");
    auto primitive=GetAdaptiveInitial(input,params);const auto matrix=primitive.localToSource,localInverse=Invert(matrix);
    Require(primitive.shape==RoiShape::Contour || (line && primitive.shape==RoiShape::Brush),RoiError::UnsupportedRoi,"Adaptive edges need a planar contour or slice brush path.");
    Require(std::isfinite(primitive.depth[0]) && std::isfinite(primitive.depth[1]) && primitive.depth[0]<primitive.depth[1],RoiError::InvalidGeometry,"Adaptive depth must be finite and nonempty.");
    const double middle=(primitive.depth[0]+primitive.depth[1])*.5;std::vector<std::vector<std::array<double,2>>> controls=primitive.contours;
    if(primitive.shape==RoiShape::Brush){controls={{}};for(const auto& point:primitive.path){const auto local=Transform(localInverse,point);controls.front().push_back({local[0],local[1]});}}
    Require(!controls.empty() && (!line || controls.size()==1),RoiError::InvalidRequest,"Adaptive line needs one open control path.");
    const auto& grid=image.GetGeometry();const auto sourceInverse=Invert(GetSourceMatrix(grid));double sampleStep=INFINITY;
    for(int a=0;a<3;++a)sampleStep=std::min(sampleStep,grid.spacing[a]*std::hypot(grid.direction[a],grid.direction[3+a],grid.direction[6+a])*.5);
    Require(std::isfinite(sampleStep) && sampleStep>0,RoiError::InvalidGeometry,"Invalid adaptive sampling step.");
    Point normal{localInverse[8],localInverse[9],localInverse[10]};const auto normalLength=std::hypot(normal[0],normal[1],normal[2]);Require(std::isfinite(normalLength) && normalLength>0,RoiError::InvalidGeometry,"Adaptive plane normal is unavailable.");for(auto& value:normal)value/=normalLength;
    const auto sourceMatrix=GetSourceMatrix(grid);double planeHalf=0;
    for(int a=0;a<3;++a){double projection=0;for(int r=0;r<3;++r)projection+=normal[r]*sourceMatrix[r*4+a];planeHalf+=std::abs(projection)*.5;}
    const auto snap=[&](const std::array<double,2>& local,const RoiOperationRequest& check){
        CheckCancel(check);if(params.searchDistanceMm==0 || params.smoothing==1)return local;const auto original=Transform(matrix,{local[0],local[1],middle}),index=Transform(sourceInverse,original);
        std::array<std::int64_t,3> low{},high{};
        for(int a=0;a<3;++a){const auto span=params.searchDistanceMm*std::hypot(sourceInverse[a*4],sourceInverse[a*4+1],sourceInverse[a*4+2]);
            const double first=std::max(double(grid.extent[a*2]),std::ceil(index[a]-span)),last=std::min(double(grid.extent[a*2+1]),std::floor(index[a]+span));
            if(first>last)return local;low[a]=static_cast<std::int64_t>(first);high[a]=static_cast<std::int64_t>(last);}
        double best=-1,bestDistance=INFINITY,bestScale=0,bestSquared=1;Point selected=original;std::size_t visited=0;
        std::function<long double(const Index&)> windowGray;long double minimum=0,maximum=0;
        for(auto z=low[2];z<=high[2];++z)for(auto y=low[1];y<=high[1];++y)for(auto x=low[0];x<=high[0];++x){if(!(visited++%1024))CheckCancel(check);Index i{x,y,z};if(!GetValidCell(image,i))continue;
            const auto point=GetPoint(grid,i);const auto delta=Subtract(point,original);const double distance=std::hypot(delta[0],delta[1],delta[2]);if(distance>params.searchDistanceMm || std::abs(Dot(delta,normal))>planeHalf)continue;
            if(!windowGray)windowGray=GetGrayOffsets(image,i);const auto value=windowGray(i);
            Require(std::isfinite(value),RoiError::InvalidGeometry,"Adaptive search window gray span overflows.");minimum=std::min(minimum,value);maximum=std::max(maximum,value);
            auto gradient=GetGrayGradient(image,sourceInverse,i);const auto out=Dot(gradient,normal);for(int a=0;a<3;++a)gradient[a]-=out*normal[a];
            const double scale=std::max({std::abs(gradient[0]),std::abs(gradient[1]),std::abs(gradient[2])});
            if(!(scale>0) || !std::isfinite(scale))continue;
            Point unit=gradient;for(auto& value:unit)value/=scale;const double scaledSquared=Dot(unit,unit);
            const double length=std::sqrt(scaledSquared),magnitude=scale*length;
            if(!std::isfinite(magnitude) || magnitude<params.edgeThreshold)continue;
            for(auto& value:unit)value/=length;
            if(magnitude<best || (magnitude==best && distance>=bestDistance))continue;
            const double displacement=std::clamp(Dot(delta,unit),-params.searchDistanceMm,params.searchDistanceMm);
            Point snapped=original;for(int a=0;a<3;++a)snapped[a]+=(1-params.smoothing)*displacement*unit[a];
            if(!std::all_of(snapped.begin(),snapped.end(),[](double value){return std::isfinite(value);}))continue;
            best=magnitude;bestDistance=distance;bestScale=scale;bestSquared=scaledSquared;selected=snapped;}
        if(best<0)return local;
        // 窗口灰度先相对首个有效候选作原生差，再计算跨度；不依赖绝对灰度/偏置。
        // 分解跨度避免大幅值相减溢出；denorm仅保护零跨度，不充当量级门槛。
        const long double spanScale=std::max(std::abs(minimum),std::abs(maximum));
        const long double reference=std::max(spanScale,static_cast<long double>(std::numeric_limits<double>::denorm_min()));
        const long double spanUnit=spanScale>0?maximum/reference-minimum/reference:1;
        const long double threshold=reference*std::sqrt(static_cast<long double>(std::numeric_limits<double>::epsilon())/bestSquared)*spanUnit;
        if(bestScale<=threshold)return local;
        const auto transformed=Transform(localInverse,selected);return std::array<double,2>{transformed[0],transformed[1]};
    };
    // 采样点全部生成后对每个采样独立做 snap；按原顺序写回再逐环去重。
    // 同一采样的灰度读取/梯度与相邻采样无关，并行不改变结果。
    struct Sample final {std::array<double,2> local{};};
    std::vector<Sample> samples;std::vector<std::vector<std::size_t>> sampleCounts;
    for(const auto& ring:controls){Require(ring.size()>=(line?2u:3u),RoiError::InvalidGeometry,"Adaptive path has too few control points.");
        for(const auto& point:ring)Require(std::isfinite(point[0]) && std::isfinite(point[1]),RoiError::InvalidGeometry,"Adaptive controls are undefined.");
        const auto segments=line?ring.size()-1:ring.size();auto& counts=sampleCounts.emplace_back();counts.reserve(segments);
        for(std::size_t k=0;k<segments;++k){const auto& first=ring[k];const auto& last=ring[(k+1)%ring.size()];
            const auto a=Transform(matrix,{first[0],first[1],middle}),b=Transform(matrix,{last[0],last[1],middle});
            Require(std::all_of(a.begin(),a.end(),[](double v){return std::isfinite(v);}) && std::all_of(b.begin(),b.end(),[](double v){return std::isfinite(v);}),RoiError::InvalidGeometry,"Adaptive controls overflow source coordinates.");
            const double distance=std::hypot(a[0]-b[0],a[1]-b[1],a[2]-b[2]),planned=std::max(1.,std::ceil(distance/sampleStep));
            Require(std::isfinite(planned) && planned<double(std::numeric_limits<std::size_t>::max()),RoiError::TooLarge,"Adaptive path sampling overflows.");
            const auto steps=static_cast<std::size_t>(planned);counts.push_back(steps);
            for(std::size_t j=0;j<steps;++j){const double t=double(j)/double(steps);samples.push_back({{first[0]+t*(last[0]-first[0]),first[1]+t*(last[1]-first[1])}});}}
        if(line)samples.push_back({ring.back()});
    }
    std::vector<std::array<double,2>> snappedPoints(samples.size());
    if(params.searchDistanceMm==0 || params.smoothing==1){for(std::size_t k=0;k<samples.size();++k)snappedPoints[k]=samples[k].local;}
    else RunParallelIndexed(request,samples.size(),16,[&](std::size_t k,const RoiOperationRequest& check,std::size_t){
        snappedPoints[k]=snap(samples[k].local,check);});
    std::vector<std::vector<std::array<double,2>>> snapped;std::size_t cursor=0;
    for(std::size_t ringIndex=0;ringIndex<controls.size();++ringIndex){std::vector<std::array<double,2>> output;
        for(const auto count:sampleCounts[ringIndex])for(std::size_t j=0;j<count;++j){const auto& point=snappedPoints[cursor++];
            if(output.empty() || point!=output.back())output.push_back(point);}
        if(line){const auto& point=snappedPoints[cursor++];if(output.empty() || point!=output.back())output.push_back(point);}
        else if(output.size()>1 && output.front()==output.back())output.pop_back();
        snapped.push_back(std::move(output));
    }
    if(!line){primitive.contours=std::move(snapped);primitive.shape=RoiShape::Contour;primitive.path.clear();primitive.radius=primitive.height=0;
        RoiDefinition definition{request.source,{{RoiNodeKind::Primitive,std::move(primitive)}}};const auto error=RoiEvaluator::GetDefinitionError(definition);
        Require(error==RoiError::None,error,"Snapped polygon is not a valid contour.");return definition;}
    RoiPrimitive brush;brush.shape=RoiShape::Brush;brush.radius=params.lineRadiusMm;brush.height=1;brush.localToSource=matrix;brush.depth=primitive.depth;
    for(const auto& point:snapped.front())brush.path.push_back(Transform(matrix,{point[0],point[1],middle}));
    RoiDefinition definition{request.source,{{RoiNodeKind::Primitive,brush}}};const auto preview=RoiEvaluator::GetPreview(graph,definition);
    Require(preview.error==RoiError::None && preview.roi,preview.error==RoiError::None?RoiError::InvalidGeometry:preview.error,"Adaptive line needs an orthonormal plane.");
    const auto query=preview.roi->GetQuery();Require(query.error==RoiError::None && query.query,RoiError::Unavailable,"Adaptive line query failed.");
    std::array<double,6> bounds{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
    for(const auto& point:snapped.front())for(unsigned k=0;k<8;++k){const auto p=Transform(matrix,{point[0]+((k&1)?brush.radius:-brush.radius),point[1]+((k&2)?brush.radius:-brush.radius),brush.depth[(k&4)?1:0]});
        for(int a=0;a<3;++a){bounds[a*2]=std::min(bounds[a*2],p[a]);bounds[a*2+1]=std::max(bounds[a*2+1],p[a]);}}
    Cells cells;
    // 行复用成立的结构条件：无 validity 孔洞、索引往返可证、网格轴对齐，
    // 且局部 Z 与源 X/Y 解耦（m2=m6=m8=m9=0、m10!=0）。此时 Brush 的
    // XY 判定与 Z 无关，深度只约束局部 Z；X 行只需判定一次，再沿合法
    // 深度复用同一组闭区间。也覆盖任意的 XY 旋转/剪切与平移，不以规模门控。
    const bool rowReusable=!image.GetValidityMask() && GetVoxelIndexRoundTrip(grid)
        && grid.direction==std::array<double,9>{1,0,0,0,1,0,0,0,1}
        && matrix[2]==0 && matrix[6]==0 && matrix[8]==0 && matrix[9]==0 && matrix[10]!=0;
    if(rowReusable){
        const auto range=GetCellExtent(grid,bounds);if(!range)return GetVoxelDefinition(request.source,cells);
        const auto& extent=*range;std::vector<std::int64_t> depths;
        for(std::int64_t z=extent[4];z<=extent[5];++z){
            CheckCancel(request);const auto local=Transform(localInverse,GetPoint(grid,{extent[0],extent[2],z}));
            if(local[2]>=brush.depth[0] && local[2]<=brush.depth[1])depths.push_back(z);
        }
        if(depths.empty())return GetVoxelDefinition(request.source,cells);
        for(std::int64_t y=extent[2];y<=extent[3];++y){
            CheckCancel(request);Cells::Runs runs;std::optional<std::int64_t> first;
            for(std::int64_t x=extent[0];x<=extent[1];++x){
                if(!((x-extent[0])%1024))CheckCancel(request);
                const bool selected=query.query->GetContains(GetPoint(grid,{x,y,depths.front()}));
                if(selected){if(!first)first=x;}
                else if(first){runs.push_back({*first,x-1});first.reset();}
            }
            if(first)runs.push_back({*first,extent[1]});
            for(const auto z:depths){CheckCancel(request);for(const auto& run:runs)cells.InsertRun({run.first,y,z},run.second);}
        }
    }else{
        // 非行复用：Brush 谓词是“局部深度带 ∩ 到折线距离 ≤ 半径”。用该几何做
        // 8^3 块的保守剔除——只有整块都在膨胀后的胶囊外才跳过；候选块仍用原
        // Query 逐体素判定，故输出与原逐体素扫描逐位一致。块剔除只跳过必然
        // 非成员的体素，不改变任何取等/边界语义。
        const auto range=GetCellExtent(grid,bounds);
        if(range){
            const auto& extent=*range;
            constexpr std::int64_t blockSize=8;
            const auto countFor=[&](int axis){return std::size_t((extent[axis*2+1]-extent[axis*2]+blockSize)/blockSize);};
            const std::size_t bxCount=countFor(0),byCount=countFor(1),bzCount=countFor(2);
            const std::size_t blockCount=bxCount*byCount*bzCount;
            std::vector<Cells> blocks(blockCount);
            std::vector<RoiQueryResult> queries(GetParallelWorkers(16));
            const double radius=brush.radius;
            // 块剔除的外扩量按矩阵条件数与块内局部坐标量级放大，覆盖两次
            // 求逆/仿射坐标的舍入差异；条件数越大越保守（只会少剪枝）。
            double normMatrix=0,normInverse=0;
            for(int r=0;r<3;++r){double row=0,rowInverse=0;
                for(int c=0;c<3;++c){row+=std::abs(matrix[r*4+c]);rowInverse+=std::abs(localInverse[r*4+c]);}
                normMatrix=std::max(normMatrix,row);normInverse=std::max(normInverse,rowInverse);}
            const double conditioning=std::max(1.0,normMatrix*normInverse);
            const auto& path=snapped.front();
            // 折线各段的二维 AABB；单点路径按退化段处理，端点盘由段覆盖。
            std::vector<std::array<double,4>> segments;
            if(path.size()==1)segments.push_back({path.front()[0],path.front()[1],path.front()[0],path.front()[1]});
            else for(std::size_t k=0;k+1<path.size();++k)
                segments.push_back({std::min(path[k][0],path[k+1][0]),std::min(path[k][1],path[k+1][1]),
                    std::max(path[k][0],path[k+1][0]),std::max(path[k][1],path[k+1][1])});
            RunParallelIndexed(request,blockCount,16,[&](std::size_t index,const RoiOperationRequest&,std::size_t slot){
                const std::size_t bx=index%bxCount,by=(index/bxCount)%byCount,bz=index/(bxCount*byCount);
                const std::int64_t x0=extent[0]+std::int64_t(bx)*blockSize,y0=extent[2]+std::int64_t(by)*blockSize,z0=extent[4]+std::int64_t(bz)*blockSize;
                const std::int64_t x1=std::min<std::int64_t>(extent[1]+1,x0+blockSize),y1=std::min<std::int64_t>(extent[3]+1,y0+blockSize),z1=std::min<std::int64_t>(extent[5]+1,z0+blockSize);
                // 仿射像包含在八个角点的局部 AABB 内；外扩 margin 覆盖浮点舍入。
                double lx0=INFINITY,ly0=INFINITY,lz0=INFINITY,lx1=-INFINITY,ly1=-INFINITY,lz1=-INFINITY;
                double worldScale=0;
                for(unsigned c=0;c<8;++c){const Index corner{(c&1)?x1-1:x0,(c&2)?y1-1:y0,(c&4)?z1-1:z0};
                    const auto world=GetPoint(grid,corner);
                    for(int a=0;a<3;++a)worldScale=std::max(worldScale,std::abs(world[a]));
                    const auto local=Transform(localInverse,world);for(int a=0;a<3;++a)if(!std::isfinite(local[a]))return;
                    lx0=std::min(lx0,local[0]);lx1=std::max(lx1,local[0]);ly0=std::min(ly0,local[1]);ly1=std::max(ly1,local[1]);
                    lz0=std::min(lz0,local[2]);lz1=std::max(lz1,local[2]);}
                const double localScale=std::max({std::abs(lx0),std::abs(lx1),std::abs(ly0),std::abs(ly1),std::abs(lz0),std::abs(lz1)});
                // 外扩量 = 旧 1e-3 下限 + 条件数/局部尺度项 + 源坐标绝对量级项
                // （局部坐标的绝对舍入 ≈ eps·||M^{-1}||·|world|）；各项之和只增不减，
                // 因此坐标远离原点时也不会比旧 1e-3 更激进地剪枝。
                const double epsilon=std::numeric_limits<double>::epsilon();
                const double margin=1e-3+1e-12*conditioning*conditioning*(1.0+localScale)
                    +16.0*epsilon*normInverse*(1.0+worldScale);
                if(lz1<brush.depth[0]-margin || lz0>brush.depth[1]+margin)return;
                double nearest=INFINITY;
                for(const auto& segment:segments){
                    const double dx=std::max({segment[0]-lx1,lx0-segment[2],0.0});
                    const double dy=std::max({segment[1]-ly1,ly0-segment[3],0.0});
                    nearest=std::min(nearest,std::hypot(dx,dy));
                    if(nearest<=radius+margin)break;
                }
                if(!(nearest<=radius+margin))return;
                auto& prepared=queries[slot];
                if(!prepared.query){auto result=preview.roi->GetQuery();
                    Require(result.error==RoiError::None && result.query,result.error==RoiError::None?RoiError::Unavailable:result.error,"Adaptive line query failed.");prepared=std::move(result);}
                Cells local;
                for(std::int64_t y=y0;y<y1;++y)for(std::int64_t z=z0;z<z1;++z){
                    std::int64_t runFirst=1,runLast=0;
                    for(std::int64_t x=x0;x<x1;++x){
                        const Index index{x,y,z};
                        if(!GetValidCell(image,index))continue;
                        if(!prepared.query->GetContains(GetPoint(grid,index))){
                            if(runLast>=runFirst)local.InsertRun({runFirst,y,z},runLast);
                            runFirst=1;runLast=0;continue;}
                        if(runLast+1==x)runLast=x;else{if(runLast>=runFirst)local.InsertRun({runFirst,y,z},runLast);runFirst=x;runLast=x;}
                    }
                    if(runLast>=runFirst)local.InsertRun({runFirst,y,z},runLast);
                }
                blocks[index]=std::move(local);
            });
            for(auto& local:blocks)for(const auto& row:local.GetRows())for(const auto& run:row.second)cells.InsertRun({run.first,row.first[0],row.first[1]},run.second);
        }
    }
    return GetVoxelDefinition(request.source,cells);
}
// 按首次到达的行计算静态 Free 掩码，固定 1024 格批次；不扫描未到达行。
// 行内最大 X 段一次消费，种子无条件加入掩码。消费顺序不参与判据，
// 最终仍交给 Cells/GetVoxelDefinition 规范化为同一 label-1 run 列表。
Cells GetCrackSpanGrowth(const ImageGrid3DPayload& image,const Cells& seeds,
    const std::array<int,6>& extent,RoiConnectivity connectivity,long double seedMean,long double range,
    double quality,const std::function<long double(const Index&)>& gray,const RoiOperationRequest& request){
    struct Row final {
        Cells::Runs runs;std::vector<std::size_t> next;
        std::size_t Find(std::size_t at){auto root=at;while(next[root]!=root)root=next[root];
            while(next[at]!=at){const auto after=next[at];next[at]=root;at=after;}return root;}
    };
    // 行号索引的 O(1) 平表；只为到达行分配 Row。行宽/行高来自 ROI 限位盒，
    // 与体素数无关；int32 extent 下乘积 < 2^62，size_t 不溢出，无规模分支。
    const std::size_t rowWidth=std::size_t(std::int64_t(extent[3])-extent[2]+1);
    const std::size_t rowHeight=std::size_t(std::int64_t(extent[5])-extent[4]+1);
    std::vector<std::unique_ptr<Row>> rows(rowWidth*rowHeight);
    const auto mask=image.GetValidityMask();const auto& grid=image.GetGeometry();
    const auto getRow=[&](const std::array<std::int64_t,2>& key)->Row& {
        auto& slot=rows[std::size_t(std::int64_t(key[0])-extent[2])+rowWidth*std::size_t(std::int64_t(key[1])-extent[4])];
        if(slot)return *slot;
        slot=std::make_unique<Row>();auto& row=*slot;
        CheckCancel(request);const auto& forced=seeds.GetRow(key);std::size_t seed=0;
        std::optional<std::int64_t> start;
        std::array<long double,1024> values{};std::array<unsigned char,1024> valid{},selected{};
        for(std::int64_t first=extent[0];first<=extent[1];first+=1024){
            CheckCancel(request);const auto count=std::size_t(std::min<std::int64_t>(1024,std::int64_t(extent[1])-first+1));
            const auto offset=GetOffset(grid,{first,key[0],key[1]});
            for(std::size_t k=0;k<count;++k){valid[k]=!mask || (*mask)[offset+k]!=0;
                values[k]=valid[k]?gray({first+std::int64_t(k),key[0],key[1]}):0.L;}
            // 无循环间依赖的连续数组判据，保留原先的浮点运算次序。
            for(std::size_t k=0;k<count;++k)selected[k]=valid[k] &&
                std::max(0.L,range>0?(values[k]-seedMean)/range:0.L)+(1-1.)<=quality;
            for(std::size_t k=0;k<count;++k){const auto x=first+std::int64_t(k);
                while(seed<forced.size() && forced[seed].second<x)++seed;
                const bool chosen=selected[k] || (seed<forced.size() && forced[seed].first<=x);
                if(chosen){if(!start)start=x;}else if(start){row.runs.push_back({*start,x-1});start.reset();}}
        }
        if(start)row.runs.push_back({*start,extent[1]});
        row.next.resize(row.runs.size()+1);std::iota(row.next.begin(),row.next.end(),std::size_t{0});return row;
    };
    const auto take=[&](const std::array<std::int64_t,2>& key,std::int64_t low,std::int64_t high)->std::optional<Cells::Span>{
        if(key[0]<extent[2] || key[0]>extent[3] || key[1]<extent[4] || key[1]>extent[5])return {};
        auto& row=getRow(key);const auto first=std::lower_bound(row.runs.begin(),row.runs.end(),low,[](const auto& run,std::int64_t x){return run.second<x;});
        const auto index=row.Find(std::size_t(first-row.runs.begin()));if(index==row.runs.size() || row.runs[index].first>high)return {};
        const auto run=row.runs[index];row.next[index]=row.Find(index+1);return Cells::Span{{run.first,key[0],key[1]},run.second};
    };
    Cells result;std::deque<Cells::Span> queue;std::vector<Cells::Runs> pending(rowWidth*rowHeight);std::vector<std::size_t> touched;
    const auto append=[&](const Cells::Span& span){const auto rowIndex=std::size_t(std::int64_t(span.first[1])-extent[2])+rowWidth*std::size_t(std::int64_t(span.first[2])-extent[4]);auto& runs=pending[rowIndex];if(runs.empty())touched.push_back(rowIndex);runs.push_back({span.first[0],span.last});queue.push_back(span);};
    for(const auto& row:seeds.GetRows())for(const auto& seed:row.second){
        CheckCancel(request);while(const auto span=take(row.first,seed.first,seed.second))append(*span);
    }
    while(!queue.empty()){
        CheckCancel(request);const auto span=queue.front();queue.pop_front();
        for(int z=-1;z<=1;++z)for(int y=-1;y<=1;++y){
            if((!y && !z) || (connectivity==RoiConnectivity::Faces && std::abs(y)+std::abs(z)!=1))continue;
            const auto near=Add(span.first,{0,y,z});const int margin=connectivity==RoiConnectivity::Full?1:0;
            while(const auto joined=take({near[1],near[2]},span.first[0]-margin,span.last+margin))append(*joined);
        }
    }
    for(const auto rowIndex:touched){
        auto& runs=pending[rowIndex];
        std::sort(runs.begin(),runs.end(),[](const auto& a,const auto& b){return a.first<b.first;});
        std::size_t w=0;
        for(std::size_t i=0;i<runs.size();++i){if(w && runs[i].first<=runs[w-1].second+1)runs[w-1].second=std::max(runs[w-1].second,runs[i].second);else runs[w++]=runs[i];}
        runs.resize(w);
        const auto y=std::int64_t(extent[2])+std::int64_t(rowIndex%rowWidth);
        const auto z=std::int64_t(extent[4])+std::int64_t(rowIndex/rowWidth);
        result.AdoptRow({y,z},std::move(runs));
    }
    CheckCancel(request);return result;
}
Cells GetCrackGrowth(const DataGraphSnapshot& graph,const ImageGrid3DPayload& image,const RoiReadSnapshot& input,
    const RoiThresholdParams& params,const RoiOperationRequest& request){
    const auto& p=*params.crack;const auto& grid=image.GetGeometry();
    Require(p.type==RoiCrackType::Free || p.type==RoiCrackType::Planar || p.type==RoiCrackType::Linear,RoiError::InvalidRequest,"Invalid crack type.");
    Require(std::isfinite(p.qualityThreshold) && p.qualityThreshold>=0 && p.qualityThreshold<=1,RoiError::InvalidRequest,"Crack quality must be in [0,1].");
    const auto inverse=Invert(GetSourceMatrix(grid));
    auto seedRead=p.seedRoi?GetRead(graph,*p.seedRoi,request.source):input;
    // 显式 indexBounds（含整卷）优先；未给出时只扫描 target/seed 的包围盒。
    // 两者都没有时保持整卷，与原先行为一致。
    std::array<int,6> extent=grid.extent;
    if(p.indexBounds)extent=*p.indexBounds;
    else{
        std::array<double,6> combined{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};bool any=false;
        const std::array<RoiReadSnapshot,2> reads{input,seedRead};
        for(const auto& read:reads)if(read){const auto bounds=read->GetBounds();
            if(bounds[0]>bounds[1] || bounds[2]>bounds[3] || bounds[4]>bounds[5])continue;
            for(int a=0;a<3;++a){combined[a*2]=std::min(combined[a*2],bounds[a*2]);combined[a*2+1]=std::max(combined[a*2+1],bounds[a*2+1]);}any=true;}
        if(any){const auto box=GetCellExtent(grid,std::optional<std::array<double,6>>(combined));if(box)extent=*box;}
    }
    for(int a=0;a<3;++a)Require(extent[a*2]<=extent[a*2+1] && extent[a*2]>=grid.extent[a*2] && extent[a*2+1]<=grid.extent[a*2+1],RoiError::InvalidRequest,"Crack bounds exceed the source.");
    const auto allowed=[&](const Index& i){for(int a=0;a<3;++a)if(i[a]<extent[a*2] || i[a]>extent[a*2+1])return false;return GetValidCell(image,i);};
    Cells grown;
    const bool automaticDomain=seedRead && !request.target && !p.seedRoi && seedRead->GetDefinition().nodes.size()==1 && seedRead->GetDefinition().nodes.front().kind==RoiNodeKind::SourceDomain;
    if(seedRead && !automaticDomain){const auto seeds=GetCells(image,seedRead,request);std::size_t visited=0;for(const auto& i:seeds){if(!(visited++%1024))CheckCancel(request);if(allowed(i))grown.insert(i);}}
    for(const auto& seed:params.seeds){const auto point=Transform(inverse,seed);Index i{};
        for(int a=0;a<3;++a){const auto value=std::floor(point[a]+.5);Require(std::isfinite(value) && value>=INT_MIN && value<=INT_MAX,RoiError::InvalidGeometry,"Invalid crack seed.");i[a]=static_cast<std::int64_t>(value);}
        Require(allowed(i),RoiError::InvalidRequest,"Crack seed is outside the limiting box.");grown.insert(i);}
    Require(!grown.empty(),RoiError::MissingInput,"Crack segmentation needs an explicit seed area or point.");
    std::function<long double(const Index&)> gray;long double minimum=INFINITY,maximum=-INFINITY;
    GetGrayRange(image,request,gray,minimum,maximum,"Crack data have undefined gray values.");
    const long double range=maximum-minimum;Require(std::isfinite(range),RoiError::InvalidGeometry,"Crack gray range overflows.");
    long double seedMean=0;std::size_t count=0;std::deque<Index> queue;for(const auto& i:grown){if(!(count%1024))CheckCancel(request);++count;seedMean+=(gray(i)-seedMean)/count;if(p.type!=RoiCrackType::Free)queue.push_back(i);}
    if(p.type==RoiCrackType::Free)return GetCrackSpanGrowth(image,grown,extent,params.connectivity,seedMean,range,p.qualityThreshold,gray,request);
    // ---- 流式 z 切片 CCL（非 Free）：共享三片盒和窗口 + 按行并行 + 逐片 CCL ----
    // 只保留当前 z 需要的三片盒与一个谓词切片；不再保存全卷谓词数组。
    const bool fullConn=params.connectivity==RoiConnectivity::Full;
    const auto& gd=grid.dimensions;const std::size_t gx=std::size_t(gd[0]),gy=std::size_t(gd[1]);
    const auto ex0=grid.extent[0],ey0=grid.extent[2];
    struct SymEig { static std::array<double,3> Values(double a11,double a22,double a33,double a12,double a13,double a23){
        const double p1=a12*a12+a13*a13+a23*a23;std::array<double,3> e{};
        if(p1==0.0){e[0]=a11;e[1]=a22;e[2]=a33;}
        else{const double q=(a11+a22+a33)/3.0;const double p2=(a11-q)*(a11-q)+(a22-q)*(a22-q)+(a33-q)*(a33-q)+2.0*p1;
            const double pw=std::sqrt(p2/6.0);const double b11=(a11-q)/pw,b22=(a22-q)/pw,b33=(a33-q)/pw,b12=a12/pw,b13=a13/pw,b23=a23/pw;
            const double r=(b11*(b22*b33-b23*b23)-b12*(b12*b33-b23*b13)+b13*(b12*b23-b22*b13))/2.0;
            const double phi=std::acos(std::clamp(r,-1.0,1.0))/3.0;
            e[2]=q+2.0*pw*std::cos(phi);e[0]=q+2.0*pw*std::cos(phi+2.0*3.14159265358979323846/3.0);e[1]=3.0*q-e[0]-e[2];}
        for(auto& v:e)v=std::max(0.0,v);std::sort(e.begin(),e.end());return e;}};
    const auto idx2=[&](std::size_t x,std::size_t y){return x+gx*y;};
    const std::int64_t zFirst=extent[4],zLast=extent[5];const std::size_t nz=std::size_t(zLast-zFirst+1);
    // 默认扫描范围就是 extent；下面所有循环按索引区间裁剪，避免整卷空转。
    // 梯度/盒和需要 1 格外扩的 halo，箱内结果与整卷扫描逐位相同。
    const std::size_t xFirst=std::size_t(extent[0]-ex0),xLast=std::size_t(extent[1]-ex0);
    const std::size_t yFirst=std::size_t(extent[2]-ey0),yLast=std::size_t(extent[3]-ey0);
    const std::size_t gx0=xFirst?xFirst-1:0,gx1=std::min(xLast+1,gx-1);
    const std::size_t gy0=yFirst?yFirst-1:0,gy1=std::min(yLast+1,gy-1);
    const std::size_t sliceSize=gx*gy,boxWords=6*sliceSize;
    const std::size_t workers=GetParallelWorkers(12);
    std::atomic<int> planarFailure{0};std::atomic<bool> planarStop{false};std::atomic<std::size_t> planarFinished{0};
    const auto recordPlanarFailure=[&](RoiError error){int expected=0;planarFailure.compare_exchange_strong(expected,int(error));planarStop.store(true,std::memory_order_relaxed);};
    // 行区间并行；异常只记录错误码，由主线程统一抛出。工作线程按行检查 stop，
    // 主线程在等待工作时轮询取消回调，缩短取消/截止响应。
    const auto parallelRows=[&](const std::function<void(std::size_t,std::size_t)>& body){
        if(planarFailure.load())return;
        if(workers<=1 || gy<2){try{body(0,gy);}catch(const Failure& e){recordPlanarFailure(e.error);}catch(const std::bad_alloc&){recordPlanarFailure(RoiError::TooLarge);}catch(...){recordPlanarFailure(RoiError::InvalidRequest);}return;}
        // 计数按“本次进入”的工作线程统计；planarFinished 必须每次重置，否则第二次
        // 起等待会因累计值达到期望而立即返回，主线程不再轮询取消/截止。
        planarFinished.store(0,std::memory_order_relaxed);
        std::vector<std::thread> pool;const std::size_t base=gy/workers,extra=gy%workers;
        for(std::size_t w=1;w<workers;++w){const std::size_t start=w*base+std::min(w,extra),end=start+base+(w<extra?1:0);if(start>=end)continue;
            if(InjectParallelThreadCreateFailure(4)){recordPlanarFailure(RoiError::InvalidRequest);break;}
            try{pool.emplace_back([&,start,end]{try{body(start,end);}catch(const Failure& e){recordPlanarFailure(e.error);}catch(const std::bad_alloc&){recordPlanarFailure(RoiError::TooLarge);}catch(...){recordPlanarFailure(RoiError::InvalidRequest);}planarFinished.fetch_add(1,std::memory_order_relaxed);});}
            catch(...){recordPlanarFailure(RoiError::InvalidRequest);}}
        const std::size_t mainEnd=base+(extra?1:0);
        try{body(0,mainEnd);}catch(const Failure& e){recordPlanarFailure(e.error);}catch(const std::bad_alloc&){recordPlanarFailure(RoiError::TooLarge);}catch(...){recordPlanarFailure(RoiError::InvalidRequest);}
        // 主线程在 parallelRows 中不自增计数，期望值就是实际创建的池线程数。
        const int cancelled=WaitWorkersWithCancel(pool,planarFinished,pool.size(),request,planarStop,planarFailure);
        for(auto& thread:pool)thread.join();
        if(cancelled)recordPlanarFailure(cancelled==1?RoiError::Cancelled:RoiError::DeadlineExceeded);
    };
    std::array<std::vector<double>,3> boxRing{std::vector<double>(boxWords),std::vector<double>(boxWords),std::vector<double>(boxWords)};
    const std::vector<double> zeroBox(boxWords,0.0);
    std::vector<double> xsum(boxWords),pred(sliceSize);
    const auto boxSlot=[&](std::int64_t z){return std::size_t((z-zFirst+1)%3);};
    const auto boxAt=[&](std::int64_t z)->const std::vector<double>&{return (z<zFirst-1 || z>zLast+1 || z<grid.extent[4] || z>grid.extent[5])?zeroBox:boxRing[boxSlot(z)];};
    const auto computeBox=[&](std::int64_t z,std::vector<double>& dst){
        // A：逐行算梯度、外积与 XY 的 X 向和。顺序与原 gradSlice/boxSlice 相同。
        parallelRows([&](std::size_t y0,std::size_t y1){
            std::vector<double> g(3*gx),pp(6*gx);
            for(std::size_t y=y0;y<y1;++y){if(y<gy0 || y>gy1)continue;if(planarStop.load(std::memory_order_relaxed))return;const auto row=idx2(0,y);
                for(std::size_t x=gx0;x<=gx1;++x){const Index i{std::int64_t(x)+ex0,std::int64_t(y)+ey0,z};
                    if(!GetValidCell(image,i)){g[3*x]=g[3*x+1]=g[3*x+2]=0;continue;}
                    const auto gg=GetGrayGradient(image,inverse,i);g[3*x]=gg[0];g[3*x+1]=gg[1];g[3*x+2]=gg[2];}
                for(std::size_t x=gx0;x<=gx1;++x){const double a=g[3*x],b=g[3*x+1],c=g[3*x+2];
                    pp[0*gx+x]=a*a;pp[1*gx+x]=a*b;pp[2*gx+x]=a*c;pp[3*gx+x]=b*b;pp[4*gx+x]=b*c;pp[5*gx+x]=c*c;}
                for(int comp=0;comp<6;++comp){const auto* P=pp.data()+std::size_t(comp)*gx;auto* Q=xsum.data()+std::size_t(comp)*sliceSize+row;
                    for(std::size_t x=xFirst;x<=xLast;++x){double v=P[x];if(x>0)v+=P[x-1];if(x+1<gx)v+=P[x+1];Q[x]=v;}}
            }
        });
        if(planarFailure.load())return;
        // B：Y 向和写入目标切片。
        parallelRows([&](std::size_t y0,std::size_t y1){
            for(std::size_t y=y0;y<y1;++y){if(y<yFirst || y>yLast)continue;if(planarStop.load(std::memory_order_relaxed))return;const auto row=idx2(0,y);
                for(int comp=0;comp<6;++comp){const auto* Q=xsum.data()+std::size_t(comp)*sliceSize;auto* D=dst.data()+std::size_t(comp)*sliceSize+row;
                    for(std::size_t x=xFirst;x<=xLast;++x){double v=Q[row+x];if(y>0)v+=Q[row-gx+x];if(y+1<gy)v+=Q[row+gx+x];D[x]=v;}}
            }
        });
    };
    const auto coherenceFast=[&](const std::vector<double>& bm,const std::vector<double>& b0,const std::vector<double>& bp,std::size_t x,std::size_t y){
        const auto t=idx2(x,y);
        double T[6];for(int c=0;c<6;++c)T[c]=b0[std::size_t(c)*sliceSize+t]+bm[std::size_t(c)*sliceSize+t]+bp[std::size_t(c)*sliceSize+t];
        const auto v=SymEig::Values(T[0],T[3],T[5],T[1],T[2],T[4]);
        if(v[2]==0)return 1.;return std::clamp(p.type==RoiCrackType::Planar?(v[2]-v[1])/v[2]:(v[1]-v[0])/v[2],0.,1.);};
    std::vector<Index> seedList;for(const auto& row:grown.GetRows())for(const auto& run:row.second)for(auto x=run.first;x<=run.second;++x)seedList.push_back({x,row.first[0],row.first[1]});
    const std::int64_t expand=fullConn?1:0;
    // ---- 阶段 A：逐 z 计算谓词并按行对齐打包（行内 64 位对齐，行与行不共享字） ----
    // 三片盒与窗口仍只保留当前 z；谓词位图整卷约占 volume/8 字节。
    const std::size_t rowWords=(gx+63)/64,sliceWords=rowWords*gy;
    std::vector<std::uint64_t> predBits(nz*sliceWords,0);
    if(nz)computeBox(zFirst,boxRing[boxSlot(zFirst)]);
    // 片间相干性用到 z±1 的盒和；只算到网格边界，箱内结果与整卷扫描相同。
    if(nz && zFirst>grid.extent[4])computeBox(zFirst-1,boxRing[boxSlot(zFirst-1)]);
    for(std::int64_t z=zFirst;z<=zLast;++z){
        CheckCancel(request);
        if(z+1<=grid.extent[5] && !planarFailure.load())computeBox(z+1,boxRing[boxSlot(z+1)]);
        if(planarFailure.load())break;
        std::fill(pred.begin(),pred.end(),0);
        const auto& bm=boxAt(z-1);const auto& b0=boxAt(z);const auto& bp=boxAt(z+1);
        auto* bits=predBits.data()+std::size_t(z-zFirst)*sliceWords;
        parallelRows([&](std::size_t y0,std::size_t y1){
            for(std::size_t y=y0;y<y1;++y){if(y<yFirst || y>yLast)continue;if(planarStop.load(std::memory_order_relaxed))return;for(std::size_t x=xFirst;x<=xLast;++x){
                const Index i{std::int64_t(x)+ex0,std::int64_t(y)+ey0,z};if(!allowed(i))continue;
                const auto coh=coherenceFast(bm,b0,bp,x,y);
                const auto cost=std::max(0.L,range>0?(gray(i)-seedMean)/range:0.L)+(1-coh);
                pred[idx2(x,y)]=cost<=p.qualityThreshold?1:0;}
                std::uint64_t* rowBits=bits+y*rowWords;
                for(std::size_t w=0;w<rowWords;++w){std::uint64_t value=0;const auto base=w*64;
                    for(std::size_t b=0;b<64;++b){const auto x=base+b;if(x<gx && pred[idx2(x,y)])value|=std::uint64_t(1)<<b;}
                    rowBits[w]=value;}
            }
        });
        if(planarFailure.load())break;
        for(const auto& s:seedList)if(s[2]==z){const auto x=std::size_t(s[0]-ex0),y=std::size_t(s[1]-ey0);
            bits[y*rowWords+(x>>6)]|=std::uint64_t(1)<<(x&63);}
    }
    if(planarFailure.load()){const auto code=static_cast<RoiError>(planarFailure.load());
        throw Failure{code,code==RoiError::Cancelled?"ROI operation cancelled.":code==RoiError::DeadlineExceeded?"ROI operation deadline exceeded.":code==RoiError::TooLarge?"ROI allocation failed.":"ROI crack segmentation failed."};}
    // ---- 阶段 B：按 z 分块并行 union-find；块内完全独立，块边界只跨一对相邻 z 片 ----
    // 输出集合只取决于连通关系（并查集可结合），块序与全局编号不影响结果。
    struct CrackRun final {std::int32_t z,y,first,last;std::uint32_t id;};
    struct CrackChunk final {
        std::int64_t z0=0,z1=-1;
        std::vector<CrackRun> runs;
        std::vector<std::vector<CrackRun>> firstRows,lastRows;
        std::vector<std::uint32_t> parent,globalRoot,seedIds;
    };
    const std::size_t cclChunks=std::min<std::size_t>(workers,std::max<std::size_t>(1,nz));
    std::vector<CrackChunk> chunks(cclChunks);
    {
        const std::size_t base=nz/cclChunks,extra=nz%cclChunks;std::size_t start=0;
        for(std::size_t c=0;c<cclChunks;++c){const auto count=base+(c<extra?1:0);
            chunks[c].z0=zFirst+static_cast<std::int64_t>(start);chunks[c].z1=chunks[c].z0+static_cast<std::int64_t>(count)-1;start+=count;}
    }
    std::atomic<std::uint64_t> totalRuns{0};
    const auto processChunk=[&](std::size_t index,const RoiOperationRequest& check,const std::atomic<bool>& stop){
        auto& chunk=chunks[index];
        std::vector<std::vector<CrackRun>> prevRows(gy),curRows(gy);
        const auto findRoot=[&](std::uint32_t v){auto r=v;while(chunk.parent[r]!=r)r=chunk.parent[r];
            while(chunk.parent[v]!=v){const auto next=chunk.parent[v];chunk.parent[v]=r;v=next;}return r;};
        const auto unite=[&](std::uint32_t a,std::uint32_t b){a=findRoot(a);b=findRoot(b);if(a!=b)chunk.parent[b]=a;};
        for(std::int64_t z=chunk.z0;z<=chunk.z1;++z){
            // 工作线程也按 z 片轮询共享停止标志（与 r16 的等待/取消口径一致，复核 F1）。
            if(stop.load(std::memory_order_relaxed))return;
            CheckCancel(check);
            const auto* bits=predBits.data()+std::size_t(z-zFirst)*sliceWords;
            for(auto& row:curRows)row.clear();
            for(std::size_t y=yFirst;y<=yLast;++y){
                const std::uint64_t* rowBits=bits+y*rowWords;
                const auto bitAt=[&](std::size_t x){return ((rowBits[x>>6]>>(x&63))&std::uint64_t(1))!=0;};
                std::size_t x=xFirst;
                while(x<=xLast){
                    if(!bitAt(x)){++x;continue;}
                    const std::size_t s0=x;while(x+1<=xLast && bitAt(x+1))++x;
                    // run id/并查集索引为 32 位：超出时显式失败，不能静默截断成重复 id。
                    Require(chunk.runs.size()<std::numeric_limits<std::uint32_t>::max(),RoiError::TooLarge,"Crack run count exceeds 32-bit indices.");
                    const std::uint32_t id=static_cast<std::uint32_t>(chunk.runs.size());
                    chunk.runs.push_back({static_cast<std::int32_t>(z),static_cast<std::int32_t>(y),
                        static_cast<std::int32_t>(std::int64_t(s0)+ex0),static_cast<std::int32_t>(std::int64_t(x)+ex0),id});
                    chunk.parent.push_back(id);
                    const auto rec=chunk.runs.back();
                    curRows[y].push_back(rec);
                    for(int dy:{-1,1}){const auto ny=std::int64_t(y)+dy;if(ny<0||ny>=std::int64_t(gy))continue;
                        for(const auto& o:curRows[std::size_t(ny)])if(o.first<=rec.last+expand&&rec.first<=o.last+expand)unite(id,o.id);}
                    if(fullConn){for(int dy:{-1,0,1}){const auto ny=std::int64_t(y)+dy;if(ny<0||ny>=std::int64_t(gy))continue;
                        for(const auto& o:prevRows[std::size_t(ny)])if(o.first<=rec.last+expand&&rec.first<=o.last+expand)unite(id,o.id);}}
                    else{for(const auto& o:prevRows[y])if(o.first<=rec.last&&rec.first<=o.last)unite(id,o.id);}
                    ++x;
                }
            }
            for(const auto& s:seedList)if(s[2]==z){const auto y=std::size_t(s[1]-ey0);for(const auto& r:curRows[y])if(r.first<=s[0]&&s[0]<=r.last)chunk.seedIds.push_back(r.id);}
            if(z==chunk.z0)chunk.firstRows=curRows;
            if(z==chunk.z1)chunk.lastRows=curRows;
            prevRows.swap(curRows);
        }
        // 全局 run 总数仍按 32 位拒绝（复核 F8）：块内局部 id 之外再核总量。
        const auto prior=totalRuns.fetch_add(chunk.runs.size(),std::memory_order_relaxed);
        if(prior+chunk.runs.size()>=std::numeric_limits<std::uint32_t>::max())
            throw Failure{RoiError::TooLarge,"Crack run count exceeds 32-bit indices."};
    };
    {
        std::atomic<std::size_t> nextChunk{0};std::atomic<bool> chunkStop{false};std::atomic<int> chunkFailure{0};std::atomic<std::size_t> chunkFinished{0};
        RoiOperationRequest threaded=request;threaded.getCancelled={};
        std::mutex chunkMessageMutex;std::string chunkMessage;
        const auto recordChunkFailure=[&](RoiError error,const char* message=nullptr){
            int expected=0;
            if(chunkFailure.compare_exchange_strong(expected,int(error)) && message){
                std::lock_guard<std::mutex> lock(chunkMessageMutex);chunkMessage=message;}
            chunkStop.store(true,std::memory_order_relaxed);};
        const auto worker=[&](bool mainThread){
            try{
                for(;;){
                    if(chunkStop.load(std::memory_order_relaxed))break;
                    const auto index=nextChunk.fetch_add(1,std::memory_order_relaxed);if(index>=chunks.size())break;
                    if(mainThread)CheckCancel(request);
                    else if(std::chrono::steady_clock::now()>=threaded.deadline)throw Failure{RoiError::DeadlineExceeded,"ROI operation deadline exceeded."};
                    processChunk(index,mainThread?request:threaded,chunkStop);
                }
            }catch(const Failure& e){recordChunkFailure(e.error,e.message);}
            catch(const std::bad_alloc&){recordChunkFailure(RoiError::TooLarge);}
            catch(...){recordChunkFailure(RoiError::InvalidRequest);}
            chunkFinished.fetch_add(1,std::memory_order_relaxed);
        };
        std::vector<std::thread> pool;pool.reserve(cclChunks>0?cclChunks-1:0);
        for(std::size_t w=1;w<cclChunks;++w){
            if(InjectParallelThreadCreateFailure(5)){recordChunkFailure(RoiError::InvalidRequest);break;}
            try{pool.emplace_back(worker,false);}catch(...){recordChunkFailure(RoiError::InvalidRequest);break;}}
        worker(true);
        const int chunkCancelled=WaitWorkersWithCancel(pool,chunkFinished,pool.size()+1,request,chunkStop,chunkFailure);
        for(auto& thread:pool)thread.join();
        if(chunkCancelled){int expected=0;chunkFailure.compare_exchange_strong(expected,chunkCancelled==1?int(RoiError::Cancelled):int(RoiError::DeadlineExceeded));}
        if(chunkFailure.load()){const auto code=static_cast<RoiError>(chunkFailure.load());
            std::string message;
            {std::lock_guard<std::mutex> lock(chunkMessageMutex);message=chunkMessage;}
            throw Failure{code,code==RoiError::Cancelled?"ROI operation cancelled.":code==RoiError::DeadlineExceeded?"ROI operation deadline exceeded.":code==RoiError::TooLarge?"ROI allocation failed.":(message.empty()?"ROI crack segmentation failed.":message.c_str())};}
    }
    Require(totalRuns.load(std::memory_order_relaxed)<std::numeric_limits<std::uint32_t>::max(),RoiError::TooLarge,"Crack run count exceeds 32-bit indices.");
    // 块内根 → 全局连通分量编号（按块序、run 序确定，保证可复现）。
    std::vector<std::uint32_t> globalParent;
    {
        std::size_t totalComponents=0;
        for(auto& chunk:chunks){
            CheckCancel(request);
            const auto count=chunk.runs.size();chunk.globalRoot.assign(count,0);
            std::vector<std::uint32_t> localToGlobal(count,std::numeric_limits<std::uint32_t>::max());
            for(std::size_t i=0;i<count;++i){
                if(!(i&0xFFFFF))CheckCancel(request);
                auto root=static_cast<std::uint32_t>(i);while(chunk.parent[root]!=root)root=chunk.parent[root];
                auto v=static_cast<std::uint32_t>(i);while(chunk.parent[v]!=v){const auto next=chunk.parent[v];chunk.parent[v]=root;v=next;}
                if(localToGlobal[root]==std::numeric_limits<std::uint32_t>::max()){
                    Require(totalComponents<std::numeric_limits<std::uint32_t>::max(),RoiError::TooLarge,"Crack run count exceeds 32-bit indices.");
                    localToGlobal[root]=static_cast<std::uint32_t>(totalComponents++);}
                chunk.globalRoot[i]=localToGlobal[root];
            }
            chunk.parent.clear();chunk.parent.shrink_to_fit();
        }
        globalParent.resize(totalComponents);std::iota(globalParent.begin(),globalParent.end(),std::uint32_t(0));
    }
    const auto findGlobal=[&](std::uint32_t v){auto r=v;while(globalParent[r]!=r)r=globalParent[r];return r;};
    const auto uniteGlobal=[&](std::uint32_t a,std::uint32_t b){a=findGlobal(a);b=findGlobal(b);if(a!=b)globalParent[b]=a;};
    // 块边界：块 c 的首片与块 c-1 的末片按原相邻规则合并（逐行双指针，O(run)）。
    const auto joinBoundaryRows=[&](const std::vector<CrackRun>& left,const std::vector<CrackRun>& right,std::size_t leftChunk,std::size_t rightChunk){
        std::size_t i=0,j=0;
        while(i<left.size() && j<right.size()){
            if(left[i].first<=right[j].last+expand && right[j].first<=left[i].last+expand){
                uniteGlobal(chunks[leftChunk].globalRoot[left[i].id],chunks[rightChunk].globalRoot[right[j].id]);
                if(left[i].last<right[j].last)++i;else ++j;
            }else if(left[i].last+expand<right[j].first)++i;
            else if(right[j].last+expand<left[i].first)++j;
            else ++j;
        }
    };
    for(std::size_t c=1;c<chunks.size();++c){
        CheckCancel(request);
        const auto& leftRows=chunks[c-1].lastRows;const auto& rightRows=chunks[c].firstRows;
        for(std::size_t y=0;y<gy;++y){
            if(y<rightRows.size())joinBoundaryRows(leftRows[y],rightRows[y],c-1,c);
            if(fullConn && y+1<gy && y+1<rightRows.size())joinBoundaryRows(leftRows[y],rightRows[y+1],c-1,c);
            if(fullConn && y>0 && y-1<rightRows.size())joinBoundaryRows(leftRows[y],rightRows[y-1],c-1,c);
        }
    }
    std::vector<std::uint32_t> seedRoots;std::vector<std::uint8_t> chosen(globalParent.size(),0);
    for(const auto& chunk:chunks)for(const auto id:chunk.seedIds)seedRoots.push_back(findGlobal(chunk.globalRoot[id]));
    std::sort(seedRoots.begin(),seedRoots.end());seedRoots.erase(std::unique(seedRoots.begin(),seedRoots.end()),seedRoots.end());
    for(std::size_t i=0;i<globalParent.size();++i){if(!(i&0xFFFFF))CheckCancel(request);globalParent[i]=findGlobal(static_cast<std::uint32_t>(i));}
    for(const auto root:seedRoots)chosen[globalParent[root]]=1;
    // ---- 输出：逐块按行拼接（run 已是极大区间，直接 AdoptRow），逐块释放 ----
    Cells result;
    for(auto& chunk:chunks){
        CheckCancel(request);
        Cells block;std::int64_t rowY=0,rowZ=0;bool hasRow=false;Cells::Runs rowRuns;
        for(std::size_t k=0;k<chunk.runs.size();++k){
            if(!(k&0xFFFFF))CheckCancel(request);
            const auto& r=chunk.runs[k];
            if(!chosen[globalParent[chunk.globalRoot[k]]])continue;
            const auto y=std::int64_t(r.y)+ey0;
            if(!hasRow || r.z!=rowZ || y!=rowY){if(hasRow)block.AdoptRow({rowY,rowZ},std::move(rowRuns));rowRuns.clear();rowY=y;rowZ=r.z;hasRow=true;}
            rowRuns.push_back({r.first,r.last});
        }
        if(hasRow)block.AdoptRow({rowY,rowZ},std::move(rowRuns));
        for(auto& row:std::move(block).ReleaseRows())result.AdoptRow(row.first,std::move(row.second));
        chunk.runs.clear();chunk.runs.shrink_to_fit();chunk.firstRows.clear();chunk.lastRows.clear();
    }
    grown=std::move(result);return grown;
}
// Exact order of squared binary64 norms. Input squares range from 2^-2148
// to <2^2048; three terms sum to <2^2050. In units of 2^-2148 this
// needs at most 4198 bits. 66x64=4224 stack bits leave 26 bits of headroom.
// TooLarge guards precede access and are unreachable for finite binary64 inputs;
// this is a code-path guarantee, not a branch exercised by a legal input.
int CompareRefinementGradientMagnitude(const Point& first,const Point& second){
    static_assert(sizeof(double)==sizeof(std::uint64_t) && std::numeric_limits<double>::is_iec559
        && std::numeric_limits<double>::digits==53 && std::numeric_limits<double>::max_exponent==1024,"Refinement order requires IEEE binary64.");
    const auto components=[](const Point& gradient){std::array<std::uint64_t,3> bits{};
        for(int a=0;a<3;++a){std::memcpy(&bits[a],&gradient[a],sizeof(double));bits[a]&=0x7fffffffffffffffULL;
            Require((bits[a]&0x7ff0000000000000ULL)!=0x7ff0000000000000ULL,RoiError::InvalidGeometry,"Refinement gradient is non-finite.");}
        std::sort(bits.begin(),bits.end());return bits;};
    const auto a=components(first),b=components(second);if(a==b)return 0;
    if(a[0]>=b[0] && a[1]>=b[1] && a[2]>=b[2])return 1;
    if(a[0]<=b[0] && a[1]<=b[1] && a[2]<=b[2])return -1;
    const auto squaredSum=[](const std::array<std::uint64_t,3>& values){std::array<std::uint64_t,66> words{};
        const auto add=[&](std::size_t word,std::uint64_t value){while(value){
            Require(word<words.size(),RoiError::TooLarge,"Refinement exact gradient order exceeds its binary64 bound.");
            const auto before=words[word];words[word]+=value;value=words[word]<before?1:0;++word;}};
        for(const auto bits:values){const auto exponent=int((bits>>52)&0x7ff);const auto mantissa=(bits&0x000fffffffffffffULL)|(exponent?0x0010000000000000ULL:0);
            if(!mantissa)continue;const int power=exponent?exponent-1075:-1074,shift=2*power+2148;
            Require(shift>=0 && shift<=4090,RoiError::TooLarge,"Refinement exact gradient exponent is out of range.");
            const std::uint64_t lower=mantissa&0xffffffffULL,upper=mantissa>>32,cross=lower*upper;
            auto low=lower*lower,high=upper*upper;const auto before=low;low+=cross<<33;high+=(cross>>31)+(low<before?1ULL:0ULL);
            const auto word=std::size_t(shift/64);const auto bit=unsigned(shift%64);
            add(word,low<<bit);if(bit)add(word+1,low>>(64-bit));add(word+1,high<<bit);if(bit)add(word+2,high>>(64-bit));}
        return words;};
    const auto left=squaredSum(a),right=squaredSum(b);
    for(std::size_t i=left.size();i>0;--i){if(left[i-1]!=right[i-1])return left[i-1]>right[i-1]?1:-1;}return 0;
}
Cells GetExposedMembers(const Cells& original,const RoiOperationRequest& request){
    Cells exposed;
    for(const auto& row:original.GetRows()){
        CheckCancel(request);const auto y=row.first[0],z=row.first[1];
        const std::array<const Cells::Runs*,4> adjacent{&original.GetRow({y-1,z}),&original.GetRow({y+1,z}),&original.GetRow({y,z-1}),&original.GetRow({y,z+1})};
        for(const auto& run:row.second){
            CheckCancel(request);exposed.InsertRun({run.first,y,z},run.first);exposed.InsertRun({run.second,y,z},run.second);
            for(const auto* neighbours:adjacent){
                auto next=std::lower_bound(neighbours->begin(),neighbours->end(),run.first,[](const auto& other,std::int64_t x){return other.second<x;});
                auto first=run.first;
                for(;next!=neighbours->end() && next->first<=run.second;++next){
                    if(first<next->first)exposed.InsertRun({first,y,z},std::min(run.second,next->first-1));
                    first=std::max(first,next->second+1);if(first>run.second)break;
                }
                if(first<=run.second)exposed.InsertRun({first,y,z},run.second);
            }
        }
    }
    return exposed;
}
// Operation-local storage only. The integer key is a bijection of valid grid
// indices, ordered x/y/z exactly like Index; it contains no adjustment priority.
// Updates retain the original face/candidate sequence, including first-wins ties.
template<class Value> class RefinementAdjustments final {
public:
    explicit RefinementAdjustments(const GridGeometry3D& grid):extent(grid.extent){
        for(int a=0;a<3;++a){assert(extent[a*2+1]>=extent[a*2]);
            dimensions[a]=std::uint64_t(std::int64_t(extent[a*2+1])-extent[a*2]+1);}
        const auto limit=std::numeric_limits<std::uint64_t>::max();
        // GetGridVoxelCount has already validated every image used here: its
        // voxel count fits size_t (<= uint64_t). Unreachable defensive assertion,
        // not a runtime route or a workload limit.
        static_assert(sizeof(std::size_t)<=sizeof(std::uint64_t));
        assert(dimensions[0]<=limit/dimensions[1] && dimensions[0]*dimensions[1]<=limit/dimensions[2]);
        (void)limit;slots.assign(16,0); // Geometric growth, no key-count cap.
    }
    bool GetHashed()const{return true;}
    std::size_t GetRehashes()const{return rehashes;}
    std::size_t GetReservedBytes()const{return slots.capacity()*sizeof(std::size_t)+entries.capacity()*sizeof(Entry);}
    std::size_t size()const{return entries.size();}
    Value* Find(const Index& index){
        const auto key=Encode(index),slot=FindSlot(key);return slots[slot]?&entries[slots[slot]-1].second:nullptr;
    }
    Value& operator[](const Index& index){
        const auto key=Encode(index);auto slot=FindSlot(key);
        if(slots[slot])return entries[slots[slot]-1].second;
        if(entries.size()+1>=slots.size()-slots.size()/3){
            Require(slots.size()<=slots.max_size()/2,RoiError::TooLarge,"Refinement hash capacity overflows.");
            slots.assign(slots.size()*2,0);++rehashes;
            for(std::size_t n=0;n<entries.size();++n)slots[FindSlot(entries[n].first)]=n+1;
            slot=FindSlot(key);
        }
        entries.push_back({key,{}});slots[slot]=entries.size();return entries.back().second;
    }
    template<class F> void ForEachOrdered(F&& apply){
        // No lookup follows this seal: sorting entries invalidates slot indices.
        std::sort(entries.begin(),entries.end(),[](const Entry& a,const Entry& b){return a.first<b.first;});
        for(const auto& item:entries)apply(Decode(item.first),item.second);
    }
private:
    using Entry=std::pair<std::uint64_t,Value>;
    std::uint64_t Encode(const Index& index)const{
        return std::uint64_t(index[2]-extent[4])+dimensions[2]*(std::uint64_t(index[1]-extent[2])+dimensions[1]*std::uint64_t(index[0]-extent[0]));
    }
    Index Decode(std::uint64_t key)const{
        Index index{};index[2]=std::int64_t(key%dimensions[2])+extent[4];key/=dimensions[2];
        index[1]=std::int64_t(key%dimensions[1])+extent[2];index[0]=std::int64_t(key/dimensions[1])+extent[0];return index;
    }
    std::size_t FindSlot(std::uint64_t key)const{
        auto hash=key;hash=(hash^(hash>>30))*0xbf58476d1ce4e5b9ULL;hash=(hash^(hash>>27))*0x94d049bb133111ebULL;hash^=hash>>31;
        auto slot=std::size_t(hash)&(slots.size()-1);
        while(slots[slot] && entries[slots[slot]-1].first!=key)slot=(slot+1)&(slots.size()-1);
        return slot;
    }
    std::array<int,6> extent{};std::array<std::uint64_t,3> dimensions{};
    std::size_t rehashes=0;std::vector<Entry> entries;std::vector<std::size_t> slots;
};
Cells GetRefinedCells(const ImageGrid3DPayload& image,const RoiReadSnapshot& input,
    const RoiRefinementParams& params,const RoiOperationRequest& request){
    Require(std::isfinite(params.searchDistanceMm) && params.searchDistanceMm>0 && std::isfinite(params.gradientThreshold) && params.gradientThreshold>=0,RoiError::InvalidRequest,"Invalid refinement controls.");
    const auto& grid=image.GetGeometry();const auto matrix=GetSourceMatrix(grid),inverse=Invert(matrix);
    auto original=GetCells(image,input,request);if(original.empty())return original;
    double sampleStep=INFINITY;std::array<std::int64_t,3> halo{};
    for(int a=0;a<3;++a){sampleStep=std::min(sampleStep,grid.spacing[a]*std::hypot(grid.direction[a],grid.direction[3+a],grid.direction[6+a])*.5);
        halo[a]=static_cast<std::int64_t>(std::min(double(grid.dimensions[a]),std::ceil(params.searchDistanceMm*std::hypot(inverse[a*4],inverse[a*4+1],inverse[a*4+2]))+1));}
    const double planned=std::max(1.,std::ceil(2*params.searchDistanceMm/sampleStep));
    Require(std::isfinite(planned) && planned<double(std::numeric_limits<std::size_t>::max()),RoiError::TooLarge,"Refinement search overflows.");
    const auto steps=static_cast<std::size_t>(planned);
    struct Adjustment {double distance=0,displacement=0;Point edgeGradient{};};
    std::size_t visited=0;
    // The six-neighbour exposure identity holds for every run length.
    // Preserve the original y/z/x member and axis/sign face order for all inputs.
    const auto exposed=GetExposedMembers(original,request);const Cells* candidates=&exposed;
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
    ++refineSurfaceTargets;
    refineOriginalMembers=original.size();refineSurfaceMembers=candidates->size();
#endif
    RefinementAdjustments<Adjustment> adjustments(grid);
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
    if(adjustments.GetHashed())++refineHashTargets;else ++refineTreeTargets;
#endif
    // 大搜索距离时原实现的“每个面扫 halo^3”不可行，改用 BVH 最近面片；
    // 小距离保留原算法与逐位行为。阈值按 halo 估计，不改语义参数。
    bool useBvh=std::max({halo[0],halo[1],halo[2]})>12;
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
    if(refineForceScan.load(std::memory_order_relaxed))useBvh=false;
#endif
    if(useBvh){
    // 面片只存 32 位体素坐标与位移；物理梯度与 faces 同下标另存，仅在并列时读取。
    struct Face final {std::int32_t x=0,y=0,z=0;double displacement=0;std::int8_t axis=0;std::int8_t sign=1;};
    std::vector<Face> faces;faces.reserve(candidates->size()*2);
    for(const auto& i:*candidates)for(int axis=0;axis<3;++axis)for(int sign:{-1,1}){
        Index outside=i;outside[axis]+=sign;if(original.count(outside))continue;
        faces.push_back({static_cast<std::int32_t>(i[0]),static_cast<std::int32_t>(i[1]),static_cast<std::int32_t>(i[2]),0,static_cast<std::int8_t>(axis),static_cast<std::int8_t>(sign)});
    }
    if(faces.empty())return original;
    std::vector<Point> faceGradients(faces.size());
    // 阶段 1：每个暴露面对法向灰度梯度峰，运算与原实现相同；按面并行。
    {
        const auto& gridRef=grid;const auto& matrixRef=matrix;const auto& inverseRef=inverse;
        const double searchDistance=params.searchDistanceMm;const double threshold=params.gradientThreshold;
        std::atomic<std::size_t> nextFace{0};std::atomic<int> phaseFailure{0};std::atomic<bool> phaseStop{false};std::atomic<std::size_t> phaseFinished{0};
        RoiOperationRequest threaded=request;threaded.getCancelled={};
        const std::size_t phaseWorkers=GetParallelWorkers(12);
        const auto work=[&](bool mainThread){
            try{
                for(;;){
                    if(phaseFailure.load(std::memory_order_relaxed) || phaseStop.load(std::memory_order_relaxed))break;
                    const auto k=nextFace.fetch_add(1,std::memory_order_relaxed);if(k>=faces.size())break;
                    if(mainThread)CheckCancel(request);
                    else if(std::chrono::steady_clock::now()>=threaded.deadline)throw Failure{RoiError::DeadlineExceeded,"ROI operation deadline exceeded."};
                    auto& face=faces[k];const Index i{face.x,face.y,face.z};const int axis=face.axis,sign=face.sign;
                    Point patch{double(i[0]),double(i[1]),double(i[2])};patch[axis]=std::clamp(patch[axis]+sign*.5,double(gridRef.extent[axis*2]),double(gridRef.extent[axis*2+1]));
                    const auto origin=Transform(matrixRef,patch);Point normal{};for(int a=0;a<3;++a)normal[a]=sign*inverseRef[axis*4+a];
                    const double length=std::hypot(normal[0],normal[1],normal[2]);Require(std::isfinite(length) && length>0,RoiError::InvalidGeometry,"Refinement normal is unavailable.");for(auto& value:normal)value/=length;
                    double best=0,displacement=0;Point edgeGradient{};
                    // 采样步长是体素的一半，相邻采样常落在同一体素；复用该体素的
                    // 梯度与强度（同体素同值），只重算随采样点变化的距离。
                    Index cachedSample{};Point cachedGradient{};double cachedStrength=0;bool haveCached=false;
                    for(std::size_t step=0;step<=steps;++step){
                        const double t=-searchDistance+2*searchDistance*double(step)/double(steps);Point point=origin;
                        for(int a=0;a<3;++a)point[a]+=normal[a]*t;const auto index=Transform(inverseRef,point);Index sample{};bool valid=true;
                        for(int a=0;a<3;++a){const auto value=std::floor(index[a]+.5);if(!std::isfinite(value) || value<gridRef.extent[a*2] || value>gridRef.extent[a*2+1]){valid=false;break;}sample[a]=static_cast<std::int64_t>(value);}
                        if(!valid || !GetValidCell(image,sample)){haveCached=false;continue;}
                        // 与基线（逐面扫描）同序：先做搜索距离过滤，再求梯度；
                        // 带外样本的非有限灰度/梯度不参与报错。
                        const auto sampled=GetPoint(gridRef,sample);const double distance=Dot(Subtract(sampled,origin),normal);if(std::abs(distance)>searchDistance)continue;
                        const bool reused=haveCached && sample==cachedSample;
                        if(!reused){cachedGradient=GetGrayGradient(image,inverseRef,sample);cachedStrength=std::abs(Dot(cachedGradient,normal));
                            Require(std::isfinite(cachedStrength),RoiError::InvalidGeometry,"Refinement normal gradient overflows.");
                            cachedSample=sample;haveCached=true;}
                        const double strength=cachedStrength;
                        if(!(strength>0) || strength<threshold || strength<best || (strength==best && std::abs(distance)>=std::abs(displacement)))continue;
                        best=strength;displacement=distance;edgeGradient=cachedGradient;
                    }
                    face.displacement=displacement;faceGradients[k]=edgeGradient;
                }
            }catch(const Failure& e){int expected=0;phaseFailure.compare_exchange_strong(expected,int(e.error));phaseStop.store(true,std::memory_order_relaxed);}
            catch(const std::bad_alloc&){int expected=0;phaseFailure.compare_exchange_strong(expected,int(RoiError::TooLarge));phaseStop.store(true,std::memory_order_relaxed);}
            catch(...){int expected=0;phaseFailure.compare_exchange_strong(expected,int(RoiError::InvalidRequest));phaseStop.store(true,std::memory_order_relaxed);}
            phaseFinished.fetch_add(1,std::memory_order_relaxed);
        };
        std::vector<std::thread> pool;pool.reserve(phaseWorkers>0?phaseWorkers-1:0);
        for(std::size_t w=1;w<phaseWorkers;++w){
            if(InjectParallelThreadCreateFailure(1)){int expected=0;phaseFailure.compare_exchange_strong(expected,int(RoiError::InvalidRequest));break;}
            try{pool.emplace_back(work,false);}catch(...){int expected=0;phaseFailure.compare_exchange_strong(expected,int(RoiError::InvalidRequest));break;}}
        work(true);
        const int phaseCancelled=WaitWorkersWithCancel(pool,phaseFinished,pool.size()+1,request,phaseStop,phaseFailure);
        for(auto& thread:pool)thread.join();
        if(phaseCancelled){int expected=0;phaseFailure.compare_exchange_strong(expected,phaseCancelled==1?int(RoiError::Cancelled):int(RoiError::DeadlineExceeded));}
        if(phaseFailure.load()){const auto code=static_cast<RoiError>(phaseFailure.load());
            throw Failure{code,code==RoiError::Cancelled?"ROI operation cancelled.":code==RoiError::DeadlineExceeded?"ROI operation deadline exceeded.":code==RoiError::TooLarge?"ROI allocation failed.":"ROI refinement failed."};}
    }
    // 阶段 2：4 叉 BVH（QBVH）+ float AABB（向外取整）+ 32 位索引。
    // 叶节点直接挂在父槽位；4 个子盒按轴优先布局一次 SIMD 比较，节点 128 B。
    struct Node final {
        float minimum[3][4],maximum[3][4];
        std::uint32_t child[4]{};std::uint32_t count[4]{};
    };
    const auto facePatch=[&](const Face& face,Point& patch,std::array<double,3>& low,std::array<double,3>& high){
        patch={double(face.x),double(face.y),double(face.z)};
        patch[face.axis]=std::clamp(patch[face.axis]+face.sign*.5,double(grid.extent[face.axis*2]),double(grid.extent[face.axis*2+1]));
        const std::array<std::int32_t,3> coords{face.x,face.y,face.z};
        for(int a=0;a<3;++a){low[a]=std::max(double(grid.extent[a*2]),double(coords[a])-.5);high[a]=std::min(double(grid.extent[a*2+1]),double(coords[a])+.5);}
    };
    Require(faces.size()<=std::numeric_limits<std::uint32_t>::max(),RoiError::TooLarge,"Refinement face count exceeds 32-bit BVH indices.");
    // 每个面片的世界包围盒只计算一次，存为向外取整的 float；
    // 父节点把子盒转为 float 时继续向外取整，保证剪枝仍是保守下界。
    std::vector<std::array<float,6>> faceBoxes(faces.size());
    RunParallelIndexed(request,faces.size(),16,[&](std::size_t fi,const RoiOperationRequest&,std::size_t){
        const auto& face=faces[fi];Point patch;std::array<double,3> low,high;facePatch(face,patch,low,high);
        std::array<double,6> bounds{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
        for(int a=0;a<3;++a)if(a==face.axis){low[a]=high[a]=patch[a];}
        for(unsigned c=0;c<8;++c){Point corner=patch;for(int a=0;a<3;++a)if(a!=face.axis)corner[a]=(c>>a&1)?high[a]:low[a];
            const auto world=Transform(matrix,corner);for(int a=0;a<3;++a){bounds[a*2]=std::min(bounds[a*2],world[a]);bounds[a*2+1]=std::max(bounds[a*2+1],world[a]);}}
        auto& stored=faceBoxes[fi];
        for(int a=0;a<3;++a){stored[a*2]=std::nextafterf(static_cast<float>(bounds[a*2]),-INFINITY);stored[a*2+1]=std::nextafterf(static_cast<float>(bounds[a*2+1]),INFINITY);}
    });
    // 基线对每个暴露面在其 halo 盒内的每个有效候选检查 (distance, displacement) 有限性；
    // BVH 的 best 剪枝只会检查被访问到的候选。先做一次 O(faces) 预检，仅对可疑面按基线
    // 的 halo 盒逐候选复核，从而在不关闭剪枝的前提下恢复基线的报错集合。
    {
        std::vector<std::uint32_t> suspectFaces;std::mutex suspectMutex;
        RunParallelIndexed(request,faces.size(),16,[&](std::size_t fi,const RoiOperationRequest&,std::size_t){
            const auto& face=faces[fi];Point patch;std::array<double,3> low,high;facePatch(face,patch,low,high);
            const auto world=Transform(matrix,patch);bool finite=std::isfinite(face.displacement);
            for(int a=0;a<3;++a)finite=finite && std::isfinite(world[a]) && std::isfinite(patch[a]);
            if(!finite){std::lock_guard<std::mutex> lock(suspectMutex);suspectFaces.push_back(static_cast<std::uint32_t>(fi));}
        });
        for(const auto fi:suspectFaces){
            CheckCancel(request);const auto& face=faces[fi];const Index i{face.x,face.y,face.z};const int axis=face.axis;
            const std::array<std::int32_t,3> coords{face.x,face.y,face.z};
            for(std::int64_t z=std::max<std::int64_t>(grid.extent[4],i[2]-halo[2]);z<=std::min<std::int64_t>(grid.extent[5],i[2]+halo[2]);++z)
            for(std::int64_t y=std::max<std::int64_t>(grid.extent[2],i[1]-halo[1]);y<=std::min<std::int64_t>(grid.extent[3],i[1]+halo[1]);++y)
            for(std::int64_t x=std::max<std::int64_t>(grid.extent[0],i[0]-halo[0]);x<=std::min<std::int64_t>(grid.extent[1],i[0]+halo[0]);++x){
                const Index candidate{x,y,z};if(!GetValidCell(image,candidate))continue;
                Point candidatePatch{double(face.x),double(face.y),double(face.z)};
                candidatePatch[axis]=std::clamp(candidatePatch[axis]+face.sign*.5,double(grid.extent[axis*2]),double(grid.extent[axis*2+1]));
                for(int a=0;a<3;++a)if(a!=axis)candidatePatch[a]=std::clamp(double(candidate[a]),
                    std::max(double(grid.extent[a*2]),double(coords[a])-.5),std::min(double(grid.extent[a*2+1]),double(coords[a])+.5));
                const auto world=GetPoint(grid,candidate),nearest=Transform(matrix,candidatePatch);const auto delta=Subtract(world,nearest);
                const double distance=std::hypot(delta[0],delta[1],delta[2]);
                if(distance>params.searchDistanceMm)continue;
                Require(std::isfinite(distance) && std::isfinite(face.displacement),RoiError::InvalidGeometry,"Refinement adjustment is non-finite.");
            }
        }
    }
    std::vector<std::uint32_t> order(faces.size());
    for(std::size_t k=0;k<order.size();++k)order[k]=static_cast<std::uint32_t>(k);
    std::vector<Node> nodes;nodes.reserve(faces.size()/8+64);
    struct Built final {bool leaf=false;std::uint32_t value=0,count=0;std::array<double,6> bounds{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};};
    std::function<Built(std::size_t,std::size_t)> build=[&](std::size_t first,std::size_t count)->Built{
        if(!(first%1024))CheckCancel(request);
        Built result;result.bounds={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
        for(std::size_t k=first;k<first+count;++k){const auto& stored=faceBoxes[order[k]];for(int a=0;a<3;++a){
            result.bounds[a*2]=std::min(result.bounds[a*2],double(stored[a*2]));result.bounds[a*2+1]=std::max(result.bounds[a*2+1],double(stored[a*2+1]));}}
        if(count<=4){result.leaf=true;result.value=static_cast<std::uint32_t>(first);result.count=static_cast<std::uint32_t>(count);return result;}
        int axis=0;for(int a=1;a<3;++a)if(result.bounds[a*2+1]-result.bounds[a*2]>result.bounds[axis*2+1]-result.bounds[axis*2])axis=a;
        const auto key=[&](std::uint32_t index){const auto& stored=faceBoxes[index];return 0.5*(double(stored[axis*2])+double(stored[axis*2+1]));};
        std::size_t starts[5]={first};std::size_t low=first,high=first+count;
        for(int c=0;c<3;++c){
            const auto cut=low+(high-low)/4;
            std::nth_element(order.begin()+std::ptrdiff_t(low),order.begin()+std::ptrdiff_t(cut),order.begin()+std::ptrdiff_t(high),
                [&](std::uint32_t a,std::uint32_t b){return key(a)<key(b);});
            starts[c+1]=cut;low=cut;high=first+count;
        }
        starts[4]=first+count;
        Node node{};
        for(int c=0;c<4;++c){
            const auto size=starts[c+1]-starts[c];
            if(!size){node.child[c]=UINT32_MAX;node.count[c]=0;continue;}
            auto child=build(starts[c],size);
            node.child[c]=child.value;node.count[c]=child.leaf?child.count:0;
            for(int a=0;a<3;++a){node.minimum[a][c]=std::nextafterf(static_cast<float>(child.bounds[a*2]),-INFINITY);
                node.maximum[a][c]=std::nextafterf(static_cast<float>(child.bounds[a*2+1]),INFINITY);}
        }
        result.leaf=false;result.value=static_cast<std::uint32_t>(nodes.size());
        nodes.push_back(node);return result;
    };
    const auto root=build(0,faces.size());
    // 只扫描原 ROI 包围盒外扩搜索距离后的区域；成员位图也按该盒分配，
    // 小 ROI + 大网格时不再按整卷分配。
    std::array<std::int64_t,6> box{INT64_MAX,INT64_MIN,INT64_MAX,INT64_MIN,INT64_MAX,INT64_MIN};
    for(const auto& row:original.GetRows())for(const auto& run:row.second){box[0]=std::min(box[0],run.first);box[1]=std::max(box[1],run.second);
        for(int a=1;a<3;++a){box[a*2]=std::min(box[a*2],row.first[a-1]);box[a*2+1]=std::max(box[a*2+1],row.first[a-1]);}}
    for(int a=0;a<3;++a){box[a*2]=std::max<std::int64_t>(grid.extent[a*2],box[a*2]-halo[a]);box[a*2+1]=std::min<std::int64_t>(grid.extent[a*2+1],box[a*2+1]+halo[a]);}
    const auto& dims=grid.dimensions;const std::size_t dx=std::size_t(dims[0]),dy=std::size_t(dims[1]);
    const std::size_t volume=dx*dy*std::size_t(dims[2]);
    const std::size_t boxDx=std::size_t(box[1]-box[0]+1),boxDy=std::size_t(box[3]-box[2]+1),boxDz=std::size_t(box[5]-box[4]+1);
    std::vector<std::uint64_t> member((boxDx*boxDy*boxDz+63)/64,0);
    const auto boxOffset=[&](const Index& i){return std::size_t(i[0]-box[0])+boxDx*(std::size_t(i[1]-box[2])+boxDy*std::size_t(i[2]-box[4]));};
    for(const auto& row:original.GetRows())for(const auto& run:row.second){
        auto o=boxOffset({run.first,row.first[0],row.first[1]});const auto end=o+std::size_t(run.second-run.first)+1;
        while(o<end){const auto word=o>>6;const auto bit=unsigned(o&63);const auto take=std::min<std::size_t>(64-bit,end-o);
            const std::uint64_t mask=(take==64?~std::uint64_t(0):((std::uint64_t(1)<<take)-1))<<bit;member[word]|=mask;o+=take;}
    }
    // 改动打包成“索引键 + 最高位插入标志”，避免每格 32 B 的临时记录。
    constexpr std::uint64_t insertFlag=1ULL<<63;
    Require(volume<insertFlag,RoiError::TooLarge,"Refinement change keys exceed 63 bits.");
    // 块级保守跳过：块中心到最近面片的距离减块半径后仍大于搜索半径时，
    // 块内任何体素的最近面片都超出搜索半径，原判定必然 continue；
    // 其余块再逐体素求最近面片。该剪枝不改变任何体素的判定结果。
    constexpr std::int64_t queryBlock=8;
    const std::size_t blockXCount=std::size_t((box[1]-box[0]+queryBlock)/queryBlock);
    const std::size_t blockYCount=std::size_t((box[3]-box[2]+queryBlock)/queryBlock);
    const std::size_t blockZCount=std::size_t((box[5]-box[4]+queryBlock)/queryBlock);
    const std::size_t queryBlockCount=blockXCount*blockYCount*blockZCount;
    // 块按 3D Morton 顺序处理：空间相邻的块访问相近的 BVH 节点与成员位图。
    std::vector<std::uint32_t> blockOrder(queryBlockCount);
    if(blockXCount<=1024 && blockYCount<=1024 && blockZCount<=1024 && queryBlockCount<=std::numeric_limits<std::uint32_t>::max()){
        std::vector<std::uint32_t> codes(queryBlockCount);
        const auto spread=[](std::uint32_t value)->std::uint64_t{
            std::uint64_t x=value;x=(x|(x<<16))&0x0000ffff0000ffffULL;x=(x|(x<<8))&0x00ff00ff00ff00ffULL;
            x=(x|(x<<4))&0x0f0f0f0f0f0f0f0fULL;x=(x|(x<<2))&0x3333333333333333ULL;x=(x|(x<<1))&0x5555555555555555ULL;return x;};
        for(std::size_t k=0;k<queryBlockCount;++k){
            const std::size_t bx=k%blockXCount,by=(k/blockXCount)%blockYCount,bz=k/(blockXCount*blockYCount);
            codes[k]=static_cast<std::uint32_t>(spread(static_cast<std::uint32_t>(bx))|(spread(static_cast<std::uint32_t>(by))<<1)|(spread(static_cast<std::uint32_t>(bz))<<2));
            blockOrder[k]=static_cast<std::uint32_t>(k);
        }
        std::sort(blockOrder.begin(),blockOrder.end(),[&](std::uint32_t a,std::uint32_t b){return codes[a]<codes[b];});
    }else for(std::size_t k=0;k<queryBlockCount;++k)blockOrder[k]=static_cast<std::uint32_t>(k);
    std::atomic<std::size_t> nextBlock{0};std::atomic<int> queryFailure{0};std::atomic<bool> queryStop{false};std::atomic<std::size_t> queryFinished{0};
    RoiOperationRequest threadedQuery=request;threadedQuery.getCancelled={};
    const std::size_t queryWorkers=GetParallelWorkers(16);
    // 每个工作线程复用同一访问器；4 叉节点按子盒距离升序访问，
    // 剪枝上界取 min(当前最优, 搜索半径)，取等仍访问；距离比较用平方值。
    struct Visitor final {
        const GridGeometry3D& grid;const std::vector<Node>& nodes;const std::vector<std::uint32_t>& order;
        const std::vector<Face>& faces;const std::vector<Point>& faceGradients;const Matrix& matrix;
        const Index* index=nullptr;Point world{};double best=INFINITY,bound=INFINITY;std::uint32_t bestFace=0;
        // 逐体素查询时恢复基线的“每个带内候选都检查有限性”；块中心预查询不属于基线语义。
        double searchDistance=INFINITY;bool validateCandidates=false;
        std::array<double,3> Patch(const Face& face)const{
            std::array<double,3> patch{double(face.x),double(face.y),double(face.z)};
            patch[face.axis]=std::clamp(patch[face.axis]+face.sign*.5,double(grid.extent[face.axis*2]),double(grid.extent[face.axis*2+1]));
            const std::array<std::int32_t,3> coords{face.x,face.y,face.z};
            for(int a=0;a<3;++a)if(a!=face.axis)patch[a]=std::clamp(double((*index)[a]),std::max(double(grid.extent[a*2]),double(coords[a])-.5),std::min(double(grid.extent[a*2+1]),double(coords[a])+.5));
            return patch;
        }
        double FaceDistance(std::uint32_t fi)const{
            const auto patch=Patch(faces[fi]);const auto nearest=Transform(matrix,patch);
            const auto delta=Subtract(world,nearest);return std::hypot(delta[0],delta[1],delta[2]);
        }
        void BoxDistancesSquared(const Node& node,double out[4])const{
#if defined(_MSC_VER) && defined(__AVX2__)
            const __m256d px=_mm256_set1_pd(world[0]),py=_mm256_set1_pd(world[1]),pz=_mm256_set1_pd(world[2]);
            const __m256d zero=_mm256_setzero_pd();__m256d sum=zero;
            for(int a=0;a<3;++a){const __m256d p=a==0?px:(a==1?py:pz);
                const __m256d low=_mm256_cvtps_pd(_mm_loadu_ps(node.minimum[a]));
                const __m256d high=_mm256_cvtps_pd(_mm_loadu_ps(node.maximum[a]));
                __m256d delta=_mm256_max_pd(_mm256_sub_pd(low,p),_mm256_sub_pd(p,high));
                delta=_mm256_max_pd(delta,zero);sum=_mm256_add_pd(sum,_mm256_mul_pd(delta,delta));}
            _mm256_storeu_pd(out,sum);
#else
            for(int c=0;c<4;++c){double sum=0;for(int a=0;a<3;++a){const double low=node.minimum[a][c],high=node.maximum[a][c];
                const double delta=std::max({low-world[a],0.,world[a]-high});sum+=delta*delta;}out[c]=sum;}
#endif
        }
        void TestLeaf(std::uint32_t first,std::uint32_t count){
            for(std::uint32_t k=first;k<first+count;++k){const auto fi=order[k];const auto& face=faces[fi];
                const auto patch=Patch(face);const auto nearest=Transform(matrix,patch);const auto delta=Subtract(world,nearest);
                const double distance=std::hypot(delta[0],delta[1],delta[2]);
                // 基线对每个距离在搜索半径内的候选（含非胜出候选）要求距离与位移有限；
                // NaN 距离不满足 >search，因此同样被检查并报 InvalidGeometry。
                if(validateCandidates && !(distance>searchDistance))
                    Require(std::isfinite(distance) && std::isfinite(face.displacement),RoiError::InvalidGeometry,"Refinement adjustment is non-finite.");
                if(distance<best){best=distance;bestFace=fi;}
                else if(distance==best && bestFace<faces.size()){const auto& previous=faces[bestFace];
                    bool replace=false;const double movement=std::abs(face.displacement),previousMovement=std::abs(previous.displacement);
                    if(movement>previousMovement)replace=true;
                    else if(movement==previousMovement){const auto gradientOrder=CompareRefinementGradientMagnitude(faceGradients[fi],faceGradients[bestFace]);
                        replace=gradientOrder>0 || (gradientOrder==0 && face.displacement>previous.displacement);}
                    if(replace)bestFace=fi;}
            }
        }
        void VisitNode(std::uint32_t id){
            const auto& node=nodes[id];
            double squared[4];int order4[4]={0,1,2,3};bool present[4];
            BoxDistancesSquared(node,squared);
            for(int c=0;c<4;++c){present[c]=node.count[c]!=0 || node.child[c]!=UINT32_MAX;if(!present[c])squared[c]=INFINITY;}
            for(int a=1;a<4;++a)for(int b=a;b>0 && squared[order4[b-1]]>squared[order4[b]];--b)std::swap(order4[b-1],order4[b]);
            const double boundLimit=bound*bound*(1.0+1e-9)+1e-9;
            for(int k=0;k<4;++k){const int c=order4[k];if(!present[c])break;
                if(squared[c]>boundLimit)break;
                if(squared[c]>best*best*(1.0+1e-9)+1e-9)break;
                if(node.count[c])TestLeaf(node.child[c],node.count[c]);
                else VisitNode(node.child[c]);}
        }
    };
    // 线程局部结果收集：用下标分槽，避免加锁。
    std::vector<std::vector<std::uint64_t>> localChanges(queryWorkers);
    const auto queryWorkerSlot=[&](std::size_t slotIndex,bool mainThread){
        auto& local=localChanges[slotIndex];
        Visitor visitor{grid,nodes,order,faces,faceGradients,matrix};
        visitor.searchDistance=params.searchDistanceMm;
        try{
            for(;;){
                if(queryFailure.load(std::memory_order_relaxed) || queryStop.load(std::memory_order_relaxed))break;
                const auto blockSlot=nextBlock.fetch_add(1,std::memory_order_relaxed);if(blockSlot>=queryBlockCount)break;
                const auto blockIndex=blockOrder[blockSlot];
                if(mainThread)CheckCancel(request);
                else if(std::chrono::steady_clock::now()>=threadedQuery.deadline)throw Failure{RoiError::DeadlineExceeded,"ROI operation deadline exceeded."};
                const std::size_t blockX=blockIndex%blockXCount,blockY=(blockIndex/blockXCount)%blockYCount,blockZ=blockIndex/(blockXCount*blockYCount);
                const std::int64_t bx0=box[0]+std::int64_t(blockX)*queryBlock,by0=box[2]+std::int64_t(blockY)*queryBlock,bz0=box[4]+std::int64_t(blockZ)*queryBlock;
                const std::int64_t bx1=std::min<std::int64_t>(box[1]+1,bx0+queryBlock),by1=std::min<std::int64_t>(box[3]+1,by0+queryBlock),bz1=std::min<std::int64_t>(box[5]+1,bz0+queryBlock);
                const Index center{(bx0+bx1-1)/2,(by0+by1-1)/2,(bz0+bz1-1)/2};
                const auto centerWorld=GetPoint(grid,center);double reach=0;
                for(unsigned c=0;c<8;++c){const Index corner{(c&1)?bx1-1:bx0,(c&2)?by1-1:by0,(c&4)?bz1-1:bz0};
                    const auto delta=Subtract(GetPoint(grid,corner),centerWorld);reach=std::max(reach,std::hypot(delta[0],delta[1],delta[2]));}
                visitor.index=&center;visitor.world=centerWorld;visitor.best=INFINITY;visitor.bestFace=static_cast<std::uint32_t>(faces.size());
                visitor.bound=params.searchDistanceMm+reach+1e-6;visitor.validateCandidates=false;
                if(root.leaf)visitor.TestLeaf(root.value,root.count);else if(!nodes.empty())visitor.VisitNode(root.value);
                if(!std::isfinite(visitor.best) || visitor.best-reach>params.searchDistanceMm+1e-6)continue;
                for(std::int64_t z=bz0;z<bz1;++z)for(std::int64_t y=by0;y<by1;++y){
                    std::size_t hintFace=faces.size();
                    for(std::int64_t x=bx0;x<bx1;++x){
                    const Index index{x,y,z};if(!GetValidCell(image,index))continue;
                    visitor.index=&index;visitor.world=GetPoint(grid,index);visitor.best=INFINITY;visitor.bestFace=static_cast<std::uint32_t>(faces.size());
                    visitor.bound=params.searchDistanceMm;visitor.validateCandidates=true;
                    if(hintFace<faces.size()){visitor.best=visitor.FaceDistance(static_cast<std::uint32_t>(hintFace));visitor.bestFace=static_cast<std::uint32_t>(hintFace);}
                    if(root.leaf)visitor.TestLeaf(root.value,root.count);else if(!nodes.empty())visitor.VisitNode(root.value);
                    const double best=visitor.best;const auto bestFace=visitor.bestFace;
                    hintFace=bestFace;
                    // NaN 会让后续比较全为 false 并误擦除成员；基线的逐面扫描不会
                    // 产生 NaN 候选。+inf 表示搜索半径内没有面片，按基线语义保持不变。
                    if(std::isnan(best))throw Failure{RoiError::InvalidGeometry,"Refinement adjustment is non-finite."};
                    if(best>params.searchDistanceMm)continue;
                    Require(bestFace<faces.size() && std::isfinite(faces[bestFace].displacement),RoiError::InvalidGeometry,"Refinement adjustment is non-finite.");
                    const auto o=boxOffset(index);const bool originalMember=((member[o>>6]>>(o&63))&1ULL)!=0;
                    const double signedDistance=originalMember?-best:best;
                    const bool wanted=signedDistance<=faces[bestFace].displacement;
                    if(wanted!=originalMember)local.push_back(static_cast<std::uint64_t>(boxOffset(index))|(wanted?insertFlag:0));
                    }
                }
            }
        }catch(const Failure& e){int expected=0;queryFailure.compare_exchange_strong(expected,int(e.error));queryStop.store(true,std::memory_order_relaxed);}
        catch(const std::bad_alloc&){int expected=0;queryFailure.compare_exchange_strong(expected,int(RoiError::TooLarge));queryStop.store(true,std::memory_order_relaxed);}
        catch(...){int expected=0;queryFailure.compare_exchange_strong(expected,int(RoiError::InvalidRequest));queryStop.store(true,std::memory_order_relaxed);}
        queryFinished.fetch_add(1,std::memory_order_relaxed);
    };
    {
        std::vector<std::thread> pool;pool.reserve(queryWorkers>0?queryWorkers-1:0);
        for(std::size_t w=1;w<queryWorkers;++w){
            if(InjectParallelThreadCreateFailure(2)){int expected=0;queryFailure.compare_exchange_strong(expected,int(RoiError::InvalidRequest));break;}
            try{pool.emplace_back(queryWorkerSlot,w,false);}catch(...){int expected=0;queryFailure.compare_exchange_strong(expected,int(RoiError::InvalidRequest));break;}}
        queryWorkerSlot(0,true);
        const int queryCancelled=WaitWorkersWithCancel(pool,queryFinished,pool.size()+1,request,queryStop,queryFailure);
        for(auto& thread:pool)thread.join();
        if(queryCancelled){int expected=0;queryFailure.compare_exchange_strong(expected,queryCancelled==1?int(RoiError::Cancelled):int(RoiError::DeadlineExceeded));}
    }
    if(queryFailure.load()){const auto code=static_cast<RoiError>(queryFailure.load());
        throw Failure{code,code==RoiError::Cancelled?"ROI operation cancelled.":code==RoiError::DeadlineExceeded?"ROI operation deadline exceeded.":code==RoiError::TooLarge?"ROI allocation failed.":"ROI refinement failed."};}
    // 改动直接落到成员位图，再按行重建结果，避免逐格 std::map 插入/删除。
    for(const auto& list:localChanges)for(const auto key:list){
        const auto o=std::size_t(key&~insertFlag);auto& word=member[o>>6];const std::uint64_t bit=1ULL<<(o&63);
        if(key&insertFlag)word|=bit;else word&=~bit;}
    // 改动只可能落在查询盒 box 内（查询循环只扫描该盒），因此只重建盒内的 y/z 行，
    // 盒外的行沿用原结果；盒覆盖整个网格时与原来的全网格重建等价。
    const bool fullBox=box[2]<=grid.extent[2] && box[3]>=grid.extent[3] && box[4]<=grid.extent[4] && box[5]>=grid.extent[5];
    Cells result;if(!fullBox)result=original;
    {
        std::vector<Cells> slices(std::size_t(box[5]-box[4]+1));
        RunParallelSlices(request,box[4],box[5],16,[&](std::int64_t z,const RoiOperationRequest&,std::size_t){
            auto& local=slices[std::size_t(z-box[4])];
            for(std::int64_t y=box[2];y<=box[3];++y){
                std::int64_t first=1,last=0;
                for(std::int64_t x=grid.extent[0];x<=grid.extent[1];++x){
                    bool isMember=false;
                    if(x>=box[0] && x<=box[1]){const auto o=boxOffset({x,y,z});isMember=((member[o>>6]>>(o&63))&1ULL)!=0;}
                    if(!isMember){if(last>=first)local.InsertRun({first,y,z},last);first=1;last=0;continue;}
                    if(last+1==x)last=x;else{if(last>=first)local.InsertRun({first,y,z},last);first=x;last=x;}
                }
                if(last>=first)local.InsertRun({first,y,z},last);
            }
        });
        for(std::int64_t z=box[4];z<=box[5];++z){
            auto rows=std::move(slices[std::size_t(z-box[4])]).ReleaseRows();
            for(std::int64_t y=box[2];y<=box[3];++y){
                const std::array<std::int64_t,2> key{y,z};
                const auto found=rows.find(key);
                if(found==rows.end()){if(!fullBox)result.EraseRow(key);continue;}
                if(!fullBox)result.EraseRow(key);
                result.AdoptRow(key,std::move(found->second));rows.erase(found);
            }
        }
    }
    return result;
}
    for(const auto& i:*candidates)for(int axis=0;axis<3;++axis)for(int sign:{-1,1}){
        Index outside=i;outside[axis]+=sign;if(original.count(outside))continue;CheckCancel(request);
        Point face{double(i[0]),double(i[1]),double(i[2])};face[axis]=std::clamp(face[axis]+sign*.5,double(grid.extent[axis*2]),double(grid.extent[axis*2+1]));
        const auto origin=Transform(matrix,face);Point normal{};for(int a=0;a<3;++a)normal[a]=sign*inverse[axis*4+a];
        const double length=std::hypot(normal[0],normal[1],normal[2]);Require(std::isfinite(length) && length>0,RoiError::InvalidGeometry,"Refinement normal is unavailable.");for(auto& value:normal)value/=length;
        double best=0,displacement=0;Point edgeGradient{};
        for(std::size_t step=0;step<=steps;++step){if(!(visited++%1024))CheckCancel(request);
            const double t=-params.searchDistanceMm+2*params.searchDistanceMm*double(step)/double(steps);Point point=origin;
            for(int a=0;a<3;++a)point[a]+=normal[a]*t;const auto index=Transform(inverse,point);Index sample{};bool valid=true;
            for(int a=0;a<3;++a){const auto value=std::floor(index[a]+.5);if(!std::isfinite(value) || value<grid.extent[a*2] || value>grid.extent[a*2+1]){valid=false;break;}sample[a]=static_cast<std::int64_t>(value);}
            if(!valid || !GetValidCell(image,sample))continue;
            const auto sampled=GetPoint(grid,sample);const double distance=Dot(Subtract(sampled,origin),normal);if(std::abs(distance)>params.searchDistanceMm)continue;
            const auto gradient=GetGrayGradient(image,inverse,sample);const double strength=std::abs(Dot(gradient,normal));Require(std::isfinite(strength),RoiError::InvalidGeometry,"Refinement normal gradient overflows.");
            if(!(strength>0) || strength<params.gradientThreshold || strength<best || (strength==best && std::abs(distance)>=std::abs(displacement)))continue;
            best=strength;displacement=distance;edgeGradient=gradient;
        }
        for(auto z=std::max<std::int64_t>(grid.extent[4],i[2]-halo[2]);z<=std::min<std::int64_t>(grid.extent[5],i[2]+halo[2]);++z)
        for(auto y=std::max<std::int64_t>(grid.extent[2],i[1]-halo[1]);y<=std::min<std::int64_t>(grid.extent[3],i[1]+halo[1]);++y)
        for(auto x=std::max<std::int64_t>(grid.extent[0],i[0]-halo[0]);x<=std::min<std::int64_t>(grid.extent[1],i[0]+halo[0]);++x){
            if(!(visited++%1024))CheckCancel(request);Index candidate{x,y,z};if(!GetValidCell(image,candidate))continue;
            Point patch=face;for(int a=0;a<3;++a)if(a!=axis)patch[a]=std::clamp(double(candidate[a]),std::max(double(grid.extent[a*2]),double(i[a])-.5),std::min(double(grid.extent[a*2+1]),double(i[a])+.5));
            const auto world=GetPoint(grid,candidate),nearest=Transform(matrix,patch);const auto delta=Subtract(world,nearest);const double distance=std::hypot(delta[0],delta[1],delta[2]);
            if(distance>params.searchDistanceMm)continue;
            Require(std::isfinite(distance) && std::isfinite(displacement),RoiError::InvalidGeometry,"Refinement adjustment is non-finite.");
            // 最近边界、位移幅值、命中搜索样本的局部物理梯度模依次择优。
            // 末级signed位移仅保证确定性、无业务含义；键不含轴索引或遍历序号。
            // 完全同键的distance/displacement相同，成员判定等价。
            const auto found=adjustments.Find(candidate);bool replace=!found;
            if(!replace){const auto& previous=*found;const auto movement=std::abs(displacement),previousMovement=std::abs(previous.displacement);
                if(distance<previous.distance)replace=true;
                else if(distance==previous.distance){if(movement>previousMovement)replace=true;
                    else if(movement==previousMovement){const auto gradientOrder=CompareRefinementGradientMagnitude(edgeGradient,previous.edgeGradient);
                        replace=gradientOrder>0 || (gradientOrder==0 && displacement>previous.displacement);}}}
            if(replace)adjustments[candidate]={distance,displacement,edgeGradient};
        }
    }
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
    refineHashRehashes=adjustments.GetRehashes();refineHashReservedBytes=adjustments.GetReservedBytes();
#endif
    auto result=original;
    adjustments.ForEachOrdered([&](const Index& index,const Adjustment& adjustment){if(!(visited++%1024))CheckCancel(request);const double distance=original.count(index)?-adjustment.distance:adjustment.distance;
        if(distance<=adjustment.displacement)result.insert(index);else result.erase(index);});
    return result;
}
Cells GetSmoothedCells(const ImageGrid3DPayload& image,const RoiReadSnapshot& input,
    const RoiSmoothingParams& params,const RoiOperationRequest& request){
    Require(std::isfinite(params.strength) && params.strength>0,RoiError::InvalidRequest,"Smoothing strength must be positive.");
    const auto radiusValue=std::ceil(3*params.strength);Require(std::isfinite(radiusValue) && radiusValue<INT_MAX,RoiError::TooLarge,"Smoothing kernel overflows.");
    const auto radius=static_cast<std::int64_t>(radiusValue);const auto& grid=image.GetGeometry();const auto original=GetCells(image,input,request);if(original.empty())return {};
    std::array<std::int64_t,6> extent{INT64_MAX,INT64_MIN,INT64_MAX,INT64_MIN,INT64_MAX,INT64_MIN};
    for(const auto& row:original.GetRows())for(const auto& run:row.second){CheckCancel(request);extent[0]=std::min(extent[0],run.first);extent[1]=std::max(extent[1],run.second);
        for(int a=1;a<3;++a){extent[a*2]=std::min(extent[a*2],row.first[a-1]);extent[a*2+1]=std::max(extent[a*2+1],row.first[a-1]);}}
    std::array<std::size_t,3> dimensions{};std::size_t total=1;
    for(int a=0;a<3;++a){extent[a*2]=std::max<std::int64_t>(grid.extent[a*2],extent[a*2]-radius);extent[a*2+1]=std::min<std::int64_t>(grid.extent[a*2+1],extent[a*2+1]+radius);
        dimensions[a]=std::size_t(extent[a*2+1]-extent[a*2]+1);Require(dimensions[a]<=std::numeric_limits<std::size_t>::max()/total,RoiError::TooLarge,"Smoothing extent overflows.");total*=dimensions[a];}
    std::vector<double> weights;weights.reserve(std::size_t(radius*2+1));long double sum=0;std::size_t visited=0;
    for(auto k=-radius;k<=radius;++k){if(!(visited++%1024))CheckCancel(request);const auto t=double(k)/params.strength;const auto weight=std::exp(-.5*t*t);weights.push_back(weight);sum+=weight;}
    for(auto& weight:weights)weight=static_cast<double>(weight/sum);
    const auto plane=dimensions[0]*dimensions[1],planes=std::min(dimensions[2],std::size_t(radius*2+1));
    // Same streamed FIR for every geometry. Allocation failure is reported as a
    // resource error by GetOperation; no memory-budget-dependent algorithm route.
    Require(plane<=std::numeric_limits<std::size_t>::max()/sizeof(double)/(planes+2),RoiError::TooLarge,"Smoothing working storage cannot be represented.");
    {
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
        ++smoothStreamingTargets;smoothWorkBytes=plane*(planes+2)*sizeof(double);
#endif
        std::vector<double> raw(plane),alongX(plane),alongY(plane*planes);
        const auto rowCount=std::size_t(dimensions[1]);
        std::vector<std::uint8_t> xFullRow(rowCount),yFullRow(std::size_t(planes)*rowCount);
        // 常量必须与逐点循环同一加法序列：double(0) 起、k 递增、同一 weights。
        double constantX=0;for(auto k=-radius;k<=radius;++k)constantX+=1.0*weights[std::size_t(k+radius)];
        double constantY=0;for(auto k=-radius;k<=radius;++k)constantY+=constantX*weights[std::size_t(k+radius)];
        double constantZ=0;for(auto k=-radius;k<=radius;++k)constantZ+=constantY*weights[std::size_t(k+radius)];
        auto nextZ=extent[4];Cells result;
        std::vector<std::vector<std::pair<std::int64_t,std::int64_t>>> rowRuns(rowCount);
#if defined(MVVCVTK_ROI_SMOOTH_VALUES)
        std::vector<std::vector<std::pair<Index,double>>> rowValues(rowCount);
#endif
        for(auto z=extent[4];z<=extent[5];++z){
            const auto needed=std::min(extent[5],z+radius);
            for(;nextZ<=needed;++nextZ){
                // 三遍可分离 FIR 都按 y 行独立并行：每个输出点的加法顺序与串行实现相同。
                RunParallelIndexed(request,rowCount,16,[&](std::size_t rowIndex,const RoiOperationRequest&,std::size_t){
                    const auto y=extent[2]+std::int64_t(rowIndex);const auto base=rowIndex*dimensions[0];
                    std::fill(raw.begin()+std::ptrdiff_t(base),raw.begin()+std::ptrdiff_t(base+dimensions[0]),0.);
                    std::size_t runs=0;std::int64_t lowMost=INT64_MAX,highMost=INT64_MIN;
                    for(const auto& run:original.GetRow({y,nextZ})){
                        const auto low=std::max(run.first,extent[0]),high=std::min(run.second,extent[1]);
                        if(low>high)continue;
                        std::fill(raw.begin()+std::ptrdiff_t(base+std::size_t(low-extent[0])),raw.begin()+std::ptrdiff_t(base+std::size_t(high-extent[0])+1),1.);
                        ++runs;lowMost=std::min(lowMost,low);highMost=std::max(highMost,high);}
                    xFullRow[rowIndex]=runs==1 && lowMost<=extent[0] && highMost>=extent[1];
                });
                // 只有整行都被成员覆盖（单个 run 覆盖整个 extent 行）时整行取常量；
                // 否则整行仍走原逐点循环。纯结构条件，不依赖占比。
                RunParallelIndexed(request,rowCount,16,[&](std::size_t rowIndex,const RoiOperationRequest&,std::size_t){
                    const auto base=rowIndex*dimensions[0];
                    const auto filterX=[&](std::int64_t x){double value=0;
                        const auto first=std::max(-radius,extent[0]-x),last=std::min(radius,extent[1]-x);const auto at=std::size_t(x-extent[0])+base;
                        for(auto k=first;k<=last;++k)value+=raw[std::size_t(std::int64_t(at)+k)]*weights[std::size_t(k+radius)];return value;};
                    if(xFullRow[rowIndex] && extent[0]+radius<=extent[1]-radius){
                        const auto loX=extent[0]+radius,hiX=extent[1]-radius;
                        for(auto x=extent[0];x<loX;++x)alongX[std::size_t(x-extent[0])+base]=filterX(x);
                        std::fill(alongX.begin()+std::ptrdiff_t(base+std::size_t(loX-extent[0])),alongX.begin()+std::ptrdiff_t(base+std::size_t(hiX-extent[0])+1),constantX);
                        for(auto x=hiX+1;x<=extent[1];++x)alongX[std::size_t(x-extent[0])+base]=filterX(x);
                    }else for(auto x=extent[0];x<=extent[1];++x)alongX[std::size_t(x-extent[0])+base]=filterX(x);
                });
                const auto slotIndex=std::size_t(nextZ-extent[4])%planes;
                const auto slot=slotIndex*plane;
                RunParallelIndexed(request,rowCount,16,[&](std::size_t rowIndex,const RoiOperationRequest&,std::size_t){
                    const auto y=extent[2]+std::int64_t(rowIndex);const auto base=rowIndex*dimensions[0];
                    bool full=y-radius>=extent[2] && y+radius<=extent[3];
                    if(full)for(auto k=-radius;k<=radius && full;++k)full=xFullRow[std::size_t(y+k-extent[2])]!=0;
                    yFullRow[slotIndex*rowCount+rowIndex]=full?1:0;
                    const auto filterY=[&](std::int64_t x){double value=0;
                        const auto first=std::max(-radius,extent[2]-y),last=std::min(radius,extent[3]-y);const auto at=std::size_t(x-extent[0])+base;
                        for(auto k=first;k<=last;++k)value+=alongX[std::size_t(std::int64_t(at)+k*std::int64_t(dimensions[0]))]*weights[std::size_t(k+radius)];return value;};
                    if(full && extent[0]+radius<=extent[1]-radius){
                        const auto loX=extent[0]+radius,hiX=extent[1]-radius;
                        for(auto x=extent[0];x<loX;++x)alongY[slot+std::size_t(x-extent[0])+base]=filterY(x);
                        std::fill(alongY.begin()+std::ptrdiff_t(slot+base+std::size_t(loX-extent[0])),alongY.begin()+std::ptrdiff_t(slot+base+std::size_t(hiX-extent[0])+1),constantY);
                        for(auto x=hiX+1;x<=extent[1];++x)alongY[slot+std::size_t(x-extent[0])+base]=filterY(x);
                    }else for(auto x=extent[0];x<=extent[1];++x)alongY[slot+std::size_t(x-extent[0])+base]=filterY(x);
                });
            }
            for(auto& runs:rowRuns)runs.clear();
#if defined(MVVCVTK_ROI_SMOOTH_VALUES)
            for(auto& values:rowValues)values.clear();
#endif
            RunParallelIndexed(request,rowCount,16,[&](std::size_t rowIndex,const RoiOperationRequest&,std::size_t){
                const auto y=extent[2]+std::int64_t(rowIndex);auto& runs=rowRuns[rowIndex];std::int64_t runStart=extent[1]+1;
                bool full=z-radius>=extent[4] && z+radius<=extent[5];
                if(full)for(auto k=-radius;k<=radius && full;++k){const auto s=std::size_t(z+k-extent[4])%planes;full=yFullRow[s*rowCount+rowIndex]!=0;}
                const auto filterZ=[&](std::int64_t x){double value=0;
                    const auto first=std::max(-radius,extent[4]-z),last=std::min(radius,extent[5]-z);
                    const auto at=std::size_t(x-extent[0])+dimensions[0]*std::size_t(y-extent[2]);
                    for(auto k=first;k<=last;++k){const auto slot=std::size_t(z+k-extent[4])%planes*plane;value+=alongY[slot+at]*weights[std::size_t(k+radius)];}return value;};
                const auto select=[&](std::int64_t x,double value){const Index i{x,y,z};
#if defined(MVVCVTK_ROI_SMOOTH_VALUES)
                    rowValues[rowIndex].push_back({i,value});
#endif
                    const bool selected=GetValidCell(image,i) && value>=.5;
                    if(selected){if(runStart>extent[1])runStart=x;}
                    else if(runStart<=extent[1]){runs.push_back({runStart,x-1});runStart=extent[1]+1;}};
                if(full && extent[0]+radius<=extent[1]-radius){
                    const auto loX=extent[0]+radius,hiX=extent[1]-radius;
                    for(auto x=extent[0];x<loX;++x)select(x,filterZ(x));
                    for(auto x=loX;x<=hiX;++x)select(x,constantZ);
                    for(auto x=hiX+1;x<=extent[1];++x)select(x,filterZ(x));
                }else for(auto x=extent[0];x<=extent[1];++x)select(x,filterZ(x));
                if(runStart<=extent[1])runs.push_back({runStart,extent[1]});
            });
            for(std::size_t rowIndex=0;rowIndex<rowCount;++rowIndex)for(const auto& run:rowRuns[rowIndex])result.InsertRun({run.first,extent[2]+std::int64_t(rowIndex),z},run.second);
#if defined(MVVCVTK_ROI_SMOOTH_VALUES)
            for(std::size_t rowIndex=0;rowIndex<rowCount;++rowIndex)for(const auto& value:rowValues[rowIndex])smoothDiagnosticValues.push_back(value);
#endif
        }
        return result;
    }
}
double GetTriangleDistance(const Point& p,const Point& a,const Point& b,const Point& c) {
    // 最近点保留在原三角形内，退化面片按三条边处理。
    const auto ab=Subtract(b,a),ac=Subtract(c,a),ap=Subtract(p,a);const auto normal=Cross(ab,ac);
    const double area=Dot(normal,normal),d1=Dot(ab,ap),d2=Dot(ac,ap);
    if (area>0) {
        const double v=(Dot(ac,ac)*d1-Dot(ab,ac)*d2)/area,w=(Dot(ab,ab)*d2-Dot(ab,ac)*d1)/area;
        if (v>=0 && w>=0 && v+w<=1) return std::abs(Dot(ap,normal))/std::sqrt(area);
    }
    double result=INFINITY;for (const auto& edge:std::array<std::array<Point,2>,3>{{{a,b},{b,c},{c,a}}}) {
        const auto d=Subtract(edge[1],edge[0]),q=Subtract(p,edge[0]);const double t=Dot(d,d)>0 ? std::clamp(Dot(q,d)/Dot(d,d),0.0,1.0):0;
        const Point r{q[0]-t*d[0],q[1]-t*d[1],q[2]-t*d[2]};result=std::min(result,std::sqrt(Dot(r,r)));
    }return result;
}
} // namespace
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
void RoiOperationDiagnostics::SetRefineForceScan(bool value){refineForceScan.store(value,std::memory_order_relaxed);}
void RoiOperationDiagnostics::SetMeshRowSweepDisabled(bool value){meshRowSweepDisabled.store(value,std::memory_order_relaxed);}
void RoiOperationDiagnostics::SetMeshQuadTreeDisabled(bool value){meshQuadTreeDisabled.store(value,std::memory_order_relaxed);}
void RoiOperationDiagnostics::SetGrowBoxDisabled(bool value){growBoxDisabled.store(value,std::memory_order_relaxed);}
void RoiOperationDiagnostics::SetMeshTargetBoxDisabled(bool value){meshTargetBoxDisabled.store(value,std::memory_order_relaxed);}
void RoiOperationDiagnostics::SetParallelThreadCreateFailure(bool value){parallelThreadCreateFailure.store(value,std::memory_order_relaxed);}
void RoiOperationDiagnostics::SetParallelThreadCreateFailureSite(int site){parallelThreadCreateFailureSite.store(site,std::memory_order_relaxed);}
void RoiOperationDiagnostics::SetParallelWorkerCountForTesting(std::size_t value){parallelWorkerOverride.store(value,std::memory_order_relaxed);}
int RoiOperationDiagnostics::CompareRefinementGradientNorm(const std::array<double,3>& a,const std::array<double,3>& b){try{return CompareRefinementGradientMagnitude(a,b);}catch(const Failure& failure){throw failure.error;}}
// 受控并行段探针：只验证等待计数/失败路径，不参与正式构建。
// 0=尾项取消（期望 1=Cancelled）、1=线程创建失败（期望 1=InvalidRequest）、
// 2=当前机器无法覆盖该场景（跳过）、0=未按预期失败。
int RoiOperationDiagnostics::RunParallelWaitProbe(int scenario){
    RoiOperationRequest request{};
    if(scenario==0){
        if(GetParallelWorkers(2)<2)return 2;
        const auto begin=std::chrono::steady_clock::now();
        request.getCancelled=[begin]{return std::chrono::steady_clock::now()-begin>=std::chrono::milliseconds(40);};
        std::atomic<bool> poolFetched{false};
        try{
            RunParallelIndexed(request,2,2,[&](std::size_t,const RoiOperationRequest&,std::size_t slot){
                if(slot!=0){poolFetched.store(true,std::memory_order_relaxed);std::this_thread::sleep_for(std::chrono::milliseconds(150));return;}
                // 主线程先等池线程领到自己的项，确保“最后一个参与者”是池线程。
                const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(!poolFetched.load(std::memory_order_relaxed) && std::chrono::steady_clock::now()<until)std::this_thread::yield();
            });
        }catch(const Failure& e){return int(e.error)==int(RoiError::Cancelled)?1:0;}
        return 0;
    }
    if(scenario==1){
        if(GetParallelWorkers(4)<2)return 2;
        parallelThreadCreateFailure.store(true,std::memory_order_relaxed);
        struct Reset final {~Reset(){parallelThreadCreateFailure.store(false,std::memory_order_relaxed);}} reset;
        try{
            RunParallelIndexed(request,16,4,[&](std::size_t,const RoiOperationRequest&,std::size_t){});
        }catch(const Failure& e){return int(e.error)==int(RoiError::InvalidRequest)?1:0;}
        return 0;
    }
    return -1;
}
#endif

namespace {
class RoiMeshIndex final {
    struct Node final {std::array<double,6> bounds;std::size_t first=0,count=0,left=0,right=0;};
    // 4 叉距离 QBVH：float AABB（向外取整）只为保守下界剪枝，三角形距离仍用原函数。
    struct Quad final {float minimum[3][4];float maximum[3][4];std::uint32_t child[4]{};std::uint32_t count[4]{};};
public:
    RoiMeshIndex(const SurfaceMeshPayload& mesh,const Matrix& matrix,const RoiOperationRequest& request)
        :m_triangles(mesh.GetTriangleIndices()){
        m_bounds={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
        m_points.reserve(mesh.GetPointValues().size()/3);
        for(std::size_t i=0;i<mesh.GetPointValues().size();i+=3){if(i%768==0)CheckCancelThrottled(request);
            const auto p=Transform(matrix,{mesh.GetPointValues()[i],mesh.GetPointValues()[i+1],mesh.GetPointValues()[i+2]});
            Require(std::all_of(p.begin(),p.end(),[](double value){return std::isfinite(value);}),RoiError::InvalidGeometry,"ROI transformed mesh is not finite.");
            m_points.push_back(p);for(int a=0;a<3;++a){m_bounds[a*2]=std::min(m_bounds[a*2],p[a]);m_bounds[a*2+1]=std::max(m_bounds[a*2+1],p[a]);}}
        const auto triangleIndices=m_triangles.size();
        m_triangleStorage.ResizeUninitialized(triangleIndices);
        constexpr std::size_t copyBlock=1u<<20;
        for(std::size_t offset=0;offset<triangleIndices;offset+=copyBlock){
            // CopyValues 自身不查取消；由调用方分块检查，避免大网格复制期间丢失取消响应。
            CheckCancelThrottled(request);
            const auto count=std::min(copyBlock,triangleIndices-offset);
            MeshPayloadBuilder::CopyValues(m_triangles,offset,count,m_triangleStorage.data()+offset);
        }
        // 旧路径的退化面检查与拓扑无关，必须对所有模式保留；不能因普通 Layer
        // 不建边表/闭合而把退化网格送入距离判定。
        for(std::size_t i=0;i<triangleIndices;i+=3){if(i%768==0)CheckCancelThrottled(request);
            const auto& p0=m_points[m_triangleStorage[i]];
            const auto& p1=m_points[m_triangleStorage[i+1]];
            const auto& p2=m_points[m_triangleStorage[i+2]];
            const auto normal=Cross(Subtract(p1,p0),Subtract(p2,p0));
            Require(Dot(normal,normal)>0 && std::isfinite(Dot(normal,normal)),RoiError::InvalidGeometry,"ROI mesh contains a degenerate face.");
        }
        // m_order 是不可变输入：Quad 只复制它，二叉构建另用 m_binaryOrder，避免同 cache 并发读写。
        m_order.resize(triangleIndices/3);std::iota(m_order.begin(),m_order.end(),0);
    }
    const std::array<double,6>& GetBounds()const noexcept{return m_bounds;}
    bool GetClosed(const RoiOperationRequest& request)const{EnsureTopology(request);return m_closed;}
    double GetDistance(const Point& point,const RoiOperationRequest& request)const{EnsureBinary(request);double distance=INFINITY;if(!m_nodes.empty())Distance(0,point,distance,request);return distance;}
    void GetHits(const Point& point,const Point& ray,std::vector<double>& hits,const RoiOperationRequest& request)const{hits.clear();EnsureBinary(request);if(!m_nodes.empty())Hits(0,point,ray,hits,request);}
    std::size_t GetTriangleCount()const noexcept{return m_triangleStorage.size()/3;}
    std::array<Point,3> GetTriangle(std::size_t id)const{return Triangle(id);}
    // 行候选按二叉 BVH 叶子顺序返回位置 k；同一叶子的 k 连续，便于顺序访问预处理表。
    std::size_t GetOrderSize(const RoiOperationRequest& request)const{EnsureBinary(request);return m_binaryOrder.size();}
    std::size_t GetOrderTriangle(std::size_t position,const RoiOperationRequest& request)const{EnsureBinary(request);return m_binaryOrder[position];}
    // 是否存在原距离恰为 0 的三角形：与 GetDistance(...)==0 逐位等价
    // （GetTriangleDistance 非负，min==0 当且仅当某个三角形为 0）。
    // 先用“点到三角形平面的距离”作下界剪枝：平面距离 > 0 的三角形不可能贡献 0。
    bool HasZeroDistance(const Point& point,const RoiOperationRequest& request)const{
        EnsureBinary(request);if(m_nodes.empty())return false;bool found=false;
        SurfaceZero(0,point,request,found);return found;
    }
    // 是否存在原最近距离 <= limit 的三角形：与 GetDistance(...)<=limit 等价。
    bool GetDistanceAtMost(const Point& point,double limit,const RoiOperationRequest& request)const{
        // 不能用 m_nodes 判空：普通 Layer 不建二叉 BVH，但仍有三角形和不可变 order。
        if(GetTriangleCount()==0 || m_order.empty())return false;
        bool useQuad=true;
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
        useQuad=!meshQuadTreeDisabled.load(std::memory_order_relaxed);
#endif
        if(useQuad && EnsureQuad(request)){
            bool found=false;SurfaceWithinQuad(m_quadRoot,point,limit,request,found);return found;}
        // Quad 被禁用/构建失败时，fallback 必须先补齐二叉 BVH，不能直接访问 nodes[0]。
        EnsureBinary(request);
        if(m_nodes.empty())return false;
        bool found=false;SurfaceWithin(0,point,limit,request,found);return found;
    }
    // 行候选：所有与“行平面”（行内体素 + 固定射线方向张成的平面）相交的三角形。
    // 行内任一射线命中必落在此平面上，因此该集合是逐体素判定的超集；只用作剪枝。
    void GetRowCandidates(const Point& point,const Point& normal,const RoiOperationRequest& request,std::vector<std::uint32_t>& out)const{
        out.clear();EnsureBinary(request);if(m_nodes.empty()||!std::isfinite(Dot(normal,normal)))return;
        PlaneVisit(0,point,normal,std::sqrt(Dot(normal,normal)),out);
    }
private:
    void PlaneVisit(std::size_t id,const Point& p,const Point& normal,double length,std::vector<std::uint32_t>& out)const{
        const auto& node=m_nodes[id];
        double low=0,high=0;
        for(int a=0;a<3;++a){const double d0=normal[a]*(node.bounds[a*2]-p[a]),d1=normal[a]*(node.bounds[a*2+1]-p[a]);low+=std::min(d0,d1);high+=std::max(d0,d1);}
        // 平面距离余量：坐标/法向的舍入远小于 1e-9*|n|*尺度。
        double scale=1;for(int a=0;a<3;++a){scale=std::max(scale,std::abs(p[a]));scale=std::max(scale,std::abs(node.bounds[a*2]));scale=std::max(scale,std::abs(node.bounds[a*2+1]));}
        const double epsilon=1e-9*length*scale;
        if(low>epsilon || high<-epsilon)return;
        if(!node.count){PlaneVisit(node.left,p,normal,length,out);PlaneVisit(node.right,p,normal,length,out);return;}
        for(std::size_t k=node.first;k<node.first+node.count;++k){const auto triangle=Triangle(m_binaryOrder[k]);
            bool allPositive=true,allNegative=true;
            for(int c=0;c<3;++c){const double d=Dot(Subtract(triangle[c],p),normal);
                if(!(d>epsilon))allPositive=false;
                if(!(d<-epsilon))allNegative=false;}
            if(!allPositive && !allNegative)out.push_back(static_cast<std::uint32_t>(k));}
    }

    std::array<Point,3> Triangle(std::size_t id)const{return {m_points[m_triangleStorage[id*3]],m_points[m_triangleStorage[id*3+1]],m_points[m_triangleStorage[id*3+2]]};}
    std::size_t Build(PagedArray<Node>& nodes,PagedArray<std::size_t>& order,std::size_t first,std::size_t count,const RoiOperationRequest& request)const{
        CheckCancelThrottled(request);Node node;node.bounds={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};node.first=first;node.count=count;
        for(std::size_t k=first;k<first+count;++k){if(k%1024==0)CheckCancelThrottled(request);for(const auto& p:Triangle(order[k]))for(int a=0;a<3;++a){node.bounds[a*2]=std::min(node.bounds[a*2],p[a]);node.bounds[a*2+1]=std::max(node.bounds[a*2+1],p[a]);}}
        const auto id=nodes.size();nodes.push_back(node);
        if(count>8){int axis=0;for(int a=1;a<3;++a)if(node.bounds[a*2+1]-node.bounds[a*2]>node.bounds[axis*2+1]-node.bounds[axis*2])axis=a;
            const auto middle=first+count/2;std::nth_element(order.begin()+first,order.begin()+middle,order.begin()+first+count,[&](auto a,auto b){const auto x=Triangle(a),y=Triangle(b);return x[0][axis]/3+x[1][axis]/3+x[2][axis]/3<y[0][axis]/3+y[1][axis]/3+y[2][axis]/3;});
            const auto left=Build(nodes,order,first,middle-first,request),right=Build(nodes,order,middle,first+count-middle,request);nodes[id].left=left;nodes[id].right=right;nodes[id].count=0;}
        return id;
    }
    static double BoxDistance(const std::array<double,6>& box,const Point& p){double sum=0;for(int a=0;a<3;++a){const double delta=std::max({box[a*2]-p[a],0.,p[a]-box[a*2+1]});sum+=delta*delta;}return std::sqrt(sum);}
    void Distance(std::size_t id,const Point& p,double& distance,const RoiOperationRequest& request)const{
        const auto& node=m_nodes[id];if(BoxDistance(node.bounds,p)>distance)return;CheckCancelThrottled(request);
        if(node.count){for(std::size_t k=node.first;k<node.first+node.count;++k){const auto t=Triangle(m_binaryOrder[k]);distance=std::min(distance,GetTriangleDistance(p,t[0],t[1],t[2]));}}
        else{auto first=node.left,second=node.right;if(BoxDistance(m_nodes[first].bounds,p)>BoxDistance(m_nodes[second].bounds,p))std::swap(first,second);Distance(first,p,distance,request);Distance(second,p,distance,request);}
    }
    void Hits(std::size_t id,const Point& p,const Point& ray,std::vector<double>& hits,const RoiOperationRequest& request)const{
        const auto& node=m_nodes[id];double low=0,high=INFINITY;
        for(int a=0;a<3;++a){const double pad=64*std::numeric_limits<double>::epsilon()*std::max({1.,std::abs(node.bounds[a*2]),std::abs(node.bounds[a*2+1])});
            double near=(node.bounds[a*2]-pad-p[a])/ray[a],far=(node.bounds[a*2+1]+pad-p[a])/ray[a];if(near>far)std::swap(near,far);low=std::max(low,near);high=std::min(high,far);if(low>high)return;}
        CheckCancelThrottled(request);
        if(!node.count){Hits(node.left,p,ray,hits,request);Hits(node.right,p,ray,hits,request);return;}
        for(std::size_t k=node.first;k<node.first+node.count;++k){const auto triangle=Triangle(m_binaryOrder[k]);const auto& a=triangle[0];const auto ab=Subtract(triangle[1],a),ac=Subtract(triangle[2],a),h=Cross(ray,ac);const double det=Dot(ab,h);
            if(std::abs(det)<=1e-14)continue;const auto q=Subtract(p,a);const double u=Dot(q,h)/det;if(u<0 || u>1)continue;
            const auto cross=Cross(q,ab);const double v=Dot(ray,cross)/det,t=Dot(ac,cross)/det;if(v>=0 && u+v<=1 && t>0)hits.push_back(t);}
    }
    // 零距离/带限查询的尺度余量：只用于保守剪枝，不进入结果。
    double Epsilon(const Point& p)const{double scale=1;for(int a=0;a<3;++a)scale=std::max(scale,std::abs(p[a]));
        for(int a=0;a<6;++a)scale=std::max(scale,std::abs(m_bounds[a]));return 1e-9*scale;}
    // 平面距离下界：点到三角形所在平面的距离 <= 点到三角形的最短距离，
    // 因此平面距离超过 limit 的三角形不可能贡献 <= limit 的原距离值。
    static double PlaneDistance(const Point& p,const std::array<Point,3>& triangle){
        const auto ab=Subtract(triangle[1],triangle[0]),ac=Subtract(triangle[2],triangle[0]);
        const auto normal=Cross(ab,ac);const double area=Dot(normal,normal);
        if(!(area>0))return 0;return std::abs(Dot(Subtract(p,triangle[0]),normal))/std::sqrt(area);
    }
    void SurfaceZero(std::size_t id,const Point& p,const RoiOperationRequest& request,bool& found)const{
        if(found)return;const auto& node=m_nodes[id];const double epsilon=Epsilon(p);
        // 原距离为 0 的点必在三角形内（含舍入余量），盒子距离大于该余量即可跳过。
        if(BoxDistance(node.bounds,p)>epsilon)return;
        CheckCancelThrottled(request);
        if(node.count){
            for(std::size_t k=node.first;k<node.first+node.count;++k){const auto triangle=Triangle(m_binaryOrder[k]);
                const auto ab=Subtract(triangle[1],triangle[0]),ac=Subtract(triangle[2],triangle[0]);
                const auto normal=Cross(ab,ac);const double area=Dot(normal,normal);
                // 平面分支为 |ap·n|/sqrt(area)：只有 |ap·n| 在舍入尺度内才可能恰为 0。
                if(!(std::abs(Dot(Subtract(p,triangle[0]),normal))<=epsilon*(area>0?std::sqrt(area):0.0)+std::numeric_limits<double>::denorm_min()))continue;
                if(GetTriangleDistance(p,triangle[0],triangle[1],triangle[2])==0){found=true;return;}}
            return;
        }
        auto first=node.left,second=node.right;
        if(BoxDistance(m_nodes[first].bounds,p)>BoxDistance(m_nodes[second].bounds,p))std::swap(first,second);
        SurfaceZero(first,p,request,found);SurfaceZero(second,p,request,found);
    }
    void SurfaceWithin(std::size_t id,const Point& p,double limit,const RoiOperationRequest& request,bool& found)const{
        if(found)return;const auto& node=m_nodes[id];const double epsilon=Epsilon(p);
        if(BoxDistance(node.bounds,p)>limit+epsilon)return;
        CheckCancelThrottled(request);
        if(node.count){
            for(std::size_t k=node.first;k<node.first+node.count;++k){const auto triangle=Triangle(m_binaryOrder[k]);
                if(PlaneDistance(p,triangle)>limit+epsilon)continue;
                if(GetTriangleDistance(p,triangle[0],triangle[1],triangle[2])<=limit){found=true;return;}}
            return;
        }
        auto first=node.left,second=node.right;
        if(BoxDistance(m_nodes[first].bounds,p)>BoxDistance(m_nodes[second].bounds,p))std::swap(first,second);
        SurfaceWithin(first,p,limit,request,found);SurfaceWithin(second,p,limit,request,found);
    }
    // 普通 Layer 的距离路径只建 m_order/Quad；边表/闭合/二叉 BVH 延迟到真正需要时。
    // call_once 的首次异常允许后续重试；局部容器失败时销毁，不发布半成品。
    void EnsureTopology(const RoiOperationRequest& request)const{
        std::call_once(m_topologyOnce,[&]{
            PagedArray<std::array<std::uint64_t,2>> edges;
            const auto triangleCount=GetTriangleCount();
            for(std::size_t t=0;t<triangleCount;++t){
                CheckCancelThrottled(request);
                const auto base=t*3;for(int e=0;e<3;++e){
                    auto a=m_triangleStorage[base+e],b=m_triangleStorage[base+(e+1)%3];
                    if(a>b)std::swap(a,b);edges.push_back({a,b});
                }
            }
            SortPagedArray(edges,std::less<std::array<std::uint64_t,2>>{},[&]{CheckCancelThrottled(request);});
            bool closed=triangleCount!=0;
            for(std::size_t first=0;first<edges.size();){CheckCancelThrottled(request);auto end=first+1;while(end<edges.size() && edges[end]==edges[first])++end;if(end-first!=2)closed=false;first=end;}
            m_closed=closed;
        });
    }
    void EnsureBinary(const RoiOperationRequest& request)const{
        std::call_once(m_binaryOnce,[&]{
            PagedArray<std::size_t> order;order.ResizeUninitialized(m_order.size());
            for(std::size_t i=0;i<order.size();++i)order[i]=m_order[i];
            PagedArray<Node> nodes;
            if(!order.empty())Build(nodes,order,0,order.size(),request);
            m_binaryOrder=std::move(order);m_nodes=std::move(nodes);
        });
    }
    struct QuadBuilt final {std::uint32_t id=0,first=0;bool leaf=false;std::uint32_t triangles=0;std::array<double,6> bounds{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};};
    // 距离 QBVH 惰性构建：只有实际做距离阈值查询时才付构建成本（同时避免 Interior 变慢）。
    bool EnsureQuad(const RoiOperationRequest& request)const{
        if(m_quadRoot.load(std::memory_order_acquire)!=std::numeric_limits<std::uint32_t>::max())return true;
        std::lock_guard<std::mutex> lock(m_quadMutex);
        if(m_quadRoot.load(std::memory_order_relaxed)!=std::numeric_limits<std::uint32_t>::max())return true;
        if(m_order.empty())return false;
        std::vector<Quad> quads;std::vector<std::size_t> order(m_order.size());
        for(std::size_t i=0;i<order.size();++i)order[i]=m_order[i];
        const auto built=BuildQuadParallel(quads,order,request);
        m_quads=std::move(quads);m_quadOrder=std::move(order);m_quadRoot.store(built.id,std::memory_order_release);
        return true;
    }
    QuadBuilt BuildQuad(std::vector<Quad>& quads,std::vector<std::size_t>& order,std::size_t first,std::size_t count,const RoiOperationRequest& request)const{
        CheckCancelThrottled(request);
        QuadBuilt result;std::array<double,6> bounds=result.bounds;
        for(std::size_t k=first;k<first+count;++k){const auto triangle=Triangle(order[k]);
            for(const auto& p:triangle)for(int a=0;a<3;++a){bounds[a*2]=std::min(bounds[a*2],p[a]);bounds[a*2+1]=std::max(bounds[a*2+1],p[a]);}}
        result.bounds=bounds;
        const auto id=static_cast<std::uint32_t>(quads.size());quads.push_back(Quad{});result.id=id;
        if(count<=8){
            result.leaf=true;result.triangles=static_cast<std::uint32_t>(count);result.first=static_cast<std::uint32_t>(first);
            auto& node=quads[id];
            for(int a=0;a<3;++a){const float low=std::nextafterf(static_cast<float>(bounds[a*2]),-INFINITY);
                const float high=std::nextafterf(static_cast<float>(bounds[a*2+1]),INFINITY);
                for(int c=0;c<4;++c){node.minimum[a][c]=low;node.maximum[a][c]=high;}}
            node.child[0]=static_cast<std::uint32_t>(first);node.count[0]=static_cast<std::uint32_t>(count);
            for(int c=1;c<4;++c){node.child[c]=std::numeric_limits<std::uint32_t>::max();node.count[c]=0;}
            return result;
        }
        int axis=0;for(int a=1;a<3;++a)if(bounds[a*2+1]-bounds[a*2]>bounds[axis*2+1]-bounds[axis*2])axis=a;
        const auto keyOf=[&](std::size_t triangleId){const auto triangle=Triangle(triangleId);
            return triangle[0][axis]/3+triangle[1][axis]/3+triangle[2][axis]/3;};
        std::size_t starts[5]={first};std::size_t low=first,high=first+count;
        for(int c=0;c<3;++c){const auto cut=low+(high-low)/4;
            std::nth_element(order.begin()+low,order.begin()+cut,order.begin()+high,
                [&](std::size_t a,std::size_t b){return keyOf(a)<keyOf(b);});
            starts[c+1]=cut;low=cut;high=first+count;}
        starts[4]=first+count;
        for(int c=0;c<4;++c){
            const auto size=starts[c+1]-starts[c];
            auto& node=quads[id];
            if(!size){node.child[c]=std::numeric_limits<std::uint32_t>::max();node.count[c]=0;
                for(int a=0;a<3;++a){node.minimum[a][c]=INFINITY;node.maximum[a][c]=-INFINITY;}
                continue;}
            const auto child=BuildQuad(quads,order,starts[c],size,request);
            auto& owner=quads[id];
            owner.child[c]=child.leaf?child.first:child.id;owner.count[c]=child.leaf?child.triangles:0;
            for(int a=0;a<3;++a){owner.minimum[a][c]=std::nextafterf(static_cast<float>(child.bounds[a*2]),-INFINITY);
                owner.maximum[a][c]=std::nextafterf(static_cast<float>(child.bounds[a*2+1]),INFINITY);}
        }
        return result;
    }
    QuadBuilt BuildQuadGroup(std::vector<Quad>& quads,const std::vector<QuadBuilt>& children)const{
        Quad node{};std::array<double,6> bounds{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
        for(int c=0;c<4;++c){
            if(c<static_cast<int>(children.size())){
                const auto& child=children[static_cast<std::size_t>(c)];
                node.child[c]=child.leaf?child.first:child.id;
                node.count[c]=child.leaf?child.triangles:0;
                for(int a=0;a<3;++a){
                    bounds[a*2]=std::min(bounds[a*2],child.bounds[a*2]);
                    bounds[a*2+1]=std::max(bounds[a*2+1],child.bounds[a*2+1]);
                    node.minimum[a][c]=std::nextafterf(static_cast<float>(child.bounds[a*2]),-INFINITY);
                    node.maximum[a][c]=std::nextafterf(static_cast<float>(child.bounds[a*2+1]),INFINITY);
                }
            }else{
                node.child[c]=std::numeric_limits<std::uint32_t>::max();node.count[c]=0;
                for(int a=0;a<3;++a){node.minimum[a][c]=INFINITY;node.maximum[a][c]=-INFINITY;}
            }
        }
        const auto id=static_cast<std::uint32_t>(quads.size());quads.push_back(node);
        QuadBuilt result;result.id=id;result.bounds=bounds;result.leaf=false;result.triangles=0;return result;
    }
    // 顶层 16 分片并行构建局部 4 叉树，再合并为 4 个中间节点 + 根；叶子 child 是
    // m_quadOrder 偏移，内部 child 是 m_quads 节点偏移，合并时分别处理。
    QuadBuilt BuildQuadParallel(std::vector<Quad>& quads,std::vector<std::size_t>& order,const RoiOperationRequest& request)const{
        const auto count=order.size();
        const auto workers=std::min<std::size_t>(16,GetParallelWorkers(16));
        if(workers<2 || count<=64)return BuildQuad(quads,order,0,count,request);
        std::array<double,6> bounds{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
        for(std::size_t k=0;k<count;++k){if(k%1024==0)CheckCancel(request);const auto triangle=Triangle(order[k]);for(const auto& p:triangle)for(int a=0;a<3;++a){bounds[a*2]=std::min(bounds[a*2],p[a]);bounds[a*2+1]=std::max(bounds[a*2+1],p[a]);}}
        int axis=0;for(int a=1;a<3;++a)if(bounds[a*2+1]-bounds[a*2]>bounds[axis*2+1]-bounds[axis*2])axis=a;
        const auto keyOf=[&](std::size_t triangleId){const auto triangle=Triangle(triangleId);return triangle[0][axis]/3+triangle[1][axis]/3+triangle[2][axis]/3;};
        std::array<std::size_t,17> starts{};starts[0]=0;
        for(std::size_t i=1;i<workers;++i){const auto cut=i*count/workers;std::nth_element(order.begin()+starts[i-1],order.begin()+cut,order.end(),[&](auto a,auto b){return keyOf(a)<keyOf(b);});starts[i]=cut;}
        starts[workers]=count;
        std::vector<std::vector<Quad>> local(workers);std::vector<QuadBuilt> roots(workers);std::vector<std::exception_ptr> errors(workers);
        // 与扫描 4178-4214 同口径：主线程轮询 cancel/deadline 并设置共享 stop；
        // shard 线程只通过 stop/deadline 退出，不调用原 request 的取消回调。
        std::atomic<bool> stop{false};
        std::atomic<int> failure{0};
        std::atomic<std::size_t> finished{0};
        RoiOperationRequest threaded=request;
        threaded.getCancelled=[&stop]{return stop.load(std::memory_order_relaxed);};
        std::vector<std::thread> pool;
        try{
            for(std::size_t i=0;i<workers;++i){
                if(starts[i]>=starts[i+1])continue;
                pool.emplace_back([&,i]{
                    try{roots[i]=BuildQuad(local[i],order,starts[i],starts[i+1]-starts[i],threaded);}
                    catch(const Failure& error){
                        errors[i]=std::current_exception();
                        int expected=0;failure.compare_exchange_strong(expected,int(error.error));
                        stop.store(true,std::memory_order_relaxed);
                    }catch(...){
                        errors[i]=std::current_exception();
                        int expected=0;failure.compare_exchange_strong(expected,int(RoiError::InvalidRequest));
                        stop.store(true,std::memory_order_relaxed);
                    }
                    finished.fetch_add(1,std::memory_order_relaxed);
                });
            }
        }catch(...){stop.store(true,std::memory_order_relaxed);for(auto& thread:pool)if(thread.joinable())thread.join();throw;}
        const int cancelled=WaitWorkersWithCancel(pool,finished,pool.size(),request,stop,failure);
        for(auto& thread:pool)thread.join();
        if(cancelled)throw Failure{cancelled==1?RoiError::Cancelled:RoiError::DeadlineExceeded,
            cancelled==1?"ROI operation cancelled.":"ROI operation deadline exceeded."};
        for(auto& error:errors)if(error)std::rethrow_exception(error);
        std::vector<QuadBuilt> shardResults(workers);std::vector<bool> hasShard(workers,false);
        for(std::size_t i=0;i<workers;++i){
            if(starts[i]>=starts[i+1])continue;
            const auto base=static_cast<std::uint32_t>(quads.size());
            for(auto node:local[i]){
                for(int c=0;c<4;++c)if(node.count[c]==0 && node.child[c]!=std::numeric_limits<std::uint32_t>::max())node.child[c]+=base;
                quads.push_back(node);
            }
            auto root=roots[i];if(!root.leaf)root.id+=base;
            shardResults[i]=root;hasShard[i]=true;
        }
        std::vector<QuadBuilt> groups;
        for(int group=0;group<4;++group){
            std::vector<QuadBuilt> children;
            for(int index=group*4;index<(group+1)*4;++index)if(index<static_cast<int>(workers)&&hasShard[static_cast<std::size_t>(index)])children.push_back(shardResults[static_cast<std::size_t>(index)]);
            groups.push_back(BuildQuadGroup(quads,children));
        }
        return BuildQuadGroup(quads,groups);
    }
    static void QuadDistancesSquared(const Quad& node,const Point& p,double out[4]){
#if defined(_MSC_VER) && defined(__AVX2__)
        const __m256d px=_mm256_set1_pd(p[0]),py=_mm256_set1_pd(p[1]),pz=_mm256_set1_pd(p[2]);
        const __m256d zero=_mm256_setzero_pd();__m256d sum=zero;
        for(int a=0;a<3;++a){const __m256d point=a==0?px:(a==1?py:pz);
            const __m256d low=_mm256_cvtps_pd(_mm_loadu_ps(node.minimum[a]));
            const __m256d high=_mm256_cvtps_pd(_mm_loadu_ps(node.maximum[a]));
            __m256d delta=_mm256_max_pd(_mm256_sub_pd(low,point),_mm256_sub_pd(point,high));
            delta=_mm256_max_pd(delta,zero);sum=_mm256_add_pd(sum,_mm256_mul_pd(delta,delta));}
        _mm256_storeu_pd(out,sum);
#else
        for(int c=0;c<4;++c){double sum=0;for(int a=0;a<3;++a){const double low=node.minimum[a][c],high=node.maximum[a][c];
            const double delta=std::max({low-p[a],0.,p[a]-high});sum+=delta*delta;}out[c]=sum;}
#endif
    }
    void SurfaceWithinQuad(std::uint32_t id,const Point& p,double limit,const RoiOperationRequest& request,bool& found)const{
        if(found)return;
        const auto& node=m_quads[id];
        const double epsilon=Epsilon(p);const double limitWithEpsilon=limit+epsilon;
        const double limitSquared=limitWithEpsilon*limitWithEpsilon;
        double squared[4];QuadDistancesSquared(node,p,squared);
        int order[4]={0,1,2,3};bool present[4];
        for(int c=0;c<4;++c){present[c]=node.count[c]!=0 || node.child[c]!=std::numeric_limits<std::uint32_t>::max();if(!present[c])squared[c]=INFINITY;}
        for(int a=1;a<4;++a)for(int b=a;b>0 && squared[order[b-1]]>squared[order[b]];--b)std::swap(order[b-1],order[b]);
        for(int k=0;k<4;++k){const int c=order[k];if(!present[c]||squared[c]>limitSquared)break;
            if(node.count[c]){
                CheckCancelThrottled(request);
                for(std::uint32_t offset=0;offset<node.count[c];++offset){const auto triangle=Triangle(m_quadOrder[std::size_t(node.child[c])+offset]);
                    if(PlaneDistance(p,triangle)>limitWithEpsilon)continue;
                    if(GetTriangleDistance(p,triangle[0],triangle[1],triangle[2])<=limit){found=true;return;}}
            }else SurfaceWithinQuad(node.child[c],p,limit,request,found);
            if(found)return;}
    }
    MeshReadArray<std::uint64_t> m_triangles;
    PagedArray<std::uint64_t> m_triangleStorage;
    PagedArray<Point> m_points;PagedArray<std::size_t> m_order;
    mutable PagedArray<std::size_t> m_binaryOrder;mutable PagedArray<Node> m_nodes;
    std::array<double,6> m_bounds;mutable bool m_closed=false;
    mutable std::once_flag m_topologyOnce,m_binaryOnce;
    mutable std::vector<Quad> m_quads;mutable std::vector<std::size_t> m_quadOrder;mutable std::atomic<std::uint32_t> m_quadRoot{std::numeric_limits<std::uint32_t>::max()};mutable std::mutex m_quadMutex;
};

// ROI 网格索引的有界缓存：网格发布后不可变，同一 payload 与变换可复用。
// 键只持 weak payload，不延长图数据寿命；容量 4 按最近使用淘汰，索引由缓存
// 强持有，重复查询不再重建大网格结构。修订释放（DataGraphStore 退休/卸载）
// 通过生命周期注册表即时清槽，索引及其文件后备存储不再滞留到 LRU 淘汰。
class RoiMeshIndexCache final {
    class Observer final : public DataInternal::RevisionLifetime::ReleaseObserver {
    public:
        explicit Observer(RoiMeshIndexCache& cache) : m_cache(cache) {}
        void OnRevisionRetired(const DataRevisionRef& revision) noexcept override
        {
            m_cache.EraseRevision(revision);
        }
    private:
        RoiMeshIndexCache& m_cache;
    };
public:
    RoiMeshIndexCache()
        : m_observer(std::make_shared<Observer>(*this))
    {
        DataInternal::RevisionLifetime::AddReleaseObserver(m_observer);
    }
    ~RoiMeshIndexCache()
    {
        // 先注销再清槽：静态析构顺序下注册表可能先/后销毁，注销保证不再回调。
        DataInternal::RevisionLifetime::RemoveReleaseObserver(m_observer.get());
        Clear();
    }
    RoiMeshIndexCache(const RoiMeshIndexCache&) = delete;
    RoiMeshIndexCache& operator=(const RoiMeshIndexCache&) = delete;

    std::shared_ptr<const RoiMeshIndex> Get(const DataSnapshot& data,
        const RoiMeshParams& params, const RoiOperationRequest& request)
    {
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            for (auto& entry : m_entries) {
                if (!GetLiveLocked(entry)) { ResetEntry(entry); continue; }
                if (entry.transform != params.meshToSource) continue;
                const auto payload = entry.payload.lock();
                if (!payload || payload.get() != data->payload.get()) continue;
                entry.stamp = ++m_clock;
                return entry.index;
            }
        }
        // 构建不使用缓存锁；并发重复构建结果等价，回写时就地归并同键条目。
        const auto& mesh = dynamic_cast<const SurfaceMeshPayload&>(*data->payload);
        auto prepared = std::make_shared<const RoiMeshIndex>(
            mesh, params.meshToSource, request);
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            // 作用域修订在构建期间退休/释放时不回写；若通知发生在本检查之后，
            // 观察者会阻塞在本锁上并在插入后立即清槽。
            if (GetDataEntityIdValid(data->lifetimeScope)) {
                const auto lifetime = DataInternal::RevisionLifetime::Get(data);
                if (!lifetime || !lifetime->GetIsPublished()) return prepared;
            }
            // 同 (payload, meshToSource) 的并发插入就地覆写，避免同键占多个槽。
            for (auto& entry : m_entries) {
                if (!GetLiveLocked(entry)) continue;
                if (entry.transform != params.meshToSource) continue;
                const auto payload = entry.payload.lock();
                if (!payload || payload.get() != data->payload.get()) continue;
                entry.revision = data->self;
                entry.index = prepared;
                entry.stamp = ++m_clock;
                return prepared;
            }
            auto* slot = static_cast<Entry*>(nullptr);
            for (auto& entry : m_entries) {
                if (!GetLiveLocked(entry)) { ResetEntry(entry); slot = &entry; break; }
            }
            if (!slot) {
                slot = &m_entries[0];
                for (auto& entry : m_entries)
                    if (entry.stamp < slot->stamp) slot = &entry;
            }
            slot->payload = data->payload;
            slot->revision = data->self;
            slot->transform = params.meshToSource;
            slot->index = prepared;
            slot->stamp = ++m_clock;
        }
        return prepared;
    }

    // 当前有效缓存条目数；仅供仓内诊断/单测核对释放时机。
    std::size_t GetCount() const noexcept
    {
        try {
            const std::lock_guard<std::mutex> lock(m_mutex);
            std::size_t count = 0;
            for (const auto& entry : m_entries)
                if (GetLiveLocked(entry)) ++count;
            return count;
        }
        catch (...) {
            return 0;
        }
    }
private:
    struct Entry final {
        std::weak_ptr<const IDataPayload> payload;
        DataRevisionRef revision{};
        std::array<double,16> transform{};
        std::shared_ptr<const RoiMeshIndex> index;
        std::uint64_t stamp = 0;
    };
    static bool GetLiveLocked(const Entry& entry) noexcept
    {
        return entry.index && !entry.payload.expired();
    }
    static void ResetEntry(Entry& entry) noexcept
    {
        entry.index.reset();
        entry.payload.reset();
        entry.revision = {};
        entry.transform = {};
        entry.stamp = 0;
    }
    void EraseRevision(const DataRevisionRef& revision) noexcept
    {
        try {
            const std::lock_guard<std::mutex> lock(m_mutex);
            for (auto& entry : m_entries)
                if (entry.revision == revision || entry.payload.expired())
                    ResetEntry(entry);
        }
        catch (...) {
        }
    }
    void Clear() noexcept
    {
        try {
            const std::lock_guard<std::mutex> lock(m_mutex);
            for (auto& entry : m_entries) ResetEntry(entry);
        }
        catch (...) {
        }
    }
    std::shared_ptr<Observer> m_observer;
    mutable std::mutex m_mutex;
    std::array<Entry,4> m_entries{};
    std::uint64_t m_clock = 0;
};
RoiMeshIndexCache& GetRoiMeshIndexCache()
{
    static RoiMeshIndexCache cache;
    return cache;
}
} // namespace

#if defined(MVVCVTK_ROI_DIAGNOSTICS)
std::size_t RoiOperationDiagnostics::GetMeshIndexCacheCount()
{
    return GetRoiMeshIndexCache().GetCount();
}
#endif

namespace {
std::string RevisionText(const DataRevisionRef& ref){std::ostringstream text;text<<std::hex<<std::setfill('0');for(auto byte:ref.entityId.bytes)text<<std::setw(2)<<unsigned(byte);text<<':'<<std::dec<<ref.generation;return text.str();}
std::uint64_t HashDefinition(const RoiDefinition&);
DataProvenance GetOperationProvenance(const RoiOperationRequest& request)
{
    std::ostringstream text;text.imbue(std::locale::classic());text<<std::setprecision(17);
    text<<"source="<<RevisionText(request.source)<<";target="<<(request.target?RevisionText(*request.target):"new")<<";output="<<int(request.output)<<";";
    std::string operation;const auto values=[&](const auto& list){for(const auto& value:list)text<<value<<',';};
    std::visit([&](const auto& p){using T=std::decay_t<decltype(p)>;
        if constexpr(std::is_same_v<T,RoiBooleanParams>){operation="boolean";text<<int(p.operation);for(const auto& operand:p.operands)text<<';'<<RevisionText(operand);}
        else if constexpr(std::is_same_v<T,RoiMorphologyParams>){operation="morphology";text<<int(p.operation)<<';'<<p.radius<<';'<<int(p.unit);if(p.kernel)text<<";kernel="<<int(*p.kernel);if(p.refinement)text<<";refinement="<<p.refinement->searchDistanceMm<<','<<p.refinement->gradientThreshold;if(p.smoothing)text<<";smoothing="<<p.smoothing->strength;}
        else if constexpr(std::is_same_v<T,RoiComponentParams>){operation="components";text<<int(p.operation)<<';'<<int(p.connectivity)<<';'<<p.minimumVolume<<';'<<p.maximumHoleVolume<<';'<<p.keepInput<<';';values(p.labels);}
        else if constexpr(std::is_same_v<T,RoiThresholdParams>){operation=p.mode==RoiThresholdMode::SeedGrow?"seed-grow":p.mode==RoiThresholdMode::Threshold?"threshold":p.mode==RoiThresholdMode::AdaptiveRectangle?"adaptive-rectangle":p.mode==RoiThresholdMode::AdaptivePolygon?"adaptive-polygon":p.mode==RoiThresholdMode::AdaptiveLine?"adaptive-line":p.mode==RoiThresholdMode::Crack?"crack":"invalid-gray-"+std::to_string(int(p.mode));values(p.range);text<<';'<<int(p.connectivity)<<';';for(const auto& seed:p.seeds){values(seed);text<<';';}
            if(p.grow){const auto& g=*p.grow;text<<"grow;"<<int(g.mode)<<';'<<g.tolerancePercent<<';'<<g.localRadiusVoxels<<';';
                if(g.maximumRadiusMm)text<<"radius="<<*g.maximumRadiusMm;else text<<"unlimited";text<<';';
                if(g.slice)text<<"slice="<<g.slice->axis<<','<<g.slice->index;else text<<"3d";text<<';';
                for(const auto& ref:GetThresholdInputs(p))text<<RevisionText(ref)<<';';text<<"domain="<<(g.domain?RevisionText(*g.domain):"none")<<';';}
            if(p.adaptive){const auto& a=*p.adaptive;text<<"adaptive;"<<a.isoValue<<';'<<a.iterations<<';'<<a.voidSizeVoxels<<';'<<a.searchDistanceMm<<';'<<a.edgeThreshold<<';'<<a.smoothing<<';'<<a.lineRadiusMm<<';';if(a.initialPrimitive)text<<HashDefinition({request.source,{{RoiNodeKind::Primitive,*a.initialPrimitive}}});}
            if(p.crack){const auto& c=*p.crack;text<<"crack;"<<int(c.type)<<';'<<c.qualityThreshold<<';';if(c.indexBounds)values(*c.indexBounds);text<<';'<<(c.seedRoi?RevisionText(*c.seedRoi):"input");}}
        else if constexpr(std::is_same_v<T,RoiInvertParams>){operation="invert";text<<(p.domain?RevisionText(*p.domain):"source-domain");}
        else if constexpr(std::is_same_v<T,RoiClearParams>)operation="clear";
        else if constexpr(std::is_same_v<T,RoiTransformParams>){operation=p.rasterize?"transform-resample":"transform-analytic";values(p.sourceToTarget);text<<';'<<(p.targetSource?RevisionText(*p.targetSource):"same-source");
            if(p.labelPolicy!=RoiTransformLabelPolicy::BinaryOne || p.geometryPolicy!=RoiTransformGeometryPolicy::Legacy || p.domainPolicy!=RoiTransformDomainPolicy::Legacy)
                text<<";transform-policy-v1;"<<int(p.labelPolicy)<<';'<<int(p.geometryPolicy)<<';'<<int(p.domainPolicy);}
        else {operation="mesh-selection";text<<int(p.mode)<<';'<<p.inward<<';'<<p.outward<<';'<<p.hasOrientation<<';';values(p.meshToSource);text<<';'<<RevisionText(p.mesh);}
    },request.params);
    return {"Host.Roi",operation,"3",text.str()};
}
std::uint64_t HashDefinition(const RoiDefinition& d){
    std::uint64_t h=1469598103934665603ULL;
    const auto hash=[&](const auto& value){const auto* bytes=reinterpret_cast<const unsigned char*>(&value);for(std::size_t i=0;i<sizeof(value);++i){h^=bytes[i];h*=1099511628211ULL;}};
    for(auto byte:d.source.entityId.bytes)hash(byte);hash(d.source.generation);
    for(const auto& n:d.nodes){hash(n.kind);hash(n.left);hash(n.right);const auto& p=n.primitive;hash(p.shape);hash(p.boundaryPolicy);hash(p.radius);hash(p.height);hash(p.depth);hash(p.origin);hash(p.normal);hash(p.localToSource);hash(p.sourceToView);hash(p.viewToClip);
        if(p.mask){for(auto byte:p.mask->entityId.bytes)hash(byte);hash(p.mask->generation);}hash(p.labels.size());for(auto label:p.labels)hash(label);if(p.roundedRectangle){hash(std::uint64_t(0x726f756e64));hash(p.roundedRectangle->halfSize);hash(p.roundedRectangle->radius);}
        hash(p.contours.size());for(const auto& ring:p.contours){hash(ring.size());for(const auto& point:ring)hash(point);}hash(p.path.size());for(const auto& point:p.path)hash(point);
        const auto identity=reinterpret_cast<std::uintptr_t>(p.voxels.get());hash(identity);
        if(!n.domainConstraints.empty()){hash(std::uint64_t(0x646f6d61696e));hash(n.domainConstraints.size());for(const auto& domain:n.domainConstraints){hash(domain.extent);hash(domain.sourceToIndex);hash(domain.validity.size());for(auto byte:domain.validity)hash(byte);}}
    }return h;
}
std::string PreparedSignature(const RoiOperationRequest& request,const RoiOperationResult& result){
    // 输出身份不参与几何计算；输入、算法参数和候选几何仍全部绑定。
    auto geometryRequest=request;geometryRequest.output=RoiOutputMode::CreateNew;
    const auto provenance=GetOperationProvenance(geometryRequest);std::ostringstream text;text<<provenance.operationId<<';'<<provenance.canonicalParameters<<';';
    if(request.input)text<<HashDefinition(*request.input);text<<';';
    for(const auto& roi:result.rois)text<<HashDefinition(roi.definition)<<',';text<<';';for(auto count:result.componentVoxelCounts)text<<count<<',';
    return text.str();
}

}
// Per-row run sink for the rasterized transform. The predicate stays per
// voxel; only the Cells insertion is coalesced into x-runs. Constant memory.
struct TransformRunSink final {
    Cells& cells;std::int64_t y=0,z=0,first=1,last=0;
    bool active()const noexcept{return last>=first;}
    void flush(){if(last>=first)cells.InsertRun({first,y,z},last);first=1;last=0;}
    void add(const Index& i,bool selected){
        if(!selected){flush();return;}
        if(last+1==i[0] && y==i[1] && z==i[2])last=i[0];
        else{flush();first=i[0];last=i[0];y=i[1];z=i[2];}
    }
};
namespace FeatureInternal {
std::string ComputeRoiPreparedSignature(
    const RoiOperationRequest& request, const RoiOperationResult& result)
{
    return PreparedSignature(request, result);
}
} // namespace FeatureInternal

RoiOperationResult RoiService::GetOperation(const DataGraphSnapshot& graph,const RoiOperationRequest& requested)
{
    RoiOperationResult result;
    try {
        const auto& request=requested;
        CheckCancel(request);Require(graph.view!=nullptr,RoiError::Unavailable,"ROI graph is unavailable.");
        const auto source=graph.view->GetData(request.source);Require(source!=nullptr,RoiError::MissingInput,"ROI source is missing.");
        const auto* image=dynamic_cast<const ImageGrid3DPayload*>(source->payload.get());
        RoiReadSnapshot target;if (request.target) target=GetRead(graph,*request.target,request.source);
        if (request.input) {
            Require(request.input->source==request.source,RoiError::SourceMismatch,"ROI preview uses a different source.");
            auto preview=RoiEvaluator::GetPreview(graph,*request.input);
            Require(preview.error==RoiError::None && preview.roi,preview.error,"ROI preview cannot be read.");target=std::move(preview.roi);
        }
        const auto targetQuery=target?target->GetQuery():RoiQueryResult{};
        if(target)Require(targetQuery.error==RoiError::None && targetQuery.query,targetQuery.error,"ROI query preparation failed.");
        RoiMetadata metadata=request.metadata;
        if (metadata.name.empty() && request.target) {const auto descriptor=GetDescriptor(graph,*request.target);if (descriptor) metadata=descriptor->metadata;}
        if (metadata.name.empty()) metadata.name="ROI";
        auto add=[&](RoiDefinition definition,std::string suffix={}) {
            auto named=metadata;
            if(named.name.size()+suffix.size()>256){
                const auto length=256-suffix.size();auto end=std::min(length,named.name.size());
                while(end && end<named.name.size() && (static_cast<unsigned char>(named.name[end])&0xc0)==0x80)--end;
                named.name.resize(end);
            }
            named.name+=suffix;result.rois.push_back({{}, {},std::move(definition),std::move(named),0});
        };
        std::visit([&](const auto& params) {
            using T=std::decay_t<decltype(params)>;
            if constexpr (std::is_same_v<T,RoiBooleanParams>) {
                Require(!params.operands.empty() || target,RoiError::InvalidRequest,"ROI operands are empty.");
                const auto kind=params.operation==RoiBooleanOperation::Union ? RoiNodeKind::Union:params.operation==RoiBooleanOperation::Intersection ? RoiNodeKind::Intersection:RoiNodeKind::Difference;
                Require(params.operation==RoiBooleanOperation::Union || params.operation==RoiBooleanOperation::Intersection || params.operation==RoiBooleanOperation::Difference,RoiError::InvalidRequest,"Invalid ROI boolean operation.");
                RoiDefinition definition=target ? target->GetDefinition():GetDefinition(graph,params.operands.front(),request.source);
                for (std::size_t i=target ? 0:1;i<params.operands.size();++i) definition=Combine(std::move(definition),GetDefinition(graph,params.operands[i],request.source),kind);
                add(std::move(definition));
            } else if constexpr (std::is_same_v<T,RoiInvertParams>) {
                Require(target!=nullptr,RoiError::MissingInput,"ROI target is required.");
                RoiDefinition domain=params.domain ? GetDefinition(graph,*params.domain,request.source):RoiDefinition{request.source,{{RoiNodeKind::SourceDomain}}};
                add(Combine(std::move(domain),target->GetDefinition(),RoiNodeKind::Difference));
            } else if constexpr (std::is_same_v<T,RoiClearParams>) {
                add({request.source,{{RoiNodeKind::Empty}}});
            } else {
                Require(image && image->GetValid(),RoiError::UnsupportedRoi,"This ROI operation requires a valid image grid.");
                const auto& grid=image->GetGeometry();
                if constexpr (std::is_same_v<T,RoiMorphologyParams>) {
                    Require(target!=nullptr,RoiError::MissingInput,"ROI target is required.");
                    if(params.operation==RoiMorphologyOperation::Refinement){
                        Require(image->GetComponentCount()==1,RoiError::InvalidRequest,"Refinement needs scalar data.");
                        Require(!params.smoothing && !params.kernel,RoiError::InvalidRequest,"Refinement does not use a morphology kernel.");
                        const auto controls=params.refinement.value_or(RoiRefinementParams{});
                        Require(std::isfinite(controls.searchDistanceMm) && controls.searchDistanceMm>=0 && std::isfinite(controls.gradientThreshold) && controls.gradientThreshold>=0,RoiError::InvalidRequest,"Invalid refinement controls.");
                        if(controls.searchDistanceMm==0)add(target->GetDefinition());else add(GetVoxelDefinition(request.source,GetRefinedCells(*image,target,controls,request)));return;
                    }
                    if(params.operation==RoiMorphologyOperation::Smoothing){
                        Require(!params.refinement && !params.kernel,RoiError::InvalidRequest,"Smoothing does not use a morphology kernel.");
                        const auto controls=params.smoothing.value_or(RoiSmoothingParams{});Require(std::isfinite(controls.strength) && controls.strength>=0,RoiError::InvalidRequest,"Invalid smoothing strength.");
                        if(controls.strength==0)add(target->GetDefinition());else add(GetVoxelDefinition(request.source,GetSmoothedCells(*image,target,controls,request)));return;
                    }
                    Require(!params.refinement && !params.smoothing,RoiError::InvalidRequest,"Boundary options require Refinement or Smoothing mode.");

                    Require(target!=nullptr,RoiError::MissingInput,"ROI target is required.");
                    auto cells=GetCells(*image,target,request);const auto kernel=GetKernel(grid,params,request);
                    const auto plan=GetMorphEdtPlan(grid,params,request);
                    // 域外非成员延拓；两步中间结果不裁剪，避免源边界及块接缝改变闭合结果。
                    switch (params.operation) {
                    case RoiMorphologyOperation::Dilate:cells=ApplyMorph(cells,kernel,plan,true,true,grid,request);break;
                    case RoiMorphologyOperation::Erode:cells=ApplyMorph(cells,kernel,plan,false,false,grid,request);break;
                    case RoiMorphologyOperation::Open:{MorphEdtScratch scratch;cells=ApplyMorph(ApplyMorph(cells,kernel,plan,false,false,grid,request,&scratch),kernel,plan,true,true,grid,request,&scratch);break;}
                    case RoiMorphologyOperation::Close:{MorphEdtScratch scratch;cells=ApplyMorph(ApplyMorph(cells,kernel,plan,true,false,grid,request,&scratch),kernel,plan,false,false,grid,request,&scratch);break;}
                    default:throw Failure{RoiError::InvalidRequest,"Invalid ROI morphology operation."};
                    }
                    cells=ClipSourceDomain(cells,*image,request);
                    add(GetVoxelDefinition(request.source,cells));
                } else if constexpr (std::is_same_v<T,RoiComponentParams>) {
                    Require(target!=nullptr,RoiError::MissingInput,"ROI target is required.");
                    Require(std::isfinite(params.minimumVolume) && params.minimumVolume>=0 && std::isfinite(params.maximumHoleVolume) && params.maximumHoleVolume>=0,RoiError::InvalidRequest,"Invalid ROI component volume.");
                    auto cells=GetCells(*image,target,request);const auto volume=GetVoxelVolume(grid);
                    Require(volume>0 && std::isfinite(volume),RoiError::InvalidGeometry,"Invalid ROI voxel volume.");
                    if (params.operation==RoiComponentOperation::FillHoles) {
                        std::array<int,6> extent=grid.extent;
                        if(cells.empty()){add(GetVoxelDefinition(request.source,cells));return;}
                        // Bounds from ordered rows/runs: same min/max as the old
                        // three per-member passes without expanding every run.
                        std::int64_t low[3]={INT_MAX,INT_MAX,INT_MAX},high[3]={INT_MIN,INT_MIN,INT_MIN};
                        for(const auto& row:cells.GetRows()){
                            if(row.second.empty())continue;
                            low[1]=std::min(low[1],row.first[0]);high[1]=std::max(high[1],row.first[0]);
                            low[2]=std::min(low[2],row.first[1]);high[2]=std::max(high[2],row.first[1]);
                            low[0]=std::min(low[0],row.second.front().first);high[0]=std::max(high[0],row.second.back().second);
                        }
                        for(int a=0;a<3;++a){extent[a*2]=static_cast<int>(std::max(std::int64_t(grid.extent[a*2]),low[a]-1));extent[a*2+1]=static_cast<int>(std::min(std::int64_t(grid.extent[a*2+1]),high[a]+1));}
                        const auto inside=[&](const Index& i){for(int a=0;a<3;++a)if(i[a]<extent[a*2] || i[a]>extent[a*2+1])return false;return true;};
                        // Complement runs per row: valid x-runs minus member runs.
                        // With a validity mask the valid runs are built by a row scan;
                        // without one the whole row is valid. No per-voxel map lookup.
                        Cells background;const auto validity=image->GetValidityMask();
                        const std::int64_t x0=extent[0],x1=extent[1];
                        for(std::int64_t z=extent[4];z<=extent[5];++z)for(std::int64_t y=extent[2];y<=extent[3];++y){
                            CheckCancel(request);
                            std::vector<std::pair<std::int64_t,std::int64_t>> valid;
                            if(!validity)valid.push_back({x0,x1});
                            else{
                                std::int64_t first=1,last=0;
                                for(std::int64_t x=x0;x<=x1;++x){const Index i{x,y,z};
                                    if((*validity)[GetOffset(grid,i)]){if(last+1==x)last=x;else{if(last>=first)valid.push_back({first,last});first=x;last=x;}}}
                                if(last>=first)valid.push_back({first,last});
                            }
                            if(valid.empty())continue;
                            const auto& members=cells.GetRow({y,z});std::size_t m=0;
                            for(const auto& span:valid){
                                std::int64_t current=span.first;
                                while(m<members.size() && members[m].second<current)++m;
                                for(std::size_t k=m;k<members.size() && members[k].first<=span.second;++k){
                                    if(members[k].first>current)background.InsertRun({current,y,z},members[k].first-1);
                                    current=std::max(current,members[k].second+1);
                                    if(current>span.second)break;}
                                if(current<=span.second)background.InsertRun({current,y,z},span.second);
                            }
                        }
                        const auto components=GetComponents(std::move(background),params.connectivity,request);
                        const auto neighbours=GetNeighbours(params.connectivity);
                        std::size_t visited=0;
                        for (const auto& component:components) {
                            bool exterior=false;for (const auto& i:component.cells) {if(!(visited++%1024))CheckCancel(request);for (const auto& d:neighbours) {const auto next=Add(i,d);if (!inside(next) || !GetValidCell(*image,next)) {exterior=true;break;}}if (exterior) break;}
                            if (!exterior && (!params.maximumHoleVolume || component.cells.size()*volume<=params.maximumHoleVolume)) for(const auto& i:component.cells){if(!(visited++%1024))CheckCancel(request);Insert(cells,i,request);}
                        }add(GetVoxelDefinition(request.source,cells));
                    } else {
                        const auto components=GetComponents(std::move(cells),params.connectivity,request);
                        std::size_t largest=0;for (std::size_t i=0;i<components.size();++i) {result.componentVoxelCounts.push_back(components[i].cells.size());if (components[i].cells.size()>components[largest].cells.size()) largest=i;}
                        std::vector<RoiVoxelRun> values;std::vector<std::uint32_t> selected;
                        Require(components.size()<UINT32_MAX,RoiError::TooLarge,"ROI component labels overflow.");
                        for (std::size_t i=0;i<components.size();++i) {
                            const auto label=static_cast<std::uint32_t>(i+1);
                            bool keep=components[i].cells.size()*volume>=params.minimumVolume;
                            if (params.operation==RoiComponentOperation::KeepLargest) keep=i==largest;
                            else if (params.operation==RoiComponentOperation::KeepSelected) keep=std::find(params.labels.begin(),params.labels.end(),label)!=params.labels.end();
                            else Require(params.operation==RoiComponentOperation::RemoveSmall || params.operation==RoiComponentOperation::Split,RoiError::InvalidRequest,"Invalid ROI component operation.");
                            if (keep) {selected.push_back(label);for(const auto& row:components[i].cells.GetRows())for(const auto& run:row.second)values.push_back(GetVoxelRun({{run.first,row.first[0],row.first[1]},run.second},label));}
                        }
                        auto shared=std::make_shared<const RoiVoxelSet>(std::move(values));
                        if (params.operation==RoiComponentOperation::Split) for (auto label:selected) add(GetVoxelDefinition(request.source,shared,{label})," / "+std::to_string(label));
                        else add(GetVoxelDefinition(request.source,std::move(shared)));
                    }
                } else if constexpr (std::is_same_v<T,RoiThresholdParams>) {
                    const bool adaptive=params.mode==RoiThresholdMode::AdaptiveRectangle || params.mode==RoiThresholdMode::AdaptivePolygon || params.mode==RoiThresholdMode::AdaptiveLine;
                    if(adaptive){Require(params.adaptive && !params.grow && !params.crack && params.seeds.empty() && image->GetComponentCount()==1,RoiError::InvalidRequest,"Adaptive options require scalar data and no grow/crack options.");
                        if(params.mode==RoiThresholdMode::AdaptiveRectangle)add(GetVoxelDefinition(request.source,GetAdaptiveRectangle(graph,*image,target,*params.adaptive,request)));
                        else add(GetAdaptiveCurve(graph,*image,target,*params.adaptive,params.mode==RoiThresholdMode::AdaptiveLine,request));return;}
                    if(params.mode==RoiThresholdMode::Crack){Require(params.crack && !params.grow && !params.adaptive && image->GetComponentCount()==1,RoiError::InvalidRequest,"Crack options require scalar data and no other algorithm options.");add(GetVoxelDefinition(request.source,GetCrackGrowth(graph,*image,target,params,request)));return;}
                    Require(!params.adaptive && !params.crack,RoiError::InvalidRequest,"Adaptive/crack options require their explicit mode.");
                    Require((params.mode==RoiThresholdMode::Threshold && params.seeds.empty()) || (params.mode==RoiThresholdMode::SeedGrow && !params.seeds.empty()),RoiError::InvalidRequest,"Seed grow needs at least one explicit seed; threshold has no seeds.");
                    Require(!params.grow || params.mode==RoiThresholdMode::SeedGrow,RoiError::InvalidRequest,"Grow options require SeedGrow mode.");
                    if(params.grow){Require(image->GetComponentCount()==1,RoiError::InvalidRequest,"ROI grow requires scalar data.");add(GetVoxelDefinition(request.source,GetGrayGrowth(graph,*image,target,params,request)));return;}
                    Require(image->GetComponentCount()==1 && std::isfinite(params.range[0]) && std::isfinite(params.range[1]) && params.range[0]<=params.range[1],RoiError::InvalidRequest,"Invalid ROI gray range.");
                    const auto inRange=GrayRange(*image,params.range);
                    const bool floating=image->GetValueType()==ImageValueType::Float32 || image->GetValueType()==ImageValueType::Float64;
                    const bool targetCoversGrid=params.mode==RoiThresholdMode::Threshold && target && GetThresholdTargetCoversGrid(*image,request.source,target,*targetQuery.query);
                    Cells targetMembers;
                    const bool targetRuns=params.mode==RoiThresholdMode::Threshold && target && !targetCoversGrid
                        && target->GetDefinition().nodes.size()==1 && target->GetDefinition().nodes.front().kind==RoiNodeKind::Primitive
                        && target->GetDefinition().nodes.front().primitive.shape==RoiShape::VoxelSet
                        && GetCellsFromRuns(*image,target,*targetQuery.query,request,targetMembers);
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                    if(targetRuns)++thresholdRunTargets;
                    if(params.mode==RoiThresholdMode::Threshold && target && !targetCoversGrid && !targetRuns)++thresholdFallbackTargets;
#endif
                    const auto selected=[&](const Index& i){
                        if(floating){const auto value=GetGray(*image,i);Require(std::isfinite(value),RoiError::InvalidGeometry,"ROI gray domain contains undefined scalar values.");
                            return value>=params.range[0] && value<=params.range[1];}
                        return inRange(i);
                    };
                    Cells eligible;
                    const bool blockProperties=params.mode==RoiThresholdMode::Threshold && image->GetValueType()==ImageValueType::Float32
                        && !image->GetValidityMask() && (!target || targetCoversGrid);
                    bool blockDomain=false;
                    if(blockProperties){const auto extent=GetCellExtent(grid,target?std::optional<std::array<double,6>>(target->GetBounds()):std::nullopt);
                        blockDomain=extent.has_value();if(extent)for(int a=0;a<6;++a)blockDomain=blockDomain && (*extent)[a]==grid.extent[a];}
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                    if(blockDomain)++thresholdBlockTargets;else if(params.mode==RoiThresholdMode::Threshold)++thresholdBlockFallbackTargets;
#endif
                    if(blockDomain)eligible=GetThresholdBlockCells(*image,request.source,params.range,request);
                    else if(targetRuns){
                        // 已证明的成员行段与原 bounds 求交；仅扫描允许灰度，
                        // 保留全允许域的有限性校验，不能因阈值不命中跳过 NaN。
                        const auto range=GetCellExtent(grid,target->GetBounds());
                        if(range)for(std::int64_t z=(*range)[4];z<=(*range)[5];++z)for(std::int64_t y=(*range)[2];y<=(*range)[3];++y){
                            CheckCancel(request);
                            for(const auto& run:targetMembers.GetRow({y,z})){
                                auto first=run.second+1;
                                for(auto x=run.first;x<=run.second;++x){if(!((x-run.first)%1024))CheckCancel(request);
                                    if(selected({x,y,z})){if(first>run.second)first=x;}
                                    else if(first<=run.second){eligible.InsertRun({first,y,z},x-1);first=run.second+1;}
                                }
                                if(first<=run.second)eligible.InsertRun({first,y,z},run.second);
                            }
                        }
                    }else ForCells(*image,request,[&](const Index& i){if(target && !targetCoversGrid){
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                            ++thresholdScanQueries;
#endif
                            if(!targetQuery.query->GetContains(GetPoint(grid,i)))return;}
                        if(floating){const bool match=selected(i);
                            if(params.mode==RoiThresholdMode::Threshold && match)Insert(eligible,i,request);return;}
                        // 保留全允许域的有限灰度校验；生长不再保存整域 eligible 副本。
                        if(params.mode==RoiThresholdMode::Threshold && inRange(i))Insert(eligible,i,request);},target?std::optional<std::array<double,6>>(target->GetBounds()):std::nullopt);
                    if (params.mode==RoiThresholdMode::SeedGrow) {
                        Matrix j=roiIdentityMatrix;for (int r=0;r<3;++r) {for (int c=0;c<3;++c) j[r*4+c]=grid.direction[r*3+c]*grid.spacing[c];j[r*4+3]=grid.origin[r];}const auto inverse=Invert(j);
                        const auto domain=GetCellExtent(grid,target?std::optional<std::array<double,6>>(target->GetBounds()):std::nullopt);
                        // 目标已证明覆盖整网格时逐点目标判定恒真，可跳过；否则保留原语义。
                        const bool targetCoversGrid=target && GetThresholdTargetCoversGrid(*image,request.source,target,*targetQuery.query);
                        const auto allowed=[&](const Index& i){if(!domain)return false;for(int axis=0;axis<3;++axis)if(i[axis]<(*domain)[axis*2] || i[axis]>(*domain)[axis*2+1])return false;
                            if(!GetValidCell(*image,i) || (target && !targetCoversGrid && !targetQuery.query->GetContains(GetPoint(grid,i))))return false;
                            return inRange(i);};
                        if(!domain){
                            // 无可用域时第一个种子即失败，保留原错误与顺序。
                            if(!params.seeds.empty()){
                                const auto p=Transform(inverse,params.seeds.front());Index i{};for(int a=0;a<3;++a){const auto rounded=std::floor(p[a]+0.5);Require(std::isfinite(rounded) && rounded>=INT_MIN && rounded<=INT_MAX,RoiError::InvalidGeometry,"ROI seed is invalid.");i[a]=static_cast<std::int64_t>(rounded);}
                                Require(allowed(i),RoiError::InvalidRequest,"ROI seed is outside the permitted gray domain.");}
                            add(GetVoxelDefinition(request.source,Cells{}));return;
                        }
                        // allowed 是纯函数：先在域盒内求值一次为位图，再用位图 BFS 扩展。
                        // 与逐邻居 deque BFS 的可达集合一致（去掉每个邻居的 Cells 行查找），
                        // 最后按 (z,y,x) 生成 run，RoiVoxelSet 再统一排序/合并。
                        const std::int64_t x0=(*domain)[0],y0=(*domain)[2],z0=(*domain)[4],x1=(*domain)[1],y1=(*domain)[3],z1=(*domain)[5];
                        const std::size_t dx=std::size_t(x1-x0+1),dy=std::size_t(y1-y0+1);
                        const std::size_t volume=dx*dy*std::size_t(z1-z0+1),words=(volume+63)/64;
                        std::vector<std::uint64_t> allowedBits(words,0),memberBits(words,0);
                        const auto offsetOf=[&](std::int64_t x,std::int64_t y,std::int64_t z){return std::size_t(x-x0)+dx*(std::size_t(y-y0)+dy*std::size_t(z-z0));};
                        std::size_t scanned=0;
                        for(std::int64_t z=z0;z<=z1;++z)for(std::int64_t y=y0;y<=y1;++y){
                            if(!(scanned++&1023))CheckCancel(request);
                            for(std::int64_t x=x0;x<=x1;++x){const auto o=offsetOf(x,y,z);if(allowed({x,y,z}))allowedBits[o>>6]|=1ULL<<(o&63);}}
                        const auto memberBit=[&](std::size_t o){return ((memberBits[o>>6]>>(o&63))&1ULL)!=0;};
                        const auto allowedBit=[&](std::size_t o){return ((allowedBits[o>>6]>>(o&63))&1ULL)!=0;};
                        std::deque<std::size_t> queue;
                        for (const auto& seed:params.seeds) {
                            const auto p=Transform(inverse,seed);Index i{};for (int a=0;a<3;++a) {const auto rounded=std::floor(p[a]+0.5);Require(std::isfinite(rounded) && rounded>=INT_MIN && rounded<=INT_MAX,RoiError::InvalidGeometry,"ROI seed is invalid.");i[a]=static_cast<std::int64_t>(rounded);}
                            Require(allowed(i),RoiError::InvalidRequest,"ROI seed is outside the permitted gray domain.");
                            const auto o=offsetOf(i[0],i[1],i[2]);if(!memberBit(o)){memberBits[o>>6]|=1ULL<<(o&63);queue.push_back(o);}
                        }
                        const auto neighbours=GetNeighbours(params.connectivity);std::size_t visited=0;
                        while(!queue.empty()){
                            if(!(visited++&4095))CheckCancel(request);
                            const auto o=queue.front();queue.pop_front();Index current{};
                            {std::size_t t=o;current[0]=std::int64_t(t%dx)+x0;t/=dx;current[1]=std::int64_t(t%dy)+y0;current[2]=std::int64_t(t/dy)+z0;}
                            for(const auto& d:neighbours){const auto i=Add(current,d);
                                if(i[0]<x0 || i[0]>x1 || i[1]<y0 || i[1]>y1 || i[2]<z0 || i[2]>z1)continue;
                                const auto no=offsetOf(i[0],i[1],i[2]);if(memberBit(no) || !allowedBit(no))continue;
                                memberBits[no>>6]|=1ULL<<(no&63);queue.push_back(no);}}
                        std::vector<RoiVoxelRun> runs;
                        for(std::int64_t z=z0;z<=z1;++z)for(std::int64_t y=y0;y<=y1;++y){
                            std::int64_t first=0;bool active=false;
                            for(std::int64_t x=x0;x<=x1;++x){
                                if(memberBit(offsetOf(x,y,z))){if(!active){first=x;active=true;}}
                                else if(active){runs.push_back({{int(first),int(y),int(z)},int(x-1),1});active=false;}}
                            if(active)runs.push_back({{int(first),int(y),int(z)},int(x1),1});}
                        add(GetVoxelDefinition(request.source,std::make_shared<const RoiVoxelSet>(std::move(runs))));return;
                    }add(GetVoxelDefinition(request.source,eligible));
                } else if constexpr (std::is_same_v<T,RoiTransformParams>) {
                    Require((params.labelPolicy==RoiTransformLabelPolicy::BinaryOne || params.labelPolicy==RoiTransformLabelPolicy::PreserveSourceLabels)
                        && (params.geometryPolicy==RoiTransformGeometryPolicy::Legacy || params.geometryPolicy==RoiTransformGeometryPolicy::ReencodeRepresentableV1)
                        && (params.domainPolicy==RoiTransformDomainPolicy::Legacy || params.domainPolicy==RoiTransformDomainPolicy::InverseMappedSourceV1),RoiError::InvalidRequest,"Unknown ROI transform policy.");
                    Require(target!=nullptr,RoiError::MissingInput,"ROI target is required.");const auto inverse=Invert(params.sourceToTarget);
                    if(params.labelPolicy!=RoiTransformLabelPolicy::BinaryOne || params.geometryPolicy!=RoiTransformGeometryPolicy::Legacy || params.domainPolicy!=RoiTransformDomainPolicy::Legacy){
                        RoiPrimitive matrixProbe;matrixProbe.localToSource=params.sourceToTarget;
                        Require(RoiEvaluator::GetDefinitionError({request.source,{{RoiNodeKind::Primitive,matrixProbe}}})==RoiError::None
                            && std::all_of(inverse.begin(),inverse.end(),[](double value){return std::isfinite(value);}),RoiError::InvalidGeometry,"ROI transform is numerically singular (scaled pivot <= 1e-12) or has a non-finite inverse.");
                    }
                    const auto targetRef=params.targetSource.value_or(request.source);
                    const auto targetData=graph.view->GetData(targetRef);
                    const auto* targetImage=targetData ? dynamic_cast<const ImageGrid3DPayload*>(targetData->payload.get()):nullptr;
                    Require(targetImage && targetImage->GetValid(),RoiError::SourceMismatch,"ROI target source is not an image.");
                    if(!params.rasterize)add(TransformAnalytic(target->GetDefinition(),*image,targetRef,params.sourceToTarget,params,request));
                    else if(params.labelPolicy==RoiTransformLabelPolicy::BinaryOne && params.domainPolicy==RoiTransformDomainPolicy::Legacy
                        && std::none_of(target->GetDefinition().nodes.begin(),target->GetDefinition().nodes.end(),[](const auto& node){return !node.domainConstraints.empty();})){Cells cells;
                        if(GetTransformIdentityCells(*image,*targetImage,target,*targetQuery.query,params,request,cells)){
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                            ++transformIdentityTargets;
#endif
                        }else{const auto bounds=GetTransformRunBounds(*image,*targetImage,target,params);
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                            if(bounds)++transformBoundedTargets;else ++transformFallbackTargets;
#endif
                            cells=GetTransformRasterBinary(*targetImage,target,inverse,bounds,request);
                        }add(GetVoxelDefinition(targetRef,cells));}
                    else if(params.labelPolicy==RoiTransformLabelPolicy::BinaryOne){Cells cells;
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                        ++transformFallbackTargets;
#endif
                        cells=GetTransformRasterBinary(*targetImage,target,inverse,std::nullopt,request);
                        add(GetVoxelDefinition(targetRef,cells));}
                    else{
                        // 保标签模式逐点采样，不使用只存二值区间的快路。
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                        ++transformFallbackTargets;
#endif
                        auto runs=GetTransformRasterLabels(*targetImage,target,inverse,request);
                        add(GetVoxelDefinition(targetRef,std::make_shared<const RoiVoxelSet>(std::move(runs))));
                    }
                } else if constexpr (std::is_same_v<T,RoiMeshParams>) {
                    Require(std::isfinite(params.inward) && std::isfinite(params.outward) && params.inward>=0 && params.outward>=0,RoiError::InvalidRequest,"Invalid ROI surface layer thickness.");
                    const auto data=graph.view->GetData(params.mesh);const auto* mesh=data ? dynamic_cast<const SurfaceMeshPayload*>(data->payload.get()):nullptr;
                    Require(mesh && mesh->GetValid(),RoiError::MissingInput,"ROI surface mesh is missing.");(void)Invert(params.meshToSource);
                    const auto spatial=GetRoiMeshIndexCache().Get(data,params,request);auto bounds=spatial->GetBounds();
                    const double margin=params.mode==RoiMeshMode::Layer?std::max(params.inward,params.outward):0;for(int a=0;a<3;++a){bounds[a*2]-=margin;bounds[a*2+1]+=margin;}
                    const bool needsClosed=params.mode==RoiMeshMode::Interior || params.hasOrientation;
                    const bool closed=needsClosed?spatial->GetClosed(request):true;
                    Require(params.mode==RoiMeshMode::Interior || params.mode==RoiMeshMode::Layer,RoiError::InvalidRequest,"Invalid ROI mesh mode.");
                    Require((params.mode!=RoiMeshMode::Interior && !params.hasOrientation) || closed,RoiError::InvalidGeometry,"An open surface cannot define a reliable interior.");
                    Cells cells;const Point ray{1,0.3713906763541037,0.529173652};
                    const auto range=GetCellExtent(grid,bounds);
                    // 已证明目标盒覆盖整个网格时，范围格的目标判定恒真：跳过整卷目标位图
                    // 与逐体素 GetContains，与位图全 1 的判定逐位等价。
                    const bool targetCoversAll=target && GetThresholdTargetCoversGrid(*image,request.source,target,*targetQuery.query);
                    std::vector<std::uint64_t> meshTargetBits;
                    std::array<std::int64_t,6> meshTargetExtent{};
                    std::size_t meshTargetDx=0,meshTargetDy=0;bool meshTargetEmpty=false;
                    const auto meshTargetOffset=[&](const Index& index){
                        return std::size_t(index[0]-meshTargetExtent[0])+meshTargetDx*(std::size_t(index[1]-meshTargetExtent[2])+meshTargetDy*std::size_t(index[2]-meshTargetExtent[4]));};
                    const auto meshTargetAt=[&](const Index& index){
                        if(meshTargetEmpty)return false;
                        for(int a=0;a<3;++a)if(index[a]<meshTargetExtent[a*2] || index[a]>meshTargetExtent[a*2+1])return false;
                        const auto o=meshTargetOffset(index);return ((meshTargetBits[std::size_t(o)>>6]>>(o&63))&1ULL)!=0;};
                    if(target && range && !targetCoversAll){
                        // 位图只按 target∩扫描范围分配；目标包围盒外的体素必不满足 GetContains，
                        // 因此与整卷位图逐体素等价。
                        const auto targetCells=GetCellExtent(grid,target->GetBounds());
                        bool forceFull=false;
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                        forceFull=meshTargetBoxDisabled.load(std::memory_order_relaxed);
#endif
                        if(forceFull)for(int a=0;a<6;++a)meshTargetExtent[a]=static_cast<std::int64_t>((*range)[a]);
                        else if(!targetCells)meshTargetEmpty=true;
                        else if(!forceFull){
                            for(int a=0;a<3;++a){meshTargetExtent[a*2]=std::max<std::int64_t>((*range)[a*2],(*targetCells)[a*2]);
                                meshTargetExtent[a*2+1]=std::min<std::int64_t>((*range)[a*2+1],(*targetCells)[a*2+1]);
                                if(meshTargetExtent[a*2+1]<meshTargetExtent[a*2])meshTargetEmpty=true;}
                        }
                        if(!meshTargetEmpty){
                            meshTargetDx=std::size_t(meshTargetExtent[1]-meshTargetExtent[0]+1);
                            meshTargetDy=std::size_t(meshTargetExtent[3]-meshTargetExtent[2]+1);
                            const std::size_t targetVolume=meshTargetDx*meshTargetDy*std::size_t(meshTargetExtent[5]-meshTargetExtent[4]+1);
                            meshTargetBits.assign((targetVolume+63)/64,0);
                            std::size_t targetChecked=0;
                            for(std::int64_t z=meshTargetExtent[4];z<=meshTargetExtent[5];++z)for(std::int64_t y=meshTargetExtent[2];y<=meshTargetExtent[3];++y)for(std::int64_t x=meshTargetExtent[0];x<=meshTargetExtent[1];++x){
                                if(!(targetChecked++&1023))CheckCancel(request);
                                const Index index{x,y,z};if(!GetValidCell(*image,index))continue;
                                if(!targetQuery.query->GetContains(GetPoint(grid,index)))continue;
                                const auto o=meshTargetOffset(index);meshTargetBits[std::size_t(o)>>6]|=1ULL<<(o&63);
                            }
                        }
                    }
                    const auto targetAccept=[&](const Index& index){return !target || targetCoversAll || meshTargetAt(index);};
                    // 原逐体素判定：射线奇偶；偶校验保留 distance==0 的表面点规则。
                    // Interior 的 distance==0 用等价的“存在零距离三角形”查询，避免逐体素最近距离。
                    const auto selectMesh=[&](const Index& index,const RoiOperationRequest& check,std::vector<double>& hits)->bool{
                        const auto p=GetPoint(grid,index);
                        if(params.mode==RoiMeshMode::Layer && !params.hasOrientation){
                            // 无方向约束的薄层只看距离：distance<=max(inward,outward)。
                            // 与逐体素原实现等价，且不需要射线奇偶查询。
                            return spatial->GetDistanceAtMost(p,std::max(params.inward,params.outward),check);
                        }
                        spatial->GetHits(p,ray,hits,check);
                        std::sort(hits.begin(),hits.end());hits.erase(std::unique(hits.begin(),hits.end(),[](double a,double b){return std::abs(a-b)<=1e-10*std::max({1.0,std::abs(a),std::abs(b)});}),hits.end());
                        const bool odd=hits.size()%2!=0;
                        if(params.mode==RoiMeshMode::Layer){
                            // distance<=阈值 与“存在阈值内的三角形”等价；用阈值剪枝的最近距离查询，
                            // distance==0 仍用等价的零距离查询，结果与逐体素原实现相同。
                            const bool inside=odd || spatial->HasZeroDistance(p,check);
                            const double threshold=params.hasOrientation ? (inside ? params.inward:params.outward):std::max(params.inward,params.outward);
                            return spatial->GetDistanceAtMost(p,threshold,check);
                        }
                        // Odd ray parity already proves Interior membership. Even parity
                        // retains the original distance==0 surface-point rule.
                        return odd || spatial->HasZeroDistance(p,check);
                    };
                    // ---- 按行（固定 y,z，沿网格 x 方向）的等价射线奇偶扫描 ----
                    // 原判定是固定射线的奇偶法：对每个三角形，u/v/t 都是体素 x 的仿射函数
                    // （在 x0 处按原表达式取一次值，再按每步斜率外推）。解出命中条件成立的
                    // 真实 x 区间后按事件扫描整行；只有两类体素回退到原逐体素表达式：
                    // 区间端点一个索引单位以内的（舍入可能翻转），以及命中数 >= 2 的
                    // （需要原排序去重）。distance==0 规则同样行化：零距离点必在三角形
                    // 所在平面上，每行与每个平面至多一个交点，只在该整数 x 处做原距离判定。
                    struct RowTriangle final {Point a,ab,ac,h,n;double det=0,du=0,dv=0,dt=0,planeDenom=0,planeLength=0;std::size_t id=0;bool usable=false;};
                    struct RowEvent final {std::int64_t x;std::size_t tri;bool add;std::int64_t certainLo,certainHi;};
                    struct RowActive final {std::size_t tri;std::int64_t certainLo,certainHi;};
                    struct ZeroCandidate final {std::int64_t x;std::size_t tri;};
                    const bool needParity=params.mode==RoiMeshMode::Interior || params.hasOrientation;
                    const std::size_t triangleCount=spatial->GetTriangleCount();
                    // 奇偶（Interior / 有方向 Layer）用行平面候选，三角形数不再设上限；
                    // Layer 的距离带不经过行平面（近面三角形可能整体在平面一侧），
                    // 大网格改走逐体素阈值距离查询，小网格仍按行遍历全部三角形。
                    const bool rowSweep=range.has_value() && (params.mode==RoiMeshMode::Interior || triangleCount<=512)
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                        && !meshRowSweepDisabled.load(std::memory_order_relaxed)
#endif
                        ;
                    std::vector<RowTriangle> rowTriangles;
                    Point rowStep{};
                    if(rowSweep){
                        for(int r=0;r<3;++r)rowStep[r]=grid.direction[r*3]*grid.spacing[0];
                        const std::size_t orderSize=spatial->GetOrderSize(request);
                        rowTriangles.resize(orderSize);
                        for(std::size_t k=0;k<orderSize;++k){
                            const auto id=spatial->GetOrderTriangle(k,request);const auto tri=spatial->GetTriangle(id);auto& rt=rowTriangles[k];
                            rt.id=id;rt.a=tri[0];rt.ab=Subtract(tri[1],tri[0]);rt.ac=Subtract(tri[2],tri[0]);
                            rt.h=Cross(ray,rt.ac);rt.det=Dot(rt.ab,rt.h);
                            rt.n=Cross(rt.ab,rt.ac);rt.planeDenom=Dot(rowStep,rt.n);rt.planeLength=std::sqrt(Dot(rt.n,rt.n));
                            if(!std::isfinite(rt.det) || std::abs(rt.det)<=1e-14)continue;
                            rt.usable=true;rt.du=Dot(rowStep,rt.h)/rt.det;rt.dv=Dot(ray,Cross(rowStep,rt.ab))/rt.det;rt.dt=Dot(rt.ac,Cross(rowStep,rt.ab))/rt.det;
                        }
                    }
                    struct RowScratch final {
                        std::vector<RowEvent> events,bandEvents;
                        std::vector<RowActive> active,bandActive;
                        std::vector<double> hits;
                        std::vector<ZeroCandidate> zeros;
                        std::vector<std::uint32_t> candidates,eventStart,eventCursor,bandStart,bandCursor,zeroStart,zeroCursor;
                        std::vector<RowEvent> eventStorage,bandStorage;
                        std::vector<ZeroCandidate> zeroStorage;
                    };
                    const auto sweepRow=[&](std::int64_t z,std::int64_t y,const RoiOperationRequest& check,Cells& out,RowScratch& scratch){
                        CheckCancel(check);
                        const std::int64_t x0=range->at(0),x1=range->at(1);
                        auto& events=scratch.events;auto& active=scratch.active;auto& zeros=scratch.zeros;
                        auto& bandEvents=scratch.bandEvents;auto& bandActive=scratch.bandActive;auto& hits=scratch.hits;
                        events.clear();active.clear();zeros.clear();bandEvents.clear();bandActive.clear();
                        const bool banded=params.mode==RoiMeshMode::Layer;
                        // Layer 的薄层查询用平面距离带：|平面距离|>厚度 ⇒ 原距离必然 > 厚度，
                        // 只需对带内体素做原 GetTriangleDistance 比较；带内再用实际阈值判定。
                        const double bandLimit=std::max(params.inward,params.outward);
                        const Point p0=GetPoint(grid,{x0,y,z});
                        // 行候选：只保留与“行平面”（行内体素 + 固定射线）相交的三角形，
                        // 其余三角形不可能被本行任一射线命中。平面退化时退回全部三角形。
                        auto& candidates=scratch.candidates;
                        const Point rowNormal=Cross(rowStep,ray);
                        if(Dot(rowNormal,rowNormal)>0 && std::isfinite(Dot(rowNormal,rowNormal))){
                            spatial->GetRowCandidates(p0,rowNormal,check,candidates);
                        }else{
                            candidates.resize(rowTriangles.size());
                            for(std::size_t k=0;k<rowTriangles.size();++k)candidates[k]=static_cast<std::uint32_t>(k);
                        }
                        bool coplanarRow=false;
                        double scale=1;for(int a=0;a<3;++a)scale=std::max(scale,std::abs(p0[a]));
                        const double epsilon=1e-9*scale;
                        if(banded){
                            // 距离带必须看全部三角形：近面三角形不一定与行平面相交。
                            for(std::size_t ti=0;ti<rowTriangles.size();++ti){
                                const auto& rt=rowTriangles[ti];
                                if(!(rt.planeLength>0))continue;
                                const auto q=Subtract(p0,rt.a);
                                const double planeOffset=Dot(q,rt.n);
                                const double slope=rt.planeDenom/rt.planeLength,dist0=planeOffset/rt.planeLength;
                                bool noBand=false;double blo=0,bhi=0;
                                if(slope==0){if(!(std::abs(dist0)<=bandLimit))noBand=true;else{blo=double(x0);bhi=double(x1);}}
                                else{const double planeX=double(x0)-dist0/slope,half=bandLimit/std::abs(slope);blo=planeX-half;bhi=planeX+half;}
                                if(noBand)continue;
                                // 先判范围并夹到行附近再转 int64：half 在近平行平面下可能超出 int64，
                                // 直接 cast 是 UB（复核 F2）。
                                if(!(blo<=bhi))continue;
                                if(bhi<double(x0)-2 || blo>double(x1)+2)continue;
                                if(blo<double(x0)-2)blo=double(x0)-2;if(bhi>double(x1)+2)bhi=double(x1)+2;
                                const auto start=std::max(x0,static_cast<std::int64_t>(std::ceil(blo-1.0)));
                                const auto end=std::min(x1+1,static_cast<std::int64_t>(std::floor(bhi+1.0))+1);
                                if(start<end){bandEvents.push_back({start,ti,true,0,0});bandEvents.push_back({end,ti,false,0,0});}
                            }
                        }
                        for(const auto tri:candidates){
                            const std::size_t ti=std::size_t(tri);
                            const auto& rt=rowTriangles[ti];
                            const auto q=Subtract(p0,rt.a);
                            const double planeOffset=Dot(q,rt.n);
                            const double planeReach=epsilon*rt.planeLength;
                            if(needParity){
                                // 零距离候选：行与三角形平面的交点附近整数 x；仅当交点附近的
                                // 整数体素真的贴着平面（含一个索引的舍入余量）时整行回退零距离查询。
                                // 这样覆盖“行中途进入容差带”的情形，又不会把普通平面穿行整行降级（复核 F3）。
                                if(rt.planeDenom==0 || !std::isfinite(rt.planeDenom)){
                                    if(std::abs(planeOffset)<=planeReach)coplanarRow=true;
                                }else{
                                    const double planeX=double(x0)-planeOffset/rt.planeDenom;
                                    if(std::isfinite(planeX) && planeX>=double(x0)-1 && planeX<=double(x1)+1){
                                        const double nearest=std::floor(planeX+0.5);
                                        if(std::abs(planeX-nearest)<=1e-6 && nearest>=double(x0) && nearest<=double(x1))
                                            zeros.push_back({static_cast<std::int64_t>(nearest),ti});
                                        for(int delta=-1;delta<=1;++delta){
                                            const double candidate=nearest+double(delta);
                                            if(candidate<double(x0) || candidate>double(x1))continue;
                                            const double offsetAt=planeOffset+(candidate-double(x0))*rt.planeDenom;
                                            if(std::abs(offsetAt)<=planeReach){coplanarRow=true;break;}
                                        }
                                    }
                                }
                            }
                            if(!rt.usable)continue;
                            const double u0=Dot(q,rt.h)/rt.det;
                            const auto cross0=Cross(q,rt.ab);
                            const double v0=Dot(ray,cross0)/rt.det,t0=Dot(rt.ac,cross0)/rt.det;
                            if(std::isnan(u0)||std::isnan(v0)||std::isnan(t0)){ // 保守：整行回退原谓词
                                events.push_back({x0,ti,true,x1+1,x1});events.push_back({x1+1,ti,false,0,0});continue;}
                            double lo=(std::numeric_limits<double>::lowest)(),hi=(std::numeric_limits<double>::max)();
                            bool feasible=true,bad=false;
                            const auto addLower=[&](double f0,double s,bool strict){
                                if(std::isnan(f0)||std::isnan(s)){bad=true;return;}
                                if(s>0)lo=std::max(lo,double(x0)-f0/s);
                                else if(s<0)hi=std::min(hi,double(x0)-f0/s);
                                else if(!(strict?f0>0:f0>=0))feasible=false;};
                            const double w0=u0+v0;
                            addLower(u0,rt.du,false);addLower(1.0-u0,-rt.du,false);
                            addLower(v0,rt.dv,false);addLower(1.0-w0,-(rt.du+rt.dv),false);
                            addLower(t0,rt.dt,true);
                            if(bad){events.push_back({x0,ti,true,x1+1,x1});events.push_back({x1+1,ti,false,0,0});continue;}
                            if(!feasible)continue;
                            if(lo>hi){ // 退化：只把窄带作为不确定区（先夹到行附近再 cast，复核 F2）
                                if(!(lo-hi<=2e-6))continue;
                                double degenerateLo=hi,degenerateHi=lo;
                                if(std::isnan(degenerateLo)||std::isnan(degenerateHi))continue;
                                if(degenerateHi<double(x0)-2 || degenerateLo>double(x1)+2)continue;
                                if(degenerateLo<double(x0)-2)degenerateLo=double(x0)-2;if(degenerateHi>double(x1)+2)degenerateHi=double(x1)+2;
                                const auto start=std::max(x0,static_cast<std::int64_t>(std::ceil(degenerateLo-1e-6)));
                                const auto end=std::min(x1+1,static_cast<std::int64_t>(std::floor(degenerateHi+1e-6))+1);
                                if(start<end){events.push_back({start,ti,true,x1+1,x1});events.push_back({end,ti,false,0,0});}
                                continue;}
                            if(hi<double(x0)-2 || lo>double(x1)+2)continue;
                            if(lo<double(x0)-2)lo=double(x0)-2;if(hi>double(x1)+2)hi=double(x1)+2;
                            const auto start=std::max(x0,static_cast<std::int64_t>(std::ceil(lo-1e-6)));
                            const auto end=std::min(x1+1,static_cast<std::int64_t>(std::floor(hi+1e-6))+1);
                            if(start>=end)continue;
                            std::int64_t certainLo=x1+1,certainHi=x1;
                            const auto cl=static_cast<std::int64_t>(std::ceil(lo+1e-6)),ch=static_cast<std::int64_t>(std::floor(hi-1e-6));
                            if(cl<=ch){certainLo=std::max(x0,cl);certainHi=std::min(x1,ch);
                                if(certainLo>certainHi){certainLo=x1+1;certainHi=x1;}}
                            events.push_back({start,ti,true,certainLo,certainHi});
                            events.push_back({end,ti,false,0,0});
                        }
                        // 事件按 x 桶排序（O(事件数+行宽)），避免大网格每行排序。
                        const std::size_t buckets=std::size_t(x1-x0+2);
                        scratch.eventStart.assign(buckets,0);
                        for(const auto& e:events)++scratch.eventStart[std::size_t(e.x-x0)];
                        {std::uint32_t total=0;for(auto& b:scratch.eventStart){const auto count=b;b=total;total+=count;}}
                        scratch.eventCursor=scratch.eventStart;scratch.eventStorage.resize(events.size());
                        for(const auto& e:events)scratch.eventStorage[scratch.eventCursor[std::size_t(e.x-x0)]++]=e;
                        scratch.bandStart.assign(buckets,0);
                        for(const auto& e:bandEvents)++scratch.bandStart[std::size_t(e.x-x0)];
                        {std::uint32_t total=0;for(auto& b:scratch.bandStart){const auto count=b;b=total;total+=count;}}
                        scratch.bandCursor=scratch.bandStart;scratch.bandStorage.resize(bandEvents.size());
                        for(const auto& e:bandEvents)scratch.bandStorage[scratch.bandCursor[std::size_t(e.x-x0)]++]=e;
                        scratch.zeroStart.assign(buckets,0);
                        for(const auto& e:zeros)++scratch.zeroStart[std::size_t(e.x-x0)];
                        {std::uint32_t total=0;for(auto& b:scratch.zeroStart){const auto count=b;b=total;total+=count;}}
                        scratch.zeroCursor=scratch.zeroStart;scratch.zeroStorage.resize(zeros.size());
                        for(const auto& e:zeros)scratch.zeroStorage[scratch.zeroCursor[std::size_t(e.x-x0)]++]=e;
                        std::int64_t first=1,last=0;
                        const auto flush=[&](){if(last>=first)out.InsertRun({first,y,z},last);first=1;last=0;};
                        const auto zeroAt=[&](const Point& p,std::int64_t x){
                            for(std::size_t k=scratch.zeroStart[std::size_t(x-x0)];k<scratch.zeroStart[std::size_t(x-x0)+1];++k){
                                const auto tri=spatial->GetTriangle(rowTriangles[scratch.zeroStorage[k].tri].id);
                                if(GetTriangleDistance(p,tri[0],tri[1],tri[2])==0)return true;}
                            return coplanarRow && spatial->HasZeroDistance(p,check);};
                        for(std::int64_t x=x0;x<=x1;++x){
                            for(std::size_t k=scratch.eventStart[std::size_t(x-x0)];k<scratch.eventStart[std::size_t(x-x0)+1];++k){
                                const auto& e=scratch.eventStorage[k];
                                if(e.add)active.push_back({e.tri,e.certainLo,e.certainHi});
                                else for(std::size_t a=0;a<active.size();++a)if(active[a].tri==e.tri){active[a]=active.back();active.pop_back();break;}
                            }
                            for(std::size_t k=scratch.bandStart[std::size_t(x-x0)];k<scratch.bandStart[std::size_t(x-x0)+1];++k){
                                const auto& e=scratch.bandStorage[k];
                                if(e.add)bandActive.push_back({e.tri,0,0});
                                else for(std::size_t a=0;a<bandActive.size();++a)if(bandActive[a].tri==e.tri){bandActive[a]=bandActive.back();bandActive.pop_back();break;}
                            }
                            const Index index{x,y,z};
                            if(!GetValidCell(*image,index)){flush();continue;}
                            bool inside=true;
                            if(needParity){
                                bool certain=true;
                                for(const auto& a:active)if(x<a.certainLo || x>a.certainHi){certain=false;break;}
                                if(active.empty())inside=zeroAt(GetPoint(grid,index),x);
                                else if(certain && active.size()==1)inside=true;
                                else{
                                    const auto p=GetPoint(grid,index);
                                    hits.clear();
                                    for(const auto& a:active){const auto& rt=rowTriangles[a.tri];const auto q=Subtract(p,rt.a);
                                        const double u=Dot(q,rt.h)/rt.det;if(u<0 || u>1)continue;
                                        const auto cross=Cross(q,rt.ab);const double v=Dot(ray,cross)/rt.det,t=Dot(rt.ac,cross)/rt.det;
                                        if(v>=0 && u+v<=1 && t>0)hits.push_back(t);}
                                    std::sort(hits.begin(),hits.end());hits.erase(std::unique(hits.begin(),hits.end(),[](double a,double b){return std::abs(a-b)<=1e-10*std::max({1.0,std::abs(a),std::abs(b)});}),hits.end());
                                    inside=hits.size()%2!=0;
                                    if(!inside)inside=zeroAt(p,x);
                                }
                            }
                            bool selected=inside;
                            if(banded){
                                selected=false;
                                if(!bandActive.empty()){
                                    const auto p=GetPoint(grid,index);
                                    const double threshold=params.hasOrientation ? (inside ? params.inward:params.outward):bandLimit;
                                    for(const auto& b:bandActive){const auto tri=spatial->GetTriangle(rowTriangles[b.tri].id);
                                        if(GetTriangleDistance(p,tri[0],tri[1],tri[2])<=threshold){selected=true;break;}}
                                }
                            }
                            if(!selected || !targetAccept(index)){flush();continue;}
                            if(last+1==x)last=x;else{flush();first=x;last=x;}
                        }
                        flush();
                    };
                    const auto processSlice=[&](std::int64_t z,const RoiOperationRequest& check,Cells& local,RowScratch& scratch){
                        const std::int64_t x0=range->at(0),x1=range->at(1);
                        for(std::int64_t y=range->at(2);y<=range->at(3);++y){
                            if(rowSweep){sweepRow(z,y,check,local,scratch);continue;}
                            std::int64_t first=1,last=0;
                            const auto flush=[&](){if(last>=first)local.InsertRun({first,y,z},last);first=1;last=0;};
                            for(std::int64_t x=x0;x<=x1;++x){
                                const Index index{x,y,z};
                                if(!GetValidCell(*image,index)){flush();continue;}
                                if(!selectMesh(index,check,scratch.hits) || !targetAccept(index)){flush();continue;}
                                if(last+1==x)last=x;else{flush();first=x;last=x;}
                            }
                            flush();
                        }
                    };
                    const std::size_t parallelWorkers=GetParallelWorkers(16);
                    if(!range){add(GetVoxelDefinition(request.source,cells));}
                    else if(parallelWorkers<=1 || range->at(5)-range->at(4)<8){
                        // 串行：行内 X 连续成员合并成 run 再插入，判定逐体素不变。
                        RowScratch scratch;
                        for(std::int64_t z=range->at(4);z<=range->at(5);++z){CheckCancel(request);processSlice(z,request,cells,scratch);}
                    }else{
                        // 按 z 切片并行：每片独立判定，逐体素谓词与原路径相同；
                        // 工作线程只检查 deadline，取消回调由主线程按片检查。
                        const auto& ex=*range;const std::size_t zCount=std::size_t(ex[5]-ex[4]+1);
                        std::vector<Cells> slices(zCount);
                        std::atomic<std::size_t> next{0};std::atomic<bool> stop{false};std::atomic<int> failure{0};std::atomic<std::size_t> finished{0};
                        RoiOperationRequest threadedCheck=request;threadedCheck.getCancelled={};
                        const auto recordFailure=[&](RoiError error){int expected=0;failure.compare_exchange_strong(expected,int(error));stop.store(true,std::memory_order_relaxed);};
                        const auto worker=[&](bool mainThread){
                            RowScratch scratch;
                            try{
                                for(;;){
                                    if(stop.load(std::memory_order_relaxed))break;
                                    const std::size_t k=next.fetch_add(1,std::memory_order_relaxed);
                                    if(k>=zCount)break;
                                    if(mainThread)CheckCancel(request);
                                    else if(std::chrono::steady_clock::now()>=threadedCheck.deadline)throw Failure{RoiError::DeadlineExceeded,"ROI operation deadline exceeded."};
                                    const std::int64_t z=ex[4]+std::int64_t(k);Cells local;
                                    processSlice(z,mainThread?request:threadedCheck,local,scratch);
                                    slices[k]=std::move(local);
                                }
                            }catch(const Failure& e){recordFailure(e.error);}
                            catch(const std::bad_alloc&){recordFailure(RoiError::TooLarge);}
                            catch(...){recordFailure(RoiError::InvalidRequest);}
                            finished.fetch_add(1,std::memory_order_relaxed);
                        };
                        std::vector<std::thread> pool;pool.reserve(parallelWorkers-1);
                        for(std::size_t i=1;i<parallelWorkers;++i){
                            if(InjectParallelThreadCreateFailure(3)){recordFailure(RoiError::InvalidRequest);break;}
                            try{pool.emplace_back(worker,false);}catch(...){recordFailure(RoiError::InvalidRequest);break;}}
                        worker(true);
                        const int meshCancelled=WaitWorkersWithCancel(pool,finished,pool.size()+1,request,stop,failure);
                        for(auto& thread:pool)thread.join();
                        if(meshCancelled){int expected=0;failure.compare_exchange_strong(expected,meshCancelled==1?int(RoiError::Cancelled):int(RoiError::DeadlineExceeded));}
                        if(failure.load()){
                            const auto code=static_cast<RoiError>(failure.load());
                            throw Failure{code,code==RoiError::Cancelled?"ROI operation cancelled.":code==RoiError::DeadlineExceeded?"ROI operation deadline exceeded.":code==RoiError::TooLarge?"ROI allocation failed.":"ROI mesh selection failed."};
                        }
                        for(auto& slice:slices)for(const auto& row:slice.GetRows())for(const auto& run:row.second)cells.InsertRun({run.first,row.first[0],row.first[1]},run.second);
                    }
                    add(GetVoxelDefinition(request.source,cells));
                }
            }
        },request.params);
        CheckCancel(request);result.error=RoiError::None;result.provenance=GetOperationProvenance(request);
    } catch (const Failure& e) {result.error=e.error;result.message=e.message;result.rois.clear();}
    catch (const std::bad_alloc&) {result.error=RoiError::TooLarge;result.message="ROI allocation failed.";result.rois.clear();}
    catch (...) {result.error=RoiError::InvalidRequest;result.message="ROI operation failed.";result.rois.clear();}
    return result;
}

RoiOperationResult RoiService::SetOperation(const RoiOperationRequest& request)
{
    auto result=GetOperation(m_store.GetDataGraph(),request);
    if (result.error!=RoiError::None) return result;
    try {
        const auto signature=PreparedSignature(request,result);
        return SetOperationCommit(request,std::move(result),signature);
    }
    catch (const std::bad_alloc&) {
        RoiOperationResult rejected;
        rejected.error=RoiError::TooLarge;
        rejected.message="ROI operation allocation failed.";
        return rejected;
    }
    catch (...) {
        RoiOperationResult rejected;
        rejected.error=RoiError::InvalidRequest;
        rejected.message="ROI operation failed.";
        return rejected;
    }
}
RoiOperationResult RoiService::SetOperationCommit(const RoiOperationRequest& request,
    RoiOperationResult result, const std::string& expectedSignature)
{
    if (result.error!=RoiError::None) return result;
    try {
        if (expectedSignature.empty()
            || expectedSignature != PreparedSignature(request, result)) {
            RoiOperationResult rejected;
            rejected.error = RoiError::InvalidRequest;
            rejected.message = "Prepared ROI no longer matches the operation input/parameters.";
            return rejected;
        }
        CheckCancel(request);const auto graph=m_store.GetDataGraph();
        const auto binding=graph.view->GetDataBinding(roiCatalogBinding).value_or(DataBinding{std::string(roiCatalogBinding)});
        const auto catalogData=binding.target ? graph.view->GetData(*binding.target):DataSnapshot{};
        const auto* catalog=catalogData ? dynamic_cast<const RoiCatalogPayload*>(catalogData->payload.get()):nullptr;
        Require(!binding.target || catalog,RoiError::MissingInput,"ROI catalog cannot be read.");
        auto entries=catalog ? catalog->GetEntries():std::vector<RoiCatalogEntry>{};
        const auto* components=std::get_if<RoiComponentParams>(&request.params);
        const bool split=components && components->operation==RoiComponentOperation::Split;
        const bool update=request.output==RoiOutputMode::UpdateTarget && !split;
        Require(request.output==RoiOutputMode::UpdateTarget || request.output==RoiOutputMode::CreateNew,RoiError::InvalidRequest,"Invalid ROI output mode.");
        auto selected=entries.end();
        if (update || (split && !components->keepInput)) {
            Require(request.target.has_value(),RoiError::MissingInput,"ROI update target is required.");
            selected=std::find_if(entries.begin(),entries.end(),[&](const auto& e){return e.geometry.entityId==request.target->entityId;});
            Require(selected!=entries.end(),RoiError::MissingInput,"ROI target is no longer in the catalog.");
            Require(selected->geometry==*request.target,RoiError::RevisionConflict,"ROI target changed during the operation.");
        }
        if(const auto* gray=std::get_if<RoiThresholdParams>(&request.params))
            for(const auto& ref:GetThresholdInputs(*gray))(void)GetRead(graph,ref,request.source);
        DataTransaction tx;
        if (request.expectedSourceBinding) {
            const auto& b=*request.expectedSourceBinding;Require(b.target==request.source,RoiError::InvalidRequest,"ROI source binding does not match the operation.");
            DataExpectation e;e.kind=DataExpectationKind::Binding;e.binding=b.name;e.expectedBindingRevision=b.revision;e.isTargetChecked=true;e.expectedTarget=b.target;tx.expectations.push_back(std::move(e));
        }
        if (split && !components->keepInput) {DataExpectation e;e.entityId=request.target->entityId;e.expectedGeneration=request.target->generation;tx.expectations.push_back(e);entries.erase(selected);}
        for (auto& roi:result.rois) {
            Require(!roi.metadata.name.empty() && roi.metadata.name.size()<=256 && roi.metadata.group.size()<=256
                && roi.metadata.description.size()<=4096,RoiError::InvalidRequest,"ROI output metadata is invalid.");
            const DataRevisionRef ref=update ? DataRevisionRef{request.target->entityId,request.target->generation+1}:DataRevisionRef{m_store.CreateDataEntityId(),1};
            Require(ref.generation!=0,RoiError::TooLarge,"ROI generation exhausted.");
            if (update) Require(roi.definition.source==request.source,RoiError::SourceMismatch,"Cross-source copying requires a new ROI object.");
            const auto* transform=std::get_if<RoiTransformParams>(&request.params);
            Require(roi.definition.source==(transform ? transform->targetSource.value_or(request.source):request.source),RoiError::SourceMismatch,"ROI candidate source differs from the operation.");
            auto inputs=RoiEvaluator::GetInputs(roi.definition);
            if (request.target) inputs.push_back({"operation-input-0",*request.target});
            if (const auto* boolean=std::get_if<RoiBooleanParams>(&request.params)) for (std::size_t i=0;i<boolean->operands.size();++i) inputs.push_back({"operation-input-"+std::to_string(i+1),boolean->operands[i]});
            if (const auto* gray=std::get_if<RoiThresholdParams>(&request.params)) {std::size_t i=0;for(const auto& ref:GetThresholdInputs(*gray))inputs.push_back({"operation-input-grow-"+std::to_string(i++),ref});}
            if (const auto* mesh=std::get_if<RoiMeshParams>(&request.params)) inputs.push_back({"operation-mesh",mesh->mesh});
            if (const auto* invert=std::get_if<RoiInvertParams>(&request.params);invert && invert->domain)inputs.push_back({"operation-input-domain",*invert->domain});
            tx.outputs.push_back({ref.entityId,ref.generation-1,DataTypes::roiGeometry,std::move(inputs),std::make_shared<const RoiGeometryPayload>(roi.definition),GetOperationProvenance(request)});
            if (update) *selected={ref,roi.metadata};else entries.push_back({ref,roi.metadata});
            roi.revision=roi.currentRevision=ref;roi.catalogRevision=binding.revision+1;
        }
        std::sort(entries.begin(),entries.end(),[](const auto& a,const auto& b){return a.geometry.entityId<b.geometry.entityId;});
        const DataRevisionRef catalogRef=catalogData ? DataRevisionRef{catalogData->self.entityId,catalogData->self.generation+1}:DataRevisionRef{m_store.CreateDataEntityId(),1};
        Require(catalogRef.generation!=0,RoiError::TooLarge,"ROI catalog generation exhausted.");std::vector<DataInputRef> inputs;
        for (std::size_t i=0;i<entries.size();++i) inputs.push_back({"roi-"+std::to_string(i),entries[i].geometry});
        tx.outputs.push_back({catalogRef.entityId,catalogRef.generation-1,DataTypes::roiCatalog,std::move(inputs),std::make_shared<const RoiCatalogPayload>(std::move(entries)),DataProvenance{"Host.Roi","set-catalog","1",{}}});
        for (auto& draft:tx.outputs) {
            bool explicitScope=false;for (const auto& input:draft.inputs) {
                const auto data=graph.view->GetData(input.source);if (GetInputTransient(data)) explicitScope=true;
                for (const auto& staged:tx.outputs) if (staged.entityId==input.source.entityId && staged.expectedGeneration+1==input.source.generation && staged.lifetimeScope) explicitScope=true;
            }if (explicitScope) {draft.lifetimeScope=m_store.CreateDataEntityId();draft.lifetimePolicy=DataLifetimePolicy::ExplicitRetirement;}
        }
        tx.bindings.push_back({std::string(roiCatalogBinding),binding.revision,true,binding.target,catalogRef});CheckCancel(request);
        const auto committed=m_store.SetDataCommit(std::move(tx));
        Require(committed.status==DataCommitStatus::Succeeded,committed.failureReason==DataCommitFailure::ExpectationFailed ? RoiError::RevisionConflict:RoiError::CommitFailed,"ROI batch transaction was rejected.");result.commitId=committed.commitId;
    } catch (const Failure& e) {result.error=e.error;result.message=e.message;result.rois.clear();}
    catch (const std::bad_alloc&) {result.error=RoiError::TooLarge;result.message="ROI commit allocation failed.";result.rois.clear();}
    catch (...) {result.error=RoiError::CommitFailed;result.message="ROI operation commit failed.";result.rois.clear();}
    return result;
}
