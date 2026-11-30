# v0.1.4

## Fixed

- Rebuilt both Windows finder executables from the v0.1.4 production source. The CPU and AMD HIP packages and the GUI's matching backend folders now recognize `--export-heightmaps`.
- Rebuilt the AMD HIP `r125_gpu_backend.dll` from the same production source revision and packaged it beside the HIP finder.
- Added a release packaging gate that extracts each staged ZIP and runs the GUI-compatible CPU and AMD HIP command lines against the packaged finders. It fails unless both workers exit successfully, report seed `69130` at `12,841` blocks, and write nonempty verified height-map CSVs.
- The GUI stores each worker's CSV under an in-progress name, promotes it only after a clean worker exit, and promotes its height-map and checkpoint sidecars with the completed CSV.

## Verification

- Fresh CMake Release builds completed for CPU and AMD HIP. The HIP backend DLL was built locally with HIP SDK 7.1 for gfx1101.
- The release packaging gate passed all four extracted finder checks: standalone CPU, standalone AMD HIP, GUI-bundled CPU, and GUI-bundled AMD HIP. Each produced the known 12,841-block island and 847 preview data rows.
- The production GUI from the extracted ZIP completed a CPU search for seed `69130`; the leaderboard CSV and preview data were produced.
- A temporary HIP-preselected GUI build, run from a clean extraction containing the final ZIP's backend files, completed AMD HIP record-hunt for seed `69130` and returned the same result. The normal interactive CPU-to-HIP dropdown action was not independently verified by automation.
- CUDA remains experimental and is not included as an operational backend.

CPU and AMD HIP ZIPs contain newly built engines; they were not copied from earlier releases.
