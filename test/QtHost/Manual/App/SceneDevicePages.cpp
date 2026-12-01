// 测试用途：Stage-15.3 Lane B：场景树设备叶与相机/灯光右侧辅助属性页。
#include "SceneDevicePages.h"
#include "TestWindow.h"
#include "VgmaxWorkbenchExtensions.h"
#include "Support/CameraLightController.h"
#include "Support/ObjectBrowser.h"
#include "Support/ThemeTokens.h"
#include "Support/VgmaxColorPicker.h"
#include "Support/VgmaxDialog.h"
#include <QButtonGroup>
#include <QCheckBox>
#include <QFrame>
#include <QGridLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSlider>
#include <QVBoxLayout>
#include <QWidget>
#include <vtkCamera.h>
#include <vtkRenderer.h>
#include <cmath>
#include <functional>
#include <memory>
#include <utility>

namespace Manual {
namespace {
QString Hex(const QColor& color)
{
    return VgmaxDialog::AuditColor(color).name(QColor::HexRgb);
}

QString AuxPageStyleSheet(const QString& objectName)
{
    const auto& tokens = IndustrialDarkTokens();
    return VgmaxDialog::DialogStyleSheet()
        + QStringLiteral("QWidget#%1{background:%2;}")
              .arg(objectName, Hex(tokens.surface))
        + QStringLiteral("QLabel[auxStatus=\"true\"]{color:%1;}")
              .arg(Hex(tokens.muted));
}

QLabel* AddSectionTitle(QVBoxLayout* body, QWidget* parent, const QString& text)
{
    auto* label = new QLabel(text, parent);
    label->setProperty("vgmaxSectionTitle", true);
    body->addWidget(label, 0);
    return label;
}

QWidget* AddCard(QVBoxLayout* body, QWidget* parent, const QString& objectName)
{
    auto* card = new QWidget(parent);
    card->setObjectName(objectName);
    card->setProperty("vgmaxCard", true);
    card->setAttribute(Qt::WA_StyledBackground, true);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);
    body->addWidget(card, 0);
    return card;
}

QPushButton* AddModeButton(QWidget* parent, const QString& text, const QString& objectName)
{
    auto* button = new QPushButton(text, parent);
    button->setObjectName(objectName);
    button->setCheckable(true);
    button->setProperty("uiMode", true);
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

struct ColorRowRefs {
    QPointer<QLabel> swatch;
    QPointer<QLabel> hex;
    QPointer<QPushButton> button;
};

void ApplyColorButton(const ColorRowRefs& row, const QColor& color)
{
    const auto& tokens = IndustrialDarkTokens();
    const auto audit = VgmaxDialog::AuditColor(color);
    const auto hexText = audit.name(QColor::HexRgb).toUpper();
    // 与 S20 一致：独立小色块 + 暗底等宽读数，按钮只负责“选择…”，不再整行涂色。
    if (row.swatch) {
        row.swatch->setStyleSheet(QStringLiteral(
            "QLabel{background:%1;border:1px solid %2;border-radius:2px;}")
            .arg(hexText, Hex(tokens.divider)));
        row.swatch->setToolTip(hexText);
    }
    if (row.hex) row.hex->setText(hexText);
}

class SceneAuxPage final : public QWidget {
public:
    explicit SceneAuxPage(QWidget* parent = nullptr) : QWidget(parent) {}
    std::function<void()> onShown;

protected:
    void showEvent(QShowEvent* event) override
    {
        QWidget::showEvent(event);
        if (onShown) onShown();
    }
};

struct CameraPageRefs {
    QPushButton* perspective = nullptr;
    QPushButton* ortho = nullptr;
    QLineEdit* focus[3] = {nullptr, nullptr, nullptr};
    QLabel* status = nullptr;
};

struct LightPageRefs {
    QCheckBox* enabled[4] = {nullptr, nullptr, nullptr, nullptr};
    QSlider* azimuth = nullptr;
    QSlider* elevation = nullptr;
    QLabel* azimuthValue = nullptr;
    QLabel* elevationValue = nullptr;
    ColorRowRefs ambientColor;
    ColorRowRefs colors[4];
    QLabel* status = nullptr;
};

struct SceneDeviceState {
    CameraLightController controller;
    CameraPageRefs camera;
    LightPageRefs light;
};

QHash<TestWindow*, std::weak_ptr<SceneDeviceState>>& SceneDeviceStates()
{
    static QHash<TestWindow*, std::weak_ptr<SceneDeviceState>> states;
    return states;
}

void SyncCameraPage(TestWindow& window, SceneDeviceState& state)
{
    state.controller.SetRenderer(window.GetRenderer(QStringLiteral("primary-3d")));
    auto* renderer = state.controller.Renderer();
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    const bool parallel = camera && camera->GetParallelProjection() != 0;
    if (state.camera.perspective) {
        QSignalBlocker blocker(state.camera.perspective);
        state.camera.perspective->setChecked(!parallel);
    }
    if (state.camera.ortho) {
        QSignalBlocker blocker(state.camera.ortho);
        state.camera.ortho->setChecked(parallel);
    }
    double focus[3] = {0.0, 0.0, 0.0};
    if (camera) camera->GetFocalPoint(focus);
    for (int axis = 0; axis < 3; ++axis) {
        if (!state.camera.focus[axis]) continue;
        QSignalBlocker blocker(state.camera.focus[axis]);
        state.camera.focus[axis]->setText(QString::number(focus[axis], 'f', 3));
    }
    if (state.camera.status) {
        state.camera.status->setText(camera
            ? QStringLiteral("投影：%1　焦点：%2, %3, %4")
                  .arg(parallel ? QStringLiteral("平行正交") : QStringLiteral("透视"))
                  .arg(focus[0], 0, 'f', 2)
                  .arg(focus[1], 0, 'f', 2)
                  .arg(focus[2], 0, 'f', 2)
            : QStringLiteral("当前没有可用的三维视图。"));
    }
}

void ApplyCameraFocus(TestWindow& window, SceneDeviceState& state)
{
    double values[3] = {0.0, 0.0, 0.0};
    bool valid = true;
    for (int axis = 0; axis < 3; ++axis) {
        if (!state.camera.focus[axis]) {
            valid = false;
            break;
        }
        bool ok = false;
        values[axis] = QLocale::c().toDouble(state.camera.focus[axis]->text().trimmed(), &ok);
        if (!ok || !std::isfinite(values[axis])) {
            valid = false;
            break;
        }
    }
    if (!valid) {
        SyncCameraPage(window, state);
        return;
    }
    state.controller.SetFocalPoint(values[0], values[1], values[2]);
    SyncCameraPage(window, state);
}

void SyncLightPage(TestWindow& window, SceneDeviceState& state)
{
    state.controller.SetRenderer(window.GetRenderer(QStringLiteral("primary-3d")));
    state.controller.EnsureLights();
    for (int role = 0; role < CameraLightController::LightRoleCount; ++role) {
        if (!state.light.enabled[role]) continue;
        QSignalBlocker blocker(state.light.enabled[role]);
        state.light.enabled[role]->setChecked(state.controller.IsLightEnabled(role));
    }
    if (state.light.azimuth) {
        QSignalBlocker blocker(state.light.azimuth);
        state.light.azimuth->setValue(qRound(state.controller.KeyAzimuth()));
    }
    if (state.light.elevation) {
        QSignalBlocker blocker(state.light.elevation);
        state.light.elevation->setValue(qRound(state.controller.KeyElevation()));
    }
    if (state.light.azimuthValue)
        state.light.azimuthValue->setText(QStringLiteral("%1°").arg(qRound(state.controller.KeyAzimuth())));
    if (state.light.elevationValue)
        state.light.elevationValue->setText(QStringLiteral("%1°").arg(qRound(state.controller.KeyElevation())));
    ApplyColorButton(state.light.ambientColor, state.controller.AmbientColor());
    for (int role = 0; role < CameraLightController::LightRoleCount; ++role)
        ApplyColorButton(state.light.colors[role], state.controller.LightColor(role));
    if (state.light.status) {
        state.light.status->setText(state.controller.Renderer()
            ? QStringLiteral("四灯暗房灯组已接入主三维视图；色块可打开取色器。")
            : QStringLiteral("当前没有可用的三维视图。"));
    }
}

void UpdateLightDirection(SceneDeviceState& state)
{
    if (!state.light.azimuth || !state.light.elevation) return;
    state.controller.SetKeyDirection(state.light.azimuth->value(), state.light.elevation->value());
    if (state.light.azimuthValue)
        state.light.azimuthValue->setText(QStringLiteral("%1°").arg(state.light.azimuth->value()));
    if (state.light.elevationValue)
        state.light.elevationValue->setText(QStringLiteral("%1°").arg(state.light.elevation->value()));
}

QWidget* BuildCameraPage(TestWindow& window, const std::shared_ptr<SceneDeviceState>& state)
{
    auto* page = new SceneAuxPage;
    page->setObjectName(QStringLiteral("vgmaxCameraAuxPage"));
    page->setAttribute(Qt::WA_StyledBackground, true);
    page->setStyleSheet(AuxPageStyleSheet(QStringLiteral("vgmaxCameraAuxPage")));
    auto* root = new QVBoxLayout(page);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto* back = new QPushButton(QStringLiteral("← 返回模块页"), page);
    back->setObjectName(QStringLiteral("vgmax-camera-back"));
    back->setProperty("uiCompact", true);
    back->setCursor(Qt::PointingHandCursor);
    root->addWidget(back, 0, Qt::AlignLeft);
    QObject::connect(back, &QPushButton::clicked, page, [&window] { window.HideAuxiliaryPage(); });

    auto* title = new QLabel(QStringLiteral("相机"), page);
    title->setObjectName(QStringLiteral("vgmax-camera-title"));
    title->setProperty("vgmaxSectionTitle", true);
    root->addWidget(title);

    auto* scroll = new QScrollArea(page);
    scroll->setObjectName(QStringLiteral("vgmax-camera-scroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* bodyWidget = new QWidget;
    bodyWidget->setObjectName(QStringLiteral("vgmax-camera-body"));
    bodyWidget->setMinimumWidth(0);
    bodyWidget->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* body = new QVBoxLayout(bodyWidget);
    body->setContentsMargins(0, 0, 4, 0);
    body->setSpacing(10);
    scroll->setWidget(bodyWidget);
    root->addWidget(scroll, 1);

    AddSectionTitle(body, bodyWidget, QStringLiteral("投影"));
    auto* projectionCard = AddCard(body, bodyWidget, QStringLiteral("vgmax-camera-card-projection"));
    auto* projectionRow = new QWidget(projectionCard);
    auto* projectionLine = new QHBoxLayout(projectionRow);
    projectionLine->setContentsMargins(0, 0, 0, 0);
    projectionLine->setSpacing(6);
    auto* perspective = AddModeButton(projectionRow, QStringLiteral("透视投影"),
        QStringLiteral("vgmax-camera-projection-perspective"));
    auto* ortho = AddModeButton(projectionRow, QStringLiteral("平行正交"),
        QStringLiteral("vgmax-camera-projection-ortho"));
    for (auto* button : {perspective, ortho}) {
        button->setMinimumWidth(0);
        button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }
    auto* projectionGroup = new QButtonGroup(page);
    projectionGroup->setExclusive(true);
    projectionGroup->addButton(perspective);
    projectionGroup->addButton(ortho);
    projectionLine->addWidget(perspective, 1);
    projectionLine->addWidget(ortho, 1);
    projectionCard->layout()->addWidget(projectionRow);
    state->camera.perspective = perspective;
    state->camera.ortho = ortho;
    QObject::connect(perspective, &QPushButton::clicked, page, [state, &window] {
        state->controller.SetParallelProjection(false);
        SyncCameraPage(window, *state);
    });
    QObject::connect(ortho, &QPushButton::clicked, page, [state, &window] {
        state->controller.SetParallelProjection(true);
        SyncCameraPage(window, *state);
    });

    AddSectionTitle(body, bodyWidget, QStringLiteral("标准视角"));
    auto* viewCard = AddCard(body, bodyWidget, QStringLiteral("vgmax-camera-card-views"));
    auto* viewHolder = new QWidget(viewCard);
    viewHolder->setMinimumWidth(0);
    viewHolder->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    // 340px 视口内 4 列长按钮的紧凑留白；min-width:0 允许按钮随列宽收缩不被右裁。
    viewHolder->setStyleSheet(QStringLiteral("QPushButton{padding:4px 2px;min-width:0px;}"));
    auto* viewGrid = new QGridLayout(viewHolder);
    viewGrid->setContentsMargins(0, 0, 0, 0);
    viewGrid->setSpacing(6);
    for (int column = 0; column < 4; ++column) viewGrid->setColumnStretch(column, 1);
    struct StandardViewEntry {
        const char* label;
        const char* objectName;
        CameraLightController::StandardView view;
    };
    const StandardViewEntry views[] = {
        {"前", "vgmax-camera-view-front", CameraLightController::ViewFront},
        {"后", "vgmax-camera-view-back", CameraLightController::ViewBack},
        {"左", "vgmax-camera-view-left", CameraLightController::ViewLeft},
        {"右", "vgmax-camera-view-right", CameraLightController::ViewRight},
        {"上", "vgmax-camera-view-top", CameraLightController::ViewTop},
        {"下", "vgmax-camera-view-bottom", CameraLightController::ViewBottom},
        {"等轴测", "vgmax-camera-view-iso", CameraLightController::ViewIsometric},
    };
    for (int index = 0; index < static_cast<int>(sizeof(views) / sizeof(views[0])); ++index) {
        auto* button = new QPushButton(QString::fromUtf8(views[index].label), viewHolder);
        button->setObjectName(QString::fromLatin1(views[index].objectName));
        button->setProperty("uiCompact", true);
        button->setCursor(Qt::PointingHandCursor);
        button->setMinimumWidth(0);
        button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        viewGrid->addWidget(button, index / 4, index % 4);
        QObject::connect(button, &QPushButton::clicked, page,
            [state, &window, view = views[index].view] {
                state->controller.ApplyStandardView(view);
                SyncCameraPage(window, *state);
            });
    }
    viewCard->layout()->addWidget(viewHolder);

    AddSectionTitle(body, bodyWidget, QStringLiteral("焦点"));
    auto* focusCard = AddCard(body, bodyWidget, QStringLiteral("vgmax-camera-card-focus"));
    auto* focusRow = new QWidget(focusCard);
    auto* focusLine = new QHBoxLayout(focusRow);
    focusLine->setContentsMargins(0, 0, 0, 0);
    focusLine->setSpacing(6);
    const QString axes = QStringLiteral("XYZ");
    for (int axis = 0; axis < 3; ++axis) {
        auto* label = new QLabel(QString(axes.at(axis)), focusRow);
        label->setStyleSheet(QStringLiteral("color:%1;").arg(Hex(IndustrialDarkTokens().muted)));
        auto* edit = new QLineEdit(focusRow);
        edit->setObjectName(QStringLiteral("vgmax-camera-focus-")
            + QString(axes.at(axis)).toLower());
        edit->setMinimumWidth(0);
        edit->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        focusLine->addWidget(label, 0);
        focusLine->addWidget(edit, 1);
        state->camera.focus[axis] = edit;
        QObject::connect(edit, &QLineEdit::editingFinished, page, [state, &window] {
            ApplyCameraFocus(window, *state);
        });
    }
    focusCard->layout()->addWidget(focusRow);
    auto* resetRow = new QWidget(focusCard);
    auto* resetLine = new QHBoxLayout(resetRow);
    resetLine->setContentsMargins(0, 0, 0, 0);
    resetLine->setSpacing(6);
    auto* reset = new QPushButton(QStringLiteral("相机复位"), resetRow);
    reset->setObjectName(QStringLiteral("vgmax-camera-reset"));
    reset->setProperty("uiCompact", true);
    resetLine->addWidget(reset, 0);
    resetLine->addStretch(1);
    focusCard->layout()->addWidget(resetRow);
    auto* status = new QLabel(focusCard);
    status->setObjectName(QStringLiteral("vgmax-camera-status"));
    status->setProperty("auxStatus", true);
    status->setWordWrap(true);
    focusCard->layout()->addWidget(status);
    state->camera.status = status;
    QObject::connect(reset, &QPushButton::clicked, page, [state, &window] {
        state->controller.ResetCamera();
        SyncCameraPage(window, *state);
    });

    page->onShown = [state, &window] { SyncCameraPage(window, *state); };
    return page;
}

QWidget* BuildLightPage(TestWindow& window, const std::shared_ptr<SceneDeviceState>& state)
{
    auto* page = new SceneAuxPage;
    page->setObjectName(QStringLiteral("vgmaxLightAuxPage"));
    page->setAttribute(Qt::WA_StyledBackground, true);
    page->setStyleSheet(AuxPageStyleSheet(QStringLiteral("vgmaxLightAuxPage")));
    auto* root = new QVBoxLayout(page);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto* back = new QPushButton(QStringLiteral("← 返回模块页"), page);
    back->setObjectName(QStringLiteral("vgmax-light-back"));
    back->setProperty("uiCompact", true);
    back->setCursor(Qt::PointingHandCursor);
    root->addWidget(back, 0, Qt::AlignLeft);
    QObject::connect(back, &QPushButton::clicked, page, [&window] { window.HideAuxiliaryPage(); });

    auto* title = new QLabel(QStringLiteral("灯光"), page);
    title->setObjectName(QStringLiteral("vgmax-light-title"));
    title->setProperty("vgmaxSectionTitle", true);
    root->addWidget(title);

    auto* scroll = new QScrollArea(page);
    scroll->setObjectName(QStringLiteral("vgmax-light-scroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* bodyWidget = new QWidget;
    bodyWidget->setObjectName(QStringLiteral("vgmax-light-body"));
    bodyWidget->setMinimumWidth(0);
    bodyWidget->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* body = new QVBoxLayout(bodyWidget);
    body->setContentsMargins(0, 0, 4, 0);
    body->setSpacing(10);
    scroll->setWidget(bodyWidget);
    root->addWidget(scroll, 1);

    AddSectionTitle(body, bodyWidget, QStringLiteral("灯组"));
    auto* rigCard = AddCard(body, bodyWidget, QStringLiteral("vgmax-light-card-rig"));
    auto* rigHolder = new QWidget(rigCard);
    auto* rigGrid = new QGridLayout(rigHolder);
    rigGrid->setContentsMargins(0, 0, 0, 0);
    rigGrid->setSpacing(6);
    const char* rigLabels[] = {"主灯", "补光", "轮廓光", "头灯"};
    const char* rigNames[] = {"vgmax-light-key-enabled", "vgmax-light-fill-enabled",
        "vgmax-light-rim-enabled", "vgmax-light-head-enabled"};
    for (int role = 0; role < CameraLightController::LightRoleCount; ++role) {
        auto* check = new QCheckBox(QString::fromUtf8(rigLabels[role]), rigHolder);
        check->setObjectName(QString::fromLatin1(rigNames[role]));
        check->setCursor(Qt::PointingHandCursor);
        rigGrid->addWidget(check, role / 2, role % 2);
        state->light.enabled[role] = check;
        QObject::connect(check, &QCheckBox::toggled, page, [state, role](bool checked) {
            state->controller.SetLightEnabled(role, checked);
        });
    }
    rigCard->layout()->addWidget(rigHolder);

    AddSectionTitle(body, bodyWidget, QStringLiteral("主灯方向"));
    auto* directionCard = AddCard(body, bodyWidget, QStringLiteral("vgmax-light-card-direction"));
    const auto addSliderRow = [&](const QString& labelText, const QString& sliderName,
                                  const QString& valueName, int minimum, int maximum, int initial) {
        auto* row = new QWidget(directionCard);
        auto* line = new QHBoxLayout(row);
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(6);
        auto* label = new QLabel(labelText, row);
        label->setStyleSheet(QStringLiteral("color:%1;").arg(Hex(IndustrialDarkTokens().muted)));
        auto* slider = new QSlider(Qt::Horizontal, row);
        slider->setObjectName(sliderName);
        slider->setRange(minimum, maximum);
        slider->setValue(initial);
        auto* value = new QLabel(QStringLiteral("%1°").arg(initial), row);
        value->setObjectName(valueName);
        value->setMinimumWidth(38);
        value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        line->addWidget(label, 0);
        line->addWidget(slider, 1);
        line->addWidget(value, 0);
        directionCard->layout()->addWidget(row);
        return std::make_pair(slider, value);
    };
    auto azimuthRow = addSliderRow(QStringLiteral("方位角"),
        QStringLiteral("vgmax-light-azimuth-slider"),
        QStringLiteral("vgmax-light-azimuth-value"), 0, 360, 45);
    auto elevationRow = addSliderRow(QStringLiteral("仰角"),
        QStringLiteral("vgmax-light-elevation-slider"),
        QStringLiteral("vgmax-light-elevation-value"), -80, 80, 35);
    state->light.azimuth = azimuthRow.first;
    state->light.azimuthValue = azimuthRow.second;
    state->light.elevation = elevationRow.first;
    state->light.elevationValue = elevationRow.second;
    QObject::connect(azimuthRow.first, &QSlider::valueChanged, page,
        [state](int) { UpdateLightDirection(*state); });
    QObject::connect(elevationRow.first, &QSlider::valueChanged, page,
        [state](int) { UpdateLightDirection(*state); });

    AddSectionTitle(body, bodyWidget, QStringLiteral("颜色"));
    auto* colorCard = AddCard(body, bodyWidget, QStringLiteral("vgmax-light-card-colors"));
    // 与 S20 一致的四列紧凑排布：标签 + 28x18 色块 + 暗底等宽 Hex 读数 + 紧凑“选择…”按钮。
    const auto addColorRow = [&](const QString& labelText, const QString& buttonName) {
        ColorRowRefs refs;
        auto* row = new QWidget(colorCard);
        auto* line = new QHBoxLayout(row);
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(6);
        auto* label = new QLabel(labelText, row);
        label->setStyleSheet(QStringLiteral("color:%1;").arg(Hex(IndustrialDarkTokens().muted)));
        line->addWidget(label, 0);
        auto* swatch = new QLabel(row);
        swatch->setObjectName(buttonName + QStringLiteral("-swatch"));
        swatch->setFixedSize(28, 18);
        swatch->setAttribute(Qt::WA_StyledBackground, true);
        swatch->setStyleSheet(QStringLiteral(
            "QLabel{border:1px solid %1;border-radius:2px;}")
            .arg(Hex(IndustrialDarkTokens().divider)));
        line->addWidget(swatch, 0);
        auto* hex = new QLabel(row);
        hex->setObjectName(buttonName + QStringLiteral("-hex"));
        hex->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        hex->setStyleSheet(QStringLiteral(
            "QLabel{background:%1;color:%2;border:1px solid %3;border-radius:2px;"
            "padding:1px 6px;font-family:%4;}")
            .arg(Hex(IndustrialDarkTokens().inputSurface), Hex(IndustrialDarkTokens().text),
                Hex(IndustrialDarkTokens().divider), IndustrialDarkTokens().monoFamily));
        line->addWidget(hex, 1);
        auto* button = new QPushButton(QStringLiteral("选择…"), row);
        button->setObjectName(buttonName);
        button->setCursor(Qt::PointingHandCursor);
        button->setFixedWidth(58);
        button->setStyleSheet(QStringLiteral(
            "QPushButton{background:%1;color:%2;border:1px solid %3;border-radius:2px;"
            "padding:2px 6px;min-width:0px;min-height:22px;}"
            "QPushButton:hover{background:%4;border-color:%5;}")
            .arg(Hex(IndustrialDarkTokens().inputSurface), Hex(IndustrialDarkTokens().text),
                Hex(IndustrialDarkTokens().controlLine), Hex(IndustrialDarkTokens().hoverSurface),
                Hex(IndustrialDarkTokens().primary)));
        line->addWidget(button, 0);
        colorCard->layout()->addWidget(row);
        refs.swatch = swatch;
        refs.hex = hex;
        refs.button = button;
        return refs;
    };
    state->light.ambientColor = addColorRow(QStringLiteral("环境光"),
        QStringLiteral("vgmax-light-ambient-color"));
    state->light.colors[CameraLightController::KeyLight] = addColorRow(QStringLiteral("主灯"),
        QStringLiteral("vgmax-light-key-color"));
    state->light.colors[CameraLightController::FillLight] = addColorRow(QStringLiteral("补光"),
        QStringLiteral("vgmax-light-fill-color"));
    state->light.colors[CameraLightController::RimLight] = addColorRow(QStringLiteral("轮廓光"),
        QStringLiteral("vgmax-light-rim-color"));
    state->light.colors[CameraLightController::HeadLight] = addColorRow(QStringLiteral("头灯"),
        QStringLiteral("vgmax-light-head-color"));

    QObject::connect(state->light.ambientColor.button.data(), &QPushButton::clicked, page,
        [state, &window, row = state->light.ambientColor] {
            VgmaxColorPicker::ShowFor(&window, state->controller.AmbientColor(), false,
                [state, row](const QColor& color) {
                    state->controller.SetAmbientColor(color);
                    ApplyColorButton(row, state->controller.AmbientColor());
                });
        });
    for (int role = 0; role < CameraLightController::LightRoleCount; ++role) {
        const auto row = state->light.colors[role];
        QObject::connect(row.button.data(), &QPushButton::clicked, page,
            [state, &window, row, role] {
                VgmaxColorPicker::ShowFor(&window, state->controller.LightColor(role), false,
                    [state, row, role](const QColor& color) {
                        state->controller.SetLightColor(role, color);
                        ApplyColorButton(row, state->controller.LightColor(role));
                    });
            });
    }

    auto* status = new QLabel(colorCard);
    status->setObjectName(QStringLiteral("vgmax-light-status"));
    status->setProperty("auxStatus", true);
    status->setWordWrap(true);
    colorCard->layout()->addWidget(status);
    state->light.status = status;

    page->onShown = [state, &window] { SyncLightPage(window, *state); };
    return page;
}

bool HandleSceneDeviceExtensionState(TestWindow& window, const QString& state)
{
    if (state == QLatin1String("vgmax-scene-camera")) {
        window.ShowAuxiliaryPage(QStringLiteral("vgmaxCameraAuxPage"));
        return true;
    }
    if (state == QLatin1String("vgmax-scene-light")) {
        window.ShowAuxiliaryPage(QStringLiteral("vgmaxLightAuxPage"));
        return true;
    }
    if (state == QLatin1String("vgmax-scene-camera-ortho")) {
        window.ShowAuxiliaryPage(QStringLiteral("vgmaxCameraAuxPage"));
        if (auto* button = window.findChild<QPushButton*>(
                QStringLiteral("vgmax-camera-projection-ortho")))
            button->click();
        return true;
    }
    if (state == QLatin1String("vgmax-scene-camera-views")) {
        window.ShowAuxiliaryPage(QStringLiteral("vgmaxCameraAuxPage"));
        if (auto* button = window.findChild<QPushButton*>(
                QStringLiteral("vgmax-camera-view-iso")))
            button->click();
        return true;
    }
    if (state == QLatin1String("vgmax-scene-light-picker")) {
        window.ShowAuxiliaryPage(QStringLiteral("vgmaxLightAuxPage"));
        if (auto* button = window.findChild<QPushButton*>(
                QStringLiteral("vgmax-light-key-color")))
            button->click();
        return true;
    }
    static const QHash<QString, QString> pageByState{
        {QStringLiteral("vgmax-display"), QStringLiteral("display")},
        {QStringLiteral("vgmax-pose"), QStringLiteral("pose")},
        {QStringLiteral("vgmax-artifact"), QStringLiteral("artifact")},
        {QStringLiteral("vgmax-crop"), QStringLiteral("crop")},
        {QStringLiteral("vgmax-results"), QStringLiteral("results")},
    };
    const auto pageId = pageByState.value(state);
    if (pageId.isEmpty()) return false;
    window.ShowPage(pageId);
    return true;
}
}

void AppendSceneDeviceNodes(QJsonArray& rootChildren, const QString& activeSourceId)
{
    int target = -1;
    for (int index = 0; index < rootChildren.size(); ++index) {
        const auto root = rootChildren.at(index).toObject();
        if (root["kind"].toString() != QLatin1String("root")) continue;
        if (!activeSourceId.isEmpty()) {
            if (root["sourceDatasetId"].toString() == activeSourceId) {
                target = index;
                break;
            }
            continue;
        }
        if (target < 0) target = index;
    }
    if (target < 0) return;
    auto root = rootChildren.at(target).toObject();
    auto children = root["children"].toArray();
    for (const auto& value : children)
        if (value.toObject()["id"].toString() == QLatin1String("scene-devices")) return;

    QJsonObject camera{
        {"id", "scene:camera"},
        {"kind", "camera"},
        {"title", "相机"},
        {"subtitle", "主三维投影 · 视角 · 焦点"},
        {"ref", "scene:camera"},
        {"selectable", true},
    };
    QJsonObject light{
        {"id", "scene:light"},
        {"kind", "light"},
        {"title", "灯光"},
        {"subtitle", "主三维标准暗房灯组与环境光"},
        {"ref", "scene:light"},
        {"selectable", true},
    };
    if (!activeSourceId.isEmpty()) {
        camera["sourceDatasetId"] = activeSourceId;
        light["sourceDatasetId"] = activeSourceId;
    }
    QJsonObject folder{
        {"id", "scene-devices"},
        {"kind", "folder"},
        {"title", "场景"},
        {"selectable", true},
        {"children", QJsonArray{camera, light}},
    };
    if (!activeSourceId.isEmpty()) folder["sourceDatasetId"] = activeSourceId;
    children.append(folder);
    root["children"] = children;
    rootChildren.replace(target, root);
}

void DetachSceneDeviceLights(TestWindow& window)
{
    auto state = SceneDeviceStates().take(&window).lock();
    if (state) state->controller.RestoreDefaultLights();
}

void WireSceneDevices(TestWindow& window)
{
    auto state = std::make_shared<SceneDeviceState>();
    SceneDeviceStates().insert(&window, state);
    window.RegisterAuxiliaryPage(QStringLiteral("vgmaxCameraAuxPage"),
        BuildCameraPage(window, state), QStringLiteral("相机"));
    window.RegisterAuxiliaryPage(QStringLiteral("vgmaxLightAuxPage"),
        BuildLightPage(window, state), QStringLiteral("灯光"));
    if (auto* browser = window.GetObjectBrowser()) {
        browser->onAppendSceneDeviceNodes = [](QJsonArray& rootChildren, const QString& activeSourceId) {
            AppendSceneDeviceNodes(rootChildren, activeSourceId);
        };
        TestWindow* windowPtr = &window;
        browser->onSceneDeviceActivate = [windowPtr, state](const QString& kind, const QString& id) {
            Q_UNUSED(id);
            if (!windowPtr) return;
            if (kind == QLatin1String("camera")) {
                windowPtr->ShowAuxiliaryPage(QStringLiteral("vgmaxCameraAuxPage"));
                SyncCameraPage(*windowPtr, *state);
            } else if (kind == QLatin1String("light")) {
                windowPtr->ShowAuxiliaryPage(QStringLiteral("vgmaxLightAuxPage"));
                SyncLightPage(*windowPtr, *state);
            }
        };
    }
    RegisterExtensionStateHandler(HandleSceneDeviceExtensionState);
}
}
