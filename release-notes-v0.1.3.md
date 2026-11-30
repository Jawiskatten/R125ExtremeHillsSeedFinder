# v0.1.3

## Fixed

- Fixed a startup layout exception when the dashboard initialized its splitter before the window had a usable width. Splitter sizing now waits for the actual client width and recalculates safely after DPI or size changes.
- Fixed GPU backend selection and packaging in the Windows GUI. CPU and AMD HIP engines are bundled separately, and choosing AMD HIP uses its engine and `r125_gpu_backend.dll`. Missing AMD HIP runtime dependencies now produce a clear setup message before search startup.
- Fixed overlapping asynchronous reads of worker standard output and standard error. Each stream has one awaited reader, Stop terminates the worker and waits for both readers, and interrupted or failed batches are not added to the leaderboard.
- Worker error output is collected and presented once in the search error dialog.
- Preserved the existing CPU and AMD HIP CLI packages. Only the GUI package changed in this release.

## Search controls

- The GUI forwards GPU density and record-hunt scout settings, including optional coarse topology thresholds.
- NVIDIA CUDA remains experimental and is not included as an operational backend in the GUI package.

## Verification

- Release GUI build completed on Windows x64, and the package was launched from a clean extracted folder.
- The production GUI completed a one-seed CPU search for seed `69130` and loaded the verified 12,841-block row. Stop was checked during a long CPU batch: the GUI returned to STOPPED, the worker exited, and no incomplete CSV was promoted.
- The AMD HIP pipeline completed a one-seed record-hunt for seed `69130` (12,841 blocks) using a temporary AMD-preselected GUI build. This exercised the bundled HIP executable/backend DLL and runtime precheck on an RX 7800 XT.
- The production GUI's normal interactive CPU-to-HIP dropdown action was not independently validated by the Windows automation. The package handles both `SelectedIndexChanged` and `SelectionChangeCommitted`, and synchronizes the bundled path again before every search.
