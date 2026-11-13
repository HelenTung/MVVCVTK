#pragma once
#include "ThicknessCudaPath.h"
#include "ThicknessCudaMath.h"
#include "ThicknessCudaMaterialPath.h"
#include "ThicknessFieldView.h"

#ifdef __CUDACC__
#define WALL_RAY_HD __host__ __device__
#else
#define WALL_RAY_HD
#endif

namespace ThicknessRayMath
{
using Point = std::array<double,3>;
using Field = ThicknessFieldView::Field;
struct Prepared {Point normal{},u{},v{};bool valid=false;};
struct RayValue {ThicknessCudaPath::Value value{};double missing=ThicknessMaterialField::Infinity();bool fatal=false;};

WALL_RAY_HD inline RayValue Fatal() {RayValue r;r.fatal=true;return r;}
WALL_RAY_HD inline Point Add(Point a,Point b) {return {a[0]+b[0],a[1]+b[1],a[2]+b[2]};}
WALL_RAY_HD inline Point Sub(Point a,Point b) {return {a[0]-b[0],a[1]-b[1],a[2]-b[2]};}
WALL_RAY_HD inline Point Scale(Point a,double b) {return {a[0]*b,a[1]*b,a[2]*b};}
WALL_RAY_HD inline double Dot(Point a,Point b) {return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
WALL_RAY_HD inline Point Cross(Point a,Point b) {return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};}
WALL_RAY_HD inline double Length(Point a) {return ThicknessCudaMath::Length(a);}
WALL_RAY_HD inline Point Unit(Point a) {const auto length=Length(a);return length>0&&ThicknessMaterialField::IsFinite(length)?Scale(a,1/length):Point{};}
WALL_RAY_HD inline Point Index(Point p,const ThicknessCudaPath::Params& params) {Point r{};for(unsigned a=0;a<3;++a)for(unsigned k=0;k<3;++k)r[a]+=params.direction[k*3+a]*p[k]/params.spacing[a];return r;}

template<class FieldType>
WALL_RAY_HD inline bool Normal(const FieldType& field,Point p,const ThicknessCudaPath::Params& params,Point& normal,bool boundary=false)
{
    ThicknessCudaMath::Sample sample;
    const auto index=Index(p,params);
    if(!ThicknessCudaMath::GetSample(field,index,sample))return false;
    normal={};
    for(unsigned a=0;a<3;++a)for(unsigned k=0;k<3;++k)
        normal[a]+=params.direction[a*3+k]*sample.gradient[k]/params.spacing[k];
    const auto magnitude=Length(normal);
    if(!ThicknessMaterialField::IsFinite(magnitude)||!(magnitude>0))return false;
    if(boundary&&fabs(sample.value-field.threshold)>8*params.epsilon*magnitude)return false;
    Point gradient{};
    for(unsigned a=0;a<3;++a)
    {
        auto before=index,after=index;before[a]-=.5;after[a]+=.5;
        ThicknessCudaMath::Sample left,right;
        if(!ThicknessCudaMath::GetSample<false>(field,before,left)||
           !ThicknessCudaMath::GetSample<false>(field,after,right))return false;
        gradient[a]=right.value-left.value;
    }
    normal={};
    for(unsigned a=0;a<3;++a)for(unsigned k=0;k<3;++k)
        normal[a]+=params.direction[a*3+k]*gradient[k]/params.spacing[k];
    normal=Unit(normal);
    return Length(normal)>.5;
}

WALL_RAY_HD inline Prepared Prepare(const Field& field,Point source,const ThicknessCudaPath::Params& params)
{
    Prepared result;
    if(!Normal(field,source,params,result.normal))return result;
    unsigned axis=0;
    for(unsigned k=1;k<3;++k)if(fabs(result.normal[k])<fabs(result.normal[axis]))axis=k;
    Point ref{};ref[axis]=1;
    result.u=Unit(Cross(result.normal,ref));
    result.v=Cross(result.normal,result.u);
    result.valid=true;
    return result;
}

template<class FieldType>
WALL_RAY_HD inline RayValue MeasureRay(const FieldType& field,Point p,const Prepared& seed,unsigned di,
    const ThicknessCudaPath::Params& params)
{
    auto direction=seed.normal;
    if(di)direction=Add(Scale(seed.normal,params.coneCos),
        Scale(Add(Scale(seed.u,params.phiCos[di]),Scale(seed.v,params.phiSin[di])),params.coneSin));
    const auto ray=ThicknessCudaMath::Trace(field,Index(p,params),Index(direction,params),params.maxDistance,
        params.maxBoundaryError+8*params.epsilon,params.epsilon*.25,params.sourceLocal);
    if(ray.status==ThicknessCudaMath::Status::Ambiguous)return Fatal();
    if(ray.status==ThicknessCudaMath::Status::MissingSupport)
    {
        if(!params.sourceLocal||!ray.hasEntry)return Fatal();
        const auto entry=Add(p,Scale(direction,ray.entry)),observed=Add(p,Scale(direction,ray.observedUntil));
        const auto length=Length(Sub(observed,entry));
        if(!(length>4*params.epsilon))return Fatal();
        const auto support=ThicknessCudaMaterialPath::Get(field,Index(entry,params),
            Sub(Index(observed,params),Index(entry,params)),length,params.epsilon,0,params.tolerance);
        Point normal{};
        if(!support.valid||!Normal(field,entry,params,normal,true)||!(Dot(direction,normal)>0))return Fatal();
        const auto certified=fmax(0.,length-support.front-support.back-64*params.epsilon);
        RayValue result;result.missing=certified*Dot(direction,normal)*.5;return result;
    }
    if(ray.status!=ThicknessCudaMath::Status::Found)return {};
    const auto from=Add(p,Scale(direction,ray.entry)),to=Add(p,Scale(direction,ray.exit));
    Point normal{},opposite{};
    if(!Normal(field,from,params,normal,true)||!Normal(field,to,params,opposite,true)||
       Dot(direction,normal)<=0||Dot(direction,opposite)>=0)return {};
    const auto delta=Sub(to,from);const auto length=Length(delta);
    const auto support=ThicknessCudaMaterialPath::Get(field,Index(from,params),
        Sub(Index(to,params),Index(from,params)),length,params.epsilon,params.maxBoundaryError,params.tolerance);
    if(!support.valid)return {};
    const auto difference=Sub(Unit(normal),Unit(opposite));const auto denominator=Dot(difference,difference);
    if(!(denominator>0))return {};
    const auto value=2*Dot(delta,difference)/denominator;
    RayValue result;
    if(ThicknessMaterialField::IsFinite(value)&&value>0)result.value={value,true};
    return result;
}

WALL_RAY_HD inline ThicknessCudaPath::Value FinishValue(const Prepared& prepared,const RayValue* rays,
    std::size_t stride,const ThicknessCudaPath::Params& params)
{
    ThicknessCudaPath::Value result;
    if(!prepared.valid)return result;
    double missing=ThicknessMaterialField::Infinity();
    // Preserve direction order and the first minimum, exactly as the CUDA kernel.
    for(unsigned di=0;di<params.directionCount;++di)
    {
        const auto& ray=rays[std::size_t(di)*stride];
        if(ray.fatal)return {};
        missing=fmin(missing,ray.missing);
        if(ray.value.valid&&(!result.valid||ray.value.thickness<result.thickness))result=ray.value;
    }
    if(result.valid&&result.thickness>missing-64*params.epsilon)result={};
    return result;
}
} // namespace ThicknessRayMath

#undef WALL_RAY_HD
