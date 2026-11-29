#include "ThicknessCudaPath.h"
#include "ThicknessCudaBackendApi.h"
#include "ThicknessFieldView.h"
#include "ThicknessRayMath.h"
#include <cuda_runtime.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace ThicknessCudaPath
{
namespace
{
using Field = ThicknessFieldView::Field;
using Prepared = ThicknessRayMath::Prepared;
using RayValue = ThicknessRayMath::RayValue;

__global__ void PrepareKernel(Field field,const Measurement* requests,Prepared* prepared,
    Params params,std::size_t count)
{
    const auto index=std::size_t(blockIdx.x)*blockDim.x+threadIdx.x;
    if(index>=count)return;
    prepared[index]=ThicknessRayMath::Prepare(field,requests[index].source,params);
}
__global__ void RayKernel(Field field,const Measurement* requests,const Prepared* prepared,
    RayValue* rays,Params params,std::size_t count)
{
    const auto index=std::size_t(blockIdx.x)*blockDim.x+threadIdx.x;
    if(index>=count)return;
    const auto di=unsigned(blockIdx.y)+1;
    rays[std::size_t(di)*count+index]=prepared[index].valid
        ?ThicknessRayMath::MeasureRay(field,requests[index].source,prepared[index],di,params)
        :RayValue{};
}
__global__ void NormalRayKernel(Field field,const Measurement* requests,Prepared* prepared,
    RayValue* rays,Params params,std::size_t count)
{
    const auto index=std::size_t(blockIdx.x)*blockDim.x+threadIdx.x;
    if(index>=count)return;
    const auto result=prepared[index].valid
        ?ThicknessRayMath::MeasureRay(field,requests[index].source,prepared[index],0,params)
        :RayValue{};
    rays[index]=result;
    if(result.fatal)prepared[index].valid=false;
}
__global__ void FinishKernel(const Prepared* prepared,const RayValue* rays,Value* results,
    Params params,std::size_t count)
{
    const auto index=std::size_t(blockIdx.x)*blockDim.x+threadIdx.x;
    if(index>=count)return;
    results[index]=ThicknessRayMath::FinishValue(prepared[index],rays+index,count,params);
}
void Check(cudaError_t status)
{
    if (status!=cudaSuccess) throw std::runtime_error(cudaGetErrorString(status));
}
class Implementation final : public Client
{
    Field m_field;
    std::vector<void*> m_allocations;
    static constexpr std::size_t MeasurementBatch=4096*9;
    Measurement* m_measurements=nullptr;
    Value* m_values=nullptr;
    Prepared* m_prepared=nullptr;
    RayValue* m_rays=nullptr;
    cudaStream_t m_stream=nullptr;
    cudaEvent_t m_start=nullptr,m_finish=nullptr;
    bool m_profile=false;
    std::size_t m_profileRequests=0,m_profileBatches=0;
    double m_kernelMs=0,m_measureMs=0;
    std::chrono::steady_clock::time_point m_lastReport=std::chrono::steady_clock::now();
    void Report() const
    {
        std::fprintf(stderr,"WallCuda requests=%zu batches=%zu kernelMs=%.3f hostMeasureMs=%.3f\n",
            m_profileRequests,m_profileBatches,m_kernelMs,m_measureMs);
    }
    void* Upload(const void* source,std::size_t bytes,const std::function<void()>& check)
    {
        if (!bytes) return nullptr;
        void* pointer=nullptr;
        Check(cudaMalloc(&pointer,bytes));
        m_allocations.push_back(pointer);
        UploadChunks(bytes, check, [&](std::size_t offset, std::size_t count) {
            Check(cudaMemcpy(static_cast<unsigned char*>(pointer) + offset,
                static_cast<const unsigned char*>(source) + offset, count, cudaMemcpyHostToDevice));
        });
        return pointer;
    }
public:
    void Initialize(const Input& input, const std::function<void()>& check)
    {
        if (check) check();
        int deviceCount = 0;
        Check(cudaGetDeviceCount(&deviceCount));
        if (deviceCount <= 0) throw std::runtime_error("No CUDA device is available.");
        m_allocations.reserve(10);
        m_field=Field::FromInput(input);
        m_field.values=static_cast<const std::uint8_t*>(Upload(input.values,input.valueBytes,check));
        m_field.mask=static_cast<const std::uint8_t*>(Upload(input.mask,input.maskBytes,check));
        m_field.signs=static_cast<const std::int8_t*>(Upload(input.signs,input.signCount,check));
        m_field.offsets=static_cast<const std::uint32_t*>(
            Upload(input.offsets,input.offsetCount*sizeof(std::uint32_t),check));
        m_field.children=static_cast<const std::int8_t*>(Upload(input.children,input.childBytes,check));
        if (check) check();
        Check(cudaStreamCreateWithFlags(&m_stream,cudaStreamNonBlocking));
        const auto profile=std::getenv("MVVCVTK_WALL_PROFILE");
        m_profile=profile&&profile[0]=='1'&&!profile[1];
        if(m_profile)
        {
            Check(cudaEventCreate(&m_start));
            Check(cudaEventCreate(&m_finish));
        }
        Check(cudaMalloc(&m_measurements,MeasurementBatch*sizeof(Measurement)));
        m_allocations.push_back(m_measurements);
        Check(cudaMalloc(&m_values,MeasurementBatch*sizeof(Value)));
        m_allocations.push_back(m_values);
        Check(cudaMalloc(&m_prepared,MeasurementBatch*sizeof(Prepared)));
        m_allocations.push_back(m_prepared);
        Check(cudaMalloc(&m_rays,MeasurementBatch*17*sizeof(RayValue)));
        m_allocations.push_back(m_rays);
    }
    ~Implementation() override
    {
        if(m_profile&&m_profileRequests)Report();
        if(m_start)cudaEventDestroy(m_start);
        if(m_finish)cudaEventDestroy(m_finish);
        if (m_stream) cudaStreamDestroy(m_stream);
        for (auto p:m_allocations) cudaFree(p);
    }
    std::vector<Value> Measure(const std::vector<Measurement>& requests,const Params& params,
        const std::function<void()>& check) override
    {
        if(!params.directionCount||params.directionCount>17)
            throw std::runtime_error("Invalid CUDA wall direction count.");
        const auto started=std::chrono::steady_clock::now();
        std::vector<Value> results(requests.size());
        for(std::size_t begin=0;begin<requests.size();begin+=MeasurementBatch)
        {
            check();
            const auto count=std::min(MeasurementBatch,requests.size()-begin);
            Check(cudaMemcpyAsync(m_measurements,requests.data()+begin,count*sizeof(Measurement),
                cudaMemcpyHostToDevice,m_stream));
            if(m_profile)Check(cudaEventRecord(m_start,m_stream));
            const unsigned blocks=unsigned((count+63)/64);
            PrepareKernel<<<blocks,64,0,m_stream>>>(m_field,m_measurements,m_prepared,params,count);
            Check(cudaGetLastError());
            NormalRayKernel<<<blocks,64,0,m_stream>>>(m_field,m_measurements,m_prepared,m_rays,params,count);
            Check(cudaGetLastError());
            if(params.directionCount>1)
                RayKernel<<<dim3(blocks,params.directionCount-1),64,0,m_stream>>>(
                    m_field,m_measurements,m_prepared,m_rays,params,count);
            Check(cudaGetLastError());
            FinishKernel<<<blocks,64,0,m_stream>>>(m_prepared,m_rays,m_values,params,count);
            Check(cudaGetLastError());
            if(m_profile)Check(cudaEventRecord(m_finish,m_stream));
            Check(cudaMemcpyAsync(results.data()+begin,m_values,count*sizeof(Value),
                cudaMemcpyDeviceToHost,m_stream));
            Check(cudaStreamSynchronize(m_stream));
            if(m_profile)
            {
                float ms=0;
                Check(cudaEventElapsedTime(&ms,m_start,m_finish));
                m_kernelMs+=ms;
                ++m_profileBatches;
            }
        }
        if(m_profile)
        {
            m_profileRequests+=requests.size();
            const auto now=std::chrono::steady_clock::now();
            m_measureMs+=std::chrono::duration<double,std::milli>(now-started).count();
            if(now-m_lastReport>std::chrono::seconds(10))
            {
                Report();
                m_lastReport=now;
            }
        }
        return results;
    }
};
} // namespace
std::unique_ptr<Client> Create(const Input& input, const std::function<void()>& check)
{
    auto client=std::make_unique<Implementation>();
    client->Initialize(input, check);
    if (check) check();
    return client;
}
} // namespace ThicknessCudaPath
