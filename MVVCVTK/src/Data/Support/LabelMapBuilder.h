#pragma once

#include "Data/DataPayloads.h"

#include <functional>

// Data 内部构建能力，不进入 SDK surface；Host 和仓内 Feature 共用独占存储移交。
// 创建逻辑由 SPI 公开受信工厂实现，本类只保留仓内既有调用形状。
class LabelMapBuilder final {
public:
    template<class Value>
    static std::shared_ptr<const LabelMap3DPayload> Build(
        GridGeometry3D geometry,
        std::unique_ptr<std::vector<Value>> labels,
        const std::function<bool()>& getStopRequested = nullptr,
        std::string id = {},
        std::string displayName = {})
    {
        return LabelMap3DPayload::CreateFromOwned(
            std::move(geometry), std::move(labels), getStopRequested,
            std::move(id), std::move(displayName));
    }

    static std::shared_ptr<const LabelMap3DPayload> ShareFrozen(
        const std::shared_ptr<const LabelMap3DPayload>& source,
        std::string id, std::string displayName)
    {
        return LabelMap3DPayload::CreateShared(source, std::move(id), std::move(displayName));
    }
};
