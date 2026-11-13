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

#include <cstdlib>
#include <cstring>

namespace SurfaceFlushPolicy {

constexpr bool kDefaultUnlockOnly = false;

inline MeshStorage::FlushPolicy FromEnvironment()
{
    const char* value = std::getenv("MVVCVTK_SURFACE_SKIP_MESH_FLUSH");
    if (value && *value) {
        if (std::strcmp(value, "0") == 0) return MeshStorage::FlushPolicy::Sync;
        if (std::strcmp(value, "1") == 0) return MeshStorage::FlushPolicy::UnlockOnly;
    }
    return kDefaultUnlockOnly
        ? MeshStorage::FlushPolicy::UnlockOnly
        : MeshStorage::FlushPolicy::Sync;
}

} // namespace SurfaceFlushPolicy
