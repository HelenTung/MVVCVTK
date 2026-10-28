#pragma once

#include "RoiSparseGeometry.h"
#include <vtkCellArray.h>
#include <vtkCleanPolyData.h>
#include <vtkClipClosedSurface.h>
#include <vtkContourTriangulator.h>
#include <vtkCubeSource.h>
#include <vtkCylinderSource.h>
#include <vtkConeSource.h>
#include <vtkPlane.h>
#include <vtkPlaneCollection.h>
#include <vtkPolyData.h>
#include <vtkReverseSense.h>
#include <vtkSphereSource.h>
#include <vtkTransform.h>
#include <vtkTransformPolyDataFilter.h>
#include <vtkTriangleFilter.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <exception>
#include <functional>
#include <map>
#include <mutex>

namespace RoiSparse {
inline void UpdateGeometry(vtkAlgorithm* algorithm,const std::function<void()>& checkpoint={}){
    if(!checkpoint){algorithm->Update();return;}checkpoint();
    struct Context{vtkAlgorithm* algorithm;const std::function<void()>* check;std::exception_ptr failure;std::mutex mutex;};Context context{algorithm,&checkpoint,{}};
    vtkNew<vtkCallbackCommand> callback;callback->SetClientData(&context);callback->SetCallback([](vtkObject*,unsigned long,void* data,void*)noexcept{auto& context=*static_cast<Context*>(data);std::lock_guard<std::mutex> lock(context.mutex);try{(*context.check)();}catch(...){context.failure=std::current_exception();context.algorithm->SetAbortExecute(1);}});
    const auto tag=algorithm->AddObserver(vtkCommand::ProgressEvent,callback);try{algorithm->Update();}catch(...){algorithm->RemoveObserver(tag);throw;}algorithm->RemoveObserver(tag);if(context.failure)std::rethrow_exception(context.failure);checkpoint();
}
inline Point ContourPoint(const RoiPrimitive& p,const std::array<double,2>& xy,double depth){
    if(p.shape==RoiShape::Contour)return Map(p.localToSource,{xy[0],xy[1],depth});
    const auto ic=Inverse(p.viewToClip),iv=Inverse(p.sourceToView);const double scale=std::hypot(p.sourceToView[8],p.sourceToView[9],p.sourceToView[10]);
    const auto a=Map(ic,{xy[0],xy[1],-1}),b=Map(ic,{xy[0],xy[1],1});return Map(iv,Add(a,Scale(Sub(b,a),(-depth*scale-a[2])/(b[2]-a[2]))));
}
inline vtkSmartPointer<vtkPolyData> Surface(const RoiPrimitive& p,const std::function<void()>& checkpoint={},bool orientedContours=false,int cylinderResolution=128){
    if(p.shape==RoiShape::RoundedRectangle)return Surface(GetRoundedContour(p),checkpoint,orientedContours,cylinderResolution);
    auto data=vtkSmartPointer<vtkPolyData>::New();auto matrix=PrimitiveMatrix(p);std::size_t steps=0;const auto tick=[&]{if(checkpoint && (++steps&4095)==0)checkpoint();};
    if(p.shape==RoiShape::Box){vtkNew<vtkCubeSource> source;source->SetBounds(-1,1,-1,1,-1,1);source->SetOutputPointsPrecision(vtkAlgorithm::DOUBLE_PRECISION);UpdateGeometry(source,checkpoint);data->ShallowCopy(source->GetOutput());}
    else if(p.shape==RoiShape::Sphere || p.shape==RoiShape::Ellipsoid){vtkNew<vtkSphereSource> source;source->SetRadius(1);source->SetThetaResolution(48);source->SetPhiResolution(32);source->SetOutputPointsPrecision(vtkAlgorithm::DOUBLE_PRECISION);UpdateGeometry(source,checkpoint);data->ShallowCopy(source->GetOutput());}
    else if(p.shape==RoiShape::Cone){vtkNew<vtkConeSource> source;source->SetDirection(0,0,1);source->SetRadius(1);source->SetHeight(p.height);source->SetCenter(0,0,0);source->SetResolution(cylinderResolution);source->CappingOn();source->SetOutputPointsPrecision(vtkAlgorithm::DOUBLE_PRECISION);UpdateGeometry(source,checkpoint);data->ShallowCopy(source->GetOutput());}
    else if(p.shape==RoiShape::Cylinder || p.shape==RoiShape::EllipticCylinder){const double low=p.shape==RoiShape::Cylinder?-p.height*.5:p.depth[0],high=p.shape==RoiShape::Cylinder?p.height*.5:p.depth[1];
        vtkNew<vtkCylinderSource> source;source->SetRadius(1);source->SetHeight(high-low);source->SetCenter(0,(high+low)*.5,0);source->SetResolution(cylinderResolution);source->CappingOn();source->SetOutputPointsPrecision(vtkAlgorithm::DOUBLE_PRECISION);UpdateGeometry(source,checkpoint);data->ShallowCopy(source->GetOutput());
        auto rotated=matrix;for(int r=0;r<3;++r){rotated[r*4+1]=matrix[r*4+2];rotated[r*4+2]=-matrix[r*4+1];}matrix=rotated;
    }else if(p.shape==RoiShape::Contour || p.shape==RoiShape::ProjectedContour){
        // 在局部平面三角化奇偶孔环；两端与侧面共享同一组顶点。
        vtkNew<vtkPoints> flat;flat->SetDataTypeToDouble();vtkNew<vtkCellArray> loops;std::vector<std::vector<vtkIdType>> rings;
        const auto inside=[&](const auto& ring,const auto& point){bool value=false;for(std::size_t i=0,j=ring.size()-1;i<ring.size();j=i++){tick();if((ring[i][1]>point[1])!=(ring[j][1]>point[1]) && point[0]<(ring[j][0]-ring[i][0])*(point[1]-ring[i][1])/(ring[j][1]-ring[i][1])+ring[i][0])value=!value;}return value;};
        for(std::size_t index=0;index<p.contours.size();++index){if(checkpoint)checkpoint();std::vector<std::array<double,2>> ring;for(const auto& point:p.contours[index]){tick();ring.push_back(point);}if(ring.size()<3)continue;if(!orientedContours){double area=0;for(std::size_t i=0;i<ring.size();++i){tick();const auto& a=ring[i];const auto& b=ring[(i+1)%ring.size()];area+=a[0]*b[1]-b[0]*a[1];}
            unsigned depth=0;for(std::size_t j=0;j<p.contours.size();++j)if(j!=index && p.contours[j].size()>=3 && inside(p.contours[j],ring[0]))++depth;if((area>0)!=(depth%2==0)){for(std::size_t i=0;i<ring.size()/2;++i){tick();std::swap(ring[i],ring[ring.size()-1-i]);}}}
            std::vector<vtkIdType> ids;for(const auto& xy:ring){tick();ids.push_back(flat->InsertNextPoint(xy[0],xy[1],0));}for(std::size_t i=0;i<ids.size();++i){tick();vtkIdType pair[]{ids[i],ids[(i+1)%ids.size()]};loops->InsertNextCell(2,pair);}rings.push_back(std::move(ids));}
        vtkNew<vtkPolyData> plane;plane->SetPoints(flat);plane->SetLines(loops);vtkNew<vtkContourTriangulator> triangulate;triangulate->SetInputData(plane);UpdateGeometry(triangulate,checkpoint);
        vtkNew<vtkPoints> points;points->SetDataTypeToDouble();const auto count=flat->GetNumberOfPoints();for(double depth:p.depth)for(vtkIdType i=0;i<count;++i){tick();double xy[3];flat->GetPoint(i,xy);const auto point=ContourPoint(p,{xy[0],xy[1]},depth);points->InsertNextPoint(point.data());}
        vtkNew<vtkCellArray> faces;vtkIdType n=0;const vtkIdType* ids=nullptr;auto triangles=triangulate->GetOutput()->GetPolys();triangles->InitTraversal();while(triangles->GetNextCell(n,ids)){tick();std::vector<vtkIdType> low(ids,ids+n),high;std::reverse(low.begin(),low.end());faces->InsertNextCell(n,low.data());for(vtkIdType i=0;i<n;++i)high.push_back(ids[i]+count);faces->InsertNextCell(n,high.data());}
        for(const auto& ring:rings)for(std::size_t i=0;i<ring.size();++i){tick();vtkIdType face[]{ring[i],ring[(i+1)%ring.size()],ring[(i+1)%ring.size()]+count,ring[i]+count};faces->InsertNextCell(4,face);}
        data->SetPoints(points);data->SetPolys(faces);matrix=roiIdentityMatrix;
    }else return data;
    vtkNew<vtkMatrix4x4> transformMatrix;transformMatrix->DeepCopy(matrix.data());vtkNew<vtkTransform> transform;transform->SetMatrix(transformMatrix);vtkNew<vtkTransformPolyDataFilter> transformed;transformed->SetInputData(data);transformed->SetTransform(transform);UpdateGeometry(transformed,checkpoint);
    vtkNew<vtkCleanPolyData> clean;clean->SetInputConnection(transformed->GetOutputPort());clean->SetTolerance(0);
    vtkNew<vtkTriangleFilter> triangles;if(p.shape==RoiShape::Contour || p.shape==RoiShape::ProjectedContour)triangles->SetInputConnection(transformed->GetOutputPort());else{UpdateGeometry(clean,checkpoint);triangles->SetInputConnection(clean->GetOutputPort());}UpdateGeometry(triangles,checkpoint);data->ShallowCopy(triangles->GetOutput());
    double volume=0;Point origin{};if(data->GetNumberOfPoints())data->GetPoint(0,origin.data());vtkIdType n=0;const vtkIdType* ids=nullptr;auto polys=data->GetPolys();polys->InitTraversal();while(polys->GetNextCell(n,ids)){tick();if(n!=3)continue;Point a,b,c;data->GetPoint(ids[0],a.data());data->GetPoint(ids[1],b.data());data->GetPoint(ids[2],c.data());volume+=Dot(Sub(a,origin),Cross(Sub(b,origin),Sub(c,origin)));}
    if(volume<0){vtkNew<vtkReverseSense> reverse;reverse->SetInputData(data);reverse->ReverseCellsOn();reverse->ReverseNormalsOff();UpdateGeometry(reverse,checkpoint);data->ShallowCopy(reverse->GetOutput());}
    return data;
}
inline std::vector<std::pair<Point,Point>> ClippingPlanes(const RoiPrimitive& primitive,const Domain& domain,bool skipFlat=true){
    std::vector<std::pair<Point,Point>> result;
    if(domain.valid)for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side){if(skipFlat && side==1 && domain.extent[axis*2]==domain.extent[axis*2+1])continue;Point point{},normal{};point[axis]=domain.extent[axis*2+side];normal[axis]=side?-1:1;result.push_back({Map(domain.indexToSource,point),Normal(domain.sourceToIndex,normal)});}
    if(primitive.shape==RoiShape::ProjectedContour){Matrix matrix{};for(int r=0;r<4;++r)for(int c=0;c<4;++c)for(int k=0;k<4;++k)matrix[r*4+c]+=primitive.viewToClip[r*4+k]*primitive.sourceToView[k*4+c];for(int axis=0;axis<3;++axis)for(double sign:{-1.,1.}){Point normal{};for(int k=0;k<3;++k)normal[k]=matrix[12+k]+sign*matrix[axis*4+k];const double length=Dot(normal,normal);if(length>0)result.push_back({Scale(normal,-(matrix[15]+sign*matrix[axis*4+3])/length),Unit(normal)});}}
    return result;
}
inline std::vector<Edge> ClipEdges(const RoiPrimitive& primitive,const Domain& domain,bool* wasClipped=nullptr,const std::function<void()>& checkpoint={},const std::function<bool(const Point&)>& containsPoint={},bool orientedContours=false,vtkSmartPointer<vtkPolyData>* closedSurface=nullptr,int cylinderResolution=128){
    if(closedSurface)*closedSurface=nullptr;
    if(wasClipped)*wasClipped=false;if(checkpoint)checkpoint();if(!domain.valid)return {};
    unsigned flatCount=0;for(int k=0;k<3;++k)flatCount+=domain.extent[k*2]==domain.extent[k*2+1];
    if(flatCount==3){if(wasClipped)*wasClipped=true;const auto point=Map(domain.indexToSource,{domain.extent[0],domain.extent[2],domain.extent[4]});if(!containsPoint || !containsPoint(point))return {};Edge edge;edge.a=edge.b=point;edge.normals[0]={0,0,1};edge.count=1;edge.crease=true;return {edge};}
    if(primitive.shape==RoiShape::HalfSpace)return {};
    std::size_t steps=0;const auto tick=[&]{if(checkpoint && (++steps&4095)==0)checkpoint();};
    if(primitive.shape==RoiShape::Contour || primitive.shape==RoiShape::ProjectedContour){bool inside=true;for(const auto& ring:primitive.contours)for(const auto& xy:ring)for(double depth:primitive.depth){tick();const auto p=ContourPoint(primitive,xy,depth),index=Map(domain.sourceToIndex,p);for(int k=0;k<3;++k)inside&=index[k]>=domain.extent[k*2] && index[k]<=domain.extent[k*2+1];
            if(primitive.shape==RoiShape::ProjectedContour){const auto view=Map(primitive.sourceToView,p);std::array<double,4> clip{};for(int r=0;r<4;++r)clip[r]=primitive.viewToClip[r*4]*view[0]+primitive.viewToClip[r*4+1]*view[1]+primitive.viewToClip[r*4+2]*view[2]+primitive.viewToClip[r*4+3];inside&=clip[3]>0;for(int k=0;k<3;++k)inside&=std::abs(clip[k])<=clip[3];}}
        if(inside)return {};}
    if(primitive.shape==RoiShape::Sphere || primitive.shape==RoiShape::Ellipsoid || primitive.shape==RoiShape::Cylinder || primitive.shape==RoiShape::EllipticCylinder || primitive.shape==RoiShape::Box){
        const auto matrix=PrimitiveMatrix(primitive);Matrix indexed{};for(int r=0;r<4;++r)for(int c=0;c<4;++c)for(int k=0;k<4;++k)indexed[r*4+c]+=domain.sourceToIndex[r*4+k]*matrix[k*4+c];bool inside=true;
        for(int axis=0;axis<3;++axis){const int row=axis*4;double low=indexed[row+3],high=low;double radius=0;
            if(primitive.shape==RoiShape::Sphere || primitive.shape==RoiShape::Ellipsoid)radius=std::hypot(indexed[row],indexed[row+1],indexed[row+2]);
            else if(primitive.shape==RoiShape::Box)radius=std::abs(indexed[row])+std::abs(indexed[row+1])+std::abs(indexed[row+2]);
            else{radius=std::hypot(indexed[row],indexed[row+1]);const double a=primitive.shape==RoiShape::Cylinder?-primitive.height*.5:primitive.depth[0],b=primitive.shape==RoiShape::Cylinder?primitive.height*.5:primitive.depth[1];low+=std::min(a*indexed[row+2],b*indexed[row+2]);high+=std::max(a*indexed[row+2],b*indexed[row+2]);}
            inside&=low-radius>=domain.extent[axis*2] && high+radius<=domain.extent[axis*2+1];}if(inside)return {};
    }
    auto surface=Surface(primitive,checkpoint,orientedContours,cylinderResolution);if(!surface->GetNumberOfPoints())return {};
    bool outside=primitive.shape==RoiShape::ProjectedContour;for(vtkIdType i=0;i<surface->GetNumberOfPoints();++i){tick();Point p;surface->GetPoint(i,p.data());p=Map(domain.sourceToIndex,p);for(int a=0;a<3;++a)outside|=p[a]<domain.extent[2*a]-1e-10 || p[a]>domain.extent[2*a+1]+1e-10;}if(!outside && primitive.shape!=RoiShape::Cone && primitive.shape!=RoiShape::RoundedRectangle)return {};
    if(wasClipped)*wasClipped=outside;vtkNew<vtkPlaneCollection> planes;for(const auto& definition:ClippingPlanes(primitive,domain)){vtkNew<vtkPlane> plane;plane->SetOrigin(definition.first[0],definition.first[1],definition.first[2]);plane->SetNormal(definition.second[0],definition.second[1],definition.second[2]);planes->AddItem(plane);}
    vtkNew<vtkClipClosedSurface> clip;clip->SetInputData(surface);clip->SetClippingPlanes(planes);clip->GenerateFacesOn();clip->GenerateOutlineOff();clip->SetTolerance(1e-9);UpdateGeometry(clip,checkpoint);
    auto output=clip->GetOutput();if(closedSurface){*closedSurface=vtkSmartPointer<vtkPolyData>::New();(*closedSurface)->ShallowCopy(output);}
    std::map<std::pair<vtkIdType,vtkIdType>,Edge> adjacency;auto polygons=output->GetPolys();vtkIdType n=0;const vtkIdType* ids=nullptr;polygons->InitTraversal();
    std::size_t work=0;while(polygons->GetNextCell(n,ids)){if(checkpoint && (++work&4095)==0)checkpoint();if(n<3)continue;Point a,b,c;output->GetPoint(ids[0],a.data());output->GetPoint(ids[1],b.data());output->GetPoint(ids[2],c.data());const auto normal=Unit(Cross(Sub(b,a),Sub(c,a)));
        for(vtkIdType i=0;i<n;++i){auto first=ids[i],last=ids[(i+1)%n];if(last<first)std::swap(first,last);auto& edge=adjacency[{first,last}];if(!edge.count){output->GetPoint(first,edge.a.data());output->GetPoint(last,edge.b.data());}if(edge.count<4)edge.normals[edge.count++]=normal;}}
    std::vector<Edge> result;for(auto& entry:adjacency){if(checkpoint && (++work&4095)==0)checkpoint();auto& edge=entry.second;if(edge.count==2 && Dot(edge.normals[0],edge.normals[1])>1-1e-8)continue;
        if(flatCount){const auto a=Map(domain.sourceToIndex,edge.a),b=Map(domain.sourceToIndex,edge.b);bool liesOnDomain=true;for(int axis=0;axis<3;++axis)if(domain.extent[axis*2]==domain.extent[axis*2+1])liesOnDomain&=std::abs(a[axis]-domain.extent[axis*2])<=1e-8 && std::abs(b[axis]-domain.extent[axis*2])<=1e-8;if(!liesOnDomain)continue;}
        // Preserve the rim where a source-domain cap meets the original shape.
        if(edge.count>=2){for(unsigned i=0;i<edge.count;++i)for(int axis=0;axis<3;++axis){Point n{};n[axis]=1;const auto normal=Normal(domain.sourceToIndex,n);if(std::abs(Dot(normal,edge.normals[i]))>1-1e-8)edge.crease=true;}}
        if(primitive.shape==RoiShape::Box || primitive.shape==RoiShape::Contour || primitive.shape==RoiShape::ProjectedContour)edge.crease=true;
        if(primitive.shape==RoiShape::Cylinder || primitive.shape==RoiShape::EllipticCylinder || primitive.shape==RoiShape::Cone || primitive.shape==RoiShape::RoundedRectangle){const auto cap=Normal(Inverse(PrimitiveMatrix(primitive)),{0,0,1});for(unsigned i=0;i<edge.count;++i)if(std::abs(Dot(cap,edge.normals[i]))>1-1e-8)edge.crease=true;}
        result.push_back(edge);}
    // Only merge subdivisions on the same intersection of two known flat
    // boundary planes. Curved rims remain discretized exactly as the surface.
    auto definitions=ClippingPlanes(primitive,domain);if(primitive.shape==RoiShape::Box){const auto matrix=PrimitiveMatrix(primitive),inverse=Inverse(matrix);for(int axis=0;axis<3;++axis)for(double sign:{-1.,1.}){Point point{},normal{};point[axis]=sign;normal[axis]=sign;definitions.push_back({Map(matrix,point),Normal(inverse,normal)});}}
    using PlanePair=std::pair<std::size_t,std::size_t>;std::map<PlanePair,std::vector<Edge>> groups;std::vector<Edge> merged;
    for(const auto& edge:result){tick();std::vector<std::size_t> on;for(std::size_t i=0;i<definitions.size();++i){tick();const auto& plane=definitions[i];if(std::abs(Dot(Sub(edge.a,plane.first),plane.second))<1e-8 && std::abs(Dot(Sub(edge.b,plane.first),plane.second))<1e-8)on.push_back(i);}bool grouped=false;
        for(std::size_t i=0;i<on.size() && !grouped;++i)for(std::size_t j=i+1;j<on.size();++j){tick();const auto direction=Cross(definitions[on[i]].second,definitions[on[j]].second);if(Dot(direction,direction)<1e-12)continue;auto ordered=edge;if(Dot(ordered.a,direction)>Dot(ordered.b,direction))std::swap(ordered.a,ordered.b);groups[{on[i],on[j]}].push_back(ordered);grouped=true;break;}if(!grouped)merged.push_back(edge);}
    for(auto& group:groups){tick();const auto direction=Unit(Cross(definitions[group.first.first].second,definitions[group.first.second].second));auto& intervals=group.second;
        std::sort(intervals.begin(),intervals.end(),[&](const auto& a,const auto& b){tick();return Dot(a.a,direction)<Dot(b.a,direction);});
        for(std::size_t i=0;i<intervals.size();){tick();auto edge=intervals[i++];while(i<intervals.size() && Dot(intervals[i].a,direction)<=Dot(edge.b,direction)+1e-8){tick();if(Dot(intervals[i].b,direction)>Dot(edge.b,direction))edge.b=intervals[i].b;++i;}merged.push_back(edge);}}
    return merged;
}
} // namespace RoiSparse
