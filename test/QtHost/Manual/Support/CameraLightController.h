// 测试用途：Stage-15.3 Lane B 独占：主三维相机投影/视角/焦点与暗房灯组真实 VTK 控制器。
#pragma once
#include <QColor>
#include <vtkLight.h>
#include <vtkRenderer.h>
#include <vtkSmartPointer.h>

namespace Manual {
// 只操作当前 primary-3d 的 vtkCamera / vtkLight；不写 Host 视图状态、不新增协议。
class CameraLightController final {
public:
    enum LightRole {
        KeyLight = 0,
        FillLight = 1,
        RimLight = 2,
        HeadLight = 3,
        LightRoleCount = 4,
    };
    enum StandardView {
        ViewFront,
        ViewBack,
        ViewLeft,
        ViewRight,
        ViewTop,
        ViewBottom,
        ViewIsometric,
    };

    CameraLightController() = default;
    ~CameraLightController() = default;

    // 切换活动运行时/视图时重新挂接；旧渲染器上仅移除本控制器自己添加的灯。
    void SetRenderer(vtkRenderer* renderer);
    vtkRenderer* Renderer() const { return m_renderer.GetPointer(); }

    // 相机：投影、标准视角、焦点与复位。
    bool IsParallelProjection() const;
    void SetParallelProjection(bool parallel);
    void ApplyStandardView(StandardView view);
    void ResetCamera();
    void SetFocalPoint(double x, double y, double z);
    void GetFocalPoint(double point[3]) const;

    // 灯光：首次访问时在渲染器上建立主灯/补光/轮廓光/头灯四灯暗房灯组。
    void EnsureLights();
    bool IsLightEnabled(int role) const;
    void SetLightEnabled(int role, bool enabled);
    QColor LightColor(int role) const;
    void SetLightColor(int role, const QColor& color);
    QColor AmbientColor() const { return m_ambient; }
    void SetAmbientColor(const QColor& color);
    // 主灯方位角（绕世界 Z 轴，度）与仰角（相对世界 XY 平面，度）。
    void SetKeyDirection(double azimuthDeg, double elevationDeg);
    double KeyAzimuth() const { return m_keyAzimuth; }
    double KeyElevation() const { return m_keyElevation; }

    // 与 Host 渲染同线程：直接请求一次真实绘制。
    void Render();
    // 测试收口：移除本控制器添加的场景灯，并把借用的头灯/环境光恢复为接管前状态。
    void RestoreDefaultLights();

private:
    void ApplyAllLights();
    void ApplyLightState(int role);
    void UpdateLightTransforms();
    void SceneCenter(double center[3], double& radius) const;

    // 持有引用：活动运行时切换/销毁时旧渲染器仍可安全摘灯，不会留下悬空指针。
    vtkSmartPointer<vtkRenderer> m_renderer;
    vtkSmartPointer<vtkLight> m_lights[LightRoleCount];
    // 只移除本控制器创建的灯；借用渲染器原有头灯时不删除宿主对象。
    bool m_owned[LightRoleCount] = {false, false, false, false};
    QColor m_colors[LightRoleCount] = {
        QColor(255, 244, 230), QColor(198, 214, 255),
        QColor(255, 255, 255), QColor(255, 255, 255)};
    bool m_enabled[LightRoleCount] = {true, true, true, true};
    QColor m_ambient = QColor(255, 255, 255);
    double m_keyAzimuth = 45.0;
    double m_keyElevation = 35.0;
    // 接管前快照：只用于测试收口恢复，不参与正常灯光控制。
    double m_ambientOriginal[3] = {1.0, 1.0, 1.0};
    bool m_hasAmbientOriginal = false;
    double m_headOriginalIntensity = 1.0;
    double m_headOriginalDiffuse[3] = {1.0, 1.0, 1.0};
    double m_headOriginalSpecular[3] = {1.0, 1.0, 1.0};
    bool m_headOriginalSwitch = true;
    int m_headOriginalType = 1;
};
}
