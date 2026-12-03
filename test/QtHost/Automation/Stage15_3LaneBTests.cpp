// 测试用途：Stage-15.3 Lane B 自动化：场景设备叶、相机/灯光真实 VTK 控制与五个工作台规格页。
#include "Stage15_3VgmaxTests.h"
#include "App/TestWindow.h"
#include "App/SceneDevicePages.h"
#include "App/Pages/PageSpecBuilder.h"
#include "App/PrototypePages.h"
#include "Support/ObjectBrowser.h"
#include "Support/PrototypePage.h"
#include "Support/VgmaxColorPicker.h"
#include <QCheckBox>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <QStringList>
#include <QTest>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVector>
#include <QWidget>
#include <vtkCamera.h>
#include <vtkLight.h>
#include <vtkLightCollection.h>
#include <vtkNew.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <vector>

namespace Manual {
// TestWindow.cpp 中的统一用户编辑提交入口（textEdited + editingFinished）。
void EmitEditingFinished(QLineEdit* edit);

namespace {
void Check(Stage15_3Result& result, bool condition, const QString& name)
{
    ++result.checked;
    if (!condition) ++result.failed;
    std::cout << "STAGE15_3 " << (condition ? "PASS" : "FAIL") << " " << name.toStdString() << '\n';
}

QTreeWidget* SceneTree(QWidget* root)
{
    return root ? root->findChild<QTreeWidget*>(QStringLiteral("workbenchObjects")) : nullptr;
}

QTreeWidgetItem* FindItem(QTreeWidget* tree, const QString& id)
{
    if (!tree) return nullptr;
    for (QTreeWidgetItemIterator it(tree); *it; ++it)
        if ((*it)->data(0, Qt::UserRole).toJsonObject()["id"].toString() == id) return *it;
    return nullptr;
}

void ActivateSceneDevice(ObjectBrowser& browser, const QString& kind, const QString& id)
{
    auto* tree = SceneTree(&browser);
    QTreeWidgetItem* item = FindItem(tree, id);
    if (tree && item) {
        tree->scrollToItem(item);
        const QRect rect = tree->visualItemRect(item);
        if (rect.isValid() && !rect.isEmpty() && tree->viewport()->rect().intersects(rect)) {
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
            if (browser.GetSelectionContext().selectedIds.contains(id)) return;
        }
    }
    // 真实点击不可达（例如树被折叠/停靠隐藏）时，调用同一 ObjectBrowser 激活回调。
    if (browser.onSceneDeviceActivate) browser.onSceneDeviceActivate(kind, id);
}

std::vector<std::array<double, 3>> SceneLightPositions(vtkRenderer* renderer)
{
    std::vector<std::array<double, 3>> positions;
    auto* lights = renderer ? renderer->GetLights() : nullptr;
    if (!lights) return positions;
    lights->InitTraversal();
    while (auto* light = lights->GetNextItem()) {
        // 头灯跟随相机，不随主灯方位角移动；这里只投影暗房场景灯。
        if (light->GetLightType() != VTK_LIGHT_TYPE_SCENE_LIGHT) continue;
        double position[3] = {0.0, 0.0, 0.0};
        light->GetPosition(position);
        positions.push_back({position[0], position[1], position[2]});
    }
    return positions;
}

int CountEnabledLights(vtkRenderer* renderer)
{
    int count = 0;
    auto* lights = renderer ? renderer->GetLights() : nullptr;
    if (!lights) return count;
    lights->InitTraversal();
    while (auto* light = lights->GetNextItem())
        if (light->GetSwitch()) ++count;
    return count;
}

const ProtoField* FindSpecField(const ProtoPageSpec& spec, const QString& id)
{
    for (const auto& group : spec.groups)
        for (const auto& field : group.fields)
            if (field.id == id) return &field;
    return nullptr;
}

struct PageExpectation {
    QString id;
    QStringList fields;
    QStringList footer;
};

void CheckPageBuild(Stage15_3Result& result, const PageExpectation& expectation)
{
    auto* page = BuildPrototypePage(expectation.id, nullptr);
    Check(result, page != nullptr, QStringLiteral("spec-%1-built").arg(expectation.id));
    if (!page) return;
    bool fieldsPresent = true;
    for (const auto& fieldId : expectation.fields) {
        if (page->GetFieldConfigForTest(fieldId).isEmpty()
            || page->findChild<QWidget*>(QStringLiteral("prototypeField_") + fieldId) == nullptr) {
            fieldsPresent = false;
            std::cout << "STAGE15_3 SPEC_MISSING page=" << expectation.id.toStdString()
                      << " field=" << fieldId.toStdString() << '\n';
        }
    }
    Check(result, fieldsPresent, QStringLiteral("spec-%1-fields-complete").arg(expectation.id));
    bool footerPresent = true;
    for (const auto& buttonId : expectation.footer) {
        if (page->findChild<QPushButton*>(buttonId) == nullptr) {
            footerPresent = false;
            std::cout << "STAGE15_3 SPEC_MISSING page=" << expectation.id.toStdString()
                      << " footer=" << buttonId.toStdString() << '\n';
        }
    }
    Check(result, footerPresent, QStringLiteral("spec-%1-footer-complete").arg(expectation.id));
    delete page;
}
}

int RunStage15_3LaneBTests(TestWindow& window, const QString& workDir, Stage15_3Result& result)
{
    Q_UNUSED(workDir);
    const int before = result.failed;
    // Lane 收口要把相机位姿与默认灯光恢复原样，避免影响后续 Lane 的三维取证。
    vtkNew<vtkCamera> cameraSnapshot;
    bool hasCameraSnapshot = false;
    if (auto* initialRenderer = window.GetRenderer(QStringLiteral("primary-3d"))) {
        if (auto* initialCamera = initialRenderer->GetActiveCamera()) {
            cameraSnapshot->DeepCopy(initialCamera);
            hasCameraSnapshot = true;
        }
    }

    // ---- 1. 场景设备叶：独立 ObjectBrowser 走真实 BuildSourceRoots + 追加钩子 ----
    {
        ObjectBrowser browser;
        browser.onAppendSceneDeviceNodes = [](QJsonArray& roots, const QString& activeSourceId) {
            AppendSceneDeviceNodes(roots, activeSourceId);
        };
        const QJsonArray sources{
            QJsonObject{{"datasetId", "stage15-3-lane-b"},
                {"displayName", "阶段15.3 场景设备"},
                {"isCurrent", true},
                {"volumeRef", "stage15-3-lane-b-input"},
                {"volume", QJsonObject{{"ref", "stage15-3-lane-b-input"}}}},
        };
        const QJsonObject graph{{"sources", sources}};
        browser.SetObjects(graph, {}, {}, QStringLiteral("stage15-3-lane-b-input"), {});
        auto* tree = SceneTree(&browser);
        Check(result, tree != nullptr, QStringLiteral("scene-browser-tree"));
        auto* folder = FindItem(tree, QStringLiteral("scene-devices"));
        auto* camera = FindItem(tree, QStringLiteral("scene:camera"));
        auto* light = FindItem(tree, QStringLiteral("scene:light"));
        Check(result, folder && camera && light, QStringLiteral("scene-device-nodes-present"));
        if (folder && camera && light) {
            const auto folderNode = folder->data(0, Qt::UserRole).toJsonObject();
            const auto cameraNode = camera->data(0, Qt::UserRole).toJsonObject();
            const auto lightNode = light->data(0, Qt::UserRole).toJsonObject();
            Check(result, folderNode["kind"].toString() == QStringLiteral("folder")
                    && folderNode["title"].toString() == QStringLiteral("场景")
                    && folder->childCount() == 2
                    && folder->parent()
                    && folder->parent()->data(0, Qt::UserRole).toJsonObject()
                           ["sourceDatasetId"].toString() == QStringLiteral("stage15-3-lane-b"),
                QStringLiteral("scene-folder-under-active-source"));
            Check(result, cameraNode["kind"].toString() == QStringLiteral("camera")
                    && cameraNode["title"].toString() == QStringLiteral("相机")
                    && cameraNode["subtitle"].toString().contains(QStringLiteral("主三维投影")),
                QStringLiteral("scene-camera-node-fields"));
            Check(result, lightNode["kind"].toString() == QStringLiteral("light")
                    && lightNode["title"].toString() == QStringLiteral("灯光")
                    && lightNode["subtitle"].toString().contains(QStringLiteral("暗房")),
                QStringLiteral("scene-light-node-fields"));
        }
        browser.SetObjects(graph, {}, {}, QStringLiteral("stage15-3-lane-b-input"), {});
        int folderCount = 0;
        if (tree)
            for (QTreeWidgetItemIterator it(tree); *it; ++it)
                if ((*it)->data(0, Qt::UserRole).toJsonObject()["id"].toString()
                    == QStringLiteral("scene-devices")) ++folderCount;
        Check(result, folderCount == 1, QStringLiteral("scene-device-nodes-idempotent"));
    }
    // 活动源选择：只挂到活动数据集根；空根不伪造场景设备。
    {
        QJsonArray roots{
            QJsonObject{{"id", "source:a"}, {"kind", "root"}, {"sourceDatasetId", "a"},
                {"children", QJsonArray{}}},
            QJsonObject{{"id", "source:b"}, {"kind", "root"}, {"sourceDatasetId", "b"},
                {"children", QJsonArray{}}},
        };
        AppendSceneDeviceNodes(roots, QStringLiteral("b"));
        Check(result, roots.at(0).toObject()["children"].toArray().isEmpty()
                && roots.at(1).toObject()["children"].toArray().size() == 1,
            QStringLiteral("scene-nodes-active-source-only"));
        QJsonArray empty{QJsonObject{{"id", "scene:empty"}, {"kind", "empty"},
            {"children", QJsonArray{}}}};
        AppendSceneDeviceNodes(empty, {});
        Check(result, empty.at(0).toObject()["children"].toArray().isEmpty(),
            QStringLiteral("scene-nodes-skip-empty-root"));
    }
    // 实际窗口的 ObjectBrowser 钩子必须已接线。
    auto* live = window.GetObjectBrowser();
    Check(result, live && live->onAppendSceneDeviceNodes && live->onSceneDeviceActivate,
        QStringLiteral("scene-device-hooks-wired"));
    if (live && live->onAppendSceneDeviceNodes) {
        QJsonArray liveRoots{QJsonObject{{"id", "source:live"}, {"kind", "root"},
            {"sourceDatasetId", "live"}, {"children", QJsonArray{}}}};
        live->onAppendSceneDeviceNodes(liveRoots, QStringLiteral("live"));
        Check(result, liveRoots.at(0).toObject()["children"].toArray().size() == 1,
            QStringLiteral("live-scene-device-hook"));
    }

    // ---- 2. 相机辅助页：激活、投影、标准视角、焦点与复位 ----
    // ActivePage 是 TestWindow 私有入口；用公开的页控件可见性与 ActivePanel 记录切换前模块页。
    window.HideAuxiliaryPage();
    QString modulePageBefore;
    for (const auto& pageId : GetPrototypePageIds()) {
        auto* page = window.GetPageWidgetForTest(pageId);
        if (page && page->isVisible()) {
            modulePageBefore = pageId;
            break;
        }
    }
    auto* panelBefore = window.ActivePanel();
    if (live) ActivateSceneDevice(*live, QStringLiteral("camera"), QStringLiteral("scene:camera"));
    auto* cameraDialog = window.findChild<QWidget*>(QStringLiteral("vgmaxSceneCameraDialog"));
    Check(result, cameraDialog && cameraDialog->isVisible(),
        QStringLiteral("scene-camera-opens-dialog"));
    Check(result, !window.IsAuxiliaryPageVisible(), QStringLiteral("scene-camera-no-aux-page"));
    Check(result, window.ActivePanel() == panelBefore,
        QStringLiteral("scene-device-keeps-module-tab"));
    auto* cameraPage = window.findChild<QWidget*>(QStringLiteral("vgmaxCameraAuxPage"));
    Check(result, cameraPage && cameraPage->isVisible(), QStringLiteral("camera-dialog-content-visible"));

    auto* renderer = window.GetRenderer(QStringLiteral("primary-3d"));
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    Check(result, camera != nullptr, QStringLiteral("primary-3d-camera"));
    auto* perspective = cameraPage
        ? cameraPage->findChild<QPushButton*>(QStringLiteral("vgmax-camera-projection-perspective"))
        : nullptr;
    auto* ortho = cameraPage
        ? cameraPage->findChild<QPushButton*>(QStringLiteral("vgmax-camera-projection-ortho"))
        : nullptr;
    Check(result, perspective && ortho, QStringLiteral("camera-projection-buttons"));
    if (camera && ortho && perspective) {
        ortho->click();
        Check(result, camera->GetParallelProjection() != 0,
            QStringLiteral("camera-ortho-applied"));
        perspective->click();
        Check(result, camera->GetParallelProjection() == 0,
            QStringLiteral("camera-perspective-applied"));
    }
    auto* front = cameraPage
        ? cameraPage->findChild<QPushButton*>(QStringLiteral("vgmax-camera-view-front")) : nullptr;
    Check(result, front != nullptr, QStringLiteral("camera-standard-view-buttons"));
    if (camera && front) {
        double beforePosition[3] = {0.0, 0.0, 0.0};
        camera->GetPosition(beforePosition);
        front->click();
        double afterPosition[3] = {0.0, 0.0, 0.0};
        camera->GetPosition(afterPosition);
        const double moved = std::sqrt(std::pow(afterPosition[0] - beforePosition[0], 2)
            + std::pow(afterPosition[1] - beforePosition[1], 2)
            + std::pow(afterPosition[2] - beforePosition[2], 2));
        Check(result, moved > 1e-6, QStringLiteral("camera-standard-view-moves-camera"));
    }
    auto* focusX = cameraPage
        ? cameraPage->findChild<QLineEdit*>(QStringLiteral("vgmax-camera-focus-x")) : nullptr;
    Check(result, focusX != nullptr, QStringLiteral("camera-focus-input"));
    if (camera && focusX) {
        focusX->setText(QStringLiteral("12.5"));
        EmitEditingFinished(focusX);
        double focus[3] = {0.0, 0.0, 0.0};
        camera->GetFocalPoint(focus);
        Check(result, std::abs(focus[0] - 12.5) < 1e-6,
            QStringLiteral("camera-focus-applied"));
    }
    auto* reset = cameraPage
        ? cameraPage->findChild<QPushButton*>(QStringLiteral("vgmax-camera-reset")) : nullptr;
    Check(result, reset != nullptr, QStringLiteral("camera-reset-button"));
    if (camera && reset) {
        reset->click();
        double focus[3] = {0.0, 0.0, 0.0};
        camera->GetFocalPoint(focus);
        Check(result, std::isfinite(focus[0]) && std::isfinite(focus[1])
                && std::isfinite(focus[2]), QStringLiteral("camera-reset-finite"));
    }

    // ---- 3. 灯光弹窗：四灯灯组、开关、方位角与取色器 ----
    if (cameraDialog) cameraDialog->hide();
    if (live) ActivateSceneDevice(*live, QStringLiteral("light"), QStringLiteral("scene:light"));
    auto* lightDialog = window.findChild<QWidget*>(QStringLiteral("vgmaxSceneLightingDialog"));
    Check(result, lightDialog && lightDialog->isVisible(),
        QStringLiteral("scene-light-opens-dialog"));
    Check(result, !window.IsAuxiliaryPageVisible(), QStringLiteral("scene-light-no-aux-page"));
    auto* lightPage = window.findChild<QWidget*>(QStringLiteral("vgmaxLightAuxPage"));
    Check(result, lightPage && lightPage->isVisible(), QStringLiteral("light-dialog-content-visible"));
    auto* keyToggle = lightPage
        ? lightPage->findChild<QCheckBox*>(QStringLiteral("vgmax-light-key-enabled")) : nullptr;
    Check(result, keyToggle != nullptr, QStringLiteral("light-key-toggle"));
    if (renderer && keyToggle) {
        if (!keyToggle->isChecked()) keyToggle->setChecked(true);
        const int enabledBefore = CountEnabledLights(renderer);
        Check(result, enabledBefore >= 1, QStringLiteral("light-rig-attached"));
        keyToggle->setChecked(false);
        Check(result, CountEnabledLights(renderer) == enabledBefore - 1,
            QStringLiteral("light-key-disables-vtk-light"));
        keyToggle->setChecked(true);
        Check(result, CountEnabledLights(renderer) == enabledBefore,
            QStringLiteral("light-key-enables-vtk-light"));
    }
    auto* azimuth = lightPage
        ? lightPage->findChild<QSlider*>(QStringLiteral("vgmax-light-azimuth-slider")) : nullptr;
    Check(result, azimuth != nullptr, QStringLiteral("light-azimuth-slider"));
    if (renderer && azimuth) {
        const auto positionsBefore = SceneLightPositions(renderer);
        azimuth->setValue(azimuth->value() >= 300 ? 30 : 300);
        const auto positionsAfter = SceneLightPositions(renderer);
        Check(result, positionsBefore.size() >= 3, QStringLiteral("light-scene-lights-present"));
        bool moved = positionsBefore.size() == positionsAfter.size()
            && positionsBefore.size() >= 3;
        for (std::size_t index = 0; index < positionsBefore.size() && moved; ++index) {
            const bool lightMoved =
                std::abs(positionsBefore[index][0] - positionsAfter[index][0]) > 1e-6
                || std::abs(positionsBefore[index][1] - positionsAfter[index][1]) > 1e-6
                || std::abs(positionsBefore[index][2] - positionsAfter[index][2]) > 1e-6;
            moved = moved && lightMoved;
        }
        Check(result, moved, QStringLiteral("light-azimuth-moves-key-light"));
    }
    auto* keyColor = lightPage
        ? lightPage->findChild<QPushButton*>(QStringLiteral("vgmax-light-key-color")) : nullptr;
    Check(result, keyColor != nullptr, QStringLiteral("light-color-button"));
    if (keyColor) {
        keyColor->click();
        QWidget* pickerWidget = nullptr;
        for (auto* widget : window.findChildren<QWidget*>(QStringLiteral("vgmaxColorPicker")))
            if (widget->isVisible()) pickerWidget = widget;
        auto* picker = dynamic_cast<VgmaxColorPicker*>(pickerWidget);
        Check(result, picker && picker->isVisible(), QStringLiteral("light-color-picker-opened"));
        if (picker) {
            picker->SetColor(QColor(255, 0, 0));
            if (auto* accept = picker->findChild<QPushButton*>(QStringLiteral("vgmax-color-accept")))
                accept->click();
            bool redApplied = false;
            auto* lights = renderer ? renderer->GetLights() : nullptr;
            if (lights) {
                lights->InitTraversal();
                while (auto* light = lights->GetNextItem()) {
                    const double* color = light->GetDiffuseColor();
                    if (light->GetSwitch() && color && color[0] > 0.95
                        && color[1] < 0.05 && color[2] < 0.05) redApplied = true;
                }
            }
            Check(result, redApplied, QStringLiteral("light-color-applied-to-vtk"));
            if (pickerWidget->isVisible()) pickerWidget->hide();
        }
    }
    auto* lightBack = lightPage
        ? lightPage->findChild<QPushButton*>(QStringLiteral("vgmax-light-back")) : nullptr;
    Check(result, lightBack != nullptr, QStringLiteral("light-back-button"));
    if (lightBack) {
        lightBack->click();
        Check(result, !lightDialog || !lightDialog->isVisible(),
            QStringLiteral("light-back-closes-dialog"));
        Check(result, !window.IsAuxiliaryPageVisible(), QStringLiteral("light-back-no-aux-page"));
        if (!modulePageBefore.isEmpty()) {
            auto* modulePage = window.GetPageWidgetForTest(modulePageBefore);
            Check(result, modulePage && modulePage->isVisible(),
                QStringLiteral("scene-device-module-page-restored"));
        }
    }

    // ---- 4. 截图扩展状态：相机/灯光弹窗与五个工作台页 ----
    Check(result, window.ApplyState(QStringLiteral("vgmax-scene-camera")),
        QStringLiteral("state-scene-camera-handled"));
    Check(result, cameraDialog && cameraDialog->isVisible(),
        QStringLiteral("state-scene-camera-shows-dialog"));
    Check(result, window.ApplyState(QStringLiteral("vgmax-scene-light")),
        QStringLiteral("state-scene-light-handled"));
    Check(result, lightDialog && lightDialog->isVisible(),
        QStringLiteral("state-scene-light-shows-dialog"));
    for (const auto& pageId : {QStringLiteral("display"), QStringLiteral("pose"),
             QStringLiteral("artifact"), QStringLiteral("crop"), QStringLiteral("results")}) {
        Check(result, window.ApplyState(QStringLiteral("vgmax-") + pageId),
            QStringLiteral("state-%1-handled").arg(pageId));
        auto* page = window.GetPageWidgetForTest(pageId);
        Check(result, !window.IsAuxiliaryPageVisible() && page
                && page->GetPageId() == pageId && page->isVisible(),
            QStringLiteral("state-%1-shows-page").arg(pageId));
    }

    // ---- 5. 五个规格页构建完整，既有字段/绑定/页脚保持 ----
    const QVector<PageExpectation> expectations{
        {QStringLiteral("display"),
            {QStringLiteral("show-3d"), QStringLiteral("display-mode"),
                QStringLiteral("display-quality-label"), QStringLiteral("display-quality"),
                QStringLiteral("display-volume-quality-label"), QStringLiteral("display-volume-quality"),
                QStringLiteral("display-opacity-label"), QStringLiteral("display-opacity"),
                QStringLiteral("display-planes"),
                QStringLiteral("display-axes"), QStringLiteral("display-fit"),
                QStringLiteral("display-slices"), QStringLiteral("display-slice-axes"),
                QStringLiteral("display-gray-slices"), QStringLiteral("display-ww"),
                QStringLiteral("display-wc"), QStringLiteral("display-auto-window"),
                QStringLiteral("display-iso-label"), QStringLiteral("display-iso"),
                QStringLiteral("display-auto-iso"), QStringLiteral("layer-gray"),
                QStringLiteral("layer-surface-slice"), QStringLiteral("layer-content"),
                QStringLiteral("layer-surface-3d"), QStringLiteral("display-slice-x"),
                QStringLiteral("display-slice-y"), QStringLiteral("display-slice-z"),
                QStringLiteral("display-crosshair"), QStringLiteral("display-reset")},
            {}},
        {QStringLiteral("pose"),
            {QStringLiteral("pose-mode"), QStringLiteral("pose-axis-title"),
                QStringLiteral("pose-axis"), QStringLiteral("pose-translate-title"),
                QStringLiteral("pose-translation"), QStringLiteral("pose-rotate-title"),
                QStringLiteral("pose-scalar"), QStringLiteral("pose-center"),
                QStringLiteral("pose-target-label"), QStringLiteral("pose-target-matrix"),
                QStringLiteral("pose-delta-label"), QStringLiteral("pose-delta-matrix")},
            {QStringLiteral("pose-begin"), QStringLiteral("pose-confirm"),
                QStringLiteral("pose-cancel"), QStringLiteral("pose-undo")}},
        {QStringLiteral("artifact"),
            {QStringLiteral("artifact-candidates"), QStringLiteral("artifact-source-label"),
                QStringLiteral("artifact-source"), QStringLiteral("artifact-methods"),
                QStringLiteral("artifact-processing"), QStringLiteral("artifact-protection"),
                QStringLiteral("artifact-quality"), QStringLiteral("artifact-axis-title"),
                QStringLiteral("artifact-axis"), QStringLiteral("artifact-index"),
                QStringLiteral("artifact-index-v"), QStringLiteral("artifact-iterations"),
                QStringLiteral("artifact-diffusion-threshold"), QStringLiteral("artifact-factor"),
                QStringLiteral("artifact-slab")},
            {QStringLiteral("artifact-generate"), QStringLiteral("artifact-publish"),
                QStringLiteral("artifact-discard")}},
        {QStringLiteral("crop"),
            {QStringLiteral("crop-input"), QStringLiteral("crop-restore-volume"),
                QStringLiteral("crop-keep"), QStringLiteral("crop-shape"),
                QStringLiteral("crop-grid"), QStringLiteral("crop-size"),
                QStringLiteral("crop-angles"), QStringLiteral("crop-center"),
                QStringLiteral("crop-normal"), QStringLiteral("crop-radius"),
                QStringLiteral("crop-height"), QStringLiteral("crop-rotation"),
                QStringLiteral("crop-axis"), QStringLiteral("crop-region")},
            {QStringLiteral("crop-confirm"), QStringLiteral("crop-cancel"),
                QStringLiteral("crop-save-roi")}},
        {QStringLiteral("results"),
            {QStringLiteral("right-show-results"), QStringLiteral("report-include-results"),
                QStringLiteral("report-include-parameters"), QStringLiteral("report-include-view"),
                QStringLiteral("report-format"), QStringLiteral("report-name"),
                QStringLiteral("report-export")},
            {}},
    };
    for (const auto& expectation : expectations) CheckPageBuild(result, expectation);

    // 关键绑定/同步源保持：只抽样固定契约，避免页升级误删接线。
    const auto displaySpec = BuildDisplayPageSpec();
    const auto* displayMode = FindSpecField(displaySpec, QStringLiteral("display-mode"));
    const auto* displayOpacity = FindSpecField(displaySpec, QStringLiteral("display-opacity"));
    const auto* displayIso = FindSpecField(displaySpec, QStringLiteral("display-iso"));
    Check(result, displayMode && displayMode->bindAction == QStringLiteral("Set")
            && displayMode->bindPath == QStringLiteral("mode")
            && displayMode->bindKind == QStringLiteral("viewMode")
            && displayMode->syncSource == QStringLiteral("view:primary-3d:viewMode"),
        QStringLiteral("spec-display-bindings"));
    Check(result, displayOpacity && displayOpacity->bindKind == QStringLiteral("viewOpacity")
            && displayOpacity->syncSource == QStringLiteral("view:current:material.opacity")
            && displayIso && displayIso->bindKind == QStringLiteral("viewIso")
            && displayIso->syncSource == QStringLiteral("applied:iso"),
        QStringLiteral("spec-display-sync-sources"));
    const auto poseSpec = BuildPosePageSpec();
    const auto* poseScalar = FindSpecField(poseSpec, QStringLiteral("pose-scalar"));
    Check(result, poseScalar && poseScalar->bindAction == QStringLiteral("Rotate")
            && poseScalar->bindPath == QStringLiteral("angleDeg")
            && poseScalar->bindKind == QStringLiteral("poseScalar"),
        QStringLiteral("spec-pose-bindings"));
    const auto artifactSpec = BuildArtifactPageSpec();
    const auto* artifactAxis = FindSpecField(artifactSpec, QStringLiteral("artifact-axis"));
    Check(result, artifactAxis && artifactAxis->bindAction == QStringLiteral("Ring|Combined")
            && artifactAxis->bindPath == QStringLiteral("ring.axis")
            && artifactAxis->bindKind == QStringLiteral("integer"),
        QStringLiteral("spec-artifact-bindings"));
    const auto cropSpec = BuildCropPageSpec();
    const auto* cropKeep = FindSpecField(cropSpec, QStringLiteral("crop-keep"));
    const auto* cropRegion = FindSpecField(cropSpec, QStringLiteral("crop-region"));
    Check(result, cropKeep && cropKeep->bindAction == QStringLiteral("Start|AppendExact")
            && cropKeep->bindPath == QStringLiteral("removalMode")
            && cropRegion && cropRegion->bindAction == QStringLiteral("BuildResult")
            && cropRegion->bindPath == QStringLiteral("inputRoi"),
        QStringLiteral("spec-crop-bindings"));
    const auto resultsSpec = BuildResultsPageSpec();
    const auto* reportExport = FindSpecField(resultsSpec, QStringLiteral("report-export"));
    Check(result, reportExport && reportExport->bindKind == QStringLiteral("hostReport"),
        QStringLiteral("spec-results-bindings"));

    // 收口：恢复默认灯光/相机位姿与显示页，后续 Lane 从与 Lane A 相同的初始状态继续。
    DetachSceneDeviceLights(window);
    if (hasCameraSnapshot) {
        if (auto* renderer3d = window.GetRenderer(QStringLiteral("primary-3d"))) {
            if (auto* camera3d = renderer3d->GetActiveCamera()) camera3d->DeepCopy(cameraSnapshot);
            if (auto* renderWindow3d = window.GetRenderWindow(QStringLiteral("primary-3d")))
                renderWindow3d->Render();
        }
    }
    window.ShowPage(QStringLiteral("display"));
    return result.failed - before;
}
}
