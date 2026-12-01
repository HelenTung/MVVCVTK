// 测试用途：Stage-15.3 Lane B：相机/灯光真实 VTK 状态控制器实现。
#include "CameraLightController.h"
#include "VgmaxDialog.h"
#include <vtkCamera.h>
#include <vtkLightCollection.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>
#include <algorithm>
#include <cmath>

namespace Manual {
namespace {
constexpr double kPi = 3.14159265358979323846;

double RoleIntensity(int role)
{
    // 四灯合计约 1.1：保持宿主默认头灯为底光，主灯/补光/轮廓光只做暗房塑形，
    // 避免叠加后体渲染过曝。
    switch (role) {
    case CameraLightController::KeyLight: return 0.30;
    case CameraLightController::FillLight: return 0.12;
    case CameraLightController::RimLight: return 0.15;
    case CameraLightController::HeadLight: return 0.55;
    default: return 0.0;
    }
}

void SetVector(double target[3], double x, double y, double z)
{
    target[0] = x;
    target[1] = y;
    target[2] = z;
}

bool Normalize(double value[3])
{
    const double length = std::sqrt(value[0] * value[0] + value[1] * value[1]
        + value[2] * value[2]);
    if (!(length > 1e-12) || !std::isfinite(length)) return false;
    value[0] /= length;
    value[1] /= length;
    value[2] /= length;
    return true;
}
}

void CameraLightController::SetRenderer(vtkRenderer* renderer)
{
    if (m_renderer == renderer) return;
    if (m_renderer) {
        for (int role = 0; role < LightRoleCount; ++role)
            if (m_owned[role] && m_lights[role]) m_renderer->RemoveLight(m_lights[role]);
    }
    m_renderer = renderer;
    for (int role = 0; role < LightRoleCount; ++role) {
        m_lights[role] = vtkSmartPointer<vtkLight>();
        m_owned[role] = false;
    }
}

bool CameraLightController::IsParallelProjection() const
{
    auto* camera = m_renderer ? m_renderer->GetActiveCamera() : nullptr;
    return camera && camera->GetParallelProjection() != 0;
}

void CameraLightController::SetParallelProjection(bool parallel)
{
    auto* camera = m_renderer ? m_renderer->GetActiveCamera() : nullptr;
    if (!camera) return;
    camera->SetParallelProjection(parallel);
    if (parallel) {
        double center[3];
        double radius = 1.0;
        SceneCenter(center, radius);
        camera->SetParallelScale(radius);
    }
    m_renderer->ResetCameraClippingRange();
    Render();
}

void CameraLightController::ApplyStandardView(StandardView view)
{
    auto* camera = m_renderer ? m_renderer->GetActiveCamera() : nullptr;
    if (!camera) return;
    double center[3];
    double radius = 1.0;
    SceneCenter(center, radius);
    const double distance = std::max(radius * 2.8, 1.0);
    double direction[3];
    double up[3];
    switch (view) {
    case ViewFront: SetVector(direction, 0.0, -1.0, 0.0); SetVector(up, 0.0, 0.0, 1.0); break;
    case ViewBack: SetVector(direction, 0.0, 1.0, 0.0); SetVector(up, 0.0, 0.0, 1.0); break;
    case ViewLeft: SetVector(direction, -1.0, 0.0, 0.0); SetVector(up, 0.0, 0.0, 1.0); break;
    case ViewRight: SetVector(direction, 1.0, 0.0, 0.0); SetVector(up, 0.0, 0.0, 1.0); break;
    case ViewTop: SetVector(direction, 0.0, 0.0, 1.0); SetVector(up, 0.0, 1.0, 0.0); break;
    case ViewBottom: SetVector(direction, 0.0, 0.0, -1.0); SetVector(up, 0.0, 1.0, 0.0); break;
    case ViewIsometric: SetVector(direction, 1.0, -1.0, 1.0); SetVector(up, 0.0, 0.0, 1.0); break;
    default: SetVector(direction, 0.0, -1.0, 0.0); SetVector(up, 0.0, 0.0, 1.0); break;
    }
    Normalize(direction);
    camera->SetFocalPoint(center);
    camera->SetPosition(center[0] + direction[0] * distance,
        center[1] + direction[1] * distance, center[2] + direction[2] * distance);
    camera->SetViewUp(up);
    camera->OrthogonalizeViewUp();
    if (camera->GetParallelProjection()) camera->SetParallelScale(radius);
    m_renderer->ResetCameraClippingRange();
    Render();
}

void CameraLightController::ResetCamera()
{
    if (!m_renderer) return;
    m_renderer->ResetCamera();
    m_renderer->ResetCameraClippingRange();
    Render();
}

void CameraLightController::SetFocalPoint(double x, double y, double z)
{
    auto* camera = m_renderer ? m_renderer->GetActiveCamera() : nullptr;
    if (!camera) return;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
    camera->SetFocalPoint(x, y, z);
    m_renderer->ResetCameraClippingRange();
    Render();
}

void CameraLightController::GetFocalPoint(double point[3]) const
{
    if (!point) return;
    auto* camera = m_renderer ? m_renderer->GetActiveCamera() : nullptr;
    if (camera) {
        camera->GetFocalPoint(point);
        return;
    }
    SetVector(point, 0.0, 0.0, 0.0);
}

void CameraLightController::EnsureLights()
{
    if (!m_renderer) return;
    if (!m_hasAmbientOriginal) {
        const double* ambient = m_renderer->GetAmbient();
        if (ambient) {
            m_ambientOriginal[0] = ambient[0];
            m_ambientOriginal[1] = ambient[1];
            m_ambientOriginal[2] = ambient[2];
            // 环境光色块从渲染器当前值起步，首次接管不改变宿主默认环境光。
            m_ambient = QColor::fromRgbF(qBound(0.0, ambient[0], 1.0),
                qBound(0.0, ambient[1], 1.0), qBound(0.0, ambient[2], 1.0));
        }
        m_hasAmbientOriginal = true;
    }
    if (m_lights[HeadLight]) {
        ApplyAllLights();
        Render();
        return;
    }
    auto* lights = m_renderer->GetLights();
    vtkLight* existing = nullptr;
    if (lights && lights->GetNumberOfItems() > 0) {
        lights->InitTraversal();
        existing = lights->GetNextItem();
    }
    if (existing) {
        // 复用宿主默认头灯，避免同一视图出现两盏头灯造成过曝。
        m_lights[HeadLight] = existing;
        m_owned[HeadLight] = false;
        m_headOriginalIntensity = existing->GetIntensity();
        m_headOriginalSwitch = existing->GetSwitch();
        m_headOriginalType = existing->GetLightType();
        const double* diffuse = existing->GetDiffuseColor();
        const double* specular = existing->GetSpecularColor();
        for (int channel = 0; channel < 3; ++channel) {
            m_headOriginalDiffuse[channel] = diffuse ? diffuse[channel] : 1.0;
            m_headOriginalSpecular[channel] = specular ? specular[channel] : 1.0;
        }
    } else {
        auto head = vtkSmartPointer<vtkLight>::New();
        head->SetLightTypeToHeadlight();
        m_renderer->AddLight(head);
        m_lights[HeadLight] = head;
        m_owned[HeadLight] = true;
    }
    for (const int role : {KeyLight, FillLight, RimLight}) {
        auto light = vtkSmartPointer<vtkLight>::New();
        light->SetLightTypeToSceneLight();
        light->SetPositional(false);
        m_renderer->AddLight(light);
        m_lights[role] = light;
        m_owned[role] = true;
    }
    ApplyAllLights();
    Render();
}

bool CameraLightController::IsLightEnabled(int role) const
{
    if (role < 0 || role >= LightRoleCount) return false;
    return m_enabled[role];
}

void CameraLightController::SetLightEnabled(int role, bool enabled)
{
    if (role < 0 || role >= LightRoleCount) return;
    m_enabled[role] = enabled;
    ApplyLightState(role);
    Render();
}

QColor CameraLightController::LightColor(int role) const
{
    if (role < 0 || role >= LightRoleCount) return QColor();
    return m_colors[role];
}

void CameraLightController::SetLightColor(int role, const QColor& color)
{
    if (role < 0 || role >= LightRoleCount || !color.isValid()) return;
    m_colors[role] = color;
    ApplyLightState(role);
    Render();
}

void CameraLightController::SetAmbientColor(const QColor& color)
{
    if (!color.isValid()) return;
    m_ambient = color;
    if (m_renderer) {
        const auto ambient = VgmaxDialog::AuditColor(m_ambient);
        m_renderer->SetAmbient(ambient.redF(), ambient.greenF(), ambient.blueF());
    }
    Render();
}

void CameraLightController::SetKeyDirection(double azimuthDeg, double elevationDeg)
{
    if (!std::isfinite(azimuthDeg) || !std::isfinite(elevationDeg)) return;
    m_keyAzimuth = std::fmod(azimuthDeg, 360.0);
    if (m_keyAzimuth < 0.0) m_keyAzimuth += 360.0;
    m_keyElevation = std::clamp(elevationDeg, -89.0, 89.0);
    UpdateLightTransforms();
    Render();
}

void CameraLightController::Render()
{
    if (!m_renderer) return;
    if (auto* window = m_renderer->GetRenderWindow()) window->Render();
}

void CameraLightController::RestoreDefaultLights()
{
    if (!m_renderer) return;
    for (int role = 0; role < LightRoleCount; ++role)
        if (m_owned[role] && m_lights[role]) m_renderer->RemoveLight(m_lights[role]);
    if (m_lights[HeadLight] && !m_owned[HeadLight]) {
        m_lights[HeadLight]->SetIntensity(m_headOriginalIntensity);
        m_lights[HeadLight]->SetDiffuseColor(m_headOriginalDiffuse[0],
            m_headOriginalDiffuse[1], m_headOriginalDiffuse[2]);
        m_lights[HeadLight]->SetSpecularColor(m_headOriginalSpecular[0],
            m_headOriginalSpecular[1], m_headOriginalSpecular[2]);
        m_lights[HeadLight]->SetSwitch(m_headOriginalSwitch);
        if (m_headOriginalType == VTK_LIGHT_TYPE_HEADLIGHT)
            m_lights[HeadLight]->SetLightTypeToHeadlight();
        else if (m_headOriginalType == VTK_LIGHT_TYPE_CAMERA_LIGHT)
            m_lights[HeadLight]->SetLightTypeToCameraLight();
        else
            m_lights[HeadLight]->SetLightTypeToSceneLight();
    }
    if (m_hasAmbientOriginal)
        m_renderer->SetAmbient(m_ambientOriginal[0], m_ambientOriginal[1],
            m_ambientOriginal[2]);
    for (int role = 0; role < LightRoleCount; ++role) {
        m_lights[role] = vtkSmartPointer<vtkLight>();
        m_owned[role] = false;
    }
    m_hasAmbientOriginal = false;
    Render();
}

void CameraLightController::ApplyAllLights()
{
    if (!m_renderer) return;
    const auto ambient = VgmaxDialog::AuditColor(m_ambient);
    m_renderer->SetAmbient(ambient.redF(), ambient.greenF(), ambient.blueF());
    for (int role = 0; role < LightRoleCount; ++role) {
        if (!m_lights[role]) continue;
        if (role == HeadLight) {
            m_lights[role]->SetLightTypeToHeadlight();
        } else {
            m_lights[role]->SetLightTypeToSceneLight();
            m_lights[role]->SetPositional(false);
        }
        ApplyLightState(role);
    }
    UpdateLightTransforms();
}

void CameraLightController::ApplyLightState(int role)
{
    if (role < 0 || role >= LightRoleCount || !m_lights[role]) return;
    const auto color = VgmaxDialog::AuditColor(m_colors[role]);
    m_lights[role]->SetColor(color.redF(), color.greenF(), color.blueF());
    m_lights[role]->SetIntensity(RoleIntensity(role));
    m_lights[role]->SetSwitch(m_enabled[role]);
}

void CameraLightController::UpdateLightTransforms()
{
    if (!m_renderer) return;
    double center[3];
    double radius = 1.0;
    SceneCenter(center, radius);
    const double distance = std::max(radius * 3.0, 1.0);
    const auto place = [&](int role, double azimuth, double elevation) {
        if (!m_lights[role]) return;
        const double azimuthRad = azimuth * kPi / 180.0;
        const double elevationRad = elevation * kPi / 180.0;
        const double cosElevation = std::cos(elevationRad);
        m_lights[role]->SetPosition(center[0] + cosElevation * std::cos(azimuthRad) * distance,
            center[1] + cosElevation * std::sin(azimuthRad) * distance,
            center[2] + std::sin(elevationRad) * distance);
        m_lights[role]->SetFocalPoint(center);
    };
    place(KeyLight, m_keyAzimuth, m_keyElevation);
    place(FillLight, m_keyAzimuth + 135.0, 15.0);
    place(RimLight, m_keyAzimuth + 225.0, 60.0);
}

void CameraLightController::SceneCenter(double center[3], double& radius) const
{
    SetVector(center, 0.0, 0.0, 0.0);
    radius = 1.0;
    if (!m_renderer) return;
    double bounds[6];
    m_renderer->ComputeVisiblePropBounds(bounds);
    if (bounds[0] <= bounds[1] && bounds[2] <= bounds[3] && bounds[4] <= bounds[5]) {
        for (int axis = 0; axis < 3; ++axis)
            center[axis] = (bounds[axis * 2] + bounds[axis * 2 + 1]) * 0.5;
        const double dx = bounds[1] - bounds[0];
        const double dy = bounds[3] - bounds[2];
        const double dz = bounds[5] - bounds[4];
        radius = 0.5 * std::sqrt(dx * dx + dy * dy + dz * dz);
    } else if (auto* camera = m_renderer->GetActiveCamera()) {
        camera->GetFocalPoint(center);
        radius = camera->GetDistance();
    }
    if (!(radius > 1e-9) || !std::isfinite(radius)) radius = 1.0;
    for (int axis = 0; axis < 3; ++axis)
        if (!std::isfinite(center[axis])) center[axis] = 0.0;
}
}
