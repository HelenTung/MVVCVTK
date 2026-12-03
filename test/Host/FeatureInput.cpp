#include "FeatureInput.h"
#include "Host/Types/HostRequestTypes.h"
#include "Data/ImageReadTypes.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>

namespace {
double Number(const std::string& text) {
    std::size_t end = 0;
    const double value = std::stod(text, &end);
    if (end != text.size() || !std::isfinite(value)) throw std::invalid_argument("工具选项数值无效：" + text);
    return value;
}

template<std::size_t Count>
std::array<double, Count> GetNumbers(const std::string& text)
{
    std::array<double, Count> values{};
    std::istringstream stream(text);
    std::string component;
    for (auto& value : values) {
        if (!std::getline(stream, component, ',') || component.empty())
            throw std::invalid_argument("输入几何分量数量不足");
        value = Number(component);
    }
    if (!stream.eof()) throw std::invalid_argument("输入几何分量数量过多");
    return values;
}
} // namespace

bool GetTiffSeriesPathLess(const std::string& s1, const std::string& s2)
{
    // 规则同步自 DataManager 的 TIFF 序列 naturalSort：不要按文件名另写近似版本，
    // 否则 slice10 与 slice2 的顺序会随目录枚举方式漂移。
    std::size_t i = 0, j = 0;
    const auto isDigit = [](char value) {
        return std::isdigit(static_cast<unsigned char>(value)) != 0;
    };
    while (i < s1.size() && j < s2.size()) {
        if (isDigit(s1[i]) && isDigit(s2[j])) {
            const std::size_t digitStart1 = i, digitStart2 = j;
            while (i < s1.size() && isDigit(s1[i])) ++i;
            while (j < s2.size() && isDigit(s2[j])) ++j;
            std::size_t significant1 = digitStart1, significant2 = digitStart2;
            while (significant1 < i && s1[significant1] == '0') ++significant1;
            while (significant2 < j && s2[significant2] == '0') ++significant2;
            const std::size_t length1 = i - significant1, length2 = j - significant2;
            if (length1 != length2) return length1 < length2;
            const int digitCompare = s1.compare(significant1, length1, s2, significant2, length2);
            if (digitCompare != 0) return digitCompare < 0;
        } else {
            if (s1[i] != s2[j]) return s1[i] < s2[j];
            ++i;
            ++j;
        }
    }
    return s1.size() < s2.size();
}

FeatureTestOptions GetFeatureTestOptions(const int argc, char* argv[]) {
    FeatureTestOptions options;
    std::set<std::string> inputKeys;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index] ? argv[index] : "";
        const auto equal = argument.find('=');
        if (equal == std::string::npos) continue;
        const auto key = argument.substr(0, equal);
        const auto text = argument.substr(equal + 1);
        const bool isInputKey = key == "--input" || key == "--dimensions" || key == "--spacing"
            || key == "--origin" || key == "--direction" || key == "--input-frame"
            || key == "--input-unit" || key == "--input-format" || key == "--dataset-id"
            || key == "--input-digest";
        if (isInputKey && !inputKeys.insert(key).second)
            throw std::invalid_argument("重复的输入选项：" + key);
        if (key == "--spacing" || key == "--origin") {
            const auto values = GetNumbers<3>(text);
            std::array<double, 3> converted{};
            for (std::size_t axis = 0; axis < 3; ++axis) {
                if (std::abs(values[axis]) > std::numeric_limits<double>::max())
                    throw std::invalid_argument("输入几何超出Host浮点范围");
                converted[axis] = values[axis];
                if (key == "--spacing" && converted[axis] <= 0)
                    throw std::invalid_argument("体素间距必须为可表示的正数");
            }
            if (key == "--spacing") options.spacing = converted;
            else options.origin = converted;
            continue;
        }
        if (key == "--direction") { options.direction = GetNumbers<9>(text); continue; }
        if (key == "--input-frame") { options.inputFrame = text; continue; }
        if (key == "--input-unit") { options.inputUnit = text; continue; }
        if (key == "--input-format") { options.inputFormat = text; continue; }
        if (key == "--dataset-id") { options.datasetId = text; continue; }
        if (key == "--input-digest") { options.inputDigest = text; continue; }
        if (key == "--input") {
            if (text.empty()) throw std::invalid_argument("输入文件路径不能为空");
            options.inputPath = text;
            continue;
        }
        if (key == "--dimensions") {
            options.hasDimensions = true;
            std::istringstream dimensions(text);
            std::string component;
            for (auto& dimension : options.dimensions) {
                if (!std::getline(dimensions, component, ','))
                    throw std::invalid_argument("体数据尺寸需要三个整数，例如 600,1800,600");
                const auto value = Number(component);
                if (value < 1 || value > std::numeric_limits<int>::max() || value != std::floor(value))
                    throw std::invalid_argument("体数据各轴尺寸必须为有效正整数");
                dimension = static_cast<int>(value);
            }
            if (!dimensions.eof()) throw std::invalid_argument("体数据尺寸只能包含三个整数");
            continue;
        }
        if (key == "--artifact-center") {
            const auto comma = text.find(',');
            if (comma == std::string::npos) throw std::invalid_argument("--artifact-center 需要两个以逗号分隔的索引 a,b");
            options.ringCenter = std::array<double, 2>{Number(text.substr(0, comma)), Number(text.substr(comma + 1))};
            continue;
        }
        if (key != "--tool-budget-mib" && key != "--tool-timeout-ms" && key != "--edit-radius-mm" && key != "--edit-island-voxels"
            && key != "--artifact-axis" && key != "--artifact-ring-width" && key != "--artifact-strength"
            && key != "--artifact-iterations") continue;
        const auto value = Number(text);
        if (key == "--tool-budget-mib") {
            if (value < 16 || value > 131072 || value != std::floor(value)) throw std::invalid_argument("工具内存预算必须为 16..131072 MiB");
            options.budgetBytes = static_cast<std::size_t>(value) * 1024 * 1024;
        } else if (key == "--tool-timeout-ms") {
            if (value < 1 || value > 3600000 || value != std::floor(value))
                throw std::invalid_argument("工具超时必须为 1..3600000 毫秒");
            options.timeoutMs = static_cast<std::uint32_t>(value);
        } else if (key == "--edit-radius-mm") {
            if (value <= 0) throw std::invalid_argument("编辑半径必须为正数");
            options.editRadius = value;
        } else if (key == "--edit-island-voxels") {
            if (value < 1 || value > 1e9 || value != std::floor(value)) throw std::invalid_argument("孤岛体素数量无效");
            options.islandVoxels = static_cast<std::uint64_t>(value);
        } else if (key == "--artifact-axis") {
            if (value < 0 || value > 2 || value != std::floor(value)) throw std::invalid_argument("伪影处理轴必须为 0、1 或 2");
            options.ringAxis = static_cast<int>(value);
        } else if (key == "--artifact-ring-width") {
            if (value < 1 || value > 64 || value != std::floor(value)) throw std::invalid_argument("环宽必须为 1..64");
            options.ringWidth = static_cast<int>(value);
        } else if (key == "--artifact-strength") {
            if (value < 0 || value > 1) throw std::invalid_argument("伪影校正强度必须为 0..1");
            options.ringStrength = value;
        } else {
            if (value < 1 || value > 16 || value != std::floor(value)) throw std::invalid_argument("扩散迭代次数必须为 1..16");
            options.diffusionIterations = static_cast<int>(value);
        }
    }
    return options;
}

HostLoadRequest GetFeatureLoadRequest(const FeatureTestOptions& options, bool isAudit)
{
    if (!options.hasDimensions || !options.spacing || !options.origin || !options.direction)
        throw std::invalid_argument("真实输入需要显式dimensions/spacing/origin/direction");
    if (options.inputFrame != "LPS" || options.inputUnit != "mm")
        throw std::invalid_argument("真实加载边界要求input-frame=LPS、input-unit=mm；内部由Host转换为RAS");
    const bool isTiffSeries = options.inputFormat == "tiff-series";
    ImageValueType sourceValueType = ImageValueType::Float32;
    if (isTiffSeries) {
        // TIFF 序列的源标量类型由文件头决定；此处只声明测试端入口，
        // 具体 X/Y/Z 仍由调用方扫描后显式提供。
        sourceValueType = ImageValueType::Float32;
    } else if (options.inputFormat == "float32-le-xfastest")
        sourceValueType = ImageValueType::Float32;
    else if (options.inputFormat == "uint16-le-xfastest")
        sourceValueType = ImageValueType::UInt16;
    else if (options.inputFormat == "float16-le-xfastest")
        sourceValueType = ImageValueType::Float16;
    else
        throw std::invalid_argument("当前RAW入口仅支持 float32/uint16/float16 单分量无头数据");
    if (options.datasetId.empty() || options.datasetId.size() > imageDatasetIdByteLimit)
        throw std::invalid_argument("真实输入需要有效dataset-id");
    if ((isAudit || !options.inputDigest.empty())
        && (options.inputDigest.size() != 64
            || !std::all_of(options.inputDigest.begin(), options.inputDigest.end(), [](unsigned char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
            }))) throw std::invalid_argument("input-digest必须为64位SHA256；仓内审计脚本会核对实际内容");
    HostLoadRequest request;
    request.filePath = options.inputPath;
    request.geometry.dimensions = options.dimensions;
    request.geometry.spacing = *options.spacing;
    request.geometry.origin = *options.origin;
    request.geometry.direction = *options.direction;
    request.metadata.identity.datasetId = options.datasetId;
    request.metadata.source.kind = isTiffSeries ? ImageSourceKind::TiffSeries : ImageSourceKind::RawFile;
    request.metadata.source.uri = request.filePath;
    request.metadata.sourceValueType = sourceValueType;
    if (!options.inputDigest.empty()) request.metadata.source.digest = "sha256:" + options.inputDigest;
    request.metadata.attributes = {
        {"input-coordinate-frame", std::string{"LPS"}},
        {"input-geometry-unit", std::string{"mm"}},
        {"input-storage", options.inputFormat}
    };
    // direction正交、尺寸溢出和metadata完整性仍由Host既有加载边界最终检查。
    return request;
}

bool GetFeatureInputValid(const HostLoadRequest& request, const ImageDescriptor& descriptor)
{
    // TIFF 序列保留文件头的标量类型（如 UInt16），不经过 RAW 的 float32 统一；
    // 两种入口都要求单分量，且 descriptor 的标量宽度必须与声明类型一致。
    const bool tiffSeries = request.metadata.source.kind == ImageSourceKind::TiffSeries;
    const auto expectedValueBytes = tiffSeries
        ? GetImageValueBytes(descriptor.valueType) : sizeof(float);
    const bool valueTypeValid = tiffSeries
        ? (expectedValueBytes != 0 && descriptor.componentBytes == expectedValueBytes)
        : (descriptor.valueType == ImageValueType::Float32 && descriptor.componentBytes == sizeof(float));
    if (descriptor.dims != request.geometry.dimensions || !valueTypeValid
        || descriptor.componentCount != 1
        || descriptor.metadata.identity.datasetId != request.metadata.identity.datasetId
        || descriptor.metadata.source.kind != request.metadata.source.kind
        || descriptor.metadata.source.uri != request.metadata.source.uri
        || descriptor.metadata.scalar.quantity != request.metadata.scalar.quantity
        || descriptor.metadata.scalar.unit != request.metadata.scalar.unit
        || descriptor.metadata.scalar.slope != request.metadata.scalar.slope
        || descriptor.metadata.scalar.intercept != request.metadata.scalar.intercept
        || descriptor.metadata.scalar.noData != request.metadata.scalar.noData
        || descriptor.metadata.source.digest != request.metadata.source.digest
        || !GetDataRevisionRefValid(descriptor.dataRevision)) return false;
    for (const auto& expected : request.metadata.attributes) {
        const auto found = std::find_if(descriptor.metadata.attributes.begin(), descriptor.metadata.attributes.end(),
            [&](const auto& actual) { return actual.key == expected.key && actual.value == expected.value; });
        if (found == descriptor.metadata.attributes.end()) return false;
    }
    std::uint64_t expectedBytes = sizeof(float);
    for (std::size_t axis = 0; axis < 3; ++axis) {
        if (descriptor.dims[axis] <= 0
            || expectedBytes > std::numeric_limits<std::uint64_t>::max() / static_cast<std::uint64_t>(descriptor.dims[axis]))
            return false;
        expectedBytes *= static_cast<std::uint64_t>(descriptor.dims[axis]);
        if (descriptor.extent[axis * 2] != 0 || descriptor.extent[axis * 2 + 1] != descriptor.dims[axis] - 1
            || descriptor.spacing[axis] != static_cast<double>(request.geometry.spacing[axis])) return false;
    }
    // TIFF 序列的源字节数是各文件大小之和，不等于加载后 float32 存储字节数；
    // 只要求源字节数非零，RAW 仍按精确文件长度核对。
    if (request.metadata.source.kind == ImageSourceKind::TiffSeries) {
        if (descriptor.metadata.source.byteSize == 0) return false;
    } else if (descriptor.metadata.source.byteSize != expectedBytes) return false;
    // 从8个角点核对物理位置：Host RAW加载翻转X/Y索引，再由LPS变换到RAS。
    // 这是仓内验收断言，不对请求执行第二次几何转换。
    for (int corner = 0; corner < 8; ++corner) {
        std::array<double, 3> index{}, source{};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            index[axis] = (corner & (1 << axis)) ? descriptor.dims[axis] - 1 : 0;
            source[axis] = axis < 2 ? descriptor.dims[axis] - 1 - index[axis] : index[axis];
        }
        for (std::size_t row = 0; row < 3; ++row) {
            double expected = request.geometry.origin[row], actual = descriptor.origin[row];
            for (std::size_t axis = 0; axis < 3; ++axis) {
                expected += request.geometry.direction[row * 3 + axis] * request.geometry.spacing[axis] * source[axis];
                actual += descriptor.direction[row * 3 + axis] * descriptor.spacing[axis] * index[axis];
            }
            if (row < 2) expected = -expected;
            if (!std::isfinite(actual) || !std::isfinite(expected)
                || std::abs(actual - expected) > 1e-7 * std::max(1.0, std::abs(expected))) return false;
        }
    }
    return true;
}
