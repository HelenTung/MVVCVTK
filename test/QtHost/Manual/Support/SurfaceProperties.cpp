#include "SurfaceProperties.h"
#include "UiText.h"
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <algorithm>
#include <exception>
#include <utility>
namespace Manual {
namespace {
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
    resize(780, 600);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    auto* title = new QLabel(QStringLiteral("表面属性"), this);
    title->setObjectName("surfacePropertiesTitle");
    title->setProperty("prototypeGroupTitle", true);
    layout->addWidget(title);
    auto* description = new QLabel(QStringLiteral("表面网格的测量点、对象状态、面积体积与来源版本；对象明细按页读取，不改变业务结果。"), this);
    description->setObjectName("operationDescription");
    description->setWordWrap(true);
    layout->addWidget(description);

    m_summary = new QTreeWidget(this);
    m_summary->setObjectName("surfacePropertySummary");
    m_summary->setColumnCount(2);
    m_summary->setHeaderLabels({QStringLiteral("项目"), QStringLiteral("值")});
    m_summary->setRootIsDecorated(false);
    m_summary->setAlternatingRowColors(true);
    m_summary->setUniformRowHeights(true);
    m_summary->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_summary->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    layout->addWidget(m_summary, 1);

    auto* caption = new QLabel(QStringLiteral("表面对象"), this);
    caption->setObjectName("operationTitle");
    layout->addWidget(caption);
    m_objects = new QTreeWidget(this);
    m_objects->setObjectName("surfacePropertyObjects");
    m_objects->setColumnCount(9);
    m_objects->setHeaderLabels({QStringLiteral("对象编号"), QStringLiteral("状态"), QStringLiteral("点数"),
        QStringLiteral("三角形数"), QStringLiteral("面积 mm²"), QStringLiteral("面积有效性"),
        QStringLiteral("体积 mm³"), QStringLiteral("体积有效性"), QStringLiteral("体积方法")});
    m_objects->setRootIsDecorated(false);
    m_objects->setAlternatingRowColors(true);
    m_objects->setUniformRowHeights(true);
    m_objects->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_objects->header()->setStretchLastSection(true);
    layout->addWidget(m_objects, 2);

    auto* footer = new QHBoxLayout();
    m_page = new QLabel(QStringLiteral("—"), this);
    footer->addWidget(m_page);
    footer->addStretch(1);
    m_previous = new QPushButton(QStringLiteral("上一页"), this);
    m_previous->setEnabled(false);
    m_nextPage = new QPushButton(QStringLiteral("下一页"), this);
    m_nextPage->setEnabled(false);
    auto* close = new QPushButton(QStringLiteral("关闭"), this);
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
