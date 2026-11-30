#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>

// 可开关的孔隙性能日志：只在 MVVCVTK_GAP_PERF_LOG=1 时输出。
// 只读环境变量一次，不参与算法判定、不改变结果，也不进入任何发布路径。
namespace GapPerf {
inline bool GetEnabled() noexcept
{
    static const bool enabled=[] {
        char* value=nullptr;
        std::size_t size=0;
        const bool isSet=_dupenv_s(&value,&size,"MVVCVTK_GAP_PERF_LOG")==0
            && value && value[0]=='1' && value[1]=='\0';
        std::free(value);
        return isSet;
    }();
    return enabled;
}
inline void Log(const char* name,const double milliseconds) noexcept
{
    if(!GetEnabled())return;
    std::fprintf(stderr,"[GapPerf] %s=%.3fms\n",name,milliseconds);
    std::fflush(stderr);
}
inline void LogCount(const char* name,const unsigned long long value) noexcept
{
    if(!GetEnabled())return;
    std::fprintf(stderr,"[GapPerf] %s=%llu\n",name,value);
    std::fflush(stderr);
}
class Timer final {
public:
    // 返回自上次 Reset 起的毫秒数，并把起点移到当前时刻。
    double ResetMs() noexcept
    {
        const auto now=std::chrono::steady_clock::now();
        const auto elapsed=std::chrono::duration<double,std::milli>(now-m_start).count();
        m_start=now;
        return elapsed;
    }
    double GetMs() const noexcept
    {
        return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-m_start).count();
    }
private:
    std::chrono::steady_clock::time_point m_start=std::chrono::steady_clock::now();
};
}
