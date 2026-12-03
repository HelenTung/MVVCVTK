// 测试用途：声明表面确定各类回归的失败计数入口。
#pragma once
#include <cstddef>
#include <cstdint>
int GetSurfaceSeedWindowFailCount();
int GetSurfaceOptimizationFailCount();

int GetSurfaceRealInputFailCount(const char* path,int nx,int ny,int nz,double iso,
                                std::size_t expectedPoints,std::size_t expectedTriangles,
                                std::uint64_t timeoutMs = 8000);

int GetSurfaceAlgorithmFailCount();
int GetSurfaceHistogramFailCount();
int GetSurfaceHistogramAuditResult(int argc, char* argv[]);
int GetSurfaceHistogramSessionResult(int argc, char* argv[]);
int GetSurfaceGeometryFailCount();
int GetSurfaceLifecycleFailCount();
int GetSurfaceDisplayFailCount();

int GetSurfaceContractFailCount();
int GetSurfaceRoiModeFailCount();

int GetSurfaceBusinessFailCount();

int GetSurfaceObjectRetirementFailCount();
int GetSurfaceObjectOwnerWaitFailCount();
int GetSurfaceObjectWakeupFailCount();
