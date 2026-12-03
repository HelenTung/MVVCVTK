// 测试用途：8px 平滑往复进度条实现；颜色经 VgmaxDialog::AuditColor 派生，尊重灰度审计。
#include "VgmaxProgressBar.h"
#include "ThemeTokens.h"
#include "VgmaxDialog.h"
#include <QElapsedTimer>
#include <QHideEvent>
#include <QLinearGradient>
#include <QPainter>
#include <QShowEvent>
#include <QTimer>
#include <algorithm>
#include <cmath>

namespace Manual {
namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr int kAnimationIntervalMs = 16;
constexpr int kWatchIntervalMs = 120;
constexpr double kSweepPeriodMs = 1400.0;
constexpr double kHighlightRatio = 0.30;
QColor Audit(const QColor& color)
{
    return VgmaxDialog::AuditColor(color);
}
}

VgmaxProgressBar::VgmaxProgressBar(QWidget* parent) : QProgressBar(parent)
{
    setObjectName(QStringLiteral("vgmaxProgressBar"));
    setFixedHeight(8);
    setTextVisible(false);
    m_clock = new QElapsedTimer;
    m_animationTimer = new QTimer(this);
    m_animationTimer->setInterval(kAnimationIntervalMs);
    connect(m_animationTimer, &QTimer::timeout, this, [this] { update(); });
    m_watchTimer = new QTimer(this);
    m_watchTimer->setInterval(kWatchIntervalMs);
    connect(m_watchTimer, &QTimer::timeout, this, [this] { SyncAnimationState(); });
}

VgmaxProgressBar::~VgmaxProgressBar()
{
    if (m_animationTimer) m_animationTimer->stop();
    if (m_watchTimer) m_watchTimer->stop();
    delete m_clock;
    m_clock = nullptr;
}

void VgmaxProgressBar::SyncAnimationState()
{
    const bool indeterminate = minimum() == 0 && maximum() == 0;
    if (indeterminate) {
        if (!m_animationTimer->isActive()) {
            m_clock->restart();
            m_animationTimer->start();
        }
    } else {
        m_animationTimer->stop();
        update();
    }
}

void VgmaxProgressBar::showEvent(QShowEvent* event)
{
    QProgressBar::showEvent(event);
    SyncAnimationState();
    m_watchTimer->start();
}

void VgmaxProgressBar::hideEvent(QHideEvent* event)
{
    m_watchTimer->stop();
    m_animationTimer->stop();
    QProgressBar::hideEvent(event);
}

void VgmaxProgressBar::paintEvent(QPaintEvent*)
{
    const auto& tokens = IndustrialDarkTokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF outer = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(QPen(Audit(tokens.divider), 1.0));
    painter.setBrush(Audit(tokens.inputSurface));
    painter.drawRoundedRect(outer, 4.0, 4.0);
    const QRectF inner = outer.adjusted(1.0, 1.0, -1.0, -1.0);
    if (inner.width() <= 0.0 || inner.height() <= 0.0) return;
    const bool indeterminate = minimum() == 0 && maximum() == 0;
    if (indeterminate) {
        const double elapsed = m_clock ? static_cast<double>(m_clock->elapsed()) : 0.0;
        double t = std::fmod(elapsed / kSweepPeriodMs, 1.0);
        if (t < 0.0) t += 1.0;
        const double triangle = t < 0.5 ? t * 2.0 : 2.0 - t * 2.0;
        const double eased = 0.5 - 0.5 * std::cos(kPi * triangle);
        const double width = std::max(8.0, inner.width() * kHighlightRatio);
        const double x = inner.left() + eased * std::max(0.0, inner.width() - width);
        QLinearGradient gradient(x, 0.0, x + width, 0.0);
        QColor primary = Audit(tokens.primary);
        QColor soft = primary;
        soft.setAlpha(0);
        gradient.setColorAt(0.0, soft);
        gradient.setColorAt(0.18, primary);
        gradient.setColorAt(0.82, primary);
        gradient.setColorAt(1.0, soft);
        painter.setPen(Qt::NoPen);
        painter.setBrush(gradient);
        painter.drawRoundedRect(QRectF(x, inner.top(), width, inner.height()), 3.0, 3.0);
        return;
    }
    const int span = maximum() - minimum();
    const double ratio = span > 0
        ? std::clamp(static_cast<double>(value() - minimum()) / span, 0.0, 1.0) : 0.0;
    if (ratio <= 0.0) return;
    const QRectF fill(inner.left(), inner.top(), inner.width() * ratio, inner.height());
    QLinearGradient gradient(fill.topLeft(), fill.topRight());
    QColor primary = Audit(tokens.primary);
    gradient.setColorAt(0.0, primary);
    QColor bright = primary.lighter(118);
    gradient.setColorAt(0.55, bright);
    gradient.setColorAt(1.0, primary);
    painter.setPen(Qt::NoPen);
    painter.setBrush(gradient);
    painter.drawRoundedRect(fill, 3.0, 3.0);
}
}
