#include "Geometry/RoiEvaluator.h"
#include "../Data/Support/RoiGridRoundTrip.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>
#include <tuple>
#include <cstring>
#include <sstream>
#include <locale>


namespace {
using Point = std::array<double, 3>;
using Matrix = std::array<double, 16>;
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
thread_local std::size_t maskRunChunks=0,maskFullChunks=0,maskFallbackChunks=0,maskScanQueries=0;
#endif

template<std::size_t N> bool GetFinite(const std::array<double, N>& values) noexcept
{
    return std::all_of(values.begin(), values.end(), [](double v) { return std::isfinite(v); });
}

double Dot(const Point& a, const Point& b) noexcept
{
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}

bool GetSliceCircleValid(const RoiPrimitive& primitive) noexcept
{
    const auto& frame=primitive.localToSource;
    Point x{frame[0],frame[4],frame[8]},y{frame[1],frame[5],frame[9]};
    const auto rx=std::hypot(x[0],x[1],x[2]),ry=std::hypot(y[0],y[1],y[2]);
    const double radius=primitive.radius;
    constexpr double tolerance=1e-9;
    if(!std::isfinite(rx) || !std::isfinite(ry) || rx<=0. || ry<=0.
        || std::abs(rx-ry)>tolerance*std::max(rx,ry)
        || std::abs(rx-radius)>tolerance*std::max(rx,radius)
        || std::abs(ry-radius)>tolerance*std::max(ry,radius))
        return false;
    for(int i=0;i<3;++i){x[i]/=rx;y[i]/=ry;}
    return std::abs(Dot(x,y))<=tolerance;
}

Point GetEdgeIntersection(const Point& a,const Point& b,double distanceA,double distanceB) noexcept {
    // 共享边始终按同一端点顺序插值，使相邻三角形的交点可精确复用，不做近似焊接。
    if (distanceA==0.) return a;
    if (distanceB==0.) return b;
    const bool reverse=b<a;const auto& first=reverse?b:a;const auto& second=reverse?a:b;
    const double from=reverse?distanceB:distanceA,to=reverse?distanceA:distanceB,t=from/(from-to);
    return {first[0]+(second[0]-first[0])*t,first[1]+(second[1]-first[1])*t,first[2]+(second[2]-first[2])*t};
}

bool GetProjectiveValid(const Matrix& matrix) noexcept
{
    if(!GetFinite(matrix))return false;
    double rows[4][4]{},scales[4]{};
    for(int r=0;r<4;++r){for(int c=0;c<4;++c){rows[r][c]=matrix[r*4+c];scales[r]=std::max(scales[r],std::abs(rows[r][c]));}if(scales[r]==0)return false;}
    for(int c=0;c<4;++c){int pivot=c;for(int r=c+1;r<4;++r)if(std::abs(rows[r][c])/scales[r]>std::abs(rows[pivot][c])/scales[pivot])pivot=r;if(std::abs(rows[pivot][c])/scales[pivot]<=1e-12)return false;
        if(pivot!=c){for(int k=0;k<4;++k)std::swap(rows[pivot][k],rows[c][k]);std::swap(scales[pivot],scales[c]);}
        for(int r=c+1;r<4;++r){const double factor=rows[r][c]/rows[c][c];for(int k=c+1;k<4;++k)rows[r][k]-=factor*rows[c][k];}}
    return true;
}
bool GetRingValid(const std::vector<std::array<double,2>>& ring) noexcept
{
    if(ring.size()<3)return false;
    for(const auto& point:ring)if(!GetFinite(point))return false;
    std::size_t second=1;while(second<ring.size() && ring[second]==ring[0])++second;if(second==ring.size())return false;
    const double x=ring[second][0]-ring[0][0],y=ring[second][1]-ring[0][1];
    for(const auto& point:ring)if(x*(point[1]-ring[0][1])-y*(point[0]-ring[0][0])!=0)return true;
    return false;
}

Point Transform(const Matrix& m, const Point& p) noexcept
{
    return { m[0]*p[0]+m[1]*p[1]+m[2]*p[2]+m[3],
        m[4]*p[0]+m[5]*p[1]+m[6]*p[2]+m[7],
        m[8]*p[0]+m[9]*p[1]+m[10]*p[2]+m[11] };
}

bool Invert(const Matrix& source, Matrix& inverse) noexcept
{
    if (!GetFinite(source) || source[12] != 0 || source[13] != 0
        || source[14] != 0 || source[15] != 1) return false;
    // 带尺度选主元，拒绝不可可靠求逆的矩阵，避免近平行轴放大数值误差。
    double rows[3][6]{};
    double scales[3]{};
    for (int r=0; r<3; ++r) {
        for (int c=0; c<3; ++c) {
            rows[r][c]=source[r*4+c];
            scales[r]=std::max(scales[r], std::abs(rows[r][c]));
        }
        if (scales[r] == 0) return false;
        rows[r][r+3]=1;
    }
    for (int c=0; c<3; ++c) {
        int pivot=c;
        for (int r=c+1; r<3; ++r)
            if (std::abs(rows[r][c])/scales[r] > std::abs(rows[pivot][c])/scales[pivot]) pivot=r;
        if (std::abs(rows[pivot][c])/scales[pivot] <= 1e-12) return false;
        if (pivot != c) {
            for (int j=0;j<6;++j) std::swap(rows[c][j],rows[pivot][j]);
            std::swap(scales[c],scales[pivot]);
        }
        const double divisor=rows[c][c];
        for (int j=0;j<6;++j) rows[c][j]/=divisor;
        for (int r=0;r<3;++r) if (r!=c) {
            const double factor=rows[r][c];
            for (int j=0;j<6;++j) rows[r][j]-=factor*rows[c][j];
        }
    }
    inverse=roiIdentityMatrix;
    for (int r=0;r<3;++r) {
        for (int c=0;c<3;++c) inverse[r*4+c]=rows[r][c+3];
        inverse[r*4+3]=-(inverse[r*4]*source[3]+inverse[r*4+1]*source[7]+inverse[r*4+2]*source[11]);
    }
    return GetFinite(inverse);
}

Matrix GetIndexMatrix(const GridGeometry3D& grid) noexcept
{
    Matrix matrix=roiIdentityMatrix;
    for (int r=0;r<3;++r) {
        for (int c=0;c<3;++c) matrix[r*4+c]=grid.direction[r*3+c]*grid.spacing[c];
        matrix[r*4+3]=grid.origin[r];
    }
    return matrix;
}

bool GetSameGrid(const GridGeometry3D& a, const GridGeometry3D& b) noexcept
{
    return a.extent==b.extent && a.dimensions==b.dimensions && a.spacing==b.spacing
        && a.origin==b.origin && a.direction==b.direction && a.coordinateFrame==b.coordinateFrame;
}

bool GetPrimitiveDefault(const RoiPrimitive& p) noexcept
{
    return p.shape==RoiShape::Box && p.localToSource==roiIdentityMatrix
        && p.origin==Point{0,0,0} && p.normal==Point{0,0,1} && !p.mask
        && p.boundaryPolicy==RoiBoundaryPolicy::Closed && p.radius==0 && p.height==0
        && p.contours.empty() && p.path.empty() && !p.voxels && p.labels.empty() && !p.roundedRectangle
        && p.depth==std::array<double,2>{-0.5,0.5}
        && p.sourceToView==roiIdentityMatrix && p.viewToClip==roiIdentityMatrix;
}

const GridGeometry3D* GetMaskGrid(const DataSnapshot& data) noexcept
{
    if (!data) return nullptr;
    if (const auto* mask=dynamic_cast<const BinaryMask3DPayload*>(data->payload.get())) return &mask->GetGeometry();
    if (const auto* labels=dynamic_cast<const LabelMap3DPayload*>(data->payload.get())) return &labels->GetGeometry();
    return nullptr;
}

std::uint64_t GetMaskValue(const DataSnapshot& data, std::size_t index) noexcept
{
    if (const auto* mask=dynamic_cast<const BinaryMask3DPayload*>(data->payload.get()))
        return (*mask->GetValues())[index];
    const auto* labels=dynamic_cast<const LabelMap3DPayload*>(data->payload.get());
    return labels ? std::visit([index](const auto& values) { return static_cast<std::uint64_t>((*values)[index]); },labels->GetValues()):0;
}

bool GetSelectedLabel(std::uint64_t value,const std::vector<std::uint64_t>& labels) noexcept
{
    return value && (labels.empty() || std::find(labels.begin(),labels.end(),value)!=labels.end());
}

bool GetDomainContains(const RoiDomainConstraint& domain,const Point& p) noexcept
{
    const auto index=Transform(domain.sourceToIndex,p);
    if(!GetFinite(index))return false;
    std::size_t offset=0,stride=1;
    for(int a=0;a<3;++a){
        if(index[a]<double(domain.extent[a*2])-1e-9 || index[a]>double(domain.extent[a*2+1])+1e-9)return false;
        const auto nearest=std::floor(index[a]+.5);
        if(nearest<domain.extent[a*2] || nearest>domain.extent[a*2+1])return false;
        offset+=static_cast<std::size_t>(nearest-domain.extent[a*2])*stride;
        stride*=static_cast<std::size_t>(std::int64_t(domain.extent[a*2+1])-domain.extent[a*2]+1);
    }
    return domain.validity.empty() || domain.validity[offset]!=0;
}

bool GetNodeDomainContains(const RoiNode& node,const Point& p) noexcept
{
    for(const auto& domain:node.domainConstraints)if(!GetDomainContains(domain,p))return false;
    return true;
}

bool GetContourContains(const RoiPrimitive& primitive,const std::array<double,2>& p) noexcept
{
    bool inside=false;
    for (const auto& ring:primitive.contours) {
        for (std::size_t i=0,j=ring.size()-1;i<ring.size();j=i++) {
            const auto& a=ring[j]; const auto& b=ring[i];
            const double cross=(p[0]-a[0])*(b[1]-a[1])-(p[1]-a[1])*(b[0]-a[0]);
            if (std::abs(cross)<=1e-12 && p[0]>=std::min(a[0],b[0]) && p[0]<=std::max(a[0],b[0])
                && p[1]>=std::min(a[1],b[1]) && p[1]<=std::max(a[1],b[1])) return true;
            if ((a[1]>p[1])!=(b[1]>p[1]) && p[0]<(b[0]-a[0])*(p[1]-a[1])/(b[1]-a[1])+a[0]) inside=!inside;
        }
    }
    return inside;
}

std::array<double,6> GetGridBounds(const Matrix& matrix, const std::array<int,6>& extent) noexcept
{
    std::array<double,6> bounds{ INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY };
    for (unsigned corner=0;corner<8;++corner) {
        const auto p=Transform(matrix,{static_cast<double>(extent[(corner&1)?1:0]),
            static_cast<double>(extent[(corner&2)?3:2]),static_cast<double>(extent[(corner&4)?5:4])});
        for (int a=0;a<3;++a) {
            bounds[a*2]=std::min(bounds[a*2],p[a]); bounds[a*2+1]=std::max(bounds[a*2+1],p[a]);
        }
    }
    return bounds;
}

void AddBoxPlanes(std::vector<RoiPlane>& planes, const Matrix& inverse,
    const std::array<double,6>& localBounds)
{
    for (int axis=0;axis<3;++axis) for (int side=0;side<2;++side) {
        const double sign=side ? -1.0 : 1.0;
        Point normal{ sign*inverse[axis*4],sign*inverse[axis*4+1],sign*inverse[axis*4+2] };
        const double length=std::hypot(normal[0],normal[1],normal[2]);
        const double offset=sign*(inverse[axis*4+3]-localBounds[axis*2+side])/length;
        for (auto& n:normal) n/=length;
        planes.push_back({{-offset*normal[0],-offset*normal[1],-offset*normal[2]},normal});
    }
}

class RoiView final : public RoiReadView, public std::enable_shared_from_this<RoiView> {
public:
    RoiView(DataSnapshot roi, DataSnapshot source, const RoiEvaluator::DataLookup& getData)
        : m_revision(roi->self), m_definition(dynamic_cast<const RoiGeometryPayload&>(*roi->payload).GetDefinition())
    {
        m_dependencies.push_back(m_definition.source);
        if (GetDataRevisionRefValid(m_revision)) m_dependencies.push_back(m_revision);
        // 只列成员判定实际读取的修订；历史父 ROI/网格属于追溯，不能使新区域自相矛盾地过期。
        m_image=std::dynamic_pointer_cast<const ImageGrid3DPayload>(source->payload);
        if (m_image) {
            m_indexMatrix=GetIndexMatrix(m_image->GetGeometry());
            if (!Invert(m_indexMatrix,m_sourceToIndex)) throw std::runtime_error("Invalid source matrix.");
            m_bounds=GetGridBounds(m_indexMatrix,m_image->GetGeometry().extent);
            std::array<double,6> ext{};
            std::copy(m_image->GetGeometry().extent.begin(),m_image->GetGeometry().extent.end(),ext.begin());
            AddBoxPlanes(m_planes.planes,m_sourceToIndex,ext);
        } else {
            const auto& vertices=dynamic_cast<const SurfaceMeshPayload&>(*source->payload).GetPointValues();
            m_bounds={ INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY };
            for (std::size_t i=0;i<vertices.size();++i) {
                const auto a=i%3;
                m_bounds[a*2]=std::min(m_bounds[a*2],vertices[i]);
                m_bounds[a*2+1]=std::max(m_bounds[a*2+1],vertices[i]);
            }
            AddBoxPlanes(m_planes.planes,roiIdentityMatrix,m_bounds);
        }
        if (!GetFinite(m_bounds)) throw std::runtime_error("Invalid source domain.");
        m_prepared.resize(m_definition.nodes.size());
        m_planes.error=m_image && m_image->GetValidityMask()?RoiError::UnsupportedRoi:RoiError::None;
        for (std::size_t i=0;i<m_definition.nodes.size();++i) {
            const auto& node=m_definition.nodes[i];
            // 任意局部域（尤其 validity 孔洞/Union）不能被平面快捷路径忽略。
            if(!node.domainConstraints.empty())m_planes.error=RoiError::UnsupportedRoi;
            auto& prepared=m_prepared[i];
            if (node.kind==RoiNodeKind::Primitive) {
                const auto& p=node.primitive;
                if (p.shape==RoiShape::Box) {
                    if (!Invert(p.localToSource,prepared.inverse)) throw std::runtime_error("Invalid box matrix.");
                    const double edge=p.boundaryPolicy==RoiBoundaryPolicy::CropV1 ? 1+1e-6:1;
                    AddBoxPlanes(m_planes.planes,prepared.inverse,{-edge,edge,-edge,edge,-edge,edge});
                } else if (p.shape==RoiShape::HalfSpace) {
                    const auto length=std::hypot(p.normal[0],p.normal[1],p.normal[2]);
                    prepared.normal={p.normal[0]/length,p.normal[1]/length,p.normal[2]/length};
                    m_planes.planes.push_back({p.origin,prepared.normal});
                    if (p.boundaryPolicy==RoiBoundaryPolicy::CropV1) m_planes.error=RoiError::UnsupportedRoi;
                } else if (p.shape==RoiShape::Sphere || p.shape==RoiShape::Cylinder || p.shape==RoiShape::Cone) {
                    if (p.shape==RoiShape::Cylinder || p.shape==RoiShape::Cone) {
                        const auto length=std::hypot(p.normal[0],p.normal[1],p.normal[2]);
                        prepared.normal={p.normal[0]/length,p.normal[1]/length,p.normal[2]/length};
                    }
                    m_planes.error=RoiError::UnsupportedRoi;
                } else if (p.shape==RoiShape::MaskReference) {
                    prepared.mask=getData(*p.mask);
                    if (std::find(m_dependencies.begin(),m_dependencies.end(),*p.mask)==m_dependencies.end())
                        m_dependencies.push_back(*p.mask);
                    m_planes.error=RoiError::UnsupportedRoi;
                } else if(p.shape==RoiShape::Contour){
                    if(!Invert(p.localToSource,prepared.inverse))throw std::runtime_error("Invalid contour matrix.");
                    bool convex=p.contours.size()==1;double orientation=0,turn=0;
                    if(convex){const auto& ring=p.contours.front();for(std::size_t j=0;j<ring.size();++j){const auto& a=ring[j];const auto& b=ring[(j+1)%ring.size()];const auto& c=ring[(j+2)%ring.size()];const double cross=(b[0]-a[0])*(c[1]-b[1])-(b[1]-a[1])*(c[0]-b[0]);turn+=std::atan2(cross,(b[0]-a[0])*(c[0]-b[0])+(b[1]-a[1])*(c[1]-b[1]));if(cross){if(orientation && std::signbit(cross)!=std::signbit(orientation))convex=false;orientation=cross;}}if(!orientation || !std::isfinite(turn) || std::abs(std::abs(turn)-6.283185307179586)>1e-7)convex=false;}
                    if(!convex)m_planes.error=RoiError::UnsupportedRoi;
                    else{const auto add=[&](const Point& local,const Point& normal){Point n{};for(int r=0;r<3;++r)n[r]=prepared.inverse[r]*normal[0]+prepared.inverse[4+r]*normal[1]+prepared.inverse[8+r]*normal[2];const auto length=std::hypot(n[0],n[1],n[2]);for(auto& value:n)value/=length;m_planes.planes.push_back({Transform(p.localToSource,local),n});};
                        const auto& ring=p.contours.front();const double sign=orientation>0?1:-1;for(std::size_t j=0;j<ring.size();++j){const auto& a=ring[j];const auto& b=ring[(j+1)%ring.size()];if(a==b)continue;add({a[0],a[1],0},{-sign*(b[1]-a[1]),sign*(b[0]-a[0]),0});}add({0,0,p.depth[0]},{0,0,1});add({0,0,p.depth[1]},{0,0,-1});
                    }
                } else {
                    if ((p.shape==RoiShape::Ellipsoid || p.shape==RoiShape::RoundedRectangle || p.shape==RoiShape::EllipticCylinder || p.shape==RoiShape::Contour || p.shape==RoiShape::Brush)
                        && !Invert(p.localToSource,prepared.inverse)) throw std::runtime_error("Invalid ROI matrix.");
                    if(p.shape==RoiShape::Brush){
                        prepared.brush.reserve(p.path.size());
                        for(std::size_t k=0;k<p.path.size();++k){
                            auto a=p.path[k?k-1:0],b=p.path[k];
                            if(p.height>0){a=Transform(prepared.inverse,a);b=Transform(prepared.inverse,b);}
                            const Point d{b[0]-a[0],b[1]-a[1],p.height>0?0:b[2]-a[2]};
                            prepared.brush.push_back({a,d,Dot(d,d)});
                        }
                    }
                    m_planes.error=RoiError::UnsupportedRoi;
                }
            } else if (node.kind!=RoiNodeKind::Intersection && node.kind!=RoiNodeKind::SourceDomain) {
                m_planes.error=RoiError::UnsupportedRoi;
            }
        }
        if (m_planes.error!=RoiError::None) m_planes.planes.clear();
        // 仅作保守读取范围；精确选择始终使用表达式谓词。
        std::vector<std::array<double,6>> bounds(m_definition.nodes.size());
        for (std::size_t i=0;i<m_definition.nodes.size();++i) {
            const auto& node=m_definition.nodes[i];
            auto& box=bounds[i]; box=m_bounds;
            if (node.kind==RoiNodeKind::Empty) box={1,0,1,0,1,0};
            if (node.kind==RoiNodeKind::Primitive && node.primitive.shape==RoiShape::Box) {
                auto matrix=node.primitive.localToSource;
                if (node.primitive.boundaryPolicy==RoiBoundaryPolicy::CropV1)
                    for (int row=0;row<3;++row) for (int col=0;col<3;++col) matrix[row*4+col]*=1+1e-6;
                box=GetGridBounds(matrix,{-1,1,-1,1,-1,1});
            }
            if (node.kind==RoiNodeKind::Primitive && node.primitive.shape==RoiShape::Ellipsoid)
                box=GetGridBounds(node.primitive.localToSource,{-1,1,-1,1,-1,1});
            if (node.kind==RoiNodeKind::Primitive && node.primitive.shape==RoiShape::Sphere)
                for (int a=0;a<3;++a) {box[a*2]=node.primitive.origin[a]-node.primitive.radius;box[a*2+1]=node.primitive.origin[a]+node.primitive.radius;}
            if (node.kind==RoiNodeKind::Primitive && (node.primitive.shape==RoiShape::Cylinder || node.primitive.shape==RoiShape::Cone))
                for (int a=0;a<3;++a) {
                    const auto axis=m_prepared[i].normal[a];
                    const double span=std::abs(axis)*node.primitive.height*0.5+node.primitive.radius*std::sqrt(std::max(0.0,1-axis*axis));
                    box[a*2]=node.primitive.origin[a]-span;box[a*2+1]=node.primitive.origin[a]+span;
                }
            if(node.kind==RoiNodeKind::Primitive && node.primitive.shape==RoiShape::VoxelSet){
                const auto ext=node.primitive.voxels->GetIndexBounds(node.primitive.labels);box={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
                if(GetFinite(ext))for(unsigned corner=0;corner<8;++corner){const auto p=Transform(m_indexMatrix,{ext[(corner&1)?1:0],ext[(corner&2)?3:2],ext[(corner&4)?5:4]});for(int a=0;a<3;++a){box[a*2]=std::min(box[a*2],p[a]);box[a*2+1]=std::max(box[a*2+1],p[a]);}}
                else box={1,0,1,0,1,0};
            }
            if(node.kind==RoiNodeKind::Primitive && (node.primitive.shape==RoiShape::EllipticCylinder || node.primitive.shape==RoiShape::RoundedRectangle)){
                const auto half=node.primitive.shape==RoiShape::RoundedRectangle?node.primitive.roundedRectangle.value_or(RoiRoundedRectangleParams{}).halfSize:std::array<double,2>{1,1};
                const std::array<double,6> ext{-half[0],half[0],-half[1],half[1],node.primitive.depth[0],node.primitive.depth[1]};box={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
                for(unsigned k=0;k<8;++k){const auto p=Transform(node.primitive.localToSource,{ext[(k&1)?1:0],ext[(k&2)?3:2],ext[(k&4)?5:4]});for(int a=0;a<3;++a){box[a*2]=std::min(box[a*2],p[a]);box[a*2+1]=std::max(box[a*2+1],p[a]);}}
            }
            if(node.kind==RoiNodeKind::Primitive && node.primitive.shape==RoiShape::Contour){
                std::array<double,6> ext{INFINITY,-INFINITY,INFINITY,-INFINITY,node.primitive.depth[0],node.primitive.depth[1]};
                for(const auto& ring:node.primitive.contours)for(const auto& p:ring)for(int a=0;a<2;++a){ext[a*2]=std::min(ext[a*2],p[a]);ext[a*2+1]=std::max(ext[a*2+1],p[a]);}
                box={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
                for(unsigned corner=0;corner<8;++corner){const auto p=Transform(node.primitive.localToSource,{ext[(corner&1)?1:0],ext[(corner&2)?3:2],ext[(corner&4)?5:4]});for(int a=0;a<3;++a){box[a*2]=std::min(box[a*2],p[a]);box[a*2+1]=std::max(box[a*2+1],p[a]);}}
            }
            if(node.kind==RoiNodeKind::Primitive && node.primitive.shape==RoiShape::Brush && node.primitive.height==0){
                box={INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
                for(const auto& p:node.primitive.path)for(int a=0;a<3;++a){box[a*2]=std::min(box[a*2],p[a]-node.primitive.radius);box[a*2+1]=std::max(box[a*2+1],p[a]+node.primitive.radius);}
            }
            if (node.kind==RoiNodeKind::Difference) box=bounds[node.left];
            if (node.kind==RoiNodeKind::Union || node.kind==RoiNodeKind::Intersection) {
                for (int a=0;a<3;++a) {
                    const bool isUnion=node.kind==RoiNodeKind::Union;
                    box[a*2]=isUnion ? std::min(bounds[node.left][a*2],bounds[node.right][a*2])
                        : std::max(bounds[node.left][a*2],bounds[node.right][a*2]);
                    box[a*2+1]=isUnion ? std::max(bounds[node.left][a*2+1],bounds[node.right][a*2+1])
                        : std::min(bounds[node.left][a*2+1],bounds[node.right][a*2+1]);
                }
            }
            // 只收紧当前节点的保守包围盒，不把两个操作数的局部域错误求交。
            for(const auto& domain:node.domainConstraints){
                Matrix toSource;if(!Invert(domain.sourceToIndex,toSource))throw std::runtime_error("Invalid source domain matrix.");
                std::array<double,6> clipped{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
                for(unsigned corner=0;corner<8;++corner){Point index{};for(int a=0;a<3;++a)index[a]=double(domain.extent[2*a+((corner>>a)&1)])+(((corner>>a)&1)?1e-9:-1e-9);
                    const auto point=Transform(toSource,index);for(int a=0;a<3;++a){clipped[2*a]=std::min(clipped[2*a],point[a]);clipped[2*a+1]=std::max(clipped[2*a+1],point[a]);}}
                for(int a=0;a<3;++a){box[2*a]=std::max(box[2*a],clipped[2*a]);box[2*a+1]=std::min(box[2*a+1],clipped[2*a+1]);}
            }
            for (int a=0;a<3;++a) { box[a*2]=std::max(box[a*2],m_bounds[a*2]); box[a*2+1]=std::min(box[a*2+1],m_bounds[a*2+1]); }
        }
        m_bounds=bounds[m_definition.nodes.size()-1];
        PrepareMaskRuns();
    }
    DataRevisionRef GetRevision() const noexcept override { return m_revision; }
    DataRevisionRef GetSource() const noexcept override { return m_definition.source; }
    const RoiDefinition& GetDefinition() const noexcept override { return m_definition; }
    const std::vector<DataRevisionRef>& GetDependencies() const noexcept override { return m_dependencies; }
    std::array<double,6> GetBounds() const noexcept override { return m_bounds; }
    RoiPlanesResult GetClipPlanes() const override { return m_planes; }
    RoiTriangleSelection GetTriangleSelection(const RoiTriangle& triangle,double tolerance,std::function<bool()> cancelled) const override
    {
        std::vector<RoiTriangle> triangles;
        auto result=GetTriangleChunks(triangle,1024,[&](const auto& batch){triangles.insert(triangles.end(),batch.begin(),batch.end());return true;},tolerance,std::move(cancelled));
        if(result.error==RoiError::None)result.triangles=std::move(triangles);
        return result;
    }
    RoiTriangleSelection GetTriangleChunks(const RoiTriangle& triangle,std::size_t chunkTriangles,
        const RoiTriangleCallback& onTriangles,double tolerance,std::function<bool()> cancelled) const override
    {
        RoiTriangleSelection result;
        if(!chunkTriangles || !onTriangles){result.error=RoiError::InvalidRequest;return result;}
        const auto flush=[&]{if(result.triangles.empty())return true;const bool accepted=onTriangles(result.triangles);result.triangles.clear();return accepted;};
        const auto emit=[&](RoiTriangle piece){
            Point u{},v{};
            for(int axis=0;axis<3;++axis){
                u[axis]=piece[1][axis]-piece[0][axis];
                v[axis]=piece[2][axis]-piece[0][axis];
            }
            const auto area=std::hypot(u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0]);
            if(!(area>0.) || !std::isfinite(area))return true;
            result.triangles.push_back(std::move(piece));
            return result.triangles.size()<chunkTriangles || flush();
        };
        if (!std::isfinite(tolerance) || tolerance<0) {result.error=RoiError::InvalidRequest;return result;}
        try {if(cancelled && cancelled()){result.error=RoiError::Cancelled;return result;}}
        catch(...){result.error=RoiError::Cancelled;return result;}
        if (m_planes.error==RoiError::None) {
            const auto polygon=GetClippedTriangle(triangle);result.error=polygon.error;
            try {if (polygon.error==RoiError::None) for (std::size_t i=2;i<polygon.points.size();++i)
                if(!emit({polygon.points[0],polygon.points[i-1],polygon.points[i]})){result.error=RoiError::Cancelled;break;}
                if(result.error==RoiError::None && !flush())result.error=RoiError::Cancelled;}
            catch(const std::bad_alloc&){result.triangles.clear();result.error=RoiError::TooLarge;}
            catch(...){result.triangles.clear();result.error=RoiError::InvalidRequest;}
            return result;
        }
        if (!std::isfinite(tolerance) || tolerance<0) {result.error=RoiError::InvalidRequest;return result;}
        for (const auto& point:triangle) if (!GetFinite(point)) {result.error=RoiError::InvalidGeometry;return result;}
        result.isDiscrete=true;
        bool analytic=false;double scale=INFINITY;
        for (const auto& node:m_definition.nodes) if (node.kind==RoiNodeKind::Primitive) {
            const auto& p=node.primitive;
            if (p.shape!=RoiShape::MaskReference && p.shape!=RoiShape::VoxelSet) analytic=true;
            if (p.shape==RoiShape::Sphere || p.shape==RoiShape::Cylinder || p.shape==RoiShape::Cone || p.shape==RoiShape::Brush) scale=std::min(scale,p.radius/4);
            if(p.shape==RoiShape::Box || p.shape==RoiShape::Ellipsoid){Matrix inverse;if(Invert(p.localToSource,inverse)){double norm=0;for(int r=0;r<3;++r)for(int c=0;c<3;++c)norm+=inverse[r*4+c]*inverse[r*4+c];scale=std::min(scale,.25/std::sqrt(norm));}}
            if(p.shape==RoiShape::EllipticCylinder || p.shape==RoiShape::RoundedRectangle){Matrix inverse;if(Invert(p.localToSource,inverse))for(int r=0;r<3;++r){const double length=std::hypot(inverse[r*4],inverse[r*4+1],inverse[r*4+2]);scale=std::min(scale,(r==2?p.depth[1]-p.depth[0]:(p.shape==RoiShape::RoundedRectangle?p.roundedRectangle.value_or(RoiRoundedRectangleParams{}).halfSize[r]:1))*.25/length);}}
            if(p.shape==RoiShape::Contour){std::array<double,4> bounds{INFINITY,-INFINITY,INFINITY,-INFINITY};for(const auto& ring:p.contours)for(const auto& point:ring)for(int a=0;a<2;++a){bounds[a*2]=std::min(bounds[a*2],point[a]);bounds[a*2+1]=std::max(bounds[a*2+1],point[a]);}for(int a=0;a<2;++a)if(bounds[a*2+1]>bounds[a*2])scale=std::min(scale,(bounds[a*2+1]-bounds[a*2])/16);if(p.depth[1]>p.depth[0])scale=std::min(scale,(p.depth[1]-p.depth[0])/4);}
            if(p.shape==RoiShape::Cone)scale=std::min(scale,p.height/4);
            if(p.shape==RoiShape::Brush && p.height>0)scale=std::min(scale,(p.depth[1]-p.depth[0])/4);
        }
        GridGeometry3D virtualGrid;Matrix indexMatrix=m_indexMatrix,sourceToIndex=m_sourceToIndex;
        if (!m_image) {
            for(int a=0;a<3;++a) if(m_bounds[a*2]>m_bounds[a*2+1]){result.error=RoiError::None;return result;}
            if (!std::isfinite(scale)) for(int a=0;a<3;++a) if(m_bounds[a*2+1]>m_bounds[a*2]) scale=std::min(scale,(m_bounds[a*2+1]-m_bounds[a*2])/64);
            const double step=tolerance>0 ? 2*tolerance/std::sqrt(3.0):std::isfinite(scale)&&scale>0 ? scale*.5:1;
            for(int a=0;a<3;++a) {
                const double cells=std::ceil((m_bounds[a*2+1]-m_bounds[a*2])/step);
                if(!std::isfinite(cells)||cells>=std::numeric_limits<int>::max()){result.error=RoiError::TooLarge;return result;}
                virtualGrid.extent[a*2]=0;virtualGrid.extent[a*2+1]=static_cast<int>(cells);virtualGrid.dimensions[a]=static_cast<int>(cells)+1;
                virtualGrid.origin[a]=m_bounds[a*2];virtualGrid.spacing[a]=cells>0 ? (m_bounds[a*2+1]-m_bounds[a*2])/cells:step;
            }
            indexMatrix=GetIndexMatrix(virtualGrid);if(!Invert(indexMatrix,sourceToIndex)){result.error=RoiError::InvalidGeometry;return result;}
        }
        const auto& grid=m_image ? m_image->GetGeometry():virtualGrid;
        double diagonal=0;for (unsigned corner=0;corner<8;++corner) {
            const Point delta=Transform(indexMatrix,{(corner&1)?0.5:-0.5,(corner&2)?0.5:-0.5,(corner&4)?0.5:-0.5});
            diagonal=std::max(diagonal,std::hypot(delta[0]-grid.origin[0],delta[1]-grid.origin[1],delta[2]-grid.origin[2]));
        }
        const double targetTolerance=tolerance>0 ? tolerance:scale;
        const double refine=analytic && std::isfinite(targetTolerance) ? std::max(1.0,std::ceil(diagonal/targetTolerance)):1;
        if (refine>static_cast<double>(std::numeric_limits<int>::max())) {result.error=RoiError::TooLarge;return result;}
        const int divisions=static_cast<int>(refine);result.boundaryTolerance=analytic ? diagonal/divisions:0;
        try {
            const auto prepared=GetQuery();if(prepared.error!=RoiError::None){result.error=prepared.error;return result;}
            std::array<Point,3> indexed{};for (int i=0;i<3;++i) indexed[i]=Transform(sourceToIndex,triangle[i]);
            std::array<double,6> roiIndex{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
            for(int a=0;a<3;++a)if(m_bounds[a*2]>m_bounds[a*2+1]){result.error=RoiError::None;return result;}
            for(unsigned k=0;k<8;++k){const auto p=Transform(sourceToIndex,{m_bounds[(k&1)?1:0],m_bounds[(k&2)?3:2],m_bounds[(k&4)?5:4]});for(int a=0;a<3;++a){roiIndex[a*2]=std::min(roiIndex[a*2],p[a]);roiIndex[a*2+1]=std::max(roiIndex[a*2+1],p[a]);}}
            std::array<int,6> cells{};
            for (int a=0;a<3;++a) {
                const double low=std::max(roiIndex[a*2]-.5,std::min({indexed[0][a],indexed[1][a],indexed[2][a]})),high=std::min(roiIndex[a*2+1]+.5,std::max({indexed[0][a],indexed[1][a],indexed[2][a]}));
                if(low>high){result.error=RoiError::None;return result;}
                if (high<grid.extent[a*2] || low>grid.extent[a*2+1]) {result.error=RoiError::None;return result;}
                cells[a*2]=static_cast<int>(std::max(static_cast<double>(grid.extent[a*2]),std::floor(low+0.5)));
                cells[a*2+1]=static_cast<int>(std::min(static_cast<double>(grid.extent[a*2+1]),std::floor(high+0.5)));
            }
            for (std::int64_t z=cells[4];z<=cells[5];++z) for (std::int64_t y=cells[2];y<=cells[3];++y) for (std::int64_t x=cells[0];x<=cells[1];++x){
                const std::array<std::int64_t,3> cell{x,y,z};std::array<int,6> sub{};bool active=true;
                for(int a=0;a<3;++a){const double base=double(cell[a])-.5;
                    const auto clamp=[&](double value){return static_cast<int>(std::clamp(value,0.,double(divisions-1)));};
                    sub[a*2]=clamp(std::floor((roiIndex[a*2]-base)*divisions));sub[a*2+1]=clamp(std::ceil((roiIndex[a*2+1]-base)*divisions));
                    const double low=std::min({indexed[0][a],indexed[1][a],indexed[2][a]}),high=std::max({indexed[0][a],indexed[1][a],indexed[2][a]});
                    if(high-low<=64*std::numeric_limits<double>::epsilon()*std::max({1.,std::abs(low),std::abs(high)}))sub[a*2]=sub[a*2+1]=clamp(std::floor(((low+high)*.5-base)*divisions));
                    if(sub[a*2]>sub[a*2+1])active=false;
                }
                if(!active)continue;
                for (int sz=sub[4];sz<=sub[5];++sz) for (int sy=sub[2];sy<=sub[3];++sy) for (int sx=sub[0];sx<=sub[1];++sx) {
                    bool stopped=false;if(cancelled && sx==sub[0]){try{stopped=cancelled();}catch(...){stopped=true;}}
                    if(stopped){result.triangles.clear();result.error=RoiError::Cancelled;return result;}
                    Point low{static_cast<double>(x)-0.5+static_cast<double>(sx)/divisions,static_cast<double>(y)-0.5+static_cast<double>(sy)/divisions,static_cast<double>(z)-0.5+static_cast<double>(sz)/divisions};
                    Point high{low[0]+1.0/divisions,low[1]+1.0/divisions,low[2]+1.0/divisions},center{};
                    bool overlaps=true;for (int a=0;a<3;++a) {
                        low[a]=std::max(low[a],static_cast<double>(grid.extent[a*2]));high[a]=std::min(high[a],static_cast<double>(grid.extent[a*2+1]));
                        center[a]=(low[a]+high[a])*0.5;if (low[a]>high[a]) overlaps=false;
                    }
                    if (!overlaps || !prepared.query->GetContains(Transform(indexMatrix,center))) continue;
                    std::vector<Point> polygon(indexed.begin(),indexed.end()),next;
                    for (int axis=0;axis<3 && !polygon.empty();++axis) for (int side=0;side<2;++side) {
                        if (polygon.empty()) break;next.clear();Point previous=polygon.back();
                        const double limit=side ? high[axis]:low[axis],sign=side ? -1.0:1.0;
                        double previousDistance=sign*(previous[axis]-limit);
                        for (const auto& point:polygon) {
                            const double distance=sign*(point[axis]-limit);
                            if ((distance>=0)!=(previousDistance>=0)) {
                                next.push_back(GetEdgeIntersection(previous,point,previousDistance,distance));
                            }
                            if (distance>=0) next.push_back(point);previous=point;previousDistance=distance;
                        }polygon.swap(next);
                    }
                    for (std::size_t i=2;i<polygon.size();++i) {
                        std::array<Point,3> piece{Transform(indexMatrix,polygon[0]),Transform(indexMatrix,polygon[i-1]),Transform(indexMatrix,polygon[i])};
                        const Point a{piece[1][0]-piece[0][0],piece[1][1]-piece[0][1],piece[1][2]-piece[0][2]},b{piece[2][0]-piece[0][0],piece[2][1]-piece[0][1],piece[2][2]-piece[0][2]};
                        if (std::hypot(a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0])==0) continue;
                        if(!emit(std::move(piece))){result.triangles.clear();result.error=RoiError::Cancelled;return result;}
                    }
                }
            }
            result.error=flush()?RoiError::None:RoiError::Cancelled;
        } catch (const std::bad_alloc&) {result.triangles.clear();result.error=RoiError::TooLarge;}
        catch (...) {result.triangles.clear();result.error=RoiError::InvalidRequest;}
        return result;
    }
    RoiPolygonResult GetClippedTriangle(const std::array<Point,3>& triangle) const override
    {
        RoiPolygonResult result;
        if (m_planes.error!=RoiError::None) return result;
        for (const auto& p:triangle) if (!GetFinite(p)) { result.error=RoiError::InvalidGeometry; return result; }
        result.requiredBytes=(m_planes.planes.size()+3)*sizeof(Point)*2;
        try {
            std::vector<Point> polygon(triangle.begin(),triangle.end()), next;
            polygon.reserve(m_planes.planes.size()+3); next.reserve(m_planes.planes.size()+3);
            for (const auto& plane:m_planes.planes) {
                if (polygon.empty()) break;
                next.clear();
                Point previous=polygon.back();
                const auto distance=[&](const Point& p){return Dot(plane.normal,{p[0]-plane.origin[0],p[1]-plane.origin[1],p[2]-plane.origin[2]});};
                double previousDistance=distance(previous);
                for (const auto& point:polygon) {
                    const double currentDistance=distance(point);
                    if ((currentDistance>0 && previousDistance<0) || (currentDistance<0 && previousDistance>0)) {
                        next.push_back(GetEdgeIntersection(previous,point,previousDistance,currentDistance));
                    }
                    if (currentDistance>=0) next.push_back(point);
                    previous=point; previousDistance=currentDistance;
                }
                next.erase(std::unique(next.begin(),next.end()),next.end());
                if(next.size()>1 && next.front()==next.back())next.pop_back();
                polygon.swap(next);
            }
            result.points=std::move(polygon); result.error=RoiError::None;
        } catch (...) { result.error=RoiError::TooLarge; }
        return result;
    }
    double GetBoundaryDistance(const Point& p) const noexcept override
    {
        if(m_planes.error!=RoiError::None)return NAN;
        Point index{};if(!GetSourceContains(p,index))return NAN;
        // 凸定义只有交集，逐叶检查保留原成员容差，不需要表达式工作区。
        for(std::size_t i=0;i<m_definition.nodes.size();++i)
            if(m_definition.nodes[i].kind==RoiNodeKind::Primitive && !GetPrimitiveContains(i,p,index))return NAN;
        double distance=INFINITY;
        for (const auto& plane:m_planes.planes) {
            const Point offset{p[0]-plane.origin[0],p[1]-plane.origin[1],p[2]-plane.origin[2]};
            distance=std::min(distance,std::abs(Dot(plane.normal,offset)));
        }
        return distance;
    }
    bool GetSourceContains(const Point& p,Point& index) const noexcept
    {
        if (!GetFinite(p)) return false;
        if (m_image) {
            index=Transform(m_sourceToIndex,p);
            if(!GetFinite(index))return false;
            const auto& extent=m_image->GetGeometry().extent;
            for (int a=0;a<3;++a) if (index[a]<extent[a*2]-1e-9 || index[a]>extent[a*2+1]+1e-9) return false;
            if (m_image->GetValidityMask()) {
                std::size_t offset=0,stride=1;
                for (int a=0;a<3;++a) {const double nearest=std::floor(index[a]+0.5);if(nearest<extent[a*2] || nearest>extent[a*2+1])return false;offset+=static_cast<std::size_t>(nearest-extent[a*2])*stride;stride*=static_cast<std::size_t>(m_image->GetGeometry().dimensions[a]);}
                if (!(*m_image->GetValidityMask())[offset]) return false;
            }
        } else {
            for (int a=0;a<3;++a) if (p[a]<m_bounds[a*2] || p[a]>m_bounds[a*2+1]) return false;
        }
        return true;
    }
    bool GetPrimitiveContains(std::size_t i,const Point& p,const Point& index) const noexcept
    {return GetPrimitiveLabel(i,p,index)!=0;}
    std::uint64_t GetPrimitiveLabel(std::size_t i,const Point& p,const Point& index) const noexcept
    {
        const auto& node=m_definition.nodes[i];bool contains=false;
                const auto& primitive=node.primitive;
                if (primitive.shape==RoiShape::Box) {
                    const auto local=Transform(m_prepared[i].inverse,p);
                    const double edge=primitive.boundaryPolicy==RoiBoundaryPolicy::CropV1 ? 1+1e-6:1+1e-12;
                    contains=GetFinite(local) && std::abs(local[0])<=edge
                        && std::abs(local[1])<=edge && std::abs(local[2])<=edge;
                } else if (primitive.shape==RoiShape::HalfSpace) {
                    const double distance=Dot(m_prepared[i].normal,{p[0]-primitive.origin[0],p[1]-primitive.origin[1],p[2]-primitive.origin[2]});
                    contains=primitive.boundaryPolicy==RoiBoundaryPolicy::CropV1 ? distance>0:distance>=0;
                } else if (primitive.shape==RoiShape::Sphere || primitive.shape==RoiShape::Cylinder || primitive.shape==RoiShape::Cone) {
                    const Point offset{p[0]-primitive.origin[0],p[1]-primitive.origin[1],p[2]-primitive.origin[2]};
                    if (primitive.shape==RoiShape::Sphere) contains=std::hypot(offset[0],offset[1],offset[2])<=primitive.radius;
                    else {
                        const auto& axis=m_prepared[i].normal; const double axial=Dot(offset,axis);
                        const double radius=primitive.shape==RoiShape::Cone?primitive.radius*(.5-axial/primitive.height):primitive.radius;
                        contains=std::abs(axial)<=primitive.height*0.5
                            && std::hypot(offset[0]-axial*axis[0],offset[1]-axial*axis[1],offset[2]-axial*axis[2])<=radius;
                    }
                } else if (primitive.shape==RoiShape::Ellipsoid) {
                    const auto local=Transform(m_prepared[i].inverse,p);
                    contains=Dot(local,local)<=1;
                } else if(primitive.shape==RoiShape::RoundedRectangle){
                    const auto local=Transform(m_prepared[i].inverse,p);const auto rounded=primitive.roundedRectangle.value_or(RoiRoundedRectangleParams{});
                    const double x=std::max(0.,std::abs(local[0])-(rounded.halfSize[0]-rounded.radius)),y=std::max(0.,std::abs(local[1])-(rounded.halfSize[1]-rounded.radius));
                    contains=std::abs(local[0])<=rounded.halfSize[0] && std::abs(local[1])<=rounded.halfSize[1] && std::hypot(x,y)<=rounded.radius && local[2]>=primitive.depth[0] && local[2]<=primitive.depth[1];
                } else if(primitive.shape==RoiShape::EllipticCylinder){
                    const auto local=Transform(m_prepared[i].inverse,p);contains=local[0]*local[0]+local[1]*local[1]<=1 && local[2]>=primitive.depth[0] && local[2]<=primitive.depth[1];
                } else if (primitive.shape==RoiShape::Contour) {
                    const auto local=Transform(m_prepared[i].inverse,p);
                    contains=local[2]>=primitive.depth[0] && local[2]<=primitive.depth[1]
                        && GetContourContains(primitive,{local[0],local[1]});
                } else if (primitive.shape==RoiShape::ProjectedContour) {
                    const auto view=Transform(primitive.sourceToView,p);
                    const auto& m=primitive.viewToClip;
                    const double w=m[12]*view[0]+m[13]*view[1]+m[14]*view[2]+m[15];
                    const double x=m[0]*view[0]+m[1]*view[1]+m[2]*view[2]+m[3];
                    const double y=m[4]*view[0]+m[5]*view[1]+m[6]*view[2]+m[7];
                    const double z=m[8]*view[0]+m[9]*view[1]+m[10]*view[2]+m[11];
                    contains=w>0 && std::abs(x)<=w && std::abs(y)<=w && std::abs(z)<=w
                        && -view[2]/std::hypot(primitive.sourceToView[8],primitive.sourceToView[9],primitive.sourceToView[10])>=primitive.depth[0] && -view[2]/std::hypot(primitive.sourceToView[8],primitive.sourceToView[9],primitive.sourceToView[10])<=primitive.depth[1]
                        && GetContourContains(primitive,{x/w,y/w});
                } else if (primitive.shape==RoiShape::Brush) {
                    contains=false;
                    const auto point=primitive.height>0 ? Transform(m_prepared[i].inverse,p):p;
                    for (const auto& segment:m_prepared[i].brush) {
                        const auto& a=segment.first;const auto& d=segment.delta;
                        if (primitive.height>0 && (point[2]<primitive.depth[0] || point[2]>primitive.depth[1])) continue;
                        Point q{point[0]-a[0],point[1]-a[1],primitive.height>0 ? 0:point[2]-a[2]};
                        const double t=segment.squared>0 ? std::clamp(Dot(q,d)/segment.squared,0.0,1.0):0;
                        contains=std::hypot(q[0]-t*d[0],q[1]-t*d[1],q[2]-t*d[2])<=primitive.radius;
                        if (contains) break;
                    }
                } else {
                    const auto& grid=m_image->GetGeometry();
                    std::size_t offset=0, stride=1;
                    std::array<int,3> voxel{};
                    for (int a=0;a<3;++a) {
                        const double nearest=std::floor(index[a]+0.5);
                        if (nearest<grid.extent[a*2] || nearest>grid.extent[a*2+1]) return false;
                        offset+=static_cast<std::size_t>(nearest-grid.extent[a*2])*stride;
                        voxel[a]=static_cast<int>(nearest);
                        stride*=static_cast<std::size_t>(grid.dimensions[a]);
                    }
                    const auto label=primitive.shape==RoiShape::VoxelSet ? primitive.voxels->GetLabel(voxel):GetMaskValue(m_prepared[i].mask,offset);
                    return GetSelectedLabel(label,primitive.labels)?label:0;
                }
        return contains;
    }
    RoiQueryResult GetQuery() const override
    {
        try{return {RoiError::None,std::make_unique<Query>(shared_from_this())};}
        catch(const std::bad_alloc&){return {RoiError::TooLarge,{}};}
        catch(...){return {RoiError::Unavailable,{}};}
    }
    bool GetContains(const Point& p) const override
    {
        std::array<std::uint8_t,128> local{};
        if(m_definition.nodes.size()<=local.size())return GetContains(p,local.data());
        std::vector<std::uint8_t> scratch(m_definition.nodes.size());
        return GetContains(p,scratch.data());
    }
    bool GetContains(const Point& p,std::uint8_t* values) const noexcept
    {
        Point index{};if(!GetSourceContains(p,index))return false;
        // 定义已验证为拓扑有序，工作区由当前调用者独占。
        for (std::size_t i=0;i<m_definition.nodes.size();++i) {
            const auto& node=m_definition.nodes[i];
            switch (node.kind) {
            case RoiNodeKind::Empty: values[i]=false; break;
            case RoiNodeKind::SourceDomain: values[i]=true; break;
            case RoiNodeKind::Union: values[i]=values[node.left]||values[node.right]; break;
            case RoiNodeKind::Intersection: values[i]=values[node.left]&&values[node.right]; break;
            case RoiNodeKind::Difference: values[i]=values[node.left]&&!values[node.right]; break;
            case RoiNodeKind::Primitive:values[i]=GetPrimitiveContains(i,p,index);break;
            }
            if(values[i] && !GetNodeDomainContains(node,p))values[i]=false;
        }
        return values[m_definition.nodes.size()-1];
    }
    std::uint64_t GetLabel(const Point& p,std::uint64_t* values) const noexcept
    {
        Point index{};if(!GetSourceContains(p,index))return 0;
        for(std::size_t i=0;i<m_definition.nodes.size();++i){
            const auto& node=m_definition.nodes[i];
            switch(node.kind){
            case RoiNodeKind::Empty:values[i]=0;break;
            case RoiNodeKind::SourceDomain:values[i]=1;break;
            case RoiNodeKind::Primitive:values[i]=GetPrimitiveLabel(i,p,index);break;
            case RoiNodeKind::Union:values[i]=values[node.left]?values[node.left]:values[node.right];break;
            case RoiNodeKind::Intersection:values[i]=values[node.right]?values[node.left]:0;break;
            case RoiNodeKind::Difference:values[i]=values[node.right]?0:values[node.left];break;
            }
            if(values[i] && !GetNodeDomainContains(node,p))values[i]=0;
        }
        return values[m_definition.nodes.size()-1];
    }
    class LabelQuery final:public RoiLabelQuery {
    public:
        explicit LabelQuery(std::shared_ptr<const RoiView> view):m_view(std::move(view)),m_values(m_view->GetDefinition().nodes.size()){}
        std::uint64_t GetLabel(const Point& p)const noexcept override{return m_view->GetLabel(p,m_values.data());}
    private:std::shared_ptr<const RoiView> m_view;mutable std::vector<std::uint64_t> m_values;
    };
    RoiPointsResult GetPoints(const std::vector<Point>& points) const override
    {
        RoiPointsResult result;
        result.requiredBytes=points.size();
        if (std::any_of(points.begin(),points.end(),[](const Point& p){return !GetFinite(p);})) return result;
        try {
            const auto prepared=GetQuery();if(prepared.error!=RoiError::None){result.error=prepared.error;return result;}
            result.values.reserve(points.size());
            for (const auto& p:points) result.values.push_back(prepared.query->GetContains(p)?1:0);
            result.error=RoiError::None;
        } catch (...) { result.values.clear(); result.error=RoiError::TooLarge; }
        return result;
    }
    RoiMaskResult GetMaskChunk(const RoiMaskRequest& request) const override
    {
        RoiMaskResult result;
        if (!m_image) { result.error=RoiError::UnsupportedRoi; return result; }
        const auto& grid=m_image->GetGeometry();
        std::size_t count=1;
        for (int a=0;a<3;++a) {
            const auto dim=static_cast<std::size_t>(grid.dimensions[a]);
            if (request.region.size[a]==0 || request.region.offset[a]>dim
                || request.region.size[a]>dim-request.region.offset[a]
                || count>std::numeric_limits<std::size_t>::max()/request.region.size[a]) return result;
            count*=request.region.size[a];
        }
        if (request.voxelOffset>count || request.chunkBytes==0) return result;
        const auto bytes=std::min(count-request.voxelOffset,request.chunkBytes);
        result.requiredBytes=bytes;
        try {
            const auto prepared=GetQuery();if(prepared.error!=RoiError::None){result.error=prepared.error;return result;}
            result.values.resize(bytes,m_maskFull?1:0);
            if(m_maskRuns || m_maskFull){
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                if(m_maskFull)++maskFullChunks;else ++maskRunChunks;
#endif
                const auto& primitive=m_definition.nodes.front().primitive;
                for(std::size_t i=0;i<bytes;){
                    const auto offset=request.voxelOffset+i,x=offset%request.region.size[0];
                    if(request.getCancelled && request.getCancelled()){result.values.clear();result.error=RoiError::Cancelled;return result;}
                    const auto length=std::min(bytes-i,request.region.size[0]-x);
                    if(!m_maskFull){
                        const std::int64_t y=std::int64_t(grid.extent[2])+std::int64_t(request.region.offset[1]+(offset/request.region.size[0])%request.region.size[1]);
                        const std::int64_t z=std::int64_t(grid.extent[4])+std::int64_t(request.region.offset[2]+offset/(request.region.size[0]*request.region.size[1]));
                        const std::int64_t first=std::int64_t(grid.extent[0])+std::int64_t(request.region.offset[0]+x),last=first+std::int64_t(length)-1;
                        const auto& runs=primitive.voxels->GetRuns();
                        auto run=std::lower_bound(runs.begin(),runs.end(),std::array<std::int64_t,2>{y,z},[](const auto& r,const auto& row){return std::array<std::int64_t,2>{r.first[1],r.first[2]}<row;});
                        for(;run!=runs.end() && run->first[1]==y && run->first[2]==z && run->first[0]<=last;++run){
                            if(!primitive.labels.empty() && std::find(primitive.labels.begin(),primitive.labels.end(),run->label)==primitive.labels.end())continue;
                            const auto low=std::max(first,std::int64_t(run->first[0])),high=std::min(last,std::int64_t(run->last));
                            if(low<=high)std::fill(result.values.begin()+i+std::size_t(low-first),result.values.begin()+i+std::size_t(high-first)+1,1);
                        }
                    }
                    i+=length;
                }
            }else{
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                ++maskFallbackChunks;
#endif
            for (std::size_t i=0;i<bytes;++i) {
                const auto offset=request.voxelOffset+i;
                if ((i==0 || offset%request.region.size[0]==0)
                    && request.getCancelled && request.getCancelled()) {
                    result.values.clear(); result.error=RoiError::Cancelled; return result;
                }
                const std::size_t x=offset%request.region.size[0];
                const std::size_t y=(offset/request.region.size[0])%request.region.size[1];
                const std::size_t z=offset/(request.region.size[0]*request.region.size[1]);
                Point index{static_cast<double>(grid.extent[0])+static_cast<double>(request.region.offset[0]+x),
                    static_cast<double>(grid.extent[2])+static_cast<double>(request.region.offset[1]+y),
                    static_cast<double>(grid.extent[4])+static_cast<double>(request.region.offset[2]+z)};
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
                ++maskScanQueries;
#endif
                result.values[i]=prepared.query->GetContains(Transform(m_indexMatrix,index))?1:0;
            }
            }
            if (request.getCancelled && request.getCancelled()) { result.values.clear(); result.error=RoiError::Cancelled; return result; }
            result.error=RoiError::None;
            result.nextOffset=request.voxelOffset+bytes;
            result.isComplete=result.nextOffset==count;
        } catch (const std::bad_alloc&) { result.values.clear(); result.error=RoiError::TooLarge; }
        catch (...) { result.values.clear(); result.error=RoiError::Cancelled; }
        return result;
    }
private:
    void PrepareMaskRuns() noexcept {
        if(std::any_of(m_definition.nodes.begin(),m_definition.nodes.end(),[](const auto& node){return !node.domainConstraints.empty();}))return;
        if(!m_image || m_image->GetValidityMask() || m_definition.nodes.size()!=1)return;
        const auto& node=m_definition.nodes.front();const auto& p=node.primitive;const auto& grid=m_image->GetGeometry();
        const bool voxel=node.kind==RoiNodeKind::Primitive && p.shape==RoiShape::VoxelSet && p.voxels;
        const bool domain=node.kind==RoiNodeKind::SourceDomain;
        const bool box=node.kind==RoiNodeKind::Primitive && p.shape==RoiShape::Box && p.boundaryPolicy==RoiBoundaryPolicy::Closed;
        if((!voxel && !domain && !box) || grid.direction!=std::array<double,9>{1,0,0,0,1,0,0,0,1})return;
        // Constant-cost conservative proof of the actual rounded operations.
        if(!RoiGridRoundTrip::GetProven(grid,m_indexMatrix,m_sourceToIndex))return;
        if(box){
            for(int a=0;a<3;++a){if(!(p.localToSource[a*4+a]>0) || !std::isnormal(p.localToSource[a*4+a]) || !std::isnormal(1./p.localToSource[a*4+a]))return;
                for(int b=0;b<3;++b)if(a!=b && p.localToSource[a*4+b]!=0)return;}
            // 正对角仿射逐轴单调，八角实际 Query 命中证明闭区间内
            // 所有中心命中，包含 Query 自己的源域与 Box 容差。
            for(unsigned c=0;c<8;++c){Point index{};for(int a=0;a<3;++a)index[a]=grid.extent[a*2+((c>>a)&1)];std::uint8_t scratch=0;
                if(!GetContains(Transform(m_indexMatrix,index),&scratch))return;}
        }
        m_maskRuns=voxel;m_maskFull=domain || box;
    }
    // 视图不可变，同一 Brush 的局部端点/方向/分母只准备一次，查询共享只读段。
    struct BrushSegment final {Point first,delta;double squared;};
    struct Prepared final { Matrix inverse=roiIdentityMatrix; Point normal{}; DataSnapshot mask;std::vector<BrushSegment> brush; };
    DataRevisionRef m_revision;
    RoiDefinition m_definition;
    class Query final : public RoiQuery {
    public:
        explicit Query(std::shared_ptr<const RoiView> view):m_view(std::move(view))
        {if(m_view->m_definition.nodes.size()>m_local.size())m_scratch.resize(m_view->m_definition.nodes.size());}
        bool GetContains(const Point& point) const noexcept override
        {return m_view->GetContains(point,m_scratch.empty()?m_local.data():m_scratch.data());}
    private:
        std::shared_ptr<const RoiView> m_view;
        mutable std::array<std::uint8_t,128> m_local{};
        mutable std::vector<std::uint8_t> m_scratch;
    };
    std::vector<Prepared> m_prepared;
    std::vector<DataRevisionRef> m_dependencies;
    std::shared_ptr<const ImageGrid3DPayload> m_image;
    Matrix m_indexMatrix=roiIdentityMatrix;
    Matrix m_sourceToIndex=roiIdentityMatrix;
    std::array<double,6> m_bounds{};
    RoiPlanesResult m_planes;
    bool m_maskRuns=false,m_maskFull=false;
};
} // namespace

std::unique_ptr<RoiLabelQuery> RoiEvaluator::GetLabelQuery(const RoiReadSnapshot& read)
{
    const auto view=std::dynamic_pointer_cast<const RoiView>(read);
    return view?std::make_unique<RoiView::LabelQuery>(view):nullptr;
}

std::string RoiEvaluator::GetDomainDigest(const RoiDomainConstraint& domain)
{
    // 规范化 FNV-1a 内容指纹；显式小端编码，无指针/结构体填充或本地字节序。
    std::uint64_t hash=1469598103934665603ULL;
    const auto add=[&](std::uint64_t value){for(unsigned b=0;b<8;++b){hash^=(value>>(8*b))&255;hash*=1099511628211ULL;}};
    for(auto value:domain.extent)add(static_cast<std::uint64_t>(static_cast<std::int64_t>(value)));
    for(auto value:domain.sourceToIndex){if(value==0)value=0;std::uint64_t bits;std::memcpy(&bits,&value,8);add(bits);}
    add(domain.validity.size());for(auto value:domain.validity){hash^=value;hash*=1099511628211ULL;}
    std::ostringstream out;out.imbue(std::locale::classic());out<<std::hex<<hash;return out.str();
}

RoiError RoiEvaluator::GetDefinitionError(const RoiDefinition& definition) noexcept
{
    try {
    if (!GetDataRevisionRefValid(definition.source) || definition.nodes.empty()) return RoiError::InvalidRequest;
    if (definition.nodes.size()>roiNodeLimit) return RoiError::TooLarge;
    std::vector<std::uint8_t> reachable(definition.nodes.size());
    for (std::size_t i=0;i<definition.nodes.size();++i) {
        const auto& n=definition.nodes[i];
        for(const auto& domain:n.domainConstraints){
            Matrix inverse;if(!Invert(domain.sourceToIndex,inverse))return RoiError::InvalidGeometry;
            std::size_t count=1;
            for(int a=0;a<3;++a){
                const auto size=std::int64_t(domain.extent[a*2+1])-domain.extent[a*2]+1;
                if(size<=0)return RoiError::InvalidGeometry;
                if(static_cast<std::uint64_t>(size)>std::numeric_limits<std::size_t>::max()/count)return RoiError::TooLarge;
                count*=static_cast<std::size_t>(size);
            }
            if((!domain.validity.empty() && domain.validity.size()!=count) || domain.contentDigest!=GetDomainDigest(domain))return RoiError::InvalidGeometry;
        }
        const auto& p=n.primitive;
        const bool binary=n.kind==RoiNodeKind::Union || n.kind==RoiNodeKind::Intersection || n.kind==RoiNodeKind::Difference;
        if (binary) {
            if (n.left>=i || n.right>=i || !GetPrimitiveDefault(p)) return RoiError::InvalidGeometry;
        } else {
            if (n.left!=0 || n.right!=0) return RoiError::InvalidGeometry;
            if (n.kind==RoiNodeKind::Primitive) {
                if (!GetFinite(p.localToSource) || !GetFinite(p.origin) || !GetFinite(p.normal)
                    || !std::isfinite(p.radius) || !std::isfinite(p.height)) return RoiError::InvalidGeometry;
                if(p.roundedRectangle){const auto& rounded=*p.roundedRectangle;
                    if(p.shape!=RoiShape::RoundedRectangle || !GetFinite(rounded.halfSize) || !(rounded.halfSize[0]>0) || !(rounded.halfSize[1]>0) || !std::isfinite(rounded.radius) || rounded.radius<0 || rounded.radius>std::min(rounded.halfSize[0],rounded.halfSize[1]))return RoiError::InvalidGeometry;}
                if (p.boundaryPolicy!=RoiBoundaryPolicy::Closed && p.boundaryPolicy!=RoiBoundaryPolicy::CropV1) return RoiError::UnsupportedRoi;
                if (p.shape!=RoiShape::Sphere && p.shape!=RoiShape::Cylinder && p.shape!=RoiShape::Cone
                    && p.shape!=RoiShape::Brush && p.shape!=RoiShape::EllipticCylinder
                    && (p.radius!=0 || p.height!=0)) return RoiError::InvalidGeometry;
                if (p.shape!=RoiShape::Contour && p.shape!=RoiShape::ProjectedContour && !p.contours.empty()) return RoiError::InvalidGeometry;
                if (p.shape!=RoiShape::Brush && !p.path.empty()) return RoiError::InvalidGeometry;
                if (p.shape!=RoiShape::VoxelSet && p.voxels) return RoiError::InvalidGeometry;
                if (p.shape!=RoiShape::VoxelSet && p.shape!=RoiShape::MaskReference && !p.labels.empty()) return RoiError::InvalidGeometry;
                if (std::any_of(p.labels.begin(),p.labels.end(),[](auto label){return label==0;})) return RoiError::InvalidGeometry;
                if (p.shape!=RoiShape::ProjectedContour && (p.sourceToView!=roiIdentityMatrix || p.viewToClip!=roiIdentityMatrix)) return RoiError::InvalidGeometry;
                if (p.shape!=RoiShape::Contour && p.shape!=RoiShape::ProjectedContour && p.shape!=RoiShape::Brush && p.shape!=RoiShape::RoundedRectangle && p.shape!=RoiShape::EllipticCylinder && p.depth!=std::array<double,2>{-0.5,0.5}) return RoiError::InvalidGeometry;
                if (p.shape!=RoiShape::HalfSpace && p.shape!=RoiShape::Sphere && p.shape!=RoiShape::Cylinder && p.shape!=RoiShape::Cone
                    && (p.origin!=Point{0,0,0} || p.normal!=Point{0,0,1})) return RoiError::InvalidGeometry;
                if (p.shape!=RoiShape::Box && p.shape!=RoiShape::HalfSpace && p.shape!=RoiShape::Sphere && p.shape!=RoiShape::Cylinder && p.shape!=RoiShape::Cone
                    && p.boundaryPolicy!=RoiBoundaryPolicy::Closed) return RoiError::InvalidGeometry;
                if (p.shape==RoiShape::Box) {
                    Matrix inverse;
                    if (!Invert(p.localToSource,inverse) || p.mask || p.origin!=Point{0,0,0} || p.normal!=Point{0,0,1}) return RoiError::InvalidGeometry;
                } else if (p.shape==RoiShape::HalfSpace) {
                    const double length=std::hypot(p.normal[0],p.normal[1],p.normal[2]);
                    if (!(length>0) || !std::isfinite(length) || p.mask || p.localToSource!=roiIdentityMatrix) return RoiError::InvalidGeometry;
                } else if (p.shape==RoiShape::Sphere || p.shape==RoiShape::Cylinder || p.shape==RoiShape::Cone) {
                    const double length=std::hypot(p.normal[0],p.normal[1],p.normal[2]);
                    if (p.mask || p.localToSource!=roiIdentityMatrix || !(p.radius>0)) return RoiError::InvalidGeometry;
                    if (p.shape==RoiShape::Sphere ? (p.height!=0 || p.normal!=Point{0,0,1})
                        : (!(p.height>0) || !(length>0) || !std::isfinite(length))) return RoiError::InvalidGeometry;
                } else if (p.shape==RoiShape::MaskReference) {
                    if (p.boundaryPolicy!=RoiBoundaryPolicy::Closed || !p.mask || !GetDataRevisionRefValid(*p.mask) || p.localToSource!=roiIdentityMatrix
                        || p.origin!=Point{0,0,0} || p.normal!=Point{0,0,1}) return RoiError::InvalidGeometry;
                } else if (p.shape==RoiShape::Ellipsoid || p.shape==RoiShape::RoundedRectangle || p.shape==RoiShape::EllipticCylinder || p.shape==RoiShape::Contour || p.shape==RoiShape::Brush) {
                    Matrix inverse;
                    if (!Invert(p.localToSource,inverse) || p.mask || !GetFinite(p.depth) || p.depth[0]>p.depth[1]
                        || ((p.shape==RoiShape::Contour || p.shape==RoiShape::RoundedRectangle || p.shape==RoiShape::EllipticCylinder || (p.shape==RoiShape::Brush && p.height>0)) && p.depth[0]==p.depth[1])) return RoiError::InvalidGeometry;
                    if (p.shape==RoiShape::EllipticCylinder) {
                        // Positive height marks a slice primitive. A positive radius additionally marks a circle.
                        if (p.height<0. || p.radius<0. || (p.radius>0. && (p.height==0. || !GetSliceCircleValid(p))))
                            return RoiError::InvalidGeometry;
                    } else if (p.shape==RoiShape::Brush) {
                        if(p.height>0)for(int a=0;a<3;++a)for(int b=0;b<3;++b){double dot=0;for(int r=0;r<3;++r)dot+=p.localToSource[r*4+a]*p.localToSource[r*4+b];if(std::abs(dot-(a==b?1.:0.))>1e-9)return RoiError::InvalidGeometry;}
                        if (!(p.radius>0) || p.height<0 || p.path.empty()) return RoiError::InvalidGeometry;
                        for (const auto& point:p.path) if (!GetFinite(point)) return RoiError::InvalidGeometry;
                    } else if (p.shape==RoiShape::Contour) {
                        if (p.contours.empty()) return RoiError::InvalidGeometry;
                        for (const auto& ring:p.contours) if(!GetRingValid(ring)) return RoiError::InvalidGeometry;
                    }
                } else if (p.shape==RoiShape::ProjectedContour) {
                    Matrix inverse;
                    if (p.mask || p.localToSource!=roiIdentityMatrix || !Invert(p.sourceToView,inverse) || !GetProjectiveValid(p.viewToClip) || !GetFinite(p.depth)
                        || p.depth[0]<0 || p.depth[1]<=0 || p.depth[0]>p.depth[1] || p.contours.empty()) return RoiError::InvalidGeometry;
                    for (const auto& ring:p.contours) if(!GetRingValid(ring)) return RoiError::InvalidGeometry;
                } else if (p.shape==RoiShape::VoxelSet) {
                    if (!p.voxels || p.mask || p.localToSource!=roiIdentityMatrix) return RoiError::InvalidGeometry;
                } else return RoiError::UnsupportedRoi;
            } else if ((n.kind!=RoiNodeKind::Empty && n.kind!=RoiNodeKind::SourceDomain) || !GetPrimitiveDefault(p)) return RoiError::InvalidGeometry;
        }
    }
    reachable[definition.nodes.size()-1]=true;
    for (std::size_t i=definition.nodes.size();i-->0;) {
        if (!reachable[i]) return RoiError::InvalidGeometry;
        const auto& n=definition.nodes[i];
        if (n.kind==RoiNodeKind::Union || n.kind==RoiNodeKind::Intersection || n.kind==RoiNodeKind::Difference)
            reachable[n.left]=reachable[n.right]=true;
    }
    return RoiError::None;
    } catch (...) { return RoiError::TooLarge; }
}

std::vector<DataInputRef> RoiEvaluator::GetInputs(const RoiDefinition& definition)
{
    std::vector<DataInputRef> inputs{{"source-data",definition.source}};
    std::set<DataRevisionRef> masks;
    for (const auto& node:definition.nodes)
        if (node.kind==RoiNodeKind::Primitive && node.primitive.shape==RoiShape::MaskReference && node.primitive.mask)
            masks.insert(*node.primitive.mask);
    for (const auto& mask:masks) inputs.push_back({"mask-"+std::to_string(inputs.size()-1),mask});
    return inputs;
}

RoiError RoiEvaluator::GetRelationsError(const DataRevision& roi,const DataLookup& getData,bool checkProvenance)
{
    const auto* payload=dynamic_cast<const RoiGeometryPayload*>(roi.payload.get());
    if (!payload || roi.type!=DataTypes::roiGeometry) return RoiError::UnsupportedRoi;
    const auto& definition=payload->GetDefinition();
    const auto local=GetDefinitionError(definition);
    if (local!=RoiError::None) return local;
    const auto expected=GetInputs(definition);
    std::set<std::string> roles;
    for (const auto& input:roi.inputs) {
        if (!roles.insert(input.role).second) return RoiError::InvalidRequest;
        const auto found=std::find_if(expected.begin(),expected.end(),[&](const DataInputRef& item){return item.role==input.role && item.source==input.source;});
        if (found==expected.end()) {
            if (input.role=="operation-mesh" || input.role.rfind("operation-mesh-",0)==0) {
                if(!checkProvenance)continue;
                const auto mesh=getData(input.source);
                if (!mesh || mesh->type!=DataTypes::surfaceMesh) return RoiError::MissingInput;
                continue;
            }
            if (input.role!="copy-source" && input.role.rfind("operation-input-",0)!=0) return RoiError::InvalidRequest;
            if(!checkProvenance)continue;
            const auto copy=getData(input.source);
            const auto* copyPayload=copy ? dynamic_cast<const RoiGeometryPayload*>(copy->payload.get()):nullptr;
            if (!copyPayload || (input.role=="copy-source" && copyPayload->GetDefinition().source!=definition.source)) return RoiError::SourceMismatch;
        }
    }
    for (const auto& input:expected) if (roles.count(input.role)==0) return RoiError::MissingInput;
    const auto source=getData(definition.source);
    if (!source) return RoiError::MissingInput;
    const auto* image=dynamic_cast<const ImageGrid3DPayload*>(source->payload.get());
    const auto* mesh=dynamic_cast<const SurfaceMeshPayload*>(source->payload.get());
    if ((!image || source->type!=DataTypes::imageGrid3D) && (!mesh || source->type!=DataTypes::surfaceMesh)) return RoiError::SourceMismatch;
    if (image) {
        Matrix inverse;
        if (!image->GetValid() || !Invert(GetIndexMatrix(image->GetGeometry()),inverse)
            || !GetFinite(GetGridBounds(GetIndexMatrix(image->GetGeometry()),image->GetGeometry().extent))) return RoiError::InvalidGeometry;
    } else if (!mesh->GetValid() || mesh->GetPointValues().empty()) return RoiError::InvalidGeometry;
    for (const auto& node:definition.nodes) if (node.kind==RoiNodeKind::Primitive && node.primitive.shape==RoiShape::VoxelSet) {
        if (!image) return RoiError::SourceMismatch;
        const auto& extent=image->GetGeometry().extent;
        for (const auto& run:node.primitive.voxels->GetRuns())
            for (int axis=0;axis<3;++axis)
                if (run.first[axis]<extent[axis*2] || (axis==0?run.last:run.first[axis])>extent[axis*2+1]) return RoiError::InvalidGeometry;
    }
    for (std::size_t i=1;i<expected.size();++i) {
        const auto mask=getData(expected[i].source);
        const auto* grid=GetMaskGrid(mask);
        if (!mask || !grid) return RoiError::MissingInput;
        if (!image || !GetSameGrid(image->GetGeometry(),*grid)) return RoiError::SourceMismatch;
        const auto* binary=dynamic_cast<const BinaryMask3DPayload*>(mask->payload.get());
        const auto* labels=dynamic_cast<const LabelMap3DPayload*>(mask->payload.get());
        if ((binary && (!binary->GetValid() || mask->type!=DataTypes::binaryMask3D))
            || (labels && (!labels->GetValid() || mask->type!=DataTypes::labelMap3D))) return RoiError::InvalidGeometry;
    }
    return RoiError::None;
}

RoiReadResult RoiEvaluator::GetRoi(const DataGraphSnapshot& graph,const DataRevisionRef& roiRef,const DataRevisionRef& sourceRef)
{
    RoiReadResult result;
    if (!graph.view) return result;
    const auto lookup=[&graph](const DataRevisionRef& ref){return graph.view->GetData(ref);};
    const auto roi=lookup(roiRef);
    if (!roi) { result.error=RoiError::MissingInput; return result; }
    try {
        result.error=GetRelationsError(*roi,lookup,false);
        if (result.error!=RoiError::None) return result;
        const auto& definition=dynamic_cast<const RoiGeometryPayload&>(*roi->payload).GetDefinition();
        if (definition.source!=sourceRef) { result.error=RoiError::SourceMismatch; return result; }
        result.roi=std::make_shared<const RoiView>(roi,lookup(sourceRef),lookup);
    } catch (const std::bad_alloc&) { result.error=RoiError::TooLarge; }
    catch (...) { result.error=RoiError::InvalidGeometry; }
    return result;
}

RoiReadResult RoiEvaluator::GetPreview(const DataGraphSnapshot& graph,const RoiDefinition& definition)
{
    RoiReadResult result;if (!graph.view) return result;
    try {
        const auto candidate=std::make_shared<const DataRevision>(DataRevision{{},DataTypes::roiGeometry,
            GetInputs(definition),std::make_shared<const RoiGeometryPayload>(definition),{}});
        const auto lookup=[&](const DataRevisionRef& ref){return graph.view->GetData(ref);};
        result.error=GetRelationsError(*candidate,lookup);
        if (result.error==RoiError::None) result.roi=std::make_shared<const RoiView>(candidate,lookup(definition.source),lookup);
    } catch (const std::bad_alloc&) {result.error=RoiError::TooLarge;}
    catch (...) {result.error=RoiError::InvalidGeometry;}
    return result;
}
