// 测试用途：把裁切失败枚举统一翻译成可操作的中文诊断。
// 前端动作记录与页面状态栏共用同一份话术，避免 failureReason 有值而 message 为空时
// 只能退回“裁切预览失败”这类无法定位的笼统提示。
#pragma once
#include "OrthogonalCropTypes.h"

#include <QString>

namespace Manual {
inline QString GetCropFailureText(CropFailure failure)
{
    switch (failure) {
    case CropFailure::None:
        return QStringLiteral("裁切操作成功。");
    case CropFailure::NoImage:
        return QStringLiteral("裁切需要体数据输入，但当前输入没有绑定可用的图像。");
    case CropFailure::NoPolyData:
        return QStringLiteral("裁切需要网格输入，但当前输入没有绑定可用的网格。");
    case CropFailure::BadBounds:
        return QStringLiteral("裁切范围无效：最小值必须小于最大值。");
    case CropFailure::OutOfBounds:
        return QStringLiteral("裁切范围超出输入数据允许的范围，请缩小范围后重试。");
    case CropFailure::NoBackend:
        return QStringLiteral("当前输入组合没有可用的裁切执行路径。");
    case CropFailure::BadBuildMode:
        return QStringLiteral("当前裁切构建模式不被输入数据支持。");
    case CropFailure::LowRam:
        return QStringLiteral("内存不足，无法安全完成裁切；请降低数据规模或释放内存后重试。");
    case CropFailure::MaskFailed:
        return QStringLiteral("裁切掩码生成失败，请调整裁切范围后重试。");
    case CropFailure::ImageFailed:
        return QStringLiteral("裁切输出体数据生成失败，请调整裁切范围后重试。");
    case CropFailure::ClipFailed:
        return QStringLiteral("裁切轮廓生成失败，请重试。");
    case CropFailure::BadInput:
        return QStringLiteral("裁切输入快照或参数不满足稳定契约，请重新准备输入后重试。");
    case CropFailure::EmptyResult:
        return QStringLiteral("裁切结果为空：没有保留任何点，请调整裁切范围。");
    case CropFailure::Busy:
        return QStringLiteral("裁切草稿或请求仍在进行，请结束后重试。");
    case CropFailure::VersionMismatch:
        return QStringLiteral("裁切请求与当前输入修订不一致，请刷新后重试。");
    case CropFailure::WorkerStartFailed:
        return QStringLiteral("无法启动裁切后台任务，请稍后重试。");
    case CropFailure::WorkerFailed:
        return QStringLiteral("裁切后台任务异常终止，请重试。");
    case CropFailure::NodeNotFound:
        return QStringLiteral("找不到指定的裁切历史节点，请刷新历史后重试。");
    case CropFailure::StateVersionMismatch:
        return QStringLiteral("裁切历史版本已变化，请刷新后重试。");
    case CropFailure::PublishedResultDependency:
        return QStringLiteral("裁切结果仍被其他数据依赖，暂时无法释放。");
    case CropFailure::ReturnToSourceRequired:
        return QStringLiteral("需要先返回源预览，才能执行该裁切操作。");
    case CropFailure::ResultInUse:
        return QStringLiteral("裁切结果正在被下游结果使用，暂时无法关闭或替换。");
    case CropFailure::ResultReleasing:
        return QStringLiteral("裁切结果正在释放，请稍候重试。");
    case CropFailure::PreviewNotReady:
        // 该状态包含“三维视图未就绪”和“唯一 RenderEffect 槽被其他业务占用”两类原因；
        // 明确给出可操作路径，不让用户只看到空原因。
        return QStringLiteral("裁切预览未就绪：三维视图或渲染效果槽当前被占用/不可用。"
                              "请先关闭区域独立体渲染或其他三维效果后重试。");
    case CropFailure::SourceMismatch:
        return QStringLiteral("裁切请求的来源修订与当前输入不一致，请重新选择输入。");
    case CropFailure::ResourceLimit:
        return QStringLiteral("裁切资源或文档数量达到上限，请关闭不用的裁切文档后重试。");
    case CropFailure::ResultRetired:
        return QStringLiteral("裁切结果已失效或被替换，请刷新结果列表。");
    case CropFailure::PrecisionNotMet:
        return QStringLiteral("裁切精度未达到要求，请调整裁切范围或精度参数。");
    case CropFailure::NoCropOperations:
        return QStringLiteral("裁切历史中没有可执行的裁切操作。");
    case CropFailure::Cancelled:
        return QStringLiteral("裁切操作已取消。");
    case CropFailure::InvalidRequest:
        return QStringLiteral("裁切请求不合法，请检查参数后重试。");
    case CropFailure::RequestExpired:
        return QStringLiteral("裁切请求已过期，请重新发起。");
    case CropFailure::ParentFailed:
        return QStringLiteral("上级裁切节点失败，无法继续该分支。");
    }
    return QStringLiteral("裁切操作失败（原因代码 %1）。").arg(static_cast<int>(failure));
}
} // namespace Manual
