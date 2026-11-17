#pragma once
// 仅测试用途：Wall 输入内容指纹 + 完整结果导出 + r3 固定 core/抽样。
// 只被 test/WallThickness 测试源 include；不进 install 闭包、不被公开头引用；
// 产品源码不读取本文件的任何环境变量（开关仅测试宿主读取）。
//
// 协议：WALL_CPU_ROI_PROTOCOL_R3_20261114.md（SHA 4E05536F…）
// 修订依据：144 REVIEW_WALL_OBSERVER_16BD14DC_144_20261117.md（NO-GO 六项）。

#include "Data/DataPayloads.h"
#include "Host/WallThicknessHostFeature.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace WallInputFingerprint
{
// ---------------- SHA-256 ----------------
class Sha256 final
{
  public:
    void Update(const void *data, std::size_t size)
    {
        const auto *p = static_cast<const std::uint8_t *>(data);
        std::size_t remaining = size;
        while (remaining)
        {
            const auto take = std::min<std::size_t>(remaining, 64 - m_fill);
            std::copy(p, p + take, m_block.begin() + static_cast<std::ptrdiff_t>(m_fill));
            m_fill += take; p += take; remaining -= take;
            if (m_fill == 64) { Transform(); m_fill = 0; }
        }
        m_total += size;
    }
    std::array<std::uint8_t, 32> Finish()
    {
        const std::uint64_t bits = m_total * 8ULL;
        const std::uint8_t pad = 0x80, zero = 0;
        Update(&pad, 1);
        while (m_fill != 56) Update(&zero, 1);
        std::uint8_t length[8];
        for (int i = 0; i < 8; ++i) length[i] = static_cast<std::uint8_t>((bits >> (56 - 8 * i)) & 0xffU);
        Update(length, 8);
        std::array<std::uint8_t, 32> out{};
        for (int i = 0; i < 8; ++i)
            for (int b = 0; b < 4; ++b)
                out[4 * i + b] = static_cast<std::uint8_t>((m_state[i] >> (24 - 8 * b)) & 0xffU);
        return out;
    }
  private:
    static std::uint32_t Rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void Transform()
    {
        static constexpr std::uint32_t k[64] = {
            0x428a2f98U,0x71374491U,0xb5c0fbcfU,0xe9b5dba5U,0x3956c25bU,0x59f111f1U,0x923f82a4U,0xab1c5ed5U,
            0xd807aa98U,0x12835b01U,0x243185beU,0x550c7dc3U,0x72be5d74U,0x80deb1feU,0x9bdc06a7U,0xc19bf174U,
            0xe49b69c1U,0xefbe4786U,0x0fc19dc6U,0x240ca1ccU,0x2de92c6fU,0x4a7484aaU,0x5cb0a9dcU,0x76f988daU,
            0x983e5152U,0xa831c66dU,0xb00327c8U,0xbf597fc7U,0xc6e00bf3U,0xd5a79147U,0x06ca6351U,0x14292967U,
            0x27b70a85U,0x2e1b2138U,0x4d2c6dfcU,0x53380d13U,0x650a7354U,0x766a0abbU,0x81c2c92eU,0x92722c85U,
            0xa2bfe8a1U,0xa81a664bU,0xc24b8b70U,0xc76c51a3U,0xd192e819U,0xd6990624U,0xf40e3585U,0x106aa070U,
            0x19a4c116U,0x1e376c08U,0x2748774cU,0x34b0bcb5U,0x391c0cb3U,0x4ed8aa4aU,0x5b9cca4fU,0x682e6ff3U,
            0x748f82eeU,0x78a5636fU,0x84c87814U,0x8cc70208U,0x90befffaU,0xa4506cebU,0xbef9a3f7U,0xc67178f2U};
        std::uint32_t w[64]{};
        for (int i = 0; i < 16; ++i)
            w[i] = (std::uint32_t(m_block[4*i]) << 24) | (std::uint32_t(m_block[4*i+1]) << 16)
                 | (std::uint32_t(m_block[4*i+2]) << 8) | std::uint32_t(m_block[4*i+3]);
        for (int i = 16; i < 64; ++i)
        {
            const std::uint32_t s0 = Rotr(w[i-15],7) ^ Rotr(w[i-15],18) ^ (w[i-15] >> 3);
            const std::uint32_t s1 = Rotr(w[i-2],17) ^ Rotr(w[i-2],19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        std::uint32_t a = m_state[0], b = m_state[1], c = m_state[2], d = m_state[3];
        std::uint32_t e = m_state[4], f = m_state[5], g = m_state[6], h = m_state[7];
        for (int i = 0; i < 64; ++i)
        {
            const std::uint32_t s1 = Rotr(e,6) ^ Rotr(e,11) ^ Rotr(e,25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t t1 = h + s1 + ch + k[i] + w[i];
            const std::uint32_t s0 = Rotr(a,2) ^ Rotr(a,13) ^ Rotr(a,22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = s0 + maj;
            h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        m_state[0]+=a; m_state[1]+=b; m_state[2]+=c; m_state[3]+=d;
        m_state[4]+=e; m_state[5]+=f; m_state[6]+=g; m_state[7]+=h;
    }
    std::array<std::uint32_t, 8> m_state{0x6a09e667U,0xbb67ae85U,0x3c6ef372U,0xa54ff53aU,
                                         0x510e527fU,0x9b05688cU,0x1f83d9abU,0x5be0cd19U};
    std::array<std::uint8_t, 64> m_block{};
    std::size_t m_fill = 0;
    std::uint64_t m_total = 0;
};

inline std::string Hex(const std::array<std::uint8_t, 32> &bytes)
{
    static const char *digits = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (const auto b : bytes) { out.push_back(digits[b >> 4]); out.push_back(digits[b & 0xf]); }
    return out;
}
inline std::string ShaHex(const void *data, std::size_t size)
{
    Sha256 sha; sha.Update(data, size); return Hex(sha.Finish());
}

// ---------------- canonical primitives ----------------
inline void AppendU8(std::vector<std::uint8_t> &out, std::uint8_t v) { out.push_back(v); }
inline void AppendU32(std::vector<std::uint8_t> &out, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) out.push_back(std::uint8_t((v >> (8*i)) & 0xffU));
}
inline void AppendU64(std::vector<std::uint8_t> &out, std::uint64_t v)
{
    for (int i = 0; i < 8; ++i) out.push_back(std::uint8_t((v >> (8*i)) & 0xffU));
}
inline void AppendI32(std::vector<std::uint8_t> &out, std::int32_t v) { AppendU32(out, std::uint32_t(v)); }
inline void AppendF64(std::vector<std::uint8_t> &out, double v)
{
    std::uint64_t bits = 0; std::memcpy(&bits, &v, sizeof(bits)); AppendU64(out, bits);
}
inline void AppendStr(std::vector<std::uint8_t> &out, const std::string &s)
{
    AppendU32(out, std::uint32_t(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}

inline std::string JsonEscape(const std::string &s)
{
    std::string out;
    for (const char c : s)
    {
        switch (c)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20)
            {
                char buf[8]{}; std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
                out += buf;
            }
            else out.push_back(c);
        }
    }
    return out;
}

inline std::size_t TypeSize(ImageValueType type)
{
    switch (type)
    {
    case ImageValueType::Int8: case ImageValueType::UInt8: return 1;
    case ImageValueType::Int16: case ImageValueType::UInt16: return 2;
    case ImageValueType::Int32: case ImageValueType::UInt32: case ImageValueType::Float32: return 4;
    default: return 8;
    }
}
inline std::string TypeName(ImageValueType type)
{
    switch (type)
    {
    case ImageValueType::Int8: return "Int8";
    case ImageValueType::UInt8: return "UInt8";
    case ImageValueType::Int16: return "Int16";
    case ImageValueType::UInt16: return "UInt16";
    case ImageValueType::Int32: return "Int32";
    case ImageValueType::UInt32: return "UInt32";
    case ImageValueType::Float32: return "Float32";
    case ImageValueType::Float64: return "Float64";
    case ImageValueType::Int64: return "Int64";
    default: return "UInt64";
    }
}

// ---------------- options（测试宿主读取；产品不读） ----------------
struct CoreBounds final
{
    bool hasCore = false;
    std::array<std::int32_t, 3> min{};
    std::array<std::int32_t, 3> max{};
};
struct Options final
{
    std::string outputPrefix;
    std::string caseSeed;
    CoreBounds core;
};
inline bool ParseTriple(const char *text, std::array<std::int32_t, 3> &out)
{
    if (!text) return false;
    std::istringstream stream(text);
    char comma1 = 0, comma2 = 0;
    return bool(stream >> out[0] >> comma1 >> out[1] >> comma2 >> out[2]) &&
        comma1 == ',' && comma2 == ',';
}
inline Options LoadOptions()
{
    Options options;
    if (const char *prefix = std::getenv("MVVCVTK_WALL_INPUT_FINGERPRINT")) options.outputPrefix = prefix;
    if (const char *seed = std::getenv("MVVCVTK_WALL_CASE_SEED")) options.caseSeed = seed;
    std::array<std::int32_t, 3> lo{}, hi{};
    if (ParseTriple(std::getenv("MVVCVTK_WALL_CORE_MIN"), lo) &&
        ParseTriple(std::getenv("MVVCVTK_WALL_CORE_MAX"), hi))
    {
        options.core.hasCore = true; options.core.min = lo; options.core.max = hi;
    }
    return options;
}
inline bool Enabled() { return !LoadOptions().outputPrefix.empty(); }

// 模型坐标：p[a]=origin[a]+Σ_k direction[a*3+k]*spacing[k]*index[k]（k 固定 0..2，不减 extent）。
inline std::array<double, 3> IndexToModel(const GridGeometry3D &g, const std::array<int, 3> &index)
{
    std::array<double, 3> model{};
    for (int a = 0; a < 3; ++a)
    {
        double sum = 0.0;
        for (int k = 0; k < 3; ++k) sum += g.direction[a*3+k] * g.spacing[k] * double(index[k]);
        model[a] = g.origin[a] + sum;
    }
    return model;
}

// 流式喂入 MeshReadArray：总元素数一次写入，值按存储顺序；chunk 边界不影响字节流。
template <class T>
inline bool FeedMeshValues(Sha256 &sha, const MeshReadArray<T> &array, std::string &error)
{
    std::size_t offset = 0;
    while (offset < array.size())
    {
        const auto chunk = array.GetChunk(offset, 65536);
        if (chunk.error != MeshReadError::None) { error = "mesh chunk read failed"; return false; }
        sha.Update(chunk.values.data(), chunk.values.size() * sizeof(T));
        if (chunk.nextOffset <= offset) { error = "mesh chunk did not advance"; return false; }
        offset = chunk.nextOffset;
    }
    return true;
}

// ---------------- 输入内容指纹 ----------------
inline bool BuildInputFingerprint(const DataGraphSnapshot &graph, const ThicknessInput &input,
    const ThicknessParams &params, const std::optional<ThicknessEvaluation> &evaluation,
    std::string &fingerprint, std::string &json, std::string &error)
{
    fingerprint.clear(); json.clear();
    if (!graph.view) { error = "no data graph"; return false; }
    const auto sourceData = graph.view->GetData(input.source);
    const auto labelsData = graph.view->GetData(input.labels);
    const auto meshData = graph.view->GetData(input.mesh);
    const auto source = sourceData ? std::dynamic_pointer_cast<const ImageGrid3DPayload>(sourceData->payload) : nullptr;
    const auto labels = labelsData ? std::dynamic_pointer_cast<const LabelMap3DPayload>(labelsData->payload) : nullptr;
    const auto mesh = meshData ? std::dynamic_pointer_cast<const SurfaceMeshPayload>(meshData->payload) : nullptr;
    if (!source || !labels || !mesh) { error = "input payload types differ"; return false; }
    if (source->GetComponentCount() != 1) { error = "source component count != 1"; return false; }
    if (params.evaluationRoi) { error = "evaluationRoi must be absent for this protocol"; return false; }

    const auto &g = source->GetGeometry();
    const auto &lg = labels->GetGeometry();
    const auto &values = source->GetValues();
    const auto &mask = source->GetValidityMask();
    if (!values) { error = "source scalars missing"; return false; }
    const std::uint64_t expectedBytes = std::uint64_t(TypeSize(source->GetValueType())) *
        std::uint64_t(g.dimensions[0]) * std::uint64_t(g.dimensions[1]) * std::uint64_t(g.dimensions[2]);
    if (values->size() != expectedBytes) { error = "source scalar bytes mismatch"; return false; }

    std::vector<std::uint8_t> c;
    AppendStr(c, "mvvcvtk-wall-input-fingerprint-v4");
    // params（不含 seed/outputPath）
    AppendF64(c, params.maxDistance); AppendF64(c, params.sampleSpacing);
    AppendF64(c, params.maxBoundaryError); AppendF64(c, params.coneAngleDegrees);
    AppendU32(c, params.directionCount);
    AppendU8(c, params.materialThreshold ? 1 : 0);
    if (params.materialThreshold) AppendF64(c, *params.materialThreshold);
    AppendU8(c, std::uint8_t(params.boundaryPolicy));
    // input（unit/materialLabels 属于 ThicknessInput）
    AppendU8(c, std::uint8_t(input.unit));
    AppendU32(c, std::uint32_t(input.materialLabels.size()));
    for (const auto label : input.materialLabels) AppendU64(c, label);
    AppendU8(c, params.evaluationBounds ? 1 : 0);
    if (params.evaluationBounds) for (const auto v : *params.evaluationBounds) AppendF64(c, v);
    AppendU8(c, evaluation ? 1 : 0);
    const ThicknessEvaluation eval = evaluation.value_or(ThicknessEvaluation{});
    AppendF64(c, eval.lower); AppendF64(c, eval.upper);
    AppendF64(c, eval.histogramRange[0]); AppendF64(c, eval.histogramRange[1]);
    AppendU32(c, std::uint32_t(eval.histogramBins)); AppendF64(c, eval.minRegionArea);
    // source
    for (const auto v : g.extent) AppendI32(c, v);
    for (const auto v : g.dimensions) AppendI32(c, v);
    for (const auto v : g.spacing) AppendF64(c, v);
    for (const auto v : g.origin) AppendF64(c, v);
    for (const auto v : g.direction) AppendF64(c, v);
    AppendStr(c, g.coordinateFrame);
    AppendU8(c, std::uint8_t(source->GetValueType()));
    AppendU32(c, std::uint32_t(source->GetComponentCount()));
    AppendU64(c, values->size());
    AppendU8(c, mask ? 1 : 0);
    if (mask) { AppendU64(c, mask->size()); }
    // labels
    AppendU8(c, std::uint8_t(labels->GetValueType()));
    AppendU64(c, labels->GetValueCount());
    for (const auto v : lg.extent) AppendI32(c, v);
    for (const auto v : lg.dimensions) AppendI32(c, v);
    for (const auto v : lg.spacing) AppendF64(c, v);
    for (const auto v : lg.origin) AppendF64(c, v);
    for (const auto v : lg.direction) AppendF64(c, v);
    AppendStr(c, lg.coordinateFrame);

    // mesh 元信息（计数与字段布局）先进入 meta，再按固定顺序喂原始字节。
    const std::uint64_t pointCount = std::uint64_t(mesh->GetPointValues().size());
    const std::uint64_t triangleCount = std::uint64_t(mesh->GetTriangleIndices().size());
    AppendStr(c, mesh->GetCoordinateFrame());
    AppendU64(c, pointCount);
    AppendU64(c, triangleCount);
    std::vector<std::string> names;
    for (const auto &f : mesh->GetPointFields()) names.push_back(f.name);
    std::sort(names.begin(), names.end());
    if (std::adjacent_find(names.begin(), names.end()) != names.end())
    { error = "duplicate point field name"; return false; }
    AppendU32(c, std::uint32_t(mesh->GetPointFields().size()));
    for (const auto &f : mesh->GetPointFields())
    {
        AppendStr(c, f.name); AppendU32(c, std::uint32_t(f.componentCount));
        AppendU32(c, f.activeRoles); AppendU64(c, std::uint64_t(f.values.size()));
    }
    AppendU32(c, std::uint32_t(mesh->GetCellFields().size()));
    for (const auto &f : mesh->GetCellFields())
    {
        AppendStr(c, f.name); AppendU32(c, std::uint32_t(f.componentCount));
        AppendU32(c, f.activeRoles); AppendU64(c, std::uint64_t(f.values.size()));
    }

    // 固定哈希顺序：meta → source → mask → labels → mesh points → triangles → point fields → cell fields
    Sha256 sha;
    sha.Update(c.data(), c.size());
    sha.Update(values->data(), values->size());
    if (mask) sha.Update(mask->data(), mask->size());
    if (labels->GetValueCount())
        sha.Update(labels->GetValueData(), labels->GetValueCount() * TypeSize(labels->GetValueType()));
    if (!FeedMeshValues(sha, mesh->GetPointValues(), error)) return false;
    if (!FeedMeshValues(sha, mesh->GetTriangleIndices(), error)) return false;
    for (const auto &f : mesh->GetPointFields())
        if (!FeedMeshValues(sha, f.values, error)) return false;
    for (const auto &f : mesh->GetCellFields())
        if (!FeedMeshValues(sha, f.values, error)) return false;
    fingerprint = Hex(sha.Finish());
    if (fingerprint.empty()) { error = "empty fingerprint"; return false; }

    std::ostringstream out;
    out << "{\"schema\":\"mvvcvtk-wall-input-fingerprint-v4\""
        << ",\"inputFingerprint\":\"" << fingerprint << "\""
        << ",\"sourceSha256\":\"" << ShaHex(values->data(), values->size()) << "\""
        << ",\"maskPresent\":" << (mask ? 1 : 0)
        << ",\"maskBytes\":" << (mask ? mask->size() : 0)
        << ",\"labelsType\":\"" << TypeName(labels->GetValueType()) << "\""
        << ",\"labelsCount\":" << labels->GetValueCount()
        << ",\"sourceType\":\"" << TypeName(source->GetValueType()) << "\""
        << ",\"sourceBytes\":" << values->size()
        << ",\"extent\":[" << g.extent[0] << "," << g.extent[1] << "," << g.extent[2] << ","
        << g.extent[3] << "," << g.extent[4] << "," << g.extent[5] << "]"
        << ",\"points\":" << pointCount << ",\"triangles\":" << triangleCount
        << "}";
    json = out.str();
    return true;
}

// ---------------- 结果观察（完整 nodes/samples + r3 抽样） ----------------
struct SamplePoint final
{
    std::array<std::int32_t, 3> index{};
    std::array<double, 3> model{};
    double nodeThickness = 0.0;
    bool queryPresent = false;
    double queryValue = 0.0;
    std::uint64_t queryBits = 0;
};
struct Observation final
{
    std::string status;      // OK / INCONCLUSIVE_QUERY_SUPPORT / FAIL
    std::string json;
    std::vector<SamplePoint> samples;
    std::uint64_t nodeCount = 0, sampleCount = 0, candidateCount = 0;
    std::uint64_t rejectedIndexInvalid = 0, rejectedNonPositive = 0, rejectedOutsideCore = 0;
    std::string nodesSha, samplesSha, candidatesSha;
    std::vector<std::uint64_t> ranks;
};

inline bool WriteFileAtomically(const std::string &path, const std::vector<std::uint8_t> &bytes, std::string &error)
{
    const std::string temp = path + ".tmp";
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    if (!file) { error = "cannot open " + temp; return false; }
    if (!bytes.empty()) file.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
    file.flush();
    if (!file) { error = "write failed " + temp; return false; }
    file.close();
    if (std::rename(temp.c_str(), path.c_str()) != 0) { error = "rename failed " + temp; return false; }
    return true;
}
// 流式写二进制并同步喂 SHA
class StreamFile final
{
  public:
    bool Open(const std::string &path, std::string &error)
    {
        m_path = path; m_temp = path + ".tmp";
        m_file.open(m_temp, std::ios::binary | std::ios::trunc);
        if (!m_file) { error = "cannot open " + m_temp; return false; }
        return true;
    }
    void Write(const void *data, std::size_t size)
    {
        if (!size) return;
        m_file.write(static_cast<const char *>(data), std::streamsize(size));
        m_sha.Update(data, size);
    }
    bool Close(std::string &shaOut, std::string &error)
    {
        m_file.flush();
        if (!m_file) { error = "write failed " + m_temp; return false; }
        m_file.close();
        if (std::rename(m_temp.c_str(), m_path.c_str()) != 0) { error = "rename failed " + m_temp; return false; }
        shaOut = Hex(m_sha.Finish());
        return true;
    }
  private:
    std::string m_path, m_temp;
    std::ofstream m_file;
    Sha256 m_sha;
};

inline bool ExportResultObservation(const WallThicknessHostFeature &wall, const ThicknessSnapshot &snap,
    const GridGeometry3D &geometry, const CoreBounds &core, const std::string &outputPrefix,
    Observation &out, std::string &error)
{
    out = Observation{};
    out.status = "FAIL";
    if (!snap.nodes || !snap.samples) { error = "result snapshot missing"; return false; }
    const auto &g = geometry;
    const auto insideExtent = [&g](const std::array<int, 3> &index) {
        for (int a = 0; a < 3; ++a)
            if (index[a] < g.extent[2*a] || index[a] > g.extent[2*a+1]) return false;
        return true;
    };
    const auto insideCore = [&core](const std::array<int, 3> &index) {
        if (!core.hasCore) return true;
        for (int a = 0; a < 3; ++a)
            if (index[a] < core.min[a] || index[a] > core.max[a]) return false;
        return true;
    };

    // 1) 节点顺序校验：必须有序列、index 字典序严格递增（无重复）
    out.nodeCount = snap.nodes->size();
    for (std::size_t i = 1; i < snap.nodes->size(); ++i)
    {
        const auto &a = (*snap.nodes)[i-1].index;
        const auto &b = (*snap.nodes)[i].index;
        if (!(a < b) && !(b < a)) { error = "duplicate node index"; return false; }
        if (!(a < b)) { error = "nodes not sorted by index"; return false; }
    }

    // 2) 完整 nodes 规范流
    StreamFile nodes;
    if (!nodes.Open(outputPrefix + ".nodes.bin", error)) return false;
    for (const auto &node : *snap.nodes)
    {
        std::uint8_t buf[36]{};
        std::memcpy(buf + 0, &node.index[0], 4);
        std::memcpy(buf + 4, &node.index[1], 4);
        std::memcpy(buf + 8, &node.index[2], 4);
        std::memcpy(buf + 12, &node.validWeight, 8);
        std::memcpy(buf + 20, &node.totalWeight, 8);
        std::memcpy(buf + 28, &node.thickness, 8);
        nodes.Write(buf, sizeof(buf));
    }
    if (!nodes.Close(out.nodesSha, error)) return false;

    // 3) 完整 samples 规范流（固定字段序，无 padding）
    StreamFile samples;
    if (!samples.Open(outputPrefix + ".samples.bin", error)) return false;
    out.sampleCount = snap.samples->size();
    for (const auto &sample : *snap.samples)
    {
        std::uint8_t buf[121]{};
        std::memcpy(buf + 0, &sample.sourceTriangle, 8);
        std::size_t offset = 8;
        for (const auto &corner : sample.barycentricCorners)
            for (double v : corner) { std::memcpy(buf + offset, &v, 8); offset += 8; }
        for (double v : sample.source) { std::memcpy(buf + offset, &v, 8); offset += 8; }
        std::memcpy(buf + offset, &sample.area, 8); offset += 8;
        std::memcpy(buf + offset, &sample.thickness, 8); offset += 8;
        buf[offset] = std::uint8_t(sample.validity);
        samples.Write(buf, sizeof(buf));
    }
    if (!samples.Close(out.samplesSha, error)) return false;

    // 4) 候选池（r3 固定规则）
    std::vector<const ThicknessNode *> pool;
    std::vector<std::uint8_t> candidateBytes;
    for (const auto &node : *snap.nodes)
    {
        if (!insideExtent(node.index)) { ++out.rejectedIndexInvalid; continue; }
        const bool positiveFinite = std::isfinite(node.validWeight) && node.validWeight > 0.0 &&
            std::isfinite(node.totalWeight) && node.totalWeight > 0.0 &&
            std::isfinite(node.thickness) && node.thickness > 0.0;
        if (!positiveFinite) { ++out.rejectedNonPositive; continue; }
        if (!insideCore(node.index)) { ++out.rejectedOutsideCore; continue; }
        pool.push_back(&node);
        AppendI32(candidateBytes, node.index[0]);
        AppendI32(candidateBytes, node.index[1]);
        AppendI32(candidateBytes, node.index[2]);
    }
    out.candidateCount = pool.size();
    out.candidatesSha = ShaHex(candidateBytes.data(), candidateBytes.size());
    if (core.hasCore == false)
    {
        // r3 要求固定 core；未提供 core 视为观察前置不完整
        out.status = "FAIL"; error = "core bounds not provided (MVVCVTK_WALL_CORE_MIN/MAX)";
        return false;
    }
    if (out.candidateCount < 16)
    {
        out.status = "INCONCLUSIVE_QUERY_SUPPORT";
        error.clear();
    }
    else
    {
        out.status = "OK";
    }

    // 5) 16 点固定秩抽样（即使 INCONCLUSIVE 也导出点表，但不补点/不重选）
    const std::size_t n = out.candidateCount;
    for (int j = 0; j < 16; ++j)
    {
        if (n == 0) break;
        const auto rank = std::uint64_t(std::floor(double(j) * double(n - 1) / 15.0));
        out.ranks.push_back(rank);
        const auto *node = pool[rank];
        SamplePoint sample;
        sample.index = {node->index[0], node->index[1], node->index[2]};
        sample.model = IndexToModel(geometry, node->index);
        sample.nodeThickness = node->thickness;
        const ThicknessPoint point{sample.model[0], sample.model[1], sample.model[2]};
        const auto value = wall.GetThicknessValue(snap.result, point);
        if (value && std::isfinite(*value) && *value > 0.0)
        {
            sample.queryPresent = true; sample.queryValue = *value;
            std::memcpy(&sample.queryBits, &sample.queryValue, sizeof(sample.queryBits));
        }
        else
        {
            out.status = "INCONCLUSIVE_QUERY_SUPPORT";
        }
        out.samples.push_back(sample);
    }

    // 6) 观察 JSON（不含 seed/outputPath；seed 由调用方另行标注）
    std::ostringstream json;
    json << std::setprecision(17)
         << "{\"schema\":\"mvvcvtk-wall-result-observation-v2\""
         << ",\"status\":\"" << out.status << "\""
         << ",\"coreApplied\":" << (core.hasCore ? 1 : 0)
         << ",\"coreMin\":[" << core.min[0] << "," << core.min[1] << "," << core.min[2] << "]"
         << ",\"coreMax\":[" << core.max[0] << "," << core.max[1] << "," << core.max[2] << "]"
         << ",\"nodeCount\":" << out.nodeCount
         << ",\"sampleCount\":" << out.sampleCount
         << ",\"candidateCount\":" << out.candidateCount
         << ",\"rejectedIndexInvalid\":" << out.rejectedIndexInvalid
         << ",\"rejectedNonPositive\":" << out.rejectedNonPositive
         << ",\"rejectedOutsideCore\":" << out.rejectedOutsideCore
         << ",\"nodesSha256\":\"" << out.nodesSha << "\""
         << ",\"samplesSha256\":\"" << out.samplesSha << "\""
         << ",\"candidatesSha256\":\"" << out.candidatesSha << "\""
         << ",\"ranks\":[";
    for (std::size_t i = 0; i < out.ranks.size(); ++i) { if (i) json << ","; json << out.ranks[i]; }
    json << "],\"samples\":[";
    for (std::size_t i = 0; i < out.samples.size(); ++i)
    {
        const auto &s = out.samples[i];
        if (i) json << ",";
        json << "{\"index\":[" << s.index[0] << "," << s.index[1] << "," << s.index[2] << "]"
             << ",\"modelBits\":[" << std::hex;
        for (int a = 0; a < 3; ++a)
        {
            std::uint64_t bits = 0; std::memcpy(&bits, &s.model[a], 8);
            if (a) json << ",";
            json << "\"" << std::setw(16) << std::setfill('0') << bits << "\"";
        }
        json << std::dec << std::setfill(' ') << "],\"model\":[";
        for (int a = 0; a < 3; ++a) { if (a) json << ","; json << s.model[a]; }
        json << "],\"nodeThickness\":" << s.nodeThickness
             << ",\"queryPresent\":" << (s.queryPresent ? 1 : 0)
             << ",\"queryValue\":" << (s.queryPresent ? s.queryValue : 0.0)
             << ",\"queryBits\":\"" << std::setw(16) << std::setfill('0') << std::hex << s.queryBits
             << std::dec << std::setfill(' ') << "\"}";
    }
    json << "]}";
    out.json = json.str();
    return true;
}
} // namespace WallInputFingerprint
