#pragma once
// 仅测试用途：Wall 输入指纹 + 完整结果导出 + r3 固定 16 点抽样。
// 本头只被 test/WallThickness 的测试源 include；不进 install 闭包、不被公开头引用，
// 产品源码不读取任何环境变量（开关只在本测试代码中读取）。
//
// 协议：WALL_CPU_ROI_PROTOCOL_R3_20261114.md（SHA 4E05536F…）
// 规范化：见 WALL_INPUT_OBSERVATION_DESIGN_140_20261114.md §3/§8（v3）。

#include "Data/DataPayloads.h"
#include "Host/WallThicknessHostFeature.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace WallInputFingerprint
{
// ---------- SHA-256（测试内最小实现） ----------
class Sha256 final
{
  public:
    void Update(const void *data, std::size_t size)
    {
        const auto *p = static_cast<const std::uint8_t *>(data);
        m_total += size;
        while (size)
        {
            const auto take = std::min<std::size_t>(size, 64 - m_fill);
            std::copy(p, p + take, m_block.begin() + static_cast<std::ptrdiff_t>(m_fill));
            m_fill += take; p += take; size -= take;
            if (m_fill == 64) { Transform(); m_fill = 0; }
        }
    }
    std::array<std::uint8_t, 32> Finish()
    {
        const std::uint64_t bits = m_total * 8ULL;
        const std::uint8_t pad = 0x80;
        Update(&pad, 1);
        const std::uint8_t zero = 0;
        while (m_fill != 56) Update(&zero, 1);
        std::uint8_t length[8];
        for (int i = 0; i < 8; ++i) length[i] = static_cast<std::uint8_t>((bits >> (56 - 8 * i)) & 0xffU);
        Update(length, 8);
        std::array<std::uint8_t, 32> out{};
        for (int i = 0; i < 8; ++i)
        {
            out[4 * i + 0] = static_cast<std::uint8_t>((m_state[i] >> 24) & 0xffU);
            out[4 * i + 1] = static_cast<std::uint8_t>((m_state[i] >> 16) & 0xffU);
            out[4 * i + 2] = static_cast<std::uint8_t>((m_state[i] >> 8) & 0xffU);
            out[4 * i + 3] = static_cast<std::uint8_t>(m_state[i] & 0xffU);
        }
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
        {
            w[i] = (std::uint32_t(m_block[4*i]) << 24) | (std::uint32_t(m_block[4*i+1]) << 16)
                 | (std::uint32_t(m_block[4*i+2]) << 8) | std::uint32_t(m_block[4*i+3]);
        }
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
inline std::string Sha256Hex(const void *data, std::size_t size)
{
    Sha256 sha; sha.Update(data, size); return Hex(sha.Finish());
}
inline std::string Sha256Hex(const std::vector<std::uint8_t> &bytes)
{
    return Sha256Hex(bytes.data(), bytes.size());
}

// ---------- 规范流 ----------
class Canonical final
{
  public:
    void U8(std::uint8_t v) { m_bytes.push_back(v); }
    void U32(std::uint32_t v) { for (int i = 0; i < 4; ++i) m_bytes.push_back(std::uint8_t((v >> (8*i)) & 0xffU)); }
    void U64(std::uint64_t v) { for (int i = 0; i < 8; ++i) m_bytes.push_back(std::uint8_t((v >> (8*i)) & 0xffU)); }
    void I32(std::int32_t v) { U32(static_cast<std::uint32_t>(v)); }
    void F64(double v) { std::uint64_t bits = 0; std::memcpy(&bits, &v, sizeof(bits)); U64(bits); }
    void Str(const std::string &s) { U32(static_cast<std::uint32_t>(s.size())); Append(s.data(), s.size()); }
    void Bytes(const void *data, std::size_t size) { U64(static_cast<std::uint64_t>(size)); Append(data, size); }
    const std::vector<std::uint8_t> &Data() const { return m_bytes; }
  private:
    void Append(const void *data, std::size_t size)
    {
        const auto *p = static_cast<const std::uint8_t *>(data);
        m_bytes.insert(m_bytes.end(), p, p + size);
    }
    std::vector<std::uint8_t> m_bytes;
};

inline bool Enabled()
{
    const char *path = std::getenv("MVVCVTK_WALL_INPUT_FINGERPRINT");
    return path != nullptr && *path != '\0';
}
inline std::string OutputPath()
{
    const char *path = std::getenv("MVVCVTK_WALL_INPUT_FINGERPRINT");
    return path ? std::string(path) : std::string();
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
    default: return "Int64";
    }
}

// 输入指纹：返回 JSON 文本并填充 fingerprint；失败返回空串并设置 error。
inline std::string BuildInputFingerprint(const DataGraphSnapshot &graph, const ThicknessInput &input,
    const ThicknessParams &params, const std::optional<ThicknessEvaluation> &evaluation,
    const std::string &caseSeed, std::string &fingerprint, std::string &error)
{
    fingerprint.clear();
    if (!graph.view) { error = "no data graph"; return {}; }
    const auto sourceData = graph.view->GetData(input.source);
    const auto labelsData = graph.view->GetData(input.labels);
    const auto meshData = graph.view->GetData(input.mesh);
    const auto source = sourceData ? std::dynamic_pointer_cast<const ImageGrid3DPayload>(sourceData->payload) : nullptr;
    const auto labels = labelsData ? std::dynamic_pointer_cast<const LabelMap3DPayload>(labelsData->payload) : nullptr;
    const auto mesh = meshData ? std::dynamic_pointer_cast<const SurfaceMeshPayload>(meshData->payload) : nullptr;
    if (!source || !labels || !mesh) { error = "input payload types differ"; return {}; }
    if (source->GetComponentCount() != 1) { error = "source component count != 1"; return {}; }
    if (params.evaluationRoi) { error = "evaluationRoi must be absent for this protocol"; return {}; }

    const auto &g = source->GetGeometry();
    const auto &lg = labels->GetGeometry();
    const auto &values = source->GetValues();
    const auto &mask = source->GetValidityMask();
    const auto sourceBytes = values ? values->size() : 0;
    const auto expectedBytes = std::size_t(TypeSize(source->GetValueType())) *
        std::size_t(g.dimensions[0]) * std::size_t(g.dimensions[1]) * std::size_t(g.dimensions[2]);
    if (!values || sourceBytes != expectedBytes) { error = "source scalar bytes mismatch"; return {}; }

    Canonical c;
    c.Str("mvvcvtk-wall-input-fingerprint-v3");
    c.Str(caseSeed);
    // params
    c.F64(params.maxDistance); c.F64(params.sampleSpacing); c.F64(params.maxBoundaryError);
    c.F64(params.coneAngleDegrees); c.U32(params.directionCount);
    c.U8(params.materialThreshold ? 1 : 0); if (params.materialThreshold) c.F64(*params.materialThreshold);
    c.U8(static_cast<std::uint8_t>(params.boundaryPolicy));
    c.U8(static_cast<std::uint8_t>(params.unit));
    c.U32(static_cast<std::uint32_t>(params.materialLabels.size()));
    for (const auto label : params.materialLabels) c.I32(static_cast<std::int32_t>(label));
    c.U8(params.evaluationBounds ? 1 : 0);
    if (params.evaluationBounds) for (const auto v : *params.evaluationBounds) c.F64(v);
    c.U8(evaluation ? 1 : 0);
    const ThicknessEvaluation eval = evaluation.value_or(ThicknessEvaluation{});
    c.F64(eval.lower); c.F64(eval.upper);
    c.F64(eval.histogramRange[0]); c.F64(eval.histogramRange[1]);
    c.U32(static_cast<std::uint32_t>(eval.histogramBins)); c.F64(eval.minRegionArea);
    // source
    for (const auto v : g.extent) c.I32(v);
    for (const auto v : g.dimensions) c.I32(v);
    for (const auto v : g.spacing) c.F64(v);
    for (const auto v : g.origin) c.F64(v);
    for (const auto v : g.direction) c.F64(v);
    c.Str(g.coordinateFrame);
    c.U8(static_cast<std::uint8_t>(source->GetValueType()));
    c.U32(static_cast<std::uint32_t>(source->GetComponentCount()));
    c.Bytes(values->data(), values->size());
    c.U8(mask ? 1 : 0);
    if (mask) c.Bytes(mask->data(), mask->size());
    // labels
    c.U8(static_cast<std::uint8_t>(labels->GetValueType()));
    c.U64(labels->GetValueCount());
    if (labels->GetValueCount())
    {
        const auto *lp = static_cast<const std::uint8_t *>(labels->GetValueData());
        c.Bytes(lp, labels->GetValueCount() * TypeSize(labels->GetValueType()));
        for (const auto v : lg.extent) c.I32(v);
        for (const auto v : lg.dimensions) c.I32(v);
        for (const auto v : lg.spacing) c.F64(v);
        for (const auto v : lg.origin) c.F64(v);
        for (const auto v : lg.direction) c.F64(v);
        c.Str(lg.coordinateFrame);
    }
    // mesh
    c.Str(mesh->GetCoordinateFrame());
    auto appendArray = [&c](const auto &arr, std::size_t elementSize) -> bool {
        std::uint64_t count = static_cast<std::uint64_t>(arr.size());
        c.U64(count);
        std::size_t offset = 0;
        while (offset < arr.size())
        {
            const auto chunk = arr.GetChunk(offset, 65536);
            if (chunk.error != MeshReadError::None) return false;
            const auto bytes = chunk.values.size() * elementSize;
            c.Bytes(chunk.values.data(), bytes);
            if (chunk.nextOffset <= offset) return false;
            offset = chunk.nextOffset;
        }
        return true;
    };
    if (!appendArray(mesh->GetPointValues(), sizeof(double))) { error = "mesh point read failed"; return {}; }
    if (!appendArray(mesh->GetTriangleIndices(), sizeof(std::uint64_t))) { error = "mesh triangle read failed"; return {}; }
    auto appendFields = [&](const std::vector<MeshField> &fields) -> bool {
        c.U32(static_cast<std::uint32_t>(fields.size()));
        std::vector<std::string> names;
        for (const auto &f : fields) names.push_back(f.name);
        std::sort(names.begin(), names.end());
        if (std::adjacent_find(names.begin(), names.end()) != names.end()) return false;
        for (const auto &f : fields)
        {
            c.U32(static_cast<std::uint32_t>(f.componentCount));
            c.U32(f.activeRoles);
            c.U64(static_cast<std::uint64_t>(f.values.size()));
            c.Str(f.name);
            if (!appendArray(f.values, sizeof(double))) return false;
        }
        return true;
    };
    if (!appendFields(mesh->GetPointFields())) { error = "mesh point field read failed"; return {}; }
    if (!appendFields(mesh->GetCellFields())) { error = "mesh cell field read failed"; return {}; }

    fingerprint = Sha256Hex(c.Data());
    if (fingerprint.empty()) { error = "empty fingerprint"; return {}; }

    std::ostringstream json;
    json << "{\"schema\":\"mvvcvtk-wall-input-fingerprint-v3\""
         << ",\"caseSeed\":\"" << caseSeed << "\""
         << ",\"inputFingerprint\":\"" << fingerprint << "\""
         << ",\"sourceSha256\":\"" << Sha256Hex(values->data(), values->size()) << "\""
         << ",\"labelsSha256\":\""
         << (labels->GetValueCount() ? Sha256Hex(labels->GetValueData(),
                labels->GetValueCount() * TypeSize(labels->GetValueType())) : std::string())
         << "\""
         << ",\"maskPresent\":" << (mask ? 1 : 0)
         << ",\"maskBytes\":" << (mask ? mask->size() : 0)
         << ",\"sourceType\":\"" << TypeName(source->GetValueType()) << "\""
         << ",\"sourceBytes\":" << sourceBytes
         << ",\"extent\":[" << g.extent[0] << "," << g.extent[1] << "," << g.extent[2] << ","
         << g.extent[3] << "," << g.extent[4] << "," << g.extent[5] << "]"
         << ",\"dimensions\":[" << g.dimensions[0] << "," << g.dimensions[1] << "," << g.dimensions[2] << "]"
         << ",\"points\":" << mesh->GetPointValues().size()
         << ",\"triangles\":" << mesh->GetTriangleIndices().size()
         << "}";
    return json.str();
}

// ---------- 结果导出 + r3 固定抽样 ----------
struct Sample final
{
    std::array<int, 3> index{};
    std::array<double, 3> model{};
    double thickness = 0.0;
};
struct ResultObservation final
{
    std::string status;        // OK / INCONCLUSIVE_QUERY_SUPPORT / FAIL
    bool querySupported = false;
    std::vector<Sample> samples;
    std::string json;
};
inline std::array<double, 3> IndexToModel(const GridGeometry3D &g, const std::array<int, 3> &index)
{
    std::array<double, 3> local{};
    for (int a = 0; a < 3; ++a)
        local[a] = (double(index[a]) - double(g.extent[2 * a])) * g.spacing[a];
    std::array<double, 3> model{};
    for (int a = 0; a < 3; ++a)
        model[a] = g.origin[a] + g.direction[3*a+0] * local[0]
                 + g.direction[3*a+1] * local[1] + g.direction[3*a+2] * local[2];
    return model;
}
inline ResultObservation ExportResultAndSample(const WallThicknessHostFeature &wall,
    const ThicknessSnapshot &snap, const GridGeometry3D &geometry, std::string &error)
{
    ResultObservation out;
    if (!snap.samples || !snap.nodes) { error = "result snapshot missing"; out.status = "FAIL"; return out; }
    std::vector<const ThicknessNode *> pool;
    for (const auto &node : *snap.nodes)
    {
        const bool isPositiveFinite = std::isfinite(node.validWeight) && node.validWeight > 0.0
            && std::isfinite(node.totalWeight) && node.totalWeight > 0.0
            && std::isfinite(node.thickness) && node.thickness > 0.0;
        if (isPositiveFinite) pool.push_back(&node);
    }
    const std::size_t n = pool.size();
    if (n < 16) { out.status = "INCONCLUSIVE_QUERY_SUPPORT"; error = "filtered node count < 16"; return out; }
    std::vector<std::size_t> picks;
    for (int j = 0; j < 16; ++j)
        picks.push_back((std::size_t(std::floor(double(j) * double(n - 1) / 15.0))));
    bool allValid = true;
    for (int j = 0; j < 16; ++j)
    {
        const auto *node = pool[picks[j]];
        Sample sample;
        sample.index = node->index;
        sample.model = IndexToModel(geometry, node->index);
        sample.thickness = node->thickness;
        const ThicknessPoint point{sample.model[0], sample.model[1], sample.model[2]};
        const auto value = wall.GetThicknessValue(snap.result, point);
        if (!value || !std::isfinite(*value) || *value <= 0.0) allValid = false;
        out.samples.push_back(sample);
    }
    out.querySupported = allValid;
    out.status = allValid ? "OK" : "INCONCLUSIVE_QUERY_SUPPORT";
    std::ostringstream json;
    json << "{\"schema\":\"mvvcvtk-wall-result-observation-v1\""
         << ",\"status\":\"" << out.status << "\""
         << ",\"filteredNodes\":" << n
         << ",\"totalNodes\":" << snap.nodes->size()
         << ",\"sampleCount\":" << snap.samples->size()
         << ",\"samplesSaturate\":" << (out.samples.size() == 16 ? 1 : 0)
         << ",\"samples\":[";
    for (std::size_t i = 0; i < out.samples.size(); ++i)
    {
        const auto &s = out.samples[i];
        if (i) json << ",";
        json << "{\"index\":[" << s.index[0] << "," << s.index[1] << "," << s.index[2] << "]"
             << ",\"model\":[" << std::setprecision(17) << s.model[0] << "," << s.model[1] << "," << s.model[2] << "]"
             << ",\"thickness\":" << std::setprecision(17) << s.thickness << "}";
    }
    json << "]}";
    out.json = json.str();
    return out;
}
} // namespace WallInputFingerprint
