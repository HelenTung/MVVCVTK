#pragma once
#include "Interaction/InputBindings.h"
#include "Interaction/NavigationTypes.h"

#include "Data/ImageReadTypes.h"
#include "Host/Types/HostValueTypes.h"
#include "Host/Types/HostViewTypes.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

enum class HostErrorCode {
    None,
    SessionNotReady,
    WrongThread,
    RequestRejected,
    OperationFailed
};

struct HostResult final {
    bool isSucceeded = false;
    HostErrorCode errorCode = HostErrorCode::OperationFailed;
    std::string message;
    // 网格导入等发布型请求成功时的正式修订；零值表示本次请求不发布数据。
    DataRevisionRef dataRevision{};
};

// 拒绝原因只从接纳结果读取；拒绝请求不取得完成回调。
enum class HostAdmissionStatus { Accepted, Rejected };
struct HostAdmission final {
    HostAdmissionStatus status = HostAdmissionStatus::Rejected;
    HostErrorCode errorCode = HostErrorCode::RequestRejected;
    std::string message;
};

enum class HostInputKind : std::uint8_t {
    None,
    WheelForward,
    WheelBackward,
    PrimaryPress,
    PrimaryRelease,
    SecondaryPress,
    SecondaryRelease,
    MiddlePress,
    MiddleRelease,
    PointerMove,
    KeyPress,
    KeyRelease,
    TextInput,
    Cancel
};

// 上位机注入的值语义输入；坐标使用 VTK 左下角原点的 display 像素坐标。
struct HostInputEvent final {
    std::string viewId;
    HostInputKind kind = HostInputKind::None;
    int x = 0;
    int y = 0;
    bool isShiftDown = false;
    bool isCtrlDown = false;
    bool isAltDown = false;
    char keyCode = 0;
    std::string keySym;
    std::uint32_t key=0;
    bool isAutoRepeat=false;
    InputArea area=InputArea::View;
    std::optional<std::array<double,2>> displayPosition; // 提供时作为位置真值；VTK 整数坐标由它取整。
    double displayScale=1;
    std::optional<double> wheelDelta;
    WheelUnit wheelUnit=WheelUnit::Steps;
    InputPhase phase=InputPhase::Discrete;
};

struct HostInputResult final {
    bool isSucceeded = false;
    bool isHandled = false;
    bool isDefaultSuppressed = false;
    HostErrorCode errorCode = HostErrorCode::OperationFailed;
    std::string message;
};

class HostInputEndpoint {
public:
    virtual ~HostInputEndpoint() noexcept = default;
    virtual HostInputResult SendInput(const HostInputEvent& event) = 0;
};

using HostResultCallback =
    std::function<void(HostResult result)>;

struct HostRequest {
    virtual ~HostRequest() = default;
};

struct HostLoadRequest final : HostRequest {
    std::string filePath; // UTF-8 文件路径。
    HostVolumeGeometry geometry;
    ImageMetadata metadata;
};

struct HostReloadRequest final : HostRequest {
    std::vector<float> voxels; // X 最快、随后 Y/Z 的连续 float32 标量；请求对象拥有其存储。
    HostVolumeGeometry geometry; // dimensions 的乘积必须与 voxels.size() 一致。
    ImageMetadata metadata;
};

// 值语义网格属性；每顶点/每单元的分量数必须与 values 长度一致。
struct HostMeshAttributeData final {
    std::string name;
    std::size_t componentCount = 0;
    std::uint32_t activeRoles = 0;
    std::vector<double> values;
};

// 公开网格导入：不携带 VTK identity 或可写指针。vertices 为 x-fast 的 3D 点，
// triangles 为 3 索引/三角形；成功时一次数据提交发布 surfaceMesh 修订，
// 失败不发布、不改动旧绑定，也不产生派生结果。
struct HostMeshImportRequest final : HostRequest {
    std::vector<double> vertices;
    std::vector<std::uint64_t> triangles;
    std::vector<HostMeshAttributeData> pointAttributes;
    std::vector<HostMeshAttributeData> cellAttributes;
    std::string coordinateFrame = "RAS";
    std::optional<std::string> datasetId;
    std::optional<std::string> sourceUri;
    std::optional<std::string> digest;
};

// 选择已发布的精确图像修订；只修改 primary 绑定，不生成新数据或裁切历史。
// expectedBindingRevision 来自调用方观察到的主绑定，0 仅匹配尚不存在的绑定。
// 成功表示数据选择已提交并通知刷新，不表示所有视图已完成 Render。
struct HostDataSelectRequest final : HostRequest {
    DataRevisionRef dataRevision;
    DataBindingRevision expectedBindingRevision = 0;
};

// 卸载该实体及其显式退役派生结果；Reader、临时 Feature 输入及非 primary binding 仍阻塞。
// 成功表示已退役；在途 GPU 引用结束后才完成物理释放，不删除源文件。
struct HostDataUnloadRequest final : HostRequest {
    DataRevisionRef dataRevision; // 调用方观察到的当前实体 head，防止卸载后来生成的修订。
};

struct HostDataExportRequest final : HostRequest {
    std::string outputPath; // UTF-8 输出目录；文件名由 Data 层基于冻结数据生成。
    // 缺省时由 sourceView 模式收敛：体渲染导出 RAW，等值面导出 PLY。
    std::optional<HostDataExportFormat> format;
    // 未指定 selector 时使用 Primary3D。
    HostViewTarget sourceView;
};

struct HostSliceExportRequest final : HostRequest {
    std::string outputDir; // UTF-8 输出目录；每层写入 PNG。
    // 热键缺省时由触发窗口补齐；显式请求仅在需要指定切片方向时设置。
    HostViewTarget sourceView;
    std::optional<double> angleDeg; // 可选的平面内旋转角；未提供时保持目标视图当前方向。
};

struct HostViewSetRequest final : HostRequest {
    HostViewTarget targetView; // 单目标解析遵循 id 优先且失败不回退 role。
    // 全部字段均为 targetView 私有展示状态；缺省字段保留该 View 当前值。
    std::optional<HostRenderMode> mode;
    std::optional<HostMaterialParams> material;
    std::optional<HostMaterialPreset> materialPreset;
    std::optional<double> opacity;
    std::optional<HostVolumeTransferFunction>
        volumeTransferFunction;
    // 可选新增字段：缺省表示保持该视图当前梯度不透明度不变；显式空数组表示
    // 关闭梯度不透明度（回到 VTK 默认），非空数组按节点设置。不传该字段的
    // 现有调用方行为与之前逐字节一致。
    std::optional<std::vector<HostGradientOpacityNode>>
        gradientOpacity;
    std::optional<double> iso;
    // true 表示把 ISO 恢复为按当前数据自动推导的默认值（可被同数据晚到峰值更新）；
    // 缺省/false 保持当前 ISO。与 iso 同时提供视为歧义，整次请求拒绝。
    std::optional<bool> isoAuto;
    std::optional<HostBackgroundColor> background;
    std::optional<HostWindowLevelParams> windowLevel;
    // true 表示只把窗宽窗位恢复为自动（按当前数据的背景/材料峰计算，或范围回退），
    // 不重置传递函数与相机；与显式 windowLevel 同时提供视为歧义，整次请求拒绝。
    std::optional<bool> windowLevelAuto;
    std::optional<HostVolumeQuality> volumeQuality;
    // 等值面质量与体渲染质量独立；缺省保留当前值。
    std::optional<HostVolumeQuality> isoQuality;
    std::optional<HostVisibilityParams> visibility;
    std::optional<bool> isAxesVisible; // 目标 context 的世界方向轴 marker。
};

// 数据物理元信息与 world cursor 是 Session 真源；命令不接收 targetView，避免伪装成单 View 写入。
struct HostSessionSetRequest final : HostRequest {
    std::optional<std::array<double, 3>> spacing; // 数据几何校准，单位 mm；不用于显示单位转换。
    std::optional<HostCursorParams> cursor;
};

struct HostViewResetRequest final : HostRequest {
    HostViewTarget targetView;
    // true 时同时把 ISO 恢复为按当前数据自动推导的默认值；缺省只重置窗口级别与传递函数/相机。
    bool resetIso = false;
};

struct HostToolSetRequest final : HostRequest {
    HostViewTarget targetView;
    HostToolMode toolMode = HostToolMode::Navigation;
};

struct HostToolSwitchRequest final : HostRequest {
    HostViewTarget targetView;
};
