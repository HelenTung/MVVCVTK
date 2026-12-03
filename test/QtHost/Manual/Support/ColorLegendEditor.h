// 测试用途：VGMAX 色标编辑弹窗；保留 colorLegendParameters/applyColorLegend 既有契约。
#pragma once
#include "VgmaxDialog.h"
#include <QJsonObject>
#include <QString>
#include <functional>

class QLabel;
class QShowEvent;

namespace Manual {
class ParameterEditor;
class VgmaxBandPreview;
class ColorLegendEditor final : public VgmaxDialog {
public:
    ColorLegendEditor(QString module, QString action, QJsonObject parameters,
        std::function<void(QJsonObject)> submit, QWidget* parent);
    void SetApplied(const QString& description);
protected:
    void showEvent(QShowEvent* event) override;
private:
    void RefreshPreview();
    void ApplyPreset(const QString& presetId);
    QString m_module;
    QString m_action;
    QJsonObject m_parameters;
    ParameterEditor* m_editor = nullptr;
    QLabel* m_applied = nullptr;
    VgmaxBandPreview* m_preview = nullptr;
};
}
