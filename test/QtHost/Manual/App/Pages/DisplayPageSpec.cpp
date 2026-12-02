#include "PageSpecBuilder.h"
#include <QJsonArray>
#include <QJsonObject>
#include <utility>
#include <vector>

namespace Manual {
using namespace PageSpec;
ProtoPageSpec BuildDisplayPageSpec()
{
    ProtoPageSpec spec;
    spec.id = "display";
    spec.title = "显示";
    spec.hasFooter = false;
    // 空工程引导：只有“打开数据…”一个动作；有输入后由宿主隐藏整组。
    // Stage-15.4 Lane D：引导语降为 muted 摘要，主按钮铺满卡片宽度，形成“说明→操作”层级。
    auto& guide = AddGroup(spec.groups, "打开数据");
    AddField(guide, "display-empty-guide-text", "", "static", "尚未载入体数据。");
    auto& guideOpen = AddField(guide, "open-data-guide", "打开数据…", "button");
    guideOpen.primary = true;
    guideOpen.block = true;
    auto& view = AddGroup(spec.groups, "视图模式");
    AddField(view, "show-3d", "三维显示", "check", "true");
    auto& mode = AddField(view, "display-mode", "", "modes", "IsoSurface");
    Options(mode, {{"IsoSurface", "等值面"}, {"Volume", "体渲染"}});
    mode.columns = 2;
    // Stage-15.4 Lane D：质量挡位不再各占一条独立 label 行；标题内联到挡位行。
    // 原 label 字段隐藏保留 objectName（prototypeField_display-quality-label 等），
    // 仅供既有自动化查询与状态同步，不再占用页面版面。
    auto& qualityLabel = AddField(view, "display-quality-label", "等值面质量", "label");
    qualityLabel.hidden = true;
    auto& quality = AddField(view, "display-quality", "等值面质量", "modes", "High");
    Options(quality, {{"Auto", "自动"}, {"Low", "低"}, {"High", "高"}, {"XHigh", "超高"}, {"Ultra", "Ultra"}});
    quality.columns = 5;
    // 五挡固定网格：窄面板/125% 缩放下不折行，超长时省略文本并在 tooltip 给全称。
    quality.fixedColumns = true;
    auto& volumeQualityLabel = AddField(view, "display-volume-quality-label", "体渲染质量", "label");
    volumeQualityLabel.hidden = true;
    auto& volumeQuality = AddField(view, "display-volume-quality", "体渲染质量", "modes", "High");
    Options(volumeQuality, {{"Auto", "自动"}, {"Low", "低"}, {"High", "高"}, {"XHigh", "超高"}, {"Ultra", "Ultra"}});
    volumeQuality.columns = 5;
    volumeQuality.fixedColumns = true;
    // 3D 与 2D 是显示页的同级分组，不再套“切片”外壳；切片显隐放进 2D 组。
    auto& group3d = AddGroup(spec.groups, "三维显示");
    auto& opacityLabel = AddField(group3d, "display-opacity-label", "不透明度", "label");
    auto& opacity = AddField(group3d, "display-opacity", "", "range", "1");
    opacity.minimum = 0;
    opacity.maximum = 1;
    auto& planes = AddField(group3d, "display-planes", "三维参考平面", "check", "false");
    auto& axes3d = AddField(group3d, "display-axes", "显示三维坐标轴", "check", "false");
    auto& fit = AddField(group3d, "display-fit", "适配三维视图", "button");
    fit.alignLeft = true;

    auto& group2d = AddGroup(spec.groups, "二维切片");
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
    auto& gray = AddGroup(spec.groups, "灰度与等值面");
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
    // 切片位置仍是显示页的直显数值区：既有 display-position/display-slices 截图状态
    // 依赖 ScrollToField 命中可见行，不能默认折叠。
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

}
