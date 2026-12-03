#pragma once

#include "GapAnalysisTypes.h"
#include "GapPerfLog.h"
#include "Algorithms/GapSurfaceBuilder.h"
#include "Host/RoiReadTypes.h"
#include "Render/Support/AnalysisColorStyle.h"
#include "Render/GapLabelLookupTable.h"
#include "MappedArrayStorage.h"
#include "FeatureSupport/SpatialMeshSource.h"
#include <vtkCellData.h>
#include <vtkCellArray.h>
#include <vtkPoints.h>
#include <vtkFlyingEdges3D.h>
#include <vtkIntArray.h>
#include <vtkStringArray.h>
#include <vtkPointData.h>
#include <vtkVariant.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkNew.h>
#include <atomic>
#include <cmath>
#include <limits>

// 私有显示产物不发布到 DataGraph，正式标签、网格与供应商统计完全独立。
// 2D 切片的标准表 LUT：值域按“整数 ID 落在表项正中心”布置，GPU 纹理与 CPU 查询
// 必须命中同一表项；因此这里按 ID 直接换算表项，不复用 vtkLookupTable 的半格取整。
class GapSliceLookupTable final : public vtkLookupTable {
public:
    static GapSliceLookupTable* New();
    vtkTypeMacro(GapSliceLookupTable,vtkLookupTable);
    const unsigned char* MapValue(double value) override
    {
        const auto count=this->GetNumberOfTableValues();
        if(count<=0||!std::isfinite(value)||std::trunc(value)!=value)return this->GetPointer(0);
        const auto* range=this->GetTableRange();
        const auto minimum=static_cast<std::int64_t>(std::llround(range[0]+1.5));
        const auto index=static_cast<std::int64_t>(std::llround(value))-minimum+1;
        if(index<0||index>=count)return this->GetPointer(0);
        return this->GetPointer(static_cast<vtkIdType>(index));
    }
    double GetOpacity(double value) override {return MapValue(value)[3]/255.0;}
    void GetColor(double value,double rgb[3]) override
    {
        const auto* color=MapValue(value);
        for(int component=0;component<3;++component)rgb[component]=color[component]/255.0;
    }
    // 软件重采样路径同样按整数 ID 定位表项，避免 vtkLookupTable 的半格取整差异。
    void MapScalarsThroughTable2(void* input,unsigned char* output,int type,
        int count,int increment,int format) override
    {
        if(format<VTK_LUMINANCE||format>VTK_RGBA) {
            this->Superclass::MapScalarsThroughTable2(input,output,type,count,increment,format);return;
        }
        switch(type) {
            vtkTemplateMacro(MapRows(static_cast<const VTK_TT*>(input),output,count,increment,format));
        default:this->Superclass::MapScalarsThroughTable2(input,output,type,count,increment,format);break;
        }
    }
protected:
    template<class Value>
    void MapRows(const Value* input,unsigned char* output,int count,int increment,int format)
    {
        const auto alpha=this->GetAlpha();
        bool hasLast=false;double lastValue=0;std::array<unsigned char,4> cached{};
        for(int index=0;index<count;++index,input+=increment,output+=format) {
            const double value=static_cast<double>(*input);
            if(!hasLast||value!=lastValue) {
                std::copy_n(MapValue(value),4,cached.begin());hasLast=true;lastValue=value;
            }
            if(format==VTK_RGB||format==VTK_RGBA) {
                std::copy_n(cached.data(),3,output);
                if(format==VTK_RGBA)output[3]=static_cast<unsigned char>(cached[3]*alpha+.5);
            }else {
                output[0]=static_cast<unsigned char>(cached[0]*.30+cached[1]*.59+cached[2]*.11+.5);
                if(format==VTK_LUMINANCE_ALPHA)output[1]=static_cast<unsigned char>(cached[3]*alpha+.5);
            }
        }
    }
};
inline vtkStandardNewMacro(GapSliceLookupTable);

struct GapDisplayData final {
    vtkSmartPointer<vtkPolyData> mesh;
    vtkSmartPointer<vtkLookupTable> labels;
    // 2D 切片专用的标准表 LUT：VTK 图像映射按表纹理取值，不会调用 MapValue 覆盖；
    // 仅当正式编号跨度可表化时生成，逐项颜色与 labels 的精确映射完全一致。
    vtkSmartPointer<vtkLookupTable> sliceLabels;
    vtkSmartPointer<vtkLookupTable> volumes;
    std::shared_ptr<const FeatureInternal::SpatialMeshSource> spatial;
    bool hasRegions = false;
    std::string resultLabel;
    // 稀疏 ID 与其正式体积只供重新着色，切换不重新提取网格或修改标签。
    std::shared_ptr<const GapRegionVolumes> regionVolumes;
    std::shared_ptr<const DataArray<std::int32_t>> boundaryRegions;
    std::array<double, 2> resultRange{0, 0};
    std::array<double,2> mappingRange{0,0};
    GapDisplayParams params;

    // 表条目上限（约 4 MiB）：超限时保留稀疏 MapValue LUT，切片退回原行为。
    static constexpr std::int64_t sliceTableEntryLimit = 1 << 20;

    static void SetSliceTable(GapDisplayData& display,GapLabelLookupTable& labels)
    {
        display.sliceLabels=nullptr;
        if(!display.regionVolumes||display.regionVolumes->empty()||!display.regionVolumes->front().first)return;
        const auto minimum=static_cast<std::int64_t>(display.regionVolumes->front().first);
        const auto maximum=static_cast<std::int64_t>(display.regionVolumes->back().first);
        const auto span=maximum-minimum;
        if(minimum<=0||span<0||span+2>sliceTableEntryLimit)return;
        try {
            auto table=vtkSmartPointer<GapSliceLookupTable>::New();
            const auto entries=static_cast<vtkIdType>(span)+2;
            table->SetNumberOfTableValues(entries);
            // 值域向两侧各留半格：整数 ID 恰好落在对应表项中心（纹理过滤不跨格），
            // 表索引 0 恒为背景/未知透明，索引 i+1 对应 minId+i。
            table->SetTableRange(static_cast<double>(minimum)-1.5,static_cast<double>(maximum)+0.5);
            for(vtkIdType index=0;index<entries;++index)table->SetTableValue(index,0,0,0,0);
            for(const auto& entry:*display.regionVolumes) {
                const auto offset=static_cast<std::int64_t>(entry.first)-minimum;
                if(offset<0||offset+1>=entries)continue;
                const auto* rgba=labels.MapValue(entry.first);
                table->SetTableValue(static_cast<vtkIdType>(offset)+1,
                    rgba[0]/255.0,rgba[1]/255.0,rgba[2]/255.0,rgba[3]/255.0);
            }
            table->SetBelowRangeColor(0,0,0,0);table->SetAboveRangeColor(0,0,0,0);
            table->UseBelowRangeColorOn();table->UseAboveRangeColorOn();
            table->SetNanColor(0,0,0,0);
            table->Build();
            display.sliceLabels=std::move(table);
        } catch(...) {
            display.sliceLabels=nullptr;
        }
    }

    static AnalysisColorStyle::RampMode GetRampMode(GapColorMode mode)
    {
        switch (mode) {
        case GapColorMode::Constant: return AnalysisColorStyle::RampMode::Constant;
        case GapColorMode::Gradient: return AnalysisColorStyle::RampMode::Gradient;
        case GapColorMode::Rainbow: return AnalysisColorStyle::RampMode::Rainbow;
        case GapColorMode::InverseRainbow: return AnalysisColorStyle::RampMode::InverseRainbow;
        case GapColorMode::HueLoop: return AnalysisColorStyle::RampMode::HueLoop;
        default: return static_cast<AnalysisColorStyle::RampMode>(-1);
        }
    }
    static AnalysisColorStyle::RampParams GetColorRamp(const GapDisplayParams& params)
    {
        AnalysisColorStyle::RampParams ramp;ramp.mode=GetRampMode(params.mode);
        ramp.isReversed=params.isReversed;
        ramp.constantColor = params.constantColor; ramp.lowColor = params.lowColor;
        ramp.highColor = params.highColor; ramp.belowColor = params.belowColor;
        ramp.aboveColor = params.aboveColor;
        ramp.opacityRange=params.opacityRange;
        ramp.blend=params.style==GapDisplayStyle::Constant ? AnalysisColorStyle::BlendMode::Constant
            : params.style==GapDisplayStyle::Inclined ? AnalysisColorStyle::BlendMode::Inclined
            : params.style==GapDisplayStyle::InverseInclined ? AnalysisColorStyle::BlendMode::InverseInclined
            : static_cast<AnalysisColorStyle::BlendMode>(-1);
        for(const auto& segment:params.segments)
            ramp.segments.push_back({segment.lower,segment.upper,GetRampMode(segment.mode),segment.lowColor,segment.highColor});
        return ramp;
    }

    static bool GetParamsValid(const GapDisplayParams& params) noexcept
    {
        if(!AnalysisColorStyle::GetLegendLayoutValid(params) || params.segments.size()>1024 || !std::isfinite(params.opacity) || params.opacity<0 || params.opacity>1)return false;
        try { return AnalysisColorStyle::GetRampValid(GetColorRamp(params))
            && (params.rangeMode == GapRangeMode::Result
                || (params.rangeMode == GapRangeMode::SelectedInterval
                    && std::isfinite(params.range[0]) && std::isfinite(params.range[1])
                    && params.range[0] >= 0 && params.range[0] < params.range[1]));
        } catch (...) { return false; }
    }

    static std::shared_ptr<const GapDisplayData> CreateColors(
        const GapDisplayData& source, const GapDisplayParams& params)
    {
        if (!GetParamsValid(params)) return {};
        auto result = std::make_shared<GapDisplayData>(source);
        result->params = params;AnalysisColorStyle::SetTailColors(result->params);
        result->mappingRange = params.rangeMode == GapRangeMode::Result ? source.resultRange : params.range;
        const auto ramp=GetColorRamp(params);
        if(result->mappingRange==source.mappingRange && AnalysisColorStyle::GetRampEqual(ramp,GetColorRamp(source.params)))return result;
        result->volumes = AnalysisColorStyle::BuildRamp(result->mappingRange,ramp);
        auto labels=vtkSmartPointer<GapLabelLookupTable>::New();
        labels->SetRegions(source.regionVolumes,result->mappingRange,ramp);
        labels->SetBoundaryRegions(source.boundaryRegions);
        result->labels=labels;
        SetSliceTable(*result,*labels);
        return result;
    }

    static std::shared_ptr<const GapDisplayData> Build(vtkImageData* image,
        const DataArray<VoidRegion>& regions, const std::atomic<bool>& isStopping,
        const RoiReadSnapshot& evaluationRoi={},const DataArray<VoidRegion>* parentRegions=nullptr,
        std::string* failureReason=nullptr,vtkPolyData* preparedMesh=nullptr,
        std::shared_ptr<const SurfaceMeshPayload> preparedPayload={})
    {
        if (failureReason) failureReason->clear();
        GapPerf::Timer perfTotal,perfStage;
        const auto fail = [&](const std::string& reason) -> std::shared_ptr<const GapDisplayData> {
            if (failureReason) *failureReason = reason;
            return {};
        };
        if (!image || image->GetScalarType() != VTK_INT
            || image->GetNumberOfScalarComponents() != 1) return {};
        auto result = std::make_shared<GapDisplayData>();
        std::array<double, 2> range{std::numeric_limits<double>::max(),
            std::numeric_limits<double>::lowest()};
        ResultArrayStorage directoryStorage;
        auto directory=std::make_shared<GapRegionVolumes>(directoryStorage.GetStorage());
        auto boundaryRegions=std::make_shared<DataArray<std::int32_t>>(directoryStorage.GetStorage());
        directory->reserve(regions.size());
        boundaryRegions->reserve(regions.size());
        for (const auto& region : regions) {
            if(isStopping.load())return {};
            if (region.id <= 0
                || !std::isfinite(region.volumeMM3) || region.volumeMM3 < 0) return {};
            if(region.voxelCount<=0)continue;
            directory->emplace_back(region.id,region.volumeMM3);
            if(region.boundaryStatus==GapBoundaryStatus::BoundaryUncertain)boundaryRegions->push_back(region.id);
            else {
                range[0] = std::min(range[0], double(region.volumeMM3));
                range[1] = std::max(range[1], double(region.volumeMM3));
            }
        }
        try {
            std::sort(directory->begin(),directory->end(),[&](const auto& a,const auto& b){
                if(isStopping.load())throw std::runtime_error("Gap display directory cancelled.");return a.first<b.first;});
        }catch(const std::runtime_error&){if(isStopping.load())return {};throw;}
        if(std::adjacent_find(directory->begin(),directory->end(),[](const auto& a,const auto& b){return a.first==b.first;})!=directory->end())return {};
        result->regionVolumes=std::move(directory);
        std::sort(boundaryRegions->begin(),boundaryRegions->end());
        directoryStorage.Finish();
        result->boundaryRegions=std::move(boundaryRegions);
        result->hasRegions = !result->regionVolumes->empty();
        if (!result->hasRegions || range[0]==std::numeric_limits<double>::max()) range = {0, 0};
        result->resultRange=range;result->mappingRange=range;
        result->volumes = AnalysisColorStyle::BuildRamp(range, GetColorRamp(result->params));
        auto labels=vtkSmartPointer<GapLabelLookupTable>::New();
        labels->SetRegions(result->regionVolumes,range,GetColorRamp(result->params),result->volumes);
        labels->SetBoundaryRegions(result->boundaryRegions);
        result->labels=labels;
        SetSliceTable(*result,*labels);
        GapPerf::Log("display.directory",perfStage.ResetMs());
        auto geometry=preparedMesh?vtkSmartPointer<vtkPolyData>(preparedMesh):GapSurfaceBuilder::Build(image,regions,isStopping,evaluationRoi,parentRegions,nullptr,true,directoryStorage.GetStorage());
        if(!geometry)return fail("Gap surface construction failed or was cancelled.");
        GapPerf::Log("display.surface",perfStage.ResetMs());
        result->mesh=vtkSmartPointer<vtkPolyData>::New();result->mesh->ShallowCopy(geometry);
        auto* regionIds=vtkDataArray::SafeDownCast(geometry->GetCellData()->GetArray("gap.region.id"));
        if(!regionIds)return fail("Gap surface region identifiers are missing.");
        // 显示只创建数组外壳，共享正式几何与编号缓冲，不修改正式候选的属性名。
        auto displayIds=MeshVtkStorage::GetIntegerIds(regionIds,[&]{return isStopping.load();});
        if(!displayIds)return fail("Gap surface region identifiers are invalid or cancelled.");displayIds->SetName("gap.display.id");
        GapPerf::Log("display.ids",perfStage.ResetMs());
        result->mesh->GetCellData()->RemoveArray("gap.region.id");result->mesh->GetCellData()->SetScalars(displayIds);
        if(preparedPayload)result->spatial=FeatureInternal::SpatialMeshSource::Build(std::move(preparedPayload),[&]{return isStopping.load();});
        GapPerf::Log("display.spatial",perfStage.ResetMs());
        GapPerf::LogCount("display.faces",geometry->GetNumberOfPolys());
        GapPerf::LogCount("display.points",geometry->GetNumberOfPoints());
        GapPerf::Log("display.total",perfTotal.GetMs());
        return isStopping.load() ? nullptr : result;
    }
};
