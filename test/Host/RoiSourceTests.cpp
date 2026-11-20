// 测试用途：公开 ROI 来源查询（A′）：只读、缺失返回 Unknown、手动来源映射与结构 ABI 基线。
#include "Host/VtkAppHostSession.h"
#include "Host/Internal/HostSessionAccess.h"
#include "Data/DataPayloads.h"

#include <chrono>
#include <iostream>
#include <string>
#include <thread>

namespace {
int Fail(const char* message)
{
    std::cout << "[FAIL] " << message << '\n';
    return 1;
}

bool SameRevision(const DataRevisionRef& left, const DataRevisionRef& right)
{
    return left.entityId == right.entityId && left.generation == right.generation;
}
}

// 基线来自集成 HEAD 683d0cb4（MSVC 19.51 x64，Release），A′ 只新增符号，不应改变既有布局。
static_assert(sizeof(RoiMetadata) == 160, "RoiMetadata layout changed from 683d0cb4 baseline");
static_assert(sizeof(RoiDescriptor) == 264, "RoiDescriptor layout changed from 683d0cb4 baseline");
static_assert(sizeof(RoiRequest) == 536, "RoiRequest layout changed from 683d0cb4 baseline");
static_assert(sizeof(RoiCatalogEntry) == 184, "RoiCatalogEntry layout changed from 683d0cb4 baseline");

int GetRoiSourceFailCount()
{
    int failures = 0;
    const auto check = [&](bool value, const char* name) {
        std::cout << (value ? "[PASS] " : "[FAIL] ") << name << '\n';
        if (!value) ++failures;
    };
    try {
        HostSessionConfig config;
        config.driveMode = HostDriveMode::HostDriven;
        HostRenderViewConfig view;
        view.id = "roi-source";
        view.role = HostRenderViewRole::Primary3D;
        config.renderViews.push_back(view);
        VtkAppHostSession host(std::move(config));
        if (!host.BuildSession()) return Fail("build session");

        HostReloadRequest request;
        request.geometry.dimensions = {2, 2, 2};
        request.geometry.spacing = {1.0f, 1.0f, 1.0f};
        request.voxels.assign(8, 1.0f);
        request.metadata.identity.datasetId = "roi-source";
        request.metadata.source.kind = ImageSourceKind::Memory;
        request.metadata.source.uri = "memory://roi-source";
        bool isLoaded = false;
        bool isSucceeded = false;
        if (host.SendRequest(std::move(request), [&](HostResult result) {
                isLoaded = true;
                isSucceeded = result.isSucceeded;
            }).status != HostAdmissionStatus::Accepted) return Fail("load accepted");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!isLoaded && std::chrono::steady_clock::now() < deadline) {
            HostInternal::UpdateFrame(host);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!isLoaded || !isSucceeded) return Fail("load completes");
        const auto image = host.GetImageDescriptor();
        if (!image) return Fail("loaded descriptor");

        const auto unknown = host.GetRoiSource(DataRevisionRef{});
        check(unknown.kind == RoiSourceKind::Unknown
            && unknown.producerId.empty() && unknown.operationId.empty()
            && !GetDataEntityIdValid(unknown.sourceRevision.entityId),
            "missing ROI returns Unknown without error");

        RoiRequest create;
        create.definition.source = image->dataRevision;
        create.definition.nodes.push_back(RoiNode{});
        create.metadata.name = "source-manual";
        const auto created = host.SetRoi(create);
        if (created.error != RoiError::None || !created.roi) return Fail("create manual ROI");

        const auto before = host.GetRoiDescriptors(true);
        const auto info = host.GetRoiSource(created.roi->revision);
        check(info.kind == RoiSourceKind::Manual,
            "manual ROI maps to Manual via org.mvvcvtk.host");
        check(info.producerId == "org.mvvcvtk.host" && info.operationId == "load-volume",
            "manual ROI exposes producer/operation provenance");
        check(SameRevision(info.sourceRevision, image->dataRevision),
            "manual ROI exposes definition.source revision");
        const auto after = host.GetRoiDescriptors(true);
        check(before.size() == after.size()
                && before.size() == 1
                && SameRevision(before.front().revision, after.front().revision)
                && before.front().catalogRevision == after.front().catalogRevision,
            "source query does not change ROI catalog or revisions");

        const auto again = host.GetRoiSource(created.roi->revision);
        check(again.kind == info.kind && again.producerId == info.producerId
                && again.operationId == info.operationId
                && SameRevision(again.sourceRevision, info.sourceRevision),
            "source query is stable across repeated reads");
    } catch (const std::exception& error) {
        return Fail(error.what());
    }
    return failures;
}
