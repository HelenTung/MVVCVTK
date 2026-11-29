// 测试用途：Batch 17 前台实操前的全尺寸 CT 全链路程序化模拟入口。
// 通过真实 TestWindow 原型页控件、ObjectBrowser 场景树、ModulePanel 与 VtkAppHostSession
// 走与手工操作相同的 UI→Host→Feature 提交链，仅把鼠标/键盘输入换成控件级调用。
#pragma once
#include <QString>
#include <QStringList>

namespace Manual {
class TestWindow;

// leg: "pedal" | "pocketwatch" | "all"（先 pedal 后 pocketwatch，同一进程内独立数据会话）。
// outputDir: 结构化 CSV/JSON 与原始日志的落盘目录；consoleLog 为进程 stdout 重定向文件，
// 用于读取 Host/Feature 直接写入的英文诊断（如开放表面拒收文本）。
// phases 为空表示全部阶段；否则按逗号分隔的阶段名过滤（import/roi/surface/measure/crop/part/gap/wall/report/close）。
// freshOutputs=true 时先截断 CSV/JSON（正式双卷终跑由第一条腿显式开启，第二条腿追加合并）。
int RunUiChainSim(TestWindow& window, const QString& leg, const QString& outputDir,
    const QString& consoleLog, const QStringList& phases, bool freshOutputs = false);
}
