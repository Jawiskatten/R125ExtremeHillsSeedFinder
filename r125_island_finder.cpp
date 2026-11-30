// Minecraft Java Release 1.2.5 terrain-focused floating-island finder.
// Independent C++ implementation based on the historical terrain algorithm.
// Requires cubiomes (https://github.com/Cubitect/cubiomes) for 1.2.5 biome layers.
// Reproduces base density, biome surfaces, bedrock, caves, and ravines.
// Structures and population/decorators are deliberately excluded; verify final
// candidates in an unmodified vanilla r1.2.5 world.
#include "generator.h"
#include "gpu/r125_gpu_backend.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <queue>
#include <deque>
#include <exception>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace r125 {
constexpr int CHUNK = 16, HEIGHT = 128;
constexpr int HILLS = 3, HILLS_EDGE = 20;

enum class ProfileStage : std::size_t {
    BiomeFilter, NoiseInit, DensityBiome, PerlinNoise, DensityBlend,
    Interpolation, Surface, Caves, Ravines, FeatureDensity, LocalGroundMask, ChunkCache, Components, Sync,
    GpuDensityWait, CandidateQueueWait, Count
};
struct ProfileData {
    std::array<std::uint64_t,static_cast<std::size_t>(ProfileStage::Count)> ns{};
    std::uint64_t cacheHits=0,cacheMisses=0,componentStarts=0;
    std::uint64_t densityEmptyCells=0,densitySolidCells=0,densityMixedCells=0;
    std::uint64_t coarseComponents=0,coarseBoundaryComponents=0,coarseEnclosedComponents=0,coarseLargestEnclosedCells=0;
    std::uint64_t selectorLowSkipped=0,selectorHighSkipped=0,selectorPoints=0;
};
inline thread_local ProfileData* activeProfile=nullptr;
class ProfileTimer {
    ProfileStage stage;std::chrono::steady_clock::time_point start;bool enabled;
public:
    explicit ProfileTimer(ProfileStage s):stage(s),start(std::chrono::steady_clock::now()),enabled(activeProfile!=nullptr){}
    ~ProfileTimer(){if(enabled)activeProfile->ns[static_cast<std::size_t>(stage)]+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-start).count());}
};

// Java's 48-bit java.util.Random, including the Java nextInt(bound) sampling rule.
class JavaRandom {
    std::uint64_t s;
    std::uint32_t nextBits(int bits) {
        s = (s * 0x5DEECE66DULL + 0xBULL) & ((1ULL << 48) - 1);
        return static_cast<std::uint32_t>(s >> (48 - bits));
    }
public:
    explicit JavaRandom(std::uint64_t seed) : s((seed ^ 0x5DEECE66DULL) & ((1ULL << 48) - 1)) {}
    void setSeed(std::uint64_t seed) { s=(seed^0x5DEECE66DULL)&((1ULL<<48)-1); }
    int nextInt(int bound) {
        if (bound <= 0) std::abort();
        if ((bound & (bound - 1)) == 0)
            return static_cast<int>((static_cast<std::int64_t>(bound) * nextBits(31)) >> 31);
        for (;;) {
            int bits = static_cast<int>(nextBits(31));
            int value = bits % bound;
            if (static_cast<std::int32_t>(static_cast<std::uint32_t>(bits) - value + bound - 1) >= 0)
                return value;
        }
    }
    double nextDouble() {
        std::uint64_t a = nextBits(26), b = nextBits(27);
        return static_cast<double>((a << 27) + b) / 9007199254740992.0;
    }
    float nextFloat() { return static_cast<float>(nextBits(24))/16777216.0f; }
    std::int64_t nextLong() {
        const std::int64_t hi=static_cast<std::int32_t>(nextBits(32));
        const std::int64_t lo=static_cast<std::int32_t>(nextBits(32));
        return static_cast<std::int64_t>((static_cast<std::uint64_t>(hi)<<32)+static_cast<std::uint64_t>(lo));
    }
};

inline int floorInt(double v) { int i=static_cast<int>(v); return v>=i?i:i-1; }

class LegacyTrig {
    std::array<float,65536> table{};
public:
    LegacyTrig() {
        for(int i=0;i<65536;++i)
            table[i]=static_cast<float>(std::sin(static_cast<double>(i)*3.14159265358979323846*2.0/65536.0));
    }
    float sin(float v) const { return table[static_cast<int>(v*10430.38f)&65535]; }
    float cos(float v) const { return table[static_cast<int>(v*10430.38f+16384.0f)&65535]; }
};

const LegacyTrig& legacyTrig() { static const LegacyTrig value; return value; }

inline double fade(double t) { return t*t*t*(t*(t*6.0-15.0)+10.0); }
inline double lerp(double t, double a, double b) { return a + t * (b-a); }
inline double grad3(int h, double x, double y, double z) {
    h &= 15;
    const double a = h >= 8 ? y : x;
    const double b = h >= 4 ? (h == 12 || h == 14 ? x : z) : y;
    return ((h & 1) ? -a : a) + ((h & 2) ? -b : b);
}
// The old ySize == 1 path in NoiseGeneratorPerlin is *not* exactly the generic 3D path.
inline double grad2Legacy(int h, double x, double z) {
    h &= 15;
    const double a = (1 - ((h & 8) >> 3)) * x;
    const double b = h >= 4 ? ((h == 12 || h == 14) ? x : z) : 0.0;
    return ((h & 1) ? -a : a) + ((h & 2) ? -b : b);
}

class Perlin {
#if defined(R125_REFERENCE_BUILD) || defined(R125_PREVIOUS_OPTIMIZED)
    using PermutationValue=int;
#else
    // Every permutation entry is in [0,255]. The compact representation keeps
    // the many octave tables resident in cache without changing integer
    // promotion or lookup results.
    using PermutationValue=std::uint8_t;
#endif
    std::array<PermutationValue,512> p{};
    double ox, oy, oz;
public:
    explicit Perlin(JavaRandom& rng) : ox(rng.nextDouble()*256.0),
         oy(rng.nextDouble()*256.0), oz(rng.nextDouble()*256.0) {
        for (int i = 0; i < 256; ++i) p[i] = static_cast<PermutationValue>(i);
        for (int i = 0; i < 256; ++i) {
            int j = i + rng.nextInt(256-i);
            std::swap(p[i], p[j]);
            p[i+256] = p[i];
        }
    }
    double sample3(double x, double y, double z) const {
        x += ox; y += oy; z += oz;
        const int X = static_cast<int>(std::floor(x)) & 255;
        const int Y = static_cast<int>(std::floor(y)) & 255;
        const int Z = static_cast<int>(std::floor(z)) & 255;
        x -= std::floor(x); y -= std::floor(y); z -= std::floor(z);
        const double u=fade(x), v=fade(y), w=fade(z);
        const int a=p[X]+Y, b=p[X+1]+Y;
        const int aa=p[a]+Z, ab=p[a+1]+Z;
        const int ba=p[b]+Z, bb=p[b+1]+Z;
        const double x00=lerp(u,grad3(p[aa],x,y,z),grad3(p[ba],x-1,y,z));
        const double x10=lerp(u,grad3(p[ab],x,y-1,z),grad3(p[bb],x-1,y-1,z));
        const double x01=lerp(u,grad3(p[aa+1],x,y,z-1),grad3(p[ba+1],x-1,y,z-1));
        const double x11=lerp(u,grad3(p[ab+1],x,y-1,z-1),grad3(p[bb+1],x-1,y-1,z-1));
        return lerp(w,lerp(v,x00,x10),lerp(v,x01,x11));
    }
    void add3(double* out,double x0,double y0,double z0,
              int nx,int ny,int nz,double sx,double sy,double sz,double divisor,const std::uint8_t* mask=nullptr) const {
        int at=0,lastY=-1;
        double x00=0,x10=0,x01=0,x11=0;
        const double amplitude=1.0/divisor;
#ifdef R125_REFERENCE_BUILD
        (void)mask;
        for(int ix=0;ix<nx;++ix){double x=x0+static_cast<double>(ix)*sx+ox;int xf=static_cast<int>(x);if(x<xf)--xf;const int X=xf&255;x-=xf;const double u=fade(x);
            for(int iz=0;iz<nz;++iz){double z=z0+static_cast<double>(iz)*sz+oz;int zf=static_cast<int>(z);if(z<zf)--zf;const int Z=zf&255;z-=zf;const double w=fade(z);
                for(int iy=0;iy<ny;++iy){double y=y0+static_cast<double>(iy)*sy+oy;int yf=static_cast<int>(y);if(y<yf)--yf;const int Y=yf&255;y-=yf;const double v=fade(y);
                    if(iy==0||Y!=lastY){lastY=Y;const int a=p[X]+Y,b=p[X+1]+Y;const int aa=p[a]+Z,ab=p[a+1]+Z,ba=p[b]+Z,bb=p[b+1]+Z;
                        x00=lerp(u,grad3(p[aa],x,y,z),grad3(p[ba],x-1,y,z));x10=lerp(u,grad3(p[ab],x,y-1,z),grad3(p[bb],x-1,y-1,z));
                        x01=lerp(u,grad3(p[aa+1],x,y,z-1),grad3(p[ba+1],x-1,y,z-1));x11=lerp(u,grad3(p[ab+1],x,y-1,z-1),grad3(p[bb+1],x-1,y-1,z-1));}
                    out[at++]+=lerp(w,lerp(v,x00,x10),lerp(v,x01,x11))*amplitude;
                }
            }
        }
#else
        struct Axis { int cell=0;double fraction=0.0,curve=0.0; };
        if(nx>17||ny>17||nz>17)throw std::runtime_error("legacy terrain noise axis exceeds supported lattice size");
        std::array<Axis,17> xs{},ys{},zs{};
        auto prepare=[](Axis& a,double value){int base=static_cast<int>(value);if(value<base)--base;a.cell=base&255;a.fraction=value-base;a.curve=fade(a.fraction);};
        for(int ix=0;ix<nx;++ix)prepare(xs[static_cast<std::size_t>(ix)],x0+static_cast<double>(ix)*sx+ox);
        for(int iy=0;iy<ny;++iy)prepare(ys[static_cast<std::size_t>(iy)],y0+static_cast<double>(iy)*sy+oy);
        for(int iz=0;iz<nz;++iz)prepare(zs[static_cast<std::size_t>(iz)],z0+static_cast<double>(iz)*sz+oz);
        for(int ix=0;ix<nx;++ix) {
            const auto& ax=xs[static_cast<std::size_t>(ix)];const int X=ax.cell;const double x=ax.fraction,u=ax.curve;
#ifndef R125_PREVIOUS_OPTIMIZED
            const int px0=p[X],px1=p[X+1];
#endif
            for(int iz=0;iz<nz;++iz) {
                const auto& az=zs[static_cast<std::size_t>(iz)];const int Z=az.cell;const double z=az.fraction,w=az.curve;
                if(mask){bool any=false;for(int iy=0;iy<ny;++iy)any=any||mask[at+iy]!=0;if(!any){at+=ny;continue;}}
                lastY=-1;
                for(int iy=0;iy<ny;++iy) {
                    const auto& ay=ys[static_cast<std::size_t>(iy)];const int Y=ay.cell;const double y=ay.fraction,v=ay.curve;
                    // Preserve the historical array generator's cache behavior.
                    // Its gradient values are reused while integer Y is unchanged.
                    if(iy==0 || Y!=lastY) {
                        lastY=Y;
#ifndef R125_PREVIOUS_OPTIMIZED
                        // A fully masked integer-Y run has no observable
                        // gradient value. Partially used runs must still use
                        // the first sample's Y, exactly as vanilla's cache does.
                        if(mask){int end=iy+1;while(end<ny&&ys[static_cast<std::size_t>(end)].cell==Y)++end;bool needed=false;for(int j=iy;j<end;++j)needed=needed||mask[at+(j-iy)]!=0;if(!needed){++at;continue;}}
#endif
#ifdef R125_PREVIOUS_OPTIMIZED
                        const int a=p[X]+Y,b=p[X+1]+Y;
#else
                        const int a=px0+Y,b=px1+Y;
#endif
                        const int aa=p[a]+Z,ab=p[a+1]+Z,ba=p[b]+Z,bb=p[b+1]+Z;
                        x00=lerp(u,grad3(p[aa],x,y,z),grad3(p[ba],x-1,y,z));
                        x10=lerp(u,grad3(p[ab],x,y-1,z),grad3(p[bb],x-1,y-1,z));
                        x01=lerp(u,grad3(p[aa+1],x,y,z-1),grad3(p[ba+1],x-1,y,z-1));
                        x11=lerp(u,grad3(p[ab+1],x,y-1,z-1),grad3(p[bb+1],x-1,y-1,z-1));
                    }
                    if(mask&&!mask[at]){++at;continue;}
                    out[at++]+=lerp(w,lerp(v,x00,x10),lerp(v,x01,x11))*amplitude;
                }
            }
        }
#endif
    }
    double sample2Legacy(double x, double z) const {
        x += ox; z += oz;
        const int X = static_cast<int>(std::floor(x)) & 255;
        const int Z = static_cast<int>(std::floor(z)) & 255;
        x -= std::floor(x); z -= std::floor(z);
        const double u=fade(x), w=fade(z);
        const int a=p[X], b=p[X+1];
        const int aa=p[a]+Z, ba=p[b]+Z;
        const double left=lerp(u,grad2Legacy(p[aa],x,z),grad3(p[ba],x-1,0,z));
        const double right=lerp(u,grad3(p[aa+1],x,0,z-1),grad3(p[ba+1],x-1,0,z-1));
        return lerp(w,left,right);
    }
};

class Octaves {
    std::vector<Perlin> noise;
    static double wrapped(double position) {
        const double integral=std::floor(position);
        // The vanilla generator wraps X/Z octave coordinates at 2^24.
        // std::fmod retains the sign of the input, matching Java's long remainder.
        return position-integral+std::fmod(integral,16777216.0);
    }
public:
    Octaves(JavaRandom& rng, int count) {
        noise.reserve(count);
        for (int i=0;i<count;++i) noise.emplace_back(rng);
    }
    std::vector<double> generate3(int bx,int by,int bz,int nx,int ny,int nz,
                                  double sx,double sy,double sz) const {
        std::vector<double> out(nx*ny*nz,0.0);
        double frequency=1.0;
        for (auto const& n : noise) {
            const double x0=wrapped(static_cast<double>(bx)*frequency*sx);
            const double y0=static_cast<double>(by)*frequency*sy;
            const double z0=wrapped(static_cast<double>(bz)*frequency*sz);
            n.add3(out.data(),x0,y0,z0,nx,ny,nz,sx*frequency,sy*frequency,sz*frequency,frequency);
            frequency*=0.5;
        }
        return out;
    }
    template<std::size_t N>
    std::array<double,N> generate3Array(int bx,int by,int bz,int nx,int ny,int nz,double sx,double sy,double sz) const {
        if(static_cast<std::size_t>(nx*ny*nz)!=N)throw std::runtime_error("fixed 3D octave output size mismatch");
        std::array<double,N> out{};double frequency=1.0;
        for(auto const& n:noise){const double x0=wrapped(static_cast<double>(bx)*frequency*sx),y0=static_cast<double>(by)*frequency*sy,z0=wrapped(static_cast<double>(bz)*frequency*sz);
            n.add3(out.data(),x0,y0,z0,nx,ny,nz,sx*frequency,sy*frequency,sz*frequency,frequency);frequency*=0.5;}
        return out;
    }
    template<std::size_t N>
    std::array<double,N> generate3ArrayMasked(const std::array<std::uint8_t,N>& mask,int bx,int by,int bz,int nx,int ny,int nz,double sx,double sy,double sz) const {
        if(static_cast<std::size_t>(nx*ny*nz)!=N)throw std::runtime_error("masked 3D octave output size mismatch");
        std::array<double,N> out{};double frequency=1.0;
        for(auto const& n:noise){const double x0=wrapped(static_cast<double>(bx)*frequency*sx),y0=static_cast<double>(by)*frequency*sy,z0=wrapped(static_cast<double>(bz)*frequency*sz);
            n.add3(out.data(),x0,y0,z0,nx,ny,nz,sx*frequency,sy*frequency,sz*frequency,frequency,mask.data());frequency*=0.5;}
        return out;
    }
    std::vector<double> generate2(int bx,int bz,int nx,int nz,double sx,double sz) const {
        std::vector<double> out(nx*nz,0.0);
        double frequency=1.0;
        for (auto const& n : noise) {
            const double x0=wrapped(static_cast<double>(bx)*frequency*sx);
            const double z0=wrapped(static_cast<double>(bz)*frequency*sz);
            int at=0;
            for(int x=0;x<nx;++x) for(int z=0;z<nz;++z)
                out[at++] += n.sample2Legacy(x0+x*sx*frequency,z0+z*sz*frequency) / frequency;
            frequency*=0.5;
        }
        return out;
    }
    template<std::size_t N>
    std::array<double,N> generate2Array(int bx,int bz,int nx,int nz,double sx,double sz) const {
        if(static_cast<std::size_t>(nx*nz)!=N)throw std::runtime_error("fixed 2D octave output size mismatch");
        std::array<double,N> out{};double frequency=1.0;
        for(auto const& n:noise){const double x0=wrapped(static_cast<double>(bx)*frequency*sx),z0=wrapped(static_cast<double>(bz)*frequency*sz);int at=0;
            for(int x=0;x<nx;++x)for(int z=0;z<nz;++z)out[static_cast<std::size_t>(at++)]+=n.sample2Legacy(x0+x*sx*frequency,z0+z*sz*frequency)/frequency;
            frequency*=0.5;}
        return out;
    }
};

struct BiomeHeight { float minimum, maximum; };
BiomeHeight biomeHeight(int id) {
    // Defaults in Release 1.2.5 are (0.1f, 0.3f).
    switch (id) {
        case 0:  return {-1.0f,0.4f}; // Ocean
        case 2:  return { 0.1f,0.2f}; // Desert
        case 3:  return { 0.2f,1.3f}; // Extreme Hills
        case 5:  return { 0.1f,0.4f}; // Taiga
        case 6:  return {-0.2f,0.1f}; // Swamp
        case 7:  return {-0.5f,0.0f}; // River
        case 10: return {-1.0f,0.5f}; // Frozen Ocean
        case 11: return {-0.5f,0.0f}; // Frozen River
        case 13: return { 0.2f,1.2f}; // Ice Mountains
        case 14: return { 0.2f,1.0f}; // Mushroom Island
        case 15: return {-1.0f,0.1f}; // Mushroom Shore
        case 16: return { 0.0f,0.1f}; // Beach
        case 17: return { 0.2f,0.7f}; // Desert Hills
        case 18: return { 0.2f,0.6f}; // Forest Hills
        case 19: return { 0.2f,0.7f}; // Taiga Hills
        case 20: return { 0.2f,0.8f}; // Extreme Hills Edge
        case 21: return { 0.2f,0.4f}; // Jungle
        case 22: return { 1.8f,0.2f}; // Jungle Hills (historical value)
        default: return { 0.1f,0.3f};
    }
}

class Terrain {
    Octaves n1,n2,n3,n4,n5,n6;
    std::array<float,25> weights{};
    bool classifyDensityCells=true;
    static constexpr int dIdx(int x,int z,int y) { return ((x*5)+z)*17+y; }
public:
    explicit Terrain(std::uint64_t seed,bool classifyCells=true) : Terrain(seed,JavaRandom(seed),classifyCells) {}
private:
    Terrain(std::uint64_t /*seed*/,JavaRandom&& random,bool classifyCells) :
        n1(random,16),n2(random,16),n3(random,8),n4(random,4),
        n5(random,10),n6(random,16),classifyDensityCells(classifyCells) {
        for(int z=-2;z<=2;++z) for(int x=-2;x<=2;++x) {
            float sum=static_cast<float>(x*x+z*z)+0.2f;
            weights[(z+2)*5+x+2]=10.0f/std::sqrt(sum);
        }
    }
public:
    using DensityLattice=std::array<double,5*5*17>;
    DensityLattice generateDensity(const Generator& g,int cx,int cz) const {
        int* biomeCells=nullptr;
        {
            ProfileTimer timer(ProfileStage::DensityBiome);
            const Range r{4,cx*4-2,cz*4-2,10,10,0,1};
            biomeCells=allocCache(&g,r);
            if(!biomeCells || genBiomes(&g,biomeCells,r)) {
                std::cerr << "cubiomes biome generation failed\n";
                std::exit(2);
            }
        }
        constexpr double SCALE=684.41200000000003;
        // Old chunk terrain has a 5 x 17 x 5 density lattice, each cell 4 x 8 x 4.
        std::array<double,5*5*17> low{},high{},selector{};std::array<double,5*5> depth{};
        {
            ProfileTimer timer(ProfileStage::PerlinNoise);
#ifdef R125_REFERENCE_BUILD
            low=n1.generate3Array<5*5*17>(cx*4,0,cz*4,5,17,5,SCALE,SCALE,SCALE);
            high=n2.generate3Array<5*5*17>(cx*4,0,cz*4,5,17,5,SCALE,SCALE,SCALE);
            selector=n3.generate3Array<5*5*17>(cx*4,0,cz*4,5,17,5,SCALE/80,SCALE/160,SCALE/80);
#else
            selector=n3.generate3Array<5*5*17>(cx*4,0,cz*4,5,17,5,SCALE/80,SCALE/160,SCALE/80);
            std::array<std::uint8_t,5*5*17> needLow{},needHigh{};
            for(std::size_t i=0;i<selector.size();++i){const double t=(selector[i]/10.0+1.0)/2.0;needLow[i]=t<=1.0;needHigh[i]=t>=0.0;
                if(activeProfile){++activeProfile->selectorPoints;activeProfile->selectorLowSkipped+=!needLow[i];activeProfile->selectorHighSkipped+=!needHigh[i];}}
            low=n1.generate3ArrayMasked<5*5*17>(needLow,cx*4,0,cz*4,5,17,5,SCALE,SCALE,SCALE);
            high=n2.generate3ArrayMasked<5*5*17>(needHigh,cx*4,0,cz*4,5,17,5,SCALE,SCALE,SCALE);
#endif
            depth=n6.generate2Array<5*5>(cx*4,cz*4,5,5,200,200);
        }
        DensityLattice density{};
        ProfileTimer blendTimer(ProfileStage::DensityBlend);
        for(int x=0;x<5;++x) for(int z=0;z<5;++z) {
            const auto central=biomeHeight(biomeCells[(z+2)*10+x+2]);
            float weightedMax=0,weightedMin=0,total=0;
            for(int dx=-2;dx<=2;++dx) for(int dz=-2;dz<=2;++dz) {
                auto neighbor=biomeHeight(biomeCells[(z+dz+2)*10+x+dx+2]);
                float w=weights[(dz+2)*5+dx+2]/(neighbor.minimum+2.0f);
                if(neighbor.minimum > central.minimum) w/=2.0f;
                weightedMax += neighbor.maximum*w;
                weightedMin += neighbor.minimum*w;
                total += w;
            }
            weightedMax /= total; weightedMin /= total;
            weightedMax=weightedMax*0.9f+0.1f;
            weightedMin=(weightedMin*4.0f-1.0f)/8.0f;
            double d=depth[x*5+z]/8000.0;
            if(d<0) d=-d*0.29999999999999999;
            d=d*3.0-2.0;
            if(d<0) {
                d/=2.0;
                if(d < -1.0) d=-1.0;
                d/=1.3999999999999999;
                d/=2.0;
            } else {
                if(d>1.0) d=1.0;
                d/=8.0;
            }
            double terrainOffset=static_cast<double>(weightedMin)+d*0.2;
            terrainOffset=terrainOffset*17.0/16.0;
            const double centerY=8.5+terrainOffset*4.0;
            for(int y=0;y<17;++y) {
                int i=dIdx(x,z,y);
                double vertical=((static_cast<double>(y)-centerY)*12.0)/static_cast<double>(weightedMax);
                if(vertical<0) vertical*=4.0;
                double a=low[i]/512.0,b=high[i]/512.0;
                double t=(selector[i]/10.0+1.0)/2.0;
                double result=(t<0?a:(t>1?b:lerp(t,a,b)))-vertical;
                if(y>13) {
                    double cutoff=static_cast<double>(static_cast<float>(y-13)/3.0f);
                    result=result*(1.0-cutoff)-10.0*cutoff;
                }
                density[i]=result;
            }
        }
        std::free(biomeCells);
        return density;
    }

    std::array<std::uint8_t,CHUNK*CHUNK*HEIGHT> generate(const Generator& g,int cx,int cz,const DensityLattice* suppliedDensity=nullptr) const {
        DensityLattice generatedDensity{};if(!suppliedDensity)generatedDensity=generateDensity(g,cx,cz);
        const auto& density=suppliedDensity?*suppliedDensity:generatedDensity;
        std::array<std::uint8_t,CHUNK*CHUNK*HEIGHT> blocks{};
        std::array<std::uint8_t,4*4*16> potentialCells{};
        ProfileTimer timer(ProfileStage::Interpolation);
        // Trilinear interpolation is a convex combination of eight corners.
        // A conservative rounding margin lets uniform cells bypass all 128
        // per-block lerps without changing a single sign near zero.
        for(int gx=0;gx<4;++gx)for(int gz=0;gz<4;++gz)for(int gy=0;gy<16;++gy){
            double lo=std::numeric_limits<double>::infinity(),hi=-std::numeric_limits<double>::infinity(),magnitude=1.0;
            for(int dx=0;dx<2;++dx)for(int dz=0;dz<2;++dz)for(int dy=0;dy<2;++dy){const double v=density[dIdx(gx+dx,gz+dz,gy+dy)];lo=std::min(lo,v);hi=std::max(hi,v);magnitude=std::max(magnitude,std::abs(v));}
            const double error=32.0*std::numeric_limits<double>::epsilon()*magnitude;
            const bool empty=classifyDensityCells&&hi < -error,solid=classifyDensityCells&&lo > error;
            potentialCells[(gx*4+gz)*16+gy]=!empty;
            if(activeProfile){if(empty)++activeProfile->densityEmptyCells;else if(solid)++activeProfile->densitySolidCells;else ++activeProfile->densityMixedCells;}
            if(empty||solid){for(int lx=0;lx<4;++lx)for(int lz=0;lz<4;++lz){const int x=gx*4+lx,z=gz*4+lz,y=gy*8,at=(x*16+z)*128+y;
                    if(solid)std::fill_n(blocks.begin()+at,8,static_cast<std::uint8_t>(1));
                    else if(y<63)std::fill_n(blocks.begin()+at,std::min(8,63-y),static_cast<std::uint8_t>(9));
                }continue;
            }
            for(int lx=0;lx<4;++lx)for(int lz=0;lz<4;++lz)for(int ly=0;ly<8;++ly){const int x=gx*4+lx,z=gz*4+lz,y=gy*8+ly,at=(x*16+z)*128+y;
                const double fx=lx*0.25,fz=lz*0.25,fy=ly*0.125;
                double a=lerp(fy,density[dIdx(gx,gz,gy)],density[dIdx(gx,gz,gy+1)]);
                double b=lerp(fy,density[dIdx(gx,gz+1,gy)],density[dIdx(gx,gz+1,gy+1)]);
                double c=lerp(fy,density[dIdx(gx+1,gz,gy)],density[dIdx(gx+1,gz,gy+1)]);
                double d=lerp(fy,density[dIdx(gx+1,gz+1,gy)],density[dIdx(gx+1,gz+1,gy+1)]);
                blocks[at]=lerp(fz,lerp(fx,a,c),lerp(fx,b,d))>0?1:(y<63?9:0);
            }
        }
        if(activeProfile){std::array<std::uint8_t,4*4*16> seen{};std::vector<int> stack;
            for(int start=0;start<static_cast<int>(potentialCells.size());++start)if(potentialCells[start]&&!seen[start]){std::uint64_t count=0;bool boundary=false;seen[start]=1;stack.push_back(start);
                while(!stack.empty()){int i=stack.back();stack.pop_back();++count;int gy=i%16,gz=(i/16)%4,gx=i/(4*16);boundary=boundary||gx==0||gx==3||gz==0||gz==3;
                    const int dx[6]={-1,1,0,0,0,0},dz[6]={0,0,-1,1,0,0},dy[6]={0,0,0,0,-1,1};for(int k=0;k<6;++k){int nx=gx+dx[k],nz=gz+dz[k],ny=gy+dy[k];if(nx>=0&&nx<4&&nz>=0&&nz<4&&ny>=0&&ny<16){int n=(nx*4+nz)*16+ny;if(potentialCells[n]&&!seen[n]){seen[n]=1;stack.push_back(n);}}}
                }++activeProfile->coarseComponents;if(boundary)++activeProfile->coarseBoundaryComponents;else{++activeProfile->coarseEnclosedComponents;activeProfile->coarseLargestEnclosedCells=std::max(activeProfile->coarseLargestEnclosedCells,count);}
            }
        }
        return blocks;
    }

    std::array<std::uint8_t,CHUNK*CHUNK*HEIGHT> generateSurface(const Generator& g,int cx,int cz,const DensityLattice* suppliedDensity=nullptr) const {
        auto blocks=generate(g,cx,cz,suppliedDensity);
        ProfileTimer timer(ProfileStage::Surface);
        Range r{1,cx*16,cz*16,16,16,0,1};
        int* biome=allocCache(&g,r);
        if(!biome || genBiomes(&g,biome,r)) {
            std::cerr<<"cubiomes block biome generation failed\n"; std::exit(2);
        }
        const auto stoneNoise=n4.generate3(cx*16,cz*16,0,16,16,1,
                                           0.0625,0.0625,0.0625);
        const std::uint64_t chunkSeed=
            static_cast<std::uint64_t>(static_cast<std::int64_t>(cx))*0x4f9939f508ULL+
            static_cast<std::uint64_t>(static_cast<std::int64_t>(cz))*0x1ef1565bd5ULL;
        JavaRandom rng(chunkSeed);
        auto props=[](int id) {
            struct P { std::uint8_t top,fill; float temperature; };
            P p{2,3,0.5f}; // grass, dirt
            if(id==2 || id==16 || id==17) p={12,12, id==2||id==17?2.0f:0.8f};
            else if(id==14 || id==15) p={110,3,0.9f};
            else if(id==3 || id==20) p.temperature=0.2f;
            else if(id==4 || id==18) p.temperature=0.7f;
            else if(id==5 || id==19) p.temperature=0.05f;
            else if(id==6) p.temperature=0.8f;
            else if(id==10 || id==11 || id==12 || id==13) p.temperature=0.0f;
            else if(id==14 || id==15) p.temperature=0.9f;
            else if(id==21 || id==22) p.temperature=1.2f;
            else if(id==1 || id==16) p.temperature=0.8f;
            return p;
        };
        for(int z=0;z<16;++z) for(int x=0;x<16;++x) {
            auto bp=props(biome[z*16+x]);
            int thickness=static_cast<int>(stoneNoise[x*16+z]/3.0+3.0+rng.nextDouble()*0.25);
            int remaining=-1;
            std::uint8_t top=bp.top,fill=bp.fill;
            for(int y=127;y>=0;--y) {
                int idx=(x*16+z)*128+y;
                if(y<=rng.nextInt(5)) { blocks[idx]=7; continue; }
                std::uint8_t block=blocks[idx];
                if(block==0) { remaining=-1; continue; }
                if(block!=1) continue;
                if(remaining==-1) {
                    if(thickness<=0) { top=0; fill=1; }
                    else if(y>=59 && y<=64) { top=bp.top; fill=bp.fill; }
                    if(y<63 && top==0) top=bp.temperature<0.15f?79:9;
                    remaining=thickness;
                    blocks[idx]=y>=62?top:fill;
                } else if(remaining>0) {
                    --remaining; blocks[idx]=fill;
                    if(remaining==0 && fill==12) {
                        remaining=rng.nextInt(4); fill=24;
                    }
                }
            }
        }
        std::free(biome);
        return blocks;
    }
};

#ifdef _WIN32
// The exact biome scan has already proved that candidate chunks contain
// Extreme Hills. Density blending needs a 10x10 quart-biome stencil per
// chunk; query the union stencil once per seed instead of allocating and
// running cubiomes separately for every one of the overlapping chunks.
class GpuDensityBiomeCache {
    const Generator& generator;
    int radius,origin,width;
    std::vector<int> grid;
public:
    GpuDensityBiomeCache(const Generator& g,int r):generator(g),radius(std::max(0,r)),origin(-std::max(0,r)*4-2),width(std::max(0,r)*8+10),grid(static_cast<std::size_t>(width)*width){
        const Range range{4,origin,origin,width,width,0,1};int* result=allocCache(&generator,range);
        if(!result||genBiomes(&generator,result,range)){std::free(result);throw std::runtime_error("cubiomes batched density-biome query failed");}
        std::copy_n(result,grid.size(),grid.data());std::free(result);
    }
    std::array<int,100> get(int cx,int cz) const {
        std::array<int,100> result{};
        if(cx>=-radius&&cx<=radius&&cz>=-radius&&cz<=radius){
            const int baseX=cx*4-2-origin,baseZ=cz*4-2-origin;
            for(int z=0;z<10;++z)std::copy_n(grid.data()+static_cast<std::size_t>(baseZ+z)*width+baseX,10,result.data()+z*10);
        }else{
            const Range range{4,cx*4-2,cz*4-2,10,10,0,1};int* values=allocCache(&generator,range);
            if(!values||genBiomes(&generator,values,range)){std::free(values);throw std::runtime_error("cubiomes adaptive density-biome query failed");}
            std::copy_n(values,100,result.data());std::free(values);
        }
        return result;
    }
};

class GpuDensityService {
public:
    using DensityLattice=Terrain::DensityLattice;
private:
    struct Request { R125GpuDensityJob job{};std::promise<DensityLattice> promise;std::chrono::steady_clock::time_point queuedAt; };
    HMODULE library=nullptr;R125GpuDensityBatchFn batchFn=nullptr;
    R125GpuScoutBatchFn scoutFn=nullptr;R125GpuScoutFusedBatchFn scoutFusedFn=nullptr;R125GpuTopologyBatchFn topologyFn=nullptr;R125GpuTimingStatsFn timingFn=nullptr;R125GpuBackendNameFn backendNameFn=nullptr;
    std::mutex mutex;std::condition_variable ready;std::deque<std::unique_ptr<Request>> queue;
    std::thread service;bool stopping=false;std::size_t maxBatch;
    std::atomic<std::uint64_t> batches_{0},jobs_{0},failures_{0};
    std::atomic<std::uint64_t> queueWaitNs_{0},maxQueueWaitNs_{0},densityCallNs_{0},scoutCallNs_{0};
    std::mutex waitMutex_;std::uint64_t activeWaiters_=0,waitUnionNs_=0;std::chrono::steady_clock::time_point waitUnionStart_{};
    std::vector<std::unique_ptr<Request>> requests;
    std::vector<R125GpuDensityJob> jobBuffer;
    std::vector<double> density;

    void run(){
        for(;;){requests.clear();
            {std::unique_lock<std::mutex> lock(mutex);ready.wait(lock,[&]{return stopping||!queue.empty();});
                if(stopping&&queue.empty())break;
                ready.wait_for(lock,std::chrono::microseconds(150),[&]{return stopping||queue.size()>=maxBatch;});
                const auto n=std::min(maxBatch,queue.size());for(std::size_t i=0;i<n;++i){requests.push_back(std::move(queue.front()));queue.pop_front();}}
            if(requests.empty())continue;
            const auto dispatch=std::chrono::steady_clock::now();for(const auto& r:requests){const auto wait=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(dispatch-r->queuedAt).count());queueWaitNs_+=wait;auto maxWait=maxQueueWaitNs_.load();while(maxWait<wait&&!maxQueueWaitNs_.compare_exchange_weak(maxWait,wait)){} }
            jobBuffer.resize(requests.size());density.resize(requests.size()*5*5*17);for(std::size_t i=0;i<requests.size();++i)jobBuffer[i]=requests[i]->job;
            char error[512]{};const auto callStart=std::chrono::steady_clock::now();const int status=batchFn(jobBuffer.data(),jobBuffer.size(),density.data(),error,sizeof(error));densityCallNs_+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-callStart).count());++batches_;jobs_+=jobBuffer.size();
            if(status){++failures_;auto failure=std::make_exception_ptr(std::runtime_error(error[0]?error:"HIP density batch failed"));for(auto& r:requests)r->promise.set_exception(failure);}
            else for(std::size_t i=0;i<requests.size();++i){DensityLattice result{};std::memcpy(result.data(),density.data()+i*result.size(),result.size()*sizeof(double));requests[i]->promise.set_value(std::move(result));}
        }
    }
public:
    explicit GpuDensityService(std::size_t batchSize):maxBatch(std::max<std::size_t>(1,batchSize)){
        requests.reserve(maxBatch);jobBuffer.reserve(maxBatch);density.reserve(maxBatch*5*5*17);
        wchar_t executable[MAX_PATH]{};const DWORD length=GetModuleFileNameW(nullptr,executable,MAX_PATH);if(!length||length==MAX_PATH)throw std::runtime_error("cannot locate GPU backend relative to executable");
        const auto path=std::filesystem::path(executable).parent_path()/L"r125_gpu_backend.dll";library=LoadLibraryW(path.c_str());if(!library)throw std::runtime_error("cannot load "+path.string()+" (run tools\\build-hip-selector.ps1)");
        batchFn=reinterpret_cast<R125GpuDensityBatchFn>(GetProcAddress(library,"r125GpuDensityBatch"));if(!batchFn){FreeLibrary(library);library=nullptr;throw std::runtime_error("r125_gpu_backend.dll does not export r125GpuDensityBatch");}
        scoutFn=reinterpret_cast<R125GpuScoutBatchFn>(GetProcAddress(library,"r125GpuScoutBatch"));if(!scoutFn){FreeLibrary(library);library=nullptr;throw std::runtime_error("r125_gpu_backend.dll does not export r125GpuScoutBatch");}
        scoutFusedFn=reinterpret_cast<R125GpuScoutFusedBatchFn>(GetProcAddress(library,"r125GpuScoutFusedBatch"));
        topologyFn=reinterpret_cast<R125GpuTopologyBatchFn>(GetProcAddress(library,"r125GpuCoarseTopologyBatch"));
        timingFn=reinterpret_cast<R125GpuTimingStatsFn>(GetProcAddress(library,"r125GpuGetTimingStats"));
        backendNameFn=reinterpret_cast<R125GpuBackendNameFn>(GetProcAddress(library,"r125GpuBackendName"));
        service=std::thread([this]{run();});
    }
    ~GpuDensityService(){if(service.joinable()){{std::lock_guard<std::mutex> lock(mutex);stopping=true;}ready.notify_all();service.join();}if(library)FreeLibrary(library);}
    GpuDensityService(const GpuDensityService&)=delete;GpuDensityService& operator=(const GpuDensityService&)=delete;
    std::future<DensityLattice> submit(std::uint64_t seed,int cx,int cz,const std::array<int,100>& biomes){
        auto request=std::make_unique<Request>();request->job.seed=seed;request->job.cx=cx;request->job.cz=cz;
        std::copy(biomes.begin(),biomes.end(),request->job.biomes);
        request->queuedAt=std::chrono::steady_clock::now();auto future=request->promise.get_future();{std::lock_guard<std::mutex> lock(mutex);queue.push_back(std::move(request));}ready.notify_one();return future;
    }
    std::vector<std::uint32_t> scoutBatch(const std::vector<R125GpuDensityJob>& jobs,int radius){
        if(jobs.empty())return {};
        std::vector<std::uint32_t> scores(jobs.size());char error[512]{};const auto callStart=std::chrono::steady_clock::now();const int status=scoutFn(jobs.data(),jobs.size(),scores.data(),radius,error,sizeof(error));scoutCallNs_+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-callStart).count());
        if(status){++failures_;throw std::runtime_error(error[0]?error:"HIP scout batch failed");}return scores;
    }
    void scoutFusedBatch(const std::vector<R125GpuDensityJob>& jobs,int radius,std::uint32_t primaryMinimum,std::uint32_t rescueMinimum,
                         std::vector<std::uint32_t>& scores,std::vector<std::uint32_t>& rescueScores,std::vector<std::uint32_t>& rescued){
        if(jobs.empty()){scores.clear();rescueScores.clear();rescued.clear();return;}if(!scoutFusedFn)throw std::runtime_error("GPU backend lacks fused scout rescue stage");
        scores.resize(jobs.size());rescueScores.resize(jobs.size());rescued.resize(jobs.size());std::uint32_t n=0;char error[512]{};const int status=scoutFusedFn(jobs.data(),jobs.size(),scores.data(),rescueScores.data(),rescued.data(),&n,primaryMinimum,radius,rescueMinimum,error,sizeof(error));if(status)throw std::runtime_error(error[0]?error:"HIP fused scout batch failed");rescued.resize(n);
    }
    void coarseTopologyBatch(const std::vector<std::pair<std::uint64_t,std::uint32_t>>& candidates,int radius,std::uint32_t minimum,std::uint32_t scoutRescue,
                             std::vector<R125GpuTopologyResult>& scores,std::vector<std::uint32_t>& compacted){
        if(candidates.empty())return;if(!topologyFn)throw std::runtime_error("GPU backend lacks optional coarse topology stage");
        std::vector<R125GpuDensityJob> jobs(candidates.size()*9);std::vector<std::uint32_t> scoutScores(candidates.size());for(std::size_t i=0;i<candidates.size();++i){scoutScores[i]=candidates[i].second;for(int a=0;a<9;++a){auto& j=jobs[i*9+static_cast<std::size_t>(a)];j.seed=candidates[i].first;j.cx=(a/3-1)*radius;j.cz=(a%3-1)*radius;std::fill(std::begin(j.biomes),std::end(j.biomes),3);}}
        scores.resize(candidates.size());compacted.resize(candidates.size());std::uint32_t n=0;char error[512]{};const int status=topologyFn(jobs.data(),candidates.size(),scoutScores.data(),minimum,scoutRescue,scores.data(),compacted.data(),&n,error,sizeof(error));if(status)throw std::runtime_error(error[0]?error:"HIP coarse topology stage failed");compacted.resize(n);
    }
    DensityLattice await(std::future<DensityLattice>& future){
        {std::lock_guard<std::mutex> lock(waitMutex_);if(activeWaiters_++==0)waitUnionStart_=std::chrono::steady_clock::now();}
        try{auto value=future.get();std::lock_guard<std::mutex> lock(waitMutex_);if(--activeWaiters_==0)waitUnionNs_+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-waitUnionStart_).count());return value;}
        catch(...){std::lock_guard<std::mutex> lock(waitMutex_);if(--activeWaiters_==0)waitUnionNs_+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-waitUnionStart_).count());throw;}
    }
    std::uint64_t batches()const{return batches_.load();}std::uint64_t jobs()const{return jobs_.load();}std::uint64_t failures()const{return failures_.load();}
    std::uint64_t queueWaitNs()const{return queueWaitNs_.load();}std::uint64_t densityCallNs()const{return densityCallNs_.load();}std::uint64_t scoutCallNs()const{return scoutCallNs_.load();}
    const char* backendName()const{return backendNameFn?backendNameFn():"GPU";}
    std::uint64_t maxQueueWaitNs()const{return maxQueueWaitNs_.load();}std::uint64_t waitUnionNs(){std::lock_guard<std::mutex> lock(waitMutex_);return waitUnionNs_;}
    bool timingStats(R125GpuTimingStats& stats)const{return timingFn&&timingFn(&stats)==0;}
};
#endif

using ChunkBlocks=std::array<std::uint8_t,CHUNK*CHUNK*HEIGHT>;

class CaveCarver {
    static constexpr int RANGE=8;
    static int idx(int x,int z,int y) { return (x*16+z)*128+y; }

    static std::uint8_t biomeTop(const Generator& g,int wx,int wz) {
        int id=getBiomeAt(&g,1,wx,0,wz);
        if(id==2 || id==16 || id==17) return 12;
        if(id==14 || id==15) return 110;
        return 2;
    }

    void node(const Generator& g,JavaRandom& mapRng,std::int64_t nodeSeed,int targetX,int targetZ,
              ChunkBlocks& b,double x,double y,double z,float radius,float yaw,float pitch,
              int step,int maxStep,double verticalScale) const {
        const double centerX=targetX*16+8,centerZ=targetZ*16+8;
        float yawVelocity=0.0f,pitchVelocity=0.0f;
        JavaRandom random(static_cast<std::uint64_t>(nodeSeed));
        if(maxStep<=0) { int n=RANGE*16-16; maxStep=n-random.nextInt(n/4); }
        bool large=false;
        if(step==-1) { step=maxStep/2; large=true; }
        int branch=random.nextInt(maxStep/2)+maxStep/4;
        bool gentle=random.nextInt(6)==0;
        for(;step<maxStep;++step) {
            double horizontal=1.5+static_cast<double>(legacyTrig().sin((static_cast<float>(step)*static_cast<float>(3.14159265358979323846))/static_cast<float>(maxStep))*radius);
            double vertical=horizontal*verticalScale;
            float cp=legacyTrig().cos(pitch),sp=legacyTrig().sin(pitch);
            x+=legacyTrig().cos(yaw)*cp; y+=sp; z+=legacyTrig().sin(yaw)*cp;
            pitch*=gentle?0.92f:0.7f; pitch+=pitchVelocity*0.1f; yaw+=yawVelocity*0.1f;
            pitchVelocity*=0.9f; yawVelocity*=0.75f;
            pitchVelocity+=(random.nextFloat()-random.nextFloat())*random.nextFloat()*2.0f;
            yawVelocity+=(random.nextFloat()-random.nextFloat())*random.nextFloat()*4.0f;
            if(!large && step==branch && radius>1.0f && maxStep>0) {
                auto leftSeed=random.nextLong(); float leftRadius=random.nextFloat()*0.5f+0.5f;
                node(g,mapRng,leftSeed,targetX,targetZ,b,x,y,z,leftRadius,
                     yaw-static_cast<float>(3.14159265358979323846)/2.0f,pitch/3.0f,step,maxStep,1.0);
                auto rightSeed=random.nextLong(); float rightRadius=random.nextFloat()*0.5f+0.5f;
                node(g,mapRng,rightSeed,targetX,targetZ,b,x,y,z,rightRadius,
                     yaw+static_cast<float>(3.14159265358979323846)/2.0f,pitch/3.0f,step,maxStep,1.0);
                return;
            }
            if(!large && random.nextInt(4)==0) continue;
            double dx=x-centerX,dz=z-centerZ,remain=maxStep-step,reach=radius+18.0;
            if(dx*dx+dz*dz-remain*remain>reach*reach) return;
            if(x<centerX-16.0-horizontal*2.0 || z<centerZ-16.0-horizontal*2.0 ||
               x>centerX+16.0+horizontal*2.0 || z>centerZ+16.0+horizontal*2.0) continue;
            int minX=floorInt(x-horizontal)-targetX*16-1,maxX=floorInt(x+horizontal)-targetX*16+1;
            int minY=floorInt(y-vertical)-1,maxY=floorInt(y+vertical)+1;
            int minZ=floorInt(z-horizontal)-targetZ*16-1,maxZ=floorInt(z+horizontal)-targetZ*16+1;
            minX=std::max(minX,0);maxX=std::min(maxX,16);minY=std::max(minY,1);maxY=std::min(maxY,120);minZ=std::max(minZ,0);maxZ=std::min(maxZ,16);
            bool water=false;
            for(int bx=minX;!water&&bx<maxX;++bx) for(int bz=minZ;!water&&bz<maxZ;++bz)
                for(int by=maxY+1;!water&&by>=minY-1;--by) {
                    if(by>=0&&by<128 && (b[idx(bx,bz,by)]==8||b[idx(bx,bz,by)]==9)) water=true;
                    if(by!=minY-1&&bx!=minX&&bx!=maxX-1&&bz!=minZ&&bz!=maxZ-1) by=minY;
                }
            if(water) continue;
            for(int bx=minX;bx<maxX;++bx) {
                double nx=((bx+targetX*16+0.5)-x)/horizontal;
                for(int bz=minZ;bz<maxZ;++bz) {
                    double nz=((bz+targetZ*16+0.5)-z)/horizontal;
                    if(nx*nx+nz*nz>=1.0) continue;
                    bool grass=false;
                    for(int by=maxY-1;by>=minY;--by) {
                        double ny=((by+0.5)-y)/vertical;
                        if(ny>-0.69999999999999996 && nx*nx+ny*ny+nz*nz<1.0) {
                            auto& block=b[idx(bx,bz,by+1)];
                            if(block==2) grass=true;
                            if(block==1||block==3||block==2) {
                                block=by<10?10:0;
                                if(by>=10&&grass&&b[idx(bx,bz,by)]==3)
                                    b[idx(bx,bz,by)]=biomeTop(g,bx+targetX*16,bz+targetZ*16);
                            }
                        }
                    }
                }
            }
            if(large) break;
        }
    }

    void recursive(const Generator& g,JavaRandom& rng,int sourceX,int sourceZ,int targetX,int targetZ,ChunkBlocks& b) const {
        int count=rng.nextInt(rng.nextInt(rng.nextInt(40)+1)+1);
        if(rng.nextInt(15)!=0) count=0;
        for(int j=0;j<count;++j) {
            double x=sourceX*16+rng.nextInt(16);
            double y=rng.nextInt(rng.nextInt(120)+8);
            double z=sourceZ*16+rng.nextInt(16);
            int nodes=1;
            if(rng.nextInt(4)==0) {
                auto largeSeed=rng.nextLong(); float largeRadius=1.0f+rng.nextFloat()*6.0f;
                node(g,rng,largeSeed,targetX,targetZ,b,x,y,z,largeRadius,0,0,-1,-1,0.5);
                nodes+=rng.nextInt(4);
            }
            for(int n=0;n<nodes;++n) {
                float yaw=rng.nextFloat()*static_cast<float>(3.14159265358979323846)*2.0f;
                float pitch=((rng.nextFloat()-0.5f)*2.0f)/8.0f;
                float radius=rng.nextFloat()*2.0f+rng.nextFloat();
                if(rng.nextInt(10)==0) radius*=rng.nextFloat()*rng.nextFloat()*3.0f+1.0f;
                node(g,rng,rng.nextLong(),targetX,targetZ,b,x,y,z,radius,yaw,pitch,0,0,1.0);
            }
        }
    }
public:
    void generate(const Generator& g,std::uint64_t seed,int cx,int cz,ChunkBlocks& b) const {
        JavaRandom rng(seed); auto a=rng.nextLong(),d=rng.nextLong();
        for(int sx=cx-RANGE;sx<=cx+RANGE;++sx) for(int sz=cz-RANGE;sz<=cz+RANGE;++sz) {
            std::uint64_t s=static_cast<std::uint64_t>(static_cast<std::int64_t>(sx))*static_cast<std::uint64_t>(a)^
                            static_cast<std::uint64_t>(static_cast<std::int64_t>(sz))*static_cast<std::uint64_t>(d)^seed;
            rng.setSeed(s); recursive(g,rng,sx,sz,cx,cz,b);
        }
    }
};

class RavineCarver {
    static constexpr int RANGE=8;
    static int idx(int x,int z,int y) { return (x*16+z)*128+y; }
    static std::uint8_t biomeTop(const Generator& g,int wx,int wz) {
        int id=getBiomeAt(&g,1,wx,0,wz);
        if(id==2 || id==16 || id==17) return 12;
        if(id==14 || id==15) return 110;
        return 2;
    }
    void node(const Generator& g,std::int64_t nodeSeed,int targetX,int targetZ,ChunkBlocks& b,
              double x,double y,double z,float radius,float yaw,float pitch,
              int step,int maxStep,double verticalScale) const {
        JavaRandom random(static_cast<std::uint64_t>(nodeSeed));
        const double centerX=targetX*16+8,centerZ=targetZ*16+8;
        float yawVelocity=0.0f,pitchVelocity=0.0f;
        if(maxStep<=0) { int n=RANGE*16-16; maxStep=n-random.nextInt(n/4); }
        bool oneShot=false;
        if(step==-1) { step=maxStep/2; oneShot=true; }
        std::array<float,128> width{}; float value=1.0f;
        for(int i=0;i<128;++i) {
            if(i==0||random.nextInt(3)==0) value=1.0f+random.nextFloat()*random.nextFloat();
            width[i]=value*value;
        }
        for(;step<maxStep;++step) {
            double horizontal=1.5+static_cast<double>(legacyTrig().sin((static_cast<float>(step)*static_cast<float>(3.14159265358979323846))/static_cast<float>(maxStep))*radius);
            double vertical=horizontal*verticalScale;
            horizontal*=static_cast<double>(random.nextFloat())*0.25+0.75;
            vertical*=static_cast<double>(random.nextFloat())*0.25+0.75;
            float cp=legacyTrig().cos(pitch),sp=legacyTrig().sin(pitch);
            x+=legacyTrig().cos(yaw)*cp; y+=sp; z+=legacyTrig().sin(yaw)*cp;
            pitch*=0.7f; pitch+=pitchVelocity*0.05f; yaw+=yawVelocity*0.05f;
            pitchVelocity*=0.8f; yawVelocity*=0.5f;
            pitchVelocity+=(random.nextFloat()-random.nextFloat())*random.nextFloat()*2.0f;
            yawVelocity+=(random.nextFloat()-random.nextFloat())*random.nextFloat()*4.0f;
            if(!oneShot&&random.nextInt(4)==0) continue;
            double dx=x-centerX,dz=z-centerZ,remain=maxStep-step,reach=radius+18.0;
            if(dx*dx+dz*dz-remain*remain>reach*reach) return;
            if(x<centerX-16.0-horizontal*2.0 || z<centerZ-16.0-horizontal*2.0 ||
               x>centerX+16.0+horizontal*2.0 || z>centerZ+16.0+horizontal*2.0) continue;
            int minX=floorInt(x-horizontal)-targetX*16-1,maxX=floorInt(x+horizontal)-targetX*16+1;
            int minY=floorInt(y-vertical)-1,maxY=floorInt(y+vertical)+1;
            int minZ=floorInt(z-horizontal)-targetZ*16-1,maxZ=floorInt(z+horizontal)-targetZ*16+1;
            minX=std::max(minX,0);maxX=std::min(maxX,16);minY=std::max(minY,1);maxY=std::min(maxY,120);minZ=std::max(minZ,0);maxZ=std::min(maxZ,16);
            bool water=false;
            for(int bx=minX;!water&&bx<maxX;++bx) for(int bz=minZ;!water&&bz<maxZ;++bz)
                for(int by=maxY+1;!water&&by>=minY-1;--by) {
                    if(by>=0&&by<128&&(b[idx(bx,bz,by)]==8||b[idx(bx,bz,by)]==9)) water=true;
                    if(by!=minY-1&&bx!=minX&&bx!=maxX-1&&bz!=minZ&&bz!=maxZ-1) by=minY;
                }
            if(water) continue;
            for(int bx=minX;bx<maxX;++bx) {
                double nx=((bx+targetX*16+0.5)-x)/horizontal;
                for(int bz=minZ;bz<maxZ;++bz) {
                    double nz=((bz+targetZ*16+0.5)-z)/horizontal;
                    if(nx*nx+nz*nz>=1.0) continue;
                    bool grass=false;
                    for(int by=maxY-1;by>=minY;--by) {
                        double ny=((by+0.5)-y)/vertical;
                        if((nx*nx+nz*nz)*static_cast<double>(width[by])+(ny*ny)/6.0<1.0) {
                            auto& block=b[idx(bx,bz,by+1)];
                            if(block==2) grass=true;
                            if(block==1||block==3||block==2) {
                                block=by<10?10:0;
                                if(by>=10&&grass&&b[idx(bx,bz,by)]==3)
                                    b[idx(bx,bz,by)]=biomeTop(g,bx+targetX*16,bz+targetZ*16);
                            }
                        }
                    }
                }
            }
            if(oneShot) break;
        }
    }
    void recursive(const Generator& g,JavaRandom& rng,int sourceX,int sourceZ,int targetX,int targetZ,ChunkBlocks& b) const {
        if(rng.nextInt(50)!=0) return;
        double x=sourceX*16+rng.nextInt(16);
        double y=rng.nextInt(rng.nextInt(40)+8)+20;
        double z=sourceZ*16+rng.nextInt(16);
        float yaw=rng.nextFloat()*static_cast<float>(3.14159265358979323846)*2.0f;
        float pitch=((rng.nextFloat()-0.5f)*2.0f)/8.0f;
        float radius=(rng.nextFloat()*2.0f+rng.nextFloat())*2.0f;
        auto nodeSeed=rng.nextLong();
        node(g,nodeSeed,targetX,targetZ,b,x,y,z,radius,yaw,pitch,0,0,3.0);
    }
public:
    void generate(const Generator& g,std::uint64_t seed,int cx,int cz,ChunkBlocks& b) const {
        JavaRandom rng(seed); auto a=rng.nextLong(),d=rng.nextLong();
        for(int sx=cx-RANGE;sx<=cx+RANGE;++sx) for(int sz=cz-RANGE;sz<=cz+RANGE;++sz) {
            std::uint64_t s=static_cast<std::uint64_t>(static_cast<std::int64_t>(sx))*static_cast<std::uint64_t>(a)^
                            static_cast<std::uint64_t>(static_cast<std::int64_t>(sz))*static_cast<std::uint64_t>(d)^seed;
            rng.setSeed(s); recursive(g,rng,sx,sz,cx,cz,b);
        }
    }
};

ChunkBlocks generateFullChunk(const Generator& g,const Terrain& terrain,std::uint64_t seed,int cx,int cz,const Terrain::DensityLattice* suppliedDensity=nullptr) {
    auto blocks=terrain.generateSurface(g,cx,cz,suppliedDensity);
    {ProfileTimer timer(ProfileStage::Caves);CaveCarver().generate(g,seed,cx,cz,blocks);}
    {ProfileTimer timer(ProfileStage::Ravines);RavineCarver().generate(g,seed,cx,cz,blocks);}
    return blocks;
}

struct Island {
    std::uint64_t blocks=0, horizontalFootprint=0;
    std::vector<std::tuple<int,int,int>> previewColumns;
    int minX=0,maxX=0,minY=0,maxY=0,minZ=0,maxZ=0;
    int teleportX=0,teleportY=0,teleportZ=0;
    int chunksOccupied=0;
    int canonicalX=0,canonicalY=0,canonicalZ=0;
    // Minimum number of air blocks on a 6-connected path to any other stone.
    // A value of -1 means the nearest terrain lies outside the measured window.
    int airGap=-1;
};
inline bool isTerrainSolid(std::uint8_t id) {
    switch(id) {
        case 1: case 2: case 3: case 7: case 12: case 13: case 24: case 79: case 110: return true;
        default: return false;
    }
}
bool chunkContainsExtremeHills(const Generator& g,int cx,int cz) {
    ProfileTimer timer(ProfileStage::BiomeFilter);
    const Range r{1,cx*16,cz*16,16,16,0,1};int* ids=allocCache(&g,r);
    if(!ids||genBiomes(&g,ids,r)){std::free(ids);throw std::runtime_error("cubiomes chunk biome generation failed");}
    bool found=false;for(int i=0;i<256&&!found;++i)found=ids[i]==HILLS;std::free(ids);return found;
}
struct BiomeFeatures {
    std::uint32_t ehCells=0,ehChunks=0,maxCellComponent=0,maxChunkComponent=0,boundaryEdges=0;
    std::uint32_t spanX=0,spanZ=0,neighborOcean=0,neighborPlains=0,neighborDesert=0,
                  neighborForest=0,neighborTaiga=0,neighborRiver=0,neighborEdge=0,neighborOther=0;
};
struct BiomeScan { std::vector<std::pair<int,int>> chunks;BiomeFeatures features; };
struct SmartFilterConfig {
    std::uint32_t minCells=16,minChunks=1,minCellComponent=16,minSpan=4;
};
bool passesSmartFilter(const BiomeFeatures& f,const SmartFilterConfig& c) {
    return f.ehCells>=c.minCells&&f.ehChunks>=c.minChunks&&
           f.maxCellComponent>=c.minCellComponent&&std::min(f.spanX,f.spanZ)>=c.minSpan;
}

BiomeScan scanExtremeHills(const Generator& g,int radius,bool extractFeatures=true) {
    ProfileTimer timer(ProfileStage::BiomeFilter);
    const int chunksWide=radius*2+1,blocksWide=chunksWide*16,halo=extractFeatures?1:0,queryWide=blocksWide+2*halo;
    // Query a one-block halo so edge-neighbor features describe actual biomes,
    // while only the inner square is allowed to select search chunks.
    const Range r{1,-radius*16-halo,-radius*16-halo,queryWide,queryWide,0,1};int* ids=allocCache(&g,r);
    if(!ids||genBiomes(&g,ids,r)){std::free(ids);throw std::runtime_error("cubiomes batched biome generation failed");}
    BiomeScan result;int minX=blocksWide,minZ=blocksWide,maxX=-1,maxZ=-1;
    std::vector<std::uint8_t> eh,chunkEh;if(extractFeatures){eh.resize(static_cast<std::size_t>(blocksWide)*blocksWide);chunkEh.resize(static_cast<std::size_t>(chunksWide)*chunksWide);}
    auto biomeAt=[&](int x,int z){return ids[(z+halo)*queryWide+x+halo];};
    auto neighbor=[&](int id){auto& f=result.features;if(id==0||id==10)++f.neighborOcean;else if(id==1)++f.neighborPlains;else if(id==2||id==17)++f.neighborDesert;else if(id==4||id==18)++f.neighborForest;else if(id==5||id==19)++f.neighborTaiga;else if(id==7||id==11)++f.neighborRiver;else if(id==HILLS_EDGE)++f.neighborEdge;else ++f.neighborOther;};
    if(extractFeatures)for(int z=0;z<blocksWide;++z)for(int x=0;x<blocksWide;++x)if(biomeAt(x,z)==HILLS){
        eh[z*blocksWide+x]=1;++result.features.ehCells;minX=std::min(minX,x);maxX=std::max(maxX,x);minZ=std::min(minZ,z);maxZ=std::max(maxZ,z);
        const int dx[4]={-1,1,0,0},dz[4]={0,0,-1,1};for(int k=0;k<4;++k){int nx=x+dx[k],nz=z+dz[k];const int id=biomeAt(nx,nz);if(id!=HILLS){++result.features.boundaryEdges;neighbor(id);}}
    }
    if(result.features.ehCells){result.features.spanX=maxX-minX+1;result.features.spanZ=maxZ-minZ+1;}
    for(int cx=-radius;cx<=radius;++cx)for(int cz=-radius;cz<=radius;++cz){
        const int ox=(cx+radius)*16,oz=(cz+radius)*16;bool found=false;
        for(int x=0;x<16&&!found;++x)for(int z=0;z<16&&!found;++z)found=biomeAt(ox+x,oz+z)==HILLS;
        if(found){result.chunks.emplace_back(cx,cz);if(extractFeatures)chunkEh[(cz+radius)*chunksWide+cx+radius]=1;}
    }
    result.features.ehChunks=static_cast<std::uint32_t>(result.chunks.size());
    auto maxComponent=[](const std::vector<std::uint8_t>& mask,int width){std::vector<std::uint8_t> seen(mask.size(),0);std::vector<int> stack;std::uint32_t best=0;for(int start=0;start<static_cast<int>(mask.size());++start)if(mask[start]&&!seen[start]){std::uint32_t count=0;seen[start]=1;stack.push_back(start);while(!stack.empty()){int i=stack.back();stack.pop_back();++count;int x=i%width,z=i/width;const int n[4]={i-1,i+1,i-width,i+width};if(x>0&&!seen[n[0]]&&mask[n[0]]){seen[n[0]]=1;stack.push_back(n[0]);}if(x+1<width&&!seen[n[1]]&&mask[n[1]]){seen[n[1]]=1;stack.push_back(n[1]);}if(z>0&&!seen[n[2]]&&mask[n[2]]){seen[n[2]]=1;stack.push_back(n[2]);}if(z+1<width&&!seen[n[3]]&&mask[n[3]]){seen[n[3]]=1;stack.push_back(n[3]);}}best=std::max(best,count);}return best;};
    if(extractFeatures){result.features.maxCellComponent=maxComponent(eh,blocksWide);result.features.maxChunkComponent=maxComponent(chunkEh,chunksWide);}
    std::free(ids);return result;
}
std::vector<std::pair<int,int>> extremeHillsChunks(const Generator& g,int radius) {
    return scanExtremeHills(g,radius).chunks;
}

std::vector<Island> analyzeWindow(const std::vector<std::uint8_t>& voxels,int cx,int cz,int minBlocks) {
    constexpr int W=48,D=48,H=128,TOTAL=W*D*H;
    if(static_cast<int>(voxels.size())!=TOTAL) return {};
    auto index=[=](int x,int z,int y) { return (x*D+z)*H+y; };
    std::vector<std::uint8_t> visited(TOTAL,0);
    std::vector<Island> hits;
    std::vector<int> todo; todo.reserve(100000);
    for(int x=0;x<W;++x) for(int z=0;z<D;++z) for(int y=70;y<127;++y) {
        int start=index(x,z,y);
        if(!isTerrainSolid(voxels[start]) || visited[start]) continue;
        Island island{};island.minX=island.maxX=x;island.minY=island.maxY=y;island.minZ=island.maxZ=z;bool boundary=false;
        todo.clear(); todo.push_back(start); visited[start]=1;
        for(std::size_t head=0;head<todo.size();++head) {
            int id=todo[head],cy=id%H,cz0=(id/H)%D,cxx=id/(D*H);
            ++island.blocks;
            island.minX=std::min(island.minX,cxx);island.maxX=std::max(island.maxX,cxx);
            island.minY=std::min(island.minY,cy);island.maxY=std::max(island.maxY,cy);
            island.minZ=std::min(island.minZ,cz0);island.maxZ=std::max(island.maxZ,cz0);
            if(cxx==0||cxx==W-1||cz0==0||cz0==D-1||cy==0||cy==H-1) boundary=true;
            const int nx[6]={cxx-1,cxx+1,cxx,cxx,cxx,cxx},nz[6]={cz0,cz0,cz0-1,cz0+1,cz0,cz0},ny[6]={cy,cy,cy,cy,cy-1,cy+1};
            for(int k=0;k<6;++k) if(nx[k]>=0&&nx[k]<W&&nz[k]>=0&&nz[k]<D&&ny[k]>=0&&ny[k]<H) {
                int next=index(nx[k],nz[k],ny[k]);
                if(isTerrainSolid(voxels[next])&&!visited[next]) {visited[next]=1;todo.push_back(next);}
            }
        }
        bool center=island.maxX>=16&&island.minX<32&&island.maxZ>=16&&island.minZ<32;
        if(!boundary&&center&&island.blocks>=static_cast<std::uint64_t>(minBlocks)) {
            std::vector<std::uint8_t> member(TOTAL,0); std::vector<std::int16_t> distance(TOTAL,-1); std::queue<int> air;
            for(int id:todo) member[id]=1;
            for(int id:todo) {
                int iy=id%H,iz=(id/H)%D,ix=id/(D*H);
                const int ax[6]={ix-1,ix+1,ix,ix,ix,ix},az[6]={iz,iz,iz-1,iz+1,iz,iz},ay[6]={iy,iy,iy,iy,iy-1,iy+1};
                for(int k=0;k<6;++k) if(ax[k]>=0&&ax[k]<W&&az[k]>=0&&az[k]<D&&ay[k]>=0&&ay[k]<H) {
                    int n=index(ax[k],az[k],ay[k]); if(!isTerrainSolid(voxels[n])&&distance[n]<0){distance[n]=1;air.push(n);}
                }
            }
            while(!air.empty()&&island.airGap<0) {
                int id=air.front();air.pop();int iy=id%H,iz=(id/H)%D,ix=id/(D*H);
                const int ax[6]={ix-1,ix+1,ix,ix,ix,ix},az[6]={iz,iz,iz-1,iz+1,iz,iz},ay[6]={iy,iy,iy,iy,iy-1,iy+1};
                for(int k=0;k<6;++k) if(ax[k]>=0&&ax[k]<W&&az[k]>=0&&az[k]<D&&ay[k]>=0&&ay[k]<H) {
                    int n=index(ax[k],az[k],ay[k]);
                    if(isTerrainSolid(voxels[n])&&!member[n]){island.airGap=distance[id];break;}
                    if(!isTerrainSolid(voxels[n])&&distance[n]<0){distance[n]=static_cast<std::int16_t>(distance[id]+1);air.push(n);}
                }
            }
            island.minX+=(cx-1)*16;island.maxX+=(cx-1)*16;island.minZ+=(cz-1)*16;island.maxZ+=(cz-1)*16;
            hits.push_back(island);
        }
    }
    return hits;
}
// Build 3x3 chunks and reject any connected component touching the search boundary.
// Thus cliffs / overhangs connected to outside terrain are NOT misreported as islands.
std::vector<Island> findDetached(const Generator& g,const Terrain& terrain,int cx,int cz,int minBlocks) {
    constexpr int W=48,D=48,H=128;
    constexpr int TOTAL=W*D*H;
    auto index=[=](int x,int z,int y) { return (x*D+z)*H+y; };
    std::vector<std::uint8_t> voxels(TOTAL,0);
    for(int dx=-1;dx<=1;++dx) for(int dz=-1;dz<=1;++dz) {
        auto b=generateFullChunk(g,terrain,g.seed,cx+dx,cz+dz);
        for(int x=0;x<CHUNK;++x) for(int z=0;z<CHUNK;++z)
            for(int y=0;y<HEIGHT;++y)
                voxels[index((dx+1)*16+x,(dz+1)*16+z,y)]=b[(x*16+z)*128+y];
    }
    return analyzeWindow(voxels,cx,cz,minBlocks);
}

// Adaptive detector ---------------------------------------------------------
// Chunks are fetched only when a component actually crosses a chunk edge.
// A zero limit means unlimited; finite limits never turn an unresolved result
// into a false positive.
struct ExpansionLimits {
    std::uint64_t maxChunksPerComponent=4096;
    std::uint64_t maxBlocksPerComponent=0;
    std::uint64_t maxAirNodes=4000000;
};
enum class Resolution { Detached, Grounded, Indeterminate };
struct ComponentResult { Resolution resolution=Resolution::Indeterminate; Island island{}; };

struct ChunkPos {
    int x=0,z=0;
    bool operator==(const ChunkPos& o) const { return x==o.x&&z==o.z; }
    bool operator<(const ChunkPos& o) const { return x<o.x||(x==o.x&&z<o.z); }
};
struct ChunkPosHash {
    std::size_t operator()(const ChunkPos& p) const {
        std::uint64_t a=static_cast<std::uint32_t>(p.x),b=static_cast<std::uint32_t>(p.z);
        std::uint64_t v=(a<<32)|b; v^=v>>33;v*=0xff51afd7ed558ccdULL;v^=v>>33;
        return static_cast<std::size_t>(v);
    }
};
struct BlockPos {
    int x=0,y=0,z=0;
    bool operator==(const BlockPos& o) const { return x==o.x&&y==o.y&&z==o.z; }
};
struct BlockPosHash {
    std::size_t operator()(const BlockPos& p) const {
        std::uint64_t h=1469598103934665603ULL;
        auto mix=[&](std::uint32_t v){h^=v;h*=1099511628211ULL;};
        mix(static_cast<std::uint32_t>(p.x));mix(static_cast<std::uint32_t>(p.z));mix(static_cast<std::uint32_t>(p.y));
        return static_cast<std::size_t>(h);
    }
};
inline int floorDiv16(int v) { return v>=0?v/16:-static_cast<int>((static_cast<std::int64_t>(-v)+15)/16); }
inline int floorMod16(int v) { int q=floorDiv16(v);return v-q*16; }

class AdaptiveDetector {
public:
    using Loader=std::function<ChunkBlocks(int,int)>;
    struct Stats { std::uint64_t generatedChunks=0,resolvedComponents=0,groundedComponents=0,indeterminateComponents=0; };
private:
    Loader loader;
    ExpansionLimits limits;
    bool capturePreview_=false;
    using BlockMask=std::array<std::uint64_t,(CHUNK*CHUNK*HEIGHT)/64>;
    struct CachedChunk {
        ChunkBlocks blocks{};
        BlockMask grounded{},detached{},rejected{},indeterminate{},componentVisit{},componentMember{};
    };
    std::unordered_map<ChunkPos,CachedChunk,ChunkPosHash> chunks;
    std::set<std::tuple<int,int,int>> emitted;
    Stats stats_{};

    static int localIndex(const BlockPos& p) { return (floorMod16(p.x)*16+floorMod16(p.z))*HEIGHT+p.y; }
    bool testMask(const BlockPos& p,const BlockMask CachedChunk::* mask) const {
        const auto it=chunks.find({floorDiv16(p.x),floorDiv16(p.z)});if(it==chunks.end())return false;
        const int i=localIndex(p);return (((it->second).*mask)[static_cast<std::size_t>(i)>>6]>>(i&63))&1ULL;
    }
    void setMask(const BlockPos& p,BlockMask CachedChunk::* mask) {
        auto it=chunks.find({floorDiv16(p.x),floorDiv16(p.z)});if(it==chunks.end())return;
        const int i=localIndex(p);(it->second.*mask)[static_cast<std::size_t>(i)>>6]|=1ULL<<(i&63);
    }
    bool hasState(const BlockPos& p,int state) const {
        const BlockMask CachedChunk::* masks[]={&CachedChunk::detached,&CachedChunk::rejected,&CachedChunk::indeterminate};
        return testMask(p,masks[state]);
    }
    void setState(const BlockPos& p,int state) {
        BlockMask CachedChunk::* masks[]={&CachedChunk::detached,&CachedChunk::rejected,&CachedChunk::indeterminate};setMask(p,masks[state]);
    }
    bool componentVisited(const BlockPos& p) const { return testMask(p,&CachedChunk::componentVisit); }
    bool componentMember(const BlockPos& p) const { return testMask(p,&CachedChunk::componentMember); }
    void markComponentVisit(const BlockPos& p,bool solid) {
        setMask(p,&CachedChunk::componentVisit);if(solid)setMask(p,&CachedChunk::componentMember);
    }
    void clearComponentScratch(const std::unordered_set<ChunkPos,ChunkPosHash>& touched) {
        for(const auto& cp:touched){auto it=chunks.find(cp);if(it!=chunks.end()){it->second.componentVisit.fill(0);it->second.componentMember.fill(0);}}
    }
    struct ComponentScratchScope {
        AdaptiveDetector& owner;const std::unordered_set<ChunkPos,ChunkPosHash>& touched;
        ~ComponentScratchScope(){owner.clearComponentScratch(touched);}
    };
    void markState(const std::vector<BlockPos>& points,int state) { for(const auto& p:points)setState(p,state); }

    static void buildLocalGrounded(CachedChunk& c) {
#ifndef R125_REFERENCE_BUILD
        ProfileTimer timer(ProfileStage::LocalGroundMask);
        auto marked=[&](int i){return (c.grounded[static_cast<std::size_t>(i)>>6]>>(i&63))&1ULL;};
        auto mark=[&](int i){c.grounded[static_cast<std::size_t>(i)>>6]|=1ULL<<(i&63);};
        // A chunk contains exactly 32,768 blocks, so a fixed stack is a hard
        // upper bound. This also avoids MinGW's concurrent thread-local vector
        // destructor path, which caused reproducible heap-corruption exits at
        // high software-thread counts.
        std::array<int,CHUNK*CHUNK*HEIGHT> stack{};std::size_t stackSize=0;
        for(int x=0;x<16;++x)for(int z=0;z<16;++z){int i=(x*16+z)*128;if(isTerrainSolid(c.blocks[i])){mark(i);stack[stackSize++]=i;}}
        while(stackSize){int i=stack[--stackSize];int y=i%128,z=(i/128)%16,x=i/(16*128);
            const int nx[6]={x-1,x+1,x,x,x,x},nz[6]={z,z,z-1,z+1,z,z},ny[6]={y,y,y,y,y-1,y+1};
            for(int k=0;k<6;++k)if(nx[k]>=0&&nx[k]<16&&nz[k]>=0&&nz[k]<16&&ny[k]>=0&&ny[k]<128){int n=(nx[k]*16+nz[k])*128+ny[k];if(!marked(n)&&isTerrainSolid(c.blocks[n])){mark(n);stack[stackSize++]=n;}}
        }
#else
        (void)c;
#endif
    }
    const CachedChunk* getChunk(int cx,int cz,std::unordered_set<ChunkPos,ChunkPosHash>& touched,bool& limited) {
        const auto profileStart=std::chrono::steady_clock::now();
        ChunkPos cp{cx,cz};
        if(touched.insert(cp).second&&limits.maxChunksPerComponent&&touched.size()>limits.maxChunksPerComponent) {
            if(activeProfile)activeProfile->ns[static_cast<std::size_t>(ProfileStage::ChunkCache)]+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-profileStart).count());
            limited=true;return nullptr;
        }
        auto it=chunks.find(cp);
        if(it==chunks.end()) {
            if(activeProfile){++activeProfile->cacheMisses;activeProfile->ns[static_cast<std::size_t>(ProfileStage::ChunkCache)]+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-profileStart).count());}
            CachedChunk generated;generated.blocks=loader(cx,cz);buildLocalGrounded(generated);
            const auto insertStart=std::chrono::steady_clock::now();it=chunks.emplace(cp,std::move(generated)).first;++stats_.generatedChunks;
            if(activeProfile)activeProfile->ns[static_cast<std::size_t>(ProfileStage::ChunkCache)]+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-insertStart).count());
        } else if(activeProfile) {
            ++activeProfile->cacheHits;activeProfile->ns[static_cast<std::size_t>(ProfileStage::ChunkCache)]+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-profileStart).count());
        }
        return &it->second;
    }
    bool solidAt(const BlockPos& p,std::unordered_set<ChunkPos,ChunkPosHash>& touched,bool& limited) {
        if(p.y<0) return true;
        if(p.y>=HEIGHT) return false;
        const auto* c=getChunk(floorDiv16(p.x),floorDiv16(p.z),touched,limited);
        if(!c) return false;
        return isTerrainSolid(c->blocks[(floorMod16(p.x)*16+floorMod16(p.z))*128+p.y]);
    }
    bool locallyGrounded(const BlockPos& p,std::unordered_set<ChunkPos,ChunkPosHash>& touched,bool& limited) {
#ifdef R125_REFERENCE_BUILD
        (void)p;(void)touched;(void)limited;return false;
#else
        if(p.y<0)return true;
        if(p.y>=HEIGHT)return false;
        const auto* c=getChunk(floorDiv16(p.x),floorDiv16(p.z),touched,limited);if(!c)return false;
        const int i=(floorMod16(p.x)*16+floorMod16(p.z))*128+p.y;
        return ((c->grounded[static_cast<std::size_t>(i)>>6]>>(i&63))&1ULL)!=0;
#endif
    }

    // Determine whether another solid component reached by the air-distance
    // search is attached to y=0. It has an independent visitation budget but
    // shares the generated-chunk cache.
    Resolution groundProbe(BlockPos start,std::uint64_t& blockBudget,
                           std::unordered_set<ChunkPos,ChunkPosHash>& touched) {
        std::vector<BlockPos> stack{start};std::unordered_set<BlockPos,BlockPosHash> seen;seen.insert(start);
        bool limited=false;
#ifdef R125_REFERENCE_BUILD
        std::size_t referenceHead=0;
#endif
        while(
#ifdef R125_REFERENCE_BUILD
              referenceHead<stack.size()
#else
              !stack.empty()
#endif
        ) {
#ifdef R125_REFERENCE_BUILD
            BlockPos p=stack[referenceHead++];
#else
            BlockPos p=stack.back();stack.pop_back();
#endif
            if(locallyGrounded(p,touched,limited))return Resolution::Grounded;
            if(limited)return Resolution::Indeterminate;
            if(p.y==0) return Resolution::Grounded;
            if(limits.maxBlocksPerComponent&&++blockBudget>limits.maxBlocksPerComponent) return Resolution::Indeterminate;
            const BlockPos n[6]={{p.x,p.y+1,p.z},{p.x-1,p.y,p.z},{p.x+1,p.y,p.z},{p.x,p.y,p.z-1},{p.x,p.y,p.z+1},{p.x,p.y-1,p.z}};
            for(auto v:n) if(v.y>=0&&v.y<HEIGHT&&seen.insert(v).second) {
                if(solidAt(v,touched,limited)) stack.push_back(v);
                if(limited) return Resolution::Indeterminate;
            }
        }
        return Resolution::Detached;
    }

    int separationToGround(const std::vector<BlockPos>& component,bool& indeterminate,
                           std::unordered_set<ChunkPos,ChunkPosHash>& touched) {
        struct AirNode { BlockPos p;int d; };
        std::queue<AirNode> q;
        std::unordered_set<BlockPos,BlockPosHash> probed;
        bool limited=false;std::uint64_t probeBudget=0;std::size_t airNodes=0;
        // componentVisit is no longer needed after the solid flood. Reuse its
        // per-chunk bitset for air BFS and keep componentMember intact.
        for(const auto& cp:touched){auto it=chunks.find(cp);if(it!=chunks.end())it->second.componentVisit.fill(0);}
        auto enqueueAir=[&](BlockPos p,int distance){
            if(testMask(p,&CachedChunk::componentVisit))return false;
            setMask(p,&CachedChunk::componentVisit);q.push({p,distance});++airNodes;return true;
        };
        for(const auto& p:component) {
            const BlockPos n[6]={{p.x-1,p.y,p.z},{p.x+1,p.y,p.z},{p.x,p.y,p.z-1},{p.x,p.y,p.z+1},{p.x,p.y-1,p.z},{p.x,p.y+1,p.z}};
            for(auto v:n) if(v.y>=0&&v.y<HEIGHT&&!componentMember(v)&&!solidAt(v,touched,limited))enqueueAir(v,1);
            if(limited){indeterminate=true;return -1;}
        }
        while(!q.empty()) {
            auto cur=q.front();q.pop();
            if(limits.maxAirNodes&&airNodes>limits.maxAirNodes){indeterminate=true;return -1;}
            const BlockPos n[6]={{cur.p.x-1,cur.p.y,cur.p.z},{cur.p.x+1,cur.p.y,cur.p.z},{cur.p.x,cur.p.y,cur.p.z-1},{cur.p.x,cur.p.y,cur.p.z+1},{cur.p.x,cur.p.y-1,cur.p.z},{cur.p.x,cur.p.y+1,cur.p.z}};
            for(auto v:n) {
                if(v.y<0) return cur.d;
                if(v.y>=HEIGHT) continue;
                if(componentMember(v)) continue;
                if(solidAt(v,touched,limited)) {
                    if(limited){indeterminate=true;return -1;}
                    if(probed.insert(v).second) {
                        auto r=groundProbe(v,probeBudget,touched);
                        if(r==Resolution::Grounded) return cur.d;
                        if(r==Resolution::Indeterminate){indeterminate=true;return -1;}
                    }
                } else enqueueAir(v,cur.d+1);
                if(limited){indeterminate=true;return -1;}
            }
        }
        indeterminate=true;return -1;
    }
public:
    AdaptiveDetector(Loader source,ExpansionLimits lim={},bool capturePreview=false) : loader(std::move(source)),limits(lim),capturePreview_(capturePreview) {}
    const Stats& stats() const { return stats_; }
    std::size_t cachedChunks() const { return chunks.size(); }

    ComponentResult resolve(BlockPos start,bool measureSeparation=true,std::uint64_t minBlocks=1) {
        ProfileTimer profileTimer(ProfileStage::Components);
        if(activeProfile)++activeProfile->componentStarts;
        if(hasState(start,0)) return {Resolution::Detached,{}};
        if(hasState(start,1)) return {Resolution::Grounded,{}};
        if(hasState(start,2)) return {Resolution::Indeterminate,{}};
        std::vector<BlockPos> q;std::vector<BlockPos> pending{start};
        std::unordered_set<ChunkPos,ChunkPosHash> touched,occupied;
        std::unordered_set<std::uint64_t> columns;
        bool limited=false;
        if(!solidAt(start,touched,limited)) return {Resolution::Grounded,{}};
        // Most candidates are ordinary terrain surfaces. A continuous solid
        // column to bedrock proves grounding without flooding the landmass.
        bool solidColumn=true;
        for(int y=start.y-1;y>=0;--y)if(!solidAt({start.x,y,start.z},touched,limited)){solidColumn=false;break;}
        if(limited){setState(start,2);++stats_.indeterminateComponents;return {Resolution::Indeterminate,{}};}
        if(solidColumn){setState(start,1);++stats_.groundedComponents;return {Resolution::Grounded,{}};}
        ComponentScratchScope scratch{*this,touched};markComponentVisit(start,true);
        Island out{};out.minX=out.maxX=start.x;out.minY=out.maxY=start.y;out.minZ=out.maxZ=start.z;
        out.canonicalX=start.x;out.canonicalY=start.y;out.canonicalZ=start.z;
        out.teleportX=start.x;out.teleportY=start.y+1;out.teleportZ=start.z;
#ifdef R125_REFERENCE_BUILD
        std::size_t referenceHead=0;
#endif
        while(
#ifdef R125_REFERENCE_BUILD
              referenceHead<pending.size()
#else
              !pending.empty()
#endif
        ) {
#ifdef R125_REFERENCE_BUILD
            BlockPos p=pending[referenceHead++];
#else
            BlockPos p=pending.back();pending.pop_back();
#endif
            q.push_back(p);
            if(locallyGrounded(p,touched,limited)){markState(q,1);markState(pending,1);++stats_.groundedComponents;return {Resolution::Grounded,{}};}
            if(p.y==0) { markState(q,1);markState(pending,1);++stats_.groundedComponents;return {Resolution::Grounded,{}}; }
            if(limits.maxBlocksPerComponent&&q.size()>limits.maxBlocksPerComponent) {
                markState(q,2);markState(pending,2);++stats_.indeterminateComponents;return {Resolution::Indeterminate,{}};
            }
            ++out.blocks;out.minX=std::min(out.minX,p.x);out.maxX=std::max(out.maxX,p.x);
            out.minY=std::min(out.minY,p.y);out.maxY=std::max(out.maxY,p.y);
            out.minZ=std::min(out.minZ,p.z);out.maxZ=std::max(out.maxZ,p.z);
            if(std::tie(p.x,p.y,p.z)<std::tie(out.canonicalX,out.canonicalY,out.canonicalZ))
                {out.canonicalX=p.x;out.canonicalY=p.y;out.canonicalZ=p.z;}
#ifdef R125_REFERENCE_BUILD
            if(p.y>=out.teleportY-1){out.teleportX=p.x;out.teleportY=p.y+1;out.teleportZ=p.z;}
#else
            if(p.y+1>out.teleportY||(p.y+1==out.teleportY&&std::tie(p.x,p.z)<std::tie(out.teleportX,out.teleportZ)))
                {out.teleportX=p.x;out.teleportY=p.y+1;out.teleportZ=p.z;}
#endif
            occupied.insert({floorDiv16(p.x),floorDiv16(p.z)});
            columns.insert((static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x))<<32)|static_cast<std::uint32_t>(p.z));
            const BlockPos n[6]={{p.x,p.y+1,p.z},{p.x-1,p.y,p.z},{p.x+1,p.y,p.z},{p.x,p.y,p.z-1},{p.x,p.y,p.z+1},{p.x,p.y-1,p.z}};
            for(auto v:n) if(v.y>=0&&v.y<HEIGHT&&!componentVisited(v)) {
                const bool solid=solidAt(v,touched,limited);markComponentVisit(v,solid);
                if(solid)pending.push_back(v);
                if(limited){markState(q,2);markState(pending,2);++stats_.indeterminateComponents;return {Resolution::Indeterminate,{}};}
            }
        }
        out.horizontalFootprint=columns.size();out.chunksOccupied=static_cast<int>(occupied.size());
        if(capturePreview_&&out.blocks>=minBlocks){
            std::unordered_map<std::uint64_t,int> tops;tops.reserve(columns.size());
            for(const auto& p:q){const auto key=(static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x))<<32)|static_cast<std::uint32_t>(p.z);auto [it,inserted]=tops.emplace(key,p.y);if(!inserted&&p.y>it->second)it->second=p.y;}
            out.previewColumns.reserve(tops.size());for(const auto& [key,y]:tops)out.previewColumns.emplace_back(static_cast<std::int32_t>(key>>32),static_cast<std::int32_t>(key),y);
            std::sort(out.previewColumns.begin(),out.previewColumns.end());
        }
        bool gapUnknown=false;
        if(measureSeparation) out.airGap=separationToGround(q,gapUnknown,touched);
        if(gapUnknown){markState(q,2);++stats_.indeterminateComponents;return {Resolution::Indeterminate,{}};}
        markState(q,0);++stats_.resolvedComponents;
        return {Resolution::Detached,out};
    }

    std::vector<Island> scanChunk(int cx,int cz,std::uint64_t minBlocks) {
        std::vector<Island> result;std::unordered_set<ChunkPos,ChunkPosHash> touched;bool limited=false;
        const CachedChunk* cached=getChunk(cx,cz,touched,limited);if(!cached)return result;const ChunkBlocks* c=&cached->blocks;
        for(int x=0;x<16;++x)for(int z=0;z<16;++z) {
            int groundedThrough=-1;
#ifndef R125_REFERENCE_BUILD
            while(groundedThrough+1<HEIGHT&&isTerrainSolid((*c)[(x*16+z)*128+groundedThrough+1]))++groundedThrough;
#endif
            for(int y=std::max(1,groundedThrough+1);y<HEIGHT;++y) {
            const int localIndex=(x*16+z)*128+y;
            if(!isTerrainSolid((*c)[localIndex]))continue;
#ifndef R125_REFERENCE_BUILD
            if(((cached->grounded[static_cast<std::size_t>(localIndex)>>6]>>(localIndex&63))&1ULL)!=0)continue;
#endif
            // Every finite detached component has at least one exposed block;
            // do not start redundant floods from fully enclosed interiors.
            bool exposed=y==HEIGHT-1||!isTerrainSolid((*c)[(x*16+z)*128+y+1])||!isTerrainSolid((*c)[(x*16+z)*128+y-1]);
            if(!exposed&&x>0)exposed=!isTerrainSolid((*c)[((x-1)*16+z)*128+y]);
            if(!exposed&&x<15)exposed=!isTerrainSolid((*c)[((x+1)*16+z)*128+y]);
            if(!exposed&&z>0)exposed=!isTerrainSolid((*c)[(x*16+z-1)*128+y]);
            if(!exposed&&z<15)exposed=!isTerrainSolid((*c)[(x*16+z+1)*128+y]);
            if(!exposed&&x>0&&x<15&&z>0&&z<15)continue;
            BlockPos p{cx*16+x,y,cz*16+z};
            if(hasState(p,0)||hasState(p,1)||hasState(p,2))continue;
            auto resolved=resolve(p,true,minBlocks);
            if(resolved.resolution!=Resolution::Detached||resolved.island.blocks<minBlocks)continue;
            const auto key=std::make_tuple(resolved.island.canonicalX,resolved.island.canonicalY,resolved.island.canonicalZ);
            if(emitted.insert(key).second)result.push_back(resolved.island);
            }
        }
        return result;
    }
};
} // namespace r125

#ifndef R125_NO_MAIN
namespace {
struct RankedIsland { std::uint64_t seed=0; r125::Island island{}; };
struct TrainingSample {
    std::uint64_t seed=0,maxBlocks=0,islands=0,generatedChunks=0,samplingWeight=1;
    r125::BiomeFeatures biome{};
    std::uint64_t densitySamples=0,positiveDensity=0,positiveAbove64=0,positiveAbove80=0,positiveHighColumns=0;
    std::uint32_t densityChunksAbove80=0,maxPositiveLatticeY=0;
    double maxDensity=0.0,meanDensityAbove64=0.0;
};
struct BiomeTreeModel {
    struct Node { int feature=-1,left=-1,right=-1;double threshold=0.0,probability=0.0; };
    std::vector<Node> nodes;double acceptProbability=0.0;
    bool accepts(const r125::BiomeFeatures& b) const {
        const double f[]={static_cast<double>(b.ehCells),static_cast<double>(b.ehChunks),static_cast<double>(b.maxCellComponent),
            static_cast<double>(b.maxChunkComponent),static_cast<double>(b.spanX),static_cast<double>(b.spanZ),static_cast<double>(b.boundaryEdges),
            static_cast<double>(b.neighborOcean),static_cast<double>(b.neighborPlains),static_cast<double>(b.neighborDesert),
            static_cast<double>(b.neighborForest),static_cast<double>(b.neighborTaiga),static_cast<double>(b.neighborRiver),
            static_cast<double>(b.neighborEdge),static_cast<double>(b.neighborOther)};
        int i=0;for(std::size_t steps=0;steps<=nodes.size();++steps){
            if(i<0||static_cast<std::size_t>(i)>=nodes.size())throw std::runtime_error("invalid smart-model child index");
            const auto& n=nodes[static_cast<std::size_t>(i)];if(n.feature<0)return n.probability>=acceptProbability;
            if(n.feature>=static_cast<int>(std::size(f)))throw std::runtime_error("invalid smart-model feature index");
            i=f[n.feature]<=n.threshold?n.left:n.right;
        }throw std::runtime_error("cycle in smart model");
    }
};
BiomeTreeModel readBiomeTree(const std::string& path) {
    std::ifstream f(path);if(!f)throw std::runtime_error("cannot read smart model: "+path);
    std::string line,magic;BiomeTreeModel model;if(!std::getline(f,line))throw std::runtime_error("empty smart model");
    std::replace(line.begin(),line.end(),',',' ');std::istringstream header(line);if(!(header>>magic>>model.acceptProbability)||magic!="r125_biome_tree_v1")throw std::runtime_error("unsupported smart model format");
    while(std::getline(f,line)){if(line.empty()||line[0]=='#')continue;std::replace(line.begin(),line.end(),',',' ');std::istringstream row(line);BiomeTreeModel::Node n;if(!(row>>n.feature>>n.threshold>>n.left>>n.right>>n.probability))throw std::runtime_error("invalid smart model row");model.nodes.push_back(n);}
    if(model.nodes.empty())throw std::runtime_error("smart model has no nodes");
    return model;
}
bool better(const RankedIsland& a,const RankedIsland& b) {
    if(a.island.blocks!=b.island.blocks)return a.island.blocks>b.island.blocks;
    if(a.island.airGap!=b.island.airGap)return a.island.airGap>b.island.airGap;
    if(a.seed!=b.seed)return a.seed<b.seed;
    return std::tie(a.island.canonicalX,a.island.canonicalY,a.island.canonicalZ)<
           std::tie(b.island.canonicalX,b.island.canonicalY,b.island.canonicalZ);
}
void writeCsv(const std::string& path,const std::vector<RankedIsland>& rows) {
    const std::string tmp=path+".tmp";
    std::ofstream f(tmp,std::ios::trunc);
    if(!f)throw std::runtime_error("cannot write CSV: "+tmp);
    f<<"rank,seed,total_blocks,min_x,min_y,min_z,max_x,max_y,max_z,horizontal_footprint,vertical_thickness,min_ground_separation,tp_x,tp_y,tp_z,chunks_occupied,component_x,component_y,component_z\n";
    for(std::size_t i=0;i<rows.size();++i){const auto& r=rows[i];const auto& a=r.island;
        f<<i+1<<','<<static_cast<std::int64_t>(r.seed)<<','<<a.blocks<<','<<a.minX<<','<<a.minY<<','<<a.minZ<<','
         <<a.maxX<<','<<a.maxY<<','<<a.maxZ<<','<<a.horizontalFootprint<<','<<(a.maxY-a.minY+1)<<','<<a.airGap<<','
         <<a.teleportX<<','<<a.teleportY<<','<<a.teleportZ<<','<<a.chunksOccupied<<','
         <<a.canonicalX<<','<<a.canonicalY<<','<<a.canonicalZ<<'\n';}
    f.close();
    std::error_code ec;std::filesystem::remove(path,ec);ec.clear();std::filesystem::rename(tmp,path,ec);
    if(ec)throw std::runtime_error("cannot replace CSV: "+ec.message());
    for(const auto& r:rows)if(!r.island.previewColumns.empty()){
        const auto previewPath=path+".preview."+std::to_string(static_cast<std::int64_t>(r.seed))+"."+std::to_string(r.island.canonicalX)+"."+std::to_string(r.island.canonicalY)+"."+std::to_string(r.island.canonicalZ)+".csv";
        std::ofstream preview(previewPath,std::ios::trunc);if(!preview)throw std::runtime_error("cannot write island height map: "+previewPath);
        preview<<"x,z,top_y\n";for(const auto& [x,z,y]:r.island.previewColumns)preview<<x<<','<<z<<','<<y<<'\n';
    }
}
std::vector<RankedIsland> readCsv(const std::string& path) {
    std::vector<RankedIsland> out;std::ifstream f(path);std::string line;std::getline(f,line);
    while(std::getline(f,line)){std::replace(line.begin(),line.end(),',',' ');std::istringstream s(line);std::uint64_t rank;std::int64_t signedSeed;RankedIsland r;
        int thickness;
        if(s>>rank>>signedSeed>>r.island.blocks>>r.island.minX>>r.island.minY>>r.island.minZ
            >>r.island.maxX>>r.island.maxY>>r.island.maxZ>>r.island.horizontalFootprint>>thickness>>r.island.airGap
            >>r.island.teleportX>>r.island.teleportY>>r.island.teleportZ>>r.island.chunksOccupied
            >>r.island.canonicalX>>r.island.canonicalY>>r.island.canonicalZ){r.seed=static_cast<std::uint64_t>(signedSeed);out.push_back(r);}
    }return out;
}
void writeSamples(const std::string& path,std::vector<TrainingSample> rows) {
    std::sort(rows.begin(),rows.end(),[](const auto& a,const auto& b){return a.seed<b.seed;});
    std::ofstream f(path,std::ios::trunc);if(!f)throw std::runtime_error("cannot write samples: "+path);
    f<<"seed,max_island_blocks,category,island_count,sampling_weight,eh_cells,eh_chunks,max_eh_cell_component,max_eh_chunk_component,eh_span_x,eh_span_z,boundary_edges,neighbor_ocean,neighbor_plains,neighbor_desert,neighbor_forest,neighbor_taiga,neighbor_river,neighbor_edge,neighbor_other,density_samples,positive_density,positive_above_64,positive_above_80,positive_high_columns,density_chunks_above_80,max_positive_lattice_y,max_density,mean_density_above_64,generated_chunks\n";
    for(const auto& r:rows){const auto& b=r.biome;const char* category=r.maxBlocks>=20000?"20000+":r.maxBlocks>=5000?"5000-19999":r.maxBlocks>=1000?"1000-4999":r.maxBlocks>=20?"20-999":"none";
        f<<static_cast<std::int64_t>(r.seed)<<','<<r.maxBlocks<<','<<category<<','<<r.islands<<','<<r.samplingWeight<<','<<b.ehCells<<','<<b.ehChunks<<','<<b.maxCellComponent<<','<<b.maxChunkComponent<<','<<b.spanX<<','<<b.spanZ<<','<<b.boundaryEdges<<','<<b.neighborOcean<<','<<b.neighborPlains<<','<<b.neighborDesert<<','<<b.neighborForest<<','<<b.neighborTaiga<<','<<b.neighborRiver<<','<<b.neighborEdge<<','<<b.neighborOther<<','<<r.densitySamples<<','<<r.positiveDensity<<','<<r.positiveAbove64<<','<<r.positiveAbove80<<','<<r.positiveHighColumns<<','<<r.densityChunksAbove80<<','<<r.maxPositiveLatticeY<<','<<std::setprecision(17)<<r.maxDensity<<','<<r.meanDensityAbove64<<','<<r.generatedChunks<<'\n';
    }
}
struct Options {
    std::uint64_t first=0,count=0;int radius=0;std::uint64_t minBlocks=50;
    unsigned threads=std::max(1u,std::thread::hardware_concurrency());std::size_t topN=100;
    std::string csv="islands.csv",collectPath,filter="exact",smartModelPath,recordSeedList;std::uint64_t checkpointEvery=100;bool resume=false,profile=false,quiet=false,collectDensity=false,densityCellClassification=true,gpuDensity=false,gpuVerify=false,recordHunt=false,recordScoutOnly=false,recordCoarseTopology=false,recordScoutRescue=false,exportHeightmaps=false;std::size_t gpuBatch=256,scoutSeeds=2048;std::uint32_t scoutMinHigh=16,scoutRescueMin=12,topologyMinComponent=5,topologyRescueScout=64;
    r125::SmartFilterConfig smart{};
    std::uint64_t smartMinPositiveAbove80=0;std::uint32_t smartMinDensityChunksAbove80=0;
    std::uint64_t collectNegativeRate=1;
    r125::ExpansionLimits limits{};
};
void usage(){std::cerr<<"Usage: r125_island_finder FIRST_SEED SEED_COUNT CHUNK_RADIUS [MIN_BLOCKS] [options]\n"
 <<"Options: --threads N --top N --csv PATH --max-expansion-chunks N\n"
 <<"         --max-component-blocks N --max-air-nodes N --checkpoint-every N --resume --profile --quiet\n"
 <<"         --filter exact|smart --collect PATH [--collect-density] [--collect-negative-rate N]\n"
 <<"         --smart-min-cells N --smart-min-chunks N\n"
 <<"         --smart-min-component N --smart-min-span N [--smart-model PATH]\n"
 <<"         --smart-min-positive-above-80 N --smart-min-density-chunks-above-80 N\n"
         <<"         --record-hunt [--scout-seeds N] [--scout-min-high N] [--record-seed-list PATH]\n"
         <<"         [--record-scout-rescue [--scout-rescue-min N]] (empirical, reject-only)\n"
         <<"         [--record-coarse-topology [--topology-min-component N] [--topology-rescue-scout N]] (empirical)\n"
 <<"         --record-scout-only (filter audit; non-exhaustive)\n"
 <<"         --density-cells classified|scalar [--gpu-density] [--gpu-batch N] [--gpu-verify]\n"
 <<"         --export-heightmaps (optional actual verified island column data)\n"
 <<"A safety limit of 0 is unlimited. Example:\n"
 <<"  r125_island_finder 0 100000 8 50 --threads 16 --top 100 --csv top100.csv --resume\n";}
bool parseOptions(int argc,char** argv,Options& o){
    if(argc<4)return false;
    try{o.first=static_cast<std::uint64_t>(std::stoll(argv[1]));o.count=std::stoull(argv[2]);o.radius=std::stoi(argv[3]);
        int i=4;if(i<argc&&argv[i][0]!='-')o.minBlocks=std::stoull(argv[i++]);
        auto value=[&](const std::string& name)->std::string{if(++i>=argc)throw std::runtime_error("missing value for "+name);return argv[i];};
        for(;i<argc;++i){std::string a=argv[i];
            if(a=="--threads")o.threads=static_cast<unsigned>(std::stoul(value(a)));
            else if(a=="--top")o.topN=std::stoull(value(a));
            else if(a=="--csv")o.csv=value(a);
            else if(a=="--max-expansion-chunks")o.limits.maxChunksPerComponent=std::stoull(value(a));
            else if(a=="--max-component-blocks")o.limits.maxBlocksPerComponent=std::stoull(value(a));
            else if(a=="--max-air-nodes")o.limits.maxAirNodes=std::stoull(value(a));
            else if(a=="--checkpoint-every")o.checkpointEvery=std::stoull(value(a));
            else if(a=="--resume")o.resume=true;
            else if(a=="--profile")o.profile=true;
            else if(a=="--quiet")o.quiet=true;
            else if(a=="--filter")o.filter=value(a);
            else if(a=="--collect")o.collectPath=value(a);
            else if(a=="--collect-density")o.collectDensity=true;
            else if(a=="--collect-negative-rate")o.collectNegativeRate=std::stoull(value(a));
            else if(a=="--smart-min-cells")o.smart.minCells=static_cast<std::uint32_t>(std::stoul(value(a)));
            else if(a=="--smart-min-chunks")o.smart.minChunks=static_cast<std::uint32_t>(std::stoul(value(a)));
            else if(a=="--smart-min-component")o.smart.minCellComponent=static_cast<std::uint32_t>(std::stoul(value(a)));
            else if(a=="--smart-min-span")o.smart.minSpan=static_cast<std::uint32_t>(std::stoul(value(a)));
            else if(a=="--smart-model")o.smartModelPath=value(a);
            else if(a=="--smart-min-positive-above-80")o.smartMinPositiveAbove80=std::stoull(value(a));
            else if(a=="--smart-min-density-chunks-above-80")o.smartMinDensityChunksAbove80=static_cast<std::uint32_t>(std::stoul(value(a)));
            else if(a=="--gpu-density")o.gpuDensity=true;
            else if(a=="--record-hunt"){o.recordHunt=true;o.gpuDensity=true;}
            else if(a=="--record-coarse-topology")o.recordCoarseTopology=true;
            else if(a=="--record-scout-rescue")o.recordScoutRescue=true;
            else if(a=="--scout-rescue-min")o.scoutRescueMin=static_cast<std::uint32_t>(std::stoul(value(a)));
            else if(a=="--topology-min-component")o.topologyMinComponent=static_cast<std::uint32_t>(std::stoul(value(a)));
            else if(a=="--topology-rescue-scout")o.topologyRescueScout=static_cast<std::uint32_t>(std::stoul(value(a)));
            else if(a=="--scout-seeds")o.scoutSeeds=std::stoull(value(a));
            else if(a=="--scout-min-high")o.scoutMinHigh=static_cast<std::uint32_t>(std::stoul(value(a)));
            else if(a=="--record-scout-only")o.recordScoutOnly=true;
            else if(a=="--record-seed-list")o.recordSeedList=value(a);
            else if(a=="--gpu-batch")o.gpuBatch=std::stoull(value(a));
            else if(a=="--gpu-verify")o.gpuVerify=true;
            else if(a=="--export-heightmaps")o.exportHeightmaps=true;
            else if(a=="--density-cells"){const auto mode=value(a);if(mode=="classified")o.densityCellClassification=true;else if(mode=="scalar")o.densityCellClassification=false;else throw std::runtime_error("--density-cells must be classified or scalar");}
            else throw std::runtime_error("unknown option: "+a);
        }
    }catch(const std::exception& e){std::cerr<<"Argument error: "<<e.what()<<'\n';return false;}
    if(o.filter!="exact"&&o.filter!="smart"){std::cerr<<"Filter must be exact or smart\n";return false;}
    if(!o.collectPath.empty()&&o.filter!="exact"){std::cerr<<"Labeled collection requires --filter exact\n";return false;}
    if(!o.collectPath.empty()&&o.resume){std::cerr<<"Labeled collection does not support --resume\n";return false;}
    if(o.collectDensity&&o.collectPath.empty()){std::cerr<<"--collect-density requires --collect PATH\n";return false;}
    if(!o.collectPath.empty()&&o.collectNegativeRate==0){std::cerr<<"--collect-negative-rate must be at least 1\n";return false;}
    if(!o.smartModelPath.empty()&&o.filter!="smart"){std::cerr<<"--smart-model requires --filter smart\n";return false;}
    if(!o.smartModelPath.empty()&&o.resume){std::cerr<<"--smart-model currently does not support --resume; use a fresh CSV so model changes cannot corrupt a checkpoint\n";return false;}
    if(o.gpuBatch==0){std::cerr<<"--gpu-batch must be at least 1\n";return false;}
    if(o.scoutSeeds==0||o.scoutSeeds>4096){std::cerr<<"--scout-seeds must be in 1..4096\n";return false;}
    if(o.scoutMinHigh==0){std::cerr<<"--scout-min-high must be at least 1\n";return false;}
    if(o.recordHunt&&(o.resume||o.filter!="exact"||!o.collectPath.empty()||o.gpuVerify)){std::cerr<<"--record-hunt requires exact mode and does not support --resume, collection, or --gpu-verify\n";return false;}
    if(o.recordScoutOnly&&!o.recordHunt){std::cerr<<"--record-scout-only requires --record-hunt\n";return false;}
    if(o.recordCoarseTopology&&!o.recordHunt){std::cerr<<"--record-coarse-topology requires --record-hunt\n";return false;}
    if(!o.recordSeedList.empty()&&!o.recordHunt){std::cerr<<"--record-seed-list requires --record-hunt\n";return false;}
    if(o.gpuVerify&&!o.gpuDensity){std::cerr<<"--gpu-verify requires --gpu-density\n";return false;}
#ifdef R125_REFERENCE_BUILD
    if(o.gpuDensity){std::cerr<<"The frozen reference executable does not accept --gpu-density\n";return false;}
#endif
    return o.count>0&&o.radius>=0&&o.radius<=100000&&o.minBlocks>0&&o.threads>0&&o.topN>0;
}
}
int main(int argc,char** argv) {
    Options o;if(!parseOptions(argc,argv,o)){usage();return 1;}
    // Construct the 256 KiB legacy sine table before worker creation. Besides
    // avoiding first-use contention, this works around a MinGW runtime failure
    // observed when many threads raced through the function-local-static guard.
    (void)r125::legacyTrig();
    std::unique_ptr<BiomeTreeModel> smartModel;if(!o.smartModelPath.empty())smartModel=std::make_unique<BiomeTreeModel>(readBiomeTree(o.smartModelPath));
#ifdef _WIN32
    std::unique_ptr<r125::GpuDensityService> gpuDensity;
    if(o.gpuDensity){try{gpuDensity=std::make_unique<r125::GpuDensityService>(o.gpuBatch);}catch(const std::exception& e){std::cerr<<"GPU density initialization failed: "<<e.what()<<'\n';return 2;}}
#else
    if(o.gpuDensity){std::cerr<<"--gpu-density is currently available only on Windows HIP builds\n";return 2;}
#endif
    const auto recordStarted=std::chrono::steady_clock::now();
    std::vector<std::pair<std::uint64_t,std::uint32_t>> recordCandidates;
    std::uint64_t recordScreened=0,recordScoutJobs=0,recordStage1Candidates=0,recordPrimaryCandidates=0,recordRescueEvaluated=0,recordRescueCandidates=0,recordTopologyRejected=0,recordTopologyJobs=0;
    double recordScoutSeconds=0.0;
    std::unordered_set<std::uint64_t> recordStage1Seeds,recordStage2Seeds;
    std::vector<std::uint64_t> listedSeeds;
    std::uint64_t sourceCount=o.count;
    std::deque<std::pair<std::uint64_t,std::uint32_t>> verificationQueue;
    std::mutex verificationQueueMutex;std::condition_variable verificationQueueReady;
    bool scoutFinished=false;std::exception_ptr scoutFailure;
    std::vector<std::pair<std::uint64_t,std::uint32_t>> signalAudit;
    struct TopologyAuditEntry {std::uint64_t seed;std::uint32_t scout,rescue;R125GpuTopologyResult topology;bool passedPrimary,passedScout,passedTopology;};
    std::vector<TopologyAuditEntry> topologyAudit;
    std::array<std::uint64_t,7> auditPass{};
    std::function<void()> scoutProducer;
    if(o.recordHunt){
#ifdef _WIN32
        if(!o.recordSeedList.empty()){
            std::ifstream input(o.recordSeedList);if(!input){std::cerr<<"Cannot read record seed list: "<<o.recordSeedList<<'\n';return 2;}
            std::string line;while(std::getline(input,line)){if(line.empty())continue;try{listedSeeds.push_back(static_cast<std::uint64_t>(std::stoll(line)));}catch(...){std::cerr<<"Invalid seed-list line: "<<line<<'\n';return 2;}}
            std::sort(listedSeeds.begin(),listedSeeds.end());listedSeeds.erase(std::unique(listedSeeds.begin(),listedSeeds.end()),listedSeeds.end());
        }
        sourceCount=o.recordSeedList.empty()?o.count:listedSeeds.size();
        if(sourceCount==0){std::cerr<<"Record scout has no input seeds\n";return 2;}
        if(o.recordScoutOnly){signalAudit.reserve(static_cast<std::size_t>(sourceCount));if(o.recordCoarseTopology)topologyAudit.reserve(static_cast<std::size_t>(sourceCount));}
        scoutProducer=[&](){
            const auto scoutStarted=std::chrono::steady_clock::now();
            std::vector<R125GpuDensityJob> scoutJobs;std::vector<std::uint32_t> highScores(o.scoutSeeds);scoutJobs.reserve(o.scoutSeeds);
            const std::array<std::uint32_t,7> auditThresholds{{32,64,128,256,512,1024,2048}};
            std::cerr<<"RECORD HUNT: empirical GPU-first scout enabled (non-exhaustive); seed-major GPU blocks evaluate the same 3x3 fixed chunk anchors; candidates stream to exact workers as each batch completes."<<(o.recordScoutRescue?" Reject-only complementary low-altitude/interstitial GPU rescue enabled (also non-exhaustive).":"")<<(o.recordCoarseTopology?" GPU coarse 6-connected topology filter enabled (also non-exhaustive).":"")<<'\n';
            for(std::uint64_t base=0;base<sourceCount;base+=o.scoutSeeds){const auto n=static_cast<std::size_t>(std::min<std::uint64_t>(o.scoutSeeds,sourceCount-base));std::fill(highScores.begin(),highScores.begin()+n,0);scoutJobs.clear();
                for(std::size_t local=0;local<n;++local){const std::uint64_t seed=o.recordSeedList.empty()?o.first+base+local:listedSeeds[static_cast<std::size_t>(base)+local];R125GpuDensityJob job{};job.seed=seed;scoutJobs.push_back(job);}
                std::vector<std::uint32_t> scores,rescueScores,rescuedIndices;
                if(o.recordScoutRescue){gpuDensity->scoutFusedBatch(scoutJobs,o.radius,o.scoutMinHigh,o.scoutRescueMin,scores,rescueScores,rescuedIndices);recordRescueCandidates+=rescuedIndices.size();}
                else scores=gpuDensity->scoutBatch(scoutJobs,o.radius);
                recordScoutJobs+=scoutJobs.size()*(o.radius==0?1:9);
                std::vector<std::pair<std::uint64_t,std::uint32_t>> batchCandidates;batchCandidates.reserve(n/8);
                std::vector<std::uint8_t> rescuedMask(n,0);for(const auto index:rescuedIndices)if(index<n)rescuedMask[index]=1;
                std::vector<std::size_t> auditRows(n,std::numeric_limits<std::size_t>::max());
                for(std::size_t local=0;local<n;++local){const std::uint64_t seed=o.recordSeedList.empty()?o.first+base+local:listedSeeds[static_cast<std::size_t>(base)+local];highScores[local]=scores[local];
                    for(std::size_t t=0;t<auditThresholds.size();++t)auditPass[t]+=scores[local]>=auditThresholds[t];
                    if(o.recordScoutOnly)signalAudit.emplace_back(seed,scores[local]);
                    if(o.recordScoutOnly&&o.recordCoarseTopology){auditRows[local]=topologyAudit.size();topologyAudit.push_back({seed,scores[local],0,{},false,false,false});}
                    if(scores[local]>=o.scoutMinHigh){batchCandidates.emplace_back(seed,scores[local]);++recordPrimaryCandidates;if(auditRows[local]!=std::numeric_limits<std::size_t>::max()){topologyAudit[auditRows[local]].passedPrimary=true;topologyAudit[auditRows[local]].passedScout=true;}}
                    else if(o.recordScoutRescue){++recordRescueEvaluated;if(o.recordScoutOnly&&auditRows[local]!=std::numeric_limits<std::size_t>::max())topologyAudit[auditRows[local]].rescue=rescueScores[local];if(rescuedMask[local]){batchCandidates.emplace_back(seed,o.scoutMinHigh);if(auditRows[local]!=std::numeric_limits<std::size_t>::max())topologyAudit[auditRows[local]].passedScout=true;}}}
                std::stable_sort(batchCandidates.begin(),batchCandidates.end(),[](const auto& a,const auto& b){return a.second!=b.second?a.second>b.second:a.first<b.first;});
                recordStage1Candidates+=batchCandidates.size();
                if(!listedSeeds.empty())for(const auto& candidate:batchCandidates)recordStage1Seeds.insert(candidate.first);
                if(o.recordCoarseTopology&&!batchCandidates.empty()){
                    std::vector<R125GpuTopologyResult> topology;std::vector<std::uint32_t> compacted;gpuDensity->coarseTopologyBatch(batchCandidates,o.radius,o.topologyMinComponent,o.topologyRescueScout,topology,compacted);recordTopologyJobs+=batchCandidates.size()*9;
                    std::vector<std::uint8_t> pass(batchCandidates.size(),0);std::vector<std::pair<std::uint64_t,std::uint32_t>> finalists;finalists.reserve(compacted.size());for(const auto index:compacted)if(index<batchCandidates.size()){pass[index]=1;finalists.push_back(batchCandidates[index]);}
                    if(o.recordScoutOnly){std::unordered_map<std::uint64_t,std::size_t> localBySeed;localBySeed.reserve(n);for(std::size_t local=0;local<n;++local)localBySeed.emplace(scoutJobs[local].seed,local);for(std::size_t i=0;i<batchCandidates.size();++i){const auto found=localBySeed.find(batchCandidates[i].first);if(found!=localBySeed.end()){auto& entry=topologyAudit[auditRows[found->second]];entry.topology=topology[i];entry.passedTopology=pass[i]!=0;}}}
                    recordTopologyRejected+=batchCandidates.size()-finalists.size();batchCandidates.swap(finalists);
                }
                if(!listedSeeds.empty())for(const auto& candidate:batchCandidates)recordStage2Seeds.insert(candidate.first);
                recordCandidates.insert(recordCandidates.end(),batchCandidates.begin(),batchCandidates.end());
                if(!o.recordScoutOnly&&!batchCandidates.empty()){{std::lock_guard<std::mutex> lock(verificationQueueMutex);for(const auto& candidate:batchCandidates)verificationQueue.push_back(candidate);}verificationQueueReady.notify_all();}
                recordScreened+=n;
                if(!o.quiet)std::cerr<<"Scout screened "<<recordScreened<<" / "<<sourceCount<<" seeds; candidates="<<recordCandidates.size()<<"\r";
            }
            recordScoutSeconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-scoutStarted).count();
            std::stable_sort(recordCandidates.begin(),recordCandidates.end(),[](const auto& a,const auto& b){return a.second!=b.second?a.second>b.second:a.first<b.first;});
            std::cerr<<"Scout complete: screened="<<recordScreened<<", candidates="<<recordCandidates.size()<<", survival="<<std::fixed<<std::setprecision(3)
                     <<(recordScreened?100.0*recordCandidates.size()/recordScreened:0.0)<<"%, scout="<<(recordScoutSeconds?recordScreened/recordScoutSeconds:0.0)<<" seeds/s, GPU anchor jobs="<<recordScoutJobs<<", elapsed="<<recordScoutSeconds<<" s. Signal audit:";
            for(std::size_t t=0;t<auditThresholds.size();++t)std::cerr<<" >="<<auditThresholds[t]<<':'<<auditPass[t]<<'/'<<recordScreened;
            std::cerr<<'\n';
        };
#endif
    }
    const std::string checkpoint=o.csv+".checkpoint";std::uint64_t resumeOffset=0;
    std::vector<RankedIsland> leaderboard;
    if(o.resume){
        std::ifstream cp(checkpoint);std::string key;
        if(cp&&std::getline(cp,key)){std::istringstream s(key);std::string version;s>>version;std::uint64_t savedFirst=0,savedCount=0,savedMin=0,savedOffset=0;int savedRadius=0;std::string savedFilter;
            r125::SmartFilterConfig savedSmart{};std::uint64_t savedPositive80=0;std::uint32_t savedDensityChunks80=0;bool matches=false;
            if(version=="v3"){
                if(s>>savedFirst>>savedCount>>savedRadius>>savedMin>>savedFilter>>savedSmart.minCells>>savedSmart.minChunks>>savedSmart.minCellComponent>>savedSmart.minSpan>>savedPositive80>>savedDensityChunks80>>savedOffset)
                    matches=savedFirst==o.first&&savedCount==o.count&&savedRadius==o.radius&&savedMin==o.minBlocks&&savedFilter==o.filter&&
                        (o.filter=="exact"||(savedSmart.minCells==o.smart.minCells&&savedSmart.minChunks==o.smart.minChunks&&savedSmart.minCellComponent==o.smart.minCellComponent&&savedSmart.minSpan==o.smart.minSpan&&savedPositive80==o.smartMinPositiveAbove80&&savedDensityChunks80==o.smartMinDensityChunksAbove80));
            }else if(version=="v2"){
                if(s>>savedFirst>>savedCount>>savedRadius>>savedMin>>savedFilter>>savedSmart.minCells>>savedSmart.minChunks>>savedSmart.minCellComponent>>savedSmart.minSpan>>savedOffset)
                    matches=savedFirst==o.first&&savedCount==o.count&&savedRadius==o.radius&&savedMin==o.minBlocks&&savedFilter==o.filter&&
                        (o.filter=="exact"||(o.smartMinPositiveAbove80==0&&o.smartMinDensityChunksAbove80==0&&savedSmart.minCells==o.smart.minCells&&savedSmart.minChunks==o.smart.minChunks&&savedSmart.minCellComponent==o.smart.minCellComponent&&savedSmart.minSpan==o.smart.minSpan));
            }else{
                // Legacy checkpoints have no filter identity and can safely
                // resume only the exhaustive mode.
                s.clear();s.str(key);if(s>>savedFirst>>savedCount>>savedRadius>>savedMin>>savedOffset)
                    matches=o.filter=="exact"&&savedFirst==o.first&&savedCount==o.count&&savedRadius==o.radius&&savedMin==o.minBlocks;
            }
            if(matches){resumeOffset=savedOffset;leaderboard=readCsv(o.csv);}else resumeOffset=0;
        }
    }
    if(resumeOffset>o.count)resumeOffset=0;
    const std::uint64_t workCount=o.recordHunt?0:o.count-resumeOffset;
    std::atomic<std::uint64_t> next{o.recordHunt?0:resumeOffset},seedsDone{0},candidateHillsChunks{0},verifiedHillsChunks{0},generatedChunks{0},resolved{0},indeterminate{0},smartRejected{0},gpuFallbacks{0},gpuVerifiedValues{0},gpuMismatches{0},gpuNearZero{0};
    std::array<std::atomic<std::uint64_t>,static_cast<std::size_t>(r125::ProfileStage::Count)> profileNs{};
    std::atomic<std::uint64_t> profileHits{0},profileMisses{0},profileComponentStarts{0},profileEmptyCells{0},profileSolidCells{0},profileMixedCells{0};
    std::atomic<std::uint64_t> profileCoarseComponents{0},profileCoarseBoundary{0},profileCoarseEnclosed{0},profileCoarseLargestEnclosed{0};
    std::atomic<std::uint64_t> profileSelectorPoints{0},profileSelectorLowSkipped{0},profileSelectorHighSkipped{0};
    std::vector<std::uint8_t> completed(static_cast<std::size_t>(workCount),0);std::uint64_t frontier=o.recordHunt?0:resumeOffset;
    std::mutex mergeMutex;auto started=o.recordHunt?recordStarted:std::chrono::steady_clock::now();const auto exactStarted=std::chrono::steady_clock::now();std::uint64_t lastCheckpoint=resumeOffset;
    std::array<std::uint64_t,6> sizeDistribution{};
    std::array<std::uint64_t,4> targetSeedCounts{};
    std::vector<TrainingSample> samples;if(!o.collectPath.empty())samples.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(o.count,o.count/o.collectNegativeRate+10000)));
    auto checkpointNow=[&](){
        std::sort(leaderboard.begin(),leaderboard.end(),better);
        std::set<std::tuple<std::uint64_t,int,int,int>> unique;leaderboard.erase(std::remove_if(leaderboard.begin(),leaderboard.end(),[&](const RankedIsland& r){return !unique.emplace(r.seed,r.island.canonicalX,r.island.canonicalY,r.island.canonicalZ).second;}),leaderboard.end());
        if(leaderboard.size()>o.topN)leaderboard.resize(o.topN);
        writeCsv(o.csv,leaderboard);
        if(o.recordHunt)return;
        std::ofstream cp(checkpoint,std::ios::trunc);cp<<"v3 "<<o.first<<' '<<o.count<<' '<<o.radius<<' '<<o.minBlocks<<' '<<o.filter<<' '
            <<o.smart.minCells<<' '<<o.smart.minChunks<<' '<<o.smart.minCellComponent<<' '<<o.smart.minSpan<<' '
            <<o.smartMinPositiveAbove80<<' '<<o.smartMinDensityChunksAbove80<<' '<<frontier<<'\n';
    };
    auto worker=[&](){
        r125::ProfileData localProfile;if(o.profile)r125::activeProfile=&localProfile;
        for(;;){std::uint64_t offset=0,seed=0;
            if(o.recordHunt){{r125::ProfileTimer timer(r125::ProfileStage::CandidateQueueWait);std::unique_lock<std::mutex> lock(verificationQueueMutex);verificationQueueReady.wait(lock,[&]{return scoutFinished||!verificationQueue.empty();});if(verificationQueue.empty())break;seed=verificationQueue.front().first;verificationQueue.pop_front();}}
            else{offset=next.fetch_add(1);if(offset>=workCount)break;seed=o.first+offset;}
            Generator g;setupGenerator(&g,MC_1_2_5,0);applySeed(&g,DIM_OVERWORLD,seed);
            std::vector<RankedIsland> found;
            r125::BiomeFeatures biomeFeatures{};std::vector<std::pair<int,int>> searchChunks;
#ifdef R125_REFERENCE_BUILD
            for(int cx=-o.radius;cx<=o.radius;++cx)for(int cz=-o.radius;cz<=o.radius;++cz)
                if(r125::chunkContainsExtremeHills(g,cx,cz))searchChunks.emplace_back(cx,cz);
            biomeFeatures.ehChunks=static_cast<std::uint32_t>(searchChunks.size());
            // Preserve the old pointwise search path for fair exact timing,
            // but never emit incomplete feature rows or evaluate smart mode
            // from a zero-filled feature record.
            if(!o.collectPath.empty()||o.filter=="smart")biomeFeatures=r125::scanExtremeHills(g,o.radius).features;
#else
            const bool needBiomeFeatures=!o.collectPath.empty()||o.filter=="smart";
            auto biomeScan=r125::scanExtremeHills(g,o.radius,needBiomeFeatures);searchChunks=std::move(biomeScan.chunks);biomeFeatures=biomeScan.features;
#endif
            candidateHillsChunks+=searchChunks.size();
            bool rejected=o.filter=="smart"&&(!searchChunks.empty())&&
                (!r125::passesSmartFilter(biomeFeatures,o.smart)||(smartModel&&!smartModel->accepts(biomeFeatures)));
            r125::AdaptiveDetector::Stats st{};
            TrainingSample sample;sample.seed=seed;sample.biome=biomeFeatures;
            std::unique_ptr<r125::Terrain> terrain;
#ifdef _WIN32
            std::unique_ptr<r125::GpuDensityBiomeCache> gpuBiomeCache;
#endif
            if(!rejected&&!searchChunks.empty()){
                const auto noiseStart=std::chrono::steady_clock::now();
#ifdef R125_REFERENCE_BUILD
                terrain=std::make_unique<r125::Terrain>(seed,false);
#else
                terrain=std::make_unique<r125::Terrain>(seed,o.densityCellClassification);
#endif
#ifdef _WIN32
                if(o.gpuDensity)gpuBiomeCache=std::make_unique<r125::GpuDensityBiomeCache>(g,o.radius);
#endif
                if(o.profile)localProfile.ns[static_cast<std::size_t>(r125::ProfileStage::NoiseInit)]+=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-noiseStart).count());
            }
            auto densityKey=[](int cx,int cz){return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx))<<32)|static_cast<std::uint32_t>(cz);};
            std::unordered_map<std::uint64_t,r125::Terrain::DensityLattice> stagedDensity;
#ifdef _WIN32
            // In record mode, queue all initial lattices but consume each only
            // when its chunk is reached. This overlaps GPU density work with
            // CPU surface/cave/component work across this and other seeds.
            std::unordered_map<std::uint64_t,std::future<r125::Terrain::DensityLattice>> pendingDensity;
#endif
            if(terrain&&o.gpuDensity){
#ifdef _WIN32
                if(o.recordHunt){
                    pendingDensity.reserve(searchChunks.size());
                    for(auto [cx,cz]:searchChunks)pendingDensity.emplace(densityKey(cx,cz),gpuDensity->submit(seed,cx,cz,gpuBiomeCache->get(cx,cz)));
                }else{
                    std::vector<std::tuple<std::uint64_t,int,int,std::future<r125::Terrain::DensityLattice>>> pending;pending.reserve(searchChunks.size());stagedDensity.reserve(searchChunks.size());
                    for(auto [cx,cz]:searchChunks)pending.emplace_back(densityKey(cx,cz),cx,cz,gpuDensity->submit(seed,cx,cz,gpuBiomeCache->get(cx,cz)));
                    for(auto& item:pending){try{auto density=gpuDensity->await(std::get<3>(item));if(o.gpuVerify){const auto cpu=terrain->generateDensity(g,std::get<1>(item),std::get<2>(item));for(std::size_t i=0;i<density.size();++i){std::uint64_t a,b;std::memcpy(&a,&density[i],8);std::memcpy(&b,&cpu[i],8);++gpuVerifiedValues;gpuMismatches+=a!=b;gpuNearZero+=std::abs(cpu[i])<1e-6;}}stagedDensity.emplace(std::get<0>(item),std::move(density));}catch(const std::exception&){++gpuFallbacks;stagedDensity.emplace(std::get<0>(item),terrain->generateDensity(g,std::get<1>(item),std::get<2>(item)));}}
                }
#endif
            }
            const bool densityStage=terrain&&(o.collectDensity||(o.filter=="smart"&&(o.smartMinPositiveAbove80||o.smartMinDensityChunksAbove80)));
            if(densityStage){
                r125::ProfileTimer featureTimer(r125::ProfileStage::FeatureDensity);stagedDensity.reserve(searchChunks.size());
                double highSum=0.0;
                for(auto [cx,cz]:searchChunks){
                    auto it=stagedDensity.find(densityKey(cx,cz));if(it==stagedDensity.end())it=stagedDensity.emplace(densityKey(cx,cz),terrain->generateDensity(g,cx,cz)).first;const auto& density=it->second;bool chunkAbove80=false;
                    sample.densitySamples+=density.size();
                    for(int x=0;x<5;++x)for(int z=0;z<5;++z){bool columnHigh=false;for(int y=0;y<17;++y){
                        const double d=density[((x*5)+z)*17+y];sample.maxDensity=std::max(sample.maxDensity,d);
                        if(d>0.0){++sample.positiveDensity;sample.maxPositiveLatticeY=std::max(sample.maxPositiveLatticeY,static_cast<std::uint32_t>(y));
                            if(y>=8){++sample.positiveAbove64;highSum+=d;columnHigh=true;}
                            if(y>=10){++sample.positiveAbove80;chunkAbove80=true;}
                        }
                    }if(columnHigh)++sample.positiveHighColumns;}
                    if(chunkAbove80)++sample.densityChunksAbove80;
                }
                if(sample.positiveAbove64)sample.meanDensityAbove64=highSum/static_cast<double>(sample.positiveAbove64);
                if(o.filter=="smart"&&(sample.positiveAbove80<o.smartMinPositiveAbove80||sample.densityChunksAbove80<o.smartMinDensityChunksAbove80))rejected=true;
            }
            if(rejected)++smartRejected;
            else if(!searchChunks.empty()) {
                r125::AdaptiveDetector detector([&](int cx,int cz){const auto key=densityKey(cx,cz);auto it=stagedDensity.find(key);if(it!=stagedDensity.end())return r125::generateFullChunk(g,*terrain,seed,cx,cz,&it->second);
#ifdef _WIN32
                    auto pending=pendingDensity.find(key);if(pending!=pendingDensity.end()){try{r125::Terrain::DensityLattice density;{r125::ProfileTimer timer(r125::ProfileStage::GpuDensityWait);density=gpuDensity->await(pending->second);}pendingDensity.erase(pending);return r125::generateFullChunk(g,*terrain,seed,cx,cz,&density);}catch(const std::exception&){++gpuFallbacks;pendingDensity.erase(pending);}}
                    if(gpuDensity){try{r125::Terrain::DensityLattice density;{r125::ProfileTimer timer(r125::ProfileStage::GpuDensityWait);auto future=gpuDensity->submit(seed,cx,cz,gpuBiomeCache->get(cx,cz));density=gpuDensity->await(future);}return r125::generateFullChunk(g,*terrain,seed,cx,cz,&density);}catch(const std::exception&){++gpuFallbacks;}}
#endif
                    return r125::generateFullChunk(g,*terrain,seed,cx,cz,nullptr);},o.limits,o.exportHeightmaps);
                for(auto [cx,cz]:searchChunks){
                    ++verifiedHillsChunks;
                    for(auto& island:detector.scanChunk(cx,cz,o.minBlocks))found.push_back({seed,island});
                }
                st=detector.stats();
            }
            generatedChunks+=st.generatedChunks;resolved+=st.resolvedComponents+st.groundedComponents;indeterminate+=st.indeterminateComponents;
            {r125::ProfileTimer syncTimer(r125::ProfileStage::Sync);std::lock_guard<std::mutex> lock(mergeMutex);leaderboard.insert(leaderboard.end(),found.begin(),found.end());
                for(const auto& r:found){const auto n=r.island.blocks;const std::size_t bin=n<50?0:n<100?1:n<500?2:n<1000?3:n<5000?4:5;++sizeDistribution[bin];}
                std::uint64_t seedMax=0;for(const auto& r:found)seedMax=std::max(seedMax,r.island.blocks);
                if(seedMax>=1000)++targetSeedCounts[0];
                if(seedMax>=5000)++targetSeedCounts[1];
                if(seedMax>=10000)++targetSeedCounts[2];
                if(seedMax>=20000)++targetSeedCounts[3];
                if(!o.collectPath.empty()){sample.islands=found.size();sample.generatedChunks=st.generatedChunks;sample.maxBlocks=seedMax;
                    std::uint64_t h=seed+0x9e3779b97f4a7c15ULL;h=(h^(h>>30))*0xbf58476d1ce4e5b9ULL;h=(h^(h>>27))*0x94d049bb133111ebULL;h^=h>>31;
                    if(seedMax||h%o.collectNegativeRate==0){sample.samplingWeight=seedMax?1:o.collectNegativeRate;samples.push_back(sample);}}
                if(!o.recordHunt){const auto completionIndex=static_cast<std::size_t>(offset-resumeOffset);completed[completionIndex]=1;
                    while(frontier<o.count&&completed[static_cast<std::size_t>(frontier-resumeOffset)])++frontier;}
                const auto done=++seedsDone;
                if(!o.recordHunt&&((o.checkpointEvery&&frontier>=lastCheckpoint+o.checkpointEvery)||frontier==o.count)){checkpointNow();lastCheckpoint=frontier;}
                if(!o.quiet&&(done%100==0||(!o.recordHunt&&frontier==o.count))){double sec=std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count();
                    std::cerr<<"Checked "<<done<<" seeds (resume offset "<<resumeOffset<<") | "<<std::fixed<<std::setprecision(2)
                             <<done/sec<<" seeds/s, "<<generatedChunks.load()/sec<<" chunks/s, "<<resolved.load()/sec<<" resolved/s\r";}
            }
        }
        if(o.profile){for(std::size_t i=0;i<localProfile.ns.size();++i)profileNs[i]+=localProfile.ns[i];profileHits+=localProfile.cacheHits;profileMisses+=localProfile.cacheMisses;profileComponentStarts+=localProfile.componentStarts;profileEmptyCells+=localProfile.densityEmptyCells;profileSolidCells+=localProfile.densitySolidCells;profileMixedCells+=localProfile.densityMixedCells;profileCoarseComponents+=localProfile.coarseComponents;profileCoarseBoundary+=localProfile.coarseBoundaryComponents;profileCoarseEnclosed+=localProfile.coarseEnclosedComponents;profileSelectorPoints+=localProfile.selectorPoints;profileSelectorLowSkipped+=localProfile.selectorLowSkipped;profileSelectorHighSkipped+=localProfile.selectorHighSkipped;
            auto observed=profileCoarseLargestEnclosed.load();while(observed<localProfile.coarseLargestEnclosedCells&&!profileCoarseLargestEnclosed.compare_exchange_weak(observed,localProfile.coarseLargestEnclosedCells)){}r125::activeProfile=nullptr;}
    };
    if(o.recordScoutOnly){scoutProducer();std::ofstream audit(o.csv+(o.recordCoarseTopology?".topology-audit.csv":".scout-signals.csv"),std::ios::trunc);if(!audit){std::cerr<<"Cannot write scout audit\n";return 2;}
        if(o.recordCoarseTopology){audit<<"seed,stage1_score,passes_primary,rescue_score,passes_after_rescue,largest_elevated_component,largest_footprint,total_elevated_cells,detached_components,passes_stage2\n";for(const auto& e:topologyAudit)audit<<static_cast<std::int64_t>(e.seed)<<','<<e.scout<<','<<e.passedPrimary<<','<<e.rescue<<','<<e.passedScout<<','<<e.topology.largestElevatedComponent<<','<<e.topology.largestFootprint<<','<<e.topology.totalElevatedCells<<','<<e.topology.detachedComponents<<','<<e.passedTopology<<'\n';}
        else{audit<<"seed,positive_density_samples_y88_plus,passes_selected_threshold\n";for(const auto& row:signalAudit)audit<<static_cast<std::int64_t>(row.first)<<','<<row.second<<','<<(row.second>=o.scoutMinHigh?1:0)<<'\n';}return 0;}
    std::vector<std::thread> pool;const auto workerCount=o.recordHunt?o.threads:static_cast<unsigned>(std::min<std::uint64_t>(o.threads,workCount));
    for(unsigned i=0;i<workerCount;++i)pool.emplace_back(worker);
    std::thread scoutThread;
    if(o.recordHunt)scoutThread=std::thread([&]{try{scoutProducer();}catch(...){scoutFailure=std::current_exception();}{std::lock_guard<std::mutex> lock(verificationQueueMutex);scoutFinished=true;}verificationQueueReady.notify_all();});
    for(auto& t:pool)t.join();
    if(scoutThread.joinable())scoutThread.join();
    if(scoutFailure)std::rethrow_exception(scoutFailure);
    {std::lock_guard<std::mutex> lock(mergeMutex);checkpointNow();}
    if(!o.collectPath.empty())writeSamples(o.collectPath,std::move(samples));
    const double seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count();
    std::cout<<"\nTop "<<leaderboard.size()<<" detached islands:\n";
    for(std::size_t i=0;i<leaderboard.size();++i){const auto& r=leaderboard[i];const auto& a=r.island;
        std::cout<<i+1<<" seed="<<static_cast<std::int64_t>(r.seed)<<" blocks="<<a.blocks<<" box="<<a.minX<<".."<<a.maxX<<','<<a.minY<<".."<<a.maxY<<','<<a.minZ<<".."<<a.maxZ
                 <<" footprint="<<a.horizontalFootprint<<" thickness="<<(a.maxY-a.minY+1)<<" separation="<<a.airGap<<" chunks="<<a.chunksOccupied
                 <<" tp="<<a.teleportX<<' '<<a.teleportY<<' '<<a.teleportZ<<'\n';}
    const auto done=seedsDone.load();std::cerr<<"\nCompleted "<<done<<" seeds in "<<seconds<<" s; "<<done/seconds<<" seeds/s, "
      <<generatedChunks.load()/seconds<<" generated chunks/s, "<<resolved.load()/seconds<<" resolved components/s. Candidate EH chunks="<<candidateHillsChunks
      <<", verified EH chunks="<<verifiedHillsChunks<<", smart rejected seeds="<<smartRejected<<", indeterminate="<<indeterminate<<", filter="<<o.filter;
#ifdef _WIN32
    if(gpuDensity){const auto batches=gpuDensity->batches(),jobs=gpuDensity->jobs();std::cerr<<", GPU density batches="<<batches<<", jobs="<<jobs<<", avg batch="<<(batches?static_cast<double>(jobs)/batches:0.0)<<", backend failures="<<gpuDensity->failures()<<", CPU fallbacks="<<gpuFallbacks;}
    if(gpuDensity&&o.gpuVerify)std::cerr<<", verified density values="<<gpuVerifiedValues<<", bit mismatches="<<gpuMismatches<<", abs(density)<1e-6="<<gpuNearZero;
#endif
    std::cerr<<", CSV="<<o.csv<<'\n';
    std::cerr<<"Island sizes this run: <50="<<sizeDistribution[0]<<", 50-99="<<sizeDistribution[1]
             <<", 100-499="<<sizeDistribution[2]<<", 500-999="<<sizeDistribution[3]
             <<", 1000-4999="<<sizeDistribution[4]<<", 5000+="<<sizeDistribution[5]<<'\n';
    std::cerr<<"Seeds with maximum island >=1K="<<targetSeedCounts[0]<<", >=5K="<<targetSeedCounts[1]
             <<", >=10K="<<targetSeedCounts[2]<<", >=20K="<<targetSeedCounts[3]<<'\n';
    if(o.recordHunt){const double exactSeconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-exactStarted).count();
        std::cerr<<"RECORD HUNT (NON-EXHAUSTIVE): screened="<<recordScreened<<", primary Stage1 survivors="<<recordPrimaryCandidates<<", rescue evaluated="<<recordRescueEvaluated<<", rescued="<<recordRescueCandidates<<", Stage1 survivors after rescue="<<recordStage1Candidates<<" ("<<(recordScreened?100.0*recordStage1Candidates/recordScreened:0.0)<<"%), stage2 survivors="<<recordCandidates.size()<<" ("<<(recordStage1Candidates?100.0*recordCandidates.size()/recordStage1Candidates:0.0)<<"% of stage1)";
        if(o.recordCoarseTopology)std::cerr<<", topology rejected="<<recordTopologyRejected<<", coarse tiles="<<recordTopologyJobs<<", aggregate-cell floor="<<o.topologyMinComponent<<", scout rescue="<<o.topologyRescueScout;
        if(!listedSeeds.empty())std::cerr<<", seed-list retention stage1="<<recordStage1Seeds.size()<<'/'<<listedSeeds.size()<<", stage2="<<recordStage2Seeds.size()<<'/'<<listedSeeds.size();
        std::cerr<<", exact candidates="<<recordCandidates.size()<<", survival="
                 <<std::fixed<<std::setprecision(3)<<(recordScreened?100.0*recordCandidates.size()/recordScreened:0.0)<<"%, candidate exact-verification rate="
                 <<(exactSeconds?recordCandidates.size()/exactSeconds:0.0)<<" candidates/s, end-to-end screened-seed throughput="<<(seconds?recordScreened/seconds:0.0)<<"/s, scout jobs="<<recordScoutJobs<<", scout time="<<recordScoutSeconds<<" s. Scout rejects may contain valid islands.\n";}
    if(o.profile){
        constexpr const char* names[]={"biome_filter","noise_rng_init","density_biomes","perlin_octaves","density_blend","block_interpolation","surface_replacement","caves","ravines","feature_density_inclusive","local_ground_mask","chunk_cache_overhead","component_resolution_inclusive","thread_sync_and_checkpoint","gpu_density_wait","candidate_queue_wait"};
        std::cerr<<"Profile (aggregate CPU time across workers):\n";
        for(std::size_t i=0;i<static_cast<std::size_t>(r125::ProfileStage::Count);++i){double s=profileNs[i].load()/1e9;std::cerr<<"  "<<std::left<<std::setw(32)<<names[i]<<std::right<<std::fixed<<std::setprecision(3)<<s<<" s"<<'\n';}
        std::cerr<<"  cache hits="<<profileHits<<", misses="<<profileMisses<<", component starts="<<profileComponentStarts<<'\n';
        const auto classified=profileEmptyCells+profileSolidCells+profileMixedCells;
        std::cerr<<"  density cells: empty="<<profileEmptyCells<<", solid="<<profileSolidCells<<", mixed="<<profileMixedCells<<", total="<<classified<<'\n';
        std::cerr<<"  selector points="<<profileSelectorPoints<<", low skipped="<<profileSelectorLowSkipped<<", high skipped="<<profileSelectorHighSkipped<<'\n';
        std::cerr<<"  coarse potential components="<<profileCoarseComponents<<", boundary="<<profileCoarseBoundary<<", enclosed="<<profileCoarseEnclosed
                 <<", largest enclosed upper bound="<<(profileCoarseLargestEnclosed.load()*128)<<" blocks\n";
    }
    if(gpuDensity){std::cerr<<"GPU service timing: density queue delay sum="<<gpuDensity->queueWaitNs()/1e9<<" worker-s, max request delay="<<gpuDensity->maxQueueWaitNs()/1e6<<" ms, CPU density-wait wall union="<<gpuDensity->waitUnionNs()/1e9<<" s\n";
        R125GpuTimingStats gpuStats{};if(gpuDensity->timingStats(gpuStats)){std::cerr<<gpuDensity->backendName()<<" timing: density mutex wait="<<gpuStats.densityMutexWaitNs/1e9<<" s, held/backend="<<gpuStats.densityBackendNs/1e9<<" s, state-init kernel="<<gpuStats.densityInitKernelNs/1e9<<" s / "<<gpuStats.densitySeedInits<<" seeds, density kernel="<<gpuStats.densityKernelNs/1e9<<" s; scout mutex wait="<<gpuStats.scoutMutexWaitNs/1e9<<" s, held/backend="<<gpuStats.scoutBackendNs/1e9<<" s, state-init kernel="<<gpuStats.scoutInitKernelNs/1e9<<" s / "<<gpuStats.scoutSeedInits<<" seeds, scout kernel="<<gpuStats.scoutKernelNs/1e9<<" s\n";
            std::cerr<<gpuDensity->backendName()<<" density breakdown (summed call time): host prepare="<<gpuStats.densityPrepareHostNs/1e9<<" s, allocations="<<gpuStats.densityAllocationNs/1e9<<" s, HtoD="<<gpuStats.densityHtoDNs/1e9<<" s, launch overhead="<<gpuStats.densityLaunchHostNs/1e9<<" s, sync wait="<<gpuStats.densitySyncWaitNs/1e9<<" s, DtoH="<<gpuStats.densityDtoHNs/1e9<<" s\n";
            std::cerr<<gpuDensity->backendName()<<" scout breakdown (summed call time): host prepare="<<gpuStats.scoutPrepareHostNs/1e9<<" s, allocations="<<gpuStats.scoutAllocationNs/1e9<<" s, HtoD="<<gpuStats.scoutHtoDNs/1e9<<" s, launch overhead="<<gpuStats.scoutLaunchHostNs/1e9<<" s, sync wait="<<gpuStats.scoutSyncWaitNs/1e9<<" s, DtoH="<<gpuStats.scoutDtoHNs/1e9<<" s\n";}
        else std::cerr<<"HIP detailed timing unavailable (backend DLL needs rebuilding)\n";}
    if(gpuMismatches.load())return 3;
}
#endif
