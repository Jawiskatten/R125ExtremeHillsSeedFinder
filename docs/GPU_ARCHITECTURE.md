# RX 7800 XT search architecture

Status: HIP SDK 7.1 is installed. In addition to the original synthetic probe,
`gpu/r125_selector_noise.hip.cpp` implements the actual low, high, selector,
and depth noise arrays for arbitrary seed/chunk batches. On the RX 7800 XT its
first 83,200 validated doubles matched the CPU oracle bit for bit. GPU terrain
search is not enabled yet; see `PERFORMANCE.md` for measurements and the
remaining integration boundary.

Freeze the passing CPU vectors first, then require every GPU stage to reproduce
their classifications and selected density values.

## Backend

Use HIP on Windows as the first backend, targeting `gfx1101`. AMD currently
lists the Radeon RX 7800 XT as supported by both the Windows HIP runtime and HIP
SDK. A thin backend boundary can leave room for Vulkan compute later.

The card has 60 RDNA 3 compute units, 16 GB GDDR6, and up to 624 GB/s physical
memory bandwidth. Structure the workload as many independent seed/chunk jobs
with compact intermediate storage, not as fully materialized worlds.

Sources: [AMD RX 7800 XT specifications](https://www.amd.com/en/products/graphics/desktops/radeon/7000-series/amd-radeon-rx-7800-xt.html),
[AMD HIP SDK Windows support table](https://rocm.docs.amd.com/projects/radeon-ryzen/en/docs-7.1.1/docs/shared/hipsdk/reference/system-requirements.html).

## Pipeline

1. **CPU biome prefilter.** Keep cubiomes on CPU initially. Batch `(seed,cx,cz)`
   jobs whose center and surrounding 10 x 10 generation-biome grid can produce
   Extreme Hills terrain. Upload biome IDs plus seeds and coordinates.
2. **GPU noise initialization.** Batched seed jobs build every required octave
   permutation/offset state using exact Java 48-bit RNG operations. Store the
   immutable state in a structure-of-arrays layout. Never substitute a hash RNG.
3. **Density screening kernel.** Generate the 5 x 17 x 5 lattice in binary64,
   including Java coordinate wrapping and the 3D Y-cell cache quirk. First test
   cheap upper-altitude cells and reject jobs with no plausible detached mass.
4. **Exact block classification.** For survivors, interpolate density with the
   vanilla operation order and emit one solidity bit per block. A 3 x 3 window
   needs 294,912 bits (36 KiB), small enough for a compact global-memory bitset.
5. **Connectivity.** Use tile-local labeling followed by boundary equivalence
   merging, or send the rare survivors back to the CPU reference flood fill.
   The latter is the safer first milestone and centralizes bounding-box/gap logic.
6. **CPU confirmation.** Regenerate every hit with the tested CPU path, expand
   the window near edges, then validate finalists in an actual R1.2.5 world with
   caves and ravines enabled.

## Exactness constraints

- Use FP64 for the reference GPU kernel. Converting to float can change density
  signs near zero.
- Disable unsafe math, reassociation, reciprocal approximations, and FMA
  contraction where they alter Java expression boundaries.
- Preserve signed 64-bit seed overflow, Java's 48-bit RNG masking, and Java
  remainder behavior for negative wrapped coordinates.
- Port the array generator, not a pointwise Perlin function. The passing tests
  demonstrate that they differ in R1.2.5.

## Milestones

- Kernel A: RNG/permutation vectors bit-exact. **Complete.**
- Kernel B: low/high/selector/depth noise samples bit-exact for the current
  varied 64-job fixture. **Prototype complete; broader fixtures remain.**
- Kernel C: density and 16 x 128 x 16 solidity hashes match CPU.
- Kernel D: batched prefilter benchmark and false-negative audit.
- Kernel E: optional GPU connected-component labeling only if profiling shows
  CPU confirmation is the bottleneck.

The 4,096-job prototype reached 76,187 complete noise sets/s including full
output transfer. Transfer accounted for about one third of the 53.762 ms batch,
so the next prototype should blend/classify on-device and return compact data.
No GPU result is currently used to reject a seed or alter exact CPU search.
