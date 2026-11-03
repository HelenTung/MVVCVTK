#pragma once
#include "FeatureSupport/SpatialMeshSource.h"
#include <vtkCellArray.h>
#include <vtkCellData.h>
#include <vtkCutter.h>
#include <vtkDataArray.h>
#include <vtkDoubleArray.h>
#include <vtkIdTypeArray.h>
#include <vtkIntArray.h>
#include <vtkNew.h>
#include <vtkPlane.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <vector>

namespace FeatureInternal {
// 切片截线：先把批次裁剪到跨越切面的单元，再交给 vtkCutter。
// vtkCutter 仍负责生成截线并把正式面 ID 透传到输出单元；这里不替换切割器，
// 只避免每个切片都对整页 16384 个面做一次隐函数求值。
inline vtkSmartPointer<vtkPolyData> CutSpatialMeshBySection(
    vtkPolyData* mesh,const std::array<double,4>& section,
    const std::function<bool()>& cancel={})
{
    auto* points=mesh?mesh->GetPoints():nullptr;
    auto* polys=mesh?mesh->GetPolys():nullptr;
    if(!points||!polys)return nullptr;
    const double normal[3]{section[0],section[1],section[2]};
    const double offset=section[3];
    const double lengthSquared=normal[0]*normal[0]+normal[1]*normal[1]+normal[2]*normal[2];
    if(!(lengthSquared>0)||!std::isfinite(lengthSquared))return nullptr;
    const vtkIdType pointCount=points->GetNumberOfPoints();
    std::vector<double> values(static_cast<std::size_t>(std::max<vtkIdType>(pointCount,0)));
    double scale=std::abs(offset);
    for(vtkIdType i=0;i<pointCount;++i) {
        if(cancel&&!(i%4096)&&cancel())return nullptr;
        const double* position=points->GetPoint(i);
        const double value=normal[0]*position[0]+normal[1]*position[1]+normal[2]*position[2]+offset;
        values[static_cast<std::size_t>(i)]=value;
        scale=std::max(scale,std::abs(value));
    }
    // 与 vtkCutter 的零平面判定保持同一量级的安全边界，只排掉确定在单侧的单元。
    const double epsilon=scale*64*std::numeric_limits<double>::epsilon();
    auto* sourceOffsets=polys->GetOffsetsArray();
    auto* sourceConnectivity=polys->GetConnectivityArray();
    if(!sourceOffsets||!sourceConnectivity)return nullptr;
    auto* faceIds=vtkIdTypeArray::SafeDownCast(mesh->GetCellData()->GetArray(SpatialMeshSource::faceIds));
    const vtkIdType cellCount=polys->GetNumberOfCells();
    std::vector<int> offsets;
    std::vector<int> connectivity;
    std::vector<vtkIdType> selectedIds;
    offsets.reserve(static_cast<std::size_t>(cellCount)+1);
    connectivity.reserve(static_cast<std::size_t>(std::max<vtkIdType>(cellCount,0))*3);
    if(faceIds)selectedIds.reserve(static_cast<std::size_t>(cellCount));
    offsets.push_back(0);
    for(vtkIdType cell=0;cell<cellCount;++cell) {
        if(cancel&&!(cell%4096)&&cancel())return nullptr;
        const vtkIdType begin=static_cast<vtkIdType>(sourceOffsets->GetTuple1(cell));
        const vtkIdType end=static_cast<vtkIdType>(sourceOffsets->GetTuple1(cell+1));
        double low=values[static_cast<std::size_t>(static_cast<vtkIdType>(sourceConnectivity->GetTuple1(begin)))];
        double high=low;
        for(vtkIdType k=begin+1;k<end;++k) {
            const auto point=static_cast<vtkIdType>(sourceConnectivity->GetTuple1(k));
            const double value=values[static_cast<std::size_t>(point)];
            low=std::min(low,value);
            high=std::max(high,value);
        }
        if(low>epsilon||high< -epsilon)continue;
        for(vtkIdType k=begin;k<end;++k)
            connectivity.push_back(static_cast<int>(static_cast<vtkIdType>(sourceConnectivity->GetTuple1(k))));
        offsets.push_back(static_cast<int>(connectivity.size()));
        if(faceIds)selectedIds.push_back(faceIds->GetValue(cell));
    }
    auto result=vtkSmartPointer<vtkPolyData>::New();
    if(connectivity.empty())return result;
    vtkNew<vtkIntArray> filteredOffsets;
    filteredOffsets->SetNumberOfValues(static_cast<vtkIdType>(offsets.size()));
    for(std::size_t i=0;i<offsets.size();++i)filteredOffsets->SetValue(static_cast<vtkIdType>(i),offsets[i]);
    vtkNew<vtkIntArray> filteredConnectivity;
    filteredConnectivity->SetNumberOfValues(static_cast<vtkIdType>(connectivity.size()));
    for(std::size_t i=0;i<connectivity.size();++i)filteredConnectivity->SetValue(static_cast<vtkIdType>(i),connectivity[i]);
    vtkNew<vtkCellArray> cells;
    cells->SetData(filteredOffsets,filteredConnectivity);
    vtkNew<vtkPolyData> input;
    input->SetPoints(points);
    input->SetPolys(cells);
    if(faceIds) {
        vtkNew<vtkIdTypeArray> ids;
        ids->SetName(SpatialMeshSource::faceIds);
        ids->SetNumberOfValues(static_cast<vtkIdType>(selectedIds.size()));
        for(std::size_t i=0;i<selectedIds.size();++i)ids->SetValue(static_cast<vtkIdType>(i),selectedIds[i]);
        input->GetCellData()->AddArray(ids);
    }
    if(cancel&&cancel())return nullptr;
    vtkNew<vtkPlane> plane;
    // 用未归一化的法向换算平面点：n·p + d = 0；vtkPlane 内部再归一化。
    const double origin[3]{-offset*normal[0]/lengthSquared,-offset*normal[1]/lengthSquared,
        -offset*normal[2]/lengthSquared};
    plane->SetOrigin(origin);
    plane->SetNormal(normal);
    vtkNew<vtkCutter> cutter;
    cutter->SetCutFunction(plane);
    cutter->GenerateTrianglesOff();
    cutter->SetInputData(input);
    cutter->Update();
    if(cancel&&cancel())return nullptr;
    result->ShallowCopy(cutter->GetOutput());
    return result;
}
} // namespace FeatureInternal
