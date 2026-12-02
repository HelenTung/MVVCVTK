// 测试用途：Stage-15.4 校正参数非模态弹窗（vgmaxArtifactDialog）。
// 参数直接镜像右栏 artifact 页 canonical 字段；生成/发布/丢弃复用页面页脚提交链，
// 右栏摘要卡与弹窗通过同一份页面状态投影，不新增业务请求。
#include "ArtifactCorrectionDialog.h"
#include "App/TestWindow.h"
#include "App/VgmaxWorkbenchExtensions.h"
#include "Support/PrototypePage.h"
#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QButtonGroup>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPointer>
#include <QPushButton>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSpinBox>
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
const QString kMethodRing = QStringLiteral("ring");
const QString kMethodDiffusion = QStringLiteral("diffusion");
const QString kMethodSmooth = QStringLiteral("smooth");

QString MethodText(const QString& method)
{
    if (method == kMethodDiffusion) return QStringLiteral("扩散降噪");
    if (method == kMethodSmooth) return QStringLiteral("组合校正");
    return QStringLiteral("环状伪影校正");
}

QString PageValueText(const QJsonValue& value)
{
    if (value.isDouble()) {
        const double number = value.toDouble();
        if (!std::isfinite(number)) return {};
        if (std::trunc(number) == number && std::abs(number) < 9.0e15)
            return QString::number(static_cast<qint64>(number));
        return QString::number(number, 'g', 12);
    }
    if (value.isString()) return value.toString();
    if (value.isBool()) return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    return {};
}

bool ToDouble(const QString& text, double& value)
{
    bool ok = false;
    value = text.trimmed().toDouble(&ok);
    return ok && std::isfinite(value);
}

bool IsIntegerOrEmpty(const QString& text)
{
    const auto trimmed = text.trimmed();
    if (trimmed.isEmpty()) return true;
    double value = 0.0;
    return ToDouble(trimmed, value) && std::trunc(value) == value;
}

bool ParseIntegerStrict(const QString& text, int& value)
{
    bool ok = false;
    value = text.trimmed().toInt(&ok);
    return ok;
}

bool ParseDoubleStrict(const QString& text, double& value)
{
    bool ok = false;
    value = text.trimmed().toDouble(&ok);
    return ok && std::isfinite(value);
}

// 系统区域设置的 zeroDigit 可能不是 ASCII 数字（如本机中文码页给出 U+3007），
// Qt 数列控件会显示成非数字字形且不接收常规键入；统一退回 C 数字区域。
QLocale NumericLocale()
{
    auto locale = QLocale();
    if (!locale.zeroDigit().isDigit()) locale = QLocale::c();
    locale.setNumberOptions(QLocale::OmitGroupSeparator);
    return locale;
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

// 右栏摘要卡：VGMAX 卡片属性由 WorkbenchStyle 统一着色，不写死像素颜色。
QWidget* BuildArtifactSummary(const ProtoField& field, QWidget* parent)
{
    Q_UNUSED(field);
    auto* card = new QWidget(parent);
    card->setProperty("vgmaxCard", true);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);
    auto* title = new QLabel(QStringLiteral("校正摘要"), card);
    title->setProperty("prototypeGroupTitle", true);
    auto* state = new QLabel(QStringLiteral("状态：无候选"), card);
    state->setObjectName(QStringLiteral("artifact-summary-state"));
    state->setWordWrap(true);
    auto* method = new QLabel(QStringLiteral("方法：环状伪影校正"), card);
    method->setObjectName(QStringLiteral("artifact-summary-method"));
    method->setProperty("mutedText", true);
    method->setWordWrap(true);
    auto* source = new QLabel(QStringLiteral("数据：未选择"), card);
    source->setObjectName(QStringLiteral("artifact-summary-source"));
    source->setProperty("mutedText", true);
    source->setWordWrap(true);
    auto* open = new QPushButton(QStringLiteral("打开校正参数窗口…"), card);
    open->setObjectName(QStringLiteral("artifact-open-dialog"));
    open->setProperty("uiPrimary", true);
    open->setCursor(Qt::PointingHandCursor);
    open->setMinimumHeight(28);
    QObject::connect(open, &QPushButton::clicked, card, [card] {
        for (auto* widget = card->parentWidget(); widget; widget = widget->parentWidget())
            if (auto* page = dynamic_cast<PrototypePage*>(widget)) {
                page->InvokePageAction(QStringLiteral("artifact-open-dialog"));
                return;
            }
    });
    layout->addWidget(title);
    layout->addWidget(state);
    layout->addWidget(method);
    layout->addWidget(source);
    layout->addWidget(open);
    return card;
}

void UpdateArtifactSummary(PrototypePage* page)
{
    if (!page) return;
    const auto setLabel = [page](const char* name, const QString& text) {
        auto* label = page->findChild<QLabel*>(QString::fromLatin1(name));
        if (label && label->text() != text) label->setText(text);
    };
    const auto method = page->GetModesCheckedValue(QStringLiteral("artifact-methods"));
    setLabel("artifact-summary-method", QStringLiteral("方法：") + MethodText(method));
    QString source = QStringLiteral("未选择");
    if (auto* edit = page->findChild<QLineEdit*>(QStringLiteral("artifact-source"))) {
        const auto text = edit->text().trimmed();
        if (edit->property("refId").toString() == QLatin1String("current"))
            source = QStringLiteral("当前输入");
        else if (!text.isEmpty())
            source = text;
    }
    setLabel("artifact-summary-source", QStringLiteral("数据：") + source);
    QString state = QStringLiteral("无候选");
    if (auto* label = page->findChild<QLabel*>(QStringLiteral("artifact-candidates")))
        state = label->text();
    setLabel("artifact-summary-state", QStringLiteral("状态：") + state);
}

void DecorateArtifactPage(PrototypePage& page)
{
    if (auto* window = dynamic_cast<TestWindow*>(page.window())) {
        const QPointer<TestWindow> windowGuard(window);
        const QPointer<PrototypePage> pageGuard(&page);
        page.onExternalAction = [windowGuard, pageGuard](const QString& actionId) -> bool {
            if (!windowGuard) return false;
            if (actionId == QLatin1String("artifact-open-dialog")) {
                ShowArtifactCorrectionDialog(*windowGuard);
                return true;
            }
            static const QStringList footerActions{
                QStringLiteral("artifact-generate"), QStringLiteral("artifact-publish"),
                QStringLiteral("artifact-discard")};
            if (!footerActions.contains(actionId)) return false;
            if (!pageGuard) return false;
            if (auto* button = pageGuard->findChild<QPushButton*>(actionId)) {
                if (button->isEnabled()) button->click();
                return true;
            }
            return false;
        };
        // Wave 1 揭示通道：隐藏 canonical 控件点击时打开弹窗并返回可见镜像。
        page.onRevealField = [windowGuard](const QString& fieldId,
                                   const QString& value) -> QWidget* {
            if (!windowGuard) return nullptr;
            auto* widget = ShowArtifactCorrectionDialog(*windowGuard);
            auto* dialog = dynamic_cast<ArtifactCorrectionDialog*>(widget);
            return dialog ? dialog->MirrorForField(fieldId, value) : nullptr;
        };
    }
    auto* timer = new QTimer(&page);
    timer->setInterval(kSyncIntervalMs);
    const QPointer<PrototypePage> guard(&page);
    QObject::connect(timer, &QTimer::timeout, &page, [guard] {
        if (guard) UpdateArtifactSummary(guard.data());
    });
    page.installEventFilter(new VisibilityTimerGate(timer, &page, [guard] {
        if (guard) UpdateArtifactSummary(guard.data());
    }));
    if (page.isVisible()) timer->start();
}

bool HandleArtifactDialogState(TestWindow& window, const QString& state)
{
    if (state != QLatin1String("vgmax-artifact-dialog")
        && state != QLatin1String("vgmax-artifact-dialog-diffusion")
        && state != QLatin1String("vgmax-artifact-dialog-combined")
        && state != QLatin1String("vgmax-artifact-dialog-roi"))
        return false;
    // 截图/验收状态：先切到校正页，弹窗仍是非模态悬浮层。
    window.ShowPage(QStringLiteral("artifact"));
    if (auto* page = window.GetPageWidgetForTest(QStringLiteral("artifact"))) {
        const QString method = state == QLatin1String("vgmax-artifact-dialog-diffusion")
            ? kMethodDiffusion
            : state == QLatin1String("vgmax-artifact-dialog-combined") ? kMethodSmooth : QString();
        if (!method.isEmpty())
            if (auto* button = page->findChild<QAbstractButton*>(
                    QStringLiteral("artifact-methods-") + method))
                button->click();
    }
    auto* widget = ShowArtifactCorrectionDialog(window);
    auto* dialog = dynamic_cast<ArtifactCorrectionDialog*>(widget);
    if (!dialog) return false;
    dialog->SetRoiSectionExpanded(state == QLatin1String("vgmax-artifact-dialog-roi"));
    dialog->SyncFromPage();
    return true;
}

} // namespace

void EnsureArtifactDialogRegistered()
{
    static const bool installed = [] {
        PrototypePage::RegisterCustomFieldFactory(
            QStringLiteral("vgmaxArtifactSummary"), BuildArtifactSummary);
        PrototypePage::RegisterPageBuiltHook(QStringLiteral("artifact"), DecorateArtifactPage);
        RegisterExtensionStateHandler(HandleArtifactDialogState);
        return true;
    }();
    Q_UNUSED(installed);
}

ArtifactCorrectionDialog::ArtifactCorrectionDialog(QWidget* parent)
    : VgmaxDialog(QStringLiteral("校正"), parent,
        VgmaxDialog::Options{VgmaxDialog::FrameStyle::NativeDark, true, true, 520, 300})
{
    setObjectName(QStringLiteral("vgmaxArtifactDialog"));
    resize(580, 340);
    m_window = dynamic_cast<TestWindow*>(parent);
    BuildBody();
    m_syncTimer = new QTimer(this);
    m_syncTimer->setInterval(kSyncIntervalMs);
    connect(m_syncTimer, &QTimer::timeout, this, [this] { SyncFromPage(); });
    SyncFromPage();
}

void ArtifactCorrectionDialog::BuildBody()
{
    // 方法分段：与页面 artifact-methods 的 ring/diffusion/smooth 严格同值。
    m_methodRow = new QWidget(this);
    m_methodRow->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_methodRow->setFixedHeight(28);
    auto* methodLine = new QHBoxLayout(m_methodRow);
    methodLine->setContentsMargins(0, 0, 0, 0);
    methodLine->setSpacing(6);
    auto* methodLabel = new QLabel(QStringLiteral("方法"), m_methodRow);
    methodLabel->setMinimumWidth(64);
    methodLine->addWidget(methodLabel, 0);
    m_methodGroup = new QButtonGroup(m_methodRow);
    m_methodGroup->setExclusive(true);
    const auto addMethod = [this, methodLine](const QString& text, const QString& name,
                               QToolButton*& target) {
        target = new QToolButton(this);
        target->setObjectName(name);
        target->setText(text);
        target->setProperty("uiMode", true);
        target->setCheckable(true);
        target->setFixedHeight(28);
        target->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        target->setCursor(Qt::PointingHandCursor);
        m_methodGroup->addButton(target);
        methodLine->addWidget(target, 1);
    };
    addMethod(QStringLiteral("环状伪影校正"),
        QStringLiteral("vgmax-artifact-methods-ring"), m_methodRing);
    addMethod(QStringLiteral("扩散降噪"),
        QStringLiteral("vgmax-artifact-methods-diffusion"), m_methodDiffusion);
    addMethod(QStringLiteral("组合校正"),
        QStringLiteral("vgmax-artifact-methods-smooth"), m_methodCombined);
    Body()->addWidget(m_methodRow, 0);

    m_candidateStatus = new QLabel(QStringLiteral("状态：无候选"), this);
    m_candidateStatus->setObjectName(QStringLiteral("vgmax-artifact-candidate-status"));
    Body()->addWidget(m_candidateStatus, 0);

    // 环校正核心参数：网格轴与环中心 U/V；留空由后端按截面中心自动估计。
    m_ringCard = AddCard(QStringLiteral("vgmax-artifact-card-ring"));
    auto* ringHolder = new QWidget(m_ringCard);
    auto* ringGrid = new QGridLayout(ringHolder);
    ringGrid->setContentsMargins(0, 0, 0, 0);
    ringGrid->setHorizontalSpacing(8);
    ringGrid->setVerticalSpacing(6);
    auto* axisLabel = new QLabel(QStringLiteral("网格轴"), ringHolder);
    axisLabel->setMinimumWidth(64);
    ringGrid->addWidget(axisLabel, 0, 0);
    auto* axisRow = new QWidget(ringHolder);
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
    addAxis(QStringLiteral("X"), QStringLiteral("vgmax-artifact-axis-0"), m_axisX);
    addAxis(QStringLiteral("Y"), QStringLiteral("vgmax-artifact-axis-1"), m_axisY);
    addAxis(QStringLiteral("Z"), QStringLiteral("vgmax-artifact-axis-2"), m_axisZ);
    ringGrid->addWidget(axisRow, 0, 1, 1, 3);
    auto* indexULabel = new QLabel(QStringLiteral("环中心 U"), ringHolder);
    indexULabel->setMinimumWidth(64);
    m_indexU = new QLineEdit(ringHolder);
    m_indexU->setObjectName(QStringLiteral("vgmax-artifact-index"));
    m_indexU->setPlaceholderText(QStringLiteral("自动"));
    m_indexU->setToolTip(QStringLiteral("留空时自动取截面中心。"));
    auto* indexVLabel = new QLabel(QStringLiteral("环中心 V"), ringHolder);
    m_indexV = new QLineEdit(ringHolder);
    m_indexV->setObjectName(QStringLiteral("vgmax-artifact-index-v"));
    m_indexV->setPlaceholderText(QStringLiteral("自动"));
    m_indexV->setToolTip(QStringLiteral("留空时自动取截面中心。"));
    ringGrid->addWidget(indexULabel, 1, 0);
    ringGrid->addWidget(m_indexU, 1, 1);
    ringGrid->addWidget(indexVLabel, 1, 2);
    ringGrid->addWidget(m_indexV, 1, 3);
    ringGrid->setColumnStretch(1, 1);
    ringGrid->setColumnStretch(3, 1);
    m_ringCard->layout()->addWidget(ringHolder);

    // 扩散核心参数：四项与页面 artifact-iterations/threshold/factor/slab 同值。
    m_diffusionCard = AddCard(QStringLiteral("vgmax-artifact-card-diffusion"));
    auto* diffusionHolder = new QWidget(m_diffusionCard);
    auto* diffusionGrid = new QGridLayout(diffusionHolder);
    diffusionGrid->setContentsMargins(0, 0, 0, 0);
    diffusionGrid->setHorizontalSpacing(8);
    diffusionGrid->setVerticalSpacing(6);
    const auto addParam = [diffusionHolder, diffusionGrid](int row, int column,
                              const QString& text, QWidget* control) {
        auto* label = new QLabel(text, diffusionHolder);
        label->setMinimumWidth(72);
        diffusionGrid->addWidget(label, row, column * 2);
        diffusionGrid->addWidget(control, row, column * 2 + 1);
        diffusionGrid->setColumnStretch(column * 2 + 1, 1);
    };
    m_iterations = new QSpinBox(diffusionHolder);
    m_iterations->setObjectName(QStringLiteral("vgmax-artifact-iterations"));
    m_iterations->setLocale(NumericLocale());
    m_iterations->setRange(1, 16);
    m_iterations->setValue(4);
    m_iterations->setKeyboardTracking(false);
    m_iterations->setToolTip(QStringLiteral("扩散迭代次数（1–16）。"));
    m_threshold = new QDoubleSpinBox(diffusionHolder);
    m_threshold->setObjectName(QStringLiteral("vgmax-artifact-diffusion-threshold"));
    m_threshold->setLocale(NumericLocale());
    m_threshold->setDecimals(6);
    m_threshold->setRange(1.0e-9, 1.0e30);
    m_threshold->setValue(1.0);
    m_threshold->setKeyboardTracking(false);
    m_threshold->setToolTip(QStringLiteral("扩散阈值，必须大于 0。"));
    m_factor = new QDoubleSpinBox(diffusionHolder);
    m_factor->setObjectName(QStringLiteral("vgmax-artifact-factor"));
    m_factor->setLocale(NumericLocale());
    m_factor->setDecimals(6);
    m_factor->setSingleStep(0.05);
    m_factor->setRange(0.0, 1.0);
    m_factor->setValue(0.25);
    m_factor->setKeyboardTracking(false);
    m_factor->setToolTip(QStringLiteral("扩散系数（0–1）。"));
    m_slab = new QSpinBox(diffusionHolder);
    m_slab->setObjectName(QStringLiteral("vgmax-artifact-slab"));
    m_slab->setLocale(NumericLocale());
    m_slab->setRange(1, 1024);
    m_slab->setValue(8);
    m_slab->setKeyboardTracking(false);
    m_slab->setToolTip(QStringLiteral("分块深度（1–1024）。"));
    addParam(0, 0, QStringLiteral("迭代次数"), m_iterations);
    addParam(0, 1, QStringLiteral("扩散阈值"), m_threshold);
    addParam(1, 0, QStringLiteral("扩散系数"), m_factor);
    addParam(1, 1, QStringLiteral("分块深度"), m_slab);
    // QAbstractSpinBox 失焦时会把非法中间文本回退成旧值；同时记录用户最后输入的文本，
    // 让页脚“生成”按钮仍能按用户实际输入做本地拦截，而非静默放行。
    const auto watchSpinText = [this](QAbstractSpinBox* spin, const QString& fieldId) {
        auto* edit = spin ? spin->findChild<QLineEdit*>() : nullptr;
        if (!edit) return;
        // textEdited 只响应用户键入；页面同步/失焦回退不覆盖用户最后一次真实输入。
        connect(edit, &QLineEdit::textEdited, this, [this, fieldId](const QString& text) {
            if (m_syncing) return;
            m_pendingText.insert(fieldId, text);
        });
    };
    watchSpinText(m_iterations, QStringLiteral("artifact-iterations"));
    watchSpinText(m_threshold, QStringLiteral("artifact-diffusion-threshold"));
    watchSpinText(m_factor, QStringLiteral("artifact-factor"));
    watchSpinText(m_slab, QStringLiteral("artifact-slab"));
    m_diffusionCard->layout()->addWidget(diffusionHolder);

    // 选区与保护掩膜默认折叠；三个引用仍写回页面 canonical 字段。
    m_roiToggle = new QToolButton(this);
    m_roiToggle->setObjectName(QStringLiteral("vgmax-artifact-roi-toggle"));
    m_roiToggle->setText(QStringLiteral("▸ 选区与保护掩膜（可选）"));
    m_roiToggle->setCheckable(true);
    m_roiToggle->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_roiToggle->setCursor(Qt::PointingHandCursor);
    Body()->addWidget(m_roiToggle, 0);
    m_roiBody = new QWidget(this);
    m_roiBody->setObjectName(QStringLiteral("vgmax-artifact-roi-body"));
    auto* roiGrid = new QGridLayout(m_roiBody);
    roiGrid->setContentsMargins(0, 0, 0, 0);
    roiGrid->setHorizontalSpacing(6);
    roiGrid->setVerticalSpacing(6);
    const auto addRoi = [this, roiGrid](int row, const QString& text,
                            const QString& fieldName, const QString& pickName,
                            QLineEdit*& target) {
        auto* label = new QLabel(text, m_roiBody);
        label->setMinimumWidth(78);
        target = new QLineEdit(m_roiBody);
        target->setObjectName(fieldName);
        target->setReadOnly(true);
        target->setPlaceholderText(QStringLiteral("未选择"));
        auto* pick = new QPushButton(QStringLiteral("从场景选取"), m_roiBody);
        pick->setObjectName(pickName);
        pick->setCursor(Qt::PointingHandCursor);
        const auto fieldId = fieldName.mid(QStringLiteral("vgmax-").size());
        connect(pick, &QPushButton::clicked, this, [this, fieldId] { PickRoi(fieldId); });
        roiGrid->addWidget(label, row, 0);
        roiGrid->addWidget(target, row, 1);
        roiGrid->addWidget(pick, row, 2);
        roiGrid->setColumnStretch(1, 1);
    };
    addRoi(0, QStringLiteral("处理 ROI"), QStringLiteral("vgmax-artifact-processing"),
        QStringLiteral("vgmax-artifact-processing-pick"), m_roiProcessing);
    addRoi(1, QStringLiteral("保护 ROI"), QStringLiteral("vgmax-artifact-protection"),
        QStringLiteral("vgmax-artifact-protection-pick"), m_roiProtection);
    addRoi(2, QStringLiteral("质量 ROI"), QStringLiteral("vgmax-artifact-quality"),
        QStringLiteral("vgmax-artifact-quality-pick"), m_roiQuality);
    m_roiBody->hide();
    Body()->addWidget(m_roiBody, 0);
    connect(m_roiToggle, &QToolButton::toggled, this, [this](bool open) {
        m_roiBody->setVisible(open);
        m_roiToggle->setText((open ? QStringLiteral("▾ ")
                                   : QStringLiteral("▸ "))
            + QStringLiteral("选区与保护掩膜（可选）"));
    });

    m_close = AddFooterButton(QStringLiteral("关闭"), false,
        QStringLiteral("vgmax-artifact-close"));
    connect(m_close, &QPushButton::clicked, this, &QDialog::close);
    m_discard = AddFooterButton(QStringLiteral("丢弃"), false,
        QStringLiteral("vgmax-artifact-discard"));
    m_publish = AddFooterButton(QStringLiteral("保存正式结果"), false,
        QStringLiteral("vgmax-artifact-publish"));
    m_generate = AddFooterButton(QStringLiteral("生成预览候选"), true,
        QStringLiteral("vgmax-artifact-generate"));
    connect(m_generate, &QPushButton::clicked, this, [this] {
        if (!ValidateInputs()) return;
        FlushPendingEdits();
        InvokePageAction(QStringLiteral("artifact-generate"));
    });
    connect(m_publish, &QPushButton::clicked, this, [this] {
        InvokePageAction(QStringLiteral("artifact-publish"));
    });
    connect(m_discard, &QPushButton::clicked, this, [this] {
        InvokePageAction(QStringLiteral("artifact-discard"));
    });

    // 方法/轴切换统一走页面隐藏按钮，保持 m_values 与页面条件求值同链。
    connect(m_methodRing, &QToolButton::clicked, this, [this] {
        if (m_syncing) return;
        m_localStatus.clear();
        m_pendingText.clear();
        if (auto* button = m_page ? m_page->findChild<QAbstractButton*>(
                QStringLiteral("artifact-methods-ring")) : nullptr)
            button->click();
    });
    connect(m_methodDiffusion, &QToolButton::clicked, this, [this] {
        if (m_syncing) return;
        m_localStatus.clear();
        m_pendingText.clear();
        if (auto* button = m_page ? m_page->findChild<QAbstractButton*>(
                QStringLiteral("artifact-methods-diffusion")) : nullptr)
            button->click();
    });
    connect(m_methodCombined, &QToolButton::clicked, this, [this] {
        if (m_syncing) return;
        m_localStatus.clear();
        m_pendingText.clear();
        if (auto* button = m_page ? m_page->findChild<QAbstractButton*>(
                QStringLiteral("artifact-methods-smooth")) : nullptr)
            button->click();
    });
    const auto bindAxis = [this](QToolButton* target, const QString& value) {
        connect(target, &QToolButton::clicked, this, [this, value] {
            if (m_syncing) return;
            m_localStatus.clear();
            if (auto* button = m_page ? m_page->findChild<QAbstractButton*>(
                    QStringLiteral("artifact-axis-") + value) : nullptr)
                button->click();
        });
    };
    bindAxis(m_axisX, QStringLiteral("0"));
    bindAxis(m_axisY, QStringLiteral("1"));
    bindAxis(m_axisZ, QStringLiteral("2"));

    connect(m_indexU, &QLineEdit::textEdited, this, [this] {
        if (m_syncing) return;
        m_dirty.insert(QStringLiteral("artifact-index"));
        m_localStatus.clear();
    });
    connect(m_indexV, &QLineEdit::textEdited, this, [this] {
        if (m_syncing) return;
        m_dirty.insert(QStringLiteral("artifact-index-v"));
        m_localStatus.clear();
    });
    connect(m_indexU, &QLineEdit::editingFinished, this, [this] {
        if (m_syncing || !m_dirty.contains(QStringLiteral("artifact-index"))) return;
        m_dirty.remove(QStringLiteral("artifact-index"));
        const auto text = m_indexU->text().trimmed();
        PushText(QStringLiteral("artifact-index"), text);
        if (!IsIntegerOrEmpty(text)) {
            m_localStatus = QStringLiteral("环中心 U 必须为整数或留空（自动取截面中心）。");
            SetStatus(m_localStatus, true);
        }
    });
    connect(m_indexV, &QLineEdit::editingFinished, this, [this] {
        if (m_syncing || !m_dirty.contains(QStringLiteral("artifact-index-v"))) return;
        m_dirty.remove(QStringLiteral("artifact-index-v"));
        const auto text = m_indexV->text().trimmed();
        PushText(QStringLiteral("artifact-index-v"), text);
        if (!IsIntegerOrEmpty(text)) {
            m_localStatus = QStringLiteral("环中心 V 必须为整数或留空（自动取截面中心）。");
            SetStatus(m_localStatus, true);
        }
    });
    connect(m_iterations, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int value) {
        if (m_syncing) return;
        PushText(QStringLiteral("artifact-iterations"), QString::number(value));
    });
    connect(m_slab, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int value) {
        if (m_syncing) return;
        PushText(QStringLiteral("artifact-slab"), QString::number(value));
    });
    connect(m_threshold, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
        [this](double value) {
            if (m_syncing) return;
            PushText(QStringLiteral("artifact-diffusion-threshold"),
                QString::number(value, 'g', 17));
        });
    connect(m_factor, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
        [this](double value) {
            if (m_syncing) return;
            PushText(QStringLiteral("artifact-factor"), QString::number(value, 'g', 17));
        });
    // 紧凑卡片靠上排列，纵向余量留在滚动体底部，按钮不再被拉高。
    Body()->addStretch(1);
}

void ArtifactCorrectionDialog::showEvent(QShowEvent* event)
{
    VgmaxDialog::showEvent(event);
    // 每次打开都是新的输入会话：上一轮未提交的非法编辑不得跨会话拦截。
    m_pendingText.clear();
    SyncFromPage();
    if (m_syncTimer && !m_syncTimer->isActive()) m_syncTimer->start();
}

void ArtifactCorrectionDialog::hideEvent(QHideEvent* event)
{
    if (m_syncTimer) m_syncTimer->stop();
    VgmaxDialog::hideEvent(event);
}

PrototypePage* ArtifactCorrectionDialog::Page() const
{
    if (!m_window) return nullptr;
    return m_window->GetPageWidgetForTest(QStringLiteral("artifact"));
}

void ArtifactCorrectionDialog::SetRoiSectionExpanded(bool expanded)
{
    if (!m_roiToggle || !m_roiBody) return;
    if (m_roiToggle->isChecked() != expanded) m_roiToggle->setChecked(expanded);
    m_roiBody->setVisible(expanded);
    m_roiToggle->setText((expanded ? QStringLiteral("▾ ") : QStringLiteral("▸ "))
        + QStringLiteral("选区与保护掩膜（可选）"));
}

void ArtifactCorrectionDialog::InvokePageAction(const QString& actionId)
{
    if (!m_page) return;
    m_localStatus.clear();
    m_page->InvokePageAction(actionId);
    SyncFromPage();
}

void ArtifactCorrectionDialog::PushText(const QString& fieldId, const QString& text)
{
    if (!m_page) return;
    m_page->SetFieldText(fieldId, text);
}

void ArtifactCorrectionDialog::FlushPendingEdits()
{
    const auto flush = [this](const QString& fieldId, QLineEdit* edit) {
        if (!edit || !m_dirty.contains(fieldId)) return;
        m_dirty.remove(fieldId);
        PushText(fieldId, edit->text().trimmed());
    };
    flush(QStringLiteral("artifact-index"), m_indexU);
    flush(QStringLiteral("artifact-index-v"), m_indexV);
}

bool ArtifactCorrectionDialog::ValidateInputs()
{
    m_localStatus.clear();
    const auto method = m_page
        ? m_page->GetModesCheckedValue(QStringLiteral("artifact-methods")) : QString();
    const bool ring = method.isEmpty() || method == kMethodRing || method == kMethodSmooth;
    const bool diffusion = method == kMethodDiffusion || method == kMethodSmooth;
    const auto reject = [this](const QString& text, QWidget* focus) {
        m_localStatus = text;
        SetStatus(m_localStatus, true);
        if (focus) focus->setFocus();
        return false;
    };
    const auto spinText = [this](const QString& fieldId, QAbstractSpinBox* spin) {
        const auto pending = m_pendingText.constFind(fieldId);
        if (pending != m_pendingText.constEnd()) return pending.value();
        return spin ? spin->text() : QString();
    };
    if (ring) {
        if (m_indexU && !IsIntegerOrEmpty(m_indexU->text()))
            return reject(QStringLiteral("环中心 U 必须为整数或留空（自动取截面中心）。"),
                m_indexU);
        if (m_indexV && !IsIntegerOrEmpty(m_indexV->text()))
            return reject(QStringLiteral("环中心 V 必须为整数或留空（自动取截面中心）。"),
                m_indexV);
    }
    if (diffusion) {
        int iterations = 0;
        if (!ParseIntegerStrict(spinText(QStringLiteral("artifact-iterations"), m_iterations),
                iterations)
            || iterations < 1 || iterations > 16)
            return reject(QStringLiteral("迭代次数必须为 1–16 的整数。"), m_iterations);
        double threshold = 0.0;
        if (!ParseDoubleStrict(
                spinText(QStringLiteral("artifact-diffusion-threshold"), m_threshold), threshold)
            || !(threshold > 0.0))
            return reject(QStringLiteral("扩散阈值必须为大于 0 的有限数。"), m_threshold);
        double factor = 0.0;
        if (!ParseDoubleStrict(spinText(QStringLiteral("artifact-factor"), m_factor), factor)
            || factor < 0.0 || factor > 1.0)
            return reject(QStringLiteral("扩散系数必须在 0–1 之间。"), m_factor);
        int slab = 0;
        if (!ParseIntegerStrict(spinText(QStringLiteral("artifact-slab"), m_slab), slab)
            || slab < 1 || slab > 1024)
            return reject(QStringLiteral("分块深度必须为 1–1024 的整数。"), m_slab);
    }
    m_pendingText.clear();
    return true;
}

void ArtifactCorrectionDialog::PickRoi(const QString& fieldId)
{
    if (!m_page) return;
    const auto buttons = m_page->findChildren<QPushButton*>(
        QStringLiteral("prototypeTrailingButton"));
    for (auto* button : buttons) {
        if (button->property("trailingConstant").toString() != fieldId) continue;
        button->click();
        break;
    }
    SyncFromPage();
}

QString ArtifactCorrectionDialog::PageSignature() const
{
    auto* page = Page();
    if (!page) return QStringLiteral("no-page");
    QJsonObject state;
    state.insert(QStringLiteral("method"),
        page->GetModesCheckedValue(QStringLiteral("artifact-methods")));
    state.insert(QStringLiteral("axis"),
        page->GetModesCheckedValue(QStringLiteral("artifact-axis")));
    for (const auto& id : {QStringLiteral("artifact-index"), QStringLiteral("artifact-index-v"),
             QStringLiteral("artifact-iterations"),
             QStringLiteral("artifact-diffusion-threshold"), QStringLiteral("artifact-factor"),
             QStringLiteral("artifact-slab")})
        state.insert(id, page->GetFieldValueForTest(id));
    for (const auto& id : {QStringLiteral("artifact-processing"),
             QStringLiteral("artifact-protection"), QStringLiteral("artifact-quality")}) {
        const auto* edit = page->findChild<QLineEdit*>(id);
        state.insert(id + QStringLiteral("-text"), edit ? QJsonValue(edit->text()) : QJsonValue());
        state.insert(id + QStringLiteral("-ref"),
            edit ? QJsonValue(edit->property("refId").toString()) : QJsonValue());
    }
    if (const auto* candidate = page->findChild<QLabel*>(QStringLiteral("artifact-candidates")))
        state.insert(QStringLiteral("candidate"), candidate->text());
    if (const auto* status = page->findChild<QLabel*>(QStringLiteral("prototypeStatus"))) {
        state.insert(QStringLiteral("status"), status->text());
        state.insert(QStringLiteral("statusTone"), status->property("feedbackTone").toString());
    }
    for (const auto& id : {QStringLiteral("artifact-generate"),
             QStringLiteral("artifact-publish"), QStringLiteral("artifact-discard")}) {
        if (const auto* button = page->findChild<QPushButton*>(id)) {
            state.insert(id + QStringLiteral("-hidden"), button->isHidden());
            state.insert(id + QStringLiteral("-enabled"), button->isEnabled());
        }
    }
    return QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact));
}

void ArtifactCorrectionDialog::UpdateMethodCards(const QString& method)
{
    const bool ring = method.isEmpty() || method == kMethodRing || method == kMethodSmooth;
    const bool diffusion = method == kMethodDiffusion || method == kMethodSmooth;
    if (m_ringCard) m_ringCard->setVisible(ring);
    if (m_diffusionCard) m_diffusionCard->setVisible(diffusion);
}

void ArtifactCorrectionDialog::UpdateActionButtons()
{
    auto* page = m_page.data();
    const auto footer = [page](const char* id) -> QPushButton* {
        return page ? page->findChild<QPushButton*>(QString::fromLatin1(id)) : nullptr;
    };
    auto* generate = footer("artifact-generate");
    auto* publish = footer("artifact-publish");
    auto* discard = footer("artifact-discard");
    if (m_generate) {
        m_generate->setEnabled(generate && generate->isEnabled());
        m_generate->setToolTip(generate ? generate->toolTip() : QString());
    }
    if (m_publish) {
        m_publish->setVisible(publish && !publish->isHidden());
        m_publish->setEnabled(publish && publish->isEnabled());
        m_publish->setToolTip(publish ? publish->toolTip() : QString());
    }
    if (m_discard) {
        m_discard->setVisible(discard && !discard->isHidden());
        m_discard->setEnabled(discard && discard->isEnabled());
        m_discard->setToolTip(discard ? discard->toolTip() : QString());
    }
}

void ArtifactCorrectionDialog::SyncFromPage()
{
    auto* page = Page();
    // 运行时切换可能替换页面副本：丢弃旧页待提交编辑，避免跨数据集串值。
    const bool pageChanged = page != m_page.data();
    m_page = page;
    if (pageChanged) {
        m_dirty.clear();
        m_pendingText.clear();
        m_localStatus.clear();
        m_lastSignature.clear();
    }
    const bool available = page != nullptr;
    if (m_methodRow) m_methodRow->setEnabled(available);
    if (m_roiToggle) m_roiToggle->setEnabled(available);
    if (m_roiBody) m_roiBody->setEnabled(available);
    if (m_ringCard) m_ringCard->setEnabled(available);
    if (m_diffusionCard) m_diffusionCard->setEnabled(available);
    if (!page) {
        SetStatus(QStringLiteral("校正页尚未构建。"), true);
        UpdateActionButtons();
        return;
    }
    const auto signature = PageSignature();
    const bool changed = signature != m_lastSignature;
    m_lastSignature = signature;
    const auto method = page->GetModesCheckedValue(QStringLiteral("artifact-methods"));
    const auto axis = page->GetModesCheckedValue(QStringLiteral("artifact-axis"));
    if (changed) {
        m_syncing = true;
        const auto setMethod = [](QToolButton* button, bool checked) {
            if (button && button->isChecked() != checked) {
                const QSignalBlocker blocker(button);
                button->setChecked(checked);
            }
        };
        setMethod(m_methodRing, method.isEmpty() || method == kMethodRing);
        setMethod(m_methodDiffusion, method == kMethodDiffusion);
        setMethod(m_methodCombined, method == kMethodSmooth);
        const auto setAxis = [](QToolButton* button, bool checked) {
            if (button && button->isChecked() != checked) {
                const QSignalBlocker blocker(button);
                button->setChecked(checked);
            }
        };
        setAxis(m_axisX, axis == QLatin1String("0"));
        setAxis(m_axisY, axis == QLatin1String("1"));
        setAxis(m_axisZ, axis == QLatin1String("2"));
        const auto setText = [this](QLineEdit* edit, const QJsonValue& value) {
            if (!edit || edit->hasFocus()) return;
            const auto text = PageValueText(value);
            if (edit->text() == text) return;
            const QSignalBlocker blocker(edit);
            edit->setText(text);
        };
        setText(m_indexU, page->GetFieldValueForTest(QStringLiteral("artifact-index")));
        setText(m_indexV, page->GetFieldValueForTest(QStringLiteral("artifact-index-v")));
        const auto setDoubleSpin = [this](QDoubleSpinBox* spin, const QJsonValue& value) {
            if (!spin || spin->hasFocus()) return;
            double number = 0.0;
            const bool known = value.isDouble()
                ? (number = value.toDouble(), std::isfinite(number))
                : ToDouble(value.toString(), number);
            if (!known) return;
            const double rounded = QString::number(number, 'f', spin->decimals()).toDouble();
            if (spin->value() == rounded) return;
            const QSignalBlocker blocker(spin);
            spin->setValue(rounded);
        };
        const auto setIntSpin = [this](QSpinBox* spin, const QJsonValue& value) {
            if (!spin || spin->hasFocus()) return;
            double number = 0.0;
            const bool known = value.isDouble()
                ? (number = value.toDouble(), std::isfinite(number))
                : ToDouble(value.toString(), number);
            if (!known) return;
            const int rounded = qBound(spin->minimum(), qRound(number), spin->maximum());
            if (spin->value() == rounded) return;
            const QSignalBlocker blocker(spin);
            spin->setValue(rounded);
        };
        setIntSpin(m_iterations,
            page->GetFieldValueForTest(QStringLiteral("artifact-iterations")));
        setDoubleSpin(m_threshold,
            page->GetFieldValueForTest(QStringLiteral("artifact-diffusion-threshold")));
        setDoubleSpin(m_factor,
            page->GetFieldValueForTest(QStringLiteral("artifact-factor")));
        setIntSpin(m_slab, page->GetFieldValueForTest(QStringLiteral("artifact-slab")));
        const auto setRoi = [this, page](QLineEdit* edit, const QString& fieldId) {
            if (!edit || edit->hasFocus()) return;
            const auto* source = page->findChild<QLineEdit*>(fieldId);
            const auto text = source ? source->text() : QString();
            if (edit->text() != text) {
                const QSignalBlocker blocker(edit);
                edit->setText(text);
            }
        };
        setRoi(m_roiProcessing, QStringLiteral("artifact-processing"));
        setRoi(m_roiProtection, QStringLiteral("artifact-protection"));
        setRoi(m_roiQuality, QStringLiteral("artifact-quality"));
        m_syncing = false;
    }
    UpdateMethodCards(method);
    UpdateActionButtons();
    QString candidate = QStringLiteral("无候选");
    if (auto* label = page->findChild<QLabel*>(QStringLiteral("artifact-candidates")))
        candidate = label->text();
    const auto candidateText = QStringLiteral("状态：") + candidate;
    if (m_candidateStatus && m_candidateStatus->text() != candidateText)
        m_candidateStatus->setText(candidateText);
    QString statusText;
    bool statusError = false;
    if (auto* label = page->findChild<QLabel*>(QStringLiteral("prototypeStatus"))) {
        statusText = label->text();
        statusError = label->property("feedbackTone").toString() == QLatin1String("error");
    }
    // 本地校验提示不被页面的空状态立刻擦掉；用户再编辑/触发动作时清除。
    if (m_localStatus.isEmpty() && statusText != GetStatusForTest())
        SetStatus(statusText, statusError);
}

// 仅测试填入文本与 m_pendingText，不触发 valueChanged；合法非默认值不会写回页面。
bool ArtifactCorrectionDialog::SetDiffusionTextForTest(const QString& fieldId,
    const QString& text)
{
    QAbstractSpinBox* spin = nullptr;
    const auto objectName = QStringLiteral("vgmax-") + fieldId;
    for (auto* candidate : findChildren<QAbstractSpinBox*>())
        if (candidate->objectName() == objectName) {
            spin = candidate;
            break;
        }
    if (!spin) return false;
    auto* edit = spin->findChild<QLineEdit*>();
    if (!edit) return false;
    m_pendingText.insert(fieldId, text);
    const QSignalBlocker blocker(edit);
    edit->setText(text);
    return true;
}

QWidget* ArtifactCorrectionDialog::MirrorForField(const QString& fieldId,
    const QString& value)
{    if (fieldId == QLatin1String("artifact-methods")) {
        if (value == kMethodDiffusion) return m_methodDiffusion;
        if (value == kMethodSmooth) return m_methodCombined;
        return m_methodRing;
    }
    if (fieldId == QLatin1String("artifact-axis")) {
        if (value == QLatin1String("0")) return m_axisX;
        if (value == QLatin1String("1")) return m_axisY;
        return m_axisZ;
    }
    if (fieldId == QLatin1String("artifact-index")) return m_indexU;
    if (fieldId == QLatin1String("artifact-index-v")) return m_indexV;
    if (fieldId == QLatin1String("artifact-iterations")) return m_iterations;
    if (fieldId == QLatin1String("artifact-diffusion-threshold")) return m_threshold;
    if (fieldId == QLatin1String("artifact-factor")) return m_factor;
    if (fieldId == QLatin1String("artifact-slab")) return m_slab;
    if (fieldId == QLatin1String("artifact-processing")
        || fieldId == QLatin1String("artifact-protection")
        || fieldId == QLatin1String("artifact-quality")) {
        SetRoiSectionExpanded(true);
        if (fieldId == QLatin1String("artifact-processing")) return m_roiProcessing;
        if (fieldId == QLatin1String("artifact-protection")) return m_roiProtection;
        return m_roiQuality;
    }
    return nullptr;
}

QWidget* ShowArtifactCorrectionDialog(TestWindow& window)
{
    EnsureArtifactDialogRegistered();
    auto* existing = window.findChild<QWidget*>(QStringLiteral("vgmaxArtifactDialog"));
    auto* dialog = dynamic_cast<ArtifactCorrectionDialog*>(existing);
    if (!dialog) dialog = new ArtifactCorrectionDialog(&window);
    dialog->SyncFromPage();
    dialog->show();
    dialog->raise();
    return dialog;
}
}
