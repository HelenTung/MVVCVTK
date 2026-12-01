// 测试用途：Stage-15.3 Lane C 独占：VGMAX 标量色标弹窗（非模态）。
#pragma once
#include "VgmaxColorSystem.h"
#include "VgmaxDialog.h"
#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <functional>

class QCheckBox;
class QLineEdit;
class QListWidget;
class QPushButton;
class QWidget;

namespace Manual {
class VgmaxBandPreview;
class VgmaxColorScaleDialog final : public VgmaxDialog {
public:
    explicit VgmaxColorScaleDialog(QWidget* parent = nullptr);
    ~VgmaxColorScaleDialog() override;
    // 单实例入口：重复打开只前置并保留当前色带。
    static VgmaxColorScaleDialog* ShowFor(QWidget* parent);
    void SetBand(const VgmaxBandModel& band);
    VgmaxBandModel GetBand() const { return m_band; }
    void ApplyPreset(const QString& presetId);
    QString GetPresetIdForTest() const { return m_presetId; }
    QJsonObject GetStateForTest() const;
    std::function<void(const QJsonObject&)> onApply;
private:
    void BuildUi();
    void RefreshPresetButtons();
    void RefreshStops();
    void RefreshPreview();
    void SyncEditors();
    void AddStop();
    void RemoveStop();
    void PickStopColor();
    void Apply();
    double ValueAt(int index) const;
    QString ValueText(double value) const;
    VgmaxBandPreview* m_preview = nullptr;
    QLineEdit* m_minimum = nullptr;
    QLineEdit* m_maximum = nullptr;
    QCheckBox* m_discrete = nullptr;
    QListWidget* m_stops = nullptr;
    QLineEdit* m_value = nullptr;
    QWidget* m_swatch = nullptr;
    QPushButton* m_color = nullptr;
    QPushButton* m_remove = nullptr;
    QHash<QString, QPushButton*> m_presetButtons;
    VgmaxBandModel m_band;
    QString m_presetId;
    int m_selected = 0;
    bool m_syncing = false;
};
}
