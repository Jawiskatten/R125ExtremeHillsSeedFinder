# Windows dashboard

The Windows GUI is a .NET 8 WinForms desktop front end that launches the
existing finder as a separate worker. Search and rendering stay in separate
processes. It supports CPU exhaustive search, AMD HIP or NVIDIA CUDA exhaustive
search, and GPU record-hunt batches. Unlimited mode advances through
successive batches; each completed batch has its own CSV under
`%LOCALAPPDATA%\R125ExtremeHillsSeedFinder\results`. Stop terminates the active
worker and leaves completed batch CSVs intact.

Build and launch on Windows:

```powershell
cmake -S . -B build-gui -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DR125_BUILD_GUI=ON
cmake --build build-gui --target r125_island_finder r125_gui
.\build-gui\gui-win-x64\R125SeedFinder.Gui.exe
```

The Windows GUI distribution bundles two independent engines under
`Backends\CPU` and `Backends\AMD-HIP`. Selecting CPU or AMD HIP selects its
matching executable automatically. The AMD folder includes
`r125_gpu_backend.dll` and the MinGW runtime libraries. AMD HIP also needs the
AMD HIP SDK/runtime 7.1 and a compatible Radeon driver; the GUI checks for
`amdhip64_7.dll` before launching a HIP search and reports a setup error if it
cannot load it. The public GUI package does not include or claim operational
NVIDIA CUDA support; CUDA remains experimental until compiled and validated
on NVIDIA hardware.

The record-hunt controls expose the GPU scout batch, scout minimum-high
threshold, and optional coarse-topology minimum and rescue settings. GPU
density is enabled automatically for AMD HIP. Record hunt and coarse topology
are empirical filters and can miss valid islands; all retained candidates
still receive exact CPU verification.

The GUI consumes standard output and standard error concurrently with one
reader per stream. Stop terminates the active worker and waits for it and both
readers to exit. A batch CSV is added to the leaderboard only after a clean
worker exit; each batch uses a unique CSV path so an interrupted run cannot
reuse an earlier result.

The leaderboard reads verified rows from completed CSV batches and provides
seed and teleport command copy buttons. The GUI requests opt-in actual
per-column top heights and draws those data in the preview. The CLI default
does not collect this extra data.
