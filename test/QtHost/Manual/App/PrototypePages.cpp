// 测试用途：按图册逐页重建原型参数页，并接到既有 ModulePanel 动作；字段结构以图册可见形态为准。
#include "PrototypePages.h"
#include <QJsonArray>
#include <QJsonObject>
#include <utility>
#include <vector>
namespace Manual {
namespace {
ProtoField* FindField(QVector<ProtoGroup>& groups, const QString& id)
{
    for (auto& group : groups)
        for (auto& field : group.fields)
            if (field.id == id) return &field;
    return nullptr;
}
ProtoGroup& AddGroup(QVector<ProtoGroup>& groups, const QString& title, const QJsonObject& when = {},
    bool collapsed = false)
{
    ProtoGroup group;
    group.title = title;
    group.when = when;
    group.collapsed = collapsed;
    groups.append(group);
    return groups.last();
}
ProtoField& AddField(ProtoGroup& group, const QString& id, const QString& label, const QString& type,
    const QString& text = {}, const QStringList& values = {})
{
    ProtoField field;
    field.id = id;
    field.label = label;
    field.type = type;
    field.text = text;
    field.values = values;
    group.fields.append(field);
    return group.fields.last();
}
void Options(ProtoField& field, const QList<QPair<QString, QString>>& options)
{
    field.options = options;
}
void Bind(ProtoField& field, const QString& action, const QString& path, const QString& kind = {})
{
    field.bindAction = action;
    field.bindPath = path;
    if (!kind.isEmpty()) field.bindKind = kind;
}
void Bind(QVector<ProtoGroup>& groups, const QString& id, const QString& action, const QString& path,
    const QString& kind = {})
{
    if (auto* field = FindField(groups, id)) Bind(*field, action, path, kind);
}
// 统一联动：字段的已应用值来源（view:/input:/observed:）。页面只加映射，不实现同步逻辑。
void Sync(QVector<ProtoGroup>& groups, const QString& id, const QString& source)
{
    if (auto* field = FindField(groups, id)) field->syncSource = source;
}
void IntegerValue(QVector<ProtoGroup>& groups, const QString& id)
{
    if (auto* field = FindField(groups, id)) field->isIntegerValue = true;
}
void Disable(QVector<ProtoGroup>& groups, const QString& id, const QString& reason)
{
    if (auto* field = FindField(groups, id)) {
        field->disabled = true;
        field->disabledReason = reason;
    }
}
void Unsupported(QVector<ProtoGroup>& groups, const QString& id, const QString& reason)
{
    if (auto* field = FindField(groups, id)) {
        field->disabledReason = reason;
        field->bindKind = "unsupported";
    }
}
void Range(QVector<ProtoGroup>& groups, const QString& id, double minimum, double maximum, double step)
{
    if (auto* field = FindField(groups, id)) {
        field->minimum = minimum;
        field->maximum = maximum;
        field->step = step;
    }
}
ProtoFooter& AddFooter(QVector<ProtoFooter>& footer, const QString& id, const QString& label, bool primary,
    const QString& row = {})
{
    ProtoFooter item;
    item.id = id;
    item.label = label;
    item.type = "button";
    item.primary = primary;
    item.row = row;
    footer.append(item);
    return footer.last();
}
QJsonObject WhenIs(const QString& key, const QString& value)
{
    return QJsonObject{{key, value}};
}
QJsonObject WhenAny(const QString& key, const QStringList& values)
{
    QJsonArray array;
    for (const auto& value : values) array.append(value);
    return QJsonObject{{key, array}};
}
ProtoPageSpec BuildImportSpec()
{
    ProtoPageSpec spec;
    spec.id = "import";
    spec.title = "数据导入";
    auto& input = AddGroup(spec.groups, {});
    // 参考实现：文件输入、选择…按钮、数据类型、字节序同属一个无标题分组。
    // 导入方式只增加测试端入口：RAW 仍走原有单文件契约与全部校验；
    // TIFF 模式按 DataManager 的同一自然排序读取序列文件夹。
    auto& mode = AddField(input, "import-mode", "导入方式", "modes", "RawFile");
    Options(mode, {{"RawFile", "RAW 文件"}, {"TiffFolder", "TIFF 序列文件夹"}});
    mode.columns = 2;
    mode.fixedColumns = true;
    mode.checkMark = true;
    auto& tiffSummary = AddField(input, "import-tiff-summary", "", "label", "尚未选择 TIFF 序列文件夹。");
    tiffSummary.when = WhenIs("import-mode", "TiffFolder");
    AddField(input, "import-file", "输入文件", "file", "", {}).placeholder = "选择或输入 RAW 数据文件";
    // 宿主支持 float32/uint16/float16 小端 X 最快；未实现的类型不展示。
    Options(AddField(input, "import-value-type", "数据类型", "combo", "Float32"),
        {{"Float32", "Float32"}, {"UInt16", "UInt16"}, {"Float16", "Float16"}});
    auto& order = AddField(input, "import-byte-order", "字节序", "modes", "LittleEndian");
    // 大端保留入口但暂未支持：可见、禁用、不可选，避免选了大端却按小端读成错数据。
    Options(order, {{"LittleEndian", "小端"}, {"BigEndian", "大端"}});
    order.columns = 2;
    order.disabledOptions = QStringList{"BigEndian"};
    order.disabledOptionReason = "大端暂未支持，后续版本提供";
    auto& geometry = AddGroup(spec.groups, {});
    AddField(geometry, "import-dimension-title", "体素数量", "heading");
    // 参考实现的初值来自演示数据集；载入数据后由绑定值覆盖。
    auto& dimension = AddField(geometry, "import-dimension", "", "vector", "", {"600", "1800", "600"});
    dimension.axisLabels = QStringList{"X", "Y", "Z"};
    AddField(geometry, "import-spacing-title", "体素间距 / mm", "heading");
    auto& spacing = AddField(geometry, "import-spacing", "", "vector", "", {"0.02", "0.02", "0.02"});
    spacing.axisLabels = QStringList{"X", "Y", "Z"};
    auto& info = AddGroup(spec.groups, "空间信息 · LPS", {}, true);
    auto& origin = AddField(info, "import-origin", "原点 / mm", "vector", "", {"0", "0", "0"});
    origin.axisLabels = QStringList{"X", "Y", "Z"};
    auto& direction = AddField(info, "import-direction", "3 × 3 方向 · LPS", "matrix",
        "1 0 0\n0 1 0\n0 0 1");
    // 后端 directionLPS 契约为 9 个元素的 3×3 线性矩阵（Modules/DataTest.cpp:52、Support/JsonInput.cpp:96）。
    direction.matrixCount = 9;
    Q_UNUSED(direction);
    auto& reset = AddField(info, "reset-import-direction", "单位矩阵", "button");
    reset.bindKind = "localIdentity";
    reset.bindConstant = "import-direction";
    // 字段接入既有 Load 请求；类型写入 valueType，值类型已隐含小端，字节序不重复下发。
    auto& groups = spec.groups;
    Bind(groups, "import-mode", "Load", "importMode");
    Bind(groups, "import-file", "Load", "filePath");
    Bind(groups, "import-value-type", "Load", "valueType");
    Bind(groups, "import-dimension", "Load", "dimensions", "numbers3");
    IntegerValue(groups, "import-dimension");
    Bind(groups, "import-spacing", "Load", "spacingLPS", "numbers3");
    Bind(groups, "import-origin", "Load", "originLPS", "numbers3");
    Bind(groups, "import-direction", "Load", "directionLPS", "matrix");
    auto& run = AddFooter(spec.footer, "import-action", "导入并使用", true);
    run.action = "Load";
    // 导入是首个输入，不能走“需要已有输入”的业务输出采用路径。
    run.business = false;
    run.requires = QStringList{"import-file"};
    run.tooltip = "请先选择输入文件。";
    // 限流提示是常驻页脚 label：只在 Data.Load 被忙/会话状态阻断时显示；
    // 顶栏“打开”不在页面内禁用，用户仍可继续挑选文件或文件夹。
    ProtoFooter limitHint;
    limitHint.id = "import-limit-hint";
    limitHint.type = "label";
    limitHint.row = QString();
    spec.footer.append(limitHint);
    return spec;
}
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
        "目标姿态矩阵为确认时提交的 4×4 姿态预览（只读）。");
    Disable(groups, "pose-delta-matrix",
        "本次变换矩阵按位移与旋转合成，确认时并入目标姿态（只读）。");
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
    sourceField.placeholder = QStringLiteral("未选择（点击从场景选取）");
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
        roiField.placeholder = QStringLiteral("未选择（点击从场景选取）");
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
    run.tooltip = "参数须为有限数值；环中心留空时按数据截面中心自动估计。";
    run.when = WhenAny("artifact-methods", {"ring", "diffusion", "smooth"});
    auto& publish = AddFooter(spec.footer, "artifact-publish", "发布校正结果", false);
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
ProtoPageSpec BuildRoiSpec()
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
    Options(shape, {{"Box", "Box"}, {"RoundedRectangle", "圆角矩形"}, {"Cone", "圆锥"},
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
    auto& planeToSource = AddField(world, "roi-plane-to-source", "平面到源", "matrix",
        "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    planeToSource.matrixCount = 16;
    planeToSource.matrixFold = true;
    planeToSource.matrixAffine = true;
    planeToSource.when = WhenAny("roi-shape", {"RoundedRectangle", "EllipticCylinder", "Contour", "Brush"});
    auto& depth = AddField(world, "roi-depth", "深度 / mm", "vector", "", {"-0.5", "0.5"});
    depth.axisLabels = QStringList{"", ""};
    depth.when = WhenAny("roi-shape", {"RoundedRectangle", "EllipticCylinder", "Contour",
        "ProjectedContour", "Brush"});
    auto& sourceToView = AddField(world, "roi-source-to-view", "源到视图 4 × 4", "matrix",
        "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    sourceToView.matrixCount = 16;
    sourceToView.when = WhenIs("roi-shape", "ProjectedContour");
    auto& viewToClip = AddField(world, "roi-view-to-clip", "视图到裁剪矩阵", "matrix",
        "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    viewToClip.matrixCount = 16;
    viewToClip.when = WhenIs("roi-shape", "ProjectedContour");
    // 画笔路径按源坐标毫米逐点给出，与零件生长的种子行同一编辑形态。
    auto& brushPath = AddField(world, "roi-brush-path", "画笔路径 / 源坐标 mm", "seedrows", "brush");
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
    Options(outputMode, {{"CreateNew", "新建区域"}, {"UpdateTarget", "更新目标"}});
    outputMode.columns = 2;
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
    Options(morphKernel, {{"Sphere", "球 / 物理椭球核"}, {"Box", "立方体核"}});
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
    auto& componentConnectivity = AddField(operation, "roi-component-connectivity", "邻接方式", "modes", "Faces");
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
    auto& thresholdRange = AddField(operation, "roi-threshold-range", "闭区间灰度范围", "vector", "", {"0", "1"});
    thresholdRange.axisLabels = QStringList{"下限", "上限"};
    thresholdRange.when = thresholdWhen;
    // 连通生长：既支持旧的闭区间灰度生长，也支持参考灰度（Static/Dynamic/Adaptive）模式。
    const auto growWhen = WhenIs("roi-family", "grow");
    auto& growSeeds = AddField(operation, "roi-grow-seeds", "种子 / 源坐标 mm", "seedrows", "grow",
        {"0", "0", "0"});
    // 101 原型是单个 XYZ 种子，不是“添加/移除行”列表；规范文本仍保存在同名隐藏控件。
    growSeeds.singleRow = true;
    growSeeds.when = growWhen;
    auto& growConnectivity = AddField(operation, "roi-grow-connectivity", "邻接方式", "modes", "Faces");
    Options(growConnectivity, {{"Faces", "6 邻接"}, {"Full", "26 邻接"}});
    growConnectivity.columns = 2;
    growConnectivity.when = growWhen;
    // 未启用参考灰度生长时按闭区间灰度生长，使用这一对灰度上下限。
    auto& growRange = AddField(operation, "roi-grow-range", "闭区间灰度范围", "vector", "", {"0", "1"});
    growRange.axisLabels = QStringList{"下限", "上限"};
    growRange.when = growWhen;
    auto& growUseVg = AddField(operation, "roi-grow-use-vg", "启用参考灰度生长", "check", "false");
    growUseVg.when = growWhen;
    // 连通生长的三个子模式在 batch-11 中属于创建模式表（进阶 Static/Dynamic，高级 Adaptive），
    // 不再是参数区的一行下拉；值仍写 roi-grow-mode，family 由模式表联动为 grow。
    auto& growMode = AddField(operation, "roi-grow-mode", "", "modes", "");
    Options(growMode, {{"Static", "连通生长 Static"}, {"Dynamic", "连通生长 Dynamic"},
        {"Adaptive", "Adaptive"}});
    growMode.columns = 3;
    auto& growTolerance = AddField(operation, "roi-grow-tolerance", "数据集灰度范围容差 / %", "text", "25");
    growTolerance.when = growWhen;
    auto& growLimitRadius = AddField(operation, "roi-grow-limit-radius", "限制种子球半径", "check", "false");
    growLimitRadius.when = growWhen;
    auto& growMaxRadius = AddField(operation, "roi-grow-max-radius", "最大球半径 / mm", "text", "10");
    growMaxRadius.when = growWhen;
    auto& grow2d = AddField(operation, "roi-grow-2d", "仅指定索引切片", "check", "false");
    grow2d.when = growWhen;
    auto& growSlice = AddField(operation, "roi-grow-slice", "源索引切片 [轴, 索引]", "vector", "", {"2", "0"});
    growSlice.axisLabels = QStringList{"轴", "索引"};
    growSlice.when = growWhen;
    auto& growLocalRadius = AddField(operation, "roi-grow-local-radius", "自适应局部半径 / 体素", "text", "1");
    growLocalRadius.when = growWhen;
    auto& growStay = AddField(operation, "roi-grow-stay-roi", "限制在已有区域", "reference");
    growStay.placeholder = QStringLiteral("未选择（点击从场景选取）");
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
    adaptiveInput.placeholder = "自适应矩形需要平行源网格的盒形 ROI";
    adaptiveInput.kinds = "roi";
    adaptiveInput.trailingButton = "从场景选取";
    adaptiveInput.trailingAction = "pickReference";
    adaptiveInput.trailingConstant = "roi-adaptive-input";
    adaptiveInput.when = adaptiveWhen;
    auto& adaptiveMode = AddField(operation, "roi-adaptive-mode", "自适应类型", "modes", "AdaptiveRectangle");
    Options(adaptiveMode, {{"AdaptiveRectangle", "自适应矩形"}, {"AdaptivePolygon", "自适应多边形"},
        {"AdaptiveLine", "自适应线"}});
    adaptiveMode.columns = 3;
    adaptiveMode.checkMark = true;
    adaptiveMode.when = adaptiveWhen;
    const auto adaptiveRectWhen = QJsonObject{{"roi-family", "adaptive"},
        {"roi-adaptive-mode", "AdaptiveRectangle"}};
    auto& adaptiveIso = AddField(operation, "roi-adaptive-iso", "等值面灰度", "text", "0");
    adaptiveIso.when = adaptiveRectWhen;
    auto& adaptiveIterations = AddField(operation, "roi-adaptive-iterations", "边界搜索迭代次数", "text", "16");
    adaptiveIterations.when = adaptiveRectWhen;
    auto& adaptiveVoid = AddField(operation, "roi-adaptive-void", "跨越空隙尺度 / 体素", "text", "0");
    adaptiveVoid.when = adaptiveRectWhen;
    const auto adaptiveCurveWhen = QJsonObject{{"roi-family", "adaptive"},
        {"roi-adaptive-mode", QJsonArray{"AdaptivePolygon", "AdaptiveLine"}}};
    auto& adaptiveSearch = AddField(operation, "roi-adaptive-search", "边缘搜索距离 / mm", "text", "1.0");
    adaptiveSearch.when = adaptiveCurveWhen;
    auto& adaptiveEdge = AddField(operation, "roi-adaptive-edge", "物理灰度梯度阈值", "text", "0");
    adaptiveEdge.when = adaptiveCurveWhen;
    auto& adaptiveSmoothing = AddField(operation, "roi-adaptive-smoothing", "控制折线刚度（0 至 1）", "text", "0");
    adaptiveSmoothing.when = adaptiveCurveWhen;
    auto& adaptiveLineRadius = AddField(operation, "roi-adaptive-line-radius", "线半宽 / mm", "text", "0.5");
    adaptiveLineRadius.when = QJsonObject{{"roi-family", "adaptive"}, {"roi-adaptive-mode", "AdaptiveLine"}};
    // 暗裂纹：3D 种子驱动，按梯度结构张量判据分割暗裂纹。
    const auto crackWhen = WhenIs("roi-family", "crack");
    auto& crackSeeds = AddField(operation, "roi-crack-seeds", "种子 / 源坐标 mm", "seedrows", "crack");
    crackSeeds.when = crackWhen;
    auto& crackConnectivity = AddField(operation, "roi-crack-connectivity", "邻接方式", "modes", "Faces");
    Options(crackConnectivity, {{"Faces", "6 邻接"}, {"Full", "26 邻接"}});
    crackConnectivity.columns = 2;
    crackConnectivity.when = crackWhen;
    auto& crackType = AddField(operation, "roi-crack-type", "裂纹梯度准则", "modes", "Free");
    Options(crackType, {{"Free", "无方向限制"}, {"Planar", "面状裂纹"}, {"Linear", "线状裂纹"}});
    crackType.columns = 3;
    crackType.checkMark = true;
    crackType.when = crackWhen;
    auto& crackQuality = AddField(operation, "roi-crack-quality", "质量代价上限（项目归一化）", "text", "0.5");
    crackQuality.when = crackWhen;
    auto& crackLimitBox = AddField(operation, "roi-crack-limit-box", "限制裂纹索引框", "check", "false");
    crackLimitBox.when = crackWhen;
    auto& crackBounds = AddField(operation, "roi-crack-bounds",
        "索引框 [minX,maxX,minY,maxY,minZ,maxZ]", "vector", "", {"0", "1", "0", "1", "0", "1"});
    crackBounds.when = crackWhen;
    auto& crackSeedRoi = AddField(operation, "roi-crack-seed-roi", "裂纹种子区域", "reference");
    crackSeedRoi.placeholder = QStringLiteral("未选择（点击从场景选取）");
    crackSeedRoi.kinds = "roi";
    crackSeedRoi.trailingButton = "从场景选取";
    crackSeedRoi.trailingAction = "pickReference";
    crackSeedRoi.trailingConstant = "roi-crack-seed-roi";
    crackSeedRoi.readOnly = true;
    crackSeedRoi.inlineLabel = true;
    crackSeedRoi.when = crackWhen;
    // 表面选区：正式测定表面（含历史正式）派生体素 ROI；首版固定同源单位变换。
    const auto surfaceWhen = WhenIs("roi-family", "surface");
    auto& surfaceMesh = AddField(operation, "roi-surface-mesh", "正式表面", "reference", "surface");
    surfaceMesh.placeholder = "选择正式测定表面";
    surfaceMesh.kinds = "mesh";
    surfaceMesh.trailingButton = "从场景选取";
    surfaceMesh.trailingAction = "pickReference";
    surfaceMesh.trailingConstant = "roi-surface-mesh";
    surfaceMesh.when = surfaceWhen;
    auto& surfaceMode = AddField(operation, "roi-surface-mode", "选区方式", "modes", "Layer");
    Options(surfaceMode, {{"Layer", "表层"}, {"Interior", "内部"}});
    surfaceMode.columns = 2;
    surfaceMode.checkMark = true;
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
    auto& invertDomain = AddField(operation, "roi-invert-domain", "允许域 ROI", "reference");
    invertDomain.placeholder = QStringLiteral("未选择（点击从场景选取）");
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
    auto& transformMatrix = AddField(operation, "roi-transform-matrix", "源到目标 4 × 4", "matrix",
        "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    transformMatrix.matrixCount = 16;
    transformMatrix.when = transformWhen;
    auto& transformTarget = AddField(operation, "roi-transform-target", "目标源修订", "reference");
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
    auto& transformLabelPolicy = AddField(operation, "roi-transform-label-policy", "标签策略", "modes", "BinaryOne");
    Options(transformLabelPolicy, {{"BinaryOne", "二值"}, {"PreserveSourceLabels", "保留源标签"}});
    transformLabelPolicy.columns = 2;
    transformLabelPolicy.when = transformWhen;
    auto& transformGeometryPolicy = AddField(operation, "roi-transform-geometry-policy", "几何策略", "modes", "Legacy");
    Options(transformGeometryPolicy, {{"Legacy", "Legacy"}, {"ReencodeRepresentableV1", "Reencode"}});
    transformGeometryPolicy.columns = 2;
    transformGeometryPolicy.when = transformWhen;
    auto& transformDomainPolicy = AddField(operation, "roi-transform-domain-policy", "域策略", "modes", "Legacy");
    Options(transformDomainPolicy, {{"Legacy", "Legacy"}, {"InverseMappedSourceV1", "InverseMapped"}});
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
    Options(boundaryDisplay, {{"Default", "原型默认"}, {"AllOnTop", "边界始终置顶"}, {"Off", "关闭边界"}});
    boundaryDisplay.columns = 3;
    // 节点局部源域（高级）：范围 + 源到索引矩阵；应用按钮提交到选区根节点。
    auto& domainGroup = AddGroup(spec.groups, {}, WhenIs("roi-task", "edit"));
    auto& domainExtent = AddField(domainGroup, "roi-domain-extent", "范围 [minX,maxX,minY,maxY,minZ,maxZ]", "text", "0,0,0,0,0,0");
    domainExtent.when = WhenAny("roi-task", {"edit"});
    domainExtent.hidden = true;
    auto& domainMatrix = AddField(domainGroup, "roi-domain-source-to-index", "源到索引 4 × 4", "matrix",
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
    shapeField.checkMark = true;
    shapeField.columns = 3;
    auto toolField = takeField("roi-tool");
    toolField.label.clear();
    toolField.checkMark = true;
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
    modeGrid.fields << modeGridField << shapeField << toolField << growModeField << familyField;

    // 输出方式在旧运算组内，必须在拆分前取出；否则会被当作创建参数留在模式表下。
    auto outputField = takeField("roi-output-mode");
    outputField.hidden = false;
    outputField.checkMark = true;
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
                    field.checkMark = true;
                    field.subMode = true;
                } else if (field.id == "roi-morph-operation"
                    || field.id == "roi-component-operation") {
                    field.label.clear();
                    field.checkMark = true;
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
    combineField.checkMark = true;
    combineField.when = WhenAny("roi-task", {"create", "edit", "operation"});
    ProtoGroup combineGroupVisible;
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

    ProtoGroup operationGrid;
    ProtoField opCaption;
    opCaption.id = "roi-op-caption";
    opCaption.label = QStringLiteral("ROI 运算");
    opCaption.type = "label";
    operationGrid.fields << opCaption;
    // 只读状态行：树端“设置为 ROI 输入”的当前运算输入及显式主 ROI；
    // 不恢复已废弃的 roi-operand-a/b 输入框，也不新增选择入口。
    ProtoField opInputSummary;
    opInputSummary.id = "roi-op-input-summary";
    opInputSummary.type = "label";
    opInputSummary.text = QStringLiteral("当前运算输入：未设置");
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
    opFamily.checkMark = true;
    operationGrid.fields << opFamily;
    ProtoField invertOp;
    invertOp.id = "roi-invert-operation";
    invertOp.type = "modes";
    invertOp.text = "invert";
    invertOp.options = {{"invert", "反选"}};
    invertOp.columns = 1;
    invertOp.fixedColumns = true;
    invertOp.when = WhenIs("roi-op-family", "invert");
    invertOp.checkMark = true;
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
    transformOp.checkMark = true;
    transformOp.subMode = true;
    operationGrid.fields << transformOp;
    operationGrid.fields << operationParams;

    ProtoGroup creationGroup;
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
    targetDerive.label = QStringLiteral("派生");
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
    spec.groups << tierGroupCopy << displayGroupCopy << modeGrid << combineGroupVisible << creationGroup
                << operationGrid << outputGroup << targetGroup << worldGroup;
    if (!toolParamsGroup.fields.isEmpty()) spec.groups << toolParamsGroup;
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
    cancel.tooltip = "取消本次草稿并恢复原值。";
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
    region.placeholder = QStringLiteral("未选择（点击从场景选取）");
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
    auto& saveRoi = AddFooter(spec.footer, "crop-save-roi", "保存为区域", false, "crop-draft-row");
    saveRoi.tooltip = "把已确认的裁切结果保存为区域（ROI）。";
    return spec;
}
ProtoPageSpec BuildSurfaceSpec()
{
    ProtoPageSpec spec;
    spec.id = "surface";
    spec.title = "表面测定";
    // I-16 阶段 A：正式结果选择；选项由运行时按 DataGraph 正式表面发布顺序填充，
    // 选择身份用 dataRevision，历史选择只读，不改变 active 绑定。
    auto& resultGroup = AddGroup(spec.groups, "表面结果");
    // 顶部两行状态小字不占版面；标签仍保留在控件树中供状态同步与无障碍描述。
    resultGroup.hidden = true;
    auto& resultState = AddField(resultGroup, "surface-result-state", "", "label", "尚未生成正式表面");
    resultState.hidden = true;
    // 显示完成态单独一行：分批渐进载入/完整显示就绪/显示失败与业务结果状态分开呈现。
    auto& displayState = AddField(resultGroup, "surface-display-state", "", "label", "显示：—");
    displayState.hidden = true;
    auto& gray = AddGroup(spec.groups, "灰度模式");
    AddField(gray, "surface-source-label", "阈值来源", "label");
    AddField(gray, "surface-preview-contour", "预览阈值截线", "check", "false");
    auto& source = AddField(gray, "surface-source", "", "modes", "auto");
    Options(source, {{"auto", "自动估计"}, {"manual", "手动设置"}, {"roiSamples", "样本 ROI 定阈值"}});
    source.columns = 3;
    // 样本阈值：背景/材料各取一个场景 ROI 的灰度均值定 ISO50；两项都必须由场景选取。
    auto& samples = AddGroup(spec.groups, "样本阈值", WhenIs("surface-source", "roiSamples"));
    auto& backgroundRoi = AddField(samples, "surface-bg-roi", "背景样本 ROI", "reference");
    backgroundRoi.placeholder = QStringLiteral("未选择（点击从场景选取）");
    backgroundRoi.kinds = "roi";
    backgroundRoi.trailingButton = QStringLiteral("从场景选取");
    backgroundRoi.trailingAction = QStringLiteral("pickReference");
    backgroundRoi.trailingConstant = QStringLiteral("surface-bg-roi");
    auto& materialRoi = AddField(samples, "surface-mat-roi", "材料样本 ROI", "reference");
    materialRoi.placeholder = QStringLiteral("未选择（点击从场景选取）");
    materialRoi.kinds = "roi";
    materialRoi.trailingButton = QStringLiteral("从场景选取");
    materialRoi.trailingAction = QStringLiteral("pickReference");
    materialRoi.trailingConstant = QStringLiteral("surface-mat-roi");
    // 图册手动模式不显示分组标题，直接接“初始 ISO”与并列的背景/材料灰度。
    auto& manual = AddGroup(spec.groups, {}, WhenIs("surface-source", "manual"));
    AddField(manual, "surface-iso", "初始 ISO", "text").placeholder = "未指定";
    auto& low = AddField(manual, "surface-low", "背景灰度", "text");
    low.row = "surface-gray-row";low.placeholder = "未指定";
    auto& high = AddField(manual, "surface-high", "材料灰度", "text");
    high.row = "surface-gray-row";high.placeholder = "未指定";
    auto& componentsGroup = AddGroup(spec.groups, "连通部分");
    AddField(componentsGroup, "surface-components-label", "保留范围", "label");
    auto& components = AddField(componentsGroup, "surface-components", "", "modes", "All");
    Options(components, {{"All", "全部"}, {"Largest", "最大部分"}, {"Seeded", "点选部分"}});
    components.columns = 3;
    // F2：后端有 Seeded + seedModelPoint，但当前 UI 无 3D 模型点拾取；入口保留但不可选，
    // 不呈现为已选中；种子/拾取字段继续禁用（见下方 Disable），原因只放 tooltip。
    components.disabledOptions = QStringList{"Seeded"};
    components.disabledOptionReason =
        QStringLiteral("后端支持点选部分（Seeded + seedModelPoint），但当前 UI 没有 3D 模型点拾取；该模式暂不可用。");
    AddField(componentsGroup, "surface-minimum", "最小封闭部分 / 体素", "text", "0");
    auto& seed = AddField(componentsGroup, "surface-seed-point", "拾取位置 / 模型长度单位", "vector",
        "", {"", "", ""});
    seed.when = WhenIs("surface-components", "Seeded");
    seed.axisLabels = QStringList{"X", "Y", "Z"};
    auto& pick = AddField(componentsGroup, "surface-pick-point", "从视图拾取位置", "button");
    pick.when = WhenIs("surface-components", "Seeded");
    auto& regionGroup = AddGroup(spec.groups, "表面选区");
    auto& region = AddField(regionGroup, "surface-region", "表面选区 ROI", "reference");
    region.placeholder = QStringLiteral("未选择（点击从场景选取）");
    region.kinds = "roi";
    region.trailingButton = "从场景选取";
    region.trailingAction = "pickReference";
    region.trailingConstant = "surface-region";
    // ROI 作用方式：只裁切完整表面（表面选区裁片）或从选区起轮廓后做局部表面测定。
    // 局部模式才显示搜索距离；显式 0 合法（紧贴 ROI），未填时下发 null 按 4 体素默认。
    auto& roiUsage = AddField(regionGroup, "surface-roi-mode", "ROI 作用方式", "modes", "SelectionOnly");
    // 两个选项必须在按钮上就能区分结果：裁片保留完整表面并把选区橙色高亮；
    // 局部表面只生成 ROI 邻域网格。
    Options(roiUsage, {{"SelectionOnly", "裁片（完整表面）"}, {"LocalSurface", "局部表面（起轮廓）"}});
    roiUsage.columns = 2;
    auto& searchDistance = AddField(regionGroup, "surface-search-distance", "局部搜索距离 / mm", "text");
    searchDistance.placeholder = QStringLiteral("默认（4 体素）");
    searchDistance.when = WhenIs("surface-roi-mode", "LocalSurface");
    // 后端把 analysisRoi 作为“完整表面上的选片”，网格点数仍是完整表面；选区面积/选区网格
    // 来自 selectedAreaMM2/selectionMesh，单独显示，避免用户误以为点数应缩小。
    AddField(regionGroup, "surface-selection-summary", "选区结果", "label", "未选择选区");
    auto& exportGroup = AddGroup(spec.groups, "采样与文件导出", {}, true);
    AddField(exportGroup, "surface-visible", "显示当前表面", "check", "true");
    AddField(exportGroup, "surface-objects", "查看连通对象", "button");
    // 图册的“采样数量”在后端没有对应导出参数（ExportNominalMeshFixture 不接收采样数量），
    // 保留会形成永远禁用的无效控件；按用户要求隐藏该字段。
    AddField(exportGroup, "surface-export-path", "导出文件", "text", "surface.ply");
    auto& exportMatrix = AddField(exportGroup, "surface-export-matrix", "4 × 4 网格变换", "matrix",
        "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    exportMatrix.matrixCount = 16;
    AddField(exportGroup, "surface-selection-only", "仅当前选择", "check", "true");
    AddField(exportGroup, "surface-export", "导出", "button");
    auto& groups = spec.groups;
    // 初始 ISO 为空表示采用自动估计；一旦填写就按 JSON 数字提交，不能以字符串下发。
    Bind(groups, "surface-iso", "GlobalAutomatic", "initialIsoValue", "number");
    Bind(groups, "surface-low", "GlobalAutomatic", "materialRange", "rangeLow");
    Bind(groups, "surface-high", "GlobalAutomatic", "materialRange", "rangeHigh");
    Bind(groups, "surface-components", "GlobalAutomatic", "componentSelection", "string");
    Bind(groups, "surface-seed-point", "GlobalAutomatic", "seedModelPoint", "numbers3");
    Disable(groups, "surface-seed-point",
        "Host 只提供 SurfaceObjectPickModeRequest（表面对象选择），没有 3D 模型点拾取请求；拾取位置只能手工输入。");
    Disable(groups, "surface-pick-point",
        "Host 没有 3D 点拾取请求；该按钮保持禁用，须在拾取位置字段手工输入 X/Y/Z。");
    Bind(groups, "surface-minimum", "GlobalAutomatic", "minimumObjectVoxels", "u64string");
    Bind(groups, "surface-region", "GlobalAutomatic", "analysisRoi", "string");
    // Track 3 跨轨锁定键：样本 ROI、ROI 作用方式与局部搜索距离（大写 MM）。
    Bind(groups, "surface-bg-roi", "GlobalAutomatic", "backgroundSampleRoi", "string");
    Bind(groups, "surface-mat-roi", "GlobalAutomatic", "materialSampleRoi", "string");
    Bind(groups, "surface-roi-mode", "GlobalAutomatic", "roiUsage", "string");
    Bind(groups, "surface-search-distance", "GlobalAutomatic", "searchDistanceMM", "number");
    if (auto* field = FindField(groups, "surface-visible")) {
        field->bindAction = "Visibility";
        field->bindPath = "isVisible";
        field->bindKind = "boolAction";
    }
    if (auto* field = FindField(groups, "surface-objects")) field->bindAction = "ReadObjects";
    Bind(groups, "surface-export-path", "ExportNominalMeshFixture", "outputPath", "string");
    Bind(groups, "surface-export-matrix", "ExportNominalMeshFixture", "transform", "matrix");
    Bind(groups, "surface-selection-only", "ExportNominalMeshFixture", "selectionOnly", "bool");
    if (auto* field = FindField(groups, "surface-export")) field->bindAction = "ExportNominalMeshFixture";
    auto& run = AddFooter(spec.footer, "surface-run", "生成表面", true);
    run.action = "GlobalAutomatic";
    run.business = true;
    // 预览不形成 ROI；正式表面仅由对象树“生成 ROI…”进入树端预填，页面高级档不再提供表面选区。
    // 整数类控件：最小封闭部分按体素计数。
    IntegerValue(groups, "surface-minimum");
    return spec;
}
ProtoPageSpec BuildPartSpec()
{
    ProtoPageSpec spec;
    spec.id = "part";
    spec.title = "零件分割";
    auto& tabs = AddGroup(spec.groups, {});
    auto& tab = AddField(tabs, "part-tabs", "", "modes", "segment");
    Options(tab, {{"segment", "分割"}, {"edit", "零件编辑"}});
    tab.columns = 2;
    // 与 ROI/裁切同一套可取消互斥勾选：再次点击已选项回到中性，不自动回退上一项。
    tab.cancellable = true;
    auto& segment = AddGroup(spec.groups, {}, WhenIs("part-tabs", "segment"));
    AddField(segment, "part-threshold", "分割灰度阈值", "text");
    AddField(segment, "part-minimum", "最小零件体素数", "text", "1");
    auto& edit = AddGroup(spec.groups, {}, WhenIs("part-tabs", "edit"));
    // 目标零件从当前零件目录选择（列目录中的零件）；协议提交零件绑定的完整引用，
    // 不依赖“目录唯一选择”哨兵，避免多选时误提交到错误目标。
    auto& target = AddField(edit, "part-target", "目标零件", "partselect");
    target.placeholder = "未选择";
    auto& tools = AddField(edit, "part-tools", "", "modes", "paint");
    Options(tools, {{"paint", "涂绘"}, {"erase", "擦除"}, {"fill", "填充"}, {"island", "孤岛"},
        {"grow", "生长"}, {"split", "拆分"}, {"merge", "合并"}, {"remove", "删除"}});
    tools.columns = 3;
    // 工具组可取消：再次点击已选工具退出到中性，切换工具由互斥勾选保证只留一个。
    tools.cancellable = true;
    const auto editTool = [](const QJsonArray& tools) { return QJsonObject{{"part-tabs", "edit"}, {"part-tools", tools}}; };
    auto& brush = AddGroup(spec.groups, {}, editTool(QJsonArray{"paint", "erase"}));
    auto& radius = AddField(brush, "part-brush-radius", "笔刷半径 / mm", "text", "1");
    radius.row = "part-brush-row";
    auto& point = AddField(brush, "part-brush-point", "笔刷点 / mm", "vector", "", {"", "", ""});
    point.row = "part-brush-row";point.axisLabels = QStringList{"X", "Y", "Z"};
    auto& fillGroup = AddGroup(spec.groups, {}, editTool(QJsonArray{"fill"}));
    auto& fillSeed = AddField(fillGroup, "part-fill-seed", "填充种子 / 体素索引", "vector", "", {"", "", ""});
    fillSeed.axisLabels = QStringList{"X", "Y", "Z"};
    auto& islandGroup = AddGroup(spec.groups, {}, editTool(QJsonArray{"island"}));
    AddField(islandGroup, "part-island-min", "最小连通块体素数", "text", "1");
    auto& growGroup = AddGroup(spec.groups, {}, editTool(QJsonArray{"grow"}));
    // 图册要求按种子逐行编辑（X/Y/Z + 移除，可添加）；行内值序列化为既有的 seedList 文本。
    AddField(growGroup, "part-grow-seeds", "生长种子 / 体素索引", "seedrows", "grow");
    auto& growMin = AddField(growGroup, "part-grow-min", "灰度下限（存储值）", "text", "0");
    growMin.row = "part-grow-range";
    auto& growMax = AddField(growGroup, "part-grow-max", "灰度上限（存储值）", "text", "1");
    growMax.row = "part-grow-range";
    auto& splitGroup = AddGroup(spec.groups, {}, editTool(QJsonArray{"split"}));
    AddField(splitGroup, "part-split-seeds", "拆分种子 / 体素索引与子序号", "seedrows", "split");
    auto& mergeGroup = AddGroup(spec.groups, {}, editTool(QJsonArray{"merge"}));
    AddField(mergeGroup, "part-merge-parts", "待合并零件", "multiparts");
    auto& scope = AddGroup(spec.groups, "修改范围", WhenIs("part-tabs", "edit"));
    auto& editRoi = AddField(scope, "part-edit-roi", "编辑范围 ROI", "reference");
    editRoi.kinds = "roi";editRoi.placeholder = QStringLiteral("未选择（点击从场景选取）");
    editRoi.trailingButton = QStringLiteral("从场景选取");
    editRoi.trailingAction = QStringLiteral("pickReference");
    editRoi.trailingConstant = QStringLiteral("part-edit-roi");
    auto& protectRoi = AddField(scope, "part-protection-roi", "保护范围 ROI", "reference");
    protectRoi.kinds = "roi";protectRoi.placeholder = QStringLiteral("未选择（点击从场景选取）");
    protectRoi.trailingButton = QStringLiteral("从场景选取");
    protectRoi.trailingAction = QStringLiteral("pickReference");
    protectRoi.trailingConstant = QStringLiteral("part-protection-roi");
    AddField(scope, "part-protected-parts", "保护零件", "multiparts");
    AddField(scope, "part-background-allowed", "允许覆盖背景", "check", "true");
    AddField(scope, "part-overwrite-parts", "允许覆盖的零件", "multiparts");
    auto& groups = spec.groups;
    Bind(groups, "part-threshold", "Start", "threshold", "number");
    Bind(groups, "part-minimum", "Start", "minPartVoxels", "u64string");
    Bind(groups, "part-target", "Paint|Erase|Fill|Island|Grow|Split|Remove", "target", "partTarget");
    Bind(groups, "part-brush-radius", "Paint|Erase", "radiusMM", "number");
    Bind(groups, "part-brush-point", "Paint|Erase", "sourcePointsMM", "pointList");
    Bind(groups, "part-fill-seed", "Fill", "seed", "numbers3");
    Bind(groups, "part-island-min", "Island", "minIslandVoxels", "u64string");
    Bind(groups, "part-grow-seeds", "Grow", "seeds", "seedList");
    Bind(groups, "part-grow-min", "Grow", "minimum", "number");
    Bind(groups, "part-grow-max", "Grow", "maximum", "number");
    Bind(groups, "part-split-seeds", "Split", "seeds", "splitSeeds");
    Bind(groups, "part-merge-parts", "Merge", "parts", "partRefs");
    Bind(groups, "part-edit-roi", "Paint|Erase|Fill|Island|Grow|Split|Merge|Remove", "editRoi", "string");
    Bind(groups, "part-protection-roi", "Paint|Erase|Fill|Island|Grow|Split|Merge|Remove", "protectionRoi", "string");
    Bind(groups, "part-protected-parts", "Paint|Erase|Fill|Island|Grow|Split|Merge|Remove", "protectedParts", "partRefs");
    Bind(groups, "part-background-allowed", "Paint|Grow", "isBackgroundAllowed", "bool");
    Bind(groups, "part-overwrite-parts", "Paint|Grow", "overwriteParts", "partRefs");
    auto& run = AddFooter(spec.footer, "part-start", "开始分割", true);
    run.action = "Start";
    run.business = true;
    run.when = WhenIs("part-tabs", "segment");
    auto& preview = AddFooter(spec.footer, "part-preview", "预览修改", true);
    preview.action = "Paint";
    preview.business = false;
    preview.extra = QJsonObject{{"__fromField", "part-tools"},
        {"__map", QJsonObject{{"paint", "Paint"}, {"erase", "Erase"}, {"fill", "Fill"}, {"island", "Island"},
            {"grow", "Grow"}, {"split", "Split"}, {"merge", "Merge"}, {"remove", "Remove"}}}};
    preview.when = WhenIs("part-tabs", "edit");
    auto& apply = AddFooter(spec.footer, "part-commit", "应用修改", false);
    apply.action = "Commit";
    apply.business = false;
    apply.when = WhenIs("part-tabs", "edit");
    auto& cancel = AddFooter(spec.footer, "part-discard", "取消修改", false);
    cancel.action = "Discard";
    cancel.business = false;
    cancel.when = WhenIs("part-tabs", "edit");
    // 整数类控件：最小体素数、最小连通块体素数、填充种子体素索引。
    IntegerValue(groups, "part-minimum");
    IntegerValue(groups, "part-island-min");
    IntegerValue(groups, "part-fill-seed");
    return spec;
}
ProtoPageSpec BuildWallSpec()
{
    ProtoPageSpec spec;
    spec.id = "wall";
    spec.title = "壁厚";
    auto& tabs = AddGroup(spec.groups, {});
    auto& tab = AddField(tabs, "wall-tabs", "", "modes", "compute");
    Options(tab, {{"compute", "计算"}, {"evaluate", "评价与显示"}});
    tab.columns = 2;
    auto& compute = AddGroup(spec.groups, {}, WhenIs("wall-tabs", "compute"));
    AddField(compute, "wall-source-label", "灰度数据", "label");
    auto& source = AddField(compute, "wall-source", "", "reference", "current");
    source.placeholder = "当前输入";
    source.trailingButton = "从场景选取";
    source.trailingAction = "pickReference";
    source.kinds = "data";
    AddField(compute, "wall-label-ref-label", "零件分割结果", "label");
    auto& labels = AddField(compute, "wall-label-ref", "", "reference", "parts");
    labels.placeholder = "当前零件标签";
    labels.trailingButton = "从场景选取";
    labels.trailingAction = "pickReference";
    labels.kinds = "labels";
    auto& materialLabel = AddField(compute, "wall-material-label", "参与测厚的标签", "label");
    materialLabel.indent = true;
    auto& material = AddField(compute, "wall-material", "", "modes", "all");
    Options(material, {{"all", "全部非零标签"}, {"selected", "指定标签编号"}});
    material.columns = 2;
    material.indent = true;
    auto& labelIds = AddField(compute, "wall-labels", "标签编号", "text");
    labelIds.when = WhenIs("wall-material", "selected");
    labelIds.indent = true;
    AddField(compute, "wall-mesh-label", "测厚表面", "label");
    auto& mesh = AddField(compute, "wall-mesh", "", "reference", "surface");
    mesh.placeholder = "当前有效测量表面";
    mesh.trailingButton = "从场景选取";
    mesh.trailingAction = "pickReference";
    mesh.kinds = "mesh";
    auto& threshold = AddGroup(spec.groups, "材料灰度阈值（存储值）", WhenIs("wall-tabs", "compute"));
    AddField(threshold, "wall-threshold", "", "text", "");
    auto& parameters = AddGroup(spec.groups, "测厚参数", WhenIs("wall-tabs", "compute"));
    auto& distance = AddField(parameters, "wall-distance", "最大测量距离 / mm", "text", "1");
    distance.row = "wall-distance-row";
    auto& spacing = AddField(parameters, "wall-spacing", "采样间距 / mm", "text", "0.1");
    spacing.row = "wall-distance-row";
    auto& evaluate = AddGroup(spec.groups, "壁厚结果", WhenIs("wall-tabs", "evaluate"));
    auto& result = AddField(evaluate, "wall-current-result", "壁厚结果", "reference", "current");
    result.placeholder = "当前业务结果";
    result.kinds = "analysis";
    // 图例开关是显示参数；勾选/取消即发送 SetDisplay.hasLegend，不改变结果生成流程。
    AddField(evaluate, "wall-has-legend", "显示图例", "check", "true");
    AddField(evaluate, "wall-edit-colors", "编辑色标…", "button").bindKind = "colorEditor";
    AddField(evaluate, "wall-locate", "定位最薄处", "button");
    auto& tolerance = AddGroup(spec.groups, "公差评价", WhenIs("wall-tabs", "evaluate"));
    AddField(tolerance, "wall-lower", "合格厚度下限 / mm", "text", "0");
    AddField(tolerance, "wall-upper", "合格厚度上限 / mm", "text", "1");
    auto& statistics = AddGroup(spec.groups, "统计条件", WhenIs("wall-tabs", "evaluate"), true);
    AddField(statistics, "wall-hist-low", "直方图下限 / mm", "text", "0");
    AddField(statistics, "wall-hist-high", "直方图上限 / mm", "text", "1");
    AddField(statistics, "wall-bins", "区间数", "text", "32");
    AddField(statistics, "wall-min-area", "最小区域面积 / mm²", "text", "0");
    auto& groups = spec.groups;
    Bind(groups, "wall-source", "Start", "source", "string");
    Bind(groups, "wall-label-ref", "Start", "labels", "string");
    Bind(groups, "wall-labels", "Start", "materialLabels", "csv");
    Bind(groups, "wall-mesh", "Start", "mesh", "string");
    Bind(groups, "wall-threshold", "Start", "materialThreshold", "number");
    Bind(groups, "wall-distance", "Start", "maxDistance", "positive");
    Bind(groups, "wall-spacing", "Start", "sampleSpacing", "positive");
    // 结果引用接既有 Result 观察动作；显式选择后评价/定位都针对该结果。
    Bind(groups, "wall-current-result", "Result", "result", "string");
    if (auto* field = FindField(groups, "wall-current-result")) field->applyOnChange = true;
    Bind(groups, "wall-has-legend", "SetDisplay", "hasLegend", "bool");
    if (auto* field = FindField(groups, "wall-has-legend")) field->applyOnChange = true;
    Bind(groups, "wall-lower", "SetEvaluation", "lower", "number");
    Bind(groups, "wall-upper", "SetEvaluation", "upper", "presenceNumber");
    Bind(groups, "wall-hist-low", "SetEvaluation", "histogramRange", "rangeLow");
    Bind(groups, "wall-hist-high", "SetEvaluation", "histogramRange", "rangeHigh");
    Bind(groups, "wall-bins", "SetEvaluation", "histogramBins", "integer");
    Bind(groups, "wall-min-area", "SetEvaluation", "minRegionArea", "nonnegative");
    if (auto* field = FindField(groups, "wall-locate")) field->bindAction = "LocateMinimum";
    auto& run = AddFooter(spec.footer, "wall-run", "开始测厚", true);
    run.action = "Start";
    run.business = true;
    run.when = WhenIs("wall-tabs", "compute");
    auto& evaluateButton = AddFooter(spec.footer, "wall-evaluate", "更新评价", true);
    evaluateButton.action = "SetEvaluation";
    evaluateButton.business = false;
    evaluateButton.when = WhenIs("wall-tabs", "evaluate");
    // 整数类控件：直方图区间数。
    IntegerValue(groups, "wall-bins");
    return spec;
}
ProtoPageSpec BuildGapSpec()
{
    ProtoPageSpec spec;
    spec.id = "gap";
    spec.title = "孔隙";
    auto& tabs = AddGroup(spec.groups, {});
    auto& tab = AddField(tabs, "gap-tabs", "", "modes", "detect");
    Options(tab, {{"detect", "检测"}, {"results", "结果与统计"}});
    tab.columns = 2;
    auto& input = AddGroup(spec.groups, {}, WhenIs("gap-tabs", "detect"));
    AddField(input, "gap-source-label", "灰度数据", "label");
    auto& source = AddField(input, "gap-source", "", "reference", "current");
    source.placeholder = "当前输入";
    source.kinds = "data";
    AddField(input, "gap-use-detection-region", "按 ROI 筛选孔隙（默认仅保留 ROI 内）", "check", "false");
    auto& detectionRoi = AddField(input, "gap-detection-roi", "孔隙筛选 ROI", "reference");
    detectionRoi.placeholder = QStringLiteral("未选择（点击从场景选取）");
    detectionRoi.when = WhenIs("gap-use-detection-region", "true");
    // 与 surface-region 同源：kinds=roi 才会在 RefreshReferences 填充会话 ROI；
    // 缺 trailing* 时页面上没有“从场景选取”，只能手输引用（DEF-3H-01）。
    detectionRoi.kinds = "roi";
    detectionRoi.trailingButton = "从场景选取";
    detectionRoi.trailingAction = "pickReference";
    detectionRoi.trailingConstant = "gap-detection-roi";
    // 检测 ROI 默认走“仅保留 ROI 内”：相交 1 体素即保留整孔会让穿过 ROI 的
    // 巨型连通腔把 ROI 外几何（瓶盖/瓶底）一并带出。整孔保留作为显式选项。
    auto& detectionPolicy = AddField(input, "gap-detection-policy", "ROI 筛选方式", "combo", "InsideOnly");
    Options(detectionPolicy, {{"InsideOnly", "仅保留 ROI 内孔隙（推荐）"}, {"WholeIfIntersects", "保留与 ROI 相交的整孔"}});
    detectionPolicy.when = WhenIs("gap-use-detection-region", "true");
    auto& thresholdGroup = AddGroup(spec.groups, "检测阈值", WhenIs("gap-tabs", "detect"));
    auto& threshold = AddField(thresholdGroup, "gap-threshold-slider", "阈值", "slider");
    threshold.row = "gap-threshold-row";
    threshold.indent = true;
    threshold.minimum = 0;
    threshold.maximum = 1;
    auto& ratio = AddField(thresholdGroup, "gap-ratio", "比例", "text");
    ratio.row = "gap-threshold-row";
    ratio.indent = true;
    auto& absolute = AddField(thresholdGroup, "gap-absolute", "绝对值", "text");
    absolute.row = "gap-threshold-row";
    absolute.indent = true;
    auto& background = AddField(thresholdGroup, "gap-background", "背景灰度均值", "text");
    background.row = "gap-mean-row";
    background.indent = true;
    auto& material = AddField(thresholdGroup, "gap-material", "材料灰度均值", "text");
    material.row = "gap-mean-row";
    material.indent = true;
    AddField(thresholdGroup, "gap-filter", "按最小体积过滤", "check", "false");
    auto& minimum = AddField(thresholdGroup, "gap-minimum", "最小体积 / mm³", "text", "0");
    minimum.when = WhenIs("gap-filter", "true");
    auto& results = AddGroup(spec.groups, "检测结果", WhenIs("gap-tabs", "results"));
    // 结果目录从当前会话的正式孔隙结果目录（result-set 数据）中选择；运行时填充。
    auto& resultDir = AddField(results, "gap-result-dir", "孔隙结果", "combo");
    resultDir.placeholder = "当前结果";
    AddField(results, "gap-result-count", "0 个目录对象", "label");
    // 统计口径来源与实际生效范围：结果是否按 ROI 筛选、评价体素和正式孔隙数一眼可见。
    AddField(results, "gap-statistics-summary", "尚无统计范围", "label");
    // 显隐开关反映叠加层实际状态；取消勾选只隐藏，不结束分析会话，切页也不会私自重开。
    AddField(results, "gap-result-visible", "显示孔隙叠加", "check", "true");
    // 图例开关是显示参数；勾选/取消即发送 SetDisplay.hasLegend，不改变检测流程。
    AddField(results, "gap-has-legend", "显示图例", "check", "true");
    AddField(results, "gap-edit-colors", "编辑色标…", "button").bindKind = "colorEditor";
    auto& defectRow = AddField(results, "gap-defect-label", "本页孔隙编号", "label");
    defectRow.row = "gap-defect-row";
    auto& defect = AddField(results, "gap-defect", "孔隙编号", "text", "1");
    defect.row = "gap-defect-row";
    auto& locate = AddField(results, "gap-locate", "定位切片", "button");
    locate.row = "gap-defect-buttons";
    auto& select = AddField(results, "gap-select", "选择", "button");
    select.row = "gap-defect-buttons";
    auto& isolate = AddField(results, "gap-isolate", "隔离", "button");
    isolate.row = "gap-defect-buttons";
    auto& clear = AddField(results, "gap-clear-selection", "清除选择 / 隔离", "button");
    clear.alignLeft = true;
    AddField(results, "gap-pick", "拾取孔隙", "check", "false");
    AddField(results, "gap-selection-state", "未选择孔隙", "label");
    auto& clearResult = AddField(results, "gap-clear-result", "清除孔隙结果…", "button");
    clearResult.alignLeft = true;
    auto& prevPage = AddField(results, "gap-prev-page", "上一页", "button");
    prevPage.row = "gap-pager";
    auto& pageLabel = AddField(results, "gap-page-label", "第 0 / 0 页", "label");
    pageLabel.row = "gap-pager";
    auto& nextPage = AddField(results, "gap-next-page", "下一页", "button");
    nextPage.row = "gap-pager";
    auto& scope = AddGroup(spec.groups, "统计范围", WhenIs("gap-tabs", "results"));
    auto& scopeMode = AddField(scope, "gap-scope", "", "modes", "all");
    Options(scopeMode, {{"all", "全部检测范围"}, {"roi", "指定 ROI"}});
    scopeMode.columns = 2;
    auto& evaluationRoi = AddField(scope, "gap-evaluation-roi", "统计范围 ROI", "reference");
    evaluationRoi.placeholder = QStringLiteral("未选择（点击从场景选取）");
    evaluationRoi.when = WhenIs("gap-scope", "roi");
    evaluationRoi.kinds = "roi";
    evaluationRoi.trailingButton = "从场景选取";
    evaluationRoi.trailingAction = "pickReference";
    evaluationRoi.trailingConstant = "gap-evaluation-roi";
    // 提交值必须是后端枚举名（GapTest.cpp:45、GapHostTypes.h），显示文案保持中文。
    auto& policy = AddField(scope, "gap-policy", "统计口径", "combo", "WholeIfIntersects");
    Options(policy, {{"WholeIfIntersects", "相交则整个孔隙"}, {"InsideOnly", "仅计算 ROI 内交集"}});
    auto& groups = spec.groups;
    Bind(groups, "gap-has-legend", "SetDisplay", "hasLegend", "bool");
    if (auto* field = FindField(groups, "gap-has-legend")) field->applyOnChange = true;
    Bind(groups, "gap-detection-roi", "Start", "detectionRoi", "string");
    // 检测 ROI 的筛选口径随 Start 下发；未选 ROI 时后端忽略该策略。
    Bind(groups, "gap-detection-policy", "Start", "roiPolicy", "string");
    // 统计现有结果同样需要当前阈值口径；只绑 Start 会让 Evaluate 丢参。
    Bind(groups, "gap-ratio", "Start|Evaluate", "dataRangeRatio", "ratio");
    Bind(groups, "gap-absolute", "Start|Evaluate", "absoluteIsoValue", "number");
    Bind(groups, "gap-background", "Start|Evaluate", "backgroundMean", "number");
    Bind(groups, "gap-material", "Start|Evaluate", "materialMean", "number");
    // 结果目录、目录对象数、上下页均由宿主按正式结果目录接口填充/驱动。
    if (auto* field = FindField(groups, "gap-result-dir")) field->bindKind = "gapResultDir";
    if (auto* field = FindField(groups, "gap-prev-page")) field->bindKind = "gapPagePrev";
    if (auto* field = FindField(groups, "gap-next-page")) field->bindKind = "gapPageNext";
    Bind(groups, "gap-defect", "LocateDefectById|SelectObject|IsolateObject", "regionId", "string");
    if (auto* field = FindField(groups, "gap-locate")) field->bindAction = "LocateDefectById";
    if (auto* field = FindField(groups, "gap-select")) {
        field->bindAction = "SelectObject";
        field->bindPath = "regionId";
    }
    if (auto* field = FindField(groups, "gap-isolate")) {
        field->bindAction = "IsolateObject";
        field->bindPath = "regionId";
    }
    if (auto* field = FindField(groups, "gap-clear-selection")) field->bindAction = "ClearObjectSelection";
    if (auto* field = FindField(groups, "gap-pick")) field->bindAction = "ObjectPicking";
    if (auto* field = FindField(groups, "gap-pick")) field->bindPath = "isEnabled";
    // 显隐开关直接发送 Visibility；清除按钮发送带确认的 Clear（测试可传 confirm=false）。
    Bind(groups, "gap-result-visible", "Visibility", "isVisible", "bool");
    if (auto* field = FindField(groups, "gap-result-visible")) field->applyOnChange = true;
    if (auto* field = FindField(groups, "gap-clear-result")) field->bindAction = "Clear";
    Bind(groups, "gap-evaluation-roi", "Evaluate", "evaluationRoi", "string");
    Bind(groups, "gap-policy", "Evaluate", "roiPolicy", "string");
    Bind(groups, "gap-filter", "Start|Evaluate", "filter", "bool");
    Bind(groups, "gap-minimum", "Start|Evaluate", "minVolumeMM3", "nonnegative");
    auto& run = AddFooter(spec.footer, "gap-start", "开始检测", true);
    run.action = "Start";
    run.business = true;
    run.when = WhenIs("gap-tabs", "detect");
    auto& evaluateButton = AddFooter(spec.footer, "gap-evaluate", "统计现有结果", true);
    evaluateButton.action = "Evaluate";
    evaluateButton.business = false;
    evaluateButton.when = WhenIs("gap-tabs", "results");
    // 整数类控件：孔隙编号。
    IntegerValue(groups, "gap-defect");
    return spec;
}
ProtoPageSpec BuildAlignmentSpec()
{
    ProtoPageSpec spec;
    spec.id = "alignment";
    spec.title = "测量";
    auto& tabs = AddGroup(spec.groups, {});
    auto& tab = AddField(tabs, "alignment-tabs", "", "modes", "align");
    Options(tab, {{"align", "参考与对齐"}, {"inspect", "尺寸 / 几何"}, {"deviation", "表面偏差"}, {"volume", "体素体积"}});
    tab.columns = 2;
    auto& input = AddGroup(spec.groups, {}, WhenIs("alignment-tabs", "align"));
    auto& inputTitle = AddField(input, "alignment-input-title", "输入", "heading");
    inputTitle.trailingButton = "打开参考文件…";
    inputTitle.trailingAction = "openFile";
    inputTitle.trailingConstant = "align-target";
    auto& source = AddField(input, "align-source", "被测表面", "reference");
    source.placeholder = QStringLiteral("未选择（点击从场景选取）");
    source.kinds = "mesh";
    source.trailingButton = QStringLiteral("从场景选取");
    source.trailingAction = QStringLiteral("pickReference");
    source.trailingConstant = QStringLiteral("align-source");
    auto& target = AddField(input, "align-target", "参考表面", "reference");
    target.placeholder = "未选择";
    target.kinds = "mesh";
    auto& method = AddGroup(spec.groups, "对齐方法", WhenIs("alignment-tabs", "align"));
    auto& methods = AddField(method, "align-method", "", "modes", "SequentialPlanes");
    Options(methods, {{"SequentialPlanes", "顺序平面基准"}, {"PlaneTwoHoles", "平面与双孔"},
        {"Rps", "RPS 约束"}, {"ConstrainedBestFit", "带基准的最佳拟合"}});
    methods.columns = 2;
    auto& datum = AddGroup(spec.groups, "基准平面", WhenIs("alignment-tabs", "align"));
    for (const auto& entry : std::vector<std::pair<QString, QString>>{
             {"align-datum-a", QStringLiteral("第一基准平面")},
             {"align-datum-b", QStringLiteral("第二基准平面")},
             {"align-datum-c", QStringLiteral("第三基准平面")}}) {
        auto& datumField = AddField(datum, entry.first, entry.second, "reference");
        datumField.placeholder = QStringLiteral("未选择（点击从场景选取）");
        datumField.kinds = "roi";
        datumField.trailingButton = QStringLiteral("从场景选取");
        datumField.trailingAction = QStringLiteral("pickReference");
        datumField.trailingConstant = entry.first;
        datumField.indent = true;
    }
    auto& initial = AddGroup(spec.groups, "初始变换矩阵", WhenIs("alignment-tabs", "align"), true);
    auto& initialMatrix = AddField(initial, "m-initial", "4 × 4 刚体矩阵", "matrix", "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
    initialMatrix.matrixCount = 16;
    auto& inspect = AddGroup(spec.groups, "被测几何", WhenIs("alignment-tabs", "inspect"));
    AddField(inspect, "inspect-result", "对齐结果", "reference");
    auto& inspectionKind = AddField(inspect, "inspect-kind", "几何类型", "combo", "Cylinder");
    Options(inspectionKind, {{"Cylinder", "圆柱"}, {"Sphere", "球"}, {"Plane", "平面"}, {"Line", "直线"}});
    auto& inspectionRegion = AddField(inspect, "inspect-roi", "测量选区", "reference");
    inspectionRegion.kinds = "roi";
    auto& deviation = AddGroup(spec.groups, "表面偏差", WhenIs("alignment-tabs", "deviation"));
    AddField(deviation, "deviation-result", "对齐结果", "reference");
    auto& metric = AddField(deviation, "deviation-metric", "距离方式", "combo", "UnsignedDistance");
    Options(metric, {{"UnsignedDistance", "表面距离"}, {"NominalNormalProjection", "名义面法向投影"}});
    AddField(deviation, "deviation-distance", "最大匹配距离 / mm", "text", "1");
    AddField(deviation, "deviation-reverse", "检查参考面反向覆盖", "check", "true");
    AddField(deviation, "m-use-normal", "限定法向夹角", "check", "false");
    auto& normal = AddField(deviation, "m-normal-cosine", "最小法向余弦", "text", "0.5");
    normal.when = WhenIs("m-use-normal", "true");
    auto& volume = AddGroup(spec.groups, "体素体积", WhenIs("alignment-tabs", "volume"));
    auto& volumeMethod = AddField(volume, "m-volume-method", "方法", "combo", "Count");
    Options(volumeMethod, {{"Count", "体素计数"}, {"LabelVolume", "标签体积"}});
    auto& volumeSource = AddField(volume, "volume-source", "数据源", "reference");
    volumeSource.kinds = "data";
    volumeSource.when = WhenIs("m-volume-method", "Count");
    auto& labelSource = AddField(volume, "volume-label-source", "标签图", "reference", "parts");
    labelSource.kinds = "labels";
    labelSource.when = WhenIs("m-volume-method", "LabelVolume");
    auto& labelIds = AddField(volume, "volume-labels", "标签 ID", "text");
    labelIds.placeholder = "例如 1, 2, 3";
    labelIds.when = WhenIs("m-volume-method", "LabelVolume");
    auto& volumeMin = AddField(volume, "volume-min", "存储值下限", "text", "0");
    volumeMin.row = "volume-range-row";
    volumeMin.when = WhenIs("m-volume-method", "Count");
    auto& volumeMax = AddField(volume, "volume-max", "存储值上限", "text", "1");
    volumeMax.row = "volume-range-row";
    volumeMax.when = WhenIs("m-volume-method", "Count");
    AddField(volume, "volume-enclosed", "要求封闭选择", "check", "false");
    auto& groups = spec.groups;
    // 被测表面即导入参考时使用的测量网格；参考表面与配方由参考文件提供。
    Bind(groups, "align-source", "ImportReference", "mesh", "string");
    Disable(groups, "align-target",
        "参考表面与配方由“打开参考文件…”选择的参考文档提供；开始对齐时先导入该文档。");
    Disable(groups, "align-datum-a", "基准平面需填入所对齐方法的 recipe 结构，尚未接入。");
    Disable(groups, "align-datum-b", "基准平面需填入所对齐方法的 recipe 结构，尚未接入。");
    Disable(groups, "align-datum-c", "基准平面需填入所对齐方法的 recipe 结构，尚未接入。");
    Bind(groups, "m-initial", "Start", "initialPoses.0", "matrix");
    Disable(groups, "inspect-result", "对齐结果选择沿用当前正式结果，尚未接入结果目录引用。");
    Bind(groups, "inspect-kind", "InspectGeometry", "kind", "string");
    Bind(groups, "inspect-roi", "InspectGeometry", "inputRoi", "string");
    Disable(groups, "deviation-result", "偏差结果选择沿用当前对齐结果，尚未接入结果目录引用。");
    Bind(groups, "deviation-metric", "EvaluateSurface", "metric", "string");
    Bind(groups, "deviation-distance", "EvaluateSurface", "maxDistance", "positive");
    Bind(groups, "deviation-reverse", "EvaluateSurface", "reverseCoverage", "bool");
    Bind(groups, "m-use-normal", "EvaluateSurface", "minNormalCosine", "normalEnable");
    Bind(groups, "m-normal-cosine", "EvaluateSurface", "minNormalCosine", "number");
    Bind(groups, "m-volume-method", "EvaluateVoxelVolume", "method", "string");
    Bind(groups, "volume-label-source", "EvaluateVoxelVolume", "labelSource", "string");
    Bind(groups, "volume-labels", "EvaluateVoxelVolume", "labels", "string");
    Bind(groups, "volume-source", "EvaluateVoxelVolume", "source", "string");
    Bind(groups, "volume-min", "EvaluateVoxelVolume", "storedValueRange", "rangeLow");
    Bind(groups, "volume-max", "EvaluateVoxelVolume", "storedValueRange", "rangeHigh");
    Bind(groups, "volume-enclosed", "EvaluateVoxelVolume", "requireEnclosedSelection", "bool");
    auto& run = AddFooter(spec.footer, "alignment-run", "开始对齐", true);
    // 开始对齐 = 导入参考文档 → 保存配方 → 按初始姿态求解；由 PrototypePage 串接既有动作。
    run.action = "ImportReference";
    run.business = false;
    run.when = WhenIs("alignment-tabs", "align");
    for (const auto& method : std::array<std::array<const char*, 4>, 3>{{
            {{"alignment-inspect", "测量几何", "InspectGeometry", "inspect"}},
            {{"alignment-deviation", "计算表面偏差", "EvaluateSurface", "deviation"}},
            {{"alignment-volume", "计算体素体积", "EvaluateVoxelVolume", "volume"}}}}) {
        auto& measurement = AddFooter(spec.footer, method[0], method[1], true);
        measurement.action = method[2];
        measurement.business = false;
        measurement.when = WhenIs("alignment-tabs", method[3]);
    }
    // 表面偏差页签只增加一个导出入口，复用报告记录导出路径；不新增 JSON 按钮。
    auto& exportDeviation = AddFooter(spec.footer, "alignment-export-deviation",
        "导出偏差报告…", false);
    exportDeviation.when = WhenIs("alignment-tabs", "deviation");
    exportDeviation.tooltip = "将最近一次表面偏差测量导出为 HTML 或 CSV。";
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
    if (pageId == "import") spec = BuildImportSpec();
    else if (pageId == "display") spec = BuildDisplaySpec();
    else if (pageId == "pose") spec = BuildPoseSpec();
    else if (pageId == "artifact") spec = BuildArtifactSpec();
    else if (pageId == "roi") spec = BuildRoiSpec();
    else if (pageId == "crop") spec = BuildCropSpec();
    else if (pageId == "surface") spec = BuildSurfaceSpec();
    else if (pageId == "part") spec = BuildPartSpec();
    else if (pageId == "alignment") spec = BuildAlignmentSpec();
    else if (pageId == "wall") spec = BuildWallSpec();
    else if (pageId == "gap") spec = BuildGapSpec();
    else if (pageId == "results") spec = BuildResultsSpec();
    else return nullptr;
    return new PrototypePage(panel, std::move(spec), parent);
}
}
