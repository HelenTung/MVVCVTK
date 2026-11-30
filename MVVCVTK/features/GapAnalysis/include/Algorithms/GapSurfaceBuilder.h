#pragma once

#include "GapAnalysisTypes.h"
#include "GapPerfLog.h"
#include "PagedArray.h"
#include "MeshVtkStorage.h"
#include "Host/RoiReadTypes.h"
#include "BackedVtkArray.h"
#include "MappedArrayStorage.h"
#include "GapOccupiedBlocks.h"
#include <vtkCellArray.h>
#include <vtkCellData.h>
#include <vtkFlyingEdges3D.h>
#include <vtkIntArray.h>
#include <vtkMatrix3x3.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPointData.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

struct GapSurfaceRange final {
    std::int32_t id = 0;
    std::uint64_t firstPoint = 0, pointCount = 0, firstTriangle = 0, triangleCount = 0;
};
// 正式提面直接写入几何文件；临时掩膜和点复用表均不累积完整 RAM 网格。
// 巨型连通孔腔不生成原始噪声网：按自适应步长提取展示壳；统计、目录和 2D 标签仍用精确标签。
class GapSurfaceBuilder final {
    template<class Key> using PointMap = std::map<Key,vtkIdType,std::less<Key>,
        DataArrayAllocator<std::pair<const Key,vtkIdType>>>;
public:
    static std::shared_ptr<const SurfaceMeshPayload> BuildPayload(vtkImageData* image,
        const DataArray<VoidRegion>& regions,const std::atomic<bool>& stopping,
        const RoiReadSnapshot& roi={},const DataArray<VoidRegion>* parents=nullptr,const std::string& frame="RAS",DataArray<GapSurfaceRange>* ranges=nullptr,bool useOccupancyIndex=true,
        const std::shared_ptr<DataArrayStorage>& storage={}) {
        if(!image||image->GetScalarType()!=VTK_INT||image->GetNumberOfScalarComponents()!=1)return {};
        GapPerf::Timer perfTotal,perfStage;
        PagedArray<double> points,labels;PagedArray<std::uint64_t> cells;
        if(ranges)ranges->clear();
        int source[6];image->GetExtent(source);
        vtkIdType expected=1;
        for(int axis=0;axis<3;++axis) {
            const auto size=std::int64_t(source[axis*2+1])-source[axis*2]+1;
            if(size<=0||size>std::numeric_limits<vtkIdType>::max()/expected)return {};
            expected*=size;
        }
        auto* scalars=image->GetPointData()->GetScalars();
        if(!scalars||scalars->GetNumberOfTuples()!=expected||!scalars->GetVoidPointer(0))return {};
        GapRegionIndex parentIndex{std::less<std::int32_t>{},
            DataArrayAllocator<std::pair<const std::int32_t,const VoidRegion*>>(storage)};
        if(parents)for(const auto& region:*parents)if(!parentIndex.emplace(region.id,&region).second)return {};
        const auto directory=GetGapOccupiedBlocks(image,regions,parentIndex,parents!=nullptr,stopping,useOccupancyIndex,storage);
        if(!directory)return {};
        GapPerf::Log("surface.occupied",perfStage.ResetMs());

        // 1. 目录去重与几何校验先串行完成，失败语义与旧实现一致。
        PagedMap<std::int32_t,bool> seen;
        for(const auto& region:regions) {
            if(stopping.load())return {};
            if(region.id<=0||seen.Find(region.id))return {};seen.Insert(region.id,true);
            if(region.voxelCount==0)continue;
            const VoidRegion* parent=&region;
            if(parents){const auto found=parentIndex.find(region.id);if(found==parentIndex.end())return {};parent=found->second;}
            for(int axis=0;axis<3;++axis)if(parent->bbox[axis*2]<source[axis*2]||parent->bbox[axis*2+1]>source[axis*2+1]
                ||parent->bbox[axis*2]>parent->bbox[axis*2+1]||parent->bbox[axis*2]==INT_MIN||parent->bbox[axis*2+1]==INT_MAX)return {};
        }

        // 2. 坐标换算参数只取一次；工作线程不调用 VTK 的可缓存方法。
        double origin[3],spacing[3];image->GetOrigin(origin);image->GetSpacing(spacing);
        const auto* direction=image->GetDirectionMatrix();
        double axisDir[3][3]{};
        for(int row=0;row<3;++row)for(int col=0;col<3;++col)
            axisDir[row][col]=direction?direction->GetElement(row,col):(row==col?1.0:0.0);
        const auto* labelBase=static_cast<const int*>(scalars->GetVoidPointer(0));
        const std::int64_t dims[3]={source[1]-source[0]+1,source[3]-source[2]+1,source[5]-source[4]+1};
        const auto pointAt=[&](const std::array<double,3>& index,const double* pointOrigin,
            const double* pointSpacing,double* point) {
            for(int row=0;row<3;++row) {
                double value=pointOrigin[row];
                for(int col=0;col<3;++col)value+=axisDir[row][col]*pointSpacing[col]*index[col];
                point[row]=value;
            }
        };

        constexpr std::int64_t blockCells=64;
        struct RegionOutput final {
            PagedArray<double> points,labels;
            PagedArray<std::uint64_t> cells;
            std::uint64_t blocks=0;
        };
        const auto appendPoint=[&](PagedArray<double>& target,const double* value) {
            const auto old=target.size();
            if(old/3==std::size_t(std::numeric_limits<vtkIdType>::max()))throw std::length_error("Gap point indices overflow.");
            target.ResizeUninitialized(old+3);
            std::memcpy(target.data()+old,value,3*sizeof(double));
        };
        const auto appendTriangle=[&](RegionOutput& output,const std::array<vtkIdType,3>& ids) {
            if(output.cells.size()/3>=std::size_t(std::numeric_limits<vtkIdType>::max()/4))throw std::length_error("Gap cell indices overflow.");
            const auto oldCells=output.cells.size(),oldLabels=output.labels.size();
            output.cells.ResizeUninitialized(oldCells+3);
            auto* cellTarget=output.cells.data()+oldCells;
            for(int i=0;i<3;++i)cellTarget[i]=static_cast<std::uint64_t>(ids[i]);
            output.labels.ResizeUninitialized(oldLabels+1);
            output.labels.data()[oldLabels]=0; // 调用方随后写入区域编号。
        };

        // 3. 普通区域：按 64 cell 块提取；ROI 路径保留逐三角形精确裁剪。
        const auto processBlocks=[&](const VoidRegion& region,RegionOutput& output,vtkImageData* mask,
            vtkFlyingEdges3D* filter)->bool {
            const VoidRegion* parent=&region;
            if(parents){const auto found=parentIndex.find(region.id);if(found==parentIndex.end())return false;parent=found->second;}
            PagedMap<std::array<std::int64_t,3>,vtkIdType,PagedArrayHash<std::int64_t,3>> indexPoints;
            PagedMap<std::array<double,3>,vtkIdType,PagedArrayHash<double,3>> clippedPoints;
            const auto insertPoint=[&](const std::array<double,3>& p) {
                const auto id=static_cast<vtkIdType>(output.points.size()/3);
                appendPoint(output.points,p.data());
                return id;
            };
            const auto insertCell=[&](const vtkIdType* ids) {
                appendTriangle(output,{ids[0],ids[1],ids[2]});
                output.labels.data()[output.labels.size()-1]=region.id;
            };
            const auto firstBlock=std::lower_bound(directory->blocks.begin(),directory->blocks.end(),region.id,
                [](const auto& block,auto id){return block.id<id;});
            const auto lastBlock=std::upper_bound(firstBlock,directory->blocks.end(),region.id,
                [](auto id,const auto& block){return id<block.id;});
            const std::uint64_t nx=(std::int64_t(parent->bbox[1])-parent->bbox[0]+1)/blockCells+1;
            const std::uint64_t ny=(std::int64_t(parent->bbox[3])-parent->bbox[2]+1)/blockCells+1;
            const std::uint64_t nz=(std::int64_t(parent->bbox[5])-parent->bbox[4]+1)/blockCells+1;
            if(nx>UINT64_MAX/ny||nx*ny>UINT64_MAX/nz)return false;
            const auto blockCount=directory->isIndexed?static_cast<std::uint64_t>(lastBlock-firstBlock):nx*ny*nz;
            for(std::uint64_t block=0;block<blockCount;++block) {
                const auto* indexed=directory->isIndexed?&firstBlock[static_cast<std::ptrdiff_t>(block)]:nullptr;
                const auto x=std::int64_t(parent->bbox[0])-1+blockCells*(indexed?indexed->x:static_cast<std::int64_t>(block%nx));
                const auto y=std::int64_t(parent->bbox[2])-1+blockCells*(indexed?indexed->y:static_cast<std::int64_t>((block/nx)%ny));
                const auto z=std::int64_t(parent->bbox[4])-1+blockCells*(indexed?indexed->z:static_cast<std::int64_t>(block/(nx*ny)));
                if(stopping.load())return false;
                ++output.blocks;
                const std::array<std::int64_t,3> start{x,y,z};
                const std::array<int,3> dimensions{
                    static_cast<int>(std::min(blockCells,std::int64_t(parent->bbox[1])+1-x)+1),
                    static_cast<int>(std::min(blockCells,std::int64_t(parent->bbox[3])+1-y)+1),
                    static_cast<int>(std::min(blockCells,std::int64_t(parent->bbox[5])+1-z)+1)};
                mask->SetDimensions(dimensions[0],dimensions[1],dimensions[2]);mask->AllocateScalars(VTK_UNSIGNED_CHAR,1);
                auto* data=static_cast<unsigned char*>(mask->GetScalarPointer());
                std::fill_n(data,std::size_t(dimensions[0])*dimensions[1]*dimensions[2],0);
                // 包围盒比块小时，未填充的采样保持 0；它们同样是背景样本，参与全 0/全 1 判定。
                const auto fillLowX=std::max(x,std::int64_t(parent->bbox[0])),fillHighX=std::min(x+dimensions[0]-1,std::int64_t(parent->bbox[1]));
                const auto fillLowY=std::max(y,std::int64_t(parent->bbox[2])),fillHighY=std::min(y+dimensions[1]-1,std::int64_t(parent->bbox[3]));
                const auto fillLowZ=std::max(z,std::int64_t(parent->bbox[4])),fillHighZ=std::min(z+dimensions[2]-1,std::int64_t(parent->bbox[5]));
                bool hasForeground=false;
                bool hasBackground=fillLowX!=x||fillHighX!=x+dimensions[0]-1
                    ||fillLowY!=y||fillHighY!=y+dimensions[1]-1
                    ||fillLowZ!=z||fillHighZ!=z+dimensions[2]-1;
                for(std::int64_t k=fillLowZ;k<=fillHighZ;++k)
                for(std::int64_t j=fillLowY;j<=fillHighY;++j) {
                    if(stopping.load())return false;
                    const auto first=std::max(x,std::int64_t(parent->bbox[0])),last=std::min(x+dimensions[0]-1,std::int64_t(parent->bbox[1]));
                    const auto* input=labelBase+((k-source[4])*dims[1]+(j-source[2]))*dims[0]+(first-source[0]);
                    auto* target=data+((k-z)*dimensions[1]+(j-y))*dimensions[0]+first-x;
                    for(auto i=first;i<=last;++i){const bool inside=*input++==region.id;*target++=static_cast<unsigned char>(inside);hasForeground|=inside;hasBackground|=!inside;}
                }
                // 全 0/全 1 块没有 0.5 等值穿越；跳过可省去整块 FlyingEdges 管线且输出逐位不变。
                if(!hasForeground||!hasBackground)continue;
                mask->Modified();filter->Update();if(stopping.load())return false;
                auto* poly=filter->GetOutput();auto* triangles=poly->GetPolys();triangles->InitTraversal();
                vtkIdType count=0;const vtkIdType* inputIds=nullptr;
                while(triangles->GetNextCell(count,inputIds)) {
                    if(stopping.load())return false;
                    if(count!=3)return false;
                    std::array<std::array<std::int64_t,3>,3> keys{};
                    RoiTriangle triangle{};
                    for(int corner=0;corner<3;++corner) {
                        double local[3],index[3];poly->GetPoint(inputIds[corner],local);
                        for(int axis=0;axis<3;++axis){keys[corner][axis]=2*start[axis]+std::llround(2*local[axis]);index[axis]=keys[corner][axis]*.5;}
                        pointAt({index[0],index[1],index[2]},origin,spacing,triangle[corner].data());
                    }
                    if(roi) {
                        const auto error=roi->GetTriangleChunks(triangle,64,[&](const auto& pieces) {
                            for(const auto& piece:pieces) {
                                vtkIdType ids[3];
                                for(int corner=0;corner<3;++corner) {
                                    const auto found=clippedPoints.Find(piece[corner]);
                                    ids[corner]=found?*found:clippedPoints.Insert(piece[corner],insertPoint(piece[corner]));
                                }
                                insertCell(ids);
                            }
                            return !stopping.load();
                        },0,[&]{return stopping.load();});
                        if(error.error!=RoiError::None)return false;
                    } else {
                        vtkIdType ids[3];
                        for(int corner=0;corner<3;++corner) {
                            const auto found=indexPoints.Find(keys[corner]);
                            ids[corner]=found?*found:indexPoints.Insert(keys[corner],insertPoint(triangle[corner]));
                        }
                        insertCell(ids);
                    }
                }
            }
            return true;
        };

        // 4. 单个体素：直接生成与 FlyingEdges 完全相同的八面体（6 点/8 面），
        // 避免 5.6 万次单块 vtkFlyingEdges3D 管线；图像边界上的单孔退回通用路径。
        const auto processSingleVoxel=[&](const VoidRegion& region,RegionOutput& output)->bool {
            const auto& box=region.bbox;
            if(box[0]!=box[1]||box[2]!=box[3]||box[4]!=box[5])return false;
            for(int axis=0;axis<3;++axis)
                if(box[axis*2]<=source[axis*2]||box[axis*2]>=source[axis*2+1])return false;
            const std::array<double,3> center{static_cast<double>(box[0]),static_cast<double>(box[2]),static_cast<double>(box[4])};
            std::array<vtkIdType,6> ids{};
            for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side) {
                auto index=center;index[axis]+=side?0.5:-0.5;
                double point[3];pointAt(index,origin,spacing,point);
                ids[axis*2+side]=static_cast<vtkIdType>(output.points.size()/3);
                appendPoint(output.points,point);
            }
            static constexpr int faces[8][3]={{0,2,4},{0,4,3},{0,3,5},{0,5,2},{1,4,2},{1,3,4},{1,5,3},{1,2,5}};
            for(const auto& face:faces) {
                appendTriangle(output,{ids[face[0]],ids[face[1]],ids[face[2]]});
                output.labels.data()[output.labels.size()-1]=region.id;
            }
            return true;
        };

        // 5. 巨型连通孔腔：按自适应步长（2..4）在粗栅格上重采样标签并提取展示壳。
        // 统计、目录、2D 标签均不经过这里；只有 3D 展示几何被降采样。
        const auto getCoarseStep=[](const VoidRegion& region)->int {
            constexpr double giantVoxels=1'000'000.0;
            if(static_cast<double>(region.voxelCount)<giantVoxels)return 1;
            constexpr double triangleBudget=1'000'000.0;
            // 二进制标签的经验面密度约 2.3 面/体素；按 D^2 缩放后压到单区域预算。
            const auto estimate=2.3*static_cast<double>(region.voxelCount);
            const auto step=static_cast<int>(std::ceil(std::sqrt(estimate/triangleBudget)));
            // 上限 4（0.8 mm）：兼顾 2D 轮廓平滑贴合与渲染预算；再粗会明显折线化。
            return std::clamp(step,2,4);
        };
        const auto processCoarse=[&](const VoidRegion& region,int step,RegionOutput& output)->bool {
            const auto& box=region.bbox;
            const std::int64_t size[3]={std::int64_t(box[1])-box[0]+1,std::int64_t(box[3])-box[2]+1,std::int64_t(box[5])-box[4]+1};
            std::int64_t count[3]{};
            for(int axis=0;axis<3;++axis)count[axis]=(size[axis]+step-1)/step;
            const std::int64_t dimsX=count[0]+2,dimsY=count[1]+2,dimsZ=count[2]+2;
            if(dimsX>INT_MAX||dimsY>INT_MAX||dimsZ>INT_MAX)return false;
            vtkNew<vtkImageData> mask;vtkNew<vtkFlyingEdges3D> filter;
            mask->SetDimensions(static_cast<int>(dimsX),static_cast<int>(dimsY),static_cast<int>(dimsZ));
            mask->AllocateScalars(VTK_UNSIGNED_CHAR,1);
            auto* data=static_cast<unsigned char*>(mask->GetScalarPointer());
            std::fill_n(data,std::size_t(dimsX)*dimsY*dimsZ,0);
            for(std::int64_t cz=0;cz<count[2];++cz)for(std::int64_t cy=0;cy<count[1];++cy)for(std::int64_t cx=0;cx<count[0];++cx) {
                if(stopping.load())return false;
                const auto x0=std::int64_t(box[0])+cx*step,x1=std::min(x0+step-1,std::int64_t(box[1]));
                const auto y0=std::int64_t(box[2])+cy*step,y1=std::min(y0+step-1,std::int64_t(box[3]));
                const auto z0=std::int64_t(box[4])+cz*step,z1=std::min(z0+step-1,std::int64_t(box[5]));
                std::int64_t inside=0,total=0;
                for(auto k=z0;k<=z1;++k)for(auto j=y0;j<=y1;++j) {
                    const auto* input=labelBase+((k-source[4])*dims[1]+(j-source[2]))*dims[0]+(x0-source[0]);
                    for(auto i=x0;i<=x1;++i){inside+=*input++==region.id;++total;}
                }
                // 边缘不足一个完整 step 块时按实际体素数过半，避免整块被误判为背景而收缩包络。
                data[((cz+1)*dimsY+(cy+1))*dimsX+(cx+1)]=static_cast<unsigned char>(inside>=total/2+1);
            }
            // 边界格：区域贴到图像边界时补 1，复现原网格在该侧没有表面的语义；否则补 0 封闭展示壳。
            for(std::int64_t cz=-1;cz<=count[2];++cz)for(std::int64_t cy=-1;cy<=count[1];++cy)for(std::int64_t cx=-1;cx<=count[0];++cx) {
                if(cx>=0&&cx<count[0]&&cy>=0&&cy<count[1]&&cz>=0&&cz<count[2])continue;
                bool boundary=false;
                if(cx<0)boundary|=box[0]<=source[0];else if(cx>=count[0])boundary|=box[1]>=source[1];
                if(cy<0)boundary|=box[2]<=source[2];else if(cy>=count[1])boundary|=box[3]>=source[3];
                if(cz<0)boundary|=box[4]<=source[4];else if(cz>=count[2])boundary|=box[5]>=source[5];
                data[((cz+1)*dimsY+(cy+1))*dimsX+(cx+1)]=static_cast<unsigned char>(boundary);
            }
            mask->Modified();filter->SetInputData(mask);filter->SetValue(0,.5);
            filter->ComputeNormalsOff();filter->ComputeScalarsOff();filter->Update();
            if(stopping.load())return false;
            auto* poly=filter->GetOutput();
            auto* polyPoints=poly->GetPoints();auto* polys=poly->GetPolys();
            if(!polyPoints||!polys)return true;
            // 粗格顶点先换算到全分辨率体素连续索引，并钳位到区域包围盒 ±0.5；
            // 尾块不足一个 step 时高侧不再外扩（最多 step-1 体素），再按图像 origin/spacing 计算物理坐标。
            const auto coarseFineIndex=[&](const double local,const int axis)->double {
                const double fine=static_cast<double>(box[axis*2])+(local-1.0)*step+(step-1)*0.5;
                return std::clamp(fine,static_cast<double>(box[axis*2])-0.5,
                    static_cast<double>(box[axis*2+1])+0.5);
            };
            const auto pointOffset=output.points.size()/3;
            const auto pointCount=static_cast<std::size_t>(polyPoints->GetNumberOfPoints());
            output.points.ResizeUninitialized(output.points.size()+pointCount*3);
            auto* target=output.points.data()+pointOffset*3;
            for(vtkIdType index=0;index<polyPoints->GetNumberOfPoints();++index) {
                double local[3];polyPoints->GetPoint(index,local);
                const std::array<double,3> fine{coarseFineIndex(local[0],0),coarseFineIndex(local[1],1),coarseFineIndex(local[2],2)};
                pointAt(fine,origin,spacing,target+index*3);
            }
            polys->InitTraversal();vtkIdType cellCount=0;const vtkIdType* cellIds=nullptr;
            while(polys->GetNextCell(cellCount,cellIds)) {
                if(stopping.load())return false;
                if(cellCount!=3)return false;
                appendTriangle(output,{static_cast<vtkIdType>(pointOffset+cellIds[0]),
                    static_cast<vtkIdType>(pointOffset+cellIds[1]),static_cast<vtkIdType>(pointOffset+cellIds[2])});
                output.labels.data()[output.labels.size()-1]=region.id;
            }
            return true;
        };

        // 6. 区域间无共享写入：巨型区域串行（粗壳），其余区域按区域并行；输出按目录顺序拼接。
        std::vector<std::unique_ptr<RegionOutput>> outputs(regions.size());
        std::atomic<bool> failed{false};
        const auto processOne=[&](std::size_t index,vtkImageData* mask,vtkFlyingEdges3D* filter)->bool {
            const auto& region=regions[index];
            auto output=std::make_unique<RegionOutput>();
            if(region.voxelCount==0){outputs[index]=std::move(output);return true;}
            // 父区域目录存在时，区域几何以父包围盒为准（评价 ROI 复用父标签），不能走快速路径。
            const auto coarseStep=(roi||parents)?1:getCoarseStep(region);
            bool ok=false;
            if(coarseStep>1)ok=processCoarse(region,coarseStep,*output);
            else if(!roi&&!parents&&region.voxelCount==1)ok=processSingleVoxel(region,*output);
            if(!ok)ok=processBlocks(region,*output,mask,filter);
            if(!ok)return false;
            outputs[index]=std::move(output);
            return true;
        };
        if(roi||regions.size()<64) {
            vtkNew<vtkImageData> mask;vtkNew<vtkFlyingEdges3D> filter;
            filter->SetInputData(mask);filter->SetValue(0,.5);filter->ComputeNormalsOff();filter->ComputeScalarsOff();
            for(std::size_t index=0;index<regions.size();++index) {
                if(stopping.load())return {};
                if(!processOne(index,mask,filter))return {};
            }
        } else {
            // 巨型区域先串行处理，避免与区域并行叠加线程；随后剩余区域并行。
            for(std::size_t index=0;index<regions.size();++index) {
                if(getCoarseStep(regions[index])<=1)continue;
                vtkNew<vtkImageData> mask;vtkNew<vtkFlyingEdges3D> filter;
                filter->SetInputData(mask);filter->SetValue(0,.5);filter->ComputeNormalsOff();filter->ComputeScalarsOff();
                if(!processOne(index,mask,filter))return {};
            }
            const auto hardware=std::max(1u,std::thread::hardware_concurrency());
            const auto workers=static_cast<unsigned>(std::min<std::size_t>({12,regions.size()/64+1,hardware}));
            std::atomic<std::size_t> next{0};
            const auto run=[&] {
                try {
                    vtkNew<vtkImageData> mask;vtkNew<vtkFlyingEdges3D> filter;
                    filter->SetInputData(mask);filter->SetValue(0,.5);filter->ComputeNormalsOff();filter->ComputeScalarsOff();
                    for(;;) {
                        const auto index=next.fetch_add(1,std::memory_order_relaxed);
                        if(index>=regions.size()||failed.load(std::memory_order_relaxed)||stopping.load())break;
                        if(getCoarseStep(regions[index])>1)continue;
                        if(!processOne(index,mask,filter)){failed.store(true);break;}
                    }
                } catch(...) { failed.store(true); }
            };
            std::vector<std::thread> threads;threads.reserve(workers-1);
            for(unsigned worker=1;worker<workers;++worker)threads.emplace_back(run);
            run();
            for(auto& thread:threads)thread.join();
            if(failed.load()||stopping.load())return {};
        }

        // 7. 按目录顺序紧凑拼接；一次预留 + memcpy，避免逐元素 push_back 与映射文件扩容。
        std::size_t totalPoints=0,totalCells=0,totalLabels=0;
        for(const auto& output:outputs) {
            if(!output)return {};
            totalPoints+=output->points.size();totalCells+=output->cells.size();totalLabels+=output->labels.size();
        }
        try {
            points.reserve(totalPoints);cells.reserve(totalCells);labels.reserve(totalLabels);
        } catch(...) { return {}; }
        std::uint64_t perfBlocks=0;
        for(std::size_t index=0;index<regions.size();++index) {
            if(stopping.load())return {};
            const auto& region=regions[index];
            const auto& output=*outputs[index];
            const auto firstPoint=points.size()/3,firstTriangle=cells.size()/3;
            const auto append=[&](auto& target,const auto& source) {
                if(!source.size())return;
                const auto old=target.size();
                target.ResizeUninitialized(old+source.size());
                std::memcpy(target.data()+old,source.data(),source.size()*sizeof(typename std::remove_reference_t<decltype(target)>::value_type));
            };
            // 区域输出使用区域局部顶点号；拼接时必须叠加全局 firstPoint，否则除首区域外全部错指。
            const auto appendCells=[&](const PagedArray<std::uint64_t>& source,const std::uint64_t pointOffset) {
                if(!source.size())return;
                const auto old=cells.size();
                cells.ResizeUninitialized(old+source.size());
                auto* destination=cells.data()+old;
                const auto* input=source.data();
                if(!pointOffset){std::memcpy(destination,input,source.size()*sizeof(std::uint64_t));return;}
                for(std::size_t index=0;index<source.size();++index)destination[index]=input[index]+pointOffset;
            };
            append(points,output.points);
            appendCells(output.cells,static_cast<std::uint64_t>(firstPoint));
            append(labels,output.labels);
            perfBlocks+=output.blocks;
            if(ranges)ranges->push_back({region.id,firstPoint,points.size()/3-firstPoint,
                firstTriangle,cells.size()/3-firstTriangle});
        }
        GapPerf::Log("surface.extract",perfStage.ResetMs());
        GapPerf::LogCount("surface.regions",regions.size());
        GapPerf::LogCount("surface.blocks",perfBlocks);
        GapPerf::LogCount("surface.points",points.size()/3);
        GapPerf::LogCount("surface.triangles",cells.size()/3);
        GapPerf::Log("surface.build",perfTotal.GetMs());
        return stopping.load()?nullptr:MeshPayloadBuilder::Build(points.Finish(),cells.Finish(),{},frame,{{"gap.region.id",1,labels.Finish(),0}},[&]{return stopping.load();});
    }
    static vtkSmartPointer<vtkPolyData> Build(vtkImageData* image,const DataArray<VoidRegion>& regions,
        const std::atomic<bool>& stopping,const RoiReadSnapshot& roi={},const DataArray<VoidRegion>* parents=nullptr,
        DataArray<GapSurfaceRange>* ranges=nullptr,bool useOccupancyIndex=true,
        const std::shared_ptr<DataArrayStorage>& storage={}){
        GapPerf::Timer perfVtk;
        const auto payload=BuildPayload(image,regions,stopping,roi,parents,"RAS",ranges,useOccupancyIndex,storage);
        const auto mesh=payload?MeshVtkStorage::Build(*payload,[&]{return stopping.load();}):nullptr;
        GapPerf::Log("surface.vtk",perfVtk.GetMs());
        return mesh;
    }
};
