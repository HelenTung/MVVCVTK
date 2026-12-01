// 测试用途：按图册逐页重建原型参数页，并接到既有 ModulePanel 动作；字段结构以图册可见形态为准。
#include "PrototypePages.h"
#include "Pages/PageSpecBuilder.h"
#include <QJsonArray>
#include <QJsonObject>
#include <utility>
#include <vector>
namespace Manual {
namespace {
using namespace PageSpec;

ProtoPageSpec BuildDisplaySpec()
{
    ProtoPageSpec spec;
    spec.id = "display";
    spec.title = "显示";
    spec.hasFooter = false;
    auto& view = AddGroup(spec.groups, {});
    AddField(view, "show-3d", "三维显示", "check", "true");
    auto& mode = AddField(view, "display-mode", "", "modes", "IsoSurface");
    Options(mode, {{"IsoSurface", "等值面"}, {"Volume", "体渲染"}});
    mode.columns = 2;
    AddField(view, "display-quality-label", "等值面质量", "label");
    auto& quality = AddField(view, "display-quality", "", "modes", "High");
    Options(quality, {{"Auto", "自动"}, {"Low", "低"}, {"High", "高"}, {"XHigh", "超高"}, {"Ultra", "Ultra"}});
    quality.columns = 5;
    AddField(view, "display-volume-quality-label", "体渲染质量", "label");
    auto& volumeQuality = AddField(view, "display-volume-quality", "", "modes", "High");
    Options(volumeQuality, {{"Auto", "自动"}, {"Low", "低"}, {"High", "高"}, {"XHigh", "超高"}, {"Ultra", "Ultra"}});
    volumeQuality.columns = 5;
    // 3D 与 2D 是显示页的同级分组，不再套“切片”外壳；切片显隐放进 2D 组。
    auto& group3d = AddGroup(spec.groups, "3D");
    auto& opacityLabel = AddField(group3d, "display-opacity-label", "不透明度", "label");
    auto& opacity = AddField(group3d, "display-opacity", "", "range", "1");
    opacity.minimum = 0;
    opacity.maximum = 1;
    auto& planes = AddField(group3d, "display-planes", "三维参考平面", "check", "false");
    auto& axes3d = AddField(group3d, "display-axes", "显示三维坐标轴", "check", "false");
    auto& fit = AddField(group3d, "display-fit", "适配三维视图", "button");
    fit.alignLeft = true;

    auto& group2d = AddGroup(spec.groups, "2D");
    AddField(group2d, "display-slices", "显示切片", "check", "true");
    auto& sliceAxes = AddField(group2d, "display-slice-axes", "显示切片坐标轴", "check", "false");
    // 窗宽/窗位与 3D 不透明度同版式：滑杆在左、数值框在右，一项一行。
    AddField(group2d, "display-gray-slices", "切片灰度", "heading");
    auto& ww = AddField(group2d, "display-ww", "窗宽 WW", "range", "");
    ww.rangeMode = "width";
    auto& wc = AddField(group2d, "display-wc", "窗位 WC", "range", "");
    wc.rangeMode = "center";
    auto& autoWindow = AddField(group2d, "display-auto-window", "自动窗宽窗位", "button");
    autoWindow.alignLeft = true;
    // 梯度不透明度不在这里单独成组：它是梯度幅值曲线，不是灰度 opacityNodes；
    // 入口收敛到“体渲染节点”编辑窗口的“梯度不透明度”分组，沿既有 Set.gradient*。
    auto& gray = AddGroup(spec.groups, "灰度");
    auto& isoLabel = AddField(gray, "display-iso-label", "三维等值面 ISO", "label");
    auto& iso = AddField(gray, "display-iso", "", "range", "");
    // ISO 的控件域与初值在运行时取自当前输入数据的灰度范围；无数据时留空并禁用。
    iso.rangeMode = "value";
    iso.sliderCaption = "范围外";
    // 自动 ISO：把 ISO 恢复为后端按当前数据推导的默认值（无可靠估计时后端保持回退口径）。
    auto& autoIso = AddField(gray, "display-auto-iso", "自动 ISO", "button");
    autoIso.alignLeft = true;
    // 显示图层：2D 灰度/轮廓与 3D 体/表面各自独立，可组合成只看轮廓或只看灰度。
    auto& layers = AddGroup(spec.groups, "显示图层");
    AddField(layers, "layer-gray", "切片灰度图像", "check", "true");
    AddField(layers, "layer-surface-slice", "切片表面截线", "check", "true");
    AddField(layers, "layer-content", "三维体 / 等值面", "check", "true");
    AddField(layers, "layer-surface-3d", "三维表面网格", "check", "true");
    auto& position = AddGroup(spec.groups, "切片位置");
    const QStringList axes{"x", "y", "z"};
    for (int index = 0; index < axes.size(); ++index) {
        auto& slice = AddField(position, "display-slice-" + axes[index],
            axes[index].toUpper() + " / mm", "slice");
        // 层数、间距、原点、方向余弦在运行时取自当前输入数据；无数据时留空并禁用。
        slice.axisIndex = index;
        slice.text.clear();
        slice.auxLabel = QString("IJK")[index] + " 层";
        slice.auxText.clear();
        slice.auxSuffix.clear();
    }
    auto& crosshair = AddField(position, "display-crosshair", "显示十字线", "check", "true");
    crosshair.row = "display-crosshair-row";
    auto& reset = AddField(position, "display-reset", "重置", "button");
    reset.row = "display-crosshair-row";
    auto& groups = spec.groups;
    if (auto* field = FindField(groups, "show-3d")) {
        field->bindKind = "viewVisible";
        field->bindConstant = "primary-3d";
    }
    Bind(groups, "display-mode", "Set", "mode", "string");
    if (auto* field = FindField(groups, "display-mode")) { field->applyOnChange = true; field->bindKind = "viewMode"; }
    Bind(groups, "display-quality", "Set", "qualityIso", "string");
    if (auto* field = FindField(groups, "display-quality")) { field->applyOnChange = true; field->bindKind = "viewQuality"; }
    Bind(groups, "display-volume-quality", "Set", "qualityVolume", "string");
    if (auto* field = FindField(groups, "display-volume-quality")) { field->applyOnChange = true; field->bindKind = "viewQuality"; }
    // 显示模式/质量挡位来自 Host 视图状态（整数枚举），刷新时由 HostFieldSync 回填控件。
    Sync(groups, "display-mode", "view:primary-3d:viewMode");
    Sync(groups, "display-quality", "view:primary-3d:isoQuality");
    Sync(groups, "display-volume-quality", "view:primary-3d:volumeQuality");
    // 2D“显示切片”只控制切片视窗内的灰度图像，不再切换三视图/仅三维布局；
    // 与“切片灰度图像”共用 Host VisFlags::GrayImage 状态，两控件互相镜像。
    if (auto* field = FindField(groups, "display-slices")) field->bindKind = "grayImageVisible";
    Bind(groups, "display-opacity", "Set", "opacity", "number");
    if (auto* field = FindField(groups, "display-opacity")) { field->applyOnChange = true; field->bindKind = "viewOpacity"; }
    Range(groups, "display-opacity", 0, 1, 0.001);
    if (auto* field = FindField(groups, "display-planes")) Bind(*field, "Visibility", "planes", "boolAction");
    if (auto* field = FindField(groups, "display-axes")) { Bind(*field, "Set", "axes", "viewAxes"); field->applyOnChange = false; }
    if (auto* field = FindField(groups, "display-fit")) field->bindAction = "Reset";
    Bind(groups, "display-iso", "Set", "iso", "number");
    if (auto* field = FindField(groups, "display-iso")) { field->applyOnChange = true; field->bindKind = "viewIso"; }
    // 自动 ISO 只发 Host 的 isoAuto 请求；读回仍走统一映射 applied:iso。
    if (auto* field = FindField(groups, "display-auto-iso")) field->bindKind = "autoIso";
    // 参考实现的窗宽/窗位并排两列、各带滑杆，二者同属 View 的 windowLevel=[窗宽, 窗位]。
    Bind(groups, "display-ww", "Set", "windowLevel.0", "number");
    if (auto* field = FindField(groups, "display-ww")) { field->applyOnChange = true; field->bindKind = "viewWindow"; }
    Bind(groups, "display-wc", "Set", "windowLevel.1", "number");
    if (auto* field = FindField(groups, "display-wc")) { field->applyOnChange = true; field->bindKind = "viewWindow"; }
    if (auto* field = FindField(groups, "display-auto-window")) field->bindKind = "autoWindow";
    if (auto* field = FindField(groups, "layer-gray")) field->bindKind = "grayImageVisible";
    if (auto* field = FindField(groups, "layer-surface-slice")) field->bindKind = "surfaceSliceVisible";
    if (auto* field = FindField(groups, "layer-content")) field->bindKind = "contentVisible";
    if (auto* field = FindField(groups, "layer-surface-3d")) field->bindKind = "surface3DVisible";
    for (int index = 0; index < axes.size(); ++index) {
        Bind(groups, "display-slice-" + axes[index], "Cursor",
            "world." + QString::number(index), "number");
        if (auto* field = FindField(groups, "display-slice-" + axes[index])) {
            // 世界位置由层号 × 间距 × 方向余弦 + 原点换算，随当前数据刷新。
            field->bindKind = "sliceCursor";
            field->applyOnChange = true;
        }
    }
    if (auto* field = FindField(groups, "display-crosshair")) Bind(*field, "Visibility", "crosshair", "boolAction");
    // 切片坐标轴按三个切片视图分别下发 Set.isAxesVisible，与三维方向轴互不共享状态。
    if (auto* field = FindField(groups, "display-slice-axes")) field->bindKind = "sliceAxes";
    if (auto* field = FindField(groups, "display-reset")) {
        field->bindAction = "Cursor";
        field->bindKind = "resetCursor";
    }
    // 统一联动示例映射：显示页字段的已应用值从 Host 读回。
    // 执行者15 可在此继续补全本页条目（ISO/WW/WC/切片/不透明度/传递函数）。
    for (int index = 0; index < axes.size(); ++index)
        Sync(groups, "display-slice-" + axes[index],
            "view:current:cursorWorld." + QString::number(index));
    Sync(groups, "display-iso", "applied:iso");
    // 窗宽窗位是切片视图的灰度映射；三个切片视图提交同一值，读回取其一即可。
    Sync(groups, "display-ww", "applied:window.0");
    Sync(groups, "display-wc", "applied:window.1");
    Sync(groups, "display-opacity", "view:current:material.opacity");
    return spec;
}

ProtoPageSpec BuildPoseSpec()
{
    ProtoPageSpec spec;
    spec.id = "pose";
    spec.title = "模型姿态";
    spec.bodyEnabled = false;
    auto& group = AddGroup(spec.groups, {});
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
    auto& center = AddField(centerGroup, "pose-center", "", "vector", "", {"0", "0", "0"});
    center.axisLabels = QStringList{"X", "Y", "Z"};
    auto& advanced = AddGroup(spec.groups, "变换矩阵", {}, true);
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

ProtoPageSpec BuildArtifactSpec()
{
    ProtoPageSpec spec;
    spec.id = "artifact";
    spec.title = "校正";
    auto& candidate = AddGroup(spec.groups, {});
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
    auto& ring = AddGroup(spec.groups, {});
    ring.when = WhenAny("artifact-methods", {"ring", "smooth"});
    AddField(ring, "artifact-axis-title", "网格轴", "label");
    auto& axis = AddField(ring, "artifact-axis", "", "modes", "2");
    Options(axis, {{"0", "X"}, {"1", "Y"}, {"2", "Z"}});
    axis.columns = 3;
    auto& indexU = AddField(ring, "artifact-index", "环中心 U / 体素索引", "text");
    indexU.row = "artifact-center-row";
    indexU.placeholder = "未指定";
    auto& indexV = AddField(ring, "artifact-index-v", "环中心 V / 体素索引", "text");
    indexV.row = "artifact-center-row";
    indexV.placeholder = "未指定";
    // 扩散参数：参考 schema 的完整四项；仅在扩散/组合模式下可见。
    auto& diffusionGroup = AddGroup(spec.groups, "扩散参数", WhenAny("artifact-methods", {"diffusion", "smooth"}));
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
    auto& discard = AddFooter(spec.footer, "artifact-discard", "丢弃校正候选", false);
    discard.action = "Discard";
    discard.business = false;
    // 整数类控件：体素索引、迭代次数、分块深度不带小数。
    IntegerValue(groups, "artifact-index");
    IntegerValue(groups, "artifact-index-v");
    IntegerValue(groups, "artifact-iterations");
    IntegerValue(groups, "artifact-slab");
    return spec;
}

ProtoPageSpec BuildCropSpec()
{
    ProtoPageSpec spec;
    spec.id = "crop";
    spec.title = "裁切";
    auto& scopeGroup = AddGroup(spec.groups, "裁切范围");
    AddField(scopeGroup, "crop-input", "", "crop-input-volume");
    // 裁切预览可能把三维体内容压到透明；提供显式恢复入口，避免用户只能切页找回。
    auto& restoreVolume = AddField(scopeGroup, "crop-restore-volume", "恢复三维体显示", "button");
    restoreVolume.bindKind = "cropRestoreVolume";
    restoreVolume.alignLeft = true;
    auto& keep = AddField(scopeGroup, "crop-keep", "", "modes", "KeepInside");
    Options(keep, {{"KeepInside", "保留内部"}, {"RemoveInside", "保留外部"}});
    keep.columns = 2;
    // batch-09 73：保留方式是两格分段按钮，始终有且只有一个选中。
    keep.checkMark = true;
    keep.fixedColumns = true;
    auto& shape = AddField(scopeGroup, "crop-shape", "", "modes", "Box");
    Options(shape, {{"Box", "盒形"}, {"Plane", "平面"}, {"Sphere", "球形"}, {"Cylinder", "圆柱"}});
    shape.columns = 4;
    shape.fixedColumns = true;
    shape.checkMark = true;
    // 盒形：位置/尺寸/角度 3×3 输入表。表格编辑三个规范字段，
    // crop-size / crop-angles 只作为隐藏存储，crop-center 在非盒形时作为普通向量显示。
    auto& boxGroup = AddGroup(spec.groups, {}, WhenIs("crop-shape", "Box"));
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
    auto& exact = AddGroup(spec.groups, {});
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
    auto& regionGroup = AddGroup(spec.groups, {});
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

ProtoPageSpec BuildResultsSpec()
{
    ProtoPageSpec spec;
    spec.id = "results";
    spec.title = "报告";
    auto& content = AddGroup(spec.groups, "报告内容");
    auto& results = AddField(content, "right-show-results", "查看结果", "combo", "");
    Options(results, {{"", "（未选择结果）"}});
    auto& includes = AddGroup(spec.groups, "包含内容");
    AddField(includes, "report-include-results", "结果明细表", "check", "true");
    AddField(includes, "report-include-parameters", "计算与显示设置", "check", "true");
    AddField(includes, "report-include-view", "数据来源", "check", "true");
    auto& exportGroup = AddGroup(spec.groups, "文件导出");
    auto& format = AddField(exportGroup, "report-format", "格式", "combo", "html");
    Options(format, {{"html", "HTML报告"}, {"csv", "CSV"}});
    AddField(exportGroup, "report-name", "文件名", "text", "报告.html");
    // 图册把主按钮紧跟“文件名”内联在分组内，其下留空，不固定在 dock 底部。
    auto& exportButton = AddField(exportGroup, "report-export", "导出报告", "button");
    exportButton.primary = true;
    exportButton.block = true;
    // 导出由宿主用当前选中结果生成 HTML；按钮可用性随选择与文件名更新。
    exportButton.bindKind = "hostReport";
    return spec;
}

}
QStringList GetPrototypePageIds()
{
    return {"import", "display", "pose", "artifact", "roi", "crop", "surface", "part",
        "alignment", "wall", "gap", "results"};
}
QString GetPrototypePageTitle(const QString& pageId)
{
    static const QHash<QString, QString> titles{
        {"import", "数据导入"}, {"display", "显示"}, {"pose", "模型姿态"}, {"artifact", "校正"},
        {"roi", "ROI"}, {"crop", "裁切"}, {"surface", "表面测定"}, {"part", "零件分割"},
        {"alignment", "测量"}, {"wall", "壁厚"}, {"gap", "孔隙"}, {"results", "报告"}};
    return titles.value(pageId);
}
PrototypePage* BuildPrototypePage(const QString& pageId, ModulePanel* panel, QWidget* parent)
{
    ProtoPageSpec spec;
    if (pageId == "import") spec = BuildImportPageSpec();
    else if (pageId == "display") spec = BuildDisplaySpec();
    else if (pageId == "pose") spec = BuildPoseSpec();
    else if (pageId == "artifact") spec = BuildArtifactSpec();
    else if (pageId == "roi") spec = BuildRoiPageSpec();
    else if (pageId == "crop") spec = BuildCropSpec();
    else if (pageId == "surface") spec = BuildSurfacePageSpec();
    else if (pageId == "part") spec = BuildPartPageSpec();
    else if (pageId == "alignment") spec = BuildAlignmentPageSpec();
    else if (pageId == "wall") spec = BuildWallPageSpec();
    else if (pageId == "gap") spec = BuildGapPageSpec();
    else if (pageId == "results") spec = BuildResultsSpec();
    else return nullptr;
    return new PrototypePage(panel, std::move(spec), parent);
}
}
