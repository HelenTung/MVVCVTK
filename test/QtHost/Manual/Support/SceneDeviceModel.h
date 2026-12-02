// 测试用途：Stage-15.4 场景设备前端模型（相机机位/灯光），不写 Host 状态。
#pragma once
#include "Host/Types/HostSessionTypes.h"
#include <QColor>
#include <QHash>
#include <QString>
#include <QVector>
#include <vtkLight.h>
#include <vtkSmartPointer.h>

namespace Manual {
class SessionRuntime;

struct CameraBookmark final {
    QString id;
    QString name;
    HostCameraState pose;
    bool isDefault = false;
    bool isActive = false;
};

enum class SceneLightKind {
    SceneDirectional,
    CameraHeadlight,
    SpatialPoint,
};

struct SceneLightEntry final {
    QString id;
    QString name;
    SceneLightKind kind = SceneLightKind::SceneDirectional;
    bool isEnabled = true;
    double intensity = 0.3;
    QColor color = QColor(255, 255, 255);
    double azimuthDeg = 45.0;
    double elevationDeg = 35.0;
    double distanceFactor = 1.0;
    bool isDefault = false;
    bool isOwned = false;
    vtkSmartPointer<vtkLight> light;
};

// 按运行时隔离；Wave 2 的相机/灯光弹窗直接读写本模型。
class SceneDeviceModel final {
public:
    void RemoveRuntime(SessionRuntime* runtime);
    QVector<CameraBookmark>& GetCameras(SessionRuntime* runtime);
    QVector<SceneLightEntry>& GetLights(SessionRuntime* runtime);

private:
    QHash<SessionRuntime*, QVector<CameraBookmark>> m_cameras;
    QHash<SessionRuntime*, QVector<SceneLightEntry>> m_lights;
};
}
