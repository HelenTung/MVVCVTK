// 测试用途：Stage-15.4 模型姿态非模态弹窗（vgmaxPoseDialog）。
// 平移/旋转输入镜像右栏 pose 页 canonical 字段；确认/取消/撤销复用页面页脚提交链，
// 变换矩阵由页面 UpdatePosePreview 统一合成，弹窗只读回显。
#include "ModelPoseDialog.h"
#include "App/TestWindow.h"
#include "App/VgmaxWorkbenchExtensions.h"
#include "Support/PrototypePage.h"
#include "Support/ThemeTokens.h"
#include <QAbstractButton>
#include <QButtonGroup>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFont>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStringList>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <cmath>
#include <functional>
#include <utility>

namespace Manual {
namespace {
constexpr int kSyncIntervalMs = 250;
const QString kModeTranslate = QStringLiteral("translate");
const QString kModeRotate = QStringLiteral("rotate");

bool ToDouble(const QString& text, double& value)
{
    bool ok = false;
    value = text.trimmed().toDouble(&ok);
    return ok && std::isfinite(value);
}

// 系统区域设置的 zeroDigit 可能不是 ASCII 数字；数列控件统一退回 C 数字区域。
QLocale NumericLocale()
{
    auto locale = QLocale();
    if (!locale.zeroDigit().isDigit()) locale = QLocale::c();
    locale.setNumberOptions(QLocale::OmitGroupSeparator);
    return locale;
}

QString CompactNumber(double number)
{
    if (!std::isfinite(number)) return {};
    if (std::trunc(number) == number && std::abs(number) < 9.0e15)
        return QString::number(static_cast<qint64>(number));
    return QString::number(number, 'g', 12);
}

QString PageValueText(const QJsonValue& value)
{
    if (value.isDouble()) return CompactNumber(value.toDouble());
    if (value.isString()) {
        double number = 0.0;
        if (ToDouble(value.toString(), number)) return CompactNumber(number);
        return value.toString();
    }
    if (value.isBool()) return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    return {};
}

QString VectorText(const QJsonValue& value)
{
    const auto array = value.toArray();
    if (array.size() != 3) return QStringLiteral("0, 0, 0");
    QStringList parts;
    for (const auto& item : array) parts << PageValueText(item);
    return parts.join(QStringLiteral(", "));
}

QString AxisText(const QString& axis)
{
    if (axis == QLatin1String("1")) return QStringLiteral("Y");
    if (axis == QLatin1String("2")) return QStringLiteral("Z");
    return QStringLiteral("X");
}

class VisibilityTimerGate final : public QObject {
public:
    VisibilityTimerGate(QTimer* timer, QObject* parent, std::function<void()> onShow = {})
        : QObject(parent), m_timer(timer), m_onShow(std::move(onShow)) {}
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (m_timer) {
            if (event->type() == QEvent::Show) {
                if (m_onShow) m_onShow();
                m_timer->start();
            } else if (event->type() == QEvent::Hide || event->type() == QEvent::Destroy) {
                m_timer->stop();
            }
        }
        return QObject::eventFilter(watched, event);
    }
private:
    QPointer<QTimer> m_timer;
    std::function<void()> m_onShow;
};

// 右栏姿态摘要卡：状态/模式/位移与弹窗共享同一页面投影。
QWidget* BuildPoseSummary(const ProtoField& field, QWidget* parent)
{
    Q_UNUSED(field);
    auto* card = new QWidget(parent);
    card->setProperty("vgmaxCard", true);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);
    auto* title = new QLabel(QStringLiteral("姿态摘要"), card);
    title->setProperty("prototypeGroupTitle", true);
    auto* state = new QLabel(QStringLiteral("状态：未编辑"), card);
    state->setObjectName(QStringLiteral("pose-summary-state"));
    state->setWordWrap(true);
    auto* detail = new QLabel(QStringLiteral("模式：平移 · 位移 0, 0, 0"), card);
    detail->setObjectName(QStringLiteral("pose-summary-detail"));
    detail->setProperty("mutedText", true);
    detail->setWordWrap(true);
    auto* open = new QPushButton(QStringLiteral("打开姿态窗口…"), card);
    open->setObjectName(QStringLiteral("pose-open-dialog"));
    open->setProperty("uiPrimary", true);
    open->setCursor(Qt::PointingHandCursor);
    open->setMinimumHeight(28);
    QObject::connect(open, &QPushButton::clicked, card, [card] {
        for (auto* widget = card->parentWidget(); widget; widget = widget->parentWidget())
            if (auto* page = dynamic_cast<PrototypePage*>(widget)) {
                page->InvokePageAction(QStringLiteral("pose-open-dialog"));
                return;
            }
    });
    layout->addWidget(title);
    layout->addWidget(state);
    layout->addWidget(detail);
    layout->addWidget(open);
    return card;
}

void UpdatePoseSummary(PrototypePage* page)
{
    if (!page) return;
    auto* confirm = page->findChild<QPushButton*>(QStringLiteral("pose-confirm"));
    const bool editing = confirm && !confirm->isHidden();
    auto* undo = page->findChild<QPushButton*>(QStringLiteral("pose-undo"));
    const bool undoable = undo && undo->isEnabled();
    const auto setLabel = [page](const char* name, const QString& text) {
        auto* label = page->findChild<QLabel*>(QString::fromLatin1(name));
        if (label && label->text() != text) label->setText(text);
    };
    const auto state = editing ? QStringLiteral("编辑中")
        : undoable ? QStringLiteral("已提交（可撤销）") : QStringLiteral("未编辑");
    setLabel("pose-summary-state", QStringLiteral("状态：") + state);
    const auto mode = page->GetModesCheckedValue(QStringLiteral("pose-mode"));
    QString detail;
    if (mode == kModeRotate) {
        const auto angle = PageValueText(page->GetFieldValueForTest(QStringLiteral("pose-scalar")));
        detail = QStringLiteral("旋转 · %1 轴 %2° · 中心 %3")
                     .arg(AxisText(page->GetModesCheckedValue(QStringLiteral("pose-axis"))),
                         angle.isEmpty() ? QStringLiteral("0") : angle,
                         VectorText(page->GetFieldValueForTest(QStringLiteral("pose-center"))));
    } else {
        detail = QStringLiteral("平移 · 位移 ")
            + VectorText(page->GetFieldValueForTest(QStringLiteral("pose-translation")));
    }
    setLabel("pose-summary-detail", QStringLiteral("模式：") + detail);
    // 页面提交/取消会把正文禁用；摘要入口在正文内，需要保持可再次打开窗口。
    if (!editing) {
        if (auto* body = page->findChild<QWidget*>(QStringLiteral("prototypePageBody")))
            if (!body->isEnabled()) page->SetBodyEnabled(true);
    }
}

void DecoratePosePage(PrototypePage& page)
{
    if (auto* window = dynamic_cast<TestWindow*>(page.window())) {
        const QPointer<TestWindow> windowGuard(window);
        const QPointer<PrototypePage> pageGuard(&page);
        page.onExternalAction = [windowGuard, pageGuard](const QString& actionId) -> bool {
            if (!windowGuard) return false;
            if (actionId == QLatin1String("pose-open-dialog")) {
                ShowModelPoseDialog(*windowGuard);
                return true;
            }
            static const QStringList footerActions{QStringLiteral("pose-begin"),
                QStringLiteral("pose-confirm"), QStringLiteral("pose-cancel"),
                QStringLiteral("pose-undo")};
            if (!footerActions.contains(actionId)) return false;
            if (!pageGuard) return false;
            if (auto* button = pageGuard->findChild<QPushButton*>(actionId)) {
                if (button->isEnabled()) button->click();
                return true;
            }
            return false;
        };
        page.onRevealField = [windowGuard](const QString& fieldId,
                                   const QString& value) -> QWidget* {
            if (!windowGuard) return nullptr;
            auto* widget = ShowModelPoseDialog(*windowGuard);
            auto* dialog = dynamic_cast<ModelPoseDialog*>(widget);
            return dialog ? dialog->MirrorForField(fieldId, value) : nullptr;
        };
    }
    auto* timer = new QTimer(&page);
    timer->setInterval(kSyncIntervalMs);
    const QPointer<PrototypePage> guard(&page);
    QObject::connect(timer, &QTimer::timeout, &page, [guard] {
        if (guard) UpdatePoseSummary(guard.data());
    });
    page.installEventFilter(new VisibilityTimerGate(timer, &page, [guard] {
        if (guard) UpdatePoseSummary(guard.data());
    }));
    if (page.isVisible()) timer->start();
}

bool HandlePoseDialogState(TestWindow& window, const QString& state)
{
    if (state != QLatin1String("vgmax-pose-dialog")
        && state != QLatin1String("vgmax-pose-dialog-edit")
        && state != QLatin1String("vgmax-pose-dialog-matrix"))
        return false;
    // 截图/验收状态：先切到姿态页，弹窗仍是非模态悬浮层。
    window.ShowPage(QStringLiteral("pose"));
    if (state == QLatin1String("vgmax-pose-dialog-edit"))
        if (auto* page = window.GetPageWidgetForTest(QStringLiteral("pose")))
            if (auto* button = page->findChild<QAbstractButton*>(QStringLiteral("pose-begin")))
                button->click();
    auto* widget = ShowModelPoseDialog(window);
    auto* dialog = dynamic_cast<ModelPoseDialog*>(widget);
    if (!dialog) return false;
    dialog->SetMatrixSectionExpanded(state == QLatin1String("vgmax-pose-dialog-matrix"));
    dialog->SyncFromPage();
    return true;
}

} // namespace

void EnsurePoseDialogRegistered()
{
    static const bool installed = [] {
        PrototypePage::RegisterCustomFieldFactory(
            QStringLiteral("vgmaxPoseSummary"), BuildPoseSummary);
        PrototypePage::RegisterPageBuiltHook(QStringLiteral("pose"), DecoratePosePage);
        RegisterExtensionStateHandler(HandlePoseDialogState);
        return true;
    }();
    Q_UNUSED(installed);
}

ModelPoseDialog::ModelPoseDialog(QWidget* parent)
    : VgmaxDialog(QStringLiteral("模型姿态"), parent,
        VgmaxDialog::Options{VgmaxDialog::FrameStyle::NativeDark, true, true, 480, 280})
{
    setObjectName(QStringLiteral("vgmaxPoseDialog"));
    resize(560, 300);
    m_window = dynamic_cast<TestWindow*>(parent);
    BuildBody();
    m_syncTimer = new QTimer(this);
    m_syncTimer->setInterval(kSyncIntervalMs);
    connect(m_syncTimer, &QTimer::timeout, this, [this] { SyncFromPage(); });
    SyncFromPage();
}

void ModelPoseDialog::BuildBody()
{
    const auto& tokens = IndustrialDarkTokens();
    // 模式分段：与页面 pose-mode 的 translate/rotate 严格同值。
    m_modeRow = new QWidget(this);
    m_modeRow->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_modeRow->setFixedHeight(28);
    auto* modeLine = new QHBoxLayout(m_modeRow);
    modeLine->setContentsMargins(0, 0, 0, 0);
    modeLine->setSpacing(6);
    auto* modeLabel = new QLabel(QStringLiteral("操作"), m_modeRow);
    modeLabel->setMinimumWidth(64);
    modeLine->addWidget(modeLabel, 0);
    m_modeGroup = new QButtonGroup(m_modeRow);
    m_modeGroup->setExclusive(true);
    const auto addMode = [this, modeLine](const QString& text, const QString& name,
                            QToolButton*& target) {
        target = new QToolButton(this);
        target->setObjectName(name);
        target->setText(text);
        target->setProperty("uiMode", true);
        target->setCheckable(true);
        target->setFixedHeight(28);
        target->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        target->setCursor(Qt::PointingHandCursor);
        m_modeGroup->addButton(target);
        modeLine->addWidget(target, 1);
    };
    addMode(QStringLiteral("平移"), QStringLiteral("vgmax-pose-mode-translate"),
        m_modeTranslate);
    addMode(QStringLiteral("旋转"), QStringLiteral("vgmax-pose-mode-rotate"), m_modeRotate);
    Body()->addWidget(m_modeRow, 0);

    m_stateLabel = new QLabel(QStringLiteral("状态：未编辑"), this);
    m_stateLabel->setObjectName(QStringLiteral("vgmax-pose-state"));
    Body()->addWidget(m_stateLabel, 0);

    // 平移：X/Y/Z 世界坐标分量。
    m_translationCard = AddCard(QStringLiteral("vgmax-pose-card-translation"));
    m_translationRow = new QWidget(m_translationCard);
    auto* translationGrid = new QGridLayout(m_translationRow);
    translationGrid->setContentsMargins(0, 0, 0, 0);
    translationGrid->setHorizontalSpacing(8);
    translationGrid->setVerticalSpacing(6);
    const auto makeSpin = [](QWidget* parent, const QString& name, double minimum,
                              double maximum) {
        auto* spin = new QDoubleSpinBox(parent);
        spin->setObjectName(name);
        spin->setLocale(NumericLocale());
        spin->setDecimals(6);
        spin->setSingleStep(0.1);
        spin->setRange(minimum, maximum);
        spin->setMinimumWidth(96);
        return spin;
    };
    const auto addAxisSpin = [this, translationGrid, &makeSpin](int index,
                                 const QString& axisText, QDoubleSpinBox*& target) {
        auto* label = new QLabel(axisText, m_translationRow);
        label->setMinimumWidth(18);
        target = makeSpin(m_translationRow,
            QStringLiteral("vgmax-pose-translation-") + QString::number(index),
            -1.0e9, 1.0e9);
        target->setValue(0.0);
        translationGrid->addWidget(label, 0, index * 2);
        translationGrid->addWidget(target, 0, index * 2 + 1);
        translationGrid->setColumnStretch(index * 2 + 1, 1);
    };
    addAxisSpin(0, QStringLiteral("X"), m_translation[0]);
    addAxisSpin(1, QStringLiteral("Y"), m_translation[1]);
    addAxisSpin(2, QStringLiteral("Z"), m_translation[2]);
    m_translationCard->layout()->addWidget(m_translationRow);

    // 旋转：轴、角度与旋转中心。
    m_rotationCard = AddCard(QStringLiteral("vgmax-pose-card-rotation"));
    auto* rotationHolder = new QWidget(m_rotationCard);
    auto* rotationGrid = new QGridLayout(rotationHolder);
    rotationGrid->setContentsMargins(0, 0, 0, 0);
    rotationGrid->setHorizontalSpacing(8);
    rotationGrid->setVerticalSpacing(6);
    auto* axisLabel = new QLabel(QStringLiteral("旋转轴"), rotationHolder);
    axisLabel->setMinimumWidth(64);
    rotationGrid->addWidget(axisLabel, 0, 0);
    auto* axisRow = new QWidget(rotationHolder);
    axisRow->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    axisRow->setFixedHeight(28);
    auto* axisLine = new QHBoxLayout(axisRow);
    axisLine->setContentsMargins(0, 0, 0, 0);
    axisLine->setSpacing(6);
    m_axisGroup = new QButtonGroup(axisRow);
    m_axisGroup->setExclusive(true);
    const auto addAxis = [this, axisLine](const QString& text, const QString& name,
                             QToolButton*& target) {
        target = new QToolButton(this);
        target->setObjectName(name);
        target->setText(text);
        target->setProperty("uiMode", true);
        target->setCheckable(true);
        target->setFixedHeight(28);
        target->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        target->setCursor(Qt::PointingHandCursor);
        m_axisGroup->addButton(target);
        axisLine->addWidget(target, 1);
    };
    addAxis(QStringLiteral("X"), QStringLiteral("vgmax-pose-axis-0"), m_axisX);
    addAxis(QStringLiteral("Y"), QStringLiteral("vgmax-pose-axis-1"), m_axisY);
    addAxis(QStringLiteral("Z"), QStringLiteral("vgmax-pose-axis-2"), m_axisZ);
    rotationGrid->addWidget(axisRow, 0, 1, 1, 3);
    auto* angleLabel = new QLabel(QStringLiteral("旋转角度"), m_rotationCard);
    angleLabel->setMinimumWidth(64);
    m_scalar = makeSpin(m_rotationCard, QStringLiteral("vgmax-pose-scalar"), -1000.0, 1000.0);
    m_scalar->setSuffix(QStringLiteral(" °"));
    m_scalar->setValue(0.0);
    rotationGrid->addWidget(angleLabel, 1, 0);
    rotationGrid->addWidget(m_scalar, 1, 1, 1, 3);
    auto* centerLabel = new QLabel(QStringLiteral("旋转中心"), m_rotationCard);
    centerLabel->setMinimumWidth(64);
    m_centerRow = new QWidget(m_rotationCard);
    auto* centerLine = new QHBoxLayout(m_centerRow);
    centerLine->setContentsMargins(0, 0, 0, 0);
    centerLine->setSpacing(6);
    const auto addCenterSpin = [this, centerLine, &makeSpin](int index,
                                const QString& axisText, QDoubleSpinBox*& target) {
        auto* label = new QLabel(axisText, m_centerRow);
        label->setMinimumWidth(18);
        target = makeSpin(m_centerRow,
            QStringLiteral("vgmax-pose-center-") + QString::number(index), -1.0e9, 1.0e9);
        target->setValue(0.0);
        centerLine->addWidget(label, 0);
        centerLine->addWidget(target, 1);
    };
    addCenterSpin(0, QStringLiteral("X"), m_center[0]);
    addCenterSpin(1, QStringLiteral("Y"), m_center[1]);
    addCenterSpin(2, QStringLiteral("Z"), m_center[2]);
    rotationGrid->addWidget(centerLabel, 2, 0);
    rotationGrid->addWidget(m_centerRow, 2, 1, 1, 3);
    rotationGrid->setColumnStretch(1, 1);
    rotationGrid->setColumnStretch(2, 1);
    rotationGrid->setColumnStretch(3, 1);
    m_rotationCard->layout()->addWidget(rotationHolder);

    // 变换矩阵默认折叠，只读回显页面合成的目标/本次矩阵。
    m_matrixToggle = new QToolButton(this);
    m_matrixToggle->setObjectName(QStringLiteral("vgmax-pose-matrix-toggle"));
    m_matrixToggle->setText(QStringLiteral("▸ 变换矩阵（只读）"));
    m_matrixToggle->setCheckable(true);
    m_matrixToggle->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_matrixToggle->setCursor(Qt::PointingHandCursor);
    Body()->addWidget(m_matrixToggle, 0);
    m_matrixBody = new QWidget(this);
    m_matrixBody->setObjectName(QStringLiteral("vgmax-pose-matrix-body"));
    auto* matrixGrid = new QGridLayout(m_matrixBody);
    matrixGrid->setContentsMargins(0, 0, 0, 0);
    matrixGrid->setHorizontalSpacing(8);
    matrixGrid->setVerticalSpacing(6);
    auto* targetLabel = new QLabel(QStringLiteral("目标 4×4"), m_matrixBody);
    targetLabel->setProperty("mutedText", true);
    m_targetMatrix = new QPlainTextEdit(m_matrixBody);
    m_targetMatrix->setObjectName(QStringLiteral("vgmax-pose-target-matrix"));
    m_targetMatrix->setReadOnly(true);
    m_targetMatrix->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_targetMatrix->setMinimumHeight(86);
    auto* deltaLabel = new QLabel(QStringLiteral("本次 4×4"), m_matrixBody);
    deltaLabel->setProperty("mutedText", true);
    m_deltaMatrix = new QPlainTextEdit(m_matrixBody);
    m_deltaMatrix->setObjectName(QStringLiteral("vgmax-pose-delta-matrix"));
    m_deltaMatrix->setReadOnly(true);
    m_deltaMatrix->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_deltaMatrix->setMinimumHeight(86);
    QFont mono = m_targetMatrix->font();
    const auto monoFamilies = tokens.monoFamily.split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (!monoFamilies.isEmpty()) {
        auto family = monoFamilies.first().trimmed();
        family.remove(QLatin1Char('"'));
        if (!family.isEmpty()) {
            mono.setFamily(family);
            m_targetMatrix->setFont(mono);
            m_deltaMatrix->setFont(mono);
        }
    }
    matrixGrid->addWidget(targetLabel, 0, 0);
    matrixGrid->addWidget(m_targetMatrix, 1, 0);
    matrixGrid->addWidget(deltaLabel, 2, 0);
    matrixGrid->addWidget(m_deltaMatrix, 3, 0);
    matrixGrid->setColumnStretch(0, 1);
    m_matrixBody->hide();
    Body()->addWidget(m_matrixBody, 0);
    connect(m_matrixToggle, &QToolButton::toggled, this, [this](bool open) {
        m_matrixBody->setVisible(open);
        m_matrixToggle->setText((open ? QStringLiteral("▾ ")
                                      : QStringLiteral("▸ "))
            + QStringLiteral("变换矩阵（只读）"));
    });

    m_close = AddFooterButton(QStringLiteral("关闭"), false,
        QStringLiteral("vgmax-pose-close"));
    connect(m_close, &QPushButton::clicked, this, &QDialog::close);
    m_undo = AddFooterButton(QStringLiteral("撤销"), false,
        QStringLiteral("vgmax-pose-undo"));
    m_cancel = AddFooterButton(QStringLiteral("取消"), false,
        QStringLiteral("vgmax-pose-cancel"));
    m_confirm = AddFooterButton(QStringLiteral("确认"), false,
        QStringLiteral("vgmax-pose-confirm"));
    m_confirm->setProperty("uiPrimary", true);
    m_begin = AddFooterButton(QStringLiteral("编辑"), false,
        QStringLiteral("vgmax-pose-begin"));
    connect(m_begin, &QPushButton::clicked, this, [this] {
        InvokePageAction(QStringLiteral("pose-begin"));
    });
    connect(m_confirm, &QPushButton::clicked, this, [this] {
        FlushPendingEdits();
        InvokePageAction(QStringLiteral("pose-confirm"));
    });
    connect(m_cancel, &QPushButton::clicked, this, [this] {
        InvokePageAction(QStringLiteral("pose-cancel"));
    });
    connect(m_undo, &QPushButton::clicked, this, [this] {
        InvokePageAction(QStringLiteral("pose-undo"));
    });

    connect(m_modeTranslate, &QToolButton::clicked, this, [this] {
        if (m_syncing || !IsEditing()) return;
        if (auto* button = m_page ? m_page->findChild<QAbstractButton*>(
                QStringLiteral("pose-mode-translate")) : nullptr)
            button->click();
    });
    connect(m_modeRotate, &QToolButton::clicked, this, [this] {
        if (m_syncing || !IsEditing()) return;
        if (auto* button = m_page ? m_page->findChild<QAbstractButton*>(
                QStringLiteral("pose-mode-rotate")) : nullptr)
            button->click();
    });
    const auto bindAxis = [this](QToolButton* target, const QString& value) {
        connect(target, &QToolButton::clicked, this, [this, value] {
            if (m_syncing || !IsEditing()) return;
            if (auto* button = m_page ? m_page->findChild<QAbstractButton*>(
                    QStringLiteral("pose-axis-") + value) : nullptr)
                button->click();
        });
    };
    bindAxis(m_axisX, QStringLiteral("0"));
    bindAxis(m_axisY, QStringLiteral("1"));
    bindAxis(m_axisZ, QStringLiteral("2"));

    for (int index = 0; index < 3; ++index) {
        connect(m_translation[index], QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this, index](double) {
                if (m_syncing || !IsEditing()) return;
                m_dirty.insert(QStringLiteral("pose-translation-") + QString::number(index));
                m_dirty.insert(QStringLiteral("pose-translation"));
                PushVector(QStringLiteral("pose-translation"));
            });
        connect(m_center[index], QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this, index](double) {
                if (m_syncing || !IsEditing()) return;
                m_dirty.insert(QStringLiteral("pose-center-") + QString::number(index));
                m_dirty.insert(QStringLiteral("pose-center"));
                PushVector(QStringLiteral("pose-center"));
            });
    }
    connect(m_scalar, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
        [this](double value) {
            if (m_syncing || !IsEditing()) return;
            m_dirty.insert(QStringLiteral("pose-scalar"));
            PushText(QStringLiteral("pose-scalar"), QString::number(value, 'g', 17));
        });
    Body()->addStretch(1);
}

void ModelPoseDialog::showEvent(QShowEvent* event)
{
    VgmaxDialog::showEvent(event);
    SyncFromPage();
    if (m_syncTimer && !m_syncTimer->isActive()) m_syncTimer->start();
}

void ModelPoseDialog::hideEvent(QHideEvent* event)
{
    if (m_syncTimer) m_syncTimer->stop();
    VgmaxDialog::hideEvent(event);
}

PrototypePage* ModelPoseDialog::Page() const
{
    if (!m_window) return nullptr;
    return m_window->GetPageWidgetForTest(QStringLiteral("pose"));
}

bool ModelPoseDialog::IsEditing() const
{
    auto* page = Page();
    if (!page) return false;
    auto* confirm = page->findChild<QPushButton*>(QStringLiteral("pose-confirm"));
    return confirm && !confirm->isHidden();
}

void ModelPoseDialog::SetMatrixSectionExpanded(bool expanded)
{
    if (!m_matrixToggle || !m_matrixBody) return;
    if (m_matrixToggle->isChecked() != expanded) m_matrixToggle->setChecked(expanded);
    m_matrixBody->setVisible(expanded);
    m_matrixToggle->setText((expanded ? QStringLiteral("▾ ") : QStringLiteral("▸ "))
        + QStringLiteral("变换矩阵（只读）"));
}

void ModelPoseDialog::InvokePageAction(const QString& actionId)
{
    if (!m_page) return;
    m_page->InvokePageAction(actionId);
    SyncFromPage();
}

void ModelPoseDialog::PushText(const QString& fieldId, const QString& text)
{
    if (!m_page) return;
    m_page->SetFieldText(fieldId, text);
}

void ModelPoseDialog::PushVector(const QString& fieldId)
{
    if (!m_page || m_syncing || !IsEditing()) return;
    QDoubleSpinBox* spins[3] = {nullptr, nullptr, nullptr};
    if (fieldId == QLatin1String("pose-translation")) {
        for (int index = 0; index < 3; ++index) spins[index] = m_translation[index];
    } else if (fieldId == QLatin1String("pose-center")) {
        for (int index = 0; index < 3; ++index) spins[index] = m_center[index];
    } else {
        return;
    }
    QJsonArray values;
    for (int index = 0; index < 3; ++index) {
        const auto key = fieldId + QLatin1Char('-') + QString::number(index);
        if (m_dirty.contains(key) && spins[index]) {
            values.append(QString::number(spins[index]->value(), 'g', 17));
            continue;
        }
        // 未编辑分量沿用页面原文，避免用弹窗的显示精度反推覆盖全精度值。
        const auto* pageEdit = m_page->findChild<QLineEdit*>(key);
        values.append(pageEdit ? pageEdit->text()
                               : (spins[index] ? QString::number(spins[index]->value(), 'g', 17)
                                               : QStringLiteral("0")));
    }
    m_page->SetFieldVectorForTest(fieldId, values);
    // 本次向量已完整写回页面；清掉逐轴脏标记，避免下一次用弹窗显示精度覆盖全精度分量。
    for (int index = 0; index < 3; ++index)
        m_dirty.remove(fieldId + QLatin1Char('-') + QString::number(index));
    m_dirty.remove(fieldId);
}

void ModelPoseDialog::FlushPendingEdits()
{
    if (m_dirty.contains(QStringLiteral("pose-scalar")) && m_scalar) {
        PushText(QStringLiteral("pose-scalar"),
            QString::number(m_scalar->value(), 'g', 17));
    }
    if (m_dirty.contains(QStringLiteral("pose-translation")))
        PushVector(QStringLiteral("pose-translation"));
    if (m_dirty.contains(QStringLiteral("pose-center")))
        PushVector(QStringLiteral("pose-center"));
}

QString ModelPoseDialog::PageSignature() const
{
    auto* page = Page();
    if (!page) return QStringLiteral("no-page");
    QJsonObject state;
    state.insert(QStringLiteral("mode"),
        page->GetModesCheckedValue(QStringLiteral("pose-mode")));
    state.insert(QStringLiteral("axis"),
        page->GetModesCheckedValue(QStringLiteral("pose-axis")));
    for (const auto& id : {QStringLiteral("pose-translation"), QStringLiteral("pose-scalar"),
             QStringLiteral("pose-center")})
        state.insert(id, page->GetFieldValueForTest(id));
    for (const auto& id : {QStringLiteral("pose-target-matrix"),
             QStringLiteral("pose-delta-matrix")}) {
        const auto* edit = page->findChild<QPlainTextEdit*>(id);
        state.insert(id, edit ? QJsonValue(edit->toPlainText()) : QJsonValue());
    }
    for (const auto& id : {QStringLiteral("pose-begin"), QStringLiteral("pose-confirm"),
             QStringLiteral("pose-cancel"), QStringLiteral("pose-undo")}) {
        if (const auto* button = page->findChild<QPushButton*>(id)) {
            state.insert(id + QStringLiteral("-hidden"), button->isHidden());
            state.insert(id + QStringLiteral("-enabled"), button->isEnabled());
        }
    }
    if (const auto* status = page->findChild<QLabel*>(QStringLiteral("prototypeStatus"))) {
        state.insert(QStringLiteral("status"), status->text());
        state.insert(QStringLiteral("statusTone"), status->property("feedbackTone").toString());
    }
    return QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact));
}

void ModelPoseDialog::UpdateModeCards(const QString& mode)
{
    const bool rotate = mode == kModeRotate;
    if (m_translationCard) m_translationCard->setVisible(!rotate);
    if (m_rotationCard) m_rotationCard->setVisible(rotate);
}

void ModelPoseDialog::UpdateActionButtons()
{
    auto* page = m_page.data();
    const auto footer = [page](const char* id) -> QPushButton* {
        return page ? page->findChild<QPushButton*>(QString::fromLatin1(id)) : nullptr;
    };
    auto* begin = footer("pose-begin");
    auto* confirm = footer("pose-confirm");
    auto* cancel = footer("pose-cancel");
    auto* undo = footer("pose-undo");
    if (m_begin) {
        m_begin->setVisible(!begin || !begin->isHidden());
        m_begin->setEnabled(begin && begin->isEnabled());
    }
    if (m_confirm) {
        m_confirm->setVisible(confirm && !confirm->isHidden());
        m_confirm->setEnabled(confirm && confirm->isEnabled());
    }
    if (m_cancel) {
        m_cancel->setVisible(cancel && !cancel->isHidden());
        m_cancel->setEnabled(cancel && cancel->isEnabled());
    }
    if (m_undo) {
        m_undo->setEnabled(undo && undo->isEnabled());
        m_undo->setToolTip(undo ? undo->toolTip() : QString());
    }
}

void ModelPoseDialog::SyncFromPage()
{
    auto* page = Page();
    // 运行时切换可能替换页面副本：丢弃旧页待提交编辑，避免跨数据集串位姿。
    const bool pageChanged = page != m_page.data();
    m_page = page;
    if (pageChanged) {
        m_dirty.clear();
        m_lastSignature.clear();
    }
    const bool available = page != nullptr;
    const bool editing = available && IsEditing();
    if (m_modeRow) m_modeRow->setEnabled(editing);
    if (m_translationCard) m_translationCard->setEnabled(editing);
    if (m_rotationCard) m_rotationCard->setEnabled(editing);
    if (m_matrixToggle) m_matrixToggle->setEnabled(available);
    if (!page) {
        SetStatus(QStringLiteral("姿态页尚未构建。"), true);
        UpdateActionButtons();
        return;
    }
    const auto signature = PageSignature();
    const bool changed = signature != m_lastSignature;
    m_lastSignature = signature;
    const auto mode = page->GetModesCheckedValue(QStringLiteral("pose-mode"));
    const auto axis = page->GetModesCheckedValue(QStringLiteral("pose-axis"));
    if (changed) {
        m_syncing = true;
        const auto setMode = [](QToolButton* button, bool checked) {
            if (button && button->isChecked() != checked) {
                const QSignalBlocker blocker(button);
                button->setChecked(checked);
            }
        };
        setMode(m_modeTranslate, mode != kModeRotate);
        setMode(m_modeRotate, mode == kModeRotate);
        const auto setAxis = [](QToolButton* button, bool checked) {
            if (button && button->isChecked() != checked) {
                const QSignalBlocker blocker(button);
                button->setChecked(checked);
            }
        };
        setAxis(m_axisX, axis == QLatin1String("0") || axis.isEmpty());
        setAxis(m_axisY, axis == QLatin1String("1"));
        setAxis(m_axisZ, axis == QLatin1String("2"));
        const auto setSpin = [this](QDoubleSpinBox* spin, double number) {
            if (!spin || spin->hasFocus() || !std::isfinite(number)) return;
            const double rounded = QString::number(number, 'f', spin->decimals()).toDouble();
            if (spin->value() == rounded) return;
            const QSignalBlocker blocker(spin);
            spin->setValue(rounded);
        };
        // 向量/角度以页面控件文本为准：SetFieldVectorForTest 逐轴提交，m_values 可能
        // 只保留首轴的新值；控件文本才是 UpdatePosePreview 与确认提交的实际输入。
        const auto setVector = [page, &setSpin](const QString& fieldId,
                                 QDoubleSpinBox* spins[3]) {
            bool applied = false;
            for (int index = 0; index < 3; ++index) {
                const auto* edit = page->findChild<QLineEdit*>(
                    fieldId + QLatin1Char('-') + QString::number(index));
                double number = 0.0;
                if (edit && ToDouble(edit->text(), number)) {
                    setSpin(spins[index], number);
                    applied = true;
                }
            }
            if (applied) return;
            const auto array = page->GetFieldValueForTest(fieldId).toArray();
            if (array.size() == 3)
                for (int index = 0; index < 3; ++index)
                    if (array[index].isDouble())
                        setSpin(spins[index], array[index].toDouble());
        };
        setVector(QStringLiteral("pose-translation"), m_translation);
        setVector(QStringLiteral("pose-center"), m_center);
        double scalar = 0.0;
        bool scalarKnown = false;
        if (const auto* edit = page->findChild<QLineEdit*>(QStringLiteral("pose-scalar")))
            scalarKnown = ToDouble(edit->text(), scalar);
        if (!scalarKnown) {
            const auto scalarValue = page->GetFieldValueForTest(QStringLiteral("pose-scalar"));
            scalarKnown = scalarValue.isDouble()
                ? (scalar = scalarValue.toDouble(), std::isfinite(scalar))
                : ToDouble(scalarValue.toString(), scalar);
        }
        if (scalarKnown) setSpin(m_scalar, scalar);
        const auto setMatrix = [page](QPlainTextEdit* edit, const QString& fieldId) {
            if (!edit || edit->hasFocus()) return;
            const auto* source = page->findChild<QPlainTextEdit*>(fieldId);
            const auto text = source ? source->toPlainText() : QString();
            if (edit->toPlainText() == text) return;
            const QSignalBlocker blocker(edit);
            edit->setPlainText(text);
        };
        setMatrix(m_targetMatrix, QStringLiteral("pose-target-matrix"));
        setMatrix(m_deltaMatrix, QStringLiteral("pose-delta-matrix"));
        m_syncing = false;
    }
    UpdateModeCards(mode);
    UpdateActionButtons();
    QString state = QStringLiteral("未编辑");
    if (editing) {
        state = QStringLiteral("编辑中");
    } else if (auto* undo = page->findChild<QPushButton*>(QStringLiteral("pose-undo"));
               undo && undo->isEnabled()) {
        state = QStringLiteral("已提交（可撤销）");
    }
    const auto stateText = QStringLiteral("状态：") + state;
    if (m_stateLabel && m_stateLabel->text() != stateText) m_stateLabel->setText(stateText);
    QString statusText;
    bool statusError = false;
    if (auto* label = page->findChild<QLabel*>(QStringLiteral("prototypeStatus"))) {
        statusText = label->text();
        statusError = label->property("feedbackTone").toString() == QLatin1String("error");
    }
    if (statusText != GetStatusForTest()) SetStatus(statusText, statusError);
}

QWidget* ModelPoseDialog::MirrorForField(const QString& fieldId, const QString& value)
{
    if (fieldId == QLatin1String("pose-mode"))
        return value == kModeRotate ? m_modeRotate : m_modeTranslate;
    if (fieldId == QLatin1String("pose-axis")) {
        if (value == QLatin1String("0")) return m_axisX;
        if (value == QLatin1String("1")) return m_axisY;
        return m_axisZ;
    }
    if (fieldId == QLatin1String("pose-translation")) return m_translationRow;
    if (fieldId == QLatin1String("pose-scalar")) return m_scalar;
    if (fieldId == QLatin1String("pose-center")) return m_centerRow;
    if (fieldId == QLatin1String("pose-target-matrix")) {
        SetMatrixSectionExpanded(true);
        return m_targetMatrix;
    }
    if (fieldId == QLatin1String("pose-delta-matrix")) {
        SetMatrixSectionExpanded(true);
        return m_deltaMatrix;
    }
    return nullptr;
}

QWidget* ShowModelPoseDialog(TestWindow& window)
{
    EnsurePoseDialogRegistered();
    auto* existing = window.findChild<QWidget*>(QStringLiteral("vgmaxPoseDialog"));
    auto* dialog = dynamic_cast<ModelPoseDialog*>(existing);
    if (!dialog) dialog = new ModelPoseDialog(&window);
    dialog->SyncFromPage();
    dialog->show();
    dialog->raise();
    return dialog;
}
}
