#pragma once

// Surface 作用域的网格后备存储刷盘策略。
//
// 契约：
// - 只由 SurfaceDeterminationService 在作业接纳时读取一次并随 Job 冻结；
// - 不读 TLS、不判断“当前线程是否 Surface”，不在 PagedArray/File 内读环境变量；
// - 未设置或 "0" 走旧同步路径（Sync），显式 "1" 才验证 UnlockOnly；
// - 默认常量当前为 false（默认关）。04 全字段/内存峰值对照通过并获批准后，
//   只把 kDefaultUnlockOnly 改为 true，未设置时才默认开，"0" 仍强制旧路径。

#include "PagedArray.h"

// PagedArray.h 已包含 Windows.h 并定义 NOMINMAX；这里用 Win32 读取环境，
// 避免 CRT getenv 在 /sdl 下升 C4996 错误。
#include <Windows.h>

namespace SurfaceFlushPolicy {

constexpr bool kDefaultUnlockOnly = false;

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
