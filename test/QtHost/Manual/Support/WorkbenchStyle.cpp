#include "WorkbenchStyle.h"
#include "ThemeTokens.h"
#include <QApplication>
#include <QDialog>
#include <QEvent>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QMessageBox>
#include <QPalette>
#include <QSet>
#include <QWidget>
#include <algorithm>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
namespace Manual {
namespace {
QColor AuditColor(const QColor& color)
{
    if(!qApp->property("uiAuditGrayscale").toBool())return color;
    const auto gray=qGray(color.rgb());return QColor(gray,gray,gray,color.alpha());
}
QString C(const QColor& color)
{
    return AuditColor(color).name(QColor::HexRgb);
}
QString N(double value)
{
    return QString::number(value,'f',1);
}
int QtWeight(int weight)
{
    if(weight>=700)return QFont::Bold;
    if(weight>=600)return QFont::DemiBold;
    if(weight>=500)return QFont::Medium;
    return QFont::Normal;
}
const ThemeTokens& Tokens()
{
    // 原型默认工业深色；浅色切换在后续外观阶段接入。
    return IndustrialDarkTokens();
}
// 公共 token 替换表：全局工作台样式与弹框专用样式共用，保证颜色来源唯一。
void ApplyTokenValues(QString& qss)
{
    const auto& t=Tokens();
    const std::pair<const char*, QString> values[]{
        {"@canvas", C(t.canvas)},
        {"@surface", C(t.surface)},
        {"@inputSurface", C(t.inputSurface)},
        {"@line", C(t.line)},
        {"@divider", C(t.divider)},
        {"@text", C(t.text)},
        {"@muted", C(t.muted)},
        {"@primary", C(t.primary)},
        {"@selected", C(t.selected)},
        {"@controlLine", C(t.controlLine)},
        {"@hoverSurface", C(t.hoverSurface)},
        {"@disabledSurface", C(t.disabledSurface)},
        {"@disabledText", C(t.disabledText)},
        {"@disabledLine", C(t.disabledLine)},
        {"@focus", C(t.focus)},
        {"@error", C(t.error)},
        {"@warning", C(t.warning)},
        {"@panelSoft", C(t.panelSoft)},
        {"@axisX", C(t.axisX)},
        {"@axisY", C(t.axisY)},
        {"@axisZ", C(t.axisZ)},
        {"@cardSurface", C(t.cardSurface)},
        {"@cardBorder", C(t.cardBorder)},
        {"@selectionAccent", C(t.selectionAccent)},
        {"@bodyPt", QString::number(t.bodyPt,'f',1)},
        {"@pageTitlePt", QString::number(t.pageTitlePt,'f',1)},
        {"@dockTitlePt", QString::number(t.dockTitlePt,'f',1)},
        {"@bodyWeight", QString::number(t.bodyWeight)},
        {"@pageTitleWeight", QString::number(t.pageTitleWeight)},
        {"@dockTitleWeight", QString::number(t.dockTitleWeight)},
        {"@groupTitleWeight", QString::number(t.groupTitleWeight)},
        {"@buttonRadius", N(t.buttonRadius)},
        {"@inputRadius", N(t.inputRadius)},
        {"@containerRadius", N(t.containerRadius)},
        {"@dialogRadius", N(t.dialogRadius)}};
    for(const auto& value:values)qss.replace(value.first,value.second);
}
#ifdef _WIN32
using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
DwmSetWindowAttributeFn ResolveDwmSetWindowAttribute()
{
    // 只做一次动态解析：不新增 CMake 链接依赖，缺失时整体降级为无操作。
    static const auto function=[]() -> DwmSetWindowAttributeFn {
        const HMODULE module=::LoadLibraryW(L"dwmapi.dll");
        return module?reinterpret_cast<DwmSetWindowAttributeFn>(
            ::GetProcAddress(module,"DwmSetWindowAttribute")):nullptr;
    }();
    return function;
}
#endif
class DarkTitleBarFilter final : public QObject {
public:
    explicit DarkTitleBarFilter(QObject* parent):QObject(parent){}
protected:
    bool eventFilter(QObject* watched,QEvent* event) override
    {
        if(event->type()==QEvent::Show || event->type()==QEvent::WinIdChange){
            if(auto* widget=qobject_cast<QWidget*>(watched))
                if(widget->isWindow() && widget->internalWinId()
                    && (qobject_cast<QDialog*>(widget) || qobject_cast<QMessageBox*>(widget)))
                    ApplyDarkTitleBar(widget);
        }
        return QObject::eventFilter(watched,event);
    }
};
}
WorkbenchPlotColors GetWorkbenchPlotColors()
{
    const auto& t=Tokens();
    return {AuditColor(t.plot), AuditColor(t.text), AuditColor(t.divider), AuditColor(t.bars),
        AuditColor(t.window), AuditColor(t.iso)};
}

QColor GetWorkbenchViewBorderColor()
{
    return AuditColor(Tokens().divider);
}

QColor GetWorkbenchActiveViewColor()
{
    return AuditColor(Tokens().primary);
}

QFont GetWorkbenchFont()
{
    const auto& t=Tokens();
    QString family=QStringLiteral("Segoe UI");
    // 参考 token families.system.qt 就是 Segoe UI；CJK 由同一回退字族承担，不优先用 Variable 字族。
    for(const auto& candidate:{QStringLiteral("Segoe UI"),QStringLiteral("Microsoft YaHei UI")}){
        if(QFontDatabase().families().contains(candidate)){family=candidate;break;}
    }
    QFont font(family);
    // 显式指定 CJK 回退字族，避免 QPushButton/QToolButton 两条绘制路径隐式回退到不同字族。
    font.setFamilies(QStringList{family, QStringLiteral("Microsoft YaHei UI"), QStringLiteral("Microsoft YaHei")});
    font.setPointSizeF(t.bodyPt);
    font.setWeight(QtWeight(t.bodyWeight));
    font.setStyleStrategy(QFont::PreferAntialias);
    return font;
}

QString GetWorkbenchStyle()
{
    const auto& t=Tokens();
    const auto bodyPx=[&]{return QString::number(std::max(1.0,t.bodyPt*96.0/72.0),'f',0);};
    QString qss=QStringLiteral(R"(
QWidget {
    color: @text;
    font-size: @bodyPtpt;
    font-weight: @bodyWeight;
}
QMainWindow, QWidget#workbench, QDialog { background: @surface; }
/* Wave R4：消息框、按钮盒与进度条统一暗色质感，标准按钮角色与类本身不动。 */
QMessageBox { background: @surface; border: 1px solid @divider; }
QMessageBox QLabel { color: @text; background: transparent; }
QMessageBox QLabel#qt_msgbox_label { color: @text; }
QMessageBox QLabel#qt_msgbox_informativelabel { color: @muted; }
QMessageBox QTextEdit, QMessageBox QTextBrowser {
    background: @inputSurface; color: @text; border: 1px solid @divider;
}
QMessageBox QDialogButtonBox { background: transparent; }
QMessageBox QDialogButtonBox QPushButton {
    min-width: 72px; min-height: 24px; padding: 3px 14px;
}
QMessageBox QDialogButtonBox QPushButton:hover { background: @hoverSurface; }
QMessageBox QDialogButtonBox QPushButton:pressed { background: @selected; }
QMessageBox QDialogButtonBox QPushButton:focus { border: 1px solid @focus; }
QMessageBox QDialogButtonBox QPushButton:disabled {
    background: @disabledSurface; color: @disabledText; border-color: @disabledLine;
}
QDialogButtonBox QPushButton { min-width: 64px; padding: 4px 14px; }
QProgressBar {
    background: @inputSurface; color: @text; border: 1px solid @divider;
    border-radius: 2px; text-align: center;
}
QProgressBar::chunk { background: @primary; border-radius: 1px; }
QProgressBar:disabled { background: @disabledSurface; border-color: @disabledLine; }
QToolBar, QWidget#workbenchTopbar {
    background: @surface; border: 0; spacing: 4px; padding: 4px 7px;
}
QToolBar::separator { width: 1px; background: @divider; margin: 4px 6px; }
QDockWidget {
    color: @text; background: @surface; border: 0;
}
QDockWidget::title {
    background: @surface; color: @text; padding: 3px 9px; text-align: left;
    font-size: @dockTitlePtpt; font-weight: @dockTitleWeight;
    border-bottom: 1px solid @divider;
}
QDockWidget::close-button, QDockWidget::float-button {
    border: 1px solid transparent; border-radius: 2px; background: transparent;
    width: 16px; height: 16px;
}
QDockWidget::close-button:hover, QDockWidget::float-button:hover { background: @hoverSurface; }
QDockWidget::close-button:focus, QDockWidget::float-button:focus { border: 1px dashed @focus; }
QDockWidget#parameterDock::title { font-size: @pageTitlePtpt; font-weight: @pageTitleWeight; }
QMainWindow::separator { width: 5px; height: 5px; background: @canvas; }
QMainWindow::separator:hover { background: @controlLine; }
QSplitter::handle { background: @divider; }
QSplitter::handle:hover { background: @focus; }
QSplitter::handle:disabled { background: @disabledLine; }
QLabel#moduleTitle, QLabel#columnTitle { font-size: @pageTitlePtpt; font-weight: @pageTitleWeight; }
QLabel#operationTitle { font-weight: 600; }
QLabel#operationDescription, QLabel#parameterTitle, QLabel#parameterUnit,
QLabel#currentInputIdentity, QLabel#currentInputGeometry, QLabel#businessInput,
QLabel#businessDisplay, QLabel#moduleNotice, QLabel#selectedObjectSummary,
QLabel#businessMeasurements { color: @muted; }
QLabel#businessStage { color: @text; background: @selected; padding: 4px; border-radius: 0; font-weight: 600; }
QLabel#businessNext { color: @text; }
QLabel#businessRecovery, QLabel#commandRequirement { color: @warning; background: @panelSoft; padding: 8px; }
QLabel#moduleFeedback { color: @muted; border-left: 3px solid @divider; padding-left: 6px; }
QLabel#moduleFeedback[feedbackTone="neutral"] { color: @muted; border-left-color: @divider; }
QLabel#moduleFeedback[feedbackTone="busy"] { color: @text; border-left-color: @primary; background: @selected; }
QLabel#moduleFeedback[feedbackTone="warning"] { color: @warning; border-left-color: @warning; background: @panelSoft; }
QLabel#moduleFeedback[feedbackTone="error"] { color: @error; border-left-color: @error; background: @surface; }
QWidget#businessContext { background: @surface; }
QWidget#businessCommandFooter { border-top: 1px solid @divider; background: @surface; }
QWidget#operationFields, QWidget#sectionFields { background: @surface; }
QWidget#operationPrerequisites { background: @panelSoft; }
QToolButton#showOperationPrerequisites { text-align: left; color: @warning; background: @panelSoft; border: 0; padding: 2px 4px; }
QWidget[propertyRow="true"] { border-bottom: 1px solid @divider; }
QWidget#viewHeader { background: @surface; border-bottom: 1px solid @divider; }
QWidget#viewHeader QPushButton, QWidget#viewHeader QToolButton, QWidget#viewHeader QComboBox {
    padding: 2px 4px; min-height: 22px;
}
QWidget#viewHeader QPushButton[dockTitleButton="true"], QWidget#viewHeader QToolButton[dockTitleButton="true"] {
    padding: 2px; min-width: 22px; max-width: 22px; min-height: 22px; max-height: 22px;
    border: 1px solid transparent; background: transparent;
}
QWidget#viewHeader QPushButton[dockTitleButton="true"]:hover, QWidget#viewHeader QToolButton[dockTitleButton="true"]:hover { background: @hoverSurface; }
QWidget#viewHeader QPushButton[dockTitleButton="true"]:focus, QWidget#viewHeader QToolButton[dockTitleButton="true"]:focus { border: 1px dashed @focus; }
QScrollArea { border: 0; background: @surface; }
QScrollArea > QWidget > QWidget { background: @surface; }
QTreeWidget, QTreeView, QTableView, QTableWidget {
    background: @surface; alternate-background-color: @canvas; color: @text;
    border: 1px solid @divider; gridline-color: @divider;
}
QTreeWidget#workbenchObjects {
    background: @surface; border: 0; outline: 0;
}
/* 显式给出条目字号：只继承 QWidget 时选中行会回落到默认字体，行高与未选中行不一致。 */
QTreeWidget#workbenchObjects::item { padding: 3px 2px; font-size: @bodyPtpt; }
QTreeWidget#workbenchObjects::item:selected { background: @selected; color: @text; font-size: @bodyPtpt; }
QWidget#prototypePageFooter { border-top: 1px solid @divider; background: @surface; }
QLabel#prototypeStatus { color: @muted; padding: 4px 6px; }
/* batch-11：参数栏顶部选中条、只读输入 chips、编辑目标与树底计数。 */
QLabel[roiSelectionSummary="true"] {
    background: @selected; color: @text; border: 1px solid @divider;
    padding: 6px 8px;
}
QWidget[readonlyRef="true"] {
    background: @surface; border: 1px solid @divider;
}
QLabel[roiChip="true"] {
    background: @inputSurface; color: @text; border: 1px solid @controlLine;
    border-radius: 3px; padding: 3px 10px;
}
QLabel[readonlyBadge="true"], QLabel#sceneSelectionCount { color: @muted; }
QLabel[feedbackTone="success"], QLabel#sceneStatus[feedbackTone="success"] {
    color: @text; background: @selected; border-left: 2px solid @primary; padding: 4px 6px;
}
/* 原型 .param-label：高 26；Stage-15.3 统一右栏分区标题层级（12pt/600）。 */
QLabel#prototypeGroupTitle { color: @text; font-weight: 600; min-height: 26px; padding: 0; }
QWidget#prototypePageBody { background: @surface; }
/* 右栏紧凑控件内边距：不改变 objectName/布局结构，只收紧输入与分段按钮。 */
QWidget#prototypePageBody QLineEdit, QWidget#prototypePageBody QComboBox,
QWidget#prototypePageBody QSpinBox, QWidget#prototypePageBody QDoubleSpinBox {
    padding: 2px 6px; min-height: 22px;
}
QWidget#prototypePageBody QToolButton[uiMode="true"] { min-height: 23px; }
QToolButton[uiMode="true"]:checked { border-color: @primary; }
/* 报告工作区标题按 design-spec 页面标题规格渲染。 */
QLabel#reportWorkspaceTitle { font-size: @pageTitlePtpt; font-weight: @pageTitleWeight; }
/* Wave R4：报告工作区分层卡片；表格让出硬高限制后成为主体。 */
QLabel#reportWorkspaceResult { color: @text; font-weight: 600; padding: 2px 0; }
QLabel#reportWorkspaceSummaryTitle { color: @muted; font-weight: 600; padding-top: 2px; }
/* Wave R4.1：摘要卡片限高滚动，卡片样式落在滚动框，标签只负责文本。 */
QScrollArea#reportWorkspaceSummaryScroll {
    background: @inputSurface; border: 1px solid @divider;
    border-radius: @dialogRadiuspx;
}
QScrollArea#reportWorkspaceSummaryScroll > QWidget > QWidget { background: transparent; }
QLabel#reportWorkspaceSummary {
    background: transparent; color: @text; border: 0; padding: 10px 12px;
}
QTableWidget#reportWorkspaceTable {
    background: @surface; alternate-background-color: @canvas;
    border: 1px solid @divider; gridline-color: @divider;
}
QTableWidget#reportWorkspaceTable::item { padding: 2px 8px; }
/* 分析结果窗口：标题/来源卡片与结果表格。 */
QLabel#statisticsTitle { font-size: @pageTitlePtpt; font-weight: @pageTitleWeight; }
QLabel#statisticsProvenance { color: @muted; }
QWidget[statisticsCard="true"] {
    background: @inputSurface; border: 1px solid @divider;
    border-radius: @containerRadiuspx;
}
QLabel#diagnosticsTitle, QLabel#inputDetailsTitle { font-weight: 600; }
QLabel#surfacePropertiesTitle {
    font-size: @pageTitlePtpt; font-weight: @pageTitleWeight; min-height: 0; padding-bottom: 2px;
}
QLabel#diagnosticsHint { color: @muted; }
QLabel#inputDetailsBody {
    background: @inputSurface; border: 1px solid @divider;
    border-radius: @dialogRadiuspx; padding: 10px 12px;
}
QLabel#businessMeasurements {
    color: @text; background: @inputSurface; border: 1px solid @divider;
    border-radius: @dialogRadiuspx; padding: 10px 12px;
}
QTreeWidget#businessResultTable { alternate-background-color: @canvas; }
QLabel#reportSummary {
    background: @inputSurface; color: @text; border: 1px solid @divider;
    border-radius: @dialogRadiuspx; padding: 8px 10px;
}
QLabel[prototypeGroupTitle="true"] { color: @text; font-weight: 600; min-height: 26px; padding: 0; }
/* batch-11/09：只读引用、折叠矩阵、裁切批次卡与 3×3 输入表。 */
QLineEdit[readonlyRefValue="true"] { background: @inputSurface; border: 1px solid @divider; }
QLabel[readonlyState="true"] { color: @muted; }
QLabel[matrixSummary="true"] { color: @muted; }
QWidget[matrixPanel="true"] { background: @surface; border: 1px solid @divider; }
QLineEdit[matrixCell="true"] { padding: 0 2px; }
QLabel[matrixError="true"] { color: @error; }
QLabel[gridHeader="true"] { color: @muted; }
QLabel[staticValue="true"] { color: @muted; }
QWidget[cropCard="true"] { background: @surface; border: 1px solid @divider; border-radius: 2px; }
QLabel[cropCardTitle="true"] { font-weight: @bodyWeight; }
/* Stage-15.4：VGMAX 卡片（无外框，底边分隔）与裁切/姿态轴色标。 */
QWidget[vgmaxCard="true"] {
    background: @cardSurface; border: 0; border-bottom: 1px solid @cardBorder;
    border-radius: 2px;
}
QLabel[axisLabel="X"] { color: @axisX; font-weight: 600; }
QLabel[axisLabel="Y"] { color: @axisY; font-weight: 600; }
QLabel[axisLabel="Z"] { color: @axisZ; font-weight: 600; }
QWidget#prototypePageFooter QPushButton { padding: 2px 14px; min-height: 0; }
QToolButton[uiCompact="true"] { padding: 2px 6px; min-height: 20px; }
QLabel[mutedText="true"] { color: @muted; }
QLabel[feedbackTone="error"] { color: @error; padding: 4px 6px; }
QLabel[feedbackTone="neutral"] { color: @muted; }
QWidget#prototypeGroup[prototypeGroupDivider="true"] { background: transparent; border-top: 1px solid @divider; }
QToolButton[prototypeGroupHeader="true"] {
    text-align: left; background: transparent; border: 0; color: @text; padding: 2px 0;
}
QTreeWidget::item { padding: 5px 3px; }
QTreeWidget::item:selected, QTableView::item:selected, QTreeView::item:selected { background: @selected; color: @text; }
QHeaderView::section {
    background: @surface; color: @muted; border: 0; border-bottom: 1px solid @divider; padding: 5px;
}
/* Wave R4.1：表格左上角表角按钮跟随暗色表头，去掉系统默认纯白块。 */
QTableCornerButton::section {
    background: @surface; border: 0;
    border-right: 1px solid @divider; border-bottom: 1px solid @divider;
}
QPushButton, QToolButton {
    background: @inputSurface; color: @text; border: 1px solid @controlLine;
    border-radius: @buttonRadiuspx; padding: 4px 8px; min-height: 22px;
}
QPushButton:hover, QToolButton:hover { background: @hoverSurface; }
QPushButton:pressed, QToolButton:pressed { background: @selected; }
QPushButton:checked, QToolButton:checked { background: @primary; color: #ffffff; border-color: @controlLine; }
QPushButton:focus, QToolButton:focus { border: 1px solid @focus; }
QPushButton:disabled, QToolButton:disabled {
    background: @disabledSurface; color: @disabledText; border-color: @disabledLine;
}
QPushButton[primaryCommand="true"], QPushButton[uiPrimary="true"], QToolButton[uiPrimary="true"] {
    background: @primary; color: #ffffff; border-color: @primary;
}
QPushButton[primaryCommand="true"]:hover, QPushButton[uiPrimary="true"]:hover { background: @primary; }
QPushButton[primaryCommand="true"]:focus, QPushButton[uiPrimary="true"]:focus { border: 1px solid @focus; }
QPushButton[primaryCommand="true"]:disabled, QPushButton[uiPrimary="true"]:disabled {
    background: @disabledSurface; color: @disabledText; border-color: @disabledLine;
}
QToolButton[uiMode="true"] {
    background: @inputSurface; color: @text; border: 1px solid @controlLine;
    /* 原型 .mode：高 32、padding 3px 7px；固定 3 列时宽度由网格等分。 */
    border-radius: @buttonRadiuspx; padding: 3px 7px; min-height: 24px;
}
QToolButton[uiMode="true"]:hover { background: @hoverSurface; }
/* 选中态：VGMAX 钢蓝底 + 1px 边 + 左 2px 强调条；不再依赖 ✓ 前缀。 */
QToolButton[uiMode="true"]:checked {
    background: @primary; color: #ffffff; font-weight: 600;
    border: 1px solid @selectionAccent; border-left: 2px solid @selectionAccent;
}
QToolButton[uiMode="true"][uiSubMode="true"] { padding: 2px 6px; min-height: 20px; }
/* batch-10 .mode：固定列按钮用 2px 4px 内边距/29px 总高，给 5 运算完整中文标签留宽度。 */
QToolButton[uiMode="true"][fixedGrid="true"] { padding: 2px 4px; min-height: 23px; }
QToolButton[uiMode="true"] QLabel { background: transparent; color: @text; }
QToolButton[uiMode="true"]:checked QLabel { background: transparent; color: #ffffff; }
QToolButton[uiMode="true"]:disabled {
    background: @disabledSurface; color: @disabledText; border-color: @disabledLine;
}
/* 可取消互斥勾选：勾选框外观与右侧文字保持同一基调，选中只改文字色。 */
QCheckBox[uiCheck="true"] { spacing: 6px; padding: 2px 6px; color: @text; }
QCheckBox[uiCheck="true"]:hover { color: @text; }
QCheckBox[uiCheck="true"]:checked { color: @text; }
QCheckBox[uiCheck="true"]:disabled { color: @disabledText; }
/* 顶栏一级按钮：QToolButton[uiMode] + 子 QLabel 统一字体/绘制路径；状态只改底色。 */
QToolButton[uiMode="true"] QLabel#topBarButtonText { color: @text; background: transparent; }
QToolButton[uiMode="true"]:checked QLabel#topBarButtonText,
QToolButton[uiMode="true"][uiPrimary="true"] QLabel#topBarButtonText { color: #ffffff; }
QToolButton[uiMode="true"][uiPrimary="true"] {
    background: @primary; color: #ffffff; border-color: @controlLine;
}
/* 一级栏当前激活项：仅一个蓝底；打开按钮只在 hover/pressed/focus 时蓝底。 */
QToolButton[uiActive="true"] { background: @primary; color: #ffffff; border-color: @primary; }
QToolButton[uiActive="true"] QLabel#topBarButtonText { color: #ffffff; }
QToolButton#openVolume:hover, QToolButton#openVolume:pressed,
QToolButton#openVolume:focus { background: @primary; color: #ffffff; border-color: @primary; }
QToolButton#openVolume:hover QLabel#topBarButtonText,
QToolButton#openVolume:pressed QLabel#topBarButtonText,
QToolButton#openVolume:focus QLabel#topBarButtonText { color: #ffffff; }
QFrame#topBarButtonSeparator { background: @controlLine; border: 0; max-width: 1px; min-width: 1px; margin: 4px 2px; }
QLabel#topBarButtonArrow { color: @text; padding-left: 4px; }
QToolButton:checked QLabel#topBarButtonArrow,
QToolButton[uiPrimary="true"] QLabel#topBarButtonArrow { color: #ffffff; }
QToolButton::menu-indicator { width: 0; image: none; }
QToolButton#histogramToggle::menu-indicator { width: 0; image: none; }
QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox, QTextEdit, QPlainTextEdit {
    background: @inputSurface; color: @text; border: 1px solid @controlLine;
    border-radius: @inputRadiuspx; padding: 3px 6px; min-height: 22px;
    selection-background-color: @primary; selection-color: #ffffff;
}
QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled,
QTextEdit:disabled, QPlainTextEdit:disabled {
    background: @disabledSurface; color: @disabledText; border-color: @disabledLine;
}
QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus,
QTextEdit:focus, QPlainTextEdit:focus { border: 1px solid @focus; }
QLineEdit[uiInvalid="true"], QComboBox[uiInvalid="true"] { border: 2px solid @error; }
QComboBox QAbstractItemView, QMenu {
    background: @surface; color: @text; border: 1px solid @divider; border-radius: 2px;
    selection-background-color: @primary; selection-color: #ffffff; padding: 4px;
}
QMenu::item { padding: 6px 24px 6px 12px; border-radius: 2px; }
QMenu::item:selected { background: @primary; color: #ffffff; }
QMenu::item:disabled { color: @disabledText; }
QMenu::separator { height: 1px; background: @divider; margin: 4px 8px; }
QMenu::right-arrow { width: 8px; height: 8px; margin-right: 6px; }
QCheckBox, QRadioButton { spacing: 6px; border: 1px solid transparent; padding: 1px; }
QCheckBox:focus, QRadioButton:focus { border: 1px dashed @focus; }
QCheckBox::indicator:unchecked {
    width: 12px; height: 12px; background: @inputSurface; border: 1px solid @controlLine;
}
QGroupBox {
    background: @surface; border: 1px solid @controlLine; border-radius: @containerRadiuspx;
    margin-top: 12px; padding-top: 10px;
}
QGroupBox::title {
    subcontrol-origin: margin; left: 8px; padding: 0 4px; color: @text;
    font-size: @dockTitlePtpt; font-weight: @groupTitleWeight;
}
QSlider::groove:horizontal { height: 6px; background: @inputSurface; border: 1px solid @controlLine; }
QSlider::handle:horizontal { width: 12px; margin: -7px 0; background: @text; border: 1px solid @controlLine; border-radius: 1px; }
QSlider::groove:horizontal:disabled { background: @disabledSurface; border-color: @disabledLine; }
QSlider::handle:horizontal:disabled { background: @disabledText; border-color: @disabledLine; }
QTabWidget::pane { border: 1px solid @divider; background: @surface; }
QTabBar::tab {
    background: @inputSurface; color: @text; border: 1px solid @controlLine;
    padding: 7px 10px; border-bottom: 2px solid transparent;
}
QTabBar::tab:selected { background: @surface; color: @text; border-bottom: 2px solid @primary; }
QTabBar::tab:hover { color: @focus; }
QTabBar::tab:disabled { color: @disabledText; }
QToolButton[parameterSection="true"] {
    text-align: left; background: @surface; border: 0; border-bottom: 1px solid @divider;
    color: @text; font-weight: 600; padding: 4px 6px;
}
QScrollBar:vertical { background: @canvas; width: 10px; margin: 0; }
QScrollBar::handle:vertical { background: @controlLine; min-height: 28px; border-radius: 2px; margin: 1px; }
QScrollBar::handle:vertical:hover { background: @muted; }
QScrollBar::handle:vertical:disabled { background: @disabledLine; }
QScrollBar:horizontal { background: @surface; height: 10px; margin: 0; }
QScrollBar::handle:horizontal { background: @controlLine; min-width: 28px; border-radius: 2px; margin: 1px; }
QScrollBar::handle:horizontal:hover { background: @muted; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
QSplitter::handle { background: @canvas; }
QSplitter::handle:horizontal { background: @divider; }
QSplitter::handle:hover { background: @controlLine; }
QToolTip { background: @surface; color: @text; border: 1px solid @controlLine; padding: 4px; }
QStatusBar { background: @surface; color: @muted; }
)");
    ApplyTokenValues(qss);
    qss.replace("@bodyPx",bodyPx());
    return qss;
}

void ApplyDarkTitleBar(QWidget* window)
{
    if(!window || !window->isWindow())return;
#ifdef _WIN32
    // headless/offscreen 平台没有原生 HWND，直接跳过，避免任何 DWM 调用。
    if(QGuiApplication::platformName()!=QStringLiteral("windows"))return;
    // 只读查询已存在的原生句柄；绝不在此处 winId() 强造句柄，
    // 否则会把主窗口的非原生兄弟控件批量提升为 alpha 原生子窗。
    const WId id=window->internalWinId();
    if(!id)return;
    const auto setAttribute=ResolveDwmSetWindowAttribute();
    if(!setAttribute)return;
    const HWND handle=reinterpret_cast<HWND>(id);
    if(!handle)return;
    const BOOL enabled=TRUE;
    // DWMWA_USE_IMMERSIVE_DARK_MODE=20（Win10 2004+），旧版本使用 19。
    if(FAILED(setAttribute(handle,20,&enabled,sizeof(enabled))))
        (void)setAttribute(handle,19,&enabled,sizeof(enabled));
#else
    Q_UNUSED(window);
#endif
}

void InstallWorkbenchWindowTheme()
{
    auto* app=qApp;
    if(!app || app->property("workbenchWindowTheme").toBool())return;
    app->setProperty("workbenchWindowTheme",true);
    app->installEventFilter(new DarkTitleBarFilter(app));
    for(auto* widget:QApplication::topLevelWidgets())
        if(widget->isWindow() && widget->internalWinId()
            && (qobject_cast<QDialog*>(widget) || qobject_cast<QMessageBox*>(widget)))
            ApplyDarkTitleBar(widget);
}

QString GetWorkbenchDialogStyle()
{
    QString qss=QStringLiteral(R"(
QDialog#algoBusyDialog, QDialog#loadStageDialog,
QDialog#reportWindow, QDialog#statisticsWindow, QDialog#inputDetailsDialog {
    background: @surface;
    border: 1px solid @divider;
    border-radius: 2px;
}
QDialog#algoBusyDialog QLabel, QDialog#loadStageDialog QLabel,
QDialog#reportWindow QLabel, QDialog#statisticsWindow QLabel,
QDialog#inputDetailsDialog QLabel { background: transparent; }
QDialog#inputDetailsDialog QLabel#inputDetailsTitle { color: @text; font-weight: 600; }
QDialog#inputDetailsDialog QLabel#inputDetailsBody {
    background: @inputSurface; color: @text; border: 1px solid @divider;
    border-radius: 2px; padding: 10px 12px;
}
QDialog#reportWindow QTabWidget::pane, QDialog#statisticsWindow QTabWidget::pane {
    border: 1px solid @divider; background: @surface;
}
QLabel#algoBusyLabel, QLabel#loadStageLabel { color: @text; }
QLabel#algoBusyPercent { color: @text; font-weight: 600; }
QDialog#algoBusyDialog QProgressBar, QDialog#loadStageDialog QProgressBar {
    background: @inputSurface; border: 1px solid @divider; border-radius: 2px;
    min-height: 6px; max-height: 6px;
}
QDialog#algoBusyDialog QProgressBar::chunk, QDialog#loadStageDialog QProgressBar::chunk {
    background: @primary; border-radius: 1px;
}
QPushButton#algoBusyCancel {
    background: @inputSurface; color: @text; border: 1px solid @controlLine;
    border-radius: 2px; padding: 4px 18px; min-height: 24px; min-width: 72px;
}
QPushButton#algoBusyCancel:hover { background: @hoverSurface; }
QPushButton#algoBusyCancel:pressed { background: @selected; }
QPushButton#algoBusyCancel:disabled {
    background: @disabledSurface; color: @disabledText; border-color: @disabledLine;
}
)");
    ApplyTokenValues(qss);
    return qss;
}
}
