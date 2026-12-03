#pragma once

// RoiEditing 私有解析显示辅助：数据域边界盖面的几何构建与裁剪。
// 只服务显示几何，不参与成员判定、分析、掩膜或导出。
#include "RoiSparseGeometry.h"

#include <vtkSmartPointer.h>
#include <functional>
#include <vector>

class vtkImplicitFunction;
class vtkPolyData;

namespace RoiAnalyticDomainBoundary {

// 源空间零平面：value(point) = normal · point + offset，value > 0 为保留一侧。
struct ClipPlane final {
    RoiSparse::Point normal{};
    double offset = 0.0;
};

// 单位盒（局部 [-1,1]^3）经 boxToSource 仿射变换后的焊接闭壳。
// 六个面共享网格顶点，三角环绕严格朝外；vtkFeatureEdges 因此只把真实裁剪环
// 当作边界棱线，不会把每个网格子四边形的四条边都当成开放边。
vtkSmartPointer<vtkPolyData> BuildWeldedBoxSurface(const RoiSparse::Matrix& boxToSource,
    int subdivisions);

// 平面精确域盖面：按 planes 把域盒六个面切成单元。零面都由这些平面构成的
// 布尔表达式在每个单元内符号恒定，按 clipValue 在单元内点分类后三角化保留。
// 返回三角环绕朝数据域外；排列单元超限时返回 nullptr，调用方必须改用裁剪路径。
// 排列完成但域边界不在 ROI 上时返回空 PolyData（不是 nullptr）。
vtkSmartPointer<vtkPolyData> BuildPlanarBoxBoundary(const RoiSparse::Matrix& boxToSource,
    const std::vector<ClipPlane>& planes,
    const std::function<double(const RoiSparse::Point&)>& clipValue, double epsilon,
    const std::function<void()>& checkpoint);

// 用 clipFunction（value > 0 保留）裁剪焊接盒面，焊接舍入级重合顶点后回调
// append 一次。epsilon 由调用方包含在 clipFunction 的求值中。
bool AppendClippedDomainBoundary(vtkPolyData* surface, vtkImplicitFunction* clipFunction,
    const std::function<void()>& checkpoint, const std::function<void(vtkPolyData*)>& append);

// 按包围盒尺度焊接浮点舍入级重合顶点，不改变三角环绕方向。
vtkSmartPointer<vtkPolyData> WeldSurface(vtkPolyData* surface,
    const std::function<void()>& checkpoint);

} // namespace RoiAnalyticDomainBoundary
