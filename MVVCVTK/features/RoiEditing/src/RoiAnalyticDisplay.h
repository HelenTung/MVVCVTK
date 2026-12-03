#pragma once

// RoiEditing 私有 3D 显示几何：解析 ROI 的浅玻璃壳与结构棱线。
// 只为显示服务，不是成员判定、切片、掩膜或归档的数据真值；真值始终来自 RoiRead 查询。
#include "Data/RoiTypes.h"
#include "RoiSparseGeometry.h"

#include <vtkSmartPointer.h>
#include <array>
#include <cstddef>
#include <functional>
#include <vector>

class vtkPolyData;

namespace RoiAnalyticDisplay {

// 解析显示判定：定义只含 SourceDomain/布尔节点与解析边界图元
// （Box/HalfSpace/Sphere/Cylinder/Cone/Ellipsoid/EllipticCylinder/RoundedRectangle），
// 且无掩膜、体素集合、标签筛选或节点局部域。Brush/MaskReference/VoxelSet/Contour/
// ProjectedContour 一律返回 false，继续使用既有体素/轮廓显示管线。
bool GetIsAnalytic(const RoiDefinition& definition);

struct Mesh final {
    // 闭合浅壳（带点法向），供 RoiShellActor 与掠射角轮廓通道共用。
    vtkSmartPointer<vtkPolyData> surface;
    // 结构棱线/裁剪环/特征环，供 RoiBoundaryActor 绘制。
    vtkSmartPointer<vtkPolyData> edges;
    std::size_t triangles = 0;
    std::size_t edgeSegments = 0;
};

// 在源空间中构建显示几何。definition 必须通过 GetIsAnalytic，domain 必须有效。
// checkpoint 抛 RoiError::Cancelled 时中止；失败抛 RoiError。
Mesh Build(const RoiDefinition& definition, const RoiSparse::Domain& domain,
    const std::function<void()>& checkpoint);

} // namespace RoiAnalyticDisplay
