#include "SurfaceDeterminationAlgorithm.h"
#ifndef MVVCVTK_SURFACE_REFERENCE_AUDIT
// 正式几何依赖候选版本的块存储；原始参考结果仍使用独立的旧容器。
#include "SurfaceGeometryStorage.h"
#endif
#include "SurfaceDeterminationTestSupport.h"
#include "SurfaceMeasurementSerialization.h"
#include <Windows.h>
#include <Psapi.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <fcntl.h>
#include <io.h>

namespace {
using SurfaceAudit::Write;
using SurfaceAudit::WriteResult;
class CountBuffer final : public std::streambuf {
public:
    std::uint64_t bytes=0;
protected:
    std::streamsize xsputn(const char *,std::streamsize count) override{bytes+=std::uint64_t(count);return count;}
    int_type overflow(int_type value) override{if(!traits_type::eq_int_type(value,traits_type::eof()))++bytes;return traits_type::not_eof(value);}
};
#ifndef MVVCVTK_SURFACE_REFERENCE_AUDIT
template <class Value> void WriteRaw(std::ofstream& out,const Value& value) {
    out.write(reinterpret_cast<const char*>(&value),sizeof(Value));
}
void WriteBlob(std::ofstream& out,const void* data,std::size_t bytes) {
    if(bytes)out.write(static_cast<const char*>(data),static_cast<std::streamsize>(bytes));
}
template <class Value> void WriteReadArray(std::ofstream& out,const MeshReadArray<Value>& values) {
    WriteRaw<std::uint64_t>(out,static_cast<std::uint64_t>(values.size()));
    for(std::size_t offset=0;offset<values.size();) {
        const auto chunk=values.GetChunk(offset,65536);
        if(chunk.error!=MeshReadError::None)throw std::runtime_error("payload dump read failed.");
        WriteBlob(out,chunk.values.data(),chunk.values.size()*sizeof(Value));
        offset=chunk.nextOffset;
    }
}
void WritePayloadFields(std::ofstream& out,const std::vector<MeshField>& fields) {
    WriteRaw<std::uint64_t>(out,static_cast<std::uint64_t>(fields.size()));
    for(const auto& field:fields) {
        WriteRaw<std::uint64_t>(out,static_cast<std::uint64_t>(field.name.size()));
        WriteBlob(out,field.name.data(),field.name.size());
        WriteRaw<std::uint64_t>(out,static_cast<std::uint64_t>(field.componentCount));
        WriteRaw<std::uint64_t>(out,static_cast<std::uint64_t>(field.activeRoles));
        WriteReadArray(out,field.values);
    }
}
void WritePayloadDump(const SurfacePreparedGeometry& prepared,const std::string& path) {
    if(!prepared.mesh)throw std::runtime_error("Prepared mesh is unavailable.");
    const auto temporary=path+".tmp";
    try {
        std::ofstream out(temporary,std::ios::binary);
        if(!out)throw std::runtime_error("Cannot create payload dump.");
        const auto& frame=prepared.mesh->GetCoordinateFrame();
        WriteRaw<std::uint64_t>(out,static_cast<std::uint64_t>(frame.size()));
        WriteBlob(out,frame.data(),frame.size());
        WriteReadArray(out,prepared.mesh->GetPointValues());
        WriteReadArray(out,prepared.mesh->GetTriangleIndices());
        WritePayloadFields(out,prepared.mesh->GetPointFields());
        WritePayloadFields(out,prepared.mesh->GetCellFields());
        out.close();
        if(!out)throw std::runtime_error("Cannot write payload dump.");
        std::error_code error;
        std::filesystem::rename(temporary,path,error);
        if(error)throw std::runtime_error("Cannot replace payload dump: "+error.message());
    } catch(...) {
        std::error_code ignored;
        std::filesystem::remove(temporary,ignored);
        throw;
    }
}
#endif
} // namespace
int main(int argc, char **argv) {
    if (argc < 7) {
        std::cerr << "SurfaceAccelerationAudit raw nx ny nz iso output-prefix [--metrics-only|--binary-stdout] "
                     "[--roi-box xmin xmax ymin ymax zmin zmax] [--work-limit bytes] [--retry-finalizer-fault] "
                     "[--largest|--seed-model x y z] [--repeat 2..8] [--alternate-cpu-plan] [--full-measurements] [--spacing sx sy sz] [--prepare-formal]\n";
        return 2;
    }
    try {
        bool streamBinary=false,metricsOnly=false,retryFinalizerFault=false,fullMeasurements=false,prepareFormal=false;
        std::optional<std::array<double,6>> roiBounds;
        WorkLimit workingLimit;
        unsigned repeats=1;
        bool alternateCpuPlan=false;
        std::string payloadDump;
        bool hasSelection=false;
        auto selection=SurfaceComponentSelection::All;
        std::optional<std::array<double,3>> seedModel;
        std::array<double,3> spacing{0.1537,0.1537,0.1537};
        for(int i=7;i<argc;++i) {
            const std::string_view option(argv[i]);
            if(option=="--binary-stdout" || option=="--metrics-only") {
                if(streamBinary || metricsOnly)return 2;
                streamBinary=option=="--binary-stdout";metricsOnly=!streamBinary;
            } else if(option=="--prepare-formal") {
#ifdef MVVCVTK_SURFACE_REFERENCE_AUDIT
                std::cerr << "--prepare-formal is supported only by SurfaceAccelerationAudit.\n";
                return 2;
#else
                if(prepareFormal)return 2;prepareFormal=true;
#endif
            } else if(option=="--payload-dump") {
#ifdef MVVCVTK_SURFACE_REFERENCE_AUDIT
                std::cerr << "--payload-dump is supported only by SurfaceAccelerationAudit.\n";
                return 2;
#else
                if(!payloadDump.empty() || ++i>=argc)return 2;
                payloadDump=argv[i];
#endif
            } else if(option=="--full-measurements") {
                if(fullMeasurements)return 2;
                fullMeasurements=true;
            } else if(option=="--alternate-cpu-plan") {
                if(alternateCpuPlan)return 2;
                alternateCpuPlan=true;
            } else if(option=="--repeat") {
                if(repeats!=1 || ++i>=argc)return 2;
                std::size_t parsed=0;const auto value=std::stoul(argv[i],&parsed);
                if(parsed!=std::strlen(argv[i]) || value<2 || value>8)return 2;
                repeats=unsigned(value);
            } else if(option=="--largest" || option=="--seed-model") {
                if(hasSelection)return 2;
                hasSelection=true;
                selection=option=="--largest"?SurfaceComponentSelection::Largest:SurfaceComponentSelection::Seeded;
                if(selection==SurfaceComponentSelection::Seeded){
                    if(argc-i<4)return 2;
                    seedModel.emplace();
                    for(auto &value:*seedModel){value=std::stod(argv[++i]);if(!std::isfinite(value))return 2;}
                }
            } else if(option=="--work-limit") {
                if(workingLimit.GetValue() || ++i>=argc || argv[i][0]=='-')return 2;
                std::size_t parsed=0;
                const auto bytes=std::stoull(argv[i],&parsed);
                if(parsed!=std::strlen(argv[i]) || bytes>SIZE_MAX)return 2;
                workingLimit=static_cast<std::size_t>(bytes);
            } else if(option=="--spacing") {
                if(argc-i<4)return 2;
                for(auto &value:spacing){
                    if(++i>=argc)return 2;
                    std::size_t parsed=0;
                    value=std::stod(argv[i],&parsed);
                    if(parsed!=std::strlen(argv[i]) || !std::isfinite(value) || value<=0)return 2;
                }
            } else if(option=="--retry-finalizer-fault") {
                if(retryFinalizerFault)return 2;
                retryFinalizerFault=true;
            } else if(option=="--roi-box") {
                if(roiBounds || argc-i<7)return 2;
                roiBounds.emplace();
                for(auto &value:*roiBounds)value=std::stod(argv[++i]);
                for(unsigned axis=0;axis<3;++axis)
                    if(!std::isfinite((*roiBounds)[2*axis]) || !std::isfinite((*roiBounds)[2*axis+1]) ||
                        (*roiBounds)[2*axis]>=(*roiBounds)[2*axis+1])return 2;
            } else return 2;
        }
        if(alternateCpuPlan && repeats==1)return 2;
        if(!payloadDump.empty() && !prepareFormal)return 2;
        if(!payloadDump.empty() && repeats>1)return 2;
        const std::array<int, 3> dimensions{std::stoi(argv[2]), std::stoi(argv[3]), std::stoi(argv[4])};
        for (auto n : dimensions)
            if (n < 2)
                return 2;
        // 只向 VTK 自有数组读取，不另建整卷测试副本。
        auto image = vtkSmartPointer<vtkImageData>::New();
        image->SetDimensions(dimensions.data());
        image->SetSpacing(spacing[0], spacing[1], spacing[2]);
        image->AllocateScalars(VTK_FLOAT, 1);
        const auto count = std::size_t(dimensions[0]) * dimensions[1] * dimensions[2];
        std::ifstream raw(argv[1], std::ios::binary);
        if (!raw.read(static_cast<char *>(image->GetScalarPointer()), count * sizeof(float)) ||
            raw.peek() != std::char_traits<char>::eof())
            return 2;
        image->GetPointData()->GetScalars()->Modified();
        VtkDataBridge bridge;
        const auto payload = bridge.CreateImagePayload(image, {});
        const auto ref = GetTestDataRef(1);
        const auto data =
            std::make_shared<const DataRevision>(DataRevision{ref, DataTypes::imageGrid3D, {}, payload, {}});
        const auto source = std::make_shared<const VtkImageGridView>(
            VtkImageGridView{{}, DataBinding{std::string(primaryVolumeBinding), ref, 1}, data, image, {}});
        auto params = SurfaceTest::GetParams(SurfaceDeterminationMethod::GlobalAutomatic);
        params.componentSelection = selection;
        params.seedModelPoint=seedModel;
        params.minimumObjectVoxels = 0;
        params.initialIsoValue = std::stod(argv[5]);
        // P2 防线：无条件记录 ISO 阈值原文与 IEEE-754 位模式。A/B 比较必须断言位模式一致；
        // 未加引号的 PowerShell double 实参会被 G15 文本化（0.042059217372962754 -> 0.0420592173729628，+7 ULP）。
        {
            std::uint64_t isoBits = 0;
            std::memcpy(&isoBits, &*params.initialIsoValue, sizeof(isoBits));
            std::fprintf(stderr, "ISO_DIAG text=\"%s\" bits=0x%016llx\n",
                         argv[5], static_cast<unsigned long long>(isoBits));
            std::fflush(stderr);
        }
        SurfaceAlgorithmInputs inputs;
        if(roiBounds){
            inputs.roi=SurfaceTest::BuildRoi(source,*roiBounds);
            if(!inputs.roi)return 2;
            params.analysisRoi=inputs.roi->GetRevision();
        }
        for(unsigned round=0;round<repeats;++round){
        if(alternateCpuPlan && !SetEnvironmentVariableA("MVVCVTK_SURFACE_CPU_PARALLEL",round%2?"0":"1"))return 2;
        const auto outputPrefix=std::string(argv[6])+(repeats>1?"-r"+std::to_string(round+1):"");
        PROCESS_MEMORY_COUNTERS_EX before{};
        before.cb = sizeof(before);
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&before),
                             sizeof(before));
        const auto start = std::chrono::steady_clock::now();
        auto result = SurfaceDeterminationAlgorithm::BuildSurface(
            source, params, workingLimit, [] { return false; }, {},inputs);
        std::optional<SurfaceResultStatus> precedingStatus;
        SurfaceFailureReason precedingReason=SurfaceFailureReason::None;
        if(retryFinalizerFault){
            if((result.status!=SurfaceResultStatus::Cancelled && result.failureReason!=SurfaceFailureReason::InternalError) ||
                !result.points.empty() || !result.objects.empty() || !result.triangleIndices.empty() ||
                !result.triangleValidity.empty() || !result.interfaces.empty())return 2;
            precedingStatus=result.status;precedingReason=result.failureReason;
            if(!SetEnvironmentVariableA("MVVCVTK_SURFACE_FINALIZER_TEST_FAULT","0"))return 2;
            result=SurfaceDeterminationAlgorithm::BuildSurface(
                source,params,workingLimit,[]{return false;},{},inputs);
        }
        bool formalPrepared=false;
        double formalMs=0;
#ifndef MVVCVTK_SURFACE_REFERENCE_AUDIT
        std::shared_ptr<const SurfacePreparedGeometry> formal;
        if(prepareFormal && result.status==SurfaceResultStatus::Succeeded) {
            const auto formalStart=std::chrono::steady_clock::now();
            formal=PrepareSurfaceGeometry(result,"RAS",params.componentSelection==SurfaceComponentSelection::All && !params.analysisRoi,[]{return false;});
            formalMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-formalStart).count();
            if(!formal || !formal->mesh || !formal->mesh->GetValid() || formal->mesh->GetPointValues().size()!=result.points.size()*3
                || formal->mesh->GetTriangleIndices().size()!=result.triangleIndices.size())throw std::runtime_error("Formal block storage did not preserve the complete result.");
            formalPrepared=true;
            if(!payloadDump.empty()){WritePayloadDump(*formal,payloadDump);std::cerr<<"SURFACE_PAYLOAD_DUMP path="<<payloadDump<<'\n';}
        }
#endif
        const auto elapsed =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        PROCESS_MEMORY_COUNTERS_EX after{};
        after.cb = sizeof(after);
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&after),
                             sizeof(after));
        if (streamBinary) {
            // 管道流式校验完整结果，避免大体量回归重复写入数 GiB 文件。
            if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 2;
            if(repeats>1){CountBuffer buffer;std::ostream count(&buffer);WriteResult(count,result,fullMeasurements);Write(std::cout,buffer.bytes);}
            WriteResult(std::cout, result,fullMeasurements);
            std::cout.flush();
            if (!std::cout) return 2;
        } else if(!metricsOnly) {
            std::ofstream binary(outputPrefix + ".bin", std::ios::binary);
            WriteResult(binary, result,fullMeasurements);
            if(!binary) return 2;
        }
        std::ofstream json(outputPrefix + ".json");
        json << std::setprecision(17) << "{\"status\":" << unsigned(result.status)
             << ",\"points\":" << result.points.size()
             << ",\"triangles\":" << result.triangleIndices.size() / 3 << ",\"totalMs\":" << elapsed
             << ",\"seedMs\":" << result.execution.seedMs
             << ",\"refinementMs\":" << result.execution.refinementMs

#ifndef MVVCVTK_SURFACE_REFERENCE_AUDIT
             << ",\"componentsMs\":" << result.componentsMs
             << ",\"componentSelectionMs\":" << result.componentSelectionMs
             << ",\"componentCandidateCount\":" << result.componentCandidateCount
             << ",\"componentSelectionPointVisits\":" << result.componentSelectionPointVisits
             << ",\"largestPointSamplingMs\":" << result.largestPointSamplingMs
             << ",\"largestPointCount\":" << result.largestPointCount
             << ",\"largestTriangleCount\":" << result.largestTriangleCount
             << ",\"meshPreparationMs\":" << result.meshPreparationMs
             << ",\"pointSamplingMs\":" << result.pointSamplingMs
             << ",\"outputMs\":" << result.outputMs
             << ",\"seedClassificationCacheBytes\":" << result.seedClassificationCacheBytes
             << ",\"seedClassifiedNodeCount\":" << result.seedClassifiedNodeCount
             << ",\"seedUniformCellCount\":" << result.seedUniformCellCount
             << ",\"seedCacheBudgetFallbackCount\":" << result.seedCacheBudgetFallbackCount
             << ",\"cudaPointCount\":" << result.cudaPointCount
             << ",\"cudaDeviceBytes\":" << result.cudaDeviceBytes
             << ",\"cudaHostBufferBytes\":" << result.cudaHostBufferBytes
             << ",\"cudaBatchCount\":" << result.cudaBatchCount
             << ",\"cudaBatchCapacity\":" << result.cudaBatchCapacity
             << ",\"cudaSlotCount\":" << result.cudaSlotCount
             << ",\"cudaBatchMaxPoints\":" << result.cudaBatchMaxPoints
             << ",\"cudaStartAttempted\":" << unsigned(result.cudaStartAttempted)
             << ",\"cudaStartActive\":" << unsigned(result.cudaStartActive)
             << ",\"cudaHostCreditBytes\":" << result.cudaHostCreditBytes
             << ",\"cudaDeviceLimitBytes\":" << result.cudaDeviceLimitBytes
             << ",\"seedDenseEdgeActive\":" << unsigned(result.seedDenseEdgeActive)
             << ",\"seedDenseEdgeBytes\":" << result.seedDenseEdgeBytes
             << ",\"seedRequestedBlockDepth\":" << result.seedRequestedBlockDepth
             << ",\"seedEffectiveBlockDepth\":" << result.seedEffectiveBlockDepth
             << ",\"topologyEdgeKeysPacked\":" << unsigned(result.topologyEdgeKeysPacked)
             << ",\"componentOrderPacked\":" << unsigned(result.componentOrderPacked)
             << ",\"cudaFinalizeThreads\":" << result.cudaFinalizeThreads
             << ",\"cudaFinalizeWorkspaceBound\":" << result.cudaFinalizeWorkspaceBound
             << ",\"estimatedWorkingBytes\":" << result.requiredBytes
             << ",\"cudaProfilingRequested\":" << result.cudaProfilingRequested
             << ",\"cudaStartMs\":" << result.cudaStartMs
             << ",\"cudaIndexMs\":" << result.cudaIndexMs
             << ",\"cudaSubmitMs\":" << result.cudaSubmitMs
             << ",\"cudaCollectMs\":" << result.cudaCollectMs
             << ",\"cudaFinalizeMs\":" << result.cudaFinalizeMs
             << ",\"cudaPipelineMs\":" << result.cudaPipelineMs
             << ",\"adaptiveCalibrationHit\":" << result.adaptiveCalibrationHit
             << ",\"adaptiveSkippedStartup\":" << result.adaptiveSkippedStartup
             << ",\"adaptiveCpuPrefixThreads\":" << result.adaptiveCpuPrefixThreads
             << ",\"adaptiveCalibrationBytes\":" << result.adaptiveCalibrationBytes
             << ",\"adaptiveCpuPrefixPoints\":" << result.adaptiveCpuPrefixPoints
             << ",\"adaptiveGpuPilotPoints\":" << result.adaptiveGpuPilotPoints
             << ",\"adaptiveKeptGpu\":" << result.adaptiveKeptGpu
             << ",\"adaptiveEstimateAvailable\":" << result.adaptiveEstimateAvailable
             << ",\"adaptiveCpuPrefixMs\":" << result.adaptiveCpuPrefixMs
             << ",\"adaptiveGpuPilotMs\":" << result.adaptiveGpuPilotMs
             << ",\"adaptiveStartupMs\":" << result.adaptiveStartupMs
             << ",\"adaptiveCpuEstimateMs\":" << result.adaptiveCpuEstimateMs
             << ",\"adaptiveGpuEstimateMs\":" << result.adaptiveGpuEstimateMs
             << ",\"cudaCloseMs\":" << result.cudaCloseMs
             << ",\"cpuSamplingMs\":" << result.cpuSamplingMs
             << ",\"cudaProfileEventsAvailable\":" << result.cudaProfile.eventsAvailable
             << ",\"cudaProfileComplete\":" << result.cudaProfile.complete
             << ",\"cudaProfileFailed\":" << result.cudaProfile.failed
             << ",\"cudaProfileSubmittedBatches\":" << result.cudaProfile.submittedBatchCount
             << ",\"cudaProfileMeasuredBatches\":" << result.cudaProfile.measuredBatchCount
             << ",\"cudaProfileMeasuredPoints\":" << result.cudaProfile.measuredPointCount
             << ",\"cudaSlabUploadCount\":" << result.cudaProfile.slabUploadCount
             << ",\"cudaSlabUploadBytes\":" << result.cudaProfile.slabUploadBytes
             << ",\"cudaEventSetupMs\":" << result.cudaProfile.eventSetupMs
             << ",\"cudaSlabWaitMs\":" << result.cudaProfile.slabWaitMs
             << ",\"cudaSlabUploadHostMs\":" << result.cudaProfile.slabUploadHostMs
             << ",\"cudaPointUploadMs\":" << result.cudaProfile.pointUploadMs
             << ",\"cudaKernelMs\":" << result.cudaProfile.kernelMs
             << ",\"cudaSampleDownloadMs\":" << result.cudaProfile.sampleDownloadMs
             << ",\"cpuThreadCount\":" << result.cpuThreadCount
             << ",\"availablePhysicalCores\":" << result.availablePhysicalCores
             << ",\"availableLogicalThreads\":" << result.availableLogicalThreads
             << ",\"plannedCpuThreads\":" << result.plannedCpuThreads
             << ",\"componentCpuThreads\":" << result.componentCpuThreads
             << ",\"componentCpuPointCount\":" << result.componentCpuPointCount
             << ",\"componentWorkspaceBound\":" << result.componentWorkspaceBound
             << ",\"componentBudgetFallbackCount\":" << result.componentBudgetFallbackCount
             << ",\"componentParallelMs\":" << result.componentParallelMs

#endif
             << ",\"formalPrepared\":" << (formalPrepared?"true":"false") << ",\"formalPreparationMs\":" << formalMs
             << ",\"beforePrivateBytes\":" << before.PrivateUsage
             << ",\"peakPrivateBytes\":" << after.PeakPagefileUsage
             << ",\"retainedPrivateBytes\":" << after.PrivateUsage
             << ",\"peakWorkingBytes\":" << after.PeakWorkingSetSize
             << ",\"precedingFaultStatus\":" << (precedingStatus?int(*precedingStatus):-1)
             << ",\"precedingFaultReason\":" << int(precedingReason)
             << ",\"measurementSchema\":" << (fullMeasurements?2:1)
             << ",\"round\":" << round+1 << ",\"peakScope\":\"process-so-far\"}\n";
        if (!streamBinary) std::cout << "points=" << result.points.size() << " triangles=" << result.triangleIndices.size() / 3
                  << " totalMs=" << elapsed << " peakPrivate=" << after.PeakPagefileUsage << '\n';
        if (result.status != SurfaceResultStatus::Succeeded)
            std::cerr << result.message << '\n';
        if(result.status!=SurfaceResultStatus::Succeeded)return 1;
        } // 每轮结果在下一次计算前释放，只读 source/ROI 在同一进程复用。
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
