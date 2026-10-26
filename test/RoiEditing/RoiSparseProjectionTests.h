#pragma once
#include "../../MVVCVTK/features/RoiEditing/src/RoiSparseMaskStroke.h"
#include "../../MVVCVTK/features/RoiEditing/src/RoiSparseProjectionGeometry.h"
#include "../../MVVCVTK/features/RoiEditing/src/RoiSparseProjectionView.h"
#include <vtkPolyData.h>
#include <vtkPoints.h>
#include <vtkCellArray.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkCamera.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkTexturedActor2D.h>
#include <vtkTexture.h>
#include <vtkImageData.h>
#include <vtkFieldData.h>
#include <vtkDataArray.h>
#include <vtkCallbackCommand.h>
#include <chrono>
#include <cstring>
#include <thread>
#include <iostream>
#include <stdexcept>
#include <cfenv>
#include "RoiStoredMembershipReference.h"

inline void TestStoredVoxelMembershipRegression(){
    using namespace RoiSparseProjection;const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    const auto prepare=[](GridGeometry3D grid,const std::array<int,3>& selected){GeometryBuilder builder({},{},{},{});builder.BeginVoxelSolid(grid,grid.extent);builder.AddSelectedVoxel(selected);for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){std::array<RoiSparse::Point,4> quad;for(int k=0;k<4;++k){RoiSparse::Point index{double(selected[0]),double(selected[1]),double(selected[2])};index[axis]+=side?.5:-.5;index[(axis+1)%3]+=(k==1 || k==2)?.5:-.5;index[(axis+2)%3]+=k>=2?.5:-.5;for(int a=0;a<3;++a)index[a]=std::clamp(index[a],double(grid.extent[a*2]),double(grid.extent[a*2+1]));quad[k]=GetStoredVoxelPoint(grid,index);}builder.AddQuad(quad);}return builder.Finish(false);};
    GridGeometry3D grid;grid.extent={0,2,0,2,0,2};grid.dimensions={3,3,3};grid.spacing={1,1,1};grid.origin={1e12,0,0};grid.direction={1,0,0,0,1,0,0,0,1};auto geometry=prepare(grid,{0,1,1});double bounds[6];geometry->surface->GetBounds(bounds);const double edge=bounds[1];require(edge==1e12+.5 && geometry->surface->GetPoints()->GetDataType()==VTK_DOUBLE,"regression did not use the real stored display-shell boundary");
    require(!geometry->voxelSolid->GetContains({1e12+.51,1,1}),"stored x=.510009765625 outside cell was inflated into membership");require(geometry->voxelSolid->GetContains({edge,1,1}) && geometry->voxelSolid->GetContains({std::nextafter(edge,-INFINITY),1,1}) && !geometry->voxelSolid->GetContains({std::nextafter(edge,INFINITY),1,1}),"actual stored face or its nextafter sides were misclassified");
    grid.origin={0,0,0};geometry=prepare(grid,{0,1,1});require(geometry->voxelSolid->GetContains({0,1,1}) && !geometry->voxelSolid->GetContains({std::nextafter(0.,-INFINITY),1,1}) && geometry->voxelSolid->GetContains({std::nextafter(0.,INFINITY),1,1}),"zero boundary nextafter signs were flushed into false membership");
    {struct Restore{int mode;~Restore(){std::fesetround(mode);}} restore{std::fegetround()};require(std::fesetround(FE_DOWNWARD)==0,"rounding-mode guard fixture unavailable");bool rejected=false;try{(void)geometry->voxelSolid->GetContains({0,1,1});}catch(RoiError error){rejected=error==RoiError::Unavailable;}require(rejected,"changed rounding mode was silently certified");}
    for(double origin:{-1e12,1e12,1e15}){grid.origin={origin,-origin,origin*.5};geometry=prepare(grid,{0,1,1});const auto boundary=GetStoredVoxelPoint(grid,{.5,1,1});require(geometry->voxelSolid->GetContains(boundary),"large translation lost a closed stored face");auto outside=boundary,inside=boundary;outside[0]=std::nextafter(boundary[0],INFINITY);inside[0]=std::nextafter(boundary[0],-INFINITY);require(!geometry->voxelSolid->GetContains(outside) && geometry->voxelSolid->GetContains(inside),"large translated nextafter face sides changed");}
    grid.origin={1e12,-1e12,3e11};grid.direction={1,.25,0,0,1,.5,0,0,1};geometry=prepare(grid,{0,1,1});auto boundary=GetStoredVoxelPoint(grid,{.5,1,1}),outside=boundary,inside=boundary;outside[0]=std::nextafter(boundary[0],INFINITY);inside[0]=std::nextafter(boundary[0],-INFINITY);require(geometry->voxelSolid->GetContains(boundary) && geometry->voxelSolid->GetContains(inside) && !geometry->voxelSolid->GetContains(outside),"dyadic affine stored face nextafter certificate failed");
    grid.direction[0]=-1;geometry=prepare(grid,{0,1,1});boundary=GetStoredVoxelPoint(grid,{.5,1,1});outside=inside=boundary;outside[0]=std::nextafter(boundary[0],-INFINITY);inside[0]=std::nextafter(boundary[0],INFINITY);require(geometry->voxelSolid->GetContains(boundary) && geometry->voxelSolid->GetContains(inside) && !geometry->voxelSolid->GetContains(outside),"mirrored affine stored face nextafter certificate failed");
    grid.direction={1,0,0,0,1,0,0,0,1};for(int dimension=2;dimension>=0;--dimension){grid.extent={0,0,0,0,0,0};grid.dimensions={1,1,1};for(int axis=0;axis<dimension;++axis){grid.extent[axis*2+1]=2;grid.dimensions[axis]=3;}std::array<int,3> selected{};for(int axis=0;axis<dimension;++axis)selected[axis]=1;geometry=prepare(grid,selected);RoiSparse::Point index{double(selected[0]),double(selected[1]),double(selected[2])};const auto point=GetStoredVoxelPoint(grid,index);require(geometry->voxelSolid->GetContains(point),"degenerate source cell lost its closed face/line/point");auto off=point;off[dimension]=std::nextafter(point[dimension],INFINITY);require(!geometry->voxelSolid->GetContains(off),"degenerate cell acquired artificial thickness");}
    std::cout<<"stored-member-regression: exact 1e12+.51, +/-nextafter, 1e15 translation, affine/mirror and degenerate face/line/point passed\n";
}
inline void TestSparseVoxelSolid(){
    using namespace RoiSparseProjection;const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    for(bool dyadic:{false,true}){
    GridGeometry3D grid;grid.extent={-2,2,4,8,-1,3};grid.dimensions={5,5,5};grid.origin={10,-7,20};grid.spacing={.7,1.2,.5};grid.direction={-1,.3,0,0,1,.2,0,0,1};if(dyadic){grid.spacing={.75,1.25,.5};grid.direction={-1,.25,0,0,1,.5,0,0,1};}auto matrix=roiIdentityMatrix;for(int r=0;r<3;++r){matrix[r*4+3]=grid.origin[r];for(int a=0;a<3;++a)matrix[r*4+a]=grid.direction[r*3+a]*grid.spacing[a];}
    const auto selected=[](int x,int y,int z){return x>=-2 && x<=2 && y>=4 && y<=8 && z>=-1 && z<=3 && !(x==0 && y==6 && z==1);};
    GeometryBuilder builder({},{},{},{});builder.BeginVoxelSolid(grid,grid.extent);
    for(int z=-1;z<=3;++z)for(int y=4;y<=8;++y)for(int x=-2;x<=2;++x)if(selected(x,y,z)){builder.AddSelectedVoxel({x,y,z});for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){std::array<int,3> next{x,y,z};next[axis]+=side?1:-1;if(selected(next[0],next[1],next[2]))continue;std::array<RoiSparse::Point,4> quad;for(int k=0;k<4;++k){RoiSparse::Point p{double(x),double(y),double(z)};p[axis]+=side?.5:-.5;p[(axis+1)%3]+=(k==1 || k==2)?.5:-.5;p[(axis+2)%3]+=k>=2?.5:-.5;for(int a=0;a<3;++a)p[a]=std::clamp(p[a],double(grid.extent[a*2]),double(grid.extent[a*2+1]));quad[k]=GetStoredVoxelPoint(grid,p);}builder.AddQuad(quad);}}
    const auto geometry=builder.Finish(false);require(geometry->voxelSolid && !geometry->isSheet,"selected-cell membership did not publish as the same 3D entity");const auto& solid=*geometry->voxelSolid;
    if(!dyadic){require(std::size_t(geometry->surface->GetNumberOfPoints())==storedReferenceMeshVertices.size(),"stored reference mesh count differs from actual cache");for(std::size_t i=0;i<storedReferenceMeshVertices.size();++i){RoiSparse::Point point;geometry->surface->GetPoint(vtkIdType(i),point.data());require(point==storedReferenceMeshVertices[i],"exact reference used different stored display vertices");}}unsigned samples=0,definite=0,unavailable=0,idealDifferences=0;
    for(int z=-6;z<=14;z+=2)for(int y=14;y<=34;y+=2)for(int x=-10;x<=10;x+=2){const RoiSparse::Point index{x*.25,y*.25,z*.25};bool expected=false;for(int cz=-1;cz<=3;++cz)for(int cy=4;cy<=8;++cy)for(int cx=-2;cx<=2;++cx)if(selected(cx,cy,cz)){const std::array<int,3> c{cx,cy,cz};bool inside=true;for(int a=0;a<3;++a)inside=inside && index[a]>=std::max(double(grid.extent[a*2]),c[a]-.5) && index[a]<=std::min(double(grid.extent[a*2+1]),c[a]+.5);expected=expected || inside;}const auto point=RoiSparse::Map(matrix,index);if(dyadic){require(solid.GetContains(point)==expected,"dyadic cached entity differs from independent source-truncated closed cells");++definite;}else{const auto& reference=storedMemberReference.at(samples);require(point==reference.point,"stored binary64 probe mapping differs from frozen exact reference");idealDifferences+=expected!=reference.diagonal02;try{const bool actual=solid.GetContains(point);require(actual==reference.diagonal02 && actual==reference.diagonal13,"definite certificate disagrees with exact stored-surface membership");++definite;}catch(RoiError error){require(error==RoiError::Unavailable && reference.nearBoundary,"membership was uncertain away from a stored boundary");++unavailable;}}++samples;}
    require(!solid.GetContains(RoiSparse::Map(matrix,{0,6,1})) && solid.GetContains(GetStoredVoxelPoint(grid,{.5,5.5,.5})) && !solid.GetContains(RoiSparse::Map(matrix,{-2.25,4,-1})),"cavity, closed contact or source truncation membership changed");
    bool rejected=false;try{builder.AddSelectedVoxel({0,6,1});}catch(RoiError error){rejected=error==RoiError::InvalidRequest;}require(rejected,"published voxel membership was mutable through its builder");
    std::cout<<"projection-voxel-solid: dyadic="<<dyadic<<" samples="<<samples<<" definite="<<definite<<" unavailable_near_stored_boundary="<<unavailable<<" ideal_vs_stored_reference_differences="<<idealDifferences<<" cavity/contact/source clipping and immutable rows passed\n";
    }
}
inline void TestSparsePlaneCuts(){
    using namespace RoiSparseProjection;const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};GeometryBuilder builder({},{},{},{});for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){std::array<RoiSparse::Point,4> quad;for(int k=0;k<4;++k){quad[k][axis]=side?2:0;quad[k][(axis+1)%3]=(k==1 || k==2)?2:0;quad[k][(axis+2)%3]=k>=2?2:0;}builder.AddQuad(quad);}const auto cube=builder.Finish(false);
    const auto source=[](const PlaneCut& cut,const std::array<double,2>& p){return RoiSparse::Add(cut.origin,RoiSparse::Add(RoiSparse::Scale(cut.u,p[0]),RoiSparse::Scale(cut.v,p[1])));};
    for(int axis=0;axis<3;++axis)for(double coordinate:{0.,1.,2.,3.}){RoiSparse::Point origin{},normal{};origin[axis]=coordinate;normal[axis]=1;const auto cut=CutSurfacePlane(*cube,origin,normal);std::set<std::pair<RoiSparse::Point,RoiSparse::Point>> unique;
        for(const auto& segment:cut.segments){auto a=source(cut,segment.first),b=source(cut,segment.second);require(a[axis]==coordinate && b[axis]==coordinate,"face cut left the declared source plane");for(int k=0;k<3;++k){require(a[k]>=0 && a[k]<=2 && b[k]>=0 && b[k]<=2,"closed cube cut escaped its true surface");if(k!=axis)require((a[k]==0 || a[k]==2) && (b[k]==0 || b[k]==2),"coplanar cube cut invented a diagonal endpoint");}if(b<a)std::swap(a,b);unique.insert({a,b});}
        require(unique.size()==(coordinate==3?0:4),"source boundary coplanar/crossing/outside plane omitted an edge or added a diagonal");if(coordinate==0 || coordinate==2)require(cut.coplanarFaces==1,"source-boundary coplanar face was not retained for arrangement");}
    const auto tangent=CutSurfacePlane(*cube,{2,2,2},{1,1,1});require(tangent.segments.empty(),"corner-only contact became a filled cap segment");const auto shared=CutSurfacePlane(*cube,{2,2,0},{1,1,0});require(shared.segments.size()==2,"two incident edge-contact faces lost their shared canonical cut");
    GeometryBuilder collinear({},{},{},{});collinear.AddFace({{0,-1,0},{1,-1,0},{1,1,0},{-1,1,0},{-1,-1,0}});const auto face=collinear.Finish(false,true);const auto cut=CutSurfacePlane(*face,{0,-1,0},{0,1,0});require(cut.segments.size()==1,"collinear face contact did not produce one segment");auto a=source(cut,cut.segments[0].first),b=source(cut,cut.segments[0].second);if(b<a)std::swap(a,b);require(a==RoiSparse::Point{-1,-1,0} && b==RoiSparse::Point{1,-1,0},"middle-first collinear contact lost its other extreme endpoint");
    std::cout<<"projection-plane-cut: all source faces/coplanar upper endpoints, corner/edge contact and middle-first collinear extrema passed (raw arrangement input, not filled cap)\n";
}
inline void TestRowAndCutPreparationCancellation(){
    using namespace RoiSparseProjection;const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};std::size_t baseline;{auto& totals=DisplayBuffers();const std::lock_guard<std::mutex> guard(totals.mutex);baseline=totals.cpu;}
    unsigned checks=0;bool cancelled=false;{GeometryBuilder builder({},{},{},[&]{if(++checks==3)throw RoiError::Cancelled;});GridGeometry3D grid;grid.extent={0,0,0,511,0,511};grid.dimensions={1,512,512};try{builder.BeginVoxelSolid(grid,grid.extent);}catch(RoiError error){cancelled=error==RoiError::Cancelled;}require(cancelled && checks==3,"row allocation/init did not cancel after a real initialized chunk");}
    {auto& totals=DisplayBuffers();const std::lock_guard<std::mutex> guard(totals.mutex);require(totals.cpu==baseline,"cancelled row preparation retained its admitted buffer");}
    checks=0;cancelled=false;unsigned appended=0;{GeometryBuilder builder({},{},{},[&]{if(++checks==3)throw RoiError::Cancelled;});GridGeometry3D grid;grid.extent={0,8191,0,0,0,0};grid.dimensions={8192,1,1};builder.BeginVoxelSolid(grid,grid.extent);try{for(int x=0;x<8192;++x){builder.AddSelectedVoxel({x,0,0});++appended;}}catch(RoiError error){cancelled=error==RoiError::Cancelled;}require(cancelled && appended==4095,"selected run accumulation did not cancel in the actual append loop");}
    {auto& totals=DisplayBuffers();const std::lock_guard<std::mutex> guard(totals.mutex);require(totals.cpu==baseline,"cancelled selected runs retained their buffer");}
    GeometryBuilder builder({},{},{},{});for(int y=0;y<64;++y)for(int x=0;x<64;++x)builder.AddQuad({{{double(x),double(y),0},{x+1.,double(y),0},{x+1.,y+1.,0},{double(x),y+1.,0}}});const auto geometry=builder.Finish(false,true);const auto time=geometry->surface->GetMTime();checks=0;{const auto cut=CutSurfacePlane(*geometry,{0,0,0},{0,0,1},[&]{++checks;});require(cut.coplanarFaces==4096 && cut.segments.size()==16384,"raw-cut cancellation fixture lost its full coplanar workload");}const auto total=checks;require(total>10,"raw-cut fixture has no late raw-segment checkpoint");checks=0;cancelled=false;try{(void)CutSurfacePlane(*geometry,{0,0,0},{0,0,1},[&]{if(++checks==total-1)throw RoiError::Cancelled;});}catch(RoiError error){cancelled=error==RoiError::Cancelled;}require(cancelled && checks==total-1 && geometry->surface->GetMTime()==time,"raw segment preparation ignored its late cancellation or mutated the old surface");
    // The final stage has >=12*4096 ticked segment operations, and only one
    // final unconditional check follows it; total-1 is inside that real stage.
    std::cout<<"cap-preparation-cancel: rows=4096-initialized, appended="<<appended<<" raw-final-segment-check="<<checks<<" buffers-retired=1 old-surface-unchanged=1\n";
}
inline void TestSparseSurfaceIndex(){
    using namespace RoiSparseProjection;const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    GeometryBuilder builder({},{},{},{});for(int y=0;y<64;++y)for(int x=0;x<64;++x){const double z=(x+y)%7;std::array<RoiSparse::Point,4> quad{{{double(x),double(y),z},{x+1.,double(y),z},{x+1.,y+1.,z},{double(x),y+1.,z}}};for(auto& p:quad)p={20-2*p[0]+.3*p[1],1.5*p[1]+.2*p[2],.5*p[2]+3};builder.AddQuad(quad);}const auto geometry=builder.Finish(false,true);require(geometry->surfaceIndex && geometry->surfaceIndex->faces.size()==4096 && geometry->surfaceIndex->cpuBytes>0,"worker face hierarchy did not index the exact immutable surface");
    const auto time=geometry->surface->GetMTime();const auto version=geometry->version;
    for(const auto& plane:std::vector<std::pair<RoiSparse::Point,RoiSparse::Point>>{{{0,0,3},{0,0,1}},{{-12,30,4},{1,0,0}},{{3,7,4},{1,2,-.5}},{{1000,0,0},{1,0,0}}}){
        const auto candidates=GetPlaneCandidates(*geometry->surfaceIndex,plane.first,plane.second);std::set<vtkIdType> actual(candidates.faces.begin(),candidates.faces.end());require(actual.size()==candidates.faces.size(),"face hierarchy duplicated a leaf candidate");
        auto* cells=geometry->surface->GetPolys();cells->InitTraversal();vtkIdType count,id=0;const vtkIdType* ids;
        while(cells->GetNextCell(count,ids)){long double low=INFINITY,high=-INFINITY;for(vtkIdType i=0;i<count;++i){double point[3];geometry->surface->GetPoint(ids[i],point);long double value=0;for(int a=0;a<3;++a)value+=(static_cast<long double>(point[a])-plane.first[a])*plane.second[a];low=std::min(low,value);high=std::max(high,value);}if(low<=0 && high>=0)require(actual.count(id)!=0,"hierarchy omitted a true face-plane crossing or coplanar face");++id;}
        if(plane.first[0]==1000)require(actual.empty(),"outside plane returned a false visible face set");
    }
    auto* publishedCells=geometry->surface->GetPolys();publishedCells->InitTraversal();vtkIdType number;const vtkIdType* vertexIds;publishedCells->GetNextCell(number,vertexIds);const auto traversal=publishedCells->GetTraversalCellId();
    unsigned checks=0;auto prepared=BuildSurfaceIndex(geometry->surface,[&]{++checks;});require(checks>8,"large hierarchy did not expose bounded preparation checkpoints");const unsigned total=checks;prepared.reset();
    for(const auto stop:{1u,2u,3u,total/2,total-1,total}){checks=0;bool cancelled=false;try{(void)BuildSurfaceIndex(geometry->surface,[&]{if(++checks==stop)throw RoiError::Cancelled;});}catch(RoiError error){cancelled=error==RoiError::Cancelled;}require(cancelled && checks==stop,"surface index ignored a preparation cancellation point");}
    require(geometry->surface->GetMTime()==time && geometry->version==version && geometry->surfaceIndex->faces.size()==4096 && publishedCells->GetTraversalCellId()==traversal,"cancelled face-index preparation mutated the published geometry or shared cell traversal");
    std::cout<<"projection-face-index: 4096 exact faces, reflected/sheared coordinates, crossing/coplanar/outside planes and bounded preparation cancellation passed\n";
}
inline void TestContinuousMembershipPruningAndAdmission(){
    using namespace RoiSparseProjection;const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};GeometryBuilder builder({},{},{},{});
    for(int y=0;y<16;++y)for(int x=0;x<16;++x)for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){std::array<RoiSparse::Point,4> q;for(int i=0;i<4;++i){q[i][axis]=side;q[i][(axis+1)%3]=i==1 || i==2?1:0;q[i][(axis+2)%3]=i>=2?1:0;q[i][0]+=10*x;q[i][1]+=10*y;}builder.AddFace({q[0],q[1],q[2]});builder.AddFace({q[0],q[2],q[3]});}
    const auto geometry=builder.Finish(false);const auto count=geometry->surfaceIndex->faces.size();require(count==256*12 && !geometry->surfaceIndex->nodes[0].GetIsLeaf() && geometry->surfaceIndex->nodes[0].count==count,"spatial fixture did not retain its non-leaf population count");
    MembershipVisits hit,localMiss,rootMiss;require(GetSurfaceContains(*geometry,{.5,.5,.5},{},&hit) && !GetSurfaceContains(*geometry,{5,5,.5},{},&localMiss) && !GetSurfaceContains(*geometry,{1000,1000,.5},{},&rootMiss),"separated closed boxes differ from independent union membership");
    require(hit.nodes>2 && hit.leaves>0 && hit.maxStack>1 && hit.faceBounds<count/8 && hit.triangles>0,"local member query did not enter and prune actual child subtrees");require(localMiss.faceBounds<count/8 && rootMiss.faceBounds==0 && rootMiss.triangles==0,"local/root miss still scanned the entire surface");
    GeometryBuilder quadBuilder({},{},{},{});quadBuilder.AddQuad({{{0,0,0},{1,0,0},{1,1,0},{0,1,0}}},true);const auto old=quadBuilder.Finish(false,true);const auto time=old->surface->GetMTime();const auto cursor=old->surface->GetPolys()->GetTraversalCellId();std::size_t baseline;{auto& totals=DisplayBuffers();const std::lock_guard<std::mutex> guard(totals.mutex);baseline=totals.cpu;}
    std::size_t requested=0;{TriangulationStats stats;const auto triangles=TriangulateStoredSurface(old->surface,{},&stats);require(stats.started && stats.requestedBytes>0 && triangles.surface->GetNumberOfPolys()==2 && triangles.buffers->GetCpu()==stats.requestedBytes,"known triangulation input/output coexistence was not admitted and retained");requested=stats.requestedBytes;}
    {auto& totals=DisplayBuffers();const std::lock_guard<std::mutex> guard(totals.mutex);require(totals.cpu==baseline,"temporary successful triangulation lease did not retire");}
    TriangulationStats refused;bool denied=false;{BufferReservation pressure;require(baseline<BufferReservation::cpuLimit-requested,"triangulation rejection fixture has insufficient controlled budget");pressure.Resize(BufferReservation::cpuLimit-baseline-requested+1,0);try{(void)TriangulateStoredSurface(old->surface,{},&refused);}catch(RoiError error){denied=error==RoiError::TooLarge;}}
    require(denied && refused.requestedBytes==requested && !refused.started && old->surface->GetMTime()==time && old->surface->GetPolys()->GetTraversalCellId()==cursor,"triangulation was allocated before denial or changed the old immutable snapshot");{auto& totals=DisplayBuffers();const std::lock_guard<std::mutex> guard(totals.mutex);require(totals.cpu==baseline,"rejected triangulation retained its admission lease");}
    {const auto retained=TriangulateStoredSurface(old->surface,{},nullptr,4096);require(retained.buffers->GetCpu()==requested+4096,"original source input still alive was not included in triangulation coexistence");}
    TriangulationStats overflow;bool overflowDenied=false;try{(void)TriangulateStoredSurface(old->surface,{},&overflow,SIZE_MAX);}catch(RoiError error){overflowDenied=error==RoiError::TooLarge;}require(overflowDenied && !overflow.started,"triangle admission overflow reached native allocation");
    bool sourceDenied=false;{BufferReservation pressure;pressure.Resize(BufferReservation::cpuLimit-baseline-128,0);RoiPrimitive p;p.shape=RoiShape::Contour;p.depth={-1,1};p.contours={{{0,0},{1,0},{1,1},{0,1}}};RoiSparse::Domain domain;try{(void)BuildContourGeometry(p,domain,{},{},{},{});}catch(RoiError error){sourceDenied=error==RoiError::TooLarge;}}require(sourceDenied && old->surface->GetMTime()==time,"known original source arrays were not refused before generation or changed the old cache");{auto& totals=DisplayBuffers();const std::lock_guard<std::mutex> guard(totals.mutex);require(totals.cpu==baseline,"source generation admission refusal retained its budget");}
    std::cout<<"continuous-bvh-pruning: faces="<<count<<" hit(node,leaf,face,tri,stack)="<<hit.nodes<<','<<hit.leaves<<','<<hit.faceBounds<<','<<hit.triangles<<','<<hit.maxStack<<" local-miss(face)="<<localMiss.faceBounds<<" root-miss(face)="<<rootMiss.faceBounds<<" triangulation-request="<<requested<<" refusal-before-start/old-cache/retirement passed\n";
}
inline void TestContinuousStoredSurfaceMembership(){
    using namespace RoiSparseProjection;const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    RoiSparse::Domain domain;domain.valid=true;domain.extent={-10,10,-10,10,-10,10};RoiPrimitive primitive;primitive.shape=RoiShape::Contour;primitive.depth={-1,1};primitive.contours={{{0,0},{4,0},{4,4},{0,4}},{{1,1},{3,1},{3,3},{1,3}}};
    unsigned samples=0;for(bool transform:{false,true}){primitive.localToSource=roiIdentityMatrix;if(transform)primitive.localToSource={-1,.25,0,1e12,0,1,.5,-1e12,0,0,1,3e11,0,0,0,1};auto currentDomain=domain;if(transform)currentDomain.valid=false;const auto geometry=BuildContourGeometry(primitive,currentDomain,{},{},{},{});const auto time=geometry->surface->GetMTime();for(const auto& face:geometry->surfaceIndex->faces)require(face.count==3 && !face.isSheet,"continuous volume was not frozen as the actual rendered triangular cache");
        for(double z:{-1.5,-.5,0.,.5,1.5})for(double y:{-.5,.5,1.5,2.5,3.5,4.5})for(double x:{-.5,.5,1.5,2.5,3.5,4.5}){const bool expected=x>=0 && x<=4 && y>=0 && y<=4 && !(x>1 && x<3 && y>1 && y<3) && z>=-1 && z<=1;const auto point=RoiSparse::Map(primitive.localToSource,{x,y,z});require(GetSurfaceContains(*geometry,point)==expected,"stored continuous surface parity differs from independent annular-prism membership");++samples;}
        require(GetSurfaceContains(*geometry,RoiSparse::Map(primitive.localToSource,{0,0,0})) && GetSurfaceContains(*geometry,RoiSparse::Map(primitive.localToSource,{1,1,1})),"actual stored continuous closed contacts were lost");require(geometry->surface->GetMTime()==time,"continuous membership mutated the old cache");
    }
    primitive.localToSource=roiIdentityMatrix;primitive.contours={{{0,0},{2,0},{2,2},{0,2}},{{1,-1},{3,-1},{3,1},{1,1}}};const auto crossing=BuildContourGeometry(primitive,domain,{},{},{},{});for(const auto& test:std::array<std::pair<RoiSparse::Point,bool>,5>{{{{.25,.25,0},true},{{2.5,.25,0},true},{{1.5,.25,0},false},{{1.5,1.5,0},true},{{1.5,-.5,1.5},false}}})require(GetSurfaceContains(*crossing,test.first)==test.second,"continuous noded overlapping rings changed parity");
    primitive.contours={{{0,0},{2,0},{2,2},{0,2}},{{3,0},{4,0},{4,1},{3,1}},{{3,0},{4,0},{4,1},{3,1}}};const auto mixed=BuildContourGeometry(primitive,domain,{},{},{},{});require(GetSurfaceContains(*mixed,{.5,.5,0}) && !GetSurfaceContains(*mixed,{3.5,.5,0}) && GetSurfaceContains(*mixed,{3,.5,0}) && !GetSurfaceContains(*mixed,{3-0.125,.5,0}),"sheet gained volume or disappeared beside a real continuous solid");
    auto clippedDomain=domain;clippedDomain.extent={1,3,-1,3,-2,2};primitive.contours={{{0,0},{4,0},{4,4},{0,4}}};const auto clipped=BuildContourGeometry(primitive,clippedDomain,{},{},{},{});require(GetSurfaceContains(*clipped,{2,2,0}) && !GetSurfaceContains(*clipped,{.5,2,0}) && GetSurfaceContains(*clipped,{1,2,0}),"source-clipped continuous cache membership ignored its actual cap");
    primitive.contours={{{0,0},{1e-6,0},{1e-6,1e-6},{0,1e-6}}};primitive.depth={-1e-6,1e-6};const auto small=BuildContourGeometry(primitive,domain,{},{},{},{});require(GetSurfaceContains(*small,{.5e-6,.5e-6,0}) && !GetSurfaceContains(*small,{1.5e-6,.5e-6,0}),"continuous subvoxel entity was sampled away or inflated");
    primitive.shape=RoiShape::ProjectedContour;primitive.contours={{{-.75,-.75},{.75,-.75},{.75,.75},{-.75,.75}},{{-.25,-.25},{.25,-.25},{.25,.25},{-.25,.25}}};primitive.depth={.25,.75};primitive.sourceToView=primitive.viewToClip=roiIdentityMatrix;const auto projected=BuildContourGeometry(primitive,domain,{},{},{},{});require(GetSurfaceContains(*projected,{.5,.5,-.5}) && !GetSurfaceContains(*projected,{0,0,-.5}) && !GetSurfaceContains(*projected,{.5,.5,-.875}),"finite projected contour lost its true depth or hole");
    GeometryBuilder noSamples({},{},{},{});const auto unresolved=noSamples.Finish(false);bool unknown=false;try{(void)GetSurfaceContains(*unresolved,{0,0,0});}catch(RoiError error){unknown=error==RoiError::Unavailable;}require(unknown,"nonempty entity without stored faces was misreported as outside/Empty");GeometryBuilder emptyBuilder({},{},{},{});require(!GetSurfaceContains(*emptyBuilder.Finish(true),{0,0,0}),"true empty cache failed its distinct membership contract");
    GeometryBuilder sheetBuilder({},{},{},{});for(int i=0;i<8192;++i)sheetBuilder.AddFace({{0,0,0},{1,0,0},{0,1,0}},true);const auto sheet=sheetBuilder.Finish(false,true);const auto time=sheet->surface->GetMTime();unsigned checks=0;bool cancelled=false;try{(void)GetSurfaceContains(*sheet,{.875,.875,0},[&]{if(++checks==2)throw RoiError::Cancelled;});}catch(RoiError error){cancelled=error==RoiError::Cancelled;}require(cancelled && checks==2 && sheet->surface->GetMTime()==time,"actual surface traversal did not cancel after real work without mutating the cache");
    std::cout<<"continuous-stored-member: "<<samples<<" independent annular prism samples, reflected/sheared large translation, noded crossing rings, sheet/solid, source cap, closed contacts and traversal cancellation passed\n";
}
inline void TestSparseProjectionMask(){
    TestSparseSurfaceIndex();TestStoredVoxelMembershipRegression();TestSparseVoxelSolid();TestSparsePlaneCuts();TestRowAndCutPreparationCancellation();TestContinuousStoredSurfaceMembership();TestContinuousMembershipPruningAndAdmission();
    using namespace RoiSparseProjection;
    const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    {BufferReservation active,candidate;active.Resize(BufferReservation::cpuLimit-64,0);bool denied=false;try{candidate.Resize(128,0);}catch(RoiError error){denied=error==RoiError::TooLarge;}require(denied,"simultaneous display candidates bypassed task buffer limit");active.Resize(0,0);candidate.Resize(128,0);}
    for(unsigned pattern=0;pattern<16;++pattern){
        Mask mask;mask.width=mask.height=4;mask.values.assign(16,0);for(unsigned bit=0;bit<4;++bit)mask.values[(bit/2)*4+bit%2]=std::uint8_t((pattern>>bit)&1);
        const auto result=MakeStroke(mask,{1,.7,.15},{},true);unsigned foreground=0;for(unsigned bit=0;bit<4;++bit)foreground+=(pattern>>bit)&1;
        require(result.rgba[3]==255*foreground/4,"2x2 occupancy coverage changed or hole background swallowed");
        for(std::size_t i=1;i<result.rgba.size()/4;++i)require(result.rgba[i*4+3]==0,"stroke painted an empty final pixel");
    }
    Mask full;full.width=full.height=8;full.values.assign(64,1);const auto clipped=MakeStroke(full,{1,.7,.15});
    require(clipped.viewportClipped && clipped.unitEdges==0,"viewport border was made into intrinsic ROI boundary");for(std::size_t i=3;i<clipped.rgba.size();i+=4)require(clipped.rgba[i]==0,"full viewport fabricated a box outline");
    Mask large;large.width=large.height=512;large.values.resize(512*512);for(int y=0;y<512;++y)for(int x=0;x<512;++x)large.values[y*512+x]=(x+y)%2;
    unsigned checks=0;bool cancelled=false;try{MakeStroke(large,{1,.7,.15},[&]{if(++checks==2)throw RoiError::Cancelled;});}catch(RoiError e){cancelled=e==RoiError::Cancelled;}require(cancelled && checks==2,"direct mask work has no real cancellation checkpoint");
    GeometryBuilder builder({},{},{},{});const std::array<RoiSparse::Point,4> quad{{{0,0,0},{1,0,0},{1,1,0},{0,1,0}}};builder.AddQuad(quad);const auto geometry=builder.Finish(false,true);const auto time=geometry->surface->GetMTime();
    require(geometry->surface->GetNumberOfPolys()==1 && geometry->surface->GetPoints()->GetDataType()==VTK_DOUBLE && geometry->version && geometry->cpuBytes,"face snapshot missing correct geometry/accounting");
    require(geometry->isSheet && geometry->hasSheets && geometry->surfaceIndex->faces.size()==1 && geometry->surfaceIndex->faces[0].isSheet,"pure sheet was classified as a volume face");
    bool rejected=false;try{builder.AddQuad(quad);}catch(RoiError e){rejected=e==RoiError::InvalidRequest;}require(rejected && geometry->surface->GetMTime()==time,"published face snapshot remained writable");
    RoiSparse::Domain domain;domain.valid=true;domain.extent={-10,10,-10,10,-10,10};
    RoiPrimitive contour;contour.shape=RoiShape::Contour;contour.contours={{{0,0},{2,0},{2,2},{0,2}},{{.75,.75},{1.25,.75},{1.25,1.25},{.75,1.25}}};
    const auto projected=[&](const GeometrySnapshot& input,double x,double y){
        auto* polygons=input->surface->GetPolys();polygons->InitTraversal();vtkIdType count=0;const vtkIdType* ids=nullptr;
        while(polygons->GetNextCell(count,ids))for(vtkIdType i=1;i+1<count;++i){RoiSparse::Point a,b,c;input->surface->GetPoint(ids[0],a.data());input->surface->GetPoint(ids[i],b.data());input->surface->GetPoint(ids[i+1],c.data());
            const double area=(b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]);if(area==0)continue;
            const double p=(b[0]-a[0])*(y-a[1])-(b[1]-a[1])*(x-a[0]),q=(c[0]-b[0])*(y-b[1])-(c[1]-b[1])*(x-b[0]),r=(a[0]-c[0])*(y-c[1])-(a[1]-c[1])*(x-c[0]);if((p>=0 && q>=0 && r>=0)||(p<=0 && q<=0 && r<=0))return true;
        }return false;
    };
    const auto hole=BuildContourGeometry(contour,domain,{},{},{},{});require(projected(hole,.2,.3) && !projected(hole,1,1) && !projected(hole,3,3),"closed contour face cache filled its real hole");
    contour.contours={{{0,0},{2,0},{2,2},{0,2}},{{3,0},{4,0},{4,1},{3,1}},{{3,0},{4,0},{4,1},{3,1}}};const auto mixed=BuildContourGeometry(contour,domain,{},{},{},{});std::size_t sheets=0,volumes=0;for(const auto& face:mixed->surfaceIndex->faces){sheets+=face.isSheet;volumes+=!face.isSheet;}require(!mixed->isSheet && mixed->hasSheets && sheets==8 && volumes>0,"actual contour solid plus coincident-boundary sheets lost their separate face kinds");
    contour.contours={{{0,0},{2,0},{2,2},{0,2}},{{1,-1},{3,-1},{3,1},{1,1}}};const auto crossing=BuildContourGeometry(contour,domain,{},{},{},{});
    require(projected(crossing,.25,.25) && projected(crossing,2.5,.25) && !projected(crossing,1.5,.25) && projected(crossing,1.5,1.5),"face preparation did not preserve crossing-ring parity");
}

inline void TestSparseProjectionFrames(const DataSnapshot& source,std::shared_ptr<const void> readers,
    const std::function<bool()>& readerHeld={}){
    using namespace RoiSparseProjection;
    const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    vtkNew<vtkRenderer> renderer;vtkNew<vtkRenderWindow> window;window->SetOffScreenRendering(1);window->SetShowWindow(false);window->SetSize(128,128);window->AddRenderer(renderer);renderer->SetBackground(0,0,0);
    auto* camera=renderer->GetActiveCamera();camera->SetPosition(6,-7,6);camera->SetFocalPoint(1.5,1.5,1.5);camera->SetViewUp(0,0,1);camera->SetParallelProjection(true);camera->SetParallelScale(2.5);camera->SetClippingRange(.1,100);
    GeometryBuilder builder({},source,readers,{});for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){std::array<RoiSparse::Point,4> quad{};for(int k=0;k<4;++k){quad[k][axis]=side?2.5:.5;quad[k][(axis+1)%3]=(k==1 || k==2)?2.5:.5;quad[k][(axis+2)%3]=k>=2?2.5:.5;}if(!side)std::swap(quad[1],quad[3]);builder.AddQuad(quad);}
    auto geometry=builder.Finish(false);std::weak_ptr<const void> weakReaders=readers;readers.reset();
    Layer layer;renderer->AddViewProp(layer.GetOwnedProp());layer.Bind(renderer);unsigned notifications=0;layer.SetNotifier([&]{++notifications;});layer.SetInput(geometry,roiIdentityMatrix,{1,.7,.15},true);
    const auto finish=[&]{const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(layer.GetPending() && std::chrono::steady_clock::now()<deadline){Layer::PollFrames();std::this_thread::yield();}require(!layer.GetPending() && layer.GetError()==RoiError::None,"2D overlay did not complete its actual frame");};
    require(layer.GetPending(),"CPU face installation falsely reported Displayed");window->Render();finish();require(notifications>0,"frame completion did not notify owner before state query");
    auto* actor=vtkTexturedActor2D::SafeDownCast(layer.GetOwnedProp());require(actor && actor->GetTexture(),"stock ROI texture actor missing");auto* image=vtkImageData::SafeDownCast(actor->GetTexture()->GetInputDataObject(0,0));require(image && image->GetDimensions()[0]==128,"actual frame did not install image");
    auto* stats=image->GetFieldData()->GetArray("RoiSparseProjectionStats");require(stats && stats->GetComponent(0,2)>0,"actual projected boundary absent");const double builds=stats->GetComponent(0,3);const auto imageTime=image->GetMTime();
    auto* gl=vtkOpenGLRenderWindow::SafeDownCast(window);require(gl && gl->IsCurrent(),"offscreen work did not restore main context");
    window->Render();finish();require(actor->GetTexture()->GetInputDataObject(0,0)==image && image->GetMTime()==imageTime && stats->GetComponent(0,3)==builds,"static frame rebuilt/mutated installed snapshot");
    window->SetSize(160,96);window->Render();finish();image=vtkImageData::SafeDownCast(actor->GetTexture()->GetInputDataObject(0,0));require(image && image->GetDimensions()[0]==160 && image->GetDimensions()[1]==96 && gl->IsCurrent(),"resize used stale target or failed main-context restore");
    window->SwapBuffersOff();layer.SetInput(geometry,roiIdentityMatrix,{.9,.7,.15},true);window->Render();window->WaitForCompletion();Layer::PollFrames();require(layer.GetPending() && layer.GetError()==RoiError::None,"candidate back-buffer frame falsely reported visible completion");window->SwapBuffersOn();window->Render();finish();
    vtkNew<vtkCallbackCommand> changeCamera;changeCamera->SetClientData(camera);changeCamera->SetCallback([](vtkObject*,unsigned long,void* client,void*)noexcept{static_cast<vtkCamera*>(client)->Azimuth(.5);});
    const auto cameraTag=window->AddObserver(vtkCommand::EndEvent,changeCamera,1);window->Render();window->RemoveObserver(cameraTag);window->WaitForCompletion();Layer::PollFrames();require(layer.GetPending(),"late old-camera completion accepted a newer pose");window->Render();finish();
    const auto notified=notifications;layer.SetInput(geometry,roiIdentityMatrix,{std::numeric_limits<double>::quiet_NaN(),.7,.15},true);window->Render();require(layer.GetError()==RoiError::InvalidGeometry && !layer.GetPending() && notifications>notified && gl->IsCurrent(),"projection failure crossed VTK boundary or lacked state/context recovery");
    layer.SetInput(geometry,roiIdentityMatrix,{1,.7,.15},true);window->Render();finish();const auto recoveredNotifications=notifications;for(int i=0;i<3;++i){(void)layer.GetError();(void)layer.GetPending();}require(notifications==recoveredNotifications,"read-only state drove notifications");
    struct Retirement{Layer* layer;vtkRenderer* renderer;GeometrySnapshot* geometry;std::weak_ptr<const void>* readers;const std::function<bool()>* held;bool observed=false,retained=false;} retirement{&layer,renderer,&geometry,&weakReaders,&readerHeld};
    vtkNew<vtkCallbackCommand> retire;retire->SetClientData(&retirement);retire->SetCallback([](vtkObject*,unsigned long,void* client,void*)noexcept{auto& r=*static_cast<Retirement*>(client);try{r.layer->SetInput({},roiIdentityMatrix,{1,.7,.15},false);r.renderer->RemoveViewProp(r.layer->GetOwnedProp());r.layer->Unbind();r.geometry->reset();r.retained=!r.readers->expired() && (!*r.held || (*r.held)());r.observed=true;}catch(...) {}});
    const auto endTag=window->AddObserver(vtkCommand::EndEvent,retire,1);window->Render();window->RemoveObserver(endTag);require(retirement.observed && retirement.retained,"2D frame did not pin geometry/readers across removal before its fence");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(!weakReaders.expired() && std::chrono::steady_clock::now()<deadline){Layer::PollFrames();std::this_thread::yield();}
    require(weakReaders.expired() && (!readerHeld || !readerHeld()),"2D frame readers did not retire after GPU completion");window->Finalize();Layer::PollFrames();
    std::cout<<"projection-frame: no-effect actual completion, static, resize, failure/recovery, reader retirement passed\n";
}

inline void TestSparseProjectionViews(){
    using namespace RoiSparseProjection;
    const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    std::size_t initialCpu=0,initialTextures=0;{auto& totals=DisplayBuffers();const std::lock_guard<std::mutex> guard(totals.mutex);initialCpu=totals.cpu;initialTextures=totals.textures;}
    for(int retirement=0;retirement<20;++retirement){
        vtkNew<vtkRenderer> a,b;vtkNew<vtkRenderWindow> first,second;
        for(auto* window:{first.GetPointer(),second.GetPointer()}){window->SetOffScreenRendering(1);window->SetShowWindow(false);window->SetSize(96,80);}
        first->AddRenderer(a);second->AddRenderer(b);
        for(auto* renderer:{a.GetPointer(),b.GetPointer()}){auto* camera=renderer->GetActiveCamera();camera->SetPosition(6,-8,7);camera->SetFocalPoint(0,0,0);camera->SetViewUp(0,0,1);camera->SetParallelProjection(true);camera->SetParallelScale(4);camera->SetClippingRange(.1,100);}
        b->GetActiveCamera()->Azimuth(65);
        GeometryBuilder builder({},{},{},{});builder.AddQuad({{{-1,-1,0},{1,-1,0},{1,1,0},{-1,1,0}}});auto geometry=builder.Finish(false,true);
        Layer left,right,other;for(auto* layer:{&left,&right}){a->AddViewProp(layer->GetOwnedProp());layer->Bind(a);}b->AddViewProp(other.GetOwnedProp());other.Bind(b);
        auto shifted=roiIdentityMatrix;shifted[3]=2;
        left.SetInput(geometry,roiIdentityMatrix,{1,0,0},true);right.SetInput(geometry,shifted,{0,1,0},true);other.SetInput(geometry,roiIdentityMatrix,{0,0,1},true);
        const auto finish=[&]{const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);while((left.GetPending()||right.GetPending()||other.GetPending()) && std::chrono::steady_clock::now()<until){Layer::PollFrames();std::this_thread::yield();}require(!left.GetPending() && !right.GetPending() && !other.GetPending() && left.GetError()==RoiError::None && right.GetError()==RoiError::None && other.GetError()==RoiError::None,"multi-ROI/view frame failed");};
        first->Render();second->Render();finish();
        const auto image=[](Layer& layer){auto* actor=vtkTexturedActor2D::SafeDownCast(layer.GetOwnedProp());return vtkImageData::SafeDownCast(actor->GetTexture()->GetInputDataObject(0,0));};
        vtkSmartPointer<vtkImageData> oldLeft=image(left),oldRight=image(right),oldOther=image(other);require(oldLeft && oldRight && oldOther && oldLeft!=oldRight && oldLeft!=oldOther,"ROI images aliased shared target storage");
        require(std::memcmp(oldLeft->GetScalarPointer(),oldRight->GetScalarPointer(),96*80*4)!=0 && std::memcmp(oldLeft->GetScalarPointer(),oldOther->GetScalarPointer(),96*80*4)!=0,"independent transforms/cameras/colours reused wrong image");
        const auto leftTime=oldLeft->GetMTime(),rightTime=oldRight->GetMTime();
        second->SetSize(112,72);b->GetActiveCamera()->Azimuth(.5);second->Render();finish();require(image(left)==oldLeft && image(right)==oldRight && oldLeft->GetMTime()==leftTime && oldRight->GetMTime()==rightTime,"one view update mutated other view/old snapshot");
        left.SetInput(geometry,roiIdentityMatrix,{1,0,0},false);first->Render();finish();require(!left.GetOwnedProp()->GetVisibility() && right.GetOwnedProp()->GetVisibility() && image(right)==oldRight,"hiding one ROI changed another result");
        // Replace a binding with a distinct live context, preserving old image.
        a->RemoveViewProp(right.GetOwnedProp());right.Unbind();b->AddViewProp(right.GetOwnedProp());right.Bind(b);right.SetInput(geometry,shifted,{0,1,0},true);second->Render();finish();require(image(right)!=oldRight && oldRight->GetMTime()==rightTime,"renderer replacement reused context-bound result or mutated retired image");
        for(auto* layer:{&left,&right,&other}){a->RemoveViewProp(layer->GetOwnedProp());b->RemoveViewProp(layer->GetOwnedProp());layer->SetInput({},roiIdentityMatrix,{1,1,1},false);layer->Unbind();}
        first->Finalize();second->Finalize();Layer::PollFrames();
    }
    Layer::PollFrames();auto& totals=DisplayBuffers();const std::lock_guard<std::mutex> guard(totals.mutex);
    require(totals.cpu==initialCpu && totals.textures==initialTextures,"display task buffers did not retire after twenty view/ROI/context cycles");
    std::cout<<"projection-views: 20 multi-ROI/view, resize, hide, context-replacement cycles; tracked CPU/texture reservations retired; peaks="<<totals.cpuPeak<<","<<totals.texturePeak<<" bytes\n";
}

inline void TestSparseProjectionViewport(){
    using namespace RoiSparseProjection;const auto require=[](bool value,const char* text){if(!value)throw std::runtime_error(text);};
    vtkNew<vtkRenderWindow> window;window->SetOffScreenRendering(1);window->SetShowWindow(false);window->SetMultiSamples(0);window->SetSize(160,120);
    vtkNew<vtkRenderer> left,right;left->SetViewport(0,.5,.5,1);right->SetViewport(.5,.25,1,.75);window->AddRenderer(left);window->AddRenderer(right);
    for(auto* renderer:{left.GetPointer(),right.GetPointer()}){renderer->SetBackground(0,0,0);auto* camera=renderer->GetActiveCamera();camera->SetPosition(0,0,8);camera->SetFocalPoint(0,0,0);camera->SetParallelProjection(true);camera->SetParallelScale(2);camera->SetClippingRange(.1,100);}
    right->GetActiveCamera()->Azimuth(20);
    GeometryBuilder builder({},{},{},{});builder.AddQuad({{{-1,-1,0},{1,-1,0},{1,1,0},{-1,1,0}}});const auto geometry=builder.Finish(false,true);
    Layer a,b;left->AddViewProp(a.GetOwnedProp());right->AddViewProp(b.GetOwnedProp());a.Bind(left);b.Bind(right);a.SetInput(geometry,roiIdentityMatrix,{1,0,0},true);b.SetInput(geometry,roiIdentityMatrix,{0,1,0},true);
    for(int resize=0;resize<2;++resize){
        if(resize)window->SetSize(248,136);window->Render();window->WaitForCompletion();Layer::PollFrames();require(!a.GetPending() && !b.GetPending() && a.GetError()==RoiError::None && b.GetError()==RoiError::None,"subviewport did not complete its actual frame");
        std::unique_ptr<unsigned char[]> actual(window->GetRGBACharPixelData(0,0,window->GetSize()[0]-1,window->GetSize()[1]-1,0));require(bool(actual),"subviewport RGBA readback failed");
        for(const auto& entry:{std::make_pair(left.GetPointer(),&a),std::make_pair(right.GetPointer(),&b)}){
            int width=0,height=0,x=0,y=0;entry.first->GetTiledSizeAndOrigin(&width,&height,&x,&y);auto* actor=vtkTexturedActor2D::SafeDownCast(entry.second->GetOwnedProp());auto* image=vtkImageData::SafeDownCast(actor->GetTexture()->GetInputDataObject(0,0));require(image && image->GetDimensions()[0]==width && image->GetDimensions()[1]==height,"subviewport bitmap dimensions incorrect");
            auto* rgba=static_cast<unsigned char*>(image->GetScalarPointer());unsigned ink=0;int maximum=0;
            for(int py=0;py<height;++py)for(int px=0;px<width;++px){const auto i=(std::size_t(py)*width+px)*4,j=(std::size_t(y+py)*window->GetSize()[0]+x+px)*4;ink+=rgba[i+3]!=0;for(int c=0;c<3;++c){const auto expected=(unsigned(rgba[i+c])*rgba[i+3]+127)/255;maximum=std::max(maximum,std::abs(int(actual[j+c])-int(expected)));}}
            require(ink>0 && maximum<=1,"actual subviewport overlay shifted, crossed view ownership or changed stock alpha");
        }
    }
    for(auto* layer:{&a,&b}){left->RemoveViewProp(layer->GetOwnedProp());right->RemoveViewProp(layer->GetOwnedProp());layer->SetInput({},roiIdentityMatrix,{1,1,1},false);layer->Unbind();}window->Finalize();Layer::PollFrames();
    std::cout<<"projection-viewport: two nonzero-origin subviewports, independent cameras, resize and actual RGBA alignment passed\n";
}
