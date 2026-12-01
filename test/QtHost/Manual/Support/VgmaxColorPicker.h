// 测试用途：VGMAX 暗色 HSV 取色浮层（色环 + SV 方块 + Hex/RGB + 预设 + 可选 Alpha）。
#pragma once
#include "VgmaxDialog.h"
#include <QColor>
#include <functional>

class QLineEdit;
class QSpinBox;
class QSlider;
class QLabel;
class QWidget;

namespace Manual {
class VgmaxColorWheel;
class VgmaxColorPicker : public VgmaxDialog {
public:
    explicit VgmaxColorPicker(QWidget* parent = nullptr, const QColor& initial = Qt::white,
        bool withAlpha = false);
    QColor GetColor() const { return m_color; }
    void SetColor(const QColor& color);
    bool HasAlpha() const { return m_withAlpha; }
    // 单实例便捷入口：重复打开只更新初值并前置；确定为非模态回调。
    static VgmaxColorPicker* ShowFor(QWidget* parent, const QColor& initial, bool withAlpha,
        std::function<void(const QColor&)> onAccepted);
    std::function<void(const QColor&)> onColorChanged;
protected:
    void showEvent(QShowEvent* event) override;
private:
    void SyncControls();
    void ApplyColor(const QColor& color, bool fromWheel);
    void UpdateHex();
    QColor m_color;
    bool m_withAlpha = false;
    bool m_syncing = false;
    VgmaxColorWheel* m_wheel = nullptr;
    QLineEdit* m_hex = nullptr;
    QSpinBox* m_red = nullptr;
    QSpinBox* m_green = nullptr;
    QSpinBox* m_blue = nullptr;
    QSpinBox* m_alpha = nullptr;
    QSlider* m_alphaSlider = nullptr;
    QWidget* m_swatch = nullptr;
    QLabel* m_swatchLabel = nullptr;
    std::function<void(const QColor&)> m_accepted;
};
}
