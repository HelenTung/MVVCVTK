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
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <functional>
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
// 运行时开关（仅测试宿主读取）：
//   MVVCVTK_WALL_INPUT_FINGERPRINT=<prefix>       启用观察器
//   MVVCVTK_WALL_CASE_SEED=<文本>                 仅标注，不进任何数值 hash
//   MVVCVTK_WALL_CORE_DOMAIN=ParentIJK|RoiLocalIJK 必填，显式声明坐标域
//   MVVCVTK_WALL_CORE_MIN/MAX=i,j,k               冻结 core（父体 361,99,96 / 424,162,159）
//   MVVCVTK_WALL_ROI_MIN/MAX=i,j,k                仅 ParentIJK：父 ROI（265,3,0 / 520,258,255）
//   MVVCVTK_WALL_EXPECT_DIMS=i,j,k                冻结几何期望（256,256,256）
//   MVVCVTK_WALL_EXPECT_SPACING=x,y,z             冻结几何期望（0.035,0.035,0.035）
//   MVVCVTK_WALL_EXPECT_EXTENT=x0,x1,y0,y1,z0,z1  冻结几何期望（0,255,...）
//   MVVCVTK_WALL_EXPECT_ORIGIN=x,y,z              冻结几何 origin（按 r3 case 清单）
//   MVVCVTK_WALL_EXPECT_DIRECTION=d0..d8（9 个 double）冻结几何 direction
//   MVVCVTK_WALL_EXPECT_FRAME=LPS|RAS|...         冻结几何 coordinateFrame
inline std::string ReadEnv(const char *name)
{
#ifdef _MSC_VER
    char *buffer = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&buffer, &size, name) != 0 || !buffer) return std::string();
    std::string value(buffer);
    std::free(buffer);
    return value;
#else
    const char *value = std::getenv(name);
    return value ? std::string(value) : std::string();
#endif
}
// 新尝试前失效旧完成标记/旧产物：ENOENT 视为无旧产物；其他删除失败或残留即 false。
inline bool RemoveStaleArtifact(const std::string &path, std::string &error)
{
    std::error_code ec;
    const bool existed = std::filesystem::exists(path, ec);
    if (ec)
    {
        error = "exists check failed: " + path;
        return false;
    }
    errno = 0;
    if (std::remove(path.c_str()) != 0 && errno != ENOENT)
    {
        error = "cannot remove stale artifact: " + path;
        return false;
    }
    std::error_code after;
    const bool remains = std::filesystem::exists(path, after);
    if (after || remains)
    {
        error = "stale artifact still present: " + path;
        return false;
    }
    (void)existed;
    return true;
}

// 仅测试用的故障注入开关（默认关闭）：write/flush/close/replace。
inline bool FaultActive(const char *mode)
{
    return ReadEnv("MVVCVTK_WALL_OBSERVER_FAULT") == mode;
}
// 严格解析：必须整串消费（拒绝尾随杂字符）。
inline bool ParseTriple(const std::string &text, std::array<std::int32_t, 3> &out)
{
    if (text.empty()) return false;
    std::istringstream stream(text);
    char comma1 = 0, comma2 = 0;
    if (!(stream >> out[0] >> comma1 >> out[1] >> comma2 >> out[2])) return false;
    if (comma1 != ',' || comma2 != ',') return false;
    stream >> std::ws;
    return stream.eof();
}
inline bool ParseTripleF64(const std::string &text, std::array<double, 3> &out)
{
    if (text.empty()) return false;
    std::istringstream stream(text);
    char comma1 = 0, comma2 = 0;
    if (!(stream >> out[0] >> comma1 >> out[1] >> comma2 >> out[2])) return false;
    if (comma1 != ',' || comma2 != ',') return false;
    stream >> std::ws;
    return stream.eof();
}
inline bool ParseSix(const std::string &text, std::array<std::int32_t, 6> &out)
{
    if (text.empty()) return false;
    std::istringstream stream(text);
    char commas[5]{};
    if (!(stream >> out[0])) return false;
    for (int i = 1; i < 6; ++i)
        if (!(stream >> commas[i - 1] >> out[i])) return false;
    for (const char c : commas)
        if (c != ',') return false;
    stream >> std::ws;
    return stream.eof();
}
inline bool ParseNineF64(const std::string &text, std::array<double, 9> &out)
{
    if (text.empty()) return false;
    std::istringstream stream(text);
    char commas[8]{};
    if (!(stream >> out[0])) return false;
    for (int i = 1; i < 9; ++i)
        if (!(stream >> commas[i - 1] >> out[i])) return false;
    for (const char c : commas)
        if (c != ',') return false;
    stream >> std::ws;
    return stream.eof();
}

// r3 冻结值：父体 IJK core inclusive (361,99,96)-(424,162,159)；
// 父 ROI (265,3,0)-(520,258,255)；等价 ROI 局部连续索引 [96,159]^3。
// 这些是 IJK 索引，不是模型毫米坐标。
enum class CoreDomain { None, ParentIJK, RoiLocalIJK };
struct CoreBounds final
{
    bool hasCore = false;
    CoreDomain domain = CoreDomain::None;
    std::array<std::int32_t, 3> parentMin{}, parentMax{};
    std::array<std::int32_t, 3> roiMin{}, roiMax{};     // 仅 ParentIJK 提供
    std::array<std::int32_t, 3> localMin{}, localMax{}; // 节点过滤实际使用的 ROI 局部域
    bool frozenR3 = false;                              // local == [96,159]^3
    std::string parseError;                             // 非空 => INCONCLUSIVE_INPUT_GEOMETRY
};
struct GeometryExpectation final
{
    bool hasExpectation = false;
    std::array<std::int32_t, 3> dimensions{};
    std::array<double, 3> spacing{};
    std::array<std::int32_t, 6> extent{};
    std::array<double, 3> origin{};
    std::array<double, 9> direction{};
    std::string coordinateFrame;
    std::string parseError;
};
struct Options final
{
    std::string outputPrefix;
    std::string caseSeed;
    CoreBounds core;
    GeometryExpectation geometry;
};
inline Options LoadOptions()
{
    Options options;
    options.outputPrefix = ReadEnv("MVVCVTK_WALL_INPUT_FINGERPRINT");
    options.caseSeed = ReadEnv("MVVCVTK_WALL_CASE_SEED");

    const std::string domain = ReadEnv("MVVCVTK_WALL_CORE_DOMAIN");
    const std::string minText = ReadEnv("MVVCVTK_WALL_CORE_MIN");
    const std::string maxText = ReadEnv("MVVCVTK_WALL_CORE_MAX");
    std::array<std::int32_t, 3> lo{}, hi{};
    if (domain.empty() && minText.empty() && maxText.empty())
    {
        options.core.parseError = "core not provided";
    }
    else if (domain == "ParentIJK")
    {
        std::array<std::int32_t, 3> roiLo{}, roiHi{};
        const std::string roiMinText = ReadEnv("MVVCVTK_WALL_ROI_MIN");
        const std::string roiMaxText = ReadEnv("MVVCVTK_WALL_ROI_MAX");
        if (!ParseTriple(minText, lo) || !ParseTriple(maxText, hi) ||
            !ParseTriple(roiMinText, roiLo) || !ParseTriple(roiMaxText, roiHi))
        {
            options.core.parseError = "malformed ParentIJK core/ROI triples";
        }
        else
        {
            options.core.hasCore = true;
            options.core.domain = CoreDomain::ParentIJK;
            options.core.parentMin = lo;
            options.core.parentMax = hi;
            options.core.roiMin = roiLo;
            options.core.roiMax = roiHi;
        }
    }
    else if (domain == "RoiLocalIJK")
    {
        if (!ParseTriple(minText, lo) || !ParseTriple(maxText, hi))
        {
            options.core.parseError = "malformed RoiLocalIJK core triples";
        }
        else
        {
            options.core.hasCore = true;
            options.core.domain = CoreDomain::RoiLocalIJK;
            options.core.localMin = lo;
            options.core.localMax = hi;
        }
    }
    else
    {
        options.core.parseError = "MVVCVTK_WALL_CORE_DOMAIN must be ParentIJK or RoiLocalIJK";
    }
    if (options.core.hasCore)
    {
        auto &core = options.core;
        const auto ordered = [](const std::array<std::int32_t, 3> &lo,
                                const std::array<std::int32_t, 3> &hi) {
            for (int a = 0; a < 3; ++a)
                if (lo[a] > hi[a]) return false;
            return true;
        };
        const auto frozenParent = core.parentMin == std::array<std::int32_t, 3>{361, 99, 96} &&
            core.parentMax == std::array<std::int32_t, 3>{424, 162, 159};
        const auto frozenRoi = core.roiMin == std::array<std::int32_t, 3>{265, 3, 0} &&
            core.roiMax == std::array<std::int32_t, 3>{520, 258, 255};
        if (core.domain == CoreDomain::ParentIJK)
        {
            bool contained = ordered(core.parentMin, core.parentMax) &&
                ordered(core.roiMin, core.roiMax);
            for (int a = 0; a < 3 && contained; ++a)
                contained = core.parentMin[a] >= core.roiMin[a] &&
                    core.parentMax[a] <= core.roiMax[a];
            if (!contained)
            {
                core.parseError = "core/ROI ordered or core not contained in ROI";
            }
            else
            {
                for (int a = 0; a < 3; ++a)
                {
                    const std::int64_t lo =
                        std::int64_t(core.parentMin[a]) - std::int64_t(core.roiMin[a]);
                    const std::int64_t hi =
                        std::int64_t(core.parentMax[a]) - std::int64_t(core.roiMin[a]);
                    if (lo < std::int64_t(std::numeric_limits<std::int32_t>::min()) ||
                        lo > std::int64_t(std::numeric_limits<std::int32_t>::max()) ||
                        hi < std::int64_t(std::numeric_limits<std::int32_t>::min()) ||
                        hi > std::int64_t(std::numeric_limits<std::int32_t>::max()))
                    {
                        core.parseError = "parent-to-local subtraction out of int32 range";
                        break;
                    }
                    core.localMin[a] = std::int32_t(lo);
                    core.localMax[a] = std::int32_t(hi);
                }
                const auto frozenLocal = core.localMin == std::array<std::int32_t, 3>{96, 96, 96} &&
                    core.localMax == std::array<std::int32_t, 3>{159, 159, 159};
                core.frozenR3 = core.parseError.empty() && frozenParent && frozenRoi && frozenLocal;
                if (!core.frozenR3 && core.parseError.empty())
                    core.parseError =
                        "core/ROI does not match frozen r3 parent (361,99,96)-(424,162,159) / "
                        "ROI (265,3,0)-(520,258,255) -> local [96,159]^3";
            }
        }
        else
        {
            const auto frozenLocal = core.localMin == std::array<std::int32_t, 3>{96, 96, 96} &&
                core.localMax == std::array<std::int32_t, 3>{159, 159, 159};
            core.frozenR3 = ordered(core.localMin, core.localMax) && frozenLocal;
            if (!core.frozenR3)
                core.parseError = "core does not match frozen r3 ROI-local [96,159]^3";
        }
    }

    const std::string dimsText = ReadEnv("MVVCVTK_WALL_EXPECT_DIMS");
    const std::string spacingText = ReadEnv("MVVCVTK_WALL_EXPECT_SPACING");
    const std::string extentText = ReadEnv("MVVCVTK_WALL_EXPECT_EXTENT");
    const std::string originText = ReadEnv("MVVCVTK_WALL_EXPECT_ORIGIN");
    const std::string directionText = ReadEnv("MVVCVTK_WALL_EXPECT_DIRECTION");
    options.geometry.coordinateFrame = ReadEnv("MVVCVTK_WALL_EXPECT_FRAME");
    if (!dimsText.empty() || !spacingText.empty() || !extentText.empty() ||
        !originText.empty() || !directionText.empty() ||
        !options.geometry.coordinateFrame.empty())
    {
        if (!ParseTriple(dimsText, options.geometry.dimensions) ||
            !ParseTripleF64(spacingText, options.geometry.spacing) ||
            !ParseSix(extentText, options.geometry.extent) ||
            !ParseTripleF64(originText, options.geometry.origin) ||
            !ParseNineF64(directionText, options.geometry.direction) ||
            options.geometry.coordinateFrame.empty())
            options.geometry.parseError = "malformed geometry expectation";
        else
            options.geometry.hasExpectation = true;
    }
    return options;
}
inline bool Enabled() { return !LoadOptions().outputPrefix.empty(); }

// 冻结几何逐项比较（dimensions/spacing/extent/origin/direction/frame；r3 输入身份校验）。
inline bool GeometryMatches(const GridGeometry3D &g, const GeometryExpectation &expected)
{
    if (!expected.hasExpectation || !expected.parseError.empty()) return false;
    for (int a = 0; a < 3; ++a)
    {
        if (g.dimensions[a] != expected.dimensions[a]) return false;
        if (!(g.spacing[a] == expected.spacing[a])) return false;
    }
    for (int a = 0; a < 6; ++a)
        if (g.extent[a] != expected.extent[a]) return false;
    for (int a = 0; a < 3; ++a)
        if (!(g.origin[a] == expected.origin[a])) return false;
    for (int a = 0; a < 9; ++a)
        if (!(g.direction[a] == expected.direction[a])) return false;
    return g.coordinateFrame == expected.coordinateFrame;
}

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
inline const char *ValidityName(ThicknessValidity validity)
{
    switch (validity)
    {
    case ThicknessValidity::Valid: return "Valid";
    case ThicknessValidity::LowSurfaceQuality: return "LowSurfaceQuality";
    case ThicknessValidity::AmbiguousOpposite: return "AmbiguousOpposite";
    case ThicknessValidity::SharpFeature: return "SharpFeature";
    case ThicknessValidity::TruncatedSupport: return "TruncatedSupport";
    case ThicknessValidity::SearchLimitReached: return "SearchLimitReached";
    case ThicknessValidity::InvalidMaterialPath: return "InvalidMaterialPath";
    case ThicknessValidity::OutsideEvaluation: return "OutsideEvaluation";
    case ThicknessValidity::NoValidSource: return "NoValidSource";
    default: return "Unknown";
    }
}
inline std::string HexBits(double value)
{
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    char buffer[17]{};
    std::snprintf(buffer, sizeof(buffer), "%016llx",
        static_cast<unsigned long long>(bits));
    return std::string(buffer);
}

struct SamplePoint final
{
    std::array<std::int32_t, 3> index{};
    std::array<double, 3> model{};
    double nodeThickness = 0.0;      // 观测参考，单列，不当作期望值
    std::string queryStatus;         // VALUE / MISSING / NONFINITE / NONPOSITIVE
    double queryValue = 0.0;         // 公开 GetThicknessValue 返回值（契约观测）
};
struct Observation final
{
    // OK / INCONCLUSIVE_QUERY_SUPPORT / INCONCLUSIVE_INPUT_GEOMETRY / FAIL
    std::string status;
    std::string json;
    std::vector<SamplePoint> samples;
    std::uint64_t totalNodes = 0, nodeCount = 0, sampleCount = 0, candidateCount = 0;
    // 观察完整性计数（正常完成时必须为 0）
    std::uint64_t indexInvalidCount = 0, duplicateIndexCount = 0;
    // 固定首个失败原因、互斥的资格分类计数
    std::uint64_t nonFiniteCount = 0, nonPositiveWeightCount = 0,
        nonPositiveThicknessCount = 0, outsideCoreCount = 0;
    std::string nodesSha, samplesSha, candidatesSha;
    std::uint64_t candidateBytes = 0;
    std::vector<std::uint64_t> ranks;
    std::string coreError; // 核心坐标域/冻结几何判定说明
};

// 允许覆盖既有产物：Windows CRT 的 rename 不替换已存在目标。
inline bool ReplaceFile(const std::string &temp, const std::string &path, std::string &error)
{
    std::remove(path.c_str());
    if (std::rename(temp.c_str(), path.c_str()) != 0)
    {
        error = "rename failed " + temp;
        return false;
    }
    return true;
}
inline bool WriteFileAtomically(const std::string &path, const std::vector<std::uint8_t> &bytes, std::string &error)
{
    const std::string temp = path + ".tmp";
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    if (!file) { error = "cannot open " + temp; return false; }
    if (!bytes.empty()) file.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
    file.flush();
    if (!file) { error = "write failed " + temp; return false; }
    file.close();
    return ReplaceFile(temp, path, error);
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
        if (FaultActive("write")) { m_fault = true; return; }
        m_file.write(static_cast<const char *>(data), std::streamsize(size));
        m_sha.Update(data, size);
    }
    bool Close(std::string &shaOut, std::string &error)
    {
        if (m_fault) { m_file.close(); error = "injected write failure"; return false; }
        m_file.flush();
        if (!m_file) { m_file.close(); error = "write failed " + m_temp; return false; }
        if (FaultActive("flush")) { m_file.close(); error = "injected flush failure"; return false; }
        m_file.close();
        if (!m_file) { error = "close failed " + m_temp; return false; }
        if (FaultActive("close")) { error = "injected close failure"; return false; }
        if (FaultActive("replace"))
        {
            std::remove(m_temp.c_str());
            error = "injected replace failure";
            return false;
        }
        // 注意：remove+rename 是"写成功后的发布步骤"，不是原子替换；
        // 调用方须在每次新尝试前先失效旧完成标记。
        if (!ReplaceFile(m_temp, m_path, error)) return false;
        shaOut = Hex(m_sha.Finish());
        return true;
    }
  private:
    std::string m_path, m_temp;
    std::ofstream m_file;
    Sha256 m_sha;
    bool m_fault = false;
};

// 期望值查询仅经由公开 GetThicknessValue；测试调用处绑定，合成覆盖可注入替代。
using QueryFn = std::function<std::optional<double>(const ThicknessPoint &)>;
inline bool ExportResultObservation(const QueryFn &query, const ThicknessSnapshot &snap,
    const GridGeometry3D &geometry, const Options &options, Observation &out, std::string &error)
{
    out = Observation{};
    out.status = "FAIL";
    if (!snap.nodes || !snap.samples) { error = "result snapshot missing"; return false; }
    out.totalNodes = std::uint64_t(snap.nodes->size());
    out.nodeCount = out.totalNodes;
    out.sampleCount = std::uint64_t(snap.samples->size());
    const std::string &outputPrefix = options.outputPrefix;

    // 0) 完整性前置：index 必须在 source extent 内，且严格字典序递增（唯一）。
    //    越界/重复/乱序 = 观察完整性 FAIL，不得作为排除项隐藏，也不发布半成品。
    const auto insideExtent = [&geometry](const std::array<int, 3> &index) {
        for (int a = 0; a < 3; ++a)
            if (index[a] < geometry.extent[2*a] || index[a] > geometry.extent[2*a+1]) return false;
        return true;
    };
    const auto lessIndex = [](const std::array<int, 3> &l, const std::array<int, 3> &r) {
        for (int a = 0; a < 3; ++a)
        {
            if (l[a] != r[a]) return l[a] < r[a];
        }
        return false;
    };
    for (std::size_t i = 0; i < snap.nodes->size(); ++i)
    {
        const auto &index = (*snap.nodes)[i].index;
        if (!insideExtent(index))
        {
            ++out.indexInvalidCount;
            error = "node index outside source extent";
            return false;
        }
        if (i == 0) continue;
        const auto &prev = (*snap.nodes)[i - 1].index;
        if (prev == index)
        {
            ++out.duplicateIndexCount;
            error = "duplicate node index";
            return false;
        }
        if (!lessIndex(prev, index))
        {
            error = "nodes not sorted by index";
            return false;
        }
    }

    // 0b) core 坐标域与冻结几何校验（在任何发布/候选之前完成）：
    //     缺失/畸形/不匹配 => INCONCLUSIVE_INPUT_GEOMETRY，绝不以 coreApplied=0 当作成功。
    std::string coreError = options.core.parseError;
    if (coreError.empty() && !options.core.hasCore) coreError = "core not provided";
    if (coreError.empty() && !options.core.frozenR3)
        coreError = "core does not match frozen r3 ROI-local [96,159]^3";
    if (coreError.empty() && !options.geometry.hasExpectation)
        coreError = "frozen geometry expectation not provided";
    if (coreError.empty() && !options.geometry.parseError.empty())
        coreError = options.geometry.parseError;
    if (coreError.empty() && !GeometryMatches(geometry, options.geometry))
        coreError = "source geometry does not match frozen r3 expectation";
    out.coreError = coreError;

    // 1) 完整 nodes 规范流（36 B/记录，LE；index i32×3 + f64×3）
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

    // 2) 完整 samples 规范流（121 B/记录，固定字段序，无 padding）
    StreamFile samples;
    if (!samples.Open(outputPrefix + ".samples.bin", error)) return false;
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

    // 3) 资格分类（仅在 core/几何校验通过时进行）。
    std::vector<const ThicknessNode *> pool;
    bool classificationApplied = false;
    if (coreError.empty())
    {
        // 4) 资格分类：固定首个失败原因、互斥计数；ELIGIBLE 才进入候选。
        const auto &core = options.core;
        const auto insideCore = [&core](const std::array<int, 3> &index) {
            for (int a = 0; a < 3; ++a)
                if (index[a] < core.localMin[a] || index[a] > core.localMax[a]) return false;
            return true;
        };
        StreamFile candidates;
        if (!candidates.Open(outputPrefix + ".candidate-indices.bin", error)) return false;
        for (const auto &node : *snap.nodes)
        {
            if (!std::isfinite(node.validWeight) || !std::isfinite(node.totalWeight) ||
                !std::isfinite(node.thickness))
            { ++out.nonFiniteCount; continue; }
            if (node.validWeight <= 0.0 || node.totalWeight <= 0.0)
            { ++out.nonPositiveWeightCount; continue; }
            if (node.thickness <= 0.0) { ++out.nonPositiveThicknessCount; continue; }
            if (!insideCore(node.index)) { ++out.outsideCoreCount; continue; }
            std::uint8_t record[12]{};
            std::memcpy(record + 0, &node.index[0], 4);
            std::memcpy(record + 4, &node.index[1], 4);
            std::memcpy(record + 8, &node.index[2], 4);
            candidates.Write(record, sizeof(record));
            pool.push_back(&node);
        }
        if (!candidates.Close(out.candidatesSha, error)) return false;
        out.candidateCount = std::uint64_t(pool.size());
        out.candidateBytes = out.candidateCount * 12ULL;
        const std::uint64_t classified = out.nonFiniteCount + out.nonPositiveWeightCount +
            out.nonPositiveThicknessCount + out.outsideCoreCount + out.candidateCount;
        if (classified != out.totalNodes)
        {
            out.status = "FAIL";
            error = "exclusion count reconciliation failed";
            return false;
        }
        classificationApplied = true;

        // 5) N<16：不生成校准表（不补点、不重选、不重复使用节点），保留全部导出。
        if (out.candidateCount < 16)
        {
            out.status = "INCONCLUSIVE_QUERY_SUPPORT";
        }
        else
        {
            out.status = "OK";
            const std::uint64_t n = out.candidateCount;
            if (n - 1 > std::numeric_limits<std::uint64_t>::max() / 15ULL)
            {
                out.status = "FAIL";
                error = "candidate count too large for rank arithmetic";
                return false;
            }
            for (int j = 0; j < 16; ++j)
            {
                // 精确整数秩：floor(j*(N-1)/15)，不做浮点近似。
                const std::uint64_t rank = (std::uint64_t(j) * (n - 1)) / 15ULL;
                out.ranks.push_back(rank);
                const auto *node = pool[std::size_t(rank)];
                SamplePoint sample;
                sample.index = {node->index[0], node->index[1], node->index[2]};
                sample.model = IndexToModel(geometry, node->index);
                sample.nodeThickness = node->thickness;
                const ThicknessPoint point{sample.model[0], sample.model[1], sample.model[2]};
                const auto value = query ? query(point) : std::optional<double>{};
                if (!value) sample.queryStatus = "MISSING";
                else if (!std::isfinite(*value)) sample.queryStatus = "NONFINITE";
                else if (*value <= 0.0) sample.queryStatus = "NONPOSITIVE";
                else
                {
                    sample.queryStatus = "VALUE";
                    sample.queryValue = *value;
                }
                if (sample.queryStatus != "VALUE")
                    out.status = "INCONCLUSIVE_QUERY_SUPPORT";
                out.samples.push_back(sample);
            }
        }
    }
    else
    {
        out.status = "INCONCLUSIVE_INPUT_GEOMETRY";
        error.clear();
    }

    // 6) 观察 JSON：完整统计/原因分布 + 流元数据 + core 域换算 + 16 点校准表。
    //    seed/outputPath/时间/进程等标注一律不进入本数值内容流。
    const auto &st = snap.statistics;
    std::ostringstream json;
    json << std::setprecision(17)
         << "{\"schema\":\"mvvcvtk-wall-result-observation-v3\""
         << ",\"status\":\"" << out.status << "\""
         << ",\"core\":{\"applied\":" << (options.core.hasCore ? 1 : 0)
         << ",\"domain\":\"";
    if (options.core.domain == CoreDomain::ParentIJK) json << "ParentIJK";
    else if (options.core.domain == CoreDomain::RoiLocalIJK) json << "RoiLocalIJK";
    else json << "None";
    json << "\",\"frozenR3\":" << (options.core.frozenR3 ? 1 : 0)
         << ",\"localMin\":[" << options.core.localMin[0] << "," << options.core.localMin[1]
         << "," << options.core.localMin[2] << "]"
         << ",\"localMax\":[" << options.core.localMax[0] << "," << options.core.localMax[1]
         << "," << options.core.localMax[2] << "]";
    if (options.core.domain == CoreDomain::ParentIJK)
    {
        json << ",\"parentMin\":[" << options.core.parentMin[0] << "," << options.core.parentMin[1]
             << "," << options.core.parentMin[2] << "]"
             << ",\"parentMax\":[" << options.core.parentMax[0] << "," << options.core.parentMax[1]
             << "," << options.core.parentMax[2] << "]"
             << ",\"roiParentMin\":[" << options.core.roiMin[0] << "," << options.core.roiMin[1]
             << "," << options.core.roiMin[2] << "]"
             << ",\"roiParentMax\":[" << options.core.roiMax[0] << "," << options.core.roiMax[1]
             << "," << options.core.roiMax[2] << "]"
             << ",\"cropOffset\":[" << options.core.roiMin[0] << "," << options.core.roiMin[1]
             << "," << options.core.roiMin[2] << "]";
    }
    else
    {
        json << ",\"parentMin\":null,\"parentMax\":null,\"roiParentMin\":null"
             << ",\"roiParentMax\":null,\"cropOffset\":null";
    }
    json << ",\"error\":\"" << JsonEscape(out.coreError) << "\"}"
         << ",\"geometry\":{\"validated\":"
         << ((options.geometry.hasExpectation && out.coreError.empty()) ? 1 : 0)
         << ",\"dimensions\":[" << geometry.dimensions[0] << "," << geometry.dimensions[1]
         << "," << geometry.dimensions[2] << "]"
         << ",\"spacing\":[" << geometry.spacing[0] << "," << geometry.spacing[1]
         << "," << geometry.spacing[2] << "]"
         << ",\"extent\":[" << geometry.extent[0] << "," << geometry.extent[1] << ","
         << geometry.extent[2] << "," << geometry.extent[3] << ","
         << geometry.extent[4] << "," << geometry.extent[5] << "]"
         << ",\"origin\":[" << geometry.origin[0] << "," << geometry.origin[1]
         << "," << geometry.origin[2] << "]"
         << ",\"direction\":[";
    for (int a = 0; a < 9; ++a) { if (a) json << ","; json << geometry.direction[a]; }
    json << "]"
         << ",\"coordinateFrame\":\"" << JsonEscape(geometry.coordinateFrame) << "\""
         << ",\"expected\":{\"present\":" << (options.geometry.hasExpectation ? 1 : 0)
         << ",\"origin\":[";
    if (options.geometry.hasExpectation)
    {
        json << options.geometry.origin[0] << "," << options.geometry.origin[1]
             << "," << options.geometry.origin[2] << "],\"direction\":[";
        for (int a = 0; a < 9; ++a)
        {
            if (a) json << ",";
            json << options.geometry.direction[a];
        }
        json << "],\"coordinateFrame\":\""
             << JsonEscape(options.geometry.coordinateFrame) << "\"}";
    }
    else
    {
        json << "],\"direction\":[],\"coordinateFrame\":\"\"}";
    }
    json << "}"
         << ",\"totalNodes\":" << out.totalNodes
         << ",\"nodeCount\":" << out.nodeCount
         << ",\"sampleCount\":" << out.sampleCount
         << ",\"indexInvalidCount\":" << out.indexInvalidCount
         << ",\"duplicateIndexCount\":" << out.duplicateIndexCount
         << ",\"classificationApplied\":" << (classificationApplied ? 1 : 0)
         << ",\"exclusions\":{\"nonFinite\":" << out.nonFiniteCount
         << ",\"nonPositiveWeight\":" << out.nonPositiveWeightCount
         << ",\"nonPositiveThickness\":" << out.nonPositiveThicknessCount
         << ",\"outsideFixedCore\":" << out.outsideCoreCount
         << ",\"eligible\":" << out.candidateCount << "}"
         << ",\"candidateCount\":" << out.candidateCount
         << ",\"candidateBytes\":" << out.candidateBytes
         << ",\"candidateIndicesSha256\":";
    if (classificationApplied) json << "\"" << out.candidatesSha << "\"";
    else json << "null";
    json << ",\"nodes\":{\"schema\":\"mvvcvtk-wall-nodes-v1\",\"recordBytes\":36,"
         << "\"byteOrder\":\"little-endian\",\"count\":" << out.nodeCount
         << ",\"sha256\":\"" << out.nodesSha << "\"}"
         << ",\"samples\":{\"schema\":\"mvvcvtk-wall-samples-v1\",\"recordBytes\":121,"
         << "\"byteOrder\":\"little-endian\",\"count\":" << out.sampleCount
         << ",\"sha256\":\"" << out.samplesSha << "\"}"
         << ",\"statistics\":{\"sampleCount\":" << st.sampleCount
         << ",\"validCount\":" << st.validCount
         << ",\"evaluatedArea\":" << st.evaluatedArea
         << ",\"validArea\":" << st.validArea
         << ",\"coverage\":" << st.coverage
         << ",\"minimum\":";
    if (st.minimum) json << *st.minimum; else json << "null";
    json << ",\"maximum\":";
    if (st.maximum) json << *st.maximum; else json << "null";
    json << ",\"mean\":";
    if (st.mean) json << *st.mean; else json << "null";
    json << ",\"minimumSample\":";
    if (st.minimumSample) json << *st.minimumSample; else json << "null";
    json << ",\"maximumSample\":";
    if (st.maximumSample) json << *st.maximumSample; else json << "null";
    json << ",\"quantiles\":[";
    for (std::size_t i = 0; i < st.quantiles.size(); ++i)
    {
        if (i) json << ",";
        if (st.quantiles[i]) json << *st.quantiles[i]; else json << "null";
    }
    json << "],\"histogramAreas\":[";
    for (std::size_t i = 0; i < st.histogramAreas.size(); ++i)
    {
        if (i) json << ",";
        json << st.histogramAreas[i];
    }
    json << "],\"histogramBelowArea\":" << st.histogramBelowArea
         << ",\"histogramAboveArea\":" << st.histogramAboveArea
         << ",\"reasonCounts\":{";
    const std::size_t validityCount = static_cast<std::size_t>(ThicknessValidity::Count);
    for (std::size_t i = 0; i < validityCount; ++i)
    {
        if (i) json << ",";
        json << "\"" << ValidityName(static_cast<ThicknessValidity>(i)) << "\":"
             << st.reasonCounts[i];
    }
    json << "},\"reasonAreas\":{";
    for (std::size_t i = 0; i < validityCount; ++i)
    {
        if (i) json << ",";
        json << "\"" << ValidityName(static_cast<ThicknessValidity>(i)) << "\":"
             << st.reasonAreas[i];
    }
    json << "}}"
         << ",\"ranks\":[";
    for (std::size_t i = 0; i < out.ranks.size(); ++i) { if (i) json << ","; json << out.ranks[i]; }
    json << "],\"calibrationCount\":" << out.samples.size()
         << ",\"calibration\":[";
    for (std::size_t i = 0; i < out.samples.size(); ++i)
    {
        const auto &s = out.samples[i];
        if (i) json << ",";
        json << "{\"index\":[" << s.index[0] << "," << s.index[1] << "," << s.index[2] << "]"
             << ",\"model\":[" << s.model[0] << "," << s.model[1] << "," << s.model[2] << "]"
             << ",\"modelBits\":[\"" << HexBits(s.model[0]) << "\",\""
             << HexBits(s.model[1]) << "\",\"" << HexBits(s.model[2]) << "\"]"
             << ",\"nodeThickness\":" << s.nodeThickness
             << ",\"queryStatus\":\"" << s.queryStatus << "\""
             << ",\"queryValue\":"
             << (s.queryStatus == "VALUE" ? s.queryValue : 0.0)
             << ",\"queryBits\":\""
             << (s.queryStatus == "VALUE" ? HexBits(s.queryValue) : s.queryStatus)
             << "\"}";
    }
    json << "]}";
    out.json = json.str();
    return true;
}
} // namespace WallInputFingerprint
