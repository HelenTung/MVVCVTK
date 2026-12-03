// 测试用途：孔隙边界/混合报告的非工作台回归入口。
#pragma once
#include <cmath>
#include <QString>
namespace Manual {
// 真实输入必须显式给出与数据契约一致的统计参数；缺一项/无效一项都不执行真实场景。
struct GapRealReportInput final {
    QString path;
    bool spacingProvided = false;
    bool isoProvided = false;
    bool backgroundProvided = false;
    bool materialProvided = false;
    double spacingMM = 0.0;
    double isoValue = 0.0;
    double backgroundMean = 0.0;
    double materialMean = 0.0;
    bool GetProvided() const
    {
        return spacingProvided && isoProvided && backgroundProvided && materialProvided;
    }
    // spacing 必须为正有限值；灰度允许 0 与负值，只要求有限。
    bool GetValid() const
    {
        return spacingProvided && std::isfinite(spacingMM) && spacingMM > 0.0
            && isoProvided && std::isfinite(isoValue)
            && backgroundProvided && std::isfinite(backgroundMean)
            && materialProvided && std::isfinite(materialMean);
    }
};
void CheckGapBoundaryReport(const GapRealReportInput& realInput = {});
}
