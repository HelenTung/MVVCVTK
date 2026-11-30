// 测试宿主的“裁切直通区域”桥：分析页 ROI 选择器直接列出活动裁切文档，
// 选中时经既有 CropDocumentAction::SaveRoi 同步生成解析定义的正式 ROI。
// 该路径不物化体素掩膜、不重算裁切结果；对象目录的“保存为区域”入口保持不变。
#pragma once

#include "Data/RoiTypes.h"

#include <QString>
#include <functional>
#include <optional>
#include <vector>

class VtkAppHostSession;

namespace Manual {
// 选择器条目的值是 "crop:<documentId>:<stateRevision>"；它不是数据修订，
// 只用于把一次界面选择映射到裁切文档的当前解析几何。
struct CropRoiChoice final {
    QString id;
    QString label;
};

class CropRoiBridge final {
public:
    using ListFn = std::function<std::vector<CropRoiChoice>(const DataRevisionRef& source)>;
    using MaterializeFn = std::function<std::optional<DataRevisionRef>(
        const QString& id, const DataRevisionRef& source)>;
    // 同一会话只安装一次；重复安装覆盖旧回调。会话销毁前 Remove。
    static void Install(VtkAppHostSession& session, ListFn list, MaterializeFn materialize);
    static void Remove(VtkAppHostSession& session);
    // 无桥或源修订不匹配时返回空列表，选择器保持原有正式 ROI 行为。
    static std::vector<CropRoiChoice> List(VtkAppHostSession& session, const DataRevisionRef& source);
    // 仅接受 crop 令牌；非裁切值返回空。失败（文档忙/源已变/保存拒绝）返回空。
    static std::optional<DataRevisionRef> Materialize(
        VtkAppHostSession& session, const QString& id, const DataRevisionRef& source);
    static bool GetIsCropToken(const QString& value);
};
}
