// 测试用途：按构建开关创建并挂载可选功能，组合手动和自动化共用的测试页面。
#pragma once
#include "Modules/ModulePanel.h"
#include <vector>
#if defined(MANUAL_PART)
#include <memory>
#include <optional>
// 全局类型（非 Manual 命名空间）：前向声明只能放在命名空间外。
class PartSegmentationHostFeature;
struct PartSetSnapshot;
#endif
namespace Manual {
std::vector<ModulePanel*> BuildModules(TestContext context, QWidget* parent);
#if defined(MANUAL_PART)
// 仅当零件结果快照未失效且与当前输入体数据同源时返回标签图；否则返回空修订。
// 供手动/自动化共用，避免把上一代体数据的标签图送进壁厚等下游。
DataRevisionRef GetCurrentPartLabels(
    const std::shared_ptr<PartSegmentationHostFeature>& part,
    const std::weak_ptr<VtkAppHostSession>& session);
// 纯判定入口：快照来源、标签目录描述或 data catalog 的 source-volume 边
// 任一可确认同源即放行；跨源或快照失效返回空。
DataRevisionRef ResolvePartLabels(
    const std::shared_ptr<const PartSetSnapshot>& partSet,
    DataRevisionRef labelMap,
    const std::optional<ImageDescriptor>& image,
    const std::vector<LabelMapDescriptor>& labelMaps,
    const std::optional<HostDataCatalog>& catalog);
#endif
}
