// 测试用途：整卷裁切确认段的算法基准（不注册为常规 CTest 用例）。
//
// 直接调用 CropAlgorithm::GetResult 的图像路径，用与产品 worker 相同的
// ImageGrid3DPayload 输入，统计每种形状在指定体数据尺寸上的确认耗时和 mask
// 结果摘要。用于确认段优化前后的可比测量与 mask 逐字节回归：
//
//   PlanarCropTests.exe bench [--dims 600x1800x600] [--shape all]
//                             [--repeat 1] [--dump <dir>] [--mask]
//
// --dump 把每个形状的 mask 按原始字节写入 <dir>/<shape>_<dims>.mask，
// 优化前后各跑一次后可用逐字节比较工具核对。--mask 让输入带一层
// 全 255 的有效性 mask，覆盖输入 mask 的 AND 路径。
#include "Algorithms/CropAlgorithm.h"

#include "Data/DataPayloads.h"
#include "Data/VtkDataBridge.h"
#include "Host/TrustedDataPort.h"

#include <vtkDataArray.h>
#include <vtkFloatArray.h>
#include <vtkImageData.h>
#include <vtkNew.h>
#include <vtkPointData.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

DataRevisionRef GetBenchRevision()
{
    DataEntityId entity;
    entity.bytes[0] = 1;
    return { entity, 7 };
}

CropOpItem BuildBenchBox(const int width, const int height, const int depth)
{
    CropOpItem operation;
    operation.operationIndex = 1;
    operation.geometryType = CropShape::Box;
    operation.removalMode = CropRemovalMode::KeepInside;
    // 绕 z 轴 20°、绕 x 轴 10°，半轴各为体尺寸的 15%/20%/15%。
    const double angleZ = 20.0 * 3.14159265358979323846 / 180.0;
    const double angleX = 10.0 * 3.14159265358979323846 / 180.0;
    const double cosZ = std::cos(angleZ), sinZ = std::sin(angleZ);
    const double cosX = std::cos(angleX), sinX = std::sin(angleX);
    const double cx = width * 0.5, cy = height * 0.5, cz = depth * 0.5;
    const double sx = width * 0.15, sy = height * 0.20, sz = depth * 0.15;
    // boxToInputModel = T(center) * Rz * Rx * S(halfExtent)
    const double r[3][3] = {
        { cosZ, -sinZ * cosX, sinZ * sinX },
        { sinZ, cosZ * cosX, -cosZ * sinX },
        { 0.0, sinX, cosX }
    };
    for (int row = 0; row < 3; ++row) {
        operation.boxToInputModelMatrix[row * 4 + 0] = r[row][0] * sx;
        operation.boxToInputModelMatrix[row * 4 + 1] = r[row][1] * sy;
        operation.boxToInputModelMatrix[row * 4 + 2] = r[row][2] * sz;
    }
    operation.boxToInputModelMatrix[3] = cx;
    operation.boxToInputModelMatrix[7] = cy;
    operation.boxToInputModelMatrix[11] = cz;
    return operation;
}

CropOpItem BuildBenchSphere(const int width, const int height, const int depth)
{
    CropOpItem operation;
    operation.operationIndex = 1;
    operation.geometryType = CropShape::Sphere;
    operation.removalMode = CropRemovalMode::KeepInside;
    operation.centerInInputModel = {
        width * 0.5, height * 0.5, depth * 0.5 };
    operation.radius = std::min(width, depth) * 0.18;
    return operation;
}

CropOpItem BuildBenchCylinder(const int width, const int height, const int depth)
{
    CropOpItem operation;
    operation.operationIndex = 1;
    operation.geometryType = CropShape::Cylinder;
    operation.removalMode = CropRemovalMode::KeepInside;
    operation.centerInInputModel = {
        width * 0.5, height * 0.5, depth * 0.5 };
    operation.axisInInputModel = { 0.3, 0.2, 1.0 };
    operation.radius = std::min(width, depth) * 0.12;
    operation.height = height * 0.5;
    return operation;
}

CropOpItem BuildBenchPlane(const int width)
{
    CropOpItem operation;
    operation.operationIndex = 1;
    operation.geometryType = CropShape::Plane;
    operation.removalMode = CropRemovalMode::KeepInside;
    operation.planeCenterInInputModel = { width * 0.5, 0.0, 0.0 };
    operation.planeNormalInInputModel = { 1.0, 0.2, 0.1 };
    return operation;
}

struct BenchCase final {
    const char* name;
    std::vector<CropOpItem> operations;
};

std::vector<BenchCase> BuildBenchCases(const int width, const int height, const int depth)
{
    std::vector<BenchCase> cases;
    cases.push_back({ "box", { BuildBenchBox(width, height, depth) } });
    cases.push_back({ "sphere", { BuildBenchSphere(width, height, depth) } });
    cases.push_back({ "cylinder", { BuildBenchCylinder(width, height, depth) } });
    cases.push_back({ "plane", { BuildBenchPlane(width) } });
    auto combo = BuildBenchBox(width, height, depth);
    combo.operationIndex = 1;
    auto comboPlane = BuildBenchPlane(width);
    comboPlane.operationIndex = 2;
    comboPlane.planeCenterInInputModel = {
        width * 0.5, 0.0, 0.0 };
    cases.push_back({ "combo", { combo, comboPlane } });
    return cases;
}

std::uint64_t GetMaskHash(const std::uint8_t* data, const std::size_t size)
{
    std::uint64_t hash = 1469598103934665603ULL;
    for (std::size_t index = 0; index < size; ++index) {
        hash ^= data[index];
        hash *= 1099511628211ULL;
    }
    return hash;
}

bool ParseDims(const std::string& text, int& width, int& height, int& depth)
{
    const auto first = text.find('x');
    const auto second = text.find('x', first == std::string::npos ? 0 : first + 1);
    if (first == std::string::npos || second == std::string::npos) return false;
    width = std::atoi(text.substr(0, first).c_str());
    height = std::atoi(text.substr(first + 1, second - first - 1).c_str());
    depth = std::atoi(text.substr(second + 1).c_str());
    return width > 0 && height > 0 && depth > 0;
}

} // namespace

// 测试用途：整卷裁切确认段基准入口；需要真实规模内存，不注册为常规用例。
int RunCropAlgorithmBenchmark(int argc, char* argv[])
{
    int width = 600;
    int height = 1800;
    int depth = 600;
    int repeat = 1;
    std::string shape = "all";
    std::string dumpDir;
    bool withInputMask = false;
    for (int index = 2; index < argc; ++index) {
        const std::string argument = argv[index] ? argv[index] : "";
        if (argument == "--dims" && index + 1 < argc) {
            if (!ParseDims(argv[++index], width, height, depth)) {
                std::cerr << "Invalid --dims\n";
                return 2;
            }
        }
        else if (argument == "--repeat" && index + 1 < argc) {
            repeat = std::max(1, std::atoi(argv[++index]));
        }
        else if (argument == "--shape" && index + 1 < argc) {
            shape = argv[++index];
        }
        else if (argument == "--dump" && index + 1 < argc) {
            dumpDir = argv[++index];
        }
        else if (argument == "--mask") {
            withInputMask = true;
        }
        else {
            std::cerr << "Unknown bench argument: " << argument << '\n';
            return 2;
        }
    }

    const std::size_t voxelCount =
        static_cast<std::size_t>(width)
        * static_cast<std::size_t>(height)
        * static_cast<std::size_t>(depth);
    const std::size_t valueBytes = voxelCount * sizeof(float);
    GridGeometry3D geometry;
    geometry.extent = { 0, width - 1, 0, height - 1, 0, depth - 1 };
    geometry.dimensions = { width, height, depth };
    geometry.spacing = { 1.0, 1.0, 1.0 };
    geometry.origin = { 0.0, 0.0, 0.0 };
    geometry.direction = {
        1.0, 0.0, 0.0,
        0.0, 1.0, 0.0,
        0.0, 0.0, 1.0
    };
    geometry.coordinateFrame = "RAS";

    // ImageGrid3DPayload 的 DataBytes 构造会为冻结快照复制一次；临时 vector
    // 在表达式结束后释放，稳态只保留 payload 自己的一份标量字节。
    auto makeBytes = [](const std::size_t size, const std::uint8_t fill) {
        auto vector = std::make_shared<std::vector<std::uint8_t>>(size, fill);
        return DataBytes(std::make_shared<const std::vector<std::uint8_t>>(
            std::move(*vector)));
    };
    auto sourcePayload = std::shared_ptr<const ImageGrid3DPayload>(
        new ImageGrid3DPayload(
            geometry, ImageValueType::Float32, 1,
            makeBytes(valueBytes, 0U),
            withInputMask ? makeBytes(voxelCount, 255U) : DataBytes{},
            std::array<double, 2>{ 0.0, 0.0 }));
    if (!sourcePayload || !sourcePayload->GetValid()) {
        std::cerr << "Benchmark source payload is invalid\n";
        return 2;
    }

    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetExtent(0, width - 1, 0, height - 1, 0, depth - 1);
    image->SetDimensions(width, height, depth);
    image->SetOrigin(0.0, 0.0, 0.0);
    image->SetSpacing(1.0, 1.0, 1.0);
    vtkNew<vtkFloatArray> scalars;
    scalars->SetNumberOfComponents(1);
    scalars->SetVoidArray(
        const_cast<std::uint8_t*>(sourcePayload->GetValues()->data()),
        static_cast<vtkIdType>(voxelCount), 1);
    image->GetPointData()->SetScalars(scalars);

    const auto cases = BuildBenchCases(width, height, depth);
    const auto sourceRevision = GetBenchRevision();
    auto sourceRevisionData = std::make_shared<const DataRevision>(DataRevision{
        sourceRevision, DataTypes::imageGrid3D, {}, sourcePayload,
        std::nullopt, {}, {}, DataLifetimePolicy::OwnerRetirement });
    auto sourceView = std::make_shared<VtkImageGridView>();
    sourceView->data = sourceRevisionData;
    sourceView->image = image;
    // 一次性测量与 GetResult 内部相同的 648 MB mask 零初始化成本。
    double maskZeroMs = 0.0;
    {
        const auto start = std::chrono::steady_clock::now();
        std::vector<std::uint8_t> zeroProbe(voxelCount, 0);
        const auto end = std::chrono::steady_clock::now();
        maskZeroMs = std::chrono::duration<double, std::milli>(end - start).count();
        std::cout << "BENCH_MASKZERO dims=" << width << "x" << height << "x" << depth
            << " bytes=" << voxelCount
            << " ms=" << static_cast<std::uint64_t>(maskZeroMs) << '\n';
    }
    for (const auto& benchCase : cases) {
        if (shape != "all" && shape != benchCase.name) continue;
        CropShaderPayload payload;
        payload.revision = 1;
        payload.sourceStamp = { sourceRevision };
        payload.nodeCount = benchCase.operations.size();
        const auto table = CropAlgorithm::BuildPredicateTable(
            benchCase.operations, benchCase.operations.size());
        if (!table.isSucceeded || !table.predicateTable) {
            std::cerr << "Benchmark predicate table failed for " << benchCase.name << '\n';
            return 2;
        }
        payload.predicateTable = table.predicateTable;

        CropBuildParams params;
        params.sourceRevision = sourceRevision;
        params.operations = benchCase.operations;
        params.nodeCount = benchCase.operations.size();
        params.availableRamBytes = 64ULL * 1024ULL * 1024ULL * 1024ULL;

        std::uint64_t hash = 0;
        std::size_t keptCount = 0;
        double bestMs = 0.0;
        double totalMs = 0.0;
        double prepareMs = 0.0;
        for (int attempt = 0; attempt < repeat; ++attempt) {
            const auto start = std::chrono::steady_clock::now();
            auto result = CropAlgorithm::GetResult(
                image, nullptr, params, payload, params.availableRamBytes,
                std::function<bool()>{}, sourcePayload.get());
            const auto end = std::chrono::steady_clock::now();
            const double elapsedMs =
                std::chrono::duration<double, std::milli>(end - start).count();
            if (attempt == 0) bestMs = elapsedMs;
            bestMs = std::min(bestMs, elapsedMs);
            totalMs += elapsedMs;
            const auto outputPayload =
                std::dynamic_pointer_cast<const ImageGrid3DPayload>(
                    result.outputPayload);
            if (!result.isSucceeded || !outputPayload
                || !outputPayload->GetValidityMask()) {
                std::cerr << "Benchmark build failed for " << benchCase.name
                    << ": " << result.message << '\n';
                return 1;
            }
            const auto& mask = *outputPayload->GetValidityMask();
            hash = GetMaskHash(mask.data(), mask.size());
            keptCount = static_cast<std::size_t>(
                std::count(mask.begin(), mask.end(), std::uint8_t{ 255 }));
            if (!dumpDir.empty()) {
                const std::string path = dumpDir + "/" + benchCase.name + "_"
                    + std::to_string(width) + "x" + std::to_string(height)
                    + "x" + std::to_string(depth) + ".mask";
                std::ofstream file(path, std::ios::binary);
                if (!file) {
                    std::cerr << "Cannot write " << path << '\n';
                    return 2;
                }
                file.write(
                    reinterpret_cast<const char*>(mask.data()),
                    static_cast<std::streamsize>(mask.size()));
                if (!file) {
                    std::cerr << "Failed writing " << path << '\n';
                    return 2;
                }
            }
            // 模拟 owner thread 的 DataInternal::VtkPreparedDataView::BuildDataView：
            // 复用源标量，只带有结果 mask 的 VTK shell 拷贝。
            const auto prepareStart = std::chrono::steady_clock::now();
            auto prepared = DataInternal::VtkPreparedDataView::BuildDataView(
                result.outputPayload, sourceView);
            const auto prepareEnd = std::chrono::steady_clock::now();
            prepareMs = std::chrono::duration<double, std::milli>(
                prepareEnd - prepareStart).count();
            if (!prepared) {
                std::cerr << "Benchmark prepared view failed for "
                    << benchCase.name << '\n';
                return 1;
            }
        }
        std::cout << "BENCH dims=" << width << "x" << height << "x" << depth
            << " shape=" << benchCase.name
            << " operations=" << benchCase.operations.size()
            << " inputMask=" << (withInputMask ? 1 : 0)
            << " repeats=" << repeat
            << " bestMs=" << static_cast<std::uint64_t>(bestMs)
            << " meanMs=" << static_cast<std::uint64_t>(totalMs / repeat)
            << " prepareMs=" << static_cast<std::uint64_t>(prepareMs)
            << " maskZeroMs=" << static_cast<std::uint64_t>(maskZeroMs)
            << " kept=" << keptCount
            << " hash=0x" << std::hex << hash << std::dec << '\n';
        std::cout.flush();
    }
    return 0;
}
