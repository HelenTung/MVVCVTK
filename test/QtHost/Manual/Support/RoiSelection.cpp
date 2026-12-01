#include "RoiSelection.h"
#include "CropRoiBridge.h"
#include "JsonInput.h"
namespace Manual {
ParameterChoices GetRoiChoices(VtkAppHostSession& session, DataRevisionRef source, bool includeArchived)
{
    ParameterChoices choices;
    for (const auto& roi : session.GetRoiDescriptors(includeArchived)) {
        if (roi.definition.source != source) continue;
        const auto ref = GetRefText(roi.revision);
        const auto name = QString::fromStdString(roi.metadata.name);
        const auto group = QString::fromStdString(roi.metadata.group);
        // 下拉只呈现可读名称；修订哈希不进界面（需要时由 Host 修订字段单独取证）。
        choices.append({ref, (group.isEmpty() ? QString() : group + " / ")
            + (name.isEmpty() ? "未命名区域" : name) + (roi.metadata.isArchived ? "（已归档）" : "")});
    }
    // 裁切直通：活动裁切文档直接作为可选区域出现；选中时才按解析配方同步生成正式 ROI，
    // 不需要用户先手点“保存为区域”。正式 ROI 选项仍在前，语义不变。
    for (const auto& crop : CropRoiBridge::List(session, source))
        choices.append({crop.id, crop.label});
    return choices;
}
std::optional<DataRevisionRef> GetSelectedRoi(VtkAppHostSession& session,
    const QJsonValue& value, DataRevisionRef source)
{
    if (value.isUndefined() || value.isNull() || (value.isString() && value.toString().isEmpty()))
        return {};
    // 裁切令牌不是数据修订：先按零烘焙入口物化成正式 ROI，再进入既有校验链。
    if (value.isString() && CropRoiBridge::GetIsCropToken(value.toString())) {
        const auto made = CropRoiBridge::Materialize(session, value.toString(), source);
        if (!made) throw std::invalid_argument("所选裁切区域当前不可用，或与本次业务的源数据版本不一致");
        return made;
    }
    const auto ref = GetRef(value);
    const auto roi = session.GetRoiDescriptor(ref);
    if (!roi) throw std::invalid_argument("所选区域版本不可用，请重新选择区域");
    if (roi->metadata.isArchived) throw std::invalid_argument("所选区域已归档，请恢复后再选用");
    if (roi->definition.source != source)
        throw std::invalid_argument("所选区域与本次业务的源数据版本不一致");
    return ref;
}
}
