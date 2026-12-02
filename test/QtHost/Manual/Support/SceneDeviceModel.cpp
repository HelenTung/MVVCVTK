// 测试用途：场景设备模型实现；运行时销毁时清理对应条目，避免悬空 runtime 指针。
#include "SceneDeviceModel.h"
#include "App/SessionRuntime.h"

namespace Manual {
void SceneDeviceModel::RemoveRuntime(SessionRuntime* runtime)
{
    if (!runtime) return;
    m_cameras.remove(runtime);
    m_lights.remove(runtime);
}

QVector<CameraBookmark>& SceneDeviceModel::GetCameras(SessionRuntime* runtime)
{
    return m_cameras[runtime];
}

QVector<SceneLightEntry>& SceneDeviceModel::GetLights(SessionRuntime* runtime)
{
    return m_lights[runtime];
}
}
