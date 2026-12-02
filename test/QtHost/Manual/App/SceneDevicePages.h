// 测试用途：Stage-15.4 Lane A：场景设备（相机/灯光）节点、非模态弹窗与双向联动。
#pragma once
#include <QJsonArray>
#include <QString>

namespace Manual {
class TestWindow;
class SceneDeviceModel;
class SessionRuntime;

// Lane A 实现：接线 ObjectBrowser 场景设备叶 ↔ 相机/灯光弹窗与前端模型。
void WireSceneDevices(TestWindow& window);
// 在活动数据集根 children 追加“场景 → 相机/灯光”容器；model/runtime 为空时只给兼容父节点。
void AppendSceneDeviceNodes(QJsonArray& rootChildren, const QString& activeSourceId,
    SceneDeviceModel* model = nullptr, SessionRuntime* runtime = nullptr);
// 测试收口：移除本 Lane 添加的灯并恢复借用头灯/环境光，避免影响后续 Lane 的三维渲染。
void DetachSceneDeviceLights(TestWindow& window);
}
