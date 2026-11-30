// 回归：完整保留大量独立孔隙的编号、几何和颜色；内存只记录实测，不设数据规模预算。
#include "Render/GapDisplayData.h"
#include "Data/DataGraphStore.h"
#include "Geometry/RoiEvaluator.h"
#include <vtkIdList.h>
#include <vtkUnsignedCharArray.h>
#include <vtkTriangleFilter.h>
#include <iostream>
#include <Psapi.h>
#include <chrono>
#include <cstring>
#include <string_view>

namespace {
bool Geometry() {
    const auto fail=[&](const char* what){std::cerr<<"Geometry fail: "<<what<<'\n';return false;};
    std::atomic<bool> stopping{false};vtkNew<vtkImageData> image;
    image->SetExtent(-64,67,-1,4,10,15);image->SetSpacing(.7,1.2,2.3);image->SetOrigin(1e8,-3,9);
    const double direction[]{0,-1,0,1,0,0,0,0,1};image->SetDirectionMatrix(direction);
    image->AllocateScalars(VTK_INT,1);std::fill_n(static_cast<int*>(image->GetScalarPointer()),image->GetNumberOfPoints(),0);
    VoidRegion region;region.id=2;region.voxelCount=130;region.volumeMM3=130;region.bbox={-63,66,1,1,12,12};
    for(int x=-63;x<=66;++x)*static_cast<int*>(image->GetScalarPointer(x,1,12))=region.id;
    const auto mesh=GapSurfaceBuilder::Build(image,{region},stopping);
    if(!mesh||mesh->GetNumberOfPoints()!=4*region.voxelCount+2||mesh->GetNumberOfCells()!=8*region.voxelCount) {
        std::cerr<<"rod counts points="<<(mesh?mesh->GetNumberOfPoints():-1)<<" cells="<<(mesh?mesh->GetNumberOfCells():-1)
                 <<" expectedPoints="<<4*region.voxelCount+2<<" expectedCells="<<8*region.voxelCount<<'\n';
        return fail("rod counts");
    }
    const auto empty=GapSurfaceBuilder::Build(image,{},stopping);
    vtkNew<vtkTriangleFilter> triangulated;triangulated->SetInputData(empty);triangulated->Update();
    auto* emptyIds=triangulated->GetOutput()->GetCellData()->GetArray("gap.region.id");
    if(!emptyIds||emptyIds->GetNumberOfTuples()!=0||empty->GetCellData()->GetScalars()!=nullptr)return false;
    const auto* bounds=mesh->GetBounds();
    const double roundoff=8*std::numeric_limits<double>::epsilon()*1e8;
    if(std::abs(bounds[0]-(1e8-1.2*1.5))>roundoff||std::abs(bounds[1]-(1e8-1.2*.5))>roundoff
        ||std::abs(bounds[2]-(-3+.7*-63.5))>roundoff||std::abs(bounds[3]-(-3+.7*66.5))>roundoff
        ||std::abs(bounds[4]-(9+2.3*11.5))>roundoff||std::abs(bounds[5]-(9+2.3*12.5))>roundoff)return false;
    std::map<std::pair<vtkIdType,vtkIdType>,int> edges;vtkIdType size=0;const vtkIdType* corners=nullptr;mesh->GetPolys()->InitTraversal();
    while(mesh->GetPolys()->GetNextCell(size,corners))for(int j=0;j<3;++j)++edges[std::minmax(corners[j],corners[(j+1)%3])];
    if(!std::all_of(edges.begin(),edges.end(),[](const auto& edge){return edge.second==2;}))return false;
    // 仅重编号，跨块几何必须逐点不变；大物理原点和旋转方向不参与顶点焊接键。
    region.id=33554433;for(int x=-63;x<=66;++x)*static_cast<int*>(image->GetScalarPointer(x,1,12))=region.id;image->Modified();
    const auto renumbered=GapSurfaceBuilder::Build(image,{region},stopping);
    if(!renumbered||renumbered->GetNumberOfPoints()!=mesh->GetNumberOfPoints())return false;
    for(vtkIdType i=0;i<mesh->GetNumberOfPoints();++i){double p[3],q[3];mesh->GetPoint(i,p);renumbered->GetPoint(i,q);if(!std::equal(p,p+3,q))return false;}
    DataGraphStore store;GridGeometry3D grid;grid.extent={-64,67,-1,4,10,15};grid.dimensions={132,6,6};grid.spacing={.7,1.2,2.3};grid.origin={1e8,-3,9};std::copy(direction,direction+9,grid.direction.begin());
    const DataRevisionRef source{store.CreateDataEntityId(),1};DataTransaction tx;
    tx.outputs={{source.entityId,0,DataTypes::imageGrid3D,{},std::make_shared<const ImageGrid3DPayload>(grid,ImageValueType::UInt8,1,std::make_shared<const std::vector<std::uint8_t>>(132*6*6,0))}};
    if(store.SetDataCommit(tx).status!=DataCommitStatus::Succeeded)return false;
    RoiPrimitive box;box.localToSource={1e9,0,0,0,0,1e9,0,0,0,0,1e9,0,0,0,0,1};
    const auto roi=RoiEvaluator::GetPreview(store.GetDataGraph(),{source,{{RoiNodeKind::Primitive,box}}});
    if(roi.error!=RoiError::None||!roi.roi)return false;
    const auto clipped=GapSurfaceBuilder::Build(image,{region},stopping,roi.roi);
    if(!clipped||clipped->GetNumberOfCells()!=mesh->GetNumberOfCells()||clipped->GetNumberOfPoints()!=mesh->GetNumberOfPoints())return false;
    RoiPrimitive half;half.shape=RoiShape::HalfSpace;half.origin={0,-2.741,0};half.normal={0,1,0};
    const auto selection=RoiEvaluator::GetPreview(store.GetDataGraph(),{source,{{RoiNodeKind::Primitive,half}}});
    if(!selection.roi)return false;
    const auto cut=GapSurfaceBuilder::Build(image,{region},stopping,selection.roi);
    if(!cut||!cut->GetNumberOfCells()||cut->GetNumberOfCells()>=mesh->GetNumberOfCells())return false;
    edges.clear();cut->GetPolys()->InitTraversal();
    while(cut->GetPolys()->GetNextCell(size,corners))for(int j=0;j<3;++j)++edges[std::minmax(corners[j],corners[(j+1)%3])];
    for(const auto& edge:edges) {
        if(edge.second==2)continue;if(edge.second!=1)return false;
        double a[3],b[3];cut->GetPoint(edge.first.first,a);cut->GetPoint(edge.first.second,b);
        if(std::abs(a[1]-half.origin[1])>1e-11||std::abs(b[1]-half.origin[1])>1e-11)return false;
    }
    const auto display=GapDisplayData::Build(image,{region},stopping,{},nullptr,nullptr,renumbered);
    if(!display||display->mesh->GetPoints()!=renumbered->GetPoints()||!renumbered->GetCellData()->GetArray("gap.region.id")
        ||!display->mesh->GetCellData()->GetArray("gap.display.id"))return false;
    // 2D 切片必须拿到可按标准表映射的 LUT：索引 0 为背景透明，索引 1 对应正式编号，
    // 颜色逐项等于稀疏标签 LUT 的精确映射（3D/2D/图例同源）。
    if(!display->sliceLabels||display->sliceLabels->GetNumberOfTableValues()!=2
        ||display->sliceLabels->GetTableRange()[0]!=static_cast<double>(region.id)-1.5
        ||display->sliceLabels->GetTableRange()[1]!=static_cast<double>(region.id)+0.5)return false;
    {
        // 逐通道等价必须用同一 0..255 映射接口（GetTableValue 返回的是 0..1 double）。
        const auto* exact=display->labels->MapValue(region.id);
        const auto* tableColor=display->sliceLabels->MapValue(region.id);
        if(!std::equal(exact,exact+4,tableColor)||display->sliceLabels->GetTableValue(0)[3]!=0.0)return false;
    }
    // 编号跨度超过表上限时保留原稀疏 MapValue 路径（不生成不可控大小的纹理表）。
    {
        vtkNew<vtkImageData> wide;wide->SetDimensions(4,2,2);wide->AllocateScalars(VTK_INT,1);
        auto* wideValues=static_cast<int*>(wide->GetScalarPointer());
        std::fill_n(wideValues,16,0);wideValues[0]=2;*static_cast<int*>(wide->GetScalarPointer(3,1,1))=INT32_MAX-1;
        VoidRegion low;low.id=2;low.voxelCount=1;low.volumeMM3=1.0f;low.bbox={0,0,0,0,0,0};
        VoidRegion high;high.id=INT32_MAX-1;high.voxelCount=1;high.volumeMM3=2.0f;high.bbox={3,3,1,1,1,1};
        const auto wideDisplay=GapDisplayData::Build(wide,{low,high},stopping);
        if(!wideDisplay||wideDisplay->sliceLabels)return false;
    }
    // 三条相连细线的 bbox 临时字节数超过旧 64 MiB 限制；结果仍只含这些细线。
    vtkNew<vtkImageData> large;large->SetDimensions(408,408,408);large->AllocateScalars(VTK_INT,1);
    std::fill_n(static_cast<int*>(large->GetScalarPointer()),large->GetNumberOfPoints(),0);
    VoidRegion sparse;sparse.id=17;sparse.voxelCount=3*406-2;sparse.volumeMM3=static_cast<float>(sparse.voxelCount);sparse.bbox={1,406,1,406,1,406};
    for(int i=1;i<=406;++i){*static_cast<int*>(large->GetScalarPointer(i,1,1))=17;*static_cast<int*>(large->GetScalarPointer(406,i,1))=17;*static_cast<int*>(large->GetScalarPointer(406,406,i))=17;}
    const auto surface=GapSurfaceBuilder::Build(large,{sparse},stopping);
    if(!surface||!surface->GetNumberOfCells())return false;
    vtkNew<vtkImageData> binary;binary->SetDimensions(408,408,408);binary->AllocateScalars(VTK_UNSIGNED_CHAR,1);
    std::fill_n(static_cast<unsigned char*>(binary->GetScalarPointer()),binary->GetNumberOfPoints(),0);
    for(int i=1;i<=406;++i){*static_cast<unsigned char*>(binary->GetScalarPointer(i,1,1))=1;*static_cast<unsigned char*>(binary->GetScalarPointer(406,i,1))=1;*static_cast<unsigned char*>(binary->GetScalarPointer(406,406,i))=1;}
    vtkNew<vtkFlyingEdges3D> reference;reference->SetInputData(binary);reference->SetValue(0,.5);reference->Update();
    if(surface->GetNumberOfCells()!=reference->GetOutput()->GetNumberOfCells()||surface->GetNumberOfPoints()!=reference->GetOutput()->GetNumberOfPoints())return false;
    {
        // 两个空间分离区域：编号必须落在各自范围，三角形顶点必须落在各自 bbox ±0.5。
        vtkNew<vtkImageData> two;two->SetDimensions(40,40,40);two->AllocateScalars(VTK_INT,1);
        auto* twoValues=static_cast<int*>(two->GetScalarPointer());std::fill_n(twoValues,40*40*40,0);
        *static_cast<int*>(two->GetScalarPointer(5,5,5))=10;
        *static_cast<int*>(two->GetScalarPointer(30,30,30))=20;
        *static_cast<int*>(two->GetScalarPointer(30,30,31))=20;
        VoidRegion twoLow;twoLow.id=10;twoLow.voxelCount=1;twoLow.bbox={5,5,5,5,5,5};
        VoidRegion twoHigh;twoHigh.id=20;twoHigh.voxelCount=2;twoHigh.bbox={30,30,30,30,30,31};
        DataArray<GapSurfaceRange> twoRanges;
        const auto twoMesh=GapSurfaceBuilder::Build(two,{twoLow,twoHigh},stopping,{},nullptr,&twoRanges);
        if(!twoMesh||twoRanges.size()!=2)return fail("two-region mesh");
        const std::map<std::int32_t,std::array<int,6>> twoBoxes{{10,twoLow.bbox},{20,twoHigh.bbox}};
        for(const auto& range:twoRanges) {
            const auto& box=twoBoxes.at(range.id);
            for(std::uint64_t triangle=range.firstTriangle;triangle<range.firstTriangle+range.triangleCount;++triangle) {
                vtkNew<vtkIdList> cell;twoMesh->GetPolys()->GetCellAtId(static_cast<vtkIdType>(triangle),cell.GetPointer());
                for(vtkIdType corner=0;corner<cell->GetNumberOfIds();++corner) {
                    const auto id=static_cast<std::uint64_t>(cell->GetId(corner));
                    if(id<range.firstPoint||id>=range.firstPoint+range.pointCount)return fail("two-region index range");
                    double point[3];twoMesh->GetPoint(static_cast<vtkIdType>(id),point);
                    for(int axis=0;axis<3;++axis)
                        if(point[axis]<box[axis*2]-0.5-1e-9||point[axis]>box[axis*2+1]+0.5+1e-9)
                            return fail("two-region vertex outside bbox");
                }
            }
        }
    }
    {
        // 巨型区域展示壳：>1M 体素按粗栅格提取，确定、非空且显著小于原始面数。
        vtkNew<vtkImageData> giant;giant->SetDimensions(120,120,120);giant->AllocateScalars(VTK_INT,1);
        auto* giantValues=static_cast<int*>(giant->GetScalarPointer());
        std::fill_n(giantValues,120*120*120,0);
        for(int z=5;z<110;++z)for(int y=5;y<110;++y)for(int x=5;x<110;++x)
            *static_cast<int*>(giant->GetScalarPointer(x,y,z))=7;
        VoidRegion big;big.id=7;big.voxelCount=105LL*105*105;big.volumeMM3=1.0f;big.bbox={5,109,5,109,5,109};
        const auto shell=GapSurfaceBuilder::Build(giant,{big},stopping);
        if(!shell||shell->GetNumberOfCells()==0)return fail("coarse shell empty");
        if(shell->GetNumberOfCells()>60000)return fail("coarse shell not reduced");
        // 粗壳包围盒中心应与 [5,109]^3 真实中心 57 一致；容差小于一个粗格（step*spacing=2），
        // 确保能捕获整格 +1 偏移。
        const auto* shellBounds=shell->GetBounds();
        for(int axis=0;axis<3;++axis) {
            const auto center=0.5*(shellBounds[axis*2]+shellBounds[axis*2+1]);
            if(std::abs(center-57.0)>1.5)return fail("coarse shell center offset");
        }
        // 粗壳顶点必须钳位在区域包围盒 ±0.5 内，尾块高侧不得外扩。
        for(vtkIdType point=0;point<shell->GetNumberOfPoints();++point) {
            double position[3];shell->GetPoint(point,position);
            for(int axis=0;axis<3;++axis)
                if(position[axis]<4.5-1e-9||position[axis]>109.5+1e-9)return fail("coarse shell vertex outside bbox");
        }
        const auto again=GapSurfaceBuilder::Build(giant,{big},stopping);
        if(!again||again->GetNumberOfPoints()!=shell->GetNumberOfPoints()
            ||again->GetNumberOfCells()!=shell->GetNumberOfCells())return fail("coarse shell nondeterministic");
        std::cout<<"Gap coarse shell: triangles="<<shell->GetNumberOfCells()<<'\n';
    }
    std::cout<<"Gap geometry: rodPoints="<<mesh->GetNumberOfPoints()<<" sparseBBoxBytes="<<408ULL*408*408<<" sparseTriangles="<<surface->GetNumberOfCells()<<'\n';
    return true;
}
}
bool OccupiedBlocksMatch()
{
    vtkNew<vtkImageData> image;image->SetExtent(-65,64,-65,64,-65,64);image->AllocateScalars(VTK_INT,1);
    image->SetSpacing(.7,1.2,2.3);image->SetOrigin(1e8,-3,9);
    std::fill_n(static_cast<int*>(image->GetScalarPointer()),image->GetNumberOfPoints(),0);
    DataArray<VoidRegion> regions(3);
    for(std::size_t n=0;n<regions.size();++n){regions[n].id=static_cast<int>(33554433+2*n);regions[n].voxelCount=128;regions[n].bbox={-64,63,-64,63,-64,63};}
    for(int i=-64;i<=63;++i) {
        *static_cast<int*>(image->GetScalarPointer(i,i,i))=regions[0].id;
        *static_cast<int*>(image->GetScalarPointer(i,i,-1-i))=regions[1].id;
        *static_cast<int*>(image->GetScalarPointer(i,-1-i,i))=regions[2].id;
    }
    std::atomic<bool> stopping{false};GapRegionIndex parents;
    const auto directory=GetGapOccupiedBlocks(image,regions,parents,false,stopping);
    if(!directory||!directory->isIndexed||directory->blocks.size()>=3*27)return false;
    DataArray<GapSurfaceRange> indexedRanges,directRanges;
    const auto indexed=GapSurfaceBuilder::Build(image,regions,stopping,{},nullptr,&indexedRanges);
    const auto direct=GapSurfaceBuilder::Build(image,regions,stopping,{},nullptr,&directRanges,false);
    if(!indexed||!direct||indexed->GetNumberOfPoints()!=direct->GetNumberOfPoints()
        ||indexed->GetNumberOfCells()!=direct->GetNumberOfCells()||indexedRanges.size()!=directRanges.size())return false;
    for(vtkIdType i=0;i<indexed->GetNumberOfPoints();++i){double a[3],b[3];indexed->GetPoint(i,a);direct->GetPoint(i,b);if(!std::equal(a,a+3,b))return false;}
    auto* a=indexed->GetPolys()->GetConnectivityArray();auto* b=direct->GetPolys()->GetConnectivityArray();
    for(vtkIdType i=0;i<a->GetNumberOfValues();++i)if(a->GetComponent(i,0)!=b->GetComponent(i,0))return false;
    for(std::size_t i=0;i<indexedRanges.size();++i){const auto& x=indexedRanges[i];const auto& y=directRanges[i];if(x.id!=y.id||x.firstPoint!=y.firstPoint||x.pointCount!=y.pointCount||x.firstTriangle!=y.firstTriangle||x.triangleCount!=y.triangleCount)return false;}
    auto children=regions;for(auto& child:children){child.voxelCount=1;child.bbox={0,0,0,0,0,0};}
    const auto parentIndexed=GapSurfaceBuilder::Build(image,children,stopping,{},&regions);
    if(!parentIndexed||parentIndexed->GetNumberOfPoints()!=direct->GetNumberOfPoints()
        ||parentIndexed->GetNumberOfCells()!=direct->GetNumberOfCells())return false;
    for(vtkIdType i=0;i<direct->GetNumberOfPoints();++i){double p[3],q[3];parentIndexed->GetPoint(i,p);direct->GetPoint(i,q);if(!std::equal(p,p+3,q))return false;}
    std::cout<<"Gap occupied blocks="<<directory->blocks.size()<<" bboxBlocks="<<3*27<<'\n';return true;
}
int main(int argc,char** argv)
{
    int count=70000;bool stressOnly=false;
    for(int index=1;index<argc;++index){
        const std::string_view argument(argv[index]);
        if(argument=="--stress-only")stressOnly=true;
        else if(argument=="--regions" && ++index<argc){
            try {std::size_t consumed=0;const auto value=std::stoll(argv[index],&consumed);
                if(consumed!=std::strlen(argv[index]) || value<=0 || value>(INT_MAX-33554433LL)/2)return 2;count=static_cast<int>(value);
            }catch(...){return 2;}
        }else return 2;
    }
    if(!stressOnly && !Geometry()){std::cerr<<"Gap binary geometry, block seam or ROI point reuse regression (Geometry).\n";return 1;}
    if(!stressOnly && !OccupiedBlocksMatch()){std::cerr<<"Gap binary geometry, block seam or ROI point reuse regression (OccupiedBlocksMatch).\n";return 1;}
    vtkNew<GapLabelLookupTable> fast;
    const auto directory=std::make_shared<const GapRegionVolumes>(GapRegionVolumes{{60001,1},{33554433,2}});
    AnalysisColorStyle::RampParams ramp;ramp.blend=AnalysisColorStyle::BlendMode::Inclined;
    fast->SetRegions(directory,{1,2},ramp);
    vtkNew<vtkLookupTable> reference;
    reference->SetNumberOfTableValues(3);reference->IndexedLookupOn();
    reference->SetTableValue(0,0,0,0,0);reference->SetNanColor(.5,.5,.5,1);
    for(int i=0;i<2;++i){const auto color=AnalysisColorStyle::GetMappedColor({1,2},ramp,1+i);reference->SetTableValue(i+1,color.data());}
    vtkNew<vtkIntArray> smallIds; vtkNew<vtkStringArray> names;
    for (const int id : {0, 60001, 33554433}) {
        smallIds->InsertNextValue(id); names->InsertNextValue(std::to_string(id));
    }
    reference->SetAnnotations(smallIds,names);reference->Build();
    if(fast->GetNumberOfAnnotatedValues()!=0||fast->GetNumberOfTableValues()!=1)return 1;
    double samples[]{0, 60001, 33554433, -1, 1.5,
        std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()};
    for (const double alpha : {0.0, .35, 1.0}) {
        fast->SetAlpha(alpha); reference->SetAlpha(alpha);
        for (const int format : {VTK_LUMINANCE, VTK_LUMINANCE_ALPHA, VTK_RGB, VTK_RGBA}) {
            unsigned char actual[28]{}, expected[28]{};
            fast->MapScalarsThroughTable2(samples, actual, VTK_DOUBLE, 7, 1, format);
            reference->MapScalarsThroughTable2(samples, expected, VTK_DOUBLE, 7, 1, format);
            if (!std::equal(actual, actual + 7 * format, expected)) {
                std::cerr << "Fast label colors differ from VTK categorical colors.\n"; return 1;
            }
        }
    }
    vtkNew<GapLabelLookupTable> copy; copy->DeepCopy(fast);
    if (!std::equal(copy->MapValue(33554433), copy->MapValue(33554433) + 4, reference->MapValue(33554433)))
        return 1;
    vtkNew<GapLabelLookupTable> isolated;isolated->DeepCopy(fast);isolated->SetOnlyRegion(33554433);
    std::array<unsigned char,4> selectedColor;std::copy_n(fast->MapValue(33554433),4,selectedColor.begin());
    if(isolated->GetOpacity(60001)!=0||isolated->GetOpacity(0)!=0||fast->GetOpacity(60001)==0
        ||!std::equal(selectedColor.begin(),selectedColor.end(),isolated->MapValue(33554433)))return 1;

    const auto started=std::chrono::steady_clock::now();
    vtkNew<vtkImageData> image;
    image->SetDimensions(2 * count + 1, 3, 3);
    image->AllocateScalars(VTK_INT, 1);
    auto* values = static_cast<int*>(image->GetScalarPointer());
    std::fill_n(values, image->GetNumberOfPoints(), 0);
    std::vector<VoidRegion> regions;
    regions.reserve(count);
    for (int index = 0; index < count; ++index) {
        VoidRegion region;
        region.id = 33554433 + 2 * index;
        region.voxelCount = 1;
        region.volumeMM3 = static_cast<float>(1 + index % 3);
        const int x = 2 * index + 1;
        region.bbox = {x, x, 1, 1, 1, 1};
        *static_cast<int*>(image->GetScalarPointer(x, 1, 1)) = region.id;
        regions.push_back(region);
    }
    std::atomic<bool> stopping{false};
    std::string reason;
    const auto display = GapDisplayData::Build(image, regions, stopping, {}, nullptr, &reason);
    if (!display || !display->mesh || !display->labels) {
        std::cerr << "Many-region display failed: " << reason << '\n';
        return 1;
    }
    auto* mesh = display->mesh.GetPointer();
    auto* ids = vtkDataArray::SafeDownCast(mesh->GetCellData()->GetScalars());
    // 独立单体素等值面为八面体：6 个顶点、8 个三角形。
    bool valid = mesh->GetNumberOfPoints() == 6LL * count
        && mesh->GetNumberOfCells() == 8LL * count
        && display->labels->GetNumberOfTableValues() == 1
        && display->labels->GetNumberOfAnnotatedValues() == 0
        && ids && ids->GetNumberOfTuples() == 8LL * count;
    for (int index = 0; valid && index < count; ++index) {
        for (int cell = 0; cell < 8; ++cell)
            valid &= ids->GetComponent(8LL * index + cell,0) == regions[index].id;
        valid &= *static_cast<int*>(image->GetScalarPointer(2 * index + 1, 1, 1)) == regions[index].id;
    }
    const auto recolored=GapDisplayData::CreateColors(*display,GapDisplayParams{});
    valid &= recolored&&recolored->regionVolumes==display->regionVolumes;
    vtkSmartPointer<vtkUnsignedCharArray> colors;
    colors.TakeReference(display->labels->MapScalars(ids, VTK_COLOR_MODE_MAP_SCALARS, 0));
    valid &= colors && colors->GetNumberOfComponents() == 4
        && colors->GetNumberOfTuples() == mesh->GetNumberOfCells();
    for (int index = 0; valid && index < count; ++index) {
        const auto* expected = display->volumes->MapValue(regions[index].volumeMM3);
        const auto* sliceColor = display->sliceLabels
            ? display->sliceLabels->MapValue(regions[index].id) : nullptr;
        for (int cell = 0; cell < 8; ++cell) {
            unsigned char actual[4]; colors->GetTypedTuple(8LL * index + cell, actual);
            valid &= std::equal(actual, actual + 4, expected);
            valid &= sliceColor && std::equal(actual, actual + 4, sliceColor);
        }
    }
    // 多区域顶点编号必须落在各自 [firstPoint, firstPoint+pointCount) 内。
    if (valid) {
        DataArray<GapSurfaceRange> ranges;
        const auto ranged = GapSurfaceBuilder::Build(image, regions, stopping, {}, nullptr, &ranges);
        valid &= ranged && ranges.size() == regions.size();
        if (valid) {
            std::map<std::int32_t, const GapSurfaceRange*> byId;
            for (const auto& range : ranges) byId[range.id] = &range;
            for (const auto& region : regions) {
                const auto found = byId.find(region.id);
                if (found == byId.end()) { valid = false; break; }
                const auto* range = found->second;
                for (std::uint64_t triangle = range->firstTriangle;
                    valid && triangle < range->firstTriangle + range->triangleCount; ++triangle) {
                    vtkNew<vtkIdList> cell;
                    ranged->GetPolys()->GetCellAtId(static_cast<vtkIdType>(triangle), cell.GetPointer());
                    for (vtkIdType corner = 0; corner < cell->GetNumberOfIds(); ++corner) {
                        const auto id = static_cast<std::uint64_t>(cell->GetId(corner));
                        if (id < range->firstPoint || id >= range->firstPoint + range->pointCount) {
                            valid = false; break;
                        }
                    }
                }
                if (!valid) break;
            }
        }
    }
    // 并行区域构建确定性：同一输入二次构建的点/面/标签逐位一致。
    if (valid) {
        const auto repeated = GapDisplayData::Build(image, regions, stopping, {}, nullptr, &reason);
        valid &= repeated && repeated->mesh
            && repeated->mesh->GetNumberOfPoints() == mesh->GetNumberOfPoints()
            && repeated->mesh->GetNumberOfCells() == mesh->GetNumberOfCells();
        if (valid) {
            auto* firstPoints = mesh->GetPoints()->GetData();
            auto* secondPoints = repeated->mesh->GetPoints()->GetData();
            auto* firstCells = mesh->GetPolys()->GetConnectivityArray();
            auto* secondCells = repeated->mesh->GetPolys()->GetConnectivityArray();
            auto* firstIds = mesh->GetCellData()->GetArray("gap.display.id");
            auto* secondIds = repeated->mesh->GetCellData()->GetArray("gap.display.id");
            valid &= firstCells->GetNumberOfValues() == secondCells->GetNumberOfValues()
                && firstIds && secondIds && firstIds->GetNumberOfTuples() == secondIds->GetNumberOfTuples()
                && std::memcmp(firstPoints->GetVoidPointer(0), secondPoints->GetVoidPointer(0),
                    static_cast<std::size_t>(firstPoints->GetNumberOfTuples()) * 3 * sizeof(double)) == 0
                && std::memcmp(firstCells->GetVoidPointer(0), secondCells->GetVoidPointer(0),
                    static_cast<std::size_t>(firstCells->GetNumberOfValues()) * sizeof(vtkTypeInt64)) == 0
                && std::memcmp(firstIds->GetVoidPointer(0), secondIds->GetVoidPointer(0),
                    static_cast<std::size_t>(firstIds->GetNumberOfTuples()) * sizeof(int)) == 0;
        }
    }
    std::cout << "regions=" << count << " points=" << mesh->GetNumberOfPoints()
        << " triangles=" << mesh->GetNumberOfCells()
        << " logicalVtkKiB=" << mesh->GetActualMemorySize()
        << " elapsedMs=" << std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
    PROCESS_MEMORY_COUNTERS_EX memory{};memory.cb=sizeof(memory);
    if(K32GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),sizeof(memory)))
        std::cout<<" workingSetBytes="<<memory.WorkingSetSize<<" privateBytes="<<memory.PrivateUsage<<" processPeakWorkingBytes="<<memory.PeakWorkingSetSize<<" processPeakCommitBytes="<<memory.PeakPagefileUsage;
    std::cout<<'\n';
    stopping = true;
    valid &= !GapDisplayData::Build(image, regions, stopping);
    return valid ? 0 : 1;
}
