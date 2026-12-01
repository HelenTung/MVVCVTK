// 测试用途：色带预览绘制；颜色经 uiAuditGrayscale 派生，避免审计图出现彩色残点。
#include "VgmaxBandPreview.h"
#include "ThemeTokens.h"
#include <QApplication>
#include <QLinearGradient>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>
#include <algorithm>
#include <cmath>

namespace Manual {
VgmaxBandPreview::VgmaxBandPreview(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("vgmax-band-preview"));
    setMinimumHeight(18);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setMouseTracking(true);
    m_low = QColor(QStringLiteral("#315f9d"));
    m_middle = QColor(QStringLiteral("#bdbdbd"));
    m_high = QColor(QStringLiteral("#d9534f"));
    m_below = QColor(QStringLiteral("#5bc0de"));
    m_above = QColor(QStringLiteral("#e2bc7a"));
    m_belowRange = QColor(QStringLiteral("#252525"));
    m_aboveRange = QColor(QStringLiteral("#252525"));
}

QColor VgmaxBandPreview::Visual(const QColor& color) const
{
    if (!qApp || !qApp->property("uiAuditGrayscale").toBool()) return color;
    const int gray = qGray(color.rgb());
    return QColor(gray, gray, gray, color.alpha());
}

void VgmaxBandPreview::SetMode(VgmaxBandMode mode)
{
    m_mode = mode;
    update();
}

void VgmaxBandPreview::SetRange(double minimum, double maximum)
{
    if (maximum <= minimum) return;
    m_minimum = minimum;
    m_maximum = maximum;
    update();
}

void VgmaxBandPreview::SetContinuous(const QList<VgmaxBandStop>& stops)
{
    m_stops = stops;
    std::sort(m_stops.begin(), m_stops.end(), [](const auto& left, const auto& right) {
        return left.position < right.position;
    });
    update();
}

void VgmaxBandPreview::SetSegments(const QList<VgmaxBandSegment>& segments)
{
    m_segments = segments;
    update();
}

void VgmaxBandPreview::SetDiverging(const QColor& low, const QColor& middle, const QColor& high)
{
    m_low = low;
    m_middle = middle;
    m_high = high;
    m_mode = VgmaxBandMode::Diverging;
    update();
}

void VgmaxBandPreview::SetTolerance(const QColor& below, const QColor& inside,
    const QColor& above, double lower, double upper)
{
    m_below = below;
    m_low = inside;
    m_above = above;
    m_toleranceLower = lower;
    m_toleranceUpper = upper;
    m_mode = VgmaxBandMode::Tolerance;
    update();
}

void VgmaxBandPreview::SetBelowColor(const QColor& color)
{
    m_belowRange = color;
    update();
}

void VgmaxBandPreview::SetAboveColor(const QColor& color)
{
    m_aboveRange = color;
    update();
}

void VgmaxBandPreview::SetShowOutOfRange(bool shown)
{
    m_showOutOfRange = shown;
    update();
}

void VgmaxBandPreview::SetAlphaPolyline(const QVector<QPointF>& points)
{
    m_alpha = points;
    update();
}

void VgmaxBandPreview::ClearAlphaPolyline()
{
    m_alpha.clear();
    update();
}

void VgmaxBandPreview::SetOpacity(double opacity)
{
    m_opacity = std::clamp(opacity, 0.0, 1.0);
    update();
}

QColor VgmaxBandPreview::ColorAt(double value) const
{
    const double ratio = m_maximum > m_minimum
        ? std::clamp((value - m_minimum) / (m_maximum - m_minimum), 0.0, 1.0) : 0.0;
    if (m_mode == VgmaxBandMode::Tolerance) {
        if (value < m_toleranceLower) return m_below;
        if (value > m_toleranceUpper) return m_above;
        return m_low;
    }
    if (m_mode == VgmaxBandMode::Diverging) {
        if (ratio < 0.5) {
            const double t = ratio * 2.0;
            return QColor::fromRgbF(m_low.redF() + (m_middle.redF() - m_low.redF()) * t,
                m_low.greenF() + (m_middle.greenF() - m_low.greenF()) * t,
                m_low.blueF() + (m_middle.blueF() - m_low.blueF()) * t);
        }
        const double t = (ratio - 0.5) * 2.0;
        return QColor::fromRgbF(m_middle.redF() + (m_high.redF() - m_middle.redF()) * t,
            m_middle.greenF() + (m_high.greenF() - m_middle.greenF()) * t,
            m_middle.blueF() + (m_high.blueF() - m_middle.blueF()) * t);
    }
    if (m_mode == VgmaxBandMode::Segmented) {
        for (const auto& segment : m_segments) {
            const double span = segment.to - segment.from;
            if (span <= 0.0) continue;
            if (value >= segment.from && value <= segment.to) {
                const double t = std::clamp((value - segment.from) / span, 0.0, 1.0);
                return QColor::fromRgbF(segment.low.redF() + (segment.high.redF() - segment.low.redF()) * t,
                    segment.low.greenF() + (segment.high.greenF() - segment.low.greenF()) * t,
                    segment.low.blueF() + (segment.high.blueF() - segment.low.blueF()) * t);
            }
        }
        return m_segments.isEmpty() ? m_low : m_segments.last().high;
    }
    if (m_stops.isEmpty()) return m_low;
    if (value <= m_stops.first().position) return m_stops.first().color;
    if (value >= m_stops.last().position) return m_stops.last().color;
    for (int index = 1; index < m_stops.size(); ++index) {
        const auto& right = m_stops.at(index);
        if (value > right.position) continue;
        const auto& left = m_stops.at(index - 1);
        const double span = right.position - left.position;
        const double t = span <= 0.0 ? 0.0 : (value - left.position) / span;
        return QColor::fromRgbF(left.color.redF() + (right.color.redF() - left.color.redF()) * t,
            left.color.greenF() + (right.color.greenF() - left.color.greenF()) * t,
            left.color.blueF() + (right.color.blueF() - left.color.blueF()) * t);
    }
    return m_stops.last().color;
}

void VgmaxBandPreview::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, false);
    const auto& tokens = IndustrialDarkTokens();
    const QRectF bounds = rect().adjusted(1, 1, -1, -1);
    painter.fillRect(rect(), Visual(tokens.inputSurface));
    const int edge = m_showOutOfRange && height() >= 18 ? 12 : 0;
    const QRectF band(bounds.left() + edge, bounds.top(), bounds.width() - 2 * edge, bounds.height());
    if (m_showOutOfRange && edge > 0) {
        painter.fillRect(QRectF(bounds.left(), bounds.top(), edge, bounds.height()),
            Visual(m_belowRange));
        painter.fillRect(QRectF(bounds.right() - edge, bounds.top(), edge, bounds.height()),
            Visual(m_aboveRange));
    }
    if (m_mode == VgmaxBandMode::Segmented && !m_segments.isEmpty()) {
        for (const auto& segment : m_segments) {
            const double from = (segment.from - m_minimum) / (m_maximum - m_minimum);
            const double to = (segment.to - m_minimum) / (m_maximum - m_minimum);
            const QRectF cell(band.left() + band.width() * std::clamp(from, 0.0, 1.0), band.top(),
                band.width() * std::clamp(to - from, 0.0, 1.0), band.height());
            QLinearGradient gradient(cell.topLeft(), cell.topRight());
            gradient.setColorAt(0.0, Visual(segment.low));
            gradient.setColorAt(1.0, Visual(segment.high));
            painter.fillRect(cell, gradient);
        }
    } else {
        QLinearGradient gradient(band.topLeft(), band.topRight());
        const int samples = 64;
        for (int index = 0; index <= samples; ++index) {
            const double ratio = static_cast<double>(index) / samples;
            gradient.setColorAt(ratio, Visual(ColorAt(m_minimum + ratio * (m_maximum - m_minimum))));
        }
        painter.fillRect(band, gradient);
    }
    if (!m_alpha.isEmpty()) {
        QPainterPath path;
        path.moveTo(band.left(), band.bottom());
        for (const auto& point : m_alpha) {
            const double x = band.left() + std::clamp(point.x(), 0.0, 1.0) * band.width();
            const double y = band.bottom() - std::clamp(point.y(), 0.0, 1.0) * band.height();
            path.lineTo(x, y);
        }
        path.lineTo(band.right(), band.bottom());
        painter.setPen(QPen(Visual(tokens.text), 1.2));
        painter.setBrush(QColor(255, 255, 255, 30));
        painter.drawPath(path);
    }
    painter.setPen(Visual(tokens.divider));
    painter.drawRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5));
    if (height() >= 40) {
        painter.setPen(Visual(tokens.muted));
        const auto fmt = [](double value) { return QString::number(value, 'g', 5); };
        // 两端数值与 1px 边框/范围外色条留出清晰内边距，避免“0/1”紧贴描边。
        const QRectF labelRect = (m_showOutOfRange && edge > 0)
            ? band.adjusted(6, 2, -6, -3) : bounds.adjusted(6, 2, -6, -3);
        painter.drawText(labelRect, Qt::AlignLeft | Qt::AlignBottom, fmt(m_minimum));
        painter.drawText(labelRect, Qt::AlignRight | Qt::AlignBottom, fmt(m_maximum));
    }
    if (m_opacity < 1.0) {
        painter.fillRect(rect(), QColor(0, 0, 0,
            static_cast<int>((1.0 - m_opacity) * 90)));
    }
}

void VgmaxBandPreview::mouseMoveEvent(QMouseEvent* event)
{
    m_hoverX = event->pos().x();
    const double ratio = width() > 1 ? std::clamp(event->pos().x() / double(width()), 0.0, 1.0) : 0.0;
    const double value = m_minimum + ratio * (m_maximum - m_minimum);
    QToolTip::showText(event->globalPos(),
        QStringLiteral("%1").arg(value, 0, 'g', 6), this);
    QWidget::mouseMoveEvent(event);
}

void VgmaxBandPreview::leaveEvent(QEvent* event)
{
    m_hoverX = -1;
    QToolTip::hideText();
    QWidget::leaveEvent(event);
}
}
