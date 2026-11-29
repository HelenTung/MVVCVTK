#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>
namespace RealSliceCoverage {
using Point=std::array<double,3>;using Line=std::pair<Point,Point>;
inline Point Sub(Point a,const Point& b){for(int k=0;k<3;++k)a[k]-=b[k];return a;}
inline Point At(const Line& line,double t){Point p;for(int k=0;k<3;++k)p[k]=line.first[k]+t*(line.second[k]-line.first[k]);return p;}
inline double Dot(const Point& a,const Point& b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
inline double Distance2(const Point& point,const Line& line){const auto d=Sub(line.second,line.first);const double length=Dot(d,d);const double t=length?std::clamp(Dot(Sub(point,line.first),d)/length,0.,1.):0.;const auto residual=Sub(point,At(line,t));return Dot(residual,residual);}
// Intersection of a query segment with a finite segment's tolerance capsule.
// Distance to a convex segment is convex. Find its exact closest-approach
// candidates, then bracket the two roots with 48 bounded bisection steps.
inline bool Interval(const Line& query,const Line& peer,double tolerance,double& low,double& high){
    const auto d=Sub(query.second,query.first),e=Sub(peer.second,peer.first),v=Sub(query.first,peer.first);const double a=Dot(d,d),b=Dot(d,e),c=Dot(e,e),dv=Dot(d,v),ev=Dot(e,v);std::vector<double> candidates{0,1};
    if(a){candidates.push_back(std::clamp(-dv/a,0.,1.));candidates.push_back(std::clamp((b-dv)/a,0.,1.));}const double determinant=a*c-b*b;if(determinant>0){const double t=(b*ev-c*dv)/determinant,u=(a*ev-b*dv)/determinant;if(t>=0 && t<=1 && u>=0 && u<=1)candidates.push_back(t);}
    double best=0,minimum=INFINITY;for(double t:candidates){const double distance=Distance2(At(query,t),peer);if(distance<minimum){minimum=distance;best=t;}}const double limit=tolerance*tolerance;if(minimum>limit)return false;
    low=0;high=1;if(Distance2(query.first,peer)>limit){double outside=0,inside=best;for(int i=0;i<48;++i){const double t=(outside+inside)*.5;if(Distance2(At(query,t),peer)<=limit)inside=t;else outside=t;}low=inside;}
    if(Distance2(query.second,peer)>limit){double inside=best,outside=1;for(int i=0;i<48;++i){const double t=(outside+inside)*.5;if(Distance2(At(query,t),peer)<=limit)inside=t;else outside=t;}high=inside;}return true;
}
inline bool Covered(const std::vector<Line>& query,const std::vector<Line>& peers,double tolerance){
    if(query.empty() || peers.empty())return false;for(const auto& line:query){std::vector<std::pair<double,double>> intervals;for(const auto& peer:peers){double low=0,high=0;if(Interval(line,peer,tolerance,low,high))intervals.push_back({low,high});}std::sort(intervals.begin(),intervals.end());double end=0;bool begun=false;constexpr double slack=256*std::numeric_limits<double>::epsilon();for(const auto& interval:intervals){if(interval.first>end+slack)return false;end=std::max(end,interval.second);begun=true;if(end>=1-slack)break;}if(!begun || end<1-slack)return false;}return true;
}
inline bool Equivalent(const std::vector<Line>& actual,const std::vector<Line>& reference,double tolerance){return Covered(actual,reference,tolerance) && Covered(reference,actual,tolerance);}
} // namespace RealSliceCoverage
