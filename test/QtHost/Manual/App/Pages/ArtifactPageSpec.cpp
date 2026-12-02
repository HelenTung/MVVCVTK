#include "PageSpecBuilder.h"
#include "Support/ArtifactCorrectionDialog.h"
#include <QJsonArray>
#include <QJsonObject>
#include <utility>
#include <vector>

namespace Manual {
using namespace PageSpec;
ProtoPageSpec BuildArtifactPageSpec()
{
    // 摘要卡工厂/页面钩子必须在 PrototypePage 构建前注册；幂等。
    EnsureArtifactDialogRegistered();
    ProtoPageSpec spec;
    spec.id = "artifact";
    spec.title = "校正";
    // Stage-15.4：右栏只保留 VGMAX 摘要卡；完整参数在非模态“校正”窗口中调整。
    // 摘要卡由 ArtifactCorrectionDialog.cpp 注册的自定义字段工厂构建，状态/方法/数据
    // 与 canonical 字段共享同一份页面投影（不新增业务状态）。
    auto& summary = AddGroup(spec.groups, "");
    AddField(summary, "artifact-summary", "", "vgmaxArtifactSummary");
    // canonical 候选状态标签仍由 UpdateFooterState 写入；分组不占版面，摘要卡读取同一文本。
    auto& candidate = AddGroup(spec.groups, "校正候选");
    candidate.hidden = true;
    // 图册的“无候选”是普通文本行，不是加粗小标题。
    AddField(candidate, "artifact-candidates", "无候选", "label");
    // 以下长表单分组整组隐藏：控件仍按真实构建路径存在，可被 RevealField/测试钩子
    // 读写成，并继续参与 Collect（alwaysSubmit），右栏不再默认裸露。
    auto& input = AddGroup(spec.groups, "输入");
    input.hidden = true;
    AddField(input, "artifact-source-label", "灰度数据", "label");
    auto& sourceField = AddField(input, "artifact-source", "", "reference");
    sourceField.placeholder = QStringLiteral("未选择");
    sourceField.kinds = "data";
    auto& operation = AddGroup(spec.groups, "校正操作");
    operation.hidden = true;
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
    ring.hidden = true;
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
    // 扩散参数：参考 schema 的完整四项；仅在扩散/组合模式下参与提交。
    auto& diffusionGroup = AddGroup(spec.groups, "扩散参数",
        WhenAny("artifact-methods", {"diffusion", "smooth"}));
    diffusionGroup.hidden = true;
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
    // 隐藏的 canonical 控件仍必须参与 Collect：弹窗/旧探针写入的值不能因行不可见被丢弃。
    for (const auto& id : {QStringLiteral("artifact-source"),
             QStringLiteral("artifact-processing"), QStringLiteral("artifact-protection"),
             QStringLiteral("artifact-quality"), QStringLiteral("artifact-axis"),
             QStringLiteral("artifact-index"), QStringLiteral("artifact-index-v"),
             QStringLiteral("artifact-iterations"),
             QStringLiteral("artifact-diffusion-threshold"), QStringLiteral("artifact-factor"),
             QStringLiteral("artifact-slab")}) {
        if (auto* field = FindField(groups, id)) field->alwaysSubmit = true;
    }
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
