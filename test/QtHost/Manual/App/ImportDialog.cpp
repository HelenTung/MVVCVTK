// 测试用途：导入弹窗实现；尺寸识别/字节校验/会话间距记忆与核心 import-* 字段双向同步。
#include "ImportDialog.h"
#include "TestWindow.h"
#include "VgmaxWorkbenchExtensions.h"
#include "Support/JsonInput.h"
#include "Support/PrototypePage.h"
#include "Support/ThemeTokens.h"
#include "Support/WorkbenchStyle.h"
#include <QAbstractButton>
#include <QApplication>
#include <QButtonGroup>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QPointer>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QShowEvent>
#include <QTimer>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace Manual {
namespace {
std::array<double, 3> g_lastSpacing{0.02, 0.02, 0.02};
bool g_hasSpacing = false;
constexpr double kDefaultSpacing = 0.02;

QString MutedStyle()
{
    const auto color = VgmaxDialog::AuditColor(IndustrialDarkTokens().muted);
    return QStringLiteral("color:%1;").arg(color.name(QColor::HexRgb));
}
QString DimSeparator()
{
    return QStringLiteral(" B");
}
QString FormatBytes(qint64 bytes)
{
    if (bytes < 0) return QStringLiteral("—");
    return QLocale(QLocale::English).toString(static_cast<qlonglong>(bytes));
}
QString NumberText(double value)
{
    return QString::number(value, 'g', 15);
}
bool ToDouble(const QString& text, double& value)
{
    bool ok = false;
    value = QLocale::c().toDouble(text.trimmed(), &ok);
    return ok && std::isfinite(value);
}
bool ToInt(const QString& text, int& value)
{
    bool ok = false;
    value = QLocale::c().toInt(text.trimmed(), &ok);
    return ok && value > 0;
}
QStringList SplitNumbers(const QString& text)
{
    QString normalized = text;
    normalized.replace(QRegularExpression(QStringLiteral("[^0-9eE+\\-.]+")), QStringLiteral(" "));
    return normalized.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
}
}

ImportDialog::ImportDialog(TestWindow& owner, QWidget* parent)
    : VgmaxDialog(QStringLiteral("导入体数据"), parent ? parent : &owner),
      m_owner(owner)
{
    setObjectName(QStringLiteral("vgmaxImportDialog"));
    setMinimumSize(520, 560);
    resize(600, 680);
    BuildUi();
    if (auto* status = findChild<QLabel*>(QStringLiteral("vgmax-dialog-status")))
        status->setObjectName(QStringLiteral("vgmax-import-status"));
    m_status = findChild<QLabel*>(QStringLiteral("vgmax-import-status"));
    m_page = dynamic_cast<PrototypePage*>(m_owner.GetPageWidget(QStringLiteral("import")));
    SyncFromPage();
}

void ImportDialog::BuildUi()
{
    AddSectionTitle(QStringLiteral("文件"));
    auto* fileCard = AddCard(QStringLiteral("vgmax-import-card-file"));
    auto* fileLayout = qobject_cast<QVBoxLayout*>(fileCard->layout());
    auto* modeRow = new QWidget(fileCard);
    auto* modeLayout = new QHBoxLayout(modeRow);
    modeLayout->setContentsMargins(0, 0, 0, 0);
    modeLayout->setSpacing(6);
    m_modeRaw = new QPushButton(QStringLiteral("RAW 文件"), modeRow);
    m_modeRaw->setObjectName(QStringLiteral("vgmax-import-mode-raw"));
    m_modeRaw->setProperty("uiMode", true);
    m_modeRaw->setCheckable(true);
    m_modeTiff = new QPushButton(QStringLiteral("TIFF 序列文件夹"), modeRow);
    m_modeTiff->setObjectName(QStringLiteral("vgmax-import-mode-tiff"));
    m_modeTiff->setProperty("uiMode", true);
    m_modeTiff->setCheckable(true);
    auto* modeGroup = new QButtonGroup(this);
    modeGroup->setExclusive(true);
    modeGroup->addButton(m_modeRaw);
    modeGroup->addButton(m_modeTiff);
    modeLayout->addWidget(m_modeRaw, 1);
    modeLayout->addWidget(m_modeTiff, 1);
    fileLayout->addWidget(modeRow);
    auto* pathRow = new QWidget(fileCard);
    auto* pathLayout = new QHBoxLayout(pathRow);
    pathLayout->setContentsMargins(0, 0, 0, 0);
    pathLayout->setSpacing(6);
    m_pathEdit = new QLineEdit(pathRow);
    m_pathEdit->setObjectName(QStringLiteral("vgmax-import-path"));
    m_pathEdit->setPlaceholderText(QStringLiteral("选择或输入 RAW 数据文件"));
    m_browse = new QPushButton(QStringLiteral("浏览…"), pathRow);
    m_browse->setObjectName(QStringLiteral("vgmax-import-browse"));
    pathLayout->addWidget(m_pathEdit, 1);
    pathLayout->addWidget(m_browse, 0);
    fileLayout->addWidget(pathRow);
    auto* typeRow = new QWidget(fileCard);
    auto* typeLayout = new QHBoxLayout(typeRow);
    typeLayout->setContentsMargins(0, 0, 0, 0);
    typeLayout->setSpacing(6);
    auto* typeLabel = new QLabel(QStringLiteral("数据类型"), typeRow);
    typeLabel->setStyleSheet(MutedStyle());
    m_typeCombo = new QComboBox(typeRow);
    m_typeCombo->setObjectName(QStringLiteral("vgmax-import-type"));
    m_typeCombo->setMinimumWidth(116);
    m_typeCombo->addItem(QStringLiteral("Float32"));
    m_typeCombo->addItem(QStringLiteral("UInt16"));
    m_typeCombo->addItem(QStringLiteral("Float16"));
    auto* orderLabel = new QLabel(QStringLiteral("字节序"), typeRow);
    orderLabel->setStyleSheet(MutedStyle());
    m_orderLittle = new QPushButton(QStringLiteral("小端"), typeRow);
    m_orderLittle->setObjectName(QStringLiteral("vgmax-import-order-little"));
    m_orderLittle->setProperty("uiMode", true);
    m_orderLittle->setCheckable(true);
    m_orderLittle->setChecked(true);
    m_orderBig = new QPushButton(QStringLiteral("大端"), typeRow);
    m_orderBig->setObjectName(QStringLiteral("vgmax-import-order-big"));
    m_orderBig->setProperty("uiMode", true);
    m_orderBig->setEnabled(false);
    m_orderBig->setToolTip(QStringLiteral("大端暂未支持，后续版本提供"));
    typeLayout->addWidget(typeLabel, 0);
    typeLayout->addWidget(m_typeCombo, 0);
    typeLayout->addStretch(1);
    typeLayout->addWidget(orderLabel, 0);
    typeLayout->addWidget(m_orderLittle, 0);
    typeLayout->addWidget(m_orderBig, 0);
    fileLayout->addWidget(typeRow);

    AddSectionTitle(QStringLiteral("体素几何"));
    auto* geometryCard = AddCard(QStringLiteral("vgmax-import-card-geometry"));
    auto* geometryLayout = qobject_cast<QVBoxLayout*>(geometryCard->layout());
    const auto axisRow = [&](const QString& caption, const QString& prefix, QLineEdit** edits,
        const QString& placeholder) {
        auto* row = new QWidget(geometryCard);
        auto* line = new QHBoxLayout(row);
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(6);
        auto* label = new QLabel(caption, row);
        label->setStyleSheet(MutedStyle());
        label->setMinimumWidth(64);
        line->addWidget(label, 0);
        const QStringList names{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
        for (int index = 0; index < 3; ++index) {
            auto* axis = new QLabel(names.at(index), row);
            axis->setStyleSheet(MutedStyle());
            edits[index] = new QLineEdit(row);
            edits[index]->setObjectName(prefix + names.at(index).toLower());
            edits[index]->setPlaceholderText(placeholder);
            edits[index]->setMinimumWidth(0);
            edits[index]->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            line->addWidget(axis, 0);
            line->addWidget(edits[index], 1);
        }
        geometryLayout->addWidget(row);
    };
    axisRow(QStringLiteral("体素数量"), QStringLiteral("vgmax-import-dim-"), m_dim, QStringLiteral("自动"));
    axisRow(QStringLiteral("体素间距 / mm"), QStringLiteral("vgmax-import-spacing-"), m_spacing,
        QStringLiteral("0.02"));
    // 尺寸不再手填时不自动覆盖用户输入。
    for (auto* edit : m_dim)
        connect(edit, &QLineEdit::textEdited, this, [this] { m_dimsAuto = false; });

    auto* matrixCard = AddCard(QStringLiteral("vgmax-import-card-matrix"));
    auto* matrixLayout = qobject_cast<QVBoxLayout*>(matrixCard->layout());
    auto* matrixHeader = new QWidget(matrixCard);
    auto* headerLine = new QHBoxLayout(matrixHeader);
    headerLine->setContentsMargins(0, 0, 0, 0);
    headerLine->setSpacing(6);
    m_matrixToggle = new QToolButton(matrixHeader);
    m_matrixToggle->setObjectName(QStringLiteral("vgmax-import-matrix-toggle"));
    m_matrixToggle->setCheckable(true);
    m_matrixToggle->setText(QStringLiteral("▸ 空间与定位（LPS）"));
    m_matrixToggle->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_matrixSummary = new QLabel(QStringLiteral("标准 LPS 单位矩阵"), matrixHeader);
    m_matrixSummary->setObjectName(QStringLiteral("vgmax-import-matrix-summary"));
    m_matrixSummary->setStyleSheet(MutedStyle());
    headerLine->addWidget(m_matrixToggle, 0);
    headerLine->addStretch(1);
    headerLine->addWidget(m_matrixSummary, 0);
    matrixLayout->addWidget(matrixHeader);
    m_matrixBody = new QWidget(matrixCard);
    auto* bodyLayout = new QVBoxLayout(m_matrixBody);
    bodyLayout->setContentsMargins(0, 2, 0, 0);
    bodyLayout->setSpacing(6);
    auto* originRow = new QWidget(m_matrixBody);
    auto* originLine = new QHBoxLayout(originRow);
    originLine->setContentsMargins(0, 0, 0, 0);
    originLine->setSpacing(6);
    auto* originLabel = new QLabel(QStringLiteral("原点 / mm"), originRow);
    originLabel->setStyleSheet(MutedStyle());
    originLabel->setMinimumWidth(64);
    originLine->addWidget(originLabel, 0);
    const QStringList names{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    for (int index = 0; index < 3; ++index) {
        auto* axis = new QLabel(names.at(index), originRow);
        axis->setStyleSheet(MutedStyle());
        m_origin[index] = new QLineEdit(originRow);
        m_origin[index]->setObjectName(QStringLiteral("vgmax-import-origin-") + names.at(index).toLower());
        m_origin[index]->setMinimumWidth(0);
        m_origin[index]->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        originLine->addWidget(axis, 0);
        originLine->addWidget(m_origin[index], 1);
    }
    bodyLayout->addWidget(originRow);
    auto* matrixGrid = new QGridLayout;
    matrixGrid->setContentsMargins(0, 0, 0, 0);
    matrixGrid->setHorizontalSpacing(4);
    matrixGrid->setVerticalSpacing(4);
    for (int index = 0; index < 9; ++index) {
        m_direction[index] = new QLineEdit(m_matrixBody);
        m_direction[index]->setObjectName(QStringLiteral("vgmax-import-direction-%1").arg(index));
        m_direction[index]->setText(index % 4 == 0 ? QStringLiteral("1") : QStringLiteral("0"));
        m_direction[index]->setAlignment(Qt::AlignCenter);
        matrixGrid->addWidget(m_direction[index], index / 3, index % 3);
        connect(m_direction[index], &QLineEdit::textChanged, this, [this] { UpdateMatrixSummary(); });
    }
    bodyLayout->addLayout(matrixGrid);
    auto* resetRow = new QWidget(m_matrixBody);
    auto* resetLine = new QHBoxLayout(resetRow);
    resetLine->setContentsMargins(0, 0, 0, 0);
    resetLine->setSpacing(6);
    resetLine->addStretch(1);
    auto* reset = new QPushButton(QStringLiteral("恢复单位矩阵"), resetRow);
    reset->setObjectName(QStringLiteral("vgmax-import-reset-direction"));
    resetLine->addWidget(reset, 0);
    bodyLayout->addWidget(resetRow);
    matrixLayout->addWidget(m_matrixBody);
    m_matrixBody->hide();
    connect(m_matrixToggle, &QToolButton::toggled, this, [this](bool expanded) {
        m_matrixExpanded = expanded;
        m_matrixBody->setVisible(expanded);
        m_matrixToggle->setText((expanded ? QStringLiteral("▾ 空间与定位（LPS）")
                                          : QStringLiteral("▸ 空间与定位（LPS）")));
    });
    connect(reset, &QPushButton::clicked, this, [this] {
        for (int index = 0; index < 9; ++index)
            m_direction[index]->setText(index % 4 == 0 ? QStringLiteral("1") : QStringLiteral("0"));
        UpdateMatrixSummary();
        PushGeometryToPage();
        Evaluate();
    });

    AddSectionTitle(QStringLiteral("校验"));
    auto* validationCard = AddCard(QStringLiteral("vgmax-import-card-validation"));
    auto* validationLayout = qobject_cast<QVBoxLayout*>(validationCard->layout());
    m_sequenceLabel = new QLabel(QStringLiteral("尚未选择 TIFF 序列文件夹。"), validationCard);
    m_sequenceLabel->setObjectName(QStringLiteral("vgmax-import-sequence-summary"));
    m_sequenceLabel->setStyleSheet(MutedStyle());
    m_sequenceLabel->hide();
    m_expectedLabel = new QLabel(QStringLiteral("预期体素字节：—"), validationCard);
    m_expectedLabel->setObjectName(QStringLiteral("vgmax-import-bytes-expected"));
    m_actualLabel = new QLabel(QStringLiteral("实际文件字节：—"), validationCard);
    m_actualLabel->setObjectName(QStringLiteral("vgmax-import-bytes-actual"));
    m_deltaLabel = new QLabel(QString(), validationCard);
    m_deltaLabel->setObjectName(QStringLiteral("vgmax-import-bytes-delta"));
    validationLayout->addWidget(m_sequenceLabel, 0);
    validationLayout->addWidget(m_expectedLabel, 0);
    validationLayout->addWidget(m_actualLabel, 0);
    validationLayout->addWidget(m_deltaLabel, 0);

    m_cancel = AddFooterButton(QStringLiteral("取消"), false,
        QStringLiteral("vgmax-import-cancel"));
    m_submit = AddFooterButton(QStringLiteral("开始导入"), true,
        QStringLiteral("vgmax-import-submit"));
    connect(m_cancel, &QPushButton::clicked, this, &QDialog::close);
    connect(m_submit, &QPushButton::clicked, this, &ImportDialog::SubmitForTest);
    connect(m_browse, &QPushButton::clicked, this, [this] {
        QFileDialog dialog(this);
        dialog.setOption(QFileDialog::DontUseNativeDialog, true);
        dialog.setDirectory(m_path.isEmpty() ? QString() : QFileInfo(m_path).absolutePath());
        if (m_mode == QLatin1String("TiffFolder")) {
            dialog.setFileMode(QFileDialog::Directory);
            dialog.setOption(QFileDialog::ShowDirsOnly, true);
            dialog.setWindowTitle(QStringLiteral("选择 TIFF 序列文件夹"));
        } else {
            dialog.setFileMode(QFileDialog::ExistingFile);
            dialog.setNameFilter(QStringLiteral("原始数据 (*.raw *.bin);;所有文件 (*)"));
            dialog.setWindowTitle(QStringLiteral("选择 RAW 数据文件"));
        }
        // 非原生文件对话框保持 VGMAX 暗色视觉与深色原生标题栏（阻塞 exec 语义不变）。
        dialog.setStyleSheet(VgmaxDialog::DialogStyleSheet());
        QTimer::singleShot(0, &dialog, [&dialog] { ApplyDarkTitleBar(&dialog); });
        if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) return;
        SetPathForTest(dialog.selectedFiles().first());
    });
    connect(m_modeRaw, &QPushButton::clicked, this, [this] { SetModeForTest(QStringLiteral("RawFile")); });
    connect(m_modeTiff, &QPushButton::clicked, this, [this] { SetModeForTest(QStringLiteral("TiffFolder")); });
    connect(m_typeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (m_syncing) return;
        m_type = m_typeCombo->currentText();
        PushTypeToPage();
        Evaluate();
    });
    for (auto* edit : m_spacing)
        connect(edit, &QLineEdit::textEdited, this, [this] { m_spacingDirty = true; });
    for (auto* edit : m_origin) Q_UNUSED(edit);
    const auto revalidate = [this] {
        if (m_syncing) return;
        PushGeometryToPage();
        Evaluate();
    };
    for (auto* edit : m_dim) connect(edit, &QLineEdit::editingFinished, this, revalidate);
    for (auto* edit : m_spacing) connect(edit, &QLineEdit::editingFinished, this, revalidate);
    for (auto* edit : m_origin) connect(edit, &QLineEdit::editingFinished, this, revalidate);
    for (auto* edit : m_direction) connect(edit, &QLineEdit::editingFinished, this, revalidate);
    m_pathEdit->setReadOnly(false);
    connect(m_pathEdit, &QLineEdit::editingFinished, this, [this] {
        if (m_syncing) return;
        const auto path = m_pathEdit->text().trimmed();
        if (path != m_path) ApplyPath(path);
    });
}

void ImportDialog::showEvent(QShowEvent* event)
{
    VgmaxDialog::showEvent(event);
    SyncFromPage();
}

void ImportDialog::SyncFromPage()
{
    m_page = dynamic_cast<PrototypePage*>(m_owner.GetPageWidget(QStringLiteral("import")));
    m_syncing = true;
    if (!m_page) {
        m_path.clear();
        m_pathEdit->clear();
        m_type = QStringLiteral("Float32");
        m_typeCombo->setCurrentText(m_type);
        m_syncing = false;
        SetStatusLine(QStringLiteral("导入页尚未就绪。"), true);
        m_submit->setEnabled(false);
        m_valid = false;
        return;
    }
    const auto mode = m_page->GetModesCheckedValue(QStringLiteral("import-mode"));
    m_mode = mode.isEmpty() ? QStringLiteral("RawFile") : mode;
    m_modeRaw->setChecked(m_mode == QLatin1String("RawFile"));
    m_modeTiff->setChecked(m_mode == QLatin1String("TiffFolder"));
    const auto path = m_page->GetFieldValueForTest(QStringLiteral("import-file")).toString();
    m_path = path;
    m_pathEdit->setText(path);
    m_pathEdit->setCursorPosition(0);
    m_pathEdit->setPlaceholderText(m_mode == QLatin1String("TiffFolder")
        ? QStringLiteral("选择或输入 TIFF 序列文件夹") : QStringLiteral("选择或输入 RAW 数据文件"));
    const auto type = m_page->GetFieldValueForTest(QStringLiteral("import-value-type")).toString();
    m_type = type.isEmpty() ? QStringLiteral("Float32") : type;
    m_typeCombo->setCurrentText(m_type);
    const auto dims = m_page->GetFieldValueForTest(QStringLiteral("import-dimension")).toArray();
    // 页面默认尺寸不是弹窗内的用户输入；新文件选择时仍允许按文件名/立方根自动识别。
    m_dimsAuto = true;
    SetDimsFromArray(dims);
    const auto spacing = m_page->GetFieldValueForTest(QStringLiteral("import-spacing")).toArray();
    for (int index = 0; index < 3; ++index) {
        m_spacing[index]->setText(spacing.size() > index
            ? NumberText(spacing.at(index).toDouble()) : NumberText(kDefaultSpacing));
    }
    m_spacingDirty = false;
    const auto origin = m_page->GetFieldValueForTest(QStringLiteral("import-origin")).toArray();
    for (int index = 0; index < 3; ++index) {
        m_origin[index]->setText(origin.size() > index
            ? NumberText(origin.at(index).toDouble()) : QStringLiteral("0"));
    }
    // 页面矩阵字段的模型值是 9 元素数组；兼容数组与文本两种形态。
    const auto directionValue = m_page->GetFieldValueForTest(QStringLiteral("import-direction"));
    if (directionValue.isArray()) {
        const auto values = directionValue.toArray();
        QStringList rows;
        for (int row = 0; row < 3; ++row) {
            QStringList cells;
            for (int column = 0; column < 3; ++column) {
                const int index = row * 3 + column;
                cells.append(index < values.size()
                    ? NumberText(values.at(index).toDouble()) : QStringLiteral("0"));
            }
            rows.append(cells.join(QLatin1Char(' ')));
        }
        SetDirectionFromText(rows.join(QLatin1Char('\n')));
    } else {
        SetDirectionFromText(directionValue.toString());
    }
    UpdateMatrixSummary();
    m_syncing = false;
    Evaluate();
}

void ImportDialog::SetStatusLine(const QString& text, bool error)
{
    m_lastError = error ? text : QString();
    if (m_status) {
        m_status->setObjectName(QStringLiteral("vgmax-import-status"));
        m_status->setText(text);
        m_status->setProperty("uiError", error);
        m_status->setVisible(!text.isEmpty());
        m_status->style()->unpolish(m_status);
        m_status->style()->polish(m_status);
    } else {
        SetStatus(text, error);
    }
}

int ImportDialog::VoxelBytes() const
{
    if (m_type == QLatin1String("UInt16") || m_type == QLatin1String("Float16")) return 2;
    return 4;
}

std::array<double, 3> ImportDialog::SpacingValues() const
{
    std::array<double, 3> values{kDefaultSpacing, kDefaultSpacing, kDefaultSpacing};
    for (int index = 0; index < 3; ++index) {
        double value = 0.0;
        if (!ToDouble(m_spacing[index]->text(), value) || !(value > 0.0)) continue;
        values[index] = value;
    }
    return values;
}

std::array<double, 3> ImportDialog::OriginValues() const
{
    std::array<double, 3> values{};
    for (int index = 0; index < 3; ++index) {
        double value = 0.0;
        if (ToDouble(m_origin[index]->text(), value)) values[index] = value;
    }
    return values;
}

QString ImportDialog::DirectionText() const
{
    QStringList rows;
    for (int row = 0; row < 3; ++row) {
        QStringList cells;
        for (int column = 0; column < 3; ++column) {
            double value = 0.0;
            if (!ToDouble(m_direction[row * 3 + column]->text(), value)) value = 0.0;
            cells.append(NumberText(value));
        }
        rows.append(cells.join(QLatin1Char(' ')));
    }
    return rows.join(QLatin1Char('\n'));
}

bool ImportDialog::SetDimsFromArray(const QJsonArray& dims)
{
    if (dims.size() != 3) return false;
    for (int index = 0; index < 3; ++index) {
        const auto value = dims.at(index);
        m_dim[index]->setText(value.isString() ? value.toString()
            : QString::number(value.toInt()));
    }
    return true;
}

void ImportDialog::SetDirectionFromText(const QString& text)
{
    const auto tokens = SplitNumbers(text);
    QStringList fallback{QStringLiteral("1"), QStringLiteral("0"), QStringLiteral("0"),
        QStringLiteral("0"), QStringLiteral("1"), QStringLiteral("0"),
        QStringLiteral("0"), QStringLiteral("0"), QStringLiteral("1")};
    for (int index = 0; index < 9; ++index) {
        const auto raw = tokens.size() > index ? tokens.at(index) : fallback.at(index);
        double value = 0.0;
        if (!ToDouble(raw, value)) value = index % 4 == 0 ? 1.0 : 0.0;
        m_direction[index]->setText(NumberText(value));
    }
}

void ImportDialog::UpdateMatrixSummary()
{
    if (!m_matrixSummary) return;
    bool identity = true;
    for (int index = 0; index < 9; ++index) {
        double value = 0.0;
        if (!ToDouble(m_direction[index]->text(), value)) { identity = false; break; }
        const double expected = index % 4 == 0 ? 1.0 : 0.0;
        if (std::abs(value - expected) > 1e-12) { identity = false; break; }
    }
    m_matrixSummary->setText(identity ? QStringLiteral("标准 LPS 单位矩阵")
                                      : QStringLiteral("自定义 3×3 方向矩阵"));
}

void ImportDialog::MarkInvalid(QWidget* widget, bool invalid)
{
    if (!widget) return;
    widget->setProperty("uiInvalid", invalid);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

void ImportDialog::PushPathToPage()
{
    if (!m_page || m_syncing) return;
    m_page->SetFieldText(QStringLiteral("import-file"), m_path);
}

void ImportDialog::PushTypeToPage()
{
    if (!m_page || m_syncing) return;
    if (auto* combo = m_page->findChild<QComboBox*>(QStringLiteral("import-value-type"))) {
        const int index = combo->findText(m_type);
        if (index >= 0 && combo->currentIndex() != index) combo->setCurrentIndex(index);
    }
}

void ImportDialog::PushModeToPage()
{
    if (!m_page || m_syncing) return;
    if (m_page->GetModesCheckedValue(QStringLiteral("import-mode")) == m_mode) return;
    if (auto* button = m_page->findChild<QAbstractButton*>(
            QStringLiteral("import-mode-") + m_mode)) button->click();
}

void ImportDialog::PushGeometryToPage()
{
    if (!m_page || m_syncing) return;
    QJsonArray dims;
    for (int index = 0; index < 3; ++index) dims.append(m_dim[index]->text().trimmed());
    if (!dims.at(0).toString().isEmpty() || !dims.at(1).toString().isEmpty()
        || !dims.at(2).toString().isEmpty())
        m_page->SetFieldVectorForTest(QStringLiteral("import-dimension"), dims);
    QJsonArray spacingValues;
    const auto spacing = SpacingValues();
    for (int index = 0; index < 3; ++index) {
        double value = 0.0;
        if (!ToDouble(m_spacing[index]->text(), value)) value = spacing[index];
        spacingValues.append(value);
    }
    m_page->SetFieldVectorForTest(QStringLiteral("import-spacing"), spacingValues);
    QJsonArray originValues;
    const auto origin = OriginValues();
    for (int index = 0; index < 3; ++index) originValues.append(origin[index]);
    m_page->SetFieldVectorForTest(QStringLiteral("import-origin"), originValues);
    m_page->SetFieldText(QStringLiteral("import-direction"), DirectionText());
}

void ImportDialog::ApplyPath(const QString& path)
{
    m_path = path;
    m_pathEdit->setText(path);
    m_pathEdit->setCursorPosition(0);
    if (path.isEmpty()) { Evaluate(); return; }
    const QFileInfo info(path);
    const bool tiff = info.isDir() || m_mode == QLatin1String("TiffFolder");
    if (tiff != (m_mode == QLatin1String("TiffFolder"))) {
        m_mode = tiff ? QStringLiteral("TiffFolder") : QStringLiteral("RawFile");
        m_modeRaw->setChecked(!tiff);
        m_modeTiff->setChecked(tiff);
        m_pathEdit->setPlaceholderText(tiff ? QStringLiteral("选择或输入 TIFF 序列文件夹")
                                            : QStringLiteral("选择或输入 RAW 数据文件"));
    }
    PushModeToPage();
    PushPathToPage();
    // 页面（TIFF 扫描/RAW 尺寸）写入后回读维度与类型。
    if (m_page) {
        m_syncing = true;
        if (tiff) {
            const auto dims = m_page->GetFieldValueForTest(QStringLiteral("import-dimension")).toArray();
            SetDimsFromArray(dims);
            const auto type = m_page->GetFieldValueForTest(QStringLiteral("import-value-type")).toString();
            if (!type.isEmpty()) {
                m_type = type;
                m_typeCombo->setCurrentText(type);
            }
        } else if (m_dimsAuto) {
            const auto dims = m_page->GetFieldValueForTest(QStringLiteral("import-dimension")).toArray();
            SetDimsFromArray(dims);
        }
        m_syncing = false;
    }
    if (!tiff && m_dimsAuto) {
        // 1) RAW 文件名中的 WxHxD；2) 无尺寸时按文件字节精确立方根。
        static const QRegularExpression pattern(QStringLiteral(
            "(?:^|[^0-9])(\\d+)\\s*[xX_]\\s*(\\d+)\\s*[xX_]\\s*(\\d+)(?:[^0-9]|$)"));
        const auto match = pattern.match(info.fileName());
        bool filled = false;
        if (match.hasMatch()) {
            m_dim[0]->setText(match.captured(1));
            m_dim[1]->setText(match.captured(2));
            m_dim[2]->setText(match.captured(3));
            filled = true;
        } else if (info.exists() && info.size() > 0) {
            const qint64 voxels = info.size() / VoxelBytes();
            if (voxels > 0) {
                const auto side = static_cast<qint64>(std::llround(std::cbrt(static_cast<double>(voxels))));
                if (side > 0 && side * side * side == voxels) {
                    for (int index = 0; index < 3; ++index)
                        m_dim[index]->setText(QString::number(side));
                    filled = true;
                }
            }
        }
        if (filled) PushGeometryToPage();
    }
    if (!tiff && !m_spacingDirty && g_hasSpacing) {
        for (int index = 0; index < 3; ++index)
            m_spacing[index]->setText(NumberText(g_lastSpacing[index]));
        PushGeometryToPage();
    }
    Evaluate();
}

bool ImportDialog::SetPathForTest(const QString& path)
{
    if (path.isEmpty()) return false;
    ApplyPath(path);
    return m_valid;
}

void ImportDialog::SetModeForTest(const QString& mode)
{
    if (mode != QLatin1String("RawFile") && mode != QLatin1String("TiffFolder")) return;
    m_mode = mode;
    m_modeRaw->setChecked(mode == QLatin1String("RawFile"));
    m_modeTiff->setChecked(mode == QLatin1String("TiffFolder"));
    m_pathEdit->setPlaceholderText(mode == QLatin1String("TiffFolder")
        ? QStringLiteral("选择或输入 TIFF 序列文件夹") : QStringLiteral("选择或输入 RAW 数据文件"));
    PushModeToPage();
    // 切换模式不把旧路径当作新选择下发给页面（避免页面产生无关扫描错误）；
    // 新文件夹由 SetPathForTest/浏览按钮显式提交。
    Evaluate();
}

void ImportDialog::SetTypeForTest(const QString& type)
{
    m_type = type;
    m_typeCombo->setCurrentText(type);
    PushTypeToPage();
    Evaluate();
}

void ImportDialog::SetSpacingForTest(double sx, double sy, double sz)
{
    m_spacingDirty = true;
    m_spacing[0]->setText(NumberText(sx));
    m_spacing[1]->setText(NumberText(sy));
    m_spacing[2]->setText(NumberText(sz));
    PushGeometryToPage();
    Evaluate();
}

void ImportDialog::SetMatrixExpandedForTest(bool expanded)
{
    if (!m_matrixToggle) return;
    m_matrixToggle->setChecked(expanded);
    if (expanded != m_matrixBody->isVisible()) {
        m_matrixExpanded = expanded;
        m_matrixBody->setVisible(expanded);
        m_matrixToggle->setText((expanded ? QStringLiteral("▾ 空间与定位（LPS）")
                                          : QStringLiteral("▸ 空间与定位（LPS）")));
    }
}

void ImportDialog::ResetEmptyState()
{
    m_path.clear();
    m_pathEdit->clear();
    m_syncing = true;
    if (m_page) {
        const auto dims = m_page->GetFieldValueForTest(QStringLiteral("import-dimension")).toArray();
        SetDimsFromArray(dims);
    }
    m_syncing = false;
    Evaluate();
}

void ImportDialog::Evaluate()
{
    m_valid = false;
    m_expectedBytes = -1;
    m_actualBytes = -1;
    m_tiffScanned = false;
    for (auto* edit : m_dim) MarkInvalid(edit, false);
    MarkInvalid(m_pathEdit, false);
    m_deltaLabel->setText(QString());
    m_sequenceLabel->hide();
    if (m_path.isEmpty()) {
        m_expectedLabel->setText(QStringLiteral("预期体素字节：—"));
        m_actualLabel->setText(QStringLiteral("实际文件字节：—"));
        SetStatusLine(QStringLiteral("尚未选择输入文件。"), false);
        m_submit->setEnabled(false);
        return;
    }
    if (m_page) {
        const auto blocked = m_page->GetImportBlockedReason();
        if (!blocked.isEmpty()) {
            SetStatusLine(QStringLiteral("导入暂不可用：") + blocked, false);
            m_submit->setEnabled(false);
            return;
        }
    }
    const QFileInfo info(m_path);
    if (m_mode == QLatin1String("TiffFolder")) {
        try {
            const auto scan = ScanTiffSeriesFolder(m_path);
            m_sequenceLabel->setText(QStringLiteral("序列 %1 张 · 首张 %2 × %3 · %4")
                .arg(scan.files).arg(scan.width).arg(scan.height)
                .arg(scan.sourceTypeText));
            m_sequenceLabel->show();
            // TIFF 尺寸由首张与文件数决定；写回弹窗字段，提交参数与页面模型一致。
            m_dim[0]->setText(QString::number(scan.width));
            m_dim[1]->setText(QString::number(scan.height));
            m_dim[2]->setText(QString::number(scan.files));
            m_actualBytes = static_cast<qint64>(scan.sourceBytes);
            unsigned long long dataBytes = static_cast<unsigned long long>(VoxelBytes());
            dataBytes *= static_cast<unsigned long long>(scan.width);
            dataBytes *= static_cast<unsigned long long>(scan.height);
            dataBytes *= static_cast<unsigned long long>(scan.files);
            m_expectedBytes = static_cast<qint64>(dataBytes);
            m_expectedLabel->setText(QStringLiteral("预期体素字节（W×H×Z×每体素字节）：%1%2")
                .arg(FormatBytes(m_expectedBytes), DimSeparator()));
            m_actualLabel->setText(QStringLiteral("实际文件总字节：%1%2")
                .arg(FormatBytes(m_actualBytes), DimSeparator()));
            SetStatusLine(QStringLiteral("序列扫描通过：%1 张，首张 %2 × %3。")
                .arg(scan.files).arg(scan.width).arg(scan.height), false);
            m_valid = true;
            m_tiffScanned = true;
            const auto spacing = SpacingValues();
            g_lastSpacing = spacing;
            g_hasSpacing = true;
        } catch (const std::exception& error) {
            MarkInvalid(m_pathEdit, true);
            m_expectedLabel->setText(QStringLiteral("预期体素字节：—"));
            m_actualLabel->setText(QStringLiteral("实际文件字节：—"));
            SetStatusLine(QStringLiteral("TIFF 序列扫描失败：") + QString::fromUtf8(error.what()), true);
        }
        m_submit->setEnabled(m_valid);
        return;
    }
    if (!info.exists() || !info.isFile()) {
        MarkInvalid(m_pathEdit, true);
        m_expectedLabel->setText(QStringLiteral("预期体素字节：—"));
        m_actualLabel->setText(QStringLiteral("实际文件字节：—"));
        SetStatusLine(QStringLiteral("文件不存在或不可读。"), true);
        m_submit->setEnabled(false);
        return;
    }
    int sides[3]{};
    for (int index = 0; index < 3; ++index) {
        if (!ToInt(m_dim[index]->text(), sides[index])) {
            MarkInvalid(m_dim[index], true);
            SetStatusLine(QStringLiteral("体素数量必须为正整数。"), true);
            m_submit->setEnabled(false);
            return;
        }
    }
    unsigned long long expected = static_cast<unsigned long long>(VoxelBytes());
    bool overflow = false;
    for (const int side : sides) {
        if (expected > (std::numeric_limits<unsigned long long>::max)()
            / static_cast<unsigned long long>(side)) { overflow = true; break; }
        expected *= static_cast<unsigned long long>(side);
    }
    if (overflow) {
        SetStatusLine(QStringLiteral("体素字节数溢出。"), true);
        m_submit->setEnabled(false);
        return;
    }
    m_expectedBytes = static_cast<qint64>(expected);
    m_actualBytes = static_cast<qint64>(info.size());
    m_expectedLabel->setText(QStringLiteral("预期体素字节（X×Y×Z×每体素字节）：%1%2")
        .arg(FormatBytes(m_expectedBytes), DimSeparator()));
    m_actualLabel->setText(QStringLiteral("实际文件字节：%1%2")
        .arg(FormatBytes(m_actualBytes), DimSeparator()));
    const qint64 delta = m_actualBytes - m_expectedBytes;
    if (delta != 0) {
        m_deltaLabel->setText(QStringLiteral("字节不一致：相差 %1%2")
            .arg(FormatBytes(delta < 0 ? -delta : delta), DimSeparator()));
        MarkInvalid(m_pathEdit, true);
        for (auto* edit : m_dim) MarkInvalid(edit, true);
        SetStatusLine(QStringLiteral("文件字节与尺寸不一致，不能导入。"), true);
        m_submit->setEnabled(false);
        return;
    }
    m_deltaLabel->setText(QStringLiteral("字节一致。"));
    SetStatusLine(QStringLiteral("校验通过：%1%2 = %3%2")
        .arg(FormatBytes(m_expectedBytes), DimSeparator(), FormatBytes(m_actualBytes)), false);
    m_valid = true;
    const auto spacing = SpacingValues();
    g_lastSpacing = spacing;
    g_hasSpacing = true;
    m_submit->setEnabled(true);
}

bool ImportDialog::GetSubmitEnabledForTest() const
{
    return m_submit && m_submit->isEnabled();
}

QJsonObject ImportDialog::GetStateForTest() const
{
    QJsonArray dims;
    for (auto* edit : m_dim) {
        bool ok = false;
        const int value = QLocale::c().toInt(edit->text().trimmed(), &ok);
        dims.append(ok ? QJsonValue(value) : QJsonValue(edit->text()));
    }
    QJsonArray spacing;
    const auto spacingValues = SpacingValues();
    for (const auto value : spacingValues) spacing.append(value);
    QJsonObject state{
        {"mode", m_mode}, {"path", m_path}, {"type", m_type},
        {"dims", dims}, {"spacing", spacing},
        {"matrixExpanded", m_matrixExpanded},
        {"submitEnabled", GetSubmitEnabledForTest()},
        {"valid", m_valid},
        {"status", m_status ? m_status->text() : QString()},
        {"expectedBytes", QString::number(m_expectedBytes)},
        {"actualBytes", QString::number(m_actualBytes)},
        {"tiffScanned", m_tiffScanned},
        {"hostBlockedReason", m_page ? m_page->GetImportBlockedReason() : QString()},
        {"statusObjectName", m_status ? m_status->objectName() : QString()}};
    return state;
}

void ImportDialog::SubmitForTest()
{
    if (!m_submit || !m_submit->isEnabled() || !m_valid) return;
    if (!m_page || !m_page->onImport) {
        SetStatusLine(QStringLiteral("导入表单尚未就绪。"), true);
        return;
    }
    if (!m_page->GetImportBlockedReason().isEmpty()) {
        SetStatusLine(QStringLiteral("导入暂不可用：") + m_page->GetImportBlockedReason(), true);
        return;
    }
    // 先写隐藏表单模型，保证测试钩子与弹窗读取同一规范字段；提交本身直接走
    // PrototypePage::onImport，不把隐藏页切回右栏，也不点 import-action。
    PushModeToPage();
    PushPathToPage();
    PushTypeToPage();
    PushGeometryToPage();
    QCoreApplication::processEvents();
    bool valid = false;
    const auto params = m_page->CollectForTest(QStringLiteral("Load"), &valid, false);
    if (!valid) {
        SetStatusLine(QStringLiteral("导入参数校验未通过，请检查文件和几何。"), true);
        return;
    }
    g_lastSpacing = SpacingValues();
    g_hasSpacing = true;
    m_submit->setEnabled(false);
    SetStatusLine(QStringLiteral("正在导入…"), false);
    QPointer<ImportDialog> self(this);
    const QPointer<PrototypePage> page(m_page);
    m_page->onImport(params, [self, page](const QString& status, const QJsonObject& result) {
        if (!self) return;
        const bool ok = status == QLatin1String("Succeeded")
            || status == QLatin1String("SucceededWithDisplayFailure");
        if (ok) {
            self->SetStatusLine(QStringLiteral("数据已载入。"), false);
            if (self->m_owner.GetIsReady())
                self->m_owner.ShowPage(QStringLiteral("display"));
            if (page) page->UpdateFooterState();
            return;
        }
        const auto message = result.value(QStringLiteral("message")).toString();
        self->SetStatusLine(message.isEmpty()
            ? QStringLiteral("导入失败：%1").arg(status) : message, true);
        // 保留校验态供用户修正；重新读取 Host 占用原因，避免按钮停在可用假象。
        self->Evaluate();
        if (self->m_submit) self->m_submit->setEnabled(self->m_valid);
    });
}

void ImportDialog::ResetSessionMemoryForTest()
{
    g_lastSpacing = {kDefaultSpacing, kDefaultSpacing, kDefaultSpacing};
    g_hasSpacing = false;
}

QJsonArray ImportDialog::GetSessionSpacingForTest()
{
    QJsonArray values;
    for (const auto value : g_lastSpacing) values.append(value);
    return values;
}

ImportDialog* ShowImportDialog(TestWindow& window)
{
    if (!window.GetIsReady() && !window.GetIsDataEvidenceReady()) {
        // 页面尚未构建时仍允许创建：SyncFromPage 会给出“导入页尚未就绪”。
    }
    auto* dialog = dynamic_cast<ImportDialog*>(window.findChild<QWidget*>(QStringLiteral("vgmaxImportDialog")));
    if (!dialog) {
        dialog = new ImportDialog(window, &window);
        dialog->setAttribute(Qt::WA_DeleteOnClose, false);
    }
    dialog->show();
    dialog->raise();
    return dialog;
}

namespace {
bool HandleImportExtensionState(TestWindow& window, const QString& state)
{
    if (!state.startsWith(QStringLiteral("vgmax-import"))) return false;
    auto* dialog = ShowImportDialog(window);
    if (!dialog) return false;
    const auto pathProperty = qApp->property("vgmax.importPath").toString();
    const auto rawState = state == QLatin1String("vgmax-import-empty")
        || state == QLatin1String("vgmax-import-raw-valid")
        || state == QLatin1String("vgmax-import-raw-mismatch")
        || state == QLatin1String("vgmax-import-matrix")
        || state == QLatin1String("vgmax-import-narrow");
    if (state == QLatin1String("vgmax-import-empty")) {
        dialog->ResetEmptyState();
        return true;
    }
    if (state == QLatin1String("vgmax-import-tiff")) {
        dialog->SetModeForTest(QStringLiteral("TiffFolder"));
        if (!pathProperty.isEmpty()) dialog->SetPathForTest(pathProperty);
        return true;
    }
    if (rawState) {
        dialog->SetModeForTest(QStringLiteral("RawFile"));
        if (!pathProperty.isEmpty()) {
            dialog->SetTypeForTest(QStringLiteral("UInt16"));
            dialog->SetPathForTest(pathProperty);
        }
        if (state == QLatin1String("vgmax-import-matrix")) {
            dialog->resize(600, 760);
            dialog->SetMatrixExpandedForTest(true);
            QCoreApplication::processEvents();
            if (auto* scroll = dialog->findChild<QScrollArea*>(QStringLiteral("vgmax-dialog-scroll")))
                if (auto* card = dialog->findChild<QWidget*>(QStringLiteral("vgmax-import-card-matrix")))
                    scroll->ensureWidgetVisible(card, 0, 8);
        }
        if (state == QLatin1String("vgmax-import-raw-mismatch"))
            dialog->SetMatrixExpandedForTest(false);
        return true;
    }
    return true;
}
}

void WireImportDialog(TestWindow& window)
{
    Q_UNUSED(window);
    RegisterExtensionStateHandler(HandleImportExtensionState);
}
}
