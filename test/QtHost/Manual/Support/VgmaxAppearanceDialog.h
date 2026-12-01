// 测试用途：Stage-15.3 Lane C 独占：对象外观与颜色弹窗（零件/ROI 可调，表面只读）。
#pragma once
#include "VgmaxDialog.h"
#include <QColor>
#include <QJsonObject>
#include <QString>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QVBoxLayout;
class QWidget;

namespace Manual {
class TestWindow;
class VgmaxAppearanceDialog final : public VgmaxDialog {
public:
    explicit VgmaxAppearanceDialog(QWidget* parent = nullptr);
    ~VgmaxAppearanceDialog() override;
    // 单实例入口：按节点 kind 重建内容（零件/ROI 可调，表面只读）。
    static VgmaxAppearanceDialog* ShowForNode(TestWindow& window, const QJsonObject& node,
        const QString& sourceId);
    void SetTarget(const QJsonObject& node, const QString& sourceId);
    QJsonObject GetStateForTest() const;
    bool IsReadOnlyForTest() const { return m_kind == QLatin1String("surface"); }
private:
    void Rebuild();
    void ClearContent();
    void RefreshSwatch();
    void PickColor();
    void Apply();
    void AddPartControls();
    void AddRoiControls();
    void AddSurfaceReadOnly();
    QString NodeTitle() const;
    QString NodeRef() const;
    QString NodeStatus() const;
    QWidget* m_content = nullptr;
    QVBoxLayout* m_contentLayout = nullptr;
    QLabel* m_heading = nullptr;
    QLabel* m_summary = nullptr;
    QWidget* m_swatch = nullptr;
    QPushButton* m_colorButton = nullptr;
    QSlider* m_opacitySlider = nullptr;
    QLabel* m_opacityValue = nullptr;
    QComboBox* m_boundary = nullptr;
    QCheckBox* m_volume = nullptr;
    QCheckBox* m_byObject = nullptr;
    QPushButton* m_apply = nullptr;
    QLabel* m_badge = nullptr;
    QLabel* m_note = nullptr;
    QJsonObject m_node;
    QString m_sourceId;
    QString m_kind;
    QColor m_color = QColor(QStringLiteral("#315f9d"));
    double m_opacity = 1.0;
    bool m_volumeEnabled = false;
    bool m_colourByObject = false;
    bool m_archived = false;
    QString m_boundaryValue = QStringLiteral("Default");
};
}
