// 测试用途：Stage-15.3 Lane B 独占：场景设备（相机/灯光）节点与右侧属性页。
#pragma once
#include <QJsonArray>
#include <QString>

namespace Manual {
class TestWindow;
// Lane B 实现：接线 ObjectBrowser 场景设备叶 → 辅助属性页。
void WireSceneDevices(TestWindow& window);
// Lane B 实现：在活动数据集根 children 追加“场景 → 相机/灯光”容器。
void AppendSceneDeviceNodes(QJsonArray& rootChildren, const QString& activeSourceId);
}
