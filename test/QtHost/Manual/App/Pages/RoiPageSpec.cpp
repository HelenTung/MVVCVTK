#include "PageSpecBuilder.h"
#include <QJsonArray>
#include <QJsonObject>
#include <array>
#include <utility>
#include <vector>

namespace Manual {
using namespace PageSpec;

ProtoPageSpec BuildRoiPageSpec()
{
    ProtoPageSpec spec;
    spec.id = "roi";
    spec.title = "ROI";
    // 三档模式：只决定显示哪一档的字段；具体可见性由 PrototypePage 按档位过滤。
    auto& tierGroup = AddGroup(spec.groups, {});
    auto& tier = AddField(tierGroup, "roi-tier", "", "modes", "basic");
    Options(tier, {{"basic", "基础"}, {"intermediate", "进阶"}, {"expert", "高级"}});
    tier.columns = 3;
    // 原型三档是互斥小方框（radio 外观），默认基础；不是蓝色分段按钮。
    tier.checkStyle = true;
    tier.fixedColumns = true;
    // 顶部“当前选中：ROIxx”条已按用户要求移除；选择集合由唯一场景树表达。
    // 三档互斥分段：始终有且只有一个档位，默认基础；切档即切换下方创建模式列表。
    auto& modeGroup = AddGroup(spec.groups, {});
    auto& shape = AddField(modeGroup, "roi-shape", "", "modes", "Box");
    Options(shape, {{"Box", "立方体"}, {"RoundedRectangle", "圆角矩形"}, {"Cone", "圆锥"},
        {"Sphere", "球"}, {"Cylinder", "圆柱"}, {"Ellipsoid", "椭球"},
        {"HalfSpace", "半空间"}, {"EllipticCylinder", "椭圆柱"}, {"Contour", "轮廓"},
        {"ProjectedContour", "投影轮廓"}, {"Brush", "笔刷"}, {"MaskReference", "掩膜引用"}});
    shape.columns = 3;
    auto& taskGroup = AddGroup(spec.groups, {});
    auto& task = AddField(taskGroup, "roi-task", "", "modes", "create");
    Options(task, {{"create", "新建"}, {"edit", "编辑"}, {"operation", "运算"}, {"display", "显示"}});
    task.columns = 4;
    // 任务/编辑目标是内部状态，不再占页面；树的选中/编辑动作驱动它们。
    task.hidden = true;
    // 视图编辑工具：复用模块已有的 BeginDrawing 动作；控制点改为选中 ROI 后自动进入。
    auto& toolGroup = AddGroup(spec.groups, {});
    auto& tool = AddField(toolGroup, "roi-tool", "", "modes", "None");
    Options(tool, {{"None", "选择"}, {"DrawRectangle2D", "矩形"},
        {"DrawCircle2D", "圆"}, {"DrawEllipse2D", "椭圆"}, {"DrawContour2D", "二维轮廓"},
        {"DrawBrush2D", "二维笔刷"}, {"DrawContour3D", "三维轮廓"}, {"DrawBrush3D", "三维笔刷"},
        {"PickSeed", "种子"}});
    tool.columns = 4;
    // 工具组可取消：取消后回到中性态“选择”，不自动回退上一工具。
    tool.cancellable = true;
    tool.emptyValue = "None";
    auto& brushRadius = AddField(toolGroup, "roi-brush-radius", "笔刷半径 / mm", "text", "1.0");
    brushRadius.when = WhenAny("roi-tool", {"DrawBrush2D", "DrawBrush3D"});
    auto& brushErase = AddField(toolGroup, "roi-brush-erase", "笔刷擦除（扣除）", "check", "false");
    brushErase.when = WhenAny("roi-tool", {"DrawBrush2D", "DrawBrush3D"});
    // 通用组合方式：新建/编辑草稿与运算提交共用，默认替换。
    auto& combineGroup = AddGroup(spec.groups, {}, WhenAny("roi-task", {"create", "edit", "operation"}));
    auto& selectionMode = AddField(combineGroup, "roi-selection-mode", "", "modes", "Replace");
    Options(selectionMode, {{"Replace", "替换"}, {"Add", "并入"}, {"Subtract", "扣除"}, {"Intersect", "相交"}});
    selectionMode.columns = 4;
    selectionMode.fixedColumns = true;
    // 名称/描述/归档由树端属性与 SetMetadata 管理；页面只保留内部字段供草稿提交。
    auto& identityGroup = AddGroup(spec.groups, {});
    auto& roiName = AddField(identityGroup, "roi-name", "名称", "text", "区域");
    roiName.hidden = true;
    auto& metaGroup = AddGroup(spec.groups, {});
    auto& roiDescription = AddField(metaGroup, "roi-description", "描述", "text");
    roiDescription.hidden = true;
    auto& roiArchived = AddField(metaGroup, "roi-archived", "归档", "check", "false");
    roiArchived.when = WhenAny("roi-task", {"edit"});
    roiArchived.hidden = true;
    // 几何参数只在“形状创建（选择）/控制点编辑”状态下显示：灰度选区/生长/自适应/裂纹
    // 有自己的参数块；激活绘制工具（笔刷/轮廓/矩形/圆/椭圆/种子）时也不再显示无关的
    // 残留形状参数，避免遮挡工具自己的参数（如 笔刷半径 / mm）。
    auto& world = AddGroup(spec.groups, {}, QJsonObject{{"roi-family", QString()},
        {"roi-tool", QJsonArray{QString(), QStringLiteral("None"), QStringLiteral("EditControlPoint")}}});
    // 形状主列表已移到档位下方；这里只保留当前形状的参数。
    // 中心只在后端实际读取 centerMM 的形状显示；圆角矩形/轮廓/投影轮廓/掩膜由
    // 各自的平面矩阵或掩膜定义，不消费中心。
    const auto centerWhen = WhenAny("roi-shape", {"Box", "Sphere", "Cylinder", "Ellipsoid",
        "EllipticCylinder", "Cone", "HalfSpace", "Brush"});
    auto& centerTitle = AddField(world, "roi-center-title", "中心 / mm", "heading");
    // batch-11 79/90 的中心行没有右侧“使用数据范围”紧凑按钮。
    centerTitle.when = centerWhen;
    auto& center = AddField(world, "roi-center", "", "vector", "", {"0", "0", "0"});
    center.axisLabels = QStringList{"X", "Y", "Z"};
    center.when = centerWhen;
    const auto sizeWhen = WhenAny("roi-shape", {"Box", "Ellipsoid", "EllipticCylinder"});
    auto& sizeTitle = AddField(world, "roi-size-title", "全尺寸 / mm", "heading");
    sizeTitle.when = sizeWhen;
    auto& size = AddField(world, "roi-size", "", "vector", "", {"80", "120", "60"});
    size.axisLabels = QStringList{"X", "Y", "Z"};
    size.when = sizeWhen;
    auto& radius = AddField(world, "roi-radius", "半径 / mm", "text", "30");
    radius.when = WhenAny("roi-shape", {"Sphere", "Cylinder", "Brush", "Cone"});
    auto& height = AddField(world, "roi-height", "高度 / mm", "text", "80");
    height.when = WhenAny("roi-shape", {"Cylinder", "Cone"});
    auto& axis = AddField(world, "roi-axis", "轴向", "vector", "", {"0", "0", "1"});
    axis.when = WhenAny("roi-shape", {"Cylinder", "EllipticCylinder", "Cone"});
    auto& normal = AddField(world, "roi-normal", "平面法向 / 无单位", "vector", "", {"0", "0", "1"});
    normal.when = WhenIs("roi-shape", "HalfSpace");
    auto& contour = AddField(world, "roi-contour", "轮廓点 / mm", "matrix", "");
    contour.when = WhenAny("roi-shape", {"Contour", "ProjectedContour"});
    auto& mask = AddField(world, "roi-mask-reference", "掩膜引用", "reference");
    mask.when = WhenIs("roi-shape", "MaskReference");
    // 掩膜引用需要 32 位十六进制:generation 修订串，且必须指向标签图或二值掩膜；
    // 区域几何（ROI 结果）本身不是掩膜输入，不能作为候选。
    mask.trailingButton = "从场景选取";
    mask.trailingAction = "pickReference";
    mask.trailingConstant = "roi-mask-reference";
    mask.kinds = "mask";
    // 掩膜引用只读显示：对象身份由场景选取写入，不再允许手输自由文本。
    mask.readOnly = true;
    mask.inlineLabel = true;
    // 圆角矩形：尺寸与圆角半径在局部平面内给出，平面位置由 4×4 矩阵确定。
    auto& roundedSize = AddField(world, "roi-rounded-size", "尺寸 / mm", "vector", "", {"20", "20"});
    roundedSize.axisLabels = QStringList{"X", "Y"};
    roundedSize.when = WhenIs("roi-shape", "RoundedRectangle");
    roundedSize.hidden = true;
    auto& cornerRadius = AddField(world, "roi-corner-radius", "圆角半径 / mm", "text", "0.25");
    cornerRadius.when = WhenIs("roi-shape", "RoundedRectangle");
    cornerRadius.hidden = true;
    // batch-11 90：尺寸 X/Y 与圆角半径在同一紧凑横向块，半径在右；
    // 规范字段仍走原绑定/提交，可见复合控件只做布局投影。
    auto& roundedGrid = AddField(world, "roi-rounded-grid", "", "rounded-size", "", {"20", "20"});
    roundedGrid.text = "0.25";
    roundedGrid.when = WhenIs("roi-shape", "RoundedRectangle");
    roundedGrid.linkedFields = QStringList{"roi-rounded-size", "roi-corner-radius"};
    // 平面类图元需要一个平面到源的仿射矩阵；缺省单位矩阵由后端按源范围自适应。
    // 参数区按 batch-10 90：折叠摘要 + 16 格可编辑，校验沿用 JsonInput 的 4×4 仿射合同。
    auto& planeToSource = AddField(world, "roi-plane-to-source", "平面到数据坐标", "matrix",
        "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    planeToSource.matrixCount = 16;
    planeToSource.matrixFold = true;
    planeToSource.matrixAffine = true;
    planeToSource.when = WhenAny("roi-shape", {"RoundedRectangle", "EllipticCylinder", "Contour", "Brush"});
    auto& depth = AddField(world, "roi-depth", "深度 / mm", "vector", "", {"-0.5", "0.5"});
    depth.axisLabels = QStringList{"", ""};
    depth.when = WhenAny("roi-shape", {"RoundedRectangle", "EllipticCylinder", "Contour",
        "ProjectedContour", "Brush"});
    auto& sourceToView = AddField(world, "roi-source-to-view", "数据到视图（4 × 4）", "matrix",
        "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    sourceToView.matrixCount = 16;
    sourceToView.when = WhenIs("roi-shape", "ProjectedContour");
    auto& viewToClip = AddField(world, "roi-view-to-clip", "视图到裁切变换", "matrix",
        "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    viewToClip.matrixCount = 16;
    viewToClip.when = WhenIs("roi-shape", "ProjectedContour");
    // 画笔路径按源坐标毫米逐点给出，与零件生长的种子行同一编辑形态。
    auto& brushPath = AddField(world, "roi-brush-path", "画笔路径 / 数据坐标 mm", "seedrows", "brush");
    brushPath.when = WhenIs("roi-shape", "Brush");
    auto& sliceBrush = AddField(world, "roi-slice-brush", "限制到切片厚度", "check", "false");
    sliceBrush.when = WhenIs("roi-shape", "Brush");
    auto& maskLabels = AddField(world, "roi-mask-labels", "标签（逗号分隔）", "text");
    maskLabels.placeholder = "留空表示全部标签";
    maskLabels.when = WhenIs("roi-shape", "MaskReference");
    auto& target = AddGroup(spec.groups, {}, WhenIs("roi-task", "edit"));
    auto& editTarget = AddField(target, "roi-edit-target", "编辑目标", "reference");
    editTarget.placeholder = "选择要编辑的已保存 ROI";
    editTarget.kinds = "roi";
    // 目标既可从已保存 ROI 列表选择，也可由场景树的“编辑”动作写入。
    editTarget.trailingButton = "从场景选取";
    editTarget.trailingAction = "pickReference";
    editTarget.trailingConstant = "roi-edit-target";
    editTarget.hidden = true;
    auto& operation = AddGroup(spec.groups, {});
    // 页面只显示创建类生成方式；集合/形态学/分量/反选/变换迁到树右键“ROI 运算”。
    // 旧选项保留为隐藏控件，供既有测试/内部流程点击，不再出现在页面上。
    auto& family = AddField(operation, "roi-family", "生成方式", "modes", "");
    Options(family, {{"set", "集合运算"}, {"morphology", "形态学"}, {"components", "分量处理"},
        {"threshold", "灰度选区"}, {"grow", "连通生长"}, {"adaptive", "自适应选区"},
        {"crack", "暗裂纹"}, {"invert", "反选"}, {"transform", "变换"}});
    family.columns = 5;
    family.cancellable = true;
    family.emptyValue = "";
    family.hiddenOptions = QStringList{"set", "morphology", "components", "invert", "transform"};
    auto& outputMode = AddField(operation, "roi-output-mode", "输出方式", "modes", "CreateNew");
    Options(outputMode, {{"CreateNew", "新建 ROI"}, {"UpdateTarget", "更新已有"}});
    outputMode.columns = 2;
    // 顶部输出融合区是两段等宽开关；固定网格避免 125% 缩放下按文本宽度一宽一窄。
    outputMode.fixedColumns = true;
    outputMode.hidden = true;
    auto& setOperation = AddField(operation, "roi-set-operation", "集合运算", "modes", "union");
    Options(setOperation, {{"union", "并集"}, {"intersection", "交集"}, {"difference", "差集"},
        {"merge", "合并为新区域"}});
    // 合并固定为新建，原型二级行只有并集/交集/差集 3 项同一行。
    setOperation.columns = 3;
    setOperation.fixedColumns = true;
    setOperation.when = WhenIs("roi-family", "set");
    auto& operandA = AddField(operation, "roi-operand-a", "操作数 A", "reference");
    operandA.placeholder = "选择 ROI A";
    operandA.kinds = "roi";
    operandA.trailingButton = "从场景选取";
    operandA.trailingAction = "pickReference";
    operandA.trailingConstant = "roi-operand-a";
    auto& operandB = AddField(operation, "roi-operand-b", "操作数 B", "reference");
    operandB.placeholder = "选择 ROI B";
    operandB.kinds = "roi";
    operandB.trailingButton = "从场景选取";
    operandB.trailingAction = "pickReference";
    operandB.trailingConstant = "roi-operand-b";
    operandB.when = WhenIs("roi-family", "set");
    auto& expression = AddField(operation, "roi-expression", "表达式", "text");
    expression.placeholder = "A ∪ B / A ∩ B / A − B；留空按上面选择执行";
    expression.when = WhenIs("roi-family", "set");
    auto& morphInput = AddField(operation, "roi-morph-input", "输入 ROI", "reference");
    morphInput.placeholder = "选择要膨胀/腐蚀的 ROI";
    morphInput.kinds = "roi";
    morphInput.trailingButton = "从场景选取";
    morphInput.trailingAction = "pickReference";
    morphInput.trailingConstant = "roi-morph-input";
    morphInput.when = WhenIs("roi-family", "morphology");
    auto& morphOperation = AddField(operation, "roi-morph-operation", "", "modes", "dilate");
    Options(morphOperation, {{"dilate", "膨胀"}, {"erode", "腐蚀"}, {"open", "开"},
        {"close", "闭"}, {"refinement", "细化"}, {"smoothing", "平滑"}});
    morphOperation.columns = 6;
    morphOperation.when = WhenIs("roi-family", "morphology");
    // 形态学核参数只对集合型形态学生效；精修/平滑使用各自的物理量。
    const auto morphKernelWhen = QJsonObject{{"roi-family", "morphology"},
        {"roi-morph-operation", QJsonArray{"dilate", "erode", "open", "close"}}};
    auto& morphRadius = AddField(operation, "roi-morph-radius", "半径 / mm", "text", "1.0");
    morphRadius.when = morphKernelWhen;
    auto& morphUnit = AddField(operation, "roi-morph-unit", "半径单位", "modes", "Millimetres");
    Options(morphUnit, {{"Millimetres", "毫米"}, {"Voxels", "体素"}});
    morphUnit.columns = 2;
    morphUnit.when = morphKernelWhen;
    auto& morphKernel = AddField(operation, "roi-morph-kernel", "结构元", "modes", "Sphere");
    Options(morphKernel, {{"Sphere", "球体核（物理椭球）"}, {"Box", "立方体核"}});
    morphKernel.columns = 2;
    morphKernel.when = morphKernelWhen;
    const auto refinementWhen = QJsonObject{{"roi-family", "morphology"},
        {"roi-morph-operation", "refinement"}};
    auto& refineSearch = AddField(operation, "roi-refine-search", "细化搜索距离 / mm", "text", "1.0");
    refineSearch.when = refinementWhen;
    auto& refineEdge = AddField(operation, "roi-refine-edge", "梯度阈值", "text", "0");
    refineEdge.when = refinementWhen;
    auto& smoothStrength = AddField(operation, "roi-smooth-strength", "平滑强度", "text", "1.0");
    smoothStrength.when = QJsonObject{{"roi-family", "morphology"}, {"roi-morph-operation", "smoothing"}};
    // 分量处理：输入区域按连通性与体积/标签筛选或拆分。
    const auto componentWhen = WhenIs("roi-family", "components");
    auto& componentInput = AddField(operation, "roi-component-input", "输入 ROI", "reference");
    componentInput.placeholder = "选择要处理的已保存 ROI";
    componentInput.kinds = "roi";
    componentInput.trailingButton = "从场景选取";
    componentInput.trailingAction = "pickReference";
    componentInput.trailingConstant = "roi-component-input";
    componentInput.when = componentWhen;
    auto& componentOperation = AddField(operation, "roi-component-operation", "分量操作", "modes", "removeSmall");
    Options(componentOperation, {{"removeSmall", "删除小分量"}, {"keepLargest", "保留最大分量"},
        {"keepSelected", "保留指定分量"}, {"split", "拆分区域"}, {"fillHoles", "填孔"}});
    componentOperation.columns = 5;
    componentOperation.when = componentWhen;
    auto& componentConnectivity = AddField(operation, "roi-component-connectivity", "连通方式", "modes", "Faces");
    Options(componentConnectivity, {{"Faces", "6 邻接"}, {"Full", "26 邻接"}});
    componentConnectivity.columns = 2;
    componentConnectivity.when = componentWhen;
    auto& componentMinimum = AddField(operation, "roi-component-minimum", "最小分量体积 / mm³", "text", "0");
    componentMinimum.when = QJsonObject{{"roi-family", "components"}, {"roi-component-operation", "removeSmall"}};
    auto& componentHole = AddField(operation, "roi-component-hole", "最大填孔体积 / mm³", "text", "0");
    componentHole.when = QJsonObject{{"roi-family", "components"}, {"roi-component-operation", "fillHoles"}};
    auto& componentLabels = AddField(operation, "roi-component-labels", "保留的分量标签", "text");
    componentLabels.when = QJsonObject{{"roi-family", "components"}, {"roi-component-operation", "keepSelected"}};
    auto& componentKeepInput = AddField(operation, "roi-component-keep-input", "保留原区域", "check", "true");
    componentKeepInput.when = QJsonObject{{"roi-family", "components"}, {"roi-component-operation", "split"}};
    // 灰度选区：闭区间灰度范围，按源数据的存储灰度取值。
    const auto thresholdWhen = WhenIs("roi-family", "threshold");
    auto& thresholdRange = AddField(operation, "roi-threshold-range", "灰度范围（含上下限）", "vector", "", {"0", "1"});
    thresholdRange.axisLabels = QStringList{"下限", "上限"};
    thresholdRange.when = thresholdWhen;
    // 连通生长：既支持旧的闭区间灰度生长，也支持参考灰度（Static/Dynamic/Adaptive）模式。
    const auto growWhen = WhenIs("roi-family", "grow");
    auto& growSeeds = AddField(operation, "roi-grow-seeds", "种子点 / 数据坐标 mm", "seedrows", "grow",
        {"0", "0", "0"});
    // 101 原型是单个 XYZ 种子，不是“添加/移除行”列表；规范文本仍保存在同名隐藏控件。
    growSeeds.singleRow = true;
    growSeeds.when = growWhen;
    auto& growConnectivity = AddField(operation, "roi-grow-connectivity", "连通方式", "modes", "Faces");
    Options(growConnectivity, {{"Faces", "6 邻接"}, {"Full", "26 邻接"}});
    growConnectivity.columns = 2;
    growConnectivity.when = growWhen;
    // 未启用参考灰度生长时按闭区间灰度生长，使用这一对灰度上下限。
    auto& growRange = AddField(operation, "roi-grow-range", "灰度范围（含上下限）", "vector", "", {"0", "1"});
    growRange.axisLabels = QStringList{"下限", "上限"};
    // 参考灰度生长与闭区间灰度范围互斥：启用参考灰度时不显示灰度上下限。
    growRange.when = QJsonObject{{"roi-family", "grow"}, {"roi-grow-use-vg", "false"}};
    auto& growUseVg = AddField(operation, "roi-grow-use-vg", "启用参考灰度生长", "check", "false");
    growUseVg.when = growWhen;
    // 连通生长的三个子模式在 batch-11 中属于创建模式表（进阶 Static/Dynamic，高级 Adaptive），
    // 不再是参数区的一行下拉；值仍写 roi-grow-mode，family 由模式表联动为 grow。
    auto& growMode = AddField(operation, "roi-grow-mode", "", "modes", "");
    Options(growMode, {{"Static", "固定灰度生长"}, {"Dynamic", "动态统计生长"},
        {"Adaptive", "渐进局部生长"}});
    growMode.columns = 3;
    auto& growTolerance = AddField(operation, "roi-grow-tolerance", "灰度容差 / %", "text", "25");
    // 灰度容差只属于参考灰度生长；未启用时显示闭区间灰度范围即可。
    growTolerance.when = QJsonObject{{"roi-family", "grow"}, {"roi-grow-use-vg", "true"}};
    auto& growLimitRadius = AddField(operation, "roi-grow-limit-radius", "限制生长半径", "check", "false");
    growLimitRadius.when = growWhen;
    auto& growMaxRadius = AddField(operation, "roi-grow-max-radius", "最大生长半径 / mm", "text", "10");
    // 未勾选“限制生长半径”时不显示半径输入，避免常驻无效参数。
    growMaxRadius.when = QJsonObject{{"roi-family", "grow"}, {"roi-grow-limit-radius", "true"}};
    auto& grow2d = AddField(operation, "roi-grow-2d", "仅限指定索引切片", "check", "false");
    grow2d.when = growWhen;
    auto& growSlice = AddField(operation, "roi-grow-slice", "指定单一索引切片 [轴, 层号]", "vector", "", {"2", "0"});
    growSlice.axisLabels = QStringList{"轴", "层号"};
    // 未勾选“仅限指定索引切片”时不显示层号输入。
    growSlice.when = QJsonObject{{"roi-family", "grow"}, {"roi-grow-2d", "true"}};
    auto& growLocalRadius = AddField(operation, "roi-grow-local-radius", "局部邻域半径 / 体素", "text", "1");
    // 局部邻域半径只对渐进局部（Adaptive）生长生效，其余模式不显示。
    growLocalRadius.when = QJsonObject{{"roi-family", "grow"}, {"roi-grow-mode", "Adaptive"}};
    auto& growStay = AddField(operation, "roi-grow-stay-roi", "限制在已有 ROI 内", "reference");
    growStay.placeholder = QStringLiteral("未选择");
    growStay.kinds = "roi";
    growStay.trailingButton = "从场景选取";
    growStay.trailingAction = "pickReference";
    growStay.trailingConstant = "roi-grow-stay-roi";
    growStay.readOnly = true;
    growStay.inlineLabel = true;
    growStay.when = growWhen;
    auto& growExcluded = AddField(operation, "roi-grow-excluded", "排除区域（逗号分隔）", "text");
    growExcluded.when = growWhen;
    auto& growAvoidVisible = AddField(operation, "roi-grow-avoid-visible", "避开其他可见区域", "check", "false");
    growAvoidVisible.when = growWhen;
    // 自适应选区：矩形按等值面剥离，多边形/线按物理梯度吸附。
    const auto adaptiveWhen = WhenIs("roi-family", "adaptive");
    auto& adaptiveInput = AddField(operation, "roi-adaptive-input", "输入 ROI", "reference");
    adaptiveInput.placeholder = "自适应矩形需要与数据网格平行的盒形 ROI";
    adaptiveInput.kinds = "roi";
    adaptiveInput.trailingButton = "从场景选取";
    adaptiveInput.trailingAction = "pickReference";
    adaptiveInput.trailingConstant = "roi-adaptive-input";
    adaptiveInput.when = adaptiveWhen;
    auto& adaptiveMode = AddField(operation, "roi-adaptive-mode", "自适应类型", "modes", "AdaptiveRectangle");
    // 字段标签已说明“自适应类型”，三项用短标签保证任意面板宽度下完整显示。
    Options(adaptiveMode, {{"AdaptiveRectangle", "矩形"}, {"AdaptivePolygon", "多边形"},
        {"AdaptiveLine", "线"}});
    adaptiveMode.columns = 3;
    // 自适应类型必须走固定 3 列网格：FlowLayout 下 Ignored 策略会把按钮压成 0 宽。
    adaptiveMode.fixedColumns = true;
    adaptiveMode.when = adaptiveWhen;
    const auto adaptiveRectWhen = QJsonObject{{"roi-family", "adaptive"},
        {"roi-adaptive-mode", "AdaptiveRectangle"}};
    auto& adaptiveIso = AddField(operation, "roi-adaptive-iso", "等值面灰度", "text", "0");
    adaptiveIso.when = adaptiveRectWhen;
    auto& adaptiveIterations = AddField(operation, "roi-adaptive-iterations", "边界搜索迭代次数", "text", "16");
    adaptiveIterations.when = adaptiveRectWhen;
    auto& adaptiveVoid = AddField(operation, "roi-adaptive-void", "跨越空隙大小 / 体素", "text", "0");
    adaptiveVoid.when = adaptiveRectWhen;
    const auto adaptiveCurveWhen = QJsonObject{{"roi-family", "adaptive"},
        {"roi-adaptive-mode", QJsonArray{"AdaptivePolygon", "AdaptiveLine"}}};
    auto& adaptiveSearch = AddField(operation, "roi-adaptive-search", "边缘搜索距离 / mm", "text", "1.0");
    adaptiveSearch.when = adaptiveCurveWhen;
    auto& adaptiveEdge = AddField(operation, "roi-adaptive-edge", "灰度梯度阈值", "text", "0");
    adaptiveEdge.when = adaptiveCurveWhen;
    auto& adaptiveSmoothing = AddField(operation, "roi-adaptive-smoothing", "控制折线刚度（0 至 1）", "text", "0");
    adaptiveSmoothing.when = adaptiveCurveWhen;
    auto& adaptiveLineRadius = AddField(operation, "roi-adaptive-line-radius", "线半宽 / mm", "text", "0.5");
    adaptiveLineRadius.when = QJsonObject{{"roi-family", "adaptive"}, {"roi-adaptive-mode", "AdaptiveLine"}};
    // 暗裂纹：3D 种子驱动，按梯度结构张量判据分割暗裂纹。
    const auto crackWhen = WhenIs("roi-family", "crack");
    auto& crackSeeds = AddField(operation, "roi-crack-seeds", "种子点 / 数据坐标 mm", "seedrows", "crack");
    crackSeeds.when = crackWhen;
    auto& crackConnectivity = AddField(operation, "roi-crack-connectivity", "连通方式", "modes", "Faces");
    Options(crackConnectivity, {{"Faces", "6 邻接"}, {"Full", "26 邻接"}});
    crackConnectivity.columns = 2;
    crackConnectivity.when = crackWhen;
    auto& crackType = AddField(operation, "roi-crack-type", "裂纹梯度准则", "modes", "Free");
    Options(crackType, {{"Free", "无方向限制"}, {"Planar", "面状裂纹"}, {"Linear", "线状裂纹"}});
    crackType.columns = 3;
    crackType.when = crackWhen;
    auto& crackQuality = AddField(operation, "roi-crack-quality", "裂纹识别敏感度（0 至 1）", "text", "0.5");
    crackQuality.when = crackWhen;
    auto& crackLimitBox = AddField(operation, "roi-crack-limit-box", "限制裂纹索引范围", "check", "false");
    crackLimitBox.when = crackWhen;
    auto& crackBounds = AddField(operation, "roi-crack-bounds",
        "索引范围（X 起止、Y 起止、Z 起止）", "vector", "", {"0", "1", "0", "1", "0", "1"});
    // 未勾选“限制裂纹索引范围”时不显示范围输入。
    crackBounds.when = QJsonObject{{"roi-family", "crack"}, {"roi-crack-limit-box", "true"}};
    auto& crackSeedRoi = AddField(operation, "roi-crack-seed-roi", "裂纹种子区域", "reference");
    crackSeedRoi.placeholder = QStringLiteral("未选择");
    crackSeedRoi.kinds = "roi";
    crackSeedRoi.trailingButton = "从场景选取";
    crackSeedRoi.trailingAction = "pickReference";
    crackSeedRoi.trailingConstant = "roi-crack-seed-roi";
    crackSeedRoi.readOnly = true;
    crackSeedRoi.inlineLabel = true;
    crackSeedRoi.when = crackWhen;
    // 表面选区：正式测定表面（含历史正式）派生体素 ROI；首版固定同源单位变换。
    const auto surfaceWhen = WhenIs("roi-family", "surface");
    auto& surfaceMesh = AddField(operation, "roi-surface-mesh", "测量表面", "reference", "surface");
    surfaceMesh.placeholder = "选择测量表面";
    surfaceMesh.kinds = "mesh";
    surfaceMesh.trailingButton = "从场景选取";
    surfaceMesh.trailingAction = "pickReference";
    surfaceMesh.trailingConstant = "roi-surface-mesh";
    surfaceMesh.when = surfaceWhen;
    auto& surfaceMode = AddField(operation, "roi-surface-mode", "选区方式", "modes", "Layer");
    Options(surfaceMode, {{"Layer", "表层"}, {"Interior", "内部"}});
    surfaceMode.columns = 2;
    surfaceMode.when = surfaceWhen;
    const auto surfaceLayerWhen = QJsonObject{{"roi-family", "surface"}, {"roi-surface-mode", "Layer"}};
    auto& surfaceInward = AddField(operation, "roi-surface-inward", "向内厚度 / mm", "text", "0");
    surfaceInward.when = surfaceLayerWhen;
    auto& surfaceOutward = AddField(operation, "roi-surface-outward", "向外厚度 / mm", "text", "1.0");
    surfaceOutward.when = surfaceLayerWhen;
    auto& surfaceOriented = AddField(operation, "roi-surface-oriented", "区分内外侧", "check", "false");
    surfaceOriented.when = surfaceLayerWhen;
    auto& surfaceHint = AddField(operation, "roi-surface-hint", "", "label", "");
    surfaceHint.when = surfaceWhen;
    // 反选：可选允许域；变换：源到目标仿射；表面：网格与内外侧薄层。
    const auto invertWhen = WhenIs("roi-family", "invert");
    auto& invertInput = AddField(operation, "roi-invert-input", "输入 ROI", "reference");
    invertInput.placeholder = "选择要反选的已保存 ROI";
    invertInput.kinds = "roi";
    invertInput.trailingButton = "从场景选取";
    invertInput.trailingAction = "pickReference";
    invertInput.trailingConstant = "roi-invert-input";
    invertInput.when = invertWhen;
    auto& invertDomain = AddField(operation, "roi-invert-domain", "允许范围 ROI", "reference");
    invertDomain.placeholder = QStringLiteral("未选择");
    invertDomain.kinds = "roi";
    invertDomain.trailingButton = "从场景选取";
    invertDomain.trailingAction = "pickReference";
    invertDomain.trailingConstant = "roi-invert-domain";
    invertDomain.readOnly = true;
    invertDomain.inlineLabel = true;
    invertDomain.when = invertWhen;
    const auto transformWhen = WhenIs("roi-family", "transform");
    auto& transformInput = AddField(operation, "roi-transform-input", "输入 ROI", "reference");
    transformInput.placeholder = "选择要变换的已保存 ROI";
    transformInput.kinds = "roi";
    transformInput.trailingButton = "从场景选取";
    transformInput.trailingAction = "pickReference";
    transformInput.trailingConstant = "roi-transform-input";
    transformInput.when = transformWhen;
    auto& transformMatrix = AddField(operation, "roi-transform-matrix", "数据到目标变换（4 × 4）", "matrix",
        "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    transformMatrix.matrixCount = 16;
    transformMatrix.when = transformWhen;
    auto& transformTarget = AddField(operation, "roi-transform-target", "目标数据", "reference");
    transformTarget.placeholder = "可选：留空表示当前源";
    transformTarget.kinds = "data";
    transformTarget.trailingButton = "从场景选取";
    transformTarget.trailingAction = "pickReference";
    transformTarget.trailingConstant = "roi-transform-target";
    transformTarget.readOnly = true;
    transformTarget.inlineLabel = true;
    transformTarget.when = transformWhen;
    auto& transformRasterize = AddField(operation, "roi-transform-rasterize", "显式按目标网格重采样", "check", "false");
    transformRasterize.when = transformWhen;
    auto& transformLabelPolicy = AddField(operation, "roi-transform-label-policy", "标签处理方式", "modes", "BinaryOne");
    Options(transformLabelPolicy, {{"BinaryOne", "二值"}, {"PreserveSourceLabels", "保留源标签"}});
    transformLabelPolicy.columns = 2;
    transformLabelPolicy.when = transformWhen;
    auto& transformGeometryPolicy = AddField(operation, "roi-transform-geometry-policy", "几何处理方式", "modes", "Legacy");
    Options(transformGeometryPolicy, {{"Legacy", "兼容旧格式"}, {"ReencodeRepresentableV1", "按可表示格式重编码"}});
    transformGeometryPolicy.columns = 2;
    transformGeometryPolicy.when = transformWhen;
    auto& transformDomainPolicy = AddField(operation, "roi-transform-domain-policy", "范围处理方式", "modes", "Legacy");
    Options(transformDomainPolicy, {{"Legacy", "兼容旧范围"}, {"InverseMappedSourceV1", "反向映射源范围"}});
    transformDomainPolicy.columns = 2;
    transformDomainPolicy.when = transformWhen;
    // 区域显示：独立体渲染开关/颜色/采样不透明度与边界显示方式。
    // 页面重开放：这些控件不再落入隐藏 leftovers，只在“显示”任务下出现；
    // 字段 ID 与提交链保持原样，树/测试钩子继续按原 ID 驱动。
    const auto displayWhen = WhenIs("roi-task", "display");
    auto& displayGroup = AddGroup(spec.groups, "区域显示", displayWhen);
    auto& displayRoi = AddField(displayGroup, "roi-display-roi", "区域", "reference");
    displayRoi.placeholder = "选择要显示设置的 ROI";
    displayRoi.kinds = "roi";
    displayRoi.trailingButton = "从场景选取";
    displayRoi.trailingAction = "pickReference";
    displayRoi.trailingConstant = "roi-display-roi";
    auto& volumeEnabled = AddField(displayGroup, "roi-volume-enabled", "启用独立区域体渲染", "check", "false");
    volumeEnabled.when = displayWhen;
    auto& colourByObject = AddField(displayGroup, "roi-colour-by-object", "按对象着色（默认关闭）", "check", "false");
    colourByObject.when = displayWhen;
    auto& colourCustom = AddField(displayGroup, "roi-colour-custom", "使用自定义颜色（默认关闭）", "check", "false");
    colourCustom.when = displayWhen;
    auto& roiColour = AddField(displayGroup, "roi-colour", "区域体渲染颜色", "vector", "", {"0.192", "0.373", "0.616"});
    roiColour.axisLabels = QStringList{"R", "G", "B"};
        auto& roiOpacity = AddField(displayGroup, "roi-opacity", "区域采样不透明度倍率", "range", "1");
    roiOpacity.minimum = 0;
    roiOpacity.maximum = 1;
    roiOpacity.step = 0.001;
        auto& boundaryDisplay = AddField(displayGroup, "roi-boundary", "边界显示", "modes", "Default");
    Options(boundaryDisplay, {{"Default", "默认"}, {"AllOnTop", "边界始终置顶"}, {"Off", "关闭边界"}});
    boundaryDisplay.columns = 3;
    // 节点局部源域（高级）：范围 + 源到索引矩阵；应用按钮提交到选区根节点。
    auto& domainGroup = AddGroup(spec.groups, {}, WhenIs("roi-task", "edit"));
    auto& domainExtent = AddField(domainGroup, "roi-domain-extent", "范围 [minX,maxX,minY,maxY,minZ,maxZ]", "text", "0,0,0,0,0,0");
    domainExtent.when = WhenAny("roi-task", {"edit"});
    domainExtent.hidden = true;
    auto& domainMatrix = AddField(domainGroup, "roi-domain-source-to-index", "数据到索引（4 × 4）", "matrix",
        "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    domainMatrix.matrixCount = 16;
    domainMatrix.when = WhenAny("roi-task", {"edit"});
    domainMatrix.hidden = true;
    // ---- batch-11 面板顺序 ----
    // 79/90/101 与 77：三档 → 创建模式表（形状 → 绘制工具 → 生成方式，9/11/5）
    // → 当前创建模式参数 → ROI 运算（一级 5 项 + 二级子操作）→ 只读输入 ROI
    // → 输出方式 → 编辑目标 → 几何参数。仅重排/显隐，不新增后端协议。
    const QStringList operationIds{
        "roi-set-operation", "roi-operand-a", "roi-operand-b", "roi-expression",
        "roi-morph-input", "roi-morph-operation", "roi-morph-radius", "roi-morph-unit",
        "roi-morph-kernel", "roi-refine-search", "roi-refine-edge", "roi-smooth-strength",
        "roi-component-input", "roi-component-operation", "roi-component-connectivity",
        "roi-component-minimum", "roi-component-hole", "roi-component-labels",
        "roi-component-keep-input", "roi-invert-input", "roi-invert-domain",
        "roi-transform-input", "roi-transform-matrix", "roi-transform-target",
        "roi-transform-rasterize", "roi-transform-label-policy",
        "roi-transform-geometry-policy", "roi-transform-domain-policy"};
    const auto takeField = [&spec](const QString& id) -> ProtoField {
        for (auto& group : spec.groups)
            for (int index = 0; index < group.fields.size(); ++index)
                if (group.fields[index].id == id) return group.fields.takeAt(index);
        return ProtoField{};
    };
    auto shapeField = takeField("roi-shape");
    shapeField.label.clear();
    shapeField.columns = 3;
    auto toolField = takeField("roi-tool");
    toolField.label.clear();
    toolField.columns = 3;
    if (!toolField.hiddenOptions.contains("None")) toolField.hiddenOptions.append("None");
    auto familyField = takeField("roi-family");
    // 连通生长不再显示单个“连通生长”按钮，由进阶 Static/Dynamic 与高级 Adaptive 三个模式表达。
    if (!familyField.hiddenOptions.contains("grow")) familyField.hiddenOptions.append("grow");
    auto growModeField = takeField("roi-grow-mode");
    growModeField.when = {};
    // 四个内部字段保留控件与绑定，但不在页面单独成行；可见模式表是一张统一流式按钮表。
    shapeField.hidden = true;
    toolField.hidden = true;
    growModeField.hidden = true;
    familyField.hidden = true;
    ProtoField modeGridField;
    modeGridField.id = "roi-mode-grid";
    modeGridField.type = "roi-modes";
    modeGridField.columns = 3;
    // 顺序与 batch-11 三档一致：形状 → 绘制工具 → 连通生长子模式 → 生成方式。
    for (const auto& option : shapeField.options)
        modeGridField.options.append({QStringLiteral("shape:") + option.first, option.second});
    for (const auto& option : toolField.options) {
        if (option.first == "None" || option.first == "PickSeed") continue;
        modeGridField.options.append({QStringLiteral("tool:") + option.first, option.second});
    }
    for (const auto& option : growModeField.options)
        modeGridField.options.append({QStringLiteral("grow:") + option.first, option.second});
    for (const auto& option : familyField.options) {
        // 表面选区不再进入页面模式表；只能由对象树“生成 ROI…”预填。
        if (option.first != "threshold" && option.first != "adaptive" && option.first != "crack")
            continue;
        modeGridField.options.append({QStringLiteral("family:") + option.first, option.second});
    }
    ProtoGroup modeGrid;
    // Stage-15.4 Lane B：创建模式表加唯一分组标题，形成“档位 → 输出 → 创建模式 → 参数”的
    // VGMAX 层级；标题不重复说明用途，模式按钮文案与固定 3 列不变。
    modeGrid.title = QStringLiteral("创建模式");
    modeGrid.fields << modeGridField << shapeField << toolField << growModeField << familyField;

    // 输出方式在旧运算组内，必须在拆分前取出；否则会被当作创建参数留在模式表下。
    auto outputField = takeField("roi-output-mode");
    outputField.hidden = false;
    // 拆分运算组：创建类生成参数留在模式表下方，运算参数挂到 ROI 运算入口下。
    QVector<ProtoField> creationParams;
    QVector<ProtoField> operationParams;
    for (int index = 0; index < spec.groups.size(); ++index) {
        auto& group = spec.groups[index];
        bool hasOperation = false;
        for (const auto& field : group.fields)
            if (field.id == "roi-set-operation") hasOperation = true;
        if (!hasOperation) continue;
        for (auto& field : group.fields) {
            if (operationIds.contains(field.id)) {
                if (field.when.contains("roi-family")) {
                    const auto value = field.when.take("roi-family");
                    field.when.insert("roi-op-family", value);
                }
                if (field.id == "roi-set-operation") {
                    // 合并固定新建，原型二级行只显示并集/交集/差集。
                    if (!field.hiddenOptions.contains("merge")) field.hiddenOptions.append("merge");
                    field.label.clear();
                    field.subMode = true;
                } else if (field.id == "roi-morph-operation"
                    || field.id == "roi-component-operation") {
                    field.label.clear();
                    field.subMode = true;
                }
                // 输入 ROI 统一由上方只读 chips 提供；旧单行输入框保留控件但不出现在页面。
                if (field.id == "roi-operand-a" || field.id == "roi-operand-b"
                    || field.id == "roi-expression" || field.id == "roi-morph-input"
                    || field.id == "roi-component-input" || field.id == "roi-invert-input"
                    || field.id == "roi-transform-input" || field.id == "roi-adaptive-input")
                    field.hidden = true;
                operationParams.append(field);
            } else {
                // 自适应选区的输入 ROI 也由统一只读 chips 提供，参数区不再单列输入框。
                if (field.id == "roi-adaptive-input") field.hidden = true;
                creationParams.append(field);
            }
        }
        spec.groups.removeAt(index);
        --index;
    }
    // U5：高阶低频边界约束收进默认折叠的“高级约束”组；字段 id/绑定不变，
    // 展开后仍可编辑，自动化 findChild 不受影响。
    const QStringList advancedConstraintIds{"roi-grow-stay-roi", "roi-grow-excluded",
        "roi-grow-avoid-visible", "roi-grow-local-radius", "roi-crack-seed-roi"};
    QVector<ProtoField> advancedConstraintFields;
    for (int index = creationParams.size() - 1; index >= 0; --index)
        if (advancedConstraintIds.contains(creationParams[index].id))
            advancedConstraintFields.prepend(creationParams.takeAt(index));
    ProtoGroup advancedConstraintsGroup;
    advancedConstraintsGroup.title = QStringLiteral("高级约束");
    advancedConstraintsGroup.collapsed = true;
    advancedConstraintsGroup.when = WhenAny("roi-family", {"grow", "crack"});
    advancedConstraintsGroup.fields = advancedConstraintFields;
    auto editTargetField = takeField("roi-edit-target");
    editTargetField.hidden = false;
    editTargetField.readOnly = true;
    // batch-11 90：编辑目标行是一条“编辑目标 [ROI] 当前选中 [编辑] [派生]”横排。
    editTargetField.inlineLabel = true;
    editTargetField.trailingButton.clear();
    editTargetField.trailingAction.clear();
    editTargetField.trailingConstant.clear();
    editTargetField.row = "roi-target-row";
    // 组合方式（替换/并入/扣除/相交）是草稿提交的必填参数，恢复为可见 4 列分段；
    // 创建/编辑/运算三态常显，默认替换。字段级 when 与原分组 when 等价。
    auto combineField = takeField("roi-selection-mode");
    combineField.hidden = false;
    combineField.when = WhenAny("roi-task", {"create", "edit", "operation"});
    ProtoGroup combineGroupVisible;
    // 组合方式从属于当前创建模式：缩进成创建模式表的子块，不再另起一级章节。
    combineGroupVisible.indent = true;
    combineGroupVisible.fields << combineField;

    ProtoGroup tierGroupCopy, worldGroup, toolParamsGroup, displayGroupCopy;
    for (const auto& group : spec.groups) {
        bool tier = false, world = false, toolParams = false, display = false;
        for (const auto& field : group.fields) {
            if (field.id == "roi-tier") tier = true;
            if (field.id == "roi-center") world = true;
            if (field.id == "roi-brush-radius") toolParams = true;
            if (field.id == "roi-display-roi") display = true;
        }
        if (tier) tierGroupCopy = group;
        if (world) worldGroup = group;
        if (toolParams) toolParamsGroup = group;
        if (display) displayGroupCopy = group;
    }
    // Stage-15.4 Lane B：形状参数、绘制工具参数与生成参数统一缩进为“创建模式”子块，
    // 只用缩进表达从属关系，不新增重复说明小字；字段 id/条件显隐完全不变。
    worldGroup.indent = true;
    toolParamsGroup.indent = true;

    ProtoGroup operationGrid;
    // Stage-15.4 Lane B：底部只保留“ROI 运算”分组标题 + 输入摘要 + 工具入口。
    // 原组内标题改由分组标题承担，opCaption 字段与 objectName 保留但不再重复占一行。
    operationGrid.title = QStringLiteral("ROI 运算");
    ProtoField opCaption;
    opCaption.id = "roi-op-caption";
    opCaption.label = QStringLiteral("ROI 运算");
    opCaption.type = "label";
    opCaption.hidden = true;
    operationGrid.fields << opCaption;
    // 只读状态行：树端“设置为 ROI 输入”的当前运算输入及显式主 ROI；
    // 不恢复已废弃的 roi-operand-a/b 输入框，也不新增选择入口。
    ProtoField opInputSummary;
    opInputSummary.id = "roi-op-input-summary";
    opInputSummary.type = "label";
    // 空态不写占位说明：无输入时 RefreshRoiOpInputSummary 保持空文本并隐藏整行，
    // 有输入时只显示“输入：区域 1（主）…”，compat 测试读取同一 objectName。
    opInputSummary.text = QString();
    operationGrid.fields << opInputSummary;
    ProtoField opFamily;
    opFamily.id = "roi-op-family";
    opFamily.type = "modes";
    opFamily.options = {{"set", "集合"}, {"morphology", "形态学"}, {"components", "分量"},
        {"invert", "反选"}, {"transform", "变换"}};
    opFamily.columns = 5;
    // 原型 ROI 运算五项同一行，不随面板宽度换行。
    opFamily.fixedColumns = true;
    opFamily.cancellable = true;
    operationGrid.fields << opFamily;
    ProtoField invertOp;
    invertOp.id = "roi-invert-operation";
    invertOp.type = "modes";
    invertOp.text = "invert";
    invertOp.options = {{"invert", "反选"}};
    invertOp.columns = 1;
    invertOp.fixedColumns = true;
    invertOp.when = WhenIs("roi-op-family", "invert");
    invertOp.subMode = true;
    operationGrid.fields << invertOp;
    ProtoField transformOp;
    transformOp.id = "roi-transform-operation";
    transformOp.type = "modes";
    transformOp.text = "transform";
    transformOp.options = {{"transform", "变换"}};
    transformOp.columns = 1;
    transformOp.fixedColumns = true;
    transformOp.when = WhenIs("roi-op-family", "transform");
    transformOp.subMode = true;
    operationGrid.fields << transformOp;
    operationGrid.fields << operationParams;
    // 运算族/二级操作/参数整块移入 RoiToolsDialog；页面只保留标题与输入摘要。
    // 隐藏字段仍构建控件，对象名与自动提交/镜像揭示链保持不变。
    for (auto& field : operationGrid.fields) {
        if (field.id == QStringLiteral("roi-op-caption")
            || field.id == QStringLiteral("roi-op-input-summary"))
            continue;
        field.hidden = true;
    }

    ProtoGroup creationGroup;
    creationGroup.indent = true;
    creationGroup.fields = creationParams;
    // “输入 ROI”可见块已按用户要求移除；SetRoiInputs/m_roiInputRefs 仍保留，
    // 树上下文写入的 operands 继续供集合/形态学/分量/反选/变换运算使用。
    ProtoGroup outputGroup;
    outputGroup.fields << outputField;
    ProtoGroup targetGroup;
    ProtoField targetBadge;
    targetBadge.id = "roi-target-current";
    targetBadge.label = QString();
    targetBadge.type = "label";
    targetBadge.row = "roi-target-row";
    // 状态文字并入只读引用控件内部，独立标签不再占一行。
    targetBadge.hidden = true;
    ProtoField targetEdit;
    targetEdit.id = "roi-target-edit";
    targetEdit.label = QStringLiteral("编辑");
    targetEdit.type = "button";
    targetEdit.bindKind = "roiTargetEdit";
    targetEdit.row = "roi-target-row";
    ProtoField targetDerive;
    targetDerive.id = "roi-target-derive";
    targetDerive.label = QStringLiteral("生成 ROI");
    targetDerive.type = "button";
    targetDerive.bindKind = "roiTargetDerive";
    targetDerive.row = "roi-target-row";
    targetGroup.fields << editTargetField << targetBadge << targetEdit << targetDerive;

    // 内部/未展示字段保留控件与测试入口，但不再出现在页面；避免测试钩子失去字段。
    QVector<ProtoGroup> leftovers;
    for (const auto& group : spec.groups) {
        bool used = false;
        bool hasField = false;
        for (const auto& field : group.fields) {
            hasField = true;
            if (field.id == "roi-tier" || field.id == "roi-mode-grid"
                || field.id == "roi-center" || field.id == "roi-brush-radius"
                || field.id == "roi-display-roi")
                used = true;
        }
        if (used || !hasField) continue;
        ProtoGroup hiddenGroup = group;
        for (auto& field : hiddenGroup.fields) field.hidden = true;
        leftovers << hiddenGroup;
    }
    spec.groups.clear();
    // 顶部输出融合区：档位 → 新建/更新开关 → 目标（按需展开）→ 区域显示。
    // 新建态不显示目标行；运算入口保持在创建参数之后。
    spec.groups << tierGroupCopy << outputGroup << targetGroup << displayGroupCopy
                << modeGrid << combineGroupVisible << worldGroup;
    if (!toolParamsGroup.fields.isEmpty()) spec.groups << toolParamsGroup;
    spec.groups << creationGroup << advancedConstraintsGroup << operationGrid;
    spec.groups << leftovers;

    auto& groups = spec.groups;
    const QString draft = "SetDraft";
    Bind(groups, "roi-shape", draft, "shape", "string");
    Bind(groups, "roi-center", draft, "centerMM", "numbers3");
    Bind(groups, "roi-size", draft, "sizeMM", "numbers3");
    Bind(groups, "roi-radius", draft, "radius", "positive");
    Bind(groups, "roi-height", draft, "height", "number");
    Bind(groups, "roi-axis", draft, "axis", "numbers3");
    Bind(groups, "roi-normal", draft, "axis", "numbers3");
    Bind(groups, "roi-contour", draft, "contours", "contour");
    Bind(groups, "roi-mask-reference", draft, "mask", "string");
    Bind(groups, "roi-mask-labels", draft, "labels", "idList");
    Bind(groups, "roi-rounded-size", draft, "roundedSizeMM", "numbers2");
    Bind(groups, "roi-corner-radius", draft, "cornerRadiusMM", "number");
    Bind(groups, "roi-plane-to-source", draft, "planeToSource", "matrix");
    Bind(groups, "roi-depth", draft, "depthMM", "numbers2");
    Bind(groups, "roi-source-to-view", draft, "sourceToView", "matrix");
    Bind(groups, "roi-view-to-clip", draft, "viewToClip", "matrix");
    Bind(groups, "roi-brush-path", draft, "pathMM", "points3");
    Bind(groups, "roi-slice-brush", draft, "isSliceBrush", "bool");
    Bind(groups, "roi-selection-mode", draft, "selectionMode", "string");
    if (auto* field = FindField(groups, "roi-selection-mode")) field->applyOnChange = true;
    Bind(groups, "roi-output-mode", draft, "outputMode", "string");
    Bind(groups, "roi-name", draft, "name", "string");
    Bind(groups, "roi-description", draft, "description", "string");
    Bind(groups, "roi-archived", draft, "isArchived", "bool");
    if (auto* field = FindField(groups, "roi-edit-target")) {
        field->bindAction = "Edit";
        field->bindPath = "roi";
        field->bindKind = "presence";
    }
    // 参数栏底部固定同一行“确认 / 取消”：确认生成/更新 ROI 或执行当前运算，取消恢复原值。
    auto& confirm = AddFooter(spec.footer, "roi-confirm", "确认", true, "roi-draft-row");
    confirm.tooltip = "按当前参数生成 ROI；选中运算时执行运算。";
    auto& cancel = AddFooter(spec.footer, "roi-cancel", "取消", false, "roi-draft-row");
    cancel.tooltip = "取消本次修改并恢复原值。";
    // 区域显示：按当前颜色/透明度/边界方式立即下发 SetPresentation；只在显示任务下出现。
    auto& present = AddFooter(spec.footer, "roi-present", "应用显示", false);
    present.when = WhenIs("roi-task", "display");
    present.tooltip = "将所选区域的颜色、不透明度与边界显示方式应用到视图。";
    // 整数类控件：源索引切片、边界搜索迭代次数、裂纹索引框。
    IntegerValue(groups, "roi-grow-slice");
    IntegerValue(groups, "roi-adaptive-iterations");
    IntegerValue(groups, "roi-crack-bounds");
    return spec;
}

}
