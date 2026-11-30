#include <hip/hip_runtime.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <vector>

#define HIP_CHECK(call) do { hipError_t e=(call); if(e!=hipSuccess) throw std::runtime_error(hipGetErrorString(e)); } while(0)

__host__ __device__ static inline std::uint32_t nextBits(std::uint64_t& state,int bits) {
    state=(state*0x5deece66dULL+0xbULL)&((1ULL<<48)-1);
    return static_cast<std::uint32_t>(state>>(48-bits));
}
__host__ __device__ static inline std::uint64_t rngSignature(std::uint64_t seed) {
    std::uint64_t state=(seed^0x5deece66dULL)&((1ULL<<48)-1),h=1469598103934665603ULL;
    // The same integer stream used to initialize every R1.2.5 Perlin octave.
    for(int i=0;i<32;++i) {
        std::uint64_t v=(static_cast<std::uint64_t>(nextBits(state,26))<<27)|nextBits(state,27);
        h^=v;h*=1099511628211ULL;
    }
    return h;
}
__global__ void rngKernel(std::uint64_t first,std::uint64_t* out,std::size_t count) {
    std::size_t i=static_cast<std::size_t>(blockIdx.x)*blockDim.x+threadIdx.x;
    if(i<count)out[i]=rngSignature(first+i);
}
__global__ void fp64Kernel(double* out,std::size_t count,int iterations) {
    std::size_t i=static_cast<std::size_t>(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=count)return;
    double x=static_cast<double>((i&1023)+1)*0.0009765625;
    for(int n=0;n<iterations;++n)x=(x*1.00000011920928955078125+0.00000095367431640625)/(1.000000059604644775390625+x*0.0000001);
    out[i]=x;
}
__global__ void fp32Kernel(float* out,std::size_t count,int iterations) {
    std::size_t i=static_cast<std::size_t>(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=count)return;
    float x=static_cast<float>((i&1023)+1)*0.0009765625f;
    for(int n=0;n<iterations;++n)x=(x*1.00000011920928955078125f+0.00000095367431640625f)/(1.000000059604644775390625f+x*0.0000001f);
    out[i]=x;
}

template<class Launch> double timed(Launch launch,int repeats=5) {
    hipEvent_t a,b;HIP_CHECK(hipEventCreate(&a));HIP_CHECK(hipEventCreate(&b));
    HIP_CHECK(hipEventRecord(a));for(int i=0;i<repeats;++i)launch();HIP_CHECK(hipEventRecord(b));HIP_CHECK(hipEventSynchronize(b));
    float ms=0;HIP_CHECK(hipEventElapsedTime(&ms,a,b));HIP_CHECK(hipEventDestroy(a));HIP_CHECK(hipEventDestroy(b));return ms/1000.0/repeats;
}
int main(int argc,char** argv) try {
    const std::size_t count=argc>1?std::stoull(argv[1]):1U<<20;const int threads=256,blocks=static_cast<int>((count+threads-1)/threads);
    hipDeviceProp_t prop{};HIP_CHECK(hipGetDeviceProperties(&prop,0));
    std::cout<<"HIP device: "<<prop.name<<" arch="<<prop.gcnArchName<<" VRAM="<<std::fixed<<std::setprecision(2)<<prop.totalGlobalMem/(1024.0*1024*1024)<<" GiB\n";
    std::uint64_t* dRng=nullptr;HIP_CHECK(hipMalloc(&dRng,count*sizeof(*dRng)));
    hipLaunchKernelGGL(rngKernel,dim3(blocks),dim3(threads),0,0,0ULL,dRng,count);HIP_CHECK(hipDeviceSynchronize());
    std::vector<std::uint64_t> check(1024);HIP_CHECK(hipMemcpy(check.data(),dRng,check.size()*sizeof(check[0]),hipMemcpyDeviceToHost));
    for(std::size_t i=0;i<check.size();++i)if(check[i]!=rngSignature(i)){std::cerr<<"RNG mismatch at seed "<<i<<'\n';return 2;}
    double rngSec=timed([&]{hipLaunchKernelGGL(rngKernel,dim3(blocks),dim3(threads),0,0,0ULL,dRng,count);});

    constexpr int iterations=512;double* d64=nullptr;float* d32=nullptr;HIP_CHECK(hipMalloc(&d64,count*sizeof(double)));HIP_CHECK(hipMalloc(&d32,count*sizeof(float)));
    double fp64Sec=timed([&]{hipLaunchKernelGGL(fp64Kernel,dim3(blocks),dim3(threads),0,0,d64,count,iterations);});
    double fp32Sec=timed([&]{hipLaunchKernelGGL(fp32Kernel,dim3(blocks),dim3(threads),0,0,d32,count,iterations);});
    std::vector<double> check64(1024);std::vector<float> check32(1024);
    HIP_CHECK(hipMemcpy(check64.data(),d64,check64.size()*sizeof(double),hipMemcpyDeviceToHost));
    HIP_CHECK(hipMemcpy(check32.data(),d32,check32.size()*sizeof(float),hipMemcpyDeviceToHost));
    std::size_t mismatch64=0,mismatch32=0;double fp32Relative=0.0;
    for(std::size_t i=0;i<check64.size();++i){
        double a=static_cast<double>((i&1023)+1)*0.0009765625;
        float b=static_cast<float>((i&1023)+1)*0.0009765625f;
        for(int n=0;n<iterations;++n){a=(a*1.00000011920928955078125+0.00000095367431640625)/(1.000000059604644775390625+a*0.0000001);b=(b*1.00000011920928955078125f+0.00000095367431640625f)/(1.000000059604644775390625f+b*0.0000001f);}
        std::uint64_t au,gu;std::uint32_t bu,hu;std::memcpy(&au,&a,8);std::memcpy(&gu,&check64[i],8);std::memcpy(&bu,&b,4);std::memcpy(&hu,&check32[i],4);
        mismatch64+=au!=gu;mismatch32+=bu!=hu;fp32Relative=std::max(fp32Relative,std::abs(static_cast<double>(check32[i])-check64[i])/std::max(1e-300,std::abs(check64[i])));
    }
    HIP_CHECK(hipFree(dRng));HIP_CHECK(hipFree(d64));HIP_CHECK(hipFree(d32));
    const double ops=static_cast<double>(count)*iterations*5.0;
    std::cout<<"Exact Java RNG signatures validated for seeds 0..1023\n"
             <<"Batched RNG: "<<count/rngSec/1e6<<" million seeds/s (32 nextDouble-equivalent draws)\n"
             <<"FP64 arithmetic microbenchmark: "<<ops/fp64Sec/1e9<<" estimated GOPS\n"
             <<"FP32 arithmetic microbenchmark: "<<ops/fp32Sec/1e9<<" estimated GOPS\n"
             <<"FP32/FP64 ratio: "<<fp64Sec/fp32Sec<<"x\n"
             <<"CPU/GPU arithmetic bit mismatches (1024): FP64="<<mismatch64<<", FP32="<<mismatch32<<"\n"
             <<"Maximum FP32-vs-FP64 relative difference: "<<std::scientific<<fp32Relative<<"\n";
    return 0;
} catch(const std::exception& e) { std::cerr<<"HIP probe failed: "<<e.what()<<'\n';return 1; }
