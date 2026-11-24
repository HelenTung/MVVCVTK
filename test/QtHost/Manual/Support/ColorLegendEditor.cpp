#include "ColorLegendEditor.h"
#include "ParameterEditor.h"
#include <QLabel>
#include <QHBoxLayout>
#include <QPushButton>
#include <QScrollArea>
#include <QVariant>
#include <QVBoxLayout>
namespace Manual {
ColorLegendEditor::ColorLegendEditor(QString module, QString action, QJsonObject parameters,
                                     std::function<void(QJsonObject)> submit, QWidget *parent)
    : QDialog(parent, Qt::Tool) {
    const auto ref = parameters[module == "Alignment" ? "deviation" : "result"].toString();
    // 标题不显示修订哈希；用结果类别说明当前编辑对象。
    setWindowTitle(ref.isEmpty() ? QStringLiteral("完整色环")
                                 : QStringLiteral("完整色环 · 当前结果"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(390, 570);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);
    m_applied = new QLabel(this);
    m_applied->setWordWrap(true);
    m_applied->setProperty("mutedText", true);
    layout->addWidget(m_applied);
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    layout->addWidget(scroll, 1);
    m_editor = new ParameterEditor(module, action, {}, parameters, parameters, this);
    m_editor->setObjectName("colorLegendParameters");
    scroll->setWidget(m_editor);
    auto *apply = new QPushButton("应用到此结果", this);
    apply->setObjectName("applyColorLegend");
    auto *actions = new QHBoxLayout;
    actions->addStretch(1);
    actions->addWidget(apply);
    layout->addLayout(actions);
    connect(apply, &QPushButton::clicked, this, [this, submit] {
        try {
            submit(m_editor->GetValue().toObject());
        } catch (const std::exception &e) {
            m_applied->setText(QString::fromUtf8(e.what()));
        }
    });
}
void ColorLegendEditor::SetApplied(const QString &description) { m_applied->setText(description); }
} // namespace Manual
