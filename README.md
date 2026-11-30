# Minecraft Java Release 1.2.5 Extreme Hills floating-island finder

> Current status: CPU exhaustive and AMD HIP record-hunt builds are available.
> NVIDIA CUDA is implemented as an optional shared-kernel backend, but remains
> experimental until it is built and checked on NVIDIA hardware. The Windows
> dashboard is a .NET 8 worker-process UI; its island preview awaits verified
> verified column-height export. See [`docs/CUDA_STATUS.md`](docs/CUDA_STATUS.md),
> [`docs/GUI.md`](docs/GUI.md), and [`docs/PERFORMANCE.md`](docs/PERFORMANCE.md).

Correctness-first C++ reproduction of the Java Release 1.2.5 Overworld terrain
generator. It uses cubiomes for the `MC_1_2_5` biome-layer stack and does not
reuse Minecraft Beta terrain algorithms.

## Verified scope

The CPU path reproduces these R1.2.5 stages:

- Java 48-bit RNG, including bounded integers, floats, doubles, and longs.
- Old Perlin/octave noise, including the special 2D path and the 3D array-fill
  Y-cell caching quirk.
- Generation-scale and block-scale biome grids through actual cubiomes.
- The 5 x 17 x 5 density lattice and 16 x 128 x 16 base interpolation.
- Biome surface replacement, bedrock, ice, sand, and sandstone.
- Cave and ravine carving, including neighboring-chunk carver seeding.

Tests compare complete 32,768-byte chunk arrays against the historical Java
`ChunkProviderGenerate` implementation. The fixtures cover positive and
negative seeds, negative/distant chunks, cave-heavy chunks, ravine-modified
chunks, and all 18 chunks surrounding two detected islands.

The pinned cubiomes revision is in `cubiomes.commit`.

## Windows build and test

Prerequisites: Git, CMake, Ninja, and MinGW-w64 (`gcc`/`g++`) on `PATH`.

```powershell
.\tools\bootstrap-cubiomes.ps1
.\build.ps1
```

Manual equivalent:

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

Do not enable `-ffast-math`. The reference build disables floating-point
contraction because changed operation order can alter density signs near zero.

## Search

```powershell
.\build\r125_island_finder.exe FIRST_SEED SEED_COUNT CHUNK_RADIUS [MIN_BLOCKS]
.\build\r125_island_finder.exe 0 100000 8 50 `
  --threads 16 --top 100 --csv top100.csv `
  --max-expansion-chunks 4096 --max-component-blocks 0 `
  --max-air-nodes 4000000 --checkpoint-every 100 --resume
```

The finder targets **Minecraft Java Release 1.2.5 Overworld terrain**. Radius
`R` scans the `(2R+1) x (2R+1)` chunk area around the origin chunk; expansion
continues beyond that area to classify components that intersect it. Seeds are
signed 64-bit values (negative and values above `2^32` are supported); Java's
48-bit RNG behavior is preserved. Search outputs are CSV, with periodic
checkpoint files for exhaustive searches.

Build an AMD HIP backend separately from the CPU build:

```powershell
cmake -S . -B build-hip -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DR125_BUILD_HIP_BACKEND=ON
cmake --build build-hip --target r125_island_finder r125_hip_backend
.\build-hip\r125_island_finder.exe 0 100000 8 5000 `
  --record-hunt --threads 16 --scout-seeds 2048 --csv record.csv
```

Record hunt is a fast empirical GPU filter and can miss valid islands. Every
candidate it retains receives exact CPU terrain and connectivity verification.
Use exhaustive mode when coverage matters more than speed. AMD HIP requires a
compatible AMD GPU driver and HIP runtime; NVIDIA CUDA is experimental and has
not been runtime-tested on NVIDIA hardware. See [CUDA status](docs/CUDA_STATUS.md).

Build the dashboard with `-DR125_BUILD_GUI=ON` and
`cmake --build build-gui --target r125_gui`. The Windows release GUI bundles
separate CPU and AMD HIP engines and selects the matching executable when the
backend is changed. AMD HIP requires the HIP SDK/runtime 7.1 and a compatible
Radeon driver; NVIDIA CUDA is experimental and is not included as an
operational GUI backend. The GUI starts the selected CLI executable as a
separate worker, reads both output streams concurrently, and retains only
completed batch CSVs under `%LOCALAPPDATA%`. See [GUI details](docs/GUI.md).

Windows release packaging rebuilds the three ZIPs from explicit CPU, HIP, and
GUI build directories, then extracts the staged ZIPs and runs both finder
packages (including the GUI's bundled engines) with the GUI's seed-69130
height-map arguments. Packaging fails unless each returns the verified
12,841-block result and a nonempty preview CSV:

```powershell
.\tools\package-windows-release.ps1 `
  -CpuBuildDirectory ..\build-v014-cpu `
  -HipBuildDirectory ..\build-v014-hip `
  -GuiPublishDirectory ..\build-v014-gui `
  -OutputDirectory ..\release-assets-v014
```

Known examples include seed `69130` (12,841 blocks) and the project discovery
seed `1637635974` (85,239 blocks). In Minecraft Java 1.2.5, create a new
Overworld with the displayed seed and teleport to the CSV's `tp_x`, `tp_y`, and
`tp_z` coordinates. Structures, lakes, and population features are excluded
from terrain verification, so inspect candidates in the unmodified game.

A reported island is a six-connected component of natural solid terrain after
surface replacement, caves, and ravines. Candidate surfaces are scanned at all
Y levels. The detector loads chunks lazily whenever a solid component crosses a
chunk edge and continues until it either reaches bedrock or is completely
enclosed. It caches each generated chunk for the whole seed and identifies a
component by its lexicographically smallest world block, so overlapping search
chunks cannot emit it twice.

The positional four-argument interface remains compatible. Additional options:

- `--threads N`: parallel seed workers (default: logical CPU count).
- `--top N`: leaderboard capacity (default: 100).
- `--csv PATH`: atomic CSV snapshot path (default: `islands.csv`).
- `--max-expansion-chunks N`: component/separation chunk safety budget.
- `--max-component-blocks N`: solid flood budget; `0` is unlimited.
- `--max-air-nodes N`: separation-search budget.
- `--checkpoint-every N`: completed-seed checkpoint interval.
- `--resume`: resume a matching search from `PATH.checkpoint` and reload the
  existing leaderboard.
- `--profile`: report aggregate per-stage CPU timings and detector counters.
- `--filter exact|smart`: exhaustive search (default) or an explicitly
  heuristic pre-terrain screen.
- `--collect PATH`: write one labeled feature row per seed; collection is
  allowed only in exact mode and should normally use `MIN_BLOCKS=20`.
- `--collect-density`: additionally measure the exact 5 x 17 x 5 density
  lattices for candidate chunks. This is opt-in because it adds noise work.
- `--collect-negative-rate N`: retain every positive row and a deterministic
  one-in-N sample of negatives, with an inverse sampling weight in the CSV.
- `--smart-min-cells`, `--smart-min-chunks`, `--smart-min-component`, and
  `--smart-min-span`: tune the cheap biome-geometry screen.
- `--smart-model PATH`: apply an exported shallow biome decision tree after
  the threshold screen. Learned models are heuristic and currently cannot be
  combined with `--resume`.
- `--smart-min-positive-above-80` and
  `--smart-min-density-chunks-above-80`: optional second-stage density gates.
  Their exact lattices are reused if the candidate reaches verification.

Any exhausted safety budget classifies that component as **indeterminate**; it
is never reported as a verified island. There is no default block-count ceiling
on an island. The CSV is ranked primarily by total connected block count and
also records world bounding box, unique `(x,z)` footprint columns, vertical
thickness, six-connected Manhattan air separation to grounded terrain,
teleport coordinates, occupied chunks, and the canonical component coordinate.

The adaptive regression retains seed 58 exactly and emits it once:

```text
seed=58 blocks=281 box=-2..5,85..99,14..24 separation=13 chunks=4
```

## Accelerated exhaustive CPU search

Measured on the development Windows machine (20 logical processors), Release
build, seeds `0..999`, radius 2, minimum 20:

```powershell
.\build\r125_island_finder.exe 0 1000 2 20 --threads 20 `
  --top 100 --csv build\benchmark-1000.csv --checkpoint-every 100
```

The biome prefilter checks all 256 block-biome positions in each search chunk,
not just its center. A pinned cubiomes regression uses seed 2, chunk `(-8,1)`:
the center is Extreme Hills Edge while local `(0,1)` is Extreme Hills.

The default executable remains exhaustive, but now uses three lossless stages:

1. One batched cubiomes query selects every chunk containing any Extreme Hills
   block-biome cell.
2. Full vanilla terrain is generated only for selected chunks and chunks
   reached by adaptive expansion. Surface replacement, caves, and ravines run
   before any connectivity proof.
3. Each generated chunk builds a 4 KiB solidity mask flooded from bedrock.
   Blocks in that mask have an explicit six-connected path to ground and are
   skipped. Ambiguous components use downward-first DFS and remain exhaustive.

No density-only rejection is used: cave carving can disconnect base terrain,
so such a screen is not generally lossless. `r125_island_finder_reference.exe`
retains the previous per-chunk biome queries and breadth-first detector for
differential testing.

Final unprofiled measurements:

| Mode | Seeds | Threads | Time | Seeds/s | Chunks/s | Generated chunks | Islands |
|---:|---:|---:|---:|---:|---:|---:|---:|
| Preserved reference | 1,000 | 20 | 31.13 s | 32.12 | 445.40 | ~13,866 | 7 |
| Accelerated exhaustive | 1,000 | 20 | 0.55 s | 1,803.78 | 4,462.55 | 2,474 | 7 |
| Historical exhaustive baseline | 5,000 | 20 | 86.35 s | 57.91 | 796.65 | ~68,791 | 44 |
| Accelerated exhaustive | 5,000 | 20 | 3.43 s | 1,459.26 | 3,655.43 | 12,525 | 44 |

All runs had zero indeterminate components. The accelerated 5,000-seed output
matched all 44 reference physical records exactly (seed, block count, bounding
box, footprint, thickness, separation, occupied chunks, and canonical ID).
Representative teleport positions are now chosen deterministically and may
differ from older BFS output while remaining on the same island.

The earlier center-only 1,000-seed run searched 1,784 qualifying chunks,
generated about 11,977 chunks, and found the same seven islands. The complete
filter therefore increased biome coverage by 27.0% and generation work by
about 15.3% without losing or duplicating a confirmed island. Its 20-thread
run measured 55.17 seeds/s versus the earlier 43.83 seeds/s; timings varied
with host load, so coverage and result equality are the meaningful comparison.

Largest results from the 5,000-seed run:

| Rank | Seed | Blocks | Teleport `(x y z)` | Bounding box `(x, y, z)` |
|---:|---:|---:|---:|---|
| 1 | 4412 | 3,624 | `40 107 8` | `16..63, 94..106, -19..8` |
| 2 | 4313 | 2,173 | `-20 88 -12` | `-29..-6, 71..87, -28..4` |
| 3 | 1529 | 2,090 | `16 106 40` | `-4..17, 71..105, 36..48` |
| 4 | 3639 | 1,195 | `52 87 -24` | `38..52, 68..86, -36..-21` |
| 5 | 1770 | 957 | `4 97 -28` | `-1..17, 72..96, -33..-25` |
| 6 | 979 | 956 | `5 98 12` | `-5..14, 77..97, 7..17` |
| 7 | 1866 | 623 | `-16 109 -28` | `-27..-15, 103..108, -33..-5` |

Detailed profiling and the correctness argument are in
`docs/PERFORMANCE.md`.

The exact density equations, conservative uniform-cell classifier, failed
coarse upper-bound experiment, and current lossless benchmark are documented
in [`docs/LOSSLESS_DENSITY.md`](docs/LOSSLESS_DENSITY.md). Exact mode enables
the classifier by default; `--density-cells scalar` retains the original
per-block interpolation path for differential benchmarking. `--quiet` disables
periodic progress lines without changing the final report.

The optimized exact path also evaluates the selector noise first and skips
low/high noise outputs that the vanilla blend branch provably cannot read,
while retaining the array fill's Y-gradient cache semantics. On a bounded
5,000-seed, radius-2, four-thread Release run, the scalar baseline took 5.55 s
(900.1 seeds/s) and the final exact path took 4.366 s (1,145.2 seeds/s), a
27.1% speedup. Both produced the same 44 physical islands and byte-identical
CSV output. These short four-thread figures are not a replacement measurement
for the earlier 20-thread 80-million-seed run.

The next exact Perlin revision uses compact byte permutation tables, hoists
invariant permutation lookups, and skips only wholly masked cached-Y gradient
groups. On an identical one-million-seed, radius-2, minimum-5,000 workload at
20 threads, the retained previous optimized executable measured 4,507.6
seeds/s and the current executable measured 4,981.6 seeds/s, a 10.5%
incremental improvement. Their 45-island CSV files were byte-identical.

Run an exact physical-record differential check at any bounded range with:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\compare-modes.ps1 `
  -FirstSeed 0 -SeedCount 1000 -Radius 2 -MinBlocks 20 -Threads 20
```

## Data-driven filtering

`--filter exact` remains the authoritative path. It performs the complete
surface/cave/ravine generation and adaptive connectivity proof. `--filter
smart` is opt-in and must not be described as lossless: cave and ravine carving
can detach a component that looked grounded in the base-density field.

The batched cubiomes scan now derives inexpensive pre-terrain features from
the complete block-biome grid: Extreme Hills cell/chunk counts, largest
four-connected cell and chunk regions, spans, boundary length, and exact
neighbor-biome counts. A one-block query halo prevents search-window edges
from being mislabeled as an unknown neighboring biome. The optional density
collector records positive lattice counts and their vertical distribution,
but density features are not currently used to reject production candidates.

The original 10K/5K/5K example was statistically inadequate. The full design,
rarity calculations, and bounded feature-cost measurements are in
[`docs/FILTER_EXPERIMENT.md`](docs/FILTER_EXPERIMENT.md). For scalable
collection, retain every positive while sampling one in 100 negatives:

```powershell
.\build\r125_island_finder.exe 100000000 2000000 2 20 --threads 4 `
  --filter exact --collect build\train.csv --collect-negative-rate 100 `
  --csv build\train-islands.csv
.\build\r125_island_finder.exe 110000000 6500000 2 20 --threads 4 `
  --filter exact --collect build\validation.csv --collect-negative-rate 100 `
  --csv build\validation-islands.csv
.\build\r125_island_finder.exe 120000000 6500000 2 20 --threads 4 `
  --filter exact --collect build\test.csv --collect-negative-rate 100 `
  --csv build\test-islands.csv
```

Add `--collect-density` only when evaluating whether its extra cost pays for
itself. Train and test a small biome-only tree as follows; the tool refuses
overlapping seed sets and refuses validation data with no positive labels:

```powershell
python .\tools\train-smart-filter.py `
  --train build\train.csv --validation build\validation.csv `
  --test build\test.csv --target 5000 --min-validation-recall 0.99 `
  --output build\smart-5000.model

.\build\r125_island_finder.exe 4105000 100000 2 5000 --threads 4 `
  --filter smart --smart-model build\smart-5000.model `
  --csv build\smart-results.csv
```

The 80M file in this repository contains only the final 100 leaderboard rows,
not all 4,079 positive discoveries, so it is unsuitable as a training set.
It is useful as a positive stress set. Replay it (or a bounded prefix) without
mixing it into training:

```powershell
python .\tools\collect-leaderboard-features.py --input .\overnight-80m.csv `
  --output build\overnight-top100-features.csv --radius 2 --density
```

The current file has block counts from 19,576 to 49,541 (median 23,272). A
lightweight exact replay reconfirmed seed 33,500,427 at 49,541 blocks with box
`-75..30, 91..117, -17..37`; seed 4,412 remained 3,624 blocks with box
`16..63, 94..106, -19..8`. No long filter benchmark or model selection has
been performed yet, so there is presently no measured smart-mode speedup or
recall claim.

## AMD HIP backend

The HIP backend runs the record-hunt scout, optional empirical rescue and
coarse topology screens, and GPU density generation for exact CPU
verification. Each retained candidate is still checked by the CPU terrain and
connectivity implementation. Record-hunt rejects are empirical and can
contain valid islands. Build the optional backend with:

```powershell
cmake -S . -B build-hip -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DR125_BUILD_HIP_BACKEND=ON
cmake --build build-hip --target r125_island_finder r125_hip_backend
```

The HIP SDK 7.1 on the development PC targets the RX 7800 XT (`gfx1101`). The
probe build remains available for runtime diagnostics. HIP runtime DLLs and a
compatible AMD driver are required on other Windows machines; this project
does not bundle the AMD driver/runtime.

`gpu/r125_selector_noise.hip.cpp` additionally calculates the real
low/high/selector/depth terrain-noise arrays in FP64 for arbitrary seed/chunk
jobs. A 4,096-job batch measured 76,187 complete noise sets/s including job
preparation and transfer of every output double. All 83,200 values in a
64-job varied-coordinate validation matched its CPU oracle bit for bit. Build
it with:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\build-hip-selector.ps1 -Count 4096
```

The integrated record-hunt scout is explicitly non-exhaustive. Exact CPU
terrain generation remains authoritative for every candidate it forwards.

## Java oracle provenance

The normal C++ build does not need Java. To regenerate the reference vectors:

```powershell
git clone https://di9.ru/git/Minecraft/mc-1.2.5.git reference/upstream-r125
.\tools\regenerate-goldens.ps1
```

`tests/java/R125Oracle.java` directly invokes the historical `GenLayer`,
`NoiseGeneratorOctaves`, private `initializeNoiseField`, and
`ChunkProviderGenerate.provideChunk` code.

## Deliberate exclusions and remaining assumptions

- Map structures are disabled in both the oracle and C++ generator. Mineshafts,
  villages, and strongholds are not natural terrain and can intersect a result.
- Population/decorators are excluded: ores mostly replace solids, while lakes,
  dungeons, trees, snow, and other decorations depend on population order and
  neighboring chunks. Final candidates should still be opened in an unmodified
  R1.2.5 world before publication, especially to check lakes or structures.
- The complete-array fixtures are strong regression evidence, not a formal
  proof for every 64-bit seed and coordinate.
- Search coverage is limited to components intersecting a chunk containing at
  least one Extreme Hills block-biome cell inside the requested radius.
  Expansion beyond the radius is allowed for complete classification, but it
  does not discover an island which never intersects a searched chunk.
- Separation counts non-solid blocks on a shortest six-connected path to a
  bedrock-connected solid component. Water is non-solid for this metric.
- Checkpoints preserve the top-N rows and the contiguous completed-seed
  frontier. Size-distribution counters describe only seeds processed in the
  current invocation after a resume.

Record-hunt scout filters can miss valid islands. The exhaustive CPU mode
remains the completeness-oriented option for the searched biome/radius domain.

## AI-assisted development and licensing

AI-assisted coding was used during development and review. The application
source does not include a project license; no license has been selected.
Bundled cubiomes files retain their upstream MIT license and attribution.

## Historical references

- [ChunkProviderGenerate.java](https://di9.ru/git/Minecraft/mc-1.2.5/src/commit/17e40c9f2feac79b92d94a96b24d8e8457faa3fa/shared/src/main/java/ru/di9/minecraft/shared/ChunkProviderGenerate.java)
- [NoiseGeneratorOctaves.java](https://di9.ru/git/Minecraft/mc-1.2.5/src/commit/17e40c9f2feac79b92d94a96b24d8e8457faa3fa/shared/src/main/java/ru/di9/minecraft/shared/NoiseGeneratorOctaves.java)
- [NoiseGeneratorPerlin.java](https://di9.ru/git/Minecraft/mc-1.2.5/src/commit/17e40c9f2feac79b92d94a96b24d8e8457faa3fa/shared/src/main/java/ru/di9/minecraft/shared/NoiseGeneratorPerlin.java)
- [cubiomes](https://github.com/Cubitect/cubiomes)
