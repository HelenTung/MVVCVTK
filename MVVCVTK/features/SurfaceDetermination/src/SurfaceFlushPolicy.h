#pragma once

// Surface 作用域的网格后备存储刷盘策略。
//
// 契约：
// - 只由 SurfaceDeterminationService 在作业接纳时读取一次并随 Job 冻结；
// - 不读 TLS、不判断“当前线程是否 Surface”，不在 PagedArray/File 内读环境变量；
// - 默认开启：未设置 → UnlockOnly；"0" 强制旧同步路径（Sync）；
//   "1" 显式 UnlockOnly（A/B 验证臂）；
// - 依据：04 真实数据 20/20 轮全字段逐字节一致、同轮配对 business 中位
//   unlock−sync 冷 −0.49 s / 热 −0.62 s（同向），abac 2026-11-14 裁定默认开启；
//   8.9 s 只在 probe 分支上游测量，候选链未复现，报告统一写实测约 0.5–0.6 s。

#include "PagedArray.h"

// PagedArray.h 已包含 Windows.h 并定义 NOMINMAX；这里用 Win32 读取环境，
// 避免 CRT getenv 在 /sdl 下升 C4996 错误。
#include <Windows.h>

namespace SurfaceFlushPolicy {

constexpr bool kDefaultUnlockOnly = true;

inline MeshStorage::FlushPolicy FromEnvironment()
{
    char value[16]{};
    const DWORD count = GetEnvironmentVariableA(
        "MVVCVTK_SURFACE_SKIP_MESH_FLUSH", value, sizeof(value));
    if (count == 1 && value[0] == '0')
        return MeshStorage::FlushPolicy::Sync;
    if (count == 1 && value[0] == '1')
        return MeshStorage::FlushPolicy::UnlockOnly;
    return kDefaultUnlockOnly
        ? MeshStorage::FlushPolicy::UnlockOnly
        : MeshStorage::FlushPolicy::Sync;
}

} // namespace SurfaceFlushPolicy
