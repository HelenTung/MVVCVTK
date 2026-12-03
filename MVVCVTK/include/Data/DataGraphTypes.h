#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using DataGeneration = std::uint64_t;
using DataCommitId = std::uint64_t;
using DataBindingRevision = std::uint64_t;

enum class ImageValueType : std::uint8_t {
    Unknown,
    Int8,
    UInt8,
    Int16,
    UInt16,
    Int32,
    UInt32,
    Int64,
    UInt64,
    Float32,
    Float64,
    // 仅用于声明源文件类型（ImageMetadata::sourceValueType）；加载后内部统一为 Float32，
    // 载荷/算法不接受 Float16 作为存储类型。追加在末尾以保持既有枚举数值不变。
    Float16
};

inline std::size_t GetImageValueBytes(
    const ImageValueType valueType) noexcept
{
    switch (valueType) {
    case ImageValueType::Int8:
    case ImageValueType::UInt8:
        return 1;
    case ImageValueType::Int16:
    case ImageValueType::UInt16:
    case ImageValueType::Float16:
        return 2;
    case ImageValueType::Int32:
    case ImageValueType::UInt32:
    case ImageValueType::Float32:
        return 4;
    case ImageValueType::Int64:
    case ImageValueType::UInt64:
    case ImageValueType::Float64:
        return 8;
    case ImageValueType::Unknown:
    default:
        return 0;
    }
}

// Primary render input binding. Image reads require an ImageGrid3D target.
inline constexpr std::string_view primaryVolumeBinding =
    "session.primary.volume";

struct DataEntityId final {
    std::array<std::uint8_t, 16> bytes{};
};

inline bool operator==(
    const DataEntityId& left,
    const DataEntityId& right) noexcept
{
    return left.bytes == right.bytes;
}

inline bool operator!=(
    const DataEntityId& left,
    const DataEntityId& right) noexcept
{
    return !(left == right);
}

inline bool operator<(
    const DataEntityId& left,
    const DataEntityId& right) noexcept
{
    return left.bytes < right.bytes;
}

inline bool GetDataEntityIdValid(const DataEntityId& value) noexcept
{
    for (const auto byte : value.bytes) {
        if (byte != 0) return true;
    }
    return false;
}

struct DataRevisionRef final {
    DataEntityId entityId;
    DataGeneration generation = 0;
};

inline bool operator==(
    const DataRevisionRef& left,
    const DataRevisionRef& right) noexcept
{
    return left.entityId == right.entityId
        && left.generation == right.generation;
}

inline bool operator!=(
    const DataRevisionRef& left,
    const DataRevisionRef& right) noexcept
{
    return !(left == right);
}

inline bool operator<(
    const DataRevisionRef& left,
    const DataRevisionRef& right) noexcept
{
    return left.entityId < right.entityId
        || (!(right.entityId < left.entityId)
            && left.generation < right.generation);
}

inline bool GetDataRevisionRefValid(
    const DataRevisionRef& value) noexcept
{
    return GetDataEntityIdValid(value.entityId)
        && value.generation != 0;
}

// 退役/释放被仍在使用的读取或渲染资源阻塞时的诊断项；纯值，不持有资源。
struct DataLifetimeBlocker final {
    DataRevisionRef revision;
    std::string owner;
};

struct DataTypeId final {
    std::string name;
    std::uint32_t schemaVersion = 1;
};

inline bool operator==(
    const DataTypeId& left,
    const DataTypeId& right) noexcept
{
    return left.name == right.name
        && left.schemaVersion == right.schemaVersion;
}

inline bool operator!=(
    const DataTypeId& left,
    const DataTypeId& right) noexcept
{
    return !(left == right);
}

inline bool operator<(
    const DataTypeId& left,
    const DataTypeId& right) noexcept
{
    return left.name < right.name
        || (left.name == right.name
            && left.schemaVersion < right.schemaVersion);
}

inline bool GetDataTypeIdValid(const DataTypeId& value) noexcept
{
    return !value.name.empty() && value.schemaVersion != 0;
}

// 普通 Host 目录/图像查询使用的稳定值标识，不要求包含可信 payload 契约。
namespace DataTypes {
inline const DataTypeId imageGrid3D{"org.mvvcvtk.image-grid-3d", 1};
}

struct DataFacetId final {
    std::string name;
};

inline bool operator==(
    const DataFacetId& left,
    const DataFacetId& right) noexcept
{
    return left.name == right.name;
}

inline bool operator!=(
    const DataFacetId& left,
    const DataFacetId& right) noexcept
{
    return !(left == right);
}

inline bool operator<(
    const DataFacetId& left,
    const DataFacetId& right) noexcept
{
    return left.name < right.name;
}

struct DataInputRef final {
    std::string role;
    DataRevisionRef source;
};

struct DataProvenance final {
    std::string producerId;
    std::string operationId;
    std::string algorithmVersion;
    std::string canonicalParameters;
};

struct DataBinding final {
    std::string name;
    std::optional<DataRevisionRef> target;
    DataBindingRevision revision = 0;
};

struct DataQuery final {
    std::optional<DataEntityId> entityId;
    std::optional<DataTypeId> type;
    std::optional<DataFacetId> facet;
    std::optional<DataRevisionRef> input;
    std::string inputRole;
    std::string producerId;
    std::size_t limit = 0;
};

enum class DataRelationStatus : std::uint8_t {
    Unknown,
    ValidForItsInputs,
    OutOfDateRelativeToCurrentBinding
};

struct ProjectDataSnapshot final {
    DataCommitId commitId = 0;
    std::vector<DataBinding> bindings;
};

enum class DataReleaseOutcome : std::uint8_t {
    Released,
    StillInUse,
    NotFound,
    Rejected
};

struct DataReleaseResult final {
    DataReleaseOutcome outcome = DataReleaseOutcome::Rejected;
    std::string message;
};
