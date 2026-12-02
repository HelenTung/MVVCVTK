// 测试用途：VGMAX 弹窗基座实现；样式全部从 ThemeTokens 派生，尊重 uiAuditGrayscale。
#include "VgmaxDialog.h"
#include "ThemeTokens.h"
#include "WorkbenchStyle.h"
#include "App/TestWindow.h"
#include <QApplication>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QShowEvent>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <iostream>
#include <utility>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Manual {
namespace {
QString Hex(const QColor& color)
{
    return VgmaxDialog::AuditColor(color).name(QColor::HexRgb);
}
#ifdef _WIN32
using DwmGetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPVOID, DWORD);
DwmGetWindowAttributeFn ResolveDwmGet()
{
    static const auto function = []() -> DwmGetWindowAttributeFn {
        const HMODULE module = ::LoadLibraryW(L"dwmapi.dll");
        return module ? reinterpret_cast<DwmGetWindowAttributeFn>(
            ::GetProcAddress(module, "DwmGetWindowAttribute")) : nullptr;
    }();
    return function;
}
#endif
}

VgmaxDialog::VgmaxDialog(const QString& title, QWidget* parent, Options options)
    : QDialog(parent), m_options(options)
{
    setWindowTitle(title);
    setObjectName(QStringLiteral("vgmaxDialogBase"));
    // 只给 VGMAX 弹窗根加 1px 外框，不污染 QFileDialog 等原生对话框。
    setProperty("vgmaxDialogFrame", true);
    // 硬约束：所有 VGMAX 弹窗必须非模态，禁止 exec()/WindowModal 阻塞自动化事件循环。
    setModal(false);
    setWindowModality(Qt::NonModal);
    setAttribute(Qt::WA_DeleteOnClose, false);
    if (m_options.frame == FrameStyle::FramelessTool) {
        setWindowFlags(Qt::Tool | Qt::FramelessWindowHint);
        setAttribute(Qt::WA_TranslucentBackground, false);
    } else {
        // 去除 Qt 默认旧式“?”上下文帮助按钮；保留原生对话框边框/深色标题栏。
        setWindowFlags((windowFlags() | Qt::Dialog) & ~Qt::WindowContextHelpButtonHint);
    }
    if (!m_options.resizable) {
        setSizeGripEnabled(false);
        setFixedSize(m_options.minimumWidth, m_options.minimumHeight);
    }
    m_root = new QVBoxLayout(this);
    m_root->setContentsMargins(14, 12, 14, 12);
    m_root->setSpacing(8);
    if (m_options.scrollBody) {
        m_scroll = new QScrollArea(this);
        m_scroll->setObjectName(QStringLiteral("vgmax-dialog-scroll"));
        m_scroll->setWidgetResizable(true);
        m_scroll->setFrameShape(QFrame::NoFrame);
        m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto* body = new QWidget;
        body->setObjectName(QStringLiteral("vgmax-dialog-body"));
        m_bodyLayout = new QVBoxLayout(body);
        m_bodyLayout->setContentsMargins(0, 0, 4, 0);
        m_bodyLayout->setSpacing(10);
        m_scroll->setWidget(body);
        m_root->addWidget(m_scroll, 1);
    } else {
        auto* body = new QWidget(this);
        body->setObjectName(QStringLiteral("vgmax-dialog-body"));
        m_bodyLayout = new QVBoxLayout(body);
        m_bodyLayout->setContentsMargins(0, 0, 0, 0);
        m_bodyLayout->setSpacing(10);
        m_root->addWidget(body, 1);
    }
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("vgmax-dialog-status"));
    m_status->setWordWrap(false);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_status->hide();
    m_root->addWidget(m_status, 0);
    auto* divider = new QFrame(this);
    divider->setObjectName(QStringLiteral("vgmax-dialog-divider"));
    divider->setFrameShape(QFrame::NoFrame);
    divider->setFixedHeight(1);
    divider->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_root->addWidget(divider, 0);
    m_footerWidget = new QWidget(this);
    m_footerWidget->setObjectName(QStringLiteral("vgmax-dialog-footer"));
    m_footerWidget->setAttribute(Qt::WA_StyledBackground, true);
    m_footer = new QHBoxLayout(m_footerWidget);
    m_footer->setContentsMargins(0, 8, 0, 0);
    m_footer->setSpacing(8);
    m_footer->addStretch(1);
    m_root->addWidget(m_footerWidget, 0);
    setMinimumSize(m_options.minimumWidth, m_options.minimumHeight);
    setStyleSheet(DialogStyleSheet());
}

VgmaxDialog::~VgmaxDialog()
{
    // 析构时注销截图叠层；TestWindow 析构已清空清单时该调用是无操作。
    RegisterOverlay(false);
}

QVBoxLayout* VgmaxDialog::Body()
{
    return m_bodyLayout;
}

QHBoxLayout* VgmaxDialog::Footer()
{
    return m_footer;
}

QPushButton* VgmaxDialog::AddFooterButton(const QString& text, bool primary,
    const QString& objectName)
{
    auto* button = new QPushButton(text, m_footerWidget);
    if (!objectName.isEmpty()) button->setObjectName(objectName);
    button->setProperty("uiPrimary", primary);
    button->setMinimumSize(72, 26);
    button->setCursor(Qt::PointingHandCursor);
    m_footer->addWidget(button, 0);
    if (primary && !m_primary) m_primary = button;
    return button;
}

QLabel* VgmaxDialog::AddSectionTitle(const QString& text)
{
    auto* label = new QLabel(text, this);
    label->setObjectName(QStringLiteral("vgmax-dialog-section"));
    label->setProperty("vgmaxSectionTitle", true);
    m_bodyLayout->addWidget(label, 0);
    return label;
}

QWidget* VgmaxDialog::AddCard(const QString& objectName)
{
    auto* card = new QWidget(this);
    card->setObjectName(objectName.isEmpty() ? QStringLiteral("vgmax-dialog-card") : objectName);
    card->setProperty("vgmaxCard", true);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);
    m_bodyLayout->addWidget(card, 0);
    return card;
}

void VgmaxDialog::SetStatus(const QString& text, bool error)
{
    if (!m_status) return;
    m_status->setText(text);
    m_status->setProperty("uiError", error);
    m_status->setVisible(!text.isEmpty());
    m_status->style()->unpolish(m_status);
    m_status->style()->polish(m_status);
}

QString VgmaxDialog::GetStatusForTest() const
{
    return m_status ? m_status->text() : QString();
}

QString VgmaxDialog::DialogStyleSheet()
{
    const auto& t = IndustrialDarkTokens();
    const QString bodyPt = QString::number(t.bodyPt, 'f', 1);
    const QString pageTitlePt = QString::number(t.pageTitlePt, 'f', 1);
    QString qss = QStringLiteral(R"(
QDialog {
    background: @surface;
    color: @text;
    font-family: @fontFamily;
    font-size: @bodyPtpt;
}
QDialog[vgmaxDialogFrame="true"] { border: 1px solid #555555; }
QLabel { background: transparent; color: @text; font-size: @bodyPtpt; }
QLabel[vgmaxSectionTitle="true"] {
    color: @text; font-weight: 600; font-size: @bodyPtpt; padding-top: 2px;
}
QLabel#vgmax-dialog-status { color: @muted; min-height: 20px; }
QFrame#vgmax-dialog-divider { background: @divider; border: none; max-height: 1px; }
QLabel[uiError="true"] { color: @error; }
QWidget[vgmaxCard="true"] {
    background: @canvas; border: 1px solid @divider; border-radius: 2px;
}
QLineEdit, QPlainTextEdit, QComboBox, QSpinBox, QDoubleSpinBox {
    background: @inputSurface; color: @text; border: 1px solid @divider;
    border-radius: 2px; min-height: 22px; padding: 1px 6px;
    selection-background-color: @primary; selection-color: #ffffff;
}
/* QSpinBox/QDoubleSpinBox 的内嵌编辑框也是 QLineEdit；不得叠加外层边框/内边距。 */
QSpinBox > QLineEdit, QDoubleSpinBox > QLineEdit {
    background: transparent; border: none; padding: 0px; margin: 0px; min-height: 0px;
}
QLineEdit:focus, QPlainTextEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus {
    border: 2px solid @focus; padding: 0px 5px;
}
QLineEdit[uiInvalid="true"], QPlainTextEdit[uiInvalid="true"], QComboBox[uiInvalid="true"],
QSpinBox[uiInvalid="true"], QDoubleSpinBox[uiInvalid="true"] {
    border: 2px solid @error; padding: 0px 5px;
}
QLineEdit:disabled, QPlainTextEdit:disabled, QComboBox:disabled,
QSpinBox:disabled, QDoubleSpinBox:disabled {
    background: @disabledSurface; color: @disabledText; border-color: @disabledLine;
}
QSpinBox::up-button, QSpinBox::down-button,
QDoubleSpinBox::up-button, QDoubleSpinBox::down-button {
    background: @inputSurface; border-left: 1px solid @divider;
}
/* NoButtons 模式必须彻底移除箭头区：属性选择器优先级高于上面的通用按钮规则。 */
QSpinBox[uiNoButtons="true"], QDoubleSpinBox[uiNoButtons="true"] { padding: 1px 4px; }
QSpinBox[uiNoButtons="true"]::up-button, QSpinBox[uiNoButtons="true"]::down-button,
QDoubleSpinBox[uiNoButtons="true"]::up-button, QDoubleSpinBox[uiNoButtons="true"]::down-button {
    width: 0px; height: 0px; border: none; padding: 0px; margin: 0px;
}
QComboBox QAbstractItemView {
    background: @inputSurface; color: @text; border: 1px solid @divider;
    selection-background-color: @selected; selection-color: @text;
}
QPushButton {
    background: @inputSurface; color: @text; border: 1px solid @controlLine;
    border-radius: 2px; min-height: 22px; min-width: 60px; padding: 2px 12px;
}
QPushButton:hover { background: @hoverSurface; }
QPushButton:pressed { background: @selected; }
QPushButton:disabled {
    background: @disabledSurface; color: @disabledText; border-color: @disabledLine;
}
QPushButton[uiPrimary="true"] {
    background: @primary; color: #ffffff; border: 1px solid @primary;
}
QPushButton[uiPrimary="true"]:hover { background: @primary; color: #ffffff; }
QPushButton[uiPrimary="true"]:disabled {
    background: @disabledSurface; color: @disabledText; border-color: @disabledLine;
}
QPushButton[uiMode="true"] { min-height: 24px; color: @muted; }
QPushButton[uiMode="true"]:checked {
    background: @selected; color: @text; border: 1px solid @primary;
}
QCheckBox { color: @text; spacing: 6px; }
QCheckBox::indicator {
    width: 14px; height: 14px; border: 1px solid @controlLine;
    background: @inputSurface; border-radius: 2px;
}
QCheckBox::indicator:checked { background: @primary; border-color: @primary; }
QSlider::groove:horizontal { height: 4px; background: @inputSurface; border: 1px solid @divider; }
QSlider::handle:horizontal {
    width: 12px; margin: -5px 0; border-radius: 2px;
    background: @controlLine; border: 1px solid @line;
}
QScrollArea { border: none; background: transparent; }
QScrollArea > QWidget > QWidget { background: transparent; }
QTreeView, QListView, QTreeWidget, QListWidget {
    background: @canvas; alternate-background-color: @inputSurface;
    color: @text; border: 1px solid @divider;
    selection-background-color: @selected; selection-color: @text;
}
QTreeView::item, QListView::item { padding: 2px 4px; }
QTreeView::item:selected, QListView::item:selected { background: @selected; color: @text; }
QHeaderView { background: @surface; }
QHeaderView::section {
    background: @surface; color: @text; border: 0; border-bottom: 1px solid @divider;
    padding: 4px 6px;
}
QScrollBar:vertical { background: @surface; width: 10px; margin: 0; }
QScrollBar::handle:vertical {
    background: @controlLine; min-height: 28px; border-radius: 2px; margin: 1px;
}
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
QToolButton {
    background: transparent; color: @text; border: 1px solid transparent;
    border-radius: 2px; padding: 2px 6px;
}
QToolButton:hover { background: @hoverSurface; border-color: @divider; }
QToolButton[uiMode="true"] {
    background: @inputSurface; color: @text; border: 1px solid @controlLine;
    border-radius: 2px; min-height: 24px; padding: 3px 8px;
}
QToolButton[uiMode="true"]:hover { background: @hoverSurface; }
QToolButton[uiMode="true"]:checked {
    background: @primary; color: #ffffff; border: 1px solid @primary; font-weight: 600;
}
QToolButton[uiMode="true"]:disabled {
    background: @disabledSurface; color: @disabledText; border-color: @disabledLine;
}
QFrame[frameShape="4"], QFrame[frameShape="5"] { color: @divider; }
)");
    const std::pair<const char*, QString> values[]{
        {"@surface", Hex(t.surface)}, {"@canvas", Hex(t.canvas)},
        {"@inputSurface", Hex(t.inputSurface)}, {"@line", Hex(t.line)},
        {"@divider", Hex(t.divider)}, {"@text", Hex(t.text)}, {"@muted", Hex(t.muted)},
        {"@primary", Hex(t.primary)}, {"@selected", Hex(t.selected)},
        {"@controlLine", Hex(t.controlLine)}, {"@hoverSurface", Hex(t.hoverSurface)},
        {"@disabledSurface", Hex(t.disabledSurface)}, {"@disabledText", Hex(t.disabledText)},
        {"@disabledLine", Hex(t.disabledLine)}, {"@focus", Hex(t.focus)},
        {"@error", Hex(t.error)}, {"@bodyPt", bodyPt}, {"@pageTitlePt", pageTitlePt},
        {"@fontFamily", t.fontFamily}};
    for (const auto& value : values) qss.replace(value.first, value.second);
    qss.replace(QStringLiteral("@bodyPtpt"), bodyPt + QStringLiteral("pt"));
    return qss;
}

QColor VgmaxDialog::AuditColor(const QColor& color)
{
    if (!qApp || !qApp->property("uiAuditGrayscale").toBool()) return color;
    const int gray = qGray(color.rgb());
    return QColor(gray, gray, gray, color.alpha());
}

bool VgmaxDialog::IsDarkTitleBarEnabled(QWidget* window)
{
#ifdef _WIN32
    if (!window || !window->isWindow()) return false;
    if (QGuiApplication::platformName() != QStringLiteral("windows")) return false;
    const WId id = window->internalWinId();
    if (!id) return false;
    const auto get = ResolveDwmGet();
    if (!get) return false;
    BOOL enabled = FALSE;
    const HWND handle = reinterpret_cast<HWND>(id);
    // DWMWA_USE_IMMERSIVE_DARK_MODE=20（Win10 2004+），旧版本为 19。
    if (FAILED(get(handle, 20, &enabled, sizeof(enabled))))
        if (FAILED(get(handle, 19, &enabled, sizeof(enabled))))
            return false;
    return enabled != FALSE;
#else
    Q_UNUSED(window);
    return false;
#endif
}

TestWindow* VgmaxDialog::FindTestWindow() const
{
    return dynamic_cast<TestWindow*>(parentWidget());
}

void VgmaxDialog::RegisterOverlay(bool shown)
{
    auto* owner = FindTestWindow();
    if (!owner) return;
    if (shown && !m_overlayRegistered) {
        owner->RegisterOverlayWidget(this);
        m_overlayRegistered = true;
    } else if (!shown && m_overlayRegistered) {
        owner->UnregisterOverlayWidget(this);
        m_overlayRegistered = false;
    }
}

void VgmaxDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    if (m_options.frame == FrameStyle::NativeDark) {
        ApplyDarkTitleBar(this);
        const bool dark = IsDarkTitleBarEnabled(this);
        std::cout << "VGMAX_DIALOG name=" << objectName().toStdString()
                  << " nativeDark=1 verified=" << (dark ? 1 : 0)
                  << " platform=" << QGuiApplication::platformName().toStdString() << '\n';
    } else {
        std::cout << "VGMAX_DIALOG name=" << objectName().toStdString()
                  << " framelessTool=1 verified=na\n";
    }
    if (!m_positioned) {
        m_positioned = true;
        auto* owner = window() == this ? parentWidget() : window();
        if (owner && owner->isVisible()) {
            const auto center = owner->mapToGlobal(owner->rect().center());
            move(center - QPoint(width() / 2, height() / 2));
        }
        if (auto* screen = this->screen() ? this->screen() : QGuiApplication::primaryScreen()) {
            const auto available = screen->availableGeometry();
            QRect rect = frameGeometry();
            if (rect.right() > available.right()) rect.moveRight(available.right());
            if (rect.bottom() > available.bottom()) rect.moveBottom(available.bottom());
            if (rect.left() < available.left()) rect.moveLeft(available.left());
            if (rect.top() < available.top()) rect.moveTop(available.top());
            move(rect.topLeft());
        }
    }
    RegisterOverlay(true);
    if (m_options.frame == FrameStyle::FramelessTool) {
        m_toolAutoCloseArmed = false;
        QTimer::singleShot(250, this, [this] { m_toolAutoCloseArmed = true; });
    }
}

void VgmaxDialog::hideEvent(QHideEvent* event)
{
    RegisterOverlay(false);
    QDialog::hideEvent(event);
    // 后台桌面无交互式前台激活：原生 Qt::Dialog 关闭后 Win32 不会把活动窗口还给父窗，
    // 后续父窗控件 setFocus() 后 hasFocus() 会为 false。显式把活动窗口恢复给父窗。
    if (!QCoreApplication::closingDown()) {
        auto* owner = parentWidget() ? parentWidget()->window() : nullptr;
        if (owner && owner != this && owner->isVisible() && owner->isEnabled()
            && (!QApplication::activeWindow() || QApplication::activeWindow() == this)) {
            owner->activateWindow();
            QApplication::setActiveWindow(owner);
        }
    }
}

void VgmaxDialog::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape) {
        event->accept();
        close();
        return;
    }
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
        && m_primary && m_primary->isEnabled()) {
        event->accept();
        m_primary->click();
        return;
    }
    QDialog::keyPressEvent(event);
}

void VgmaxDialog::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::ActivationChange && m_options.frame == FrameStyle::FramelessTool
        && m_toolAutoCloseArmed && isVisible() && !isActiveWindow()) {
        hide();
    }
    QDialog::changeEvent(event);
}
}
