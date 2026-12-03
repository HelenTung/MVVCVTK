#include "PageSpecBuilder.h"
#include <QJsonArray>
#include <QJsonObject>
#include <array>
#include <utility>
#include <vector>

namespace Manual {
using namespace PageSpec;

ProtoPageSpec BuildWallPageSpec()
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
    auto& threshold = AddGroup(spec.groups, "材料灰度阈值", WhenIs("wall-tabs", "compute"));
    AddField(threshold, "wall-threshold", "", "text", "");
    auto& parameters = AddGroup(spec.groups, "测厚参数", WhenIs("wall-tabs", "compute"));
    auto& distance = AddField(parameters, "wall-distance", "最大测量距离 / mm", "text", "1");
    distance.row = "wall-distance-row";
    auto& spacing = AddField(parameters, "wall-spacing", "采样间距 / mm", "text", "0.1");
    spacing.row = "wall-distance-row";
    auto& evaluate = AddGroup(spec.groups, "壁厚结果", WhenIs("wall-tabs", "evaluate"));
    auto& result = AddField(evaluate, "wall-current-result", "壁厚结果", "reference", "current");
    result.placeholder = "当前壁厚结果";
    result.kinds = "analysis";
    // 图例开关是显示参数；勾选/取消即发送 SetDisplay.hasLegend，不改变结果生成流程。
    AddField(evaluate, "wall-has-legend", "显示图例", "check", "true");
    AddField(evaluate, "wall-edit-colors", "编辑色标…", "button").bindKind = "colorEditor";
    AddField(evaluate, "wall-locate", "定位最薄处", "button");
    // 公差评价是次要参数组：默认折叠，避免与结果/定位主操作争抢版面。
    auto& tolerance = AddGroup(spec.groups, "公差评价", WhenIs("wall-tabs", "evaluate"), true);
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

ProtoPageSpec BuildGapPageSpec()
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
    AddField(input, "gap-use-detection-region", "仅统计 ROI 内的孔隙", "check", "false");
    auto& detectionRoi = AddField(input, "gap-detection-roi", "孔隙筛选 ROI", "reference");
    detectionRoi.placeholder = QStringLiteral("未选择");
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
    Options(detectionPolicy, {{"InsideOnly", "只保留 ROI 内"}, {"WholeIfIntersects", "保留与 ROI 相交的整孔"}});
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
    // 动态业务状态保留，改为 muted 单行摘要（staticValue 样式），不再与正文同权重。
    AddField(results, "gap-result-count", "", "static", "0 个对象");
    // 统计口径来源与实际生效范围：结果是否按 ROI 筛选、评价体素和正式孔隙数一眼可见。
    // 该行文本可较长，保留可换行的 label，避免 384 面板被撑出横向滚动。
    AddField(results, "gap-statistics-summary", "尚无统计范围", "label");
    // 显隐开关反映叠加层实际状态；取消勾选只隐藏，不结束分析会话，切页也不会私自重开。
    AddField(results, "gap-result-visible", "显示孔隙叠加", "check", "true");
    // 图例开关是显示参数；勾选/取消即发送 SetDisplay.hasLegend，不改变检测流程。
    AddField(results, "gap-has-legend", "显示图例", "check", "true");
    AddField(results, "gap-edit-colors", "编辑色标…", "button").bindKind = "colorEditor";
    auto& clearResult = AddField(results, "gap-clear-result", "清除孔隙结果…", "button");
    clearResult.alignLeft = true;
    // 孔隙浏览与结果元信息拆成独立卡片：编号定位、选择与分页属于逐孔操作，
    // 与结果目录/统计口径分开，减少单卡信息密度并形成清晰层级。
    auto& browse = AddGroup(spec.groups, "孔隙浏览", WhenIs("gap-tabs", "results"));
    auto& defectRow = AddField(browse, "gap-defect-label", "本页孔隙编号", "label");
    defectRow.row = "gap-defect-row";
    auto& defect = AddField(browse, "gap-defect", "孔隙编号", "text", "1");
    defect.row = "gap-defect-row";
    auto& locate = AddField(browse, "gap-locate", "定位切片", "button");
    locate.row = "gap-defect-buttons";
    auto& select = AddField(browse, "gap-select", "选择", "button");
    select.row = "gap-defect-buttons";
    auto& isolate = AddField(browse, "gap-isolate", "隔离", "button");
    isolate.row = "gap-defect-buttons";
    auto& clear = AddField(browse, "gap-clear-selection", "清除选择 / 隔离", "button");
    clear.alignLeft = true;
    AddField(browse, "gap-pick", "拾取孔隙", "check", "false");
    // “未选择孔隙”与页码是逐孔操作的动态状态，muted 单行摘要；文本仍由宿主实时回填。
    AddField(browse, "gap-selection-state", "", "static", "未选择孔隙");
    auto& prevPage = AddField(browse, "gap-prev-page", "上一页", "button");
    prevPage.row = "gap-pager";
    auto& pageLabel = AddField(browse, "gap-page-label", "", "static", "第 0 / 0 页");
    pageLabel.row = "gap-pager";
    auto& nextPage = AddField(browse, "gap-next-page", "下一页", "button");
    nextPage.row = "gap-pager";
    auto& scope = AddGroup(spec.groups, "统计范围", WhenIs("gap-tabs", "results"));
    auto& scopeMode = AddField(scope, "gap-scope", "", "modes", "all");
    Options(scopeMode, {{"all", "全部检测范围"}, {"roi", "指定 ROI"}});
    scopeMode.columns = 2;
    auto& evaluationRoi = AddField(scope, "gap-evaluation-roi", "统计范围 ROI", "reference");
    evaluationRoi.placeholder = QStringLiteral("未选择");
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

ProtoPageSpec BuildAlignmentPageSpec()
{
    ProtoPageSpec spec;
    spec.id = "alignment";
    spec.title = "测量";
    auto& tabs = AddGroup(spec.groups, {});
    auto& tab = AddField(tabs, "alignment-tabs", "", "modes", "align");
    Options(tab, {{"align", "参考与对齐"}, {"inspect", "尺寸 / 几何"}, {"deviation", "表面偏差"}, {"volume", "体素体积"}});
    // Stage-15.4 Lane D：固定 2 列，杜绝 1280×800@125% 下的 3+1 孤儿换行；
    // 基座对固定网格统一用 ElideRight + 完整标签 tooltip。
    tab.columns = 2;
    tab.fixedColumns = true;
    auto& input = AddGroup(spec.groups, {}, WhenIs("alignment-tabs", "align"));
    auto& inputTitle = AddField(input, "alignment-input-title", "输入", "heading");
    inputTitle.trailingButton = "打开参考文件…";
    inputTitle.trailingAction = "openFile";
    inputTitle.trailingConstant = "align-target";
    auto& source = AddField(input, "align-source", "被测表面", "reference");
    source.placeholder = QStringLiteral("未选择");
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
    // 与页签同一 2×2 网格：四项对齐方法固定两列，长标签省略时悬停仍给完整名称。
    methods.columns = 2;
    methods.fixedColumns = true;
    // 基准平面由参考文件提供，三个选择框当前只读说明；默认折叠保持对齐主流程紧凑。
    auto& datum = AddGroup(spec.groups, "基准平面", WhenIs("alignment-tabs", "align"), true);
    for (const auto& entry : std::vector<std::pair<QString, QString>>{
             {"align-datum-a", QStringLiteral("第一基准平面")},
             {"align-datum-b", QStringLiteral("第二基准平面")},
             {"align-datum-c", QStringLiteral("第三基准平面")}}) {
        auto& datumField = AddField(datum, entry.first, entry.second, "reference");
        datumField.placeholder = QStringLiteral("未选择");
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
    Disable(groups, "align-datum-a", "此方法暂不支持单独指定基准平面，请使用参考文件中的基准。");
    Disable(groups, "align-datum-b", "此方法暂不支持单独指定基准平面，请使用参考文件中的基准。");
    Disable(groups, "align-datum-c", "此方法暂不支持单独指定基准平面，请使用参考文件中的基准。");
    Bind(groups, "m-initial", "Start", "initialPoses.0", "matrix");
    Disable(groups, "inspect-result", "当前只使用最近一次对齐结果。");
    Bind(groups, "inspect-kind", "InspectGeometry", "kind", "string");
    Bind(groups, "inspect-roi", "InspectGeometry", "inputRoi", "string");
    Disable(groups, "deviation-result", "当前只使用最近一次偏差结果。");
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

}
