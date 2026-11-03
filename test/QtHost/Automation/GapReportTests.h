// 测试用途：孔隙边界/混合报告的非工作台回归入口。
#pragma once
#include <QString>
namespace Manual {
// 真实输入必须显式给出与数据契约一致的统计参数；缺一项就不执行真实场景。
struct GapRealReportInput final {
    QString path;
    bool hasSpacing = false;
    bool hasIso = false;
    bool hasBackground = false;
    bool hasMaterial = false;
    double spacingMM = 0.0;
    double isoValue = 0.0;
    double backgroundMean = 0.0;
    double materialMean = 0.0;
    bool GetComplete() const
    {
        return !path.isEmpty() && hasSpacing && hasIso
            && hasBackground && hasMaterial;
    }
};
void CheckGapBoundaryReport(const GapRealReportInput& realInput = {});
}
