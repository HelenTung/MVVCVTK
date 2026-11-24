// 测试用途：普通上位机视角的 API-only 消费者。只包含 MVVCVTK/API 头，
// 以 HostFeatureEntry 身份基类挂接/摘除 SDK Feature，不触碰任何 SPI 头。
#include "MVVCVTK/API/Data/DataGraphTypes.h"
#include "MVVCVTK/API/Data/GridGeometryTypes.h"
#include "MVVCVTK/API/Data/ImageReadTypes.h"
#include "MVVCVTK/API/Data/RoiTypes.h"
#include "MVVCVTK/API/Features/GapAnalysis/Host/GapHostFeature.h"
#include "MVVCVTK/API/Features/MetrologyAlignment/Host/MetrologyAlignmentHostFeature.h"
#include "MVVCVTK/API/Features/MetrologyAlignment/Host/MetrologyReport.h"
#include "MVVCVTK/API/Features/OrthogonalCrop/Host/CropHostFeature.h"
#include "MVVCVTK/API/Host/HostFeatureEntry.h"
#include "MVVCVTK/API/Host/Types/HostRequestTypes.h"
#include "MVVCVTK/API/Host/Types/HostSessionTypes.h"
#include "MVVCVTK/API/Host/Types/HostValueTypes.h"
#include "MVVCVTK/API/Host/Types/HostViewTypes.h"
#include "MVVCVTK/API/Host/VtkAppHostSession.h"
#include "MVVCVTK/API/Interaction/InputBindings.h"
#include "MVVCVTK/API/Interaction/InteractionController.h"
#include "MVVCVTK/API/Interaction/NavigationTypes.h"
#include "MVVCVTK/API/Interaction/ViewNavigation.h"

#include <memory>

namespace {

std::shared_ptr<HostFeatureEntry> MakeCropEntry()
{
    return std::make_shared<CropHostFeature>();
}

std::shared_ptr<HostFeatureEntry> MakeGapEntry()
{
    return std::make_shared<GapHostFeature>(GapHostConfig{});
}

std::shared_ptr<HostFeatureEntry> MakeMetrologyEntry()
{
    return std::make_shared<MetrologyAlignmentHostFeature>(AlignmentConfig{});
}

bool AttachAndDetach(VtkAppHostSession& session,
    const std::shared_ptr<HostFeatureEntry>& entry)
{
    return entry && session.AttachFeature(entry) && session.DetachFeature(*entry);
}

bool UseApiValues()
{
    HostMeshImportRequest mesh;
    mesh.vertices = { 0.0, 0.0, 0.0 };
    mesh.triangles = { 0, 0, 0 };
    mesh.coordinateFrame = "RAS";
    HostDataSelectRequest select;
    select.dataRevision = DataRevisionRef{};
    select.expectedBindingRevision = 0;
    MetrologyReport report;
    return mesh.vertices.size() == 3
        && select.dataRevision.entityId.bytes[0] == 0
        && report.alignments.empty();
}

} // namespace

int main()
{
    auto crop = MakeCropEntry();
    auto gap = MakeGapEntry();
    auto metrology = MakeMetrologyEntry();
    if (!crop || !gap || !metrology) return 1;
    // 公开值类型必须支持普通上位机的拷贝赋值；renderWindow 为按值 vtkSmartPointer，
    // 该实例化还验证 HostSessionTypes.h 对消费者自足（D11 回退口径）。
    HostSessionConfig config;
    HostRenderViewConfig view;
    view.id = "api-only";
    config.renderViews = { view };
    const HostSessionConfig copiedConfig = config;
    const HostRenderViewConfig copiedView = view;
    if (copiedConfig.renderViews.size() != 1
        || copiedConfig.renderViews.front().id != "api-only"
        || copiedView.id != "api-only") {
        return 3;
    }
    VtkAppHostSession session{ HostSessionConfig{} };
    const auto controller = session.GetInteractionController();
    (void)AttachAndDetach(session, crop);
    (void)AttachAndDetach(session, gap);
    (void)AttachAndDetach(session, metrology);
    // 编译期契约是本探针的目的；未构建会话的挂接结果不是失败条件。
    return UseApiValues() && !controller ? 0 : 2;
}
