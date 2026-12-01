#include "SurfaceProperties.h"
#include "ThemeTokens.h"
#include "UiText.h"
#include "VgmaxDialog.h"
#include "WorkbenchStyle.h"
#include <QFrame>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QShowEvent>
#include <QStyle>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <algorithm>
#include <exception>
#include <utility>
namespace Manual {
namespace {
QString Hex(const QColor& color)
{
    return VgmaxDialog::AuditColor(color).name(QColor::HexRgb);
}
// Stage-15.3：统一 VGMAX 暗黑卡片；摘要/对象表格与状态胶囊均从主题 token 派生。
QString SurfacePropertiesStyle()
{
    const auto& tokens = IndustrialDarkTokens();
    QString extra = QStringLiteral(R"(
QLabel#surfacePropertiesTitle {
    color: @text; font-weight: 600; font-size: @pageTitlePtpt; padding-bottom: 2px;
}
QLabel#surfacePropertiesDisplayStatus {
    border-radius: 9px; padding: 2px 10px; font-weight: 600; min-height: 16px;
}
QLabel#surfacePropertiesDisplayStatus[displayState="ready"] {
    background: @primary; color: #ffffff; border: 1px solid @primary;
}
QLabel#surfacePropertiesDisplayStatus[displayState="loading"] {
    background: @inputSurface; color: @text; border: 1px solid @primary;
}
QLabel#surfacePropertiesDisplayStatus[displayState="error"] {
    background: @inputSurface; color: @error; border: 1px solid @error;
}
QLabel#surfacePropertiesDisplayStatus[displayState="idle"] {
    background: @inputSurface; color: @muted; border: 1px solid @divider;
}
QFrame#surfacePropertiesDivider { background: @divider; border: none; max-height: 1px; }
QFrame#surfacePropertySummaryCard, QFrame#surfacePropertyObjectsCard {
    background: @canvas; border: 1px solid @divider; border-radius: 2px;
}
QLabel#surfacePropertySummaryTitle, QLabel#surfacePropertyObjectsTitle {
    color: @muted; font-weight: 600;
}
QTreeWidget#surfacePropertySummary, QTreeWidget#surfacePropertyObjects {
    background: @canvas; alternate-background-color: @inputSurface; color: @text; border: none;
}
QTreeWidget#surfacePropertySummary::item, QTreeWidget#surfacePropertyObjects::item {
    padding: 3px 4px;
}
QTreeWidget#surfacePropertySummary::item:selected, QTreeWidget#surfacePropertyObjects::item:selected {
    background: @selected; color: @text;
}
QHeaderView::section {
    background: @surface; color: @muted; border: none;
    border-bottom: 1px solid @divider; padding: 4px 5px; font-weight: 600;
}
QPushButton#surfacePropertiesClose {
    background: @primary; color: #ffffff; border: 1px solid @primary;
}
QPushButton#surfacePropertiesClose:hover { background: @primary; color: #ffffff; }
)");
    const std::pair<const char*, QString> values[]{
        {"@text", Hex(tokens.text)}, {"@muted", Hex(tokens.muted)},
        {"@divider", Hex(tokens.divider)}, {"@canvas", Hex(tokens.canvas)},
        {"@inputSurface", Hex(tokens.inputSurface)}, {"@selected", Hex(tokens.selected)},
        {"@surface", Hex(tokens.surface)}, {"@primary", Hex(tokens.primary)},
        {"@error", Hex(tokens.error)}};
    for (const auto& value : values) extra.replace(value.first, value.second);
    extra.replace(QStringLiteral("@pageTitlePtpt"),
        QString::number(tokens.pageTitlePt, 'f', 1) + QStringLiteral("pt"));
    return VgmaxDialog::DialogStyleSheet() + extra;
}
QString FormatValue(const QJsonValue& value)
{
    if (value.isNull() || value.isUndefined()) return QStringLiteral("—");
    if (value.isBool()) return value.toBool() ? QStringLiteral("是") : QStringLiteral("否");
    if (value.isDouble()) return QString::number(value.toDouble(), 'g', 7);
    if (value.isString()) { const auto text = value.toString(); return text.isEmpty() ? QStringLiteral("—") : text; }
    if (value.isArray()) {
        QStringList parts; const auto array = value.toArray();
        for (const auto& item : array) parts.append(FormatValue(item));
        return parts.join(QStringLiteral("; "));
    }
    return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
}
quint64 CountValue(const QJsonValue& value)
{
    if (value.isDouble()) return static_cast<quint64>(value.toDouble());
    if (value.isString()) return value.toString().toULongLong();
    return 0;
}
QString FormatCount(const QJsonValue& value)
{
    if (value.isDouble()) return QString::number(static_cast<qulonglong>(value.toDouble()));
    if (value.isString()) return value.toString().isEmpty() ? QStringLiteral("—") : value.toString();
    return QStringLiteral("—");
}
QString ValidityText(int value)
{
    switch (value) {
    case 0: return QStringLiteral("有效");
    case 1: return QStringLiteral("开放表面");
    case 2: return QStringLiteral("非流形");
    case 3: return QStringLiteral("截断");
    case 4: return QStringLiteral("单位未知");
    default: return QStringLiteral("质量不足");
    }
}
QString VolumeMethodText(int value)
{
    switch (value) {
    case 1: return QStringLiteral("带符号");
    case 2: return QStringLiteral("体素");
    default: return QStringLiteral("无");
    }
}
}
SurfacePropertiesDialog::SurfacePropertiesDialog(QWidget* parent)
    : QDialog(parent, Qt::Tool)
{
    setObjectName("surfaceProperties");
    setWindowTitle(QStringLiteral("表面属性"));
    setAttribute(Qt::WA_DeleteOnClose);
    setModal(false);
    setWindowModality(Qt::NonModal);
    setAttribute(Qt::WA_StyledBackground, true);
    // Stage-15.3：VGMAX 暗黑卡片；objectName 与全部公共方法保持不变。
    setStyleSheet(SurfacePropertiesStyle());
    // Wave 3：加宽窗口，确保 9 列对象表完整可见且摘要多行更从容。
    resize(920, 680);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    // 标题行：标题 + 显示就绪状态胶囊，和测试工作台状态行同源。
    auto* header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(10);
    auto* title = new QLabel(QStringLiteral("表面属性"), this);
    title->setObjectName("surfacePropertiesTitle");
    title->setProperty("prototypeGroupTitle", true);
    header->addWidget(title, 0);
    header->addStretch(1);
    m_displayStatus = new QLabel(QStringLiteral("尚未载入显示"), this);
    m_displayStatus->setObjectName("surfacePropertiesDisplayStatus");
    m_displayStatus->setProperty("displayState", "idle");
    m_displayStatus->setAlignment(Qt::AlignCenter);
    header->addWidget(m_displayStatus, 0);
    layout->addLayout(header);
    auto* divider = new QFrame(this);
    divider->setObjectName("surfacePropertiesDivider");
    divider->setFrameShape(QFrame::NoFrame);
    divider->setFixedHeight(1);
    divider->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    layout->addWidget(divider);
    auto* description = new QLabel(QStringLiteral("表面网格的测量点、对象状态、面积体积与来源版本；对象明细按页读取，不改变业务结果。"), this);
    description->setObjectName("operationDescription");
    description->setWordWrap(true);
    layout->addWidget(description);

    auto* summaryCard = new QFrame(this);
    summaryCard->setObjectName("surfacePropertySummaryCard");
    auto* summaryLayout = new QVBoxLayout(summaryCard);
    summaryLayout->setContentsMargins(10, 8, 10, 8);
    summaryLayout->setSpacing(6);
    auto* summaryTitle = new QLabel(QStringLiteral("测量摘要"), summaryCard);
    summaryTitle->setObjectName("surfacePropertySummaryTitle");
    summaryLayout->addWidget(summaryTitle);
    m_summary = new QTreeWidget(summaryCard);
    m_summary->setObjectName("surfacePropertySummary");
    m_summary->setColumnCount(2);
    m_summary->setHeaderLabels({QStringLiteral("项目"), QStringLiteral("值")});
    m_summary->setRootIsDecorated(false);
    m_summary->setAlternatingRowColors(true);
    m_summary->setUniformRowHeights(true);
    // Wave 3：清零树缩进消除左侧空带；摘要至少保留 7 行高度，第 3 行不再被裁半。
    m_summary->setIndentation(0);
    m_summary->setMinimumHeight(136);
    m_summary->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_summary->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    summaryLayout->addWidget(m_summary, 1);
    layout->addWidget(summaryCard, 1);

    auto* objectsCard = new QFrame(this);
    objectsCard->setObjectName("surfacePropertyObjectsCard");
    auto* objectsLayout = new QVBoxLayout(objectsCard);
    objectsLayout->setContentsMargins(10, 8, 10, 8);
    objectsLayout->setSpacing(6);
    auto* caption = new QLabel(QStringLiteral("表面对象"), objectsCard);
    caption->setObjectName("surfacePropertyObjectsTitle");
    objectsLayout->addWidget(caption);
    m_objects = new QTreeWidget(objectsCard);
    m_objects->setObjectName("surfacePropertyObjects");
    m_objects->setColumnCount(9);
    m_objects->setHeaderLabels({QStringLiteral("对象编号"), QStringLiteral("状态"), QStringLiteral("点数"),
        QStringLiteral("三角形数"), QStringLiteral("面积 mm²"), QStringLiteral("面积有效性"),
        QStringLiteral("体积 mm³"), QStringLiteral("体积有效性"), QStringLiteral("体积方法")});
    m_objects->setRootIsDecorated(false);
    m_objects->setAlternatingRowColors(true);
    m_objects->setUniformRowHeights(true);
    m_objects->setIndentation(0);
    m_objects->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_objects->header()->setStretchLastSection(true);
    objectsLayout->addWidget(m_objects, 1);
    layout->addWidget(objectsCard, 2);

    auto* footer = new QHBoxLayout();
    footer->setContentsMargins(0, 0, 0, 0);
    footer->setSpacing(8);
    m_page = new QLabel(QStringLiteral("—"), this);
    m_page->setObjectName("surfacePropertiesPage");
    footer->addWidget(m_page);
    footer->addStretch(1);
    m_previous = new QPushButton(QStringLiteral("上一页"), this);
    m_previous->setObjectName("surfacePropertiesPrevious");
    m_previous->setEnabled(false);
    m_nextPage = new QPushButton(QStringLiteral("下一页"), this);
    m_nextPage->setObjectName("surfacePropertiesNext");
    m_nextPage->setEnabled(false);
    auto* close = new QPushButton(QStringLiteral("关闭"), this);
    close->setObjectName("surfacePropertiesClose");
    footer->addWidget(m_previous);
    footer->addWidget(m_nextPage);
    footer->addWidget(close);
    layout->addLayout(footer);
    connect(m_previous, &QPushButton::clicked, this, [this] {
        LoadPage(m_offset >= m_pageSize ? m_offset - m_pageSize : 0);
    });
    connect(m_nextPage, &QPushButton::clicked, this, [this] {
        if (m_next > m_offset) LoadPage(m_next);
    });
    connect(close, &QPushButton::clicked, this, &QDialog::close);
}
void SurfacePropertiesDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    // 显示后原生顶层句柄已存在；只读 internalWinId()，不强造句柄。
    if (internalWinId()) ApplyDarkTitleBar(this);
}
void SurfacePropertiesDialog::SetDisplayStatus(const QString& text, const QString& state)
{
    if (!m_displayStatus) return;
    m_displayStatus->setText(text);
    m_displayStatus->setProperty("displayState", state);
    m_displayStatus->style()->unpolish(m_displayStatus);
    m_displayStatus->style()->polish(m_displayStatus);
}
void SurfacePropertiesDialog::ShowProperties(PageReader reader, std::size_t pageSize)
{
    m_reader = std::move(reader);
    m_pageSize = pageSize ? pageSize : 100;
    LoadPage(0);
    show();
    raise();
    activateWindow();
}
void SurfacePropertiesDialog::LoadPage(std::uint64_t offset)
{
    if (!m_reader) return;
    try {
        const auto summary = m_reader(offset, m_pageSize);
        m_offset = offset;
        m_total = CountValue(summary["objectCount"]);
        m_next = CountValue(summary["nextObjectOffset"]);
        m_complete = summary["objectsComplete"].toBool(false);
        FillSummary(summary);
        FillObjects(summary);
        m_previous->setEnabled(m_offset > 0);
        m_nextPage->setEnabled(!m_complete && m_next > m_offset);
        if (m_total == 0) m_page->setText(QStringLiteral("无表面对象"));
        else m_page->setText(QStringLiteral("对象 %1–%2 / 共 %3").arg(m_offset + 1)
            .arg(std::min<std::uint64_t>(m_next, m_total)).arg(m_total));
    } catch (const std::exception& e) {
        m_summary->clear();
        m_objects->clear();
        m_summary->addTopLevelItem(new QTreeWidgetItem(QStringList{QStringLiteral("读取失败"), QString::fromUtf8(e.what())}));
        m_page->setText(QStringLiteral("—"));
        SetDisplayStatus(QStringLiteral("读取失败"), QStringLiteral("error"));
        m_previous->setEnabled(m_offset > 0);
        m_nextPage->setEnabled(false);
    }
}
void SurfacePropertiesDialog::FillSummary(const QJsonObject& summary)
{
    m_summary->clear();
    const auto add = [this](const QString& name, const QString& value, const QString& detail = {}) {
        auto* item = new QTreeWidgetItem(QStringList{name, value});
        if (!detail.isEmpty()) item->setToolTip(1, detail);
        m_summary->addTopLevelItem(item);
    };
    const auto purpose = summary["purpose"].toInt();
    add(QStringLiteral("结果归属"), purpose == 2 ? QStringLiteral("测量") : purpose == 1 ? QStringLiteral("预览") : QStringLiteral("—"));
    add(QStringLiteral("输入状态"), summary.contains("isCurrentInput")
        ? (summary["isCurrentInput"].toBool() ? QStringLiteral("当前输入") : QStringLiteral("旧来源")) : QStringLiteral("—"));
    add(QStringLiteral("测定方法"), summary["method"].toInt() == 7 ? QStringLiteral("全局自动") : QStringLiteral("—"));
    add(QStringLiteral("有效测量点"), FormatCount(summary["acceptedPoints"]));
    add(QStringLiteral("无效点"), FormatCount(summary["rejectedPoints"]));
    add(QStringLiteral("低对比度点"), FormatCount(summary["lowContrastPoints"]));
    add(QStringLiteral("截断点"), FormatCount(summary["truncatedPoints"]));
    add(QStringLiteral("网格点数"), FormatCount(summary["points"]));
    add(QStringLiteral("表面对象数"), FormatCount(summary["objectCount"]));
    add(QStringLiteral("有效面积对象数"), FormatCount(summary["validSurfaceAreaObjectCount"]));
    add(QStringLiteral("有效体积对象数"), FormatCount(summary["validSurfaceVolumeObjectCount"]));
    add(QStringLiteral("截断对象数"), FormatCount(summary["truncatedSurfaceObjectCount"]));
    add(QStringLiteral("闭合体积对象数"), FormatCount(summary["closedSurfaceVolumeObjectCount"]));
    add(QStringLiteral("有效表面积 mm²"), FormatValue(summary["validSurfaceAreaMM2"]));
    add(QStringLiteral("总表面积 mm²"), FormatValue(summary["totalSurfaceAreaMM2"]));
    add(QStringLiteral("有效体积 mm³"), FormatValue(summary["validSurfaceVolumeMM3"]));
    add(QStringLiteral("总体积 mm³"), FormatValue(summary["totalSurfaceVolumeMM3"]));
    add(QStringLiteral("来源版本"), FormatValue(summary["source"]));
    add(QStringLiteral("结果数据"), FormatValue(summary["generation"]));
    add(QStringLiteral("网格版本"), FormatValue(summary["mesh"]));
    add(QStringLiteral("结果版本"), FormatValue(summary["resultRevision"]));
    add(QStringLiteral("请求编号"), FormatValue(summary["requestId"]));
    add(QStringLiteral("模型单位"), FormatValue(summary["modelUnit"]));
    add(QStringLiteral("坐标框架"), FormatValue(summary["coordinateFrame"]));
    add(QStringLiteral("结果范围"), FormatValue(summary["resultScope"]));
    add(QStringLiteral("算法版本"), FormatValue(summary["algorithmRevision"]));
    add(QStringLiteral("参数指纹"), FormatValue(summary["parameterFingerprint"]));
    const auto parameters = summary["canonicalParameters"].toString();
    add(QStringLiteral("规范参数"), parameters.isEmpty() ? QStringLiteral("—") : parameters, parameters);
    QStringList inputs;
    const auto inputValues = summary["inputs"].toArray();
    for (const auto& value : inputValues) {
        const auto input = value.toObject();
        inputs.append(QStringLiteral("%1=%2").arg(input["role"].toString(), input["revision"].toString()));
    }
    add(QStringLiteral("输入"), inputs.isEmpty() ? QStringLiteral("—") : inputs.join(QStringLiteral("; ")), inputs.join(QStringLiteral("; ")));
    // 显示完成态与业务成功分开：失败/分批载入/完整就绪直接给出可核对文字。
    // Host 原文可能为英文工程报错，只在含中文且无内部字段时作为悬浮提示。
    const auto displayMessage = FormatValue(summary["displayMessage"]);
    add(QStringLiteral("显示状态"), SurfaceDisplayStatusText(summary),
        displayMessage == QStringLiteral("—") ? QString()
            : GetUserFacingMessage(displayMessage));
    add(QStringLiteral("显示完整性"), FormatValue(summary["isDisplayComplete"]));
    add(QStringLiteral("显示失败"), FormatValue(summary["hasDisplayFailure"]));
    add(QStringLiteral("显示批次"), QStringLiteral("%1 / %2")
        .arg(FormatValue(summary["displayLoadedBatches"]), FormatValue(summary["displayRequestedBatches"])));
    // 顶部胶囊与摘要“显示状态”同源：失败红态、完整就绪主色、分批载入描边态。
    const bool empty = summary.isEmpty();
    const bool failure = summary["hasDisplayFailure"].toBool();
    const bool complete = summary["isDisplayComplete"].toBool();
    SetDisplayStatus(empty ? QStringLiteral("—") : SurfaceDisplayStatusText(summary),
        empty ? QStringLiteral("idle") : failure ? QStringLiteral("error")
            : complete ? QStringLiteral("ready") : QStringLiteral("loading"));
}
void SurfacePropertiesDialog::FillObjects(const QJsonObject& summary)
{
    m_objects->clear();
    const auto values = summary["objects"].toArray();
    for (const auto& value : values) {
        const auto object = value.toObject();
        QString status = object["closed"].toBool() ? QStringLiteral("闭合") : QStringLiteral("开放");
        status += object["manifold"].toBool() ? QStringLiteral(" · 流形") : QStringLiteral(" · 非流形");
        if (object["truncated"].toBool()) status += QStringLiteral(" · 截断");
        if (!object["orientationValid"].toBool()) status += QStringLiteral(" · 方向无效");
        m_objects->addTopLevelItem(new QTreeWidgetItem(QStringList{
            FormatValue(object["objectIndex"]), status, FormatValue(object["pointCount"]), FormatValue(object["triangleCount"]),
            FormatValue(object["area"]), ValidityText(object["areaValidity"].toInt()), FormatValue(object["volume"]),
            ValidityText(object["volumeValidity"].toInt()), VolumeMethodText(object["volumeMethod"].toInt())}));
    }
}
} // namespace Manual
