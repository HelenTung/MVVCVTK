#pragma once

#include "Host/HostFeatureEntry.h"
#include "Host/GapHostTypes.h"
#include "Host/Types/HostViewTypes.h"
#include "Interaction/InputBindings.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

enum class GapHostAction {
    None,
    Start,
    Overlay,
    Exit,
    SetDisplay, // owner thread 的短显示命令；失败保留原显示。
    Evaluate,
    SelectObject,
    SetObjectPicking,
    Export
};

struct GapHostStartParams {
    HostViewTargets targetViews;
    GapSurfaceConfig surface;
    GapVoidParams voidParams;
    std::optional<DataRevisionRef> evaluationRoi, detectionRoi;
    GapRoiPolicy roiPolicy = GapRoiPolicy::WholeIfIntersects;
    bool isEvaluationOnly = false;
    std::optional<DataRevisionRef> parentResult;
};

struct GapHostRequest {
    GapHostAction action = GapHostAction::None;
    std::optional<GapHostStartParams> start;
    // 仅 Export 使用；保存当前成功分析的孔隙区域 CSV，父目录须已存在，同名文件会覆盖。
    std::optional<std::string> outputPath;
    std::optional<GapDisplayParams> display;
    DataRevisionRef displayResult;
    std::optional<GapObjectSelection> selection;
    std::optional<bool> isObjectPickingEnabled;
};

struct GapHostKeys {
    HostKeyChord switchOverlay;
    HostKeyChord exit;
};

struct GapHostConfig {
    GapHostStartParams defaultStart;
    HostViewTargets inputViews;
    GapHostKeys keys;
};

using GapHostCallback =
    std::function<void(GapHostResult result)>;

// SDK 公开面只暴露身份基类；宿主行为由 .cpp 内私有 Impl 的 SPI 适配器承接。
class GapHostFeature final
    : public HostFeatureEntry
    , public std::enable_shared_from_this<GapHostFeature> {
public:
    explicit GapHostFeature(GapHostConfig config);
    ~GapHostFeature() noexcept override;

    GapHostFeature(const GapHostFeature&) = delete;
    GapHostFeature& operator=(const GapHostFeature&) = delete;
    GapHostFeature(GapHostFeature&&) = delete;
    GapHostFeature& operator=(GapHostFeature&&) = delete;

    std::string_view GetFeatureId() const noexcept override;

    // 拒绝不回调；Accepted 恰好一次 owner 回调，短命令可同步完成。
    // Export 在 owner thread 同步执行，返回最终保存结果，不接受 callback。
    // 分析未成功、数据版本已变化、退出中或路径无效时拒绝；保存失败不清除分析结果。
    GapAdmission SendRequest(
        GapHostRequest request,
        GapHostCallback onComplete = nullptr);
    GapHostState GetState() const;
    std::optional<GapDisplayParams> GetDisplay(const DataRevisionRef& result) const;
    std::shared_ptr<const GapResultReader> GetResultReader(const DataRevisionRef& result) const;

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
