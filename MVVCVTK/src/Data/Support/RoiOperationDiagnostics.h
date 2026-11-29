#pragma once
#include <cstddef>
#include <array>
// 仓内定向验证使用的当前线程计数，不属于 API/SPI 或正式 ROI 存储。
namespace RoiOperationDiagnostics {
struct Counters final {
    std::size_t componentComparisons=0,componentSuccessorSteps=0,componentConsumedRuns=0;
    std::size_t clipRows=0,clipRuns=0,clipMaskValues=0,clipCheckpoints=0;
    std::size_t growSpanRuns=0,growFallbackRuns=0;
};
#if defined(MVVCVTK_ROI_DIAGNOSTICS)
// 只供仓内测试核对精确模顺序，不属于安装头/API/SPI。
int CompareRefinementGradientNorm(const std::array<double,3>&,const std::array<double,3>&);
// 强制边界精修走逐面扫描路径，供测试与 BVH 路径逐位比对。
void SetRefineForceScan(bool value);
// 关闭 mesh 行扫描快路，供测试与逐体素路径逐位比对。
void SetMeshRowSweepDisabled(bool value);
// 关闭 mesh 距离查询的 4 叉 QBVH，供测试与二分 BVH 逐体素比对。
void SetMeshQuadTreeDisabled(bool value);
// 生长位图强制按整卷分配、Mesh 目标位图强制按扫描范围分配：供包围盒裁剪前后对拍。
void SetGrowBoxDisabled(bool value);
void SetMeshTargetBoxDisabled(bool value);
// 注入并行工作线程创建失败，验证等待/失败路径不会无限忙等。
void SetParallelThreadCreateFailure(bool value);
// 只对指定并行段注入（0=通用并行、1=精修阶段1、2=精修查询、3=mesh、4=裂纹；<0=全部）。
void SetParallelThreadCreateFailureSite(int site);
// 强制并行工作线程数（0=按机器；用于让注入/探针不依赖核数）。
void SetParallelWorkerCountForTesting(std::size_t value);
// 受控并行段探针：0=尾项取消、1=线程创建失败；返回 1=符合预期、2=跳过、0=不符合。
int RunParallelWaitProbe(int scenario);
// 当前进程 ROI 网格索引缓存中的有效条目数；用于验证作用域释放后即时清空。
std::size_t GetMeshIndexCacheCount();
inline thread_local Counters counters;
inline void Reset(){counters={};}
inline Counters Get(){return counters;}
#endif
}

#if defined(MVVCVTK_ROI_DIAGNOSTICS)
#define MVVCVTK_ROI_COUNT(field, amount) (RoiOperationDiagnostics::counters.field += (amount))
#else
#define MVVCVTK_ROI_COUNT(field, amount) ((void)0)
#endif
