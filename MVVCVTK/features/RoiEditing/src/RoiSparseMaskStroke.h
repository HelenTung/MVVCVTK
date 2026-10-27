#pragma once
#include "Data/RoiTypes.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <functional>
#include <limits>
#include <mutex>
#include <atomic>
#include <vector>

namespace RoiSparseProjection {
inline std::size_t Product(std::size_t a,std::size_t b){if(b && a>SIZE_MAX/b)throw RoiError::TooLarge;return a*b;}
inline std::size_t Sum(std::size_t a,std::size_t b){if(a>SIZE_MAX-b)throw RoiError::TooLarge;return a+b;}
struct BufferTotals final {
    std::mutex mutex;std::size_t cpu=0,textures=0,cpuPeak=0,texturePeak=0;
    std::atomic<bool> isConsistent{true};
};
inline BufferTotals& DisplayBuffers(){static BufferTotals totals;return totals;}
inline std::array<std::size_t,2> GetBufferTotalsAfterResize(std::size_t cpu,std::size_t textures,
    std::size_t ownedCpu,std::size_t ownedTextures,std::size_t nextCpu,std::size_t nextTextures){
    if(cpu<ownedCpu || textures<ownedTextures)throw RoiError::Unavailable;
    return {Sum(cpu-ownedCpu,nextCpu),Sum(textures-ownedTextures,nextTextures)};
}
// Shared accounting only. No byte/ROI/pixel quota gates display or Data.
// Estimates describe overlapping known arrays; they are not physical capacity.
class BufferReservation final {
public:
    BufferReservation()=default;
    BufferReservation(const BufferReservation&)=delete;
    BufferReservation& operator=(const BufferReservation&)=delete;
    ~BufferReservation()noexcept{
        auto& total=DisplayBuffers();try{const std::lock_guard<std::mutex> guard(total.mutex);
            if(total.cpu<m_cpu || total.textures<m_textures){total.isConsistent=false;return;}
            total.cpu-=m_cpu;total.textures-=m_textures;
        }catch(...){total.isConsistent=false;}
    }
    void Resize(std::size_t cpu,std::size_t textures){
        auto& total=DisplayBuffers();const std::lock_guard<std::mutex> guard(total.mutex);
        if(!total.isConsistent || total.cpu<m_cpu || total.textures<m_textures){total.isConsistent=false;throw RoiError::Unavailable;}
        const auto next=GetBufferTotalsAfterResize(total.cpu,total.textures,m_cpu,m_textures,cpu,textures);
        total.cpu=next[0];total.textures=next[1];m_cpu=cpu;m_textures=textures;
        total.cpuPeak=std::max(total.cpuPeak,total.cpu);total.texturePeak=std::max(total.texturePeak,total.textures);
    }
    std::size_t GetCpu()const noexcept{return m_cpu;}
private:std::size_t m_cpu=0,m_textures=0;
};
struct Mask final {
    int width=0,height=0;
    std::vector<std::uint8_t> values;
    bool Get(int x,int y)const noexcept{return x>=0 && y>=0 && x<width && y<height && values[std::size_t(y)*width+x]!=0;}
};
struct Stroke final {
    std::vector<std::uint8_t> rgba;
    std::size_t unitEdges=0,partialPixels=0;
    bool viewportClipped=false;
};
// All work is display-only. The binary mask is never modified. Foreground4 /
// background8 topology and full rings are independent acceptance references;
// rasterizing the complete unit-boundary set does not require stitching a graph.
inline Stroke MakeStroke(const Mask& mask,const std::array<double,3>& colour,
    const std::function<void()>& checkpoint={},bool markViewportEdges=false)
{
    if(!std::all_of(colour.begin(),colour.end(),[](double value){return std::isfinite(value);}) || mask.width<=0 || mask.height<=0 || mask.width%2 || mask.height%2
        || mask.values.size()!=Product(mask.width,mask.height))throw RoiError::InvalidGeometry;
    const auto pixels=mask.values.size(),finalPixels=pixels/4;
    // Check representability, with no artificial allocation-size ceiling.
    (void)Sum(pixels,Product(finalPixels,4));
    std::size_t work=0;const auto tick=[&]{if(checkpoint && (++work&4095)==0)checkpoint();};if(checkpoint)checkpoint();
    std::vector<std::uint8_t> samples(pixels,0);Stroke result;
    const auto unit=[&](int x,int y,int direction){
        ++result.unitEdges;const int dx=direction==0?1:direction==2?-1:0,dy=direction==1?1:direction==3?-1:0;
        const int xmin=std::min(x,x+dx),xmax=std::max(x,x+dx),ymin=std::min(y,y+dy),ymax=std::max(y,y+dy);
        for(int py=std::max(0,ymin-4);py<=std::min(mask.height-1,ymax+4);++py)
            for(int px=std::max(0,xmin-4);px<=std::min(mask.width-1,xmax+4);++px){
                tick();if(!mask.Get(px,py))continue;const double qx=px+.5,qy=py+.5;
                const double sx=qx-std::clamp(qx,double(xmin),double(xmax)),sy=qy-std::clamp(qy,double(ymin),double(ymax));
                if(sx*sx+sy*sy<=16)samples[std::size_t(py)*mask.width+px]=255;
            }
    };
    for(int y=0;y<mask.height;++y)for(int x=0;x<mask.width;++x){
        tick();if(!mask.Get(x,y))continue;
        if(x==0 || y==0 || x+1==mask.width || y+1==mask.height)result.viewportClipped=true;
        // Image-outside is a viewport cut, not an intrinsic ROI boundary.
        if((y>0 || markViewportEdges) && !mask.Get(x,y-1))unit(x,y,0);
        if((x+1<mask.width || markViewportEdges) && !mask.Get(x+1,y))unit(x+1,y,1);
        if((y+1<mask.height || markViewportEdges) && !mask.Get(x,y+1))unit(x+1,y+1,2);
        if((x>0 || markViewportEdges) && !mask.Get(x-1,y))unit(x,y+1,3);
    }
    result.rgba.resize(Product(finalPixels,4));const int width=mask.width/2,height=mask.height/2;
    std::array<std::uint8_t,3> rgb{};for(int k=0;k<3;++k)rgb[k]=std::uint8_t(std::clamp(colour[k],0.,1.)*255+.5);
    for(int y=0;y<height;++y)for(int x=0;x<width;++x){
        tick();const auto p=std::size_t(y)*width+x,q=std::size_t(y*2)*mask.width+x*2;
        const unsigned alpha=(unsigned(samples[q])+samples[q+1]+samples[q+mask.width]+samples[q+mask.width+1])/4;
        for(int k=0;k<3;++k)result.rgba[p*4+k]=rgb[k];result.rgba[p*4+3]=std::uint8_t(alpha);result.partialPixels+=alpha>0 && alpha<255;
    }
    if(checkpoint)checkpoint();return result;
}
} // namespace RoiSparseProjection
