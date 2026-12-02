#include "PageSpecBuilder.h"
#include <QJsonArray>
#include <QJsonObject>
#include <utility>
#include <vector>

namespace Manual {
using namespace PageSpec;
ProtoPageSpec BuildArtifactPageSpec()
{
    ProtoPageSpec spec;
    spec.id = "artifact";
    spec.title = "校正";
    auto& candidate = AddGroup(spec.groups, "校正候选");
    // 图册的“无候选”是普通文本行，不是加粗小标题。
    AddField(candidate, "artifact-candidates", "无候选", "label");
    auto& input = AddGroup(spec.groups, "输入");
    AddField(input, "artifact-source-label", "灰度数据", "label");
    auto& sourceField = AddField(input, "artifact-source", "", "reference");
    sourceField.placeholder = QStringLiteral("未选择");
    sourceField.kinds = "data";
    auto& operation = AddGroup(spec.groups, "校正操作");
    auto& methods = AddField(operation, "artifact-methods", "", "modes", "ring");
    Options(methods, {{"ring", "环校正"}, {"diffusion", "扩散"}, {"smooth", "组合"}});
    methods.columns = 3;
    // 三个 ROI 引用都补齐“从场景选取”入口与友好占位，不再让用户输入内部 ID。
    for (const auto& entry : std::vector<std::pair<QString, QString>>{
             {"artifact-processing", QStringLiteral("处理范围 ROI")},
             {"artifact-protection", QStringLiteral("保护范围 ROI")},
             {"artifact-quality", QStringLiteral("质量采样 ROI")}}) {
        auto& roiField = AddField(operation, entry.first, entry.second, "reference");
        roiField.kinds = "roi";
        roiField.placeholder = QStringLiteral("未选择");
        roiField.trailingButton = QStringLiteral("从场景选取");
        roiField.trailingAction = QStringLiteral("pickReference");
        roiField.trailingConstant = entry.first;
    }
    auto& ring = AddGroup(spec.groups, "环校正参数");
    ring.when = WhenAny("artifact-methods", {"ring", "smooth"});
    AddField(ring, "artifact-axis-title", "网格轴", "label");
    auto& axis = AddField(ring, "artifact-axis", "", "modes", "2");
    Options(axis, {{"0", "X"}, {"1", "Y"}, {"2", "Z"}});
    axis.columns = 3;
    auto& indexU = AddField(ring, "artifact-index", "环中心 U（体素）", "text");
    indexU.row = "artifact-center-row";
    indexU.placeholder = "留空自动取截面中心";
    auto& indexV = AddField(ring, "artifact-index-v", "环中心 V（体素）", "text");
    indexV.row = "artifact-center-row";
    indexV.placeholder = "留空自动取截面中心";
    // 扩散参数：参考 schema 的完整四项；仅在扩散/组合模式下可见。
    // artifact-diffusion/artifact-combined 截图状态切换模式后直接取参，保持默认展开。
    auto& diffusionGroup = AddGroup(spec.groups, "扩散参数",
        WhenAny("artifact-methods", {"diffusion", "smooth"}));
    AddField(diffusionGroup, "artifact-iterations", "迭代次数", "text", "4");
    AddField(diffusionGroup, "artifact-diffusion-threshold", "扩散阈值", "text", "1");
    AddField(diffusionGroup, "artifact-factor", "扩散系数", "text", "0.25");
    AddField(diffusionGroup, "artifact-slab", "分块深度", "text", "8");
    auto& groups = spec.groups;
    Bind(groups, "artifact-source", "Ring|Diffusion|Combined", "source", "string");
    Bind(groups, "artifact-processing", "Ring|Diffusion|Combined", "processingRoi", "string");
    Bind(groups, "artifact-protection", "Ring|Diffusion|Combined", "protectionRoi", "string");
    Bind(groups, "artifact-quality", "Ring|Diffusion|Combined", "qualityRoi", "string");
    if (auto* field = FindField(groups, "artifact-axis")) {
        field->bindAction = "Ring|Combined";
        field->bindPath = "ring.axis";
        field->bindKind = "integer";
    }
    Bind(groups, "artifact-index", "Ring|Combined", "ring.centerIndex.0", "number");
    Bind(groups, "artifact-index-v", "Ring|Combined", "ring.centerIndex.1", "number");
    Bind(groups, "artifact-iterations", "Diffusion|Combined", "diffusion.iterations", "number");
    Bind(groups, "artifact-diffusion-threshold", "Diffusion|Combined", "diffusion.threshold", "number");
    Bind(groups, "artifact-factor", "Diffusion|Combined", "diffusion.factor", "number");
    Bind(groups, "artifact-slab", "Diffusion|Combined", "diffusion.slabDepth", "number");
    auto& run = AddFooter(spec.footer, "artifact-generate", "生成校正候选", true);
    run.action = "Ring";
    run.business = false;
    run.extra = QJsonObject{{"__fromField", "artifact-methods"},
        {"__map", QJsonObject{{"ring", "Ring"}, {"diffusion", "Diffusion"}, {"smooth", "Combined"}}}};
    // 环中心留空时后端按数据截面中心自动估计，不作为必填门禁。
    run.tooltip = "环中心留空时自动取截面中心。";
    run.when = WhenAny("artifact-methods", {"ring", "diffusion", "smooth"});
    auto& publish = AddFooter(spec.footer, "artifact-publish", "保存校正结果", false);
    publish.action = "Commit";
    publish.business = false;
    publish.tooltip = "把当前校正候选保存为正式结果。";
    auto& discard = AddFooter(spec.footer, "artifact-discard", "丢弃校正候选", false);
    discard.action = "Discard";
    discard.business = false;
    discard.tooltip = "丢弃当前校正候选，不生成结果。";
    // 整数类控件：体素索引、迭代次数、分块深度不带小数。
    IntegerValue(groups, "artifact-index");
    IntegerValue(groups, "artifact-index-v");
    IntegerValue(groups, "artifact-iterations");
    IntegerValue(groups, "artifact-slab");
    return spec;
}

}
