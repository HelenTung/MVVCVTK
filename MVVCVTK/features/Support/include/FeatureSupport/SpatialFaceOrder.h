#pragma once
#include "Data/DataPayloads.h"
#include "MappedArrayStorage.h"
#include "PagedArray.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <functional>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace FeatureInternal {
// 只排列显示索引，正式面数组及其编号不变。小索引保持 32 位。
class SpatialFaceOrder final {
public:
    using Cancel=std::function<bool()>;
    static constexpr std::size_t pageFaces=65536;
    static constexpr bool GetUses32BitForCount(std::uint64_t count) noexcept {return count==0||count-1<=UINT32_MAX;}
    static SpatialFaceOrder Build(const SurfaceMeshPayload& mesh,const Cancel& cancel,std::size_t page=pageFaces)
    {
        if(!page||page>pageFaces)throw std::invalid_argument("Invalid spatial display page size.");
        SpatialFaceOrder result;
        if(GetUses32BitForCount(mesh.GetTriangleIndices().size()/3))result.Set<std::uint32_t>(mesh,cancel,page);
        else result.Set<std::uint64_t>(mesh,cancel,page);
        return result;
    }
    std::uint64_t GetFace(std::size_t spatial) const {return std::visit([&](const auto& order)->std::uint64_t{return order.at(spatial);},m_order);}
    std::uint64_t GetSpatial(std::size_t face) const {return std::visit([&](const auto& inverse)->std::uint64_t{return inverse.at(face);},m_inverse);}
    bool GetIs32Bit() const noexcept {return m_order.index()==0;}
    std::pair<std::size_t,std::size_t> GetRange(std::size_t begin,std::size_t end,
        std::uint64_t first,std::uint64_t last,std::uint64_t* records=nullptr) const
    {
        return std::visit([&](const auto& order){
            if(begin>end||end>order.size())throw std::out_of_range("Display page range is unavailable.");
            const auto compare=[&](auto id,std::uint64_t target){if(records)++*records;return static_cast<std::uint64_t>(id)<target;};
            const auto low=std::lower_bound(order.begin()+begin,order.begin()+end,first,compare);
            const auto high=std::lower_bound(low,order.begin()+end,last,compare);
            return std::make_pair(static_cast<std::size_t>(low-order.begin()),static_cast<std::size_t>(high-order.begin()));
        },m_order);
    }
private:
    template<class Index> struct Entry final {std::uint32_t key=0;Index face=0;};
    static void Check(const Cancel& cancel){if(cancel&&cancel())throw std::runtime_error("Display spatial ordering cancelled.");}
    // P1：显示源并行分派。线程上限沿用 Data 层显示路径的既有配额
    // min(6, 逻辑线程/4)（ImagePeakParallelDispatch.h），元素区间按线程连续切分、
    // 输出位置固定，取消与异常按原语义上报。
    // 不叠线程的显式依据：
    // 1) 唯一调用链是 SpatialMeshSource::Build（SpatialMeshSource.h:61），
    //    其调用点为 SurfaceDeterminationHostFeature.cpp:613（显示准备）、
    //    SurfaceMeshPreparation.cpp:20（PrepareSurfaceDisplay）、
    //    SurfaceGeometryStorage.h（SelectionOnly 选区显示源，同一计算 worker、
    //    BuildSurface 返回之后）和 GapDisplayData.h:155（Gap 显示准备）；均不在
    //    SurfaceCpu 的 RunPointSampling/RunComponentJobs 线程内，也不在
    //    CpuSamplingLease 持有期内。
    // 2) 本分派自身最多 6 个 worker；SurfaceCpu 上限 12（24 核的一半）。
    //    即使两者并发，最坏 18/32 逻辑线程，仍保留一半以上核心。
    // 3) Support 层不能依赖 SurfaceDetermination 的私有 CpuSamplingLease；
    //    因此这里使用独立、上界固定的显示配额，而不是无上限的裸线程。
    // 显示源构建可能被多个 feature（Surface/Gap）并发触发；串行化后同一时刻最多
    // 一个显示构建的 6 个 worker，SurfaceCpu 独立上限 12，最坏 18/32 逻辑线程。
    static std::mutex& GetDisplayBuildMutex() { static std::mutex mutex; return mutex; }
    static unsigned GetParallelThreads(std::size_t work)
    {
        const auto logical=std::max(1U,std::thread::hardware_concurrency());
        const auto limit=std::max(1U,std::min(6U,logical/4));
        const auto byWork=static_cast<unsigned>(std::max<std::size_t>(1,work/131072));
        return std::min(limit,byWork);
    }
    static std::vector<std::pair<std::size_t,std::size_t>> GetRanges(std::size_t count,unsigned threads)
    {
        std::vector<std::pair<std::size_t,std::size_t>> ranges;
        if(!threads)threads=1;
        ranges.reserve(threads);
        const auto width=count/threads,extra=count%threads;
        std::size_t begin=0;
        for(unsigned worker=0;worker<threads;++worker){const auto length=width+(worker<extra?1:0);ranges.emplace_back(begin,begin+length);begin+=length;}
        return ranges;
    }
    template<class Body> static void RunRanges(const std::vector<std::pair<std::size_t,std::size_t>>& ranges,Body&& body)
    {
        const auto threads=static_cast<unsigned>(ranges.size());
        if(threads<=1){body(ranges.front().first,ranges.front().second,0u);return;}
        std::vector<std::thread> workers;workers.reserve(threads-1);
        std::vector<std::exception_ptr> failures(threads);
        const auto run=[&](unsigned worker) noexcept {
            try{body(ranges[worker].first,ranges[worker].second,worker);}
            catch(...){failures[worker]=std::current_exception();}
        };
        unsigned started=1;
        for(;started<threads;++started){try{workers.emplace_back(run,started);}catch(...){break;}}
        run(0);
        for(;started<threads;++started)run(started);
        for(auto& worker:workers)if(worker.joinable())worker.join();
        for(auto& failure:failures)if(failure)std::rethrow_exception(failure);
    }
    static std::uint32_t Spread(std::uint32_t x) noexcept
    {
        x=(x|(x<<16))&0x030000FFU;x=(x|(x<<8))&0x0300F00FU;
        x=(x|(x<<4))&0x030C30C3U;return (x|(x<<2))&0x09249249U;
    }
    // 内存预算：坐标缓冲 + 键/交换 + 顺序/逆序各一份；超出上限或分配失败回退到原始逐面实现。
    // 预算按饱和加法计算，避免 points*8 + count*entry 溢出成小值。
    static constexpr std::size_t workingMemoryLimit=512ull*1024*1024;
    static bool ExceedsBudget(std::size_t pointsCount,std::size_t faceCount,std::size_t entryBytes) noexcept
    {
        const auto limit=workingMemoryLimit;
        if(pointsCount>limit/sizeof(double))return true;
        const auto pointBytes=pointsCount*sizeof(double);
        if(!entryBytes || faceCount>(limit-pointBytes)/entryBytes)return true;
        return pointBytes+faceCount*entryBytes>limit;
    }
    template<class Index> void Set(const SurfaceMeshPayload& mesh,const Cancel& cancel,std::size_t page)
    {
        const auto count=mesh.GetTriangleIndices().size()/3;
        if(ExceedsBudget(mesh.GetPointValues().size(),count,sizeof(Entry<Index>)*2+sizeof(Index)*2))
            return SetDirect<Index>(mesh,cancel,page);
        // 可选加速只在内存成功分配时生效；取消与读取错误原样上抛，不当作内存失败吞掉。
        std::lock_guard<std::mutex> displayBuildLock(GetDisplayBuildMutex());
        try{return SetBuffered<Index>(mesh,cancel,page);}
        catch(const std::bad_alloc&){}
        catch(const std::length_error&){}
        return SetDirect<Index>(mesh,cancel,page);
    }
    template<class Index> void SetBuffered(const SurfaceMeshPayload& mesh,const Cancel& cancel,std::size_t page)
    {
        const auto count=mesh.GetTriangleIndices().size()/3;
        // 正式显示目录使用调用方的 owner；radix 工作文件在本函数结束时独立释放。
        DataArray<Index> order(count),inverse(count);
        if(!count){m_order=std::move(order);m_inverse=std::move(inverse);return;}
        const auto& points=mesh.GetPointValues();const auto& faces=mesh.GetTriangleIndices();
        // P1：坐标先顺序读入连续缓冲，键计算不再对临时映射文件逐面随机读取；
        // 排序工作区也放在内存里，避免多线程写入映射文件引起的缺页争用。
        std::vector<double> coordinates(points.size());
        const auto inf=std::numeric_limits<double>::infinity();
        std::array<double,3> low{inf,inf,inf},high{-inf,-inf,-inf};
        for(std::size_t offset=0,written=0;offset<points.size();) {
            Check(cancel);const auto chunk=points.GetChunk(offset,3*65536,cancel);
            if(chunk.error!=MeshReadError::None || chunk.values.empty())throw std::runtime_error("Display point block read failed.");
            std::copy(chunk.values.begin(),chunk.values.end(),coordinates.begin()+written);
            for(std::size_t i=0;i<chunk.values.size();i+=3)for(unsigned a=0;a<3;++a){low[a]=std::min(low[a],chunk.values[i+a]);high[a]=std::max(high[a],chunk.values[i+a]);}
            offset=chunk.nextOffset;written+=chunk.values.size();
        }
        const auto threads=GetParallelThreads(count);
        const auto ranges=GetRanges(count,threads);
        {
            std::vector<Entry<Index>> keys(count),scratch(count);
            // 键只依赖单个三角形自身的 9 个坐标：按面区间并行生成，输出位置固定，结果与串行逐位一致。
            RunRanges(ranges,[&](std::size_t first,std::size_t last,unsigned){
                for(std::size_t base=first;base<last;) {
                  Check(cancel);const auto n=std::min(std::size_t(4096),last-base);
                  const auto chunk=faces.GetChunk(base*3,3*n,cancel);
                  if(chunk.error!=MeshReadError::None || chunk.values.empty())throw std::runtime_error("Display topology block read failed.");
                  for(std::size_t local=0;local<chunk.values.size()/3;++local) {
                    const auto face=base+local;
                    std::array<std::array<double,3>,3> vertices{};
                    for(unsigned corner=0;corner<3;++corner){const auto index=static_cast<std::size_t>(chunk.values[3*local+corner])*3;
                        vertices[corner][0]=coordinates[index];vertices[corner][1]=coordinates[index+1];vertices[corner][2]=coordinates[index+2];}
                    std::array<std::uint32_t,3> bin{};
                    for(unsigned axis=0;axis<3;++axis) {
                        if(high[axis]==low[axis]){bin[axis]=512;continue;}
                        const std::array<double,3> p{vertices[0][axis],vertices[1][axis],vertices[2][axis]};
                        const auto scale=std::max({std::abs(p[0]),std::abs(p[1]),std::abs(p[2])});
                        const double center=scale==0?0:((p[0]/scale+p[1]/scale+p[2]/scale)/3.)*scale;
                        const auto width=high[axis]-low[axis];
                        const auto fraction=high[axis]==low[axis]?.5:std::isfinite(width)?(center-low[axis])/width
                            :(center*.5-low[axis]*.5)/(high[axis]*.5-low[axis]*.5);
                        bin[axis]=static_cast<std::uint32_t>(std::clamp(fraction,0.,1.)*1023.+.5);
                    }
                    keys[face]={Spread(bin[0])|(Spread(bin[1])<<1)|(Spread(bin[2])<<2),static_cast<Index>(face)};
                  }
                  base+=chunk.values.size()/3;
                }
            });
            // 稳定 LSD 基数排序：直方图按线程顺序合并、块内保持原始面序，结果与串行一致。
            for(unsigned shift=0;shift<30;shift+=10) {
                std::vector<std::array<std::size_t,1024>> hist(ranges.size());
                RunRanges(ranges,[&](std::size_t first,std::size_t last,unsigned worker){
                    auto& counts=hist[worker];
                    for(std::size_t i=first;i<last;++i)++counts[(keys[i].key>>shift)&1023U];
                });
                std::array<std::size_t,1024> start{};
                std::size_t total=0;
                for(unsigned bucket=0;bucket<1024;++bucket){start[bucket]=total;for(auto& counts:hist)total+=counts[bucket];}
                std::vector<std::array<std::size_t,1024>> cursor(hist.size());
                for(unsigned bucket=0;bucket<1024;++bucket){auto next=start[bucket];for(std::size_t worker=0;worker<hist.size();++worker){cursor[worker][bucket]=next;next+=hist[worker][bucket];}}
                RunRanges(ranges,[&](std::size_t first,std::size_t last,unsigned worker){
                    auto& offsets=cursor[worker];
                    for(std::size_t i=first;i<last;++i)scratch[offsets[(keys[i].key>>shift)&1023U]++]=keys[i];
                });
                keys.swap(scratch);
            }
            // 排序与逆序回填先在内存完成（DataArray 是映射文件，随机写代价高），最后顺序写回。
            std::vector<Index> orderMemory(count),inverseMemory(count);
            for(std::size_t i=0;i<count;++i)orderMemory[i]=keys[i].face;
            std::vector<Entry<Index>>().swap(keys);
            std::vector<Entry<Index>>().swap(scratch);
            const auto pages=(count+page-1)/page;
            const auto pageRanges=GetRanges(pages,GetParallelThreads(pages*page));
            RunRanges(pageRanges,[&](std::size_t firstPage,std::size_t lastPage,unsigned){
                for(auto p=firstPage;p<lastPage;++p){Check(cancel);const auto begin=p*page;const auto end=std::min(count,begin+page);
                    std::sort(orderMemory.begin()+begin,orderMemory.begin()+end);
                    for(auto i=begin;i<end;++i)inverseMemory[orderMemory[i]]=static_cast<Index>(i);}
            });
            for(std::size_t i=0;i<count;++i){order[i]=orderMemory[i];inverse[i]=inverseMemory[i];}
        }
        Check(cancel);
        m_order=std::move(order);m_inverse=std::move(inverse);
    }
    template<class Index> void SetDirect(const SurfaceMeshPayload& mesh,const Cancel& cancel,std::size_t page)
    {
        const auto count=mesh.GetTriangleIndices().size()/3;
        // 正式显示目录使用调用方的 owner；radix 工作文件在本函数结束时独立释放。
        DataArray<Index> order(count),inverse(count);
        if(!count){m_order=std::move(order);m_inverse=std::move(inverse);return;}
        const auto& points=mesh.GetPointValues();const auto& faces=mesh.GetTriangleIndices();
        const auto inf=std::numeric_limits<double>::infinity();
        std::array<double,3> low{inf,inf,inf},high{-inf,-inf,-inf};
        for(std::size_t offset=0;offset<points.size();) {
            Check(cancel);const auto chunk=points.GetChunk(offset,3*4096,cancel);
            if(chunk.error!=MeshReadError::None || chunk.values.empty())throw std::runtime_error("Display point block read failed.");
            for(std::size_t i=0;i<chunk.values.size();i+=3)for(unsigned a=0;a<3;++a){low[a]=std::min(low[a],chunk.values[i+a]);high[a]=std::max(high[a],chunk.values[i+a]);}
            offset=chunk.nextOffset;
        }
        {
            ResultArrayStorage workspace(0);
            DataArray<Entry<Index>> keys(workspace.GetStorage()),scratch(workspace.GetStorage());
            keys.resize(count);scratch.resize(count);
            for(std::size_t first=0;first<count;) {
              Check(cancel);const auto chunk=faces.GetChunk(first*3,3*std::min(std::size_t(4096),count-first),cancel);
              if(chunk.error!=MeshReadError::None || chunk.values.empty())throw std::runtime_error("Display topology block read failed.");
              for(std::size_t local=0;local<chunk.values.size()/3;++local) {
                const auto face=first+local;
                // 随机坐标只读取当前三角形的 9 个值，工作区不随完整点数增长。
                std::array<std::array<double,3>,3> vertices{};
                for(unsigned corner=0;corner<3;++corner)MeshPayloadBuilder::CopyValues(points,
                    static_cast<std::size_t>(chunk.values[3*local+corner])*3,3,vertices[corner].data());
                std::array<std::uint32_t,3> bin{};
                for(unsigned axis=0;axis<3;++axis) {
                    if(high[axis]==low[axis]){bin[axis]=512;continue;}
                    const std::array<double,3> p{vertices[0][axis],vertices[1][axis],vertices[2][axis]};
                    const auto scale=std::max({std::abs(p[0]),std::abs(p[1]),std::abs(p[2])});
                    const double center=scale==0?0:((p[0]/scale+p[1]/scale+p[2]/scale)/3.)*scale;
                    const auto width=high[axis]-low[axis];
                    const auto fraction=high[axis]==low[axis]?.5:std::isfinite(width)?(center-low[axis])/width
                        :(center*.5-low[axis]*.5)/(high[axis]*.5-low[axis]*.5);
                    bin[axis]=static_cast<std::uint32_t>(std::clamp(fraction,0.,1.)*1023.+.5);
                }
                keys[face]={Spread(bin[0])|(Spread(bin[1])<<1)|(Spread(bin[2])<<2),static_cast<Index>(face)};
              }
              first+=chunk.values.size()/3;
            }
            for(unsigned shift=0;shift<30;shift+=10) {
                std::array<std::size_t,1024> offsets{};
                for(std::size_t i=0;i<count;++i){if(!(i%4096))Check(cancel);++offsets[(keys[i].key>>shift)&1023U];}
                std::size_t total=0;for(auto& offset:offsets){const auto n=offset;offset=total;total+=n;}
                for(std::size_t i=0;i<count;++i){if(!(i%4096))Check(cancel);scratch[offsets[(keys[i].key>>shift)&1023U]++]=keys[i];}
                keys.swap(scratch);
            }
            for(std::size_t i=0;i<count;++i){if(!(i%4096))Check(cancel);order[i]=keys[i].face;}
            // 空间页内部按原始面号排序，范围查询只需二分，不再线性扫描叶子中的面。
            for(std::size_t begin=0;begin<count;begin+=page) {
                Check(cancel);const auto end=std::min(count,begin+page);std::size_t compared=0;
                std::sort(order.begin()+begin,order.begin()+end,[&](Index a,Index b){if(!(compared++%4096))Check(cancel);return a<b;});
                for(auto i=begin;i<end;++i){if(!(i%4096))Check(cancel);inverse[order[i]]=static_cast<Index>(i);}
            }
            Check(cancel);workspace.Finish();
        }
        m_order=std::move(order);m_inverse=std::move(inverse);
    }
    std::variant<DataArray<std::uint32_t>,DataArray<std::uint64_t>> m_order,m_inverse;
};
} // namespace FeatureInternal
