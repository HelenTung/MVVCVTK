// 测试用途：表面测定工作台端到端基准；点击“生成表面”并记录业务/显示/UI 停顿。
#pragma once

#include <QString>
#include <cstdint>

namespace Manual {
class TestWindow;

// 导出台词的三态结果：只有完成回调真实返回 Cancelled 才是 Cancelled；
// 由关闭请求归属的取消可交关闭控制器决定最终退出，其他失败仍必须非零退出。
enum class BenchOutcome { Succeeded, Failed, Cancelled };

// 依次执行全局自动、固定 ISO、ISO+灰度范围三条路径，每条重复 repeats 次；
// modes 为 all/auto/iso/range，用于大数据的单路径测量。
// 输出 SURFACE_BENCH 行与输出目录下的 surface-bench.log。
// 另做一次“测定中取消”，记录取消响应时间。
// 返回 false 表示页面未进入或任一测得路径不是成功终态（含 BusyTimeout/Rejected/空点）；
// 调用方应据此给非零退出码，不能因 EXIT=0 判成功。
// skipPreviewWait 仅供测试负例 --bench-busy-negative：入场时已有真实在途操作，
// 不再等 Surface 自动预览收口；正常 bench 保持默认 false。
bool RunSurfaceBench(TestWindow& window, const QString& outputDir, int repeats = 3,
    const QString& modes = QStringLiteral("all"), bool skipPreviewWait = false);

// 测试专用负例：先等本次记录边界之后的 Load/ActivateAccepted 成对收口——Load 终态 Succeeded、
// admission 接纳，本次 Load 成功时固定 snapshot.load.acceptedRevision（不拿 record.current 旧
// descriptor 替代），Activate 晚于该 Load 且 admission.target 与固定 accepted、snapshot active、
// 当前 descriptor 修订非空相等（同 ref 合法，不强制变化），workflow 空闲后再发起真实 Part Start；
// 确认 Part 请求已接纳且 busy==actionId 后，才用 1ms 预算触发现有 WaitForWorkflowIdle 超时并跑一次 bench。
// 负例（skipPreviewWait 独占）在 RunSurfaceBench 入口先调用同一 WaitForWorkflowIdle：真实 Part 往往
// 短于页面前置 + settle（实测 80ms vs 约 1s），若等到 RunOnce 才检查必然读到 busy=0；入口超时按既有
// BusyTimeout 语义记一次失败，且超时行经 Emitter 写入 surface-bench.log（旧 RunOnce 路径只写 stdout）。
// setup 使用独立有界预算（沿 open-raw 约定），1ms 仅用于 Part 在途后的 WAIT；正常 bench 路径不变。
// 返回 true 表示已覆盖“真实 busy→等待超时→bench 失败”；setup 失败（按 load/activate 失败、拒绝、
// 缺 accepted、target/active 不匹配、超时细分）/未构造出 busy/未观察到超时返回 false（uncovered）。
// 调用方无论覆盖与否都必须给非零退出码。
// recordBoundary 为 OpenRaw 前记录的 operationId 上界，用于只认本次 Load/Activate 记录。
// 结束会 Stop 自己发起的 Part 任务并 StopSession，不伪造 busy、不改产品语义。
bool RunBenchBusyNegative(TestWindow& window, const QString& outputDir,
    std::uint64_t recordBoundary = 0);

// 先完成一次自动表面测定，再对完整表面做旋转/缩放/平移帧时间测量（复用相机基准）。
// 返回自动表面测定的成功性；相机测量仍照旧执行。
bool RunSurfaceInteractBench(TestWindow& window, const QString& outputDir, int moves = 400);

// 跑一次全局自动表面测定，导出 surface-export.csv（逐点）与 surface-fixture.ply（全网格），
// 作为“优化前后逐位一致”的证据；复用 ExportComparison / ExportNominalMeshFixture 的列与 17 位精度。
// 返回 Failed 表示本次测定不可用、导出失败或超时，调用方应给非零退出码；
// Cancelled 仅来自导出完成回调的真实取消终态，调用方按关闭归属处理。
BenchOutcome RunSurfaceExport(TestWindow& window, const QString& outputDir);
// 方案 B：同样的列/顺序/17 位精度，流式 SHA-256，不落大文件；返回三态同上。
BenchOutcome RunSurfaceExportHash(TestWindow& window, const QString& outputDir);
// 显示空间索引全量哈希（order/inverse 逐项），用于 P1 新旧实现等价性验收。
bool RunSurfaceOrderHash(TestWindow& window, const QString& outputDir);
}
