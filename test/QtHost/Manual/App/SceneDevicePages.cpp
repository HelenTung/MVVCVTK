// 测试用途：Stage-15.4 Lane A：场景树设备叶 ↔ 相机/灯光非模态弹窗 ↔ 模型/VTK 双向联动。
#include "SceneDevicePages.h"
#include "TestWindow.h"
#include "SceneCameraDialog.h"
#include "SceneLightingDialog.h"
#include "VgmaxWorkbenchExtensions.h"
#include "Support/CameraLightController.h"
#include "Support/ObjectBrowser.h"
#include "Support/SceneDeviceModel.h"
#include "Support/ThemeTokens.h"
#include "Support/VgmaxColorPicker.h"
#include "Support/VgmaxDialog.h"
#include <QAction>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDoubleValidator>
#include <QElapsedTimer>
#include <QFrame>
#include <QGridLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QLayoutItem>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <vtkCamera.h>
#include <vtkRenderer.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <tuple>
#include <utility>

namespace Manual {
namespace {
const QString kPrimaryView = QStringLiteral("primary-3d");

// VGMAX 弹窗 QSS 把选中指示器画成实心蓝块；在其上补一条白色对勾，
// 保留 QCheckBox 的既有 toggled/objectName 契约（不依赖字体里的对勾字符）。
class VgmaxLightCheckBox final : public QCheckBox {
public:
    using QCheckBox::QCheckBox;
protected:
    void paintEvent(QPaintEvent* event) override
    {
        QCheckBox::paintEvent(event);
        if (!isChecked()) return;
        QStyleOptionButton option;
        initStyleOption(&option);
        const QRect indicator = style()->subElementRect(
            QStyle::SE_CheckBoxIndicator, &option, this);
        if (indicator.width() < 8 || indicator.height() < 8) return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        QPen pen(Qt::white, 1.6);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        painter.setPen(pen);
        const QRectF area = QRectF(indicator).adjusted(3.0, 3.0, -3.0, -3.0);
        QPainterPath check;
        check.moveTo(area.left(), area.center().y());
        check.lineTo(area.center().x() - 0.5, area.bottom() - 1.0);
        check.lineTo(area.right(), area.top() + 1.0);
        painter.drawPath(check);
    }
};

QString Hex(const QColor& color)
{
    return VgmaxDialog::AuditColor(color).name(QColor::HexRgb);
}

// 系统区域设置的 zeroDigit 可能不是 ASCII 数字；相机 FOV/缩放控件退回 C 数字区域。
QLocale SafeNumberLocale()
{
    auto locale = QLocale();
    if (!locale.zeroDigit().isDigit()) locale = QLocale::c();
    locale.setNumberOptions(QLocale::OmitGroupSeparator);
    return locale;
}

QString SteelDeep()
{
    return Hex(QColor("#2b4d7e"));
}

QString SteelLight()
{
    return Hex(QColor("#4f7fb5"));
}

QString PageStyleSheet(const QString& objectName)
{
    const auto& tokens = IndustrialDarkTokens();
    QString qss = VgmaxDialog::DialogStyleSheet();
    // 选中态统一沉稳钢蓝（#2b4d7e / #315f9d / #4f7fb5），不使用任何勾号前缀。
    qss += QStringLiteral(
        "QWidget#%1{background:%2;}"
        "QLabel[auxStatus=\"true\"]{color:%3;}"
        "QPushButton[uiMode=\"true\"]:checked{background:%4;border:1px solid %5;"
        "color:#ffffff;font-weight:600;}"
        "QPushButton[uiMode=\"true\"]:checked:hover{background:%5;}"
        "QPushButton[lightRowSelect=\"true\"]{text-align:left;background:transparent;"
        "border:1px solid transparent;padding:2px 6px;min-width:0px;min-height:22px;}"
        "QPushButton[lightRowSelect=\"true\"]:hover{background:%6;}"
        "QPushButton[lightRowSelect=\"true\"][lightRowActive=\"true\"]{background:%4;"
        "border:1px solid %5;border-left:2px solid %5;color:#ffffff;}"
        "QWidget[lightRow=\"true\"]{background:transparent;border:1px solid transparent;"
        "border-radius:2px;}")
        .arg(objectName, Hex(tokens.surface), Hex(tokens.muted), SteelDeep(), SteelLight(),
            Hex(tokens.hoverSurface));
    qss += QStringLiteral(
        "QWidget[lightRow=\"true\"][lightRowSelected=\"true\"]{background:%1;"
        "border:1px solid %2;}"
        "QLabel[lightKind=\"true\"]{color:%3;}")
        .arg(SteelDeep(), SteelLight(), Hex(tokens.muted));
    return qss;
}

QWidget* AddSectionTitle(QVBoxLayout* body, QWidget* parent, const QString& text)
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
    button->setMinimumWidth(0);
    button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    return button;
}

QPushButton* AddCompactButton(QWidget* parent, const QString& text, const QString& objectName)
{
    auto* button = new QPushButton(text, parent);
    button->setObjectName(objectName);
    button->setCursor(Qt::PointingHandCursor);
    button->setMinimumWidth(0);
    button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return button;
}

QLabel* MutedLabel(QWidget* parent, const QString& text)
{
    auto* label = new QLabel(text, parent);
    label->setStyleSheet(QStringLiteral("color:%1;").arg(Hex(IndustrialDarkTokens().muted)));
    return label;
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
    if (row.swatch && row.swatch->property("lightColorHex").toString() != hexText) {
        row.swatch->setStyleSheet(QStringLiteral(
            "QLabel{background:%1;border:1px solid %2;border-radius:2px;}")
            .arg(hexText, Hex(tokens.divider)));
        row.swatch->setToolTip(hexText);
        row.swatch->setProperty("lightColorHex", hexText);
    }
    if (row.hex && row.hex->text() != hexText) row.hex->setText(hexText);
}

void StyleColorSwatch(QPushButton* button, const QColor& color)
{
    if (!button) return;
    const auto hexText = VgmaxDialog::AuditColor(color).name(QColor::HexRgb).toUpper();
    if (button->property("lightColorHex").toString() == hexText) return;
    button->setStyleSheet(QStringLiteral(
        "QPushButton{background:%1;border:1px solid %2;border-radius:2px;"
        "min-width:22px;max-width:22px;min-height:16px;max-height:16px;padding:0px;}")
        .arg(hexText, Hex(IndustrialDarkTokens().divider)));
    button->setToolTip(QStringLiteral("选择颜色…（当前 %1）").arg(hexText));
    button->setProperty("lightColorHex", hexText);
}

QString KindLabel(SceneLightKind kind)
{
    switch (kind) {
    case SceneLightKind::SceneDirectional: return QStringLiteral("场景定向光");
    case SceneLightKind::CameraHeadlight: return QStringLiteral("随相机头灯");
    case SceneLightKind::SpatialPoint: return QStringLiteral("空间点光源");
    }
    return QStringLiteral("场景定向光");
}

int KindIndex(SceneLightKind kind)
{
    switch (kind) {
    case SceneLightKind::SceneDirectional: return 0;
    case SceneLightKind::CameraHeadlight: return 1;
    case SceneLightKind::SpatialPoint: return 2;
    }
    return 0;
}

SceneLightKind KindFromIndex(int index)
{
    switch (index) {
    case 1: return SceneLightKind::CameraHeadlight;
    case 2: return SceneLightKind::SpatialPoint;
    default: return SceneLightKind::SceneDirectional;
    }
}

QString LightCheckName(const SceneLightEntry& entry)
{
    if (entry.isRigPreset) {
        if (entry.id == QStringLiteral("light:key")) return QStringLiteral("vgmax-light-key-enabled");
        if (entry.id == QStringLiteral("light:fill")) return QStringLiteral("vgmax-light-fill-enabled");
        if (entry.id == QStringLiteral("light:rim")) return QStringLiteral("vgmax-light-rim-enabled");
        if (entry.id == QStringLiteral("light:head")) return QStringLiteral("vgmax-light-head-enabled");
    }
    return QStringLiteral("vgmax-light-item-") + entry.id + QStringLiteral("-enabled");
}

QString LightColorName(const SceneLightEntry& entry)
{
    if (entry.isRigPreset) {
        if (entry.id == QStringLiteral("light:key")) return QStringLiteral("vgmax-light-key-color");
        if (entry.id == QStringLiteral("light:fill")) return QStringLiteral("vgmax-light-fill-color");
        if (entry.id == QStringLiteral("light:rim")) return QStringLiteral("vgmax-light-rim-color");
        if (entry.id == QStringLiteral("light:head")) return QStringLiteral("vgmax-light-head-color");
    }
    return QStringLiteral("vgmax-light-item-") + entry.id + QStringLiteral("-color");
}

void SetBoolProperty(QWidget* widget, const char* name, bool value)
{
    if (!widget) return;
    if (widget->property(name).toBool() == value) return;
    widget->setProperty(name, value);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

bool SameStrings(const QStringList& lhs, const QStringList& rhs)
{
    if (lhs.size() != rhs.size()) return false;
    for (int index = 0; index < lhs.size(); ++index)
        if (lhs.at(index) != rhs.at(index)) return false;
    return true;
}

struct CameraPageRefs {
    QPointer<QWidget> page;
    QComboBox* list = nullptr;
    QLineEdit* name = nullptr;
    QPushButton* add = nullptr;
    QPushButton* remove = nullptr;
    QPushButton* rename = nullptr;
    QPushButton* perspective = nullptr;
    QPushButton* ortho = nullptr;
    QDoubleSpinBox* fov = nullptr;
    QDoubleSpinBox* zoom = nullptr;
    QLineEdit* position[3] = {};
    QLineEdit* focus[3] = {};
    QLineEdit* up[3] = {};
    double positionValue[3] = {0.0, 0.0, 1.0};
    double focusValue[3] = {0.0, 0.0, 0.0};
    double upValue[3] = {0.0, 1.0, 0.0};
    QLabel* status = nullptr;
    QStringList comboIds;
    QStringList comboLabels;
};

struct LightRowRefs {
    QWidget* row = nullptr;
    QCheckBox* enabled = nullptr;
    QPushButton* select = nullptr;
    QPushButton* color = nullptr;
};

struct LightPageRefs {
    QPointer<QWidget> page;
    QVBoxLayout* listLayout = nullptr;
    QHash<QString, LightRowRefs> rows;
    QStringList order;
    QLineEdit* name = nullptr;
    QComboBox* type = nullptr;
    QSlider* intensity = nullptr;
    QLabel* intensityValue = nullptr;
    ColorRowRefs color;
    QSlider* azimuth = nullptr;
    QLabel* azimuthValue = nullptr;
    QSlider* elevation = nullptr;
    QLabel* elevationValue = nullptr;
    ColorRowRefs ambientColor;
    QSlider* ambientIntensity = nullptr;
    QLabel* ambientIntensityValue = nullptr;
    QCheckBox* applyAll = nullptr;
    QPushButton* presets[3] = {};
    QPushButton* add = nullptr;
    QPushButton* remove = nullptr;
    QLabel* status = nullptr;
};

struct SceneDeviceState {
    SceneDeviceModel* model = nullptr;
    CameraLightController controller;
    CameraPageRefs camera;
    LightPageRefs light;
    QPointer<QTimer> pollTimer;
    QPointer<TestWindow> window;
    QElapsedTimer lastAction;
    bool syncing = false;
    bool treeRefreshQueued = false;
};

QHash<TestWindow*, std::weak_ptr<SceneDeviceState>>& SceneDeviceStates()
{
    static QHash<TestWindow*, std::weak_ptr<SceneDeviceState>> states;
    return states;
}

void TouchPolling(const std::shared_ptr<SceneDeviceState>& state)
{
    if (!state) return;
    state->lastAction.start();
    if (state->pollTimer && !state->pollTimer->isActive()) state->pollTimer->start();
}

void ScheduleTreeRefresh(const std::shared_ptr<SceneDeviceState>& state)
{
    if (!state || state->treeRefreshQueued) return;
    TestWindow* window = state->window.data();
    if (!window) return;
    state->treeRefreshQueued = true;
    QTimer::singleShot(0, window, [state] {
        state->treeRefreshQueued = false;
        if (state->window) state->window->RefreshObjects();
    });
}

void MirrorTreeSelection(const std::shared_ptr<SceneDeviceState>& state, const QString& id)
{
    if (!state || id.isEmpty()) return;
    auto* window = state->window.data();
    if (!window) return;
    auto* browser = window->GetObjectBrowser();
    SessionRuntime* runtime = state->controller.Runtime();
    if (!browser || !runtime) return;
    const QString sourceId = window->SourceIdForRuntime(runtime);
    if (sourceId.isEmpty()) return;
    QJsonArray ids;
    ids.append(id);
    browser->ApplyExternalSelection(ids, id, sourceId);
}

const CameraBookmark* FindCameraById(const CameraLightController& controller, const QString& id)
{
    const auto* cameras = controller.Cameras();
    if (!cameras) return nullptr;
    for (const auto& bookmark : *cameras)
        if (bookmark.id == id) return &bookmark;
    return nullptr;
}

const SceneLightEntry* FindLightById(const CameraLightController& controller, const QString& id)
{
    return controller.FindLight(id);
}

void SyncCameraPage(TestWindow& window, const std::shared_ptr<SceneDeviceState>& state);

void ApplyCameraVectors(const std::shared_ptr<SceneDeviceState>& state, int group)
{
    if (!state) return;
    auto& refs = state->camera;
    double values[3] = {0.0, 0.0, 0.0};
    for (int axis = 0; axis < 3; ++axis) {
        QLineEdit* edit = group == 0 ? refs.position[axis]
            : group == 1 ? refs.focus[axis] : refs.up[axis];
        if (!edit) {
            if (state->window) SyncCameraPage(*state->window, state);
            return;
        }
        bool ok = false;
        values[axis] = QLocale::c().toDouble(edit->text().trimmed(), &ok);
        if (!ok || !std::isfinite(values[axis])) {
            if (state->window) SyncCameraPage(*state->window, state);
            return;
        }
    }
    // 未编辑的两组沿用完整精度快照，避免用三位小数显示文本反推后端。
    double position[3] = {refs.positionValue[0], refs.positionValue[1], refs.positionValue[2]};
    double focus[3] = {refs.focusValue[0], refs.focusValue[1], refs.focusValue[2]};
    double up[3] = {refs.upValue[0], refs.upValue[1], refs.upValue[2]};
    double* target = group == 0 ? position : group == 1 ? focus : up;
    for (int axis = 0; axis < 3; ++axis) target[axis] = values[axis];
    state->controller.SetCameraVectors(position, focus, up);
    if (state->window) SyncCameraPage(*state->window, state);
}

void SyncCameraPage(TestWindow& window, const std::shared_ptr<SceneDeviceState>& statePtr)
{
    Q_UNUSED(window);
    if (!statePtr) return;
    auto& state = *statePtr;
    auto& refs = state.camera;
    if (!refs.page) return;
    state.syncing = true;
    state.controller.Poll();
    const QString selected = state.controller.SelectedCameraId();
    const auto* cameras = state.controller.Cameras();
    QStringList ids;
    QStringList labels;
    if (cameras) {
        for (const auto& bookmark : *cameras) {
            ids.append(bookmark.id);
            labels.append(bookmark.name);
        }
    }
    if (refs.list && (!SameStrings(refs.comboIds, ids) || !SameStrings(refs.comboLabels, labels))) {
        const QSignalBlocker blocker(refs.list);
        refs.list->clear();
        for (int index = 0; index < ids.size(); ++index)
            refs.list->addItem(labels.at(index), ids.at(index));
        refs.comboIds = ids;
        refs.comboLabels = labels;
    }
    if (refs.list) {
        const QSignalBlocker blocker(refs.list);
        const int index = ids.indexOf(selected);
        refs.list->setCurrentIndex(index >= 0 ? index : (ids.isEmpty() ? -1 : 0));
    }
    const auto* bookmark = FindCameraById(state.controller, selected);
    if (refs.name && !refs.name->hasFocus()) {
        const QString target = bookmark ? bookmark->name : QString();
        if (refs.name->text() != target) refs.name->setText(target);
    }
    if (refs.remove)
        refs.remove->setEnabled(bookmark && !bookmark->isDefault);
    const bool parallel = state.controller.IsParallelProjection();
    if (refs.perspective && refs.ortho) {
        QSignalBlocker perspectiveBlocker(refs.perspective);
        QSignalBlocker orthoBlocker(refs.ortho);
        refs.perspective->setChecked(!parallel);
        refs.ortho->setChecked(parallel);
    }
    if (refs.fov && !refs.fov->hasFocus()) {
        const QSignalBlocker blocker(refs.fov);
        refs.fov->setValue(state.controller.ViewAngle());
    }
    if (refs.zoom && !refs.zoom->hasFocus()) {
        const QSignalBlocker blocker(refs.zoom);
        refs.zoom->setValue(state.controller.ZoomFactor());
    }
    if (refs.fov) {
        refs.fov->setEnabled(!parallel);
        refs.fov->setToolTip(parallel ? QStringLiteral("平行投影无 FOV")
                                      : QStringLiteral("透视视场角"));
    }
    double position[3] = {0.0, 0.0, 1.0};
    double focus[3] = {0.0, 0.0, 0.0};
    double up[3] = {0.0, 1.0, 0.0};
    const bool hasCamera = state.controller.GetCameraVectors(position, focus, up);
    if (hasCamera) {
        for (int axis = 0; axis < 3; ++axis) {
            refs.positionValue[axis] = position[axis];
            refs.focusValue[axis] = focus[axis];
            refs.upValue[axis] = up[axis];
        }
        const auto refreshEdit = [](QLineEdit* edit, double value) {
            if (!edit || edit->hasFocus()) return;
            const QString text = QString::number(value, 'f', 3);
            if (edit->text() == text) return;
            const QSignalBlocker blocker(edit);
            edit->setText(text);
        };
        for (int axis = 0; axis < 3; ++axis) {
            refreshEdit(refs.position[axis], position[axis]);
            refreshEdit(refs.focus[axis], focus[axis]);
            refreshEdit(refs.up[axis], up[axis]);
        }
    }
    if (refs.status) {
        if (!hasCamera) {
            refs.status->setText(QStringLiteral("当前没有可用的三维视图。"));
        } else {
            const double dx = position[0] - focus[0];
            const double dy = position[1] - focus[1];
            const double dz = position[2] - focus[2];
            const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            QString text = parallel
                ? QStringLiteral("平行正交 · 缩放 %1 · FOV 不适用").arg(
                    QString::number(state.controller.ZoomFactor(), 'f', 2))
                : QStringLiteral("透视 · FOV %1° · 距离 %2 mm")
                    .arg(QString::number(state.controller.ViewAngle(), 'f', 1),
                         QString::number(distance, 'f', 1));
            text += bookmark && bookmark->isActive
                ? QStringLiteral(" · 已应用「%1」").arg(bookmark->name)
                : QStringLiteral(" · 未应用机位");
            if (refs.status->text() != text) refs.status->setText(text);
        }
    }
    state.syncing = false;
}

LightRowRefs BuildLightRow(const std::shared_ptr<SceneDeviceState>& state,
    const SceneLightEntry& entry);

void RebuildLightList(const std::shared_ptr<SceneDeviceState>& state)
{
    if (!state) return;
    auto& refs = state->light;
    if (!refs.listLayout) return;
    while (QLayoutItem* item = refs.listLayout->takeAt(0)) {
        if (auto* widget = item->widget()) delete widget;
        delete item;
    }
    refs.rows.clear();
    refs.order.clear();
    const auto* lights = state->controller.Lights();
    if (!lights) return;
    for (const auto& entry : *lights) {
        auto row = BuildLightRow(state, entry);
        if (!row.row) continue;
        refs.listLayout->addWidget(row.row, 0);
        refs.rows.insert(entry.id, row);
        refs.order.append(entry.id);
    }
    refs.listLayout->addStretch(1);
}

void SyncLightPage(TestWindow& window, const std::shared_ptr<SceneDeviceState>& statePtr)
{
    Q_UNUSED(window);
    if (!statePtr) return;
    auto& state = *statePtr;
    auto& refs = state.light;
    if (!refs.page) return;
    state.syncing = true;
    state.controller.Poll();
    const auto* lights = state.controller.Lights();
    QStringList ids;
    if (lights)
        for (const auto& entry : *lights) ids.append(entry.id);
    if (!SameStrings(refs.order, ids)) RebuildLightList(statePtr);
    QString selected = state.controller.SelectedLightId();
    if (!selected.isEmpty() && !ids.contains(selected)) selected.clear();
    if (selected.isEmpty() && !ids.isEmpty()) {
        selected = ids.first();
        state.controller.SelectLight(selected);
    }
    if (lights) {
        for (const auto& entry : *lights) {
            const auto it = refs.rows.find(entry.id);
            if (it == refs.rows.end()) continue;
            if (it->enabled) {
                const QSignalBlocker blocker(it->enabled);
                it->enabled->setChecked(entry.isEnabled);
            }
            if (it->select) {
                if (it->select->text() != entry.name) it->select->setText(entry.name);
                it->select->setToolTip(QStringLiteral("%1 · %2 · 强度 %3")
                    .arg(entry.name, KindLabel(entry.kind),
                        QString::number(entry.intensity, 'f', 2)));
                SetBoolProperty(it->select, "lightRowActive", entry.id == selected);
            }
            if (it->color) StyleColorSwatch(it->color, entry.color);
            SetBoolProperty(it->row, "lightRowSelected", entry.id == selected);
        }
    }
    const SceneLightEntry* entry = selected.isEmpty() ? nullptr : FindLightById(state.controller, selected);
    if (refs.name && !refs.name->hasFocus()) {
        const QString target = entry ? entry->name : QString();
        if (refs.name->text() != target) refs.name->setText(target);
    }
    if (refs.type) {
        const QSignalBlocker blocker(refs.type);
        refs.type->setCurrentIndex(entry ? KindIndex(entry->kind) : 0);
        refs.type->setEnabled(entry && !entry->isDefault);
        refs.type->setToolTip(entry && entry->isDefault
            ? QStringLiteral("默认头灯类型固定为随相机头灯") : QString());
    }
    const int intensity = entry ? qRound(entry->intensity * 100.0) : 30;
    if (refs.intensity && !refs.intensity->isSliderDown()) {
        const QSignalBlocker blocker(refs.intensity);
        refs.intensity->setValue(intensity);
    }
    if (refs.intensityValue) refs.intensityValue->setText(QString::number(intensity / 100.0, 'f', 2));
    if (refs.color.button) ApplyColorButton(refs.color, entry ? entry->color : QColor(255, 255, 255));
    const int azimuth = entry ? qRound(entry->azimuthDeg) : 45;
    const int elevation = entry ? qRound(entry->elevationDeg) : 35;
    if (refs.azimuth && !refs.azimuth->isSliderDown()) {
        const QSignalBlocker blocker(refs.azimuth);
        refs.azimuth->setValue(azimuth);
    }
    if (refs.elevation && !refs.elevation->isSliderDown()) {
        const QSignalBlocker blocker(refs.elevation);
        refs.elevation->setValue(elevation);
    }
    if (refs.azimuthValue) refs.azimuthValue->setText(QStringLiteral("%1°").arg(azimuth));
    if (refs.elevationValue) refs.elevationValue->setText(QStringLiteral("%1°").arg(elevation));
    const bool directionEnabled = entry && entry->kind != SceneLightKind::CameraHeadlight;
    if (refs.azimuth) {
        refs.azimuth->setEnabled(directionEnabled);
        refs.azimuth->setToolTip(directionEnabled
            ? QString() : QStringLiteral("头灯跟随相机，方位角/仰角不可用"));
    }
    if (refs.elevation) refs.elevation->setEnabled(directionEnabled);
    if (refs.remove) refs.remove->setEnabled(entry && !entry->isDefault);
    ApplyColorButton(refs.ambientColor, state.controller.AmbientColor());
    const int ambient = qRound(state.controller.AmbientIntensity() * 100.0);
    if (refs.ambientIntensity && !refs.ambientIntensity->isSliderDown()) {
        const QSignalBlocker blocker(refs.ambientIntensity);
        refs.ambientIntensity->setValue(ambient);
    }
    if (refs.ambientIntensityValue)
        refs.ambientIntensityValue->setText(QString::number(ambient / 100.0, 'f', 2));
    if (refs.applyAll) {
        const QSignalBlocker blocker(refs.applyAll);
        refs.applyAll->setChecked(state.controller.ApplyToAllViews());
    }
    if (refs.status) {
        int enabled = 0;
        if (lights)
            for (const auto& item : *lights)
                if (item.isEnabled) ++enabled;
        refs.status->setText(state.controller.Renderer(kPrimaryView)
            ? QStringLiteral("%1 盏灯 · %2 盏开启 · %3")
                .arg(lights ? lights->size() : 0).arg(enabled)
                .arg(state.controller.ApplyToAllViews()
                        ? QStringLiteral("应用到全部视图")
                        : QStringLiteral("仅主三维视图"))
            : QStringLiteral("当前没有可用的三维视图。"));
    }
    state.syncing = false;
}

LightRowRefs BuildLightRow(const std::shared_ptr<SceneDeviceState>& state,
    const SceneLightEntry& entry)
{
    LightRowRefs refs;
    auto* row = new QWidget;
    row->setObjectName(QStringLiteral("vgmax-light-row-") + entry.id);
    row->setProperty("lightRow", true);
    row->setAttribute(Qt::WA_StyledBackground, true);
    auto* line = new QHBoxLayout(row);
    line->setContentsMargins(3, 1, 3, 1);
    line->setSpacing(4);
    auto* check = new VgmaxLightCheckBox(row);
    check->setObjectName(LightCheckName(entry));
    check->setToolTip(QStringLiteral("显示/隐藏此灯"));
    check->setCursor(Qt::PointingHandCursor);
    check->setChecked(entry.isEnabled);
    auto* select = new QPushButton(entry.name, row);
    select->setObjectName(QStringLiteral("vgmax-light-item-") + entry.id + QStringLiteral("-select"));
    select->setProperty("lightRowSelect", true);
    select->setCursor(Qt::PointingHandCursor);
    select->setMinimumWidth(0);
    select->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    select->setToolTip(QStringLiteral("%1 · %2").arg(entry.name, KindLabel(entry.kind)));
    auto* color = new QPushButton(row);
    color->setObjectName(LightColorName(entry));
    color->setCursor(Qt::PointingHandCursor);
    color->setFixedSize(22, 16);
    StyleColorSwatch(color, entry.color);
    line->addWidget(check, 0);
    line->addWidget(select, 1);
    line->addWidget(color, 0);
    refs.row = row;
    refs.enabled = check;
    refs.select = select;
    refs.color = color;
    const QString id = entry.id;
    QObject::connect(check, &QCheckBox::toggled, row, [state, id](bool checked) {
        if (!state || state->syncing) return;
        state->controller.SetLightEnabled(id, checked);
        TouchPolling(state);
        ScheduleTreeRefresh(state);
    });
    QObject::connect(select, &QPushButton::clicked, row, [state, id] {
        if (!state) return;
        state->controller.SelectLight(id);
        TouchPolling(state);
        if (state->window) {
            SyncLightPage(*state->window, state);
            MirrorTreeSelection(state, id);
        }
    });
    QObject::connect(color, &QPushButton::clicked, row, [state, id] {
        if (!state) return;
        auto* window = state->window.data();
        const auto* entryPtr = state->controller.FindLight(id);
        if (!window || !entryPtr) return;
        VgmaxColorPicker::ShowFor(window, entryPtr->color, false,
            [state, id](const QColor& chosen) {
                if (!state) return;
                state->controller.SetLightColor(id, chosen);
                if (state->window) SyncLightPage(*state->window, state);
                ScheduleTreeRefresh(state);
            });
    });
    return refs;
}

QWidget* BuildCameraPage(TestWindow& window, const std::shared_ptr<SceneDeviceState>& state)
{
    Q_UNUSED(window);
    auto* page = new QWidget;
    page->setObjectName(QStringLiteral("vgmaxCameraAuxPage"));
    page->setAttribute(Qt::WA_StyledBackground, true);
    page->setStyleSheet(PageStyleSheet(QStringLiteral("vgmaxCameraAuxPage")));
    page->setMinimumWidth(0);
    page->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    state->camera.page = page;
    auto* root = new QVBoxLayout(page);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(8);

    // 兼容旧入口：弹窗容器会隐藏并接管点击关闭。
    auto* back = new QPushButton(QStringLiteral("← 返回模块页"), page);
    back->setObjectName(QStringLiteral("vgmax-camera-back"));
    back->setProperty("uiCompact", true);
    back->setCursor(Qt::PointingHandCursor);
    back->hide();
    root->addWidget(back, 0, Qt::AlignLeft);

    AddSectionTitle(root, page, QStringLiteral("机位"));
    auto* slotCard = AddCard(root, page, QStringLiteral("vgmax-camera-card-slots"));
    auto* slotRow = new QWidget(slotCard);
    auto* slotLine = new QHBoxLayout(slotRow);
    slotLine->setContentsMargins(0, 0, 0, 0);
    slotLine->setSpacing(6);
    slotLine->addWidget(MutedLabel(slotRow, QStringLiteral("机位")), 0);
    auto* combo = new QComboBox(slotRow);
    combo->setObjectName(QStringLiteral("vgmax-camera-list"));
    combo->setMinimumWidth(0);
    combo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto* add = AddCompactButton(slotRow, QStringLiteral("新增"),
        QStringLiteral("vgmax-camera-add"));
    auto* remove = AddCompactButton(slotRow, QStringLiteral("删除"),
        QStringLiteral("vgmax-camera-delete"));
    slotLine->addWidget(combo, 1);
    slotLine->addWidget(add, 0);
    slotLine->addWidget(remove, 0);
    slotCard->layout()->addWidget(slotRow);
    auto* nameRow = new QWidget(slotCard);
    auto* nameLine = new QHBoxLayout(nameRow);
    nameLine->setContentsMargins(0, 0, 0, 0);
    nameLine->setSpacing(6);
    nameLine->addWidget(MutedLabel(nameRow, QStringLiteral("名称")), 0);
    auto* name = new QLineEdit(nameRow);
    name->setObjectName(QStringLiteral("vgmax-camera-name"));
    name->setMinimumWidth(0);
    name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto* rename = AddCompactButton(nameRow, QStringLiteral("重命名"),
        QStringLiteral("vgmax-camera-rename"));
    nameLine->addWidget(name, 1);
    nameLine->addWidget(rename, 0);
    slotCard->layout()->addWidget(nameRow);
    state->camera.list = combo;
    state->camera.name = name;
    state->camera.add = add;
    state->camera.remove = remove;
    state->camera.rename = rename;

    AddSectionTitle(root, page, QStringLiteral("投影"));
    auto* projectionCard = AddCard(root, page, QStringLiteral("vgmax-camera-card-projection"));
    auto* projectionRow = new QWidget(projectionCard);
    auto* projectionLine = new QHBoxLayout(projectionRow);
    projectionLine->setContentsMargins(0, 0, 0, 0);
    projectionLine->setSpacing(6);
    auto* perspective = AddModeButton(projectionRow, QStringLiteral("透视投影"),
        QStringLiteral("vgmax-camera-projection-perspective"));
    auto* ortho = AddModeButton(projectionRow, QStringLiteral("平行正交"),
        QStringLiteral("vgmax-camera-projection-ortho"));
    auto* projectionGroup = new QButtonGroup(page);
    projectionGroup->setExclusive(true);
    projectionGroup->addButton(perspective);
    projectionGroup->addButton(ortho);
    projectionLine->addWidget(perspective, 1);
    projectionLine->addWidget(ortho, 1);
    projectionLine->addWidget(MutedLabel(projectionRow, QStringLiteral("FOV")), 0);
    auto* fov = new QDoubleSpinBox(projectionRow);
    fov->setObjectName(QStringLiteral("vgmax-camera-fov"));
    fov->setLocale(SafeNumberLocale());
    fov->setRange(5.0, 120.0);
    fov->setDecimals(2);
    fov->setSingleStep(1.0);
    fov->setKeyboardTracking(false);
    fov->setButtonSymbols(QAbstractSpinBox::NoButtons);
    fov->setProperty("uiNoButtons", true);
    fov->setSuffix(QStringLiteral(" °"));
    fov->setFixedWidth(78);
    projectionLine->addWidget(fov, 0);
    projectionLine->addWidget(MutedLabel(projectionRow, QStringLiteral("缩放")), 0);
    auto* zoom = new QDoubleSpinBox(projectionRow);
    zoom->setObjectName(QStringLiteral("vgmax-camera-zoom"));
    zoom->setLocale(SafeNumberLocale());
    zoom->setRange(0.05, 20.0);
    zoom->setDecimals(2);
    zoom->setSingleStep(0.1);
    zoom->setKeyboardTracking(false);
    zoom->setButtonSymbols(QAbstractSpinBox::NoButtons);
    zoom->setProperty("uiNoButtons", true);
    zoom->setFixedWidth(64);
    projectionLine->addWidget(zoom, 0);
    projectionCard->layout()->addWidget(projectionRow);
    state->camera.perspective = perspective;
    state->camera.ortho = ortho;
    state->camera.fov = fov;
    state->camera.zoom = zoom;
    QObject::connect(perspective, &QPushButton::clicked, page, [state] {
        if (!state) return;
        state->controller.SetParallelProjection(false);
        TouchPolling(state);
        if (state->window) SyncCameraPage(*state->window, state);
    });
    QObject::connect(ortho, &QPushButton::clicked, page, [state] {
        if (!state) return;
        state->controller.SetParallelProjection(true);
        TouchPolling(state);
        if (state->window) SyncCameraPage(*state->window, state);
    });
    QObject::connect(fov, QOverload<double>::of(&QDoubleSpinBox::valueChanged), page,
        [state](double value) {
            if (!state || state->syncing) return;
            if (!state->camera.page || !state->camera.page->isVisible()) return;
            state->controller.SetViewAngle(value);
            TouchPolling(state);
        });
    QObject::connect(zoom, QOverload<double>::of(&QDoubleSpinBox::valueChanged), page,
        [state](double value) {
            if (!state || state->syncing) return;
            if (!state->camera.page || !state->camera.page->isVisible()) return;
            state->controller.SetZoomFactor(value);
            TouchPolling(state);
        });

    AddSectionTitle(root, page, QStringLiteral("标准视图"));
    auto* viewCard = AddCard(root, page, QStringLiteral("vgmax-camera-card-views"));
    auto* viewHolder = new QWidget(viewCard);
    viewHolder->setMinimumWidth(0);
    viewHolder->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    viewHolder->setStyleSheet(QStringLiteral(
        "QPushButton{padding:3px 2px;min-width:0px;min-height:22px;}"));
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
    for (int index = 0; index < 7; ++index) {
        auto* button = new QPushButton(QString::fromUtf8(views[index].label), viewHolder);
        button->setObjectName(QString::fromLatin1(views[index].objectName));
        button->setCursor(Qt::PointingHandCursor);
        button->setMinimumWidth(0);
        button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        viewGrid->addWidget(button, index / 4, index % 4);
        QObject::connect(button, &QPushButton::clicked, page,
            [state, view = views[index].view] {
                if (!state) return;
                state->controller.ApplyStandardView(view);
                TouchPolling(state);
                if (state->window) SyncCameraPage(*state->window, state);
            });
    }
    auto* reset = new QPushButton(QStringLiteral("复位"), viewHolder);
    reset->setObjectName(QStringLiteral("vgmax-camera-reset"));
    reset->setCursor(Qt::PointingHandCursor);
    reset->setMinimumWidth(0);
    reset->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    viewGrid->addWidget(reset, 1, 3);
    viewCard->layout()->addWidget(viewHolder);
    QObject::connect(reset, &QPushButton::clicked, page, [state] {
        if (!state) return;
        // 用户显式复位：清掉激活机位并抑制回放，避免被旧状态覆盖。
        state->controller.ResetCamera();
        TouchPolling(state);
        if (state->window) SyncCameraPage(*state->window, state);
    });

    AddSectionTitle(root, page, QStringLiteral("相机位置 / 焦点 / 上方向"));
    auto* vectorCard = AddCard(root, page, QStringLiteral("vgmax-camera-card-vectors"));
    const char* rowLabels[] = {"位置", "焦点", "上方向"};
    const char* objectPrefixes[] = {"vgmax-camera-position-", "vgmax-camera-focus-",
        "vgmax-camera-up-"};
    for (int group = 0; group < 3; ++group) {
        auto* row = new QWidget(vectorCard);
        auto* line = new QHBoxLayout(row);
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(4);
        auto* rowLabel = MutedLabel(row, QString::fromUtf8(rowLabels[group]));
        rowLabel->setFixedWidth(44);
        line->addWidget(rowLabel, 0);
        for (int axis = 0; axis < 3; ++axis) {
            const QString axisText = QStringLiteral("XYZ").mid(axis, 1);
            auto* axisLabel = new QLabel(axisText, row);
            const QColor axisColor = axis == 0 ? IndustrialDarkTokens().axisX
                : axis == 1 ? IndustrialDarkTokens().axisY : IndustrialDarkTokens().axisZ;
            axisLabel->setStyleSheet(QStringLiteral("color:%1;font-weight:600;")
                .arg(Hex(axisColor)));
            line->addWidget(axisLabel, 0);
            auto* edit = new QLineEdit(row);
            edit->setObjectName(QString::fromLatin1(objectPrefixes[group])
                + axisText.toLower());
            edit->setMinimumWidth(0);
            edit->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
            auto* validator = new QDoubleValidator(edit);
            validator->setNotation(QDoubleValidator::StandardNotation);
            validator->setLocale(QLocale::c());
            edit->setValidator(validator);
            line->addWidget(edit, 1);
            if (group == 0) state->camera.position[axis] = edit;
            else if (group == 1) state->camera.focus[axis] = edit;
            else state->camera.up[axis] = edit;
            QObject::connect(edit, &QLineEdit::editingFinished, page, [state, group] {
                if (!state || state->syncing) return;
                // 弹窗关闭导致的焦点丢失同样会发 editingFinished；不得把三位小数显示写回。
                if (!state->camera.page || !state->camera.page->isVisible()) return;
                ApplyCameraVectors(state, group);
                TouchPolling(state);
            });
        }
        vectorCard->layout()->addWidget(row);
    }
    auto* status = new QLabel(vectorCard);
    status->setObjectName(QStringLiteral("vgmax-camera-status"));
    status->setProperty("auxStatus", true);
    status->setWordWrap(true);
    vectorCard->layout()->addWidget(status);
    state->camera.status = status;
    // 卡片保持紧凑，弹窗纵向余量留在页面底色，不把卡片拉成空洞。
    root->addStretch(1);

    QObject::connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), page,
        [state](int index) {
            if (!state || state->syncing || !state->camera.list) return;
            const QString id = state->camera.list->itemData(index).toString();
            if (id.isEmpty()) return;
            state->controller.ApplyBookmark(id);
            TouchPolling(state);
            if (state->window) {
                SyncCameraPage(*state->window, state);
                MirrorTreeSelection(state, id);
            }
            ScheduleTreeRefresh(state);
        });
    QObject::connect(name, &QLineEdit::editingFinished, page, [state] {
        if (!state || state->syncing) return;
        if (!state->camera.page || !state->camera.page->isVisible()) return;
        const QString id = state->controller.SelectedCameraId();
        if (id.isEmpty() || !state->camera.name) return;
        if (!state->controller.RenameBookmark(id, state->camera.name->text())) {
            const auto* bookmark = FindCameraById(state->controller, id);
            if (bookmark) state->camera.name->setText(bookmark->name);
            return;
        }
        TouchPolling(state);
        if (state->window) SyncCameraPage(*state->window, state);
        ScheduleTreeRefresh(state);
    });
    QObject::connect(rename, &QPushButton::clicked, page, [state] {
        if (!state) return;
        const QString id = state->controller.SelectedCameraId();
        if (id.isEmpty() || !state->camera.name) return;
        if (state->controller.RenameBookmark(id, state->camera.name->text())) {
            TouchPolling(state);
            if (state->window) SyncCameraPage(*state->window, state);
            ScheduleTreeRefresh(state);
        }
    });
    QObject::connect(add, &QPushButton::clicked, page, [state] {
        if (!state) return;
        state->controller.AddBookmark(QString());
        TouchPolling(state);
        if (state->window) SyncCameraPage(*state->window, state);
        ScheduleTreeRefresh(state);
    });
    QObject::connect(remove, &QPushButton::clicked, page, [state] {
        if (!state) return;
        const QString id = state->controller.SelectedCameraId();
        if (id.isEmpty()) return;
        if (state->controller.DeleteBookmark(id)) {
            TouchPolling(state);
            if (state->window) SyncCameraPage(*state->window, state);
            ScheduleTreeRefresh(state);
        }
    });
    return page;
}

QWidget* BuildLightPage(TestWindow& window, const std::shared_ptr<SceneDeviceState>& state)
{
    Q_UNUSED(window);
    auto* page = new QWidget;
    page->setObjectName(QStringLiteral("vgmaxLightAuxPage"));
    page->setAttribute(Qt::WA_StyledBackground, true);
    page->setStyleSheet(PageStyleSheet(QStringLiteral("vgmaxLightAuxPage")));
    page->setMinimumWidth(0);
    page->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    state->light.page = page;
    auto* root = new QVBoxLayout(page);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(8);

    auto* back = new QPushButton(QStringLiteral("← 返回模块页"), page);
    back->setObjectName(QStringLiteral("vgmax-light-back"));
    back->setProperty("uiCompact", true);
    back->setCursor(Qt::PointingHandCursor);
    back->hide();
    root->addWidget(back, 0, Qt::AlignLeft);

    auto* mainRow = new QWidget(page);
    mainRow->setMinimumWidth(0);
    auto* mainLine = new QHBoxLayout(mainRow);
    mainLine->setContentsMargins(0, 0, 0, 0);
    mainLine->setSpacing(8);
    root->addWidget(mainRow, 1);

    auto* listCard = new QWidget(mainRow);
    listCard->setObjectName(QStringLiteral("vgmax-light-card-list"));
    listCard->setProperty("vgmaxCard", true);
    listCard->setAttribute(Qt::WA_StyledBackground, true);
    listCard->setFixedWidth(212);
    auto* listLine = new QVBoxLayout(listCard);
    listLine->setContentsMargins(8, 6, 8, 6);
    listLine->setSpacing(4);
    auto* listTitle = new QLabel(QStringLiteral("灯列表"), listCard);
    listTitle->setProperty("vgmaxSectionTitle", true);
    listLine->addWidget(listTitle, 0);
    auto* listScroll = new QScrollArea(listCard);
    listScroll->setObjectName(QStringLiteral("vgmax-light-list-scroll"));
    listScroll->setWidgetResizable(true);
    listScroll->setFrameShape(QFrame::NoFrame);
    listScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* listContainer = new QWidget;
    listContainer->setObjectName(QStringLiteral("vgmax-light-list"));
    listContainer->setMinimumWidth(0);
    listContainer->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* listLayout = new QVBoxLayout(listContainer);
    listLayout->setContentsMargins(0, 0, 2, 0);
    listLayout->setSpacing(2);
    listScroll->setWidget(listContainer);
    listLine->addWidget(listScroll, 1);
    auto* listButtons = new QWidget(listCard);
    auto* listButtonLine = new QHBoxLayout(listButtons);
    listButtonLine->setContentsMargins(0, 0, 0, 0);
    listButtonLine->setSpacing(4);
    auto* add = AddCompactButton(listButtons, QStringLiteral("+ 新增"),
        QStringLiteral("vgmax-light-add"));
    auto* remove = AddCompactButton(listButtons, QStringLiteral("− 删除"),
        QStringLiteral("vgmax-light-delete"));
    listButtonLine->addWidget(add, 1);
    listButtonLine->addWidget(remove, 1);
    listLine->addWidget(listButtons, 0);
    mainLine->addWidget(listCard, 0);
    state->light.listLayout = listLayout;
    state->light.add = add;
    state->light.remove = remove;

    auto* editorCard = new QWidget(mainRow);
    editorCard->setObjectName(QStringLiteral("vgmax-light-card-editor"));
    editorCard->setProperty("vgmaxCard", true);
    editorCard->setAttribute(Qt::WA_StyledBackground, true);
    editorCard->setMinimumWidth(0);
    auto* editorLine = new QVBoxLayout(editorCard);
    editorLine->setContentsMargins(8, 6, 8, 6);
    editorLine->setSpacing(5);
    auto* editorTitle = new QLabel(QStringLiteral("当前灯"), editorCard);
    editorTitle->setProperty("vgmaxSectionTitle", true);
    editorLine->addWidget(editorTitle, 0);
    mainLine->addWidget(editorCard, 1);

    const auto addFieldLine = [&](const QString& labelText) {
        auto* row = new QWidget(editorCard);
        auto* line = new QHBoxLayout(row);
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(6);
        auto* label = MutedLabel(row, labelText);
        label->setFixedWidth(44);
        line->addWidget(label, 0);
        editorLine->addWidget(row, 0);
        return std::make_pair(row, line);
    };

    auto nameField = addFieldLine(QStringLiteral("名称"));
    auto* name = new QLineEdit(nameField.first);
    name->setObjectName(QStringLiteral("vgmax-light-name"));
    name->setMinimumWidth(0);
    name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    nameField.second->addWidget(name, 1);
    state->light.name = name;

    auto typeField = addFieldLine(QStringLiteral("类型"));
    auto* type = new QComboBox(typeField.first);
    type->setObjectName(QStringLiteral("vgmax-light-type"));
    type->addItem(QStringLiteral("场景定向光"), 0);
    type->addItem(QStringLiteral("随相机头灯"), 1);
    type->addItem(QStringLiteral("空间点光源"), 2);
    type->setMinimumWidth(0);
    type->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    typeField.second->addWidget(type, 1);
    state->light.type = type;

    auto intensityField = addFieldLine(QStringLiteral("强度"));
    auto* intensity = new QSlider(Qt::Horizontal, intensityField.first);
    intensity->setObjectName(QStringLiteral("vgmax-light-intensity"));
    intensity->setRange(0, 200);
    intensity->setValue(30);
    auto* intensityValue = new QLabel(QStringLiteral("0.30"), intensityField.first);
    intensityValue->setObjectName(QStringLiteral("vgmax-light-intensity-value"));
    intensityValue->setMinimumWidth(34);
    intensityValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    intensityField.second->addWidget(intensity, 1);
    intensityField.second->addWidget(intensityValue, 0);
    state->light.intensity = intensity;
    state->light.intensityValue = intensityValue;

    auto colorField = addFieldLine(QStringLiteral("颜色"));
    ColorRowRefs colorRefs;
    auto* colorSwatch = new QLabel(colorField.first);
    colorSwatch->setObjectName(QStringLiteral("vgmax-light-color-swatch"));
    colorSwatch->setFixedSize(24, 16);
    colorSwatch->setAttribute(Qt::WA_StyledBackground, true);
    auto* colorHex = new QLabel(colorField.first);
    colorHex->setObjectName(QStringLiteral("vgmax-light-color-hex"));
    colorHex->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    colorHex->setStyleSheet(QStringLiteral(
        "QLabel{background:%1;color:%2;border:1px solid %3;border-radius:2px;"
        "padding:1px 6px;font-family:%4;}")
        .arg(Hex(IndustrialDarkTokens().inputSurface), Hex(IndustrialDarkTokens().text),
            Hex(IndustrialDarkTokens().divider), IndustrialDarkTokens().monoFamily));
    auto* colorButton = AddCompactButton(colorField.first, QStringLiteral("选择…"),
        QStringLiteral("vgmax-light-color"));
    colorButton->setFixedWidth(52);
    colorField.second->addWidget(colorSwatch, 0);
    colorField.second->addWidget(colorHex, 1);
    colorField.second->addWidget(colorButton, 0);
    colorRefs.swatch = colorSwatch;
    colorRefs.hex = colorHex;
    colorRefs.button = colorButton;
    state->light.color = colorRefs;

    auto addSliderField = [&](const QString& labelText, const QString& sliderName,
                              const QString& valueName, int minimum, int maximum,
                              int initial) {
        auto field = addFieldLine(labelText);
        auto* slider = new QSlider(Qt::Horizontal, field.first);
        slider->setObjectName(sliderName);
        slider->setRange(minimum, maximum);
        slider->setValue(initial);
        auto* value = new QLabel(QStringLiteral("%1°").arg(initial), field.first);
        value->setObjectName(valueName);
        value->setMinimumWidth(38);
        value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        field.second->addWidget(slider, 1);
        field.second->addWidget(value, 0);
        return std::make_tuple(slider, value);
    };
    auto azimuthField = addSliderField(QStringLiteral("方位角"),
        QStringLiteral("vgmax-light-azimuth-slider"),
        QStringLiteral("vgmax-light-azimuth-value"), 0, 360, 45);
    auto elevationField = addSliderField(QStringLiteral("仰角"),
        QStringLiteral("vgmax-light-elevation-slider"),
        QStringLiteral("vgmax-light-elevation-value"), -80, 80, 35);
    state->light.azimuth = std::get<0>(azimuthField);
    state->light.azimuthValue = std::get<1>(azimuthField);
    state->light.elevation = std::get<0>(elevationField);
    state->light.elevationValue = std::get<1>(elevationField);
    // 弹窗纵向留白由卡片吸收；提示放在编辑区底部，避免大块空洞。
    editorLine->addStretch(1);
    auto* editorHint = new QLabel(
        QStringLiteral("默认头灯跟随相机；其余灯按方位/仰角定位，删除后可用预设恢复。"),
        editorCard);
    editorHint->setWordWrap(true);
    editorHint->setProperty("auxStatus", true);
    editorLine->addWidget(editorHint, 0);

    auto* ambientCard = AddCard(root, page, QStringLiteral("vgmax-light-card-ambient"));
    auto* ambientRow = new QWidget(ambientCard);
    auto* ambientLine = new QHBoxLayout(ambientRow);
    ambientLine->setContentsMargins(0, 0, 0, 0);
    ambientLine->setSpacing(6);
    ambientLine->addWidget(MutedLabel(ambientRow, QStringLiteral("环境光")), 0);
    auto* ambientSwatch = new QLabel(ambientRow);
    ambientSwatch->setObjectName(QStringLiteral("vgmax-light-ambient-color-swatch"));
    ambientSwatch->setFixedSize(24, 16);
    ambientSwatch->setAttribute(Qt::WA_StyledBackground, true);
    auto* ambientHex = new QLabel(ambientRow);
    ambientHex->setObjectName(QStringLiteral("vgmax-light-ambient-color-hex"));
    ambientHex->setMinimumWidth(60);
    ambientHex->setStyleSheet(QStringLiteral(
        "QLabel{background:%1;color:%2;border:1px solid %3;border-radius:2px;"
        "padding:1px 6px;font-family:%4;}")
        .arg(Hex(IndustrialDarkTokens().inputSurface), Hex(IndustrialDarkTokens().text),
            Hex(IndustrialDarkTokens().divider), IndustrialDarkTokens().monoFamily));
    auto* ambientButton = AddCompactButton(ambientRow, QStringLiteral("选择…"),
        QStringLiteral("vgmax-light-ambient-color"));
    ambientButton->setFixedWidth(52);
    auto* ambientIntensity = new QSlider(Qt::Horizontal, ambientRow);
    ambientIntensity->setObjectName(QStringLiteral("vgmax-light-ambient-intensity"));
    ambientIntensity->setRange(0, 100);
    ambientIntensity->setValue(100);
    ambientIntensity->setFixedWidth(84);
    auto* ambientValue = new QLabel(QStringLiteral("1.00"), ambientRow);
    ambientValue->setObjectName(QStringLiteral("vgmax-light-ambient-intensity-value"));
    ambientValue->setMinimumWidth(34);
    ambientValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    ambientLine->addWidget(ambientSwatch, 0);
    ambientLine->addWidget(ambientHex, 1);
    ambientLine->addWidget(ambientButton, 0);
    ambientLine->addWidget(MutedLabel(ambientRow, QStringLiteral("强度")), 0);
    ambientLine->addWidget(ambientIntensity, 0);
    ambientLine->addWidget(ambientValue, 0);
    ambientCard->layout()->addWidget(ambientRow);
    state->light.ambientColor.swatch = ambientSwatch;
    state->light.ambientColor.hex = ambientHex;
    state->light.ambientColor.button = ambientButton;
    state->light.ambientIntensity = ambientIntensity;
    state->light.ambientIntensityValue = ambientValue;

    auto* presetCard = AddCard(root, page, QStringLiteral("vgmax-light-card-presets"));
    auto* presetRow = new QWidget(presetCard);
    auto* presetLine = new QHBoxLayout(presetRow);
    presetLine->setContentsMargins(0, 0, 0, 0);
    presetLine->setSpacing(6);
    presetLine->addWidget(MutedLabel(presetRow, QStringLiteral("预设")), 0);
    const char* presetLabels[] = {"三点", "顶光", "柔和"};
    const char* presetNames[] = {"vgmax-light-preset-three-point",
        "vgmax-light-preset-top", "vgmax-light-preset-soft"};
    const char* presets[] = {"three-point", "top", "soft"};
    for (int index = 0; index < 3; ++index) {
        auto* button = AddCompactButton(presetRow, QString::fromUtf8(presetLabels[index]),
            QString::fromLatin1(presetNames[index]));
        button->setMinimumWidth(0);
        button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        presetLine->addWidget(button, 1);
        state->light.presets[index] = button;
        QObject::connect(button, &QPushButton::clicked, page,
            [state, preset = QString::fromLatin1(presets[index])] {
                if (!state) return;
                state->controller.ApplyPreset(preset);
                TouchPolling(state);
                if (state->window) SyncLightPage(*state->window, state);
                ScheduleTreeRefresh(state);
            });
    }
    presetCard->layout()->addWidget(presetRow);

    auto* scopeRow = new QWidget(page);
    auto* scopeLine = new QHBoxLayout(scopeRow);
    scopeLine->setContentsMargins(0, 0, 0, 0);
    scopeLine->setSpacing(6);
    auto* applyAll = new VgmaxLightCheckBox(QStringLiteral("应用到全部视图（切片仅影响 3D 叠加）"),
        scopeRow);
    applyAll->setObjectName(QStringLiteral("vgmax-light-apply-all-views"));
    applyAll->setCursor(Qt::PointingHandCursor);
    scopeLine->addWidget(applyAll, 0);
    scopeLine->addStretch(1);
    root->addWidget(scopeRow, 0);
    state->light.applyAll = applyAll;

    auto* status = new QLabel(page);
    status->setObjectName(QStringLiteral("vgmax-light-status"));
    status->setProperty("auxStatus", true);
    status->setWordWrap(true);
    root->addWidget(status, 0);
    state->light.status = status;

    QObject::connect(name, &QLineEdit::editingFinished, page, [state] {
        if (!state || state->syncing) return;
        if (!state->light.page || !state->light.page->isVisible()) return;
        const QString id = state->controller.SelectedLightId();
        if (id.isEmpty() || !state->light.name) return;
        if (state->light.name->text().trimmed().isEmpty()) {
            if (const auto* entry = state->controller.FindLight(id))
                state->light.name->setText(entry->name);
            return;
        }
        state->controller.SetLightName(id, state->light.name->text());
        TouchPolling(state);
        if (state->window) SyncLightPage(*state->window, state);
        ScheduleTreeRefresh(state);
    });
    QObject::connect(type, QOverload<int>::of(&QComboBox::currentIndexChanged), page,
        [state](int index) {
            if (!state || state->syncing) return;
            const QString id = state->controller.SelectedLightId();
            if (id.isEmpty()) return;
            const auto* entry = state->controller.FindLight(id);
            if (entry && entry->isDefault) return;
            state->controller.SetLightKind(id, KindFromIndex(index));
            TouchPolling(state);
            if (state->window) SyncLightPage(*state->window, state);
            ScheduleTreeRefresh(state);
        });
    QObject::connect(intensity, &QSlider::valueChanged, page, [state](int value) {
        if (!state || state->syncing) return;
        const QString id = state->controller.SelectedLightId();
        if (id.isEmpty()) return;
        if (state->light.intensityValue)
            state->light.intensityValue->setText(QString::number(value / 100.0, 'f', 2));
        state->controller.SetLightIntensity(id, value / 100.0);
        TouchPolling(state);
    });
    QObject::connect(intensity, &QSlider::sliderReleased, page, [state] {
        ScheduleTreeRefresh(state);
    });
    const auto applyDirection = [state] {
        if (!state || state->syncing) return;
        const QString id = state->controller.SelectedLightId();
        if (id.isEmpty() || !state->light.azimuth || !state->light.elevation) return;
        const int azimuth = state->light.azimuth->value();
        const int elevation = state->light.elevation->value();
        if (state->light.azimuthValue)
            state->light.azimuthValue->setText(QStringLiteral("%1°").arg(azimuth));
        if (state->light.elevationValue)
            state->light.elevationValue->setText(QStringLiteral("%1°").arg(elevation));
        state->controller.SetLightDirection(id, azimuth, elevation);
        TouchPolling(state);
    };
    QObject::connect(state->light.azimuth, &QSlider::valueChanged, page,
        [applyDirection](int) { applyDirection(); });
    QObject::connect(state->light.elevation, &QSlider::valueChanged, page,
        [applyDirection](int) { applyDirection(); });
    QObject::connect(state->light.azimuth, &QSlider::sliderReleased, page, [state] {
        ScheduleTreeRefresh(state);
    });
    QObject::connect(state->light.elevation, &QSlider::sliderReleased, page, [state] {
        ScheduleTreeRefresh(state);
    });
    QObject::connect(colorButton, &QPushButton::clicked, page, [state] {
        if (!state) return;
        auto* window = state->window.data();
        const QString id = state->controller.SelectedLightId();
        const auto* entry = id.isEmpty() ? nullptr : state->controller.FindLight(id);
        if (!window || !entry) return;
        VgmaxColorPicker::ShowFor(window, entry->color, false,
            [state, id](const QColor& chosen) {
                if (!state) return;
                state->controller.SetLightColor(id, chosen);
                if (state->window) SyncLightPage(*state->window, state);
                ScheduleTreeRefresh(state);
            });
    });
    QObject::connect(ambientButton, &QPushButton::clicked, page, [state] {
        if (!state) return;
        auto* window = state->window.data();
        if (!window) return;
        VgmaxColorPicker::ShowFor(window, state->controller.AmbientColor(), false,
            [state](const QColor& chosen) {
                if (!state) return;
                state->controller.SetAmbientColor(chosen);
                if (state->window) SyncLightPage(*state->window, state);
            });
    });
    QObject::connect(ambientIntensity, &QSlider::valueChanged, page, [state](int value) {
        if (!state || state->syncing) return;
        if (state->light.ambientIntensityValue)
            state->light.ambientIntensityValue->setText(
                QString::number(value / 100.0, 'f', 2));
        state->controller.SetAmbientIntensity(value / 100.0);
        TouchPolling(state);
    });
    QObject::connect(applyAll, &QCheckBox::toggled, page, [state](bool checked) {
        if (!state || state->syncing) return;
        state->controller.SetApplyToAllViews(checked);
        TouchPolling(state);
        if (state->window) SyncLightPage(*state->window, state);
    });
    QObject::connect(add, &QPushButton::clicked, page, [state] {
        if (!state) return;
        state->controller.AddLight(QString());
        TouchPolling(state);
        if (state->window) SyncLightPage(*state->window, state);
        ScheduleTreeRefresh(state);
    });
    QObject::connect(remove, &QPushButton::clicked, page, [state] {
        if (!state) return;
        const QString id = state->controller.SelectedLightId();
        if (id.isEmpty()) return;
        if (state->controller.DeleteLight(id)) {
            TouchPolling(state);
            if (state->window) SyncLightPage(*state->window, state);
            ScheduleTreeRefresh(state);
        }
    });
    return page;
}

QString CameraSubtitle(const CameraBookmark& bookmark)
{
    QString text = bookmark.pose.isParallel ? QStringLiteral("平行正交") : QStringLiteral("透视");
    text += QStringLiteral(" · %1°").arg(QString::number(bookmark.pose.viewAngle, 'f', 0));
    if (bookmark.isActive) text += QStringLiteral(" · 已激活");
    return text;
}

QString LightSubtitle(const SceneLightEntry& entry)
{
    QString text = KindLabel(entry.kind);
    text += QStringLiteral(" · %1").arg(QString::number(entry.intensity, 'f', 2));
    if (entry.isDefault) text += QStringLiteral(" · 默认");
    return text;
}

void AppendSceneDeviceChildren(QJsonObject& parentNode, const QString& kind,
    const QString& activeSourceId, const QJsonArray& children)
{
    Q_UNUSED(kind);
    parentNode["children"] = children;
    if (!activeSourceId.isEmpty()) parentNode["sourceDatasetId"] = activeSourceId;
}

bool HandleSceneDeviceExtensionState(TestWindow& window, const QString& state)
{
    if (state == QLatin1String("vgmax-scene-camera")) {
        ShowSceneCameraDialog(window);
        return true;
    }
    if (state == QLatin1String("vgmax-scene-light")) {
        ShowSceneLightingDialog(window);
        return true;
    }
    if (state == QLatin1String("vgmax-scene-camera-ortho")) {
        ShowSceneCameraDialog(window);
        if (auto* button = window.findChild<QPushButton*>(
                QStringLiteral("vgmax-camera-projection-ortho")))
            button->click();
        return true;
    }
    if (state == QLatin1String("vgmax-scene-camera-views")) {
        ShowSceneCameraDialog(window);
        if (auto* button = window.findChild<QPushButton*>(
                QStringLiteral("vgmax-camera-view-iso")))
            button->click();
        return true;
    }
    if (state == QLatin1String("vgmax-scene-light-picker")) {
        ShowSceneLightingDialog(window);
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

void AppendSceneDeviceNodes(QJsonArray& rootChildren, const QString& activeSourceId,
    SceneDeviceModel* model, SessionRuntime* runtime)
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
        {"ref", ""},
        {"selectable", true},
    };
    QJsonObject light{
        {"id", "scene:light"},
        {"kind", "light"},
        {"title", "灯光"},
        {"subtitle", "主三维标准暗房灯组与环境光"},
        {"ref", ""},
        {"selectable", true},
    };
    if (model && runtime) {
        const auto* deviceState = model->GetState(runtime);
        if (deviceState) {
            QJsonArray cameraChildren;
            int activeCameras = 0;
            for (const auto& bookmark : deviceState->cameras) {
                QJsonObject child{
                    {"id", bookmark.id},
                    {"kind", "camera"},
                    {"title", bookmark.name},
                    {"subtitle", CameraSubtitle(bookmark)},
                    {"ref", ""},
                    {"selectable", true},
                };
                if (!activeSourceId.isEmpty())
                    child["sourceDatasetId"] = activeSourceId;
                cameraChildren.append(child);
                if (bookmark.isActive) ++activeCameras;
            }
            AppendSceneDeviceChildren(camera, QStringLiteral("camera"), activeSourceId,
                cameraChildren);
            camera["subtitle"] = QStringLiteral("主三维投影 · %1 个机位%2")
                .arg(deviceState->cameras.size())
                .arg(activeCameras > 0 ? QStringLiteral(" · 已激活") : QString());

            QJsonArray lightChildren;
            int enabled = 0;
            for (const auto& entry : deviceState->lights) {
                QJsonObject child{
                    {"id", entry.id},
                    {"kind", "light"},
                    {"title", entry.name},
                    {"subtitle", LightSubtitle(entry)},
                    {"ref", ""},
                    {"selectable", true},
                    {"isVisible", entry.isEnabled},
                };
                if (!activeSourceId.isEmpty())
                    child["sourceDatasetId"] = activeSourceId;
                lightChildren.append(child);
                if (entry.isEnabled) ++enabled;
            }
            AppendSceneDeviceChildren(light, QStringLiteral("light"), activeSourceId,
                lightChildren);
            light["subtitle"] = QStringLiteral("主三维标准暗房灯组 · %1 盏%2")
                .arg(deviceState->lights.size())
                .arg(deviceState->applyToAllViews ? QStringLiteral(" · 全部视图")
                                                  : QString());
            if (!deviceState->lights.isEmpty()) {
                const int total = deviceState->lights.size();
                light["isVisible"] = enabled > 0;
                light["checkState"] = enabled == 0 ? 0 : enabled == total ? 2 : 1;
            }
        }
    }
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
    if (!state) return;
    if (state->pollTimer) state->pollTimer->stop();
    state->controller.RestoreDefaultLights();
    if (auto* dialog = window.findChild<QWidget*>(QStringLiteral("vgmaxSceneCameraDialog")))
        dialog->hide();
    if (auto* dialog = window.findChild<QWidget*>(QStringLiteral("vgmaxSceneLightingDialog")))
        dialog->hide();
}

void WireSceneDevices(TestWindow& window)
{
    if (window.findChild<QWidget*>(QStringLiteral("vgmaxSceneCameraDialog"))) return;
    auto state = std::make_shared<SceneDeviceState>();
    state->window = &window;
    state->model = SceneDeviceModel::Active();
    SceneDeviceStates().insert(&window, state);

    state->controller.SetModel(state->model);
    state->controller.SetRuntimeResolver([&window] {
        // 空 source 由 TestWindow 解析为当前活动运行时。
        return window.RuntimeForSource(QString());
    });
    state->controller.SetRendererResolver([&window](const QString& viewId) {
        return window.GetRenderer(viewId);
    });
    state->controller.SetPresentationRevisionResolver([&window](const QString& viewId) {
        auto session = window.GetSession();
        if (!session) return quint64(0);
        const auto scene = session->GetSceneViewState({viewId.toStdString()});
        return scene ? scene->presentationRevision : quint64(0);
    });

    auto* timer = new QTimer(&window);
    timer->setObjectName(QStringLiteral("vgmaxSceneDevicePoll"));
    timer->setInterval(250);
    state->pollTimer = timer;
    QObject::connect(timer, &QTimer::timeout, &window, [state] {
        if (!state) return;
        if (!state->window) return;
        SyncCameraPage(*state->window, state);
        SyncLightPage(*state->window, state);
        const bool cameraVisible = state->camera.page && state->camera.page->isVisible();
        const bool lightVisible = state->light.page && state->light.page->isVisible();
        if (!cameraVisible && !lightVisible && state->lastAction.elapsed() > 2000)
            state->pollTimer->stop();
    });
    if (state->model) {
        state->model->SetRuntimeRemovedHandler([state](SessionRuntime* runtime) {
            const bool current = state->controller.Runtime() == runtime;
            state->controller.ForgetRuntime(runtime);
            if (current && state->pollTimer) state->pollTimer->stop();
        });
    }

    auto* cameraDialog = new SceneCameraDialog(BuildCameraPage(window, state), &window);
    cameraDialog->hide();
    auto* lightDialog = new SceneLightingDialog(BuildLightPage(window, state), &window);
    lightDialog->hide();

    cameraDialog->onShown = [state] {
        if (!state || !state->window) return;
        TouchPolling(state);
        SyncCameraPage(*state->window, state);
    };
    cameraDialog->onHidden = [state] {
        if (!state) return;
        TouchPolling(state);
    };
    lightDialog->onShown = [state] {
        if (!state || !state->window) return;
        TouchPolling(state);
        SyncLightPage(*state->window, state);
    };
    lightDialog->onHidden = [state] {
        if (!state) return;
        TouchPolling(state);
    };

    auto* update = cameraDialog->AddFooterButton(QStringLiteral("更新当前机位"), true,
        QStringLiteral("vgmax-camera-update"));
    auto* save = cameraDialog->AddFooterButton(QStringLiteral("保存为新机位"), false,
        QStringLiteral("vgmax-camera-save-new"));
    auto* closeCamera = cameraDialog->AddFooterButton(QStringLiteral("关闭"), false,
        QStringLiteral("vgmax-camera-close"));
    QObject::connect(update, &QPushButton::clicked, cameraDialog, [state, cameraDialog] {
        if (!state || !state->window) return;
        const QString id = state->controller.SelectedCameraId();
        if (!id.isEmpty() && state->controller.UpdateBookmark(id)) {
            SyncCameraPage(*state->window, state);
            cameraDialog->SetStatus(QStringLiteral("已更新当前机位。"), false);
            ScheduleTreeRefresh(state);
        }
    });
    QObject::connect(save, &QPushButton::clicked, cameraDialog, [state, cameraDialog] {
        if (!state || !state->window) return;
        state->controller.AddBookmark(QString());
        SyncCameraPage(*state->window, state);
        cameraDialog->SetStatus(QStringLiteral("已保存为新机位。"), false);
        ScheduleTreeRefresh(state);
    });
    QObject::connect(closeCamera, &QPushButton::clicked, cameraDialog, &QDialog::close);

    auto* closeLight = lightDialog->AddFooterButton(QStringLiteral("关闭"), false,
        QStringLiteral("vgmax-light-close"));
    auto* apply = lightDialog->AddFooterButton(QStringLiteral("应用"), true,
        QStringLiteral("vgmax-light-apply"));
    QObject::connect(closeLight, &QPushButton::clicked, lightDialog, &QDialog::close);
    QObject::connect(apply, &QPushButton::clicked, lightDialog, [state, lightDialog] {
        if (!state || !state->window) return;
        state->controller.EnsureLights();
        SyncLightPage(*state->window, state);
        lightDialog->SetStatus(
            state->controller.ApplyToAllViews()
                ? QStringLiteral("灯光已应用到全部视图。")
                : QStringLiteral("灯光已应用到主三维视图。"),
            false);
    });

    if (auto* browser = window.GetObjectBrowser()) {
        TestWindow* windowPtr = &window;
        SceneDeviceModel* model = state->model;
        browser->onAppendSceneDeviceNodes = [windowPtr, model](QJsonArray& rootChildren,
                                                               const QString& activeSourceId) {
            SessionRuntime* runtime = windowPtr
                ? windowPtr->RuntimeForSource(activeSourceId) : nullptr;
            AppendSceneDeviceNodes(rootChildren, activeSourceId, model, runtime);
        };
        browser->onSceneDeviceActivate = [state](const QString& kind, const QString& id) {
            if (!state || !state->window) return;
            auto* window = state->window.data();
            if (kind == QLatin1String("camera")) {
                ShowSceneCameraDialog(*window);
                bool applied = false;
                if (const auto* cameras = state->controller.Cameras()) {
                    for (const auto& bookmark : *cameras)
                        if (bookmark.id == id) {
                            state->controller.ApplyBookmark(id);
                            applied = true;
                            break;
                        }
                }
                TouchPolling(state);
                SyncCameraPage(*window, state);
                if (applied) ScheduleTreeRefresh(state);
            } else if (kind == QLatin1String("light")) {
                ShowSceneLightingDialog(*window);
                if (state->controller.FindLight(id))
                    state->controller.SelectLight(id);
                TouchPolling(state);
                SyncLightPage(*window, state);
            }
        };
        browser->onSceneDeviceVisibility = [state](const QString& kind, const QString& id,
                                                    bool visible) {
            if (!state || !state->window) return;
            if (kind != QLatin1String("light")) return;
            if (id == QLatin1String("scene:light")) {
                if (const auto* lights = state->controller.Lights()) {
                    QStringList ids;
                    for (const auto& entry : *lights) ids.append(entry.id);
                    for (const auto& lightId : ids)
                        state->controller.SetLightEnabled(lightId, visible);
                }
                SyncLightPage(*state->window, state);
                ScheduleTreeRefresh(state);
                return;
            }
            if (!state->controller.FindLight(id)) return;
            state->controller.SetLightEnabled(id, visible);
            TouchPolling(state);
            SyncLightPage(*state->window, state);
            // 树端取消/勾选也要刷新目录缓存（isVisible/checkState），否则下一次弹窗
            // 复启用时 ObjectBrowser 认为投影未变，树复选框会停留在旧状态。
            ScheduleTreeRefresh(state);
        };
        browser->onContextMenuExtend = [state](QMenu& menu, const QJsonObject& node,
                                                const QStringList& selectedIds,
                                                const QString& sourceId) {
            Q_UNUSED(selectedIds);
            Q_UNUSED(sourceId);
            if (!state || !state->window) return;
            auto* window = state->window.data();
            const QString kind = node["kind"].toString();
            const QString id = node["id"].toString();
            const auto openCamera = [state, window] {
                ShowSceneCameraDialog(*window);
                TouchPolling(state);
                SyncCameraPage(*window, state);
            };
            const auto openLight = [state, window] {
                ShowSceneLightingDialog(*window);
                TouchPolling(state);
                SyncLightPage(*window, state);
            };
            if (kind == QLatin1String("camera")) {
                if (id == QLatin1String("scene:camera")) {
                    auto* addCamera = menu.addAction(QStringLiteral("新增相机"));
                    QObject::connect(addCamera, &QAction::triggered, &menu, [state] {
                        if (!state) return;
                        state->controller.AddBookmark(QString());
                        if (state->window) SyncCameraPage(*state->window, state);
                        ScheduleTreeRefresh(state);
                    });
                    auto* open = menu.addAction(QStringLiteral("打开相机窗口…"));
                    QObject::connect(open, &QAction::triggered, &menu, openCamera);
                    return;
                }
                const auto* bookmark = FindCameraById(state->controller, id);
                const bool isDefault = bookmark && bookmark->isDefault;
                auto* applyAction = menu.addAction(QStringLiteral("应用此机位"));
                QObject::connect(applyAction, &QAction::triggered, &menu, [state, id, openCamera] {
                    if (!state) return;
                    state->controller.ApplyBookmark(id);
                    openCamera();
                    ScheduleTreeRefresh(state);
                });
                auto* updateAction = menu.addAction(QStringLiteral("更新当前机位"));
                QObject::connect(updateAction, &QAction::triggered, &menu, [state, id] {
                    if (!state) return;
                    state->controller.UpdateBookmark(id);
                    if (state->window) SyncCameraPage(*state->window, state);
                    ScheduleTreeRefresh(state);
                });
                auto* rename = menu.addAction(QStringLiteral("重命名…"));
                QObject::connect(rename, &QAction::triggered, &menu, [state, id, openCamera] {
                    if (!state) return;
                    state->controller.SelectCamera(id);
                    openCamera();
                    if (auto* edit = state->window
                            ? state->window->findChild<QLineEdit*>(
                                  QStringLiteral("vgmax-camera-name"))
                            : nullptr) {
                        edit->setFocus();
                        edit->selectAll();
                    }
                });
                auto* remove = menu.addAction(QStringLiteral("删除"));
                remove->setEnabled(!isDefault);
                QObject::connect(remove, &QAction::triggered, &menu, [state, id] {
                    if (!state) return;
                    if (state->controller.DeleteBookmark(id)) {
                        if (state->window) SyncCameraPage(*state->window, state);
                        ScheduleTreeRefresh(state);
                    }
                });
                return;
            }
            if (kind == QLatin1String("light")) {
                if (id == QLatin1String("scene:light")) {
                    auto* addLight = menu.addAction(QStringLiteral("新增灯光"));
                    QObject::connect(addLight, &QAction::triggered, &menu, [state] {
                        if (!state) return;
                        state->controller.AddLight(QString());
                        if (state->window) SyncLightPage(*state->window, state);
                        ScheduleTreeRefresh(state);
                    });
                    auto* open = menu.addAction(QStringLiteral("打开灯光窗口…"));
                    QObject::connect(open, &QAction::triggered, &menu, openLight);
                    menu.addSeparator();
                    auto* presetMenu = menu.addMenu(QStringLiteral("预设"));
                    const auto addPreset = [state, &menu, presetMenu](const QString& label,
                                                                     const QString& preset) {
                        // 外层闭包非 mutable，state 为 const；按值拷贝成非 const 局部，
                        // 再交给内层 action 闭包按值捕获，避免 nested lambda 的限定丢失。
                        std::shared_ptr<SceneDeviceState> stateCopy = state;
                        QString presetCopy = preset;
                        auto* action = presetMenu->addAction(label);
                        QObject::connect(action, &QAction::triggered, &menu,
                            [stateCopy, presetCopy] {
                                if (!stateCopy) return;
                                stateCopy->controller.ApplyPreset(presetCopy);
                                if (stateCopy->window)
                                    SyncLightPage(*stateCopy->window, stateCopy);
                                ScheduleTreeRefresh(stateCopy);
                            });
                    };
                    addPreset(QStringLiteral("三点"), QStringLiteral("three-point"));
                    addPreset(QStringLiteral("顶光"), QStringLiteral("top"));
                    addPreset(QStringLiteral("柔和"), QStringLiteral("soft"));
                    menu.addSeparator();
                    auto* enableAll = menu.addAction(QStringLiteral("全部开启"));
                    QObject::connect(enableAll, &QAction::triggered, &menu, [state] {
                        if (!state) return;
                        if (const auto* lights = state->controller.Lights()) {
                            QStringList ids;
                            for (const auto& entry : *lights) ids.append(entry.id);
                            for (const auto& lightId : ids)
                                state->controller.SetLightEnabled(lightId, true);
                        }
                        if (state->window) SyncLightPage(*state->window, state);
                        ScheduleTreeRefresh(state);
                    });
                    auto* disableAll = menu.addAction(QStringLiteral("全部关闭"));
                    QObject::connect(disableAll, &QAction::triggered, &menu, [state] {
                        if (!state) return;
                        if (const auto* lights = state->controller.Lights()) {
                            QStringList ids;
                            for (const auto& entry : *lights) ids.append(entry.id);
                            for (const auto& lightId : ids)
                                state->controller.SetLightEnabled(lightId, false);
                        }
                        if (state->window) SyncLightPage(*state->window, state);
                        ScheduleTreeRefresh(state);
                    });
                    return;
                }
                const auto* entry = state->controller.FindLight(id);
                if (!entry) return;
                auto* toggle = menu.addAction(entry->isEnabled ? QStringLiteral("关闭")
                                                               : QStringLiteral("开启"));
                QObject::connect(toggle, &QAction::triggered, &menu, [state, id, openLight] {
                    if (!state) return;
                    const auto* current = state->controller.FindLight(id);
                    if (!current) return;
                    state->controller.SetLightEnabled(id, !current->isEnabled);
                    openLight();
                    ScheduleTreeRefresh(state);
                });
                auto* rename = menu.addAction(QStringLiteral("重命名…"));
                QObject::connect(rename, &QAction::triggered, &menu, [state, id, openLight] {
                    if (!state) return;
                    state->controller.SelectLight(id);
                    openLight();
                    if (auto* edit = state->window
                            ? state->window->findChild<QLineEdit*>(
                                  QStringLiteral("vgmax-light-name"))
                            : nullptr) {
                        edit->setFocus();
                        edit->selectAll();
                    }
                });
                auto* remove = menu.addAction(QStringLiteral("删除"));
                remove->setEnabled(!entry->isDefault);
                QObject::connect(remove, &QAction::triggered, &menu, [state, id] {
                    if (!state) return;
                    if (state->controller.DeleteLight(id)) {
                        if (state->window) SyncLightPage(*state->window, state);
                        ScheduleTreeRefresh(state);
                    }
                });
            }
        };
    }
    RegisterExtensionStateHandler(HandleSceneDeviceExtensionState);
}
}
