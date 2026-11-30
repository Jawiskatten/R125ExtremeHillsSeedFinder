# Performance redesign and profiling

## Current record-hunt profile (November 2026)

On the RX 7800 XT, one short 200-seed radius-8, minimum-5,000, 8-thread run
with one 200-seed GPU batch screened at 1,340 seeds/s, forwarded 67 candidates,
and verified those candidates at 157 candidates/s. End-to-end throughput was
468 screened seeds/s. HIP timing reported 0.149 s in the scout and 0.427 s
inside the exact workers. A separate scout-only 50,000-seed run reached
66,177 seeds/s, which excludes exact verification and must not be reported as
overall search speed.

After the backend naming and build-target changes, the same 200 seeds and
settings produced 1,261 scout seeds/s, 170 exact candidates/s, and 506
screened seeds/s end to end. Both runs forwarded exactly 67 candidates. These
single short runs vary by GPU clocks and host scheduling; the end-to-end change
is not evidence of an optimization. No terrain heuristic or detection
threshold was changed, and no performance gain is claimed. The profile points
to exact CPU verification as the dominant wall-time stage. The HIP scout's
first-call setup/allocation counter was about 0.12 s in both runs; subsequent
work should profile warm batches separately before changing allocation or
transfer behavior.

The measurement artifacts are `build-release-review/phase1-record-baseline-small.log`,
`phase1-record-post.log`, and `phase1-scout-baseline.log`. The attempted
50,000-seed end-to-end baseline was stopped after scout completion because its
14,722-candidate exact queue exceeded the short-run window; it is not used for
the matched comparison.

## Correctness boundary

`r125_island_finder_reference.exe` preserves the earlier exhaustive search
behavior. `r125_island_finder.exe` changes scheduling and graph traversal, not
terrain generation or the definition of a component.

The accelerated path is lossless for the searched biome/radius domain:

- A rectangular cubiomes call replaces repeated per-chunk calls. Tests compare
  its result with the old filter and pointwise `getBiomeAt` queries.
- Terrain is still fully generated through biome surfaces, bedrock, caves, and
  ravines before classification. No base-density-only rejection is performed.
- A local grounded bit is set only by a six-face solid flood beginning at Y=0
  and restricted to one fully generated chunk. Every skipped block therefore
  has a constructive path to bedrock. Failure to prove grounding falls through
  to the adaptive global detector.
- DFS changes only visitation order. Detached components are exhausted; a
  grounded component can stop as soon as any explicit bedrock path is found.
- Resource-limit exhaustion is still `Indeterminate`, never a verified island.

The accelerated and reference paths found identical physical records for all
7 islands over seeds 0-999. Before the final clean build, accelerated output
was also compared with the saved exhaustive 5,000-seed baseline: all 44 records
matched in seed, size, bounding box, footprint, thickness, separation, occupied
chunks, and canonical component coordinate.

## Profile

Workload: seeds 0-999, radius 2, minimum 20, 20 threads, Release build. Times
below are aggregate CPU seconds across workers and can exceed wall time.

| Stage | Preserved baseline | Accelerated |
|---|---:|---:|
| cubiomes EH filter | 0.233 s | 0.125 s |
| Java RNG / noise initialization | 0.135 s | 0.302 s |
| density biome query | 0.289 s | 0.070 s |
| 3D/2D Perlin octaves | 17.058 s | 4.487 s |
| density blend | 0.121 s | 0.023 s |
| block interpolation | 3.108 s | 0.860 s |
| surface replacement | 1.483 s | 0.360 s |
| caves | 3.317 s | 0.736 s |
| ravines | 0.324 s | 0.084 s |
| local grounded mask | n/a | 1.180 s |
| chunk-cache overhead | 21.910 s | 0.149 s |
| component resolution (inclusive) | 331.414 s | 1.748 s |
| synchronization/checkpointing | 0.003 s | 0.031 s |

Detector counters changed from 258,862,838 cache hits, 13,808 misses, and
2,292,957 component starts to 723,917 hits, 2,474 misses, and 2,296 starts.
The original bottleneck was repeated graph exploration and hashing, not Perlin.
After the redesign, exact Perlin generation is the largest exclusive stage.

Unprofiled wall time improved from the historical 86.35 seconds to 3.43 seconds
for 5,000 seeds (about 25.2x), while generated chunks fell from approximately
68,791 to 12,525.

## Density screening decision

A density-stage component connected to ground can become detached after cave
or ravine carving. Rejecting it before carving would create false negatives.
Likewise, surface replacement changes the set of counted natural-solid block
IDs. Consequently the production accelerated mode deliberately has no
density-only negative screen. A future heuristic mode must be opt-in and report
recall against the exhaustive path; it must never replace the default.

## Data-collection and heuristic boundary

The finder now has a labeled collection mode and an explicitly heuristic
`--filter smart` mode. Cheap inputs are computed by the same pinned cubiomes
`MC_1_2_5` stack used by exact search. Optional density features use the exact
CPU `Terrain::generateDensity` implementation, but are collection-only so they
cannot silently alter exhaustive results.

The checked-in `overnight-80m.csv` has 100 selected leaderboard records rather
than the reported 4,079 islands above 5,000 blocks. It must therefore be used
only as a positive stress set, never as the sole source of training negatives
or prevalence estimates. `tools/train-smart-filter.py` enforces seed-disjoint
train/validation/test CSVs, prints every missed positive and the largest loss,
and exports a shallow tree understood by `--smart-model`.

No learned model has been promoted as a default. Threshold and tree screens
are heuristic until independently compared with exact mode on ranges that
contain enough rare 5k, 10k, and 20k islands. Exact mode remains unchanged at
the terrain and connectivity boundary.

The corrected prevalence analysis, multi-million-seed holdout sizes, density
reuse design, and current bounded cost measurements are in
[`FILTER_EXPERIMENT.md`](FILTER_EXPERIMENT.md).

## GPU probe

HIP SDK 7.1 is installed at `C:\Program Files\AMD\ROCm\7.1`. The device reports
`gfx1101`, 15.98 GiB VRAM, and double support. `gpu/hip_probe.hip.cpp` validates
the exact Java RNG stream on GPU and measures FP arithmetic. One observed run:

- exact RNG signatures: 0 mismatches over seeds 0-1023;
- FP64 arithmetic: about 98.8 estimated GOPS;
- FP32 arithmetic: about 2,196 estimated GOPS;
- FP32/FP64 ratio: about 22.2x;
- CPU/GPU arithmetic bit mismatches: zero for both probe kernels;
- FP32-vs-FP64 relative divergence: up to `7e-5`.

This is intentionally a small functioning backend test. It demonstrates HIP
execution, transfers, event timing, exact integer RNG, and FP64 support. It does
not yet authorize GPU terrain rejection. The next safe step is a full FP64
5x17x5 density kernel validated against the Java-derived vectors, followed by
CPU regeneration of every GPU candidate.

## Exact Perlin cache redesign (October 2026)

The current exact CPU path stores each permutation entry as `uint8_t` rather
than `int`. Values remain in `[0,255]` and promote to the same integers during
lookups, while the octave tables occupy one quarter of their former cache
footprint. It also hoists the first X permutation lookup and avoids calculating
a cached-Y gradient group when every output in that complete group is masked by
the selector field. Partially used groups still calculate their gradient at
the group's first Y sample, preserving vanilla array-fill semantics.

`r125_island_finder_previous.exe` freezes the previous optimized loop. The
controlled radius-2, minimum-5,000, 20-thread Release results were:

| Workload | Previous optimized | Current exact | Incremental gain |
|---|---:|---:|---:|
| 100,000 seeds | 4,643.8 seeds/s | 5,280.7 seeds/s | 13.7% |
| 1,000,000 seeds | 4,507.6 seeds/s | 4,981.6 seeds/s | 10.5% |

The million-seed outputs were byte-identical: 2,203,521 candidate chunks and
45 islands at or above 5,000 blocks. Relative to the historical 3,943.68
seeds/s 80-million run, the longer current measurement is 26.3% faster. Host
load and checkpoint settings differ from that historical run, so the direct
previous/current rows are the stronger comparison.

On a profiled 5,000-seed workload, aggregate Perlin time fell from 12.222 s to
9.402 s (23.1%). The next costs were component resolution at 5.527 s, local
ground-mask construction at 3.591 s, and caves at 2.158 s. Broad CPU SIMD is
constrained by data-dependent permutation gathers, cached-Y control flow, and
the requirement not to reassociate FP64 expressions.

## Exact HIP terrain-noise prototype

`gpu/r125_selector_noise.hip.cpp` evaluates the real R1.2.5 terrain-density
noise inputs. For arbitrary batched `(seed, chunkX, chunkZ)` jobs it creates
the low, high, selector, and depth Perlin states with Java RNG; preserves
generator order, coordinate wrapping, and cached-Y semantics; applies exact
selector masking; and emits all 1,300 noise doubles per job.

For 64 varied jobs, all 83,200 output doubles matched the CPU oracle bit for
bit. A 4,096-job RX 7800 XT batch measured 14.167 ms initialization, 21.621 ms
evaluation, and 17.974 ms for preparation/full-result transfer: 53.762 ms total
or 76,187 complete terrain-noise sets/s.

This is not end-to-end GPU finder throughput. Biome blending, surface noise and
replacement, caves, ravines, adaptive scheduling, and connectivity remain on
the CPU. The current seed-worker pipeline also does not yet form GPU batches.
The CPU executable therefore remains the fastest fully integrated finder.
