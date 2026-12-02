#include "PageSpecBuilder.h"
#include <QJsonArray>
#include <QJsonObject>
#include <array>
#include <utility>
#include <vector>

namespace Manual {
using namespace PageSpec;

ProtoPageSpec BuildSurfacePageSpec()
{
    ProtoPageSpec spec;
    spec.id = "surface";
    spec.title = "表面测定";
    // I-16 阶段 A：正式结果选择；选项由运行时按 DataGraph 正式表面发布顺序填充，
    // 选择身份用 dataRevision，历史选择只读，不改变 active 绑定。
    auto& resultGroup = AddGroup(spec.groups, "表面结果");
    // 顶部两行状态小字不占版面；标签仍保留在控件树中供状态同步与无障碍描述。
    // Stage-15.4 Lane D：这两行必须保持“已构建但不可见”（自检 surface-display-state-label
    // 断言二者 !isVisible()），状态由对象树/表面属性页呈现，不再与图层复选重复。
    resultGroup.hidden = true;
    auto& resultState = AddField(resultGroup, "surface-result-state", "", "label", "尚未生成表面");
    resultState.hidden = true;
    // 显示完成态（分批载入中/完整显示就绪/显示载入失败）仍由宿主实时回填同一 objectName；
    // 行不占版面，避免“显示：—”常驻与表面图层复选信息重复。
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
    backgroundRoi.placeholder = QStringLiteral("未选择");
    backgroundRoi.kinds = "roi";
    backgroundRoi.trailingButton = QStringLiteral("从场景选取");
    backgroundRoi.trailingAction = QStringLiteral("pickReference");
    backgroundRoi.trailingConstant = QStringLiteral("surface-bg-roi");
    auto& materialRoi = AddField(samples, "surface-mat-roi", "材料样本 ROI", "reference");
    materialRoi.placeholder = QStringLiteral("未选择");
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
    // Stage-15.4 Lane D：长串“当前版本不支持…”只作为禁用项/字段悬停说明，不常驻占位。
    components.disabledOptions = QStringList{"Seeded"};
    components.disabledOptionReason =
        QStringLiteral("当前版本不支持在三维视图中点选，只能选择“全部”或“最大部分”。");
    AddField(componentsGroup, "surface-minimum", "最小封闭部分 / 体素", "text", "0");
    auto& seed = AddField(componentsGroup, "surface-seed-point", "拾取位置 / 模型长度单位", "vector",
        "", {"", "", ""});
    seed.when = WhenIs("surface-components", "Seeded");
    seed.axisLabels = QStringList{"X", "Y", "Z"};
    auto& pick = AddField(componentsGroup, "surface-pick-point", "从视图拾取位置", "button");
    pick.when = WhenIs("surface-components", "Seeded");
    auto& regionGroup = AddGroup(spec.groups, "表面选区");
    auto& region = AddField(regionGroup, "surface-region", "表面选区 ROI", "reference");
    region.placeholder = QStringLiteral("未选择");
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
    // 空态文案压缩为单行“未选择选区”；成功后同一 objectName 会回填完整表面/橙色选区说明，
    // 因此保持可换行 label（不改为单行 static），防止长句被裁切。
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
        "当前版本不支持三维点选，请手工填写坐标。");
    Disable(groups, "surface-pick-point",
        "当前版本不支持三维点选，请手工填写坐标。");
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

ProtoPageSpec BuildPartPageSpec()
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
    // 8 项工具固定 2 列（4×2），不再随面板宽度流式换出 3+3+2 的孤行；
    // 固定网格下超长标签由基座省略并在 tooltip 给全称。
    tools.columns = 2;
    tools.fixedColumns = true;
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
    // 修改范围（编辑/保护 ROI）是次要参数组：默认折叠，保留工具与预览主操作空间。
    auto& scope = AddGroup(spec.groups, "修改范围", WhenIs("part-tabs", "edit"), true);
    auto& editRoi = AddField(scope, "part-edit-roi", "编辑范围 ROI", "reference");
    editRoi.kinds = "roi";editRoi.placeholder = QStringLiteral("未选择");
    editRoi.trailingButton = QStringLiteral("从场景选取");
    editRoi.trailingAction = QStringLiteral("pickReference");
    editRoi.trailingConstant = QStringLiteral("part-edit-roi");
    auto& protectRoi = AddField(scope, "part-protection-roi", "保护范围 ROI", "reference");
    protectRoi.kinds = "roi";protectRoi.placeholder = QStringLiteral("未选择");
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

}
