#pragma once
#include "Data/DataPayloads.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace RoiGridRoundTrip {
// Every nonnegative operation rounds its bound outward. This also covers
// underflow; eta is deliberately one full minimum subnormal, not half of it.
inline double Up(double value){return std::nextafter(value,std::numeric_limits<double>::infinity());}
inline double Add(double a,double b){return Up(a+b);}
inline double Mul(double a,double b){return Up(a*b);}
using Matrix=std::array<double,16>;
inline bool GetProven(const GridGeometry3D& grid,const Matrix& forward,const Matrix& inverse){
    constexpr double eps=std::numeric_limits<double>::epsilon();
    constexpr double eta=std::numeric_limits<double>::denorm_min();
    if(grid.direction!=std::array<double,9>{1,0,0,0,1,0,0,0,1})return false;
    for(const auto* matrix:{&forward,&inverse})if((*matrix)[12]!=0 || (*matrix)[13]!=0 || (*matrix)[14]!=0 || (*matrix)[15]!=1)return false;
    for(int axis=0;axis<3;++axis){
        const double s=forward[axis*4+axis],c=forward[axis*4+3],a=inverse[axis*4+axis],d=inverse[axis*4+3];
        if(!(s>0) || !(a>0) || !std::isnormal(s) || !std::isnormal(a) || !std::isfinite(c) || !std::isfinite(d))return false;
        for(int other=0;other<3;++other)if(other!=axis && (forward[axis*4+other]!=0 || inverse[axis*4+other]!=0))return false;
        const double lo=grid.extent[axis*2],hi=grid.extent[axis*2+1],m=std::max(std::abs(lo),std::abs(hi));
        for(double i:{lo,hi}){const double p=s*i+c,r=a*p+d;
            if(!std::isfinite(p) || !std::isfinite(r) || r<lo-1e-9 || r>hi+1e-9)return false;}
        // Exact dyadic lattice: scaling integers by powers of two and adding an
        // integer offset are exact while all intermediate integers fit 53 bits.
        int exponent=0;const double k=a*c;
        if(std::frexp(s,&exponent)==.5 && std::fma(a,s,-1.)==0 && std::isfinite(k)
            && std::floor(k)==k && std::abs(k)<=9007199254740992. && c==s*k && d==-k){
            const auto offset=static_cast<std::int64_t>(k),first=offset+grid.extent[axis*2],last=offset+grid.extent[axis*2+1];
            if(first>=-9007199254740992LL && last<=9007199254740992LL)continue;
        }
        // For all i in [lo,hi], p=fl(fl(s*i)+c), r=fl(fl(a*p)+d).
        // Bound both multiplication and addition rounding with eps*|exact|+eta.
        const auto product=Mul(std::abs(s),m),sum=Add(product,std::abs(c));
        const auto e1=Add(Mul(eps,product),eta),e2=Add(Mul(eps,Add(sum,e1)),eta),forwardError=Add(e1,e2);
        const auto point=Add(sum,forwardError),backProduct=Mul(std::abs(a),point);
        const auto e3=Add(Mul(eps,backProduct),eta),e4=Add(Mul(eps,Add(Add(backProduct,e3),std::abs(d))),eta);
        // fma bounds exact a*s-1 and a*c+d without cancellation in a rounded
        // matrix product. One outward ulp bounds the single-rounded fma result.
        const auto slope=Up(std::abs(std::fma(a,s,-1.))),offset=Up(std::abs(std::fma(a,c,d)));
        const auto error=Add(Add(Mul(slope,m),offset),Add(Mul(std::abs(a),forwardError),Add(e3,e4)));
        const auto roundedHalfError=Add(Mul(eps,Add(Add(m,error),.5)),eta);
        if(!(Add(error,roundedHalfError)<.5))return false;
        // Positive rounded affine operations are monotone. Endpoint source-domain
        // checks therefore cover every interior index, including its tolerance.
    }
    return true;
}
}
