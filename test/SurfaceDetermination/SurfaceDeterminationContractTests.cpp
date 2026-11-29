#include "SurfaceDeterminationTestSupport.h"
#include "SurfaceDeterminationAlgorithm.h"
#include "SurfaceContracts.h"
#include "SurfaceValidityRules.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <locale>

namespace {
using namespace SurfaceTest;
struct CommaPunctuation final : std::numpunct<char> {
    char do_decimal_point() const override { return ','; }
};

void TestRecipeReplay(Checks& checks)
{
    const auto source = BuildSphere();
    auto params = GetParams(); params.initialIsoValue.reset();
    params.resultScope = "part/\"quoted\""; params.modelUnit = "mm";
    const auto result = SurfaceDeterminationAlgorithm::BuildSurface(source,params,128U*1024U*1024U,[]{return false;},{});
    checks.Get(result.status == SurfaceResultStatus::Succeeded && result.resolvedParams.initialIsoValue
        && result.resolvedParams.materialRange,
        "auto settings preserve every resolved physical parameter");
    const auto text = SurfaceContract::BuildParameters(params,result.resolvedParams,"RAS",128U*1024U*1024U);
    const auto oldLocale=std::locale();
    std::locale::global(std::locale(oldLocale,new CommaPunctuation));
    const auto localized=SurfaceContract::BuildParameters(params,result.resolvedParams,"RAS",128U*1024U*1024U);
    std::locale::global(oldLocale);
    checks.Get(localized==text,"canonical recipe is locale independent");
    SurfaceDeterminationStartParams requested,resolved;
    std::string frame;WorkLimit bytes;
    checks.Get(SurfaceContract::GetParameters(text,requested,resolved,frame,bytes)
        && !requested.initialIsoValue && resolved.initialIsoValue==result.resolvedParams.initialIsoValue
        && requested.resultScope==params.resultScope && frame=="RAS" && bytes==128U*1024U*1024U,
        "recipe round trip retains auto intent and actual values");
    const auto replay=SurfaceDeterminationAlgorithm::BuildSurface(source,resolved,bytes,[]{return false;},{});
    bool same=replay.status==SurfaceResultStatus::Succeeded && replay.points.size()==result.points.size();
    if(same)for(std::size_t i=0;i<replay.points.size();++i)
        same=same && replay.points[i].positionModel==result.points[i].positionModel && replay.points[i].flags==result.points[i].flags;
    checks.Get(same && replay.triangleIndices==result.triangleIndices,"resolved recipe reproduces positions and quality");
    auto changed=params; changed.seedFraction=.6;
    checks.Get(SurfaceContract::BuildParameters(changed,result.resolvedParams,"RAS",bytes)!=text,
        "user parameter changes remain traceable");
    checks.Get(!SurfaceContract::GetParameters(text+"extra",requested,resolved,frame,bytes),"trailing recipe content is rejected");
    changed=params;changed.seedFraction=-1;
    checks.Get(!SurfaceContract::GetParameters(SurfaceContract::BuildParameters(changed,result.resolvedParams,"RAS",bytes),
        requested,resolved,frame,bytes),"negative recipe quality is rejected without changing output");
}

void TestRecipeThresholdBitRoundTrip(Checks& checks)
{
    // P2 防线：阈值经 recipe 文本往返必须逐位一致。默认 ostream 精度（6 位）或 15 位十进制
    // 会把 0.042059217372962754 写成 0.0420592173729628（+7 double ULP）；BuildText 用
    // max_digits10，本测试锁死该性质，防止将来退回低精度序列化。
    for (const double threshold : {0.042059217372962754, 0.1, 1e-300}) {
        auto params = GetParams();
        params.initialIsoValue = threshold;
        params.materialRange = std::array<double, 2>{0.0, 1.0};
        const auto decoded = SurfaceRecipeCodec::GetRecipe(SurfaceRecipeCodec::BuildText(params));
        bool same = decoded.recipe && decoded.recipe->initialIsoValue.has_value();
        if (same) {
            std::uint64_t expected = 0, actual = 0;
            std::memcpy(&expected, &threshold, sizeof(expected));
            std::memcpy(&actual, &*decoded.recipe->initialIsoValue, sizeof(actual));
            same = std::memcmp(&expected, &actual, sizeof(expected)) == 0;
        }
        checks.Get(same, "recipe text round trip preserves the ISO threshold bit pattern");
    }
}

void TestBaseQuality(Checks& checks)
{
    SurfacePointRecord point;
    point.normalModel={1,0,0}; point.validSupportRatio=1;
    checks.Get(SurfaceContract::GetPointValid(point,SurfaceDeterminationMethod::GlobalAutomatic),"finite located point is valid");
    for(unsigned bit=0;bit<7;++bit){
        auto rejected=point;rejected.flags=static_cast<SurfacePointFlags>(1U<<bit);
        checks.Get(!SurfaceContract::GetPointValid(rejected,SurfaceDeterminationMethod::GlobalAutomatic),
            "each rejected point flag blocks base measurement validity");
    }
    // 诊断/几何信息类标志不再否定定位与法向证据；其余采样失败、种子回退、边界类标志继续拒绝。
    for(const auto flags:{SurfacePointFlags::SharpCorner,SurfacePointFlags::MaterialJunction,
        static_cast<SurfacePointFlags>(static_cast<std::uint32_t>(SurfacePointFlags::SharpCorner)
            | static_cast<std::uint32_t>(SurfacePointFlags::MaterialJunction))}) {
        auto tolerated=point;tolerated.flags=flags;
        checks.Get(SurfaceContract::GetPointValid(tolerated,SurfaceDeterminationMethod::GlobalAutomatic),
            "sharp-corner and material-junction diagnostics retain measurement validity");
    }
    for(unsigned bit=7;bit<15;++bit){
        if(bit==9||bit==10)continue;
        auto rejected=point;rejected.flags=static_cast<SurfacePointFlags>(1U<<bit);
        checks.Get(!SurfaceContract::GetPointValid(rejected,SurfaceDeterminationMethod::GlobalAutomatic),
            "every non-geometric point flag still blocks measurement validity");
    }
    // 诊断标志只影响标志口径，不绕过几何质量检查。
    auto toleratedInvalid=point;toleratedInvalid.flags=SurfacePointFlags::SharpCorner;
    toleratedInvalid.normalModel={0,0,0};
    checks.Get(!SurfaceContract::GetPointValid(toleratedInvalid,SurfaceDeterminationMethod::GlobalAutomatic),
        "tolerated diagnostics cannot bypass geometric quality checks");
    auto invalid=point;invalid.normalModel={0,0,0};
    checks.Get(!SurfaceContract::GetPointValid(invalid,SurfaceDeterminationMethod::GlobalAutomatic),"zero normal rejected");
    invalid=point;invalid.positionModel[0]=std::numeric_limits<double>::infinity();
    checks.Get(!SurfaceContract::GetPointValid(invalid,SurfaceDeterminationMethod::GlobalAutomatic),"infinite position rejected");
    invalid=point;invalid.estimatedLocalizationSigma=std::numeric_limits<float>::quiet_NaN();
    checks.Get(!SurfaceContract::GetPointValid(invalid,SurfaceDeterminationMethod::GlobalAutomatic),"NaN evidence rejected");
    checks.Get(!SurfaceContract::GetPointValid(point,static_cast<SurfaceDeterminationMethod>(0)),"retired method is never measurement valid");
}

void TestVolumeValidityGate(Checks& checks)
{
    // DEF-3H-13：体积认证门控与对象写出共用同一规则；直接覆盖 hasQuality=false 分支
    // （端到端材料流程中非容忍标志必然先置 Truncated/NonManifold，无法合成闭合夹具）。
    SurfaceTopologyGate closed;
    closed.isOrientationValid = true;
    closed.signedVolume = 100.0;
    checks.Get(GetVolumeValidityRule(closed, false, true) == SurfaceMetricValidity::Valid,
        "closed manifold untruncated topology with quality is a certified volume");
    checks.Get(GetVolumeValidityRule(closed, false, false) == SurfaceMetricValidity::InsufficientQuality,
        "valid area below the quality gate yields InsufficientQuality, not Valid");
    checks.Get(GetVolumeValidityRule(closed, true, true) == SurfaceMetricValidity::Truncated,
        "truncation outranks the area-quality gate");
    auto open = closed;
    open.boundaryEdgeCount = 1;
    checks.Get(GetVolumeValidityRule(open, false, true) == SurfaceMetricValidity::OpenSurface,
        "open surfaces are never certified as volumes");
    auto nonManifold = closed;
    nonManifold.nonManifoldEdgeCount = 1;
    checks.Get(GetVolumeValidityRule(nonManifold, false, true) == SurfaceMetricValidity::NonManifold,
        "non-manifold edges outrank the area-quality gate");
    auto degenerate = closed;
    degenerate.degenerateTriangleCount = 1;
    checks.Get(GetVolumeValidityRule(degenerate, false, true) == SurfaceMetricValidity::NonManifold,
        "degenerate triangles are not certified even with full area quality");
    auto flipped = closed;
    flipped.isOrientationValid = false;
    checks.Get(GetVolumeValidityRule(flipped, false, true) == SurfaceMetricValidity::NonManifold,
        "inconsistent orientation is not certified");
    auto infinite = closed;
    infinite.signedVolume = std::numeric_limits<double>::infinity();
    checks.Get(GetVolumeValidityRule(infinite, false, true) == SurfaceMetricValidity::InsufficientQuality,
        "non-finite signed volume is never certified");
}

void TestAreaCoverage(Checks& checks)
{
    const auto source=BuildSnapshot({32,32,32},{1,1,1},{0,0,0},{1,0,0,0,1,0,0,0,1},VTK_FLOAT,
        [](const Point3& p){return GetSmoothInside(std::sqrt((p[0]-15.5)*(p[0]-15.5)+(p[1]-15.5)*(p[1]-15.5)+(p[2]-15.5)*(p[2]-15.5))-8);},
        [](const Point3& p){return p[1]>11;});
    auto params=GetParams(); SurfaceAlgorithmInputs inputs;
    inputs.roi=BuildRoi(source,{0,31,12.25,31,0,31}); params.analysisRoi=inputs.roi->GetRevision();
    const auto result=SurfaceDeterminationAlgorithm::BuildSurface(source,params,128U*1024U*1024U,[]{return false;},{},inputs);
    checks.Get(result.status==SurfaceResultStatus::Succeeded && result.triangleValidity.size()==result.triangleIndices.size()/3,
        "face quality preserves exact triangle indexing");
    if(result.objects.empty())return;
    double total=0,valid=0;
    for(std::size_t i=0;i<result.triangleValidity.size();++i){
        const auto& a=result.points[result.triangleIndices[i*3]].positionModel;
        const auto& b=result.points[result.triangleIndices[i*3+1]].positionModel;
        const auto& c=result.points[result.triangleIndices[i*3+2]].positionModel;
        const double x=(b[1]-a[1])*(c[2]-a[2])-(b[2]-a[2])*(c[1]-a[1]);
        const double y=(b[2]-a[2])*(c[0]-a[0])-(b[0]-a[0])*(c[2]-a[2]);
        const double z=(b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]);
        const double area=0.5*std::sqrt(x*x+y*y+z*z);total+=area;
        if(result.triangleValidity[i])valid+=area;
    }
    const auto& object=result.objects.front();
    checks.Get(total>0 && valid>0 && valid<=total && std::abs(object.validAreaRatio-valid/total)<1e-12,
        "coverage is independently verified by triangle area rather than vertex count");
    checks.Get(object.volumeValidity != SurfaceMetricValidity::Valid
            && object.volumeMethod != SurfaceVolumeMethod::Signed,
        "closed geometry with missing measurement support cannot report complete signed volume");
    checks.Get(!object.areaModelUnit2 || std::abs(*object.areaModelUnit2-valid)<1e-10,
        "reported observed area excludes rejected faces");
    const auto count=std::count_if(result.points.begin(),result.points.end(),[&](const auto& p){return SurfaceContract::GetPointValid(p,result.method);});
    checks.Get(static_cast<std::uint64_t>(count)==result.acceptedPointCount,"summary uses same point rule as mesh publication");
}
}

int GetSurfaceContractFailCount()
{
    Checks checks;TestRecipeReplay(checks);TestRecipeThresholdBitRoundTrip(checks);TestBaseQuality(checks);TestVolumeValidityGate(checks);TestAreaCoverage(checks);return checks.failureCount;
}
