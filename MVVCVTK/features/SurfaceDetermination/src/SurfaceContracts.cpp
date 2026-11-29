#include "FeatureSupport/WorkLimit.h"
#include "SurfaceContracts.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

namespace SurfaceContract {
namespace {
bool GetScopeValid(const std::string& scope)
{
    if (scope.size() > 128) return false;
    for (std::size_t i = 0; i < scope.size();) {
        const auto first = static_cast<unsigned char>(scope[i++]);
        if (first == 0) return false;
        if (first < 0x80) continue;
        const unsigned count = first >= 0xC2 && first <= 0xDF ? 1
            : first >= 0xE0 && first <= 0xEF ? 2
            : first >= 0xF0 && first <= 0xF4 ? 3 : 0;
        if (!count || scope.size() - i < count) return false;
        std::uint32_t code = first & (0x7F >> (count + 1));
        for (unsigned j = 0; j < count; ++j) {
            const auto next = static_cast<unsigned char>(scope[i++]);
            if ((next & 0xC0) != 0x80) return false;
            code = (code << 6) | (next & 0x3F);
        }
        if ((count == 1 && code < 0x80) || (count == 2 && code < 0x800)
            || (count == 3 && code < 0x10000) || code > 0x10FFFF
            || (code >= 0xD800 && code <= 0xDFFF)) return false;
    }
    return true;
}


}

SurfaceTaskPurpose GetPurpose(const SurfaceDeterminationStartParams& params)
{
    return params.purpose.value_or(SurfaceTaskPurpose::Determine);
}

bool GetInputValid(const SurfaceDeterminationStartParams& p)
{
    if (!SurfaceRecipeCodec::GetError(p).empty() || p.seedBlockDepth == 0 || p.seedBlockDepth > 4096 ||
        (p.analysisRoi && !GetDataRevisionRefValid(*p.analysisRoi)) || (p.parentGeneration && !GetDataRevisionRefValid(*p.parentGeneration)) ||
        (p.backgroundSampleRoi && !GetDataRevisionRefValid(*p.backgroundSampleRoi)) ||
        (p.materialSampleRoi && !GetDataRevisionRefValid(*p.materialSampleRoi)))
        return false;
    // 样本 ROI 只属于 RoiMeanIso50：缺失、同一修订或带到其它方法都显式拒绝，
    // 不允许静默回退全卷估计。
    if (p.method == SurfaceDeterminationMethod::RoiMeanIso50) {
        if (!p.backgroundSampleRoi || !p.materialSampleRoi
            || *p.backgroundSampleRoi == *p.materialSampleRoi)
            return false;
    }
    else if (p.backgroundSampleRoi || p.materialSampleRoi) {
        return false;
    }
    // 局部起轮廓必须有 analysisRoi；缺省不得退化为整卷。局部表面也不能复用完整
    // 父表面：父复用只重新选片，无法把完整表面裁成新的局部起轮廓域。
    if (p.surfaceRoiMode == SurfaceRoiMode::LocalSurface && !p.analysisRoi) return false;
    if (p.surfaceRoiMode == SurfaceRoiMode::LocalSurface && p.parentGeneration) return false;
    const auto purpose = GetPurpose(p);
    if (purpose != SurfaceTaskPurpose::Preview
        && purpose != SurfaceTaskPurpose::Determine) return false;
    if (static_cast<unsigned>(p.sourcePolicy) > 1 || !GetScopeValid(p.resultScope) ||
        (p.sourceVolume && !GetDataRevisionRefValid(*p.sourceVolume)) ||
        (p.modelUnit != "" && p.modelUnit != "mm" && p.modelUnit != "cm" && p.modelUnit != "m" &&
         p.modelUnit != "um"))
        return false;
    return true;
}

bool GetPointValid(const SurfacePointRecord& point, const SurfaceDeterminationMethod method)
{
    if (method != SurfaceDeterminationMethod::GlobalAutomatic
        && method != SurfaceDeterminationMethod::RoiMeanIso50) return false;
    // 纯几何/诊断标志不否定定位与法向证据：锐边与材料交界仍是有效测量点。
    // 采样失败、种子回退、边界与截断类标志继续判无效。
    constexpr std::uint32_t tolerated =
        static_cast<std::uint32_t>(SurfacePointFlags::SharpCorner)
        | static_cast<std::uint32_t>(SurfacePointFlags::MaterialJunction);
    if ((static_cast<std::uint32_t>(point.flags) & ~tolerated) != 0) return false;
    double normal2 = 0.0;
    for (const auto x : point.positionModel) if (!std::isfinite(x)) return false;
    for (const auto x : point.normalModel) normal2 += double(x) * x;
    return std::isfinite(normal2) && normal2 > 1e-24
        && std::isfinite(point.localThreshold) && std::isfinite(point.contrast)
        && std::isfinite(point.gradientMagnitude) && std::isfinite(point.offsetFromSeed)
        && std::isfinite(point.fitResidual) && point.fitResidual >= 0.0F
        && std::isfinite(point.validSupportRatio) && point.validSupportRatio > 0.0F
        && point.validSupportRatio <= 1.0F && std::isfinite(point.estimatedLocalizationSigma)
        && point.estimatedLocalizationSigma >= 0.0F;
}

std::string GetBindingName(const std::string_view scope)
{
    if (scope.empty()) return "analysis.surface-determination.active";
    if (scope.size() > 128 || !GetScopeValid(std::string(scope))) return {};
    std::string name = "analysis.surface-determination.scope.";
    constexpr char hex[] = "0123456789abcdef";
    for (const unsigned char value : scope) { name += hex[value >> 4]; name += hex[value & 15]; }
    return name + ".active";
}

bool GetSourceCurrent(const TrustedDataReadPort& data, const DataGraphSnapshot& graph,
    const DataRevisionRef source, const std::optional<DataBinding>& binding)
{
    if (!graph.view || !data.GetData(graph, source)) return false;
    DataQuery query; query.entityId = source.entityId;
    const auto result = data.GetDataQuery(graph, query);
    DataGeneration head = 0;
    for (const auto& item : result.data) if (item) head = std::max(head, item->self.generation);
    if (head != source.generation) return false;
    if (binding) {
        const auto current = data.GetDataBinding(graph, binding->name);
        if (!current || current->revision != binding->revision || current->target != binding->target) return false;
    }
    return true;
}

bool GetInputsCurrent(const TrustedDataReadPort &data, const DataGraphSnapshot &graph,
                      const std::vector<DataInputRef> &inputs)
{
    return std::all_of(inputs.begin(), inputs.end(),
                       [&](const auto &input) { return GetSourceCurrent(data, graph, input.source); });
}

std::string BuildParameters(const SurfaceDeterminationStartParams& requested,
    const SurfaceDeterminationStartParams& resolved, const std::string& frame, const WorkLimit workingBytes)
{
    std::ostringstream out; out.imbue(std::locale::classic());
    out << "surface-parameters 3 " << std::quoted(frame) << ' ' << workingBytes << '\n';
    for (const auto *p : {&requested, &resolved})
    {
        out << unsigned(p->businessMode) << ' ' << unsigned(GetPurpose(*p)) << ' ' << unsigned(p->sourcePolicy) << ' '
            << std::quoted(p->resultScope) << ' ' << std::quoted(p->modelUnit) << ' ' << p->seedBlockDepth
            << ' ' << std::quoted(SurfaceRecipeCodec::BuildText(*p)) << '\n';
    }
    return out.str();
}

bool GetParameters(const std::string& text, SurfaceDeterminationStartParams& requested,
    SurfaceDeterminationStartParams& resolved, std::string& frame, WorkLimit& workingBytes)
{
    if (text.size() > 2U * 1024U * 1024U)
        return false;
    std::istringstream in(text); in.imbue(std::locale::classic());
    std::string tag, nextFrame;
    unsigned version = 0;
    WorkLimit nextBytes;
    SurfaceDeterminationStartParams nextRequested, nextResolved;
    if (!(in >> tag >> version >> std::quoted(nextFrame) >> nextBytes) || tag != "surface-parameters" ||
        version != 3 || nextFrame.empty() || nextBytes == 0)
        return false;
    {
        for (auto *p : {&nextRequested, &nextResolved})
        {
            unsigned mode = 0, purpose = 0, policy = 0;
            std::string recipeText;
            if (!(in >> mode >> purpose >> policy >> std::quoted(p->resultScope) >> std::quoted(p->modelUnit) >>
                  p->seedBlockDepth >> std::quoted(recipeText)) ||
                mode != unsigned(SurfaceBusinessMode::Production) || purpose > 2 || policy > 1)
                return false;
            const auto decoded = SurfaceRecipeCodec::GetRecipe(recipeText);
            if (!decoded.recipe)
                return false;
            static_cast<SurfaceRecipe &>(*p) = *decoded.recipe;
            p->purpose = static_cast<SurfaceTaskPurpose>(purpose);
            p->sourcePolicy = static_cast<DataPublishPolicy>(policy);
            if (purpose != unsigned(SurfaceTaskPurpose::Preview) && purpose != unsigned(SurfaceTaskPurpose::Determine)) return false;
            // 修订引用只来自图 inputs；配方中不得伪造实体身份。
            if (!GetScopeValid(p->resultScope) || p->seedBlockDepth == 0 || p->seedBlockDepth > 4096 ||
                (p->modelUnit != "" && p->modelUnit != "mm" && p->modelUnit != "cm" && p->modelUnit != "m" &&
                 p->modelUnit != "um"))
                return false;
        }
    }
    in >> std::ws; if (!in.eof()) return false;
    requested = std::move(nextRequested);
    resolved = std::move(nextResolved);
    frame = std::move(nextFrame);
    workingBytes = nextBytes;
    return true;
}
}
