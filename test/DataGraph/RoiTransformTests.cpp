#include "Data/Internal/RoiPreparedCandidate.h"
#include "Data/RoiService.h"
#include "Geometry/RoiEvaluator.h"
#include "RoiArchiveTestReader.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

namespace {
using P=std::array<double,3>;
using I=std::array<int,3>;
using M=std::array<double,16>;
using Set=std::map<I,std::uint32_t>;
void Check(bool b,const std::string& text){if(!b)throw std::runtime_error(text);}
P Map(const M& m,const P& p){P q{};for(int r=0;r<3;++r){q[r]=m[4*r+3];for(int a=0;a<3;++a)q[r]+=m[4*r+a]*p[a];}return q;}
// 独立 oracle：long double 伴随矩阵，与生产端的消元实现不同。
M Inverse(const M& m){
 const long double a=m[0],b=m[1],c=m[2],d=m[4],e=m[5],f=m[6],g=m[8],h=m[9],i=m[10];
 const long double det=a*(e*i-f*h)-b*(d*i-f*g)+c*(d*h-e*g);
 Check(det!=0,"oracle inverse singular");
 const long double v[9]={e*i-f*h,c*h-b*i,b*f-c*e,f*g-d*i,a*i-c*g,c*d-a*f,d*h-e*g,b*g-a*h,a*e-b*d};
 M result=roiIdentityMatrix;for(int r=0;r<3;++r){for(int k=0;k<3;++k)result[4*r+k]=double(v[3*r+k]/det);result[4*r+3]=-(result[4*r]*m[3]+result[4*r+1]*m[7]+result[4*r+2]*m[11]);}return result;
}
M Scale(double x,double y=1,double z=1){auto m=roiIdentityMatrix;m[0]=x;m[5]=y;m[10]=z;return m;}
M Translation(double x,double y=0,double z=0){auto m=roiIdentityMatrix;m[3]=x;m[7]=y;m[11]=z;return m;}
M Rotation(double angle){auto m=roiIdentityMatrix;m[0]=m[5]=std::cos(angle);m[1]=-std::sin(angle);m[4]=std::sin(angle);return m;}
M GridMatrix(const GridGeometry3D& g){M m=roiIdentityMatrix;for(int r=0;r<3;++r){m[r*4+3]=g.origin[r];for(int a=0;a<3;++a)m[r*4+a]=g.direction[r*3+a]*g.spacing[a];}return m;}
GridGeometry3D Grid(std::array<int,6> ext){GridGeometry3D g;g.extent=ext;g.spacing={1,1,1};for(int a=0;a<3;++a)g.dimensions[a]=ext[2*a+1]-ext[2*a]+1;return g;}
std::size_t Size(const GridGeometry3D& g){return std::size_t(g.dimensions[0])*g.dimensions[1]*g.dimensions[2];}
std::size_t Offset(const GridGeometry3D& g,const I& i){return std::size_t(i[0]-g.extent[0])+g.dimensions[0]*(std::size_t(i[1]-g.extent[2])+g.dimensions[1]*std::size_t(i[2]-g.extent[4]));}
bool Domain(const GridGeometry3D& g,const P& p,const std::vector<std::uint8_t>& validity={}){
 const auto s=Map(Inverse(GridMatrix(g)),p);I i{};
 for(int a=0;a<3;++a){if(!std::isfinite(s[a]) || s[a]<double(g.extent[2*a])-1e-9 || s[a]>double(g.extent[2*a+1])+1e-9)return false;const double n=std::floor(s[a]+.5);if(n<g.extent[2*a] || n>g.extent[2*a+1])return false;i[a]=int(n);}
 return validity.empty() || validity[Offset(g,i)]!=0;
}
template<class F>Set Scan(const GridGeometry3D& g,F value,const std::vector<std::uint8_t>& validity={}){
 Set result;const auto gm=GridMatrix(g);
 for(int z=g.extent[4];z<=g.extent[5];++z)for(int y=g.extent[2];y<=g.extent[3];++y)for(int x=g.extent[0];x<=g.extent[1];++x){I i{x,y,z};if(!validity.empty() && !validity[Offset(g,i)])continue;auto v=value(Map(gm,{double(x),double(y),double(z)}));if(v)result[i]=std::uint32_t(v);}
 return result;
}
std::string Text(const Set& s){std::string out="{";for(const auto& entry:s){const auto& i=entry.first;if(out.size()>1)out+=",";out+="("+std::to_string(i[0])+","+std::to_string(i[1])+","+std::to_string(i[2])+":"+std::to_string(entry.second)+")";}return out+"}";}
void Equal(const std::string& name,const Set& expected,const Set& actual){std::cout<<name<<"\texpected="<<Text(expected)<<"\tactual="<<Text(actual)<<"\t"<<(expected==actual?"PASS":"FAIL")<<'\n';Check(expected==actual,name+" set mismatch");}
void Passed(const std::string& name){std::cout<<name<<"\tPASS\n";}
struct Fixture {
 DataGraphStore store;RoiService service{store};GridGeometry3D grid;std::vector<std::uint8_t> validity;DataRevisionRef source;
 explicit Fixture(GridGeometry3D g=Grid({-4,12,-4,4,-4,4}),std::vector<std::uint8_t> mask={}):grid(g),validity(std::move(mask)),source(Add(grid,validity)){}
 DataRevisionRef Add(const GridGeometry3D& g,const std::vector<std::uint8_t>& mask={}){
  DataRevisionRef ref{store.CreateDataEntityId(),1};DataTransaction tx;DataBytes valid;
  if(!mask.empty())valid=std::make_shared<const std::vector<std::uint8_t>>(mask);
  tx.outputs={{ref.entityId,0,DataTypes::imageGrid3D,{},std::make_shared<const ImageGrid3DPayload>(g,ImageValueType::UInt8,1,std::make_shared<const std::vector<std::uint8_t>>(Size(g),1),valid)}};
  Check(store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"image creation");return ref;
 }
 RoiOperationRequest Request(const RoiDefinition& def,const M& m,bool raster,DataRevisionRef dst={}){
  RoiOperationRequest r;r.source=source;r.input=def;r.output=RoiOutputMode::CreateNew;RoiTransformParams t;t.sourceToTarget=m;t.rasterize=raster;
  t.geometryPolicy=RoiTransformGeometryPolicy::ReencodeRepresentableV1;t.domainPolicy=RoiTransformDomainPolicy::InverseMappedSourceV1;t.labelPolicy=RoiTransformLabelPolicy::PreserveSourceLabels;
  if(dst.entityId!=DataEntityId{})t.targetSource=dst;r.params=t;return r;
 }
 RoiOperationResult Run(const RoiOperationRequest& r){return RoiService::GetOperation(store.GetDataGraph(),r);}
 RoiDefinition Success(const RoiOperationRequest& r){auto a=Run(r);Check(a.error==RoiError::None && a.rois.size()==1,"transform failed: "+a.message);return a.rois[0].definition;}
 Set Actual(const RoiDefinition& d,const GridGeometry3D& g,const std::vector<std::uint8_t>& mask={}){
  if(d.nodes.size()==1 && d.nodes[0].primitive.voxels){Set s;for(const auto& r:d.nodes[0].primitive.voxels->GetRuns())for(std::int64_t x=r.first[0];x<=r.last;++x)s[{int(x),r.first[1],r.first[2]}]=r.label;return s;}
  const auto read=RoiEvaluator::GetPreview(store.GetDataGraph(),d);Check(read.error==RoiError::None && read.roi,"preview failed");const auto labels=RoiEvaluator::GetLabelQuery(read.roi);Check(labels!=nullptr,"label query failed");return Scan(g,[&](const P& p){const auto value=labels->GetLabel(p);Check((value!=0)==read.roi->GetContains(p),"label/bool membership mismatch");return value;},mask);
 }
 template<class F>RoiDefinition Paths(const std::string& name,const RoiDefinition& d,const M& m,F oracle,DataRevisionRef dst={},const GridGeometry3D* targetGrid=nullptr,const std::vector<std::uint8_t>& targetValidity={}){
  const auto& tg=targetGrid?*targetGrid:grid;const auto& targetMask=targetGrid?targetValidity:validity;const auto inv=Inverse(m);
  const auto expected=Scan(tg,[&](const P& p){const auto q=Map(inv,p);return Domain(grid,q,validity)?oracle(q):0;},targetMask);
  auto analytic=Success(Request(d,m,false,dst)),raster=Success(Request(d,m,true,dst));
  Equal(name+".analytic",expected,Actual(analytic,tg,targetMask));Equal(name+".resample",expected,Actual(raster,tg,targetMask));
  Equal(name+".paths",Actual(analytic,tg,targetMask),Actual(raster,tg,targetMask));return analytic;
 }
};
RoiDefinition Primitive(DataRevisionRef src,RoiPrimitive p){return {src,{{RoiNodeKind::Primitive,std::move(p)}}};}
RoiDefinition Voxels(DataRevisionRef src,std::vector<RoiVoxelRun> runs,std::vector<std::uint64_t> filter={}){RoiPrimitive p;p.shape=RoiShape::VoxelSet;p.voxels=std::make_shared<const RoiVoxelSet>(std::move(runs));p.labels=std::move(filter);return Primitive(src,p);}
RoiPrimitive Box(P centre,P half){RoiPrimitive p;p.shape=RoiShape::Box;for(int a=0;a<3;++a){p.localToSource[4*a+a]=half[a];p.localToSource[4*a+3]=centre[a];}return p;}
RoiPrimitive Cylinder(P centre={0,0,0},P axis={0,0,1},double r=1,double h=4){RoiPrimitive p;p.shape=RoiShape::Cylinder;p.origin=centre;p.normal=axis;p.radius=r;p.height=h;return p;}
bool InBox(const P& p,const P& c,const P& h){for(int a=0;a<3;++a)if(std::abs(p[a]-c[a])>h[a]+1e-12)return false;return true;}
bool InCylinder(const P& p,const RoiPrimitive& c){const auto len=std::hypot(c.normal[0],c.normal[1],c.normal[2]);P n{},v{};double z=0;for(int a=0;a<3;++a){n[a]=c.normal[a]/len;v[a]=p[a]-c.origin[a];z+=n[a]*v[a];}double radial=0;for(int a=0;a<3;++a)radial+=(v[a]-z*n[a])*(v[a]-z*n[a]);return std::abs(z)<=c.height*.5 && radial<=c.radius*c.radius;}
bool InBrush(const P& p,const RoiPrimitive& brush){
 for(std::size_t k=0;k<brush.path.size();++k){auto a=brush.path[k?k-1:0],b=brush.path[k];P q=p;if(brush.height>0){const auto inv=Inverse(brush.localToSource);a=Map(inv,a);b=Map(inv,b);q=Map(inv,p);if(q[2]<brush.depth[0] || q[2]>brush.depth[1])continue;}
  long double distance=0,dot=0,len=0;const int dims=brush.height>0?2:3;for(int j=0;j<dims;++j){dot+=(q[j]-a[j])*(b[j]-a[j]);len+=(b[j]-a[j])*(b[j]-a[j]);}const long double t=len?std::clamp(dot/len,0.L,1.L):0;
  for(int j=0;j<dims;++j){const long double v=q[j]-a[j]-t*(b[j]-a[j]);distance+=v*v;}if(distance<=brush.radius*brush.radius)return true;
 }return false;
}

void G01G02(){
 Fixture f(Grid({0,4,0,0,0,0}));auto d=Voxels(f.source,{{{1,0,0},1,7},{{2,0,0},2,9}});
 for(const auto& spec:std::vector<std::pair<double,Set>>{{2,{{{1,0,0},7},{{2,0,0},7},{{3,0,0},9},{{4,0,0},9}}},{1.5,{{{1,0,0},7},{{2,0,0},7},{{3,0,0},9}}},{.6,{{{1,0,0},9}}}}){
  const auto g=Grid({0,spec.first==2?8:spec.first==1.5?6:3,0,0,0,0});const auto target=f.Add(g);const auto name=spec.first==2?"G01":"G02."+std::to_string(spec.first);
  auto r=f.Request(d,Scale(spec.first),true,target);Equal(name+".preserve",spec.second,f.Actual(f.Success(r),g));
  std::get<RoiTransformParams>(r.params).labelPolicy=RoiTransformLabelPolicy::BinaryOne;auto expected=spec.second;for(auto& entry:expected)entry.second=1;Equal(name+".binary",expected,f.Actual(f.Success(r),g));
 }
}
void G03(){
 Fixture f(Grid({0,4,0,0,0,0}));auto d=Primitive(f.source,Box({-1,0,0},{1,1,1}));auto r=f.Request(d,Scale(-1),false);auto& t=std::get<RoiTransformParams>(r.params);t.domainPolicy=RoiTransformDomainPolicy::Legacy;t.geometryPolicy=RoiTransformGeometryPolicy::Legacy;
 Equal("G03.legacy-analytic",{{{0,0,0},1},{{1,0,0},1},{{2,0,0},1}},f.Actual(f.Success(r),f.grid));
 t.rasterize=true;Equal("G03.legacy-resample",{{{0,0,0},1}},f.Actual(f.Success(r),f.grid));
 f.Paths("G03.unified",d,Scale(-1),[](const P& q){return InBox(q,{-1,0,0},{1,1,1})?1:0;});
 Fixture s(Grid({-2,2,0,0,0,0}));auto v=Voxels(s.source,{{{-1,0,0},-1,7},{{1,0,0},1,9}});Equal("G03.label-mirror",{{{1,0,0},7},{{-1,0,0},9}},s.Actual(s.Success(s.Request(v,Scale(-1),true)),s.grid));
}
void G04G05(){
 Fixture f(Grid({-4,4,-4,4,-3,3}));const auto b=Box({0,0,0},{2,1,.8});auto c=Cylinder({0,0,0},{1,1,2},.9,3.5);RoiPrimitive brush;brush.shape=RoiShape::Brush;brush.path={{{-2,-1,0}},{{0,1,0}},{{2,0,1}}};brush.radius=.7;
 for(const double angle:{1.57079632679489661923,.52359877559829887308}){
  // 90°使用精确整数矩阵，避免 cos(pi/2) 近似使边界用例歧义。
  auto m=Rotation(angle);if(angle>1){m[0]=m[5]=0;m[1]=-1;m[4]=1;}
  const auto prefix=angle>1?"G04":"G05";
  f.Paths(std::string(prefix)+".box",Primitive(f.source,b),m,[&](const P& q){return InBox(q,{0,0,0},{2,1,.8})?1:0;});
  f.Paths(std::string(prefix)+".cylinder",Primitive(f.source,c),m,[&](const P& q){return InCylinder(q,c)?1:0;});
  f.Paths(std::string(prefix)+".brush",Primitive(f.source,brush),m,[&](const P& q){return InBrush(q,brush)?1:0;});
 }
 auto v=Voxels(f.source,{{{1,0,0},1,7},{{0,2,0},0,9}});auto m=roiIdentityMatrix;m[0]=m[5]=0;m[1]=-1;m[4]=1;
 Equal("G04.labels",{{{0,1,0},7},{{-2,0,0},9}},f.Actual(f.Success(f.Request(v,m,true)),f.grid));
}
void G06(){
 Fixture f(Grid({0,4,0,0,0,0}));auto d=Voxels(f.source,{{{1,0,0},1,7}});
 Equal("G06.integer",{{{2,0,0},7}},f.Actual(f.Success(f.Request(d,Translation(1),true)),f.grid));
 Equal("G06.half",{{{1,0,0},7}},f.Actual(f.Success(f.Request(d,Translation(.5),true)),f.grid));
 Fixture n(Grid({-3,1,0,0,0,0}));d=Voxels(n.source,{{{-1,0,0},-1,7}});Equal("G06.negative-tie",{{{-1,0,0},7}},n.Actual(n.Success(n.Request(d,Translation(.5),true)),n.grid));
}
void G07(){
 auto g=Grid({0,4,0,0,0,0});std::vector<std::uint8_t> mask(5,1);mask[1]=0;Fixture f(g,mask);auto box=Primitive(f.source,Box({-1,0,0},{3,1,1}));
 f.Paths("G07.box-hole",box,Translation(1),[](const P& p){return InBox(p,{-1,0,0},{3,1,1})?1:0;});
 f.Paths("G07.empty",box,Translation(100),[](const P& p){return InBox(p,{-1,0,0},{3,1,1})?1:0;});
 RoiPrimitive half;half.shape=RoiShape::HalfSpace;half.normal={1,0,0};half.origin={1,0,0};auto h=Primitive(f.source,half);
 f.Paths("G07.halfspace",h,Translation(-1),[](const P& p){return p[0]>=1?1:0;});
 RoiDefinition domain{f.source,{{RoiNodeKind::SourceDomain}}};f.Paths("G07.domain",domain,Translation(1),[](const P&){return 1;});
 h.nodes.insert(h.nodes.begin(),{RoiNodeKind::SourceDomain});h.nodes.push_back({RoiNodeKind::Difference,{},0,1});f.Paths("G07.difference",h,Translation(1),[](const P& p){return p[0]<1?1:0;});
 std::vector<std::uint8_t> targetMask(5,1);targetMask[2]=0;const auto target=f.Add(g,targetMask);f.Paths("G07.target-hole",box,Translation(1),[](const P& p){return InBox(p,{-1,0,0},{3,1,1})?1:0;},target,&g,targetMask);
}
void G08(){
 Fixture f(Grid({0,3,0,0,0,0}));auto d=Voxels(f.source,{{{1,0,0},1,7},{{2,0,0},2,9}},{9});Equal("G08.filter",{{{2,0,0},9}},f.Actual(f.Success(f.Request(d,roiIdentityMatrix,true)),f.grid));
 d.nodes[0].primitive.labels.clear();Equal("G08.all",{{{1,0,0},7},{{2,0,0},9}},f.Actual(f.Success(f.Request(d,roiIdentityMatrix,true)),f.grid));
 auto right=Voxels(f.source,{{{1,0,0},2,9}});d.nodes={d.nodes[0],right.nodes[0],{RoiNodeKind::Union,{},0,1}};
 Equal("G08.union-left",{{{1,0,0},7},{{2,0,0},9}},f.Actual(f.Success(f.Request(d,roiIdentityMatrix,true)),f.grid));
 std::swap(d.nodes[2].left,d.nodes[2].right);Equal("G08.union-right",{{{1,0,0},9},{{2,0,0},9}},f.Actual(f.Success(f.Request(d,roiIdentityMatrix,true)),f.grid));
 d.nodes[2]={RoiNodeKind::Intersection,{},0,1};Equal("G08.intersection",{{{1,0,0},7},{{2,0,0},9}},f.Actual(f.Success(f.Request(d,roiIdentityMatrix,true)),f.grid));
 d.nodes[2].kind=RoiNodeKind::Difference;Equal("G08.difference",{},f.Actual(f.Success(f.Request(d,roiIdentityMatrix,true)),f.grid));
}
void G09(){
 Fixture f(Grid({0,3,0,0,0,0}));auto d=Voxels(f.source,{{{1,0,0},1,UINT32_MAX}});Equal("G09.max32",{{{1,0,0},UINT32_MAX}},f.Actual(f.Success(f.Request(d,roiIdentityMatrix,true)),f.grid));
 DataRevisionRef labels{f.store.CreateDataEntityId(),1};auto values=std::make_shared<const std::vector<std::uint64_t>>(std::vector<std::uint64_t>{0,UINT64_C(0x100000000),9,0});DataTransaction tx;
 tx.outputs={{labels.entityId,0,DataTypes::labelMap3D,{},std::make_shared<const LabelMap3DPayload>(f.grid,values)}};Check(f.store.SetDataCommit(tx).status==DataCommitStatus::Succeeded,"wide mask");RoiPrimitive p;p.shape=RoiShape::MaskReference;p.mask=labels;d=Primitive(f.source,p);
 auto r=f.Request(d,roiIdentityMatrix,true);const auto before=f.store.GetDataGraph().commitId;auto bad=f.service.SetOperation(r);Check(bad.error==RoiError::UnsupportedRoi && bad.rois.empty() && before==f.store.GetDataGraph().commitId,"overflow published");Passed("G09.overflow-atomic");
 std::get<RoiTransformParams>(r.params).labelPolicy=RoiTransformLabelPolicy::BinaryOne;Equal("G09.binary64",{{{1,0,0},1},{{2,0,0},1}},f.Actual(f.Success(r),f.grid));
 d.nodes[0].primitive.labels={9};Equal("G09.filtered64",{{{2,0,0},9}},f.Actual(f.Success(f.Request(d,roiIdentityMatrix,true)),f.grid));
 Equal("G09.unsampled64",{},f.Actual(f.Success(f.Request(Primitive(f.source,p),Translation(100),true)),f.grid));
 r=f.Request(d,roiIdentityMatrix,true);std::get<RoiTransformParams>(r.params).labelPolicy=static_cast<RoiTransformLabelPolicy>(255);Check(f.Run(r).error==RoiError::InvalidRequest,"invalid label policy");
 r=f.Request(d,roiIdentityMatrix,true);std::get<RoiTransformParams>(r.params).domainPolicy=static_cast<RoiTransformDomainPolicy>(255);Check(f.Run(r).error==RoiError::InvalidRequest,"invalid domain policy");
 r=f.Request(d,roiIdentityMatrix,true);std::get<RoiTransformParams>(r.params).geometryPolicy=static_cast<RoiTransformGeometryPolicy>(255);Check(f.Run(r).error==RoiError::InvalidRequest,"invalid geometry policy");
 for(double value:{0.,std::numeric_limits<double>::infinity(),std::numeric_limits<double>::quiet_NaN()}){r=f.Request(d,Scale(value),true);Check(f.Run(r).error==RoiError::InvalidGeometry,"bad affine accepted");}Passed("G09.invalid-policies-matrices");
}
void G10(){
 Fixture f(Grid({-7,7,-5,5,-7,7}));auto c=Cylinder();auto d=Primitive(f.source,c);auto analytic=f.Paths("G10.diagonal",d,Scale(2,1,3),[&](const P& p){return InCylinder(p,c)?1:0;});Check(analytic.nodes[0].primitive.shape==RoiShape::EllipticCylinder,"cylinder identity");
 c=Cylinder({.2,-.3,.1},{1,2,3},1.1,3.7);auto m=Scale(-1.4,.8,1.7);m[1]=.35;m[6]=.2;m[3]=.4;f.Paths("G10.oblique-shear-mirror",Primitive(f.source,c),m,[&](const P& p){return InCylinder(p,c)?1:0;});
 auto r=f.Request(d,Scale(2,1,3),false);std::get<RoiTransformParams>(r.params).geometryPolicy=RoiTransformGeometryPolicy::Legacy;Check(f.Run(r).error==RoiError::UnsupportedRoi,"legacy cylinder changed");Passed("G10.legacy-rejection");
}
void G11(){
 Fixture f(Grid({-5,5,-5,5,-7,7}));auto c=Cylinder();c.shape=RoiShape::Cone;auto d=Primitive(f.source,c);
 const auto oracle=[](const P& p){return std::abs(p[2])<=2 && std::hypot(p[0],p[1])<=.5-p[2]/4?1:0;};
 auto a=f.Paths("G11.circular",d,Scale(2,2,3),oracle);Check(a.nodes[0].primitive.shape==RoiShape::Cone,"cone shape changed");f.Paths("G11.mirrored",d,Scale(2,2,-3),oracle);
 auto r=f.Request(d,Scale(2,1,3),false);const auto bad=f.Run(r);Check(bad.error==RoiError::UnsupportedRoi && bad.message.find("ConeRequiresResampling")!=std::string::npos,"general cone accepted analytically");
 std::get<RoiTransformParams>(r.params).rasterize=true;Equal("G11.elliptic-resample",Scan(f.grid,[&](const P& p){auto q=Map(Inverse(Scale(2,1,3)),p);return Domain(f.grid,q)?oracle(q):0;}),f.Actual(f.Success(r),f.grid));Passed("G11.explicit-authorization");
}
void G12(){
 Fixture f(Grid({-2,22,-3,3,-3,3}));RoiPrimitive p;p.shape=RoiShape::Brush;p.radius=1;p.path={{{0,0,0}},{{10,0,0}}};
 auto d=f.Paths("G12.continuous",Primitive(f.source,p),Scale(2),[&](const P& q){return InBrush(q,p)?1:0;});auto read=RoiEvaluator::GetPreview(f.store.GetDataGraph(),d);Check(read.roi->GetContains({10,0,0}) && read.roi->GetContains({10.25,.2,0}),"brush lost continuous middle");
 for(const auto& path:std::vector<std::vector<P>>{{{{1,0,0}}},{{{1,0,0}},{{1,0,0}}},{{{0,0,0}},{{2,1,0}},{{3,0,1}}}}){p.path=path;auto m=Scale(1.3,.8,1.1);m[1]=.27;f.Paths("G12.path"+std::to_string(path.size()),Primitive(f.source,p),m,[&](const P& q){return InBrush(q,p)?1:0;});}
 p.path={{{0,0,9}},{{5,0,-9}},{{5,0,7}}};p.height=1;p.depth={-1,1};auto m=Scale(2,1,1);m[1]=.2;
 f.Paths("G12.planar",Primitive(f.source,p),m,[&](const P& q){return InBrush(q,p)?1:0;});Passed("G12.continuous-nongrid");
}
void G13G14(){
 Fixture f(Grid({0,4,0,0,0,0}));RoiDefinition empty{f.source,{{RoiNodeKind::Empty}}};auto a=f.Paths("G13.empty",empty,Scale(2),[](const P&){return 0;});Check(a.nodes.back().kind==RoiNodeKind::Empty,"empty changed to domain");
 auto d=Voxels(f.source,{});Equal("G13.empty-voxels",{},f.Actual(f.Success(f.Request(d,roiIdentityMatrix,true)),f.grid));Check(f.Run(f.Request(d,roiIdentityMatrix,false)).error==RoiError::UnsupportedRoi,"empty voxels silently analytic");Check(f.Run(f.Request({f.source,{}},roiIdentityMatrix,true)).error!=RoiError::None,"illegal zero nodes accepted");
 d=Voxels(f.source,{{{1,0,0},1,7}});Equal("G14.integer",{{{2,0,0},7}},f.Actual(f.Success(f.Request(d,Translation(1),true)),f.grid));
 Equal("G14.enlarge",{{{1,0,0},7},{{2,0,0},7}},f.Actual(f.Success(f.Request(d,Scale(2),true)),f.grid));Equal("G14.disappear",{},f.Actual(f.Success(f.Request(d,Scale(.4),true)),f.grid));
}
void G15(){
 auto g=Grid({-2,2,-2,2,-1,1});g.spacing={.5,2,1.5};g.origin={10,-5,3};g.direction={0,-1,0,1,0,0,0,0,1};Fixture f(g);auto targetGrid=Grid({-4,4,-4,4,-2,2});targetGrid.spacing={1,.5,2};targetGrid.origin={10,-5,3};const auto dst=f.Add(targetGrid);
 const auto box=Box({10,-5,3},{2,1,.7});f.Paths("G15.physical",Primitive(f.source,box),Translation(.5),[&](const P& q){return InBox(q,{10,-5,3},{2,1,.7})?1:0;},dst,&targetGrid);
 RoiRequest create;create.definition=Primitive(f.source,box);create.metadata.name="target";auto made=f.service.SetRoi(create);Check(made.roi.has_value(),"create update fixture");auto r=f.Request(create.definition,Translation(.5),false,dst);r.target=made.roi->revision;r.input.reset();r.output=RoiOutputMode::UpdateTarget;Check(f.service.SetOperation(r).error==RoiError::SourceMismatch,"cross-source update accepted");
 std::get<RoiTransformParams>(r.params).targetSource.reset();auto update=f.service.SetOperation(r);Check(update.error==RoiError::None && update.rois[0].revision.entityId==made.roi->revision.entityId && update.rois[0].revision.generation==made.roi->revision.generation+1,"update identity changed");Passed("G15.update-identity");
}
void G16(){
 Fixture f(Grid({0,6,0,0,0,0}));auto b=Primitive(f.source,Box({0,0,0},{1,1,1}));auto a=f.Success(f.Request(b,Translation(1),false)),c=f.Success(f.Request(b,Translation(4),false));
 RoiDefinition united{f.source,{a.nodes[0],c.nodes[0],{RoiNodeKind::Union,{},0,1}}};Equal("G16.local-union",{{{1,0,0},1},{{2,0,0},1},{{4,0,0},1},{{5,0,0},1}},f.Actual(united,f.grid));
 auto moved=f.Success(f.Request(a,Translation(-1),false));Equal("G16.sequential",{{{0,0,0},1},{{1,0,0},1}},f.Actual(moved,f.grid));
 RoiRequest create;create.definition=united;create.metadata.name="domains";auto made=f.service.SetRoi(create);Check(made.roi.has_value(),"domain publication");auto archive=RoiService::GetArchiveReader(f.store.GetDataGraph(),{{made.roi->revision,"ct"}});Check(archive.reader && archive.reader->GetMetadata().schemaVersion==roiDomainArchiveSchemaVersion,"domain archive version");
 Fixture other(f.grid);auto restored=other.service.LoadArchiveReader(*archive.reader,{{"ct",other.source}});Check(restored.error==RoiError::None && restored.rois.size()==1,"domain archive restore");Equal("G16.archive",f.Actual(united,f.grid),other.Actual(restored.rois[0].definition,other.grid));Check(restored.rois[0].definition.nodes[0].domainConstraints[0].contentDigest==a.nodes[0].domainConstraints[0].contentDigest,"domain digest changed");
 RoiArchiveTestReader bad(archive.reader);bad.metadata.schemaVersion=5;for(auto& item:bad.metadata.rois)item.schemaVersion=5;Check(other.service.LoadArchiveReader(bad,{{"ct",other.source}}).error!=RoiError::None,"v5 silently accepted domains");
 bad=RoiArchiveTestReader(archive.reader);bad.metadata.rois[0].nodes[0].domainConstraints[0].sourceToIndex[3]+=.2;Check(other.service.LoadArchiveReader(bad,{{"ct",other.source}}).error!=RoiError::None,"domain digest tampering accepted");
 auto r=f.Request(b,roiIdentityMatrix,false);auto prepared=f.Run(r);const auto signature=FeatureInternal::ComputeRoiPreparedSignature(r,prepared);for(int which=0;which<3;++which){auto changed=r;auto& t=std::get<RoiTransformParams>(changed.params);if(which==0)t.labelPolicy=RoiTransformLabelPolicy::BinaryOne;if(which==1)t.geometryPolicy=RoiTransformGeometryPolicy::Legacy;if(which==2)t.domainPolicy=RoiTransformDomainPolicy::Legacy;Check(f.service.SetOperationCommit(changed,prepared,signature).error==RoiError::InvalidRequest,"prepared policy mismatch accepted");}
 auto read=RoiEvaluator::GetPreview(f.store.GetDataGraph(),united);Check(read.roi->GetClipPlanes().error==RoiError::UnsupportedRoi && std::isnan(read.roi->GetBoundaryDistance({1,0,0})),"domain plane shortcut bypassed gate");Passed("G16.archive-hash-prepared-planes");
 // 新读旧：使用真实 v5 导出，另用兼容表示的 v4/v3 Empty 数据验证版本门。
 RoiRequest old;old.metadata.name="old labels";old.definition=Voxels(f.source,{{{1,0,0},1,7},{{2,0,0},2,9}});auto oldRoi=f.service.SetRoi(old);Check(oldRoi.roi.has_value(),"old source");
 auto v5=RoiService::GetArchiveReader(f.store.GetDataGraph(),{{oldRoi.roi->revision,"ct"}});Check(v5.reader && v5.reader->GetMetadata().schemaVersion==5,"legacy writer changed version");
 auto imported=other.service.LoadArchiveReader(*v5.reader,{{"ct",other.source}});Check(imported.error==RoiError::None,"new reader rejected v5");Equal("G16.v5-labels",{{{1,0,0},7},{{2,0,0},9}},other.Actual(imported.rois[0].definition,other.grid));
 // 空约束也是 v6 的合法值。升级元数据不能凭空改变 label 或节点。
 RoiArchiveTestReader upgraded(v5.reader);upgraded.metadata.schemaVersion=6;upgraded.metadata.rois[0].schemaVersion=6;
 auto reread=other.service.LoadArchiveReader(upgraded,{{"ct",other.source}});Check(reread.error==RoiError::None,"v5 to v6 reread");Equal("G16.v5-v6-labels",{{{1,0,0},7},{{2,0,0},9}},other.Actual(reread.rois[0].definition,other.grid));
 // 实际 v6 写出：将旧标签叶与有域的解析叶组合；Difference 的右空分支不改变标签。
 auto candidate=imported.rois[0].definition;auto gate=other.Success(other.Request(Primitive(other.source,Box({-3,0,0},{.1,1,1})),roiIdentityMatrix,false));candidate.nodes.push_back(gate.nodes[0]);candidate.nodes.push_back({RoiNodeKind::Difference,{},0,1});
 RoiRequest publish;publish.metadata.name="v5 carried through v6";publish.definition=candidate;auto carried=other.service.SetRoi(publish);Check(carried.roi.has_value(),"carry publication");auto v6=RoiService::GetArchiveReader(other.store.GetDataGraph(),{{carried.roi->revision,"ct"}});Check(v6.reader && v6.reader->GetMetadata().schemaVersion==6,"carry v6 writer");
 Fixture third(f.grid);auto end=third.service.LoadArchiveReader(*v6.reader,{{"ct",third.source}});Check(end.error==RoiError::None,"carry v6 reader");Equal("G16.v5-v6-real-writer",{{{1,0,0},7},{{2,0,0},9}},third.Actual(end.rois[0].definition,third.grid));Check(end.rois[0].definition.nodes[1].domainConstraints[0].contentDigest==gate.nodes[0].domainConstraints[0].contentDigest,"carry local domain lost");
 RoiRequest empty;empty.metadata.name="legacy empty";empty.definition={f.source,{{RoiNodeKind::Empty}}};auto e=f.service.SetRoi(empty);auto ea=RoiService::GetArchiveReader(f.store.GetDataGraph(),{{e.roi->revision,"ct"}});
 for(std::uint32_t version:{3u,4u}){RoiArchiveTestReader legacy(ea.reader);legacy.metadata.schemaVersion=version;legacy.metadata.rois[0].schemaVersion=version;Check(other.service.LoadArchiveReader(legacy,{{"ct",other.source}}).error==RoiError::None,"new reader rejected legacy archive");}Passed("G16.new-reader-v3-v4-v5-v6");
}
void G17(){
 Fixture f(Grid({-2,2,0,0,0,0}));RoiDefinition d{f.source,{{RoiNodeKind::SourceDomain}}};auto a=f.Success(f.Request(d,Scale(-1),false));const auto read=RoiEvaluator::GetPreview(f.store.GetDataGraph(),a);
 f.Paths("G17.mirror-centres",d,Scale(-1),[](const P&){return 1;});
 for(const double x:{-2.-2e-9,-2.-.5e-9,-2.,2.,2.+.5e-9,2.+2e-9})Check(read.roi->GetContains({x,0,0})==(x>=-2.-1e-9 && x<=2.+1e-9),"extent tolerance changed");
 auto v=Voxels(f.source,{{{-1,0,0},-1,7}});const auto query=RoiEvaluator::GetLabelQuery(RoiEvaluator::GetPreview(f.store.GetDataGraph(),v).roi);
 for(double x:{-1.5,std::nextafter(-1.5,-INFINITY),std::nextafter(-1.5,INFINITY)}){const auto expected=std::floor(x+.5)==-1?7:0;Check(query->GetLabel({x,0,0})==expected,"negative half tie changed");}
 RoiPrimitive h;h.shape=RoiShape::HalfSpace;h.normal={1,0,0};auto closed=RoiEvaluator::GetPreview(f.store.GetDataGraph(),Primitive(f.source,h));h.boundaryPolicy=RoiBoundaryPolicy::CropV1;auto crop=RoiEvaluator::GetPreview(f.store.GetDataGraph(),Primitive(f.source,h));Check(closed.roi->GetContains({0,0,0}) && !crop.roi->GetContains({0,0,0}),"Closed/Crop changed");Passed("G17.tolerance-tie-boundary");
 auto ill=roiIdentityMatrix;ill[0]=ill[1]=ill[4]=1;ill[5]=1+1e-13;Check(f.Run(f.Request(d,ill,true)).error==RoiError::InvalidGeometry,"numerically singular matrix accepted");Passed("G17.scaled-pivot-policy");
}
void G18(){
 // 两个原记录共有的算法定义部分：Threshold 后 label=1，X +0.55，CreateNew。
 // UI 面板和包内私有 runner 的端到端重放按授权后置。
 Fixture f(Grid({0,5,0,0,0,0}));auto d=Voxels(f.source,{{{1,0,0},3,1}});
 for(const std::string name:{"transform-local","result-operations"}){
  auto r=f.Request(d,Translation(.55),true);r.output=RoiOutputMode::CreateNew;
  auto preview=f.Run(r);Check(preview.error==RoiError::None,"repro preview");auto committed=f.service.SetOperationCommit(r,preview,FeatureInternal::ComputeRoiPreparedSignature(r,preview));Check(committed.error==RoiError::None && committed.rois.size()==1,"repro commit");
  Equal("G18."+name+".definition",{{{2,0,0},1},{{3,0,0},1},{{4,0,0},1}},f.Actual(committed.rois[0].definition,f.grid));
  auto read=RoiEvaluator::GetRoi(f.store.GetDataGraph(),committed.rois[0].revision,f.source);Check(read.error==RoiError::None,"repro read");auto archive=RoiService::GetArchiveReader(f.store.GetDataGraph(),{{committed.rois[0].revision,"ct"}});Check(archive.reader!=nullptr,"repro archive");Fixture other(f.grid);auto saved=other.service.LoadArchiveReader(*archive.reader,{{"ct",other.source}});Check(saved.error==RoiError::None,"repro restore");Equal("G18."+name+".saved",f.Actual(committed.rois[0].definition,f.grid),other.Actual(saved.rois[0].definition,other.grid));
 }Passed("G18.UI-deferred-definition-only");
}
void SliceEllipsePersistenceAndTransform()
{
    Fixture source;
    RoiPrimitive circle;
    circle.shape=RoiShape::EllipticCylinder;
    circle.localToSource=Scale(1.5,1.5);
    circle.height=1.;
    circle.radius=1.5;
    auto ellipse=circle;
    ellipse.localToSource[5]=.75;
    ellipse.radius=0.;

    std::vector<RoiArchiveSelection> selection;
    for(const auto& primitive:{circle,ellipse}){
        RoiRequest create;
        create.definition=Primitive(source.source,primitive);
        create.metadata.name=primitive.radius>0.?"slice circle":"slice ellipse";
        const auto saved=source.service.SetRoi(create);
        Check(saved.error==RoiError::None && saved.roi.has_value(),"slice ellipse publication failed");
        const auto read=RoiEvaluator::GetRoi(source.store.GetDataGraph(),saved.roi->revision,source.source);
        Check(read.error==RoiError::None && read.roi,"saved slice ellipse read failed");
        const auto& stored=read.roi->GetDefinition().nodes.front().primitive;
        Check(stored.height==primitive.height && stored.radius==primitive.radius,
            "formal slice ellipse lost its markers");
        selection.push_back({saved.roi->revision,"ct"});
    }
    const auto archive=RoiService::GetArchiveReader(source.store.GetDataGraph(),selection);
    Check(archive.error==RoiError::None && archive.reader,"slice ellipse archive failed");
    Fixture target(source.grid);
    const auto restored=target.service.LoadArchiveReader(*archive.reader,{{"ct",target.source}});
    Check(restored.error==RoiError::None && restored.rois.size()==2,"slice ellipse archive restore failed");
    for(const auto& roi:restored.rois){
        const bool restoredCircle=roi.metadata.name=="slice circle";
        Check(restoredCircle || roi.metadata.name=="slice ellipse","unexpected restored shape");
        const auto& original=restoredCircle?circle:ellipse;
        const auto& stored=roi.definition.nodes.front().primitive;
        Check(roi.definition.source==target.source && stored.shape==RoiShape::EllipticCylinder
            && stored.height==original.height && stored.radius==original.radius
            && stored.depth==original.depth && stored.localToSource==original.localToSource,
            "archive round-trip changed slice markers or geometry");
        Equal("slice archive "+roi.metadata.name,source.Actual(Primitive(source.source,original),source.grid),
            target.Actual(roi.definition,target.grid));
    }

    // Equal column lengths with a nonzero dot product must also lose the circle constraint.
    auto shear=roiIdentityMatrix;
    shear[1]=.6;
    shear[5]=.8;
    const auto checkTransform=[&](const M& matrix,double expectedRadius){
        const auto request=source.Request(Primitive(source.source,circle),matrix,false);
        const auto result=source.service.SetOperation(request);
        Check(result.error==RoiError::None && result.rois.size()==1,"slice circle transform failed");
        const auto& primitive=result.rois.front().definition.nodes.front().primitive;
        Check(primitive.shape==RoiShape::EllipticCylinder && primitive.height==circle.height
            && primitive.radius==expectedRadius && primitive.depth==circle.depth,
            "affine transform wrote incorrect slice circle markers");
        const auto expected=matrix[0]*circle.localToSource[0];
        Check(primitive.localToSource[0]==expected && primitive.localToSource[1]==matrix[1]*circle.localToSource[5],
            "affine transform lost the analytic frame");
    };
    checkTransform(Scale(2.,2.,2.),3.);
    checkTransform(Scale(1.,1.,2.),1.5);
    checkTransform(Scale(2.,1.,2.),0.);
    checkTransform(shear,0.);

    auto spatial=circle;
    spatial.height=0.;
    spatial.radius=0.;
    auto preview=RoiEvaluator::GetPreview(source.store.GetDataGraph(),Primitive(source.source,spatial));
    Check(preview.error==RoiError::None && preview.roi,"legacy 3D elliptic cylinder was rejected");
    const auto before=source.store.GetDataGraph().commitId;
    for(const auto& markers:{std::array<double,2>{0.,1.5},std::array<double,2>{-1.,0.},
        std::array<double,2>{1.,-1.},std::array<double,2>{1.,std::numeric_limits<double>::infinity()}}){
        spatial.height=markers[0];
        spatial.radius=markers[1];
        RoiRequest invalid;
        invalid.definition=Primitive(source.source,spatial);
        invalid.metadata.name="invalid slice markers";
        Check(source.service.SetRoi(invalid).error==RoiError::InvalidGeometry
            && source.store.GetDataGraph().commitId==before,"invalid slice ellipse markers were published");
    }
    auto unequal=circle;
    unequal.localToSource[5]=.75;
    auto skewed=circle;
    skewed.localToSource[1]=.9;
    skewed.localToSource[5]=1.2; // Still 1.5 mm long, but no longer orthogonal.
    auto wrongRadius=circle;
    wrongRadius.radius=1.25;
    const std::pair<RoiPrimitive,const char*> invalidCircles[]{
        {unequal,"unequal circle semiaxes"},{skewed,"skewed circle semiaxes"},
        {wrongRadius,"circle radius differs from frame"}};
    for(const auto& invalid:invalidCircles){
        RoiRequest request;
        request.definition=Primitive(source.source,invalid.first);
        request.metadata.name=invalid.second;
        Check(source.service.SetRoi(request).error==RoiError::InvalidGeometry
            && source.store.GetDataGraph().commitId==before,invalid.second);
    }
    unequal.height=0.;
    unequal.radius=0.;
    preview=RoiEvaluator::GetPreview(source.store.GetDataGraph(),Primitive(source.source,unequal));
    Check(preview.error==RoiError::None && preview.roi,"legitimate spatial ellipse with unequal semiaxes was rejected");
    Passed("slice-ellipse.persistence-transform");
}
}
int RunRoiTransformTests(){try{G01G02();G03();G04G05();G06();G07();G08();G09();G10();G11();G12();G13G14();G15();G16();G17();G18();Passed("G01-G18.algorithm-api");SliceEllipsePersistenceAndTransform();return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
