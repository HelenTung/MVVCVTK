#pragma once
#include "ThicknessCudaPath.h"
#include <memory>
#include <stdexcept>
#include <string>

namespace ThicknessCudaBackendLoader
{
// Thrown only for GPU backend load/init/launch/synchronization failures. The
// dispatcher may retry the whole field with the CPU engine. Cancellation and
// budget failures use the normal ThicknessAlgorithm::Failure path instead.
class GpuFailure final : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

std::unique_ptr<ThicknessCudaPath::Client> Create(const ThicknessCudaPath::Input &input,
    std::string &reason, const std::function<void()> &check = {});
} // namespace ThicknessCudaBackendLoader
