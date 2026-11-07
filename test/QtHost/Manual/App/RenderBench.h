// 测试用途：整卷交互渲染基准；按场景注入真实鼠标拖动并等待帧收口。
#pragma once

#include <QJsonArray>
#include <QString>

namespace Manual {
class TestWindow;

// 顺序执行裁切 Box/Sphere/Cylinder/Plane 与 ROI Box 的拖动基准。
// 每个场景约 moveCount 个移动事件，证据（marker、截图、摘要）写入 outputDir。
// 仅当 MVVCVTK_INTERACTION_TIMING 置位时逐帧计时会额外落到 stdout。
void RunRenderBench(TestWindow& window, const QString& outputDir, int moveCount = 100,
    int previewRepeats = 1);

// 3D 相机交互基准：等值面/体渲染 × 左键旋转/右键缩放/中键平移。
// 逐次输出 RT_CAMERA（每次 Render 的 Start/End 耗时）与拖动窗口标记。
void RunCameraBench(TestWindow& window, const QString& outputDir, int moveCount = 100);

// 连续操作基准：两种显示模式下各做 30 s 旋转/平移、15 s 滚轮缩放，
// 以及 3D/2D 视图各 30 s 无按键悬停；按约 60 Hz 注入事件，中途变向与停顿。
void RunLongBench(TestWindow& window, const QString& outputDir, int dragSeconds = 30,
    int wheelSeconds = 15);

// 冷启动首次预览：只进入裁切页、设置该形状参数并点一次预览，不执行其它场景。
void RunColdPreview(TestWindow& window, const QString& outputDir, const QString& shape);

// 体渲染静止帧取证：整卷切到体渲染、等静止帧收口后按默认相机截取 3D 视图。
void RunVolumeShot(TestWindow& window, const QString& outputDir);
// 首帧标记/升级提交窗口时序探针：真实 render 收口后紧随 owner update，
// 立即关窗（mode=close）或切 B 真实 RAW 后关窗（mode=switch-close）。
void RunUpgradeTeardownTiming(TestWindow& window, const QString& outputDir, const QString& mode,
    const QString& bRaw, const QJsonArray& bDims, const QJsonArray& bSpacing, const QString& bType);
// 显示画质取证：保持页面当前模式，截取默认视角与推近后的 3D 近距离视图。
void RunViewShot(TestWindow& window, const QString& outputDir);
// 传递函数 Auto/手动语义取证：手动调最低节点后按实际输入参数重载同一数据，
// 再按显式测试参数换一份数据；未提供对应参数时跳过该步并记日志。
void RunTransferProbe(TestWindow& window, const QString& outputDir,
    const QString& samePath, const QJsonArray& sameDimensions,
    const QJsonArray& sameSpacing, const QString& altPath,
    const QJsonArray& altDimensions, const QJsonArray& altSpacing);
}
