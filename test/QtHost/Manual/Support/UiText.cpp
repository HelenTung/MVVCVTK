// 测试用途：为功能测试界面提供中文业务名称、操作和参数说明，并格式化业务流程日志。
#include "UiText.h"
#include "Data/RoiTypes.h"
#include <QHash>
#include <QJsonArray>
#include <QStringList>

namespace Manual {
bool IsPartEditAction(const QString& action)
{
    static const QStringList actions{"Paint", "Erase", "Fill", "Island", "Grow", "Split", "Merge", "Remove", "Undo", "Redo", "Commit", "Discard"};
    return actions.contains(action);
}
QString GetActionDescription(const QString& module, const QString& action)
{
    if((module=="Surface"||module=="Gap")&&action=="ObjectPicking")return "启用后用 Ctrl + 点击选择本功能显示的对象；普通拖动继续旋转或平移。其他工具启用时按宿主输入归属切换。";
    if((module=="Surface"||module=="Gap")&&action=="SelectObject")return "按列表保存的正式结果修订和原始编号高亮并定位对象；历史结果与当前显示不一致时拒绝选择。";
    if((module=="Surface"||module=="Gap")&&action=="IsolateObject")return "只显示所选对象并高亮；对象编号、正式几何及统计不变。";
    if((module=="Surface"||module=="Gap")&&action=="ClearObjectSelection")return "清除当前对象高亮与隔离，恢复完整结果的按需显示。";
    if(module=="Roi") {
        if(action=="SetPresentation")return "在当前CT体渲染中设置区域颜色和不透明度，边界显示独立控制。当前视图被其他效果占用时请先停用该效果。";
        if(action=="EndDrawing")return "完成当前轮廓绘制并形成选择；与形态学闭运算不同。";
        if(action=="Close")return "按给定半径先膨胀再腐蚀；不是结束轮廓绘制。";
        if(action=="Clear")return "清空范围并保留 ROI 对象；保存后生成新的范围修订。";
        if(action=="Remove")return "删除正式 ROI 对象；实际引用关系由数据生命周期检查。";
        if(action=="DrawContour3D")return "基于冻结投影视角和有限深度进行体积圈选；不是任意三维折线闭合成体。";
    }
    if (action == "UseData") return "将所选已发布体数据设为当前输入，再执行所需业务；需要长期保留的旧结果请先选择保留。";
    if (module == "Surface" && action == "UnloadResult") return "删除当前正式表面结果并释放显示缓存与数据图内存；壁厚、对齐等下游结果或长期保留仍依赖时拒绝并保留。";
    if (action == "KeepResult") return "长期保留所选结果及其输入依赖，重复计算不会自动回收它。";
    if (action == "ReleaseResult") return "取消长期保留；当前结果和仍被业务依赖的结果继续保留，其余旧结果可以回收。";
    if (action == "UnloadResult") return "卸载所选数据或结果。若当前显示、下游业务、读取任务或长期保留仍依赖它，将拒绝卸载。";
    if (action == "GraphInfo") return "读取所选发布修订的真实类型、来源和业务记录；该记录不修改数据。";
    if (module == "View" && action == "Visibility") return "按辅助显示作用范围更新十字线、三维切片平面和切片灰度；所有视图会逐个接收请求，完成后回读实际状态。";
    static const QHash<QString, QString> descriptions{
        {"Data.Load", "加载路径指向的体数据。RAW 的尺寸、间距和方向须与文件相符；可直接拖入文件填路径。"},
        {"Crop.Box", "直接启用盒裁剪。拖动主三维中的盒面或控制点调整范围，松开后生成历史节点。"},
        {"Crop.Plane", "直接启用平面裁剪。拖动平面位置或法线调整保留半空间。"},
        {"Crop.KeepInside", "保留盒内部或平面法线正半空间；直接切换，不需要再次执行。"},
        {"Crop.RemoveInside", "移除盒内部或平面法线正半空间；直接切换，不需要再次执行。"},
        {"Crop.PositionOnly", "只调整工具位置，不产生裁剪历史。"},
        {"Crop.FinishEditing", "确认当前已提交的裁剪历史并关闭工具，体数据尚未发布。"},
        {"Crop.Node", "切换到选中的稳定节点；已有分支保持不变。"},
        {"Crop.PruneSubtree", "删除选中节点及其后续分支；已发布结果仍依赖该路径时拒绝删除。"},
        {"Crop.PruneDescendants", "保留选中节点，删除其所有后续分支。"},
        {"Crop.PruneOutsidePaths", "仅保留从原始节点到所选节点的路径；受保护的结果路径不会被删除。"},
        {"Crop.RestoreSource", "恢复该文档的固定源数据，并等待派生结果与真实资源释放。"},
        {"Crop.ResetPreview", "选择原始节点，保留历史分支，并释放文档的派生结果。"},
        {"Crop.BuildResult", "从已确认历史生成独立裁剪数据；发布后可选择使用结果。"},
        {"Part.EditSelected", "将场景树选中的零件设为唯一编辑目标，并在本页切换到编辑参数。"},
        {"Part.Highlight", "显示并高亮场景树选中的零件，同时取消上一个零件的高亮；无需勾选参数。零件透明度保持原值，体渲染中显示半透明定位标记。"},
        {"Part.ClearHighlight", "取消场景树选中零件的高亮，恢复目录颜色；不改变其他零件的选择。"},
        {"Part.SetState", "修改当前零件属性。勾选项显示该零件的实际状态；直接切换高亮请使用“高亮此零件”。"},
        {"Part.Commit", "确认所选编辑候选，替换正式标签与零件目录。"},
        {"Artifact.Commit", "发布已计算的校正候选；后续算法输入由“使用校正数据”显式切换。"},
        {"Surface.OpenAlignment", "使用当前有效测量表面进入对齐页，仍需导入名义参考文件。"},
        {"Surface.SurfaceProperties", "查看正式表面网格的测量点、对象状态、面积体积与来源修订；对象明细按页读取，不改变业务结果。"},
        {"Alignment.Restore", "从归档恢复对齐方案，随后需重新求解，不会自动应用旧位姿。"},
        {"Alignment.Activate", "将所选有效对齐结果应用到当前作用域。"},
        {"Alignment.SaveRecipe", "保存参考约束方案，原求解结果将失效；保存不等于完成求解。"},
        {"Alignment.EvaluateSurface", "在固定对齐结果的实测/名义网格上评价偏差。法向投影是最近名义三角面法向的点积；未指定公差时不判合格。CUDA 不可用会明确返回，不自动换后端。"},
        {"Alignment.InspectSection", "在对齐目标坐标系截取闭环、等弧长采样并拟合圆，报告直径与拟合 RMS。选区独立于配准；开口/分支不能当作圆。"},
        {"Alignment.InspectGeometry", "从固定计量网格的顶点或目标坐标范围拟合圆、球或圆柱，报告直径与拟合 RMS；拟合残差不等于形位误差或测量不确定度。"},
        {"Alignment.ApplyModelPose", "以计量刚体矩阵替换当前 Host 模型显示姿态；等待真实帧提交，不重采样体素。"},
        {"Alignment.ExportReport", "冻结所选结果和当前 Feature 显示配置，写出 JSON/CSV；不覆盖已有文件。报告记录测量单位和名义来源，捕获成功不等于全部尺寸合格。"},
        {"Alignment.EvaluateVoxelVolume", "在原生体素网格按存储值闭区间统计单元体积，不应用灰度标量校准；不依赖对齐。"}};
    const auto specific = descriptions.value(module + "." + action);
    if (!specific.isEmpty()) return specific;
    if (action == "SelectOutput") return "将所选已发布结果设为当前输入，后续业务使用该数据。";
    if (action == "RestoreSource") return "恢复当前派生结果对应的源数据，拒绝不匹配的旧引用。";
    if (action == "Discard") return "丢弃当前候选，保留正式结果。";
    if (action == "Cancel" || action == "Stop" || action == "Exit") return "请求停止或退出当前业务；信息栏将报告真实完成状态。";
    if (action == "Previous" || action == "Undo" || action == "Next" || action == "Redo") return "按当前对象的历史执行撤销或重做；候选型业务仍需确认候选。";
    return GetActionText(module, action) + "：直接填写本操作卡片的参数并执行；选择场景节点会带入对应对象。";
}
QString GetModuleText(const QString& module)
{
    static const QHash<QString, QString> labels{{"Data", "数据输入"}, {"View", "视图显示"},
        {"Crop", "裁剪"}, {"Gap", "孔隙分析"}, {"Part", "分割与编辑"},
        {"Surface", "表面测定"}, {"Artifact", "伪影校正"}, {"Rotation", "模型旋转"}, {"Alignment", "计量对齐与检测"}, {"Wall", "壁厚分析"}, {"Roi","区域管理"}};
    if(module=="Roi")return "感兴趣区域";
    if(module=="View")return "显示与导航";
    if(module=="Rotation")return "模型姿态";
    if(module=="Part")return "分割与标签";
    return labels.value(module, module);
}
QString GetActionText(const QString& module, const QString& action)
{
    if(module=="Surface"||module=="Gap") {
        if(action=="SelectObject")return "选择并定位对象";
        if(action=="IsolateObject")return "隔离此对象";
        if(action=="ClearObjectSelection")return "清除选择与隔离";
        if(action=="ObjectPicking")return "对象拾取模式";
    }
    if(module=="Gap"&&action=="Visibility")return "显示或隐藏孔隙结果";
    if(module=="Gap"&&action=="Clear")return "清除孔隙结果";
    if(action=="SetVolumeVisible")return "设置当前三维体数据显隐";
    if(module=="Roi" && action=="SetPresentation")return "区域体渲染与边界显示";
    if(module=="Roi" && action=="EndDrawing")return "完成轮廓";
    if(module=="Roi" && action=="Clear")return "清空范围";
    if(action=="PrepareRoi")return "选用已有区域";
    if(action=="OpenCrop")return "进入裁剪";
    if(module=="Roi"){
        static const QHash<QString,QString> names{{"Union","并集"},{"Intersection","交集"},{"Difference","差集"},{"Merge","合并为新区域"},{"Dilate","膨胀"},{"Erode","腐蚀"},{"Open","开运算"},{"Close","闭运算"},{"Refinement","边界精修"},{"Smoothing","区域平滑"},{"RemoveSmall","删除小分量"},{"KeepLargest","保留最大分量"},{"KeepSelected","保留指定分量"},{"Split","拆分区域"},{"FillHoles","填孔"},{"Threshold","灰度选区"},{"Grow","连通生长"},{"AdaptiveRectangle","自适应矩形"},{"AdaptivePolygon","自适应多边形"},{"AdaptiveLine","自适应线"},{"Crack","暗裂纹分割"},{"Invert","反选"},{"Transform","变换或跨源复制"},{"ApplySelection","应用当前选区"},{"ApplyOperation","应用当前运算"},{"CancelOperation","取消当前运算"},{"Undo","撤销"},{"Redo","重做"},{"DrawRectangle2D","切片矩形"},{"DrawCircle2D","切片圆形"},{"DrawEllipse2D","切片椭圆"},{"DrawContour2D","切片绘制轮廓"},{"DrawBrush2D","切片画笔"},{"DrawContour3D","三维体积圈选"},{"DrawBrush3D","三维可见表面画笔"},{"PickSeed","点击添加种子"},{"EditControlPoint","拖动区域控制点"},{"EndDrawing","结束绘制"},{"Remove","删除区域"}};
        const auto found=names.find(action);if(found!=names.end())return found.value();
    }
    if(action=="OpenGap")return "进入孔隙分析";
    if(module=="Roi" && action=="Edit")return "编辑已有区域";
    if(module=="Roi" && action=="SetMetadata")return "更新区域信息";
    if(module=="Roi" && action=="Copy")return "复制区域";
    if(action=="Preview")return "生成表面预览";
    if(action=="Determine")return "生成正式测量表面";
    if(action=="OpenWall")return "进入壁厚分析";
    if(action=="LocateMinimum")return "定位最薄有效区域";
    if(action=="Defects")return "查看缺陷目录";
    if(action=="NextDefectPage")return "下一页缺陷";
    if(action=="LocateDefect")return "定位孔隙缺陷";
    if(action=="LocateDefectById")return "按原始编号定位孔隙";
    if(action=="ReadDefectGeometry")return "读取孔隙几何页";
    if(action=="NextObjectPage")return "显示更多（+100）";
    if(action=="LocateObject")return "定位表面对象";
    if(action=="ReadObjectPoints")return "读取对象点页";
    if(action=="ReadObjectTriangles")return "读取对象三角形页";
    if(action=="ResetDefectFilter")return "清除列表筛选";
    if (action == "UseData") return "设为工作输入";
    if (action == "GraphInfo") return "查看发布记录";
    if (action == "KeepResult") return "长期保留";
    if (action == "ReleaseResult") return "取消长期保留";
    if (action == "UnloadResult") return "卸载数据或结果";
    if (module == "View" && action == "Visibility") return "应用辅助显示";
    static const QHash<QString, QString> specific{
        {"Crop.PrepareRoi","按正式 ROI 准备裁剪"},{"Crop.ViewOutput","查看输出记录与统计"},{"Artifact.Recompute","丢弃候选并重新计算"},{"Wall.ActivateViewed","激活所看壁厚结果"},{"Alignment.InspectPair","检测双几何量值"},
        {"Alignment.ImportNominalMesh", "导入名义 STL 网格"}, {"Alignment.EvaluateSurface", "计算表面偏差"}, {"Alignment.SetDeviationDisplay", "应用偏差色带"},
        {"Alignment.InspectSection", "检测圆截面"}, {"Alignment.InspectGeometry", "检测独立选区"},
        {"Alignment.InspectionResult", "查看尺寸检测结果"}, {"Alignment.DeviationResult", "查看偏差统计"},
        {"Alignment.ApplyModelPose", "应用模型显示姿态"}, {"Alignment.SetSceneDisplay", "显示检测场景"},
        {"Alignment.EvaluateVoxelVolume", "统计体素体积"}, {"Alignment.VoxelVolumeResult", "查看体素体积"}, {"Alignment.ExportReport", "导出计量报告"},
        {"Wall.ExportComparison", "导出壁厚明细"},
        {"Surface.UnloadResult", "删除结果…"},
        {"Surface.CreateRoiFromSurface", "生成 ROI…"},
        {"SurfaceMesh", "表面选区"},
        {"Wall.Start", "计算局部壁厚"}, {"Wall.Result", "查看壁厚结果"}, {"Wall.SetEvaluation", "更新壁厚公差"},
        {"Wall.SetDisplay", "应用壁厚显示"}, {"Wall.SetActive", "激活壁厚结果"}, {"Wall.SelectSample", "定位壁厚采样"},
        {"Crop.Start", "开始裁剪"}, {"Gap.Start", "开始孔隙分析"}, {"Part.Start", "开始分割"},
        {"Alignment.Start", "开始对齐"}, {"Crop.Exit", "退出裁剪编辑"},
        {"Crop.SetInputSource", "设置作为裁切输入源"}, {"Crop.ResetInputSource", "恢复默认原始体输入源"}, {"Gap.Exit", "退出孔隙分析"},
        {"Part.Commit", "确认编辑"}, {"Artifact.Commit", "发布校正结果"}, {"Roi.Commit", "提交区域"},
        {"Roi.Cancel", "取消区域草稿"},
        {"Roi.SetDraft", "更新区域草稿"},
        {"Gap.SetDisplay", "应用孔隙色带"},{"Gap.Evaluate","按区域重评价父结果"},
        {"Crop.SelectOutput", "使用裁剪结果"}, {"Artifact.SelectOutput", "使用校正数据"},
        {"Crop.Previous", "撤销上一步裁剪"}, {"Crop.Next", "恢复下一步裁剪"}, {"Crop.Node", "跳转到此节点"}};
    static const QHash<QString, QString> labels{
        {"Begin","开始编辑"},{"ResultEvidence","读取回归证据"},{"ImageEvidence","读取影像有效域证据"},
        {"ActivateAccepted", "重试显示已加载数据"}, {"Load", "加载体数据"}, {"Descriptor", "查看数据描述"}, {"Select", "选择当前输入"},
        {"ExportData", "导出数据"}, {"ExportSlices", "导出切片"}, {"LabelDescriptors", "查看标签描述"},
        {"RoiDescriptors", "查看区域描述"}, {"ExportNominalMeshFixture", "导出已知变换参考网格"},
        {"ReadLabelRegion", "读取标签区域"}, {"ReadWallInputs", "读取精确壁厚输入"}, {"CreateMask", "创建测试掩码"},
        {"EditRoiBox", "提交区域盒"}, {"ReadTransform", "读取模型变换"}, {"ReadRoi", "读取区域数据"},
        {"AppendExact", "追加精确裁剪"}, {"ExportComparison", "导出比较数据"}, {"ReadObjects", "查看表面对象列表"},
        {"HighlightObject","高亮指定表面对象"},{"ClearObjectHighlight","清除表面对象高亮"},
        {"Set", "设置视图"}, {"Cursor", "设置游标"}, {"Reset", "重置视图"}, {"State", "查看状态"},
        {"Box", "盒裁剪"}, {"Plane", "平面裁剪"}, {"Sphere", "球裁剪"}, {"Cylinder", "圆柱裁剪"},
        {"CreateDocument", "新建裁剪文档"}, {"ActivateDocument", "切换裁剪文档"}, {"CloseDocument", "关闭裁剪文档"},
        {"PruneSubtree", "删除此子树"}, {"PruneDescendants", "删除后续分支"}, {"PruneOutsidePaths", "保留指定路径"}, {"SaveRoi", "保存为区域"},
        {"NextHistoryPage", "下一页裁剪历史"}, {"FirstHistoryPage", "回到历史首页"}, {"Mode", "设置裁剪保留模式"}, {"Node", "切换裁剪历史节点"},
        {"ClearMeshInput", "清除裁剪网格"}, {"SetMeshInput", "导入裁剪网格"}, {"BuildResult", "发布裁剪结果"},
        {"RestoreSource", "恢复源数据"}, {"FinishEditing", "确认裁剪预览"}, {"ResetPreview", "撤销全部裁剪"},
        {"EditSelected", "编辑选定零件"}, {"OpenAlignment", "进入计量对齐"},
        {"KeepInside", "保留内部"}, {"RemoveInside", "移除内部"}, {"PositionOnly", "仅定位"},
        {"Overlay", "切换结果叠加显示"}, {"Stop", "停止计算"},
        {"Visibility", "设置结果可见性"}, {"Clear", "清除结果"}, {"ClearPreview", "清除表面预览"}, {"SetState", "设置零件状态"}, {"Catalog", "查看零件目录"},
        {"SetPartVisible", "设置此零件显隐"}, {"SetBatchVisible", "设置整批显隐"}, {"RenameBatch", "重命名批次"},
        {"Highlight", "高亮此零件"}, {"ClearHighlight", "取消此零件高亮"},
        {"Paint", "涂绘标签"}, {"Erase", "擦除标签"}, {"Fill", "填充区域"}, {"Island", "处理孤岛"},
        {"Grow", "区域生长"}, {"Split", "拆分零件"}, {"Merge", "合并零件"}, {"Remove", "删除零件"}, {"Undo", "撤销"}, {"Redo", "重做"},
        {"Discard", "丢弃候选"}, {"Cancel", "取消计算"},
        {"GlobalAutomatic", "全局自动表面测定"},
        {"CopyIsoToDisplay", "将阈值复制到视图"}, {"CopyIsoToGap", "将阈值复制到孔隙分析"},
        {"CopyIsoToPart", "将阈值复制到零件分割"}, {"SamplePoints", "读取表面采样点"},
        {"SurfaceProperties", "属性"},
        {"MeasurementSelection", "读取有效计量选区"},
        {"ReadMeasurementSelection", "查看计量选区编号"}, {"CancelRead", "取消读取或导出"},
        {"Ring", "环形伪影校正"}, {"Diffusion", "扩散滤波"}, {"Combined", "环形校正与扩散滤波"},
        {"SetEnabled", "设置旋转启用状态"}, {"Rotate", "旋转模型"}, {"SetMatrix", "设置姿态矩阵"},
        {"ExportSequentialPlanesTemplate", "导出顺序平面对齐模板"}, {"ExportPlaneTwoHolesTemplate", "导出一面两孔对齐模板"},
        {"ExportRpsTemplate", "导出参考点系统对齐模板"}, {"ExportConstrainedBestFitTemplate", "导出约束最佳拟合模板"},
        {"ImportReference", "导入名义参考"}, {"SaveRecipe", "保存对齐方案"}, {"Activate", "应用对齐结果"},
        {"Deactivate", "停用对齐结果"}, {"ExportArchive", "导出对齐归档"}, {"Restore", "恢复对齐归档"}, {"Result", "查看对齐结果"}};
    const auto specificText = specific.value(module + "." + action);
    if (!specificText.isEmpty()) return specificText;
    const auto text = labels.value(action);
    if (!text.isEmpty()) return text;
    for (const QChar ch : action)
        if (ch.isLetter() && ch.unicode() < 128) return "执行操作";
    return action;
}
QString GetParameterSectionText(const QString& module, const QString& action)
{
    static const QHash<QString, QString> names{
        {"Data.Load", "输入参数"}, {"View.Set", "显示参数"}, {"View.Visibility", "辅助显示"}, {"View.Reset", "视图定位"}, {"View.Cursor", "切片位置"},
        {"Part.Start", "分割参数"}, {"Part.SetState", "零件属性"}, {"Gap.Start", "孔隙参数"},
        {"Artifact.Ring", "环形校正"}, {"Artifact.Diffusion", "扩散滤波"}, {"Artifact.Combined", "组合校正"},
        {"Wall.Start", "壁厚参数"}, {"Wall.SetEvaluation", "壁厚公差"}, {"Wall.SetDisplay", "结果显示"}, {"Wall.SelectSample", "采样定位"},
        {"Alignment.Start", "求解参数"}, {"Alignment.ImportReference", "名义参考"}, {"Alignment.SaveRecipe", "对齐方案"},
        {"Crop.Start", "裁剪参数"}, {"Crop.Mode", "保留方式"}, {"Rotation.Rotate", "旋转参数"}};
    if (action == "Visibility") return "结果显示";
    return names.value(module + "." + action, GetActionText(module, action) + "参数");
}
QString GetParameterText(const QString& key)
{
    if(key=="volumeEnabled")return "启用独立区域体渲染";
    if(key=="roiColour")return "区域体渲染颜色RGB（0–1）";
    if(key=="roiOpacity")return "区域采样不透明度倍率（0–1）";
    if(key=="boundaryDisplay")return "区域边界显示";
    // 表面测定的样本阈值与 ROI 语义（Track 3 跨轨键）。
    if(key=="roiUsage")return "ROI 作用方式";
    if(key=="backgroundSampleRoi")return "背景样本 ROI";
    if(key=="materialSampleRoi")return "材料样本 ROI";
    if(key=="description")return "说明";
    static const QHash<QString,QString> regionLabels{{"analysisRoi","分析范围"},{"processingRoi","处理范围"},
        {"protectionRoi","保护范围"},{"qualityRoi","质量统计范围"},{"editRoi","编辑范围"},
        {"evaluationRoi","评价范围"},{"detectionRoi","检测候选范围"},{"parentResult","完整检测父结果"},{"parentGeneration","完整测量父结果"},{"roiPolicy","缺陷选取方式"},{"meshToRoi","网格到区域坐标变换"},{"inputRoi","已有区域"},{"roi","区域对象"},{"group","区域分组"}};
    if(regionLabels.contains(key))return regionLabels.value(key);
    static const QHash<QString,QString> operationLabels{{"selectionMode","区域作用方式"},{"planeToSource","轮廓平面到源坐标变换"},{"sourceToView","冻结源到视图变换"},{"viewToClip","冻结投影变换"},{"depthMM","有限深度（毫米）"},{"contours","轮廓环与孔"},{"pathMM","画笔路径（源坐标毫米）"},{"isSliceBrush","限制到切片厚度"},{"outputMode","输出区域方式"},{"operands","操作数区域"},{"radiusUnit","半径单位"},{"connectivity","邻接方式"},{"minimumVolumeMM3","最小分量体积（立方毫米）"},{"maximumHoleVolumeMM3","最大填孔体积（零表示全部）"},{"componentLabels","保留的分量标签"},{"keepInput","保留原区域"},{"grayRange","闭区间灰度范围"},{"seedsMM","生长种子（源坐标毫米）"},{"domainRoi","反选允许域"},{"rasterize","显式按目标网格重采样"},{"sourceToTarget","源到目标坐标变换"},{"targetSource","目标源修订"},{"meshToSource","网格到源坐标变换"},{"inwardMM","向内厚度（毫米）"},{"outwardMM","向外厚度（毫米）"},{"hasOrientation","按内外侧分别取薄层"}};
    static const QHash<QString,QString> growLabels{{"useVgGrowth","启用参考灰度生长"},{"growMode","参考灰度模式"},{"tolerancePercent","数据集灰度范围容差（%）"},{"limitGrowRadius","限制种子球半径"},{"maximumRadiusMM","最大球半径（毫米）"},{"isGrow2D","仅指定索引切片"},{"growSlice","源索引切片 [轴,索引]"},{"localRadiusVoxels","自适应局部半径（体素）"},{"stayRoi","限制在已有区域"},{"excludedRois","排除区域"},{"avoidVisibleRois","避开其他可见区域"}};
    if(key=="smoothStrength")return "平滑强度（Gaussian σ体素）";
    if(key=="kernelShape")return "结构元形状";
    if(key=="cornerRadiusMM")return "圆角半径（局部毫米）";
    if(key=="roundedSizeMM")return "矩形尺寸（局部毫米）";
    static const QHash<QString,QString> adaptiveLabels{{"adaptiveIso","等值面灰度"},{"adaptiveIterations","边界搜索迭代次数"},{"voidSizeVoxels","跨越空隙尺度（体素）"},{"searchDistanceMM","边缘／局部搜索距离（毫米）"},{"edgeThreshold","物理灰度梯度阈值"},{"edgeSmoothing","控制折线刚度（0至1）"},{"lineRadiusMM","线半宽（毫米）"},{"crackType","裂纹梯度准则"},{"crackQuality","质量代价上限（项目归一化）"},{"limitCrackBox","限制裂纹索引框"},{"crackBounds","索引框[minX,maxX,minY,maxY,minZ,maxZ]"},{"seedRoi","裂纹种子区域"}};
    if(adaptiveLabels.contains(key))return adaptiveLabels.value(key);
    if(growLabels.contains(key))return growLabels.value(key);
    if(operationLabels.contains(key))return operationLabels.value(key);
    if(key=="generation")return "正式表面结果修订（留空使用当前结果）";
    if(key=="objectIndex")return "表面对象编号";
    if(key=="pageOffset")return "列表起始行（从零开始）";
    if(key=="pageSize")return "每页条目数";
    if(key=="generation")return "表面结果修订";
    if(key=="selectionId")return "计量筛选编号（latest 表示最近完成）";
    if(key=="objectIndex")return "表面对象编号";
    if(key=="regionId")return "孔隙原始编号";
    if(key=="pointOffset")return "对象内点起始位置";
    if(key=="triangleOffset")return "对象内三角形起始位置";
    if(key=="rowIndex")return "缺陷表原始行号";
    if(key=="table")return "缺陷表修订";
    static const QHash<QString, QString> inspectionLabels{
        {"inspection", "尺寸检测修订"}, {"deviation", "偏差结果修订"}, {"voxelVolume", "体素体积修订"},
        {"computeBackend", "计算后端"}, {"metric", "偏差定义"}, {"sourceTriangles", "实测三角形编号"}, {"referenceTriangles", "名义三角形编号"},
        {"minNormalCosine", "法向余弦下限"}, {"tolerance", "偏差公差（对齐长度单位）"}, {"reverseCoverage", "评价反向覆盖"},
        {"planePoint", "截面点（目标坐标）"}, {"planeNormal", "截面法向（目标坐标）"}, {"triangles", "截面三角形编号"},
        {"planeTolerance", "截面数值容差"}, {"selectionPoint", "截线选择点（目标坐标）"}, {"maxSelectionDistance", "截线选择最大距离"},
        {"nominal", "所选量值的名义值（角度为度，长度用对齐单位）"}, {"nominalSource", "名义值来源"}, {"deviationLimits", "所选量值偏差允许区间"},
        {"measurementMetric","检测量值"},{"first","第一几何对象"},{"second","第二几何对象"},{"useSectionPlane","轴位置使用截面平面"},{"sectionPlaneVertexIds","截面基准平面顶点"},{"sectionPlaneBounds","截面基准平面范围"},{"sectionPlaneNormal","截面基准平面方向"},{"maxParallelAngleDegrees","允许的两平面平行角偏差（度）"},
        {"useToleranceColors", "启用公差色"}, {"selectedVertex", "选中偏差顶点"}, {"range", "显示数值范围"},
        {"storedValueRange", "存储灰度闭区间"}, {"requireEnclosedSelection", "要求完整封闭选择"}, {"showMeasured", "显示实测网格"},
        {"showReference", "显示名义网格"}, {"selectedItem", "高亮检测项目"}, {"roiMarkerLimit", "区域显示标记上限"},
        {"captureCurrentDisplay", "捕获当前检测显示配置"}, {"includeDeviationSamples", "包含逐点偏差"}, {"format", "输出格式"},
        {"surfaceFit", "曲面对齐（与显式对应点互斥）"}, {"prealignment", "自动粗对齐"}, {"sourceRegion", "固定实测选区"},
        {"scales", "粗到细求解级别"}, {"voxelSize", "级别取样单元边长"}, {"isPointToPlane", "点到平面残差"},
        {"fileUnit", "STL 文件声明单位"}, {"frameId", "名义坐标系标识"}, {"normalRadius", "法向搜索半径"}, {"featureRadius", "特征搜索半径"},
        {"edgeLengthRatio", "边长比下限"}, {"candidateSeparation", "粗候选分群距离"}, {"neighborLimit", "邻域数量上限"},
        {"matchCount", "候选匹配数"}, {"candidateLimit", "候选数量上限"}, {"randomSeed", "随机种子"}};
    if (inspectionLabels.contains(key)) return inspectionLabels.value(key);
    if (key == "graphRevision") return "发布修订";
    if (key == "viewScope") return "辅助显示作用范围";
    static const QHash<QString, QString> labels{
        {"labels", "材料标签图修订"}, {"materialLabels", "材料标签集合"}, {"maxDistance", "搜索距离上限"},
        {"sampleSpacing", "显示采样间距"}, {"materialThreshold", "原始灰度材料阈值"}, {"materialRange", "背景/材料灰度值"},
        {"coneAngleDegrees", "搜索锥半角（度）"}, {"directionCount", "搜索方向数量"}, {"boundaryPolicy", "局部支持策略"},
        {"maxBoundaryError", "边界误差上限"}, {"lower", "壁厚下限"}, {"upper", "壁厚上限"},
        {"histogramRange", "直方图范围"}, {"histogramBins", "直方图分箱数"}, {"minRegionArea", "最小异常区域面积"},
        {"range", "颜色映射范围"}, {"hasLegend", "显示图例"}, {"sampleIndex", "采样编号"},
        {"filePath", "输入文件路径"}, {"outputPath", "输出文件路径"}, {"outputDir", "输出目录"}, {"archivePath", "归档文件路径"},
        {"namePrefix", "区域名称前缀"}, {"selectionOnly", "仅导出表面选区"}, {"transform", "已知刚体变换"},
        {"maskPath", "掩码证据输出路径（可选）"}, {"parentNodeId", "父裁剪节点（Root / Applied / 编号）"},
        {"compareScalars", "比较体素值"},
        {"matrix", "局部到源坐标矩阵"}, {"center", "源模型坐标中心"}, {"radius", "半径"}, {"height", "高度"}, {"roi", "区域修订"},
        {"centerMM","区域中心（源模型坐标）"},{"sizeMM","区域完整尺寸（模型长度单位）"},{"direction3D","区域方向（正交轴）"},
        {"datasetId", "数据集标识"}, {"dimensions", "各轴体素数量"}, {"spacingLPS", "体素间距（LPS）"},
        {"originLPS", "原点坐标（LPS）"}, {"directionLPS", "方向矩阵（LPS）"}, {"sourceDigest", "源文件摘要"},
        {"evidenceKind", "数据证据类型"}, {"revision", "数据修订引用"}, {"expectedBindingRevision", "预期输入绑定版本"},
        {"viewId", "目标视图"}, {"format", "导出格式"}, {"angleDeg", "旋转角度（度）"}, {"id", "标签标识"},
        {"offset", "区域起始偏移（体素）"}, {"size", "区域尺寸（体素）"}, {"defaultValue", "掩码默认值"},
        {"boxValue", "盒内掩码值"}, {"indexBoxes", "体素索引盒列表"}, {"purpose", "用途"},
        {"mode", "显示模式"}, {"iso", "显示等值阈值"}, {"opacity", "不透明度（0～1）"}, {"quality", "显示质量"},
        {"qualityIso", "等值面质量"}, {"qualityVolume", "体渲染质量"},
        {"legendPosition","视窗内色标位置"},{"isReversed","反转色带"}, {"palette", "色带类型"}, {"rangeMode", "色标范围来源"}, {"constantColor", "恒定颜色"},
        {"segments","分段色带（按值域从低到高）"},{"segmentFrom","从值（不提供为负无穷）"},
        {"segmentTo","至值（不提供为正无穷）"},{"displayStyle","叠加显示方式"},{"opacityRange","渐变叠加强度范围"},
        {"lowColor", "中间有限段低端颜色"}, {"highColor", "中间有限段高端颜色"},
        {"toleranceBelowColor","公差下侧无界段颜色（−∞ 至下限）"},{"toleranceWithinColor","公差内颜色"},{"toleranceAboveColor","公差上侧无界段颜色（上限至 +∞）"},{"belowColor", "下侧无界段颜色（−∞ 至 L）"}, {"aboveColor", "上侧无界段颜色（U 至 +∞）"},
        {"axes", "显示坐标轴"}, {"windowLevel", "窗宽与窗位"}, {"transfer", "颜色与透明度传递函数"},
        {"visibility", "辅助元素可见性"}, {"world", "游标世界坐标"}, {"axis", "作用轴"},
        {"removalMode", "裁剪保留模式"}, {"shape", "裁剪工具"}, {"nodeId", "裁剪节点编号"}, {"documentId", "裁剪文档编号"}, {"inputRoi", "输入区域修订（可选）"}, {"plyPath", "裁剪网格路径（PLY）"},
        {"isoMode", "分析阈值方式"}, {"dataRangeRatio", "灰度范围比例"}, {"absoluteIsoValue", "绝对灰度阈值"},
        {"backgroundMean", "背景灰度均值"}, {"materialMean", "材料灰度均值"}, {"filter", "启用孔隙过滤"},
        {"minVolumeMM3", "最小孔隙体积（mm³）"}, {"threshold", "分割阈值"}, {"minPartVoxels", "最小零件体素数"},
        {"isVisible", "显示结果"}, {"boxToSource", "区域框到源空间的变换矩阵"}, {"isSelected", "选中零件"}, {"isReviewed", "已复核"}, {"colorRGBA", "颜色（RGBA）"},
        {"target", "目标零件"}, {"name", "名称"}, {"expectedCatalogRevision", "预期零件目录版本"},
        {"expectedLabelMap", "预期标签图修订"}, {"extent", "编辑索引范围"},
        {"protectedParts", "受保护零件列表"}, {"sourcePointsMM", "源坐标笔刷点（mm）"},
        {"radiusMM", "笔刷半径（mm）"}, {"slice", "笔刷切片平面"}, {"overwriteParts", "允许覆盖的零件"},
        {"isBackgroundAllowed", "允许修改背景"}, {"seed", "种子位置（体素）"}, {"seeds", "种子列表"},
        {"minIslandVoxels", "孤岛体素数阈值"}, {"minimum", "生长灰度下限"}, {"maximum", "生长灰度上限"},
        {"barriers", "拆分屏障"}, {"parts", "待合并零件列表"}, {"previewId", "编辑候选编号"},
        {"componentSelection", "连通分量选择"}, {"initialIsoValue", "初始等值阈值"}, {"seedModelPoint", "种子点（模型坐标）"},
        {"profileHalfLengthModel", "剖面半长（模型单位）"},
        {"profileSampleStepModel", "剖面采样间距（模型单位）"}, {"maximumOffsetModel", "最大定位偏移（模型单位）"},
        {"profileSmoothingSigmaModel", "剖面平滑尺度（模型单位）"}, {"minimumObjectVoxels", "最小对象体素数"},
        {"minimumContrast", "最小灰度对比度"}, {"targetRequestId", "目标计算请求编号"}, {"maxPoints", "最大采样点数"},
        {"localFraction", "局部等值比例"}, {"grayPair", "界面两侧灰度范围"}, {"sideA", "背景侧范围"}, {"sideB", "材料侧范围"},
        {"minimumCnr", "最小对比噪声比"}, {"maximumPlateauNoiseRatio", "平台噪声比例上限"}, {"maximumNormalizedResidual", "归一化拟合残差上限"},
        {"minimumEdgeWidthModel", "最小边缘宽度（模型单位）"}, {"maximumEdgeWidthModel", "最大边缘宽度（模型单位）"}, {"minimumEdgeSeparationModel", "最小边缘间距（模型单位）"},
        {"source", "源数据修订"},
        {"timeoutMs", "计算超时（毫秒）"}, {"ring", "环形校正参数"}, {"diffusion", "扩散滤波参数"}, {"requestId", "计算请求编号"},
        {"isEnabled", "启用旋转"}, {"worldAxis", "世界坐标旋转轴"}, {"worldCenter", "世界坐标旋转中心"},
        {"reference", "名义参考与约束模板"}, {"mesh", "测量网格修订"}, {"recipe", "对齐方案"},
        {"initialPoses", "初始位姿矩阵列表"}, {"result", "业务结果修订"},
        {"imageIndex", "种子体素索引"}, {"origin", "原点"}, {"normal", "法向"}, {"thicknessMM", "厚度（mm）"},
        {"colorNodes", "颜色节点"}, {"opacityNodes", "透明度节点"}, {"planes", "三维切片平面"}, {"crosshair", "十字线"},
        {"setHigh", "零件集标识高位"}, {"setLow", "零件集标识低位"}, {"objectHigh", "零件标识高位"}, {"objectLow", "零件标识低位"}, {"resultRevision", "结果修订"},
        {"centerIndex", "截面中心索引"}, {"threshMin", "灰度下限"}, {"threshMax", "灰度上限"}, {"angularMin", "最小角度"}, {"ringWidth", "环宽"},
        {"strength", "校正强度"}, {"maxCorrection", "最大校正量"}, {"iterations", "迭代次数"}, {"factor", "扩散系数"}, {"slabDepth", "分块层数"},
        {"operationIndex", "裁剪节点标识"}, {"targetFrameId", "目标坐标系"}, {"sourceFrameId", "源坐标系"}, {"coordinateFrame", "坐标约定"}, {"scope", "测量范围标识"},
        {"unit", "长度单位"}, {"method", "对齐方法"}, {"exactMesh", "指定网格修订"}, {"nominalData", "名义数据修订"}, {"provenance", "参考来源说明"},
        {"geometries", "测量几何"}, {"constraints", "几何约束"}, {"fitPairs", "拟合对应点"}, {"region", "拟合选区"}, {"pinnedMesh", "选区网格修订"},
        {"vertexIds", "顶点编号"}, {"vertexId", "顶点编号"}, {"targetBounds", "目标范围"}, {"targetDirection", "目标方向"}, {"targetNormal", "目标法向"},
        {"radiusRange", "半径范围"}, {"maxFitRms", "拟合 RMS 上限"}, {"minCoverage", "最低覆盖率"}, {"minDirectionCosine", "方向余弦下限"},
        {"kind", "类型"}, {"association", "关联方法"}, {"geometryIndex", "几何编号"}, {"nominalPoint", "名义点坐标"}, {"priority", "优先级"},
        {"weight", "权重"}, {"tolerance", "容差"}, {"sectionPlane", "截面平面编号"}, {"datumCount", "基准数量"}, {"datumOffsets", "基准偏移"},
        {"iterationLimit", "迭代次数上限"}, {"requiresMeasurementQuality", "要求测量质量"}, {"minPairNormalCosine", "对应点法向余弦下限"},
        {"lengthScale", "长度尺度"}, {"rankTolerance", "秩判断容差"}, {"conditionLimit", "条件数上限"}, {"solveTolerance", "求解容差"},
        {"maxAlignmentRms", "对齐 RMS 上限"}, {"maxPairDistance", "对应点距离上限"}, {"minPairCoverage", "对应点覆盖率下限"},
        {"huberDistance", "稳健拟合距离"}, {"minSupportRatio", "支持比例下限"}, {"maxLocalizationSigma", "定位标准差上限"}, {"maxSurfaceFitResidual", "表面拟合残差上限"}};
    return labels.value(key, key);
}
QString GetParameterHelp(const QString& key)
{
    static const QHash<QString, QString> help{
        {"segments","仅作用于本模块的量与单位。按值域从低到高排列连续区间；无穷端段使用恒定色。添加分段后覆盖单一色带，可逐行编辑、上下移动和删除。"},
        {"opacityRange","相对于原有视图透明度的叠加强度。倾斜按本模块当前量值范围递增，反向倾斜递减；不改变几何、筛选或计算结果。"},
        {"displayStyle","控制结果叠加的强度。倾斜／反向倾斜按量值渐变；当前采用统一风格实现，不表示改变切片或模型的空间角度。"},
        {"centerIndex", "未提供时使用当前源数据的截面中心；显式提供可逐项输入两个索引。"},
        {"initialIsoValue", "未提供时使用当前灰度范围（或已指定背景/材料范围）的中值作为初始阈值；表面业务继续定位和检查质量。显式值使用原始灰度单位。"},
        {"roiUsage", "选区裁片：生成完整表面，ROI 内选片以橙色高亮单独显示（3D 面片与 2D 截线），不改变网格；局部表面：只生成 ROI 邻域网格，框外不再出现表面与截线。"},
        {"backgroundSampleRoi", "样本阈值方式下用于估计背景灰度的 ROI；与材料样本 ROI 一起决定 ISO50 阈值。"},
        {"materialSampleRoi", "样本阈值方式下用于估计材料灰度的 ROI；与背景样本 ROI 一起决定 ISO50 阈值。"},
        {"searchDistanceMM", "从轮廓向两侧搜索真实边界的距离（毫米，≥0）；未提供时按各业务默认值（表面测定为 4 体素）。"},
        {"iso", "未提供时，在当前体数据首次进入等值面时按灰度最小值与最大值的中值初始化一次；提供参数后保留手动阈值。"},
        {"minPartVoxels", "小于此体素数的连通域不生成零件。默认 1 保留全部非空连通域；需要噪声过滤时显式提高阈值。"},
        {"threshold", "未提供时使用当前体数据的灰度范围中值；提供后使用原始灰度单位，不随换页或观察覆盖。"},
        {"absoluteIsoValue", "未提供时使用当前灰度范围中值；灰度范围比例模式按当前输入解析比例。"},
        {"backgroundMean", "未提供时采用当前灰度范围下端；可按材料标定覆盖。"},
        {"materialMean", "未提供时采用当前灰度范围上端；可按材料标定覆盖。"},
        {"materialThreshold", "优先使用当前测量表面阈值，或使用当前灰度范围中值；可按所选已有网格显式指定。"},
        {"materialRange", "分别提供背景与材料灰度值；未提供时使用当前输入的原始灰度范围。"},
        {"sampleSpacing", "未提供时使用当前最小体素间距的两倍；可显式覆盖采样间距。"},
        {"maxBoundaryError", "未提供时使用当前最小体素间距的一半；显式值须满足业务误差约束。"},
        {"maxDistance", "未提供时使用当前体数据物理对角线作为搜索上限；可显式缩小搜索范围。"},
        {"datasetId", "留空时使用输入文件名；不影响数据修订的唯一身份。"},
        {"dimensions", "未提供时按 float32 RAW 长度推测立方尺寸并显示；非立方体或手工覆盖时需填写准确 X、Y、Z。"},
        {"spacingLPS", "依次填写 X、Y、Z 轴间距；单位必须与数据来源及后续测量一致。"},
        {"originLPS", "分别填写 LPS 原点的 X、Y、Z 坐标，不需要手工翻转为 RAS。"},
        {"directionLPS", "按行、列逐格填写 3×3 方向矩阵。"},
        {"sourceDigest", "可填写已核实的源文件哈希；留空表示本次未提供摘要。"},
        {"axis", "0＝X 轴，1＝Y 轴，2＝Z 轴；游标操作中 -1 表示不限定单轴。"},
        {"worldAxis", "分别填写旋转轴方向的 X、Y、Z 分量，不能全部为零。"},
        {"windowLevel", "分别填写窗宽和窗位；不勾选“指定”时不修改。"},
        {"transfer", "颜色节点逐行填写灰度及红、绿、蓝分量；透明度节点逐行填写灰度和透明度。"},
        {"visibility", "分别指定是否修改三维切片平面、十字线和切片灰度，再设置启用状态。"},
        {"indexBoxes", "每行定义一个索引盒，分别填写三个轴的最小与最大索引。"},
        {"extent", "分别填写各轴最小与最大索引；不勾选“指定”时不额外限制。"},
        {"target", "selected 表示当前选中零件；也可填零件目录返回的完整绑定对象。"},
        {"parts", "填写零件目录中的完整绑定对象列表，包含标签图修订、标签编号与稳定实例编号。"},
        {"slice", "分别填写源坐标原点、法向和厚度（mm）；不指定时使用三维笔刷。"},
        {"seeds", "每行填写一个种子的 X、Y、Z 索引；拆分时同时填写新标签编号。"},
        {"barriers", "每行填写一个屏障的位置及作用轴，轴为 0、1 或 2。"},
        {"ring", "axis＝网格轴；centerIndex＝其余两轴截面中心索引；threshMin/threshMax＝灰度范围；threshold＝检测阈值；angularMin＝最小角度；ringWidth＝环宽；mode＝Wrap（环绕）/Reflect（反射）；strength＝强度；maxCorrection＝最大校正量。"},
        {"diffusion", "iterations＝迭代次数；threshold＝灰度阈值；factor＝扩散系数；slabDepth＝分块层数。"},
        {"initialPoses", "每组为逐格填写的 4×4 变换矩阵，可添加多组初始位姿。"},
        {"reference", "模板必须填写实际测量选区、名义点/约束、单位和来源；导出后再导入名义参考。"},
        {"recipe", "不勾选“指定”时使用已导入参考中的方案；勾选后可分别编辑几何、约束和对应点。"},
        {"source", "current 表示当前输入；显式修订必须使用实际存在的数据引用。"},
        {"labels", "可选择已有材料标签图；parts 是当前零件标签的便捷引用，精确修订可跨操作复用。"},
        {"materialLabels", "空集合选择全部非零材料标签；填写正整数集合时只测量所选标签，0 为背景。"},
        {"mesh", "选择同一源的采样网格。网格提供查询位置和面积；壁厚两端由原始灰度确定，不要求全局闭合或一致流形。"},
        {"boundaryPolicy","局部策略只接受有充分体数据支撑的测量；缺失方向可能改变最小值时保留未测。严格策略要求所有实际搜索方向都有完整支撑。"},
        {"result", "current 表示本页最近保存的结果修订。"},
        {"targetRequestId", "十进制字符串；0 表示由功能接口选择当前请求。"},
        {"requestId", "current 表示当前计算请求；显式编号使用十进制字符串。"},
        {"previewId", "current 表示当前候选；确认前请核对候选结果。"},
        {"expectedBindingRevision", "current 表示使用当前绑定版本；显式版本用于检查过期输入冲突。"},
        {"expectedCatalogRevision", "current 表示使用当前零件目录版本；显式版本使用十进制字符串。"},
        {"expectedLabelMap", "current 表示使用当前标签图；显式引用使用 实体编号:修订号。"}};
    return help.value(key, "按字段填写；可选项勾选“指定”后生效，未勾选时使用默认值或保持原值。");
}
ParameterChoices GetParameterChoices(const QString& module, const QString& key)
{
    if(module=="Roi" && key=="boundaryDisplay")return {{"Default","原型默认"},{"AllOnTop","边界始终置顶"},{"Off","关闭边界"}};
    if(module=="Roi" && key=="seedRoi")return {{"","使用当前草稿或显式种子"}};
    if (key.endsWith("Roi")) return {{"", key == "protectionRoi" ? "不附加保护区域" : "全部有效数据"}};
    if (module == "Roi" && (key == "roi" || key=="operands" || key=="domainRoi" || key=="stayRoi" || key=="excludedRois")) return {{"", key=="domainRoi"?"源有效域":"请选择正式区域"}};
    if (module == "Alignment") {
        if (key == "computeBackend") return {{"Cpu", "CPU"}, {"Cuda", "CUDA（显式）"}};
        if (key == "metric") return {{"UnsignedDistance", "无符号最近距离"}, {"NominalNormalProjection", "名义面法向投影"}};
        if (key == "measurementMetric") return {{"Radius","半径"},{"Diameter","直径"},{"CenterX","中心 X"},{"CenterY","中心 Y"},{"CenterZ","中心 Z"},{"CenterDistance","两几何中心距"},{"OrientedDirectionAngleDegrees","有向方向夹角（度）"},{"SignedParallelPlaneDistance","有符号平行面距离"},{"FitRms","拟合 RMS"},{"FitMaximum","拟合最大残差"}};
        if (key == "format") return {{"Json", "JSON 完整上下文"}, {"Csv", "CSV 测量表"}};
        if (key == "fileUnit") return {{"ModelUnit", "模型单位"}, {"Millimeter", "毫米"}, {"Meter", "米"}};
        if (key == "inspection" || key == "deviation" || key == "voxelVolume") return {{"current", "最近发布的对应结果"}};
    }
    if (module=="Wall" && key=="boundaryPolicy") return {{"SourceExtentLocal","局部可证明支撑"},{"Complete","所有方向完整支撑"}};
    if ((module == "Wall" || module == "Alignment" || module == "Artifact" || module == "Surface") && key == "source")
        return {{"current", "当前体数据"}};
    if (module == "Wall" && key == "labels") return {{"parts", "当前零件标签"}};
    if ((module == "Wall" || module == "Alignment") && key == "mesh") return {{"surface", "当前有效测量表面"}};
    if ((module == "Wall" || module == "Alignment") && key == "result") return {{"current", "当前业务结果"}};
    if(key=="displayStyle") {
        ParameterChoices choices{{"Constant","恒定"},{"Inclined","倾斜（数值渐变叠加）"},{"InverseInclined","反向倾斜"}};
        if(module=="Wall")choices.prepend({"Overlay","叠加层"});return choices;
    }
    if(module=="Alignment" && key=="palette")return {{"Diverging","蓝—中性色—红"},{"HueLoop","色相环"},{"Gradient","梯度"},{"Constant","恒定"},{"Rainbow","彩虹"},{"InverseRainbow","反向彩虹"}};
    if(module=="Alignment" && key=="rangeMode")return {{"Result","当前偏差有效范围"},{"Manual","自定义颜色范围"}};
    if ((module == "Wall" || module == "Gap") && key == "palette")
        return {{"Constant", "恒定"}, {"Gradient", "梯度"}, {"Rainbow", "彩虹"},
            {"InverseRainbow", "反向彩虹"}, {"HueLoop", "色调环"}};
    if (module == "Wall" && key == "rangeMode") return {{"Result", "当前有效厚度范围"},
        {"Histogram", "当前厚度直方图范围"}, {"Manual", "自定义颜色区间"}};
    if (module == "Gap" && key == "rangeMode") return {{"Result", "当前缺陷体积范围"},
        {"SelectedInterval", "自定义颜色区间"}};
    if (module == "Surface" && key == "purpose") return {{"Determine", "正式测定"}, {"Preview", "预览"}};
    if (module == "View" && key == "viewScope") {
        auto choices = GetParameterChoices(module, "viewId");
        choices.prepend({"slices", "三个切片"}); choices.prepend({"all", "全部四视图"}); return choices;
    }
    if (module == "Artifact" && key == "mode") return {{"Wrap", "环绕"}, {"Reflect", "反射"}};
    if (module == "Wall" && key == "mode") return {{"Continuous", "连续色标"}, {"Tolerance", "公差分布"}};
    if (module == "Wall" && key == "unit") return {{"Millimeter", "毫米（与源几何一致）"}};
    if (key == "evidenceKind") return {{"unconfigured", "未声明"},{"unconfigured-template","尚未配置参考"}, {"real-data", "真实数据"}, {"synthetic-regression", "合成回归"}};
    if (key == "unit") return {{"ModelUnit", "模型单位"}, {"Millimeter", "毫米"}, {"Meter", "米"}};
    if (key == "method") return {{"SequentialPlanes", "依次拟合平面"}, {"PlaneTwoHoles", "一面两孔"}, {"Rps", "参考点系统"}, {"ConstrainedBestFit", "约束最佳拟合"}};
    if (key == "association") return {{"LeastSquares", "最小二乘"}, {"SequentialLeastSquares", "顺序最小二乘"}};
    if (module=="Gap" && key=="roiPolicy")return {{"InsideOnly","只评价区域内部分"},{"WholeIfIntersects","相交后保留整个缺陷"}};
    if (module == "Roi" && key == "shape") return {{"Box","区域盒"},{"RoundedRectangle","圆角矩形"},{"Cone","圆锥"},{"Sphere","球形区域"},{"Cylinder","有限圆柱"},{"Ellipsoid","椭球"},{"EllipticCylinder","有限厚度椭圆区域"},{"HalfSpace","半空间"},{"Contour","平面轮廓与有限厚度"},{"ProjectedContour","冻结视图体积圈选"},{"Brush","画笔路径"},{"MaskReference","已有标签或掩膜"}};
    if (module=="Roi" && key=="selectionMode") return {{"Replace","替换目标全部范围"},{"Add","添加本次选区"},{"Subtract","扣除本次选区"},{"Intersect","与本次选区求交"}};
    if (module=="Roi" && key=="outputMode") return {{"UpdateTarget","更新原区域"},{"CreateNew","建立新区域"}};
    if (module=="Roi" && key=="radiusUnit") return {{"Millimetres","毫米"},{"Voxels","索引体素"}};
    if (module=="Roi" && key=="crackType")return {{"Free","无方向限制"},{"Planar","面状裂纹"},{"Linear","线状裂纹"}};
    if (module=="Roi" && key=="kernelShape")return {{"Sphere","球 / 物理椭球核"},{"Box","立方体核"}};
    if (module=="Roi" && key=="growMode")return {{"Static","种子灰度"},{"Dynamic","当前区域均值"},{"Adaptive","局部区域均值"}};
    if (module=="Roi" && key=="connectivity") return {{"Faces","6 邻接"},{"Full","26 邻接"}};
    if (module == "Crop" && key == "shape") return {{"Box", "盒裁剪"}, {"Plane", "平面裁剪"}, {"Sphere", "球裁剪"}, {"Cylinder", "圆柱裁剪"}};
    if (key == "viewId") return {{"primary-3d", "三维视窗"}, {"slice-top-down", "上下切片"},
        {"slice-front-back", "前后切片"}, {"slice-left-right", "左右切片"}};
    if (key == "componentSelection") return {{"Largest", "最大连通分量"}, {"Seeded", "种子所在分量"}, {"All", "全部分量"}};
    if (key == "isoMode") return {{"AbsoluteValue", "绝对灰度阈值"}, {"DataRangeRatio", "灰度范围比例"}};
    if (key == "removalMode") return {{"None", "不移除"}, {"KeepInside", "保留内部"}, {"RemoveInside", "移除内部"}};
    if (key == "format") return {{"Raw", "原始体数据（RAW）"}, {"Ply", "多边形网格（PLY）"}, {"Stl", "三角网格（STL）"}, {"Obj", "网格模型（OBJ）"}};
    if (key == "evidenceKind") return {{"real-data", "真实数据"}, {"synthetic-regression", "合成回归数据"}};
    if (module == "View" && (key == "quality" || key == "qualityIso" || key == "qualityVolume")) return {{"Auto", "自动"}, {"Low", "低"}, {"High", "高"}, {"XHigh", "超高"}, {"Ultra", "Ultra（既有最高质量档）"}};
    if (module == "View" && key == "mode") return {{"CompositeIsoSurface", "等值面"}, {"CompositeVolume", "体渲染"},
        {"IsoSurface", "等值面（无参考平面）"}, {"Volume", "体渲染（无参考平面）"}};
    return {};
}
QStringList GetBoundParameters(const QString& module, const QString& action)
{
    if (action == "UseData" || action == "GraphInfo" || action == "KeepResult"
        || action == "ReleaseResult" || action == "UnloadResult") return {"graphRevision"};
    if (module=="Roi" && action=="OpenCrop")return {"roi"};
    if (module == "Crop") return {"nodeId", "documentId"};
    if (module == "Part" && IsPartEditAction(action)) {
        QStringList fields{"target", "expectedLabelMap", "expectedCatalogRevision", "previewId"};
        if (action == "Merge") fields.append("parts");
        return fields;
    }
    if (module == "Part") return {"target"};
    if (module == "Artifact") return {"requestId"};
    if (module == "Surface") return {"targetRequestId"};
    if (module == "Alignment") return {"targetRequestId"};
    if (module == "Wall") return {"targetRequestId"};
    if (module == "Data") return {"expectedBindingRevision"};
    return {};
}
QString GetParameterGroup(const QString& module, const QString& key)
{
    if(module=="Data" && QStringList{"dimensions","spacingLPS"}.contains(key))return "尺寸与间距";
    if(module=="View") {
        if(key=="viewId" || key=="viewScope")return "目标视图";
        if(key=="mode")return "呈现模式";
        if(QStringList{"iso","windowLevel","transfer"}.contains(key))return "阈值与灰度";
        if(key=="quality" || key=="qualityIso" || key=="qualityVolume" || key=="opacity")return "显示质量";
        return "显示辅助";
    }
    if(module=="Roi" && key=="name")return "输出命名";
    if(module=="Roi" && (key=="shape" || key=="selectionMode"))return "区域工具";
    if(module=="Surface" && (key=="initialIsoValue" || key=="materialRange"))return "初始阈值";
    if(module=="Wall" && (key=="source" || key=="mesh" || key=="labels"))return "测量输入";
    if(module=="Wall" && key=="evaluationRoi")return "评价范围";
    if(module=="Rotation" && key=="worldAxis")return "旋转轴";
    if(module=="Rotation" && key=="worldCenter")return "旋转中心";
    if(module=="Rotation" && key=="angleDeg")return "旋转角度";
    if(module=="Artifact" && key=="processingRoi")return "输入与结果";
    if(module=="Data" && (key=="originLPS" || key=="directionLPS"))return "高级几何";
    if(module=="Artifact" && QStringList{"protectionRoi","qualityRoi","timeoutMs","angularMin","threshMin","threshMax","mode","maxCorrection","slabDepth"}.contains(key))return "高级设置";
    if(module=="Wall" && QStringList{"materialLabels","materialThreshold","coneAngleDegrees","directionCount","boundaryPolicy","maxBoundaryError"}.contains(key))return "高级设置";
    if(module=="Roi" && QStringList{"boxToSource","direction3D","planeToSource","sourceToView","viewToClip","contours","pathMM","sourceToTarget","meshToSource"}.contains(key))return "精确参数";
    if(module=="Roi" && QStringList{"roi","operands","outputMode","targetSource","domainRoi"}.contains(key))return "输入与输出";
    if(module=="Roi" && QStringList{"group","description","isArchived"}.contains(key))return "精确参数";
    if(module=="Roi")return QStringList{"name","group","description","shape","selectionMode","isArchived"}.contains(key)?"区域信息":"区域几何";
    if(module=="Surface") {
        if(QStringList{"roiUsage","backgroundSampleRoi","materialSampleRoi","searchDistanceMM","method"}.contains(key))return "样本与选区";
        if(key=="parentGeneration")return "高级设置";
        if(QStringList{"componentSelection","seedModelPoint","minimumObjectVoxels"}.contains(key))return "高级设置";
    }
    if (key.endsWith("Roi") || key == "roi") return "作用范围";
    if (key == "sourceDigest" || key == "evidenceKind") return module=="Data"?"高级几何":"高级设置";
    if (QStringList{"source", "labels", "mesh", "result", "inspection", "deviation", "voxelVolume", "target", "parts", "revision", "filePath", "datasetId", "archivePath", "reference"}.contains(key))
        return "输入与结果";
    if (QStringList{"matrix", "boxToSource", "directionLPS", "dimensions", "spacingLPS", "originLPS", "initialPoses", "worldAxis", "worldCenter", "angleDeg", "slice"}.contains(key))
        return "空间与矩阵";
    if (QStringList{"extent", "seedModelPoint", "componentSelection", "indexBoxes"}.contains(key))
        return "作用范围";
    if (key == "ring") return "环状校正";
    if (key == "diffusion") return "扩散校正";
    if (key == "filter" || key == "minVolumeMM3") return "孔隙筛选";
    if (key == "outputPath" || key == "outputDir" || key == "plyPath" || key == "count" || key.endsWith("RequestId")) return "导出与诊断";
    if (QStringList{"palette", "range", "rangeMode", "displayStyle", "opacity", "opacityRange", "segments", "constantColor", "lowColor", "highColor", "belowColor", "aboveColor", "visibility", "isVisible", "axes", "viewId", "viewScope", "planes", "crosshair", "windowLevel", "transfer", "hasLegend", "quality", "qualityIso", "qualityVolume"}.contains(key)
        || (key == "mode" && (module == "Wall" || module == "View" || module == "Gap")))
        return "显示设置";
    if (module == "Part" && QStringList{"name", "colorRGBA", "isSelected", "isReviewed"}.contains(key)) return "零件属性";
    return "算法参数";
}
namespace {
// 后端原文只进日志/诊断面板；界面只显示含中文的简明消息。
bool IsUserFacingMessage(const QString& text)
{
    if (text.isEmpty() || text.size() > 160) return false;
    bool hasCjk = false;
    for (const QChar ch : text)
        if (ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF) { hasCjk = true; break; }
    if (!hasCjk) return false;
    const auto lower = text.toLower();
    for (const auto* token : {"=", "bytes", "ms=", "revision", "token", "binding", "peakworking", "labelbytes"})
        if (lower.contains(QString::fromLatin1(token))) return false;
    return true;
}
} // namespace
QString GetRoiErrorText(int error)
{
    switch(static_cast<RoiError>(error)){
    case RoiError::None:return {};
    case RoiError::Unavailable:return "区域服务当前不可用";
    case RoiError::WrongThread:return "区域操作必须在宿主所属线程执行";
    case RoiError::InvalidRequest:return "区域请求参数无效或组合不适用";
    case RoiError::InvalidGeometry:return "区域几何无效或包含非有限坐标";
    case RoiError::UnsupportedRoi:return "当前图元或方向不支持此操作，请检查工具要求";
    case RoiError::MissingInput:return "缺少源数据、目标区域或必需种子";
    case RoiError::SourceMismatch:return "区域与当前源数据不一致";
    case RoiError::SourceUnresolved:return "无法解析区域引用的源数据";
    case RoiError::RevisionConflict:return "区域或输入修订已变化，请重新准备操作";
    case RoiError::TooLarge:return "区域计算或资源需求超过可支持范围";
    case RoiError::Cancelled:return "区域操作已取消";
    case RoiError::CommitFailed:return "区域结果提交失败";
    case RoiError::DeadlineExceeded:return "区域操作超过截止时间";
    }
    return QString("未知区域错误（%1）").arg(error);
}

RoiSourceKind GetRoiSourceKind(const RoiSourceInfo& source)
{
    const auto& producerId = source.producerId;
    const auto& operationId = source.operationId;
    if (producerId == "org.mvvcvtk.host") return RoiSourceKind::Manual;
    if (producerId == "OrthogonalCrop") return RoiSourceKind::Crop;
    // Global surface publications append a per-generation suffix.
    if (producerId == "surface-determination"
        && operationId.rfind("global-automatic-surface", 0) == 0)
        return RoiSourceKind::Surface;
    if (producerId == "part-segmentation") return RoiSourceKind::Part;
    if (producerId == "metrology-alignment") return RoiSourceKind::Alignment;
    if (producerId == "GapAnalysis") return RoiSourceKind::Gap;
    return RoiSourceKind::Unknown;
}

QString GetRoiSourceKindText(int kind)
{
    switch(static_cast<RoiSourceKind>(kind)){
    case RoiSourceKind::Manual:return QStringLiteral("手动");
    case RoiSourceKind::Crop:return QStringLiteral("裁切");
    case RoiSourceKind::Surface:return QStringLiteral("表面");
    case RoiSourceKind::Part:return QStringLiteral("零件");
    case RoiSourceKind::Alignment:return QStringLiteral("配准/测量");
    case RoiSourceKind::Gap:return QStringLiteral("孔隙");
    case RoiSourceKind::Unknown:return QStringLiteral("未知");
    }
    return QStringLiteral("未知");
}
QString GetFlowText(const QJsonObject& record,bool detailed)
{
    const auto module = record["module"].toString();
    const auto action = record["action"].toString();
    const auto status = record["status"].toString();
    static const QHash<QString, QString> statuses{
        {"Sending", "提交操作"}, {"AcceptedPending", "已接纳，等待执行结果"}, {"Accepted", "请求已接纳"},
        {"Succeeded", "操作成功"}, {"Failed", "操作失败"}, {"Rejected", "操作被拒绝"}, {"InvalidInput", "参数无效"},
        {"Unchanged", "无标签变化"},
        {"Observed", "查询完成"}, {"Published", "结果已发布"}, {"MaskPublished", "掩码已发布"},
        {"PreviewReady", "编辑候选已就绪，请确认编辑或丢弃候选"}, {"Ready", "校正候选已就绪，请发布校正结果"},
        {"Discarded", "候选已丢弃"}, {"Cancelled", "已取消"}, {"CancelledOrInvalidated", "已取消或输入已失效"},
        {"Stopped", "会话已停止"}, {"Exited", "已退出"}, {"SourceChanged", "源数据已变化"}, {"PreviewConfirmed", "裁剪预览已确认"},
        {"SucceededWithDisplayFailure", "业务数据已完成，但显示失败"}, {"ParametersCopied", "参数已复制"},
        {"TemplateExported", "参考模板已导出，请填写测量选区与名义约束"},
        {"ReferencePublished", "名义参考已导入，下一步保存对齐方案"}, {"ArchiveExported", "对齐归档已导出"},
        {"FullyDetermined", "对齐操作完成，约束充分"}, {"Underconstrained", "约束不足"}, {"Degenerate", "几何退化"},
        {"Conflicting", "约束或版本冲突"}, {"NotConverged", "对齐未收敛，质量验收未通过"}, {"Stale", "结果已过期"}};
    QStringList parts;if(detailed)parts<<"#" + record["operationId"].toString();parts<<GetModuleText(module) + " · " + GetActionText(module, action);
    if (record["duplicateCompletion"].toBool()) parts << "异常：收到重复完成通知";
    else if (!record["isTerminal"].toBool() && record.contains("progress"))
        parts << QString("执行进度 %1%").arg(record["progress"].toObject()["percent"].toInt());
    else if (module == "Alignment" && status == "FullyDetermined" && action != "Start") {
        static const QHash<QString, QString> completed{{"SaveRecipe", "对齐方案已保存"}, {"Activate", "对齐结果已应用"},
            {"InspectGeometry","尺寸检测完成"},{"InspectSection","截面检测完成"},{"InspectPair","双几何检测完成"},{"EvaluateSurface","表面偏差检测完成"},{"EvaluateVoxelVolume","体素体积统计完成"},
            {"Deactivate", "对齐结果已停用"}, {"Restore", "归档方案已恢复，下一步重新求解"}, {"Visibility", "结果可见性已设置"}};
        parts << completed.value(action, "对齐操作完成");
    } else parts << statuses.value(status, "操作状态已更新");
    const auto result = record["result"].toObject();
    if(module=="Roi" && result["error"].isDouble()){
        const auto reason=GetRoiErrorText(result["error"].toInt());if(!reason.isEmpty())parts<<reason;
    }
    for (const auto* key : {"message", "error", "hint"}) {
        if (!result[key].isString() || result[key].toString().isEmpty()) continue;
        const auto text = result[key].toString().simplified();
        if (QString::fromLatin1(key) == "message" && !detailed && !IsUserFacingMessage(text)) continue;
        parts << text.left(detailed ? 2000 : 160);
    }
    if (record["isTerminal"].toBool()) {
        for (const auto& field : QVector<std::pair<QString, QString>>{{"partCount", "零件数"}, {"pointCount", "网格点数"},
            {"points", "网格点数"}, {"objectCount", "对象数"}, {"surfaceAreaMM2", "表面积 / mm²"},
            {"surfaceVolumeMM3", "体积 / mm³"},
            {"totalSurfaceAreaMM2", "总面积 / mm²"}, {"validSurfaceAreaMM2", "有效面积 / mm²"},
            {"totalSurfaceVolumeMM3", "总体积 / mm³"}, {"validSurfaceVolumeMM3", "有效体积 / mm³"},
            {"surfaceAreaObjectCount", "面积对象数"}, {"validSurfaceAreaObjectCount", "面积有效对象数"},
            {"surfaceVolumeObjectCount", "体积对象数"}, {"validSurfaceVolumeObjectCount", "体积有效对象数"},
            {"voidVolumeMM3", "孔隙体积（mm³）"}, {"porosityRatio", "孔隙率"},
            {"previewId", "候选编号"}, {"errorCode", "错误码"}, {"failureReason", "失败原因码"}}) {
            const auto value = result[field.first];
            if(!detailed && (field.first=="errorCode" || field.first=="failureReason" || field.first=="previewId"))continue;
            const auto separator = detailed ? QStringLiteral("=") : QStringLiteral(" ");
            if (value.isString() && !value.toString().isEmpty()) parts << field.second + separator + value.toString();
            else if (value.isDouble() && ((!field.first.contains("Code") && field.first != "failureReason") || value.toDouble() != 0))
                parts << field.second + separator + QString::number(value.toDouble(), 'g', 8);
        }
        if (module == "Artifact" && status == "Published") parts << "可选择“使用校正数据”切换当前输入";
        if (module == "Crop" && status == "Published") parts << "可选择“使用裁剪结果”切换当前输入";
        const auto current = record["current"].toObject();
        if (record["isSourceChanged"].toBool()) parts << "当前输入已更新：" + current["datasetId"].toString();
        if(detailed)parts << "耗时 " + record["elapsedMs"].toString() + " 毫秒";
    } else if (detailed && status == "Sending") {
        const auto params = record["parameters"].toObject();
        if (params["filePath"].isString()) parts << "文件：" + params["filePath"].toString().simplified();
        else if (record["source"].toObject()["available"].toBool())
            parts << "输入：" + record["source"].toObject()["datasetId"].toString();
    }
    return parts.join(" ｜ ");
}
}
