#pragma once
#include "ThicknessCudaPath.h"
#include <memory>

namespace ThicknessCpuPath
{
// Production CPU implementation of the private measurement contract. It uses
// the same exact field/ray/interval code as the CUDA backend.
std::unique_ptr<ThicknessCudaPath::Client> Create(const ThicknessCudaPath::Input &input);
} // namespace ThicknessCpuPath
