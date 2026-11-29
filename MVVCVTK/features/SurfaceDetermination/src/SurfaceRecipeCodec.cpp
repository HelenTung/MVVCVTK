#include "SurfaceRecipe.h"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

namespace {
template<class T> void WriteValue(std::ostream &out, const std::optional<T> &value) {
    out << bool(value) << ' '; if(value) out << *value << ' ';
}
template<class T> bool ReadValue(std::istream &in, std::optional<T> &value) {
    unsigned present=0; if(!(in>>present) || present>1) return false;
    if(present) {T next{}; if(!(in>>next)) return false; value=next;} else value.reset();
    return true;
}
template<std::size_t N> void WriteArray(std::ostream &out, const std::optional<std::array<double,N>> &value) {
    out << bool(value) << ' '; if(value) for(auto item:*value) out<<item<<' ';
}
template<std::size_t N> bool ReadArray(std::istream &in, std::optional<std::array<double,N>> &value) {
    unsigned present=0; if(!(in>>present) || present>1) return false;
    if(present) {std::array<double,N> next{}; for(auto &item:next) if(!(in>>item)) return false; value=next;}
    else value.reset(); return true;
}
}
std::string SurfaceRecipeCodec::GetError(const SurfaceRecipe &p) {
    if((p.method!=SurfaceDeterminationMethod::GlobalAutomatic
        && p.method!=SurfaceDeterminationMethod::RoiMeanIso50)
        || unsigned(p.componentSelection)>2)
        return "Only GlobalAutomatic/RoiMeanIso50 and a supported component selection are accepted.";
    if(unsigned(p.surfaceRoiMode)>1) return "Invalid ROI usage.";
    // 缺省空表示沿用既有 halo；显式值必须是有限非负的模型长度。
    if(p.searchDistanceMm && (!std::isfinite(*p.searchDistanceMm) || *p.searchDistanceMm<0.0))
        return "Search distance must be a finite non-negative model length.";
    if(p.initialIsoValue && !std::isfinite(*p.initialIsoValue)) return "Non-finite material threshold.";
    if(p.materialRange) {
        const auto range=*p.materialRange;
        if(!std::isfinite(range[0]) || !std::isfinite(range[1]) || range[0]>=range[1] ||
           !std::isfinite(range[1]-range[0]) ||
           (p.initialIsoValue && (*p.initialIsoValue<=range[0] || *p.initialIsoValue>=range[1])))
            return "Global automatic surface requires finite background < threshold < material values.";
    }
    if(!std::isfinite(p.seedFraction) || p.seedFraction<=0 || p.seedFraction>=1)
        return "Seed fraction must be inside (0,1).";
    if(!std::isfinite(p.sharpCornerAngleDeg) || p.sharpCornerAngleDeg<=0 || p.sharpCornerAngleDeg>180)
        return "Invalid sharp-corner angle.";
    if(p.componentSelection==SurfaceComponentSelection::Seeded && !p.seedModelPoint)
        return "Seeded selection needs a model point.";
    if(p.seedModelPoint && !std::all_of(p.seedModelPoint->begin(),p.seedModelPoint->end(),
                                     [](double value){return std::isfinite(value);}))
        return "Non-finite seed point.";
    return {};
}
std::string SurfaceRecipeCodec::BuildText(const SurfaceRecipe &p) {
    if(!GetError(p).empty()) return {};
    std::ostringstream out; out.imbue(std::locale::classic());
    out<<std::setprecision(std::numeric_limits<double>::max_digits10)<<"surface-recipe 4\n";
    out<<unsigned(p.method)<<' '<<unsigned(p.componentSelection)<<' ';
    WriteValue(out,p.initialIsoValue); WriteArray(out,p.materialRange); WriteArray(out,p.seedModelPoint);
    out<<p.minimumObjectVoxels<<' '<<p.seedFraction<<' '<<p.sharpCornerAngleDeg;
    // 只有非默认 ROI 语义才追加后缀：历史默认配方的字节保持不变，
    // 旧版本 4 文本也因此可继续解析为 SelectionOnly。
    if(p.surfaceRoiMode!=SurfaceRoiMode::SelectionOnly || p.searchDistanceMm) {
        out<<' '<<unsigned(p.surfaceRoiMode)<<' ';
        WriteValue(out,p.searchDistanceMm);
    }
    out<<'\n';
    return out.str();
}
SurfaceRecipeReadResult SurfaceRecipeCodec::GetRecipe(std::string_view text) {
    if(text.size()>1024U*1024U) return {{},"Recipe text limit exceeded."};
    std::istringstream in{std::string(text)}; in.imbue(std::locale::classic());
    std::string tag; unsigned version=0,method=0,selection=0; SurfaceRecipe p;
    if(!(in>>tag>>version) || tag!="surface-recipe" || version!=4)
        return {{},"Unsupported recipe schema."};
    if(!(in>>method>>selection) ||
       (method!=unsigned(SurfaceDeterminationMethod::GlobalAutomatic)
        && method!=unsigned(SurfaceDeterminationMethod::RoiMeanIso50)) || selection>2 ||
       !ReadValue(in,p.initialIsoValue) || !ReadArray(in,p.materialRange) || !ReadArray(in,p.seedModelPoint) ||
       !(in>>p.minimumObjectVoxels>>p.seedFraction>>p.sharpCornerAngleDeg)) return {{},"Malformed recipe."};
    p.method=static_cast<SurfaceDeterminationMethod>(method);
    p.componentSelection=static_cast<SurfaceComponentSelection>(selection);
    // 可选的后缀只在不改变历史默认文本时出现；缺省即历史 SelectionOnly 语义。
    in>>std::ws;
    if(!in.eof()) {
        unsigned roiMode=0;
        if(!(in>>roiMode) || roiMode>1 || !ReadValue(in,p.searchDistanceMm))
            return {{},"Malformed recipe."};
        p.surfaceRoiMode=static_cast<SurfaceRoiMode>(roiMode);
        in>>std::ws; if(!in.eof()) return {{},"Trailing recipe data."};
    }
    if(auto error=GetError(p);!error.empty()) return {{},error};
    return {p,{}};
}
