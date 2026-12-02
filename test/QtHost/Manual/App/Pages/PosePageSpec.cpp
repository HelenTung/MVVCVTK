#include "PageSpecBuilder.h"
#include "Support/ModelPoseDialog.h"
#include <QJsonArray>
#include <QJsonObject>
#include <utility>
#include <vector>

namespace Manual {
using namespace PageSpec;
ProtoPageSpec BuildPosePageSpec()
{
    // 摘要卡工厂/页面钩子必须在 PrototypePage 构建前注册；幂等。
    EnsurePoseDialogRegistered();
    ProtoPageSpec spec;
    spec.id = "pose";
    spec.title = "模型姿态";
    // Stage-15.4：右栏只保留 VGMAX 摘要卡；平移/旋转/矩阵在非模态“模型姿态”窗口中操作。
    // 正文保持可用（提交/取消后由页面摘要定时器恢复），摘要入口不能因编辑态结束而变灰。
    spec.bodyEnabled = true;
    auto& summary = AddGroup(spec.groups, "");
    AddField(summary, "pose-summary", "", "vgmaxPoseSummary");
    // 以下 canonical 分组整组隐藏：控件保留、可编程读写并参与 Collect（alwaysSubmit）。
    auto& group = AddGroup(spec.groups, "姿态操作");
    group.hidden = true;
    auto& mode = AddField(group, "pose-mode", "", "modes", "translate");
    Options(mode, {{"translate", "平移"}, {"rotate", "旋转"}});
    mode.columns = 2;
    // 图册在模式行下方有“操作轴”分组标题（pose-default 与 pose-matrices 均可见）。
    auto& axisTitle = AddField(group, "pose-axis-title", "操作轴", "label");
    axisTitle.when = WhenIs("pose-mode", "rotate");
    auto& axis = AddField(group, "pose-axis", "", "modes", "0");
    Options(axis, {{"0", "X轴"}, {"1", "Y轴"}, {"2", "Z轴"}});
    axis.columns = 3;
    axis.when = WhenIs("pose-mode", "rotate");
    // 图册在滑杆上方按模式显示“世界坐标位移分量”或“旋转角度”。
    auto& translateTitle = AddField(group, "pose-translate-title", "世界坐标位移分量", "label");
    translateTitle.when = WhenIs("pose-mode", "translate");
    // 平移按世界坐标 X/Y/Z 三个分量输入：4×4 姿态入口支持任意平移向量。
    auto& translation = AddField(group, "pose-translation", "", "vector", "", {"0", "0", "0"});
    translation.axisLabels = QStringList{"X", "Y", "Z"};
    translation.when = WhenIs("pose-mode", "translate");
    auto& rotateTitle = AddField(group, "pose-rotate-title", "旋转角度", "label");
    rotateTitle.when = WhenIs("pose-mode", "rotate");
    // 参考实现的滑杆与数值框同排：旋转按角度。
    auto& scalar = AddField(group, "pose-scalar", "", "range", "0");
    scalar.minimum = -180;
    scalar.maximum = 180;
    scalar.text = "0";
    scalar.when = WhenIs("pose-mode", "rotate");
    auto& centerGroup = AddGroup(spec.groups, "旋转中心 · 世界坐标", WhenIs("pose-mode", "rotate"));
    centerGroup.hidden = true;
    auto& center = AddField(centerGroup, "pose-center", "", "vector", "", {"0", "0", "0"});
    center.axisLabels = QStringList{"X", "Y", "Z"};
    auto& advanced = AddGroup(spec.groups, "变换矩阵", {}, true);
    advanced.hidden = true;
    AddField(advanced, "pose-target-label", "目标姿态矩阵", "label");
    auto& poseTarget = AddField(advanced, "pose-target-matrix", "", "matrix", "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    poseTarget.matrixCount = 16;
    AddField(advanced, "pose-delta-label", "本次变换矩阵", "label");
    auto& poseDelta = AddField(advanced, "pose-delta-matrix", "", "matrix", "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    poseDelta.matrixCount = 16;
    auto& groups = spec.groups;
    Bind(groups, "pose-scalar", "Rotate", "angleDeg", "poseScalar");
    Range(groups, "pose-scalar", -180, 180, 0.1);
    if (auto* field = FindField(groups, "pose-axis")) {
        field->bindAction = "Rotate";
        field->bindPath = "worldAxis";
        field->bindKind = "axis";
    }
    Bind(groups, "pose-center", "Rotate", "worldCenter", "numbers3");
    // 平移与旋转都在页面内合成为目标姿态；模式只决定输入方式，确认时统一按 4×4 矩阵提交。
    if (auto* field = FindField(groups, "pose-mode")) field->bindKind = "localPoseMode";
    // 姿态通过 4×4 绝对 modelToWorld 提交（ModelRotationAction::SetMatrix）；两份矩阵只读显示，
    // 目标矩阵即在身份/当前姿态上合成后的提交值。
    Disable(groups, "pose-target-matrix",
        "确认时提交的目标姿态（只读）。");
    Disable(groups, "pose-delta-matrix",
        "本次位移与旋转的合成结果（只读）。");
    // 隐藏的 canonical 控件仍必须参与 Collect：旧探针/弹窗写入值不能因行不可见被丢弃。
    for (const auto& id : {QStringLiteral("pose-mode"), QStringLiteral("pose-axis"),
             QStringLiteral("pose-translation"), QStringLiteral("pose-scalar"),
             QStringLiteral("pose-center"), QStringLiteral("pose-target-matrix"),
             QStringLiteral("pose-delta-matrix")}) {
        if (auto* field = FindField(groups, id)) field->alwaysSubmit = true;
    }
    auto& begin = AddFooter(spec.footer, "pose-begin", "编辑", true, "pose-row");
    begin.action = "SetEnabled";
    begin.business = false;
    begin.extra = QJsonObject{{"isEnabled", true}};
    auto& confirm = AddFooter(spec.footer, "pose-confirm", "确认", true, "pose-row");
    confirm.action = "SetMatrix";
    confirm.business = false;
    confirm.hidden = true;
    auto& cancel = AddFooter(spec.footer, "pose-cancel", "取消", false, "pose-row");
    cancel.action = "Cancel";
    cancel.business = false;
    cancel.hidden = true;
    auto& undo = AddFooter(spec.footer, "pose-undo", "撤销", false, "pose-row");
    undo.action = "Undo";
    undo.business = false;
    undo.disabledReason = "当前没有可撤销的姿态调整。";
    return spec;
}

}
