// 测试用途：外部 Feature 插件视角的 SPI 扩展探针。显式包含
// MVVCVTK/SPI/Host/HostFeature.h，并以多态方式经 HostFeatureEntry 挂接。
#include "MVVCVTK/API/Host/HostFeatureEntry.h"
#include "MVVCVTK/API/Host/VtkAppHostSession.h"
#include "MVVCVTK/SPI/Host/HostFeature.h"

#include <memory>
#include <string_view>

class CleanRoomFeature final : public HostFeature {
public:
    std::string_view GetFeatureId() const noexcept override
    {
        return "CleanRoomFeature";
    }
    bool AttachHost(const HostFeatureContext&) override { return true; }
    bool DetachHost() override { return true; }
    bool OnHostTick() override { return true; }
};

namespace {

std::shared_ptr<HostFeatureEntry> MakePluginEntry()
{
    std::shared_ptr<HostFeature> plugin = std::make_shared<CleanRoomFeature>();
    return plugin;
}

bool AttachAndDetachPlugin(VtkAppHostSession& session,
    const std::shared_ptr<HostFeature>& plugin)
{
    return plugin && session.AttachFeature(plugin) && session.DetachFeature(*plugin);
}

} // namespace

int main()
{
    auto plugin = std::make_shared<CleanRoomFeature>();
    std::shared_ptr<HostFeatureEntry> entry = MakePluginEntry();
    VtkAppHostSession session{ HostSessionConfig{} };
    (void)AttachAndDetachPlugin(session, plugin);
    // 编译期契约是本探针的目的；未构建会话的挂接结果不是失败条件。
    return entry && entry->GetFeatureId() == std::string_view{ "CleanRoomFeature" }
        ? 0 : 1;
}
