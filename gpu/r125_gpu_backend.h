#pragma once
#include <cstddef>
#include <cstdint>

struct R125GpuDensityJob {
    std::uint64_t seed;
    int cx;
    int cz;
    std::uint32_t stateIndex;
    // R1.2.5 generation biomes for Range{4,cx*4-2,cz*4-2,10,10}.
    int biomes[100];
};

using R125GpuDensityBatchFn = int (*)(const R125GpuDensityJob*,std::size_t,double*,char*,std::size_t);
using R125GpuScoutBatchFn = int (*)(const R125GpuDensityJob*,std::size_t,std::uint32_t*,int,char*,std::size_t);
using R125GpuScoutFusedBatchFn = int (*)(const R125GpuDensityJob*,std::size_t,std::uint32_t*,std::uint32_t*,std::uint32_t*,std::uint32_t*,std::uint32_t,int,std::uint32_t,char*,std::size_t);
struct R125GpuTopologyResult { std::uint32_t largestElevatedComponent,largestFootprint,totalElevatedCells,detachedComponents; };
using R125GpuTopologyBatchFn = int (*)(const R125GpuDensityJob*,std::size_t,const std::uint32_t*,std::uint32_t,std::uint32_t,R125GpuTopologyResult*,std::uint32_t*,std::uint32_t*,char*,std::size_t);
struct R125GpuTimingStats {
    std::uint64_t densityMutexWaitNs,densityBackendNs,densityKernelNs,densityInitKernelNs,densitySeedInits;
    std::uint64_t densityPrepareHostNs,densityAllocationNs,densityHtoDNs,densityLaunchHostNs,densitySyncWaitNs,densityDtoHNs;
    std::uint64_t scoutMutexWaitNs,scoutBackendNs,scoutKernelNs,scoutInitKernelNs,scoutSeedInits;
    std::uint64_t scoutPrepareHostNs,scoutAllocationNs,scoutHtoDNs,scoutLaunchHostNs,scoutSyncWaitNs,scoutDtoHNs;
};
using R125GpuTimingStatsFn = int (*)(R125GpuTimingStats*);
using R125GpuBackendNameFn = const char* (*)();

#if defined(R125_GPU_BACKEND)
extern "C" __declspec(dllexport) int r125GpuDensityBatch(
    const R125GpuDensityJob* jobs,std::size_t count,double* density,
    char* error,std::size_t errorCapacity);
extern "C" __declspec(dllexport) int r125GpuScoutBatch(
    const R125GpuDensityJob* jobs,std::size_t seedCount,std::uint32_t* positiveY88Counts,
    int radius,char* error,std::size_t errorCapacity);
extern "C" __declspec(dllexport) int r125GpuScoutFusedBatch(
    const R125GpuDensityJob* jobs,std::size_t seedCount,std::uint32_t* primaryScores,
    std::uint32_t* rescueScores,std::uint32_t* compactedRejectedIndices,
    std::uint32_t* compactedCount,std::uint32_t primaryThreshold,int radius,
    std::uint32_t rescueThreshold,char* error,std::size_t errorCapacity);
extern "C" __declspec(dllexport) int r125GpuCoarseTopologyBatch(
    const R125GpuDensityJob* nineChunkJobs,std::size_t candidateCount,const std::uint32_t* sparseScoutScores,
    std::uint32_t minAggregateCells,std::uint32_t scoutRescueScore,
    R125GpuTopologyResult* scores,std::uint32_t* compactedCandidateIndices,std::uint32_t* compactedCount,
    char* error,std::size_t errorCapacity);
extern "C" __declspec(dllexport) int r125GpuGetTimingStats(R125GpuTimingStats* stats);
extern "C" __declspec(dllexport) const char* r125GpuBackendName();
#endif
