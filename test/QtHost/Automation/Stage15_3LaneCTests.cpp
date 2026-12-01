// 测试用途：Stage-15.3 Lane C 自动化：颜色体系/色标弹窗/传输预览/外观弹窗/页面构建。
#include "Stage15_3VgmaxTests.h"
#include "App/TestWindow.h"
#include "App/VgmaxWorkbenchExtensions.h"
#include "Modules/ModulePanel.h"
#include "Support/ColorLegendEditor.h"
#include "Support/PrototypePage.h"
#include "Support/TransferEditor.h"
#include "Support/VgmaxAppearanceDialog.h"
#include "Support/VgmaxBandPreview.h"
#include "Support/VgmaxColorScaleDialog.h"
#include "Support/VgmaxColorSystem.h"
#include <QCheckBox>
#include <QColorDialog>
#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QPushButton>
#include <QWidget>
#include <iostream>
#include <utility>
#include <vector>

namespace Manual {
namespace {
void Check(Stage15_3Result& result, bool condition, const QString& name)
{
    ++result.checked;
    if (!condition) ++result.failed;
    std::cout << "STAGE15_3 " << (condition ? "PASS" : "FAIL") << " "
              << name.toStdString() << '\n';
}
QWidget* FindNamed(QWidget* root, const QString& name)
{
    return root ? root->findChild<QWidget*>(name) : nullptr;
}
}

int RunStage15_3LaneCTests(TestWindow& window, const QString& workDir, Stage15_3Result& result)
{
    QDir().mkpath(workDir);
    const int before = result.failed;

    // ---- 1. 色带预设与停点模型 ----
    Check(result, VgmaxPalettePresets().size() >= 5, QStringLiteral("palette-presets-present"));
    for (const auto& id : {QStringLiteral("grayscale"), QStringLiteral("diverging"),
             QStringLiteral("iron"), QStringLiteral("coolwarm"), QStringLiteral("rainbow")})
        Check(result, FindVgmaxPalettePreset(id) != nullptr,
            QStringLiteral("palette-preset-") + id);
    if (const auto* preset = FindVgmaxPalettePreset(QStringLiteral("diverging"))) {
        VgmaxBandModel band;
        band.minimum = -2.0;
        band.maximum = 2.0;
        band.ApplyPreset(*preset);
        Check(result, band.stops.size() == preset->stops.size(),
            QStringLiteral("band-preset-stops"));
        Check(result, band.ColorAt(-2.0) == preset->stops.first()
                && band.ColorAt(2.0) == preset->stops.last(),
            QStringLiteral("band-preset-endpoints"));
    }
    {
        // 显示参数 → 预览：分段优先、范围与反转都进入预览。
        VgmaxBandPreview preview;
        ApplyDisplayParametersToPreview(preview, QJsonObject{
            {"range", QJsonArray{-1.0, 1.0}},
            {"palette", QStringLiteral("Rainbow")},
            {"segments", QJsonArray{}},
            {"isReversed", true}});
        Check(result, preview.GetMode() == VgmaxBandMode::Continuous,
            QStringLiteral("display-parameters-preview"));
        Check(result, !PresetPatch(QStringLiteral("diverging"), QStringLiteral("Wall"),
                QStringLiteral("SetDisplay"), QJsonObject{{"range", QJsonArray{0.0, 1.0}}})
                .value("segments").toArray().isEmpty(),
            QStringLiteral("preset-wall-diverging-segments"));
        Check(result, PresetPatch(QStringLiteral("diverging"), QStringLiteral("Alignment"),
                QStringLiteral("SetDeviationDisplay"), QJsonObject{})
                .value("palette").toString() == QStringLiteral("Diverging"),
            QStringLiteral("preset-alignment-diverging-palette"));
    }

    // ---- 2. 色标弹窗：非模态 + 预设停点同步 ----
    auto* scale = VgmaxColorScaleDialog::ShowFor(&window);
    Check(result, scale != nullptr, QStringLiteral("color-scale-created"));
    if (scale) {
        Check(result, !scale->isModal() && scale->windowModality() == Qt::NonModal,
            QStringLiteral("color-scale-nonmodal"));
        Check(result, scale->objectName() == QStringLiteral("vgmaxColorScaleDialog"),
            QStringLiteral("color-scale-object-name"));
        scale->ApplyPreset(QStringLiteral("diverging"));
        const auto state = scale->GetStateForTest();
        const auto* preset = FindVgmaxPalettePreset(QStringLiteral("diverging"));
        Check(result, state.value("preset").toString() == QStringLiteral("diverging"),
            QStringLiteral("color-scale-preset-id"));
        Check(result, preset && state.value("stopCount").toInt() == preset->stops.size(),
            QStringLiteral("color-scale-preset-stops"));
        Check(result, state.value("previewMode").toInt()
                == static_cast<int>(VgmaxBandMode::Continuous),
            QStringLiteral("color-scale-preview-continuous"));
        if (auto* button = scale->findChild<QPushButton*>(
                QStringLiteral("vgmax-color-scale-preset-iron"))) {
            button->click();
            QCoreApplication::processEvents();
            Check(result, scale->GetPresetIdForTest() == QStringLiteral("iron"),
                QStringLiteral("color-scale-preset-button"));
        } else {
            Check(result, false, QStringLiteral("color-scale-preset-button"));
        }
        if (auto* discrete = scale->findChild<QCheckBox*>(
                QStringLiteral("vgmax-color-scale-discrete"))) {
            discrete->setChecked(true);
            QCoreApplication::processEvents();
            Check(result, scale->GetStateForTest().value("previewMode").toInt()
                    == static_cast<int>(VgmaxBandMode::Segmented),
                QStringLiteral("color-scale-discrete-preview"));
            discrete->setChecked(false);
        } else {
            Check(result, false, QStringLiteral("color-scale-discrete-toggle"));
        }
        if (auto* color = scale->findChild<QPushButton*>(
                QStringLiteral("vgmax-color-scale-color"))) {
            color->click();
            QCoreApplication::processEvents();
            Check(result, FindNamed(&window, QStringLiteral("vgmaxColorPicker")) != nullptr,
                QStringLiteral("color-scale-picker-nonmodal"));
            if (auto* picker = FindNamed(&window, QStringLiteral("vgmaxColorPicker")))
                picker->close();
            QCoreApplication::processEvents();
        }
        scale->hide();
    }

    // ---- 3. 色标编辑窗保留既有 colorLegendParameters/applyColorLegend 契约 ----
    {
        const QJsonObject parameters{{"palette", QStringLiteral("Rainbow")},
            {"range", QJsonArray{0.0, 1.0}},
            {"constantColor", QJsonArray{0.7, 0.7, 0.7}},
            {"lowColor", QJsonArray{0.294, 0.294, 0.84}},
            {"highColor", QJsonArray{0.84, 0.294, 0.294}},
            {"belowColor", QJsonArray{0.64, 0.29, 0.78}},
            {"aboveColor", QJsonArray{0.84, 0.29, 0.65}},
            {"segments", QJsonArray{}},
            {"isReversed", false}};
        auto* legend = new ColorLegendEditor(QStringLiteral("Wall"), QStringLiteral("SetDisplay"),
            parameters, [](QJsonObject) {}, &window);
        Check(result, !legend->isModal() && legend->windowModality() == Qt::NonModal,
            QStringLiteral("color-legend-nonmodal"));
        Check(result, legend->parentWidget() == &window,
            QStringLiteral("color-legend-parent-window"));
        Check(result, legend->findChild<QWidget*>(QStringLiteral("colorLegendParameters")) != nullptr,
            QStringLiteral("color-legend-parameters-contract"));
        Check(result, legend->findChild<QWidget*>(QStringLiteral("applyColorLegend")) != nullptr,
            QStringLiteral("color-legend-apply-contract"));
        auto* preview = dynamic_cast<VgmaxBandPreview*>(
            legend->findChild<QWidget*>(QStringLiteral("colorLegendPreview")));
        Check(result, preview != nullptr && preview->GetMode() == VgmaxBandMode::Continuous,
            QStringLiteral("color-legend-preview"));
        // 预设按钮把参数补丁写回同一个编辑器（不绕过提交契约）。
        if (auto* preset = legend->findChild<QPushButton*>(
                QStringLiteral("colorLegendPreset-diverging"))) {
            preset->click();
            QCoreApplication::processEvents();
            Check(result, FindNamed(legend, QStringLiteral("colorLegendParameters")) != nullptr,
                QStringLiteral("color-legend-preset-patch"));
        } else {
            Check(result, false, QStringLiteral("color-legend-preset-button"));
        }
        delete legend;
    }

    // ---- 4. 传输函数窗口：非模态 + 二维颜色/不透明度预览条 ----
    {
        auto* view = window.GetModule(QStringLiteral("View"));
        TransferEditor editor(&window);
        Check(result, !editor.isModal() && editor.windowModality() == Qt::NonModal,
            QStringLiteral("transfer-nonmodal"));
        auto* preview = dynamic_cast<VgmaxBandPreview*>(
            editor.findChild<QWidget*>(QStringLiteral("tf-transfer-preview")));
        Check(result, preview != nullptr, QStringLiteral("transfer-preview-present"));
        editor.SetContext(view, QStringLiteral("测试输入"), QStringLiteral("主三维"),
            0.0, 1.0, QJsonObject{}, 1.0);
        Check(result, editor.GetNodes().size() >= 2,
            QStringLiteral("transfer-nodes-initialized"));
        Check(result, preview != nullptr && preview->GetMode() == VgmaxBandMode::Continuous,
            QStringLiteral("transfer-preview-continuous"));
        editor.PickColor(0);
        QCoreApplication::processEvents();
        Check(result, FindNamed(&window, QStringLiteral("vgmaxColorPicker")) != nullptr,
            QStringLiteral("transfer-picker-nonmodal"));
        Check(result, window.findChildren<QColorDialog*>().isEmpty(),
            QStringLiteral("transfer-no-native-color-dialog"));
        if (auto* picker = FindNamed(&window, QStringLiteral("vgmaxColorPicker")))
            picker->close();
        QCoreApplication::processEvents();
        editor.hide();
    }

    // ---- 5. 扩展截图状态接线 ----
    Check(result, HandleExtensionState(window, QStringLiteral("vgmax-color-scale")),
        QStringLiteral("extension-state-color-scale"));
    Check(result, HandleExtensionState(window, QStringLiteral("vgmax-appearance-part")),
        QStringLiteral("extension-state-appearance-part"));
    Check(result, !HandleExtensionState(window, QStringLiteral("stage15-unknown-state")),
        QStringLiteral("extension-state-unknown"));

    // ---- 6. 外观弹窗：零件/ROI 可调、表面只读诚实徽标 ----
    {
        const QJsonObject partNode{{"kind", QStringLiteral("part")},
            {"title", QStringLiteral("示例零件")},
            {"binding", QJsonObject{{"setHigh", QStringLiteral("1")},
                {"setLow", QStringLiteral("2")}, {"objectHigh", QStringLiteral("3")},
                {"objectLow", QStringLiteral("4")}, {"resultRevision", QStringLiteral("5")}}}};
        auto* dialog = VgmaxAppearanceDialog::ShowForNode(window, partNode,
            QStringLiteral("stage15-source"));
        Check(result, dialog != nullptr, QStringLiteral("appearance-part-created"));
        if (dialog) {
            const auto state = dialog->GetStateForTest();
            Check(result, !dialog->isModal() && dialog->windowModality() == Qt::NonModal,
                QStringLiteral("appearance-part-nonmodal"));
            Check(result, dialog->objectName() == QStringLiteral("vgmaxAppearanceDialog"),
                QStringLiteral("appearance-object-name"));
            Check(result, state.value("kind").toString() == QStringLiteral("part")
                    && !state.value("readOnly").toBool(),
                QStringLiteral("appearance-part-editable"));
            Check(result, state.value("applyEnabled").toBool(),
                QStringLiteral("appearance-part-apply-enabled"));
            Check(result, dialog->findChild<QWidget*>(
                    QStringLiteral("vgmax-appearance-color")) != nullptr
                    && dialog->findChild<QWidget*>(
                        QStringLiteral("vgmax-appearance-opacity")) != nullptr,
                QStringLiteral("appearance-part-controls"));
            if (auto* color = dialog->findChild<QPushButton*>(
                    QStringLiteral("vgmax-appearance-color"))) {
                color->click();
                QCoreApplication::processEvents();
                Check(result, FindNamed(&window, QStringLiteral("vgmaxColorPicker")) != nullptr,
                    QStringLiteral("appearance-part-picker"));
                if (auto* picker = FindNamed(&window, QStringLiteral("vgmaxColorPicker")))
                    picker->close();
                QCoreApplication::processEvents();
            }
            // ROI 分支同样提供颜色/不透明度/边界显示，并走 SetPresentation。
            const QJsonObject roiNode{{"kind", QStringLiteral("roi")},
                {"title", QStringLiteral("示例区域")},
                {"ref", QStringLiteral("stage15-roi-ref")}};
            auto* roiDialog = VgmaxAppearanceDialog::ShowForNode(window, roiNode,
                QStringLiteral("stage15-source"));
            const auto roiState = roiDialog->GetStateForTest();
            Check(result, roiState.value("kind").toString() == QStringLiteral("roi")
                    && !roiState.value("readOnly").toBool(),
                QStringLiteral("appearance-roi-editable"));
            Check(result, roiDialog->findChild<QWidget*>(
                    QStringLiteral("vgmax-appearance-boundary")) != nullptr,
                QStringLiteral("appearance-roi-boundary"));
        }
        const QJsonObject surfaceNode{{"kind", QStringLiteral("surface")},
            {"title", QStringLiteral("示例表面")}, {"ref", QStringLiteral("surface-test")},
            {"isVisible", true}};
        auto* surfaceDialog = VgmaxAppearanceDialog::ShowForNode(window, surfaceNode,
            QStringLiteral("stage15-source"));
        const auto surfaceState = surfaceDialog->GetStateForTest();
        Check(result, surfaceDialog->IsReadOnlyForTest(),
            QStringLiteral("appearance-surface-readonly"));
        Check(result, surfaceState.value("applyHidden").toBool(),
            QStringLiteral("appearance-surface-no-apply"));
        Check(result, surfaceState.value("badge").toString().contains(QStringLiteral("只读")),
            QStringLiteral("appearance-surface-badge"));
        Check(result, surfaceState.value("note").toString().contains(
                QStringLiteral("暂不支持单表面自定义着色")),
            QStringLiteral("appearance-surface-note"));
        Check(result, surfaceDialog->findChild<QWidget*>(
                QStringLiteral("vgmax-appearance-readonly-note")) != nullptr,
            QStringLiteral("appearance-surface-note-widget"));
        surfaceDialog->hide();
        Check(result, window.findChildren<QColorDialog*>().isEmpty(),
            QStringLiteral("appearance-no-native-color-dialog"));
    }

    // ---- 7. 五个页面构建完整（字段 id 契约不变） ----
    for (const auto& entry : std::vector<std::pair<QString, QString>>{
             {QStringLiteral("surface"), QStringLiteral("surface-region")},
             {QStringLiteral("part"), QStringLiteral("part-target")},
             {QStringLiteral("wall"), QStringLiteral("wall-distance")},
             {QStringLiteral("gap"), QStringLiteral("gap-ratio")},
             {QStringLiteral("alignment"), QStringLiteral("align-source")}}) {
        auto* page = window.GetPageWidgetForTest(entry.first);
        Check(result, page != nullptr, QStringLiteral("page-built-") + entry.first);
        Check(result, page && page->findChild<QWidget*>(entry.second) != nullptr,
            QStringLiteral("page-field-") + entry.first);
    }

    // 收尾：不把弹窗留给后续 Lane。
    if (auto* dialog = dynamic_cast<VgmaxAppearanceDialog*>(
            window.findChild<QWidget*>(QStringLiteral("vgmaxAppearanceDialog"))))
        dialog->hide();
    if (auto* dialog = dynamic_cast<VgmaxColorScaleDialog*>(
            window.findChild<QWidget*>(QStringLiteral("vgmaxColorScaleDialog"))))
        dialog->hide();
    Check(result, window.findChildren<QColorDialog*>().isEmpty(),
        QStringLiteral("no-native-color-dialog-anywhere"));
    return result.failed - before;
}
}
