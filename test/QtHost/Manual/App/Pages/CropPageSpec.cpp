#include "PageSpecBuilder.h"
#include <QJsonArray>
#include <QJsonObject>
#include <utility>
#include <vector>

namespace Manual {
using namespace PageSpec;
ProtoPageSpec BuildCropPageSpec()
{
    ProtoPageSpec spec;
    spec.id = "crop";
    spec.title = "裁切";
    auto& scopeGroup = AddGroup(spec.groups, "裁切范围");
    AddField(scopeGroup, "crop-input", "", "crop-input-volume");
    // 裁切预览可能把三维体内容压到透明；提供显式恢复入口，避免用户只能切页找回。
    // Stage-15.4 Lane B：页面装饰（RoiToolsDialog.cpp 的裁切 PageBuiltHook）把该按钮
    // 移入输入卡右上角紧凑工具区；规范字段、objectName 与恢复动作保持不变。
    auto& restoreVolume = AddField(scopeGroup, "crop-restore-volume", "恢复三维体显示", "button");
    restoreVolume.bindKind = "cropRestoreVolume";
    restoreVolume.alignLeft = true;
    auto& keep = AddField(scopeGroup, "crop-keep", "", "modes", "KeepInside");
    Options(keep, {{"KeepInside", "保留内部"}, {"RemoveInside", "保留外部"}});
    keep.columns = 2;
    // batch-09 73：保留方式是两格分段按钮，始终有且只有一个选中。
    keep.fixedColumns = true;
    auto& shape = AddField(scopeGroup, "crop-shape", "", "modes", "Box");
    Options(shape, {{"Box", "盒形"}, {"Plane", "平面"}, {"Sphere", "球形"}, {"Cylinder", "圆柱"}});
    shape.columns = 4;
    shape.fixedColumns = true;
    // 盒形：位置/尺寸/角度 3×3 输入表。表格编辑三个规范字段，
    // crop-size / crop-angles 只作为隐藏存储，crop-center 在非盒形时作为普通向量显示。
    auto& boxGroup = AddGroup(spec.groups, {}, WhenIs("crop-shape", "Box"));
    // X/Y/Z 轴标签语义色来自 ThemeTokens 的 axisX/axisY/axisZ（基座设 axisLabel 属性）；
    // Lane B 只在此之外补 2px 轴色条，不硬编码颜色、不改变 linkedFields/提交链。
    auto& grid = AddField(boxGroup, "crop-grid", "", "crop-grid");
    grid.linkedFields = QStringList{"crop-center", "crop-size", "crop-angles"};
    auto& boxSize = AddField(boxGroup, "crop-size", "尺寸 / mm", "vector", "", {"80", "100", "60"});
    boxSize.axisLabels = QStringList{"X", "Y", "Z"};
    boxSize.hidden = true;
    auto& boxAngles = AddField(boxGroup, "crop-angles", "角度 / °", "vector", "", {"0", "0", "0"});
    boxAngles.axisLabels = QStringList{"X", "Y", "Z"};
    boxAngles.hidden = true;
    // 精确参数：盒形由 3×3 表提供位置；其余形状按原型只显示有意义的字段。
    // 平面 = 位置 + 法向；球形 = 中心 + 半径；圆柱 = 中心 + 半径/高度 + 轴向。
    // “旋转角”仅在盒形出现，不为平面/圆柱伪造绕自身轴旋转的自由度。
    // 与既有裁切取证脚本的 SetGroupExpanded("精确参数") 保持同名。
    auto& exact = AddGroup(spec.groups, "精确参数");
    auto& center = AddField(exact, "crop-center", "位置 / mm", "vector", "", {"0", "0", "0"});
    center.axisLabels = QStringList{"X", "Y", "Z"};
    center.when = WhenAny("crop-shape", {"Plane", "Sphere", "Cylinder"});
    auto& normal = AddField(exact, "crop-normal", "法向", "vector", "", {"0", "0", "1"});
    normal.axisLabels = QStringList{"X", "Y", "Z"};
    normal.when = WhenIs("crop-shape", "Plane");
    auto& radius = AddField(exact, "crop-radius", "半径 / mm", "text", "30");
    radius.when = WhenAny("crop-shape", {"Sphere", "Cylinder"});
    radius.row = "crop-cylinder-shape-row";
    auto& height = AddField(exact, "crop-height", "高度 / mm", "text", "80");
    height.when = WhenIs("crop-shape", "Cylinder");
    height.row = "crop-cylinder-shape-row";
    // 76 的第三格“旋转角”只做只读占位：轴向已完整定义圆柱，绕自身轴旋转不改变几何，
    // 不提供会误导用户的独立输入；矩阵第三列直接取归一化轴向，无需 Euler 转换。
    auto& rotation = AddField(exact, "crop-rotation", "旋转角 / °", "static", "—");
    rotation.when = WhenAny("crop-shape", {"Plane", "Cylinder"});
    rotation.row = "crop-cylinder-shape-row";
    auto& axis = AddField(exact, "crop-axis", "轴向", "vector", "", {"0", "0", "1"});
    axis.axisLabels = QStringList{"X", "Y", "Z"};
    axis.when = WhenIs("crop-shape", "Cylinder");
    // 显式 ROI 约束：BuildResult 携带 inputRoi 时从文档 Root 按该 ROI 构建，
    // 不消费上面的精确裁切历史（CropBuildRequest::inputRoi 显式采用公共 ROI）。
    // 73b 以只读引用呈现；树端“用作裁切范围”仍是同一入口。
    auto& regionGroup = AddGroup(spec.groups, "ROI 约束", {}, true);
    // Stage-15.4 Lane B：ROI 约束是低频次级入口，默认折叠并缩进，
    // 与盒形参数的主层级拉开层次；crop-region 字段与折叠开关契约不变。
    regionGroup.indent = true;
    auto& region = AddField(regionGroup, "crop-region", "裁切范围 ROI", "reference");
    region.placeholder = QStringLiteral("未选择");
    region.kinds = "roi";
    region.trailingButton = "从场景选取";
    region.trailingAction = "pickReference";
    region.trailingConstant = "crop-region";
    region.readOnly = true;
    region.inlineLabel = true;
    // 预览/结果批次卡与属性框已按用户要求移除：批次/节点操作由场景树承担，
    // 属性在场景树节点预览中显示；内部 source/BuildResult 绑定保持不变。
    auto& groups = spec.groups;
    Bind(groups, "crop-keep", "Start|AppendExact", "removalMode", "string");
    Bind(groups, "crop-shape", "Start|AppendExact", "shape", "string");
    // 精确参数按 AppendExact 契约组合：位置/尺寸/角度在页内合成 4×4 矩阵，
    // 平面/圆柱的轴由法向/轴向给出；半径与高度必须是有限正数。
    Bind(groups, "crop-center", "AppendExact", "center", "numbers3");
    Bind(groups, "crop-radius", "AppendExact", "radius", "positive");
    Bind(groups, "crop-height", "AppendExact", "height", "positive");
    Bind(groups, "crop-region", "BuildResult", "inputRoi", "string");
    // batch-09 73：底部固定“确认 / 取消”；预览由保留方式/形状选择自动触发。
    auto& confirm = AddFooter(spec.footer, "crop-confirm", "确认", true, "crop-draft-row");
    confirm.tooltip = "确认当前裁切预览并生成结果。";
    auto& cancel = AddFooter(spec.footer, "crop-cancel", "取消", false, "crop-draft-row");
    cancel.tooltip = "取消当前未确认的裁切预览。";
    // 结果发布后把当前裁切结果保存为 ROI；入口此前只在后端存在，页面上不可见。
    auto& saveRoi = AddFooter(spec.footer, "crop-save-roi", "保存为 ROI", false, "crop-draft-row");
    saveRoi.tooltip = "把确认后的裁切结果保存为 ROI。";
    return spec;
}

}
