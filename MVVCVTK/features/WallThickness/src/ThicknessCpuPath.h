#pragma once
#include "ThicknessCudaPath.h"
#include <cstddef>
#include <memory>

namespace ThicknessCpuPath
{
// Production CPU implementation of the private measurement contract. It uses
// the same exact field/ray/interval code as the CUDA backend.
// workerCount == 0 selects the bounded default (hardware concurrency clamped
// to 32); workerCount == 1 keeps the historical single-thread path.
std::unique_ptr<ThicknessCudaPath::Client> Create(const ThicknessCudaPath::Input &input,
    std::size_t workerCount = 0);
} // namespace ThicknessCpuPath
