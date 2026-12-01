// 测试用途：Stage-15.3 Lane B 独占：相机/灯光本地状态控制器（占位）。
#pragma once
#include <QColor>
#include <QString>

namespace Manual {
class CameraLightController final {
public:
    CameraLightController() = default;
    ~CameraLightController() = default;
    void SetKeyLightEnabled(bool enabled) { m_keyEnabled = enabled; }
    bool IsKeyLightEnabled() const { return m_keyEnabled; }
    void SetKeyLightColor(const QColor& color) { m_keyColor = color; }
    QColor KeyLightColor() const { return m_keyColor; }
private:
    bool m_keyEnabled = true;
    QColor m_keyColor = QColor(Qt::white);
};
}
