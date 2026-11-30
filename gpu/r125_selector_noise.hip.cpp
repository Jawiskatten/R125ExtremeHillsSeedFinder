#if defined(R125_CUDA_BACKEND)
#include <cuda_runtime.h>
using hipError_t = cudaError_t;
using hipEvent_t = cudaEvent_t;
constexpr auto hipSuccess = cudaSuccess;
constexpr auto hipMemcpyHostToDevice = cudaMemcpyHostToDevice;
constexpr auto hipMemcpyDeviceToHost = cudaMemcpyDeviceToHost;
#define hipGetErrorString cudaGetErrorString
#define hipGetLastError cudaGetLastError
#define hipEventCreate cudaEventCreate
#define hipEventDestroy cudaEventDestroy
#define hipEventRecord cudaEventRecord
#define hipEventSynchronize cudaEventSynchronize
#define hipEventElapsedTime cudaEventElapsedTime
#define hipMalloc cudaMalloc
#define hipFree cudaFree
#define hipMemcpy cudaMemcpy
#define hipMemset cudaMemset
#define HIP_CHECK(call) do { hipError_t e=(call); if(e!=hipSuccess) throw std::runtime_error(hipGetErrorString(e)); } while(0)
#define hipLaunchKernelGGL(kernel, grid, block, shared, stream, ...) kernel<<<grid,block,shared,stream>>>(__VA_ARGS__)
#else
#include <hip/hip_runtime.h>
#define HIP_CHECK(call) do { hipError_t e=(call); if(e!=hipSuccess) throw std::runtime_error(hipGetErrorString(e)); } while(0)
#endif
#include "r125_gpu_backend.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <mutex>
#include <vector>
#include <unordered_map>


namespace {
constexpr int NX=5,NY=17,NZ=5,POINTS=NX*NY*NZ,SELECTOR_OCTAVES=8,TOTAL_OCTAVES=56;
constexpr int LOW_OFFSET=0,HIGH_OFFSET=16,SELECTOR_OFFSET=32,DEPTH_OFFSET=40;
constexpr int SCOUT_COLUMNS=9;
constexpr int OUTPUTS=POINTS*3+NX*NZ;
constexpr double SCALE=684.41200000000003;

struct PerlinState { std::uint8_t p[512];double ox,oy,oz; };
using NoiseJob=R125GpuDensityJob;

__host__ __device__ std::uint32_t nextBits(std::uint64_t& s,int bits) {
    s=(s*0x5deece66dULL+0xbULL)&((1ULL<<48)-1);
    return static_cast<std::uint32_t>(s>>(48-bits));
}
__host__ __device__ int nextInt(std::uint64_t& s,int bound) {
    if((bound&(bound-1))==0)return static_cast<int>((static_cast<std::int64_t>(bound)*nextBits(s,31))>>31);
    for(;;){int bits=static_cast<int>(nextBits(s,31)),v=bits%bound;
        if(static_cast<std::int32_t>(static_cast<std::uint32_t>(bits)-v+bound-1)>=0)return v;}
}
__host__ __device__ double nextDouble(std::uint64_t& s) {
    const std::uint64_t a=nextBits(s,26),b=nextBits(s,27);
    return static_cast<double>((a<<27)+b)/9007199254740992.0;
}
__host__ __device__ void skipPerlin(std::uint64_t& rng) {
    (void)nextDouble(rng);(void)nextDouble(rng);(void)nextDouble(rng);
    for(int i=0;i<256;++i)(void)nextInt(rng,256-i);
}
__host__ __device__ void initPerlin(std::uint64_t& rng,PerlinState& n) {
    n.ox=nextDouble(rng)*256.0;n.oy=nextDouble(rng)*256.0;n.oz=nextDouble(rng)*256.0;
    for(int i=0;i<256;++i)n.p[i]=static_cast<std::uint8_t>(i);
    for(int i=0;i<256;++i){const int j=i+nextInt(rng,256-i);const std::uint8_t v=n.p[i];n.p[i]=n.p[j];n.p[j]=v;n.p[i+256]=n.p[i];}
}
// Parallel exact Fisher-Yates draw generation adapted from Beta's P20 path.
// Each lane speculates the Java LCG draw for its assigned bounds, while the
// order-dependent swaps remain serial. Rejection sampling is rare, but if any
// bound rejects, lane 0 restores the RNG state and replays vanilla nextInt.
__device__ __forceinline__ std::uint64_t jump64(std::uint64_t s){return (0xAB768C7E6901ULL*s+0xF77B98004E40ULL)&((1ULL<<48)-1);}
__device__ __forceinline__ std::uint64_t jump256(std::uint64_t s){return (0x4FA0405FA401ULL*s+0xA7A83E92B900ULL)&((1ULL<<48)-1);}
__device__ __forceinline__ void jumpCoefficients(unsigned draws,std::uint64_t& mul,std::uint64_t& add){
    std::uint64_t am=1,aa=0,cm=0x5DEECE66DULL,ca=0xBULL;
    while(draws){if(draws&1u){aa=(cm*aa+ca)&((1ULL<<48)-1);am=(cm*am)&((1ULL<<48)-1);}const auto old=cm;ca=(old*ca+ca)&((1ULL<<48)-1);cm=(old*old)&((1ULL<<48)-1);draws>>=1u;}mul=am;add=aa;
}
struct InitScratch {std::uint64_t rng,base;int rejected;int j[256];std::uint8_t p[512];double ox,oy,oz;};
__device__ __forceinline__ void initPerlinParallel(InitScratch& s,PerlinState* dst,std::uint64_t laneMul,std::uint64_t laneAdd,int lane){
    if(lane==0){s.ox=nextDouble(s.rng)*256.0;s.oy=nextDouble(s.rng)*256.0;s.oz=nextDouble(s.rng)*256.0;s.base=s.rng;s.rejected=0;}
    __syncthreads();
    for(int i=lane;i<256;i+=64)s.p[i]=static_cast<std::uint8_t>(i);
    __syncthreads();
    std::uint64_t draw=(laneMul*s.base+laneAdd)&((1ULL<<48)-1);
    for(int i=lane;i<256;i+=64){const int bound=256-i;const std::uint32_t bits=static_cast<std::uint32_t>(draw>>17);int value;bool reject=false;
        if((bound&(bound-1))==0)value=static_cast<int>((static_cast<std::int64_t>(bound)*bits)>>31);
        else{value=static_cast<int>(bits%static_cast<std::uint32_t>(bound));reject=static_cast<std::int32_t>(bits-static_cast<std::uint32_t>(value)+static_cast<std::uint32_t>(bound-1))<0;}
        s.j[i]=value+i;if(reject)atomicAdd(&s.rejected,1);draw=jump64(draw);}
    __syncthreads();
    if(lane==0){if(s.rejected){s.rng=s.base;for(int i=0;i<256;++i)s.p[i]=static_cast<std::uint8_t>(i);
            for(int i=0;i<256;++i){const int j=i+nextInt(s.rng,256-i);const auto v=s.p[i];s.p[i]=s.p[j];s.p[j]=v;s.p[i+256]=s.p[i];}}
        else{for(int i=0;i<256;++i){const int j=s.j[i];const auto v=s.p[i];s.p[i]=s.p[j];s.p[j]=v;s.p[i+256]=s.p[i];}s.rng=jump256(s.base);}}
    __syncthreads();
    for(int i=lane;i<512;i+=64)dst->p[i]=s.p[i];
    if(lane==0){dst->ox=s.ox;dst->oy=s.oy;dst->oz=s.oz;}
    __syncthreads();
}
__device__ __forceinline__ void skipPerlinParallel(InitScratch& s,std::uint64_t laneMul,std::uint64_t laneAdd,int lane){
    if(lane==0){(void)nextDouble(s.rng);(void)nextDouble(s.rng);(void)nextDouble(s.rng);s.base=s.rng;s.rejected=0;}
    __syncthreads();std::uint64_t draw=(laneMul*s.base+laneAdd)&((1ULL<<48)-1);
    for(int i=lane;i<256;i+=64){const int bound=256-i;if((bound&(bound-1))!=0){const std::uint32_t bits=static_cast<std::uint32_t>(draw>>17);const std::uint32_t value=bits%static_cast<std::uint32_t>(bound);
            if(static_cast<std::int32_t>(bits-value+static_cast<std::uint32_t>(bound-1))<0)atomicAdd(&s.rejected,1);}draw=jump64(draw);}
    __syncthreads();if(lane==0){if(s.rejected){s.rng=s.base;for(int i=0;i<256;++i)(void)nextInt(s.rng,256-i);}else s.rng=jump256(s.base);}__syncthreads();
}
__host__ __device__ double fade(double t){return t*t*t*(t*(t*6.0-15.0)+10.0);}
__host__ __device__ double lerp(double t,double a,double b){return a+t*(b-a);}
__host__ __device__ double grad3(int h,double x,double y,double z){h&=15;const double a=h>=8?y:x;const double b=h>=4?(h==12||h==14?x:z):y;return ((h&1)?-a:a)+((h&2)?-b:b);}
__host__ __device__ double grad2Legacy(int h,double x,double z){h&=15;const double a=(1-((h&8)>>3))*x;const double b=h>=4?(h==12||h==14?x:z):0.0;return ((h&1)?-a:a)+((h&2)?-b:b);}
__host__ __device__ int floorCell(double v){int i=static_cast<int>(v);return v<i?i-1:i;}
__host__ __device__ double wrapped(double position){const double integral=::floor(position);return position-integral+::fmod(integral,16777216.0);}

__host__ __device__ bool neededAt(const double* selector,int y,int maskKind){if(!maskKind)return true;const double t=(selector[y]/10.0+1.0)/2.0;return maskKind==1?t<=1.0:t>=0.0;}
__host__ __device__ void noise3Column(const PerlinState* states,int octaveCount,double xzScale,double yScale,int bx,int bz,int ix,int iz,const double* selector,int maskKind,double* out,int yStart=0,int yEnd=NY) {
    for(int y=yStart;y<yEnd;++y)out[y]=0.0;
    double frequency=1.0;
    for(int octave=0;octave<octaveCount;++octave){
        const PerlinState& n=states[octave];
        double x=wrapped(static_cast<double>(bx)*frequency*xzScale)+static_cast<double>(ix)*(xzScale*frequency)+n.ox;
        double z=wrapped(static_cast<double>(bz)*frequency*xzScale)+static_cast<double>(iz)*(xzScale*frequency)+n.oz;
        const int xf=floorCell(x),zf=floorCell(z),X=xf&255,Z=zf&255;x-=xf;z-=zf;
        const double u=fade(x),w=fade(z),amplitude=1.0/frequency;
        int lastY=-1;double x00=0,x10=0,x01=0,x11=0;
        for(int iy=yStart;iy<yEnd;++iy){
            double y=static_cast<double>(iy)*(yScale*frequency)+n.oy;
            const int yf=floorCell(y),Y=yf&255;y-=yf;const double v=fade(y);
            if(iy==yStart||Y!=lastY){lastY=Y;
                if(maskKind){int end=iy+1;while(end<yEnd){double nextY=static_cast<double>(end)*(yScale*frequency)+n.oy;const int nextCell=floorCell(nextY)&255;if(nextCell!=Y)break;++end;}bool needed=false;for(int j=iy;j<end;++j)needed=needed||neededAt(selector,j,maskKind);if(!needed)continue;}
                const int a=n.p[X]+Y,b=n.p[X+1]+Y;
                const int aa=n.p[a]+Z,ab=n.p[a+1]+Z,ba=n.p[b]+Z,bb=n.p[b+1]+Z;
                x00=lerp(u,grad3(n.p[aa],x,y,z),grad3(n.p[ba],x-1,y,z));
                x10=lerp(u,grad3(n.p[ab],x,y-1,z),grad3(n.p[bb],x-1,y-1,z));
                x01=lerp(u,grad3(n.p[aa+1],x,y,z-1),grad3(n.p[ba+1],x-1,y,z-1));
                x11=lerp(u,grad3(n.p[ab+1],x,y-1,z-1),grad3(n.p[bb+1],x-1,y-1,z-1));}
            if(neededAt(selector,iy,maskKind))out[iy]+=lerp(w,lerp(v,x00,x10),lerp(v,x01,x11))*amplitude;
        }
        frequency*=0.5;
    }
}

__host__ __device__ double noise2Point(const PerlinState* states,int bx,int bz,int ix,int iz){double out=0.0,frequency=1.0;for(int octave=0;octave<16;++octave){const auto& n=states[octave];double x=wrapped(static_cast<double>(bx)*frequency*200.0)+static_cast<double>(ix)*(200.0*frequency)+n.ox,z=wrapped(static_cast<double>(bz)*frequency*200.0)+static_cast<double>(iz)*(200.0*frequency)+n.oz;const int xf=floorCell(x),zf=floorCell(z),X=xf&255,Z=zf&255;x-=xf;z-=zf;const double u=fade(x),w=fade(z);const int a=n.p[X],b=n.p[X+1],aa=n.p[a]+Z,ba=n.p[b]+Z;const double left=lerp(u,grad2Legacy(n.p[aa],x,z),grad3(n.p[ba],x-1,0,z));const double right=lerp(u,grad3(n.p[aa+1],x,0,z-1),grad3(n.p[ba+1],x-1,0,z-1));out+=lerp(w,left,right)/frequency;frequency*=0.5;}return out;}

__global__ void initSelectorStates(const NoiseJob* jobs,PerlinState* states,std::size_t count){
    const std::size_t seed=static_cast<std::size_t>(blockIdx.x)*blockDim.x+threadIdx.x;if(seed>=count)return;
    std::uint64_t rng=(jobs[seed].seed^0x5deece66dULL)&((1ULL<<48)-1);
    PerlinState* dst=states+seed*TOTAL_OCTAVES;
    for(int i=0;i<16;++i)initPerlin(rng,dst[LOW_OFFSET+i]);
    for(int i=0;i<16;++i)initPerlin(rng,dst[HIGH_OFFSET+i]);
    for(int i=0;i<SELECTOR_OCTAVES;++i)initPerlin(rng,dst[SELECTOR_OFFSET+i]);
    for(int i=0;i<14;++i)skipPerlin(rng); // surface and unused legacy fields
    for(int i=0;i<16;++i)initPerlin(rng,dst[DEPTH_OFFSET+i]);
}
__global__ void initDensityStatesParallel(const std::uint64_t* seeds,const std::uint32_t* slots,PerlinState* states,std::size_t count){
    const std::size_t index=blockIdx.x;if(index>=count)return;const int lane=threadIdx.x;
    __shared__ InitScratch scratch;__shared__ std::uint64_t laneMul[64],laneAdd[64];
    if(lane<64)jumpCoefficients(static_cast<unsigned>(lane+1),laneMul[lane],laneAdd[lane]);
    if(lane==0)scratch.rng=(seeds[index]^0x5deece66dULL)&((1ULL<<48)-1);
    __syncthreads();PerlinState* dst=states+static_cast<std::size_t>(slots[index])*TOTAL_OCTAVES;
    for(int i=0;i<16;++i)initPerlinParallel(scratch,dst+LOW_OFFSET+i,laneMul[lane],laneAdd[lane],lane);
    for(int i=0;i<16;++i)initPerlinParallel(scratch,dst+HIGH_OFFSET+i,laneMul[lane],laneAdd[lane],lane);
    for(int i=0;i<SELECTOR_OCTAVES;++i)initPerlinParallel(scratch,dst+SELECTOR_OFFSET+i,laneMul[lane],laneAdd[lane],lane);
    for(int i=0;i<14;++i)skipPerlinParallel(scratch,laneMul[lane],laneAdd[lane],lane);
    for(int i=0;i<16;++i)initPerlinParallel(scratch,dst+DEPTH_OFFSET+i,laneMul[lane],laneAdd[lane],lane);
}
__global__ void initDensityStatesScalar(const std::uint64_t* seeds,const std::uint32_t* slots,PerlinState* states,std::size_t count){
    const std::size_t index=static_cast<std::size_t>(blockIdx.x)*blockDim.x+threadIdx.x;if(index>=count)return;
    std::uint64_t rng=(seeds[index]^0x5deece66dULL)&((1ULL<<48)-1);PerlinState* dst=states+static_cast<std::size_t>(slots[index])*TOTAL_OCTAVES;
    for(int i=0;i<16;++i)initPerlin(rng,dst[LOW_OFFSET+i]);for(int i=0;i<16;++i)initPerlin(rng,dst[HIGH_OFFSET+i]);
    for(int i=0;i<SELECTOR_OCTAVES;++i)initPerlin(rng,dst[SELECTOR_OFFSET+i]);for(int i=0;i<14;++i)skipPerlin(rng);
    for(int i=0;i<16;++i)initPerlin(rng,dst[DEPTH_OFFSET+i]);
}
__global__ void evaluateSelector(const NoiseJob* jobs,const PerlinState* states,double* output,std::size_t count){
    const std::size_t seed=blockIdx.x;if(seed>=count||threadIdx.x>=NX*NZ)return;
    const int ix=threadIdx.x/NZ,iz=threadIdx.x%NZ,bx=jobs[seed].cx*4,bz=jobs[seed].cz*4;
    const PerlinState* state=states+seed*TOTAL_OCTAVES;double* base=output+seed*OUTPUTS;const int column=(ix*NZ+iz)*NY;double* selector=base+column;
    noise3Column(state+SELECTOR_OFFSET,SELECTOR_OCTAVES,SCALE/80.0,SCALE/160.0,bx,bz,ix,iz,nullptr,0,selector);
    noise3Column(state+LOW_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,1,base+POINTS+column);
    noise3Column(state+HIGH_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,2,base+2*POINTS+column);
    base[3*POINTS+ix*NZ+iz]=noise2Point(state+DEPTH_OFFSET,bx,bz,ix,iz);
}

struct BiomeHeight { float minimum,maximum; };
__host__ __device__ BiomeHeight biomeHeight(int id){switch(id){case 0:return{-1.0f,0.4f};case 2:return{0.1f,0.2f};case 3:return{0.2f,1.3f};case 5:return{0.1f,0.4f};case 6:return{-0.2f,0.1f};case 7:return{-0.5f,0.0f};case 10:return{-1.0f,0.5f};case 11:return{-0.5f,0.0f};case 13:return{0.2f,1.2f};case 14:return{0.2f,1.0f};case 15:return{-1.0f,0.1f};case 16:return{0.0f,0.1f};case 17:return{0.2f,0.7f};case 18:return{0.2f,0.6f};case 19:return{0.2f,0.7f};case 20:return{0.2f,0.8f};case 21:return{0.2f,0.4f};case 22:return{1.8f,0.2f};default:return{0.1f,0.3f};}}

__global__ void evaluateDensity(const NoiseJob* jobs,const PerlinState* states,double* output,std::size_t count){
    const std::size_t seed=blockIdx.x;if(seed>=count||threadIdx.x>=NX*NZ)return;
    const int ix=threadIdx.x/NZ,iz=threadIdx.x%NZ,bx=jobs[seed].cx*4,bz=jobs[seed].cz*4;
    const PerlinState* state=states+jobs[seed].stateIndex*TOTAL_OCTAVES;double selector[NY],low[NY],high[NY];
    noise3Column(state+SELECTOR_OFFSET,SELECTOR_OCTAVES,SCALE/80.0,SCALE/160.0,bx,bz,ix,iz,nullptr,0,selector);
    noise3Column(state+LOW_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,1,low);
    noise3Column(state+HIGH_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,2,high);
    double depth=noise2Point(state+DEPTH_OFFSET,bx,bz,ix,iz)/8000.0;
    const auto central=biomeHeight(jobs[seed].biomes[(iz+2)*10+ix+2]);float weightedMax=0,weightedMin=0,total=0;
    for(int dx=-2;dx<=2;++dx)for(int dz=-2;dz<=2;++dz){const auto neighbor=biomeHeight(jobs[seed].biomes[(iz+dz+2)*10+ix+dx+2]);const float sum=static_cast<float>(dx*dx+dz*dz)+0.2f;float weight=10.0f/::sqrtf(sum);weight/=neighbor.minimum+2.0f;if(neighbor.minimum>central.minimum)weight/=2.0f;weightedMax+=neighbor.maximum*weight;weightedMin+=neighbor.minimum*weight;total+=weight;}
    weightedMax/=total;weightedMin/=total;weightedMax=weightedMax*0.9f+0.1f;weightedMin=(weightedMin*4.0f-1.0f)/8.0f;
    if(depth<0)depth=-depth*0.29999999999999999;depth=depth*3.0-2.0;if(depth<0){depth/=2.0;if(depth < -1.0)depth=-1.0;depth/=1.3999999999999999;depth/=2.0;}else{if(depth>1.0)depth=1.0;depth/=8.0;}
    double terrainOffset=static_cast<double>(weightedMin)+depth*0.2;terrainOffset=terrainOffset*17.0/16.0;const double centerY=8.5+terrainOffset*4.0;
    double* density=output+seed*POINTS+(ix*NZ+iz)*NY;
    for(int y=0;y<NY;++y){double vertical=((static_cast<double>(y)-centerY)*12.0)/static_cast<double>(weightedMax);if(vertical<0)vertical*=4.0;const double a=low[y]/512.0,b=high[y]/512.0,t=(selector[y]/10.0+1.0)/2.0;double result=(t<0?a:(t>1?b:lerp(t,a,b)))-vertical;if(y>13){const double cutoff=static_cast<double>(static_cast<float>(y-13)/3.0f);result=result*(1.0-cutoff)-10.0*cutoff;}density[y]=result;}
}

// P35-inspired direct sign output: calculate the same R1.2.5 density lattice,
// but store only solid/air bits rather than transferring 425 doubles per tile.
__global__ void evaluateCoarseSigns(const NoiseJob* jobs,const PerlinState* states,std::uint8_t* signs,std::size_t count){
    const std::size_t tile=blockIdx.x;if(tile>=count||threadIdx.x>=NX*NZ)return;
    const int ix=threadIdx.x/NZ,iz=threadIdx.x%NZ,bx=jobs[tile].cx*4,bz=jobs[tile].cz*4;
    const PerlinState* state=states+jobs[tile].stateIndex*TOTAL_OCTAVES;double selector[NY],low[NY],high[NY];
    noise3Column(state+SELECTOR_OFFSET,SELECTOR_OCTAVES,SCALE/80.0,SCALE/160.0,bx,bz,ix,iz,nullptr,0,selector);
    noise3Column(state+LOW_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,1,low);
    noise3Column(state+HIGH_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,2,high);
    double depth=noise2Point(state+DEPTH_OFFSET,bx,bz,ix,iz)/8000.0;
    const auto central=biomeHeight(jobs[tile].biomes[(iz+2)*10+ix+2]);float weightedMax=0,weightedMin=0,total=0;
    for(int dx=-2;dx<=2;++dx)for(int dz=-2;dz<=2;++dz){const auto neighbor=biomeHeight(jobs[tile].biomes[(iz+dz+2)*10+ix+dx+2]);const float sum=static_cast<float>(dx*dx+dz*dz)+0.2f;float weight=10.0f/::sqrtf(sum);weight/=neighbor.minimum+2.0f;if(neighbor.minimum>central.minimum)weight/=2.0f;weightedMax+=neighbor.maximum*weight;weightedMin+=neighbor.minimum*weight;total+=weight;}
    weightedMax/=total;weightedMin/=total;weightedMax=weightedMax*0.9f+0.1f;weightedMin=(weightedMin*4.0f-1.0f)/8.0f;
    if(depth<0)depth=-depth*0.29999999999999999;depth=depth*3.0-2.0;if(depth<0){depth/=2.0;if(depth < -1.0)depth=-1.0;depth/=1.3999999999999999;depth/=2.0;}else{if(depth>1.0)depth=1.0;depth/=8.0;}
    double offset=static_cast<double>(weightedMin)+depth*0.2;offset=offset*17.0/16.0;const double centerY=8.5+offset*4.0;
    std::uint8_t* out=signs+tile*POINTS+(ix*NZ+iz)*NY;
    for(int y=0;y<NY;++y){double vertical=((static_cast<double>(y)-centerY)*12.0)/static_cast<double>(weightedMax);if(vertical<0)vertical*=4.0;const double a=low[y]/512.0,b=high[y]/512.0,t=(selector[y]/10.0+1.0)/2.0;double result=(t<0?a:(t>1?b:lerp(t,a,b)))-vertical;if(y>13){const double cutoff=static_cast<double>(static_cast<float>(y-13)/3.0f);result=result*(1.0-cutoff)-10.0*cutoff;}out[y]=result>0.0?1:0;}
}

// Six-neighbour connected components on each of the nine 5x17x5 tiles.
// Component truncation at tile borders and plains-biome blending are deliberate
// empirical approximations; caves/ravines are absent, so this can reject real
// islands and is only exposed through the optional record-hunt stage.
__global__ void scoreCoarseTopology(const std::uint8_t* signs,const std::uint32_t* scoutScores,R125GpuTopologyResult* result,std::uint32_t* compact,std::uint32_t* compactCount,std::size_t candidates,std::uint32_t minimum,std::uint32_t scoutRescue){
    const std::size_t candidate=blockIdx.x;if(candidate>=candidates||threadIdx.x!=0)return;
    __shared__ std::uint8_t visited[5*5*17];__shared__ std::uint8_t columnSeen[25];__shared__ std::uint16_t queue[5*5*17];
    R125GpuTopologyResult out{};
    for(int tile=0;tile<9;++tile){const std::uint8_t* mask=signs+(candidate*9+tile)*POINTS;
        for(int i=0;i<5*5*17;++i)visited[i]=0;
        for(int x=0;x<5;++x)for(int z=0;z<5;++z)for(int y=0;y<16;++y){const int start=(x*5+z)*17+y;if(!mask[start]||visited[start])continue;
            int head=0,tail=0,cells=0,lowY=16,highY=0,columns=0;for(int i=0;i<25;++i)columnSeen[i]=0;
            visited[start]=1;queue[tail++]=static_cast<std::uint16_t>(start);
            while(head<tail){const int idx=queue[head++],y=idx%17,c=idx/17,z0=c%5,x0=c/5;++cells;if(y<lowY)lowY=y;if(y>highY)highY=y;if(!columnSeen[c]){columnSeen[c]=1;++columns;}
                const int n[6]={x0>0?idx-85:-1,x0<4?idx+85:-1,z0>0?idx-17:-1,z0<4?idx+17:-1,y>0?idx-1:-1,y<15?idx+1:-1};
                for(int k=0;k<6;++k){const int v=n[k];if(v>=0&&mask[v]&&!visited[v]){visited[v]=1;queue[tail++]=static_cast<std::uint16_t>(v);}}
            }
            if(highY>=11&&lowY>=9){if(static_cast<unsigned>(cells)>out.largestElevatedComponent){out.largestElevatedComponent=static_cast<unsigned>(cells);out.largestFootprint=static_cast<unsigned>(columns);}out.totalElevatedCells+=static_cast<unsigned>(cells);++out.detachedComponents;}
        }
    }
    result[candidate]=out;
    // Aggregate disconnected fragments across all nine sampled tiles. The
    // independent scout rescue retains seeds with strong upper-density signal
    // even when raw density remains grounded and caves/ravines may split it.
    if(out.totalElevatedCells>=minimum||scoutScores[candidate]>=scoutRescue){const auto slot=atomicAdd(compactCount,1u);compact[slot]=static_cast<std::uint32_t>(candidate);}
}

// Compact Stage0 scout: run the exact R1.2.5 density calculation, but emit one
// compact count per chunk only. The host aggregates counts over each seed and
// applies the explicitly empirical record-hunt threshold; exact block/cave/
// connectivity checks are still required for every survivor.
__global__ void evaluateScout(const NoiseJob* jobs,const PerlinState* states,std::uint32_t* scores,
        std::uint32_t* rescueScores,std::uint32_t* compact,std::uint32_t* compactCount,
        std::size_t count,int radius,std::uint32_t primaryThreshold,std::uint32_t rescueThreshold){
    const std::size_t seed=blockIdx.x;if(seed>=count)return;
    const int lane=threadIdx.x,anchorCount=radius==0?1:3,activeCount=anchorCount*anchorCount*SCOUT_COLUMNS;
    constexpr int sampleColumn[SCOUT_COLUMNS]={0,2,4,10,12,14,20,22,24};
    __shared__ float blendMax,blendMin;__shared__ double centerYCache[SCOUT_COLUMNS];__shared__ unsigned int partial[128],rescuePartial[128],centerPartial[128];
    if(lane==0){
        const auto central=biomeHeight(3);float weightedMax=0,weightedMin=0,total=0;
        for(int dx=-2;dx<=2;++dx)for(int dz=-2;dz<=2;++dz){const auto neighbor=biomeHeight(3);const float sum=static_cast<float>(dx*dx+dz*dz)+0.2f;float weight=10.0f/::sqrtf(sum);weight/=neighbor.minimum+2.0f;if(neighbor.minimum>central.minimum)weight/=2.0f;weightedMax+=neighbor.maximum*weight;weightedMin+=neighbor.minimum*weight;total+=weight;}
        weightedMax/=total;weightedMin/=total;blendMax=weightedMax*0.9f+0.1f;blendMin=(weightedMin*4.0f-1.0f)/8.0f;
    }
    __syncthreads();
    unsigned int positive=0,rescuePositive=0;
    if(lane<activeCount){
        const int anchor=lane/SCOUT_COLUMNS,columnIndex=lane%SCOUT_COLUMNS,column=sampleColumn[columnIndex],ix=column/NZ,iz=column%NZ;
        const int ax=anchorCount==1?0:(anchor/3-1)*radius,az=anchorCount==1?0:(anchor%3-1)*radius;
        const int bx=ax*4,bz=az*4;const PerlinState* state=states+jobs[seed].stateIndex*TOTAL_OCTAVES;
        double selector[NY],low[NY],high[NY];
        noise3Column(state+SELECTOR_OFFSET,SELECTOR_OCTAVES,SCALE/80.0,SCALE/160.0,bx,bz,ix,iz,nullptr,0,selector,11);
        noise3Column(state+LOW_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,1,low,11);
        noise3Column(state+HIGH_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,2,high,11);
        const double depth=noise2Point(state+DEPTH_OFFSET,bx,bz,ix,iz)/8000.0;
        double d=depth;if(d<0)d=-d*0.29999999999999999;d=d*3.0-2.0;if(d<0){d/=2.0;if(d < -1.0)d=-1.0;d/=1.3999999999999999;d/=2.0;}else{if(d>1.0)d=1.0;d/=8.0;}
        double offset=static_cast<double>(blendMin)+d*0.2;offset=offset*17.0/16.0;const double centerY=8.5+offset*4.0;if(rescueScores&&anchor==activeCount/(2*SCOUT_COLUMNS))centerYCache[columnIndex]=centerY;
        for(int y=11;y<NY;++y){double vertical=((static_cast<double>(y)-centerY)*12.0)/static_cast<double>(blendMax);if(vertical<0)vertical*=4.0;const double a=low[y]/512.0,b=high[y]/512.0,t=(selector[y]/10.0+1.0)/2.0;
            double result=(t<0?a:(t>1?b:lerp(t,a,b)))-vertical;if(y>13){const double cutoff=static_cast<double>(static_cast<float>(y-13)/3.0f);result=result*(1.0-cutoff)-10.0*cutoff;}
            if(result>0.0){++positive;if(rescueScores&&anchor==activeCount/(2*SCOUT_COLUMNS))++rescuePositive;}
        }
    }
    partial[lane]=positive;if(rescueScores){centerPartial[lane]=rescuePositive;}__syncthreads();
    for(int stride=64;stride>0;stride>>=1){if(lane<stride)partial[lane]+=partial[lane+stride];__syncthreads();}
    if(lane==0)scores[seed]=partial[0];
    if(rescueScores&&partial[0]<primaryThreshold){
        // Only primary rejects pay for the complementary samples. Nine lower
        // center-anchor samples plus four interstitial center columns reuse
        // this block's Perlin state and launch; the upper center score is
        // carried forward from the primary lanes above.
        unsigned int auxiliaryPositive=0;const int auxiliaryCount=radius==0?9:13;
        if(lane<auxiliaryCount){const bool lowerCenter=lane<9;const int column=lowerCenter?sampleColumn[lane]:12,ix=column/NZ,iz=column%NZ;
            int ax=0,az=0;if(!lowerCenter){const int anchor=lane-9,step=radius>1?radius/2:1;ax=(anchor<2?-step:step);az=((anchor==0||anchor==2)?-step:step);}
            const int bx=ax*4,bz=az*4;const PerlinState* state=states+jobs[seed].stateIndex*TOTAL_OCTAVES;double selector[NY],low[NY],high[NY];
            const int yEnd=lowerCenter?11:NY;noise3Column(state+SELECTOR_OFFSET,SELECTOR_OCTAVES,SCALE/80.0,SCALE/160.0,bx,bz,ix,iz,nullptr,0,selector,0,yEnd);
            noise3Column(state+LOW_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,1,low,0,yEnd);noise3Column(state+HIGH_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,2,high,0,yEnd);
            double centerY;if(lowerCenter)centerY=centerYCache[lane];else{const double depth=noise2Point(state+DEPTH_OFFSET,bx,bz,ix,iz)/8000.0;double d=depth;if(d<0)d=-d*0.29999999999999999;d=d*3.0-2.0;if(d<0){d/=2.0;if(d < -1.0)d=-1.0;d/=1.3999999999999999;d/=2.0;}else{if(d>1.0)d=1.0;d/=8.0;}double offset=static_cast<double>(blendMin)+d*0.2;offset=offset*17.0/16.0;centerY=8.5+offset*4.0;}
            for(int y=8;y<yEnd;++y){double vertical=((static_cast<double>(y)-centerY)*12.0)/static_cast<double>(blendMax);if(vertical<0)vertical*=4.0;const double a=low[y]/512.0,b=high[y]/512.0,t=(selector[y]/10.0+1.0)/2.0;double result=(t<0?a:(t>1?b:lerp(t,a,b)))-vertical;if(y>13){const double cutoff=static_cast<double>(static_cast<float>(y-13)/3.0f);result=result*(1.0-cutoff)-10.0*cutoff;}if(result>0.0)++auxiliaryPositive;}}
        rescuePartial[lane]=centerPartial[lane]+auxiliaryPositive;__syncthreads();
        for(int stride=64;stride>0;stride>>=1){if(lane<stride)rescuePartial[lane]+=rescuePartial[lane+stride];__syncthreads();}
        if(lane==0){rescueScores[seed]=rescuePartial[0];if(rescuePartial[0]>=rescueThreshold){const auto slot=atomicAdd(compactCount,1u);compact[slot]=static_cast<std::uint32_t>(seed);}}
    }else if(rescueScores&&lane==0)rescueScores[seed]=0;
}

double eventSeconds(hipEvent_t a,hipEvent_t b){float ms=0;HIP_CHECK(hipEventElapsedTime(&ms,a,b));return ms/1000.0;}
}

#ifdef R125_GPU_BACKEND
namespace {
constexpr std::size_t STATE_SLOTS=4096,MAX_GPU_JOBS=65536;
struct PersistentGpu {
    std::mutex mutex;std::uint8_t* dUpload=nullptr;R125GpuDensityJob *dJobs=nullptr;std::uint64_t *dSeeds=nullptr;std::uint32_t *dSlots=nullptr,*dScoutScores=nullptr,*dRescueScores=nullptr,*dScoutIndices=nullptr,*dScoutCount=nullptr,*dTopologyScoutScores=nullptr,*dTopologyIndices=nullptr,*dTopologyCount=nullptr;PerlinState* dStates=nullptr;double* dDensity=nullptr;std::uint8_t* dCoarseSigns=nullptr;R125GpuTopologyResult* dTopologyResults=nullptr;std::size_t capacity=0,densityCapacity=0,topologyCapacity=0,topologyJobCapacity=0;
    hipEvent_t densityStart=nullptr,densityStop=nullptr,scoutStart=nullptr,scoutStop=nullptr,initStart=nullptr,initStop=nullptr;
    R125GpuTimingStats timing{};
    std::vector<R125GpuDensityJob> upload;std::vector<std::uint8_t> uploadBytes;std::vector<std::uint64_t> seeds;std::vector<std::uint32_t> slots;std::unordered_map<std::uint64_t,std::uint32_t> cache;std::vector<std::uint8_t> protectedSlots=std::vector<std::uint8_t>(STATE_SLOTS);std::uint32_t nextSlot=0;
};
PersistentGpu& gpu(){static PersistentGpu value;return value;}
void prepare(PersistentGpu& s,const R125GpuDensityJob* jobs,std::size_t count,bool scout){
    if(!jobs||!count)throw std::runtime_error("invalid GPU batch arguments");if(count>MAX_GPU_JOBS)throw std::runtime_error("GPU batch exceeds 65536 job limit");
    auto& hostNs=scout?s.timing.scoutPrepareHostNs:s.timing.densityPrepareHostNs;
    auto& allocNs=scout?s.timing.scoutAllocationNs:s.timing.densityAllocationNs;
    auto& h2dNs=scout?s.timing.scoutHtoDNs:s.timing.densityHtoDNs;
    auto& launchNs=scout?s.timing.scoutLaunchHostNs:s.timing.densityLaunchHostNs;
    const auto hostStart=std::chrono::steady_clock::now();
    s.upload.assign(jobs,jobs+count);s.seeds.clear();s.slots.clear();s.cache.reserve(STATE_SLOTS*2);std::fill(s.protectedSlots.begin(),s.protectedSlots.end(),0);
    for(const auto& job:s.upload){auto it=s.cache.find(job.seed);if(it!=s.cache.end())s.protectedSlots[it->second]=1;}
    for(auto& job:s.upload){auto it=s.cache.find(job.seed);if(it==s.cache.end()){
            if(s.seeds.size()>=STATE_SLOTS)throw std::runtime_error("GPU batch contains more than 4096 distinct seeds");
            while(s.protectedSlots[s.nextSlot])s.nextSlot=(s.nextSlot+1)%static_cast<std::uint32_t>(STATE_SLOTS);
            const std::uint32_t slot=s.nextSlot;s.nextSlot=(s.nextSlot+1)%static_cast<std::uint32_t>(STATE_SLOTS);
            if(s.cache.size()==STATE_SLOTS){for(auto old=s.cache.begin();old!=s.cache.end();++old)if(old->second==slot){s.cache.erase(old);break;}}
            s.cache.emplace(job.seed,slot);s.protectedSlots[slot]=1;s.seeds.push_back(job.seed);s.slots.push_back(slot);job.stateIndex=slot;
        }else job.stateIndex=it->second;}
    hostNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-hostStart).count());
    auto allocStart=std::chrono::steady_clock::now();
    if(count>s.capacity){if(s.dUpload)HIP_CHECK(hipFree(s.dUpload));if(s.dScoutScores)HIP_CHECK(hipFree(s.dScoutScores));if(s.dRescueScores)HIP_CHECK(hipFree(s.dRescueScores));if(s.dScoutIndices)HIP_CHECK(hipFree(s.dScoutIndices));s.capacity=1;while(s.capacity<count)s.capacity*=2;
        HIP_CHECK(hipMalloc(&s.dUpload,s.capacity*sizeof(R125GpuDensityJob)+STATE_SLOTS*(sizeof(std::uint64_t)+sizeof(std::uint32_t))+16));HIP_CHECK(hipMalloc(&s.dScoutScores,s.capacity*sizeof(std::uint32_t)));HIP_CHECK(hipMalloc(&s.dRescueScores,s.capacity*sizeof(std::uint32_t)));HIP_CHECK(hipMalloc(&s.dScoutIndices,s.capacity*sizeof(std::uint32_t)));}
    if(!s.dScoutCount)HIP_CHECK(hipMalloc(&s.dScoutCount,sizeof(std::uint32_t)));
    if(!s.dStates)HIP_CHECK(hipMalloc(&s.dStates,STATE_SLOTS*TOTAL_OCTAVES*sizeof(PerlinState)));
    allocNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-allocStart).count());
    const std::size_t jobBytes=count*sizeof(R125GpuDensityJob),seedOffset=(jobBytes+7)&~std::size_t(7),slotOffset=seedOffset+s.seeds.size()*sizeof(std::uint64_t),transferBytes=slotOffset+s.slots.size()*sizeof(std::uint32_t);
    s.uploadBytes.resize(transferBytes);std::memcpy(s.uploadBytes.data(),s.upload.data(),jobBytes);
    if(!s.seeds.empty()){std::memcpy(s.uploadBytes.data()+seedOffset,s.seeds.data(),s.seeds.size()*sizeof(std::uint64_t));std::memcpy(s.uploadBytes.data()+slotOffset,s.slots.data(),s.slots.size()*sizeof(std::uint32_t));}
    s.dJobs=reinterpret_cast<R125GpuDensityJob*>(s.dUpload);s.dSeeds=reinterpret_cast<std::uint64_t*>(s.dUpload+seedOffset);s.dSlots=reinterpret_cast<std::uint32_t*>(s.dUpload+slotOffset);
    auto transferStart=std::chrono::steady_clock::now();HIP_CHECK(hipMemcpy(s.dUpload,s.uploadBytes.data(),transferBytes,hipMemcpyHostToDevice));
    h2dNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-transferStart).count());
    if(!s.seeds.empty()){
        // Both paths share the same exact parallel RNG jump implementation.
        // Density batches are often small; the scalar initializer serializes
        // all 56 octave permutations per new candidate seed and dominated the
        // measured density backend time when scout state had been evicted.
        bool parallel=true;
#ifdef _WIN32
        std::size_t envLength=0;char* envValue=nullptr;if(_dupenv_s(&envValue,&envLength,"R125_GPU_PARALLEL_PERLIN_INIT")==0&&envValue){parallel=envValue[0]=='1';std::free(envValue);}
#else
        const char* envValue=std::getenv("R125_GPU_PARALLEL_PERLIN_INIT");parallel=envValue&&envValue[0]=='1';
#endif
        auto launchStart=std::chrono::steady_clock::now();HIP_CHECK(hipEventRecord(s.initStart));
        if(parallel)hipLaunchKernelGGL(initDensityStatesParallel,dim3(static_cast<unsigned>(s.seeds.size())),dim3(64),0,0,s.dSeeds,s.dSlots,s.dStates,s.seeds.size());
        else hipLaunchKernelGGL(initDensityStatesScalar,dim3((s.seeds.size()+255)/256),dim3(256),0,0,s.dSeeds,s.dSlots,s.dStates,s.seeds.size());
        HIP_CHECK(hipEventRecord(s.initStop));launchNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-launchStart).count());}
}
}
extern "C" __declspec(dllexport) int r125GpuDensityBatch(const R125GpuDensityJob* jobs,std::size_t count,double* density,char* error,std::size_t errorCapacity){
    try{if(!density)throw std::runtime_error("density output is null");auto& s=gpu();const auto waitStart=std::chrono::steady_clock::now();std::unique_lock<std::mutex> lock(s.mutex);const auto heldStart=std::chrono::steady_clock::now();s.timing.densityMutexWaitNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(heldStart-waitStart).count());
        if(!s.initStart){HIP_CHECK(hipEventCreate(&s.initStart));HIP_CHECK(hipEventCreate(&s.initStop));}if(!s.densityStart){HIP_CHECK(hipEventCreate(&s.densityStart));HIP_CHECK(hipEventCreate(&s.densityStop));}prepare(s,jobs,count,false);
        auto allocStart=std::chrono::steady_clock::now();if(count>s.densityCapacity){if(s.dDensity)HIP_CHECK(hipFree(s.dDensity));s.densityCapacity=1;while(s.densityCapacity<count)s.densityCapacity*=2;HIP_CHECK(hipMalloc(&s.dDensity,s.densityCapacity*POINTS*sizeof(double)));}s.timing.densityAllocationNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-allocStart).count());
        const bool initialized=!s.seeds.empty();auto launchStart=std::chrono::steady_clock::now();HIP_CHECK(hipEventRecord(s.densityStart));hipLaunchKernelGGL(evaluateDensity,dim3(static_cast<unsigned>(count)),dim3(32),0,0,s.dJobs,s.dStates,s.dDensity,count);HIP_CHECK(hipGetLastError());HIP_CHECK(hipEventRecord(s.densityStop));s.timing.densityLaunchHostNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-launchStart).count());
        auto syncStart=std::chrono::steady_clock::now();HIP_CHECK(hipEventSynchronize(s.densityStop));s.timing.densitySyncWaitNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-syncStart).count());float kernelMs=0,initMs=0;HIP_CHECK(hipEventElapsedTime(&kernelMs,s.densityStart,s.densityStop));if(initialized)HIP_CHECK(hipEventElapsedTime(&initMs,s.initStart,s.initStop));
        auto copyStart=std::chrono::steady_clock::now();HIP_CHECK(hipMemcpy(density,s.dDensity,count*POINTS*sizeof(double),hipMemcpyDeviceToHost));s.timing.densityDtoHNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-copyStart).count());s.timing.densityKernelNs+=static_cast<std::uint64_t>(std::max(0.0f,kernelMs)*1e6);s.timing.densitySeedInits+=initialized?s.seeds.size():0;s.timing.densityInitKernelNs+=static_cast<std::uint64_t>(std::max(0.0f,initMs)*1e6);s.timing.densityBackendNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-heldStart).count());return 0;
    }catch(const std::exception& e){if(error&&errorCapacity)std::snprintf(error,errorCapacity,"%s",e.what());return 1;}
}
extern "C" __declspec(dllexport) int r125GpuScoutBatch(const R125GpuDensityJob* jobs,std::size_t count,std::uint32_t* positiveY88Counts,int radius,char* error,std::size_t errorCapacity){
    try{if(!positiveY88Counts||count>MAX_GPU_JOBS||radius<0)throw std::runtime_error("invalid GPU scout arguments");auto& s=gpu();const auto waitStart=std::chrono::steady_clock::now();std::unique_lock<std::mutex> lock(s.mutex);const auto heldStart=std::chrono::steady_clock::now();s.timing.scoutMutexWaitNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(heldStart-waitStart).count());
        if(!s.initStart){HIP_CHECK(hipEventCreate(&s.initStart));HIP_CHECK(hipEventCreate(&s.initStop));}if(!s.scoutStart){HIP_CHECK(hipEventCreate(&s.scoutStart));HIP_CHECK(hipEventCreate(&s.scoutStop));}prepare(s,jobs,count,true);
        auto launchStart=std::chrono::steady_clock::now();HIP_CHECK(hipEventRecord(s.scoutStart));hipLaunchKernelGGL(evaluateScout,dim3(static_cast<unsigned>(count)),dim3(128),0,0,s.dJobs,s.dStates,s.dScoutScores,nullptr,nullptr,nullptr,count,radius,0,0);HIP_CHECK(hipGetLastError());HIP_CHECK(hipEventRecord(s.scoutStop));s.timing.scoutLaunchHostNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-launchStart).count());
        auto syncStart=std::chrono::steady_clock::now();HIP_CHECK(hipEventSynchronize(s.scoutStop));s.timing.scoutSyncWaitNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-syncStart).count());float kernelMs=0,initMs=0;HIP_CHECK(hipEventElapsedTime(&kernelMs,s.scoutStart,s.scoutStop));if(!s.seeds.empty())HIP_CHECK(hipEventElapsedTime(&initMs,s.initStart,s.initStop));
        auto copyStart=std::chrono::steady_clock::now();HIP_CHECK(hipMemcpy(positiveY88Counts,s.dScoutScores,count*sizeof(std::uint32_t),hipMemcpyDeviceToHost));s.timing.scoutDtoHNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-copyStart).count());s.timing.scoutKernelNs+=static_cast<std::uint64_t>(std::max(0.0f,kernelMs)*1e6);s.timing.scoutSeedInits+=s.seeds.size();s.timing.scoutInitKernelNs+=static_cast<std::uint64_t>(std::max(0.0f,initMs)*1e6);s.timing.scoutBackendNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-heldStart).count());return 0;
    }catch(const std::exception& e){if(error&&errorCapacity)std::snprintf(error,errorCapacity,"%s",e.what());return 1;}
}
extern "C" __declspec(dllexport) int r125GpuScoutFusedBatch(const R125GpuDensityJob* jobs,std::size_t count,std::uint32_t* primaryScores,std::uint32_t* rescueScores,std::uint32_t* compactedIndices,std::uint32_t* compactedCount,std::uint32_t primaryThreshold,int radius,std::uint32_t rescueThreshold,char* error,std::size_t errorCapacity){
    try{if(!jobs||!count||!primaryScores||!rescueScores||!compactedIndices||!compactedCount||count>MAX_GPU_JOBS||radius<0)throw std::runtime_error("invalid fused GPU scout arguments");auto& s=gpu();const auto waitStart=std::chrono::steady_clock::now();std::unique_lock<std::mutex> lock(s.mutex);const auto heldStart=std::chrono::steady_clock::now();s.timing.scoutMutexWaitNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(heldStart-waitStart).count());
        if(!s.initStart){HIP_CHECK(hipEventCreate(&s.initStart));HIP_CHECK(hipEventCreate(&s.initStop));}if(!s.scoutStart){HIP_CHECK(hipEventCreate(&s.scoutStart));HIP_CHECK(hipEventCreate(&s.scoutStop));}prepare(s,jobs,count,true);const bool initialized=!s.seeds.empty();HIP_CHECK(hipMemset(s.dScoutCount,0,sizeof(std::uint32_t)));
        auto launchStart=std::chrono::steady_clock::now();HIP_CHECK(hipEventRecord(s.scoutStart));hipLaunchKernelGGL(evaluateScout,dim3(static_cast<unsigned>(count)),dim3(128),0,0,s.dJobs,s.dStates,s.dScoutScores,s.dRescueScores,s.dScoutIndices,s.dScoutCount,count,radius,primaryThreshold,rescueThreshold);HIP_CHECK(hipGetLastError());HIP_CHECK(hipEventRecord(s.scoutStop));s.timing.scoutLaunchHostNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-launchStart).count());
        auto syncStart=std::chrono::steady_clock::now();HIP_CHECK(hipEventSynchronize(s.scoutStop));s.timing.scoutSyncWaitNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-syncStart).count());float kernelMs=0,initMs=0;HIP_CHECK(hipEventElapsedTime(&kernelMs,s.scoutStart,s.scoutStop));if(initialized)HIP_CHECK(hipEventElapsedTime(&initMs,s.initStart,s.initStop));std::uint32_t survivors=0;HIP_CHECK(hipMemcpy(primaryScores,s.dScoutScores,count*sizeof(std::uint32_t),hipMemcpyDeviceToHost));HIP_CHECK(hipMemcpy(rescueScores,s.dRescueScores,count*sizeof(std::uint32_t),hipMemcpyDeviceToHost));HIP_CHECK(hipMemcpy(&survivors,s.dScoutCount,sizeof(survivors),hipMemcpyDeviceToHost));if(survivors)HIP_CHECK(hipMemcpy(compactedIndices,s.dScoutIndices,survivors*sizeof(std::uint32_t),hipMemcpyDeviceToHost));*compactedCount=survivors;s.timing.scoutKernelNs+=static_cast<std::uint64_t>(std::max(0.0f,kernelMs)*1e6);s.timing.scoutSeedInits+=initialized?s.seeds.size():0;s.timing.scoutInitKernelNs+=static_cast<std::uint64_t>(std::max(0.0f,initMs)*1e6);s.timing.scoutBackendNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-heldStart).count());return 0;
    }catch(const std::exception& e){if(error&&errorCapacity)std::snprintf(error,errorCapacity,"%s",e.what());return 1;}
}
extern "C" __declspec(dllexport) int r125GpuCoarseTopologyBatch(const R125GpuDensityJob* nineChunkJobs,std::size_t candidateCount,const std::uint32_t* sparseScoutScores,std::uint32_t minAggregateCells,std::uint32_t scoutRescueScore,R125GpuTopologyResult* scores,std::uint32_t* compactedCandidateIndices,std::uint32_t* compactedCount,char* error,std::size_t errorCapacity){
    try{if(!scores||!compactedCandidateIndices||!compactedCount||!sparseScoutScores||!candidateCount||candidateCount*9>MAX_GPU_JOBS)throw std::runtime_error("invalid coarse topology batch");const std::size_t jobCount=candidateCount*9;auto& s=gpu();const auto waitStart=std::chrono::steady_clock::now();std::unique_lock<std::mutex> lock(s.mutex);const auto heldStart=std::chrono::steady_clock::now();s.timing.scoutMutexWaitNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(heldStart-waitStart).count());
        if(!s.initStart){HIP_CHECK(hipEventCreate(&s.initStart));HIP_CHECK(hipEventCreate(&s.initStop));}if(!s.densityStart){HIP_CHECK(hipEventCreate(&s.densityStart));HIP_CHECK(hipEventCreate(&s.densityStop));}prepare(s,nineChunkJobs,jobCount,true);
        if(candidateCount>s.topologyCapacity){if(s.dTopologyResults)HIP_CHECK(hipFree(s.dTopologyResults));if(s.dTopologyScoutScores)HIP_CHECK(hipFree(s.dTopologyScoutScores));if(s.dTopologyIndices)HIP_CHECK(hipFree(s.dTopologyIndices));if(s.dTopologyCount)HIP_CHECK(hipFree(s.dTopologyCount));s.topologyCapacity=1;while(s.topologyCapacity<candidateCount)s.topologyCapacity*=2;HIP_CHECK(hipMalloc(&s.dTopologyResults,s.topologyCapacity*sizeof(R125GpuTopologyResult)));HIP_CHECK(hipMalloc(&s.dTopologyScoutScores,s.topologyCapacity*sizeof(std::uint32_t)));HIP_CHECK(hipMalloc(&s.dTopologyIndices,s.topologyCapacity*sizeof(std::uint32_t)));HIP_CHECK(hipMalloc(&s.dTopologyCount,sizeof(std::uint32_t)));}
        if(jobCount>s.topologyJobCapacity){if(s.dCoarseSigns)HIP_CHECK(hipFree(s.dCoarseSigns));s.topologyJobCapacity=1;while(s.topologyJobCapacity<jobCount)s.topologyJobCapacity*=2;HIP_CHECK(hipMalloc(&s.dCoarseSigns,s.topologyJobCapacity*POINTS));}
        HIP_CHECK(hipMemcpy(s.dTopologyScoutScores,sparseScoutScores,candidateCount*sizeof(std::uint32_t),hipMemcpyHostToDevice));HIP_CHECK(hipMemset(s.dTopologyCount,0,sizeof(std::uint32_t)));auto launchStart=std::chrono::steady_clock::now();HIP_CHECK(hipEventRecord(s.densityStart));hipLaunchKernelGGL(evaluateCoarseSigns,dim3(static_cast<unsigned>(jobCount)),dim3(32),0,0,s.dJobs,s.dStates,s.dCoarseSigns,jobCount);HIP_CHECK(hipGetLastError());hipLaunchKernelGGL(scoreCoarseTopology,dim3(static_cast<unsigned>(candidateCount)),dim3(1),0,0,s.dCoarseSigns,s.dTopologyScoutScores,s.dTopologyResults,s.dTopologyIndices,s.dTopologyCount,candidateCount,minAggregateCells,scoutRescueScore);HIP_CHECK(hipGetLastError());HIP_CHECK(hipEventRecord(s.densityStop));s.timing.scoutLaunchHostNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-launchStart).count());
        auto syncStart=std::chrono::steady_clock::now();HIP_CHECK(hipEventSynchronize(s.densityStop));s.timing.scoutSyncWaitNs+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-syncStart).count());std::uint32_t compactN=0;HIP_CHECK(hipMemcpy(scores,s.dTopologyResults,candidateCount*sizeof(R125GpuTopologyResult),hipMemcpyDeviceToHost));HIP_CHECK(hipMemcpy(&compactN,s.dTopologyCount,sizeof(compactN),hipMemcpyDeviceToHost));if(compactN)HIP_CHECK(hipMemcpy(compactedCandidateIndices,s.dTopologyIndices,compactN*sizeof(std::uint32_t),hipMemcpyDeviceToHost));*compactedCount=compactN;return 0;
    }catch(const std::exception& e){if(error&&errorCapacity)std::snprintf(error,errorCapacity,"%s",e.what());return 1;}
}
extern "C" __declspec(dllexport) int r125GpuGetTimingStats(R125GpuTimingStats* stats){
    if(!stats)return 1;auto& s=gpu();std::lock_guard<std::mutex> lock(s.mutex);*stats=s.timing;return 0;
}
extern "C" __declspec(dllexport) const char* r125GpuBackendName(){
#if defined(R125_CUDA_BACKEND)
    return "NVIDIA CUDA";
#else
    return "AMD HIP";
#endif
}
#else

int main(int argc,char** argv) try {
    const std::size_t count=argc>1?std::stoull(argv[1]):8192;
    const std::size_t verify=std::min<std::size_t>(count,4096);
    hipDeviceProp_t prop{};HIP_CHECK(hipGetDeviceProperties(&prop,0));
    std::cout<<"HIP device: "<<prop.name<<" arch="<<prop.gcnArchName<<" batch="<<count<<'\n';
    std::vector<NoiseJob> jobs(count);for(std::size_t i=0;i<count;++i){std::uint64_t seed=i*0x9e3779b97f4a7c15ULL;if(i==0)seed=0;else if(i==1)seed=~0ULL;else if(i==2)seed=0x8000000000000000ULL;else if(i==3)seed=0x7fffffffffffffffULL;int cx=static_cast<int>(i%65)-32,cz=static_cast<int>((i/65)%65)-32;if(i%4==2)cx+=1000000;if(i%4==3)cz-=1000000;jobs[i]={seed,cx,cz,{}};}
    NoiseJob* dJobs=nullptr;PerlinState* dStates=nullptr;double* dOutput=nullptr;
    HIP_CHECK(hipMalloc(&dJobs,count*sizeof(NoiseJob)));
    HIP_CHECK(hipMalloc(&dStates,count*TOTAL_OCTAVES*sizeof(PerlinState)));
    HIP_CHECK(hipMalloc(&dOutput,count*OUTPUTS*sizeof(double)));
    hipEvent_t a,b,c;HIP_CHECK(hipEventCreate(&a));HIP_CHECK(hipEventCreate(&b));HIP_CHECK(hipEventCreate(&c));
    const auto wallStart=std::chrono::steady_clock::now();
    HIP_CHECK(hipMemcpy(dJobs,jobs.data(),count*sizeof(NoiseJob),hipMemcpyHostToDevice));
    HIP_CHECK(hipEventRecord(a));
    hipLaunchKernelGGL(initSelectorStates,dim3((count+255)/256),dim3(256),0,0,dJobs,dStates,count);
    HIP_CHECK(hipEventRecord(b));
    hipLaunchKernelGGL(evaluateSelector,dim3(static_cast<unsigned>(count)),dim3(32),0,0,dJobs,dStates,dOutput,count);
    HIP_CHECK(hipEventRecord(c));HIP_CHECK(hipEventSynchronize(c));
    std::vector<double> output(count*OUTPUTS);HIP_CHECK(hipMemcpy(output.data(),dOutput,output.size()*sizeof(double),hipMemcpyDeviceToHost));
    const double wall=std::chrono::duration<double>(std::chrono::steady_clock::now()-wallStart).count();
    std::vector<PerlinState> firstGpuStates(TOTAL_OCTAVES);HIP_CHECK(hipMemcpy(firstGpuStates.data(),dStates,TOTAL_OCTAVES*sizeof(PerlinState),hipMemcpyDeviceToHost));
    std::uint64_t debugRng=0x5deece66dULL&((1ULL<<48)-1);PerlinState firstCpuStates[TOTAL_OCTAVES];for(int i=0;i<40;++i)initPerlin(debugRng,firstCpuStates[i]);for(int i=0;i<14;++i)skipPerlin(debugRng);for(int i=DEPTH_OFFSET;i<TOTAL_OCTAVES;++i)initPerlin(debugRng,firstCpuStates[i]);
    std::size_t stateMismatches=0;for(int i=0;i<TOTAL_OCTAVES;++i){stateMismatches+=firstGpuStates[i].ox!=firstCpuStates[i].ox;stateMismatches+=firstGpuStates[i].oy!=firstCpuStates[i].oy;stateMismatches+=firstGpuStates[i].oz!=firstCpuStates[i].oz;for(int j=0;j<512;++j)stateMismatches+=firstGpuStates[i].p[j]!=firstCpuStates[i].p[j];}
    std::size_t mismatches=0;std::size_t fieldMismatches[4]{};double firstExpected[4]{};const auto cpuStart=std::chrono::steady_clock::now();
    for(std::size_t seed=0;seed<verify;++seed){std::uint64_t rng=(jobs[seed].seed^0x5deece66dULL)&((1ULL<<48)-1);const int bx=jobs[seed].cx*4,bz=jobs[seed].cz*4;
        PerlinState states[TOTAL_OCTAVES];for(int i=0;i<40;++i)initPerlin(rng,states[i]);for(int i=0;i<14;++i)skipPerlin(rng);for(int i=DEPTH_OFFSET;i<TOTAL_OCTAVES;++i)initPerlin(rng,states[i]);
        for(int ix=0;ix<NX;++ix)for(int iz=0;iz<NZ;++iz){double selector[NY],low[NY],high[NY];noise3Column(states+SELECTOR_OFFSET,SELECTOR_OCTAVES,SCALE/80.0,SCALE/160.0,bx,bz,ix,iz,nullptr,0,selector);noise3Column(states+LOW_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,1,low);noise3Column(states+HIGH_OFFSET,16,SCALE,SCALE,bx,bz,ix,iz,selector,2,high);const int column=(ix*NZ+iz)*NY;for(int iy=0;iy<NY;++iy){const double expected[3]={selector[iy],low[iy],high[iy]};for(int field=0;field<3;++field){if(seed==0&&ix==0&&iz==0&&iy==0)firstExpected[field]=expected[field];std::uint64_t x,y;std::memcpy(&x,&expected[field],8);std::memcpy(&y,&output[seed*OUTPUTS+field*POINTS+column+iy],8);const bool different=x!=y;mismatches+=different;fieldMismatches[field]+=different;}}double depth=noise2Point(states+DEPTH_OFFSET,bx,bz,ix,iz);if(seed==0&&ix==0&&iz==0)firstExpected[3]=depth;std::uint64_t x,y;std::memcpy(&x,&depth,8);std::memcpy(&y,&output[seed*OUTPUTS+3*POINTS+ix*NZ+iz],8);const bool different=x!=y;mismatches+=different;fieldMismatches[3]+=different;}
    }
    const double cpu=std::chrono::duration<double>(std::chrono::steady_clock::now()-cpuStart).count();
    std::cout<<std::fixed<<std::setprecision(3)
             <<"Terrain-noise initialization kernel: "<<eventSeconds(a,b)*1000.0<<" ms\n"
             <<"Terrain-noise evaluation kernel: "<<eventSeconds(b,c)*1000.0<<" ms\n"
             <<"Device-to-host output: "<<(wall-eventSeconds(a,c))*1000.0<<" ms\n"
             <<"End-to-end: "<<wall*1000.0<<" ms, "<<count/wall<<" complete terrain-noise sets/s\n"
             <<"CPU oracle: "<<verify/cpu<<" terrain-noise sets/s ("<<verify<<" sets)\n"
             <<"Seed-0 initialized-state mismatches: "<<stateMismatches<<"\n"
             <<std::setprecision(17)<<"First CPU/GPU values: selector="<<firstExpected[0]<<'/'<<output[0]<<", low="<<firstExpected[1]<<'/'<<output[POINTS]<<", high="<<firstExpected[2]<<'/'<<output[2*POINTS]<<", depth="<<firstExpected[3]<<'/'<<output[3*POINTS]<<"\n"<<std::setprecision(3)
             <<"Bit mismatches: "<<mismatches<<" / "<<verify*OUTPUTS
             <<" (selector="<<fieldMismatches[0]<<", low="<<fieldMismatches[1]<<", high="<<fieldMismatches[2]<<", depth="<<fieldMismatches[3]<<")\n";
    HIP_CHECK(hipEventDestroy(a));HIP_CHECK(hipEventDestroy(b));HIP_CHECK(hipEventDestroy(c));HIP_CHECK(hipFree(dJobs));HIP_CHECK(hipFree(dStates));HIP_CHECK(hipFree(dOutput));
    return mismatches?2:0;
} catch(const std::exception& e){std::cerr<<"HIP selector benchmark failed: "<<e.what()<<'\n';return 1;}
#endif
