// 测试用途：通用 scalar 色带预览（连续/分段/发散/公差、范围外色标、alpha 折线叠加）。
#pragma once
#include <QColor>
#include <QList>
#include <QPointF>
#include <QSize>
#include <QVector>
#include <QWidget>

namespace Manual {
struct VgmaxBandStop {
    double position = 0.0;
    QColor color;
};
struct VgmaxBandSegment {
    double from = 0.0;
    double to = 1.0;
    QColor low;
    QColor high;
};
enum class VgmaxBandMode { Continuous, Segmented, Diverging, Tolerance };

class VgmaxBandPreview : public QWidget {
public:
    explicit VgmaxBandPreview(QWidget* parent = nullptr);
    void SetMode(VgmaxBandMode mode);
    VgmaxBandMode GetMode() const { return m_mode; }
    void SetRange(double minimum, double maximum);
    void SetContinuous(const QList<VgmaxBandStop>& stops);
    void SetSegments(const QList<VgmaxBandSegment>& segments);
    void SetDiverging(const QColor& low, const QColor& middle, const QColor& high);
    void SetTolerance(const QColor& below, const QColor& inside, const QColor& above,
        double lower, double upper);
    void SetBelowColor(const QColor& color);
    void SetAboveColor(const QColor& color);
    void SetShowOutOfRange(bool shown);
    // 归一化折线（x/y 均为 0..1；y=1 表示完全不透明），用于传输函数 alpha 曲线叠加。
    void SetAlphaPolyline(const QVector<QPointF>& points);
    void ClearAlphaPolyline();
    void SetOpacity(double opacity);
    QColor ColorAt(double value) const;
    QSize sizeHint() const override { return QSize(240, 22); }
    QSize minimumSizeHint() const override { return QSize(80, 18); }
protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
private:
    QColor Visual(const QColor& color) const;
    VgmaxBandMode m_mode = VgmaxBandMode::Continuous;
    double m_minimum = 0.0;
    double m_maximum = 1.0;
    QList<VgmaxBandStop> m_stops;
    QList<VgmaxBandSegment> m_segments;
    QColor m_low;
    QColor m_middle;
    QColor m_high;
    QColor m_below;
    QColor m_above;
    QColor m_belowRange;
    QColor m_aboveRange;
    bool m_showOutOfRange = true;
    double m_toleranceLower = 0.0;
    double m_toleranceUpper = 1.0;
    QVector<QPointF> m_alpha;
    double m_opacity = 1.0;
    int m_hoverX = -1;
};
}
