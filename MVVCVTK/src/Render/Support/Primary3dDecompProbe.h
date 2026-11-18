#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Temporary one-off primary-3d first-frame decomposition probe (test-only).
namespace Primary3dDecomp {

inline std::string ReadEnv(const char* name)
{
#ifdef _WIN32
    char* buffer = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&buffer, &size, name) != 0 || !buffer) return {};
    std::string value(buffer);
    std::free(buffer);
    return value;
#else
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
#endif
}

inline bool Enabled()
{
    static const bool value = []() {
        return ReadEnv("MVVCVTK_PRIMARY3D_DECOMP") == "1";
    }();
    return value;
}

// Test-only upload observation switch. Uses ReadEnv so MSVC does not see the
// deprecated std::getenv path (C4996 precedent in this probe).
inline bool UploadObsEnabled()
{
    static const bool value = []() {
        return ReadEnv("MVVCVTK_PRIMARY3D_UPLOAD_OBS") == "1";
    }();
    return value;
}

// Stable per-instance token derived from the weak control block. A dead object
// yields 0; a new object that reuses an address gets a new token. Thread-local
// and observation-only; no GPU object is retained.
inline std::uint64_t UploadProductToken(const std::weak_ptr<const void>& product)
{
    static thread_local std::vector<std::pair<
        std::weak_ptr<const void>, std::uint64_t>> seen;
    // Process-unique token: two threads cannot produce the same token. The
    // thread-local weak index keeps only live entries; an expired entry is
    // erased, so a reused address cannot match an old token.
    static std::atomic<std::uint64_t> next{0};
    const auto locked = product.lock();
    if (!locked) return 0;
    for (auto entry = seen.begin(); entry != seen.end();) {
        const auto current = entry->first.lock();
        if (!current) {
            entry = seen.erase(entry);
            continue;
        }
        if (!current.owner_before(locked) && !locked.owner_before(current)) {
            return entry->second;
        }
        ++entry;
    }
    const auto token = ++next;
    seen.emplace_back(product, token);
    return token;
}

inline int ImportTarget()
{
    static const int value = []() {
        const std::string env = ReadEnv("MVVCVTK_PRIMARY3D_DECOMP_IMPORTS");
        if (env.empty()) return 0;
        try { return std::stoi(env); } catch (...) { return 0; }
    }();
    return value;
}

inline std::uint64_t NowUs()
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

struct Frame final {
    std::string viewId;
    std::string revisionEntity;
    std::uint64_t frameId = 0;
    std::uint64_t sendStartUs = 0;
    std::uint64_t sendEndUs = 0;
    std::uint64_t renderPieceSumUs = 0;
    std::uint64_t buildObjectsInclUs = 0;
    std::uint64_t buildIboInclUs = 0;
    std::uint64_t buildIboPreparedUs = 0;
    std::uint64_t buildIboFallbackUs = 0;
    std::uint64_t shadersInclUs = 0;
    std::uint64_t overlapBuildInShadersUs = 0;
    std::uint64_t initSharedUs = 0;
    std::uint64_t activeGeneration = 0;
    std::uint64_t bindingRevision = 0;
    std::uint64_t sceneEpoch = 0;
    std::uint64_t polyCount = 0;
    std::uint64_t pointCount = 0;
    std::uint32_t renderPieceCalls = 0;
    std::uint32_t shaderDepth = 0;
    std::uint32_t buildObjectsDepth = 0;
    std::uint32_t predicateBits = 0;
    std::uint32_t cached = 0;
    std::uint32_t uploadedNow = 0;
    std::uint32_t emptySuccess = 0;
    std::uint32_t superFallback = 0;
    std::uint32_t isoQuality = 0;
    bool contextChanged = false;
    bool indicesTakeUnknown = false;
    bool superFallbackExecuted = false;
    bool nestingConflict = false;
    bool exceptionSeen = false;
    // Test-only upload observation on the same frame record. uploadProduct is a
    // weak identity: an expired product is never matched by a reused address.
    std::weak_ptr<const void> uploadProduct;
    const void* uploadContext = nullptr;
    std::uint64_t uploadContextTime = 0;
    const void* uploadMapper = nullptr;
    const void* uploadIbo = nullptr;
    std::uint64_t uploadIboHandleBefore = 0;
    std::uint64_t uploadIboHandleAfter = 0;
    std::uint64_t uploadStartUs = 0;
    std::uint64_t uploadEndUs = 0;
    std::uint64_t uploadUs = 0;
    std::uint64_t uploadBytes = 0;
    std::uint32_t uploadCalls = 0;
    std::uint32_t uploadReturns = 0;
    std::uint32_t uploadOk = 0;
    std::uint32_t uploadEmpty = 0;
    std::uint32_t uploadFallback = 0;
    std::uint32_t uploadReused = 0;
    std::uint32_t uploadIdentityLatched = 0;
};

inline thread_local Frame* Current = nullptr;

// Restore the previous TLS frame on every exit path.
struct CurrentGuard final {
    explicit CurrentGuard(Frame* frame) : previous(Current) { Current = frame; }
    ~CurrentGuard() { Current = previous; }
    Frame* previous;
};

inline std::atomic<std::uint64_t> ObservedBinding{0};
inline std::atomic<std::uint64_t> ObservedGeneration{0};
inline std::atomic<std::uint64_t> ObservedFrameCount{0};
inline std::atomic<std::uint32_t> ObservedRendered{0};
inline std::atomic<std::uint32_t> ObservedPolyCount{0};
inline std::atomic<std::uint64_t> RuntimeId{0};
inline void SetRuntimeId(const std::uint64_t id) noexcept { RuntimeId.store(id); }
inline std::atomic<std::uint64_t> LatchBinding{0};
inline std::atomic<std::uint64_t> LatchGeneration{0};
inline std::atomic<std::uint32_t> LatchHit{0};

inline void ArmLatch(const std::uint64_t generation) noexcept
{
    LatchBinding.store(0);
    LatchGeneration.store(generation);
    LatchHit.store(0);
}

inline std::uint64_t NextFrameId()
{
    static std::uint64_t id = 0;
    return ++id;
}

// Explicit pointer schema for the new observation fields: decimal
// std::uintptr_t text with no leading zero, or "0" for null. Never stream a
// const void* here: MSVC %p uses a zero-padded hexadecimal form.
inline std::string PointerText(const void* value)
{
    return value
        ? std::to_string(reinterpret_cast<std::uintptr_t>(value))
        : std::string("0");
}

inline void LogFrame(const Frame& f, const std::uint64_t durationUs, const bool rendered)
{
    if (!Enabled()) return;
    if (f.viewId == "primary-3d") {
        // Latch only successful, non-empty frames; later Deferred frames must not
        // overwrite the observed hit before the host poll wakes up.
        if (rendered && f.polyCount > 0) {
            if (LatchGeneration.load() == f.activeGeneration) {
                if (LatchBinding.load() == 0) LatchBinding.store(f.bindingRevision);
                if (LatchBinding.load() == f.bindingRevision) LatchHit.store(1);
            }
            ObservedBinding.store(f.bindingRevision);
            ObservedGeneration.store(f.activeGeneration);
            ObservedRendered.store(1u);
            ObservedPolyCount.store(static_cast<std::uint32_t>(f.polyCount));
        }
        ObservedFrameCount.fetch_add(1);
    }
    std::cout << "[PRIMARY3DDECOMP] frame id=" << f.frameId
              << " view=" << (f.viewId.empty() ? "<none>" : f.viewId)
              << " runtime_id=" << RuntimeId.load()
              << " revision_entity=" << (f.revisionEntity.empty() ? "<none>" : f.revisionEntity)
              << " rendered=" << (rendered ? 1 : 0)
              << " send_us=" << (f.sendEndUs - f.sendStartUs)
              << " duration_us=" << durationUs
              << " renderpiece_calls=" << f.renderPieceCalls
              << " renderpiece_sum_us=" << f.renderPieceSumUs
              << " buildobjects_incl_us=" << f.buildObjectsInclUs
              << " buildibo_incl_us=" << f.buildIboInclUs
              << " buildibo_prepared_us=" << f.buildIboPreparedUs
              << " buildibo_fallback_us=" << f.buildIboFallbackUs
              << " shaders_incl_us=" << f.shadersInclUs
              << " overlap_build_in_shaders_us=" << f.overlapBuildInShadersUs
              << " init_shared_us=" << f.initSharedUs
              << " active_generation=" << f.activeGeneration
              << " binding_revision=" << f.bindingRevision
              << " scene_epoch=" << f.sceneEpoch
              << " iso_quality=" << f.isoQuality
              << " poly_count=" << f.polyCount
              << " point_count=" << f.pointCount
              << " nesting_conflict=" << (f.nestingConflict ? 1 : 0)
              << " exception_seen=" << (f.exceptionSeen ? 1 : 0)
              << " cached=" << f.cached
              << " uploaded_now=" << f.uploadedNow
              << " empty_success=" << f.emptySuccess
              << " super_fallback=" << f.superFallback
              << " super_fallback_executed=" << (f.superFallbackExecuted ? 1 : 0)
              << " predicate_bits=" << f.predicateBits
              << " context_changed=" << (f.contextChanged ? 1 : 0)
              << " indices_take_unknown=" << (f.indicesTakeUnknown ? 1 : 0);
    if (UploadObsEnabled()) {
        const auto uploadProduct = f.uploadProduct.lock();
        const std::string uploadProductId =
            PointerText(uploadProduct ? uploadProduct.get() : nullptr);
        std::cout << " upload_calls=" << f.uploadCalls
                  << " upload_returns=" << f.uploadReturns
                  << " upload_ok=" << f.uploadOk
                  << " upload_empty=" << f.uploadEmpty
                  << " upload_fallback=" << f.uploadFallback
                  << " upload_reused=" << f.uploadReused
                  << " upload_identity_latched=" << f.uploadIdentityLatched
                  << " upload_start_us=" << f.uploadStartUs
                  << " upload_end_us=" << f.uploadEndUs
                  << " upload_us=" << f.uploadUs
                  << " upload_bytes=" << f.uploadBytes
                  << " upload_product_alive=" << (uploadProduct ? 1 : 0)
                  << " upload_product_token=" << UploadProductToken(f.uploadProduct)
                  << " upload_product_id=" << uploadProductId
                  << " upload_context=" << PointerText(f.uploadContext)
                  << " upload_context_time=" << f.uploadContextTime
                  << " upload_mapper=" << PointerText(f.uploadMapper)
                  << " upload_ibo=" << PointerText(f.uploadIbo)
                  << " upload_ibo_handle_before=" << f.uploadIboHandleBefore
                  << " upload_ibo_handle_after=" << f.uploadIboHandleAfter;
    }
    std::cout << std::endl;
}

} // namespace Primary3dDecomp
